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

#include <algorithm>
#include <cstdint>
#include <memory>

namespace qray
{

template <uint32_t Capacity>
class FlatUidTable
{
    static_assert(Capacity >= 16u && Capacity <= (1u << 30u) && (Capacity & (Capacity - 1u)) == 0u,
                  "FlatUidTable Capacity must be a power of two in [16, 2^30]");

public:
    FlatUidTable()
        : entries(std::make_unique<Entry[]>(kBucketCount))
    {}

    void ResetForNextGeneration() noexcept
    {
        liveCount = 0u;
        if (currentGeneration == UINT32_MAX)
        {
            std::fill_n(entries.get(), kBucketCount, Entry{});
            currentGeneration = 1u;
        }
        else
        {
            ++currentGeneration;
        }
    }

    void ForceGenerationForTest(uint32_t generation) noexcept
    {
        liveCount = 0u;
        currentGeneration = generation == 0u ? 1u : generation;
    }

    bool Find(uint64_t key, uint32_t *outValue = nullptr) const noexcept
    {
        uint32_t slot = HashKey(key);
        for (uint32_t step = 0u; step < kBucketCount; ++step)
        {
            const Entry &entry = entries[slot];
            if (entry.generation != currentGeneration)
            {
                return false;
            }
            if (entry.key == key)
            {
                if (outValue != nullptr)
                {
                    *outValue = entry.value;
                }
                return true;
            }
            slot = (slot + 1u) & kBucketMask;
        }
        return false;
    }

    bool Contains(uint64_t key) const noexcept
    {
        return Find(key, nullptr);
    }

    bool TryInsertOrAssign(uint64_t key, uint32_t value, bool *outInsertedNew = nullptr) noexcept
    {
        uint32_t slot = HashKey(key);
        for (uint32_t step = 0u; step < kBucketCount; ++step)
        {
            Entry &entry = entries[slot];
            if (entry.generation != currentGeneration)
            {
                if (liveCount >= kMaxEntries)
                {
                    if (outInsertedNew != nullptr)
                    {
                        *outInsertedNew = false;
                    }
                    return false;
                }
                entry.key = key;
                entry.value = value;
                entry.generation = currentGeneration;
                ++liveCount;
                if (outInsertedNew != nullptr)
                {
                    *outInsertedNew = true;
                }
                return true;
            }
            if (entry.key == key)
            {
                entry.value = value;
                if (outInsertedNew != nullptr)
                {
                    *outInsertedNew = false;
                }
                return true;
            }
            slot = (slot + 1u) & kBucketMask;
        }
        if (outInsertedNew != nullptr)
        {
            *outInsertedNew = false;
        }
        return false;
    }

    uint32_t Size() const noexcept
    {
        return liveCount;
    }

    uint32_t Generation() const noexcept
    {
        return currentGeneration;
    }

    static constexpr uint32_t BucketCount() noexcept
    {
        return kBucketCount;
    }

    static constexpr uint32_t MaxEntries() noexcept
    {
        return kMaxEntries;
    }

private:
    // Double the backing array to keep linear-probing load factor < 50% even at full capacity.
    static constexpr uint32_t kBucketCount = Capacity * 2u;
    static constexpr uint32_t kBucketMask = kBucketCount - 1u;
    static constexpr uint32_t kMaxEntries = Capacity - 1u;

    struct Entry
    {
        uint64_t key = 0;
        uint32_t value = 0;
        uint32_t generation = 0;
    };

    static uint32_t HashKey(uint64_t key) noexcept
    {
        uint64_t h = key;
        h ^= h >> 33u;
        h *= 0xff51afd7ed558ccdull;
        h ^= h >> 33u;
        h *= 0xc4ceb9fe1a85ec53ull;
        h ^= h >> 33u;
        return static_cast<uint32_t>(h) & kBucketMask;
    }

    std::unique_ptr<Entry[]> entries;
    uint32_t                 currentGeneration = 1u;
    uint32_t                 liveCount = 0u;
};

} // namespace qray
