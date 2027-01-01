# Reference Example: Wall Impact Decals, Pinned Nails & Weapon Impact Particles

> **Normative contract:** [../features/particles-fx-and-decals.md](../features/particles-fx-and-decals.md) | **Overview:** [README.md](README.md) | **Host references:** `Quake/r_gpu_part.c`, `Quake/r_pinned_nails.c`, `Quake/r_brush.c` | **SDK shader:** [../../Source/Shaders/HLSL/RsDecal.frag.hlsl](../../Source/Shaders/HLSL/RsDecal.frag.hlsl)

This guide documents the exact G-Buffer decal projection setup, procedural pixel-art scorch/wound palettes, moving-brush anchoring, explosion multi-plane blasts, continuous lightning sweep burns, pinned 3D nails, and weapon-impact GPU particle bursts used in QuakeRay.

---

## 1. Projected G-Buffer PBR Decals (`qrUploadDecal`)

QuakeRay stores active decals in a `1024`-slot ring buffer (`MAX_IMPACT_DECALS = 1024`) and re-uploads every live decal each frame **strictly before explosions and smoke**.

### Transform Matrix (`3x4` in World Meters)

`QrDecalUploadInfo::transform` maps the unit cube `[-0.5, +0.5]^3` into world space:

- Column 0: `worldTangent * sizeMeters`
- Column 1: `cross(worldNormal, worldTangent) * sizeMeters`
- Column 2: `worldNormal * depthMeters`
- Column 3: `worldPosMeters`

In `RsDecal.frag.hlsl`, the G-Buffer world position is transformed into local space, clipped to `abs(localPosition) <= 0.5`, and sampled at `uv = localPosition.xy + 0.5`.

### Filtering Flags

- **Static & movable brush decals (`flags = 0`):** project onto static world geometry and dynamic brush entities that were uploaded with `QR_GEOMETRY_UPLOAD_RECEIVE_DECALS_BIT` (`Quake/r_brush.c`). Sky and first-person viewmodel pixels are always rejected.
- **Dynamic-model wound decals (`QR_DECAL_UPLOAD_DYNAMIC_ONLY_BIT`):** project strictly onto dynamic models (monsters / ragdolls) and skip walls — used for bloody nail entry wounds attached to pinned monster nails.

### Surface Probing & Moving-Brush Anchoring

1. **Probe (`ResolveImpactSurface`):** trace world plus solid brush entities along the view ray from `org - 0.35 m * viewDir` (`-14 QU`) to `org + 0.25 m * viewDir` (`+10 QU`). If that misses, fall back to axis-aligned probing (`+/-0.20 m / +/-8 QU` along `+/-X`, `+/-Y`, `+/-Z`).
2. **Sky rejection:** test contents at `pos - 0.05 m * normal` (`-2 QU`) and reject hits backed by `CONTENTS_SKY`.
3. **Moving-brush anchoring:** when `brushEntNum > 0`, convert `(pos, normal, tangent)` into brush-local coordinates (`PinnedNail_WorldToBrushLocal`) and re-evaluate world coordinates each frame (`EvalDecalWorldFrameRO`) while verifying the entity is still active, visible (`alpha > 0`), and has the same brush model.

### Opacity & Blackbody Cooling Curves

- **Opacity:** `1.0` while `age <= holdTime`, then `(1 - (age - holdTime) / fadeTime)^2`. Skip upload once `opacity <= 0.004`.
- **Heat (`emissiveHeat`):** `(1 - age / heatTime)^1.5` while `age < heatTime`, otherwise `0.0`. `RsDecal.frag.hlsl` maps `localHeat` into a physical blackbody ramp written to `ScreenEmisRT` (picked up by bloom):
  - Dark `(0.0, 0.0, 0.0)` -> Cherry `(0.36, 0.016, 0.001)` -> Molten `(1.15, 0.22, 0.014)` -> Hot `(1.85, 0.68, 0.15)`.

### Procedural Pixel-Art Decal Textures

Load nearest-neighbor RGBA textures without mipmaps (`TEXPREF_NEAREST | TEXPREF_NOPICMIP | TEXPREF_ALPHA`), randomly rotated by multiples of 90 degrees per stamp:

- **Scorch palette (RGBA 0..255):**
  - `h` (center hole): `(10, 8, 8, 242)`
  - `c` (core): `(14, 11, 10, 200)`
  - `m` (mid ring): `(26, 22, 19, 128)`
  - `s` (outer soot): `(42, 37, 33, 56)`
- **Blood-nail palette (RGBA 0..255):**
  - `h`: `(44, 2, 2, 242)`
  - `c`: `(56, 3, 2, 224)`
  - `m`: `(92, 6, 4, 150)`
  - `s`: `(112, 10, 7, 72)`
- **Variants:** `0..1` bullet (`8x8`), `2` nail (`8x8`), `3..4` lightning scorch (`8x8`), `5..6` blast scorch (`16x16`), `blood_nail` (`8x8`, bullet variant 2 shape with blood palette).

### Exact Decal Dimensions & Lifetimes

| Impact Type | XY Size (`m` / `QU`) | Z Depth (`m` / `QU`) | `holdTime` | `fadeTime` | `heatTime` | Notes |
|---|---|---|---|---|---|---|
| Bullet / hitscan | `0.1375-0.1875 m` (`5.5-7.5`) | `0.055 m` (`2.2`) | `12.0 s` | `6.0 s` | `0.0 s` | Variants `0..1` |
| Nail (`TE_SPIKE`) | `0.125-0.155 m` (`5.0-6.2`) | `0.055 m` (`2.2`) | `12.0 s` | `6.0 s` | `0.0 s` | Variant `2` |
| Super Nail (`TE_SUPERSPIKE`) | `0.155-0.190 m` (`6.2-7.6`) | `0.055 m` (`2.2`) | `12.0 s` | `6.0 s` | `0.0 s` | Variant `2` |
| Explosion blast | `(1.00-1.30 m) * prox` (`(40-52) * prox`) | `0.20 m` (`8.0`) | `18.0 s` | `8.0 s` | `0.0 s` | Up to 3 planes (see below) |
| Lightning burn | `0.225-0.275 m` (`9.0-11.0`) | `0.075 m` (`3.0`) | `3.8 s` | `3.0 s` | **`1.8 s`** | Continuous sweep (see below) |
| Monster blood-nail wound | `0.125-0.155 m` (super `0.155-0.190 m`) | `0.065 m` (`2.6`) | `45.0 s` | `1.5 s` | `0.0 s` | `QR_DECAL_UPLOAD_DYNAMIC_ONLY_BIT`, offset `-0.00375 m` (`-0.15 QU`) along normal |
| Wall-pin blood wound | `0.170-0.200 m` (`6.8-8.0`) | `0.15-0.35 m` (`6-14`) | Permanent | — | `0.0 s` | `QR_DECAL_UPLOAD_DYNAMIC_ONLY_BIT`, aligned along `-pinDir` |

- **Explosion multi-plane algorithm (`SpawnExplosionDecals`):**
  1. Run `ResolveImpactSurface` (`clearance = 0.05 m / 2.0 QU`) plus 6 axis rays (`+/-X`, `+/-Y`, `+/-Z`) of length **`0.80 m` (`32 QU`)**.
  2. Discard sky-backed hits and hits farther than `0.80 m`.
  3. Deduplicate coplanar hits on the same brush when `dot(n1, n2) > 0.85` and `|planeDist| < 0.30 m` (`12 QU`), keeping the closest hit.
  4. Sort nearest-first and emit up to **3** blast decals (e.g., floor plus two adjacent corner walls) scaled by `prox = 1.0 - 0.35 * (dist / 0.80 m)`.
- **Lightning continuous sweep (`SpawnLightningDecal`):**
  - Track the previous hit (brush-anchored). When `0 <= dt <= 0.22 s` and `dot(lastNormal, hitNormal) > 0.78`:
    - If `dist < 0.075 m` (`3 QU`), refresh the existing decal's `spawnTime` so the spot stays molten.
    - If `0.075 m <= dist <= 2.40 m` (`3..96 QU`), interpolate `clamp(round(dist / 0.105 m), 1, 20)` steps (`4.2 QU` spacing), project each step `+/-0.15 m` (`+/-6 QU`) along the normal, and back-date `spawnTime` by `(1 - t) * min(dt, 0.10 s)` so the burn cools smoothly behind the beam.

---

## 2. Pinned 3D Nails & Stakes (`Quake/r_pinned_nails.c`)

- **Wall nails (`MAX_WALL_PINNED_NAILS = 256`):**
  - Accept wall stick only when `-dot(inDir, hitNormal) >= 0.34` (~70 deg from normal) and no existing wall nail sits within `0.045 m` (`1.8 QU`). Otherwise spawn a 3D nail ricochet burst (`NAIL_3D`).
  - Penetration direction: `normalize(0.85 * inDir - 0.15 * hitNormal)`.
  - Random roll, `embedFrac = 0.40..0.52`.
  - Hold `24.0 s`, then shrink length scale quadratically (`rem^2`) over `1.5 s` (cull below `0.03`).
  - Store brush-local coordinates on movable brushes; eject as a `NAIL_3D` particle if the brush entity disappears.
- **Monster & ragdoll nails (`MAX_MONSTER_PINNED_NAILS = 256`, max `24` per monster):**
  - Trace against the live pose or ragdoll/severed surface triangles (`halfSpan = 1.40 m / 56 QU`, `maxSnapDist = 0.75 m / 30 QU`; direct ragdoll hits use `0.90 m / 36 QU` and `0.60 m / 24 QU`).
  - Store `(i0, i1, i2, bary)` plus encoded `localDir`, `embedFrac = 0.45..0.58`.
  - Hold `45.0 s`, then shrink over `1.5 s`.
  - Eject via `R_GpuParticles_EjectPinnedNail` when the monster gibs, the limb is severed (`severGen` changes), the corpse hides, or the world position jumps `> 0.55 m` (`22 QU`) in a single frame.

---

## 3. Weapon Impact GPU Particle Bursts (`qrSpawnParticleBurst`)

Spawn bursts offset from the wall by `safeOrg = hitPos + 0.0625 m * surfNormal` (`2.5 QU`).

> **Dark-room lighting rule:** Do **not** set `QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT` on wall chips or 3D nails. Without it, `RsGpuParticle.frag.hlsl` lights them from the World Radiance Cache, LightVolume, and underlying surface irradiance so they darken naturally in unlit rooms.

| Burst Layer | `renderMode` | Count | Cone (rad) | Jitter (`m` / `QU`) | Speed (`m/s` / `QU/s`) | Start Size (`m` / `QU`) | `sizeEndScale` | `velocityStretch` | Life (`s`) | `grav` / `drag` / `rest` / `fric` | Linear RGBA & `emission` | Key Flags |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| **Wall chips** (bullet / nail) | `RETRO_SQUARE` | Bullet: `8 * clamp((cnt + 10) / 20, 1, 8)`; nail `10`; super `20` | `0.68` | `0.0375` (`1.5`) | `2.125-5.875` (`85-235`) | `0.0141-0.0234` (`0.5625-0.9375`) | `1.0` | `0` | `3.5-6.5` | `1.18` / `0.42` / `0.42` / `0.62` | fallback `(0.64, 0.59, 0.50, 1) -> (0.42, 0.39, 0.34, 1)`, `emission = 0` | `COLLIDE_WORLD_BIT \| REST_ON_FLOOR_BIT \| SAMPLE_SURFACE_COLOR_BIT \| CLASSIC_DISTANCE_SCALE_BIT \| AFFECTED_BY_MEDIA_BIT \| NO_FLOOR_REST_IN_LIQUID_BIT` |
| **Ricochet sparks** *(1 per 20 chips)* | `SPARK` | Accumulator `acc += chips; sparks = acc / 20` (initial `10`) | `0.28` | `0.020` (`0.8`) | `6.75-18.0` (`270-720`) | `0.0131-0.0300` (`0.525-1.20`) | `0.15` | `0.011` | `0.64-1.58` | `1.15` / `0.65` / `0.58` / `0.25` | `(1.0, 0.78, 0.30, 1) -> (1.0, 0.14, 0.02, 0)`, **`emission = 34.0`** | `COLLIDE_WORLD_BIT \| AFFECTED_BY_VECTOR_FIELDS_BIT \| SELF_LIT_BIT \| ADDITIVE_BLEND_BIT \| AFFECTED_BY_MEDIA_BIT \| EXTINGUISH_IN_LIQUID_BIT` |
| **3D nail ricochet** | `NAIL_3D` | `1` | `0.24` *(eject `0.65`)* | `0.0125` (`0.5`) *(eject `0.030` / `1.2`)* | `3.375-6.00` (`135-240`); grazing `2.875+2.375*g .. 4.875+4.125*g` *(eject `3.00-7.25`)* | `0.254` (`10.17`) | `1.0` | `0` | `10-16` *(eject `8-14`)* | `1.35` / `0.22` / `0.48` / `0.45`, `spinSpeed = 24.0` | `(1, 1, 1, 1)` with `spike.mdl` / `s_spike.mdl` material | `COLLIDE_WORLD_BIT \| REST_ON_FLOOR_BIT \| AFFECTED_BY_MEDIA_BIT` |
| **Lightning blue sparks** | `SPARK` | `28` | `0.85` | `0.0625` (`2.5`) | `3.75-9.00` (`150-360`) | `0.01125-0.0225` (`0.45-0.90`) | `0.14` | `0.014` | `0.16-0.40` | `1.10` / `0.55` / `0.68` / `0.18` | `(0.72, 0.90, 1.0, 1) -> (0.18, 0.45, 1.0, 0)`, **`emission = 30.0`** | `COLLIDE_WORLD_BIT \| SELF_LIT_BIT \| ADDITIVE_BLEND_BIT \| AFFECTED_BY_MEDIA_BIT \| EXTINGUISH_IN_LIQUID_BIT` |
| **Lightning molten slag** | `RETRO_SQUARE` | `4` | `0.95` | `0.050` (`2.0`) | `1.75-5.00` (`70-200`) | `0.0210-0.0380` (`0.84-1.52`) | `0.45` | `0` | `1.4-2.8` | `1.20` / `0.45` / `0.35` / `0.65` | `(1.0, 0.22, 0.006, 1) -> (0.55, 0.045, 0.002, 1)`, **`emission = 76.0`** | `COLLIDE_WORLD_BIT \| REST_ON_FLOOR_BIT \| SELF_LIT_BIT \| AFFECTED_BY_MEDIA_BIT \| EXTINGUISH_IN_LIQUID_BIT \| NO_FLOOR_REST_IN_LIQUID_BIT` |

All flag names above carry the `QR_GPU_PARTICLE_FLAG_` prefix in `Include/qray/qray.h`.

- **Ricochet spark direction:** `normalize(0.5 * surfNormal + 0.5 * reflect(incomingDir, surfNormal))` so sparks follow grazing angles naturally rather than shooting straight back out of the wall.
- **Why `QR_GPU_PARTICLE_FLAG_SAMPLE_SURFACE_COLOR_BIT` matters:** `CmParticleSpawn.comp.hlsl` samples the actual hit texture via `RayQuery`, so brick emits red chips, stone emits beige chips, and metal emits gray chips. The burst's `colorStart` / `colorEnd` values act strictly as fallback colors.
