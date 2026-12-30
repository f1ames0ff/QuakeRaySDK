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

#include "RhiRtPrimaryPass.h"

#include "RhiDescriptors.h"
#include "RhiFrameContext.h"
#include "RhiPipeline.h"
#include "RhiResources.h"
#include "RhiTextureSource.h"
#include "RhiTextureTable.h"

#include "../Framebuffers.h"
#include "../Generated/ShaderCommonC.h"
#include "../RayStats.h"
#include "../ResolutionState.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <tuple>

using namespace qray;

namespace
{

// Primary visibility compute shaders (Compute + inline RayQuery).
// CmPrimary.comp.spv serves as the fallback path (e.g. glassBlur or when vis-buffer is unavailable).
const char *const RAYGEN_SHADER_FILE_NAME = "CmPrimary.comp.spv";
const char *const VIS_TRACE_SHADER_FILE_NAME = "CmPrimaryVisTrace.comp.spv";
const char *const SHADE_FAST_SHADER_FILE_NAME = "CmPrimaryShadeFast.comp.spv";
const char *const SHADE_COMPLEX_SHADER_FILE_NAME = "CmPrimaryShadeComplex.comp.spv";
constexpr uint32_t TILE_ARGS_BUFFER_BYTES = 8u * sizeof(uint32_t);

// Shared descriptor-set order transcribed as DESC_SET_* by the compute RT shaders. The order is
// NOT the raster passes' order and is what the pipeline's bindingLayouts order has to follow,
// because the pinned backend's legacy binding mode makes the list position the descriptor set
// number (vulkan-resource-bindings.cpp:1090-1099).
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
constexpr uint32_t SET_SURFACE_STAINS = 12;
constexpr uint32_t SET_LIQUID_WAVES = 13;
constexpr uint32_t SET_OCCLUDER_DEPTH = 14;
constexpr uint32_t PIPELINE_SET_COUNT = 15;

static_assert(SET_TLAS == 0 && SET_FRAMEBUFFERS == 1 && SET_GLOBAL_UNIFORM == 2 &&
              SET_VERTEX_DATA == 3 && SET_TEXTURES == 4 && SET_RANDOM == 5 &&
              SET_LIGHT_SOURCES == 6 && SET_CUBEMAPS == 7 && SET_RENDER_CUBEMAP == 8 &&
              SET_PORTALS == 9 && SET_VOLUMETRIC == 10 && SET_RAY_STATS == 11 &&
              SET_SURFACE_STAINS == 12 && SET_LIQUID_WAVES == 13 &&
              SET_OCCLUDER_DEPTH == 14 && PIPELINE_SET_COUNT == 15,
              "the RT set order is frozen by the engine's RT shaders");

// The 30 storage images `CmPrimary.comp` writes (including `framebufQ2ParticleLayer`, cleared
// here because inactive tiles skip `CmReflRefr`), by the engine's image indices.
constexpr uint32_t FRAMEBUFFER_UAV_COUNT = 30;
constexpr FramebufferImageIndex FRAMEBUFFER_UAV_IMAGES[FRAMEBUFFER_UAV_COUNT] =
{
    FB_IMAGE_INDEX_ALBEDO,                       //  0  framebufAlbedo
    FB_IMAGE_INDEX_IS_SKY,                       //  2  framebufIsSky
    FB_IMAGE_INDEX_NORMAL,                       //  3  framebufNormal
    FB_IMAGE_INDEX_NORMAL_GEOMETRY,              //  5  framebufNormalGeometry
    FB_IMAGE_INDEX_METALLIC_ROUGHNESS,           //  7  framebufMetallicRoughness
    FB_IMAGE_INDEX_DEPTH_WORLD,                  //  9  framebufDepthWorld
    FB_IMAGE_INDEX_DEPTH_GRAD,                   // 11  framebufDepthGrad
    FB_IMAGE_INDEX_DEPTH_NDC,                    // 12  framebufDepthNdc
    FB_IMAGE_INDEX_MOTION,                       // 13  framebufMotion
    FB_IMAGE_INDEX_SURFACE_POSITION,             // 19  framebufSurfacePosition
    FB_IMAGE_INDEX_VISIBILITY_BUFFER,            // 21  framebufVisibilityBuffer
    FB_IMAGE_INDEX_VIEW_DIRECTION,               // 23  framebufViewDirection
    FB_IMAGE_INDEX_PRIMARY_TO_REFL_REFR,         // 25  framebufPrimaryToReflRefr
    FB_IMAGE_INDEX_THROUGHPUT,                   // 26  framebufThroughput
    FB_IMAGE_INDEX_MOTION_DLSS,                  // 31  framebufMotionDlss
    FB_IMAGE_INDEX_ACID_FOG_R_T,                 // 59  framebufAcidFogRT
    FB_IMAGE_INDEX_SCREEN_EMIS_R_T,              // 61  framebufScreenEmisRT
    FB_IMAGE_INDEX_Q2_VIEW_DEPTH,                // 81  framebufQ2ViewDepth
    FB_IMAGE_INDEX_Q2_BASE_COLOR,                // 83  framebufQ2BaseColor
    FB_IMAGE_INDEX_Q2_METALLIC,                  // 85  framebufQ2Metallic
    FB_IMAGE_INDEX_Q2_BOUNCE_THROUGHPUT,         // 87  framebufQ2BounceThroughput
    FB_IMAGE_INDEX_Q2_TRANSPARENT,               // 88  framebufQ2Transparent
    FB_IMAGE_INDEX_Q2_GOD_RAYS_THROUGHPUT_DIST,  // 89  framebufQ2GodRaysThroughputDist
    FB_IMAGE_INDEX_Q2_FOG_ACCUM,                 // 90  framebufQ2FogAccum
    FB_IMAGE_INDEX_Q2_RNG_SEED,                  // 121 framebufQ2RngSeed
    FB_IMAGE_INDEX_Q2_CLUSTER,                   // 123 framebufQ2Cluster
    FB_IMAGE_INDEX_Q2_GLASS_FILTER,
    FB_IMAGE_INDEX_Q2_GLASS_REFLECTION,
    FB_IMAGE_INDEX_Q2_SUBSURFACE,
    FB_IMAGE_INDEX_Q2_PARTICLE_LAYER,            // 131 framebufQ2ParticleLayer (cleared for indirect reflrefr)
};
constexpr uint32_t VISIBILITY_BUFFER_UAV_SLOT = 10u;
static_assert(FRAMEBUFFER_UAV_IMAGES[VISIBILITY_BUFFER_UAV_SLOT] == FB_IMAGE_INDEX_VISIBILITY_BUFFER,
              "VISIBILITY_BUFFER_UAV_SLOT must match FRAMEBUFFER_UAV_IMAGES");

// Set 3's bindings: vertex data, indices and the geometry-instance buffer `getTriangle` reads.
// Binding 5 (`geomIndexPrevToCur`) is left out because the raygen's module does not reference it;
// the rest are the eight declarations of VertexData.hlsli, seven of which are statically used.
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

// Specialization constant of `CmPrimary.comp`: [[vk::constant_id(0)]] const uint
// maxAlbedoLayerCount = 0. Set to `primaryRaysMaxAlbedoLayers` (2) via createShaderSpecialization.
constexpr uint32_t MAX_ALBEDO_LAYERS_SPEC_ID = 0;
constexpr uint32_t PRIMARY_RAYS_MAX_ALBEDO_LAYERS = 2;

// The engine's cubemap capacity: CubemapManager.cpp:30 MAX_CUBEMAP_COUNT. The cubemap table of set
// 7 is filled with the placeholder cube up to this capacity, so any `skyCubemapIndex` the uniform
// can carry stays inside the descriptor array.
constexpr uint32_t CUBEMAP_TABLE_CAPACITY = 32;

// RtRayStats = uint counts[RAY_STATS_CATEGORY_COUNT] + uint chunkVisMask[RAY_STATS_CHUNK_VIS_WORDS].
constexpr uint32_t RAY_STATS_BUFFER_SIZE = RayStats::GetBufferByteSize();

// The flags that make a framebuffer image a size other than the render size. None of the 26 images
// above carries one today (measured against the generated tables), so the module may wrap them at
// the render resolution; a future shader change that adds one is caught by Render's check instead
// of producing a wrongly sized native view.
constexpr uint32_t NOT_RENDER_SIZED_FLAGS =
    FB_IMAGE_FLAGS_FRAMEBUF_FLAGS_FORCE_SIZE_1_2 |
    FB_IMAGE_FLAGS_FRAMEBUF_FLAGS_FORCE_SIZE_1_3 |
    FB_IMAGE_FLAGS_FRAMEBUF_FLAGS_FORCE_SIZE_1_4 |
    FB_IMAGE_FLAGS_FRAMEBUF_FLAGS_FORCE_SIZE_1_8 |
    FB_IMAGE_FLAGS_FRAMEBUF_FLAGS_FORCE_SIZE_1_16 |
    FB_IMAGE_FLAGS_FRAMEBUF_FLAGS_FORCE_SIZE_1_32 |
    FB_IMAGE_FLAGS_FRAMEBUF_FLAGS_UPSCALED_SIZE |
    FB_IMAGE_FLAGS_FRAMEBUF_FLAGS_SINGLE_PIXEL_SIZE;

// The engine render cubemap's level count and the shader's SKY_MIP_COUNT (RenderCubemap.cpp:34-37
// creates both cubes with cubemapMipLevels = 11; RaygenCommon.hlsli:390 defines SKY_MIP_COUNT
// 11.0): `getSkyFiltered` scales its lod by the mip count, so a shorter chain would clamp the
// ambient/roughness lookups to its last mip. Set 8's real cubes have to carry the full chain.
constexpr uint32_t RENDER_CUBEMAP_MIP_COUNT = 11;

// The shape the shader's `renderCubemap.SampleLevel(renderCubemap_Sampler, direction, lod)` reads
// and the engine render cubemap has (RenderCubemap.cpp:34-37, :489-503): a six-layer
// R16G16B16A16_SFLOAT cube of square faces with the eleven-mip chain above. A desc outside it is a
// host-side mistake, not a per-frame condition: SetRenderCubemap refuses it with a one-shot
// warning and the placeholder stays.
bool IsRenderCubemapDesc(const nvrhi::TextureDesc &desc)
{
    return desc.dimension == nvrhi::TextureDimension::TextureCube &&
           desc.format == nvrhi::Format::RGBA16_FLOAT &&
           desc.arraySize == 6 &&
           desc.width > 0 && desc.width == desc.height &&
           desc.mipLevels >= RENDER_CUBEMAP_MIP_COUNT;
}

// The engine's set-8 sampler: QR_SAMPLER_FILTER_LINEAR with REPEAT on both axes
// (RenderCubemap.cpp:696-697; SamplerManager.cpp:142 fills W with REPEAT too). A different sampler
// changes the sky look silently, so SetRenderCubemap reports a deviation once and still uses what
// it got.
bool IsRenderCubemapSampler(const nvrhi::SamplerDesc &desc)
{
    return desc.minFilter && desc.magFilter &&
           desc.addressU == nvrhi::SamplerAddressMode::Repeat &&
           desc.addressV == nvrhi::SamplerAddressMode::Repeat &&
           desc.addressW == nvrhi::SamplerAddressMode::Repeat;
}

void LogMessage(const RhiRtPrimaryPass::PrintFunction &print, const std::string &message)
{
    if (print != nullptr)
    {
        print(message.c_str());
    }
}

bool EnsurePrimaryTileBuffer(nvrhi::IDevice *pDevice,
                             const RhiRtPrimaryPass::PrintFunction &print,
                             nvrhi::BufferHandle &buffer,
                             const nvrhi::BufferDesc &desc,
                             const char *pWarning)
{
    if (buffer != nullptr)
    {
        return true;
    }
    buffer = rhi::createBuffer(pDevice, desc, desc.debugName);
    if (buffer == nullptr)
    {
        LogMessage(print, pWarning);
        return false;
    }
    return true;
}

}

RhiRtPrimaryPass::RhiRtPrimaryPass() = default;

RhiRtPrimaryPass::~RhiRtPrimaryPass()
{
    if (device != nullptr)
    {
        // The wraps reference engine images and the shader table references the pipeline; the host
        // destroys the pass while it can still idle the device (VulkanDevice does that before the
        // skeleton as well), so nothing has to go through a retire queue here.
        device->waitForIdle();
    }

    DestroyRtResources();
    DestroyComputeResources();

    for (Target &target : targets)
    {
        target.primaryTilesSet = nullptr;
        target.tileArgsIndirectBuf = nullptr;
        target.tileArgsUavBuf = nullptr;
        target.tileCoordsBuf = nullptr;
        target.tileCapacity = 0u;
        target.occluderDepthSet = nullptr;
        target.occluderDepthTexture = nullptr;
        target.reflRefrActiveTiles = nullptr;
        target.reflRefrIndirectArgs = nullptr;
        target.reflRefrTileCapacity = 0u;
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
        std::memset(target.imageHandles, 0, sizeof(target.imageHandles));
        std::memset(target.imageWidths, 0, sizeof(target.imageWidths));
        std::memset(target.imageHeights, 0, sizeof(target.imageHeights));
        target.width = 0;
        target.height = 0;
    }

    // The engine RayStats buffers are destroyed after this pass (VulkanDevice_Init.cpp:855 before
    // :917) and the waitForIdle above has drained every list that could reference the wraps.
    auto clearRayStatsArray = [](VkBuffer (&handles)[MAX_FRAMES_IN_FLIGHT],
                                 nvrhi::BufferHandle (&wraps)[MAX_FRAMES_IN_FLIGHT],
                                 nvrhi::BindingSetHandle (&sets)[MAX_FRAMES_IN_FLIGHT])
    {
        for (nvrhi::BindingSetHandle &set : sets)
        {
            set = nullptr;
        }
        for (nvrhi::BufferHandle &wrap : wraps)
        {
            wrap = nullptr;
        }
        for (VkBuffer &handle : handles)
        {
            handle = VK_NULL_HANDLE;
        }
    };
    occluderDepthFallbackSet = nullptr;
    occluderDepthFallbackTexture = nullptr;
    occluderDepthFallbackTiles = nullptr;
    occluderDepthFallbackIndirectArgs = nullptr;
    asyncRayStatsFallbackSet = nullptr;
    asyncRayStatsFallbackBuffer = nullptr;
    rayStatsFallbackSet = nullptr;
    rayStatsFallbackBuffer = nullptr;
    clearRayStatsArray(rayStatsHandles, rayStatsWraps, rayStatsSets);
    clearRayStatsArray(asyncRayStatsHandles, asyncRayStatsWraps, asyncRayStatsSets);
    rayStats = nullptr;
    renderCubemapSet = nullptr;
    renderCubemapSetSampler = nullptr;
    renderCubemapSampler = nullptr;
    renderEnvCubemapSetTexture = nullptr;
    renderEnvCubemapTexture = nullptr;
    renderCubemapSetTexture = nullptr;
    renderCubemapTexture = nullptr;
    dummyCubemapSampler = nullptr;
    dummyCubemapTexture = nullptr;
    cubemapTable = nullptr;
    holeSet = nullptr;
    primaryTilesLayout = nullptr;
    occluderDepthLayout = nullptr;
    rayStatsLayout = nullptr;
    renderCubemapLayout = nullptr;
    cubemapLayout = nullptr;
    holeLayout = nullptr;
    vertexDataLayout = nullptr;
    uniformLayout = nullptr;
    framebufferLayout = nullptr;
    tlasLayout = nullptr;
    specializedRaygenShader = nullptr;
    raygenShader = nullptr;
}

bool RhiRtPrimaryPass::ValidateCreateInputs()
{
    if (device == nullptr)
    {
        LogMessage(print, "Warning: RHI: the primary RT pass needs an RHI device");
        return false;
    }

    if (frameContext == nullptr || !frameContext->IsCreated())
    {
        LogMessage(print, "Warning: RHI: the primary RT pass needs the frame context of the RHI layer");
        return false;
    }

    if (textureTable == nullptr || !textureTable->IsCreated() ||
        textureTable->GetLayout() == nullptr || textureTable->GetTable() == nullptr)
    {
        LogMessage(print, "Warning: RHI: the primary RT pass needs the shared RHI texture table (set 4)");
        return false;
    }

    // Set 4 has to be the table's own layout and set 7 is another bindless layout, so the pipeline
    // declares twelve binding layouts. The pinned NVRHI's cap is 8 and the build raises it to 16
    // through third_party/nvrhi-max-binding-layouts.patch; without that patch the layout vector
    // would overflow, so the pass refuses to create instead. 'if constexpr' keeps the check out of
    // the compiled path of a patched build.
    if constexpr (nvrhi::c_MaxBindingLayouts < PIPELINE_SET_COUNT)
    {
        LogMessage(print, "Warning: RHI: the primary RT pass needs c_MaxBindingLayouts >= " +
                          std::to_string(PIPELINE_SET_COUNT) +
                          " (apply third_party/nvrhi-max-binding-layouts.patch)");
        return false;
    }

    return true;
}

bool RhiRtPrimaryPass::ArePrimaryLayoutsCreated() const
{
    return tlasLayout != nullptr && framebufferLayout != nullptr && uniformLayout != nullptr &&
           vertexDataLayout != nullptr && cubemapLayout != nullptr && renderCubemapLayout != nullptr &&
           rayStatsLayout != nullptr;
}

bool RhiRtPrimaryPass::CreateBindingLayouts()
{
    {
        // Set 0: the top-level AS at raw binding 0.
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.addItem(nvrhi::BindingLayoutItem::RayTracingAccelStruct(BINDING_ACCELERATION_STRUCTURE_MAIN));

        tlasLayout = device->createBindingLayout(desc);
    }
    {
        // Set 1: one UAV item per storage image, at the engine's raw binding of that image
        // (ShFramebuffers_Bindings, the identity for these 29 indices). A partial layout: a binding
        // the module does not declare needs no descriptor.
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setUnorderedAccessViewOffset(0));

        for (uint32_t i = 0; i < FRAMEBUFFER_UAV_COUNT; i++)
        {
            desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(ShFramebuffers_Bindings[FRAMEBUFFER_UAV_IMAGES[i]]));
        }

        framebufferLayout = device->createBindingLayout(desc);
    }
    {
        // Set 2: the global uniform at raw binding 0 (DXC's default would put it at 256).
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setConstantBufferOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(BINDING_GLOBAL_UNIFORM));

        uniformLayout = device->createBindingLayout(desc);
    }
    {
        // Set 3: the vertex-data storage buffers at their raw bindings (shaderResource offset 0 is
        // NVRHI's default; it is set explicitly to document that the slot is the raw binding).
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setShaderResourceOffset(0));

        for (uint32_t i = 0; i < VERTEX_DATA_BUFFER_COUNT; i++)
        {
            desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(VERTEX_DATA_BINDINGS[i]));
        }

        vertexDataLayout = device->createBindingLayout(desc);
    }
    {
        // The holes at 5, 6, 9 and 10: a real, zero-item layout. NVRHI accepts it (the validation
        // device only rejects None items, zero sizes and duplicate bindings) and the backend creates
        // a VkDescriptorSetLayout with no bindings for it; the state still needs a real empty set
        // per position, because the automatic-barrier pass dereferences every entry
        // (vulkan-state-tracking.cpp:105) - the same shape the world pass's set-3 hole uses.
        // Visibility still has to be set: the validation device rejects a layout with
        // visibility = None (validation-device.cpp:1340-1344).
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;

        holeLayout = device->createBindingLayout(desc);
        if (holeLayout == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the primary RT pass empty layout");
            return false;
        }
    }
    {
        // Set 7: `globalCubemaps[]` is a runtime descriptor array of cubes (measured in the blob),
        // so the set has to be a bindless table - a regular single-item layout cannot express the
        // engine's array. The register-space order makes the textures binding 0 and the samplers
        // binding 1, the numbers the shader declares.
        nvrhi::BindlessLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.maxCapacity = CUBEMAP_TABLE_CAPACITY;
        desc.layoutType = nvrhi::BindlessLayoutDesc::LayoutType::Immutable;
        desc.addRegisterSpace(nvrhi::BindingLayoutItem::Texture_SRV(BINDING_CUBEMAPS));
        desc.addRegisterSpace(nvrhi::BindingLayoutItem::Sampler(BINDING_CUBEMAPS_SAMPLER));

        cubemapLayout = device->createBindlessLayout(desc);
    }
    {
        // Set 8: visible + env cubemaps at raw 0/1 and their samplers at raw 2/3.
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setSamplerOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(BINDING_RENDER_CUBEMAP));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(BINDING_RENDER_CUBEMAP_ENV));
        desc.addItem(nvrhi::BindingLayoutItem::Sampler(BINDING_RENDER_CUBEMAP_SAMPLER));
        desc.addItem(nvrhi::BindingLayoutItem::Sampler(BINDING_RENDER_CUBEMAP_ENV_SAMPLER));

        renderCubemapLayout = device->createBindingLayout(desc);
    }
    {
        // Set 11: rtStats at raw binding 0 as an RWStructuredBuffer.
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::AllGraphics | nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setUnorderedAccessViewOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(0));

        rayStatsLayout = device->createBindingLayout(desc);
    }

    if (!ArePrimaryLayoutsCreated())
    {
        LogMessage(print, "Warning: RHI: failed to create a primary RT pass binding layout");
        return false;
    }

    return true;
}

bool RhiRtPrimaryPass::Create(nvrhi::IDevice *pDevice,
                             rhi::RhiFrameContext *pFrameContext,
                             rhi::RhiTextureTable *pTextureTable,
                             RayStats *pRayStats,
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
    rayStats = pRayStats;

    if (!ValidateCreateInputs())
    {
        return false;
    }

    // Defer loading/building the fallback CmPrimary compute pipeline until compute vis-buffer is
    // unavailable or a frame explicitly requires glassBlur. Shared layouts and bindings are always created.
    if (!CreateBindingLayouts())
    {
        return false;
    }

    // The real empty set that fills sets 5, 6, 9 and 10. One set bound at four positions is legal
    // Vulkan; the empty layouts are identical, and the backend binds the same VkDescriptorSet to
    // each index of the state's array (vulkan-resource-bindings.cpp:940-1019).
    holeSet = device->createBindingSet(nvrhi::BindingSetDesc(), holeLayout);
    if (holeSet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the primary RT pass empty binding set");
        return false;
    }

    if (!CreateCubemapPlaceholderResources() || !InitRayStatsResources() ||
        !CreateOccluderDepthResources())
    {
        return false;
    }

    if (!surfaceStainBinding.Create(device, frameContext, nvrhi::ShaderType::Compute))
    {
        LogMessage(print, "Warning: RHI: failed to create the primary RT pass surface-stain binding");
        return false;
    }
    if (!liquidWaveBinding.Create(device, frameContext, nvrhi::ShaderType::Compute))
    {
        LogMessage(print, "Warning: RHI: failed to create the primary RT pass liquid-wave binding");
        return false;
    }

    computePipelinesReady = CreateComputePipelines();
    if (!computePipelinesReady && !EnsureFallbackRtPipelineCreated())
    {
        return false;
    }
    created = true;
    return true;
}

bool RhiRtPrimaryPass::CreateCubemapPlaceholderResources()
{
    nvrhi::TextureDesc desc;
    desc.dimension = nvrhi::TextureDimension::TextureCube;
    desc.width = 1;
    desc.height = 1;
    desc.arraySize = 6;
    desc.format = nvrhi::Format::RGBA8_UNORM;
    desc.isShaderResource = true;
    desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    desc.keepInitialState = true;
    desc.debugName = "RhiRtPrimaryPass dummy cubemap";

    dummyCubemapTexture = rhi::createTexture(device, desc, desc.debugName);
    dummyCubemapSampler = rhi::createEngineTextureSampler(device, "RhiRtPrimaryPass dummy cubemap sampler");
    if (dummyCubemapTexture == nullptr || dummyCubemapSampler == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the primary RT pass placeholder cubemap");
        return false;
    }

    cubemapTable = rhi::createTextureTable(device, cubemapLayout, "RhiRtPrimaryPass cubemaps (placeholder)");
    if (cubemapTable == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the primary RT pass cubemap table");
        return false;
    }

    for (uint32_t slot = 0; slot < CUBEMAP_TABLE_CAPACITY; slot++)
    {
        if (!rhi::setTexture(device, cubemapTable, slot, dummyCubemapTexture) ||
            !rhi::setSampler(device, cubemapTable, slot, dummyCubemapSampler))
        {
            LogMessage(print, "Warning: RHI: failed to fill the primary RT pass cubemap table");
            return false;
        }
    }

    return PrepareRenderCubemapSet();
}

bool RhiRtPrimaryPass::CreateOccluderDepthResources()
{
    nvrhi::BindingLayoutDesc layoutDesc;
    layoutDesc.visibility = nvrhi::ShaderType::Compute;
    layoutDesc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setUnorderedAccessViewOffset(0));
    layoutDesc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(0));
    layoutDesc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(1));
    layoutDesc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(2));
    occluderDepthLayout = device->createBindingLayout(layoutDesc);
    if (occluderDepthLayout == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the primary RT pass occluder depth layout");
        return false;
    }

    nvrhi::TextureDesc occDesc;
    occDesc.dimension = nvrhi::TextureDimension::Texture2D;
    occDesc.width = 1;
    occDesc.height = 1;
    occDesc.format = nvrhi::Format::R32_FLOAT;
    occDesc.isShaderResource = true;
    occDesc.isUAV = true;
    occDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    occDesc.keepInitialState = true;
    occDesc.debugName = "RhiRtPrimaryPass_OccluderDepthFallback";

    occluderDepthFallbackTexture = rhi::createTexture(device, occDesc, occDesc.debugName);

    nvrhi::BufferDesc tileDesc;
    tileDesc.byteSize = sizeof(uint32_t);
    tileDesc.structStride = sizeof(uint32_t);
    tileDesc.canHaveUAVs = true;
    tileDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    tileDesc.keepInitialState = true;
    tileDesc.debugName = "RhiRtPrimaryPass_ReflRefrTilesFallback";
    occluderDepthFallbackTiles = rhi::createBuffer(device, tileDesc, tileDesc.debugName);

    nvrhi::BufferDesc argsDesc;
    argsDesc.byteSize = 4u * sizeof(uint32_t);
    argsDesc.structStride = sizeof(uint32_t);
    argsDesc.canHaveUAVs = true;
    argsDesc.isDrawIndirectArgs = true;
    argsDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    argsDesc.keepInitialState = true;
    argsDesc.debugName = "RhiRtPrimaryPass_ReflRefrArgsFallback";
    occluderDepthFallbackIndirectArgs = rhi::createBuffer(device, argsDesc, argsDesc.debugName);

    if (occluderDepthFallbackTexture != nullptr && occluderDepthFallbackTiles != nullptr &&
        occluderDepthFallbackIndirectArgs != nullptr)
    {
        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(0, occluderDepthFallbackTexture));
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(1, occluderDepthFallbackTiles));
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(2, occluderDepthFallbackIndirectArgs));
        occluderDepthFallbackSet = device->createBindingSet(setDesc, occluderDepthLayout);
    }
    if (occluderDepthFallbackTexture == nullptr || occluderDepthFallbackTiles == nullptr ||
        occluderDepthFallbackIndirectArgs == nullptr || occluderDepthFallbackSet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the primary RT pass occluder depth fallback");
        return false;
    }

    nvrhi::CommandListHandle initList = device->createCommandList();
    if (initList != nullptr)
    {
        initList->open();
        const uint32_t zeroTile = 0u;
        const uint32_t initArgs[4] = { 0u, 1u, 1u, 0u };
        initList->writeBuffer(occluderDepthFallbackTiles, &zeroTile, sizeof(zeroTile), 0u);
        initList->writeBuffer(occluderDepthFallbackIndirectArgs, initArgs, sizeof(initArgs), 0u);
        initList->close();
        device->executeCommandList(initList, nvrhi::CommandQueue::Graphics);
        device->waitForIdle();
    }
    return true;
}

void RhiRtPrimaryPass::ResetReflRefrIndirectArgs(nvrhi::ICommandList *pCommandList, const Target &target)
{
    if (pCommandList == nullptr || target.reflRefrIndirectArgs == nullptr)
    {
        return;
    }

    const uint32_t initArgs[4] = { 0u, 1u, 1u, 0u };
    pCommandList->writeBuffer(target.reflRefrIndirectArgs.Get(), initArgs, sizeof(initArgs), 0u);
}

bool RhiRtPrimaryPass::EnsureReflRefrTileBuffers(Target &target, uint32_t frameIndex,
                                                 uint32_t tileCapacity,
                                                 nvrhi::ICommandList *pInitCommandList)
{
    if (target.reflRefrActiveTiles == nullptr)
    {
        nvrhi::BufferDesc tileDesc;
        tileDesc.byteSize = uint64_t(tileCapacity) * sizeof(uint32_t);
        tileDesc.structStride = sizeof(uint32_t);
        tileDesc.canHaveUAVs = true;
        tileDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
        tileDesc.keepInitialState = true;
        tileDesc.debugName = "RhiRtPrimaryPass_ReflRefrTiles frame " + std::to_string(frameIndex);

        target.reflRefrActiveTiles = rhi::createBuffer(device, tileDesc, tileDesc.debugName);
        if (target.reflRefrActiveTiles == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the primary RT pass reflrefr active-tile buffer");
            ReleaseOccluderDepthTarget(target);
            return false;
        }
        target.reflRefrTileCapacity = tileCapacity;
    }

    if (target.reflRefrIndirectArgs == nullptr)
    {
        nvrhi::BufferDesc argsDesc;
        argsDesc.byteSize = 4u * sizeof(uint32_t);
        argsDesc.structStride = sizeof(uint32_t);
        argsDesc.canHaveUAVs = true;
        argsDesc.isDrawIndirectArgs = true;
        argsDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
        argsDesc.keepInitialState = true;
        argsDesc.debugName = "RhiRtPrimaryPass_ReflRefrArgs frame " + std::to_string(frameIndex);

        target.reflRefrIndirectArgs = rhi::createBuffer(device, argsDesc, argsDesc.debugName);
        if (target.reflRefrIndirectArgs == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the primary RT pass reflrefr indirect-args buffer");
            ReleaseOccluderDepthTarget(target);
            return false;
        }
        ResetReflRefrIndirectArgs(pInitCommandList, target);
    }

    return true;
}

bool RhiRtPrimaryPass::EnsureOccluderDepthTarget(Target &target, uint32_t frameIndex,
                                                 uint32_t width, uint32_t height,
                                                 nvrhi::ICommandList *pInitCommandList)
{
    const uint32_t tilesX = (width + 7u) / 8u;
    const uint32_t tilesY = (height + 7u) / 8u;
    const uint32_t tileCapacity = std::max(1u, 2u * tilesX * tilesY);

    if (target.occluderDepthTexture != nullptr &&
        (target.occluderDepthWidth != width || target.occluderDepthHeight != height ||
         target.reflRefrTileCapacity != tileCapacity))
    {
        ReleaseOccluderDepthTarget(target);
    }

    if (target.occluderDepthTexture == nullptr)
    {
        nvrhi::TextureDesc occDesc;
        occDesc.dimension = nvrhi::TextureDimension::Texture2D;
        occDesc.width = width;
        occDesc.height = height;
        occDesc.format = nvrhi::Format::R32_FLOAT;
        occDesc.isShaderResource = true;
        occDesc.isUAV = true;
        occDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
        occDesc.keepInitialState = true;
        occDesc.debugName = "RhiRtPrimaryPass_OccluderDepth frame " + std::to_string(frameIndex);

        target.occluderDepthTexture = rhi::createTexture(device, occDesc, occDesc.debugName);
        if (target.occluderDepthTexture == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the primary RT pass occluder depth texture");
            return false;
        }
        target.occluderDepthWidth = width;
        target.occluderDepthHeight = height;
    }

    if (!EnsureReflRefrTileBuffers(target, frameIndex, tileCapacity, pInitCommandList))
    {
        return false;
    }

    if (target.occluderDepthSet == nullptr)
    {
        nvrhi::BindingSetDesc occSetDesc;
        occSetDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(0, target.occluderDepthTexture));
        occSetDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(1, target.reflRefrActiveTiles));
        occSetDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(2, target.reflRefrIndirectArgs));
        target.occluderDepthSet = device->createBindingSet(occSetDesc, occluderDepthLayout);
        if (target.occluderDepthSet == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the primary RT pass occluder depth binding set");
            return false;
        }
    }
    return true;
}

bool RhiRtPrimaryPass::PrepareOccluderDepthTarget(uint32_t frameIndex, uint32_t width, uint32_t height,
                                                  nvrhi::ICommandList *pInitCommandList)
{
    if (!created || frameIndex >= MAX_FRAMES_IN_FLIGHT || width == 0u || height == 0u)
    {
        return false;
    }

    return EnsureOccluderDepthTarget(targets[frameIndex], frameIndex, width, height, pInitCommandList);
}

bool RhiRtPrimaryPass::EnsureFramebufferSet(Target &target)
{
    if (target.framebufferSet != nullptr)
    {
        return true;
    }
    nvrhi::BindingSetDesc setDesc;
    for (uint32_t i = 0; i < FRAMEBUFFER_UAV_COUNT; i++)
    {
        setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
            ShFramebuffers_Bindings[FRAMEBUFFER_UAV_IMAGES[i]], target.framebufferTextures[i]));
    }
    target.framebufferSet = device->createBindingSet(setDesc, framebufferLayout);
    if (target.framebufferSet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the primary RT pass framebuffer binding set");
        return false;
    }
    return true;
}

void RhiRtPrimaryPass::SetRenderCubemaps(nvrhi::ITexture *pCubemap,
                                           nvrhi::ITexture *pEnvCubemap,
                                           nvrhi::ISampler *pSampler)
{
    if (pCubemap == nullptr || pEnvCubemap == nullptr || pSampler == nullptr)
    {
        // The placeholder fallback: the module keeps its 1x1 dummy in set 8 until valid pairs
        // arrive (or again after a null call).
        renderCubemapTexture = nullptr;
        renderEnvCubemapTexture = nullptr;
        renderCubemapSampler = nullptr;
        return;
    }

    // The shape of the procedural-sky module's cubes: see IsRenderCubemapDesc. A desc outside it is
    // refused with a one-shot warning and the placeholder stays in place.
    if (!IsRenderCubemapDesc(pCubemap->getDesc()) || !IsRenderCubemapDesc(pEnvCubemap->getDesc()))
    {
        if (!warnedBadRenderCubemap)
        {
            warnedBadRenderCubemap = true;
            LogMessage(print, "Warning: RHI: the primary RT pass render cubemap (set 8) has to be a "
                              "six-layer RGBA16F TextureCube with square faces and at least eleven mips");
        }
        renderCubemapTexture = nullptr;
        renderEnvCubemapTexture = nullptr;
        renderCubemapSampler = nullptr;
        return;
    }

    if (!IsRenderCubemapSampler(pSampler->getDesc()) && !warnedRenderCubemapSampler)
    {
        warnedRenderCubemapSampler = true;
        LogMessage(print, "Warning: RHI: the primary RT pass render-cubemap sampler is not the engine's "
                          "linear/repeat one; the sky lookups may shift");
    }

    renderCubemapTexture = pCubemap;
    renderEnvCubemapTexture = pEnvCubemap;
    renderCubemapSampler = pSampler;
}

bool RhiRtPrimaryPass::GatherFramebufferImages(FramebufferImageBatch &outBatch,
                                               uint32_t frameIndex,
                                               const Framebuffers *pFramebuffers,
                                               uint32_t width,
                                               uint32_t height)
{
    const ResolutionState resolutionState = { width, height, width, height };
    for (uint32_t i = 0; i < FRAMEBUFFER_UAV_COUNT; i++)
    {
        const FramebufferImageIndex index = FRAMEBUFFER_UAV_IMAGES[i];
        const bool isLazyStub = pFramebuffers->IsLazyStubImage(index);

        if (!isLazyStub && (ShFramebuffers_Flags[index] & NOT_RENDER_SIZED_FLAGS) != 0)
        {
            if (!warnedUnexpectedSize)
            {
                warnedUnexpectedSize = true;
                LogMessage(print, std::string("Warning: RHI: the primary RT pass writes \"") +
                                      ShFramebuffers_DebugNames[index] +
                                      "\", which is not render-sized; the trace is skipped");
            }
            return false;
        }

        const auto [image, view, format, extent] =
            pFramebuffers->GetImageHandles(index, frameIndex, resolutionState);

        outBatch.handles[i] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(image));
        outBatch.views[i] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(view));
        outBatch.formats[i] = format;
        outBatch.extents[i] = isLazyStub ? VkExtent2D{ 1u, 1u } : extent;

        if (outBatch.handles[i] == 0)
        {
            if (!warnedMissingFramebuffers)
            {
                warnedMissingFramebuffers = true;
                LogMessage(print, "Warning: RHI: the primary RT pass got no framebuffer image, the trace is skipped");
            }
            return false;
        }
    }
    return true;
}

bool RhiRtPrimaryPass::WrapFramebufferImages(Target &target,
                                             uint32_t frameIndex,
                                             const FramebufferImageBatch &batch,
                                             uint32_t width,
                                             uint32_t height)
{
    bool framebuffersChanged = target.width != width || target.height != height;
    for (uint32_t i = 0; i < FRAMEBUFFER_UAV_COUNT; i++)
    {
        framebuffersChanged = framebuffersChanged ||
                              target.imageHandles[i] != batch.handles[i] ||
                              target.imageWidths[i] != batch.extents[i].width ||
                              target.imageHeights[i] != batch.extents[i].height;
    }

    if (!framebuffersChanged)
    {
        return true;
    }

    ReleaseFramebufferTarget(target);

    for (uint32_t i = 0; i < FRAMEBUFFER_UAV_COUNT; i++)
    {
        const std::string debugName = std::string("RhiRtPrimaryPass ") +
                                      ShFramebuffers_DebugNames[FRAMEBUFFER_UAV_IMAGES[i]] +
                                      " frame " + std::to_string(frameIndex);

        target.framebufferTextures[i] = rhi::wrapEngineStorageImage(
            device, batch.handles[i], batch.views[i], batch.formats[i],
            batch.extents[i].width, batch.extents[i].height, debugName);

        if (target.framebufferTextures[i] == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to wrap a primary RT pass framebuffer image");
            ReleaseFramebufferTarget(target);
            return false;
        }
        target.imageWidths[i] = batch.extents[i].width;
        target.imageHeights[i] = batch.extents[i].height;
    }

    std::memcpy(target.imageHandles, batch.handles, sizeof(target.imageHandles));
    target.width = width;
    target.height = height;
    return true;
}

bool RhiRtPrimaryPass::PrepareFramebuffers(Target &target, uint32_t frameIndex,
                                           const Framebuffers *pFramebuffers,
                                           uint32_t width, uint32_t height, nvrhi::ICommandList *pCommandList)
{
    FramebufferImageBatch batch;
    if (!GatherFramebufferImages(batch, frameIndex, pFramebuffers, width, height) ||
        !WrapFramebufferImages(target, frameIndex, batch, width, height))
    {
        return false;
    }

    return EnsureFramebufferSet(target) && EnsureOccluderDepthTarget(target, frameIndex, width, height, pCommandList);
}

void RhiRtPrimaryPass::RecordComputeVisBuf(nvrhi::ICommandList *pCommandList,
                                           uint32_t frameIndex,
                                           Target &target,
                                           uint32_t width,
                                           uint32_t height)
{
    const uint32_t tilesX = (width + 7u) / 8u;
    const uint32_t tilesY = (height + 7u) / 8u;
    const uint32_t maxTiles = tilesX * tilesY;
    if (!EnsurePrimaryTileResources(target, frameIndex, maxTiles))
    {
        return;
    }

    const uint32_t initialArgs[8] = { 0u, 1u, 1u, 0u, 0u, 1u, 1u, 0u };
    rhi::writeBuffer(pCommandList, target.tileArgsUavBuf, initialArgs, sizeof(initialArgs));
    pCommandList->setBufferState(target.tileArgsUavBuf, nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->setBufferState(target.tileCoordsBuf, nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->commitBarriers();

    auto bindSets = [&](nvrhi::ComputeState &state)
    {
        state.addBindingSet(target.tlasSet);                                 // 0
        state.addBindingSet(target.framebufferSet);                          // 1
        state.addBindingSet(target.uniformSet);                              // 2
        state.addBindingSet(target.vertexDataSet);                           // 3
        state.addBindingSet(textureTable->GetTable());                       // 4
        state.addBindingSet(holeSet);                                        // 5
        state.addBindingSet(holeSet);                                        // 6
        state.addBindingSet(cubemapTable);                                   // 7
        state.addBindingSet(renderCubemapSet);                               // 8
        state.addBindingSet(target.primaryTilesSet);                         // 9
        state.addBindingSet(holeSet);                                        // 10
        state.addBindingSet(GetRayStatsSet(frameIndex));                     // 11
        state.addBindingSet(surfaceStainBinding.GetSet());                   // 12
        state.addBindingSet(liquidWaveBinding.GetSet(liquidWaveActiveAtlas));// 13
        state.addBindingSet(GetOccluderDepthSet(frameIndex));                // 14
    };

    {
        nvrhi::ComputeState visState;
        visState.pipeline = visTracePipeline;
        bindSets(visState);
        pCommandList->setComputeState(visState);
        pCommandList->dispatch(tilesX, tilesY, 1u);
    }

    pCommandList->setBufferState(target.tileArgsUavBuf, nvrhi::ResourceStates::CopySource);
    pCommandList->setBufferState(target.tileCoordsBuf, nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->setTextureState(
        target.framebufferTextures[VISIBILITY_BUFFER_UAV_SLOT],
        nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->setTextureState(
        target.occluderDepthTexture,
        nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->commitBarriers();

    pCommandList->copyBuffer(target.tileArgsIndirectBuf, 0u, target.tileArgsUavBuf, 0u, TILE_ARGS_BUFFER_BYTES);

    pCommandList->setBufferState(target.tileArgsUavBuf, nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->setBufferState(target.tileArgsIndirectBuf, nvrhi::ResourceStates::IndirectArgument);
    pCommandList->commitBarriers();

    {
        nvrhi::ComputeState fastState;
        fastState.pipeline = shadeFastPipeline;
        fastState.setIndirectParams(target.tileArgsIndirectBuf);
        bindSets(fastState);
        pCommandList->setComputeState(fastState);
        pCommandList->dispatchIndirect(0u);
    }
    {
        nvrhi::ComputeState complexState;
        complexState.pipeline = shadeComplexPipeline;
        complexState.setIndirectParams(target.tileArgsIndirectBuf);
        bindSets(complexState);
        pCommandList->setComputeState(complexState);
        pCommandList->dispatchIndirect(16u);
    }
}

void RhiRtPrimaryPass::RecordFallbackRt(nvrhi::ICommandList *pCommandList,
                                        uint32_t frameIndex,
                                        Target &target,
                                        uint32_t width,
                                        uint32_t height)
{
    nvrhi::ComputeState state;
    state.pipeline = pipeline;
    state.addBindingSet(target.tlasSet);                                 // 0
    state.addBindingSet(target.framebufferSet);                          // 1
    state.addBindingSet(target.uniformSet);                              // 2
    state.addBindingSet(target.vertexDataSet);                           // 3
    state.addBindingSet(textureTable->GetTable());                       // 4
    state.addBindingSet(holeSet);                                        // 5
    state.addBindingSet(holeSet);                                        // 6
    state.addBindingSet(cubemapTable);                                   // 7
    state.addBindingSet(renderCubemapSet);                               // 8
    state.addBindingSet(holeSet);                                        // 9
    state.addBindingSet(holeSet);                                        // 10
    state.addBindingSet(GetRayStatsSet(frameIndex));                     // 11
    state.addBindingSet(surfaceStainBinding.GetSet());                   // 12
    state.addBindingSet(liquidWaveBinding.GetSet(liquidWaveActiveAtlas));// 13
    state.addBindingSet(GetOccluderDepthSet(frameIndex));                // 14

    pCommandList->setComputeState(state);
    pCommandList->dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
}

void RhiRtPrimaryPass::Render(const RenderParams &params)
{
    if (!created || params.pCommandList == nullptr || params.frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    ResetReflRefrIndirectArgs(params.pCommandList, targets[params.frameIndex]);

    if (params.width == 0 || params.height == 0)
    {
        return;
    }

    if (params.pTopLevel == nullptr)
    {
        if (!warnedMissingTopLevel)
        {
            warnedMissingTopLevel = true;
            LogMessage(print, "Warning: RHI: the primary RT pass got no top-level acceleration structure, the trace is skipped");
        }
        return;
    }

    if (params.pFramebuffers == nullptr)
    {
        if (!warnedMissingFramebuffers)
        {
            warnedMissingFramebuffers = true;
            LogMessage(print, "Warning: RHI: the primary RT pass got no engine framebuffers, the trace is skipped");
        }
        return;
    }

    if (params.pUniformBuffer == nullptr)
    {
        if (!warnedMissingUniform)
        {
            warnedMissingUniform = true;
            LogMessage(print, "Warning: RHI: the primary RT pass got no global uniform, the trace is skipped");
        }
        return;
    }

    if (!params.vertexData.IsComplete())
    {
        if (!warnedMissingVertexData)
        {
            warnedMissingVertexData = true;
            LogMessage(print, "Warning: RHI: the primary RT pass got no vertex-data buffers, the trace is skipped");
        }
        return;
    }

    Target &target = targets[params.frameIndex];
    if (!PrepareFramebuffers(target, params.frameIndex, params.pFramebuffers, params.width, params.height, params.pCommandList) ||
        !PrepareTlasSet(target, params.pTopLevel) ||
        !PrepareUniformSet(target, params.pUniformBuffer) ||
        !PrepareVertexDataSet(target, params.vertexData))
    {
        return;
    }

    PrepareRayStatsSet(params.frameIndex);

    for (uint32_t i = 0; i < FRAMEBUFFER_UAV_COUNT; i++)
    {
        params.pCommandList->beginTrackingTextureState(
            target.framebufferTextures[i], nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
    }

    textureTable->TrackPendingTextures(params.pCommandList);

    if (!PrepareRenderCubemapSet())
    {
        return;
    }

    surfaceStainBinding.EnsureFallbackInitialized(params.pCommandList);
    liquidWaveBinding.EnsureFallbackInitialized(params.pCommandList);

    const bool useComputeVisBuf =
        !params.glassBlurEnabled &&
        computePipelinesReady &&
        device->queryFeatureSupport(nvrhi::Feature::RayQuery);
    if (useComputeVisBuf)
    {
        RecordComputeVisBuf(params.pCommandList, params.frameIndex, target, params.width, params.height);
    }
    else if (EnsureFallbackRtPipelineCreated())
    {
        RecordFallbackRt(params.pCommandList, params.frameIndex, target, params.width, params.height);
    }
}

void RhiRtPrimaryPass::ReleaseTargets()
{
    for (Target &target : targets)
    {
        ReleaseTarget(target);
    }
}

void RhiRtPrimaryPass::ReleaseFramebufferTarget(Target &target)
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
    std::memset(target.imageWidths, 0, sizeof(target.imageWidths));
    std::memset(target.imageHeights, 0, sizeof(target.imageHeights));
    target.width = 0;
    target.height = 0;
}

void RhiRtPrimaryPass::ReleasePrimaryTileTarget(Target &target)
{
    if (frameContext != nullptr)
    {
        if (target.primaryTilesSet != nullptr)
        {
            frameContext->Retire(target.primaryTilesSet);
        }
        if (target.tileCoordsBuf != nullptr)
        {
            frameContext->Retire(target.tileCoordsBuf);
        }
    }

    target.primaryTilesSet = nullptr;
    target.tileCoordsBuf = nullptr;
    target.tileCapacity = 0u;
}

bool RhiRtPrimaryPass::ArePrimaryTileResourcesReady(const Target &target, uint32_t maxTiles) const
{
    return target.tileCoordsBuf != nullptr && target.tileCapacity >= maxTiles &&
           target.tileArgsUavBuf != nullptr && target.tileArgsIndirectBuf != nullptr &&
           target.primaryTilesSet != nullptr;
}

bool RhiRtPrimaryPass::EnsurePrimaryTileBuffers(Target &target, uint32_t frameIndex, uint32_t maxTiles)
{
    if (target.tileCoordsBuf == nullptr)
    {
        nvrhi::BufferDesc coordsDesc;
        coordsDesc.byteSize = static_cast<uint64_t>(maxTiles) * 2u * sizeof(uint32_t);
        coordsDesc.structStride = sizeof(uint32_t);
        coordsDesc.canHaveUAVs = true;
        coordsDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
        coordsDesc.keepInitialState = true;
        coordsDesc.debugName = "RhiRtPrimaryPass_TileCoords frame " + std::to_string(frameIndex);
        if (!EnsurePrimaryTileBuffer(device, print, target.tileCoordsBuf, coordsDesc,
                                     "Warning: RHI: failed to create the primary tile coords buffer"))
        {
            return false;
        }
        target.tileCapacity = maxTiles;
    }

    nvrhi::BufferDesc argsDesc;
    argsDesc.byteSize = TILE_ARGS_BUFFER_BYTES;
    argsDesc.structStride = sizeof(uint32_t);
    argsDesc.canHaveUAVs = true;
    argsDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    argsDesc.keepInitialState = true;
    argsDesc.debugName = "RhiRtPrimaryPass_TileArgsUav frame " + std::to_string(frameIndex);
    if (!EnsurePrimaryTileBuffer(device, print, target.tileArgsUavBuf, argsDesc,
                                 "Warning: RHI: failed to create the primary tile args UAV buffer"))
    {
        return false;
    }

    nvrhi::BufferDesc indDesc;
    indDesc.byteSize = TILE_ARGS_BUFFER_BYTES;
    indDesc.structStride = sizeof(uint32_t);
    indDesc.isDrawIndirectArgs = true;
    indDesc.initialState = nvrhi::ResourceStates::IndirectArgument;
    indDesc.keepInitialState = true;
    indDesc.debugName = "RhiRtPrimaryPass_TileArgsIndirect frame " + std::to_string(frameIndex);
    return EnsurePrimaryTileBuffer(device, print, target.tileArgsIndirectBuf, indDesc,
                                   "Warning: RHI: failed to create the primary tile indirect args buffer");
}

bool RhiRtPrimaryPass::EnsurePrimaryTileResources(Target &target, uint32_t frameIndex, uint32_t maxTiles)
{
    if (ArePrimaryTileResourcesReady(target, maxTiles))
    {
        return true;
    }

    if (target.tileCoordsBuf != nullptr && target.tileCapacity < maxTiles)
    {
        ReleasePrimaryTileTarget(target);
    }

    if (!EnsurePrimaryTileBuffers(target, frameIndex, maxTiles))
    {
        return false;
    }

    if (target.primaryTilesSet == nullptr)
    {
        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(0u, target.tileCoordsBuf));
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(1u, target.tileArgsUavBuf));
        target.primaryTilesSet = device->createBindingSet(setDesc, primaryTilesLayout);
        if (target.primaryTilesSet == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the primary tiles binding set");
            return false;
        }
    }

    return true;
}

void RhiRtPrimaryPass::ReleaseOccluderDepthTarget(Target &target)
{
    if (frameContext != nullptr)
    {
        if (target.occluderDepthSet != nullptr)
        {
            frameContext->Retire(target.occluderDepthSet);
        }
        if (target.occluderDepthTexture != nullptr)
        {
            frameContext->Retire(target.occluderDepthTexture);
        }
        if (target.reflRefrActiveTiles != nullptr)
        {
            frameContext->Retire(target.reflRefrActiveTiles);
        }
        if (target.reflRefrIndirectArgs != nullptr)
        {
            frameContext->Retire(target.reflRefrIndirectArgs);
        }
    }

    target.occluderDepthSet = nullptr;
    target.occluderDepthTexture = nullptr;
    target.reflRefrActiveTiles = nullptr;
    target.reflRefrIndirectArgs = nullptr;
    target.reflRefrTileCapacity = 0u;
    target.occluderDepthWidth = 0u;
    target.occluderDepthHeight = 0u;
}

void RhiRtPrimaryPass::ReleaseTarget(Target &target)
{
    ReleaseFramebufferTarget(target);
    ReleaseOccluderDepthTarget(target);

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
}

bool RhiRtPrimaryPass::PrepareTlasSet(Target &target, nvrhi::rt::IAccelStruct *pTopLevel)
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

    target.tlasSet = device->createBindingSet(setDesc, tlasLayout);

    if (target.tlasSet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the primary RT pass TLAS binding set");
        return false;
    }

    target.topLevel = pTopLevel;
    return true;
}

bool RhiRtPrimaryPass::PrepareUniformSet(Target &target, nvrhi::IBuffer *pUniformBuffer)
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
            LogMessage(print, "Warning: RHI: the primary RT pass needs the global uniform as a static constant-buffer wrap");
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

    target.uniformSet = device->createBindingSet(setDesc, uniformLayout);

    if (target.uniformSet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the primary RT pass uniform binding set");
        return false;
    }

    target.uniformBuffer = pUniformBuffer;
    return true;
}

bool RhiRtPrimaryPass::PrepareVertexDataSet(Target &target, const VertexData &vertexData)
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
                LogMessage(print, "Warning: RHI: the primary RT pass vertex-data buffers need a non-zero structStride");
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

    target.vertexDataSet = device->createBindingSet(setDesc, vertexDataLayout);

    if (target.vertexDataSet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the primary RT pass vertex-data binding set");
        return false;
    }

    for (uint32_t i = 0; i < VERTEX_DATA_BUFFER_COUNT; i++)
    {
        target.vertexBuffers[i] = buffers[i];
    }

    return true;
}

bool RhiRtPrimaryPass::PrepareRenderCubemapSet()
{
    // The set follows the coordinator's keys: the real cube with its sampler, or the module's
    // placeholder pair while the handles are null. A pointer change (SetRenderCubemap, or a null
    // call restoring the placeholder) rebuilds it; the module starts with the null keys, which is
    // exactly the placeholder state of the set Create built, so the first Render is a no-op until
    // the setter changes something. The replaced set goes through the retire queue, so a list that
    // is still executing keeps its descriptors alive.
    const bool usePlaceholder =
        renderCubemapTexture == nullptr || renderEnvCubemapTexture == nullptr || renderCubemapSampler == nullptr;
    nvrhi::ITexture *const texture =
        usePlaceholder ? dummyCubemapTexture.Get() : renderCubemapTexture.Get();
    nvrhi::ITexture *const envTexture =
        usePlaceholder ? dummyCubemapTexture.Get() : renderEnvCubemapTexture.Get();
    nvrhi::ISampler *const sampler =
        usePlaceholder ? dummyCubemapSampler.Get() : renderCubemapSampler.Get();

    if (renderCubemapSet != nullptr &&
        renderCubemapSetTexture == renderCubemapTexture.Get() &&
        renderEnvCubemapSetTexture == renderEnvCubemapTexture.Get() &&
        renderCubemapSetSampler == renderCubemapSampler.Get())
    {
        return true;
    }

    if (renderCubemapSet != nullptr)
    {
        frameContext->Retire(renderCubemapSet);
    }
    renderCubemapSet = nullptr;

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(BINDING_RENDER_CUBEMAP, texture));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(BINDING_RENDER_CUBEMAP_ENV, envTexture));
    setDesc.addItem(nvrhi::BindingSetItem::Sampler(BINDING_RENDER_CUBEMAP_SAMPLER, sampler));
    setDesc.addItem(nvrhi::BindingSetItem::Sampler(BINDING_RENDER_CUBEMAP_ENV_SAMPLER, sampler));

    renderCubemapSet = device->createBindingSet(setDesc, renderCubemapLayout);

    if (renderCubemapSet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the primary RT pass render-cubemap binding set");
        return false;
    }

    renderCubemapSetTexture = renderCubemapTexture.Get();
    renderEnvCubemapSetTexture = renderEnvCubemapTexture.Get();
    renderCubemapSetSampler = renderCubemapSampler.Get();
    return true;
}

nvrhi::BindingSetHandle RhiRtPrimaryPass::GetRayStatsSet(uint32_t frameIndex) const
{
    if (frameIndex < MAX_FRAMES_IN_FLIGHT && rayStatsSets[frameIndex] != nullptr)
    {
        return rayStatsSets[frameIndex];
    }

    // The fallback is the only set a caller can get when RayStats is unavailable, its buffer is
    // missing, or the frame index is out of range. It is created in Create, so this never returns
    // null while the pass is created.
    return rayStatsFallbackSet;
}

nvrhi::BindingSetHandle RhiRtPrimaryPass::GetAsyncRayStatsSet(uint32_t frameIndex) const
{
    if (frameIndex < MAX_FRAMES_IN_FLIGHT && asyncRayStatsSets[frameIndex] != nullptr)
    {
        return asyncRayStatsSets[frameIndex];
    }

    return asyncRayStatsFallbackSet;
}

nvrhi::BindingSetHandle RhiRtPrimaryPass::GetOccluderDepthSet(uint32_t frameIndex) const
{
    if (frameIndex < MAX_FRAMES_IN_FLIGHT && targets[frameIndex].occluderDepthSet != nullptr)
    {
        return targets[frameIndex].occluderDepthSet;
    }

    return occluderDepthFallbackSet;
}

nvrhi::ITexture *RhiRtPrimaryPass::GetOccluderDepthTexture(uint32_t frameIndex) const
{
    if (!created || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return nullptr;
    }

    return targets[frameIndex].occluderDepthTexture.Get();
}

nvrhi::IBuffer *RhiRtPrimaryPass::GetReflRefrActiveTilesBuffer(uint32_t frameIndex) const
{
    if (frameIndex < MAX_FRAMES_IN_FLIGHT && targets[frameIndex].reflRefrActiveTiles != nullptr)
    {
        return targets[frameIndex].reflRefrActiveTiles.Get();
    }

    return nullptr;
}

nvrhi::IBuffer *RhiRtPrimaryPass::GetReflRefrIndirectArgsBuffer(uint32_t frameIndex) const
{
    if (frameIndex < MAX_FRAMES_IN_FLIGHT && targets[frameIndex].reflRefrIndirectArgs != nullptr)
    {
        return targets[frameIndex].reflRefrIndirectArgs.Get();
    }

    return occluderDepthFallbackIndirectArgs.Get();
}

bool RhiRtPrimaryPass::InitRayStatsResources()
{
    auto createFallbackRayStats = [&](nvrhi::BufferHandle &outBuf, nvrhi::BindingSetHandle &outSet,
                                      const char *debugName)
    {
        nvrhi::BufferDesc desc;
        desc.byteSize = RAY_STATS_BUFFER_SIZE;
        desc.structStride = RAY_STATS_BUFFER_SIZE;
        desc.canHaveUAVs = true;
        desc.initialState = nvrhi::ResourceStates::UnorderedAccess;
        desc.keepInitialState = true;
        desc.debugName = debugName;

        outBuf = rhi::createBuffer(device, desc, desc.debugName);
        if (outBuf != nullptr)
        {
            nvrhi::BindingSetDesc setDesc;
            setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(0, outBuf));
            outSet = device->createBindingSet(setDesc, rayStatsLayout);
        }
        return outBuf != nullptr && outSet != nullptr;
    };

    if (!createFallbackRayStats(rayStatsFallbackBuffer, rayStatsFallbackSet, "RhiRtPrimaryPass ray stats (stand-in)") ||
        !createFallbackRayStats(asyncRayStatsFallbackBuffer, asyncRayStatsFallbackSet, "RhiRtPrimaryPass async ray stats (stand-in)"))
    {
        LogMessage(print, "Warning: RHI: failed to create the primary RT pass ray-stats fallback buffer");
        return false;
    }

    if (rayStats != nullptr)
    {
        for (uint32_t slot = 0; slot < MAX_FRAMES_IN_FLIGHT; slot++)
        {
            PrepareRayStatsSet(slot);
            PrepareAsyncRayStatsSet(slot);
        }
    }
    return true;
}

bool RhiRtPrimaryPass::PrepareRayStatsSlot(uint32_t frameIndex,
                                           VkBuffer rawBuffer,
                                           const char *debugPrefix,
                                           VkBuffer (&handles)[MAX_FRAMES_IN_FLIGHT],
                                           nvrhi::BufferHandle (&wraps)[MAX_FRAMES_IN_FLIGHT],
                                           nvrhi::BindingSetHandle (&sets)[MAX_FRAMES_IN_FLIGHT]) const
{
    if (rawBuffer == VK_NULL_HANDLE)
    {
        if (!warnedBadRayStats)
        {
            warnedBadRayStats = true;
            LogMessage(print, "Warning: RHI: the engine ray-stats buffer is missing, the stand-in keeps set 11 valid");
        }
        return false;
    }

    if (sets[frameIndex] != nullptr && handles[frameIndex] == rawBuffer)
    {
        return true;
    }

    if (frameContext != nullptr)
    {
        if (sets[frameIndex] != nullptr)
        {
            frameContext->Retire(sets[frameIndex]);
        }
        if (wraps[frameIndex] != nullptr)
        {
            frameContext->Retire(wraps[frameIndex]);
        }
    }

    sets[frameIndex] = nullptr;
    wraps[frameIndex] = nullptr;
    handles[frameIndex] = VK_NULL_HANDLE;

    nvrhi::BufferDesc desc;
    desc.byteSize = RAY_STATS_BUFFER_SIZE;
    desc.structStride = RAY_STATS_BUFFER_SIZE;
    desc.canHaveUAVs = true;
    desc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    desc.keepInitialState = true;
    desc.debugName = std::string(debugPrefix) + " " + std::to_string(frameIndex);

    wraps[frameIndex] = device->createHandleForNativeBuffer(
        nvrhi::ObjectTypes::VK_Buffer,
        nvrhi::Object(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(rawBuffer))),
        desc);

    if (wraps[frameIndex] == nullptr)
    {
        if (!warnedBadRayStats)
        {
            warnedBadRayStats = true;
            LogMessage(print, "Warning: RHI: failed to wrap the engine ray-stats buffer, the stand-in keeps set 11 valid");
        }
        return false;
    }

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(0, wraps[frameIndex]));

    sets[frameIndex] = device->createBindingSet(setDesc, rayStatsLayout);

    if (sets[frameIndex] == nullptr)
    {
        if (!warnedBadRayStats)
        {
            warnedBadRayStats = true;
            LogMessage(print, "Warning: RHI: failed to create the ray-stats binding set, the stand-in keeps set 11 valid");
        }

        if (frameContext != nullptr)
        {
            frameContext->Retire(wraps[frameIndex]);
        }
        wraps[frameIndex] = nullptr;
        return false;
    }

    handles[frameIndex] = rawBuffer;
    return true;
}

bool RhiRtPrimaryPass::PrepareRayStatsSet(uint32_t frameIndex)
{
    assert(frameIndex < MAX_FRAMES_IN_FLIGHT);

    if (rayStats == nullptr)
    {
        return false;
    }

    return PrepareRayStatsSlot(frameIndex, rayStats->GetBuffer(frameIndex),
                               "RhiRtPrimaryPass ray stats frame",
                               rayStatsHandles, rayStatsWraps, rayStatsSets);
}

bool RhiRtPrimaryPass::PrepareAsyncRayStatsSet(uint32_t frameIndex) const
{
    assert(frameIndex < MAX_FRAMES_IN_FLIGHT);

    if (rayStats == nullptr)
    {
        return false;
    }

    return PrepareRayStatsSlot(frameIndex, rayStats->GetAsyncBuffer(frameIndex),
                               "RhiRtPrimaryPass async ray stats frame",
                               asyncRayStatsHandles, asyncRayStatsWraps, asyncRayStatsSets);
}

void RhiRtPrimaryPass::DestroyComputeResources()
{
    shadeComplexPipeline = nullptr;
    shadeFastPipeline = nullptr;
    visTracePipeline = nullptr;
    primaryTilesLayout = nullptr;
    specializedShadeComplexShader = nullptr;
    shadeComplexShader = nullptr;
    shadeFastShader = nullptr;
    visTraceShader = nullptr;
    computePipelinesReady = false;
}

void RhiRtPrimaryPass::DestroyRtResources()
{
    pipeline = nullptr;
    specializedRaygenShader = nullptr;
    raygenShader = nullptr;
}

bool RhiRtPrimaryPass::CreateComputePipelines()
{
    if (!device->queryFeatureSupport(nvrhi::Feature::RayQuery))
    {
        return false;
    }

    if (!LoadShader(VIS_TRACE_SHADER_FILE_NAME, nvrhi::ShaderType::Compute, visTraceShader) ||
        !LoadShader(SHADE_FAST_SHADER_FILE_NAME, nvrhi::ShaderType::Compute, shadeFastShader) ||
        !LoadShader(SHADE_COMPLEX_SHADER_FILE_NAME, nvrhi::ShaderType::Compute, shadeComplexShader))
    {
        DestroyComputeResources();
        return false;
    }

    const nvrhi::ShaderSpecialization specialization =
        nvrhi::ShaderSpecialization::UInt32(MAX_ALBEDO_LAYERS_SPEC_ID, PRIMARY_RAYS_MAX_ALBEDO_LAYERS);
    specializedShadeComplexShader =
        device->createShaderSpecialization(shadeComplexShader.Get(), &specialization, 1);
    if (specializedShadeComplexShader == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to specialize CmPrimaryShadeComplex (maxAlbedoLayerCount)");
        DestroyComputeResources();
        return false;
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setUnorderedAccessViewOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(0u));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(1u));
        primaryTilesLayout = device->createBindingLayout(desc);
        if (primaryTilesLayout == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the primary tiles binding layout");
            DestroyComputeResources();
            return false;
        }
    }

    auto makePipeline = [&](const nvrhi::ShaderHandle &shader) -> nvrhi::ComputePipelineHandle
    {
        nvrhi::ComputePipelineDesc desc;
        desc.setComputeShader(shader);
        desc.addBindingLayout(tlasLayout);                      // 0
        desc.addBindingLayout(framebufferLayout);               // 1
        desc.addBindingLayout(uniformLayout);                   // 2
        desc.addBindingLayout(vertexDataLayout);                // 3
        desc.addBindingLayout(textureTable->GetLayout());       // 4
        desc.addBindingLayout(holeLayout);                      // 5
        desc.addBindingLayout(holeLayout);                      // 6
        desc.addBindingLayout(cubemapLayout);                   // 7
        desc.addBindingLayout(renderCubemapLayout);             // 8
        desc.addBindingLayout(primaryTilesLayout);              // 9
        desc.addBindingLayout(holeLayout);                      // 10
        desc.addBindingLayout(rayStatsLayout);                  // 11
        desc.addBindingLayout(surfaceStainBinding.GetLayout()); // 12
        desc.addBindingLayout(liquidWaveBinding.GetLayout());   // 13
        desc.addBindingLayout(occluderDepthLayout);             // 14
        return device->createComputePipeline(desc);
    };

    visTracePipeline = makePipeline(visTraceShader);
    shadeFastPipeline = makePipeline(shadeFastShader);
    shadeComplexPipeline = makePipeline(specializedShadeComplexShader);
    if (visTracePipeline == nullptr || shadeFastPipeline == nullptr || shadeComplexPipeline == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create primary visibility-buffer compute pipelines");
        DestroyComputeResources();
        return false;
    }

    return true;
}

bool RhiRtPrimaryPass::EnsureFallbackRtPipelineCreated()
{
    if (pipeline != nullptr)
    {
        return true;
    }

    if (warnedFallbackRtFailed)
    {
        return false;
    }

    if (!LoadShader(RAYGEN_SHADER_FILE_NAME, nvrhi::ShaderType::Compute, raygenShader))
    {
        DestroyRtResources();
        warnedFallbackRtFailed = true;
        return false;
    }

    const nvrhi::ShaderSpecialization specialization =
        nvrhi::ShaderSpecialization::UInt32(MAX_ALBEDO_LAYERS_SPEC_ID, PRIMARY_RAYS_MAX_ALBEDO_LAYERS);
    specializedRaygenShader = device->createShaderSpecialization(raygenShader.Get(), &specialization, 1);
    if (specializedRaygenShader == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to specialize CmPrimary (maxAlbedoLayerCount)");
        DestroyRtResources();
        warnedFallbackRtFailed = true;
        return false;
    }

    if (!CreateRtPipeline())
    {
        DestroyRtResources();
        warnedFallbackRtFailed = true;
        return false;
    }

    return true;
}

bool RhiRtPrimaryPass::CreateRtPipeline()
{
    nvrhi::ComputePipelineDesc desc;
    desc.CS = specializedRaygenShader;
    desc.bindingLayouts.push_back(tlasLayout);                      // 0
    desc.bindingLayouts.push_back(framebufferLayout);               // 1
    desc.bindingLayouts.push_back(uniformLayout);                   // 2
    desc.bindingLayouts.push_back(vertexDataLayout);                // 3
    desc.bindingLayouts.push_back(textureTable->GetLayout());       // 4
    desc.bindingLayouts.push_back(holeLayout);                      // 5
    desc.bindingLayouts.push_back(holeLayout);                      // 6
    desc.bindingLayouts.push_back(cubemapLayout);                   // 7
    desc.bindingLayouts.push_back(renderCubemapLayout);             // 8
    desc.bindingLayouts.push_back(holeLayout);                      // 9
    desc.bindingLayouts.push_back(holeLayout);                      // 10
    desc.bindingLayouts.push_back(rayStatsLayout);                  // 11
    desc.bindingLayouts.push_back(surfaceStainBinding.GetLayout()); // 12
    desc.bindingLayouts.push_back(liquidWaveBinding.GetLayout());   // 13
    desc.bindingLayouts.push_back(occluderDepthLayout);             // 14

    pipeline = rhi::createComputePipeline(device, desc, "RhiRtPrimaryPass primary visibility");
    if (pipeline == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the primary RT pass compute pipeline");
        return false;
    }
    return true;
}

bool RhiRtPrimaryPass::LoadShader(const char *pFileName, nvrhi::ShaderType type, nvrhi::ShaderHandle &result)
{
    const std::string path = shaderFolderPath + pFileName;

    // The helper stays silent about a missing or unreadable blob, so that this class keeps its own
    // warning and its 'created == false' path (RhiPipeline.h).
    result = rhi::loadShader(device, path, type, pFileName);
    if (result == nullptr)
    {
        LogMessage(print, "Warning: RHI: cannot load the primary RT pass shader \"" + path + "\"");
        return false;
    }

    return true;
}
