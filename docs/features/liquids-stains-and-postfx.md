# Feature Checklist: Surface Stains, Liquid Waves, ScreenLiquids & Post-Effects

> **Parent Guide:** [../agent-integration-guide.md](../agent-integration-guide.md) | **API Headers:** `Include/qray/qray.h`, `Include/qray/effects_policy.h` | **SDK Scope:** `qray::renderer` | **SDK Version:** `0.94.0` (`QR_API_VERSION 1.12.0000`)

## 1. Scope, Applicability & Mode A vs Mode B Ownership

- **What this feature provides:** Persistent PBR surface stains (blood, acid, water, lava, scorch), interactive liquid splashes and 128-tile wave ripples, camera submerged media refraction & underwater murk/particles, managed `ScreenLiquids` visor droplets, world-space refractive distortions (feeding FSR/TAAU reactive masks), full `effects_policy.h` tonemapping/slider/config-migration alignment, and gameplay/cinematic post-effects.
- **Applies to:** Every host application (`LIQ-09` tonemapping/bloom policy is mandatory for all hosts; liquid/stain/combat rows apply wherever gameplay has matching liquids or impacts).
- **Mode A vs Mode B ownership:**
  - **Mode A (Pure C ABI host):** Host wires all applicable rows directly against `Include/qray/qray.h` and `Include/qray/effects_policy.h`.
  - **Mode B (`EditorSceneRuntime` + `EditorFormatAdapter` host):** `EditorSceneRuntime::PopulateDrawFrame` and `UploadDistortions` populate authored tonemap/bloom/post-effects and level-FX heat distortions, while the **host runtime still owns** combat/movement events (`qrStampSurfaceStain`, `qrSpawnLiquidSplash`, `qrAddLiquidWaveImpulse`, `qrAddScreenLiquidSplash`, `qrClearSurfaceStains`, `qrResetScreenLiquids`), per-frame camera liquid detection (`typeOfMediaAroundCamera`), pause/lava `ScreenLiquids` flags, and host menu slider/tonemap helpers from `Include/qray/effects_policy.h`!

## 2. Lifecycle & Exact Call Order

```text
[Startup / Config Load]
  Seed host cvars/settings from qrGetDefaultEffectsSettings() (Include/qray/effects_policy.h)
  -> Check saved user config with qrIsLegacyExposureMeteringTuple(lowPct, highPct, minLum, maxLum)
       and auto-upgrade legacy (70, 90, 0.02, 1.0) configs to canonical (25, 85, 0.0035, 16.0)!

[Map Load / Player Respawn]
  qrClearSurfaceStains(instance)
  -> qrResetScreenLiquids(instance)
  -> qrUploadDistortions(instance, 0, nullptr)

[Gameplay Events (Hit / Plunge / Wade / Explosion)]
  Surface blood/acid/scorch hit -> qrStampSurfaceStain (or GPU burst QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT)
  Close-range gore/acid splash  -> qrAddScreenLiquidSplash
  Entity crosses liquid plane   -> qrSpawnLiquidSplash + qrAddLiquidWaveImpulse (QR_LIQUID_WAVE_IMPULSE_RING_BIT)
  Entity swims/wades in liquid  -> throttled qrAddLiquidWaveImpulse (QR_LIQUID_WAVE_IMPULSE_WAKE_BIT)

[Per Frame (before qrDrawFrame)]
  Detect camera eye contents -> QrDrawFrameReflectRefractParams::typeOfMediaAroundCamera (WATER / ACID / VACUUM)
  -> Set QrDrawFrameTexturesParams::surfaceStainWetReflections = QR_TRUE
  -> Upload active shockwaves/heat-haze -> qrUploadDistortions(instance, count <= 64, pPrimsInMeters)
  -> Populate QrDrawFramePostEffectsParams:
       pUnderwater, pScreenLiquids (FROZEN_BIT in pause/PhotoCam, IGNORE_CAMERA_MEDIA_BIT in lava/menus),
       pDistortion, pBloom, pColorGrading, pMotionBlur, pGameplayFeedback, pNearDof, pSharpen, pVignette, etc.
       (LEAVE legacy pWaterDrops = nullptr and pScreenDrops = nullptr!)
  -> (ONLY if QR_SCREEN_LIQUIDS_DISABLE_GPU_PARTICLE_HITS_BIT is set) qrConsumeGpuParticleScreenHits
  -> qrDrawFrame
```

## 3. Host Implementation Contract Matrix

| ID | Sub-Feature / Behavior | SDK Inputs (Exact Calls, Structs & Non-Zero Fields) | SDK Outputs (Drains / Queries) | Host Responsibilities & Common Stub Traps | Tier | Verification Criterion |
|---|---|---|---|---|---|---|
| `LIQ-01` | Persistent Surface Stains (`<= 1024` Sparse Tiles) | `qrStampSurfaceStain` (`QrSurfaceStainInfo`: metric `position` & `radius`, unit `normal`, `velocity` m/s, linear `color`, `opacity`, `wetness`, `heat`, `kind`, non-zero `seed`), `qrClearSurfaceStains`, `QrGeometryUploadInfo::stainObjectId`, `QrDrawFrameTexturesParams::surfaceStainWetReflections = QR_TRUE`, `QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT` | `qrGetSurfaceStainStats` (`QrSurfaceStainStats`: `activeTiles`, `maxTiles`) | Call `qrClearSurfaceStains` on map reload; assign a stable non-zero `stainObjectId` to moving doors, lifts, and monsters so stains ride moving geometry instead of smearing in air; pass non-zero `seed`. | `Conditional` | Blood, acid, water, lava, and scorch stains gleam wetly under lights, move with doors/monsters, and clear on map change. |
| `LIQ-02` | Interactive Liquid Splashes | `qrSpawnLiquidSplash` (`QrLiquidSplashInfo`: `medium`, metric water-plane `origin`, unit `normal`, `velocity` m/s, `cluster`, `sizeScale`, `impactEnergy`, flags) or `qrBuildLiquidSplashBursts` | GPU liquid/mist bursts + optional wave/stain coupling; drain auto-detected splashes via `qrConsumeAutoLiquidSplashes` (`QrAutoLiquidSplashEvent`: `position`, `velocity`, `sizeScale`, `impactEnergy`, `medium`) | Detect water-plane crossings on players, monsters, ragdolls, chunks, and projectiles; pass the exact **liquid surface intersection point in meters** (never the deep submerged origin), and drain `qrConsumeAutoLiquidSplashes` each frame to trigger splash audio/FX for SDK-detected crossings. | `Conditional` | Jumping or throwing grenades/corpses into water, acid, or lava spawns scale-appropriate surface splashes. |
| `LIQ-03` | Interactive Liquid Wave Impulses (`128` Tiles) | `qrAddLiquidWaveImpulse` (`QrLiquidWaveImpulseInfo`: metric `position`, `velocity` m/s, metric `radius > 0.0f`, `strength`, `medium`, `QR_LIQUID_WAVE_IMPULSE_RING_BIT` / `QR_LIQUID_WAVE_IMPULSE_WAKE_BIT`) | Dynamic normal/displacement liquid ripples | Emit `RING_BIT` on plunge/blast impacts and throttled `WAKE_BIT` while entities wade or swim; convert `position`, `velocity`, and `radius` (`> 0`) to **meters**. | `Conditional` | Water/acid surfaces propagate radial plunge rings and trailing V-wakes behind wading players and monsters. |
| `LIQ-04` | Camera Submerged Media State | `QrDrawFrameReflectRefractParams::typeOfMediaAroundCamera` (`QR_MEDIA_TYPE_VACUUM`, `QR_MEDIA_TYPE_WATER`, `QR_MEDIA_TYPE_ACID`) | Underwater Snell refraction, absorption & automatic `ScreenLiquids` emerge trigger | Query point contents at the active camera eye position every frame; reset to `QR_MEDIA_TYPE_VACUUM` immediately on dry respawn, teleport, or disconnect. | `Conditional` | Diving immediately activates underwater refraction and surfacing immediately arms visor emerge droplets. |
| `LIQ-05` | Underwater Atmosphere Post-Effect | `QrDrawFramePostEffectsParams::pUnderwater` (`QrPostEffectsUnderwaterParams`: `isActive`, `murkIntensity`, `murkDensity`, `blurStrength`, `particleIntensity`, `particleDensity`) | Lit underwater depth murk, suspended flecks & distance blur | Initialize defaults from `Include/qray/effects_policy.h` (`QR_DEFAULT_UNDERWATER_*`); activate when camera is submerged. | `Conditional` | Underwater views render atmospheric murk, suspended particles, and distance blur matching SDK defaults. |
| `LIQ-06` | Managed `ScreenLiquids` (Emerge & Combat Visor Drops) | `QrDrawFramePostEffectsParams::pScreenLiquids` (`QrPostEffectsScreenLiquidsParams`), `qrAddScreenLiquidSplash` (`QrScreenLiquidSplashInfo`), `qrTriggerScreenLiquidEmerge`, `qrResetScreenLiquids`, `QR_SCREEN_LIQUIDS_FROZEN_BIT`, `QR_SCREEN_LIQUIDS_IGNORE_CAMERA_MEDIA_BIT` | `qrGetScreenLiquidsStatus` (`QrScreenLiquidsStatus`, `QrScreenLiquidDrop`) | Set `QR_SCREEN_LIQUIDS_FROZEN_BIT` while game/PhotoCam is paused so drops freeze in place; set `QR_SCREEN_LIQUIDS_IGNORE_CAMERA_MEDIA_BIT` in lava or menu previews so lava does not trigger water drops; keep `waterIntensity` / `bloodIntensity` / `acidIntensity > 0` (`QR_DEFAULT_WATERDROPS_INTENSITY`); call `qrResetScreenLiquids` on respawn and map load. | `Conditional` | Surfacing from water/acid trails visor drops, close-range gore splatters blood drops, pause freezes drops, and respawn wipes the visor. |
| `LIQ-07` | Manual GPU Particle Screen-Hit Polling | `QR_SCREEN_LIQUIDS_DISABLE_GPU_PARTICLE_HITS_BIT` + per-frame `qrConsumeGpuParticleScreenHits` | `QrGpuParticleScreenHits` (`bloodHits`, `acidHits`) | Leave `QR_SCREEN_LIQUIDS_DISABLE_GPU_PARTICLE_HITS_BIT` **cleared** (default automatic handling) unless the host explicitly calls `qrConsumeGpuParticleScreenHits` every frame! | `Optional` | GPU blood/acid particles hitting the camera lens produce visor drops without silently discarded hits. |
| `LIQ-08` | World Distortions & Upscaler Reactive Mask (`<= 64`) | `qrUploadDistortions(instance, count, pPrimitives)` (`QrDistortionPrimitive`, `<= QR_MAX_DISTORTION_PRIMITIVES = 64` in **meters**), `QrDrawFramePostEffectsParams::pDistortion` (`QrPostEffectsDistortionParams`) | Refractive heat haze / shockwaves / vortices + FSR 3/4 reactive mask | Convert `position`, `axis` (box half-extents), `radius`, and `height` to **meters**; call `qrUploadDistortions(instance, 0, nullptr)` when none are active so previous-frame warps never stick. | `Conditional` | Rocket exhaust, teleporters, and fire heat haze warp backgrounds cleanly without upscaler ghosting. |
| `LIQ-09` | Full `effects_policy.h` Tonemap, Slider & Migration Contract | `Include/qray/effects_policy.h`: `qrGetDefaultEffectsSettings` (`QrEffectsDefaults`), `qrIsLegacyExposureMeteringTuple`, `qrResolveTonemapMode`, `qrGetTonemapMenuTable` (`QrTonemapMenuEntry`), `qrGetTonemapMenuCount`, `qrGetTonemapMenuIndexFromValue`, `qrGetTonemapMenuValueAt`, `qrGetTonemapMenuLabel`, `qrStepTonemapMenuValue`, `qrGetTonemapEngineLabels`, `qrGetEffectsSliderFraction`, `qrGetEffectsSliderPercent`; `QrDrawFrameTonemappingParams` (`QR_TONEMAP_MODE_Q2RTX` default), `QrDrawFrameBloomParams` (`bloomIntensity = 0.0f`) + `QrPostEffectsBloomParams` (`postEffectParams.pBloom`) | Unified `Q2RTX` (`Filmic Reinhard`) default at menu index `0`, identical slider `0..100%` mapping & migrated exposure | Use `qrGetTonemapMenu*` / `qrStepTonemapMenuValue` in host Effects menus so index `0` is `Q2RTX` (`Filmic Reinhard`) rather than legacy `SDR`; normalize UI sliders via `qrGetEffectsSliderFraction` / `qrGetEffectsSliderPercent` (`QR_SLIDER_MAX_BLOOM_INTENSITY = 0.4f`, `QR_SLIDER_MAX_TONEMAP_POWER = 2.0f`, etc.); upgrade old `(70, 90, 0.02, 1.0)` exposure configs via `qrIsLegacyExposureMeteringTuple`. | `Required` | Host default exposure, bloom (`0.4`), menu labels, slider percentages, and migrated user configs match `quakerayeditor` 1-to-1. |
| `LIQ-10` | Gameplay Feedback & Cinematic Post-Effect Blocks | `QrDrawFramePostEffectsParams`: `pGameplayFeedback` (`QrPostEffectsGameplayFeedback`), `pColorGrading` (`QrPostEffectsColorGradingParams`), `pMotionBlur` (`QrPostEffectsMotionBlurParams`), `pNearDof` (`QrPostEffectsNearDofParams`), `pSharpen` (`QrPostEffectsSharpenParams`), `pVignette` (`QrPostEffectsVignetteParams`), `pFilmGrain` (`QrPostEffectsFilmGrainParams`), `pChromaticAberration` (`QrPostEffectChromaticAberration`), `pWaves` (`QrPostEffectWaves`), `pWipe` (`QrPostEffectWipe` — requires `QrInstanceCreateInfo::effectWipeIsUsed = QR_TRUE`), `pRadialBlur` (`QrPostEffectRadialBlur`), `pHueShift` (`QrPostEffectHueShift`), `pInverseBlackAndWhite` (`QrPostEffectInverseBlackAndWhite`), `pDistortedSides` (`QrPostEffectDistortedSides`), `pColorTint` (`QrPostEffectColorTint`) | `qrGetComposePostGpuTimings` (`QrComposePostGpuTimings`) | Populate active post-effect blocks using `QR_DEFAULT_*` ranges from `Include/qray/effects_policy.h`; set `QrInstanceCreateInfo::effectWipeIsUsed = QR_TRUE` at startup if the host uses `pWipe` screen transitions; never copy self-referential `EditorFrameParams` by value. | `Optional` | Damage flashes, color grading, motion blur, near-DoF, screen wipes, and underwater waves run cleanly and report valid GPU post timings. |

## 4. Copy-Paste Minimal Wiring Snippets

### Canonical `effects_policy.h` Startup Defaults, Legacy Migration & Menu Helpers

```cpp
#include <qray/effects_policy.h>

// 1. Load canonical SDK defaults & migrate stale pre-v0.89 auto-exposure configs:
const QrEffectsDefaults defs = qrGetDefaultEffectsSettings();
if (qrIsLegacyExposureMeteringTuple(cfg.lowPct, cfg.highPct, cfg.minLum, cfg.maxLum))
{
    cfg.lowPct  = defs.autoExposureLowPercentile;  // 25.0f
    cfg.highPct = defs.autoExposureHighPercentile; // 85.0f
    cfg.minLum  = defs.autoExposureMinLuminance;   // 0.0035f
    cfg.maxLum  = defs.autoExposureMaxLuminance;   // 16.0f
}

// 2. Host UI tonemap cycling & slider percent display (never hardcode enum 0..5 order!):
const char *tonemapLabel = qrGetTonemapMenuLabel(cfg.tonemapMode);
if (userPressedRight) cfg.tonemapMode = qrStepTonemapMenuValue(cfg.tonemapMode, +1);
if (userPressedLeft)  cfg.tonemapMode = qrStepTonemapMenuValue(cfg.tonemapMode, -1);
const int bloomPct = qrGetEffectsSliderPercent(cfg.bloomIntensity, QR_SLIDER_MAX_BLOOM_INTENSITY);

// 3. Per-frame tonemapping + modern post-bloom + ScreenLiquids setup:
QrDrawFrameTonemappingParams tm = {};
tm.disableEyeAdaptation = QR_FALSE;
tm.evMinValue = defs.evMin;
tm.evMaxValue = defs.evMax;
tm.enableColorTemp = QR_FALSE;
tm.tonemapType = qrResolveTonemapMode(1, cfg.tonemapMode); // Default QR_TONEMAP_MODE_Q2RTX
tm.tonemapPower = cfg.tonemapPower;
tm.luminanceWhitePoint = defs.tonemapWhitePoint;           // 20.0f
tm.chromaPreservation = defs.tonemapChromaPreservation;    // 0.8f

QrDrawFrameBloomParams legacyBloomOff = {}; // MUST be non-null with bloomIntensity = 0.0f!
QrPostEffectsBloomParams modernBloom = {};
modernBloom.isActive = (cfg.bloomEnabled != 0) ? QR_TRUE : QR_FALSE;
modernBloom.intensity = cfg.bloomIntensity;                // Default 0.4f (QR_DEFAULT_BLOOM_INTENSITY)
modernBloom.quality = static_cast<uint32_t>(defs.bloomQuality);

QrPostEffectsScreenLiquidsParams visor = {};
visor.isActive = QR_TRUE;
visor.waterIntensity = defs.waterdropsIntensity;
visor.bloodIntensity = defs.waterdropsIntensity;
visor.acidIntensity  = defs.waterdropsIntensity;
visor.flags = (isPaused ? QR_SCREEN_LIQUIDS_FROZEN_BIT : 0u) |
              (cameraInLavaOrMenu ? QR_SCREEN_LIQUIDS_IGNORE_CAMERA_MEDIA_BIT : 0u);

drawInfo.pTonemappingParams = &tm;
drawInfo.pBloomParams = &legacyBloomOff;
drawInfo.postEffectParams.pBloom = &modernBloom;
drawInfo.postEffectParams.pScreenLiquids = &visor;
drawInfo.postEffectParams.pWaterDrops = nullptr;  // Legacy: MUST stay nullptr!
drawInfo.postEffectParams.pScreenDrops = nullptr; // Legacy: MUST stay nullptr!
```

## 5. Critical Invariants, Forbidden Shortcuts & No-Op Fields

- **FORBIDDEN:** Populating legacy `QrDrawFramePostEffectsParams::pWaterDrops` (`QrPostEffectsWaterDropsParams`) or `pScreenDrops` (`QrPostEffectsScreenDropsParams`) when `pScreenLiquids` (`QrPostEffectsScreenLiquidsParams`) is active — leave both legacy pointers `nullptr`!
- **FORBIDDEN:** Hardcoding `0..1` UI slider ranges or enum-0 (`OFF` / `SDR`) default tonemapping instead of using `Include/qray/effects_policy.h` (`QR_DEFAULT_TONEMAP_MODE = QR_TONEMAP_MODE_Q2RTX`, `QR_SLIDER_MAX_BLOOM_INTENSITY = 0.4f`, `qrStepTonemapMenuValue`).
- **FORBIDDEN:** Setting `QR_SCREEN_LIQUIDS_DISABLE_GPU_PARTICLE_HITS_BIT` without calling `qrConsumeGpuParticleScreenHits` every frame.
- **FORBIDDEN:** Using `QrPostEffectWipe` (`pWipe`) without setting `QrInstanceCreateInfo::effectWipeIsUsed = QR_TRUE` at instance creation.
- **Deprecated / Legacy Fields (Leave `nullptr` — Do Not Wire):**
  - `QrDrawFramePostEffectsParams::pWaterDrops` (`QrPostEffectsWaterDropsParams`) — superseded by `pScreenLiquids`.
  - `QrDrawFramePostEffectsParams::pScreenDrops` (`QrPostEffectsScreenDropsParams`) — superseded by `pScreenLiquids`.

## 6. Reference Host Files & Cross-Engine Notes

- **Reference host (Quake / id Tech 1):** See `Quake/view.c`, `Quake/r_fluid_fx.c`, `Quake/r_gpu_part.c`, `Quake/rt_distortions.c`, `Quake/rt_effects.c`, and `Quake/menu.c`, plus `tests/rt_effects_defaults_tests.c` and `tests/rt_effects_config_tests.cpp`.
- **Tuned adaptation examples:** [../examples/blood-and-surface-stains.md](../examples/blood-and-surface-stains.md) (liquid blood, shatter droplets, underwater blood clouds, sparse-tile surface stains) and [../examples/combat-vfx-smoke-and-distortions.md](../examples/combat-vfx-smoke-and-distortions.md) (distortions and interactive liquid splashes).
- **Cross-engine adaptations:**
  - Hook engine player/entity movement water-level transitions (`waterlevel` `0 <-> 1/2/3`, `CONTENTS_WATER` / `CONTENTS_SLIME` / `CONTENTS_LAVA`) so `qrSpawnLiquidSplash`, `qrAddLiquidWaveImpulse`, `typeOfMediaAroundCamera`, and `QR_SCREEN_LIQUIDS_IGNORE_CAMERA_MEDIA_BIT` (for lava) stay consistent across single-player, multiplayer, and demos.

## 7. Agent Audit Template

Evaluate every row in Section 3 against the target host codebase and assign exactly one status per ID (every `PASS` MUST cite exact `file:line` evidence):
- **`PASS`**: Full `effects_policy.h` defaults/sliders/menus/migration, stains, splashes, waves, submerged media, and `ScreenLiquids` lifecycle are wired with real non-stub values.
- **`PARTIAL`**: Core calls exist, but `qrIsLegacyExposureMeteringTuple`, `qrStepTonemapMenuValue`, `stainObjectId`, `FROZEN_BIT`, or `IGNORE_CAMERA_MEDIA_BIT` is missing.
- **`STUB`**: Hardcoded `QR_MEDIA_TYPE_VACUUM`, legacy `pWaterDrops`/`pScreenDrops` wired alongside `pScreenLiquids`, or hardcoded non-`Q2RTX` tonemap defaults.
- **`MISSING`**: Feature is not wired in the host at all.
- **`N/A`**: Explicitly inapplicable (`Conditional` / `Optional` rows only, with justification).

```markdown
| ID | Status | Host Files / Symbols (`file:line`) | Gap / Evidence |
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
