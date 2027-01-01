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
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

namespace qray::rhi
{

// Persistent fork-join worker pool for parallel NVRHI command-list recording within a frame wave.
// Callers enqueue disjoint recording lanes via Dispatch(); task 0 runs on the calling thread while
// persistent workers execute remaining tasks with zero per-frame heap allocation.
class RhiCommandRecorder final
{
public:
    static constexpr uint32_t kMaxTasks = 16u;

    struct Task
    {
        void (*fn)(void *) = nullptr;
        void *userData = nullptr;

        void Invoke() const
        {
            if (fn != nullptr)
            {
                fn(userData);
            }
        }
    };

    template <typename Fn>
    static Task MakeTask(Fn &callable)
    {
        return Task{
            [](void *p)
            {
                (*static_cast<Fn *>(p))();
            },
            &callable
        };
    }

    explicit RhiCommandRecorder(uint32_t requestedWorkers = 0u);
    ~RhiCommandRecorder();

    RhiCommandRecorder(const RhiCommandRecorder &) = delete;
    RhiCommandRecorder &operator=(const RhiCommandRecorder &) = delete;
    RhiCommandRecorder(RhiCommandRecorder &&) = delete;
    RhiCommandRecorder &operator=(RhiCommandRecorder &&) = delete;

    void SetEnabled(bool enable);
    bool IsEnabled() const { return enabled.load(std::memory_order_acquire); }
    uint32_t GetWorkerCount() const { return static_cast<uint32_t>(workers.size()); }

    void Dispatch(const Task *pTasks, uint32_t taskCount);

    // Shards [0, itemCount) into contiguous subranges of at least minGrain items and invokes
    // fn(begin, end) across the persistent worker pool with main-thread participation and zero
    // heap allocation.
    template <typename Fn>
    void ParallelFor(uint32_t itemCount, uint32_t minGrain, Fn &&fn)
    {
        if (itemCount == 0u)
        {
            return;
        }

        const uint32_t grain = (minGrain > 0u) ? minGrain : 1u;
        const uint32_t maxByGrain = (itemCount + grain - 1u) / grain;
        const uint32_t maxByPool = GetWorkerCount() + 1u;
        const uint32_t taskCount = std::min({ kMaxTasks, maxByGrain, maxByPool });
        if (!IsEnabled() || taskCount <= 1u || workers.empty() ||
            dispatchActive.load(std::memory_order_acquire))
        {
            fn(0u, itemCount);
            return;
        }

        struct RangeCtx
        {
            Fn *pFn;
            uint32_t begin;
            uint32_t end;
        };

        std::array<RangeCtx, kMaxTasks> ranges = {};
        std::array<Task, kMaxTasks> shardTasks = {};

        const uint32_t baseChunk = itemCount / taskCount;
        const uint32_t remainder = itemCount % taskCount;
        uint32_t cursor = 0u;
        for (uint32_t i = 0u; i < taskCount; ++i)
        {
            const uint32_t chunk = baseChunk + (i < remainder ? 1u : 0u);
            ranges[i] = { &fn, cursor, cursor + chunk };
            cursor += chunk;
            shardTasks[i] = Task{
                [](void *p)
                {
                    const auto *ctx = static_cast<const RangeCtx *>(p);
                    (*ctx->pFn)(ctx->begin, ctx->end);
                },
                &ranges[i]
            };
        }

        Dispatch(shardTasks.data(), taskCount);
    }

    void Shutdown();

private:
    static uint32_t ResolveWorkerCount(uint32_t requestedWorkers);
    void DrainWaveTasks(uint32_t targetGen, uint32_t taskCount);
    void WorkerLoop();

    std::atomic<bool> enabled{true};
    std::atomic<bool> stopRequested{false};
    std::atomic<bool> dispatchActive{false};
    // Packed (generation << 32) | taskCount so workers observe generation and count atomically.
    std::atomic<uint64_t> waveHeader{0u};
    // Packed (generation << 32) | nextTaskIndex so late workers never steal from a subsequent wave.
    std::atomic<uint64_t> nextTaskAndGen{0u};
    std::atomic<uint32_t> completedTasks{0u};
    uint32_t hostGeneration = 0u;

    std::array<Task, kMaxTasks> tasks = {};
    std::mutex wakeMutex;
    std::condition_variable workCv;
    std::vector<std::thread> workers;
};

} // namespace qray::rhi
