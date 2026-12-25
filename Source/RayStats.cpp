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

#include "RayStats.h"

#include <cstring>

#include "Utils.h"

namespace qray
{

RayStats::RayStats(VkDevice _device, std::shared_ptr<MemoryAllocator> &_allocator)
    : device(_device)
    , allocator(_allocator)
{
    CreateBuffers(allocator);
}

RayStats::~RayStats()
{
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        if (mapped[i])
        {
            buffers[i].TryUnmap();
            mapped[i] = nullptr;
        }
        buffers[i].Destroy();

        if (asyncMapped[i])
        {
            asyncBuffers[i].TryUnmap();
            asyncMapped[i] = nullptr;
        }
        asyncBuffers[i].Destroy();
    }
}

void RayStats::CreateBuffers(std::shared_ptr<MemoryAllocator> &allocator)
{
    const VkDeviceSize size = RayStats::GetBufferByteSize();

    // The RHI layer wraps these buffers for the primary pass's ray-stats set
    // (RHI/RhiRtPrimaryPass.cpp): NVRHI's native-buffer wrap queries the device address of every
    // buffer when the device has BDA (vulkan-buffer.cpp:215-220), which
    // VUID-VkBufferDeviceAddressInfo-buffer-02601 forbids without the bit.
    auto initSlot = [&allocator, size](Buffer &buf, void *&mapPtr, const char *name)
    {
        buf.Init(allocator, size,
                 VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                 name,
                 VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        mapPtr = buf.Map();
        if (mapPtr != nullptr)
        {
            std::memset(mapPtr, 0, size);
        }
    };

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        initSlot(buffers[i], mapped[i], "RayStats buffer");
        initSlot(asyncBuffers[i], asyncMapped[i], "RayStats async buffer");
    }
}

void RayStats::Reset(uint32_t frameIndex)
{
    assert(frameIndex < MAX_FRAMES_IN_FLIGHT);
    const size_t size = RayStats::GetBufferByteSize();
    if (mapped[frameIndex] != nullptr)
    {
        memset(mapped[frameIndex], 0, size);
    }
    if (asyncMapped[frameIndex] != nullptr)
    {
        memset(asyncMapped[frameIndex], 0, size);
    }
}

uint32_t RayStats::GetRays(uint32_t frameIndex) const
{
    assert(frameIndex < MAX_FRAMES_IN_FLIGHT);

    const uint32_t *p = static_cast<const uint32_t *>(mapped[frameIndex]);
    const uint32_t *pAsync = static_cast<const uint32_t *>(asyncMapped[frameIndex]);
    uint32_t total = 0;
    for (uint32_t i = 0; i < RAY_STATS_CATEGORY_COUNT; i++)
    {
        total += (p != nullptr ? p[i] : 0u) + (pAsync != nullptr ? pAsync[i] : 0u);
    }
    return total;
}

void RayStats::GetRaysPerCategory(uint32_t frameIndex, uint32_t *pOutCounts) const
{
    assert(frameIndex < MAX_FRAMES_IN_FLIGHT);

    if (pOutCounts == nullptr)
    {
        return;
    }

    const uint32_t *p = static_cast<const uint32_t *>(mapped[frameIndex]);
    const uint32_t *pAsync = static_cast<const uint32_t *>(asyncMapped[frameIndex]);
    for (uint32_t i = 0; i < RAY_STATS_CATEGORY_COUNT; i++)
    {
        pOutCounts[i] = (p != nullptr ? p[i] : 0u) + (pAsync != nullptr ? pAsync[i] : 0u);
    }
}

void RayStats::GetChunkVisMask(uint32_t frameIndex, uint32_t outWords[RAY_STATS_CHUNK_VIS_WORDS]) const
{
    assert(frameIndex < MAX_FRAMES_IN_FLIGHT);

    if (outWords == nullptr)
    {
        return;
    }

    const uint32_t *p = static_cast<const uint32_t *>(mapped[frameIndex]);
    const uint32_t *pAsync = static_cast<const uint32_t *>(asyncMapped[frameIndex]);
    for (uint32_t i = 0; i < RAY_STATS_CHUNK_VIS_WORDS; i++)
    {
        const uint32_t wordIdx = RAY_STATS_CHUNK_VIS_WORD_OFFSET + i;
        outWords[i] = (p != nullptr ? p[wordIdx] : 0u) | (pAsync != nullptr ? pAsync[wordIdx] : 0u);
    }
}

VkBuffer RayStats::GetBuffer(uint32_t frameIndex) const
{
    assert(frameIndex < MAX_FRAMES_IN_FLIGHT);
    return buffers[frameIndex].GetBuffer();
}

VkBuffer RayStats::GetAsyncBuffer(uint32_t frameIndex) const
{
    assert(frameIndex < MAX_FRAMES_IN_FLIGHT);
    return asyncBuffers[frameIndex].GetBuffer();
}

}
