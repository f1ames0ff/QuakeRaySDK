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

#include "RhiCloudsPass.h"

#include "../Utils.h"
#include "RhiFrameContext.h"
#include "RhiPipeline.h"
#include "RhiResources.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace qray
{

namespace
{

constexpr const char *LAYER_SHADER_FILE_NAME = "CmSkyClouds.comp.spv";
constexpr const char *SHADOW_SHADER_FILE_NAME = "CmCloudShadow.comp.spv";
constexpr const char *NOISE_SHADER_FILE_NAME = "CmCloudNoise.comp.spv";
constexpr const char *WEATHER_SHADER_FILE_NAME = "CmCloudWeather.comp.spv";

constexpr uint32_t THREAD_GROUP_SIZE = 16;
constexpr uint32_t NOISE_GROUP_XY = 8;
constexpr uint32_t NOISE_GROUP_Z = 4;

struct CloudNoiseResources
{
    nvrhi::ITexture *shape = nullptr;
    nvrhi::ITexture *detail = nullptr;
    nvrhi::ITexture *weather = nullptr;
    nvrhi::ISampler *sampler = nullptr;
};

struct NoiseBakeConfig
{
    uint32_t texConfig[4];
};

void LogMessage(const RhiCloudsPass::PrintFunction &print, const char *pMessage)
{
    if (print)
    {
        print(pMessage);
    }
}

nvrhi::TextureHandle CreateLayerTexture(nvrhi::IDevice *device, const char *pDebugName,
                                       uint32_t size = RhiCloudsPass::LAYER_CUBEMAP_SIZE)
{
    nvrhi::TextureDesc desc;
    desc.dimension = nvrhi::TextureDimension::TextureCube;
    desc.format = nvrhi::Format::RGBA16_FLOAT;
    desc.width = size;
    desc.height = size;
    desc.arraySize = RhiCloudsPass::LAYER_CUBEMAP_FACE_COUNT;
    desc.mipLevels = 1;
    desc.isUAV = true;
    desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    desc.keepInitialState = true;

    return rhi::createTexture(device, desc, pDebugName);
}

nvrhi::TextureHandle CreateShadowTexture(nvrhi::IDevice *device, const char *pDebugName,
                                        uint32_t size = RhiCloudsPass::SHADOW_VOLUME_SIZE)
{
    nvrhi::TextureDesc desc;
    desc.dimension = nvrhi::TextureDimension::Texture3D;
    desc.format = nvrhi::Format::R16_FLOAT;
    desc.width = size;
    desc.height = size;
    desc.depth = RhiCloudsPass::SHADOW_VOLUME_SLICES;
    desc.mipLevels = 1;
    desc.isUAV = true;
    desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    desc.keepInitialState = true;

    return rhi::createTexture(device, desc, pDebugName);
}

nvrhi::SamplerHandle CreateCloudSampler(nvrhi::IDevice *device, const char *pDebugName)
{
    const nvrhi::SamplerDesc desc = nvrhi::SamplerDesc()
        .setMinFilter(true)
        .setMagFilter(true)
        .setMipFilter(true)
        .setAllAddressModes(nvrhi::SamplerAddressMode::Clamp);

    return rhi::createSampler(device, desc, pDebugName);
}

nvrhi::TextureHandle CreateNoiseTexture(nvrhi::IDevice *device, const char *pDebugName, uint32_t size)
{
    nvrhi::TextureDesc desc;
    desc.dimension = nvrhi::TextureDimension::Texture3D;
    desc.format = nvrhi::Format::RGBA8_UNORM;
    desc.width = size;
    desc.height = size;
    desc.depth = size;
    desc.mipLevels = 1;
    desc.isUAV = true;
    desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    desc.keepInitialState = true;

    return rhi::createTexture(device, desc, pDebugName);
}

nvrhi::TextureHandle CreateWeatherTexture(nvrhi::IDevice *device, const char *pDebugName, uint32_t size)
{
    nvrhi::TextureDesc desc;
    desc.dimension = nvrhi::TextureDimension::Texture2D;
    desc.format = nvrhi::Format::RGBA8_UNORM;
    desc.width = size;
    desc.height = size;
    desc.mipLevels = 1;
    desc.isUAV = true;
    desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    desc.keepInitialState = true;

    return rhi::createTexture(device, desc, pDebugName);
}

nvrhi::SamplerHandle CreateNoiseSampler(nvrhi::IDevice *device, const char *pDebugName)
{
    const nvrhi::SamplerDesc desc = nvrhi::SamplerDesc()
        .setMinFilter(true)
        .setMagFilter(true)
        .setMipFilter(true)
        .setAllAddressModes(nvrhi::SamplerAddressMode::Repeat);

    return rhi::createSampler(device, desc, pDebugName);
}

nvrhi::BindingLayoutHandle CreateLayerBindingLayout(nvrhi::IDevice *device,
                                                    const RhiCloudsPass::PrintFunction &print)
{
    nvrhi::BindingLayoutDesc desc;
    desc.visibility = nvrhi::ShaderType::Compute;
    desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                               .setShaderResourceOffset(0)
                               .setUnorderedAccessViewOffset(0)
                               .setConstantBufferOffset(0)
                               .setSamplerOffset(0));
    desc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(RhiCloudsPass::LAYER_PARAMS_CB_SLOT));
    desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(RhiCloudsPass::LAYER_UAV_SLOT));
    desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(RhiCloudsPass::LAYER_SHADOW_SRV_SLOT));
    desc.addItem(nvrhi::BindingLayoutItem::Sampler(RhiCloudsPass::LAYER_SHADOW_SAMPLER_SLOT));
    desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(RhiCloudsPass::LAYER_SHAPE_NOISE_SRV_SLOT));
    desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(RhiCloudsPass::LAYER_DETAIL_NOISE_SRV_SLOT));
    desc.addItem(nvrhi::BindingLayoutItem::Sampler(RhiCloudsPass::LAYER_NOISE_SAMPLER_SLOT));
    desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(RhiCloudsPass::LAYER_WEATHER_SRV_SLOT));

    nvrhi::BindingLayoutHandle layout = device->createBindingLayout(desc);
    if (layout == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the cloud layer binding layout");
    }
    return layout;
}

nvrhi::BindingLayoutHandle CreateShadowBindingLayout(nvrhi::IDevice *device,
                                                     const RhiCloudsPass::PrintFunction &print)
{
    nvrhi::BindingLayoutDesc desc;
    desc.visibility = nvrhi::ShaderType::Compute;
    desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                               .setShaderResourceOffset(0)
                               .setUnorderedAccessViewOffset(0)
                               .setConstantBufferOffset(0)
                               .setSamplerOffset(0));
    desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(RhiCloudsPass::SHADOW_UAV_SLOT));
    desc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(RhiCloudsPass::SHADOW_PARAMS_CB_SLOT));
    desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(RhiCloudsPass::SHADOW_SHAPE_NOISE_SRV_SLOT));
    desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(RhiCloudsPass::SHADOW_DETAIL_NOISE_SRV_SLOT));
    desc.addItem(nvrhi::BindingLayoutItem::Sampler(RhiCloudsPass::SHADOW_NOISE_SAMPLER_SLOT));
    desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(RhiCloudsPass::SHADOW_WEATHER_SRV_SLOT));

    nvrhi::BindingLayoutHandle layout = device->createBindingLayout(desc);
    if (layout == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the cloud shadow binding layout");
    }
    return layout;
}

nvrhi::ComputePipelineHandle CreateCloudComputePipeline(nvrhi::IDevice *device,
                                                        nvrhi::IShader *cs,
                                                        nvrhi::IBindingLayout *layout,
                                                        const char *pName,
                                                        const char *pWarning,
                                                        const RhiCloudsPass::PrintFunction &print)
{
    nvrhi::ComputePipelineDesc desc;
    desc.CS = cs;
    desc.bindingLayouts.push_back(layout);

    nvrhi::ComputePipelineHandle pipeline = rhi::createComputePipeline(device, desc, pName);
    if (pipeline == nullptr)
    {
        LogMessage(print, pWarning);
    }
    return pipeline;
}

nvrhi::BindingSetHandle CreateNoiseBakeSet(nvrhi::IDevice *device,
                                            nvrhi::IBindingLayout *pLayout,
                                            nvrhi::ITexture *pOutTex,
                                            nvrhi::IBuffer *pParamsBuffer,
                                            nvrhi::TextureDimension dimension)
{
    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
        RhiCloudsPass::NOISE_UAV_SLOT, pOutTex, nvrhi::Format::RGBA8_UNORM,
        nvrhi::TextureSubresourceSet(), dimension));
    setDesc.addItem(nvrhi::BindingSetItem::ConstantBuffer(
        RhiCloudsPass::NOISE_PARAMS_CB_SLOT, pParamsBuffer));

    return device->createBindingSet(setDesc, pLayout);
}

nvrhi::BindingSetHandle CreateLayerSet(nvrhi::IDevice *device,
                                       nvrhi::IBindingLayout *pLayout,
                                       nvrhi::ITexture *pLayer,
                                       nvrhi::IBuffer *pParamsBuffer,
                                       nvrhi::ITexture *pShadow,
                                       nvrhi::ISampler *pShadowSampler,
                                       const CloudNoiseResources &noise)
{
    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
        RhiCloudsPass::LAYER_UAV_SLOT, pLayer, nvrhi::Format::RGBA16_FLOAT,
        nvrhi::TextureSubresourceSet(0, 1, 0, RhiCloudsPass::LAYER_CUBEMAP_FACE_COUNT),
        nvrhi::TextureDimension::Texture2DArray));
    setDesc.addItem(nvrhi::BindingSetItem::ConstantBuffer(
        RhiCloudsPass::LAYER_PARAMS_CB_SLOT, pParamsBuffer));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
        RhiCloudsPass::LAYER_SHADOW_SRV_SLOT, pShadow));
    setDesc.addItem(nvrhi::BindingSetItem::Sampler(
        RhiCloudsPass::LAYER_SHADOW_SAMPLER_SLOT, pShadowSampler));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
        RhiCloudsPass::LAYER_SHAPE_NOISE_SRV_SLOT, noise.shape));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
        RhiCloudsPass::LAYER_DETAIL_NOISE_SRV_SLOT, noise.detail));
    setDesc.addItem(nvrhi::BindingSetItem::Sampler(
        RhiCloudsPass::LAYER_NOISE_SAMPLER_SLOT, noise.sampler));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
        RhiCloudsPass::LAYER_WEATHER_SRV_SLOT, noise.weather));

    return device->createBindingSet(setDesc, pLayout);
}

nvrhi::BindingSetHandle CreateShadowSet(nvrhi::IDevice *device,
                                        nvrhi::IBindingLayout *pLayout,
                                        nvrhi::ITexture *pShadow,
                                        nvrhi::IBuffer *pParamsBuffer,
                                        const CloudNoiseResources &noise)
{
    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
        RhiCloudsPass::SHADOW_UAV_SLOT, pShadow, nvrhi::Format::R16_FLOAT,
        nvrhi::TextureSubresourceSet(), nvrhi::TextureDimension::Texture3D));
    setDesc.addItem(nvrhi::BindingSetItem::ConstantBuffer(
        RhiCloudsPass::SHADOW_PARAMS_CB_SLOT, pParamsBuffer));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
        RhiCloudsPass::SHADOW_SHAPE_NOISE_SRV_SLOT, noise.shape));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
        RhiCloudsPass::SHADOW_DETAIL_NOISE_SRV_SLOT, noise.detail));
    setDesc.addItem(nvrhi::BindingSetItem::Sampler(
        RhiCloudsPass::SHADOW_NOISE_SAMPLER_SLOT, noise.sampler));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
        RhiCloudsPass::SHADOW_WEATHER_SRV_SLOT, noise.weather));

    return device->createBindingSet(setDesc, pLayout);
}

}

RhiCloudsPass::RhiCloudsPass() = default;

RhiCloudsPass::~RhiCloudsPass() = default;

bool RhiCloudsPass::Create(nvrhi::IDevice *pDevice,
                           rhi::RhiFrameContext *pFrameContext,
                           const char *pShaderFolderPath,
                           PrintFunction pfnPrint)
{
    if (created)
    {
        return true;
    }

    if (pDevice == nullptr || pShaderFolderPath == nullptr || pShaderFolderPath[0] == '\0')
    {
        return false;
    }

    if (pFrameContext == nullptr || !pFrameContext->IsCreated())
    {
        return false;
    }

    device = pDevice;
    frameContext = pFrameContext;
    print = std::move(pfnPrint);
    shaderFolderPath = pShaderFolderPath;

    layerShader = rhi::loadShader(device, shaderFolderPath + LAYER_SHADER_FILE_NAME,
                                  nvrhi::ShaderType::Compute, LAYER_SHADER_FILE_NAME);
    if (layerShader == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to load the cloud layer shader");
        return false;
    }

    shadowShader = rhi::loadShader(device, shaderFolderPath + SHADOW_SHADER_FILE_NAME,
                                   nvrhi::ShaderType::Compute, SHADOW_SHADER_FILE_NAME);
    if (shadowShader == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to load the cloud shadow shader");
        return false;
    }

    layerLayout = CreateLayerBindingLayout(device, print);
    shadowLayout = CreateShadowBindingLayout(device, print);
    if (layerLayout == nullptr || shadowLayout == nullptr)
    {
        return false;
    }

    layerSampler = CreateCloudSampler(device, "RhiCloudsPass layer sampler (linear, clamp)");
    shadowSampler = CreateCloudSampler(device, "RhiCloudsPass shadow sampler (linear, clamp)");
    noiseSampler = CreateNoiseSampler(device, "RhiCloudsPass noise sampler (linear, repeat)");
    if (layerSampler == nullptr || shadowSampler == nullptr || noiseSampler == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the cloud samplers");
        return false;
    }

    layerPipeline = CreateCloudComputePipeline(device, layerShader, layerLayout,
                                               "RhiCloudsPass layer compute",
                                               "Warning: RHI: failed to create the cloud layer pipeline",
                                               print);
    shadowPipeline = CreateCloudComputePipeline(device, shadowShader, shadowLayout,
                                                "RhiCloudsPass shadow compute",
                                                "Warning: RHI: failed to create the cloud shadow pipeline",
                                                print);
    if (layerPipeline == nullptr || shadowPipeline == nullptr)
    {
        return false;
    }

    resourcesAllocated = false;
    created = true;

    return true;
}

void RhiCloudsPass::SetOnResourcesAllocated(std::function<void()> callback)
{
    onResourcesAllocated = std::move(callback);
}

bool RhiCloudsPass::EnsureResourcesAllocated(uint32_t requestedQuality)
{
    if (!created)
    {
        return false;
    }
    if (resourcesAllocated)
    {
        return SetQuality(requestedQuality);
    }

    constexpr uint32_t layerSizes[QR_SKY_CLOUDS_MAX_QUALITY + 1] = { 384, 512, 1024, 2048 };
    constexpr uint32_t shadowSizes[QR_SKY_CLOUDS_MAX_QUALITY + 1] = { 512, 1024, 1024, 2048 };
    const uint32_t clampedQuality = std::min(requestedQuality, uint32_t(QR_SKY_CLOUDS_MAX_QUALITY));

    layerTexture = CreateLayerTexture(device, "RhiCloudsPass layer cubemap", layerSizes[clampedQuality]);
    shadowTexture = CreateShadowTexture(device, "RhiCloudsPass shadow volume", shadowSizes[clampedQuality]);
    if (layerTexture == nullptr || shadowTexture == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the cloud images");
        layerTexture = nullptr;
        shadowTexture = nullptr;
        return false;
    }

    if (!BakeNoiseTextures() || !CreateSlotResources())
    {
        for (uint32_t frame = 0; frame < MAX_FRAMES_IN_FLIGHT; frame++)
        {
            layerSets[frame] = nullptr;
            shadowSets[frame] = nullptr;
            layerParamsBuffers[frame] = nullptr;
            shadowParamsBuffers[frame] = nullptr;
        }
        shapeNoiseTexture = nullptr;
        detailNoiseTexture = nullptr;
        weatherMapTexture = nullptr;
        layerTexture = nullptr;
        shadowTexture = nullptr;
        return false;
    }

    quality = clampedQuality;
    layerValid = false;
    shadowValid = false;
    pendingLayerPhases = 0;
    lastUpdatedFaceOffset = 0;
    lastUpdatedFaceCount = 0;
    resourcesAllocated = true;

    if (onResourcesAllocated)
    {
        onResourcesAllocated();
    }
    return true;
}

bool RhiCloudsPass::CreateSlotResources()
{
    const CloudNoiseResources noiseResources = {
        shapeNoiseTexture.Get(), detailNoiseTexture.Get(), weatherMapTexture.Get(), noiseSampler.Get()
    };

    for (uint32_t frameIndex = 0; frameIndex < MAX_FRAMES_IN_FLIGHT; frameIndex++)
    {
        nvrhi::BufferDesc layerBufDesc;
        layerBufDesc.byteSize = sizeof(LayerParams);
        layerBufDesc.isConstantBuffer = true;
        layerBufDesc.initialState = nvrhi::ResourceStates::CopyDest;
        layerBufDesc.keepInitialState = true;
        layerParamsBuffers[frameIndex] = rhi::createBuffer(device, layerBufDesc, "RhiCloudsPass layer params");

        nvrhi::BufferDesc shadowBufDesc;
        shadowBufDesc.byteSize = sizeof(ShadowParams);
        shadowBufDesc.isConstantBuffer = true;
        shadowBufDesc.initialState = nvrhi::ResourceStates::CopyDest;
        shadowBufDesc.keepInitialState = true;
        shadowParamsBuffers[frameIndex] = rhi::createBuffer(device, shadowBufDesc, "RhiCloudsPass shadow params");

        if (layerParamsBuffers[frameIndex] == nullptr || shadowParamsBuffers[frameIndex] == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the cloud params buffers");
            return false;
        }

        layerSets[frameIndex] = CreateLayerSet(device, layerLayout, layerTexture,
                                               layerParamsBuffers[frameIndex], shadowTexture, shadowSampler,
                                               noiseResources);
        shadowSets[frameIndex] = CreateShadowSet(device, shadowLayout, shadowTexture,
                                                 shadowParamsBuffers[frameIndex], noiseResources);
        if (layerSets[frameIndex] == nullptr || shadowSets[frameIndex] == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the cloud binding sets");
            return false;
        }
    }
    return true;
}

namespace
{

void RecordNoiseBakeDispatch(nvrhi::ICommandList *cmd,
                             nvrhi::IComputePipeline *pipeline,
                             nvrhi::IBindingSet *bindingSet,
                             nvrhi::ITexture *target,
                             uint32_t size,
                             uint32_t zSize)
{
    nvrhi::ComputeState state;
    state.pipeline = pipeline;
    state.addBindingSet(bindingSet);
    cmd->setComputeState(state);
    const uint32_t gx = Utils::GetWorkGroupCount(size, 8u);
    const uint32_t gz = zSize > 1u ? Utils::GetWorkGroupCount(zSize, 4u) : 1u;
    cmd->dispatch(gx, gx, gz);
    cmd->setTextureState(target, nvrhi::AllSubresources, nvrhi::ResourceStates::NonPixelShaderResource);
}

struct NoiseComputeResources
{
    nvrhi::BindingLayoutHandle layout;
    nvrhi::ComputePipelineHandle noisePipeline;
    nvrhi::ComputePipelineHandle weatherPipeline;
};

bool CreateNoiseComputeResources(nvrhi::IDevice *device,
                                 const std::string &shaderFolder,
                                 const char *noiseFile,
                                 const char *weatherFile,
                                 NoiseComputeResources &out)
{
    auto noiseShader = rhi::loadShader(device, shaderFolder + noiseFile, nvrhi::ShaderType::Compute, noiseFile);
    auto weatherShader = rhi::loadShader(device, shaderFolder + weatherFile, nvrhi::ShaderType::Compute, weatherFile);
    if (noiseShader == nullptr || weatherShader == nullptr)
    {
        return false;
    }

    nvrhi::BindingLayoutDesc layoutDesc;
    layoutDesc.visibility = nvrhi::ShaderType::Compute;
    layoutDesc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                     .setShaderResourceOffset(0)
                                     .setUnorderedAccessViewOffset(0)
                                     .setConstantBufferOffset(0)
                                     .setSamplerOffset(0));
    layoutDesc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(0));
    layoutDesc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(1));
    out.layout = device->createBindingLayout(layoutDesc);
    if (out.layout == nullptr)
    {
        return false;
    }

    nvrhi::ComputePipelineDesc pipeDesc;
    pipeDesc.CS = noiseShader;
    pipeDesc.bindingLayouts.push_back(out.layout);
    out.noisePipeline = rhi::createComputePipeline(device, pipeDesc, "RhiCloudsPass noise bake compute");
    pipeDesc.CS = weatherShader;
    out.weatherPipeline = rhi::createComputePipeline(device, pipeDesc, "RhiCloudsPass weather bake compute");
    return out.noisePipeline != nullptr && out.weatherPipeline != nullptr;
}

} // namespace

bool RhiCloudsPass::BakeNoiseTextures()
{
    shapeNoiseTexture = CreateNoiseTexture(device, "RhiCloudsPass shape noise (RGBA8 128^3)", SHAPE_NOISE_SIZE);
    detailNoiseTexture = CreateNoiseTexture(device, "RhiCloudsPass detail noise (RGBA8 64^3)", DETAIL_NOISE_SIZE);
    weatherMapTexture = CreateWeatherTexture(device, "RhiCloudsPass weather map (RGBA8 512^2)", WEATHER_MAP_SIZE);
    if (noiseSampler == nullptr)
    {
        noiseSampler = CreateNoiseSampler(device, "RhiCloudsPass noise sampler (linear, repeat)");
    }
    if (shapeNoiseTexture == nullptr || detailNoiseTexture == nullptr ||
        weatherMapTexture == nullptr || noiseSampler == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the cloud noise resources");
        return false;
    }

    NoiseComputeResources compute;
    if (!CreateNoiseComputeResources(device, shaderFolderPath, NOISE_SHADER_FILE_NAME, WEATHER_SHADER_FILE_NAME, compute))
    {
        LogMessage(print, "Warning: RHI: failed to create the cloud noise or weather bake pipeline");
        return false;
    }

    nvrhi::BufferDesc cbDesc;
    cbDesc.byteSize = sizeof(NoiseBakeConfig);
    cbDesc.isConstantBuffer = true;
    cbDesc.initialState = nvrhi::ResourceStates::CopyDest;
    cbDesc.keepInitialState = true;

    struct NoiseBakeJob
    {
        nvrhi::ITexture *texture;
        nvrhi::ComputePipelineHandle pipeline;
        nvrhi::TextureDimension dimension;
        NoiseBakeConfig cfg;
        uint32_t zSize;
        const char *cbName;
        nvrhi::BufferHandle cb;
        nvrhi::BindingSetHandle set;
    };
    NoiseBakeJob jobs[3] = {
        { shapeNoiseTexture.Get(), compute.noisePipeline, nvrhi::TextureDimension::Texture3D,
          { { SHAPE_NOISE_SIZE, 0u, 1337u, 0u } }, SHAPE_NOISE_SIZE, "RhiCloudsPass shape noise params", {}, {} },
        { detailNoiseTexture.Get(), compute.noisePipeline, nvrhi::TextureDimension::Texture3D,
          { { DETAIL_NOISE_SIZE, 1u, 2741u, 0u } }, DETAIL_NOISE_SIZE, "RhiCloudsPass detail noise params", {}, {} },
        { weatherMapTexture.Get(), compute.weatherPipeline, nvrhi::TextureDimension::Texture2D,
          { { WEATHER_MAP_SIZE, 0u, 4099u, 0u } }, 1u, "RhiCloudsPass weather map params", {}, {} },
    };

    auto cmd = device->createCommandList();
    if (cmd == nullptr)
    {
        return false;
    }
    for (NoiseBakeJob &job : jobs)
    {
        job.cb = rhi::createBuffer(device, cbDesc, job.cbName);
        job.set = job.cb != nullptr ? CreateNoiseBakeSet(device, compute.layout, job.texture, job.cb, job.dimension) : nullptr;
        if (job.set == nullptr)
        {
            return false;
        }
    }

    cmd->open();
    for (const NoiseBakeJob &job : jobs)
    {
        rhi::writeBuffer(cmd, job.cb, &job.cfg, sizeof(job.cfg));
        RecordNoiseBakeDispatch(cmd, job.pipeline, job.set, job.texture, job.cfg.texConfig[0], job.zSize);
    }
    cmd->close();

    device->executeCommandList(cmd, nvrhi::CommandQueue::Graphics);
    device->waitForIdle();
    noiseBakeCount = 1u;
    return true;
}

bool RhiCloudsPass::SetQuality(uint32_t requestedQuality)
{
    requestedQuality = std::min(requestedQuality, uint32_t(QR_SKY_CLOUDS_MAX_QUALITY));
    if (quality == requestedQuality)
    {
        return true;
    }

    constexpr uint32_t layerSizes[QR_SKY_CLOUDS_MAX_QUALITY + 1] = { 384, 512, 1024, 2048 };
    constexpr uint32_t shadowSizes[QR_SKY_CLOUDS_MAX_QUALITY + 1] = { 512, 1024, 1024, 2048 };
    auto nextLayer = CreateLayerTexture(device, "RhiCloudsPass layer cubemap", layerSizes[requestedQuality]);
    auto nextShadow = CreateShadowTexture(device, "RhiCloudsPass shadow volume", shadowSizes[requestedQuality]);
    if (nextLayer == nullptr || nextShadow == nullptr)
    {
        return false;
    }

    nvrhi::BindingSetHandle nextLayerSets[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BindingSetHandle nextShadowSets[MAX_FRAMES_IN_FLIGHT];
    const CloudNoiseResources noiseResources = {
        shapeNoiseTexture.Get(), detailNoiseTexture.Get(), weatherMapTexture.Get(), noiseSampler.Get()
    };
    for (uint32_t frame = 0; frame < MAX_FRAMES_IN_FLIGHT; frame++)
    {
        nextLayerSets[frame] = CreateLayerSet(device, layerLayout, nextLayer,
                                              layerParamsBuffers[frame], nextShadow, shadowSampler,
                                              noiseResources);
        nextShadowSets[frame] = CreateShadowSet(device, shadowLayout, nextShadow,
                                                shadowParamsBuffers[frame], noiseResources);
        if (nextLayerSets[frame] == nullptr || nextShadowSets[frame] == nullptr)
        {
            return false;
        }
    }

    for (uint32_t frame = 0; frame < MAX_FRAMES_IN_FLIGHT; frame++)
    {
        frameContext->Retire(layerSets[frame]);
        frameContext->Retire(shadowSets[frame]);
        layerSets[frame] = std::move(nextLayerSets[frame]);
        shadowSets[frame] = std::move(nextShadowSets[frame]);
    }
    frameContext->Retire(layerTexture);
    frameContext->Retire(shadowTexture);
    layerTexture = std::move(nextLayer);
    shadowTexture = std::move(nextShadow);
    quality = requestedQuality;
    layerValid = false;
    shadowValid = false;
    pendingLayerPhases = 0;
    lastUpdatedFaceOffset = 0;
    lastUpdatedFaceCount = 0;
    if (onResourcesAllocated)
    {
        onResourcesAllocated();
    }
    return true;
}

uint32_t RhiCloudsPass::GetViewSteps(uint32_t quality)
{
    constexpr uint32_t steps[QR_SKY_CLOUDS_MAX_QUALITY + 1] = { 28, 36, 40, 52 };
    return steps[std::min(quality, uint32_t(QR_SKY_CLOUDS_MAX_QUALITY))];
}

float RhiCloudsPass::GetWindSpeed(float setting, float altitude)
{
    constexpr float kReferenceAltitude = 35.0f;
    return setting * altitude / kReferenceAltitude;
}

std::array<float, 4> RhiCloudsPass::MakeShadowPlacement(const LayerParams &params)
{
    return MakeShadowPlacement(params, ShadowParams{});
}

std::array<float, 4> RhiCloudsPass::MakeShadowPlacement(const LayerParams &params,
                                                        const ShadowParams &shadowParams)
{
    const float refScale = std::max(params.cloudLayer[0], params.cloudLayer[1] * 0.75f);
    const float extent = std::max(refScale * SHADOW_VOLUME_EXTENT_PER_ALTITUDE, 0.025f);
    bool enabled = false;
    if (shadowParams.cloudMarch[2] < -0.5f)
    {
        enabled = false;
    }
    else if (shadowParams.cloudMarch[2] > 0.5f)
    {
        const float dirLenSq = shadowParams.sunDirection[0] * shadowParams.sunDirection[0] +
                               shadowParams.sunDirection[1] * shadowParams.sunDirection[1] +
                               shadowParams.sunDirection[2] * shadowParams.sunDirection[2];
        enabled = dirLenSq > 1.0e-8f && shadowParams.sunDirection[2] > -0.04f;
    }
    else
    {
        enabled = params.sunDirection[3] > 0.5f && params.sunDirection[2] > 0.01f;
    }
    return { enabled ? 1.0f : 0.0f, params.cloudAnchor[0] - extent * 0.5f,
             params.cloudAnchor[1] - extent * 0.5f, extent };
}

namespace
{
struct CloudLayerUpdate
{
    bool dirty = false;
    bool skyJump = false;
    bool motionChanged = false;
};

constexpr uint32_t SKY_CUBEMAP_FACE_COUNT = 5u;

uint32_t ShadowWidthForQuality(uint32_t requestedQuality)
{
    constexpr uint32_t shadowSizes[QR_SKY_CLOUDS_MAX_QUALITY + 1] = { 512, 1024, 1024, 2048 };
    return shadowSizes[std::min(requestedQuality, uint32_t(QR_SKY_CLOUDS_MAX_QUALITY))];
}

template <size_t N>
bool FloatArrayEqual(const float (&a)[N], const float (&b)[N])
{
    return std::equal(std::begin(a), std::end(a), std::begin(b));
}

bool ShadowParamsEqual(const RhiCloudsPass::ShadowParams &a, const RhiCloudsPass::ShadowParams &b)
{
    return FloatArrayEqual(a.sunDirection, b.sunDirection) &&
           FloatArrayEqual(a.cloudLayer, b.cloudLayer) &&
           FloatArrayEqual(a.cloudMarch, b.cloudMarch) &&
           FloatArrayEqual(a.mapProjection, b.mapProjection) &&
           FloatArrayEqual(a.cloudShape, b.cloudShape);
}

bool SkyLightingParamsEqual(const RhiCloudsPass::LayerParams &a, const RhiCloudsPass::LayerParams &b)
{
    return FloatArrayEqual(a.sunDirection, b.sunDirection) &&
           FloatArrayEqual(a.skyColor, b.skyColor) &&
           FloatArrayEqual(a.skyParams, b.skyParams) &&
           FloatArrayEqual(a.cloudColor, b.cloudColor) &&
           FloatArrayEqual(a.cloudParams, b.cloudParams) &&
           FloatArrayEqual(a.sunDiscColor, b.sunDiscColor) &&
           FloatArrayEqual(a.sunTint, b.sunTint) &&
           FloatArrayEqual(a.atmosphereParams, b.atmosphereParams) &&
           FloatArrayEqual(a.moonDirection, b.moonDirection) &&
           FloatArrayEqual(a.moonParams, b.moonParams);
}

bool LayerParamsEqual(const RhiCloudsPass::LayerParams &a, const RhiCloudsPass::LayerParams &b)
{
    for (size_t i = 0; i < std::size(a.faceBasis); i++)
    {
        if (!FloatArrayEqual(a.faceBasis[i], b.faceBasis[i]))
        {
            return false;
        }
    }
    return SkyLightingParamsEqual(a, b) &&
           FloatArrayEqual(a.cloudLayer, b.cloudLayer) &&
           FloatArrayEqual(a.cloudShape, b.cloudShape) &&
           FloatArrayEqual(a.cloudMarch, b.cloudMarch) &&
           FloatArrayEqual(a.cloudAnchor, b.cloudAnchor) &&
           FloatArrayEqual(a.cloudShadowPlacement, b.cloudShadowPlacement);
}

struct ShadowUpdateState
{
    bool needsUpdate = false;
    bool structural = false;
};

ShadowUpdateState AnalyzeShadowUpdate(const RhiCloudsPass::ShadowParams &shadow,
                                      const RhiCloudsPass::ShadowParams &lastShadowParams,
                                      const std::array<float, 4> &placement,
                                      uint32_t shadowWidth,
                                      bool shadowValid)
{
    if (placement[0] <= 0.5f)
    {
        return {};
    }

    RhiCloudsPass::ShadowParams shadowStructural = shadow;
    RhiCloudsPass::ShadowParams lastShadowStructural = lastShadowParams;
    shadowStructural.cloudMarch[0] = lastShadowStructural.cloudMarch[0] = 0.0f;
    shadowStructural.mapProjection[0] = lastShadowStructural.mapProjection[0] = 0.0f;
    shadowStructural.mapProjection[1] = lastShadowStructural.mapProjection[1] = 0.0f;

    const float shadowTexelWorld = std::max(placement[3] / float(shadowWidth), 0.001f);
    const float anchorRebuildThreshold = 0.75f * shadowTexelWorld;
    // Soft cloud shadow maps vary over many meters; avoid rebuilding 2048x2048 every frame from
    // continuous wind drift alone when frame times exceed 20 ms.
    const float windRebuildThreshold = 2.5f * shadowTexelWorld;
    // Wind displaces coordinates in world space by time * speed * (0.75, 0.30).
    const float windDrift = std::abs(shadow.cloudMarch[0] - lastShadowParams.cloudMarch[0]) *
                            std::abs(shadow.cloudMarch[1]) * 0.8078f;
    const float anchorDrift = std::max(std::abs(shadow.mapProjection[0] - lastShadowParams.mapProjection[0]),
                                       std::abs(shadow.mapProjection[1] - lastShadowParams.mapProjection[1]));
    const bool structural = !shadowValid || !ShadowParamsEqual(shadowStructural, lastShadowStructural);
    const bool drift = windDrift >= windRebuildThreshold || anchorDrift >= anchorRebuildThreshold;
    return { structural || drift, structural };
}

CloudLayerUpdate AnalyzeCloudLayerUpdate(const RhiCloudsPass::LayerParams &layer,
                                         const RhiCloudsPass::LayerParams &lastLayerParams,
                                         uint32_t layerWidth,
                                         bool layerValid)
{
    RhiCloudsPass::LayerParams structuralLayer = layer;
    RhiCloudsPass::LayerParams structuralLast = lastLayerParams;
    structuralLayer.cloudColor[3] = structuralLast.cloudColor[3] = 0.0f;
    structuralLayer.atmosphereParams[3] = structuralLast.atmosphereParams[3] = 0.0f;
    structuralLayer.cloudMarch[1] = structuralLast.cloudMarch[1] = 0.0f;
    structuralLayer.cloudAnchor[0] = structuralLast.cloudAnchor[0] = 0.0f;
    structuralLayer.cloudAnchor[1] = structuralLast.cloudAnchor[1] = 0.0f;
    structuralLayer.cloudAnchor[2] = structuralLast.cloudAnchor[2] = 0.0f;
    std::fill(std::begin(structuralLayer.cloudShadowPlacement), std::end(structuralLayer.cloudShadowPlacement), 0.0f);
    std::fill(std::begin(structuralLast.cloudShadowPlacement), std::end(structuralLast.cloudShadowPlacement), 0.0f);

    const float refScale = std::max(std::max(layer.cloudLayer[0], layer.cloudLayer[1] * 0.75f), 0.025f);
    const float layerHalfTexel = std::max(
        refScale * 0.5f * (3.14159265358979323846f * 0.5f) / float(layerWidth),
        0.025f);
    const float dtSec = std::abs(layer.cloudColor[3] - lastLayerParams.cloudColor[3]);
    const float windJump = dtSec * std::abs(layer.cloudParams[2]) * 0.8078f;
    const float windJumpThreshold = std::max(refScale * 0.04f, layerHalfTexel * 24.0f);
    const bool layerJump =
        dtSec > 0.5f ||
        windJump > windJumpThreshold ||
        std::abs(layer.cloudAnchor[0] - lastLayerParams.cloudAnchor[0]) > layerHalfTexel ||
        std::abs(layer.cloudAnchor[1] - lastLayerParams.cloudAnchor[1]) > layerHalfTexel ||
        std::abs(layer.cloudAnchor[2] - lastLayerParams.cloudAnchor[2]) > layerHalfTexel;

    CloudLayerUpdate update;
    update.dirty = !layerValid || !LayerParamsEqual(structuralLayer, structuralLast);
    update.skyJump = !update.dirty && layerJump;
    update.motionChanged =
        layer.cloudColor[3] != lastLayerParams.cloudColor[3] ||
        layer.cloudAnchor[0] != lastLayerParams.cloudAnchor[0] ||
        layer.cloudAnchor[1] != lastLayerParams.cloudAnchor[1] ||
        layer.cloudAnchor[2] != lastLayerParams.cloudAnchor[2];
    return update;
}

void SelectCloudLayerFaces(bool rebuildDirty,
                           bool rebuildSkyFaces,
                           uint32_t &nextLayerFacePhase,
                           uint32_t &faceOffset,
                           uint32_t &faceCount)
{
    if (rebuildDirty)
    {
        nextLayerFacePhase = 0u;
        faceOffset = 0u;
        faceCount = RhiCloudsPass::LAYER_CUBEMAP_FACE_COUNT;
        return;
    }

    if (rebuildSkyFaces)
    {
        nextLayerFacePhase = 0u;
        faceOffset = 0u;
        faceCount = SKY_CUBEMAP_FACE_COUNT;
        return;
    }

    // Face 5 looks straight down (-Z nadir) where dir.z < 0 for every texel, so once written on a
    // dirty build its transparent pixels never change. Balance the five upper/side faces across
    // three phases: {+X,-X}, {+Y,-Y}, {+Z zenith}.
    static constexpr uint32_t phaseOffsets[3] = { 0u, 2u, 4u };
    static constexpr uint32_t phaseCounts[3] = { 2u, 2u, 1u };
    faceOffset = phaseOffsets[nextLayerFacePhase];
    faceCount = phaseCounts[nextLayerFacePhase];
    nextLayerFacePhase = (nextLayerFacePhase + 1u) % 3u;
}

void AdvanceLayerFaceSchedule(bool rebuildDirty,
                              bool rebuildSkyFaces,
                              bool motionChanged,
                              uint32_t &nextLayerFacePhase,
                              uint32_t &pendingLayerPhases,
                              uint32_t &faceOffset,
                              uint32_t &faceCount)
{
    SelectCloudLayerFaces(rebuildDirty, rebuildSkyFaces,
                          nextLayerFacePhase, faceOffset, faceCount);
    if (rebuildDirty || rebuildSkyFaces)
    {
        pendingLayerPhases = 0u;
    }
    else if (motionChanged)
    {
        pendingLayerPhases = 2u;
    }
    else if (pendingLayerPhases > 0u)
    {
        --pendingLayerPhases;
    }
}

void PrepareCloudInputs(const RhiCloudsPass::LayerParams &params,
                        const RhiCloudsPass::ShadowParams &shadowParams,
                        uint32_t shadowWidth,
                        RhiCloudsPass::LayerParams &outLayer,
                        RhiCloudsPass::ShadowParams &outShadow,
                        std::array<float, 4> &outPlacement)
{
    outPlacement = RhiCloudsPass::MakeShadowPlacement(params, shadowParams);
    outShadow = shadowParams;
    outShadow.mapProjection[0] = outPlacement[1];
    outShadow.mapProjection[1] = outPlacement[2];
    outShadow.mapProjection[2] = outPlacement[3];
    outShadow.mapProjection[3] = float(shadowWidth);
    outShadow.cloudMarch[3] = params.cloudAnchor[2] + params.cloudLayer[0];

    outLayer = params;
    if (outLayer.cloudParams[2] == 0.0f)
    {
        outLayer.cloudColor[3] = 0.0f;
        outShadow.cloudMarch[0] = 0.0f;
    }
}

std::array<float, 4> ComputeActiveShadowPlacement(const std::array<float, 4> &placement,
                                                  bool shadowNeedsUpdate,
                                                  bool shadowValid,
                                                  const float (&renderedShadowPlacement)[4])
{
    if (placement[0] > 0.5f && shadowValid && !shadowNeedsUpdate)
    {
        return {
            renderedShadowPlacement[0],
            renderedShadowPlacement[1],
            renderedShadowPlacement[2],
            renderedShadowPlacement[3],
        };
    }
    return placement;
}

bool ShadowMatchesLayerSun(const RhiCloudsPass::LayerParams &layer,
                           const RhiCloudsPass::ShadowParams &shadow,
                           const float (&placement)[4])
{
    if (placement[0] <= 0.5f || layer.sunDirection[3] <= 0.5f || layer.sunDirection[2] <= 0.01f)
    {
        return false;
    }
    const float dotProd = layer.sunDirection[0] * shadow.sunDirection[0] +
                          layer.sunDirection[1] * shadow.sunDirection[1] +
                          layer.sunDirection[2] * shadow.sunDirection[2];
    const float shadowLenSq = shadow.sunDirection[0] * shadow.sunDirection[0] +
                              shadow.sunDirection[1] * shadow.sunDirection[1] +
                              shadow.sunDirection[2] * shadow.sunDirection[2];
    const float layerLenSq = layer.sunDirection[0] * layer.sunDirection[0] +
                             layer.sunDirection[1] * layer.sunDirection[1] +
                             layer.sunDirection[2] * layer.sunDirection[2];
    return dotProd > 0.0f && (dotProd * dotProd) > 0.998f * shadowLenSq * layerLenSq;
}

bool ShouldSkipCloudLayerRender(bool layerValid,
                                const CloudLayerUpdate &layerUpdate,
                                bool shadowNeedsUpdate,
                                uint32_t pendingLayerPhases)
{
    return layerValid && !layerUpdate.dirty && !layerUpdate.skyJump &&
           !layerUpdate.motionChanged && !shadowNeedsUpdate && pendingLayerPhases == 0u;
}
} // namespace

std::array<float, 4> RhiCloudsPass::ResolveShadowPlacement(const LayerParams &params,
                                                           const ShadowParams &shadowParams,
                                                           uint32_t requestedQuality) const
{
    if (!created || params.cloudParams[3] <= 0.5f || params.skyParams[1] <= 0.0f)
    {
        return {};
    }

    const uint32_t clampedQuality = std::min(requestedQuality, uint32_t(QR_SKY_CLOUDS_MAX_QUALITY));
    const uint32_t shadowWidth = ShadowWidthForQuality(clampedQuality);
    std::array<float, 4> placement{};
    ShadowParams shadow{};
    LayerParams layer{};
    PrepareCloudInputs(params, shadowParams, shadowWidth, layer, shadow, placement);

    const bool effectiveShadowValid = shadowValid && quality == clampedQuality;
    const ShadowUpdateState shadowUpdate =
        AnalyzeShadowUpdate(shadow, lastShadowParams, placement, shadowWidth, effectiveShadowValid);
    return ComputeActiveShadowPlacement(placement, shadowUpdate.needsUpdate, effectiveShadowValid,
                                        renderedShadowPlacement);
}

bool RhiCloudsPass::Render(nvrhi::ICommandList *pCommandList,
                           uint32_t frameIndex,
                           const LayerParams &params,
                           const ShadowParams &shadowParams,
                           uint32_t requestedQuality)
{
    lastUpdatedFaceOffset = 0;
    lastUpdatedFaceCount = 0;

    if (!created || pCommandList == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return false;
    }

    if (params.cloudParams[3] <= 0.5f || params.skyParams[1] <= 0.0f)
    {
        shadowPlacement[0] = 0.0f;
        return false;
    }
    if (!EnsureResourcesAllocated(requestedQuality))
    {
        return false;
    }

    const uint32_t shadowWidth = std::max(shadowTexture->getDesc().width, 1u);
    std::array<float, 4> placement{};
    ShadowParams shadow{};
    LayerParams layer{};
    PrepareCloudInputs(params, shadowParams, shadowWidth, layer, shadow, placement);

    const ShadowUpdateState shadowUpdate =
        AnalyzeShadowUpdate(shadow, lastShadowParams, placement, shadowWidth, shadowValid);
    const auto activePlacement =
        ComputeActiveShadowPlacement(placement, shadowUpdate.needsUpdate, shadowValid, renderedShadowPlacement);
    std::memcpy(shadowPlacement, activePlacement.data(), sizeof(shadowPlacement));
    if (shadowPlacement[0] <= 0.5f)
    {
        shadowValid = false;
    }
    if (ShadowMatchesLayerSun(layer, shadow, shadowPlacement))
    {
        std::memcpy(layer.cloudShadowPlacement, shadowPlacement, sizeof(shadowPlacement));
    }
    else
    {
        std::fill(std::begin(layer.cloudShadowPlacement), std::end(layer.cloudShadowPlacement), 0.0f);
    }

    const CloudLayerUpdate layerUpdate =
        AnalyzeCloudLayerUpdate(layer, lastLayerParams, layerTexture->getDesc().width, layerValid);
    if (ShouldSkipCloudLayerRender(layerValid, layerUpdate, shadowUpdate.needsUpdate, pendingLayerPhases))
    {
        return false;
    }

    if (shadowUpdate.needsUpdate)
    {
        rhi::writeBuffer(pCommandList, shadowParamsBuffers[frameIndex], &shadow, sizeof(shadow));
        nvrhi::ComputeState state;
        state.pipeline = shadowPipeline;
        state.addBindingSet(shadowSets[frameIndex]);
        pCommandList->setComputeState(state);

        const uint32_t groups = Utils::GetWorkGroupCount(shadowWidth, THREAD_GROUP_SIZE);
        pCommandList->dispatch(groups, groups, 1);
        std::memcpy(renderedShadowPlacement, placement.data(), sizeof(renderedShadowPlacement));
        lastShadowParams = shadow;
        shadowValid = true;
    }

    pCommandList->setTextureState(shadowTexture, nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::NonPixelShaderResource);

    {
        nvrhi::ComputeState state;
        state.pipeline = layerPipeline;
        state.addBindingSet(layerSets[frameIndex]);
        pCommandList->setComputeState(state);

        const uint32_t groups = Utils::GetWorkGroupCount(layerTexture->getDesc().width, THREAD_GROUP_SIZE);
        uint32_t faceOffset = 0u;
        uint32_t faceCount = LAYER_CUBEMAP_FACE_COUNT;
        const bool rebuildDirty = layerUpdate.dirty;
        const bool rebuildSkyFaces = layerUpdate.skyJump || shadowUpdate.structural;
        const bool motionChanged = layerUpdate.motionChanged || shadowUpdate.structural;
        AdvanceLayerFaceSchedule(rebuildDirty, rebuildSkyFaces, motionChanged,
                                 nextLayerFacePhase, pendingLayerPhases, faceOffset, faceCount);
        lastUpdatedFaceOffset = faceOffset;
        lastUpdatedFaceCount = faceCount;
        layer.cloudMarch[1] = float(faceOffset);
        rhi::writeBuffer(pCommandList, layerParamsBuffers[frameIndex], &layer, sizeof(layer));
        pCommandList->dispatch(groups, groups, faceCount);
    }

    pCommandList->setTextureState(layerTexture, nvrhi::AllSubresources,
                                   nvrhi::ResourceStates::NonPixelShaderResource);
    lastLayerParams = layer;
    layerValid = true;
    return true;
}

}
