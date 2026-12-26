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

#include <nvrhi/nvrhi.h>
#include <nvrhi/vulkan.h>

#include <cstdint>
#include <functional>
#include <mutex>
#include <vector>

namespace qray
{
class CpuFrameProfiler;
}

namespace qray::rhi
{

// The RHI frame model: one command list per engine frame slot plus a retire queue per slot, so that the
// RHI records the way the engine records and resources outlive exactly the frames the engine's own
// deferred destroy queues do.
//
// The engine's model is the reference: MAX_FRAMES_IN_FLIGHT (Common.h:31) slots, and anything retired in
// frame N is destroyed at the start of frame N+2, right after that slot's fence wait
// (TextureManager::texturesToDestroy, SamplerManager::samplersToDelete,
// CubemapManager::cubemapsToDestroy). BeginSlot mirrors that moment: it waits for the slot's previous
// submission and only then releases the slot's retire queue.
//
// Synchronization: the engine's frame fence cannot be used for RHI work - it is signalled by the legacy
// submit, which happens after NvrhiFrameSkeleton::Render already submitted to the NVRHI queue - so the
// only honest sync point is the command queue's completed instance, which executeCommandList returns and
// queueGetCompletedInstance reports. NVRHI has no blocking per-queue wait, so BeginSlot polls that
// counter; in practice the slot's submission is two frames old and the check succeeds immediately.
//
// Semaphore ownership stays with the engine: the caller passes the acquire and the render-finished
// semaphore per slot, and EndSlot sets them as transient queue state right before the submit, exactly as
// NvrhiFrameSkeleton does today (NVRHI clears that state on the next submission, vulkan-queue.cpp:203-206).
//
// NVRHI allows a list to be re-opened while its previous submission is still executing: open() takes a
// fresh VkCommandBuffer and pool from the queue's shared pool, and the old buffer returns only at
// runGarbageCollection (vulkan-queue.cpp:339-384), so one list per slot is what lets the CPU run ahead.
//
// Retiring: anything a recorded list may still reference has to pass through Retire instead of being
// dropped. The backend does not register descriptor tables in referencedResources
// (vulkan-resource-bindings.cpp:1003-1009), so an immediate release can destroy a VkSampler the GPU is
// still reading, and the engine's fence proves nothing about the NVRHI queue.
class RhiFrameContext
{
public:
    RhiFrameContext();
    ~RhiFrameContext();

    RhiFrameContext(const RhiFrameContext &other) = delete;
    RhiFrameContext(RhiFrameContext &&other) noexcept = delete;
    RhiFrameContext &operator=(const RhiFrameContext &other) = delete;
    RhiFrameContext &operator=(RhiFrameContext &&other) noexcept = delete;

    // Creates one command list per slot. 'frameCount' is the engine's MAX_FRAMES_IN_FLIGHT. Returns false
    // and leaves the object empty if the device has no Vulkan interface or a list cannot be created.
    bool Create(nvrhi::IDevice *device, uint32_t frameCount);

    bool IsCreated() const { return !slots.empty(); }

    // Waits until the queue finished the slot's previous submission and releases everything retired
    // in that slot. Safe to call before BeginSlot (e.g. in BeginFrame before overwriting per-slot
    // staging or reading RayStats); BeginSlot then finds the slot already drained and only opens
    // its command list.
    void WaitForSlot(uint32_t slot, CpuFrameProfiler *cpuProfiler = nullptr);

    // Waits until the queue finished the slot's previous submission (if not already waited by
    // WaitForSlot), releases everything retired in that slot, runs NVRHI's garbage collection and
    // opens the slot's command list.
    void BeginSlot(uint32_t slot, CpuFrameProfiler *cpuProfiler = nullptr);

    // The slot's open command list; null unless the slot is between BeginSlot and EndSlot.
    nvrhi::ICommandList *GetCommandList(uint32_t slot) const;

    // Closes the slot's list and submits it, waiting on 'semaphoreToWait' and signalling
    // 'semaphoreToSignal' (either may be VK_NULL_HANDLE). The submission's instance becomes the slot's
    // sync point for the next BeginSlot.
    void EndSlot(uint32_t slot,
                 VkSemaphore semaphoreToWait = VK_NULL_HANDLE,
                 VkSemaphore semaphoreToSignal = VK_NULL_HANDLE,
                 nvrhi::CommandQueue queue = nvrhi::CommandQueue::Graphics);

    // Closes and submits an open slot without swapchain semaphores when frame rendering aborts after
    // BeginSlot (so NVRHI runs CommandList::executed(), clears state tracking and retires resources).
    void AbortSlot(uint32_t slot,
                   nvrhi::CommandQueue queue = nvrhi::CommandQueue::Graphics);

    bool HasAsyncCompute() const { return hasAsyncCompute; }
    void SetComputeTimestampsSupported(bool supported) { computeTimestampsSupported = supported; }
    bool AreComputeTimestampsSupported() const { return computeTimestampsSupported; }

    // Closes and submits the graphics command list recorded so far for 'slot', immediately
    // re-opening it so later passes can continue recording. Returns the NVRHI submission instance.
    uint64_t SubmitAndReopenGraphics(uint32_t slot);

    // Opens the slot's async-compute command list (waiting on 'waitGraphicsInstance' when submitted).
    nvrhi::ICommandList *BeginAsyncCompute(uint32_t slot, uint64_t waitGraphicsInstance);

    // Closes and submits the slot's async-compute command list on CommandQueue::Compute.
    uint64_t EndAsyncCompute(uint32_t slot);

    // Submits the current graphics segment, schedules a GPU timeline wait on 'computeInstance',
    // and re-opens the graphics command list so subsequent passes read compute outputs safely.
    void WaitGraphicsOnAsyncCompute(uint32_t slot, uint64_t computeInstance);

    // Binds a compute state safely on both Graphics and Compute queues. On CommandQueue::Compute,
    // NVRHI's automatic barrier pass maps any binding layout containing ShaderType::Pixel to
    // ResourceStates::ShaderResource (VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT), which is invalid
    // on compute-only queues (VUID-vkCmdPipelineBarrier2-srcStageMask-09675 / -dstStageMask-09676).
    // On compute queues, transitions every bound resource with compute-legal stages instead.
    static void SetComputeStateForQueue(nvrhi::ICommandList *pCommandList,
                                        const nvrhi::ComputeState &state);

    // Defers the release of a resource until the queue has finished the submission it was used in. The
    // queue takes a reference immediately, so the caller may drop its own handle right after. Before the
    // first BeginSlot everything lands in slot 0, which is safe because nothing is in flight yet.
    template <typename T>
    void Retire(nvrhi::RefCountPtr<T> handle)
    {
        RetireRelease([handle = std::move(handle)]() mutable { handle = nullptr; });
    }

    // Waits until every submission finished and releases all retire queues. For teardown, not for the
    // frame loop.
    static constexpr uint32_t kMaxAuxGraphicsLists = 16u;

    nvrhi::ICommandList *GetAuxGraphicsCommandList(uint32_t slotIndex, uint32_t auxIndex);
    nvrhi::ICommandList *GetAsyncComputeCommandList(uint32_t slotIndex);
    uint64_t SubmitGraphicsBatch(uint32_t slotIndex, nvrhi::ICommandList *const *lists, uint32_t count);
    void SubmitAsyncComputeList(uint32_t slotIndex, uint64_t waitGraphicsInstance);
    void QueueGraphicsWaitOnAsyncCompute(uint32_t slotIndex);
    void EndSlotBatch(uint32_t slotIndex,
                      nvrhi::ICommandList *const *lists,
                      uint32_t count,
                      VkSemaphore semaphoreToWait = VK_NULL_HANDLE,
                      VkSemaphore semaphoreToSignal = VK_NULL_HANDLE,
                      nvrhi::CommandQueue queue = nvrhi::CommandQueue::Graphics);

    static uint64_t GetTotalGraphicsSubmits();
    static uint64_t GetTotalComputeSubmits();
    static uint64_t GetTotalBatchedFrames();

    void WaitForIdle();

private:
    void RetireRelease(std::function<void()> release);

    struct Slot
    {
        nvrhi::CommandListHandle commandList;
        nvrhi::CommandListHandle auxCommandLists[kMaxAuxGraphicsLists];
        nvrhi::EventQueryHandle frameDoneQuery;
        bool hasSubmission = false;
        bool isOpen = false;

        nvrhi::CommandListHandle computeCommandList;
        nvrhi::EventQueryHandle computeDoneQuery;
        bool hasComputeSubmission = false;
        bool computeIsOpen = false;
        uint64_t computeWaitGraphicsInstance = 0;
        uint64_t lastComputeInstance = 0;
        uint64_t lastGraphicsInstance = 0;

        std::vector<std::function<void()>> retireQueue;
    };

    nvrhi::vulkan::IDevice *device = nullptr;
    std::vector<Slot> slots;
    uint32_t currentSlot = 0;
    bool hasAsyncCompute = false;
    bool computeTimestampsSupported = false;
    mutable std::mutex retireMutex;
};

}
