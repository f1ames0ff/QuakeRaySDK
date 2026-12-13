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
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "qray/qray.h"
#include "QrException.h"

namespace qray
{

enum class DeferredLightKind : uint32_t
{
    Directional = 1,
    Spherical,
    Polygonal,
    TexturedArea,
    Spot
};

struct DeferredLightEntry
{
    uint32_t          frameIndex = 0;
    DeferredLightKind kind = DeferredLightKind::Directional;
    uint32_t          textureIndex = 0;
    union
    {
        QrDirectionalLightUploadInfo  dir;
        QrSphericalLightUploadInfo    sph;
        QrPolygonalLightUploadInfo    poly;
        QrTexturedAreaLightUploadInfo area;
        QrSpotLightUploadInfo         spot;
    } payload{};
};

class DeferredLightUploadQueue
{
public:
    static constexpr uint32_t kSlotCount = QR_MAX_DEFERRED_LIGHT_UPLOAD_SLOTS;
    static constexpr uint32_t kSlotCapacity = 8192;

    void BeginSlot(uint32_t slot)
    {
        if (slot >= kSlotCount)
        {
            throw QrException(QR_WRONG_ARGUMENT, "Deferred light upload slot is out of range");
        }
        ActiveSlot() = static_cast<int>(slot);
    }

    static void EndSlot() noexcept
    {
        ActiveSlot() = -1;
    }

    bool TryDefer(uint32_t frameIndex,
                  DeferredLightKind kind,
                  const void *pPayload,
                  size_t payloadSize,
                  uint32_t textureIndex)
    {
        const int slot = ActiveSlot();
        if (slot < 0 || static_cast<uint32_t>(slot) >= kSlotCount)
        {
            return false;
        }

        assert(pPayload != nullptr);
        assert(payloadSize <= sizeof(DeferredLightEntry::payload));

        std::vector<DeferredLightEntry> &queue = slots[static_cast<uint32_t>(slot)];
        if (queue.size() >= kSlotCapacity)
        {
            const uint32_t prev = droppedCount.fetch_add(1u, std::memory_order_relaxed);
            if (prev == 0u)
            {
                std::fprintf(stderr,
                             "qray: more than %u deferred light uploads in one slot; the extra lights are dropped\n",
                             kSlotCapacity);
            }
            return true;
        }

        DeferredLightEntry entry = {};
        entry.frameIndex = frameIndex;
        entry.kind = kind;
        entry.textureIndex = textureIndex;
        std::memcpy(&entry.payload, pPayload, payloadSize);
        queue.push_back(entry);
        return true;
    }

    template <typename ReplayFn>
    void Flush(ReplayFn &&replay)
    {
        struct ActiveSlotGuard
        {
            int previous;
            ActiveSlotGuard() noexcept : previous(ActiveSlot()) { ActiveSlot() = -1; }
            ~ActiveSlotGuard() noexcept { ActiveSlot() = previous; }
        } guard;

        for (uint32_t slot = 0; slot < kSlotCount; ++slot)
        {
            std::vector<DeferredLightEntry> &queue = slots[slot];
            if (queue.empty())
            {
                continue;
            }

            for (const DeferredLightEntry &entry : queue)
            {
                replay(entry);
            }
            queue.clear();
        }
    }

    void ClearAll() noexcept
    {
        for (auto &queue : slots)
        {
            queue.clear();
        }
        droppedCount.store(0u, std::memory_order_relaxed);
    }

    uint32_t GetDroppedCount() const noexcept
    {
        return droppedCount.load(std::memory_order_relaxed);
    }

private:
    static int &ActiveSlot() noexcept
    {
        thread_local int activeSlot = -1;
        return activeSlot;
    }

    std::array<std::vector<DeferredLightEntry>, kSlotCount> slots;
    std::atomic<uint32_t> droppedCount{0};
};

} // namespace qray
