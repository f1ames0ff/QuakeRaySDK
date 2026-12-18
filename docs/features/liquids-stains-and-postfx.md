# Feature Checklist: Surface Stains, Liquid Waves, ScreenLiquids & Post-Effects

> **Parent Guide:** [../agent-integration-guide.md](../agent-integration-guide.md) | **API Headers:** `Include/qray/qray.h`, `Include/qray/effects_policy.h` | **SDK Scope:** `qray::renderer` | **SDK Version:** `0.93.0` (`QR_API_VERSION 1.12.0000`)

## 1. Scope & Applicability

- **What this feature provides:** Persistent PBR surface stains (blood, acid, water, lava, scorch), interactive liquid splashes & wave impulses (plunges and wakes), submerged underwater atmosphere & media refraction, automated/managed `ScreenLiquids` camera droplets, world-space distortion primitives (feeding reactive masks), canonical tonemapping/bloom policy, and gameplay/cinematic post-effects.
- **Applies to:** Any host engine with combat impacts, water/acid/lava volumes, underwater camera immersion, heat haze/shockwaves, or HDR tonemapping/post-processing.
- **Mandatory vs. optional rule:** Tonemapping/bloom configuration aligned with `effects_policy.h` (`LIQ-09`) is `Required`; stains, splashes, waves, submerged media, `ScreenLiquids`, distortions, and secondary post-effects are `Conditional` / `Optional` wherever the host engine has matching liquids/FX.

## 2. Lifecycle & Call Order

```text
[Map Load / Respawn]
  qrClearSurfaceStains -> qrResetScreenLiquids -> qrUploadDistortions(instance, 0, nullptr)
  -> Load canonical defaults from qrGetDefaultEffectsSettings() (Include/qray/effects_policy.h)

[Gameplay Events (on hit / splash / wade / footstep)]
  Blood/Acid/Scorch hit -> qrStampSurfaceStain (or GPU particle QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT)
  Close-range blood/acid hit -> qrAddScreenLiquidSplash
  Entity enters/wades liquid -> qrSpawnLiquidSplash + qrAddLiquidWaveImpulse (RING_BIT / WAKE_BIT)

[Per Frame (before qrDrawFrame)]
  Query camera liquid contents -> QrDrawFrameReflectRefractParams::typeOfMediaAroundCamera (WATER / ACID / VACUUM)
  -> Populate QrDrawFrameTexturesParams::surfaceStainWetReflections (QR_TRUE for PBR normal-mapped wet film)
  -> Populate QrDrawFramePostEffectsParams:
       pUnderwater, pScreenLiquids (FROZEN_BIT while paused/photocam, IGNORE_CAMERA_MEDIA_BIT on lava/preview),
       pDistortion + qrUploadDistortions(count <= 64), pBloom, pColorGrading, pMotionBlur, pGameplayFeedback, etc.
  -> (ONLY if QR_SCREEN_LIQUIDS_DISABLE_GPU_PARTICLE_HITS_BIT is set) qrConsumeGpuParticleScreenHits
  -> qrDrawFrame
```

## 3. Host Implementation Contract Matrix

| ID | Sub-Feature / Behavior | SDK Inputs (Calls & Non-Zero Fields) | SDK Outputs (Drains / Queries) | Host Responsibilities & Common Stub Traps | Tier | Verification Criterion |
|---|---|---|---|---|---|---|
| `LIQ-01` | Persistent Surface Stains (`RhiSurfaceStainPass`) | `qrStampSurfaceStain` (metric `position`/`radius`, unit `normal`, `velocity` m/s, linear `color`, `opacity`/`wetness`/`heat`, `QrSurfaceStainKind`, non-zero `seed`), `qrClearSurfaceStains`, `QrGeometryUploadInfo::stainObjectId`, `pTexturesParams->surfaceStainWetReflections`, `QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT` | `qrGetSurfaceStainStats` (`activeTiles`, `maxTiles = 1024`) | Clear stains on map reload/reset; populate stable non-zero `stainObjectId` on moving doors/monsters/entities that should retain local stains as they move; set `surfaceStainWetReflections = QR_TRUE` when PBR normal maps exist; leave non-zero `seed` on direct stamps. | `Conditional` | Blood, acid, water, lava, and scorch stains accumulate cleanly, gleam wetly under lights, move with dynamic `stainObjectId` objects, and reset cleanly between levels. |
| `LIQ-02` | Interactive Liquid Splashes | `qrSpawnLiquidSplash` (`medium`: `WATER`/`SLIME`/`LAVA`, metric surface `origin`, unit `normal`, velocity m/s, `cluster`, `sizeScale`, `impactEnergy`, `QrLiquidSplashFlagBits`), or `qrBuildLiquidSplashBursts` | Burst particles + optional waves/stains | Detect liquid surface crossing (players, monsters, ragdolls, gib chunks, grenades/rockets) on host and pass exact surface hit origin in **meters** (not underwater belly position); respect `QR_LIQUID_SPLASH_DISABLE_*` flags as needed. | `Conditional` | Jumping into water/acid/lava or dropping corpses/projectiles triggers size-scaled misty/liquid splashes cleanly on the water plane. |
| `LIQ-03` | Interactive Liquid Wave Impulses | `qrAddLiquidWaveImpulse` (metric `position`, `velocity` m/s, `radius > 0`, `strength`, `medium`, `RING_BIT` / `WAKE_BIT`) | Dynamic 128-tile normal/displacement liquid ripples | Emit `RING_BIT` on plunge/explosion impacts near water surfaces and throttled `WAKE_BIT` while entities wade/swim through liquid; convert `position`, `velocity`, and `radius` to **meters** (`radius > 0`). | `Conditional` | Water/slime surfaces ripple outward radially on plunges/explosions and trail V-wakes behind swimming entities/projectiles. |
| `LIQ-04` | Camera Submerged Media State | `QrDrawFrameReflectRefractParams::typeOfMediaAroundCamera` (`QR_MEDIA_TYPE_WATER`, `QR_MEDIA_TYPE_ACID`, `QR_MEDIA_TYPE_VACUUM`) | Underwater refraction, absorption, automatic `ScreenLiquids` emerge detection | Update `typeOfMediaAroundCamera` every frame from camera origin/eye contents; never leave stuck on `WATER` after noclip/teleporting to dry ground; map non-water optical liquids safely. | `Conditional` | Submerging tints/refracts the world cleanly; surfacing transitions immediately and arms water condensation/droplets. |
| `LIQ-05` | Underwater Atmosphere Post-Effect | `QrDrawFramePostEffectsParams::pUnderwater` (`QrPostEffectsUnderwaterParams`: `isActive`, `murkIntensity` `[0..2]`, `murkDensity` `[0..3]`, `blurStrength` `[0..2]`, `particleIntensity` `[0..2]`, `particleDensity` `[0..2]`) | Lit underwater murk, suspended particles & depth blur | Wire canonical defaults from `effects_policy.h` (`QR_DEFAULT_UNDERWATER_*`); guard against NaN/negative scales; only activate when submerged (or configured by host). | `Conditional` | Underwater view shows smooth depth murk, suspended flecks, and distance blur rather than crystal-clear air visibility. |
| `LIQ-06` | Managed `ScreenLiquids` (Surface Drops & Combat Splashes) | `QrDrawFramePostEffectsParams::pScreenLiquids`, `qrAddScreenLiquidSplash`, `qrTriggerScreenLiquidEmerge`, `qrResetScreenLiquids`, `QR_SCREEN_LIQUIDS_FROZEN_BIT`, `QR_SCREEN_LIQUIDS_IGNORE_CAMERA_MEDIA_BIT` | `qrGetScreenLiquidsStatus` (`waterEmergeActive`, `acidEmergeActive`, active drop counts) | Set `FROZEN_BIT` when paused / PhotoCam / Observer frozen so droplets don't evaporate while paused; set `IGNORE_CAMERA_MEDIA_BIT` inside lava/menus so lava doesn't trigger fake water emerge droplets; pass positive intensities (setting `water/blood/acidIntensity = 0` disables visible output!); call `qrResetScreenLiquids` on respawn/map change. | `Conditional` | Emerging from water/acid leaves trickling meniscus drops, nearby hits splatter blood/acid droplets synced to camera gravity, and respawning clears the visor. |
| `LIQ-07` | Manual GPU Particle Screen-Hit Consumption | Set `QR_SCREEN_LIQUIDS_DISABLE_GPU_PARTICLE_HITS_BIT` **only if** host consumes hits itself -> call `qrConsumeGpuParticleScreenHits` every frame | `QrGpuParticleScreenHits` (`bloodHits`, `acidHits`) | Do **not** set `DISABLE_GPU_PARTICLE_HITS_BIT` unless host explicitly polls `qrConsumeGpuParticleScreenHits` and acts on it — otherwise GPU blood/acid drops hitting the camera are silently discarded! | `Optional` | Either `ScreenLiquids` spawns screen hits automatically or host polls non-zero counts cleanly without dropped hits. |
| `LIQ-08` | World Distortions & Reactive Upscaler Mask | `qrUploadDistortions(instance, count, pPrimitives)` (`<= QR_MAX_DISTORTION_PRIMITIVES = 64`, `HEAT_HAZE`/`SHOCKWAVE`/`VORTEX`/`HEAT_BOX` in **meters**), `QrDrawFramePostEffectsParams::pDistortion` | Spatial refractive warps + FSR 3.1/TAAU reactive mask | Convert `position`, `axis` (box half-extents), `radius`, `height` to meters; re-upload per frame and pass `count = 0` explicitly when no distortions are active so old frames don't linger. | `Conditional` | Rockets, teleporters, lava/fire plumes, and shockwaves bend background pixels without FSR ghosting artifacts. |
| `LIQ-09` | Canonical Tonemapping, Bloom & `effects_policy.h` Alignment | `QrDrawFrameInfo::pTonemappingParams` (`QR_TONEMAP_MODE_Q2RTX` default), `pBloomParams` / `postEffectParams.pBloom`, `qrGetDefaultEffectsSettings()` | HDR exposure, filmic curve & HDR bloom | Source slider defaults, min/max bounds, and canonical `Q2RTX` Filmic Reinhard curves from `Include/qray/effects_policy.h` rather than stale hardcoded engine defaults; preserve `disableEyeAdaptation` toggle if needed. | `Required` | Default exposure and bloom match SDK/editor calibration without crushed blacks or blown-out whites. |
| `LIQ-10` | Gameplay Feedback & Cinematic Post-Effects | `pGameplayFeedback`, `pColorGrading`, `pMotionBlur`, `pNearDof`, `pSharpen`, `pVignette`, `pFilmGrain`, `localExposure` | `qrGetComposePostGpuTimings` | Wire desired post blocks cleanly with canonical ranges from `effects_policy.h`; remember `QrPostEffectCRT` (`pCRT`) and `QrPostEffectsLensFlareParams` (`pLensFlare`) were removed in `1.08.0000`/`1.12.0000`. | `Optional` | Damage/liquid feedback, color grading, motion blur, and near-DoF behave smoothly and report valid compose timings. |

## 4. Common Partial / Stub Failure Modes

- **`LIQ-01` (Stuck/Stale Stains on Moving Doors or Matte Wetness):** Leaving `stainObjectId == 0` on moving brush submodels leaves decals smeared in world space; leaving `surfaceStainWetReflections == 0` keeps stains flat-matte even on PBR wet materials.
- **`LIQ-06` (Fake Water Droplets on Lava or Frozen Drops Draining in Pause):** Omitting `QR_SCREEN_LIQUIDS_IGNORE_CAMERA_MEDIA_BIT` in lava or omitting `QR_SCREEN_LIQUIDS_FROZEN_BIT` in pause/PhotoCam breaks immersion; omitting `qrResetScreenLiquids` leaves dead player blood on respawn.
- **`LIQ-07` (Silently Dropped Screen Hits):** Setting `QR_SCREEN_LIQUIDS_DISABLE_GPU_PARTICLE_HITS_BIT` without actually polling `qrConsumeGpuParticleScreenHits` every frame loses particle-driven screen splatter.
- **`LIQ-09` (Divergent Tonemapping Curve):** Hardcoding legacy Reinhard or stale exposure defaults instead of `QR_TONEMAP_MODE_Q2RTX` / `qrGetDefaultEffectsSettings()` skews host lighting vs `quakerayeditor`.

## 5. Reference Host & Cross-Engine Notes

- **Reference host (Quake / id Tech 1):** See `Quake/view.c`, `Quake/r_fluid_fx.c`, `Quake/r_gpu_part.c`, `Quake/rt_distortions.c`, and `Quake/rt_effects.c` for submerged media detection, `ScreenLiquids` flags, stain wetting, liquid plunge/wake detection, and canonical `effects_policy.h` wiring.
- **Cross-engine adaptations (id Tech 2 / GoldSrc / id Tech 3 / id Tech 4 / custom):**
  - Check native engine liquid contents (`CONTENTS_WATER` / `SLIME` / `LAVA`) inside player physics/move code and entity water-transition hooks (`waterlevel` changes) so splashes, wakes, and emerge droplets fire reliably even in multiplayer/demos.

## 6. Agent Audit Template

Evaluate every row in Section 3 against the target host codebase and assign exactly one status per ID:
- **`PASS`**: All SDK inputs are wired with real non-stub values, all SDK outputs/drains are consumed, and host responsibilities hold across all game modules/expansions.
- **`PARTIAL`**: Core call exists, but one or more fields, pause/respawn flags, metric conversions, or surface filters are missing.
- **`STUB`**: API call is present only as a placeholder (e.g., hardcoded `QR_MEDIA_TYPE_VACUUM`, zeroed intensity, missing `stainObjectId` / `ResetScreenLiquids`).
- **`MISSING`**: Feature is not wired in the host at all.
- **`N/A`**: Explicitly inapplicable to this engine/game (only valid for `Conditional` / `Optional` rows with justification).

```markdown
| ID | Status | Host Files / Symbols | Gap / Evidence |
|---|---|---|---|
| `LIQ-01` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `LIQ-02` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `LIQ-03` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `LIQ-04` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `LIQ-05` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `LIQ-06` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `LIQ-07` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `LIQ-08` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `LIQ-09` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `LIQ-10` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
```
