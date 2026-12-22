# Host threading, concurrency, and upload ordering contract

This document consolidates the host-facing threading, synchronization, and
upload-ordering rules for `QuakeRaySDK`. It complements the normative public
headers under `Include/qray/` and `editor/` and gathers the concurrency rules
otherwise distributed across [api.md](api.md), [embedding.md](embedding.md),
[host-contract.md](host-contract.md), [gpu-context.md](gpu-context.md),
[host-driver-contract.md](host-driver-contract.md), and the feature checklists.

## 1. Scope: host contract vs. internal renderer parallelism

`QuakeRaySDK` separates two distinct layers of concurrency:

- **Internal renderer parallelism (encapsulated inside the SDK).** Parallel
  NVRHI command-list recording, internal staging and upload pools, GPU
  multi-window Async Compute overlap (controlled via
  `QrDrawFrameIlluminationParams::asyncComputeEnabled` and described in
  [idtech8-architecture.md](idtech8-architecture.md)), and out-of-process
  `quakeray_ai_worker` inference require no host thread management and are not
  part of the host API contract.
- **Cross-boundary concurrency (normative host contract).** A multithreaded
  host engine must obey the thread-affinity rules, worker exceptions, deferred
  light slot ownership, upload-lane pairing, shared GPU callback limits, and
  upload-order determinism documented below. Single-threaded hosts remain fully
  supported by keeping all calls on the frame-owner thread and omitting the
  optional worker brackets.

## 2. Master thread-safety and ownership matrix

| Subsystem / operation | Public symbols | Allowed thread(s) | Ordering and synchronization rules | Reference |
|---|---|---|---|---|
| **Instance & persistent state** | `qrCreateInstance`, `qray::qrCreateInstanceWithGpuRequirements`, `qrDestroyInstance`, `qrSetSpatialConvention`, `qrSetFogVolumes`, `qrSetSmokeWindDirection`, `qrSetSmokeRenderMode`, `qrSetFrameGeneration`, `qrSetHdrDisplay`, `qrSetDynamicShapeSortedReuse`, `qrSetDynamicShapeHeadroom`, `qrSetDynamicShapeRefit`, `qrSetMovableBlasRefit`, `qrResetInstancedMeshes` | Frame-owner thread | Call outside active concurrent frame uploads. Call `qrSetSpatialConvention` before the first spatial upload or frame. Join all worker threads and drain async readbacks before `qrDestroyInstance`. Destroy the `QrInstance` before destroying the OS window (`HWND` or Xlib `Window`/`Display`). | [api.md](api.md#ownership-and-lifetime), [features/core-rendering-and-world.md](features/core-rendering-and-world.md) |
| **Frame lifecycle & swapchain acquire overlap** | `qrStartFrame`, `qrDrawFrame`, `qrAcquireFrame` | `qrStartFrame` and `qrDrawFrame`: frame-owner thread. `qrAcquireFrame`: at most one worker thread (optional). | After `qrStartFrame` succeeds, one caller may execute `qrAcquireFrame` on a worker concurrently with host CPU producer work (or omit it so `qrDrawFrame` acquires lazily). Join every host producer worker before `qrDrawFrame`; an in-flight `qrAcquireFrame` may continue and is joined inside `qrDrawFrame` immediately before the present pass. | [api.md](api.md#minimal-lifecycle), [embedding.md](embedding.md#4-frame-loop) |
| **Static & static-movable world geometry window** | `qrBeginStaticGeometries`, `qrUploadGeometry` (`QR_GEOMETRY_TYPE_STATIC`, `QR_GEOMETRY_TYPE_STATIC_MOVABLE`), `qrSubmitStaticGeometries` | Frame-owner thread | Submit as a serialized bracket during map load or world rebuild. Do not overlap with concurrent frame uploads or `qrDrawFrame`. | [features/core-rendering-and-world.md](features/core-rendering-and-world.md) |
| **Dynamic ray-traced geometry & per-frame primitives** | `qrUploadGeometry` (`QR_GEOMETRY_TYPE_DYNAMIC`), `qrUpdateGeometryTransform`, `qrUpdateGeometryTexCoords`, `qrUploadDecal`, `qrUploadPortal`, `qrUploadDistortions` | Any worker thread (between `qrStartFrame` and producer join) | Internally serialized by per-domain locks (`geometryUploadMutex`, `decalUploadMutex`, `portalUploadMutex`, `distortionUploadMutex`). Borrowed upload buffers must remain valid until each call returns. Arrival order across threads does not affect opaque RT visibility/TLAS; if overlapping decals have visible blend layering, order those decal uploads on the host. | [api.md](api.md#ownership-and-lifetime), [features/core-rendering-and-world.md](features/core-rendering-and-world.md) |
| **Rasterized geometry, overlays & point particles (order-sensitive)** | `qrUploadRasterizedGeometry` (`DEFAULT`, `SKY`, `SWAPCHAIN`), `qrUploadParticles` | Memory-safe from any worker thread; order-deterministic only when ordered by the host | Internally serialized by the raster collector lock (`rasterUploadMutex`), so concurrent calls do not corrupt memory, **but relative order across threads is unspecified**. See [Section 4](#4-why-concurrent-uploads-have-no-relative-order-guarantee). | [host-contract.md](host-contract.md#5-transparency-and-ordering), [api.md](api.md#api-catalogue) |
| **Materials, cubemaps, GPU particles & screen liquids** | `qrCreateMaterial`, `qrCreateAnimatedMaterial`, `qrChangeAnimatedMaterialFrame`, `qrUpdateMaterialContents`, `qrCanUpdateMaterialContents`, `qrDestroyMaterial`, `qrCreateCubemap`, `qrDestroyCubemap`, `qrUploadParticleEmitters`, `qrResetGpuParticles`, `qrConsumeGpuParticleScreenHits`, `qrCreateVectorField`, `qrDestroyVectorField`, `qrSetVectorFieldVolumes`, `qrAddScreenLiquidSplash`, `qrTriggerScreenLiquidEmerge`, `qrResetScreenLiquids`, `qrGetScreenLiquidsStatus` | Internally mutex-protected; handle destruction must not race referencing workers | Host pixel/data pointers are borrowed only for the duration of the call. Never call `qrDestroyMaterial`, `qrDestroyCubemap`, or `qrDestroyVectorField` concurrently with worker uploads that still reference those handles. | [api.md](api.md#ownership-and-lifetime) |
| **Scene & dynamic lights (direct)** | `qrUploadDirectionalLight`, `qrUploadSphericalLight`, `qrUploadSpotLight`, `qrUploadPolygonalLight`, `qrUploadTexturedAreaLight`, `qrUploadTexturedAreaLights`, `qrUploadDtalGroups` | Frame-owner or worker thread (when no deferred slot is active on that thread) | Direct uploads synchronize via the internal light-registry mutex (`registryMutex`). Keep light `uniqueID` values stable across frames to preserve temporal ReSTIR remapping. | [api.md](api.md#scene-and-dynamic-lights), [features/lighting-and-gi.md](features/lighting-and-gi.md) |
| **Scene & dynamic lights (deferred worker slots)** | `qrBeginDeferredLightUploads`, `qrUploadDirectionalLight`, `qrUploadSphericalLight`, `qrUploadSpotLight`, `qrUploadPolygonalLight`, `qrUploadTexturedAreaLight`, `qrUploadTexturedAreaLights`, `qrEndDeferredLightUploads`, `qrFlushDeferredLightUploads` | `Begin` / light uploads / `End`: worker threads. `Flush`: frame-owner thread after join. | Valid slot indices are `[0, QR_MAX_DEFERRED_LIGHT_UPLOAD_SLOTS - 1]` (64 slots, up to 8192 entries per slot). Slot selection is `thread_local`; **at most one thread may own a given active slot** until `qrEndDeferredLightUploads` or `qrFlushDeferredLightUploads`. Call `qrFlushDeferredLightUploads` on the frame-owner thread after joining workers and before `qrDrawFrame`. | [features/lighting-and-gi.md](features/lighting-and-gi.md) |
| **Upload-lane instrumentation** | `qrUploadLanePush`, `qrUploadLanePop`, `qrSetUploadLockTracing`, `qrGetUploadLockStats`, `qrUploadLockStatsReset` | `Push`/`Pop`: any worker thread. Tracing/stats: typically frame-owner thread. | Lane state is a `thread_local` stack of depth 8 (default `QR_UPLOAD_LANE_UNATTRIBUTED`). Pair every `qrUploadLanePush` with `qrUploadLanePop` before a task returns to a thread pool. Diagnostics/tuning only; not a general thread-safety promise. | [features/core-rendering-and-world.md](features/core-rendering-and-world.md) |
| **Status, stats & async readback** | `qrGetHdrDisplayStatus`, `qrGetFrameStats`, `qrGetFrameStatsEx`, `qrRequestFrameReadback`, `qrGetFrameReadbackStatus` | `qrGetHdrDisplayStatus`: lock-free snapshot, any UI or worker thread even during active rendering or suspension. Others: synchronized queries (typically frame-owner thread). | Keep the readback `pDst` buffer valid until `qrGetFrameReadbackStatus` reports completion; pump frames while polling instead of blocking the frame-owner thread. | [api.md](api.md#readback-screenshots-and-diagnostics) |
| **Shared GPU context & frame hooks** | `qray::qrGetGpuContext`, `qray::qrSetGpuFrameHooks` (`BeforeRenderer`, `BeforePresent`) | Frame-owner thread only | Install or remove hooks outside `qrStartFrame`..`qrDrawFrame`. Hook callbacks execute synchronously on the frame-owner thread with an already-open NVRHI command list (record-only): do not open, close, submit, or wait on the command list, do not call `qrDrawFrame` recursively, and **never submit GPU work on another thread while the SDK is recording**. Cross-queue compute/transfer work requires explicit Vulkan synchronization. | [gpu-context.md](gpu-context.md#submission-and-synchronization) |
| **Host driver contract & shared editor runtime (`Mode B`)** | `QraySceneBinding` (`Include/qray/host_contract.h`), `EditorSceneRuntime` (`editor/EditorSceneRuntime.h`) | Frame-owner thread for lifecycle, scene load, and frame dispatch | Parallel host tasks may feed dynamic entities, lights, and sprite queries under the C ABI rules above. | [host-driver-contract.md](host-driver-contract.md) |
| **Shared profiler (`Include/qray/profiler.h`)** | `qrProfilerInit`, `qrProfilerShutdown`, `qrProfilerRegisterScope`, `qrProfilerRegisterCounter`, `qrProfilerFrameBegin`, `qrProfilerFrameEnd`, `qrProfilerCaptureSnapshot`, `qrProfilerOverlaySnapshot`, `qrProfilerBegin`, `qrProfilerEnd`, `qrProfilerSample`, `qrProfilerSetGauge` | Init/shutdown/register/frame/snapshot & `profiler_overlay.h`: main / frame-owner thread. `Begin`/`End`/`Sample`/`SetGauge`: any worker thread. | Register all scopes and counters **before** worker threads run (never mid-frame while frames are in flight). Up to `QR_PROFILER_MAX_THREADS` (64) threads accumulate lock-free into per-thread buffers and are merged on the main thread inside `qrProfilerFrameEnd`. | [features/diagnostics-and-profiling.md](features/diagnostics-and-profiling.md) |
| **Sprite effects (`Include/qray/sprite_effects.h`)** | `qray::fx::Runtime` (`SetRules`, `SetCustomEmitters`, `Reset`, `ShouldHide`, `Step`, `BuildSmokeBatches`, `CollectGpu`) | `SetRules` / `SetCustomEmitters` / `Reset`: main thread between frames. `ShouldHide`: any parallel entity-draw worker (lock-free). `Step` / `BuildSmokeBatches` / `CollectGpu`: single thread after observation finishes. | Rule tables are published immutable between frames so parallel `ShouldHide` reads are lock-free. Do not mutate rules while workers may call `ShouldHide`. | [features/particles-fx-and-decals.md](features/particles-fx-and-decals.md) |
| **Audio, physics, rigs & mesh slicing** | `Include/qray/audio_*.h`, `Include/qray/physics.h`, `Include/qray/rig.h`, `Include/qray/mesh_cut.h` | Instance-scoped (no hidden global locks) | Step or mutate a given acoustics or physics context from one owner thread per step. Read-only `qr_rig_t` inspection and independent-buffer mesh slicing (`QR_MeshCut_*`) may run concurrently across workers. | [api.md](api.md#optional-rig-dismemberment--jolt-physics-modules) |

## 3. Canonical multithreaded frame timeline

```text
Frame-Owner Thread                 Acquire Worker          Producer Workers (0 .. N-1)
------------------                 --------------          ---------------------------
qrProfilerFrameBegin()
qrStartFrame()
  |
  +--- spawn --------------------> qrAcquireFrame()
  |                                (swapchain acquire &
  +--- fan-out ------------------------------------------> qrUploadLanePush(lane)
  |                                 waitable-FIFO wait     qrBeginDeferredLightUploads(slot)
  |                                 overlaps CPU work)       - dynamic opaque qrUploadGeometry
  |                                 :                        - deferred light uploads
  |                                 :                        - qray::fx::Runtime::ShouldHide
  |                                 :                        - build/sort blended & UI batches
  |                                 :                          into worker-local buffers
  |                                 :                      qrEndDeferredLightUploads()
  |                                 :                      qrUploadLanePop()
  +--- join workers (QR_PROFILER_SCOPE_WAIT) <------------
  |
  qrFlushDeferredLightUploads()
  qray::fx::Runtime::Step() / BuildSmokeBatches() / CollectGpu()
  Deterministic ordered uploads (host order preserved within each bucket):
    1. DEFAULT opaque & alpha-tested cutouts
    2. DEFAULT blended draws (far-to-near)
    3. qrUploadParticles (sorted inside batch when overlap matters)
    4. SWAPCHAIN 2D HUD / UI (painter's order)
  qrDrawFrame()
    - records scene (runs BeforeRenderer hook on owner thread)
    - joins qrAcquireFrame() <---- (if still waiting)
    - runs BeforePresent hook on owner thread
    - submits & presents frame
  qrProfilerFrameEnd()
```

Note that `qrAcquireFrame` does not need to finish before `qrDrawFrame` begins;
it only needs to be issued after a successful `qrStartFrame` and kept alive
until `qrDrawFrame` joins it at the present boundary.

## 4. Why concurrent uploads have no relative order guarantee

The upload collector mutex protects internal SDK buffers from **memory
corruption and data races** — it does **not** define execution order across
threads. When two host threads call `qrUploadRasterizedGeometry` or
`qrUploadParticles` concurrently, the OS thread scheduler decides which thread
acquires the mutex first on that frame.

To keep rendering deterministic without adding hidden per-frame sorting cost in
the SDK:

1. **Fixed overlay categories.** Inside the raster overlay, the SDK emits
   entries in this fixed pass order:
   - `DEFAULT` entries carrying `QR_RASTERIZED_GEOMETRY_STATE_DEPTH_ONLY`
     (written after the RT depth copy and before all visible overlay draws)
   - ordinary `DEFAULT` world draws
   - `DEFAULT` entries carrying `QR_RASTERIZED_GEOMETRY_STATE_PARTICLE`
   - `qrUploadParticles` point-sprite batches
   - GPU particles
   - `DEFAULT` entries carrying `QR_RASTERIZED_GEOMETRY_STATE_SMOKE`
   - `SKY` and `SWAPCHAIN` remain separate ordered streams.
2. **Exact host order inside each category.** Within each bucket above (and
   throughout `SWAPCHAIN`), the SDK **does not re-sort** draws and renders them
   strictly in the order received.

Practical rule for parallel hosts:

| Workload | Order sensitive? | Recommended pattern |
|---|---|---|
| Opaque/alpha-tested dynamic RT geometry, transform/texcoord updates, light lists | No | Upload directly from worker threads (using deferred light slots where desired). |
| Blended `DEFAULT` world geometry, overlapping decals, smoke puffs, `qrUploadParticles` | Yes | Assemble and sort far-to-near (and sort overlapping vertices/points inside each batch) in worker-local scratch buffers, then submit in deterministic order after joining workers. |
| `SWAPCHAIN` 2D HUD / menus / UI overlays | Yes | Build on workers if needed, then upload in strict painter's order on the frame-owner thread (or under explicit host-side serialization). |

When the host supplies a deterministic upload sequence, the SDK faithfully
preserves it with no flickering or layer swapping.

## 5. Concurrency pitfalls and invariants checklist

1. **Unpaired `qrUploadLanePush` on pooled threads.** Always pop the lane in
   the same worker task (ideally via RAII) before returning the thread to a
   pool; otherwise subsequent unrelated work inherits a stale lane attribute and
   can exhaust the 8-entry `thread_local` stack.
2. **Sharing an active deferred light slot or omitting flush.** Never bind the
   same slot index (`0..63`) on two threads simultaneously, and always call
   `qrFlushDeferredLightUploads` on the frame-owner thread after workers join
   and before `qrDrawFrame`. Note that each slot caps at 8192 entries; extra
   lights in a single slot are dropped with a warning on `stderr`.
3. **Registering profiler scopes or counters mid-frame.** Calling
   `qrProfilerRegisterScope` or `qrProfilerRegisterCounter` from worker threads
   or while frames are in flight is invalid; register all IDs during startup on
   the main thread before workers begin.
4. **Submitting GPU work from another thread while the SDK records.** In shared
   GPU context mode (`gpu-context.md`), host command-list submissions outside
   frame hooks must run on the frame-owner thread either before `qrStartFrame`
   or after `qrDrawFrame`, never concurrently with SDK recording.
5. **Freeing borrowed upload or readback buffers too early.** Scene upload
   pointers are copied synchronously and must stay valid until the `qrUpload*`
   call returns. Async readback `pDst` memory must remain valid until
   `qrGetFrameReadbackStatus` reports completion.
6. **Destroying handles while workers still reference them.** Do not call
   `qrDestroyMaterial`, `qrDestroyCubemap`, or `qrDestroyVectorField` while any
   worker task may still upload geometry, decals, emitters, or draws referencing
   that handle.
7. **Mutating `qray::fx::Runtime` rules during parallel reads.** Call
   `SetRules`, `SetCustomEmitters`, and `Reset` only between frames when no
   worker is calling `ShouldHide`.
8. **Tearing down before joining workers.** Drain and join `qrAcquireFrame`,
   all producer workers, and any in-flight async readbacks before calling
   `qrDestroyInstance`, and always destroy `QrInstance` before destroying the
   platform window.
