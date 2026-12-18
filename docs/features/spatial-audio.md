# Feature Checklist: Spatial Audio, Neutral HRTF & EFX Acoustics

> **Parent Guide:** [../agent-integration-guide.md](../agent-integration-guide.md) | **API Headers:** `Include/qray/audio_device.h`, `Include/qray/audio_acoustics.h`, `Include/qray/audio_efx.h` | **SDK Scope:** `qray::audio` (`QR_BUILD_AUDIO=ON`, OpenAL Soft) | **SDK Version:** `0.93.0` (`QR_API_VERSION 1.12.0000`)

## 1. Scope & Applicability

- **What this feature provides:** Neutral 128-tap HRTF configuration (`quakeray-neutral.mhr`), OpenAL Soft context/resampler setup, 13-ray Z-up room geometry probing, smoothed EFX reverberation with underwater response, wall occlusion & cross-water filtering, and decoupled dry/wet acoustic mixing.
- **Applies to:** Host engines using `qray::audio` over OpenAL Soft.
- **Mandatory vs. optional rule:** Once `qray::audio` is enabled in a host, HRTF setup, unit-scale alignment, 13-ray room probing, source occlusion/classification, and clean teardown are `Required`; listener underwater filtering is `Conditional` on maps with liquids; headless testing/diagnostics are `Optional`.

## 2. Lifecycle & Call Order

```text
[Build & Packaging]
  Build with QR_BUILD_AUDIO=ON -> deploy Assets/audio/quakeray-neutral.mhr to <exe_dir>/hrtf/quakeray-neutral.mhr

[Audio Device Startup]
  qrAudioConfigureLocalHrtfPath()            -- MUST precede alcOpenDevice!
  -> alcOpenDevice(...)
  -> qrAudioBuildContextAttrs(device, &cfg, attrs, ...)
  -> alcCreateContext / alcMakeContextCurrent
  -> qrAudioSelectBestResampler(...)        -- prefers BSinc24
  -> qrAudioEfxInit(&efx, device, max_slots)
  -> alListenerf(AL_METERS_PER_UNIT, ...)   -- IF host scale != 1/32 (QR_EFX_METERS_PER_UNIT)!

[Source Spawn]
  qrAudioEfxConfigureSourceDefaults(&efx, source)
  -> AL_DIRECT_CHANNELS_SOFT on first-person stereo / UI sounds under HRTF
  -> AL_ROLLOFF_FACTOR = 0.0f when driving attenuation via qrAudioDistanceAttenuation

[Per Frame]
  Trace 13 rays via qrAudioGetProbeRayDir(0..12) in meters -> qrAudioCombineRoomHits
  -> Set probe.underwater from listener liquid contents -> qrAudioEfxUpdateRoom(&efx, &probe, &efx_cfg, dt)
  -> For each active voice:
       trace listener-to-source occlusion & across_water -> fill QrAudioSourceAcoustic
       -> qrAudioDistanceAttenuation + qrAudioClass{AttenuationScale, GainBoost, ReverbWeight}
       -> qrAudioEfxComputeSourceGain -> alSourcef(AL_GAIN) -> qrAudioEfxApplySource

[Map Change / Teardown]
  Map change / disconnect: qrAudioEfxReset(&efx) + reset host probe/channel caches
  Voice free: qrAudioEfxDetachSource(&efx, source)
  Shutdown: qrAudioEfxShutdown(&efx) -> alcDestroyContext -> alcCloseDevice
```

## 3. Host Implementation Contract Matrix

| ID | Sub-Feature / Behavior | SDK Inputs (Calls & Non-Zero Fields) | SDK Outputs (Drains / Queries) | Host Responsibilities & Common Stub Traps | Tier | Verification Criterion |
|---|---|---|---|---|---|---|
| `AUD-01` | Build Target & Neutral HRTF Deployment | `QR_BUILD_AUDIO=ON`, link `qray::audio` (`qray::qray_audio` in installed exports), deploy `Assets/audio/quakeray-neutral.mhr` to `<exe_dir>/hrtf/quakeray-neutral.mhr` | Runtime HRTF availability | Failing to stage `quakeray-neutral.mhr` beside `<exe_dir>/hrtf/` silently falls back or disables neutral HRTF. | `Required` | Clean build links `qray_audio` and runtime log confirms `quakeray-neutral` HRTF loaded without fallback warning. |
| `AUD-02` | Pre-Device HRTF Path & OpenAL Context | `qrAudioConfigureLocalHrtfPath()` **before** `alcOpenDevice`, `qrAudioBuildContextAttrs` (`hrtf_mode`, `hrtf_profile`, `request_efx = 1`, `max_aux_sends = 2`, `enable_limiter = 1`), `qrAudioSelectHrtfProfile` | `qrAudioHrtfStatusName`, `out_notice` / `out_fallback_msg` | Calling `qrAudioConfigureLocalHrtfPath()` *after* `alcOpenDevice` misses the bundled `.mhr` profile; verify `request_efx = 1` and `max_aux_sends >= 2` when building attrs. | `Required` | HRTF initializes cleanly on OpenAL Soft with limiter active and EFX auxiliary send slots available. |
| `AUD-03` | Resampler, EFX Init & `AL_METERS_PER_UNIT` Scale | `qrAudioSelectBestResampler`, `qrAudioEfxInit(&efx, device, max_slots)`, `alListenerf(AL_METERS_PER_UNIT, ...)` | `efx.available`, best resampler name | **Unit mismatch trap:** `qrAudioEfxInit` sets `AL_METERS_PER_UNIT = 1/32` (`QR_EFX_METERS_PER_UNIT`). Hosts using `40 u/m` (`0.025f`) or meter-native audio MUST override `alListenerf(AL_METERS_PER_UNIT, ...)` after `qrAudioEfxInit`, and ALWAYS convert room probe distances to **meters** before `qrAudioCombineRoomHits`. | `Required` | Audio distances, Doppler, and EFX room sizes in `qrAudioEfxGetStatus` report physically accurate meters. |
| `AUD-04` | Per-Source Defaults & Stereo/Rolloff Setup | `qrAudioEfxConfigureSourceDefaults(&efx, src)`, `AL_DIRECT_CHANNELS_SOFT` on first-person stereo / UI voices, `AL_ROLLOFF_FACTOR = 0.0f` when using `qrAudioDistanceAttenuation` | Clean filter/send attachment | Leaving OpenAL's default inverse-distance rolloff active alongside `qrAudioDistanceAttenuation` double-attenuates every distant sound; omitting `AL_DIRECT_CHANNELS_SOFT` smears 2D menu/viewweapon stereo sounds through HRTF. | `Required` | Distant sounds fall off naturally once without disappearing prematurely; UI and stereo weapon sounds stay punchy under HRTF. |
| `AUD-05` | 13-Ray Z-Up Room Probing & Sky Weighting | Trace `QR_AUDIO_PROBE_RAYS` (`13`) rays via `qrAudioGetProbeRayDir(i, dir)` against solid + sky world brushes, detect sky hits / open sky weight (`qrAudioGetProbeSkyWeight(i)`), call `qrAudioCombineRoomHits(dist_m, is_sky, 13, &probe)` | `QrAudioRoomProbe` (`mean_dist_m`, `median_dist_m`, `sky_fraction`, `valid`) | Convert every traced distance to **meters** (`<= 24 m` clamp recommended); mark sky-brush hits AND open upper-hemisphere rays (`qrAudioGetProbeSkyWeight > 0`) as `ray_is_sky[i] = 1`; throttle/cache probes smoothly (e.g. `~12 Hz` or movement threshold) and reset cache on map load! | `Required` | Small stone corridors sound tight/reverberant, large halls have long decay, and open courtyards drop reverb cleanly via `sky_fraction`. |
| `AUD-06` | Listener Underwater Filter & Room Update | Query host liquid contents at listener origin every frame -> `probe.underwater` (`0`/`1`), call `qrAudioEfxUpdateRoom(&efx, &probe, &efx_cfg, dt)` | Live smoothed EFX reverb (`0.25 s` struct rebuild cooldown) | Update `probe.underwater` every frame even if room raycasting is throttled (`12 Hz`) so diving/surfacing snaps immediately without waiting for the next ray probe tick! | `Conditional` | Diving into water/acid/lava immediately muffles/submerges room acoustics and surfacing restores crisp air reverb cleanly. |
| `AUD-07` | Per-Source Occlusion & Cross-Water Transmission | Host line/hull trace between listener & source -> `occlusion`, wall-thickness scale, `across_water`, `is_first_person`, `is_ui`, `is_ambient`, `is_explosive` in `QrAudioSourceAcoustic` | Per-source low-pass / gain attenuation | Trace occluded wall thickness in both directions (`listener->src` & `src->listener`) instead of a binary `0/1` flag; set `across_water = 1` when one end is submerged and the other is in air; throttle/budget raycasts per frame cleanly (`16` rays/frame etc.). | `Required` | Footsteps/gunfire behind thick walls sound appropriately muffled while sounds across air->water surfaces attenuate high frequencies naturally. |
| `AUD-08` | Source Classification & Decoupled Dry/Wet Gain | `QrAudioSourceClass` (`DEFAULT`, `HEAVY_WEAPON`, `EXPLOSION`) -> `qrAudioDistanceAttenuation` + `qrAudioClass{AttenuationScale, GainBoost, ReverbWeight}` -> `qrAudioEfxComputeSourceGain` -> `alSourcef(AL_GAIN)` -> `qrAudioEfxApplySource` | `out_dry_scale`, `out_wet_scale`, `efx` direct/send filters | Always feed decoupled `dry_scale`/`wet_scale` through `qrAudioEfxComputeSourceGain` and `qrAudioEfxApplySource` on active non-UI voices; never pass `is_first_person` or `is_ui` sounds into full room reverb sends blindly. | `Required` | Explosions carry farther with heavy tail reverb, weapons punch cleanly without clipping, and voice priorities stay balanced. |
| `AUD-09` | Map Transitions, Detach & Shutdown Order | `qrAudioEfxReset(&efx)` on map reload/disconnect; `qrAudioEfxDetachSource` when recycling/stopping a voice; `qrAudioEfxShutdown(&efx)` BEFORE `alcDestroyContext`/`alcCloseDevice` | Zero OpenAL/EFX handle leaks | Never call `alcDestroyContext` while `QrAudioEfx` still owns live filters/effect slots (`qrAudioEfxShutdown` deletes them); flush host channel occlusion/probe caches alongside `qrAudioEfxReset`. | `Required` | `map`, `disconnect`, `snd_restart`, and app shutdown produce zero OpenAL errors or leaks. |
| `AUD-10` | Status Diagnostics & Headless CI Support | `qrAudioEfxGetStatus(&efx, &status)`, OpenAL Soft `ALSOFT_DRIVERS=null` support | `QrAudioEfxStatus` (`room_size_m`, `decay_time`, `wet_gain`, `underwater`, `sky_fraction`) | Expose acoustic status cleanly in audio diagnostics/tests; confirm headless execution under `ALSOFT_DRIVERS=null` in CI. | `Optional` | Diagnostic cvar/HUD shows live room size/RT60/sky fraction; audio unit tests pass on headless CI runners. |

## 4. Common Partial / Stub Failure Modes

- **`AUD-03` (Wrong Distance Unit Scale):** Forgetting that `qrAudioEfxInit` assumes `1/32` units/meter (`QR_EFX_METERS_PER_UNIT`) and feeding `40 u/m` or raw world units skews room size, decay, and rolloff.
- **`AUD-05` (`sky_fraction` Always `0`):** Tracing only against `CONTENTS_SOLID` and ignoring sky brushes (`CONTENTS_SKY` / open sky rays) traps outdoor maps in indoor canyon reverb forever.
- **`AUD-07` (`occlusion` Always `0.0` or Binary Snap):** Skipping per-source line-of-sight traces leaves monsters sounding equally bright through thick concrete walls.
- **`AUD-09` (EFX Leaks on Shutdown):** Calling `alcDestroyContext` before `qrAudioEfxShutdown(&efx)`.

## 5. Reference Host & Cross-Engine Notes

- **Reference host (Quake / id Tech 1):** See `Quake/snd_openal.c` and `Quake/snd_acoustics.c` for pre-device `qrAudioConfigureLocalHrtfPath`, 13-ray `SNDAC_TraceRoomProbe` (~12 Hz cached + immediate `underwater`), bidirectional wall-thickness occlusion (`SNDAC_ComputeWallOcclusion`), `across_water`, and `snd_restart` teardown.
- **Cross-engine adaptations (id Tech 2 / GoldSrc / id Tech 3 / id Tech 4 / custom):**
  - Replace BSP hull traces in `SNDAC_*` with the host's collision trace (`CM_BoxTrace` / `PM_Trace` / Doom 3 `idClip::Translation`) querying solid vs sky contents and liquid point contents, and map Doom 3 / Q3 sound shader classes cleanly into `QrAudioSourceClass`.

## 6. Agent Audit Template

Evaluate every row in Section 3 against the target host codebase and assign exactly one status per ID:
- **`PASS`**: All SDK inputs are wired with real non-stub values, all SDK outputs/drains are consumed, and host responsibilities hold across all game modules/expansions.
- **`PARTIAL`**: Core call exists, but one or more fields (`sky_fraction`, `across_water`, unit override, `snd_restart` cleanup) are missing.
- **`STUB`**: API call is present only as a placeholder (e.g., constant fake `QrAudioRoomProbe`, `occlusion = 0`, missing `.mhr` deployment).
- **`MISSING`**: Feature is not wired in the host at all.
- **`N/A`**: Explicitly inapplicable to this engine/game (only valid for `Conditional` / `Optional` rows with justification).

```markdown
| ID | Status | Host Files / Symbols | Gap / Evidence |
|---|---|---|---|
| `AUD-01` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `AUD-02` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `AUD-03` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `AUD-04` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `AUD-05` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `AUD-06` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `AUD-07` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `AUD-08` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `AUD-09` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `AUD-10` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
```
