# Feature Checklist: Sky, Atmosphere, God Rays & Fog

> **Parent Guide:** [../agent-integration-guide.md](../agent-integration-guide.md) | **API Headers:** `Include/qray/qray.h` | **SDK Scope:** `qray::renderer` | **SDK Version:** `0.94.0` (`QR_API_VERSION 1.12.0000`)

## 1. Scope, Applicability & Mode A vs Mode B Ownership

- **What this feature provides:** Sky geometry tagging and ray-cull masking, color / cubemap / rasterized / physical procedural skies (sun, moon, stars, cirrus, seamless 3D cosmic galaxies/nebulae, ringed planets, shaped clouds + 3D cloud shadows), volumetric god rays and light shafts, level distance fog (`1/m`), and bounded local fog volumes (`m`).
- **Applies to:** Every host rendering outdoor maps, skyboxes, portals to sky, or atmospheric fog.
- **Mode A vs Mode B ownership:**
  - **Mode A (Pure C ABI host):** Host tags all sky surfaces (`SKY-01`), creates cubemaps or uploads rasterized sky (`SKY-02`), and populates `QrDrawFrameSkyParams`, `QrDrawFrameLevelFogParams`, `QrDrawFrameVolumetricParams`, and `qrSetFogVolumes` (`SKY-03`..`SKY-08`).
  - **Mode B (`EditorSceneRuntime` + `EditorFormatAdapter` host):** `EditorSceneRuntime` automatically uploads static sky surfaces, skybox cubemaps, scrolling raster skies (`UploadSky`), celestial sun (`AdvanceCelestialClock` + `UploadSun`), procedural sky/planet/cloud parameters, god rays, and fog (`PopulateDrawFrame`), **provided** the host sets `QrInstanceCreateInfo::allowGeometryWithSkyFlag = QR_TRUE`, tags ALL sky/portal surfaces in its `EditorFormatAdapter` (`EditorSurface::isSky = true`), and forwards any runtime dynamic fog commands (`SetFog` / `fogvars`) in metric `1/m`.

## 2. Lifecycle & Exact Call Order

```text
[Instance Creation]
  Set QrInstanceCreateInfo::allowGeometryWithSkyFlag = QR_TRUE and rasterizedSkyCubemapSize = 512 (> 0)

[Map Load]
  Tag ALL sky brushes & invisible sky portals (incl. SURF_NODRAW | SURF_SKY) -> QR_GEOMETRY_VISIBILITY_TYPE_SKY
  -> (If CUBEMAP sky) qrCreateCubemap (QrCubemapCreateInfo; destroy previous QrCubemap first!)
  -> (If local fog boxes exist) qrSetFogVolumes(instance, count <= 8, pVolumesInMeters)

[Per Frame (inside qrStartFrame .. qrDrawFrame)]
  (If procedural sun enabled) Advance celestial time -> qrUploadDirectionalLight (synced direction!)
  -> (If RASTERIZED_GEOMETRY sky) qrUploadRasterizedGeometry with:
       renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SKY,
       pViewProjection = nullptr, pViewport = nullptr, scissor = {0, 0, 0, 0}
  -> Populate QrDrawFrameSkyParams (skyType, procedural*, godRaysQuality 0..4, lightShafts*, proceduralPlanets[])
  -> Populate QrDrawFrameLevelFogParams (density in 1/meters!) & QrDrawFrameVolumetricParams (volumetricFar in meters)
  -> Include QR_DRAW_FRAME_RAY_CULL_SKY_BIT in QrDrawFrameInfo::rayCullMaskWorld
  -> qrDrawFrame

[Map Unload / Teardown]
  qrSetFogVolumes(instance, 0, nullptr) -> qrDestroyCubemap (before qrDestroyInstance)
```

## 3. Host Implementation Contract Matrix

| ID | Sub-Feature / Behavior | SDK Inputs (Exact Calls, Structs & Non-Zero Fields) | SDK Outputs (Drains / Queries) | Host Responsibilities & Common Stub Traps | Tier | Verification Criterion |
|---|---|---|---|---|---|---|
| `SKY-01` | Sky Surface Visibility Tagging & Ray Cull Mask | `QrInstanceCreateInfo::allowGeometryWithSkyFlag = QR_TRUE`, `QrGeometryUploadInfo::visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_SKY`, `QR_DRAW_FRAME_RAY_CULL_SKY_BIT` in `QrDrawFrameInfo::rayCullMaskWorld` | Primary occluder depth (`g_occluderDepth`) & sky hit classification | Tag **ALL** sky surfaces — including `SURF_NODRAW \| SURF_SKY` sky portals and sky-divider brushes — as `QR_GEOMETRY_VISIBILITY_TYPE_SKY`; never upload sky brushes as `QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0` black quads; never forget `allowGeometryWithSkyFlag = QR_TRUE` or `QR_DRAW_FRAME_RAY_CULL_SKY_BIT`. | `Required` | Sky pixels reveal skybox/procedural sky, occlude geometry behind hills, and prevent particles/smoke from bleeding through sky brushes. |
| `SKY-02` | Base Sky Modes (`COLOR` / `CUBEMAP` / `RASTERIZED_GEOMETRY` / `PROCEDURAL`) | `QrDrawFrameSkyParams` (`skyType`, `skyColorDefault`, `skyColorMultiplier = 0.1f`, `skyColorSaturation`, `skyViewerPosition` in **meters**, `skyCubemap`, `skyCubemapRotationTransform`), `qrCreateCubemap` (`QrCubemapCreateInfo`, `QrCubemapFacePaths`, `QrCubemapFaceData`), `qrDestroyCubemap`, `QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SKY` | `QrCubemap`, sky pass radiance | When uploading `QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SKY`, **MUST** leave `pViewProjection = nullptr`, `pViewport = nullptr`, and `scissor = {0, 0, 0, 0}` (non-null throws `QR_WRONG_ARGUMENT`); pass `skyViewerPosition` in **meters**; destroy stale `QrCubemap` handles on map reload. | `Required` | Cubemap, scrolling Quake raster sky, and flat color skies render at calibrated brightness without validation errors or cubemap leaks. |
| `SKY-03` | Procedural Sky Phase 1 (Sun, Moon, Stars & Atmosphere) | `QrDrawFrameSkyParams` (`proceduralAtmosphereConfigured = QR_TRUE`, `proceduralSunEnabled`, `proceduralSunDirection`, `proceduralSunTint`, `proceduralSunStrength`, `sunDiscColor`, `sunDiscSize`, `proceduralMoon*`, `proceduralStarsEnabled`, `proceduralStarsDensity`, `proceduralStarsIntensity`, `celestialRotationRadians`, `atmosphereDensity`, `atmosphereMie`, `atmosphereOzone`) | Physical Rayleigh/Mie/Ozone sky + visible solar/lunar discs | Set `proceduralAtmosphereConfigured = QR_TRUE` when supplying procedural atmosphere fields; keep `proceduralSunDirection` synchronized with `qrUploadDirectionalLight` (`LGT-03`) so visible sun disc matches cast world shadows. | `Optional` | Horizon scattering, solar/lunar discs, and stars track time-of-day and align 1-to-1 with world shadow direction. |
| `SKY-04` | Procedural Sky Phase 2 (Cirrus, Cosmic Styles, Planets & Cloud Shadows) | `QrDrawFrameSkyParams` (`proceduralCirrus*`, `proceduralCosmicStyle`, `proceduralSpaceFactor`, `proceduralPlanetCount <= 4`, `proceduralPlanets[]` of `QrSkyPlanet`, `proceduralCloudsShapeConfigured`, cloud coverage/scale/detail/type/silverLining/softness) | Seamless 3D deep-space backdrop, ringed planets & 3D cloud shadows | On every enabled `QrSkyPlanet` (`<= QR_MAX_SKY_PLANETS = 4`), pass unit `direction`, unit `ringNormal`, positive `angularRadius`, and `ringInnerRadius < ringOuterRadius`; set `proceduralCloudsShapeConfigured = QR_TRUE` when overriding cloud shape parameters. | `Optional` | Cosmic galaxies/nebulae render seamlessly without cube seams, planets/rings layer behind clouds, and moving cloud shadows sweep across terrain. |
| `SKY-05` | Volumetric God Rays & Light Shafts | `QrDrawFrameSkyParams` (`godRaysEnabled`, `godRaysIntensity`, `godRaysQuality` `0..4`, `godRaysFromSkyTexture`, `godRaysSkyDirection`, `godRaysSkyColor`, `lightShaftsEnabled`, `lightShaftsIntensity`, `lightShaftsResolution`, `lightShaftsDensity`, `lightShaftsAlbedo`, `lightShaftsEmissive`, `lightShaftsSun`) | `RhiRtGodRaysPass` + merged SH4 `CmLightShaftVolume` | Drive quality strictly through per-frame `QrDrawFrameSkyParams::godRaysQuality` (`0..4` -> `sunStepScale`); ensure either `qrUploadDirectionalLight` or `godRaysFromSkyTexture` provides a source, and `SKY-01` tags sky portals so `RG32F` depth bounds cull wall leaks. | `Optional` | Sun shafts stream cleanly through windows, arches, and underwater surfaces without filling indoor rooms with uniform haze. |
| `SKY-06` | Level Distance Fog (`1 / meters`) | `QrDrawFrameInfo::pLevelFogParams` (`QrDrawFrameLevelFogParams`: linear `color`, `density` in **`1 / meters`**, `skyBlend`) | Analytical & froxel distance fog | Convert engine fog density from `1 / host_units` to **`1 / meters`** (`density_per_unit * unitsPerMeter` — multiply, NOT divide!); pass `nullptr` or `density = 0.0f` when fog is disabled so `mediumSigma` stays `0.0f`. | `Conditional` | Distance fog matches authored visibility range in meters and blends smoothly into the horizon/sky. |
| `SKY-07` | Bounded Local Fog Volumes (`meters`) | `qrSetFogVolumes(instance, count, pVolumes)` (`QrFogVolume`, `<= QR_MAX_FOG_VOLUMES = 8`: metric `pointA` & `pointB`, metric `halfExtinctionDistance > 0`, linear `color`, `softface`) | Localized volumetric fog boxes | Convert `pointA`, `pointB`, and `halfExtinctionDistance` (`1 /unitsPerMeter`) to **meters**; clear on map unload via `qrSetFogVolumes(instance, 0, nullptr)`. | `Conditional` | Fog pits, crypt trenches, and hazard rooms attenuate strictly inside their world AABBs and clear on map change. |
| `SKY-08` | Volumetric Far Range (`QrDrawFrameVolumetricParams`) | `QrDrawFrameInfo::pVolumetricParams` (`QrDrawFrameVolumetricParams::volumetricFar` in **meters**) | Volumetric / light-shaft far clip distance | Convert `volumetricFar` to **meters**; leave all other fields in `QrDrawFrameVolumetricParams` at zero (see Section 5). | `Optional` | Extending or tightening `volumetricFar` scales light-shaft reach cleanly in meters. |

## 4. Copy-Paste Minimal Wiring Snippets

### Procedural Sky + God Rays + Metric Level & Local Fog Setup

```cpp
// 1. Per-frame procedural sky & god rays
QrDrawFrameSkyParams sky = {};
sky.skyType = QR_SKY_TYPE_PROCEDURAL;
sky.skyColorDefault = { { 0.35f, 0.50f, 0.75f } };
sky.skyColorMultiplier = 0.1f; // Calibrated baseline (never 64.0f!)
sky.skyColorSaturation = 1.0f;
sky.skyViewerPosition = { { eyeQu[0] * kMetersPerUnit, eyeQu[1] * kMetersPerUnit, eyeQu[2] * kMetersPerUnit } };
sky.proceduralAtmosphereConfigured = QR_TRUE;
sky.proceduralSunEnabled = QR_TRUE;
sky.proceduralSunDirection = { { sunDir[0], sunDir[1], sunDir[2] } }; // Must match qrUploadDirectionalLight!
sky.proceduralSunTint = { { 1.0f, 0.96f, 0.90f } };
sky.proceduralSunStrength = 1.0f;
sky.godRaysEnabled = QR_TRUE;
sky.godRaysIntensity = 1.0f;
sky.godRaysQuality = 2; // 0..4 on QrDrawFrameSkyParams (NOT QrInstanceCreateInfo!)
sky.lightShaftsEnabled = QR_TRUE;
sky.lightShaftsIntensity = 1.0f;
drawInfo.pSkyParams = &sky;

// 2. Metric level fog (density in 1/meters = densityPerQuakeUnit * unitsPerMeter!)
QrDrawFrameLevelFogParams fog = {};
fog.color = { { 0.45f, 0.50f, 0.55f } };
fog.density = engineFogDensityPerUnit * kUnitsPerMeter; // e.g. 0.0005/qu * 40 qu/m = 0.02 /m
fog.skyBlend = 0.85f;
drawInfo.pLevelFogParams = (fog.density > 0.0f) ? &fog : nullptr;

// 3. Optional volumetric far distance in meters
QrDrawFrameVolumetricParams vol = {};
vol.volumetricFar = 2560.0f * kMetersPerUnit; // 64.0 m
drawInfo.pVolumetricParams = &vol;
```

## 5. Critical Invariants, Forbidden Shortcuts & No-Op Fields

- **FORBIDDEN:** Leaving `QrInstanceCreateInfo::allowGeometryWithSkyFlag = QR_FALSE` when any surface uses `QR_GEOMETRY_VISIBILITY_TYPE_SKY` (throws `QR_WRONG_ARGUMENT`).
- **FORBIDDEN:** Passing non-null `pViewProjection` or `pViewport`, or non-zero `scissor`, to `qrUploadRasterizedGeometry` when `renderType == QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SKY`.
- **FORBIDDEN:** Dividing fog density by `unitsPerMeter` instead of **multiplying** (`density` has units of `length^-1`, so `1/unit * units/meter = 1/meter`!).
- **Deprecated / No-Op Fields (Leave Zero — Do Not Wire):**
  - `QrInstanceCreateInfo::godRaysQuality` — unused; set `QrDrawFrameSkyParams::godRaysQuality` (`0..4`) instead.
  - `QrDrawFrameVolumetricParams::enable`, `useSimpleDepthBased`, `ambientColor`, `scaterring`, `sourceColor`, `sourceDirection`, `sourceAssymetry` — bypassed in active RHI shaders; only `QrDrawFrameVolumetricParams::volumetricFar` is read.

## 6. Reference Host Files & Cross-Engine Notes

- **Reference host (Quake / id Tech 1):** See `Quake/gl_sky.c`, `Quake/r_world.c`, `Quake/gl_vidsdl.c`, and `Quake/qr_spatial_adapter.cpp`.
- **Cross-engine adaptations:**
  - **id Tech 3 / RtCW / id Tech 4:** Tag all `surfaceparm sky` / `_skyportal` / `.proc` portal-sky faces with `QR_GEOMETRY_VISIBILITY_TYPE_SKY` (even when `SURF_NODRAW` is also set!), and multiply runtime `fogvars` / `fogParms` density by `unitsPerMeter`.

## 7. Agent Audit Template

Evaluate every row in Section 3 against the target host codebase and assign exactly one status per ID (every `PASS` MUST cite exact `file:line` evidence):
- **`PASS`**: Sky tagging, `allowGeometryWithSkyFlag`, `QR_DRAW_FRAME_RAY_CULL_SKY_BIT`, sky modes, and metric fog conversions (`1/m` and `m`) are completely wired.
- **`PARTIAL`**: Core sky renders, but `SURF_NODRAW` sky portals, cubemap teardown, or `1/m` fog scaling is incomplete.
- **`STUB`**: Hardcoded constant sky color, `QrInstanceCreateInfo::godRaysQuality` wired instead of `QrDrawFrameSkyParams::godRaysQuality`, or unscaled fog units.
- **`MISSING`**: Feature is not wired in the host at all.
- **`N/A`**: Explicitly inapplicable (`Conditional` / `Optional` rows only, with justification).

```markdown
| ID | Status | Host Files / Symbols (`file:line`) | Gap / Evidence |
|---|---|---|---|
| `SKY-01` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `SKY-02` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `SKY-03` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `SKY-04` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `SKY-05` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `SKY-06` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `SKY-07` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `SKY-08` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
```
