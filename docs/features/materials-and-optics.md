# Feature Checklist: Materials, Transparency, Overlays & Liquid Optics

> **Parent Guide:** [../agent-integration-guide.md](../agent-integration-guide.md) | **API Headers:** `Include/qray/qray.h`, `editor/EditorMaterial.h`, `editor/EditorOverlayPipeline.h` | **SDK Scope:** `qray::renderer` + optional `editor/` shared pipeline | **SDK Version:** `0.93.0` (`QR_API_VERSION 1.12.0000`)

## 1. Scope & Applicability

- **What this feature provides:** PBR texture binding and color-space contracts, alpha cutouts, animated/updateable materials, Relief POM height mapping, water/acid/caustics optics, glass refraction, subsurface scattering (SSS), multi-stage overlays, and categorized decals/overlays.
- **Applies to:** All hosts uploading textures/materials directly (`qrCreateMaterial`) or sharing `EditorMaterial` / `EditorOverlayPipeline`.
- **Mandatory vs. optional rule:** Static PBR creation (`MAT-01`) is `Required`; remaining rows are `Conditional` based on whether the host engine/game includes cutouts, video textures, liquids, glass, organic SSS, or multi-stage overlays.

## 2. Lifecycle & Call Order

```text
[Texture / Material Load]
  Preprocess cutout alpha-0 neighbor RGB dilation + keep full normal/gloss res (<= 2048 px)
  -> Pack Normal.a in strict priority: SSS mask -> glass transparency -> texture_height -> 255
  -> qrCreateMaterial / qrCreateAnimatedMaterial (flags: UPDATEABLE_BIT for video/dynamic UI)

[Geometry Submission]
  Static / Dynamic qrUploadGeometry:
    - passThroughType: OPAQUE / ALPHA_TESTED / MIRROR / WATER_* / GLASS_REFLECT_REFRACT / ACID_*
    - Flags: WATER_PARAMS_BIT (+ waterParams), SUBSURFACE_BIT (+ subsurface*), TURB_WARP_BIT,
             TEXCOORD_TRANSFORM_BIT (NOT EXACT_NORMALS_BIT on water -> preserves WaterSmoothing!)
    - layerColors[1..2]: glassColor, glassIor, metric glassThickness, Relief POM parallax_scale

[Per Frame]
  qrChangeAnimatedMaterialFrame / qrUpdateMaterialContents (inside started frame)
  -> Populate QrDrawFrameReflectRefractParams (media, IOR, water/acid extinction, caustics*)
  -> qrUploadRasterizedGeometry overlays (with QR_RASTERIZED_GEOMETRY_STATE_TEXCOORD_TRANSFORM if tcMod)
  -> (Shared editor hosts) Re-upload static world if sceneRuntime.HasForceRasterizedSetChanged()

[Unload / Teardown]
  qrDestroyMaterial for every persistent QrMaterial before qrDestroyInstance
```

## 3. Host Implementation Contract Matrix

| ID | Sub-Feature / Behavior | SDK Inputs (Calls & Non-Zero Fields) | SDK Outputs (Drains / Queries) | Host Responsibilities & Common Stub Traps | Tier | Verification Criterion |
|---|---|---|---|---|---|---|
| `MAT-01` | Static PBR Material Creation & Color Spaces | `qrCreateMaterial` (`QrMaterialCreateInfo`: sRGB `pDataAlbedoAlpha`, linear `pDataRoughnessMetallicEmission`, linear `pDataNormal`, `texSwizzling`, `filter`, `addressModeU/V`, `mipmapMode`) | `QrMaterial`, `qrDestroyMaterial` | Keep albedo sRGB and RME/normal strictly linear; set `QR_TEXTURE_SWIZZLING_ROUGHNESS_METALLIC_EMISSIVE` cleanly; do not downsample high-res normal/gloss maps down to low-res albedo sizes; destroy all handles on unload/teardown. | `Required` | Albedo, gloss/roughness, normal relief, and emission match PBR calibration without washed-out gamma or blurred bump maps. |
| `MAT-02` | Pass-Through Classification & Cutout RGB Bleeding | `QrGeometryUploadInfo::passThroughType` (`OPAQUE`, `ALPHA_TESTED`, `MIRROR`, `GLASS_*`, `WATER_*`, `ACID_*`), `QR_GEOMETRY_UPLOAD_ALPHA_TRANSMISSION_BIT`, `defaultRoughness`/`Metallicity`/`Emission` | `QrResult` | Dilate RGB from opaque neighbor pixels into every `alpha == 0` texel on binary cutouts (`{` GoldSrc, Q2 index-255, grate PNG/TGA) to prevent dark bilinear fringes; keep `Cutout` threshold `(r+g+b)/3*a + a >= 0.5` in mind; promote chrome/mirrors accurately. | `Conditional` | Fences, grates, and foliage show clean crisp edges with zero black borders; mirrors reflect sharply. |
| `MAT-03` | Animated & Updateable Materials (`animMap` / Video) | `qrCreateAnimatedMaterial` -> `qrChangeAnimatedMaterialFrame`; `QR_MATERIAL_CREATE_UPDATEABLE_BIT` -> `qrCanUpdateMaterialContents` -> `qrUpdateMaterialContents` | `QrBool32`, `QrResult` | Call `qrChangeAnimatedMaterialFrame` strictly inside an active `qrStartFrame`/`qrDrawFrame` pair; retain CPU RGBA buffers on UI/dynamic textures so filter mode reloads (`nearest`/`linear`) rebuild cleanly without turning black. | `Conditional` | Animated wall shaders (`animMap`), cinematics, and live monitor screens update smoothly across frames and filter toggles. |
| `MAT-04` | Relief POM & `Normal.a` Priority Packing | `layerColors[2].data[2]` = `parallax_scale` (`[0, 0.25]`), normal map bound with `Normal.a` height luminance, layer-2 albedo UNBOUND (`QR_NO_MATERIAL`) | Shader `setupParallaxGeometry` & `computeParallaxCavityAO` | Never overwrite `Normal.a` blindly to `255` when height/POM is present; respect `Normal.a` priority (SSS mask -> glass transparency -> `texture_height` -> `255`); disable POM on glass/water/SSS surfaces; note `QR_GEOMETRY_UPLOAD_SUBSURFACE_BIT` and `GLASS` supersede POM. | `Conditional` | Relief POM bricks/cobbles show depth parallax and clean cavity shading without double-darkening against SSDO. |
| `MAT-05` | Water & Acid Surface Optics & Normal Smoothing | `QR_GEOMETRY_UPLOAD_WATER_PARAMS_BIT`, `QrWaterMaterialParams` (`mode` Auto/Volume/Waterfall, `color`, `transparency`, `ior`, `thickness`, `waveSpeed`/`Strength`/`Scale`, `flowStretch`, `textureBlend`, `scrollU/V`, `foam*`), `QR_GEOMETRY_UPLOAD_TURB_WARP_BIT`, `QrDrawFrameReflectRefractParams` | Smooth welded water via `WaterSmoothing` | Keep `QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT` **cleared** on water/acid surfaces (setting it disables `WaterSmoothing` normal welding and causes faceted creases); convert `thickness`, `waterWaveSpeed`, and `waterTextureAreaScale` to meters; pass non-zero `maxReflectRefractDepth`. | `Conditional` | Pools and waterfalls refract/reflect smoothly with coherent waves, shore/waterfall foam, and Beer-Lambert absorption. |
| `MAT-06` | Hybrid Stylized Water & Acid Caustics | `QrDrawFrameReflectRefractParams` (`causticsConfigured`, `causticsEnabled`, `causticsIntensity`, `causticsReflectedIntensity`, `causticsScale`, `causticsDispersion`, `causticsMaxDistance` in m) | GPU `WaterCaustics` pass | Caustics default to **ON** when `causticsConfigured == QR_FALSE`. **Trap:** setting `causticsConfigured = QR_TRUE` on a zero-initialized struct silently sets `causticsEnabled = 0`, `intensity = 0`, `maxDistance = 0` and kills caustics completely! Convert `causticsMaxDistance` to meters. | `Conditional` | Refracted caustics appear underwater and reflected caustics bounce onto cave ceilings/walls above pools. |
| `MAT-07` | Glass Optics & Behind-Glass Particle Support | `QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT`, `QR_GEOMETRY_UPLOAD_GLASS_CUTOUT_BIT`, `layerColors[1]` RGB glass tint, `layerColors[2].data[0]` per-pane `glassIor` / `data[1]` metric `glassThickness`, `QrDrawFrameReflectRefractParams::glassShadows`/`glassDenoise`/`glassParticles` | Clean refracted cutouts & particles | Convert per-pane `glassThickness` to meters even on dynamic glass entities (`EditorSpatial` boundary); enable `glassParticles` when pairing with `PARTICLE_SPRITE` + `qrSetParticleProxyGate` so particles behind glass refract properly. | `Conditional` | Windows refract with physical Fresnel/tint/absorption, cast tinted/clean shadows, and show refracted particles behind panes. |
| `MAT-08` | Subsurface Scattering (SSS) | `QR_GEOMETRY_UPLOAD_SUBSURFACE_BIT`, `subsurfaceColor` (linear RGB), `subsurfaceRadius` (meters), `subsurfaceStrength`, optional SSS mask in `Normal.a` | Subsurface translucency pass | Set on `OPAQUE` or `ALPHA_TESTED` organic/cloth/foliage surfaces only (`strength > 0 && radius > 0`); convert `subsurfaceRadius` to meters; never pass negative/zero thickness surprises. | `Conditional` | Leaves, curtains, skin, and organic banners softly transmit backlight with zero NaNs or fireflies. |
| `MAT-09` | Multi-Stage Raster Overlays, `force_rasterize` & Cutout Underlays | `qrUploadRasterizedGeometry` (`RENDER_TYPE_DEFAULT`), `QR_RASTERIZED_GEOMETRY_STATE_TEXCOORD_TRANSFORM`, `texCoordOffset`/`texCoordScale`, `EditorMaterialPromotesOverlayToTraced`, `cutoutFrameUnderlay` | `HasForceRasterizedSetChanged()` | Always set `TEXCOORD_TRANSFORM` (`256`) whenever `texCoordOffset` scrolls, or offset is silently ignored; obey unsupported blend rules (no `DST_ALPHA`, subtract/min/max, or separate alpha factors); handle `force_rasterize` static rebuilds; include cutout underlays under alpha-hole grates/monitors. | `Conditional` | Scrolling lava/rune overlays animate smoothly; toggling `force_rasterize` moves surfaces immediately without duplicates. |
| `MAT-10` | Decals & Overlays Mode Classification & Instance Tint | Host adapter sets `EditorOverlayCategory` (`Decal`, `Signage`, `FakeShadow`, `FakeFlare`, `SpriteFx`) + `EditorOverlaySurface::instanceColor[3]` / `hasInstanceColor = true` / `instanceTag` | `SplitEditorSceneOverlayInstances` (`<level>: overlays:`) | Never hardcode game shader-name regexes inside `QuakeRaySDK`; classify overlays in the host adapter and preserve per-instance colors so sibling decals with different `_color`/`shaderParm` tints remain distinct and toggleable in editor & runtime. | `Conditional` | Decals/signage/fake-flares group by category cleanly; tinted overlays match between editor and game; hidden overlays vanish in both. |

## 4. Common Partial / Stub Failure Modes

- **`MAT-02` (Black Bilinear Borders on Grates/Foliage):** Leaving RGB `(0, 0, 0)` inside transparent `alpha == 0` cutout texels produces muddy dark outlines at every mip/filter tap.
- **`MAT-05` (Faceted Sharp-Creased Water):** Passing `QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT` on water brushes disables SDK `WaterSmoothing` welding.
- **`MAT-06` (Dead Water Caustics):** Setting `causticsConfigured = QR_TRUE` from host code while leaving `causticsIntensity` / `causticsMaxDistance` at `0.0f` disables caustics silently.
- **`MAT-09` (Frozen `tcMod scroll` Overlays):** Supplying `texCoordOffset` to `qrUploadRasterizedGeometry` without `QR_RASTERIZED_GEOMETRY_STATE_TEXCOORD_TRANSFORM` causes zero scrolling.

## 5. Reference Host & Cross-Engine Notes

- **Reference host (Quake / id Tech 1):** See `Quake/rt_material.c`, `Quake/gl_texmgr.c`, `Quake/r_world.c`, and `Quake/qr_spatial_adapter.cpp` for cutout neighbor bleeding, water smoothing flags, caustics defaults forwarding, and shared `EditorSceneRuntime` material/overlay pipelines.
- **Cross-engine adaptations (id Tech 2 / GoldSrc / id Tech 3 / id Tech 4 / custom):**
  - **id Tech 3 / RtCW / id Tech 4:** Map multi-stage shaders cleanly into traced base + `EditorOverlaySurface` (`EditorOverlayCategory`, `instanceColor`), approximate unsupported `DST_ALPHA` blends, and avoid normalizing or dimming sRGB overlays on CPU.
  - **Quake II / GoldSrc:** Bleed opaque neighbor RGB on index-255 / `{` transparent textures and flag `SURF_WARP` liquids with `QR_GEOMETRY_UPLOAD_TURB_WARP_BIT`.

## 6. Agent Audit Template

Evaluate every row in Section 3 against the target host codebase and assign exactly one status per ID:
- **`PASS`**: All SDK inputs are wired with real non-stub values, all SDK outputs/drains are consumed, and host responsibilities hold across all game modules/expansions.
- **`PARTIAL`**: Core call exists, but one or more fields, surface filters, edge cases, cvar guards, or expansion modules are missing.
- **`STUB`**: API call is present only as a placeholder (e.g., zeroed `causticsConfigured` fields, missing `TEXCOORD_TRANSFORM` bit, missing cutout bleed).
- **`MISSING`**: Feature is not wired in the host at all.
- **`N/A`**: Explicitly inapplicable to this engine/game (only valid for `Conditional` / `Optional` rows with justification).

```markdown
| ID | Status | Host Files / Symbols | Gap / Evidence |
|---|---|---|---|
| `MAT-01` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `MAT-02` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `MAT-03` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `MAT-04` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `MAT-05` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `MAT-06` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `MAT-07` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `MAT-08` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `MAT-09` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `MAT-10` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
```
