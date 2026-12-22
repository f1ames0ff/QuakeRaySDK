# Feature Checklist: Shared Editor Runtime, Format Adapter & Authoring Parity

> **Parent Guide:** [../agent-integration-guide.md](../agent-integration-guide.md) | **API Headers:** `editor/EditorSceneRuntime.h`, `editor/Scene.h`, `editor/Assets.h`, `editor/EditorSession.h`, `editor/EditorMaterial.h`, `editor/EditorDtalPipeline.h`, `editor/EditorOverlayPipeline.h`, `editor/EditorDecorations.h`, `editor/EditorParticles.h`, `editor/EditorSettings.h`, `editor/EditorSpatial.h`, `editor/EditorLightSelection.h` | **SDK Scope:** `editor/` shared runtime (12 UI-free modules) + host `EditorFormatAdapter` | **SDK Version:** `0.94.0` (`QR_API_VERSION 1.12.0000`)

## 1. Scope, Applicability & Mode A vs Mode B Ownership

- **What this feature provides:** Single shared static scene pipeline (`EditorSceneRuntime`) compiled into **both** standalone `quakerayeditor` and the host game runtime renderer, guaranteeing 1-to-1 visual parity across static geometry, adapter default PBR maps + deferred GPU pool materials, YAML overrides (`NONE` clear round-trips), clipped static/dynamic DTAL area lights, surface/overlay groups and unmatte/screen blend modes, decorative props, authored FX/particles, sky/fog, VRAM release during `Play Level`, and per-map AI PBR synthesis.
- **Applies to:** All hosts integrating `quakerayeditor` authoring (`Mode B`).
- **Mode A vs Mode B ownership:**
  - **Mode A (Pure C ABI host without `quakerayeditor`):** Mark `ED-01`..`ED-11` as `N/A`.
  - **Mode B (`EditorSceneRuntime` + `EditorFormatAdapter` host):** All `Required` rows (`ED-01`..`ED-06`, `ED-09`, `ED-11`) are mandatory; `ED-07`, `ED-08`, `ED-10` apply whenever the engine has dynamic models, props, or AI worker support.

## 2. Lifecycle & Exact Call Order

```text
[Static Initialization (Adapter Translation Unit)]
  Populate EditorFormatAdapter (all applicable extensions & callbacks)
  -> RegisterEditorFormatAdapter(adapter) (queries via GetEditorFormatAdapter / UnregisterEditorFormatAdapter)

[Map Load (IDENTICAL sequence in EditorApp and Host Runtime)]
  EditorAssetSource::SetVfsCallbacks(vfsCallbacks)       -- bind live engine VFS in runtime
  -> sceneRuntime.DestroyGpuResources(instance)
  -> sceneRuntime.LoadBspSceneMemory(bytes, mapName, palette768, loadOpts, error)
       (Editor: includeInlineSubmodels = true; Runtime: includeInlineSubmodels = false!)
  -> sceneRuntime.materials.Rebuild(sceneRuntime.scene)
  -> sceneRuntime.ApplySceneRenderDefaults()
  -> sceneRuntime.ApplyMaterialsDocuments(activeMatDoc, &baseMatDoc, nullptr, nullptr, &gameAssets)
       (PASS &gameAssets as 5th arg so adapter->populateMaterialDefaults resolves non-scene textures!)
  -> sceneRuntime.ApplyDecorationsDocument(modelsDoc, levelKey, gameAssets, decCtx)
  -> sceneRuntime.ApplyConfigText(cfgText)
  -> sceneRuntime.ApplyLevelDocument(levelDoc, levelKey)
  -> sceneRuntime.CreateTextureMaterials(instance, gameAssets, logFn)
       (NEVER call CreateSkyboxMaterials / CreateScrollingSkyMaterials again after this!)
  -> sceneRuntime.UploadStaticGeometry(instance, gameAssets, fallbackMat, logFn)
  -> sceneRuntime.UploadWorldClusters(instance, logFn)

[Per Frame (Runtime)]
  Before qrStartFrame: if sceneRuntime.HasForceRasterizedSetChanged() -> UploadStaticGeometry
  Inside qrStartFrame .. EditorDrawFrame:
    AdvanceCelestialClock -> UploadSun -> UploadLights
    -> BuildEditorDynamicMeshAreaLights (clipped glow polygons) -> UploadEmissiveLights
    -> StepAndUploadLevelEffects -> UploadParticleSystems -> PopulateDrawFrame
    -> UploadSky -> UploadWorldOverlays -> UploadDynamicDecorations -> UploadDistortions
    -> Host uploads runtime dynamics (*1..*N movers, ResolveDynamicMaterial entities,FX, HUD)
    -> EditorDrawFrame(instance, &drawInfo)

[Play Level VRAM Suspend / Resume (Inside quakerayeditor)]
  Launch game via adapter->buildPlayLevelCommand -> ReleaseGpuResources (frees VRAM & suspends rendering)
  -> On child game exit: RecreatePoolAndSkyMaterials + UploadStaticGeometry + UploadWorldClusters
```

## 3. Host Implementation Contract Matrix

| ID | Sub-Feature / Behavior | SDK Inputs (Exact Calls, Structs & Non-Zero Fields) | SDK Outputs (Drains / Queries) | Host Responsibilities & Common Stub Traps | Tier | Verification Criterion |
|---|---|---|---|---|---|---|
| `ED-01` | Zero-Duplication Shared Compilation (`12` UI-Free Modules) | `QR_EDITOR_ADAPTER_SOURCES`, `QR_EDITOR_ADAPTER_INCLUDE_DIRS`, compile all 12 UI-free `editor/*.cpp` files + single adapter into BOTH `quakerayeditor` and runtime renderer (`editor/` + `Source/Stb` includes) | Identical compiled scene/material/DTAL/YAML code in editor and game | NEVER write a second BSP loader, YAML parser, PBR baker, DTAL clipper, or sky uploader inside the runtime renderer; NEVER put game-specific format hacks inside `QuakeRaySDK/editor/`. | `Required` | `quakerayeditor` and the game runtime compile from the exact same adapter and 12 shared `editor/*.cpp` sources. |
| `ED-02` | Complete `EditorFormatAdapter` Registration, VFS & `extraMapExtensions` | `RegisterEditorFormatAdapter` (`EditorFormatAdapter`: `extraArchiveExtensions`, `extraMapExtensions`, `extraModelExtensions`, `extraBaseGameDirs`, `extraModConfigFiles`, `extraModSubdirs`, `defaultLightModels`, `modDirectoryDescription`, `canLoadBspMemory`, `loadBspSceneMemory`, `canLoadPreviewModel`, `loadPreviewModel`, `shouldHideModelCatalogEntry`, `postProcessModelCatalog`, `resolveModelMaterialPrefix`, `findDefaultPreviewModelIndex`, `loadExternalImageRgba`, `populateMaterialDefaults`, `populateEffectCatalog`, `buildPlayLevelCommand`, `extractBspLightsMemory`, `collectSceneColliders`, `findDefaultGameDir`), `EditorAssetSource::SetVfsCallbacks` | Unified archive + loose + non-BSP map discovery (`.bsp`, `.proc`, etc.) | Populate `extraMapExtensions` for non-`.bsp` map engines (e.g. `{ ".proc" }` in Doom 3) so `quakerayeditor` discovers and opens maps; implement `findDefaultGameDir` to locate Steam/local installs automatically and deduplicate mod folders; guard `loadExternalImageRgba` / VFS against reading directory paths as files (`Is a directory` crash). | `Required` | Standalone editor finds Steam game dir automatically, lists deduplicated mods/maps (including `extraMapExtensions`), and matches runtime VFS resolution. |
| `ED-03` | Exact `EditorSceneRuntime` Map-Load & Per-Frame Sequence | `DestroyGpuResources` -> `LoadBspSceneMemory` (`includeInlineSubmodels = false` in runtime) -> `materials.Rebuild` -> `ApplySceneRenderDefaults` -> `ApplyMaterialsDocuments(..., &gameAssets)` -> `ApplyDecorationsDocument` -> `ApplyConfigText` -> `ApplyLevelDocument` -> `CreateTextureMaterials` -> `UploadStaticGeometry` -> `UploadWorldClusters`; per-frame `Upload*` + `PopulateDrawFrame` + `EditorDrawFrame` | Single Quake-unit -> meter boundary & leak-free skybox/pool lifecycle | **Three classic traps:** (1) Calling `CreateSkyboxMaterials()` after `CreateTextureMaterials()` leaks 6 materials; (2) Leaving `includeInlineSubmodels = true` in runtime duplicates doors; (3) Omitting `&gameAssets` in `ApplyMaterialsDocuments` skips `populateMaterialDefaults` on non-world textures! | `Required` | Static geometry, light, and material counts match 1-to-1 between `quakerayeditor` and runtime with zero leaked materials. |
| `ED-04` | All 5 Authored Session Configs & `NONE` Clear Round-Trips | Load base + mod `qray.materials.yaml`, `qray.lights.yaml` (`qray_lights:` + `<level>: {sky, fog, lights, effects, particle_emitters, vector_fields, local_volumes, surfaces, overlays}`), `qray.models.yaml`, `qray.dismember.yaml`, `config.cfg` (`+ extraModConfigFiles`) | `ReapplyGeneratedLights()`, preserved explicit `NONE` / `gloss_enabled: false` / deleted-light states | Honor explicit `texture_normals: NONE`, `texture_height: NONE`, `texture_gloss: NONE`, `texture_emissive: NONE`, and `gloss_enabled: false` clear flags (`EditorMaterialEntry::clearDefault*`) so cleared adapter defaults do not resurrect on reload; prevent archived user `CVAR_ARCHIVE` configs from stomping authored `config.cfg`. | `Required` | Saving edits or clearing default PBR maps in `quakerayeditor` round-trips identically on next editor/game reload across all 5 files. |
| `ED-05` | Surface Faces, Islands & Per-Group Material/DTAL Overrides | Populate `EditorSurface::faces` (`EditorSurfaceFace`: `normal`, `cluster`, `positions`, `texCoords`, `instanceTag`) + `EditorSurface::noMarks` in adapter | `BuildEditorSceneSurfaceIslands`, `BuildEditorSurfaceFaceKey`, `ReadEditorLevelSurfacesYaml`, `MergeEditorLevelSurfacesYaml` (`<level>: surfaces:` & `EditorSurfaceGroup`) | Leaving `EditorSurface::faces` empty breaks viewport triangle picking, surface island construction, per-group material overrides, and per-island `enabled: false` / `dtal: false` persistence! | `Required` | Selecting, grouping, overriding materials, or disabling surface islands in `quakerayeditor` reproduces 1-to-1 in runtime. |
| `ED-06` | Overlay Categories, `Unmatte`/`Screen` Modes & Instance Tints | Populate `EditorOverlayCategory`, `EditorOverlayBlendMode` (`Alpha`, `Additive`, `Modulate`, `UnmatteBlack`, `UnmatteWhite`, `Screen`), and `EditorOverlaySurface::instanceColor[3]` / `hasInstanceColor` / `instanceTag` in adapter | `SplitEditorSceneOverlayInstances`, `EditorSceneRuntime::UploadWorldOverlays` (`<level>: overlays:`) | Preserve per-entity `_color` / `shaderParm` tints in `instanceColor` so sibling decals keep distinct colors; route both world overlays and `force_rasterize` surfaces through `UploadWorldOverlays`. | `Required` | Categorized, unmatted, screen-blended, and tinted decals match 1-to-1 between editor and game. |
| `ED-07` | Persistent Dynamic Material Cache & Clipped Dynamic Mesh DTAL | `sceneRuntime.ResolveDynamicMaterial`, `dynMat.emitRayOnly`, `BuildEditorDynamicMeshAreaLights` (glow-polygon UV clipping into `UploadEmissiveLights`) | Cached `EditorDynamicMaterialResult` & clipped dynamic area lights | **NEVER** call `sceneRuntime.dynamicMaterialBakes.BeginPass()` / `EndPass()` per frame in the runtime host (evicts cached dynamic `QrMaterial` handles on frame 2!); feed world-space host-unit vertices and disjoint `nextUniqueId` into `BuildEditorDynamicMeshAreaLights`. | `Conditional` | Characters/weapons honor `qray.materials.yaml` overrides and clipped emissive glow lights across frames 2+ without flicker or crashes. |
| `ED-08` | Decorative Props, Multi-Part Models & Collision Preview | `ApplyDecorationsDocument` (`qray.models.yaml`), `UploadDynamicDecorations`, adapter `canLoadPreviewModel`, `loadPreviewModel`, `shouldHideModelCatalogEntry`, `postProcessModelCatalog`, `resolveModelMaterialPrefix`, `findDefaultPreviewModelIndex`, `collectSceneColliders` | Multi-part model preview, placed props & editor collision wireframes | Validate MD3/model indices against bounds, hide split companions (`*01.mdl`, `_head` sub-parts where appropriate) via `shouldHideModelCatalogEntry`, and implement `collectSceneColliders` so editor collision debug (`v0.91.0`) shows accurate map/clip colliders. | `Conditional` | Placed props and Model Editor previews load all skins/tags cleanly and match in-game rendering. |
| `ED-09` | `Play Level` Launch & Automatic Editor VRAM Release (`v0.93.1`) | Implement `EditorFormatAdapter::buildPlayLevelCommand` (`EditorPlayLevelRequest` -> `EditorLaunchCommand`: `executable`, `workingDirectory`, `arguments`, `envOverrides`); `EditorSceneRuntime::ReleaseGpuResources` & `RecreatePoolAndSkyMaterials` | Zero dual-VRAM exhaustion while testing levels from editor | Populate exact mod arguments, map name, camera spawn/teleport coordinates, and `SDL_VIDEODRIVER=x11` (on Wayland) in `buildPlayLevelCommand`; `EditorApp` automatically suspends rendering and calls `ReleaseGpuResources` while the child game runs, then restores via `RecreatePoolAndSkyMaterials`. | `Required` | Clicking `Play Level` frees editor GPU VRAM, launches the game at the editor camera pose without OOM/device-lost, and restores the editor on exit. |
| `ED-10` | Per-Map AI PBR Synthesis (`quakeray_ai_worker`), Provenance & Parity Tests | Stage `quakeray_ai_worker` (`-DQR_GGML_SOURCE_DIR=...`) next to `quakerayeditor`; manual-only generation trigger; per-map generation checkboxes, separate prompts, direct normal synthesis & provenance (`v0.94.0`); headless `QR_STATIC` parity test | Verified 1-to-1 static geo/light/material counts & safe out-of-process AI bakes | Never auto-trigger AI inference on tab switch or dialog open; write an automated headless parity test asserting that loading a map through `EditorSceneRuntime` yields identical static geometry, DTAL, and material counts in editor and runtime builds. | `Optional` | Per-map AI generation runs out-of-process on explicit user click with provenance tracking, and headless parity tests pass in CI. |
| `ED-11` | Adapter Default PBR Maps & Deferred GPU Pool Materials (`PR #7`) | `EditorFormatAdapter::populateMaterialDefaults`, `EditorTexture` (`defaultBaseTexture`, `defaultNormalTexture`, `defaultHeightTexture`, `defaultGlossTexture`, `defaultEmissiveTexture`, `defaultOverlayTexture`, `gpuPoolDeferred`), `EditorSceneRuntime::DefaultMaterialParamsFor(name, &assets)`, `ResolveOrLoadTexture(instance, assets, name, /*createGpuPoolMaterial=*/false)` | Native engine `.mtr`/`.shader` bump/specular/height maps active before YAML overrides without exhausting `4096` GPU material slots | Populate `populateMaterialDefaults` in engines with native normal/specular/height scripts (Doom 3 `.mtr`, Quake 4, source PBR packs) so adapter defaults seed static world, model viewer, dynamic models, and decorations **before** `qray.materials.yaml` overrides (even when `usesExternalLightingModel == false`); keep bake-only side maps (`_local`, `_s`, `_h`) on deferred GPU pool creation (`createGpuPoolMaterial = false`). | `Required` | Native engine normal/height/gloss maps appear automatically out of the box, respect YAML `NONE` clears, and do not waste GPU material slots on bake-only textures. |

## 4. Copy-Paste Minimal Wiring Snippets

### Complete `EditorFormatAdapter` Registration Skeleton (`editor/Scene.h`)

```cpp
#include "Scene.h"

void RegisterMyGameEditorAdapter()
{
    EditorFormatAdapter adapter = {};
    adapter.extraArchiveExtensions = { ".pk3", ".pk4" };
    adapter.extraMapExtensions     = { ".proc" }; // Needed when maps are not .bsp!
    adapter.extraModelExtensions   = { ".md5mesh", ".md3", ".ase", ".lwo" };
    adapter.extraBaseGameDirs      = { "base", "d3xp" };
    adapter.extraModConfigFiles    = { "DoomConfig.cfg" };
    adapter.modDirectoryDescription = "Select game or mod directory (e.g. base, d3xp)";

    adapter.findDefaultGameDir          = &MyGame_FindSteamOrLocalBaseDir;
    adapter.canLoadBspMemory            = &MyGame_CanLoadMapMemory;
    adapter.loadBspSceneMemory          = &MyGame_LoadMapSceneMemory; // Populates faces, overlays, clusters!
    adapter.extractBspLightsMemory      = &MyGame_ExtractMapLightsMemory;
    adapter.collectSceneColliders       = &MyGame_CollectSceneColliders;
    adapter.canLoadPreviewModel         = &MyGame_CanLoadPreviewModel;
    adapter.loadPreviewModel            = &MyGame_LoadPreviewModel;
    adapter.shouldHideModelCatalogEntry = &MyGame_ShouldHideCatalogModel;
    adapter.postProcessModelCatalog     = &MyGame_PostProcessModelCatalog;
    adapter.resolveModelMaterialPrefix  = &MyGame_ResolveModelMaterialPrefix;
    adapter.findDefaultPreviewModelIndex = &MyGame_FindDefaultPreviewModelIndex;
    adapter.loadExternalImageRgba       = &MyGame_LoadExternalImageRgba;
    adapter.populateMaterialDefaults    = &MyGame_PopulateMaterialDefaults; // Fills defaultNormal/Height/GlossTexture!
    adapter.buildPlayLevelCommand       = &MyGame_BuildPlayLevelCommand;

    RegisterEditorFormatAdapter(adapter);
}
```

## 5. Critical Invariants, Forbidden Shortcuts & No-Op Fields

- **FORBIDDEN:** Implementing a parallel static map, YAML, material-bake, or DTAL loader in the game runtime instead of sharing `EditorSceneRuntime` + the single `EditorFormatAdapter`.
- **FORBIDDEN:** Calling `CreateSkyboxMaterials()` or `CreateScrollingSkyMaterials()` after `CreateTextureMaterials()`.
- **FORBIDDEN:** Calling `sceneRuntime.dynamicMaterialBakes.BeginPass()` / `EndPass()` per frame in the game runtime.
- **FORBIDDEN:** Leaving `EditorSurface::faces` unpopulated or dropping `EditorOverlaySurface::instanceColor`.
- **FORBIDDEN:** Passing `createGpuPoolMaterial = true` when loading bake-only normal/height/gloss side-textures (wastes the `4096` `QrMaterial` pool ceiling on large Doom 3 / Q3 maps).

## 6. Reference Host Files & Cross-Engine Notes

- **Reference SDK & Quake host files:**
  - Note: `QuakeRay` (Quake 1 / id Tech 1) parses `BSP29`/`BSP2` natively inside `renderer/editor/Scene.cpp` rather than through an external `EditorFormatAdapter`; see `Quake/r_world.c`, `Quake/rt_material.c`, `Quake/rt_dtal_groups.c`, `Quake/qr_spatial_adapter.cpp`, `renderer/editor/EditorSceneRuntime.cpp`, `renderer/editor/EditorApp.cpp`, and `renderer/editor/EditorMultiSelectTests.cpp` for the normative `EditorSceneRuntime` call order and `EditorFormatAdapter` unit tests.
- **External `EditorFormatAdapter` hosts (id Tech 2 / GoldSrc / id Tech 3 / RtCW / id Tech 4):**
  - Keep 100% of `.bsp` / `.proc` / `.wal` / `.wad` / `.shader` / `.mtr` / `.md2` / `.md3` / `.mdc` / `.md5mesh` decoding inside the host repository's `<Game>EditorAdapter.*` files, wire `populateMaterialDefaults` + `extraMapExtensions` where applicable, and add a host `QR_STATIC` parity test comparing editor vs runtime static counts.

## 7. Agent Audit Template

Evaluate every row in Section 3 against the target host codebase and assign exactly one status per ID (every `PASS` MUST cite exact `file:line` evidence):
- **`PASS`**: Single shared `EditorSceneRuntime` + `EditorFormatAdapter` compiles into both targets with live VFS, all 5 YAML configs, `faces`, `instanceColor`, `populateMaterialDefaults`, and `buildPlayLevelCommand`.
- **`PARTIAL`**: Shared runtime is used, but `faces`, `populateMaterialDefaults`, `extraMapExtensions`, `&gameAssets` on `ApplyMaterialsDocuments`, or `buildPlayLevelCommand` is missing.
- **`STUB`**: Parallel host static loader bypasses `EditorSceneRuntime`, or adapter callbacks return empty dummy data.
- **`MISSING`**: Shared editor runtime / adapter is not wired in a host expected to support `quakerayeditor`.
- **`N/A`**: Pure `Mode A` C ABI host without `quakerayeditor` integration, or optional row (`ED-07`, `ED-08`, `ED-10`).

```markdown
| ID | Status | Host Files / Symbols (`file:line`) | Gap / Evidence |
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
| `ED-11` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
```
