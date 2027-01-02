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

// Canonical CSV formatters and built-in atomic file recorder for qray::profiler.

#include <qray/profiler.h>

#include "ProfilerInternal.h"

#include <cstdio>
#include <ctime>
#include <mutex>
#include <string>
#include <vector>

namespace qray::profiler
{
namespace
{

struct BufferWriter
{
    char    *out = nullptr;
    uint32_t cap = 0;
    uint32_t len = 0;
    bool     first = true;

    void PutChar(char c)
    {
        if (out && len + 1 < cap)
            out[len] = c;
        ++len;
    }

    void Append(const char *s)
    {
        if (!s)
            return;
        for (; *s; ++s)
            PutChar(*s);
    }

    template <typename... Args>
    void Printf(const char *fmt, Args... args)
    {
        char      tmp[256];
        const int needed = std::snprintf(tmp, sizeof(tmp), fmt, args...);
        if (needed <= 0)
            return;
        if ((size_t)needed < sizeof(tmp))
        {
            Append(tmp);
            return;
        }
        std::string big((size_t)needed + 1u, '\0');
        std::snprintf(big.data(), big.size(), fmt, args...);
        Append(big.c_str());
    }

    void Field()
    {
        if (!first)
            PutChar(',');
        first = false;
    }

    uint32_t Finish() const
    {
        if (out && cap > 0)
            out[len < cap ? len : cap - 1] = '\0';
        return len;
    }
};

bool IsGaugeScope(uint32_t scope)
{
    QrProfilerScopeInfo info {};
    return qrProfilerGetScopeInfo(scope, &info) && (info.flags & QR_PROFILER_SCOPE_GAUGE_BIT) != 0;
}

bool FormatScopeColName(uint32_t scope, char *buf, uint32_t cap)
{
    QrProfilerScopeInfo info {};
    if (!qrProfilerGetScopeInfo(scope, &info) || !info.name)
        return false;
    qrProfilerFormatColumnName(info.name, buf, cap);
    return true;
}

void FormatTimestamp(char *buf, size_t cap)
{
    const std::time_t now = std::time(nullptr);
    std::tm           local {};
#if defined(_WIN32)
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    if (std::strftime(buf, cap, "%Y%m%d-%H%M%S", &local) == 0)
        std::snprintf(buf, cap, "unknown");
}

struct RecordState
{
    std::mutex               lock;
    bool                     active = false;
    std::string              path;
    std::string              stamp;
    float                    interval = QR_PROFILER_DEFAULT_WINDOW_SEC;
    double                   startSec = 0.0;
    double                   firstSampleSec = 0.0;
    double                   lastSampleSec = 0.0;
    std::vector<std::string> rows;
};

RecordState &R()
{
    static RecordState state;
    return state;
}

void EmptyFields(BufferWriter &w, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i)
        w.Field();
}

void WriteStatsGpuSection(BufferWriter &w, const QrProfilerSnapshot *pSnap)
{
    const bool          haveR = pSnap && pSnap->haveRenderer;
    const bool          haveRep = pSnap && pSnap->haveReport;
    const QrFrameStats *gpu = haveR ? &pSnap->renderer : nullptr;

    w.Field();
    if (haveR)
        w.Printf("%.1f", gpu->fpsX10 / 10.0f);
    else if (haveRep)
        w.Printf("%.1f", pSnap->report.fps);

    if (!haveR || !gpu->gpuTimingValid)
    {
        EmptyFields(w, 1u + QR_GPU_PASS_COUNT);
        return;
    }
    w.Field();
    w.Printf("%.2f", gpu->gpuFrameMs);
    for (uint32_t i = 0; i < QR_GPU_PASS_COUNT; ++i)
    {
        w.Field();
        w.Printf("%.2f", gpu->gpuPassMs[i]);
    }
}

void WriteStatsDrawPasses(BufferWriter &w, const QrProfilerReport *rep)
{
    w.Field();
    if (rep) w.Printf("%.3f", rep->averageMs[QR_PROFILER_SCOPE_DRAWFRAME]);
    const bool haveSamples = rep && rep->rendererSamples > 0;
    for (uint32_t i = 0; i < QR_CPU_PASS_COUNT; ++i)
    {
        w.Field();
        if (haveSamples) w.Printf("%.3f", rep->rendererAverageMs[i]);
        w.Field();
        if (haveSamples) w.Printf("%.3f", rep->rendererMaxMs[i]);
    }
}

void WriteStatsCpuSection(BufferWriter &w, const QrProfilerSnapshot *pSnap)
{
    const bool              haveRep = pSnap && pSnap->haveReport;
    const QrProfilerReport *rep = haveRep ? &pSnap->report : nullptr;

    if (rep)
    {
        w.Field();
        w.Printf("%.2f", rep->maxMs[QR_PROFILER_SCOPE_FRAME]);
        w.Field();
        w.Printf("%.2f", rep->maxMs[QR_PROFILER_SCOPE_FRAME] - rep->maxMs[QR_PROFILER_SCOPE_WAIT]);
        w.Field();
        w.Printf("%.2f", rep->maxMs[QR_PROFILER_SCOPE_WAIT]);
    }
    else
    {
        EmptyFields(w, 3u);
    }

    const uint32_t scopes = qrProfilerGetScopeCount();
    for (uint32_t i = 0; i < scopes; ++i)
    {
        if (i == QR_PROFILER_SCOPE_FRAME || i == QR_PROFILER_SCOPE_WAIT || IsGaugeScope(i))
            continue;
        w.Field();
        if (rep && i < rep->scopeCount)
            w.Printf("%.2f", rep->maxMs[i]);
    }

    WriteStatsDrawPasses(w, rep);
}

void WriteStatsRayCounters(BufferWriter &w, const QrProfilerSnapshot *pSnap)
{
    if (!pSnap || !pSnap->haveRenderer)
    {
        EmptyFields(w, 14u);
        return;
    }
    const QrFrameStats &gpu = pSnap->renderer;
    const uint32_t      other = gpu.apiCalls - gpu.apiCallsGeometry - gpu.apiCallsRasterized - gpu.apiCallsLights;
    w.Field();
    w.Printf("%u", gpu.raysTotal);
    for (uint32_t idx = 0; idx <= 4; ++idx)
    {
        w.Field();
        w.Printf("%u", gpu.raysPerCategory[idx]);
    }
    w.Field();
    w.Printf("%u", gpu.apiCalls);
    w.Field();
    w.Printf("%u", gpu.apiCallsGeometry);
    w.Field();
    w.Printf("%u", gpu.apiCallsRasterized);
    w.Field();
    w.Printf("%u", gpu.apiCallsLights);
    w.Field();
    w.Printf("%u", other);
    w.Field();
    w.Printf("%u", gpu.raysParticle);
    w.Field();
    w.Printf("%llu", (unsigned long long)gpu.rasterUploadBytes);
    w.Field();
    w.Printf("%u", gpu.rasterUploadDroppedBatches);
}

void WriteStatsWindowAndCache(BufferWriter &w, const QrProfilerSnapshot *pSnap)
{
    if (pSnap && pSnap->haveReport)
    {
        const QrProfilerReport &rep = pSnap->report;
        w.Field();
        w.Printf("%u", rep.windowId);
        w.Field();
        w.Printf("%u", rep.frames);
        w.Field();
        w.Printf("%u", rep.rendererSamples);
    }
    else
    {
        EmptyFields(w, 3u);
    }

    if (pSnap && pSnap->haveRenderer)
    {
        for (uint32_t idx = 6; idx <= 8; ++idx)
        {
            w.Field();
            w.Printf("%u", pSnap->renderer.raysPerCategory[idx]);
        }
    }
    else
    {
        EmptyFields(w, 3u);
    }

    if (pSnap && pSnap->haveWater && pSnap->water.valid)
    {
        w.Field();
        w.Printf("%.3f", pSnap->water.waterCausticsMs);
        w.Field();
        w.Printf("%.3f", pSnap->water.waterMurkMs);
        w.Field();
        w.Printf("%.3f", pSnap->water.liquidWavesMs);
    }
    else
    {
        EmptyFields(w, 3u);
    }

    w.Field();
    if (pSnap && pSnap->haveRenderer)
    {
        w.Printf("%u", pSnap->renderer.raysWater);
    }
}

void WriteBenchPassTimings(BufferWriter &w, const QrFrameStats *pRenderer,
                           const QrComposePostGpuTimings *pComposePost)
{
    for (uint32_t i = 0; i < QR_CPU_PASS_COUNT; ++i)
        w.Printf(",%.4f", pRenderer ? pRenderer->cpuPassMs[i] : 0.0f);
    for (uint32_t i = 0; i < QR_GPU_PASS_COUNT; ++i)
        w.Printf(",%.4f", pRenderer ? pRenderer->gpuPassMs[i] : 0.0f);

    if (pComposePost && pComposePost->valid)
    {
        w.Printf(",%.4f,%.4f,%.4f,%.4f,%.4f,%.4f", pComposePost->composeTemporalMs, pComposePost->composeAtrousMs,
                 pComposePost->composeOverlayMs, pComposePost->composeOpticalMs, pComposePost->postFinishMs,
                 pComposePost->postCopyMs);
    }
    else
    {
        w.Append(",0.0000,0.0000,0.0000,0.0000,0.0000,0.0000");
    }
    const QrFrameStats empty {};
    const QrFrameStats &r = pRenderer ? *pRenderer : empty;
    w.Printf(",%u,%u,%u,%u", r.apiCallsGeometry, r.apiCallsRasterized, r.apiCallsLights, r.renderedUiOnly);
}

} // namespace

void RecordResetInternal()
{
    RecordState                &r = R();
    std::lock_guard<std::mutex> guard(r.lock);
    r.active = false;
    r.path.clear();
    r.stamp.clear();
    r.rows.clear();
    r.startSec = 0.0;
    r.firstSampleSec = 0.0;
    r.lastSampleSec = 0.0;
}

} // namespace qray::profiler

using namespace qray::profiler;

extern "C" {

void qrProfilerFormatColumnName(const char *name, char *pOut, uint32_t capacity)
{
    if (!pOut || capacity == 0)
        return;
    if (!name)
    {
        pOut[0] = '\0';
        return;
    }
    uint32_t i = 0;
    for (; name[i] != '\0' && i + 1 < capacity; ++i)
        pOut[i] = (name[i] == ' ' || name[i] == '/') ? '_' : name[i];
    pOut[i] = '\0';
}

uint32_t qrProfilerFormatStatsCsvHeader(char *pOut, uint32_t capacity)
{
    BufferWriter w { pOut, capacity };
    char         col[128];

    w.Append("t,fps,gpu.frame_ms");
    for (uint32_t i = 0; i < QR_GPU_PASS_COUNT; ++i)
    {
        qrProfilerFormatColumnName(qrGetGpuPassName(i), col, sizeof(col));
        w.Printf(",gpu.%s_ms", col);
    }

    w.Append(",cpu.frame_ms,cpu.main_ms,cpu.wait_ms");
    const uint32_t scopes = qrProfilerGetScopeCount();
    for (uint32_t i = 0; i < scopes; ++i)
    {
        if (i == QR_PROFILER_SCOPE_FRAME || i == QR_PROFILER_SCOPE_WAIT || IsGaugeScope(i))
            continue;
        if (!FormatScopeColName(i, col, sizeof(col)))
            continue;
        w.Printf(",cpu.%s_ms", col);
    }

    w.Append(",cpu.qrDrawFrame_avg_ms");
    for (uint32_t i = 0; i < QR_CPU_PASS_COUNT; ++i)
    {
        qrProfilerFormatColumnName(qrGetCpuPassName(i), col, sizeof(col));
        w.Printf(",cpu.draw.%s_avg_ms,cpu.draw.%s_max_ms", col, col);
    }

    w.Append(",rays_total,rays_primary,rays_refl_refr,rays_indirect,rays_shadow_dir,rays_shadow_ind"
             ",calls,calls_geometry,calls_raster,calls_lights,calls_other,rays_particle"
             ",raster_upload_bytes,raster_upload_dropped_batches"
             ",cpu.window_id,cpu.window_frames,cpu.renderer_samples"
             ",rays_cache_hit,rays_cache_miss,rays_cache_active"
             ",gpu.water_caustics_ms,gpu.water_murk_ms,gpu.liquid_waves_ms,rays_water");
    return w.Finish();
}

uint32_t qrProfilerFormatStatsCsvRow(double timeSec, const QrProfilerSnapshot *pSnap, char *pOut, uint32_t capacity)
{
    BufferWriter w { pOut, capacity };
    w.Field();
    w.Printf("%.3f", timeSec);
    WriteStatsGpuSection(w, pSnap);
    WriteStatsCpuSection(w, pSnap);
    WriteStatsRayCounters(w, pSnap);
    WriteStatsWindowAndCache(w, pSnap);
    return w.Finish();
}

uint32_t qrProfilerFormatBenchCsvHeader(char *pOut, uint32_t capacity)
{
    BufferWriter w { pOut, capacity };
    char         col[128];

    w.Append("frame,time_ms,interval_ms,gpu_valid,gpu.frame_ms");
    const uint32_t scopes = qrProfilerGetScopeCount();
    for (uint32_t i = 0; i < scopes; ++i)
    {
        if (IsGaugeScope(i))
            continue;
        if (!FormatScopeColName(i, col, sizeof(col)))
            continue;
        w.Printf(",cpu.%s_ms", col);
    }
    for (uint32_t i = 0; i < QR_CPU_PASS_COUNT; ++i)
    {
        qrProfilerFormatColumnName(qrGetCpuPassName(i), col, sizeof(col));
        w.Printf(",cpu.draw.%s_ms", col);
    }
    for (uint32_t i = 0; i < QR_GPU_PASS_COUNT; ++i)
    {
        qrProfilerFormatColumnName(qrGetGpuPassName(i), col, sizeof(col));
        w.Printf(",gpu.%s_ms", col);
    }
    w.Append(",gpu.sub.compose_temporal_ms,gpu.sub.compose_atrous_ms,gpu.sub.compose_overlay_ms"
             ",gpu.sub.compose_optical_ms,gpu.sub.post_finish_ms,gpu.sub.post_copy_ms"
             ",calls_geometry,calls_raster,calls_lights,ui_only");
    return w.Finish();
}

uint32_t qrProfilerFormatBenchCsvRow(const QrProfilerBenchCsvRowInfo *pInfo, char *pOut, uint32_t capacity)
{
    BufferWriter w { pOut, capacity };
    if (!pInfo)
        return w.Finish();
    const uint32_t gpuValid = pInfo->pRenderer ? pInfo->pRenderer->gpuTimingValid : 0u;
    const float    gpuFrameMs = pInfo->pRenderer ? pInfo->pRenderer->gpuFrameMs : 0.0f;

    w.Printf("%u,%.4f,%.4f,%u,%.4f", pInfo->frameIndex, pInfo->timeMs, pInfo->intervalMs, gpuValid, gpuFrameMs);

    const uint32_t scopes = qrProfilerGetScopeCount();
    for (uint32_t i = 0; i < scopes; ++i)
    {
        if (IsGaugeScope(i))
            continue;
        const double v = (pInfo->pFrameScopeMs && i < pInfo->scopeCount) ? pInfo->pFrameScopeMs[i] : 0.0;
        w.Printf(",%.4f", v);
    }
    WriteBenchPassTimings(w, pInfo->pRenderer, pInfo->pComposePost);
    return w.Finish();
}

QrBool32 qrProfilerRecordStart(const char *filePath, float intervalSeconds)
{
    if (!filePath || !filePath[0])
        return QR_FALSE;
    RecordState                &r = R();
    std::lock_guard<std::mutex> guard(r.lock);
    if (r.active)
        return QR_FALSE;
    char stamp[32];
    FormatTimestamp(stamp, sizeof(stamp));
    r.active = true;
    r.path = filePath;
    r.stamp = stamp;
    r.interval = intervalSeconds > 0.0f ? intervalSeconds : QR_PROFILER_DEFAULT_WINDOW_SEC;
    r.startSec = Now();
    r.firstSampleSec = 0.0;
    r.lastSampleSec = 0.0;
    r.rows.clear();
    return QR_TRUE;
}

void qrProfilerRecordSample(const QrProfilerSnapshot *pSnap, double timeSec)
{
    if (!pSnap)
        return;
    const uint32_t needed = qrProfilerFormatStatsCsvRow(timeSec, pSnap, nullptr, 0);
    std::string    row((size_t)needed + 1u, '\0');
    qrProfilerFormatStatsCsvRow(timeSec, pSnap, row.data(), (uint32_t)row.size());
    row.resize(needed);

    RecordState                &r = R();
    std::lock_guard<std::mutex> guard(r.lock);
    if (!r.active)
        return;
    if (r.rows.empty())
        r.firstSampleSec = timeSec;
    r.lastSampleSec = timeSec;
    r.rows.push_back(std::move(row));
}

QrBool32 qrProfilerRecordStop(void)
{
    std::string              path;
    std::string              stamp;
    float                    interval = QR_PROFILER_DEFAULT_WINDOW_SEC;
    double                   duration = 0.0;
    std::vector<std::string> rows;
    {
        RecordState                &r = R();
        std::lock_guard<std::mutex> guard(r.lock);
        if (!r.active)
            return QR_FALSE;
        r.active = false;
        path = std::move(r.path);
        stamp = std::move(r.stamp);
        interval = r.interval;
        duration = r.rows.empty() ? (Now() - r.startSec) : (r.lastSampleSec - r.firstSampleSec);
        if (duration < 0.0)
            duration = 0.0;
        rows = std::move(r.rows);
    }

    const uint32_t hdrLen = qrProfilerFormatStatsCsvHeader(nullptr, 0);
    std::string    header((size_t)hdrLen + 1u, '\0');
    qrProfilerFormatStatsCsvHeader(header.data(), (uint32_t)header.size());
    header.resize(hdrLen);

    const std::string tmpPath = path + ".tmp";
    std::FILE        *f = std::fopen(tmpPath.c_str(), "wb");
    if (!f)
        return QR_FALSE;

    std::fprintf(f, "# rt_stats_dump_start %s panels 15 interval %.3f samples %zu duration %.2f\n",
                 stamp.c_str(), interval, rows.size(), duration);
    std::fwrite(header.data(), 1, header.size(), f);
    std::fputc('\n', f);
    for (const std::string &row : rows)
    {
        std::fwrite(row.data(), 1, row.size(), f);
        std::fputc('\n', f);
    }
    const bool ok = std::fflush(f) == 0 && std::ferror(f) == 0;
    std::fclose(f);
    if (!ok)
    {
        std::remove(tmpPath.c_str());
        return QR_FALSE;
    }
    std::remove(path.c_str());
    if (std::rename(tmpPath.c_str(), path.c_str()) != 0)
    {
        std::remove(tmpPath.c_str());
        return QR_FALSE;
    }
    return QR_TRUE;
}

QrBool32 qrProfilerRecordActive(void)
{
    RecordState                &r = R();
    std::lock_guard<std::mutex> guard(r.lock);
    return r.active ? QR_TRUE : QR_FALSE;
}

} // extern "C"
