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

#include "RhiLensFlarePass.h"

#include "RhiFrameContext.h"
#include "RhiPipeline.h"
#include "RhiResources.h"

#include "../Generated/ShaderCommonC.h"
#include "../Tonemapping.h"
#include "../Utils.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>

using namespace qray;

namespace
{

const char *const EXTRACT_SHADER_FILE_NAME = "CmLensFlareExtract.comp.spv";
const char *const FEATURE_SHADER_FILE_NAME = "CmLensFlareFeature.comp.spv";
const char *const BLUR_SHADER_FILE_NAME = "CmLensFlareBlur.comp.spv";

constexpr uint32_t LENS_FLARE_SRV_SLOT = 0;
constexpr uint32_t LENS_FLARE_SAMPLER_SLOT = 1;
constexpr uint32_t LENS_FLARE_IS_SKY_SLOT = 2;
constexpr uint32_t LENS_FLARE_EXTRACT_LAMP_SLOT = 0;
constexpr uint32_t LENS_FLARE_EXTRACT_SUN_SLOT = 1;
constexpr uint32_t LENS_FLARE_EXTRACT_BLINDING_SLOT = 2;
constexpr uint32_t LENS_FLARE_BRIGHT_SLOT = 0;
constexpr uint32_t LENS_FLARE_STREAK_SLOT = 1;
constexpr uint32_t LENS_FLARE_SOFT_SLOT = 2;
constexpr uint32_t LENS_FLARE_HALO_SLOT = 3;
constexpr uint32_t LENS_FLARE_SUN_CORONA_SLOT = 4;
constexpr uint32_t LENS_FLARE_COMPOSITE_SAMPLER_SLOT = 5;
constexpr uint32_t LENS_FLARE_DESTINATION_SLOT = 0;

constexpr float LENS_FLARE_MIN_AVG_LUM = 0.12f;
constexpr float LENS_FLARE_MAX_AVG_LUM = 0.18f;

struct LensFlareExtractPush
{
    float threshold;
    float knee;
    float minAvgLum;
    float maxAvgLum;
};

static_assert(sizeof(LensFlareExtractPush) == 16);

struct LensFlareFeaturePush
{
    float threshold;
    float knee;
    float intensity;
    float centerExclusion;
    float edgeFade;
    uint32_t ghostCount;
    float ghostDispersal;
    float arcIntensity;
    float arcRadius;
    float arcWidth;
    float veilingIntensity;
    float chromaticDispersion;
    float anamorphicIntensity;
    float cameraAngle;
    float aspect;
    float padding;
};

static_assert(sizeof(LensFlareFeaturePush) == 64);

struct LensFlareBlurPush
{
    uint32_t mode;
    float stepScale;
    float param0;
    float param1;
};

static_assert(sizeof(LensFlareBlurPush) == 16);

void LogMessage(const RhiLensFlarePass::PrintFunction &print, const std::string &message)
{
    if (print != nullptr)
    {
        print(message.c_str());
    }
}

float SanitizeMin(float value, float fallback, float minVal)
{
    return std::isfinite(value) ? std::max(value, minVal) : fallback;
}

float SanitizeRange(float value, float fallback, float minVal, float maxVal)
{
    return std::isfinite(value) ? std::clamp(value, minVal, maxVal) : fallback;
}

bool IsSupportedSourceFormat(nvrhi::Format format)
{
    return format == nvrhi::Format::R11G11B10_FLOAT ||
           format == nvrhi::Format::RGBA16_FLOAT ||
           format == nvrhi::Format::RGBA32_FLOAT;
}

uint32_t ComputeScaledExtent(uint32_t extent, uint32_t quality)
{
    if (quality >= 1u)
    {
        return std::max(1u, (extent + 1u) / 2u);
    }

    return std::max(1u, (extent + 3u) / 4u);
}

struct TrackedInputTexture
{
    nvrhi::ITexture *texture = nullptr;
    nvrhi::ResourceStates restingState = nvrhi::ResourceStates::Unknown;
    bool restoreOnEnd = false;
};

TrackedInputTexture BeginTrackedInput(nvrhi::ICommandList *pCommandList,
                                      nvrhi::ITexture *pTexture,
                                      bool externalTracking,
                                      bool restoreIfUav)
{
    TrackedInputTexture tracked;
    tracked.texture = pTexture;
    if (pTexture == nullptr)
    {
        return tracked;
    }

    const nvrhi::TextureDesc &desc = pTexture->getDesc();
    tracked.restingState = desc.isUAV ? nvrhi::ResourceStates::UnorderedAccess : desc.initialState;
    tracked.restoreOnEnd = externalTracking || (restoreIfUav && desc.isUAV);
    if (externalTracking)
    {
        pCommandList->beginTrackingTextureState(pTexture, nvrhi::AllSubresources, tracked.restingState);
    }
    return tracked;
}

void EndTrackedInput(nvrhi::ICommandList *pCommandList, const TrackedInputTexture &tracked)
{
    if (tracked.restoreOnEnd && tracked.texture != nullptr)
    {
        pCommandList->setTextureState(tracked.texture, nvrhi::AllSubresources, tracked.restingState);
    }
}

LensFlareExtractPush BuildExtractPush(const RhiLensFlarePass::Settings &settings)
{
    LensFlareExtractPush push{};
    push.threshold = SanitizeMin(settings.threshold, 4.5f, 0.0f);
    push.knee = SanitizeRange(settings.knee, 0.30f, 0.0f, 1.0f);
    push.minAvgLum = LENS_FLARE_MIN_AVG_LUM;
    push.maxAvgLum = LENS_FLARE_MAX_AVG_LUM;
    return push;
}

LensFlareFeaturePush BuildFeaturePush(const RhiLensFlarePass::Settings &settings,
                                      uint32_t width,
                                      uint32_t height,
                                      float cameraAngle)
{
    LensFlareFeaturePush push{};
    push.threshold = SanitizeMin(settings.threshold, 4.5f, 0.0f);
    push.knee = SanitizeRange(settings.knee, 0.30f, 0.0f, 1.0f);
    push.intensity = SanitizeMin(settings.intensity, 0.22f, 0.0f);
    push.centerExclusion = SanitizeRange(settings.centerExclusion, 0.35f, 0.0f, 1.5f);
    push.edgeFade = SanitizeRange(settings.edgeFade, 0.85f, 0.1f, 2.0f);
    push.ghostCount = std::min(settings.ghostCount, 8u);
    push.ghostDispersal = SanitizeRange(settings.ghostDispersal, 0.35f, 0.0f, 2.0f);
    push.arcIntensity = SanitizeRange(settings.arcIntensity, 0.65f, 0.0f, 8.0f);
    push.arcRadius = SanitizeRange(settings.arcRadius, 0.78f, 0.1f, 1.5f);
    push.arcWidth = SanitizeRange(settings.arcWidth, 0.052f, 0.02f, 0.6f);
    push.veilingIntensity = SanitizeRange(settings.veilingIntensity, 0.30f, 0.0f, 4.0f);
    push.chromaticDispersion = SanitizeRange(settings.chromaticDispersion, 0.35f, 0.0f, 8.0f);
    push.anamorphicIntensity = SanitizeRange(settings.anamorphicIntensity, 0.0f, 0.0f, 8.0f);
    push.cameraAngle = std::isfinite(cameraAngle) ? cameraAngle : 0.0f;
    push.aspect = static_cast<float>(width) / static_cast<float>(std::max(height, 1u));
    push.padding = 0.0f;
    return push;
}

}

RhiLensFlarePass::RhiLensFlarePass() = default;

RhiLensFlarePass::~RhiLensFlarePass()
{
    if (device != nullptr)
    {
        device->waitForIdle();
    }

    for (Target &target : targets)
    {
        ClearTarget(target);
    }

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        tonemappingSets[i] = nullptr;
        tonemappingBuffers[i] = nullptr;
        tonemappingHandles[i] = 0;
    }

    dummyIsSkyTexture = nullptr;
    dummyIsSkyCleared = false;
    sampler = nullptr;
    blurPipeline = nullptr;
    featurePipeline = nullptr;
    extractPipeline = nullptr;
    blurPushLayout = nullptr;
    featurePushLayout = nullptr;
    extractPushLayout = nullptr;
    destinationLayout = nullptr;
    tonemappingLayout = nullptr;
    compositeSourceLayout = nullptr;
    extractDestLayout = nullptr;
    extractSourceLayout = nullptr;
    sourceLayout = nullptr;
    blurShader = nullptr;
    featureShader = nullptr;
    extractShader = nullptr;
}

bool RhiLensFlarePass::Create(nvrhi::IDevice *pDevice,
                              rhi::RhiFrameContext *pFrameContext,
                              const Tonemapping *pTonemapping,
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
    tonemapping = pTonemapping;

    if (device == nullptr)
    {
        LogMessage(print, "Warning: RHI: the lens flare pass needs an RHI device");
        return false;
    }

    if (frameContext == nullptr || !frameContext->IsCreated())
    {
        LogMessage(print, "Warning: RHI: the lens flare pass needs the frame context of the RHI layer");
        return false;
    }

    if (pTonemapping == nullptr || pTonemapping->GetElementSize() == 0)
    {
        LogMessage(print, "Warning: RHI: the lens flare pass needs the engine tonemapping buffer");
        return false;
    }

    if (!CreateShaders() || !CreateLayouts() || !CreatePipelines())
    {
        return false;
    }

    const nvrhi::SamplerDesc samplerDesc = nvrhi::SamplerDesc()
        .setMinFilter(true)
        .setMagFilter(true)
        .setMipFilter(false)
        .setAllAddressModes(nvrhi::SamplerAddressMode::Clamp);

    sampler = rhi::createSampler(device, samplerDesc, "RhiLensFlarePass sampler");
    if (sampler == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the lens flare pass sampler");
        return false;
    }

    nvrhi::TextureDesc skyDummyDesc;
    skyDummyDesc.dimension = nvrhi::TextureDimension::Texture2D;
    skyDummyDesc.format = nvrhi::Format::R8_UINT;
    skyDummyDesc.width = 1;
    skyDummyDesc.height = 1;
    skyDummyDesc.mipLevels = 1;
    skyDummyDesc.isShaderResource = true;
    skyDummyDesc.isUAV = true;
    skyDummyDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    skyDummyDesc.keepInitialState = true;
    dummyIsSkyTexture = rhi::createTexture(device, skyDummyDesc, "RhiLensFlarePass dummyIsSky");
    if (dummyIsSkyTexture == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the lens flare pass dummy sky texture");
        return false;
    }
    dummyIsSkyCleared = false;

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        if (!PrepareTonemappingSet(i))
        {
            return false;
        }
    }

    created = true;
    return true;
}

bool RhiLensFlarePass::CreateShaders()
{
    extractShader = rhi::loadShader(device, shaderFolderPath + EXTRACT_SHADER_FILE_NAME,
                                    nvrhi::ShaderType::Compute, EXTRACT_SHADER_FILE_NAME);
    if (extractShader == nullptr)
    {
        LogMessage(print, "Warning: RHI: cannot load the lens flare shader \"" +
                              shaderFolderPath + EXTRACT_SHADER_FILE_NAME + "\"");
        return false;
    }

    featureShader = rhi::loadShader(device, shaderFolderPath + FEATURE_SHADER_FILE_NAME,
                                    nvrhi::ShaderType::Compute, FEATURE_SHADER_FILE_NAME);
    if (featureShader == nullptr)
    {
        LogMessage(print, "Warning: RHI: cannot load the lens flare shader \"" +
                              shaderFolderPath + FEATURE_SHADER_FILE_NAME + "\"");
        return false;
    }

    blurShader = rhi::loadShader(device, shaderFolderPath + BLUR_SHADER_FILE_NAME,
                                 nvrhi::ShaderType::Compute, BLUR_SHADER_FILE_NAME);
    if (blurShader == nullptr)
    {
        LogMessage(print, "Warning: RHI: cannot load the lens flare shader \"" +
                              shaderFolderPath + BLUR_SHADER_FILE_NAME + "\"");
        return false;
    }

    return true;
}

bool RhiLensFlarePass::CreateLayouts()
{
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setShaderResourceOffset(0)
                                   .setSamplerOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(LENS_FLARE_SRV_SLOT));
        desc.addItem(nvrhi::BindingLayoutItem::Sampler(LENS_FLARE_SAMPLER_SLOT));
        sourceLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setShaderResourceOffset(0)
                                   .setSamplerOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(LENS_FLARE_SRV_SLOT));
        desc.addItem(nvrhi::BindingLayoutItem::Sampler(LENS_FLARE_SAMPLER_SLOT));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(LENS_FLARE_IS_SKY_SLOT));
        extractSourceLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setUnorderedAccessViewOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(LENS_FLARE_EXTRACT_LAMP_SLOT));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(LENS_FLARE_EXTRACT_SUN_SLOT));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(LENS_FLARE_EXTRACT_BLINDING_SLOT));
        extractDestLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setShaderResourceOffset(0)
                                   .setSamplerOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(LENS_FLARE_BRIGHT_SLOT));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(LENS_FLARE_STREAK_SLOT));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(LENS_FLARE_SOFT_SLOT));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(LENS_FLARE_HALO_SLOT));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(LENS_FLARE_SUN_CORONA_SLOT));
        desc.addItem(nvrhi::BindingLayoutItem::Sampler(LENS_FLARE_COMPOSITE_SAMPLER_SLOT));
        compositeSourceLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setShaderResourceOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LUM_HISTOGRAM));
        tonemappingLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setUnorderedAccessViewOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(LENS_FLARE_DESTINATION_SLOT));
        destinationLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.addItem(nvrhi::BindingLayoutItem::PushConstants(0, sizeof(LensFlareExtractPush)));
        extractPushLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.addItem(nvrhi::BindingLayoutItem::PushConstants(0, sizeof(LensFlareFeaturePush)));
        featurePushLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.addItem(nvrhi::BindingLayoutItem::PushConstants(0, sizeof(LensFlareBlurPush)));
        blurPushLayout = device->createBindingLayout(desc);
    }

    if (sourceLayout == nullptr || extractSourceLayout == nullptr || extractDestLayout == nullptr ||
        compositeSourceLayout == nullptr || tonemappingLayout == nullptr || destinationLayout == nullptr ||
        extractPushLayout == nullptr || featurePushLayout == nullptr || blurPushLayout == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create a lens flare pass binding layout");
        return false;
    }

    return true;
}

bool RhiLensFlarePass::CreatePipelines()
{
    {
        nvrhi::ComputePipelineDesc desc;
        desc.setComputeShader(extractShader);
        desc.addBindingLayout(extractSourceLayout);
        desc.addBindingLayout(tonemappingLayout);
        desc.addBindingLayout(extractDestLayout);
        desc.addBindingLayout(extractPushLayout);
        extractPipeline = rhi::createComputePipeline(device, desc, "RhiLensFlarePass extract");
    }

    {
        nvrhi::ComputePipelineDesc desc;
        desc.setComputeShader(featureShader);
        desc.addBindingLayout(compositeSourceLayout);
        desc.addBindingLayout(destinationLayout);
        desc.addBindingLayout(featurePushLayout);
        featurePipeline = rhi::createComputePipeline(device, desc, "RhiLensFlarePass feature");
    }

    {
        nvrhi::ComputePipelineDesc desc;
        desc.setComputeShader(blurShader);
        desc.addBindingLayout(sourceLayout);
        desc.addBindingLayout(destinationLayout);
        desc.addBindingLayout(blurPushLayout);
        blurPipeline = rhi::createComputePipeline(device, desc, "RhiLensFlarePass blur");
    }

    if (extractPipeline == nullptr || featurePipeline == nullptr || blurPipeline == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create a lens flare pass compute pipeline");
        return false;
    }

    return true;
}

bool RhiLensFlarePass::PrepareTonemappingSet(uint32_t frameIndex)
{
    if (tonemapping == nullptr)
    {
        return false;
    }

    const uint64_t bufferHandle =
        static_cast<uint64_t>(reinterpret_cast<uintptr_t>(tonemapping->GetBuffer(frameIndex)));

    if (bufferHandle == 0)
    {
        if (!warnedBadTonemapping)
        {
            warnedBadTonemapping = true;
            LogMessage(print, "Warning: RHI: the lens flare pass got no engine tonemapping buffer");
        }
        return false;
    }

    if (tonemappingSets[frameIndex] != nullptr && tonemappingHandles[frameIndex] == bufferHandle)
    {
        return true;
    }

    if (tonemappingSets[frameIndex] != nullptr)
    {
        if (frameContext != nullptr)
        {
            frameContext->Retire(tonemappingSets[frameIndex]);
        }
        tonemappingSets[frameIndex] = nullptr;
        tonemappingBuffers[frameIndex] = nullptr;
    }

    const uint32_t elementSize = tonemapping->GetElementSize();
    if (elementSize == 0)
    {
        return false;
    }

    nvrhi::BufferDesc desc;
    desc.byteSize = elementSize;
    desc.structStride = elementSize;
    desc.canHaveUAVs = true;
    desc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    desc.keepInitialState = true;
    desc.debugName = "RhiLensFlarePass tonemapping wrap " + std::to_string(frameIndex);

    tonemappingBuffers[frameIndex] = device->createHandleForNativeBuffer(
        nvrhi::ObjectTypes::VK_Buffer, nvrhi::Object(bufferHandle), desc);
    if (tonemappingBuffers[frameIndex] == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to wrap the engine tonemapping buffer for the lens flare pass");
        return false;
    }

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_LUM_HISTOGRAM, tonemappingBuffers[frameIndex]));
    tonemappingSets[frameIndex] = device->createBindingSet(setDesc, tonemappingLayout);
    if (tonemappingSets[frameIndex] == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the lens flare pass tonemapping binding set");
        return false;
    }

    tonemappingHandles[frameIndex] = bufferHandle;
    return true;
}

bool RhiLensFlarePass::PrepareSourceSet(Target &target, nvrhi::ITexture *pSource, nvrhi::ITexture *pIsSky)
{
    if (target.sourceSet != nullptr && target.sourceTexture == pSource && target.isSkyTexture == pIsSky)
    {
        return true;
    }

    if (target.sourceSet != nullptr)
    {
        if (frameContext != nullptr)
        {
            frameContext->Retire(target.sourceSet);
        }
        target.sourceSet = nullptr;
        target.sourceTexture = nullptr;
        target.isSkyTexture = nullptr;
    }

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(LENS_FLARE_SRV_SLOT, pSource));
    setDesc.addItem(nvrhi::BindingSetItem::Sampler(LENS_FLARE_SAMPLER_SLOT, sampler));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(LENS_FLARE_IS_SKY_SLOT, pIsSky));

    target.sourceSet = device->createBindingSet(setDesc, extractSourceLayout);
    if (target.sourceSet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the lens flare pass source binding set");
        return false;
    }

    target.sourceTexture = pSource;
    target.isSkyTexture = pIsSky;
    return true;
}

nvrhi::ITexture *RhiLensFlarePass::ResolveIsSkyTexture(const RenderInputs &inputs, bool &outUseExternalTracking)
{
    outUseExternalTracking = false;

    if (inputs.pIsSkyTexture != nullptr)
    {
        const nvrhi::TextureDesc &skyDesc = inputs.pIsSkyTexture->getDesc();
        if (skyDesc.dimension == nvrhi::TextureDimension::Texture2D &&
            skyDesc.width == inputs.width && skyDesc.height == inputs.height &&
            skyDesc.format == nvrhi::Format::R8_UINT)
        {
            outUseExternalTracking = !skyDesc.keepInitialState;
            return inputs.pIsSkyTexture;
        }
    }

    return dummyIsSkyTexture.Get();
}

nvrhi::ITexture *RhiLensFlarePass::ResolveSourceTexture(const RenderInputs &inputs, bool &outUseExternalTracking)
{
    outUseExternalTracking = false;

    if (inputs.pHdrSource != nullptr)
    {
        const nvrhi::TextureDesc &hdrDesc = inputs.pHdrSource->getDesc();
        if (hdrDesc.dimension == nvrhi::TextureDimension::Texture2D &&
            hdrDesc.width == inputs.width && hdrDesc.height == inputs.height &&
            IsSupportedSourceFormat(hdrDesc.format))
        {
            outUseExternalTracking = !hdrDesc.keepInitialState;
            return inputs.pHdrSource;
        }
    }
    else if (inputs.pBloomDownsample != nullptr)
    {
        const nvrhi::TextureDesc &downsampleDesc = inputs.pBloomDownsample->getDesc();
        if (downsampleDesc.dimension == nvrhi::TextureDimension::Texture2D &&
            downsampleDesc.width > 0 && downsampleDesc.height > 0 &&
            IsSupportedSourceFormat(downsampleDesc.format))
        {
            return inputs.pBloomDownsample;
        }
    }

    if (!warnedBadSource)
    {
        warnedBadSource = true;
        LogMessage(print, "Warning: RHI: the lens flare pass needs a valid HDR 2D source texture");
    }

    return nullptr;
}

bool RhiLensFlarePass::CanRender(const RenderInputs &inputs, const Settings &settings) const
{
    if (!created || inputs.pCommandList == nullptr || inputs.frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return false;
    }

    if (!settings.isActive || !std::isfinite(settings.intensity) || !(settings.intensity > 0.0f))
    {
        return false;
    }

    return inputs.width > 0 && inputs.height > 0;
}

void RhiLensFlarePass::Render(const RenderInputs &inputs, const Settings &settings)
{
    if (inputs.frameIndex < MAX_FRAMES_IN_FLIGHT)
    {
        targets[inputs.frameIndex].rendered = false;
    }

    if (!CanRender(inputs, settings))
    {
        return;
    }

    bool useExternalTracking = false;
    nvrhi::ITexture *const pSource = ResolveSourceTexture(inputs, useExternalTracking);
    if (pSource == nullptr)
    {
        return;
    }

    bool useExternalIsSkyTracking = false;
    nvrhi::ITexture *const pIsSky = ResolveIsSkyTexture(inputs, useExternalIsSkyTracking);
    if (pIsSky == nullptr)
    {
        return;
    }

    const uint32_t normalizedQuality = settings.quality >= 1u ? 1u : 0u;
    Target &target = targets[inputs.frameIndex];

    if (!EnsureTarget(target, inputs.width, inputs.height, normalizedQuality))
    {
        LogMessage(print, "Warning: RHI: failed to create the lens flare pass targets");
        return;
    }

    if (!PrepareTonemappingSet(inputs.frameIndex) || !PrepareSourceSet(target, pSource, pIsSky))
    {
        return;
    }

    if (pIsSky == dummyIsSkyTexture.Get() && !dummyIsSkyCleared)
    {
        inputs.pCommandList->clearTextureUInt(dummyIsSkyTexture, nvrhi::AllSubresources, 0u);
        dummyIsSkyCleared = true;
    }

    const TrackedInputTexture trackedSource =
        BeginTrackedInput(inputs.pCommandList, pSource, useExternalTracking, true);
    const TrackedInputTexture trackedIsSky =
        BeginTrackedInput(inputs.pCommandList, pIsSky, useExternalIsSkyTracking, false);

    RecordExtractPass(inputs, target, settings);
    RecordStreakPasses(inputs.pCommandList, target, settings);
    RecordHaloAndGhostPasses(inputs.pCommandList, target, settings);
    RecordSunCoronaPasses(inputs.pCommandList, target, inputs.cameraAngle);
    RecordCompositePass(inputs, target, settings);

    EndTrackedInput(inputs.pCommandList, trackedSource);
    EndTrackedInput(inputs.pCommandList, trackedIsSky);
    if (trackedSource.restoreOnEnd || trackedIsSky.restoreOnEnd)
    {
        inputs.pCommandList->commitBarriers();
    }

    target.rendered = true;
}

bool RhiLensFlarePass::EnsureTarget(Target &target, uint32_t width, uint32_t height, uint32_t quality)
{
    if (target.width == width && target.height == height && target.quality == quality &&
        target.result.texture != nullptr && target.extractDestSet != nullptr &&
        target.compositeSet != nullptr)
    {
        return true;
    }

    ReleaseTarget(target);

    const uint32_t targetWidth = ComputeScaledExtent(width, quality);
    const uint32_t targetHeight = ComputeScaledExtent(height, quality);
    const uint32_t softWidth = std::max(1u, (targetWidth + 1u) / 2u);
    const uint32_t softHeight = std::max(1u, (targetHeight + 1u) / 2u);
    const uint32_t haloWidth = std::max(1u, (softWidth + 1u) / 2u);
    const uint32_t haloHeight = std::max(1u, (softHeight + 1u) / 2u);
    const uint32_t resultWidth = std::max(1u, (width + 1u) / 2u);
    const uint32_t resultHeight = std::max(1u, (height + 1u) / 2u);

    struct LevelSpec
    {
        Level *level;
        uint32_t levelWidth;
        uint32_t levelHeight;
        const char *name;
    };

    const std::array<LevelSpec, 11> specs = {{
        { &target.bright, targetWidth, targetHeight, "RhiLensFlarePass bright" },
        { &target.sunBright, targetWidth, targetHeight, "RhiLensFlarePass sunBright" },
        { &target.blindingBright, targetWidth, targetHeight, "RhiLensFlarePass blindingBright" },
        { &target.streakA, targetWidth, targetHeight, "RhiLensFlarePass streakA" },
        { &target.streakB, targetWidth, targetHeight, "RhiLensFlarePass streakB" },
        { &target.softA, softWidth, softHeight, "RhiLensFlarePass softA" },
        { &target.softB, softWidth, softHeight, "RhiLensFlarePass softB" },
        { &target.haloA, haloWidth, haloHeight, "RhiLensFlarePass haloA" },
        { &target.haloB, haloWidth, haloHeight, "RhiLensFlarePass haloB" },
        { &target.sunCorona, softWidth, softHeight, "RhiLensFlarePass sunCorona" },
        { &target.result, resultWidth, resultHeight, "RhiLensFlarePass result" },
    }};

    for (const LevelSpec &spec : specs)
    {
        if (!CreateLevel(*spec.level, spec.levelWidth, spec.levelHeight, spec.name))
        {
            ReleaseTarget(target);
            return false;
        }
    }

    if (!CreateExtractDestSet(target) || !CreateCompositeSet(target))
    {
        ReleaseTarget(target);
        return false;
    }

    target.width = width;
    target.height = height;
    target.quality = quality;
    return true;
}

bool RhiLensFlarePass::CreateLevel(Level &level, uint32_t width, uint32_t height, const std::string &name)
{
    nvrhi::TextureDesc desc;
    desc.dimension = nvrhi::TextureDimension::Texture2D;
    desc.format = nvrhi::Format::RGBA16_FLOAT;
    desc.width = width;
    desc.height = height;
    desc.mipLevels = 1;
    desc.isShaderResource = true;
    desc.isUAV = true;
    desc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    desc.keepInitialState = true;

    level.texture = rhi::createTexture(device, desc, name);
    if (level.texture == nullptr)
    {
        return false;
    }

    nvrhi::BindingSetDesc srvSetDesc;
    srvSetDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(LENS_FLARE_SRV_SLOT, level.texture));
    srvSetDesc.addItem(nvrhi::BindingSetItem::Sampler(LENS_FLARE_SAMPLER_SLOT, sampler));

    level.srvSet = device->createBindingSet(srvSetDesc, sourceLayout);
    if (level.srvSet == nullptr)
    {
        return false;
    }

    nvrhi::BindingSetDesc uavSetDesc;
    uavSetDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(LENS_FLARE_DESTINATION_SLOT, level.texture));

    level.uavSet = device->createBindingSet(uavSetDesc, destinationLayout);
    if (level.uavSet == nullptr)
    {
        return false;
    }

    return true;
}

bool RhiLensFlarePass::CreateExtractDestSet(Target &target)
{
    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(LENS_FLARE_EXTRACT_LAMP_SLOT, target.bright.texture));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(LENS_FLARE_EXTRACT_SUN_SLOT, target.sunBright.texture));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(LENS_FLARE_EXTRACT_BLINDING_SLOT, target.blindingBright.texture));

    target.extractDestSet = device->createBindingSet(setDesc, extractDestLayout);
    return target.extractDestSet != nullptr;
}

bool RhiLensFlarePass::CreateCompositeSet(Target &target)
{
    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(LENS_FLARE_BRIGHT_SLOT, target.bright.texture));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(LENS_FLARE_STREAK_SLOT, target.streakA.texture));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(LENS_FLARE_SOFT_SLOT, target.softA.texture));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(LENS_FLARE_HALO_SLOT, target.haloA.texture));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(LENS_FLARE_SUN_CORONA_SLOT, target.sunCorona.texture));
    setDesc.addItem(nvrhi::BindingSetItem::Sampler(LENS_FLARE_COMPOSITE_SAMPLER_SLOT, sampler));

    target.compositeSet = device->createBindingSet(setDesc, compositeSourceLayout);
    return target.compositeSet != nullptr;
}

void RhiLensFlarePass::RecordExtractPass(const RenderInputs &inputs,
                                         const Target &target,
                                         const Settings &settings)
{
    const LensFlareExtractPush push = BuildExtractPush(settings);
    const DispatchDesc dispatch{
        extractPipeline,
        { target.sourceSet, tonemappingSets[inputs.frameIndex], target.extractDestSet },
        3u,
        target.bright.texture->getDesc().width,
        target.bright.texture->getDesc().height,
        &push,
        sizeof(push)
    };
    RecordDispatch(inputs.pCommandList, dispatch);
}

void RhiLensFlarePass::RecordBlurDispatch(nvrhi::ICommandList *pCommandList,
                                          const Level &source,
                                          const Level &dest,
                                          const DispatchBlurParams &params)
{
    const LensFlareBlurPush push = { params.mode, params.stepScale, params.param0, params.param1 };
    const DispatchDesc dispatch{
        blurPipeline,
        { source.srvSet, dest.uavSet, nullptr },
        2u,
        dest.texture->getDesc().width,
        dest.texture->getDesc().height,
        &push,
        sizeof(push)
    };
    RecordDispatch(pCommandList, dispatch);
}

void RhiLensFlarePass::RecordStreakPasses(nvrhi::ICommandList *pCommandList,
                                          const Target &target,
                                          const Settings &settings)
{
    const float anamorphic = SanitizeRange(settings.anamorphicIntensity, 0.0f, 0.0f, 8.0f);
    if (anamorphic <= 1e-4f)
    {
        pCommandList->clearTextureFloat(target.streakA.texture, nvrhi::AllSubresources, nvrhi::Color(0.0f));
        return;
    }

    const float targetWidth = static_cast<float>(target.bright.texture->getDesc().width);
    const float baseStride = std::max(1.0f, targetWidth / 480.0f);
    RecordBlurDispatch(pCommandList, target.bright, target.streakA, { 3u, baseStride, 0.78f, baseStride });
    RecordBlurDispatch(pCommandList, target.streakA, target.streakB, { 3u, baseStride * 4.0f, 0.72f, baseStride });
    RecordBlurDispatch(pCommandList, target.streakB, target.streakA, { 3u, baseStride * 16.0f, 0.68f, baseStride });
}

void RhiLensFlarePass::RecordHaloAndGhostPasses(nvrhi::ICommandList *pCommandList,
                                                const Target &target,
                                                const Settings &settings)
{
    const float arcIntensity = SanitizeRange(settings.arcIntensity, 0.65f, 0.0f, 8.0f);
    const uint32_t ghostCount = std::min(settings.ghostCount, 8u);
    if (arcIntensity <= 1e-4f && ghostCount == 0u)
    {
        pCommandList->clearTextureFloat(target.softA.texture, nvrhi::AllSubresources, nvrhi::Color(0.0f));
        pCommandList->clearTextureFloat(target.haloA.texture, nvrhi::AllSubresources, nvrhi::Color(0.0f));
        return;
    }

    const float centerExclusion = SanitizeRange(settings.centerExclusion, 0.35f, 0.0f, 1.5f);
    const float aspect =
        static_cast<float>(target.width) / static_cast<float>(std::max(target.height, 1u));

    RecordBlurDispatch(pCommandList, target.blindingBright, target.softA, { 2u, 1.0f, centerExclusion, aspect });
    RecordBlurDispatch(pCommandList, target.softA, target.softB, { 0u, 1.0f, 0.0f, 0.0f });
    RecordBlurDispatch(pCommandList, target.softB, target.softA, { 1u, 1.0f, 0.0f, 0.0f });

    const float haloStep = std::clamp(
        static_cast<float>(target.haloA.texture->getDesc().height) / 45.0f, 0.75f, 8.0f);
    RecordBlurDispatch(pCommandList, target.softA, target.haloA, { 4u, 1.0f, 0.0f, 0.0f });
    RecordBlurDispatch(pCommandList, target.haloA, target.haloB, { 0u, haloStep, 0.0f, 0.0f });
    RecordBlurDispatch(pCommandList, target.haloB, target.haloA, { 1u, haloStep, 0.0f, 0.0f });
}

void RhiLensFlarePass::RecordSunCoronaPasses(nvrhi::ICommandList *pCommandList,
                                             const Target &target,
                                             float cameraAngle)
{
    const float coronaStep = std::clamp(
        static_cast<float>(target.sunCorona.texture->getDesc().height) / 90.0f, 1.0f, 8.0f);
    const float starAngle = std::isfinite(cameraAngle) ? (cameraAngle * 0.3f) : 0.0f;

    RecordBlurDispatch(pCommandList, target.sunBright, target.softB, { 4u, 1.0f, 0.0f, 0.0f });
    RecordBlurDispatch(pCommandList, target.softB, target.sunCorona, { 0u, coronaStep, 0.0f, 0.0f });
    RecordBlurDispatch(pCommandList, target.sunCorona, target.softB, { 1u, coronaStep, 0.0f, 0.0f });
    RecordBlurDispatch(pCommandList, target.softB, target.sunCorona, { 5u, coronaStep, starAngle, 0.0f });
}

void RhiLensFlarePass::RecordCompositePass(const RenderInputs &inputs,
                                           const Target &target,
                                           const Settings &settings)
{
    const LensFlareFeaturePush push =
        BuildFeaturePush(settings, inputs.width, inputs.height, inputs.cameraAngle);

    const DispatchDesc dispatch{
        featurePipeline,
        { target.compositeSet, target.result.uavSet, nullptr },
        2u,
        target.result.texture->getDesc().width,
        target.result.texture->getDesc().height,
        &push,
        sizeof(push)
    };
    RecordDispatch(inputs.pCommandList, dispatch);
}

void RhiLensFlarePass::RecordDispatch(nvrhi::ICommandList *pCommandList, const DispatchDesc &desc)
{
    nvrhi::ComputeState state;
    state.setPipeline(desc.pPipeline);

    const uint32_t count = std::min(desc.setCount, static_cast<uint32_t>(desc.sets.size()));
    for (uint32_t i = 0; i < count; i++)
    {
        state.addBindingSet(desc.sets[i]);
    }

    pCommandList->setComputeState(state);

    if (desc.pPushData != nullptr)
    {
        pCommandList->setPushConstants(desc.pPushData, desc.pushSize);
    }

    pCommandList->dispatch(Utils::GetWorkGroupCount(desc.destinationWidth, GROUP_SIZE),
                           Utils::GetWorkGroupCount(desc.destinationHeight, GROUP_SIZE), 1);
}

nvrhi::ITexture *RhiLensFlarePass::GetResultTexture(uint32_t frameIndex) const
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return nullptr;
    }

    const Target &target = targets[frameIndex];
    return target.rendered ? target.result.texture.Get() : nullptr;
}

void RhiLensFlarePass::ReleaseTargets()
{
    for (Target &target : targets)
    {
        ReleaseTarget(target);
    }
}

void RhiLensFlarePass::ReleaseLevel(Level &level)
{
    if (frameContext != nullptr)
    {
        if (level.srvSet != nullptr)
        {
            frameContext->Retire(level.srvSet);
        }
        if (level.uavSet != nullptr)
        {
            frameContext->Retire(level.uavSet);
        }
        if (level.texture != nullptr)
        {
            frameContext->Retire(level.texture);
        }
    }

    ClearLevel(level);
}

void RhiLensFlarePass::ReleaseTarget(Target &target)
{
    if (frameContext != nullptr)
    {
        if (target.sourceSet != nullptr)
        {
            frameContext->Retire(target.sourceSet);
        }
        if (target.extractDestSet != nullptr)
        {
            frameContext->Retire(target.extractDestSet);
        }
        if (target.compositeSet != nullptr)
        {
            frameContext->Retire(target.compositeSet);
        }
    }

    target.sourceSet = nullptr;
    target.extractDestSet = nullptr;
    target.compositeSet = nullptr;
    target.sourceTexture = nullptr;
    target.isSkyTexture = nullptr;

    const std::array<Level *, 11> levels = {
        &target.bright, &target.sunBright, &target.blindingBright,
        &target.streakA, &target.streakB, &target.softA, &target.softB,
        &target.haloA, &target.haloB, &target.sunCorona, &target.result
    };
    for (Level *pLevel : levels)
    {
        ReleaseLevel(*pLevel);
    }

    target.width = 0;
    target.height = 0;
    target.quality = 0;
    target.rendered = false;
}

void RhiLensFlarePass::ClearLevel(Level &level)
{
    level.srvSet = nullptr;
    level.uavSet = nullptr;
    level.texture = nullptr;
}

void RhiLensFlarePass::ClearTarget(Target &target)
{
    target.sourceSet = nullptr;
    target.extractDestSet = nullptr;
    target.compositeSet = nullptr;
    target.sourceTexture = nullptr;
    target.isSkyTexture = nullptr;

    const std::array<Level *, 11> levels = {
        &target.bright, &target.sunBright, &target.blindingBright,
        &target.streakA, &target.streakB, &target.softA, &target.softB,
        &target.haloA, &target.haloB, &target.sunCorona, &target.result
    };
    for (Level *pLevel : levels)
    {
        ClearLevel(*pLevel);
    }

    target.width = 0;
    target.height = 0;
    target.quality = 0;
    target.rendered = false;
}
