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
#include <cctype>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <thread>
#include <type_traits>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#include <immintrin.h>
#endif

namespace editor_parallel_detail
{

inline uint64_t PackU32Pair(uint32_t hi, uint32_t lo)
{
    return (uint64_t{hi} << 32) | lo;
}

inline uint32_t UnpackHi(uint64_t packed)
{
    return static_cast<uint32_t>(packed >> 32);
}

inline uint32_t UnpackLo(uint64_t packed)
{
    return static_cast<uint32_t>(packed & 0xFFFFFFFFu);
}

inline void CpuRelax()
{
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
    _mm_pause();
#elif defined(__aarch64__) || defined(_M_ARM64)
    asm volatile("yield" ::: "memory");
#else
    std::this_thread::yield();
#endif
}

inline bool EqualsIgnoreCaseAscii(const char *a, const char *b)
{
    if (a == nullptr || b == nullptr)
    {
        return false;
    }
    for (size_t i = 0u;; ++i)
    {
        const int ca = std::tolower(static_cast<unsigned char>(a[i]));
        const int cb = std::tolower(static_cast<unsigned char>(b[i]));
        if (ca != cb)
        {
            return false;
        }
        if (ca == '\0')
        {
            return true;
        }
    }
}

inline bool ReadEnvParallelEnabled()
{
    const char *env = std::getenv("QRAY_EDITOR_PARALLEL");
    if (env == nullptr || env[0] == '\0')
    {
        return true;
    }
    if (EqualsIgnoreCaseAscii(env, "0") || EqualsIgnoreCaseAscii(env, "false") ||
        EqualsIgnoreCaseAscii(env, "off"))
    {
        return false;
    }
    return true;
}

// Header-only persistent fork-join pool for editor CPU frame-prep workloads.
// Uses fixed task slots for zero per-dispatch heap allocation and an atomic active guard so nested
// or concurrent callers fall back inline without deadlocking or racing on shared wave state.
class EditorParallelPool final
{
public:
    static constexpr uint32_t kMaxTasks = 16u;
    static constexpr uint32_t kSpinIterations = 1024u;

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

    EditorParallelPool() : m_enabled(ReadEnvParallelEnabled())
    {
        if (!m_enabled)
        {
            return;
        }
        const uint32_t count = ResolveWorkerCount();
        m_workers.reserve(count);
        for (uint32_t i = 0u; i < count; ++i)
        {
            m_workers.emplace_back(&EditorParallelPool::WorkerLoop, this);
        }
    }

    ~EditorParallelPool() { Shutdown(); }

    EditorParallelPool(const EditorParallelPool &) = delete;
    EditorParallelPool &operator=(const EditorParallelPool &) = delete;
    EditorParallelPool(EditorParallelPool &&) = delete;
    EditorParallelPool &operator=(EditorParallelPool &&) = delete;

    bool IsEnabled() const { return m_enabled && !m_workers.empty(); }
    uint32_t GetWorkerCount() const { return static_cast<uint32_t>(m_workers.size()); }

    void Shutdown()
    {
        if (m_workers.empty())
        {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(m_wakeMutex);
            m_stopRequested.store(true, std::memory_order_release);
        }
        m_workCv.notify_all();
        for (std::thread &worker : m_workers)
        {
            if (worker.joinable())
            {
                worker.join();
            }
        }
        m_workers.clear();
    }

    template <typename Fn>
    void ParallelFor(uint32_t itemCount, uint32_t minGrain, Fn &&fn)
    {
        if (itemCount == 0u)
        {
            return;
        }

        const uint32_t grain = (minGrain > 0u) ? minGrain : 1u;
        const uint32_t maxByGrain = (itemCount - 1u) / grain + 1u;
        const uint32_t maxByPool = GetWorkerCount() + 1u;
        const uint32_t taskCount = std::min({ kMaxTasks, maxByGrain, maxByPool });
        if (!IsEnabled() || taskCount <= 1u)
        {
            fn(0u, itemCount);
            return;
        }

        using Callable = std::remove_reference_t<Fn>;
        struct RangeCtx
        {
            Callable *pFn;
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
            ranges[i] = { std::addressof(fn), cursor, cursor + chunk };
            cursor += chunk;
            shardTasks[i] = Task{
                [](void *p) {
                    const auto *ctx = static_cast<const RangeCtx *>(p);
                    (*ctx->pFn)(ctx->begin, ctx->end);
                },
                &ranges[i],
            };
        }

        Dispatch(shardTasks.data(), taskCount);
    }

private:
    struct ActiveGuard
    {
        std::atomic<bool> &flag;
        ~ActiveGuard() { flag.store(false, std::memory_order_release); }
    };

    static uint32_t ResolveWorkerCount()
    {
        const uint32_t hw = std::thread::hardware_concurrency();
        return std::clamp(hw > 2u ? hw - 2u : 1u, 1u, 8u);
    }

    static void InvokeInline(const Task *pTasks, uint32_t count)
    {
        for (uint32_t i = 0u; i < count; ++i)
        {
            pTasks[i].Invoke();
        }
    }

    void Dispatch(const Task *pTasks, uint32_t taskCount)
    {
        if (pTasks == nullptr || taskCount == 0u)
        {
            return;
        }
        const uint32_t clampedCount = std::min(taskCount, kMaxTasks);
        if (!IsEnabled() || clampedCount <= 1u)
        {
            InvokeInline(pTasks, clampedCount);
            return;
        }
        bool expected = false;
        if (!m_waveActive.compare_exchange_strong(expected, true, std::memory_order_acquire,
                                                  std::memory_order_relaxed))
        {
            InvokeInline(pTasks, clampedCount);
            return;
        }
        ActiveGuard guard{ m_waveActive };
        ExecuteWave(pTasks, clampedCount);
    }

    void ExecuteWave(const Task *pTasks, uint32_t clampedCount)
    {
        for (uint32_t i = 0u; i < clampedCount; ++i)
        {
            m_tasks[i] = pTasks[i];
        }
        uint32_t nextGen = m_hostGeneration + 1u;
        if (nextGen == 0u)
        {
            nextGen = 1u;
        }
        m_hostGeneration = nextGen;
        m_completedTasks.store(0u, std::memory_order_relaxed);
        m_nextTaskAndGen.store(PackU32Pair(nextGen, 1u), std::memory_order_relaxed);
        {
            std::lock_guard<std::mutex> lock(m_wakeMutex);
            m_waveHeader.store(PackU32Pair(nextGen, clampedCount), std::memory_order_release);
        }
        m_workCv.notify_all();

        m_tasks[0].Invoke();
        m_completedTasks.fetch_add(1u, std::memory_order_release);
        DrainWaveTasks(nextGen, clampedCount);
        while (m_completedTasks.load(std::memory_order_acquire) < clampedCount)
        {
            CpuRelax();
        }
    }

    void DrainWaveTasks(uint32_t targetGen, uint32_t taskCount)
    {
        uint64_t cur = m_nextTaskAndGen.load(std::memory_order_relaxed);
        while (true)
        {
            const uint32_t curGen = UnpackHi(cur);
            const uint32_t curIdx = UnpackLo(cur);
            if (curGen != targetGen || curIdx >= taskCount)
            {
                break;
            }
            const uint64_t desired = PackU32Pair(curGen, curIdx + 1u);
            if (m_nextTaskAndGen.compare_exchange_weak(cur, desired, std::memory_order_acquire,
                                                       std::memory_order_relaxed))
            {
                m_tasks[curIdx].Invoke();
                m_completedTasks.fetch_add(1u, std::memory_order_release);
                cur = m_nextTaskAndGen.load(std::memory_order_relaxed);
            }
        }
    }

    bool WaitForNextWave(uint32_t seenGeneration, uint64_t &outHeader)
    {
        uint64_t header = m_waveHeader.load(std::memory_order_acquire);
        uint32_t currentGen = UnpackHi(header);
        for (uint32_t spin = 0u; spin < kSpinIterations && currentGen == seenGeneration; ++spin)
        {
            if (m_stopRequested.load(std::memory_order_acquire))
            {
                return false;
            }
            CpuRelax();
            header = m_waveHeader.load(std::memory_order_acquire);
            currentGen = UnpackHi(header);
        }
        if (currentGen == seenGeneration)
        {
            std::unique_lock<std::mutex> lock(m_wakeMutex);
            m_workCv.wait(lock, [this, seenGeneration] {
                return m_stopRequested.load(std::memory_order_acquire) ||
                       UnpackHi(m_waveHeader.load(std::memory_order_acquire)) != seenGeneration;
            });
            header = m_waveHeader.load(std::memory_order_acquire);
        }
        outHeader = header;
        return !m_stopRequested.load(std::memory_order_acquire);
    }

    void WorkerLoop()
    {
        uint32_t seenGeneration = 0u;
        while (!m_stopRequested.load(std::memory_order_acquire))
        {
            uint64_t header = 0u;
            if (!WaitForNextWave(seenGeneration, header))
            {
                return;
            }
            const uint32_t currentGen = UnpackHi(header);
            if (currentGen == seenGeneration)
            {
                continue;
            }
            seenGeneration = currentGen;
            DrainWaveTasks(currentGen, UnpackLo(header));
        }
    }

    bool m_enabled = false;
    std::atomic<bool> m_waveActive{false};
    std::atomic<bool> m_stopRequested{false};
    std::atomic<uint64_t> m_waveHeader{0u};
    std::atomic<uint64_t> m_nextTaskAndGen{0u};
    std::atomic<uint32_t> m_completedTasks{0u};
    uint32_t m_hostGeneration = 0u;

    std::array<Task, kMaxTasks> m_tasks = {};
    std::mutex m_wakeMutex;
    std::condition_variable m_workCv;
    std::vector<std::thread> m_workers;
};

inline EditorParallelPool &GetPool()
{
    static EditorParallelPool pool;
    return pool;
}

} // namespace editor_parallel_detail

inline bool EditorIsParallelEnabled()
{
    return editor_parallel_detail::GetPool().IsEnabled();
}

inline uint32_t EditorGetParallelWorkerCount()
{
    return editor_parallel_detail::GetPool().GetWorkerCount();
}

// Partitions [0, itemCount) into contiguous subranges of at least minGrain items and invokes
// fn(begin, end) across the lazy static worker pool with main-thread participation on task 0.
template <typename Fn>
inline void EditorParallelFor(uint32_t itemCount, uint32_t minGrain, Fn &&fn)
{
    editor_parallel_detail::GetPool().ParallelFor(itemCount, minGrain, std::forward<Fn>(fn));
}
