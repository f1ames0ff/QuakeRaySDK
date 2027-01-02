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

#pragma once

#include <array>

#include "Common.h"
#include "Buffer.h"
#include "MemoryAllocator.h"

// The generated shader common header defines the same name as a macro. Drop it here so that the
// declaration below is never rewritten when that header is included first.
#ifdef RAY_STATS_CATEGORY_COUNT
#undef RAY_STATS_CATEGORY_COUNT
#endif

namespace qray
{

constexpr uint32_t RAY_STATS_CATEGORY_COUNT = 10;
constexpr uint32_t RAY_STATS_CHUNK_VIS_WORD_OFFSET = 32u;
constexpr uint32_t RAY_STATS_CHUNK_VIS_WORDS = 16u;
constexpr uint32_t RAY_STATS_BUFFER_WORDS = RAY_STATS_CHUNK_VIS_WORD_OFFSET + RAY_STATS_CHUNK_VIS_WORDS;

constexpr uint32_t RAY_STATS_CATEGORY_REFLECTION_REFRACTION = 1;

constexpr uint32_t RAY_STATS_CATEGORY_PARTICLE = 5;

// The world-radiance-cache counters accumulated by volume passes.
constexpr uint32_t RAY_STATS_CATEGORY_CACHE_HIT = 6;
constexpr uint32_t RAY_STATS_CATEGORY_CACHE_MISS = 7;
constexpr uint32_t RAY_STATS_CATEGORY_CACHE_ACTIVE = 8;

// Water caustics and above-water murk rays (inside RAY_STATS_CATEGORY_COUNT == 10).
constexpr uint32_t RAY_STATS_CATEGORY_WATER = 9;

class RayStats
{
public:
    RayStats(VkDevice device, std::shared_ptr<MemoryAllocator> &allocator);
    ~RayStats();

    RayStats(const RayStats &other) = delete;
    RayStats(RayStats &&other) noexcept = delete;
    RayStats &operator=(const RayStats &other) = delete;
    RayStats &operator=(RayStats &&other) noexcept = delete;

    static constexpr uint32_t GetBufferByteSize()
    {
        return RAY_STATS_BUFFER_WORDS * sizeof(uint32_t);
    }

    void Reset(uint32_t frameIndex);
    uint32_t GetRays(uint32_t frameIndex) const;
    void GetRaysPerCategory(uint32_t frameIndex, uint32_t *pOutCounts) const;
    void GetChunkVisMask(uint32_t frameIndex, uint32_t outWords[RAY_STATS_CHUNK_VIS_WORDS]) const;

    // The slot's raw buffers. The RHI layer wraps `GetBuffer` for graphics raygen/compute passes
    // and `GetAsyncBuffer` for overlapping Async Compute volume passes so neither queue races on
    // the same VkBuffer. Both are reset in Reset() and summed in GetRays()/GetRaysPerCategory().
    VkBuffer GetBuffer(uint32_t frameIndex) const;
    VkBuffer GetAsyncBuffer(uint32_t frameIndex) const;

private:
    void CreateBuffers(std::shared_ptr<MemoryAllocator> &allocator);

private:
    VkDevice device;
    std::shared_ptr<MemoryAllocator> allocator;

    std::array<Buffer, MAX_FRAMES_IN_FLIGHT> buffers;
    std::array<void *, MAX_FRAMES_IN_FLIGHT> mapped;
    std::array<Buffer, MAX_FRAMES_IN_FLIGHT> asyncBuffers;
    std::array<void *, MAX_FRAMES_IN_FLIGHT> asyncMapped;
};

}
