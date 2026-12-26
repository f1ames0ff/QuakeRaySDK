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

#include "RhiFrameContext.h"

#include <array>
#include <atomic>
#include "../CpuFrameProfiler.h"

#include <utility>

namespace qray::rhi
{

namespace
{

std::atomic<uint64_t> g_totalGraphicsSubmits{0u};
std::atomic<uint64_t> g_totalComputeSubmits{0u};
std::atomic<uint64_t> g_totalBatchedFrames{0u};

void RecordQueueSubmit(nvrhi::CommandQueue queue)
{
    if (queue == nvrhi::CommandQueue::Compute)
    {
        g_totalComputeSubmits.fetch_add(1u, std::memory_order_relaxed);
    }
    else
    {
        g_totalGraphicsSubmits.fetch_add(1u, std::memory_order_relaxed);
    }
}

} // namespace

uint64_t RhiFrameContext::GetTotalGraphicsSubmits()
{
    return g_totalGraphicsSubmits.load(std::memory_order_relaxed);
}

uint64_t RhiFrameContext::GetTotalComputeSubmits()
{
    return g_totalComputeSubmits.load(std::memory_order_relaxed);
}

uint64_t RhiFrameContext::GetTotalBatchedFrames()
{
    return g_totalBatchedFrames.load(std::memory_order_relaxed);
}

RhiFrameContext::RhiFrameContext() = default;

RhiFrameContext::~RhiFrameContext()
{
    // The header leaves the drain to the teardown caller (WaitForIdle), so the destructor only drops
    // what the context owns and does not wait itself.
    for (Slot &s : slots)
    {
        s.retireQueue.clear();
        s.computeDoneQuery = nullptr;
        s.computeCommandList = nullptr;
        s.frameDoneQuery = nullptr;
        s.commandList = nullptr;
    }

    slots.clear();
    hasAsyncCompute = false;
    device = nullptr;
}

bool RhiFrameContext::Create(nvrhi::IDevice *pDevice, uint32_t frameCount)
{
    if (pDevice == nullptr || frameCount == 0)
    {
        return false;
    }

    // Every failure below funnels through this, so the object is empty whatever failed: IsCreated()
    // stays false, the destructor has nothing to release, and a retry starts from scratch instead of
    // mixing the lists of the old attempt with the new ones (RhiTextureTable.cpp:63).
    auto empty = [this]()
    {
        slots.clear();

        device = nullptr;
        currentSlot = 0;
        hasAsyncCompute = false;
    };

    empty();

    // The retire queue is Vulkan-only work and the semaphore calls come from nvrhi/vulkan.h, so the
    // context needs the Vulkan backend; the frame skeleton makes the same cast
    // (NvrhiFrameSkeleton.cpp:69).
    device = dynamic_cast<nvrhi::vulkan::IDevice *>(pDevice);
    if (device == nullptr)
    {
        empty();
        return false;
    }

    // One list per engine frame slot: a list may be re-opened while its previous submission is still
    // executing (the header), so one list per slot is what lets the CPU run ahead by the engine's
    // MAX_FRAMES_IN_FLIGHT.
    slots.resize(frameCount);

    const nvrhi::CommandListParameters graphicsParams =
        nvrhi::CommandListParameters().setEnableImmediateExecution(false);
    for (uint32_t i = 0; i < frameCount; i++)
    {
        slots[i].commandList = device->createCommandList(graphicsParams);
        slots[i].frameDoneQuery = device->createEventQuery();
        if (slots[i].commandList == nullptr || slots[i].frameDoneQuery == nullptr)
        {
            empty();
            return false;
        }
    }

    if (device->queryFeatureSupport(nvrhi::Feature::ComputeQueue))
    {
        const nvrhi::CommandListParameters computeParams =
            nvrhi::CommandListParameters()
                .setQueueType(nvrhi::CommandQueue::Compute)
                .setEnableImmediateExecution(false);
        bool computeOk = true;
        for (uint32_t i = 0; i < frameCount; i++)
        {
            slots[i].computeCommandList = device->createCommandList(computeParams);
            slots[i].computeDoneQuery = device->createEventQuery();
            if (slots[i].computeCommandList == nullptr || slots[i].computeDoneQuery == nullptr)
            {
                computeOk = false;
                break;
            }
        }
        if (computeOk)
        {
            hasAsyncCompute = true;
        }
        else
        {
            for (Slot &s : slots)
            {
                s.computeCommandList = nullptr;
                s.computeDoneQuery = nullptr;
            }
        }
    }

    return true;
}

void RhiFrameContext::WaitForSlot(uint32_t slot, CpuFrameProfiler *cpuProfiler)
{
    if (!IsCreated() || slot >= slots.size())
    {
        return;
    }

    Slot &s = slots[slot];

    if (s.commandList == nullptr)
    {
        return;
    }

    bool drainedAny = false;
    if (s.hasComputeSubmission)
    {
        if (s.computeDoneQuery != nullptr)
        {
            CpuProfileScope wait(cpuProfiler, QR_CPU_PASS_SLOT_WAIT);
            device->waitEventQuery(s.computeDoneQuery);
            device->resetEventQuery(s.computeDoneQuery);
        }
        s.hasComputeSubmission = false;
        s.lastComputeInstance = 0;
        drainedAny = true;
    }

    if (s.hasSubmission)
    {
        if (s.frameDoneQuery != nullptr)
        {
            CpuProfileScope wait(cpuProfiler, QR_CPU_PASS_SLOT_WAIT);
            device->waitEventQuery(s.frameDoneQuery);
            device->resetEventQuery(s.frameDoneQuery);
        }
        s.hasSubmission = false;
        drainedAny = true;
    }

    std::vector<std::function<void()>> toDrop;
    {
        std::lock_guard<std::mutex> lock(retireMutex);
        toDrop.swap(s.retireQueue);
    }
    if (drainedAny || !toDrop.empty())
    {
        CpuProfileScope collect(cpuProfiler, QR_CPU_PASS_SLOT_GC);
        toDrop.clear();
        device->runGarbageCollection();
    }

    currentSlot = slot;
}

void RhiFrameContext::BeginSlot(uint32_t slot, CpuFrameProfiler *cpuProfiler)
{
    if (!IsCreated() || slot >= slots.size())
    {
        return;
    }

    Slot &s = slots[slot];

    // WaitForIdle releases the lists while the slots stay in place; a BeginSlot that arrives after it
    // is out of the frame loop already, so it must not open a list that is not there.
    if (s.commandList == nullptr)
    {
        return;
    }

    WaitForSlot(slot, cpuProfiler);

    if (s.isOpen)
    {
        currentSlot = slot;
        return;
    }

    currentSlot = slot;
    s.commandList->open();
    s.isOpen = true;
}

nvrhi::ICommandList *RhiFrameContext::GetCommandList(uint32_t slot) const
{
    if (!IsCreated() || slot >= slots.size())
    {
        return nullptr;
    }

    return slots[slot].commandList.Get();
}

void RhiFrameContext::EndSlot(uint32_t slot,
                              VkSemaphore semaphoreToWait,
                              VkSemaphore semaphoreToSignal,
                              nvrhi::CommandQueue queue)
{
    if (!IsCreated() || slot >= slots.size())
    {
        return;
    }

    Slot &s = slots[slot];

    // Nothing was opened for this slot, so there is nothing to close and submit.
    if (s.commandList == nullptr || !s.isOpen)
    {
        return;
    }

    // Transient queue state, exactly as the frame skeleton sets it (NvrhiFrameSkeleton.cpp:247-248):
    // the submit below consumes it and a later submission clears whatever remains
    // (vulkan-queue.cpp:203-206). NVRHI skips a null handle by itself (vulkan-queue.cpp:104,113);
    // the checks keep the semaphore ownership explicit - they belong to the caller.
    if (semaphoreToWait != VK_NULL_HANDLE)
    {
        device->queueWaitForSemaphore(queue, semaphoreToWait, 0);
    }

    if (semaphoreToSignal != VK_NULL_HANDLE)
    {
        device->queueSignalSemaphore(queue, semaphoreToSignal, 0);
    }

    s.commandList->close();
    s.isOpen = false;

    device->executeCommandList(s.commandList, queue);
    RecordQueueSubmit(queue);
    if (s.frameDoneQuery != nullptr)
    {
        // NVRHI's vulkan-queries.cpp asserts commandListID == 0 before re-arming an EventQuery.
        device->resetEventQuery(s.frameDoneQuery);
        device->setEventQuery(s.frameDoneQuery, queue);
    }
    s.hasSubmission = true;
}

void RhiFrameContext::AbortSlot(uint32_t slot, nvrhi::CommandQueue queue)
{
    if (!IsCreated() || slot >= slots.size())
    {
        return;
    }

    if (slots[slot].computeIsOpen)
    {
        EndAsyncCompute(slot);
    }

    if (slots[slot].isOpen)
    {
        EndSlot(slot, VK_NULL_HANDLE, VK_NULL_HANDLE, queue);
    }
    else if (slots[slot].hasSubmission && slots[slot].frameDoneQuery != nullptr)
    {
        device->resetEventQuery(slots[slot].frameDoneQuery);
        device->setEventQuery(slots[slot].frameDoneQuery, queue);
    }
}

uint64_t RhiFrameContext::SubmitAndReopenGraphics(uint32_t slot)
{
    if (!IsCreated() || slot >= slots.size())
    {
        return 0;
    }

    Slot &s = slots[slot];
    if (s.commandList == nullptr || !s.isOpen)
    {
        return 0;
    }

    s.commandList->close();
    s.isOpen = false;
    const uint64_t instance = device->executeCommandList(s.commandList, nvrhi::CommandQueue::Graphics);
    RecordQueueSubmit(nvrhi::CommandQueue::Graphics);
    s.hasSubmission = true;

    s.commandList->open();
    s.isOpen = true;
    return instance;
}

nvrhi::ICommandList *RhiFrameContext::BeginAsyncCompute(uint32_t slot, uint64_t waitGraphicsInstance)
{
    if (!IsCreated() || !hasAsyncCompute || slot >= slots.size())
    {
        return nullptr;
    }

    Slot &s = slots[slot];
    if (s.computeCommandList == nullptr)
    {
        return nullptr;
    }

    if (s.computeIsOpen)
    {
        EndAsyncCompute(slot);
    }

    s.computeCommandList->open();
    s.computeIsOpen = true;
    s.computeWaitGraphicsInstance = waitGraphicsInstance;
    return s.computeCommandList.Get();
}

uint64_t RhiFrameContext::EndAsyncCompute(uint32_t slot)
{
    if (!IsCreated() || !hasAsyncCompute || slot >= slots.size())
    {
        return 0;
    }

    Slot &s = slots[slot];
    if (s.computeCommandList == nullptr || !s.computeIsOpen)
    {
        return 0;
    }

    s.computeCommandList->close();
    s.computeIsOpen = false;

    if (s.lastComputeInstance != 0)
    {
        device->queueWaitForCommandList(
            nvrhi::CommandQueue::Compute, nvrhi::CommandQueue::Compute, s.lastComputeInstance);
    }

    if (s.computeWaitGraphicsInstance != 0)
    {
        device->queueWaitForCommandList(
            nvrhi::CommandQueue::Compute, nvrhi::CommandQueue::Graphics, s.computeWaitGraphicsInstance);
        s.computeWaitGraphicsInstance = 0;
    }

    const uint64_t instance = device->executeCommandList(s.computeCommandList, nvrhi::CommandQueue::Compute);
    RecordQueueSubmit(nvrhi::CommandQueue::Compute);
    s.lastComputeInstance = instance;
    if (s.computeDoneQuery != nullptr)
    {
        device->resetEventQuery(s.computeDoneQuery);
        device->setEventQuery(s.computeDoneQuery, nvrhi::CommandQueue::Compute);
    }
    s.hasComputeSubmission = true;
    return instance;
}

void RhiFrameContext::WaitGraphicsOnAsyncCompute(uint32_t slot, uint64_t computeInstance)
{
    if (!IsCreated() || !hasAsyncCompute || slot >= slots.size() || computeInstance == 0)
    {
        return;
    }

    Slot &s = slots[slot];
    if (s.commandList == nullptr || !s.isOpen)
    {
        return;
    }

    s.commandList->close();
    s.isOpen = false;
    device->executeCommandList(s.commandList, nvrhi::CommandQueue::Graphics);
    RecordQueueSubmit(nvrhi::CommandQueue::Graphics);
    s.hasSubmission = true;

    device->queueWaitForCommandList(
        nvrhi::CommandQueue::Graphics, nvrhi::CommandQueue::Compute, computeInstance);

    s.commandList->open();
    s.isOpen = true;
}

namespace
{

bool HasPixelShaderInitialState(bool keepInitialState, nvrhi::ResourceStates initialState)
{
    return keepInitialState &&
           (initialState & nvrhi::ResourceStates::PixelShaderResource) !=
               nvrhi::ResourceStates::Unknown;
}

void TransitionComputeBuffer(nvrhi::ICommandList *pCommandList,
                             nvrhi::IBuffer *pBuffer,
                             nvrhi::ResourceStates targetState,
                             bool skipPixelInitial)
{
    if (pBuffer == nullptr)
    {
        return;
    }
    const nvrhi::BufferDesc &bd = pBuffer->getDesc();
    if (bd.isVolatile || bd.cpuAccess != nvrhi::CpuAccessMode::None)
    {
        return;
    }
    if (skipPixelInitial && HasPixelShaderInitialState(bd.keepInitialState, bd.initialState))
    {
        return;
    }
    pCommandList->setBufferState(pBuffer, targetState);
}

void TransitionComputeBindingItem(nvrhi::ICommandList *pCommandList,
                                  const nvrhi::BindingSetItem &item)
{
    if (item.resourceHandle == nullptr)
    {
        return;
    }

    switch (item.type)
    {
    case nvrhi::ResourceType::Texture_SRV:
    {
        auto *pTex = static_cast<nvrhi::ITexture *>(item.resourceHandle);
        const nvrhi::TextureDesc &td = pTex->getDesc();
        if (!HasPixelShaderInitialState(td.keepInitialState, td.initialState))
        {
            pCommandList->setTextureState(
                pTex, item.subresources, nvrhi::ResourceStates::NonPixelShaderResource);
        }
        break;
    }
    case nvrhi::ResourceType::Texture_UAV:
        pCommandList->setTextureState(
            static_cast<nvrhi::ITexture *>(item.resourceHandle),
            item.subresources,
            nvrhi::ResourceStates::UnorderedAccess);
        break;
    case nvrhi::ResourceType::TypedBuffer_SRV:
    case nvrhi::ResourceType::StructuredBuffer_SRV:
    case nvrhi::ResourceType::RawBuffer_SRV:
        TransitionComputeBuffer(
            pCommandList,
            static_cast<nvrhi::IBuffer *>(item.resourceHandle),
            nvrhi::ResourceStates::NonPixelShaderResource,
            true);
        break;
    case nvrhi::ResourceType::TypedBuffer_UAV:
    case nvrhi::ResourceType::StructuredBuffer_UAV:
    case nvrhi::ResourceType::RawBuffer_UAV:
        TransitionComputeBuffer(
            pCommandList,
            static_cast<nvrhi::IBuffer *>(item.resourceHandle),
            nvrhi::ResourceStates::UnorderedAccess,
            false);
        break;
    case nvrhi::ResourceType::ConstantBuffer:
        TransitionComputeBuffer(
            pCommandList,
            static_cast<nvrhi::IBuffer *>(item.resourceHandle),
            nvrhi::ResourceStates::ConstantBuffer,
            false);
        break;
    case nvrhi::ResourceType::RayTracingAccelStruct:
        pCommandList->setAccelStructState(
            static_cast<nvrhi::rt::IAccelStruct *>(item.resourceHandle),
            nvrhi::ResourceStates::AccelStructRead);
        break;
    default:
        break;
    }
}

} // namespace

void RhiFrameContext::SetComputeStateForQueue(nvrhi::ICommandList *pCommandList,
                                              const nvrhi::ComputeState &state)
{
    if (pCommandList == nullptr)
    {
        return;
    }

    if (pCommandList->getDesc().queueType != nvrhi::CommandQueue::Compute)
    {
        pCommandList->setComputeState(state);
        return;
    }

    for (nvrhi::IBindingSet *pSet : state.bindings)
    {
        if (pSet == nullptr)
        {
            continue;
        }
        const nvrhi::BindingSetDesc *pDesc = pSet->getDesc();
        if (pDesc == nullptr)
        {
            continue;
        }
        for (const nvrhi::BindingSetItem &item : pDesc->bindings)
        {
            TransitionComputeBindingItem(pCommandList, item);
        }
    }

    if (state.indirectParams != nullptr)
    {
        pCommandList->setBufferState(state.indirectParams, nvrhi::ResourceStates::IndirectArgument);
    }

    pCommandList->setEnableAutomaticBarriers(false);
    pCommandList->setComputeState(state);
    pCommandList->setEnableAutomaticBarriers(true);
}

void RhiFrameContext::RetireRelease(std::function<void()> release)
{
    // Without slots there is no submission of this context that could still reference the resource,
    // so nothing can be deferred behind: release at once instead of writing out of bounds. Before the
    // first BeginSlot everything lands in slot 0, which the header calls safe - nothing is in flight.
    std::lock_guard<std::mutex> lock(retireMutex);
    if (slots.empty())
    {
        release();
        return;
    }

    slots[currentSlot].retireQueue.push_back(std::move(release));
}

nvrhi::ICommandList *RhiFrameContext::GetAuxGraphicsCommandList(uint32_t slotIndex, uint32_t auxIndex)
{
    if (device == nullptr || slotIndex >= slots.size() || auxIndex >= kMaxAuxGraphicsLists)
    {
        return nullptr;
    }

    Slot &s = slots[slotIndex];
    if (s.auxCommandLists[auxIndex] == nullptr)
    {
        nvrhi::CommandListParameters params;
        params.queueType = nvrhi::CommandQueue::Graphics;
        s.auxCommandLists[auxIndex] = device->createCommandList(params);
    }
    return s.auxCommandLists[auxIndex].Get();
}

nvrhi::ICommandList *RhiFrameContext::GetAsyncComputeCommandList(uint32_t slotIndex)
{
    if (!hasAsyncCompute || device == nullptr || slotIndex >= slots.size())
    {
        return nullptr;
    }

    Slot &s = slots[slotIndex];
    if (s.computeCommandList == nullptr)
    {
        nvrhi::CommandListParameters params;
        params.queueType = nvrhi::CommandQueue::Compute;
        s.computeCommandList = device->createCommandList(params);
    }
    return s.computeCommandList.Get();
}

uint64_t RhiFrameContext::SubmitGraphicsBatch(uint32_t slotIndex,
                                              nvrhi::ICommandList *const *lists,
                                              uint32_t count)
{
    if (device == nullptr || slotIndex >= slots.size() || lists == nullptr || count == 0u)
    {
        return 0u;
    }

    std::array<nvrhi::ICommandList *, kMaxAuxGraphicsLists + 4u> compact = {};
    uint32_t validCount = 0u;
    for (uint32_t i = 0u; i < count && validCount < compact.size(); ++i)
    {
        if (lists[i] != nullptr)
        {
            compact[validCount++] = lists[i];
        }
    }
    if (validCount == 0u)
    {
        return 0u;
    }

    const uint64_t inst = device->executeCommandLists(
        compact.data(), validCount, nvrhi::CommandQueue::Graphics);
    RecordQueueSubmit(nvrhi::CommandQueue::Graphics);
    Slot &s = slots[slotIndex];
    s.lastGraphicsInstance = inst;
    s.computeWaitGraphicsInstance = inst;
    s.hasSubmission = true;
    return inst;
}

void RhiFrameContext::SubmitAsyncComputeList(uint32_t slotIndex, uint64_t waitGraphicsInstance)
{
    if (!hasAsyncCompute || device == nullptr || slotIndex >= slots.size())
    {
        return;
    }

    Slot &s = slots[slotIndex];
    if (s.computeCommandList == nullptr)
    {
        return;
    }

    if (s.lastComputeInstance != 0u)
    {
        device->queueWaitForCommandList(
            nvrhi::CommandQueue::Compute, nvrhi::CommandQueue::Compute, s.lastComputeInstance);
    }

    if (waitGraphicsInstance != 0u)
    {
        device->queueWaitForCommandList(
            nvrhi::CommandQueue::Compute, nvrhi::CommandQueue::Graphics, waitGraphicsInstance);
    }

    s.lastComputeInstance = device->executeCommandList(
        s.computeCommandList.Get(), nvrhi::CommandQueue::Compute);
    RecordQueueSubmit(nvrhi::CommandQueue::Compute);
    s.computeIsOpen = false;
    s.hasComputeSubmission = true;
    if (s.computeDoneQuery != nullptr)
    {
        device->resetEventQuery(s.computeDoneQuery);
        device->setEventQuery(s.computeDoneQuery, nvrhi::CommandQueue::Compute);
    }
}

void RhiFrameContext::QueueGraphicsWaitOnAsyncCompute(uint32_t slotIndex)
{
    if (!hasAsyncCompute || device == nullptr || slotIndex >= slots.size())
    {
        return;
    }

    Slot &s = slots[slotIndex];
    if (s.hasComputeSubmission && s.lastComputeInstance != 0u)
    {
        device->queueWaitForCommandList(
            nvrhi::CommandQueue::Graphics, nvrhi::CommandQueue::Compute, s.lastComputeInstance);
    }
}

void RhiFrameContext::EndSlotBatch(uint32_t slotIndex,
                                   nvrhi::ICommandList *const *lists,
                                   uint32_t count,
                                   VkSemaphore semaphoreToWait,
                                   VkSemaphore semaphoreToSignal,
                                   nvrhi::CommandQueue queue)
{
    if (device == nullptr || slotIndex >= slots.size())
    {
        return;
    }

    Slot &s = slots[slotIndex];
    if (semaphoreToWait != VK_NULL_HANDLE)
    {
        device->queueWaitForSemaphore(queue, semaphoreToWait, 0);
    }
    if (semaphoreToSignal != VK_NULL_HANDLE)
    {
        device->queueSignalSemaphore(queue, semaphoreToSignal, 0);
    }

    if (s.isOpen && s.commandList != nullptr)
    {
        s.commandList->close();
        s.isOpen = false;
    }

    if (lists != nullptr && count > 0u)
    {
        std::array<nvrhi::ICommandList *, kMaxAuxGraphicsLists + 4u> compact = {};
        uint32_t validCount = 0u;
        for (uint32_t i = 0u; i < count && validCount < compact.size(); ++i)
        {
            if (lists[i] != nullptr)
            {
                compact[validCount++] = lists[i];
            }
        }
        if (validCount > 0u)
        {
            s.lastGraphicsInstance = device->executeCommandLists(
                compact.data(), validCount, queue);
            RecordQueueSubmit(queue);
            g_totalBatchedFrames.fetch_add(1u, std::memory_order_relaxed);
            s.hasSubmission = true;
        }
    }

    if (s.frameDoneQuery != nullptr)
    {
        device->resetEventQuery(s.frameDoneQuery);
        device->setEventQuery(s.frameDoneQuery, queue);
    }
}

void RhiFrameContext::WaitForIdle()
{
    if (device != nullptr)
    {
        device->waitForIdle();
    }

    // Every submission has finished by now, so the retire queues can run and the lists can go. The
    // slots themselves stay; IsCreated() turns false only at the destructor.
    for (Slot &s : slots)
    {
        {
            std::lock_guard<std::mutex> lock(retireMutex);
            s.retireQueue.clear();
        }
        s.hasComputeSubmission = false;
        s.computeIsOpen = false;
        s.computeWaitGraphicsInstance = 0;
        s.lastComputeInstance = 0;
        s.lastGraphicsInstance = 0;
        if (device != nullptr && s.computeDoneQuery != nullptr)
        {
            device->resetEventQuery(s.computeDoneQuery);
        }
        s.computeDoneQuery = nullptr;
        s.computeCommandList = nullptr;

        s.hasSubmission = false;
        s.isOpen = false;
        if (device != nullptr && s.frameDoneQuery != nullptr)
        {
            device->resetEventQuery(s.frameDoneQuery);
        }
        s.frameDoneQuery = nullptr;
        s.commandList = nullptr;
        for (nvrhi::CommandListHandle &aux : s.auxCommandLists)
        {
            aux = nullptr;
        }
    }
    hasAsyncCompute = false;
}

}
