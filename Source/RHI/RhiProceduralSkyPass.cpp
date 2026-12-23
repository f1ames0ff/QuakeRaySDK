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
const char *const COSMIC_SHADER_FILE_NAME = "CmCosmicBackdrop.comp.spv";

// The workgroup size of all sky compute shaders: [numthreads(16, 16, 1)].
constexpr uint32_t SKY_GROUP_SIZE = 16;

// Set 0 raw bindings of CmProceduralSky.comp.hlsl.
constexpr uint32_t SKY_CUBEMAP_UAV_SLOT = 0;
constexpr uint32_t SKY_PARAMS_CB_SLOT = 1;
constexpr uint32_t SKY_ENV_CUBEMAP_UAV_SLOT = 2;
constexpr uint32_t SKY_CLOUD_LAYER_SRV_SLOT = 3;
constexpr uint32_t SKY_CLOUD_LAYER_SAMPLER_SLOT = 4;
constexpr uint32_t SKY_ATMO_SKY_SRV_SLOT = 5;
constexpr uint32_t SKY_ATMO_TRANS_SRV_SLOT = 6;
constexpr uint32_t SKY_COSMIC_PARAMS_CB_SLOT = 7;
constexpr uint32_t SKY_COSMIC_SRV_SLOT = 8;
constexpr uint32_t SKY_SHAPE_NOISE_SRV_SLOT = 9;
constexpr uint32_t SKY_DETAIL_NOISE_SRV_SLOT = 10;
constexpr uint32_t SKY_NOISE_SAMPLER_SLOT = 11;
constexpr uint32_t SKY_WEATHER_SRV_SLOT = 12;

// Set 0 raw bindings of CmAtmosphereLut.comp.hlsl.
constexpr uint32_t ATMO_SKY_UAV_SLOT = 0;
constexpr uint32_t ATMO_PARAMS_CB_SLOT = 1;
constexpr uint32_t ATMO_TRANS_UAV_SLOT = 2;

// Set 0 raw bindings of CmCosmicBackdrop.comp.hlsl.
constexpr uint32_t COSMIC_UAV_SLOT = 0;
constexpr uint32_t COSMIC_PARAMS_CB_SLOT = 1;

struct SkySetInputs
{
    nvrhi::ITexture *cubemap = nullptr;
    nvrhi::ITexture *environment = nullptr;
    nvrhi::IBuffer *paramsBuffer = nullptr;
    nvrhi::ITexture *cloudLayer = nullptr;
    nvrhi::ISampler *cloudLayerSampler = nullptr;
    nvrhi::ITexture *atmoSky = nullptr;
    nvrhi::ITexture *atmoTrans = nullptr;
    nvrhi::IBuffer *cosmicParamsBuffer = nullptr;
    nvrhi::ITexture *cosmicCubemap = nullptr;
    nvrhi::ITexture *shapeNoise = nullptr;
    nvrhi::ITexture *detailNoise = nullptr;
    nvrhi::ISampler *noiseSampler = nullptr;
    nvrhi::ITexture *weatherMap = nullptr;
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

nvrhi::TextureHandle CreatePlaceholderNoiseTexture(nvrhi::IDevice *device,
                                                   nvrhi::TextureDimension dimension,
                                                   const char *pDebugName)
{
    nvrhi::TextureDesc desc;
    desc.dimension = dimension;
    desc.format = nvrhi::Format::RGBA8_UNORM;
    desc.width = 1;
    desc.height = 1;
    desc.depth = 1;
    desc.mipLevels = 1;
    desc.sampleCount = 1;
    desc.isShaderResource = true;
    desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    desc.keepInitialState = true;

    return rhi::createTexture(device, desc, pDebugName);
}

struct SkyInitTextures
{
    nvrhi::ITexture *cubemap = nullptr;
    nvrhi::ITexture *environment = nullptr;
    nvrhi::ITexture *atmoSky = nullptr;
    nvrhi::ITexture *atmoTrans = nullptr;
    nvrhi::ITexture *cosmic = nullptr;
    nvrhi::ITexture *placeholderCloud = nullptr;
    nvrhi::ITexture *placeholderNoise3D = nullptr;
    nvrhi::ITexture *placeholderWeather2D = nullptr;
};

void RecordProceduralSkyTextureInit(nvrhi::ICommandList *initList, const SkyInitTextures &tex)
{
    const nvrhi::Color zeroColor(0.0f, 0.0f, 0.0f, 0.0f);
    initList->clearTextureFloat(tex.cubemap, nvrhi::AllSubresources, zeroColor);
    initList->clearTextureFloat(tex.environment, nvrhi::AllSubresources, zeroColor);
    initList->clearTextureFloat(tex.atmoSky, nvrhi::AllSubresources, zeroColor);
    initList->clearTextureFloat(tex.atmoTrans, nvrhi::AllSubresources, zeroColor);
    initList->clearTextureFloat(tex.cosmic, nvrhi::AllSubresources, zeroColor);
    if (tex.placeholderCloud != nullptr)
    {
        const uint16_t zeroTexel[4] = { 0u, 0u, 0u, 0u };
        for (uint32_t face = 0u; face < RhiProceduralSkyPass::CUBEMAP_FACE_COUNT; face++)
        {
            initList->writeTexture(tex.placeholderCloud, face, 0u, zeroTexel, sizeof(zeroTexel));
        }
        initList->setTextureState(tex.placeholderCloud, nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::NonPixelShaderResource);
    }
    const uint8_t midNoise[4] = { 128u, 128u, 128u, 128u };
    if (tex.placeholderNoise3D != nullptr)
    {
        initList->writeTexture(tex.placeholderNoise3D, 0, 0, midNoise, 4, 4);
        initList->setTextureState(tex.placeholderNoise3D, nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::NonPixelShaderResource);
    }
    if (tex.placeholderWeather2D != nullptr)
    {
        initList->writeTexture(tex.placeholderWeather2D, 0, 0, midNoise, 4, 4);
        initList->setTextureState(tex.placeholderWeather2D, nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::NonPixelShaderResource);
    }
    initList->setTextureState(tex.cubemap, nvrhi::AllSubresources, nvrhi::ResourceStates::NonPixelShaderResource);
    initList->setTextureState(tex.environment, nvrhi::AllSubresources, nvrhi::ResourceStates::NonPixelShaderResource);
    initList->setTextureState(tex.atmoSky, nvrhi::AllSubresources, nvrhi::ResourceStates::NonPixelShaderResource);
    initList->setTextureState(tex.atmoTrans, nvrhi::AllSubresources, nvrhi::ResourceStates::NonPixelShaderResource);
    initList->setTextureState(tex.cosmic, nvrhi::AllSubresources, nvrhi::ResourceStates::NonPixelShaderResource);
    initList->commitBarriers();
}

// Initialize all procedural-sky textures into their declared initialState on the graphics queue
// before any frame renders so async compute Phase 1b never races on UNDEFINED transitions.
bool InitializeProceduralSkyTextures(nvrhi::IDevice *device,
                                     nvrhi::ICommandList *pCommandList,
                                     const SkyInitTextures &tex)
{
    if (pCommandList != nullptr)
    {
        RecordProceduralSkyTextureInit(pCommandList, tex);
        return true;
    }

    nvrhi::CommandListHandle initList = device->createCommandList();
    if (initList == nullptr)
    {
        return false;
    }

    initList->open();
    RecordProceduralSkyTextureInit(initList, tex);
    initList->close();
    device->executeCommandList(initList, nvrhi::CommandQueue::Graphics);
    device->waitForIdle();
    return true;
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
    setDesc.addItem(nvrhi::BindingSetItem::ConstantBuffer(SKY_COSMIC_PARAMS_CB_SLOT, inputs.cosmicParamsBuffer));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(SKY_COSMIC_SRV_SLOT, inputs.cosmicCubemap));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(SKY_SHAPE_NOISE_SRV_SLOT, inputs.shapeNoise));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(SKY_DETAIL_NOISE_SRV_SLOT, inputs.detailNoise));
    setDesc.addItem(nvrhi::BindingSetItem::Sampler(SKY_NOISE_SAMPLER_SLOT, inputs.noiseSampler));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(SKY_WEATHER_SRV_SLOT, inputs.weatherMap));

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

nvrhi::BindingSetHandle CreateCosmicSet(nvrhi::IDevice *device,
                                       nvrhi::IBindingLayout *pLayout,
                                       nvrhi::ITexture *pCosmicOut,
                                       nvrhi::IBuffer *pCosmicParamsBuffer)
{
    const nvrhi::TextureSubresourceSet subresources(
        nvrhi::MipLevel(0), nvrhi::MipLevel(1),
        nvrhi::ArraySlice(0), nvrhi::TextureSubresourceSet::AllArraySlices);

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
        COSMIC_UAV_SLOT, pCosmicOut, nvrhi::Format::RGBA16_FLOAT, subresources,
        nvrhi::TextureDimension::Texture2DArray));
    setDesc.addItem(nvrhi::BindingSetItem::ConstantBuffer(COSMIC_PARAMS_CB_SLOT, pCosmicParamsBuffer));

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
        cosmicSets[frameIndex] = nullptr;
        paramsBuffers[frameIndex] = nullptr;
        cosmicParamsBuffers[frameIndex] = nullptr;
    }

    skySampler = nullptr;
    cosmicCubemapTexture = nullptr;
    atmoTransTexture = nullptr;
    atmoSkyTexture = nullptr;
    environmentTexture = nullptr;
    cubemapTexture = nullptr;
    cosmicPipeline = nullptr;
    atmoPipeline = nullptr;
    skyPipeline = nullptr;
    cosmicLayout = nullptr;
    atmoLayout = nullptr;
    skyLayout = nullptr;
    cosmicShader = nullptr;
    atmoShader = nullptr;
    skyShader = nullptr;
    placeholderWeather2D = nullptr;
    placeholderNoise3D = nullptr;
    cloudWeatherTexture = nullptr;
    cloudShapeNoiseTexture = nullptr;
    cloudDetailNoiseTexture = nullptr;
    cloudNoiseSampler = nullptr;
    cloudNoiseReal = false;
    placeholderCloudLayer = nullptr;
    cloudLayerSampler = nullptr;
    cloudLayerTexture = nullptr;
    cloudLayerReal = false;
    onResourcesAllocated = nullptr;
    resourcesAllocated = false;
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

    cosmicShader = rhi::loadShader(device, shaderFolderPath + COSMIC_SHADER_FILE_NAME,
                                   nvrhi::ShaderType::Compute, COSMIC_SHADER_FILE_NAME);
    if (cosmicShader == nullptr)
    {
        LogMessage(print, std::string("Warning: RHI: cannot load the cosmic backdrop shader \"") +
                              shaderFolderPath + COSMIC_SHADER_FILE_NAME + "\"");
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
        desc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(SKY_COSMIC_PARAMS_CB_SLOT));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(SKY_COSMIC_SRV_SLOT));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(SKY_SHAPE_NOISE_SRV_SLOT));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(SKY_DETAIL_NOISE_SRV_SLOT));
        desc.addItem(nvrhi::BindingLayoutItem::Sampler(SKY_NOISE_SAMPLER_SLOT));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(SKY_WEATHER_SRV_SLOT));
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

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(zeroOffsets);
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(COSMIC_UAV_SLOT));
        desc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(COSMIC_PARAMS_CB_SLOT));
        cosmicLayout = device->createBindingLayout(desc);
    }

    if (skyLayout == nullptr || atmoLayout == nullptr || cosmicLayout == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the procedural-sky pass binding layouts");
        return false;
    }
    return true;
}

bool RhiProceduralSkyPass::CreateTexturesAndSampler(nvrhi::ITexture *pCloudLayer, nvrhi::ISampler *pCloudLayerSampler)
{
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

    cloudShapeNoiseTexture = nullptr;
    cloudDetailNoiseTexture = nullptr;
    cloudWeatherTexture = nullptr;
    cloudNoiseSampler = skySampler.Get();
    cloudNoiseReal = false;

    cloudLayerTexture = pCloudLayer;
    cloudLayerSampler = pCloudLayerSampler != nullptr ? pCloudLayerSampler : skySampler.Get();
    cloudLayerReal = pCloudLayer != nullptr;
    return true;
}

bool RhiProceduralSkyPass::CreateCubemapResources(nvrhi::ICommandList *pCommandList)
{
    cubemapTexture = CreateCubemapTexture(
        device, CUBEMAP_SIZE, CUBEMAP_MIP_LEVELS, true, "RhiProceduralSkyPass cubemap (RGBA16F 1024, 6x11)");
    environmentTexture = CreateCubemapTexture(
        device, CUBEMAP_SIZE, CUBEMAP_MIP_LEVELS, true, "RhiProceduralSkyPass env cubemap (RGBA16F 1024, 6x11)");
    atmoSkyTexture = CreateCubemapTexture(
        device, ATMO_CUBEMAP_SIZE, 1, false, "RhiProceduralSkyPass atmo sky LUT (RGBA16F 256, 6x1)");
    atmoTransTexture = CreateCubemapTexture(
        device, ATMO_CUBEMAP_SIZE, 1, false, "RhiProceduralSkyPass atmo trans LUT (RGBA16F 256, 6x1)");
    cosmicCubemapTexture = CreateCubemapTexture(
        device, CUBEMAP_SIZE, CUBEMAP_MIP_LEVELS, false, "RhiProceduralSkyPass cosmic cubemap (RGBA16F 1024, 6x11)");
    placeholderNoise3D = CreatePlaceholderNoiseTexture(
        device, nvrhi::TextureDimension::Texture3D, "RhiProceduralSkyPass placeholder 3D noise (RGBA8 1^3)");
    placeholderWeather2D = CreatePlaceholderNoiseTexture(
        device, nvrhi::TextureDimension::Texture2D, "RhiProceduralSkyPass placeholder 2D weather (RGBA8 1^2)");
    placeholderCloudLayer = CreatePlaceholderCloudLayer(device);

    if (cubemapTexture == nullptr || environmentTexture == nullptr ||
        atmoSkyTexture == nullptr || atmoTransTexture == nullptr || cosmicCubemapTexture == nullptr ||
        placeholderNoise3D == nullptr || placeholderWeather2D == nullptr || placeholderCloudLayer == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the procedural-sky pass cube images");
        return false;
    }

    const SkyInitTextures initTextures{
        cubemapTexture.Get(),
        environmentTexture.Get(),
        atmoSkyTexture.Get(),
        atmoTransTexture.Get(),
        cosmicCubemapTexture.Get(),
        placeholderCloudLayer.Get(),
        placeholderNoise3D.Get(),
        placeholderWeather2D.Get(),
    };
    if (!InitializeProceduralSkyTextures(device, pCommandList, initTextures))
    {
        LogMessage(print, "Warning: RHI: failed to initialize procedural-sky pass textures");
        return false;
    }
    return true;
}

bool RhiProceduralSkyPass::CreateCubemapBindingSets()
{
    for (uint32_t frameIndex = 0; frameIndex < MAX_FRAMES_IN_FLIGHT; frameIndex++)
    {
        atmoSets[frameIndex] = CreateAtmoSet(
            device, atmoLayout, atmoSkyTexture, atmoTransTexture, paramsBuffers[frameIndex]);
        cosmicSets[frameIndex] = CreateCosmicSet(
            device, cosmicLayout, cosmicCubemapTexture, cosmicParamsBuffers[frameIndex]);
        if (atmoSets[frameIndex] == nullptr || cosmicSets[frameIndex] == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create a procedural-sky pass binding set");
            return false;
        }
    }
    return RebuildSkySets();
}

void RhiProceduralSkyPass::SetOnResourcesAllocated(std::function<void()> callback)
{
    onResourcesAllocated = std::move(callback);
}

bool RhiProceduralSkyPass::EnsureGpuResourcesAllocated(nvrhi::ICommandList *pCommandList)
{
    if (!created)
    {
        return false;
    }
    if (resourcesAllocated)
    {
        return true;
    }

    if (!CreateCubemapResources(pCommandList) || !CreateCubemapBindingSets())
    {
        for (uint32_t frameIndex = 0; frameIndex < MAX_FRAMES_IN_FLIGHT; frameIndex++)
        {
            skySets[frameIndex] = nullptr;
            atmoSets[frameIndex] = nullptr;
            cosmicSets[frameIndex] = nullptr;
        }
        placeholderCloudLayer = nullptr;
        placeholderWeather2D = nullptr;
        placeholderNoise3D = nullptr;
        cosmicCubemapTexture = nullptr;
        atmoTransTexture = nullptr;
        atmoSkyTexture = nullptr;
        environmentTexture = nullptr;
        cubemapTexture = nullptr;
        return false;
    }

    resourcesAllocated = true;
    if (onResourcesAllocated)
    {
        onResourcesAllocated();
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
    {
        nvrhi::ComputePipelineDesc desc;
        desc.setComputeShader(cosmicShader);
        desc.addBindingLayout(cosmicLayout);
        cosmicPipeline = rhi::createComputePipeline(device, desc, "RhiProceduralSkyPass cosmic backdrop compute");
    }
    if (skyPipeline == nullptr || atmoPipeline == nullptr || cosmicPipeline == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the procedural-sky pass compute pipelines");
        return false;
    }

    for (uint32_t frameIndex = 0; frameIndex < MAX_FRAMES_IN_FLIGHT; frameIndex++)
    {
        {
            nvrhi::BufferDesc desc;
            desc.byteSize = sizeof(Params);
            desc.isConstantBuffer = true;
            desc.initialState = nvrhi::ResourceStates::CopyDest;
            desc.keepInitialState = true;

            paramsBuffers[frameIndex] = rhi::createBuffer(
                device, desc, "RhiProceduralSkyPass params " + std::to_string(frameIndex));
        }

        {
            nvrhi::BufferDesc desc;
            desc.byteSize = sizeof(CosmicParams);
            desc.isConstantBuffer = true;
            desc.initialState = nvrhi::ResourceStates::CopyDest;
            desc.keepInitialState = true;

            cosmicParamsBuffers[frameIndex] = rhi::createBuffer(
                device, desc, "RhiProceduralSkyPass cosmic params " + std::to_string(frameIndex));
        }

        if (paramsBuffers[frameIndex] == nullptr || cosmicParamsBuffers[frameIndex] == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create a procedural-sky pass params buffer");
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

bool RhiProceduralSkyPass::RebuildSkySets()
{
    nvrhi::ITexture *const effectiveLayer =
        (cloudLayerReal && cloudLayerTexture != nullptr) ? cloudLayerTexture : placeholderCloudLayer.Get();
    nvrhi::ISampler *const effectiveLayerSampler =
        cloudLayerSampler != nullptr ? cloudLayerSampler : skySampler.Get();
    nvrhi::ITexture *const effectiveShape =
        (cloudNoiseReal && cloudShapeNoiseTexture != nullptr) ? cloudShapeNoiseTexture : placeholderNoise3D.Get();
    nvrhi::ITexture *const effectiveDetail =
        (cloudNoiseReal && cloudDetailNoiseTexture != nullptr) ? cloudDetailNoiseTexture : placeholderNoise3D.Get();
    nvrhi::ISampler *const effectiveNoiseSampler =
        cloudNoiseSampler != nullptr ? cloudNoiseSampler : skySampler.Get();
    nvrhi::ITexture *const effectiveWeather =
        (cloudNoiseReal && cloudWeatherTexture != nullptr) ? cloudWeatherTexture : placeholderWeather2D.Get();

    nvrhi::BindingSetHandle nextSets[MAX_FRAMES_IN_FLIGHT];
    for (uint32_t frame = 0; frame < MAX_FRAMES_IN_FLIGHT; frame++)
    {
        const SkySetInputs setInputs{
            cubemapTexture,
            environmentTexture,
            paramsBuffers[frame],
            effectiveLayer,
            effectiveLayerSampler,
            atmoSkyTexture,
            atmoTransTexture,
            cosmicParamsBuffers[frame],
            cosmicCubemapTexture,
            effectiveShape,
            effectiveDetail,
            effectiveNoiseSampler,
            effectiveWeather,
        };
        nextSets[frame] = CreateSkySet(device, skyLayout, setInputs);
        if (nextSets[frame] == nullptr)
        {
            return false;
        }
    }
    for (uint32_t frame = 0; frame < MAX_FRAMES_IN_FLIGHT; frame++)
    {
        if (skySets[frame] != nullptr)
        {
            frameContext->Retire(skySets[frame]);
        }
        skySets[frame] = std::move(nextSets[frame]);
    }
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
    const bool textureChanged = cloudLayerTexture != pTexture;
    cloudLayerTexture = pTexture;
    cloudLayerSampler = pSampler;
    cloudLayerReal = true;
    if (resourcesAllocated && !RebuildSkySets())
    {
        return false;
    }
    if (textureChanged)
    {
        Invalidate();
    }
    return true;
}

bool RhiProceduralSkyPass::SetCloudNoise(nvrhi::ITexture *pShapeTexture,
                                         nvrhi::ITexture *pDetailTexture,
                                         nvrhi::ISampler *pNoiseSampler,
                                         nvrhi::ITexture *pWeatherTexture)
{
    if (!created || pShapeTexture == nullptr || pDetailTexture == nullptr || pNoiseSampler == nullptr)
    {
        return false;
    }
    if (cloudNoiseReal && cloudShapeNoiseTexture == pShapeTexture &&
        cloudDetailNoiseTexture == pDetailTexture && cloudNoiseSampler == pNoiseSampler &&
        cloudWeatherTexture == pWeatherTexture)
    {
        return true;
    }
    const bool textureChanged = cloudShapeNoiseTexture != pShapeTexture ||
                                cloudDetailNoiseTexture != pDetailTexture ||
                                cloudWeatherTexture != pWeatherTexture;
    cloudShapeNoiseTexture = pShapeTexture;
    cloudDetailNoiseTexture = pDetailTexture;
    cloudWeatherTexture = pWeatherTexture;
    cloudNoiseSampler = pNoiseSampler;
    cloudNoiseReal = true;
    if (resourcesAllocated && !RebuildSkySets())
    {
        return false;
    }
    if (textureChanged)
    {
        Invalidate();
    }
    return true;
}

void RhiProceduralSkyPass::SetCosmicParams(const CosmicParams &params)
{
    pendingCosmicParams = params;
}

void RhiProceduralSkyPass::Invalidate()
{
    lastParams = {};
    lastStructuralParams = {};
    lastCosmicParams = {};
    lastStructuralCosmicParams = {};
    lastAtmoKey = {};
    lastCosmicKey = {};
    atmoCacheValid = false;
    cosmicCacheValid = false;
    skyCubeValid = false;
    nextCirrusFacePhase = 0;
}

template <size_t N>
bool FloatsEqual(const float (&a)[N], const float (&b)[N])
{
    return std::equal(a, a + N, b);
}

static bool Float4RowsEqual(const float (*a)[4], const float (*b)[4], size_t rowCount)
{
    for (size_t i = 0; i < rowCount; ++i)
    {
        if (!FloatsEqual(a[i], b[i]))
        {
            return false;
        }
    }
    return true;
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
    if (!Float4RowsEqual(lastAtmoKey.faceBasis, outKey.faceBasis, 18))
    {
        return true;
    }
    return !FloatsEqual(lastAtmoKey.sunDirection, outKey.sunDirection) ||
           !FloatsEqual(lastAtmoKey.skyTint, outKey.skyTint) ||
           !FloatsEqual(lastAtmoKey.sunTint, outKey.sunTint) ||
           !FloatsEqual(lastAtmoKey.moonDirection, outKey.moonDirection) ||
           !FloatsEqual(lastAtmoKey.moonParams, outKey.moonParams) ||
           !FloatsEqual(lastAtmoKey.atmosphereParams, outKey.atmosphereParams);
}

bool RhiProceduralSkyPass::IsCosmicDirty(const CosmicParams &params, CosmicBakeKey &outKey) const
{
    if (params.cosmicConfig[0] <= 0.5f || params.cosmicConfig[1] <= 0.0f)
    {
        return false;
    }
    std::memcpy(outKey.faceBasis, params.faceBasis, sizeof(outKey.faceBasis));
    std::memcpy(outKey.cosmicConfig, params.cosmicConfig, sizeof(outKey.cosmicConfig));
    std::memcpy(outKey.cosmicPrimary, params.cosmicPrimary, sizeof(outKey.cosmicPrimary));
    std::memcpy(outKey.cosmicSecondary, params.cosmicSecondary, sizeof(outKey.cosmicSecondary));
    outKey.celestialRotationRadians = params.cirrusMotion[2];
    if (!cosmicCacheValid)
    {
        return true;
    }
    if (!Float4RowsEqual(lastCosmicKey.faceBasis, outKey.faceBasis, 18))
    {
        return true;
    }
    return !FloatsEqual(lastCosmicKey.cosmicConfig, outKey.cosmicConfig) ||
           !FloatsEqual(lastCosmicKey.cosmicPrimary, outKey.cosmicPrimary) ||
           !FloatsEqual(lastCosmicKey.cosmicSecondary, outKey.cosmicSecondary) ||
           lastCosmicKey.celestialRotationRadians != outKey.celestialRotationRadians;
}

namespace
{

bool SkyParamsEqual(const RhiProceduralSkyPass::Params &a, const RhiProceduralSkyPass::Params &b)
{
    if (!Float4RowsEqual(a.faceBasis, b.faceBasis, 18))
    {
        return false;
    }
    const float *const lhs[14] = {
        a.sunDirection, a.skyTint, a.skyParams, a.cloudColor, a.cloudParams,
        a.sunDiscColor, a.sunTint, a.moonDirection, a.moonParams,
        a.atmosphereParams, a.starParams, a.cloudLayer, a.cloudAnchor, a.cloudShape,
    };
    const float *const rhs[14] = {
        b.sunDirection, b.skyTint, b.skyParams, b.cloudColor, b.cloudParams,
        b.sunDiscColor, b.sunTint, b.moonDirection, b.moonParams,
        b.atmosphereParams, b.starParams, b.cloudLayer, b.cloudAnchor, b.cloudShape,
    };
    for (size_t i = 0; i < 14; ++i)
    {
        if (!std::equal(lhs[i], lhs[i] + 4, rhs[i]))
        {
            return false;
        }
    }
    return true;
}

bool CosmicParamsEqual(const RhiProceduralSkyPass::CosmicParams &a,
                       const RhiProceduralSkyPass::CosmicParams &b)
{
    if (!Float4RowsEqual(a.faceBasis, b.faceBasis, 18))
    {
        return false;
    }
    const float *const lhs[5] = {
        a.cosmicConfig, a.cosmicPrimary, a.cosmicSecondary, a.cirrusParams, a.cirrusMotion,
    };
    const float *const rhs[5] = {
        b.cosmicConfig, b.cosmicPrimary, b.cosmicSecondary, b.cirrusParams, b.cirrusMotion,
    };
    for (size_t i = 0; i < 5; ++i)
    {
        if (!std::equal(lhs[i], lhs[i] + 4, rhs[i]))
        {
            return false;
        }
    }
    return Float4RowsEqual(a.planetDirRadius, b.planetDirRadius, 4) &&
           Float4RowsEqual(a.planetAlbedoSeed, b.planetAlbedoSeed, 4) &&
           Float4RowsEqual(a.planetAtmo, b.planetAtmo, 4) &&
           Float4RowsEqual(a.planetRingNormalInner, b.planetRingNormalInner, 4) &&
           Float4RowsEqual(a.planetRingColorOuter, b.planetRingColorOuter, 4) &&
           Float4RowsEqual(a.planetMeta, b.planetMeta, 4);
}

struct SkyFaceRangeInputs
{
    bool skyCubeValid = false;
    bool atmoDirty = false;
    bool cosmicDirty = false;
    bool cloudsUpdated = false;
    bool cloudsEnabled = false;
    bool cirrusMoving = false;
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
        params.cloudShape[0] = 0.0f;
        params.cloudShape[1] = 0.0f;
        params.cloudShape[2] = 0.0f;
        params.cloudShape[3] = 0.0f;
    }
    else if (params.cloudParams[2] == 0.0f)
    {
        params.cloudColor[3] = 0.0f;
    }

    // Rough cubemap reflections do not need 60 Hz star scintillation; 4K raygen reads globalUniform.
    params.starParams[3] = 0.0f;
    return cloudsEnabled;
}

bool NormalizeCosmicParams(RhiProceduralSkyPass::CosmicParams &cp,
                           const RhiProceduralSkyPass::Params &p)
{
    std::memcpy(cp.faceBasis, p.faceBasis, sizeof(cp.faceBasis));
    if (cp.cosmicConfig[0] <= 0.5f || cp.cosmicConfig[1] <= 0.0f)
    {
        cp.cosmicConfig[0] = 0.0f;
        cp.cosmicConfig[1] = 0.0f;
    }
    const bool cirrusEnabled = cp.cirrusParams[0] > 0.5f &&
                               cp.cirrusParams[2] > 0.0f &&
                               cp.cirrusParams[1] < 0.999f;
    if (!cirrusEnabled)
    {
        cp.cirrusParams[0] = 0.0f;
        cp.cirrusParams[1] = 0.0f;
        cp.cirrusParams[2] = 0.0f;
        cp.cirrusParams[3] = 0.0f;
        cp.cirrusMotion[0] = 0.0f;
        cp.cirrusMotion[1] = 0.0f;
        return false;
    }
    if (cp.cirrusMotion[0] == 0.0f)
    {
        cp.cirrusMotion[1] = 0.0f;
    }
    return cp.cirrusMotion[0] != 0.0f;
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

RhiProceduralSkyPass::CosmicParams MakeStructuralCosmicParams(const RhiProceduralSkyPass::CosmicParams &cp)
{
    RhiProceduralSkyPass::CosmicParams structural = cp;
    structural.cirrusMotion[1] = 0.0f;
    return structural;
}

void ResolveSkyFaceRange(const SkyFaceRangeInputs &in,
                         uint32_t &nextCirrusFacePhase,
                         uint32_t &outOffset,
                         uint32_t &outCount)
{
    const bool canPartial = in.skyCubeValid && !in.atmoDirty && !in.cosmicDirty && in.structuralMatch;
    if (canPartial && in.cloudsUpdated && in.cloudsEnabled &&
        in.cloudFaceCount > 0 && in.cloudFaceOffset < RhiProceduralSkyPass::CUBEMAP_FACE_COUNT)
    {
        outOffset = in.cloudFaceOffset;
        outCount = std::min(in.cloudFaceCount, RhiProceduralSkyPass::CUBEMAP_FACE_COUNT - in.cloudFaceOffset);
        return;
    }
    if (canPartial && !in.cloudsEnabled && in.cirrusMoving)
    {
        static constexpr uint32_t phaseOffsets[3] = { 0u, 2u, 4u };
        static constexpr uint32_t phaseCounts[3] = { 2u, 2u, 1u };
        outOffset = phaseOffsets[nextCirrusFacePhase];
        outCount = phaseCounts[nextCirrusFacePhase];
        nextCirrusFacePhase = (nextCirrusFacePhase + 1u) % 3u;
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

    if (!EnsureGpuResourcesAllocated(pCommandList))
    {
        return;
    }

    Params params = inParams;
    const bool cloudsEnabled = NormalizeSkyParams(params, cloudLayerReal);
    CosmicParams cosmicParams = pendingCosmicParams;
    const bool cirrusMoving = NormalizeCosmicParams(cosmicParams, params);

    // No changes since the last dispatch: keep the cached cubemap.
    if (!cloudsUpdated && skyCubeValid &&
        SkyParamsEqual(lastParams, params) && CosmicParamsEqual(lastCosmicParams, cosmicParams))
    {
        return;
    }

    const Params structuralParams = MakeStructuralSkyParams(params);
    const CosmicParams structuralCosmic = MakeStructuralCosmicParams(cosmicParams);
    const bool structuralMatch = skyCubeValid &&
                                 SkyParamsEqual(structuralParams, lastStructuralParams) &&
                                 CosmicParamsEqual(structuralCosmic, lastStructuralCosmicParams);

    lastParams = params;
    lastCosmicParams = cosmicParams;
    rhi::writeBuffer(pCommandList, paramsBuffers[frameIndex], &params, sizeof(params));
    rhi::writeBuffer(pCommandList, cosmicParamsBuffers[frameIndex], &cosmicParams, sizeof(cosmicParams));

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

    CosmicBakeKey cosmicKey = {};
    const bool cosmicDirty = IsCosmicDirty(cosmicParams, cosmicKey);
    if (cosmicDirty)
    {
        lastCosmicKey = cosmicKey;
        cosmicCacheValid = true;
        ++cosmicDispatchCount;

        nvrhi::ComputeState cosmicState;
        cosmicState.setPipeline(cosmicPipeline);
        cosmicState.addBindingSet(cosmicSets[frameIndex]);
        pCommandList->setComputeState(cosmicState);

        const uint32_t cosmicGroups = Utils::GetWorkGroupCount(CUBEMAP_SIZE, SKY_GROUP_SIZE);
        pCommandList->dispatch(cosmicGroups, cosmicGroups, CUBEMAP_FACE_COUNT);
        rhi::generateCubemapMips(pCommandList, cosmicCubemapTexture, CUBEMAP_SIZE, CUBEMAP_MIP_LEVELS,
                                 0, CUBEMAP_FACE_COUNT, nvrhi::ResourceStates::NonPixelShaderResource);
    }

    uint32_t faceOffset = 0;
    uint32_t faceCount = CUBEMAP_FACE_COUNT;
    const SkyFaceRangeInputs rangeInputs{
        skyCubeValid, atmoDirty, cosmicDirty, cloudsUpdated, cloudsEnabled,
        cirrusMoving, structuralMatch, cloudFaceOffset, cloudFaceCount,
    };
    ResolveSkyFaceRange(rangeInputs, nextCirrusFacePhase, faceOffset, faceCount);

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
    lastStructuralCosmicParams = structuralCosmic;
    skyCubeValid = true;
    lastSkyFaceOffset = faceOffset;
    lastSkyFaceCount = faceCount;
    ++skyDispatchCount;
}
