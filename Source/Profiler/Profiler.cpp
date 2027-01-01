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

// Core of qray::profiler: scope registry, per-thread accumulation, frame merge, reporting window
// and benchmark totals. No renderer or ImGui dependency, so it is unit-tested on its own.

#include <qray/profiler.h>

#include "ProfilerInternal.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

namespace qray::profiler
{
namespace
{

struct ScopeEntry
{
    std::string          name;
    std::string          label;
    QrProfilerGroup      group = QR_PROFILER_GROUP_FRAME;
    QrProfilerScopeFlags flags = 0;
};

struct CounterEntry
{
    std::string            name;
    std::string            label;
    QrProfilerTab          tab = QR_PROFILER_TAB_RAYS_WORLD;
    QrProfilerCounterFlags flags = 0;
    std::atomic<uint64_t>  value { 0 };
    char                   text[QR_PROFILER_TEXT_CAPACITY] = {};
};

struct ThreadAccumulator
{
    std::array<double, QR_PROFILER_MAX_SCOPES>   sum {};
    std::array<double, QR_PROFILER_MAX_SCOPES>   max {};
    std::array<double, QR_PROFILER_MAX_SCOPES>   benchMax {};
    std::array<uint32_t, QR_PROFILER_MAX_SCOPES> calls {};
};

struct State
{
    std::mutex lock; // the profiler lock: merge, window publication, async results, bench snapshot

    QrProfilerConfig config {};
    bool             initialized = false;

    std::array<ScopeEntry, QR_PROFILER_MAX_SCOPES>     scopes;
    std::atomic<uint32_t>                              scopeCount { 0 };
    std::array<CounterEntry, QR_PROFILER_MAX_COUNTERS> counters;
    std::atomic<uint32_t>                              counterCount { 0 };
    std::array<std::atomic<float>, QR_PROFILER_MAX_SCOPES> gauges {};

    std::array<ThreadAccumulator, QR_PROFILER_MAX_THREADS> threads;
    std::atomic<uint32_t>                                  threadCount { 0 };
    std::atomic<uint32_t>                                  generation { 1 };

    std::atomic<bool> capturing { false };
    double            frameStart = 0.0;

    // Reporting window (same semantics as the host window component it replaces).
    bool     windowActive = false;
    bool     frameOpen = false;
    uint32_t pending = 0;
    uint32_t frames = 0;
    uint32_t publications = 0;
    double   windowStart = 0.0;

    std::array<double, QR_PROFILER_MAX_SCOPES> windowSum {};
    std::array<double, QR_PROFILER_MAX_SCOPES> windowMax {};
    std::array<double, QR_CPU_PASS_COUNT>      rendererSum {};
    std::array<float, QR_CPU_PASS_COUNT>       rendererMax {};
    uint32_t                                   rendererSamples = 0;

    QrProfilerReport report {};

    // Benchmark run.
    bool                                       benchActive = false;
    uint32_t                                   benchFrames = 0;
    double                                     benchStart = 0.0;
    double                                     benchStop = 0.0;
    std::array<double, QR_PROFILER_MAX_SCOPES> benchSum {};
    std::array<double, QR_PROFILER_MAX_SCOPES> benchMax {};
    std::array<double, QR_PROFILER_MAX_SCOPES> frameScopes {};
};

State &S()
{
    static State state;
    return state;
}

thread_local ThreadAccumulator *t_accumulator = nullptr;
thread_local uint32_t           t_generation = 0;

float Positive(float value, float fallback)
{
    return value > 0.0f ? value : fallback;
}

QrProfilerConfig NormalizeConfig(const QrProfilerConfig *in)
{
    QrProfilerConfig c {};
    if (in)
        c = *in;
    c.frameWarnMs = Positive(c.frameWarnMs, QR_PROFILER_DEFAULT_FRAME_WARN_MS);
    c.frameCritMs = Positive(c.frameCritMs, QR_PROFILER_DEFAULT_FRAME_CRIT_MS);
    c.passWarnMs = Positive(c.passWarnMs, QR_PROFILER_DEFAULT_PASS_WARN_MS);
    c.passCritMs = Positive(c.passCritMs, QR_PROFILER_DEFAULT_PASS_CRIT_MS);
    return c;
}

ThreadAccumulator *Accumulator()
{
    State         &s = S();
    const uint32_t gen = s.generation.load(std::memory_order_acquire);
    if (t_accumulator && t_generation == gen)
        return t_accumulator;

    const uint32_t index = s.threadCount.fetch_add(1, std::memory_order_acq_rel);
    if (index >= QR_PROFILER_MAX_THREADS)
    {
        s.threadCount.store(QR_PROFILER_MAX_THREADS, std::memory_order_release);
        return nullptr;
    }
    t_accumulator = &s.threads[index];
    t_generation = gen;
    return t_accumulator;
}

void Accumulate(QrProfilerScope scope, double ms)
{
    State &s = S();
    if (scope >= s.scopeCount.load(std::memory_order_acquire) || !(ms >= 0.0))
        return;
    ThreadAccumulator *acc = Accumulator();
    if (!acc)
        return;
    acc->sum[scope] += ms;
    if (ms > acc->max[scope])
        acc->max[scope] = ms;
    if (ms > acc->benchMax[scope])
        acc->benchMax[scope] = ms;
    ++acc->calls[scope];
}

// Caller holds the lock.
void ClearWindowLocked(State &s)
{
    s.windowSum.fill(0.0);
    s.windowMax.fill(0.0);
    s.rendererSum.fill(0.0);
    s.rendererMax.fill(0.0f);
    s.rendererSamples = 0;
}

void ClearThreadsLocked(State &s)
{
    const uint32_t n = std::min(s.threadCount.load(), QR_PROFILER_MAX_THREADS);
    for (uint32_t i = 0; i < n; ++i)
    {
        ThreadAccumulator &t = s.threads[i];
        t.sum.fill(0.0);
        t.max.fill(0.0);
        t.benchMax.fill(0.0);
        t.calls.fill(0u);
    }
}

void RecordRendererLocked(State &s, const QrFrameStats &stats)
{
    ++s.rendererSamples;
    for (uint32_t i = 0; i < QR_CPU_PASS_COUNT; ++i)
    {
        s.rendererSum[i] += stats.cpuPassMs[i];
        s.rendererMax[i] = std::max(s.rendererMax[i], stats.cpuPassMs[i]);
    }
}

void AddScopeLocked(State &s, QrProfilerScope scope, double frameSum, double singleMax)
{
    s.windowSum[scope] += frameSum;
    s.windowMax[scope] = std::max(s.windowMax[scope], singleMax);
    if (s.benchActive)
    {
        s.benchSum[scope] += frameSum;
        s.benchMax[scope] = std::max(s.benchMax[scope], singleMax);
    }
}

QrProfilerScope RegisterScopeLocked(State &s, const QrProfilerScopeInfo &info)
{
    if (!info.name || !info.name[0])
        return QR_PROFILER_INVALID_INDEX;
    const uint32_t count = s.scopeCount.load();
    for (uint32_t i = 0; i < count; ++i)
    {
        if (s.scopes[i].name == info.name)
            return i;
    }
    if (count >= QR_PROFILER_MAX_SCOPES)
        return QR_PROFILER_INVALID_INDEX;
    ScopeEntry &e = s.scopes[count];
    e.name = info.name;
    e.label = (info.label && info.label[0]) ? info.label : info.name;
    e.group = info.group < QR_PROFILER_GROUP_COUNT ? info.group : QR_PROFILER_GROUP_SCENE;
    e.flags = info.flags;
    s.gauges[count].store(0.0f);
    s.scopeCount.store(count + 1, std::memory_order_release);
    return count;
}

void InitLocked(State &s, const QrProfilerConfig *config)
{
    s.config = NormalizeConfig(config);
    if (s.initialized)
        return;
    s.initialized = true;
    const QrProfilerScopeInfo frame { "frame", "frame", QR_PROFILER_GROUP_FRAME,
                                      QR_PROFILER_SCOPE_FRAME_BUDGET_BIT | QR_PROFILER_SCOPE_NO_HOTSPOT_BIT };
    const QrProfilerScopeInfo wait { "wait", "wait", QR_PROFILER_GROUP_FRAME,
                                     QR_PROFILER_SCOPE_NEUTRAL_BIT | QR_PROFILER_SCOPE_NO_HOTSPOT_BIT };
    const QrProfilerScopeInfo draw { "qrDrawFrame", "qrDrawFrame", QR_PROFILER_GROUP_FRAME,
                                     QR_PROFILER_SCOPE_NO_HOTSPOT_BIT };
    RegisterScopeLocked(s, frame);
    RegisterScopeLocked(s, wait);
    RegisterScopeLocked(s, draw);
}

} // namespace

double Now()
{
    using clock = std::chrono::steady_clock;
    static const clock::time_point origin = clock::now();
    return std::chrono::duration<double>(clock::now() - origin).count();
}

QrProfilerConfig Config()
{
    State                      &s = S();
    std::lock_guard<std::mutex> guard(s.lock);
    return s.config;
}

} // namespace qray::profiler

using namespace qray::profiler;

extern "C" {

void qrProfilerInit(const QrProfilerConfig *pConfig)
{
    State                      &s = S();
    std::lock_guard<std::mutex> guard(s.lock);
    InitLocked(s, pConfig);
}

void qrProfilerShutdown(void)
{
    State                      &s = S();
    std::lock_guard<std::mutex> guard(s.lock);
    ClearThreadsLocked(s);
    ClearWindowLocked(s);
    for (auto &e : s.scopes)
        e = ScopeEntry {};
    for (auto &c : s.counters)
    {
        c.name.clear();
        c.label.clear();
        c.value.store(0);
        c.text[0] = 0;
    }
    s.scopeCount.store(0);
    s.counterCount.store(0);
    s.threadCount.store(0);
    s.generation.fetch_add(1, std::memory_order_acq_rel);
    s.capturing.store(false);
    s.windowActive = false;
    s.frameOpen = false;
    s.pending = 0;
    s.frames = 0;
    s.report = QrProfilerReport {};
    s.benchActive = false;
    s.initialized = false;
    OverlayResetInternal();
    RecordResetInternal();
}

void qrProfilerGetConfig(QrProfilerConfig *pOutConfig)
{
    if (pOutConfig)
        *pOutConfig = Config();
}

QrProfilerScope qrProfilerRegisterScope(const QrProfilerScopeInfo *pInfo)
{
    if (!pInfo)
        return QR_PROFILER_INVALID_INDEX;
    State                      &s = S();
    std::lock_guard<std::mutex> guard(s.lock);
    InitLocked(s, nullptr);
    return RegisterScopeLocked(s, *pInfo);
}

QrProfilerScope qrProfilerFindScope(const char *name)
{
    if (!name)
        return QR_PROFILER_INVALID_INDEX;
    State         &s = S();
    const uint32_t count = s.scopeCount.load(std::memory_order_acquire);
    for (uint32_t i = 0; i < count; ++i)
    {
        if (s.scopes[i].name == name)
            return i;
    }
    return QR_PROFILER_INVALID_INDEX;
}

uint32_t qrProfilerGetScopeCount(void)
{
    return S().scopeCount.load(std::memory_order_acquire);
}

QrBool32 qrProfilerGetScopeInfo(QrProfilerScope scope, QrProfilerScopeInfo *pOutInfo)
{
    State &s = S();
    if (scope >= s.scopeCount.load(std::memory_order_acquire) || !pOutInfo)
        return QR_FALSE;
    const ScopeEntry &e = s.scopes[scope];
    pOutInfo->name = e.name.c_str();
    pOutInfo->label = e.label.c_str();
    pOutInfo->group = e.group;
    pOutInfo->flags = e.flags;
    return QR_TRUE;
}

QrProfilerCounter qrProfilerRegisterCounter(const QrProfilerCounterInfo *pInfo)
{
    if (!pInfo || !pInfo->name || !pInfo->name[0])
        return QR_PROFILER_INVALID_INDEX;
    State                      &s = S();
    std::lock_guard<std::mutex> guard(s.lock);
    const uint32_t              count = s.counterCount.load();
    for (uint32_t i = 0; i < count; ++i)
    {
        if (s.counters[i].name == pInfo->name)
            return i;
    }
    if (count >= QR_PROFILER_MAX_COUNTERS)
        return QR_PROFILER_INVALID_INDEX;
    CounterEntry &c = s.counters[count];
    c.name = pInfo->name;
    c.label = (pInfo->label && pInfo->label[0]) ? pInfo->label : pInfo->name;
    c.tab = pInfo->tab < QR_PROFILER_TAB_COUNT ? pInfo->tab : QR_PROFILER_TAB_RAYS_WORLD;
    c.flags = pInfo->flags;
    c.value.store(0);
    c.text[0] = 0;
    s.counterCount.store(count + 1, std::memory_order_release);
    return count;
}

uint32_t qrProfilerGetCounterCount(void)
{
    return S().counterCount.load(std::memory_order_acquire);
}

QrBool32 qrProfilerGetCounterInfo(QrProfilerCounter counter, QrProfilerCounterInfo *pOutInfo)
{
    State &s = S();
    if (counter >= s.counterCount.load(std::memory_order_acquire) || !pOutInfo)
        return QR_FALSE;
    const CounterEntry &c = s.counters[counter];
    pOutInfo->name = c.name.c_str();
    pOutInfo->label = c.label.c_str();
    pOutInfo->tab = c.tab;
    pOutInfo->flags = c.flags;
    return QR_TRUE;
}

void qrProfilerSetCounterValue(QrProfilerCounter counter, uint64_t value)
{
    State &s = S();
    if (counter < s.counterCount.load(std::memory_order_acquire))
        s.counters[counter].value.store(value, std::memory_order_relaxed);
}

void qrProfilerSetCounterText(QrProfilerCounter counter, const char *text)
{
    // Main-thread only (overlay data); see the threading contract in profiler.h.
    State &s = S();
    if (counter >= s.counterCount.load(std::memory_order_acquire))
        return;
    char *dst = s.counters[counter].text;
    std::snprintf(dst, QR_PROFILER_TEXT_CAPACITY, "%s", text ? text : "");
}

uint64_t qrProfilerGetCounterValue(QrProfilerCounter counter)
{
    State &s = S();
    if (counter >= s.counterCount.load(std::memory_order_acquire))
        return 0;
    return s.counters[counter].value.load(std::memory_order_relaxed);
}

void qrProfilerGetCounterText(QrProfilerCounter counter, char *pOut, uint32_t capacity)
{
    if (!pOut || capacity == 0)
        return;
    State &s = S();
    if (counter >= s.counterCount.load(std::memory_order_acquire))
    {
        pOut[0] = 0;
        return;
    }
    std::snprintf(pOut, capacity, "%s", s.counters[counter].text);
}

double qrProfilerNow(void)
{
    return Now();
}

double qrProfilerBegin(void)
{
    return S().capturing.load(std::memory_order_acquire) ? std::max(Now(), 1e-9) : 0.0;
}

void qrProfilerEnd(QrProfilerScope scope, double start)
{
    if (start == 0.0)
        return;
    Accumulate(scope, (Now() - start) * 1000.0);
}

void qrProfilerSample(QrProfilerScope scope, double ms)
{
    Accumulate(scope, ms);
}

void qrProfilerSetGauge(QrProfilerScope scope, float ms)
{
    State &s = S();
    if (scope < s.scopeCount.load(std::memory_order_acquire))
        s.gauges[scope].store(ms, std::memory_order_relaxed);
}

float qrProfilerGetGauge(QrProfilerScope scope)
{
    State &s = S();
    if (scope >= s.scopeCount.load(std::memory_order_acquire))
        return 0.0f;
    return s.gauges[scope].load(std::memory_order_relaxed);
}

void qrProfilerFrameBegin(QrBool32 windowEnabled)
{
    State                      &s = S();
    const double                now = Now();
    std::lock_guard<std::mutex> guard(s.lock);
    InitLocked(s, nullptr);
    const bool enabled = windowEnabled != QR_FALSE;
    if (s.windowActive != enabled)
    {
        ClearWindowLocked(s);
        ClearThreadsLocked(s);
        s.report.valid = QR_FALSE;
        s.frames = 0;
        s.windowStart = now;
        s.windowActive = enabled;
    }
    const bool capture = enabled || s.benchActive;
    s.frameOpen = capture;
    s.capturing.store(capture, std::memory_order_release);
    s.frameStart = now;
    if (capture)
        s.frameScopes.fill(0.0);
}

QrBool32 qrProfilerFrameCaptured(void)
{
    return S().capturing.load(std::memory_order_acquire) ? QR_TRUE : QR_FALSE;
}

void qrProfilerFrameEnd(double *pOutFrameScopeMs, uint32_t capacity)
{
    State &s = S();
    if (!s.capturing.load(std::memory_order_acquire))
    {
        if (pOutFrameScopeMs)
            std::fill(pOutFrameScopeMs, pOutFrameScopeMs + capacity, 0.0);
        return;
    }

    const double                frameMs = (Now() - s.frameStart) * 1000.0;
    std::lock_guard<std::mutex> guard(s.lock);

    const uint32_t scopes = s.scopeCount.load();
    const uint32_t threads = std::min(s.threadCount.load(), QR_PROFILER_MAX_THREADS);
    for (uint32_t scope = 0; scope < scopes; ++scope)
    {
        double frameSum = 0.0;
        double singleMax = 0.0;
        double benchMax = 0.0;
        for (uint32_t t = 0; t < threads; ++t)
        {
            ThreadAccumulator &acc = s.threads[t];
            if (acc.calls[scope] == 0)
                continue;
            frameSum += acc.sum[scope];
            singleMax = std::max(singleMax, acc.max[scope]);
            benchMax = std::max(benchMax, acc.benchMax[scope]);
            acc.sum[scope] = 0.0;
            acc.max[scope] = 0.0;
            acc.benchMax[scope] = 0.0;
            acc.calls[scope] = 0;
        }
        if (scope == QR_PROFILER_SCOPE_FRAME)
        {
            frameSum += frameMs;
            singleMax = std::max(singleMax, frameMs);
        }
        if (frameSum == 0.0 && singleMax == 0.0)
            continue;
        s.windowSum[scope] += frameSum;
        s.windowMax[scope] = std::max(s.windowMax[scope], singleMax);
        s.frameScopes[scope] += frameSum;
        if (s.benchActive)
        {
            s.benchSum[scope] += frameSum;
            s.benchMax[scope] = std::max({ s.benchMax[scope], benchMax, singleMax, s.frameScopes[scope] });
        }
    }

    if (s.frameOpen)
    {
        ++s.frames;
        s.frameOpen = false;
    }
    if (s.benchActive)
        ++s.benchFrames;

    if (pOutFrameScopeMs)
    {
        for (uint32_t i = 0; i < capacity; ++i)
            pOutFrameScopeMs[i] = i < QR_PROFILER_MAX_SCOPES ? s.frameScopes[i] : 0.0;
    }
}

void qrProfilerRecordRenderer(const QrFrameStats *pStats)
{
    if (!pStats)
        return;
    State                      &s = S();
    std::lock_guard<std::mutex> guard(s.lock);
    RecordRendererLocked(s, *pStats);
}

void qrProfilerSubmitAsync(void)
{
    State                      &s = S();
    std::lock_guard<std::mutex> guard(s.lock);
    ++s.pending;
}

void qrProfilerRecordAsync(QrProfilerScope scope, double ms, const QrFrameStats *pStats)
{
    State                      &s = S();
    std::lock_guard<std::mutex> guard(s.lock);
    if (ms >= 0.0 && scope < s.scopeCount.load())
        AddScopeLocked(s, scope, ms, ms);
    if (pStats)
        RecordRendererLocked(s, *pStats);
    if (s.pending > 0)
        --s.pending;
}

QrBool32 qrProfilerTryPublish(float intervalSeconds)
{
    float interval = intervalSeconds;
    if (!(interval >= QR_PROFILER_MIN_WINDOW_SEC && interval <= QR_PROFILER_MAX_WINDOW_SEC))
        interval = std::clamp(interval, QR_PROFILER_MIN_WINDOW_SEC, QR_PROFILER_MAX_WINDOW_SEC);
    if (std::isnan(interval))
        interval = QR_PROFILER_DEFAULT_WINDOW_SEC;

    State                      &s = S();
    const double                now = Now();
    std::lock_guard<std::mutex> guard(s.lock);
    const double                elapsed = now - s.windowStart;
    if (!s.windowActive || s.frameOpen || s.pending != 0 || s.frames == 0 || elapsed < interval)
        return QR_FALSE;

    QrProfilerReport r {};
    r.valid = QR_TRUE;
    r.windowId = ++s.publications;
    r.frames = s.frames;
    r.fps = std::max(0.1f, (float)(s.frames / elapsed));
    r.scopeCount = s.scopeCount.load();
    for (uint32_t i = 0; i < r.scopeCount; ++i)
    {
        r.maxMs[i] = (float)s.windowMax[i];
        r.averageMs[i] = (float)(s.windowSum[i] / s.frames);
    }
    for (uint32_t i = 0; i < QR_CPU_PASS_COUNT; ++i)
    {
        r.rendererAverageMs[i] = s.rendererSamples > 0 ? (float)(s.rendererSum[i] / s.rendererSamples) : 0.0f;
        r.rendererMaxMs[i] = s.rendererMax[i];
    }
    r.rendererSamples = s.rendererSamples;
    s.report = r;

    ClearWindowLocked(s);
    s.frames = 0;
    s.windowStart = now;
    return QR_TRUE;
}

void qrProfilerGetReport(QrProfilerReport *pOutReport)
{
    if (!pOutReport)
        return;
    State                      &s = S();
    std::lock_guard<std::mutex> guard(s.lock);
    *pOutReport = s.report;
}

void qrProfilerBenchBegin(void)
{
    State                      &s = S();
    std::lock_guard<std::mutex> guard(s.lock);
    InitLocked(s, nullptr);
    s.benchActive = true;
    s.benchFrames = 0;
    s.benchStart = Now();
    s.benchStop = 0.0;
    s.benchSum.fill(0.0);
    s.benchMax.fill(0.0);
}

void qrProfilerBenchEnd(void)
{
    State                      &s = S();
    std::lock_guard<std::mutex> guard(s.lock);
    if (!s.benchActive)
        return;
    s.benchActive = false;
    s.benchStop = Now();
}

QrBool32 qrProfilerBenchActive(void)
{
    State                      &s = S();
    std::lock_guard<std::mutex> guard(s.lock);
    return s.benchActive ? QR_TRUE : QR_FALSE;
}

void qrProfilerGetBench(QrProfilerBench *pOutBench)
{
    if (!pOutBench)
        return;
    State                      &s = S();
    std::lock_guard<std::mutex> guard(s.lock);
    pOutBench->active = s.benchActive ? QR_TRUE : QR_FALSE;
    pOutBench->frames = s.benchFrames;
    pOutBench->seconds = (s.benchActive ? Now() : s.benchStop) - s.benchStart;
    for (uint32_t i = 0; i < QR_PROFILER_MAX_SCOPES; ++i)
    {
        pOutBench->sumMs[i] = s.benchSum[i];
        pOutBench->maxMs[i] = s.benchMax[i];
    }
}

const char *qrProfilerTabLabel(QrProfilerTab tab)
{
    static const char *const labels[QR_PROFILER_TAB_COUNT] = {
        "[1] Summary", "[2] CPU Tasks", "[3] CPU RHI", "[4] GPU Light", "[5] GPU Post", "[6] Rays/World",
    };
    return labels[std::min<uint32_t>((uint32_t)tab, QR_PROFILER_TAB_COUNT - 1)];
}

} // extern "C"
