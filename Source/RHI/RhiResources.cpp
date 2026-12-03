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

#include "RhiResources.h"

#include <vulkan/vulkan.h>

#include <algorithm>
#include <string>

namespace qray::rhi
{

nvrhi::BufferHandle createBuffer(nvrhi::IDevice *device, const nvrhi::BufferDesc &desc, std::string_view debugName)
{
    nvrhi::BufferDesc namedDesc = desc;
    namedDesc.debugName = std::string(debugName);

    return device->createBuffer(namedDesc);
}

nvrhi::TextureHandle createTexture(nvrhi::IDevice *device, const nvrhi::TextureDesc &desc, std::string_view debugName)
{
    nvrhi::TextureDesc namedDesc = desc;
    namedDesc.debugName = std::string(debugName);

    return device->createTexture(namedDesc);
}

nvrhi::SamplerHandle createSampler(nvrhi::IDevice *device, const nvrhi::SamplerDesc &desc, std::string_view debugName)
{
    // nvrhi::SamplerDesc has no debugName at the pinned revision, so the name is not applied.
    (void)debugName;

    return device->createSampler(desc);
}

void writeBuffer(nvrhi::ICommandList *commandList, nvrhi::IBuffer *buffer, const void *data, size_t size, size_t offset)
{
    commandList->writeBuffer(buffer, data, size, uint64_t(offset));
}

nvrhi::TextureHandle createWhiteTexture(nvrhi::IDevice *device, nvrhi::ICommandList *commandList, std::string_view debugName)
{
    nvrhi::TextureDesc desc;
    desc.width = 1;
    desc.height = 1;
    desc.format = nvrhi::Format::RGBA8_UNORM;
    desc.isShaderResource = true;

    // The texture rests in ShaderResource, and that is what initialState has to say. It is not
    // CopyDest: NVRHI's writeTexture moves the texture to CopyDest by itself (it places the
    // undefined -> TransferDst barrier as the first use), while initialState is the state that
    // keepInitialState restores at the end of every command list. With CopyDest there, the
    // setTextureState(ShaderResource) below would be undone on close and every sampling pass
    // would have to transition the texture again. With ShaderResource there, the tracker starts
    // every later command list already knowing the texture is samplable, so no pass needs a
    // beginTrackingTextureState call and no state change is emitted per frame.
    desc.initialState = nvrhi::ResourceStates::ShaderResource;
    desc.keepInitialState = true;

    nvrhi::TextureHandle texture = createTexture(device, desc, debugName);
    if (texture == nullptr)
    {
        return nullptr;
    }

    const uint32_t white = uint32_t(0xFFFFFFFF);
    commandList->writeTexture(texture, 0, 0, &white, sizeof(white));

    // writeTexture only guarantees CopyDest; this turns the texture into a shader resource now
    // (a CopyDest -> ShaderResource barrier goes into this command list) and, because the
    // resting state above equals it, the close of the command list leaves it there.
    commandList->setTextureState(texture, nvrhi::AllSubresources, nvrhi::ResourceStates::ShaderResource);

    return texture;
}

namespace
{

struct CubemapMipRange
{
    uint32_t baseSize = 1;
    uint32_t mipLevels = 1;
    uint32_t baseLayer = 0;
    uint32_t layerCount = 0;
};

void BlitCubemapMipChain(VkCommandBuffer cmd, VkImage image, const CubemapMipRange &range)
{
    for (uint32_t mip = 1; mip < range.mipLevels; ++mip)
    {
        const uint32_t srcSize = std::max(1u, range.baseSize >> (mip - 1));
        const uint32_t dstSize = std::max(1u, range.baseSize >> mip);

        VkImageBlit blit = {};
        blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        blit.srcSubresource.mipLevel = mip - 1;
        blit.srcSubresource.baseArrayLayer = range.baseLayer;
        blit.srcSubresource.layerCount = range.layerCount;
        blit.srcOffsets[0] = { 0, 0, 0 };
        blit.srcOffsets[1] = { int32_t(srcSize), int32_t(srcSize), 1 };

        blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        blit.dstSubresource.mipLevel = mip;
        blit.dstSubresource.baseArrayLayer = range.baseLayer;
        blit.dstSubresource.layerCount = range.layerCount;
        blit.dstOffsets[0] = { 0, 0, 0 };
        blit.dstOffsets[1] = { int32_t(dstSize), int32_t(dstSize), 1 };

        vkCmdBlitImage(
            cmd,
            image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            1, &blit, VK_FILTER_LINEAR);

        if (mip + 1 < range.mipLevels)
        {
            VkImageMemoryBarrier barrier = {};
            barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = image;
            barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            barrier.subresourceRange.baseMipLevel = mip;
            barrier.subresourceRange.levelCount = 1;
            barrier.subresourceRange.baseArrayLayer = range.baseLayer;
            barrier.subresourceRange.layerCount = range.layerCount;

            vkCmdPipelineBarrier(
                cmd,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                0,
                0, nullptr,
                0, nullptr,
                1, &barrier);
        }
    }
}

void GenerateCubemapRangeMips(nvrhi::ICommandList *commandList,
                              nvrhi::ITexture *cubemap,
                              const CubemapMipRange &requested,
                              nvrhi::ResourceStates finalState)
{
    if (commandList == nullptr || cubemap == nullptr)
    {
        return;
    }

    const uint32_t arraySize = cubemap->getDesc().arraySize;
    if (requested.mipLevels <= 1 || requested.baseLayer >= arraySize || requested.layerCount == 0)
    {
        commandList->setTextureState(cubemap, nvrhi::AllSubresources, finalState);
        return;
    }

    CubemapMipRange range = requested;
    range.layerCount = std::min(range.layerCount, arraySize - range.baseLayer);
    const auto baseSlice = nvrhi::ArraySlice(range.baseLayer);
    const auto sliceCount = nvrhi::ArraySlice(range.layerCount);

    commandList->setTextureState(
        cubemap,
        nvrhi::TextureSubresourceSet(0, 1, baseSlice, sliceCount),
        nvrhi::ResourceStates::CopySource);
    commandList->setTextureState(
        cubemap,
        nvrhi::TextureSubresourceSet(1, nvrhi::MipLevel(range.mipLevels - 1), baseSlice, sliceCount),
        nvrhi::ResourceStates::CopyDest);
    commandList->commitBarriers();

    const VkCommandBuffer cmd = static_cast<VkCommandBuffer>(
        commandList->getNativeObject(nvrhi::ObjectTypes::VK_CommandBuffer).pointer);
    const VkImage image = static_cast<VkImage>(
        cubemap->getNativeObject(nvrhi::ObjectTypes::VK_Image).pointer);

    if (cmd == VK_NULL_HANDLE || image == VK_NULL_HANDLE)
    {
        commandList->setTextureState(cubemap, nvrhi::AllSubresources, finalState);
        return;
    }

    BlitCubemapMipChain(cmd, image, range);

    commandList->beginTrackingTextureState(
        cubemap,
        nvrhi::TextureSubresourceSet(0, nvrhi::MipLevel(range.mipLevels - 1), baseSlice, sliceCount),
        nvrhi::ResourceStates::CopySource);
    commandList->beginTrackingTextureState(
        cubemap,
        nvrhi::TextureSubresourceSet(nvrhi::MipLevel(range.mipLevels - 1), 1, baseSlice, sliceCount),
        nvrhi::ResourceStates::CopyDest);
    commandList->setTextureState(cubemap, nvrhi::AllSubresources, finalState);
}

} // namespace

void generateCubemapMips(nvrhi::ICommandList *commandList,
                         nvrhi::ITexture *cubemap,
                         uint32_t baseSize,
                         uint32_t mipLevels,
                         nvrhi::ResourceStates finalState)
{
    if (commandList == nullptr || cubemap == nullptr)
    {
        return;
    }
    const CubemapMipRange range = { baseSize, mipLevels, 0u, cubemap->getDesc().arraySize };
    GenerateCubemapRangeMips(commandList, cubemap, range, finalState);
}

void generateCubemapLayerMips(nvrhi::ICommandList *commandList,
                              nvrhi::ITexture *cubemap,
                              uint32_t baseArrayLayer,
                              uint32_t layerCount,
                              nvrhi::ResourceStates finalState)
{
    if (commandList == nullptr || cubemap == nullptr)
    {
        return;
    }
    const nvrhi::TextureDesc &desc = cubemap->getDesc();
    const CubemapMipRange range = { desc.width, desc.mipLevels, baseArrayLayer, layerCount };
    GenerateCubemapRangeMips(commandList, cubemap, range, finalState);
}

}
