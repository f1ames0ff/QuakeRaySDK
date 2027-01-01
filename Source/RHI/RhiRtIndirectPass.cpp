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

#include "RhiRtIndirectPass.h"

#include "RhiDescriptors.h"
#include "RhiFrameContext.h"
#include "RhiPipeline.h"
#include "RhiResources.h"
#include "RhiRtDirectPass.h"
#include "RhiTextureSource.h"
#include "RhiTextureTable.h"

#include "../Framebuffers.h"
#include "../Generated/ShaderCommonC.h"
#include "../RestirGiReservoir.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <tuple>
#include <type_traits>

using namespace qray;

namespace
{

// The indirect lighting compute shader (Compute + inline RayQuery).
const char *const RAYGEN_SHADER_FILE_NAME = "CmQ2Indirect.comp.spv";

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
constexpr uint32_t SET_CLOUD_SHADOW = 12;
constexpr uint32_t SET_SURFACE_STAINS = 13;
constexpr uint32_t PIPELINE_SET_COUNT = 14;

static_assert(SET_TLAS == 0 && SET_FRAMEBUFFERS == 1 && SET_GLOBAL_UNIFORM == 2 &&
              SET_VERTEX_DATA == 3 && SET_TEXTURES == 4 && SET_RANDOM == 5 &&
              SET_LIGHT_SOURCES == 6 && SET_CUBEMAPS == 7 && SET_RENDER_CUBEMAP == 8 &&
              SET_PORTALS == 9 && SET_VOLUMETRIC == 10 && SET_RAY_STATS == 11 &&
              SET_CLOUD_SHADOW == 12 && SET_SURFACE_STAINS == 13 &&
              PIPELINE_SET_COUNT == 14,
              "the RT set order is frozen by the engine's RT shaders");

// The framebuffer images `CmQ2Indirect.comp` reads and writes (UAVs first, then sampled SRVs).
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
};

constexpr uint32_t FRAMEBUFFER_BINDING_COUNT = 24;
constexpr FramebufferBinding FRAMEBUFFER_BINDINGS[FRAMEBUFFER_BINDING_COUNT] =
{
    { FB_IMAGE_INDEX_UNFILTERED_INDIRECT_S_H_R,  true  }, //  16  framebufUnfilteredIndirectSH_R
    { FB_IMAGE_INDEX_UNFILTERED_INDIRECT_S_H_G,  true  }, //  17  framebufUnfilteredIndirectSH_G
    { FB_IMAGE_INDEX_UNFILTERED_INDIRECT_S_H_B,  true  }, //  18  framebufUnfilteredIndirectSH_B
    { FB_IMAGE_INDEX_VIEW_DIRECTION,             true  }, //  23  framebufViewDirection
    { FB_IMAGE_INDEX_UNFILTERED_INDIRECT_SPECULAR, true }, // 40 framebufUnfilteredIndirectSpecular
    { FB_IMAGE_INDEX_ALBEDO,                     false }, // 124  framebufAlbedo_Sampled
    { FB_IMAGE_INDEX_IS_SKY,                     false }, // 126  framebufIsSky_Sampled
    { FB_IMAGE_INDEX_NORMAL,                     false }, // 127  framebufNormal_Sampled
    { FB_IMAGE_INDEX_NORMAL_PREV,                false }, // 136  framebufNormal_Prev_Sampled
    { FB_IMAGE_INDEX_NORMAL_GEOMETRY,            false }, // 129  framebufNormalGeometry_Sampled
    { FB_IMAGE_INDEX_NORMAL_GEOMETRY_PREV,       false }, // 130  framebufNormalGeometry_Prev_Sampled
    { FB_IMAGE_INDEX_METALLIC_ROUGHNESS,         false }, // 131  framebufMetallicRoughness_Sampled
    { FB_IMAGE_INDEX_METALLIC_ROUGHNESS_PREV,    false }, // 140  framebufMetallicRoughness_Prev_Sampled
    { FB_IMAGE_INDEX_UNFILTERED_SPECULAR,        false }, // 139  framebufUnfilteredSpecular_Sampled
    { FB_IMAGE_INDEX_SURFACE_POSITION,           false }, // 143  framebufSurfacePosition_Sampled
    { FB_IMAGE_INDEX_SURFACE_POSITION_PREV,      false }, // 144  framebufSurfacePosition_Prev_Sampled
    { FB_IMAGE_INDEX_THROUGHPUT,                 false }, // 150  framebufThroughput_Sampled
    { FB_IMAGE_INDEX_Q2_GRAD_SAVED_SURF_POS,     false }, // 174  framebufQ2GradSavedSurfPos_Sampled
    { FB_IMAGE_INDEX_Q2_GRAD_SAVED_VIEW_DIR,     false }, // 176  framebufQ2GradSavedViewDir_Sampled
    { FB_IMAGE_INDEX_Q2_BASE_COLOR,              false }, // 218  framebufQ2BaseColor_Sampled
    { FB_IMAGE_INDEX_Q2_METALLIC,                false }, // 220  framebufQ2Metallic_Sampled
    { FB_IMAGE_INDEX_Q2_GRAD_SMPL_POS,           false }, // 239  framebufQ2GradSmplPos_Sampled
    { FB_IMAGE_INDEX_Q2_RNG_SEED,                false }, // 245  framebufQ2RngSeed_Sampled
    { FB_IMAGE_INDEX_Q2_CLUSTER,                 false }, // 247  framebufQ2Cluster_Sampled
};

// The engine raw binding of one entry: the UAV array for the storage images, the sampled array for
// the SRVs. Both are the numbers the blob's OpDecorate bindings carry.
uint32_t GetFramebufferRawBinding(const FramebufferBinding &binding)
{
    return binding.isUAV ? ShFramebuffers_Bindings[binding.image]
                         : ShFramebuffers_Sampled_Bindings[binding.image];
}

// Set 3's bindings: vertex data, indices and the geometry-instance buffer `AlphaTestInline.hlsli`
// fetches triangles through during inline bounce/shadow queries. Matches primary pass's set-3 layout.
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

// Specialization constant of `CmQ2Indirect.comp`: [[vk::constant_id(0)]] const uint
// maxAlbedoLayerCount = 0. Set to `indirectIlluminationMaxAlbedoLayers` (1) via createShaderSpecialization.
constexpr uint32_t MAX_ALBEDO_LAYERS_SPEC_ID = 0;
constexpr uint32_t INDIRECT_RAYS_MAX_ALBEDO_LAYERS = 1;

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

// The blue-noise asset's shape (ShaderCommonC.h:120-122 and the class comment of the header): the
// shader indexes 128x128 texels across 128 layers, `layer = (texIndex + salt) %
// BLUE_NOISE_TEXTURE_COUNT` (Random.hlsli:257-266), so the wrap SetBlueNoiseTexture receives has to
// cover at least this array and extent.
constexpr uint32_t BLUE_NOISE_LAYER_COUNT = BLUE_NOISE_TEXTURE_COUNT;
constexpr uint32_t BLUE_NOISE_EXTENT = BLUE_NOISE_TEXTURE_SIZE;

// The half-res decision of PathTracer.cpp:203-210: the dispatch height is halved exactly when
// `giBounceRays[0]` is in the half-open interval [0.25, 0.75). The raygen reads the same uniform
// member for its own row mapping and for the GI-off zero store, so the host and the shader cannot
// disagree.
constexpr float HALF_RES_MIN_BOUNCE_RAYS = 0.25f;
constexpr float HALF_RES_MAX_BOUNCE_RAYS = 0.75f;

void LogMessage(const RhiRtIndirectPass::PrintFunction &print, const std::string &message)
{
    if (print != nullptr)
    {
        print(message.c_str());
    }
}

}

RhiRtIndirectPass::RhiRtIndirectPass() = default;

RhiRtIndirectPass::~RhiRtIndirectPass()
{
    if (device != nullptr)
    {
        // The wraps reference engine images, the sets reference the primary's and the direct's
        // handles and the shader table references the pipeline; the host destroys the pass while it
        // can still idle the device (VulkanDevice does that before the skeleton as well), so nothing
        // has to go through a retire queue here.
        device->waitForIdle();
    }

    // The compute pipeline is released directly; the host waits for idle before destroying.
    pipeline = nullptr;

    for (Target &target : targets)
    {
        target.framebufferSet = nullptr;
        target.motionSet = nullptr;
        target.motionTexture = nullptr;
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
        target.width = 0;
        target.height = 0;
    }

    giReservoirSet = nullptr;
    giReservoirs = nullptr;
    giMotionLayout = nullptr;
    giReservoirLayout = nullptr;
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
    blueNoiseSet = nullptr;
    blueNoiseTexture = nullptr;
    blueNoiseSetTexture = nullptr;
    renderCubemapLayout = nullptr;
    cubemapLayout = nullptr;
    blueNoiseLayout = nullptr;
    framebufferLayout = nullptr;
    specializedRaygenShader = nullptr;
    raygenShader = nullptr;
}

bool RhiRtIndirectPass::ValidateCreateBaseInputs()
{
    if (device == nullptr)
    {
        LogMessage(print, "Warning: RHI: the indirect RT pass needs an RHI device");
        return false;
    }

    if (frameContext == nullptr || !frameContext->IsCreated())
    {
        LogMessage(print, "Warning: RHI: the indirect RT pass needs the frame context of the RHI layer");
        return false;
    }

    if (textureTable == nullptr || !textureTable->IsCreated() ||
        textureTable->GetLayout() == nullptr || textureTable->GetTable() == nullptr)
    {
        LogMessage(print, "Warning: RHI: the indirect RT pass needs the shared RHI texture table (set 4)");
        return false;
    }

    if constexpr (nvrhi::c_MaxBindingLayouts < PIPELINE_SET_COUNT)
    {
        LogMessage(print, "Warning: RHI: the indirect RT pass needs c_MaxBindingLayouts >= " +
                          std::to_string(PIPELINE_SET_COUNT) +
                          " (apply third_party/nvrhi-max-binding-layouts.patch)");
        return false;
    }

    return true;
}

bool RhiRtIndirectPass::ValidateCreatePassDependencies()
{
    if (primaryPass == nullptr || !primaryPass->IsCreated() ||
        primaryPass->GetTlasLayout() == nullptr || primaryPass->GetUniformLayout() == nullptr ||
        primaryPass->GetVertexDataLayout() == nullptr || primaryPass->GetHoleLayout() == nullptr ||
        primaryPass->GetHoleSet() == nullptr || primaryPass->GetRayStatsLayout() == nullptr ||
        primaryPass->GetRayStatsSet(0) == nullptr)
    {
        LogMessage(print, "Warning: RHI: the indirect RT pass needs the created primary RT pass for its shared set layouts");
        return false;
    }

    if (directPass == nullptr || !directPass->IsCreated() ||
        directPass->GetLightLayout(rhi::LightSetConsumer::IndirectTrace) == nullptr)
    {
        LogMessage(print, "Warning: RHI: the indirect RT pass needs the created direct RT pass for its shared light layout (set 6)");
        return false;
    }

    return true;
}

bool RhiRtIndirectPass::Create(nvrhi::IDevice *pDevice,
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
    directPass = pDirectPass;

    if (!ValidateCreateBaseInputs() || !ValidateCreatePassDependencies())
    {
        return false;
    }

    if (!CreatePassLayouts() || !CreateGiLayouts())
    {
        return false;
    }

    if (!cloudShadowBinding.Create(device, frameContext, nvrhi::ShaderType::Compute) ||
        !surfaceStainBinding.Create(device, frameContext, nvrhi::ShaderType::Compute))
    {
        return false;
    }

    // The 1x1 placeholder cube of sets 7 and 8. The engine's cubemaps have no RHI accessor yet
    // (CubemapManager.h, RenderCubemap.h) and their content is produced by the legacy sky path, so
    // this pass binds a dummy like the primary's: the sky modes A4.3 supports (COLOR / the raster
    // sky) never sample it. Unlike the primary's placeholder this one is cleared to black once, on
    // the first list that binds it, so the PROCEDURAL path the default `rt_physical_sky 1` selects
    // reads defined black radiance instead of undefined contents (a43_recon.md §8.3). Set 8 gets
    // the procedural-sky module's real cubes through SetRenderCubemaps, and the dummy stays the
    // fallback and the set-7 slot (A5.4).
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
        desc.debugName = "RhiRtIndirectPass dummy cubemap";

        dummyCubemapTexture = rhi::createTexture(device, desc, desc.debugName);
        dummyCubemapSampler = rhi::createEngineTextureSampler(device, "RhiRtIndirectPass dummy cubemap sampler");

        if (dummyCubemapTexture == nullptr || dummyCubemapSampler == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the indirect RT pass placeholder cubemap");
            return false;
        }

        cubemapTable = rhi::createTextureTable(device, cubemapLayout, "RhiRtIndirectPass cubemaps (placeholder)");
        if (cubemapTable == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the indirect RT pass cubemap table");
            return false;
        }

        for (uint32_t slot = 0; slot < CUBEMAP_TABLE_CAPACITY; slot++)
        {
            if (!rhi::setTexture(device, cubemapTable, slot, dummyCubemapTexture) ||
                !rhi::setSampler(device, cubemapTable, slot, dummyCubemapSampler))
            {
                LogMessage(print, "Warning: RHI: failed to fill the indirect RT pass cubemap table");
                return false;
            }
        }

        // One texture backs both cube bindings and one sampler both sampler bindings: the blob
        // samples `renderCubemap` on the RASTERIZED path and `renderCubemapEnv` on the PROCEDURAL
        // one (RaygenCommon.hlsli:360-427) and never both in one dispatch.
        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(BINDING_RENDER_CUBEMAP, dummyCubemapTexture));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(BINDING_RENDER_CUBEMAP_ENV, dummyCubemapTexture));
        setDesc.addItem(nvrhi::BindingSetItem::Sampler(BINDING_RENDER_CUBEMAP_SAMPLER, dummyCubemapSampler));
        setDesc.addItem(nvrhi::BindingSetItem::Sampler(BINDING_RENDER_CUBEMAP_ENV_SAMPLER, dummyCubemapSampler));

        renderCubemapSet = device->createBindingSet(setDesc, renderCubemapLayout);
        if (renderCubemapSet == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the indirect RT pass render-cubemap set");
            return false;
        }
    }

    created = true;
    return true;
}

bool RhiRtIndirectPass::EnsureLegacyPipelineCreated()
{
    if (pipeline != nullptr)
    {
        return true;
    }
    if (legacyPipelineFailed)
    {
        return false;
    }

    const auto fail = [this]() -> bool
    {
        pipeline = nullptr;
        specializedRaygenShader = nullptr;
        raygenShader = nullptr;
        legacyPipelineFailed = true;
        return false;
    };

    if (!LoadShader(RAYGEN_SHADER_FILE_NAME, nvrhi::ShaderType::Compute, raygenShader))
    {
        return fail();
    }

    const nvrhi::ShaderSpecialization specialization =
        nvrhi::ShaderSpecialization::UInt32(MAX_ALBEDO_LAYERS_SPEC_ID, INDIRECT_RAYS_MAX_ALBEDO_LAYERS);
    specializedRaygenShader = device->createShaderSpecialization(raygenShader.Get(), &specialization, 1);
    if (specializedRaygenShader == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to specialize the indirect RT pass compute shader (maxAlbedoLayerCount)");
        return fail();
    }

    if (!CreateRtPipeline())
    {
        return fail();
    }

    return true;
}

void RhiRtIndirectPass::SetBlueNoiseTexture(nvrhi::ITexture *pTexture)
{
    if (pTexture == nullptr)
    {
        blueNoiseTexture = nullptr;
        return;
    }

    const nvrhi::TextureDesc &desc = pTexture->getDesc();

    // The shape the shader's `blueNoiseTextures.Load(int4(x, y, layer, 0))` needs (Random.hlsli:
    // 257-266): the layer index wraps modulo BLUE_NOISE_TEXTURE_COUNT and the texel offsets are
    // below 128, so a smaller array or extent would read outside the descriptor or the mip. A desc
    // outside the shape is a host-side mistake, not a per-frame condition: it is refused with a
    // one-shot warning and the pass keeps skipping until a valid wrap arrives.
    const bool valid = desc.dimension == nvrhi::TextureDimension::Texture2DArray &&
                       desc.format == nvrhi::Format::RGBA8_UNORM &&
                       desc.width >= BLUE_NOISE_EXTENT &&
                       desc.height >= BLUE_NOISE_EXTENT &&
                       desc.arraySize >= BLUE_NOISE_LAYER_COUNT;

    if (!valid)
    {
        if (!warnedBadBlueNoise)
        {
            warnedBadBlueNoise = true;
            LogMessage(print, "Warning: RHI: the indirect RT pass blue-noise texture (set 5) has to be a "
                              "Texture2DArray of at least 128x128 RGBA8_UNORM with at least 128 layers");
        }
        blueNoiseTexture = nullptr;
        return;
    }

    blueNoiseTexture = pTexture;
}

void RhiRtIndirectPass::SetRenderCubemaps(nvrhi::ITexture *pCubemap, nvrhi::ITexture *pEnvCubemap,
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
            LogMessage(print, "Warning: RHI: the indirect RT pass render cubemaps (set 8) have to be "
                              "six-layer RGBA16F TextureCubes with square faces and at least eleven mips");
        }
        renderCubemapTexture = nullptr;
        renderCubemapEnvTexture = nullptr;
        renderCubemapSampler = nullptr;
        return;
    }

    if (!IsRenderCubemapSampler(pSampler->getDesc()) && !warnedRenderCubemapSampler)
    {
        warnedRenderCubemapSampler = true;
        LogMessage(print, "Warning: RHI: the indirect RT pass render-cubemap sampler is not the engine's "
                          "linear/repeat one; the sky lookups may shift");
    }

    renderCubemapTexture = pCubemap;
    renderCubemapEnvTexture = pEnvCubemap;
    renderCubemapSampler = pSampler;
}

bool RhiRtIndirectPass::CreateGiLayouts()
{
    {
        // Set 9: the ReSTIR GI history buffer (two slots, UAV).
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setShaderResourceOffset(0)
                                   .setUnorderedAccessViewOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(0));
        giReservoirLayout = device->createBindingLayout(desc);
    }

    {
        // Set 10: screen-space motion vectors SRV, kept outside set 1.
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setShaderResourceOffset(0)
                                   .setUnorderedAccessViewOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(0));
        giMotionLayout = device->createBindingLayout(desc);
    }

    if (giReservoirLayout == nullptr || giMotionLayout == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the ReSTIR GI binding layouts");
        return false;
    }

    return true;
}

bool RhiRtIndirectPass::CreatePassLayouts()
{
    // Module-owned binding layouts use `ShaderType::Compute` visibility (inline RayQuery).
    {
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
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setShaderResourceOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(BINDING_BLUE_NOISE));

        blueNoiseLayout = device->createBindingLayout(desc);
    }
    {
        nvrhi::BindlessLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.maxCapacity = CUBEMAP_TABLE_CAPACITY;
        desc.layoutType = nvrhi::BindlessLayoutDesc::LayoutType::Immutable;
        desc.addRegisterSpace(nvrhi::BindingLayoutItem::Texture_SRV(BINDING_CUBEMAPS));
        desc.addRegisterSpace(nvrhi::BindingLayoutItem::Sampler(BINDING_CUBEMAPS_SAMPLER));

        cubemapLayout = device->createBindlessLayout(desc);
    }
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setSamplerOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(BINDING_RENDER_CUBEMAP));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(BINDING_RENDER_CUBEMAP_ENV));
        desc.addItem(nvrhi::BindingLayoutItem::Sampler(BINDING_RENDER_CUBEMAP_SAMPLER));
        desc.addItem(nvrhi::BindingLayoutItem::Sampler(BINDING_RENDER_CUBEMAP_ENV_SAMPLER));

        renderCubemapLayout = device->createBindingLayout(desc);
    }

    if (framebufferLayout == nullptr || blueNoiseLayout == nullptr || cubemapLayout == nullptr ||
        renderCubemapLayout == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create an indirect RT pass binding layout");
        return false;
    }

    return true;
}

bool RhiRtIndirectPass::RebuildGiReservoirs(uint32_t targetWidth, uint32_t targetHeight,
                                            bool targetHalfRes, bool enabled)
{
    nvrhi::BufferDesc bufferDesc;
    bufferDesc.byteSize = uint64_t(targetWidth) * uint64_t(targetHeight) * kRestirGiSlots *
        sizeof(RestirGiReservoir);
    bufferDesc.structStride = static_cast<uint32_t>(sizeof(RestirGiReservoir));
    bufferDesc.canHaveUAVs = true;
    bufferDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    bufferDesc.debugName = "RhiRtIndirectPass ReSTIR GI reservoirs";

    nvrhi::BufferHandle createdBuffer = rhi::createBuffer(device, bufferDesc, bufferDesc.debugName);

    if (createdBuffer == nullptr)
    {
        return false;
    }

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(0, createdBuffer));
    nvrhi::BindingSetHandle createdSet = device->createBindingSet(setDesc, giReservoirLayout);

    if (createdSet == nullptr)
    {
        return false;
    }

    if (frameContext != nullptr && giReservoirSet != nullptr)
    {
        frameContext->Retire(giReservoirSet);
    }
    if (frameContext != nullptr && giReservoirs != nullptr)
    {
        frameContext->Retire(giReservoirs);
    }

    giReservoirs = createdBuffer;
    giReservoirSet = createdSet;
    giReservoirWidth = targetWidth;
    giReservoirHeight = targetHeight;
    giReservoirHalfRes = targetHalfRes;
    giReservoirEnabled = enabled;
    giReservoirClearPending = true;
    return true;
}

bool RhiRtIndirectPass::ConfigureGiReservoirs(uint32_t width, uint32_t height, bool halfRes, bool enabled)
{
    if (!created || device == nullptr || width == 0 || height == 0)
    {
        return false;
    }

    const uint32_t rows = halfRes ? (height + 1u) / 2u : height;
    const uint32_t targetWidth = enabled ? width : 1u;
    const uint32_t targetHeight = enabled ? rows : 1u;
    const bool targetHalfRes = enabled && halfRes;

    if (giReservoirSet != nullptr && giReservoirEnabled == enabled &&
        giReservoirWidth == targetWidth && giReservoirHeight == targetHeight &&
        giReservoirHalfRes == targetHalfRes)
    {
        return true;
    }

    return RebuildGiReservoirs(targetWidth, targetHeight, targetHalfRes, enabled);
}

bool RhiRtIndirectPass::PrepareFramebufferTarget(Target &target, uint32_t frameIndex,
                                                 const Framebuffers *pFramebuffers,
                                                 uint32_t width, uint32_t height)
{
    const ResolutionState resolutionState = { width, height, width, height };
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
                LogMessage(print, "Warning: RHI: the indirect RT pass got no framebuffer image, the trace is skipped");
            }
            return false;
        }
    }

    bool framebuffersChanged = target.width != width || target.height != height;
    for (uint32_t i = 0; i < FRAMEBUFFER_BINDING_COUNT; i++)
    {
        framebuffersChanged = framebuffersChanged || target.imageHandles[i] != imageHandles[i];
    }

    if (!framebuffersChanged)
    {
        return true;
    }

    ReleaseFramebufferTarget(target);

    for (uint32_t i = 0; i < FRAMEBUFFER_BINDING_COUNT; i++)
    {
        const std::string debugName = std::string("RhiRtIndirectPass ") +
                                      ShFramebuffers_DebugNames[FRAMEBUFFER_BINDINGS[i].image] +
                                      " frame " + std::to_string(frameIndex);

        target.framebufferTextures[i] = rhi::wrapEngineStorageImage(
            device, imageHandles[i], imageViews[i], imageFormats[i],
            imageExtents[i].width, imageExtents[i].height, debugName);

        if (target.framebufferTextures[i] == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to wrap an indirect RT pass framebuffer image");
            ReleaseFramebufferTarget(target);
            return false;
        }
    }

    static_assert(std::extent_v<decltype(Target::imageHandles)> == FRAMEBUFFER_BINDING_COUNT);
    static_assert(std::extent_v<decltype(Target::framebufferTextures)> == FRAMEBUFFER_BINDING_COUNT);
    std::copy_n(imageHandles, FRAMEBUFFER_BINDING_COUNT, target.imageHandles);
    target.width = width;
    target.height = height;
    return true;
}

bool RhiRtIndirectPass::PrepareMotionSet(Target &target, uint32_t frameIndex,
                                         const Framebuffers *pFramebuffers,
                                         uint32_t width, uint32_t height)
{
    if (target.motionSet != nullptr)
    {
        return true;
    }

    const ResolutionState resolutionState = { width, height, width, height };
    const auto [motionImage, motionView, motionFormat, motionExtent] =
        pFramebuffers->GetImageHandles(FB_IMAGE_INDEX_MOTION_DLSS, frameIndex, resolutionState);

    if (motionImage != 0)
    {
        target.motionTexture = rhi::wrapEngineStorageImage(
            device, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(motionImage)),
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(motionView)),
            motionFormat, motionExtent.width, motionExtent.height,
            "RhiRtIndirectPass GI motion");
    }

    if (target.motionTexture == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to wrap the GI motion vectors");
        return false;
    }

    nvrhi::BindingSetDesc motionDesc;
    motionDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, target.motionTexture));
    target.motionSet = device->createBindingSet(motionDesc, giMotionLayout);

    if (target.motionSet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the GI motion set");
        return false;
    }

    return true;
}

void RhiRtIndirectPass::InvalidateHistory()
{
    giReservoirClearPending = true;
}

bool RhiRtIndirectPass::PrepareGiDispatchState(nvrhi::ICommandList *pCommandList, const Target &target,
                                               uint32_t width, uint32_t giRows)
{
    if (giReservoirs == nullptr || giReservoirSet == nullptr)
    {
        return false;
    }

    if (giReservoirEnabled && (giReservoirWidth != width || giReservoirHeight != giRows))
    {
        return false;
    }

    pCommandList->beginTrackingBufferState(giReservoirs, nvrhi::ResourceStates::UnorderedAccess);

    if (giReservoirClearPending)
    {
        pCommandList->clearBufferUInt(giReservoirs, 0u);
        pCommandList->setBufferState(giReservoirs, nvrhi::ResourceStates::UnorderedAccess);
        giReservoirClearPending = false;
    }

    if (target.motionTexture != nullptr)
    {
        pCommandList->beginTrackingTextureState(target.motionTexture, nvrhi::AllSubresources,
                                                nvrhi::ResourceStates::UnorderedAccess);
    }

    return true;
}

bool RhiRtIndirectPass::ValidateRenderInputs(nvrhi::rt::IAccelStruct *pTopLevel,
                                             const Framebuffers *pFramebuffers,
                                             nvrhi::IBuffer *pUniformBuffer,
                                             const RhiRtPrimaryPass::VertexData &vertexData)
{
    if (pTopLevel == nullptr)
    {
        if (!warnedMissingTopLevel)
        {
            warnedMissingTopLevel = true;
            LogMessage(print, "Warning: RHI: the indirect RT pass got no top-level acceleration structure, the trace is skipped");
        }
        return false;
    }

    if (pFramebuffers == nullptr)
    {
        if (!warnedMissingFramebuffers)
        {
            warnedMissingFramebuffers = true;
            LogMessage(print, "Warning: RHI: the indirect RT pass got no engine framebuffers, the trace is skipped");
        }
        return false;
    }

    if (pUniformBuffer == nullptr)
    {
        if (!warnedMissingUniform)
        {
            warnedMissingUniform = true;
            LogMessage(print, "Warning: RHI: the indirect RT pass got no global uniform, the trace is skipped");
        }
        return false;
    }

    if (!vertexData.IsComplete())
    {
        if (!warnedMissingVertexData)
        {
            warnedMissingVertexData = true;
            LogMessage(print, "Warning: RHI: the indirect RT pass got no vertex-data buffers, the trace is skipped");
        }
        return false;
    }

    return true;
}

namespace
{
bool EnsureIndirectFramebufferSet(nvrhi::IDevice *device,
                                  nvrhi::IBindingLayout *framebufferLayout,
                                  const nvrhi::TextureHandle textures[],
                                  nvrhi::BindingSetHandle &outSet,
                                  const RhiRtIndirectPass::PrintFunction &print)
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
        LogMessage(print, "Warning: RHI: failed to create the indirect RT pass framebuffer binding set");
        return false;
    }
    return true;
}

void BeginIndirectFramebufferTracking(nvrhi::ICommandList *pCommandList,
                                      const nvrhi::TextureHandle textures[])
{
    for (uint32_t i = 0; i < FRAMEBUFFER_BINDING_COUNT; i++)
    {
        pCommandList->beginTrackingTextureState(
            textures[i], nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
    }
}

void RestoreIndirectFramebufferStates(nvrhi::ICommandList *pCommandList,
                                      const nvrhi::TextureHandle textures[])
{
    for (uint32_t i = 0; i < FRAMEBUFFER_BINDING_COUNT; i++)
    {
        if (!FRAMEBUFFER_BINDINGS[i].isUAV)
        {
            pCommandList->setTextureState(
                textures[i], nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
        }
    }
}
} // namespace

void RhiRtIndirectPass::Render(nvrhi::ICommandList *pCommandList,
                               uint32_t frameIndex,
                               float numBounceRays,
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

    if (!EnsureLegacyPipelineCreated())
    {
        return;
    }

    // Set 5 first: a missing blue-noise texture or a failed set creation skips the frame before any
    // wrap work. The announcement of the texture's first-use state happens inside, on this list.
    if (!PrepareBlueNoiseSet(pCommandList) ||
        !ValidateRenderInputs(pTopLevel, pFramebuffers, pUniformBuffer, vertexData))
    {
        return;
    }

    // Set 6: the direct pass's per-slot set, fetched each frame instead of cached. That module
    // wraps the five device-local light buffers, records this frame's copies and consumes the copy
    // flags before its own dispatch; its set is the only consumer of those copies, so this pass
    // binds it as it is (a43_recon.md §6.2). A null set means the direct pass did not render this
    // slot (it was not created, failed, or its light buffers are missing), and then this pass has no
    // light data either. The handle keeps the set alive for the duration of the recording.
    const nvrhi::BindingSetHandle lightSet =
        directPass->GetLightSet(frameIndex, rhi::LightSetConsumer::IndirectTrace);

    if (lightSet == nullptr)
    {
        if (!warnedMissingLightSet)
        {
            warnedMissingLightSet = true;
            LogMessage(print, "Warning: RHI: the indirect RT pass got no direct-pass light set (set 6), the trace is skipped");
        }
        return;
    }

    Target &target = targets[frameIndex];

    if (!PrepareFramebufferTarget(target, frameIndex, pFramebuffers, width, height) ||
        !EnsureIndirectFramebufferSet(device, framebufferLayout, target.framebufferTextures,
                                      target.framebufferSet, print))
    {
        return;
    }

    // The per-slot sets 0, 2 and 3, over the primary's layout handles. Their keys are the pointers
    // the host passes, so a re-created AS or a re-created vertex-data buffer is picked up without a
    // second Create.
    if (!PrepareTlasSet(target, pTopLevel) ||
        !PrepareUniformSet(target, pUniformBuffer) ||
        !PrepareVertexDataSet(target, vertexData) ||
        !PrepareMotionSet(target, frameIndex, pFramebuffers, width, height))
    {
        return;
    }

    // The image state contract, spelled out on Render in the header: the engine leaves every
    // framebuffer image in VK_IMAGE_LAYOUT_GENERAL - NVRHI's UnorderedAccess - and this native wrap
    // keeps no state between command lists (RhiTextureSource.h), so every list announces that state
    // for all 17 images before the first use.
    BeginIndirectFramebufferTracking(pCommandList, target.framebufferTextures);

    textureTable->TrackPendingTextures(pCommandList);

    if (!PrepareCubemapSets(pCommandList))
    {
        return;
    }

    const bool halfRes = numBounceRays >= HALF_RES_MIN_BOUNCE_RAYS &&
                         numBounceRays < HALF_RES_MAX_BOUNCE_RAYS;
    const uint32_t giRows = halfRes ? (height + 1u) / 2u : height;

    if (!PrepareGiDispatchState(pCommandList, target, width, giRows))
    {
        return;
    }

    // The fourteen sets, in the layout order the pipeline was built with.
    surfaceStainBinding.EnsureFallbackInitialized(pCommandList);

    nvrhi::ComputeState state;
    state.pipeline = pipeline;
    state.addBindingSet(target.tlasSet);                  // 0
    state.addBindingSet(target.framebufferSet);           // 1
    state.addBindingSet(target.uniformSet);               // 2
    state.addBindingSet(target.vertexDataSet);            // 3
    state.addBindingSet(textureTable->GetTable());        // 4
    state.addBindingSet(blueNoiseSet);                    // 5
    state.addBindingSet(lightSet);                        // 6
    state.addBindingSet(cubemapTable);                    // 7
    state.addBindingSet(renderCubemapSet);                // 8
    state.addBindingSet(giReservoirSet);                  // 9
    state.addBindingSet(target.motionSet);                // 10
    state.addBindingSet(primaryPass->GetRayStatsSet(frameIndex)); // 11
    state.addBindingSet(cloudShadowBinding.GetSet());     // 12
    state.addBindingSet(surfaceStainBinding.GetSet());    // 13

    pCommandList->setComputeState(state);

    const uint32_t groupsX = (width + 7u) / 8u;
    const uint32_t groupsY = (giRows + 3u) / 4u;
    pCommandList->dispatch(groupsX, groupsY, 1u);

    RestoreIndirectFramebufferStates(pCommandList, target.framebufferTextures);
    pCommandList->setTextureState(
        target.motionTexture, nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
}

void RhiRtIndirectPass::ReleaseTargets()
{
    for (Target &target : targets)
    {
        ReleaseTarget(target);
    }
}

void RhiRtIndirectPass::ReleaseFramebufferTarget(Target &target)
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

        if (target.motionSet != nullptr)
        {
            frameContext->Retire(target.motionSet);
        }

        if (target.motionTexture != nullptr)
        {
            frameContext->Retire(target.motionTexture);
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
    target.motionSet = nullptr;
    target.motionTexture = nullptr;

    for (nvrhi::TextureHandle &texture : target.framebufferTextures)
    {
        texture = nullptr;
    }

    std::memset(target.imageHandles, 0, sizeof(target.imageHandles));
    target.width = 0;
    target.height = 0;
}

void RhiRtIndirectPass::ReleaseTarget(Target &target)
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
}

bool RhiRtIndirectPass::PrepareTlasSet(Target &target, nvrhi::rt::IAccelStruct *pTopLevel)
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
        LogMessage(print, "Warning: RHI: failed to create the indirect RT pass TLAS binding set");
        return false;
    }

    target.topLevel = pTopLevel;
    return true;
}

bool RhiRtIndirectPass::PrepareUniformSet(Target &target, nvrhi::IBuffer *pUniformBuffer)
{
    if (target.uniformSet != nullptr && target.uniformBuffer == pUniformBuffer)
    {
        return true;
    }

    // The shader declares set 2 as ConstantBuffer<ShGlobalUniform>; the validation device refuses
    // such a binding on a buffer whose desc lacks isConstantBuffer (validation-device.cpp:1717-1723)
    // and on a volatile one (:1725-1730, which would also become a dynamic-offset binding the static
    // layout item cannot take).
    if (!pUniformBuffer->getDesc().isConstantBuffer || pUniformBuffer->getDesc().isVolatile)
    {
        if (!warnedBadUniform)
        {
            warnedBadUniform = true;
            LogMessage(print, "Warning: RHI: the indirect RT pass needs the global uniform as a static constant-buffer wrap");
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
        LogMessage(print, "Warning: RHI: failed to create the indirect RT pass uniform binding set");
        return false;
    }

    target.uniformBuffer = pUniformBuffer;
    return true;
}

bool RhiRtIndirectPass::PrepareVertexDataSet(Target &target, const RhiRtPrimaryPass::VertexData &vertexData)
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
                LogMessage(print, "Warning: RHI: the indirect RT pass vertex-data buffers need a non-zero structStride");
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
        LogMessage(print, "Warning: RHI: failed to create the indirect RT pass vertex-data binding set");
        return false;
    }

    for (uint32_t i = 0; i < VERTEX_DATA_BUFFER_COUNT; i++)
    {
        target.vertexBuffers[i] = buffers[i];
    }

    return true;
}

bool RhiRtIndirectPass::PrepareBlueNoiseSet(nvrhi::ICommandList *pCommandList)
{
    if (blueNoiseTexture == nullptr)
    {
        if (!warnedMissingBlueNoise)
        {
            warnedMissingBlueNoise = true;
            LogMessage(print, "Warning: RHI: the indirect RT pass got no blue-noise texture (set 5), the trace is skipped");
        }
        return false;
    }

    // The texture is static, so the one-item set is built once per wrap; only a coordinator that
    // replaced the wrap makes the pointer differ. The replaced set goes through the retire queue, so
    // a list that is still executing keeps its descriptors alive.
    if (blueNoiseSet == nullptr || blueNoiseSetTexture != blueNoiseTexture.Get())
    {
        if (blueNoiseSet != nullptr)
        {
            frameContext->Retire(blueNoiseSet);
        }
        blueNoiseSet = nullptr;
        blueNoiseSetTexture = nullptr;

        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(BINDING_BLUE_NOISE, blueNoiseTexture));

        blueNoiseSet = device->createBindingSet(setDesc, blueNoiseLayout);

        if (blueNoiseSet == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the indirect RT pass blue-noise binding set");
            return false;
        }

        blueNoiseSetTexture = blueNoiseTexture.Get();
    }

    // The first-use state contract of a foreign wrap (RhiTextureSource.h): the tracker starts the
    // texture at Common on the first list that touches it, and a Common -> NonPixelShaderResource
    // transition lowers to Undefined -> ShaderReadOnlyOptimal, which may discard the image. The
    // announcement names the true state, which is also what the Texture_SRV item of this
    // Compute-visibility layout requires (state-tracking.cpp:455-464 maps it to
    // NonPixelShaderResource because no pixel stage is visible): the binding therefore issues no
    // transition at all, on this or any later list, and the image stays in the layout the engine's
    // upload left it in (SHADER_READ_ONLY_OPTIMAL, BlueNoise.cpp:124-165).
    pCommandList->beginTrackingTextureState(blueNoiseTexture, nvrhi::AllSubresources,
                                            nvrhi::ResourceStates::NonPixelShaderResource);

    return true;
}

bool RhiRtIndirectPass::PrepareRenderCubemapSet()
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
        LogMessage(print, "Warning: RHI: failed to create the indirect RT pass render-cubemap binding set");
        return false;
    }

    renderCubemapSetTexture = renderCubemapTexture.Get();
    renderCubemapEnvSetTexture = renderCubemapEnvTexture.Get();
    renderCubemapSetSampler = renderCubemapSampler.Get();
    return true;
}

bool RhiRtIndirectPass::PrepareCubemapSets(nvrhi::ICommandList *pCommandList)
{
    if (!created || pCommandList == nullptr || !PrepareRenderCubemapSet())
    {
        return false;
    }

    if (!dummyCubemapCleared && dummyCubemapTexture != nullptr)
    {
        pCommandList->clearTextureFloat(dummyCubemapTexture, nvrhi::AllSubresources,
                                        nvrhi::Color(0.f, 0.f, 0.f, 1.f));
        dummyCubemapCleared = true;
    }

    return cubemapTable != nullptr && renderCubemapSet != nullptr;
}

bool RhiRtIndirectPass::CreateRtPipeline()
{
    nvrhi::ComputePipelineDesc desc;
    desc.CS = specializedRaygenShader;
    desc.bindingLayouts.push_back(primaryPass->GetTlasLayout());       // 0
    desc.bindingLayouts.push_back(framebufferLayout);                  // 1
    desc.bindingLayouts.push_back(primaryPass->GetUniformLayout());    // 2
    desc.bindingLayouts.push_back(primaryPass->GetVertexDataLayout()); // 3
    desc.bindingLayouts.push_back(textureTable->GetLayout());          // 4
    desc.bindingLayouts.push_back(blueNoiseLayout);                    // 5
    desc.bindingLayouts.push_back(directPass->GetLightLayout(rhi::LightSetConsumer::IndirectTrace)); // 6
    desc.bindingLayouts.push_back(cubemapLayout);                      // 7
    desc.bindingLayouts.push_back(renderCubemapLayout);                // 8
    desc.bindingLayouts.push_back(giReservoirLayout);                  // 9
    desc.bindingLayouts.push_back(giMotionLayout);                     // 10
    desc.bindingLayouts.push_back(primaryPass->GetRayStatsLayout());   // 11
    desc.bindingLayouts.push_back(cloudShadowBinding.GetLayout());     // 12
    desc.bindingLayouts.push_back(surfaceStainBinding.GetLayout());    // 13

    pipeline = rhi::createComputePipeline(device, desc, "RhiRtIndirectPass indirect lighting");
    if (pipeline == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the indirect RT pass compute pipeline");
        return false;
    }
    return true;
}

bool RhiRtIndirectPass::LoadShader(const char *pFileName, nvrhi::ShaderType type, nvrhi::ShaderHandle &result)
{
    const std::string path = shaderFolderPath + pFileName;

    // The helper stays silent about a missing or unreadable blob, so that this class keeps its own
    // warning and its 'created == false' path (RhiPipeline.h).
    result = rhi::loadShader(device, path, type, pFileName);
    if (result == nullptr)
    {
        LogMessage(print, "Warning: RHI: cannot load the indirect RT pass shader \"" + path + "\"");
        return false;
    }

    return true;
}
