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

#include "RhiLightShaftVolumePass.h"

#include "RhiFrameContext.h"
#include "RhiPipeline.h"
#include "RhiResources.h"
#include "RhiTextureSource.h"
#include "RhiTextureTable.h"

#include "../Framebuffers.h"
#include "../Generated/ShaderCommonC.h"
#include "../VolumetricSmoke.h"

#include <algorithm>
#include <cstring>
#include <string>

namespace qray
{

namespace
{

constexpr const char *VOLUME_SHADER_FILE_NAME = "CmLightShaftVolume.comp.spv";
constexpr const char *VOLUME_SUBMERGED_SHADER_FILE_NAME = "CmLightShaftVolumeSubmerged.comp.spv";
constexpr const char *DRY_FROXEL_SHADER_FILE_NAME = "CmTransparencyFroxels.comp.spv";
constexpr const char *PREFIX_SHADER_FILE_NAME = "CmLightShaftPrefix.comp.spv";
constexpr const char *ASSIGN_SHADER_FILE_NAME = "CmLightShaftAssign.comp.spv";
constexpr const char *DEPTH_BOUNDS_SHADER_FILE_NAME = "CmLightShaftDepthBounds.comp.spv";

void LogMessage(const RhiLightShaftVolumePass::PrintFunction &print, const char *pMessage)
{
    if (print)
    {
        print(pMessage);
    }
}

nvrhi::BufferHandle CreateUavStructuredBuffer(nvrhi::IDevice *pDevice,
                                              uint64_t byteSize,
                                              uint32_t stride,
                                              const std::string &debugName)
{
    nvrhi::BufferDesc desc;
    desc.byteSize = byteSize;
    desc.structStride = stride;
    desc.canHaveUAVs = true;
    desc.keepInitialState = true;
    desc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    desc.debugName = debugName;
    return rhi::createBuffer(pDevice, desc, desc.debugName);
}

nvrhi::BindingSetHandle CreateSingleTextureUavSet(nvrhi::IDevice *pDevice,
                                                  nvrhi::IBindingLayout *pLayout,
                                                  nvrhi::ITexture *pTexture)
{
    nvrhi::BindingSetDesc desc;
    desc.addItem(nvrhi::BindingSetItem::Texture_UAV(
        0, pTexture, nvrhi::Format::RGBA16_FLOAT, nvrhi::TextureSubresourceSet(),
        nvrhi::TextureDimension::Texture3D));
    return pDevice->createBindingSet(desc, pLayout);
}

}

RhiLightShaftVolumePass::RhiLightShaftVolumePass() = default;

RhiLightShaftVolumePass::~RhiLightShaftVolumePass() = default;

bool RhiLightShaftVolumePass::LoadShaders()
{
    volumeShader = rhi::loadShader(device, shaderFolderPath + VOLUME_SHADER_FILE_NAME,
                                   nvrhi::ShaderType::Compute, "RhiLightShaftVolumePass shader");
    volumeSubmergedShader = rhi::loadShader(device, shaderFolderPath + VOLUME_SUBMERGED_SHADER_FILE_NAME,
                                            nvrhi::ShaderType::Compute, "RhiLightShaftVolumePass submerged shader");
    dryFroxelShader = rhi::loadShader(device, shaderFolderPath + DRY_FROXEL_SHADER_FILE_NAME,
                                      nvrhi::ShaderType::Compute, "RhiLightShaftVolumePass dry froxel shader");
    prefixShader = rhi::loadShader(device, shaderFolderPath + PREFIX_SHADER_FILE_NAME,
                                   nvrhi::ShaderType::Compute, "RhiLightShaftVolumePass prefix shader");
    assignShader = rhi::loadShader(device, shaderFolderPath + ASSIGN_SHADER_FILE_NAME,
                                   nvrhi::ShaderType::Compute, "RhiLightShaftVolumePass assign shader");
    depthBoundsShader = rhi::loadShader(device, shaderFolderPath + DEPTH_BOUNDS_SHADER_FILE_NAME,
                                        nvrhi::ShaderType::Compute, "RhiLightShaftVolumePass depth bounds shader");
    if (volumeShader == nullptr || volumeSubmergedShader == nullptr || dryFroxelShader == nullptr ||
        prefixShader == nullptr || assignShader == nullptr || depthBoundsShader == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to load the light-shaft volume shader");
        return false;
    }

    return true;
}

bool RhiLightShaftVolumePass::CreateBindingLayouts()
{
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::All;
        desc.addItem(nvrhi::BindingLayoutItem::RayTracingAccelStruct(0));
        tlasLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setConstantBufferOffset(0)
                                   .setShaderResourceOffset(0)
                                   .setSamplerOffset(0)
                                   .setUnorderedAccessViewOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(1));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(2));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(3));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(4));
        desc.addItem(nvrhi::BindingLayoutItem::Sampler(5));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(6));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(7));
        paramsLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setConstantBufferOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(0));
        uniformLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setUnorderedAccessViewOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(0));
        volumeLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setShaderResourceOffset(0)
                                   .setUnorderedAccessViewOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(1));
        prefixLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setUnorderedAccessViewOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(0));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(1));
        assignLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setShaderResourceOffset(0)
                                   .setUnorderedAccessViewOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(1));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(2));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(3));
        desc.addItem(nvrhi::BindingLayoutItem::PushConstants(0, sizeof(uint32_t)));
        depthBoundsLayout = device->createBindingLayout(desc);
    }

    if (!CreateSmokeLayouts())
    {
        LogMessage(print, "Warning: RHI: failed to create smoke layouts for light-shaft volume pass");
        return false;
    }

    sampler = rhi::createSampler(device, nvrhi::SamplerDesc()
                                             .setMinFilter(true)
                                             .setMagFilter(true)
                                             .setMipFilter(true)
                                             .setAllAddressModes(nvrhi::SamplerAddressMode::Clamp),
                                 "RhiLightShaftVolumePass sampler");

    if (tlasLayout == nullptr || paramsLayout == nullptr || uniformLayout == nullptr ||
        volumeLayout == nullptr || prefixLayout == nullptr || assignLayout == nullptr ||
        depthBoundsLayout == nullptr || sampler == nullptr ||
        !cloudShadowBinding.Create(device, frameContext, nvrhi::ShaderType::Compute))
    {
        LogMessage(print, "Warning: RHI: failed to create a light-shaft volume binding layout");
        return false;
    }

    return true;
}

bool RhiLightShaftVolumePass::CreatePipelines()
{
    if (textureTable == nullptr || textureTable->GetLayout() == nullptr || lightLayout == nullptr)
    {
        LogMessage(print, "Warning: RHI: the light-shaft volume pass requires texture and light layouts");
        return false;
    }

    {
        nvrhi::ComputePipelineDesc desc;
        desc.setComputeShader(volumeShader);
        desc.addBindingLayout(tlasLayout);
        desc.addBindingLayout(paramsLayout);
        desc.addBindingLayout(uniformLayout);
        desc.addBindingLayout(volumeLayout);
        desc.addBindingLayout(textureTable->GetLayout());
        desc.addBindingLayout(lightLayout);
        desc.addBindingLayout(cloudShadowBinding.GetLayout());
        desc.addBindingLayout(smokeVolumeLayout);
        volumePipeline = rhi::createComputePipeline(device, desc, "RhiLightShaftVolumePass");

        desc.setComputeShader(volumeSubmergedShader);
        volumeSubmergedPipeline = rhi::createComputePipeline(device, desc, "RhiLightShaftVolumePass submerged");

        desc.setComputeShader(dryFroxelShader);
        dryFroxelPipeline = rhi::createComputePipeline(device, desc, "RhiLightShaftVolumePass dry froxels");
    }

    {
        nvrhi::ComputePipelineDesc desc;
        desc.setComputeShader(prefixShader);
        desc.addBindingLayout(prefixLayout);
        desc.addBindingLayout(uniformLayout);
        desc.addBindingLayout(paramsLayout);
        prefixPipeline = rhi::createComputePipeline(device, desc, "RhiLightShaftVolumePass prefix");
    }

    {
        nvrhi::ComputePipelineDesc desc;
        desc.setComputeShader(assignShader);
        desc.addBindingLayout(paramsLayout);
        desc.addBindingLayout(assignLayout);
        desc.addBindingLayout(uniformLayout);
        desc.addBindingLayout(tlasLayout);
        desc.addBindingLayout(smokeAssignLayout);
        assignPipeline = rhi::createComputePipeline(device, desc, "RhiLightShaftVolumePass assign");
    }

    {
        nvrhi::ComputePipelineDesc desc;
        desc.setComputeShader(depthBoundsShader);
        desc.addBindingLayout(depthBoundsLayout);
        desc.addBindingLayout(uniformLayout);
        desc.addBindingLayout(tlasLayout);
        depthBoundsPipeline = rhi::createComputePipeline(device, desc, "RhiLightShaftVolumePass depth bounds");
    }

    if (volumePipeline == nullptr || volumeSubmergedPipeline == nullptr || dryFroxelPipeline == nullptr ||
        prefixPipeline == nullptr || assignPipeline == nullptr || depthBoundsPipeline == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the light-shaft volume pipeline");
        return false;
    }

    return true;
}

bool RhiLightShaftVolumePass::Create(nvrhi::IDevice *pDevice,
                                     rhi::RhiFrameContext *pFrameContext,
                                     rhi::RhiTextureTable *pTextureTable,
                                     nvrhi::IBindingLayout *pLightLayout,
                                     const char *pShaderFolderPath,
                                     PrintFunction pfnPrint)
{
    if (created)
    {
        return true;
    }

    device = pDevice;
    frameContext = pFrameContext;
    textureTable = pTextureTable;
    lightLayout = pLightLayout;
    shaderFolderPath = pShaderFolderPath != nullptr ? pShaderFolderPath : "";
    print = std::move(pfnPrint);

    if (device == nullptr || frameContext == nullptr || !frameContext->IsCreated())
    {
        LogMessage(print, "Warning: RHI: the light-shaft volume pass needs a device and frame context");
        return false;
    }

    if (!LoadShaders() || !CreateBindingLayouts() || !CreatePipelines())
    {
        return false;
    }

    // 3D volume targets (90-448 MiB depending on quality) are allocated lazily on the first
    // active Render() so disabled or unused light shafts consume zero 3D target VRAM.
    created = true;
    return true;
}

void RhiLightShaftVolumePass::ReleaseTargets()
{
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        RetireDryDepthBoundsSlot(i);
    }

    if (!targetsAllocated)
    {
        return;
    }

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        RetireTarget(targets[i]);
    }

    volumeSizeX = 0;
    volumeSizeY = 0;
    volumeSizeZ = 0;
    targetsAllocated = false;
    historyReset = true;
}

void RhiLightShaftVolumePass::RetireTarget(Target &target)
{
    if (frameContext != nullptr)
    {
        frameContext->Retire(std::move(target.uavSet));
        frameContext->Retire(std::move(target.integratedUavSet));
        frameContext->Retire(std::move(target.prefixSet));
        frameContext->Retire(std::move(target.paramsSet));
        frameContext->Retire(std::move(target.assignSet));
        frameContext->Retire(std::move(target.depthBoundsSet));
        frameContext->Retire(std::move(target.uniformSet));
        frameContext->Retire(std::move(target.tlasSet));
        frameContext->Retire(std::move(target.smokeAssignSet));
        frameContext->Retire(std::move(target.smokeVolumeSet));
        frameContext->Retire(std::move(target.texture));
        frameContext->Retire(std::move(target.integratedTexture));
        frameContext->Retire(std::move(target.depthBoundsTexture));
        frameContext->Retire(std::move(target.depthWorldTexture));
        frameContext->Retire(std::move(target.primaryToReflRefrTexture));
        frameContext->Retire(std::move(target.paramsBuffer));
        frameContext->Retire(std::move(target.lightListBuffer));
        frameContext->Retire(std::move(target.smokeListBuffer));
        frameContext->Retire(std::move(target.sunVisibilityBuffer));
        frameContext->Retire(std::move(target.rayCounterBuffer));
    }

    target = {};
}

bool RhiLightShaftVolumePass::AllocateTargetResources(uint32_t slotIndex, uint32_t lightListEntries)
{
    Target &target = targets[slotIndex];

    nvrhi::TextureDesc textureDesc;
    textureDesc.dimension = nvrhi::TextureDimension::Texture3D;
    textureDesc.format = nvrhi::Format::RGBA16_FLOAT;
    textureDesc.width = volumeSizeX;
    textureDesc.height = volumeSizeY;
    textureDesc.depth = volumeSizeZ;
    textureDesc.mipLevels = 1;
    textureDesc.isUAV = true;
    textureDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    textureDesc.keepInitialState = true;

    const std::string prefix = "RhiLightShaftVolumePass slot " + std::to_string(slotIndex);
    target.texture = rhi::createTexture(device, textureDesc, prefix + " inject");
    target.integratedTexture = rhi::createTexture(device, textureDesc, prefix + " integrated");

    nvrhi::TextureDesc depthBoundsDesc;
    depthBoundsDesc.dimension = nvrhi::TextureDimension::Texture2D;
    depthBoundsDesc.format = nvrhi::Format::RG32_FLOAT;
    depthBoundsDesc.width = volumeSizeX;
    depthBoundsDesc.height = volumeSizeY;
    depthBoundsDesc.mipLevels = 1;
    depthBoundsDesc.isUAV = true;
    depthBoundsDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    depthBoundsDesc.keepInitialState = true;
    target.depthBoundsTexture = rhi::createTexture(device, depthBoundsDesc, prefix + " depth bounds");

    if (target.texture == nullptr || target.integratedTexture == nullptr ||
        target.depthBoundsTexture == nullptr)
    {
        return false;
    }

    nvrhi::BufferDesc bufferDesc;
    bufferDesc.isConstantBuffer = true;
    bufferDesc.byteSize = sizeof(Params);
    bufferDesc.initialState = nvrhi::ResourceStates::ConstantBuffer;
    bufferDesc.keepInitialState = true;
    bufferDesc.debugName = prefix + " params";
    target.paramsBuffer = rhi::createBuffer(device, bufferDesc, bufferDesc.debugName);

    target.lightListBuffer = CreateUavStructuredBuffer(
        device, uint64_t(lightListEntries) * sizeof(uint32_t), sizeof(uint32_t), prefix + " light list");
    const uint32_t smokeListEntries =
        (1u + SMOKE_FROXEL_CLUSTER_MAX_PUFFS) * LIGHT_LIST_MAX_CLUSTERS;
    target.smokeListBuffer = CreateUavStructuredBuffer(
        device, uint64_t(smokeListEntries) * sizeof(uint32_t), sizeof(uint32_t), prefix + " smoke list");
    target.sunVisibilityBuffer = CreateUavStructuredBuffer(
        device, uint64_t(LIGHT_LIST_MAX_CLUSTERS) * sizeof(float), sizeof(float), prefix + " sun visibility");
    target.rayCounterBuffer = CreateUavStructuredBuffer(
        device, sizeof(uint32_t), sizeof(uint32_t), prefix + " ray counter");

    return target.paramsBuffer != nullptr && target.lightListBuffer != nullptr &&
           target.smokeListBuffer != nullptr && target.sunVisibilityBuffer != nullptr &&
           target.rayCounterBuffer != nullptr;
}

bool RhiLightShaftVolumePass::CreateTargetBindingSets(uint32_t slotIndex)
{
    Target &target = targets[slotIndex];
    const uint32_t previous = (slotIndex + 1) % MAX_FRAMES_IN_FLIGHT;

    target.uavSet = CreateSingleTextureUavSet(device, volumeLayout, target.texture);
    target.integratedUavSet = CreateSingleTextureUavSet(device, volumeLayout, target.integratedTexture);

    nvrhi::BindingSetDesc prefixSetDesc;
    prefixSetDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, target.texture));
    prefixSetDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
        1, target.integratedTexture, nvrhi::Format::RGBA16_FLOAT, nvrhi::TextureSubresourceSet(),
        nvrhi::TextureDimension::Texture3D));
    target.prefixSet = device->createBindingSet(prefixSetDesc, prefixLayout);

    nvrhi::BindingSetDesc paramsSetDesc;
    paramsSetDesc.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, target.paramsBuffer));
    paramsSetDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(1, targets[previous].texture));
    paramsSetDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(2, target.lightListBuffer));
    paramsSetDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(3, target.rayCounterBuffer));
    paramsSetDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(4, target.sunVisibilityBuffer));
    paramsSetDesc.addItem(nvrhi::BindingSetItem::Sampler(5, sampler));
    paramsSetDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(6, target.depthBoundsTexture));
    paramsSetDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(7, targets[previous].depthBoundsTexture));
    target.paramsSet = device->createBindingSet(paramsSetDesc, paramsLayout);

    nvrhi::BindingSetDesc assignSetDesc;
    assignSetDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(0, target.lightListBuffer));
    assignSetDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(1, target.sunVisibilityBuffer));
    target.assignSet = device->createBindingSet(assignSetDesc, assignLayout);

    target.depthBoundsSet = nullptr;
    target.depthWorldTexture = nullptr;
    target.primaryToReflRefrTexture = nullptr;
    target.depthWorldHandle = 0;
    target.primaryToReflRefrHandle = 0;
    target.depthWorldWidth = 0;
    target.depthWorldHeight = 0;
    target.occluderDepthTexture = nullptr;
    target.occluderDepthHandle = 0;
    target.uniformSet = nullptr;
    target.uniformBuffer = nullptr;
    target.tlasSet = nullptr;
    target.topLevel = nullptr;
    target.smokeAssignSet = nullptr;
    target.smokeVolumeSet = nullptr;
    target.boundSmokePuffBuffer = nullptr;
    target.boundSmokeLitBuffer = nullptr;
    target.boundSmokeNoise3D = nullptr;
    target.boundSmokeSampler = nullptr;

    return target.uavSet != nullptr && target.integratedUavSet != nullptr &&
           target.prefixSet != nullptr && target.paramsSet != nullptr &&
           target.assignSet != nullptr && target.smokeListBuffer != nullptr;
}

bool RhiLightShaftVolumePass::CreateVolumeTargets()
{
    const uint32_t lightListEntries =
        (1u + LIGHT_LIST_CAPACITY) * LIGHT_LIST_MAX_CLUSTERS;

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        RetireTarget(targets[i]);
        if (!AllocateTargetResources(i, lightListEntries))
        {
            for (uint32_t j = 0; j < MAX_FRAMES_IN_FLIGHT; j++)
            {
                RetireTarget(targets[j]);
            }
            return false;
        }
    }

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        if (!CreateTargetBindingSets(i))
        {
            for (uint32_t j = 0; j < MAX_FRAMES_IN_FLIGHT; j++)
            {
                RetireTarget(targets[j]);
            }
            return false;
        }
    }

    historyReset = true;
    depthBoundsCleared = false;
    return true;
}

bool RhiLightShaftVolumePass::PrepareUniformBinding(nvrhi::BindingSetHandle &setHandle,
                                                    nvrhi::IBuffer *&cachedBuffer,
                                                    nvrhi::IBuffer *pUniformBuffer)
{
    if (setHandle != nullptr && cachedBuffer == pUniformBuffer)
    {
        return true;
    }

    if (pUniformBuffer == nullptr)
    {
        return false;
    }

    if (setHandle != nullptr)
    {
        frameContext->Retire(setHandle);
    }
    setHandle = nullptr;

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, pUniformBuffer));
    setHandle = device->createBindingSet(setDesc, uniformLayout);
    if (setHandle == nullptr)
    {
        return false;
    }

    cachedBuffer = pUniformBuffer;
    return true;
}

bool RhiLightShaftVolumePass::PrepareTlasBinding(nvrhi::BindingSetHandle &setHandle,
                                                 nvrhi::rt::IAccelStruct *&cachedTopLevel,
                                                 nvrhi::rt::IAccelStruct *pTopLevel)
{
    if (pTopLevel == nullptr)
    {
        return false;
    }

    if (setHandle != nullptr && cachedTopLevel == pTopLevel)
    {
        return true;
    }

    if (setHandle != nullptr)
    {
        frameContext->Retire(setHandle);
    }
    setHandle = nullptr;

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::RayTracingAccelStruct(0, pTopLevel));
    setHandle = device->createBindingSet(setDesc, tlasLayout);
    if (setHandle == nullptr)
    {
        return false;
    }

    cachedTopLevel = pTopLevel;
    return true;
}

bool RhiLightShaftVolumePass::PrepareUniformSet(Target &target, nvrhi::IBuffer *pUniformBuffer)
{
    return PrepareUniformBinding(target.uniformSet, target.uniformBuffer, pUniformBuffer);
}

bool RhiLightShaftVolumePass::PrepareTlasSet(Target &target, nvrhi::rt::IAccelStruct *pTopLevel)
{
    return PrepareTlasBinding(target.tlasSet, target.topLevel, pTopLevel);
}

bool RhiLightShaftVolumePass::EnsureVolumeSize(const Params &params)
{
    const uint32_t requestedX = std::clamp(params.volumeSizeX, 32u, MAX_VOLUME_SIZE_X);
    const uint32_t requestedY = std::clamp(params.volumeSizeY, 32u, MAX_VOLUME_SIZE_Y);
    const uint32_t requestedZ = std::clamp(params.volumeSizeZ, 16u, MAX_VOLUME_SIZE_Z);

    if (targetsAllocated &&
        requestedX == volumeSizeX && requestedY == volumeSizeY && requestedZ == volumeSizeZ)
    {
        return true;
    }

    volumeSizeX = requestedX;
    volumeSizeY = requestedY;
    volumeSizeZ = requestedZ;
    targetsAllocated = CreateVolumeTargets();
    if (!targetsAllocated)
    {
        LogMessage(print, "Warning: RHI: failed to create a light-shaft volume target");
        volumeSizeX = 0;
        volumeSizeY = 0;
        volumeSizeZ = 0;
        return false;
    }
    return true;
}

bool RhiLightShaftVolumePass::IsTargetReady(const Target &target) const
{
    return target.texture != nullptr && target.integratedTexture != nullptr &&
           target.depthBoundsTexture != nullptr && target.uavSet != nullptr &&
           target.paramsSet != nullptr && target.assignSet != nullptr &&
           target.smokeListBuffer != nullptr;
}

void RhiLightShaftVolumePass::RetireDepthBoundsResources(Target &target)
{
    if (frameContext != nullptr)
    {
        frameContext->Retire(std::move(target.depthBoundsSet));
        frameContext->Retire(std::move(target.depthWorldTexture));
        frameContext->Retire(std::move(target.primaryToReflRefrTexture));
    }
    target.depthBoundsSet = nullptr;
    target.depthWorldTexture = nullptr;
    target.primaryToReflRefrTexture = nullptr;
    target.depthWorldHandle = 0;
    target.primaryToReflRefrHandle = 0;
    target.depthWorldWidth = 0;
    target.depthWorldHeight = 0;
    target.occluderDepthTexture = nullptr;
    target.occluderDepthHandle = 0;
}

static bool FetchDepthBoundsEngineImage(const RhiLightShaftVolumePass::DepthBoundsInput &depthBounds,
                                        FramebufferImageIndex imageIndex,
                                        uint32_t frameIndex,
                                        uint64_t &outHandle,
                                        uint64_t &outView,
                                        VkFormat &outFormat,
                                        VkExtent2D &outExtent)
{
    const ResolutionState resolutionState = { depthBounds.renderWidth, depthBounds.renderHeight, 0, 0 };
    const auto [image, view, format, extent] =
        depthBounds.framebuffers->GetImageHandles(imageIndex, frameIndex, resolutionState);
    outHandle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(image));
    outView = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(view));
    outFormat = format;
    outExtent = extent;
    return outHandle != 0 && extent.width == depthBounds.renderWidth && extent.height == depthBounds.renderHeight;
}

bool RhiLightShaftVolumePass::BuildDepthBoundsSet(Target &target,
                                                   uint32_t frameIndex,
                                                   const DepthBoundsInput &depthBounds,
                                                   nvrhi::ITexture *pEffectiveOccluder)
{
    uint64_t depthHandle = 0;
    uint64_t depthView = 0;
    VkFormat depthFormat = VK_FORMAT_UNDEFINED;
    VkExtent2D depthExtent = {};
    uint64_t primaryHandle = 0;
    uint64_t primaryView = 0;
    VkFormat primaryFormat = VK_FORMAT_UNDEFINED;
    VkExtent2D primaryExtent = {};
    if (!FetchDepthBoundsEngineImage(depthBounds, FB_IMAGE_INDEX_DEPTH_WORLD, frameIndex,
                                     depthHandle, depthView, depthFormat, depthExtent) ||
        !FetchDepthBoundsEngineImage(depthBounds, FB_IMAGE_INDEX_PRIMARY_TO_REFL_REFR, frameIndex,
                                     primaryHandle, primaryView, primaryFormat, primaryExtent))
    {
        return false;
    }

    const uint64_t occluderHandle =
        pEffectiveOccluder->getNativeObject(nvrhi::ObjectTypes::VK_Image).integer;
    if (target.depthWorldHandle == depthHandle && target.depthWorldWidth == depthExtent.width &&
        target.depthWorldHeight == depthExtent.height && target.depthWorldTexture != nullptr &&
        target.primaryToReflRefrHandle == primaryHandle && target.primaryToReflRefrTexture != nullptr &&
        target.occluderDepthTexture == pEffectiveOccluder && target.occluderDepthHandle == occluderHandle &&
        target.depthBoundsSet != nullptr)
    {
        return true;
    }

    RetireDepthBoundsResources(target);
    const std::string slotSuffix = " frame " + std::to_string(frameIndex);
    target.depthWorldTexture = rhi::wrapEngineStorageImage(
        device, depthHandle, depthView, depthFormat, depthExtent.width, depthExtent.height,
        "RhiLightShaftVolumePass depthWorld" + slotSuffix);
    target.primaryToReflRefrTexture = rhi::wrapEngineStorageImage(
        device, primaryHandle, primaryView, primaryFormat, primaryExtent.width, primaryExtent.height,
        "RhiLightShaftVolumePass primaryToReflRefr" + slotSuffix);
    if (target.depthWorldTexture == nullptr || target.primaryToReflRefrTexture == nullptr)
    {
        RetireDepthBoundsResources(target);
        return false;
    }

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, target.depthWorldTexture));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
        1, target.depthBoundsTexture, nvrhi::Format::RG32_FLOAT, nvrhi::TextureSubresourceSet(),
        nvrhi::TextureDimension::Texture2D));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(2, pEffectiveOccluder));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(3, target.primaryToReflRefrTexture));
    target.depthBoundsSet = device->createBindingSet(setDesc, depthBoundsLayout);
    if (target.depthBoundsSet == nullptr)
    {
        RetireDepthBoundsResources(target);
        return false;
    }

    target.depthWorldHandle = depthHandle;
    target.primaryToReflRefrHandle = primaryHandle;
    target.depthWorldWidth = depthExtent.width;
    target.depthWorldHeight = depthExtent.height;
    target.occluderDepthTexture = pEffectiveOccluder;
    target.occluderDepthHandle = occluderHandle;
    return true;
}

bool RhiLightShaftVolumePass::PrepareDepthBoundsSet(Target &target,
                                                    uint32_t frameIndex,
                                                    const DepthBoundsInput &depthBounds)
{
    nvrhi::ITexture *pEffectiveOccluder =
        depthBounds.occluderDepth != nullptr ? depthBounds.occluderDepth : dummyOccluderDepthTexture.Get();
    if (depthBounds.framebuffers == nullptr || depthBounds.renderWidth == 0 ||
        depthBounds.renderHeight == 0 || target.depthBoundsTexture == nullptr || pEffectiveOccluder == nullptr)
    {
        return false;
    }
    return BuildDepthBoundsSet(target, frameIndex, depthBounds, pEffectiveOccluder);
}

void RhiLightShaftVolumePass::EnsureDummySmokeResources(nvrhi::ICommandList *pCommandList)
{
    if (dummySmokePuffBuffer == nullptr)
    {
        nvrhi::BufferDesc desc;
        desc.byteSize = sizeof(VolumetricSmokePuff);
        desc.structStride = sizeof(VolumetricSmokePuff);
        desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
        desc.keepInitialState = true;
        desc.debugName = "RhiLightShaftVolumePass dummy smoke puff";
        dummySmokePuffBuffer = rhi::createBuffer(device, desc, desc.debugName);
    }

    if (dummySmokeLitBuffer == nullptr)
    {
        nvrhi::BufferDesc desc;
        desc.byteSize = sizeof(VolumetricSmokeLit);
        desc.structStride = sizeof(VolumetricSmokeLit);
        desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
        desc.keepInitialState = true;
        desc.debugName = "RhiLightShaftVolumePass dummy smoke lit";
        dummySmokeLitBuffer = rhi::createBuffer(device, desc, desc.debugName);
    }

    if (dummySmokeNoise3D == nullptr)
    {
        nvrhi::TextureDesc desc;
        desc.dimension = nvrhi::TextureDimension::Texture3D;
        desc.format = nvrhi::Format::RGBA8_UNORM;
        desc.width = 1;
        desc.height = 1;
        desc.depth = 1;
        desc.mipLevels = 1;
        desc.isUAV = false;
        desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
        desc.keepInitialState = true;
        dummySmokeNoise3D = rhi::createTexture(device, desc, "RhiLightShaftVolumePass dummy noise3D");
    }

    if (!dummySmokeCleared && pCommandList != nullptr &&
        dummySmokePuffBuffer != nullptr && dummySmokeLitBuffer != nullptr && dummySmokeNoise3D != nullptr)
    {
        const VolumetricSmokePuff zeroPuff{};
        const VolumetricSmokeLit zeroLit{};
        const uint8_t zeroTexel[4] = { 0, 0, 0, 0 };
        rhi::writeBuffer(pCommandList, dummySmokePuffBuffer, &zeroPuff, sizeof(zeroPuff));
        rhi::writeBuffer(pCommandList, dummySmokeLitBuffer, &zeroLit, sizeof(zeroLit));
        pCommandList->writeTexture(dummySmokeNoise3D, 0, 0, zeroTexel, 4, 4);
        dummySmokeCleared = true;
    }

    if (dummyOccluderDepthTexture == nullptr)
    {
        nvrhi::TextureDesc desc;
        desc.dimension = nvrhi::TextureDimension::Texture2D;
        desc.format = nvrhi::Format::R32_FLOAT;
        desc.width = 1;
        desc.height = 1;
        desc.mipLevels = 1;
        desc.isUAV = false;
        desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
        desc.keepInitialState = true;
        dummyOccluderDepthTexture = rhi::createTexture(
            device, desc, "RhiLightShaftVolumePass dummy occluderDepth");
    }

    if (!dummyOccluderDepthCleared && pCommandList != nullptr && dummyOccluderDepthTexture != nullptr)
    {
        const float zero = 0.0f;
        pCommandList->writeTexture(dummyOccluderDepthTexture, 0, 0, &zero, sizeof(zero));
        pCommandList->setTextureState(dummyOccluderDepthTexture, nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::NonPixelShaderResource);
        dummyOccluderDepthCleared = true;
    }
}

bool RhiLightShaftVolumePass::CreateSmokeLayouts()
{
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setShaderResourceOffset(0)
                                   .setUnorderedAccessViewOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(1));
        smokeAssignLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setShaderResourceOffset(0)
                                   .setSamplerOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(2));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(3));
        desc.addItem(nvrhi::BindingLayoutItem::Sampler(4));
        smokeVolumeLayout = device->createBindingLayout(desc);
    }

    dummySmokeSampler = rhi::createSampler(device, nvrhi::SamplerDesc()
                                                       .setMinFilter(true)
                                                       .setMagFilter(true)
                                                       .setMipFilter(false)
                                                       .setAllAddressModes(nvrhi::SamplerAddressMode::Repeat),
                                           "RhiLightShaftVolumePass dummy smoke sampler");

    return smokeAssignLayout != nullptr && smokeVolumeLayout != nullptr && dummySmokeSampler != nullptr;
}

RhiLightShaftVolumePass::Params RhiLightShaftVolumePass::FillEffectiveParams(
    const Params &params, bool hasDepthBounds, bool froxelPrepopulated) const
{
    Params effectiveParams = params;
    effectiveParams.depthBoundsEnabled = hasDepthBounds ? 1u : 0u;
    effectiveParams.prevCameraPosition[3] = froxelPrepopulated ? 1.0f : 0.0f;
    effectiveParams.smokePuffCount =
        smokeInput.puffBuffer != nullptr ? std::min(smokeInput.puffCount, MAX_VOLUMETRIC_SMOKE_PUFFS) : 0u;
    effectiveParams.smokeClusterCapacity = SMOKE_FROXEL_CLUSTER_MAX_PUFFS;
    if (effectiveParams.smokeMacroScatteringScale <= 0.0f)
    {
        effectiveParams.smokeMacroScatteringScale = 1.15f;
    }
    if (effectiveParams.smokeMacroExtinctionScale <= 0.0f)
    {
        effectiveParams.smokeMacroExtinctionScale = 1.35f;
    }
    if (effectiveParams.smokeAnisotropyG <= 0.0f)
    {
        effectiveParams.smokeAnisotropyG = 0.38f;
    }
    if (effectiveParams.smokeMultiScatterAtten <= 0.0f)
    {
        effectiveParams.smokeMultiScatterAtten = 0.55f;
    }
    if (effectiveParams.smokeScatterAlbedo <= 0.0f)
    {
        effectiveParams.smokeScatterAlbedo = 0.88f;
    }
    effectiveParams.lightShaftIntensity = std::max(effectiveParams.lightShaftIntensity, 0.0f);
    return effectiveParams;
}

RhiLightShaftVolumePass::ResolvedSmokeBindings RhiLightShaftVolumePass::ResolveSmokeBindings() const
{
    ResolvedSmokeBindings r;
    r.puffs = smokeInput.puffBuffer != nullptr ? smokeInput.puffBuffer : dummySmokePuffBuffer.Get();
    r.lit = smokeInput.litBuffer != nullptr ? smokeInput.litBuffer : dummySmokeLitBuffer.Get();
    r.noise3D = smokeInput.noise3D != nullptr ? smokeInput.noise3D : dummySmokeNoise3D.Get();
    r.noiseSampler = smokeInput.noiseSampler != nullptr ? smokeInput.noiseSampler : dummySmokeSampler.Get();
    return r;
}

bool RhiLightShaftVolumePass::AreSmokeSetsValid(
    const Target &target, const ResolvedSmokeBindings &r) const
{
    if (target.smokeAssignSet == nullptr || target.smokeVolumeSet == nullptr)
    {
        return false;
    }
    return target.boundSmokePuffBuffer == r.puffs &&
           target.boundSmokeLitBuffer == r.lit &&
           target.boundSmokeNoise3D == r.noise3D &&
           target.boundSmokeSampler == r.noiseSampler;
}

bool RhiLightShaftVolumePass::PrepareSmokeSets(Target &target, nvrhi::ICommandList *pCommandList)
{
    EnsureDummySmokeResources(pCommandList);

    const ResolvedSmokeBindings r = ResolveSmokeBindings();
    if (r.puffs == nullptr || r.lit == nullptr || r.noise3D == nullptr || r.noiseSampler == nullptr ||
        target.smokeListBuffer == nullptr)
    {
        return false;
    }

    if (AreSmokeSetsValid(target, r))
    {
        return true;
    }

    frameContext->Retire(std::move(target.smokeAssignSet));
    frameContext->Retire(std::move(target.smokeVolumeSet));

    nvrhi::BindingSetDesc assignDesc;
    assignDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, r.puffs));
    assignDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(1, target.smokeListBuffer));
    target.smokeAssignSet = device->createBindingSet(assignDesc, smokeAssignLayout);

    nvrhi::BindingSetDesc volumeDesc;
    volumeDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, r.puffs));
    volumeDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1, r.lit));
    volumeDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(2, target.smokeListBuffer));
    volumeDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(3, r.noise3D));
    volumeDesc.addItem(nvrhi::BindingSetItem::Sampler(4, r.noiseSampler));
    target.smokeVolumeSet = device->createBindingSet(volumeDesc, smokeVolumeLayout);

    target.boundSmokePuffBuffer = r.puffs;
    target.boundSmokeLitBuffer = r.lit;
    target.boundSmokeNoise3D = r.noise3D;
    target.boundSmokeSampler = r.noiseSampler;

    return target.smokeAssignSet != nullptr && target.smokeVolumeSet != nullptr;
}

void RhiLightShaftVolumePass::ClearDepthBoundsIfNeeded(nvrhi::ICommandList *pCommandList)
{
    if (depthBoundsCleared)
    {
        return;
    }

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        pCommandList->clearTextureFloat(targets[i].depthBoundsTexture, nvrhi::AllSubresources,
                                        nvrhi::Color(0.f, 1e6f, 0.f, 0.f));
        pCommandList->setTextureState(targets[i].depthBoundsTexture, nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::NonPixelShaderResource);
    }
    depthBoundsCleared = true;
}

void RhiLightShaftVolumePass::DispatchDepthBounds(nvrhi::ICommandList *pCommandList,
                                                  Target &target,
                                                  bool hasLiquidGeometry)
{
    pCommandList->beginTrackingTextureState(target.depthWorldTexture, nvrhi::AllSubresources,
                                            nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->beginTrackingTextureState(target.primaryToReflRefrTexture, nvrhi::AllSubresources,
                                            nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->setTextureState(target.depthBoundsTexture, nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::UnorderedAccess);

    nvrhi::ComputeState depthBoundsState;
    depthBoundsState.setPipeline(depthBoundsPipeline);
    depthBoundsState.addBindingSet(target.depthBoundsSet);
    depthBoundsState.addBindingSet(target.uniformSet);
    depthBoundsState.addBindingSet(target.tlasSet);
    pCommandList->setComputeState(depthBoundsState);
    const uint32_t depthBoundsFlags = hasLiquidGeometry ? 1u : 0u;
    pCommandList->setPushConstants(&depthBoundsFlags, sizeof(depthBoundsFlags));
    pCommandList->dispatch(volumeSizeX, volumeSizeY, 1);

    pCommandList->setTextureState(target.depthBoundsTexture, nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setTextureState(target.depthWorldTexture, nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->setTextureState(target.primaryToReflRefrTexture, nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->commitBarriers();
}

bool RhiLightShaftVolumePass::AllocateDryResources()
{
    nvrhi::TextureDesc volDesc;
    volDesc.dimension = nvrhi::TextureDimension::Texture3D;
    volDesc.format = nvrhi::Format::RGBA16_FLOAT;
    volDesc.width = 1;
    volDesc.height = 1;
    volDesc.depth = 1;
    volDesc.mipLevels = 1;
    volDesc.isUAV = true;
    volDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    volDesc.keepInitialState = true;
    dryResources.dummyVolumeTex3D = rhi::createTexture(
        device, volDesc, "RhiLightShaftVolumePass dry dummy volume UAV");

    nvrhi::TextureDesc histDesc = volDesc;
    histDesc.isUAV = false;
    histDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    dryResources.dummyHistoryTex3D = rhi::createTexture(
        device, histDesc, "RhiLightShaftVolumePass dry dummy history");

    nvrhi::TextureDesc dbDesc;
    dbDesc.dimension = nvrhi::TextureDimension::Texture2D;
    dbDesc.format = nvrhi::Format::RG32_FLOAT;
    dbDesc.width = 1;
    dbDesc.height = 1;
    dbDesc.mipLevels = 1;
    dbDesc.isUAV = false;
    dbDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    dbDesc.keepInitialState = true;
    dryResources.dummyDepthBoundsTex2D = rhi::createTexture(
        device, dbDesc, "RhiLightShaftVolumePass dry dummy depthBounds");

    auto createDummySrvBuf = [&](const char *pName)
    {
        nvrhi::BufferDesc desc;
        desc.byteSize = 16u;
        desc.structStride = 4u;
        desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
        desc.keepInitialState = true;
        desc.debugName = pName;
        return rhi::createBuffer(device, desc, desc.debugName);
    };

    dryResources.dummyLightListBuffer = createDummySrvBuf("RhiLightShaftVolumePass dry dummy light list");
    dryResources.dummySunVisibilityBuffer = createDummySrvBuf("RhiLightShaftVolumePass dry dummy sun vis");
    dryResources.dummySmokeListBuffer = createDummySrvBuf("RhiLightShaftVolumePass dry dummy smoke list");
    dryResources.dummyRayCounterBuffer = CreateUavStructuredBuffer(
        device, 16u, sizeof(uint32_t), "RhiLightShaftVolumePass dry dummy ray counter");

    const void *const reqResources[] = {
        dryResources.dummyVolumeTex3D.Get(), dryResources.dummyHistoryTex3D.Get(),
        dryResources.dummyDepthBoundsTex2D.Get(), dryResources.dummyLightListBuffer.Get(),
        dryResources.dummySunVisibilityBuffer.Get(), dryResources.dummySmokeListBuffer.Get(),
        dryResources.dummyRayCounterBuffer.Get(), dummySmokePuffBuffer.Get(),
        dummySmokeLitBuffer.Get(), dummySmokeNoise3D.Get(), dummySmokeSampler.Get(),
    };
    for (const void *ptr : reqResources)
    {
        if (ptr == nullptr)
        {
            return false;
        }
    }

    dryResources.dummyVolumeUavSet = CreateSingleTextureUavSet(
        device, volumeLayout, dryResources.dummyVolumeTex3D);

    nvrhi::BindingSetDesc smokeVolDesc;
    smokeVolDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, dummySmokePuffBuffer));
    smokeVolDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1, dummySmokeLitBuffer));
    smokeVolDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(2, dryResources.dummySmokeListBuffer));
    smokeVolDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(3, dummySmokeNoise3D));
    smokeVolDesc.addItem(nvrhi::BindingSetItem::Sampler(4, dummySmokeSampler));
    dryResources.dummySmokeVolumeSet = device->createBindingSet(smokeVolDesc, smokeVolumeLayout);

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        nvrhi::BufferDesc cbDesc;
        cbDesc.isConstantBuffer = true;
        cbDesc.byteSize = sizeof(Params);
        cbDesc.initialState = nvrhi::ResourceStates::ConstantBuffer;
        cbDesc.keepInitialState = true;
        cbDesc.debugName = "RhiLightShaftVolumePass dry params " + std::to_string(i);
        dryResources.paramsBuffer[i] = rhi::createBuffer(device, cbDesc, cbDesc.debugName);
        if (dryResources.paramsBuffer[i] == nullptr)
        {
            return false;
        }

        nvrhi::BindingSetDesc paramsDesc;
        paramsDesc.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, dryResources.paramsBuffer[i]));
        paramsDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(1, dryResources.dummyHistoryTex3D));
        paramsDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(2, dryResources.dummyLightListBuffer));
        paramsDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(3, dryResources.dummyRayCounterBuffer));
        paramsDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(4, dryResources.dummySunVisibilityBuffer));
        paramsDesc.addItem(nvrhi::BindingSetItem::Sampler(5, sampler));
        paramsDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(6, dryResources.dummyDepthBoundsTex2D));
        paramsDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(7, dryResources.dummyDepthBoundsTex2D));
        dryResources.paramsSet[i] = device->createBindingSet(paramsDesc, paramsLayout);
        if (dryResources.paramsSet[i] == nullptr)
        {
            return false;
        }
    }

    dryResources.initialized =
        dryResources.dummyVolumeUavSet != nullptr && dryResources.dummySmokeVolumeSet != nullptr;
    return dryResources.initialized;
}

void RhiLightShaftVolumePass::ClearDryResourcesOnce(nvrhi::ICommandList *pCommandList)
{
    if (dryResources.cleared || pCommandList == nullptr)
    {
        return;
    }

    const uint32_t zeroWords[4] = {};
    const uint16_t zeroHalf[4] = {};
    const float zeroFloat2[2] = { 0.0f, 0.0f };
    rhi::writeBuffer(pCommandList, dryResources.dummyLightListBuffer, zeroWords, sizeof(zeroWords));
    rhi::writeBuffer(pCommandList, dryResources.dummySunVisibilityBuffer, zeroWords, sizeof(zeroWords));
    rhi::writeBuffer(pCommandList, dryResources.dummySmokeListBuffer, zeroWords, sizeof(zeroWords));
    pCommandList->clearBufferUInt(dryResources.dummyRayCounterBuffer, 0u);
    pCommandList->clearTextureFloat(dryResources.dummyVolumeTex3D, nvrhi::AllSubresources,
                                    nvrhi::Color(0.f, 0.f, 0.f, 0.f));
    pCommandList->writeTexture(dryResources.dummyHistoryTex3D, 0, 0, zeroHalf, sizeof(zeroHalf), sizeof(zeroHalf));
    pCommandList->writeTexture(dryResources.dummyDepthBoundsTex2D, 0, 0, zeroFloat2, sizeof(zeroFloat2), sizeof(zeroFloat2));
    dryResources.cleared = true;
}

bool RhiLightShaftVolumePass::EnsureDryResources(nvrhi::ICommandList *pCommandList)
{
    EnsureDummySmokeResources(pCommandList);
    if (!dryResources.initialized && !AllocateDryResources())
    {
        return false;
    }
    ClearDryResourcesOnce(pCommandList);
    return true;
}

void RhiLightShaftVolumePass::RetireDryDepthBoundsSlot(uint32_t slot)
{
    if (frameContext != nullptr)
    {
        frameContext->Retire(std::move(dryResources.paramsWithDepthSet[slot]));
        frameContext->Retire(std::move(dryResources.depthBoundsSet[slot]));
        frameContext->Retire(std::move(dryResources.depthWorldTexture[slot]));
        frameContext->Retire(std::move(dryResources.primaryToReflRefrTexture[slot]));
        frameContext->Retire(std::move(dryResources.depthBoundsTex2D[slot]));
    }
    dryResources.paramsWithDepthSet[slot] = nullptr;
    dryResources.depthBoundsSet[slot] = nullptr;
    dryResources.depthWorldTexture[slot] = nullptr;
    dryResources.primaryToReflRefrTexture[slot] = nullptr;
    dryResources.depthBoundsTex2D[slot] = nullptr;
    dryResources.depthWorldHandle[slot] = 0;
    dryResources.primaryToReflRefrHandle[slot] = 0;
    dryResources.depthWorldWidth[slot] = 0;
    dryResources.depthWorldHeight[slot] = 0;
    dryResources.occluderDepthTexture[slot] = nullptr;
    dryResources.occluderDepthHandle[slot] = 0;
    dryResources.depthBoundsWidth[slot] = 0;
    dryResources.depthBoundsHeight[slot] = 0;
}

bool RhiLightShaftVolumePass::FetchDryDepthBoundsImages(uint32_t frameIndex,
                                                        const DepthBoundsInput &depthBounds,
                                                        DryDepthBoundsImages &outImages) const
{
    nvrhi::ITexture *pEffectiveOccluder =
        depthBounds.occluderDepth != nullptr ? depthBounds.occluderDepth : dummyOccluderDepthTexture.Get();
    if (depthBounds.framebuffers == nullptr || depthBounds.renderWidth == 0 ||
        depthBounds.renderHeight == 0 || pEffectiveOccluder == nullptr)
    {
        return false;
    }

    if (!FetchDepthBoundsEngineImage(depthBounds, FB_IMAGE_INDEX_DEPTH_WORLD, frameIndex,
                                     outImages.depthHandle, outImages.depthView,
                                     outImages.depthFormat, outImages.depthExtent) ||
        !FetchDepthBoundsEngineImage(depthBounds, FB_IMAGE_INDEX_PRIMARY_TO_REFL_REFR, frameIndex,
                                     outImages.primaryHandle, outImages.primaryView,
                                     outImages.primaryFormat, outImages.primaryExtent))
    {
        return false;
    }

    outImages.pEffectiveOccluder = pEffectiveOccluder;
    outImages.occluderHandle =
        pEffectiveOccluder->getNativeObject(nvrhi::ObjectTypes::VK_Image).integer;
    return true;
}

bool RhiLightShaftVolumePass::AreDryDepthBoundsBindingsStale(uint32_t frameIndex,
                                                             const DryDepthBoundsImages &images) const
{
    return dryResources.depthWorldHandle[frameIndex] != images.depthHandle ||
           dryResources.primaryToReflRefrHandle[frameIndex] != images.primaryHandle ||
           dryResources.depthWorldWidth[frameIndex] != images.depthExtent.width ||
           dryResources.depthWorldHeight[frameIndex] != images.depthExtent.height ||
           dryResources.depthWorldTexture[frameIndex] == nullptr ||
           dryResources.primaryToReflRefrTexture[frameIndex] == nullptr ||
           dryResources.occluderDepthTexture[frameIndex] != images.pEffectiveOccluder ||
           dryResources.occluderDepthHandle[frameIndex] != images.occluderHandle ||
           dryResources.depthBoundsSet[frameIndex] == nullptr ||
           dryResources.paramsWithDepthSet[frameIndex] == nullptr;
}

bool RhiLightShaftVolumePass::RebuildDryDepthBoundsSlot(uint32_t frameIndex,
                                                        const DryDepthBoundsImages &images,
                                                        const uint32_t froxelDims[3],
                                                        bool sizeChanged)
{
    if (sizeChanged)
    {
        RetireDryDepthBoundsSlot(frameIndex);
        nvrhi::TextureDesc dbDesc;
        dbDesc.dimension = nvrhi::TextureDimension::Texture2D;
        dbDesc.format = nvrhi::Format::RG32_FLOAT;
        dbDesc.width = froxelDims[0];
        dbDesc.height = froxelDims[1];
        dbDesc.mipLevels = 1;
        dbDesc.isUAV = true;
        dbDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
        dbDesc.keepInitialState = true;
        dryResources.depthBoundsTex2D[frameIndex] = rhi::createTexture(
            device, dbDesc, "RhiLightShaftVolumePass dry depthBounds " + std::to_string(frameIndex));
        if (dryResources.depthBoundsTex2D[frameIndex] == nullptr)
        {
            return false;
        }
        dryResources.depthBoundsWidth[frameIndex] = froxelDims[0];
        dryResources.depthBoundsHeight[frameIndex] = froxelDims[1];
    }
    else if (frameContext != nullptr)
    {
        frameContext->Retire(std::move(dryResources.paramsWithDepthSet[frameIndex]));
        frameContext->Retire(std::move(dryResources.depthBoundsSet[frameIndex]));
        frameContext->Retire(std::move(dryResources.depthWorldTexture[frameIndex]));
        frameContext->Retire(std::move(dryResources.primaryToReflRefrTexture[frameIndex]));
        dryResources.paramsWithDepthSet[frameIndex] = nullptr;
        dryResources.depthBoundsSet[frameIndex] = nullptr;
        dryResources.depthWorldTexture[frameIndex] = nullptr;
        dryResources.primaryToReflRefrTexture[frameIndex] = nullptr;
    }

    const std::string slotSuffix = " frame " + std::to_string(frameIndex);
    dryResources.depthWorldTexture[frameIndex] = rhi::wrapEngineStorageImage(
        device, images.depthHandle, images.depthView, images.depthFormat,
        images.depthExtent.width, images.depthExtent.height,
        "RhiLightShaftVolumePass dry depthWorld" + slotSuffix);
    dryResources.primaryToReflRefrTexture[frameIndex] = rhi::wrapEngineStorageImage(
        device, images.primaryHandle, images.primaryView, images.primaryFormat,
        images.primaryExtent.width, images.primaryExtent.height,
        "RhiLightShaftVolumePass dry primaryToReflRefr" + slotSuffix);
    if (dryResources.depthWorldTexture[frameIndex] == nullptr ||
        dryResources.primaryToReflRefrTexture[frameIndex] == nullptr)
    {
        RetireDryDepthBoundsSlot(frameIndex);
        return false;
    }

    nvrhi::BindingSetDesc dbSetDesc;
    dbSetDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, dryResources.depthWorldTexture[frameIndex]));
    dbSetDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
        1, dryResources.depthBoundsTex2D[frameIndex], nvrhi::Format::RG32_FLOAT,
        nvrhi::TextureSubresourceSet(), nvrhi::TextureDimension::Texture2D));
    dbSetDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(2, images.pEffectiveOccluder));
    dbSetDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(3, dryResources.primaryToReflRefrTexture[frameIndex]));
    dryResources.depthBoundsSet[frameIndex] = device->createBindingSet(dbSetDesc, depthBoundsLayout);

    nvrhi::BindingSetDesc paramsDesc;
    paramsDesc.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, dryResources.paramsBuffer[frameIndex]));
    paramsDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(1, dryResources.dummyHistoryTex3D));
    paramsDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(2, dryResources.dummyLightListBuffer));
    paramsDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(3, dryResources.dummyRayCounterBuffer));
    paramsDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(4, dryResources.dummySunVisibilityBuffer));
    paramsDesc.addItem(nvrhi::BindingSetItem::Sampler(5, sampler));
    paramsDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(6, dryResources.depthBoundsTex2D[frameIndex]));
    paramsDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(7, dryResources.depthBoundsTex2D[frameIndex]));
    dryResources.paramsWithDepthSet[frameIndex] = device->createBindingSet(paramsDesc, paramsLayout);

    if (dryResources.depthBoundsSet[frameIndex] == nullptr ||
        dryResources.paramsWithDepthSet[frameIndex] == nullptr)
    {
        RetireDryDepthBoundsSlot(frameIndex);
        return false;
    }

    dryResources.depthWorldHandle[frameIndex] = images.depthHandle;
    dryResources.primaryToReflRefrHandle[frameIndex] = images.primaryHandle;
    dryResources.depthWorldWidth[frameIndex] = images.depthExtent.width;
    dryResources.depthWorldHeight[frameIndex] = images.depthExtent.height;
    dryResources.occluderDepthTexture[frameIndex] = images.pEffectiveOccluder;
    dryResources.occluderDepthHandle[frameIndex] = images.occluderHandle;
    return true;
}

void RhiLightShaftVolumePass::DispatchDryDepthBounds(nvrhi::ICommandList *pCommandList,
                                                     uint32_t frameIndex,
                                                     const uint32_t froxelDims[3],
                                                     bool hasLiquidGeometry)
{
    pCommandList->beginTrackingTextureState(dryResources.depthWorldTexture[frameIndex],
                                            nvrhi::AllSubresources,
                                            nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->beginTrackingTextureState(dryResources.primaryToReflRefrTexture[frameIndex],
                                            nvrhi::AllSubresources,
                                            nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->setTextureState(dryResources.depthBoundsTex2D[frameIndex],
                                  nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::UnorderedAccess);

    nvrhi::ComputeState dbState;
    dbState.setPipeline(depthBoundsPipeline);
    dbState.addBindingSet(dryResources.depthBoundsSet[frameIndex]);
    dbState.addBindingSet(dryResources.uniformSet[frameIndex]);
    dbState.addBindingSet(dryResources.tlasSet[frameIndex]);
    pCommandList->setComputeState(dbState);
    const uint32_t depthBoundsFlags = hasLiquidGeometry ? 1u : 0u;
    pCommandList->setPushConstants(&depthBoundsFlags, sizeof(depthBoundsFlags));
    pCommandList->dispatch(froxelDims[0], froxelDims[1], 1u);

    pCommandList->setTextureState(dryResources.depthBoundsTex2D[frameIndex],
                                  nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setTextureState(dryResources.depthWorldTexture[frameIndex],
                                  nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->setTextureState(dryResources.primaryToReflRefrTexture[frameIndex],
                                  nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->commitBarriers();
}

bool RhiLightShaftVolumePass::PrepareDryDepthBounds(nvrhi::ICommandList *pCommandList,
                                                    uint32_t frameIndex,
                                                    const DepthBoundsInput &depthBounds,
                                                    const uint32_t froxelDims[3])
{
    DryDepthBoundsImages images;
    if (!FetchDryDepthBoundsImages(frameIndex, depthBounds, images))
    {
        return false;
    }

    const bool sizeChanged = dryResources.depthBoundsTex2D[frameIndex] == nullptr ||
                             dryResources.depthBoundsWidth[frameIndex] != froxelDims[0] ||
                             dryResources.depthBoundsHeight[frameIndex] != froxelDims[1];
    const bool inputsChanged = AreDryDepthBoundsBindingsStale(frameIndex, images);
    if ((sizeChanged || inputsChanged) &&
        !RebuildDryDepthBoundsSlot(frameIndex, images, froxelDims, sizeChanged))
    {
        return false;
    }

    DispatchDryDepthBounds(pCommandList, frameIndex, froxelDims, depthBounds.hasLiquidGeometry);
    return true;
}

bool RhiLightShaftVolumePass::RenderDryFroxelsOnly(nvrhi::ICommandList *pCommandList,
                                                   uint32_t frameIndex,
                                                   nvrhi::IBuffer *pUniformBuffer,
                                                   nvrhi::rt::IAccelStruct *pTopLevel,
                                                   nvrhi::IBindingSet *pLightSet,
                                                   const uint32_t froxelDims[3],
                                                   const DepthBoundsInput &depthBounds)
{
    if (froxelDims == nullptr || froxelDims[0] == 0u || froxelDims[1] == 0u || froxelDims[2] == 0u ||
        !EnsureDryResources(pCommandList) ||
        !PrepareUniformBinding(dryResources.uniformSet[frameIndex],
                               dryResources.uniformBuffer[frameIndex], pUniformBuffer) ||
        !PrepareTlasBinding(dryResources.tlasSet[frameIndex],
                            dryResources.topLevel[frameIndex], pTopLevel))
    {
        return false;
    }

    const bool hasDryDepthBounds =
        PrepareDryDepthBounds(pCommandList, frameIndex, depthBounds, froxelDims);

    Params dryParams{};
    dryParams.volumeSizeX = froxelDims[0];
    dryParams.volumeSizeY = froxelDims[1];
    dryParams.volumeSizeZ = froxelDims[2];
    dryParams.depthBoundsEnabled = hasDryDepthBounds ? 1u : 0u;
    rhi::writeBuffer(pCommandList, dryResources.paramsBuffer[frameIndex], &dryParams, sizeof(dryParams));

    pCommandList->setTextureState(dryResources.dummyVolumeTex3D, nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::UnorderedAccess);
    textureTable->TrackPendingTextures(pCommandList);

    nvrhi::ComputeState state;
    state.setPipeline(dryFroxelPipeline);
    state.addBindingSet(dryResources.tlasSet[frameIndex]);
    state.addBindingSet(hasDryDepthBounds ? dryResources.paramsWithDepthSet[frameIndex]
                                          : dryResources.paramsSet[frameIndex]);
    state.addBindingSet(dryResources.uniformSet[frameIndex]);
    state.addBindingSet(dryResources.dummyVolumeUavSet);
    state.addBindingSet(textureTable->GetTable());
    state.addBindingSet(pLightSet);
    state.addBindingSet(cloudShadowBinding.GetSet());
    state.addBindingSet(dryResources.dummySmokeVolumeSet);
    pCommandList->setComputeState(state);

    const uint32_t groupsX = (froxelDims[0] + GROUP_SIZE_X - 1) / GROUP_SIZE_X;
    const uint32_t groupsY = (froxelDims[1] + GROUP_SIZE_Y - 1) / GROUP_SIZE_Y;
    const uint32_t groupsZ = (froxelDims[2] + GROUP_SIZE_Z - 1) / GROUP_SIZE_Z;
    pCommandList->dispatch(groupsX, groupsY, groupsZ);
    pCommandList->commitBarriers();
    return true;
}

void RhiLightShaftVolumePass::DispatchLightShaftAssign(nvrhi::ICommandList *pCommandList,
                                                     Target &target,
                                                     const Params &effectiveParams)
{
    if (effectiveParams.lightListClusterCount == 0u ||
        (effectiveParams.lightShaftCount == 0u &&
         effectiveParams.sunEnabled == 0u &&
         effectiveParams.smokePuffCount == 0u))
    {
        return;
    }

    nvrhi::ComputeState assignState;
    assignState.setPipeline(assignPipeline);
    assignState.addBindingSet(target.paramsSet);
    assignState.addBindingSet(target.assignSet);
    assignState.addBindingSet(target.uniformSet);
    assignState.addBindingSet(target.tlasSet);
    assignState.addBindingSet(target.smokeAssignSet);
    pCommandList->setComputeState(assignState);
    pCommandList->dispatch((effectiveParams.lightListClusterCount + 63) / 64, 1, 1);
    pCommandList->commitBarriers();
}

void RhiLightShaftVolumePass::DispatchVolumeAndPrefix(nvrhi::ICommandList *pCommandList,
                                                    Target &target,
                                                    nvrhi::IBindingSet *pLightSet,
                                                    const uint32_t froxelDims[3],
                                                    bool submergedMurkActive)
{
    pCommandList->setTextureState(target.texture, nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::UnorderedAccess);
    textureTable->TrackPendingTextures(pCommandList);

    nvrhi::ComputeState state;
    state.setPipeline(submergedMurkActive ? volumeSubmergedPipeline : volumePipeline);
    state.addBindingSet(target.tlasSet);
    state.addBindingSet(target.paramsSet);
    state.addBindingSet(target.uniformSet);
    state.addBindingSet(target.uavSet);
    state.addBindingSet(textureTable->GetTable());
    state.addBindingSet(pLightSet);
    state.addBindingSet(cloudShadowBinding.GetSet());
    state.addBindingSet(target.smokeVolumeSet);
    pCommandList->setComputeState(state);

    const uint32_t dispatchX = std::max(volumeSizeX, (froxelDims != nullptr) ? froxelDims[0] : 0u);
    const uint32_t dispatchY = std::max(volumeSizeY, (froxelDims != nullptr) ? froxelDims[1] : 0u);
    const uint32_t dispatchZ = std::max(volumeSizeZ, (froxelDims != nullptr) ? froxelDims[2] : 0u);
    const uint32_t groupsX = (dispatchX + GROUP_SIZE_X - 1) / GROUP_SIZE_X;
    const uint32_t groupsY = (dispatchY + GROUP_SIZE_Y - 1) / GROUP_SIZE_Y;
    const uint32_t groupsZ = (dispatchZ + GROUP_SIZE_Z - 1) / GROUP_SIZE_Z;
    pCommandList->dispatch(groupsX, groupsY, groupsZ);
    pCommandList->commitBarriers();

    nvrhi::ComputeState prefixState;
    prefixState.setPipeline(prefixPipeline);
    prefixState.addBindingSet(target.prefixSet);
    prefixState.addBindingSet(target.uniformSet);
    prefixState.addBindingSet(target.paramsSet);
    pCommandList->setComputeState(prefixState);
    pCommandList->dispatch((volumeSizeX + 7) / 8, (volumeSizeY + 7) / 8, 1);
    pCommandList->commitBarriers();

    pCommandList->setTextureState(target.integratedTexture, nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::NonPixelShaderResource);
}

bool RhiLightShaftVolumePass::RenderVolume(const VolumeRenderInputs &inputs)
{
    if (!created || inputs.pCommandList == nullptr || inputs.frameIndex >= MAX_FRAMES_IN_FLIGHT ||
        inputs.pLightSet == nullptr || inputs.pParams == nullptr ||
        textureTable == nullptr || textureTable->GetTable() == nullptr)
    {
        return false;
    }

    if (!inputs.mediumActive)
    {
        return RenderDryFroxelsOnly(inputs.pCommandList, inputs.frameIndex, inputs.pUniformBuffer,
                                    inputs.pTopLevel, inputs.pLightSet, inputs.froxelDims,
                                    inputs.depthBounds);
    }

    const Params &params = *inputs.pParams;
    if (!EnsureVolumeSize(params))
    {
        return false;
    }

    Target &target = targets[inputs.frameIndex];
    if (!IsTargetReady(target) ||
        !PrepareUniformSet(target, inputs.pUniformBuffer) ||
        !PrepareTlasSet(target, inputs.pTopLevel) ||
        !PrepareSmokeSets(target, inputs.pCommandList))
    {
        return false;
    }

    ClearDepthBoundsIfNeeded(inputs.pCommandList);

    const bool hasDepthBounds = PrepareDepthBoundsSet(target, inputs.frameIndex, inputs.depthBounds);
    const Params effectiveParams = FillEffectiveParams(params, hasDepthBounds, inputs.froxelPrepopulated);

    rhi::writeBuffer(inputs.pCommandList, target.paramsBuffer, &effectiveParams, sizeof(effectiveParams));
    inputs.pCommandList->clearBufferUInt(target.rayCounterBuffer, 0);

    if (hasDepthBounds)
    {
        DispatchDepthBounds(inputs.pCommandList, target, inputs.depthBounds.hasLiquidGeometry);
    }

    DispatchLightShaftAssign(inputs.pCommandList, target, effectiveParams);
    DispatchVolumeAndPrefix(inputs.pCommandList, target, inputs.pLightSet, inputs.froxelDims,
                            inputs.submergedMurkActive);
    return true;
}

bool RhiLightShaftVolumePass::Render(nvrhi::ICommandList *pCommandList,
                                     uint32_t frameIndex,
                                     nvrhi::IBuffer *pUniformBuffer,
                                     nvrhi::rt::IAccelStruct *pTopLevel,
                                     nvrhi::IBindingSet *pLightSet,
                                     const Params &params,
                                     const DepthBoundsInput &depthBounds)
{
    VolumeRenderInputs inputs = {};
    inputs.pCommandList = pCommandList;
    inputs.frameIndex = frameIndex;
    inputs.pUniformBuffer = pUniformBuffer;
    inputs.pTopLevel = pTopLevel;
    inputs.pLightSet = pLightSet;
    inputs.pParams = &params;
    inputs.depthBounds = depthBounds;
    inputs.mediumActive = true;
    inputs.froxelDims = nullptr;
    return RenderVolume(inputs);
}

nvrhi::ITexture *RhiLightShaftVolumePass::GetTexture(uint32_t frameIndex) const
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return nullptr;
    }

    return targets[frameIndex].integratedTexture;
}

nvrhi::ITexture *RhiLightShaftVolumePass::GetInjectionTexture(uint32_t frameIndex) const
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return nullptr;
    }

    return targets[frameIndex].texture;
}

nvrhi::ITexture *RhiLightShaftVolumePass::GetDepthBoundsTexture(uint32_t frameIndex) const
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return nullptr;
    }

    return targets[frameIndex].depthBoundsTexture;
}

bool RhiLightShaftVolumePass::ConsumeHistoryReset()
{
    const bool reset = historyReset;
    historyReset = false;
    return reset;
}

}
