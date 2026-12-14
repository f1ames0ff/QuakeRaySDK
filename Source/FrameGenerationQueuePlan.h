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

// Queue planning for the AMD FSR frame-generation swapchain on Vulkan. The FFX swapchain requires
// four pairwise different VkQueue objects: the game queue (where the engine presents), a present
// queue, an async-compute queue and an image-acquire queue. Its worker threads submit to the last
// three on their own, so they must not be shared with the engine's queues either (Vulkan requires
// external synchronisation per VkQueue). Pure logic, unit-tested without a GPU.

#include <vulkan/vulkan.h>

#include <cstdint>
#include <vector>

namespace qray
{

struct QueueSlot
{
    uint32_t family = UINT32_MAX;
    uint32_t index = 0;

    bool IsValid() const { return family != UINT32_MAX; }
    bool operator==(const QueueSlot &o) const { return family == o.family && index == o.index; }
};

struct QueueFamilyCaps
{
    VkQueueFlags flags = 0;
    uint32_t     count = 0;
    bool         present = false;  // vkGetPhysicalDeviceSurfaceSupportKHR for the engine surface
};

struct FrameGenerationQueuePlan
{
    QueueSlot present;
    QueueSlot asyncCompute;
    QueueSlot imageAcquire;
    bool      composeOnPresentQueue = false;  // present family has graphics+compute

    bool IsValid() const { return present.IsValid() && asyncCompute.IsValid() && imageAcquire.IsValid(); }
};

inline FrameGenerationQueuePlan PlanFrameGenerationQueues(const std::vector<QueueFamilyCaps> &families,
                                                          const std::vector<QueueSlot> &reserved)
{
    constexpr VkQueueFlags GENERAL_FLAGS = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT;

    std::vector<QueueSlot> taken = reserved;
    const auto isTaken = [&taken](const QueueSlot &s) {
        for (const QueueSlot &t : taken)
        {
            if (t == s)
            {
                return true;
            }
        }
        return false;
    };

    // First free slot whose family satisfies `accept`; families are scanned in order, so the
    // result is deterministic.
    const auto pick = [&](auto accept) {
        for (uint32_t f = 0; f < static_cast<uint32_t>(families.size()); ++f)
        {
            if (!accept(families[f]))
            {
                continue;
            }
            for (uint32_t i = 0; i < families[f].count; ++i)
            {
                const QueueSlot slot{ f, i };
                if (!isTaken(slot))
                {
                    taken.push_back(slot);
                    return slot;
                }
            }
        }
        return QueueSlot{};
    };

    FrameGenerationQueuePlan plan;

    // Present: a graphics+compute family lets FFX compose the UI on the present queue (its
    // preferred mode); otherwise any present-capable family with transfer is enough (FFX then
    // composes on the game queue and only copies on the present queue).
    plan.present = pick([](const QueueFamilyCaps &c) {
        return c.present && (c.flags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) ==
                                (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT);
    });
    if (plan.present.IsValid())
    {
        plan.composeOnPresentQueue = true;
    }
    else
    {
        plan.present = pick([](const QueueFamilyCaps &c) {
            return c.present && (c.flags & GENERAL_FLAGS) != 0;
        });
    }

    plan.asyncCompute = pick([](const QueueFamilyCaps &c) { return (c.flags & VK_QUEUE_COMPUTE_BIT) != 0; });
    plan.imageAcquire = pick([](const QueueFamilyCaps &c) { return (c.flags & GENERAL_FLAGS) != 0; });

    if (!plan.IsValid())
    {
        return FrameGenerationQueuePlan{};
    }
    return plan;
}

}
