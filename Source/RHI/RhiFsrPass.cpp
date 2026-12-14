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

#include "RhiFsrPass.h"

#include "RhiFrameContext.h"
#include "RhiTextureSource.h"

#include "../FSR.h"
#include "../Framebuffers.h"
#include "../Generated/ShaderCommonCFramebuf.h"
#include "../RenderResolutionHelper.h"

#include <cstring>
#include <memory>
#include <string>

using namespace qray;

namespace
{

void LogMessage(const RhiFsrPass::PrintFunction &print, const std::string &message)
{
    if (print != nullptr)
    {
        print(message.c_str());
    }
}

// The engine images of the module, in the slot order of RhiFsrPass::ImageSlot: the three inputs of
// `FidelityFX::FSR::Apply` and the output it writes (FSR.cpp:392-410). The sizes come from the
// generated flags: 12/28/31 are render-sized, 30 carries UPSCALED_SIZE
// (ShFramebuffers_Flags[30], Generated/ShaderCommonCFramebuf.cpp), and the module checks exactly
// that split in PrepareTarget.
constexpr uint32_t FSR_IMAGE_COUNT = 4;
constexpr FramebufferImageIndex FSR_IMAGES[FSR_IMAGE_COUNT] =
{
    FB_IMAGE_INDEX_FINAL,          // 28  color   B10G11R11_UFLOAT_PACK32  render size
    FB_IMAGE_INDEX_DEPTH_NDC,      // 12  depth   R32_SFLOAT               render size
    FB_IMAGE_INDEX_MOTION_DLSS,    // 31  motion  R16G16_SFLOAT            render size
    FB_IMAGE_INDEX_UPSCALED_PING,  // 29  output  B10G11R11_UFLOAT_PACK32  upscaled size
};
static_assert(FSR_IMAGE_COUNT == 4, "RhiFsrPass::Target is sized by the four images");
static_assert(FSR_IMAGES[RhiFsrPass::IMAGE_OUTPUT] == FB_IMAGE_INDEX_UPSCALED_PING,
              "the module's output slot has to be the image FSR::Apply writes");

const char *const FSR_IMAGE_DEBUG_NAMES[FSR_IMAGE_COUNT] =
{
    "FINAL",
    "DEPTH_NDC",
    "MOTION_DLSS",
    "UPSCALED_PING",
};

VkFormat MapReactiveMaskFormat(nvrhi::Format format)
{
    switch (format)
    {
        case nvrhi::Format::R8_UNORM:
            return VK_FORMAT_R8_UNORM;
        case nvrhi::Format::RGBA8_UNORM:
            return VK_FORMAT_R8G8B8A8_UNORM;
        case nvrhi::Format::R16_FLOAT:
            return VK_FORMAT_R16_SFLOAT;
        default:
            return VK_FORMAT_UNDEFINED;
    }
}

bool BuildReactiveMask(nvrhi::ITexture *pReactiveMask,
                       const ResolutionState &resolutionState,
                       const RhiFsrPass::PrintFunction &print,
                       bool &warnedInvalidReactiveMask,
                       FidelityFX::FsrReactiveMask &outMask)
{
    if (pReactiveMask == nullptr)
    {
        return false;
    }

    const nvrhi::TextureDesc &desc = pReactiveMask->getDesc();
    const VkFormat vkFormat = MapReactiveMaskFormat(desc.format);
    const VkImage image = static_cast<VkImage>(
        pReactiveMask->getNativeObject(nvrhi::ObjectTypes::VK_Image).pointer);

    if (vkFormat == VK_FORMAT_UNDEFINED ||
        image == VK_NULL_HANDLE ||
        desc.width != resolutionState.renderWidth ||
        desc.height != resolutionState.renderHeight)
    {
        if (!warnedInvalidReactiveMask)
        {
            warnedInvalidReactiveMask = true;
            LogMessage(print, "Warning: RHI: ignoring invalid FSR reactive mask texture");
        }
        return false;
    }

    outMask.image = image;
    outMask.format = vkFormat;
    outMask.width = desc.width;
    outMask.height = desc.height;
    return true;
}

}

RhiFsrPass::RhiFsrPass() = default;

RhiFsrPass::~RhiFsrPass()
{
    if (device != nullptr)
    {
        // The wraps reference engine images; the host destroys the pass while it can still idle the
        // device (VulkanDevice does that before the skeleton as well), so nothing has to go through
        // a retire queue here.
        device->waitForIdle();
    }

    for (Target &target : targets)
    {
        target.finalTexture = nullptr;
        target.depthNdcTexture = nullptr;
        target.motionTexture = nullptr;
        target.outputTexture = nullptr;
        target.valid = false;
    }
}

bool RhiFsrPass::Create(nvrhi::IDevice *pDevice,
                        rhi::RhiFrameContext *pFrameContext,
                        FidelityFX::FSR *pFsr,
                        PrintFunction pfnPrint)
{
    if (created)
    {
        return true;
    }

    device = pDevice;
    print = std::move(pfnPrint);
    frameContext = pFrameContext;
    fsr = pFsr;

    if (device == nullptr)
    {
        LogMessage(print, "Warning: RHI: the FSR pass needs an RHI device");
        return false;
    }

    if (frameContext == nullptr || !frameContext->IsCreated())
    {
        LogMessage(print, "Warning: RHI: the FSR pass needs the frame context of the RHI layer");
        return false;
    }

    if (fsr == nullptr)
    {
        LogMessage(print, "Warning: RHI: the FSR pass needs the engine's FidelityFX FSR object");
        return false;
    }

    // No Vulkan object of its own: the FFX context, the render/upscale sizes and the jitter phase
    // belong to the engine object, and a missing FSR provider in the DLL only surfaces when Apply
    // is called (the technique may be switched after Create).
    created = true;
    return true;
}

bool RhiFsrPass::Render(const RenderParams &params)
{
    ResolutionState resolutionState = {};
    if (!ValidateRenderInputs(params, resolutionState))
    {
        return false;
    }

    Target &target = targets[params.frameIndex];
    if (!PrepareTarget(params.frameIndex, target, *params.pFramebuffers, resolutionState))
    {
        return false;
    }

    FidelityFX::FsrReactiveMask reactiveMask = {};
    const bool hasReactiveMask = BuildReactiveMask(
        params.pReactiveMask, resolutionState, print, warnedInvalidReactiveMask, reactiveMask);
    nvrhi::ITexture *const activeReactiveTexture = hasReactiveMask ? params.pReactiveMask : nullptr;

    // The interop discipline (the class comment): declare the engine's resting state for all
    // wraps (and flush the optional reactive mask to UnorderedAccess) before the native FFX call
    // records its own barriers.
    AnnounceAndFlushStates(params.pCommandList, target, activeReactiveTexture);

    const VkCommandBuffer nativeCmdBuffer = static_cast<VkCommandBuffer>(
        params.pCommandList->getNativeObject(nvrhi::ObjectTypes::VK_CommandBuffer).pointer);

    if (nativeCmdBuffer == VK_NULL_HANDLE)
    {
        if (!warnedNoNativeCommandBuffer)
        {
            warnedNoNativeCommandBuffer = true;
            LogMessage(print, "Warning: RHI: the FSR pass got no native command buffer, the upscale is skipped");
        }
        return false;
    }

    FidelityFX::FsrApplyParams applyParams;
    applyParams.cmd = nativeCmdBuffer;
    applyParams.frameIndex = params.frameIndex;
    applyParams.pFramebuffers = params.pFramebuffers;
    applyParams.pRenderResolution = params.pRenderResolution;
    applyParams.jitterOffset = params.jitterOffset;
    applyParams.timeDelta = params.timeDelta;
    applyParams.nearPlane = params.nearPlane;
    applyParams.farPlane = params.farPlane;
    applyParams.fovVerticalRad = params.fovVerticalRad;
    applyParams.resetAccumulation = params.resetAccumulation;
    applyParams.pReactiveMask = hasReactiveMask ? &reactiveMask : nullptr;

    const FramebufferImageIndex output = fsr->Apply(applyParams);
    if (output != FB_IMAGE_INDEX_UPSCALED_PING)
    {
        RecoverFailedDispatch(params.pCommandList, target, activeReactiveTexture);
        return false;
    }

    return true;
}

bool RhiFsrPass::Render(nvrhi::ICommandList *pCommandList,
                        uint32_t frameIndex,
                        const Framebuffers *pFramebuffers,
                        const RenderResolutionHelper &renderResolution,
                        QrFloat2D jitterOffset,
                        float timeDelta,
                        float nearPlane,
                        float farPlane,
                        float fovVerticalRad,
                        bool resetAccumulation)
{
    RenderParams params;
    params.pCommandList = pCommandList;
    params.frameIndex = frameIndex;
    params.pFramebuffers = pFramebuffers;
    params.pRenderResolution = &renderResolution;
    params.jitterOffset = jitterOffset;
    params.timeDelta = timeDelta;
    params.nearPlane = nearPlane;
    params.farPlane = farPlane;
    params.fovVerticalRad = fovVerticalRad;
    params.resetAccumulation = resetAccumulation;
    return Render(params);
}

nvrhi::ITexture *RhiFsrPass::GetOutputTexture(uint32_t frameIndex) const
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return nullptr;
    }

    const Target &target = targets[frameIndex];
    return target.valid ? target.outputTexture.Get() : nullptr;
}

bool RhiFsrPass::IsSteadyStateForFrame(uint32_t frameIndex,
                                        const Framebuffers *pFramebuffers,
                                        const RenderResolutionHelper &renderResolution) const
{
    if (!created || frameIndex >= MAX_FRAMES_IN_FLIGHT || pFramebuffers == nullptr)
    {
        return false;
    }

    const Target &target = targets[frameIndex];
    if (!target.valid)
    {
        return false;
    }

    const ResolutionState &resolutionState = renderResolution.GetResolutionState();
    if (target.width != resolutionState.renderWidth || target.height != resolutionState.renderHeight ||
        target.upscaledWidth != resolutionState.upscaledWidth ||
        target.upscaledHeight != resolutionState.upscaledHeight)
    {
        return false;
    }

    for (uint32_t i = 0; i < IMAGE_COUNT; i++)
    {
        const auto [image, view, format, extent] =
            pFramebuffers->GetImageHandles(FSR_IMAGES[i], frameIndex, resolutionState);
        (void)view;
        (void)format;
        const uint64_t handle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(image));
        if (handle == 0 || target.imageHandles[i] != handle ||
            extent.width == 0 || extent.height == 0)
        {
            return false;
        }
    }
    return true;
}

void RhiFsrPass::ReleaseTargets()
{
    for (Target &target : targets)
    {
        ReleaseTarget(target);
    }
}

bool RhiFsrPass::PrepareTarget(uint32_t frameIndex,
                               Target &target,
                               const Framebuffers &framebuffers,
                               const ResolutionState &resolutionState)
{
    // The four engine images of this slot, with the extents their size classes predict.
    // `GetImageHandles` resolves the engine's per-slot swap inside (Framebuffers.cpp:33-53), so the
    // handles are the ones `FSR::Apply` will resolve again for the barriers and the descriptors.
    VkImage images[IMAGE_COUNT] = {};
    VkImageView views[IMAGE_COUNT] = {};
    VkFormat formats[IMAGE_COUNT] = {};
    VkExtent2D extents[IMAGE_COUNT] = {};

    for (uint32_t i = 0; i < IMAGE_COUNT; i++)
    {
        const auto [image, view, format, extent] =
            framebuffers.GetImageHandles(FSR_IMAGES[i], frameIndex, resolutionState);

        images[i] = image;
        views[i] = view;
        formats[i] = format;
        extents[i] = extent;

        if (image == VK_NULL_HANDLE || format == VK_FORMAT_UNDEFINED)
        {
            if (!warnedMissingImages)
            {
                warnedMissingImages = true;
                LogMessage(print, std::string("Warning: RHI: the FSR pass got no usable engine image \"") +
                                      FSR_IMAGE_DEBUG_NAMES[i] + "\", the upscale is skipped");
            }
            target.valid = false;
            return false;
        }
    }

    // The size classes: FINAL/DEPTH_NDC/MOTION_DLSS are render-sized, the output upscaled-sized.
    // `GetImageHandles` derives the extent from the same ResolutionState and the generated flags
    // (Framebuffers::GetFramebufSize), so this check is the module's assertion that its table names
    // the images the engine's flags put in those classes; a mismatch is an engine-side size-class
    // change the module has to follow, not a frame error.
    const VkExtent2D expected[IMAGE_COUNT] =
    {
        { resolutionState.renderWidth, resolutionState.renderHeight },
        { resolutionState.renderWidth, resolutionState.renderHeight },
        { resolutionState.renderWidth, resolutionState.renderHeight },
        { resolutionState.upscaledWidth, resolutionState.upscaledHeight },
    };

    for (uint32_t i = 0; i < IMAGE_COUNT; i++)
    {
        if (extents[i].width != expected[i].width || extents[i].height != expected[i].height)
        {
            if (!warnedUnexpectedSize)
            {
                warnedUnexpectedSize = true;
                LogMessage(print, std::string("Warning: RHI: the FSR pass got \"") +
                                      FSR_IMAGE_DEBUG_NAMES[i] +
                                      "\" of an extent its size class does not predict, the upscale is skipped");
            }
            target.valid = false;
            return false;
        }
    }

    uint64_t imageHandles[IMAGE_COUNT] = {};
    uint64_t viewHandles[IMAGE_COUNT] = {};
    for (uint32_t i = 0; i < IMAGE_COUNT; i++)
    {
        // The view handles are not consumed by the wrappers (NVRHI builds its own views from the
        // desc); they are kept in the slots for call-site symmetry with the sibling modules.
        imageHandles[i] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(images[i]));
        viewHandles[i] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(views[i]));
    }

    bool targetChanged = !target.valid ||
                         target.width != resolutionState.renderWidth ||
                         target.height != resolutionState.renderHeight ||
                         target.upscaledWidth != resolutionState.upscaledWidth ||
                         target.upscaledHeight != resolutionState.upscaledHeight;

    for (uint32_t i = 0; i < IMAGE_COUNT; i++)
    {
        targetChanged = targetChanged || target.imageHandles[i] != imageHandles[i];
    }

    if (targetChanged)
    {
        // The engine re-created its framebuffers (a resize or a format change) or the resolution
        // changed: retire the old wraps and rebuild. Retiring first is safe even if the rebuild
        // below fails - the next frame retries, and the pass stays skipped until it succeeds.
        ReleaseTarget(target);

        const std::string frameTag = std::to_string(frameIndex);

        // The three inputs are the engine's GENERAL-resting storage images, so they take
        // wrapEngineStorageImage like every other RHI module's framebuffer images. The output takes
        // wrapEngineRenderTarget: FSR writes it through its own Vulkan pipeline, but the host's
        // follow-up is a copy (a copy source needs no flag) or a direct sample, and a later UI
        // increment may bind it as a colour attachment, which NVRHI's validation requires
        // isRenderTarget for (validation-device.cpp:719-727); wrapEngineRenderTarget carries both
        // flags. Both helpers document their state contracts in RhiTextureSource.h.
        target.finalTexture = rhi::wrapEngineStorageImage(
            device, imageHandles[IMAGE_FINAL], viewHandles[IMAGE_FINAL], formats[IMAGE_FINAL],
            extents[IMAGE_FINAL].width, extents[IMAGE_FINAL].height,
            "RhiFsrPass " + std::string(FSR_IMAGE_DEBUG_NAMES[IMAGE_FINAL]) + " frame " + frameTag);
        target.depthNdcTexture = rhi::wrapEngineStorageImage(
            device, imageHandles[IMAGE_DEPTH_NDC], viewHandles[IMAGE_DEPTH_NDC], formats[IMAGE_DEPTH_NDC],
            extents[IMAGE_DEPTH_NDC].width, extents[IMAGE_DEPTH_NDC].height,
            "RhiFsrPass " + std::string(FSR_IMAGE_DEBUG_NAMES[IMAGE_DEPTH_NDC]) + " frame " + frameTag);
        target.motionTexture = rhi::wrapEngineStorageImage(
            device, imageHandles[IMAGE_MOTION], viewHandles[IMAGE_MOTION], formats[IMAGE_MOTION],
            extents[IMAGE_MOTION].width, extents[IMAGE_MOTION].height,
            "RhiFsrPass " + std::string(FSR_IMAGE_DEBUG_NAMES[IMAGE_MOTION]) + " frame " + frameTag);
        target.outputTexture = rhi::wrapEngineRenderTarget(
            device, imageHandles[IMAGE_OUTPUT], viewHandles[IMAGE_OUTPUT], formats[IMAGE_OUTPUT],
            extents[IMAGE_OUTPUT].width, extents[IMAGE_OUTPUT].height,
            "RhiFsrPass " + std::string(FSR_IMAGE_DEBUG_NAMES[IMAGE_OUTPUT]) + " frame " + frameTag);

        if (target.finalTexture == nullptr || target.depthNdcTexture == nullptr ||
            target.motionTexture == nullptr || target.outputTexture == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to wrap an engine image of the FSR pass");
            ReleaseTarget(target);
            return false;
        }

        std::memcpy(target.imageHandles, imageHandles, sizeof(target.imageHandles));
        target.width = resolutionState.renderWidth;
        target.height = resolutionState.renderHeight;
        target.upscaledWidth = resolutionState.upscaledWidth;
        target.upscaledHeight = resolutionState.upscaledHeight;
        target.valid = true;
    }

    return true;
}

void RhiFsrPass::ReleaseTarget(Target &target)
{
    // std::addressof, because nvrhi::RefCountPtr overloads operator& to return the address of the
    // stored pointer (resource.h:307-310).
    nvrhi::TextureHandle *const textures[IMAGE_COUNT] =
    {
        std::addressof(target.finalTexture),
        std::addressof(target.depthNdcTexture),
        std::addressof(target.motionTexture),
        std::addressof(target.outputTexture),
    };

    if (frameContext != nullptr)
    {
        for (nvrhi::TextureHandle *texture : textures)
        {
            if (*texture != nullptr)
            {
                frameContext->Retire(*texture);
            }
        }
    }

    for (nvrhi::TextureHandle *texture : textures)
    {
        *texture = nullptr;
    }

    std::memset(target.imageHandles, 0, sizeof(target.imageHandles));
    target.width = 0;
    target.height = 0;
    target.upscaledWidth = 0;
    target.upscaledHeight = 0;
    target.valid = false;
}

bool RhiFsrPass::ValidateRenderInputs(const RenderParams &params, ResolutionState &outResolution)
{
    if (!created || params.pCommandList == nullptr ||
        params.frameIndex >= MAX_FRAMES_IN_FLIGHT ||
        params.pRenderResolution == nullptr)
    {
        return false;
    }

    if (params.pFramebuffers == nullptr)
    {
        if (!warnedMissingFramebuffers)
        {
            warnedMissingFramebuffers = true;
            LogMessage(print, "Warning: RHI: the FSR pass got no engine framebuffers, the upscale is skipped");
        }
        return false;
    }

    outResolution = params.pRenderResolution->GetResolutionState();
    return outResolution.renderWidth > 0 && outResolution.renderHeight > 0 &&
           outResolution.upscaledWidth > 0 && outResolution.upscaledHeight > 0;
}

void RhiFsrPass::AnnounceAndFlushStates(nvrhi::ICommandList *pCommandList,
                                        const Target &target,
                                        nvrhi::ITexture *pReactiveMask) const
{
    nvrhi::ITexture *const textures[IMAGE_COUNT] =
    {
        target.finalTexture.Get(),
        target.depthNdcTexture.Get(),
        target.motionTexture.Get(),
        target.outputTexture.Get(),
    };

    for (nvrhi::ITexture *texture : textures)
    {
        // The engine leaves every framebuffer image in VK_IMAGE_LAYOUT_GENERAL (Framebuffers
        // creates each image and barriers it there immediately, Framebuffers.cpp:764-768) - NVRHI's
        // UnorderedAccess - and that is also the `oldLayout` the engine's forward barrier names for
        // all four (FSR.cpp:107-108). A native wrap keeps no state between command lists
        // (RhiTextureSource.h), so the true state is announced here.
        pCommandList->beginTrackingTextureState(texture, nvrhi::AllSubresources,
                                                nvrhi::ResourceStates::UnorderedAccess);
    }

    if (pReactiveMask != nullptr && !pReactiveMask->getDesc().keepInitialState)
    {
        pCommandList->beginTrackingTextureState(pReactiveMask, nvrhi::AllSubresources,
                                                nvrhi::ResourceStates::UnorderedAccess);
    }

    for (nvrhi::ITexture *texture : textures)
    {
        // The same-state UnorderedAccess requirement queues NVRHI's same-state UAV barrier
        // (state-tracking.cpp:184-207): a memory dependency from the earlier shader writes to the
        // FFX dispatch (UnorderedAccess maps to ALL_COMMANDS with SHADER_READ|SHADER_WRITE,
        // vulkan-constants.cpp:242-245), and, together with any transition an earlier pass still
        // holds pending, the material `commitBarriers` below flushes.
        pCommandList->setTextureState(texture, nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::UnorderedAccess);
    }

    if (pReactiveMask != nullptr)
    {
        pCommandList->setTextureState(pReactiveMask, nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::UnorderedAccess);
    }

    // The flush, and the point of the whole sequence: NVRHI records the barriers it queued on this
    // list here, before the engine's own FFX barriers are recorded on the same native command
    // buffer. Without it a pending barrier - the compose's restore of the images it sampled and
    // wrote, FINAL and MOTION_DLSS among them - would be recorded after the FFX dispatch and the
    // engine's `oldLayout = GENERAL` would name a layout the image is not in.
    pCommandList->commitBarriers();
}

void RhiFsrPass::RecoverFailedDispatch(nvrhi::ICommandList *pCommandList,
                                       const Target &target,
                                       nvrhi::ITexture *pReactiveMask)
{
    nvrhi::ITexture *const inputs[3] =
    {
        target.finalTexture.Get(),
        target.depthNdcTexture.Get(),
        target.motionTexture.Get(),
    };

    for (nvrhi::ITexture *texture : inputs)
    {
        pCommandList->beginTrackingTextureState(texture, nvrhi::AllSubresources,
                                                nvrhi::ResourceStates::UnorderedAccess);
        pCommandList->setTextureState(texture, nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::UnorderedAccess);
    }
    if (pReactiveMask != nullptr)
    {
        if (!pReactiveMask->getDesc().keepInitialState)
        {
            pCommandList->beginTrackingTextureState(pReactiveMask, nvrhi::AllSubresources,
                                                    nvrhi::ResourceStates::UnorderedAccess);
        }
        pCommandList->setTextureState(pReactiveMask, nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::UnorderedAccess);
    }
    pCommandList->setTextureState(target.outputTexture, nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->commitBarriers();

    if (!warnedFailedDispatch)
    {
        warnedFailedDispatch = true;
        LogMessage(print, "Warning: RHI: the FSR upscale produced no output, the TAAU path has to cover the frame");
    }
}
