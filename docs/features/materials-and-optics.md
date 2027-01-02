# Feature Checklist: Materials, Transparency, Overlays & Liquid Optics

> **Parent Guide:** [../agent-integration-guide.md](../agent-integration-guide.md) | **API Headers:** `Include/qray/qray.h`, `editor/EditorMaterial.h`, `editor/EditorOverlayPipeline.h`, `editor/Scene.h` | **SDK Scope:** `qray::renderer` + optional `editor/` shared pipeline | **SDK Version:** `0.94.0` (`QR_API_VERSION 1.12.0000`)

## 1. Scope, Applicability & Mode A vs Mode B Ownership

- **What this feature provides:** PBR material creation and sRGB/linear contracts, default dielectric gloss vs mirror promotion, multi-layer geometry blending (`OPAQUE`/`ALPHA`/`ADD`/`SHADE`, including behind-glass emissives), binary cutout RGB dilation, animated/updateable materials, Relief POM height packing in `Normal.a`, water/acid/caustics optics, glass refraction, subsurface scattering (SSS), multi-stage raster overlays, and categorized/unmatted decals (`EditorOverlayBlendMode`).
- **Applies to:** Every host creating `QrMaterial` handles directly (`Mode A`) or through `EditorSceneRuntime` (`Mode B`).
- **Mode A vs Mode B ownership:**
  - **Mode A (Pure C ABI host):** Host implements `MAT-01`..`MAT-09` directly (`MAT-10` is `N/A`).
  - **Mode B (`EditorSceneRuntime` + `EditorFormatAdapter` host):** `EditorMaterial` and `EditorOverlayPipeline` automatically bake static/dynamic PBR textures, Relief POM `Normal.a`, glass/water/SSS parameters, and world overlays, while the host adapter **must** populate `EditorFormatAdapter::populateMaterialDefaults` / `EditorTexture` default PBR maps, bleed cutout alpha-0 texels on custom image/sprite paths, forward `QrDrawFrameReflectRefractParams` (`caustics*`), apply `ResolveDynamicMaterial` + metric glass thickness on runtime dynamic entities, and classify overlays (`EditorOverlayCategory`, `EditorOverlayBlendMode`, `instanceColor`).

## 2. Lifecycle & Exact Call Order

```text
[Texture / Material Creation]
  Dilate opaque neighbor RGB into alpha == 0 texels on binary cutouts ('{' / index-255 / PNG grates)
  -> Preserve full normal/gloss map resolution (up to 2048 px; never downsample to low-res diffuse!)
  -> Pack Normal.a in strict priority: (1) SSS mask -> (2) glass alpha -> (3) height map -> (4) 255
  -> qrCreateMaterial (QrMaterialCreateInfo) or qrCreateAnimatedMaterial (QrAnimatedMaterialCreateInfo)
       (set QR_MATERIAL_CREATE_UPDATEABLE_BIT for video / live dynamic UI textures)

[Geometry Submission]
  Populate QrGeometryUploadInfo:
    - geomMaterial (QrLayeredMaterial: layerMaterials[0..2]), layerColors[0..2],
      layerBlendingTypes[0..2] (OPAQUE / ALPHA / ADD / SHADE)
    - passThroughType: OPAQUE / ALPHA_TESTED / MIRROR / WATER_* / GLASS_REFLECT_REFRACT / ACID_*
    - flags: QR_GEOMETRY_UPLOAD_WATER_PARAMS_BIT (+ QrWaterMaterialParams),
             QR_GEOMETRY_UPLOAD_SUBSURFACE_BIT (+ subsurfaceColor/Radius/Strength),
             QR_GEOMETRY_UPLOAD_TURB_WARP_BIT (NEVER set QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT on water!)

[Per Frame]
  Inside started frame:
    qrChangeAnimatedMaterialFrame (for QrAnimatedMaterialCreateInfo handles)
    qrCanUpdateMaterialContents -> qrUpdateMaterialContents (QrMaterialUpdateInfo for video/dynamic textures)
  -> Populate QrDrawFrameTexturesParams & QrDrawFrameReflectRefractParams (IOR, extinction, caustics*)
  -> Upload rasterized multi-stage overlays (qrUploadRasterizedGeometry + QR_RASTERIZED_GEOMETRY_STATE_TEXCOORD_TRANSFORM)
  -> (Mode B) Before qrStartFrame: if sceneRuntime.HasForceRasterizedSetChanged() -> UploadStaticGeometry

[Map Unload / Teardown]
  qrDestroyMaterial for every persistent QrMaterial before qrDestroyInstance (stay <= 4096 maxTextureCount!)
```

## 3. Host Implementation Contract Matrix

| ID | Sub-Feature / Behavior | SDK Inputs (Exact Calls, Structs & Non-Zero Fields) | SDK Outputs (Drains / Queries) | Host Responsibilities & Common Stub Traps | Tier | Verification Criterion |
|---|---|---|---|---|---|---|
| `MAT-01` | Static PBR Material Creation, Color Spaces & Multi-Layer Blending | `qrCreateMaterial` (`QrMaterialCreateInfo`, `QrTextureSet`: sRGB `pDataAlbedoAlpha`, linear `pDataRoughnessMetallicEmission`, linear `pDataNormal`, `filter`, `addressModeU`, `addressModeV`, `mipmapMode`), `QrLayeredMaterial` (`layerMaterials[0..2]`), `QrGeometryUploadInfo::layerBlendingTypes[0..2]` (`QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE`, `QR_GEOMETRY_MATERIAL_BLEND_TYPE_ALPHA`, `QR_GEOMETRY_MATERIAL_BLEND_TYPE_ADD`, `QR_GEOMETRY_MATERIAL_BLEND_TYPE_SHADE`), `QrDrawFrameTexturesParams` (`normalMapStrength`, `emissionMapBoost`, `emissionMaxScreenColor`, `samplerAnisotropy`) | `QrMaterial`, `qrDestroyMaterial` | Keep albedo sRGB and RME/normal strictly linear; never downsample high-res normal/gloss maps to low-res diffuse dimensions; sample colored specular/gloss maps via `max(R, G, B)` and keep default dielectric gloss maps in `QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE` (preserving LEADR/Toksvig roughness regularization without chrome patches); preserve `layerBlendingTypes` (`ALPHA`/`ADD`/`SHADE`) on emissive layers including behind glass; destroy per-map materials on unload (`<= 4096` cap). | `Required` | Albedo, bump, gloss, and multi-layer emissive blends render at accurate gamma/roughness (including behind glass) with zero texture-slot leaks. |
| `MAT-02` | Pass-Through Classification & Cutout RGB Dilation | `QrGeometryUploadInfo::passThroughType` (`QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE`, `QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED`, `QR_GEOMETRY_PASS_THROUGH_TYPE_MIRROR`, `QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT`, `QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_ONLY_REFLECT`, `QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT`, `QR_GEOMETRY_PASS_THROUGH_TYPE_ACID_REFLECT_REFRACT`), `QR_GEOMETRY_UPLOAD_ALPHA_TRANSMISSION_BIT`, `defaultRoughness`, `defaultMetallicity`, `defaultEmission` | `QrResult` | Dilate RGB from opaque neighbor pixels into every `alpha == 0` texel on binary cutouts (`{` GoldSrc, Q2 index-255, grate PNG/TGA) to prevent dark bilinear fringes; promote only true mirrors, metallic gloss, or `roughness < 0.02` chrome to `QR_GEOMETRY_PASS_THROUGH_TYPE_MIRROR`. | `Conditional` | Fences, grates, and foliage show crisp edges without dark borders; mirrors reflect sharply while dielectric gloss walls stay non-chrome. |
| `MAT-03` | Animated & Live Updateable Materials (`animMap` / Video) | `qrCreateAnimatedMaterial` (`QrAnimatedMaterialCreateInfo`) -> `qrChangeAnimatedMaterialFrame`; `QR_MATERIAL_CREATE_UPDATEABLE_BIT` -> `qrCanUpdateMaterialContents` -> `qrUpdateMaterialContents` (`QrMaterialUpdateInfo`) | `QrBool32`, `QrResult` (`QR_CANT_UPDATE_MATERIAL`, `QR_CANT_UPDATE_ANIMATED_MATERIAL`, `QR_FRAME_WASNT_STARTED`) | Call `qrChangeAnimatedMaterialFrame` strictly inside an active `qrStartFrame`..`qrDrawFrame` pair; check `qrCanUpdateMaterialContents` before calling `qrUpdateMaterialContents`; retain CPU RGBA buffers on dynamic/UI textures so filter-mode changes rebuild cleanly. | `Conditional` | Animated wall shaders (`animMap`), video cinematics, and dynamic screens update smoothly without `QR_FRAME_WASNT_STARTED` errors. |
| `MAT-04` | Relief POM & `Normal.a` Priority Packing | `QrGeometryUploadInfo::layerColors[2].data[2]` = `parallax_scale` (`0.0f..0.25f`), height luminance packed in `Normal.a`, `geomMaterial.layerMaterials[2] = QR_NO_MATERIAL` | GPU Relief POM + `computeParallaxCavityAO` | Never overwrite `Normal.a` blindly to `255` when height data exists; enforce strict `Normal.a` priority: (1) SSS thickness mask -> (2) glass alpha -> (3) height map -> (4) `255`; disable POM on glass, water, and `QR_GEOMETRY_UPLOAD_SUBSURFACE_BIT` geometry. | `Conditional` | Relief POM masonry/bricks show clean 3D depth parallax and crevice shading without double-darkening. |
| `MAT-05` | Water & Acid Surface Optics & Normal Smoothing | `QR_GEOMETRY_UPLOAD_WATER_PARAMS_BIT`, `QrWaterMaterialParams` (`mode`, `color`, `transparency`, `ior`, `thickness` in m, `waveSpeed` in m/s, `waveStrength`, `waveScale`, `flowStretch`, `textureBlend`, `scrollU`, `scrollV`, `foamIntensity`, `foamScale`), `QR_GEOMETRY_UPLOAD_TURB_WARP_BIT`, `QrDrawFrameReflectRefractParams` (`maxReflectRefractDepth`, `indexOfRefractionWater`, `indexOfRefractionGlass`, `waterColor`, `acidColor`, `acidDensity`, `waterWaveSpeed`, `waterWaveNormalStrength`, `waterWaveTextureStrength`, `waterTextureAreaScale`) | Welded smooth water via `WaterSmoothing` | Keep `QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT` **cleared** on all water/acid surfaces (setting it disables `WaterSmoothing` normal welding and causes sharp triangle creases); convert `thickness`, `waterWaveSpeed`, and `waterTextureAreaScale` to **meters**; set `maxReflectRefractDepth >= 2` (typically `4`). | `Conditional` | Water pools and waterfalls reflect/refract smoothly across brush seams with Beer-Lambert absorption and foam. |
| `MAT-06` | Hybrid Stylized Water & Acid Caustics | `QrDrawFrameReflectRefractParams` (`causticsConfigured`, `causticsEnabled`, `causticsIntensity`, `causticsReflectedIntensity`, `causticsScale`, `causticsDispersion`, `causticsMaxDistance` in **meters**) | GPU `WaterCaustics` pass | Caustics default to **ON** when `causticsConfigured == QR_FALSE`. If setting `causticsConfigured = QR_TRUE`, populate **ALL** `caustics*` fields with non-zero defaults (`causticsEnabled = QR_TRUE`, `causticsIntensity > 0`, metric `causticsMaxDistance > 0`) — never flip `causticsConfigured = QR_TRUE` on a zeroed struct! | `Conditional` | Underwater refracted caustics and above-water reflected ceiling caustics animate cleanly around pools. |
| `MAT-07` | Glass Optics & Behind-Glass Particle Support | `QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT`, `QR_GEOMETRY_UPLOAD_GLASS_CUTOUT_BIT`, `layerColors[1]` = linear RGB glass tint, `layerColors[2].data[0]` = `glassIor`, `layerColors[2].data[1]` = `glassThickness` in **meters**, `QrDrawFrameReflectRefractParams` (`glassShadows`, `glassDenoise`, `glassParticles`) | Physical Fresnel glass, tinted shadows, behind-glass particles & emissives | Convert per-pane `glassThickness` (`layerColors[2].data[1]`) to **meters** on both static world and dynamic entities; set `glassParticles = QR_TRUE` alongside `qrSetParticleProxyGate` (`FX-05`) so particles and volumetric smoke behind glass/water are ray-traced cleanly. | `Conditional` | Windows refract with accurate thickness absorption, cast tinted shadows, and show lit particles/emissives behind panes. |
| `MAT-08` | Subsurface Scattering (SSS) | `QR_GEOMETRY_UPLOAD_SUBSURFACE_BIT`, `QrGeometryUploadInfo::subsurfaceColor` (linear RGB), `subsurfaceRadius` (in **meters**), `subsurfaceStrength`, optional thickness mask in `Normal.a` | Subsurface transmission pass | Apply only on `QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE` or `QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED` organic/cloth/foliage surfaces with `subsurfaceStrength > 0.0f` and metric `subsurfaceRadius > 0.0f`. | `Conditional` | Backlit leaves, banners, curtains, and organic skin transmit soft colored light without fireflies or NaNs. |
| `MAT-09` | Multi-Stage Raster Overlays, `force_rasterize` & Cutout Underlays | `qrUploadRasterizedGeometry` (`QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT`), `QR_RASTERIZED_GEOMETRY_STATE_TEXCOORD_TRANSFORM`, `texCoordOffset`, `texCoordScale`, `EditorMaterialPromotesOverlayToTraced`, `cutoutFrameUnderlay` | `EditorSceneRuntime::HasForceRasterizedSetChanged` | Always set `QR_RASTERIZED_GEOMETRY_STATE_TEXCOORD_TRANSFORM` whenever `texCoordOffset` or non-unit `texCoordScale` is supplied (otherwise scrolling is ignored); remap unsupported `DST_ALPHA` / subtract blends cleanly; rebuild static world when `HasForceRasterizedSetChanged()` returns `true`. | `Conditional` | Scrolling rune/lava/monitor stages animate smoothly and toggling `force_rasterize` updates without duplicate faces. |
| `MAT-10` | Overlay Categories, Unmatte/Screen Blend Modes & Instance Tints (`v0.93.0`) | Populate `EditorOverlayCategory` (`Decal`, `Signage`, `FakeShadow`, `FakeFlare`, `SpriteFx`), `EditorOverlayBlendMode` (`Alpha`, `Additive`, `Modulate`, `UnmatteBlack`, `UnmatteWhite`, `Screen`), and `EditorOverlaySurface::instanceColor[3]` / `hasInstanceColor` / `instanceTag` in host adapter | `SplitEditorSceneOverlayInstances` (`<level>: overlays:`) | Classify decals/overlays in the host adapter (never hardcode game shader regexes in `QuakeRaySDK`); support `UnmatteBlack`, `UnmatteWhite`, and `Screen` blend modes for matted legacy decals; preserve per-entity `_color`/`shaderParm` tints in `instanceColor`. | `Conditional` | Matted decals lose dark/white borders cleanly, per-instance decal tints match between editor and game, and hidden groups vanish in both. |
| `MAT-11` | Incremental GPU Material & Texture Updates (`v0.98.2`) | `qrReplaceMaterialContents` (`targetMaterial`, `QrMaterialCreateInfo`), `qrUpdateGeometryMaterial` / `qrUpdateGeometryMaterials` (`QrGeometryMaterialUpdateInfo`: `staticUniqueID`, `updateMask` using `QR_GEOMETRY_MATERIAL_UPDATE_MATERIALS_BIT`, `QR_GEOMETRY_MATERIAL_UPDATE_COLORS_BIT`, `QR_GEOMETRY_MATERIAL_UPDATE_PBR_SCALARS_BIT`, `QR_GEOMETRY_MATERIAL_UPDATE_FLAGS_BIT`, `QR_GEOMETRY_MATERIAL_UPDATE_SUBSURFACE_BIT`, `QR_GEOMETRY_MATERIAL_UPDATE_WATER_PARAMS_BIT`, `QR_GEOMETRY_MATERIAL_UPDATE_ALL_BITS`) | `QrResult` | Use `qrReplaceMaterialContents` on non-animated materials to swap textures at arbitrary resolutions or add/remove RME/normal channels while keeping the `QrMaterial` handle stable and retiring old GPU images safely after in-flight frames; use `qrUpdateGeometryMaterial`/`qrUpdateGeometryMaterials` for static geometry material/color/PBR/flag/SSS/water edits within the same BLAS bucket without re-uploading static geometry; fall back to full static upload on structural changes (BLAS bucket/pass-through, visibility, cutout backing, subdivision overrides, liquid subdivision, or `force_rasterize`). | `Optional` | Repeated resolution-changing texture replacements and live PBR slider edits update in place with zero Vulkan validation errors and no full static geometry re-upload. |

## 4. Copy-Paste Minimal Wiring Snippets

### PBR Material Creation + Glass & Water Geometry Setup

```cpp
// 1. Create PBR material (albedo = sRGB RGBA8, RME & normal = linear RGBA8)
QrMaterialCreateInfo matInfo = {};
matInfo.size = { texWidth, texHeight };
matInfo.textures.pDataAlbedoAlpha = albedoRgba8;
matInfo.textures.pDataRoughnessMetallicEmission = rmeRgba8; // R=Roughness, G=Metallic, B=Emissive
matInfo.textures.pDataNormal = normalHeightRgba8;           // RGB=Tangent Normal, A=Height/SSS/Glass
matInfo.filter = QR_SAMPLER_FILTER_LINEAR;
matInfo.mipmapMode = QR_SAMPLER_MIPMAP_MODE_LINEAR;
matInfo.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
matInfo.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;

QrMaterial mat = QR_NO_MATERIAL;
qrCreateMaterial(instance, &matInfo, &mat);

// 2. Refractive glass pane upload (note metric thickness in layerColors[2].data[1]!)
QrGeometryUploadInfo glass = {};
glass.uniqueID = paneUniqueId;
glass.geomType = QR_GEOMETRY_TYPE_STATIC;
glass.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT;
glass.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
glass.vertexCount = vertCount;
glass.pVertices = metricVertices;
glass.indexCount = idxCount;
glass.pIndices = indices;
glass.geomMaterial.layerMaterials[0] = mat;
glass.layerColors[0] = { { 1.0f, 1.0f, 1.0f, 1.0f } };
glass.layerColors[1] = { { 0.88f, 0.95f, 0.92f, 1.0f } };   // Linear RGB glass tint
glass.layerColors[2] = { { 1.52f, 0.012f, 0.0f, 0.0f } };   // [0]=IOR 1.52, [1]=0.012 m (12 mm) thickness
glass.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
glass.defaultRoughness = 0.04f;
glass.transform = { { { 1,0,0,0 }, { 0,1,0,0 }, { 0,0,1,0 } } };
qrUploadGeometry(instance, &glass);

// 3. Per-frame reflection/refraction & caustics defaults
QrDrawFrameReflectRefractParams refl = {};
refl.maxReflectRefractDepth = 4;
refl.typeOfMediaAroundCamera = cameraSubmerged ? QR_MEDIA_TYPE_WATER : QR_MEDIA_TYPE_VACUUM;
refl.indexOfRefractionGlass = 1.52f;
refl.indexOfRefractionWater = 1.333f;
refl.glassShadows = QR_TRUE;
refl.glassDenoise = QR_TRUE;
refl.glassParticles = QR_TRUE;
refl.causticsConfigured = QR_FALSE; // QR_FALSE keeps calibrated SDK water caustics ON by default!
```

## 5. Critical Invariants, Forbidden Shortcuts & No-Op Fields

- **FORBIDDEN:** Setting `QrInstanceCreateInfo::originalRoughnessMetallicEmissionTextureIsSRGB = QR_TRUE` or `originalNormalTextureIsSRGB = QR_TRUE` (gamma-corrupts roughness, metallic, emission, and tangent normals across the entire game).
- **FORBIDDEN:** Setting `QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT` on water or acid geometry (disables `WaterSmoothing` welding and creates hard triangle facets).
- **FORBIDDEN:** Setting `QrDrawFrameReflectRefractParams::causticsConfigured = QR_TRUE` while leaving `causticsEnabled` / `causticsIntensity` / `causticsMaxDistance` at `0` (silently kills water caustics).
- **FORBIDDEN:** Passing `texCoordOffset` to `qrUploadRasterizedGeometry` without setting `QR_RASTERIZED_GEOMETRY_STATE_TEXCOORD_TRANSFORM`.
- **FORBIDDEN:** Promoting ordinary dielectric specular/gloss textures (`defaultGlossTexture` in Doom 3 / Q4 `.mtr`) to `QR_GEOMETRY_PASS_THROUGH_TYPE_MIRROR` (keep dielectric gloss on `QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE` so GGX + LEADR/Toksvig roughness regularization works cleanly).

## 6. Reference Host Files & Cross-Engine Notes

- **Reference host (Quake / id Tech 1):** See `Quake/rt_material.c`, `Quake/gl_texmgr.c`, `Quake/r_world.c`, and `Quake/qr_spatial_adapter.cpp`, plus `renderer/editor/EditorMaterial.cpp` and `renderer/editor/EditorOverlayPipeline.cpp`.
- **Cross-engine adaptations:**
  - **id Tech 4 (Doom 3 / RoE):** Populate `EditorTexture::defaultBaseTexture`, `defaultNormalTexture`, `defaultHeightTexture`, `defaultGlossTexture`, and `defaultEmissiveTexture` via `EditorFormatAdapter::populateMaterialDefaults` (`ED-11`) so native `.mtr` `bumpmap` / `specularmap` textures apply before `qray.materials.yaml` overrides.
  - **id Tech 2 / GoldSrc:** Bleed opaque neighbor RGB into index-255 / `{` transparent texels and tag `SURF_WARP` liquids with `QR_GEOMETRY_UPLOAD_TURB_WARP_BIT`.
  - **id Tech 3 / RtCW:** Separate traced base stage from dynamic `.shader` overlay stages (`EditorOverlayCategory`, `EditorOverlayBlendMode`, `instanceColor`), and never dim 8-bit sRGB overlay textures on the CPU.

## 7. Agent Audit Template

Evaluate every row in Section 3 against the target host codebase and assign exactly one status per ID (every `PASS` MUST cite exact `file:line` evidence):
- **`PASS`**: All SDK inputs are wired with real non-stub values, unit conversions (`m`, `m/s`) hold, and materials destroy cleanly on unload.
- **`PARTIAL`**: Core call exists, but cutout RGB bleeding, `TEXCOORD_TRANSFORM`, metric glass/water thickness, or `instanceColor` is missing.
- **`STUB`**: API call is present only as a placeholder (e.g., zeroed `causticsConfigured = QR_TRUE`, `EXACT_NORMALS_BIT` on water, or un-destroyed materials).
- **`MISSING`**: Feature is not wired in the host at all.
- **`N/A`**: Explicitly inapplicable to this engine/game (`Conditional` rows only, with justification).

```markdown
| ID | Status | Host Files / Symbols (`file:line`) | Gap / Evidence |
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
| `MAT-11` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
```
