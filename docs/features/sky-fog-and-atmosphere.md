# Feature Checklist: Sky, Atmosphere, God Rays & Fog

> **Parent Guide:** [../agent-integration-guide.md](../agent-integration-guide.md) | **API Headers:** `Include/qray/qray.h` | **SDK Scope:** `qray::renderer` | **SDK Version:** `0.93.0` (`QR_API_VERSION 1.12.0000`)

## 1. Scope & Applicability

- **What this feature provides:** Sky geometry culling/visibility tagging, flat color / cubemap / rasterized / procedural skies (Phase 1 & Phase 2 planets, cirrus, cosmic backdrop, shaped clouds + cloud shadows), volumetric god rays/light shafts, level distance fog, and local metric fog volumes.
- **Applies to:** Any host rendering outdoor maps, skyboxes, or atmospheric fog.
- **Mandatory vs. optional rule:** Proper sky geometry tagging (`SKY-01`) and `QrDrawFrameSkyParams` population (`SKY-02`) are `Required` for any map with sky; procedural Phase 1/2, god rays, and fog rows depend on host map features and authoring settings.

## 2. Lifecycle & Call Order

```text
[Map Load]
  Tag sky brushes & sky portals (incl. SURF_NODRAW sky) -> QR_GEOMETRY_VISIBILITY_TYPE_SKY
  -> (If using CUBEMAP sky) qrCreateCubemap (destroy old cubemaps cleanly)
  -> (If using local fog) qrSetFogVolumes (<= QR_MAX_FOG_VOLUMES = 8, meters)

[Per Frame (before qrDrawFrame)]
  (If procedural sun enabled) Advance celestial clock -> qrUploadDirectionalLight
  -> (If RASTERIZED sky) qrUploadRasterizedGeometry (QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SKY, null VP/viewport, zero scissor)
  -> Populate QrDrawFrameSkyParams (skyType, procedural*, godRays*, lightShafts*, planets[])
  -> Populate QrDrawFrameLevelFogParams (color, density in 1/m, skyBlend) & optional QrDrawFrameVolumetricParams (volumetricFar in m)
  -> Include QR_DRAW_FRAME_RAY_CULL_SKY_BIT in QrDrawFrameInfo::rayCullMaskWorld
  -> qrDrawFrame

[Map Unload / Teardown]
  qrSetFogVolumes(instance, 0, nullptr) -> qrDestroyCubemap (before qrDestroyInstance)
```

## 3. Host Implementation Contract Matrix

| ID | Sub-Feature / Behavior | SDK Inputs (Calls & Non-Zero Fields) | SDK Outputs (Drains / Queries) | Host Responsibilities & Common Stub Traps | Tier | Verification Criterion |
|---|---|---|---|---|---|---|
| `SKY-01` | Sky Surface Tagging & Ray Cull Mask | `QR_GEOMETRY_VISIBILITY_TYPE_SKY` on `QrGeometryUploadInfo::visibilityType`, `QR_DRAW_FRAME_RAY_CULL_SKY_BIT` in `QrDrawFrameInfo::rayCullMaskWorld` | `RhiRtPrimaryPass` `g_occluderDepth` + sky classification | Tag ALL sky surfaces — including invisible `SURF_NODRAW \| SURF_SKY` portals and sky-portal dividers — as `SKY`; never replace `SKY` triangles with generic `OPAQUE` black quads; always include `QR_DRAW_FRAME_RAY_CULL_SKY_BIT` in `rayCullMaskWorld`. | `Required` | Sky pixels read chosen skybox/procedural sky, block background bleed behind mountains, and never render solid black or void. |
| `SKY-02` | Base Sky Modes (`COLOR` / `CUBEMAP` / `RASTERIZED` / `PROCEDURAL`) | `QrDrawFrameSkyParams::skyType`, `skyColorDefault`, `skyColorMultiplier`, `skyColorSaturation`, `skyViewerPosition`, `qrCreateCubemap`/`qrDestroyCubemap`, `QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SKY` | `QrCubemap`, sky pass output | For `RASTERIZED_GEOMETRY` sky, ALWAYS pass `pViewProjection = nullptr`, `pViewport = nullptr`, and zeroed `scissor` (violating this triggers validation error); destroy stale cubemaps on change; pass `skyViewerPosition` in meters. | `Required` | Skyboxes, scrolling quake skies, and flat ambient skies render at correct orientation, saturation, and parallax. |
| `SKY-03` | Procedural Sky Phase 1 (Sun, Moon, Stars & Atmosphere) | `proceduralAtmosphereConfigured`, `proceduralSunEnabled`/`Direction`/`Tint`/`Strength`, `sunDiscColor`/`sunDiscSize`, `proceduralMoon*`, `proceduralStarsEnabled`/`Density`/`Intensity`, `celestialRotationRadians`, `atmosphereDensity`/`Mie`/`Ozone` | Physical sky + paired sun lighting | Set `proceduralAtmosphereConfigured = QR_TRUE` when filling procedural fields; keep `proceduralSunDirection` synced with `qrUploadDirectionalLight` so visible solar disc aligns with world shadows; pack `skyCloudsQuality` cleanly. | `Optional` | Time-of-day, horizon scattering, visible sun disc, stars, and moonlight align with directional shadows. |
| `SKY-04` | Procedural Sky Phase 2 (Cirrus, Cosmic Styles, Planets & Clouds) | `proceduralCirrus*`, `proceduralCosmicStyle` (`QrCosmicSkyStyle`), `proceduralSpaceFactor`, `proceduralPlanetCount` (`<= QR_MAX_SKY_PLANETS = 4`), `proceduralPlanets[]`, `proceduralCloudsShapeConfigured` + shape/scale/detail/type/silverLining/softness | 3D cloud shadows (`RhiCloudShadowBinding`) across direct, GI, god rays, shafts | Always set valid unit `direction` / `ringNormal` and clamped `angularRadius` on enabled `QrSkyPlanet`s (`ringsEnabled` `ringInnerRadius < ringOuterRadius`); set `proceduralCloudsShapeConfigured = QR_TRUE` if customizing cloud shaping beyond defaults. | `Optional` | Cirrus, cosmic nebula/galaxies, planets with rings, and shaped clouds + moving ground cloud shadows render smoothly. |
| `SKY-05` | Volumetric God Rays & Light Shafts | `godRaysEnabled`, `godRaysIntensity`, `godRaysQuality` (`0..4` -> `sunStepScale`), `godRaysFromSkyTexture`, `godRaysSkyDirection`/`Color`, `lightShaftsEnabled`/`Intensity`/`Resolution`/`Density`/`Albedo`/`Emissive`/`Sun` | Merged `CmLightShaftVolume` SH4 pass + `RhiRtGodRaysPass` | Read/write per-frame `QrDrawFrameSkyParams::godRaysQuality` (`0..4`); note `QrInstanceCreateInfo::godRaysQuality` is ignored by RHI! Ensure directional sun light OR sky bright point exists so god rays have a light source, and keep `RG32F` depth bounds active via sky occluders (`SKY-01`). | `Optional` | Volumetric sun shafts stream cleanly through windows, doorways, and even underwater surfaces (`<= 12.0 m` / `volumetricFar`) without leaking through walls. |
| `SKY-06` | Level Distance Fog | `QrDrawFrameInfo::pLevelFogParams` (`QrDrawFrameLevelFogParams`: linear `color`, `density` in **1/m**, `skyBlend`) | Froxel & analytical distance fog | Convert host fog density from `1 / units` to **`1 / meters`** (`density * unitsPerMeter`) at the spatial boundary! Pass `nullptr` or `density = 0` when the level has no fog so `mediumSigma == 0` stays unattenuated. | `Conditional` | Distance fog attenuates terrain smoothly at authored meter distances and leaves sky blend accurate. |
| `SKY-07` | Local Fog Volumes | `qrSetFogVolumes(instance, count, pVolumes)` (`<= QR_MAX_FOG_VOLUMES = 8`; `pointA`, `pointB`, `halfExtinctionDistance` in **meters**, linear `color`, `softface`) | Bounded local fog boxes | Convert `pointA`, `pointB`, and `halfExtinctionDistance` to **meters**; clear on map unload (`qrSetFogVolumes(instance, 0, nullptr)`). | `Conditional` | Local fog pits/rooms begin and end accurately at volume box bounds. |
| `SKY-08` | Volumetric Far Range (`QrDrawFrameVolumetricParams`) | `QrDrawFrameInfo::pVolumetricParams` -> `volumetricFar` (in **meters**) | `ResolveVolumetricCameraFar` | Convert `volumetricFar` to meters; do **not** rely on legacy fields (`enable`, `useSimpleDepthBased`, `ambientColor`, `scaterring`, `sourceColor`, `sourceDirection`, `sourceAssymetry`), which are bypassed in `CmPrepareFinal.comp.hlsl` while `coreQ2RTX = 1u`. | `Optional` | Adjusting volumetric far range extends/clips volumetric light shafts cleanly without expecting dead legacy scattering params to take effect. |

## 4. Common Partial / Stub Failure Modes

- **`SKY-01` (Missing `SKY` Visibility Tag on Portals/Skies):** Leaving `SURF_NODRAW` sky portals as `OPAQUE` or omitting `QR_DRAW_FRAME_RAY_CULL_SKY_BIT` blocks procedural sky and breaks depth-bounds shaft culling (`RG32F`).
- **`SKY-02` (`QR_WRONG_ARGUMENT` on Raster Sky):** Passing non-null `pViewProjection` / `pViewport` or non-zero `scissor` with `QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SKY`.
- **`SKY-05` (Dead `godRaysQuality` Wiring):** Setting `QrInstanceCreateInfo::godRaysQuality` at startup while leaving `QrDrawFrameSkyParams::godRaysQuality` at `0`.
- **`SKY-06` / `SKY-07` (40x Too-Dense or Invisible Fog):** Passing Quake-unit fog density (`1/qu`) or Quake-unit fog box bounds without converting `unitsPerMeter` / `1/unitsPerMeter`.

## 5. Reference Host & Cross-Engine Notes

- **Reference host (Quake / id Tech 1):** See `Quake/gl_sky.c`, `Quake/r_world.c`, `Quake/gl_vidsdl.c`, and `Quake/qr_spatial_adapter.cpp` for `SURF_SKY` tagging, raster sky draw, procedural/Phase-2 forwarding, and metric fog volume wrappers.
- **Cross-engine adaptations (id Tech 2 / GoldSrc / id Tech 3 / id Tech 4 / custom):**
  - **id Tech 3 / RtCW / id Tech 4:** Convert `fogParms` / `fogvars` / `.proc` portal sky surfaces strictly into `QR_GEOMETRY_VISIBILITY_TYPE_SKY` and mirror shared `EditorSceneRuntime::UploadSky()` when using `EditorFormatAdapter`.

## 6. Agent Audit Template

Evaluate every row in Section 3 against the target host codebase and assign exactly one status per ID:
- **`PASS`**: All SDK inputs are wired with real non-stub values, all SDK outputs/drains are consumed, and host responsibilities hold across all game modules/expansions.
- **`PARTIAL`**: Core call exists, but one or more fields, unit conversions (`1/m`, `m`), or edge cases are missing.
- **`STUB`**: API call is present only as a placeholder (e.g., hardcoded sky color, `godRaysQuality` left unwired, fog density unscaled).
- **`MISSING`**: Feature is not wired in the host at all.
- **`N/A`**: Explicitly inapplicable to this engine/game (only valid for `Conditional` / `Optional` rows with justification).

```markdown
| ID | Status | Host Files / Symbols | Gap / Evidence |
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
