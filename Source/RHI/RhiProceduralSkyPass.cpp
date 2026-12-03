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

#include "RhiProceduralSkyPass.h"

#include "RhiFrameContext.h"
#include "RhiPipeline.h"
#include "RhiResources.h"

#include "../Utils.h"

#include <algorithm>
#include <cstring>
#include <string>

using namespace qray;

namespace
{

// The engine blobs, by the file names the shader build writes.
const char *const SKY_SHADER_FILE_NAME = "CmProceduralSky.comp.spv";
const char *const ATMO_SHADER_FILE_NAME = "CmAtmosphereLut.comp.spv";

// The workgroup size of both compute shaders: [numthreads(16, 16, 1)].
constexpr uint32_t SKY_GROUP_SIZE = 16;

// Set 0 raw bindings of CmProceduralSky.comp.hlsl.
constexpr uint32_t SKY_CUBEMAP_UAV_SLOT = 0;
constexpr uint32_t SKY_PARAMS_CB_SLOT = 1;
constexpr uint32_t SKY_ENV_CUBEMAP_UAV_SLOT = 2;
constexpr uint32_t SKY_CLOUD_LAYER_SRV_SLOT = 3;
constexpr uint32_t SKY_CLOUD_LAYER_SAMPLER_SLOT = 4;
constexpr uint32_t SKY_ATMO_SKY_SRV_SLOT = 5;
constexpr uint32_t SKY_ATMO_TRANS_SRV_SLOT = 6;

// Set 0 raw bindings of CmAtmosphereLut.comp.hlsl.
constexpr uint32_t ATMO_SKY_UAV_SLOT = 0;
constexpr uint32_t ATMO_PARAMS_CB_SLOT = 1;
constexpr uint32_t ATMO_TRANS_UAV_SLOT = 2;

struct SkySetInputs
{
    nvrhi::ITexture *cubemap = nullptr;
    nvrhi::ITexture *environment = nullptr;
    nvrhi::IBuffer *paramsBuffer = nullptr;
    nvrhi::ITexture *cloudLayer = nullptr;
    nvrhi::ISampler *cloudLayerSampler = nullptr;
    nvrhi::ITexture *atmoSky = nullptr;
    nvrhi::ITexture *atmoTrans = nullptr;
};

nvrhi::VulkanBindingOffsets ZeroBindingOffsets()
{
    return nvrhi::VulkanBindingOffsets()
        .setShaderResourceOffset(0)
        .setUnorderedAccessViewOffset(0)
        .setConstantBufferOffset(0)
        .setSamplerOffset(0);
}

nvrhi::TextureHandle CreateCubemapTexture(nvrhi::IDevice *device,
                                          uint32_t size,
                                          uint32_t mipLevels,
                                          bool isRenderTarget,
                                          const char *pDebugName)
{
    nvrhi::TextureDesc desc;
    desc.dimension = nvrhi::TextureDimension::TextureCube;
    desc.format = nvrhi::Format::RGBA16_FLOAT;
    desc.width = size;
    desc.height = size;
    desc.arraySize = RhiProceduralSkyPass::CUBEMAP_FACE_COUNT;
    desc.mipLevels = mipLevels;
    desc.sampleCount = 1;

    desc.isShaderResource = true;
    desc.isRenderTarget = isRenderTarget;
    desc.isUAV = true;

    desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    desc.keepInitialState = true;

    return rhi::createTexture(device, desc, pDebugName);
}

nvrhi::TextureHandle CreatePlaceholderCloudLayer(nvrhi::IDevice *device)
{
    nvrhi::TextureDesc desc;
    desc.dimension = nvrhi::TextureDimension::TextureCube;
    desc.format = nvrhi::Format::RGBA16_FLOAT;
    desc.width = 1;
    desc.height = 1;
    desc.arraySize = RhiProceduralSkyPass::CUBEMAP_FACE_COUNT;
    desc.mipLevels = 1;
    desc.sampleCount = 1;

    desc.isShaderResource = true;

    desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    desc.keepInitialState = true;

    return rhi::createTexture(device, desc, "RhiProceduralSkyPass placeholder cloud layer (RGBA16F 1)");
}

nvrhi::BindingSetHandle CreateSkySet(nvrhi::IDevice *device,
                                    nvrhi::IBindingLayout *pLayout,
                                    const SkySetInputs &inputs)
{
    const nvrhi::TextureSubresourceSet subresources(
        nvrhi::MipLevel(0), nvrhi::MipLevel(1),
        nvrhi::ArraySlice(0), nvrhi::TextureSubresourceSet::AllArraySlices);

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
        SKY_CUBEMAP_UAV_SLOT, inputs.cubemap, nvrhi::Format::RGBA16_FLOAT, subresources,
        nvrhi::TextureDimension::Texture2DArray));
    setDesc.addItem(nvrhi::BindingSetItem::ConstantBuffer(SKY_PARAMS_CB_SLOT, inputs.paramsBuffer));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
        SKY_ENV_CUBEMAP_UAV_SLOT, inputs.environment, nvrhi::Format::RGBA16_FLOAT, subresources,
        nvrhi::TextureDimension::Texture2DArray));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(SKY_CLOUD_LAYER_SRV_SLOT, inputs.cloudLayer));
    setDesc.addItem(nvrhi::BindingSetItem::Sampler(SKY_CLOUD_LAYER_SAMPLER_SLOT, inputs.cloudLayerSampler));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(SKY_ATMO_SKY_SRV_SLOT, inputs.atmoSky));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(SKY_ATMO_TRANS_SRV_SLOT, inputs.atmoTrans));

    return device->createBindingSet(setDesc, pLayout);
}

nvrhi::BindingSetHandle CreateAtmoSet(nvrhi::IDevice *device,
                                     nvrhi::IBindingLayout *pLayout,
                                     nvrhi::ITexture *pAtmoSky,
                                     nvrhi::ITexture *pAtmoTrans,
                                     nvrhi::IBuffer *pParamsBuffer)
{
    const nvrhi::TextureSubresourceSet subresources(
        nvrhi::MipLevel(0), nvrhi::MipLevel(1),
        nvrhi::ArraySlice(0), nvrhi::TextureSubresourceSet::AllArraySlices);

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
        ATMO_SKY_UAV_SLOT, pAtmoSky, nvrhi::Format::RGBA16_FLOAT, subresources,
        nvrhi::TextureDimension::Texture2DArray));
    setDesc.addItem(nvrhi::BindingSetItem::ConstantBuffer(ATMO_PARAMS_CB_SLOT, pParamsBuffer));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
        ATMO_TRANS_UAV_SLOT, pAtmoTrans, nvrhi::Format::RGBA16_FLOAT, subresources,
        nvrhi::TextureDimension::Texture2DArray));

    return device->createBindingSet(setDesc, pLayout);
}

void LogMessage(const RhiProceduralSkyPass::PrintFunction &print, const std::string &message)
{
    if (print != nullptr)
    {
        print(message.c_str());
    }
}

}

RhiProceduralSkyPass::RhiProceduralSkyPass() = default;

RhiProceduralSkyPass::~RhiProceduralSkyPass()
{
    if (device != nullptr)
    {
        // Everything the module owns was created by NVRHI for the module alone: no engine image is
        // wrapped, no set ever has to be retired, so a device idle is the whole teardown contract
        // (the host destroys the pass while it can still idle the device, like the siblings).
        device->waitForIdle();
    }

    for (uint32_t frameIndex = 0; frameIndex < MAX_FRAMES_IN_FLIGHT; frameIndex++)
    {
        skySets[frameIndex] = nullptr;
        atmoSets[frameIndex] = nullptr;
        paramsBuffers[frameIndex] = nullptr;
    }

    skySampler = nullptr;
    atmoTransTexture = nullptr;
    atmoSkyTexture = nullptr;
    environmentTexture = nullptr;
    cubemapTexture = nullptr;
    atmoPipeline = nullptr;
    skyPipeline = nullptr;
    atmoLayout = nullptr;
    skyLayout = nullptr;
    atmoShader = nullptr;
    skyShader = nullptr;
    placeholderCloudLayer = nullptr;
    cloudLayerSampler = nullptr;
    cloudLayerTexture = nullptr;
    cloudLayerReal = false;
}

bool RhiProceduralSkyPass::CreateShadersAndLayouts()
{
    skyShader = rhi::loadShader(device, shaderFolderPath + SKY_SHADER_FILE_NAME,
                                nvrhi::ShaderType::Compute, SKY_SHADER_FILE_NAME);
    if (skyShader == nullptr)
    {
        LogMessage(print, std::string("Warning: RHI: cannot load the procedural-sky pass shader \"") +
                              shaderFolderPath + SKY_SHADER_FILE_NAME + "\"");
        return false;
    }

    atmoShader = rhi::loadShader(device, shaderFolderPath + ATMO_SHADER_FILE_NAME,
                                 nvrhi::ShaderType::Compute, ATMO_SHADER_FILE_NAME);
    if (atmoShader == nullptr)
    {
        LogMessage(print, std::string("Warning: RHI: cannot load the atmosphere LUT shader \"") +
                              shaderFolderPath + ATMO_SHADER_FILE_NAME + "\"");
        return false;
    }

    const nvrhi::VulkanBindingOffsets zeroOffsets = ZeroBindingOffsets();
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(zeroOffsets);
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(SKY_CUBEMAP_UAV_SLOT));
        desc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(SKY_PARAMS_CB_SLOT));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(SKY_ENV_CUBEMAP_UAV_SLOT));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(SKY_CLOUD_LAYER_SRV_SLOT));
        desc.addItem(nvrhi::BindingLayoutItem::Sampler(SKY_CLOUD_LAYER_SAMPLER_SLOT));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(SKY_ATMO_SKY_SRV_SLOT));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(SKY_ATMO_TRANS_SRV_SLOT));
        desc.addItem(nvrhi::BindingLayoutItem::PushConstants(0, sizeof(uint32_t)));
        skyLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(zeroOffsets);
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(ATMO_SKY_UAV_SLOT));
        desc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(ATMO_PARAMS_CB_SLOT));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(ATMO_TRANS_UAV_SLOT));
        atmoLayout = device->createBindingLayout(desc);
    }

    if (skyLayout == nullptr || atmoLayout == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the procedural-sky pass binding layouts");
        return false;
    }
    return true;
}

bool RhiProceduralSkyPass::CreateTexturesAndSampler(nvrhi::ITexture *pCloudLayer, nvrhi::ISampler *pCloudLayerSampler)
{
    cubemapTexture = CreateCubemapTexture(
        device, CUBEMAP_SIZE, CUBEMAP_MIP_LEVELS, true, "RhiProceduralSkyPass cubemap (RGBA16F 1024, 6x11)");
    environmentTexture = CreateCubemapTexture(
        device, CUBEMAP_SIZE, CUBEMAP_MIP_LEVELS, true, "RhiProceduralSkyPass env cubemap (RGBA16F 1024, 6x11)");
    atmoSkyTexture = CreateCubemapTexture(
        device, ATMO_CUBEMAP_SIZE, 1, false, "RhiProceduralSkyPass atmo sky LUT (RGBA16F 256, 6x1)");
    atmoTransTexture = CreateCubemapTexture(
        device, ATMO_CUBEMAP_SIZE, 1, false, "RhiProceduralSkyPass atmo trans LUT (RGBA16F 256, 6x1)");

    if (cubemapTexture == nullptr || environmentTexture == nullptr ||
        atmoSkyTexture == nullptr || atmoTransTexture == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the procedural-sky pass cube images");
        return false;
    }

    const nvrhi::SamplerDesc samplerDesc = nvrhi::SamplerDesc()
        .setMinFilter(true)
        .setMagFilter(true)
        .setMipFilter(true)
        .setAllAddressModes(nvrhi::SamplerAddressMode::Repeat);
    skySampler = rhi::createSampler(device, samplerDesc, "RhiProceduralSkyPass sampler (linear, repeat)");
    if (skySampler == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the procedural-sky pass sampler");
        return false;
    }

    cloudLayerTexture = pCloudLayer;
    cloudLayerSampler = pCloudLayerSampler != nullptr ? pCloudLayerSampler : skySampler.Get();
    cloudLayerReal = pCloudLayer != nullptr;
    if (!cloudLayerReal)
    {
        placeholderCloudLayer = CreatePlaceholderCloudLayer(device);
        if (placeholderCloudLayer == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the procedural-sky pass cloud placeholder");
            return false;
        }
    }
    return true;
}

bool RhiProceduralSkyPass::CreatePipelinesAndPerFrameResources()
{
    {
        nvrhi::ComputePipelineDesc desc;
        desc.setComputeShader(skyShader);
        desc.addBindingLayout(skyLayout);
        skyPipeline = rhi::createComputePipeline(device, desc, "RhiProceduralSkyPass compute");
    }
    {
        nvrhi::ComputePipelineDesc desc;
        desc.setComputeShader(atmoShader);
        desc.addBindingLayout(atmoLayout);
        atmoPipeline = rhi::createComputePipeline(device, desc, "RhiProceduralSkyPass atmosphere LUT compute");
    }
    if (skyPipeline == nullptr || atmoPipeline == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the procedural-sky pass compute pipelines");
        return false;
    }

    nvrhi::ITexture *const effectiveCloudLayer = cloudLayerReal ? cloudLayerTexture : placeholderCloudLayer.Get();
    for (uint32_t frameIndex = 0; frameIndex < MAX_FRAMES_IN_FLIGHT; frameIndex++)
    {
        nvrhi::BufferDesc desc;
        desc.byteSize = sizeof(Params);
        desc.isConstantBuffer = true;
        desc.initialState = nvrhi::ResourceStates::CopyDest;
        desc.keepInitialState = true;

        paramsBuffers[frameIndex] = rhi::createBuffer(
            device, desc, "RhiProceduralSkyPass params " + std::to_string(frameIndex));
        if (paramsBuffers[frameIndex] == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create a procedural-sky pass params buffer");
            return false;
        }

        const SkySetInputs setInputs{
            cubemapTexture,
            environmentTexture,
            paramsBuffers[frameIndex],
            effectiveCloudLayer,
            cloudLayerSampler,
            atmoSkyTexture,
            atmoTransTexture,
        };
        skySets[frameIndex] = CreateSkySet(device, skyLayout, setInputs);
        atmoSets[frameIndex] = CreateAtmoSet(
            device, atmoLayout, atmoSkyTexture, atmoTransTexture, paramsBuffers[frameIndex]);
        if (skySets[frameIndex] == nullptr || atmoSets[frameIndex] == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create a procedural-sky pass binding set");
            return false;
        }
    }
    return true;
}

bool RhiProceduralSkyPass::Create(nvrhi::IDevice *pDevice,
                                  rhi::RhiFrameContext *pFrameContext,
                                  const char *pShaderFolderPath,
                                  nvrhi::ITexture *pCloudLayer,
                                  nvrhi::ISampler *pCloudLayerSampler,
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

    if (device == nullptr || frameContext == nullptr || !frameContext->IsCreated())
    {
        LogMessage(print, "Warning: RHI: the procedural-sky pass needs a created device and frame context");
        return false;
    }

    if (!CreateShadersAndLayouts() ||
        !CreateTexturesAndSampler(pCloudLayer, pCloudLayerSampler) ||
        !CreatePipelinesAndPerFrameResources())
    {
        return false;
    }

    created = true;
    return true;
}

bool RhiProceduralSkyPass::SetCloudLayer(nvrhi::ITexture *pTexture, nvrhi::ISampler *pSampler)
{
    if (!created || pTexture == nullptr || pSampler == nullptr)
    {
        return false;
    }
    if (cloudLayerReal && cloudLayerTexture == pTexture && cloudLayerSampler == pSampler)
    {
        return true;
    }
    nvrhi::BindingSetHandle nextSets[MAX_FRAMES_IN_FLIGHT];
    for (uint32_t frame = 0; frame < MAX_FRAMES_IN_FLIGHT; frame++)
    {
        const SkySetInputs setInputs{
            cubemapTexture,
            environmentTexture,
            paramsBuffers[frame],
            pTexture,
            pSampler,
            atmoSkyTexture,
            atmoTransTexture,
        };
        nextSets[frame] = CreateSkySet(device, skyLayout, setInputs);
        if (nextSets[frame] == nullptr)
        {
            return false;
        }
    }
    for (uint32_t frame = 0; frame < MAX_FRAMES_IN_FLIGHT; frame++)
    {
        frameContext->Retire(skySets[frame]);
        skySets[frame] = std::move(nextSets[frame]);
    }
    const bool textureChanged = cloudLayerTexture != pTexture;
    cloudLayerTexture = pTexture;
    cloudLayerSampler = pSampler;
    cloudLayerReal = true;
    if (textureChanged)
    {
        Invalidate();
    }
    return true;
}

void RhiProceduralSkyPass::Invalidate()
{
    lastParams = {};
    lastStructuralParams = {};
    lastAtmoKey = {};
    atmoCacheValid = false;
    skyCubeValid = false;
}

template <size_t N>
bool FloatsEqual(const float (&a)[N], const float (&b)[N])
{
    return std::equal(a, a + N, b);
}

bool RhiProceduralSkyPass::IsAtmoDirty(const Params &params, AtmoCacheKey &outKey) const
{
    if (params.skyTint[3] <= 0.5f)
    {
        return false;
    }
    std::memcpy(outKey.faceBasis, params.faceBasis, sizeof(outKey.faceBasis));
    std::memcpy(outKey.sunDirection, params.sunDirection, sizeof(outKey.sunDirection));
    std::memcpy(outKey.skyTint, params.skyTint, sizeof(outKey.skyTint));
    std::memcpy(outKey.sunTint, params.sunTint, sizeof(outKey.sunTint));
    std::memcpy(outKey.moonDirection, params.moonDirection, sizeof(outKey.moonDirection));
    std::memcpy(outKey.moonParams, params.moonParams, sizeof(outKey.moonParams));
    std::memcpy(outKey.atmosphereParams, params.atmosphereParams, sizeof(outKey.atmosphereParams));
    if (!atmoCacheValid)
    {
        return true;
    }
    for (size_t i = 0; i < 18; ++i)
    {
        if (!FloatsEqual(lastAtmoKey.faceBasis[i], outKey.faceBasis[i]))
        {
            return true;
        }
    }
    return !FloatsEqual(lastAtmoKey.sunDirection, outKey.sunDirection) ||
           !FloatsEqual(lastAtmoKey.skyTint, outKey.skyTint) ||
           !FloatsEqual(lastAtmoKey.sunTint, outKey.sunTint) ||
           !FloatsEqual(lastAtmoKey.moonDirection, outKey.moonDirection) ||
           !FloatsEqual(lastAtmoKey.moonParams, outKey.moonParams) ||
           !FloatsEqual(lastAtmoKey.atmosphereParams, outKey.atmosphereParams);
}

namespace
{

bool SkyParamsEqual(const RhiProceduralSkyPass::Params &a, const RhiProceduralSkyPass::Params &b)
{
    for (size_t i = 0; i < 18; ++i)
    {
        if (!FloatsEqual(a.faceBasis[i], b.faceBasis[i]))
        {
            return false;
        }
    }
    const float *const lhs[13] = {
        a.sunDirection, a.skyTint, a.skyParams, a.cloudColor, a.cloudParams,
        a.sunDiscColor, a.sunTint, a.moonDirection, a.moonParams,
        a.atmosphereParams, a.starParams, a.cloudLayer, a.cloudAnchor,
    };
    const float *const rhs[13] = {
        b.sunDirection, b.skyTint, b.skyParams, b.cloudColor, b.cloudParams,
        b.sunDiscColor, b.sunTint, b.moonDirection, b.moonParams,
        b.atmosphereParams, b.starParams, b.cloudLayer, b.cloudAnchor,
    };
    for (size_t i = 0; i < 13; ++i)
    {
        if (!std::equal(lhs[i], lhs[i] + 4, rhs[i]))
        {
            return false;
        }
    }
    return true;
}

struct SkyFaceRangeInputs
{
    bool skyCubeValid = false;
    bool atmoDirty = false;
    bool cloudsUpdated = false;
    bool cloudsEnabled = false;
    bool structuralMatch = false;
    uint32_t cloudFaceOffset = 0;
    uint32_t cloudFaceCount = RhiProceduralSkyPass::CUBEMAP_FACE_COUNT;
};

bool NormalizeSkyParams(RhiProceduralSkyPass::Params &params, bool cloudLayerReal)
{
    if (!cloudLayerReal)
    {
        params.cloudParams[3] = 0.0f;
    }

    const bool cloudsEnabled = params.cloudParams[3] > 0.5f && params.skyParams[1] > 0.0f;
    if (!cloudsEnabled)
    {
        params.cloudColor[3] = 0.0f;
        params.cloudAnchor[0] = 0.0f;
        params.cloudAnchor[1] = 0.0f;
        params.cloudAnchor[2] = 0.0f;
        params.cloudAnchor[3] = 0.0f;
    }
    else if (params.cloudParams[2] == 0.0f)
    {
        params.cloudColor[3] = 0.0f;
    }

    // Rough cubemap reflections do not need 60 Hz star scintillation; 4K raygen reads globalUniform.
    params.starParams[3] = 0.0f;
    return cloudsEnabled;
}

RhiProceduralSkyPass::Params MakeStructuralSkyParams(const RhiProceduralSkyPass::Params &params)
{
    RhiProceduralSkyPass::Params structural = params;
    structural.cloudColor[3] = 0.0f;
    structural.cloudAnchor[0] = 0.0f;
    structural.cloudAnchor[1] = 0.0f;
    structural.cloudAnchor[2] = 0.0f;
    return structural;
}

void ResolveSkyFaceRange(const SkyFaceRangeInputs &in, uint32_t &outOffset, uint32_t &outCount)
{
    const bool canUsePartialFaces =
        in.skyCubeValid && !in.atmoDirty && in.cloudsUpdated && in.cloudsEnabled &&
        in.structuralMatch && in.cloudFaceCount > 0 &&
        in.cloudFaceOffset < RhiProceduralSkyPass::CUBEMAP_FACE_COUNT;
    if (canUsePartialFaces)
    {
        outOffset = in.cloudFaceOffset;
        outCount = std::min(in.cloudFaceCount, RhiProceduralSkyPass::CUBEMAP_FACE_COUNT - in.cloudFaceOffset);
        return;
    }
    outOffset = 0;
    outCount = RhiProceduralSkyPass::CUBEMAP_FACE_COUNT;
}

} // namespace

void RhiProceduralSkyPass::Render(nvrhi::ICommandList *pCommandList,
                                   uint32_t frameIndex,
                                   const Params &inParams,
                                   bool cloudsUpdated,
                                   uint32_t cloudFaceOffset,
                                   uint32_t cloudFaceCount)
{
    lastSkyFaceOffset = 0;
    lastSkyFaceCount = 0;

    if (!created || pCommandList == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    Params params = inParams;
    const bool cloudsEnabled = NormalizeSkyParams(params, cloudLayerReal);

    // No changes since the last dispatch: keep the cached cubemap.
    if (!cloudsUpdated && skyCubeValid && SkyParamsEqual(lastParams, params))
    {
        return;
    }

    const Params structuralParams = MakeStructuralSkyParams(params);
    const bool structuralMatch = skyCubeValid && SkyParamsEqual(structuralParams, lastStructuralParams);

    lastParams = params;
    rhi::writeBuffer(pCommandList, paramsBuffers[frameIndex], &params, sizeof(params));

    AtmoCacheKey atmoKey = {};
    const bool atmoDirty = IsAtmoDirty(params, atmoKey);
    if (atmoDirty)
    {
        lastAtmoKey = atmoKey;
        atmoCacheValid = true;
        ++atmoDispatchCount;

        nvrhi::ComputeState atmoState;
        atmoState.setPipeline(atmoPipeline);
        atmoState.addBindingSet(atmoSets[frameIndex]);
        pCommandList->setComputeState(atmoState);

        const uint32_t atmoGroups = Utils::GetWorkGroupCount(ATMO_CUBEMAP_SIZE, SKY_GROUP_SIZE);
        pCommandList->dispatch(atmoGroups, atmoGroups, CUBEMAP_FACE_COUNT);
    }

    uint32_t faceOffset = 0;
    uint32_t faceCount = CUBEMAP_FACE_COUNT;
    const SkyFaceRangeInputs rangeInputs{
        skyCubeValid, atmoDirty, cloudsUpdated, cloudsEnabled,
        structuralMatch, cloudFaceOffset, cloudFaceCount,
    };
    ResolveSkyFaceRange(rangeInputs, faceOffset, faceCount);

    // Composite clouds + cached atmosphere LUT at 1024x1024 on active faces, then blit mips 1..10.
    {
        nvrhi::ComputeState state;
        state.setPipeline(skyPipeline);
        state.addBindingSet(skySets[frameIndex]);

        pCommandList->setComputeState(state);
        pCommandList->setPushConstants(&faceOffset, sizeof(faceOffset));

        const uint32_t groups = Utils::GetWorkGroupCount(CUBEMAP_SIZE, SKY_GROUP_SIZE);
        pCommandList->dispatch(groups, groups, faceCount);
    }

    rhi::generateCubemapMips(pCommandList, cubemapTexture, CUBEMAP_SIZE, CUBEMAP_MIP_LEVELS,
                             faceOffset, faceCount, nvrhi::ResourceStates::NonPixelShaderResource);
    rhi::generateCubemapMips(pCommandList, environmentTexture, CUBEMAP_SIZE, CUBEMAP_MIP_LEVELS,
                             faceOffset, faceCount, nvrhi::ResourceStates::NonPixelShaderResource);

    lastStructuralParams = structuralParams;
    skyCubeValid = true;
    lastSkyFaceOffset = faceOffset;
    lastSkyFaceCount = faceCount;
    ++skyDispatchCount;
}
