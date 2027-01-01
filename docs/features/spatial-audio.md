# Feature Checklist: Spatial Audio, Neutral HRTF & EFX Acoustics

> **Parent Guide:** [../agent-integration-guide.md](../agent-integration-guide.md) | **API Headers:** `Include/qray/audio_device.h`, `Include/qray/audio_acoustics.h`, `Include/qray/audio_efx.h` | **SDK Scope:** `qray::audio` (`QR_BUILD_AUDIO=ON`, OpenAL Soft) | **SDK Version:** `0.94.0` (`QR_API_VERSION 1.12.0000`)

## 1. Scope, Applicability & Mode A vs Mode B Ownership

- **What this feature provides:** Bundled 128-tap neutral HRTF dataset (`quakeray-neutral.mhr`), OpenAL Soft context/limiter/resampler configuration, 13-ray Z-up room geometry probing, smoothed EFX reverberation with immediate underwater response, bidirectional wall-thickness occlusion, air-water boundary low-pass filtering (`across_water`), and class-weighted dry/wet gain mixing.
- **Applies to:** Every host engine enabling `qray::audio` (`QR_BUILD_AUDIO=ON`) over OpenAL Soft.
- **Mode A vs Mode B ownership:**
  - **Identical in Mode A and Mode B:** `EditorSceneRuntime` does not drive game audio — the host engine's OpenAL sound backend is 100% responsible for wiring `AUD-01`..`AUD-10`.

## 2. Lifecycle & Exact Call Order

```text
[Build & Packaging (see BLD-05)]
  Build with QR_BUILD_AUDIO=ON -> link qray::audio -> deploy Assets/audio/quakeray-neutral.mhr
  to <exe_dir>/hrtf/quakeray-neutral.mhr

[Audio Device Startup]
  1. qrAudioConfigureLocalHrtfPath()         -- MUST run BEFORE alcOpenDevice()!
  2. alcOpenDevice(...)
  3. qrAudioBuildContextAttrs(device, &ctxCfg, attrs, maxAttrs, ...)
       (or qrAudioSelectHrtfProfile + qrAudioHrtfStatusName)
  4. alcCreateContext(device, attrs) -> alcMakeContextCurrent(ctx)
  5. qrAudioSelectBestResampler(...)         -- selects BSinc24 when supported
  6. qrAudioEfxInit(&efx, device, maxSourceSlots)
  7. alListenerf(AL_METERS_PER_UNIT, hostMetersPerUnit) -- REQUIRED if host != 1/32 m/u!

[Voice / Source Allocation]
  qrAudioEfxConfigureSourceDefaults(&efx, alSource)
  -> Enable AL_DIRECT_CHANNELS_SOFT on 2D UI & stereo first-person weapon sounds
  -> Set AL_ROLLOFF_FACTOR = 0.0f on 3D voices driven by qrAudioDistanceAttenuation!

[Per Frame]
  1. Trace 13 room rays via qrAudioGetProbeRayDir(0..12) in METERS (check sky via qrAudioGetProbeSkyWeight)
     -> qrAudioCombineRoomHits(rayDistMeters, rayIsSky, 13, &roomProbe)
  2. Update roomProbe.underwater EVERY frame from listener liquid contents
     -> qrAudioEfxUpdateRoom(&efx, &roomProbe, &efxCfg, dtSeconds)
  3. For each active 3D voice:
       trace bidirectional wall occlusion & across_water -> fill QrAudioSourceAcoustic
       -> qrAudioDistanceAttenuation
       -> qrAudioClassAttenuationScale / qrAudioClassGainBoost / qrAudioClassReverbWeight
       -> qrAudioEfxComputeSourceGain -> alSourcef(alSource, AL_GAIN, finalGain)
       -> qrAudioEfxApplySource(&efx, slot, alSource, &srcAcoustic, &efxCfg)

[Voice Stop / Map Change / Teardown]
  Voice stop/recycle : qrAudioEfxDetachSource(&efx, alSource)
  Map change         : qrAudioEfxReset(&efx) + clear host probe/occlusion caches
  Audio shutdown     : qrAudioEfxShutdown(&efx) -> alcMakeContextCurrent(NULL) -> alcDestroyContext -> alcCloseDevice
```

## 3. Host Implementation Contract Matrix

| ID | Sub-Feature / Behavior | SDK Inputs (Exact Calls, Structs & Non-Zero Fields) | SDK Outputs (Drains / Queries) | Host Responsibilities & Common Stub Traps | Tier | Verification Criterion |
|---|---|---|---|---|---|---|
| `AUD-01` | Target Linkage & Bundled `.mhr` Staging | `QR_BUILD_AUDIO=ON`, link `qray::audio` (`qray::qray_audio` in installed exports), stage `Assets/audio/quakeray-neutral.mhr` to `<exe_dir>/hrtf/quakeray-neutral.mhr` | Bundled neutral HRTF discoverable by OpenAL Soft | Resolve `<exe_dir>/hrtf/` relative to executable directory (never CWD); missing `.mhr` silently degrades to generic OS/OpenAL built-in HRTF. | `Required` | Clean build links `qray::audio` and OpenAL Soft selects `quakeray-neutral` HRTF without missing-profile warnings. |
| `AUD-02` | Pre-Device HRTF Path & OpenAL Context Attributes | `qrAudioConfigureLocalHrtfPath` (**before** `alcOpenDevice`), `QrAudioContextConfig` (`hrtf_mode`, `hrtf_profile`, `request_efx = 1`, `max_aux_sends = 2`, `enable_limiter = 1`), `qrAudioBuildContextAttrs`, `qrAudioSelectHrtfProfile` | `qrAudioHrtfStatusName`, status/fallback notices | Calling `qrAudioConfigureLocalHrtfPath` *after* `alcOpenDevice` fails to register `<exe_dir>/hrtf/` for the opened device; keep `request_efx = 1` and `max_aux_sends >= 2`. | `Required` | HRTF, output limiter, and 2+ EFX auxiliary sends initialize cleanly on startup and `snd_restart`. |
| `AUD-03` | Resampler Selection, EFX Init & `AL_METERS_PER_UNIT` Alignment | `qrAudioSelectBestResampler`, `qrAudioEfxInit` (`QrAudioEfx`), `alListenerf(AL_METERS_PER_UNIT, hostMetersPerUnit)` | `efx.available`, active BSinc24 resampler | **Unit-scale trap:** `qrAudioEfxInit` sets `AL_METERS_PER_UNIT` to `QR_EFX_METERS_PER_UNIT` (`1.0f / 32.0f`). Hosts using `40 u/m` (`0.025f`), Doom 3 inches, or meter-native coordinates MUST call `alListenerf(AL_METERS_PER_UNIT, ...)` right after `qrAudioEfxInit`, and MUST pass **meters** into `qrAudioCombineRoomHits` and `qrAudioDistanceAttenuation`! | `Required` | Doppler, air absorption, and `QrAudioEfxStatus::room_size_m` reflect accurate physical meters. |
| `AUD-04` | Source Defaults, `AL_DIRECT_CHANNELS_SOFT` & Rolloff | `qrAudioEfxConfigureSourceDefaults`, `AL_DIRECT_CHANNELS_SOFT` on stereo UI / local viewweapon voices, `alSourcef(src, AL_ROLLOFF_FACTOR, 0.0f)` on custom-attenuated 3D voices | Clean direct/aux filter attachment | Leaving OpenAL's default `AL_ROLLOFF_FACTOR = 1.0f` active while also scaling `AL_GAIN` by `qrAudioDistanceAttenuation` **double-attenuates** all 3D sounds; omitting `AL_DIRECT_CHANNELS_SOFT` spatializes 2D menu clicks through HRTF. | `Required` | Distant sounds attenuate once at natural range; 2D UI and stereo weapon sounds stay centered and crisp. |
| `AUD-05` | 13-Ray Z-Up Room Probing & Sky Weighting | Trace `QR_AUDIO_PROBE_RAYS` (`13`) rays via `qrAudioGetProbeRayDir(i, dir)` against world collision + sky surfaces, check `qrAudioGetProbeSkyWeight(i)`, call `qrAudioCombineRoomHits(distMeters, isSky, 13, &probe)` | `QrAudioRoomProbe` (`mean_dist_m`, `median_dist_m`, `sky_fraction`, `valid`, `underwater`) | Convert ray hit distances to **meters**; set `rayIsSky[i] = 1` when hitting sky brushes (`CONTENTS_SKY` / `SURF_SKY`) OR open sky in upper hemisphere (`qrAudioGetProbeSkyWeight(i) > 0.0f`); throttle raycasts (~`12 Hz`) and clear cached probe on map change. | `Required` | Tight corridors sound short/reflective, cathedrals have long decay, and outdoor courtyards drop reverb via `sky_fraction`. |
| `AUD-06` | Every-Frame Listener Underwater Filter & Room Update | Set `QrAudioRoomProbe::underwater` (`0` or `1`) from listener eye liquid contents **every frame** -> `qrAudioEfxUpdateRoom(&efx, &probe, &efxCfg, dtSeconds)` (`QrAudioEfxConfig`) | Smoothed EFX late reverb + immediate submerged low-pass | Even when the 13-ray geometry probe is cached at `12 Hz`, update `probe.underwater` **every frame** before `qrAudioEfxUpdateRoom` so diving/surfacing never lags behind the camera! | `Conditional` | Crossing a water surface immediately muffles/clears room acoustics on the exact frame of immersion. |
| `AUD-07` | Bidirectional Wall Occlusion & `across_water` Filtering | Trace `listener -> source` AND `source -> listener` to estimate wall thickness -> populate `QrAudioSourceAcoustic` (`occlusion` `0..1`, `across_water` `0/1`, `is_first_person`, `is_ui`, `is_ambient`, `is_explosive`) | Direct/wet low-pass muffling through walls and water planes | Measure real wall thickness (bidirectional trace gap) rather than a binary `0/1` toggle so thin grates barely muffle while thick concrete muffles heavily; set `across_water = 1` whenever listener and source have different submerged states. | `Required` | Monsters behind thick walls sound muffled; gunfire across an air-water surface filters high frequencies naturally. |
| `AUD-08` | Source Classification & Decoupled Dry/Wet Mixing | `QrAudioSourceClass` (`QR_AUDIO_CLASS_DEFAULT`, `QR_AUDIO_CLASS_HEAVY_WEAPON`, `QR_AUDIO_CLASS_EXPLOSION`), `qrAudioDistanceAttenuation`, `qrAudioClassAttenuationScale`, `qrAudioClassGainBoost`, `qrAudioClassReverbWeight`, `qrAudioEfxComputeSourceGain`, `qrAudioEfxApplySource` | Decoupled `dry_scale` & `wet_scale`, per-voice EFX filter application | Multiply nominal distance scale by `qrAudioClassAttenuationScale(cls)`, apply `qrAudioClassGainBoost(cls)` and `qrAudioClassReverbWeight(cls)`, compute `dry_scale` / `wet_scale` via `qrAudioEfxComputeSourceGain`, set `AL_GAIN`, and call `qrAudioEfxApplySource`; exclude 2D UI sounds from room reverb sends. | `Required` | Explosions carry farther with rich wet reverb tails, heavy weapons punch cleanly, and UI clicks stay dry. |
| `AUD-09` | Map Reset, Voice Detach & Shutdown Order | `qrAudioEfxDetachSource(&efx, src)` on voice stop/recycle; `qrAudioEfxReset(&efx)` on map change; `qrAudioEfxShutdown(&efx)` **before** `alcDestroyContext` / `alcCloseDevice` | Zero leaked OpenAL filters, effects, or auxiliary slots | Destroying the `ALCcontext` before `qrAudioEfxShutdown(&efx)` leaks EFX objects or triggers OpenAL errors on `snd_restart` / exit. | `Required` | Repeated `map`, `disconnect`, `snd_restart`, and quit cycles produce zero OpenAL errors or leaks. |
| `AUD-10` | Acoustic Telemetry & Headless CI Driver Support | `qrAudioEfxGetStatus(&efx, &status)` (`QrAudioEfxStatus`), headless `ALSOFT_DRIVERS=null` execution | `QrAudioEfxStatus` (`room_size_m`, `decay_time`, `wet_gain`, `sky_fraction`, `underwater`) | Register or feed `QrAudioEfxStatus` into `qray::profiler` counters (`PROF-07`) or audio debug cvars; verify audio init/shutdown works headless under `ALSOFT_DRIVERS=null`. | `Optional` | Live room size/RT60/sky fraction is inspectable and audio tests pass on headless CI runners. |

## 4. Copy-Paste Minimal Wiring Snippets

### Startup Init + Per-Frame Room Probe & Classified Voice Mixing

```cpp
// 1. Startup (STRICT ORDER: qrAudioConfigureLocalHrtfPath BEFORE alcOpenDevice!)
qrAudioConfigureLocalHrtfPath();
ALCdevice *dev = alcOpenDevice(nullptr);

QrAudioContextConfig ctxCfg = {};
ctxCfg.hrtf_mode = 1;           // Auto/On
ctxCfg.hrtf_profile = "neutral"; // Bundled quakeray-neutral
ctxCfg.request_efx = 1;
ctxCfg.max_aux_sends = 2;
ctxCfg.enable_limiter = 1;

ALCint attrs[20] = {};
qrAudioBuildContextAttrs(dev, &ctxCfg, attrs, 20, nullptr, 0);
ALCcontext *ctx = alcCreateContext(dev, attrs);
alcMakeContextCurrent(ctx);
char resamplerName[64] = {};
int resamplerIdx = qrAudioSelectBestResampler(resamplerName, (int)sizeof(resamplerName));
// Apply AL_SOURCE_RESAMPLER_SOFT = resamplerIdx (when >= 0) to each voice source.

QrAudioEfx efx = {};
qrAudioEfxInit(&efx, dev, kMaxSourceSlots); // 3rd arg is OpenAL source pool size, NOT max_aux_sends!
alListenerf(AL_METERS_PER_UNIT, kMetersPerUnit); // Override 1/32 default if host uses 0.025 (40 u/m)!

// 2. Per-frame 13-ray room probe (distances in METERS!) + every-frame underwater flag
float rayDistM[QR_AUDIO_PROBE_RAYS] = {};
int   rayIsSky[QR_AUDIO_PROBE_RAYS] = {};
for (int i = 0; i < QR_AUDIO_PROBE_RAYS; ++i)
{
    float dir[3] = {};
    qrAudioGetProbeRayDir(i, dir);
    bool hitSky = false;
    rayDistM[i] = TraceWorldAudioRayMeters(listenerEyeQu, dir, 48.0f, &hitSky);
    rayIsSky[i] = (hitSky || (rayDistM[i] >= 24.0f && qrAudioGetProbeSkyWeight(i) > 0.0f)) ? 1 : 0;
}
QrAudioRoomProbe probe = {};
qrAudioCombineRoomHits(rayDistM, rayIsSky, QR_AUDIO_PROBE_RAYS, &probe);
probe.underwater = IsPointInLiquid(listenerEyeQu) ? 1 : 0;
qrAudioEfxUpdateRoom(&efx, &probe, &efxConfig, frameDtSeconds);

// 3. Per-voice classified attenuation + decoupled dry/wet EFX send
const QrAudioSourceClass cls = ClassifyVoice(voice);
const float distNorm = distUnits * (attenuation * qrAudioClassAttenuationScale(cls)) / nominalClipDist;
const float atten = qrAudioDistanceAttenuation(distNorm);
const float baseGain = voice.masterVolume * sfxVolume * qrAudioClassGainBoost(cls);

QrAudioSourceAcoustic ac = {};
ac.dry_atten = atten;
ac.is_ambient = voice.isAmbient ? 1 : 0;
ac.is_ui = voice.isUi ? 1 : 0;
ac.is_first_person = (!ac.is_ambient && !ac.is_ui && voice.isLocalPlayer) ? 1 : 0;
if (!ac.is_ambient && !ac.is_ui && !ac.is_first_person)
{
    ac.occlusion = TraceBidirectionalWallOcclusion01(listenerEyeQu, voice.originQu);
    ac.across_water = (probe.underwater != (IsPointInLiquid(voice.originQu) ? 1 : 0)) ? 1 : 0;
    ac.reverb_weight = qrAudioClassReverbWeight(cls);
    ac.is_explosive = (cls == QR_AUDIO_CLASS_EXPLOSION) ? 1 : 0;
}

const float finalAlGain = qrAudioEfxComputeSourceGain(&efx, &ac, &efxConfig, baseGain, &ac.dry_scale, &ac.wet_scale);
alSourcef(voice.alSource, AL_GAIN, finalAlGain);
qrAudioEfxApplySource(&efx, slot, voice.alSource, &ac, &efxConfig);
```

## 5. Critical Invariants, Forbidden Shortcuts & No-Op Fields

- **FORBIDDEN:** Calling `qrAudioConfigureLocalHrtfPath()` *after* `alcOpenDevice()` (misses `<exe_dir>/hrtf/quakeray-neutral.mhr`).
- **FORBIDDEN:** Leaving `AL_ROLLOFF_FACTOR` at `1.0f` on 3D voices whose `AL_GAIN` already includes `qrAudioDistanceAttenuation` (double-attenuates sound distance).
- **FORBIDDEN:** Passing raw Quake/Doom world units instead of **meters** into `qrAudioCombineRoomHits`, passing unnormalized distances into `qrAudioDistanceAttenuation` (it expects dimensionless `distUnits * distMult`), or forgetting `alListenerf(AL_METERS_PER_UNIT, ...)` after `qrAudioEfxInit` when host scale differs from `1/32`.
- **FORBIDDEN:** Hardcoding `occlusion = 0.0f` or `sky_fraction = 0.0f` (traps outdoor maps in cave reverb and lets sounds pass unmuffled through walls).
- **FORBIDDEN:** Calling `alcDestroyContext` before `qrAudioEfxShutdown(&efx)`.

## 6. Reference Host Files & Cross-Engine Notes

- **Reference host (Quake / id Tech 1):** See `Quake/snd_openal.c` and `Quake/snd_acoustics.c` for pre-device HRTF setup, `SNDAC_TraceRoomProbe` (`12 Hz` geometry cache + every-frame `underwater`), bidirectional `SNDAC_ComputeWallOcclusion`, `across_water`, and clean `snd_restart` teardown.
- **Detailed adaptation example:** See [../examples/spatial-audio-and-reverb.md](../examples/spatial-audio-and-reverb.md) for the complete QuakeRay neutral HRTF, ambient channel routing, 13-ray EFX reverberation, bidirectional occlusion, underwater filter, and host tuning walkthrough.
- **Cross-engine adaptations:**
  - **id Tech 2 / GoldSrc / id Tech 3 / id Tech 4:** Implement the 13-ray probe and bidirectional wall-thickness trace over the engine's collision world (`CM_BoxTrace` / `PM_Trace` / Doom 3 `idClip::Translation`), checking `SURF_SKY` / portal-sky materials for `rayIsSky` and liquid contents for `probe.underwater` & `across_water`.

## 7. Agent Audit Template

Evaluate every row in Section 3 against the target host codebase and assign exactly one status per ID (every `PASS` MUST cite exact `file:line` evidence):
- **`PASS`**: Bundled `.mhr` staging, pre-device HRTF path, unit scale, 13-ray probe + sky weight, every-frame underwater update, bidirectional occlusion, class gains, and teardown order are all wired.
- **`PARTIAL`**: Core EFX runs, but `AL_METERS_PER_UNIT`, `sky_fraction`, `across_water`, `AL_DIRECT_CHANNELS_SOFT`, or `snd_restart` detach/shutdown is missing.
- **`STUB`**: Constant fake `QrAudioRoomProbe`, hardcoded `occlusion = 0`, double rolloff, or unstaged `quakeray-neutral.mhr`.
- **`MISSING`**: `qray::audio` is not wired in the host.
- **`N/A`**: Explicitly inapplicable (`Conditional` / `Optional` rows, or host deliberately compiled with `QR_BUILD_AUDIO=OFF`).

```markdown
| ID | Status | Host Files / Symbols (`file:line`) | Gap / Evidence |
|---|---|---|---|
| `AUD-01` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `AUD-02` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `AUD-03` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `AUD-04` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `AUD-05` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `AUD-06` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `AUD-07` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `AUD-08` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `AUD-09` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `AUD-10` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
```
