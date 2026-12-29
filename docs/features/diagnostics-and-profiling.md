# Feature Checklist: Diagnostics, Profiling & Shared Performance Overlay

> **Parent Guide:** [../agent-integration-guide.md](../agent-integration-guide.md) | **API Headers:** `Include/qray/profiler.h`, `Include/qray/profiler_overlay.h`, `Include/qray/qray.h` | **SDK Scope:** `qray::renderer` + `qray::profiler_overlay` | **SDK Version:** `0.94.0` (`QR_API_VERSION 1.12.0000`)

## 1. Scope, Applicability & Mode A vs Mode B Ownership

- **What this feature provides:** Engine-neutral CPU/GPU frame profiler (`qray::profiler`), canonical scopes (`frame`, `wait`, `qrDrawFrame`), unified frame/pass budgets (`12.5/16.67 ms` frame, `2.5/5.0 ms` pass), lock-free per-thread scope accumulation, reporting windows, atomic GPU/CPU snapshots, benchmark totals, canonical CSV formatters/recorder (`# rt_stats_dump_start ...`), and the shared 6-tab Dear ImGui performance overlay (`qray::profiler_overlay`).
- **Applies to:** Every host engine integrating `QuakeRaySDK` (both `Mode A` and `Mode B`), as well as standalone `quakerayeditor`.
- **Mode A vs Mode B ownership:**
  - **Identical in Mode A and Mode B:** `quakerayeditor` already wires `qray::profiler` and `qray::profiler_overlay` (`Ctrl+Shift+P`), and **every game host executable MUST wire `PROF-01`..`PROF-10` in its own main/render loop** so performance measurements, ImGui tabs, budgets, and CSV dumps are 100% identical across all hosts!

## 2. Lifecycle & Exact Call Order

```text
[Startup (Main Thread, BEFORE Spawning Worker Threads!)]
  qrProfilerInit(nullptr) (or custom QrProfilerConfig)
  -> qrProfilerRegisterScope(...)   (host CPU producer scopes: scene, entities, upload, audio, physics)
  -> qrProfilerRegisterCounter(...) (host CPU_RHI / RAYS_WORLD telemetry counters)

[Per Frame (Main Thread + Worker Threads)]
  1. qrProfilerFrameBegin(overlayEnabled || qrProfilerBenchActive() || qrProfilerRecordActive())
  2. Set QrDrawFrameInfo::enableCpuProfiling = qrProfilerFrameCaptured()
  3. On main or worker threads:
       const double tStart = qrProfilerBegin(); ... qrProfilerEnd(scopeId, tStart);
       (or qrProfilerSample(scopeId, elapsedMs) / qrProfilerSetGauge(scopeId, gaugeMs))
  4. Record renderer stats:
       - Synchronous draw thread: qrDrawFrame -> qrGetFrameStatsEx -> qrProfilerRecordRenderer(&stats)
       - Async end-of-frame worker: qrProfilerSubmitAsync() BEFORE dispatch ->
           worker calls qrProfilerRecordAsync(QR_PROFILER_SCOPE_DRAWFRAME, drawMs, &stats)
  5. Update host counters: qrProfilerSetCounterValue / qrProfilerSetCounterText
  6. qrProfilerFrameEnd(outFrameScopeMs, capacity)
  7. qrProfilerTryPublish(0.10)

[Overlay & CSV Recording (Main Thread ImGui Pass)]
  const QrBool32 sampled = qrProfilerOverlayUpdate(instance, overlayEnabled || qrProfilerRecordActive(), 0.10);
  if (sampled && qrProfilerRecordActive()) qrProfilerRecordSample(simTimeSeconds);
  if (overlayEnabled) qrProfilerOverlayDraw(&overlayDrawInfo);

[Teardown (Main Thread)]
  if (qrProfilerRecordActive()) qrProfilerRecordStop();
  qrProfilerShutdown();
```

## 3. Host Implementation Contract Matrix

| ID | Sub-Feature / Behavior | SDK Inputs (Exact Calls, Structs & Non-Zero Fields) | SDK Outputs (Drains / Queries) | Host Responsibilities & Common Stub Traps | Tier | Verification Criterion |
|---|---|---|---|---|---|---|
| `PROF-01` | Profiler Init, Canonical Scopes & Unified Budgets | `qrProfilerInit` (`QrProfilerConfig` or `nullptr` for canonical `12.5/16.67 ms` frame & `2.5/5.0 ms` pass budgets), `qrProfilerRegisterScope` (`QrProfilerScopeInfo`) | `qrProfilerFindScope`, `qrProfilerGetScopeCount`, `qrProfilerGetScopeInfo`, `qrProfilerGetConfig` | Preserve canonical indices `QR_PROFILER_SCOPE_FRAME` (`0`), `QR_PROFILER_SCOPE_WAIT` (`1`), and `QR_PROFILER_SCOPE_DRAWFRAME` (`2`); never hardcode competing ms budget constants in host UI code. | `Required` | `qrProfilerGetScopeCount() >= 3` after init and canonical scope IDs `0, 1, 2` match across all hosts. |
| `PROF-02` | Frame Bracket & `enableCpuProfiling` Coupling | `qrProfilerFrameBegin`, `qrProfilerFrameEnd`, `QrDrawFrameInfo::enableCpuProfiling = qrProfilerFrameCaptured()` | `qrProfilerFrameCaptured`, per-frame scope totals | Call `qrProfilerFrameBegin` once per host frame after any previous-frame fence wait; **always** wire `drawInfo.enableCpuProfiling = qrProfilerFrameCaptured()` — leaving `enableCpuProfiling == 0` produces blank `0.00 ms` `CPU RHI` pass timings! | `Required` | `FRAME` time updates every captured frame and `CPU RHI` pass breakdown populates whenever overlay, recording, or bench is active. |
| `PROF-03` | Lock-Free Multi-Threaded Host Scope Timing | `qrProfilerBegin`, `qrProfilerEnd`, `qrProfilerSample`, `qrProfilerSetGauge` | `qrProfilerGetGauge`, `qrProfilerNow` | Register all scopes and counters on the main thread **before** workers start; tag fence/sleep waits with `QR_PROFILER_SCOPE_NEUTRAL_BIT`, non-hotspot wrappers with `QR_PROFILER_SCOPE_NO_HOTSPOT_BIT`, and loop gauges with `QR_PROFILER_SCOPE_GAUGE_BIT`. | `Required` | Task workers record timings lock-free and merge into the frame report on `qrProfilerFrameEnd` with zero data races. |
| `PROF-04` | Synchronous vs Async `qrDrawFrame` Recording | Sync: `qrProfilerRecordRenderer`; Async worker: `qrProfilerSubmitAsync` (before dispatch) + `qrProfilerRecordAsync` (on completion, even on skipped/error frames with `ms = -1.0`) | Pending async gate on `qrProfilerTryPublish` | Every `qrProfilerSubmitAsync` call **MUST** be paired with `qrProfilerRecordAsync` (even on early-exit frames!), otherwise `qrProfilerTryPublish` waits forever for the unrecorded async transaction! | `Conditional` | `qrDrawFrame` CPU/GPU stats land in the exact matching frame window on both sync and task-graph hosts. |
| `PROF-05` | Window Publishing & Atomic Renderer Snapshot | `qrProfilerTryPublish`, `qrProfilerCaptureSnapshot` | `qrProfilerGetReport` (`QrProfilerReport`), `QrProfilerSnapshot` (bundles `qrGetFrameStatsEx`, `qrGetIdTech8GpuTimings`, `qrGetComposePostGpuTimings`, `qrGetWaterGpuTimings` / `QrWaterGpuTimings`) | Read renderer timings through `QrProfilerSnapshot` / `qrProfilerOverlaySnapshot` instead of polling `qrGetFrameStatsEx`, `qrGetIdTech8GpuTimings`, `qrGetComposePostGpuTimings`, and `qrGetWaterGpuTimings` at mismatched points in the frame. | `Required` | `QrProfilerReport::windowId` advances smoothly (`50..200 ms` cadence) with coherent CPU+GPU snapshots. |
| `PROF-06` | Shared 6-Tab Dear ImGui Overlay (`qray::profiler_overlay`) | Link `qray::profiler_overlay`; call `qrProfilerOverlayUpdate`, `qrProfilerOverlayDraw` (`QrProfilerOverlayDrawInfo`, `QrProfilerOverlayFonts`), `qrProfilerOverlayReset`, optional `qrProfilerOverlayPushSnapshot` | `qrProfilerTabLabel`, `qrProfilerOverlaySnapshot`, `qrProfilerOverlaySeries` | NEVER write a custom host ImGui FPS/pass table — link `qray::profiler_overlay` compiled against the host's Dear ImGui (`1.92.9b`); wire tab switching (`1..6` / `Ctrl+Shift+Left/Right`); pass zeroed `QrProfilerOverlayFonts` for automatic dynamic font scaling or DPI font arrays. | `Required` | All 6 tabs (`Summary`, `CPU Tasks`, `CPU RHI`, `GPU Light`, `GPU Post`, `Rays/World`) render identically in game and `quakerayeditor`. |
| `PROF-07` | Host World, Lock, Physics, Audio & Stain Telemetry Counters | `qrProfilerRegisterCounter` (`QrProfilerCounterInfo`), `qrProfilerSetCounterValue`, `qrProfilerSetCounterText` | `qrProfilerGetCounterCount`, `qrProfilerGetCounterInfo`, `qrProfilerGetCounterValue`, `qrProfilerGetCounterText` | Feed `qrGetLightGridStats`, `qrGetUploadLockStats`, `QR_PhysicsCore_GetStats`, `qrAudioEfxGetStatus`, `qrGetSurfaceStainStats`, and entity/particle counts into registered counters on `QR_PROFILER_TAB_CPU_RHI` or `QR_PROFILER_TAB_RAYS_WORLD` (`QR_PROFILER_COUNTER_WARN_NONZERO_BIT` for drop/overflow counters). | `Conditional` | Subsystem telemetry appears cleanly in the shared overlay and highlights overflow/ contention warnings in red. |
| `PROF-08` | Canonical CSV Stats Recorder & Benchmark Formatters | `qrProfilerBenchBegin`, `qrProfilerBenchEnd`, `qrProfilerRecordStart`, `qrProfilerRecordSample`, `qrProfilerRecordStop` | `qrProfilerBenchActive`, `qrProfilerGetBench` (`QrProfilerBench`), `qrProfilerRecordActive`, `qrProfilerFormatColumnName`, `qrProfilerFormatStatsCsvHeader`, `qrProfilerFormatStatsCsvRow`, `qrProfilerFormatBenchCsvHeader`, `qrProfilerFormatBenchCsvRow` (`QrProfilerBenchCsvRowInfo`) | Use the SDK's `# rt_stats_dump_start ...` CSV formatters/recorder so column names (`gpu.<pass>_ms`, `cpu.<scope>_ms`, `cpu.draw.<pass>_avg_ms`, `rays_*`, `calls_*`) parse without edits in `analyze_bench.py` and QuakeRay MCP `read_stats` / `read_benchmarks` / `compare_runs`. | `Required` | Stats dumps and benchmark CSVs have matching header/row column counts and load cleanly in analysis tools. |
| `PROF-09` | Optional Built-In SDK Raster Debug Views | `QrDrawFrameDebugParams` (`QR_DEBUG_DRAW_STATS_BIT`, `QR_DEBUG_DRAW_PASS_STATS_BIT`) | `qrGetAdapterInfo`, `qrGetResultDescription` | Keep SDK raster debug flags available as optional low-level developer cvars without replacing `qray::profiler_overlay`. | `Optional` | Toggling SDK debug flags renders without Vulkan validation errors. |
| `PROF-10` | Read-Only Telemetry Rule & Clean Teardown | `qrProfilerRecordStop` (if active) -> `qrProfilerShutdown` before process exit | Flushed CSV file & freed profiler state | Never branch gameplay physics, AI, or rendering quality automatically off profiler counters; call `qrProfilerShutdown` cleanly on exit. | `Required` | Clean exit flushes open CSV dumps and passes leak/sanitizer checks across repeated init/shutdown tests. |

## 4. Copy-Paste Minimal Wiring Snippets

### Complete Synchronous Host Frame + 6-Tab ImGui Overlay Wiring

```cpp
#include <qray/profiler.h>
#include <qray/profiler_overlay.h>

// 1. Startup (main thread, BEFORE worker threads launch):
qrProfilerInit(nullptr);
QrProfilerScopeInfo entScope = {};
entScope.name = "entities";
entScope.label = "Entities & Skinning";
const QrProfilerScope gScopeEntities = qrProfilerRegisterScope(&entScope);

QrProfilerCounterInfo ragCounter = {};
ragCounter.name = "phys.ragdolls";
ragCounter.label = "Active Ragdolls";
ragCounter.tab = QR_PROFILER_TAB_RAYS_WORLD;
const QrProfilerCounter gCntRagdolls = qrProfilerRegisterCounter(&ragCounter);

// 2. Per-frame bracket (main thread):
const QrBool32 captureActive = (showPerfOverlay || qrProfilerBenchActive() || qrProfilerRecordActive())
                                   ? QR_TRUE : QR_FALSE;
qrProfilerFrameBegin(captureActive);

const double tEntities = qrProfilerBegin();
UploadDynamicEntitiesAndRagdolls();
qrProfilerEnd(gScopeEntities, tEntities);

drawInfo.enableCpuProfiling = qrProfilerFrameCaptured(); // MANDATORY!
const double tDraw = qrProfilerBegin();
qrDrawFrame(instance, &drawInfo);
qrProfilerEnd(QR_PROFILER_SCOPE_DRAWFRAME, tDraw);

QrFrameStats stats = {};
qrGetFrameStatsEx(instance, &stats);
qrProfilerRecordRenderer(&stats);

qrProfilerSetCounterValue(gCntRagdolls, static_cast<uint64_t>(activeRagdollCount));
qrProfilerFrameEnd(nullptr, 0);
qrProfilerTryPublish(0.10f);

// 3. Inside Dear ImGui frame (between ImGui::NewFrame and ImGui::Render):
if (qrProfilerOverlayUpdate(instance, captureActive, 0.10f) && qrProfilerRecordActive())
{
    qrProfilerRecordSample(simTimeSeconds);
}
if (showPerfOverlay)
{
    QrProfilerOverlayDrawInfo ov = {};
    ov.tab = currentOverlayTab; // QR_PROFILER_TAB_SUMMARY .. QR_PROFILER_TAB_RAYS_WORLD
    ov.hint = "Ctrl+Shift+Left/Right or 1..6: switch tab";
    qrProfilerOverlayDraw(&ov);
}
```

> **Units check on `qrProfilerNow` vs `qrProfilerSample`:** `qrProfilerNow()` returns **seconds**, whereas `qrProfilerSample(scope, ms)` and `qrProfilerSetGauge(scope, ms)` take **milliseconds** (`(qrProfilerNow() - t0) * 1000.0`). Prefer `const double t = qrProfilerBegin(); ... qrProfilerEnd(scope, t);`, which converts to milliseconds automatically and returns `0` with zero clock overhead on uncaptured frames!

## 5. Critical Invariants, Forbidden Shortcuts & No-Op Fields

- **FORBIDDEN:** Leaving `QrDrawFrameInfo::enableCpuProfiling = QR_FALSE` while `qrProfilerFrameCaptured()` is `QR_TRUE` (breaks all `CPU RHI` pass timings).
- **FORBIDDEN:** Writing a custom host ImGui FPS/telemetry window instead of linking `qray::profiler_overlay` (`qrProfilerOverlayDraw`).
- **FORBIDDEN:** Passing raw seconds from `qrProfilerNow()` into `qrProfilerSample` without multiplying by `1000.0` (prefer `qrProfilerBegin` / `qrProfilerEnd` to avoid unit mistakes!).
- **FORBIDDEN:** Calling `qrProfilerRegisterScope` or `qrProfilerRegisterCounter` from worker threads while frames are in flight.
- **FORBIDDEN:** Calling `qrProfilerSubmitAsync` without guaranteeing `qrProfilerRecordAsync` runs on every code path (including minimized/error frames).

## 6. Reference Host Files & Cross-Engine Notes

- **Reference host (Quake / id Tech 1) & Editor:** See `Quake/gl_vidsdl.c`, `Quake/rt_stats_gui.c`, `Quake/qr_gui.cpp`, `tests/gui_draw_tests.cpp`, `renderer/editor/EditorApp.cpp`, and `renderer/Tests/ProfilerTests.cpp`.
- **Cross-engine adaptations:**
  - **Synchronous hosts (Doom 3, Quake 2, GoldSrc, Q3):** Use `qrProfilerRecordRenderer(&stats)` right after `qrDrawFrame` + `qrGetFrameStatsEx`, and use the built-in `qrProfilerRecordStart` / `qrProfilerRecordSample` / `qrProfilerRecordStop` CSV recorder rather than duplicating file-writer threads.

## 7. Agent Audit Template

Evaluate every row in Section 3 against the target host codebase and assign exactly one status per ID (every `PASS` MUST cite exact `file:line` evidence):
- **`PASS`**: `qray::profiler` + `qray::profiler_overlay` are linked, `enableCpuProfiling = qrProfilerFrameCaptured()`, all 6 tabs render, host subsystem counters populate, and CSV dumps match `# rt_stats_dump_start`.
- **`PARTIAL`**: Overlay draws, but `enableCpuProfiling`, CSV recording, benchmark hooks, or subsystem counters (`PROF-07`) are missing.
- **`STUB`**: Custom host FPS counter used instead of `qray::profiler_overlay`, or `enableCpuProfiling` hardcoded to `0`.
- **`MISSING`**: `qray::profiler` / `qray::profiler_overlay` is not wired in the host.
- **`N/A`**: Explicitly inapplicable (`Conditional` / `Optional` rows only, with justification).

```markdown
| ID | Status | Host Files / Symbols (`file:line`) | Gap / Evidence |
|---|---|---|---|
| `PROF-01` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `PROF-02` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `PROF-03` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `PROF-04` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `PROF-05` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `PROF-06` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `PROF-07` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `PROF-08` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `PROF-09` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `PROF-10` | PASS / PARTIAL / STUB / MISSING | ... | ... |
```
