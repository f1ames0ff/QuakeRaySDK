# Feature Checklist: Diagnostics, Profiling & Shared Performance Overlay

> **Parent Guide:** [../agent-integration-guide.md](../agent-integration-guide.md) | **API Headers:** `Include/qray/profiler.h`, `Include/qray/profiler_overlay.h`, `Include/qray/qray.h` | **SDK Scope:** `qray::renderer` + `qray::profiler_overlay` | **SDK Version:** `0.94.0` (`QR_API_VERSION 1.12.0000`)

## 1. Scope & Applicability

- **What this feature provides:** Engine-neutral CPU/GPU frame profiler (`qray::profiler`), canonical scopes (`frame`, `wait`, `qrDrawFrame`), default budget thresholds (`12.5/16.67 ms` frame, `2.5/5.0 ms` pass), per-thread lock-free scope accumulation, reporting windows, atomic renderer snapshots, benchmark totals, canonical CSV formatters/recorder (`# rt_stats_dump_start ...`), and the shared 6-tab Dear ImGui performance overlay (`qray::profiler_overlay`).
- **Applies to:** Every host engine integrating `QuakeRaySDK` (Mode A clusterless C ABI / C++20 and Mode B `EditorSceneRuntime` hosts) as well as standalone `quakerayeditor`.
- **Mandatory vs. optional rule:** All `Required` rows ensure identical timing boundaries, budgets, overlay tabs, and CSV schemas across engines; `Conditional` rows apply to hosts using async end-of-frame rendering or companion subsystems (light grid, uploads, physics, audio, stains); `Optional` rows cover built-in SDK debug views.

## 2. Lifecycle & Call Order

```text
[Startup (Main Thread, Before Worker Threads Start)]
  qrProfilerInit (NULL or custom QrProfilerConfig budgets)
  -> qrProfilerRegisterScope (host SCENE / ENTITIES / UPLOAD / LOOP scopes)
  -> qrProfilerRegisterCounter (host CPU_RHI / RAYS_WORLD counters)

[Per Frame (Main Thread + Workers)]
  qrProfilerFrameBegin (windowEnabled)
  -> Set QrDrawFrameInfo::enableCpuProfiling = qrProfilerFrameCaptured()
  -> Any thread: qrProfilerBegin / qrProfilerEnd / qrProfilerSample / qrProfilerSetGauge
  -> Sync drawframe: qrProfilerRecordRenderer (&stats)
     OR Async end task: qrProfilerSubmitAsync (before dispatch)
                        -> worker: qrProfilerRecordAsync (QR_PROFILER_SCOPE_DRAWFRAME, ms, &stats)
  -> qrProfilerFrameEnd (optional pOutFrameScopeMs, capacity)
  -> qrProfilerTryPublish (intervalSeconds clamped to 0.05..0.20 s)

[Overlay & Recording (Main Thread)]
  qrProfilerOverlayUpdate (instance, enabled || recording, intervalSeconds)
  -> If sampled && recording: qrProfilerRecordSample (or host recorder)
  -> If enabled: qrProfilerOverlayDraw (&drawInfo with optional QrProfilerOverlayFonts)

[Teardown (Main Thread)]
  qrProfilerRecordStop (if active)
  -> qrProfilerShutdown (BEFORE unloading DLLs or exiting)
```

## 3. Host Implementation Contract Matrix

| ID | Sub-Feature / Behavior | SDK Inputs (Calls & Non-Zero Fields) | SDK Outputs (Drains / Queries) | Host Responsibilities & Common Stub Traps | Tier | Verification Criterion |
|---|---|---|---|---|---|---|
| `PROF-01` | Profiler Init, Canonical Scopes & Budgets | `qrProfilerInit` (`pConfig` or `NULL` for defaults `12.5/16.67 ms` frame, `2.5/5.0 ms` pass), `qrProfilerRegisterScope` | `qrProfilerFindScope`, `qrProfilerGetScopeCount`, `qrProfilerGetScopeInfo`, `qrProfilerGetConfig` | Keep canonical indices `QR_PROFILER_SCOPE_FRAME` (`0`), `QR_PROFILER_SCOPE_WAIT` (`1`), `QR_PROFILER_SCOPE_DRAWFRAME` (`2`); never duplicate budget thresholds in the host UI. | `Required` | `qrProfilerGetScopeCount() >= 3` after init and canonical indices match `0, 1, 2`. |
| `PROF-02` | Frame Bracket & CPU Profiling Enable | `qrProfilerFrameBegin`, `qrProfilerFrameEnd`, `QrDrawFrameInfo::enableCpuProfiling = qrProfilerFrameCaptured()` | `qrProfilerFrameCaptured`, optional `pOutFrameScopeMs` | Call `FrameBegin` once per host frame after waiting on any previous frame fence; always pass `qrProfilerFrameCaptured()` into `enableCpuProfiling` so renderer pass timers stay synchronized with active windows and benchmarks. | `Required` | `FRAME` scope updates every captured frame and renderer CPU pass timings populate while overlay or bench is active. |
| `PROF-03` | Canonical Host Scopes & Lock-Free Threading | `qrProfilerBegin`, `qrProfilerEnd`, `qrProfilerSample`, `qrProfilerSetGauge` | `qrProfilerGetGauge`, `qrProfilerNow` | Register all scopes and counters on the main thread **before** workers start; mark waits with `QR_PROFILER_SCOPE_NEUTRAL_BIT`, summary-excluded scopes with `QR_PROFILER_SCOPE_NO_HOTSPOT_BIT`, and loop gauges with `QR_PROFILER_SCOPE_GAUGE_BIT`. | `Required` | Multi-threaded workers accumulate without locks and merge accurately on `qrProfilerFrameEnd`. |
| `PROF-04` | Async End-of-Frame Task Transaction | `qrProfilerSubmitAsync`, `qrProfilerRecordAsync` (or sync `qrProfilerRecordRenderer`) | Pending async blocks `qrProfilerTryPublish` until recorded | Call `qrProfilerSubmitAsync` before dispatching the end task and `qrProfilerRecordAsync` inside it (pass `ms < 0.0` when unmeasured); never publish windows with an unrecorded async frame. | `Conditional` | `qrProfilerTryPublish` returns `QR_FALSE` while async work is pending and resumes immediately after `qrProfilerRecordAsync`. |
| `PROF-05` | Reporting Window & Atomic Snapshot | `qrProfilerTryPublish`, `qrProfilerCaptureSnapshot` (`instance` may be `NULL`) | `QrProfilerReport`, `QrProfilerSnapshot` (`qrGetFrameStatsEx`, `qrGetIdTech8GpuTimings`, `qrGetComposePostGpuTimings`) | Stop calling `qrGetFrameStatsEx` / `qrGetIdTech8GpuTimings` / `qrGetComposePostGpuTimings` separately for the overlay; read the single atomic `QrProfilerSnapshot` from the profiler. | `Required` | Published report `windowId` increments monotonically and snapshot captures GPU/CPU/IdTech8/ComposePost together. |
| `PROF-06` | Shared 6-Tab ImGui Performance Overlay | Link `qray::profiler_overlay`; call `qrProfilerOverlayUpdate`, `qrProfilerOverlayDraw` (`QrProfilerOverlayDrawInfo`, optional `QrProfilerOverlayFonts`), `qrProfilerOverlayReset` | `qrProfilerTabLabel`, `qrProfilerOverlaySnapshot`, `qrProfilerOverlaySeries` | Compile `qray::profiler_overlay` against the host's own Dear ImGui (`1.92.9b`); wire `Ctrl+Shift+Left/Right` and `1..6` hotkeys to switch tabs; pass empty `fonts` for dynamic default font scaling or host DPI font arrays for crisp multi-DPI rendering. | `Required` | All 6 tabs (`Summary`, `CPU Tasks`, `CPU RHI`, `GPU Light`, `GPU Post`, `Rays/World`) render identically across game host and `quakerayeditor`. |
| `PROF-07` | Host World, Particle & Companion Counters | `qrProfilerRegisterCounter`, `qrProfilerSetCounterValue`, `qrProfilerSetCounterText` | `qrProfilerGetCounterValue`, `qrProfilerGetCounterText`, `qrGetLightGridStats`, `qrGetUploadLockStats`, `QR_PhysicsCore_GetStats`, `qrAudioEfxGetStatus`, `qrGetSurfaceStainStats` | Attach host-specific telemetry (cluster counts, particles, lock contention, physics/audio/stain stats) to `QR_PROFILER_TAB_CPU_RHI` or `QR_PROFILER_TAB_RAYS_WORLD` without forking the overlay renderer. | `Conditional` | Host counters appear on the intended tab and flag non-zero warning counters in red when `QR_PROFILER_COUNTER_WARN_NONZERO_BIT` is set. |
| `PROF-08` | Standardized CSV Recording & Benchmarks | `qrProfilerBenchBegin`, `qrProfilerBenchEnd`, `qrProfilerRecordStart`, `qrProfilerRecordSample`, `qrProfilerRecordStop` | `qrProfilerBenchActive`, `qrProfilerGetBench`, `qrProfilerRecordActive`, `qrProfilerFormatColumnName`, `qrProfilerFormatStatsCsvHeader`/`Row`, `qrProfilerFormatBenchCsvHeader`/`Row` | Preserve exact `# rt_stats_dump_start ...` header and column names (`gpu.<pass>_ms`, `cpu.<scope>_ms`, `cpu.draw.<pass>_avg_ms`, `rays_*`, `calls_*`) so `analyze_bench.py` and MCP parsers stay compatible across hosts. | `Required` | Recorded stats CSV header and row column counts match 1-to-1 and parse cleanly in QuakeRay MCP `read_stats` / `compare_runs`. |
| `PROF-09` | Built-In SDK Debug Overlays | `QrDrawFrameDebugParams` (`QR_DEBUG_DRAW_STATS_BIT`, `QR_DEBUG_DRAW_PASS_STATS_BIT`) | `qrGetAdapterInfo`, `qrGetResultDescription` | Expose SDK debug views as optional developer toggles alongside `qray::profiler_overlay` without replacing the canonical 6-tab overlay. | `Optional` | Enabling SDK debug bits renders adapter and pass stats overlays with no validation errors. |
| `PROF-10` | Read-Only Telemetry Invariant & Clean Shutdown | `qrProfilerShutdown` on process exit / teardown | Reset internal scopes, counters, history, and active recorder | Never gate gameplay logic, LODs, or quality settings on profiler counters; call `qrProfilerShutdown()` before exit (or after `qrProfilerRecordStop()` if recording was active). | `Required` | Repeated `Init`/`Shutdown` cycles leave zero stale samples, dangling pointers, or active recording files. |

## 4. Common Partial / Stub Failure Modes

- **`PROF-02` (Missing `enableCpuProfiling`):** Framing `qrProfilerFrameBegin`/`End` without setting `QrDrawFrameInfo::enableCpuProfiling = qrProfilerFrameCaptured()` leaves `rendererSamples == 0` and blank `CPU RHI` pass timings.
- **`PROF-04` (Stuck Reporting Window):** Calling `qrProfilerSubmitAsync` without a guaranteed matching `qrProfilerRecordAsync` (even on error or skipped frame with `ms = -1.0`) keeps `pending > 0` and freezes published reports forever.
- **`PROF-06` (Duplicated Host Overlay):** Re-implementing a custom FPS/pass overlay instead of linking `qray::profiler_overlay` causes budget thresholds, column widths, and tab semantics to drift between engines and `quakerayeditor`.
- **`PROF-08` (Broken CSV Parser Compatibility):** Renaming `cpu.draw.*` / `gpu.*` columns or skipping `qrProfilerFormatColumnName` sanitization (spaces and slashes -> `_`) breaks automated `analyze_bench.py` and MCP `compare_runs` tooling.

## 5. Reference Host & Cross-Engine Notes

- **Reference host (Quake / id Tech 1):** See `Quake/gl_vidsdl.c` (`RT_Prof_EnsureScopes`, `RT_Prof_SyncHostOverlayData`, `RT_Prof_FrameStart`/`End`, `RT_Prof_EndTaskRecord`), `Quake/rt_stats_gui.c`, and `Quake/qr_gui.cpp` (`QR_GUI_GetOverlayFonts`), plus standalone `renderer/editor/EditorApp.cpp` (`m_showPerfOverlay`, `Ctrl+Shift+P`).
- **Cross-engine adaptations (id Tech 2 / GoldSrc / id Tech 3 / id Tech 4 / custom):**
  - **Doom 3 (id Tech 4) & synchronous hosts:** Skip `qrProfilerSubmitAsync` / `qrProfilerRecordAsync`, call `qrProfilerRecordRenderer` directly after `qrDrawFrame`, and use the built-in `qrProfilerRecordStart` / `Sample` / `Stop` recorder instead of writing a custom dump thread.
  - **Multi-DPI hosts:** Pass pre-rasterized regular + monospace font arrays in `QrProfilerOverlayFonts`; hosts with a single dynamic font (`quakerayeditor`) leave `fonts` zeroed and rely on ImGui 1.92.9b dynamic font scaling.

## 6. Agent Audit Template

Evaluate every row in Section 3 against the target host codebase and assign exactly one status per ID:
- **`PASS`**: All SDK inputs are wired with real non-stub values, all SDK outputs/drains are consumed, and host responsibilities hold across all game modules/expansions.
- **`PARTIAL`**: Core call exists, but one or more fields, scopes, async completions, or CSV compatibility guarantees are missing.
- **`STUB`**: API call is present only as a placeholder (e.g., `enableCpuProfiling = 0`, dummy/unregistered scopes, or duplicated overlay).
- **`MISSING`**: Feature is not wired in the host at all.
- **`N/A`**: Explicitly inapplicable to this engine/game (only valid for `Conditional` / `Optional` rows with justification).

```markdown
| ID | Status | Host Files / Symbols | Gap / Evidence |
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
