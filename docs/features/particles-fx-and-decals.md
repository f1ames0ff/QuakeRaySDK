# Feature Checklist: Particles, Volumetric Smoke, Vector Fields, Decals & Level FX

> **Parent Guide:** [../agent-integration-guide.md](../agent-integration-guide.md) | **API Headers:** `Include/qray/qray.h`, `Include/qray/level_effects.h`, `Include/qray/sprite_effects.h`, `editor/EditorParticles.h` | **SDK Scope:** `qray::renderer` (+ optional `editor/` shared runtime) | **SDK Version:** `0.94.0` (`QR_API_VERSION 1.12.0000`)

## 1. Scope & Applicability

- **What this feature provides:** Strict separation between ray-traced solids and raster FX, G-buffer PBR decals (`qrUploadDecal`), clipped surface decals, additive/sprite hygiene, lit raster particles & behind-glass proxy gating, 3D volumetric/legacy smoke, persistent GPU physics particles + light-style emitters, 3D vector field volumes, GPU medium volumes, and authored level effects (`qray::fx::Runtime`).
- **Applies to:** Every host spawning combat impacts, decals, smoke, sparks, explosions, emitters, or authored level FX.
- **Mandatory vs. optional rule:** Pipeline separation (`FX-01`) and sprite/exposure hygiene (`FX-04`) are `Required` whenever rendering any FX; GPU particles, volumetric smoke, vector fields, medium volumes, and authored level FX are `Conditional`/`Optional` per feature set.

## 2. Lifecycle & Call Order

```text
[Map Load]
  qrResetGpuParticles -> qrSetMediumVolumes (up to 256 world liquid volumes)
  -> qrCreateVectorField / qrSetVectorFieldVolumes (up to 16 curl/directional/LUT fields)
  -> Sync authored qray::fx::Runtime & particle emitters from qray.lights.yaml

[Per Frame (STRICT UPLOAD ORDER!)]
  1. Surface decals FIRST (clipped raster decals + qrUploadDecal) -- BEFORE explosions/smoke!
  2. World translucent FX / beams / additive shells (qrUploadRasterizedGeometry RENDER_TYPE_DEFAULT)
  3. Lit raster particles (QR_RASTERIZED_GEOMETRY_STATE_PARTICLE [+ PARTICLE_SPRITE] & qrSetParticleProxyGate)
  4. Point particles (qrUploadParticles)
  5. Smoke quads (QR_RASTERIZED_GEOMETRY_STATE_SMOKE -- mutually exclusive with PARTICLE/DEPTH_ONLY!)
  6. Persistent GPU emitters (qrUploadParticleEmitters, merged with fx.Emitters() if using LevelFX!)
     + One-shot impact/muzzle bursts (qrSpawnParticleBurst)
  7. qrDrawFrame

[Map Unload / Teardown]
  qrResetGpuParticles -> qrSetMediumVolumes(0) -> qrSetVectorFieldVolumes(0) -> qrDestroyVectorField
```

## 3. Host Implementation Contract Matrix

| ID | Sub-Feature / Behavior | SDK Inputs (Calls & Non-Zero Fields) | SDK Outputs (Drains / Queries) | Host Responsibilities & Common Stub Traps | Tier | Verification Criterion |
|---|---|---|---|---|---|---|
| `FX-01` | Traced vs Raster vs Point Particle Routing | `qrUploadRasterizedGeometry` (`RENDER_TYPE_DEFAULT`, `BLEND_ENABLE \| DEPTH_TEST`, explicit `blendFuncSrc`/`Dst`); `qrUploadParticles` (`QrParticleUploadInfo`) | Clean ray/raster separation | NEVER send sprites (`.spr`/`.sp2`), beams, lasers, muzzle flashes, or translucent explosion models to `qrUploadGeometry` (creates black cards or refractive glass blocks!); note `QrParticleUploadInfo` has fixed `SRC_ALPHA / ONE_MINUS_SRC_ALPHA` blend. | `Required` | Explosions, beams, flames, and sprites glow/blend cleanly without casting solid dark RT shadows or looking like refractive glass blocks. |
| `FX-02` | G-Buffer PBR Decals (`qrUploadDecal`) | `qrUploadDecal` (`transform` unit box `[-0.5,0.5]^3` in meters, `material`, `opacity` `0->1.0`, `emissiveHeat` `[0..1]`, `QR_DECAL_UPLOAD_DYNAMIC_ONLY_BIT`), `QR_GEOMETRY_UPLOAD_RECEIVE_DECALS_BIT` on dynamic brush movers | Screen-space / G-buffer PBR decal projection | Re-upload active persistent decals each frame in **meters**; use `QR_DECAL_UPLOAD_DYNAMIC_ONLY_BIT` when projecting onto monsters/ragdolls/dynamic models instead of static walls; flag doors/plats with `RECEIVE_DECALS_BIT` if marks should stay on moving brushes. | `Conditional` | PBR scorch/blood/emissive marks modify surface albedo/normal/roughness across static/dynamic geometry as configured. |
| `FX-03` | Clipped Surface Raster Decals & Submission Order | Clip against CPU world triangles (`6-plane` prism), offset along `centroid - vieworg`, upload via `qrUploadRasterizedGeometry` **BEFORE** explosions/sprites/smoke | Proper depth/blend layering | Drop fake engine blob shadows (`markShadow`, `textures/sfx/shadow`); upload **raw untouched RGBA** for darken decals (`ZERO / ONE_MINUS_SRC_COLOR`); use additive `SRC_ALPHA / ONE` for energy scorches (`plasma_mrk`); **submit ALL decals BEFORE explosions** or darken marks punch pitch-black holes through fireballs! | `Conditional` | Scorch/bullet marks wrap corners without diagonal slices, drop fake blob shadows, and explosions glow unbroken in front of wall burns. |
| `FX-04` | Sprite, Additive Shell & HDR Exposure Hygiene | `qrUploadRasterizedGeometry` (`color` linear float multiplier, `color` white/non-zero when `rgbGen identity` has `0` RGBA, camera-left `+left -> u=0`, CCW `{0,1,2,0,2,3}`) | Clean HDR additive & alpha sprites | Scan 32-bit effect sprites (`any(alpha < 250)` -> opaque alpha draws as black box, switch to `ONE / ONE`); clean near-black noise on flat additive sprites ONLY (**never** on `tcGen environment` spheres); NEVER dim 8-bit sRGB textures on CPU before upload; CPU backface-cull closed 3D overlay shells; convert `deformVertexes wave` in local space. | `Required` | No black boxes around fire/projectiles, pickups/armor shells shine smoothly in HDR, and floating numbers/sprites are never horizontally mirrored. |
| `FX-05` | Lit Raster Particles & Behind-Glass Proxy Gate | `QR_RASTERIZED_GEOMETRY_STATE_PARTICLE` (`64`), `QR_RASTERIZED_GEOMETRY_STATE_PARTICLE_SPRITE` (`128`), **non-zero** `smokeLook = {0.0f, directGain, lightGain, lightFloor}`, `qrSetParticleProxyGate`, `reflectRefract.glassParticles` | Radiance-lit raster particles & glass reflections | **Zeroed `smokeLook` trap:** `smokeLook == {0,0,0,0}` makes lit particles **pitch black**! Setting `smokeLook.data[0] > 0.5f` enables false-color debug output! Tag self-lit sparks with `QrVertex::cluster = QR_CLUSTER_NONE` (`~0u`); pair `PARTICLE_SPRITE` + `qrSetParticleProxyGate` + `glassParticles` so behind-glass sprites don't double-draw. | `Conditional` | Raster sparks/blood darken/brighten with surrounding scene GI, and behind-glass particles refract through windows without double-rendering. |
| `FX-06` | 3D Volumetric & Legacy Smoke (`SMOKE`) | `QR_RASTERIZED_GEOMETRY_STATE_SMOKE` (`32`), `qrSetSmokeRenderMode` (`VOLUMETRIC` vs `LEGACY`), `qrSetSmokeWindDirection`, vertex packing (`position` = center m, `texCoord` = `[-1..1]`, `normal` = `{age01, sizeMeters, seed}`, `texCoordLayer1` = `{alpha, density}`, `cluster`), `smokeNoise`, `smokeLook` | `qrGetSmokeRenderMode`, ray-marched volumetric smoke | **Mutual exclusion:** combining `SMOKE` with `PARTICLE`, `PARTICLE_SPRITE`, or `DEPTH_ONLY` throws `QR_WRONG_ARGUMENT`! Sort puffs back-to-front; pass `cluster = QR_CLUSTER_NONE` (`~0u`) on clusterless hosts so `CmSmokeLight` receives sunlight; compute age from spawn time. | `Conditional` | Volumetric smoke volumes march smoothly, receive sun & local lights cleanly, and never fail validation with `QR_WRONG_ARGUMENT`. |
| `FX-07` | GPU Physics Particles (Bursts & Emitters) | `qrSpawnParticleBurst` (`QrParticleBurstInfo` in meters/s, `m`), `qrUploadParticleEmitters` (`QrParticleEmitterInfo` with stable `uniqueID`), `qrResetGpuParticles`, `QrGpuParticleRenderMode` (`SPARK`, `BILLBOARD`, `RETRO_SQUARE`, `DEBRIS_3D`, `LIQUID`, `NAIL_3D`, `GLOW_ORB`), `QrGpuParticleFlagBits`, `lightStyleMode`/`lightStyleIndex` | `qrConsumeGpuParticleScreenHits` (if enabled), GPU `RayQuery` collisions | Convert origin, speeds, sizes, and `spawnBoxHalfExtents` to **meters**; pass `lightStyleIndex = QR_PARTICLE_NO_LIGHT_STYLE` (`~0u`) when unused; keep `uniqueID` stable on `QrParticleEmitterInfo` across frames; reset cleanly on map load/vid_restart; set `SELF_LIT_BIT` vs lit modes accurately. | `Conditional` | Weapon sparks, retro squares, liquid blood/acid, and 3D brass/nails collide against walls, react to lighting/lightstyles, and clear on map reload. |
| `FX-08` | 3D Vector Field Volumes | `qrCreateVectorField` (`.fga` LUT or procedural), `qrSetVectorFieldVolumes(instance, count, pVolumes)` (`<= QR_MAX_VECTOR_FIELD_VOLUMES = 16`, `worldFromLocal` mapping `[-1,+1]^3` -> world **meters**, `intensity`, `maxSpeed`, `axis`), `qrDestroyVectorField` | GPU curl/vortex/wind particle advection | Build `worldFromLocal` in world **meters** cleanly (inverse box scale + rotation + center translation); flag bursts/emitters with `QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT`; clear (`count = 0`) and destroy `QrVectorField` handles on map unload! | `Conditional` | Particles swirl, lift, or blow visibly inside wind/vortex/chimney volumes and cleanup cleanly between maps. |
| `FX-09` | Particle Medium Volumes (`qrSetMediumVolumes`) | `qrSetMediumVolumes(instance, count, pVolumes)` (`<= QR_MAX_MEDIUM_VOLUMES = 256`, `worldFromLocal` `[-1,+1]^3` -> world **meters**, `kind` `AIR`/`WATER`/`SLIME`/`LAVA`/`CUSTOM`, `priority`, `density`, `viscosity`, `quenchStrength`, `hazardStrength`, `flowVelocity` m/s, flags) | Hydrodynamic particle buoyancy, drag, quenching, boiling | Convert bounds and `flowVelocity` to meters; tag particles with `QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT` (plus `EXTINGUISH_IN_LIQUID_BIT` / `POP_ON_LIQUID_EXIT_BIT` / `KILL_ON_LIQUID_ENTRY_BIT`); clear (`count = 0`) on map unload. | `Conditional` | Underwater sparks quench, underwater debris slows & floats/sinks naturally, and acid/lava boils fragile particles. |
| `FX-10` | Authored Level Effects (`qray::fx::Runtime`) | Load `<level>: effects:` (`qray.lights.yaml`) via `qray::fx::Runtime::{Step, Submit, TakeBursts, ShouldHide, ObserveClassicParticle}` | `fx.Emitters()`, `fx.VectorFields()`, distortions | **Merge trap:** `Runtime::Submit()` replaces frame emitter/vector-field buffers — ALWAYS merge host custom emitters/vector fields with `fx.Emitters()` / `fx.VectorFields()` instead of calling `qrUploadParticleEmitters` / `qrSetVectorFieldVolumes` twice and overwriting! Honor `ShouldHide()` on replaced classic sprites/torches. | `Optional` | Authored steam jets, heat haze boxes, and torch/spark replacements work identically in `quakerayeditor` and runtime game. |

## 4. Common Partial / Stub Failure Modes

- **`FX-01` / `FX-03` (Black Holes Inside Explosions or Black Quads):** Submitting translucent fireballs via `qrUploadGeometry`, leaving opaque-alpha sprites on `SRC_ALPHA / ONE_MINUS_SRC_ALPHA`, or uploading darken decals *after* explosion billboards.
- **`FX-05` (Pitch-Black or Neon-Green/Pink Lit Particles):** Passing zeroed `smokeLook` to `QR_RASTERIZED_GEOMETRY_STATE_PARTICLE` (turns particles black) or non-zero `smokeLook.data[0]` (triggers debug false-color mode).
- **`FX-06` (`QR_WRONG_ARGUMENT` Crash on Smoke):** Mixing `SMOKE` with `PARTICLE`, `PARTICLE_SPRITE`, or `DEPTH_ONLY` flags, or omitting `QR_CLUSTER_NONE` on clusterless smoke.
- **`FX-10` (`Runtime::Submit()` Overwrite):** Calling `qrUploadParticleEmitters` with host emitters before or after `qray::fx::Runtime::Submit()` without merging arrays drops one set completely.

## 5. Reference Host & Cross-Engine Notes

- **Reference host (Quake / id Tech 1):** See `Quake/r_gpu_part.c`, `Quake/r_smoke.c`, `Quake/r_part.c`, `Quake/rt_distortions.c`, `Quake/cl_tent.c`, and `Quake/rt_effects_bridge.cpp` for lit particles, `PARTICLE_SPRITE` gating, volumetric smoke packing, `qrSetMediumVolumes` from BSP liquid leaves, vector fields, and `fx::Runtime` emitter merging.
- **Cross-engine adaptations (id Tech 2 / GoldSrc / id Tech 3 / id Tech 4 / custom):**
  - **id Tech 3 / RtCW / id Tech 4:** Convert Q3 polygon sprites/beams (`RT_SPRITE`, `RT_RAIL_CORE`, `RT_LIGHTNING`), `markShadow`, and additive plasma scorches cleanly per `FX-03` & `FX-04`; keep `RETRO_SQUARE` / `SPARK` / `LIQUID` GPU bursts in sync with lighting so retro effects aren't unlit gray blocks.

## 6. Agent Audit Template

Evaluate every row in Section 3 against the target host codebase and assign exactly one status per ID:
- **`PASS`**: All SDK inputs are wired with real non-stub values, all SDK outputs/drains are consumed, and host responsibilities hold across all game modules/expansions.
- **`PARTIAL`**: Core call exists, but one or more flags (`smokeLook`, `RECEIVE_DECALS_BIT`), upload ordering, or unit conversions are missing.
- **`STUB`**: API call is present only as a placeholder (e.g., zeroed `smokeLook`, unmerged emitters, unscaled medium boxes).
- **`MISSING`**: Feature is not wired in the host at all.
- **`N/A`**: Explicitly inapplicable to this engine/game (only valid for `Conditional` / `Optional` rows with justification).

```markdown
| ID | Status | Host Files / Symbols | Gap / Evidence |
|---|---|---|---|
| `FX-01` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `FX-02` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `FX-03` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `FX-04` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `FX-05` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `FX-06` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `FX-07` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `FX-08` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `FX-09` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `FX-10` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
```
