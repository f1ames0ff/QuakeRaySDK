# Feature Checklist: Core Rendering, World, Dynamic Entities & Lifecycle

> **Parent Guide:** [../agent-integration-guide.md](../agent-integration-guide.md) | **API Headers:** `Include/qray/qray.h`, `Include/qray/host_contract.h`, `Include/qray/gpu_context.h` | **SDK Scope:** `qray::renderer` | **SDK Version:** `0.94.0` (`QR_API_VERSION 1.12.0000`)

## 1. Scope & Applicability

- **What this feature provides:** Window/instance lifecycle, canonical metric coordinate boundary, static BVH submission, moving brush submodels, dynamic characters/viewmodels, 2D swapchain UI rendering, portals, parallel upload lanes, C++20 contracts, and teardown.
- **Applies to:** Every host engine integrating `QuakeRaySDK` (Mode A clusterless C ABI / C++20 and Mode B `EditorSceneRuntime` hosts).
- **Mandatory vs. optional rule:** All `Required` rows define the non-negotiable baseline loop; `Conditional` rows are mandatory whenever the engine has moving brushes, parallel producers, or custom NVRHI/Vulkan work; `Optional` rows cover portals and telemetry overlays.

## 2. Lifecycle & Call Order

```text
[Startup / Window Creation]
  Non-GL window (SDL_WINDOW_VULKAN or software/plain; SDL_VIDEODRIVER=x11 on Wayland)
  -> qrCreateInstance / qray::qrCreateInstanceWithGpuRequirements
  -> qrSetSpatialConvention (BEFORE any spatial upload or qrDrawFrame!)

[Map Load]
  qrResetInstancedMeshes (on reload)
  -> qrBeginStaticGeometries
       -> qrUploadGeometry (QR_GEOMETRY_TYPE_STATIC grouped by material/passThrough)
     -> qrSubmitStaticGeometries (RAII-guarded)
  -> Parse inline brush submodels (*1..*N) synchronously if runtime-driven

[Per Frame]
  qrStartFrame (fallback QR_PRESENT_MODE_IMMEDIATE -> QR_PRESENT_MODE_VSYNC on QR_FEATURE_UNAVAILABLE)
  -> qrAcquireFrame (optional)
  -> qrUploadLanePush / qrUploadGeometry (dynamic models, *1..*N brushes, first-person) / qrUploadLanePop
  -> qrUploadPortal (if map has active portals/mirrors)
  -> qrUploadRasterizedGeometry (QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SWAPCHAIN HUD/menus in pixels)
  -> qrDrawFrame (&drawInfo with metric view, cameraNear 1..3u in m, valid rayCullMaskWorld)

[Teardown / Map Unload / vid_restart]
  Wait/drain async readbacks & destroy host GPU resources
  -> qrDestroyInstance (BEFORE destroying HWND / X11 Window & Display!)
```

## 3. Host Implementation Contract Matrix

| ID | Sub-Feature / Behavior | SDK Inputs (Calls & Non-Zero Fields) | SDK Outputs (Drains / Queries) | Host Responsibilities & Common Stub Traps | Tier | Verification Criterion |
|---|---|---|---|---|---|---|
| `CORE-01` | Window & Single Instance Ownership | Non-GL window (`QR_USE_SURFACE_WIN32` / `QR_USE_SURFACE_XLIB`); `qrCreateInstance` or `qray::qrCreateInstanceWithGpuRequirements` | `QrResult`, `qray::qrGetGpuContext` | Never attach an OpenGL/GLX/WGL context to the swapchain window; set `SDL_VIDEODRIVER=x11` on Wayland; isolate `<X11/Xlib.h>` macros; never create a second Vulkan/NVRHI device or `QrInstance` per camera/view. | `Required` | App launches cleanly on Win32 and X11/XWayland with `0` Vulkan validation VUIDs and single `QrInstance`. |
| `CORE-02` | Spatial Convention & Single Metric Boundary | `qrSetSpatialConvention` (`size`, `version = QR_SPATIAL_CONVENTION_VERSION`, `sceneXAxis`/`YAxis`/`ZAxis`, `hostIsRightHanded`) | `qrGetSpatialConvention` | Call `qrSetSpatialConvention` BEFORE any `qrUpload*` or `qrDrawFrame`; apply `1 / unitsPerMeter` (default `0.025f` for 40 u/m) once at the SDK boundary for world positions, radii, camera, near/far, and `rayLength`; keep `SWAPCHAIN` UI in pixels; never double-convert. | `Required` | World scale, camera orientation, handedness, and mirror winding match host coordinate space on first frame. |
| `CORE-03` | Frame Loop, Present Mode Fallback & Suspend | `qrStartFrame` (`QrStartFrameInfo`), optional `qrAcquireFrame`, `qrDrawFrame` (`view[16]`, `fovYRadians`, `cameraNear`, `cameraFar`, `rayLength`, `worldUpVector`, `rayCullMaskWorld`, `currentTime`) | `qrIsSuspended`, `QrResult` | Catch `QR_FEATURE_UNAVAILABLE` on `QR_PRESENT_MODE_IMMEDIATE` and retry with `QR_PRESENT_MODE_VSYNC` + `maxFrameLatency = 1`; set `cameraNear` to `1.0-3.0` Quake units (`0.025-0.075 m`, never `0.1u` -> 30x precision loss); populate `QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT \| QR_DRAW_FRAME_RAY_CULL_SKY_BIT` (never `0`). | `Required` | Present loop works across Wayland/X11 compositors without `QR_FEATURE_UNAVAILABLE` black screens or decal z-bleed. |
| `CORE-04` | Static World Geometry Upload | `qrBeginStaticGeometries`, `qrUploadGeometry` (`QR_GEOMETRY_TYPE_STATIC`, unique `uniqueID`, sorted/grouped batches), `qrSubmitStaticGeometries` | `QrResult` | Wrap `Begin`/`Submit` in an RAII guard so early returns never leave static upload open; duplicate vertices (negated normals) + reversed winding `(i0, i2, i1)` on `twoSided` geometry; exclude invisible utility surfaces (triggers, origin, clip, stencil shadow volumes). | `Required` | Static level renders with intact double-sided foliage/grates and zero missing faces or stencil shadow artifacts. |
| `CORE-05` | Moving Inline Brush Submodels (`*1..*N`) | Parse inline submodels synchronously at map load; upload per frame via `qrUploadGeometry` (`QR_GEOMETRY_TYPE_DYNAMIC` world-space + identity `transform`, OR `QR_GEOMETRY_TYPE_STATIC_MOVABLE` + `qrUpdateGeometryTransform` if `det` sign never flips); `QR_GEOMETRY_UPLOAD_RECEIVE_DECALS_BIT` | `qrGetFrameStatsEx` | When using `EditorSceneRuntime`, set `includeInlineSubmodels = false` for runtime so static and moving movers don't overlap; preserve per-vertex nudged `cluster` values; set `stainObjectId` if movers carry persistent stains; skip MD3/alias winding flips on BSP submodels. | `Conditional` | Doors, lifts, platforms, and rotators move smoothly with gameplay, light properly, and show no static ghost duplicate. |
| `CORE-06` | Dynamic Entities, Characters & First-Person Masks | `qrUploadGeometry` (`QR_GEOMETRY_TYPE_DYNAMIC`, `flags = 0` for smooth normals, disjoint `uniqueID`, optional `instancedMeshKey`), `QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON`, `QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON_VIEWER` | `QrResult` | Never set `QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT` or `GENERATE_NORMALS_BIT` on curved characters/weapons (causes faceted glass-like shading); keep first-person weapon in `FIRST_PERSON` and third-person player shadow body in `FIRST_PERSON_VIEWER`; NEVER call `dynamicMaterialBakes.EndPass()` per frame! | `Required` | Characters have smooth shading across frames 2+, viewmodel never casts unwanted self-shadows onto camera, player shadow/reflection works. |
| `CORE-07` | 2D HUD, Console & Menus (`SWAPCHAIN`) | `qrUploadRasterizedGeometry` (`QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SWAPCHAIN`, Vulkan Y-down NDC `pViewProjection`, pixel quad coords) | `QrResult` | Build top-down Vulkan NDC (`proj[0]=2/W`, `proj[5]=+2/H`, `proj[12]=-1`, `proj[13]=-1`); NEVER set `DEPTH_TEST` or `DEPTH_WRITE` on `SWAPCHAIN` (returns `QR_WRONG_ARGUMENT`); preserve painter upload order; retain CPU UI source buffers across filter reloads. | `Required` | Menus, HUD, crosshair, and console draw upright with crisp text and zero `QR_WRONG_ARGUMENT` errors. |
| `CORE-08` | Portals & Mirror Subviews | `qrUploadPortal` (`portalIndex` `0..62`, metric `inPosition`/`outPosition`, unit `outDirection`/`outUp`), `reflectRefract.portalNormalTwirl` | `QrResult` | Convert `inPosition`/`outPosition` to meters; mark portal surface geometry with `QR_GEOMETRY_PASS_THROUGH_TYPE_PORTAL` and `pPortalIndex`; isolate subview logic so mirror/camera passes do not corrupt main camera view or tonemapper history. | `Optional` | World portals and mirrors reflect/warp destination views cleanly without breaking auto-exposure. |
| `CORE-09` | Parallel Upload Lanes & Dynamic BLAS Controls | `qrUploadLanePush`/`qrUploadLanePop`, `qrSetDynamicShapeSortedReuse`, `qrSetDynamicShapeHeadroom`, `qrSetDynamicShapeRefit`, `qrSetMovableBlasRefit`, `qrResetInstancedMeshes` | `qrGetUploadLockStats`, `qrUploadLockStatsReset`, `QrDynamicBlasFilterCounters` | Always pair every `qrUploadLanePush` with `qrUploadLanePop`; call `qrResetInstancedMeshes` on map change/`vid_restart` before destroying model caches so dangling `instancedMeshKey` entries aren't referenced. | `Conditional` | Multi-threaded entity submission causes zero lock corruption and BLAS churn remains bounded. |
| `CORE-10` | Map Transitions, `vid_restart` & Teardown Order | `qrResetInstancedMeshes`, destroy host materials/GPU resources -> `qrDestroyInstance` -> destroy OS window | `QrResult` | Drain in-flight frame readbacks before freeing buffers; destroy all SDK materials/cubemaps/vector fields and `QrInstance` **before** destroying `HWND` or X11 `Window`/`Display`; reset persistent handles cleanly on `vid_restart`. | `Required` | Repeated `map`, `changelevel`, `vid_restart`, and app quit produce zero crashes, leaks, or ASan/LSan findings. |
| `CORE-11` | Diagnostics & Telemetry Exposure | `QrDrawFrameDebugParams` (`QR_DEBUG_DRAW_*_BIT`), `enableCpuProfiling` | `qrGetAdapterInfo`, `qrGetFrameStats`, `qrGetFrameStatsEx`, `qrGetCpuPassName`, `qrGetGpuPassName`, `qrGetResultDescription` | Wire stats for dev inspection/HUD without gating gameplay/feature logic on diagnostic counters. See [diagnostics-and-profiling.md](diagnostics-and-profiling.md) (`PROF-01`..`PROF-10`) for full profiler, CSV, and 6-tab overlay requirements. | `Optional` | Console/HUD telemetry displays active adapter, BVH counts, and pass timings accurately. |
| `CORE-12` | C++20 Host Contract & Shared GPU Context | `QraySceneAsset`, `QraySceneBinding`, `QrayFrameView`, `QrayFrameUpdates`, `QraySidecar`, `qray::qrCreateInstanceWithGpuRequirements` | `qray::qrGetGpuContext` | Lower cleanly to `qray.h` (never create a parallel scene path); synchronize host NVRHI command lists around SDK frame boundaries. | `Conditional` | Custom C++20/NVRHI hosts execute custom GPU passes without Vulkan hazard/sync validation errors. |

## 4. Common Partial / Stub Failure Modes

- **`CORE-01` (Hidden GL Context or Wayland Crash):** Creating `SDL_WINDOW_OPENGL` or failing to set `SDL_VIDEODRIVER=x11` on Wayland leaves swapchain creation broken. Grep for `SDL_WINDOW_OPENGL` and `qrCreateInstance`.
- **`CORE-03` (`QR_FEATURE_UNAVAILABLE` Black Screen on Linux):** Calling `qrStartFrame` with `QR_PRESENT_MODE_IMMEDIATE` without catching `QR_FEATURE_UNAVAILABLE` and falling back to `VSYNC` renders endless black frames on Linux compositors.
- **`CORE-05` (Missing or Static-Duplicated Doors/Lifts):** Leaving `includeInlineSubmodels = true` at runtime OR forgetting per-frame `*1..*N` uploads makes doors/lifts stay visually frozen in place or disappear.
- **`CORE-06` (Frame-2 Character Disappearance / Faceted Models):** Calling `dynamicMaterialBakes.EndPass()` per frame destroys cached dynamic materials on frame 2; setting `EXACT_NORMALS_BIT` turns smooth models faceted.

## 5. Reference Host & Cross-Engine Notes

- **Reference host (Quake / id Tech 1):** See `Quake/gl_vidsdl.c`, `Quake/r_world.c`, `Quake/r_alias.c`, and `Quake/qr_spatial_adapter.cpp` for RAII static uploads, moving submodel `*1..*N` uploads, smooth alias normals, `cameraNear` clamping, and `vid_restart` teardown.
- **Cross-engine adaptations (id Tech 2 / GoldSrc / id Tech 3 / id Tech 4 / custom):**
  - **Doom 3 (id Tech 4):** Excludes stencil shadow volumes (`ParseShadowModel`), sets `flags = 0` on CPU-skinned `.md5mesh` models, and uses `qray::qrGetGpuContext` only if sharing device.
  - **GoldSrc / id Tech 3:** Must compile C++20 adapter separately from C89/C99 game code (`restrict`/macro guards) and build separate SP/MP `.so` targets on RtCW/JK forks.

## 6. Agent Audit Template

Evaluate every row in Section 3 against the target host codebase and assign exactly one status per ID:
- **`PASS`**: All SDK inputs are wired with real non-stub values, all SDK outputs/drains are consumed, and host responsibilities hold across all game modules/expansions.
- **`PARTIAL`**: Core call exists, but one or more fields, surface filters, edge cases, cvar guards, or expansion modules are missing.
- **`STUB`**: API call is present only as a placeholder (e.g., zeroed flags/cull masks, dummy transform, missing fallback, or undrained query).
- **`MISSING`**: Feature is not wired in the host at all.
- **`N/A`**: Explicitly inapplicable to this engine/game (only valid for `Conditional` / `Optional` rows with justification).

```markdown
| ID | Status | Host Files / Symbols | Gap / Evidence |
|---|---|---|---|
| `CORE-01` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `CORE-02` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `CORE-03` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `CORE-04` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `CORE-05` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `CORE-06` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `CORE-07` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `CORE-08` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `CORE-09` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `CORE-10` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `CORE-11` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `CORE-12` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
```
