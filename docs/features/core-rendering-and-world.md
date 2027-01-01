# Feature Checklist: Core Rendering, World, Dynamic Entities & Lifecycle

> **Parent Guide:** [../agent-integration-guide.md](../agent-integration-guide.md) | **API Headers:** `Include/qray/qray.h`, `Include/qray/host_contract.h`, `Include/qray/gpu_context.h` | **SDK Scope:** `qray::renderer` | **SDK Version:** `0.94.0` (`QR_API_VERSION 1.12.0000`)

## 1. Scope, Applicability & Mode A vs Mode B Ownership

- **What this feature provides:** Window and `QrInstance` creation, mandatory `QrInstanceCreateInfo` asset/color-space contracts, canonical metric coordinate boundary (`QrSpatialConvention`), per-frame pacing/focus/suspend lifecycle (`QrStartFrameInfo`), static BVH submission, moving inline brush submodels (`*1..*N`) + UV scrolling (`qrUpdateGeometryTexCoords`), dynamic characters/viewmodels, 2D swapchain UI, portals, parallel upload lanes, C++20 shared GPU/host contracts, and clean teardown.
- **Applies to:** Every host engine integrating `QuakeRaySDK`.
- **Mode A vs Mode B ownership:**
  - **Mode A (Pure C ABI / C++20 host):** Host implements all required/applicable rows directly against `Include/qray/qray.h` (and optionally `host_contract.h` / `gpu_context.h`).
  - **Mode B (`EditorSceneRuntime` + `EditorFormatAdapter` host):** `EditorSceneRuntime::UploadStaticGeometry` and `EditorDrawFrame` handle static world submission (`CORE-04`) and world-to-meter scaling (`CORE-02`), while the host **still owns** window/instance creation (`CORE-01`), frame loop/focus/present fallback (`CORE-03`), moving `*1..*N` brush movers (`CORE-05` with `includeInlineSubmodels = false`), dynamic entities/viewmodels (`CORE-06`), 2D `SWAPCHAIN` UI (`CORE-07`), upload lanes (`CORE-09`), and `vid_restart`/teardown (`CORE-10`).

## 2. Lifecycle & Exact Call Order

```text
[Startup / Window Creation]
  Create non-OpenGL OS window (SDL_WINDOW_VULKAN or plain Win32/X11; force SDL_VIDEODRIVER=x11 on Wayland)
  -> Populate ALL mandatory QrInstanceCreateInfo fields (trailing '/' on pShaderFolderPath!)
  -> qrCreateInstance (or qray::qrCreateInstanceWithGpuRequirements)
  -> Optional: qray::qrGetGpuContext / qray::qrSetGpuFrameHooks
  -> qrSetSpatialConvention (MUST run BEFORE any qrUpload* or qrDrawFrame!)

[Map Load]
  qrResetInstancedMeshes (before freeing old model caches on map reload)
  -> qrBeginStaticGeometries
       -> qrUploadGeometry (QR_GEOMETRY_TYPE_STATIC grouped by material & passThroughType)
     -> qrSubmitStaticGeometries (always guarded by RAII on early return!)
  -> Parse inline brush submodels (*1..*N) synchronously if runtime-driven

[Per Frame]
  Populate QrStartFrameInfo (presentMode, maxFrameLatency = 1, hasFocus, wantFullscreenExclusive)
  -> qrStartFrame (if QR_PRESENT_MODE_IMMEDIATE returns QR_FEATURE_UNAVAILABLE, retry QR_PRESENT_MODE_VSYNC!)
  -> Check qrIsSuspended (skip heavy uploads if window is minimized / suspended)
  -> Optional: qrAcquireFrame
  -> Dynamic uploads (optional worker lanes wrapped in qrUploadLanePush / qrUploadLanePop):
       - Moving *1..*N brushes (QR_GEOMETRY_TYPE_DYNAMIC world-space, or QR_GEOMETRY_TYPE_STATIC_MOVABLE
         + qrUpdateGeometryTransform / qrUpdateGeometryTexCoords)
       - Dynamic characters (QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0, flags = 0 for smooth normals)
       - First-person weapon (QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON)
       - Third-person player shadow body (QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON_VIEWER)
  -> Optional: qrUploadPortal (portalIndex 0..62 in meters)
  -> 2D HUD / menus / console: qrUploadRasterizedGeometry (QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SWAPCHAIN, pixels)
  -> qrDrawFrame (&drawInfo with non-null pTonemappingParams, pBloomParams, pTexturesParams, valid rayCullMaskWorld)

[Map Unload / vid_restart / Teardown]
  Drain pending async frame readbacks
  -> qrResetInstancedMeshes & destroy all host QrMaterial / QrCubemap / QrVectorField / NVRHI handles
  -> (Mode B) sceneRuntime.DestroyGpuResources(instance)
  -> qrDestroyInstance (MUST precede destroying HWND or X11 Window/Display!)
```

## 3. Host Implementation Contract Matrix

| ID | Sub-Feature / Behavior | SDK Inputs (Exact Calls, Structs & Non-Zero Fields) | SDK Outputs (Drains / Queries) | Host Responsibilities & Common Stub Traps | Tier | Verification Criterion |
|---|---|---|---|---|---|---|
| `CORE-01` | Window, `QrInstanceCreateInfo` Contract & Single Instance | `QrInstanceCreateInfo` (`QrWin32SurfaceCreateInfo` / `QrXlibSurfaceCreateInfo`, `pShaderFolderPath` ending in `/`, `pBlueNoiseFilePath`, `pWaterNormalTexturePath`, `allowGeometryWithSkyFlag = QR_TRUE`, `pbrTextureSwizzling = QR_TEXTURE_SWIZZLING_ROUGHNESS_METALLIC_EMISSIVE`, `originalAlbedoAlphaTextureIsSRGB = QR_TRUE`, `originalRoughnessMetallicEmissionTextureIsSRGB = QR_FALSE`, `originalNormalTextureIsSRGB = QR_FALSE`, `overridenAlbedoAlphaTextureIsSRGB = QR_TRUE`, `overridenRoughnessMetallicEmissionTextureIsSRGB = QR_FALSE`, `overridenNormalTextureIsSRGB = QR_FALSE`, `rasterizedVertexColorGamma = QR_TRUE`, `rasterizedSkyCubemapSize = 512`, `rasterizedMaxVertexCount`, `rasterizedMaxIndexCount`, `primaryRaysMaxAlbedoLayers <= 3`, `indirectIlluminationMaxAlbedoLayers <= 3`, `maxTextureCount <= 4096`, `maxGpuParticleCount`, `effectWipeIsUsed`, `pfnPrint`, optional `pfnOpenFile`/`pfnCloseFile`), `qrCreateInstance` | `QrResult` (`QR_ERROR_CANT_FIND_BLUE_NOISE`, `QR_ERROR_CANT_FIND_WATER_TEXTURES`) | Never attach an OpenGL/GLX/WGL context to the swapchain window; set `SDL_VIDEODRIVER=x11` on Wayland; never create a second `QrInstance` or Vulkan device per view; size `rasterizedMaxVertexCount` / `rasterizedMaxIndexCount` large enough (e.g. `>= 262144` / `524288`) so HUD + ImGui + particles never fail with `QR_CANT_UPLOAD_RASTERIZED_GEOMETRY`. | `Required` | `qrCreateInstance` succeeds on Win32 and X11/XWayland with `0` Vulkan validation VUIDs and accurate sRGB/linear PBR setup. |
| `CORE-02` | Spatial Convention & Single Metric Boundary | `QrSpatialConvention` (`size = sizeof(QrSpatialConvention)`, `version = QR_SPATIAL_CONVENTION_VERSION`, `sceneXAxis`, `sceneYAxis`, `sceneZAxis`, `hostIsRightHanded`), `qrSetSpatialConvention` | `qrGetSpatialConvention` (caller initializes `size` & `version` before querying) | Call `qrSetSpatialConvention` BEFORE any `qrUpload*` or `qrDrawFrame`; convert all 3D positions, radii, thicknesses, `cameraNear`, `cameraFar`, and `rayLength` to **meters** (`* (1.0f / unitsPerMeter)`) at one single boundary; keep 2D `SWAPCHAIN` quads in **pixels**; keep swapchain and custom render widths **even** (`width % 2 == 0`). | `Required` | World scale, camera axes, handedness, and mirror winding match host space on frame 1 without double-scaling. |
| `CORE-03` | Frame Loop, `QrStartFrameInfo`, Focus/Suspend & `QrDrawFrameInfo` | `QrStartFrameInfo` (`presentMode`, `maxFrameLatency = 1`, `requestShaderReload`, `wantFullscreenExclusive`, `hasFocus`), `qrStartFrame`, optional `qrAcquireFrame`, `QrDrawFrameInfo` (`view[16]`, `fovYRadians`, `cameraNear`, `cameraFar`, `rayLength`, `worldUpVector`, `rayCullMaskWorld`, `currentTime`, `renderUiOnly`, `disableEyeAdaptation`, `enableCpuProfiling`), `qrDrawFrame` | `qrIsSuspended`, `QrResult` (`QR_FEATURE_UNAVAILABLE`) | Catch `QR_FEATURE_UNAVAILABLE` on `QR_PRESENT_MODE_IMMEDIATE` and retry with `QR_PRESENT_MODE_VSYNC` + `maxFrameLatency = 1`; pass real window focus in `hasFocus`; set `cameraNear` to `0.025..0.075 m` (`1..3` Quake units, never `0.0025 m`); set `rayCullMaskWorld` to include `QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT` and `QR_DRAW_FRAME_RAY_CULL_SKY_BIT` (never `0`); set `renderUiOnly = QR_TRUE` when in menu/disconnected without a loaded map. | `Required` | Frame loop runs across X11/Wayland/Win32 without black screens, minimizes/suspends cleanly, and shows zero decal z-bleed. |
| `CORE-04` | Static World Geometry Upload | `qrBeginStaticGeometries`, `qrUploadGeometry` (`QrGeometryUploadInfo` with `QR_GEOMETRY_TYPE_STATIC`, unique `uniqueID`, `QrVertex`, `QrTransform`, `QrExtent2D`/`QrExtent3D`/`QrFloat2D`/`QrFloat3D`/`QrFloat4D`), `qrSubmitStaticGeometries` | `QrResult` | Guard `qrBeginStaticGeometries` / `qrSubmitStaticGeometries` with RAII; duplicate vertices (negated normals) + reversed index winding `(i0, i2, i1)` on two-sided (`cull none`) traced surfaces when `rayCullBackFacingTriangles == QR_TRUE`; strip triggers, clip brushes, origin brushes, and Doom 3 stencil shadow volumes (`ParseShadowModel`). | `Required` | Static level renders with intact double-sided grates/foliage and zero missing backfaces or shadow-volume hulls. |
| `CORE-05` | Moving Brush Submodels (`*1..*N`) & Animated UVs | `qrUploadGeometry` (`QR_GEOMETRY_TYPE_DYNAMIC` in world space + identity `QrTransform`, OR `QR_GEOMETRY_TYPE_STATIC_MOVABLE` + `qrUpdateGeometryTransform` via `QrUpdateTransformInfo` + `qrUpdateGeometryTexCoords` via `QrUpdateTexCoordsInfo`), `QR_GEOMETRY_UPLOAD_RECEIVE_DECALS_BIT` | `QrResult` (`QR_CANT_UPDATE_TRANSFORM`) | In Mode B, set `EditorSceneLoadOptions::includeInlineSubmodels = false` at runtime so static and dynamic doors do not overlap; never call `qrUpdateGeometryTransform` if transform determinant changes sign (re-upload instead); use `qrUpdateGeometryTexCoords` for conveyor/scrolling UVs on `STATIC_MOVABLE` meshes without rebuilding BLAS; preserve per-vertex nudged `cluster` values and non-zero `stainObjectId`. | `Conditional` | Doors, lifts, platforms, rotators, and scrolling conveyors animate smoothly, light accurately, and leave no static ghost copy. |
| `CORE-06` | Dynamic Entities, Characters & First-Person Masks | `qrUploadGeometry` (`QR_GEOMETRY_TYPE_DYNAMIC`, `flags = 0` for smooth normals, disjoint `uniqueID >= 0x4000000000000000ull`, optional `instancedMeshKey`), optional stencil-based GPU subdivision via `QrSubdivisionParams` (`qrSetSubdivisionParams`, `qrGetSubdivisionParams`, explicit `QR_GEOMETRY_UPLOAD_SUBDIVIDE_BIT` or `QR_RASTERIZED_GEOMETRY_STATE_SUBDIVIDE`), `QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0` / `QR_GEOMETRY_VISIBILITY_TYPE_WORLD_1` / `QR_GEOMETRY_VISIBILITY_TYPE_WORLD_2`, `QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON`, `QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON_VIEWER`, `QR_DRAW_FRAME_RAY_CULL_WORLD_1_BIT`, `QR_DRAW_FRAME_RAY_CULL_WORLD_2_BIT` | `QrResult` | Keep `flags = 0` on curved characters/weapons (never `QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT` or `QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT`); subdivision is opt-in only via explicit flags (or `qray.materials.yaml` in Mode B); tag viewmodel as `QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON` and third-person player shadow body as `QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON_VIEWER`; link muzzle/flashlight ID in `QrDrawFrameInfo::lightUniqueIdIgnoreFirstPersonViewerShadows`; note `WORLD_2` / `QR_DRAW_FRAME_RAY_CULL_WORLD_2_BIT` is mutually exclusive with `allowGeometryWithSkyFlag = QR_TRUE`. | `Required` | Characters stay smoothly shaded on frames 2+, viewmodel never casts self-shadows onto camera, and player body appears in mirrors/shadows. |
| `CORE-07` | 2D HUD, Console & Menus (`SWAPCHAIN`) | `qrUploadRasterizedGeometry` (`QrRasterizedGeometryUploadInfo` with `QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SWAPCHAIN`, Vulkan Y-down NDC `QrMatrix3D` `pViewProjection`, optional `QrViewport` / `QrRect2D`, pixel quad vertices) | `QrResult` (`QR_WRONG_ARGUMENT`, `QR_CANT_UPLOAD_RASTERIZED_GEOMETRY`) | Use Vulkan Y-down ortho projection (`proj[0] = 2/W`, `proj[5] = +2/H`, `proj[12] = -1`, `proj[13] = -1`); NEVER pass `QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST` or `QR_RASTERIZED_GEOMETRY_STATE_DEPTH_WRITE` on `SWAPCHAIN` (`QR_WRONG_ARGUMENT`); keep CPU RGBA buffers alive for UI textures across sampler filter reloads. | `Required` | HUD, menus, console, and ImGui render upright and sharp without `QR_WRONG_ARGUMENT` or missing glyphs after filter changes. |
| `CORE-08` | Portals & Mirror Subviews | `qrUploadPortal` (`QrPortalUploadInfo`: `portalIndex` `0..62`, metric `inPosition` & `outPosition`, unit `outDirection` & `outUp`), `QR_GEOMETRY_PASS_THROUGH_TYPE_PORTAL`, `QrDrawFrameReflectRefractParams::portalNormalTwirl` | `QrResult` | Convert `inPosition` and `outPosition` to **meters**; bind matching `pPortalIndex` on portal geometry; prevent engine subview passes (`RDF_NOWORLDMODEL`, `tr_subview`) from overwriting the main camera `QrDrawFrameInfo` or tonemapper adaptation history. | `Optional` | Portal/mirror surfaces reflect/warp destination views cleanly without corrupting main view exposure. |
| `CORE-09` | Parallel Upload Lanes & Dynamic BLAS Controls | `qrUploadLanePush`, `qrUploadLanePop`, `qrSetUploadLockTracing`, `qrSetDynamicShapeSortedReuse`, `qrSetDynamicShapeHeadroom`, `qrSetDynamicShapeRefit`, `qrSetMovableBlasRefit`, `qrResetInstancedMeshes` | `qrGetUploadLockStats`, `qrUploadLockStatsReset` (`QrUploadLockStats`, `QrUploadLockLaneStats`), `QrDynamicBlasFilterCounters` | Pair every `qrUploadLanePush` with `qrUploadLanePop` on worker tasks; keep `qrStartFrame`, `qrDrawFrame`, `qrBeginStaticGeometries`/`qrSubmitStaticGeometries`, and `qrUploadRasterizedGeometry` on the frame owner thread; call `qrResetInstancedMeshes` before freeing model caches. | `Conditional` | Parallel dynamic entity/light producers run without lock corruption and keep BLAS rebuilds bounded. |
| `CORE-10` | Map Transitions, `vid_restart` & Teardown Order | `qrResetInstancedMeshes`, destroy all `QrMaterial` / `QrCubemap` / `QrVectorField` handles -> `qrDestroyInstance` -> destroy OS window | `QrResult` | Drain in-flight async readbacks before freeing buffers; release every SDK material/resource (and `sceneRuntime.DestroyGpuResources` in Mode B) **before** `qrDestroyInstance`; call `qrDestroyInstance` **before** destroying `HWND` or X11 `Window`/`Display`; avoid leaking materials past `4096`. | `Required` | Repeated `map`, `changelevel`, `vid_restart`, and exit cycles produce zero crashes, leaks, or validation errors. |
| `CORE-11` | Core Diagnostics & Adapter/Pass Queries | `QrDrawFrameDebugParams` (`QR_DEBUG_DRAW_STATS_BIT`, `QR_DEBUG_DRAW_PASS_STATS_BIT`), `QrDrawFrameInfo::enableCpuProfiling` | `qrGetAdapterInfo` (`QrAdapterInfo`), `qrGetFrameStats` (`QrFrameStats`), `qrGetFrameStatsEx`, `qrGetCpuPassName`, `qrGetGpuPassName`, `qrGetResultDescription` | Wire diagnostic queries read-only (never gate gameplay/LOD logic on stats); see [diagnostics-and-profiling.md](diagnostics-and-profiling.md) (`PROF-01`..`PROF-10`) for mandatory `qray::profiler` and 6-tab `qray::profiler_overlay` wiring. | `Optional` | Adapter name, triangle/BLAS counts, and pass names report accurately. |
| `CORE-12` | C++20 Shared GPU Context, Frame Hooks & Host Contract | `qray::qrCreateInstanceWithGpuRequirements` (`QrayGpuRequirements`, `QrayGpuQueueRequirements`, `QrayGpuFormatRequirement`), `qray::qrSetGpuFrameHooks` (`QrayGpuFrameHooks`, `QrayGpuFrameCallbackInfo`, `QrayGpuFramePhase`), `qray::qrayValidateGpuRequirements`, `IQrayHost`, `QraySceneAsset`, `QraySceneBinding`, `QrayFrameView`, `QrayFrameUpdates`, `QraySidecar`, `qrayValidateSceneAsset`, `qrayValidateFrameView`, `qrayValidateFrameUpdates`, `qrayValidateSidecar` | `qray::qrGetGpuContext` (`QrayGpuContext`, `QrayGpuCapabilities`, `QrayNativeVulkanInfo`), `qray::qrayGetGpuContractInfo` (`QrayGpuContractInfo`), `qray::qrayGetGpuContextContractVersion`, `qrayGetHostContractVersion`, `qrayGetSidecarEntryStatusName` (`QrayContractDiagnostic`) | In `QrayGpuFrameHooks` callbacks (`QrayGpuFramePhase::BeforeRenderer` / `QrayGpuFramePhase::BeforePresent`), record commands ONLY onto the open `pCommandList` — **NEVER** call `open()`, `close()`, `executeCommandLists()`, or `waitForIdle()` on the SDK's command list, and never outlive `qrDestroyInstance` with borrowed `pDevice` / `nativeVulkan` handles! Lower `host_contract.h` types (`QrayContractHeader`, `QrayHostCapabilities`, `QraySceneFingerprint`, `QraySceneMaterial`, `QraySceneGeometry`, `QraySceneLight`, `QraySceneLightKind`, `QraySceneDtalBatch`, `QraySceneSkyVisibility`, `QrayTransformUpdate`, `QrayTexCoordUpdate`, `QrayMaterialContentUpdate`, `QrayDecalUpdate`, `QrayParticleUpdate`, `QrayRasterizedUpdate`, `QrayPickRequest`, `QrayPickResult`, `QraySidecarEntry`, `QraySidecarEntryKind`, `QraySidecarEntryResult`, `QraySidecarEntryStatus`, `QrayMaterialIntent`, `QrayLightIntent`, `QrayDtalIntent`, `QrayAuthoringUUID`, `QrayStableKey`, `QrayArrayView`, `QrayMutableArrayView`) cleanly onto `qray.h`. | `Conditional` | Custom NVRHI passes and C++20 contract hosts validate and execute with zero Vulkan synchronization hazards. |

## 4. Copy-Paste Minimal Wiring Snippets

### Minimal Non-Zero `QrInstanceCreateInfo` + `QrSpatialConvention`

```cpp
QrInstanceCreateInfo createInfo = {};
createInfo.pAppName = "MyGame";
createInfo.pAppGUID = "00000000-0000-0000-0000-000000000001";
#if defined(_WIN32)
QrWin32SurfaceCreateInfo win32Surf = { hInstance, hwnd };
createInfo.pWin32SurfaceInfo = &win32Surf;
#else
QrXlibSurfaceCreateInfo xlibSurf = { x11Display, x11Window };
createInfo.pXlibSurfaceCreateInfo = &xlibSurf;
#endif
createInfo.pShaderFolderPath = shaderDirWithTrailingSlash; // MUST end with '/'!
createInfo.pBlueNoiseFilePath = blueNoisePngPath;          // 128x128x64 RGBA8
createInfo.pWaterNormalTexturePath = waterNormalPngPath;
createInfo.pfnPrint = MyQrayLogCallback;
createInfo.primaryRaysMaxAlbedoLayers = 3;
createInfo.indirectIlluminationMaxAlbedoLayers = 1;
createInfo.rayCullBackFacingTriangles = QR_TRUE;
createInfo.allowGeometryWithSkyFlag = QR_TRUE;             // Required for QR_GEOMETRY_VISIBILITY_TYPE_SKY!
createInfo.rasterizedMaxVertexCount = 1u << 19;            // 524,288 verts (HUD + ImGui + FX)
createInfo.rasterizedMaxIndexCount = 1u << 20;             // 1,048,576 indices
createInfo.rasterizedVertexColorGamma = QR_TRUE;
createInfo.rasterizedSkyCubemapSize = 512;                 // Must be > 0!
createInfo.maxTextureCount = 4096;                         // Hard SDK ceiling
createInfo.originalAlbedoAlphaTextureIsSRGB = QR_TRUE;
createInfo.originalRoughnessMetallicEmissionTextureIsSRGB = QR_FALSE; // MUST be linear!
createInfo.originalNormalTextureIsSRGB = QR_FALSE;                    // MUST be linear!
createInfo.overridenAlbedoAlphaTextureIsSRGB = QR_TRUE;
createInfo.overridenRoughnessMetallicEmissionTextureIsSRGB = QR_FALSE;
createInfo.overridenNormalTextureIsSRGB = QR_FALSE;
createInfo.pbrTextureSwizzling = QR_TEXTURE_SWIZZLING_ROUGHNESS_METALLIC_EMISSIVE;
createInfo.maxGpuParticleCount = 0;                        // 0 selects 65536

QrInstance instance = nullptr;
QrResult res = qrCreateInstance(&createInfo, &instance);

QrSpatialConvention spatial = {};
spatial.size = sizeof(QrSpatialConvention);
spatial.version = QR_SPATIAL_CONVENTION_VERSION;
spatial.sceneXAxis = QR_AXIS_POSITIVE_X;
spatial.sceneYAxis = QR_AXIS_POSITIVE_Y;
spatial.sceneZAxis = QR_AXIS_POSITIVE_Z;
spatial.hostIsRightHanded = QR_TRUE;
qrSetSpatialConvention(instance, &spatial);
```

### Safe `qrStartFrame` With `IMMEDIATE` -> `VSYNC` Fallback & Non-Zero `QrDrawFrameInfo`

```cpp
QrStartFrameInfo startInfo = {};
startInfo.presentMode = wantVsync ? QR_PRESENT_MODE_VSYNC : QR_PRESENT_MODE_IMMEDIATE;
startInfo.maxFrameLatency = wantVsync ? 1u : 0u;
startInfo.hasFocus = windowHasFocus ? QR_TRUE : QR_FALSE;

QrResult sr = qrStartFrame(instance, &startInfo);
if (sr == QR_FEATURE_UNAVAILABLE && startInfo.presentMode == QR_PRESENT_MODE_IMMEDIATE)
{
    startInfo.presentMode = QR_PRESENT_MODE_VSYNC;
    startInfo.maxFrameLatency = 1u;
    sr = qrStartFrame(instance, &startInfo);
}

// Inside frame: ALWAYS pass explicit non-null pTonemappingParams, pBloomParams, pTexturesParams!
QrDrawFrameTexturesParams texParams = {};
texParams.normalMapStrength = 1.0f;
texParams.emissionMapBoost = 1.0f;
texParams.emissionMaxScreenColor = 4.0f;
texParams.surfaceStainWetReflections = QR_TRUE;
for (int i = 0; i < 64; ++i) texParams.lightStyleScales[i] = 1.0f;

QrDrawFrameBloomParams legacyBloomOff = {}; // bloomIntensity = 0 -> delegates to postEffectParams.pBloom!

QrDrawFrameInfo draw = {};
memcpy(draw.view, columnMajorMetricView16, sizeof(draw.view));
draw.fovYRadians = fovYRad;
draw.cameraNear = 2.0f * kMetersPerUnit;    // e.g. 0.05 m (NEVER 0.0025 m!)
draw.cameraFar = mapFarUnits * kMetersPerUnit;
draw.rayLength = std::max(4096.0f, mapDiagUnits * 2.5f) * kMetersPerUnit;
draw.worldUpVector = { { 0.0f, 0.0f, 1.0f } };
draw.rayCullMaskWorld = QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT | QR_DRAW_FRAME_RAY_CULL_SKY_BIT;
draw.currentTime = simTimeSeconds;
draw.enableCpuProfiling = qrProfilerFrameCaptured();
draw.pTexturesParams = &texParams;
draw.pTonemappingParams = &tonemapParams;   // Initialized from qrGetDefaultEffectsSettings()
draw.pBloomParams = &legacyBloomOff;
draw.pIlluminationParams = nullptr;         // nullptr = all id Tech 8 GPU GI/ReSTIR modules ON
qrDrawFrame(instance, &draw);
```

## 5. Critical Invariants, Forbidden Shortcuts & No-Op Fields

- **FORBIDDEN (`pTonemappingParams` / `pBloomParams` / `pTexturesParams` / `pIlluminationParams` null-vs-zero traps):**
  - Passing `pBloomParams == nullptr` activates legacy `64x` emissive bloom; pass a non-null `QrDrawFrameBloomParams` with `bloomIntensity = 0.0f` and configure bloom via `postEffectParams.pBloom`.
  - Passing a **non-null zero-initialized** `pTonemappingParams` turns tonemapping `OFF`; passing `nullptr` activates legacy `22x` SDR gain. Always pass an explicit `QrDrawFrameTonemappingParams` seeded from `qrGetDefaultEffectsSettings()`.
  - Passing a **non-null zero-initialized** `pTexturesParams` zeroes `normalMapStrength`, `emissionMapBoost`, and all 64 `lightStyleScales` (darkening all styled geometry!).
  - Passing a **non-null zero-initialized** `pIlluminationParams` clamps `cellWorldSize` to `2.5e-5 m` and disables `denoiserEnabled` and `giBounceRays`. Either pass `nullptr` or populate every field explicitly.
- **FORBIDDEN:** Calling `dynamicMaterialBakes.BeginPass()` / `EndPass()` per frame in a Mode B runtime host (destroys cached dynamic materials on frame 2).
- **FORBIDDEN:** Setting `QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT` or `QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT` on curved character/weapon models.
- **FORBIDDEN:** Closing, submitting, or waiting on `QrayGpuFrameCallbackInfo::pCommandList` inside `qray::qrSetGpuFrameHooks`.
- **Deprecated / No-Op Fields (Leave Zero — Do Not Wire):**
  - `QrInstanceCreateInfo::godRaysQuality` — ignored by RHI; wire per-frame `QrDrawFrameSkyParams::godRaysQuality` (`0..4`) instead.

## 6. Reference Host Files & Cross-Engine Notes

- **Reference host (Quake / id Tech 1):** See `Quake/gl_vidsdl.c`, `Quake/r_world.c`, `Quake/r_alias.c`, and `Quake/qr_spatial_adapter.cpp` for `QrInstanceCreateInfo`, RAII static uploads, moving `*1..*N` brush uploads, smooth character normals, `SWAPCHAIN` Y-down ortho UI, and `vid_restart` teardown.
- **Cross-engine adaptations:**
  - **id Tech 4 (Doom 3 / RoE):** Strip `SDL_WINDOW_OPENGL`, exclude `ParseShadowModel` stencil shadow hulls from `qrUploadGeometry`, CPU-skin `.md5mesh` vertices with `flags = 0`, and isolate `tr_subview` mirror/camera passes.
  - **GoldSrc / id Tech 2 / id Tech 3:** Gate C-only compiler flags in CMake, use `REF_SOFTWARE`/non-GL windows, and allocate all host dynamic `uniqueID`s in `>= 0x4000000000000000ull` (avoiding collisions with `EditorSceneRuntime` reserved ranges).

## 7. Agent Audit Template

Evaluate every row in Section 3 against the target host codebase and assign exactly one status per ID (every `PASS` MUST cite exact `file:line` evidence across base game and expansion modules):
- **`PASS`**: All SDK inputs are wired with real non-stub values, all SDK outputs/drains are consumed, and host invariants hold across all game modules.
- **`PARTIAL`**: Core call exists, but one or more mandatory fields, surface filters, `IMMEDIATE -> VSYNC` fallbacks, or teardown steps are missing.
- **`STUB`**: API call is present only as a placeholder (e.g., zeroed `rayCullMaskWorld` / `pTexturesParams`, dummy transform, or unguarded `Begin`/`Submit`).
- **`MISSING`**: Feature is not wired in the host at all.
- **`N/A`**: Explicitly inapplicable to this engine/game (valid only for `Conditional` / `Optional` rows with justification).

```markdown
| ID | Status | Host Files / Symbols (`file:line`) | Gap / Evidence |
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
