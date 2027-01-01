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

// Overlay sampling state and history series of qray::profiler (no renderer, no ImGui).

#include <qray/profiler.h>

#include "ProfilerInternal.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace qray::profiler
{
namespace
{

struct Series
{
    std::array<float, QR_PROFILER_HISTORY> samples {};
    uint32_t                               count = 0;

    void Reset() { count = 0; }

    void Push(float value)
    {
        if (count < QR_PROFILER_HISTORY)
        {
            samples[count++] = value;
            return;
        }
        std::memmove(samples.data(), samples.data() + 1, sizeof(float) * (QR_PROFILER_HISTORY - 1));
        samples[QR_PROFILER_HISTORY - 1] = value;
    }
};

struct OverlayState
{
    QrProfilerSnapshot snapshot {};
    bool               sampled = false;
    bool               enabled = false;
    double             next = 0.0;

    Series                                         gpuFrame;
    std::array<Series, QR_GPU_PASS_COUNT>          gpuPass;
    std::array<Series, QR_PROFILER_ID8_COUNT>      id8;
    std::array<Series, QR_PROFILER_CP_COUNT>       compose;
    Series                                         cpuFrame;
    Series                                         cpuMain;
    Series                                         cpuWait;
    Series                                         drawMax;
    Series                                         drawAvg;
    std::array<Series, QR_CPU_PASS_COUNT>          rendererCpu;
    std::array<Series, QR_PROFILER_MAX_SCOPES>     scope;
    Series                                         dynBlasMs;

    void ResetSeries()
    {
        gpuFrame.Reset();
        for (auto &s : gpuPass)
            s.Reset();
        for (auto &s : id8)
            s.Reset();
        for (auto &s : compose)
            s.Reset();
        cpuFrame.Reset();
        cpuMain.Reset();
        cpuWait.Reset();
        drawMax.Reset();
        drawAvg.Reset();
        for (auto &s : rendererCpu)
            s.Reset();
        for (auto &s : scope)
            s.Reset();
        dynBlasMs.Reset();
    }
};

OverlayState &O()
{
    static OverlayState state;
    return state;
}

void PushWaterTimings(OverlayState &o, const QrProfilerSnapshot &snap)
{
    if (snap.haveWater && snap.water.valid)
    {
        const QrWaterGpuTimings &w = snap.water;
        o.id8[QR_PROFILER_ID8_WATER_CAUSTICS].Push(w.waterCausticsMs);
        o.id8[QR_PROFILER_ID8_WATER_MURK].Push(w.waterMurkMs);
        o.id8[QR_PROFILER_ID8_LIQUID_WAVES].Push(w.liquidWavesMs);
    }
}

void PushSnapshot(OverlayState &o, const QrProfilerSnapshot &snap)
{
    o.snapshot = snap;
    o.sampled = true;

    if (snap.haveRenderer)
    {
        o.dynBlasMs.Push(snap.renderer.dynamicBlasCreateMs);
        if (snap.renderer.gpuTimingValid)
        {
            o.gpuFrame.Push(snap.renderer.gpuFrameMs);
            for (uint32_t i = 0; i < QR_GPU_PASS_COUNT; ++i)
                o.gpuPass[i].Push(snap.renderer.gpuPassMs[i]);
        }
    }

    if (snap.haveIdTech8 && snap.idTech8.valid)
    {
        const QrIdTech8GpuTimings &t = snap.idTech8;
        o.id8[QR_PROFILER_ID8_DIRECT_RESTIR].Push(t.directRestirMs);
        o.id8[QR_PROFILER_ID8_GRID_BUILD].Push(t.lightGridMs);
        o.id8[QR_PROFILER_ID8_LV_TRACE].Push(t.lightVolumeTraceMs);
        o.id8[QR_PROFILER_ID8_LV_SHADE].Push(t.lightVolumeShadeMs);
        o.id8[QR_PROFILER_ID8_LV_INTEG].Push(t.lightVolumeIntegrateMs);
        o.id8[QR_PROFILER_ID8_FROXELS].Push(t.froxelsMs);
        o.id8[QR_PROFILER_ID8_FG_TRACE].Push(t.finalGatherMs);
        o.id8[QR_PROFILER_ID8_FG_DENOISE].Push(t.giDenoiseMs);
        o.id8[QR_PROFILER_ID8_FG_UPSCALE].Push(t.giUpscaleMs);
        o.id8[QR_PROFILER_ID8_IND_SPEC].Push(t.indSpecHiZMs + t.indSpecTraceMs + t.indSpecUpscaleMs);
        o.id8[QR_PROFILER_ID8_SSDO].Push(t.ssdoTraceMs + t.ssdoDenoiseMs);
        o.id8[QR_PROFILER_ID8_GI_COMPOSE].Push(t.streamlinedComposeMs);
    }

    PushWaterTimings(o, snap);

    if (snap.haveComposePost && snap.composePost.valid)
    {
        const QrComposePostGpuTimings &cp = snap.composePost;
        o.compose[QR_PROFILER_CP_TEMPORAL].Push(cp.composeTemporalMs);
        o.compose[QR_PROFILER_CP_ATROUS].Push(cp.composeAtrousMs);
        o.compose[QR_PROFILER_CP_OVERLAY].Push(cp.composeOverlayMs);
        o.compose[QR_PROFILER_CP_OPTICAL].Push(cp.composeOpticalMs);
        o.compose[QR_PROFILER_CP_POST_FINISH].Push(cp.postFinishMs);
        o.compose[QR_PROFILER_CP_POST_COPY].Push(cp.postCopyMs);
    }

    const uint32_t scopes = qrProfilerGetScopeCount();
    if (snap.haveReport)
    {
        const QrProfilerReport &r = snap.report;
        const float frame = r.maxMs[QR_PROFILER_SCOPE_FRAME];
        const float wait = r.maxMs[QR_PROFILER_SCOPE_WAIT];
        o.cpuFrame.Push(frame);
        o.cpuMain.Push(frame - wait);
        o.cpuWait.Push(wait);
        o.drawMax.Push(r.maxMs[QR_PROFILER_SCOPE_DRAWFRAME]);
        o.drawAvg.Push(r.averageMs[QR_PROFILER_SCOPE_DRAWFRAME]);
        if (r.rendererSamples > 0)
        {
            for (uint32_t i = 0; i < QR_CPU_PASS_COUNT; ++i)
                o.rendererCpu[i].Push(r.rendererMaxMs[i]);
        }
    }

    // Accumulated scopes follow the report; gauges are sampled every time, like the host loop
    // totals they replace.
    for (uint32_t i = 0; i < scopes && i < QR_PROFILER_MAX_SCOPES; ++i)
    {
        QrProfilerScopeInfo info {};
        qrProfilerGetScopeInfo(i, &info);
        if (info.flags & QR_PROFILER_SCOPE_GAUGE_BIT)
            o.scope[i].Push(snap.gaugeMs[i]);
        else if (snap.haveReport)
            o.scope[i].Push(snap.report.maxMs[i]);
    }
}

} // namespace

void OverlayResetInternal()
{
    OverlayState &o = O();
    o.snapshot = QrProfilerSnapshot {};
    o.sampled = false;
    o.enabled = false;
    o.next = 0.0;
    o.ResetSeries();
}

} // namespace qray::profiler

using namespace qray::profiler;

extern "C" {

void qrProfilerCaptureSnapshot(QrInstance instance, QrProfilerSnapshot *pOutSnapshot)
{
    if (!pOutSnapshot)
        return;
    *pOutSnapshot = QrProfilerSnapshot {};
    if (instance)
    {
        pOutSnapshot->haveRenderer = qrGetFrameStatsEx(instance, &pOutSnapshot->renderer) == QR_SUCCESS;
        pOutSnapshot->haveIdTech8 = qrGetIdTech8GpuTimings(instance, &pOutSnapshot->idTech8) == QR_SUCCESS;
        pOutSnapshot->haveComposePost = qrGetComposePostGpuTimings(instance, &pOutSnapshot->composePost) == QR_SUCCESS;
        pOutSnapshot->haveWater = qrGetWaterGpuTimings(instance, &pOutSnapshot->water) == QR_SUCCESS;
    }
    qrProfilerGetReport(&pOutSnapshot->report);
    pOutSnapshot->haveReport = pOutSnapshot->report.valid;
    const uint32_t scopes = qrProfilerGetScopeCount();
    for (uint32_t i = 0; i < scopes && i < QR_PROFILER_MAX_SCOPES; ++i)
        pOutSnapshot->gaugeMs[i] = qrProfilerGetGauge(i);
}

QrBool32 qrProfilerOverlayUpdate(QrInstance instance, QrBool32 enabled, float intervalSeconds)
{
    OverlayState &o = O();
    const bool    on = enabled != QR_FALSE;
    if (on != o.enabled)
    {
        o.enabled = on;
        o.sampled = false;
        o.ResetSeries();
    }
    if (!on)
        return QR_FALSE;

    float interval = intervalSeconds;
    if (!(interval >= QR_PROFILER_MIN_WINDOW_SEC && interval <= QR_PROFILER_MAX_WINDOW_SEC))
        interval = QR_PROFILER_DEFAULT_WINDOW_SEC;

    const double now = Now();
    if (o.sampled && now < o.next)
        return QR_FALSE;

    QrProfilerSnapshot snap;
    qrProfilerCaptureSnapshot(instance, &snap);
    PushSnapshot(o, snap);
    o.next = now + interval;
    return QR_TRUE;
}

void qrProfilerOverlayPushSnapshot(const QrProfilerSnapshot *pSnapshot)
{
    if (pSnapshot)
        PushSnapshot(O(), *pSnapshot);
}

void qrProfilerOverlayReset(void)
{
    OverlayResetInternal();
}

const QrProfilerSnapshot *qrProfilerOverlaySnapshot(void)
{
    const OverlayState &o = O();
    return o.sampled ? &o.snapshot : nullptr;
}

namespace
{

const Series *FindIndexedSeries(const OverlayState &o, QrProfilerSeriesKind kind, uint32_t index)
{
    switch (kind)
    {
    case QR_PROFILER_SERIES_GPU_PASS: return index < QR_GPU_PASS_COUNT ? &o.gpuPass[index] : nullptr;
    case QR_PROFILER_SERIES_ID8: return index < QR_PROFILER_ID8_COUNT ? &o.id8[index] : nullptr;
    case QR_PROFILER_SERIES_COMPOSE_POST: return index < QR_PROFILER_CP_COUNT ? &o.compose[index] : nullptr;
    case QR_PROFILER_SERIES_RENDERER_CPU: return index < QR_CPU_PASS_COUNT ? &o.rendererCpu[index] : nullptr;
    case QR_PROFILER_SERIES_SCOPE: return index < QR_PROFILER_MAX_SCOPES ? &o.scope[index] : nullptr;
    default: return nullptr;
    }
}

const Series *FindScalarSeries(const OverlayState &o, QrProfilerSeriesKind kind)
{
    switch (kind)
    {
    case QR_PROFILER_SERIES_GPU_FRAME: return &o.gpuFrame;
    case QR_PROFILER_SERIES_CPU_FRAME: return &o.cpuFrame;
    case QR_PROFILER_SERIES_CPU_MAIN: return &o.cpuMain;
    case QR_PROFILER_SERIES_CPU_WAIT: return &o.cpuWait;
    case QR_PROFILER_SERIES_DRAW_MAX: return &o.drawMax;
    case QR_PROFILER_SERIES_DRAW_AVG: return &o.drawAvg;
    case QR_PROFILER_SERIES_DYN_BLAS_MS: return &o.dynBlasMs;
    default: return nullptr;
    }
}

} // namespace

uint32_t qrProfilerOverlaySeries(QrProfilerSeriesKind kind, uint32_t index, const float **ppOutSamples)
{
    const OverlayState &o = O();
    const Series       *s = FindIndexedSeries(o, kind, index);
    if (!s)
        s = FindScalarSeries(o, kind);
    if (ppOutSamples)
        *ppOutSamples = s ? s->samples.data() : nullptr;
    return s ? s->count : 0u;
}

} // extern "C"
