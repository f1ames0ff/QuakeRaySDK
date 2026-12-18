# Feature Checklist: Upscaling (FSR 3 / FSR 4), Frame Generation, HDR & Async Readback

> **Parent Guide:** [../agent-integration-guide.md](../agent-integration-guide.md) | **API Headers:** `Include/qray/qray.h` | **SDK Scope:** `qray::renderer` + runtime FidelityFX providers | **SDK Version:** `0.93.0` (`QR_API_VERSION 1.12.0000`)

## 1. Scope & Applicability

- **What this feature provides:** Dynamic upscaling (`Linear`, `Nearest`, `AMD FSR 3`, `NVIDIA DLSS`, `AMD FSR 4` ML), sharpening (`None`, `Naive`, `AMD CAS`), AMD Frame Generation (`FSR3` analytical and `FSR4` ML), HDR swapchain output, and non-blocking GPU-to-CPU asynchronous screenshot/capture readback.
- **Applies to:** Every host application (`UPS-01`, `UPS-04`..`UPS-06` apply to all; Frame Generation and HDR are `Conditional`/`Optional`).
- **Mandatory vs. optional rule:** Dynamic cross-platform availability querying (never OS-hardcoding `#ifndef _WIN32` stubs) and safe async readback + screenshot filename sanitization are `Required`.

## 2. Lifecycle & Call Order

```text
[Build & Packaging]
  Zero link-time FidelityFX dependency -> stage libamd_fidelityfx_vk.so / amd_fidelityfx_vk.dll
  (+ optional signed FSR 4 loader/upscaler/FG add-on) in <exe>/, <exe>/ffx/, or $QRAY_FFX_DIR

[UI / Runtime Settings Query]
  qrIsRenderUpscaleTechniqueAvailable(instance, tech)  -> Gate menu choices dynamically (BOTH Win & Linux!)
  qrIsFrameGenerationAvailable(instance, mode)        -> Gate FG 3 / FG 4 cleanly (no silent fallback)
  qrGetHdrDisplayStatus(instance, &hdrStatus)         -> Reflect active HDR display capability

[Per Frame]
  qrSetFrameGeneration(instance, &fgInfo)             -> When changed (recreates swapchain next frame!)
  If FG active -> enforce QR_PRESENT_MODE_VSYNC in qrStartFrame!
  qrSetHdrDisplay(instance, &hdrInfo)                 -> When HDR settings change
  Populate QrDrawFrameRenderResolutionParams in QrDrawFrameInfo -> qrDrawFrame

[Async Screenshot / Capture]
  On capture request: qrGetFrameReadbackRequirements -> allocate persistent buffer
  -> qrRequestFrameReadback -> pump frames (qrStartFrame + qrDrawFrame) while polling
     qrGetFrameReadbackStatus -> on done: vertically flip rows if GL-style writer, sanitize path, write
  -> Keep buffer alive until done == QR_TRUE or AFTER qrDestroyInstance!
```

## 3. Host Implementation Contract Matrix

| ID | Sub-Feature / Behavior | SDK Inputs (Calls & Non-Zero Fields) | SDK Outputs (Drains / Queries) | Host Responsibilities & Common Stub Traps | Tier | Verification Criterion |
|---|---|---|---|---|---|---|
| `UPS-01` | Dynamic Upscaler Availability & FFX Packaging | `QrDrawFrameRenderResolutionParams` (`upscaleTechnique`, `sharpenTechnique`, `resolutionMode`, `customRenderSize`, `pPixelizedRenderSize`), stage `libamd_fidelityfx_vk.so` / `amd_fidelityfx_vk.dll` (+ optional FSR 4 binaries in `<exe>/ffx/` or `$QRAY_FFX_DIR`) | `qrIsRenderUpscaleTechniqueAvailable` (query EVERY mode dynamically!) | **Forbidden trap:** NEVER hardcode `#ifndef _WIN32` stubs returning `"Not available on Linux"` for `QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR4` — Linux native ML upscaler providers are supported via `FfxApiLoader`! Never force `DT_NEEDED` link dependency against `libamd_fidelityfx_vk.so`. | `Required` | Menu accurately detects FSR 3 / FSR 4 / DLSS / CAS at runtime on both Windows and Linux without static OS overrides. |
| `UPS-02` | AMD Frame Generation (`FSR3` / `FSR4`) & Strict VSync Pacing | `qrSetFrameGeneration` (`QrFrameGenerationInfo`: `mode`, `allowAsyncCompute`, debug lines), enforce `QR_PRESENT_MODE_VSYNC` while active | `qrIsFrameGenerationAvailable`, `qrGetFrameGenerationStatus` (`presentedFpsX10`, provider strings, `active`) | `FSR4` is strictly ML-only (no 3.x fallback; unsupported on native Linux today -> `"Not supported on Linux"`). Force `QR_PRESENT_MODE_VSYNC` when FG is active; keep fullscreen compositor unredirect working on X11; read `qrGetFrameGenerationStatus` for real FPS/provider readout. | `Conditional` | Toggling FG on/off/switching 3<->4 recreates swapchain cleanly without deadlocks, tearing, or bogus fallback claims. |
| `UPS-03` | HDR Display Output | `qrSetHdrDisplay` (`QrHdrDisplayInfo`: `mode` `QrHdrDisplayMode`, `maxLuminanceNits`, `paperWhiteNits`) | `qrGetHdrDisplayStatus` | Gate HDR menu controls dynamically via `qrGetHdrDisplayStatus` instead of assuming HDR swapchain succeeded blindly; convert/clamp luminance nits sensibly. | `Optional` | Toggling HDR cleanly activates HDR output on capable displays and falls back safely on SDR displays. |
| `UPS-04` | Async Frame Readback Buffer Lifetime & Gating | `qrGetFrameReadbackRequirements`, `qrRequestFrameReadback` (on capture trigger only!), `QrFrameReadbackInfo` | `qrGetFrameReadbackStatus`, `QR_READBACK_BUSY` | **UAF trap:** NEVER free or `realloc` the readback destination buffer while a GPU DMA readback may be in flight — keep it alive until confirmed `done == QR_TRUE` OR after `qrDestroyInstance`! Gate behind a pending capture request (never read back ~33 MB every frame). | `Required` | Taking screenshots across exit, map reload, and window resize shows zero UAF/ASan/Vulkan validation errors. |
| `UPS-05` | Non-Blocking Readback Poll, Resize & Format Constraints | Pump `qrStartFrame` + `qrDrawFrame` while polling `qrGetFrameReadbackStatus` | `QR_FRAME_NOT_READY`, `QR_FEATURE_UNAVAILABLE`, `QR_READBACK_BUSY` | **Deadlock trap:** NEVER spin-wait on `qrGetFrameReadbackStatus` without submitting frames (`qrDrawFrame`)! Handle `QR_FRAME_NOT_READY` / window resize by canceling and re-issuing at new dimensions; flip rows vertically for OpenGL-style top-to-bottom PNG/TGA writers; note `includeUi == QR_FALSE`, `RGBA16F`, and non-latest `frameId` currently return `QR_FEATURE_UNAVAILABLE`. | `Required` | Screenshots capture upright clean images during gameplay and survive mid-capture window resizes. |
| `UPS-06` | Screenshot Path Traversal Sanitization | Validate user/console/VM-supplied screenshot paths before writing | Rejected invalid path / sanitized filename | Strip or reject `/`, `\`, `..`, and `:` from filenames supplied via console commands, `stuffcmd`, or untrusted game VMs before calling `fopen` / filesystem write. | `Required` | Console `screenshot ../foo` or absolute/drive paths are rejected cleanly without writing outside the screenshot directory. |

## 4. Common Partial / Stub Failure Modes

- **`UPS-01` (Hardcoded `#ifndef _WIN32` Stub Disabling FSR 4):** Blocks Linux users with valid native FidelityFX ML `.so` providers from selecting FSR 4. Grep for `_WIN32` around `AMD_FSR4`.
- **`UPS-02` (`IMMEDIATE` Present With Frame Generation):** Leaving `QR_PRESENT_MODE_IMMEDIATE` active under Frame Generation breaks pacing and causes swapchain errors.
- **`UPS-04` / `UPS-05` (Sync Spin-Loop or Readback UAF on Exit):** Polling `qrGetFrameReadbackStatus` in a `while (!done)` loop without `qrDrawFrame` freezes the app forever; freeing the buffer before `qrDestroyInstance` crashes on exit.
- **`UPS-05` (Blocking `qrRequestScreenshot` Call):** Using `qrRequestScreenshot` triggers `waitForIdle` stalls when `qrRequestFrameReadback` is available.

## 5. Reference Host & Cross-Engine Notes

- **Reference host (Quake / id Tech 1):** See `Quake/gl_vidsdl.c`, `Quake/screen.c`, and `Quake/menu.c` for runtime `qrIsRenderUpscaleTechniqueAvailable` queries (Windows + Linux), Frame Generation VSync forcing + `presentedFpsX10` display, async readback state machine with resize handling + top-down row flip, and filename sanitization.
- **Cross-engine adaptations (id Tech 2 / GoldSrc / id Tech 3 / id Tech 4 / custom):**
  - If sharing `EditorSceneRuntime::PopulateDrawFrame`, resolution/upscaler/FG settings can flow through `ApplyEditorResolutionParams`, while host menus/cvars still must query `qrIsRenderUpscaleTechniqueAvailable` / `qrIsFrameGenerationAvailable` dynamically.

## 6. Agent Audit Template

Evaluate every row in Section 3 against the target host codebase and assign exactly one status per ID:
- **`PASS`**: All SDK inputs are wired with real non-stub values, all SDK outputs/drains are consumed, and host responsibilities hold across all game modules/expansions.
- **`PARTIAL`**: Core call exists, but resize retry, row flip, VSync enforcement, or FFX add-on staging is incomplete.
- **`STUB`**: API call or UI query is bypassed with a hardcoded stub (`#ifndef _WIN32`, blocking `qrRequestScreenshot`, unconditional readback every frame).
- **`MISSING`**: Feature is not wired in the host at all.
- **`N/A`**: Explicitly inapplicable to this engine/game (only valid for `Conditional` / `Optional` rows with justification).

```markdown
| ID | Status | Host Files / Symbols | Gap / Evidence |
|---|---|---|---|
| `UPS-01` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `UPS-02` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `UPS-03` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `UPS-04` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `UPS-05` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `UPS-06` | PASS / PARTIAL / STUB / MISSING | ... | ... |
```
