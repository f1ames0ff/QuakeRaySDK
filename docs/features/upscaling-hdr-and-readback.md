# Feature Checklist: Upscaling (FSR 3 / FSR 4), Frame Generation, HDR & Async Readback

> **Parent Guide:** [../agent-integration-guide.md](../agent-integration-guide.md) | **API Headers:** `Include/qray/qray.h`, `Include/qray/effects_policy.h` | **SDK Scope:** `qray::renderer` + runtime FidelityFX providers | **SDK Version:** `0.94.0` (`QR_API_VERSION 1.12.0000`)

## 1. Scope, Applicability & Mode A vs Mode B Ownership

- **What this feature provides:** Dynamic resolution upscaling (`Linear`, `Nearest`, `AMD FSR 3`, `NVIDIA DLSS`, `AMD FSR 4` ML), sharpening (`None`, `Naive`, `AMD CAS`), AMD Frame Generation (`FSR3` analytical and `FSR4` ML), HDR display output + UI policy helpers, and non-blocking GPU-to-CPU asynchronous screenshot/capture readback with path sanitization.
- **Applies to:** Every host application (`UPS-01`, `UPS-04`, `UPS-05`, `UPS-06` are `Required` for all hosts; `UPS-02` and `UPS-03` are `Conditional` / `Optional`).
- **Mode A vs Mode B ownership:**
  - **Mode A (Pure C ABI host):** Host implements all rows directly.
  - **Mode B (`EditorSceneRuntime` + `EditorFormatAdapter` host):** `EditorSceneRuntime::PopulateDrawFrame` forwards `QrDrawFrameRenderResolutionParams`, `qrSetFrameGeneration`, and `qrSetHdrDisplay`, while the **host runtime still owns** dynamic availability queries in host menus (`qrIsRenderUpscaleTechniqueAvailable`, `qrIsFrameGenerationAvailable`, `qrGetHdrDisplayStatus`, `qrGetHdrDisplayMenuLabel`, `qrToggleHdrDisplayMenuMode`), strict `QR_PRESENT_MODE_VSYNC` enforcement in `qrStartFrame` while Frame Generation is active, non-blocking async screenshot readback (`UPS-04`, `UPS-05`), and filename sanitization (`UPS-06`)!

## 2. Lifecycle & Exact Call Order

```text
[Build & Packaging (see BLD-06)]
  Zero link-time FidelityFX dependency -> stage amd_fidelityfx_vk.dll / libamd_fidelityfx_vk.so
  (+ optional signed FSR 4 / FG add-on) in <exe>/, <exe>/ffx/, or $QRAY_FFX_DIR

[UI / Runtime Capability Queries]
  qrIsRenderUpscaleTechniqueAvailable(instance, technique) -> Gate EVERY upscaler dynamically on BOTH Win & Linux!
  qrIsFrameGenerationAvailable(instance, mode)             -> Gate FG 3 / FG 4 dynamically (no silent fallback)
  qrGetHdrDisplayStatus(instance, &hdrStatus)              -> Pass hdrStatus.supported into qrGetHdrDisplayMenuLabel
                                                              and qrToggleHdrDisplayMenuMode

[Per Frame]
  If FG setting changed  -> qrSetFrameGeneration(instance, &fgInfo) (recreates swapchain on next frame)
  If HDR setting changed -> qrSetHdrDisplay(instance, &hdrInfo)
  Query qrGetFrameGenerationStatus(instance, &fgStatus):
    If fgStatus.active != 0 -> MUST force presentMode = QR_PRESENT_MODE_VSYNC in qrStartFrame!
  Populate QrDrawFrameRenderResolutionParams (even customRenderSize.width!) -> qrDrawFrame

[Async Screenshot / Frame Readback State Machine]
  Frame N (on screenshot command):
    Sanitize filename (reject '/', '\', '..', ':')
    -> qrGetFrameReadbackRequirements(instance, &reqInfo, &byteSize, &rowPitch)
    -> Allocate/grow persistent buffer (NEVER free while a readback is in flight!)
    -> qrRequestFrameReadback(instance, &reqInfo, persistentBuffer, bufferCapacity)
  Frames N+1 .. N+K (normal game loop keeps pumping qrStartFrame + qrDrawFrame!):
    -> qrGetFrameReadbackStatus(instance, &isDone, &completedInfo)
    -> If QR_FRAME_NOT_READY: continue next frame (or re-request if window resized)
    -> If QR_SUCCESS && isDone == QR_TRUE: flip rows vertically if writer expects GL bottom-up/top-down mismatch, save file
  Teardown:
    -> Free persistent readback buffer ONLY after isDone == QR_TRUE OR AFTER qrDestroyInstance!
```

## 3. Host Implementation Contract Matrix

| ID | Sub-Feature / Behavior | SDK Inputs (Exact Calls, Structs & Non-Zero Fields) | SDK Outputs (Drains / Queries) | Host Responsibilities & Common Stub Traps | Tier | Verification Criterion |
|---|---|---|---|---|---|---|
| `UPS-01` | Dynamic Upscaler Availability & Even-Width Resolution Contract | `QrDrawFrameRenderResolutionParams` (`upscaleTechnique`, `sharpenTechnique`, `resolutionMode`, `customRenderSize` with `width % 2 == 0`, `pPixelizedRenderSize`), runtime FFX providers in `<exe>/ffx/` or `$QRAY_FFX_DIR` | `qrIsRenderUpscaleTechniqueAvailable` | **Forbidden `#ifndef _WIN32` trap:** NEVER hardcode `#ifndef _WIN32` or `"Not available on Linux"` for `QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR4` — native Linux FSR 4 ML upscaling is supported via `FfxApiLoader`! Always query `qrIsRenderUpscaleTechniqueAvailable` dynamically for every technique on both Windows and Linux, and ensure `customRenderSize.width` is an even integer. | `Required` | Host video menu enables FSR 3, FSR 4, DLSS, and CAS dynamically on both Windows and Linux whenever runtime providers are present. |
| `UPS-02` | AMD Frame Generation (`FSR3` / `FSR4`) & Strict VSync Pacing | `qrSetFrameGeneration` (`QrFrameGenerationInfo`: `mode`, `allowAsyncCompute`, debug tear/pacing flags), force `QrStartFrameInfo::presentMode = QR_PRESENT_MODE_VSYNC` while active | `qrIsFrameGenerationAvailable`, `qrGetFrameGenerationStatus` (`QrFrameGenerationStatus`: `active`, `presentedFpsX10`, provider names) | `QR_FRAME_GENERATION_MODE_FSR4` is strictly ML-only (never silently relabel FSR 3 as FSR 4; on native Linux `qrIsFrameGenerationAvailable` returns unavailable for `FSR4`). Enforce `QR_PRESENT_MODE_VSYNC` whenever Frame Generation is active, and display `presentedFpsX10 / 10.0` when reporting presented FPS. | `Conditional` | Toggling FG off/FSR3/FSR4 recreates swapchain cleanly with smooth VSync pacing and accurate FPS telemetry. |
| `UPS-03` | HDR Display Output & `effects_policy.h` Menu Helpers | `qrSetHdrDisplay` (`QrHdrDisplayInfo`: `mode`, `peakBrightnessNits`, `paperWhiteNits`), `qrGetHdrDisplayMenuLabel`, `qrToggleHdrDisplayMenuMode` | `qrGetHdrDisplayStatus` (`QrHdrDisplayStatus`: `supported`, `active`, `activeMode`) | Query `qrGetHdrDisplayStatus` and drive host UI labels/toggles via `qrGetHdrDisplayMenuLabel(status.supported, mode)` (`"Not Available"` / `"HDR Off"` / `"HDR On"`) and `qrToggleHdrDisplayMenuMode(status.supported, mode)` (`QR_HDR_DISPLAY_MODE_OFF <-> QR_HDR_DISPLAY_MODE_AUTO`). | `Optional` | HDR menu shows `"Not Available"` on SDR monitors and toggles `Off <-> Auto` cleanly on HDR-capable displays. |
| `UPS-04` | Async Frame Readback Buffer Lifetime & Gating | `qrGetFrameReadbackRequirements`, `qrRequestFrameReadback` (`QrFrameReadbackInfo`), persistent destination buffer | `qrGetFrameReadbackStatus`, `QR_READBACK_BUSY`, `QR_READBACK_INVALID`, `QR_READBACK_FAILED` | **Use-after-free trap:** NEVER free or `realloc` the destination buffer passed to `qrRequestFrameReadback` while GPU DMA is pending — keep it alive until `isDone == QR_TRUE` OR **after** `qrDestroyInstance(instance)` returns! Request readback only on explicit capture triggers (never every frame). | `Required` | Taking screenshots right before `quit`, `vid_restart`, or window resize causes zero ASan/UAF or Vulkan validation errors. |
| `UPS-05` | Non-Blocking Readback Polling, Resize Retry & Row Orientation | Continue pumping normal `qrStartFrame` + `qrDrawFrame` frames while polling `qrGetFrameReadbackStatus` once per frame | `QR_FRAME_NOT_READY`, `QR_FEATURE_UNAVAILABLE` | **Infinite-hang trap:** NEVER spin in `while (!done) qrGetFrameReadbackStatus(...)` without executing `qrDrawFrame` — GPU DMA only completes as frames advance! Do NOT replace async readback with blocking `qrRequestScreenshot` (`vkDeviceWaitIdle` stall). Re-issue if swapchain resizes mid-capture, and match top-down Vulkan row order to your PNG/TGA writer. | `Required` | Screenshots save upright without frame hitches or deadlocks, even when resizing the window during capture. |
| `UPS-06` | Screenshot Filename Path-Traversal Sanitization | Validate console / `stuffcmd` / game-VM screenshot filenames before opening output file | Rejected unsafe path or stripped basename | Reject or strip `/`, `\`, `..`, and `:` from screenshot names supplied by console commands or untrusted mod VMs (`progs.dat` / `.qvm` / game DLLs) so captures can never write outside the game's `screenshots/` directory. | `Required` | `screenshot ../../evil` is rejected or sanitized safely inside the screenshots folder. |

## 4. Copy-Paste Minimal Wiring Snippets

### Cross-Platform Upscaler / HDR Menu Queries + Non-Blocking Async Readback State Machine

```cpp
// 1. Dynamic cross-platform availability query (NO #ifndef _WIN32!)
const QrBool32 fsr3Ok = qrIsRenderUpscaleTechniqueAvailable(instance, QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR3);
const QrBool32 fsr4Ok = qrIsRenderUpscaleTechniqueAvailable(instance, QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR4);
const QrBool32 fg3Ok  = qrIsFrameGenerationAvailable(instance, QR_FRAME_GENERATION_MODE_FSR3);
const QrBool32 fg4Ok  = qrIsFrameGenerationAvailable(instance, QR_FRAME_GENERATION_MODE_FSR4);

QrHdrDisplayStatus hdrStatus = {};
qrGetHdrDisplayStatus(instance, &hdrStatus);
const char *hdrMenuText = qrGetHdrDisplayMenuLabel(hdrStatus.supported, currentHdrMode);

// 2. Non-blocking async screenshot state machine (polled once per frame AFTER qrDrawFrame):
struct AsyncScreenshotState
{
    bool                 pending = false;
    std::string          safePath;
    std::vector<uint8_t> dmaBuffer; // MUST outlive pending DMA or qrDestroyInstance!
    QrFrameReadbackInfo  req = {};
};

void RequestScreenshotAsync(QrInstance instance, AsyncScreenshotState &st, const char *rawName, uint32_t w, uint32_t h)
{
    if (st.pending || strpbrk(rawName, "/\\:") != nullptr || strstr(rawName, "..") != nullptr)
    {
        return;
    }
    st.req = {};
    st.req.width = w;
    st.req.height = h;
    st.req.includeUi = QR_TRUE; // includeUi == QR_FALSE returns QR_FEATURE_UNAVAILABLE
    uint64_t neededBytes = 0;
    uint32_t rowPitch = 0;
    if (qrGetFrameReadbackRequirements(instance, &st.req, &neededBytes, &rowPitch) != QR_SUCCESS)
    {
        return;
    }
    if (st.dmaBuffer.size() < neededBytes) st.dmaBuffer.resize(static_cast<size_t>(neededBytes));
    if (qrRequestFrameReadback(instance, &st.req, st.dmaBuffer.data(), st.dmaBuffer.size()) == QR_SUCCESS)
    {
        st.safePath = BuildScreenshotsDirPath(rawName);
        st.pending = true;
    }
}

void PollScreenshotAsync(QrInstance instance, AsyncScreenshotState &st)
{
    if (!st.pending) return;
    QrBool32 done = QR_FALSE;
    QrFrameReadbackInfo outInfo = {};
    const QrResult r = qrGetFrameReadbackStatus(instance, &done, &outInfo);
    if (r == QR_FRAME_NOT_READY || (r == QR_SUCCESS && !done))
    {
        return; // Keep pumping frames; do NOT block!
    }
    st.pending = false;
    if (r == QR_SUCCESS && done)
    {
        WriteTopDownRgbaImage(st.safePath.c_str(), st.dmaBuffer.data(), outInfo.width, outInfo.height);
    }
}
```

## 5. Critical Invariants, Forbidden Shortcuts & No-Op Fields

- **FORBIDDEN:** Gating `QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR4` behind `#ifdef _WIN32` / `#ifndef _WIN32` (breaks native Linux FSR 4 ML upscaling).
- **FORBIDDEN:** Running `QR_PRESENT_MODE_IMMEDIATE` while Frame Generation is active (`fgStatus.active != 0` requires `QR_PRESENT_MODE_VSYNC`).
- **FORBIDDEN:** Spin-waiting on `qrGetFrameReadbackStatus` inside a single frame without pumping `qrStartFrame` + `qrDrawFrame`, or freeing the readback buffer while `pending == true` before `qrDestroyInstance`.
- **FORBIDDEN:** Passing `QrFrameReadbackInfo::includeUi = QR_FALSE` (returns `QR_FEATURE_UNAVAILABLE`).
- **Legacy Blocking Call (Avoid in Runtime Gameplay):**
  - `qrRequestScreenshot` — synchronous blocking helper that forces `waitForIdle` stalls; always prefer the non-blocking `qrGetFrameReadbackRequirements` -> `qrRequestFrameReadback` -> `qrGetFrameReadbackStatus` pipeline.

## 6. Reference Host Files & Cross-Engine Notes

- **Reference host (Quake / id Tech 1):** See `Quake/gl_vidsdl.c`, `Quake/gl_screen.c`, and `Quake/menu.c` for cross-platform `qrIsRenderUpscaleTechniqueAvailable` menu queries, Frame Generation VSync enforcement + `presentedFpsX10` display, async readback state machine with resize handling, and screenshot path sanitization.
- **Cross-engine adaptations:**
  - In engines with untrusted downloadable game modules (QuakeC `stuffcmd`, Q3 `.qvm`, GoldSrc/Q2 game DLLs), enforce `UPS-06` filename sanitization inside the renderer/engine screenshot command handler itself, not only in menu UI code.

## 7. Agent Audit Template

Evaluate every row in Section 3 against the target host codebase and assign exactly one status per ID (every `PASS` MUST cite exact `file:line` evidence):
- **`PASS`**: Dynamic Win+Linux capability queries, FG VSync pacing, HDR `effects_policy.h` helpers, UAF-safe non-blocking readback, and path sanitization are all wired.
- **`PARTIAL`**: Core calls exist, but resize retry, row orientation, `qrGetHdrDisplayMenuLabel`, or VSync forcing under FG is incomplete.
- **`STUB`**: `#ifndef _WIN32` stub disabling FSR 4 on Linux, blocking `qrRequestScreenshot` stall, spin-loop poll, or unsanitized `fopen`.
- **`MISSING`**: Feature is not wired in the host at all.
- **`N/A`**: Explicitly inapplicable (`Conditional` / `Optional` rows only, with justification).

```markdown
| ID | Status | Host Files / Symbols (`file:line`) | Gap / Evidence |
|---|---|---|---|
| `UPS-01` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `UPS-02` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `UPS-03` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `UPS-04` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `UPS-05` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `UPS-06` | PASS / PARTIAL / STUB / MISSING | ... | ... |
```
