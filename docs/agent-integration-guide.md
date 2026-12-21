# QuakeRaySDK Integration Guide for Agents

> **See also:** [AGENTS.md](../AGENTS.md) | [docs/README.md](README.md) | [examples/README.md](examples/README.md) | [host-feature-matrix.md](host-feature-matrix.md) | [embedding.md](embedding.md) | [api.md](api.md) | [spatial-contract.md](spatial-contract.md) | [host-contract.md](host-contract.md) | [gpu-context.md](gpu-context.md)

This playbook is the master router and execution protocol for integrating or auditing `QuakeRaySDK` (`0.94.0`, `QR_API_VERSION 1.12.0000`) in any host engine (Quake / id Tech 1, Quake II / id Tech 2, Half-Life / GoldSrc, Quake III / id Tech 3, RtCW / Jedi Knight, Doom 3 / id Tech 4, or custom C/C++20 engines).

**Single Source of Truth Rule:** Every concrete API signature, struct field requirement, copy-paste code snippet, forbidden shortcut, and audit table lives in the **12 feature checklists under [`docs/features/`](features/build-packaging-and-assets.md)**. Do not rely on memory or guess partial integrations — execute strictly checklist by checklist.

---

## 1. Mandatory Agent Execution Protocol (Read First!)

Whether you are integrating `QuakeRaySDK` from scratch, adding a subsystem, or auditing an existing host port, follow these 5 steps without skipping any row:

1. **Identify the Integration Mode (`Mode A` vs `Mode B`):**
   - **Mode A (Pure C ABI / C++20 Scene Host):** Host calls `Include/qray/qray.h` (and optionally `host_contract.h` / `gpu_context.h`) directly without `quakerayeditor`. `ED-01`..`ED-11` and `BLD-07` are `N/A`.
   - **Mode B (Shared `EditorSceneRuntime` + `EditorFormatAdapter` Host):** Both standalone `quakerayeditor` and the game runtime compile the **exact same 12 UI-free `editor/*.cpp` modules** and **one single host `EditorFormatAdapter`**. Never build parallel BSP, YAML, PBR-bake, DTAL, or sky loaders in the host!
2. **Walk All 12 Checklists in Bring-Up Order:**
   - Open each file in Section 2 below and inspect **Section 3 (Implementation Matrix)**, **Section 4 (Copy-Paste Minimal Wiring Snippets)**, and **Section 5 (Forbidden Shortcuts & No-Op Fields)**.
3. **Inspect Every Game & Expansion Module in the Repository:**
   - If the target repository contains expansion or multiplayer modules alongside the base game (for example Doom 3 `neo/game` **and** `neo/d3xp`, RtCW SP **and** MP, Quake `id1` + `hipnotic` / `rogue`), every gameplay hook (`PHYS-*`, `LIQ-*`, `FX-*`, `LGT-*`) **must** be wired across **all** modules. Wiring only `neo/game` while leaving `neo/d3xp` untouched is an automatic `PARTIAL` (never `PASS`).
4. **Zero-Tolerance Rule Against Stubs:**
   - Never mark a row `PASS` if a function call exists with placeholder zeros (`weapon_class = 0`, `allow_dismember = 0`, `prev_entity_mat12 == curr_entity_mat12`, `occlusion = 0.0f`, sequential `0..N` per-frame light `uniqueID`s, zero-initialized `smokeLook`, `#ifndef _WIN32` around `AMD_FSR4`, or undrained `QR_PhysicsCore_Pop*` queues). Mark it `STUB` or `PARTIAL` and fix it.
5. **Cite Exact `file:line` Evidence:**
   - Fill out **Section 7 (Agent Audit Template)** of each implicated checklist (or the master scorecard in [host-feature-matrix.md](host-feature-matrix.md)) with exact `path/to/file.cpp:123` citations for every `PASS`.

---

## 2. Master SDK Feature Directory (12 Checklists in Bring-Up Order)

| Order | Checklist File | IDs | SDK Targets & Headers | What It Covers |
|---|---|---|---|---|
| **1** | [features/build-packaging-and-assets.md](features/build-packaging-and-assets.md) | `BLD-01`..`BLD-08` | `CMakeLists.txt`, `editor/CMakeLists.txt`, NVRHI patch | Patched NVRHI (`c_MaxBindingLayouts = 16`), CMake ordering, `QR_STATIC`, `.spv`/BlueNoise/WaterNormal/font/HRTF/FFX/`quakeray_ai_worker`/`.qrig` staging |
| **2** | [features/core-rendering-and-world.md](features/core-rendering-and-world.md) | `CORE-01`..`CORE-12` | `qray::renderer` (`qray.h`, `host_contract.h`, `gpu_context.h`) | Non-GL window, mandatory `QrInstanceCreateInfo` fields, `QrSpatialConvention`, `QrStartFrameInfo` fallback/suspend, static world, `*1..*N` movers & `qrUpdateGeometryTexCoords`, viewmodels, `SWAPCHAIN` UI, portals, upload lanes, `qrSetGpuFrameHooks`, teardown |
| **3** | [features/materials-and-optics.md](features/materials-and-optics.md) | `MAT-01`..`MAT-10` | `qray::renderer` + `editor/` (`qray.h`, `EditorMaterial.h`, `EditorOverlayPipeline.h`) | sRGB albedo vs linear RME/normal, `layerBlendingTypes`, dielectric gloss vs mirror, cutout RGB dilation, `animMap`/video, Relief POM `Normal.a`, water/caustics, glass, SSS, `force_rasterize`, `Unmatte`/`Screen` overlays |
| **4** | [features/lighting-and-gi.md](features/lighting-and-gi.md) | `LGT-01`..`LGT-14` | `qray::renderer` (+ `EditorDtalPipeline.h`) (`qray.h`) | `QrDrawFrameIlluminationParams` null-vs-zero contract, frame-stable light `uniqueID`s, sun, spherical/spot lights (radian half-angles), DTAL, LightGrid, ReSTIR + Adaptive ReSTIR, WRC, LightVolume, FinalGather, SSDO, Froxels, `skyVis` (`<= 8191`), lightstyles |
| **5** | [features/sky-fog-and-atmosphere.md](features/sky-fog-and-atmosphere.md) | `SKY-01`..`SKY-08` | `qray::renderer` (`qray.h`) | `allowGeometryWithSkyFlag`, `QR_GEOMETRY_VISIBILITY_TYPE_SKY` (incl. `SURF_NODRAW` sky portals), cubemap/raster/procedural Sky Phase 1 & 2, seamless cosmic backdrop, planets, 3D cloud shadows, god rays (`0..4`), metric fog (`1/m` & `m`) |
| **6** | [features/particles-fx-and-decals.md](features/particles-fx-and-decals.md) | `FX-01`..`FX-10` | `qray::renderer` (`qray.h`, `level_effects.h`, `sprite_effects.h`) | Traced vs raster routing, `qrUploadDecal`, decals-before-explosions order, HDR sprite hygiene, WRC-lit particles (`smokeLook`), volumetric `SMOKE`, GPU bursts/emitters, vector fields, `qrSetMediumVolumes`, `qray::fx::Runtime` (`SubmitSmoke` + `CollectGpu`) |
| **7** | [features/liquids-stains-and-postfx.md](features/liquids-stains-and-postfx.md) | `LIQ-01`..`LIQ-10` | `qray::renderer` (`qray.h`, `effects_policy.h`) | Persistent surface stains (`stainObjectId`, wet reflections), liquid splashes & 128-tile wave ripples, submerged camera media & underwater murk, `ScreenLiquids`, world distortions, full `effects_policy.h` (`Q2RTX` default, sliders, legacy exposure migration), post-FX |
| **8** | [features/upscaling-hdr-and-readback.md](features/upscaling-hdr-and-readback.md) | `UPS-01`..`UPS-06` | `qray::renderer` (`qray.h`, `effects_policy.h`) | Dynamic Win+Linux `qrIsRenderUpscaleTechniqueAvailable` (FSR 3 / FSR 4 / DLSS), Frame Generation VSync pacing, HDR swapchain & menu helpers, UAF-safe non-blocking async screenshot readback, path-traversal sanitization |
| **9** | [features/spatial-audio.md](features/spatial-audio.md) | `AUD-01`..`AUD-10` | `qray::audio` (`audio_device.h`, `audio_acoustics.h`, `audio_efx.h`) | Pre-device `qrAudioConfigureLocalHrtfPath`, `quakeray-neutral.mhr`, `BSinc24`, `AL_METERS_PER_UNIT` override, 13-ray Z-up room probe + `sky_fraction`, every-frame `underwater`, bidirectional wall occlusion, `across_water`, class dry/wet mixing |
| **10** | [features/physics-and-dismemberment.md](features/physics-and-dismemberment.md) | `PHYS-00`..`PHYS-13` | `qray::dismember` + `qray::physics` (`physics.h`, `rig*.h`, `dismember_preset.h`, `mesh_cut.h`) | Offline `qrig_baker` / MD5 rigs, `QR_PhysicsCore_InitEx` callbacks, water/glass world mesh exclusion, kinematic door crushing, 3-way kill planner, pre-death live pose + inertia, severed meat caps, frozen chunks, post-death `ApplyHitRay`/`ApplyExplosionEx`, wall-pinning, liquids, expansions |
| **11** | [features/editor-runtime-and-adapter.md](features/editor-runtime-and-adapter.md) | `ED-01`..`ED-11` | `editor/` 12 shared modules + host `EditorFormatAdapter` (`EditorSceneRuntime.h`, `Scene.h`) | Zero-duplication shared compilation, live VFS callbacks, `extraMapExtensions`, `populateMaterialDefaults` & deferred GPU pool (`PR #7`), all 5 YAML session files (`NONE` clear round-trips), surface/overlay groups, `Play Level` VRAM release, per-map AI worker |
| **12** | [features/diagnostics-and-profiling.md](features/diagnostics-and-profiling.md) | `PROF-01`..`PROF-10` | `qray::renderer` + `qray::profiler_overlay` (`profiler.h`, `profiler_overlay.h`) | Canonical scopes (`frame`, `wait`, `qrDrawFrame`), unified ms budgets, `enableCpuProfiling = qrProfilerFrameCaptured()`, lock-free worker merge, async transactions, 6-tab Dear ImGui overlay, subsystem counters, `# rt_stats_dump_start` CSV/benchmark recorder |

---

## 3. Architecture Boundaries: `Mode A` vs `Mode B` & Where Changes Belong

```text
+--------------------------------------------------------------------------------+
| Host Engine Repository (Quake / Q2 / GoldSrc / Q3 / RtCW / Doom 3 / Custom)    |
|                                                                                |
|  [Mode B Only] Single Game Format Adapter (<Game>EditorAdapter.*)              |
|    - Compiled into BOTH quakerayeditor AND host runtime renderer               |
|    - Decodes native maps (.bsp / .proc), shaders (.shader / .mtr), archives    |
|      (.pak / .pk3 / .pk4 / .wad), models (.mdl / .md2 / .md3 / .md5mesh),      |
|      and populates defaultNormal/Height/GlossTexture + extraMapExtensions      |
|                                                                                |
|  [Mode A & Mode B] Host Runtime Layer                                          |
|    - Window/QrInstance, VFS bridge (SetVfsCallbacks in Mode B)                 |
|    - Moving *1..*N brushes, CPU-skinned/morph dynamic models, viewmodels       |
|    - Gameplay dlights (stable uniqueID >= 0x4000000000000000ull), combat FX    |
|    - 2D SWAPCHAIN UI, async screenshots, qray::audio, qray::physics,           |
|      and qray::profiler + qray::profiler_overlay                               |
+---------------------------------------+----------------------------------------+
                                        |
                                        v
+--------------------------------------------------------------------------------+
| QuakeRaySDK Submodule (Zero Game-Specific Hacks!)                              |
|  - Source/ & Include/qray/*.h : Vulkan/NVRHI RT renderer, id Tech 8 GPU GI,    |
|    effects_policy.h, level_effects.h, sprite_effects.h, profiler, audio, Jolt  |
|  - editor/ (12 UI-free shared runtime modules + EditorApp UI shell)            |
+--------------------------------------------------------------------------------+
```

| Change Type | Target Location | Hard Rule |
|---|---|---|
| RT passes, HLSL shaders, GI/ReSTIR/denoiser, `Include/qray/*.h`, `qray::profiler*`, `qray::audio`, `qray::dismember`, `qray::physics` | **`QuakeRaySDK`** (`Source/`, `Include/`) | Commit and test in `QuakeRaySDK` first, then update host submodule pointer. |
| Static scene upload, PBR baking, DTAL polygon clipping, surface/overlay groups, YAML schemas (`qray.*.yaml`), `EditorSceneRuntime`, `quakerayeditor` UI | **`QuakeRaySDK`** (`editor/`) | Shared once so `quakerayeditor` and all Mode B hosts stay 1-to-1 by construction. |
| Game-specific `.bsp`/`.proc`/`.shader`/`.mtr`/`.md3`/`.md5mesh`/`.wad` parsers & `EditorFormatAdapter` callbacks | **Host Repo** (single adapter) | Never leak game-specific regexes or format parsers into `QuakeRaySDK`. |
| Live gameplay entities, `*1..*N` doors/lifts, weapon/explosion dlights, decals/stains/splashes, audio raycasts, Jolt combat/death hooks, 2D HUD | **Host Repo** (runtime + **all** expansion DLLs) | Never duplicate static world/YAML loading in runtime when using Mode B. |

---

## 4. Unified Spatial, Radiometric & `uniqueID` Boundary Cheat-Sheet

Apply coordinate and unit scaling **once** at the SDK boundary (default Quake scale: `unitsPerMeter = 40.0f`, `metersPerUnit = 0.025f`; Doom 3 inch scale: `metersPerUnit = 0.0254f`; OpenAL Soft default in `qrAudioEfxInit`: `1/32` unless overridden via `alListenerf(AL_METERS_PER_UNIT, ...)`!):

| Quantity | SDK Expected Unit | Conversion From Host Units (`U = unitsPerMeter`) |
|---|---|---|
| 3D positions, radii, thicknesses, `cameraNear` (`0.025..0.075 m`), `cameraFar`, `rayLength`, `volumetricFar`, `ssdoRadius`, `radianceCacheCellSize`, `QrFogVolume`, `QrLightVolumeLocal`, `QrDistortionPrimitive`, `QrParticleBurstInfo` sizes/speeds | **Meters (`m`)** / **`m/s`** | `value_host / U` |
| Area-light surface area (`QrPolygonalLightUploadInfo`, `QrTexturedAreaLightUploadInfo`, DTAL) | **Square meters (`m²`)** | `area_host / (U * U)` |
| Level distance fog `QrDrawFrameLevelFogParams::density` | **Inverse meters (`1 / m`)** | `density_per_host_unit * U` (**MULTIPLY** by `U`!) |
| Spotlight `angleInner` / `angleOuter` & `fovYRadians` | **Radians** (`spot` = half-angle!) | `degrees * (pi / 180.0f)` |
| 2D `QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SWAPCHAIN` UI quads | **Swapchain pixels** (Y-down NDC) | No meter scaling (`proj[0]=2/W`, `proj[5]=+2/H`, `proj[12]=-1`, `proj[13]=-1`) |
| `QR_PhysicsCore_*` positions, velocities, hit rays & world mesh | **Host world units** (`_qu`) | Pass host units directly; supply `meters_per_unit = 1.0f / U` once in `QR_PhysicsCore_InitEx`! |
| `qray::audio` room probe rays & `qrAudioDistanceAttenuation` | **Meters (`m`)** | `dist_host / U` + set `alListenerf(AL_METERS_PER_UNIT, 1.0f / U)` after `qrAudioEfxInit`! |
| `qray::profiler` `qrProfilerSample` / `qrProfilerSetGauge` | **Milliseconds (`ms`)** | Prefer `t = qrProfilerBegin(); ... qrProfilerEnd(scope, t);` (`qrProfilerNow()` is in **seconds**!) |

### Reserved `uniqueID` Namespace Rule

- `EditorSceneRuntime`, `EditorDtalPipeline`, `EditorOverlayPipeline`, and `LiquidWaveMesh` reserve lower and `(1..3) << 60` ID ranges (plus internal steep-wave XOR mask `0x517CC1B727220A95ull`).
- **Host Rule:** Allocate all host dynamic geometry, `*1..*N` brush movers, gameplay dynamic lights, and dynamic mesh DTAL IDs in disjoint upper ranges **`>= 0x4000000000000000ull`** (`0x4100...` entities, `0x4200...` dlights, `0x4300...` dynamic DTAL), keeping each logical light's `uniqueID` **constant across frames**!

---

## 5. Cross-Engine Adaptation Matrix

| Engine Family | Map & Visibility | Materials & Cutouts | Models & Rigs | Key Host Obligations |
|---|---|---|---|---|
| **Quake 1 (id Tech 1)** | `BSP29` / `BSP2` / `2PSB` (native in `editor/Scene.cpp`); fold `> 8191` leaves for `skyVis` | Embedded miptex + `palette.lmp`; `{` cutouts | `.mdl` (`qrig_baker` `.qrig`), `.spr` | Reference implementation of all 12 checklists (`Quake/`). |
| **Quake II (id Tech 2)** | `IBSP` v38 native clusters (`<= 8191`) | `.wal` + `pics/colormap.pcx` (768 B); dilate alpha-0 RGB; `SURF_WARP` (`TURB_WARP_BIT`) | `.md2` (`.qrig`), `.sp2` | Register `.pak`/`.pkz`/`.kpf`; walk `mtexinfo_t::next` brush anim chains; CMake sidecar if Meson. |
| **Half-Life (GoldSrc)** | `BSP30` (fold `> 8191` leaves spatially for `skyVis`) | `WAD3` per-miptex palettes; `{` cutout RGB dilation; `~` lights; `+0..9` anims | `StudioMDL` `.mdl` (128-bone CPU skinning; `*t.mdl`; hide `*01.mdl`) | `REF_SOFTWARE` non-GL window; map all 6 `kRender*` modes; extract `light_environment` as sun; CMake sidecar if Waf. |
| **Quake III (id Tech 3)** | `IBSP` v46 + `MST_PATCH` (per-quad winding check!) | Multi-stage `.shader` -> traced base + `EditorOverlaySurface` (`category`, `instanceColor`) | `.md3` (`.qrig` + multi-part `tag_*`) | C99 host + C++20 `dlopen` `.so`; `.pk3`/`.pk3dir` archives; strip `markShadow` blob decals. |
| **RtCW / JK (id Tech 3 forks)** | `IBSP` v47 + runtime `fogvars` (`* unitsPerMeter`!) | `.shader` + case-sensitive Linux `Main/` normalization | `MDC` / `MDS` / Ghoul2 + `.md3` | **Build 2 separate renderer `.so`/`.dll` targets** (incompatible SP vs MP ABIs!). |
| **Doom 3 (id Tech 4)** | ASCII `.proc` (`extraMapExtensions = {".proc"}`); clusterless (`~0u` on smoke) or area clusters | `.mtr` (`populateMaterialDefaults` -> `defaultNormal/Height/GlossTexture`; deferred GPU pool!) | `.md5mesh` / `.md5anim` (`QR_Rig_BuildFromMD5`, `flags = 0`) | Strip `SDL_WINDOW_OPENGL` & `ParseShadowModel` hulls; persistent `renderLight_t` `uniqueID`s; wire **BOTH `neo/game` AND `neo/d3xp`**! |

---

## 6. Fast Symptom -> Feature Checklist Router

| Symptom | Root Trap | Checklist Row to Fix |
|---|---|---|
| Startup fails with `frame skeleton is unavailable` or `QR_ERROR_CANT_FIND_*` | Unpatched NVRHI (`c_MaxBindingLayouts = 8`), missing trailing `/` on `pShaderFolderPath`, or missing BlueNoise/WaterNormal | `BLD-01`, `BLD-04`, `CORE-01` |
| Black screen on Linux (`QR_FEATURE_UNAVAILABLE`) or swapchain creation crash | `QR_PRESENT_MODE_IMMEDIATE` without `VSYNC` fallback, OpenGL window flag, or missing `SDL_VIDEODRIVER=x11` on Wayland | `CORE-01`, `CORE-03`, `UPS-02` |
| Crash or untextured dynamic models starting on **frame 2** | Host called `sceneRuntime.dynamicMaterialBakes.BeginPass()` / `EndPass()` per frame | `CORE-06`, `ED-07` |
| Doors/lifts invisible, frozen with static duplicate, or unlit | `includeInlineSubmodels` left `true` in runtime, alias winding flip applied to `*1..*N`, or zero `QrTransform` | `CORE-05`, `ED-03` |
| Blown-out `64x` bloom, `22x` SDR over-exposure, flat normals, or pitch-black GI | Null `pBloomParams`, null/zeroed `pTonemappingParams`, zeroed `pTexturesParams` (`lightStyleScales`), or non-null zeroed `pIlluminationParams` | `CORE-03`, `LGT-01`, `LIQ-09` |
| Shimmering shadows or constant `LightVolume` / `FinalGather` invalidation while moving | Per-frame sequential `0..N` light `uniqueID`s or spotlight angles passed in degrees instead of radians | `LGT-02`, `LGT-04` |
| Dielectric `.mtr` walls look like chrome mirrors, or large maps hit `4096` material limit | Dielectric `defaultGlossTexture` promoted to `MIRROR`, or bake-only `_local`/`_s` maps created with `createGpuPoolMaterial = true` | `MAT-01`, `MAT-02`, `ED-11` |
| Water has hard triangle creases, or water caustics are completely missing | `QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT` set on water, or `causticsConfigured = QR_TRUE` with zeroed fields | `MAT-05`, `MAT-06` |
| Particles appear bright gray in dark rooms, pitch black, or punch black holes in explosions | `SELF_LIT_BIT` set on non-emissive bursts, zeroed `smokeLook`, or darken decals uploaded *after* explosions | `FX-03`, `FX-05`, `FX-07` |
| Authored or host GPU particle emitters vanish when `qray::fx::Runtime` runs | Host called `fx.Submit()` or called `fx.CollectGpu()` *after* pushing host emitters (`CollectGpu` clears vectors!) | `FX-10` |
| FSR 4 says unavailable on Linux despite `.so` present, or screenshot hangs/crashes on exit | Hardcoded `#ifndef _WIN32` stub, spin-polling `qrGetFrameReadbackStatus` without `qrDrawFrame`, or freeing DMA buffer early | `UPS-01`, `UPS-04`, `UPS-05` |
| Outdoor maps have cave reverb, sounds pass through walls, or distant audio is too quiet | `sky_fraction == 0`, hardcoded `occlusion == 0`, `AL_ROLLOFF_FACTOR` left `1.0`, or missing `AL_METERS_PER_UNIT` override | `AUD-03`, `AUD-04`, `AUD-05`, `AUD-07` |
| Ragdolls bounce off water like concrete, ignore explosions/corpse shots, snap at death, or fail in `d3xp` | Water/glass in `QR_PhysicsCore_SetWorldMesh`, `ApplyHitRay` with `allow_dismember = 0`, missing `ApplyExplosionEx`, `prev == curr` transform, or unwired expansion | `PHYS-03`, `PHYS-06`, `PHYS-09`, `PHYS-13` |
| `CPU RHI` profiler tab shows `0.00 ms`, or host FPS counter differs from `quakerayeditor` | `QrDrawFrameInfo::enableCpuProfiling` not wired to `qrProfilerFrameCaptured()`, or custom overlay used instead of `qray::profiler_overlay` | `PROF-02`, `PROF-06` |
