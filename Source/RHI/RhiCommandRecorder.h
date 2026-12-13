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
    static constexpr uint32_t kMaxTasks = 8u;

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
    void Shutdown();

private:
    static uint32_t ResolveWorkerCount(uint32_t requestedWorkers);
    void DrainWaveTasks(uint32_t targetGen, uint32_t taskCount);
    void WorkerLoop();

    std::atomic<bool> enabled{true};
    std::atomic<bool> stopRequested{false};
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
