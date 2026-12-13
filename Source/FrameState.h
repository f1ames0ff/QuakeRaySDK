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
        activeSlot = (activeSlot + 1u) % MAX_FRAMES_IN_FLIGHT;
        return activeSlot;
    }

    uint32_t GetFrameIndex() const
    {
        assert(activeSlot < MAX_FRAMES_IN_FLIGHT);
        return activeSlot;
    }

    static uint32_t GetPrevFrameIndex(uint32_t frameIndex)
    {
        assert(frameIndex < MAX_FRAMES_IN_FLIGHT);
        return (frameIndex + (MAX_FRAMES_IN_FLIGHT - 1u)) % MAX_FRAMES_IN_FLIGHT;
    }

    void OnBeginFrame(VkCommandBuffer cmd)
    {
        FrameSlot &slot = CurrentSlot();
        assert(!slot.active);
        assert(slot.primaryCmd == VK_NULL_HANDLE);
        slot.active = true;
        slot.primaryCmd = cmd;
    }

    void OnEndFrame()
    {
        FrameSlot &slot = CurrentSlot();
        assert(slot.active);
        assert(slot.preFrameMaterialCmd == VK_NULL_HANDLE);
        assert(slot.inFrameMaterialCmd == VK_NULL_HANDLE);
        slot.active = false;
        slot.primaryCmd = VK_NULL_HANDLE;
    }

    VkCommandBuffer GetCmdBuffer() const
    {
        const FrameSlot &slot = CurrentSlot();
        assert(slot.active);
        return slot.primaryCmd;
    }

    VkCommandBuffer GetCmdBufferForMaterials(const std::shared_ptr<CommandBufferManager> &cmdManager)
    {
        FrameSlot &slot = CurrentSlot();
        if (slot.active)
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
        return CurrentSlot().active;
    }

    void SetSemaphore(VkSemaphore semaphore, VkPipelineStageFlags stage)
    {
        FrameSlot &slot = CurrentSlot();
        slot.waitSemaphore = semaphore;
        slot.waitStage = stage;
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

private:
    struct FrameSlot
    {
        VkCommandBuffer primaryCmd = VK_NULL_HANDLE;
        VkCommandBuffer preFrameMaterialCmd = VK_NULL_HANDLE;
        VkCommandBuffer inFrameMaterialCmd = VK_NULL_HANDLE;
        VkSemaphore waitSemaphore = VK_NULL_HANDLE;
        VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        bool active = false;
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
        assert(activeSlot < MAX_FRAMES_IN_FLIGHT);
        return ring[activeSlot];
    }

    const FrameSlot &CurrentSlot() const
    {
        assert(activeSlot < MAX_FRAMES_IN_FLIGHT);
        return ring[activeSlot];
    }

    uint32_t activeSlot = MAX_FRAMES_IN_FLIGHT - 1u;
    std::array<FrameSlot, MAX_FRAMES_IN_FLIGHT> ring{};
};

} // namespace qray
