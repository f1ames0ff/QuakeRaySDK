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

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace
{

bool Require(bool condition, const char *message)
{
    if (!condition)
    {
        std::fprintf(stderr, "FAIL: %s\n", message);
        return false;
    }
    return true;
}

bool VerifyWorkersExecuteOffMainThread(qray::rhi::RhiCommandRecorder &recorder, std::thread::id mainThread)
{
    struct WorkerProbe
    {
        std::thread::id mainThread;
        std::atomic<bool> workerObserved{false};
    };

    WorkerProbe probe{};
    probe.mainThread = mainThread;

    std::array<qray::rhi::RhiCommandRecorder::Task, qray::rhi::RhiCommandRecorder::kMaxTasks> tasks = {};
    tasks[0].userData = &probe;
    tasks[0].fn = [](void *p) {
        auto *state = static_cast<WorkerProbe *>(p);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
        uint32_t spins = 0u;
        while (!state->workerObserved.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() < deadline)
        {
            if ((++spins & 63u) == 0u)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            else
            {
                std::this_thread::yield();
            }
        }
    };

    for (uint32_t i = 1u; i < qray::rhi::RhiCommandRecorder::kMaxTasks; ++i)
    {
        tasks[i].userData = &probe;
        tasks[i].fn = [](void *p) {
            auto *state = static_cast<WorkerProbe *>(p);
            if (std::this_thread::get_id() != state->mainThread)
            {
                state->workerObserved.store(true, std::memory_order_release);
            }
        };
    }

    recorder.Dispatch(tasks.data(), qray::rhi::RhiCommandRecorder::kMaxTasks);
    return Require(probe.workerObserved.load(std::memory_order_acquire),
                   "enabled recorder executes tasks across worker threads");
}

bool TestWorkerCountAndEnableToggle()
{
    qray::rhi::RhiCommandRecorder defaultRecorder;
    if (!Require(defaultRecorder.GetWorkerCount() >= 1u, "default worker count >= 1"))
    {
        return false;
    }
    defaultRecorder.Shutdown();
    defaultRecorder.Shutdown();

    qray::rhi::RhiCommandRecorder clamped(99u);
    if (!Require(clamped.GetWorkerCount() == qray::rhi::RhiCommandRecorder::kMaxTasks - 1u,
                 "worker count clamped to kMaxTasks - 1"))
    {
        return false;
    }
    clamped.Shutdown();

    qray::rhi::RhiCommandRecorder recorder(3u);
    if (!Require(recorder.GetWorkerCount() == 3u, "requested 3 workers"))
    {
        return false;
    }

    const std::thread::id mainThread = std::this_thread::get_id();
    recorder.SetEnabled(false);
    if (!Require(!recorder.IsEnabled(), "SetEnabled(false) updates state"))
    {
        return false;
    }

    std::array<std::thread::id, qray::rhi::RhiCommandRecorder::kMaxTasks> ids = {};
    std::array<qray::rhi::RhiCommandRecorder::Task, qray::rhi::RhiCommandRecorder::kMaxTasks> tasks = {};
    std::array<uint32_t, qray::rhi::RhiCommandRecorder::kMaxTasks> indices = {};
    for (uint32_t i = 0u; i < qray::rhi::RhiCommandRecorder::kMaxTasks; ++i)
    {
        indices[i] = i;
        tasks[i].userData = &ids[i];
        tasks[i].fn = [](void *p) {
            *static_cast<std::thread::id *>(p) = std::this_thread::get_id();
        };
    }

    recorder.Dispatch(tasks.data(), qray::rhi::RhiCommandRecorder::kMaxTasks);
    for (uint32_t i = 0u; i < qray::rhi::RhiCommandRecorder::kMaxTasks; ++i)
    {
        if (!Require(ids[i] == mainThread, "disabled recorder runs all tasks on calling thread"))
        {
            return false;
        }
    }

    recorder.SetEnabled(true);
    if (!Require(recorder.IsEnabled(), "SetEnabled(true) updates state"))
    {
        return false;
    }

    return VerifyWorkersExecuteOffMainThread(recorder, mainThread);
}

bool TestDisjointWaveBurst()
{
    qray::rhi::RhiCommandRecorder recorder(3u);
    recorder.SetEnabled(true);

    recorder.Dispatch(nullptr, 0u);
    std::array<qray::rhi::RhiCommandRecorder::Task, qray::rhi::RhiCommandRecorder::kMaxTasks> edgeTasks = {};
    recorder.Dispatch(edgeTasks.data(), 0u);

    constexpr uint32_t kSlotsPerLane = 16u;
    constexpr uint32_t kNumWaves = 5000u;
    std::vector<uint64_t> outputs(qray::rhi::RhiCommandRecorder::kMaxTasks * kSlotsPerLane, 0u);
    std::atomic<uint32_t> completedInWave{ 0u };

    struct LaneCtx
    {
        uint32_t lane = 0u;
        uint32_t wave = 0u;
        uint64_t *pOut = nullptr;
        std::atomic<uint32_t> *pCounter = nullptr;
    };

    for (uint32_t taskCount = 1u; taskCount <= qray::rhi::RhiCommandRecorder::kMaxTasks; ++taskCount)
    {
        const uint32_t waves = (taskCount == qray::rhi::RhiCommandRecorder::kMaxTasks) ? kNumWaves : 200u;
        std::array<LaneCtx, qray::rhi::RhiCommandRecorder::kMaxTasks> contexts = {};
        std::array<qray::rhi::RhiCommandRecorder::Task, qray::rhi::RhiCommandRecorder::kMaxTasks> tasks = {};

        for (uint32_t wave = 1u; wave <= waves; ++wave)
        {
            completedInWave.store(0u, std::memory_order_relaxed);
            for (uint32_t lane = 0u; lane < taskCount; ++lane)
            {
                contexts[lane] = { lane, wave, &outputs[lane * kSlotsPerLane], &completedInWave };
                tasks[lane].userData = &contexts[lane];
                tasks[lane].fn = [](void *p) {
                    const auto *ctx = static_cast<const LaneCtx *>(p);
                    for (uint32_t k = 0u; k < 16u; ++k)
                    {
                        ctx->pOut[k] = uint64_t(ctx->wave) * 131ull + uint64_t(ctx->lane) * 17ull + k + 1ull;
                    }
                    ctx->pCounter->fetch_add(1u, std::memory_order_release);
                };
            }

            recorder.Dispatch(tasks.data(), taskCount);

            if (!Require(completedInWave.load(std::memory_order_acquire) == taskCount,
                         "wave completed count mismatch"))
            {
                return false;
            }
            for (uint32_t lane = 0u; lane < taskCount; ++lane)
            {
                for (uint32_t k = 0u; k < kSlotsPerLane; ++k)
                {
                    const uint64_t expected =
                        uint64_t(wave) * 131ull + uint64_t(lane) * 17ull + k + 1ull;
                    if (outputs[lane * kSlotsPerLane + k] != expected)
                    {
                        std::fprintf(stderr, "FAIL: wave=%u lane=%u k=%u got=%llu expected=%llu\n",
                                     wave, lane, k,
                                     static_cast<unsigned long long>(outputs[lane * kSlotsPerLane + k]),
                                     static_cast<unsigned long long>(expected));
                        return false;
                    }
                }
            }
        }
    }

    recorder.Shutdown();
    return true;
}

} // namespace

int main()
{
    if (!TestWorkerCountAndEnableToggle())
    {
        return 1;
    }
    if (!TestDisjointWaveBurst())
    {
        return 1;
    }
    std::printf("PASS: ParallelCommandRecorderTests\n");
    return 0;
}
