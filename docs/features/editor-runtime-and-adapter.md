# Feature Checklist: Shared Editor Runtime, Format Adapter & Authoring Parity

> **Parent Guide:** [../agent-integration-guide.md](../agent-integration-guide.md) | **API Headers:** `editor/EditorSceneRuntime.h`, `editor/Scene.h`, `editor/Assets.h`, `editor/EditorSession.h`, `editor/EditorMaterial.h`, `editor/EditorDtalPipeline.h`, `editor/EditorOverlayPipeline.h`, `editor/EditorDecorations.h`, `editor/EditorParticles.h`, `editor/EditorSettings.h`, `editor/EditorSpatial.h`, `editor/EditorLightSelection.h` | **SDK Scope:** `editor/` shared runtime (12 UI-free modules) + host `EditorFormatAdapter` | **SDK Version:** `0.93.0` (`QR_API_VERSION 1.12.0000`)

## 1. Scope & Applicability

- **What this feature provides:** Single shared static scene pipeline (`EditorSceneRuntime`) compiled into BOTH `quakerayeditor` and the host game runtime renderer, guaranteeing 1-to-1 parity across static world geometry, PBR material bakes, DTAL area lights, surface/overlay groups and per-island disables (`v0.92.0`), decorative props, authored FX/particles, sky/fog, YAML session persistence, and `Play Level` launch round-trips.
- **Applies to:** All hosts sharing `quakerayeditor` authoring (`Mode B` in [../agent-integration-guide.md](../agent-integration-guide.md)). Pure custom C ABI hosts (`Mode A`) mark these rows `N/A`.
- **Mandatory vs. optional rule:** Zero-duplication shared compilation, live VFS binding, exact `EditorSceneRuntime` call sequence, YAML session persistence, surface/overlay metadata, and `Play Level` launch are `Required`; dynamic model DTAL, multi-part props, and local AI worker packaging are `Conditional`/`Optional`.

## 2. Lifecycle & Call Order

```text
[Build Wiring (Host CMake)]
  Set QR_EDITOR_ADAPTER_SOURCES & QR_EDITOR_ADAPTER_INCLUDE_DIRS -> builds quakerayeditor + adapter
  Compile the EXACT same adapter sources + ALL 12 UI-free SDK editor/*.cpp into runtime renderer target!

[Map Load (Identical sequence in EditorApp and Game Runtime)]
  EditorAssetSource::SetVfsCallbacks(vfsCallbacks) (bind host VFS in runtime)
  -> sceneRuntime.DestroyGpuResources(instance)
  -> sceneRuntime.LoadBspSceneMemory(bytes, mapName, palette768, loadOpts [includeInlineSubmodels=false in runtime])
  -> materials.Rebuild -> ApplySceneRenderDefaults -> ApplyMaterialsDocuments -> ApplyDecorationsDocument
  -> ApplyConfigText -> ApplyLevelDocument -> CreateTextureMaterials (NEVER re-call CreateSkyboxMaterials!)
  -> UploadStaticGeometry -> UploadWorldClusters

[Per Frame (Runtime)]
  If HasForceRasterizedSetChanged() -> UploadStaticGeometry
  -> AdvanceCelestialClock -> UploadSun -> UploadLights -> BuildEditorDynamicMeshAreaLights -> UploadEmissiveLights
  -> StepAndUploadLevelEffects -> UploadParticleSystems -> PopulateDrawFrame -> UploadSky
  -> UploadWorldOverlays -> UploadDynamicDecorations -> UploadDistortions
  -> Upload ONLY runtime dynamics (*1..*N movers, ResolveDynamicMaterial entities, sprites, decals, HUD)
  -> EditorDrawFrame
```

## 3. Host Implementation Contract Matrix

| ID | Sub-Feature / Behavior | SDK Inputs (Calls & Non-Zero Fields) | SDK Outputs (Drains / Queries) | Host Responsibilities & Common Stub Traps | Tier | Verification Criterion |
|---|---|---|---|---|---|---|
| `ED-01` | Zero-Duplication Shared Compilation | `QR_EDITOR_ADAPTER_SOURCES`, `QR_EDITOR_ADAPTER_INCLUDE_DIRS`, compile all 12 UI-free `editor/*.cpp` + single adapter in BOTH `quakerayeditor` and runtime target (`Source/Stb` include) | Shared binary parity | NEVER write a parallel static BSP loader, material baker, YAML parser, DTAL builder, or sky uploader inside runtime renderer; NEVER place game-format hacks inside `QuakeRaySDK/editor/`. | `Required` | Both `quakerayeditor` and runtime executable compile from the same adapter & shared `.cpp` list. |
| `ED-02` | Live VFS Bridge & Archive Discovery | `EditorAssetSource::SetVfsCallbacks` (`exists`, `readFile`, `listFiles`), `extraArchiveExtensions` (native archives: `.pak`, `.pk3`, `.pkz`, `.kpf`, `.wad`), self-register `EditorFormatAdapter` | Unified loose + pack asset loading | Bind live engine VFS before `LoadBspSceneMemory` so pure/pack-order checks match game; guard directory reads against `std::__ios_failure: Is a directory` on bare texture/dir names! | `Required` | Assets inside mods/archives load identically in standalone editor and game runtime without custom duplicate loaders. |
| `ED-03` | Exact `EditorSceneRuntime` Map-Load & Frame Order | `DestroyGpuResources` -> `LoadBspSceneMemory` -> `Rebuild` -> `Apply*` -> `CreateTextureMaterials` -> `UploadStaticGeometry` -> `UploadWorldClusters`; per-frame `Upload*` + `PopulateDrawFrame` + `EditorDrawFrame` | Single meter conversion boundary | **Two classic traps:** (1) Calling `CreateSkyboxMaterials()` or `CreateScrollingSkyMaterials()` after `CreateTextureMaterials()` (already calls both -> leaks 6 materials & 3x decodes!); (2) Leaving `includeInlineSubmodels = true` in runtime -> static door duplicates! | `Required` | Static triangle, light, and material counts match between editor and runtime (`qray_authored_tests`) with zero skybox leaks. |
| `ED-04` | Authored Session Files (All 5 Configs) | Load `qray.materials.yaml`, `qray.lights.yaml` (`qray_lights:` + `<level>: {sky, fog, lights, effects, particle_emitters, vector_fields, local_volumes, surfaces, overlays}`), `qray.models.yaml`, `qray.dismember.yaml`, `config.cfg` (+ `extraModConfigFiles`) | `ReapplyGeneratedLights()`, unified scene settings | Preserve deleted standard lights, explicit light overrides, surface/overlay enables (`v0.92.0`), and mod overrides cleanly without standard lights resurrecting on reload; call `ReapplyGeneratedLights()` after radiometry cvar updates. | `Required` | Saving in `quakerayeditor` produces identical visual changes in the next game launch across all 5 files. |
| `ED-05` | Surface Faces, Islands & Per-Surface Disabling (`v0.92.0`) | Populate `EditorSurfaceFace` (`normal`, `cluster`, `positions`, `texCoords`, optional `instanceTag`) + `EditorSurface::noMarks` in adapter | `BuildEditorSceneSurfaceIslands`, `BuildEditorSurfaceFaceKey`, `<level>: surfaces:` | Leaving `EditorSurface::faces` empty disables viewport triangle picking, surface island grouping, DTAL bounds, and `enabled: false` / `dtal: false` per-island persistence! | `Required` | Disabling a surface island or toggling its DTAL in `quakerayeditor` removes the exact same polygons/emission in runtime. |
| `ED-06` | Overlay Category, Instance Color & Groups (`v0.92.0`) | Populate `EditorTexture::overlayCategory` / `EditorOverlaySurface::category` (`Decal`, `Signage`, `FakeShadow`, `FakeFlare`, `SpriteFx`) + `instanceColor[3]` / `hasInstanceColor` / `instanceTag` in adapter | `SplitEditorSceneOverlayInstances`, `<level>: overlays:` | Preserve `instanceColor` in adapter so identical decal materials with different per-entity `_color`/`shaderParm` tints don't get merged into white/one color; ensure `EditorSceneRuntime::UploadWorldOverlays` handles both overlays and `force_rasterize`! | `Required` | Multi-tinted decals and overlay groups look identical in `quakerayeditor` and runtime, and hidden/disabled overlays stay hidden. |
| `ED-07` | Dynamic Material Cache & Dynamic Mesh DTAL | `sceneRuntime.ResolveDynamicMaterial`, check `dynMat.emitRayOnly`, build dynamic DTAL via `BuildEditorDynamicMeshAreaLights` into `UploadEmissiveLights` | Cached `EditorDynamicMaterialResult` | **Frame-2 black trap:** NEVER call `sceneRuntime.dynamicMaterialBakes.BeginPass()` / `EndPass()` per frame in runtime host (evicts every cached dynamic `QrMaterial` on frame 2!); allocate dynamic DTAL `uniqueID`s disjoint from static IDs. | `Conditional` | Authored `qray.materials.yaml` overrides and glowing skin areas light rooms identically on moving/animated characters without frame-2 dangling handles. |
| `ED-08` | Decorative Props & Multi-Part Models | `ApplyDecorationsDocument` (`qray.models.yaml`), `UploadDynamicDecorations`, adapter model loader (`EditorModelData`, multi-part tags) | Rendered dynamic decorations | Resolve skins/palettes and multi-part attachments cleanly in adapter; avoid hardcoded model-name allowlists/filters or leaking non-decorations into editor catalogs. | `Conditional` | Props placed in `quakerayeditor` animate, light, and match skins/scales identically in the game. |
| `ED-09` | `Play Level` Round-Trip & `System` Tab | Implement `EditorFormatAdapter::buildPlayLevelCommand` (exe, mod args, map, camera teleport/spawn, `SDL_VIDEODRIVER=x11` on Wayland) + `extraModConfigFiles` | Clean editor -> game launch | Pass exact active mod, map name, and camera spawn coords so clicking `Play Level` drops the player right where the editor camera stood; set `SDL_VIDEODRIVER=x11` in `envOverrides` on Wayland. | `Required` | Clicking `Play Level` launches the target mod & map at the editor camera location cleanly on Windows and Linux. |
| `ED-10` | AI Texture Worker & Parity Tests | Build/stage `quakeray_ai_worker` (`-DQR_GGML_SOURCE_DIR=...`) beside `quakerayeditor`; enforce manual-only AI generation trigger; implement headless `QR_STATIC` parity test (`qray_authored_tests`) + paired smoke test | Zero static count drift, zero worker OOM | Never run AI generation automatically on dialog open/tab switch/model download; build `qray_authored_tests` headless parity verifying static geo/light/material counts match `quakerayeditor` 1-to-1. | `Optional` | Local/Cloud AI worker synthesizes PBR maps on user click only, and headless parity tests pass in CI. |

## 4. Common Partial / Stub Failure Modes

- **`ED-01` (Drifted Shadow/Duplicate Loaders):** Copying BSP/material/DTAL loading code into the runtime renderer instead of compiling `EditorSceneRuntime` + the single adapter causes editor-vs-game visual drift.
- **`ED-03` (Double Skybox Bake or Static Door Ghosts):** Re-calling `CreateSkyboxMaterials()` after `CreateTextureMaterials()` or keeping `includeInlineSubmodels = true` in the runtime game renderer.
- **`ED-05` / `ED-06` (Unpopulated `faces` or Stripped `instanceColor`):** Leaving `EditorSurface::faces` empty or ignoring `instanceColor` breaks Decals & Overlays picking, DTAL grouping, and per-island enables (`v0.92.0`).
- **`ED-07` (`dynamicMaterialBakes.EndPass()` Per Frame):** Destroys dynamic material handles on frame 2, turning monsters/weapons untextured or triggering Vulkan errors.

## 5. Reference Host & Cross-Engine Notes

- **Reference host (Quake / id Tech 1):** See `Quake/qr_editor_adapter.cpp` (`Quake/` editor adapter sources), `Quake/r_world.c`, `Quake/rt_material.c`, `Quake/rt_dtal_*`, `tests/qr_parity_tests.c`, and `Quake/qr_spatial_adapter.cpp` for full Mode B `EditorSceneRuntime` parity.
- **Cross-engine adaptations (id Tech 2 / GoldSrc / id Tech 3 / id Tech 4 / custom):**
  - **id Tech 3 / RtCW / id Tech 4:** Put `.bsp` / `.proc` / `.shader` / `.mtr` / `.md3` / `.md5mesh` decoding exclusively in the host `<Game>EditorAdapter.*` files, populate `EditorSurfaceFace` + `EditorOverlaySurface::category` + `instanceColor`, and never touch `QuakeRaySDK/editor/` with game-specific shader hacks.

## 6. Agent Audit Template

Evaluate every row in Section 3 against the target host codebase and assign exactly one status per ID:
- **`PASS`**: All SDK inputs are wired with real non-stub values, all SDK outputs/drains are consumed, and host responsibilities hold across all game modules/expansions.
- **`PARTIAL`**: Core call exists, but `faces`, `instanceColor`, `buildPlayLevelCommand`, `VfsCallbacks`, or one of the 5 YAML files is incomplete.
- **`STUB`**: `EditorSceneRuntime` is bypassed by a parallel host loader or critical callbacks return dummy empty data.
- **`MISSING`**: Shared editor runtime / adapter is not wired in the host at all.
- **`N/A`**: Explicitly inapplicable to this engine/game (only valid for `Conditional` / `Optional` rows or `Mode A` pure-ABI hosts with justification).

```markdown
| ID | Status | Host Files / Symbols | Gap / Evidence |
|---|---|---|---|
| `ED-01` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `ED-02` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `ED-03` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `ED-04` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `ED-05` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `ED-06` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `ED-07` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `ED-08` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `ED-09` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `ED-10` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
```
