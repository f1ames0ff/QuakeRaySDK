# QuakeRaySDK documentation

This is the entry point for every host integrating the renderer. The public
headers under `Include/qray/` and `editor/` remain normative; the **12 feature
checklists under [`docs/features/`](features/build-packaging-and-assets.md)**
define the exhaustive, auditable host implementation contract for every SDK
subsystem.

## Choose a reading path

### AI Agents & Engineers Integrating or Auditing a Host Engine (Start Here)

1. [../AGENTS.md](../AGENTS.md) - repository rules, strict SDK vs. host boundaries, and quality gates.
2. [agent-integration-guide.md](agent-integration-guide.md) - **Master Agent Playbook & Router**: 5-step execution protocol, Mode A vs. Mode B architecture, unified spatial/radiometric unit table, cross-engine adaptation matrix, and symptom router.
3. [features/](features/build-packaging-and-assets.md) - **12 Normative Host Implementation Checklists** (`BLD`, `CORE`, `MAT`, `LGT`, `SKY`, `FX`, `LIQ`, `UPS`, `AUD`, `PHYS`, `ED`, `PROF`) with exact C/C++ symbol matrices, copy-paste minimal snippets, forbidden traps, and `file:line` audit templates.
4. [host-feature-matrix.md](host-feature-matrix.md) - Master Host Audit Scorecard across all 123 check IDs.

### C host or scene-only host (`Mode A`)

1. [features/build-packaging-and-assets.md](features/build-packaging-and-assets.md) & [embedding.md](embedding.md) - build setup, runtime assets, instance creation and frame lifecycle.
2. [features/core-rendering-and-world.md](features/core-rendering-and-world.md) & [api.md](api.md) - mandatory `QrInstanceCreateInfo` / `QrDrawFrameInfo` fields, function groups, and state lifetime.
3. [concurrency.md](concurrency.md) - thread affinity, worker upload lanes, deferred light slots, and blend-order determinism for multithreaded hosts.
4. [spatial-contract.md](spatial-contract.md) - meters, axes and handedness.
5. [host-contract.md](host-contract.md) - adapter boundary and legacy renderer mapping.

### C++ NVRHI host with shared GPU access

1. [gpu-context.md](gpu-context.md) & `CORE-12` in [features/core-rendering-and-world.md](features/core-rendering-and-world.md) - requirements before device creation, ownership and record-only `qrSetGpuFrameHooks` callbacks.
2. [host-driver-contract.md](host-driver-contract.md) - `QraySceneAsset`, frame views/updates, `IQrayHost`, `QraySidecar` and `QraySceneBinding`.

## Complete document map

| Document | Purpose |
|---|---|
| [agent-integration-guide.md](agent-integration-guide.md) | Master Agent Playbook: execution protocol, 12-checklist directory, Mode A/B boundaries, unit conversion cheat-sheet, cross-engine matrix, and symptom router. |
| [features/build-packaging-and-assets.md](features/build-packaging-and-assets.md) | Checklist 1 (`BLD-01`..`BLD-08`): NVRHI patch, CMake options/targets, `QR_STATIC`, and runtime asset deployment. |
| [features/core-rendering-and-world.md](features/core-rendering-and-world.md) | Checklist 2 (`CORE-01`..`CORE-12`): Window/instance, spatial boundary, static/dynamic/*1..*N geometry, UI, portals, upload lanes, GPU/host contracts, teardown. |
| [features/materials-and-optics.md](features/materials-and-optics.md) | Checklist 3 (`MAT-01`..`MAT-10`): PBR textures, layer blend modes, cutouts, video/`animMap`, Relief POM, water/caustics, glass, SSS, overlays. |
| [features/lighting-and-gi.md](features/lighting-and-gi.md) | Checklist 4 (`LGT-01`..`LGT-14`): id Tech 8 GPU GI, stable light `uniqueID`s, LightGrid, ReSTIR + Adaptive ReSTIR, WRC, LightVolume, FinalGather, SSDO, Froxels, `skyVis`. |
| [features/sky-fog-and-atmosphere.md](features/sky-fog-and-atmosphere.md) | Checklist 5 (`SKY-01`..`SKY-08`): Sky tagging, cubemap/raster/procedural Sky Phase 1 & 2, planets, cloud shadows, god rays, metric fog. |
| [features/particles-fx-and-decals.md](features/particles-fx-and-decals.md) | Checklist 6 (`FX-01`..`FX-10`): Decals, sprites, WRC-lit particles, volumetric smoke, GPU bursts/emitters, vector fields, medium volumes, `qray::fx::Runtime`. |
| [features/liquids-stains-and-postfx.md](features/liquids-stains-and-postfx.md) | Checklist 7 (`LIQ-01`..`LIQ-10`): Surface stains, liquid splashes/waves, underwater media/murk, `ScreenLiquids`, distortions, full `effects_policy.h`, post-FX. |
| [features/upscaling-hdr-and-readback.md](features/upscaling-hdr-and-readback.md) | Checklist 8 (`UPS-01`..`UPS-06`): Cross-platform FSR 3 / FSR 4 / DLSS queries, Frame Generation VSync, HDR, non-blocking async readback, path sanitization. |
| [features/spatial-audio.md](features/spatial-audio.md) | Checklist 9 (`AUD-01`..`AUD-10`): Neutral HRTF (`quakeray-neutral.mhr`), OpenAL Soft setup, 13-ray room probe, underwater reverb, wall occlusion, class mixing. |
| [features/physics-and-dismemberment.md](features/physics-and-dismemberment.md) | Checklist 10 (`PHYS-00`..`PHYS-13`): `.qrig`/MD5 rigs, Jolt ragdolls, water/glass world filtering, kinematic crushing, 3-way kill planner, severed caps, corpse hits/blasts, wall-pins. |
| [features/editor-runtime-and-adapter.md](features/editor-runtime-and-adapter.md) | Checklist 11 (`ED-01`..`ED-11`): Shared `EditorSceneRuntime` (12 modules), `EditorFormatAdapter` (`extraMapExtensions`, `populateMaterialDefaults`), 5 YAML files, `Play Level` VRAM release, AI worker. |
| [features/diagnostics-and-profiling.md](features/diagnostics-and-profiling.md) | Checklist 12 (`PROF-01`..`PROF-10`): `qray::profiler`, 6-tab `qray::profiler_overlay`, lock-free worker timings, async transactions, canonical CSV/benchmark dumps. |
| [examples/README.md](examples/README.md) | Reference Host Adaptation Examples (QuakeRay / id Tech 1): concrete metric sizing, upload order, and porting pitfalls. |
| [examples/ragdoll-and-dismemberment.md](examples/ragdoll-and-dismemberment.md) | Example tuning and wiring for Jolt ragdolls, dismemberment, wall-pinning, corpse hits, and blasts. |
| [examples/weapon-impacts-and-decals.md](examples/weapon-impacts-and-decals.md) | Example G-Buffer decal matrices, procedural palettes, explosion blasts, lightning sweeps, pinned 3D nails, and impact bursts. |
| [examples/blood-and-surface-stains.md](examples/blood-and-surface-stains.md) | Example dual-layer liquid blood, shatter droplets, underwater blood clouds, and sparse-tile GPU surface stains. |
| [examples/combat-vfx-smoke-and-distortions.md](examples/combat-vfx-smoke-and-distortions.md) | Example explosions, volumetric smoke, barrel heat, world distortions, liquid splashes, and combat event matrix. |
| [examples/spatial-audio-and-reverb.md](examples/spatial-audio-and-reverb.md) | Example neutral HRTF staging, ambient sound routing, 13-ray room-probe EFX reverb, bidirectional occlusion, underwater filter, and host controls. |
| [host-feature-matrix.md](host-feature-matrix.md) | Master Host Audit Scorecard & fast feature-to-header index. |
| [embedding.md](embedding.md) | First C/C++ integration walkthrough and lifecycle overview. |
| [api.md](api.md) | Public function catalogue, state lifetime, synchronization and error rules. |
| [concurrency.md](concurrency.md) | Host threading contract, worker upload lanes, deferred light slots, and blend-order determinism. |
| [spatial-contract.md](spatial-contract.md) | Meter-valued inputs, axes, handedness and conversion rules. |
| [host-contract.md](host-contract.md) | Host/data boundary, material mapping and classic engine profiles. |
| [host-driver-contract.md](host-driver-contract.md) | `QraySceneAsset`, frame views/updates, `IQrayHost`, `QraySidecar` and `QraySceneBinding`. |
| [gpu-context.md](gpu-context.md) | SDK-owned shared NVRHI/Vulkan device, create-time requirements, resource ownership and frame hooks. |
| [lights-and-sampling.md](lights-and-sampling.md) | Light records, dlights, DTAL, clusters, cascaded light grid and NEE. |
| [gi-and-denoiser.md](gi-and-denoiser.md) | GI, ReSTIR GI, radiance cache, irradiance volumes and denoiser details. |
| [idtech8-architecture.md](idtech8-architecture.md) | GPU lighting pass architecture, descriptor bindings and defaults. |
| [sky-and-atmosphere.md](sky-and-atmosphere.md) | Procedural sky, clouds, atmosphere and cosmic backdrop details. |
| [sun-and-god-rays.md](sun-and-god-rays.md) | Visible solar disc, directional sun and volumetric shaft controls. |
| [editor-parity.md](editor-parity.md) | Standalone editor UI behavior and runtime parity architecture. |

## Contract hierarchy

- `Include/qray/qray.h` and `Include/qray/effects_policy.h` define the normative C ABI, scene transport, and effects/UI policy.
- `Include/qray/host_contract.h` and `Include/qray/gpu_context.h` define the C++20 source-level scene/sidecar and shared NVRHI/Vulkan contracts over that ABI.
- `Include/qray/level_effects.h`, `Include/qray/sprite_effects.h`, `Include/qray/profiler.h`, `Include/qray/profiler_overlay.h`, `Include/qray/audio_*.h`, `Include/qray/rig*.h`, `Include/qray/dismember_preset.h`, `Include/qray/mesh_cut.h`, and `Include/qray/physics.h` define the companion subsystems.
- `editor/EditorSceneRuntime.h` and `editor/Scene.h` (`EditorFormatAdapter`) define the Mode B shared authoring/runtime contract.
