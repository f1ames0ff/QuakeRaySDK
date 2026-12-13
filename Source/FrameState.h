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
#include <memory>
#include <utility>

#include "CommandBufferManager.h"
#include "Common.h"

namespace qray
{

// Tracks per-slot command buffers, swapchain wait semaphores, and active frame lifecycle
// across the MAX_FRAMES_IN_FLIGHT ring.
struct FrameState
{
public:
    // Start on the last slot so pre-frame material commands recorded prior to the very first
    // StartFrame() sit in `previousFrameIndex` when BeginFrame() advances to slot 0.
    FrameState() = default;

    FrameState(const FrameState &other) = delete;
    FrameState(FrameState &&other) noexcept = delete;
    FrameState &operator=(const FrameState &other) = delete;
    FrameState &operator=(FrameState &&other) noexcept = delete;

    uint32_t IncrementFrameIndexAndGet()
    {
        const uint32_t next = (activeSlot.load(std::memory_order_acquire) + 1u) % MAX_FRAMES_IN_FLIGHT;
        activeSlot.store(next, std::memory_order_release);
        return next;
    }

    uint32_t PeekNextFrameIndex() const
    {
        return (GetFrameIndex() + 1u) % MAX_FRAMES_IN_FLIGHT;
    }

    uint32_t GetFrameIndex() const
    {
        const uint32_t idx = activeSlot.load(std::memory_order_acquire);
        assert(idx < MAX_FRAMES_IN_FLIGHT);
        return idx;
    }

    static uint32_t GetPrevFrameIndex(uint32_t frameIndex)
    {
        assert(frameIndex < MAX_FRAMES_IN_FLIGHT);
        return (frameIndex + (MAX_FRAMES_IN_FLIGHT - 1u)) % MAX_FRAMES_IN_FLIGHT;
    }

    void OnBeginFrame(VkCommandBuffer cmd)
    {
        FrameSlot &slot = CurrentSlot();
        assert(!slot.active.load(std::memory_order_acquire));
        assert(slot.primaryCmd == VK_NULL_HANDLE);
        slot.primaryCmd = cmd;
        slot.active.store(true, std::memory_order_release);
    }

    void OnEndFrame()
    {
        FrameSlot &slot = CurrentSlot();
        assert(slot.active.load(std::memory_order_acquire));
        assert(slot.preFrameMaterialCmd == VK_NULL_HANDLE);
        assert(slot.inFrameMaterialCmd == VK_NULL_HANDLE);
        slot.active.store(false, std::memory_order_release);
        slot.primaryCmd = VK_NULL_HANDLE;
    }

    VkCommandBuffer GetCmdBuffer() const
    {
        const FrameSlot &slot = CurrentSlot();
        assert(slot.active.load(std::memory_order_acquire));
        return slot.primaryCmd;
    }

    VkCommandBuffer GetCmdBufferForMaterials(const std::shared_ptr<CommandBufferManager> &cmdManager)
    {
        FrameSlot &slot = CurrentSlot();
        if (slot.active.load(std::memory_order_acquire))
        {
            if (slot.primaryCmd != VK_NULL_HANDLE)
            {
                return slot.primaryCmd;
            }
            return AcquireOrReuseGraphicsCmd(slot.inFrameMaterialCmd, cmdManager);
        }
        return AcquireOrReuseGraphicsCmd(slot.preFrameMaterialCmd, cmdManager);
    }

    VkCommandBuffer GetPreFrameCmdAndRemove(uint32_t slotIndex)
    {
        assert(slotIndex < MAX_FRAMES_IN_FLIGHT);
        return std::exchange(ring[slotIndex].preFrameMaterialCmd, VK_NULL_HANDLE);
    }

    VkCommandBuffer GetInFrameMaterialCmdAndRemove()
    {
        return std::exchange(CurrentSlot().inFrameMaterialCmd, VK_NULL_HANDLE);
    }

    bool WasFrameStarted() const
    {
        return CurrentSlot().active.load(std::memory_order_acquire);
    }

    void SetSemaphore(VkSemaphore semaphore, VkPipelineStageFlags stage)
    {
        FrameSlot &slot = CurrentSlot();
        slot.waitSemaphore = semaphore;
        slot.waitStage = stage;
    }

    bool HasSemaphoreToWait() const
    {
        return CurrentSlot().waitSemaphore != VK_NULL_HANDLE;
    }

    VkSemaphore GetSemaphoreForWaitAndRemove(VkPipelineStageFlags *outWaitStage)
    {
        FrameSlot &slot = CurrentSlot();
        if (outWaitStage != nullptr)
        {
            *outWaitStage = slot.waitStage;
        }
        return std::exchange(slot.waitSemaphore, VK_NULL_HANDLE);
    }

    void ResetForDestroy() noexcept
    {
        for (FrameSlot &slot : ring)
        {
            slot.active.store(false, std::memory_order_release);
            slot.primaryCmd = VK_NULL_HANDLE;
            slot.preFrameMaterialCmd = VK_NULL_HANDLE;
            slot.inFrameMaterialCmd = VK_NULL_HANDLE;
            slot.waitSemaphore = VK_NULL_HANDLE;
            slot.waitStage = 0;
        }
    }

private:
    struct FrameSlot
    {
        VkCommandBuffer      primaryCmd = VK_NULL_HANDLE;
        VkCommandBuffer      preFrameMaterialCmd = VK_NULL_HANDLE;
        VkCommandBuffer      inFrameMaterialCmd = VK_NULL_HANDLE;
        VkSemaphore          waitSemaphore = VK_NULL_HANDLE;
        VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        std::atomic<bool>    active{ false };
    };

    static VkCommandBuffer AcquireOrReuseGraphicsCmd(
        VkCommandBuffer &slotCmd,
        const std::shared_ptr<CommandBufferManager> &cmdManager)
    {
        if (slotCmd == VK_NULL_HANDLE && cmdManager != nullptr)
        {
            slotCmd = cmdManager->StartGraphicsCmd();
        }
        return slotCmd;
    }

    FrameSlot &CurrentSlot()
    {
        return ring[GetFrameIndex()];
    }

    const FrameSlot &CurrentSlot() const
    {
        return ring[GetFrameIndex()];
    }

    std::atomic<uint32_t> activeSlot{ MAX_FRAMES_IN_FLIGHT - 1u };
    std::array<FrameSlot, MAX_FRAMES_IN_FLIGHT> ring{};
};

} // namespace qray
