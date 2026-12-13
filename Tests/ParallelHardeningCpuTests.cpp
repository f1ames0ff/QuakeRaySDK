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

#include "DeferredLightUploads.h"
#include "FlatUidTable.h"
#include "RhiCommandRecorder.h"
#include "UserFunction.h"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace
{

class StartGate
{
public:
    explicit StartGate(uint32_t count) : m_remaining(count) {}

    void ArriveAndWait()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        if (--m_remaining == 0u)
        {
            m_ready = true;
            m_cv.notify_all();
        }
        else
        {
            m_cv.wait(lock, [this]() { return m_ready; });
        }
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_cv;
    uint32_t m_remaining = 0u;
    bool m_ready = false;
};

void BusyWaitMicros(uint32_t micros)
{
    if (micros == 0u)
    {
        return;
    }
    const auto start = std::chrono::steady_clock::now();
    const auto target = start + std::chrono::microseconds(micros);
    while (std::chrono::steady_clock::now() < target)
    {
    }
}

struct PrintRaceState
{
    std::atomic<int> activeInside{ 0 };
    std::atomic<uint32_t> overlapCount{ 0u };
    uint64_t unsynchronizedCounter = 0u;
    std::string lastMsg;
};

void QRCONV AdversarialPrintCallback(const char *pMessage, void *pUserData)
{
    auto *state = static_cast<PrintRaceState *>(pUserData);
    const int prev = state->activeInside.fetch_add(1, std::memory_order_acq_rel);
    if (prev > 0)
    {
        state->overlapCount.fetch_add(1u, std::memory_order_relaxed);
    }

    BusyWaitMicros(2u);
    state->unsynchronizedCounter++;
    state->lastMsg = (pMessage != nullptr) ? pMessage : "";

    state->activeInside.fetch_sub(1, std::memory_order_acq_rel);
}

bool CaseUserPrintRace()
{
    constexpr uint32_t kThreads = 8u;
    constexpr uint32_t kCallsPerThread = 2000u;
    constexpr uint64_t kExpectedCalls = uint64_t(kThreads) * kCallsPerThread;

    PrintRaceState state;
    qray::UserPrint userPrint(&AdversarialPrintCallback, &state);
    StartGate gate(kThreads);

    std::vector<std::thread> workers;
    workers.reserve(kThreads);
    for (uint32_t t = 0u; t < kThreads; ++t)
    {
        workers.emplace_back([&, t]() {
            const std::string msg = "stress warning from worker " + std::to_string(t);
            gate.ArriveAndWait();
            for (uint32_t i = 0u; i < kCallsPerThread; ++i)
            {
                userPrint.Print(msg.c_str());
            }
        });
    }
    for (std::thread &w : workers)
    {
        w.join();
    }

    const uint32_t overlaps = state.overlapCount.load(std::memory_order_acquire);
    const uint64_t count = state.unsynchronizedCounter;
    if (overlaps != 0u || count != kExpectedCalls)
    {
        std::fprintf(stderr,
                     "FAIL [user_print_race]: concurrent overlaps=%u unsyncCount=%llu (expected %llu)\n",
                     overlaps,
                     static_cast<unsigned long long>(count),
                     static_cast<unsigned long long>(kExpectedCalls));
        return false;
    }

    std::printf("PASS [user_print_race]: 0 overlaps across %llu concurrent prints\n",
                static_cast<unsigned long long>(kExpectedCalls));
    return true;
}

bool VerifyFlatUidTableSaturation()
{
    constexpr uint32_t kCapacity = 32768u;
    constexpr uint32_t kMaxInsertable = kCapacity - 1u;

    qray::FlatUidTable<kCapacity> table;
    for (uint32_t gen = 1u; gen <= 3u; ++gen)
    {
        if (table.Generation() != gen)
        {
            std::fprintf(stderr, "FAIL [flat_uid_saturation]: expected generation %u, got %u\n",
                         gen, table.Generation());
            return false;
        }
        for (uint32_t i = 0u; i < kMaxInsertable; ++i)
        {
            const uint64_t key = (uint64_t(gen) << 40u) | (uint64_t(i + 1u) * 2654435761ull);
            bool insertedNew = false;
            if (!table.TryInsertOrAssign(key, i, &insertedNew) || !insertedNew)
            {
                std::fprintf(stderr, "FAIL [flat_uid_saturation]: gen=%u failed at item %u\n", gen, i);
                return false;
            }
        }
        if (table.Size() != kMaxInsertable)
        {
            std::fprintf(stderr, "FAIL [flat_uid_saturation]: size=%u expected=%u\n",
                         table.Size(), kMaxInsertable);
            return false;
        }

        const uint64_t updateKey = (uint64_t(gen) << 40u) | 2654435761ull;
        bool updatedNew = true;
        if (!table.TryInsertOrAssign(updateKey, 777u, &updatedNew) || updatedNew)
        {
            std::fprintf(stderr, "FAIL [flat_uid_saturation]: overwrite on full table failed\n");
            return false;
        }

        const uint64_t overflowKey = (uint64_t(gen) << 40u) | 0xCAFEBABE0001ull;
        bool overflowNew = true;
        if (table.TryInsertOrAssign(overflowKey, 1u, &overflowNew) || overflowNew)
        {
            std::fprintf(stderr, "FAIL [flat_uid_saturation]: overflow key should have returned false\n");
            return false;
        }

        table.ResetForNextGeneration();
    }
    return true;
}

bool RunDeferredLightRound(qray::DeferredLightUploadQueue &queue, uint32_t round)
{
    constexpr uint32_t kThreads = 8u;
    constexpr uint32_t kSphericalPerThread = 512u;
    constexpr uint32_t kSpotPerThread = 256u;
    constexpr uint32_t kLightsPerThread = kSphericalPerThread + kSpotPerThread;

    StartGate gate(kThreads);
    std::atomic<uint32_t> pushFailures{ 0u };
    std::vector<std::thread> workers;
    workers.reserve(kThreads);

    for (uint32_t t = 0u; t < kThreads; ++t)
    {
        workers.emplace_back([&, t]() {
            gate.ArriveAndWait();
            const uint32_t slot = (t + round) % kThreads;
            queue.BeginSlot(slot);
            for (uint32_t i = 0u; i < kSphericalPerThread; ++i)
            {
                QrSphericalLightUploadInfo sph = {};
                sph.uniqueID = (uint64_t(round) << 48u) | (uint64_t(slot) << 32u) | i;
                sph.color = { { 1.0f, 2.0f, 3.0f } };
                sph.position = { { float(i), float(slot), 1.0f } };
                sph.radius = 0.5f;
                if (!queue.TryDefer(round & 1u, qray::DeferredLightKind::Spherical, &sph, sizeof(sph), 0u))
                {
                    pushFailures.fetch_add(1u, std::memory_order_relaxed);
                }
            }
            for (uint32_t i = 0u; i < kSpotPerThread; ++i)
            {
                QrSpotLightUploadInfo spot = {};
                spot.uniqueID = (uint64_t(round) << 48u) | (uint64_t(slot) << 32u) | (kSphericalPerThread + i);
                spot.color = { { 4.0f, 5.0f, 6.0f } };
                spot.position = { { float(i), float(slot), 2.0f } };
                spot.direction = { { 0.0f, 0.0f, -1.0f } };
                spot.radius = 0.25f;
                spot.angleInner = 0.2f;
                spot.angleOuter = 0.6f;
                if (!queue.TryDefer(round & 1u, qray::DeferredLightKind::Spot, &spot, sizeof(spot), 0u))
                {
                    pushFailures.fetch_add(1u, std::memory_order_relaxed);
                }
            }
            queue.EndSlot();
        });
    }
    for (std::thread &w : workers)
    {
        w.join();
    }

    if (pushFailures.load() != 0u || queue.GetDroppedCount() != 0u)
    {
        std::fprintf(stderr, "FAIL [flat_uid_saturation]: deferred pushFailures=%u dropped=%u\n",
                     pushFailures.load(), queue.GetDroppedCount());
        return false;
    }

    uint32_t flushedCount = 0u;
    std::array<uint32_t, kThreads> perSlotCount = {};
    queue.Flush([&](const qray::DeferredLightEntry &entry) {
        const uint64_t uid = (entry.kind == qray::DeferredLightKind::Spherical)
            ? entry.payload.sph.uniqueID
            : entry.payload.spot.uniqueID;
        const uint32_t slot = uint32_t((uid >> 32u) & 0xFFFFu);
        if (slot < kThreads)
        {
            perSlotCount[slot]++;
        }
        flushedCount++;
    });

    if (flushedCount != kThreads * kLightsPerThread)
    {
        std::fprintf(stderr, "FAIL [flat_uid_saturation]: round=%u flushed=%u expected=%u\n",
                     round, flushedCount, kThreads * kLightsPerThread);
        return false;
    }
    for (uint32_t s = 0u; s < kThreads; ++s)
    {
        if (perSlotCount[s] != kLightsPerThread)
        {
            std::fprintf(stderr, "FAIL [flat_uid_saturation]: round=%u slot=%u count=%u\n",
                         round, s, perSlotCount[s]);
            return false;
        }
    }
    return true;
}

bool CaseFlatUidSaturation()
{
    if (!VerifyFlatUidTableSaturation())
    {
        return false;
    }

    qray::DeferredLightUploadQueue queue;
    for (uint32_t round = 0u; round < 20u; ++round)
    {
        if (!RunDeferredLightRound(queue, round))
        {
            return false;
        }
    }

    std::printf("PASS [flat_uid_saturation]: FlatUidTable<32768> boundary + 20 deferred light rounds\n");
    return true;
}

struct HammerTaskCtx
{
    uint32_t lane = 0u;
    uint32_t wave = 0u;
    uint64_t *pResult = nullptr;
    std::atomic<uint32_t> *pMask = nullptr;
};

void ExecuteHammerTask(void *p)
{
    const auto *ctx = static_cast<const HammerTaskCtx *>(p);
    if ((ctx->wave % 50u) == 0u && ((ctx->wave + ctx->lane) % 3u) == 0u)
    {
        BusyWaitMicros(4u);
    }
    *ctx->pResult = (uint64_t(ctx->wave) << 8u) | uint64_t(ctx->lane + 1u);
    ctx->pMask->fetch_or(1u << ctx->lane, std::memory_order_acq_rel);
}

bool HammerRecorderConfig(uint32_t requestedWorkers)
{
    constexpr uint32_t kWaves = 10000u;
    qray::rhi::RhiCommandRecorder recorder(requestedWorkers);
    recorder.SetEnabled(true);

    std::array<uint64_t, qray::rhi::RhiCommandRecorder::kMaxTasks> results = {};
    std::array<HammerTaskCtx, qray::rhi::RhiCommandRecorder::kMaxTasks> ctxs = {};
    std::array<qray::rhi::RhiCommandRecorder::Task, qray::rhi::RhiCommandRecorder::kMaxTasks> tasks = {};
    std::atomic<uint32_t> doneMask{ 0u };

    for (uint32_t wave = 1u; wave <= kWaves; ++wave)
    {
        const bool enabled = (wave % 64u) != 13u && (wave % 64u) != 14u;
        recorder.SetEnabled(enabled);
        const uint32_t taskCount = 1u + ((wave - 1u) % qray::rhi::RhiCommandRecorder::kMaxTasks);
        doneMask.store(0u, std::memory_order_relaxed);
        for (uint32_t lane = 0u; lane < taskCount; ++lane)
        {
            results[lane] = 0u;
            ctxs[lane] = { lane, wave, &results[lane], &doneMask };
            tasks[lane].fn = &ExecuteHammerTask;
            tasks[lane].userData = &ctxs[lane];
        }

        recorder.Dispatch(tasks.data(), taskCount);

        const uint32_t expectedMask = (1u << taskCount) - 1u;
        const uint32_t actualMask = doneMask.load(std::memory_order_acquire);
        if (actualMask != expectedMask)
        {
            std::fprintf(stderr, "FAIL [command_recorder_hammer]: workers=%u wave=%u mask=0x%x expected=0x%x\n",
                         requestedWorkers, wave, actualMask, expectedMask);
            return false;
        }
        for (uint32_t lane = 0u; lane < taskCount; ++lane)
        {
            const uint64_t expectedVal = (uint64_t(wave) << 8u) | uint64_t(lane + 1u);
            if (results[lane] != expectedVal)
            {
                std::fprintf(stderr, "FAIL [command_recorder_hammer]: workers=%u wave=%u lane=%u mismatch\n",
                             requestedWorkers, wave, lane);
                return false;
            }
        }
    }

    recorder.Shutdown();
    return true;
}

bool PushMixedLightSample(qray::DeferredLightUploadQueue &queue, uint32_t frameIdx, uint32_t kindIdx, uint64_t uid)
{
    switch (kindIdx % 5u)
    {
        case 0u:
        {
            QrSphericalLightUploadInfo sph = {};
            sph.uniqueID = uid;
            sph.color = { { 1.0f, 2.0f, 3.0f } };
            sph.radius = 0.25f;
            return queue.TryDefer(frameIdx, qray::DeferredLightKind::Spherical, &sph, sizeof(sph), 0u);
        }
        case 1u:
        {
            QrSpotLightUploadInfo spot = {};
            spot.uniqueID = uid;
            spot.color = { { 2.0f, 3.0f, 4.0f } };
            spot.direction = { { 0.0f, 0.0f, -1.0f } };
            spot.angleOuter = 0.6f;
            return queue.TryDefer(frameIdx, qray::DeferredLightKind::Spot, &spot, sizeof(spot), 0u);
        }
        case 2u:
        {
            QrPolygonalLightUploadInfo poly = {};
            poly.uniqueID = uid;
            poly.color = { { 3.0f, 2.0f, 1.0f } };
            return queue.TryDefer(frameIdx, qray::DeferredLightKind::Polygonal, &poly, sizeof(poly), 0u);
        }
        case 3u:
        {
            QrTexturedAreaLightUploadInfo area = {};
            area.uniqueID = uid;
            area.color = { { 4.0f, 4.0f, 4.0f } };
            area.numVerts = 3;
            return queue.TryDefer(frameIdx, qray::DeferredLightKind::TexturedArea, &area, sizeof(area), 7u);
        }
        default:
        {
            QrDirectionalLightUploadInfo dir = {};
            dir.uniqueID = uid;
            dir.color = { { 5.0f, 5.0f, 5.0f } };
            dir.direction = { { 0.0f, 0.0f, -1.0f } };
            return queue.TryDefer(frameIdx, qray::DeferredLightKind::Directional, &dir, sizeof(dir), 0u);
        }
    }
}

bool VerifyDeferred64SlotOverflow()
{
    qray::DeferredLightUploadQueue queue;
    constexpr uint32_t kSlotCap = qray::DeferredLightUploadQueue::kSlotCapacity;
    constexpr uint32_t kExtraPerSlot = 64u;
    constexpr uint32_t kThreads = 8u;
    constexpr uint32_t kSlotsPerThread = qray::DeferredLightUploadQueue::kSlotCount / kThreads;

    StartGate gate(kThreads);
    std::atomic<uint32_t> apiErrors{ 0u };
    std::vector<std::thread> workers;
    workers.reserve(kThreads);
    for (uint32_t t = 0u; t < kThreads; ++t)
    {
        workers.emplace_back([&, t]() {
            gate.ArriveAndWait();
            for (uint32_t s = 0u; s < kSlotsPerThread; ++s)
            {
                const uint32_t slot = t * kSlotsPerThread + s;
                const uint32_t count = (slot < 4u) ? (kSlotCap + kExtraPerSlot) : 16u;
                queue.BeginSlot(slot);
                for (uint32_t i = 0u; i < count; ++i)
                {
                    const uint64_t dupUid = (uint64_t(slot) << 16u) | uint64_t(i & 7u);
                    if (!PushMixedLightSample(queue, i & 1u, i + slot, dupUid))
                    {
                        apiErrors.fetch_add(1u, std::memory_order_relaxed);
                    }
                }
                queue.EndSlot();
            }
        });
    }
    for (std::thread &w : workers)
    {
        w.join();
    }

    const uint32_t expectedDropped = 4u * kExtraPerSlot;
    const uint32_t expectedFlushed = 4u * kSlotCap + (qray::DeferredLightUploadQueue::kSlotCount - 4u) * 16u;
    uint32_t flushed = 0u;
    queue.Flush([&](const qray::DeferredLightEntry &entry) {
        if (entry.kind == qray::DeferredLightKind::TexturedArea && entry.textureIndex != 7u)
        {
            apiErrors.fetch_add(1u, std::memory_order_relaxed);
        }
        flushed++;
    });
    if (apiErrors.load() != 0u || queue.GetDroppedCount() != expectedDropped || flushed != expectedFlushed)
    {
        std::fprintf(stderr,
                     "FAIL [deferred_64slot_overflow]: errors=%u dropped=%u (exp %u) flushed=%u (exp %u)\n",
                     apiErrors.load(), queue.GetDroppedCount(), expectedDropped, flushed, expectedFlushed);
        return false;
    }
    queue.ClearAll();
    return true;
}

bool VerifyDeferredMultiFrameStorm()
{
    qray::DeferredLightUploadQueue queue;
    constexpr uint32_t kRounds = 500u;
    constexpr uint32_t kThreads = 8u;
    constexpr uint32_t kItemsPerThread = 24u;
    for (uint32_t round = 0u; round < kRounds; ++round)
    {
        StartGate gate(kThreads);
        std::atomic<uint32_t> failures{ 0u };
        std::vector<std::thread> workers;
        workers.reserve(kThreads);
        for (uint32_t t = 0u; t < kThreads; ++t)
        {
            workers.emplace_back([&, t]() {
                gate.ArriveAndWait();
                const uint32_t slot = (t * 7u + round) % qray::DeferredLightUploadQueue::kSlotCount;
                queue.BeginSlot(slot);
                for (uint32_t i = 0u; i < kItemsPerThread; ++i)
                {
                    const uint64_t dupUid = (uint64_t(round) << 24u) | uint64_t(i % 6u);
                    if (!PushMixedLightSample(queue, round & 1u, t + i, dupUid))
                    {
                        failures.fetch_add(1u, std::memory_order_relaxed);
                    }
                }
                queue.EndSlot();
            });
        }
        for (std::thread &w : workers)
        {
            w.join();
        }
        uint32_t flushed = 0u;
        queue.Flush([&](const qray::DeferredLightEntry &) { flushed++; });
        if (failures.load() != 0u || flushed != kThreads * kItemsPerThread)
        {
            std::fprintf(stderr, "FAIL [deferred_64slot_overflow]: round=%u failures=%u flushed=%u\n",
                         round, failures.load(), flushed);
            return false;
        }
    }
    return true;
}

bool CaseDeferred64SlotOverflow()
{
    if (!VerifyDeferred64SlotOverflow() || !VerifyDeferredMultiFrameStorm())
    {
        return false;
    }
    std::printf("PASS [deferred_64slot_overflow]: 64-slot capacity overflow + 500 mixed duplicate rounds\n");
    return true;
}

bool CaseCommandRecorderHammer()
{
    constexpr std::array<uint32_t, 6> kWorkerCounts = { 1u, 2u, 3u, 4u, 8u, 16u };
    for (uint32_t workers : kWorkerCounts)
    {
        if (!HammerRecorderConfig(workers))
        {
            return false;
        }
    }
    std::printf("PASS [command_recorder_hammer]: 6 worker configs x 10000 skewed waves\n");
    return true;
}

bool RunSelectedHardeningCases(const std::string &selected, int &ranCount)
{
    struct CaseEntry
    {
        const char *name;
        bool (*fn)();
    };
    const std::array<CaseEntry, 4> kCases = {{
        { "user_print_race", CaseUserPrintRace },
        { "flat_uid_saturation", CaseFlatUidSaturation },
        { "command_recorder_hammer", CaseCommandRecorderHammer },
        { "deferred_64slot_overflow", CaseDeferred64SlotOverflow },
    }};

    const bool runAll = (selected == "all");
    bool allPassed = true;
    ranCount = 0;
    for (const CaseEntry &entry : kCases)
    {
        if (runAll || selected == entry.name)
        {
            ranCount++;
            allPassed = entry.fn() && allPassed;
        }
    }
    return allPassed;
}

} // namespace

int main(int argc, char **argv)
{
    std::string selected = "all";
    for (int i = 1; i + 1 < argc; ++i)
    {
        if (std::strcmp(argv[i], "--case") == 0)
        {
            selected = argv[i + 1];
        }
    }

    int ranCount = 0;
    const bool allPassed = RunSelectedHardeningCases(selected, ranCount);
    if (ranCount == 0)
    {
        std::fprintf(stderr,
                     "Unknown --case '%s' (expected all|user_print_race|flat_uid_saturation|command_recorder_hammer|deferred_64slot_overflow)\n",
                     selected.c_str());
        return 2;
    }

    std::printf("SUMMARY: %s (%d case(s) ran)\n", allPassed ? "PASS" : "FAIL", ranCount);
    return allPassed ? 0 : 1;
}
