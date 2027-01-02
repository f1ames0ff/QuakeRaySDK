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

// The shared six-tab performance overlay. Built inside the host target against the host's own
// Dear ImGui (qray::profiler_overlay), so the layout, budgets and sparklines are identical on
// every host and in quakerayeditor.

#include <qray/profiler_overlay.h>

#include <imgui.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace
{

constexpr float kBaseFont = 28.0f;
constexpr float kLabelW = 216.0f;
constexpr float kValueW = 144.0f;
constexpr float kGraphW = 236.0f;
constexpr float kGraphH = 26.0f;
constexpr float kGapX = 12.0f;
constexpr float kRowW = kLabelW + kValueW + kGapX + kGraphW;

constexpr uint32_t kGreen = 0xFF4DFF4Du;
constexpr uint32_t kYellow = 0xFF33CCFFu;
constexpr uint32_t kRed = 0xFF4D4DFFu;
constexpr uint32_t kNeutral = 0xFFD3D3D3u;
constexpr uint32_t kWhite = 0xFFFFFFFFu;

struct OverlayDrawState
{
    float   scale = 1.0f;
    ImFont *font = nullptr;
    float   fontSize = kBaseFont;
    ImFont *mono = nullptr;
    float   monoSize = kBaseFont;
    bool    group = false;
    bool    first = true;

    QrProfilerConfig          config {};
    const QrProfilerSnapshot *snap = nullptr;
};

OverlayDrawState g;

ImU32 ToU32(uint32_t abgr)
{
    return IM_COL32((abgr >> 0) & 0xFF, (abgr >> 8) & 0xFF, (abgr >> 16) & 0xFF, (abgr >> 24) & 0xFF);
}

ImU32 BudgetColor(float ms, float warn, float crit)
{
    if (ms >= crit)
        return ToU32(kRed);
    if (ms >= warn)
        return ToU32(kYellow);
    return ToU32(kGreen);
}

void Sparkline(ImDrawList *dl, const ImVec2 &p, const float *v, int n, ImU32 col, const float *budget)
{
    const float s = g.scale;
    const float w = kGraphW * s;
    const float h = kGraphH * s;
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(0, 0, 0, 110), 4.0f * s);

    float vmax = 0.0f;
    for (int i = 0; i < n; i++)
        vmax = std::max(vmax, v[i]);
    vmax = std::max(vmax, 1e-4f) * 1.15f;

    const float pad = 2.0f * s;
    const float x0 = p.x + pad, x1 = p.x + w - pad;
    const float y0 = p.y + pad, y1 = p.y + h - pad;
    const float dy = y1 - y0;
    const float thickness = s > 0.75f ? 2.0f : 1.0f;

    ImVec2 pts[128];
    n = std::min(n, (int)(sizeof(pts) / sizeof(pts[0])));
    for (int i = 0; i < n; i++)
    {
        const float t = (float)i / (float)(n - 1);
        pts[i] = ImVec2(x0 + t * (x1 - x0), y1 - (v[i] / vmax) * dy);
    }

    if (!budget)
    {
        const ImU32 fill = (col & 0x00FFFFFFu) | 0x28000000u;
        for (int i = 1; i < n; i++)
            dl->AddQuadFilled(ImVec2(pts[i - 1].x, y1), pts[i - 1], pts[i], ImVec2(pts[i].x, y1), fill);
        dl->AddPolyline(pts, n, col, ImDrawFlags_None, thickness);
        return;
    }

    for (int i = 1; i < n; i++)
    {
        const float peak = std::max(v[i - 1], v[i]);
        const ImU32 c = BudgetColor(peak, budget[0], budget[1]);
        const ImU32 fill = (c & 0x00FFFFFFu) | 0x28000000u;
        dl->AddQuadFilled(ImVec2(pts[i - 1].x, y1), pts[i - 1], pts[i], ImVec2(pts[i].x, y1), fill);
        dl->AddLine(pts[i - 1], pts[i], c, thickness);
    }
}

void RowImpl(const char *label, const char *value, const float *samples, int count, ImU32 col, const float *budget)
{
    ImDrawList  *dl = ImGui::GetWindowDrawList();
    const float  s = g.scale;
    const float  lineH = ImGui::GetTextLineHeight();
    const float  graphH = kGraphH * s;
    const float  rowH = std::max(lineH, graphH + 8.0f * s);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImFont      *font = g.mono ? g.mono : ImGui::GetFont();
    const float  fontSize = g.mono ? g.monoSize : ImGui::GetFontSize();

    ImGui::Dummy(ImVec2(kRowW * s, rowH));
    dl->AddText(font, fontSize, pos, col, label ? label : "");
    if (value && value[0])
    {
        const ImVec2 ts = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, value);
        dl->AddText(font, fontSize, ImVec2(pos.x + (kLabelW + kValueW) * s - ts.x, pos.y), col, value);
    }
    if (samples && count >= 2)
    {
        const ImVec2 graph(pos.x + (kLabelW + kValueW + kGapX) * s, pos.y + (rowH - graphH) * 0.5f);
        Sparkline(dl, graph, samples, count, col, budget);
    }
}

void Row(const char *label, const char *value, const float *samples, int count, uint32_t color)
{
    RowImpl(label, value, samples, count, ToU32(color), nullptr);
}

void BudgetRow(const char *label, const char *value, const float *samples, int count, float warn, float crit)
{
    const ImU32 col = (samples && count > 0) ? BudgetColor(samples[count - 1], warn, crit) : ToU32(kNeutral);
    const float budget[2] = { warn, crit };
    RowImpl(label, value, samples, count, col, budget);
}

void Note(const char *text)
{
    ImGui::TextColored(ImVec4(0.62f, 0.62f, 0.62f, 1.0f), "%s", text ? text : "");
}

void Section(const char *title)
{
    if (g.group)
    {
        if (!g.first)
        {
            ImGui::EndGroup();
            ImGui::SameLine();
            if (ImGui::GetCursorScreenPos().x + kRowW * g.scale + 16.0f * g.scale > ImGui::GetIO().DisplaySize.x)
                ImGui::NewLine();
            ImGui::BeginGroup();
        }
        g.first = false;
    }
    if (title && title[0])
    {
        ImGui::Dummy(ImVec2(0.0f, 4.0f * g.scale));
        ImGui::TextColored(ImVec4(0.85f, 0.85f, 0.85f, 1.0f), "%s", title);
        ImGui::Dummy(ImVec2(0.0f, 2.0f * g.scale));
    }
}

void ChooseFonts(const QrProfilerOverlayFonts &fonts, int columnCount)
{
    const ImGuiIO &io = ImGui::GetIO();
    float          scale = 1.0f;
    if (io.DisplaySize.x > 0.0f && io.DisplaySize.y > 0.0f)
        scale = std::min(io.DisplaySize.x / 3840.0f, io.DisplaySize.y / 2160.0f);
    scale = std::clamp(scale, 0.5f, 1.0f);

    const float minSize = (fonts.count > 0 && fonts.sizes) ? fonts.sizes[0] : 10.0f;
    const float maxSize = io.DisplaySize.x > 0.0f && columnCount > 0
                              ? kBaseFont * io.DisplaySize.x / (columnCount * (kRowW + kGapX) + 32.0f)
                              : kBaseFont;
    const float want = std::min(kBaseFont * scale, std::max(minSize, maxSize));

    g.font = nullptr;
    g.mono = nullptr;
    g.fontSize = want;
    g.monoSize = want;
    float best = FLT_MAX;
    for (uint32_t i = 0; fonts.fonts && fonts.sizes && i < fonts.count; i++)
    {
        if (!fonts.fonts[i] || (i > 0 && fonts.sizes[i] > maxSize))
            continue;
        const float diff = std::fabs(fonts.sizes[i] - want);
        if (diff < best)
        {
            best = diff;
            g.font = (ImFont *)fonts.fonts[i];
            g.mono = fonts.monoFonts ? (ImFont *)fonts.monoFonts[i] : nullptr;
            g.fontSize = fonts.sizes[i];
            g.monoSize = fonts.sizes[i];
        }
    }
    g.scale = g.fontSize / kBaseFont;
}

void TabPill(ImDrawList *dl, ImFont *font, float size, const char *label, bool active, bool sameLine)
{
    const float  padX = 10.0f * g.scale, padY = 4.0f * g.scale;
    const float  rounding = 5.0f * g.scale;
    const ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0.0f, label);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 p1(pos.x + ts.x + padX * 2.0f, pos.y + ts.y + padY * 2.0f);
    ImGui::Dummy(ImVec2(p1.x - pos.x, p1.y - pos.y));
    dl->AddRectFilled(pos, p1, active ? IM_COL32(255, 140, 64, 85) : IM_COL32(255, 255, 255, 18), rounding);
    dl->AddRect(pos, p1, active ? IM_COL32(255, 155, 80, 220) : IM_COL32(255, 255, 255, 45), rounding);
    dl->AddText(font, size, ImVec2(pos.x + padX, pos.y + padY),
                active ? IM_COL32(255, 255, 255, 255) : IM_COL32(195, 195, 195, 230), label);
    if (sameLine)
        ImGui::SameLine(0.0f, 6.0f * g.scale);
}

// ---- value rows bound to profiler data ----

void FormatMs(char *st, size_t size, float ms)
{
    if (ms >= 100.0f)
        std::snprintf(st, size, "%.0f ms", ms);
    else if (ms >= 10.0f)
        std::snprintf(st, size, "%.1f ms", ms);
    else
        std::snprintf(st, size, "%.2f ms", ms);
}

void SeriesMs(const char *label, float ms, QrProfilerSeriesKind kind, uint32_t index, bool frameBudget, bool neutral)
{
    const float   *samples = nullptr;
    const uint32_t count = qrProfilerOverlaySeries(kind, index, &samples);
    const float    shown = count > 0 ? samples[count - 1] : ms;
    char           st[32];
    FormatMs(st, sizeof(st), shown);
    if (neutral)
        Row(label, st, samples, (int)count, kNeutral);
    else if (frameBudget)
        BudgetRow(label, st, samples, (int)count, g.config.frameWarnMs, g.config.frameCritMs);
    else
        BudgetRow(label, st, samples, (int)count, g.config.passWarnMs, g.config.passCritMs);
}

void PassMs(const char *label, float ms, QrProfilerSeriesKind kind, uint32_t index)
{
    SeriesMs(label, ms, kind, index, false, false);
}

void Count(const char *label, uint64_t value, uint32_t color)
{
    char st[32];
    std::snprintf(st, sizeof(st), "%llu", (unsigned long long)value);
    Row(label, st, nullptr, 0, color);
}

void ScopeRow(QrProfilerScope scope)
{
    QrProfilerScopeInfo info {};
    if (!qrProfilerGetScopeInfo(scope, &info))
        return;
    const bool  gauge = (info.flags & QR_PROFILER_SCOPE_GAUGE_BIT) != 0;
    const float ms = gauge ? g.snap->gaugeMs[scope] : g.snap->report.maxMs[scope];
    SeriesMs(info.label, ms, QR_PROFILER_SERIES_SCOPE, scope, (info.flags & QR_PROFILER_SCOPE_FRAME_BUDGET_BIT) != 0,
             (info.flags & QR_PROFILER_SCOPE_NEUTRAL_BIT) != 0);
}

void GroupRows(QrProfilerGroup group)
{
    const uint32_t n = qrProfilerGetScopeCount();
    for (uint32_t i = 0; i < n; i++)
    {
        QrProfilerScopeInfo info {};
        if (qrProfilerGetScopeInfo(i, &info) && info.group == group)
            ScopeRow(i);
    }
}

void CounterRows(QrProfilerTab tab)
{
    const uint32_t n = qrProfilerGetCounterCount();
    for (uint32_t i = 0; i < n; i++)
    {
        QrProfilerCounterInfo info {};
        if (!qrProfilerGetCounterInfo(i, &info) || info.tab != tab)
            continue;
        char text[QR_PROFILER_TEXT_CAPACITY];
        if (info.flags & QR_PROFILER_COUNTER_NOTE_BIT)
        {
            qrProfilerGetCounterText(i, text, sizeof(text));
            Note(text);
            continue;
        }
        const uint32_t color = (info.flags & QR_PROFILER_COUNTER_WHITE_BIT) ? kWhite : kNeutral;
        if (info.flags & QR_PROFILER_COUNTER_TEXT_BIT)
        {
            qrProfilerGetCounterText(i, text, sizeof(text));
            Row(info.label, text, nullptr, 0, color);
            continue;
        }
        const uint64_t v = qrProfilerGetCounterValue(i);
        Count(info.label, v, ((info.flags & QR_PROFILER_COUNTER_WARN_NONZERO_BIT) && v > 0) ? kRed : color);
    }
}

int FindGpuPass(const char *name)
{
    for (int i = 0; i < QR_GPU_PASS_COUNT; i++)
    {
        const char *pass = qrGetGpuPassName((uint32_t)i);
        if (pass && std::strcmp(pass, name) == 0)
            return i;
    }
    return -1;
}

void GpuPassByName(const char *name)
{
    const int idx = FindGpuPass(name);
    if (idx >= 0)
        PassMs(qrGetGpuPassName((uint32_t)idx), g.snap->renderer.gpuPassMs[idx], QR_PROFILER_SERIES_GPU_PASS, (uint32_t)idx);
}

void GpuFlags()
{
    if (!g.snap->haveIdTech8)
        return;
    char st[32];
    std::snprintf(st, sizeof(st), "%.1f MiB", (double)g.snap->idTech8.framebufferAllocatedBytes / (1024.0 * 1024.0));
    Row("FB VRAM", st, nullptr, 0, kNeutral);
    Row("ASYNC COMP", g.snap->idTech8.asyncComputeActive ? "on" : "off", nullptr, 0, kNeutral);
}

bool GpuTimingsReady()
{
    if (!g.snap->haveRenderer)
    {
        Note("the renderer reports no frame stats");
        return false;
    }
    if (!g.snap->renderer.gpuTimingValid)
    {
        Note("pass timings not collected");
        return false;
    }
    return true;
}

// ---- tabs ----

void FrameRows(const char *frameLabel, const char *mainLabel, const char *waitLabel)
{
    const QrProfilerReport &r = g.snap->report;
    SeriesMs(frameLabel, r.maxMs[QR_PROFILER_SCOPE_FRAME], QR_PROFILER_SERIES_CPU_FRAME, 0, true, false);
    SeriesMs(mainLabel, r.maxMs[QR_PROFILER_SCOPE_FRAME] - r.maxMs[QR_PROFILER_SCOPE_WAIT], QR_PROFILER_SERIES_CPU_MAIN, 0,
             true, false);
    SeriesMs(waitLabel, r.maxMs[QR_PROFILER_SCOPE_WAIT], QR_PROFILER_SERIES_CPU_WAIT, 0, false, true);
}

void DrawRows()
{
    const QrProfilerReport &r = g.snap->report;
    PassMs("qrDrawFrame max", r.maxMs[QR_PROFILER_SCOPE_DRAWFRAME], QR_PROFILER_SERIES_DRAW_MAX, 0);
    PassMs("qrDrawFrame avg", r.averageMs[QR_PROFILER_SCOPE_DRAWFRAME], QR_PROFILER_SERIES_DRAW_AVG, 0);
}

void TopGpu()
{
    if (!g.snap->haveRenderer || !g.snap->renderer.gpuTimingValid)
    {
        Note("GPU hotspots unavailable");
        return;
    }
    int cand[QR_GPU_PASS_COUNT];
    int n = 0;
    for (int i = 0; i < QR_GPU_PASS_COUNT; i++)
    {
        const char *name = qrGetGpuPassName((uint32_t)i);
        if (!(name && std::strncmp(name, "setup_", 6) == 0))
            cand[n++] = i;
    }
    const float *ms = g.snap->renderer.gpuPassMs;
    std::partial_sort(cand, cand + std::min(n, 4), cand + n, [ms](int a, int b) { return ms[a] > ms[b]; });
    for (int k = 0; k < std::min(n, 4); k++)
        PassMs(qrGetGpuPassName((uint32_t)cand[k]), ms[cand[k]], QR_PROFILER_SERIES_GPU_PASS, (uint32_t)cand[k]);
}

void TopCpu()
{
    if (!g.snap->haveReport)
        return;
    QrProfilerScope cand[QR_PROFILER_MAX_SCOPES];
    int             n = 0;
    const uint32_t  count = qrProfilerGetScopeCount();
    for (uint32_t i = 0; i < count; i++)
    {
        QrProfilerScopeInfo info {};
        if (qrProfilerGetScopeInfo(i, &info) &&
            !(info.flags & (QR_PROFILER_SCOPE_NO_HOTSPOT_BIT | QR_PROFILER_SCOPE_GAUGE_BIT)))
            cand[n++] = i;
    }
    const float *ms = g.snap->report.maxMs;
    std::partial_sort(cand, cand + std::min(n, 4), cand + n, [ms](QrProfilerScope a, QrProfilerScope b) { return ms[a] > ms[b]; });
    for (int k = 0; k < std::min(n, 4); k++)
        ScopeRow(cand[k]);
}

void TabSummary()
{
    Section("FRAME BUDGET");
    if (g.snap->haveRenderer && g.snap->renderer.gpuTimingValid)
        SeriesMs("GPU TOTAL", g.snap->renderer.gpuFrameMs, QR_PROFILER_SERIES_GPU_FRAME, 0, true, false);
    else if (g.snap->haveRenderer)
        Note("GPU timings unavailable");
    else
        Note("the renderer reports no frame stats");

    if (!g.snap->haveReport)
        Note("waiting for the first CPU window");
    else
    {
        FrameRows("CPU FRAME", "CPU MAIN", "CPU WAIT");
        DrawRows();
    }
    GroupRows(QR_PROFILER_GROUP_LOOP);

    Section("TOP HOTSPOTS");
    TopGpu();
    TopCpu();
    GpuFlags();
}

void TabCpuTasks()
{
    Section("SCENE & WORLD");
    if (!g.snap->haveReport)
    {
        Note("waiting for the first window");
        Section("ENTITIES & FX");
        Note("waiting for the first window");
        return;
    }
    FrameRows("FRAME", "MAIN", "WAIT");
    GroupRows(QR_PROFILER_GROUP_SCENE);
    Section("ENTITIES & FX");
    GroupRows(QR_PROFILER_GROUP_ENTITIES);
}

void TabCpuRhi()
{
    const QrProfilerReport &r = g.snap->report;
    Section("DRAWFRAME RHI (avg/max)");
    if (!g.snap->haveReport)
        Note("waiting for the first window");
    else
    {
        DrawRows();
        Note("avg/max in ms");
        if (r.rendererSamples == 0)
            Note("renderer timings not collected");
        else
        {
            for (uint32_t i = 0; i < QR_CPU_PASS_COUNT; i++)
            {
                char         text[32];
                const float *samples = nullptr;
                const int    count = (int)qrProfilerOverlaySeries(QR_PROFILER_SERIES_RENDERER_CPU, i, &samples);
                std::snprintf(text, sizeof(text), "%.2f/%.2f", r.rendererAverageMs[i], r.rendererMaxMs[i]);
                BudgetRow(qrGetCpuPassName(i), text, samples, count, g.config.passWarnMs, g.config.passCritMs);
            }
            if (g.snap->haveRenderer && g.snap->renderer.renderedUiOnly)
                Note("UI-only frame (no world)");
        }
    }

    Section("UPLOAD & PACK SLOTS");
    if (g.snap->haveReport)
        GroupRows(QR_PROFILER_GROUP_UPLOAD);
    else
        Note("waiting for the first window");

    if (g.snap->haveRenderer)
    {
        const QrFrameStats &st = g.snap->renderer;
        Count("dyn blas builds", st.dynamicBlasBuilds, kNeutral);
        Count("dyn blas recreates", st.dynamicBlasRecreations, st.dynamicBlasRecreations > 0 ? kRed : kNeutral);
        PassMs("dyn blas ms", st.dynamicBlasCreateMs, QR_PROFILER_SERIES_DYN_BLAS_MS, 0);
    }
    CounterRows(QR_PROFILER_TAB_CPU_RHI);
}

void TabGpuLight()
{
    static const char *const passes[] = {
        "setup", "setup_blas", "setup_tlas", "setup_preproc", "clouds", "sky", "primary",
        "decals", "godrays", "reflrefr", "reflgodr", "gradient", "direct", "indirect",
    };
    Section("TRACE & DIRECT");
    if (GpuTimingsReady())
    {
        SeriesMs("RHI TOTAL", g.snap->renderer.gpuFrameMs, QR_PROFILER_SERIES_GPU_FRAME, 0, true, false);
        for (const char *p : passes)
            GpuPassByName(p);
    }

    Section("GI / VOLUMES / SKY");
    if (!g.snap->haveIdTech8)
    {
        Note("id Tech 8 timings unavailable");
        return;
    }
    GpuFlags();
    if (!g.snap->idTech8.valid)
    {
        Note("id Tech 8 timers not collected");
        return;
    }
    const QrIdTech8GpuTimings &t = g.snap->idTech8;
    PassMs("direct restir", t.directRestirMs, QR_PROFILER_SERIES_ID8, QR_PROFILER_ID8_DIRECT_RESTIR);
    PassMs("grid build", t.lightGridMs, QR_PROFILER_SERIES_ID8, QR_PROFILER_ID8_GRID_BUILD);
    PassMs("lv trace", t.lightVolumeTraceMs, QR_PROFILER_SERIES_ID8, QR_PROFILER_ID8_LV_TRACE);
    PassMs("lv shade", t.lightVolumeShadeMs, QR_PROFILER_SERIES_ID8, QR_PROFILER_ID8_LV_SHADE);
    PassMs("lv integ", t.lightVolumeIntegrateMs, QR_PROFILER_SERIES_ID8, QR_PROFILER_ID8_LV_INTEG);
    PassMs("froxels", t.froxelsMs, QR_PROFILER_SERIES_ID8, QR_PROFILER_ID8_FROXELS);
    if (g.snap->haveWater && g.snap->water.valid)
    {
        const QrWaterGpuTimings &w = g.snap->water;
        PassMs("caustics", w.waterCausticsMs, QR_PROFILER_SERIES_ID8, QR_PROFILER_ID8_WATER_CAUSTICS);
        PassMs("murk", w.waterMurkMs, QR_PROFILER_SERIES_ID8, QR_PROFILER_ID8_WATER_MURK);
        PassMs("waves", w.liquidWavesMs, QR_PROFILER_SERIES_ID8, QR_PROFILER_ID8_LIQUID_WAVES);
    }
    PassMs("fg trace", t.finalGatherMs, QR_PROFILER_SERIES_ID8, QR_PROFILER_ID8_FG_TRACE);
    PassMs("fg denoise", t.giDenoiseMs, QR_PROFILER_SERIES_ID8, QR_PROFILER_ID8_FG_DENOISE);
    PassMs("fg upscale", t.giUpscaleMs, QR_PROFILER_SERIES_ID8, QR_PROFILER_ID8_FG_UPSCALE);
    PassMs("ind spec", t.indSpecHiZMs + t.indSpecTraceMs + t.indSpecUpscaleMs, QR_PROFILER_SERIES_ID8, QR_PROFILER_ID8_IND_SPEC);
    PassMs("ssdo", t.ssdoTraceMs + t.ssdoDenoiseMs, QR_PROFILER_SERIES_ID8, QR_PROFILER_ID8_SSDO);
    PassMs("gi compose", t.streamlinedComposeMs, QR_PROFILER_SERIES_ID8, QR_PROFILER_ID8_GI_COMPOSE);
}

void TabGpuPost()
{
    const bool cpValid = g.snap->haveComposePost && g.snap->composePost.valid;
    const QrComposePostGpuTimings &cp = g.snap->composePost;

    Section("COMPOSE & PARTICLES");
    if (GpuTimingsReady())
    {
        SeriesMs("RHI TOTAL", g.snap->renderer.gpuFrameMs, QR_PROFILER_SERIES_GPU_FRAME, 0, true, false);
        GpuPassByName("particles");
        GpuPassByName("compose");
        if (cpValid)
        {
            PassMs("cmp temporal", cp.composeTemporalMs, QR_PROFILER_SERIES_COMPOSE_POST, QR_PROFILER_CP_TEMPORAL);
            PassMs("cmp atrous", cp.composeAtrousMs, QR_PROFILER_SERIES_COMPOSE_POST, QR_PROFILER_CP_ATROUS);
            PassMs("cmp overlay", cp.composeOverlayMs, QR_PROFILER_SERIES_COMPOSE_POST, QR_PROFILER_CP_OVERLAY);
            PassMs("cmp optical", cp.composeOpticalMs, QR_PROFILER_SERIES_COMPOSE_POST, QR_PROFILER_CP_OPTICAL);
        }
        else
            Note("compose subtimers unavailable");
    }

    Section("UPSCALE, POST & UI");
    if (!GpuTimingsReady())
        return;
    GpuPassByName("upscale");
    GpuPassByName("post");
    if (cpValid)
    {
        PassMs("post finish", cp.postFinishMs, QR_PROFILER_SERIES_COMPOSE_POST, QR_PROFILER_CP_POST_FINISH);
        PassMs("post copy", cp.postCopyMs, QR_PROFILER_SERIES_COMPOSE_POST, QR_PROFILER_CP_POST_COPY);
    }
    GpuPassByName("ui");
    GpuPassByName("postui");
    GpuPassByName("present");
    if (g.snap->haveIdTech8)
    {
        char st[32];
        std::snprintf(st, sizeof(st), "%.1f MiB", (double)g.snap->idTech8.framebufferAllocatedBytes / (1024.0 * 1024.0));
        Row("FB VRAM", st, nullptr, 0, kNeutral);
    }
}

void TabRaysWorld()
{
    Section("RAYS & API CALLS");
    if (g.snap->haveRenderer)
    {
        static const char *const cats[] = { "PRIMARY", "REFL/REFR", "INDIRECT", "SHADOW DIR", "SHADOW IND",
                                            "PARTICLES", "CACHE HIT", "CACHE MISS", "CACHE ACT" };
        const QrFrameStats &st = g.snap->renderer;
        Count("RAYS", st.raysTotal, kWhite);
        for (uint32_t i = 0; i < sizeof(cats) / sizeof(cats[0]) && i < QR_RAY_STATS_CATEGORY_COUNT; i++)
            Count(cats[i], st.raysPerCategory[i], kWhite);
        Count("WATER", st.raysWater, kWhite);
        Count("CALLS", st.apiCalls, kWhite);
        Count(" geometry", st.apiCallsGeometry, kWhite);
        Count(" raster", st.apiCallsRasterized, kWhite);
        Count(" lights", st.apiCallsLights, kWhite);
        Count(" other", st.apiCalls - st.apiCallsGeometry - st.apiCallsRasterized - st.apiCallsLights, kWhite);
    }
    else
        Note("the renderer reports no frame stats");

    Section("WORLD & PARTICLES");
    CounterRows(QR_PROFILER_TAB_RAYS_WORLD);
}

void DrawOverlayHeaderAndTabs(const QrProfilerSnapshot &snap, const QrProfilerOverlayDrawInfo &info)
{
    char title[64] = {};
    if (snap.haveRenderer)
        std::snprintf(title, sizeof(title), "%.1f FPS", snap.renderer.fpsX10 / 10.0f);
    else if (snap.haveReport)
        std::snprintf(title, sizeof(title), "%.1f FPS", snap.report.fps);

    if (title[0])
        ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.25f, 1.0f), "%s", title);

    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImFont     *font = g.font ? g.font : ImGui::GetFont();
    const float size = g.fontSize;
    ImGui::Dummy(ImVec2(0.0f, 2.0f * g.scale));
    for (uint32_t i = 0; i < QR_PROFILER_TAB_COUNT; i++)
        TabPill(dl, font, size, qrProfilerTabLabel((QrProfilerTab)i), i == (uint32_t)info.tab,
                i + 1 < QR_PROFILER_TAB_COUNT);
    if (info.hint && info.hint[0])
        ImGui::TextColored(ImVec4(0.62f, 0.62f, 0.62f, 1.0f), "%s", info.hint);
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0.0f, 3.0f * g.scale));
}

void DrawOverlayActiveTab(QrProfilerTab tab)
{
    switch (tab)
    {
    case QR_PROFILER_TAB_SUMMARY: TabSummary(); break;
    case QR_PROFILER_TAB_CPU_TASKS: TabCpuTasks(); break;
    case QR_PROFILER_TAB_CPU_RHI: TabCpuRhi(); break;
    case QR_PROFILER_TAB_GPU_LIGHT: TabGpuLight(); break;
    case QR_PROFILER_TAB_GPU_POST: TabGpuPost(); break;
    case QR_PROFILER_TAB_RAYS_WORLD: TabRaysWorld(); break;
    default: break;
    }
}

} // namespace

extern "C" void qrProfilerOverlayDraw(const QrProfilerOverlayDrawInfo *pInfo)
{
    const QrProfilerSnapshot *snap = qrProfilerOverlaySnapshot();
    if (!pInfo || !snap || ImGui::GetCurrentContext() == nullptr)
        return;

    g = OverlayDrawState {};
    g.snap = snap;
    qrProfilerGetConfig(&g.config);
    ChooseFonts(pInfo->fonts, 2);

    const float x = pInfo->x > 0.0f ? pInfo->x : 8.0f;
    const float y = pInfo->y > 0.0f ? pInfo->y : 8.0f;
    ImGui::SetNextWindowPos(ImVec2(x * g.scale, y * g.scale), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(pInfo->alpha > 0.0f ? pInfo->alpha : 0.68f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                                   ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoBringToFrontOnFocus;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f * g.scale, 12.0f * g.scale));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(12.0f * g.scale, 4.0f * g.scale));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.09f, 0.09f, 0.095f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.32f, 0.32f, 0.32f, 1.0f));
    ImGui::PushFont(g.font, g.fontSize);
    ImGui::Begin("##qray_profiler", nullptr, flags);

    DrawOverlayHeaderAndTabs(*snap, *pInfo);

    g.group = true;
    g.first = true;
    ImGui::BeginGroup();
    DrawOverlayActiveTab(pInfo->tab);
    ImGui::EndGroup();

    ImGui::End();
    ImGui::PopFont();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
}
