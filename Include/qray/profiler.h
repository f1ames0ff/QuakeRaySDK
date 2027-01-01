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

/*
 * qray::profiler -- the one CPU/GPU frame profiler shared by every QuakeRaySDK host.
 *
 * Every host measures the same way: CPU scopes accumulate into a per-thread buffer without a
 * lock, the main thread merges them once per frame under the profiler lock, and a reporting
 * window publishes the longest and the average time of every scope plus the renderer's own CPU
 * pass timings. The SDK owns the canonical scopes (frame, task-graph wait, qrDrawFrame), the
 * budgets, the snapshot of the renderer counters and the overlay history, so two engines show
 * and record directly comparable numbers.
 *
 * Threading contract (matches docs/features/diagnostics-and-profiling.md):
 *  - qrProfilerBegin / End / Sample / SetGauge: any thread, lock-free per-thread accumulation.
 *  - qrProfilerInit / Register* / FrameBegin / FrameEnd / TryPublish / Bench* / Snapshot*:
 *    main thread. Register scopes before workers start using them.
 *  - qrProfilerSubmitAsync / RecordAsync: the async end-of-frame task; the result and its
 *    completion are one locked transaction, and a pending result blocks publication.
 */

#ifndef QRAY_PROFILER_H
#define QRAY_PROFILER_H

#include <qray/qray.h>

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define QR_PROFILER_MAX_SCOPES    128u
#define QR_PROFILER_MAX_COUNTERS  64u
#define QR_PROFILER_MAX_THREADS   64u
#define QR_PROFILER_HISTORY       60u
#define QR_PROFILER_INVALID_INDEX 0xFFFFFFFFu
#define QR_PROFILER_TEXT_CAPACITY 128u

/* Canonical scopes registered by qrProfilerInit at these fixed indices. */
#define QR_PROFILER_SCOPE_FRAME     0u /* "frame": whole main-thread frame, measured by FrameBegin/FrameEnd */
#define QR_PROFILER_SCOPE_WAIT      1u /* "wait": main-thread wait for the frame task graph */
#define QR_PROFILER_SCOPE_DRAWFRAME 2u /* "qrDrawFrame": CPU time of qrDrawFrame (sync or async end task) */

/* Default budgets (ms). FRAME thresholds colour whole-frame rows, PASS thresholds every other row. */
#define QR_PROFILER_DEFAULT_FRAME_WARN_MS 12.5f
#define QR_PROFILER_DEFAULT_FRAME_CRIT_MS 16.67f
#define QR_PROFILER_DEFAULT_PASS_WARN_MS  2.5f
#define QR_PROFILER_DEFAULT_PASS_CRIT_MS  5.0f
#define QR_PROFILER_DEFAULT_WINDOW_SEC    0.2f
#define QR_PROFILER_MIN_WINDOW_SEC        0.05f
#define QR_PROFILER_MAX_WINDOW_SEC        0.2f

typedef uint32_t QrProfilerScope;
typedef uint32_t QrProfilerCounter;

/* Where a host scope is shown; the overlay layout is the same on every host. */
typedef enum QrProfilerGroup QR_ENUM_UINT32
{
    QR_PROFILER_GROUP_FRAME = 0,    /* canonical frame scopes */
    QR_PROFILER_GROUP_LOOP = 1,     /* host loop totals (gauges): summary frame-budget block */
    QR_PROFILER_GROUP_SCENE = 2,    /* "CPU Tasks" tab, "SCENE & WORLD" */
    QR_PROFILER_GROUP_ENTITIES = 3, /* "CPU Tasks" tab, "ENTITIES & FX" */
    QR_PROFILER_GROUP_UPLOAD = 4,   /* "CPU RHI" tab, "UPLOAD & PACK SLOTS" */
    QR_PROFILER_GROUP_COUNT
} QrProfilerGroup;

typedef enum QrProfilerScopeFlagBits
{
    QR_PROFILER_SCOPE_NEUTRAL_BIT = 1u << 0,      /* never budget-coloured (waits) */
    QR_PROFILER_SCOPE_FRAME_BUDGET_BIT = 1u << 1, /* coloured against the frame budget */
    QR_PROFILER_SCOPE_NO_HOTSPOT_BIT = 1u << 2,   /* excluded from the summary hotspot list */
    QR_PROFILER_SCOPE_GAUGE_BIT = 1u << 3,        /* value set with qrProfilerSetGauge, not accumulated */
} QrProfilerScopeFlagBits;
typedef QrFlags QrProfilerScopeFlags;

typedef struct QrProfilerScopeInfo
{
    const char          *name;  /* stable machine name (CSV / dump column); copied */
    const char          *label; /* overlay label; NULL uses name; copied */
    QrProfilerGroup      group;
    QrProfilerScopeFlags flags;
} QrProfilerScopeInfo;

/* Overlay tabs, identical on every host. */
typedef enum QrProfilerTab QR_ENUM_UINT32
{
    QR_PROFILER_TAB_SUMMARY = 0,
    QR_PROFILER_TAB_CPU_TASKS = 1,
    QR_PROFILER_TAB_CPU_RHI = 2,
    QR_PROFILER_TAB_GPU_LIGHT = 3,
    QR_PROFILER_TAB_GPU_POST = 4,
    QR_PROFILER_TAB_RAYS_WORLD = 5,
    QR_PROFILER_TAB_COUNT
} QrProfilerTab;

typedef enum QrProfilerCounterFlagBits
{
    QR_PROFILER_COUNTER_WARN_NONZERO_BIT = 1u << 0, /* red when the value is non-zero */
    QR_PROFILER_COUNTER_TEXT_BIT = 1u << 1,         /* shows the text set with qrProfilerSetCounterText */
    QR_PROFILER_COUNTER_NOTE_BIT = 1u << 2,         /* drawn as a dim note line (text only) */
    QR_PROFILER_COUNTER_WHITE_BIT = 1u << 3,        /* white instead of neutral grey */
} QrProfilerCounterFlagBits;
typedef QrFlags QrProfilerCounterFlags;

/* Host counter rows appended to a tab: CPU_RHI after the upload scopes, RAYS_WORLD in
   "WORLD & PARTICLES". */
typedef struct QrProfilerCounterInfo
{
    const char            *name;  /* copied */
    const char            *label; /* NULL uses name; copied */
    QrProfilerTab          tab;
    QrProfilerCounterFlags flags;
} QrProfilerCounterInfo;

typedef struct QrProfilerConfig
{
    float frameWarnMs; /* <= 0 -> QR_PROFILER_DEFAULT_* */
    float frameCritMs;
    float passWarnMs;
    float passCritMs;
} QrProfilerConfig;

/* One published reporting window. */
typedef struct QrProfilerReport
{
    QrBool32 valid;
    uint32_t windowId;
    uint32_t frames;
    float    fps;
    uint32_t scopeCount;
    float    maxMs[QR_PROFILER_MAX_SCOPES];     /* longest single sample (or per-frame merge) in the window */
    float    averageMs[QR_PROFILER_MAX_SCOPES]; /* window sum / frames */
    float    rendererAverageMs[QR_CPU_PASS_COUNT];
    float    rendererMaxMs[QR_CPU_PASS_COUNT];
    uint32_t rendererSamples;
} QrProfilerReport;

/* Totals of a benchmark run (qrProfilerBenchBegin .. qrProfilerBenchEnd). */
typedef struct QrProfilerBench
{
    QrBool32 active;
    uint32_t frames;
    double   seconds;
    double   sumMs[QR_PROFILER_MAX_SCOPES];
    double   maxMs[QR_PROFILER_MAX_SCOPES];
} QrProfilerBench;

/* Everything the overlay, a dump and a recorder read, taken in one go. */
typedef struct QrProfilerSnapshot
{
    QrBool32                haveRenderer;
    QrFrameStats            renderer;
    QrBool32                haveIdTech8;
    QrIdTech8GpuTimings     idTech8;
    QrBool32                haveComposePost;
    QrComposePostGpuTimings composePost;
    QrBool32                haveWater;
    QrWaterGpuTimings       water;
    QrBool32                haveReport;
    QrProfilerReport        report;
    float                   gaugeMs[QR_PROFILER_MAX_SCOPES];
} QrProfilerSnapshot;

/* ---- lifetime & registry (main thread) ---- */
void            qrProfilerInit(const QrProfilerConfig *pConfig); /* idempotent; registers the canonical scopes */
void            qrProfilerShutdown(void);
void            qrProfilerGetConfig(QrProfilerConfig *pOutConfig);
QrProfilerScope qrProfilerRegisterScope(const QrProfilerScopeInfo *pInfo); /* same name -> same index */
QrProfilerScope qrProfilerFindScope(const char *name);
uint32_t        qrProfilerGetScopeCount(void);
QrBool32        qrProfilerGetScopeInfo(QrProfilerScope scope, QrProfilerScopeInfo *pOutInfo);

QrProfilerCounter qrProfilerRegisterCounter(const QrProfilerCounterInfo *pInfo);
uint32_t          qrProfilerGetCounterCount(void);
QrBool32          qrProfilerGetCounterInfo(QrProfilerCounter counter, QrProfilerCounterInfo *pOutInfo);
void              qrProfilerSetCounterValue(QrProfilerCounter counter, uint64_t value);
void              qrProfilerSetCounterText(QrProfilerCounter counter, const char *text);
uint64_t          qrProfilerGetCounterValue(QrProfilerCounter counter);
void              qrProfilerGetCounterText(QrProfilerCounter counter, char *pOut, uint32_t capacity);

/* ---- measurement (any thread) ---- */
double qrProfilerNow(void);   /* monotonic seconds */
double qrProfilerBegin(void); /* 0 while this frame is not captured */
void   qrProfilerEnd(QrProfilerScope scope, double start);
void   qrProfilerSample(QrProfilerScope scope, double ms);
void   qrProfilerSetGauge(QrProfilerScope scope, float ms);
float  qrProfilerGetGauge(QrProfilerScope scope);

/* ---- frame & window (main thread) ---- */
/* windowEnabled: the overlay/dump wants reports. A bench run captures regardless. Toggling
   windowEnabled resets the window. */
void     qrProfilerFrameBegin(QrBool32 windowEnabled);
QrBool32 qrProfilerFrameCaptured(void);
/* Merges every thread's buffer, adds the frame time to QR_PROFILER_SCOPE_FRAME and closes the
   frame. pOutFrameMs (optional) receives the summed ms of every scope for this frame. */
void     qrProfilerFrameEnd(double *pOutFrameScopeMs, uint32_t capacity);
/* Records a renderer CPU pass sample (synchronous drawframe path). */
void     qrProfilerRecordRenderer(const QrFrameStats *pStats);
/* Async end task: SubmitAsync before handing the frame to the task, RecordAsync from the task
   with its measured scope time (ms < 0: not measured) and optional renderer stats. */
void     qrProfilerSubmitAsync(void);
void     qrProfilerRecordAsync(QrProfilerScope scope, double ms, const QrFrameStats *pStats);
/* Publishes a report when the window is closed, nothing is pending and intervalSeconds
   (clamped to QR_PROFILER_MIN/MAX_WINDOW_SEC) has elapsed. */
QrBool32 qrProfilerTryPublish(float intervalSeconds);
void     qrProfilerGetReport(QrProfilerReport *pOutReport);

/* ---- benchmark run (main thread) ---- */
void     qrProfilerBenchBegin(void);
void     qrProfilerBenchEnd(void);
QrBool32 qrProfilerBenchActive(void);
void     qrProfilerGetBench(QrProfilerBench *pOutBench);

/* ---- snapshot & overlay history (main thread) ---- */
/* Reads the renderer counters (instance may be NULL), the latest report and the gauges. */
void qrProfilerCaptureSnapshot(QrInstance instance, QrProfilerSnapshot *pOutSnapshot);
/* Overlay sampling: when due (or forced), captures a snapshot into the shared overlay state and
   pushes the history series. Returns QR_TRUE when a new sample was taken. */
QrBool32 qrProfilerOverlayUpdate(QrInstance instance, QrBool32 enabled, float intervalSeconds);
/* Pushes an externally captured snapshot into the overlay state and history (tests, replays). */
void     qrProfilerOverlayPushSnapshot(const QrProfilerSnapshot *pSnapshot);
void     qrProfilerOverlayReset(void);
const QrProfilerSnapshot *qrProfilerOverlaySnapshot(void); /* NULL before the first sample */

/* Overlay tab labels ("[1] Summary" ...). */
const char *qrProfilerTabLabel(QrProfilerTab tab);

/* Grouped id Tech 8 and compose/post sub-timers kept as overlay history series. */
typedef enum QrProfilerId8Series QR_ENUM_UINT32
{
    QR_PROFILER_ID8_DIRECT_RESTIR = 0,
    QR_PROFILER_ID8_GRID_BUILD,
    QR_PROFILER_ID8_LV_TRACE,
    QR_PROFILER_ID8_LV_SHADE,
    QR_PROFILER_ID8_LV_INTEG,
    QR_PROFILER_ID8_FROXELS,
    QR_PROFILER_ID8_FG_TRACE,
    QR_PROFILER_ID8_FG_DENOISE,
    QR_PROFILER_ID8_FG_UPSCALE,
    QR_PROFILER_ID8_IND_SPEC, /* HiZ + trace + upscale */
    QR_PROFILER_ID8_SSDO,     /* trace + denoise */
    QR_PROFILER_ID8_GI_COMPOSE,
    QR_PROFILER_ID8_WATER_CAUSTICS,
    QR_PROFILER_ID8_WATER_MURK,
    QR_PROFILER_ID8_LIQUID_WAVES,
    QR_PROFILER_ID8_COUNT
} QrProfilerId8Series;

typedef enum QrProfilerComposeSeries QR_ENUM_UINT32
{
    QR_PROFILER_CP_TEMPORAL = 0,
    QR_PROFILER_CP_ATROUS,
    QR_PROFILER_CP_OVERLAY,
    QR_PROFILER_CP_OPTICAL,
    QR_PROFILER_CP_POST_FINISH,
    QR_PROFILER_CP_POST_COPY,
    QR_PROFILER_CP_COUNT
} QrProfilerComposeSeries;

typedef enum QrProfilerSeriesKind QR_ENUM_UINT32
{
    QR_PROFILER_SERIES_GPU_FRAME = 0, /* index ignored */
    QR_PROFILER_SERIES_GPU_PASS,      /* index < QR_GPU_PASS_COUNT */
    QR_PROFILER_SERIES_ID8,           /* index < QR_PROFILER_ID8_COUNT */
    QR_PROFILER_SERIES_COMPOSE_POST,  /* index < QR_PROFILER_CP_COUNT */
    QR_PROFILER_SERIES_CPU_FRAME,
    QR_PROFILER_SERIES_CPU_MAIN,      /* frame - wait */
    QR_PROFILER_SERIES_CPU_WAIT,
    QR_PROFILER_SERIES_DRAW_MAX,
    QR_PROFILER_SERIES_DRAW_AVG,
    QR_PROFILER_SERIES_RENDERER_CPU,  /* index < QR_CPU_PASS_COUNT (window max) */
    QR_PROFILER_SERIES_SCOPE,         /* index < scope count (window max, or gauge) */
    QR_PROFILER_SERIES_DYN_BLAS_MS,
    QR_PROFILER_SERIES_KIND_COUNT
} QrProfilerSeriesKind;

/* Oldest-first overlay history (at most QR_PROFILER_HISTORY samples). Returns the count. */
uint32_t qrProfilerOverlaySeries(QrProfilerSeriesKind kind, uint32_t index, const float **ppOutSamples);

/* ---- canonical CSV formatting & built-in recorder ---- */
void     qrProfilerFormatColumnName(const char *name, char *pOut, uint32_t capacity);
uint32_t qrProfilerFormatStatsCsvHeader(char *pOut, uint32_t capacity);
uint32_t qrProfilerFormatStatsCsvRow(double timeSec, const QrProfilerSnapshot *pSnap, char *pOut, uint32_t capacity);
uint32_t qrProfilerFormatBenchCsvHeader(char *pOut, uint32_t capacity);
typedef struct QrProfilerBenchCsvRowInfo
{
    uint32_t                       frameIndex;
    double                         timeMs;
    double                         intervalMs;
    const double                  *pFrameScopeMs;
    uint32_t                       scopeCount;
    const QrFrameStats            *pRenderer;
    const QrComposePostGpuTimings *pComposePost;
} QrProfilerBenchCsvRowInfo;

uint32_t qrProfilerFormatBenchCsvRow(const QrProfilerBenchCsvRowInfo *pInfo, char *pOut, uint32_t capacity);

QrBool32 qrProfilerRecordStart(const char *filePath, float intervalSeconds);
void     qrProfilerRecordSample(const QrProfilerSnapshot *pSnap, double timeSec);
QrBool32 qrProfilerRecordStop(void);
QrBool32 qrProfilerRecordActive(void);

#ifdef __cplusplus
}
#endif

#endif /* QRAY_PROFILER_H */
