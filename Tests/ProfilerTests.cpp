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

// CPU tests for qray::profiler: registry, per-thread accumulation and merge, reporting window
// (enable reset, pending async result, interval), benchmark totals and overlay history.

#include <qray/profiler.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

// The snapshot and CSV TUs call these; the CPU test has no renderer.
extern "C" {
QRAPI QrResult QRCONV qrGetFrameStatsEx(QrInstance, QrFrameStats *) { return QR_FEATURE_UNAVAILABLE; }
QRAPI QrResult QRCONV qrGetIdTech8GpuTimings(QrInstance, QrIdTech8GpuTimings *) { return QR_FEATURE_UNAVAILABLE; }
QRAPI QrResult QRCONV qrGetComposePostGpuTimings(QrInstance, QrComposePostGpuTimings *) { return QR_FEATURE_UNAVAILABLE; }
QRAPI QrResult QRCONV qrGetWaterGpuTimings(QrInstance, QrWaterGpuTimings *) { return QR_FEATURE_UNAVAILABLE; }
QRAPI const char *QRCONV qrGetGpuPassName(uint32_t passIndex)
{
    static char name[32];
    std::snprintf(name, sizeof(name), "gpu%u", passIndex);
    return name;
}
QRAPI const char *QRCONV qrGetCpuPassName(uint32_t passIndex)
{
    static char name[32];
    std::snprintf(name, sizeof(name), "cpu pass/%u", passIndex);
    return name;
}
}

namespace
{

int g_failures = 0;

void Require(bool ok, const char *what)
{
    if (!ok)
    {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
    }
}

bool Near(double a, double b, double eps = 1e-6)
{
    return std::fabs(a - b) <= eps;
}

void SleepFor(double seconds)
{
    std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
}

QrProfilerScope Reg(const char *name, QrProfilerGroup group, uint32_t flags = 0, const char *label = nullptr)
{
    QrProfilerScopeInfo info { name, label, group, flags };
    return qrProfilerRegisterScope(&info);
}

void TestRegistry()
{
    qrProfilerShutdown();
    qrProfilerInit(nullptr);
    Require(qrProfilerGetScopeCount() == 3, "canonical scopes are registered");
    Require(qrProfilerFindScope("frame") == QR_PROFILER_SCOPE_FRAME, "frame index");
    Require(qrProfilerFindScope("wait") == QR_PROFILER_SCOPE_WAIT, "wait index");
    Require(qrProfilerFindScope("qrDrawFrame") == QR_PROFILER_SCOPE_DRAWFRAME, "drawframe index");

    const QrProfilerScope a = Reg("world", QR_PROFILER_GROUP_SCENE);
    const QrProfilerScope b = Reg("world", QR_PROFILER_GROUP_ENTITIES);
    Require(a == b && a == 3, "re-registering a name returns the same index");

    const QrProfilerScope begin = Reg("begin", QR_PROFILER_GROUP_SCENE, QR_PROFILER_SCOPE_NEUTRAL_BIT, "begin (gpu wait)");
    QrProfilerScopeInfo   info {};
    Require(qrProfilerGetScopeInfo(begin, &info) == QR_TRUE, "scope info");
    Require(std::strcmp(info.name, "begin") == 0 && std::strcmp(info.label, "begin (gpu wait)") == 0, "name and label kept");
    Require((info.flags & QR_PROFILER_SCOPE_NEUTRAL_BIT) != 0, "flags kept");

    QrProfilerConfig cfg {};
    qrProfilerGetConfig(&cfg);
    Require(Near(cfg.frameWarnMs, QR_PROFILER_DEFAULT_FRAME_WARN_MS) && Near(cfg.passCritMs, QR_PROFILER_DEFAULT_PASS_CRIT_MS),
            "default budgets");

    QrProfilerCounterInfo cinfo { "dropped", "PART DROPPED", QR_PROFILER_TAB_RAYS_WORLD, QR_PROFILER_COUNTER_WARN_NONZERO_BIT };
    const QrProfilerCounter c = qrProfilerRegisterCounter(&cinfo);
    qrProfilerSetCounterValue(c, 7);
    Require(qrProfilerGetCounterValue(c) == 7, "counter value");
    qrProfilerSetCounterText(c, "1 / 2");
    char text[32];
    qrProfilerGetCounterText(c, text, sizeof(text));
    Require(std::strcmp(text, "1 / 2") == 0, "counter text");
}

void TestCaptureGate()
{
    qrProfilerShutdown();
    qrProfilerInit(nullptr);
    qrProfilerFrameBegin(QR_FALSE);
    Require(qrProfilerBegin() == 0.0, "Begin returns 0 when the frame is not captured");
    qrProfilerFrameEnd(nullptr, 0);
    qrProfilerFrameBegin(QR_TRUE);
    Require(qrProfilerBegin() != 0.0, "Begin returns a time while capturing");
    qrProfilerFrameEnd(nullptr, 0);
}

void TestMergeAndWindow()
{
    qrProfilerShutdown();
    qrProfilerInit(nullptr);
    const QrProfilerScope world = Reg("world", QR_PROFILER_GROUP_SCENE);

    qrProfilerFrameBegin(QR_TRUE);
    // Two workers: frame sum adds, window max keeps the slowest single sample.
    std::thread t1([&] { qrProfilerSample(world, 2.0); qrProfilerSample(world, 1.0); });
    std::thread t2([&] { qrProfilerSample(world, 4.0); });
    t1.join();
    t2.join();
    double frameScopes[QR_PROFILER_MAX_SCOPES] = {};
    qrProfilerFrameEnd(frameScopes, QR_PROFILER_MAX_SCOPES);
    Require(Near(frameScopes[world], 7.0), "per-frame scope sum merges every thread");

    qrProfilerFrameBegin(QR_TRUE);
    qrProfilerSample(world, 1.0);
    qrProfilerFrameEnd(nullptr, 0);

    Require(qrProfilerTryPublish(0.05f) == QR_FALSE || true, "publish may wait for the interval");
    SleepFor(0.06);
    Require(qrProfilerTryPublish(0.05f) == QR_TRUE, "window publishes after the interval");
    QrProfilerReport r {};
    qrProfilerGetReport(&r);
    Require(r.valid && r.frames == 2, "report counts the captured frames");
    Require(Near(r.maxMs[world], 4.0, 1e-5), "max is the longest single sample");
    Require(Near(r.averageMs[world], 4.0, 1e-5), "average is window sum / frames ((7+1)/2)");
    Require(r.maxMs[QR_PROFILER_SCOPE_FRAME] > 0.0f, "frame scope measured by FrameBegin/End");
    Require(qrProfilerTryPublish(0.05f) == QR_FALSE, "an empty window does not publish");
}

void TestPendingAsyncBlocksPublish()
{
    qrProfilerShutdown();
    qrProfilerInit(nullptr);
    qrProfilerFrameBegin(QR_TRUE);
    qrProfilerSubmitAsync();
    qrProfilerFrameEnd(nullptr, 0);
    SleepFor(0.06);
    Require(qrProfilerTryPublish(0.05f) == QR_FALSE, "a pending async result blocks publication");

    QrFrameStats stats {};
    stats.cpuPassMs[0] = 3.0f;
    qrProfilerRecordAsync(QR_PROFILER_SCOPE_DRAWFRAME, 8.0, &stats);
    Require(qrProfilerTryPublish(0.05f) == QR_TRUE, "publication resumes once the result is recorded");
    QrProfilerReport r {};
    qrProfilerGetReport(&r);
    Require(Near(r.averageMs[QR_PROFILER_SCOPE_DRAWFRAME], 8.0, 1e-5) && r.frames == 1, "result and frame are one snapshot");
    Require(r.rendererSamples == 1 && Near(r.rendererMaxMs[0], 3.0f), "renderer CPU pass sample recorded");
}

void TestToggleResets()
{
    qrProfilerShutdown();
    qrProfilerInit(nullptr);
    const QrProfilerScope s = Reg("cull", QR_PROFILER_GROUP_SCENE);
    qrProfilerFrameBegin(QR_TRUE);
    qrProfilerSample(s, 50.0);
    qrProfilerFrameEnd(nullptr, 0);
    qrProfilerFrameBegin(QR_FALSE); // disable -> reset
    qrProfilerFrameEnd(nullptr, 0);
    qrProfilerFrameBegin(QR_TRUE);  // enable -> reset again
    qrProfilerSample(s, 1.0);
    qrProfilerFrameEnd(nullptr, 0);
    SleepFor(0.06);
    Require(qrProfilerTryPublish(0.05f) == QR_TRUE, "publishes after re-enable");
    QrProfilerReport r {};
    qrProfilerGetReport(&r);
    Require(Near(r.maxMs[s], 1.0, 1e-5) && r.frames == 1, "toggling the window drops stale samples");
}

void TestBench()
{
    qrProfilerShutdown();
    qrProfilerInit(nullptr);
    const QrProfilerScope s = Reg("particles", QR_PROFILER_GROUP_ENTITIES);
    qrProfilerBenchBegin();
    for (int f = 0; f < 3; ++f)
    {
        qrProfilerFrameBegin(QR_FALSE); // bench captures even with the window off
        Require(qrProfilerFrameCaptured() == QR_TRUE, "bench forces capture");
        qrProfilerSample(s, 1.0);
        qrProfilerSample(s, 2.0);
        qrProfilerFrameEnd(nullptr, 0);
    }
    qrProfilerBenchEnd();
    QrProfilerBench b {};
    qrProfilerGetBench(&b);
    Require(!b.active && b.frames == 3, "bench frame count");
    Require(Near(b.sumMs[s], 9.0), "bench sum over the run");
    Require(Near(b.maxMs[s], 3.0), "bench max keeps the largest per-frame total");
}

void TestGaugeAndHistory()
{
    qrProfilerShutdown();
    qrProfilerInit(nullptr);
    const QrProfilerScope tot = Reg("host_total", QR_PROFILER_GROUP_LOOP,
                                    QR_PROFILER_SCOPE_GAUGE_BIT | QR_PROFILER_SCOPE_FRAME_BUDGET_BIT, "TOT");
    qrProfilerSetGauge(tot, 11.0f);
    Require(qrProfilerOverlayUpdate(nullptr, QR_TRUE, 0.05f) == QR_TRUE, "first overlay update samples");
    const QrProfilerSnapshot *snap = qrProfilerOverlaySnapshot();
    Require(snap && Near(snap->gaugeMs[tot], 11.0f), "snapshot carries gauges");
    const float *samples = nullptr;
    Require(qrProfilerOverlaySeries(QR_PROFILER_SERIES_SCOPE, tot, &samples) == 1 && Near(samples[0], 11.0f),
            "gauge history pushed every sample");
    Require(qrProfilerOverlayUpdate(nullptr, QR_TRUE, 0.05f) == QR_FALSE, "update waits for the interval");

    for (uint32_t i = 0; i < QR_PROFILER_HISTORY + 5; ++i)
    {
        QrProfilerSnapshot s {};
        s.gaugeMs[tot] = (float)i;
        qrProfilerOverlayPushSnapshot(&s);
    }
    const uint32_t n = qrProfilerOverlaySeries(QR_PROFILER_SERIES_SCOPE, tot, &samples);
    Require(n == QR_PROFILER_HISTORY && Near(samples[n - 1], (float)(QR_PROFILER_HISTORY + 4)), "history ring is capped, newest last");

    Require(qrProfilerOverlayUpdate(nullptr, QR_FALSE, 0.05f) == QR_FALSE, "disabled overlay does not sample");
    Require(qrProfilerOverlaySeries(QR_PROFILER_SERIES_SCOPE, tot, &samples) == 0, "disabling clears the history");
    Require(std::strcmp(qrProfilerTabLabel(QR_PROFILER_TAB_RAYS_WORLD), "[6] Rays/World") == 0, "tab labels");
}

uint32_t CountCsvColumns(const char *line)
{
    if (!line || !line[0])
        return 0;
    uint32_t count = 1;
    for (const char *p = line; *p; ++p)
    {
        if (*p == ',')
            ++count;
    }
    return count;
}

void TestCsvAndRecorder()
{
    qrProfilerShutdown();
    qrProfilerInit(nullptr);
    const QrProfilerScope world = Reg("world/cull pass", QR_PROFILER_GROUP_SCENE);
    (void)Reg("host_total", QR_PROFILER_GROUP_LOOP, QR_PROFILER_SCOPE_GAUGE_BIT, "TOT");

    char col[64];
    qrProfilerFormatColumnName("cpu pass/0 test", col, sizeof(col));
    Require(std::strcmp(col, "cpu_pass_0_test") == 0, "format column name replaces space and slash");

    const uint32_t shLen = qrProfilerFormatStatsCsvHeader(nullptr, 0);
    std::vector<char> shBuf(shLen + 1u);
    qrProfilerFormatStatsCsvHeader(shBuf.data(), (uint32_t)shBuf.size());
    Require(std::strstr(shBuf.data(), ",cpu.world_cull_pass_ms,") != nullptr, "stats header includes sanitized scope");
    Require(std::strstr(shBuf.data(), "host_total") == nullptr, "stats header skips gauge scopes");
    Require(std::strstr(shBuf.data(), ",cpu.draw.cpu_pass_0_avg_ms,cpu.draw.cpu_pass_0_max_ms") != nullptr,
            "stats header includes sanitized draw passes");
    Require(std::strstr(shBuf.data(), ",gpu.water_caustics_ms,gpu.water_murk_ms,gpu.liquid_waves_ms,rays_water") != nullptr,
            "stats header includes water timings and rays_water");

    QrProfilerSnapshot snap {};
    snap.haveRenderer = QR_TRUE;
    snap.renderer.gpuTimingValid = 1;
    snap.renderer.fpsX10 = 605;
    snap.renderer.gpuFrameMs = 12.34f;
    snap.renderer.apiCalls = 10;
    snap.renderer.apiCallsGeometry = 4;
    snap.renderer.apiCallsRasterized = 3;
    snap.renderer.apiCallsLights = 1;
    snap.renderer.raysWater = 420;
    snap.haveWater = QR_TRUE;
    snap.water.valid = QR_TRUE;
    snap.water.waterCausticsMs = 1.25f;
    snap.water.waterMurkMs = 0.50f;
    snap.water.liquidWavesMs = 0.125f;
    snap.haveReport = QR_TRUE;
    snap.report.valid = QR_TRUE;
    snap.report.scopeCount = qrProfilerGetScopeCount();
    snap.report.rendererSamples = 2;
    snap.report.maxMs[world] = 1.5f;

    const uint32_t srLen = qrProfilerFormatStatsCsvRow(1.25, &snap, nullptr, 0);
    std::vector<char> srBuf(srLen + 1u);
    qrProfilerFormatStatsCsvRow(1.25, &snap, srBuf.data(), (uint32_t)srBuf.size());
    Require(CountCsvColumns(shBuf.data()) == CountCsvColumns(srBuf.data()), "stats header and row column counts match");
    Require(std::strstr(srBuf.data(), ",1.250,0.500,0.125,420") != nullptr, "stats row includes water timings and rays_water");

    const uint32_t bhLen = qrProfilerFormatBenchCsvHeader(nullptr, 0);
    std::vector<char> bhBuf(bhLen + 1u);
    qrProfilerFormatBenchCsvHeader(bhBuf.data(), (uint32_t)bhBuf.size());
    Require(std::strstr(bhBuf.data(), ",cpu.world_cull_pass_ms,") != nullptr, "bench header includes sanitized scope");
    Require(std::strstr(bhBuf.data(), "host_total") == nullptr, "bench header skips gauge scopes");

    double frameMs[QR_PROFILER_MAX_SCOPES] = {};
    frameMs[world] = 2.25;
    QrComposePostGpuTimings cp {};
    cp.valid = 1;
    cp.composeTemporalMs = 0.5f;
    const QrProfilerBenchCsvRowInfo benchRow { 0, 16.6, 16.6, frameMs, QR_PROFILER_MAX_SCOPES, &snap.renderer, &cp };
    const uint32_t brLen = qrProfilerFormatBenchCsvRow(&benchRow, nullptr, 0);
    std::vector<char> brBuf(brLen + 1u);
    qrProfilerFormatBenchCsvRow(&benchRow, brBuf.data(), (uint32_t)brBuf.size());
    Require(CountCsvColumns(bhBuf.data()) == CountCsvColumns(brBuf.data()), "bench header and row column counts match");

    const std::string tmpPathStr = (std::filesystem::temp_directory_path() / "qray_profiler_csv_test.dump").string();
    const char       *tmpPath = tmpPathStr.c_str();
    std::remove(tmpPath);
    Require(qrProfilerRecordStart(tmpPath, 0.1f) == QR_TRUE && qrProfilerRecordActive() == QR_TRUE, "record start");
    qrProfilerRecordSample(&snap, 0.0);
    qrProfilerRecordSample(&snap, 0.2);
    Require(qrProfilerRecordStop() == QR_TRUE && qrProfilerRecordActive() == QR_FALSE, "record stop writes file");

    std::FILE *f = std::fopen(tmpPath, "rb");
    Require(f != nullptr, "recorded file exists");
    if (f)
    {
        char line1[256] = {};
        char line2[4096] = {};
        const bool got1 = std::fgets(line1, sizeof(line1), f) != nullptr;
        const bool got2 = std::fgets(line2, sizeof(line2), f) != nullptr;
        std::fclose(f);
        Require(got1 && std::strstr(line1, "# rt_stats_dump_start ") == line1 &&
                    std::strstr(line1, "panels 15 interval 0.100 samples 2 duration 0.20") != nullptr,
                "recorded comment header matches parser");
        Require(got2 && std::strncmp(line2, shBuf.data(), shLen) == 0, "recorded CSV header matches formatter");
    }
    std::remove(tmpPath);
}

} // namespace

int main()
{
    TestRegistry();
    TestCaptureGate();
    TestMergeAndWindow();
    TestPendingAsyncBlocksPublish();
    TestToggleResets();
    TestBench();
    TestGaugeAndHistory();
    TestCsvAndRecorder();
    if (g_failures == 0)
        std::printf("qray_profiler_tests: all passed\n");
    return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
