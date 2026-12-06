// Copyright (c) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License along
// with this program; if not, write to the Free Software Foundation, Inc.,
// 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
//

#include "RhiRtDirectPass.h"

#include "RhiFrameContext.h"
#include "RhiPipeline.h"
#include "RhiResources.h"
#include "RhiRtIndirectPass.h"
#include "RhiTextureSource.h"
#include "RhiTextureTable.h"

#include "../Framebuffers.h"
#include "../Generated/ShaderCommonC.h"
#include "../LightManager.h"
#include "../LightVolume.h"
#include "../RadianceCache.h"
#include "../RestirReservoir.h"
#include "../TransparencyFroxelVolume.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <tuple>
#include <vector>

using namespace qray;

namespace
{

// The five engine blobs, by the file names the shader build writes into the folder the host passes
// in (ShaderManager.cpp:41-49). The direct raygen is `RtRaygenDirect.rgen.spv`; the other four are
// the same stage set the primary pass loads. `RtMiss` is never entered by this raygen - its rays
// are shadow rays with `RAY_FLAG_SKIP_CLOSEST_HIT_SHADER`, and the misses they can reach are
// SBT_INDEX_MISS_SHADOW = 1 (RaygenCommon.hlsli:465-473) - but it is loaded and tabled anyway: the
// engine's SBT indices are fixed, so `RtMiss` has to fill index 0 for the shadow miss to stay at
// index 1.
const char *const RAYGEN_SHADER_FILE_NAME = "RtRaygenDirect.rgen.spv";
// Direct ReSTIR dispatch 1 of 2: initial candidates, canonical shadow test, temporal reuse.
const char *const RESTIR_INITIAL_SHADER_FILE_NAME = "RtRaygenDirectInitial.rgen.spv";
const char *const MISS_SHADER_FILE_NAME = "RtMiss.rmiss.spv";
const char *const SHADOW_MISS_SHADER_FILE_NAME = "RtMissShadowCheck.rmiss.spv";
const char *const CLOSEST_HIT_SHADER_FILE_NAME = "RtClsOpaque.rchit.spv";
const char *const ANY_HIT_SHADER_FILE_NAME = "RtAlphaTest.rahit.spv";
const char *const ANY_HIT_SHADOW_SHADER_FILE_NAME = "RtAlphaTestShadow.rahit.spv";

// Distinct export names are mandatory on Vulkan at this pin: the backend keys the pipeline's
// shader groups by PipelineShaderDesc::exportName, falling back to the shader entry name
// (vulkan-raytracing.cpp:1593-1603), and every engine blob's entry point is "main"
// (RhiPipeline.cpp:23-24). The hit group's export name is asserted non-empty (:1641), and the two
// hit groups need distinct names although they share the closest-hit shader - the order of the
// addHitGroup calls is what makes offset 0 the fully-opaque group and offset 1 the alpha-tested
// one, which is the order the engine's instance records address
// (instanceShaderBindingTableRecordOffset 0/1, ASManager.cpp:976-991). The names carry this
// module's prefix so a message or a capture can tell the two pipelines' groups apart.
const char *const RAYGEN_EXPORT_NAME = "RhiRtDirectRGen";
const char *const RESTIR_INITIAL_EXPORT_NAME = "RhiRtDirectRestirInitialRGen";
const char *const MISS_EXPORT_NAME = "RhiRtDirectRMiss";
const char *const SHADOW_MISS_EXPORT_NAME = "RhiRtDirectRMissShadow";
const char *const HIT_GROUP_OPAQUE_EXPORT_NAME = "RhiRtDirectRClsOpaque";
const char *const HIT_GROUP_ALPHA_TESTED_EXPORT_NAME = "RhiRtDirectRClsOpaqueAlphaTested";
const char *const HIT_GROUP_SHADOW_OPAQUE_EXPORT_NAME = "RhiRtDirectRClsShadowOpaque";
const char *const HIT_GROUP_SHADOW_ALPHA_TESTED_EXPORT_NAME = "RhiRtDirectRClsShadowAlphaTested";

// The engine's RT set order (RayTracingPipeline.cpp:62-86), the same numbers every RT shader
// transcribes as DESC_SET_*. The order is NOT the raster passes' order and is what the pipeline's
// addBindingLayout calls have to follow, because the pinned backend's legacy binding mode makes the
// list position the descriptor set number (vulkan-resource-bindings.cpp:1090-1099).
constexpr uint32_t SET_TLAS = 0;
constexpr uint32_t SET_FRAMEBUFFERS = 1;
constexpr uint32_t SET_GLOBAL_UNIFORM = 2;
constexpr uint32_t SET_VERTEX_DATA = 3;
constexpr uint32_t SET_TEXTURES = 4;
constexpr uint32_t SET_RANDOM = 5;
constexpr uint32_t SET_LIGHT_SOURCES = 6;
constexpr uint32_t SET_CUBEMAPS = 7;
constexpr uint32_t SET_RENDER_CUBEMAP = 8;
constexpr uint32_t SET_PORTALS = 9;
constexpr uint32_t SET_VOLUMETRIC = 10;
constexpr uint32_t SET_RAY_STATS = 11;
constexpr uint32_t PIPELINE_SET_COUNT = 13;

static_assert(SET_TLAS == 0 && SET_FRAMEBUFFERS == 1 && SET_GLOBAL_UNIFORM == 2 &&
              SET_VERTEX_DATA == 3 && SET_TEXTURES == 4 && SET_RANDOM == 5 &&
              SET_LIGHT_SOURCES == 6 && SET_CUBEMAPS == 7 && SET_RENDER_CUBEMAP == 8 &&
              SET_PORTALS == 9 && SET_VOLUMETRIC == 10 && SET_RAY_STATS == 11 &&
    PIPELINE_SET_COUNT == 13,
              "the RT set order is frozen by the engine's RT shaders");

// The 12 images `RtRaygenDirect.rgen` references, measured 2026-09-25 with `spirv-dis` over the
// blob the current sources build to (the command of GenerateShaders.py:157-164, dxc from Vulkan
// SDK 1.4.321.1). The three UAVs first (the blob's set-1 storage images), then the nine SRVs (its
// sampled images); the entry-point interface and the descriptor decorations name exactly these and
// no other set-1 binding. The array order is not a requirement of NVRHI - a binding set's items are
// keyed by slot - it only groups the writes and the reads the way the raygen uses them.
//
// The engine binding numbers are the identity for the UAVs (`ShFramebuffers_Bindings[index]`) and
// `124 + index` for the sampled views (`ShFramebuffers_Sampled_Bindings[index]`), so the table
// carries the image index and the kind and the module derives both the layout item and the set
// item from the generated arrays; a hand-written binding number could drift from the shader build,
// the generated ones cannot.
//
// The A4.2a shader-side fix is what makes this list 12 items and not 13: the sampled view of the
// view direction (raw binding 147, the same image as the UAV at 23) is gone from the blob, so no
// image is bound as both an SRV and a UAV and the set has no layout conflict (a42_recon.md §0.1.1,
// §7.1). The sampled screen emission (185) is not on the list either - DXC dead-strips that load,
// because the raygen never reads `surf.emission` (a42_recon.md §1).
struct FramebufferBinding
{
    FramebufferImageIndex image;
    bool isUAV;
};

constexpr uint32_t FRAMEBUFFER_BINDING_COUNT = 20;
constexpr FramebufferBinding FRAMEBUFFER_BINDINGS[FRAMEBUFFER_BINDING_COUNT] =
{
    { FB_IMAGE_INDEX_UNFILTERED_DIRECT,      true  }, //  14  framebufUnfilteredDirect
    { FB_IMAGE_INDEX_UNFILTERED_SPECULAR,    true  }, //  15  framebufUnfilteredSpecular
    { FB_IMAGE_INDEX_VIEW_DIRECTION,         true  }, //  23  framebufViewDirection
    { FB_IMAGE_INDEX_ALBEDO,                 false }, // 124  framebufAlbedo_Sampled
    { FB_IMAGE_INDEX_IS_SKY,                 false }, // 126  framebufIsSky_Sampled
    { FB_IMAGE_INDEX_NORMAL,                 false }, // 127  framebufNormal_Sampled
    { FB_IMAGE_INDEX_NORMAL_GEOMETRY,        false }, // 129  framebufNormalGeometry_Sampled
    { FB_IMAGE_INDEX_METALLIC_ROUGHNESS,     false }, // 131  framebufMetallicRoughness_Sampled
    { FB_IMAGE_INDEX_SURFACE_POSITION,       false }, // 143  framebufSurfacePosition_Sampled
    { FB_IMAGE_INDEX_THROUGHPUT,             false }, // 150  framebufThroughput_Sampled
    { FB_IMAGE_INDEX_Q2_GRAD_SMPL_POS,       false }, // 239  framebufQ2GradSmplPos_Sampled
    { FB_IMAGE_INDEX_Q2_RNG_SEED,            false }, // 245  framebufQ2RngSeed_Sampled
    { FB_IMAGE_INDEX_Q2_CLUSTER,             false }, // 247  framebufQ2Cluster_Sampled
    { FB_IMAGE_INDEX_Q2_SUBSURFACE,          false }, // 267  framebufQ2Subsurface_Sampled
    { FB_IMAGE_INDEX_MOTION_DLSS,            false }, // 163  framebufMotionDlss_Sampled
    { FB_IMAGE_INDEX_NORMAL_PREV,            false }, // 136  framebufNormal_Prev_Sampled
    { FB_IMAGE_INDEX_NORMAL_GEOMETRY_PREV,   false }, // 138  framebufNormalGeometry_Prev_Sampled
    { FB_IMAGE_INDEX_METALLIC_ROUGHNESS_PREV, false }, // 140 framebufMetallicRoughness_Prev_Sampled
    { FB_IMAGE_INDEX_SURFACE_POSITION_PREV,  false }, // 152  framebufSurfacePosition_Prev_Sampled
    { FB_IMAGE_INDEX_Q2_VIEW_DEPTH,          false }, // 216  framebufQ2ViewDepth_Sampled
};

// The engine raw binding of one entry: the UAV array for the storage images, the sampled array for
// the SRVs. Both are the numbers the blob's OpDecorate bindings carry.
uint32_t GetFramebufferRawBinding(const FramebufferBinding &binding)
{
    return binding.isUAV ? ShFramebuffers_Bindings[binding.image]
                         : ShFramebuffers_Sampled_Bindings[binding.image];
}

// Set 3's bindings: vertex data, indices and the geometry-instance buffer the alpha-tested any-hit
// (`RtAlphaTest.rahit`) fetches triangles through when a shadow ray enters its group. Binding 5
// (`geomIndexPrevToCur`) is left out because the any-hit's module does not reference it (measured:
// the blob declares set 3 bindings 0-4); the rest are the declarations of VertexData.hlsli. The
// list is the primary pass's, because the layout handle and the buffers are the primary's.
constexpr uint32_t VERTEX_DATA_BUFFER_COUNT = 7;
constexpr uint32_t VERTEX_DATA_BINDINGS[VERTEX_DATA_BUFFER_COUNT] =
{
    BINDING_VERTEX_BUFFER_STATIC,
    BINDING_VERTEX_BUFFER_DYNAMIC,
    BINDING_INDEX_BUFFER_STATIC,
    BINDING_INDEX_BUFFER_DYNAMIC,
    BINDING_GEOMETRY_INSTANCES,
    BINDING_PREV_POSITIONS_BUFFER_DYNAMIC,
    BINDING_PREV_INDEX_BUFFER_DYNAMIC,
};

// The engine's pipeline-wide RT limits (RayTracingPipeline.cpp:203 and the measured blob structs):
// recursion depth 2; the payload is ShPayload = {float2 baryCoords; uint instIdAndIndex; uint
// geomAndPrimIndex} = 16 B and the hit attribute HitAttributes = {float2 inBaryCoords} = 8 B
// (Structs.hlsli:47-62). The direct raygen and the shadow miss statically carry only
// ShPayloadShadow = {float3 transmittance; uint isShadowed; float3 glassNormal; float
// glassDistance; float4 glassParams} = 48 B, while `RtMiss` and `RtClsOpaque` use the 16 B
// `g_payload`, so the pipeline union is 48 B. NVRHI's two size fields are D3D12-only at this pin, so
// on Vulkan they are documentation; they are kept exact for a future backend switch.
constexpr uint32_t MAX_RECURSION_DEPTH = 2;
constexpr uint32_t MAX_PAYLOAD_SIZE = 16 * sizeof(float);
constexpr uint32_t MAX_ATTRIBUTE_SIZE = 2 * sizeof(float);

// The eight device-local engine buffers of set 6, in the order of `LightManager::Buffers` and of
// the engine's own descriptor writes (LightManager::CreateDescriptors / UpdateDescriptors): the
// light array, the list offsets, the list words, the light statistics, the cluster sky visibility,
// the DTAL group members and the two overflow tail buffers. The raw bindings are the generated
// BINDING_LIGHT_SOURCES* numbers (0, 4, 5, 6, 8, 9, 10, 11); the sizes are the engine's own
// creation sizes (LightManager.cpp:71-96) and are what a native wrap has to carry, because
// `LightManager::Buffers` hands out the VkBuffers without their sizes. The strides are the shader's
// element strides: ShLightEncoded is 160 B, ShDtalMember is 144 B, ShQ2LightTail is 16 B and the
// remaining buffers are uint arrays.
//
// The statistics buffer is the only UAV item (the raygen's `q2AccumulateLightStats` writes it) and
// the only one the RHI never copies. While `globalUniform.q2LightStatsMode` is
// Q2_LIGHT_STATS_DISABLED the shader neither reads nor writes it (Q2LightLists.hlsli:192-197,
// 348) and the pass records no fill; any other mode makes `RecordLightStatsFill` zero the slots the
// frame needs through a native ranged fill, on the range `LightManager::ResetLightStats` would
// (a42_recon.md §1.5(b), §2.5).
struct LightBufferBinding
{
    uint32_t binding;
    bool isUAV;
    uint64_t byteSize;
    uint32_t structStride;
};

constexpr uint32_t LIGHT_BUFFER_COUNT = 15;
constexpr LightBufferBinding LIGHT_BUFFER_BINDINGS[LIGHT_BUFFER_COUNT] =
{
    {
        BINDING_LIGHT_SOURCES,
        false,
        uint64_t(LightManager::LIGHT_ARRAY_ENTRY_COUNT) * sizeof(ShLightEncoded),
        static_cast<uint32_t>(sizeof(ShLightEncoded)),
    },
    {
        BINDING_LIGHT_SOURCES_Q2_LIGHT_LIST_OFFSETS,
        false,
        uint64_t(sizeof(uint32_t)) * (Q2_MAX_CLUSTERS + 1),
        static_cast<uint32_t>(sizeof(uint32_t)),
    },
    {
        BINDING_LIGHT_SOURCES_Q2_LIGHT_LIST_LIGHTS,
        false,
        uint64_t(sizeof(uint32_t)) * Q2_MAX_CLUSTERS * Q2_LIGHT_LIST_MAX_PER_CELL,
        static_cast<uint32_t>(sizeof(uint32_t)),
    },
    {
        BINDING_LIGHT_SOURCES_Q2_LIGHT_STATS,
        true,
        uint64_t(sizeof(uint32_t)) * Q2_MAX_CLUSTERS * Q2_LIGHT_LIST_MAX_PER_CELL *
            Q2_LIGHT_LIST_STATS_SIDES * 2 * Q2_LIGHT_LIST_STATS_BUFFERS,
        static_cast<uint32_t>(sizeof(uint32_t)),
    },
    {
        BINDING_LIGHT_SOURCES_Q2_CLUSTER_SKY_VIS,
        false,
        uint64_t(sizeof(uint32_t)) * LightManager::CLUSTER_SKY_VIS_WORD_COUNT,
        static_cast<uint32_t>(sizeof(uint32_t)),
    },
    {
        BINDING_LIGHT_SOURCES_DTAL_MEMBERS,
        false,
        uint64_t(sizeof(ShDtalMember)) * LightManager::DTAL_MEMBER_CAPACITY,
        static_cast<uint32_t>(sizeof(ShDtalMember)),
    },
    {
        BINDING_LIGHT_SOURCES_Q2_LIGHT_LIST_TAIL_OFFSETS,
        false,
        uint64_t(sizeof(uint32_t)) * (Q2_MAX_CLUSTERS + 1 + Q2_MAX_CLUSTERS),
        static_cast<uint32_t>(sizeof(uint32_t)),
    },
    {
        BINDING_LIGHT_SOURCES_Q2_LIGHT_LIST_TAIL,
        false,
        uint64_t(sizeof(ShQ2LightTail)) * Q2_LIGHT_LIST_TAIL_CAPACITY,
        static_cast<uint32_t>(sizeof(ShQ2LightTail)),
    },
    {
        BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_OFFSETS,
        false,
        uint64_t(sizeof(uint32_t)) * (Q2_LIGHT_GRID_HEADER_WORDS + Q2_LIGHT_GRID_CELLS + 1),
        static_cast<uint32_t>(sizeof(uint32_t)),
    },
    {
        BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_IDS,
        false,
        uint64_t(sizeof(uint32_t)) * Q2_LIGHT_GRID_CELLS * Q2_LIGHT_GRID_MAX_IDS_PER_CELL,
        static_cast<uint32_t>(sizeof(uint32_t)),
    },
    {
        BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_HEADER,
        false,
        uint64_t(sizeof(uint32_t)) * Q2_LIGHT_GRID_HEADER_WORDS,
        static_cast<uint32_t>(sizeof(uint32_t)),
    },
    {
        BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_SOURCES,
        false,
        uint64_t(sizeof(ShLightGridSource)) * Q2_LIGHT_GRID_SOURCE_CAPACITY,
        static_cast<uint32_t>(sizeof(ShLightGridSource)),
    },
    {
        BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_COUNTS,
        false,
        uint64_t(sizeof(uint32_t)) * Q2_LIGHT_GRID_CELLS,
        static_cast<uint32_t>(sizeof(uint32_t)),
    },
    {
        BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_TAIL,
        false,
        uint64_t(sizeof(ShLightGridTail)) * Q2_LIGHT_GRID_CELLS,
        static_cast<uint32_t>(sizeof(ShLightGridTail)),
    },
    {
        BINDING_LIGHT_SOURCES_INDEX_PREV_TO_CUR,
        false,
        uint64_t(sizeof(uint32_t)) * LightManager::LIGHT_ARRAY_ENTRY_COUNT,
        static_cast<uint32_t>(sizeof(uint32_t)),
    },
};

static_assert(sizeof(RestirReservoir) == 16,
              "the shader's ShRestirReservoir is four 4-byte fields (Shaders/Restir.hlsli)");

// Every GPU access to a local probe is indexed by its streamed ACTIVE slot (< 32), never by the
// authored volume id (< 100): q2LightVolumeResolveInvocation writes CASCADE + slot * 10^3 + i and
// q2LightVolumeFindLocalEx hands q2AccumulateLightVolumeBox a slot. The buffer therefore only covers
// the active ceiling (56,576 probes); the 100-volume CPU LightVolume storage is unaffected.
constexpr uint32_t LIGHT_VOLUME_BUFFER_PROBE_COUNT = LightVolume::kGpuProbeCount;
static_assert(LightVolume::kMaxActiveLocalSlots == 32u &&
              LIGHT_VOLUME_BUFFER_PROBE_COUNT == 56576u,
              "lightVolumeProbes must cover 6x16^3 cascades plus 32 active 10^3 local slots");
constexpr uint32_t LIGHT_VOLUME_HIT_STRIDE = 16u;
constexpr uint32_t WRC_MAX_ACTIVE_CELLS = 65536u;
constexpr uint32_t OCTA_LOCAL_CHUNK = 16u;
constexpr uint32_t DIRTY_AABB_FLOAT4_COUNT = 32u;

// The statistics buffer of the table above: the only item the light-statistics fill touches, and
// the only one whose automatic barrier state the pass drives by hand.
constexpr uint32_t LIGHT_STATS_BUFFER_INDEX = 3;
static_assert(LIGHT_BUFFER_BINDINGS[LIGHT_STATS_BUFFER_INDEX].binding ==
                  BINDING_LIGHT_SOURCES_Q2_LIGHT_STATS &&
              LIGHT_BUFFER_BINDINGS[LIGHT_STATS_BUFFER_INDEX].isUAV,
              "LIGHT_STATS_BUFFER_INDEX has to name the statistics buffer of the set-6 table");

static_assert(sizeof(ShLightEncoded) == 160,
              "the shader's StructuredBuffer<ShLightEncoded> strides by 160 B (Generated/ShaderCommonC.h:389-401)");

// The seven items `LightManager::GetFrameCopies` reports, mapped to the set-6 buffer each one
// copies into: the light-array prefix (binding 0), the list offsets (4), the list words (5), the
// sky visibility (8), the DTAL group members (9) and the two overflow tail buffers (10, 11). The
// statistics buffer (6) has no copy. The order is `FrameCopies`'s.
constexpr uint32_t LIGHT_COPY_COUNT = 10;
constexpr uint32_t LIGHT_COPY_BUFFER_INDICES[LIGHT_COPY_COUNT] =
{
    0, // lights
    1, // listOffsets
    2, // listLights
    4, // clusterSkyVis
    5, // dtalMembers
    6, // tailOffsets
    7, // tailEntries
    10, // gridHeader
    11, // gridSources
    14, // prevToCur
};

const char *const LIGHT_BUFFER_DEBUG_NAMES[LIGHT_BUFFER_COUNT] =
{
    "light sources",
    "q2 light list offsets",
    "q2 light list lights",
    "q2 light stats",
    "q2 cluster sky visibility",
    "dtal group members",
    "q2 light list tail offsets",
    "q2 light list tail entries",
    "q2 light grid offsets",
    "q2 light grid ids",
    "q2 light grid header",
    "q2 light grid sources",
    "q2 light grid counts",
    "q2 light grid tail",
    "light index prev to cur",
};

// The descriptor of a native wrap of an engine device-local buffer that a shader reads as a
// structured buffer, or writes as one for the statistics.
//
//  - structStride is what a StructuredBuffer binding requires: the validation device rejects a
//    buffer whose desc has none (validation-device.cpp:1693-1699) and the binding-set creation
//    asserts the same (vulkan-resource-bindings.cpp:535-536). The value is the shader's element
//    stride, not the wrapped buffer's size, and on a native wrap it is bookkeeping only.
//  - canHaveUAVs is what a StructuredBuffer_UAV binding requires (the validation device refuses a
//    UAV binding on a buffer whose desc lacks it, as it does for textures at :1631-1634).
//  - initialState claims the state the buffer is in at the start of every command list, because
//    the engine's writes are invisible to NVRHI: the four SRV buffers are written by the module's
//    own copyBuffer and claim CopyDest (the same choice RhiAccelStructs::MakeCopyDest describes),
//    while the statistics buffer claims UnorderedAccess, the state the raygen leaves it in; the
//    fill's setBufferState(CopyDest)/setBufferState(UnorderedAccess) pair is the transition out of
//    and back into that claim. keepInitialState makes the claim stick for every later list instead
//    of reporting an unknown prior state (state-tracking.cpp:290-297); the automatic barrier pass
//    then turns the copy, the fill or the shader use into a transition out of that claim.
nvrhi::BufferDesc MakeLightBufferDesc(const LightBufferBinding &binding, std::string debugName,
                                      uint64_t overrideByteSize = 0)
{
    nvrhi::BufferDesc desc;
    desc.byteSize = overrideByteSize > 0 ? overrideByteSize : binding.byteSize;
    desc.structStride = binding.structStride;
    desc.canHaveUAVs = binding.isUAV ||
                       binding.binding == BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_OFFSETS ||
                       binding.binding == BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_IDS ||
                       binding.binding == BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_COUNTS ||
                       binding.binding == BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_TAIL;
    desc.initialState = binding.isUAV ? nvrhi::ResourceStates::UnorderedAccess
                                      : nvrhi::ResourceStates::CopyDest;
    desc.keepInitialState = true;
    desc.debugName = std::move(debugName);
    return desc;
}

// The descriptor of a native wrap of an engine *staging* buffer that the RHI list only copies from.
// The engine fills these buffers with plain host stores (persistently mapped, host coherent,
// AutoBuffer.cpp:52-63), so NVRHI has never seen a write and, without a claim, would report an
// unknown prior state on the first use (state-tracking.cpp:290-297). CopySource is the state
// copyBuffer requires of the source; claiming it with keepInitialState keeps the copy
// transition-free on every list, which is correct because the engine never writes the buffer from
// the GPU. This is RhiAccelStructs::MakeCopySourceBufferDesc's shape (RhiAccelStructs.cpp:
// 100-116), repeated here because that helper is file-local to the other module.
nvrhi::BufferDesc MakeCopySourceBufferDesc(uint64_t byteSize, std::string debugName)
{
    nvrhi::BufferDesc desc;
    desc.byteSize = byteSize;
    desc.initialState = nvrhi::ResourceStates::CopySource;
    desc.keepInitialState = true;
    desc.debugName = std::move(debugName);
    return desc;
}

nvrhi::BindingLayoutItem MakeLightLayoutItem(rhi::LightSetAccess access, uint32_t binding)
{
    const bool isUav = rhi::LightSetBindingIsUav(access, binding);
    if (rhi::LightSetBindingIsTexture(binding))
    {
        return isUav ? nvrhi::BindingLayoutItem::Texture_UAV(binding)
                     : nvrhi::BindingLayoutItem::Texture_SRV(binding);
    }
    return isUav ? nvrhi::BindingLayoutItem::StructuredBuffer_UAV(binding)
                 : nvrhi::BindingLayoutItem::StructuredBuffer_SRV(binding);
}

nvrhi::BindingLayoutDesc BuildLightLayoutDesc(rhi::LightSetAccess access)
{
    constexpr uint32_t kOwnedBindings[] =
    {
        BINDING_LIGHT_SOURCES_Q2_RESTIR_RESERVOIRS,
        BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_PROBES,
        BINDING_LIGHT_SOURCES_Q2_RADIANCE_CACHE,
        BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_HITS,
        BINDING_LIGHT_SOURCES_Q2_RADIANCE_CACHE_ACTIVE,
        BINDING_LIGHT_SOURCES_Q2_TRANSPARENCY_FROXELS,
        BINDING_LIGHT_SOURCES_Q2_WRC_ACTIVE_CELLS,
        BINDING_LIGHT_SOURCES_Q2_WRC_INDIRECT_ARGS,
        BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_LOCAL,
        BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_COLOR,
        BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_VIS,
        BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_DIRTY_AABBS,
    };

    nvrhi::BindingLayoutDesc desc;
    desc.visibility = rhi::LightSetIsAsyncComputeProfile(access)
                          ? nvrhi::ShaderType::Compute
                          : (nvrhi::ShaderType::AllRayTracing | nvrhi::ShaderType::Vertex |
                             nvrhi::ShaderType::Pixel | nvrhi::ShaderType::Compute);
    desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                               .setShaderResourceOffset(0)
                               .setUnorderedAccessViewOffset(0));

    for (uint32_t i = 0u; i < LIGHT_BUFFER_COUNT; i++)
    {
        desc.addItem(MakeLightLayoutItem(access, LIGHT_BUFFER_BINDINGS[i].binding));
    }
    for (uint32_t binding : kOwnedBindings)
    {
        desc.addItem(MakeLightLayoutItem(access, binding));
    }
    return desc;
}

void LogMessage(const RhiRtDirectPass::PrintFunction &print, const std::string &message)
{
    if (print != nullptr)
    {
        print(message.c_str());
    }
}

}

RhiRtDirectPass::RhiRtDirectPass()
{
    std::fill_n(lightVolumeSlotAuthored, std::size(lightVolumeSlotAuthored), -1);
}

RhiRtDirectPass::~RhiRtDirectPass()
{
    if (device != nullptr)
    {
        // The wraps reference engine images and buffers and the shader table references the
        // pipeline; the host destroys the pass while it can still idle the device (VulkanDevice
        // does that before the skeleton as well), so nothing has to go through a retire queue here.
        device->waitForIdle();
    }

    // The shader table holds a reference to its pipeline (vulkan-backend.h:959), so it goes first;
    // both are reference-counted and the order below only documents the dependency.
    shaderTable = nullptr;
    pipeline = nullptr;
    restirInitialShaderTable = nullptr;
    restirInitialPipeline = nullptr;

    for (Target &target : targets)
    {
        target.framebufferSet = nullptr;
        for (nvrhi::TextureHandle &texture : target.framebufferTextures)
        {
            texture = nullptr;
        }
        target.tlasSet = nullptr;
        target.topLevel = nullptr;
        target.uniformSet = nullptr;
        target.uniformBuffer = nullptr;
        target.vertexDataSet = nullptr;
        for (nvrhi::IBuffer *&buffer : target.vertexBuffers)
        {
            buffer = nullptr;
        }
        ReleaseLightSetVariants(target, false);
        for (nvrhi::BufferHandle &wrap : target.lightWraps)
        {
            wrap = nullptr;
        }
        for (nvrhi::BufferHandle &wrap : target.lightStagingWraps)
        {
            wrap = nullptr;
        }
        std::memset(target.imageHandles, 0, sizeof(target.imageHandles));
        std::memset(target.lightHandles, 0, sizeof(target.lightHandles));
        std::memset(target.lightStagingHandles, 0, sizeof(target.lightStagingHandles));
        target.width = 0;
        target.height = 0;
    }

    for (nvrhi::BindingLayoutHandle &layout : lightLayouts)
    {
        layout = nullptr;
    }
    lightLayout = nullptr;
    framebufferLayout = nullptr;
    cubemapSource = nullptr;
    restirReservoir = nullptr;
    restirReservoirElements = 0;
    lightVolumeProbes = nullptr;
    lightVolumeHits = nullptr;
    wrcActiveCells = nullptr;
    wrcIndirectArgs = nullptr;
    wrcDispatchArgsBuf = nullptr;
    lightVolumeLocalBuf = nullptr;
    dirtyAabbsBuf = nullptr;
    lightVolumeOctaColor = nullptr;
    lightVolumeOctaVis = nullptr;
    lightVolumeHitsByteSize = 0;
    lightVolumeOctaLocalSlots = 0;
    lightVolumeAtlasWidth = 0;
    lightVolumeAtlasHeight = 0;
    lightVolumeMaxAllocatedProbes = 0;
    lightVolumeOctaClearPending = false;
    volumeTracePipeline = nullptr;
    volumePrepareIndirectPipeline = nullptr;
    volumeShadePipeline = nullptr;
    volumeIntegratePipeline = nullptr;
    volumeTraceShader = nullptr;
    volumePrepareIndirectShader = nullptr;
    volumeShadeShader = nullptr;
    volumeIntegrateShader = nullptr;
    lightVolumeTeleportAnchorValid = false;
    lightVolumeLocalClearPending = false;
    lightVolumeLocalUploadPending = false;
    hasStagedLocalLightVolumes = false;
    radianceCache = nullptr;
    radianceCacheActiveTags = nullptr;
    radianceCacheActiveTagsClearPending = false;
    radianceCacheParamsInitialized = false;
    transparencyFroxels = nullptr;
    allocatedFroxelProbes = 0;
    gridBuildPipeline = nullptr;
    gridBuildLayout = nullptr;
    gridBuildDispatchCount = 0;
    lightStatsFillCount = 0;
    shadowAnyHitShader = nullptr;
    anyHitShader = nullptr;
    closestHitShader = nullptr;
    shadowMissShader = nullptr;
    missShader = nullptr;
    raygenShader = nullptr;
    restirInitialShader = nullptr;
}

bool RhiRtDirectPass::ValidateCreateBaseInputs()
{
    if (device == nullptr)
    {
        LogMessage(print, "Warning: RHI: the direct RT pass needs an RHI device");
        return false;
    }

    if (frameContext == nullptr || !frameContext->IsCreated())
    {
        LogMessage(print, "Warning: RHI: the direct RT pass needs the frame context of the RHI layer");
        return false;
    }

    if (textureTable == nullptr || !textureTable->IsCreated() ||
        textureTable->GetLayout() == nullptr || textureTable->GetTable() == nullptr)
    {
        LogMessage(print, "Warning: RHI: the direct RT pass needs the shared RHI texture table (set 4)");
        return false;
    }

    if constexpr (nvrhi::c_MaxBindingLayouts < PIPELINE_SET_COUNT)
    {
        LogMessage(print, "Warning: RHI: the direct RT pass needs c_MaxBindingLayouts >= " +
                          std::to_string(PIPELINE_SET_COUNT) +
                          " (apply third_party/nvrhi-max-binding-layouts.patch)");
        return false;
    }

    return true;
}

bool RhiRtDirectPass::ValidateCreatePassDependencies()
{
    if (lightManager == nullptr)
    {
        LogMessage(print, "Warning: RHI: the direct RT pass needs the engine's light manager (set 6)");
        return false;
    }

    if (primaryPass == nullptr || !primaryPass->IsCreated() ||
        primaryPass->GetTlasLayout() == nullptr || primaryPass->GetUniformLayout() == nullptr ||
        primaryPass->GetVertexDataLayout() == nullptr || primaryPass->GetHoleLayout() == nullptr ||
        primaryPass->GetHoleSet() == nullptr || primaryPass->GetRayStatsLayout() == nullptr ||
        primaryPass->GetRayStatsSet(0) == nullptr)
    {
        LogMessage(print, "Warning: RHI: the direct RT pass needs the created primary RT pass for its shared set layouts");
        return false;
    }

    return true;
}

bool RhiRtDirectPass::Create(nvrhi::IDevice *pDevice,
                             rhi::RhiFrameContext *pFrameContext,
                             rhi::RhiTextureTable *pTextureTable,
                             LightManager *pLightManager,
                             const RhiRtPrimaryPass *pPrimaryPass,
                             const char *pShaderFolderPath,
                             PrintFunction pfnPrint)
{
    if (created)
    {
        return true;
    }

    device = pDevice;
    print = std::move(pfnPrint);
    shaderFolderPath = pShaderFolderPath != nullptr ? pShaderFolderPath : "";
    frameContext = pFrameContext;
    textureTable = pTextureTable;
    lightManager = pLightManager;
    primaryPass = pPrimaryPass;

    if (!ValidateCreateBaseInputs() || !ValidateCreatePassDependencies())
    {
        return false;
    }

    if (!LoadShader(RAYGEN_SHADER_FILE_NAME, nvrhi::ShaderType::RayGeneration, raygenShader) ||
        !LoadShader(RESTIR_INITIAL_SHADER_FILE_NAME, nvrhi::ShaderType::RayGeneration, restirInitialShader) ||
        !LoadShader(MISS_SHADER_FILE_NAME, nvrhi::ShaderType::Miss, missShader) ||
        !LoadShader(SHADOW_MISS_SHADER_FILE_NAME, nvrhi::ShaderType::Miss, shadowMissShader) ||
        !LoadShader(CLOSEST_HIT_SHADER_FILE_NAME, nvrhi::ShaderType::ClosestHit, closestHitShader) ||
        !LoadShader(ANY_HIT_SHADER_FILE_NAME, nvrhi::ShaderType::AnyHit, anyHitShader) ||
        !LoadShader(ANY_HIT_SHADOW_SHADER_FILE_NAME, nvrhi::ShaderType::AnyHit, shadowAnyHitShader))
    {
        return false;
    }

    if (!CreatePassLayouts())
    {
        return false;
    }

    if (!CreateRayTracingPipelines())
    {
        return false;
    }

    created = true;
    return true;
}

void RhiRtDirectPass::Render(nvrhi::ICommandList *pCommandList,
                             uint32_t frameIndex,
                             uint32_t frameId,
                             uint32_t lightStatsMode,
                             nvrhi::rt::IAccelStruct *pTopLevel,
                             nvrhi::IBuffer *pUniformBuffer,
                             const RhiRtPrimaryPass::VertexData &vertexData,
                             const Framebuffers *pFramebuffers,
                             uint32_t width,
                             uint32_t height)
{
    if (!created || pCommandList == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    if (width == 0 || height == 0)
    {
        return;
    }

    if (!ValidateRenderInputs(pTopLevel, pFramebuffers, pUniformBuffer, vertexData))
    {
        return;
    }

    Target &target = targets[frameIndex];
    if (!EnsureFramebufferTarget(target, frameIndex, pFramebuffers, width, height))
    {
        return;
    }

    if (!PrepareTlasSet(target, pTopLevel) ||
        !PrepareUniformSet(target, pUniformBuffer) ||
        !PrepareVertexDataSet(target, vertexData))
    {
        return;
    }

    if (!EnsureLightSet(pCommandList, frameIndex, frameId, lightStatsMode, pUniformBuffer))
    {
        return;
    }

    for (uint32_t i = 0; i < FRAMEBUFFER_BINDING_COUNT; i++)
    {
        const nvrhi::ResourceStates initState =
            (gbuffersPreTransitioned && !FRAMEBUFFER_BINDINGS[i].isUAV)
                ? nvrhi::ResourceStates::NonPixelShaderResource
                : nvrhi::ResourceStates::UnorderedAccess;
        pCommandList->beginTrackingTextureState(target.framebufferTextures[i], nvrhi::AllSubresources, initState);
    }

    textureTable->TrackPendingTextures(pCommandList);

    nvrhi::rt::State state;
    state.addBindingSet(target.tlasSet);                          // 0
    state.addBindingSet(target.framebufferSet);                   // 1
    state.addBindingSet(target.uniformSet);                       // 2
    state.addBindingSet(target.vertexDataSet);                    // 3
    state.addBindingSet(textureTable->GetTable());                // 4
    state.addBindingSet(primaryPass->GetHoleSet());                               // 5
    state.addBindingSet(GetLightSet(frameIndex, rhi::LightSetConsumer::DirectTrace)); // 6
    state.addBindingSet(primaryPass->GetHoleSet());                               // 7
    state.addBindingSet(primaryPass->GetHoleSet());               // 8
    state.addBindingSet(primaryPass->GetHoleSet());               // 9
    state.addBindingSet(primaryPass->GetHoleSet());               // 10
    state.addBindingSet(primaryPass->GetRayStatsSet(frameIndex)); // 11
    state.addBindingSet(cloudShadowBinding.GetSet());             // 12

    DispatchDirectRayTracing(pCommandList, state, width, height);

    if (!gbuffersPreTransitioned)
    {
        for (uint32_t i = 0; i < FRAMEBUFFER_BINDING_COUNT; i++)
        {
            if (!FRAMEBUFFER_BINDINGS[i].isUAV)
            {
                pCommandList->setTextureState(
                    target.framebufferTextures[i], nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
            }
        }
    }
}

void RhiRtDirectPass::DispatchDirectRayTracing(nvrhi::ICommandList *pCommandList,
                                               nvrhi::rt::State &state,
                                               uint32_t width,
                                               uint32_t height) const
{
    nvrhi::rt::DispatchRaysArguments args;
    args.setDimensions(width, height, 1);

    // Direct ReSTIR runs as two dispatches over the same sets: the initial/temporal raygen writes
    // the intermediate reservoir slot (reading the previous frame's final slot), then the main
    // raygen reuses current-frame neighbours from that slot and writes the final one. The UAV
    // barrier on the reservoirs between them is what makes the spatial reads see this frame.
    if (restirEnabled && restirReservoir != nullptr && restirInitialShaderTable != nullptr)
    {
        state.setShaderTable(restirInitialShaderTable);
        pCommandList->setRayTracingState(state);
        pCommandList->dispatchRays(args);

        pCommandList->setBufferState(restirReservoir, nvrhi::ResourceStates::UnorderedAccess);
        pCommandList->commitBarriers();
    }

    state.setShaderTable(shaderTable);
    pCommandList->setRayTracingState(state);
    pCommandList->dispatchRays(args);
}

bool RhiRtDirectPass::EnsureFramebufferTarget(Target &target, uint32_t frameIndex,
                                              const Framebuffers *pFramebuffers,
                                              uint32_t width, uint32_t height)
{
    const ResolutionState resolutionState = { width, height, width, height };
    static_assert(sizeof(Target::imageHandles) / sizeof(Target::imageHandles[0]) == FRAMEBUFFER_BINDING_COUNT);
    static_assert(sizeof(Target::framebufferTextures) / sizeof(Target::framebufferTextures[0]) == FRAMEBUFFER_BINDING_COUNT);

    uint64_t imageHandles[FRAMEBUFFER_BINDING_COUNT] = {};
    uint64_t imageViews[FRAMEBUFFER_BINDING_COUNT] = {};
    VkFormat imageFormats[FRAMEBUFFER_BINDING_COUNT] = {};
    VkExtent2D imageExtents[FRAMEBUFFER_BINDING_COUNT] = {};

    for (uint32_t i = 0; i < FRAMEBUFFER_BINDING_COUNT; i++)
    {
        const auto [image, view, format, extent] =
            pFramebuffers->GetImageHandles(FRAMEBUFFER_BINDINGS[i].image, frameIndex, resolutionState);

        imageHandles[i] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(image));
        imageViews[i] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(view));
        imageFormats[i] = format;
        imageExtents[i] = extent;

        if (imageHandles[i] == 0)
        {
            if (!warnedMissingFramebuffers)
            {
                warnedMissingFramebuffers = true;
                LogMessage(print, "Warning: RHI: the direct RT pass got no framebuffer image, the trace is skipped");
            }
            return false;
        }
    }

    bool framebuffersChanged = target.width != width || target.height != height;
    for (uint32_t i = 0; i < FRAMEBUFFER_BINDING_COUNT; i++)
    {
        framebuffersChanged = framebuffersChanged || target.imageHandles[i] != imageHandles[i];
    }

    if (framebuffersChanged)
    {
        ReleaseFramebufferTarget(target);

        for (uint32_t i = 0; i < FRAMEBUFFER_BINDING_COUNT; i++)
        {
            const std::string debugName = std::string("RhiRtDirectPass ") +
                                          ShFramebuffers_DebugNames[FRAMEBUFFER_BINDINGS[i].image] +
                                          " frame " + std::to_string(frameIndex);

            target.framebufferTextures[i] = rhi::wrapEngineStorageImage(
                device, imageHandles[i], imageViews[i], imageFormats[i],
                imageExtents[i].width, imageExtents[i].height, debugName);

            if (target.framebufferTextures[i] == nullptr)
            {
                LogMessage(print, "Warning: RHI: failed to wrap a direct RT pass framebuffer image");
                ReleaseFramebufferTarget(target);
                return false;
            }
        }

        std::memcpy(target.imageHandles, imageHandles, sizeof(target.imageHandles));
        target.width = width;
        target.height = height;
    }

    if (target.framebufferSet == nullptr)
    {
        nvrhi::BindingSetDesc setDesc;
        for (uint32_t i = 0; i < FRAMEBUFFER_BINDING_COUNT; i++)
        {
            const uint32_t rawBinding = GetFramebufferRawBinding(FRAMEBUFFER_BINDINGS[i]);
            setDesc.addItem(FRAMEBUFFER_BINDINGS[i].isUAV
                                ? nvrhi::BindingSetItem::Texture_UAV(rawBinding, target.framebufferTextures[i])
                                : nvrhi::BindingSetItem::Texture_SRV(rawBinding, target.framebufferTextures[i]));
        }

        target.framebufferSet = device->createBindingSet(setDesc, framebufferLayout);
        if (target.framebufferSet == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the direct RT pass framebuffer binding set");
            return false;
        }
    }
    return true;
}

bool RhiRtDirectPass::PreTransitionGbuffersForAsyncOverlap(nvrhi::ICommandList *pCommandList,
                                                           uint32_t frameIndex,
                                                           const Framebuffers *pFramebuffers,
                                                           uint32_t width,
                                                           uint32_t height)
{
    if (!created || pCommandList == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT ||
        pFramebuffers == nullptr || width == 0 || height == 0)
    {
        return false;
    }

    Target &target = targets[frameIndex];
    if (!EnsureFramebufferTarget(target, frameIndex, pFramebuffers, width, height))
    {
        return false;
    }

    for (uint32_t i = 0; i < FRAMEBUFFER_BINDING_COUNT; i++)
    {
        if (!FRAMEBUFFER_BINDINGS[i].isUAV)
        {
            pCommandList->beginTrackingTextureState(
                target.framebufferTextures[i], nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
            pCommandList->setTextureState(
                target.framebufferTextures[i], nvrhi::AllSubresources, nvrhi::ResourceStates::NonPixelShaderResource);
        }
    }
    gbuffersPreTransitioned = true;
    return true;
}

void RhiRtDirectPass::RestoreGbuffersAfterAsyncOverlap(nvrhi::ICommandList *pCommandList, uint32_t frameIndex)
{
    gbuffersPreTransitioned = false;
    if (!created || pCommandList == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    Target &target = targets[frameIndex];
    for (uint32_t i = 0; i < FRAMEBUFFER_BINDING_COUNT; i++)
    {
        if (!FRAMEBUFFER_BINDINGS[i].isUAV && target.framebufferTextures[i] != nullptr)
        {
            pCommandList->beginTrackingTextureState(
                target.framebufferTextures[i], nvrhi::AllSubresources, nvrhi::ResourceStates::NonPixelShaderResource);
            pCommandList->setTextureState(
                target.framebufferTextures[i], nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
        }
    }
}

void RhiRtDirectPass::ReleaseTargets()
{
    for (Target &target : targets)
    {
        ReleaseTarget(target);
    }
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        lightSetPrepared[i] = false;
        lightSetPreparedFrame[i] = 0;
    }
    builtGridRevision = 0;
    gpuGridDisabledCleared = false;
}

void RhiRtDirectPass::ReleaseFramebufferTarget(Target &target)
{
    // Anything a recorded list may still reference has to go through the frame context's retire
    // queue: the wraps reference engine images the GPU may still be writing through the UAVs, and
    // the set references those wraps. The queue takes its reference now, so the handles below can
    // be cleared immediately.
    if (frameContext != nullptr)
    {
        if (target.framebufferSet != nullptr)
        {
            frameContext->Retire(target.framebufferSet);
        }

        for (nvrhi::TextureHandle &texture : target.framebufferTextures)
        {
            if (texture != nullptr)
            {
                frameContext->Retire(texture);
            }
        }
    }

    target.framebufferSet = nullptr;

    for (nvrhi::TextureHandle &texture : target.framebufferTextures)
    {
        texture = nullptr;
    }

    std::memset(target.imageHandles, 0, sizeof(target.imageHandles));
    target.width = 0;
    target.height = 0;
}

void RhiRtDirectPass::ReleaseTarget(Target &target)
{
    ReleaseFramebufferTarget(target);

    if (frameContext != nullptr)
    {
        if (target.tlasSet != nullptr)
        {
            frameContext->Retire(target.tlasSet);
        }
        if (target.uniformSet != nullptr)
        {
            frameContext->Retire(target.uniformSet);
        }
        if (target.vertexDataSet != nullptr)
        {
            frameContext->Retire(target.vertexDataSet);
        }
    }

    target.tlasSet = nullptr;
    target.topLevel = nullptr;
    target.uniformSet = nullptr;
    target.uniformBuffer = nullptr;
    target.vertexDataSet = nullptr;

    for (nvrhi::IBuffer *&buffer : target.vertexBuffers)
    {
        buffer = nullptr;
    }

    // The light wraps too, so a resize leaves no per-slot state behind; the engine's buffers
    // survive it, and the next Render re-wraps from LightManager::GetBuffers().
    ReleaseLightTarget(target);
}

void RhiRtDirectPass::ReleaseLightSetVariants(Target &target, bool retire)
{
    for (nvrhi::BindingSetHandle &set : target.lightSets)
    {
        if (retire && set != nullptr && frameContext != nullptr)
        {
            frameContext->Retire(set);
        }
        set = nullptr;
    }
    target.lightSet = nullptr;
}

void RhiRtDirectPass::ReleaseLightTarget(Target &target)
{
    ReleaseLightSetVariants(target, true);

    if (frameContext != nullptr)
    {
        if (target.gridBuildSet != nullptr)
        {
            frameContext->Retire(target.gridBuildSet);
        }
        if (target.gridObbWrap != nullptr)
        {
            frameContext->Retire(target.gridObbWrap);
        }
        if (target.gridObbStagingWrap != nullptr)
        {
            frameContext->Retire(target.gridObbStagingWrap);
        }

        for (nvrhi::BufferHandle &wrap : target.lightWraps)
        {
            if (wrap != nullptr)
            {
                frameContext->Retire(wrap);
            }
        }

        for (nvrhi::BufferHandle &wrap : target.lightStagingWraps)
        {
            if (wrap != nullptr)
            {
                frameContext->Retire(wrap);
            }
        }
    }

    for (nvrhi::BufferHandle &wrap : target.lightWraps)
    {
        wrap = nullptr;
    }

    for (nvrhi::BufferHandle &wrap : target.lightStagingWraps)
    {
        wrap = nullptr;
    }

    std::fill_n(target.lightHandles, std::size(target.lightHandles), VkBuffer(VK_NULL_HANDLE));
    std::fill_n(target.lightStagingHandles, std::size(target.lightStagingHandles), VkBuffer(VK_NULL_HANDLE));
    target.gridBuildSet = nullptr;
    target.gridObbWrap = nullptr;
    target.gridObbStagingWrap = nullptr;
    target.gridObbStagingHandle = VK_NULL_HANDLE;
    std::fill_n(target.gridBuildHandles, std::size(target.gridBuildHandles), VkBuffer(VK_NULL_HANDLE));
}

bool RhiRtDirectPass::PrepareTlasSet(Target &target, nvrhi::rt::IAccelStruct *pTopLevel)
{
    if (target.tlasSet != nullptr && target.topLevel == pTopLevel)
    {
        return true;
    }

    // The AS object is per frame slot and can be replaced when the scene changes; the set holds a
    // reference that keeps it alive, so the replaced one goes through the retire queue.
    if (target.tlasSet != nullptr)
    {
        frameContext->Retire(target.tlasSet);
    }
    target.tlasSet = nullptr;

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::RayTracingAccelStruct(BINDING_ACCELERATION_STRUCTURE_MAIN, pTopLevel));

    target.tlasSet = device->createBindingSet(setDesc, primaryPass->GetTlasLayout());

    if (target.tlasSet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the direct RT pass TLAS binding set");
        return false;
    }

    target.topLevel = pTopLevel;
    return true;
}

bool RhiRtDirectPass::PrepareUniformSet(Target &target, nvrhi::IBuffer *pUniformBuffer)
{
    if (target.uniformSet != nullptr && target.uniformBuffer == pUniformBuffer)
    {
        return true;
    }

    // The shader declares set 2 as ConstantBuffer<ShGlobalUniform>; the validation device refuses
    // such a binding on a buffer whose desc lacks isConstantBuffer (validation-device.cpp:1717-1723)
    // and on a volatile one (:1725-1730, which would also become a dynamic-offset binding the
    // static layout item cannot take).
    if (!pUniformBuffer->getDesc().isConstantBuffer || pUniformBuffer->getDesc().isVolatile)
    {
        if (!warnedBadUniform)
        {
            warnedBadUniform = true;
            LogMessage(print, "Warning: RHI: the direct RT pass needs the global uniform as a static constant-buffer wrap");
        }
        return false;
    }

    if (target.uniformSet != nullptr)
    {
        frameContext->Retire(target.uniformSet);
    }
    target.uniformSet = nullptr;

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::ConstantBuffer(BINDING_GLOBAL_UNIFORM, pUniformBuffer));

    target.uniformSet = device->createBindingSet(setDesc, primaryPass->GetUniformLayout());

    if (target.uniformSet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the direct RT pass uniform binding set");
        return false;
    }

    target.uniformBuffer = pUniformBuffer;
    return true;
}

bool RhiRtDirectPass::PrepareVertexDataSet(Target &target, const RhiRtPrimaryPass::VertexData &vertexData)
{
    nvrhi::IBuffer *const buffers[VERTEX_DATA_BUFFER_COUNT] =
    {
        vertexData.staticVertices,
        vertexData.dynamicVertices,
        vertexData.staticIndices,
        vertexData.dynamicIndices,
        vertexData.geometryInstances,
        vertexData.dynamicVerticesPrev,
        vertexData.prevDynamicIndices,
    };

    bool sameBuffers = target.vertexDataSet != nullptr;
    for (uint32_t i = 0; i < VERTEX_DATA_BUFFER_COUNT; i++)
    {
        sameBuffers = sameBuffers && target.vertexBuffers[i] == buffers[i];
    }

    if (sameBuffers)
    {
        return true;
    }

    // The backend asserts a non-zero structStride when a structured-buffer binding is written
    // (vulkan-resource-bindings.cpp:535-536) and the validation device refuses it too
    // (validation-device.cpp:1693-1699), so a wrap that lost its stride is a host-side setup error,
    // not a per-frame condition.
    for (uint32_t i = 0; i < VERTEX_DATA_BUFFER_COUNT; i++)
    {
        if (buffers[i]->getDesc().structStride == 0)
        {
            if (!warnedBadVertexData)
            {
                warnedBadVertexData = true;
                LogMessage(print, "Warning: RHI: the direct RT pass vertex-data buffers need a non-zero structStride");
            }
            return false;
        }
    }

    if (target.vertexDataSet != nullptr)
    {
        frameContext->Retire(target.vertexDataSet);
    }
    target.vertexDataSet = nullptr;

    nvrhi::BindingSetDesc setDesc;
    for (uint32_t i = 0; i < VERTEX_DATA_BUFFER_COUNT; i++)
    {
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(VERTEX_DATA_BINDINGS[i], buffers[i]));
    }

    target.vertexDataSet = device->createBindingSet(setDesc, primaryPass->GetVertexDataLayout());

    if (target.vertexDataSet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the direct RT pass vertex-data binding set");
        return false;
    }

    for (uint32_t i = 0; i < VERTEX_DATA_BUFFER_COUNT; i++)
    {
        target.vertexBuffers[i] = buffers[i];
    }

    return true;
}

bool RhiRtDirectPass::PrepareLightBuffersForFrame(nvrhi::ICommandList *pCommandList, uint32_t frameIndex,
                                                  uint32_t frameId, uint32_t lightStatsMode,
                                                  nvrhi::IBuffer *pUniformBuffer)
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return false;
    }

    if (lightSetPrepared[frameIndex] && lightSetPreparedFrame[frameIndex] == frameId)
    {
        if (lightVolumeLocalUploadPending && lightVolumeLocalBuf != nullptr && pCommandList != nullptr)
        {
            pCommandList->writeBuffer(
                lightVolumeLocalBuf, &lightVolumeGpuLocalUpload[0][0],
                sizeof(lightVolumeGpuLocalUpload), 0u);
            lightVolumeLocalUploadPending = false;
        }
        return true;
    }

    if (!PrepareLightSet(pCommandList, targets[frameIndex], frameIndex, frameId, lightStatsMode))
    {
        return false;
    }

    if (pUniformBuffer != nullptr)
    {
        PrepareUniformSet(targets[frameIndex], pUniformBuffer);
    }

    if (primaryPass != nullptr)
    {
        primaryPass->PrepareAsyncRayStatsSet(frameIndex);
    }

    textureTable->TrackPendingTextures(pCommandList);
    return true;
}

void RhiRtDirectPass::DispatchLightGridIfDirty(nvrhi::ICommandList *pCommandList, uint32_t frameIndex,
                                               uint32_t frameId)
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT || pCommandList == nullptr)
    {
        return;
    }

    subpassTimers.Begin(pCommandList, rhi::IDTECH8_TIMER_LIGHT_GRID);
    if (gridBuildPipeline != nullptr && PrepareGridBuildSet(targets[frameIndex]))
    {
        const bool gridEnabled = lightManager->IsFinalizedGridEnabled();
        const uint64_t gridRevision = lightManager->GetFinalizedGridRevision();
        if (!gridEnabled)
        {
            if (!gpuGridDisabledCleared)
            {
                BuildLightGrid(pCommandList, frameIndex);
                gpuGridDisabledCleared = true;
                builtGridRevision = 0;
            }
        }
        else if (builtGridRevision != gridRevision)
        {
            BuildLightGrid(pCommandList, frameIndex);
            builtGridRevision = gridRevision;
            gpuGridDisabledCleared = false;
        }
    }
    subpassTimers.End(pCommandList, rhi::IDTECH8_TIMER_LIGHT_GRID);

    lightSetPrepared[frameIndex] = true;
    lightSetPreparedFrame[frameIndex] = frameId;
}

bool RhiRtDirectPass::EnsureLightSet(nvrhi::ICommandList *pCommandList, uint32_t frameIndex,
                                     uint32_t frameId, uint32_t lightStatsMode,
                                     nvrhi::IBuffer *pUniformBuffer)
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return false;
    }

    if (lightSetPrepared[frameIndex] && lightSetPreparedFrame[frameIndex] == frameId)
    {
        return true;
    }

    if (!PrepareLightBuffersForFrame(pCommandList, frameIndex, frameId, lightStatsMode, pUniformBuffer))
    {
        return false;
    }

    DispatchLightGridIfDirty(pCommandList, frameIndex, frameId);
    return true;
}

bool RhiRtDirectPass::PrepareLightSet(nvrhi::ICommandList *pCommandList, Target &target,
                                      uint32_t frameIndex, uint32_t frameId, uint32_t lightStatsMode)
{
    lightManager->EnsureLightStatsAllocated(lightStatsMode != 0 &&
                                            lightManager->GetLightStatsClusterTarget() > 0u);
    const LightManager::Buffers buffers = lightManager->GetBuffers();
    const VkBuffer rawBuffers[LIGHT_BUFFER_COUNT] =
    {
        buffers.lights,
        buffers.listOffsets,
        buffers.listLights,
        buffers.lightStats,
        buffers.clusterSkyVis,
        buffers.dtalMembers,
        buffers.tailOffsets,
        buffers.tailEntries,
        buffers.gridOffsets,
        buffers.gridIds,
        buffers.gridHeader,
        buffers.gridSources,
        buffers.gridCounts,
        buffers.gridTail,
        buffers.prevToCur,
    };

    for (uint32_t i = 0; i < LIGHT_BUFFER_COUNT; i++)
    {
        if (rawBuffers[i] == VK_NULL_HANDLE)
        {
            if (!warnedMissingLights)
            {
                warnedMissingLights = true;
                LogMessage(print, "Warning: RHI: the direct RT pass got no engine light buffer, the trace is skipped");
            }
            return false;
        }
    }

    bool buffersChanged = false;
    for (uint32_t i = 0; i < LIGHT_BUFFER_COUNT; i++)
    {
        buffersChanged = buffersChanged || target.lightHandles[i] != rawBuffers[i];
    }

    if (buffersChanged)
    {
        // A changed statistics buffer is a buffer whose counters this pass never zeroed, so the
        // fill mirror starts over; the engine's own statsClusterCleared belongs to ResetLightStats
        // and cannot be read here. A release that only dropped the wraps (a resize) re-wraps the
        // same buffer, and the mirror stays valid.
        if (target.lightHandles[LIGHT_STATS_BUFFER_INDEX] != rawBuffers[LIGHT_STATS_BUFFER_INDEX])
        {
            std::memset(statsClusterCleared, 0, sizeof(statsClusterCleared));
        }

        // A light buffer handle changed (the engine re-created its buffers): the wraps, the set
        // over them and this slot's copy sources are retired and rebuilt from the new handles.
        ReleaseLightTarget(target);

        for (uint32_t i = 0; i < LIGHT_BUFFER_COUNT; i++)
        {
            const std::string debugName = std::string("RhiRtDirectPass ") +
                                          LIGHT_BUFFER_DEBUG_NAMES[i] +
                                          " frame " + std::to_string(frameIndex);

            const uint64_t byteSizeOverride =
                lightManager->GetBufferByteSizeOverride(LIGHT_BUFFER_BINDINGS[i].binding, buffers);
            target.lightWraps[i] = device->createHandleForNativeBuffer(
                nvrhi::ObjectTypes::VK_Buffer,
                nvrhi::Object(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(rawBuffers[i]))),
                MakeLightBufferDesc(LIGHT_BUFFER_BINDINGS[i], debugName, byteSizeOverride));

            if (target.lightWraps[i] == nullptr)
            {
                LogMessage(print, "Warning: RHI: failed to wrap an engine light buffer for the direct RT pass");
                ReleaseLightTarget(target);
                return false;
            }
        }

        std::copy_n(rawBuffers, LIGHT_BUFFER_COUNT, target.lightHandles);
    }

    if (!CreateTargetLightSet(target) || !RecordFrameLightCopies(pCommandList, target, frameIndex))
    {
        return false;
    }

    ClearPendingOwnedLightBuffers(pCommandList);

    if (dirtyDynamicAabbCount > 0u && dirtyAabbsBuf != nullptr)
    {
        pCommandList->writeBuffer(
            dirtyAabbsBuf, dirtyDynamicAabbs,
            size_t(dirtyDynamicAabbCount) * sizeof(rhi::RhiAccelStructs::DirtyDynamicAabb), 0u);
    }

    // The statistics fill, on the same wrap the set binds and with the range the legacy
    // ResetLightStats fills. It is the second thing this pass adds to the list before the
    // dispatch that both reads the counters of slot frameId - 1 and accumulates into slot
    // frameId; setRayTracingState is what commits the barriers that order it against them.
    RecordLightStatsFill(pCommandList, target, buffers.lightStats, frameIndex, frameId, lightStatsMode);

    return true;
}

bool RhiRtDirectPass::CreatePassLayouts()
{
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::AllRayTracing;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setShaderResourceOffset(0)
                                   .setUnorderedAccessViewOffset(0));

        for (uint32_t i = 0; i < FRAMEBUFFER_BINDING_COUNT; i++)
        {
            const uint32_t rawBinding = GetFramebufferRawBinding(FRAMEBUFFER_BINDINGS[i]);

            desc.addItem(FRAMEBUFFER_BINDINGS[i].isUAV
                             ? nvrhi::BindingLayoutItem::Texture_UAV(rawBinding)
                             : nvrhi::BindingLayoutItem::Texture_SRV(rawBinding));
        }

        framebufferLayout = device->createBindingLayout(desc);
    }
    for (uint32_t idx = 0u; idx < rhi::LIGHT_SET_ACCESS_COUNT; idx++)
    {
        const auto access = static_cast<rhi::LightSetAccess>(idx);
        lightLayouts[idx] = device->createBindingLayout(BuildLightLayoutDesc(access));
    }
    lightLayout = lightLayouts[static_cast<uint32_t>(rhi::LightSetConsumer::LightVolume)];

    bool allLightLayoutsCreated = lightLayout != nullptr;
    for (const nvrhi::BindingLayoutHandle &layout : lightLayouts)
    {
        allLightLayoutsCreated = allLightLayoutsCreated && (layout != nullptr);
    }

    if (framebufferLayout == nullptr || !allLightLayoutsCreated)
    {
        LogMessage(print, "Warning: RHI: failed to create a direct RT pass binding layout");
        return false;
    }

    return CreateGridBuildPipeline() && CreateIdTech8PassBuffers();
}

bool RhiRtDirectPass::ValidateRenderInputs(nvrhi::rt::IAccelStruct *pTopLevel,
                                           const Framebuffers *pFramebuffers,
                                           nvrhi::IBuffer *pUniformBuffer,
                                           const RhiRtPrimaryPass::VertexData &vertexData)
{
    if (restirRequested && !restirEnabled)
    {
        if (!warnedRestirUnavailable)
        {
            warnedRestirUnavailable = true;
            LogMessage(print, "Warning: RHI: the ReSTIR reservoir is unavailable, the direct trace is skipped");
        }
        return false;
    }

    if (pTopLevel == nullptr)
    {
        if (!warnedMissingTopLevel)
        {
            warnedMissingTopLevel = true;
            LogMessage(print, "Warning: RHI: the direct RT pass got no top-level acceleration structure, the trace is skipped");
        }
        return false;
    }

    if (pFramebuffers == nullptr)
    {
        if (!warnedMissingFramebuffers)
        {
            warnedMissingFramebuffers = true;
            LogMessage(print, "Warning: RHI: the direct RT pass got no engine framebuffers, the trace is skipped");
        }
        return false;
    }

    if (pUniformBuffer == nullptr)
    {
        if (!warnedMissingUniform)
        {
            warnedMissingUniform = true;
            LogMessage(print, "Warning: RHI: the direct RT pass got no global uniform, the trace is skipped");
        }
        return false;
    }

    if (!vertexData.IsComplete())
    {
        if (!warnedMissingVertexData)
        {
            warnedMissingVertexData = true;
            LogMessage(print, "Warning: RHI: the direct RT pass got no vertex-data buffers, the trace is skipped");
        }
        return false;
    }

    return true;
}

bool RhiRtDirectPass::CreateTargetLightSet(Target &target)
{
    if (target.lightSet != nullptr)
    {
        return true;
    }

    const std::pair<uint32_t, nvrhi::IBuffer *> ownedBuffers[] =
    {
        { BINDING_LIGHT_SOURCES_Q2_RESTIR_RESERVOIRS,       restirReservoir.Get() },
        { BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_PROBES,     lightVolumeProbes.Get() },
        { BINDING_LIGHT_SOURCES_Q2_RADIANCE_CACHE,          radianceCache.Get() },
        { BINDING_LIGHT_SOURCES_Q2_RADIANCE_CACHE_ACTIVE,   radianceCacheActiveTags.Get() },
        { BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_HITS,       lightVolumeHits.Get() },
        { BINDING_LIGHT_SOURCES_Q2_TRANSPARENCY_FROXELS,    transparencyFroxels.Get() },
        { BINDING_LIGHT_SOURCES_Q2_WRC_ACTIVE_CELLS,        wrcActiveCells.Get() },
        { BINDING_LIGHT_SOURCES_Q2_WRC_INDIRECT_ARGS,       wrcIndirectArgs.Get() },
        { BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_LOCAL,      lightVolumeLocalBuf.Get() },
        { BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_DIRTY_AABBS, dirtyAabbsBuf.Get() },
    };
    const std::pair<uint32_t, nvrhi::ITexture *> ownedTextures[] =
    {
        { BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_COLOR, lightVolumeOctaColor.Get() },
        { BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_VIS,   lightVolumeOctaVis.Get() },
    };

    for (uint32_t idx = 0u; idx < rhi::LIGHT_SET_ACCESS_COUNT; idx++)
    {
        const auto access = static_cast<rhi::LightSetAccess>(idx);
        nvrhi::BindingSetDesc setDesc;

        for (uint32_t i = 0u; i < LIGHT_BUFFER_COUNT; i++)
        {
            const uint32_t binding = LIGHT_BUFFER_BINDINGS[i].binding;
            const bool isUav = rhi::LightSetBindingIsUav(access, binding);
            setDesc.addItem(isUav ? nvrhi::BindingSetItem::StructuredBuffer_UAV(binding, target.lightWraps[i])
                                  : nvrhi::BindingSetItem::StructuredBuffer_SRV(binding, target.lightWraps[i]));
        }

        for (const auto &[binding, buffer] : ownedBuffers)
        {
            const bool isUav = rhi::LightSetBindingIsUav(access, binding);
            setDesc.addItem(isUav ? nvrhi::BindingSetItem::StructuredBuffer_UAV(binding, buffer)
                                  : nvrhi::BindingSetItem::StructuredBuffer_SRV(binding, buffer));
        }

        for (const auto &[binding, texture] : ownedTextures)
        {
            const bool isUav = rhi::LightSetBindingIsUav(access, binding);
            setDesc.addItem(isUav ? nvrhi::BindingSetItem::Texture_UAV(binding, texture)
                                  : nvrhi::BindingSetItem::Texture_SRV(binding, texture));
        }

        target.lightSets[idx] = device->createBindingSet(setDesc, lightLayouts[idx]);
        if (target.lightSets[idx] == nullptr)
        {
            ReleaseLightSetVariants(target, true);
            LogMessage(print, "Warning: RHI: failed to create the direct RT pass light-source binding set");
            return false;
        }
    }

    target.lightSet = target.lightSets[static_cast<uint32_t>(rhi::LightSetConsumer::LightVolume)];
    return true;
}

bool RhiRtDirectPass::RecordFrameLightCopies(nvrhi::ICommandList *pCommandList, Target &target,
                                             uint32_t frameIndex)
{
    const LightManager::FrameCopies copies = lightManager->GetFrameCopies(frameIndex);
    const LightManager::Copy copyItems[LIGHT_COPY_COUNT] =
    {
        copies.lights,
        copies.listOffsets,
        copies.listLights,
        copies.clusterSkyVis,
        copies.dtalMembers,
        copies.tailOffsets,
        copies.tailEntries,
        copies.gridHeader,
        copies.gridSources,
        copies.prevToCur,
    };

    for (uint32_t i = 0; i < LIGHT_COPY_COUNT; i++)
    {
        const LightManager::Copy &copy = copyItems[i];

        if (copy.size == 0)
        {
            continue;
        }

        if (copy.staging == VK_NULL_HANDLE)
        {
            if (!warnedMissingLightStaging)
            {
                warnedMissingLightStaging = true;
                LogMessage(print, "Warning: RHI: the direct RT pass got no light-staging buffer, the trace is skipped");
            }
            return false;
        }

        const uint32_t bufferIndex = LIGHT_COPY_BUFFER_INDICES[i];

        if (target.lightStagingHandles[i] != copy.staging)
        {
            if (target.lightStagingWraps[i] != nullptr)
            {
                frameContext->Retire(target.lightStagingWraps[i]);
            }

            target.lightStagingHandles[i] = VK_NULL_HANDLE;
            target.lightStagingWraps[i] = nullptr;

            const std::string debugName = std::string("RhiRtDirectPass ") +
                                          LIGHT_BUFFER_DEBUG_NAMES[bufferIndex] +
                                          " staging frame " + std::to_string(frameIndex);

            target.lightStagingWraps[i] = device->createHandleForNativeBuffer(
                nvrhi::ObjectTypes::VK_Buffer,
                nvrhi::Object(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(copy.staging))),
                MakeCopySourceBufferDesc(copy.bufferSize > 0 ? uint64_t(copy.bufferSize)
                                                             : LIGHT_BUFFER_BINDINGS[bufferIndex].byteSize,
                                         debugName));

            if (target.lightStagingWraps[i] == nullptr)
            {
                LogMessage(print, "Warning: RHI: failed to wrap an engine light-staging buffer for the direct RT pass");
                return false;
            }

            target.lightStagingHandles[i] = copy.staging;
        }

        pCommandList->copyBuffer(target.lightWraps[bufferIndex], 0, target.lightStagingWraps[i], 0, copy.size);
    }

    RecordFrameGridObbCopy(pCommandList, target, copies.gridObbs.staging, copies.gridObbs.size, frameIndex);
    lightManager->ConsumeFrameCopies(frameIndex);
    return true;
}

void RhiRtDirectPass::RecordFrameGridObbCopy(nvrhi::ICommandList *pCommandList, Target &target,
                                             VkBuffer obbStaging, uint64_t obbCopySize,
                                             uint32_t frameIndex)
{
    const VkBuffer gridObbsDevice = lightManager->GetBuffers().gridObbs;
    if (gridObbsDevice != VK_NULL_HANDLE && target.gridBuildHandles[6] != gridObbsDevice)
    {
        if (target.gridObbWrap != nullptr && frameContext != nullptr)
        {
            frameContext->Retire(target.gridObbWrap);
        }
        const LightBufferBinding obbBinding = {
            0u, false,
            uint64_t(sizeof(ShLightGridObb)) * Q2_LIGHT_GRID_SOURCE_CAPACITY,
            static_cast<uint32_t>(sizeof(ShLightGridObb)),
        };
        target.gridObbWrap = device->createHandleForNativeBuffer(
            nvrhi::ObjectTypes::VK_Buffer,
            nvrhi::Object(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(gridObbsDevice))),
            MakeLightBufferDesc(obbBinding, "RhiRtDirectPass q2 light grid obbs frame " + std::to_string(frameIndex)));
    }

    if (obbCopySize == 0 || target.gridObbWrap == nullptr || obbStaging == VK_NULL_HANDLE)
    {
        return;
    }

    if (target.gridObbStagingHandle != obbStaging)
    {
        if (target.gridObbStagingWrap != nullptr && frameContext != nullptr)
        {
            frameContext->Retire(target.gridObbStagingWrap);
        }
        target.gridObbStagingWrap = device->createHandleForNativeBuffer(
            nvrhi::ObjectTypes::VK_Buffer,
            nvrhi::Object(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(obbStaging))),
            MakeCopySourceBufferDesc(uint64_t(sizeof(ShLightGridObb)) * Q2_LIGHT_GRID_SOURCE_CAPACITY,
                                     "RhiRtDirectPass q2 light grid obbs staging frame " + std::to_string(frameIndex)));
        target.gridObbStagingHandle = target.gridObbStagingWrap != nullptr ? obbStaging : VK_NULL_HANDLE;
    }
    if (target.gridObbStagingWrap != nullptr)
    {
        pCommandList->copyBuffer(target.gridObbWrap, 0, target.gridObbStagingWrap, 0, obbCopySize);
    }
}

bool RhiRtDirectPass::CreateGridBuildPipeline()
{
    nvrhi::BindingLayoutDesc desc;
    desc.visibility = nvrhi::ShaderType::Compute;
    desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                               .setShaderResourceOffset(0)
                               .setUnorderedAccessViewOffset(0));
    desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0));
    desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1));
    desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(2));
    desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(3));
    desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(4));
    desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(5));
    desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(6));

    gridBuildLayout = device->createBindingLayout(desc);

    if (gridBuildLayout == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the GPU light-grid binding layout");
        return false;
    }

    nvrhi::ShaderHandle gridBuildShader;

    if (LoadShader("CmBuildLightGrid.comp.spv", nvrhi::ShaderType::Compute, gridBuildShader))
    {
        nvrhi::ComputePipelineDesc computeDesc;
        computeDesc.CS = gridBuildShader;
        computeDesc.bindingLayouts.push_back(gridBuildLayout);
        gridBuildPipeline = rhi::createComputePipeline(device, computeDesc, "RhiRtDirectPass grid build");
    }

    if (gridBuildPipeline == nullptr)
    {
        LogMessage(print, "Warning: RHI: the GPU light-grid builder is unavailable; the CPU grid publication stays active");
    }

    return true;
}

bool RhiRtDirectPass::PrepareGridBuildSet(Target &target)
{
    const LightManager::Buffers buffers = lightManager->GetBuffers();
    const VkBuffer rawHandles[7] =
    {
        buffers.gridHeader,
        buffers.gridSources,
        buffers.gridOffsets,
        buffers.gridIds,
        buffers.gridCounts,
        buffers.gridTail,
        buffers.gridObbs,
    };

    for (uint32_t i = 0; i < 7; i++)
    {
        if (rawHandles[i] == VK_NULL_HANDLE)
        {
            return false;
        }
    }
    if (target.gridObbWrap == nullptr)
    {
        return false;
    }

    bool changed = false;

    for (uint32_t i = 0; i < 7; i++)
    {
        changed = changed || target.gridBuildHandles[i] != rawHandles[i];
    }

    if (changed)
    {
        if (target.gridBuildSet != nullptr && frameContext != nullptr)
        {
            frameContext->Retire(target.gridBuildSet);
        }

        target.gridBuildSet = nullptr;
        std::copy_n(rawHandles, std::size(rawHandles), target.gridBuildHandles);
    }

    if (target.gridBuildSet == nullptr)
    {
        nvrhi::BindingSetDesc desc;
        desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, target.lightWraps[10]));
        desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1, target.lightWraps[11]));
        desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(2, target.lightWraps[8]));
        desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(3, target.lightWraps[9]));
        desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(4, target.lightWraps[12]));
        desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(5, target.lightWraps[13]));
        desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(6, target.gridObbWrap));

        target.gridBuildSet = device->createBindingSet(desc, gridBuildLayout);

        if (target.gridBuildSet == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the GPU light-grid binding set");
            return false;
        }
    }

    return true;
}

void RhiRtDirectPass::BuildLightGrid(nvrhi::ICommandList *pCommandList, uint32_t frameIndex)
{
    Target &target = targets[frameIndex];

    if (gridBuildPipeline == nullptr || target.gridBuildSet == nullptr)
    {
        return;
    }

    // The tail-pool allocator word (gridIds[Q2_LIGHT_GRID_TAIL_POOL_BASE]) starts every build at 0;
    // the automatic barriers order this copy against the previous readers and the build's atomics.
    static_assert(uint64_t(Q2_LIGHT_GRID_TAIL_POOL_BASE) ==
                      uint64_t(Q2_LIGHT_GRID_CELLS) * Q2_LIGHT_GRID_MAX_IDS_PER_CELL,
                  "the tail pool follows the per-cell fast lists in gridIds");
    const uint32_t poolCounterReset[4] = {};
    pCommandList->writeBuffer(target.lightWraps[9], poolCounterReset, sizeof(poolCounterReset),
                              uint64_t(Q2_LIGHT_GRID_TAIL_POOL_BASE) * sizeof(uint32_t));

    nvrhi::ComputeState state;
    state.pipeline = gridBuildPipeline;
    state.addBindingSet(target.gridBuildSet);
    pCommandList->setComputeState(state);

    static_assert(Q2_LIGHT_GRID_CASCADES == 8u && Q2_LIGHT_GRID_CELLS == 8u * 16u * 16u * 16u,
                  "CmBuildLightGrid [numthreads(4,4,4)] expects 4x4x32 workgroups");
    pCommandList->dispatch(4u, 4u, 32u);
    gridBuildDispatchCount++;
}

void RhiRtDirectPass::SetCubemapSource(RhiRtIndirectPass *pIndirectPass)
{
    cubemapSource = pIndirectPass;
    volumeIntegratePipeline = nullptr;
    if (created && cubemapSource != nullptr)
    {
        CreateVolumeIntegratePipeline();
    }
}

void RhiRtDirectPass::CreateVolumeTracePipeline()
{
    if (device == nullptr || primaryPass == nullptr || lightLayout == nullptr)
    {
        return;
    }

    if (volumeTraceShader == nullptr &&
        !LoadShader("CmLightVolumeTrace.comp.spv", nvrhi::ShaderType::Compute, volumeTraceShader))
    {
        return;
    }

    nvrhi::ComputePipelineDesc desc;
    desc.CS = volumeTraceShader;
    desc.bindingLayouts.push_back(primaryPass->GetTlasLayout());       // 0
    desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());       // 1
    desc.bindingLayouts.push_back(primaryPass->GetUniformLayout());    // 2
    desc.bindingLayouts.push_back(primaryPass->GetVertexDataLayout()); // 3
    desc.bindingLayouts.push_back(textureTable->GetLayout());          // 4
    desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());       // 5
    desc.bindingLayouts.push_back(lightLayout);                        // 6
    desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());       // 7
    desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());       // 8
    desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());       // 9
    desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());       // 10
    desc.bindingLayouts.push_back(primaryPass->GetRayStatsLayout());   // 11
    volumeTracePipeline = rhi::createComputePipeline(
        device, desc, "RhiRtDirectPass light-volume trace");
}

void RhiRtDirectPass::CreateVolumeIntegratePipeline()
{
    if (device == nullptr || primaryPass == nullptr || lightLayout == nullptr || cubemapSource == nullptr ||
        cubemapSource->GetCubemapLayout() == nullptr || cubemapSource->GetRenderCubemapLayout() == nullptr)
    {
        return;
    }

    if (volumeIntegrateShader == nullptr &&
        !LoadShader("CmLightVolumeIntegrate.comp.spv", nvrhi::ShaderType::Compute, volumeIntegrateShader))
    {
        return;
    }

    nvrhi::ComputePipelineDesc desc;
    desc.CS = volumeIntegrateShader;
    desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());            // 0
    desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());            // 1
    desc.bindingLayouts.push_back(primaryPass->GetUniformLayout());         // 2
    desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());            // 3
    desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());            // 4
    desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());            // 5
    desc.bindingLayouts.push_back(lightLayout);                             // 6
    desc.bindingLayouts.push_back(cubemapSource->GetCubemapLayout());       // 7
    desc.bindingLayouts.push_back(cubemapSource->GetRenderCubemapLayout()); // 8
    volumeIntegratePipeline = rhi::createComputePipeline(
        device, desc, "RhiRtDirectPass light-volume integrate");
}

void RhiRtDirectPass::CreateVolumeComputePipelines()
{
    if (LoadShader("CmPrepareWrcIndirect.comp.spv", nvrhi::ShaderType::Compute, volumePrepareIndirectShader))
    {
        nvrhi::ComputePipelineDesc desc;
        desc.CS = volumePrepareIndirectShader;
        for (uint32_t s = 0; s < 6u; s++)
        {
            desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());
        }
        desc.bindingLayouts.push_back(lightLayout);
        volumePrepareIndirectPipeline = rhi::createComputePipeline(
            device, desc, "RhiRtDirectPass prepare wrc indirect");
    }

    if (cloudShadowBinding.GetLayout() != nullptr &&
        LoadShader("CmLightVolumeShade.comp.spv", nvrhi::ShaderType::Compute, volumeShadeShader))
    {
        nvrhi::ComputePipelineDesc desc;
        desc.CS = volumeShadeShader;
        desc.bindingLayouts.push_back(primaryPass->GetTlasLayout());       // 0
        desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());       // 1
        desc.bindingLayouts.push_back(primaryPass->GetUniformLayout());    // 2
        desc.bindingLayouts.push_back(primaryPass->GetVertexDataLayout()); // 3
        desc.bindingLayouts.push_back(textureTable->GetLayout());          // 4
        desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());       // 5
        desc.bindingLayouts.push_back(lightLayout);                        // 6
        desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());       // 7
        desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());       // 8
        desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());       // 9
        desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());       // 10
        desc.bindingLayouts.push_back(primaryPass->GetRayStatsLayout());   // 11
        desc.bindingLayouts.push_back(cloudShadowBinding.GetLayout());     // 12
        volumeShadePipeline = rhi::createComputePipeline(
            device, desc, "RhiRtDirectPass light-volume shade");
    }

    CreateVolumeTracePipeline();
    if (cubemapSource != nullptr)
    {
        CreateVolumeIntegratePipeline();
    }
}

bool RhiRtDirectPass::EnsureTransparencyFroxelsCapacity(uint32_t desiredProbes)
{
    if (!created || device == nullptr || desiredProbes == 0u || desiredProbes == allocatedFroxelProbes)
    {
        return true;
    }

    nvrhi::BufferHandle nextBuffer;
    if (!CreateUavBuffer(uint64_t(desiredProbes) * sizeof(TransparencyFroxelProbe),
                         static_cast<uint32_t>(sizeof(TransparencyFroxelProbe)),
                         "RhiRtDirectPass transparency froxels", nextBuffer))
    {
        return false;
    }

    if (transparencyFroxels != nullptr && frameContext != nullptr)
    {
        frameContext->Retire(transparencyFroxels);
    }

    transparencyFroxels = nextBuffer;
    allocatedFroxelProbes = desiredProbes;
    transparencyFroxelsClearPending = true;
    InvalidateLightSets();
    return true;
}

void RhiRtDirectPass::ConfigureTransparencyFroxels(bool enabled, uint32_t probeCount)
{
    transparencyFroxelsEnabled = enabled;
    transparencyFroxelProbeCount = std::clamp(probeCount, 1u, TransparencyFroxelVolume::kHighProbeCount);
    EnsureTransparencyFroxelsCapacity(enabled ? transparencyFroxelProbeCount : 1u);
}

bool RhiRtDirectPass::ConfigureRestir(uint32_t width, uint32_t height, bool enabled)
{
    if (!created || device == nullptr)
    {
        return false;
    }

    restirRequested = enabled;

    const uint32_t targetW = (enabled && width > 0 && height > 0) ? width : 0;
    const uint32_t targetH = targetW != 0 ? height : 0;
    const bool wantsFull = targetW != 0;

    if (restirReservoir != nullptr && restirEnabled == wantsFull &&
        restirWidth == targetW && restirHeight == targetH)
    {
        return true;
    }

    const uint64_t desiredElements = wantsFull ? uint64_t(targetW) * targetH * 2u : 2u;

    if (!CreateRestirReservoir(desiredElements))
    {
        restirEnabled = false;
        restirWidth = 0;
        restirHeight = 0;
        InvalidateLightSets();
        return false;
    }

    restirEnabled = wantsFull;
    restirWidth = targetW;
    restirHeight = targetH;
    InvalidateLightSets();
    return true;
}

bool RhiRtDirectPass::CreateRestirReservoir(uint64_t elementCount)
{
    if (elementCount == 0u)
    {
        return false;
    }

    nvrhi::BufferDesc desc;
    desc.byteSize = elementCount * sizeof(RestirReservoir);
    desc.structStride = static_cast<uint32_t>(sizeof(RestirReservoir));
    desc.canHaveUAVs = true;
    desc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    desc.keepInitialState = true;
    desc.debugName = "RhiRtDirectPass restir reservoirs";

    nvrhi::BufferHandle createdBuffer = rhi::createBuffer(device, desc, desc.debugName);

    if (createdBuffer == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the direct-light ReSTIR reservoir buffer");
        return false;
    }

    ReleaseRestirReservoir();

    restirReservoir = createdBuffer;
    restirReservoirElements = elementCount;
    restirReservoirClearPending = true;
    return true;
}

void RhiRtDirectPass::ReleaseRestirReservoir()
{
    if (restirReservoir != nullptr && frameContext != nullptr)
    {
        frameContext->Retire(restirReservoir);
    }

    restirReservoir = nullptr;
    restirReservoirElements = 0;
    restirReservoirClearPending = false;
}

void RhiRtDirectPass::InvalidateLightSets()
{
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        ReleaseLightSetVariants(targets[i], true);

        lightSetPrepared[i] = false;
        lightSetPreparedFrame[i] = 0;
    }
    builtGridRevision = 0;
    gpuGridDisabledCleared = false;
}

bool RhiRtDirectPass::CreateUavBuffer(uint64_t byteSize, uint32_t stride, const char *pDebugName,
                                      nvrhi::BufferHandle &outBuffer)
{
    nvrhi::BufferDesc desc;
    desc.byteSize = byteSize;
    desc.structStride = stride;
    desc.canHaveUAVs = true;
    desc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    desc.keepInitialState = true;
    desc.debugName = pDebugName;

    outBuffer = rhi::createBuffer(device, desc, pDebugName);

    if (outBuffer == nullptr)
    {
        LogMessage(print, std::string("Warning: RHI: failed to create ") + pDebugName);
        return false;
    }

    return true;
}

bool RhiRtDirectPass::EnsureLightVolumeHitsCapacity(uint64_t desiredHitCount)
{
    const uint64_t clampedCount = std::max<uint64_t>(desiredHitCount, 1ull);
    const uint64_t desiredBytes = clampedCount * LIGHT_VOLUME_HIT_STRIDE;

    if (!created || device == nullptr || desiredBytes == lightVolumeHitsByteSize)
    {
        return true;
    }

    nvrhi::BufferHandle nextBuffer;
    if (!CreateUavBuffer(desiredBytes, LIGHT_VOLUME_HIT_STRIDE,
                         "RhiRtDirectPass light-volume hit records", nextBuffer))
    {
        return false;
    }

    if (lightVolumeHits != nullptr && frameContext != nullptr)
    {
        frameContext->Retire(lightVolumeHits);
    }

    lightVolumeHits = nextBuffer;
    lightVolumeHitsByteSize = desiredBytes;
    lightVolumeHitsClearPending = true;
    InvalidateLightSets();
    return true;
}

bool RhiRtDirectPass::EnsureOctahedralAtlasCapacity(uint32_t localCount)
{
    if (device == nullptr)
    {
        return false;
    }

    const uint32_t clampedLocal = std::min(localCount, LightVolume::kMaxActiveLocalSlots);
    const uint32_t requestedSlots = std::min<uint32_t>(
        LightVolume::kMaxActiveLocalSlots,
        std::max<uint32_t>(OCTA_LOCAL_CHUNK, ((clampedLocal + OCTA_LOCAL_CHUNK - 1u) / OCTA_LOCAL_CHUNK) * OCTA_LOCAL_CHUNK));
    if (requestedSlots <= lightVolumeOctaLocalSlots &&
        lightVolumeOctaColor != nullptr && lightVolumeOctaVis != nullptr)
    {
        return true;
    }

    const uint32_t totalProbes = LightVolume::kCascadeProbeCount +
                                 requestedSlots * LightVolume::kProbesPerLocalVolume;
    const uint32_t rows = (totalProbes + LightVolume::kOctaProbesPerRow - 1u) / LightVolume::kOctaProbesPerRow;
    const uint32_t atlasWidth = LightVolume::kOctaProbesPerRow * LightVolume::kOctaTileStride;
    const uint32_t atlasHeight = rows * LightVolume::kOctaTileStride;

    nvrhi::TextureDesc colorDesc;
    colorDesc.width = atlasWidth;
    colorDesc.height = atlasHeight;
    colorDesc.format = nvrhi::Format::R32_UINT;
    colorDesc.dimension = nvrhi::TextureDimension::Texture2D;
    colorDesc.isUAV = true;
    colorDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    colorDesc.keepInitialState = true;
    colorDesc.debugName = "RhiRtDirectPass light-volume octa color";

    nvrhi::TextureDesc visDesc = colorDesc;
    visDesc.format = nvrhi::Format::RG16_FLOAT;
    visDesc.debugName = "RhiRtDirectPass light-volume octa vis";

    nvrhi::TextureHandle nextColor = device->createTexture(colorDesc);
    nvrhi::TextureHandle nextVis = device->createTexture(visDesc);
    if (nextColor == nullptr || nextVis == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create octahedral light-volume atlas textures");
        return false;
    }

    if (lightVolumeOctaColor != nullptr && frameContext != nullptr)
    {
        frameContext->Retire(lightVolumeOctaColor);
    }
    if (lightVolumeOctaVis != nullptr && frameContext != nullptr)
    {
        frameContext->Retire(lightVolumeOctaVis);
    }

    lightVolumeOctaColor = nextColor;
    lightVolumeOctaVis = nextVis;
    lightVolumeOctaLocalSlots = requestedSlots;
    lightVolumeAtlasWidth = atlasWidth;
    lightVolumeAtlasHeight = atlasHeight;
    lightVolumeMaxAllocatedProbes = totalProbes;
    lightVolumeOctaClearPending = true;
    lightVolumeClearPending = true;
    InvalidateLightSets();
    return true;
}

bool RhiRtDirectPass::CreateIdTech8PassBuffers()
{
    static_assert(TransparencyFroxelVolume::kDimX == 96u &&
                  TransparencyFroxelVolume::kDimY == 54u &&
                  TransparencyFroxelVolume::kDimZ == 48u &&
                  TransparencyFroxelVolume::kProbeCount == 96u * 54u * 48u,
                  "RhiRtDirectPass.h default probe count must match frustum medium froxel tier");

    if (!CreateRestirReservoir(2u))
    {
        return false;
    }

    struct CoreUavSpec
    {
        uint64_t byteSize;
        uint32_t stride;
        const char *debugName;
        nvrhi::BufferHandle RhiRtDirectPass::*target;
    };
    static const CoreUavSpec kCoreUavs[] = {
        { uint64_t(LIGHT_VOLUME_BUFFER_PROBE_COUNT) * sizeof(LightVolumeProbe),
          static_cast<uint32_t>(sizeof(LightVolumeProbe)),
          "RhiRtDirectPass light-volume probes", &RhiRtDirectPass::lightVolumeProbes },
        { uint64_t(LIGHT_VOLUME_HIT_STRIDE), LIGHT_VOLUME_HIT_STRIDE,
          "RhiRtDirectPass light-volume hit records", &RhiRtDirectPass::lightVolumeHits },
        { uint64_t(RadianceCache::kEntryCount) * sizeof(RadianceCacheEntry),
          static_cast<uint32_t>(sizeof(RadianceCacheEntry)),
          "RhiRtDirectPass world radiance cache", &RhiRtDirectPass::radianceCache },
        { uint64_t(RadianceCache::kEntryCount) * sizeof(uint32_t),
          sizeof(uint32_t),
          "RhiRtDirectPass radiance-cache active tags", &RhiRtDirectPass::radianceCacheActiveTags },
        { uint64_t(WRC_MAX_ACTIVE_CELLS) * 8ull,
          8u, "RhiRtDirectPass WRC active cells", &RhiRtDirectPass::wrcActiveCells },
        { 256u, 4u, "RhiRtDirectPass WRC indirect args", &RhiRtDirectPass::wrcIndirectArgs },
        { sizeof(TransparencyFroxelProbe),
          static_cast<uint32_t>(sizeof(TransparencyFroxelProbe)),
          "RhiRtDirectPass transparency froxels", &RhiRtDirectPass::transparencyFroxels },
    };
    for (const CoreUavSpec &spec : kCoreUavs)
    {
        if (!CreateUavBuffer(spec.byteSize, spec.stride, spec.debugName, this->*spec.target))
        {
            return false;
        }
    }

    nvrhi::BufferDesc indirectDesc;
    indirectDesc.byteSize = 256u;
    indirectDesc.structStride = 4u;
    indirectDesc.isDrawIndirectArgs = true;
    indirectDesc.initialState = nvrhi::ResourceStates::IndirectArgument;
    indirectDesc.keepInitialState = true;
    indirectDesc.debugName = "RhiRtDirectPass WRC indirect dispatch";
    wrcDispatchArgsBuf = rhi::createBuffer(device, indirectDesc, indirectDesc.debugName);

    nvrhi::BufferDesc localSrvDesc;
    localSrvDesc.byteSize = uint64_t(QR_LIGHT_VOLUME_MAX_ACTIVE_LOCAL * 2 + 1) * 16ull;
    localSrvDesc.structStride = 16u;
    localSrvDesc.initialState = nvrhi::ResourceStates::ShaderResource;
    localSrvDesc.keepInitialState = true;
    localSrvDesc.debugName = "RhiRtDirectPass local light volumes";
    lightVolumeLocalBuf = rhi::createBuffer(device, localSrvDesc, localSrvDesc.debugName);

    nvrhi::BufferDesc dirtySrvDesc = localSrvDesc;
    dirtySrvDesc.byteSize = uint64_t(DIRTY_AABB_FLOAT4_COUNT) * 16ull;
    dirtySrvDesc.debugName = "RhiRtDirectPass light-volume dirty AABBs";
    dirtyAabbsBuf = rhi::createBuffer(device, dirtySrvDesc, dirtySrvDesc.debugName);

    if (wrcDispatchArgsBuf == nullptr || lightVolumeLocalBuf == nullptr || dirtyAabbsBuf == nullptr ||
        !EnsureOctahedralAtlasCapacity(OCTA_LOCAL_CHUNK))
    {
        return false;
    }

    lightVolumeHitsByteSize = LIGHT_VOLUME_HIT_STRIDE;
    allocatedFroxelProbes = 1u;
    lightVolumeClearPending = true;
    lightVolumeLocalClearPending = false;
    lightVolumeLocalUploadPending = true;
    lightVolumeHitsClearPending = true;
    radianceCacheClearPending = true;
    radianceCacheActiveTagsClearPending = true;
    transparencyFroxelsClearPending = true;
    return true;
}

bool RhiRtDirectPass::BuildRayTracingPipeline(const nvrhi::ShaderHandle &shader, const char *pExportName,
                                              nvrhi::IBindingLayout *pSet1Layout,
                                              nvrhi::rt::PipelineHandle &outPipeline,
                                              nvrhi::rt::ShaderTableHandle &outTable)
{
    if (shader == nullptr || pSet1Layout == nullptr)
    {
        return false;
    }

    nvrhi::rt::PipelineDesc desc;
    desc.addShader(nvrhi::rt::PipelineShaderDesc()
                       .setExportName(pExportName)
                       .setShader(shader));
    desc.addShader(nvrhi::rt::PipelineShaderDesc()
                       .setExportName(MISS_EXPORT_NAME)
                       .setShader(missShader));
    desc.addShader(nvrhi::rt::PipelineShaderDesc()
                       .setExportName(SHADOW_MISS_EXPORT_NAME)
                       .setShader(shadowMissShader));
    desc.addHitGroup(nvrhi::rt::PipelineHitGroupDesc()
                         .setExportName(HIT_GROUP_OPAQUE_EXPORT_NAME)
                         .setClosestHitShader(closestHitShader));
    desc.addHitGroup(nvrhi::rt::PipelineHitGroupDesc()
                         .setExportName(HIT_GROUP_ALPHA_TESTED_EXPORT_NAME)
                         .setClosestHitShader(closestHitShader)
                         .setAnyHitShader(anyHitShader));
    desc.addHitGroup(nvrhi::rt::PipelineHitGroupDesc()
                         .setExportName(HIT_GROUP_SHADOW_OPAQUE_EXPORT_NAME));
    desc.addHitGroup(nvrhi::rt::PipelineHitGroupDesc()
                         .setExportName(HIT_GROUP_SHADOW_ALPHA_TESTED_EXPORT_NAME)
                         .setAnyHitShader(shadowAnyHitShader));

    desc.addBindingLayout(primaryPass->GetTlasLayout());
    desc.addBindingLayout(pSet1Layout);
    desc.addBindingLayout(primaryPass->GetUniformLayout());
    desc.addBindingLayout(primaryPass->GetVertexDataLayout());
    desc.addBindingLayout(textureTable->GetLayout());
    desc.addBindingLayout(primaryPass->GetHoleLayout());
    desc.addBindingLayout(GetLightLayout(rhi::LightSetConsumer::DirectTrace));
    desc.addBindingLayout(primaryPass->GetHoleLayout());
    desc.addBindingLayout(primaryPass->GetHoleLayout());
    desc.addBindingLayout(primaryPass->GetHoleLayout());
    desc.addBindingLayout(primaryPass->GetHoleLayout());
    desc.addBindingLayout(primaryPass->GetRayStatsLayout());
    desc.addBindingLayout(cloudShadowBinding.GetLayout());

    desc.setMaxPayloadSize(MAX_PAYLOAD_SIZE);
    desc.setMaxAttributeSize(MAX_ATTRIBUTE_SIZE);
    desc.setMaxRecursionDepth(MAX_RECURSION_DEPTH);

    outPipeline = device->createRayTracingPipeline(desc);

    if (outPipeline == nullptr)
    {
        return false;
    }

    outTable = outPipeline->createShaderTable(nvrhi::rt::ShaderTableDesc());

    if (outTable == nullptr)
    {
        outPipeline = nullptr;
        return false;
    }

    outTable->setRayGenerationShader(pExportName);

    if (outTable->addMissShader(MISS_EXPORT_NAME) != SBT_INDEX_MISS_DEFAULT ||
        outTable->addMissShader(SHADOW_MISS_EXPORT_NAME) != SBT_INDEX_MISS_SHADOW ||
        outTable->addHitGroup(HIT_GROUP_OPAQUE_EXPORT_NAME) != SBT_INDEX_HITGROUP_FULLY_OPAQUE ||
        outTable->addHitGroup(HIT_GROUP_ALPHA_TESTED_EXPORT_NAME) != SBT_INDEX_HITGROUP_ALPHA_TESTED ||
        outTable->addHitGroup(HIT_GROUP_SHADOW_OPAQUE_EXPORT_NAME) != SBT_INDEX_HITGROUP_SHADOW_FULLY_OPAQUE ||
        outTable->addHitGroup(HIT_GROUP_SHADOW_ALPHA_TESTED_EXPORT_NAME) != SBT_INDEX_HITGROUP_SHADOW_ALPHA_TESTED)
    {
        LogMessage(print, "Warning: RHI: light-volume shader table does not match engine SBT indices");
        outTable = nullptr;
        outPipeline = nullptr;
        return false;
    }

    return true;
}

bool RhiRtDirectPass::CreateRayTracingPipelines()
{
    if (!cloudShadowBinding.Create(device, frameContext,
                                   nvrhi::ShaderType::AllRayTracing | nvrhi::ShaderType::Compute))
    {
        return false;
    }

    if (!BuildRayTracingPipeline(raygenShader, RAYGEN_EXPORT_NAME,
                                 framebufferLayout, pipeline, shaderTable))
    {
        LogMessage(print, "Warning: RHI: failed to create the direct RT pass pipeline or shader table");
        return false;
    }

    if (!BuildRayTracingPipeline(restirInitialShader, RESTIR_INITIAL_EXPORT_NAME,
                                 framebufferLayout, restirInitialPipeline, restirInitialShaderTable))
    {
        LogMessage(print, "Warning: RHI: failed to create the direct ReSTIR initial pipeline or shader table");
        return false;
    }

    CreateVolumeComputePipelines();
    return true;
}

void RhiRtDirectPass::ClearLocalLightVolumeProbes(nvrhi::ICommandList *pCommandList)
{
    if ((!lightVolumeLocalClearPending && lightVolumeDirtySlotMask == 0u) || lightVolumeProbes == nullptr)
    {
        return;
    }

    const VkCommandBuffer nativeCmdBuffer = static_cast<VkCommandBuffer>(
        pCommandList->getNativeObject(nvrhi::ObjectTypes::VK_CommandBuffer).pointer);
    const VkBuffer nativeProbes = static_cast<VkBuffer>(
        lightVolumeProbes->getNativeObject(nvrhi::ObjectTypes::VK_Buffer).pointer);

    if (nativeCmdBuffer != VK_NULL_HANDLE && nativeProbes != VK_NULL_HANDLE)
    {
        constexpr VkDeviceSize slotBytes =
            VkDeviceSize(LightVolume::kProbesPerLocalVolume) * sizeof(LightVolumeProbe);
        constexpr VkDeviceSize baseOffset =
            VkDeviceSize(LightVolume::kCascadeProbeCount) * sizeof(LightVolumeProbe);

        pCommandList->setBufferState(lightVolumeProbes, nvrhi::ResourceStates::CopyDest);
        pCommandList->commitBarriers();

        if (lightVolumeLocalClearPending)
        {
            vkCmdFillBuffer(nativeCmdBuffer, nativeProbes, baseOffset,
                            VkDeviceSize(LightVolume::kMaxActiveLocalSlots) * slotBytes, 0u);
        }
        else
        {
            for (uint32_t slot = 0u; slot < LightVolume::kMaxActiveLocalSlots; slot++)
            {
                if ((lightVolumeDirtySlotMask & (1u << slot)) != 0u)
                {
                    vkCmdFillBuffer(nativeCmdBuffer, nativeProbes,
                                    baseOffset + VkDeviceSize(slot) * slotBytes, slotBytes, 0u);
                }
            }
        }
        pCommandList->setBufferState(lightVolumeProbes, nvrhi::ResourceStates::UnorderedAccess);
    }

    lightVolumeLocalClearPending = false;
    lightVolumeDirtySlotMask = 0u;
}

void RhiRtDirectPass::ClearPendingOwnedLightBuffers(nvrhi::ICommandList *pCommandList)
{
    if (lightVolumeClearPending)
    {
        lightVolumeLocalClearPending = false;
        lightVolumeDirtySlotMask = 0u;
        lightVolumeOctaClearPending = true;
    }

    const std::pair<const nvrhi::BufferHandle &, bool *> items[] =
    {
        { restirReservoir,         &restirReservoirClearPending },
        { lightVolumeProbes,       &lightVolumeClearPending },
        { lightVolumeHits,         &lightVolumeHitsClearPending },
        { radianceCache,           &radianceCacheClearPending },
        { radianceCacheActiveTags, &radianceCacheActiveTagsClearPending },
        { transparencyFroxels,     &transparencyFroxelsClearPending },
    };

    for (const auto &[buf, pending] : items)
    {
        if (*pending && buf != nullptr)
        {
            pCommandList->clearBufferUInt(buf, 0u);
            pCommandList->setBufferState(buf, nvrhi::ResourceStates::UnorderedAccess);
            *pending = false;
        }
    }

    if (lightVolumeOctaClearPending)
    {
        if (lightVolumeOctaColor != nullptr)
        {
            pCommandList->clearTextureUInt(lightVolumeOctaColor, nvrhi::AllSubresources, 0u);
            pCommandList->setTextureState(
                lightVolumeOctaColor, nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
        }
        if (lightVolumeOctaVis != nullptr)
        {
            pCommandList->clearTextureFloat(
                lightVolumeOctaVis, nvrhi::AllSubresources, nvrhi::Color(0.f, 0.f, 0.f, 0.f));
            pCommandList->setTextureState(
                lightVolumeOctaVis, nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
        }
        lightVolumeOctaClearPending = false;
    }

    ClearLocalLightVolumeProbes(pCommandList);

    if (lightVolumeLocalUploadPending && lightVolumeLocalBuf != nullptr)
    {
        pCommandList->writeBuffer(lightVolumeLocalBuf, &lightVolumeGpuLocalUpload[0][0],
                                 sizeof(lightVolumeGpuLocalUpload), 0u);
        lightVolumeLocalUploadPending = false;
    }
}

void RhiRtDirectPass::SetLocalLightVolumes(uint32_t count, const QrLightVolumeLocal *pVolumes)
{
    const uint32_t clamped = std::min(count, LightVolume::kMaxLocalVolumes);
    std::fill_n(lightVolumeAuthoredStaging, LightVolume::kMaxLocalVolumes, QrLightVolumeLocal{});
    if (clamped > 0u && pVolumes != nullptr)
    {
        std::copy_n(pVolumes, clamped, lightVolumeAuthoredStaging);
    }
    lightVolumeLocalCount = clamped;
    hasStagedLocalLightVolumes = true;
}

uint32_t RhiRtDirectPass::SetDirtyDynamicAabbs(const rhi::RhiAccelStructs::DirtyDynamicAabb *pAabbs, uint32_t count)
{
    uint32_t total = 0u;
    if (lightManager != nullptr)
    {
        LightManager::DirtyLightAabb lightAabbs[rhi::RhiAccelStructs::kMaxDirtyDynamicAabbs] = {};
        const uint32_t lightCount = lightManager->GetDirtyLightAabbs(
            lightAabbs, rhi::RhiAccelStructs::kMaxDirtyDynamicAabbs);
        for (uint32_t i = 0u; i < lightCount && total < rhi::RhiAccelStructs::kMaxDirtyDynamicAabbs; i++)
        {
            std::copy_n(lightAabbs[i].min, 4, dirtyDynamicAabbs[total].min);
            std::copy_n(lightAabbs[i].max, 4, dirtyDynamicAabbs[total].max);
            total++;
        }
    }

    if (pAabbs != nullptr)
    {
        for (uint32_t i = 0u; i < count && total < rhi::RhiAccelStructs::kMaxDirtyDynamicAabbs; i++)
        {
            dirtyDynamicAabbs[total++] = pAabbs[i];
        }
    }

    dirtyDynamicAabbCount = total;
    return dirtyDynamicAabbCount;
}

void RhiRtDirectPass::GetLightVolumeAtlasParams(uint32_t outParams[4]) const
{
    if (outParams == nullptr)
    {
        return;
    }
    outParams[0] = lightVolumeAtlasWidth;
    outParams[1] = lightVolumeAtlasHeight;
    outParams[2] = LightVolume::kOctaProbesPerRow;
    outParams[3] = lightVolumeMaxAllocatedProbes;
}

namespace
{

uint32_t HashLocalBoxTagSalt(uint32_t slot, const float origin[3], const float halfExtents[3])
{
    auto mixWord = [](uint32_t h, uint32_t v) {
        h ^= v + 0x9e3779b9u + (h << 6u) + (h >> 2u);
        return h;
    };
    uint32_t h = 0x811c9dc5u ^ (slot + 1u);
    for (int axis = 0; axis < 3; axis++)
    {
        const auto qo = static_cast<uint32_t>(int32_t(std::lround(origin[axis] * 64.0f)));
        const auto qh = static_cast<uint32_t>(int32_t(std::lround(halfExtents[axis] * 64.0f)));
        h = mixWord(h, qo);
        h = mixWord(h, qh);
    }
    return (h & 0xFFFFu) + 1u;
}

float ComputeSlotCameraDistSq(const float cameraPos[3], const float origin[3], const float halfExtents[3])
{
    float distSq = 0.0f;
    for (int axis = 0; axis < 3; axis++)
    {
        const float d = std::max(0.0f, std::fabs(cameraPos[axis] - origin[axis]) - halfExtents[axis]);
        distSq += d * d;
    }
    return distSq;
}

bool SameBoxGeometry(const float aOrig[3], const float aHalf[3],
                     const float bOrig[3], const float bHalf[3])
{
    for (int axis = 0; axis < 3; axis++)
    {
        if (std::fabs(aOrig[axis] - bOrig[axis]) > 1.0e-4f ||
            std::fabs(aHalf[axis] - bHalf[axis]) > 1.0e-4f)
        {
            return false;
        }
    }
    return true;
}

int32_t PickPriorityLocalSlot(const float cameraPos[3], uint32_t activeSpan,
                              const int32_t *slotAuthored, const uint32_t *slotAge,
                              const LightVolume &selector, uint32_t &ioRoundRobin)
{
    int32_t bestCold = -1;
    float bestColdDistSq = 1e30f;
    int32_t bestWarmup = -1;
    float bestWarmupDistSq = 1e30f;
    std::vector<uint32_t> nearSlots;
    std::vector<uint32_t> occupiedSlots;
    occupiedSlots.reserve(activeSpan);

    for (uint32_t s = 0u; s < activeSpan; s++)
    {
        if (slotAuthored[s] < 0)
        {
            continue;
        }
        occupiedSlots.push_back(s);
        const LightVolume::LocalVolume &lv = selector.GetLocalVolume(uint32_t(slotAuthored[s]));
        const float distSq = ComputeSlotCameraDistSq(cameraPos, lv.origin, lv.halfExtents);
        if (slotAge[s] == 0u && distSq < bestColdDistSq)
        {
            bestCold = int32_t(s);
            bestColdDistSq = distSq;
        }
        if (slotAge[s] < 3u && distSq <= 144.0f && distSq < bestWarmupDistSq)
        {
            bestWarmup = int32_t(s);
            bestWarmupDistSq = distSq;
        }
        if (distSq <= 16.0f)
        {
            nearSlots.push_back(s);
        }
    }

    if (occupiedSlots.empty())
    {
        return -1;
    }
    if (bestCold >= 0)
    {
        return bestCold;
    }
    if (bestWarmup >= 0)
    {
        return bestWarmup;
    }

    const uint32_t tick = ioRoundRobin++;
    if (!nearSlots.empty() && (tick & 1u) == 0u)
    {
        return int32_t(nearSlots[(tick >> 1u) % nearSlots.size()]);
    }
    return int32_t(occupiedSlots[tick % occupiedSlots.size()]);
}

} // namespace

void RhiRtDirectPass::UpdateLocalLightVolumes(uint32_t localCount, const float *localVolumeParams)
{
    const uint32_t clampedCount = std::min(localCount, LightVolume::kMaxLocalVolumes);
    if (!hasStagedLocalLightVolumes)
    {
        std::fill_n(lightVolumeAuthoredStaging, LightVolume::kMaxLocalVolumes, QrLightVolumeLocal{});
        if (localVolumeParams != nullptr && clampedCount > 0u)
        {
            const uint32_t copyCount = std::min(clampedCount, 8u);
            for (uint32_t i = 0u; i < copyCount; i++)
            {
                QrLightVolumeLocal &dst = lightVolumeAuthoredStaging[i];
                dst.origin.data[0] = localVolumeParams[i * 4u + 0u];
                dst.origin.data[1] = localVolumeParams[i * 4u + 1u];
                dst.origin.data[2] = localVolumeParams[i * 4u + 2u];
                dst.bounds = localVolumeParams[i * 4u + 3u];
                const float half = std::max(dst.bounds, 0.0f) * 0.5f;
                dst.halfExtents = { { half, half, half } };
            }
            lightVolumeLocalCount = copyCount;
        }
        else
        {
            lightVolumeLocalCount = 0u;
        }
    }
}

namespace
{

void PopulateSelectorFromStaging(const QrLightVolumeLocal *authored, uint32_t count,
                                 LightVolume &outSelector)
{
    for (uint32_t i = 0u; i < count; i++)
    {
        const QrLightVolumeLocal &src = authored[i];
        float half[3] = {
            src.halfExtents.data[0],
            src.halfExtents.data[1],
            src.halfExtents.data[2],
        };
        if (!(half[0] > 0.0f && half[1] > 0.0f && half[2] > 0.0f))
        {
            const float cubeHalf = std::max(src.bounds, 0.0f) * 0.5f;
            half[0] = half[1] = half[2] = cubeHalf;
        }
        outSelector.SetLocalVolumeBox(i, src.origin.data, half, true);
    }
}

} // namespace

void RhiRtDirectPass::StreamAndScheduleLightVolumes(const float cameraPosition[3])
{
    LightVolume selector(false);
    PopulateSelectorFromStaging(lightVolumeAuthoredStaging, lightVolumeLocalCount, selector);

    int32_t nextSlotAuthored[QR_LIGHT_VOLUME_MAX_ACTIVE_LOCAL] = {};
    const uint32_t activeSpan = selector.SelectActiveLocalSlots(
        cameraPosition, QR_LIGHT_VOLUME_MAX_ACTIVE_LOCAL, lightVolumeSlotAuthored, nextSlotAuthored);

    for (uint32_t slot = 0u; slot < QR_LIGHT_VOLUME_MAX_ACTIVE_LOCAL; slot++)
    {
        const int32_t authored = nextSlotAuthored[slot];
        LocalSlotBox &state = lightVolumeActiveSlots[slot];
        if (authored < 0)
        {
            if (state.occupied)
            {
                lightVolumeDirtySlotMask |= (1u << slot);
                state = {};
            }
            lightVolumeSlotAuthored[slot] = -1;
            lightVolumeSlotAge[slot] = 0u;
            continue;
        }

        const LightVolume::LocalVolume &lv = selector.GetLocalVolume(uint32_t(authored));
        const bool sameSlot = state.occupied &&
                              lightVolumeSlotAuthored[slot] == authored &&
                              SameBoxGeometry(state.origin, state.halfExtents, lv.origin, lv.halfExtents);
        if (!sameSlot)
        {
            std::copy_n(lv.origin, 3, state.origin);
            std::copy_n(lv.halfExtents, 3, state.halfExtents);
            state.tagSalt = HashLocalBoxTagSalt(slot, lv.origin, lv.halfExtents);
            state.occupied = true;
            lightVolumeSlotAge[slot] = 0u;
            lightVolumeDirtySlotMask |= (1u << slot);
        }
        lightVolumeSlotAuthored[slot] = authored;
    }

    lightVolumeActiveSlotSpan = activeSpan;

    int32_t scheduledSlot = -1;
    if (lightVolumeEnabled && activeSpan > 0u)
    {
        scheduledSlot = PickPriorityLocalSlot(cameraPosition, activeSpan, lightVolumeSlotAuthored,
                                              lightVolumeSlotAge, selector, lightVolumeLocalRoundRobin);
        if (scheduledSlot >= 0)
        {
            uint32_t &age = lightVolumeSlotAge[uint32_t(scheduledSlot)];
            age = std::min<uint32_t>(age + 1u, 255u);
        }
    }

    static constexpr uint32_t kCutCascades[6] = { 0u, 1u, 2u, 0u, 1u, 3u };
    const uint32_t scheduledCascade = (lightVolumeCameraCutAge < 6u)
        ? kCutCascades[lightVolumeCameraCutAge]
        : ((lightVolumeCascadeTick++) % LightVolume::kCascades);

    std::fill_n(&lightVolumeGpuLocalUpload[0][0], (QR_LIGHT_VOLUME_MAX_ACTIVE_LOCAL * 2 + 1) * 4, 0.0f);
    lightVolumeGpuLocalUpload[0][0] = float(activeSpan);
    lightVolumeGpuLocalUpload[0][1] = float(scheduledSlot + 1);
    lightVolumeGpuLocalUpload[0][2] = float(scheduledCascade);
    lightVolumeGpuLocalUpload[0][3] = float(lightVolumeCameraCutAge);

    for (uint32_t slot = 0u; slot < activeSpan; slot++)
    {
        const LocalSlotBox &state = lightVolumeActiveSlots[slot];
        if (!state.occupied)
        {
            continue;
        }
        float *row0 = lightVolumeGpuLocalUpload[1u + slot * 2u];
        float *row1 = lightVolumeGpuLocalUpload[1u + slot * 2u + 1u];
        row0[0] = state.origin[0];
        row0[1] = state.origin[1];
        row0[2] = state.origin[2];
        row0[3] = float(lightVolumeSlotAge[slot]);
        row1[0] = state.halfExtents[0];
        row1[1] = state.halfExtents[1];
        row1[2] = state.halfExtents[2];
        row1[3] = float(state.tagSalt);
    }

    lightVolumeLocalUploadPending = true;
}

void RhiRtDirectPass::UpdateLightVolumeOrigin(const float cameraPosition[3])
{
    if (cameraPosition != nullptr)
    {
        const float cdx = cameraPosition[0] - lightVolumePrevCamera[0];
        const float cdy = cameraPosition[1] - lightVolumePrevCamera[1];
        const float cdz = cameraPosition[2] - lightVolumePrevCamera[2];
        const float jumpDistSq = cdx * cdx + cdy * cdy + cdz * cdz;
        if (!lightVolumePrevCameraValid || jumpDistSq > 36.0f)
        {
            lightVolumeCameraCutAge = 0u;
        }
        else if (lightVolumeCameraCutAge < 1000u)
        {
            lightVolumeCameraCutAge++;
        }
        std::copy_n(cameraPosition, 3, lightVolumePrevCamera);
        lightVolumePrevCameraValid = true;
    }

    // The cascades snap on their own per-cascade cell grid (q2LightVolumeCascadeBaseCell); the pass
    // keeps only the teleport test: a camera jump beyond kTeleportClearDistance in one frame (or the
    // first frame) wipes every probe instead of letting stale toroidal history bleed in.
    if (LightVolume::IsTeleport(lightVolumeTeleportAnchorValid ? lightVolumeTeleportAnchor : nullptr,
                                cameraPosition))
    {
        lightVolumeClearPending = true;
        std::fill_n(lightVolumeSlotAge, std::size(lightVolumeSlotAge), 0u);
    }
    if (cameraPosition != nullptr)
    {
        std::copy_n(cameraPosition, 3, lightVolumeTeleportAnchor);
        lightVolumeTeleportAnchorValid = true;
    }
}

bool RhiRtDirectPass::ConfigureLightVolume(bool enabled, const float cameraPosition[3],
                                           uint32_t localVolumeCount, const float *localVolumeParams,
                                           uint32_t raysPerProbe, bool split)
{
    if (!created || device == nullptr)
    {
        return false;
    }

    const uint32_t localCount = std::min(localVolumeCount, LightVolume::kMaxLocalVolumes);
    const uint32_t clampedRays = std::clamp(raysPerProbe, 16u, 64u);
    const bool effectiveSplit = split && IsVolumeSplitReady();

    lightVolumeEnabled = enabled;
    lightVolumeSplitEnabled = effectiveSplit;
    lightVolumeRaysPerProbe = clampedRays;

    if (enabled && cameraPosition != nullptr)
    {
        UpdateLightVolumeOrigin(cameraPosition);
    }

    UpdateLocalLightVolumes(localCount, localVolumeParams);
    const float fallbackCam[3] = {};
    StreamAndScheduleLightVolumes(cameraPosition != nullptr ? cameraPosition : fallbackCam);
    EnsureOctahedralAtlasCapacity(lightVolumeActiveSlotSpan);

    const uint64_t desiredHits = enabled
        ? uint64_t(GetActiveLightVolumeProbeCount()) * clampedRays
        : 1ull;
    EnsureLightVolumeHitsCapacity(desiredHits);
    return true;
}

void RhiRtDirectPass::ConfigureRadianceCache(bool enabled, float cellSize, float lodDistance)
{
    if (!enabled)
    {
        return;
    }

    if (radianceCacheParamsInitialized &&
        (cellSize != radianceCacheCellSizePrev || lodDistance != radianceCacheLodDistancePrev))
    {
        radianceCacheClearPending = true;
        radianceCacheActiveTagsClearPending = true;
    }

    radianceCacheCellSizePrev = cellSize;
    radianceCacheLodDistancePrev = lodDistance;
    radianceCacheParamsInitialized = true;
}

void RhiRtDirectPass::InvalidateScreenHistory()
{
    restirReservoirClearPending = true;
}

void RhiRtDirectPass::InvalidateWorldCaches()
{
    restirReservoirClearPending = true;
    lightVolumeClearPending = true;
    lightVolumeLocalClearPending = false;
    lightVolumeDirtySlotMask = 0u;
    lightVolumeHitsClearPending = true;
    radianceCacheClearPending = true;
    radianceCacheActiveTagsClearPending = true;
    transparencyFroxelsClearPending = true;
    lightVolumeTeleportAnchorValid = false;
    lightVolumePrevCameraValid = false;
    lightVolumeCameraCutAge = 0u;
    std::fill_n(lightVolumeSlotAuthored, std::size(lightVolumeSlotAuthored), -1);
    std::fill_n(lightVolumeSlotAge, std::size(lightVolumeSlotAge), 0u);
    std::fill_n(lightVolumeActiveSlots, std::size(lightVolumeActiveSlots), LocalSlotBox{});
    if (lightManager != nullptr)
    {
        lightManager->ClearDirtyLightAabbs();
    }
}

uint32_t RhiRtDirectPass::GetActiveLightVolumeProbeCount() const
{
    return LightVolume::kProbesPerCascade +
           (lightVolumeActiveSlotSpan > 0u ? LightVolume::kProbesPerLocalVolume : 0u);
}

bool RhiRtDirectPass::CanDispatchLightVolume(nvrhi::ICommandList *pCommandList,
                                             uint32_t frameIndex,
                                             nvrhi::rt::IAccelStruct *pTopLevel,
                                             nvrhi::IBuffer *pUniformBuffer,
                                             const RhiRtPrimaryPass::VertexData &vertexData) const
{
    if (!created || !lightVolumeEnabled || !IsVolumeSplitReady() || cubemapSource == nullptr ||
        wrcActiveCells == nullptr || wrcIndirectArgs == nullptr || wrcDispatchArgsBuf == nullptr)
    {
        return false;
    }

    return pCommandList != nullptr && frameIndex < MAX_FRAMES_IN_FLIGHT &&
           pTopLevel != nullptr && pUniformBuffer != nullptr && vertexData.IsComplete();
}

void RhiRtDirectPass::BarrierLightVolumeOutputs(nvrhi::ICommandList *pCommandList)
{
    const nvrhi::BufferHandle outputs[] = {
        lightVolumeProbes,
        lightVolumeHits,
        radianceCache,
        radianceCacheActiveTags,
        wrcActiveCells,
        wrcIndirectArgs,
    };

    for (const nvrhi::BufferHandle &buf : outputs)
    {
        if (buf != nullptr)
        {
            pCommandList->setBufferState(buf, nvrhi::ResourceStates::UnorderedAccess);
        }
    }
    if (lightVolumeOctaColor != nullptr)
    {
        pCommandList->setTextureState(
            lightVolumeOctaColor, nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
    }
    if (lightVolumeOctaVis != nullptr)
    {
        pCommandList->setTextureState(
            lightVolumeOctaVis, nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
    }
    pCommandList->commitBarriers();
}

void RhiRtDirectPass::BarrierRadianceCache(nvrhi::ICommandList *pCommandList) const
{
    if (pCommandList == nullptr)
    {
        return;
    }

    bool anyBarrier = false;
    if (radianceCache != nullptr)
    {
        pCommandList->setBufferState(radianceCache, nvrhi::ResourceStates::UnorderedAccess);
        anyBarrier = true;
    }
    if (radianceCacheActiveTags != nullptr)
    {
        pCommandList->setBufferState(radianceCacheActiveTags, nvrhi::ResourceStates::UnorderedAccess);
        anyBarrier = true;
    }
    if (anyBarrier)
    {
        pCommandList->commitBarriers();
    }
}

void RhiRtDirectPass::BarrierTransparencyFroxels(nvrhi::ICommandList *pCommandList) const
{
    if (pCommandList == nullptr || transparencyFroxels == nullptr)
    {
        return;
    }

    pCommandList->setBufferState(transparencyFroxels, nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->commitBarriers();
}

bool RhiRtDirectPass::DispatchLightVolumeTrace(nvrhi::ICommandList *pCommandList,
                                               uint32_t frameIndex,
                                               nvrhi::rt::IAccelStruct *pTopLevel,
                                               nvrhi::IBuffer *pUniformBuffer,
                                               const RhiRtPrimaryPass::VertexData &vertexData)
{
    if (!CanDispatchLightVolume(pCommandList, frameIndex, pTopLevel, pUniformBuffer, vertexData))
    {
        return false;
    }

    Target &target = targets[frameIndex];
    if (target.lightSet == nullptr ||
        !PrepareTlasSet(target, pTopLevel) ||
        !PrepareUniformSet(target, pUniformBuffer) ||
        !PrepareVertexDataSet(target, vertexData))
    {
        return false;
    }

    subpassTimers.Begin(pCommandList, rhi::IDTECH8_TIMER_LV_TRACE);

    if (lightVolumeLocalUploadPending && lightVolumeLocalBuf != nullptr)
    {
        pCommandList->writeBuffer(
            lightVolumeLocalBuf, &lightVolumeGpuLocalUpload[0][0],
            sizeof(lightVolumeGpuLocalUpload), 0u);
        lightVolumeLocalUploadPending = false;
    }

    pCommandList->clearBufferUInt(wrcIndirectArgs, 0u);
    BarrierLightVolumeOutputs(pCommandList);

    const uint32_t activeProbes = GetActiveLightVolumeProbeCount();
    const uint32_t totalRays = activeProbes * lightVolumeRaysPerProbe;

    {
        nvrhi::ComputeState state;
        state.pipeline = volumeTracePipeline;
        state.addBindingSet(target.tlasSet);
        state.addBindingSet(primaryPass->GetHoleSet());
        state.addBindingSet(target.uniformSet);
        state.addBindingSet(target.vertexDataSet);
        state.addBindingSet(textureTable->GetTable());
        state.addBindingSet(primaryPass->GetHoleSet());
        state.addBindingSet(target.lightSet);
        state.addBindingSet(primaryPass->GetHoleSet());
        state.addBindingSet(primaryPass->GetHoleSet());
        state.addBindingSet(primaryPass->GetHoleSet());
        state.addBindingSet(primaryPass->GetHoleSet());
        state.addBindingSet(primaryPass->GetAsyncRayStatsSet(frameIndex));
        rhi::RhiFrameContext::SetComputeStateForQueue(pCommandList, state);
        pCommandList->dispatch((totalRays + 63u) / 64u, 1u, 1u);
    }

    BarrierLightVolumeOutputs(pCommandList);

    {
        nvrhi::ComputeState state;
        state.pipeline = volumePrepareIndirectPipeline;
        for (uint32_t s = 0u; s < 6u; s++)
        {
            state.addBindingSet(primaryPass->GetHoleSet());
        }
        state.addBindingSet(target.lightSet);
        rhi::RhiFrameContext::SetComputeStateForQueue(pCommandList, state);
        pCommandList->dispatch(1u, 1u, 1u);
    }

    pCommandList->copyBuffer(wrcDispatchArgsBuf, 0u, wrcIndirectArgs, 0u, 16u);
    BarrierLightVolumeOutputs(pCommandList);
    subpassTimers.End(pCommandList, rhi::IDTECH8_TIMER_LV_TRACE);
    return true;
}

void RhiRtDirectPass::DispatchLightVolumeShadeAndIntegrate(nvrhi::ICommandList *pCommandList,
                                                           uint32_t frameIndex,
                                                           nvrhi::rt::IAccelStruct *pTopLevel,
                                                           nvrhi::IBuffer *pUniformBuffer,
                                                           const RhiRtPrimaryPass::VertexData &vertexData)
{
    if (!CanDispatchLightVolume(pCommandList, frameIndex, pTopLevel, pUniformBuffer, vertexData))
    {
        return;
    }

    Target &target = targets[frameIndex];
    if (target.lightSet == nullptr ||
        cubemapSource->GetCubemapTable() == nullptr ||
        cubemapSource->GetRenderCubemapSet() == nullptr ||
        !PrepareTlasSet(target, pTopLevel) ||
        !PrepareUniformSet(target, pUniformBuffer) ||
        !PrepareVertexDataSet(target, vertexData))
    {
        return;
    }

    const uint32_t activeProbes = GetActiveLightVolumeProbeCount();

    subpassTimers.Begin(pCommandList, rhi::IDTECH8_TIMER_LV_SHADE);
    {
        nvrhi::ComputeState state;
        state.pipeline = volumeShadePipeline;
        state.setIndirectParams(wrcDispatchArgsBuf);
        state.addBindingSet(target.tlasSet);
        state.addBindingSet(primaryPass->GetHoleSet());
        state.addBindingSet(target.uniformSet);
        state.addBindingSet(target.vertexDataSet);
        state.addBindingSet(textureTable->GetTable());
        state.addBindingSet(primaryPass->GetHoleSet());
        state.addBindingSet(target.lightSet);
        state.addBindingSet(primaryPass->GetHoleSet());
        state.addBindingSet(primaryPass->GetHoleSet());
        state.addBindingSet(primaryPass->GetHoleSet());
        state.addBindingSet(primaryPass->GetHoleSet());
        state.addBindingSet(primaryPass->GetAsyncRayStatsSet(frameIndex));
        state.addBindingSet(cloudShadowBinding.GetSet());
        rhi::RhiFrameContext::SetComputeStateForQueue(pCommandList, state);
        pCommandList->dispatchIndirect(0u);
    }
    BarrierLightVolumeOutputs(pCommandList);
    subpassTimers.End(pCommandList, rhi::IDTECH8_TIMER_LV_SHADE);

    subpassTimers.Begin(pCommandList, rhi::IDTECH8_TIMER_LV_INTEGRATE);
    {
        nvrhi::ComputeState state;
        state.pipeline = volumeIntegratePipeline;
        state.addBindingSet(primaryPass->GetHoleSet());
        state.addBindingSet(primaryPass->GetHoleSet());
        state.addBindingSet(target.uniformSet);
        state.addBindingSet(primaryPass->GetHoleSet());
        state.addBindingSet(primaryPass->GetHoleSet());
        state.addBindingSet(primaryPass->GetHoleSet());
        state.addBindingSet(target.lightSet);
        state.addBindingSet(cubemapSource->GetCubemapTable());
        state.addBindingSet(cubemapSource->GetRenderCubemapSet());
        rhi::RhiFrameContext::SetComputeStateForQueue(pCommandList, state);
        pCommandList->dispatch(activeProbes, 1u, 1u);
    }
    BarrierLightVolumeOutputs(pCommandList);
    subpassTimers.End(pCommandList, rhi::IDTECH8_TIMER_LV_INTEGRATE);
}

void RhiRtDirectPass::DispatchLightVolume(nvrhi::ICommandList *pCommandList,
                                          uint32_t frameIndex,
                                          nvrhi::rt::IAccelStruct *pTopLevel,
                                          nvrhi::IBuffer *pUniformBuffer,
                                          const RhiRtPrimaryPass::VertexData &vertexData)
{
    if (!CanDispatchLightVolume(pCommandList, frameIndex, pTopLevel, pUniformBuffer, vertexData) ||
        !cubemapSource->PrepareCubemapSets(pCommandList))
    {
        return;
    }

    textureTable->TrackPendingTextures(pCommandList);
    if (!DispatchLightVolumeTrace(pCommandList, frameIndex, pTopLevel, pUniformBuffer, vertexData))
    {
        return;
    }
    DispatchLightVolumeShadeAndIntegrate(pCommandList, frameIndex, pTopLevel, pUniformBuffer, vertexData);
}

struct ClusterStatsResetLayout
{
    VkDeviceSize slotSize = 0;
    VkDeviceSize clusterSize = 0;
    uint32_t clusterTarget = 0;
};

static void RecordClusterStatsResets(VkCommandBuffer nativeCmdBuffer,
                                     VkBuffer statsBuffer,
                                     const ClusterStatsResetLayout &layout,
                                     const uint32_t readSlots[2],
                                     const uint32_t *pStatsResets,
                                     uint32_t statsResetCount)
{
    std::vector<uint32_t> resets(pStatsResets, pStatsResets + statsResetCount);
    std::sort(resets.begin(), resets.end());
    resets.erase(std::unique(resets.begin(), resets.end()), resets.end());

    const VkDeviceSize slotBytes = VkDeviceSize(sizeof(uint32_t) * 2 * Q2_LIGHT_LIST_STATS_SIDES);

    size_t i = 0;
    while (i < resets.size())
    {
        const uint32_t first = resets[i];
        const uint32_t cluster = first / uint32_t(Q2_LIGHT_LIST_MAX_PER_CELL);
        const uint32_t slotInCluster = first % uint32_t(Q2_LIGHT_LIST_MAX_PER_CELL);

        size_t j = i + 1;
        while (j < resets.size() && resets[j] == resets[j - 1] + 1 &&
               resets[j] / uint32_t(Q2_LIGHT_LIST_MAX_PER_CELL) == cluster)
        {
            j++;
        }

        if (cluster < layout.clusterTarget)
        {
            const VkDeviceSize byteOffset = VkDeviceSize(cluster) * layout.clusterSize +
                                            VkDeviceSize(slotInCluster) * slotBytes;
            const VkDeviceSize byteSize = VkDeviceSize(j - i) * slotBytes;

            for (uint32_t r = 0; r < 2; r++)
            {
                vkCmdFillBuffer(nativeCmdBuffer, statsBuffer, layout.slotSize * readSlots[r] + byteOffset, byteSize, 0);
            }
        }

        i = j;
    }
}

void RhiRtDirectPass::RecordLightStatsFill(nvrhi::ICommandList *pCommandList, const Target &target,
                                           VkBuffer statsBuffer, uint32_t frameIndex, uint32_t frameId,
                                           uint32_t lightStatsMode)
{
    // The constant of this header is the engine's slot count; the two have to spin together.
    static_assert(LIGHT_STATS_SLOT_COUNT == LightManager::LIGHT_STATS_SLOT_COUNT,
                  "the direct RT pass mirrors the engine's statistics slot rotation");

    /* Q2_LIGHT_STATS_DISABLED: the raygen neither accumulates into nor reads the statistics
       (Q2LightLists.hlsli:110, 192-197), so a fill would be dead transfer work and the A4.2a
       no-fill behavior is exactly what a disabled mode has to keep. The host passes the mode of the
       uniform the raygen reads, so the fill and the shader can never disagree. */
    if (lightStatsMode == 0 || lightManager->GetLightStatsByteSize() <= 256u)
    {
        return;
    }

    /* The fill plan of LightManager::ResetLightStats, without the engine's own vkCmdFillBuffer: a
       cluster's counter pair costs GetLightStatsClusterSize() bytes, and only the clusters the
       lists the device holds can name have to be zero - at most LIGHT_STATS_CLUSTER_COUNT of them,
       which is the whole 48 MiB slot. */
    const uint32_t clusterTarget = lightManager->GetLightStatsClusterTarget();
    const VkDeviceSize clusterSize = lightManager->GetLightStatsClusterSize();

    if (clusterTarget == 0 || clusterSize == 0)
    {
        return;
    }

    const uint32_t slot = frameId % LIGHT_STATS_SLOT_COUNT;
    const VkDeviceSize slotSize = clusterSize * LightManager::LIGHT_STATS_CLUSTER_COUNT;
    const VkDeviceSize fillSize = clusterSize * clusterTarget;

    /* The native command buffer of the very list NVRHI records to (getNativeObject returns the open
       VkCommandBuffer, vulkan-commandlist.cpp:50-58): NVRHI has no ranged buffer fill, and
       clearBufferUInt clears the whole 144 MiB buffer - it would destroy the counters of the two
       other slots the same frame reads, at three times the legacy traffic (a42_recon.md §1.5(a)).
       Offset and size are multiples of 4 (whole clusters of a whole slot), which vkCmdFillBuffer
       requires, and the buffer carries TRANSFER_DST (LightManager.cpp:91-94). */
    const VkCommandBuffer nativeCmdBuffer = static_cast<VkCommandBuffer>(
        pCommandList->getNativeObject(nvrhi::ObjectTypes::VK_CommandBuffer).pointer);

    bool anyFill = false;

    for (uint32_t i = 0; i < LIGHT_STATS_SLOT_COUNT; i++)
    {
        /* The slot of this frame is filled at every rotation, because the raygen accumulates into
           it; the others only while the lists have grown past what they were last filled up to -
           exactly the legacy condition, which is what leaves the frame's read slot (frameId - 1)
           accumulated by the frame before it instead of zeroing it underneath. */
        if (i != slot && statsClusterCleared[i] >= clusterTarget)
        {
            continue;
        }

        if (!anyFill)
        {
            /* Into the fill's state and out of the UnorderedAccess claim the wrap starts every
               list with, committed before the native fill: a pending barrier would otherwise be
               flushed after it and the fill would run unordered against the previous frame's
               raygen atomics it overwrites. The fill is recorded on this wrap - the one the
               binding set binds - because NVRHI's barrier bookkeeping is per wrap object
               (a42_recon.md §1.5(b), §2.2). */
            pCommandList->setBufferState(target.lightWraps[LIGHT_STATS_BUFFER_INDEX],
                                         nvrhi::ResourceStates::CopyDest);
            pCommandList->commitBarriers();
            anyFill = true;
        }

        vkCmdFillBuffer(nativeCmdBuffer, statsBuffer, slotSize * i, fillSize, 0);

        // This slot is zero up to the target now, the pass's mirror of statsClusterCleared: the
        // next frames skip it again until the lists grow.
        statsClusterCleared[i] = clusterTarget;
    }

    uint32_t        statsResetCount = 0;
    bool            clearStatsHistory = false;
    const uint32_t *pStatsResets = lightManager->GetClusterStatsResets(frameIndex, statsResetCount, clearStatsHistory);

    if (statsResetCount > 0 || clearStatsHistory)
    {
        if (!anyFill)
        {
            pCommandList->setBufferState(target.lightWraps[LIGHT_STATS_BUFFER_INDEX],
                                         nvrhi::ResourceStates::CopyDest);
            pCommandList->commitBarriers();
            anyFill = true;
        }

        const uint32_t readSlots[2] = { (slot + 1u) % LIGHT_STATS_SLOT_COUNT, (slot + 2u) % LIGHT_STATS_SLOT_COUNT };

        if (clearStatsHistory)
        {
            for (uint32_t r = 0; r < 2; r++)
            {
                vkCmdFillBuffer(nativeCmdBuffer, statsBuffer, slotSize * readSlots[r], slotSize, 0);
                statsClusterCleared[readSlots[r]] = clusterTarget;
            }
        }

        if (statsResetCount > 0 && pStatsResets != nullptr)
        {
            const ClusterStatsResetLayout resetLayout = { slotSize, clusterSize, clusterTarget };
            RecordClusterStatsResets(
                nativeCmdBuffer, statsBuffer, resetLayout, readSlots, pStatsResets, statsResetCount);
        }
    }

    if (anyFill)
    {
        lightStatsFillCount++;
        /* Back to the state the set-6 UAV binding requires. The pending CopyDest ->
           UnorderedAccess barrier is committed by the setRayTracingState of this list, which also
           emits the same-state UAV barrier that orders the previous submissions' atomics before
           this frame's (a42_recon.md §2.2). */
        pCommandList->setBufferState(target.lightWraps[LIGHT_STATS_BUFFER_INDEX],
                                     nvrhi::ResourceStates::UnorderedAccess);
    }
}

bool RhiRtDirectPass::LoadShader(const char *pFileName, nvrhi::ShaderType type, nvrhi::ShaderHandle &result)
{
    const std::string path = shaderFolderPath + pFileName;

    // The helper stays silent about a missing or unreadable blob, so that this class keeps its own
    // warning and its 'created == false' path (RhiPipeline.h).
    result = rhi::loadShader(device, path, type, pFileName);
    if (result == nullptr)
    {
        LogMessage(print, "Warning: RHI: cannot load the direct RT pass shader \"" + path + "\"");
        return false;
    }

    return true;
}
