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

#include "RhiDistortionPass.h"

#include "RhiFrameContext.h"
#include "RhiPipeline.h"
#include "RhiResources.h"
#include "RhiTextureSource.h"

#include "../Framebuffers.h"
#include "../Generated/ShaderCommonC.h"
#include "../Generated/ShaderCommonCFramebuf.h"
#include "../Utils.h"

#include <algorithm>
#include <cmath>
#include <cstring>

using namespace qray;

namespace
{

constexpr const char *ACCUM_SHADER_FILE_NAME = "CmDistortionAccum.comp.spv";
constexpr const char *APPLY_SHADER_FILE_NAME = "CmDistortionApply.comp.spv";

constexpr uint32_t FRAMEBUFFER_SRV_OFFSET = ShFramebuffers_Count;

struct DistortionParamsGpu
{
    float screenInfo[4];
    float control0[4];
    float waves0[4];
    uint32_t counts[4];
};

static_assert(sizeof(DistortionParamsGpu) == 64, "DistortionParamsGpu must match 64-byte HLSL cbuffer");

bool IsSupportedHdrSourceFormat(nvrhi::Format format)
{
    return format == nvrhi::Format::R11G11B10_FLOAT || format == nvrhi::Format::RGBA16_FLOAT;
}

void LogMessage(const RhiDistortionPass::PrintFunction &print, const std::string &message)
{
    if (print != nullptr)
    {
        print(message.c_str());
    }
}

float SanitizeNonNeg(float value)
{
    return (std::isfinite(value) && value > 0.0f) ? value : 0.0f;
}

float ResolveMaxPixelOffset(const RhiDistortionPass::Settings &settings)
{
    if (settings.isActive)
    {
        return SanitizeNonNeg(settings.maxPixelOffset);
    }

    return (std::isfinite(settings.maxPixelOffset) && settings.maxPixelOffset > 0.0f)
        ? settings.maxPixelOffset
        : 48.0f;
}

float ComputeTransitionProgress(bool isCurrentlyActive,
                                uint32_t &transitionType,
                                float beginTime,
                                float duration,
                                float safeTime)
{
    const float elapsed = safeTime - beginTime;
    const float safeDuration = std::max(duration, 0.001f);

    if (isCurrentlyActive)
    {
        return std::clamp(std::max(elapsed, 0.001f) / safeDuration, 0.0f, 1.0f);
    }

    if (transitionType == 1 && duration > 0.0f && elapsed >= 0.0f && elapsed < duration)
    {
        return 1.0f - std::clamp(std::max(elapsed, 0.001f) / safeDuration, 0.0f, 1.0f);
    }

    transitionType = 0;
    return 0.0f;
}

nvrhi::TextureHandle CreateOwnedTexture2D(nvrhi::IDevice *pDevice,
                                          nvrhi::Format format,
                                          uint32_t width,
                                          uint32_t height,
                                          const std::string &debugName)
{
    nvrhi::TextureDesc desc;
    desc.dimension = nvrhi::TextureDimension::Texture2D;
    desc.format = format;
    desc.width = width;
    desc.height = height;
    desc.mipLevels = 1;
    desc.isShaderResource = true;
    desc.isUAV = true;
    desc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    desc.keepInitialState = true;
    return rhi::createTexture(pDevice, desc, debugName);
}

nvrhi::VulkanBindingOffsets ZeroBindingOffsets()
{
    return nvrhi::VulkanBindingOffsets()
        .setConstantBufferOffset(0)
        .setShaderResourceOffset(0)
        .setSamplerOffset(0)
        .setUnorderedAccessViewOffset(0);
}

} // namespace

RhiDistortionPass::RhiDistortionPass() = default;

RhiDistortionPass::~RhiDistortionPass()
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
    dummyOccluderDepthTexture = nullptr;
    dummyOccluderDepthInitialized = false;
    dummyBaseReactiveTexture = nullptr;
    dummyBaseReactiveInitialized = false;
    applyPipeline = nullptr;
    accumPipeline = nullptr;
    applyPassLayout = nullptr;
    accumPassLayout = nullptr;
    uniformLayout = nullptr;
    applyFbLayout = nullptr;
    accumFbLayout = nullptr;
    applyShader = nullptr;
    accumShader = nullptr;
}

bool RhiDistortionPass::Create(nvrhi::IDevice *pDevice,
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
    shaderFolderPath = pShaderFolderPath != nullptr ? pShaderFolderPath : "";
    print = std::move(pfnPrint);

    if (device == nullptr)
    {
        LogMessage(print, "Warning: RHI: the distortion pass needs an RHI device");
        return false;
    }

    if (frameContext == nullptr || !frameContext->IsCreated())
    {
        LogMessage(print, "Warning: RHI: the distortion pass needs an initialized frame context");
        return false;
    }

    accumShader = rhi::loadShader(device, shaderFolderPath + ACCUM_SHADER_FILE_NAME,
                                  nvrhi::ShaderType::Compute, ACCUM_SHADER_FILE_NAME);
    applyShader = rhi::loadShader(device, shaderFolderPath + APPLY_SHADER_FILE_NAME,
                                  nvrhi::ShaderType::Compute, APPLY_SHADER_FILE_NAME);
    if (accumShader == nullptr || applyShader == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to load distortion compute shaders");
        return false;
    }

    if (!CreateLayouts() || !CreatePipelines())
    {
        return false;
    }

    const nvrhi::SamplerDesc samplerDesc = nvrhi::SamplerDesc()
        .setMinFilter(true)
        .setMagFilter(true)
        .setMipFilter(false)
        .setAllAddressModes(nvrhi::SamplerAddressMode::ClampToEdge);
    linearSampler = rhi::createSampler(device, samplerDesc, "RhiDistortionPass linear sampler");
    if (linearSampler == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create distortion pass sampler");
        return false;
    }

    {
        nvrhi::TextureDesc occDesc;
        occDesc.dimension = nvrhi::TextureDimension::Texture2D;
        occDesc.format = nvrhi::Format::R32_FLOAT;
        occDesc.width = 1;
        occDesc.height = 1;
        occDesc.mipLevels = 1;
        occDesc.isShaderResource = true;
        occDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
        occDesc.keepInitialState = true;
        dummyOccluderDepthTexture = rhi::createTexture(device, occDesc, "RhiDistortionPass dummy occluderDepth");
        if (dummyOccluderDepthTexture == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create distortion pass dummy occluder depth texture");
            return false;
        }
    }

    {
        nvrhi::TextureDesc reactiveDesc;
        reactiveDesc.dimension = nvrhi::TextureDimension::Texture2D;
        reactiveDesc.format = nvrhi::Format::R8_UNORM;
        reactiveDesc.width = 1;
        reactiveDesc.height = 1;
        reactiveDesc.mipLevels = 1;
        reactiveDesc.isShaderResource = true;
        reactiveDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
        reactiveDesc.keepInitialState = true;
        dummyBaseReactiveTexture = rhi::createTexture(device, reactiveDesc, "RhiDistortionPass dummy baseReactive");
        if (dummyBaseReactiveTexture == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create distortion pass dummy base reactive texture");
            return false;
        }
    }

    created = true;
    return true;
}

bool RhiDistortionPass::CreateLayouts()
{
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setShaderResourceOffset(FRAMEBUFFER_SRV_OFFSET));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(static_cast<uint32_t>(FB_IMAGE_INDEX_DEPTH_WORLD)));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(static_cast<uint32_t>(FB_IMAGE_INDEX_SURFACE_POSITION)));
        accumFbLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setShaderResourceOffset(FRAMEBUFFER_SRV_OFFSET));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(static_cast<uint32_t>(FB_IMAGE_INDEX_DEPTH_WORLD)));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(static_cast<uint32_t>(FB_IMAGE_INDEX_SURFACE_POSITION)));
        applyFbLayout = device->createBindingLayout(desc);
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
        desc.setBindingOffsets(ZeroBindingOffsets());
        desc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(0));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(2));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(3));
        accumPassLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(ZeroBindingOffsets());
        desc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(1));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(2));
        desc.addItem(nvrhi::BindingLayoutItem::Sampler(3));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(4));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(5));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(6));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(7));
        applyPassLayout = device->createBindingLayout(desc);
    }

    if (accumFbLayout == nullptr || applyFbLayout == nullptr || uniformLayout == nullptr ||
        accumPassLayout == nullptr || applyPassLayout == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create distortion pass binding layouts");
        return false;
    }

    return true;
}

bool RhiDistortionPass::CreatePipelines()
{
    {
        nvrhi::ComputePipelineDesc desc;
        desc.setComputeShader(accumShader);
        desc.addBindingLayout(accumFbLayout);
        desc.addBindingLayout(uniformLayout);
        desc.addBindingLayout(accumPassLayout);
        accumPipeline = rhi::createComputePipeline(device, desc, "RhiDistortionPass accum");
    }

    {
        nvrhi::ComputePipelineDesc desc;
        desc.setComputeShader(applyShader);
        desc.addBindingLayout(applyFbLayout);
        desc.addBindingLayout(uniformLayout);
        desc.addBindingLayout(applyPassLayout);
        applyPipeline = rhi::createComputePipeline(device, desc, "RhiDistortionPass apply");
    }

    if (accumPipeline == nullptr || applyPipeline == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create distortion pass compute pipelines");
        return false;
    }

    return true;
}

RhiDistortionPass::WavesEval RhiDistortionPass::EvaluateWavesState(const WavesInput &waves,
                                                                  float currentTime,
                                                                  WavesTransition &ioTransition)
{
    WavesEval result;
    const float safeTime = std::isfinite(currentTime) ? currentTime : 0.0f;

    if (!waves.present || !std::isfinite(waves.amplitude) || !(waves.amplitude > 0.0f))
    {
        ioTransition.isCurrentlyActive = false;
        ioTransition.transitionType = 0;
        ioTransition.transitionDuration = 0.0f;
        return result;
    }

    const bool wasActivePrev = ioTransition.isCurrentlyActive;
    ioTransition.isCurrentlyActive = waves.isActive;

    if (!wasActivePrev && ioTransition.isCurrentlyActive)
    {
        ioTransition.transitionType = 0;
        ioTransition.transitionBeginTime = safeTime;
        ioTransition.transitionDuration = SanitizeNonNeg(waves.durationIn);
    }
    else if (wasActivePrev && !ioTransition.isCurrentlyActive)
    {
        ioTransition.transitionType = 1;
        ioTransition.transitionBeginTime = safeTime;
        ioTransition.transitionDuration = SanitizeNonNeg(waves.durationOut);
    }

    if (safeTime < ioTransition.transitionBeginTime)
    {
        if (!ioTransition.isCurrentlyActive)
        {
            ioTransition = {};
            return result;
        }
        ioTransition.transitionBeginTime = safeTime;
    }

    const float progress = ComputeTransitionProgress(
        ioTransition.isCurrentlyActive,
        ioTransition.transitionType,
        ioTransition.transitionBeginTime,
        ioTransition.transitionDuration,
        safeTime);
    if (!(progress > 1e-5f))
    {
        return result;
    }

    result.active = true;
    result.amplitude = waves.amplitude;
    result.speed = std::isfinite(waves.speed) ? std::max(waves.speed, 0.0f) : 1.0f;
    result.xMultiplier = std::isfinite(waves.xMultiplier) ? std::max(waves.xMultiplier, 0.01f) : 1.0f;
    result.progress = progress;
    return result;
}

RhiDistortionPass::WavesEval RhiDistortionPass::EvaluateWaves(const WavesInput &waves, float currentTime)
{
    return EvaluateWavesState(waves, currentTime, wavesTransition);
}

bool RhiDistortionPass::WillRender(const RenderInputs &inputs) const
{
    if (!created || inputs.frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return false;
    }

    if (!(ResolveMaxPixelOffset(inputs.settings) > 1e-5f))
    {
        return false;
    }

    if (inputs.pPrimitives != nullptr && inputs.primitiveCount > 0u)
    {
        return true;
    }

    WavesTransition preview = wavesTransition;
    return EvaluateWavesState(inputs.waves, inputs.currentTime, preview).active;
}

void RhiDistortionPass::MarkInactive(uint32_t frameIndex, const WavesInput &waves, float currentTime)
{
    if (frameIndex < MAX_FRAMES_IN_FLIGHT)
    {
        wasActive[frameIndex] = false;
    }
    (void)EvaluateWaves(waves, currentTime);
}

uint32_t RhiDistortionPass::PackFramePrimitives(const RenderInputs &inputs,
                                                GpuDistortionPrimitive *outPacked) const
{
    if (!inputs.settings.isActive || inputs.pPrimitives == nullptr || inputs.primitiveCount == 0)
    {
        return 0;
    }

    DistortionCullInputs cullInputs;
    cullInputs.primitives = inputs.pPrimitives;
    cullInputs.primitiveCount = inputs.primitiveCount;
    cullInputs.scales.heatHazeScale = inputs.settings.heatHazeScale;
    cullInputs.scales.shockwaveScale = inputs.settings.shockwaveScale;
    cullInputs.scales.vortexScale = inputs.settings.vortexScale;
    cullInputs.scales.chromaticScale = inputs.settings.chromaticScale;
    cullInputs.maxOutput = MAX_PRIMITIVES;

    if (inputs.pWorldUp != nullptr)
    {
        std::memcpy(cullInputs.worldUpVector, inputs.pWorldUp, sizeof(cullInputs.worldUpVector));
    }

    if (inputs.pCamera != nullptr)
    {
        cullInputs.camera = *inputs.pCamera;
        cullInputs.enableFrustumCulling = true;
    }
    else if (!ExtractDistortionCameraFromUniform(inputs.pInvView, inputs.pProjection,
                                                 inputs.cameraNear, inputs.cameraFar, cullInputs.camera))
    {
        cullInputs.enableFrustumCulling = false;
    }

    return CullAndPackDistortions(cullInputs, outPacked);
}

bool RhiDistortionPass::ValidateRenderSource(const RenderInputs &inputs)
{
    if (inputs.pFramebuffers == nullptr)
    {
        if (!warnedMissingFramebuffers)
        {
            warnedMissingFramebuffers = true;
            LogMessage(print, "Warning: RHI: the distortion pass needs engine framebuffers");
        }
        return false;
    }

    if (inputs.pUniformBuffer == nullptr ||
        !inputs.pUniformBuffer->getDesc().isConstantBuffer ||
        inputs.pUniformBuffer->getDesc().isVolatile)
    {
        if (!warnedMissingUniform)
        {
            warnedMissingUniform = true;
            LogMessage(print, "Warning: RHI: the distortion pass needs the static global uniform buffer");
        }
        return false;
    }

    if (inputs.pHdrSource == nullptr || inputs.width == 0 || inputs.height == 0)
    {
        return false;
    }

    const nvrhi::TextureDesc &sourceDesc = inputs.pHdrSource->getDesc();
    if (sourceDesc.dimension != nvrhi::TextureDimension::Texture2D ||
        !IsSupportedHdrSourceFormat(sourceDesc.format) ||
        sourceDesc.width != inputs.width || sourceDesc.height != inputs.height)
    {
        if (!warnedBadSource)
        {
            warnedBadSource = true;
            LogMessage(print, "Warning: RHI: the distortion pass needs a render-sized rgba16f or r11g11b10f HDR source");
        }
        return false;
    }

    return true;
}

bool RhiDistortionPass::EnsureTargetBuffers(Target &target, uint32_t frameIndex)
{
    if (target.paramsBuffer == nullptr)
    {
        nvrhi::BufferDesc desc;
        desc.byteSize = sizeof(DistortionParamsGpu);
        desc.isConstantBuffer = true;
        desc.initialState = nvrhi::ResourceStates::ConstantBuffer;
        desc.keepInitialState = true;
        target.paramsBuffer = rhi::createBuffer(
            device, desc, "RhiDistortionPass params " + std::to_string(frameIndex));
    }

    if (target.primitivesBuffer == nullptr)
    {
        nvrhi::BufferDesc desc;
        desc.byteSize = sizeof(GpuDistortionPrimitive) * MAX_PRIMITIVES;
        desc.structStride = sizeof(GpuDistortionPrimitive);
        desc.initialState = nvrhi::ResourceStates::ShaderResource;
        desc.keepInitialState = true;
        target.primitivesBuffer = rhi::createBuffer(
            device, desc, "RhiDistortionPass primitives " + std::to_string(frameIndex));
    }

    return target.paramsBuffer != nullptr && target.primitivesBuffer != nullptr;
}

bool RhiDistortionPass::EnsureTargetSizes(Target &target,
                                          uint32_t width,
                                          uint32_t height,
                                          nvrhi::Format hdrFormat,
                                          uint32_t frameIndex)
{
    if (!EnsureTargetBuffers(target, frameIndex))
    {
        return false;
    }

    const uint32_t halfWidth = std::max(1u, (width + 1u) / 2u);
    const uint32_t halfHeight = std::max(1u, (height + 1u) / 2u);

    if (target.width == width && target.height == height &&
        target.hdrFormat == hdrFormat &&
        target.distortionFieldTexture != nullptr &&
        target.distortedHdrTexture != nullptr &&
        target.reactiveMaskTexture != nullptr)
    {
        return true;
    }

    if (frameContext != nullptr)
    {
        frameContext->Retire(std::move(target.accumPassSet));
        frameContext->Retire(std::move(target.applyPassSet));
        frameContext->Retire(std::move(target.distortionFieldTexture));
        frameContext->Retire(std::move(target.distortedHdrTexture));
        frameContext->Retire(std::move(target.reactiveMaskTexture));
    }

    target.accumPassSet = nullptr;
    target.applyPassSet = nullptr;
    target.hdrSourcePtr = nullptr;
    target.hdrSourceNative = 0;
    target.occluderDepthPtr = nullptr;
    target.occluderDepthNative = 0;
    target.baseReactivePtr = nullptr;
    target.baseReactiveNative = 0;
    target.baseReactivePtr = nullptr;
    target.baseReactiveNative = 0;

    const std::string suffix = " frame " + std::to_string(frameIndex);
    target.distortionFieldTexture = CreateOwnedTexture2D(
        device, nvrhi::Format::RGBA16_FLOAT, halfWidth, halfHeight, "RhiDistortionPass field" + suffix);
    target.distortedHdrTexture = CreateOwnedTexture2D(
        device, hdrFormat, width, height, "RhiDistortionPass hdr" + suffix);
    target.reactiveMaskTexture = CreateOwnedTexture2D(
        device, nvrhi::Format::R8_UNORM, width, height, "RhiDistortionPass reactive" + suffix);

    if (target.distortionFieldTexture == nullptr ||
        target.distortedHdrTexture == nullptr ||
        target.reactiveMaskTexture == nullptr)
    {
        return false;
    }

    target.width = width;
    target.height = height;
    target.halfWidth = halfWidth;
    target.halfHeight = halfHeight;
    target.hdrFormat = hdrFormat;
    return true;
}

bool RhiDistortionPass::PrepareFramebufferSets(Target &target, const RenderInputs &inputs)
{
    const ResolutionState resState = { inputs.width, inputs.height, 0, 0 };
    const auto [depthImg, depthView, depthFmt, depthExt] =
        inputs.pFramebuffers->GetImageHandles(FB_IMAGE_INDEX_DEPTH_WORLD, inputs.frameIndex, resState);
    const auto [surfImg, surfView, surfFmt, surfExt] =
        inputs.pFramebuffers->GetImageHandles(FB_IMAGE_INDEX_SURFACE_POSITION, inputs.frameIndex, resState);
    (void)depthView;
    (void)depthFmt;
    (void)surfView;
    (void)surfFmt;

    const uint64_t depthHandle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(depthImg));
    const uint64_t surfHandle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(surfImg));
    if (depthHandle == 0 || surfHandle == 0 ||
        depthExt.width != inputs.width || depthExt.height != inputs.height ||
        surfExt.width != inputs.width || surfExt.height != inputs.height)
    {
        return false;
    }

    const bool cacheValid = target.depthWorldHandle == depthHandle &&
                            target.surfacePositionHandle == surfHandle &&
                            target.depthWorldTexture != nullptr &&
                            target.surfacePositionTexture != nullptr &&
                            target.accumFbSet != nullptr &&
                            target.applyFbSet != nullptr;
    return cacheValid || RebuildFramebufferWraps(target, inputs);
}

bool RhiDistortionPass::RebuildFramebufferWraps(Target &target, const RenderInputs &inputs)
{
    const ResolutionState resState = { inputs.width, inputs.height, 0, 0 };
    const auto [depthImg, depthView, depthFmt, depthExt] =
        inputs.pFramebuffers->GetImageHandles(FB_IMAGE_INDEX_DEPTH_WORLD, inputs.frameIndex, resState);
    const auto [surfImg, surfView, surfFmt, surfExt] =
        inputs.pFramebuffers->GetImageHandles(FB_IMAGE_INDEX_SURFACE_POSITION, inputs.frameIndex, resState);

    if (frameContext != nullptr)
    {
        frameContext->Retire(std::move(target.accumFbSet));
        frameContext->Retire(std::move(target.applyFbSet));
        frameContext->Retire(std::move(target.depthWorldTexture));
        frameContext->Retire(std::move(target.surfacePositionTexture));
    }

    const uint64_t depthHandle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(depthImg));
    const uint64_t surfHandle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(surfImg));
    const std::string suffix = " frame " + std::to_string(inputs.frameIndex);

    target.depthWorldTexture = rhi::wrapEngineStorageImage(
        device, depthHandle, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(depthView)),
        depthFmt, depthExt.width, depthExt.height, "RhiDistortionPass depthWorld" + suffix);
    target.surfacePositionTexture = rhi::wrapEngineStorageImage(
        device, surfHandle, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(surfView)),
        surfFmt, surfExt.width, surfExt.height, "RhiDistortionPass surfacePos" + suffix);
    if (target.depthWorldTexture == nullptr || target.surfacePositionTexture == nullptr)
    {
        return false;
    }

    nvrhi::BindingSetDesc accumDesc;
    accumDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
        static_cast<uint32_t>(FB_IMAGE_INDEX_DEPTH_WORLD), target.depthWorldTexture));
    accumDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
        static_cast<uint32_t>(FB_IMAGE_INDEX_SURFACE_POSITION), target.surfacePositionTexture));
    target.accumFbSet = device->createBindingSet(accumDesc, accumFbLayout);

    nvrhi::BindingSetDesc applyDesc;
    applyDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
        static_cast<uint32_t>(FB_IMAGE_INDEX_DEPTH_WORLD), target.depthWorldTexture));
    applyDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
        static_cast<uint32_t>(FB_IMAGE_INDEX_SURFACE_POSITION), target.surfacePositionTexture));
    target.applyFbSet = device->createBindingSet(applyDesc, applyFbLayout);

    if (target.accumFbSet == nullptr || target.applyFbSet == nullptr)
    {
        return false;
    }

    target.depthWorldHandle = depthHandle;
    target.surfacePositionHandle = surfHandle;
    return true;
}

void RhiDistortionPass::EnsureDummyOccluderDepthInitialized(nvrhi::ICommandList *pCommandList)
{
    if (dummyOccluderDepthInitialized || pCommandList == nullptr || dummyOccluderDepthTexture == nullptr)
    {
        return;
    }

    const float zero = 0.0f;
    pCommandList->writeTexture(dummyOccluderDepthTexture, 0, 0, &zero, sizeof(zero));
    pCommandList->setTextureState(dummyOccluderDepthTexture, nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::NonPixelShaderResource);
    dummyOccluderDepthInitialized = true;
}

nvrhi::ITexture *RhiDistortionPass::ResolveOccluderDepth(nvrhi::ICommandList *pCommandList,
                                                         nvrhi::ITexture *pRequested)
{
    if (pRequested != nullptr)
    {
        return pRequested;
    }
    if (dummyOccluderDepthTexture == nullptr)
    {
        return nullptr;
    }
    EnsureDummyOccluderDepthInitialized(pCommandList);
    return dummyOccluderDepthTexture.Get();
}

nvrhi::ITexture *RhiDistortionPass::ResolveBaseReactive(nvrhi::ICommandList *pCommandList,
                                                        nvrhi::ITexture *pRequested)
{
    if (pRequested != nullptr)
    {
        return pRequested;
    }
    if (dummyBaseReactiveTexture == nullptr)
    {
        return nullptr;
    }
    if (!dummyBaseReactiveInitialized && pCommandList != nullptr)
    {
        const uint8_t zero = 0u;
        pCommandList->writeTexture(dummyBaseReactiveTexture, 0, 0, &zero, sizeof(zero));
        pCommandList->setTextureState(dummyBaseReactiveTexture, nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::NonPixelShaderResource);
        dummyBaseReactiveInitialized = true;
    }
    return dummyBaseReactiveTexture.Get();
}

bool RhiDistortionPass::EnsureAccumPassSet(Target &target,
                                             nvrhi::ITexture *pOccluderDepth,
                                             bool occluderChanged)
{
    if (target.accumPassSet != nullptr && !occluderChanged)
    {
        return true;
    }
    if (target.accumPassSet != nullptr && frameContext != nullptr)
    {
        frameContext->Retire(std::move(target.accumPassSet));
    }
    target.accumPassSet = nullptr;

    nvrhi::BindingSetDesc desc;
    desc.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, target.paramsBuffer));
    desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1, target.primitivesBuffer));
    desc.addItem(nvrhi::BindingSetItem::Texture_UAV(2, target.distortionFieldTexture));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(3, pOccluderDepth));
    target.accumPassSet = device->createBindingSet(desc, accumPassLayout);
    return target.accumPassSet != nullptr;
}

bool RhiDistortionPass::EnsureApplyPassSet(Target &target,
                                             nvrhi::ITexture *pHdrSource,
                                             uint64_t hdrNative,
                                             nvrhi::ITexture *pOccluderDepth,
                                             nvrhi::ITexture *pBaseReactive)
{
    if (target.applyPassSet != nullptr && frameContext != nullptr)
    {
        frameContext->Retire(std::move(target.applyPassSet));
    }
    target.applyPassSet = nullptr;

    nvrhi::BindingSetDesc desc;
    desc.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, target.paramsBuffer));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(1, pHdrSource));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(2, target.distortionFieldTexture));
    desc.addItem(nvrhi::BindingSetItem::Sampler(3, linearSampler));
    desc.addItem(nvrhi::BindingSetItem::Texture_UAV(4, target.distortedHdrTexture));
    desc.addItem(nvrhi::BindingSetItem::Texture_UAV(5, target.reactiveMaskTexture));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(6, pOccluderDepth));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(7, pBaseReactive));
    target.applyPassSet = device->createBindingSet(desc, applyPassLayout);
    if (target.applyPassSet == nullptr)
    {
        return false;
    }

    target.hdrSourcePtr = pHdrSource;
    target.hdrSourceNative = hdrNative;
    return true;
}

bool RhiDistortionPass::PreparePassSets(Target &target, const RenderInputs &inputs)
{
    nvrhi::ITexture *const pHdrSource = inputs.pHdrSource;
    nvrhi::ITexture *const pOccluderDepth = ResolveOccluderDepth(inputs.pCommandList, inputs.pOccluderDepth);
    nvrhi::ITexture *const pBaseReactive = ResolveBaseReactive(inputs.pCommandList, inputs.pBaseReactiveMask);
    if (pHdrSource == nullptr || pOccluderDepth == nullptr || pBaseReactive == nullptr)
    {
        return false;
    }

    const uint64_t occluderNative =
        pOccluderDepth->getNativeObject(nvrhi::ObjectTypes::VK_Image).integer;
    const bool occluderChanged =
        target.occluderDepthPtr != pOccluderDepth || target.occluderDepthNative != occluderNative;

    if (!EnsureAccumPassSet(target, pOccluderDepth, occluderChanged))
    {
        return false;
    }

    const uint64_t baseReactiveNative =
        pBaseReactive->getNativeObject(nvrhi::ObjectTypes::VK_Image).integer;
    const bool baseReactiveChanged =
        target.baseReactivePtr != pBaseReactive || target.baseReactiveNative != baseReactiveNative;

    const uint64_t nativeHandle = pHdrSource->getNativeObject(nvrhi::ObjectTypes::VK_Image).integer;
    const bool applyValid = target.applyPassSet != nullptr &&
                            target.hdrSourcePtr == pHdrSource &&
                            target.hdrSourceNative == nativeHandle &&
                            !occluderChanged &&
                            !baseReactiveChanged;
    if (!applyValid && !EnsureApplyPassSet(target, pHdrSource, nativeHandle, pOccluderDepth, pBaseReactive))
    {
        return false;
    }

    target.occluderDepthPtr = pOccluderDepth;
    target.occluderDepthNative = occluderNative;
    target.baseReactivePtr = pBaseReactive;
    target.baseReactiveNative = baseReactiveNative;
    return true;
}

bool RhiDistortionPass::PrepareUniformSet(Target &target, nvrhi::IBuffer *pUniformBuffer)
{
    if (target.uniformSet != nullptr && target.uniformBuffer == pUniformBuffer)
    {
        return true;
    }

    if (target.uniformSet != nullptr && frameContext != nullptr)
    {
        frameContext->Retire(std::move(target.uniformSet));
    }
    target.uniformSet = nullptr;

    nvrhi::BindingSetDesc desc;
    desc.addItem(nvrhi::BindingSetItem::ConstantBuffer(BINDING_GLOBAL_UNIFORM, pUniformBuffer));
    target.uniformSet = device->createBindingSet(desc, uniformLayout);
    if (target.uniformSet == nullptr)
    {
        return false;
    }

    target.uniformBuffer = pUniformBuffer;
    return true;
}

void RhiDistortionPass::RecordDispatches(const RenderInputs &inputs, Target &target)
{
    nvrhi::ICommandList *const pCmd = inputs.pCommandList;

    pCmd->beginTrackingTextureState(inputs.pHdrSource, nvrhi::AllSubresources,
                                    nvrhi::ResourceStates::UnorderedAccess);
    pCmd->beginTrackingTextureState(target.depthWorldTexture, nvrhi::AllSubresources,
                                    nvrhi::ResourceStates::UnorderedAccess);
    pCmd->beginTrackingTextureState(target.surfacePositionTexture, nvrhi::AllSubresources,
                                    nvrhi::ResourceStates::UnorderedAccess);
    if (inputs.pBaseReactiveMask != nullptr && !inputs.pBaseReactiveMask->getDesc().keepInitialState)
    {
        pCmd->beginTrackingTextureState(inputs.pBaseReactiveMask, nvrhi::AllSubresources,
                                        nvrhi::ResourceStates::UnorderedAccess);
    }

    pCmd->setTextureState(target.distortionFieldTexture, nvrhi::AllSubresources,
                          nvrhi::ResourceStates::UnorderedAccess);

    {
        nvrhi::ComputeState state;
        state.setPipeline(accumPipeline);
        state.addBindingSet(target.accumFbSet);
        state.addBindingSet(target.uniformSet);
        state.addBindingSet(target.accumPassSet);
        pCmd->setComputeState(state);
        pCmd->dispatch(Utils::GetWorkGroupCount(target.halfWidth, GROUP_SIZE),
                       Utils::GetWorkGroupCount(target.halfHeight, GROUP_SIZE), 1);
    }

    pCmd->setTextureState(target.distortedHdrTexture, nvrhi::AllSubresources,
                          nvrhi::ResourceStates::UnorderedAccess);
    pCmd->setTextureState(target.reactiveMaskTexture, nvrhi::AllSubresources,
                          nvrhi::ResourceStates::UnorderedAccess);

    {
        nvrhi::ComputeState state;
        state.setPipeline(applyPipeline);
        state.addBindingSet(target.applyFbSet);
        state.addBindingSet(target.uniformSet);
        state.addBindingSet(target.applyPassSet);
        pCmd->setComputeState(state);
        pCmd->dispatch(Utils::GetWorkGroupCount(inputs.width, GROUP_SIZE),
                       Utils::GetWorkGroupCount(inputs.height, GROUP_SIZE), 1);
    }

    pCmd->copyTexture(inputs.pHdrSource, nvrhi::TextureSlice(),
                      target.distortedHdrTexture, nvrhi::TextureSlice());

    pCmd->setTextureState(inputs.pHdrSource, nvrhi::AllSubresources,
                          nvrhi::ResourceStates::UnorderedAccess);
    pCmd->setTextureState(target.depthWorldTexture, nvrhi::AllSubresources,
                          nvrhi::ResourceStates::UnorderedAccess);
    pCmd->setTextureState(target.surfacePositionTexture, nvrhi::AllSubresources,
                          nvrhi::ResourceStates::UnorderedAccess);
    pCmd->setTextureState(target.reactiveMaskTexture, nvrhi::AllSubresources,
                          nvrhi::ResourceStates::UnorderedAccess);
    if (inputs.pBaseReactiveMask != nullptr)
    {
        pCmd->setTextureState(inputs.pBaseReactiveMask, nvrhi::AllSubresources,
                              nvrhi::ResourceStates::UnorderedAccess);
    }
    pCmd->commitBarriers();
}

void RhiDistortionPass::Render(const RenderInputs &inputs)
{
    if (!created || inputs.pCommandList == nullptr || inputs.frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    wasActive[inputs.frameIndex] = false;

    const WavesEval waves = EvaluateWaves(inputs.waves, inputs.currentTime);
    const float maxPixelOffset = ResolveMaxPixelOffset(inputs.settings);

    if (!(maxPixelOffset > 1e-5f))
    {
        return;
    }

    GpuDistortionPrimitive packed[MAX_PRIMITIVES] = {};
    const uint32_t packedCount = PackFramePrimitives(inputs, packed);

    if (packedCount == 0 && !waves.active)
    {
        return;
    }

    if (!ValidateRenderSource(inputs))
    {
        return;
    }

    Target &target = targets[inputs.frameIndex];
    const nvrhi::Format hdrFormat = inputs.pHdrSource->getDesc().format;
    if (!EnsureTargetSizes(target, inputs.width, inputs.height, hdrFormat, inputs.frameIndex) ||
        !PrepareFramebufferSets(target, inputs) ||
        !PreparePassSets(target, inputs) ||
        !PrepareUniformSet(target, inputs.pUniformBuffer))
    {
        return;
    }

    const float heightScale = (inputs.height >= 256u)
        ? (static_cast<float>(inputs.height) / 1080.0f)
        : 1.0f;
    DistortionParamsGpu gpuParams = {};
    gpuParams.screenInfo[0] = static_cast<float>(inputs.width);
    gpuParams.screenInfo[1] = static_cast<float>(inputs.height);
    gpuParams.screenInfo[2] = static_cast<float>(target.halfWidth);
    gpuParams.screenInfo[3] = static_cast<float>(target.halfHeight);
    gpuParams.control0[0] = maxPixelOffset * heightScale;
    gpuParams.control0[1] = SanitizeNonNeg(inputs.settings.chromaticScale);
    gpuParams.waves0[0] = waves.amplitude;
    gpuParams.waves0[1] = waves.speed;
    gpuParams.waves0[2] = waves.xMultiplier;
    gpuParams.waves0[3] = waves.progress;
    gpuParams.counts[0] = packedCount;
    gpuParams.counts[1] = inputs.settings.quality;

    rhi::writeBuffer(inputs.pCommandList, target.paramsBuffer, &gpuParams, sizeof(gpuParams));
    if (packedCount > 0)
    {
        rhi::writeBuffer(inputs.pCommandList, target.primitivesBuffer, packed,
                         static_cast<size_t>(packedCount) * sizeof(GpuDistortionPrimitive));
    }

    RecordDispatches(inputs, target);
    wasActive[inputs.frameIndex] = true;
}

bool RhiDistortionPass::WasActive(uint32_t frameIndex) const
{
    return frameIndex < MAX_FRAMES_IN_FLIGHT && wasActive[frameIndex];
}

nvrhi::ITexture *RhiDistortionPass::GetReactiveMaskTexture(uint32_t frameIndex) const
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT || !wasActive[frameIndex])
    {
        return nullptr;
    }

    return targets[frameIndex].reactiveMaskTexture.Get();
}

void RhiDistortionPass::ReleaseTargets()
{
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i)
    {
        wasActive[i] = false;
        ReleaseTarget(targets[i]);
    }
}

void RhiDistortionPass::ReleaseTarget(Target &target)
{
    if (frameContext != nullptr)
    {
        frameContext->Retire(std::move(target.accumFbSet));
        frameContext->Retire(std::move(target.applyFbSet));
        frameContext->Retire(std::move(target.accumPassSet));
        frameContext->Retire(std::move(target.applyPassSet));
        frameContext->Retire(std::move(target.uniformSet));
        frameContext->Retire(std::move(target.depthWorldTexture));
        frameContext->Retire(std::move(target.surfacePositionTexture));
        frameContext->Retire(std::move(target.distortionFieldTexture));
        frameContext->Retire(std::move(target.distortedHdrTexture));
        frameContext->Retire(std::move(target.reactiveMaskTexture));
        frameContext->Retire(std::move(target.paramsBuffer));
        frameContext->Retire(std::move(target.primitivesBuffer));
    }

    ClearTarget(target);
}

void RhiDistortionPass::ClearTarget(Target &target)
{
    target.accumFbSet = nullptr;
    target.applyFbSet = nullptr;
    target.accumPassSet = nullptr;
    target.applyPassSet = nullptr;
    target.uniformSet = nullptr;
    target.uniformBuffer = nullptr;
    target.depthWorldTexture = nullptr;
    target.surfacePositionTexture = nullptr;
    target.distortionFieldTexture = nullptr;
    target.distortedHdrTexture = nullptr;
    target.reactiveMaskTexture = nullptr;
    target.paramsBuffer = nullptr;
    target.primitivesBuffer = nullptr;
    target.hdrSourcePtr = nullptr;
    target.hdrSourceNative = 0;
    target.occluderDepthPtr = nullptr;
    target.occluderDepthNative = 0;
    target.baseReactivePtr = nullptr;
    target.baseReactiveNative = 0;
    target.baseReactivePtr = nullptr;
    target.baseReactiveNative = 0;
    target.depthWorldHandle = 0;
    target.surfacePositionHandle = 0;
    target.width = 0;
    target.height = 0;
    target.halfWidth = 0;
    target.halfHeight = 0;
    target.hdrFormat = nvrhi::Format::UNKNOWN;
}
