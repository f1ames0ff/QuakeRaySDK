# Reference Example: Spatial Audio, Ambient Sound & EFX Reverberation

> **Index:** [README.md](README.md) | **Normative Checklist:** [../features/spatial-audio.md](../features/spatial-audio.md) | **API Headers:** `Include/qray/audio_device.h`, `Include/qray/audio_acoustics.h`, `Include/qray/audio_efx.h` | **SDK Sources:** [../../Source/Audio/AudioDevice.c](../../Source/Audio/AudioDevice.c), [../../Source/Audio/AudioAcoustics.c](../../Source/Audio/AudioAcoustics.c), [../../Source/Audio/AudioEfx.c](../../Source/Audio/AudioEfx.c)

This guide captures the complete, production-tuned spatial audio integration from the **QuakeRay** reference host (`Quake/snd_openal.c`, `Quake/snd_acoustics.c`, `Quake/snd_acoustics.h`, `Quake/snd_dma.c`, `Quake/q_sound.h`, `CMakeLists.txt`, `Misc/audio_regression.c`). Use it alongside the normative checklist in [../features/spatial-audio.md](../features/spatial-audio.md) when wiring `qray::audio` into another engine so ambient routing, room-probe reverberation, wall occlusion, underwater filtering, HRTF staging, and runtime controls behave identically.

> **Version note:** Host values were verified against the QuakeRay reference host (`Quake/snd_*.c`, `Quake/snd_acoustics.h`) and `QuakeRaySDK` `0.94.2` (`Include/qray/audio_*.h`, `Source/Audio/*.c`). Host file paths are shown as inline code spans because they live outside this SDK repository.

---

## 1. Host vs. SDK Ownership & Acoustic Unit Scale

### Ownership Split

| Layer | Repository / Files | Responsibility |
|---|---|---|
| **OpenAL Soft device, HRTF & resampler** | SDK (`Source/Audio/AudioDevice.c`) | Executable-relative `ALSOFT_LOCAL_PATH` discovery, HRTF profile resolution (`quakeray-neutral` / `Built-In HRTF` / custom), output limiter & EFX context attributes, resampler ranking (`BSinc24` down to `Cubic`). |
| **Acoustics math & classification weights** | SDK (`Source/Audio/AudioAcoustics.c`) | 13-ray Z-up probe directions and sky weights, mean/median/sky aggregation, exponential distance attenuation curve, and per-class attenuation/gain/reverb weights. |
| **EFX reverb & per-voice filtering** | SDK (`Source/Audio/AudioEfx.c`) | `AL_EFFECT_EAXREVERB` (with `AL_EFFECT_REVERB` fallback), aux slot & per-slot low-pass filters, room smoothing, underwater blend, structural update cooldown, decoupled dry/wet gain math, and direct/send filter application. |
| **Voice pool, decoders & playback** | Host (`Quake/snd_openal.c`, `Quake/snd_dma.c`, `Quake/q_sound.h`) | Channel allocation (`MAX_CHANNELS = 1024`), area ambient fade loop, positional static loop virtualization, mono vs. dual-mono stereo buffer caching, streaming music ring, mutexes, cvars, and restart lifecycle. |
| **World geometry & content adapter** | Host (`Quake/snd_acoustics.c`, `Quake/snd_acoustics.h`) | `12 Hz` cached 13-ray world collision + sky probes, every-frame listener liquid check, bidirectional wall-thickness occlusion (`16` ray budget/frame, `0.08 s` smoothing), `across_water` flag, and sound-name classification tokens. |

### Acoustic Unit-Scale Contract (`1/32 m/QU` vs. Visual `1/40 m/QU`)

- QuakeRay's ray-traced **visual** renderer uses `1 m = 40 QU` (`0.025 m/QU`).
- Its **audio acoustics** layer uses classic Quake player scale: `1 m = 32 QU` (`QR_EFX_METERS_PER_UNIT = 1.0f / 32.0f = 0.03125 m/QU`, mirrored by `SNDAC_UNITS_TO_METERS = 1.0f / 32.0f` in `Quake/snd_acoustics.c`).
- `qrAudioEfxInit` calls `alListenerf(AL_METERS_PER_UNIT, 1.0f / 32.0f)` automatically.
- **Porting rule:** If your host passes OpenAL listener/source coordinates in a different unit scale (for example `0.025 m/QU`, Doom 3 inches, or native meters), call `alListenerf(AL_METERS_PER_UNIT, hostMetersPerUnit)` **immediately after** `qrAudioEfxInit`. Always convert the 13 room-probe hit distances to **meters** before calling `qrAudioCombineRoomHits`. `qrAudioDistanceAttenuation` takes a **dimensionless normalized distance** (`dist_norm = distUnits * distMult`).

---

## 2. Build Linkage, Neutral HRTF Staging, Startup & Teardown

### CMake & Asset Staging (`CMakeLists.txt`)

- Configure the SDK with `QR_BUILD_AUDIO=ON`.
- If vendoring OpenAL Soft in-tree, enable `ALSOFT_EMBED_HRTF_DATA=ON` so OpenAL Soft retains its `Built-In HRTF` fallback.
- Link `qray::audio` (`qray::qray_audio` in installed CMake exports).
- Add a post-build step deploying `Assets/audio/quakeray-neutral.mhr` to `<exe_dir>/hrtf/quakeray-neutral.mhr` (resolve relative to the executable directory, never CWD).

### Strict Startup Sequence (`Quake/snd_openal.c`)

1. **Configure HRTF discovery before opening the device:** Call `qrAudioConfigureLocalHrtfPath()` **before** `alcOpenDevice(NULL)`. If `ALSOFT_LOCAL_PATH` is already set in the environment, it is preserved; otherwise, if `<exe_dir>/hrtf` exists, `ALSOFT_LOCAL_PATH` is set to that directory.
2. **Open device:** `sndal_device = alcOpenDevice(NULL);`
3. **Populate `QrAudioContextConfig`:**
   - `hrtf_mode`: `0` = disabled (`ALC_FALSE`), `1` = required/enabled (`ALC_TRUE`, default), `2` = auto (`ALC_DONT_CARE_SOFT`).
   - `hrtf_profile`: `"neutral"` (selects bundled `quakeray-neutral`, falling back to `Built-In HRTF` with a notice), `"kemar"` (selects `Built-In HRTF`), or an exact/prefix match for a custom `.mhr` dataset name.
   - `sample_rate`: `48000` (`snd_mixspeed`, validated to `8000..192000`; host retries at `48000` if context creation fails with a custom rate).
   - `request_efx = 1`, `max_aux_sends = 2`, `enable_limiter = 1` (`ALC_OUTPUT_LIMITER_SOFT`).
4. **Build context attributes & activate context:** Call `qrAudioBuildContextAttrs(device, &cfg, attrs, 20, notice, sizeof(notice))`, log `notice` if non-empty, call `alcCreateContext(device, attrs)` and `alcMakeContextCurrent(ctx)`. Note: `qrAudioBuildContextAttrs` returns `< 0` when `hrtf_mode == 1` and zero HRTF datasets exist (`qrAudioSelectHrtfProfile` returns `-2`).
5. **Query extensions & pick best resampler:**
   - Set `alDopplerFactor(0.0f)` (no artificial Doppler shift in QuakeRay).
   - Require `AL_SOFT_loop_points` (needed for loop-point static/ambient waves).
   - Probe `AL_SOFT_direct_channels`, `AL_SOFT_direct_channels_remix`, `AL_SOFT_source_resampler`, and `ALC_SOFT_pause_device`.
   - Call `qrAudioSelectBestResampler(name, cap)`. Ranking order:
     1. `BSinc24` / `23rd order Sinc`
     2. `23rd order Sinc (fast)` / `FastBSinc24`
     3. `BSinc12` / `11th order Sinc`
     4. `11th order Sinc (fast)` / `FastBSinc12`
     5. Any name containing `Cubic`
     6. OpenAL default resampler
6. **Allocate voice pool & initialize EFX:**
   - Allocate up to `s_openal_max_sources` (`256` default, clamped `1..1024`).
   - On every voice source set `alSourcef(src, AL_ROLLOFF_FACTOR, 0.0f)` (disables OpenAL built-in rolloff so `qrAudioDistanceAttenuation` is never double-applied) and `alSourcei(src, AL_SOURCE_RESAMPLER_SOFT, resamplerIdx)` when supported.
   - Call `qrAudioEfxInit(&efx, device, numSources)`. **Critical:** the 3rd argument is the **voice slot pool count (`max_slots`)**, NOT `max_aux_sends` — EFX allocates one direct filter and one send filter per voice slot.
   - Override `AL_METERS_PER_UNIT` right after `qrAudioEfxInit` if your host does not use `1/32 m/unit`.
   - Call `qrAudioEfxConfigureSourceDefaults(&efx, src)` on every voice source (disables `AL_DIRECT_FILTER_GAINHF_AUTO`, `AL_AUXILIARY_SEND_FILTER_GAIN_AUTO`, and `AL_AUXILIARY_SEND_FILTER_GAINHF_AUTO` so host/SDK curves remain exact).
7. **Create dedicated streaming music source:** Allocate a separate `AL_SOURCE_RELATIVE = AL_TRUE` source at `(0, 0, 0)` with `AL_ROLLOFF_FACTOR = 0.0f`, `AL_GAIN = 1.0f`, `AL_DIRECT_CHANNELS_SOFT = AL_REMIX_UNMATCHED_SOFT` (or `AL_TRUE` without remix), and `8` queued buffers of `1024` stereo 16-bit samples. Never route music through EFX.

### Clean Teardown & Restart Order (`snd_restart` / Shutdown)

1. Stop all active sources and call `qrAudioEfxDetachSource(&efx, source)` on each slot.
2. Call `qrAudioEfxShutdown(&efx)` (clears aux slot effect, deletes effect, aux slot, and filter arrays).
3. Reset host acoustic caches (`SNDAC_Reset()`).
4. Delete cached OpenAL sound buffers and music source/buffers.
5. Call `alcMakeContextCurrent(NULL)` -> `alcDestroyContext(ctx)` -> `alcCloseDevice(device)`.

On map change or `S_ClearAll`, stop all voices, call `qrAudioEfxReset(&efx)`, clear host probe/occlusion caches, and delete buffers without destroying the context.

---

## 3. Channel Categories & Ambient Sound Architecture

QuakeRay reserves `MAX_CHANNELS = 1024` channel slots (`Quake/snd_dma.c`, `Quake/q_sound.h`):

- `[0 .. 3]` (`NUM_AMBIENTS = 4`) — Non-positional area/leaf ambient beds (`S_UpdateAmbientSounds`).
- `[4 .. 131]` (`MAX_DYNAMIC_CHANNELS = 128`) — Dynamic entity, player, weapon, impact, and UI sounds (`SND_PickChannel`).
- `[132 .. 1023]` (`total_channels` resets to `132` on stop-all) — Positional looping world/static emitters (`S_StaticSound`).

| Category | Host Flags / Channel Range | AL Buffer & Routing | Distance Atten | Wall Occlusion & `across_water` | Room EFX Reverb | Underwater Filter |
|---|---|---|---|---|---|---|
| **Area / leaf ambient** (`AMBIENT_WATER`, `AMBIENT_SKY`, `AMBIENT_SLIME`, `AMBIENT_LAVA`) | `is_ambient = 1` (`index < 4`) | Dual-mono `STEREO16`, `AL_SOURCE_RELATIVE = AL_TRUE`, `AL_DIRECT_CHANNELS_SOFT` | None (leaf-level fade) | **Skipped** | **Detached** | **None** |
| **Positional static loop** (`S_StaticSound`: torches, drips, machinery) | `is_ambient = 0` (`index >= 132`) | `MONO16` + `AL_LOOP_POINTS_SOFT`, `AL_LOOPING = AL_TRUE`, 3D world pos | Exponential (`(atten/64)/1000`) | **Yes** | **Yes** (decoupled) | **Yes** |
| **Dynamic 3D world sound** (`S_StartSound`, `entnum != viewentity`) | `is_ambient = 0`, `is_first_person = 0` (`4..131`) | `MONO16`, `AL_SOURCE_RELATIVE = AL_FALSE`, `AL_DIRECT_CHANNELS_SOFT = AL_FALSE` | Exponential × class scale | **Yes** | **Yes** (decoupled) | **Yes** |
| **First-person player sound** (`entnum == viewentity && !is_ui`) | `is_first_person = 1` | Dual-mono `STEREO16`, `AL_SOURCE_RELATIVE = AL_TRUE`, `AL_DIRECT_CHANNELS_SOFT` | None (`dry_atten = 1.0`) | **Skipped** | **Yes** (dedicated FP send) | **Yes** (direct + send) |
| **2D UI / menu sound** (`S_LocalSound`) | `is_ui = 1` | Dual-mono `STEREO16`, `AL_SOURCE_RELATIVE = AL_TRUE`, `AL_DIRECT_CHANNELS_SOFT` | None (`dry_atten = 1.0`) | **Skipped** | **Detached** | **None** |
| **Streaming music** (`SNDAL_UpdateMusic`) | Separate music source | `STEREO16` ring (`8 × 1024`), `AL_SOURCE_RELATIVE = AL_TRUE`, `AL_DIRECT_CHANNELS_SOFT` | None | **None** | **None** | **None** |

### 3.1 Area / Leaf Ambient Channels (`is_ambient = 1`)

- Four fixed slots are defined (`NUM_AMBIENTS = 4`). By default QuakeRay precaches `AMBIENT_WATER` (`0`, `ambience/water1.wav`) and `AMBIENT_SKY` (`1`, `ambience/wind2.wav`); `AMBIENT_SLIME` (`2`) and `AMBIENT_LAVA` (`3`) stay `NULL` unless populated by the host or mod.
- Every frame (`S_UpdateAmbientSounds`):
  1. Look up the listener's current BSP leaf (`Mod_PointInLeaf`). If missing or `ambient_level == 0`, clear `sfx = NULL` on all ambient slots.
  2. Compute raw target volume `vol = (int)(ambient_level * leaf->ambient_sound_level[i])` with default `ambient_level = 0.3` and leaf byte `0..255`.
  3. Apply a noise floor dead-zone: `if (vol < 8) vol = 0;`
  4. Smooth toward `vol` at `ambient_fade = 100` volume-units/s using a **`float levels[NUM_AMBIENTS]`** accumulator (prevents integer truncation stalls at high frame rates!).
  5. Assign `leftvol = rightvol = master_vol = levels[i]`.
- **Direct stereo playback:** Because `SNDAL_ChannelIsDirect` returns `true` for `index < NUM_AMBIENTS`, the host uploads a **dual-mono `AL_FORMAT_STEREO16`** buffer (duplicating each mono sample into L/R), places the source relative at `(0, 0, 0)`, and enables `AL_DIRECT_CHANNELS_SOFT` (`AL_REMIX_UNMATCHED_SOFT` preferred, falling back to `AL_TRUE`). That prevents HRTF from collapsing an area ambience bed to a narrow point inside the player's head.
- **Why ambient channels bypass EFX completely:** In `Source/Audio/AudioEfx.c`, `ac->is_ambient = 1` disables dry/wet decoupling (`QrEfxShouldDecoupleGain`) and causes `qrAudioEfxApplySource` to call `qrAudioEfxDetachSource`. Global room/wind/water beds are non-directional washes; feeding them into the room reverb slot muddies the wet tail and causes audible pumping as room geometry changes.
- **Cross-engine porting rule:**
  - Map **non-positional** zone ambiences (wind beds, distant city hum, room tone, sector water bed) to `is_ambient = 1` + direct stereo.
  - Map **localized** environmental loops (torches, waterfalls, fans, terminals, lava pools) to **positional static loops** (`is_ambient = 0`, 3D mono), NOT `is_ambient = 1`.

### 3.2 Positional Static / Environmental Loops (`S_StaticSound`)

- Requires looping PCM (`sc->loopstart >= 0 && sc->loopstart < sc->length`); non-looped sounds are rejected with a warning.
- Uploaded as `AL_FORMAT_MONO16` with `alBufferiv(buffer, AL_LOOP_POINTS_SOFT, {sc->loopstart, sc->length})` and `AL_LOOPING = AL_TRUE`.
- Distance multiplier uses `dist_mult = (attenuation / 64.0f) / 1000.0f` (`sound_nominal_clip_dist = 1000.0 QU`).
- **Out-of-range virtualization:** Active static voices whose `SNDAL_ChannelDryAtten(ch) <= 0.0f` are paused (`alSourcePause`) instead of stopped, and `SNDAL_AllocSource` prefers stealing paused out-of-range static slots (`index >= MAX_DYNAMIC_CHANNELS + NUM_AMBIENTS`) before dropping audible voices. When the listener returns within range, the loop resumes automatically.

### 3.3 Dynamic 3D World Sounds & Same-Frame Jitter

- 8-bit signed PCM is expanded to 16-bit (`sample * 256`) and uploaded as `AL_FORMAT_MONO16`.
- When an identical `sfx` starts on another dynamic channel in the same frame (`check->pos == 0`), `S_ApplySameFrameSoundOffset` advances `target_chan->pos` by `rand() % min((int)(0.1 * sc->speed), sc->length)` samples so simultaneous bursts (e.g., clustered footsteps or multi-projectile impacts) do not phase-stack into harsh peaks.

### 3.4 First-Person Player Sounds (`is_first_person = 1`)

- Detected when `!is_ambient && !is_ui && entnum == cl.viewentity`.
- Played with `direct = true` (dual-mono `STEREO16` + `AL_SOURCE_RELATIVE = AL_TRUE` + `AL_DIRECT_CHANNELS_SOFT`) so view-weapons stay centered without HRTF coloration.
- Skips wall occlusion tracing and dry/wet decoupling, **but still receives room reverb and listener underwater muffling** inside `qrAudioEfxApplySource` (`QrEfxApplyFirstPerson`):
  - **Direct filter:** bypassed (`AL_FILTER_NULL`) when `wb < 0.01`; otherwise low-pass with `AL_LOWPASS_GAIN = lerp(1.0, 0.85, wb)` and `AL_LOWPASS_GAINHF = lerp(1.0, 0.14, wb)` (`wb = enable_underwater ? clamp(water_blend, 0, 1) : 0`).
  - **Aux reverb send:** detached when `wet_gain <= 0.001`; otherwise low-pass with `AL_LOWPASS_GAIN = lerp(fp_base, fp_water, wb)` where `fp_base = 0.40` (`NORMAL`) / `0.36` (`SUBTLE`) and `fp_water = 0.65` (`NORMAL`) / `0.55` (`SUBTLE`), and `AL_LOWPASS_GAINHF = lerp(0.88, 0.18, wb)`.

### 3.5 2D UI / Menu Sounds (`is_ui = 1`)

- `S_LocalSound` tags `is_ui = 1` with `entnum = cl.viewentity`. It bypasses `SNDAC_MixGainScale`, uses direct stereo playback, and detaches EFX so menus and HUD cues stay crisp and dry even when submerged.

---

## 4. 13-Ray Room Geometry Probing & EFX Reverberation Model

### 4.1 Probe Rays (`QR_AUDIO_PROBE_RAYS = 13`, Z-Up)

| Ray Index | Direction (`qrAudioGetProbeRayDir`) | Elevation | Sky Weight (`qrAudioGetProbeSkyWeight`) |
|---|---|---|---|
| `0..3` | `(+1, 0, 0)`, `(-1, 0, 0)`, `(0, +1, 0)`, `(0, -1, 0)` | `0°` | `0.0` each (`0.00` total) |
| `4..7` | `(±1/√3, ±1/√3, +1/√3)` (`0.57735027`) | `35.26°` | `0.025` each (`0.10` total) |
| `8` | `(0, 0, +1)` (zenith) | `90°` | `0.45` |
| `9..12` | `(±cos65°, 0, sin65°)`, `(0, ±cos65°, sin65°)` (`0.42261826`, `0.90630779`) | `65°` | `0.1125` each (`0.45` total) |

Sky weights sum to exactly `1.00`.

### 4.2 Host Raycasting, Caching & Every-Frame Underwater Update (`Quake/snd_acoustics.c`)

- **Ray length:** `1536 QU` (`48.0 m` at `1/32 m/QU`).
- **Collision mask:** `CONTENTS_SOLID | CONTENTS_SKY` (ignores water/glass/triggers/clips).
- **Hit classification:**
  - `startsolid || allsolid` -> `dist = 0.5 m`, `is_sky = 0`.
  - Hit `CONTENTS_SKY` -> `dist = 24.0 m`, `is_sky = 1`.
  - Open miss (no hit within `48.0 m`) -> `dist = 24.0 m`, `is_sky = (qrAudioGetProbeSkyWeight(i) > 0.0f) ? 1 : 0`.
  - Solid hit -> `dist = clamp(0.5, trace.fraction * 48.0, 24.0) m`, `is_sky = 0`.
- **12 Hz geometry cache:** Retrace only when cache is invalid, listener moved `> 16 QU` (`0.50 m`), or elapsed timer `>= 1/12 s`.
- **Every-frame underwater flag:** Always overwrite `probe.underwater` **every frame** from listener-eye liquid contents (`CONTENTS_WATER`, `CONTENTS_SLIME`, `CONTENTS_LAVA`, and `CONTENTS_CURRENT_*`) **even when geometry rays are cached**, so diving and surfacing respond immediately without up to `83 ms` of lag.
- **SDK aggregation (`qrAudioCombineRoomHits`):** Sky rays add their weight to `sky_fraction` (`[0, 1]`) and are **excluded** from solid-distance mean/median. Solid hits are clamped to `[0.5, 24.0] m` (defaulting to `24.0 m` for both mean and median when all rays hit sky).

### 4.3 EFX Reverb Smoothing & Parameter Formulas (`Source/Audio/AudioEfx.c`)

Frame `dt` is clamped to `[0.0, 0.1] s`. On the first valid probe (`smooth_valid == 0`), all smoothed states snap immediately.

- **Combined room radius:** `dist = clamp(0.6 * median_dist_m + 0.4 * mean_dist_m, 1.5, 24.0) m`.
- **Exponential smoothing time constants:**
  - `room_size_m`: `τ = 0.25 s`
  - `sky_fraction`: `τ = 0.12 s`
  - `water_blend`: `τ = 0.08 s`
  - `wet_gain`: `τ = 0.18 s` in air; `τ = 0.08 s` whenever `water_blend > 0.01` or `underwater == 1`
- **Normalized shaping terms:**
  - `sz = clamp((room_size_m - 2.0) / 10.0, 0.0, 1.0)` (`0` at `2 m` corridor, `1` at `>= 12 m` hall)
  - `enc = clamp(1.0 - sky_fraction * 1.25, 0.0, 1.0)` (fully outdoor at `sky_fraction >= 0.80`)
  - `gain_scale = clamp(reverb_gain / 0.35, 0.0, 2.5)` (`reverb_gain` clamped `0..1`, default `0.35`)
  - `base_wet = 0.85` (`QR_AUDIO_EFX_NORMAL`) or `0.52` (`QR_AUDIO_EFX_SUBTLE`)

| EFX Parameter | Air Target (`wb = 0`) | Underwater Target (`wb = 1`) | Notes |
|---|---|---|---|
| `decay_time` | `lerp(0.28, t_closed, enc)` | `1.50 s` | `t_closed`: `clamp((0.90 + 1.45*sz)*1.05, 0.85, 2.45)` (`NORMAL`) / `clamp((0.75 + 1.15*sz)*0.90, 0.65, 1.75)` (`SUBTLE`) |
| `reflections_delay` | `clamp(0.006 + 0.022*sz, 0.006, 0.032) s` | Same | Scales with room radius |
| `late_reverb_delay` | `clamp(0.012 + 0.028*sz, 0.012, 0.044) s` | Same | Scales with room radius |
| `reflections_gain` | `clamp(1.10 + 0.70*(1 - sz), 0.90, 1.80) * (0.45 + 0.55*enc)` | `0.70` | Early reflections stronger in tight rooms |
| `late_reverb_gain` | `clamp(1.25 + 0.95*sz, 1.10, 2.20) * (0.20 + 0.80*enc)` | `2.80` | Heavy diffuse submerged tail |
| `density` | `clamp(0.65 + 0.30*sz, 0.5, 1.0)` | Same | Higher density in larger halls |
| `diffusion` | `clamp(0.75 + 0.20*sz, 0.5, 1.0)` | Same | Higher diffusion in larger halls |
| `gain_lf` | `0.26` | `0.36` | Bass-safe wet tail keeps sub-bass tight on the dry path |
| `decay_lf_ratio` | `0.58` | `0.66` | Shorter low-end tail to avoid boominess |
| `gain_hf` | `0.82` | `0.14` | Heavy underwater HF roll-off |
| `decay_hf_ratio` | `0.74` | `0.18` | Rapid underwater HF damping |
| `wet_target` | `clamp(base_wet * gain_scale * enc^2 * (0.78 + 0.22*sz), 0, 1)` | `clamp(base_wet * gain_scale * 1.15, 0.35, 1.0)` | Quadratic `enc^2` aggressively dries out outdoor maps |

Fixed effect constants uploaded on both `AL_EFFECT_EAXREVERB` and `AL_EFFECT_REVERB` fallback: `GAIN = 0.85`, `AIR_ABSORPTION_GAINHF = 0.994`, `ROOM_ROLLOFF_FACTOR = 0.0`, `DECAY_HFLIMIT = AL_TRUE`, plus `HFREFERENCE = 4500.0 Hz` and `LFREFERENCE = 250.0 Hz` on `EAXREVERB`.

### 4.4 Delay-Line Reset Protection

Updating structural reverb fields (`decay_time`, `density`, `diffusion`, `decay_hf_ratio`, `decay_lf_ratio`) causes OpenAL Soft to perform a full update that can reset delay lines and click if triggered every frame while moving. `QrEfxCommitRoomChanges` prevents this:

- **Structural update** triggers only when inactive, dirty, **underwater state flipped** (bypasses cooldown immediately), or after the `0.25 s` cooldown expires AND a delta exceeds `decay_time > 0.15 s` or `density / diffusion / decay_hf_ratio / decay_lf_ratio > 0.08`.
- **Lightweight update** (gains and delays only) commits whenever any field differs by `> 5e-4`.

---

## 5. Distance Attenuation, Sound Classification & Decoupled Dry/Wet Mixing

### 5.1 Distance Curve (`qrAudioDistanceAttenuation`)

```c
g = expf(-2.4f * dist_norm); // QR_AUDIO_DIST_EXP_RATE = 2.4f
atten = (g <= 0.005f) ? 0.0f : (g - 0.005f) / (1.0f - 0.005f); // cutoff at dist_norm ≈ 2.208
```

- Dynamic voice: `dist_mult = (attenuation * qrAudioClassAttenuationScale(cls)) / 1000.0f`.
- Static loop: `dist_mult = (attenuation / 64.0f) / 1000.0f`.
- `dist_norm = VectorLength(origin - listener) * dist_mult` (returns `0.0` for direct channels).

### 5.2 Source Classes & Reference Host Tokens (`Quake/snd_acoustics.h`)

Names containing `"nav_editor/"` always stay `QR_AUDIO_CLASS_DEFAULT` with `1.0x` mix trim.

| Class (`QrAudioSourceClass`) | Atten Scale (`qrAudioClassAttenuationScale`) | Gain Boost (`qrAudioClassGainBoost`) | Reverb Weight (`qrAudioClassReverbWeight`) | Host Substring Tokens (case-insensitive) | Host Mix Trim |
|---|---|---|---|---|---|
| `QR_AUDIO_CLASS_EXPLOSION` | `0.30` (carries `~3.3×` farther) | `1.45` | `1.55` | `r_exp`, `expl`, `sboom`, `boom`, `thunder`, `deton`, `blast` | `0.75×` |
| `QR_AUDIO_CLASS_HEAVY_WEAPON` | `0.62` (carries `~1.6×` farther) | `1.15` | `1.25` | `weapons/sgun1`, `weapons/grenade`, `weapons/shotgn2`, `weapons/guncock`, `weapons/lstart`, `weapons/lhit`, `soldier/sattck1`, `enforcer/enfire`, `shambler/sattck1` | `1.00×` |
| `QR_AUDIO_CLASS_DEFAULT` | `1.00` | `1.00` | `1.00` | Everything else | `0.75×` for weapon/ammo pickups (`weapons/pkup`, `weapons/lock4`, `items/ammo`, `items/pack`, `items/backpack`, `ammo_pickup`, `weapon_pickup`, `weap_pickup`), else `1.00×` |

### 5.3 Base Gain & Decoupled Dry/Wet Math (`qrAudioEfxComputeSourceGain`)

- Host base gain (`SNDAL_ChannelBaseGain`):
  ```c
  gain = (ch->master_vol / 510.0f) * sfxvolume; // 0..255 scaled with headroom
  if (!direct) gain *= qrAudioClassGainBoost(cls);
  if (!is_ui)  gain *= SNDAC_MixGainScale(name);
  base_gain = clamp(gain, 0.0f, 4.0f);
  ```
- SDK dry/wet decoupling (active when `efx.active && mode > OFF && wet_gain > 0.001 && !is_ui && !is_ambient && !is_first_person && dry_atten > 0`):
  ```c
  desired_dry = clamp(base_gain * dry_atten, 0.0f, 1.0f);
  desired_wet = clamp(base_gain * powf(dry_atten, 0.55f) * clamp(reverb_weight, 0.1f, 3.0f), 0.0f, 1.0f);
  source_gain = fmaxf(desired_dry, desired_wet); // assigned to AL_GAIN
  dry_scale   = desired_dry / source_gain;
  wet_scale   = desired_wet / source_gain;
  ```
- **Why decouple?** Diffuse room reverb decays more slowly with distance (`pow(dry_atten, 0.55)`) than the direct wave (`dry_atten`). Packing `max(desired_dry, desired_wet)` into `AL_GAIN` and splitting the remainder across the direct and send low-pass gains lets distant explosions and gunfire retain long atmospheric tails without clipping nearby dry transients.

---

## 6. Bidirectional Wall-Thickness Occlusion & Air-Water Boundary Filtering

### 6.1 Host Occlusion Tracer (`Quake/snd_acoustics.c`)

- **Ray budget:** `16` occlusion traces per frame (`SNDAC_RAY_BUDGET_FRAME = 16`). Bypassed when `force_eval` is set or a voice starts/changes `sfx` (`need_snap`).
- **Retrace triggers:** `frame - last_trace_frame >= 4`, source moved `> 4 QU` (`0.125 m`), or listener moved `> 4 QU` (`0.125 m`).
- **Collision mask:** `CONTENTS_SOLID | CONTENTS_CLIP`.
- **Wall-thickness algorithm:**
  1. Forward trace `listener -> source`. If open (and neither `startsolid` nor `allsolid`), `target_occlusion = 0.0`.
  2. Otherwise reverse trace `source -> listener`.
  3. Compute blocked thickness:
     - If `fwd.startsolid || total_dist < 1.0 QU`: return `1.0`.
     - If `rev.startsolid || rev.allsolid || rev_open`: `blocked_u = 128.0 QU` (`4.0 m`).
     - Else: `blocked_u = total_dist * clamp(1.0 - (fwd.fraction + rev.fraction), 0.0, 1.0)`.
  4. Map to occlusion: `target_occlusion = clamp(0.35 + 0.65 * (blocked_u / 128.0), 0.35, 1.0)` (even a thin brush wall starts at `0.35`, reaching `1.0` at `>= 128 QU / 4.0 m` thickness).
- **Smoothing:** Exponential toward `target_occlusion` with `τ = 0.08 s` (`dt` clamped `0..0.1 s`); snaps immediately when a voice starts or changes `sfx`.
- **Air-water boundary:** `across_water = (PointUnderwater(src_pos) != listener_underwater) ? 1 : 0`.

### 6.2 SDK Direct & Send Low-Pass Filters (`qrAudioEfxApplySource`)

For non-UI, non-ambient, non-first-person world voices:

- Effective parameters: `occ = enable_occlusion ? clamp(ac->occlusion, 0, 1) : 0`, `wm = enable_underwater ? fmaxf(wb, ac->across_water ? 0.75f : 0.0f) : 0`.
- **Direct filter** (set to `AL_FILTER_NULL` when `occ < 0.005 && wm < 0.005 && dry_scale > 0.995`):
  - `occ_gain = is_explosive ? (1.0 - 0.28 * occ) : (1.0 - 0.60 * occ)`
  - `occ_gainhf = is_explosive ? (1.0 - 0.88 * occ) : (1.0 - 0.90 * occ)`
  - `water_gain = 1.0 - 0.20 * wm`, `water_gainhf = 1.0 - 0.88 * wm`
  - `AL_LOWPASS_GAIN = clamp(dry_scale * occ_gain * water_gain, 0.01, 1.0)`
  - `AL_LOWPASS_GAINHF = clamp(occ_gainhf * water_gainhf, 0.05, 1.0)`
  - Explosions keep low-end thump (`-28%` vs. `-60%` broad gain) while high frequencies muffle sharply (`-88%` / `-90%`).
- **Aux reverb send filter** (detached when `wet_gain <= 0.001`):
  - `send_occ = is_explosive ? (1.0 - 0.10 * occ) : (1.0 - 0.20 * occ)`
  - `AL_LOWPASS_GAIN = clamp(wet_scale * send_occ * (1.0 - 0.10 * wm), 0.05, 1.0)`
  - `AL_LOWPASS_GAINHF = clamp((1.0 - 0.55 * occ) * (1.0 - 0.78 * wm), 0.08, 1.0)`
  - Reverb sends attenuate less through walls than dry direct sound so booming echoes still wrap around doorways and corridors.

---

## 7. Controls, Runtime Restarts, Telemetry & Headless Testing

| Cvar | Default | Effect | Requires Backend Restart? |
|---|---|---|---|
| `s_openal_hrtf` | `1` | `0` off, `1` required/on, `2` auto | **Yes** |
| `s_openal_hrtf_profile` | `"neutral"` | `"neutral"`, `"kemar"`, or custom dataset name | **Yes** |
| `s_openal_max_sources` | `256` | Voice pool size (`1..1024`) | **Yes** |
| `snd_mixspeed` | `48000` | Context frequency (`8000..192000`, fallback `48000`) | **Yes** |
| `s_efx` | `2` | `0` off, `1` subtle, `2` normal | Live |
| `s_efx_reverb_gain` | `0.35` | Global wet gain multiplier (`0..1`) | Live |
| `s_efx_occlusion` | `1` | Enable wall-thickness occlusion (`0/1`) | Live |
| `s_efx_underwater` | `1` | Enable underwater & `across_water` filtering (`0/1`) | Live |
| `ambient_level` | `0.3` | Area ambient leaf volume scale | Live |
| `ambient_fade` | `100` | Area ambient fade rate (volume units/s) | Live |
| `volume` | `0.7` | SFX master volume | Live |
| `bgmvolume` | `1` | Music stream volume | Live |

- **Batched mode switch (`S_SetSpatialSoundMode`):** Suppress intermediate restart callbacks when updating both `s_openal_hrtf_profile` and `s_openal_hrtf` so switching between off / neutral / KEMAR triggers only **one** backend restart.
- **Window focus pause:** Prefer `ALC_SOFT_pause_device` (`alcDevicePauseSOFT` / `alcDeviceResumeSOFT`); fall back to calling `alSourcePause` on active voices and the music source.
- **Telemetry (`soundinfo`):** Query `qrAudioEfxGetStatus(&efx, &st)` to inspect `available`, `active`, `mode`, `wet_gain`, `decay_time`, `room_size_m`, `sky_fraction`, and `underwater`.
- **Headless CI test (`Misc/audio_regression.c`):** Run tests with `ALSOFT_DRIVERS=null` and deploy `quakeray-neutral.mhr` next to the test executable (`<test_exe_dir>/hrtf/quakeray-neutral.mhr`).

---

## 8. End-to-End Wiring Reference & Critical Porting Pitfalls

```c
/* 1. Startup (STRICT ORDER: HRTF path BEFORE alcOpenDevice!) */
qrAudioConfigureLocalHrtfPath ();
ALCdevice *device = alcOpenDevice (NULL);

QrAudioContextConfig ctx_cfg = {0};
ctx_cfg.hrtf_mode = 1;
ctx_cfg.hrtf_profile = "neutral";
ctx_cfg.sample_rate = 48000;
ctx_cfg.request_efx = 1;
ctx_cfg.max_aux_sends = 2;
ctx_cfg.enable_limiter = 1;

ALCint attrs[20];
char notice[256];
if (qrAudioBuildContextAttrs (device, &ctx_cfg, attrs, 20, notice, (int)sizeof (notice)) < 0)
    return 0;
ALCcontext *ctx = alcCreateContext (device, attrs);
alcMakeContextCurrent (ctx);

char resampler_name[64];
int resampler_idx = qrAudioSelectBestResampler (resampler_name, (int)sizeof (resampler_name));
alDopplerFactor (0.0f);

/* Allocate voice pool (e.g. 256 sources), disable built-in rolloff, set resampler */
for (int i = 0; i < num_sources; ++i)
{
    alSourcef (sources[i], AL_ROLLOFF_FACTOR, 0.0f);
    if (resampler_idx >= 0)
        alSourcei (sources[i], AL_SOURCE_RESAMPLER_SOFT, resampler_idx);
}

QrAudioEfx efx = {0};
qrAudioEfxInit (&efx, device, num_sources); /* 3rd arg = voice slot pool size, NOT max_aux_sends! */
/* Call alListenerf(AL_METERS_PER_UNIT, host_m_per_unit) here if host != 1/32 m/unit. */
for (int i = 0; i < num_sources; ++i)
    qrAudioEfxConfigureSourceDefaults (&efx, sources[i]);

/* 2. Per-frame room probe (cache rays at ~12 Hz, ALWAYS update underwater every frame) */
if (need_room_retrace)
{
    float dist_m[QR_AUDIO_PROBE_RAYS];
    int   is_sky[QR_AUDIO_PROBE_RAYS];
    for (int i = 0; i < QR_AUDIO_PROBE_RAYS; ++i)
    {
        float dir[3];
        qrAudioGetProbeRayDir (i, dir);
        int hit_sky = 0;
        dist_m[i] = TraceWorldAudioRayMeters (listener_pos, dir, 48.0f, &hit_sky); /* clamped [0.5, 24.0] */
        is_sky[i] = (hit_sky || (dist_m[i] >= 24.0f && qrAudioGetProbeSkyWeight (i) > 0.0f)) ? 1 : 0;
    }
    qrAudioCombineRoomHits (dist_m, is_sky, QR_AUDIO_PROBE_RAYS, &cached_probe);
}
cached_probe.underwater = IsPointInLiquid (listener_pos) ? 1 : 0;
qrAudioEfxUpdateRoom (&efx, &cached_probe, &efx_cfg, frame_dt);

/* 3. Per-voice update (slot in [0, num_sources - 1]) */
QrAudioSourceAcoustic ac = {0};
ac.is_ambient = is_area_ambient;
ac.is_ui = is_ui_sound;
ac.is_first_person = (!is_area_ambient && !is_ui_sound && is_local_player);
ac.dry_atten = is_direct ? 1.0f : qrAudioDistanceAttenuation (dist_norm);

if (!is_area_ambient && !is_ui_sound && !ac.is_first_person)
{
    ac.occlusion = EvalSmoothedWallOcclusion (voice_idx, listener_pos, src_pos, frame_dt);
    ac.across_water = (IsPointInLiquid (src_pos) != cached_probe.underwater) ? 1 : 0;
    ac.reverb_weight = qrAudioClassReverbWeight (cls);
    ac.is_explosive = (cls == QR_AUDIO_CLASS_EXPLOSION) ? 1 : 0;
}

float al_gain = qrAudioEfxComputeSourceGain (&efx, &ac, &efx_cfg, base_gain, &ac.dry_scale, &ac.wet_scale);
alSourcef (source, AL_GAIN, al_gain);
qrAudioEfxApplySource (&efx, slot, source, &ac, &efx_cfg);

/* 4. Teardown (STRICT ORDER: EFX shutdown BEFORE destroying context!) */
for (int i = 0; i < num_sources; ++i)
    qrAudioEfxDetachSource (&efx, sources[i]);
qrAudioEfxShutdown (&efx);
alcMakeContextCurrent (NULL);
alcDestroyContext (ctx);
alcCloseDevice (device);
```

### Eight Critical Porting Pitfalls

1. **Calling `qrAudioConfigureLocalHrtfPath()` after `alcOpenDevice()`** — OpenAL Soft will miss `<exe_dir>/hrtf/quakeray-neutral.mhr` and silently fall back to its built-in HRTF.
2. **Passing `max_aux_sends` (`2`) as `qrAudioEfxInit`'s 3rd argument** — the 3rd argument is `max_slots` (your voice pool count, e.g., `256`), not the number of aux sends.
3. **Mixing up audio scale (`1/32`) and visual RT scale (`1/40`)** — always pass **meters** to `qrAudioCombineRoomHits`, dimensionless `dist_norm` to `qrAudioDistanceAttenuation`, and override `AL_METERS_PER_UNIT` right after `qrAudioEfxInit` if your coordinates differ from `1/32 m/unit`.
4. **Routing area ambient beds (`is_ambient = 1`) through EFX or HRTF** — keep non-positional leaf/zone ambiences direct stereo and detached from EFX, while routing localized loops (torches, waterfalls, fans) as positional 3D mono loops (`is_ambient = 0`).
5. **Throttling `probe.underwater` to `12 Hz`** — cache the 13 geometry rays, never the listener liquid check.
6. **Leaving `AL_ROLLOFF_FACTOR = 1.0f` on custom-attenuated 3D voices** — double-attenuates every world sound.
7. **Integer ambient fade accumulators at high FPS** — use a `float` accumulator per ambient channel so small `dt * ambient_fade` steps never truncate to `0`.
8. **Destroying the OpenAL context before `qrAudioEfxShutdown(&efx)`** — leaks EFX objects/filters and causes errors across `snd_restart` cycles.
