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

#include "RhiTextureTable.h"

#include "RhiDescriptors.h"
#include "RhiResources.h"
#include "RhiTextureSource.h"

#include <algorithm>
#include <string>

namespace qray::rhi
{

namespace
{

// The sampler handle of an engine sampler index, or 'fallback' when that index has no handle: a slot
// can arrive before its sampler was reported through SetSamplerDesc, and the engine's bit-packed
// indices leave gaps that never get a desc at all. The table has no PARTIALLY_BOUND
// (RhiDescriptors.cpp), so a slot's sampler element must hold a valid sampler even then, and the
// fallback is what goes in.
nvrhi::ISampler *resolveSampler(const std::vector<nvrhi::SamplerHandle> &samplers,
                                uint32_t samplerIndex,
                                nvrhi::ISampler *fallback)
{
    if (samplerIndex >= samplers.size() || samplers[samplerIndex] == nullptr)
    {
        return fallback;
    }

    return samplers[samplerIndex];
}

nvrhi::ComponentMapping convertSwizzling(std::optional<QrTextureSwizzling> swizzling)
{
    if (!swizzling.has_value())
    {
        return {};
    }

    switch (*swizzling)
    {
        case QR_TEXTURE_SWIZZLING_ROUGHNESS_METALLIC_EMISSIVE:
            return { nvrhi::ComponentSwizzle::R, nvrhi::ComponentSwizzle::G,
                     nvrhi::ComponentSwizzle::B, nvrhi::ComponentSwizzle::A };

        case QR_TEXTURE_SWIZZLING_ROUGHNESS_METALLIC:
            return { nvrhi::ComponentSwizzle::R, nvrhi::ComponentSwizzle::G,
                     nvrhi::ComponentSwizzle::Zero, nvrhi::ComponentSwizzle::A };

        case QR_TEXTURE_SWIZZLING_METALLIC_ROUGHNESS_EMISSIVE:
            return { nvrhi::ComponentSwizzle::G, nvrhi::ComponentSwizzle::R,
                     nvrhi::ComponentSwizzle::B, nvrhi::ComponentSwizzle::A };

        case QR_TEXTURE_SWIZZLING_METALLIC_ROUGHNESS:
            return { nvrhi::ComponentSwizzle::G, nvrhi::ComponentSwizzle::R,
                     nvrhi::ComponentSwizzle::Zero, nvrhi::ComponentSwizzle::A };

        case QR_TEXTURE_SWIZZLING_NULL_ROUGHNESS_METALLIC:
            return { nvrhi::ComponentSwizzle::G, nvrhi::ComponentSwizzle::B,
                     nvrhi::ComponentSwizzle::Zero, nvrhi::ComponentSwizzle::A };

        default:
            return {};
    }
}

}

RhiTextureTable::RhiTextureTable() = default;

RhiTextureTable::~RhiTextureTable()
{
    // Teardown does not go through the frame tracker: the host guarantees the device is idle before
    // the table goes away, so everything below can be dropped directly.
    pendingDirtySlots.clear();
    pendingTextureDirty.clear();
    pendingSamplerDirty.clear();
    pendingTextures.clear();
    pendingSamplers.clear();
    batchImageInfos.clear();
    batchWrites.clear();
    vkDescriptorSet = VK_NULL_HANDLE;
    vkDevice = VK_NULL_HANDLE;

    bindingLayout = nullptr;
    table = nullptr;
    fallbackTexture = nullptr;
    fallbackSampler = nullptr;

    // The wrapped engine textures reference their images, they do not own them (RhiTextureSource.h):
    // clearing the slots drops those references and destroys no VkImage. The engine has to have
    // overwritten the slot of every image it destroys (ResetSlot) and to have stopped sampling the
    // table before it goes away.
    slots.clear();
    samplers.clear();
    samplerDescs.clear();
}

bool RhiTextureTable::Create(nvrhi::IDevice *pDevice, uint32_t capacity, rhi::RhiFrameContext *pFrameContext)
{
    if (pDevice == nullptr || capacity == 0)
    {
        return false;
    }

    // Every failure below funnels through this, so the object is empty whatever failed: IsCreated()
    // is false, the destructor has nothing to release, and a retry starts from scratch instead of
    // mixing records of the old table with the new one.
    auto empty = [this]()
    {
        pendingDirtySlots.clear();
        pendingTextureDirty.clear();
        pendingSamplerDirty.clear();
        pendingTextures.clear();
        pendingSamplers.clear();
        batchImageInfos.clear();
        batchWrites.clear();
        vkDescriptorSet = VK_NULL_HANDLE;
        vkDevice = VK_NULL_HANDLE;

        bindingLayout = nullptr;
        table = nullptr;
        fallbackTexture = nullptr;
        fallbackSampler = nullptr;

        slots.clear();
        samplers.clear();
        samplerDescs.clear();

        device = nullptr;
        frameContext = nullptr;
        fallbackSlotCount = 0;
    };

    empty();
    device = pDevice;
    frameContext = pFrameContext;

    // The layout fixes the table's capacity - a bindless layout's maxCapacity cannot change later -
    // so 'capacity' has to be the clamped value the legacy table was built with, not the constant
    // (RhiDescriptors.h).
    bindingLayout = rhi::createTextureTableLayout(device, capacity, "RhiTextureTable layout");
    if (bindingLayout == nullptr)
    {
        empty();
        return false;
    }

    table = rhi::createTextureTable(device, bindingLayout, "RhiTextureTable");
    if (table == nullptr)
    {
        empty();
        return false;
    }

    // The 1x1 white fallback is filled through a command list of its own, executed and waited for
    // before Create() returns, exactly as the frame skeleton fills its white texture
    // (NvrhiFrameSkeleton.cpp:321-338). Nothing samples it before that.
    nvrhi::CommandListHandle commandList = device->createCommandList();
    if (commandList == nullptr)
    {
        empty();
        return false;
    }

    commandList->open();
    fallbackTexture = rhi::createWhiteTexture(device, commandList, "RhiTextureTable white fallback");
    commandList->close();

    if (fallbackTexture == nullptr)
    {
        empty();
        return false;
    }

    device->executeCommandList(commandList, nvrhi::CommandQueue::Graphics);
    device->waitForIdle();

    // The list was needed for this one upload; the frame skeleton keeps a private one for its
    // frames. After waitForIdle() nothing is in flight that the release could disturb.
    commandList = nullptr;

    nvrhi::SamplerDesc fallbackDesc;
    // The texture is 1x1 white, so the filter mode cannot show through; nearest is the least
    // surprising of the two, and the frame skeleton's white sampler makes the same choice
    // (NvrhiFrameSkeleton.cpp:340-345).
    fallbackDesc.minFilter = false;
    fallbackDesc.magFilter = false;
    fallbackDesc.mipFilter = false;

    fallbackSampler = rhi::createSampler(device, fallbackDesc, "RhiTextureTable fallback sampler");
    if (fallbackSampler == nullptr)
    {
        empty();
        return false;
    }

    // The engine's sampler indices are bit-packed (SamplerManager.cpp:252-297): 2 filters x 5 x 5
    // addresses plus one force-lowest-mip sampler are ever created (SamplerManager.cpp:86-153), so
    // at most 51 entries are filled, but the largest index *value* is 256 (the force-lowest-mip
    // flag), not 51. The engine clamps its texture count to [TEXTURE_COUNT_MIN, TEXTURE_COUNT_MAX]
    // = 1024..4096 (Const.h:33-34), so 'capacity' always covers every sampler index too, and the
    // registry lookup stays a plain array element. The never-filled entries cost a few hundred
    // kilobytes at capacity 4096, accepted for that.
    slots.resize(capacity);
    samplers.resize(capacity);
    samplerDescs.resize(capacity);

    vkDevice = static_cast<VkDevice>(device->getNativeObject(nvrhi::ObjectTypes::VK_Device).pointer);
    vkDescriptorSet = reinterpret_cast<VkDescriptorSet>(
        static_cast<uintptr_t>(table->getNativeObject(nvrhi::ObjectTypes::VK_DescriptorSet).integer));
    pendingTextureDirty.assign(capacity, 0u);
    pendingSamplerDirty.assign(capacity, 0u);
    pendingTextures.resize(capacity);
    pendingSamplers.resize(capacity);
    pendingDirtySlots.reserve(capacity);
    batchImageInfos.reserve(size_t(capacity) * 2u);
    batchWrites.reserve(size_t(capacity) * 2u);

    return true;
}

void RhiTextureTable::QueueSlotWrite(uint32_t slot,
                                     nvrhi::ITexture *texture,
                                     bool writeTexture,
                                     nvrhi::ISampler *sampler,
                                     bool writeSampler)
{
    if ((!writeTexture && !writeSampler) || slot >= slots.size())
    {
        return;
    }

    std::lock_guard<std::mutex> lock(pendingWritesMutex);
    if (pendingTextureDirty[slot] == 0u && pendingSamplerDirty[slot] == 0u)
    {
        pendingDirtySlots.push_back(slot);
    }
    if (writeTexture && texture != nullptr)
    {
        pendingTextures[slot] = texture;
        pendingTextureDirty[slot] = 1u;
    }
    if (writeSampler && sampler != nullptr)
    {
        pendingSamplers[slot] = sampler;
        pendingSamplerDirty[slot] = 1u;
    }
}

void RhiTextureTable::FlushPendingWrites()
{
    if (!IsCreated())
    {
        return;
    }

    std::lock_guard<std::mutex> lock(pendingWritesMutex);
    if (pendingDirtySlots.empty())
    {
        return;
    }

    batchImageInfos.clear();
    batchWrites.clear();
    const size_t maxWrites = pendingDirtySlots.size() * 2u;
    batchImageInfos.reserve(maxWrites);
    batchWrites.reserve(maxWrites);

    const bool canBatchNative = (vkDevice != VK_NULL_HANDLE && vkDescriptorSet != VK_NULL_HANDLE);
    for (uint32_t slot : pendingDirtySlots)
    {
        if (pendingTextureDirty[slot] != 0u)
        {
            nvrhi::ITexture *tex = pendingTextures[slot].Get();
            const VkImageView view = (canBatchNative && tex != nullptr)
                ? reinterpret_cast<VkImageView>(static_cast<uintptr_t>(
                      tex->getNativeView(nvrhi::ObjectTypes::VK_ImageView,
                                         tex->getDesc().format,
                                         nvrhi::AllSubresources,
                                         tex->getDesc().dimension,
                                         false,
                                         tex->getDesc().defaultComponentMapping)
                          .integer))
                : VK_NULL_HANDLE;
            if (view != VK_NULL_HANDLE)
            {
                VkDescriptorImageInfo &info = batchImageInfos.emplace_back();
                info = {};
                info.imageView = view;
                info.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

                VkWriteDescriptorSet &write = batchWrites.emplace_back();
                write = {};
                write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                write.dstSet = vkDescriptorSet;
                write.dstBinding = 0u;
                write.dstArrayElement = slot;
                write.descriptorCount = 1u;
                write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
                write.pImageInfo = &info;
            }
            else if (tex != nullptr)
            {
                rhi::setTexture(device, table, slot, tex);
            }
        }

        if (pendingSamplerDirty[slot] != 0u)
        {
            nvrhi::ISampler *samp = pendingSamplers[slot].Get();
            const VkSampler vkSamp = (canBatchNative && samp != nullptr)
                ? reinterpret_cast<VkSampler>(static_cast<uintptr_t>(
                      samp->getNativeObject(nvrhi::ObjectTypes::VK_Sampler).integer))
                : VK_NULL_HANDLE;
            if (vkSamp != VK_NULL_HANDLE)
            {
                VkDescriptorImageInfo &info = batchImageInfos.emplace_back();
                info = {};
                info.sampler = vkSamp;

                VkWriteDescriptorSet &write = batchWrites.emplace_back();
                write = {};
                write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                write.dstSet = vkDescriptorSet;
                write.dstBinding = 1u;
                write.dstArrayElement = slot;
                write.descriptorCount = 1u;
                write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
                write.pImageInfo = &info;
            }
            else if (samp != nullptr)
            {
                rhi::setSampler(device, table, slot, samp);
            }
        }
    }

    if (!batchWrites.empty())
    {
        vkUpdateDescriptorSets(vkDevice, static_cast<uint32_t>(batchWrites.size()),
                               batchWrites.data(), 0u, nullptr);
    }

    for (uint32_t slot : pendingDirtySlots)
    {
        pendingTextures[slot] = nullptr;
        pendingSamplers[slot] = nullptr;
        pendingTextureDirty[slot] = 0u;
        pendingSamplerDirty[slot] = 0u;
    }
    pendingDirtySlots.clear();
}

void RhiTextureTable::SetSlot(const SlotDesc &desc)
{
    // A slot past the capacity cannot be written anyway (writeDescriptorTable returns false, and a
    // bindless table has no PARTIALLY_BOUND), and a null image is the engine's "no texture" state,
    // which ResetSlot has already described.
    if (!IsCreated() || desc.slot >= slots.size() || desc.image == VK_NULL_HANDLE)
    {
        return;
    }

    Slot &s = slots[desc.slot];
    bool textureDirty = !s.descriptorWritten;
    const bool samplerDirty = !s.descriptorWritten || s.samplerIndex != desc.samplerIndex;

    // The engine's updateable textures re-copy into the same VkImage, so the wrapped texture of a
    // repeated call is still valid. Re-wrap only when the image or its component swizzle changes.
    if (s.image != desc.image || s.swizzling != desc.swizzling)
    {
        // The wrap the slot holds now is about to be replaced. A recorded list can still sample it,
        // so it stays referenced by this local until the new texture is in place and then goes to
        // the tracker; the table's own fallback is never retired (class comment).
        nvrhi::TextureHandle previousTexture = s.texture;

        // The bridge keeps the image's level count (RhiTextureSource.h) and optional PBR swizzle,
        // while still exposing a single 2D layer; NVRHI cannot see the engine's cubemap layers.
        nvrhi::TextureHandle texture = rhi::wrapEngineTexture(
            device,
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(desc.image)),
            uint32_t(desc.format),
            rhi::EngineTextureExtent{ desc.width, desc.height, desc.mipLevels },
            "Engine texture slot " + std::to_string(desc.slot) + " (RhiTextureTable)",
            convertSwizzling(desc.swizzling));

        if (texture == nullptr)
        {
            // A format missing from NVRHI's map cannot be wrapped (RhiTextureSource.h): the slot
            // holds the white fallback instead, and the count reports the gap to the caller.
            texture = fallbackTexture;

            if (!s.fallback)
            {
                s.fallback = true;
                fallbackSlotCount++;
            }
        }
        else
        {
            if (s.fallback)
            {
                // The slot no longer holds the fallback, so it gives its entry back: the count describes
                // the slots that hold the fallback now, not the wraps that ever failed.
                s.fallback = false;
                fallbackSlotCount--;
            }

            // A newly wrapped engine image is foreign to NVRHI: the first command list that samples
            // it has to declare its state (RhiTextureSource.h), so it is left for
            // TrackPendingTextures. The fallback path needs no tracking - the table created that
            // texture itself.
            std::lock_guard<std::mutex> lock(pendingTrackingMutex);
            pendingTracking.push_back(texture);
        }

        s.image = desc.image;
        s.format = desc.format;
        s.width = desc.width;
        s.height = desc.height;
        s.mipLevels = desc.mipLevels;
        s.swizzling = desc.swizzling;
        s.texture = texture;
        textureDirty = true;

        // The slot no longer references the previous wrap; hand it to the tracker so the queue, not
        // this assignment, drops the last reference.
        if (frameContext != nullptr && previousTexture != nullptr &&
            previousTexture.Get() != fallbackTexture.Get())
        {
            frameContext->Retire(std::move(previousTexture));
        }
    }

    s.samplerIndex = desc.samplerIndex;

    if (textureDirty || samplerDirty)
    {
        QueueSlotWrite(desc.slot,
                       s.texture,
                       textureDirty,
                       resolveSampler(samplers, desc.samplerIndex, fallbackSampler),
                       samplerDirty);
    }
    s.descriptorWritten = true;
}

void RhiTextureTable::ResetSlot(uint32_t slot, bool releaseImmediately)
{
    if (!IsCreated() || slot >= slots.size())
    {
        return;
    }

    Slot &s = slots[slot];

    // The caller destroys the image right after this call, so the slot must stop referencing the
    // wrapped texture: the backend cannot clear a descriptor (RhiDescriptors.h) and must not be
    // left pointing at an image that is about to die. The white texture and the fallback sampler
    // take the pair's place, the same values an unwrappable slot starts with.
    QueueSlotWrite(slot, fallbackTexture, true, fallbackSampler, true);
    if (releaseImmediately)
    {
        FlushPendingWrites();
    }

    // A reset slot holds the fallback because it has no image any more, not because a wrap failed:
    // GetFallbackSlotCount() tracks only the fidelity gaps, so a counted slot gives its entry back.
    if (s.fallback)
    {
        s.fallback = false;
        fallbackSlotCount--;
    }

    s.image = VK_NULL_HANDLE;
    s.format = VK_FORMAT_UNDEFINED;
    s.width = 0;
    s.height = 0;
    s.mipLevels = 1;
    s.samplerIndex = 0;
    s.swizzling = std::nullopt;
    s.descriptorWritten = false;

    // The image is going away: a wrap that has not reached a command list yet must not be tracked
    // later.
    {
        std::lock_guard<std::mutex> lock(pendingTrackingMutex);
        const auto pending = std::find(pendingTracking.begin(), pendingTracking.end(), s.texture);
        if (pending != pendingTracking.end())
        {
            pendingTracking.erase(pending);
        }
    }

    // The caller destroys the image right after this call, and a recorded list can still sample the
    // wrap the slot drops, so it goes to the tracker instead of dying with the assignment below,
    // unless releaseImmediately tells us all in-flight frames already drained. A slot holding the
    // table's own fallback has nothing to release.
    if (!releaseImmediately && frameContext != nullptr &&
        s.texture != nullptr && s.texture.Get() != fallbackTexture.Get())
    {
        frameContext->Retire(std::move(s.texture));
    }

    s.texture = nullptr;
}

void RhiTextureTable::TrackPendingTextures(nvrhi::ICommandList *commandList)
{
    if (commandList == nullptr)
    {
        return;
    }

    FlushPendingWrites();

    std::vector<nvrhi::TextureHandle> toTrack;
    {
        std::lock_guard<std::mutex> lock(pendingTrackingMutex);
        if (pendingTracking.empty())
        {
            return;
        }
        toTrack.swap(pendingTracking);
    }

    // The wrapped images are foreign to NVRHI (RhiTextureSource.h): without this the first command
    // list that samples one would transition it out of an unknown layout, and Vulkan would be free
    // to discard its contents. After this list closes, the tracker starts from the wrapper's
    // initialState (ShaderResource) on its own.
    for (const nvrhi::TextureHandle &texture : toTrack)
    {
        commandList->beginTrackingTextureState(texture, nvrhi::AllSubresources,
                                               nvrhi::ResourceStates::ShaderResource);
    }
}

void RhiTextureTable::SetSamplerDesc(uint32_t samplerIndex, const nvrhi::SamplerDesc &desc)
{
    if (!IsCreated() || samplerIndex >= samplers.size())
    {
        return;
    }

    samplerDescs[samplerIndex] = desc;

    // The handle the index held can still be sampled by a recorded list: it is kept in this local
    // until the new one is in place, then handed to the tracker.
    nvrhi::SamplerHandle previous = samplers[samplerIndex];

    // The handle is created right away instead of being left to RebuildSamplers for two reasons:
    // a non-null entry is the record of which indices the engine has reported - RebuildSamplers
    // recreates exactly those and must not turn the default descs of the unreported ones into 4096
    // samplers - and a slot set before the next wholesale rebuild then gets a real sampler instead
    // of the fallback. The price is that a wholesale rebuild creates each reported sampler twice,
    // once here and once in RebuildSamplers; that is the engine's documented sequence
    // (RhiTextureTable.h), the count is 51 at most, and the rebuild happens only on the rare
    // mip-lod-bias change.
    samplers[samplerIndex] =
        rhi::createSampler(device, desc, "Engine sampler " + std::to_string(samplerIndex) + " (RhiTextureTable)");

    if (frameContext != nullptr && previous != nullptr)
    {
        frameContext->Retire(std::move(previous));
    }
}

void RhiTextureTable::RebuildSamplers()
{
    if (!IsCreated())
    {
        return;
    }

    // The handles the current descriptors reference are kept until every slot has been rewritten:
    // an nvrhi::Sampler owns its VkSampler and destroys it when the last reference goes - the
    // descriptor table holds none, its writes copy the VkSampler into the descriptor set
    // (vulkan-resource-bindings.cpp:887-898) - and the engine can have frames in flight that still
    // sample them. Keeping the old vector alive holds all of them for the whole rebuild.
    std::vector<nvrhi::SamplerHandle> previousSamplers = samplers;

    for (size_t i = 0; i < samplers.size(); i++)
    {
        // A null entry is an index the engine has not reported: there is no desc to recreate it
        // from, and the default descs would be materialized as samplers otherwise.
        if (samplers[i] == nullptr)
        {
            continue;
        }

        samplers[i] = rhi::createSampler(device, samplerDescs[i],
                                         "Engine sampler " + std::to_string(i) + " (RhiTextureTable)");
    }

    // Recreating the handles changes what the slot elements must point to, and tracking which slot
    // referenced which sampler would be a second registry. The engine's own mip-lod-bias path marks
    // every slot dirty and rewrites its whole table for the same reason (TextureManager.cpp:410-416),
    // so rewriting every slot that carries a texture here is accepted; slots without one (never
    // set, or reset) are left to their fallback sampler.
    for (size_t slot = 0; slot < slots.size(); slot++)
    {
        const Slot &s = slots[slot];

        if (s.texture == nullptr)
        {
            continue;
        }

        QueueSlotWrite(uint32_t(slot), nullptr, false, resolveSampler(samplers, s.samplerIndex, fallbackSampler), true);
    }

    FlushPendingWrites();

    // The rebuild is done writing; the handles it replaced are referenced only by that vector now,
    // and recorded lists can still sample them. Each goes to the tracker instead of being destroyed
    // when the vector dies; with no tracker attached the vector releases them here, exactly as
    // before.
    if (frameContext != nullptr)
    {
        for (nvrhi::SamplerHandle &previous : previousSamplers)
        {
            if (previous != nullptr)
            {
                frameContext->Retire(std::move(previous));
            }
        }
    }
}

}
