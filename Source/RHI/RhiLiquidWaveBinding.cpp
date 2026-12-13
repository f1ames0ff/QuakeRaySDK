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

#include "RhiLiquidWaveBinding.h"
#include "RhiFrameContext.h"
#include "RhiResources.h"

#include <utility>

namespace qray::rhi
{

bool RhiLiquidWaveBinding::Create(nvrhi::IDevice *pDevice, RhiFrameContext *pFrames, nvrhi::ShaderType visibility)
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
    desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(2));
    desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(3));
    desc.addItem(nvrhi::BindingLayoutItem::Sampler(4));
    layout = device->createBindingLayout(desc);

    nvrhi::BufferDesc countersDesc;
    countersDesc.byteSize = 16u;
    countersDesc.structStride = sizeof(uint32_t);
    countersDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    countersDesc.keepInitialState = true;
    fallbackCounters = createBuffer(device, countersDesc, "Liquid wave fallback counters");

    nvrhi::BufferDesc hashDesc;
    hashDesc.byteSize = 16u;
    hashDesc.structStride = 16u;
    hashDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    hashDesc.keepInitialState = true;
    fallbackHash = createBuffer(device, hashDesc, "Liquid wave fallback hash");

    nvrhi::BufferDesc metaDesc;
    metaDesc.byteSize = 48u;
    metaDesc.structStride = 48u;
    metaDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    metaDesc.keepInitialState = true;
    fallbackTileMeta = createBuffer(device, metaDesc, "Liquid wave fallback tile meta");

    nvrhi::TextureDesc atlasDesc;
    atlasDesc.dimension = nvrhi::TextureDimension::Texture2DArray;
    atlasDesc.width = 1u;
    atlasDesc.height = 1u;
    atlasDesc.arraySize = 1u;
    atlasDesc.mipLevels = 1u;
    atlasDesc.format = nvrhi::Format::RGBA16_FLOAT;
    atlasDesc.isShaderResource = true;
    atlasDesc.isUAV = true;
    atlasDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    atlasDesc.keepInitialState = true;
    fallbackAtlas = createTexture(device, atlasDesc, "Liquid wave fallback atlas");

    fallbackSampler = createSampler(
        device,
        nvrhi::SamplerDesc()
            .setMinFilter(true)
            .setMagFilter(true)
            .setMipFilter(true)
            .setAllAddressModes(nvrhi::SamplerAddressMode::Clamp),
        "Liquid wave fallback sampler");

    if (layout == nullptr || fallbackCounters == nullptr || fallbackHash == nullptr ||
        fallbackTileMeta == nullptr || fallbackAtlas == nullptr || fallbackSampler == nullptr)
    {
        return false;
    }

    return SetResources(nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
}

void RhiLiquidWaveBinding::EnsureFallbackInitialized(nvrhi::ICommandList *pCommandList)
{
    if (fallbackInitialized || pCommandList == nullptr ||
        fallbackCounters == nullptr || fallbackHash == nullptr ||
        fallbackTileMeta == nullptr || fallbackAtlas == nullptr)
    {
        return;
    }

    const uint32_t zeroCounters[4] = {};
    const uint32_t zeroHash[4] = {};
    const uint32_t zeroMeta[12] = {};
    writeBuffer(pCommandList, fallbackCounters, zeroCounters, sizeof(zeroCounters));
    writeBuffer(pCommandList, fallbackHash, zeroHash, sizeof(zeroHash));
    writeBuffer(pCommandList, fallbackTileMeta, zeroMeta, sizeof(zeroMeta));
    pCommandList->clearTextureFloat(fallbackAtlas, nvrhi::AllSubresources, nvrhi::Color(0.0f));

    pCommandList->setBufferState(fallbackCounters, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setBufferState(fallbackHash, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setBufferState(fallbackTileMeta, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setTextureState(fallbackAtlas, nvrhi::AllSubresources, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->commitBarriers();
    fallbackInitialized = true;
}

namespace
{

bool IsAnyWaveResourceMissing(nvrhi::IBuffer *pCounters,
                              nvrhi::IBuffer *pHashTable,
                              nvrhi::IBuffer *pTileMeta,
                              nvrhi::ITexture *pAtlas0,
                              nvrhi::ITexture *pAtlas1,
                              nvrhi::ISampler *pSampler)
{
    return pCounters == nullptr || pHashTable == nullptr || pTileMeta == nullptr ||
           pAtlas0 == nullptr || pAtlas1 == nullptr || pSampler == nullptr;
}

} // namespace

bool RhiLiquidWaveBinding::MatchesCurrentResources(nvrhi::IBuffer *pCounters,
                                                   nvrhi::IBuffer *pHashTable,
                                                   nvrhi::IBuffer *pTileMeta,
                                                   nvrhi::ITexture *pAtlas0,
                                                   nvrhi::ITexture *pAtlas1,
                                                   nvrhi::ISampler *pSampler) const
{
    return countersBuffer.Get() == pCounters && hashTableBuffer.Get() == pHashTable &&
           tileMetaBuffer.Get() == pTileMeta && atlasTextures[0].Get() == pAtlas0 &&
           atlasTextures[1].Get() == pAtlas1 && sampler.Get() == pSampler;
}

bool RhiLiquidWaveBinding::SetResources(nvrhi::IBuffer *pCounters,
                                        nvrhi::IBuffer *pHashTable,
                                        nvrhi::IBuffer *pTileMeta,
                                        nvrhi::ITexture *pAtlas0,
                                        nvrhi::ITexture *pAtlas1,
                                        nvrhi::ISampler *pSampler)
{
    if (device == nullptr || frames == nullptr || layout == nullptr)
    {
        return false;
    }

    if (IsAnyWaveResourceMissing(pCounters, pHashTable, pTileMeta, pAtlas0, pAtlas1, pSampler))
    {
        pCounters = fallbackCounters.Get();
        pHashTable = fallbackHash.Get();
        pTileMeta = fallbackTileMeta.Get();
        pAtlas0 = fallbackAtlas.Get();
        pAtlas1 = fallbackAtlas.Get();
        pSampler = fallbackSampler.Get();
    }

    if (sets[0] != nullptr && sets[1] != nullptr &&
        MatchesCurrentResources(pCounters, pHashTable, pTileMeta, pAtlas0, pAtlas1, pSampler))
    {
        return true;
    }

    nvrhi::ITexture *atlases[2] = { pAtlas0, pAtlas1 };
    nvrhi::BindingSetHandle built[2];
    for (uint32_t i = 0u; i < 2u; i++)
    {
        nvrhi::BindingSetDesc desc;
        desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, pCounters));
        desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1, pHashTable));
        desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(2, pTileMeta));
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(
            3, atlases[i], nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture2DArray));
        desc.addItem(nvrhi::BindingSetItem::Sampler(4, pSampler));

        built[i] = device->createBindingSet(desc, layout);
        if (built[i] == nullptr)
        {
            return false;
        }
    }

    for (uint32_t i = 0u; i < 2u; i++)
    {
        if (sets[i] != nullptr)
        {
            frames->Retire(sets[i]);
        }
        sets[i] = std::move(built[i]);
        atlasTextures[i] = atlases[i];
    }

    countersBuffer = pCounters;
    hashTableBuffer = pHashTable;
    tileMetaBuffer = pTileMeta;
    sampler = pSampler;
    return true;
}

} // namespace qray::rhi
