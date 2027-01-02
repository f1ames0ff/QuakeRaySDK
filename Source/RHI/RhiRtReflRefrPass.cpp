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

#include "RhiRtReflRefrPass.h"

#include "RhiDescriptors.h"
#include "RhiFrameContext.h"
#include "RhiGpuParticlePass.h"
#include "RhiPipeline.h"
#include "RhiResources.h"
#include "RhiRtDirectPass.h"
#include "RhiTextureSource.h"
#include "RhiTextureTable.h"

#include "../Framebuffers.h"
#include "../Generated/ShaderCommonC.h"
#include "../ParticleProxies.h"

#include <cstring>
#include <string>
#include <tuple>

using namespace qray;

namespace
{

// The reflect/refract compute shader (Compute + inline RayQuery).
const char *const RAYGEN_SHADER_FILE_NAME = "CmReflRefr.comp.spv";
const char *const WATER_FAST_SHADER_FILE_NAME = "CmReflRefrWaterFast.comp.spv";

// Shared descriptor-set order transcribed as DESC_SET_* by the compute RT shaders.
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

// The framebuffer images `CmReflRefr.comp` reads and writes (UAVs first, including image 25
// `framebufPrimaryToReflRefr` read/written to propagate bounce emission blend codes, plus the two
// 1/3-res LF ping SRVs marked false).
//
// The engine binding numbers are the identity for the UAVs (`ShFramebuffers_Bindings[index]`) and
// `124 + index` for the sampled views (`ShFramebuffers_Sampled_Bindings[index]`), so the table
// carries the image index and the kind and the module derives both the layout item and the set item
// from the generated arrays; a hand-written binding number could drift from the shader build, the
// generated ones cannot.
struct FramebufferBinding
{
    FramebufferImageIndex image;
    bool isUAV;

    // The engine's own framebuffer flag table marks the smaller images (the gradient sample
    // positions, the LF ping pair), and the pass's size guard refuses those - except for the
    // entries a shader reads at explicit texels, which the wrap's own view sizes correctly: the
    // particle proxie shading reads the LF pings that way, so those entries set this.
    bool allowNotRenderSized = false;
};

constexpr uint32_t FRAMEBUFFER_BINDING_COUNT = 28;
constexpr FramebufferBinding FRAMEBUFFER_BINDINGS[FRAMEBUFFER_BINDING_COUNT] =
{
    { FB_IMAGE_INDEX_ALBEDO,                      true  }, //   0  framebufAlbedo
    { FB_IMAGE_INDEX_IS_SKY,                      true  }, //   2  framebufIsSky
    { FB_IMAGE_INDEX_NORMAL,                      true  }, //   3  framebufNormal
    { FB_IMAGE_INDEX_NORMAL_GEOMETRY,             true  }, //   5  framebufNormalGeometry
    { FB_IMAGE_INDEX_METALLIC_ROUGHNESS,          true  }, //   7  framebufMetallicRoughness
    { FB_IMAGE_INDEX_DEPTH_NDC,                   true  }, //  12  framebufDepthNdc
    { FB_IMAGE_INDEX_MOTION,                      true  }, //  13  framebufMotion
    { FB_IMAGE_INDEX_MOTION_DLSS,                 true  }, //  31  framebufMotionDlss
    { FB_IMAGE_INDEX_SURFACE_POSITION,            true  }, //  19  framebufSurfacePosition
    { FB_IMAGE_INDEX_VISIBILITY_BUFFER,           true  }, //  21  framebufVisibilityBuffer
    { FB_IMAGE_INDEX_VIEW_DIRECTION,              true  }, //  23  framebufViewDirection
    { FB_IMAGE_INDEX_THROUGHPUT,                  true  }, //  26  framebufThroughput
    { FB_IMAGE_INDEX_ACID_FOG_R_T,                true  }, //  59  framebufAcidFogRT
    { FB_IMAGE_INDEX_SCREEN_EMIS_R_T,             true  }, //  61  framebufScreenEmisRT
    { FB_IMAGE_INDEX_Q2_VIEW_DEPTH,               true  }, //  81  framebufQ2ViewDepth
    { FB_IMAGE_INDEX_Q2_BASE_COLOR,               true  }, //  83  framebufQ2BaseColor
    { FB_IMAGE_INDEX_Q2_METALLIC,                 true  }, //  85  framebufQ2Metallic
    { FB_IMAGE_INDEX_Q2_BOUNCE_THROUGHPUT,        true  }, //  87  framebufQ2BounceThroughput
    { FB_IMAGE_INDEX_Q2_TRANSPARENT,              true  }, //  88  framebufQ2Transparent
    { FB_IMAGE_INDEX_Q2_GOD_RAYS_THROUGHPUT_DIST, true  }, //  89  framebufQ2GodRaysThroughputDist
    { FB_IMAGE_INDEX_Q2_FOG_ACCUM,                true  }, //  90  framebufQ2FogAccum
    { FB_IMAGE_INDEX_Q2_RNG_SEED,                 true  }, // 121  framebufQ2RngSeed
    { FB_IMAGE_INDEX_Q2_CLUSTER,                  true  }, // 123  framebufQ2Cluster
    { FB_IMAGE_INDEX_PRIMARY_TO_REFL_REFR,        true  }, //  25  framebufPrimaryToReflRefr
    { FB_IMAGE_INDEX_Q2_PARTICLE_LAYER,            true }, // 130  framebufQ2ParticleLayer
    // The two LF pings are the one third-sized pair the raygen reads by explicit texel (the traced
    // particles' ambient term), so the render-sized guard has to let them through.
    { FB_IMAGE_INDEX_Q2_ATROUS_PING_L_F_S_H,      false, true }, // 231  framebufQ2AtrousPingLF_SH_Sampled
    { FB_IMAGE_INDEX_Q2_ATROUS_PING_L_F_C_O_C_G,  false, true }, // 233  framebufQ2AtrousPingLF_COCG_Sampled
    { FB_IMAGE_INDEX_Q2_SUBSURFACE,               true },        // 132  framebufQ2Subsurface
};

// The engine raw binding of one entry: the UAV array for the storage images, the sampled array for
// the SRVs. Both are the numbers the blob's OpDecorate bindings carry.
uint32_t GetFramebufferRawBinding(const FramebufferBinding &binding)
{
    return binding.isUAV ? ShFramebuffers_Bindings[binding.image]
                         : ShFramebuffers_Sampled_Bindings[binding.image];
}

// Set 3's bindings: vertex data, indices and the geometry-instance buffer `AlphaTestInline.hlsli`
// fetches triangles through during inline reflection/refraction queries. Matches primary pass's
// 7-item set-3 layout.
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

// Specialization constant of `CmReflRefr.comp`: [[vk::constant_id(0)]] const uint
// maxAlbedoLayerCount = 0. Set to `primaryRaysMaxAlbedoLayers` (2) via createShaderSpecialization.
constexpr uint32_t MAX_ALBEDO_LAYERS_SPEC_ID = 0;
constexpr uint32_t ENABLE_PARTICLES_SMOKE_SPEC_ID = 1;
constexpr uint32_t ENABLE_WATER_SPEC_ID = 2;
constexpr uint32_t ENABLE_GLASS_SPEC_ID = 3;
constexpr uint32_t ENABLE_PORTALS_SPEC_ID = 4;
constexpr uint32_t PRIMARY_RAYS_MAX_ALBEDO_LAYERS = 2;

// The engine's cubemap capacity: CubemapManager.cpp:30 MAX_CUBEMAP_COUNT. The placeholder table of
// set 7 is filled up to this capacity, so any `skyCubemapIndex` the uniform can carry stays inside
// the descriptor array.
constexpr uint32_t CUBEMAP_TABLE_CAPACITY = 32;

// The engine render cubemap's level count and the shader's SKY_MIP_COUNT (RenderCubemap.cpp:34-37
// creates both cubes with cubemapMipLevels = 11; RaygenCommon.hlsli:390 defines SKY_MIP_COUNT
// 11.0): `getSkyFiltered` scales its lod by the mip count, so a shorter chain would clamp the
// ambient/roughness lookups to its last mip. Set 8's real cubes have to carry the full chain.
constexpr uint32_t RENDER_CUBEMAP_MIP_COUNT = 11;

// The shape the shader's `renderCubemap`/`renderCubemapEnv` `SampleLevel(..., lod)` reads and the
// engine render cubemap has (RenderCubemap.cpp:34-37, :489-503): a six-layer R16G16B16A16_SFLOAT
// cube of square faces with the eleven-mip chain above. A desc outside it is a host-side mistake,
// not a per-frame condition: SetRenderCubemaps refuses it with a one-shot warning and the
// placeholder pair stays.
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
// changes the sky look silently, so SetRenderCubemaps reports a deviation once and still uses what
// it got.
bool IsRenderCubemapSampler(const nvrhi::SamplerDesc &desc)
{
    return desc.minFilter && desc.magFilter &&
           desc.addressU == nvrhi::SamplerAddressMode::Repeat &&
           desc.addressV == nvrhi::SamplerAddressMode::Repeat &&
           desc.addressW == nvrhi::SamplerAddressMode::Repeat;
}

// The engine's portal array (set 9): `PortalList` owns one device-local buffer of
// PORTAL_MAX_COUNT x sizeof(ShPortalInstance) bytes (PortalList.cpp:40) and the shader declares
// `ConstantBuffer<PortalInstances_BT> portalInstances` with the same 63 records
// (RaygenCommon.hlsli:149-160). The record is pinned to its four float4 fields
// (ShaderCommonC.h:435-441, 64 B), so the setter can refuse a wrap that is too small and the
// static_assert below catches a generated-struct drift.
constexpr uint32_t PORTAL_BUFFER_SIZE = PORTAL_MAX_COUNT * sizeof(ShPortalInstance);
static_assert(sizeof(ShPortalInstance) == 64, "the portal record has to stay four float4 fields");

// The flags that make a framebuffer image a size other than the render size. None of the 24 images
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

void LogMessage(const RhiRtReflRefrPass::PrintFunction &print, const std::string &message)
{
    if (print != nullptr)
    {
        print(message.c_str());
    }
}

uint32_t ComputeReflRefrVariantMask(
    bool particlesAndSmokeActive,
    uint32_t puffCount,
    bool waterActive,
    bool glassActive,
    bool portalsActive)
{
    const bool useParticles = particlesAndSmokeActive || (puffCount > 0u);
    return (useParticles ? 1u : 0u) |
           (waterActive ? 2u : 0u) |
           (glassActive ? 4u : 0u) |
           (portalsActive ? 8u : 0u);
}

void RestoreSrvFramebufferStates(nvrhi::ICommandList *pCommandList,
                                 const nvrhi::TextureHandle *framebufferTextures)
{
    for (uint32_t i = 0; i < FRAMEBUFFER_BINDING_COUNT; i++)
    {
        if (!FRAMEBUFFER_BINDINGS[i].isUAV)
        {
            pCommandList->setTextureState(
                framebufferTextures[i], nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
        }
    }
}

}

RhiRtReflRefrPass::RhiRtReflRefrPass() = default;

RhiRtReflRefrPass::~RhiRtReflRefrPass()
{
    if (device != nullptr)
    {
        // The wraps reference engine images and the shader table references the pipeline; the host
        // destroys the pass while it can still idle the device (VulkanDevice does that before the
        // skeleton as well), so nothing has to go through a retire queue here.
        device->waitForIdle();
    }

    // The compute pipelines are released directly; the host waits for idle before destroying.
    for (nvrhi::ComputePipelineHandle &p : pipelines)
    {
        p = nullptr;
    }
    particlesAndSmokeActive = true;
    waterActive = true;
    glassActive = true;
    portalsActive = true;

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
        target.portalSet = nullptr;
        target.portalBuffer = nullptr;
        target.particleSet = nullptr;
        target.particleProxyBuffer = nullptr;
        target.boundSmokeParamsBuffer = nullptr;
        target.boundSmokePuffBuffer = nullptr;
        target.boundSmokeLitBuffer = nullptr;
        target.boundSmokeNoise3D = nullptr;
        target.boundSmokeSampler = nullptr;
        target.boundGpuParticlePoolBuffer = nullptr;
        std::memset(target.imageHandles, 0, sizeof(target.imageHandles));
        target.width = 0;
        target.height = 0;
    }

    gpuParticlePoolBuffer = nullptr;
    gpuParticleDummyBuffer = nullptr;
    portalBuffer = nullptr;
    renderCubemapSet = nullptr;
    renderCubemapSetSampler = nullptr;
    renderCubemapSampler = nullptr;
    renderCubemapEnvSetTexture = nullptr;
    renderCubemapEnvTexture = nullptr;
    renderCubemapSetTexture = nullptr;
    renderCubemapTexture = nullptr;
    cubemapTable = nullptr;
    dummyCubemapSampler = nullptr;
    dummyCubemapTexture = nullptr;
    renderCubemapLayout = nullptr;
    cubemapLayout = nullptr;
    portalLayout = nullptr;
    framebufferLayout = nullptr;
    for (nvrhi::ShaderHandle &s : specializedShaders)
    {
        s = nullptr;
    }
    waterFastPipeline = nullptr;
    waterFastSpecializedShader = nullptr;
    waterFastShader = nullptr;
    raygenShader = nullptr;
}

static bool HasRequiredPrimaryPassResources(const RhiRtPrimaryPass *pPrimaryPass)
{
    return pPrimaryPass != nullptr && pPrimaryPass->IsCreated() &&
           pPrimaryPass->GetTlasLayout() != nullptr && pPrimaryPass->GetUniformLayout() != nullptr &&
           pPrimaryPass->GetVertexDataLayout() != nullptr && pPrimaryPass->GetHoleLayout() != nullptr &&
           pPrimaryPass->GetHoleSet() != nullptr && pPrimaryPass->GetRayStatsLayout() != nullptr &&
           pPrimaryPass->GetRayStatsSet(0) != nullptr &&
           pPrimaryPass->GetOccluderDepthLayout() != nullptr &&
           pPrimaryPass->GetOccluderDepthSet(0) != nullptr &&
           pPrimaryPass->GetReflRefrIndirectArgsBuffer(0) != nullptr;
}

bool RhiRtReflRefrPass::Create(nvrhi::IDevice *pDevice,
                               rhi::RhiFrameContext *pFrameContext,
                               rhi::RhiTextureTable *pTextureTable,
                               const RhiRtPrimaryPass *pPrimaryPass,
                               const RhiRtDirectPass *pDirectPass,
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
    primaryPass = pPrimaryPass;

    if (device == nullptr)
    {
        LogMessage(print, "Warning: RHI: the reflect/refract RT pass needs an RHI device");
        return false;
    }

    if (frameContext == nullptr || !frameContext->IsCreated())
    {
        LogMessage(print, "Warning: RHI: the reflect/refract RT pass needs the frame context of the RHI layer");
        return false;
    }

    if (textureTable == nullptr || !textureTable->IsCreated() ||
        textureTable->GetLayout() == nullptr || textureTable->GetTable() == nullptr)
    {
        LogMessage(print, "Warning: RHI: the reflect/refract RT pass needs the shared RHI texture table (set 4)");
        return false;
    }

    // The shared layouts, the empty set of the 5/6/10 holes and the ray-stats set of 11 come from
    // the primary pass: NVRHI accepts a state's set only when it was created over the very layout
    // handle the pipeline declared (validation-commandlist.cpp:509-520), so this module can share
    // those positions but not re-create them. The primary pass therefore has to be created first
    // and has to outlive this object.
    if (!HasRequiredPrimaryPassResources(primaryPass))
    {
        LogMessage(print, "Warning: RHI: the reflect/refract RT pass needs the created primary RT pass for its shared set layouts");
        return false;
    }

    // Set 6 is the direct pass's light layout: the traced particle stand-ins are lit with the same
    // sun and cluster data the raster particle path reads, so this pass borrows the layout handle
    // and the per-frame set (EnsureLightSet / GetLightSet) instead of wrapping the light buffers a
    // second time - the same shared-layout contract the indirect pass uses. The direct pass
    // therefore has to be created first and has to outlive this object.
    if (pDirectPass == nullptr || !pDirectPass->IsCreated() ||
        pDirectPass->GetLightLayout(rhi::LightSetConsumer::ReflRefr) == nullptr)
    {
        LogMessage(print, "Warning: RHI: the reflect/refract RT pass needs the created direct RT pass for its set-6 light layout");
        return false;
    }

    lightLayout = pDirectPass->GetLightLayout(rhi::LightSetConsumer::ReflRefr);

    // The pipeline declares twelve binding layouts, so the pinned NVRHI's cap has to be the raised
    // one: the module is written against `c_MaxBindingLayouts == 16` (the patch build_win.ps1
    // applies for the duration of a build, third_party/nvrhi-max-binding-layouts.patch), exactly as
    // the other three RT passes are. 'if constexpr' keeps the check out of the compiled path of a
    // patched build.
    if constexpr (nvrhi::c_MaxBindingLayouts < PIPELINE_SET_COUNT)
    {
        LogMessage(print, "Warning: RHI: the reflect/refract RT pass needs c_MaxBindingLayouts >= " +
                          std::to_string(PIPELINE_SET_COUNT) +
                          " (apply third_party/nvrhi-max-binding-layouts.patch)");
        return false;
    }

    if (!LoadShader(RAYGEN_SHADER_FILE_NAME, nvrhi::ShaderType::Compute, raygenShader))
    {
        return false;
    }
    if (!LoadShader(WATER_FAST_SHADER_FILE_NAME, nvrhi::ShaderType::Compute, waterFastShader))
    {
        return false;
    }

    // Pipelines are specialized lazily per (particles, water, glass, portals) bitmask; mask 0xFu
    // (all enabled) is pre-created inside CreateRtPipeline() to validate startup immediately.
    if (raygenShader == nullptr)
    {
        LogMessage(print, "Warning: RHI: missing reflect/refract base raygen shader");
        return false;
    }

    // Module-owned binding layouts use `ShaderType::Compute` visibility (inline RayQuery).
    {
        // Set 1: one item per image of the post-S1 raygen, at the engine's raw binding of that
        // image. A partial layout in the same sense the primary's and the indirect's set 1 are -
        // only the 24 bindings the blob declares have an item. Both kinds keep an offset of 0, so
        // an item's slot is exactly the raw binding the generated arrays carry (the UAV offset's
        // default is 384, nvrhi.h:2063-2066).
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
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
    {
        // Set 9: the engine's portal array as one constant buffer at raw binding 0
        // (`BINDING_PORTAL_INSTANCES`). A regular one-item layout is enough - the shader indexes
        // the 63 records inside the block, the descriptor is a single UNIFORM_BUFFER in the engine
        // too (PortalList.cpp:98-104). A constant-buffer offset of 0 keeps the slot as the raw
        // binding.
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setConstantBufferOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(BINDING_PORTAL_INSTANCES));

        portalLayout = device->createBindingLayout(desc);
    }
    {
        // Set 7: `globalCubemaps[]` is a runtime descriptor array of cubes (measured in the blob),
        // so the set has to be a bindless table - a regular single-item layout cannot express the
        // engine's array. The primary's and the indirect's cubemap layouts and tables are private
        // and have no accessors, so this module owns a third bindless layout, filled with the same
        // 1x1 placeholder cube (a5b §3.4). The register-space order makes the textures binding 0
        // and the samplers binding 1, the numbers the shader declares.
        nvrhi::BindlessLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.maxCapacity = CUBEMAP_TABLE_CAPACITY;
        desc.layoutType = nvrhi::BindlessLayoutDesc::LayoutType::Immutable;
        desc.addRegisterSpace(nvrhi::BindingLayoutItem::Texture_SRV(BINDING_CUBEMAPS));
        desc.addRegisterSpace(nvrhi::BindingLayoutItem::Sampler(BINDING_CUBEMAPS_SAMPLER));

        cubemapLayout = device->createBindlessLayout(desc);
    }
    {
        // Set 8: the four items the blob declares - `renderCubemap` at raw 0, `renderCubemapEnv` at
        // raw 1 and their samplers at raw 2/3. The primary's raygen declares only 0/2, which is why
        // this module owns its own layout instead of reusing the primary's; the shape is the
        // indirect pass's. A sampler offset of 0 keeps the slot as the raw binding.
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setSamplerOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(BINDING_RENDER_CUBEMAP));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(BINDING_RENDER_CUBEMAP_ENV));
        desc.addItem(nvrhi::BindingLayoutItem::Sampler(BINDING_RENDER_CUBEMAP_SAMPLER));
        desc.addItem(nvrhi::BindingLayoutItem::Sampler(BINDING_RENDER_CUBEMAP_ENV_SAMPLER));

        renderCubemapLayout = device->createBindingLayout(desc);
    }
    particleLayout = CreateParticleAndSmokeLayout();
    {
        // Set 10: the engine's `ShTonemapping` array (one element per slot) the unlit traced
        // particle stand-ins read for the world fragment's exposure factor. The engine keeps the
        // array in its own buffer (Tonemapping::GetBuffer), so the skeleton wraps it per slot and
        // the set follows the pointer exactly as set 5 does.
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0));

        tonemappingLayout = device->createBindingLayout(desc);
    }

    if (framebufferLayout == nullptr || portalLayout == nullptr || cubemapLayout == nullptr ||
        renderCubemapLayout == nullptr || particleLayout == nullptr || tonemappingLayout == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create a reflect/refract RT pass binding layout");
        return false;
    }

    // The 1x1 placeholder cube of sets 7 and 8. The engine's cubemaps have no RHI accessor yet
    // (CubemapManager.h, RenderCubemap.h) and their content is produced by the legacy sky path, so
    // this pass binds a dummy like the primary's and the indirect's: the sky mode the A5b gate
    // forces (`r_fastsky 1`, SKY_TYPE_COLOR) never samples it. Unlike the primary's placeholder
    // this one is cleared to black once, on the first list that binds it, so the default
    // `rt_physical_sky 1` path - whose missed reflection rays sample `renderCubemapEnv` - reads
    // defined black radiance instead of undefined contents (the indirect pass's reasoning,
    // a43_recon.md §8.3). Set 8 gets the procedural-sky module's real cubes through
    // SetRenderCubemaps, and the dummy stays the fallback and the set-7 slot (A5.4).
    {
        nvrhi::TextureDesc desc;
        desc.dimension = nvrhi::TextureDimension::TextureCube;
        desc.width = 1;
        desc.height = 1;
        desc.arraySize = 6;
        desc.format = nvrhi::Format::RGBA8_UNORM;
        desc.isShaderResource = true;
        // The state a Texture_SRV binding requires is derived from the *layout's* visibility:
        // without the pixel stage NVRHI demands NonPixelShaderResource (which maps to the same
        // eShaderReadOnlyOptimal layout as ShaderResource, vulkan-constants.cpp:234-241), so the
        // dummy declares that as its initial state - no transition is needed after the first list.
        desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
        desc.keepInitialState = true;
        desc.debugName = "RhiRtReflRefrPass dummy cubemap";

        dummyCubemapTexture = rhi::createTexture(device, desc, desc.debugName);
        dummyCubemapSampler = rhi::createEngineTextureSampler(device, "RhiRtReflRefrPass dummy cubemap sampler");

        if (dummyCubemapTexture == nullptr || dummyCubemapSampler == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the reflect/refract RT pass placeholder cubemap");
            return false;
        }

        cubemapTable = rhi::createTextureTable(device, cubemapLayout, "RhiRtReflRefrPass cubemaps (placeholder)");
        if (cubemapTable == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the reflect/refract RT pass cubemap table");
            return false;
        }

        for (uint32_t slot = 0; slot < CUBEMAP_TABLE_CAPACITY; slot++)
        {
            if (!rhi::setTexture(device, cubemapTable, slot, dummyCubemapTexture) ||
                !rhi::setSampler(device, cubemapTable, slot, dummyCubemapSampler))
            {
                LogMessage(print, "Warning: RHI: failed to fill the reflect/refract RT pass cubemap table");
                return false;
            }
        }

        // One texture backs both cube bindings and one sampler both sampler bindings: the blob
        // samples `renderCubemap` on the RASTERIZED sky path and `renderCubemapEnv` on the
        // PROCEDURAL one (RaygenCommon.hlsli:360-427) and never both in one dispatch.
        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(BINDING_RENDER_CUBEMAP, dummyCubemapTexture));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(BINDING_RENDER_CUBEMAP_ENV, dummyCubemapTexture));
        setDesc.addItem(nvrhi::BindingSetItem::Sampler(BINDING_RENDER_CUBEMAP_SAMPLER, dummyCubemapSampler));
        setDesc.addItem(nvrhi::BindingSetItem::Sampler(BINDING_RENDER_CUBEMAP_ENV_SAMPLER, dummyCubemapSampler));

        renderCubemapSet = device->createBindingSet(setDesc, renderCubemapLayout);
        if (renderCubemapSet == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the reflect/refract RT pass render-cubemap set");
            return false;
        }
    }

    // Set 5's placeholder: one proxy record that no ray can ever reach (the traced half is only
    // active while the TLAS carries the particle instance), so the slot's set has a real buffer to
    // bind on the frames before the first one with proxies.
    {
        nvrhi::BufferDesc desc;
        desc.byteSize = sizeof(ParticleProxy);
        desc.structStride = sizeof(ParticleProxy);
        desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
        desc.keepInitialState = true;
        desc.debugName = "RhiRtReflRefrPass particle proxy placeholder";

        particleDummyBuffer = device->createBuffer(desc);
        if (particleDummyBuffer == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the reflect/refract RT pass particle proxy placeholder");
            return false;
        }
    }

    // Set 10's placeholder: one zeroed ShTonemapping record (its avgLuminance zero makes the
    // exposure factor 1) for the frames the host brings no buffer for.
    {
        nvrhi::BufferDesc desc;
        desc.byteSize = sizeof(ShTonemapping);
        desc.structStride = sizeof(ShTonemapping);
        desc.initialState = nvrhi::ResourceStates::CopyDest;
        desc.keepInitialState = true;
        desc.debugName = "RhiRtReflRefrPass tonemapping placeholder";

        tonemappingDummyBuffer = device->createBuffer(desc);
        if (tonemappingDummyBuffer == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the reflect/refract RT pass tonemapping placeholder");
            return false;
        }
    }

    if (!CreateRtPipeline())
    {
        return false;
    }

    created = true;
    return true;
}

void RhiRtReflRefrPass::SetPortalBuffer(nvrhi::IBuffer *pPortalBuffer)
{
    if (pPortalBuffer == nullptr)
    {
        portalBuffer = nullptr;
        return;
    }

    const nvrhi::BufferDesc &desc = pPortalBuffer->getDesc();

    // The shape the shader's `ConstantBuffer<PortalInstances_BT>` needs: a static constant-buffer
    // wrap that covers the 63 records. The validation device refuses a ConstantBuffer binding on a
    // desc without isConstantBuffer (validation-device.cpp:1717-1723) and on a volatile one
    // (:1725-1730, which would also become a dynamic-offset binding the static layout item cannot
    // take); a smaller buffer would leave the shader's array out of range. A desc outside the shape
    // is a host-side mistake: it is refused with a one-shot warning and the pass keeps skipping
    // until a valid wrap arrives.
    if (!desc.isConstantBuffer || desc.isVolatile || desc.byteSize < PORTAL_BUFFER_SIZE)
    {
        if (!warnedBadPortalBuffer)
        {
            warnedBadPortalBuffer = true;
            LogMessage(print, "Warning: RHI: the reflect/refract RT pass portal buffer (set 9) has to be a "
                              "static constant-buffer wrap of at least 4032 bytes");
        }
        portalBuffer = nullptr;
        return;
    }

    portalBuffer = pPortalBuffer;
}

void RhiRtReflRefrPass::SetRenderCubemaps(nvrhi::ITexture *pCubemap, nvrhi::ITexture *pEnvCubemap,
                                          nvrhi::ISampler *pSampler)
{
    if (pCubemap == nullptr || pEnvCubemap == nullptr || pSampler == nullptr)
    {
        // The placeholder fallback: the module keeps its black-cleared 1x1 dummy pair in set 8
        // until a valid trio arrives (or again after a null call).
        renderCubemapTexture = nullptr;
        renderCubemapEnvTexture = nullptr;
        renderCubemapSampler = nullptr;
        return;
    }

    // The shape of the procedural-sky module's cubes, which is the engine render cubemap's: see
    // IsRenderCubemapDesc. A desc outside it - or a partial pair, which the four-item set cannot
    // express - is a host-side mistake, not a per-frame condition: it is refused with a one-shot
    // warning and the placeholder pair stays in place.
    if (!IsRenderCubemapDesc(pCubemap->getDesc()) || !IsRenderCubemapDesc(pEnvCubemap->getDesc()))
    {
        if (!warnedBadRenderCubemap)
        {
            warnedBadRenderCubemap = true;
            LogMessage(print, "Warning: RHI: the reflect/refract RT pass render cubemaps (set 8) have "
                              "to be six-layer RGBA16F TextureCubes with square faces and at least "
                              "eleven mips");
        }
        renderCubemapTexture = nullptr;
        renderCubemapEnvTexture = nullptr;
        renderCubemapSampler = nullptr;
        return;
    }

    if (!IsRenderCubemapSampler(pSampler->getDesc()) && !warnedRenderCubemapSampler)
    {
        warnedRenderCubemapSampler = true;
        LogMessage(print, "Warning: RHI: the reflect/refract RT pass render-cubemap sampler is not the "
                          "engine's linear/repeat one; the sky lookups may shift");
    }

    renderCubemapTexture = pCubemap;
    renderCubemapEnvTexture = pEnvCubemap;
    renderCubemapSampler = pSampler;
}

bool RhiRtReflRefrPass::ValidateRenderInputs(nvrhi::IBindingSet *pLightSet,
                                              nvrhi::rt::IAccelStruct *pTopLevel,
                                              const Framebuffers *pFramebuffers,
                                              nvrhi::IBuffer *pUniformBuffer,
                                              const RhiRtPrimaryPass::VertexData &vertexData)
{
    // Set 6 is the frame's light set the host prepared before this pass (EnsureLightSet): the
    // traced particle stand-ins need the sun and cluster data, and a frame without it has no
    // defined lighting for them.
    if (pLightSet == nullptr)
    {
        if (!warnedMissingLightSet)
        {
            warnedMissingLightSet = true;
            LogMessage(print, "Warning: RHI: the reflect/refract RT pass got no light set, the trace is skipped");
        }
        return false;
    }

    if (pTopLevel == nullptr)
    {
        if (!warnedMissingTopLevel)
        {
            warnedMissingTopLevel = true;
            LogMessage(print, "Warning: RHI: the reflect/refract RT pass got no top-level acceleration structure, the trace is skipped");
        }
        return false;
    }

    if (pFramebuffers == nullptr)
    {
        if (!warnedMissingFramebuffers)
        {
            warnedMissingFramebuffers = true;
            LogMessage(print, "Warning: RHI: the reflect/refract RT pass got no engine framebuffers, the trace is skipped");
        }
        return false;
    }

    if (pUniformBuffer == nullptr)
    {
        if (!warnedMissingUniform)
        {
            warnedMissingUniform = true;
            LogMessage(print, "Warning: RHI: the reflect/refract RT pass got no global uniform, the trace is skipped");
        }
        return false;
    }

    if (!vertexData.IsComplete())
    {
        if (!warnedMissingVertexData)
        {
            warnedMissingVertexData = true;
            LogMessage(print, "Warning: RHI: the reflect/refract RT pass got no vertex-data buffers, the trace is skipped");
        }
        return false;
    }

    return true;
}

namespace
{
struct ReflRefrFramebufferHandles
{
    uint64_t imageHandles[FRAMEBUFFER_BINDING_COUNT] = {};
    uint64_t imageViews[FRAMEBUFFER_BINDING_COUNT] = {};
    VkFormat imageFormats[FRAMEBUFFER_BINDING_COUNT] = {};
    VkExtent2D imageExtents[FRAMEBUFFER_BINDING_COUNT] = {};
};

struct ReflRefrCollectState
{
    ReflRefrFramebufferHandles handles;
    bool &warnedUnexpectedSize;
    bool &warnedMissingFramebuffers;
    const RhiRtReflRefrPass::PrintFunction &print;
};

bool CollectReflRefrFramebufferHandles(const Framebuffers *pFramebuffers,
                                       uint32_t frameIndex,
                                       const ResolutionState &resolutionState,
                                       ReflRefrCollectState &state)
{
    for (uint32_t i = 0; i < FRAMEBUFFER_BINDING_COUNT; i++)
    {
        const FramebufferImageIndex index = FRAMEBUFFER_BINDINGS[i].image;
        const bool isLazyStub = pFramebuffers->IsLazyStubImage(index);

        if (!isLazyStub &&
            (ShFramebuffers_Flags[index] & NOT_RENDER_SIZED_FLAGS) != 0 &&
            !FRAMEBUFFER_BINDINGS[i].allowNotRenderSized)
        {
            if (!state.warnedUnexpectedSize)
            {
                state.warnedUnexpectedSize = true;
                LogMessage(state.print, std::string("Warning: RHI: the reflect/refract RT pass touches \"") +
                                            ShFramebuffers_DebugNames[index] +
                                            "\", which is not render-sized; the trace is skipped");
            }
            return false;
        }

        const auto [image, view, format, extent] = pFramebuffers->GetImageHandles(index, frameIndex, resolutionState);

        state.handles.imageHandles[i] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(image));
        state.handles.imageViews[i] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(view));
        state.handles.imageFormats[i] = format;
        state.handles.imageExtents[i] = isLazyStub ? VkExtent2D{ 1u, 1u } : extent;

        if (state.handles.imageHandles[i] == 0)
        {
            if (!state.warnedMissingFramebuffers)
            {
                state.warnedMissingFramebuffers = true;
                LogMessage(state.print, "Warning: RHI: the reflect/refract RT pass got no framebuffer image, the trace is skipped");
            }
            return false;
        }
    }
    return true;
}

bool EnsureReflRefrFramebufferSet(nvrhi::IDevice *device,
                                  nvrhi::IBindingLayout *framebufferLayout,
                                  const nvrhi::TextureHandle textures[],
                                  nvrhi::BindingSetHandle &outSet,
                                  const RhiRtReflRefrPass::PrintFunction &print)
{
    if (outSet != nullptr)
    {
        return true;
    }

    nvrhi::BindingSetDesc setDesc;
    for (uint32_t i = 0; i < FRAMEBUFFER_BINDING_COUNT; i++)
    {
        const uint32_t rawBinding = GetFramebufferRawBinding(FRAMEBUFFER_BINDINGS[i]);
        setDesc.addItem(FRAMEBUFFER_BINDINGS[i].isUAV
                            ? nvrhi::BindingSetItem::Texture_UAV(rawBinding, textures[i])
                            : nvrhi::BindingSetItem::Texture_SRV(rawBinding, textures[i]));
    }

    outSet = device->createBindingSet(setDesc, framebufferLayout);
    if (outSet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the reflect/refract RT pass framebuffer binding set");
        return false;
    }
    return true;
}
bool WrapReflRefrFramebuffers(nvrhi::IDevice *device,
                               uint32_t frameIndex,
                               const ReflRefrFramebufferHandles &fbHandles,
                               nvrhi::TextureHandle outTextures[],
                               const RhiRtReflRefrPass::PrintFunction &print)
{
    for (uint32_t i = 0; i < FRAMEBUFFER_BINDING_COUNT; i++)
    {
        const std::string debugName = std::string("RhiRtReflRefrPass ") +
                                      ShFramebuffers_DebugNames[FRAMEBUFFER_BINDINGS[i].image] +
                                      " frame " + std::to_string(frameIndex);

        outTextures[i] = rhi::wrapEngineStorageImage(
            device, fbHandles.imageHandles[i], fbHandles.imageViews[i], fbHandles.imageFormats[i],
            fbHandles.imageExtents[i].width, fbHandles.imageExtents[i].height, debugName);

        if (outTextures[i] == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to wrap a reflect/refract RT pass framebuffer image");
            return false;
        }
    }
    return true;
}

bool ReflRefrFramebuffersChanged(uint32_t targetWidth,
                                 uint32_t targetHeight,
                                 const uint64_t targetHandles[],
                                 uint32_t width,
                                 uint32_t height,
                                 const uint64_t nextHandles[])
{
    if (targetWidth != width || targetHeight != height)
    {
        return true;
    }
    for (uint32_t i = 0; i < FRAMEBUFFER_BINDING_COUNT; i++)
    {
        if (targetHandles[i] != nextHandles[i])
        {
            return true;
        }
    }
    return false;
}
} // namespace

void RhiRtReflRefrPass::Render(nvrhi::ICommandList *pCommandList,
                               uint32_t frameIndex,
                               nvrhi::IBuffer *pParticleProxies,
                               nvrhi::IBuffer *pTonemappingBuffer,
                               const nvrhi::BindingSetHandle &pLightSet,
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

    // Set 9 first: a missing portal buffer skips the frame before any wrap work, and the per-slot
    // set is built here - it follows the pointer the coordinator's SetPortalBuffer gave.
    Target &target = targets[frameIndex];

    if (!PreparePortalSet(target) ||
        !PrepareParticleSet(pCommandList, target, pParticleProxies) ||
        !PrepareTonemappingSet(pCommandList, target, pTonemappingBuffer) ||
        !ValidateRenderInputs(pLightSet, pTopLevel, pFramebuffers, pUniformBuffer, vertexData))
    {
        return;
    }

    // The 24 images of this slot. `GetImageHandles` resolves the engine's ping-pong swap
    // (Framebuffers.cpp:33-53), so the handle of a `_Prev`-paired variable is the slot's current
    // image, which is the one the engine's own per-slot descriptor set binds to the variable's
    // fixed raw binding - the shader never sees the swap. All 24 images are render-sized (the
    // generated flag table), so the 3-tuple overload suffices; the guard below makes a future
    // shader change that adds a differently sized image a skip instead of a wrong wrap.
    static_assert(sizeof(Target::imageHandles) / sizeof(Target::imageHandles[0]) == FRAMEBUFFER_BINDING_COUNT);
    static_assert(sizeof(Target::framebufferTextures) / sizeof(Target::framebufferTextures[0]) == FRAMEBUFFER_BINDING_COUNT);

    const ResolutionState resolutionState = { width, height, width, height };
    ReflRefrCollectState collectState = { {}, warnedUnexpectedSize, warnedMissingFramebuffers, print };
    if (!CollectReflRefrFramebufferHandles(pFramebuffers, frameIndex, resolutionState, collectState))
    {
        return;
    }
    const ReflRefrFramebufferHandles &fbHandles = collectState.handles;

    if (ReflRefrFramebuffersChanged(target.width, target.height, target.imageHandles,
                                    width, height, fbHandles.imageHandles))
    {
        // The engine re-created its framebuffers (a resize or an image-format change): the wraps
        // and the set over them are retired and rebuilt. Retiring first is safe even if the rebuild
        // below fails - the next frame retries, and the trace is skipped until it succeeds.
        ReleaseFramebufferTarget(target);
        if (!WrapReflRefrFramebuffers(device, frameIndex, fbHandles, target.framebufferTextures, print))
        {
            ReleaseFramebufferTarget(target);
            return;
        }

        std::memcpy(target.imageHandles, fbHandles.imageHandles, sizeof(target.imageHandles));
        target.width = width;
        target.height = height;
    }

    // Set 1 over the wraps; rebuilt exactly when ReleaseFramebufferTarget nulled it. The item slots
    // are the raw bindings, because the layout's offsets are both 0. Image 25 is bound once, as its
    // sampled view - the post-fix blob has no UAV for it.
    if (!EnsureReflRefrFramebufferSet(device, framebufferLayout, target.framebufferTextures,
                                      target.framebufferSet, print))
    {
        return;
    }

    // The per-slot sets 0, 2 and 3, over the primary's layout handles. Their keys are the pointers
    // the host passes, so a re-created AS or a re-created vertex-data buffer is picked up without a
    // second Create.
    if (!PrepareTlasSet(target, pTopLevel) ||
        !PrepareUniformSet(target, pUniformBuffer) ||
        !PrepareVertexDataSet(target, vertexData))
    {
        return;
    }

    // The image state contract, spelled out on Render in the header: the engine leaves every
    // framebuffer image in VK_IMAGE_LAYOUT_GENERAL - NVRHI's UnorderedAccess - and this native wrap
    // keeps no state between command lists (RhiTextureSource.h), so every list announces that state
    // for all 24 images before the first use. The primary pass wrote most of them through its own
    // wraps on this list; the physical layout it left them in is exactly this GENERAL state, so the
    // announcement is the truth and the automatic transitions of this pass's own bindings (the one
    // SRV-only image moves to the read-only layout) start from it.
    for (uint32_t i = 0; i < FRAMEBUFFER_BINDING_COUNT; i++)
    {
        pCommandList->beginTrackingTextureState(
            target.framebufferTextures[i], nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
    }

    // The shared table's slots wrapped since the last frame need their first-use state declared in
    // the list that samples them (RhiTextureTable.h); the other passes do this too, and a repeated
    // call is a no-op.
    textureTable->TrackPendingTextures(pCommandList);

    // Set 8 over the coordinator's render-cubemap pair, or over the placeholder pair until
    // SetRenderCubemaps delivered the real cubes; a changed key rebuilds the set through the retire
    // queue. It runs before the clear below, which reads the current set's keys.
    if (!PrepareRenderCubemapSet())
    {
        return;
    }

    // The set-8 placeholder is cleared to black once, on the first list that binds the placeholder:
    // with the default `rt_physical_sky 1` the reflrefr's missed reflection rays sample
    // `renderCubemapEnv` (RaygenCommon.hlsli:397-407) and would otherwise read the undefined
    // contents a never-cleared dummy has (a43_recon.md §8.3). The real cubes need no clear, so the
    // recorded clear follows the placeholder set: while the placeholder is current and still
    // uncleared, this list clears it. NVRHI's clear is a vkCmdClearColorImage behind the automatic
    // barrier pair (CopyDest in, the SRV requirement of the binding out), and the texture is
    // NVRHI-created, so it carries TRANSFER_DST; this is one 1x1x6 write on one list of the pass's
    // lifetime. The A5b gate forces `r_fastsky 1` (SKY_TYPE_COLOR), where nothing samples it.
    if (!dummyCubemapCleared && renderCubemapSetTexture == nullptr)
    {
        pCommandList->clearTextureFloat(dummyCubemapTexture, nvrhi::AllSubresources,
                                        nvrhi::Color(0.f, 0.f, 0.f, 1.f));
        dummyCubemapCleared = true;
    }

    // The twelve sets, in the layout order the pipeline was built with; the pinned backend's legacy
    // binding mode binds the list positionally (vulkan-resource-bindings.cpp:940-958). Sets 5, 6 and
    // 10 are the primary's empty set: the blob declares nothing there, but the automatic-barrier
    // pass dereferences every entry, so a real empty set has to fill each position.
    surfaceStainBinding.EnsureFallbackInitialized(pCommandList);
    liquidWaveBinding.EnsureFallbackInitialized(pCommandList);

    nvrhi::IBuffer *indirectArgs = primaryPass->GetReflRefrIndirectArgsBuffer(frameIndex);

    auto bindCommonSets = [&](nvrhi::ComputeState &st) {
        st.setIndirectParams(indirectArgs);
        st.addBindingSet(target.tlasSet);                  // 0
        st.addBindingSet(target.framebufferSet);           // 1
        st.addBindingSet(target.uniformSet);               // 2
        st.addBindingSet(target.vertexDataSet);            // 3
        st.addBindingSet(textureTable->GetTable());        // 4
        st.addBindingSet(target.particleSet);              // 5
        st.addBindingSet(pLightSet);                       // 6
        st.addBindingSet(cubemapTable);                    // 7
        st.addBindingSet(renderCubemapSet);                // 8
        st.addBindingSet(target.portalSet);                // 9
        st.addBindingSet(target.tonemappingSet);           // 10
        st.addBindingSet(primaryPass->GetRayStatsSet(frameIndex)); // 11
        st.addBindingSet(surfaceStainBinding.GetSet());    // 12
        st.addBindingSet(liquidWaveBinding.GetSet(liquidWaveActiveAtlas)); // 13
        st.addBindingSet(primaryPass->GetOccluderDepthSet(frameIndex)); // 14
    };

    if (waterActive)
    {
        nvrhi::IComputePipeline *wfPipeline = GetOrCreateWaterFastPipeline();
        if (wfPipeline != nullptr)
        {
            nvrhi::ComputeState wfState;
            wfState.pipeline = wfPipeline;
            bindCommonSets(wfState);
            pCommandList->setComputeState(wfState);
            pCommandList->dispatchIndirect(0u);
        }
    }

    const uint32_t variantMask = ComputeReflRefrVariantMask(
        particlesAndSmokeActive, volumetricSmokeInput.puffCount,
        waterActive, glassActive, portalsActive);
    nvrhi::IComputePipeline *activePipeline = GetOrCreatePipeline(variantMask);
    if (activePipeline != nullptr)
    {
        nvrhi::ComputeState state;
        state.pipeline = activePipeline;
        bindCommonSets(state);
        pCommandList->setComputeState(state);
        pCommandList->dispatchIndirect(4u * sizeof(uint32_t));
    }
    target.particleLayerCleared = false;

    // Move any SRV-only images (currently the two 1/3-res LF ping SRVs; image 25 is bound as a UAV)
    // back to UnorderedAccess; all UAV images are already in GENERAL.
    RestoreSrvFramebufferStates(pCommandList, target.framebufferTextures);
}

namespace
{
struct ParticleLayerClearArgs
{
    bool created = false;
    nvrhi::ICommandList *pCommandList = nullptr;
    uint32_t frameIndex = 0;
    const Framebuffers *pFramebuffers = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
};

bool AreParticleLayerClearArgsValid(const ParticleLayerClearArgs &args)
{
    return args.created && args.pCommandList != nullptr && args.frameIndex < MAX_FRAMES_IN_FLIGHT &&
           args.pFramebuffers != nullptr && args.width != 0 && args.height != 0;
}

bool IsParticleLayerClearSupported(const Framebuffers *pFramebuffers)
{
    return (ShFramebuffers_Flags[FB_IMAGE_INDEX_Q2_PARTICLE_LAYER] &
            FB_IMAGE_FLAGS_FRAMEBUF_FLAGS_USAGE_TRANSFER) != 0u &&
           !pFramebuffers->IsLazyStubImage(FB_IMAGE_INDEX_Q2_PARTICLE_LAYER);
}

struct ParticleLayerClearWrapState
{
    nvrhi::ITexture *cachedFramebufferTex = nullptr;
    uint64_t cachedFramebufferHandle = 0;
    nvrhi::TextureHandle &clearTexture;
    uint64_t &clearHandle;
    bool &cleared;
};

struct ParticleLayerImageDesc
{
    uint64_t handle = 0;
    uint64_t view = 0;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkExtent2D extent = {};
};

nvrhi::ITexture *ResolveParticleLayerClearTexture(nvrhi::IDevice *device,
                                                  rhi::RhiFrameContext *frameContext,
                                                  uint32_t frameIndex,
                                                  const ParticleLayerImageDesc &desc,
                                                  ParticleLayerClearWrapState &state)
{
    if (state.cachedFramebufferTex != nullptr && state.cachedFramebufferHandle == desc.handle)
    {
        return state.cachedFramebufferTex;
    }

    const bool needsWrap = state.clearTexture == nullptr || state.clearHandle != desc.handle ||
                           state.clearTexture->getDesc().width != desc.extent.width ||
                           state.clearTexture->getDesc().height != desc.extent.height;
    if (needsWrap)
    {
        if (frameContext != nullptr && state.clearTexture != nullptr)
        {
            frameContext->Retire(state.clearTexture);
        }
        const std::string debugName =
            "RhiRtReflRefrPass Q2ParticleLayer clear frame " + std::to_string(frameIndex);
        state.clearTexture = rhi::wrapEngineStorageImage(
            device, desc.handle, desc.view, desc.format, desc.extent.width, desc.extent.height, debugName);
        if (state.clearTexture == nullptr)
        {
            state.clearHandle = 0;
            state.cleared = false;
            return nullptr;
        }
    }
    return state.clearTexture.Get();
}
} // namespace

void RhiRtReflRefrPass::ClearParticleLayerIfNeeded(nvrhi::ICommandList *pCommandList,
                                                   uint32_t frameIndex,
                                                   const Framebuffers *pFramebuffers,
                                                   uint32_t width,
                                                   uint32_t height)
{
    const ParticleLayerClearArgs args = { created, pCommandList, frameIndex, pFramebuffers, width, height };
    if (!AreParticleLayerClearArgsValid(args))
    {
        return;
    }

    // Q2ParticleLayer is created without VK_IMAGE_USAGE_TRANSFER_DST_BIT (flags == 0 in
    // GenerateShaderCommon.py), so vkCmdClearColorImage would fail Vulkan validation. That is
    // safe to skip because CmCheckerboard.comp.hlsl:126 only reads Q2ParticleLayer when
    // abs(glass) >= 4.0, RaygenPrimary.hlsli zeroes Q2GlassFilter every frame before any
    // early-out, and only GLASS/WATER hits (which force HasReflRefrGeometry == true and run
    // RtQ2ReflectRefract, clearing Q2ParticleLayer) write >= 4.0.
    if (!IsParticleLayerClearSupported(pFramebuffers))
    {
        return;
    }

    const ResolutionState resolutionState = { width, height, width, height };
    const auto [image, view, format, extent] =
        pFramebuffers->GetImageHandles(FB_IMAGE_INDEX_Q2_PARTICLE_LAYER, frameIndex, resolutionState);
    const uint64_t handle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(image));
    if (handle == 0 || extent.width == 0 || extent.height == 0)
    {
        return;
    }

    Target &target = targets[frameIndex];
    if (target.particleLayerCleared && target.particleLayerClearHandle == handle)
    {
        return;
    }

    constexpr uint32_t kParticleLayerSlot = 24u;
    static_assert(FRAMEBUFFER_BINDINGS[kParticleLayerSlot].image == FB_IMAGE_INDEX_Q2_PARTICLE_LAYER,
                  "Update kParticleLayerSlot if FRAMEBUFFER_BINDINGS changes");
    const ParticleLayerImageDesc imageDesc = {
        handle, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(view)), format, extent
    };
    ParticleLayerClearWrapState wrapState = {
        target.framebufferTextures[kParticleLayerSlot].Get(),
        target.imageHandles[kParticleLayerSlot],
        target.particleLayerClearTexture,
        target.particleLayerClearHandle,
        target.particleLayerCleared,
    };
    nvrhi::ITexture *clearTarget =
        ResolveParticleLayerClearTexture(device, frameContext, frameIndex, imageDesc, wrapState);
    if (clearTarget == nullptr)
    {
        return;
    }

    pCommandList->beginTrackingTextureState(
        clearTarget, nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->clearTextureFloat(
        clearTarget, nvrhi::AllSubresources, nvrhi::Color(0.f, 0.f, 0.f, 0.f));
    pCommandList->setTextureState(
        clearTarget, nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->commitBarriers();

    target.particleLayerClearHandle = handle;
    target.particleLayerCleared = true;
}

void RhiRtReflRefrPass::ReleaseTargets()
{
    for (Target &target : targets)
    {
        ReleaseTarget(target);
    }
}

void RhiRtReflRefrPass::ReleaseFramebufferTarget(Target &target)
{
    // Anything a recorded list may still reference has to go through the frame context's retire
    // queue: the wraps reference engine images the GPU may still be reading or writing through the
    // bindings, and the set references those wraps. The queue takes its reference now, so the
    // handles below can be cleared immediately.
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
        if (target.particleLayerClearTexture != nullptr)
        {
            frameContext->Retire(target.particleLayerClearTexture);
        }
    }

    target.framebufferSet = nullptr;

    for (nvrhi::TextureHandle &texture : target.framebufferTextures)
    {
        texture = nullptr;
    }

    target.particleLayerClearTexture = nullptr;
    target.particleLayerClearHandle = 0;
    target.particleLayerCleared = false;
    std::memset(target.imageHandles, 0, sizeof(target.imageHandles));
    target.width = 0;
    target.height = 0;
}

void RhiRtReflRefrPass::ReleaseTarget(Target &target)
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
        if (target.portalSet != nullptr)
        {
            frameContext->Retire(target.portalSet);
        }
        if (target.particleSet != nullptr)
        {
            frameContext->Retire(target.particleSet);
        }
        if (target.tonemappingSet != nullptr)
        {
            frameContext->Retire(target.tonemappingSet);
        }
    }

    target.tlasSet = nullptr;
    target.topLevel = nullptr;
    target.uniformSet = nullptr;
    target.uniformBuffer = nullptr;
    target.vertexDataSet = nullptr;
    target.portalSet = nullptr;
    target.portalBuffer = nullptr;
    target.particleSet = nullptr;
    target.particleProxyBuffer = nullptr;
    target.boundSmokeParamsBuffer = nullptr;
    target.boundSmokePuffBuffer = nullptr;
    target.boundSmokeLitBuffer = nullptr;
    target.boundSmokeNoise3D = nullptr;
    target.boundSmokeSampler = nullptr;
    target.boundGpuParticlePoolBuffer = nullptr;
    target.tonemappingSet = nullptr;
    target.tonemappingBuffer = nullptr;

    for (nvrhi::IBuffer *&buffer : target.vertexBuffers)
    {
        buffer = nullptr;
    }
}

bool RhiRtReflRefrPass::PrepareTlasSet(Target &target, nvrhi::rt::IAccelStruct *pTopLevel)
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
        LogMessage(print, "Warning: RHI: failed to create the reflect/refract RT pass TLAS binding set");
        return false;
    }

    target.topLevel = pTopLevel;
    return true;
}

bool RhiRtReflRefrPass::PrepareUniformSet(Target &target, nvrhi::IBuffer *pUniformBuffer)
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
            LogMessage(print, "Warning: RHI: the reflect/refract RT pass needs the global uniform as a static constant-buffer wrap");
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
        LogMessage(print, "Warning: RHI: failed to create the reflect/refract RT pass uniform binding set");
        return false;
    }

    target.uniformBuffer = pUniformBuffer;
    return true;
}

bool RhiRtReflRefrPass::PrepareVertexDataSet(Target &target, const RhiRtPrimaryPass::VertexData &vertexData)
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
                LogMessage(print, "Warning: RHI: the reflect/refract RT pass vertex-data buffers need a non-zero structStride");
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
        LogMessage(print, "Warning: RHI: failed to create the reflect/refract RT pass vertex-data binding set");
        return false;
    }

    for (uint32_t i = 0; i < VERTEX_DATA_BUFFER_COUNT; i++)
    {
        target.vertexBuffers[i] = buffers[i];
    }

    return true;
}

bool RhiRtReflRefrPass::PreparePortalSet(Target &target)
{
    if (portalBuffer == nullptr)
    {
        if (!warnedMissingPortalBuffer)
        {
            warnedMissingPortalBuffer = true;
            LogMessage(print, "Warning: RHI: the reflect/refract RT pass got no portal buffer (set 9), the trace is skipped");
        }
        return false;
    }

    // The buffer is static and long-lived, so the one-item set is built once per wrap; only a
    // pointer the coordinator replaced makes it differ. The replaced set goes through the retire
    // queue, so a list that is still executing keeps its descriptors alive.
    if (target.portalSet != nullptr && target.portalBuffer == portalBuffer)
    {
        return true;
    }

    if (target.portalSet != nullptr)
    {
        frameContext->Retire(target.portalSet);
    }
    target.portalSet = nullptr;

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::ConstantBuffer(BINDING_PORTAL_INSTANCES, portalBuffer));

    target.portalSet = device->createBindingSet(setDesc, portalLayout);

    if (target.portalSet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the reflect/refract RT pass portal binding set");
        return false;
    }

    target.portalBuffer = portalBuffer;
    return true;
}

nvrhi::BindingLayoutHandle RhiRtReflRefrPass::CreateParticleAndSmokeLayout()
{
    nvrhi::BindingLayoutDesc desc;
    desc.visibility = nvrhi::ShaderType::Compute;
    desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                               .setConstantBufferOffset(0)
                               .setShaderResourceOffset(0)
                               .setSamplerOffset(0));
    desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0));
    desc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(1));
    desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(2));
    desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(3));
    desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(4));
    desc.addItem(nvrhi::BindingLayoutItem::Sampler(5));
    desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(6));
    return device->createBindingLayout(desc);
}

bool RhiRtReflRefrPass::CreateDummySmokeResources()
{
    if (smokeDummyParamsBuffer != nullptr && gpuParticleDummyBuffer != nullptr)
    {
        return true;
    }

    {
        nvrhi::BufferDesc desc;
        desc.byteSize = sizeof(VolumetricSmokeParams);
        desc.isConstantBuffer = true;
        desc.initialState = nvrhi::ResourceStates::ConstantBuffer;
        desc.keepInitialState = true;
        desc.debugName = "RhiRtReflRefrPass smoke dummy params";
        smokeDummyParamsBuffer = device->createBuffer(desc);
    }
    {
        nvrhi::BufferDesc desc;
        desc.byteSize = sizeof(VolumetricSmokePuff);
        desc.structStride = sizeof(VolumetricSmokePuff);
        desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
        desc.keepInitialState = true;
        desc.debugName = "RhiRtReflRefrPass smoke dummy puffs";
        smokeDummyPuffBuffer = device->createBuffer(desc);
    }
    {
        nvrhi::BufferDesc desc;
        desc.byteSize = sizeof(VolumetricSmokeLit);
        desc.structStride = sizeof(VolumetricSmokeLit);
        desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
        desc.keepInitialState = true;
        desc.debugName = "RhiRtReflRefrPass smoke dummy lit";
        smokeDummyLitBuffer = device->createBuffer(desc);
    }
    {
        nvrhi::BufferDesc desc;
        desc.byteSize = sizeof(RhiGpuParticlePass::ShGpuParticle);
        desc.structStride = sizeof(RhiGpuParticlePass::ShGpuParticle);
        desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
        desc.keepInitialState = true;
        desc.debugName = "RhiRtReflRefrPass gpu particle dummy";
        gpuParticleDummyBuffer = device->createBuffer(desc);
    }
    {
        nvrhi::TextureDesc desc;
        desc.dimension = nvrhi::TextureDimension::Texture3D;
        desc.format = nvrhi::Format::RGBA8_UNORM;
        desc.width = 1;
        desc.height = 1;
        desc.depth = 1;
        desc.mipLevels = 1;
        desc.isShaderResource = true;
        desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
        desc.keepInitialState = true;
        desc.debugName = "RhiRtReflRefrPass smoke dummy noise3D";
        smokeDummyNoise3D = rhi::createTexture(device, desc, desc.debugName);
    }

    nvrhi::SamplerDesc sampDesc;
    sampDesc.setAllAddressModes(nvrhi::SamplerAddressMode::Repeat);
    sampDesc.setMinFilter(true).setMagFilter(true).setMipFilter(false);
    smokeDummySampler = device->createSampler(sampDesc);

    return smokeDummyParamsBuffer != nullptr && smokeDummyPuffBuffer != nullptr &&
           smokeDummyLitBuffer != nullptr && gpuParticleDummyBuffer != nullptr &&
           smokeDummyNoise3D != nullptr && smokeDummySampler != nullptr;
}

void RhiRtReflRefrPass::EnsureDummySmokeResources(nvrhi::ICommandList *pCommandList)
{
    if (smokeDummyInitialized || pCommandList == nullptr || !CreateDummySmokeResources())
    {
        return;
    }

    const VolumetricSmokeParams zeroParams{};
    const VolumetricSmokePuff zeroPuff{};
    const VolumetricSmokeLit zeroLit{};
    const RhiGpuParticlePass::ShGpuParticle zeroGpuParticle{};
    const uint8_t zeroTexel[4] = { 0, 0, 0, 0 };

    pCommandList->writeBuffer(smokeDummyParamsBuffer, &zeroParams, sizeof(zeroParams));
    pCommandList->writeBuffer(smokeDummyPuffBuffer, &zeroPuff, sizeof(zeroPuff));
    pCommandList->writeBuffer(smokeDummyLitBuffer, &zeroLit, sizeof(zeroLit));
    pCommandList->writeBuffer(gpuParticleDummyBuffer, &zeroGpuParticle, sizeof(zeroGpuParticle));
    pCommandList->writeTexture(smokeDummyNoise3D, 0, 0, zeroTexel, 4, 4);
    smokeDummyInitialized = true;
}

void RhiRtReflRefrPass::SetGpuParticlePool(nvrhi::IBuffer *pBuffer)
{
    if (pBuffer != nullptr && pBuffer->getDesc().structStride == 0u)
    {
        gpuParticlePoolBuffer = nullptr;
        return;
    }
    gpuParticlePoolBuffer = pBuffer;
}

RhiRtReflRefrPass::ResolvedParticleSmokeKeys RhiRtReflRefrPass::ResolveParticleSmokeKeys(
    const Target &target, nvrhi::IBuffer *pParticleProxies) const
{
    ResolvedParticleSmokeKeys keys;
    keys.proxyBuffer = pParticleProxies != nullptr
                           ? pParticleProxies
                           : (target.particleProxyBuffer != nullptr
                                  ? target.particleProxyBuffer
                                  : particleDummyBuffer.Get());
    keys.smokeParams = volumetricSmokeInput.paramsBuffer != nullptr
                           ? volumetricSmokeInput.paramsBuffer
                           : smokeDummyParamsBuffer.Get();
    keys.smokePuffs = volumetricSmokeInput.puffBuffer != nullptr
                          ? volumetricSmokeInput.puffBuffer
                          : smokeDummyPuffBuffer.Get();
    keys.smokeLit = volumetricSmokeInput.litBuffer != nullptr
                        ? volumetricSmokeInput.litBuffer
                        : smokeDummyLitBuffer.Get();
    keys.smokeNoise3D = volumetricSmokeInput.noise3D != nullptr
                            ? volumetricSmokeInput.noise3D
                            : smokeDummyNoise3D.Get();
    keys.smokeSampler = volumetricSmokeInput.noiseSampler != nullptr
                            ? volumetricSmokeInput.noiseSampler
                            : smokeDummySampler.Get();
    keys.gpuParticlePool = gpuParticlePoolBuffer != nullptr
                               ? gpuParticlePoolBuffer
                               : gpuParticleDummyBuffer.Get();
    return keys;
}

bool RhiRtReflRefrPass::AreParticleSmokeKeysEqual(
    const Target &target, const ResolvedParticleSmokeKeys &keys) const
{
    if (target.particleSet == nullptr)
    {
        return false;
    }
    return target.particleProxyBuffer == keys.proxyBuffer &&
           target.boundSmokeParamsBuffer == keys.smokeParams &&
           target.boundSmokePuffBuffer == keys.smokePuffs &&
           target.boundSmokeLitBuffer == keys.smokeLit &&
           target.boundSmokeNoise3D == keys.smokeNoise3D &&
           target.boundSmokeSampler == keys.smokeSampler &&
           target.boundGpuParticlePoolBuffer == keys.gpuParticlePool;
}

bool RhiRtReflRefrPass::PrepareParticleSet(nvrhi::ICommandList *pCommandList, Target &target,
                                           nvrhi::IBuffer *pParticleProxies)
{
    EnsureDummySmokeResources(pCommandList);

    const ResolvedParticleSmokeKeys keys = ResolveParticleSmokeKeys(target, pParticleProxies);
    if (AreParticleSmokeKeysEqual(target, keys))
    {
        return true;
    }

    if (target.particleSet != nullptr)
    {
        frameContext->Retire(target.particleSet);
    }
    target.particleSet = nullptr;

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, keys.proxyBuffer));
    setDesc.addItem(nvrhi::BindingSetItem::ConstantBuffer(1, keys.smokeParams));
    setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(2, keys.smokePuffs));
    setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(3, keys.smokeLit));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(4, keys.smokeNoise3D));
    setDesc.addItem(nvrhi::BindingSetItem::Sampler(5, keys.smokeSampler));
    setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(6, keys.gpuParticlePool));

    target.particleSet = device->createBindingSet(setDesc, particleLayout);

    if (target.particleSet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the reflect/refract RT pass particle proxy binding set");
        return false;
    }

    target.particleProxyBuffer = keys.proxyBuffer;
    target.boundSmokeParamsBuffer = keys.smokeParams;
    target.boundSmokePuffBuffer = keys.smokePuffs;
    target.boundSmokeLitBuffer = keys.smokeLit;
    target.boundSmokeNoise3D = keys.smokeNoise3D;
    target.boundSmokeSampler = keys.smokeSampler;
    target.boundGpuParticlePoolBuffer = keys.gpuParticlePool;
    return true;
}

bool RhiRtReflRefrPass::PrepareTonemappingSet(nvrhi::ICommandList *pCommandList, Target &target,
                                              nvrhi::IBuffer *pTonemappingBuffer)
{
    nvrhi::IBuffer *const buffer = pTonemappingBuffer != nullptr ? pTonemappingBuffer
                                                                 : tonemappingDummyBuffer.Get();

    if (target.tonemappingSet != nullptr && target.tonemappingBuffer == buffer)
    {
        return true;
    }

    if (buffer == tonemappingDummyBuffer.Get() && !tonemappingDummyInitialized)
    {
        const ShTonemapping zero = {};
        pCommandList->writeBuffer(buffer, &zero, sizeof(zero), 0);
        tonemappingDummyInitialized = true;
    }

    if (target.tonemappingSet != nullptr)
    {
        frameContext->Retire(target.tonemappingSet);
    }
    target.tonemappingSet = nullptr;

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, buffer));

    target.tonemappingSet = device->createBindingSet(setDesc, tonemappingLayout);

    if (target.tonemappingSet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the reflect/refract RT pass tonemapping binding set");
        return false;
    }

    target.tonemappingBuffer = buffer;
    return true;
}

bool RhiRtReflRefrPass::PrepareRenderCubemapSet()
{
    // The set follows the coordinator's keys: the two real cubes with their sampler, or the
    // module's placeholder pair while the handles are null. A pointer change (SetRenderCubemaps, or
    // a null call restoring the placeholder) rebuilds it; the module starts with the null keys,
    // which is exactly the placeholder state of the set Create built, so the first Render is a
    // no-op until the setter changes something. The replaced set goes through the retire queue, so
    // a list that is still executing keeps its descriptors alive.
    const bool usePlaceholder = renderCubemapTexture == nullptr;
    nvrhi::ITexture *const texture =
        usePlaceholder ? dummyCubemapTexture.Get() : renderCubemapTexture.Get();
    nvrhi::ITexture *const envTexture =
        usePlaceholder ? dummyCubemapTexture.Get() : renderCubemapEnvTexture.Get();
    nvrhi::ISampler *const sampler =
        usePlaceholder ? dummyCubemapSampler.Get() : renderCubemapSampler.Get();

    if (renderCubemapSet != nullptr &&
        renderCubemapSetTexture == renderCubemapTexture.Get() &&
        renderCubemapEnvSetTexture == renderCubemapEnvTexture.Get() &&
        renderCubemapSetSampler == renderCubemapSampler.Get())
    {
        return true;
    }

    if (renderCubemapSet != nullptr)
    {
        frameContext->Retire(renderCubemapSet);
    }
    renderCubemapSet = nullptr;

    // One sampler fills both sampler items, exactly as the placeholder and the engine's set do
    // (both engine SAMPLER bindings name the same LINEAR/REPEAT sampler, RenderCubemap.cpp:696-697).
    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(BINDING_RENDER_CUBEMAP, texture));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(BINDING_RENDER_CUBEMAP_ENV, envTexture));
    setDesc.addItem(nvrhi::BindingSetItem::Sampler(BINDING_RENDER_CUBEMAP_SAMPLER, sampler));
    setDesc.addItem(nvrhi::BindingSetItem::Sampler(BINDING_RENDER_CUBEMAP_ENV_SAMPLER, sampler));

    renderCubemapSet = device->createBindingSet(setDesc, renderCubemapLayout);

    if (renderCubemapSet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the reflect/refract RT pass render-cubemap binding set");
        return false;
    }

    renderCubemapSetTexture = renderCubemapTexture.Get();
    renderCubemapEnvSetTexture = renderCubemapEnvTexture.Get();
    renderCubemapSetSampler = renderCubemapSampler.Get();
    return true;
}

bool RhiRtReflRefrPass::BuildComputePipeline(nvrhi::IShader *pShader,
                                              const char *pName,
                                              nvrhi::ComputePipelineHandle &outPipeline)
{
    nvrhi::ComputePipelineDesc desc;
    desc.CS = pShader;
    desc.bindingLayouts.push_back(primaryPass->GetTlasLayout());       // 0
    desc.bindingLayouts.push_back(framebufferLayout);                  // 1
    desc.bindingLayouts.push_back(primaryPass->GetUniformLayout());    // 2
    desc.bindingLayouts.push_back(primaryPass->GetVertexDataLayout()); // 3
    desc.bindingLayouts.push_back(textureTable->GetLayout());          // 4
    desc.bindingLayouts.push_back(particleLayout);                     // 5
    desc.bindingLayouts.push_back(lightLayout);                        // 6
    desc.bindingLayouts.push_back(cubemapLayout);                      // 7
    desc.bindingLayouts.push_back(renderCubemapLayout);                // 8
    desc.bindingLayouts.push_back(portalLayout);                       // 9
    desc.bindingLayouts.push_back(tonemappingLayout);                  // 10
    desc.bindingLayouts.push_back(primaryPass->GetRayStatsLayout());   // 11
    desc.bindingLayouts.push_back(surfaceStainBinding.GetLayout());    // 12
    desc.bindingLayouts.push_back(liquidWaveBinding.GetLayout());      // 13
    desc.bindingLayouts.push_back(primaryPass->GetOccluderDepthLayout()); // 14

    outPipeline = rhi::createComputePipeline(device, desc, pName);
    if (outPipeline == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the reflect/refract RT pass compute pipeline");
        return false;
    }
    return true;
}

nvrhi::IComputePipeline *RhiRtReflRefrPass::GetOrCreatePipeline(uint32_t variantMask)
{
    const uint32_t mask = variantMask & (kPipelineVariantCount - 1u);
    if (pipelines[mask] != nullptr)
    {
        return pipelines[mask].Get();
    }
    if (device == nullptr || raygenShader == nullptr)
    {
        return pipelines[kPipelineVariantCount - 1u].Get();
    }

    const nvrhi::ShaderSpecialization specs[5] = {
        nvrhi::ShaderSpecialization::UInt32(MAX_ALBEDO_LAYERS_SPEC_ID, PRIMARY_RAYS_MAX_ALBEDO_LAYERS),
        nvrhi::ShaderSpecialization::UInt32(ENABLE_PARTICLES_SMOKE_SPEC_ID, (mask & 1u) != 0u ? 1u : 0u),
        nvrhi::ShaderSpecialization::UInt32(ENABLE_WATER_SPEC_ID, (mask & 2u) != 0u ? 1u : 0u),
        nvrhi::ShaderSpecialization::UInt32(ENABLE_GLASS_SPEC_ID, (mask & 4u) != 0u ? 1u : 0u),
        nvrhi::ShaderSpecialization::UInt32(ENABLE_PORTALS_SPEC_ID, (mask & 8u) != 0u ? 1u : 0u),
    };
    nvrhi::ShaderHandle shader = device->createShaderSpecialization(raygenShader.Get(), specs, 5);
    if (shader == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to specialize reflect/refract variant " + std::to_string(mask));
        return pipelines[kPipelineVariantCount - 1u].Get();
    }
    const std::string name = "RhiRtReflRefrPass reflect/refract variant " + std::to_string(mask);
    nvrhi::ComputePipelineHandle built;
    if (!BuildComputePipeline(shader.Get(), name.c_str(), built))
    {
        return pipelines[kPipelineVariantCount - 1u].Get();
    }
    specializedShaders[mask] = std::move(shader);
    pipelines[mask] = std::move(built);
    return pipelines[mask].Get();
}

nvrhi::IComputePipeline *RhiRtReflRefrPass::GetOrCreateWaterFastPipeline()
{
    if (waterFastPipeline != nullptr)
    {
        return waterFastPipeline.Get();
    }
    if (device == nullptr || waterFastShader == nullptr)
    {
        return nullptr;
    }

    const nvrhi::ShaderSpecialization spec =
        nvrhi::ShaderSpecialization::UInt32(MAX_ALBEDO_LAYERS_SPEC_ID, PRIMARY_RAYS_MAX_ALBEDO_LAYERS);
    nvrhi::ShaderHandle shader = device->createShaderSpecialization(waterFastShader.Get(), &spec, 1);
    if (shader == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to specialize water-fast reflect/refract shader");
        return nullptr;
    }
    nvrhi::ComputePipelineHandle built;
    if (!BuildComputePipeline(shader.Get(), "RhiRtReflRefrPass water-fast", built))
    {
        return nullptr;
    }
    waterFastSpecializedShader = std::move(shader);
    waterFastPipeline = std::move(built);
    return waterFastPipeline.Get();
}

bool RhiRtReflRefrPass::CreateRtPipeline()
{
    if (!surfaceStainBinding.Create(device, frameContext, nvrhi::ShaderType::Compute))
    {
        LogMessage(print, "Warning: RHI: failed to create the reflect/refract RT pass surface-stain binding");
        return false;
    }
    if (!liquidWaveBinding.Create(device, frameContext, nvrhi::ShaderType::Compute))
    {
        LogMessage(print, "Warning: RHI: failed to create the reflect/refract RT pass liquid-wave binding");
        return false;
    }

    return GetOrCreatePipeline(kPipelineVariantCount - 1u) != nullptr &&
           GetOrCreateWaterFastPipeline() != nullptr;
}

bool RhiRtReflRefrPass::LoadShader(const char *pFileName, nvrhi::ShaderType type, nvrhi::ShaderHandle &result)
{
    const std::string path = shaderFolderPath + pFileName;

    // The helper stays silent about a missing or unreadable blob, so that this class keeps its own
    // warning and its 'created == false' path (RhiPipeline.h).
    result = rhi::loadShader(device, path, type, pFileName);
    if (result == nullptr)
    {
        LogMessage(print, "Warning: RHI: cannot load the reflect/refract RT pass shader \"" + path + "\"");
        return false;
    }

    return true;
}
