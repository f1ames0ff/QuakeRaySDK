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

#include "RhiMotionBlurPass.h"

#include "RhiFrameContext.h"
#include "RhiPipeline.h"
#include "RhiResources.h"
#include "RhiTextureSource.h"

#include "../Framebuffers.h"
#include "../Generated/ShaderCommonC.h"
#include "../Generated/ShaderCommonCFramebuf.h"
#include "../Utils.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <string>
#include <utility>

using namespace qray;

namespace
{

const char *const VELOCITY_SHADER_FILE_NAME = "CmMotionBlurVelocity.comp.spv";
const char *const NEIGHBOR_SHADER_FILE_NAME = "CmMotionBlurNeighborMax.comp.spv";
const char *const APPLY_SHADER_FILE_NAME = "CmMotionBlurApply.comp.spv";

constexpr uint32_t FRAMEBUFFER_UAV_OFFSET = 0;
constexpr uint32_t FRAMEBUFFER_SRV_OFFSET = ShFramebuffers_Count;
constexpr uint32_t PUSH_CONSTANT_SIZE = 16;

constexpr FramebufferImageIndex ENGINE_IMAGES[8] =
{
    FB_IMAGE_INDEX_UPSCALED_PING,
    FB_IMAGE_INDEX_UPSCALED_PONG,
    FB_IMAGE_INDEX_DEPTH_WORLD,
    FB_IMAGE_INDEX_SURFACE_POSITION,
    FB_IMAGE_INDEX_MOTION_DLSS,
    FB_IMAGE_INDEX_MOTION,
    FB_IMAGE_INDEX_THROUGHPUT,
    FB_IMAGE_INDEX_IS_SKY,
};

struct VelocityPush
{
    float intensity;
    float cameraMotionScale;
    float maxBlurRadiusPx;
    uint32_t blurFirstPersonWeapon;
};
static_assert(sizeof(VelocityPush) == PUSH_CONSTANT_SIZE);

struct NeighborPush
{
    float displayWidth;
    float displayHeight;
    float pad0;
    float pad1;
};
static_assert(sizeof(NeighborPush) == PUSH_CONSTANT_SIZE);

struct ApplyPush
{
    uint32_t sampleCount;
    uint32_t pad0;
    uint32_t pad1;
    uint32_t pad2;
};
static_assert(sizeof(ApplyPush) == PUSH_CONSTANT_SIZE);

uint32_t GetFramebufferUavSlot(FramebufferImageIndex image)
{
    return ShFramebuffers_Bindings[image] - FRAMEBUFFER_UAV_OFFSET;
}

uint32_t GetFramebufferSrvSlot(FramebufferImageIndex image)
{
    return ShFramebuffers_Sampled_Bindings[image] - FRAMEBUFFER_SRV_OFFSET;
}

void LogMessage(const RhiMotionBlurPass::PrintFunction &print, const std::string &message)
{
    if (print != nullptr)
    {
        print(message.c_str());
    }
}

std::string NormalizeShaderFolder(const char *pShaderFolderPath)
{
    if (pShaderFolderPath == nullptr || pShaderFolderPath[0] == '\0')
    {
        return {};
    }

    std::string path(pShaderFolderPath);
    if (path.back() != '/' && path.back() != '\\')
    {
        path.push_back('/');
    }
    return path;
}

template <typename HandleT>
void RetireAndClear(rhi::RhiFrameContext *pFrameContext, HandleT &handle)
{
    if (pFrameContext != nullptr && handle != nullptr)
    {
        pFrameContext->Retire(handle);
    }
    handle = nullptr;
}

nvrhi::TextureHandle CreateRg16fTexture(nvrhi::IDevice *pDevice,
                                        uint32_t width,
                                        uint32_t height,
                                        const std::string &debugName)
{
    nvrhi::TextureDesc desc;
    desc.dimension = nvrhi::TextureDimension::Texture2D;
    desc.format = nvrhi::Format::RG16_FLOAT;
    desc.width = width;
    desc.height = height;
    desc.mipLevels = 1;
    desc.isShaderResource = true;
    desc.isUAV = true;
    desc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    desc.keepInitialState = true;
    return rhi::createTexture(pDevice, desc, debugName);
}

nvrhi::ComputePipelineHandle CreatePipelineWithLayouts(nvrhi::IDevice *pDevice,
                                                       nvrhi::IShader *pShader,
                                                       std::initializer_list<nvrhi::IBindingLayout *> layouts,
                                                       const char *pDebugName)
{
    nvrhi::ComputePipelineDesc desc;
    desc.setComputeShader(pShader);
    for (nvrhi::IBindingLayout *pLayout : layouts)
    {
        desc.addBindingLayout(pLayout);
    }
    return rhi::createComputePipeline(pDevice, desc, pDebugName);
}

bool HasValidRenderInputs(const RhiMotionBlurPass::RenderInputs &inputs)
{
    return inputs.renderWidth > 0 && inputs.renderHeight > 0 &&
           inputs.upscaledWidth > 0 && inputs.upscaledHeight > 0;
}

struct DispatchArgs
{
    nvrhi::IComputePipeline *pPipeline = nullptr;
    std::array<nvrhi::IBindingSet *, 3> sets{};
    uint32_t groupsX = 0;
    uint32_t groupsY = 0;
    const void *pPushData = nullptr;
    uint32_t pushSize = 0;
};

void DispatchCompute(nvrhi::ICommandList *pCommandList, const DispatchArgs &args)
{
    nvrhi::ComputeState state;
    state.setPipeline(args.pPipeline);
    for (nvrhi::IBindingSet *pSet : args.sets)
    {
        if (pSet != nullptr)
        {
            state.addBindingSet(pSet);
        }
    }

    pCommandList->setComputeState(state);
    if (args.pPushData != nullptr && args.pushSize > 0)
    {
        pCommandList->setPushConstants(args.pPushData, args.pushSize);
    }
    pCommandList->dispatch(args.groupsX, args.groupsY, 1);
}

void WarnOnce(const RhiMotionBlurPass::PrintFunction &print, bool &warnedFlag, const char *pMessage)
{
    if (!warnedFlag)
    {
        warnedFlag = true;
        LogMessage(print, pMessage);
    }
}

} // namespace

RhiMotionBlurPass::RhiMotionBlurPass() = default;

RhiMotionBlurPass::~RhiMotionBlurPass()
{
    if (device != nullptr)
    {
        device->waitForIdle();
    }

    for (Target &target : targets)
    {
        ClearTarget(target);
    }

    linearSampler = nullptr;
    applyPipeline = nullptr;
    neighborPipeline = nullptr;
    velocityPipeline = nullptr;
    pushConstantLayout = nullptr;
    applyInputLayout = nullptr;
    neighborLayout = nullptr;
    velocityOutputLayout = nullptr;
    uniformLayout = nullptr;
    applyFramebufferLayout = nullptr;
    velocityFramebufferLayout = nullptr;
    applyShader = nullptr;
    neighborShader = nullptr;
    velocityShader = nullptr;
}

bool RhiMotionBlurPass::Create(nvrhi::IDevice *pDevice,
                               rhi::RhiFrameContext *pFrameContext,
                               const char *pShaderFolderPath,
                               PrintFunction pfnPrint)
{
    if (created)
    {
        return true;
    }

    device = pDevice;
    frameContext = pFrameContext;
    print = std::move(pfnPrint);
    shaderFolderPath = NormalizeShaderFolder(pShaderFolderPath);

    if (device == nullptr)
    {
        LogMessage(print, "Warning: RHI: the motion-blur pass needs an RHI device");
        return false;
    }

    if (frameContext == nullptr || !frameContext->IsCreated())
    {
        LogMessage(print, "Warning: RHI: the motion-blur pass needs the frame context of the RHI layer");
        return false;
    }

    if (!LoadShaders() || !CreateBindingLayouts() || !CreatePipelines())
    {
        return false;
    }

    const nvrhi::SamplerDesc samplerDesc = nvrhi::SamplerDesc()
        .setMinFilter(true)
        .setMagFilter(true)
        .setMipFilter(false)
        .setAllAddressModes(nvrhi::SamplerAddressMode::ClampToEdge);

    linearSampler = rhi::createSampler(device, samplerDesc, "RhiMotionBlurPass linear sampler");
    if (linearSampler == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the motion-blur pass sampler");
        return false;
    }

    created = true;
    return true;
}

bool RhiMotionBlurPass::LoadShaders()
{
    velocityShader = rhi::loadShader(device, shaderFolderPath + VELOCITY_SHADER_FILE_NAME,
                                     nvrhi::ShaderType::Compute, VELOCITY_SHADER_FILE_NAME);
    if (velocityShader == nullptr)
    {
        LogMessage(print, "Warning: RHI: cannot load the motion-blur shader \"" +
                              shaderFolderPath + VELOCITY_SHADER_FILE_NAME + "\"");
        return false;
    }

    neighborShader = rhi::loadShader(device, shaderFolderPath + NEIGHBOR_SHADER_FILE_NAME,
                                     nvrhi::ShaderType::Compute, NEIGHBOR_SHADER_FILE_NAME);
    if (neighborShader == nullptr)
    {
        LogMessage(print, "Warning: RHI: cannot load the motion-blur shader \"" +
                              shaderFolderPath + NEIGHBOR_SHADER_FILE_NAME + "\"");
        return false;
    }

    applyShader = rhi::loadShader(device, shaderFolderPath + APPLY_SHADER_FILE_NAME,
                                  nvrhi::ShaderType::Compute, APPLY_SHADER_FILE_NAME);
    if (applyShader == nullptr)
    {
        LogMessage(print, "Warning: RHI: cannot load the motion-blur shader \"" +
                              shaderFolderPath + APPLY_SHADER_FILE_NAME + "\"");
        return false;
    }

    return true;
}

bool RhiMotionBlurPass::CreateBindingLayouts()
{
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setShaderResourceOffset(FRAMEBUFFER_SRV_OFFSET)
                                   .setUnorderedAccessViewOffset(FRAMEBUFFER_UAV_OFFSET));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(GetFramebufferSrvSlot(FB_IMAGE_INDEX_DEPTH_WORLD)));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(GetFramebufferSrvSlot(FB_IMAGE_INDEX_SURFACE_POSITION)));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(GetFramebufferSrvSlot(FB_IMAGE_INDEX_MOTION_DLSS)));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(GetFramebufferSrvSlot(FB_IMAGE_INDEX_MOTION)));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(GetFramebufferSrvSlot(FB_IMAGE_INDEX_THROUGHPUT)));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(GetFramebufferSrvSlot(FB_IMAGE_INDEX_IS_SKY)));
        velocityFramebufferLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setShaderResourceOffset(FRAMEBUFFER_SRV_OFFSET)
                                   .setUnorderedAccessViewOffset(FRAMEBUFFER_UAV_OFFSET));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(GetFramebufferSrvSlot(FB_IMAGE_INDEX_DEPTH_WORLD)));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(GetFramebufferSrvSlot(FB_IMAGE_INDEX_SURFACE_POSITION)));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(GetFramebufferSrvSlot(FB_IMAGE_INDEX_UPSCALED_PING)));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(GetFramebufferUavSlot(FB_IMAGE_INDEX_UPSCALED_PONG)));
        applyFramebufferLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setConstantBufferOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(BINDING_GLOBAL_UNIFORM));
        uniformLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setUnorderedAccessViewOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(1));
        velocityOutputLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setShaderResourceOffset(0)
                                   .setUnorderedAccessViewOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(1));
        neighborLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setShaderResourceOffset(0)
                                   .setSamplerOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(1));
        desc.addItem(nvrhi::BindingLayoutItem::Sampler(2));
        applyInputLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.addItem(nvrhi::BindingLayoutItem::PushConstants(0, PUSH_CONSTANT_SIZE));
        pushConstantLayout = device->createBindingLayout(desc);
    }

    const bool allLayoutsReady =
        velocityFramebufferLayout != nullptr && applyFramebufferLayout != nullptr &&
        uniformLayout != nullptr && velocityOutputLayout != nullptr &&
        neighborLayout != nullptr && applyInputLayout != nullptr && pushConstantLayout != nullptr;

    if (!allLayoutsReady)
    {
        LogMessage(print, "Warning: RHI: failed to create a motion-blur pass binding layout");
        return false;
    }

    return true;
}

bool RhiMotionBlurPass::CreatePipelines()
{
    velocityPipeline = CreatePipelineWithLayouts(
        device, velocityShader,
        { velocityFramebufferLayout, uniformLayout, velocityOutputLayout, pushConstantLayout },
        "RhiMotionBlurPass velocity");

    neighborPipeline = CreatePipelineWithLayouts(
        device, neighborShader,
        { neighborLayout, pushConstantLayout },
        "RhiMotionBlurPass neighbor max");

    applyPipeline = CreatePipelineWithLayouts(
        device, applyShader,
        { applyFramebufferLayout, uniformLayout, applyInputLayout, pushConstantLayout },
        "RhiMotionBlurPass apply");

    if (velocityPipeline == nullptr || neighborPipeline == nullptr || applyPipeline == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create a motion-blur pass compute pipeline");
        return false;
    }

    return true;
}

void RhiMotionBlurPass::Render(nvrhi::ICommandList *pCommandList, const RenderInputs &inputs)
{
    if (!created || pCommandList == nullptr || inputs.frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    const Settings &settings = inputs.settings;
    if (!settings.isActive || !std::isfinite(settings.intensity) || settings.intensity <= 0.0f)
    {
        return;
    }

    const float maxRadiusPx = std::isfinite(settings.maxBlurRadiusPx)
        ? std::max(settings.maxBlurRadiusPx, 0.0f)
        : 24.0f;
    if (maxRadiusPx <= 0.0f)
    {
        return;
    }

    Target *pTarget = PrepareTarget(inputs);
    if (pTarget == nullptr)
    {
        return;
    }

    AnnounceEngineImages(pCommandList, *pTarget);
    RecordDispatches(pCommandList, *pTarget, settings);

    pCommandList->copyTexture(pTarget->textures[IMAGE_PING], nvrhi::TextureSlice(),
                              pTarget->textures[IMAGE_PONG], nvrhi::TextureSlice());

    RestoreEngineImages(pCommandList, *pTarget);
    pCommandList->commitBarriers();
}

RhiMotionBlurPass::Target *RhiMotionBlurPass::PrepareTarget(const RenderInputs &inputs)
{
    if (inputs.pFramebuffers == nullptr)
    {
        WarnOnce(print, warnedMissingFramebuffers,
                 "Warning: RHI: the motion-blur pass got no engine framebuffers, pass skipped");
        return nullptr;
    }

    if (inputs.pUniformBuffer == nullptr)
    {
        WarnOnce(print, warnedMissingUniform,
                 "Warning: RHI: the motion-blur pass got no global uniform, pass skipped");
        return nullptr;
    }

    if (!HasValidRenderInputs(inputs))
    {
        return nullptr;
    }

    EngineImageInfo imageInfo[IMAGE_COUNT] = {};
    if (!ResolveEngineImages(inputs, imageInfo))
    {
        return nullptr;
    }

    Target &target = targets[inputs.frameIndex];
    if (TargetNeedsRebuild(target, inputs, imageInfo) &&
        !RebuildTargetResources(target, inputs.frameIndex, inputs, imageInfo))
    {
        return nullptr;
    }

    if (!PrepareBindingSets(target, inputs.pUniformBuffer))
    {
        return nullptr;
    }

    return &target;
}

bool RhiMotionBlurPass::TargetNeedsRebuild(const Target &target,
                                           const RenderInputs &inputs,
                                           const EngineImageInfo (&info)[IMAGE_COUNT])
{
    const bool sizeChanged = target.renderWidth != inputs.renderWidth ||
                             target.renderHeight != inputs.renderHeight ||
                             target.upscaledWidth != inputs.upscaledWidth ||
                             target.upscaledHeight != inputs.upscaledHeight;
    if (sizeChanged)
    {
        return true;
    }

    for (uint32_t i = 0; i < IMAGE_COUNT; i++)
    {
        if (target.imageHandles[i] != info[i].imageHandle)
        {
            return true;
        }
    }

    return false;
}

bool RhiMotionBlurPass::ResolveEngineImages(const RenderInputs &inputs,
                                            EngineImageInfo (&outInfo)[IMAGE_COUNT])
{
    static_assert(std::size(ENGINE_IMAGES) == IMAGE_COUNT);
    const ResolutionState resolutionState =
        { inputs.renderWidth, inputs.renderHeight, inputs.upscaledWidth, inputs.upscaledHeight };
    const VkExtent2D expectedExtents[IMAGE_COUNT] =
    {
        { inputs.upscaledWidth, inputs.upscaledHeight },
        { inputs.upscaledWidth, inputs.upscaledHeight },
        { inputs.renderWidth, inputs.renderHeight },
        { inputs.renderWidth, inputs.renderHeight },
        { inputs.renderWidth, inputs.renderHeight },
        { inputs.renderWidth, inputs.renderHeight },
        { inputs.renderWidth, inputs.renderHeight },
        { inputs.renderWidth, inputs.renderHeight },
    };

    for (uint32_t i = 0; i < IMAGE_COUNT; i++)
    {
        const auto [image, view, format, extent] =
            inputs.pFramebuffers->GetImageHandles(ENGINE_IMAGES[i], inputs.frameIndex, resolutionState);

        outInfo[i].imageHandle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(image));
        outInfo[i].viewHandle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(view));
        outInfo[i].format = format;
        outInfo[i].extent = extent;

        if (outInfo[i].imageHandle == 0)
        {
            if (!warnedMissingFramebuffers)
            {
                warnedMissingFramebuffers = true;
                LogMessage(print, "Warning: RHI: the motion-blur pass got a null framebuffer image, pass skipped");
            }
            return false;
        }

        if (extent.width != expectedExtents[i].width || extent.height != expectedExtents[i].height)
        {
            if (!warnedUnexpectedSize)
            {
                warnedUnexpectedSize = true;
                LogMessage(print, std::string("Warning: RHI: the motion-blur pass got \"") +
                                      ShFramebuffers_DebugNames[ENGINE_IMAGES[i]] +
                                      "\" with unexpected dimensions; pass skipped");
            }
            return false;
        }
    }

    return true;
}

bool RhiMotionBlurPass::RebuildTargetResources(Target &target,
                                               uint32_t frameIndex,
                                               const RenderInputs &inputs,
                                               const EngineImageInfo (&info)[IMAGE_COUNT])
{
    ReleaseTarget(target);

    for (uint32_t i = 0; i < IMAGE_COUNT; i++)
    {
        const std::string debugName = std::string("RhiMotionBlurPass ") +
                                      ShFramebuffers_DebugNames[ENGINE_IMAGES[i]] +
                                      " frame " + std::to_string(frameIndex);

        target.textures[i] = rhi::wrapEngineStorageImage(
            device, info[i].imageHandle, info[i].viewHandle, info[i].format,
            info[i].extent.width, info[i].extent.height, debugName);

        if (target.textures[i] == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to wrap a motion-blur framebuffer image");
            ReleaseTarget(target);
            return false;
        }

        target.imageHandles[i] = info[i].imageHandle;
    }

    if (!CreateIntermediateTextures(target, frameIndex, inputs.renderWidth, inputs.renderHeight))
    {
        ReleaseTarget(target);
        return false;
    }

    target.renderWidth = inputs.renderWidth;
    target.renderHeight = inputs.renderHeight;
    target.upscaledWidth = inputs.upscaledWidth;
    target.upscaledHeight = inputs.upscaledHeight;
    return true;
}

bool RhiMotionBlurPass::CreateIntermediateTextures(Target &target,
                                                   uint32_t frameIndex,
                                                   uint32_t renderWidth,
                                                   uint32_t renderHeight)
{
    const uint32_t tileWidth = Utils::GetWorkGroupCount(renderWidth, TILE_SIZE);
    const uint32_t tileHeight = Utils::GetWorkGroupCount(renderHeight, TILE_SIZE);
    const std::string suffix = " frame " + std::to_string(frameIndex);

    target.objectVelocityTex = CreateRg16fTexture(
        device, renderWidth, renderHeight, "RhiMotionBlurPass objectVelocity" + suffix);
    target.tileMaxTex = CreateRg16fTexture(
        device, tileWidth, tileHeight, "RhiMotionBlurPass tileMax" + suffix);
    target.neighborMaxTex = CreateRg16fTexture(
        device, tileWidth, tileHeight, "RhiMotionBlurPass neighborMax" + suffix);

    if (target.objectVelocityTex == nullptr || target.tileMaxTex == nullptr ||
        target.neighborMaxTex == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create motion-blur intermediate textures");
        return false;
    }

    target.tileWidth = tileWidth;
    target.tileHeight = tileHeight;
    return true;
}

bool RhiMotionBlurPass::PrepareBindingSets(Target &target, nvrhi::IBuffer *pUniformBuffer)
{
    if (target.velocityFramebufferSet == nullptr)
    {
        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
            GetFramebufferSrvSlot(FB_IMAGE_INDEX_DEPTH_WORLD), target.textures[IMAGE_DEPTH_WORLD]));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
            GetFramebufferSrvSlot(FB_IMAGE_INDEX_SURFACE_POSITION), target.textures[IMAGE_SURFACE_POSITION]));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
            GetFramebufferSrvSlot(FB_IMAGE_INDEX_MOTION_DLSS), target.textures[IMAGE_MOTION_DLSS]));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
            GetFramebufferSrvSlot(FB_IMAGE_INDEX_MOTION), target.textures[IMAGE_MOTION]));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
            GetFramebufferSrvSlot(FB_IMAGE_INDEX_THROUGHPUT), target.textures[IMAGE_THROUGHPUT]));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
            GetFramebufferSrvSlot(FB_IMAGE_INDEX_IS_SKY), target.textures[IMAGE_IS_SKY]));
        target.velocityFramebufferSet = device->createBindingSet(setDesc, velocityFramebufferLayout);
    }

    if (target.applyFramebufferSet == nullptr)
    {
        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
            GetFramebufferSrvSlot(FB_IMAGE_INDEX_DEPTH_WORLD), target.textures[IMAGE_DEPTH_WORLD]));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
            GetFramebufferSrvSlot(FB_IMAGE_INDEX_SURFACE_POSITION), target.textures[IMAGE_SURFACE_POSITION]));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
            GetFramebufferSrvSlot(FB_IMAGE_INDEX_UPSCALED_PING), target.textures[IMAGE_PING]));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
            GetFramebufferUavSlot(FB_IMAGE_INDEX_UPSCALED_PONG), target.textures[IMAGE_PONG]));
        target.applyFramebufferSet = device->createBindingSet(setDesc, applyFramebufferLayout);
    }

    if (target.velocityOutputSet == nullptr)
    {
        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(0, target.objectVelocityTex));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(1, target.tileMaxTex));
        target.velocityOutputSet = device->createBindingSet(setDesc, velocityOutputLayout);
    }

    if (target.neighborSet == nullptr)
    {
        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, target.tileMaxTex));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(1, target.neighborMaxTex));
        target.neighborSet = device->createBindingSet(setDesc, neighborLayout);
    }

    if (target.applyInputSet == nullptr)
    {
        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, target.objectVelocityTex));
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(1, target.neighborMaxTex));
        setDesc.addItem(nvrhi::BindingSetItem::Sampler(2, linearSampler));
        target.applyInputSet = device->createBindingSet(setDesc, applyInputLayout);
    }

    const bool setsReady =
        target.velocityFramebufferSet != nullptr && target.applyFramebufferSet != nullptr &&
        target.velocityOutputSet != nullptr && target.neighborSet != nullptr &&
        target.applyInputSet != nullptr;

    if (!setsReady)
    {
        WarnOnce(print, warnedFailedSet,
                 "Warning: RHI: failed to create a motion-blur binding set, pass skipped");
        return false;
    }

    return PrepareUniformSet(target, pUniformBuffer);
}

bool RhiMotionBlurPass::PrepareUniformSet(Target &target, nvrhi::IBuffer *pUniformBuffer)
{
    if (target.uniformSet != nullptr && target.uniformBuffer == pUniformBuffer)
    {
        return true;
    }

    if (!pUniformBuffer->getDesc().isConstantBuffer || pUniformBuffer->getDesc().isVolatile)
    {
        WarnOnce(print, warnedMissingUniform,
                 "Warning: RHI: the motion-blur pass needs a static constant-buffer global uniform");
        return false;
    }

    RetireAndClear(frameContext, target.uniformSet);
    target.uniformBuffer = nullptr;

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::ConstantBuffer(BINDING_GLOBAL_UNIFORM, pUniformBuffer));
    target.uniformSet = device->createBindingSet(setDesc, uniformLayout);

    if (target.uniformSet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the motion-blur uniform binding set");
        return false;
    }

    target.uniformBuffer = pUniformBuffer;
    return true;
}

void RhiMotionBlurPass::AnnounceEngineImages(nvrhi::ICommandList *pCommandList, const Target &target) const
{
    for (uint32_t i = 0; i < IMAGE_COUNT; i++)
    {
        pCommandList->beginTrackingTextureState(target.textures[i], nvrhi::AllSubresources,
                                                nvrhi::ResourceStates::UnorderedAccess);
    }
    pCommandList->setTextureState(target.textures[IMAGE_PING], nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->setTextureState(target.textures[IMAGE_PONG], nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::UnorderedAccess);
}

void RhiMotionBlurPass::RestoreEngineImages(nvrhi::ICommandList *pCommandList, const Target &target) const
{
    for (uint32_t i = 0; i < IMAGE_COUNT; i++)
    {
        pCommandList->setTextureState(target.textures[i], nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::UnorderedAccess);
    }
}

void RhiMotionBlurPass::RecordDispatches(nvrhi::ICommandList *pCommandList,
                                         const Target &target,
                                         const Settings &settings) const
{
    const float safeIntensity = std::clamp(settings.intensity, 0.0f, 4.0f);
    const float safeCamScale = std::isfinite(settings.cameraMotionScale)
        ? std::clamp(settings.cameraMotionScale, 0.0f, 2.0f)
        : 0.0f;
    const float heightScale = (target.upscaledHeight >= 256u)
        ? (static_cast<float>(target.upscaledHeight) / 1080.0f)
        : 1.0f;
    const float baseRadius = std::isfinite(settings.maxBlurRadiusPx)
        ? std::max(settings.maxBlurRadiusPx, 0.0f)
        : 24.0f;
    const float safeMaxRadius = baseRadius * heightScale;
    const uint32_t blurWeapon = settings.blurFirstPersonWeapon ? 1u : 0u;

    const VelocityPush velocityPush =
    {
        safeIntensity,
        safeCamScale,
        safeMaxRadius,
        blurWeapon,
    };
    DispatchCompute(pCommandList,
                    { velocityPipeline.Get(),
                      { target.velocityFramebufferSet.Get(), target.uniformSet.Get(), target.velocityOutputSet.Get() },
                      target.tileWidth, target.tileHeight, &velocityPush, sizeof(velocityPush) });

    const NeighborPush neighborPush =
    {
        static_cast<float>(target.upscaledWidth),
        static_cast<float>(target.upscaledHeight),
        safeMaxRadius,
        static_cast<float>(target.renderHeight),
    };
    DispatchCompute(pCommandList,
                    { neighborPipeline.Get(),
                      { target.neighborSet.Get() },
                      Utils::GetWorkGroupCount(target.tileWidth, NEIGHBOR_GROUP_SIZE),
                      Utils::GetWorkGroupCount(target.tileHeight, NEIGHBOR_GROUP_SIZE),
                      &neighborPush, sizeof(neighborPush) });

    const ApplyPush applyPush =
    {
        std::clamp(settings.sampleCount, 4u, 16u),
        blurWeapon,
        0u,
        0u,
    };
    DispatchCompute(pCommandList,
                    { applyPipeline.Get(),
                      { target.applyFramebufferSet.Get(), target.uniformSet.Get(), target.applyInputSet.Get() },
                      Utils::GetWorkGroupCount(target.upscaledWidth, APPLY_GROUP_SIZE),
                      Utils::GetWorkGroupCount(target.upscaledHeight, APPLY_GROUP_SIZE),
                      &applyPush, sizeof(applyPush) });
}

void RhiMotionBlurPass::ReleaseTargets()
{
    for (Target &target : targets)
    {
        ReleaseTarget(target);
    }
}

void RhiMotionBlurPass::ReleaseTarget(Target &target)
{
    RetireAndClear(frameContext, target.velocityFramebufferSet);
    RetireAndClear(frameContext, target.applyFramebufferSet);
    RetireAndClear(frameContext, target.velocityOutputSet);
    RetireAndClear(frameContext, target.neighborSet);
    RetireAndClear(frameContext, target.applyInputSet);
    RetireAndClear(frameContext, target.uniformSet);

    for (nvrhi::TextureHandle &texture : target.textures)
    {
        RetireAndClear(frameContext, texture);
    }

    RetireAndClear(frameContext, target.objectVelocityTex);
    RetireAndClear(frameContext, target.tileMaxTex);
    RetireAndClear(frameContext, target.neighborMaxTex);

    ClearTarget(target);
}

void RhiMotionBlurPass::ClearTarget(Target &target)
{
    target.velocityFramebufferSet = nullptr;
    target.applyFramebufferSet = nullptr;
    target.velocityOutputSet = nullptr;
    target.neighborSet = nullptr;
    target.applyInputSet = nullptr;
    target.uniformSet = nullptr;
    target.uniformBuffer = nullptr;

    for (nvrhi::TextureHandle &texture : target.textures)
    {
        texture = nullptr;
    }

    target.objectVelocityTex = nullptr;
    target.tileMaxTex = nullptr;
    target.neighborMaxTex = nullptr;

    std::memset(target.imageHandles, 0, sizeof(target.imageHandles));
    target.renderWidth = 0;
    target.renderHeight = 0;
    target.upscaledWidth = 0;
    target.upscaledHeight = 0;
    target.tileWidth = 0;
    target.tileHeight = 0;
}
