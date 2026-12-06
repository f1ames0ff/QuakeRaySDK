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

const char *const SKY_SHADER_FILE_NAME = "CmProceduralSky.comp.spv";

constexpr uint32_t SKY_GROUP_SIZE = 16;

constexpr uint32_t SKY_CUBEMAP_UAV_SLOT = 0;
constexpr uint32_t SKY_PARAMS_CB_SLOT = 1;
constexpr uint32_t SKY_ENV_CUBEMAP_UAV_SLOT = 2;
constexpr uint32_t SKY_CLOUD_LAYER_SRV_SLOT = 3;
constexpr uint32_t SKY_CLOUD_LAYER_SAMPLER_SLOT = 4;
constexpr uint32_t SKY_ATMO_SRV_SLOT = 5;
constexpr uint32_t SKY_ATMO_SAMPLER_SLOT = 6;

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

nvrhi::TextureHandle CreatePlaceholderCubeLayer(nvrhi::IDevice *device,
                                                bool isUav,
                                                const char *pDebugName)
{
    nvrhi::TextureDesc desc;
    desc.dimension = nvrhi::TextureDimension::TextureCube;
    desc.format = nvrhi::Format::RGBA16_FLOAT;
    desc.width = 1;
    desc.height = 1;
    desc.arraySize = RhiProceduralSkyPass::CUBEMAP_FACE_COUNT;
    desc.mipLevels = 1;
    desc.sampleCount = 1;

    desc.isShaderResource = !isUav;
    desc.isUAV = isUav;

    desc.initialState = isUav ? nvrhi::ResourceStates::UnorderedAccess
                              : nvrhi::ResourceStates::NonPixelShaderResource;
    desc.keepInitialState = true;

    return rhi::createTexture(device, desc, pDebugName);
}

struct SkyBindingInputs
{
    nvrhi::IBindingLayout *pLayout = nullptr;
    nvrhi::ITexture *pPrimaryUav = nullptr;
    nvrhi::IBuffer *pParamsBuffer = nullptr;
    nvrhi::ITexture *pSecondaryUav = nullptr;
    nvrhi::ITexture *pCloudSrv = nullptr;
    nvrhi::ISampler *pCloudSampler = nullptr;
    nvrhi::ITexture *pAtmoSrv = nullptr;
    nvrhi::ISampler *pAtmoSampler = nullptr;
};

nvrhi::BindingSetHandle CreateSkyBindingSet(nvrhi::IDevice *device, const SkyBindingInputs &in)
{
    const nvrhi::TextureSubresourceSet mipZeroAllFaces(
        nvrhi::MipLevel(0), nvrhi::MipLevel(1),
        nvrhi::ArraySlice(0), nvrhi::TextureSubresourceSet::AllArraySlices);

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
        SKY_CUBEMAP_UAV_SLOT, in.pPrimaryUav, nvrhi::Format::RGBA16_FLOAT, mipZeroAllFaces,
        nvrhi::TextureDimension::Texture2DArray));
    setDesc.addItem(nvrhi::BindingSetItem::ConstantBuffer(SKY_PARAMS_CB_SLOT, in.pParamsBuffer));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
        SKY_ENV_CUBEMAP_UAV_SLOT, in.pSecondaryUav, nvrhi::Format::RGBA16_FLOAT, mipZeroAllFaces,
        nvrhi::TextureDimension::Texture2DArray));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(SKY_CLOUD_LAYER_SRV_SLOT, in.pCloudSrv));
    setDesc.addItem(nvrhi::BindingSetItem::Sampler(SKY_CLOUD_LAYER_SAMPLER_SLOT, in.pCloudSampler));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(SKY_ATMO_SRV_SLOT, in.pAtmoSrv));
    setDesc.addItem(nvrhi::BindingSetItem::Sampler(SKY_ATMO_SAMPLER_SLOT, in.pAtmoSampler));

    return device->createBindingSet(setDesc, in.pLayout);
}

void LogMessage(const RhiProceduralSkyPass::PrintFunction &print, const std::string &message)
{
    if (print != nullptr)
    {
        print(message.c_str());
    }
}

template <size_t N>
bool FloatVecEqual(const float (&a)[N], const float (&b)[N])
{
    return std::equal(std::begin(a), std::end(a), std::begin(b));
}

bool FaceBasisEqual(const RhiProceduralSkyPass::Params &a, const RhiProceduralSkyPass::Params &b)
{
    for (size_t i = 0; i < std::size(a.faceBasis); ++i)
    {
        if (a.faceBasis[i][0] != b.faceBasis[i][0] ||
            a.faceBasis[i][1] != b.faceBasis[i][1] ||
            a.faceBasis[i][2] != b.faceBasis[i][2])
        {
            return false;
        }
    }
    return true;
}

bool AtmosphereParamsEqual(const RhiProceduralSkyPass::Params &a, const RhiProceduralSkyPass::Params &b)
{
    return FaceBasisEqual(a, b) &&
           FloatVecEqual(a.sunDirection, b.sunDirection) &&
           FloatVecEqual(a.skyTint, b.skyTint) &&
           FloatVecEqual(a.sunTint, b.sunTint) &&
           FloatVecEqual(a.moonDirection, b.moonDirection) &&
           FloatVecEqual(a.moonParams, b.moonParams) &&
           FloatVecEqual(a.atmosphereParams, b.atmosphereParams);
}

bool SkyStructuralParamsEqual(const RhiProceduralSkyPass::Params &a, const RhiProceduralSkyPass::Params &b)
{
    const bool rgbCloudEqual = a.cloudColor[0] == b.cloudColor[0] &&
                               a.cloudColor[1] == b.cloudColor[1] &&
                               a.cloudColor[2] == b.cloudColor[2];
    return AtmosphereParamsEqual(a, b) &&
           FloatVecEqual(a.skyParams, b.skyParams) &&
           rgbCloudEqual &&
           FloatVecEqual(a.cloudParams, b.cloudParams) &&
           FloatVecEqual(a.sunDiscColor, b.sunDiscColor) &&
           FloatVecEqual(a.starParams, b.starParams) &&
           FloatVecEqual(a.cloudLayer, b.cloudLayer) &&
           a.cloudAnchor[3] == b.cloudAnchor[3];
}

nvrhi::BindingLayoutHandle CreateSkyBindingLayout(nvrhi::IDevice *device)
{
    nvrhi::BindingLayoutDesc desc;
    desc.visibility = nvrhi::ShaderType::Compute;
    desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                               .setShaderResourceOffset(0)
                               .setUnorderedAccessViewOffset(0)
                               .setConstantBufferOffset(0)
                               .setSamplerOffset(0));
    desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(SKY_CUBEMAP_UAV_SLOT));
    desc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(SKY_PARAMS_CB_SLOT));
    desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(SKY_ENV_CUBEMAP_UAV_SLOT));
    desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(SKY_CLOUD_LAYER_SRV_SLOT));
    desc.addItem(nvrhi::BindingLayoutItem::Sampler(SKY_CLOUD_LAYER_SAMPLER_SLOT));
    desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(SKY_ATMO_SRV_SLOT));
    desc.addItem(nvrhi::BindingLayoutItem::Sampler(SKY_ATMO_SAMPLER_SLOT));

    return device->createBindingLayout(desc);
}

nvrhi::BufferHandle CreateParamsBuffer(nvrhi::IDevice *device, const std::string &name)
{
    nvrhi::BufferDesc desc;
    desc.byteSize = sizeof(RhiProceduralSkyPass::Params);
    desc.isConstantBuffer = true;
    desc.initialState = nvrhi::ResourceStates::CopyDest;
    desc.keepInitialState = true;
    return rhi::createBuffer(device, desc, name);
}

} // namespace

RhiProceduralSkyPass::RhiProceduralSkyPass() = default;

RhiProceduralSkyPass::~RhiProceduralSkyPass()
{
    if (device != nullptr)
    {
        device->waitForIdle();
    }

    for (uint32_t frameIndex = 0; frameIndex < MAX_FRAMES_IN_FLIGHT; frameIndex++)
    {
        skySets[frameIndex] = nullptr;
        atmoSets[frameIndex] = nullptr;
        paramsBuffers[frameIndex] = nullptr;
        atmoParamsBuffers[frameIndex] = nullptr;
    }

    atmoSampler = nullptr;
    skySampler = nullptr;
    atmoTexture = nullptr;
    environmentTexture = nullptr;
    cubemapTexture = nullptr;
    skyPipeline = nullptr;
    skyLayout = nullptr;
    skyShader = nullptr;
    placeholderUavLayer = nullptr;
    placeholderCloudLayer = nullptr;
    cloudLayerSampler = nullptr;
    cloudLayerTexture = nullptr;
    cloudLayerReal = false;
    atmoValid = false;
    skyValid = false;
}

bool RhiProceduralSkyPass::CreateTexturesAndSamplers()
{
    cubemapTexture = CreateCubemapTexture(
        device, CUBEMAP_SIZE, CUBEMAP_MIP_LEVELS, true,
        "RhiProceduralSkyPass cubemap (RGBA16F 2048, 6x12)");
    environmentTexture = CreateCubemapTexture(
        device, CUBEMAP_SIZE, CUBEMAP_MIP_LEVELS, false,
        "RhiProceduralSkyPass env cubemap (RGBA16F 2048, 6x12)");
    atmoTexture = CreateCubemapTexture(
        device, ATMO_CUBEMAP_SIZE, 1, false,
        "RhiProceduralSkyPass atmo cubemap (RGBA16F 256, 6x1)");
    placeholderCloudLayer = CreatePlaceholderCubeLayer(
        device, false, "RhiProceduralSkyPass placeholder cloud SRV (RGBA16F 1)");
    placeholderUavLayer = CreatePlaceholderCubeLayer(
        device, true, "RhiProceduralSkyPass placeholder UAV (RGBA16F 1)");

    skySampler = rhi::createSampler(
        device,
        nvrhi::SamplerDesc().setMinFilter(true).setMagFilter(true).setMipFilter(true)
            .setAllAddressModes(nvrhi::SamplerAddressMode::Repeat),
        "RhiProceduralSkyPass sampler (linear, repeat)");
    atmoSampler = rhi::createSampler(
        device,
        nvrhi::SamplerDesc().setMinFilter(true).setMagFilter(true).setMipFilter(false)
            .setAllAddressModes(nvrhi::SamplerAddressMode::ClampToEdge),
        "RhiProceduralSkyPass atmo sampler (linear, clamp)");

    if (cubemapTexture == nullptr || environmentTexture == nullptr || atmoTexture == nullptr ||
        placeholderCloudLayer == nullptr || placeholderUavLayer == nullptr ||
        skySampler == nullptr || atmoSampler == nullptr)
    {
        return false;
    }

    // Initialize all procedural-sky textures into their declared initialState on the graphics
    // queue before any frame renders. Otherwise, when skyType != SKY_TYPE_PROCEDURAL, async
    // compute (Phase 1b) can be the first command list to touch cubemapTexture, transitioning it
    // on CommandQueue::Compute and marking NVRHI's stateInitialized=true while the concurrent
    // graphics command list (rtPrimaryPass) reads it without waiting (VUID-vkCmdDraw-None-09600).
    nvrhi::CommandListHandle initList = device->createCommandList();
    if (initList == nullptr)
    {
        return false;
    }
    initList->open();
    const nvrhi::Color zeroColor(0.0f, 0.0f, 0.0f, 0.0f);
    initList->clearTextureFloat(cubemapTexture, nvrhi::AllSubresources, zeroColor);
    initList->clearTextureFloat(environmentTexture, nvrhi::AllSubresources, zeroColor);
    initList->clearTextureFloat(atmoTexture, nvrhi::AllSubresources, zeroColor);
    initList->clearTextureFloat(placeholderUavLayer, nvrhi::AllSubresources, zeroColor);
    const uint16_t zeroTexel[4] = { 0u, 0u, 0u, 0u };
    for (uint32_t face = 0u; face < CUBEMAP_FACE_COUNT; face++)
    {
        initList->writeTexture(placeholderCloudLayer, face, 0u, zeroTexel, sizeof(zeroTexel));
    }
    initList->close();
    device->executeCommandList(initList, nvrhi::CommandQueue::Graphics);
    device->waitForIdle();
    return true;
}

bool RhiProceduralSkyPass::CreateFrameResources()
{
    for (uint32_t frameIndex = 0; frameIndex < MAX_FRAMES_IN_FLIGHT; frameIndex++)
    {
        paramsBuffers[frameIndex] = CreateParamsBuffer(
            device, "RhiProceduralSkyPass params " + std::to_string(frameIndex));
        atmoParamsBuffers[frameIndex] = CreateParamsBuffer(
            device, "RhiProceduralSkyPass atmo params " + std::to_string(frameIndex));
        if (paramsBuffers[frameIndex] == nullptr || atmoParamsBuffers[frameIndex] == nullptr)
        {
            return false;
        }

        const SkyBindingInputs skyInputs = {
            skyLayout, cubemapTexture, paramsBuffers[frameIndex], environmentTexture,
            cloudLayerReal ? cloudLayerTexture : placeholderCloudLayer.Get(),
            cloudLayerSampler, atmoTexture, atmoSampler
        };
        const SkyBindingInputs atmoInputs = {
            skyLayout, atmoTexture, atmoParamsBuffers[frameIndex], placeholderUavLayer,
            placeholderCloudLayer, atmoSampler, placeholderCloudLayer, atmoSampler
        };
        skySets[frameIndex] = CreateSkyBindingSet(device, skyInputs);
        atmoSets[frameIndex] = CreateSkyBindingSet(device, atmoInputs);
        if (skySets[frameIndex] == nullptr || atmoSets[frameIndex] == nullptr)
        {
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
        LogMessage(print, "Warning: RHI: the procedural-sky pass needs a valid RHI device and frame context");
        return false;
    }

    skyShader = rhi::loadShader(device, shaderFolderPath + SKY_SHADER_FILE_NAME,
                                nvrhi::ShaderType::Compute, SKY_SHADER_FILE_NAME);
    skyLayout = skyShader != nullptr ? CreateSkyBindingLayout(device) : nullptr;
    if (skyShader == nullptr || skyLayout == nullptr || !CreateTexturesAndSamplers())
    {
        LogMessage(print, "Warning: RHI: failed to initialize procedural-sky shader or textures");
        return false;
    }

    nvrhi::ComputePipelineDesc pipeDesc;
    pipeDesc.setComputeShader(skyShader);
    pipeDesc.addBindingLayout(skyLayout);
    skyPipeline = rhi::createComputePipeline(device, pipeDesc, "RhiProceduralSkyPass compute");

    cloudLayerTexture = pCloudLayer;
    cloudLayerSampler = pCloudLayerSampler != nullptr ? pCloudLayerSampler : skySampler.Get();
    cloudLayerReal = pCloudLayer != nullptr;

    if (skyPipeline == nullptr || !CreateFrameResources())
    {
        LogMessage(print, "Warning: RHI: failed to create procedural-sky pipeline or binding sets");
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
        const SkyBindingInputs skyInputs = {
            skyLayout, cubemapTexture, paramsBuffers[frame], environmentTexture,
            pTexture, pSampler, atmoTexture, atmoSampler
        };
        nextSets[frame] = CreateSkyBindingSet(device, skyInputs);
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
    skyValid = false;
}

RhiProceduralSkyPass::Params RhiProceduralSkyPass::SanitizeParams(const Params &inParams, bool cloudLayerReal)
{
    Params params = inParams;
    for (size_t i = 0; i < std::size(params.faceBasis); ++i)
    {
        params.faceBasis[i][3] = 0.0f;
    }

    if (!cloudLayerReal)
    {
        params.cloudParams[3] = 0.0f;
    }

    if (params.cloudParams[3] <= 0.5f || params.skyParams[1] <= 0.0f)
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

    if (params.starParams[0] <= 0.5f || params.starParams[1] <= 0.0f ||
        params.starParams[2] <= 0.0f || params.sunDirection[2] >= 0.08f)
    {
        params.starParams[3] = 0.0f;
    }

    return params;
}

RhiProceduralSkyPass::UpdatePlan RhiProceduralSkyPass::PlanUpdate(const Params &sanitized,
                                                                  const Params &lastParams,
                                                                  const Params &lastAtmoParams,
                                                                  bool atmoValid,
                                                                  bool skyValid,
                                                                  const CloudSlice &cloudSlice)
{
    UpdatePlan plan;
    const bool aaaMode = sanitized.skyTint[3] > 0.5f;
    plan.bakeAtmosphere = !atmoValid || (aaaMode && !AtmosphereParamsEqual(sanitized, lastAtmoParams));

    const bool structuralDirty = !skyValid || plan.bakeAtmosphere ||
                                 !SkyStructuralParamsEqual(sanitized, lastParams);
    if (structuralDirty)
    {
        plan.updateSky = true;
        plan.faceOffset = 0u;
        plan.faceCount = CUBEMAP_FACE_COUNT;
        return plan;
    }

    if (cloudSlice.updated && cloudSlice.faceCount > 0u && cloudSlice.faceOffset < CUBEMAP_FACE_COUNT)
    {
        plan.updateSky = true;
        plan.faceOffset = cloudSlice.faceOffset;
        plan.faceCount = std::min(cloudSlice.faceCount, CUBEMAP_FACE_COUNT - cloudSlice.faceOffset);
    }

    return plan;
}

void RhiProceduralSkyPass::Render(nvrhi::ICommandList *pCommandList,
                                  uint32_t frameIndex,
                                  const Params &inParams,
                                  bool cloudsUpdated)
{
    const CloudSlice slice = {
        cloudsUpdated,
        0u,
        cloudsUpdated ? CUBEMAP_FACE_COUNT : 0u
    };
    Render(pCommandList, frameIndex, inParams, slice);
}

void RhiProceduralSkyPass::Render(nvrhi::ICommandList *pCommandList,
                                  uint32_t frameIndex,
                                  const Params &inParams,
                                  const CloudSlice &cloudSlice)
{
    if (!created || pCommandList == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    const Params params = SanitizeParams(inParams, cloudLayerReal);
    const UpdatePlan plan = PlanUpdate(params, lastParams, lastAtmoParams, atmoValid, skyValid, cloudSlice);
    if (!plan.bakeAtmosphere && !plan.updateSky)
    {
        return;
    }

    if (plan.bakeAtmosphere)
    {
        Params atmoGpuParams = params;
        atmoGpuParams.faceBasis[0][3] = 0.0f;
        atmoGpuParams.faceBasis[1][3] = 1.0f;
        rhi::writeBuffer(pCommandList, atmoParamsBuffers[frameIndex], &atmoGpuParams, sizeof(atmoGpuParams));

        nvrhi::ComputeState state;
        state.setPipeline(skyPipeline);
        state.addBindingSet(atmoSets[frameIndex]);
        pCommandList->setComputeState(state);

        const uint32_t atmoGroups = (ATMO_CUBEMAP_SIZE + SKY_GROUP_SIZE - 1u) / SKY_GROUP_SIZE;
        pCommandList->dispatch(atmoGroups, atmoGroups, CUBEMAP_FACE_COUNT);
        pCommandList->setTextureState(atmoTexture, nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::NonPixelShaderResource);
        lastAtmoParams = params;
        atmoValid = true;
    }

    if (plan.updateSky)
    {
        Params skyGpuParams = params;
        skyGpuParams.faceBasis[0][3] = float(plan.faceOffset);
        skyGpuParams.faceBasis[1][3] = 0.0f;
        rhi::writeBuffer(pCommandList, paramsBuffers[frameIndex], &skyGpuParams, sizeof(skyGpuParams));

        nvrhi::ComputeState state;
        state.setPipeline(skyPipeline);
        state.addBindingSet(skySets[frameIndex]);
        pCommandList->setComputeState(state);

        const uint32_t skyGroups = (CUBEMAP_SIZE + SKY_GROUP_SIZE - 1u) / SKY_GROUP_SIZE;
        pCommandList->dispatch(skyGroups, skyGroups, plan.faceCount);

        rhi::generateCubemapLayerMips(pCommandList, cubemapTexture, plan.faceOffset, plan.faceCount,
                                      nvrhi::ResourceStates::NonPixelShaderResource);
        rhi::generateCubemapLayerMips(pCommandList, environmentTexture, plan.faceOffset, plan.faceCount,
                                      nvrhi::ResourceStates::NonPixelShaderResource);
        lastParams = params;
        skyValid = true;
    }
}
