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

#include "RhiSurfaceStainBinding.h"
#include "RhiFrameContext.h"
#include "RhiResources.h"

#include <cstdint>
#include <utility>

namespace qray::rhi
{

bool RhiSurfaceStainBinding::Create(nvrhi::IDevice *pDevice, RhiFrameContext *pFrames, nvrhi::ShaderType visibility)
{
    device = pDevice;
    frames = pFrames;
    fallbackInitialized = false;
    if (device == nullptr || frames == nullptr)
    {
        return false;
    }

    nvrhi::BindingLayoutDesc desc;
    desc.visibility = visibility;
    desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                               .setConstantBufferOffset(0)
                               .setShaderResourceOffset(0)
                               .setSamplerOffset(0)
                               .setUnorderedAccessViewOffset(0));
    desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0));
    desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1));
    desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(2));
    desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(3));
    desc.addItem(nvrhi::BindingLayoutItem::Sampler(4));
    desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(5));
    desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(6));
    layout = device->createBindingLayout(desc);

    nvrhi::BufferDesc countersDesc;
    countersDesc.byteSize = 64u;
    countersDesc.structStride = sizeof(uint32_t);
    countersDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    countersDesc.keepInitialState = true;
    fallbackCounters = createBuffer(device, countersDesc, "Surface stain fallback counters");

    nvrhi::BufferDesc hashDesc;
    hashDesc.byteSize = 16u;
    hashDesc.structStride = 16u;
    hashDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    hashDesc.keepInitialState = true;
    fallbackHash = createBuffer(device, hashDesc, "Surface stain fallback hash");

    nvrhi::TextureDesc albedoDesc;
    albedoDesc.dimension = nvrhi::TextureDimension::Texture2DArray;
    albedoDesc.width = 1u;
    albedoDesc.height = 1u;
    albedoDesc.arraySize = 1u;
    albedoDesc.mipLevels = 1u;
    albedoDesc.format = nvrhi::Format::RGBA8_UNORM;
    albedoDesc.isShaderResource = true;
    albedoDesc.isUAV = true;
    albedoDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    albedoDesc.keepInitialState = true;
    fallbackAlbedo = createTexture(device, albedoDesc, "Surface stain fallback albedo");

    nvrhi::TextureDesc surfDesc = albedoDesc;
    surfDesc.format = nvrhi::Format::RG8_UNORM;
    fallbackSurface = createTexture(device, surfDesc, "Surface stain fallback surface");

    fallbackSampler = createSampler(
        device,
        nvrhi::SamplerDesc()
            .setMinFilter(true)
            .setMagFilter(true)
            .setMipFilter(true)
            .setAllAddressModes(nvrhi::SamplerAddressMode::Clamp),
        "Surface stain fallback sampler");

    nvrhi::BufferDesc entry80Desc;
    entry80Desc.byteSize = 80u;
    entry80Desc.structStride = 80u;
    entry80Desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    entry80Desc.keepInitialState = true;
    fallbackWaterWetVolumes = createBuffer(device, entry80Desc, "Surface stain fallback water wet volumes");
    fallbackTracedDecals = createBuffer(device, entry80Desc, "Surface stain fallback traced decals");

    if (layout == nullptr || fallbackCounters == nullptr || fallbackHash == nullptr ||
        fallbackAlbedo == nullptr || fallbackSurface == nullptr || fallbackSampler == nullptr ||
        fallbackWaterWetVolumes == nullptr || fallbackTracedDecals == nullptr)
    {
        return false;
    }

    return SetResources(nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
}

void RhiSurfaceStainBinding::EnsureFallbackInitialized(nvrhi::ICommandList *pCommandList)
{
    if (fallbackInitialized || pCommandList == nullptr ||
        fallbackCounters == nullptr || fallbackHash == nullptr ||
        fallbackAlbedo == nullptr || fallbackSurface == nullptr ||
        fallbackWaterWetVolumes == nullptr || fallbackTracedDecals == nullptr)
    {
        return;
    }

    const uint32_t zeroCounters[16] = {};
    const uint32_t zeroHash[4] = {};
    const uint32_t zeroEntry80[20] = {};
    writeBuffer(pCommandList, fallbackCounters, zeroCounters, sizeof(zeroCounters));
    writeBuffer(pCommandList, fallbackHash, zeroHash, sizeof(zeroHash));
    writeBuffer(pCommandList, fallbackWaterWetVolumes, zeroEntry80, sizeof(zeroEntry80));
    writeBuffer(pCommandList, fallbackTracedDecals, zeroEntry80, sizeof(zeroEntry80));
    pCommandList->clearTextureFloat(fallbackAlbedo, nvrhi::AllSubresources, nvrhi::Color(0.0f));
    pCommandList->clearTextureFloat(fallbackSurface, nvrhi::AllSubresources, nvrhi::Color(0.0f));

    pCommandList->setBufferState(fallbackCounters, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setBufferState(fallbackHash, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setBufferState(fallbackWaterWetVolumes, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setBufferState(fallbackTracedDecals, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setTextureState(fallbackAlbedo, nvrhi::AllSubresources, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setTextureState(fallbackSurface, nvrhi::AllSubresources, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->commitBarriers();
    fallbackInitialized = true;
}

struct StainResourceRefs
{
    const nvrhi::IBuffer *counters = nullptr;
    const nvrhi::IBuffer *hashTable = nullptr;
    const nvrhi::ITexture *albedo = nullptr;
    const nvrhi::ITexture *surface = nullptr;
    const nvrhi::ISampler *sampler = nullptr;
    const nvrhi::IBuffer *waterWetVolumes = nullptr;
    const nvrhi::IBuffer *tracedDecals = nullptr;
};

bool MatchesCachedStainResources(const nvrhi::BindingSetHandle &set,
                                 const StainResourceRefs &cached,
                                 const StainResourceRefs &next)
{
    return set != nullptr &&
           cached.counters == next.counters &&
           cached.hashTable == next.hashTable &&
           cached.albedo == next.albedo &&
           cached.surface == next.surface &&
           cached.sampler == next.sampler &&
           cached.waterWetVolumes == next.waterWetVolumes &&
           cached.tracedDecals == next.tracedDecals;
}

bool RhiSurfaceStainBinding::SetResources(nvrhi::IBuffer *pCounters,
                                          nvrhi::IBuffer *pHashTable,
                                          nvrhi::ITexture *pAlbedo,
                                          nvrhi::ITexture *pSurface,
                                          nvrhi::ISampler *pSampler,
                                          nvrhi::IBuffer *pWaterWetVolumes,
                                          nvrhi::IBuffer *pTracedDecals)
{
    if (device == nullptr || frames == nullptr || layout == nullptr)
    {
        return false;
    }

    const bool anyMissing = pCounters == nullptr || pHashTable == nullptr ||
                            pAlbedo == nullptr || pSurface == nullptr || pSampler == nullptr;
    if (anyMissing)
    {
        pCounters = fallbackCounters.Get();
        pHashTable = fallbackHash.Get();
        pAlbedo = fallbackAlbedo.Get();
        pSurface = fallbackSurface.Get();
        pSampler = fallbackSampler.Get();
    }
    pWaterWetVolumes = (pWaterWetVolumes != nullptr) ? pWaterWetVolumes : fallbackWaterWetVolumes.Get();
    pTracedDecals = (pTracedDecals != nullptr) ? pTracedDecals : fallbackTracedDecals.Get();

    const StainResourceRefs cached{
        countersBuffer.Get(), hashTableBuffer.Get(), albedoTexture.Get(), surfaceTexture.Get(), sampler.Get(),
        waterWetVolumesBuffer.Get(), tracedDecalsBuffer.Get(),
    };
    const StainResourceRefs requested{
        pCounters, pHashTable, pAlbedo, pSurface, pSampler, pWaterWetVolumes, pTracedDecals,
    };
    if (MatchesCachedStainResources(set, cached, requested))
    {
        return true;
    }

    nvrhi::BindingSetDesc desc;
    desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, pCounters));
    desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1, pHashTable));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(
        2, pAlbedo, nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture2DArray));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(
        3, pSurface, nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture2DArray));
    desc.addItem(nvrhi::BindingSetItem::Sampler(4, pSampler));
    desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(5, pWaterWetVolumes));
    desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(6, pTracedDecals));

    auto next = device->createBindingSet(desc, layout);
    if (next == nullptr)
    {
        return false;
    }

    frames->Retire(set);
    set = std::move(next);
    countersBuffer = pCounters;
    hashTableBuffer = pHashTable;
    albedoTexture = pAlbedo;
    surfaceTexture = pSurface;
    sampler = pSampler;
    waterWetVolumesBuffer = pWaterWetVolumes;
    tracedDecalsBuffer = pTracedDecals;
    return true;
}

} // namespace qray::rhi
