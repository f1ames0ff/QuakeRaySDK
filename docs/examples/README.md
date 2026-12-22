# Reference Host Adaptation Examples (QuakeRay / id Tech 1)

> **Normative contracts:** [../agent-integration-guide.md](../agent-integration-guide.md) | [../README.md](../README.md) | [../features/physics-and-dismemberment.md](../features/physics-and-dismemberment.md) | [../features/particles-fx-and-decals.md](../features/particles-fx-and-decals.md) | [../features/liquids-stains-and-postfx.md](../features/liquids-stains-and-postfx.md) | [../features/spatial-audio.md](../features/spatial-audio.md)

These documents capture the exact, production-tuned implementation of physics, weapon impacts, liquid blood, surface stains, explosions, volumetric smoke, refractive distortions, spatial audio, ambient sound routing, and EFX reverberation from the **QuakeRay** reference host (id Tech 1). Use them alongside the normative checklists under [`../features/`](../features/build-packaging-and-assets.md) when porting `QuakeRaySDK` to another host engine (Quake II, Half-Life / GoldSrc, Quake III, RtCW, Doom 3, or a custom C/C++20 engine) so you can reproduce the exact same look, sizing, lighting response, acoustics, and combat feel.

> **Version note:** Host parameter values were verified against the QuakeRay reference host (`Quake/*.c`, `Quake/*.cpp`) and `QuakeRaySDK` `0.94.1` (`Include/qray/`, `Source/`). Host file paths are shown as inline code spans because they live outside this SDK repository.

---

## Example Guides

| Guide | Covers | Paired Normative Checklist |
|---|---|---|
| [ragdoll-and-dismemberment.md](ragdoll-and-dismemberment.md) | Jolt ragdoll initialization, weapon callbacks, world/liquid filtering, pre-death live pose caching, 3-way kill planner, severed meat caps, dynamic + frozen chunks, wall-pinning, corpse shooting, and explosions | [../features/physics-and-dismemberment.md](../features/physics-and-dismemberment.md) |
| [weapon-impacts-and-decals.md](weapon-impacts-and-decals.md) | G-Buffer PBR decals (`qrUploadDecal`), procedural pixel-art scorch/wound textures, moving-brush anchoring, explosion multi-plane blasts, continuous lightning sweep burns, pinned 3D nails, and GPU impact bursts | [../features/particles-fx-and-decals.md](../features/particles-fx-and-decals.md) |
| [blood-and-surface-stains.md](blood-and-surface-stains.md) | Dual-layer liquid blood (`QR_GPU_PARTICLE_RENDER_LIQUID`), shatter-on-collision droplets, blood streams, gib trails, visor screen hits, underwater blood clouds, and sparse-tile GPU surface stains | [../features/liquids-stains-and-postfx.md](../features/liquids-stains-and-postfx.md) |
| [combat-vfx-smoke-and-distortions.md](combat-vfx-smoke-and-distortions.md) | Multi-layer explosions, volumetric/legacy smoke, barrel heat wisps and glow, shockwaves, vortices, rocket wake heat haze, interactive liquid splashes, and the unified combat event matrix | [../features/particles-fx-and-decals.md](../features/particles-fx-and-decals.md), [../features/liquids-stains-and-postfx.md](../features/liquids-stains-and-postfx.md) |
| [spatial-audio-and-reverb.md](spatial-audio-and-reverb.md) | Neutral HRTF staging, OpenAL Soft setup, ambient channel bypass vs. positional static loops, 13-ray room probe EFX reverberation, bidirectional wall occlusion, underwater filtering, and runtime controls | [../features/spatial-audio.md](../features/spatial-audio.md) |

---

## 1. Metric Boundary Contract (`qr_spatial_adapter.cpp` Pattern)

All public rendering, particle, decal, stain, smoke, and distortion calls in `QuakeRaySDK` operate in **meters (`m`)** and **meters per second (`m/s`)**. In these guides, every value is given in **SDK metric units first**, followed by the original **Quake Units** in parentheses (`1 m = 40 QU`, `metersPerUnit = 0.025f`, `unitsPerMeter = 40.0f`).

Isolate unit conversion inside a single boundary adapter (`Quake/qr_spatial_adapter.cpp` in QuakeRay):

| SDK Call / Field | Scaled by `metersPerUnit`? | Rule |
|---|---|---|
| `qrSpawnParticleBurst` (`QrParticleBurstInfo`): `origin`, `originJitterRadius`, `speedMin`, `speedMax`, `sizeStartMin`, `sizeStartMax`, `spawnBoxHalfExtents`, `stain.radius` | **Yes (`* metersPerUnit`)** | Convert positions, radii, speeds, and sizes to meters / `m/s`. |
| `qrSpawnParticleBurst`: `velocityStretch`, `drag`, `gravityScale`, `restitution`, `friction`, `spinSpeed`, `coneHalfAngleRadians`, `emission` | **No** | Pass through unchanged (dimensionless or already metric/angular). |
| `qrUploadDecal` (`QrDecalUploadInfo::transform`) | **Yes (`* metersPerUnit`)** | Maps local `[-0.5, +0.5]^3` OBB to world meters (basis lengths = box size in `m`, translation = world center in `m`). |
| `qrUploadDistortions` (`QrDistortionPrimitive`): `position`, `radius`, `height` (and `axis` for `HEAT_BOX`) | **Yes (`* metersPerUnit`)** | Convert world positions and extents to meters. |
| `qrSetMediumVolumes` (`QrMediumVolume`): `worldFromLocal` (rows 0..2, cols 0..3), `flowVelocity`, `turbulenceStrength` | **Yes (`* metersPerUnit`)** | `turbulenceFrequency` is **inverse meters (`* unitsPerMeter`)**. |
| `qrUploadRasterizedGeometry` with `QR_RASTERIZED_GEOMETRY_STATE_SMOKE`: vertex `position`, `normal[1]` (size), `smokeNoise.data[3]` (wind speed) | **Yes (`* metersPerUnit`)** | `smokeNoise.data[0..2]` (noise frequencies) are **inverse meters (`* unitsPerMeter`)**. |
| `QR_PhysicsCore_*` | **No (host units)** | Supply `meters_per_unit` once in `QR_PhysicsCore_InitEx`; then pass positions, velocities, hit rays, and world mesh in native host units. |
| `qrAudioCombineRoomHits` / `AL_METERS_PER_UNIT` | **Mixed (`1/32 m/QU` default)** | `qrAudioEfxInit` sets `AL_METERS_PER_UNIT = 1.0f / 32.0f` (override after init if host differs); pass 13-ray probe hit distances in **meters** to `qrAudioCombineRoomHits` and dimensionless `dist_norm` to `qrAudioDistanceAttenuation`. |

---

## 2. SDK GPU Particle Simulation Defaults

Keep these built-in SDK simulation constants in mind when tuning host bursts (`Source/RHI/RhiGpuParticlePass.cpp`):

- **Gravity:** `9.81 m/s^2` (`timeAndGravity[1] = 9.81f`), multiplied per burst by `gravityScale`.
- **Floor rest speed threshold:** `0.22 m/s` (`timeAndGravity[2] = 0.22f`).
- **Default particle pool:** `65,536` primary particles (`DEFAULT_MAX_PARTICLES`) plus `8,192` dedicated shatter-droplet slots (`MAX_SHATTER_POOL`, capped at `maxParticles / 8`).

---

## 3. Strict Per-Frame Upload Order

Submit host FX inside `qrStartFrame` .. `qrDrawFrame` in this exact order (`Quake/gl_rmain.c`):

1. **Surface decals first** (`qrUploadDecal` and clipped raster decals) — **strictly before** fireballs, explosion sprites, and smoke, or dark scorch decals punch black holes through explosions.
2. **World geometry, moving brush entities, dynamic models, and ragdolls** (`qrUploadGeometry`) — tag movable brushes with `QR_GEOMETRY_UPLOAD_RECEIVE_DECALS_BIT` and a stable non-zero `stainObjectId` (`1..4095`).
3. **Volumetric/legacy smoke and particles** (`R_DrawSmoke`, `qrSpawnParticleBurst`, `qrUploadParticleEmitters`).
4. **Distortions, pinned 3D projectiles, and dismembered chunks** (`qrUploadDistortions`, `R_PinnedNails_Upload`, `QR_Physics_UploadChunks`).
5. **Smoke mode and frame draw** (`qrSetSmokeRenderMode` -> `qrDrawFrame`).

---

## 4. Six Critical Porting Pitfalls

1. **Unit scaling mismatch:** Convert **every** position, jitter radius, speed, particle size, stain radius, decal matrix, distortion primitive, medium volume, and smoke size to meters — and **multiply** inverse-meter frequencies (`smokeNoise[0..2]`, `turbulenceFrequency`) by `unitsPerMeter` instead of `metersPerUnit`.
2. **Glowing gray squares in dark rooms:** Never set `QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT` on non-emissive bursts (wall chips, dust, blood, 3D debris, 3D nails). Reserve it strictly for sparks, flashes, and molten cinders/slag.
3. **Underwater blood clouds (`0.94.1+`):** When blood spawns inside liquid, clear `QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT` and `QR_GPU_PARTICLE_FLAG_SHATTER_ON_COLLISION_BIT`, but **keep `burst.stain.kind = QR_SURFACE_STAIN_BLOOD`**. That is how `CmParticleSim.comp.hlsl` detects underwater blood clouds.
4. **Moving doors and lifts:** Set both `QR_GEOMETRY_UPLOAD_RECEIVE_DECALS_BIT` and a unique non-zero `stainObjectId` (`1..4095`) on moving brush entities so projected decals track them and blood stains do not hang frozen in mid-air when a door opens.
5. **Ragdoll physics completeness:** Exclude water, slime, lava, translucent/breakable glass, sky, triggers, and clips from `QR_PhysicsCore_SetWorldMesh`; cache the last **live** pose and previous-frame transform before death; drain all three output queues (`QR_PhysicsCore_PopWallPinEvent`, `QR_PhysicsCore_PopCrushedRagdoll`, `QR_PhysicsCore_PopChunkImpact`) every frame; and render **both** dynamic and frozen chunks plus severed meat caps.
6. **Decal and `ScreenLiquids` ordering:** Upload decals strictly before explosions/smoke, and keep legacy `pWaterDrops = nullptr` and `pScreenDrops = nullptr` whenever `pScreenLiquids` is active.
