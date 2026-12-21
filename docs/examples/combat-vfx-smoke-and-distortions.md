# Reference Example: Explosions, Volumetric Smoke, Distortions & Liquid Splashes

> **Normative contracts:** [../features/particles-fx-and-decals.md](../features/particles-fx-and-decals.md), [../features/liquids-stains-and-postfx.md](../features/liquids-stains-and-postfx.md) | **Overview:** [README.md](README.md) | **Host references:** `Quake/r_gpu_part.c`, `Quake/r_smoke.c`, `Quake/rt_distortions.c`, `Quake/rt_weapon_fx.c`, `Quake/r_fluid_fx.c`, `Quake/cl_tent.c`

This guide documents exact parameters for multi-layer GPU explosions, volumetric and legacy smoke trails, overheated weapon barrels, world-space refractive distortions, interactive liquid splashes, and the unified combat event wiring matrix in QuakeRay.

---

## 1. Multi-Layer GPU Explosions (`Quake/r_gpu_part.c`)

Before spawning explosion layers, `ResolveExplosionCone` probes nearby solid geometry with `clearance = 0.0875 m` (`3.5 QU`). If a wall/floor is hit, the burst uses a hemisphere cone half-angle of `1.48 rad` (~85 deg from surface normal); in open air it uses `pi` (full sphere).

| Layer | `renderMode` | Count | Jitter (`m` / `QU`) | Speed (`m/s` / `QU/s`) | Start Size (`m` / `QU`) | `sizeEndScale` | `velocityStretch` | Life (`s`) | `grav` / `drag` / `rest` / `fric` | `emission` | Flags (`QR_GPU_PARTICLE_FLAG_*`) |
|---|---|---|---|---|---|---|---|---|---|---|---|
| **1. Radial sparks** | `SPARK` | `140` | `0.15` (`6.0`) | `9.0-24.0` (`360-960`) | `0.0175-0.040` (`0.7-1.6`) | `0.15` | `0.022` | `0.28-0.70` | `1.15` / `0.65` / `0.58` / `0.25` | **`34.0`** | `COLLIDE_WORLD_BIT \| AFFECTED_BY_VECTOR_FIELDS_BIT \| SELF_LIT_BIT \| ADDITIVE_BLEND_BIT \| AFFECTED_BY_MEDIA_BIT \| EXTINGUISH_IN_LIQUID_BIT` |
| **2. Flash fireballs** | `BILLBOARD` | `28` | `0.25` (`10.0`) | `0.625-2.875` (`25-115`) | `0.35-0.70` (`14-28`) | `1.65` | `0` | `0.08-0.17` | `-0.25` / `2.4` / `0.20` / `0`, `spinSpeed = 2.5` | **`20.0`** | `COLLIDE_WORLD_BIT \| SELF_LIT_BIT \| ADDITIVE_BLEND_BIT \| AFFECTED_BY_MEDIA_BIT \| EXTINGUISH_IN_LIQUID_BIT` |
| **3. Glowing cinders** | `RETRO_SQUARE` | `96` | `0.125` (`5.0`) | `2.25-7.00` (`90-280`) | `0.0225-0.0425` (`0.9-1.7`) | `0.45` | `0` | `0.73-1.50` | `1.25` / `0.45` / `0.40` / `0.65` | **`76.0`** | `COLLIDE_WORLD_BIT \| REST_ON_FLOOR_BIT \| SELF_LIT_BIT \| AFFECTED_BY_MEDIA_BIT \| EXTINGUISH_IN_LIQUID_BIT \| NO_FLOOR_REST_IN_LIQUID_BIT` |

### Explosion Palettes (Linear RGBA)

- **Standard (`TE_EXPLOSION`):** Spark `(1.0, 0.78, 0.30, 1) -> (1.0, 0.14, 0.02, 0)`; Flash `(1.0, 0.62, 0.18, 0.85) -> (0.90, 0.12, 0.01, 0)`; Cinders `(1.0, 0.22, 0.006, 1) -> (0.15, 0.010, 0.0005, 1)`.
- **Tarbaby (`TE_TAREXPLOSION`):** Spark `(0.95, 0.42, 0.90, 1) -> (0.42, 0.06, 0.48, 0)`; Flash `(0.90, 0.25, 0.80, 0.85) -> (0.35, 0.04, 0.42, 0)`; Cinders `(0.92, 0.65, 0.22, 1) -> (0.35, 0.06, 0.40, 1)`.
- **Palette-mapped (`TE_EXPLOSION2`):** `colorStart .. colorStart + colorLength - 1` converted to linear (`flashStart.a = 0.80`, `cinderEnd.a = 1.0`).

Pair every explosion with `RT_ExplosionGlowAdd` (radius `6.4 m / 256 QU`, duration `5.0 s`) to illuminate nearby raster particles, plus up to 3 blast decals (see [weapon-impacts-and-decals.md](weapon-impacts-and-decals.md)).

---

## 2. Volumetric & Legacy Smoke (`Quake/r_smoke.c`, `Quake/rt_weapon_fx.c`)

- **Render mode:** Call `qrSetSmokeRenderMode(instance, QR_SMOKE_RENDER_MODE_VOLUMETRIC)` (`r_smoke = 2`, default) for 3D ray-marched lit smoke (refracted behind glass and water), or `QR_SMOKE_RENDER_MODE_LEGACY` (`r_smoke = 1`).
- **Pools & rate limit:** `SMOKE_MAXPUFFS = 2048` (oldest-evicting ring) and `BARREL_SMOKE_MAXPUFFS = 64`. Projectile trail calls are rate-limited to `72 Hz` (`Quake/cl_main.c`).
- **Trail `sizeScale`:** Rocket = **`0.22`**, Grenade = **`0.18`**, Lavaball = **`0.25`**.

### Projectile Smoke Puff Defaults

| Parameter | Metric Value | Quake Units / Cvar |
|---|---|---|
| Lifetime | `1.8 s * rand(0.75..1.25)` | `r_smoke_life = 1.8` |
| Base start size | `0.40 m * sizeScale * rand(0.7..1.3)` | `r_smoke_size = 16` *(rocket `~0.088 m`, grenade `~0.072 m`)* |
| Expansion rate | `+2.20 m/s * sizeScale` | `r_smoke_growth = 88` *(rocket `+0.484 m/s`, grenade `+0.396 m/s`)* |
| Trail spacing | `max(0.01875 m, 0.125 m * sizeScale * 4.5)` | `r_smoke_spacing = 5` (cap `48` puffs/step) |
| Position jitter | `min(0.05 m, baseSize * sizeScale * 0.55)` | `min(2.0 QU, ...)` |
| Initial velocity | `-3.2 m/s` along dir `+ 1.6 m/s` up `+/- 1.12 m/s` | `r_smoke_drift = 128`, `r_smoke_rise = 64`, jitter `0.35 * drift` |
| Velocity damping | `vel *= exp(-5.0 * dt)` | `r_smoke_damp = 5` (slides along solids) |
| Color / alpha / density | RGB `(0.4, 0.4, 0.4)`, alpha `1.0 * (sizeScale < 0.15 ? 0.55 : 0.72) * rand(0.75..1.05)`, density `1.6` | `r_smoke_color`, `r_smoke_alpha`, `r_smoke_density` |
| `smokeNoise` | `{2.0 /m, 4.0 /m, 4.0 /m, 0.20 m/s}` | `r_smoke_shape = 0.05`, `medium = 0.1`, `detail = 0.1`, `wind = 8` |
| `smokeLook` | `{1.0, 0.25, 2.0, 1.0}` | `displace`, `breakup`, `edge_power`, `edge_gain` |

### Vertex Packing & Blending Rules

Sort puffs **back-to-front** before uploading 6 vertices (2 triangles) per puff via `qrUploadRasterizedGeometry`:

- `pipelineState`: `QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE | QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST | QR_RASTERIZED_GEOMETRY_STATE_SMOKE` (**never** combine with `PARTICLE`, `PARTICLE_SPRITE`, or `DEPTH_ONLY`, which returns `QR_WRONG_ARGUMENT`).
- Premultiplied blending: `blendFuncSrc = QR_BLEND_FACTOR_ONE`, `blendFuncDst = QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA`.
- Vertex layout: `position` = center (`m`), `texCoord` = `{-1..+1, -1..+1}`, `normal` = `{age01, curSizeMeters, seed}`, `texCoordLayer1` = `{curAlpha, density}`, `packedColor`, `cluster` (use `QR_CLUSTER_NONE` on clusterless hosts).

### Overheated Weapon Barrel Wisps & Tip Glow (`Quake/rt_weapon_fx.c`)

- Each weapon tracks `heat` in `[0..1]`, cooling `6x` faster when submerged:
  - Shotgun: `+0.050/ammo`, `cool = 0.055/s`, smoke threshold `0.18`
  - Super Shotgun: `+0.030/ammo`, `cool = 0.055/s`, smoke threshold `0.18`
  - Nailgun: `+0.017/ammo`, `cool = 0.075/s`, smoke threshold `0.38`
  - Super Nailgun: `+0.005/ammo`, `cool = 0.050/s`, smoke threshold `0.25`
  - Grenade / Rocket Launcher: `+0.11/ammo`, `cool = 0.080/s`, smoke threshold `0.40`
  - Lightning: `+0.024/ammo`, `cool = 0.10/s`, smoke threshold `0.55`
- **Barrel wisps:** RGB `(178, 182, 190)`, density `1.35`, size `(0.0388-0.0475 m) * vm_scale`, growth `(0.120-0.155 m/s) * vm_scale`, life `0.75-1.05 s`, fade-in `0.12 s`, `smokeLook = {0.38, 0.32, 1.65, 1.0}`, `smokeNoise = {12.8.. * freq_scale /m, ..., 0.15 m/s}`.
- **Tip glow:** `QR_GEOMETRY_UPLOAD_VERTEX_EMISSION_BIT` heated front zone (`17%-25%` of barrel length) above `heat = 0.35` (`0.25` for lightning).

---

## 3. World-Space Refractive Distortions (`qrUploadDistortions`, `Quake/rt_distortions.c`)

Upload up to `QR_MAX_DISTORTION_PRIMITIVES = 64` primitives per frame. When zero are active, call `qrUploadDistortions(instance, 0u, NULL)` so previous-frame warps never stick. Default `QrPostEffectsDistortionParams` scales: `heatHazeScale = 1.0`, `shockwaveScale = 1.0`, `vortexScale = 1.0`, `chromaticScale = 1.0`, `maxPixelOffset = 48.0`, `quality = 1`.

| Effect | `QrDistortionType` | Radius (`m` / `QU`) | Height / Thickness (`m` / `QU`) | Duration | `strength` | `freq` / `speed` / `disp` / `rim` | Curve / Placement |
|---|---|---|---|---|---|---|---|
| **Explosion shockwave** | `QR_DISTORTION_TYPE_SHOCKWAVE` | `0.25 -> 5.25 m` (`10 -> 210`) | `0.80 -> 1.30 m` (`32 -> 52`) | `0.54 s` | `1.85` | `1.6` / `2.4` / `0.85` / `0.35` | `ease = 1 - (1 - t)^3`, `fade = fadeIn * (1 - ease)^1.25` |
| **Tarbaby shockwave** | `QR_DISTORTION_TYPE_SHOCKWAVE` | `0.25 -> 5.95 m` (`10 -> 238`) | `0.80 -> 1.30 m` (`32 -> 52`) | `0.62 s` | `1.85` | `1.6` / `2.4` / `0.85` / `0.35` | Same curve |
| **LavaSplash shockwave** | `QR_DISTORTION_TYPE_SHOCKWAVE` | `0.25 -> 4.55 m` (`10 -> 182`) | `0.80 -> 1.30 m` (`32 -> 52`) | `0.55 s` | `1.00` | `1.6` / `2.4` / `0.85` / `0.35` | Same curve |
| **Teleport vortex** | `QR_DISTORTION_TYPE_VORTEX` | `2.10 m * (0.75 + 0.35 * sin(pi * t))` (`84`) | `2.94 m` (`R * 1.4`) | `0.80 s` | `1.45` | `4.0` / `2.5` / `0.60` / `0.25` | `fadeOut = clamp((1 - t) / 0.45, 0, 1)` |
| **Rocket nozzle** | `QR_DISTORTION_TYPE_HEAT_HAZE` | `0.325 m` (`13`) | `0.45 m` (`18`) | Live | `0.68` | `4.2` / `2.6` / `0.22` / `0` | `-0.35 m` (`-14 QU`) behind rocket center, `-0.125 m` Z |
| **Rocket wake trail** *(<= 24 slots)* | `QR_DISTORTION_TYPE_HEAT_HAZE` | `0.30 -> 0.60 m` (`12 -> 24`) | `0.50 -> 1.15 m` (`20 -> 46`) | `0.55 s` | `0.68` | `3.8` / `2.3` / `0.22` / `0` | Every `0.65 m` (`26 QU`), rises `+0.60 m/s` (`24 QU/s`), `fade = fadeIn * (1 - t)^2` |
| **Flying grenade** | `QR_DISTORTION_TYPE_HEAT_HAZE` | `0.30 m` (`12`) | `0.325 m` (`13`) | Live | `0.60` | `4.4` / `2.2` / `0.18` / `0` | `-0.1125 m` (`-4.5 QU`) Z |
| **Small flame / torch** | `QR_DISTORTION_TYPE_HEAT_HAZE` | `0.475 m` (`19`) | `1.35 m` (`54`) | Continuous | `0.74` | `2.80` / `1.40` / `0.14` / `0` | Cull `> 35 m` (`1400 QU`), dedup `0.45 m` (`18 QU`), sorted nearest-first |
| **Large flame / brazier** | `QR_DISTORTION_TYPE_HEAT_HAZE` | `0.75 m` (`30`) | `2.00 m` (`80`) | Continuous | `0.88` | `2.45` / `1.35` / `0.16` / `0` | Same cull/dedup |
| **Overheated barrel haze** | `QR_DISTORTION_TYPE_HEAT_HAZE` | `(0.1625-0.2625 m) * vm_scale` (`6.5-10.5`) | `(0.325-0.425 m) * vm_scale` (`13-17`) | While hot | `(0.55-0.90) * glow` | `14.0` / `0.32` / `0.06` / `0` | Above barrel tip; disabled underwater |

---

## 4. Interactive Liquid Splashes (`qrSpawnLiquidSplash`, `Quake/r_fluid_fx.c`)

Always binary-search the exact **air-to-liquid surface intersection point** (never submit a deep submerged entity center):

- **Hitscan gunshot:** `sizeScale = clamp(0.34 + 0.012 * count, 0.35, 0.80)`, `impactEnergy = 1.15`, `vel = dir * 4.5 m/s` (`180 QU/s` from air) or `3.5 m/s` (`140 QU/s` generic trace).
- **Nail / Super Nail:** `sizeScale = 0.36 / 0.50`, `impactEnergy = 1.00 / 1.25`.
- **Lightning beam:** `sizeScale = 0.55`, `impactEnergy = 1.30`.
- **Explosion (inside liquid or within `0.85 * radius` above it):** `radius = 3.2 m` (`128 QU`; tarbaby `3.6 m / 144 QU`), `sizeScale = 2.2` (`2.5` tarbaby) `* atten`, `impactEnergy = 2.0` (`2.3` tarbaby) `* atten`.
- **Close-range slime:** add `QR_LIQUID_SPLASH_SCREEN_DROPS_BIT` when `medium == QR_PARTICLE_MEDIUM_SLIME` and camera distance `< 2.4 m` (`96 QU`).
- **Entity plunge burst (`R_GpuParticles_WaterSplash`):** plays `misc/h2ohit1.wav` and emits a 2-layer `QR_GPU_PARTICLE_RENDER_LIQUID` crown (`20-96` drops, cone `0.55 rad`) plus fine spray (`14-64` drops, cone `1.15 rad`) tinted for water, slime, or self-lit lava (`emission = 6.0`).

---

## 5. Unified Combat Event Wiring Matrix (`Quake/cl_tent.c`)

| Combat Event | Synchronized Host + SDK Calls |
|---|---|
| **Bullet wall hit (`TE_GUNSHOT`)** | `R_FluidFX_OnGunshot` -> `R_ParticleGunshot` (`RETRO_SQUARE` chips + 1:20 `SPARK` + bullet decal) |
| **Nail / Super Nail wall hit (`TE_SPIKE` / `TE_SUPERSPIKE`)** | `R_FluidFX_OnSpikeImpact` -> `R_GpuParticles_SpikeImpact` (chips + 1:20 sparks + nail decal + wall pin or 3D `NAIL_3D` ricochet) + `tink1`/`ric1..3` audio |
| **Monster blood hit (`color 64..79`)** | `R_PinnedNails_TryMonsterImpact` (if tracked spike -> 3D nail + `DYNAMIC_ONLY` blood-nail decal) -> `R_GpuParticles_SpawnBlood` (dual-layer `LIQUID` + `SHATTER` + `LEAVE_STAIN` + `SCREEN_BLOOD_BIT`) |
| **Lightning beam (`TE_LIGHTNING1..3`)** | `QR_PhysicsCore_SweepRagdolls` -> `R_FluidFX_OnBeam` -> `R_GpuParticles_LightningImpact` (`28` blue sparks + `4` molten slag + continuous sweep decal with `heat = 1.8 s`) |
| **Flying rocket / grenade** | `R_SmokeTrail` (`0.22` / `0.18` volumetric smoke at `72 Hz`) + `RT_Distortion` (nozzle/grenade `HEAT_HAZE` + rocket wake trail every `0.65 m`) + dynamic light |
| **Explosion (`TE_EXPLOSION` / `TAR` / `EXPLOSION2`)** | `R_FluidFX_OnExplosion` + `RT_ExplosionGlowAdd` + `R_GpuParticles_Explosion` (`140` sparks + `28` flashes + `96` cinders + up to `3` blast decals) + `RT_Distortion_SpawnShockwave` (`5.25 m`, `0.54 s`, `strength = 1.85`) + `QR_Physics_RecordExplosion` (`5.5 m` impulse + dismemberment) + explosion audio |
| **Teleport (`TE_TELEPORT`)** | Teleport particles + `RT_Distortion_SpawnVortex` (`2.10 m`, `0.80 s`, `strength = 1.45`) |
