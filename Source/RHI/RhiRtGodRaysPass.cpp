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

#include "RhiRtGodRaysPass.h"

#include "RhiFrameContext.h"
#include "RhiPipeline.h"
#include "RhiResources.h"
#include "RhiTextureSource.h"

#include "../Framebuffers.h"
#include "../Generated/ShaderCommonC.h"
#include "../Generated/ShaderCommonCFramebuf.h"
#include "../Utils.h"

#include <algorithm>
#include <cstring>
#include <initializer_list>
#include <string>

using namespace qray;

namespace
{

// The two engine blobs, by the file names the shader build writes into the folder the host passes in
// (ShaderManager.cpp:41-49) - the same names the legacy `GodRays` pipelines load. The trace runs at
// half resolution, the filter at full resolution.
const char *const TRACE_SHADER_FILE_NAME = "CmGodRays.comp.spv";
const char *const FILTER_SHADER_FILE_NAME = "CmGodRaysFilter.comp.spv";
const char *const ACCUM_SHADER_FILE_NAME = "CmLightShaftAccum.comp.spv";
const char *const BLUR_SHADER_FILE_NAME = "CmLightShaftBlur.comp.spv";

// The engine's framebuffer binding block: the storage images sit at raw binding = image index, the
// sampled views at raw binding = 124 + image index (Generated/ShaderCommonCFramebuf.cpp's
// ShFramebuffers_Bindings / ShFramebuffers_Sampled_Bindings, ShaderCommonC.h:31-32-style offsets).
// An item's NVRHI slot is `raw - offset`.
constexpr uint32_t FRAMEBUFFER_UAV_OFFSET = 0;
constexpr uint32_t FRAMEBUFFER_SRV_OFFSET = ShFramebuffers_Count;

// The engine images of the module, in the module's own slot order (RhiRtGodRaysPass::ImageSlot).
// 63/64 are the god-rays pair, 9/19/23/26/81 are the checkerboard-stored surface data the trace
// reads, and 89 is the primary's `storeQ2GBuffer` output (`RaygenPrimary.hlsli:207`; the reflection
// pass's segment length is its .w).
constexpr uint32_t GOD_RAYS_IMAGE_COUNT = RhiRtGodRaysPass::IMAGE_COUNT;
constexpr FramebufferImageIndex GOD_RAYS_IMAGES[GOD_RAYS_IMAGE_COUNT] =
{
    FB_IMAGE_INDEX_GOD_RAYS,                    // 63
    FB_IMAGE_INDEX_GOD_RAYS_FILTERED,           // 64
    FB_IMAGE_INDEX_DEPTH_WORLD,                 // 9
    FB_IMAGE_INDEX_SURFACE_POSITION,            // 19
    FB_IMAGE_INDEX_VIEW_DIRECTION,              // 23
    FB_IMAGE_INDEX_THROUGHPUT,                  // 26
    FB_IMAGE_INDEX_Q2_VIEW_DEPTH,               // 81
    FB_IMAGE_INDEX_Q2_GOD_RAYS_THROUGHPUT_DIST, // 89
    FB_IMAGE_INDEX_DEPTH_WORLD_PREV,            // 10
    FB_IMAGE_INDEX_NORMAL,                      // 3
    FB_IMAGE_INDEX_NORMAL_PREV,                 // 4
    FB_IMAGE_INDEX_MOTION,                      // 13
};
static_assert(GOD_RAYS_IMAGE_COUNT == 12, "RhiRtGodRaysPass::Target is sized by IMAGE_COUNT");

// One item of a framebuffer set: the image slot of the module's table and the binding kind. The
// tables below are the exact measured footprints of the two blobs; the raw bindings they produce
// are stated per entry.
struct GodRaysFramebufferBinding
{
    uint32_t imageSlot;
    bool isUAV;
};

// CmGodRays set 2 (measured: `framebufGodRays` UAV at raw 63, then the sampled views at raw 133,
// 143, 147, 150, 205 and 213), which is seven items: the UAV of 63 and the SRVs of 9/19/23/26/81/89.
constexpr uint32_t TRACE_FRAMEBUFFER_BINDING_COUNT = 7;
constexpr GodRaysFramebufferBinding TRACE_FRAMEBUFFER_BINDINGS[TRACE_FRAMEBUFFER_BINDING_COUNT] =
{
    { RhiRtGodRaysPass::IMAGE_GOD_RAYS,                    true  }, // raw 63  framebufGodRays (UAV)
    { RhiRtGodRaysPass::IMAGE_DEPTH_WORLD,                 false }, // raw 133 framebufDepthWorld_Sampled
    { RhiRtGodRaysPass::IMAGE_SURFACE_POSITION,            false }, // raw 143 framebufSurfacePosition_Sampled
    { RhiRtGodRaysPass::IMAGE_VIEW_DIRECTION,              false }, // raw 147 framebufViewDirection_Sampled
    { RhiRtGodRaysPass::IMAGE_THROUGHPUT,                  false }, // raw 150 framebufThroughput_Sampled
    { RhiRtGodRaysPass::IMAGE_Q2_VIEW_DEPTH,               false }, // raw 205 framebufQ2ViewDepth_Sampled
    { RhiRtGodRaysPass::IMAGE_Q2_GODRAYS_THROUGHPUT_DIST,  false }, // raw 213 framebufQ2GodRaysThroughputDist_Sampled
};

// CmGodRaysFilter set 2 (measured: `framebufGodRaysFiltered` UAV at raw 64 and the sampled views at
// raw 187 (= 124 + 63) and 205 (= 124 + 81)).
constexpr uint32_t FILTER_FRAMEBUFFER_BINDING_COUNT = 4;
constexpr GodRaysFramebufferBinding FILTER_FRAMEBUFFER_BINDINGS[FILTER_FRAMEBUFFER_BINDING_COUNT] =
{
    { RhiRtGodRaysPass::IMAGE_GOD_RAYS_FILTERED, true  }, // raw 64  framebufGodRaysFiltered (UAV)
    { RhiRtGodRaysPass::IMAGE_GOD_RAYS,          false }, // raw 187 framebufGodRays_Sampled
    { RhiRtGodRaysPass::IMAGE_Q2_VIEW_DEPTH,     false }, // raw 205 framebufQ2ViewDepth_Sampled
    { RhiRtGodRaysPass::IMAGE_SURFACE_POSITION,  false }, // raw 143 framebufSurfacePosition_Sampled
};

constexpr uint32_t ACCUM_FRAMEBUFFER_BINDING_COUNT = 7;
constexpr GodRaysFramebufferBinding ACCUM_FRAMEBUFFER_BINDINGS[ACCUM_FRAMEBUFFER_BINDING_COUNT] =
{
    { RhiRtGodRaysPass::IMAGE_DEPTH_WORLD,      false },
    { RhiRtGodRaysPass::IMAGE_SURFACE_POSITION, false },
    { RhiRtGodRaysPass::IMAGE_NORMAL,           false },
    { RhiRtGodRaysPass::IMAGE_NORMAL_PREV,      false },
    { RhiRtGodRaysPass::IMAGE_DEPTH_WORLD_PREV, false },
    { RhiRtGodRaysPass::IMAGE_MOTION,           false },
    { RhiRtGodRaysPass::IMAGE_Q2_VIEW_DEPTH,    false },
};

constexpr uint32_t BLUR_FRAMEBUFFER_BINDING_COUNT = 1;
constexpr GodRaysFramebufferBinding BLUR_FRAMEBUFFER_BINDINGS[BLUR_FRAMEBUFFER_BINDING_COUNT] =
{
    { RhiRtGodRaysPass::IMAGE_Q2_VIEW_DEPTH,    false },
};

// The images whose last use in an entry point is a sampled read: the trace reads 9/19/23/26/81/89
// and the filter reads 63 (image 81 again), so every entry point that binds them moves all of them
// back to UnorderedAccess before returning (on the deferred path 63's requirement is a same-state
// one: trace(0)'s own write is its last use there). 64's last use is the filter's write, so it ends
// in UnorderedAccess already.
constexpr uint32_t GOD_RAYS_RESTORE_IMAGE_COUNT = 11;
constexpr uint32_t GOD_RAYS_RESTORE_IMAGES[GOD_RAYS_RESTORE_IMAGE_COUNT] =
{
    RhiRtGodRaysPass::IMAGE_GOD_RAYS,
    RhiRtGodRaysPass::IMAGE_DEPTH_WORLD,
    RhiRtGodRaysPass::IMAGE_SURFACE_POSITION,
    RhiRtGodRaysPass::IMAGE_VIEW_DIRECTION,
    RhiRtGodRaysPass::IMAGE_THROUGHPUT,
    RhiRtGodRaysPass::IMAGE_Q2_VIEW_DEPTH,
    RhiRtGodRaysPass::IMAGE_Q2_GODRAYS_THROUGHPUT_DIST,
    RhiRtGodRaysPass::IMAGE_DEPTH_WORLD_PREV,
    RhiRtGodRaysPass::IMAGE_NORMAL,
    RhiRtGodRaysPass::IMAGE_NORMAL_PREV,
    RhiRtGodRaysPass::IMAGE_MOTION,
};

// The shape the shader's `blueNoiseTextures.Load(int4(x, y, layer, 0))` needs (Random.hlsli:257-266):
// 128x128 with at least 128 layers, exactly the indirect pass's set-5 contract.
constexpr uint32_t BLUE_NOISE_EXTENT = BLUE_NOISE_TEXTURE_SIZE;
constexpr uint32_t BLUE_NOISE_LAYER_COUNT = BLUE_NOISE_TEXTURE_COUNT;

uint32_t GetFramebufferUavSlot(FramebufferImageIndex image)
{
    return ShFramebuffers_Bindings[image] - FRAMEBUFFER_UAV_OFFSET;
}

uint32_t GetFramebufferSrvSlot(FramebufferImageIndex image)
{
    return ShFramebuffers_Sampled_Bindings[image] - FRAMEBUFFER_SRV_OFFSET;
}

// The extent the engine gives one module image at the passed resolution
// (`Framebuffers::GetFramebufSize`): 63 is FORCE_SIZE_1_2, everything else is render-sized.
VkExtent2D GetGodRaysImageExtent(const Framebuffers *pFramebuffers,
                                 uint32_t imageSlot,
                                 uint32_t width,
                                 uint32_t height)
{
    if (pFramebuffers != nullptr && pFramebuffers->IsLazyStubImage(GOD_RAYS_IMAGES[imageSlot]))
    {
        return { 1u, 1u };
    }

    if (imageSlot == RhiRtGodRaysPass::IMAGE_GOD_RAYS)
    {
        return { std::max(1u, (width + 1) / 2), std::max(1u, (height + 1) / 2) };
    }

    return { width, height };
}

// The exact set-2 layout of one pass: Compute visibility (the blobs are compute shaders), one item
// per declared raw binding, the framebuffer block's offsets. The engine's own set-2 layout is not
// reused because it exists only in the engine's Vulkan descriptor world and would carry the wrong
// stage flags for a compute pipeline.
nvrhi::BindingLayoutHandle CreateFramebufferLayout(nvrhi::IDevice *device,
                                                   const GodRaysFramebufferBinding *pBindings,
                                                   uint32_t count)
{
    if (device == nullptr)
    {
        return nullptr;
    }

    nvrhi::BindingLayoutDesc desc;
    desc.visibility = nvrhi::ShaderType::Compute;
    desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                               .setShaderResourceOffset(FRAMEBUFFER_SRV_OFFSET)
                               .setUnorderedAccessViewOffset(FRAMEBUFFER_UAV_OFFSET));

    for (uint32_t i = 0; i < count; i++)
    {
        const FramebufferImageIndex image = GOD_RAYS_IMAGES[pBindings[i].imageSlot];

        desc.addItem(pBindings[i].isUAV
                         ? nvrhi::BindingLayoutItem::Texture_UAV(GetFramebufferUavSlot(image))
                         : nvrhi::BindingLayoutItem::Texture_SRV(GetFramebufferSrvSlot(image)));
    }

    return device->createBindingLayout(desc);
}

// The set over one exact layout: one item per table entry, filled with the slot's wrap of that
// image. Returns null when an entry cannot be filled, which the Render-time wrap success and the
// exact tables make unreachable for a prepared target.
nvrhi::BindingSetHandle CreateFramebufferSet(nvrhi::IDevice *device,
                                            const nvrhi::TextureHandle *pTextures,
                                            const GodRaysFramebufferBinding *pBindings,
                                            uint32_t count,
                                            nvrhi::IBindingLayout *pLayout)
{
    if (device == nullptr || pLayout == nullptr)
    {
        return nullptr;
    }

    nvrhi::BindingSetDesc setDesc;

    for (uint32_t i = 0; i < count; i++)
    {
        nvrhi::ITexture *texture = pTextures[pBindings[i].imageSlot].Get();
        if (texture == nullptr)
        {
            return nullptr;
        }

        const FramebufferImageIndex image = GOD_RAYS_IMAGES[pBindings[i].imageSlot];

        setDesc.addItem(pBindings[i].isUAV
                            ? nvrhi::BindingSetItem::Texture_UAV(GetFramebufferUavSlot(image), texture)
                            : nvrhi::BindingSetItem::Texture_SRV(GetFramebufferSrvSlot(image), texture));
    }

    return device->createBindingSet(setDesc, pLayout);
}

void LogMessage(const RhiRtGodRaysPass::PrintFunction &print, const std::string &message)
{
    if (print != nullptr)
    {
        print(message.c_str());
    }
}

struct LightShaftVolumeBindings
{
    nvrhi::ITexture *texture = nullptr;
    nvrhi::ITexture *injection = nullptr;
    nvrhi::ISampler *sampler = nullptr;
    nvrhi::ITexture *noise3D = nullptr;
    nvrhi::ISampler *noiseSamp = nullptr;
    nvrhi::ITexture *occluderDepth = nullptr;
    uint64_t occluderDepthHandle = 0;
    nvrhi::ITexture *depthBounds = nullptr;

    bool operator==(const LightShaftVolumeBindings &other) const = default;

    bool Complete() const
    {
        return texture != nullptr && injection != nullptr && sampler != nullptr &&
               noise3D != nullptr && noiseSamp != nullptr &&
               occluderDepth != nullptr && depthBounds != nullptr;
    }
};

template <typename T>
T *PickOrFallback(T *primary, T *fallback)
{
    return primary != nullptr ? primary : fallback;
}

void EnsureVolumeFallbacksCleared(nvrhi::ICommandList *pCommandList,
                                  const LightShaftVolumeBindings &b,
                                  nvrhi::ITexture *volumeFallback,
                                  bool &volumeFallbackCleared,
                                  nvrhi::ITexture *noiseFallback,
                                  bool &noiseFallbackCleared)
{
    if ((b.texture == volumeFallback || b.injection == volumeFallback) && !volumeFallbackCleared)
    {
        pCommandList->clearTextureFloat(volumeFallback, nvrhi::AllSubresources,
                                        nvrhi::Color(0.f, 0.f, 0.f, 0.f));
        pCommandList->setTextureState(volumeFallback, nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::NonPixelShaderResource);
        volumeFallbackCleared = true;
    }

    if (b.noise3D == noiseFallback && !noiseFallbackCleared)
    {
        const uint8_t midNoise[4] = { 128, 128, 128, 128 };
        pCommandList->writeTexture(noiseFallback, 0, 0, midNoise, 4, 4);
        pCommandList->setTextureState(noiseFallback, nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::NonPixelShaderResource);
        noiseFallbackCleared = true;
    }
}

void EnsureDepthBoundsFallbackCleared(nvrhi::ICommandList *pCommandList,
                                       const LightShaftVolumeBindings &b,
                                       nvrhi::ITexture *depthBoundsFallback,
                                       bool &depthBoundsFallbackCleared)
{
    if (b.depthBounds == depthBoundsFallback && !depthBoundsFallbackCleared)
    {
        const float defaultBounds[2] = { 0.0f, 1e6f };
        pCommandList->writeTexture(depthBoundsFallback, 0, 0, defaultBounds, sizeof(defaultBounds),
                                   sizeof(defaultBounds));
        pCommandList->setTextureState(depthBoundsFallback, nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::NonPixelShaderResource);
        depthBoundsFallbackCleared = true;
    }
}

}

RhiRtGodRaysPass::RhiRtGodRaysPass() = default;

RhiRtGodRaysPass::~RhiRtGodRaysPass()
{
    if (device != nullptr)
    {
        // The wraps reference engine images and the sets reference the device's resources; the host
        // destroys the pass while it can still idle the device (VulkanDevice does that before the
        // skeleton as well), so nothing has to go through a retire queue here.
        device->waitForIdle();
    }

    for (Target &target : targets)
    {
        target.traceFramebufferSet = nullptr;
        target.filterFramebufferSet = nullptr;
        target.accumFramebufferSet = nullptr;
        target.blurFramebufferSet = nullptr;

        for (nvrhi::TextureHandle &texture : target.engineTextures)
        {
            texture = nullptr;
        }

        target.idleFilteredTexture = nullptr;
        target.idleFilteredHandle = 0;
        target.idleFilteredWidth = 0;
        target.idleFilteredHeight = 0;
        target.idleFilteredCleared = false;
        target.uniformSet = nullptr;
        target.uniformBuffer = nullptr;
        target.lightShaftVolumeTexture = nullptr;
        target.lightShaftInjectionTexture = nullptr;
        target.lightShaftVolumeSampler = nullptr;
        target.smokeNoiseTexture = nullptr;
        target.smokeNoiseSampler = nullptr;
        target.lightShaftDepthBoundsTexture = nullptr;
        target.occluderDepthTexture = nullptr;
        target.occluderDepthHandle = 0;
        std::memset(target.imageHandles, 0, sizeof(target.imageHandles));
        target.width = 0;
        target.height = 0;
    }

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        paramsSets[i] = nullptr;
        paramsBuffers[i] = nullptr;
    }

    emptySet = nullptr;
    shadowSet = nullptr;
    shadowMapSampler = nullptr;
    shadowMapTexture = nullptr;
    blueNoiseSet = nullptr;
    blueNoiseTexture = nullptr;
    filterPipeline = nullptr;
    tracePipeline = nullptr;
    emptyLayout = nullptr;
    pushConstantLayout = nullptr;
    blueNoiseLayout = nullptr;
    lightShaftVolumeLayout = nullptr;
    lightShaftHistoryLayout = nullptr;
    lightShaftHistorySampler = nullptr;
    lightShaftPlaceholderTextures[0] = nullptr;
    lightShaftPlaceholderTextures[1] = nullptr;
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        lightShaftHistoryTextures[i] = nullptr;
        lightShaftBlurTextures[i] = nullptr;
        lightShaftHistorySets[i] = nullptr;
        lightShaftBlurSets[i] = nullptr;
        lightShaftBlurVSets[i] = nullptr;
        lightShaftFilterSets[i] = nullptr;
        lightShaftFilterHalfSets[i] = nullptr;
        occluderDepthTextures[i] = nullptr;
        lightShaftBlurFilterOccluderTextures[i] = nullptr;
        lightShaftBlurFilterOccluderHandles[i] = 0;
    }
    lightShaftHistoryWidth = 0;
    lightShaftHistoryHeight = 0;
    lightShaftInactiveFrames = 0;
    lightShaftHistoryIsPlaceholder = false;
    lightShaftHistoryCleared = false;
    occluderDepthFallback = nullptr;
    occluderDepthFallbackCleared = false;
    lightShaftVolumeFallback = nullptr;
    lightShaftVolumeFallbackSampler = nullptr;
    lightShaftDepthBoundsFallback = nullptr;
    lightShaftDepthBoundsFallbackCleared = false;
    lightShaftVolumeTexture = nullptr;
    lightShaftInjectionTexture = nullptr;
    lightShaftVolumeSampler = nullptr;
    lightShaftDepthBoundsTexture = nullptr;
    smokeNoiseFallback = nullptr;
    smokeNoiseFallbackSampler = nullptr;
    smokeNoiseTexture = nullptr;
    smokeNoiseSampler = nullptr;
    uniformLayout = nullptr;
    filterFramebufferLayout = nullptr;
    accumFramebufferLayout = nullptr;
    blurFramebufferLayout = nullptr;
    traceFramebufferLayout = nullptr;
    lightShaftFilterLayout = nullptr;
    lightShaftBlurLayout = nullptr;
    paramsLayout = nullptr;
    shadowLayout = nullptr;
    filterShader = nullptr;
    traceShader = nullptr;
    accumShader = nullptr;
    blurShader = nullptr;
    filterPipeline = nullptr;
    tracePipeline = nullptr;
    accumPipeline = nullptr;
    blurPipeline = nullptr;
}

bool RhiRtGodRaysPass::Create(nvrhi::IDevice *pDevice,
                              rhi::RhiFrameContext *pFrameContext,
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

    if (device == nullptr)
    {
        LogMessage(print, "Warning: RHI: the god-rays pass needs an RHI device");
        return false;
    }

    if (frameContext == nullptr || !frameContext->IsCreated())
    {
        LogMessage(print, "Warning: RHI: the god-rays pass needs the frame context of the RHI layer");
        return false;
    }

    if (!LoadShader(TRACE_SHADER_FILE_NAME, nvrhi::ShaderType::Compute, traceShader) ||
        !LoadShader(FILTER_SHADER_FILE_NAME, nvrhi::ShaderType::Compute, filterShader))
    {
        return false;
    }

    // Set 0: the shadow map's `Texture2D<float4>` at raw binding 0 and its sampler at raw binding 1.
    // A sampler offset of 0 keeps an item's slot equal to the raw binding.
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setShaderResourceOffset(0)
                                   .setSamplerOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(0));
        desc.addItem(nvrhi::BindingLayoutItem::Sampler(1));

        shadowLayout = device->createBindingLayout(desc);
    }

    // Set 1: the `StructuredBuffer<GodRaysParams_BT>` at raw binding 0.
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setShaderResourceOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0));

        paramsLayout = device->createBindingLayout(desc);
    }

    // The two set-2 layouts, one per blob (7 and 3 items, the tables above).
    traceFramebufferLayout = CreateFramebufferLayout(
        device, TRACE_FRAMEBUFFER_BINDINGS, TRACE_FRAMEBUFFER_BINDING_COUNT);
    filterFramebufferLayout = CreateFramebufferLayout(
        device, FILTER_FRAMEBUFFER_BINDINGS, FILTER_FRAMEBUFFER_BINDING_COUNT);

    // Set 3: the engine's global uniform at raw binding 0
    // (ShaderCommonHLSL.hlsli:22 spells it with BINDING_GLOBAL_UNIFORM and DESC_SET_GLOBAL_UNIFORM).
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setConstantBufferOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(BINDING_GLOBAL_UNIFORM));

        uniformLayout = device->createBindingLayout(desc);
    }

    // Set 4: the blue-noise `Texture2DArray<float4>` at raw binding 0, no sampler.
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setShaderResourceOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(BINDING_BLUE_NOISE));

        blueNoiseLayout = device->createBindingLayout(desc);
    }

    // The trace's push constant. The pinned backend skips a PushConstants item when it builds the
    // Vulkan descriptor set layout and takes the pipeline's single VkPushConstantRange from it
    // (vulkan-resource-bindings.cpp:90-94, :1110-1140), so the layout creates an empty descriptor
    // set layout and no set is bound for it - the same shape RhiRtComposePass uses for its
    // push-constant iterations.
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.addItem(nvrhi::BindingLayoutItem::PushConstants(0, GOD_RAYS_PUSH_SIZE));

        pushConstantLayout = device->createBindingLayout(desc);
    }

    // The filter's blob declares its framebuffer and uniform bindings in engine sets 2 and 3, so
    // its pipeline layout needs two leading positions. The legacy bound all five engine sets; this
    // module fills the two holes with the module's one empty layout, the same object twice.
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;

        emptyLayout = device->createBindingLayout(desc);
    }

    if (shadowLayout == nullptr || paramsLayout == nullptr || traceFramebufferLayout == nullptr ||
        filterFramebufferLayout == nullptr || uniformLayout == nullptr || blueNoiseLayout == nullptr ||
        pushConstantLayout == nullptr || emptyLayout == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create a god-rays pass binding layout");
        return false;
    }

    if (!CreateLightShaftLayoutsAndFallback() || !CreateTraceAndFilterPipelines() || !CreateLightShaftPipelines())
    {
        return false;
    }

    // The one empty set the filter binds at its placeholder position.
    emptySet = device->createBindingSet(nvrhi::BindingSetDesc(), emptyLayout);
    if (emptySet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the god-rays pass empty binding set");
        return false;
    }

    if (!CreateParamsBuffers())
    {
        return false;
    }

    created = true;
    return true;
}

bool RhiRtGodRaysPass::CreateTraceAndFilterPipelines()
{
    // The trace pipeline, in the engine's set order: 0 shadow, 1 params, 2 framebuffers, 3 uniform,
    // 4 blue noise, 5 the cloud-shadow set, 6 the light-shaft volume, 7 the shaft history. The list
    // order is also the shader's set numbering.
    {
        if (!cloudShadowBinding.Create(device, frameContext, nvrhi::ShaderType::Compute, GOD_RAYS_PUSH_SIZE))
        {
            return false;
        }
        nvrhi::ComputePipelineDesc desc;
        desc.setComputeShader(traceShader);
        desc.addBindingLayout(shadowLayout);
        desc.addBindingLayout(paramsLayout);
        desc.addBindingLayout(traceFramebufferLayout);
        desc.addBindingLayout(uniformLayout);
        desc.addBindingLayout(blueNoiseLayout);
        desc.addBindingLayout(cloudShadowBinding.GetLayout());

        tracePipeline = rhi::createComputePipeline(device, desc, "RhiRtGodRaysPass trace");
    }

    // The filter pipeline: the leading placeholder position (engine set 0, which the blob does not
    // use), params at 1, the framebuffer set at 2, the uniform at 3 and the full-resolution shaft
    // scatter at 4.
    {
        nvrhi::ComputePipelineDesc desc;
        desc.setComputeShader(filterShader);
        desc.addBindingLayout(emptyLayout);
        desc.addBindingLayout(paramsLayout);
        desc.addBindingLayout(filterFramebufferLayout);
        desc.addBindingLayout(uniformLayout);
        desc.addBindingLayout(lightShaftFilterLayout);

        filterPipeline = rhi::createComputePipeline(device, desc, "RhiRtGodRaysPass filter");
    }

    if (tracePipeline == nullptr || filterPipeline == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create a god-rays pass compute pipeline");
        return false;
    }

    return true;
}

bool RhiRtGodRaysPass::CreateLightShaftPipelines()
{
    if (!LoadShader(ACCUM_SHADER_FILE_NAME, nvrhi::ShaderType::Compute, accumShader))
    {
        return false;
    }

    nvrhi::ComputePipelineDesc desc;
    desc.setComputeShader(accumShader);
    desc.addBindingLayout(lightShaftVolumeLayout);
    desc.addBindingLayout(lightShaftHistoryLayout);
    desc.addBindingLayout(accumFramebufferLayout);
    desc.addBindingLayout(uniformLayout);
    desc.addBindingLayout(blueNoiseLayout);
    desc.addBindingLayout(paramsLayout);

    accumPipeline = rhi::createComputePipeline(device, desc, "RhiRtGodRaysPass light-shaft accumulation");
    if (accumPipeline == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the light-shaft accumulation pipeline");
        return false;
    }

    return CreateLightShaftBlurResources();
}

bool RhiRtGodRaysPass::CreateLightShaftLayoutsAndFallback()
{
    accumFramebufferLayout = CreateFramebufferLayout(
        device, ACCUM_FRAMEBUFFER_BINDINGS, ACCUM_FRAMEBUFFER_BINDING_COUNT);

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setShaderResourceOffset(0)
                                   .setSamplerOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(0));
        desc.addItem(nvrhi::BindingLayoutItem::Sampler(1));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(2));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(3));
        desc.addItem(nvrhi::BindingLayoutItem::Sampler(4));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(5));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(6));
        lightShaftVolumeLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setShaderResourceOffset(0)
                                   .setUnorderedAccessViewOffset(0)
                                   .setSamplerOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(1));
        desc.addItem(nvrhi::BindingLayoutItem::Sampler(2));
        lightShaftHistoryLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setShaderResourceOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(1));
        lightShaftFilterLayout = device->createBindingLayout(desc);
    }

    if (accumFramebufferLayout == nullptr || lightShaftVolumeLayout == nullptr ||
        lightShaftHistoryLayout == nullptr || lightShaftFilterLayout == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create a god-rays light-shaft layout");
        return false;
    }

    return CreateLightShaftFallbackTextures();
}

bool RhiRtGodRaysPass::CreateLightShaftFallbackTextures()
{
    nvrhi::TextureDesc desc;
    desc.dimension = nvrhi::TextureDimension::Texture3D;
    desc.format = nvrhi::Format::RGBA16_FLOAT;
    desc.width = 1;
    desc.height = 1;
    desc.depth = 1;
    desc.mipLevels = 1;
    desc.isUAV = true;
    desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    desc.keepInitialState = true;
    lightShaftVolumeFallback = rhi::createTexture(device, desc, "RhiRtGodRaysPass light-shaft volume fallback");

    const nvrhi::SamplerDesc clampLinearDesc = nvrhi::SamplerDesc()
                                                   .setMinFilter(true)
                                                   .setMagFilter(true)
                                                   .setMipFilter(true)
                                                   .setAllAddressModes(nvrhi::SamplerAddressMode::Clamp);
    lightShaftVolumeFallbackSampler = rhi::createSampler(device, clampLinearDesc, "RhiRtGodRaysPass light-shaft volume sampler");
    lightShaftHistorySampler = rhi::createSampler(device, clampLinearDesc, "RhiRtGodRaysPass light-shaft history sampler");

    nvrhi::TextureDesc smokeNoiseDesc;
    smokeNoiseDesc.dimension = nvrhi::TextureDimension::Texture3D;
    smokeNoiseDesc.format = nvrhi::Format::RGBA8_UNORM;
    smokeNoiseDesc.width = 1;
    smokeNoiseDesc.height = 1;
    smokeNoiseDesc.depth = 1;
    smokeNoiseDesc.mipLevels = 1;
    smokeNoiseDesc.isShaderResource = true;
    smokeNoiseDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    smokeNoiseDesc.keepInitialState = true;
    smokeNoiseFallback = rhi::createTexture(device, smokeNoiseDesc, "RhiRtGodRaysPass smoke noise fallback");

    const nvrhi::SamplerDesc repeatLinearDesc = nvrhi::SamplerDesc()
                                                    .setMinFilter(true)
                                                    .setMagFilter(true)
                                                    .setMipFilter(false)
                                                    .setAllAddressModes(nvrhi::SamplerAddressMode::Repeat);
    smokeNoiseFallbackSampler = rhi::createSampler(device, repeatLinearDesc, "RhiRtGodRaysPass smoke noise sampler");

    nvrhi::TextureDesc occDesc;
    occDesc.dimension = nvrhi::TextureDimension::Texture2D;
    occDesc.format = nvrhi::Format::R32_FLOAT;
    occDesc.width = 1;
    occDesc.height = 1;
    occDesc.mipLevels = 1;
    occDesc.isShaderResource = true;
    occDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    occDesc.keepInitialState = true;
    occluderDepthFallback = rhi::createTexture(device, occDesc, "RhiRtGodRaysPass occluderDepth fallback");

    nvrhi::TextureDesc boundsDesc = occDesc;
    boundsDesc.format = nvrhi::Format::RG32_FLOAT;
    lightShaftDepthBoundsFallback = rhi::createTexture(device, boundsDesc, "RhiRtGodRaysPass depth bounds fallback");

    nvrhi::TextureDesc placeholderDesc;
    placeholderDesc.dimension = nvrhi::TextureDimension::Texture2D;
    placeholderDesc.format = nvrhi::Format::RGBA16_FLOAT;
    placeholderDesc.width = 1;
    placeholderDesc.height = 1;
    placeholderDesc.mipLevels = 1;
    placeholderDesc.isShaderResource = true;
    placeholderDesc.isUAV = true;
    placeholderDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    placeholderDesc.keepInitialState = true;
    lightShaftPlaceholderTextures[0] =
        rhi::createTexture(device, placeholderDesc, "RhiRtGodRaysPass light-shaft placeholder 0");
    lightShaftPlaceholderTextures[1] =
        rhi::createTexture(device, placeholderDesc, "RhiRtGodRaysPass light-shaft placeholder 1");

    const void *const required[] = {
        lightShaftVolumeFallback.Get(), lightShaftVolumeFallbackSampler.Get(),
        lightShaftHistorySampler.Get(), smokeNoiseFallback.Get(),
        smokeNoiseFallbackSampler.Get(), occluderDepthFallback.Get(),
        lightShaftDepthBoundsFallback.Get(), lightShaftPlaceholderTextures[0].Get(),
        lightShaftPlaceholderTextures[1].Get(),
    };
    for (const void *ptr : required)
    {
        if (ptr == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the god-rays light-shaft volume fallback");
            return false;
        }
    }

    return true;
}

bool RhiRtGodRaysPass::CreateLightShaftBlurResources()
{
    if (!LoadShader(BLUR_SHADER_FILE_NAME, nvrhi::ShaderType::Compute, blurShader))
    {
        return false;
    }

    blurFramebufferLayout = CreateFramebufferLayout(
        device, BLUR_FRAMEBUFFER_BINDINGS, BLUR_FRAMEBUFFER_BINDING_COUNT);

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setShaderResourceOffset(0)
                                   .setUnorderedAccessViewOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(1));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(2));
        desc.addItem(nvrhi::BindingLayoutItem::PushConstants(0, sizeof(uint32_t)));
        lightShaftBlurLayout = device->createBindingLayout(desc);
    }

    if (blurFramebufferLayout == nullptr || lightShaftBlurLayout == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the light-shaft blur binding layout");
        return false;
    }

    nvrhi::ComputePipelineDesc desc;
    desc.setComputeShader(blurShader);
    desc.addBindingLayout(lightShaftBlurLayout);
    desc.addBindingLayout(paramsLayout);
    desc.addBindingLayout(blurFramebufferLayout);
    desc.addBindingLayout(uniformLayout);

    blurPipeline = rhi::createComputePipeline(device, desc, "RhiRtGodRaysPass light-shaft blur");
    if (blurPipeline == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the light-shaft blur compute pipeline");
        return false;
    }

    return true;
}

bool RhiRtGodRaysPass::CreateParamsBuffers()
{
    // The per-slot params buffers and the sets over them. The buffer is created with the shader's
    // measured element stride, not a reduced CPU size, and with the write helper's state contract:
    // keepInitialState = true and initialState = CopyDest, which `writeBuffer` requires and the
    // SRV binding then transitions out of before the dispatch (RhiResources.h:25-33).
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        nvrhi::BufferDesc desc;
        desc.byteSize = GOD_RAYS_PARAMS_STRIDE;
        desc.structStride = GOD_RAYS_PARAMS_STRIDE;
        desc.initialState = nvrhi::ResourceStates::CopyDest;
        desc.keepInitialState = true;

        paramsBuffers[i] = rhi::createBuffer(device, desc, "RhiRtGodRaysPass params " + std::to_string(i));
        if (paramsBuffers[i] == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create a god-rays pass params buffer");
            return false;
        }

        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, paramsBuffers[i]));

        paramsSets[i] = device->createBindingSet(setDesc, paramsLayout);
        if (paramsSets[i] == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create a god-rays pass params binding set");
            return false;
        }
    }

    return true;
}

void RhiRtGodRaysPass::SetShadowMap(nvrhi::ITexture *pShadowMap, nvrhi::ISampler *pShadowMapSampler)
{
    if (pShadowMap == nullptr || pShadowMapSampler == nullptr)
    {
        shadowMapTexture = nullptr;
        shadowMapSampler = nullptr;
        return;
    }

    const nvrhi::TextureDesc &desc = pShadowMap->getDesc();

    // The shape the shader's `texShadowMap.SampleLevel(...)` reads and the legacy image has: a
    // single-mip 2D D32 depth map with one layer (ShadowMap.cpp:172, :195-205). A desc outside it
    // is a host-side mistake, not a per-frame condition: it is refused with a one-shot warning and
    // the pass keeps skipping until a valid texture arrives.
    const bool valid = desc.dimension == nvrhi::TextureDimension::Texture2D &&
                       desc.format == nvrhi::Format::D32 &&
                       desc.mipLevels == 1 &&
                       desc.arraySize == 1 &&
                       desc.width > 0 && desc.height > 0;

    if (!valid)
    {
        if (!warnedBadShadowMap)
        {
            warnedBadShadowMap = true;
            LogMessage(print, "Warning: RHI: the god-rays shadow map has to be a Texture2D of format "
                              "D32 (D32_SFLOAT) with one mip and one array layer");
        }
        shadowMapTexture = nullptr;
        shadowMapSampler = nullptr;
        return;
    }

    // The legacy sampler is a linear MIN-reduction clamp-to-border sampler with a white border
    // (ShadowMap.cpp:210-223). A different one changes the shafts silently, so a deviation is
    // reported once - the module keeps using what it was given.
    const nvrhi::SamplerDesc &samplerDesc = pShadowMapSampler->getDesc();

    if (samplerDesc.reductionType != nvrhi::SamplerReductionType::Minimum ||
        !samplerDesc.minFilter || !samplerDesc.magFilter ||
        samplerDesc.addressU != nvrhi::SamplerAddressMode::Border ||
        samplerDesc.addressV != nvrhi::SamplerAddressMode::Border ||
        samplerDesc.addressW != nvrhi::SamplerAddressMode::Border ||
        samplerDesc.borderColor != nvrhi::Color(1.f))
    {
        if (!warnedShadowSampler)
        {
            warnedShadowSampler = true;
            LogMessage(print, "Warning: RHI: the god-rays shadow map sampler is not the legacy "
                              "linear/min-reduction/clamp-to-border/white sampler; the shafts may "
                              "leak or shift");
        }
    }

    shadowMapTexture = pShadowMap;
    shadowMapSampler = pShadowMapSampler;
}

void RhiRtGodRaysPass::SetBlueNoiseTexture(nvrhi::ITexture *pBlueNoise)
{
    if (pBlueNoise == nullptr)
    {
        blueNoiseTexture = nullptr;
        return;
    }

    const nvrhi::TextureDesc &desc = pBlueNoise->getDesc();

    // The same shape contract as the indirect pass's set 5 (Random.hlsli:249-266): the shader reads
    // `blueNoiseTextures.Load(int4(x, y, layer, 0))` with a wrapping layer index and a 128x128 texel
    // footprint, so a smaller array or extent would read outside the descriptor.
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
            LogMessage(print, "Warning: RHI: the god-rays blue-noise texture (set 4) has to be a "
                              "Texture2DArray of at least 128x128 RGBA8_UNORM with at least 128 layers");
        }
        blueNoiseTexture = nullptr;
        return;
    }

    blueNoiseTexture = pBlueNoise;
}

void RhiRtGodRaysPass::SetLightShaftVolume(nvrhi::ITexture *pVolume, nvrhi::ITexture *pInjection,
                                           nvrhi::ISampler *pVolumeSampler, nvrhi::ITexture *pDepthBounds)
{
    lightShaftVolumeTexture = pVolume;
    lightShaftInjectionTexture = pInjection;
    lightShaftVolumeSampler = pVolumeSampler;
    lightShaftDepthBoundsTexture = pDepthBounds;
}

void RhiRtGodRaysPass::SetSmokeNoise(nvrhi::ITexture *pNoise3D, nvrhi::ISampler *pNoiseSampler)
{
    smokeNoiseTexture = pNoise3D;
    smokeNoiseSampler = pNoiseSampler;
}

void RhiRtGodRaysPass::SetOccluderDepthTexture(uint32_t frameIndex, nvrhi::ITexture *pTexture)
{
    if (frameIndex < MAX_FRAMES_IN_FLIGHT)
    {
        occluderDepthTextures[frameIndex] = pTexture;
    }
}

void RhiRtGodRaysPass::EnsureOccluderDepthFallbackCleared(nvrhi::ICommandList *pCommandList)
{
    if (occluderDepthFallbackCleared || pCommandList == nullptr || occluderDepthFallback == nullptr)
    {
        return;
    }

    const float zero = 0.0f;
    pCommandList->writeTexture(occluderDepthFallback, 0, 0, &zero, sizeof(zero));
    pCommandList->setTextureState(occluderDepthFallback, nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::NonPixelShaderResource);
    occluderDepthFallbackCleared = true;
}

bool RhiRtGodRaysPass::PrepareLightShaftVolumeSet(Target &target,
                                                   uint32_t frameIndex,
                                                   nvrhi::ICommandList *pCommandList)
{
    nvrhi::ITexture *pOccluderDepth =
        (frameIndex < MAX_FRAMES_IN_FLIGHT && occluderDepthTextures[frameIndex] != nullptr)
            ? occluderDepthTextures[frameIndex]
            : occluderDepthFallback.Get();
    const uint64_t occluderHandle =
        pOccluderDepth != nullptr ? pOccluderDepth->getNativeObject(nvrhi::ObjectTypes::VK_Image).integer : 0;

    const LightShaftVolumeBindings b{
        PickOrFallback(lightShaftVolumeTexture, lightShaftVolumeFallback.Get()),
        PickOrFallback(lightShaftInjectionTexture, lightShaftVolumeFallback.Get()),
        PickOrFallback(lightShaftVolumeSampler, lightShaftVolumeFallbackSampler.Get()),
        PickOrFallback(smokeNoiseTexture, smokeNoiseFallback.Get()),
        PickOrFallback(smokeNoiseSampler, smokeNoiseFallbackSampler.Get()),
        pOccluderDepth,
        occluderHandle,
        PickOrFallback(lightShaftDepthBoundsTexture, lightShaftDepthBoundsFallback.Get()),
    };

    if (!b.Complete())
    {
        return false;
    }

    const LightShaftVolumeBindings cached{
        target.lightShaftVolumeTexture,
        target.lightShaftInjectionTexture,
        target.lightShaftVolumeSampler,
        target.smokeNoiseTexture,
        target.smokeNoiseSampler,
        target.occluderDepthTexture,
        target.occluderDepthHandle,
        target.lightShaftDepthBoundsTexture,
    };
    if (target.lightShaftVolumeSet != nullptr && cached == b)
    {
        return true;
    }

    EnsureVolumeFallbacksCleared(pCommandList, b,
                                 lightShaftVolumeFallback.Get(), lightShaftVolumeFallbackCleared,
                                 smokeNoiseFallback.Get(), smokeNoiseFallbackCleared);
    EnsureDepthBoundsFallbackCleared(pCommandList, b,
                                     lightShaftDepthBoundsFallback.Get(), lightShaftDepthBoundsFallbackCleared);
    if (b.occluderDepth == occluderDepthFallback.Get())
    {
        EnsureOccluderDepthFallbackCleared(pCommandList);
    }

    if (target.lightShaftVolumeSet != nullptr)
    {
        frameContext->Retire(target.lightShaftVolumeSet);
    }
    target.lightShaftVolumeSet = nullptr;

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, b.texture));
    setDesc.addItem(nvrhi::BindingSetItem::Sampler(1, b.sampler));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(2, b.injection));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(3, b.noise3D));
    setDesc.addItem(nvrhi::BindingSetItem::Sampler(4, b.noiseSamp));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(5, b.occluderDepth));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(6, b.depthBounds));
    target.lightShaftVolumeSet = device->createBindingSet(setDesc, lightShaftVolumeLayout);
    if (target.lightShaftVolumeSet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the god-rays light-shaft volume set");
        return false;
    }

    target.lightShaftVolumeTexture = b.texture;
    target.lightShaftInjectionTexture = b.injection;
    target.lightShaftVolumeSampler = b.sampler;
    target.smokeNoiseTexture = b.noise3D;
    target.smokeNoiseSampler = b.noiseSamp;
    target.occluderDepthTexture = b.occluderDepth;
    target.occluderDepthHandle = b.occluderDepthHandle;
    target.lightShaftDepthBoundsTexture = b.depthBounds;
    return true;
}

bool RhiRtGodRaysPass::PrepareShadowSet()
{
    if (shadowMapTexture == nullptr || shadowMapSampler == nullptr)
    {
        if (!warnedMissingShadowMap)
        {
            warnedMissingShadowMap = true;
            LogMessage(print, "Warning: RHI: the god-rays pass got no shadow map (set 0), the pass is skipped");
        }
        return false;
    }

    // The texture and sampler are static, so the two-item set is built once per pair; only a
    // replaced handle makes the pointers differ. The replaced set goes through the retire queue.
    if (shadowSet == nullptr || shadowMapSetTexture != shadowMapTexture.Get() ||
        shadowMapSetSampler != shadowMapSampler.Get())
    {
        if (shadowSet != nullptr)
        {
            frameContext->Retire(shadowSet);
        }
        shadowSet = nullptr;
        shadowMapSetTexture = nullptr;
        shadowMapSetSampler = nullptr;

        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, shadowMapTexture));
        setDesc.addItem(nvrhi::BindingSetItem::Sampler(1, shadowMapSampler));

        shadowSet = device->createBindingSet(setDesc, shadowLayout);

        if (shadowSet == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the god-rays pass shadow binding set");
            return false;
        }

        shadowMapSetTexture = shadowMapTexture.Get();
        shadowMapSetSampler = shadowMapSampler.Get();
    }

    // No state announcement here, deliberately: the module binds the very NVRHI texture handle
    // RhiShadowMapPass owns, so the list's tracker already knows the state the shadow pass left -
    // `ShaderResource | DepthRead` after a render, or the image's `DepthWrite` resting state when
    // the clear path runs without a render. Announcing a state would overwrite that truth and could
    // leave the wrong layout in the close-time restore the image's keepInitialState triggers. The
    // SRV item's own requirement (NonPixelShaderResource for a compute-visibility layout) is what
    // transitions the image, and it is a no-op after a render because both states lower to
    // SHADER_READ_ONLY_OPTIMAL.
    return true;
}

bool RhiRtGodRaysPass::PrepareBlueNoiseSet(nvrhi::ICommandList *pCommandList)
{
    if (blueNoiseTexture == nullptr)
    {
        if (!warnedMissingBlueNoise)
        {
            warnedMissingBlueNoise = true;
            LogMessage(print, "Warning: RHI: the god-rays pass got no blue-noise texture (set 4), the pass is skipped");
        }
        return false;
    }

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
            LogMessage(print, "Warning: RHI: failed to create the god-rays pass blue-noise binding set");
            return false;
        }

        blueNoiseSetTexture = blueNoiseTexture.Get();
    }

    // The same announcement the indirect pass makes for the same engine image: the state its SRV
    // item requires, which the engine's resting SHADER_READ_ONLY_OPTIMAL layout matches.
    pCommandList->beginTrackingTextureState(blueNoiseTexture, nvrhi::AllSubresources,
                                            nvrhi::ResourceStates::NonPixelShaderResource);

    return true;
}

template <typename HandleT>
static void RetireAndResetHandle(rhi::RhiFrameContext *frameContext, HandleT &handle)
{
    if (frameContext != nullptr && handle != nullptr)
    {
        frameContext->Retire(handle);
    }
    handle = nullptr;
}

bool RhiRtGodRaysPass::RebuildBlurFilterSlotSets(uint32_t slot,
                                                 nvrhi::ITexture *pOccluderDepth,
                                                 uint64_t occluderHandle)
{
    if (slot >= MAX_FRAMES_IN_FLIGHT || pOccluderDepth == nullptr ||
        lightShaftHistoryTextures[slot] == nullptr || lightShaftBlurTextures[slot] == nullptr)
    {
        return false;
    }

    RetireAndResetHandle(frameContext, lightShaftBlurSets[slot]);
    RetireAndResetHandle(frameContext, lightShaftBlurVSets[slot]);
    RetireAndResetHandle(frameContext, lightShaftFilterSets[slot]);
    RetireAndResetHandle(frameContext, lightShaftFilterHalfSets[slot]);

    nvrhi::BindingSetDesc blurSetDesc;
    blurSetDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, lightShaftHistoryTextures[slot]));
    blurSetDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
        1, lightShaftBlurTextures[slot], nvrhi::Format::RGBA16_FLOAT,
        nvrhi::TextureSubresourceSet(), nvrhi::TextureDimension::Texture2D));
    blurSetDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(2, pOccluderDepth));
    lightShaftBlurSets[slot] = device->createBindingSet(blurSetDesc, lightShaftBlurLayout);

    nvrhi::BindingSetDesc blurVSetDesc;
    blurVSetDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, lightShaftBlurTextures[slot]));
    blurVSetDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
        1, lightShaftHistoryTextures[slot], nvrhi::Format::RGBA16_FLOAT,
        nvrhi::TextureSubresourceSet(), nvrhi::TextureDimension::Texture2D));
    blurVSetDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(2, pOccluderDepth));
    lightShaftBlurVSets[slot] = device->createBindingSet(blurVSetDesc, lightShaftBlurLayout);

    nvrhi::BindingSetDesc filterSetDesc;
    filterSetDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, lightShaftBlurTextures[slot]));
    filterSetDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(1, pOccluderDepth));
    lightShaftFilterSets[slot] = device->createBindingSet(filterSetDesc, lightShaftFilterLayout);

    nvrhi::BindingSetDesc filterHalfSetDesc;
    filterHalfSetDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, lightShaftHistoryTextures[slot]));
    filterHalfSetDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(1, pOccluderDepth));
    lightShaftFilterHalfSets[slot] = device->createBindingSet(filterHalfSetDesc, lightShaftFilterLayout);

    if (lightShaftBlurSets[slot] == nullptr || lightShaftBlurVSets[slot] == nullptr ||
        lightShaftFilterSets[slot] == nullptr || lightShaftFilterHalfSets[slot] == nullptr)
    {
        lightShaftBlurFilterOccluderTextures[slot] = nullptr;
        lightShaftBlurFilterOccluderHandles[slot] = 0;
        return false;
    }

    lightShaftBlurFilterOccluderTextures[slot] = pOccluderDepth;
    lightShaftBlurFilterOccluderHandles[slot] = occluderHandle;
    return true;
}

bool RhiRtGodRaysPass::EnsureOccluderDependentSets(uint32_t frameIndex, nvrhi::ICommandList *pCommandList)
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT || lightShaftHistoryIsPlaceholder ||
        lightShaftHistoryTextures[frameIndex] == nullptr || lightShaftBlurTextures[frameIndex] == nullptr)
    {
        return false;
    }

    nvrhi::ITexture *pOccluderDepth =
        occluderDepthTextures[frameIndex] != nullptr
            ? occluderDepthTextures[frameIndex]
            : occluderDepthFallback.Get();
    if (pOccluderDepth == nullptr)
    {
        return false;
    }

    if (pOccluderDepth == occluderDepthFallback.Get())
    {
        EnsureOccluderDepthFallbackCleared(pCommandList);
    }

    const uint64_t occluderHandle =
        pOccluderDepth->getNativeObject(nvrhi::ObjectTypes::VK_Image).integer;
    if (lightShaftBlurSets[frameIndex] != nullptr &&
        lightShaftBlurVSets[frameIndex] != nullptr &&
        lightShaftFilterSets[frameIndex] != nullptr &&
        lightShaftFilterHalfSets[frameIndex] != nullptr &&
        lightShaftBlurFilterOccluderTextures[frameIndex] == pOccluderDepth &&
        lightShaftBlurFilterOccluderHandles[frameIndex] == occluderHandle)
    {
        return true;
    }

    return RebuildBlurFilterSlotSets(frameIndex, pOccluderDepth, occluderHandle);
}

bool RhiRtGodRaysPass::CreateBlurTargets(uint32_t width, uint32_t height)
{
    nvrhi::TextureDesc desc;
    desc.dimension = nvrhi::TextureDimension::Texture2D;
    desc.format = nvrhi::Format::RGBA16_FLOAT;
    desc.width = width;
    desc.height = height;
    desc.mipLevels = 1;
    desc.isUAV = true;
    desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    desc.keepInitialState = true;

    nvrhi::ITexture *pFallbackOccluder = occluderDepthFallback.Get();
    const uint64_t fallbackHandle =
        pFallbackOccluder != nullptr ? pFallbackOccluder->getNativeObject(nvrhi::ObjectTypes::VK_Image).integer : 0u;

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        lightShaftBlurTextures[i] = rhi::createTexture(
            device, desc, "RhiRtGodRaysPass light-shaft blur " + std::to_string(i));
        if (lightShaftBlurTextures[i] == nullptr)
        {
            return false;
        }

        if (!RebuildBlurFilterSlotSets(i, pFallbackOccluder, fallbackHandle))
        {
            return false;
        }
    }

    return true;
}

namespace
{
struct LightShaftPlaceholderInputs
{
    nvrhi::ITexture *pHist0 = nullptr;
    nvrhi::ITexture *pHist1 = nullptr;
    nvrhi::ITexture *pFallbackOcc = nullptr;
    nvrhi::ISampler *pHistorySampler = nullptr;
    nvrhi::IBindingLayout *pHistoryLayout = nullptr;
    nvrhi::IBindingLayout *pBlurLayout = nullptr;
    nvrhi::IBindingLayout *pFilterLayout = nullptr;
};

bool AreLightShaftPlaceholderInputsReady(const LightShaftPlaceholderInputs &inputs)
{
    return inputs.pHist0 != nullptr && inputs.pHist1 != nullptr && inputs.pFallbackOcc != nullptr &&
           inputs.pHistorySampler != nullptr && inputs.pHistoryLayout != nullptr &&
           inputs.pBlurLayout != nullptr && inputs.pFilterLayout != nullptr;
}

struct LightShaftPlaceholderSlotRefs
{
    nvrhi::BindingSetHandle &historySet;
    nvrhi::BindingSetHandle &blurSet;
    nvrhi::BindingSetHandle &blurVSet;
    nvrhi::BindingSetHandle &filterSet;
    nvrhi::BindingSetHandle &filterHalfSet;
};

bool CreateLightShaftPlaceholderSlotSets(nvrhi::IDevice *device,
                                         const LightShaftPlaceholderInputs &inputs,
                                         uint32_t slotIndex,
                                         LightShaftPlaceholderSlotRefs &outSets)
{
    nvrhi::ITexture *const pA = (slotIndex == 0u) ? inputs.pHist0 : inputs.pHist1;
    nvrhi::ITexture *const pB = (slotIndex == 0u) ? inputs.pHist1 : inputs.pHist0;

    nvrhi::BindingSetDesc histDesc;
    histDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, pB));
    histDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
        1, pA, nvrhi::Format::RGBA16_FLOAT,
        nvrhi::TextureSubresourceSet(), nvrhi::TextureDimension::Texture2D));
    histDesc.addItem(nvrhi::BindingSetItem::Sampler(2, inputs.pHistorySampler));
    outSets.historySet = device->createBindingSet(histDesc, inputs.pHistoryLayout);

    nvrhi::BindingSetDesc blurDesc;
    blurDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, pA));
    blurDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
        1, pB, nvrhi::Format::RGBA16_FLOAT,
        nvrhi::TextureSubresourceSet(), nvrhi::TextureDimension::Texture2D));
    blurDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(2, inputs.pFallbackOcc));
    outSets.blurSet = device->createBindingSet(blurDesc, inputs.pBlurLayout);

    nvrhi::BindingSetDesc blurVDesc;
    blurVDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, pB));
    blurVDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
        1, pA, nvrhi::Format::RGBA16_FLOAT,
        nvrhi::TextureSubresourceSet(), nvrhi::TextureDimension::Texture2D));
    blurVDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(2, inputs.pFallbackOcc));
    outSets.blurVSet = device->createBindingSet(blurVDesc, inputs.pBlurLayout);

    nvrhi::BindingSetDesc filterDesc;
    filterDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, pB));
    filterDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(1, inputs.pFallbackOcc));
    outSets.filterSet = device->createBindingSet(filterDesc, inputs.pFilterLayout);

    nvrhi::BindingSetDesc filterHalfDesc;
    filterHalfDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, pA));
    filterHalfDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(1, inputs.pFallbackOcc));
    outSets.filterHalfSet = device->createBindingSet(filterHalfDesc, inputs.pFilterLayout);

    return outSets.historySet != nullptr && outSets.blurSet != nullptr &&
           outSets.blurVSet != nullptr && outSets.filterSet != nullptr &&
           outSets.filterHalfSet != nullptr;
}
} // namespace

bool RhiRtGodRaysPass::CreateLightShaftPlaceholderSets()
{
    const LightShaftPlaceholderInputs inputs = {
        lightShaftPlaceholderTextures[0].Get(),
        lightShaftPlaceholderTextures[1].Get(),
        occluderDepthFallback.Get(),
        lightShaftHistorySampler.Get(),
        lightShaftHistoryLayout.Get(),
        lightShaftBlurLayout.Get(),
        lightShaftFilterLayout.Get(),
    };
    if (!AreLightShaftPlaceholderInputsReady(inputs))
    {
        return false;
    }

    const uint64_t occHandle = inputs.pFallbackOcc->getNativeObject(nvrhi::ObjectTypes::VK_Image).integer;
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        LightShaftPlaceholderSlotRefs slotSets = {
            lightShaftHistorySets[i],
            lightShaftBlurSets[i],
            lightShaftBlurVSets[i],
            lightShaftFilterSets[i],
            lightShaftFilterHalfSets[i],
        };
        if (!CreateLightShaftPlaceholderSlotSets(device, inputs, i, slotSets))
        {
            ReleaseLightShaftHistory();
            return false;
        }
        lightShaftBlurFilterOccluderTextures[i] = inputs.pFallbackOcc;
        lightShaftBlurFilterOccluderHandles[i] = occHandle;
    }

    lightShaftHistoryWidth = 0;
    lightShaftHistoryHeight = 0;
    lightShaftHistoryIsPlaceholder = true;
    lightShaftHistoryCleared = false;
    return true;
}

bool RhiRtGodRaysPass::EnsureLightShaftPlaceholderBindings(uint32_t width, uint32_t height)
{
    if (!lightShaftHistoryIsPlaceholder && lightShaftHistoryTextures[0] != nullptr &&
        lightShaftHistoryWidth == width && lightShaftHistoryHeight == height)
    {
        return true;
    }

    if (lightShaftHistoryIsPlaceholder)
    {
        bool ready = true;
        for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
        {
            ready = ready && lightShaftHistorySets[i] != nullptr &&
                    lightShaftBlurSets[i] != nullptr &&
                    lightShaftBlurVSets[i] != nullptr &&
                    lightShaftFilterSets[i] != nullptr &&
                    lightShaftFilterHalfSets[i] != nullptr;
        }
        if (ready)
        {
            return true;
        }
    }

    ReleaseLightShaftHistory();
    return CreateLightShaftPlaceholderSets();
}

void RhiRtGodRaysPass::TickIdleLightShaftHistory()
{
    if (lightShaftHistoryIsPlaceholder || lightShaftHistoryTextures[0] == nullptr)
    {
        lightShaftInactiveFrames = 0u;
        return;
    }
    lightShaftInactiveFrames++;
    if (lightShaftInactiveFrames >= kLightShaftIdleReleaseFrames)
    {
        ReleaseLightShaftHistory();
        CreateLightShaftPlaceholderSets();
    }
}

bool RhiRtGodRaysPass::PrepareLightShaftHistory(uint32_t width, uint32_t height)
{
    if (!lightShaftHistoryIsPlaceholder && lightShaftHistoryTextures[0] != nullptr &&
        lightShaftHistoryWidth == width && lightShaftHistoryHeight == height)
    {
        return true;
    }

    ReleaseLightShaftHistory();

    nvrhi::TextureDesc desc;
    desc.dimension = nvrhi::TextureDimension::Texture2D;
    desc.format = nvrhi::Format::RGBA16_FLOAT;
    desc.width = width;
    desc.height = height;
    desc.mipLevels = 1;
    desc.isUAV = true;
    desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    desc.keepInitialState = true;

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        lightShaftHistoryTextures[i] = rhi::createTexture(
            device, desc, "RhiRtGodRaysPass light-shaft history " + std::to_string(i));
        if (lightShaftHistoryTextures[i] == nullptr)
        {
            ReleaseLightShaftHistory();
            return false;
        }
    }

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        const uint32_t previous = (i + 1) % MAX_FRAMES_IN_FLIGHT;
        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, lightShaftHistoryTextures[previous]));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
            1, lightShaftHistoryTextures[i], nvrhi::Format::RGBA16_FLOAT,
            nvrhi::TextureSubresourceSet(), nvrhi::TextureDimension::Texture2D));
        setDesc.addItem(nvrhi::BindingSetItem::Sampler(2, lightShaftHistorySampler));
        lightShaftHistorySets[i] = device->createBindingSet(setDesc, lightShaftHistoryLayout);
        if (lightShaftHistorySets[i] == nullptr)
        {
            ReleaseLightShaftHistory();
            return false;
        }
    }

    if (!CreateBlurTargets(width, height))
    {
        ReleaseLightShaftHistory();
        return false;
    }

    lightShaftHistoryWidth = width;
    lightShaftHistoryHeight = height;
    lightShaftHistoryIsPlaceholder = false;
    lightShaftInactiveFrames = 0;
    lightShaftHistoryCleared = false;
    return true;
}

void RhiRtGodRaysPass::ReleaseLightShaftHistory()
{
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        RetireAndResetHandle(frameContext, lightShaftHistorySets[i]);
        RetireAndResetHandle(frameContext, lightShaftBlurSets[i]);
        RetireAndResetHandle(frameContext, lightShaftBlurVSets[i]);
        RetireAndResetHandle(frameContext, lightShaftFilterSets[i]);
        RetireAndResetHandle(frameContext, lightShaftFilterHalfSets[i]);
        RetireAndResetHandle(frameContext, lightShaftHistoryTextures[i]);
        RetireAndResetHandle(frameContext, lightShaftBlurTextures[i]);
        lightShaftBlurFilterOccluderTextures[i] = nullptr;
        lightShaftBlurFilterOccluderHandles[i] = 0;
    }

    lightShaftHistoryWidth = 0;
    lightShaftHistoryHeight = 0;
    lightShaftInactiveFrames = 0;
    lightShaftHistoryIsPlaceholder = false;
    lightShaftHistoryCleared = false;
}

bool RhiRtGodRaysPass::PrepareFrameBindings(Target &target,
                                            uint32_t width,
                                            uint32_t height,
                                            nvrhi::IBuffer *pUniformBuffer)
{
    return PrepareFramebufferSets(target) &&
           PrepareUniformSet(target, pUniformBuffer) &&
           EnsureLightShaftPlaceholderBindings(width, height);
}

namespace
{
struct GodRaysImageBundle
{
    uint64_t handles[GOD_RAYS_IMAGE_COUNT] = {};
    uint64_t views[GOD_RAYS_IMAGE_COUNT] = {};
    VkFormat formats[GOD_RAYS_IMAGE_COUNT] = {};
    VkExtent2D extents[GOD_RAYS_IMAGE_COUNT] = {};
};

struct GodRaysImageQuery
{
    uint32_t frameIndex = 0u;
    const Framebuffers *pFramebuffers = nullptr;
    uint32_t width = 0u;
    uint32_t height = 0u;
};

struct GodRaysWarnState
{
    bool &missingFramebuffers;
    bool &unexpectedSize;
    const RhiRtGodRaysPass::PrintFunction &print;
};

bool FetchAndValidateGodRaysImages(const GodRaysImageQuery &query,
                                  GodRaysImageBundle &outImages,
                                  GodRaysWarnState warn)
{
    const ResolutionState resolutionState = { query.width, query.height, 0, 0 };
    for (uint32_t i = 0; i < GOD_RAYS_IMAGE_COUNT; i++)
    {
        const auto [image, view, format, extent] =
            query.pFramebuffers->GetImageHandles(GOD_RAYS_IMAGES[i], query.frameIndex, resolutionState);
        outImages.handles[i] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(image));
        outImages.views[i] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(view));
        outImages.formats[i] = format;
        outImages.extents[i] = extent;

        if (outImages.handles[i] == 0)
        {
            if (!warn.missingFramebuffers)
            {
                warn.missingFramebuffers = true;
                LogMessage(warn.print, "Warning: RHI: the god-rays pass got no framebuffer image, the pass is skipped");
            }
            return false;
        }

        const VkExtent2D expectedExtent =
            GetGodRaysImageExtent(query.pFramebuffers, i, query.width, query.height);
        if (outImages.extents[i].width != expectedExtent.width ||
            outImages.extents[i].height != expectedExtent.height)
        {
            if (!warn.unexpectedSize)
            {
                warn.unexpectedSize = true;
                LogMessage(warn.print, std::string("Warning: RHI: the god-rays pass got \"") +
                                           ShFramebuffers_DebugNames[GOD_RAYS_IMAGES[i]] +
                                           "\", which is not sized as the god-rays table expects; the pass is skipped");
            }
            return false;
        }
    }
    return true;
}

uint32_t FindDuplicateGodRaysImage(const GodRaysImageBundle &images, uint32_t index)
{
    for (uint32_t j = 0; j < index; j++)
    {
        if (images.handles[j] == images.handles[index] && images.views[j] == images.views[index])
        {
            return j;
        }
    }
    return GOD_RAYS_IMAGE_COUNT;
}
} // namespace

RhiRtGodRaysPass::Target *RhiRtGodRaysPass::PrepareFrame(uint32_t frameIndex,
                                                         const Framebuffers *pFramebuffers,
                                                         uint32_t width,
                                                         uint32_t height,
                                                         nvrhi::IBuffer *pUniformBuffer)
{
    if (pFramebuffers == nullptr)
    {
        if (!warnedMissingFramebuffers)
        {
            warnedMissingFramebuffers = true;
            LogMessage(print, "Warning: RHI: the god-rays pass got no engine framebuffers, the pass is skipped");
        }
        return nullptr;
    }

    if (pUniformBuffer == nullptr)
    {
        if (!warnedMissingUniform)
        {
            warnedMissingUniform = true;
            LogMessage(print, "Warning: RHI: the god-rays pass got no global uniform, the pass is skipped");
        }
        return nullptr;
    }

    Target &target = targets[frameIndex];

    // The eight images of this slot. `GetImageHandles` resolves the engine's per-slot swap; the
    // 4-tuple overload supplies each image's extent, which has to match the module's expectation
    // (63 half-res, everything else render-sized) - a different extent is a wrongly sized wrap and
    // the frame is skipped instead of reading outside the image.
    GodRaysImageBundle images;
    const GodRaysImageQuery query = { frameIndex, pFramebuffers, width, height };
    const GodRaysWarnState warn = { warnedMissingFramebuffers, warnedUnexpectedSize, print };
    if (!FetchAndValidateGodRaysImages(query, images, warn))
    {
        return nullptr;
    }

    bool framebuffersChanged = target.width != width || target.height != height;

    for (uint32_t i = 0; i < GOD_RAYS_IMAGE_COUNT; i++)
    {
        framebuffersChanged = framebuffersChanged || target.imageHandles[i] != images.handles[i];
    }

    if (framebuffersChanged)
    {
        // The engine re-created its framebuffers (a resize or an image-format change) or the
        // resolution changed: the wraps and the sets over them are retired and rebuilt. Retiring
        // first is safe even if the rebuild below fails - the next frame retries and the pass is
        // skipped until it succeeds.
        ReleaseFramebufferTarget(target);

        for (uint32_t i = 0; i < GOD_RAYS_IMAGE_COUNT; i++)
        {
            const uint32_t duplicateOf = FindDuplicateGodRaysImage(images, i);
            if (duplicateOf < GOD_RAYS_IMAGE_COUNT)
            {
                target.engineTextures[i] = target.engineTextures[duplicateOf];
                continue;
            }

            const std::string debugName = std::string("RhiRtGodRaysPass ") +
                                          ShFramebuffers_DebugNames[GOD_RAYS_IMAGES[i]] +
                                          " frame " + std::to_string(frameIndex);

            target.engineTextures[i] = rhi::wrapEngineStorageImage(
                device, images.handles[i], images.views[i], images.formats[i],
                images.extents[i].width, images.extents[i].height, debugName);

            if (target.engineTextures[i] == nullptr)
            {
                LogMessage(print, "Warning: RHI: failed to wrap a god-rays pass framebuffer image");
                ReleaseFramebufferTarget(target);
                return nullptr;
            }
        }

        std::memcpy(target.imageHandles, images.handles, sizeof(target.imageHandles));
        target.width = width;
        target.height = height;
    }

    if (!PrepareFrameBindings(target, width, height, pUniformBuffer))
    {
        return nullptr;
    }

    return &target;
}

void RhiRtGodRaysPass::AnnounceFrameImages(nvrhi::ICommandList *pCommandList, const Target &target) const
{
    // The image state contract of the class: the engine leaves every framebuffer image in
    // VK_IMAGE_LAYOUT_GENERAL - NVRHI's UnorderedAccess - and this native wrap keeps no state
    // between command lists (RhiTextureSource.h), so every list announces that state for all eight
    // images before the first use. The primary pass wrote some of them on this very list through
    // its own wraps; the physical layout it left them in is exactly this state, so the
    // announcement is the truth and the bindings' automatic transitions start from it.
    for (uint32_t i = 0; i < GOD_RAYS_IMAGE_COUNT; i++)
    {
        bool seen = false;
        for (uint32_t j = 0; j < i; j++)
        {
            if (target.engineTextures[j] == target.engineTextures[i])
            {
                seen = true;
                break;
            }
        }
        if (seen)
        {
            continue;
        }
        pCommandList->beginTrackingTextureState(
            target.engineTextures[i], nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
    }
}

void RhiRtGodRaysPass::RequireImageUnorderedAccess(nvrhi::ICommandList *pCommandList,
                                                   const Target &target,
                                                   uint32_t imageSlot) const
{
    pCommandList->setTextureState(target.engineTextures[imageSlot], nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::UnorderedAccess);
}

bool RhiRtGodRaysPass::PrepareFramebufferSets(Target &target)
{
    if (target.traceFramebufferSet == nullptr)
    {
        target.traceFramebufferSet = CreateFramebufferSet(device, target.engineTextures,
                                                          TRACE_FRAMEBUFFER_BINDINGS,
                                                          TRACE_FRAMEBUFFER_BINDING_COUNT,
                                                          traceFramebufferLayout);

        if (target.traceFramebufferSet == nullptr)
        {
            if (!warnedBadTable)
            {
                warnedBadTable = true;
                LogMessage(print, "Warning: RHI: failed to create the god-rays pass trace binding set");
            }
            return false;
        }
    }

    if (target.filterFramebufferSet == nullptr)
    {
        target.filterFramebufferSet = CreateFramebufferSet(device, target.engineTextures,
                                                           FILTER_FRAMEBUFFER_BINDINGS,
                                                           FILTER_FRAMEBUFFER_BINDING_COUNT,
                                                           filterFramebufferLayout);

        if (target.filterFramebufferSet == nullptr)
        {
            if (!warnedBadTable)
            {
                warnedBadTable = true;
                LogMessage(print, "Warning: RHI: failed to create the god-rays pass filter binding set");
            }
            return false;
        }
    }

    if (target.accumFramebufferSet == nullptr)
    {
        target.accumFramebufferSet = CreateFramebufferSet(device, target.engineTextures,
                                                          ACCUM_FRAMEBUFFER_BINDINGS,
                                                          ACCUM_FRAMEBUFFER_BINDING_COUNT,
                                                          accumFramebufferLayout);

        if (target.accumFramebufferSet == nullptr)
        {
            if (!warnedBadTable)
            {
                warnedBadTable = true;
                LogMessage(print, "Warning: RHI: failed to create the god-rays pass accumulation binding set");
            }
            return false;
        }
    }

    if (target.blurFramebufferSet == nullptr)
    {
        target.blurFramebufferSet = CreateFramebufferSet(device, target.engineTextures,
                                                         BLUR_FRAMEBUFFER_BINDINGS,
                                                         BLUR_FRAMEBUFFER_BINDING_COUNT,
                                                         blurFramebufferLayout);

        if (target.blurFramebufferSet == nullptr)
        {
            if (!warnedBadTable)
            {
                warnedBadTable = true;
                LogMessage(print, "Warning: RHI: failed to create the god-rays pass blur binding set");
            }
            return false;
        }
    }

    return true;
}

bool RhiRtGodRaysPass::PrepareUniformSet(Target &target, nvrhi::IBuffer *pUniformBuffer)
{
    if (target.uniformSet != nullptr && target.uniformBuffer == pUniformBuffer)
    {
        return true;
    }

    // The shader declares set 3 as ConstantBuffer<ShGlobalUniform>; the validation device refuses
    // such a binding on a buffer whose desc lacks isConstantBuffer and on a volatile one
    // (validation-device.cpp:1717-1730), so a wrong wrap is reported once and the frame is skipped.
    if (!pUniformBuffer->getDesc().isConstantBuffer || pUniformBuffer->getDesc().isVolatile)
    {
        if (!warnedBadUniform)
        {
            warnedBadUniform = true;
            LogMessage(print, "Warning: RHI: the god-rays pass needs the global uniform as a static constant-buffer wrap");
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
        LogMessage(print, "Warning: RHI: failed to create the god-rays pass uniform binding set");
        return false;
    }

    target.uniformBuffer = pUniformBuffer;
    return true;
}

void RhiRtGodRaysPass::RecordDispatch(nvrhi::ICommandList *pCommandList,
                                      nvrhi::IComputePipeline *pPipeline,
                                      std::initializer_list<nvrhi::IBindingSet *> sets,
                                      uint32_t groupsX,
                                      uint32_t groupsY,
                                      uint32_t groupsZ,
                                      const uint32_t *pPassIndex)
{
    nvrhi::ComputeState state;
    state.setPipeline(pPipeline);

    for (nvrhi::IBindingSet *pSet : sets)
    {
        state.addBindingSet(pSet);
    }

    pCommandList->setComputeState(state);

    // The passIndex of the two trace dispatches. The write needs the pipeline's layout, which
    // `setComputeState` just installed; the state cached by the backend keeps it until the next
    // state set (vulkan-compute.cpp:142-145), so the dispatch below sees the same layout. The
    // filter declares no push constant, so it passes null.
    if (pPassIndex != nullptr)
    {
        pCommandList->setPushConstants(pPassIndex, sizeof(uint32_t));
    }

    pCommandList->dispatch(groupsX, groupsY, groupsZ);
}

void RhiRtGodRaysPass::ClearLightShaftScratch(nvrhi::ICommandList *pCommandList)
{
    if (lightShaftHistoryCleared)
    {
        return;
    }

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        pCommandList->clearTextureFloat(lightShaftHistoryTextures[i], nvrhi::AllSubresources,
                                        nvrhi::Color(0.f, 0.f, 0.f, 1.f));
        pCommandList->clearTextureFloat(lightShaftBlurTextures[i], nvrhi::AllSubresources,
                                        nvrhi::Color(0.f, 0.f, 0.f, 1.f));
        pCommandList->setTextureState(lightShaftHistoryTextures[i], nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::NonPixelShaderResource);
        pCommandList->setTextureState(lightShaftBlurTextures[i], nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::NonPixelShaderResource);
    }

    lightShaftHistoryCleared = true;
}

void RhiRtGodRaysPass::RecordLightShaftBlur(nvrhi::ICommandList *pCommandList,
                                            uint32_t frameIndex,
                                            const Target &target,
                                            uint32_t groupsX,
                                            uint32_t groupsY,
                                            bool volumeActive,
                                            bool halfRes)
{
    if (!volumeActive)
    {
        return;
    }

    const uint32_t axisH = 0u;
    pCommandList->setTextureState(lightShaftHistoryTextures[frameIndex], nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setTextureState(lightShaftBlurTextures[frameIndex], nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::UnorderedAccess);
    RecordDispatch(pCommandList, blurPipeline,
                   { lightShaftBlurSets[frameIndex], paramsSets[frameIndex],
                     target.blurFramebufferSet, target.uniformSet },
                   groupsX, groupsY, 1, &axisH);
    pCommandList->setTextureState(lightShaftBlurTextures[frameIndex], nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::NonPixelShaderResource);

    if (halfRes)
    {
        const uint32_t axisV = 1u;
        pCommandList->setTextureState(lightShaftHistoryTextures[frameIndex], nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::UnorderedAccess);
        RecordDispatch(pCommandList, blurPipeline,
                       { lightShaftBlurVSets[frameIndex], paramsSets[frameIndex],
                         target.blurFramebufferSet, target.uniformSet },
                       groupsX, groupsY, 1, &axisV);
        pCommandList->setTextureState(lightShaftHistoryTextures[frameIndex], nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::NonPixelShaderResource);
    }
}

void RhiRtGodRaysPass::ClearFilteredGodRaysDirect(nvrhi::ICommandList *pCommandList, const Target &target)
{
    pCommandList->beginTrackingTextureState(target.engineTextures[IMAGE_GOD_RAYS_FILTERED],
                                          nvrhi::AllSubresources,
                                          nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->clearTextureFloat(target.engineTextures[IMAGE_GOD_RAYS_FILTERED],
                                    nvrhi::AllSubresources,
                                    nvrhi::Color(0.f, 0.f, 0.f, 0.f));
    pCommandList->setTextureState(target.engineTextures[IMAGE_GOD_RAYS_FILTERED],
                                  nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->commitBarriers();
}

namespace
{
struct GodRaysImageKey
{
    uint64_t handle = 0;
    uint32_t width = 0;
    uint32_t height = 0;
};

bool GodRaysKeysMatch(const GodRaysImageKey &a, const GodRaysImageKey &b)
{
    return a.handle == b.handle && a.width == b.width && a.height == b.height;
}

struct IdleFilteredWrapState
{
    nvrhi::TextureHandle &texture;
    GodRaysImageKey cachedKey;
    bool &cleared;
    uint64_t imageView = 0;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkExtent2D extent = {};
};

nvrhi::ITexture *WrapOrReuseIdleFilteredTexture(nvrhi::IDevice *device,
                                                rhi::RhiFrameContext *frameContext,
                                                uint32_t frameIndex,
                                                IdleFilteredWrapState &state,
                                                const GodRaysImageKey &desired)
{
    if (state.texture != nullptr && GodRaysKeysMatch(state.cachedKey, desired))
    {
        return state.texture.Get();
    }
    if (frameContext != nullptr && state.texture != nullptr)
    {
        frameContext->Retire(state.texture);
    }
    const std::string debugName =
        "RhiRtGodRaysPass idle GOD_RAYS_FILTERED frame " + std::to_string(frameIndex);
    state.texture = rhi::wrapEngineStorageImage(
        device, desired.handle, state.imageView, state.format,
        state.extent.width, state.extent.height, debugName);
    if (state.texture == nullptr)
    {
        state.cleared = false;
        return nullptr;
    }
    return state.texture.Get();
}
} // namespace

void RhiRtGodRaysPass::ClearFilteredGodRaysIdle(nvrhi::ICommandList *pCommandList,
                                                uint32_t frameIndex,
                                                const Framebuffers *pFramebuffers,
                                                uint32_t width,
                                                uint32_t height)
{
    if (pFramebuffers == nullptr ||
        pFramebuffers->IsLazyStubImage(FB_IMAGE_INDEX_GOD_RAYS_FILTERED))
    {
        return;
    }

    const ResolutionState resolutionState = { width, height, 0, 0 };
    const auto [image, view, format, extent] =
        pFramebuffers->GetImageHandles(FB_IMAGE_INDEX_GOD_RAYS_FILTERED, frameIndex, resolutionState);
    const uint64_t imageHandle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(image));
    if (imageHandle == 0 || extent.width != width || extent.height != height)
    {
        return;
    }

    Target &target = targets[frameIndex];
    const GodRaysImageKey desired = { imageHandle, width, height };
    const GodRaysImageKey idleKey = {
        target.idleFilteredHandle, target.idleFilteredWidth, target.idleFilteredHeight
    };
    if (target.idleFilteredCleared && GodRaysKeysMatch(idleKey, desired))
    {
        return;
    }

    const GodRaysImageKey engineKey = {
        target.imageHandles[IMAGE_GOD_RAYS_FILTERED], target.width, target.height
    };
    nvrhi::ITexture *clearTarget = nullptr;
    if (target.engineTextures[IMAGE_GOD_RAYS_FILTERED] != nullptr &&
        GodRaysKeysMatch(engineKey, desired))
    {
        clearTarget = target.engineTextures[IMAGE_GOD_RAYS_FILTERED].Get();
    }
    else
    {
        IdleFilteredWrapState wrapState = {
            target.idleFilteredTexture,
            idleKey,
            target.idleFilteredCleared,
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(view)),
            format,
            extent,
        };
        clearTarget = WrapOrReuseIdleFilteredTexture(device, frameContext, frameIndex, wrapState, desired);
        if (clearTarget == nullptr)
        {
            target.idleFilteredHandle = 0;
            target.idleFilteredWidth = 0;
            target.idleFilteredHeight = 0;
            return;
        }
    }

    pCommandList->beginTrackingTextureState(clearTarget, nvrhi::AllSubresources,
                                            nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->clearTextureFloat(clearTarget, nvrhi::AllSubresources,
                                    nvrhi::Color(0.f, 0.f, 0.f, 0.f));
    pCommandList->setTextureState(clearTarget, nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->commitBarriers();

    target.idleFilteredHandle = imageHandle;
    target.idleFilteredWidth = width;
    target.idleFilteredHeight = height;
    target.idleFilteredCleared = true;
}

void RhiRtGodRaysPass::RecordVolumeShaftsDispatch(nvrhi::ICommandList *pCommandList,
                                                  uint32_t frameIndex,
                                                  const Target &target,
                                                  uint32_t width,
                                                  uint32_t height,
                                                  bool halfRes)
{
    const uint32_t historyPrevious = (frameIndex + 1) % MAX_FRAMES_IN_FLIGHT;
    pCommandList->setTextureState(lightShaftHistoryTextures[frameIndex], nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->setTextureState(lightShaftHistoryTextures[historyPrevious], nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::NonPixelShaderResource);

    const uint32_t accumWidth = halfRes ? ((width + 1u) / 2u) : width;
    const uint32_t accumHeight = halfRes ? ((height + 1u) / 2u) : height;
    const uint32_t accumGroupsX = Utils::GetWorkGroupCount(accumWidth, GOD_RAYS_GROUP_SIZE);
    const uint32_t accumGroupsY = Utils::GetWorkGroupCount(accumHeight, GOD_RAYS_GROUP_SIZE);
    RecordDispatch(pCommandList, accumPipeline,
                   { target.lightShaftVolumeSet, lightShaftHistorySets[frameIndex],
                     target.accumFramebufferSet, target.uniformSet, blueNoiseSet,
                     paramsSets[frameIndex] },
                   accumGroupsX, accumGroupsY, 1, nullptr);
    RecordLightShaftBlur(pCommandList, frameIndex, target, accumGroupsX, accumGroupsY, true, halfRes);
}

void RhiRtGodRaysPass::RecordSunPrimaryAndFilter(const RenderInputs &inputs,
                                                 const Target &target,
                                                 bool halfRes,
                                                 bool sunGodRaysActive,
                                                 bool reflectionsFollow)
{
    nvrhi::ICommandList *const pCommandList = inputs.pCommandList;
    const uint32_t frameIndex = inputs.frameIndex;
    if (sunGodRaysActive)
    {
        const uint32_t halfWidth = (inputs.width + 1u) / 2u;
        const uint32_t halfHeight = (inputs.height + 1u) / 2u;
        const uint32_t traceGroupsX = Utils::GetWorkGroupCount(halfWidth, GOD_RAYS_GROUP_SIZE);
        const uint32_t traceGroupsY = Utils::GetWorkGroupCount(halfHeight, GOD_RAYS_GROUP_SIZE);

        const uint32_t passIndexPrimary = 0;
        RecordDispatch(pCommandList, tracePipeline,
                       { shadowSet, paramsSets[frameIndex], target.traceFramebufferSet,
                         target.uniformSet, blueNoiseSet, cloudShadowBinding.GetSet() },
                       traceGroupsX, traceGroupsY, 1, &passIndexPrimary);
    }

    if (!reflectionsFollow)
    {
        const uint32_t filterGroupsX = Utils::GetWorkGroupCount(inputs.width, GOD_RAYS_GROUP_SIZE);
        const uint32_t filterGroupsY = Utils::GetWorkGroupCount(inputs.height, GOD_RAYS_GROUP_SIZE);
        nvrhi::IBindingSet *scatterSet =
            halfRes ? lightShaftFilterHalfSets[frameIndex].Get() : lightShaftFilterSets[frameIndex].Get();

        RecordDispatch(pCommandList, filterPipeline,
                       { emptySet, paramsSets[frameIndex], target.filterFramebufferSet,
                         target.uniformSet, scatterSet },
                       filterGroupsX, filterGroupsY, 1, nullptr);
    }
}

static bool IsSunGodRaysActive(const RhiRtGodRaysPass::Params &params, bool debugShowGodRays)
{
    if (debugShowGodRays)
    {
        return true;
    }
    const float sunLum =
        0.2126f * params.sunColor[0] + 0.7152f * params.sunColor[1] + 0.0722f * params.sunColor[2];
    return params.godRaysEnabled != 0u && params.godRaysIntensity > 0.0f && sunLum > 0.0f;
}

bool RhiRtGodRaysPass::PrepareActiveRenderSets(const RenderInputs &inputs,
                                               Target &target,
                                               bool sunGodRaysActive,
                                               bool volumeShaftsActive)
{
    lightShaftInactiveFrames = 0u;
    if ((sunGodRaysActive || volumeShaftsActive) &&
        !PrepareLightShaftHistory(inputs.width, inputs.height))
    {
        return false;
    }
    return PrepareShadowSet() &&
           PrepareBlueNoiseSet(inputs.pCommandList) &&
           PrepareLightShaftVolumeSet(target, inputs.frameIndex, inputs.pCommandList) &&
           EnsureOccluderDependentSets(inputs.frameIndex, inputs.pCommandList);
}

bool RhiRtGodRaysPass::RecordActiveRenderInput(const RenderInputs &inputs,
                                               Target &target,
                                               bool sunGodRaysActive,
                                               bool volumeShaftsActive)
{
    const Params &params = *inputs.pParams;
    const bool halfRes =
        volumeShaftsActive && (params.smokePuffCount == 0u) && (params.accumDebugMode == 0u);
    target.halfResLightShafts = halfRes;

    Params effectiveParams = params;
    effectiveParams.accumPad0 = halfRes ? 1u : 0u;
    uint8_t paramsBytes[GOD_RAYS_PARAMS_STRIDE] = {};
    std::memcpy(paramsBytes, &effectiveParams, sizeof(effectiveParams));
    rhi::writeBuffer(inputs.pCommandList, paramsBuffers[inputs.frameIndex], paramsBytes, sizeof(paramsBytes));

    AnnounceFrameImages(inputs.pCommandList, target);
    ClearLightShaftScratch(inputs.pCommandList);

    const bool sunRefl = sunGodRaysActive && params.godRaysEnabled != 0u && inputs.traceReflections;
    const bool volumeRefl = volumeShaftsActive && inputs.traceReflections && inputs.hasRefractGeometry;
    const bool reflectionsFollow = sunRefl || volumeRefl;

    if (volumeShaftsActive && !volumeRefl)
    {
        RecordVolumeShaftsDispatch(inputs.pCommandList, inputs.frameIndex, target,
                                   inputs.width, inputs.height, halfRes);
    }

    RecordSunPrimaryAndFilter(inputs, target, halfRes, sunGodRaysActive, reflectionsFollow);

    for (uint32_t i = 0; i < GOD_RAYS_RESTORE_IMAGE_COUNT; i++)
    {
        RequireImageUnorderedAccess(inputs.pCommandList, target, GOD_RAYS_RESTORE_IMAGES[i]);
    }
    inputs.pCommandList->commitBarriers();

    target.reflectionsPending = reflectionsFollow;
    target.sunReflectionsPending = sunRefl;
    target.volumeShaftsPending = volumeRefl;
    return reflectionsFollow;
}

bool RhiRtGodRaysPass::RenderInput(const RenderInputs &inputs)
{
    if (!created || inputs.pCommandList == nullptr || inputs.frameIndex >= MAX_FRAMES_IN_FLIGHT ||
        inputs.pParams == nullptr || inputs.width == 0 || inputs.height == 0)
    {
        return false;
    }

    // Disarm the frame's hand-off first: every early return and both self-contained paths below
    // leave nothing for RenderReflections, and a stale flag of an earlier frame must never arm a
    // second call for this one.
    targets[inputs.frameIndex].reflectionsPending = false;
    targets[inputs.frameIndex].sunReflectionsPending = false;
    targets[inputs.frameIndex].volumeShaftsPending = false;

    const Params &params = *inputs.pParams;
    const bool sunGodRaysActive = IsSunGodRaysActive(params, inputs.debugShowGodRays);
    const bool volumeShaftsActive = (params.lightShaftCount > 0u || params.volumeActive != 0u);

    // Idle fast-clear path: check BEFORE PrepareFrame so inactive god rays / light shafts do NOT
    // allocate the 4 full-res RGBA16F internal textures (253 MiB @ 4K) or wrap all 12 G-buffers.
    if (!sunGodRaysActive && !volumeShaftsActive)
    {
        TickIdleLightShaftHistory();
        ClearFilteredGodRaysIdle(inputs.pCommandList, inputs.frameIndex,
                                 inputs.pFramebuffers, inputs.width, inputs.height);
        return false;
    }

    Target *pTarget = PrepareFrame(inputs.frameIndex, inputs.pFramebuffers, inputs.width, inputs.height,
                                   inputs.pUniformBuffer);
    if (pTarget == nullptr)
    {
        return false;
    }

    if (!PrepareActiveRenderSets(inputs, *pTarget, sunGodRaysActive, volumeShaftsActive))
    {
        return false;
    }

    pTarget->idleFilteredCleared = false;
    return RecordActiveRenderInput(inputs, *pTarget, sunGodRaysActive, volumeShaftsActive);
}

bool RhiRtGodRaysPass::ConsumePendingReflections(uint32_t frameIndex,
                                                 bool &outRunSunRefl,
                                                 bool &outRunVolumeShafts)
{
    Target &slotTarget = targets[frameIndex];
    if (!slotTarget.reflectionsPending)
    {
        if (!warnedReflectionsWithoutInput)
        {
            warnedReflectionsWithoutInput = true;
            LogMessage(print, "Warning: RHI: the god-rays reflections call got no matching input call, "
                              "the call is skipped");
        }
        return false;
    }

    outRunSunRefl = slotTarget.sunReflectionsPending;
    outRunVolumeShafts = slotTarget.volumeShaftsPending;
    slotTarget.reflectionsPending = false;
    slotTarget.sunReflectionsPending = false;
    slotTarget.volumeShaftsPending = false;
    return true;
}

void RhiRtGodRaysPass::RecordReflectionDispatches(nvrhi::ICommandList *pCommandList,
                                                  uint32_t frameIndex,
                                                  const Target &target,
                                                  bool runSunRefl,
                                                  bool runVolumeShafts,
                                                  uint32_t godRaysEnabled)
{
    const uint32_t width = target.width;
    const uint32_t height = target.height;

    AnnounceFrameImages(pCommandList, target);

    // The reflected-segment accumulation (passIndex 1), only while the host's
    // `params.godRaysEnabled` still says the shader is not on the clear path (the input call's
    // return carried the other gate). It adds its inscatter on top of the primary result in the same
    // UAV; the explicit same-state requirement covers the whole gap since that write - the
    // reflect/refract pass in between does not touch image 63 - and documents the write -> read
    // ordering of the accumulation (the backend also re-requires the UAV-binding set on every state
    // set, vulkan-state-tracking.cpp:111). Dispatch before the volume accum/blur so both overlap
    // prior to the final barrier into CmGodRaysFilter.
    if (runSunRefl && godRaysEnabled != 0)
    {
        RequireImageUnorderedAccess(pCommandList, target, IMAGE_GOD_RAYS);
        // When RecordDryTransparencyFroxels, RecordReflRefrPass, and runVolumeShafts are all
        // skipped between RenderInput and RenderReflections on the same command list, NVRHI sees
        // identical binding sets (bindingUpdateMask == 0) and skips re-transitioning the trace
        // SRVs from GENERAL back to SHADER_READ_ONLY_OPTIMAL; require them explicitly.
        for (uint32_t i = 0; i < TRACE_FRAMEBUFFER_BINDING_COUNT; i++)
        {
            if (!TRACE_FRAMEBUFFER_BINDINGS[i].isUAV)
            {
                pCommandList->setTextureState(
                    target.engineTextures[TRACE_FRAMEBUFFER_BINDINGS[i].imageSlot],
                    nvrhi::AllSubresources,
                    nvrhi::ResourceStates::NonPixelShaderResource);
            }
        }

        const uint32_t halfWidth = (width + 1) / 2;
        const uint32_t halfHeight = (height + 1) / 2;
        const uint32_t traceGroupsX = Utils::GetWorkGroupCount(halfWidth, GOD_RAYS_GROUP_SIZE);
        const uint32_t traceGroupsY = Utils::GetWorkGroupCount(halfHeight, GOD_RAYS_GROUP_SIZE);

        const uint32_t passIndexReflections = 1;
        RecordDispatch(pCommandList, tracePipeline,
                       { shadowSet, paramsSets[frameIndex], target.traceFramebufferSet,
                         target.uniformSet, blueNoiseSet, cloudShadowBinding.GetSet() },
                       traceGroupsX, traceGroupsY, 1, &passIndexReflections);
    }

    if (runVolumeShafts)
    {
        RecordVolumeShaftsDispatch(pCommandList, frameIndex, target, width, height, target.halfResLightShafts);
    }

    // The full-resolution bilateral upscale the input call deferred: after every trace pass, so it
    // reads the reflected segments the reflect/refract raygen wrote in between and adds them to the
    // primary result. The blob's framebuffer and uniform bindings live in engine sets 2 and 3, so
    // the two leading placeholder positions are filled with the empty set.
    const uint32_t filterGroupsX = Utils::GetWorkGroupCount(width, GOD_RAYS_GROUP_SIZE);
    const uint32_t filterGroupsY = Utils::GetWorkGroupCount(height, GOD_RAYS_GROUP_SIZE);
    nvrhi::IBindingSet *scatterSet =
        target.halfResLightShafts ? lightShaftFilterHalfSets[frameIndex].Get() : lightShaftFilterSets[frameIndex].Get();
    RecordDispatch(pCommandList, filterPipeline,
                   { emptySet, paramsSets[frameIndex], target.filterFramebufferSet, target.uniformSet,
                     scatterSet },
                   filterGroupsX, filterGroupsY, 1, nullptr);

    // The same restore as the input call: the sampled reads the filter left in a read-only layout go
    // back to UnorderedAccess, so the second call ends the frame with 63/64 in the state the engine
    // and `CmPrepareFinal` expect (64 is left there by its own write above).
    for (uint32_t i = 0; i < GOD_RAYS_RESTORE_IMAGE_COUNT; i++)
    {
        RequireImageUnorderedAccess(pCommandList, target, GOD_RAYS_RESTORE_IMAGES[i]);
    }
    pCommandList->commitBarriers();
}

void RhiRtGodRaysPass::RenderReflections(nvrhi::ICommandList *pCommandList,
                                         uint32_t frameIndex,
                                         const Framebuffers *pFramebuffers,
                                         uint32_t width,
                                         uint32_t height,
                                         nvrhi::IBuffer *pUniformBuffer,
                                         const Params &params)
{
    if (!created || pCommandList == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    if (width == 0 || height == 0)
    {
        return;
    }

    // The hand-off of RenderInput: only a frame whose input call returned true has the params
    // buffer written and the primary march recorded, and only there must the accumulation follow. A
    // call outside that window would read a stale (or unwritten) params buffer and upscale a
    // half-resolution image nothing wrote this frame, so it is a host-side ordering mistake and is
    // skipped with one warning. Consuming the flag also makes a repeated call a no-op.
    bool runSunRefl = false;
    bool runVolumeShafts = false;
    if (!ConsumePendingReflections(frameIndex, runSunRefl, runVolumeShafts))
    {
        return;
    }

    // The static sets and the frame's sets the input call prepared. Re-running the preparation is
    // idempotent and keeps this entry point's own validation, so a shadow map, a blue-noise texture
    // or a framebuffer image the host replaced between the two calls cannot be bound stale.
    if (!PrepareShadowSet() || !PrepareBlueNoiseSet(pCommandList))
    {
        return;
    }

    Target *pTarget = PrepareFrame(frameIndex, pFramebuffers, width, height, pUniformBuffer);
    if (pTarget == nullptr || !EnsureOccluderDependentSets(frameIndex, pCommandList))
    {
        return;
    }

    Target &target = *pTarget;
    if (runVolumeShafts && !PrepareLightShaftVolumeSet(target, frameIndex, pCommandList))
    {
        return;
    }

    RecordReflectionDispatches(
        pCommandList, frameIndex, target, runSunRefl, runVolumeShafts, params.godRaysEnabled);
}

void RhiRtGodRaysPass::ReleaseTargets()
{
    for (nvrhi::ITexture *&texture : occluderDepthTextures)
    {
        texture = nullptr;
    }

    ReleaseLightShaftHistory();

    for (nvrhi::ITexture *&texture : occluderDepthTextures)
    {
        texture = nullptr;
    }
    lightShaftVolumeTexture = nullptr;
    lightShaftInjectionTexture = nullptr;
    lightShaftVolumeSampler = nullptr;
    lightShaftDepthBoundsTexture = nullptr;

    for (Target &target : targets)
    {
        ReleaseTarget(target);
    }
}

bool RhiRtGodRaysPass::AreTargetSetsReady(const Target &target, uint32_t width, uint32_t height)
{
    return target.width == width &&
           target.height == height &&
           target.traceFramebufferSet != nullptr &&
           target.filterFramebufferSet != nullptr &&
           target.accumFramebufferSet != nullptr &&
           target.blurFramebufferSet != nullptr &&
           target.uniformSet != nullptr;
}

bool RhiRtGodRaysPass::AreBlurSetsReadyForOccluder(uint32_t frameIndex,
                                                   nvrhi::ITexture *pExpectedOccluder) const
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return false;
    }

    nvrhi::ITexture *pOccluder =
        pExpectedOccluder != nullptr ? pExpectedOccluder : occluderDepthFallback.Get();
    if (pOccluder == nullptr)
    {
        return false;
    }

    const uint64_t occluderHandle =
        pOccluder->getNativeObject(nvrhi::ObjectTypes::VK_Image).integer;
    return lightShaftBlurSets[frameIndex] != nullptr &&
           lightShaftBlurVSets[frameIndex] != nullptr &&
           lightShaftFilterSets[frameIndex] != nullptr &&
           lightShaftFilterHalfSets[frameIndex] != nullptr &&
           lightShaftBlurFilterOccluderTextures[frameIndex] == pOccluder &&
           lightShaftBlurFilterOccluderHandles[frameIndex] == occluderHandle;
}

bool RhiRtGodRaysPass::IsReadyForParallel(uint32_t frameIndex,
                                          uint32_t width,
                                          uint32_t height,
                                          nvrhi::ITexture *pExpectedOccluder) const
{
    if (!created || frameIndex >= MAX_FRAMES_IN_FLIGHT || width == 0u || height == 0u)
    {
        return false;
    }

    return AreTargetSetsReady(targets[frameIndex], width, height) &&
           lightShaftHistoryTextures[frameIndex] != nullptr &&
           lightShaftHistoryWidth == width &&
           lightShaftHistoryHeight == height &&
           lightShaftHistoryCleared &&
           AreBlurSetsReadyForOccluder(frameIndex, pExpectedOccluder);
}

void RhiRtGodRaysPass::ReleaseFramebufferSets(Target &target)
{
    // Anything a recorded list may still reference has to go through the frame context's retire
    // queue: the sets reference the wraps of engine images the GPU may still be reading. The queue
    // takes its reference now, so the handles below can be cleared immediately.
    if (frameContext != nullptr)
    {
        if (target.traceFramebufferSet != nullptr)
        {
            frameContext->Retire(target.traceFramebufferSet);
        }
        if (target.filterFramebufferSet != nullptr)
        {
            frameContext->Retire(target.filterFramebufferSet);
        }
        if (target.accumFramebufferSet != nullptr)
        {
            frameContext->Retire(target.accumFramebufferSet);
        }
        if (target.blurFramebufferSet != nullptr)
        {
            frameContext->Retire(target.blurFramebufferSet);
        }
    }

    target.traceFramebufferSet = nullptr;
    target.filterFramebufferSet = nullptr;
    target.accumFramebufferSet = nullptr;
    target.blurFramebufferSet = nullptr;
}

void RhiRtGodRaysPass::ReleaseFramebufferTarget(Target &target)
{
    ReleaseFramebufferSets(target);

    if (frameContext != nullptr)
    {
        for (uint32_t i = 0; i < GOD_RAYS_IMAGE_COUNT; i++)
        {
            if (target.engineTextures[i] == nullptr)
            {
                continue;
            }
            bool seen = false;
            for (uint32_t j = 0; j < i; j++)
            {
                if (target.engineTextures[j] == target.engineTextures[i])
                {
                    seen = true;
                    break;
                }
            }
            if (!seen)
            {
                frameContext->Retire(target.engineTextures[i]);
            }
        }
        if (target.idleFilteredTexture != nullptr)
        {
            frameContext->Retire(target.idleFilteredTexture);
        }
    }

    for (nvrhi::TextureHandle &texture : target.engineTextures)
    {
        texture = nullptr;
    }

    target.idleFilteredTexture = nullptr;
    target.idleFilteredHandle = 0;
    target.idleFilteredWidth = 0;
    target.idleFilteredHeight = 0;
    target.idleFilteredCleared = false;
    std::memset(target.imageHandles, 0, sizeof(target.imageHandles));
    target.width = 0;
    target.height = 0;
}

void RhiRtGodRaysPass::ReleaseTarget(Target &target)
{
    ReleaseFramebufferTarget(target);

    if (frameContext != nullptr && target.uniformSet != nullptr)
    {
        frameContext->Retire(target.uniformSet);
    }

    target.uniformSet = nullptr;
    target.uniformBuffer = nullptr;

    if (frameContext != nullptr && target.lightShaftVolumeSet != nullptr)
    {
        frameContext->Retire(target.lightShaftVolumeSet);
    }

    target.lightShaftVolumeSet = nullptr;
    target.lightShaftVolumeTexture = nullptr;
    target.lightShaftInjectionTexture = nullptr;
    target.lightShaftVolumeSampler = nullptr;
    target.smokeNoiseTexture = nullptr;
    target.smokeNoiseSampler = nullptr;
    target.lightShaftDepthBoundsTexture = nullptr;
    target.occluderDepthTexture = nullptr;
    target.occluderDepthHandle = 0;

    // A released frame has no recorded input to continue from; a resize between the two entry
    // points therefore disarms the reflected half.
    target.reflectionsPending = false;
    target.sunReflectionsPending = false;
    target.volumeShaftsPending = false;
}

bool RhiRtGodRaysPass::LoadShader(const char *pFileName, nvrhi::ShaderType type, nvrhi::ShaderHandle &result)
{
    const std::string path = shaderFolderPath + pFileName;

    // The helper stays silent about a missing or unreadable blob, so that this class keeps its own
    // warning and its 'created == false' path (RhiPipeline.h).
    result = rhi::loadShader(device, path, type, pFileName);
    if (result == nullptr)
    {
        LogMessage(print, "Warning: RHI: cannot load the god-rays pass shader \"" + path + "\"");
        return false;
    }

    return true;
}
