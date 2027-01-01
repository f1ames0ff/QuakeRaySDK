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

#include "RhiCommandRecorder.h"

#include <algorithm>
#include <cassert>
#include <cstdlib>
#include <cstring>

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#include <immintrin.h>
#endif

namespace qray::rhi
{

namespace
{

constexpr uint32_t kWorkerSpinIterations = 1024u;

uint64_t PackU32Pair(uint32_t hi, uint32_t lo)
{
    return (uint64_t{hi} << 32) | lo;
}

uint32_t UnpackHi(uint64_t packed)
{
    return static_cast<uint32_t>(packed >> 32);
}

uint32_t UnpackLo(uint64_t packed)
{
    return static_cast<uint32_t>(packed & 0xFFFFFFFFu);
}

void CpuRelax()
{
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
    _mm_pause();
#elif defined(__aarch64__) || defined(_M_ARM64)
    asm volatile("yield" ::: "memory");
#else
    std::this_thread::yield();
#endif
}

void InvokeTasksInline(const RhiCommandRecorder::Task *pTasks, uint32_t count)
{
    for (uint32_t i = 0u; i < count; ++i)
    {
        pTasks[i].Invoke();
    }
}

struct DispatchActiveGuard
{
    std::atomic<bool> &flag;
    ~DispatchActiveGuard() { flag.store(false, std::memory_order_release); }
};

bool ReadEnvParallelEnabled()
{
    const char *env = std::getenv("QRAY_PARALLEL_CMD_RECORD");
    if (env == nullptr || env[0] == '\0')
    {
        return true;
    }
    if (std::strcmp(env, "0") == 0 || std::strcmp(env, "false") == 0 || std::strcmp(env, "off") == 0)
    {
        return false;
    }
    return true;
}

} // namespace

uint32_t RhiCommandRecorder::ResolveWorkerCount(uint32_t requestedWorkers)
{
    if (requestedWorkers > 0u)
    {
        return std::min(requestedWorkers, kMaxTasks - 1u);
    }

    const uint32_t hw = std::thread::hardware_concurrency();
    if (hw == 0u)
    {
        return 1u;
    }
    return std::clamp(hw > 2u ? hw - 2u : 1u, 1u, kMaxTasks - 1u);
}

RhiCommandRecorder::RhiCommandRecorder(uint32_t requestedWorkers)
{
    enabled.store(ReadEnvParallelEnabled(), std::memory_order_release);

    const uint32_t count = ResolveWorkerCount(requestedWorkers);
    workers.reserve(count);
    for (uint32_t i = 0u; i < count; ++i)
    {
        workers.emplace_back(&RhiCommandRecorder::WorkerLoop, this);
    }
}

RhiCommandRecorder::~RhiCommandRecorder()
{
    Shutdown();
}

void RhiCommandRecorder::SetEnabled(bool enable)
{
    enabled.store(enable, std::memory_order_release);
}

void RhiCommandRecorder::DrainWaveTasks(uint32_t targetGen, uint32_t taskCount)
{
    uint64_t cur = nextTaskAndGen.load(std::memory_order_relaxed);
    while (true)
    {
        const uint32_t curGen = UnpackHi(cur);
        const uint32_t curIdx = UnpackLo(cur);
        if (curGen != targetGen || curIdx >= taskCount)
        {
            break;
        }
        const uint64_t desired = PackU32Pair(curGen, curIdx + 1u);
        if (nextTaskAndGen.compare_exchange_weak(
                cur, desired, std::memory_order_acquire, std::memory_order_relaxed))
        {
            tasks[curIdx].Invoke();
            completedTasks.fetch_add(1u, std::memory_order_release);
            cur = nextTaskAndGen.load(std::memory_order_relaxed);
        }
    }
}

void RhiCommandRecorder::Dispatch(const Task *pTasks, uint32_t taskCount)
{
    if (pTasks == nullptr || taskCount == 0u)
    {
        return;
    }

    assert(taskCount <= kMaxTasks);
    const uint32_t clampedCount = std::min(taskCount, kMaxTasks);

    if (!enabled.load(std::memory_order_acquire) || clampedCount == 1u || workers.empty())
    {
        InvokeTasksInline(pTasks, clampedCount);
        return;
    }

    bool expected = false;
    if (!dispatchActive.compare_exchange_strong(
            expected, true, std::memory_order_acq_rel, std::memory_order_relaxed))
    {
        InvokeTasksInline(pTasks, clampedCount);
        return;
    }
    DispatchActiveGuard guard{ dispatchActive };

    for (uint32_t i = 0u; i < clampedCount; ++i)
    {
        tasks[i] = pTasks[i];
    }

    const uint32_t nextGen = hostGeneration + 1u;
    hostGeneration = nextGen;

    completedTasks.store(0u, std::memory_order_relaxed);
    nextTaskAndGen.store(PackU32Pair(nextGen, 1u), std::memory_order_relaxed);

    {
        std::lock_guard<std::mutex> lock(wakeMutex);
        waveHeader.store(PackU32Pair(nextGen, clampedCount), std::memory_order_release);
    }
    workCv.notify_all();

    tasks[0].Invoke();
    completedTasks.fetch_add(1u, std::memory_order_release);

    DrainWaveTasks(nextGen, clampedCount);

    while (completedTasks.load(std::memory_order_acquire) < clampedCount)
    {
        CpuRelax();
    }
}

void RhiCommandRecorder::WorkerLoop()
{
    uint32_t seenGeneration = 0u;

    while (!stopRequested.load(std::memory_order_acquire))
    {
        uint64_t header = waveHeader.load(std::memory_order_acquire);
        uint32_t currentGen = UnpackHi(header);
        for (uint32_t spin = 0u; spin < kWorkerSpinIterations && currentGen == seenGeneration; ++spin)
        {
            if (stopRequested.load(std::memory_order_acquire))
            {
                return;
            }
            CpuRelax();
            header = waveHeader.load(std::memory_order_acquire);
            currentGen = UnpackHi(header);
        }

        if (currentGen == seenGeneration)
        {
            std::unique_lock<std::mutex> lock(wakeMutex);
            workCv.wait(lock, [this, seenGeneration] {
                return stopRequested.load(std::memory_order_acquire) ||
                       UnpackHi(waveHeader.load(std::memory_order_acquire)) != seenGeneration;
            });
            header = waveHeader.load(std::memory_order_acquire);
            currentGen = UnpackHi(header);
        }

        if (stopRequested.load(std::memory_order_acquire))
        {
            return;
        }

        if (currentGen == seenGeneration)
        {
            continue;
        }
        seenGeneration = currentGen;

        DrainWaveTasks(currentGen, UnpackLo(header));
    }
}

void RhiCommandRecorder::Shutdown()
{
    if (workers.empty())
    {
        return;
    }

    {
        std::lock_guard<std::mutex> lock(wakeMutex);
        stopRequested.store(true, std::memory_order_release);
    }
    workCv.notify_all();

    for (std::thread &worker : workers)
    {
        if (worker.joinable())
        {
            worker.join();
        }
    }
    workers.clear();
}

} // namespace qray::rhi
