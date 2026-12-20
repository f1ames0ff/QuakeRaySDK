# QuakeRaySDK Integration Guide for Agents

> **See also:** [AGENTS.md](../AGENTS.md) | [docs/README.md](README.md) | [embedding.md](embedding.md) | [host-contract.md](host-contract.md) | [host-driver-contract.md](host-driver-contract.md) | [gpu-context.md](gpu-context.md) | [spatial-contract.md](spatial-contract.md) | [idtech8-architecture.md](idtech8-architecture.md)

This document is the end-to-end engineering playbook distilled from integrating `QuakeRaySDK` across classic and modern id Tech / GoldSrc engine families (id Tech 1 / Quake, id Tech 2 / Quake II, GoldSrc / Half-Life, id Tech 3 / Quake III Arena, Return to Castle Wolfenstein, Jedi Knight, id Tech 4 / Doom 3, and custom hosts), together with standalone `quakerayeditor` format adapters. Read it completely before modifying `QuakeRaySDK` or wiring a host engine.

---

## SDK Feature Directory & Host Implementation Checklists

Every major SDK subsystem has a dedicated, uniformly structured **Host Implementation Contract & Audit Checklist** under [docs/features/](features/core-rendering-and-world.md). Before declaring any feature integrated in a host engine — or when auditing an existing host — open its checklist and evaluate **every row** (`PASS` / `PARTIAL` / `STUB` / `MISSING` / `N/A`) using its built-in **Section 6 Audit Template**. A feature is **not complete** if any `Required` row (or applicable `Conditional` row) leaves stubbed zero fields (`weapon_class = 0`, `allow_dismember = 0`, `prev == curr` transform), skips required drains (`PopCrushedRagdoll`, `PopWallPinEvent`, `PopChunkImpact`), omits liquid/glass collision filters, uses sequential per-frame light `uniqueID`s, hardcodes OS-specific availability stubs (`#ifndef _WIN32`), or leaves expansion/mission-pack game modules unwired.

| # | Feature Area | Checklist File | SDK Target & Headers | ID Prefix | Scope |
|---|---|---|---|---|---|
| 1 | **Core Rendering, World, Dynamic Entities & Lifecycle** | [features/core-rendering-and-world.md](features/core-rendering-and-world.md) | `qray::renderer` (`qray.h`, `host_contract.h`, `gpu_context.h`) | `CORE-01`..`CORE-12` | Windowing, spatial boundary, static/mover `*1..*N` geometry, characters, `SWAPCHAIN` UI, portals, teardown |
| 2 | **Materials, Transparency, Overlays & Liquid Optics** | [features/materials-and-optics.md](features/materials-and-optics.md) | `qray::renderer` + `editor/` (`qray.h`, `EditorMaterial.h`, `EditorOverlayPipeline.h`) | `MAT-01`..`MAT-10` | PBR textures, cutouts/RGB bleed, `animMap`/video, Relief POM, water/acid/caustics, glass, SSS, `force_rasterize`, overlay categories/tints |
| 3 | **Wave 3 id Tech 8 GPU Lighting, GI & Light Management** | [features/lighting-and-gi.md](features/lighting-and-gi.md) | `qray::renderer` (+ `EditorDtalPipeline.h`) (`qray.h`) | `LGT-01`..`LGT-14` | Persistent `uniqueID`s, LightGrid, ReSTIR + Adaptive ReSTIR, WRC, LightVolume, FinalGather, Specular, SSDO, Froxels, Async, `skyVis`, lightstyles |
| 4 | **Sky, Atmosphere, God Rays & Fog** | [features/sky-fog-and-atmosphere.md](features/sky-fog-and-atmosphere.md) | `qray::renderer` (`qray.h`) | `SKY-01`..`SKY-08` | `SKY` visibility tagging, cubemap/raster/procedural Sky Phase 1 & 2, planets, cloud shadows, god rays, level/local fog |
| 5 | **Particles, Volumetric Smoke, Vector Fields, Decals & Level FX** | [features/particles-fx-and-decals.md](features/particles-fx-and-decals.md) | `qray::renderer` + `editor/` (`qray.h`, `level_effects.h`, `sprite_effects.h`, `EditorParticles.h`) | `FX-01`..`FX-10` | Traced vs raster routing, `qrUploadDecal`, clipped decal order, sprite/HDR hygiene, `PARTICLE` / `SMOKE`, GPU bursts/emitters, vector fields, medium volumes, `qray::fx::Runtime` |
| 6 | **Surface Stains, Liquid Waves, `ScreenLiquids` & Post-Effects** | [features/liquids-stains-and-postfx.md](features/liquids-stains-and-postfx.md) | `qray::renderer` (`qray.h`, `effects_policy.h`) | `LIQ-01`..`LIQ-10` | Persistent stains (`stainObjectId`, wetness), liquid splashes & waves, underwater media/murk, `ScreenLiquids`, distortions, tonemapping, post-FX |
| 7 | **Upscaling (FSR 3 / FSR 4), Frame Generation, HDR & Async Readback** | [features/upscaling-hdr-and-readback.md](features/upscaling-hdr-and-readback.md) | `qray::renderer` + FFX runtime (`qray.h`) | `UPS-01`..`UPS-06` | Runtime FSR3/FSR4/DLSS availability queries, FFX packaging, FG VSync pacing, HDR output, non-blocking async readback, path sanitization |
| 8 | **Spatial Audio, Neutral HRTF & EFX Acoustics** | [features/spatial-audio.md](features/spatial-audio.md) | `qray::audio` (`audio_device.h`, `audio_acoustics.h`, `audio_efx.h`) | `AUD-01`..`AUD-10` | `quakeray-neutral.mhr`, pre-device HRTF path, unit-scale align, `BSinc24`, 13-ray room probe, underwater reverb, occlusion, `across_water`, teardown |
| 9 | **Jolt Ragdoll Physics, Dismemberment & Wall-Pinning** | [features/physics-and-dismemberment.md](features/physics-and-dismemberment.md) | `qray::dismember` + `qray::physics` (`physics.h`, `rig*.h`, `dismember_preset.h`, `mesh_cut.h`) | `PHYS-01`..`PHYS-13` | Callbacks, rigs/presets, water/glass world filtering, kinematic crush, 3-way kill planner, live pose & inertia, severed caps, post-death hits/blasts, wall-pins, liquids, debug wireframes, expansions |
| 10 | **Shared Editor Runtime, Format Adapter & Authoring Parity** | [features/editor-runtime-and-adapter.md](features/editor-runtime-and-adapter.md) | `editor/` shared runtime + host adapter (`EditorSceneRuntime.h`, `Scene.h`, `Assets.h`, `Editor*.h`) | `ED-01`..`ED-10` | 12 shared modules, VFS callbacks, exact load/frame order, 5 YAML configs, surface islands, overlay classification/tints, `ResolveDynamicMaterial`, props, `Play Level`, parity tests |
| 11 | **Diagnostics, Profiling & Performance Overlay** | [features/diagnostics-and-profiling.md](features/diagnostics-and-profiling.md) | `qray::renderer` + `qray::profiler_overlay` (`profiler.h`, `profiler_overlay.h`) | `PROF-01`..`PROF-10` | Canonical scopes, budgets, lock-free thread merge, async transactions, atomic snapshots, 6-tab ImGui overlay, CSV/benchmark recording |

---

## Architecture, Strict Responsibility Boundaries & Single Shared Scene Pipeline

`QuakeRaySDK` is a source-level Vulkan/NVRHI ray-tracing renderer plus a reusable, engine-neutral scene runtime and authoring shell (`editor/`), alongside optional companion static libraries for spatial audio (`qray::audio`), rigging/mesh slicing (`qray::dismember`), and Jolt physics (`qray::physics`). It intentionally excludes game-specific map/model/shader parsers, engine VFS implementations, and gameplay simulation.

**Two integration modes are supported:**
- **Pure C ABI / Clusterless Mode** (`Include/qray/qray.h`, or C++20 `host_contract.h` / `gpu_context.h`): Ideal for modern/custom engines or non-BSP worlds — simply feed metric triangle geometry and metric lights each frame and let the host-independent **id Tech 8 Wave 3 GPU lighting pipeline** handle light culling, direct ReSTIR, irradiance volumes, radiance cache, final gather, specular, SSDO, and froxels automatically (no BSP PVS tables required).
- **Shared Authoring & Runtime Pipeline** (`EditorSceneRuntime` + `EditorFormatAdapter`): For engines sharing levels, materials, DTAL emitters, decorations, level FX, particles, and settings with `quakerayeditor`. **Both `quakerayeditor` and the host game runtime renderer (`renderer_qray`) MUST run through one single shared static scene pipeline (`EditorSceneRuntime`) and one single host format adapter (`EditorFormatAdapter`)**. Never implement parallel BSP loaders, material bakers, DTAL builders, YAML session readers, or sky/overlay pipelines separately for the editor and the game!

```text
+-------------------------------------------------------------------------+
| Host Engine Repository (e.g. id Tech 2 / GoldSrc / id Tech 3 / Tech 4)  |
|                                                                         |
|  1. Single Game Format Adapter (host renderer/editor/ folder)           |
|     - <Game>EditorAdapter.*, <Game>Bsp.*, <Game>Shader.*, <Game>Model.* |
|     - Compiled into quakerayeditor (QR_EDITOR_ADAPTER_SOURCES)          |
|       AND compiled into renderer_qray (identical static parsing)        |
|                                                                         |
|  2. Thin Runtime Dynamics Layer (host qray_host.cpp)                    |
|     - Hooks live engine VFS via EditorAssetSource::SetVfsCallbacks      |
|     - Calls EditorSceneRuntime for ALL static world / authored state    |
|     - Layers ONLY runtime dynamics on top:                              |
|       * Dynamic models / characters + ResolveDynamicMaterial            |
|       * Moving inline brush submodels (*1..*N as dynamic world-space    |
|         geometry with per-vertex nudged clusters, or STATIC_MOVABLE)    |
|       * Dynamic mesh DTAL via BuildEditorDynamicMeshAreaLights          |
|         (passed into sceneRuntime.UploadEmissiveLights)                 |
|       * Dynamic dlights (qrUploadSphericalLight / qrUploadSpotLight     |
|         with stable disjoint uniqueIDs -> GPU LightGrid + ReSTIR)       |
|       * Sprites, beams, decals, stains, liquid waves, particles, smoke  |
|       * 2D HUD / console / menu quads (SWAPCHAIN)                       |
+------------------------------------+------------------------------------+
                                     |  Calls EditorSceneRuntime & links qray::renderer
                                     v
+-------------------------------------------------------------------------+
| QuakeRaySDK (submodule at e.g. code/quakeraysdk)                        |
|                                                                         |
|  - editor/ Shared Scene Pipeline Layer (12 UI-free modules):            |
|      EditorSceneRuntime.{h,cpp}    | EditorDtalPipeline.{h,cpp}         |
|      EditorOverlayPipeline.{h,cpp} | EditorSession.{h,cpp}              |
|      EditorMaterial.{h,cpp}        | EditorSettings.{h,cpp}             |
|      EditorDecorations.{h,cpp}     | EditorParticles.{h,cpp}            |
|      EditorSpatial.{h,cpp}         | EditorLightSelection.{h,cpp}       |
|      Scene.{h,cpp}                 | Assets.{h,cpp} (+ VfsCallbacks)    |
|  - editor/ UI Shell: EditorApp, EditorPanels, EditorGui, EditorViewport |
|      (uses the exact same EditorSceneRuntime via m_runtime)             |
|  - Include/qray/{qray.h,host_contract.h,gpu_context.h} + Source/ RT     |
|    (id Tech 8 GPU lighting: LightGrid, Direct ReSTIR, LightVolume, WRC, |
|     FinalGather, IndirectSpecular, SSDO, TransparencyFroxels, Async)    |
|  - Optional Companion Libraries: qray::audio, qray::dismember,          |
|    qray::physics (Include/qray/{audio_*,rig*,dismember*,mesh_cut,physics}.h)
+-------------------------------------------------------------------------+
```

### Decision Matrix: Where Does a Change Belong?

| Change Description | Target Repository | Why |
|---|---|---|
| Ray-tracing pipeline, id Tech 8 GPU lighting (`LightGrid`, `Direct ReSTIR`, `LightVolume`, `RadianceCache`, `FinalGather`, `SSDO`), denoiser, NVRHI passes, public `qray.h` C ABI, companion `qray::audio` / `qray::dismember` / `qray::physics` | **QuakeRaySDK** (`Source/`, `Include/`) | Core SDK responsibility. |
| Static world upload, material overrides/bakes, DTAL clipping/building, `force_rasterize` splitting, optional `qrUploadClusterSkyVisibility`, world overlays, decorations, level FX, sky/sun upload, `qray.materials.yaml` / `qray.lights.yaml` / `qray.models.yaml` / `qray.dismember.yaml` semantics, meter conversion (`EditorDrawFrame`), generic `quakerayeditor` UI/gizmos | **QuakeRaySDK** (`editor/` shared runtime or UI shell) | Shared once by BOTH `quakerayeditor` and the runtime host renderer so visual output is 1-to-1 by construction. |
| Game-specific BSP/portal/shader/material/model/archive parsing (`IBSP` v38/v46/v47, `BSP30`, `.proc`, `.shader`, `.wal`, `.wad`, `.md2`/`.md3`/`.mdl`/`.mdc`/`.mds`/`.md5mesh`, `.skin`, `.pk3`/`.kpf`), plus `EditorFormatAdapter` registration | **Host Engine Repo** (single adapter) | Game format knowledge never leaks into `QuakeRaySDK`, and sharing one adapter prevents editor/runtime drift. |
| Host VFS callbacks (`SetVfsCallbacks`), live entity/model transforms, moving brush submodels (`*1..*N`), weapon/explosion `dlights`, runtime decals/stains/splashes, 2D HUD | **Host Engine Repo** (`qray_host.cpp`) | Specific to runtime game simulation and client frames. |
| Parallel host-side static BSP/material/DTAL/light/sky pipeline duplicating `EditorSceneRuntime`, or hardcoded game asset hacks inside `QuakeRaySDK/editor/` | **Rejected everywhere** | Causes silent visual divergence between editor and game and doubles maintenance cost. |

---

## Zero-Friction Quick-Start: "Feed Geometry + Lights -> Everything Works"

Legacy CPU PVS cluster light lists (`visData`, `visOffsets`, and world-light / cluster-light upload and query APIs) **no longer exist** in `QuakeRaySDK`. Lighting is handled end-to-end on the GPU by the host-independent **id Tech 8 Wave 3** pipeline (`LightGrid` + `Direct ReSTIR` + `LightVolume` + `RadianceCache` + `FinalGather` + `IndirectSpecular` + `SSDO` + `TransparencyFroxels`), which works out of the box from pure metric triangles and lights.

### Mode A — Pure C ABI / Clusterless Engine Path (Minimal Loop)

If you are wiring a custom/modern engine or non-BSP host and do not use `quakerayeditor`'s YAML/BSP runtime, you need **no PVS, no clusters, and no BSP light tables**. Follow this exact 4-phase flow (using **meters**, **m²**, and **stable `uniqueID`s**):

```cpp
// 1. Create non-GL window + QrInstance, then lock axis convention BEFORE any spatial upload:
QrInstance instance = nullptr;
qrCreateInstance(&createInfo, &instance); // See §1.2 for mandatory fields!

QrSpatialConvention spatial{};
spatial.size = sizeof(QrSpatialConvention);
spatial.version = QR_SPATIAL_CONVENTION_VERSION;
spatial.sceneXAxis = QR_AXIS_POSITIVE_X; // Map host axes to canonical +X right, +Y forward, +Z up
spatial.sceneYAxis = QR_AXIS_POSITIVE_Y;
spatial.sceneZAxis = QR_AXIS_POSITIVE_Z;
spatial.hostIsRightHanded = QR_TRUE;
qrSetSpatialConvention(instance, &spatial);

// 2. Create materials (albedo sRGB; RME & normal linear; ROUGHNESS_METALLIC_EMISSIVE):
QrMaterial floorMat = QR_NO_MATERIAL;
QrMaterialCreateInfo matInfo{};
matInfo.size = { texW, texH };
matInfo.textures.pDataAlbedoAlpha = albedoRgba8;
matInfo.textures.pDataRoughnessMetallicEmission = rmeRgba8; // optional
matInfo.textures.pDataNormal = normalRgba8;               // optional
matInfo.filter = QR_SAMPLER_FILTER_LINEAR;
matInfo.addressModeU = matInfo.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;
qrCreateMaterial(instance, &matInfo, &floorMat);

// 3. Upload static level geometry (positions in meters, cluster = 0 for clusterless hosts):
qrBeginStaticGeometries(instance);
QrGeometryUploadInfo world{};
world.uniqueID = 1;
world.geomType = QR_GEOMETRY_TYPE_STATIC;
world.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
world.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
world.vertexCount = worldVertCount;
world.pVertices = worldVerts; // position in meters, unit normal, cluster = 0
world.indexCount = worldIdxCount;
world.pIndices = worldIndices;
world.geomMaterial.layerMaterials[0] = floorMat;
world.layerColors[0] = { 1, 1, 1, 1 };
world.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
world.defaultRoughness = 0.8f;
world.transform = { { { 1,0,0,0 }, { 0,1,0,0 }, { 0,0,1,0 } } }; // 3x4 identity
qrUploadGeometry(instance, &world);
qrSubmitStaticGeometries(instance);

// 4. Per-frame loop ("feed dynamic geometry + lights -> everything works"):
QrStartFrameInfo startInfo{ QR_PRESENT_MODE_VSYNC, 1, QR_FALSE, QR_FALSE, QR_TRUE };
if (qrStartFrame(instance, &startInfo) == QR_SUCCESS)
{
    qrAcquireFrame(instance); // optional async swapchain acquire before CPU work

    // Dynamic meshes (unique per-frame uniqueID, or STATIC_MOVABLE + qrUpdateGeometryTransform)
    qrUploadGeometry(instance, &dynamicMeshInfo);

    // Feed active logical lights EVERY frame, keeping `uniqueID` STABLE across frames!
    qrUploadDirectionalLight(instance, &sunInfo);       // optional, max 1/frame (irradiance)
    qrUploadSphericalLight(instance, &torchLight);    // keep uniqueID constant as it moves
    qrUploadSpotLight(instance, &flashlight);         // half-angles in radians
    qrUploadTexturedAreaLights(instance, areaLights, areaLightCount); // or qrUploadDtalGroups()

    // Leave pIlluminationParams = nullptr (or idTech8Configured = QR_FALSE) for Wave 3 GPU defaults ON:
    // LightGrid + Direct ReSTIR + LightVolume + WRC + FinalGather + Specular + SSDO + Froxels!
    QrDrawFrameInfo draw{};
    // Populate column-major `view` (translation in meters), fovYRadians, cameraNear/Far, rayLength,
    // worldUpVector, rayCullMaskWorld = QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT | QR_DRAW_FRAME_RAY_CULL_SKY_BIT,
    // currentTime, pSkyParams, pTexturesParams, pTonemappingParams, pBloomParams (see §1.2!).
    qrDrawFrame(instance, &draw);
}
```

#### Optional Progressive Enhancements on Top of Mode A
- **Custom/room-fitted local irradiance probes (`QrLightVolumeLocal` / `qrGenerateLocalLightVolumes`):** Pass up to `QR_LIGHT_VOLUME_MAX_LOCAL` (`100`) room AABBs (`origin` + `halfExtents` or `bounds`) via `QrDrawFrameIlluminationParams` (with `idTech8Configured = QR_TRUE`) for sharp indoor multi-bounce room boundaries alongside the 6 toroidal cascades.
- **Optional indoor sky-ray culling (`qrUploadClusterSkyVisibility`):** Clusterless engines keep `QrVertex::cluster = 0` and omit `qrUploadClusterSkyVisibility` (the SDK defaults all clusters to sky-visible `0xFF`). **One volumetric-smoke caveat:** `CmSmokeLight.comp.hlsl` requires `(puff.cluster != 0u) && q2ClusterSeesSky(puff.cluster)` for direct sun, so pass `cluster = QR_CLUSTER_NONE` (`~0u`, which returns sky-visible) on volumetric smoke puffs on clusterless hosts. BSP/portal engines with a visibility graph can optionally upload a 1-shifted bitset (`<= 8192` clusters) via `qrUploadClusterSkyVisibility` to skip shadowed indoor sun checks.
- **Per-light LightGrid reach overrides & portals:** Use `qrSetLightGridReachOverrides` (keyed by `uniqueID`) to override auto-estimated LightGrid culling bounds, and `qrUploadPortal` (`0..62`) for portal mirrors/views.
- **C++20 Contracts & Shared GPU Context:** Use `Include/qray/host_contract.h` (`QraySceneAsset`, `QraySceneBinding`, `QrayFrameView`, `QrayFrameUpdates`, `QraySidecar`) for deterministic asset/sidecar validation, and `Include/qray/gpu_context.h` (`qray::qrCreateInstanceWithGpuRequirements`, `qray::qrGetGpuContext`) when sharing the SDK's NVRHI/Vulkan device.

### Mode B — Single Shared Static Scene Pipeline (`EditorSceneRuntime` + `EditorFormatAdapter`)

When integrating an id Tech / GoldSrc engine that shares `quakerayeditor` authoring (`qray.materials.yaml`, `qray.lights.yaml`, `qray.models.yaml`, `qray.dismember.yaml`, `config.cfg`), follow the exact zero-duplication pattern below so `quakerayeditor` and the runtime renderer stay **100% identical on every static map element, material, DTAL emitter, decoration, level effect, overlay, and sky**:

#### 1. Compile the Exact Same 12 UI-Free Shared Core Files into Both Targets
In the host CMake, compile the 12 UI-free shared modules from `QuakeRaySDK/editor/` **and** your host format adapter sources into BOTH:
1. `quakerayeditor` (via `QR_EDITOR_ADAPTER_SOURCES` / `QR_EDITOR_ADAPTER_INCLUDE_DIRS` — `QuakeRaySDK/editor/CMakeLists.txt` already includes all shared modules), AND
2. Your runtime renderer target (`renderer_qray`) and parity test target (`qray_authored_tests`):
   - `<Game>EditorAdapter.cpp`, `<Game>Bsp.cpp`, `<Game>Model.cpp`, `<Game>Shader.cpp` (host adapter)
   - `Assets.cpp`, `Scene.cpp`
   - `EditorSession.cpp`, `EditorMaterial.cpp`, `EditorSettings.cpp`, `EditorSpatial.cpp`
   - `EditorLightSelection.cpp`, `EditorOverlayPipeline.cpp`, `EditorDtalPipeline.cpp`
   - `EditorSceneRuntime.cpp`, `EditorDecorations.cpp`, `EditorParticles.cpp`

None of those 12 shared runtime files include Dear ImGui, X11, or Win32 windowing — only `EditorApp` / `EditorPanels` / `EditorGui` / `EditorUi` / `EditorViewport` / `EditorPlatform*` / `Editor*Panel` depend on GUI libraries. Include `${QUAKERAY_SDK_DIR}/editor` and `${QUAKERAY_SDK_DIR}/Source/Stb` (`Assets.cpp` includes `<stb_image.h>`).

#### 2. Hook Live Engine VFS Instead of Writing a Second Asset Loader
At map init, mount game/mod directories into `EditorAssetSource` **and** bind the host engine's VFS via `EditorAssetSource::SetVfsCallbacks(EditorAssetVfsCallbacks)` (`exists`, `readFile`, `listFiles`):
- `quakerayeditor` resolves assets from loose directories + engine archives (`.pak`, `.pk3`, `.kpf`, `.wad`, etc.).
- The game runtime (`renderer_qray`) automatically falls back to the active engine VFS (pack order / pure checks) through the exact same `EditorAssetSource` API without duplicating any loader logic.

#### 3. Call Sequence Shared by Editor & Runtime (`EditorSceneRuntime`)

Both `EditorApp` (`m_runtime`) and a runtime host (`sceneRuntime`) drive map loading and per-frame scene uploads through the same methods on `EditorSceneRuntime` (`editor/EditorSceneRuntime.{h,cpp}`, `editor/EditorApp.cpp`):

```cpp
// --- Map Load (Identical sequence in EditorApp and runtime host) ---
sceneRuntime.DestroyGpuResources(qrayInstance);

EditorSceneLoadOptions loadOpts;
loadOpts.assets = &gameAssets;
// Editor uses default (true) to bake doors/platforms statically;
// Runtime sets false because gameplay updates *1..*N brush submodels dynamically.
loadOpts.includeInlineSubmodels = false;
// LoadBspSceneMemory also calls CaptureBaseSceneCounts() and seeds default
// levelEffects, localLightVolumes, and mediumVolumesDirty.
sceneRuntime.LoadBspSceneMemory(bspBytes, mapName, palette768, loadOpts, error);

sceneRuntime.materials.Rebuild(sceneRuntime.scene);
sceneRuntime.settings = EditorRenderSettings{};
sceneRuntime.sun = EditorSunState{};
sceneRuntime.ApplySceneRenderDefaults();

// Authored session files: qray.materials.yaml, qray.models.yaml, config.cfg, qray.lights.yaml
// (plus qray.dismember.yaml via qray::dismember / host physics when used):
sceneRuntime.ApplyMaterialsDocuments(activeMaterialsDoc, &baseMaterialsDoc);

EditorDecorationBuildContext decCtx;
decCtx.instance = nullptr; // GPU materials are created right below in CreateTextureMaterials()
decCtx.palette768 = palette768;
decCtx.activeMaterialsDoc = &activeMaterialsDoc;
decCtx.baseMaterialsDoc = &baseMaterialsDoc;
decCtx.log = logFn;
sceneRuntime.ApplyDecorationsDocument(modelsDoc, levelKey, gameAssets, decCtx);

sceneRuntime.ApplyConfigText(cfgText);
// Loads <level>: sky, fog, lights, effects, particle_emitters, vector_fields, local_volumes,
// and top-level qray_lights: emitter overrides:
sceneRuntime.ApplyLevelDocument(activeLevelDoc, levelKey);

// CreateTextureMaterials() ALREADY invokes CreateScrollingSkyMaterials(), which calls
// DestroySkyMaterials() + CreateSkyboxMaterials(). Do NOT call CreateSkyboxMaterials()
// or CreateScrollingSkyMaterials() again here (avoids leaking 6 skybox materials & 3x decode).
sceneRuntime.CreateTextureMaterials(qrayInstance, gameAssets, logFn);
// UploadStaticGeometry() runs BuildEmissiveLights() + ReapplyGeneratedLights(),
// partitions force_rasterize batches, and calls UploadMediumVolumes():
sceneRuntime.UploadStaticGeometry(qrayInstance, gameAssets, fallbackMaterial, logFn);
// Uploads per-cluster sky visibility via qrUploadClusterSkyVisibility():
sceneRuntime.UploadWorldClusters(qrayInstance, logFn);
```

```cpp
// --- Per-Frame (Static + Sky/Overlays/FX shared; Runtime layers dynamics on top) ---
// Before qrStartFrame: re-upload static geometry if force_rasterize membership changed:
if (sceneRuntime.HasForceRasterizedSetChanged())
{
    sceneRuntime.UploadStaticGeometry(qrayInstance, gameAssets, fallbackMaterial, logFn);
}

// Inside active frame (after qrStartFrame):
sceneRuntime.AdvanceCelestialClock(deltaSeconds);
sceneRuntime.UploadSun(qrayInstance, logFn);
sceneRuntime.UploadLights(qrayInstance, timeSeconds, /*animateLightStyles=*/true, logFn);

// Host uploads runtime dynamic dlights directly via qrUploadSphericalLight / qrUploadSpotLight
// (or EditorSceneRuntime::UploadSingleLight when converting Quake units) using STABLE,
// DISJOINT uniqueIDs across frames — feeds GPU LightGrid & Direct ReSTIR automatically.
// Host builds dynamic mesh DTAL into frameDynamicEmissiveLights via BuildEditorDynamicMeshAreaLights(...).
sceneRuntime.UploadEmissiveLights(qrayInstance, timeSecondsF, &frameDynamicEmissiveLights, logFn);

// Shared authored level FX (smoke/sprite-replacement volumes), GPU particle emitters, vector fields, media:
sceneRuntime.StepAndUploadLevelEffects(qrayInstance, viewerPos, deltaSeconds);
sceneRuntime.UploadParticleSystems(qrayInstance, gameAssets, /*force=*/false, logFn);

// Populates HDR display state (qrSetHdrDisplay), sky/fog/tonemap/bloom/illumination (incl. localLightVolumes),
// lightStyleScales[1..11], and resolution/upscaler/FG via ApplyEditorResolutionParams():
sceneRuntime.PopulateDrawFrame(qrayInstance, viewerPos, width, height, frameParams, drawInfo);

sceneRuntime.UploadSky(qrayInstance, viewerPos, timeSeconds, skyDistance);
// UploadWorldOverlays also calls UploadForceRasterizedSurfaces() automatically:
sceneRuntime.UploadWorldOverlays(qrayInstance, gameAssets, camBasis, timeSecondsF);
sceneRuntime.UploadDynamicDecorations(qrayInstance, gameAssets, camBasis, timeSecondsF,
                                      fallbackMaterial, logFn, palette768);
sceneRuntime.UploadDistortions(qrayInstance, extraRuntimeDistortionsPtr);
// ... host uploads moving *1..*N submodels, dynamic models, sprites, beams, decals, smoke, 2D HUD ...

EditorDrawFrame(qrayInstance, &drawInfo); // One unified Quake-unit -> meters boundary
```

- **Authored Session Files (`EditorSession.h`, `EditorSession.cpp`):**
  1. `qray.materials.yaml` (`EditorMaterialsDocument`, including 95 managed keys in `IsEmittedMaterialKey`)
  2. `qray.lights.yaml` (`EditorLevelDocument` — top-level `qray_lights:` overrides + 7 per-level blocks under `<level>:`: `sky:`, `fog:`, `lights:`, `effects:`, `particle_emitters:`, `vector_fields:`, `local_volumes:`)
  3. `qray.models.yaml` (`EditorDecorationsDocument` — placed/animated `.mdl`/`.md3`/`.character` decorative props)
  4. `qray.dismember.yaml` (`qr_dismember_preset_t` — per-model bounded cut planes for `qray::dismember`)
  5. `config.cfg` (plus `adapter->extraModConfigFiles` — global/system settings applied via `ApplyConfigText`)
- **Generated-light radiometry refreshes:** Whenever `rt_*` emission/light settings change without a full static geometry reload, call `sceneRuntime.ReapplyGeneratedLights()` to re-evaluate `generatedLightBases` against `emitterLightOverrides` (`qray_lights:`).

#### 4. What Stays Exclusive to the Game Runtime Layer
The host runtime renderer must **only** own runtime-specific dynamics that do not exist in a static map preview:
- **Moving inline brush submodels (`*1..*N`):** With `includeInlineSubmodels = false`, parse `LUMP_MODELS[1..N]` synchronously inside `LoadWorld`, and upload moving doors, platforms, trains, and rotators each frame as `QR_GEOMETRY_TYPE_DYNAMIC` transformed into world space with per-vertex nudged clusters and an identity 3×4 `transform` (skipping alias winding flips). Use `QR_GEOMETRY_TYPE_STATIC_MOVABLE` + `qrUpdateGeometryTransform` only when a submodel is pre-uploaded in local space and its transform determinant sign never flips. Set `QR_GEOMETRY_UPLOAD_RECEIVE_DECALS_BIT` if dynamic brush movers should accept projected world decals.
- **Live animated entities (`.md3` / `.md2` / `.mdl` / `.mdc` / `.mds` / `.md5mesh`):** Resolve authored material overrides through `sceneRuntime.ResolveDynamicMaterial(...)` so dynamic models honor `qray.materials.yaml` identically to static brushes:
  - **NEVER call `sceneRuntime.dynamicMaterialBakes.BeginPass()` / `EndPass()` per frame in a runtime host!** `ResolveDynamicMaterial` (`editor/EditorSceneRuntime.cpp`) returns cached `QrMaterial` handles from `m_dynamicMaterialCache` without marking `entry.used = true` in `dynamicMaterialBakes`; calling `EndPass(instance)` destroys every cached dynamic material on frame 2, causing dangling GPU handles. Let `DestroyGpuResources` release dynamic bakes cleanly on map unload/teardown.
  - Check `dynMat.emitRayOnly`: set `QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT` when true (and clear it when DTAL handles emission).
  - For dynamic meshes that emit authored DTAL area lights, populate `EditorDynamicMeshDtalRequest` with **world-space Quake-unit** vertices/indices, a resolved `cluster`, a per-frame `budgetRemaining` counter, and a disjoint `nextUniqueId` counter, build into `frameDynamicEmissiveLights` via `BuildEditorDynamicMeshAreaLights(req, frameDynamicEmissiveLights)`, and pass `&frameDynamicEmissiveLights` into `sceneRuntime.UploadEmissiveLights(...)`.
  - When dynamic models use authored glass (`EditorMaterialType::Glass`), convert glass thickness (`layerColors[2].data[1]`) to meters at the spatial boundary; when using `EditorMaterialType::Water`, apply `ApplyEditorWater` (`QR_GEOMETRY_UPLOAD_WATER_PARAMS_BIT`); when using SSS, apply `ApplyEditorSubsurface`.
- **Entities without static presence:** Sprites, beams/trails, bullet marks/decals, surface stains, liquid splashes/wave impulses, GPU/CPU particles, volumetric smoke, dynamic weapon/explosion `dlights` (uploaded directly via `qrUploadSphericalLight` / `qrUploadSpotLight` or `EditorSceneRuntime::UploadSingleLight`), and 2D `SWAPCHAIN` HUD/console/menus.
- **Disjoint `uniqueID` allocation:** Allocate all host dynamic geometry and light IDs outside `EditorSceneRuntime`'s reserved ranges (see §1.2).

> **Hard Rule for Future Agents:** If you fix a bug or add a feature in BSP loading, material baking (`EditorMaterial`), DTAL generation (`EditorDtalPipeline`), shader overlays (`EditorOverlayPipeline`), decorations (`EditorDecorations`), particles/media (`EditorParticles`), level/light persistence (`EditorSession`), sky/sun, or render settings (`EditorSettings`), **put it in the shared layer in `QuakeRaySDK/editor/` or the single host adapter**. Never patch it only in `EditorApp` or only in the runtime host.

---

## Part 1 — Connecting & Embedding QuakeRaySDK in a Host Engine (Runtime)

### Minimal Bring-Up Checklist (Recommended Order)

Bring up a new engine integration in six incremental gates so failures stay isolated:

| Step | Milestone | Exit Criterion |
|---|---|---|
| **Step 0** | Non-GL window + `qrCreateInstance` + `qrSetSpatialConvention` + 2D `SWAPCHAIN` UI (`renderUiOnly = QR_TRUE`) | Menu/console renders right-side-up in Vulkan Y-down NDC with `0` validation errors and clean exit/resize. |
| **Step 1** | Static world (`qrBeginStaticGeometries`/`qrUploadGeometry`/`qrSubmitStaticGeometries`) + materials (`qrCreateMaterial`) — or `EditorFormatAdapter` + `EditorSceneRuntime` via `SetVfsCallbacks` | Static map geometry, textures, skybox/procedural sky render cleanly (and `quakerayeditor` matches 1-to-1 when shared). |
| **Step 2** | Lights & id Tech 8 GPU Lighting (`qrUploadDirectionalLight`, `qrUploadSphericalLight`/`Spot`/`TexturedAreaLights`/`DtalGroups` with stable `uniqueID`s; optional `qrUploadClusterSkyVisibility` `<= 8191` & `qrGenerateLocalLightVolumes`) | `qrGetLightGridStats` reports populated cascade cells without dropping lights, `qrGetIdTech8GpuTimings` shows active Wave 3 passes cleanly, and temporal ReSTIR / GI remain artifact-free across camera motion. |
| **Step 3** | Dynamic entities, moving `*1..*N` brush submodels, first-person viewmodel (`FIRST_PERSON`) + shadow body (`FIRST_PERSON_VIEWER`), dynamic DTAL | Doors/platforms light cleanly, characters have smooth normals (`flags = 0`), and frame 2+ keeps dynamic materials intact. |
| **Step 4** | Runtime FX: decals before explosions, sprites/beams, lit `PARTICLE` / volumetric `SMOKE` (`QR_SMOKE_RENDER_MODE_VOLUMETRIC`), GPU particle bursts/stains/liquid waves, `lightStyleScales`, underwater `QR_MEDIA_TYPE_WATER`, `ScreenLiquids`, async readback | Decals, explosions, smoke, stains, liquid ripples, animated lightstyles, underwater refraction, and screenshots work without stalls or UAF. |
| **Step 5** | Parity & hardening: companion `qray::audio`/`qray::dismember`/`qray::physics` (optional), headless `QR_STATIC` parity test, paired `quakerayeditor` vs runtime smoke test, `VK_LAYER_KHRONOS_validation` (`0` VUIDs), `Play Level` | 1-to-1 static counts, clean `vid_restart`, zero validation/ASan findings, `Play Level` round-trips cleanly. |

### 1.1 Submodule, CMake, Compiler, Linker, & `dlopen` Packaging

Mount `QuakeRaySDK` inside the host repository (for example as a submodule at `code/quakeraysdk`) and configure it cleanly:

1. **Patch NVRHI & Supply Dependencies When Embedded (`QR_RENDERER_STANDALONE == OFF`):**
   - Stock NVRHI limits `c_MaxBindingLayouts` to 8; QuakeRay's RT pipelines require at least 13. Apply `cmake/nvrhi-max-binding-layouts.patch` (which raises `c_MaxBindingLayouts` to 16) before building `nvrhi` and `nvrhi_vk`, and **re-check/re-apply after any `git submodule update`** (resetting `third_party/nvrhi` to upstream `c_MaxBindingLayouts = 8` silently compiles out the primary RT pass via `if constexpr` and fails at runtime with `frame skeleton is unavailable`):
     ```bash
     git -C /path/to/nvrhi apply /path/to/QuakeRaySDK/cmake/nvrhi-max-binding-layouts.patch
     ```
   - **Critical CMake ordering when `add_subdirectory(QuakeRaySDK)` is called by a parent host:** `CMakeLists.txt` only calls `find_package(Vulkan REQUIRED)`, `add_subdirectory("${QR_NVRHI_SOURCE_DIR}")`, and `link_libraries(m dl pthread)` inside `if(QR_RENDERER_STANDALONE)`. When embedded inside a host project (`QR_RENDERER_STANDALONE == OFF`), the host CMake **must** find `Vulkan::Vulkan` (with headers `>= 1.4.318` via `BEFORE PUBLIC` / `Vulkan_INCLUDE_DIR`) and add `nvrhi` (`NVRHI_BUILD_SHARED OFF`, `NVRHI_WITH_VULKAN ON`, `NVRHI_WITH_DX11 OFF`, `NVRHI_WITH_DX12 OFF`, `NVRHI_FETCH_VULKAN_HEADERS OFF`) **before** `add_subdirectory("${QUAKERAY_SDK_DIR}" ...)`.
2. **Build FidelityFX Provider & Optional FSR 4 / FG 4 Add-on (Zero Link-Time FFX Dependency):**
   - `QuakeRaySDK` compiles against the MIT-licensed `Source/FidelityFX_SDK_2.4/Kits/FidelityFX` headers with **zero** link-time FidelityFX library dependency (`libamd_fidelityfx_vk.so` is **not** in `DT_NEEDED`). At runtime, `FfxApiLoader` dynamically loads providers via `dlopen` / `LoadLibraryW` in priority order: `$QRAY_FFX_DIR` -> `<exe>/` & `<exe>/ffx/` -> module directory -> system search.
   - **Cross-platform baseline (Windows & Linux):** Install `glslangValidator`, build the open-source FSR 3.1 provider (`libamd_fidelityfx_vk.so` via `Source/FidelityFX_SDK_1.1.4/linux/build_provider.sh` or `amd_fidelityfx_vk.dll` via `Source/FidelityFX_SDK_1.1.4/windows/build_provider.ps1`), and pass `-DQR_FFX_VK_SO=...` / `-DQR_FFX_VK_RUNTIME_DLL=...`. Rebuild and redeploy whenever headers under `Source/FidelityFX_SDK_1.1.4/` change.
   - **Optional FSR 4.1.2 + Frame Generation 4.0.2/3.1.6 add-on / Linux ML upscaling:** On Windows/Proton, placing signed Windows AMD FidelityFX DLLs (`amd_fidelityfx_loader_vk.dll`, `amd_fidelityfx_upscaler_vk.dll`, `amd_fidelityfx_framegeneration_vk.dll`, packageable via `tools/package_fsr_addon.py`) in `<exe>/ffx/` or beside the executable enables ML FSR 4 upscaling and FG 4/3 without recompiling. On native Linux, `FfxApiLoader` discovers compatible ML upscaler `.so` providers (`libamd_fidelityfx_loader_vk.so`, `libamd_fidelityfx_upscaler_vk.so`, `amd_fidelityfx_upscaler_vk.so`) alongside the source-built `libamd_fidelityfx_vk.so` fallback; query `qrIsRenderUpscaleTechniqueAvailable(..., QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR4)` dynamically on Linux (never hardcode a `#ifndef _WIN32` stub; show `"Not available"` when absent), while keeping native Linux ML Frame Generation 4.x (`QR_FRAME_GENERATION_MODE_FSR4`) disabled (`"Not supported on Linux"`).
3. **Optional Companion Subsystems (`qray::audio`, `qray::dismember`, `qray::physics`):**
   - `QR_BUILD_AUDIO` (default `ON`): builds `qray_audio` (`qray::audio`) when `OpenAL::OpenAL` is found (if installing/importing via `find_package(qray_renderer)`, note `qray_audio` currently exports as `qray::qray_audio` while in-tree builds expose `qray::audio`).
   - `QR_BUILD_DISMEMBER` (default `ON`): zero-dependency `qray_dismember` (`qray::dismember`). **Required (`ON`) whenever `QR_BUILD_EDITOR=ON`**, because `quakerayeditor` links `qray::dismember`.
   - `QR_BUILD_PHYSICS` (default `ON`): builds `qray_physics` (`qray::physics`) when `qray_dismember` and JoltPhysics (`QR_JOLT_SOURCE_DIR`, `../third_party/JoltPhysics`, or `Jolt::Jolt`) are available.
4. **C89/C99 Host Projects & C++20 Interop:** Classic C engines (`project(... LANGUAGES C)`) must enable `CXX` (`cxx_std_20`) and gate C-only compiler flags (`-Wstrict-prototypes`, `-Wimplicit-function-declaration`, `-Wold-style-definition`, etc.) with `$<$<COMPILE_LANGUAGE:C>:...>`. When a C++20 TU includes legacy C99 engine headers, wrap the `#include` block with `#define restrict __restrict__` (where needed) and `#undef min`, `#undef max`, `#undef random`, `#undef crandom` immediately afterwards so `<algorithm>` / `<random>` stay intact.
5. **PIC, IPO, & `dlopen` Renderer Module Packaging (`.so` / `.dll`):**
   - Enable `CMAKE_POSITION_INDEPENDENT_CODE ON` and temporarily set `CMAKE_INTERPROCEDURAL_OPTIMIZATION OFF` around `nvrhi` and `QuakeRaySDK`.
   - For dynamically loaded renderer modules (`renderer_qray.so`), set `PREFIX ""`, `C_VISIBILITY_PRESET hidden`, `CXX_VISIBILITY_PRESET hidden`, `VISIBILITY_INLINES_HIDDEN ON`, `LINKER:--exclude-libs,ALL`, `LINKER:--no-undefined`, and `BUILD_RPATH "$ORIGIN"` / `INSTALL_RPATH "$ORIGIN"`, and link `Threads::Threads`, `${CMAKE_DL_LIBS}`, and `m` on POSIX. (`qray::renderer` automatically propagates `QR_STATIC` and `QR_USE_SURFACE_WIN32`/`XLIB` via `INTERFACE`.)
   - Stage `libamd_fidelityfx_vk.so` (and any optional FFX binaries) beside the executable or `.so` module (or `$QRAY_FFX_DIR`).
   - Locate `shaders/`, `textures/`, and `hrtf/` relative to the shared module's directory using `dladdr()` on POSIX (or `GetModuleFileNameW` on Windows) rather than relying on the current working directory.
   - Keep a clean OpenGL renderer fallback if `dlopen` / `LoadLibrary` fails on machines without Vulkan RT support. On minimal Linux build environments lacking `libxi-dev`, either install `libxi-dev` or supply a minimal `XInput2.h` stub if only the editor/headless build references it.
   - **Non-CMake hosts (Meson, Waf, Autotools, Make):** Build `QuakeRaySDK` + `nvrhi` + the 12 shared UI-free `editor/` sources as a CMake sidecar producing static libraries (`QR_STATIC`) and link them into the host build system.
6. **Configure Editor Adapter & AI Worker (when `QR_BUILD_EDITOR=ON`):** Set `QR_EDITOR_ADAPTER_SOURCES`, `QR_EDITOR_ADAPTER_INCLUDE_DIRS`, `QR_EDITOR_SHADER_DIR`, and optionally `-DQR_GGML_SOURCE_DIR=/path/to/ggml` (builds isolated `quakeray_ai_worker` statically linked to `ggml-vulkan` + `ggml-cpu`) before `add_subdirectory("${QUAKERAY_SDK_DIR}" ...)` so `quakerayeditor` compiles cleanly without placing game-specific files inside `QuakeRaySDK`.
7. **Deploy Bundled Runtime Assets Next to Binaries:** `BlueNoise_LDR_RGBA_128.png` and `WaterNormal_n.png` are bundled under `QuakeRaySDK/Assets/textures/` (with per-file fallback in `CMakeLists.txt` and `editor/CMakeLists.txt`), and `quakeray-neutral.mhr` is bundled under `QuakeRaySDK/Assets/audio/` (deploy under `<exe>/hrtf/` when using `qray::audio`). Ensure `shaders/`, `textures/`, `fonts/` (for editor), `hrtf/` (for audio), `libamd_fidelityfx_vk.so` / `amd_fidelityfx_vk.dll`, and (if enabled) `quakeray_ai_worker` sit beside your executables. When distributing game data packs, use the host engine's **native** mounted archive format (`.pk3`/`.pk3dir` for id Tech 3 / RtCW, `.pkz`/`.pak`/`.kpf` for Quake 1 / Quake II, loose mounted data / `.wad` for GoldSrc — id Tech 3 engines ignore `.pkz`).
8. **Shader Rebuilds:** Whenever modifying HLSL shaders under `Source/Shaders/`, rebuild strictly from inside `Source/Shaders/` (`python3 -B CheckMatrixReads.py && python3 -B GenerateShaders.py -rebuild && python3 -B CheckShaderProperties.py`) and verify deployed `.spv` copies match `Build/*.spv` (see Part 4 §1).

#### Copy-Pasteable CMake & Linker Template (Runtime `.so` + Editor Adapter)

```cmake
# 1. Enable C++20 alongside C and gate C-only flags
enable_language(CXX)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
find_package(Threads REQUIRED)

# 2. Override Vulkan headers (>= 1.4.318) before NVRHI/SDK if distro headers are older
set(Vulkan_INCLUDE_DIR "${VULKAN_HEADERS_DIR}/include" CACHE PATH "" FORCE)
find_package(Vulkan REQUIRED)

# 3. Configure NVRHI & QuakeRaySDK with IPO temporarily off
#    (In non-standalone mode QR_RENDERER_STANDALONE is OFF, so the host adds NVRHI first!)
set(_saved_ipo "${CMAKE_INTERPROCEDURAL_OPTIMIZATION}")
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION OFF)

set(NVRHI_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(NVRHI_INSTALL OFF CACHE BOOL "" FORCE)
set(NVRHI_WITH_VULKAN ON CACHE BOOL "" FORCE)
set(NVRHI_WITH_DX11 OFF CACHE BOOL "" FORCE)
set(NVRHI_WITH_DX12 OFF CACHE BOOL "" FORCE)
set(NVRHI_WITH_VALIDATION ON CACHE BOOL "" FORCE)
set(NVRHI_FETCH_VULKAN_HEADERS OFF CACHE BOOL "" FORCE)
add_subdirectory("${NVRHI_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/nvrhi")

set(QR_FFX_VK_SO "${FFX_DIR}/libamd_fidelityfx_vk.so" CACHE FILEPATH "" FORCE)
set(QR_BUILD_DISMEMBER ON CACHE BOOL "" FORCE) # Required when QR_BUILD_EDITOR=ON
set(QR_BUILD_EDITOR ON CACHE BOOL "" FORCE)
set(QR_EDITOR_ADAPTER_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/qray/editor/MyGameAdapter.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/qray/editor/MyGameBsp.cpp"
    CACHE STRING "" FORCE)
set(QR_EDITOR_ADAPTER_INCLUDE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/src/qray/editor" CACHE STRING "" FORCE)
add_subdirectory("${QUAKERAY_SDK_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/quakeraysdk")

set(CMAKE_INTERPROCEDURAL_OPTIMIZATION "${_saved_ipo}")

# 4. Runtime renderer module (dlopen .so) sharing exact adapter + all 12 UI-free SDK editor modules
add_library(renderer_qray MODULE
    src/qray/qray_host.cpp
    ${QR_EDITOR_ADAPTER_SOURCES}
    "${QUAKERAY_SDK_DIR}/editor/Assets.cpp"
    "${QUAKERAY_SDK_DIR}/editor/Scene.cpp"
    "${QUAKERAY_SDK_DIR}/editor/EditorSession.cpp"
    "${QUAKERAY_SDK_DIR}/editor/EditorMaterial.cpp"
    "${QUAKERAY_SDK_DIR}/editor/EditorSettings.cpp"
    "${QUAKERAY_SDK_DIR}/editor/EditorSpatial.cpp"
    "${QUAKERAY_SDK_DIR}/editor/EditorLightSelection.cpp"
    "${QUAKERAY_SDK_DIR}/editor/EditorOverlayPipeline.cpp"
    "${QUAKERAY_SDK_DIR}/editor/EditorDtalPipeline.cpp"
    "${QUAKERAY_SDK_DIR}/editor/EditorSceneRuntime.cpp"
    "${QUAKERAY_SDK_DIR}/editor/EditorDecorations.cpp"
    "${QUAKERAY_SDK_DIR}/editor/EditorParticles.cpp")
target_compile_features(renderer_qray PRIVATE cxx_std_20)
target_include_directories(renderer_qray BEFORE PUBLIC "${VULKAN_HEADERS_DIR}/include")
target_include_directories(renderer_qray PRIVATE
    "${QUAKERAY_SDK_DIR}/editor"
    "${QUAKERAY_SDK_DIR}/Source/Stb")
# qray::renderer automatically propagates QR_STATIC + QR_USE_SURFACE_WIN32/XLIB via INTERFACE
target_link_libraries(renderer_qray PRIVATE qray::renderer Threads::Threads)
if(UNIX AND NOT APPLE)
    target_link_libraries(renderer_qray PRIVATE ${CMAKE_DL_LIBS} m)
    target_link_options(renderer_qray PRIVATE "LINKER:--exclude-libs,ALL" "LINKER:--no-undefined")
    # Stage libamd_fidelityfx_vk.so beside the module for FfxApiLoader runtime dlopen()
    add_custom_command(TARGET renderer_qray POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${QR_FFX_VK_SO}" "$<TARGET_FILE_DIR:renderer_qray>/libamd_fidelityfx_vk.so")
endif()
set_target_properties(renderer_qray PROPERTIES
    PREFIX ""
    C_VISIBILITY_PRESET hidden
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
    BUILD_RPATH "$ORIGIN"
    INSTALL_RPATH "$ORIGIN")
```

### 1.2 Windowing, Instance Ownership, Frame Lifecycle, Parameter Contracts, & Spatial Boundary

#### Windowing, GL Suppression, Wayland, X11 Macro Isolation, & Present Mode
- **Supported window surfaces:** The SDK currently supports Win32 (`QR_USE_SURFACE_WIN32`) and Xlib (`QR_USE_SURFACE_XLIB`) only — **there is no native Wayland surface**. On Wayland Linux desktops, force XWayland with `SDL_VIDEODRIVER=x11` (including in `EditorLaunchCommand::envOverrides` returned by `buildPlayLevelCommand`).
- **Suppress OpenGL / GLX / WGL contexts:** Never attach an OpenGL context (`SDL_WINDOW_OPENGL`, legacy `REF_GL`) to the window handed to `qrCreateInstance`, or Vulkan swapchain creation fails. Create a Vulkan/plain window (`SDL_WINDOW_VULKAN`, or a software-window init path on engines whose video subsystem otherwise creates GL) and skip all GLX/WGL/`SwapBuffers` calls while the QuakeRay renderer is active.
- **Isolate X11 headers:** `<X11/Xlib.h>` and `<SDL_syswm.h>` define unprefixed macros that break C++ enums and NVRHI headers. Include them in a single dedicated translation unit and immediately `#undef None Bool True False Status Success Always Convex Complex TileShape`.
- **`QR_PRESENT_MODE_IMMEDIATE` fallback:** On Linux drivers/compositors that do not expose `VK_PRESENT_MODE_IMMEDIATE_KHR`, `qrStartFrame` returns `QR_FEATURE_UNAVAILABLE` (producing black frames and log spam if unhandled). Catch `QR_FEATURE_UNAVAILABLE` on `QR_PRESENT_MODE_IMMEDIATE` and retry with `QR_PRESENT_MODE_VSYNC` and `maxFrameLatency = 1`.

#### Instance Ownership, Shared GPU Context, & Spatial Boundary
- Create **one** `QrInstance` per window (`qrCreateInstance` or `qray::qrCreateInstanceWithGpuRequirements`). Never create a secondary Vulkan/NVRHI device or swapchain for the same target.
- **Shared/external `VkDevice` rules (see [gpu-context.md](gpu-context.md) & [host-driver-contract.md](host-driver-contract.md)):** The SDK always creates and owns the single Vulkan/NVRHI device. C++20 hosts needing custom device extensions, features, queues, or formats must negotiate them upfront via `qray::qrCreateInstanceWithGpuRequirements`, obtain borrowed NVRHI/Vulkan handles via `qrGetGpuContext`, and synchronize host queue work cleanly around SDK frame boundaries.
- Immediately after instance creation — **before any spatial upload or frame draw** — declare your host axis convention via `qrSetSpatialConvention`:
  ```cpp
  QrSpatialConvention spatial{};
  spatial.size = sizeof(QrSpatialConvention);
  spatial.version = QR_SPATIAL_CONVENTION_VERSION;
  spatial.sceneXAxis = QR_AXIS_POSITIVE_X;
  spatial.sceneYAxis = QR_AXIS_POSITIVE_Y;
  spatial.sceneZAxis = QR_AXIS_POSITIVE_Z;
  spatial.hostIsRightHanded = QR_TRUE;
  spatial.reserved0 = 0;
  qrSetSpatialConvention(qrayInstance, &spatial);
  ```
- **Mirrored spatial frames (`det < 0`):** If `spatialFrame.IsMirrored()` (for example a left-handed host mapped onto right-handed scene space), `SpatialFrame::ReversesWinding` (`Source/SpatialFrame.cpp`), `ShouldReverseRasterizedWinding` (`Source/SpatialFrame.h`), and `SpatialPolygonalLight` (`Source/VulkanDevice.cpp`) automatically reverse triangle index winding on uploaded/rasterized geometries and swap `positions[1] <-> positions[2]` on polygonal lights. Note that `qrUpdateGeometryTransform` raises `QR_CANT_UPDATE_TRANSFORM` if a transform changes the determinant sign relative to the upload.
- **Keep unit conversion at one strict boundary:** QuakeRay's canonical editor/host convention is `40 Quake units = 1 meter` (`kEditorUnitsPerMeter = 40.0f`, `0.025f` m/unit). Convert **all** world positions, bounding boxes, light radii, reach, area-light corners/areas, camera position, near/far planes, `rayLength`, glass thickness, `radianceCacheCellSize`/`LodDistance`, `ssdoRadius`, `lightVolumeLocal` `bounds`/`halfExtents`, and fog distances to meters in a single spatial conversion layer (`EditorSpatial` for shared hosts). Never convert coordinates twice, and keep `QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SWAPCHAIN` UI draws in **pixels**.
- **Exact Quake-axis -> `QrDrawFrameInfo::view` formula (column-major):** For a Quake camera at `origin` (converted to meters) with orthonormal basis `axis[0] = forward`, `axis[1] = left`, `axis[2] = up`, derive OpenGL/Vulkan view axes `right = -axis[1]`, `up = axis[2]`, `back = -axis[0]`:
  ```cpp
  // Column-major 4x4: view[col * 4 + row]
  const float r[3] = { -axis[1][0], -axis[1][1], -axis[1][2] }; // +X right
  const float u[3] = {  axis[2][0],  axis[2][1],  axis[2][2] }; // +Y up
  const float b[3] = { -axis[0][0], -axis[0][1], -axis[0][2] }; // +Z backward (-forward)
  view[0]  = r[0]; view[4]  = r[1]; view[8]  = r[2]; view[12] = -(r[0]*pos[0] + r[1]*pos[1] + r[2]*pos[2]);
  view[1]  = u[0]; view[5]  = u[1]; view[9]  = u[2]; view[13] = -(u[0]*pos[0] + u[1]*pos[1] + u[2]*pos[2]);
  view[2]  = b[0]; view[6]  = b[1]; view[10] = b[2]; view[14] = -(b[0]*pos[0] + b[1]*pos[1] + b[2]*pos[2]);
  view[3]  = 0.0f; view[7]  = 0.0f; view[11] = 0.0f; view[15] = 1.0f;
  ```
- **Core SDK numerical & ABI invariants:** Shaders normalize metric vectors via `safeNormalize`, square perceptual roughness (`alpha = roughness^2`) inside GGX, enforce fixed-width `uint32_t` enums via `QR_ENUM_UINT32` (safe under Clang `-fsanitize=enum`), and enforce a `25 µm` (`2.5e-5 m`) ray clearance / `TMin` floor (`Source/Shaders/RayClearance.hlsli`).

#### Mandatory `QrInstanceCreateInfo` & `QrDrawFrameInfo` Contracts & Radiometric Calibration

Zero-initializing structs vs passing `nullptr` triggers distinct SDK code paths — check every row carefully:

| Scope & Field | Required Value / Contract | What Breaks If Wrong |
|---|---|---|
| `createInfo.allowGeometryWithSkyFlag` | `QR_TRUE` when using `QR_GEOMETRY_VISIBILITY_TYPE_SKY` | Sky surfaces fail or throw `QR_WRONG_ARGUMENT` (mutually exclusive with `WORLD_2` / `RAY_CULL_WORLD_2_BIT`). |
| `createInfo.pShaderFolderPath` | Path **ending with trailing `/`** | Shader path concatenation fails to find `.spv` binaries. |
| `createInfo.original*TextureIsSRGB` | Albedo = `QR_TRUE`; RME = `QR_FALSE`; Normal = `QR_FALSE` | sRGB-decoding RME/Normal corrupts roughness, emission, and tangent normals. |
| `createInfo.pbrTextureSwizzling` | `QR_TEXTURE_SWIZZLING_ROUGHNESS_METALLIC_EMISSIVE` | Swaps R/M/E channels across all materials. |
| `createInfo.rasterizedVertexColorGamma` | `QR_TRUE` | Classic 8-bit sRGB vertex colors wash out on raster overlays/HUD. |
| `createInfo.rasterizedSkyCubemapSize` | `> 0` (e.g. `512` or `1024`) | `0` throws `QR_WRONG_ARGUMENT` at `qrCreateInstance` (`Source/VulkanDevice_Init.cpp`). |
| `createInfo.primaryRaysMaxAlbedoLayers` / `indirectIlluminationMaxAlbedoLayers` | `<= 3` (`max <= 3`) | `> 3` throws `QR_WRONG_ARGUMENT`. |
| `createInfo.pBlueNoiseFilePath` | Strictly `128x128x64` `R8G8B8A8_UNORM` (`BlueNoise_LDR_RGBA_128.png`) | Instance creation fails (`QR_ERROR_CANT_FIND_BLUE_NOISE` or format mismatch). |
| `drawInfo.rayCullMaskWorld` | Non-zero bitmask including `WORLD_0` (and `SKY` if enabled) | `0` blanks the entire ray-traced world. |
| `drawInfo.rayLength` | Full map diagonal in meters (`>= max(4096, mapDiag * 2.5) / 40`) | `0` clamps to `0.0025 m` (black/clipped world; max ceiling `250,000 m`). |
| `drawInfo.worldUpVector` | Explicit host up axis (`{0, 0, 1}` for Z-up Quake) | `{0, 0, 0}` silently falls back to Y-up `(0, 1, 0)` on identity convention (overwritten to `{0,0,1}` when `!spatialFrame.IsIdentity()`). |
| Swapchain / `pRenderResolutionParams->customRenderSize.width` | **Even integer** (`width % 2 == 0`) | `RenderResolutionHelper::Width()` rounds odd widths up (`w + w % 2`) to satisfy `gu->renderWidth % 2 == 0`, causing a 1-px mismatch on odd widths. |
| `drawInfo.currentTime` | Monotonically advancing seconds | Time jumps `> 1 s` or camera teleports `> 2.5 m` reset eye adaptation (`Tonemapping.cpp`). |
| `drawInfo.pTonemappingParams` (+ `drawInfo.disableEyeAdaptation`) | **Non-null explicit block** (`tonemapType = QR_TONEMAP_MODE_SDR` (`5`) or `QR_TONEMAP_MODE_AGX` (`4`), `tonemapPower = 1.0f`, `luminanceWhitePoint = 20.0f`, `chromaPreservation = 0.8f`, `highlightDesaturation = 0.0f`, `minLogLuminance = -8.0f`, `maxLogLuminance = 0.0f`, `exposureBias = 0.0f`; `effects_policy.h` `QR_DEFAULT_*`). Set `disableEyeAdaptation = QR_TRUE` for deterministic tests. | `nullptr` activates `QR_TONEMAP_MODE_SDR` (`ApplySdrLightingUniforms`: `22x` light gain, `0.22` ambient floor, `1.5x`/`4.8x` sky scale, `-3.9..-2.8` log luma, `whitePoint = 10.0`). Passing a **non-null zero-initialized** struct turns tonemapping `OFF` (`tonemapType = 0`, `tonemapPower = 0`, `chromaPreservation = 0`)! |
| `drawInfo.pBloomParams` | **Non-null** with `bloomIntensity = 0.0f`; use `postEffectParams.pBloom` instead | `nullptr` activates legacy bloom (`bloomIntensity = 1.0f`, `bloomEmissionMultiplier = 64.0f`), massively over-blooming emissives. |
| `drawInfo.pTexturesParams` | If non-null, initialize `normalMapStrength`, `emissionMapBoost`, **all 64 `lightStyleScales` to `1.0f`**, and `samplerAnisotropy` (`0` = default 16x clamped to device limit, `1` = off, `2`/`4`/`8`/`16`) | Zero-initialized struct zeroes normal maps, emission, and every lightstyle; setting `samplerAnisotropy = 1` disables anisotropic filtering! |
| `drawInfo.pIlluminationParams` | Either `nullptr` / `idTech8Configured = QR_FALSE` (turns **all Wave 3 id Tech 8 modules ON** with `cellWorldSize = 2.0f`, `restirEnabled = 1`, `lightGridEnabled = 1`, `lightVolumeEnabled = 1`, `radianceCacheEnabled = 1`, `finalGatherEnabled = 1`, `ssdoEnabled = 1`, `transparencyFroxelEnabled = 1`, `asyncComputeEnabled = 1`) **or** explicit `idTech8Configured = QR_TRUE` with all fields populated (`cellWorldSize = 2.0f`, `denoiserEnabled = QR_TRUE`, `giBounceRays = 1.0f`, etc.). | Passing a **non-null zero-initialized** struct (even with `idTech8Configured = QR_FALSE`) clamps `cellWorldSize` to `2.5e-5 m` and sets `denoiserEnabled = 0` and `giBounceRays = 0` (`FillUniformBaseIllumination` in `VulkanDevice.cpp`)! |
| `pSkyParams` radiometry | `skyColorMultiplier = 0.1f`, `skyLightMultiplier` in `0..8` | Uncalibrated values (e.g. `64`) saturate shadows/ASVGF; opaque raster skybox hides procedural sky behind it. |

- **HDR Display Control (`Include/qray/qray.h`):** Hosts can configure HDR swapchains via `qrSetHdrDisplay(instance, &hdrInfo)` (`QR_HDR_DISPLAY_MODE_OFF = 0`, `HDR10_PQ = 1`, `SCRGB = 2`, `AUTO = 3`, `peakBrightnessNits`, `paperWhiteNits`) and query live support from any thread using the lock-free snapshot `qrGetHdrDisplayStatus(instance, &status)`. `EditorSceneRuntime::PopulateDrawFrame` calls `qrSetHdrDisplay` and syncs `settings.hdrDisplaySupported/Active/ActiveMode` automatically.

#### Frame Lifecycle, Thread Safety, Parallel Uploads, Dynamic BLAS Controls, `vid_restart`, Resource Caps, `uniqueID` Namespaces, & Config Shadowing
- **Strict per-frame lifecycle:** Call `qrStartFrame` (if a previous call aborted early and returns `QR_FRAME_WASNT_ENDED`, close/recover cleanly) -> optional `qrAcquireFrame` -> geometry, light, raster, and sky uploads -> `qrDrawFrame`.
  - Raster uploads outside a started frame are **silently dropped** (`Source/VulkanDevice.cpp`); `qrChangeAnimatedMaterialFrame` throws `QR_FRAME_WASNT_STARTED`.
  - `qrCreateMaterial` / `qrUpdateMaterialContents` calls issued before a frame queue into staging buffers and must be flushed before `qrDestroyInstance`.
- **Multithreaded host uploads, upload lanes, dynamic BLAS reuse, & parallel RHI recording:**
  - Inside an active frame (`qrStartFrame` .. `qrDrawFrame`), hosts may upload dynamic geometry/light/material data concurrently across worker threads (`qrUploadGeometry` with `QR_GEOMETRY_TYPE_DYNAMIC`, `qrUploadLanePush`/`qrUploadLanePop` + `qrSetUploadLockTracing` + `qrUploadLockStatsReset`/`qrGetUploadLockStats` for per-lane contention profiling, `qrCreateMaterial`/`qrUpdateMaterialContents`/`qrDestroyMaterial`, and deferred light uploads wrapped by `qrBeginDeferredLightUploads`/`qrEndDeferredLightUploads`/`qrFlushDeferredLightUploads` on slots `0..63`), while `qrStartFrame`, `qrAcquireFrame`, `qrDrawFrame`, `qrDestroyInstance`, static world submissions (`qrBeginStaticGeometries`/`qrSubmitStaticGeometries`), and `qrUploadRasterizedGeometry` remain serialized on the frame owner thread.
  - High-churn dynamic geometry can use `qrSetDynamicShapeSortedReuse`, `qrSetDynamicShapeHeadroom`, `qrSetDynamicShapeRefit`, `qrSetMovableBlasRefit`, `QrGeometryUploadInfo::instancedMeshKey` (resident BLAS + TLAS instancing), and `qrResetInstancedMeshes` to avoid exceeding `MAX_BOTTOM_LEVEL_GEOMETRIES_COUNT = 4096` or triggering BLAS reallocation spikes.
  - `Source/RHI/RhiCommandRecorder` automatically records independent RHI passes across parallel worker threads when enabled (`QRAY_PARALLEL_CMD_RECORD=0` forces single-threaded recording for diagnostics or bisection).
  - Do **not** drive multiple instances concurrently across external threads, and on teardown let `qrDestroyInstance` drain in-flight work (`vkDeviceWaitIdle` + `FrameState::ResetForDestroy()` + `CommandBufferManager::DiscardPendingCommands()`). On minimized / 0-extent swapchain frames, `Swapchain::AcquireImage` aborts early without throwing so hosts can skip rendering cleanly.
- **`vid_restart`, teardown order, & 4096 texture limit:**
  - Always call `sceneRuntime.DestroyGpuResources(instance)` **before** `qrDestroyInstance(instance)` (or call `sceneRuntime.ResetGpuHandlesOnly()` if the instance was already destroyed).
  - Across `vid_restart`, recreate UI and lazy-cached `QrMaterial` handles while preserving engine handle (`qhandle_t`) tables so game VMs keep valid indices.
  - Always free per-map materials on map unload — leaking materials across level transitions hits the hard `TEXTURE_COUNT_MAX = 4096` cap (`Source/Const.h`).
- **One directional light per frame:** Guard `qrUploadDirectionalLight` so it runs at most once per frame (`Source/LightManager.cpp` throws `Only one directional light is allowed`).
- **Never copy `EditorFrameParams`:** `EditorFrameParams::postEffects` (`editor/EditorSettings.h`) stores self-referential pointers (`pBloom`, `pVignette`, `pFilmGrain`, `pSharpen`, `pCrt` etc.) to sibling members inside the same struct. Copying `EditorFrameParams` leaves dangling pointers into the source object; populate it in place via `BuildEditorFrameParams` / `PopulateDrawFrame`.
- **`qrUpdateGeometryTransform` determinant sign flip:** `VulkanDevice::UpdateGeometryTransform` throws `QR_CANT_UPDATE_TRANSFORM` if a transform changes the determinant sign (reverses triangle winding). Re-upload the geometry instead of calling `qrUpdateGeometryTransform`.
- **Multiple `RenderScene` calls & `renderUiOnly`:** Classic engines often call `RenderScene` multiple times per frame for 3D HUD models (`RDF_NOWORLDMODEL`), skybox portals (`RDF_SKYBOXPORTAL`), or mirrors/cameras. Guard secondary calls so they never overwrite the main world camera, and set `drawInfo.renderUiOnly = QR_TRUE` on pure menu/console/loading frames.
- **Reserved `uniqueID` namespaces & duplicate behavior:**
  - Duplicate static geometry `uniqueID` throws `QR_WRONG_ARGUMENT`; duplicate **dynamic** geometry `uniqueID` in the same frame **silently drops the draw** (`Source/VulkanDevice.cpp`).
  - `EditorSceneRuntime`, `EditorOverlayPipeline`, `EditorDtalPipeline`, `Source/LiquidWaveMesh.cpp`, and `EditorApp` reserve these ID ranges:

    | Reserved `uniqueID` Range | Owner |
    |---|---|
    | `1 .. N` | Static world surfaces (`surfaceIndex + 1`) |
    | `0x100000000ull + surfaceIndex + 1` | Cutout backing surfaces (`EditorSceneRuntime`) |
    | `0x50000000ull + (overlaySurfaceIndex << 8) + (stageIndex & 0xFF)` | Dynamic emissive overlays (`EditorOverlayPipeline`) |
    | `0x60000000ull + (decorationIndex << 8) + (section & 0xFF)` / `0x61000000ull+` | Animated or dragged model decorations & cutout backings (`EditorSceneRuntime::UploadDynamicDecorations`) |
    | `2` | Sun directional light (`EditorSceneRuntime::UploadSun`) |
    | `0xFFFFull + i` (`kEditorFirstLightUniqueID`) | Map point/spot lights |
    | `0x1FFFFull + i` (`kEditorFirstCustomLightUniqueID`) | Custom authored lights |
    | `0x2FFFFull` / `0x30000ull` | Editor torch / preview light |
    | `0x3FFFFull + i` (`kEditorFirstEmissiveLightUniqueID`) | Static DTAL emissive area lights |
    | `0x70000000ull+` / `0x70000001ull` / `0x71000000ull+` | Editor multi-section & single-mesh preview models (`kPreviewModelUniqueId`) + preview backing |
    | `0x72000000ull + pieceIdx * 32 + ...` | Editor physics/dismember preview pieces & meat caps (`kPhysicsPreviewBaseUniqueId`, `EditorPhysicsPanel.cpp`) |
    | `index + 1` (GPU emitter namespace) | GPU particle emitters (`EditorSceneRuntime::UploadParticleSystems`) |
    | `uniqueID ^ 0x517CC1B727220A95ull` (`kSteepSplitUniqueIdMask`) | Internal SDK steep-wave liquid split geometry (`Source/LiquidWaveMesh.cpp`) |
    | `(1ull << 60) \| ((surfaceIndex + 1) << 32) \| faceIndex` | DTAL proxy point lights (`EditorDtalPipeline.cpp`) |
    | `(2ull << 60) \| entityId` | Static BSP alias instances (`Scene.cpp`) |
    | `(3ull << 60) \| (decorationIndex + 1)` | Placed decorative model instances (`EditorSceneRuntime`) |

  - **Host rule:** Allocate all runtime dynamic geometry, dynamic submodels, dynamic dlights, and dynamic mesh DTAL emitters in disjoint upper ranges (for example `>= 0x4000000000000000ull`, avoiding bit patterns that XOR with `0x517CC1B727220A95ull` into reserved liquid IDs).
- **Archived config cvar shadowing (`q3config.cfg` / `config.cfg`):** Engine cvars marked `CVAR_ARCHIVE` persist stale values in user configs, silently overriding updated code defaults (e.g. `restir`, `skyboxRadius`, `envShellScale`) and stomping editor-authored `config.cfg` on map load! Load authored map configs **first**, clear the `modified` flags on RT cvars immediately after map load, and per frame apply engine cvars with `onlyModified = true` so only explicit live user changes override authored scenes. For authored/custom UI testing and unbiased headless benchmarks, pass `+set sv_pure 0`, `+set fs_homepath <build_dir>`, and `+set com_maxfpsUnfocused 0`.

### 1.3 id Tech 8 GPU Lighting Architecture, Light Uploads, Stable `uniqueID`s, & Optional Sky Visibility

> **Host Implementation Checklist:** [features/lighting-and-gi.md](features/lighting-and-gi.md) (`LGT-01`..`LGT-14`)

QuakeRaySDK's lighting pipeline (`Wave 3 id Tech 8`) is completely host-independent: every uploaded local light automatically feeds the GPU lighting structures without any host-side cluster light list construction.

#### 1. All Light Upload APIs, Limits, & Radiometric Units
Re-upload every active logical light per frame (or use deferred slots `0..63` via `qrBeginDeferredLightUploads` / `qrEndDeferredLightUploads` / `qrFlushDeferredLightUploads` for parallel producers):
- **`qrUploadDirectionalLight`** (`QrDirectionalLightUploadInfo`): Max **1** per frame (`LightManager.cpp`). `color` is **irradiance**; `direction` is unit vector; `angularDiameterDegrees` sets penumbra softness (`0.05` default in Quake editor).
- **`qrUploadSphericalLight`** (`QrSphericalLightUploadInfo`) & **`qrUploadSpotLight`** (`QrSpotLightUploadInfo`): Up to `QR_MAX_REGISTERED_LIGHTS = 4095` total registered lights (slot 0 reserved for directional sun). `color` is **relative emitted power** (the SDK divides by `pi * max(0.000125, radius)^2` internally); spot cone `angleInner`/`angleOuter` are half-angles in **radians**.
  - *Unit scale note:* Quake hosts using `EditorSpatial` scale Quake `light` colors by `1 / 1600` (`kEditorUnitsPerMeter^2`) at the metric boundary so they match meter-native radiometry; pure metric engines pass relative power directly without multiplying by `1600`.
- **`qrUploadPolygonalLight`** (`QrPolygonalLightUploadInfo`): Triangle emitter (`positions[3]` in meters, `color` relative power). `SpatialPolygonalLight` automatically swaps `positions[1] <-> positions[2]` when `spatialFrame.IsMirrored()`.
- **`qrUploadTexturedAreaLight` / `qrUploadTexturedAreaLights`** (`QrTexturedAreaLightUploadInfo`) & **`qrUploadDtalGroups`** (`QrDtalGroupUploadBatch`, `QR_DTAL_MAX_UPLOAD_MEMBERS = 131072`): Area emitters with `color` in **radiance** and metric `area` in **m²** (`power = luma(color) * area * meanEmiss`), optional cone/projector parameters (`angleInner`/`angleOuter`/`projector`), and optional `lightShafts` flags.
- **Dim filtering & auto LightGrid reach:** `LightManager::IsColorTooDim` drops lights where `r + g + b < kLightMinColorSum` (`0.0001f`). Native LightGrid culling reach is auto-estimated as `clamp(sqrt(power / 1e-3) + radius, 4.0f, 64.0f)` meters (or uses explicit `reach` on DTAL groups). Hosts can override reach per light via `qrSetLightGridReachOverrides(instance, pUniqueIds, pReaches, count)`.

#### 2. Why Stable `uniqueID`s Across Frames Are Mandatory
Never allocate fresh sequential light IDs each frame! Three GPU subsystems key on persistent light `uniqueID`s:
1. **Direct ReSTIR Temporal Reservoir Remapping (`LightManager::FillMatchPrev`):** Maps previous-frame light array indices to current-frame indices via `BINDING_LIGHT_SOURCES_INDEX_PREV_TO_CUR` (`RestirSampling.hlsli`). Unstable IDs break temporal reuse on every frame, destroying convergence.
2. **Targeted `DirtyLightPolicy` Invalidation (`LightManager::UpdateDirtyLightAabbs`):** Diffs current vs previous finalized lights by `uniqueID`. When a light appears, vanishes, moves, or changes significantly, it emits a `DirtyLightAabb` (`ttlFrames = 8` on `LightVolume`, `screenStaleFrames = 2` on Final Gather). Rotating `uniqueID`s every frame looks like every light disappearing and respawning simultaneously, thrashing `LightVolume` probes and Final Gather caches!
3. **`qrSetLightGridReachOverrides` & `lightUniqueIdIgnoreFirstPersonViewerShadows`:** Both match lights strictly by `uniqueID`.

#### 3. The 8 Wave 3 id Tech 8 Modules (All ON by Default via `pIlluminationParams == nullptr` or `idTech8Configured == QR_FALSE`)
1. **Cascaded GPU Light Grid (`LightGrid.{h,cpp}`, `CmBuildLightGrid.comp.hlsl`):** `lightGridEnabled = 1`. Builds **8 nested cascades** x `16³` (`32,768` cells, base 2 m cell, 16 m camera snap) using `4×4×4` groupshared **15-axis SAT OBB culling (`ShLightGridObb`)** and up to **128 fast light IDs/cell** plus a **streaming per-cell tail reservoir** (`{tailLightIndex, tailWeightSum}`). Queryable on CPU via `qrGetLightGridStats`, `qrGetLightGridList`, and `qrGetLightGridTail`.
2. **2-Pass Wyman 2023 Pairwise MIS Direct ReSTIR (`RtRaygenDirectInitial` + `RtRaygenDirect`):** `restirEnabled = 1`, `restirCandidates = 8` (`1..64`). Performs temporal + spatial resampling over LightGrid cells (or global light list on uncovered cells) with `prevToCur` remapping and strictly 1 shadow ray/pixel. *(Supersedes legacy advice recommending `rt_restir 0`.)*
3. **World Radiance Cache (`RadianceCache.{h,cpp}`):** `radianceCacheEnabled = 1` (`0.25 m` base cell, `25.6 m` LOD distance, `30`-frame age, `radianceCacheSplitEnabled = 1`). `262,144 × 16 B` GPU hash cache + 1 MiB active tags (`4`-slot probing) plus compacted `DispatchIndirect` split & **same-frame warmup** (`CmPrepareWrcWarmupIndirect` -> `CmWrcWarmupShade`) so secondary misses do not go black for a frame.
4. **Compute `RayQuery` Cascaded & Streaming Local Irradiance Volumes (`LightVolume.{h,cpp}`):** `lightVolumeEnabled = 1`, `lightVolumeWeight = 0.25f`, `lightVolumeRays = 16` (`16..64`). Runs **6 toroidal cascades** (`16³`, 16 m base bounds, 128 m teleport reset) + **32 active `10³` streaming local slots** selected from up to `QR_LIGHT_VOLUME_MAX_LOCAL = 100` `QrLightVolumeLocal` room AABBs (`origin` + non-uniform `halfExtents` or cubic `bounds`, auto-generatable via `qrGenerateLocalLightVolumes`). Stores octahedral `RGB9E5` color + `RG16F` Chebyshev directional visibility atlases.
5. **0-Shadow-Ray RGB 2-Band SH Final Gather (`RhiIdTech8GiPass`):** `finalGatherEnabled = 1`, `finalGatherQuality = 0` (`1/2 × 1/2`; `1` = `1/4 × 1/4`), `restirGiEnabled = 0`. Traces diffuse bounce rays with **0 indirect shadow rays**, resolving hit radiance across **Tier 1** Screen-Space Cache -> **Tier 2** WRC (+ same-frame warmup) -> **Tier 3** LightVolume, denoised with a `< 4 KiB` FP16 `groupshared` separable spatial filter (`hitDistance`-weighted) and temporally upscaled. Setting `finalGatherEnabled = 0` falls back to legacy `RtQ2Indirect.rgen.hlsl` + optional `restirGiEnabled = 1` + `CmQ2AtrousLF`.
6. **Standalone 3-Tier Indirect Specular (`RhiIdTech8Specular`):** Independent from diffuse Final Gather: **Tier 1** Hi-Z SSR (`CmBuildHiZDepth`) with behind-glass support -> **Tier 2** glossy `RayQuery` + WRC/LightVolume -> **Tier 3** rough LightVolume octahedral atlas, with `isDynamic`/`FIRST_PERSON` temporal isolation.
7. **Relief POM Horizon SSDO & Contact Shadows (`CmSsdoTrace` + `CmSsdoDenoiseTemporal`, `traceScreenContactShadow`):** `ssdoEnabled = 1`, `ssdoStrength = 1.0f`, `ssdoRadius = 0.45 m`. Marches `Q2ViewDepth` + `Motion.w` (`pomRayDist`) for high-frequency Relief POM crevice occlusion, bent normals, and cone specular occlusion (while automatically attenuating baked `computeParallaxCavityAO`), plus short-range post-ReSTIR screen contact shadows on the winning direct light.
8. **Merged Wronski Transparency & Light-Shaft Froxels, Multi-Window Async Compute, Streamlined 4-Pass Compose, Portals, & Shadow Map Pass:** `transparencyFroxelEnabled = 1`, `transparencyFroxelQuality = 1` (`0`: `64×36×32`, `1`: `96×54×48`, `2`: `128×72×64`), `transparencyFroxelBlend = 1.0f`, `asyncComputeEnabled = 1` (Windows `#1a`, `#1b`, `#2` with lock-free async `RayStats`). `fltEnable[1] = 1.0f` selects Streamlined Compose (`5×5` CLT motion antilag + 4-pass `CmQ2Atrous`, skipping `CmQ2Gradient*` and skipping `CmQ2AtrousLF` when `finalGatherEnabled == 1`). `RhiShadowMapPass` maintains a `4096×4096` D32 sun shadow map automatically; `qrUploadPortal` supports up to `63` portals (`0..62`); and `qrGetIdTech8GpuTimings` reports all 17 Wave 3 sub-pass GPU timings.

#### 4. Clusterless Hosts vs. Optional `qrUploadClusterSkyVisibility` (`<= 8191` Clusters)
- **Clusterless hosts:** Leave `QrVertex::cluster = 0` and do **not** call `qrUploadClusterSkyVisibility`. `LightManager` initializes `clusterSkyVis` to all `0xFF` (all clusters sky-visible), and `q2ClusterSeesSky(0)` returns `true`. Everything (primary, ReSTIR, LightGrid, WRC, FinalGather, SSR, glass, water) works identically. *Exception:* `CmSmokeLight.comp.hlsl` checks `(puff.cluster != 0u) && q2ClusterSeesSky(puff.cluster)` — set `QrVertex::cluster = QR_CLUSTER_NONE` (`~0u`) on **volumetric smoke** puffs if you want unclustered smoke to receive direct sunlight.
- **BSP / portal hosts supplying sky visibility (`qrUploadClusterSkyVisibility`):**
  - `QrVertex::cluster = 0` is reserved for solid/outside (`engineCluster c >= 0` shifts to `c + 1`); `QR_CLUSTER_NONE` (`~0u`) marks unclassified/self-lit points.
  - `QrClusterSkyVisibilityUploadInfo::pClusterSkyVisibility` is a **1-shifted bitset**: bit `c` of byte `c / 8` is `1` when SDK cluster `c` can see the sky (`Source/LightManager.h`, capped at `Q2_MAX_CLUSTERS = 8192`). Maps exceeding `8191` non-solid leaves/clusters must fold leaves into `<= 8191` spatial clusters in `EditorWorldClusters` (also used by `qrGenerateLocalLightVolumes`), with solid-leaf boundary nudging (`ResolveEditorLightCluster` / `NearbyBspClusterForPoint`) along `±1, ±2, ±4, ±8` offsets so vertices/lights on split planes don't drop into solid cluster `0`.
  - Always tag `SURF_SKY` brushes/portals with `QR_GEOMETRY_VISIBILITY_TYPE_SKY` even when combined with `SURF_NODRAW`.

### 1.4 Static World, Moving Brush Submodels, Overlays, Materials, Lightstyles, & Diagnostics

> **Host Implementation Checklists:** [features/core-rendering-and-world.md](features/core-rendering-and-world.md) (`CORE-04`..`CORE-11`), [features/materials-and-optics.md](features/materials-and-optics.md) (`MAT-01`..`MAT-10`), [features/sky-fog-and-atmosphere.md](features/sky-fog-and-atmosphere.md) (`SKY-01`..`SKY-08`)

| Scene Category | SDK Mechanism | Key Implementation Notes |
|---|---|---|
| **Static World Geometry** | `qrBeginStaticGeometries` -> `qrUploadGeometry` -> `qrSubmitStaticGeometries` | Group draws by material/pass-through type (`OPAQUE`, `ALPHA_TESTED`, `GLASS`, `WATER`, etc.). Guard `Begin`/`Submit` with RAII (`StaticGeometryGuard`) so early returns never leave static upload open. |
| **Inline Brush Submodels** (`*1..*N`: doors, plats, trains, rotators) | `includeInlineSubmodels = false` + synchronous `LUMP_MODELS[1..N]` parse in `LoadWorld` + per-frame `QR_GEOMETRY_TYPE_DYNAMIC` world-space upload (or `STATIC_MOVABLE` + `qrUpdateGeometryTransform`) | Parse `LUMP_MODELS[1..N]` synchronously inside `LoadWorld` *before* client `RegisterModel("*1")` / `ModelBounds` runs; invalidate stale submodels on map reloads while keeping `numSurfaces == 0` trigger/origin submodels `valid = true` with intact `mins`/`maxs`; group submodel faces by shader/material (staying well under `MAX_BOTTOM_LEVEL_GEOMETRIES_COUNT = 4096`). Upload moving `*1..*N` brush geometry every frame in world space as `QR_GEOMETRY_TYPE_DYNAMIC` with an explicit 3×4 **identity** `QrGeometryUploadInfo::transform`, per-vertex nudged clusters (`pos + normal * 2.0u` -> `pos` -> world centroid -> `entityCluster`), `QR_GEOMETRY_UPLOAD_RECEIVE_DECALS_BIT` (if decals should stick), and full `alphaTested` / `twoSided` / overlay / `metallicEnvBase` classification — skipping MD3/MD2 winding flips and alias raster-env shortcuts (`!isBspSubmodel`). Use `STATIC_MOVABLE` + `qrUpdateGeometryTransform` only for local-space slots whose determinant sign never flips. Skip invisible `func_areaportal` / trigger / origin brushes. See Pitfall 33. |
| **Double-Sided (`cull none`) Traced Geometry** | Duplicated back-face triangles on `twoSided` surfaces | Under `rayCullBackFacingTriangles = QR_TRUE`, thin banners, grates, foliage, and arches vanish from behind. Duplicate vertices with negated normals and reversed triangle indices (`i0, i2, i1`) on all ray-traced `twoSided` geometry (world, dynamic models, preview). |
| **Multi-Stage Overlays, Stage Toggles, Promotion & `force_rasterize`** | `qrUploadRasterizedGeometry` + `EditorMaterialParams` (`disabledStagesMask`, `mirror`, `forceRasterize`) | Use `..._DEFAULT` for world animated/additive/blended passes, `..._SKY` for sky passes (`pViewProjection == nullptr`, `pViewport == nullptr`, zero scissor), and `..._SWAPCHAIN` for 2D HUD/console/menus (**Vulkan Y-down NDC**; never pass `DEPTH_TEST \| DEPTH_WRITE` on `SWAPCHAIN`). `disabledStagesMask` disables individual stages across `EditorOverlayPipeline`, baked emissives, and env PBR masks. `EditorMaterialPromotesOverlayToTraced` (`EditorMaterial.cpp`) promotes `isOverlayOnly` surfaces to traced geometry for `mirror`, `Glass`, and `Water` (unless `waterKeepOverlays` is true). `force_rasterize` surfaces (`PartitionSurfaceForUpload`) split out of static BLAS into `m_forceRasterizedBatches` and draw via `UploadForceRasterizedSurfaces` inside `UploadWorldOverlays` (always check `HasForceRasterizedSurfaces()` before skipping overlays, and re-upload static geometry when `HasForceRasterizedSetChanged()`). |
| **Animated & Updateable Materials** | `qrCreateAnimatedMaterial` / `qrChangeAnimatedMaterialFrame`; `QR_MATERIAL_CREATE_UPDATEABLE_BIT` | Use animated materials for `animMap` stages (must call `qrChangeAnimatedMaterialFrame` inside a started frame). Use `QR_MATERIAL_CREATE_UPDATEABLE_BIT` + `qrCanUpdateMaterialContents` / `qrUpdateMaterialContents` for cinematics/dynamic video textures; retain CPU `uiSourceRgba` buffers when rebuilding UI materials across texture-filter changes. |
| **Water Optics, Normal Smoothing, & SSS Translucency** | `QR_GEOMETRY_UPLOAD_WATER_PARAMS_BIT` (`QrWaterMaterialParams`), `Source/WaterSmoothing.h`, `QR_GEOMETRY_UPLOAD_SUBSURFACE_BIT` | `EditorMaterialParams` provides full per-material water tuning (`waterMode` Auto/Volume/Waterfall, `waterColor`, `waterTransparency`, `waterIor`, `waterThickness`, `waterReflection`, `waterWaveSpeed`/`Strength`/`Scale`, `waterFlowStretch`, `waterTextureBlend`, `waterScrollU/V`, `waterFoamIntensity`/`Width`/`Scale`/`Color`, `waterKeepOverlays`), packed by `Source/WaterPacking.h` into `WaterMaterial.hlsli` (`LiquidOptics.hlsli`); `WaterSmoothing.h` welds/smooths water & acid normals (`6 mm`, `68°` crease) unless `EXACT_NORMALS_BIT` is set. For organic/translucent materials, `ApplyEditorSubsurface` (`EditorMaterial.cpp`) enables `QR_GEOMETRY_UPLOAD_SUBSURFACE_BIT` (`SubsurfacePacking.h`, `SubsurfaceTranslucency.hlsli`) on `OPAQUE`/`ALPHA_TESTED` surfaces when `sssEnabled && sssStrength > 0 && sssRadius > 0`. |
| **Relief POM, Cavity AO/SSDO, Auto-Mirror, PBR Toggles & Bump/Gloss Quality** | `texture_height` (`EditorTextureSlot::Height`), `parallax_scale` (`layerColors[2].data[2]`), `EditorMaterialParams` (`emissiveEnabled`, `glossEnabled`, `sssEnabled`) | Relief POM (`setupParallaxGeometry` in `Source/Shaders/HitInfo.hlsli`) runs only when a normal map is bound (`!heightTexture.empty()` in editor), layer-2 albedo is unbound (`materials[2][MATERIAL_ALBEDO_ALPHA_INDEX] == MATERIAL_NO_TEXTURE`), the surface is not glass/water/SSS, and `parallax_scale` (clamped `[0, 0.25]`) `> 1e-4`. `computeParallaxCavityAO` darkens primary albedo in `[0.45, 1.0]` and automatically attenuates against active SSDO (`ssdoCavityAtten`) to prevent double-darkening. `ResolveBakedNormalAlpha` packs `Normal.a` in strict priority: active SSS mask -> glass `transparency` -> `texture_height` luminance -> `255`. `EditorMaterialBakes::InvalidateTexture` matches all 7 slots (`albedo`, `gloss`, `normal`, `heightTex`, `emissive`, `overlay`, `sssTex`). `IsChromeCapableMaterial` automatically promotes opaque materials with `glossEnabled` and explicit gloss or `roughnessOverride < 0.02f` to `MIRROR` with `REFL_REFR_ALBEDO_MULTIPLY_BIT`. |
| **Specular Anti-Firefly & 5 Causes of Weak Bump/Gloss** | `q2RegularizeDemodulatedSpecular`, `q2AntiFirefly`, Toksvig/LEADR (`BRDF.hlsli`, `CmQ2Adapter.comp.hlsl`, `HitInfo.hlsli`) | Avoid the 5 common causes of flat bump/gloss: (1) downsampling high-res normal/gloss maps to low-res albedo (`ComputeBakeTargetDimensions` preserves up to `2048 px`); (2) positive sampler `mipLodBias` blurring normals; (3) `CmQ2Atrous.comp.hlsl` blending ultra-rough specular into diffuse+indirect across `FAKE_ROUGH_SPECULAR_THRESHOLD` (`0.62..0.84`); (4) sub-pixel Toksvig/LEADR (`HitInfo.hlsli`, scaled by `min(normalMapStrength, 1.5)^2` when normal footprint > 1 px); and (5) AI gloss synthesis stretching flat inputs. Keep `minRoughness` and `normalMapStrength` physically accurate. |
| **Sky, Sun & Volumetric Light Shafts** | `QR_GEOMETRY_VISIBILITY_TYPE_SKY` + procedural sky + `RhiLightShaftVolumePass` | Mark sky surfaces so primary rays read the procedural AAA sky/celestial system ([sky-and-atmosphere.md](sky-and-atmosphere.md)) or cubemap/sun without blocking geometry. Froxel light shafts share the merged single-pass `CmLightShaftVolume` Wronski SH4 grid + `CmLightShaftDepthBounds` `RG32F` culling + `RhiShadowMapPass` + `RhiCloudShadowBinding`. |
| **HiDPI Inspector Layout Scaling** | `EditorGuiScale`, `EditorGuiFitButtonWidth`, `EditorGuiComboWidth`, `EditorGuiButtonRow` (`editor/EditorGui.h`) | Editor controls scale uniformly across 1080p (`1.0x`) and 4K (`1.5x`) viewports so combos, checkboxes, sliders, modal prompts, and action rows never truncate or overlap. |
| **Transparency & Cutout Policy** | `ALPHA_TESTED`, `GLASS_REFLECT_REFRACT`, `SSS`, `ALPHA_TRANSMISSION_BIT` | `RtAlphaTest.rahit.hlsl` discards cutouts when `(r + g + b) / 3 * a + a < 0.5`. `QR_GEOMETRY_UPLOAD_ALPHA_TRANSMISSION_BIT` remains active for stochastic foliage/fences, though binary `ALPHA_TESTED`, physical `GLASS`, or `SSS` are preferred to avoid high path-tracing variance. |

#### 2D `SWAPCHAIN`, `SKY`, `TEXCOORD_TRANSFORM`, Blend Limits, Lightstyles, Media, & Diagnostics
- **2D `SWAPCHAIN` projection (Vulkan Y-down NDC):** Unlike OpenGL Y-up NDC, `QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SWAPCHAIN` uses Vulkan top-down NDC (`proj[0] = 2/W`, `proj[5] = +2/H`, `proj[12] = -1`, `proj[13] = -1`). Never set `QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST` or `QR_RASTERIZED_GEOMETRY_STATE_DEPTH_WRITE` on `SWAPCHAIN` draws (throws `QR_WRONG_ARGUMENT`).
- **`SKY` overlays & unsupported blend ops:** `QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SKY` requires `pViewProjection == nullptr`, `pViewport == nullptr`, and zero scissor. Across all raster draws, `DST_ALPHA`, `ONE_MINUS_DST_ALPHA`, subtract/min/max blend ops, and separate alpha blend factors are unsupported (`Include/qray/qray.h`).
- **`TEXCOORD_TRANSFORM` required for `texCoordOffset`:** `QrRasterizedGeometryUploadInfo::texCoordOffset` (for `tcMod` scrolling/transforms) is **silently ignored** unless `QR_RASTERIZED_GEOMETRY_STATE_TEXCOORD_TRANSFORM` (`256`) is set in `pipelineState` (`Source/RasterizedDataCollector.cpp`). Note also that `RsWorld.frag.hlsl` tints `outScreenEmission` by `saturate(color.rgb * vertColor.rgb)`.
- **Runtime lightstyles, underwater media, & first-person visibility masks:**
  - Feed animated lightstyle tables into `frameParams.textures.lightStyleScales[0..63]` (`QR_LIGHT_STYLE_COUNT`) paired with 1-based `QrVertex::lightStyles` (dimming range `< 255.5 / 256`).
  - Set `reflectRefract.typeOfMediaAroundCamera = QR_MEDIA_TYPE_WATER` (or `QR_MEDIA_TYPE_ACID`) when the camera is submerged (`RDF_UNDERWATER` / water contents).
  - Tag first-person viewmodel weapons with `QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON`, and tag the player's own body (shadow/reflection-only, invisible to primary rays) with `QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON_VIEWER` (or skip third-person player entities when first-person).
- **Gameplay queries, cvar forwarding, & runtime diagnostics:**
  - Implement engine gameplay queries (`R_LightPoint`, `MarkFragments`) directly over `EditorSceneRuntime` (`scene.lights`, `scene.surfaces`) instead of keeping a separate CPU BSP copy.
  - Forward host `rt_*` console cvars into `EditorRenderSettings` via `ApplyEditorGlobalSettingText`.
  - Use `qrGetFrameStatsEx`, `qrGetLightGridStats` / `qrGetLightGridList` / `qrGetLightGridTail`, and `qrGetIdTech8GpuTimings` / `qrGetComposePostGpuTimings` to verify LightGrid saturation, Wave 3 sub-pass timings, dynamic BLAS filter counters, and active light counts. For the shared profiler, canonical scopes, CSV recording, and 6-tab ImGui overlay, follow [features/diagnostics-and-profiling.md](features/diagnostics-and-profiling.md) (`PROF-01`..`PROF-10`).
  - Note DTAL coplanar merging (`BrushDtalCluster` in `editor/EditorDtalPipeline.cpp`, configurable via `dtalGroups`/`dtalSpacing`/`dtalMaxGroups`) and default `rt_dtal_proxy = false` (`editor/EditorSettings.h`).

### 1.5 Runtime Decals, Sprites, Translucent FX, Particles, Smoke, Smooth Normals, & HDR Overlay Blending

> **Host Implementation Checklist:** [features/particles-fx-and-decals.md](features/particles-fx-and-decals.md) (`FX-01`..`FX-06`)

Every classic engine hits the same visual traps when routing combat effects, decals, pickups, and dynamic entities through a physically based HDR path tracer. Follow these seven rules verbatim:

1. **Never Send Translucent Sprites, Beams, or Explosion Models to `qrUploadGeometry`:**
   - `qrUploadGeometry` is strictly for ray-traced opaque geometry, `ALPHA_TESTED` cutouts (`(r + g + b) / 3 * a + a >= 0.5`), mirrors, and physical dielectric refraction (`GLASS_REFLECT_REFRACT` / `WATER` / `ACID`).
   - Submitting sprite sheets (`.sp2`, `.spr`, Q3 sprites), beams/lasers, muzzle flashes, or translucent explosion models (`RF_TRANSLUCENT`, `r_explode`, `bulletExplosion`, `rocketExplosion`) to `qrUploadGeometry` turns sprites into shadow-casting black/cutout cards and turns explosions/beams into dark refractive glass blocks.
   - Upload all sprites, beams, translucent FX meshes, surface decals, and additive shells via **`qrUploadRasterizedGeometry`** (`QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT`) with `QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE | QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST` and explicit `blendFuncSrc` / `blendFuncDst`.
   - Upload point particles via **`qrUploadParticles`** (`QrParticleUploadInfo`), noting that **`QrParticleUploadInfo` has no `blendFuncSrc`/`blendFuncDst` fields** — point particles use fixed `SRC_ALPHA / ONE_MINUS_SRC_ALPHA` blending (`Include/qray/qray.h`).

2. **Keep Smooth Vertex Normals on Dynamic Models (`.md2`, `.md3`, `.mdl`, `.mdc`, `.mds`, `.md5mesh`) & Curved BSP Geometry:**
   - Passing `QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT` or `QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT` forces flat per-triangle cross-product normals in `Source/Shaders/HitInfo.hlsli` / `Source/Shaders/VertexPreprocessPartial.hlsli`, making characters, weapons, pickups, and statues look like faceted ice/glass figurines.
   - Pass **`flags = 0`** on dynamic character/weapon models and curved/mesh BSP batches (`MST_PATCH`, `MST_TRIANGLE_SOUP`) and supply smooth normalized vertex normals in `QrVertex::normal` so primary/reflection rays interpolate smoothly across triangles.

3. **Impact Decals & Scorch Marks (Blob-Shadow Filtering, Prism Clipping, Darken vs Energy, `qrUploadDecal`, & `cameraNear`):**
   - **Drop fake engine blob shadows:** Classic engines submit fake circular ground decals (`markShadow`, `projectionShadow`, `textures/sfx/shadow`) that float awkwardly over genuine ray-traced shadows; filter them out during decal/overlay ingestion.
   - **Clip decals with a Sutherland–Hodgman convex prism, not 4-corner raycasts:** Project decals by clipping against CPU world triangles (`EditorSceneRuntime::scene.surfaces`, skipping `noMarks`, including `cutoutFrameUnderlay` receivers, guarding NaN vertices) using a 6-plane Sutherland–Hodgman prism rather than a 4-corner raycast (which slices marks diagonally across corners/edges). Orient the outward `+0.25` Quake-unit offset (`0.00625 m`; `-0.8` / `-1.6` units for `cutoutFrameUnderlay` / solid backing) toward `centroid - vieworg` — **never** toward camera `viewaxis[0]`, which flips decals at wide FOV edges.
   - **Surface raster decals vs `qrUploadDecal` (`RhiDecalPass`):** `qrUploadDecal` (`QrDecalUploadInfo`) projects an oriented unit box `[-0.5, 0.5]^3` in G-buffer space (`opacity`, `emissiveHeat`, `QR_DECAL_UPLOAD_DYNAMIC_ONLY_BIT`, ideal for PBR decals modifying surface albedo/normal/roughness across arbitrary geometry); use clipped `qrUploadRasterizedGeometry` surface decals when you need classic engine blend modes (`ZERO / ONE_MINUS_SRC_COLOR`, `SRC_ALPHA / ONE`) or per-vertex time fading.
   - **Darken / Multiplicative Decals (`GL_ZERO / GL_ONE_MINUS_SRC_COLOR`, `GL_DST_COLOR / GL_ZERO`):** Upload the **untouched raw RGBA texture** with its native blend factors through `qrUploadRasterizedGeometry` (do **not** convert it to luminance-alpha or multiply it by exposure). `ComputeOverlayBlendFlags` (`Source/RHI/RhiRasterOverlayPass.cpp`) automatically sets `blendFlags` bit `0` (disabling `sceneExposure` multiplication in `RsWorld.frag.hlsl` so dimensionless `[0, 1]` transmittance factors never crush to black) and bit `1` (preserving perceptual sRGB attenuation for `ZERO / ONE_MINUS_SRC_COLOR` in linear HDR). Preserve `exactVertex` / time-faded vertex colors; only substitute white `(255, 255, 255)` for `rgbGen identity` or legacy `(0, 0, 0)` RGB with `alpha > 0`.
   - **Energy Scorch Marks (`plasma_mrk`, blaster/BFG marks):** Colored dark-fringed glow decals drawn with `SRC_ALPHA / ONE_MINUS_SRC_ALPHA` in linear HDR subtract wall radiance around the border, creating a dark black ring around a blown-out core. Blend energy marks additively with `QR_BLEND_FACTOR_SRC_ALPHA` / `QR_BLEND_FACTOR_ONE` (e.g. `~0.85` linear scale).
   - **`cameraNear` Precision:** Set `QrDrawFrameInfo::cameraNear` to **`1.0–3.0` Quake units** (`0.025–0.075 m`, FOV-clamped so first-person weapons never clip) — never `0.1` units, which drops ~`30x` depth precision (`~1` float32 ULP at 500 units) and lets decals/underlays bleed through solid walls.

4. **Strict Overlay Submission Order (Surface Decals BEFORE Explosions, Sprites, & Smoke):**
   - Upload surface decals/scorch marks **before** dynamic models, explosion sprites, beams, and smoke. Because `RhiRasterOverlayPass` records world draws in upload order with `LessOrEqual` depth against world walls, submitting a darken decal (`burn_med_mrk`) *after* an active fireball (`rocketExplosion`) passes depth at the center and multiplies a pitch-black hole right through the explosion. (`QR_RASTERIZED_GEOMETRY_STATE_PARTICLE` and `QR_RASTERIZED_GEOMETRY_STATE_SMOKE` run in dedicated sub-passes after `DEFAULT` world draws; see `Include/qray/qray.h`.)

5. **32-Bit Opaque-Alpha Effect Textures, Black Noise Cleaning, & Missing Projectiles:**
   - Retail `.tga` / `.pcx` / `.wal` sprite sheets often save 4 RGBA channels where **every texel has `alpha == 255`** over a black background. Choosing `SRC_ALPHA / ONE_MINUS_SRC_ALPHA` purely from `channels == 4` draws a **solid black quad** around fireballs, flames, and lasers. Scan pixels on load (`any(alpha < 250)`): if no texel is transparent on an effect sprite, blend additively (`ONE / ONE`).
   - Apply near-black compression cleanup (`CleanAdditiveBlackBackground`: zero `peak <= 6`, smooth linear ramp `6..18`) to flat 2D additive sprites and world effects (`isAdditive && !environmentMap`) so JPEG/DXT/palette noise does not ignite in HDR — **never** apply it to spherical `tcGen environment` reflection textures (`tinfx2b`, `envmapgold2`, `envmaprail`), or translucent pickup sphere gradients disappear.
   - Skip `"gfx/colors/black"` frames in `animMap` sequences, and substitute `255` when an `rgbGen identity` sprite entity passes all-zero `(0, 0, 0, 0)` `shaderRGBA` so flying energy projectiles remain visible.

6. **HDR Overlay Exposure Contract, Additive Shells, `deformVertexes`, & CPU Backface Culling:**
   - `RsWorld.frag.hlsl` already scales non-transmittance overlay draws by `sceneExposure = adaptedLum * exp2(2.0 - tmExposureBias)`. **Never dim 8-bit sRGB textures on the CPU before upload** (multiplying an sRGB shell image by `0.1` before `VK_FORMAT_R8G8B8A8_SRGB` decode crushes linear radiance to `0.1^2.2 ≈ 0.0063`, erasing health spheres and armor-shard shells). Tune brightness in linear float `QrRasterizedGeometryUploadInfo::color` (`~1.0–1.5x`).
   - Evaluate `deformVertexes wave` displacements in entity-local space along `localNormal` before applying `entity.axis` (required for `item_armor_shard` green energy shells to expand `+2.0` units outward cleanly).
   - Because `RhiRasterOverlayPass` uses `RasterCullMode::None`, **cull back-facing triangles on the CPU** (`dot((p1 - p0) x (p2 - p0), p0 - vieworg) < 0` when `!twoSided`) on closed 3D model overlays so front and back hemispheres do not double-add; pass `QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST | QR_RASTERIZED_GEOMETRY_STATE_DEPTH_WRITE` on opaque `ONE / ZERO` pickup cores so 3D geometry self-occludes cleanly.

7. **Lit Particles (`PARTICLE`), Glass Sprite Proxies (`PARTICLE_SPRITE`), 3D Volumetric vs Legacy `SMOKE`, `smokeLook`, & Camera-Left UVs:**
   - **Choose the right state flag (and enforce mutual exclusions):**
     - `QR_RASTERIZED_GEOMETRY_STATE_PARTICLE` (`64`): selects the lit particle pipeline (`RsParticle.frag.hlsl`).
     - `QR_RASTERIZED_GEOMETRY_STATE_PARTICLE_SPRITE` (`128`): tags sprite particles even when particle lighting is disabled so traced glass stand-ins work; pair with `qrSetParticleProxyGate` and `glassParticles` so sprites behind glass panes do not double-draw over their refracted copy.
     - `QR_RASTERIZED_GEOMETRY_STATE_SMOKE` (`32`): smoke upload consumed by either the **default 3D ray-marched volumetric smoke pass** (`QR_SMOKE_RENDER_MODE_VOLUMETRIC = 0` via `RhiVolumetricSmokePass` / `VolumetricSmoke.h`, `MAX_VOLUMETRIC_SMOKE_PUFFS = 2048`, `MAX_ACTIVE_VOLUMETRIC_SMOKE_PUFFS = 1024`) or the legacy raster `RsSmoke` pass (`QR_SMOKE_RENDER_MODE_LEGACY = 1`), selectable via `qrSetSmokeRenderMode` / `qrGetSmokeRenderMode` (`Include/qray/qray.h`).
     - **Mutual exclusions (`Source/VulkanDevice.cpp`):** `SMOKE` is mutually exclusive with `PARTICLE` / `PARTICLE_SPRITE`, `DEPTH_ONLY` is mutually exclusive with both `SMOKE` and `PARTICLE*`, and all four states are valid only with `QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT` (combining them throws `QR_WRONG_ARGUMENT`).
   - **`smokeLook` zero-trap (lit `PARTICLE`):** `smokeLook` maps to `particleLook = {debugFlag, directGain, lightGain, lightFloor}` (`RsParticle.frag.hlsl`). Leaving `smokeLook` zeroed produces **pitch-black particles**; setting `smokeLook.data[0] > 0.5f` activates false-color RGB debug output! Set `QrVertex::cluster = QR_CLUSTER_NONE` (`~0u` / `0xFFFFFFFFu` in `Include/qray/qray.h`, matching HLSL `QR_PARTICLE_CLUSTER_SELF_LIT` in `Source/Shaders/HLSL/RsParticle*.vert.hlsl`) for self-lit embers/sparks, and compute smoke/effect animation age relative to entity spawn time (`max(0, sceneTime - entityShaderTime)`).
   - **Smoke vertex packing (`RsSmoke.vert.hlsl` & `VolumetricSmoke`):** Pack each billboard quad as: `position` = puff world center (meters), `texCoord` = corner `(-1..+1)`, `normal` = `{age01, sizeMeters, seed}`, `texCoordLayer1` = `{alpha, density}`, `cluster` = shifted cluster (`QR_CLUSTER_NONE` `~0u` on clusterless hosts so `CmSmokeLight` keeps direct sun!), `material = QR_NO_MATERIAL`. Sort puffs back-to-front on the CPU, populate `smokeNoise` (`xyz` spatial noise frequencies in `m^-1`, `w` advection rate in `m/s`) and `smokeLook`, and optionally call `qrSetSmokeWindDirection`.
   - **Camera-left billboard UVs:** In Quake-family axes (`+X` forward, **`+Y` left**, `+Z` up), `viewaxis[1]` points **camera-left**: map `+left` (`-right`) to `u = 0` and `-left` (`+right`) to `u = 1` with CCW winding (`{0, 1, 2, 0, 2, 3}`), otherwise floating numbers (`"1"` score plums) and asymmetric sprites render horizontally mirrored.

### 1.6 Asynchronous Frame Readback & VM-Safe Screenshots

> **Host Implementation Checklist:** [features/upscaling-hdr-and-readback.md](features/upscaling-hdr-and-readback.md) (`UPS-04`..`UPS-06`; see `UPS-01`..`UPS-03` for FSR 3/4, FG & HDR)

Use `qrRequestFrameReadback` / `qrGetFrameReadbackStatus` (instead of blocking `qrRequestScreenshot`, which calls `waitForIdle` and stalls the GPU pipeline) for screenshots, capture harnesses, and streaming:

1. **Never free `readbackBuffer` before `qrDestroyInstance`:** Frame readback writes asynchronously via GPU DMA; freeing or reallocating the destination buffer while a request may still be in flight causes write-after-free on exit or resize. Keep the buffer alive until after `qrDestroyInstance` (or until `qrGetFrameReadbackStatus` confirms completion and no new request is issued).
2. **Gate behind a keep-alive counter:** Request `qrRequestFrameReadback` only when an active screenshot/capture consumer is pending — never copy ~33 MB/frame unconditionally on every frame.
3. **Pump frames while polling (never spin-wait):** `qrGetFrameReadbackStatus` only advances as frames execute on the GPU. Waiting in a synchronous spin-loop without submitting frames (`qrStartFrame` / `qrDrawFrame`) **deadlocks**! Always pump frames while polling until `done == QR_TRUE`.
4. **Supported formats, `QR_READBACK_BUSY`, & resize/row orientation:**
   - Both SDR swapchains (`RGBA8`/`BGRA8`) and HDR swapchains (`R10G10B10A2_UNORM`, `RGBA16_FLOAT`) can be captured to 8-bit `QR_FRAME_READBACK_FORMAT_RGBA8_UNORM` / `BGRA8_UNORM` (`NvrhiFrameSkeleton.cpp` automatically tone-maps HDR sources to 8-bit SDR on readback).
   - `includeUi == QR_FALSE`, `QR_FRAME_READBACK_FORMAT_RGBA16F`, and `frameId != QR_FRAME_ID_LATEST` (`0`) still return `QR_FEATURE_UNAVAILABLE` (`Source/RHI/NvrhiFrameSkeleton.cpp`).
   - Issuing a readback while a slot already has a pending request returns `QR_READBACK_BUSY`; handle `QR_FRAME_NOT_READY` / resize cleanly by canceling and re-issuing at the new dimensions.
   - Vulkan readback rows are **top-down**; vertically flip rows when handing pixels to OpenGL-expecting engine screenshot writers.
5. **Sanitize screenshot paths from game VMs:** Reject or strip `/`, `\`, `..`, and `:` from filenames supplied by console commands or untrusted game VMs before opening files on disk.

### 1.7 Authored Level Effects, GPU Particles & Fluids, Surface Stains, Liquid Waves, ScreenLiquids, Post-Effects, & Sky Phase 2

> **Host Implementation Checklists:** [features/particles-fx-and-decals.md](features/particles-fx-and-decals.md) (`FX-07`..`FX-10`), [features/liquids-stains-and-postfx.md](features/liquids-stains-and-postfx.md) (`LIQ-01`..`LIQ-10`), [features/sky-fog-and-atmosphere.md](features/sky-fog-and-atmosphere.md) (`SKY-03`..`SKY-08`)

1. **Authored Level Effects & Sprite Replacements (`Include/qray/level_effects.h`, `Include/qray/sprite_effects.h`, [docs/sprite-effects.md](sprite-effects.md)):**
   - Stored per level under `<level>: effects:` inside `qray.lights.yaml`, edited in `EditorEffectsPanel`, and matched automatically during BSP load against `EditorScene::spriteMarkers` (`className`, `spriteModel`, `groupTag`, `origin`, `direction`, `suggestRadius`).
   - Shapes (`qray::fx::LevelEffectShape`): `HeatBox` -> `QR_DISTORTION_TYPE_HEAT_BOX`, `HeatCylinder` -> `QR_DISTORTION_TYPE_HEAT_HAZE`, and `SpriteEmitter` (`SmokeEmitterSpec` + `GpuEmitterSpec` + `extraGpuLayers`).
   - Shared runtime `qray::fx::Runtime` (`Step`, `Submit`, `TakeBursts`, `ShouldHide`, `ObserveClassicParticle`) drives 7 sprite-FX presets (`SteamJet`, `SmokePlume`, `FireEmbers`, `SparksShower`, `WaterBubbles`, `MagicMist`, `SteamDroplets`) with up to 2048 smoke puffs, 128 GPU emitters, and `QR_MAX_VECTOR_FIELD_VOLUMES` curl fields (`EditorSceneRuntime::{SyncLevelEffectsRuntime, StepAndUploadLevelEffects}`). **Gotcha:** `Runtime::Submit()` replaces the frame's emitter and vector-field lists, so hosts adding custom emitters/fields must merge them (just as `EditorSceneRuntime::UploadParticleSystems` merges `particleEmitters` + `fx.Emitters()`).
2. **GPU Physics Particles, Vector Fields, Medium Volumes, Surface Stains, & Screen Hits (`editor/EditorParticles.{h,cpp}`, `Include/qray/qray.h`):**
   - Static level `particle_emitters:` and `vector_fields:` blocks inside `qray.lights.yaml`, `.fga` grid loading (`ParseEditorFgaMemory` / `LoadEditorFgaFile`), Quake-to-meter scaling (`EditorSpatial`), and all **14** non-Custom burst presets (`ExplosionSparks`, `MetalStrikeSparks`, `LightningConcreteHit`, `FireEmbers`, `WindDust`, `QuakeRetroShotgun`, `QuakeRetroBlood`, `ElectricShortCircuit`, `WaterSplash`, `AcidSplash`, `LavaSplash`, `WeatherRain`, `WaterDrip`, `VolumetricSmoke`) live in `EditorParticles.{h,cpp}` and `EditorSceneRuntime`.
   - 7 GPU particle render modes (`QrGpuParticleRenderMode`: `SPARK`, `BILLBOARD`, `RETRO_SQUARE`, `DEBRIS_3D`, `LIQUID` [with `RhiGpuParticlePass` screen-space fluid field + optical resolve], `NAIL_3D`, `GLOW_ORB`) plus physical collision/media flags (`SAMPLE_SURFACE_COLOR`, `CLASSIC_DISTANCE_SCALE`, `AFFECTED_BY_MEDIA`, `EXTINGUISH_IN_LIQUID`, `POP_ON_LIQUID_EXIT`, `FLOAT_ON_SURFACE`, `NO_FLOOR_REST_IN_LIQUID`, `KILL_ON_COLLISION`, `KILL_ON_LIQUID_ENTRY`, `SHATTER_ON_COLLISION`, `SOFT_DEPTH_FADE`, `LEAVE_STAIN`, `SCREEN_BLOOD`, `SCREEN_ACID`), light-style emitters (`QrParticleLightStyleMode`, `QR_PARTICLE_NO_LIGHT_STYLE`), `spawnBoxHalfExtents`, and `coreColorPreserve`.
   - **Medium Volumes (`qrSetMediumVolumes`):** Upload up to `QR_MAX_MEDIUM_VOLUMES = 256` `QrMediumVolume` boxes (`AIR`, `WATER`, `SLIME`, `LAVA`, `CUSTOM`) for liquid buoyancy/quench/pass-through (`BuildSceneMaterialMediumVolumes` + `EditorSceneRuntime::UploadMediumVolumes` build these from `particle_medium*` material keys).
   - **Persistent Surface Stains (`RhiSurfaceStainPass`):** Stamp persistent blood/acid/water/lava/scorch stains onto world and moving dynamic surfaces (`stainObjectId` on `QrGeometryUploadInfo`) via `qrStampSurfaceStain` / `qrClearSurfaceStains` / `qrGetSurfaceStainStats` (1024 sparse `64×64` tiles, 3 mips, wetness & heat decay; set `pTexturesParams->surfaceStainWetReflections = QR_TRUE` for mirror-smooth wet reflection films on normal-mapped PBR materials).
   - **Screen Hits (`qrConsumeGpuParticleScreenHits`):** Read frame blood/acid particle impact counts on the camera when opting out of automatic `ScreenLiquids` handling.
3. **Interactive Liquid Waves & Splashes (`Include/qray/qray.h`, `Source/LiquidSplash.*`, `Source/LiquidWaveMesh.*`, `RhiLiquidWavePass`):**
   - Spawn synchronized splash bursts (`qrSpawnLiquidSplash` / `qrBuildLiquidSplashBursts`, `EditorSceneRuntime::SpawnLiquidSplash`) and dynamic ripple impulses (`qrAddLiquidWaveImpulse` with `RING_BIT` / `WAKE_BIT` backed by 128 sparse `64×64` displacement tiles). Note `LiquidWaveMesh` derives internal steep-wave split geometry IDs via `uniqueID ^ 0x517CC1B727220A95ull`.
4. **`ScreenLiquids`, Underwater Atmosphere, & Expanded Post-Effects (`Include/qray/qray.h`, `Include/qray/effects_policy.h`):**
   - `QrDrawFramePostEffectsParams` supports `pNearDof` (`QrPostEffectsNearDofParams`), `pGameplayFeedback` (`damage`, `liquid`, `pickup`, `aberration`, `suit`), `localExposure`, `pColorGrading`, `pDistortion` (`qrUploadDistortions`, max 64 `QrDistortionPrimitive`s), `pMotionBlur`, `pBloom`, `pSharpen`, `pVignette`, `pFilmGrain`, `pWaterDrops`/`pBloodDrops`/`pAcidDrops`, `pScreenDrops`, `pScreenLiquids` (`QrPostEffectsScreenLiquidsParams`, managed automatically across camera media emerge and GPU particle hits unless overridden via `QR_SCREEN_LIQUIDS_*_BIT`, plus `qrAddScreenLiquidSplash`, `qrTriggerScreenLiquidEmerge`, `qrResetScreenLiquids`, `qrGetScreenLiquidsStatus`), and `pUnderwater` (`QrPostEffectsUnderwaterParams`: underwater murk, suspended particles, and depth blur via `QR_DEFAULT_UNDERWATER*`, paired with god rays passing through liquids in `RhiRtGodRaysPass` / `RhiLightShaftVolumePass`). Canonical slider ranges and defaults live in `Include/qray/effects_policy.h`.
5. **Procedural Sky Phase 2 & World Cloud Shadows (`QrDrawFrameSkyParams`, `RhiProceduralSkyPass`, `RhiCloudShadowBinding`):**
   - Beyond Phase 1 time-of-day/atmosphere/stars/moon, Phase 2 adds high-altitude ice-crystal **cirrus** (`proceduralCirrus*`), one-shot cached **cosmic backdrop + space blend** (`QrCosmicSkyStyle`: `NONE`, `MILKY_WAY`, `NEBULA_RIFT`, `ALIEN_VOID`, `DEEP_GALAXIES`, `proceduralSpaceFactor` `[0..1]`), up to `QR_MAX_SKY_PLANETS = 4` **analytic 4K planets & tilted rings** (`QrSkyPlanet` with `ROCKY`, `GAS_GIANT`, `VOLCANIC` surfaces), volumetric **cloud shaping** (`proceduralCloudsShapeConfigured` + `Scale`/`Detail`/`Type`/`SilverLining`/`Softness`), and 3D world **cloud shadows** (`RhiCloudShadowBinding`) automatically shared across `RhiRtDirectPass`, `RhiRtIndirectPass`, `RhiRtGodRaysPass`, and `RhiLightShaftVolumePass`.

### 1.8 Companion SDK Subsystems (`qray::audio`, `qray::dismember`, `qray::physics`)

> **Host Implementation Checklists:** [features/spatial-audio.md](features/spatial-audio.md) (`AUD-01`..`AUD-10`), [features/physics-and-dismemberment.md](features/physics-and-dismemberment.md) (`PHYS-01`..`PHYS-13`)

1. **Spatial Audio, Neutral HRTF, & EFX Acoustics (`qray_audio` / `qray::audio`):**
   - **Build & assets (`CMakeLists.txt`):** Controlled by `QR_BUILD_AUDIO` (default `ON`, requires `OpenAL::OpenAL`, C11). Builds `qray_audio` (in-tree alias `qray::audio`; note installed `find_package(qray_renderer)` exports `qray::qray_audio` unless `EXPORT_NAME audio` is set). Deploy `Assets/audio/quakeray-neutral.mhr` (128-tap bass-flat neutral HRTF, verifiable via `tools/generate_neutral_hrtf.py`) to `<exe_dir>/hrtf/quakeray-neutral.mhr`. Headless test `qray_audio_tests` runs under `ALSOFT_DRIVERS=null`.
   - **Lifecycle (`Include/qray/audio_device.h`, `audio_acoustics.h`, `audio_efx.h`):**
     1. Call `qrAudioConfigureLocalHrtfPath()` **before** `alcOpenDevice(...)` so OpenAL Soft finds `<exe_dir>/hrtf/`.
     2. Build context attributes via `qrAudioBuildContextAttrs(device, &cfg, attrs, ...)` (`hrtf_mode`: `<=0` off, `1` forced, `>=2` auto; `hrtf_profile`: `NULL`/empty/`"neutral"` -> `"quakeray-neutral"`, `"kemar"` -> `"Built-In HRTF"`; `max_aux_sends = 2`, `enable_limiter`), create & activate the context, select the highest-quality resampler (`qrAudioSelectBestResampler`, prioritizing `BSinc24`), and call `qrAudioEfxInit(&efx, device, maxSlots)`.
     3. **Unit note:** `qrAudioEfxInit` defaults `AL_METERS_PER_UNIT` to `1.0f / 32.0f` (`QR_EFX_METERS_PER_UNIT` — 32 u/m). Hosts using 40 u/m or another unit scale should override `alListenerf(AL_METERS_PER_UNIT, ...)` after `qrAudioEfxInit`, and always pass **meters** into `qrAudioCombineRoomHits`.
     4. On source spawn, call `qrAudioEfxConfigureSourceDefaults(&efx, src)` (use `AL_DIRECT_CHANNELS_SOFT` for first-person stereo sounds under HRTF, and `AL_ROLLOFF_FACTOR = 0.0f` when using `qrAudioDistanceAttenuation`).
     5. Per frame: trace `QR_AUDIO_PROBE_RAYS` (13) Z-up host-world rays using `qrAudioGetProbeRayDir` -> pass meter hit distances & sky flags to `qrAudioCombineRoomHits` -> set `probe.underwater` -> call `qrAudioEfxUpdateRoom(&efx, &probe, &efxCfg, dt)` (exponential smoothing + `0.25 s` reverb rebuild cooldown). For each active source, compute `dry_atten = qrAudioDistanceAttenuation(dist_norm)` + class helpers (`qrAudioClassAttenuationScale`/`GainBoost`/`ReverbWeight`), compute decoupled gain `qrAudioEfxComputeSourceGain`, set `AL_GAIN`, and call `qrAudioEfxApplySource`.
     6. Call `qrAudioEfxReset(&efx)` on map transitions, `qrAudioEfxDetachSource` when freeing sources, and `qrAudioEfxShutdown(&efx)` before `alcDestroyContext` / `alcCloseDevice`.
2. **Host-Independent Rigging, Baking, & Bounded-Plane Dismemberment (`qray::dismember`):**
   - Zero third-party dependencies (`QR_BUILD_DISMEMBER` default `ON`; required by `quakerayeditor`).
   - `Include/qray/rig.h` (`QRIG` v2 binary format, up to `128` bones / `48` parts / `4` weights, `QR_Rig_BuildFromMD5`, serialization with `topology_hash` + VBO count verification), `Include/qray/rig_baker.h` (`QR_RigBaker_Bake` generic vertex-animation SSDR rig baker across `BIPED`/`FLYER`/`ARACHNID`/`QUADRUPED`/`SERPENT` archetypes), `Include/qray/dismember_preset.h` (`qray.dismember.yaml` parser/formatter/snapshot store, `QR_CUT_MAX_PLANES = 16`), and `Include/qray/mesh_cut.h` (`QR_MeshCut_BuildInitialPiece`, `QR_MeshCut_SliceByBoundedPlaneEx`, `Sever*` / `ApplyPreset*` / `EvalSurface` -> `QrVertex`). Both `quakerayeditor` (`editor/EditorDismember.cpp`) and `qray::physics` call `qray::dismember` directly — never re-implement cut slicing or preset parsing in the host or editor.
3. **Optional Jolt Physics, Ragdolls, Chunks, & Wall-Pinning (`qray::physics`):**
   - `QR_BUILD_PHYSICS` (default `ON`, requires `qray::dismember` and JoltPhysics via `QR_JOLT_SOURCE_DIR`, `../third_party/JoltPhysics`, or `find_package(Jolt CONFIG)`).
   - Initialize with `QR_PhysicsCore_InitEx(&cfg)` (`Include/qray/physics.h`), injecting host unit scale (`meters_per_unit`, default `0.025f` = 40 u/m) and real gameplay callbacks (`weapon_impulse_scale`, `compute_sever_count`, `classify_hit` returning `QR_PHYSICS_HIT_{HEAVY_SEVER,EXPLOSION,WALL_PIN}`). Filter sky, liquid, glass, and triggers out of `SetWorldMesh`; sync doors/lifts via `SyncKinematicBrushes` + `Step(dt)`; track last live pose + distinct `prev_entity_mat12`/`entity_dt` for `SpawnRagdoll` (`<= 64`, plus severed surface/meat-cap and `GetRagdollPartWorldPos` attachment sync); manage `<= 96` chunks (including frozen chunk rendering/static promotion); wire real post-death `ApplyHitRay` (`allow_dismember = 1`) and `ApplyExplosion`/`ApplyExplosionEx`; feed liquid contents (`SetRagdollLiquid` / `SetChunkEnv`); drain `PopCrushedRagdoll`, `PopWallPinEvent`, and `PopChunkImpact` every frame; and optionally expose debug wireframes via `QR_PhysicsCore_CollectDebugColliders` / `BuildChunkDebugCollider`. See [features/physics-and-dismemberment.md](features/physics-and-dismemberment.md) for the complete 13-point contract matrix.

---

## Part 2 — Writing a Game-Specific `EditorFormatAdapter` for `quakerayeditor`

> **Host Implementation Checklist:** [features/editor-runtime-and-adapter.md](features/editor-runtime-and-adapter.md) (`ED-01`..`ED-10`)

> **Note:** `quakerayeditor` loads game formats through `EditorFormatAdapter` (`editor/Scene.h` and `editor/CMakeLists.txt`) while keeping baseline OBJ/BSP29/MDL support built in.

### 2.1 How the Adapter Plugs In (`buildPlayLevelCommand` & `System` Tab Config)

`QuakeRaySDK/editor/CMakeLists.txt` exposes two cache variables:
- `QR_EDITOR_ADAPTER_SOURCES` — list of host-owned `.cpp` files compiled directly into the `quakerayeditor` executable.
- `QR_EDITOR_ADAPTER_INCLUDE_DIRS` — include directories needed by those adapter sources.

In your adapter `.cpp` file, self-register the adapter automatically before `main()` using a portable static registrar object:

```cpp
namespace {
struct MyGameAdapterAutoRegistrar {
    MyGameAdapterAutoRegistrar() { RegisterMyGameEditorFormatAdapter(); }
};
[[maybe_unused]] const MyGameAdapterAutoRegistrar g_myGameAdapterAutoRegistrar;
} // namespace

void RegisterMyGameEditorFormatAdapter() {
    EditorFormatAdapter adapter;
    adapter.extraArchiveExtensions = { ".pk3" };
    adapter.extraModelExtensions = { ".md3" };
    adapter.extraBaseGameDirs = { "baseq3" };
    adapter.extraModConfigFiles = { "q3config.cfg" };
    adapter.extraModSubdirs = { "scripts", "models" };
    adapter.defaultLightModels = { "models/mapobjects/torch.md3" }; // optional game light model stems
    adapter.modDirectoryDescription = "Mount a Quake / Quake 3 game or mod folder (id1, baseq3, custom mods).";
    adapter.canLoadBspMemory = &IsMyGameBspMemory;
    adapter.loadBspSceneMemory = &LoadMyGameBspSceneMemory;
    adapter.canLoadPreviewModel = &CanLoadMyGamePreviewModel;
    adapter.loadPreviewModel = &LoadMyGamePreviewModel;
    adapter.shouldHideModelCatalogEntry = &ShouldHideMyGameCatalogModelEntry;
    adapter.postProcessModelCatalog = &PostProcessMyGameModelCatalog;
    adapter.resolveModelMaterialPrefix = &ResolveMyGameModelMaterialPrefix;
    adapter.findDefaultPreviewModelIndex = &FindDefaultMyGamePreviewModelIndex;
    adapter.loadExternalImageRgba = &LoadMyGameImageRgba;
    adapter.buildPlayLevelCommand = &BuildMyGamePlayLevelCommand;
    adapter.extractBspLightsMemory = &ExtractMyGameBspLightsMemory; // bypasses full reload on Generate Lights
    adapter.findDefaultGameDir = &FindMyGameDefaultDir;             // optional default mount discovery
    RegisterEditorFormatAdapter(adapter);
}
```

- **`buildPlayLevelCommand(request, outCommand, outError)` (`editor/Scene.h`):** Populate `EditorLaunchCommand` (`executable`, `workingDirectory`, `arguments`, `envOverrides`) from `EditorPlayLevelRequest` (`executableDir`, `gameExecutable`, `gameDir`, `scenePath`, `levelName`, `shaderFolder`, `blueNoisePath`, `waterNormalPath`, `materialsPath`, `lightsPath`, `modelsPath`, `configPath`, `multiplayer`):
  - Resolve the game executable via `--game-exe` / `QRAY_GAME_EXE` (passed through `request.gameExecutable`) or sibling search beside `request.executableDir`.
  - Forward edited `materialsPath`, `lightsPath`, `modelsPath`, and `configPath` plus `envOverrides` (e.g. `{"SDL_VIDEODRIVER", "x11"}` on Linux Wayland so the launched game opens an Xlib Vulkan surface cleanly).
  - `EditorApp` automatically saves dirty session files before launching, pauses the editor viewport while the game runs, and resumes viewport + X11 focus capture when the child exits.
- **`System` tab `config.cfg` persistence:** `EditorApp::SaveSystemConfigSession` persists editor-authored system/render settings via line-merged updates into `<gamePath>/config.cfg` so unrelated engine settings remain intact.

> **Path Hygiene:** Always normalize asset paths using `NormalizeEditorAssetPath(raw)` (converts `\` to `/`, strips leading `/` and `./`, lowercases for case-insensitive VFS lookup). Archive entries and `.skin`/`.shader` scripts routinely mix `./models/...`, upper/mixed case, and backslashes.

### 2.2 Archive Discovery & External Image Loading

1. **VFS Extensions (`EditorAssetSource` in `editor/Assets.h`):**
   - `extraArchiveExtensions` tells the mod/mount scanner to mount additional zip-style packs (`.pk3`, `.pk4`, `.kpf`, etc.) automatically in load order alongside `pak*.pak`.
   - `extraBaseGameDirs`, `extraModConfigFiles`, and `extraModSubdirs` ensure `Mount Game/Mod Folder` recognizes base/mod installations cleanly.
   - `findDefaultGameDir` lets your adapter auto-locate the game's Steam/install path instead of falling back to Quake 1's Steam folder.
2. **`loadExternalImageRgba(assets, requestedPath, outRgba, outWidth, outHeight, outResolvedPath)`:**
   - First check if a parsed shader script maps `requestedPath` to a concrete stage texture (`qer_editorimage` / primary stage `map`), or fall back to stripping extensions (`StripEditorImageExtension`) and probing `.tga`, `.jpg`, `.jpeg`, `.png` (or engine formats like `.wal`/WAD3 decoded to RGBA8).
   - Never rely blindly on a single extension in BSP/shader filenames: shader scripts often reference `.tga` when the file inside an archive is actually `.jpg` (or vice versa).

### 2.3 Parsing BSP Geometry, Bezier Patches, Clusters, & Props

When implementing `loadBspSceneMemory(bytes, sourceName, scene, error, options)`:

1. **Detect Magic/Version Strictly in `canLoadBspMemory`:** Verify header size, 4-byte magic (e.g. `IBSP`), and version (`46` for Q3, `47` for RtCW, `38` for Q2; return `false` for Q1 BSP29/BSP2 so the built-in loader continues working cleanly).
2. **Tessellate Curved Surfaces (`MST_PATCH`) & Validate Winding Properly:**
   - Step strictly by **2** across overlapping **3×3 biquadratic sub-patches** (`u = 0, 2, ...`, `v = 0, 2, ...`) — never evaluate an entire control grid as one high-degree Bezier surface.
   - Weld boundary vertex normals along closed cylinder/dome seams (`dist^2 < 1e-4`), handle degenerate cone apexes without NaN tangents/normals, and never validate patch winding using a global sum of radial vertex normals (on closed 360° pillars/arches, symmetric normals cancel to `(0, 0, 0)` and rounding noise flips triangles inside-out under backface culling — validate winding locally per quad/triangle against authored normals).
   - For planar BSP faces, validate winding **per surface** against the BSP face normal (`lightmapVecs[2]` in id Tech 3) instead of blindly flipping every face.
3. **Preserve `faces`, Spatial Prop Clustering, Per-Surface Disabling, `noMarks`, & `twoSided` Duplication:**
   - Populate `EditorSurfaceFace` (`normal`, `cluster`, `positions`, `texCoords`, plus optional `instanceTag` when your format identifies an area/entity/model region) in addition to the merged `vertices`/`indices`. The editor uses `faces` for triangle/surface picking, `BuildEditorSceneSurfaceIslands` connected-island splitting (welding vertices within `0.5u` per `EditorSurface` + matching `aliasInstanceId` + `instanceTag`), cluster resolution, and DTAL area-light bounds. Set `EditorSurface::noMarks = true` for `SURF_NOMARKS` / no-decal brushwork.
   - Level surface groups (`groups:`) and per-island/per-face disables (`enabled: false`, `dtal: false`) saved under `<level>: surfaces:` in `qray.lights.yaml` are applied automatically by `EditorSceneRuntime::ApplyLevelDocument` in both `quakerayeditor` and runtime renderers — excluding disabled polygons from static BVH uploads, force-raster batches, cutout backings, and `BuildEditorSceneEmissiveLights` (DTAL) without hiding sibling instances that share the same material.
   - Spatially cluster BSP-baked `MST_TRIANGLE_SOUP` props (`misc_model`) via Union-Find (`4u` AABB padding) into distinct `EditorAliasInstance` records so individual props remain selectable and cleanly bounded.
   - For ray-traced `twoSided` (`cull none`) geometry, duplicate vertices with negated normals and reversed triangle indices (`i0, i2, i1`) so RT backface culling never erases back sides of thin banners, grates, foliage, or arches.
4. **Skip Invisible Utility Surfaces, Keep Inline Map Submodels:**
   - Exclude compiler-only brush surfaces (`nodraw`, `clip`, `playerclip`, `hint`, `skip`, `areaportal`, `origin`, `caulk` where appropriate, unless meant for sky).
   - Honor `options.includeInlineSubmodels`: include world model (`models[0]`) and, when true, visible inline brush models (`models[1..N]`), excluding only hidden/trigger brush entities.
5. **World Clusters, `skyVis`, `8192` Cap, & Sky Portal Filtering (`scene.worldClusters` + `scene.nodes`):**
   - Build `EditorBspNode` planes and `EditorWorldClusters` (`mins`, `maxs`, `flags`, `contents`, `leafCluster`, `skyVis`, `numLeafs` — note `visData`/`visOffsets`/`pvsRowBytes` have been removed!) with solid leaf `0` set to `kBspContentsSolid = -2`, engine leaves shifted `i -> i + 1`, negative BSP node children shifted by `-1`, and empty-cluster `mins`/`maxs` filled with valid world bounds (never `±1e30`).
   - Light culling and sampling now run entirely in the **GPU `LightGrid`** without PVS rows; `EditorSceneRuntime::UploadWorldClusters` uploads only `skyVis` via `qrUploadClusterSkyVisibility` (`bit c` = SDK cluster `c`; passing `nullptr` defaults all clusters to sky-visible), while `mins`/`maxs`/`flags`/`skyVis` also feed `qrGenerateLocalLightVolumes` for automatic local irradiance room AABBs.
   - **Respect `Q2_MAX_CLUSTERS = 8192`:** If the engine map has more than `8191` non-solid leaves/clusters, fold them into a spatial grid (`<= 8191` clusters) so `skyVis` and `qrGenerateLocalLightVolumes` remain valid across the whole map.
   - Keep `SURF_SKY` brushes/portals excluded from solid opaque BVH occlusion (mark them `QR_GEOMETRY_VISIBILITY_TYPE_SKY` and filter them out of opaque surface light extraction even when combined with `SURF_NODRAW`) so sky views and outdoor directional sunlight are never sealed shut.
   - Use solid-leaf boundary nudging when assigning per-vertex / per-face clusters and light clusters (`ResolveEditorLightCluster` / adapter helper).
6. **Consistent Winding & Classic Format Quirks:**
   - Flip Quake-family clockwise BSP faces consistently (in `IBSP` v38, reverse triangle fans `i0, i+1, i`) and verify alias/skeletal model winding matches the host convention configured via `qrSetSpatialConvention` so backface culling never turns walls or characters inside-out.
   - For GoldSrc (`BSP30` / `.wad`), decode `{`-prefixed palette textures as binary `ALPHA_TESTED` cutouts keying out palette index `255` (bleeding opaque neighbor RGB into alpha-0 texels to prevent dark bilinear halos), and convert `lights.rad` texture irradiance definitions into physical `EditorLight` / area-light emitters.
7. **Map Entities, Sprite Markers, & Camera Spawn:** Parse the entities lump for spawn priority (`info_player_deathmatch`, `info_player_start`, `info_player_coop`, `info_player_intermission`) to populate `scene.cameraPosition` and `scene.cameraYawDegrees`, `misc_model` static props, `EditorSpriteMarker` (`scene.spriteMarkers`) for map sprite/FX replacement emitters (`EditorEffectsPanel`), and sky/sun hints (`hasSun`, `sunColor`, `sunIntensity`, `sunDegrees`, `sunElevation`, `_sun 1`).

### 2.4 Multi-Stage Shaders: Separating Traced Base vs. Dynamic Overlays & Parser Traps

Engines with multi-stage shader scripts (id Tech 3 `.shader`) combine diffuse + lightmap + glow/fx/environment/animated passes that cannot simply be flattened into a single RGBA albedo image.

Follow this decomposition pipeline:

1. **Classify Each Shader:**
   - **Sky (`isSky`):** Surface goes into `EditorSurfaceKind::Sky`, sets skybox/env (`scene.skyboxName`), and marks sky visibility clusters.
   - **Water / Slime / Lava / Glass / Mirror / Fence:** Map to matching `EditorSurfaceKind` (`Water`, `Slime`, `Lava`, `Opaque` + `isGlass`/`isMirrorShader`, `Fence` with `alphaTested`) so path-traced refraction, water caustics, reflections, and alpha cutouts work properly. Also populate `EditorTexture` shader metadata (`defaultBaseTexture`, `defaultOverlayTexture`, `deformWave`/`Frequency`/`Amplitude`, `shaderStages`) where appropriate.
   - **Metallic Env Base (`metallicEnvBase = true`):** Recognize `tcGen environment` base stages (chrome/gloss metal) instead of projecting static environment bitmaps as diffuse wallpaper. Support inverted-alpha lacquer layers (`GL_ONE_MINUS_SRC_ALPHA GL_SRC_ALPHA` on armored characters/pickups), composite `decalOverlayMaps` on top, generate per-pixel roughness/metallic masks, lift overly dark chrome albedo, and preserve dynamic model `metallicEnvAlphaMask` (e.g. shiny metallic armor pickups).
   - **Traced Base + Overlay (`tracedBase = true`, `usesOverlay = true`):** Put the opaque/alpha-tested base stage on `EditorSurface` for BVH ray tracing, and push dynamic/animated/additive/blended overlay stages (starting after `baseStageIndex`, skipping lightmap passes) into `EditorOverlaySurface` (`scene.overlaySurfaces`). Separate pre-base and post-base overlay passes cleanly, and copy `overlayVerts` before applying base vertex scaling/offsets.
   - **Non-Traced Dynamic Overlay (`isNonTracedOverlay = true`):** For pure additive sprites, volumetric flares, teleporter beams, flames, and forcefields (`autoSprite` / `autoSprite2` / additive-only stages):
     - Emit each non-traced overlay as its own `EditorOverlaySurface` (do not merge unrelated overlays across props so picking and animation stay exact).
     - Still emit an `isOverlayOnly = true` proxy `EditorSurface` with cross-quads for viewport picking: rotate `autoSprite2` cross-quads around the quad's **major axis**, and rotate flat-in-Z `autoSprite` cross-quads around X. Note `EditorMaterialPromotesOverlayToTraced` promotes `isOverlayOnly` surfaces to traced geometry if authored as `mirror`, `Glass`, or `Water` (unless `waterKeepOverlays`).
   - **Universal Overlay Classification, Host Instance Color, Groups, & Persistence (`EditorOverlayCategory`):**
     - Do **not** embed game-specific shader name heuristics inside `QuakeRaySDK` — classify overlays in your host adapter via `EditorOverlayCategory` (`Decal` default, `Signage`, `FakeShadow`, `FakeFlare`, `SpriteFx`) using `EditorTexture::overlayCategory` + `hasOverlayCategory = true` or per-surface `EditorOverlaySurface::category` + `hasExplicitCategory = true` (plus optional `EditorOverlaySurface::instanceTag`).
     - When identical decal/overlay materials carry per-instance entity/shader tint colors (e.g., Doom 3 `shaderParm` / `_color`), populate `EditorOverlaySurface::instanceColor[3]` and `hasInstanceColor = true` in your adapter. `SplitEditorSceneOverlayInstances` avoids welding differently colored vertices, propagates `instanceColor`, appends a deterministic `@cRRGGBB` suffix to `instanceKey`, and resolves tint/glow precedence identically across raster overlays, dynamic ray-only emissive overlays, and promoted PBR geometry (`override.color > group.color > instanceColor > white`).
     - `SplitEditorSceneOverlayInstances` splits multi-island overlay surfaces into discrete selectable instances with deterministic `instanceKey`s and bounds, and `EditorSceneRuntime::ApplyLevelDocument` loads `<level>: overlays:` (including `groups:`, per-instance `enabled` / `emissive` / `color` / `emissive_scale`, and authored decals) from `qray.lights.yaml` identically in `quakerayeditor` and game runtime renderers.
2. **Handle Cutout Frames Over Dark/Additive Voids (`cutoutFrameUnderlay`):**
   - Shaders like floor jump-pads or monitors draw an emissive/animated texture *under* a grating/frame texture with binary alpha holes (`GL_SRC_ALPHA GL_ONE_MINUS_SRC_ALPHA` + `alphaFunc`).
   - If you trace only the alpha-tested frame, rays pass through its cutout holes into empty geometry or sky.
   - **Fix:** Detect when an emissive/dark base sits beneath a cutout stage (`isCutoutUnderlay = true`). Offset the underlay geometry slightly behind/inward along smooth vertex normals using `OffsetEditorVerticesAlongSmoothNormals(verts, indices, -0.8f)` (or upload a solid dark backing surface behind traced cutouts) so rays through holes terminate on the lit/backing layer cleanly without z-fighting.
3. **Suppress Redundant Base-Copy Passes:**
   - Shaders written as `[base stage] -> [blendFunc GL_DST_COLOR GL_ZERO $lightmap]` exist solely to multiply baked lightmaps; once `QuakeRay` ray-traces the scene, skip the lightmap multiply stage and any redundant `DST_COLOR ZERO` base copy so the traced base is not darkened twice.
4. **Multi-Layer Shader & `.shader` Parser Traps:**
   - **`isWetGloss` / `wetGlossAlphaMask`:** Alpha-sandwich wet-wall shaders use their alpha channel as a wetness/gloss mask — **never** classify them as cutout holes.
   - **`compositeUnderlayBase`:** When an opaque base carries an alpha-blended decal/detail layer underneath or merged into the base pass, alpha-composite them on the CPU into the base texture so the traced albedo matches.
   - **`$whiteimage` / `*white`:** Synthesize a `1x1` opaque white texture and skip degenerate pure-white stage-0 passes when a real textured stage follows.
   - **`.skin` binding, direct images, & `forceOpaqueAlpha`:** Match `.skin` lines against the mesh **`surfaceName`** (not `shaderName`); provide a `GetDirectImageMaterial` bypass when loading raw image paths without shader-name redirection; and restrict `forceOpaqueAlpha` strictly to ray-traced opaque base materials (**never** 2D HUD textures, which need real alpha!).
   - **Cutout pixel scan & fringe sharpening:** Classify binary cutouts by inspecting actual texels (`>= 0.5%` pixels with `alpha < 128` and `>= 10%` with `alpha >= 128`) and sharpen soft-alpha fringes on cutout masks so edges do not dissolve under the `RtAlphaTest` threshold.
   - **`.shader` parser syntax pitfalls:** `alphaFunc` takes **1 token** (`GT0`, `LT128`, `GE128`), not 2; guard nested block scanning with a `HasBraceBefore` check so malformed shader files do not swallow subsequent shader definitions; reset sticky `alphaFunc` state at every stage boundary; and parse `clampMap` identically to `map`.

### 2.5 Predefined Map Lights, `is_light`, `truelight`, Sky, & Persistence (`usesExternalLightingModel`)

> **Crucial Design Requirement:** Every predefined light source the engine renders must be editable, toggleable, and deletable in `Light Editor`.

When your adapter loads a map whose lighting model comes from the host engine rather than Quake 1 palette fullbrights:

1. **Set `scene.usesExternalLightingModel = true`.**
2. **Gate predefined map light extraction behind `options.parseBspLights` (and implement `extractBspLightsMemory`):**
   - By default (`options.parseBspLights == false`), both `quakerayeditor` and runtime renderers load maps with **zero** default map dlights (`scene.lights` empty) so lighting is authored cleanly from scratch without spawning thousands of unsolicited dlights or doing unnecessary BSP light parsing on load.
   - When `options.parseBspLights == true` (or inside your optional `EditorFormatAdapter::extractBspLightsMemory` callback invoked by **Generate lights from map** without reloading the full BSP), populate `outLights` (or both `scene.lights` and `scene.bspLights` when inside `loadBspSceneMemory`) with ALL predefined map light sources:
     - **Map point/spot entities:** All `"light"` and `"lightJunior"` entities (parsing `origin`, `_color` / `color`, `light` / `_light`, `style`, `_cone` spotlight half-angle, and `target` -> `targetname` / `info_null` direction), plus `_sun 1` sky directional hints (note: `scene.hasSun` and sky/sun defaults still populate during normal map load even when `parseBspLights == false`).
     - **Map surface & fixture lights (`q3map_surfacelight` / `lights.rad` / luminous overlays):** Map compilers bake `q3map_surfacelight` brushes into lightmaps and strip point `"light"` entities. Extract non-sky surfaces with `surfaceLight > 0.0f` (and `autoSprite`/`autoSprite2` light sprites):
       - Subdivide long luminous surfaces (`> 96u`) into `128u` grid buckets so strip lights illuminate evenly instead of collapsing to one midpoint.
       - Merge adjacent polygons of the same fixture within `24u` (`dedup`), and attenuate close neighboring fixtures within `48u` (`0.65x`) so clusters do not blow out.
       - Compute area-weighted centroid + outward normal push (`+4u` along face normal for planar brushes, **`push = 0`** for `MST_TRIANGLE_SOUP` mesh fixtures so curved bulbs are not pushed into adjacent walls), resolve cluster, derive color/intensity from `q3map_lightRGB` or texture emission, and push an `EditorLight` with `className = shaderName`.
   - *Backwards-compatibility guard:* If an older adapter still populates `scene.lights`/`scene.bspLights` when `options.parseBspLights == false`, `LoadEditorSceneBspMemory` automatically strips `scene.lights` on default load while retaining `scene.bspLights`.
3. **3-Tier `rt_truelight`, `generatedLightBases`/`emitterLightOverrides`, `is_light`, & `EMISSION_RAY_ONLY` (`EditorDtalPipeline.cpp`):**
   - **`rt_truelight` exact semantics (`editor/EditorSettings.h`, `EditorDtalPipeline.cpp`):**
     - `0`: DTAL area lights disabled; `CollectAliasBases` emits fallback point lights (`generatedLightBases`) for emissive alias models.
     - `1` (default): DTAL area lights enabled (`emissiveLights` + `dtalProxy` bases), and non-qualified alias models still emit fallback `generatedLightBases` (`levelLights` / `modelLights` gate level vs model emitters).
     - `2`: DTAL area lights enabled, suppressing alias-model `generatedLightBases` (`!(settings.truelight < 2.0f)`).
     - Both `truelight == 1` and `2` populate `generatedLightBases` during `UploadStaticGeometry`, merged against `emitterLightOverrides` (persisted under top-level `qray_lights:` in `qray.lights.yaml`, including optional `light_shafts*` and `heat_haze*` fields for any emitter regardless of spot mode) via `ReapplyGeneratedLights()`. `ComputeEditorGlobalLightScale` (`rt_globallight_mult * 0.1 * rt_brightness`) scales all local lights (map entity dlights, custom lights, emitter overrides, and DTAL area lights) uniformly on the shared `Light Power` scale (`kEditorLightPowerToLegacyUnits = 100.0f`).
   - **`is_light` hard-switch, full-texture emissive default, & compound spotlights:** When emissive is enabled without `texture_emissive`, `luma:` blocks, or `texture_emissive: NONE`, materials default to **full-texture emissive mode** (`HasEditorUniformFullTextureEmissive` / `IsEditorUniformFullTextureEmissive`, sampling mean albedo RGB). When a user enables `is_light` in Material Editor, switch that material exclusively from ray-only emissive GI to NEE/DTAL even when `light_brightness == 0`; `light_color` (`hasLightColor`) overrides texture/albedo color manually when toggled on. Compound directional/spotlight DTAL clusters automatically merge contiguous curved faces (`MergeDirectionalBrushClusters` / `MergeAliasDirectionalGroup`) with smooth rounded border falloff. *(Current SDK caveat: `light_focus` UI sliders in `EditorPanels.cpp` span `0..180°`, while `EmissiveCone` in `EditorDtalPipeline.cpp` treats `lightFocus` as a **half-angle** and disables focus or resets projectors to `45°` whenever `> 90°` — always author `light_focus` in `0..90°`.)*
   - **`defaultEmissiveTexture` & clearing lamps cleanly:** Single-stage `q3map_surfacelight` shaders (e.g. `spotlamp_l`) must populate `EditorSurface::defaultEmissiveTexture = def.map` so clearing a lamp via `texture_emissive: NONE` + `is_light = false` zeroes baked RME emission, disables automatic DTAL generation, and persists `texture_emissive: NONE` / `emissive_enabled: false` cleanly in YAML.
   - **Never lose YAML deletions (`IsEmittedMaterialKey`):** All **95** managed YAML material keys in `kOwnedMaterialKeys[]` (`editor/EditorSession.cpp`) are checked by `IsEmittedMaterialKey`; every newly added YAML material key **must** be registered there, otherwise `EditorMaterialsDocument::WriteMerged` resurrects cleared keys from the existing file on Save!
   - **Indirect bounce & dark-room noise:** Never withhold `QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT` solely because `!params.luma` or set `kEditorDefaultRoughness` (`0.8f`) to `1.0f` (both kill soft indirect bounce). In dark rooms where ray-only emissive surfaces are noisy, switch key fixtures to `is_light`/DTAL and keep `rt_filmgrain 0`. Whenever an authored YAML override exists (`hasAuthoredOverride`), skip host procedural RME synthesis (`skipProceduralRme`) so authored maps stay intact.
4. **Cloud-Only Skyboxes & Procedural Sky Parity:**
   - For cloud-only sky shaders (`skyparms - <height> -` with no 6-sided box), synthesize a clean skybox backdrop and maintain sun-disc atlas parity when `rt_physical_sun 0`.
   - Call `sceneRuntime.AdvanceCelestialClock(deltaSeconds)` every frame so time-of-day sky animation advances smoothly, honor `sky.proceduralAtmosphereConfigured` and `proceduralCloudsShapeConfigured`, and note that baseline cloud parameters (`color`, `coverage/density/wind`, `altitude`, `thickness`) are packed inside `QrDrawFrameSkyParams::skyCubemapRotationTransform` (`Source/VulkanDevice.cpp`).
5. **Full Persistence Lifecycle (`qray.lights.yaml` & `Generate lights from map`):**
   - Maps without a `lights:` block in `qray.lights.yaml` start with `scene.lights` empty (`0` standard map dlights) in both `quakerayeditor` and runtime renderers.
   - Clicking **Generate lights from map** (in `Light Editor -> Entity`, `Light Editor -> Global`, `Material Editor -> Entities`, or `Edit -> Generate Lights from Map...`) runs `ExtractEditorSceneBspLights` on demand, populates `scene.bspLights` and `scene.lights`, and saves the level's lights to `qray.lights.yaml`.
   - When the user disables (`enabled: false`), edits, adds, or deletes standard map lights and clicks **Apply**, `EditorSession` writes the complete active state (including `class:` metadata and an explicit empty `lights: []` if a previously-saved `lights:` block is emptied) to `qray.lights.yaml`.
   - On next map load, an existing `lights:` block loads the authored/generated lights cleanly into `scene.lights`, and `lights: []` keeps `scene.lights` empty.

### 2.6 Multi-Part Model Preview, Decorative Models (`qray.models.yaml`), & MD3 Safety

1. **Assemble Multi-Part Characters Virtualized as `.character` (`EditorPreviewModel` in `editor/Scene.h`):**
   - In `postProcessModelCatalog(entries)`, inspect cleaned relative paths (`CleanRelativeAssetPath` + `NormalizeEditorAssetPath`). Whenever a directory contains at least two of `{lower.md3, upper.md3, head.md3}`, synthesize a single virtual entry `<dir>.character` and sort character entries predictably.
   - In `shouldHideModelCatalogEntry`, hide clutter like `_hand.md3`, `_1.md3`, `_2.md3` (first-person view weapon helpers), while keeping standalone weapons/props (`.md3`) selectable.
2. **Tag-Based Frame Assembly & MD3 Safety in `loadPreviewModel`:**
   - **Validate triangle indices against `numVerts`:** Corrupted or custom MD3 assets can contain out-of-range triangle vertex indices; validate every index `< surface.numVerts` before indexing to prevent out-of-bounds crashes.
   - **Parse `animation.cfg` leg-frame offset subtraction:** In id Tech 3 `animation.cfg`, leg animation indices start *after* torso-only animations in the shared frame table — subtract the torso-only frame skip (`legsStart - torsoStart`) from leg animation `firstFrame` values so `lower.md3` plays the right frames!
   - Concatenate `lower.md3` -> `upper.md3` (via `tag_torso` rigid 3×4 transform) -> `head.md3` (via `tag_head` rigid 3×4 transform) per `EditorPreviewModelFrame`.
   - Populate `EditorPreviewModel` fields cleanly: `hasMultiSections`, `defaultAnimationFps`, `randomSync`, `surfaceTextures`, `hiddenMaterials`, and `EditorPreviewModelFrame::groupPoses` (for MDL/multi-pose frame groups with `intervalSeconds`).
   - Load `*.skin` files (`default`, `red`, `blue`, etc.) into `EditorPreviewModelSkinPreset` (matching by `surfaceName`) and bind shader/texture prefixes via `resolveModelMaterialPrefix`.
3. **Decorative Models (`qray.models.yaml`, `EditorDecorations.{h,cpp}`):**
   - Stored per level under `<level>: models:` (or explicit `models: []`) in `qray.models.yaml` (`--models` CLI flag / `EditorPlayLevelRequest::modelsPath`), with fields `name`, `model`, `origin`, `angles` (`R_RotateForEntity` pitch/yaw/roll), `scale` (`[0.05, 10.0]`), `skin`, `frame`, `animate`, `fps`, `enabled`.
   - Both `quakerayeditor` and runtime hosts apply them identically via `EditorSceneRuntime::ApplyDecorationsDocument(..., decCtx)` -> `RebuildDecorationSceneGeometry(...)`: non-animated/non-dragged props bake directly into static `scene.surfaces`/`overlaySurfaces` (creating `EditorAliasInstance` records with `isDecoration = true` and `uniqueID = (3ull << 60) | (index + 1)`), while animated or dragged props upload per frame via `UploadDynamicDecorations(...)` (`0x60000000ull+` / `0x61000000ull+`). Any adapter supporting `loadPreviewModel` gets level decorations in both editor and runtime automatically.

### 2.7 Isolated Native Vulkan AI Texture Worker (`ggml-vulkan`) & 3-Tab PBR Pipeline

The editor's local `Generate with AI` pipeline (`EditorAiDialog`, `EditorAiTexture`, `editor/ai_worker/`) exposes a 3-tab PBR authoring flow (**Upscale** via `4x-PBRify_RPLKSRd_V3` [`RealPlksrPipeline`], **De-lighting** via `StableDelight` [`LotusPipeline`], and **PBR Fusion** via `PBRFusion4` [`LotusPipeline`], plus a standalone single-mode `Emissive` dialog) and must never run heavy neural inference inside `quakerayeditor` or via ONNX Runtime / WebGPU (Dawn) (ONNX Runtime removed `ROCmExecutionProvider` in v1.23+, and Dawn WebGPU lacks strict VRAM caps):

1. **Out-of-Process Child Worker (`quakeray_ai_worker`) & Packaging Caveats:**
   - `editor/EditorAiDialog.cpp` invokes `quakeray_ai_worker` (`editor/ai_worker/`) via `EditorAiWorkerClient` and `EditorAiWorkerProtocol` (`.qrai` binary NCHW tensor temp files + line-delimited `PROGRESS`, `VRAM`, `PROVIDER`, `DONE`, `ERROR` messages on stdout, supporting `--clamp` for non-seamless clamping).
   - Process isolation guarantees 100% VRAM and host RAM reclamation on exit, instantaneous `Cancel` via child termination (`CancelActiveEditorAiWorker`), and survival of `quakerayeditor` with unsaved edits preserved if a driver reset or worker failure occurs. On Linux, `EditorAiWorkerClient.cpp` sets `prctl(PR_SET_PDEATHSIG, SIGKILL)` on the child so worker orphans never outlive a crashed editor; place `quakeray_ai_worker` at the expected path relative to `quakerayeditor`.
   - `EditorAiModelDownload` provides a built-in native HTTPS GGUF downloader (WinHTTP on Windows, and **`dlopen("libcurl.so.4")` / `libcurl.so` at runtime on Linux** — because it is loaded dynamically, `ldd quakerayeditor` will **not** list `libcurl`; ensure `libcurl4` is installed in target Linux environments) with `.part` staging and streaming SHA-256 verification.
2. **3-Tab PBR Workflow, 1:1 Height→Normal/Gloss Sync, Seam Grid, & GGUF Exporter Rules:**
   - Save generated maps deterministically per base texture under per-kind folders (`textures/normal_map/`, `textures/height_map/`, `textures/gloss_map/`, `textures/emissive_map/`, `textures/upscaled/`, `textures/delit/`) and update the pool slot in place when regenerating so source game assets stay untouched without creating duplicate textures.
   - **Upscale (`4x-PBRify_RPLKSRd_V3`):** Produces `2x`/`4x` super-resolution albedo with detail/blend strength and sharpening controls, plus upstream `Use Upscaled diffuse` wiring into downstream tabs.
   - **De-lighting (`StableDelight`):** Strips baked directional shading and specular highlights cleanly into a flat de-lit diffuse map and feeds **PBR Fusion** via `Use De-lit diffuse`.
   - **PBR Fusion (`PBRFusion4`):** Runs on full working resolution (`512`/`768`/`1024 px` + `<= 64 px` wrap halo `kSeamlessHaloMaxPx` when `Seamless` is enabled via `PrepareEditorLotusInputNchw`, plus 3×3 neighbor-grid seam stitching/calibration via `BuildEditorGridStitchedSeamRgba` / `styleRefs`), extracts detrended height (`ExtractEditorPbrFusionHeight`), applies pure-C++ edge-preserving bilateral filtering (`ApplyEditorHeightBilateralSmooth`), and derives `texture_height`, `texture_normals` (Scharr gradients), and `texture_gloss` from the exact same adjusted height field (`BuildEditorAdjustedHeightFieldAndRgba`). Clicking **Apply All** writes all three maps (`_height.tga`, `_normals.tga`, `_gloss.tga`) in one click.
   - **GGUF exporter invariants (`tools/export_ai_gguf.py`):** Keep all tensor names strictly `<= 63` bytes (`GGML_MAX_NAME = 64` including NUL terminator), keep **all 1D tensors** (biases/norms), `to_img.init_pos`, and precomputed text/timestep embeddings (`lotus.emb`, `lotus.context`, `delight.context`, `delight.ctrl_emb`, `delight.unet_emb`) in **FP32**, and export multi-dimensional weights as unquantized **FP16 GGUF v3** (`*-fp16.gguf`, 32-byte aligned).
3. **Native `ggml-vulkan` Execution, FlashAttention, & Memory Discipline:**
   - `GgmlOps::ExactMultiHeadAttention` uses `ggml_flash_attn_ext` with `F16` K/V casts and `GGML_PREC_F32` accumulation when `(dHead % 8) == 0 && dHead >= 8`, avoiding multi-gigabyte $O(N^2)$ attention matrices so `PBRFusion4` and `StableDelight` run single-tile (`1/1`) even at `1024 px` within a 16 GB VRAM budget.
   - Diffusion pipelines execute in sequential memory-isolated stages (`VAE Encode -> unload -> ControlNet/UNet -> unload -> VAE Decode -> cleanup`), query `VK_EXT_memory_budget` (`min(0.75 * total, free - reserve)` with `reserve = clamp(total/10, 512 MiB, 2048 MiB)`), pre-measure exact `ggml` graph buffer bytes before allocation, and apply automatic tiling (or CPU fallback) whenever a stage exceeds budget.
4. **Cloud Mode (Gemini API / Nano Banana 3) & Strict Manual UX Trigger:**
   - **Provider switch (`Local (GGUF)` vs `Cloud (Gemini API)`):** `EditorAiGeminiClient` provides optional cloud generation against `generativelanguage.googleapis.com/v1beta/models/<model>:generateContent` (`gemini-nano-banana-3` default, plus `gemini-nano-banana-2.1`/`2`, `gemini-3-pro-image`, `gemini-3.1-flash-image-preview`) using pure-C++ RGB PNG encoding, Base64, runtime `dlopen("libcurl.so.4")` / WinHTTP POST, user prompt + quick material presets (`Auto (None)`, `Metal + Rust`, `Pixel-Art Faithful`, `Stone / Brick`, `Tech Panel`), `EditorAiTextureStyle` (`RetroGame`, `PixelArt`, `CartoonComic`, `Realism`), optional text-only `useReference` toggle, `1K` sizing, and user-scoped API key storage in `ai_local.json` (`0600` on POSIX, never in repo or YAML).
   - **Strict manual trigger:** Inference (both local and cloud) must start **only** when the user clicks **Generate** / **Regenerate**. Never auto-run generation on opening the dialog, switching providers/presets/tabs, or finishing a model download. Display live percentage progress (`0–100%`) and stage status.

### 2.8 Non-Q3 Engine Family Adaptation Notes & Cross-Engine Matrix

Different classic engine families expose substantially different world formats, visibility structures, model pipelines, and build constraints. Plan around these architectural differences before writing an adapter or runtime renderer:

#### Cross-Engine Format & Adaptation Matrix

| Engine Family | World / Visibility Format | SkyVis / Cluster Strategy (GPU `LightGrid` Handles Lights) | Textures / Palettes / Cutouts | Models & Skinning | Render / Blend Modes | Build & ABI Notes |
|---|---|---|---|---|---|---|
| **Quake 1 (id Tech 1)** | `BSP29` / `BSP2` / `2PSB` | Built-in loader; fold large `BSP2` maps `<= 8191` clusters for `skyVis` & local `LightVolume`s | Embedded 8-bit miptex + `palette.lmp`; `{` cutouts | `.mdl` / `.spr` (morph frames) | Opaque, water warp, alpha cutouts, additive sprites | C99 + CMake/Make; `.pak` / `.pkz` |
| **Quake II (id Tech 2)** | `IBSP` v38 | Native clusters (`<= 8191`) for `qrUploadClusterSkyVisibility` & local `LightVolume`s; GPU `LightGrid` handles light culling | `.wal` + `pics/colormap.pcx` 768B palette; bleed opaque RGB into alpha-0; `mtexinfo_t::next` chains | `.md2` (morph), `.sp2` sprites | `SURF_TRANS33/66`, `SURF_WARP` (`TURB_WARP_BIT`), `RF_TRANSLUCENT` | Meson/CMake (sidecar if Meson); `.pak` / `.pkz` / `.kpf` |
| **Half-Life (GoldSrc)** | `BSP30` (often `> 8192` leaves) | Fold `> 8191` leaves into spatial grid (`<= 8191` clusters) for `skyVis` & local `LightVolume`s (no PVS row remap needed for lights) | `WAD3` per-miptex 256-color palettes (`"wad"` key); `{` index-255 cutout (bleed RGB!), `~`, `+0~`, `+0..9` | `StudioMDL` `.mdl` (CPU bone skinning, 128 bones, `*t.mdl`, `*01.mdl`) | Full `kRender*` (Normal, TransColor, TransTexture, Glow, TransAlpha, TransAdd), `STUDIO_NF_*`, `triangleapi_t` lines | Waf/CMake (sidecar if Waf); `REF_SOFTWARE` window to avoid GL |
| **Quake III (id Tech 3)** | `IBSP` v46 + `MST_PATCH` + `MST_TRIANGLE_SOUP` | Native clusters (`<= 8191`) for `skyVis` & local `LightVolume`s; GPU `LightGrid` handles light culling | Multi-stage `.shader`, `.tga`/`.jpg`, `q3map_surfacelight`, `.skin` | `.md3` (morph + `tag_*` multi-part + `animation.cfg`) | Arbitrary GL blend pairs (approximate unsupported ops), `tcMod`, `rgbGen`, `deformVertexes` | C99 host + C++20 `.so` (`dlopen`), `.pk3` / `.pk3dir` only |
| **RtCW / Jedi Knight (id Tech 3 forks)** | `IBSP` v47 (RtCW) + runtime `SetFog`/`fogvars` | Native clusters (`<= 8191`) for `skyVis` & local `LightVolume`s | `.shader` + case-sensitive `Main/` on Linux | `MDC` / `MDS` / Ghoul2 skeletal + `.md3` | Multi-stage `.shader` + runtime fog & distance cull | **Separate incompatible SP vs MP renderer ABIs** (2 `.so` targets) |
| **Doom 3 (id Tech 4)** | ASCII `.proc` portal areas (no binary BSP/PVS) | Area-graph clusters (`QrVertex::cluster`) or clusterless (`cluster = 0`, omit `qrUploadClusterSkyVisibility` so all clusters default sky-visible) | `.mtr` material scripts, native normal/specular maps | `.md5mesh` / `.md5anim` (CPU multi-weight skinning) | All-dynamic `renderLight_t` (no lightmaps), 3D GUI surfaces, mirror/camera subviews | C++98/11 -> C++20 migration, strip `SDL_WINDOW_OPENGL`, 64-bit host vs 32-bit `gamex86.dll` mods |

#### Engine-Family Specific Blockers & Patterns
- **id Tech 4 (Doom 3 family):**
  - Maps store ASCII `.proc` portal areas rather than binary BSP trees/PVS — run clusterless (`QrVertex::cluster = 0`, omitting `qrUploadClusterSkyVisibility` so `clusterSkyVis` defaults all `0xFF`, and passing `QR_CLUSTER_NONE` `~0u` on volumetric smoke puffs) or synthesize area-graph clusters (`<= 8191`) for `skyVis` / `qrGenerateLocalLightVolumes`.
  - Lighting is 100% dynamic (`renderLight_t`) with no baked lightmaps; upload shadow-casting dynamic lights cleanly via `qrUploadSphericalLight`/`qrUploadSpotLight` (preserving stable `uniqueID`s!) while **excluding stencil shadow volumes** (`ParseShadowModel` / shadow meshes) from ray-tracing BVH uploads!
  - CPU-skin multi-weight `.md5mesh` skeletal geometry before `qrUploadGeometry` (or use `QR_Rig_BuildFromMD5` from `qray::dismember` for rig/ragdoll/dismemberment).
  - Render 3D in-world GUI surfaces (`tr_guisurf`) via world raster overlays and guard mirror/remote-camera subviews (`tr_subview`) so they do not corrupt the main camera transform or tonemapper history.
  - Upgrade legacy C++98/11 compiler flags to C++20 for SDK headers, remove hardcoded `SDL_WINDOW_OPENGL` creation, and remember that 64-bit engine builds cannot load legacy 32-bit `gamex86.dll` mod binaries.
- **GoldSrc (Half-Life family):**
  - Map all six `kRender*` modes cleanly (`kRenderNormal` -> traced opaque; `kRenderTransAlpha` -> `ALPHA_TESTED`; `kRenderTransTexture` / `kRenderTransColor` -> physical glass or raster alpha blend; `kRenderTransAdd` / `kRenderGlow` -> additive raster overlay).
  - Load `WAD3` archives referenced by worldspawn `"wad"` keys (each miptex carries its own trailing 256-color palette). Interpret texture name prefixes: `{` = index-255 binary cutout (**bleed RGB from opaque neighbors into alpha-0 texels** to stop dark bilinear fringes), `~` = emissive light texture, `+0~` / `+0..9` = toggleable/animated texture sequences.
  - Extract `light_environment` as directional sun, honor `spawnflags & 1` (initially off) on light entities, and fold `BSP30` leaves into `<= 8191` spatial clusters (`Q2_MAX_CLUSTERS`) for `skyVis` and `qrGenerateLocalLightVolumes`.
  - CPU-skin `StudioMDL` vertices through up to `128` bone transforms and upload with an identity `QrTransform`; resolve `*t.mdl` external texture companion files, hide split-sequence `*01.mdl` files from editor model catalogs, honor `STUDIO_NF_CHROME` / `STUDIO_NF_MASKED` / `STUDIO_NF_ADDITIVE`, and map `triangleapi_t` line modes to `QR_RASTERIZED_GEOMETRY_STATE_FORCE_LINE_LIST`.
- **id Tech 3 Forks (Return to Castle Wolfenstein / Jedi Knight family):**
  - Support `IBSP` v47 header version (RtCW) and skeletal/compressed models (`MDC`, `MDS`, Ghoul2) alongside `.md3`.
  - **Dual incompatible SP vs MP renderer ABIs:** Build separate SP and MP renderer shared libraries with explicit compile-time ABI struct-size/export verification — loading an SP renderer `.so` into an MP binary (or vice versa) crashes immediately.
  - Forward runtime `SetFog` / `fogvars` state into SDK fog parameters, and normalize case-sensitive asset directory names (e.g. `Main/` vs `main/`) on Linux.
- **id Tech 2 (Quake II family):**
  - Supply `palette768` (trailing 768 bytes of `pics/colormap.pcx`) to `LoadBspSceneMemory` for `.wal` texture decoding.
  - **Opaque-neighbor RGB bleeding into alpha-0 texels:** Index-255 transparent cutouts and UI sprites often store dark/magenta RGB in transparent pixels, causing black bilinear fringes when sampled on GPU. Dilate RGB from opaque neighbors into every `alpha == 0` texel on upload (applies equally to GoldSrc `{` textures!).
  - Register `.kpf` alongside `.pak`/`.pkz` in `extraArchiveExtensions`, flag `SURF_WARP` liquids with `QR_GEOMETRY_UPLOAD_TURB_WARP_BIT`, and walk `mtexinfo_t::next` chains for animated brush textures.
- **Non-Z-Up, Left-Handed, or Non-`40 u/m` Hosts:**
  - Declare exact host axes and handedness in `qrSetSpatialConvention` before any uploads (`sceneXAxis`, `sceneYAxis`, `sceneZAxis`, `hostIsRightHanded`).
  - Centralize your single `unitsPerMeter` constant (default `40.0f` for Quake-scale hosts) and scale every metric field (`rayLength`, `cameraNear`, `cameraFar`, `light.reach`, `light.radius`, `cellWorldSize`, `radianceCacheCellSize`/`LodDistance`, `ssdoRadius`, `lightVolumeLocal`, `fog`, `volumetricFar`, glass thickness) by `1 / unitsPerMeter`. Pass relative emitted power directly on spherical/spot/polygonal lights (`unitsPerMeter^2` scaling applies only when converting Quake's `light`-key units in `EditorSpatial`).

---

## Part 3 — Graveyard of Pitfalls (What Broke and How to Avoid It)

### Quick Triage Table: Symptom -> Cause -> Fix

| Symptom | Root Cause | Fix (Reference) |
|---|---|---|
| Black screen + `QR_FEATURE_UNAVAILABLE` log spam on Linux | `QR_PRESENT_MODE_IMMEDIATE` unsupported or GL context attached to Vulkan window | Fall back to `QR_PRESENT_MODE_VSYNC` + `maxFrameLatency = 1`; use non-GL window & `SDL_VIDEODRIVER=x11` (§1.2, Pitfall 25) |
| Crash or white/missing dynamic models starting on **frame 2** | Host called `dynamicMaterialBakes.BeginPass()/EndPass()` per frame | Remove `BeginPass`/`EndPass` in runtime host; free only in `DestroyGpuResources` (Mode B #4, Pitfall 7) |
| Indoor sun leaks or missing smoke sun on clusterless host | `skyVis` bitset out of sync (`> 8192`), `QrVertex::cluster` wrong on BSP maps, or volumetric smoke puffs passed `cluster = 0` | Fold `<= 8191` clusters for `qrUploadClusterSkyVisibility`; use `QR_CLUSTER_NONE` (`~0u`) on clusterless volumetric smoke puffs (§1.3, Pitfall 20) |
| Flickering Direct ReSTIR, `LightVolume` probe pop/thrash, or LightGrid tail spillover | Unstable per-frame light `uniqueID`s breaking `prevToCur` + triggering 8-frame `DirtyLightAabb` invalidation, dim-light filtering mismatch, or BSP+DTAL double emission | Keep light `uniqueID` stable across frames; filter `< kLightMinColorSum`; tune `reach` / `qrSetLightGridReachOverrides` (§1.3, Pitfalls 12, 39) |
| Blown-out SDR/HDR highlights or washed-out emissives | `pTonemappingParams == nullptr` (`QR_TONEMAP_MODE_SDR` 22x gain) vs zeroed struct (`OFF`), or `pBloomParams == nullptr` (legacy `64x` bloom) | Pass explicit `pTonemappingParams` (SDR `5` or AgX `4`, `whitePoint = 20.0`) & `bloomIntensity = 0` + `postEffectParams.pBloom` (§1.2, Pitfall 26) |
| Flat normals, zero emission, or pitch-black world with `pTexturesParams` / `pIlluminationParams` | Zero-initialized `pTexturesParams` zeroes `normalMapStrength` & all 64 `lightStyleScales`; zero-initialized `pIlluminationParams` clamps `cellWorldSize = 2.5e-5 m` & turns GI/denoiser OFF | Initialize `normalMapStrength`, `emissionMapBoost`, and all 64 `lightStyleScales = 1.0f`; pass `nullptr` or explicit `idTech8Configured = QR_TRUE` `pIlluminationParams` (§1.2, Pitfall 26) |
| 2D HUD upside down or `QR_WRONG_ARGUMENT` on UI draw | OpenGL Y-up ortho matrix or `DEPTH_TEST \| DEPTH_WRITE` on `SWAPCHAIN` | Use Vulkan Y-down NDC (`proj[5] = +2/H, proj[13] = -1`); clear depth flags on `SWAPCHAIN` (§1.4, Pitfall 29) |
| Scrolling `tcMod` overlay frozen in place | `QR_RASTERIZED_GEOMETRY_STATE_TEXCOORD_TRANSFORM` (`256`) bit missing | Set `TEXCOORD_TRANSFORM` whenever `texCoordOffset` is used (§1.4, Pitfall 29) |
| Banners, grates, foliage, or arches vanish from behind | Single-sided `cull none` geometry under `rayCullBackFacingTriangles = QR_TRUE`, or closed `MST_PATCH` normal-sum flip | Duplicate `twoSided` traced geometry with inverted normals/indices; validate `MST_PATCH` per quad (§1.4, Pitfalls 10, 28) |
| Pitch-black bullet decals, dark halo on plasma marks, or black hole in explosions | Exposure-scaled/converted darken decals, `SRC_ALPHA/ONE_MINUS_SRC_ALPHA` on energy marks, or decals submitted after explosions | Upload raw darken textures, use `SRC_ALPHA/ONE` for energy marks, submit decals **before** explosions, clamp `cameraNear = 1..3u` (§1.5, Pitfall 22) |
| Solid black boxes around sprites, pitch-black smoke, `SMOKE`/`DEPTH_ONLY` error, or mirrored `"1"` sprites | 32-bit opaque-alpha sprite classified as alpha-blend, zeroed `smokeLook`, mixed `SMOKE`/`PARTICLE*`/`DEPTH_ONLY`, or `viewaxis[1]` mapped to `u = 1` | Scan `any(alpha < 250)`, keep `SMOKE`/`PARTICLE*`/`DEPTH_ONLY` mutually exclusive, populate non-zero `smokeLook`, map camera-left `+Y` to `u = 0` (§1.5, Pitfalls 23–24) |
| Deadlock on screenshot or crash/UAF on exit | Spin-waiting `qrGetFrameReadbackStatus` without pumping frames, or freeing `readbackBuffer` before `qrDestroyInstance` | Pump frames while polling; keep `readbackBuffer` alive past `qrDestroyInstance` (§1.6, Pitfall 27) |
| `VUID-09600` / `VK_ERROR_DEVICE_LOST` on storage textures | `VK_IMAGE_LAYOUT_GENERAL` image wrapped via `wrapEngineTexture` | Use `rhi::wrapEngineStorageImage` and verify `0` VUIDs under `VK_LAYER_KHRONOS_validation` (Part 4, Pitfall 30) |
| Shimmering/banding walls under FSR Performance | Stale FFX `.so`, `PrepareForSize` after `FillUniform`, or missing `interpolate_lf` plane distance | Keep `PrepareForSize` before `FillUniform`, capped `fHistoryWeight`, plane-distance `interpolate_lf`, rebuild FFX `.so` (Pitfall 13) |
| Edited `config.cfg` or updated code defaults ignored on map load | Archived `q3config.cfg` stomping authored settings on every frame | Load authored files first, clear RT cvar `modified` flags, apply with `onlyModified = true` (§1.2, Pitfall 29) |
| Dynamic entity silently missing or static upload throws `QR_WRONG_ARGUMENT` | `uniqueID` collision with `EditorSceneRuntime`/`EditorDtalPipeline`/`EditorOverlayPipeline` | Allocate host dynamic IDs in `>= 0x4000000000000000ull` (§1.2, Pitfall 26) |
| Red/colored indirect GI turns pale pink, emissives blow out to flat white, close lamps wash out, or rough non-metallic walls bleach white | Missing `Q2_LF_CHROMA_TO_RADIANCE` SH `L00` compensation, over-driven `emissionMaxScreenColor`, indirect `0.02` solid-angle clamp hitting direct lights, zero `chromaPreservation`, or unattenuated rough-dielectric `+0.04` specular / `diffuse` fallback | Keep `CmQ2Adapter` `1 / 0.282095` chroma rescale + `LIGHT_CHROMA_BOOST = 1.0`, keep `emissionMaxScreenColor` ~`4.0f` (`1.5f` fallback), restrict `0.02` clamp to indirect, set `chromaPreservation = 0.8f`, and keep `q2GetCompositeSpecularColor` + roughness-damped grazing Fresnel + metallic-gated `roughSpecFallback` (Pitfall 31, [gi-and-denoiser.md](gi-and-denoiser.md)) |
| Black LF ghosting trails behind weapon / screen edges, or dark bands on grazing corners | Clip-space depth gradient, legacy LF deflicker without depth/normal/bounds checks, or missing 5×5 CLT antilag / grazing tangent-plane checks | Keep `q2DepthGradMode = 1u` (`1 / max(0.0025, gradDepth.z)`), keep default `finalGatherEnabled = 1` + Streamlined Compose (`fltEnable[1] = 1.0f`) + 5×5 spatial moment fallback (Pitfall 32, [gi-and-denoiser.md](gi-and-denoiser.md)) |
| Doors, lifts, platforms, or moving brush entities are completely invisible, hollow/inside-out, or pitch black | Unparsed `*1..*N` inline BSP submodels falling through to external model loader, alias winding flip applied to BSP movers, zero `QrGeometryUploadInfo::transform`, `(0,0,0)` origin `cluster == 0`, `visibilityType` missing from `rayCullMaskWorld`, or exceeding `MAX_BOTTOM_LEVEL_GEOMETRIES_COUNT = 4096` | Parse `LUMP_MODELS[1..N]` synchronously in `LoadWorld` (grouping faces by shader), skip alias winding flip & raster-env shortcuts (`!isBspSubmodel`), set identity 3×4 `transform`, nudge per-vertex clusters with centroid fallback, keep full shader/pass-through classification (Pitfall 33, §1.4) |
| Bogus low FPS / telemetry readings from benchmarking inside `quakerayeditor` | Validating performance in editor (lacks runtime FPS/pass/ray telemetry or uses Debug build) | Benchmark strictly in a real Release host executable (`sanitizers OFF`, uncapped `QR_PRESENT_MODE_IMMEDIATE` / `MAILBOX`) (Pitfall 34) |
| GPU particles, legacy particles, volumetric smoke, or screen-space distortions bleed through sky brushes | Pass reads only `framebufDepthNdc` (`1.0`) or `framebufDepthWorld` (`rayLength * 2.0`) on sky hits, or relies solely on host `DEPTH_ONLY` polygons | Keep `framebufDepthNdc`/`framebufDepthWorld` sky invariants intact; render raster FX inside `RhiRasterOverlayPass` (`RsDepthCopying.frag.hlsl`), bind `RhiRtPrimaryPass::GetOccluderDepthTexture(frameIndex)` in compute/volumetric/post-FX passes, and clamp glass/water segments to `skySegDist` in `RtQ2ReflectRefract` (Pitfall 35) |
| FSR 4 / Frame Generation missing on Linux, dark/corrupted FG SDR frames, stuttery 25 FPS feel at 50 FPS counter, or `frame skeleton is unavailable` on startup | Missing runtime `ffx/` DLLs or assuming FSR 3 fallback, non-VSync/composited swapchain or mismatched HDR/UNORM encoding, stale upscaler context on ML <-> analytical switch, or unpatched NVRHI (`c_MaxBindingLayouts = 8`) after submodule reset | Query availability (`Not supported on Linux` / `Not available`), recreate upscaler/FG contexts on mode switches, enforce strict `QR_PRESENT_MODE_VSYNC` + disable `present_wait2` while FG is active (and unredirect fullscreen compositor windows on X11), keep FG SDR swapchain `UNORM` with explicit sRGB UI encoding + 4-slot HUD-less capture, use `presentedFpsX10`, and re-apply `nvrhi-max-binding-layouts.patch` (Pitfall 36) |
| Volumetric fog leaks sunlight or bright dots/blobs onto dark walls and arch silhouettes, or enabling Light Shafts fills the whole level with haze | Coarse `transparencyFroxels` direct sun unsubtracted when `sunEnabled != 0u`, `1 / validWeight` & `1 / weightSum` corner blow-up, hollow-BSP void misses admitting sun, missing wall `traceOpaqueWallDist` / `RG32F` bilateral XY accum lookup, or non-zero `mediumSigma` injected for global light shafts | Store `RG32F` `(minDepth, maxDepth)` bounds (cleared/fallback `{0, 1e6}`), trace `traceOpaqueWallDist` + `sliceOcc` in boundary bands, decouple coarse `transparencyFroxels` when `sunEnabled != 0u` or `sliceOcc < 0.999`, enforce `WORLD_2` `SKY` flag on hollow BSP sun rays, clamp `max(weightSum, 0.25)` / `max(validWeight, 0.35)` + LightGrid soft-core `rCore = 0.5 m` & cap `16.0`, use 4-tap bilateral XY lookup in `CmLightShaftAccum` & depth-aware `sampleVolumeHistory` (`0.02 * extinctionSigma` floor), and keep `mediumSigma = 0` unless level fog is explicitly active (Pitfalls 14, 37) |
| Embedded CMake fails to find NVRHI/Vulkan, `renderer_qray` misses `EditorDecorations`/`EditorParticles`/`stb_image.h`, or `qray::audio` HRTF fails silently | Host didn't add Vulkan+NVRHI before `QuakeRaySDK` (`QR_RENDERER_STANDALONE == OFF`), missed UI-free `editor/*.cpp` or `Source/Stb`, disabled `QR_BUILD_DISMEMBER` with editor, or omitted `hrtf/quakeray-neutral.mhr` + `qrAudioConfigureLocalHrtfPath()` before `alcOpenDevice` | Find `Vulkan` + add `nvrhi` before `QuakeRaySDK`; include all 12 `editor/*.cpp` + `Source/Stb`; keep `QR_BUILD_DISMEMBER=ON` with editor; deploy `Assets/audio/quakeray-neutral.mhr` & call `qrAudioConfigureLocalHrtfPath()` before `alcOpenDevice` (§1.1, §1.8, Pitfall 38) |
| Circular wall-DTAL halo noise, corner noise or `O(M)` FPS drop as `rt_restir_candidates` rises `1 -> 64`, or corrupted DTAL weights | Re-rolling masked DTAL UVs on reuse, multi-ray/`O(M)` suffix search or depth loads inside `M`-loop, feeding raw `sampleCount = M` into Pairwise MIS, or clobbering packed local OBB in `ShLightEncoded.__pad0` / fractional `data_2[3]` | Preserve packed `sampleSeed16` + occluded-hint bits in `ShRestirReservoir`, never reuse `ShLightEncoded.__pad0` on `LIGHT_TYPE_TEXTURED_AREA` (read `numVerts` via `floor`/`int`), keep 1-ray `O(1)+O(log2 M)` Top-8 folding + Talbot Chained RIS, and keep `q2RestirSetConfidence(4u)` before pre-reuse visibility (Pitfall 40) |

Every item below happened in real integration and debugging sessions. Treat each as a hard invariant.

### Pitfall 1: Duplicating Static Scene, Material, DTAL, or Lighting Pipelines Between Editor and Runtime
- **Symptom:** The editor (`quakerayeditor`) and the live game (`renderer_qray`) diverge on the exact same map: different DTAL area lights, missing material bakes, missing overlays/cutouts, different sky/sun defaults, or a bug fixed in one target while still broken in the other.
- **Root Cause:** Building a separate host-side loader/pipeline parsing `qray.materials.yaml` / `qray.lights.yaml`, building DTAL, or uploading static BSP geometry separately instead of reusing the editor's pipeline in one shared layer.
- **Fix:** Never duplicate static world pipelines. Keep UI-free shared logic in `QuakeRaySDK/editor/` (all 12 UI-free modules), compile that shared core + the single host `EditorFormatAdapter` into **both** executables, bridge live game VFS with `EditorAssetSource::SetVfsCallbacks`, set `includeInlineSubmodels = false` for runtime moving brush submodels, and enforce 1-to-1 parity via an automated test (`qray_authored_tests`).

### Pitfall 2: Mixing Adapter Code into `QuakeRaySDK`
- **Symptom:** Game-specific loaders (`<Game>Bsp.cpp`, `<Game>Shader.cpp`, `<Game>Model.cpp`, `<Game>EditorAdapter.cpp`) get committed inside `QuakeRaySDK/editor/`, polluting SDK PRs with game-specific internals.
- **Root Cause:** Treating `QuakeRaySDK/editor/` as the owner of every game's asset format instead of keeping only the generic adapter hook (`EditorFormatAdapter`) in SDK.
- **Fix:** Keep all game-specific loaders in the host repo, build them via `QR_EDITOR_ADAPTER_SOURCES` / `QR_EDITOR_ADAPTER_INCLUDE_DIRS`, and put only generic SDK/UI features and UI-free shared scene runtime code in `QuakeRaySDK` PRs.

### Pitfall 3: Predefined Surface Lights Without Selection Circles in `Light Editor`
- **Symptom:** Lamps, ceiling panels, torches, and jump pads cast real-time ray-traced light in `QuakeRay`, yet have **no cyan selection circle**, do not appear under `Light Editor -> Entity`, and cannot be turned off or deleted.
- **Root Cause:** Adapter ignored `q3map_surfacelight` / `lights.rad` brushes or excluded traced surfaces from `scene.lights`, leaving them to DTAL / `QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT` (`BuildEmissiveLights`). DTAL area lights generated purely from textures do not create `EditorLight` gizmos/entities.
- **Fix:** Gate predefined map emitter extraction (`light`/`lightJunior` entities **and** `q3map_surfacelight` / `lights.rad` fixtures) behind `options.parseBspLights` (and implement `extractBspLightsMemory`) so maps load with 0 unsolicited dlights until **Generate lights from map** is triggered, and avoid auto-emitting hidden DTAL/ray-only surface light duplicates when `usesExternalLightingModel` is true.

### Pitfall 4: Hardcoded Model Filters & Deleted Standard Lights Returning on Reload
- **Symptom:** Standard map lights were filtered or altered by hardcoded names, OR deleting all standard lights in `Light Editor` caused every light to reappear on the next map load.
- **Root Cause:** Relying on engine-specific model lists (`IsLevelLightModelTexture` in `EditorDtalPipeline.cpp` exists only as a Quake-compat fallback when `defaultLightModels` is unset), and omitting the `lights:` YAML block when `m_scene.lights` is empty makes the loader lose explicit empty state vs fresh map defaults.
- **Fix:** Populate `EditorFormatAdapter::defaultLightModels` in your host adapter instead of adding engine-specific names inside `QuakeRaySDK/editor/`. Default map loads keep `scene.lights` empty (`options.parseBspLights == false`), serialize cleared saved `lights:` blocks explicitly as `lights: []` in `qray.lights.yaml`, and reserve BSP light parsing strictly for explicit **Generate lights from map**.

### Pitfall 5: Multi-Stage Shaders Rendering Black, Double-Dark, or Leaking Sky
- **Symptom:** Launch pads, teleporters, animated monitors, grates, banners, or flames appear black, show opaque black rectangles instead of glow, or show sky through cutout holes.
- **Root Cause:** Flattening multi-stage shaders to stage 0, keeping lightmap `GL_DST_COLOR GL_ZERO` multiply stages after RT replaced lightmaps, failing to clean black fringes on additive maps (`CleanAdditiveBlackBackground`), misclassifying `wetGlossAlphaMask` as cutouts, or tracing binary alpha cutouts without a backing layer.
- **Fix:** Separate traced base (`EditorSurface`) from animated/blended overlay stages (`EditorOverlaySurface`), strip lightmap/redundant `DST_COLOR ZERO` stages, offset cutout-underlay backing meshes inward with `OffsetEditorVerticesAlongSmoothNormals`, and follow §2.4's shader/parser rules.

### Pitfall 6: `std::__ios_failure: Is a directory` Crash on Bare Texture Names
- **Symptom:** Crash with `basic_filebuf::underflow error reading the file: Is a directory` when resolving a shader/material named e.g. `default` or a directory stem.
- **Root Cause:** On Linux/POSIX, `std::ifstream` succeeds in *opening* a directory path (such as `./textures/default/`), and only throws when attempting to read bytes from it.
- **Fix:** Always verify `std::error_code ec; std::filesystem::is_regular_file(candidate, ec)` before opening or reading any candidate path on disk (in `Assets.cpp`, `EditorApp.cpp`, and any host adapter helper).

### Pitfall 7: Stale `EditorMaterialBakes`, World Bake Wipe, & Frame-2 Dynamic Material Destruction
- **Symptom:** (a) In-place texture edits (`Generate with AI` / procedural masks) leave stale flat surfaces until restart; OR (b) editing a preview texture wipes unrelated level surfaces white; OR (c) every dynamic entity material crashes or turns invalid on **frame 2** of a runtime host.
- **Root Cause:** `EditorMaterialBakes` caches baked `QrMaterial` handles keyed by texture indices. Mutating a texture in place keeps the same index; calling global `m_materialBakes.Destroy(instance)` wipes live static geometry handles; and in a runtime host, `ResolveDynamicMaterial` returns cached handles from `m_dynamicMaterialCache` without setting `entry.used = true` in `dynamicMaterialBakes`, so calling `dynamicMaterialBakes.BeginPass()/EndPass(instance)` per frame destroys every cached dynamic material on frame 2! (`EditorMaterialBakes::InvalidateTexture` checks all 7 slots: `albedo`, `gloss`, `normal`, `heightTex`, `emissive`, `overlay`, `sssTex`.)
- **Fix:** Never call `dynamicMaterialBakes.BeginPass()/EndPass()` in a runtime host (let `DestroyGpuResources` clean up on map unload/exit). For in-place editor texture edits, recreate only that slot via `EditorSceneRuntime::CreatePoolMaterial` and call targeted `InvalidateTexture(m_instance, existing)` on `m_materialBakes` and `m_previewMaterialBakes`.

### Pitfall 8: Broken Multi-Part Models, Out-of-Bounds MD3 Indices, & `./` Path Mismatches
- **Symptom:** Multi-part characters show detached torsos/heads, wrong leg animations, missing skins, crashes on custom MD3s, or fail to appear in the `Models` browser.
- **Root Cause:** Archive/filesystem paths mix `./`, `\`, and mixed case; `.skin` entries bind `surfaceName` (not `shaderName`); `animation.cfg` leg frame indices include the torso-only frame offset; and custom MD3 triangles can reference out-of-range vertex indices.
- **Fix:** Run `NormalizeEditorAssetPath` consistently; validate every MD3 index `< numVerts`; subtract the torso-only frame offset from leg animations in `animation.cfg`; bind `.skin` entries by `surfaceName`; and synthesize `<dir>.character` entries inside `postProcessModelCatalog`.

### Pitfall 9: Quality Gate Rejections (`check_quality.py --strict-tools` & `check_local.sh`)
- **Symptom:** CI fails with missing copyright headers, `clang-tidy`, `cppcheck`, `lizard`, `ruff`, or ASan/UBSan test errors even when a Release build compiles cleanly, OR local `check_local.sh` skips editor / 6 CPU tests unless configured.
- **Fix:** Follow `QuakeRaySDK`'s strict quality rules (while `.github/workflows/quality-linux.yml` now builds audio + dismember + physics + editor + all tests, `tools/check_local.sh` requires `QR_CHECK_EDITOR=1` to include `quakerayeditor` / `qray_editor_multiselect_tests` and skips 6 standalone CPU test binaries in its explicit build list, while `check_quality.py` still skips `dxc` if `dxc` is off `PATH` — see Part 4 §2):
  - **GPL copyright headers:** Run `python3 -B tools/copyright_header.py --fix <files>` on every newly added C/C++/HLSL/Python/shell file.
  - **`lizard` limits:** Every modified/added C++ function must stay within `CCN <= 15`, `NLOC <= 120`, `params <= 7`.
  - **`clang-tidy` pitfalls:** Never use `std::system()` (`cert-env33-c`; use `fork`/`execv`/`waitpid` or `CreateProcessW`); avoid `const` on returned/moved locals (`performance-no-automatic-move`); use `std::lround(...)` instead of `int(x + 0.5f)` (`bugprone-incorrect-roundings`); verify against `--compile-commands`.
  - **`ruff` rules:** Python scripts under `tools/` must pass `ruff check --select=E4,E7,E9,F,B` and `python3 -B -m unittest discover -s tools -p "test_*.py" -v`.

### Pitfall 10: Closed 360° Bezier Patches Flipping Inside-Out & Uncoordinated `rayLength` / `cameraFar` / `skyboxRadius`
- **Symptom:** Cylindrical pillars and arched corridors turn invisible from outside and look X-rayed from behind, or large arena vistas clip halfway across the map or clip skyboxes.
- **Root Cause:** Evaluating a full Bezier grid as one high-degree patch, summing radial vertex normals over a symmetric 360° `MST_PATCH` (which cancels to `(0, 0, 0)` and flips winding on `-0.0f` noise), blindly flipping planar faces without checking `lightmapVecs[2]`, or leaving `rayLength`, `cameraFar`, and `skyboxRadius` uncoordinated.
- **Fix:** Tessellate `MST_PATCH` stepping by `2` over overlapping 3×3 sub-patches, weld seam normals (`dist^2 < 1e-4`), validate winding locally per quad/triangle (and planar faces against `lightmapVecs[2]`), and scale distances together:
  - `EffectiveRayLength = max(cvar, 4096, mapDiag * 2.5)` (Quake units, converted to meters)
  - `EffectiveCameraFar = max(EffectiveRayLength, 65536)`
  - `skyboxRadius = 32768`, passing the exact same far distance to `UploadSky`.

### Pitfall 11: Disabling Wave 3 Direct ReSTIR (`restirEnabled`) or Misusing Legacy `giBounceRays = 0.5f`
- **Symptom:** Glossy/metallic reflections show vertical bilateral blur/variance under `giBounceRays = 0.5f` when legacy indirect tracing is enabled (`finalGatherEnabled == 0`), OR legacy integrations disable ReSTIR assuming the old 1-frame uniform RIS behavior.
- **Root Cause:** Historically `rt_restir 1` ran 1-frame uniform RIS without temporal/spatial reuse, causing whole-scene flashing on dlights. In Wave 3, **Direct ReSTIR (`restirEnabled = 1`, `restirCandidates = 8`) is Wyman 2023 temporal + spatial Pairwise MIS** over `LightGrid` with `prevToCur` remapping and is **ON by default**! Meanwhile, `giBounceRays = 0.5f` only runs vertical bilateral spec reconstruction (`q2FetchReconstructedIndirectSpec` in `CmQ2Adapter.comp.hlsl`) when `finalGatherEnabled == 0` (under default `finalGatherEnabled = 1`, `RhiIdTech8Specular` handles indirect specular independently).
- **Fix:** Keep Wave 3 `restirEnabled = 1` + `lightGridEnabled = 1` + `finalGatherEnabled = 1` ON (and preserve stable light `uniqueID`s across frames — see Pitfall 39), default `giBounceRays = 1.0f` if running legacy `!finalGatherEnabled` mode, and assert order-independent membership in host light tests.

### Pitfall 12: Map-Wide Shadow Flickering (~10%), Dim-Light Cutoff Asymmetry, & LightGrid Tail Overflow
- **Symptom:** The entire level pulses ~10% darker/brighter, lights pop or drop unevenly, or dense lamp clusters overflow LightGrid fast slots into the streaming tail reservoir.
- **Root Cause:** (1) Modulating static DTAL power by fast `EvaluateEditorWave` shader waves pulses scene lighting; (2) failing to filter `!isfinite || power <= 0` or `< LightManager::kLightMinColorSum` (`0.0001f`) consistently before light upload; (3) assigning a flat huge `reach` or double-emitting BSP point lights + DTAL fills `LightGrid`'s `128`-entry per-cell fast heap (`kMaxFastPerCell = 128`, spilling into the tail reservoir).
- **Fix:** Do not modulate static DTAL power by high-frequency overlay waves; filter invalid/`< 0.0001f` lights cleanly; rely on auto-estimated physical LightGrid `reach` (or `qrSetLightGridReachOverrides`) and avoid double-emitting BSP point lights + DTAL; merge coplanar DTAL quads (`BrushDtalCluster`, default `rt_dtal_proxy = false`).

### Pitfall 13: FSR 3.1 "Heat Shimmer", Frame-0 Missing Jitter, 6×3 Performance Banding, & Unsynchronized Resets
- **Symptom:** Enabling FSR Performance/Ultra Performance blurs walls into shimmering "heat waves", produces 6×3 light banding on flat walls, skips jitter on frame 0/resize, turns low-res and pixelated, or desyncs framebuffers on preset changes.
- **Root Cause:** Running `FillUniform` before `PrepareForSize` on frame 0/resize skips subpixel jitter; uncapped `fHistoryWeight` causes shimmer while zeroing history disables temporal upscaling; naive depth weighting in `interpolate_lf` bleeds across 6×3 checkerboard/low-res blocks; and omitting `nvrhiFrameSkeleton->ReleaseFramebufferTargets()` before `framebuffers->PrepareForSize` leaves stale NVRHI targets.
- **Fix:** Ensure `PrepareForSize` runs before `FillUniform` on frame 0 and every resize; keep capped `fHistoryWeight` (`0.25` / `0.08` in `Source/FidelityFX_SDK_1.1.4/src/sdk/include/FidelityFX/gpu/fsr3upscaler/ffx_fsr3upscaler_accumulate.h`), tightened `RectifyHistory` bounds, and plane-distance `interpolate_lf` using `framebufSurfacePosition_Sampled` (`Source/Shaders/HLSL/CmQ2Atrous.comp.hlsl`); release NVRHI targets before resizing; and **always rebuild and redeploy `libamd_fidelityfx_vk.so` / `amd_fidelityfx_vk.dll`** whenever FidelityFX shader headers change.

### Pitfall 14: 4K FPS Collapse From Unculled Froxel Volumetric Light Shafts
- **Symptom:** Small arenas drop from ~200 FPS to ~45 FPS at 4K even with moderate triangle counts (~47k triangles).
- **Root Cause:** Oversized volumetric froxel grids ray-march deep into occluded rooms or empty zero-density space, or unstable `volumeCameraFar` / mismatched workgroup sizes break temporal froxel accumulation.
- **Fix:** Keep tightened volume resolutions (`128x72x64` / `192x108x96` / `256x144x128`), keep `[numthreads(4, 4, 4)]` in `CmLightShaftVolume.comp.hlsl`, keep `volumeCameraFar` stable across frames, preserve `CmLightShaftDepthBounds` (`cell.z > maxActiveSlice`) and zero-medium (`scatteringSigma <= 1e-6 && extinctionSigma <= 1e-6`) early-outs, and avoid duplicating static light emitters.

### Pitfall 15: Editor UX Regressions — Mirror Cubemaps, Disabled Stages, `Play Level`, & X11 `Tab` Focus
- **Symptom:** Toggling `mirror` keeps the old static cubemap texture; shader stage checkboxes do not toggle individual stages; `Play Level` launches without edited materials/lights/cfg/models; closing the launched game leaves `Tab` fly-mode broken in X11.
- **Root Cause:** Mirror promotion (`EditorMaterialPromotesOverlayToTraced`: `mirror`, `Glass`, `Water`) and `disabledStagesMask` checks were bypassed by overlay-only (`isOverlayOnly`) or environment paths; `Play Level` launched outside the active editor/game config; returning from a child game window skipped X11 focus/pointer recovery.
- **Fix:** Propagate `disabledStagesMask` and overlay-to-traced promotion identically through `EditorSceneRuntime`, `EditorOverlayPipeline`, and `EditorMaterial`; implement `buildPlayLevelCommand` (passing edited paths incl. `modelsPath` & `SDL_VIDEODRIVER=x11` in `envOverrides`); and handle X11 `FocusIn` / pointer-capture recovery (`EditorPlatformX11.cpp` / `EditorApp.cpp`) so `Tab` reliably re-enters fly mode after closing `Play Level`.

### Pitfall 16: Hardcoded `../gfx/textures` Breaking Standalone GPU Tests & Editor Deployment
- **Symptom:** `qray_spatial_twin_gpu` fails with `QR_ERROR_CANT_FIND_BLUE_NOISE`, or `quakerayeditor` post-build fails trying to copy missing `WaterNormal_n.png`.
- **Root Cause:** Hardcoding sibling-repo `../gfx/textures` paths instead of relying on bundled `Assets/textures/`.
- **Fix:** `QuakeRaySDK/Assets/textures/` bundles `BlueNoise_LDR_RGBA_128.png` and `WaterNormal_n.png`; `CMakeLists.txt` resolves `QR_TEST_TEXTURE_DIR` and `editor/CMakeLists.txt` resolves/copies each texture independently with `Assets/textures` fallback. Keep this per-file fallback intact when editing CMake rules.

### Pitfall 17: In-Process ML Inference (ONNX + WebGPU) Causing `earlyoom` & Vulkan `DeviceLostError`
- **Symptom:** Opening `Generate with AI` or switching model/resolution immediately locks up memory, triggers Linux `earlyoom` (>30 GiB RAM + 16 GiB VRAM exhausted), causes `Not enough memory for command submission`, and crashes `quakerayeditor` with `vk::DeviceLostError`.
- **Root Cause:** Running ONNX Runtime / WebGPU (Dawn) inside `quakerayeditor` executed unchunked quadratic attention concurrently with the 4K viewport renderer with no VRAM cap and no crash isolation.
- **Fix:** Follow Part 2.7 strictly — use isolated out-of-process `quakeray_ai_worker` on `ggml-vulkan` (`<= 75%` VRAM budget, 3-stage `LotusPipeline`, FlashAttention, automatic tiling, strict manual `Generate` trigger only, `prctl(PR_SET_PDEATHSIG, SIGKILL)` on Linux).

### Pitfall 18: HiDPI Panel Clipping, Destructive PBR Toggles, & Wiped `envMap` Masks
- **Symptom:** Controls truncate or overlap at 4K/1440p; unchecking a PBR section erases previously painted mask blocks on YAML save; unit tests testing `EditorMaterialBakes` produce zero gloss/emissive/SSS output; OR adding a normal map wipes embedded `roughnessMask`/`metallicMask` on `envMap` surfaces.
- **Root Cause:** Unscaled ImGui widget dimensions break above 1080p; `emissive_enabled`, `gloss_enabled`, and `sss_enabled` default to `false` unless toggled on, and `SampleBakeNormal` / `ResolveBakeContext` previously overwrote `envMap` roughness/metalness masks.
- **Fix:** Lay out panels using `EditorGuiScale()`, `EditorGuiFitButtonWidth()`, `EditorGuiComboWidth()`, and `EditorGuiButtonRow()` (`editor/EditorGui.h`); persist `emissive_enabled`/`gloss_enabled`/`sss_enabled` as non-destructive mute flags (explicitly setting them `true` in standalone bake tests); and preserve embedded `roughnessMask`/`metallicMask` inside `ApplyEmbeddedPbrMaskSample`.

### Pitfall 19: `Normal.a` Collisions, Relief POM Preconditions, & 5 Causes of Weak Bump/Gloss
- **Symptom:** Relief POM distorts glass/SSS or silently never activates, OR normal/gloss maps look flat and washed out up close.
- **Root Cause:** `Normal.a` packs three mutually exclusive masks (`ResolveBakedNormalAlpha`: active SSS -> glass transparency -> `texture_height`); Relief POM (`setupParallaxGeometry`) silently disables whenever no normal map is bound, layer-2 albedo IS bound, or `parallax_scale` (`layerColors[2].data[2]`, clamped `[0, 0.25]`) is zero; and weak bump/gloss stems from downsampling bakes, positive `mipLodBias`, `FAKE_ROUGH_SPECULAR_THRESHOLD` (`0.62..0.84`) roughness fade, sub-pixel Toksvig/LEADR (`min(normalMapStrength, 1.5)^2`), or low-contrast AI gloss percentile stretches. Also remember `IsChromeCapableMaterial` auto-promotes opaque gloss / `roughnessOverride < 0.02f` to `MIRROR`.
- **Fix:** Keep Relief POM bypassed on glass/water/SSS/overlay-alpha, bind a normal map with layer-2 albedo unbound when using POM, preserve up to `2048 px` bake resolution (`ComputeBakeTargetDimensions`), keep `mipLodBias <= 0`, and rely on `q2RegularizeDemodulatedSpecular` + sub-pixel LEADR instead of raising `minRoughness`.

### Pitfall 20: Multi-Engine Winding Inversions, `8192` SkyVis Cluster Cap, Unlit Clusterless Smoke, & Sealed Sky Portals
- **Symptom:** Porting id Tech 2 / GoldSrc / id Tech 3 engines leaves walls or models inside-out, causes indoor sunlight leaks or missing local `LightVolume` rooms on maps exceeding `8191` clusters, turns open skies pitch-black, OR makes volumetric smoke look unlit by the sun on clusterless engines.
- **Root Cause:** (1) Clockwise fan/model winding against DXR culling; (2) forgetting to fold `> 8191` leaves into `<= 8191` clusters when calling `qrUploadClusterSkyVisibility` (`Q2_MAX_CLUSTERS = 8192`) or `qrGenerateLocalLightVolumes`; (3) passing `cluster = 0` on volumetric smoke puffs on clusterless engines (`CmSmokeLight.comp.hlsl` gates direct sun on `(puff.cluster != 0u) && q2ClusterSeesSky(puff.cluster)`); and (4) dropping `SURF_SKY` brushes flagged `SURF_NODRAW`. *(Note: legacy CPU PVS `visData`/`visOffsets` cluster light lists were removed — GPU `LightGrid` requires no PVS.)*
- **Fix:** Reverse CW winding consistently across BSP faces and models; fold `> 8191` leaves into `<= 8191` spatial clusters for `skyVis` & `qrGenerateLocalLightVolumes` (or omit `qrUploadClusterSkyVisibility` so all clusters default sky-visible `0xFF`); pass `cluster = QR_CLUSTER_NONE` (`~0u`) on unclustered volumetric smoke puffs; bleed opaque neighbor RGB into alpha-0 index-255 cutouts; and always emit `SURF_SKY` geometry with `QR_GEOMETRY_VISIBILITY_TYPE_SKY` even when `SURF_NODRAW` is set.

### Pitfall 21: Sending Sprites/Explosions to `qrUploadGeometry`, Particle Blend Misconceptions, & Faceted Models
- **Symptom:** Sprites render as shadow-casting cards, explosions/beams look like refractive glass blocks, cutouts clip differently than expected, or characters/weapons show flat crystalline facets.
- **Root Cause:** `qrUploadGeometry` has no alpha blending (`RtAlphaTest.rahit.hlsl` uses `(r+g+b)/3 * a + a < 0.5`), `QrParticleUploadInfo` has no custom blend-factor fields (fixed `SRC_ALPHA / ONE_MINUS_SRC_ALPHA`), and `EXACT_NORMALS_BIT` / `GENERATE_NORMALS_BIT` overwrite smooth vertex normals with flat per-triangle cross products.
- **Fix:** Upload sprites, beams, translucent FX, decals, and additive shells via `qrUploadRasterizedGeometry` (point particles via `qrUploadParticles` accepting fixed alpha blending), and pass `flags = 0` with smooth unit normals in `QrVertex::normal` on dynamic models and curved/mesh BSP surfaces.

### Pitfall 22: Black Decals, Fake Blob Shadows, Diagonal Decal Slicing, Energy Rings, Explosion Holes, & `cameraNear` Bleed
- **Symptom:** Bullet marks render pitch black, fake circular shadows hover over RT shadows, decals slice diagonally across edges or flip at screen edges, `plasma_mrk` shows a black ring, fireballs have a black hole in the center, or decals Z-bleed across walls.
- **Root Cause:** Exposure-scaling darken decals, forgetting to filter engine blob shadows (`markShadow`/`projectionShadow`), projecting decals with 4-corner raycasts or orienting offsets along `viewaxis[0]`, using `SRC_ALPHA / ONE_MINUS_SRC_ALPHA` on energy glow decals, submitting decals *after* explosions, and setting `cameraNear = 0.1u`.
- **Fix:** Drop fake engine blob shadows; project decals via Sutherland–Hodgman convex prism clipping against CPU world triangles (respecting `noMarks`, including `cutoutFrameUnderlay`); orient `+0.25u` offset toward `centroid - vieworg`; upload untouched raw darken textures (`ZERO / ONE_MINUS_SRC_COLOR`), use `SRC_ALPHA / ONE` for energy marks, submit decals **before** explosions/smoke, and clamp `cameraNear` to `1.0–3.0` Quake units (`0.025–0.075 m`).

### Pitfall 23: Black Boxes Around 32-Bit Additive Sprites, Missing `0`-RGB Projectiles, & Mirrored Billboards
- **Symptom:** Fireballs, flames, or HUD/world sprites carry solid black square corners, plasma bolts vanish mid-air, or floating sprites (`"1"` score plums, asymmetric FX) are horizontally flipped.
- **Root Cause:** 32-bit effect TGAs with `alpha == 255` everywhere get classified as alpha-blended instead of additive; `rgbGen identity` sprites pass `(0, 0, 0, 0)` `shaderRGBA`; and Quake's `viewaxis[1]` points **camera-left**, not right.
- **Fix:** Inspect actual texel alpha (`any(alpha < 250)`) before picking alpha vs additive blend, strip `"gfx/colors/black"` frames, coerce zeroed `rgbGen identity` entity color to `255`, and map `+left` (`viewaxis[1]`) to `u = 0` and `-left` to `u = 1` with CCW winding (`{0, 1, 2, 0, 2, 3}`).

### Pitfall 24: Over-Burned Explosions, sRGB-Crushed Shells, Double Spheres, Pitch-Black Smoke, & `SMOKE`/`PARTICLE`/`DEPTH_ONLY` Conflict
- **Symptom:** Explosions clip harshly, glowing pickup spheres turn invisible or double-bright, smoke puffs render pitch black or trigger RGB debug colors, or `qrUploadRasterizedGeometry` throws `QR_WRONG_ARGUMENT` on smoke.
- **Root Cause:** Scaling 8-bit sRGB textures on CPU crushes linear brightness (`0.1^2.2 ≈ 0.0063`); `CleanAdditiveBlackBackground` eats soft `tcGen environment` gradients; `RhiRasterOverlayPass` disables hardware culling; zeroed `smokeLook` makes lit particles pitch black while `smokeLook.x > 0.5` activates debug RGB; and `QR_RASTERIZED_GEOMETRY_STATE_SMOKE`, `PARTICLE*`, and `DEPTH_ONLY` have strict mutual-exclusion validation rules in `Source/VulkanDevice.cpp`.
- **Fix:** Tune overlay brightness in linear `info.color`, evaluate `deformVertexes wave` in local space, guard `CleanAdditiveBlackBackground` with `!environmentMap`, CPU-cull backfaces on closed 3D overlays, never mix `SMOKE`, `PARTICLE*`, and `DEPTH_ONLY`, populate non-zero `smokeLook` (with `debugFlag = 0`, and `cluster = QR_CLUSTER_NONE` `~0u` matching HLSL `QR_PARTICLE_CLUSTER_SELF_LIT` for self-lit embers / volumetric smoke on clusterless hosts), choose `qrSetSmokeRenderMode` (`VOLUMETRIC` default vs `LEGACY`), and use `PARTICLE_SPRITE` + `qrSetParticleProxyGate` + `glassParticles` for particles behind glass.

### Pitfall 25: Windowing / OpenGL Collisions, Wayland Failures, X11 Macro Pollution, & `IMMEDIATE` Black Screens
- **Symptom:** `qrCreateInstance` fails on swapchain creation, Linux Wayland fails to obtain an Xlib display/window, C++ headers explode with cryptic syntax errors on `None`/`Status`/`Bool`, or `qrStartFrame` spams `QR_FEATURE_UNAVAILABLE` with a black screen.
- **Root Cause:** Creating an OpenGL context (`SDL_WINDOW_OPENGL` / `REF_GL`) on the Vulkan window; running native Wayland when the SDK supports only Win32/Xlib; leaking `<X11/Xlib.h>` macros into C++ headers; and requesting `QR_PRESENT_MODE_IMMEDIATE` on drivers that only expose `FIFO`/`MAILBOX`.
- **Fix:** Create a non-GL/Vulkan window (`SDL_WINDOW_VULKAN` or software window mode), force `SDL_VIDEODRIVER=x11` under Wayland (including in `buildPlayLevelCommand`), isolate X11 headers in one TU with immediate `#undef None Bool True False Status Success Always Convex Complex TileShape`, and fall back to `QR_PRESENT_MODE_VSYNC` + `maxFrameLatency = 1` on `QR_FEATURE_UNAVAILABLE`.

### Pitfall 26: Zero-Initialized `QrDrawFrameInfo` Parameter Traps, `EditorFrameParams` Copy Dangling Pointers, & `uniqueID` Collisions
- **Symptom:** SDR tonemapping surprises (`22x` light gain when `pTonemappingParams == nullptr`) or disables completely (`0` when zero-initialized), legacy bloom blows out the frame (`pBloomParams == nullptr`), zeroed `pIlluminationParams` turns GI/denoiser OFF (`cellWorldSize = 2.5e-5 m`), normal maps and all lightstyles go dead (zeroed `pTexturesParams`), post-effects crash after copying `EditorFrameParams`, or dynamic entities silently disappear.
- **Root Cause:** Passing `nullptr` vs a zero-initialized struct hits completely different fallbacks (`pTonemappingParams == nullptr` selects `QR_TONEMAP_MODE_SDR` `5`; `pIlluminationParams == nullptr` selects Wave 3 defaults ON with `cellWorldSize = 2.0f`; non-null zeroed structs disable tonemap/GI/denoiser/normal maps/lightstyles); `EditorFrameParams::postEffects` holds internal pointers into the struct itself; and duplicate dynamic `uniqueID`s are silently dropped while duplicate static `uniqueID`s throw `QR_WRONG_ARGUMENT`.
- **Fix:** Populate explicit `pTonemappingParams` (`SDR` `5` or `AgX` `4`, `whitePoint = 20.0`, `tonemapPower = 1.0`, `chromaPreservation = 0.8`), explicit `pBloomParams` (`bloomIntensity = 0`) + `postEffectParams.pBloom`, non-zero `pTexturesParams` (all 64 `lightStyleScales = 1.0f`), and either `pIlluminationParams == nullptr` or `idTech8Configured = QR_TRUE` with complete explicit fields (`cellWorldSize = 2.0f`, `denoiserEnabled = QR_TRUE`, `giBounceRays = 1.0f`); never copy `EditorFrameParams`; and allocate host dynamic IDs in `>= 0x4000000000000000ull`.

### Pitfall 27: Async Readback Exit Use-After-Free, `QR_READBACK_BUSY`, & Spin-Loop Deadlocks
- **Symptom:** Taking a screenshot freezes the game forever, fails with `QR_READBACK_BUSY`, or exiting after capturing a frame crashes inside the Vulkan driver / ASan reports heap-use-after-free.
- **Root Cause:** Polling `qrGetFrameReadbackStatus` in a tight loop without submitting frames starves GPU execution (deadlock), queuing another request before completion returns `QR_READBACK_BUSY`, and freeing `readbackBuffer` before `qrDestroyInstance` leaves an active GPU DMA pointing at freed memory.
- **Fix:** Pump frames (`qrStartFrame`/`qrDrawFrame`) while polling readback status, gate requests behind a keep-alive counter, keep `readbackBuffer` alive until after `qrDestroyInstance`, handle resize resets + top-down Y-flip (`RGBA8`/`BGRA8`, auto-tonemapped on HDR swapchains too), and sanitize screenshot filenames against `/`, `\`, `..`, `:`.

### Pitfall 28: Missing Back Faces on `cull none` Surfaces, `is_light` / YAML Resurrection, & `light_focus > 90°`
- **Symptom:** Thin banners/grates vanish from one side; clearing a single-stage `q3map_surfacelight` lamp still leaves it glowing or resurrects keys after Save; dark rooms look excessively noisy; or setting `light_focus > 90°` suddenly turns off cone focusing.
- **Root Cause:** Ray-traced backface culling drops single-sided `cull none` meshes; missing `defaultEmissiveTexture = def.map` prevents `texture_emissive: NONE` from suppressing base glow; forgetting to register a managed YAML key in `IsEmittedMaterialKey` lets `WriteMerged` resurrect old lines; and `EditorDtalPipeline.cpp` treats `light_focus` as a half-angle (`<= 90°`).
- **Fix:** Duplicate `twoSided` traced geometry with inverted normals/indices; populate `defaultEmissiveTexture` on single-stage surface lights; register every managed material key in `IsEmittedMaterialKey` (`kOwnedMaterialKeys[]`); use `is_light` + `rt_filmgrain 0` in dark rooms and skip host procedural RME (`skipProceduralRme`) when `hasAuthoredOverride` is set; and author `light_focus` within `0..90°`.

### Pitfall 29: Archived Config Shadowing, Inverted 2D `SWAPCHAIN`, & Ignored `texCoordOffset`
- **Symptom:** Updated RT code defaults or editor-authored `config.cfg` values silently revert on map load; 2D HUD draws upside-down or throws `QR_WRONG_ARGUMENT`; or scrolling `tcMod` world overlays stay static.
- **Root Cause:** `CVAR_ARCHIVE` files (`q3config.cfg`) overwrite authored settings; `SWAPCHAIN` uses Vulkan Y-down NDC and forbids depth flags; and `RasterizedDataCollector.cpp` ignores `texCoordOffset` unless `QR_RASTERIZED_GEOMETRY_STATE_TEXCOORD_TRANSFORM` (`256`) is set.
- **Fix:** Load authored configs first, clear RT cvar `modified` flags, apply cvars per frame with `onlyModified = true` (and test with `+set sv_pure 0 +set fs_homepath <build> +set com_maxfpsUnfocused 0`); build Vulkan Y-down 2D projection (`proj[5] = +2/H, proj[13] = -1`) without depth state on `SWAPCHAIN`; and set `TEXCOORD_TRANSFORM` whenever `texCoordOffset` is non-zero.

### Pitfall 30: Broken Shader Rebuilds, HLSL Row-Major Matrix Reads, & Storage-Image `VK_ERROR_DEVICE_LOST`
- **Symptom:** `GenerateShaders.py` fails from repo root, compiled shaders rotate normals/cameras wrong, deployed `editor/shaders/*.spv` stays stale, or storage images trigger `VUID-09600`/`00344` and `VK_ERROR_DEVICE_LOST`.
- **Root Cause:** `GenerateShaders.py` uses relative paths assuming CWD is `Source/Shaders/`; HLSL `m[i]` reads a row whereas GLSL `m[i]` reads a column; Windows SDK `dxc.exe` lacks SPIR-V support; and wrapping `VK_IMAGE_LAYOUT_GENERAL` images via `wrapEngineTexture` instead of `wrapEngineStorageImage` violates Vulkan image layout rules.
- **Fix:** Run `CheckMatrixReads.py` and `GenerateShaders.py -rebuild` strictly from inside `Source/Shaders/`, use `getColumn(m, i)` / `transpose(m)[i]` in HLSL, use Vulkan SDK `dxc` (`QR_DXC`), update `Source/Shaders/Reflection/` via `CheckShaderProperties.py --record --force` on interface edits, verify byte-for-byte parity of `editor/shaders/*.spv`, wrap storage images with `rhi::wrapEngineStorageImage`, and test with `VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation` (`0` VUIDs).

### Pitfall 31: Pale-Pink Red Lights, Washed-Out Indirect GI Chroma, & Over-Driven Screen Emission
- **Symptom:** Saturated colored lights (especially red lamps and lava/neon bounces) desaturate into **pale pink / whitish bounce light**, bright close lamps lose saturation against ambient light, emissive textures blow out into flat white slabs with pale halos, OR tonemapping shifts deep red highlights toward pink/white.
- **Root Cause:** Four coupled lighting/denoiser/tonemap issues:
  1. **YCoCg SH `L00` chroma double-scaling (legacy `!finalGatherEnabled` GI):** `Source/Shaders/Q2Asvgf.hlsli` (`q2IrradianceToSH`) computed `Co, Cg` from the `L00` SH coefficients (which already include the `0.282095` SH basis factor), while `q2SHToIrradiance` expected radiance-scaled `CoCg` and multiplied `chromaScale` by `0.282095` again — attenuating chrominance ~3.54× while keeping full luma `Y`.
  2. **Over-multiplied screen emission:** `CmPrepareHdr.comp.hlsl` multiplies screen emission (`albedo * rmeEmissionToScreenEmission(emission)`) by `emissionMaxScreenColor`; legacy values such as `320` drove dim emissives far past `1.0` and clipped channels flat.
  3. **Indirect solid-angle clamp leaking into direct NEE:** Applying the indirect firefly sphere solid-angle cap (`Q2_INDIR_MAX_SPHERE_SOLID_ANGLE = 0.02` in `RtQ2Indirect.rgen.hlsl`) to direct lighting (`RestirSampling.hlsli`) attenuated nearby spherical lamps by up to ~26× vs `2 * pi`.
  4. **Per-channel highlight shift without chromaticity preservation:** Pure per-channel filmic/AgX curves compress dominant channels (such as strong red) faster than G/B unless HDR hue/chroma ratios are preserved (`chromaPreservation`).
- **Fix:**
  - Keep `Q2_LF_CHROMA_TO_RADIANCE (1.0 / 0.282095)` in `Source/Shaders/HLSL/CmQ2Adapter.comp.hlsl` and keep `LIGHT_CHROMA_BOOST = 1.0` in `Source/Shaders/RaygenCommon.hlsli` instead of masking broken SH chroma with saturation hacks.
  - Keep `pTexturesParams->emissionMaxScreenColor` calibrated cleanly (`4.0f` editor/host default via `rt_emis_maxscrcolor`, `1.5f` SDK fallback, clamped in SDR mode to `1.30f`), and author emissive masks with zero background (clean stencils).
  - Keep `Q2_DIRECT_MAX_SPHERE_SOLID_ANGLE (2.0 * M_PI)` on `RestirSampling.hlsli` and reserve the `0.02` solid-angle clamp strictly for legacy indirect bounces (`RtQ2Indirect.rgen.hlsl`).
  - Pass non-zero `pTonemappingParams->chromaPreservation` (`0.8f` default in `Include/qray/effects_policy.h`, evaluated in `CmPrepareFinal.comp.hlsl`) so highlights retain physical HDR chroma.
  - **Rough-dielectric specular bleaching invariant:** Keep `q2GetCompositeSpecularColor(albedo, metallic, roughness)` in `BRDF.hlsli` (`dielectricFade = 1.0 - smoothstep(0.50, 0.85, roughness)`), roughness-damped grazing Fresnel inside `evalBRDFSmithGGX`, and metallic-gated `roughSpecFallback = lerp(indirect, diffuse + indirect, saturate(metallic))` in `CmQ2Atrous.comp.hlsl` so rough metals keep direct light while matte non-metallic walls never receive a flat `+0.04` white veil or grazing plastic glare.

### Pitfall 32: Black LF Ghosting Around Weapons/Screen Borders, Depth-Gradient Metrology (`fwidth_depth`), & Grazing-Angle Anti-Ghosting
- **Symptom:** Moving the camera across dark/indirectly-lit corners leaves **dark ghosting trails** along screen borders and around the first-person weapon silhouette, walls under grazing angles smear into dark bands, or newly disoccluded regions flash/smear for several frames.
- **Root Cause:** Distance-dependent clip-space depth gradients failed to isolate foreground weapons from background walls; lagging temporal history or strict depth checks dropped history at grazing angles or newly disoccluded weapon/screen borders; and on the legacy `!finalGatherEnabled` path, unvalidated LF deflicker / out-of-bounds loads admitted black borders and `NaN`s.
- **Fix:**
  - Keep `pIlluminationParams->q2DepthGradMode = 1u` (`rt_q2_depthgrad 1`, SDK fallback `1`): `HitInfo.hlsli` + `RaygenPrimary.hlsli` write `depthGrad = 1.0 / max(Q2_DEPTH_GRAD_MIN_STEP, gradDepth.z)` (`Q2_DEPTH_GRAD_MIN_STEP = 0.0025` m in `Q2Asvgf.hlsli`), keeping `dist_z` pixel-normalized across temporal, A-trous, Final Gather, and upsampling passes.
  - Keep Wave 3 `finalGatherEnabled = 1` + Streamlined Compose (`fltEnable[1] = 1.0f`) active: `CmQ2Temporal.comp.hlsl` performs 5×5 CLT variance antilag (`Q2_FLT_ANTILAG_LF = 0.85`, `Q2_FLT_ANTILAG_HF = 1.0`), grazing tangent-plane validation (`diff_plane_dist < (isMovingPrimary ? 0.08 : 0.035)` with `grazing_depth_tol` `0.10..0.35`), and 5×5 spatial moment fallback (`out_moments_histlen_hf.b < 4.0`). On the legacy `!finalGatherEnabled` path, `CmQ2AtrousLF.comp.hlsl` preserves `Q2_FLT_ATROUS_DEFLICKER_LF = 2.0` with `[field_left, field_right)` bounds checks before `texelFetch`.

### Pitfall 33: Invisible, Inside-Out, or Unlit Dynamic Movers (Doors, Lifts, Platforms, & Inline Brush Submodels `*1..*N`)
- **Symptom:** Doors, elevators, platforms (`func_plat`), trains, buttons, or rotating/bobbing map movers vanish completely in ray tracing (players collide with air, shoot through thin walls, or fall through invisible lifts), appear hollow/inside-out from outside, lose lighting (`cluster == 0` pitch-black silhouettes), OR dynamic entities/props silently stop appearing late in complex frames.
- **Root Cause:** Six distinct host/SDK pitfalls hide dynamic entities or inline BSP movers:
  1. **Unparsed `*1..*N` inline BSP submodels falling through to the external model loader:** Setting `includeInlineSubmodels = false` on `EditorSceneRuntime` excludes doors/lifts from static world geometry so gameplay can move them, yet client game initialization (`CG_Init` / `CL_PrepRefresh`) calls `RegisterModel("*1")` and `ModelBounds(h, mins, maxs)` synchronously immediately after `LoadWorld` — *before* `StartFrame()`. Without synchronous `LUMP_MODELS[1..N]` parsing in `LoadWorld`, `RegisterModel("*1")` tries to load `.md3`/`.md2`/`.mdl`, fails silently, and leaves every brush mover invisible (while stale inline submodel caches also break map transitions).
  2. **Alias winding flip / missing back faces on BSP movers:** Applying the external alias-model (`.md3`/`.md2`) index swap to `isBspSubmodel` faces reverses outward-facing BSP triangles so they vanish under `rayCullBackFacingTriangles = QR_TRUE`, and omitting duplicated back-face triangles (`i0, i2, i1`, negated normals) hides `twoSided` (`cull none`) platform grates from behind.
  3. **Zero-initialized `QrGeometryUploadInfo::transform`:** Leaving `transform` zero-initialized when uploading world-space dynamic vertices multiplies every triangle to `(0, 0, 0)` (degenerate invisible triangles).
  4. **PVS `cluster == 0` at brush `entity.origin`:** Moving brush submodels commonly have `entity.origin == (0, 0, 0)` (in outside solid void) or shift vertices in world coordinates; probing `ClusterIndexForPoint(entity.origin)` puts vertices in solid cluster `0` and leaves doors/lifts unlit.
  5. **Hardcoded pass-through / alias shortcuts / culled `visibilityType`:** Hardcoding `QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE` drops `ALPHA_TESTED` platform grates, routing `isBspSubmodel` through alias raster-env shortcuts breaks chrome/decal doors (`metallicEnvBase`), and assigning a `visibilityType` missing from `drawInfo.rayCullMaskWorld` hides the dynamic mesh completely.
  6. **Silently hitting `MAX_BOTTOM_LEVEL_GEOMETRIES_COUNT` (`4096`) or duplicate dynamic `uniqueID`s:** `Source/VertexCollector.cpp` enforces `MAX_BOTTOM_LEVEL_GEOMETRIES_COUNT = 4096` (packed into 12 bits of `(primitiveIndex << 12) | geometryIndex` in `Source/Generated/ShaderCommonC.h`) — Debug builds assert and Release builds **silently return `UINT32_MAX` and drop the dynamic mesh**! Likewise, reusing a dynamic `uniqueID` in one frame silently drops the duplicate (`Source/VulkanDevice.cpp`).
- **Fix:**
  - Parse `LUMP_MODELS[1..N]` synchronously inside `LoadWorld` (tessellating patches cleanly and invalidating stale inline submodels on map transitions while reusing handle slots and keeping `numSurfaces == 0` trigger/origin submodels `valid = true` with intact `mins`/`maxs`).
  - Group each submodel's drawable faces by shader/material into batched surfaces (instead of one upload call per raw brush face) to stay well below `MAX_BOTTOM_LEVEL_GEOMETRIES_COUNT = 4096`, and allocate strictly unique per-frame dynamic `uniqueID`s (`>= 0x4000000000000000ull`).
  - Explicitly initialize `QrGeometryUploadInfo::transform` to the **3×4 identity matrix** whenever vertices are uploaded in world space.
  - Keep `isBspSubmodel` distinct so BSP movers skip alias winding flips and alias raster-env shortcuts (`!asset.isBspSubmodel`), duplicate `twoSided` back faces, set `QR_GEOMETRY_UPLOAD_RECEIVE_DECALS_BIT` if decals apply, and retain full shader classification (`ALPHA_TESTED`, `cutoutFrameUnderlay`, `metallicEnvBase`, additive `.glow` stages).
  - For each world-space BSP submodel vertex, compute cluster indices per vertex at `pos + normal * 2.0u`, falling back to `pos`, then world-space surface centroid, then `entityCluster`, and verify `visibilityType` is included in `drawInfo.rayCullMaskWorld`.

### Pitfall 34: Benchmarking Performance in `quakerayeditor`
- **Symptom:** Frame-time measurements or ray/pass regression comparisons made inside `quakerayeditor` miss CPU/GPU bottlenecks or contradict live game performance.
- **Root Cause:** `quakerayeditor` is an authoring viewport tool, not a performance benchmark harness (it does not surface full runtime pass/ray budgets cleanly and is often compiled in `Debug` or with ASan/validation layers enabled).
- **Fix:** Always run performance and end-to-end rendering benchmarks in a real host engine **Release** build (sanitizers off, validation layers off, uncapped presentation such as `QR_PRESENT_MODE_IMMEDIATE` / `MAILBOX` or `vid_vsync 3`), using `qrGetFrameStatsEx` and `qrGetIdTech8GpuTimings` / `qrGetComposePostGpuTimings`.

### Pitfall 35: Particles, Volumetric Smoke, & Screen-Space FX Bleeding Through Sky Brushes (`g_occluderDepth` vs `framebufDepthNdc` / `framebufDepthWorld`)
- **Symptom:** GPU particles (`RhiGpuParticlePass`), legacy particles (`qrUploadParticles`), volumetric smoke froxels (`RhiLightShaftVolumePass` / `RhiRtGodRaysPass`), or screen-space heat/underwater distortions (`RhiDistortionPass`) bleed through sky brushes (`QR_GEOMETRY_VISIBILITY_TYPE_SKY`) — especially when the camera flies out into the sky / outside PVS, or inside `quakerayeditor` where the host does not upload mirror `QR_RASTERIZED_GEOMETRY_STATE_DEPTH_ONLY` quads.
- **Root Cause:** Ray tracing intentionally writes `framebufDepthNdc = 1.0` and `framebufDepthWorld = rayLength * 2.0` on sky-brush hits (`q2ClassifyPayloadHit == 2u`) because FSR 3.1 / DLSS / TAAU, denoisers, `CmGodRays`, fog, motion blur, and `CheckDepthIsSkyNdc` rely on sky pixels reading far-plane infinity. Any downstream pass that checks only `framebufDepthNdc` or `framebufDepthWorld` treats sky-brush walls identically to open void sky, so effects located on the far side of a sky brush pass the depth test, march into hidden froxels, or distort across the sky. Meanwhile, host-submitted `DEPTH_ONLY` polygons only cover draws inside the host's own upload loop and get culled when flying outside the map.
- **Fix / Invariants for Future Passes & Agents:**
  - **Never alter sky invariants in `framebufDepthNdc` or `framebufDepthWorld`:** Sky hits in RT must keep writing `framebufDepthNdc = 1.0` and `framebufDepthWorld = rayLength * 2.0` (`CmGodRays.comp.hlsl` and `sunGodRaysActive` in `CmGodRaysFilter.comp.hlsl` also intentionally rely on far-plane sky depth).
  - **Use `RhiRtPrimaryPass::GetOccluderDepthTexture(frameIndex)` (`g_occluderDepth` / `occluderDepthTex`, `R32_FLOAT`):** `RtRaygenPrimary` and `RtQ2ReflectRefract` populate this separate channel at **regular full-res pixel coordinates** (never checkerboard!) with the exact TLAS hit distance on `q2ClassifyPayloadHit == 2u` sky-brush hits, solid hit distance on opaque hits, and `rayLength * 2.0` only on true open-void TLAS misses. Note `Probes/RaygenPrimary.probe.rgen.hlsl` stays untouched via `#ifndef RAYGEN_PRIMARY_ENTRY_ATTR`.
  - **Rasterized FX (`RhiGpuParticlePass`, `qrUploadParticles`, `RsSmoke`, `RsWorld`, decals, sprites):** Always render rasterized effects inside `RhiRasterOverlayPass` sharing its `D32` depth attachment. `RsDepthCopying.frag.hlsl` automatically reconstructs `SV_Depth` from `occluderDepthTex` whenever `framebufDepthNdc >= 0.999999` and `0 < occDist < globalUniform.rayLength`, leaving open-void sky at `1.0` and honoring optional host `DEPTH_ONLY` uploads via `LessOrEqual` depth writes (`emisBlendTarget.colorWriteMask = 0` when `depthOnly == true`).
  - **Compute / volumetric / post-FX passes (`CmLightShaftDepthBounds`, `CmLightShaftAccum`, `CmLightShaftBlur`, `CmGodRaysFilter`, `CmDistortionAccum`, `CmDistortionApply`, or any new pass):** Bind `occluderDepthTex` with a `1×1` zero-initialized `R32_FLOAT` fallback (`NonPixelShaderResource`) guarded by `occW == uint(renderSize.x) && occH == uint(renderSize.y)`. Whenever `framebufDepthWorld` reads as sky, substitute valid `occDist` (`0 < occDist < globalUniform.rayLength`) for depth bounds, froxel slice clamping, bilateral depth weights, and distortion occlusion — while preserving original `isSky` / `!isWeapon` flags where sky-specific screening matters (such as weapon isolation in `CmDistortionApply`).
  - **Through-glass / water ray-traced FX (`RtQ2ReflectRefract`):** Any new translucent or particle-proxy march in `RaygenPrimary.hlsli` must clamp segment distance to `skySegDist = q2ComputePayloadHitDistance(currentPayload, rayOrigin)` on `q2ClassifyPayloadHit == 2u` instead of marching out to `rayLength * 2.0`, and update `g_occluderDepth` for refracted pixels.
  - **Regression verification:** Keep `qray_sky_occluder_gpu` (`Tests/SkyOccluderGpu.cpp`) passing with `0` Vulkan validation errors.

### Pitfall 36: AMD FSR 4 / Frame Generation 4 — Runtime Loader, No-Fallback Availability, Strict VSync Pacing, Context Recreation, UNORM/sRGB Swapchain, & Compositor Unredirect
- **Symptoms:**
  1. Selecting ML upscaling or Frame Generation on native Linux or without signed DLLs silently runs analytical FSR 3 or looks broken/ambiguous in UI.
  2. Switching between FSR 4 ML and FSR 3.1 analytical corrupts output or crashes when reusing an incompatible upscaler context.
  3. Enabling Frame Generation produces 1-frame dark/bright alternating flicker, clipped/double-gamma SDR HUD colors, RADV shader/pipeline failures, or `getLastPresentCount` FPS stays at base rate instead of 2× presented rate.
  4. Frame counter shows 2× FPS while motion still looks like 1× base FPS, or swapchain stalls/tears without VSync.
  5. After `git submodule update`, Windows/Linux builds launch to a frozen black screen throwing `RHI: the frame skeleton is unavailable`.
- **Root Causes & Non-Negotiable Fixes:**
  1. **Runtime-loaded FFX 2.4 with explicit no-fallback availability:** `QuakeRaySDK` compiles against `Source/FidelityFX_SDK_2.4` headers only and loads DLLs/SOs dynamically via `FfxApiLoader` (on Linux, supporting dual-provider loading of `libamd_fidelityfx_loader_vk.so` / `libamd_fidelityfx_upscaler_vk.so` / `amd_fidelityfx_upscaler_vk.so` alongside `libamd_fidelityfx_vk.so` fallback, each provider bound by `FfxApiFunctions *`). Neither `QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR4` nor `QR_FRAME_GENERATION_MODE_FSR4` silently falls back to analytical 3.x; hosts must query `qrIsRenderUpscaleTechniqueAvailable` dynamically on both Windows and Linux (no `#ifndef _WIN32` upscaler stub; show `"Not available"` when no ML provider is loaded) while keeping `QR_FRAME_GENERATION_MODE_FSR4` disabled on native Linux (`"Not supported on Linux"`). Ship optional signed Windows DLLs in `ffx/` (or beside the executable) using `tools/package_fsr_addon.py`, keeping the source-built `FidelityFX_SDK_1.1.4` provider as the baseline.
  2. **Recreate contexts on ML <-> analytical switches:** Always destroy and recreate FFX upscaler / FG contexts when switching between ML (FSR 4 / FG 4) and analytical (FSR 3 / FG 3) providers or changing swapchain formats/resizes (`FfxProviderSelection.h`, `FrameGeneration.cpp`).
  3. **Strict VSync enforcement, pacing, & presented FPS telemetry:** FidelityFX Frame Generation requires FIFO VSync for clean optical-flow pacing. `ResolveEffectivePresentMode` in `SwapchainPolicy.h` forces `QR_PRESENT_MODE_VSYNC` while FG is active (and restores the caller's requested present mode once FG turns off); hosts must lock VSync changes in UI/console while FG is active (`RT_CanChangeVsyncMode`). Disable `present_wait2` on the FG proxy swapchain (`WantsPresentWait2`), call `rhiFrameContext->WaitForSlot(frameIndex, cpuProfiler)` after `FinishFrameGenerationAfterPresent()` when `maxFrameLatency == 1`, poll `fgFunctions.getLastPresentCount` via `PresentFpsTracker` for `QrFrameGenerationStatus::presentedFpsX10`, and on Linux X11 desktops (e.g. Cinnamon/Muffin) verify fullscreen unredirect is enabled (`unredirect-fullscreen-windows`) so compositor throttling does not mask generated frames.
  4. **UNORM/sRGB FG swapchain, HUD-less slots, & RADV ML features:** Keep the FG SDR swapchain `UNORM` with explicit linear-to-sRGB encoding in `RhiPresent.frag.hlsl` (`PRESENT_PARAMS_VERSIONS = 8` for 4 in-flight frames + swapchain), capture HUD-less buffers across 4 rotating slots, enable MLFI Vulkan device features (`MlDeviceFeatures.{h,cpp}`), and route both `FSR.cpp` and `FrameGeneration.cpp` through `SelectFfxDeviceProcAddr(m_physDevice)` (`FfxSpirvLegalize.{h,cpp}`) for Mesa RADV SPIR-V compatibility (`FfxLoaderAndQueuesTests.cpp`, `SwapchainPolicyTests.cpp`).
  5. **Watch `NVRHI` submodule resets:** Running `git submodule update` resets `third_party/nvrhi` to upstream `c_MaxBindingLayouts = 8`, which silently compiles out primary RT passes via `if constexpr` (`RHI: the frame skeleton is unavailable` at runtime). Always re-apply `cmake/nvrhi-max-binding-layouts.patch` (`c_MaxBindingLayouts = 16`) before rebuilding.

### Pitfall 37: Volumetric Fog Wall Leaks, Discrete Froxel Dots, Unisolated Light Shafts, & Harsh DTAL Spotlight Corners
- **Symptom:**
  1. When **Volumetric Fog** is on near sunlit walls or brick archways/corners, bright sunlight glows through thin single-sided BSP walls onto the dark indoor side, discrete glowing dots/squares aligned with the froxel grid appear across darkened walls and arch silhouettes, and moving the camera briefly drags bright exterior history over newly exposed dark walls.
  2. Enabling global **Light Shafts** fills the entire map with dusty ambient fog even when **Level Fog** is turned off.
  3. Switching a rectangular or multi-polygon `DTAL` fixture to **Spotlight** leaves near straight borders crisp while only rounding distant edges, splits L-shaped/curved fixtures into conflicting independent cones, or leaves projector/shaft/style/heat-haze flags active after clearing **Cast Area Light**.
- **Root Cause:**
  1. `CmLightShaftDepthBounds` previously stored only `maxDepth` (`R32F`), so neither `CmLightShaftVolume` (temporal reprojection / wall-band clipping) nor `CmLightShaftAccum` (4-tap XY volume sampling) could isolate foreground walls from adjacent deep sunlit openings.
  2. When `sunEnabled == 2u` (`autoFroxelSun`) or on boundary-straddling slices (`sliceOcc < 0.999`), reading coarser `transparencyFroxels` failed to subtract direct sun, and dividing by small `validWeight` / `weightSum` (`1 / 0.01 = 100x`) boosted a single corner probe behind a wall to 100% outdoor brightness.
  3. On hollow Quake BSP maps (`WORLD_2` sky brushes with outside void), testing sun rays solely against `rayCullMaskWorld_Shadow` (which excludes `WORLD_2`) treated rays escaping into void behind a single-sided wall as unoccluded sky.
  4. Near-field `LightGrid` point/sphere lights lacked a soft-core regularizer (`1/d^2` spikes), `CmSmokeLight` fell back to unoccluded Chebyshev weights, and temporal history clamped boundary cells against a hardcoded `0.04` floor rather than scaling with `extinctionSigma`.
  5. `BuildLightShaftVolumeParams` injected non-zero `mediumSigma` when level fog was off, `CmLightShaftAccum` sampled `lightShaftVolume` with plain trilinear XY without `depthBounds` weights, and DTAL spotlights lacked soft planar/rounded-SDF edge falloff and compound emitter merging.
- **Fix:**
  - **Depth-bounds min/max & bilateral isolation:** Compute `RG32F` `(minDepth, maxDepth)` per froxel column (`CmLightShaftDepthBounds`, cleared/fallback `{0.0f, 1e6f}` in `RhiLightShaftVolumePass` / `RhiRtGodRaysPass`) and expose `GetDepthBoundsTexture()` to `CmLightShaftAccum` (binding 6 `lightShaftDepthBounds`, with binding 5 `occluderDepthTex`) for 4-tap depth-interval bilateral XY lookup across archways and silhouettes (`wDepth = 0` on wall/sky mismatch).
  - **Boundary-band wall clipping & decoupled direct sun:** In `CmLightShaftVolume`, trace `traceOpaqueWallDist` (`rayCullMaskWorld_Shadow & ~(GLASS | REFRACT)`) inside boundary bands (`d1Raw > colMinDepth - 0.05`) to early-out behind walls (`rayWallDist <= d0`) and scale partial slices by `sliceOcc`; decouple coarser `transparencyFroxels` whenever `sunEnabled != 0u` or `sliceOcc < 0.999`, skip `w <= 0.015` LightVolume taps, and clamp denominators to `max(weightSum, 0.25)` (`max(validWeight, 0.35)` in `TransparencyFroxels.hlsli`).
  - **Hollow BSP `WORLD_2` sky contract & temporal wall rejection:** When `q2VolumeSceneUsesSkyGeometry()` is true (`WORLD_2` in `rayCullMaskWorld` and absent from `rayCullMaskWorld_Shadow`), `froxelSunVisible` traces `rayCullMaskWorld & ~(GLASS | REFRACT)` and requires hitting `INSTANCE_CUSTOM_INDEX_FLAG_SKY`; `sampleVolumeHistory` runs 4-tap depth-aware rejection against `prevDepthBounds` (`validW >= 0.25`) with boundary luminance capped at `max(3 * lum(current), 0.02 * extinctionSigma)`.
  - **LightGrid near-field cap, isolated shafts, & DTAL spotlights:** Regularize near-field LightGrid solid angles by `dist2 / (dist2 + 0.25)` with a `16.0` contribution cap, use visibility-aware LightVolume sampling in `CmSmokeLight`, keep `mediumSigma = 0` unless level fog is explicitly enabled, merge compound contiguous DTAL surfaces by area-weighted normal in Spotlight mode with soft rounded border taper, and gate nested DTAL toggles on `Cast Area Light`.

### Pitfall 38: Non-Standalone Host CMake, Missing Shared `editor/*.cpp` Sources, & Companion Library Packaging
- **Symptom:** Embedding `QuakeRaySDK` fails at CMake configure because NVRHI/Vulkan wasn't found, linking `renderer_qray` fails on undefined `EditorDecorations`/`EditorParticles` or missing `stb_image.h`, configuring `QR_BUILD_EDITOR=ON` fails when `QR_BUILD_DISMEMBER=OFF`, `qray::audio` produces no HRTF, or ASan builds with JoltPhysics report allocator/false-positive crashes.
- **Root Cause:** `CMakeLists.txt` gates `find_package(Vulkan)` and `add_subdirectory(nvrhi)` behind `if(QR_RENDERER_STANDALONE)`; `EditorSceneRuntime.h` requires `EditorDecorations.cpp` and `EditorParticles.cpp` and `Assets.cpp` requires `Source/Stb`; `quakerayeditor` links `qray::dismember`; `qrAudioConfigureLocalHrtfPath()` only succeeds if called *before* `alcOpenDevice` with `Assets/audio/quakeray-neutral.mhr` staged under `<exe>/hrtf/`; and Jolt's custom allocator conflicts with ASan unless `DISABLE_CUSTOM_ALLOCATOR=ON` (`CMakeLists.txt` handles this when `QR_ENABLE_SANITIZERS=ON`).
- **Fix:** Always follow the updated Copy-Pasteable CMake Template in §1.1 (finding `Vulkan` + adding `nvrhi` *before* `QuakeRaySDK`, compiling all 12 UI-free `editor/*.cpp` files + `Source/Stb`, keeping `QR_BUILD_DISMEMBER=ON` with editor), stage `Assets/audio/quakeray-neutral.mhr` under `<exe>/hrtf/` and call `qrAudioConfigureLocalHrtfPath()` prior to `alcOpenDevice`, and pass `-DQR_JOLT_SOURCE_DIR=/path/to/JoltPhysics` when enabling physics.

### Pitfall 39: Unstable Per-Frame Light `uniqueID`s Thrashing Direct ReSTIR, `LightVolume` Dirty-AABBs, & Final Gather
- **Symptom:** Moving or flickering lights cause harsh direct-shadow noise, strobing bounce lighting, or tanking frame rates in indoor rooms.
- **Root Cause:** Generating fresh sequential `uniqueID`s on every frame for persistent/dynamic lights breaks `LightManager::FillMatchPrev` (`BINDING_LIGHT_SOURCES_INDEX_PREV_TO_CUR` temporal ReSTIR remapping) and fools `LightManager::UpdateDirtyLightAabbs` (`DirtyLightPolicy`) into seeing every light vanish and respawn every frame — continuously queuing 8-frame `DirtyLightAabb` invalidations on `LightVolume` and 2-frame clears on Final Gather!
- **Fix:** Keep every logical light's `uniqueID` strictly **stable across frames** while it moves, changes color/intensity/radius, or animates, and allocate disjoint IDs (`>= 0x4000000000000000ull`) only when a truly new distinct light spawns.

### Pitfall 40: Direct ReSTIR Masked Wall-DTAL Halos, Packed `ShLightEncoded` Local OBB (`__pad0` & Fractional `data_2[3]`), Sub-Linear `O(1)+O(log2 M)` Sampling, & Canonical Confidence Decoupling
- **Symptom:** Circular halo noise or `alpha^2` darkening around masked wall DTAL lamps under Direct ReSTIR; corner noise rising or FPS dropping linearly when increasing `rt_restir_candidates` (`1 -> 64`); or corrupted/zeroed DTAL weights after touching `ShLightEncoded`.
- **Root Causes & Non-Negotiable Invariants:**
  1. **16-byte `ShRestirReservoir` bit-packing:** `lightIndex` packs `(seed16 << 16) | lightId` (so masked DTAL reuse evaluates the exact surviving texel without `alpha^2` darkening); `sampleCount` keeps count in low 8 bits (`0xFF`, `<= Q2_RESTIR_MAX_SAMPLES = 128u`) and Pass-1 flags + ray-proven occluded-light hints in upper bits (including `Q2_RESTIR_FINAL_HAS_OCC_BIT` bit 31 in the final slot).
  2. **CPU-precomputed DTAL local OBB (`Source/LightManager.cpp`, `Q2LightLists.hlsli`):** `EncodeAsTexturedAreaLight` packs `fp16x2` `(midU, midV)` relative to `info.C` into `ShLightEncoded.__pad0` and 16-bit log2 `(halfU, halfV)` into the `< 0.5f` fractional part of `data_2[3]` (`float(numVerts) + float(packedExt16) / 131072.0f`) so `q2DecodeTexturedAreaLocalObb` skips the middle 64-byte `uvVerts` cache line and vertex loop. **Never** repurpose `ShLightEncoded.__pad0` on `LIGHT_TYPE_TEXTURED_AREA`, and always extract `numVerts` from `data_2[3]` with `(int)` / `floor()` / `lround()` (never `ceil()` or exact float equality).
  3. **Strict 1-ray `O(1) + O(log2 M)` canonical sampling (`RestirSampling.hlsli`):** Keep `q2RestirSampleCanonicalFiltered` free of depth/texture loads inside any `M`-loop — compact up to 8 front-facing cell lights from `Q2_RESTIR_TOP_SCAN_LIMIT = 14u`, split `M` in `O(1)` via `q2SampleBinomial64Dyadic8`, fold `Top-8` analytically in `O(1)`, bound suffix BRDF evaluations to `<= floor(log2 M)` via two-stage Talbot Chained RIS + direct 2-tier suffix indexing (0 binary searches), and trace strictly **1** canonical shadow ray in Pass 1 (multi-ray `TraceRay` causes severe continuation register spills in 4K).
  4. **Canonical Pairwise MIS confidence decoupling (`Q2_RESTIR_CANONICAL_CONFIDENCE = 4u`):** Always call `q2RestirSetConfidence(reservoir, Q2_RESTIR_CANONICAL_CONFIDENCE)` (CPU twin `qray::RestirSetConfidence`) at the end of `q2RestirSampleCanonicalFiltered` **before** the canonical visibility test — never pass raw `sampleCount = M` into temporal (`<= 16`) / spatial (`<= 4+4`) Pairwise MIS (which crushes history reuse and makes `M = 64` noisier than `M = 4`), and never vary canonical confidence based on visibility outcome (which biases Pairwise MIS). Keep `qray_restir_reservoir_tests` and `qray_idtech8_lighting_gpu` Scenarios `16` & `19` passing. Host engines require zero API changes (`rt_restir_candidates` scales sub-linearly in cost and monotonically in quality out of the box).

---

## Part 4 — Verification, Shader Builds, Validation, & Quality Gate Checklist

Always run these checks before opening or updating any `QuakeRaySDK` PR or host-engine integration PR:

### 1. Shader Rebuild Pipeline & Reflection Verification
Whenever any `.hlsl` / `.hlsli` file under `Source/Shaders/` changes, run strictly **from inside `Source/Shaders/`** (running from the repository root fails because `OUTPUT_FOLDER_PATH = "../../Build/"`; avoid spaces in paths; note `-gencomm` invokes bare `python`; on Windows set `QR_DXC` to **Vulkan SDK `dxc`**, not Windows SDK `dxc.exe` which lacks SPIR-V):

```bash
cd /path/to/QuakeRaySDK/Source/Shaders
python3 -B CheckMatrixReads.py
python3 -B GenerateShaders.py -rebuild
python3 -B CheckShaderProperties.py
```

- **HLSL matrix-read rule:** `floatRxC` mirrors GLSL `matCxR`, so `m[i]` reads a **row** in HLSL instead of a column — always spell single-index column reads as `getColumn(m, i)` or `transpose(m)[i]`.
- **Reflection recordings:** If you intentionally change shader descriptor bindings, push-constant layouts, or block offsets, refresh `Source/Shaders/Reflection/` with `python3 -B CheckShaderProperties.py --record --force` and commit the updated recordings.
- **Verify deployed `.spv` copies:** Confirm every copied `editor/shaders/*.spv` matches the rebuilt `Build/*.spv` byte-for-byte before testing.

### 2. QuakeRaySDK Unit Tests, Vulkan Validation, Sanitizers, & Quality Gate Caveats

```bash
# 1. Fast local check (builds renderer + audio + dismember + physics [if Jolt] + Python tool unittests)
#    CAVEAT: Set QR_CHECK_EDITOR=1 to include -DQR_BUILD_EDITOR=ON + qray_editor_multiselect_tests!
#    (Check_local.sh also builds an explicit CPU subset; CTest runs 52 tests total: 34 CPU, 18 GPU.)
QR_CHECK_EDITOR=1 bash tools/check_local.sh --asan --shaders

# 2. Full manual build WITH editor + audio + dismember + physics + AI worker + compile_commands.json
cmake -S /path/to/QuakeRaySDK -B build/local-quality -G Ninja \
    -DCMAKE_BUILD_TYPE=Debug -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
    -DQR_BUILD_TESTS=ON -DQR_BUILD_EDITOR=ON \
    -DQR_BUILD_AUDIO=ON -DQR_BUILD_DISMEMBER=ON -DQR_BUILD_PHYSICS=ON \
    -DQR_NVRHI_SOURCE_DIR=/path/to/nvrhi -DQR_JOLT_SOURCE_DIR=/path/to/JoltPhysics \
    -DQR_GGML_SOURCE_DIR=/path/to/ggml -DQR_FFX_VK_SO=/path/to/libamd_fidelityfx_vk.so \
    -DQR_DXC=/path/to/dxc
cmake --build build/local-quality --parallel

# 3. CPU/policy tests (-LE gpu mandatory under Clang ASan/LSan: system Vulkan loaders leak under LSan;
#    note qray_audio_tests uses ALTO-null loopback via ALSOFT_DRIVERS=null)
ctest --test-dir build/local-quality --output-on-failure -LE gpu
python3 -B -m unittest discover -s tools -p "test_*.py" -v

# 4. Standalone GPU suites (disable third-party implicit layers like Steam/MangoHud/OBS)
VK_LOADER_LAYERS_DISABLE=~implicit~ ctest --test-dir build/local-quality --output-on-failure -L gpu

# 5. Live Vulkan Validation check (require 0 VUID errors)
VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation VK_LOADER_LAYERS_DISABLE=~implicit~ \
    ./build/local-quality/editor/quakerayeditor --scene <map> --shaders <shaders>

# 6. Strict headers and diff-gated static analysis against origin/main
#    CAVEAT: check_quality.py silently skips dxc if dxc is not on PATH, even with --strict-tools --shaders!
which dxc && python3 -B tools/copyright_header.py --check --base origin/main
python3 -B tools/check_quality.py --strict-tools --shaders --base origin/main \
    --compile-commands build/local-quality/compile_commands.json
```

- **Important CI & PR merge-order caveats:**
  - `.github/workflows/quality-linux.yml` builds **all targets** (`audio`, `dismember`, `physics`, `editor`, `tests`) under ASan/UBSan + runs `python3 -B -m unittest discover -s tools -p "test_*.py" -v`. Locally, `tools/check_local.sh` omits `-DQR_BUILD_EDITOR=ON` unless `QR_CHECK_EDITOR=1` and skips 6 standalone CPU targets (`qray_ffx_loader_tests`, `qray_liquid_wave_tests`, `qray_sprite_effects_tests`, `qray_parallel_cmd_recorder_tests`, `qray_parallel_hardening_cpu_tests`, `qray_core_cleanroom_tests`). Always run step 2 + step 6 whenever editing `editor/*.cpp` or shader/host-contract tests.
  - Ensure Vulkan SDK `dxc` is on `PATH` (or pass `-DQR_DXC=...`) before relying on `--strict-tools --shaders`.
  - **Submodule merge order:** Always merge `QuakeRaySDK` PRs **first**, then update the host repository's submodule pointer to the merged `main` commit (GitHub squash-merge creates a new commit SHA and invalidates pre-merge branch SHAs).

### 3. Host Engine Build, Headless `QR_STATIC` Parity Harness, `qray_probe`, & UI VM Limits

```bash
# Build host renderer + quakerayeditor (+ quakeray_ai_worker) + adapter & parity tests
cmake --build /path/to/host-build --target renderer_qray quakerayeditor qray_editor_adapter_tests qray_authored_tests --parallel
ctest --test-dir /path/to/host-build --output-on-failure
```

- **Headless GPU-less parity harness (`QR_STATIC` + stubbed `qr*`):** Compile the 12 UI-free `editor/*.cpp` modules + your host `EditorFormatAdapter` into a standalone test binary with `-DQR_STATIC` linked against lightweight stub `qr*` C ABI functions. That lets CI run real-map parity checks without a GPU and verify 1-to-1 identity of `surfaces`, `worldClusters`, `emissiveLights` (DTAL), `overlaySurfaces`, `decorations`, `levelEffects`, `lights`, and `skybox` between editor and runtime instances.
- **In-game center-ray probe (`qray_probe`):** Implement a lightweight console diagnostic command casting a CPU ray along the camera center against `EditorSceneRuntime::scene.surfaces`, printing hit surface index, material/shader name, cluster ID, LightGrid/id Tech 8 telemetry (`qrGetLightGridStats`, `qrGetIdTech8GpuTimings`), and active emitter details — invaluable when diagnosing single-surface shading or missing lights in live maps.
- **Engine UI VM constraints:** Classic engine UI VMs (e.g. `q3lcc`) often require strict C89; renderer-selection cvars (`cl_renderer`) are latched and require `vid_restart`, while live `rt_*` cvars take effect immediately; and some host forks ship without UI VM source (expose settings through console cvars and `config.cfg`).
- **Deterministic test launch flags:** Run host benchmarks and automated map tests with `+set sv_pure 0 +set fs_homepath <build_dir> +set com_maxfpsUnfocused 0`.

### 4. Live Paired Smoke Test (`quakerayeditor` vs Runtime Game Executable)
Before declaring an adapter or pipeline integration finished:
1. Launch **both** `quakerayeditor --scene <map> --shaders <shaders>` and the runtime engine on the same real map under `VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation` (`0` VUID errors) and compare startup logs to verify **1-to-1 match** in static BLAS triangles/vertices, surfaces, DTAL area lights, material bakes, `force_rasterize` surfaces, `decorations`, `levelEffects`, `skyVis` clusters, and skybox faces (with the runtime only adding dynamic BLAS instances for moving submodels/entities).
2. Verify multi-stage animated surfaces (jump pads, teleporters, banners, grates, flames, chrome), closed curved `MST_PATCH` cylinders, double-sided (`cull none`) traced geometry, `mirror`/glass/water promotion, water optics & foam, SSS translucency, Relief POM (`texture_height` / `parallax_scale` + cavity AO/SSDO), non-destructive PBR master toggles (`emissive_enabled`, `gloss_enabled`, `sss_enabled`), and per-stage visibility toggles render cleanly with zero black/void cutouts.
3. Verify **id Tech 8 Wave 3 GPU lighting** (`LightGrid`, `Direct ReSTIR`, `LightVolume` cascades + local room AABBs, `RadianceCache`, `FinalGather`, `IndirectSpecular`, `SSDO`, `TransparencyFroxels`) runs cleanly with stable light `uniqueID`s across moving torches/projectiles, FSR 3.1/4 & FG presets scale crisply without "heat shimmer" walls or 6×3 banding, volumetric light shafts hold target 4K frame times without wall leaks, and maps load with 0 default map dlights while **Generate lights from map** -> **Apply** -> map reload persists generated `q3map_surfacelight` / `lights.rad` fixtures and entity lights cleanly.
4. Verify combat & runtime FX in-game: bullet/scorch/plasma decals blend cleanly without black rings or fake blob shadows, persistent surface stains & interactive liquid splashes/waves behave cleanly, GPU particle bursts & authored sprite-replacement level FX work, live rocket explosions and default volumetric/lit smoke trails render cleanly in front of wall scorches and behind sky brushes (`g_occluderDepth`), 32-bit additive sprites/projectiles show no black boxes and keep camera-left UVs un-mirrored, pickup spheres/deformed shells glow cleanly without sRGB crushing, `ScreenLiquids` droplets emerge cleanly on surfacing, dynamic character/weapon models shade smoothly (`flags = 0`) across frame 2+, and async readback screenshots succeed without deadlocking or UAF on exit.
5. Verify the **Models** tab shows assembled characters with `.skin` switching without corrupting live world bakes, **Play Level** launches cleanly (including under Wayland via `SDL_VIDEODRIVER=x11`, forwarding `modelsPath`) and restores `Tab` fly-mode after exiting back to the editor, `vid_restart` recovers cleanly, and the 3-tab `Generate with AI` flow (`Upscale`, `De-lighting`, `PBR Fusion`) never auto-starts, keeps `Apply All` (`_height.tga`, `_normals.tga`, `_gloss.tga`) synchronized 1:1, shows `quakeray_ai_worker` progress cleanly without exhausting VRAM/RAM, and preserves editor stability on `Cancel` or error.
