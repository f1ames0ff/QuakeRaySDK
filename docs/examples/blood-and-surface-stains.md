# Reference Example: Liquid Blood Splatter & GPU Surface Stains

> **Normative contract:** [../features/liquids-stains-and-postfx.md](../features/liquids-stains-and-postfx.md) | **Overview:** [README.md](README.md) | **Host references:** `Quake/r_gpu_part.c`, `Quake/r_world.c` | **SDK shaders:** [../../Source/Shaders/HLSL/CmParticleSim.comp.hlsl](../../Source/Shaders/HLSL/CmParticleSim.comp.hlsl), [../../Source/Shaders/HLSL/CmParticleShatter.comp.hlsl](../../Source/Shaders/HLSL/CmParticleShatter.comp.hlsl), [../../Source/Shaders/HLSL/RsGpuFluidResolve.frag.hlsl](../../Source/Shaders/HLSL/RsGpuFluidResolve.frag.hlsl), [../../Source/Shaders/LiquidOptics.hlsli](../../Source/Shaders/LiquidOptics.hlsli), [../../Source/Shaders/SurfaceStains.hlsli](../../Source/Shaders/SurfaceStains.hlsli)

This guide captures the exact dual-layer liquid blood setup, collision-shatter droplets, underwater blood cloud contract, and sparse-tile GPU surface stain configuration used in QuakeRay.

---

## 1. Why QuakeRay's Blood Looks Natural (4 Coupled Mechanisms)

1. **Dual-layer emission (`EmitBloodBurstPair`):** Every impact emits both a heavier **Primary** burst and a faster, finer **Fine** mist layer with distinct cones, drag, speeds, and stain radii.
2. **Screen-space metaball fluid resolve (`QR_GPU_PARTICLE_RENDER_LIQUID`):** In the default mode (`new_blood = 2`), droplets merge inside the fluid field (`kFluidThreshold = 0.26`, soft edge `0.08`), derive meniscus normals via a Sobel height gradient, and shade via **Beer-Lambert** absorption with `sigma = (2.85, 70.0, 85.0) 1/m` (`LiquidOptics.hlsli`). Crushing green and blue produces rich scarlet-crimson even in thin droplets, combined with subtle background refraction (`refractScale = 0.0025`) and GI-lit diffuse scattering (`scatterStrength = 0.220`).
3. **Shatter-on-collision (`QR_GPU_PARTICLE_FLAG_SHATTER_ON_COLLISION_BIT`):** When a Primary droplet strikes solid geometry in `CmParticleSim.comp.hlsl`:
   - First, it stamps a surface stain (`emitSurfaceStainFromHit`) using the real `impactVel` (grazing hits elongate into streaks).
   - Second, it replaces itself with child droplet `#0` and queues a shatter event for `CmParticleShatter.comp.hlsl`, which spawns droplets `#1` and `#2` — **3 droplets spaced ~120 degrees apart** (`basePhi + idx * 2.0943951 +/- 0.225 rad`).
   - Built-in child droplet parameters (`gpuMakeShatterDroplet` in `GpuParticles.hlsli`): size `max(parentSize * 0.42, 0.004 m) -> * 0.55`, life `0.15-0.21 s`, velocity `0.72-0.94 m/s` along blended normal/up plus `0.34-0.58 m/s` radially, `velocityStretch = 0.006`, `gravityScale = 1.0`, `drag = 0.6`, flags `COLLIDE_WORLD | KILL_ON_COLLISION | KILL_ON_LIQUID_ENTRY` (no `LEAVE_STAIN`, no recursive `SHATTER`).
4. **Pure linear dark-red pigments (`G = 0, B = 0`):** Linear `(0.072, 0.0, 0.0) -> (0.028, 0.0, 0.0)` and stain color `(0.068, 0.0, 0.0)` hold saturation cleanly under path-traced lighting and `Q2RTX` tonemapping without neon glow.

---

## 2. Three Host Blood Modes (`new_blood`)

- **`2` (default, recommended):** `QR_GPU_PARTICLE_RENDER_LIQUID` — metaball liquid blood with `SHATTER_ON_COLLISION_BIT` on Primary and `KILL_ON_COLLISION_BIT` on Fine (`countScale = 1.50`).
- **`1`:** `QR_GPU_PARTICLE_RENDER_RETRO_SQUARE` with `KILL_ON_COLLISION_BIT` — classic pixel droplets that stain on impact and disappear (`speedScale = 1.25`, life `1.6-2.8 s` Primary / `1.2-2.2 s` Fine).
- **`3`:** `QR_GPU_PARTICLE_RENDER_RETRO_SQUARE` with `REST_ON_FLOOR_BIT` — pixel droplets that settle on floors (`speedScale = 1.25`, life `13.5-24.0 s` Primary / `9.0-16.5 s` Fine).

---

## 3. Exact Blood Burst Tables (Reference Liquid Mode `new_blood = 2`)

**Origin & direction (`R_GpuParticles_SpawnBlood`):**

- Push `safeOrg` clear of walls by `0.0625 m` (`2.5 QU`) using `ResolveImpactSurface`.
- When a hit direction is supplied, use `sprayDir = normalize(normalize(dir) + (0, 0, 0.12))` with `cone = 0.48 rad`. Otherwise use `surfNormal` with `cone = 0.78 rad`.
- **Visor droplets:** when `allow_screen_blood != 0` (never for the player's own self-blood), blood-drops are enabled, and acid is not suppressing blood, add `QR_GPU_PARTICLE_FLAG_SCREEN_BLOOD_BIT`. `CmParticleSim.comp.hlsl` automatically detects camera proximity (`hitRadius = clamp(0.45 + curSize * 7.5, 0.45, 9.5) m`) and feeds `ScreenLiquids`.

| Blood Emitter | Layer | Count *(includes `1.5x` liquid scale)* | Cone (rad) | Jitter (`m` / `QU`) | Speed (`m/s` / `QU/s`) | Start Size (`m` / `QU`) | `sizeEndScale` | `velocityStretch` | Life (`s`) | `grav` / `drag` / `rest` / `fric` | Linear RGBA | Stain (`R` / `opacity` / `wetness`) |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| **Hit (`SpawnBlood`)** | **Primary** | `round(clamp(cnt * 2, 14, 96) * 1.5)` = `21..144` | `0.48` *(or `0.78`)* | `0.055` (`2.2`) | `1.09-3.59` (`43.75-143.75`) | `0.0225-0.0369` (`0.90-1.475`) *(base `0.72-1.18 * 1.25`)* | `0.90` | `0.012` | `13.5-24.0` | `1.45` / `1.05` / `0.04` / `0.94` | `(0.072, 0, 0, 1) -> (0.028, 0, 0, 1)` | **`0.17 m` (`6.8`) / `0.68` / `0.92`** + `SHATTER` |
| **Hit (`SpawnBlood`)** | **Fine** | `round(clamp(cnt, 8, 48) * 1.5)` = `12..72` | `cone + 0.16` | `0.040` (`1.6`) | `1.72-4.53` (`68.75-181.25`) | `0.0124-0.0200` (`0.494-0.798`) *(base `0.52-0.84 * 0.95`)* | `0.85` | `0.014` | `9.0-16.5` | `1.40` / `1.35` / `0.03` / `0.95` | `(0.060, 0, 0, 1) -> (0.024, 0, 0, 1)` | **`0.10 m` (`4.0`) / `0.50` / `0.85`** + `KILL_ON_COLLISION` |
| **Wall bleed (`SpawnBloodStream`)** | **Main** | `round(clamp(cnt, 1, 32) * 1.5)` | `0.30` | `0.0275` (`1.1`) | `0.30-0.95` (`12-38`) | `0.0194-0.0319` (`0.775-1.275`) *(base `0.62-1.02 * 1.25`)* | `0.90` | `0.012` | `11.0-19.0` | `1.35` / `0.65` / `0.04` / `0.94` | `(0.072, 0, 0, 1) -> (0.028, 0, 0, 1)` | **`0.13 m` (`5.2`) / `0.64` / `0.92`** (`dir = 0.22 * N - 0.96 * Z`) |
| **Wall bleed (`SpawnBloodStream`)** | **Trickle** | `round(max(1, cnt / 3) * 1.5)` | `0.18` | `0.020` (`0.8`) | `0.20-0.60` (`8-24`) | `0.0194-0.0319` (`0.775-1.275`) | `0.90` | `0.012` | `11.0-19.0` | `1.35` / `0.65` / `0.04` / `0.94` | `(0.072, 0, 0, 1) -> (0.028, 0, 0, 1)` | **`0.13 m` (`5.2`) / `0.64` / `0.92`** (`dir = -0.22 * N - 0.96 * Z`) |
| **Gib / chunk trail (`SpawnGibTrail`)** | **1-4 steps** *(step `0.20 m` heavy / `0.35 m` light)* | `round((6 heavy or 3 light) * 1.5)` = `9` or `5` per step | `0.72` | `0.055` (`2.2`) heavy / `0.040` (`1.6`) light | `0.45-1.70` (`18-68`) | `0.02125-0.0350` (`0.85-1.40`) *(base `0.68-1.12 * 1.25`)* | `0.90` | `0.012` | `12.0-22.5` | `1.45` / `0.95` / `0.04` / `0.94` | `(0.066, 0, 0, 1) -> (0.026, 0, 0, 1)` | Heavy: **`0.145 m` (`5.8`) / `0.64` / `0.92`**; Light: **`0.10 m` (`4.0`) / `0.50` / `0.85`** |

All blood stains pass `stain.kind = QR_SURFACE_STAIN_BLOOD`, `stain.heat = 0.0f`, and linear pigment `stain.color = (0.068f, 0.0f, 0.0f)`.

*(In retro modes `new_blood = 1` or `3`: `countScale = 1.0`, `speedScale = 1.25`, `velocityStretch = 0.0`, `sizeScale = 1.05` on Primary/Gib/mode-3 Fine and `0.95` on mode-1 Fine; stain radii are `0.15 m / 0.09 m` for Primary/Fine, `0.115 m` for wall stream, and `0.13 m / 0.09 m` for heavy/light gib trails).*

---

## 4. Liquid Media & Underwater Blood Clouds

1. **Map liquid volumes (`qrSetMediumVolumes`, up to `256` volumes):** Extract water, slime, and lava brush AABBs in meters (`worldFromLocal` mapping `[-1, +1]^3`), set `QR_MEDIUM_VOLUME_PASS_THROUGH_SURFACE_BIT`, and assign priorities `Water = 0`, `Slime = 10`, `Lava = 20`. SDK defaults (`Source/RHI/RhiGpuParticlePass.cpp`):
   - **Water:** `density = 1.0`, `viscosity = 4.0`, `quench = 1.0`, `hazard = 0.0`, `turbStr = 0.45`, `turbFreq = 1.2`
   - **Slime:** `density = 1.35`, `viscosity = 7.5`, `quench = 0.7`, `hazard = 0.35`, `turbStr = 0.25`, `turbFreq = 0.9`
   - **Lava:** `density = 2.4`, `viscosity = 12.0`, `quench = 0.0`, `hazard = 1.5`, `turbStr = 0.20`, `turbFreq = 0.8`
2. **Blood medium response (`ApplyBloodMediumResponse`):**
   - Flags: `QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT | QR_GPU_PARTICLE_FLAG_FLOAT_ON_SURFACE_BIT | QR_GPU_PARTICLE_FLAG_NO_FLOOR_REST_IN_LIQUID_BIT`.
   - `mediumResponse`: `buoyancy = 1.95f`, `dragScale = 2.0f`, `quenchRate = 2.2f`, `hazardDecayRate = 4.5f`, `entrySpeedRetention = 0.14f`, `turbulenceScale = 0.55f`.
3. **Submerged spawn rule (`SDK 0.94.1+`):** When spawning inside a liquid volume:
   - Clear `QR_GPU_PARTICLE_FLAG_SHATTER_ON_COLLISION_BIT`.
   - Multiply `speedMin` and `speedMax` by `0.55f`.
   - Do **not** set `QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT`.
   - **Keep `burst.stain.kind = QR_SURFACE_STAIN_BLOOD`!** `CmParticleSim.comp.hlsl` (`detectLiquidCloudKind`) reads `stain.kind` to convert submerged blood droplets into dispersing underwater blood clouds (`buoyancy <= 0.12`, `dragScale >= 3.2`).

---

## 5. Sparse-Tile GPU Surface Stains (`SurfaceStains.hlsli`)

### SDK Internal Architecture & Exact Constants

- **Tile atlas:** `1,024` sparse tiles (`SURFACE_STAIN_MAX_TILES`), **`1.0 m x 1.0 m`** per tile in world space, `64x64` texels (`56x56` interior + `4`-texel gutter -> **`~1.78 cm/texel`**), `3` mip levels.
- **Spatial indexing:** 6 dominant-axis projections (`+/-X`, `+/-Y`, `+/-Z`), `0.5 m` normal slice thickness (`SURFACE_STAIN_NORMAL_SLICE_SIZE`), `16,384`-slot hash table with LRU eviction.
- **Per-frame budgets:** `1,024` GPU particle events + `128` CPU `qrStampSurfaceStain` events -> up to `4,096` expanded tile stamps (`<= 128` stamps per tile).
- **Shape, streak elongation & pooling (`CmSurfaceStainExpand.comp.hlsl`, `CmSurfaceStainStamp.comp.hlsl`):**
  - Minor radius clamped to `clamp(radius, 0.015, 0.40) m`.
  - Tangential impact velocity above `0.35 m/s` (smoothly ramped to `3.5 m/s`) stretches the major axis up to **`1.8x`** (`clamp(radMinor * lerp(1, min(1.8, 1 + 0.22 * projLen * stretch), oblique), 0.015, 0.42) m`).
  - `256x256` RGBA brush atlas channels: `R = BLOOD`, `G = WATER`, `B = STREAK` (auto-selected when `oblique > 0.75`), `A = SCORCH`. Non-streak stamps add `+/-16%` radial harmonic wobble (2/3/5 lobes) plus random rotation and flips.
  - Overlapping droplets merge commutatively (`outDensity = dst + src * (1 - dst)`), staying seamless across `1.0 m` tile borders.
- **Shading & decay (`SurfaceStains.hlsli`, `RhiSurfaceStainPass.h`):**
  - Pure Beer-Lambert / multiplicative tinting keeps underlying stone/brick detail intact: blood uses `chromaScale = 2.60` (`1.45` acid) and `neutralScale = 0.30` on floors / `0.245` on vertical walls.
  - Wetness decays at `wetDecayRate = 0.018 /s` (**~55 s**); lava heat decays at `heatDecayRate = 0.11 /s` (**~9 s**).
  - As blood dries it darkens monotonically toward coagulated dark red (`dryMult -> (0.14, 0, 0)`). Fresh wet blood applies subtle red subsurface glow (`mfp = (0.045, 0, 0) * (0.5 + 0.8 * density)`) that fades out completely when dry. Clear water darkens porous stone up to `0.50x` and gives mirror roughness `0.006-0.009` when `wetness >= 0.36`.

### Mandatory Host Responsibilities

1. Call `qrClearSurfaceStains(instance)` on every map load/reload.
2. Set `QrDrawFrameTexturesParams::surfaceStainWetReflections = QR_TRUE`.
3. Assign a stable non-zero **`stainObjectId` (`1..4095`)** in `QrGeometryUploadInfo` for every moving brush entity (`Quake/r_world.c`) so stains transform with doors/lifts instead of smearing in air.
4. Stamp CPU-driven stains (e.g., pools under corpses or scorches) with `qrStampSurfaceStain` passing metric `position`, `radius`, `velocity`, unit `normal`, and a non-zero `seed`.
