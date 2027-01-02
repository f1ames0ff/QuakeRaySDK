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
// Wave 3 Slice 2 Indirect Specular pass implementation split out of RhiIdTech8GiPass:
// Hi-Z Euclidean min/max depth pyramid -> smoothness-gated SSR / RayQuery / LightVolume ->
// virtual-parallax full-resolution temporal upscale.

#include "RhiIdTech8GiPass.h"

#include "RhiPipeline.h"
#include "RhiResources.h"
#include "RhiRtDirectPass.h"
#include "RhiRtIndirectPass.h"
#include "RhiTextureTable.h"

#include "../Generated/ShaderCommonC.h"

#include <algorithm>
#include <bit>

namespace qray
{

namespace
{

constexpr const char *HIZ_BUILD_SHADER_FILE = "CmBuildHiZDepth.comp.spv";
constexpr const char *SCREEN_RADIANCE_MIP_SHADER_FILE = "CmScreenRadianceMip.comp.spv";
constexpr const char *IND_SPEC_SHADER_FILE = "CmIndirectSpecularSsrRt.comp.spv";
constexpr const char *SPEC_UPSCALE_SHADER_FILE = "CmIndirectSpecularTemporalUpscale.comp.spv";

struct HiZPushConstants
{
    uint32_t baseMip = 0u;
    uint32_t mipCount = 0u;
};
static_assert(sizeof(HiZPushConstants) == 8u);

struct HiZBatch
{
    uint32_t baseMip = 0u;
    uint32_t mipCount = 0u;
};

uint32_t ComputeHiZMipCount(uint32_t width, uint32_t height)
{
    const uint32_t maxDim = std::max({ width, height, 1u });
    return std::clamp<uint32_t>(static_cast<uint32_t>(std::bit_width(maxDim)), 1u, RhiIdTech8GiPass::MAX_HIZ_MIPS);
}

bool IsEvenMipDim(uint32_t width, uint32_t height)
{
    return width >= 2u && height >= 2u && (width & 1u) == 0u && (height & 1u) == 0u;
}

uint32_t ComputeHiZBatchSize(uint32_t width, uint32_t height, uint32_t baseMip, uint32_t totalMips)
{
    const uint32_t remaining = totalMips - baseMip;
    if (remaining <= 1u)
    {
        return remaining;
    }
    if (baseMip > 0u)
    {
        const uint32_t prevW = std::max(width >> (baseMip - 1u), 1u);
        const uint32_t prevH = std::max(height >> (baseMip - 1u), 1u);
        if (!IsEvenMipDim(prevW, prevH))
        {
            return 1u;
        }
    }

    uint32_t count = 1u;
    const uint32_t maxBatch = std::min(remaining, RhiIdTech8GiPass::MAX_HIZ_BATCH_MIPS);
    while (count < maxBatch)
    {
        const uint32_t curMip = baseMip + count - 1u;
        const uint32_t curW = std::max(width >> curMip, 1u);
        const uint32_t curH = std::max(height >> curMip, 1u);
        if (!IsEvenMipDim(curW, curH))
        {
            break;
        }
        count++;
    }
    return count;
}

uint32_t BuildHiZBatches(uint32_t width,
                         uint32_t height,
                         uint32_t totalMips,
                         std::array<HiZBatch, RhiIdTech8GiPass::MAX_HIZ_MIPS> &outBatches)
{
    uint32_t batchCount = 0u;
    uint32_t baseMip = 0u;
    while (baseMip < totalMips && batchCount < RhiIdTech8GiPass::MAX_HIZ_MIPS)
    {
        const uint32_t mipCount = ComputeHiZBatchSize(width, height, baseMip, totalMips);
        outBatches[batchCount++] = HiZBatch{ baseMip, mipCount };
        baseMip += mipCount;
    }
    return batchCount;
}

void AddHiZBatchBindings(nvrhi::BindingSetDesc &desc,
                         nvrhi::ITexture *pHiZ,
                         nvrhi::ITexture *pFallbackHiZ,
                         nvrhi::ITexture *pDummyUav,
                         const HiZBatch &batch)
{
    if (batch.baseMip == 0u)
    {
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(2u, pFallbackHiZ));
    }
    else
    {
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(
            2u, pHiZ, nvrhi::Format::RG16_FLOAT,
            nvrhi::TextureSubresourceSet(nvrhi::MipLevel(batch.baseMip - 1u), nvrhi::MipLevel(1u), 0u, 1u)));
    }
    for (uint32_t i = 0u; i < RhiIdTech8GiPass::MAX_HIZ_BATCH_MIPS; i++)
    {
        const uint32_t slot = 16u + i;
        if (i < batch.mipCount)
        {
            desc.addItem(nvrhi::BindingSetItem::Texture_UAV(
                slot, pHiZ, nvrhi::Format::RG16_FLOAT,
                nvrhi::TextureSubresourceSet(nvrhi::MipLevel(batch.baseMip + i), nvrhi::MipLevel(1u), 0u, 1u)));
        }
        else
        {
            desc.addItem(nvrhi::BindingSetItem::Texture_UAV(slot, pDummyUav));
        }
    }
}

nvrhi::TextureHandle CreateDummyHiZUavTexture(nvrhi::IDevice *pDevice)
{
    nvrhi::TextureDesc desc;
    desc.dimension = nvrhi::TextureDimension::Texture2D;
    desc.width = 1u;
    desc.height = 1u;
    desc.mipLevels = 1u;
    desc.format = nvrhi::Format::RG16_FLOAT;
    desc.isShaderResource = false;
    desc.isUAV = true;
    desc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    desc.keepInitialState = true;
    desc.debugName = "IdTech8 dummy HiZ UAV";
    return rhi::createTexture(pDevice, desc, desc.debugName);
}

nvrhi::TextureHandle CreateDummyRadianceUavTexture(nvrhi::IDevice *pDevice)
{
    nvrhi::TextureDesc desc;
    desc.dimension = nvrhi::TextureDimension::Texture2D;
    desc.width = 1u;
    desc.height = 1u;
    desc.mipLevels = 1u;
    desc.format = nvrhi::Format::RGBA16_FLOAT;
    desc.isShaderResource = false;
    desc.isUAV = true;
    desc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    desc.keepInitialState = true;
    desc.debugName = "IdTech8 dummy radiance UAV";
    return rhi::createTexture(pDevice, desc, desc.debugName);
}

uint32_t BuildRadianceMipBatches(uint32_t width,
                                 uint32_t height,
                                 uint32_t totalMips,
                                 std::array<HiZBatch, RhiIdTech8GiPass::MAX_SCREEN_RADIANCE_MIPS> &outBatches)
{
    uint32_t batchCount = 0u;
    uint32_t baseMip = 1u;
    while (baseMip < totalMips && batchCount < RhiIdTech8GiPass::MAX_SCREEN_RADIANCE_MIPS)
    {
        const uint32_t remaining = totalMips - baseMip;
        const uint32_t prevW = std::max(width >> (baseMip - 1u), 1u);
        const uint32_t prevH = std::max(height >> (baseMip - 1u), 1u);
        uint32_t count = 1u;
        if (remaining > 1u && IsEvenMipDim(prevW, prevH))
        {
            const uint32_t maxBatch = std::min(remaining, RhiIdTech8GiPass::MAX_RADIANCE_BATCH_MIPS);
            while (count < maxBatch)
            {
                const uint32_t curMip = baseMip + count - 1u;
                const uint32_t curW = std::max(width >> curMip, 1u);
                const uint32_t curH = std::max(height >> curMip, 1u);
                if (!IsEvenMipDim(curW, curH))
                {
                    break;
                }
                count++;
            }
        }
        outBatches[batchCount++] = HiZBatch{ baseMip, count };
        baseMip += count;
    }
    return batchCount;
}

} // namespace

bool RhiIdTech8GiPass::CreateSpecularLayouts()
{
    hiZBuildLayout = CreateSrvUavLayout(3u, 16u, MAX_HIZ_BATCH_MIPS);
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.addItem(nvrhi::BindingLayoutItem::PushConstants(0u, sizeof(HiZPushConstants)));
        hiZPushLayout = device->createBindingLayout(desc);
    }
    screenRadianceMipLayout = CreateSrvUavLayout(1u, 1u, MAX_RADIANCE_BATCH_MIPS);
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setShaderResourceOffset(0)
                                   .setUnorderedAccessViewOffset(0)
                                   .setConstantBufferOffset(0)
                                   .setSamplerOffset(0));
        for (uint32_t b = 0; b < 16u; b++)
        {
            desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(b));
        }
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(16u));
        desc.addItem(nvrhi::BindingLayoutItem::Sampler(17u));
        indSpecLayout = device->createBindingLayout(desc);
    }
    specUpscaleLayout = CreateSrvUavLayout(16u, 20u, 2u);
    return hiZBuildLayout != nullptr && hiZPushLayout != nullptr &&
           screenRadianceMipLayout != nullptr && indSpecLayout != nullptr &&
           specUpscaleLayout != nullptr;
}

bool RhiIdTech8GiPass::CreateSpecularPipelines()
{
    hiZBuildShader = rhi::loadShader(device, shaderFolderPath + HIZ_BUILD_SHADER_FILE,
                                     nvrhi::ShaderType::Compute, "CmBuildHiZDepth");
    screenRadianceMipShader = rhi::loadShader(device, shaderFolderPath + SCREEN_RADIANCE_MIP_SHADER_FILE,
                                              nvrhi::ShaderType::Compute, "CmScreenRadianceMip");
    indSpecShader = rhi::loadShader(device, shaderFolderPath + IND_SPEC_SHADER_FILE,
                                    nvrhi::ShaderType::Compute, "CmIndirectSpecularSsrRt");
    specUpscaleShader = rhi::loadShader(device, shaderFolderPath + SPEC_UPSCALE_SHADER_FILE,
                                        nvrhi::ShaderType::Compute, "CmIndirectSpecularTemporalUpscale");
    if (hiZBuildShader == nullptr || screenRadianceMipShader == nullptr ||
        indSpecShader == nullptr || specUpscaleShader == nullptr)
    {
        if (print)
        {
            print("Warning: RHI: failed to load Wave 3 specular compute shaders");
        }
        return false;
    }

    const nvrhi::SamplerDesc screenSamplerDesc = nvrhi::SamplerDesc()
        .setMinFilter(true)
        .setMagFilter(true)
        .setMipFilter(true)
        .setAllAddressModes(nvrhi::SamplerAddressMode::ClampToEdge);
    screenRadianceLinearSampler =
        rhi::createSampler(device, screenSamplerDesc, "IdTech8 screen radiance linear sampler");
    if (screenRadianceLinearSampler == nullptr)
    {
        if (print)
        {
            print("Warning: RHI: failed to create screen radiance linear sampler");
        }
        return false;
    }

    dummyHiZUavTex = CreateDummyHiZUavTexture(device);
    dummyRadianceUavTex = CreateDummyRadianceUavTexture(device);
    if (dummyHiZUavTex == nullptr || dummyRadianceUavTex == nullptr)
    {
        if (print)
        {
            print("Warning: RHI: failed to create dummy HiZ or radiance UAV texture");
        }
        return false;
    }

    {
        nvrhi::ComputePipelineDesc desc;
        desc.CS = hiZBuildShader;
        desc.bindingLayouts.push_back(hiZBuildLayout);
        desc.bindingLayouts.push_back(primaryPass->GetUniformLayout());
        desc.bindingLayouts.push_back(hiZPushLayout);
        hiZBuildPipeline = rhi::createComputePipeline(device, desc, "RhiIdTech8GiPass HiZ build");
    }

    {
        nvrhi::ComputePipelineDesc desc;
        desc.CS = screenRadianceMipShader;
        desc.bindingLayouts.push_back(screenRadianceMipLayout);
        desc.bindingLayouts.push_back(pushConstantLayout);
        screenRadianceMipPipeline =
            rhi::createComputePipeline(device, desc, "RhiIdTech8GiPass screen radiance mip");
    }

    {
        nvrhi::ComputePipelineDesc desc;
        desc.CS = indSpecShader;
        desc.bindingLayouts.push_back(primaryPass->GetTlasLayout());           // 0
        desc.bindingLayouts.push_back(indSpecLayout);                          // 1
        desc.bindingLayouts.push_back(primaryPass->GetUniformLayout());        // 2
        desc.bindingLayouts.push_back(primaryPass->GetVertexDataLayout());     // 3
        desc.bindingLayouts.push_back(textureTable->GetLayout());              // 4
        desc.bindingLayouts.push_back(indirectPass->GetBlueNoiseLayout());     // 5
        desc.bindingLayouts.push_back(
            directPass->GetLightLayout(rhi::LightSetConsumer::IndirectSpecular)); // 6
        desc.bindingLayouts.push_back(indirectPass->GetCubemapLayout());       // 7
        desc.bindingLayouts.push_back(indirectPass->GetRenderCubemapLayout()); // 8
        desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());           // 9
        desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());           // 10
        desc.bindingLayouts.push_back(primaryPass->GetRayStatsLayout());       // 11
        desc.bindingLayouts.push_back(pushConstantLayout);
        indSpecPipeline = rhi::createComputePipeline(device, desc, "RhiIdTech8GiPass indirect specular");
    }

    {
        nvrhi::ComputePipelineDesc desc;
        desc.CS = specUpscaleShader;
        desc.bindingLayouts.push_back(specUpscaleLayout);
        desc.bindingLayouts.push_back(primaryPass->GetUniformLayout());
        desc.bindingLayouts.push_back(pushConstantLayout);
        specUpscalePipeline = rhi::createComputePipeline(device, desc, "RhiIdTech8GiPass spec upscale");
    }

    return hiZBuildPipeline != nullptr && screenRadianceMipPipeline != nullptr &&
           indSpecPipeline != nullptr && specUpscalePipeline != nullptr;
}

bool RhiIdTech8GiPass::EnsureSpecularTargets(uint32_t width, uint32_t height, uint32_t fgW, uint32_t fgH)
{
    InvalidateSpecularSets();
    RetireTexture(specRawTex);
    specRawTex = CreateOwnedTexture(fgW, fgH, 1u, nvrhi::Format::RGBA16_FLOAT, "IdTech8 spec raw");

    const uint32_t hiZW = std::max(width >> 1u, 1u);
    const uint32_t hiZH = std::max(height >> 1u, 1u);
    const uint32_t newMips = ComputeHiZMipCount(hiZW, hiZH);
    if (hiZDepth == nullptr || hiZMipCount != newMips)
    {
        RetireTexture(hiZDepth);
        hiZDepth = CreateOwnedTexture(hiZW, hiZH, newMips, nvrhi::Format::RG16_FLOAT, "IdTech8 HiZ depth");
        hiZMipCount = (hiZDepth != nullptr) ? newMips : 0u;
    }

    for (uint32_t p = 0; p < 2; p++)
    {
        if (giUpscaledSpecular[p] == nullptr)
        {
            giUpscaledSpecular[p] = CreateOwnedTexture(
                width, height, 1u, nvrhi::Format::RGBA16_FLOAT, "IdTech8 gi upscaled spec");
        }
        if (specPrevMoments[p] == nullptr)
        {
            specPrevMoments[p] = CreateOwnedTexture(
                width, height, 1u, nvrhi::Format::R11G11B10_FLOAT, "IdTech8 spec moments");
        }
    }

    hasSpecularTargets = specRawTex != nullptr && hiZDepth != nullptr &&
                         giUpscaledSpecular[0] != nullptr && giUpscaledSpecular[1] != nullptr &&
                         specPrevMoments[0] != nullptr && specPrevMoments[1] != nullptr;
    specularTexturesClearPending = hasSpecularTargets;
    return hasSpecularTargets;
}

void RhiIdTech8GiPass::ClearPendingSpecularTargets(nvrhi::ICommandList *pCommandList)
{
    if (!specularTexturesClearPending || !hasSpecularTargets || pCommandList == nullptr)
    {
        return;
    }
    const nvrhi::Color zero(0.f, 0.f, 0.f, 0.f);
    for (uint32_t p = 0; p < 2; p++)
    {
        pCommandList->clearTextureFloat(giUpscaledSpecular[p], nvrhi::AllSubresources, zero);
        pCommandList->clearTextureFloat(specPrevMoments[p], nvrhi::AllSubresources, zero);
    }
    specularTexturesClearPending = false;
}

void RhiIdTech8GiPass::InvalidateScreenRadianceMipSets()
{
    for (uint32_t s = 0; s < 2u; s++)
    {
        for (uint32_t m = 0; m < MAX_SCREEN_RADIANCE_MIPS; m++)
        {
            RetireBindingSet(screenRadianceMipSets[s][m]);
        }
    }
}

void RhiIdTech8GiPass::InvalidateSpecularSets()
{
    for (uint32_t f = 0; f < MAX_FRAMES_IN_FLIGHT; f++)
    {
        for (uint32_t m = 0; m < MAX_HIZ_MIPS; m++)
        {
            RetireBindingSet(hiZBuildSets[f][m]);
        }
        for (uint32_t p = 0; p < 2; p++)
        {
            RetireBindingSet(indSpecSets[f][p]);
            indSpecScreenPrevKey[f][p] = nullptr;
            RetireBindingSet(specUpscaleSets[f][p]);
        }
    }
}

void RhiIdTech8GiPass::RetireSpecularTextures()
{
    RetireTexture(specRawTex);
    RetireTexture(hiZDepth);
    hiZMipCount = 0u;
    for (uint32_t p = 0; p < 2; p++)
    {
        RetireTexture(giUpscaledSpecular[p]);
        RetireTexture(specPrevMoments[p]);
    }
    hasSpecularTargets = false;
    specularTexturesClearPending = false;
}

void RhiIdTech8GiPass::DestroySpecularResources()
{
    InvalidateScreenRadianceMipSets();
    InvalidateSpecularSets();
    RetireSpecularTextures();

    hiZBuildPipeline = nullptr;
    screenRadianceMipPipeline = nullptr;
    indSpecPipeline = nullptr;
    specUpscalePipeline = nullptr;

    hiZBuildShader = nullptr;
    screenRadianceMipShader = nullptr;
    indSpecShader = nullptr;
    specUpscaleShader = nullptr;

    RetireTexture(dummyHiZUavTex);
    RetireTexture(dummyRadianceUavTex);

    hiZBuildLayout = nullptr;
    hiZPushLayout = nullptr;
    screenRadianceMipLayout = nullptr;
    indSpecLayout = nullptr;
    specUpscaleLayout = nullptr;
    screenRadianceLinearSampler = nullptr;
}

bool RhiIdTech8GiPass::EnsureHiZSets(uint32_t frameIndex, const FrameTarget &target)
{
    if (dummyHiZUavTex == nullptr)
    {
        return false;
    }

    std::array<HiZBatch, MAX_HIZ_MIPS> batches{};
    const uint32_t hiZW = std::max(target.width >> 1u, 1u);
    const uint32_t hiZH = std::max(target.height >> 1u, 1u);
    const uint32_t batchCount = BuildHiZBatches(hiZW, hiZH, hiZMipCount, batches);
    for (uint32_t b = 0u; b < batchCount; b++)
    {
        if (hiZBuildSets[frameIndex][b] == nullptr)
        {
            nvrhi::BindingSetDesc desc;
            desc.addItem(nvrhi::BindingSetItem::Texture_SRV(0u, target.fbTextures[9]));  // ViewDepth
            desc.addItem(nvrhi::BindingSetItem::Texture_SRV(1u, target.fbTextures[13])); // IsSky
            AddHiZBatchBindings(desc, hiZDepth, fallbackHiZTex, dummyHiZUavTex, batches[b]);
            hiZBuildSets[frameIndex][b] = device->createBindingSet(desc, hiZBuildLayout);
        }
        if (hiZBuildSets[frameIndex][b] == nullptr)
        {
            return false;
        }
    }
    return true;
}

bool RhiIdTech8GiPass::EnsureScreenRadianceMipSets(uint32_t slot)
{
    if (slot >= 2u || screenRadianceHistory[slot] == nullptr ||
        screenRadianceMipLayout == nullptr || dummyRadianceUavTex == nullptr)
    {
        return false;
    }

    const uint32_t mipCount = std::min(screenHistMipCount, MAX_SCREEN_RADIANCE_MIPS);
    std::array<HiZBatch, MAX_SCREEN_RADIANCE_MIPS> batches{};
    const uint32_t batchCount = BuildRadianceMipBatches(screenHistW, screenHistH, mipCount, batches);
    for (uint32_t b = 0u; b < batchCount; b++)
    {
        if (screenRadianceMipSets[slot][b] == nullptr)
        {
            const HiZBatch &batch = batches[b];
            nvrhi::BindingSetDesc desc;
            desc.addItem(nvrhi::BindingSetItem::Texture_SRV(
                0u, screenRadianceHistory[slot], nvrhi::Format::RGBA16_FLOAT,
                nvrhi::TextureSubresourceSet(nvrhi::MipLevel(batch.baseMip - 1u), nvrhi::MipLevel(1u), 0u, 1u)));
            for (uint32_t i = 0u; i < MAX_RADIANCE_BATCH_MIPS; i++)
            {
                const uint32_t uavSlot = 1u + i;
                if (i < batch.mipCount)
                {
                    desc.addItem(nvrhi::BindingSetItem::Texture_UAV(
                        uavSlot, screenRadianceHistory[slot], nvrhi::Format::RGBA16_FLOAT,
                        nvrhi::TextureSubresourceSet(nvrhi::MipLevel(batch.baseMip + i), nvrhi::MipLevel(1u), 0u, 1u)));
                }
                else
                {
                    desc.addItem(nvrhi::BindingSetItem::Texture_UAV(uavSlot, dummyRadianceUavTex));
                }
            }
            screenRadianceMipSets[slot][b] = device->createBindingSet(desc, screenRadianceMipLayout);
        }
        if (screenRadianceMipSets[slot][b] == nullptr)
        {
            return false;
        }
    }
    return true;
}

void RhiIdTech8GiPass::DispatchScreenRadianceMips(nvrhi::ICommandList *pCommandList,
                                                  uint32_t slot,
                                                  uint32_t width,
                                                  uint32_t height)
{
    if (pCommandList == nullptr || slot >= 2u || screenHistMipCount <= 1u ||
        screenRadianceMipPipeline == nullptr || screenRadianceHistory[slot] == nullptr ||
        !EnsureScreenRadianceMipSets(slot))
    {
        return;
    }

    nvrhi::ITexture *const pHist = screenRadianceHistory[slot].Get();
    const uint32_t mipCount = std::min(screenHistMipCount, MAX_SCREEN_RADIANCE_MIPS);
    std::array<HiZBatch, MAX_SCREEN_RADIANCE_MIPS> batches{};
    const uint32_t batchCount = BuildRadianceMipBatches(width, height, mipCount, batches);
    for (uint32_t b = 0u; b < batchCount; b++)
    {
        const HiZBatch &batch = batches[b];
        const uint32_t dst0W = std::max(width >> batch.baseMip, 1u);
        const uint32_t dst0H = std::max(height >> batch.baseMip, 1u);
        const nvrhi::TextureSubresourceSet subres(
            nvrhi::MipLevel(batch.baseMip), nvrhi::MipLevel(batch.mipCount), 0u, 1u);
        pCommandList->setTextureState(pHist, subres, nvrhi::ResourceStates::UnorderedAccess);
        pCommandList->commitBarriers();

        nvrhi::ComputeState state;
        state.pipeline = screenRadianceMipPipeline;
        state.addBindingSet(screenRadianceMipSets[slot][b]);
        pCommandList->setComputeState(state);
        pCommandList->setPushConstants(&batch.mipCount, sizeof(batch.mipCount));
        pCommandList->dispatch((dst0W + 7u) / 8u, (dst0H + 7u) / 8u, 1u);

        pCommandList->setTextureState(pHist, subres, nvrhi::ResourceStates::NonPixelShaderResource);
        pCommandList->commitBarriers();
    }
}

bool RhiIdTech8GiPass::EnsureIndSpecSet(uint32_t frameIndex, const FrameTarget &target,
                                        uint32_t curSlot, nvrhi::ITexture *pScreenPrev)
{
    if (screenRadianceLinearSampler == nullptr)
    {
        return false;
    }
    if (indSpecSets[frameIndex][curSlot] != nullptr && indSpecScreenPrevKey[frameIndex][curSlot] == pScreenPrev)
    {
        return true;
    }

    RetireBindingSet(indSpecSets[frameIndex][curSlot]);
    nvrhi::BindingSetDesc desc;
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(0u, target.fbTextures[0]));   // Normal
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(1u, target.fbTextures[1]));   // NormalGeometry
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(2u, target.fbTextures[2]));   // MetallicRoughness
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(3u, target.fbTextures[3]));   // SurfacePosition
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(4u, target.fbTextures[4]));   // ViewDirection
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(5u, target.fbTextures[5]));   // Throughput
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(6u, target.fbTextures[6]));   // Albedo
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(7u, target.fbTextures[7]));   // Cluster
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(8u, target.fbTextures[9]));   // ViewDepth
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(9u, target.fbTextures[10]));  // ViewDepthPrev
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(10u, target.fbTextures[11])); // SurfacePositionPrev
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(11u, target.fbTextures[12])); // NormalGeometryPrev
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(12u, target.fbTextures[13])); // IsSky
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(13u, pScreenPrev));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(14u, hiZDepth));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(15u, giUpscaledDiffuse[curSlot]));
    desc.addItem(nvrhi::BindingSetItem::Texture_UAV(16u, specRawTex));
    desc.addItem(nvrhi::BindingSetItem::Sampler(17u, screenRadianceLinearSampler));
    indSpecSets[frameIndex][curSlot] = device->createBindingSet(desc, indSpecLayout);
    indSpecScreenPrevKey[frameIndex][curSlot] = pScreenPrev;
    return indSpecSets[frameIndex][curSlot] != nullptr;
}

bool RhiIdTech8GiPass::EnsureSpecUpscaleSet(uint32_t frameIndex, const FrameTarget &target, uint32_t curSlot)
{
    if (specUpscaleSets[frameIndex][curSlot] != nullptr)
    {
        return true;
    }

    const uint32_t prevSlot = curSlot ^ 1u;
    nvrhi::BindingSetDesc desc;
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(0u, specRawTex));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(1u, giUpscaledDiffuse[curSlot]));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(2u, target.fbTextures[0]));   // Normal
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(3u, target.fbTextures[1]));   // NormalGeometry
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(4u, target.fbTextures[2]));   // MetallicRoughness
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(5u, target.fbTextures[3]));   // SurfacePosition
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(6u, target.fbTextures[4]));   // ViewDirection
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(7u, target.fbTextures[5]));   // Throughput
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(8u, target.fbTextures[8]));   // Motion
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(9u, target.fbTextures[9]));   // ViewDepth
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(10u, target.fbTextures[10])); // ViewDepthPrev
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(11u, target.fbTextures[12])); // NormalGeometryPrev
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(12u, target.fbTextures[11])); // SurfacePositionPrev
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(13u, target.fbTextures[13])); // IsSky
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(14u, giUpscaledSpecular[prevSlot]));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(15u, specPrevMoments[prevSlot]));
    desc.addItem(nvrhi::BindingSetItem::Texture_UAV(20u, giUpscaledSpecular[curSlot]));
    desc.addItem(nvrhi::BindingSetItem::Texture_UAV(21u, specPrevMoments[curSlot]));
    specUpscaleSets[frameIndex][curSlot] = device->createBindingSet(desc, specUpscaleLayout);
    return specUpscaleSets[frameIndex][curSlot] != nullptr;
}

void RhiIdTech8GiPass::DispatchHiZMips(nvrhi::ICommandList *pCommandList,
                                       uint32_t frameIndex,
                                       const FrameTarget &target)
{
    std::array<HiZBatch, MAX_HIZ_MIPS> batches{};
    const uint32_t hiZW = std::max(target.width >> 1u, 1u);
    const uint32_t hiZH = std::max(target.height >> 1u, 1u);
    const uint32_t batchCount = BuildHiZBatches(hiZW, hiZH, hiZMipCount, batches);
    subpassTimers.Begin(pCommandList, rhi::IDTECH8_TIMER_INDSPEC_HIZ);
    for (uint32_t b = 0u; b < batchCount; b++)
    {
        const HiZBatch &batch = batches[b];
        const uint32_t baseW = std::max(hiZW >> batch.baseMip, 1u);
        const uint32_t baseH = std::max(hiZH >> batch.baseMip, 1u);
        const HiZPushConstants push{ batch.baseMip, batch.mipCount };
        nvrhi::ComputeState state;
        state.pipeline = hiZBuildPipeline;
        state.addBindingSet(hiZBuildSets[frameIndex][b]);
        state.addBindingSet(target.uniformSet);
        pCommandList->setComputeState(state);
        pCommandList->setPushConstants(&push, sizeof(push));
        pCommandList->dispatch((baseW + 7u) / 8u, (baseH + 7u) / 8u, 1u);
    }
    subpassTimers.End(pCommandList, rhi::IDTECH8_TIMER_INDSPEC_HIZ);
}

void RhiIdTech8GiPass::DispatchHiZAndSpecular(nvrhi::ICommandList *pCommandList,
                                              uint32_t frameIndex,
                                              FrameTarget &target,
                                              const SpecularDispatchParams &params)
{
    if (!hasSpecularTargets || hiZMipCount == 0u || hiZBuildPipeline == nullptr ||
        indSpecPipeline == nullptr || specUpscalePipeline == nullptr ||
        !EnsureHiZSets(frameIndex, target) ||
        !EnsureIndSpecSet(frameIndex, target, params.curSlot, params.pScreenPrev) ||
        !EnsureSpecUpscaleSet(frameIndex, target, params.curSlot))
    {
        return;
    }

    nvrhi::BindingSetHandle lightSet =
        directPass->GetLightSet(frameIndex, rhi::LightSetConsumer::IndirectSpecular);
    nvrhi::BindingSetHandle blueNoiseSet = indirectPass->GetBlueNoiseSet();
    nvrhi::BindingSetHandle cubemapTable = indirectPass->GetCubemapTable();
    nvrhi::BindingSetHandle renderCubemapSet = indirectPass->GetRenderCubemapSet();
    if (lightSet == nullptr || blueNoiseSet == nullptr || cubemapTable == nullptr || renderCubemapSet == nullptr)
    {
        return;
    }

    DispatchHiZMips(pCommandList, frameIndex, target);

    subpassTimers.Begin(pCommandList, rhi::IDTECH8_TIMER_INDSPEC_TRACE);
    {
        const uint32_t screenMips = std::clamp(screenHistMipCount, 1u, RhiIdTech8GiPass::MAX_SCREEN_RADIANCE_MIPS);
        const uint32_t specFlags = ((hiZMipCount + 1u) & 0xFFu) |
                                   (params.screenPrevValid ? 0x100u : 0u) |
                                   ((screenMips & 0xFFu) << 16u);
        const uint32_t fgW = (target.width + params.fgStep - 1u) / params.fgStep;
        const uint32_t fgH = (target.height + params.fgStep - 1u) / params.fgStep;
        nvrhi::ComputeState state;
        state.pipeline = indSpecPipeline;
        state.addBindingSet(target.tlasSet);
        state.addBindingSet(indSpecSets[frameIndex][params.curSlot]);
        state.addBindingSet(target.uniformSet);
        state.addBindingSet(target.vertexDataSet);
        state.addBindingSet(textureTable->GetTable());
        state.addBindingSet(blueNoiseSet);
        state.addBindingSet(lightSet);
        state.addBindingSet(cubemapTable);
        state.addBindingSet(renderCubemapSet);
        state.addBindingSet(primaryPass->GetHoleSet());
        state.addBindingSet(primaryPass->GetHoleSet());
        state.addBindingSet(primaryPass->GetRayStatsSet(frameIndex));
        pCommandList->setComputeState(state);
        pCommandList->setPushConstants(&specFlags, sizeof(specFlags));
        pCommandList->dispatch((fgW + 7u) / 8u, (fgH + 7u) / 8u, 1u);
    }
    subpassTimers.End(pCommandList, rhi::IDTECH8_TIMER_INDSPEC_TRACE);

    subpassTimers.Begin(pCommandList, rhi::IDTECH8_TIMER_INDSPEC_UPSCALE);
    {
        const uint32_t resetFlag = params.resetHistory ? 1u : 0u;
        nvrhi::ComputeState state;
        state.pipeline = specUpscalePipeline;
        state.addBindingSet(specUpscaleSets[frameIndex][params.curSlot]);
        state.addBindingSet(target.uniformSet);
        pCommandList->setComputeState(state);
        pCommandList->setPushConstants(&resetFlag, sizeof(resetFlag));
        pCommandList->dispatch((target.width + 7u) / 8u, (target.height + 7u) / 8u, 1u);
    }
    subpassTimers.End(pCommandList, rhi::IDTECH8_TIMER_INDSPEC_UPSCALE);
}

} // namespace qray
