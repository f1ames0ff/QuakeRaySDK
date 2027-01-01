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

#include "RhiVolumetricSmokePass.h"

#include <algorithm>

#include "RhiFrameContext.h"
#include "RhiPipeline.h"
#include "RhiResources.h"
#include "RhiTextureTable.h"

namespace qray
{

namespace
{
    void LogSmokeMessage(const RhiVolumetricSmokePass::PrintFunction &print, const char *pMessage)
    {
        if (print)
        {
            print(pMessage);
        }
    }

    nvrhi::VulkanBindingOffsets ZeroBindingOffsets()
    {
        return nvrhi::VulkanBindingOffsets()
            .setConstantBufferOffset(0)
            .setShaderResourceOffset(0)
            .setSamplerOffset(0)
            .setUnorderedAccessViewOffset(0);
    }

    uint32_t DivideRoundUp(uint32_t value, uint32_t divisor)
    {
        return (value + divisor - 1u) / divisor;
    }

    const VolumetricSmokePuff *ResolveSmokeUploadPuffs(
        const RhiVolumetricSmokePass::PrepareInput &input,
        std::vector<VolumetricSmokePuff> &compactedScratch,
        uint32_t &outCount)
    {
        if (input.puffs == nullptr || input.puffCount == 0u)
        {
            outCount = 0u;
            return nullptr;
        }
        if (input.alreadyCompacted)
        {
            outCount = std::min(input.puffCount, MAX_VOLUMETRIC_SMOKE_PUFFS);
            return input.puffs;
        }
        compactedScratch.clear();
        CompactVolumetricSmokePuffs(input.puffs, input.puffCount, compactedScratch);
        outCount = std::min(static_cast<uint32_t>(compactedScratch.size()), MAX_VOLUMETRIC_SMOKE_PUFFS);
        return compactedScratch.empty() ? nullptr : compactedScratch.data();
    }
}

RhiVolumetricSmokePass::RhiVolumetricSmokePass() = default;
RhiVolumetricSmokePass::~RhiVolumetricSmokePass() = default;

bool RhiVolumetricSmokePass::Create(const CreateInfo &info)
{
    if (created)
    {
        return true;
    }

    device = info.device;
    frameContext = info.frameContext;
    textureTable = info.textureTable;
    externalLightLayout = info.lightLayout;
    shaderFolderPath = info.shaderFolderPath != nullptr ? info.shaderFolderPath : "";
    print = info.print;

    if (device == nullptr || frameContext == nullptr || !frameContext->IsCreated() ||
        textureTable == nullptr || textureTable->GetLayout() == nullptr ||
        externalLightLayout == nullptr)
    {
        LogSmokeMessage(print, "Warning: RHI: volumetric smoke pass missing required device or layouts");
        return false;
    }

    if (!LoadShaders() || !CreateBindingLayouts() || !CreatePipelines() || !CreateSharedResources())
    {
        return false;
    }

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        if (!EnsureFrameSlotBuffers(i))
        {
            return false;
        }
    }

    created = true;
    return true;
}

bool RhiVolumetricSmokePass::LoadShaders()
{
    noise3DShader = rhi::loadShader(device, shaderFolderPath + "CmSmokeNoise3D.comp.spv",
                                    nvrhi::ShaderType::Compute, "CmSmokeNoise3D");
    lightShader = rhi::loadShader(device, shaderFolderPath + "CmSmokeLight.comp.spv",
                                  nvrhi::ShaderType::Compute, "CmSmokeLight");

    if (noise3DShader == nullptr || lightShader == nullptr)
    {
        LogSmokeMessage(print, "Warning: RHI: failed to load volumetric smoke shaders");
        return false;
    }
    return true;
}

bool RhiVolumetricSmokePass::CreateBindingLayouts()
{
    const nvrhi::VulkanBindingOffsets zero = ZeroBindingOffsets();

    auto makeLayout = [&](std::initializer_list<nvrhi::BindingLayoutItem> items) -> nvrhi::BindingLayoutHandle
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(zero);
        for (const auto &item : items)
        {
            desc.addItem(item);
        }
        return device->createBindingLayout(desc);
    };

    uniformLayout = makeLayout({ nvrhi::BindingLayoutItem::ConstantBuffer(0) });
    tlasLayout = makeLayout({ nvrhi::BindingLayoutItem::RayTracingAccelStruct(0) });
    noise3DLayout = makeLayout({ nvrhi::BindingLayoutItem::Texture_UAV(0) });

    lightPassLayout = makeLayout({
        nvrhi::BindingLayoutItem::ConstantBuffer(0),
        nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1),
        nvrhi::BindingLayoutItem::StructuredBuffer_UAV(2),
        nvrhi::BindingLayoutItem::Texture_SRV(3),
        nvrhi::BindingLayoutItem::Sampler(4),
    });

    return uniformLayout != nullptr && tlasLayout != nullptr &&
           noise3DLayout != nullptr && lightPassLayout != nullptr;
}

bool RhiVolumetricSmokePass::CreatePipelines()
{
    auto makePipeline = [&](nvrhi::IShader *shader,
                            std::initializer_list<nvrhi::IBindingLayout *> layouts,
                            const char *name) -> nvrhi::ComputePipelineHandle
    {
        nvrhi::ComputePipelineDesc desc;
        desc.setComputeShader(shader);
        for (nvrhi::IBindingLayout *layout : layouts)
        {
            desc.addBindingLayout(layout);
        }
        return rhi::createComputePipeline(device, desc, name);
    };

    noise3DPipeline = makePipeline(noise3DShader, { noise3DLayout }, "RhiVolumetricSmoke noise3D");
    lightPipeline = makePipeline(
        lightShader,
        { lightPassLayout, uniformLayout, tlasLayout, externalLightLayout, textureTable->GetLayout() },
        "RhiVolumetricSmoke light");

    return noise3DPipeline != nullptr && lightPipeline != nullptr;
}

bool RhiVolumetricSmokePass::CreateSharedResources()
{
    nvrhi::TextureDesc noiseDesc;
    noiseDesc.dimension = nvrhi::TextureDimension::Texture3D;
    noiseDesc.format = nvrhi::Format::RGBA8_UNORM;
    noiseDesc.width = SMOKE_NOISE_3D_SIZE;
    noiseDesc.height = SMOKE_NOISE_3D_SIZE;
    noiseDesc.depth = SMOKE_NOISE_3D_SIZE;
    noiseDesc.mipLevels = 1;
    noiseDesc.isShaderResource = true;
    noiseDesc.isUAV = true;
    noiseDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    noiseDesc.keepInitialState = true;
    noise3DTexture = rhi::createTexture(device, noiseDesc, "RhiVolumetricSmoke noise3D");

    noiseSampler = rhi::createSampler(
        device,
        nvrhi::SamplerDesc().setMinFilter(true).setMagFilter(true).setMipFilter(false)
            .setAllAddressModes(nvrhi::SamplerAddressMode::Repeat),
        "RhiVolumetricSmoke noise sampler");

    if (noise3DTexture != nullptr)
    {
        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
            0, noise3DTexture, nvrhi::Format::RGBA8_UNORM, nvrhi::TextureSubresourceSet(),
            nvrhi::TextureDimension::Texture3D));
        noise3DSet = device->createBindingSet(setDesc, noise3DLayout);
    }

    nvrhi::TextureDesc cubeDesc;
    cubeDesc.dimension = nvrhi::TextureDimension::TextureCube;
    cubeDesc.width = 1;
    cubeDesc.height = 1;
    cubeDesc.arraySize = 6;
    cubeDesc.format = nvrhi::Format::RGBA8_UNORM;
    cubeDesc.isShaderResource = true;
    cubeDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    cubeDesc.keepInitialState = true;
    dummyEnvCubemap = rhi::createTexture(device, cubeDesc, "RhiVolumetricSmoke dummy env cube");

    dummyEnvSampler = rhi::createSampler(
        device,
        nvrhi::SamplerDesc().setMinFilter(true).setMagFilter(true).setMipFilter(true)
            .setAllAddressModes(nvrhi::SamplerAddressMode::Clamp),
        "RhiVolumetricSmoke dummy env sampler");

    return noise3DTexture != nullptr && noiseSampler != nullptr && noise3DSet != nullptr &&
           dummyEnvCubemap != nullptr && dummyEnvSampler != nullptr;
}

void RhiVolumetricSmokePass::SetEnvironmentCubemap(nvrhi::ITexture *pTexture, nvrhi::ISampler *pSampler)
{
    if (externalEnvCubemap.Get() == pTexture && externalEnvSampler.Get() == pSampler)
    {
        return;
    }

    externalEnvCubemap = pTexture;
    externalEnvSampler = pSampler;

    nvrhi::ITexture *const envTex =
        externalEnvCubemap != nullptr ? externalEnvCubemap.Get() : dummyEnvCubemap.Get();
    nvrhi::ISampler *const envSamp =
        externalEnvSampler != nullptr ? externalEnvSampler.Get() : dummyEnvSampler.Get();
    for (FrameSlot &slot : slots)
    {
        if (slot.lightPassSet != nullptr &&
            (slot.boundEnvTexture != envTex || slot.boundEnvSampler != envSamp))
        {
            if (frameContext != nullptr)
            {
                frameContext->Retire(std::move(slot.lightPassSet));
            }
            slot.lightPassSet = nullptr;
            slot.boundEnvTexture = nullptr;
            slot.boundEnvSampler = nullptr;
        }
    }
}

void RhiVolumetricSmokePass::EnsureDummyResourcesInitialized(nvrhi::ICommandList *pCommandList)
{
    if (dummyResourcesInitialized || pCommandList == nullptr)
    {
        return;
    }

    const uint8_t zeroTexel[4] = { 0, 0, 0, 0 };
    for (uint32_t face = 0; face < 6; face++)
    {
        pCommandList->writeTexture(dummyEnvCubemap, face, 0, zeroTexel, 4, 0);
    }
    dummyResourcesInitialized = true;
}

void RhiVolumetricSmokePass::EnsureNoise3DGenerated(nvrhi::ICommandList *pCommandList)
{
    if (noise3DGenerated || pCommandList == nullptr || noise3DPipeline == nullptr || noise3DSet == nullptr)
    {
        return;
    }

    pCommandList->setTextureState(noise3DTexture, nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
    nvrhi::ComputeState state;
    state.setPipeline(noise3DPipeline);
    state.addBindingSet(noise3DSet);
    pCommandList->setComputeState(state);

    const uint32_t groups = DivideRoundUp(SMOKE_NOISE_3D_SIZE, 4u);
    pCommandList->dispatch(groups, groups, groups);
    pCommandList->setTextureState(noise3DTexture, nvrhi::AllSubresources, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->commitBarriers();
    noise3DGenerated = true;
}

bool RhiVolumetricSmokePass::EnsureFrameSlotBuffers(uint32_t frameIndex)
{
    FrameSlot &slot = slots[frameIndex];
    const std::string tag = "RhiVolumetricSmoke slot " + std::to_string(frameIndex);

    if (slot.paramsBuffer == nullptr)
    {
        nvrhi::BufferDesc desc;
        desc.byteSize = sizeof(VolumetricSmokeParams);
        desc.isConstantBuffer = true;
        desc.initialState = nvrhi::ResourceStates::ConstantBuffer;
        desc.keepInitialState = true;
        slot.paramsBuffer = rhi::createBuffer(device, desc, tag + " params");
    }

    if (slot.puffBuffer == nullptr)
    {
        nvrhi::BufferDesc desc;
        desc.byteSize = uint64_t(MAX_VOLUMETRIC_SMOKE_PUFFS) * sizeof(VolumetricSmokePuff);
        desc.structStride = sizeof(VolumetricSmokePuff);
        desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
        desc.keepInitialState = true;
        slot.puffBuffer = rhi::createBuffer(device, desc, tag + " puffs");
    }

    if (slot.litBuffer == nullptr)
    {
        nvrhi::BufferDesc desc;
        desc.byteSize = uint64_t(MAX_VOLUMETRIC_SMOKE_PUFFS) * sizeof(VolumetricSmokeLit);
        desc.structStride = sizeof(VolumetricSmokeLit);
        desc.canHaveUAVs = true;
        desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
        desc.keepInitialState = true;
        slot.litBuffer = rhi::createBuffer(device, desc, tag + " lit");
    }

    return slot.paramsBuffer != nullptr && slot.puffBuffer != nullptr && slot.litBuffer != nullptr;
}

bool RhiVolumetricSmokePass::PrepareUniformSet(FrameSlot &slot, nvrhi::IBuffer *pUniformBuffer)
{
    if (pUniformBuffer == nullptr)
    {
        return false;
    }

    if (slot.uniformSet != nullptr && slot.boundUniformBuffer == pUniformBuffer)
    {
        return true;
    }

    frameContext->Retire(std::move(slot.uniformSet));
    nvrhi::BindingSetDesc desc;
    desc.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, pUniformBuffer));
    slot.uniformSet = device->createBindingSet(desc, uniformLayout);
    slot.boundUniformBuffer = slot.uniformSet != nullptr ? pUniformBuffer : nullptr;
    return slot.uniformSet != nullptr;
}

bool RhiVolumetricSmokePass::PrepareTlasSet(FrameSlot &slot, nvrhi::rt::IAccelStruct *pTopLevel)
{
    if (pTopLevel == nullptr)
    {
        return false;
    }

    if (slot.tlasSet != nullptr && slot.boundTopLevel == pTopLevel)
    {
        return true;
    }

    frameContext->Retire(std::move(slot.tlasSet));
    nvrhi::BindingSetDesc desc;
    desc.addItem(nvrhi::BindingSetItem::RayTracingAccelStruct(0, pTopLevel));
    slot.tlasSet = device->createBindingSet(desc, tlasLayout);
    slot.boundTopLevel = slot.tlasSet != nullptr ? pTopLevel : nullptr;
    return slot.tlasSet != nullptr;
}

bool RhiVolumetricSmokePass::PrepareLightPassSet(FrameSlot &slot)
{
    nvrhi::ITexture *const envTex =
        externalEnvCubemap != nullptr ? externalEnvCubemap.Get() : dummyEnvCubemap.Get();
    nvrhi::ISampler *const envSamp =
        externalEnvSampler != nullptr ? externalEnvSampler.Get() : dummyEnvSampler.Get();

    if (slot.lightPassSet != nullptr && slot.boundEnvTexture == envTex && slot.boundEnvSampler == envSamp)
    {
        return true;
    }

    frameContext->Retire(std::move(slot.lightPassSet));
    nvrhi::BindingSetDesc desc;
    desc.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, slot.paramsBuffer));
    desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1, slot.puffBuffer));
    desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(2, slot.litBuffer));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(3, envTex));
    desc.addItem(nvrhi::BindingSetItem::Sampler(4, envSamp));
    slot.lightPassSet = device->createBindingSet(desc, lightPassLayout);
    slot.boundEnvTexture = envTex;
    slot.boundEnvSampler = envSamp;
    return slot.lightPassSet != nullptr;
}

bool RhiVolumetricSmokePass::PrepareAndLight(nvrhi::ICommandList *pCommandList,
                                             uint32_t frameIndex,
                                             const PrepareInput &input)
{
    if (!created || pCommandList == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return false;
    }

    FrameSlot &slot = slots[frameIndex];
    EnsureDummyResourcesInitialized(pCommandList);
    EnsureNoise3DGenerated(pCommandList);

    uint32_t clampedCount = 0u;
    const VolumetricSmokePuff *const uploadPuffs =
        ResolveSmokeUploadPuffs(input, compactedPuffs, clampedCount);

    VolumetricSmokeParams params = input.params;
    params.puffCount = clampedCount;
    slot.activePuffCount = clampedCount;
    slot.lastParams = params;

    rhi::writeBuffer(pCommandList, slot.paramsBuffer, &params, sizeof(params));

    if (clampedCount == 0u)
    {
        return true;
    }

    if (input.uniformBuffer == nullptr || input.topLevel == nullptr ||
        input.lightSet == nullptr || textureTable->GetTable() == nullptr)
    {
        slot.activePuffCount = 0u;
        return false;
    }

    if (!PrepareUniformSet(slot, input.uniformBuffer) ||
        !PrepareTlasSet(slot, input.topLevel) ||
        !PrepareLightPassSet(slot))
    {
        slot.activePuffCount = 0u;
        return false;
    }

    rhi::writeBuffer(pCommandList, slot.puffBuffer, uploadPuffs,
                     size_t(clampedCount) * sizeof(VolumetricSmokePuff));

    pCommandList->setBufferState(slot.litBuffer, nvrhi::ResourceStates::UnorderedAccess);

    nvrhi::ComputeState lightState;
    lightState.setPipeline(lightPipeline);
    lightState.addBindingSet(slot.lightPassSet);
    lightState.addBindingSet(slot.uniformSet);
    lightState.addBindingSet(slot.tlasSet);
    lightState.addBindingSet(input.lightSet);
    lightState.addBindingSet(textureTable->GetTable());
    pCommandList->setComputeState(lightState);
    pCommandList->dispatch(DivideRoundUp(clampedCount, 64u), 1u, 1u);

    pCommandList->setBufferState(slot.litBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->commitBarriers();
    return true;
}

void RhiVolumetricSmokePass::RetireSlot(FrameSlot &slot)
{
    if (frameContext != nullptr)
    {
        frameContext->Retire(std::move(slot.lightPassSet));
        frameContext->Retire(std::move(slot.uniformSet));
        frameContext->Retire(std::move(slot.tlasSet));
    }

    slot.boundUniformBuffer = nullptr;
    slot.boundTopLevel = nullptr;
    slot.boundEnvTexture = nullptr;
    slot.boundEnvSampler = nullptr;
}

void RhiVolumetricSmokePass::ReleaseTargets()
{
    for (FrameSlot &slot : slots)
    {
        RetireSlot(slot);
    }
}

nvrhi::IBuffer *RhiVolumetricSmokePass::GetParamsBuffer(uint32_t frameIndex) const
{
    return frameIndex < MAX_FRAMES_IN_FLIGHT ? slots[frameIndex].paramsBuffer.Get() : nullptr;
}

nvrhi::IBuffer *RhiVolumetricSmokePass::GetPuffBuffer(uint32_t frameIndex) const
{
    return frameIndex < MAX_FRAMES_IN_FLIGHT ? slots[frameIndex].puffBuffer.Get() : nullptr;
}

nvrhi::IBuffer *RhiVolumetricSmokePass::GetLitBuffer(uint32_t frameIndex) const
{
    return frameIndex < MAX_FRAMES_IN_FLIGHT ? slots[frameIndex].litBuffer.Get() : nullptr;
}

uint32_t RhiVolumetricSmokePass::GetActivePuffCount(uint32_t frameIndex) const
{
    return frameIndex < MAX_FRAMES_IN_FLIGHT ? slots[frameIndex].activePuffCount : 0u;
}

}
