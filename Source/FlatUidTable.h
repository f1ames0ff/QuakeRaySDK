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

#include <cstdint>
#include <cstring>
#include <memory>

namespace qray
{

template <uint32_t Capacity>
class FlatUidTable
{
    static_assert(Capacity >= 16u && (Capacity & (Capacity - 1u)) == 0u,
                  "FlatUidTable Capacity must be a power of two >= 16");

public:
    FlatUidTable()
        : entries(std::make_unique<Entry[]>(Capacity))
    {}

    void ResetForNextGeneration() noexcept
    {
        liveCount = 0u;
        if (currentGeneration == UINT32_MAX)
        {
            std::memset(entries.get(), 0, sizeof(Entry) * Capacity);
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
        for (uint32_t step = 0u; step < Capacity; ++step)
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
            slot = (slot + 1u) & (Capacity - 1u);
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
        for (uint32_t step = 0u; step < Capacity; ++step)
        {
            Entry &entry = entries[slot];
            if (entry.generation != currentGeneration)
            {
                if (liveCount + 1u >= Capacity)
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
            slot = (slot + 1u) & (Capacity - 1u);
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

private:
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
        return static_cast<uint32_t>(h) & (Capacity - 1u);
    }

    std::unique_ptr<Entry[]> entries;
    uint32_t                 currentGeneration = 1u;
    uint32_t                 liveCount = 0u;
};

} // namespace qray
