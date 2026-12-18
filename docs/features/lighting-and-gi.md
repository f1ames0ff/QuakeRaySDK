# Feature Checklist: Wave 3 id Tech 8 GPU Lighting, GI & Light Management

> **Parent Guide:** [../agent-integration-guide.md](../agent-integration-guide.md) | **API Headers:** `Include/qray/qray.h`, `editor/EditorDtalPipeline.h` | **SDK Scope:** `qray::renderer` (+ `editor/` DTAL pipeline when shared) | **SDK Version:** `0.93.0` (`QR_API_VERSION 1.12.0000`)

## 1. Scope & Applicability

- **What this feature provides:** End-to-end Wave 3 GPU lighting pipeline (`LightGrid`, `Direct ReSTIR` + `Adaptive ReSTIR`, `World Radiance Cache`, cascaded/local `LightVolume`, 0-shadow-ray `FinalGather`, standalone 3-tier `IndirectSpecular`, Relief POM `SSDO` + contact shadows, merged `TransparencyFroxels`, async compute overlap, and `Streamlined Compose` denoising).
- **Applies to:** Every host rendering 3D lit geometry through `QuakeRaySDK`. Legacy CPU PVS light lists no longer exist.
- **Mandatory vs. optional rule:** All 8 Wave 3 lighting modules, stable `uniqueID`s, and dynamic light uploads are `Required` (either via SDK defaults or complete explicit configuration); cluster `skyVis` and local `LightVolume` hints are `Conditional` based on world topology.

## 2. Lifecycle & Call Order

```text
[Map Load]
  (BSP/portal hosts only) Compute <= 8191 clusters -> qrUploadClusterSkyVisibility
  (Optional) Generate/load metric room AABBs -> qrGenerateLocalLightVolumes (<= 100)
  (Editor/runtime hosts) Build static DTAL via EditorSceneRuntime::UploadStaticGeometry

[Per Frame (inside started frame before qrDrawFrame)]
  qrBeginDeferredLightUploads (optional for parallel producers)
  -> qrUploadDirectionalLight (max 1 sun/frame; stable uniqueID)
  -> qrUploadSphericalLight / qrUploadSpotLight / qrUploadPolygonalLight / qrUploadTexturedAreaLights / qrUploadDtalGroups
       (ALWAYS keep uniqueID stable across frames for every logical light!)
  -> qrEndDeferredLightUploads / qrFlushDeferredLightUploads
  -> qrSetLightGridReachOverrides (optional metric reach overrides by uniqueID)
  -> Populate QrDrawFrameTexturesParams::lightStyleScales[0..63]
  -> Populate QrDrawFrameIlluminationParams (keep idTech8Configured = QR_FALSE for SDK defaults,
       OR if QR_TRUE set ALL Wave 3 fields explicitly, incl. restirAdaptive!)
  -> qrDrawFrame
```

## 3. Host Implementation Contract Matrix

| ID | Sub-Feature / Behavior | SDK Inputs (Calls & Non-Zero Fields) | SDK Outputs (Drains / Queries) | Host Responsibilities & Common Stub Traps | Tier | Verification Criterion |
|---|---|---|---|---|---|---|
| `LGT-01` | Wave 3 Defaults vs Full Explicit Configuration | `QrDrawFrameInfo::pIlluminationParams` (`nullptr` or `idTech8Configured = QR_FALSE` for full Wave 3 defaults; OR `idTech8Configured = QR_TRUE` with EVERY module field explicitly populated) | All 8 Wave 3 GPU passes + `restirAdaptive` active | **Biggest trap:** setting `idTech8Configured = QR_TRUE` on a mostly zeroed struct disables `lightGridEnabled`, `restirEnabled`, `restirAdaptive`, `lightVolumeEnabled`, `radianceCacheEnabled`, `finalGatherEnabled`, `ssdoEnabled`, `transparencyFroxelEnabled`, `asyncComputeEnabled`! Never read `maxBounceShadows` (unused). | `Required` | Every Wave 3 pass runs cleanly with zero unintended black indirect lighting or disabled denoising. |
| `LGT-02` | Stable Persistent Light `uniqueID`s Across Frames | `uniqueID` on `qrUploadDirectionalLight`, `qrUploadSphericalLight`, `qrUploadSpotLight`, `qrUploadPolygonalLight`, `qrUploadTexturedAreaLight(s)`, `qrUploadDtalGroups` | ReSTIR `prevToCur` remap, `DirtyLightAabb` stability | **Mandatory:** keep each logical light's `uniqueID` constant across frames even while moving (projectile, flashlight, flicker)! Re-numbering lights sequentially `0..N` every frame breaks ReSTIR temporal reuse and thrashes `LightVolume` (`ttl=8`) + `FinalGather` (`2` frames) every frame! | `Required` | Moving flashlights/rockets converge cleanly in ReSTIR and stationary rooms do not shimmer or spike `LightVolume` probes. |
| `LGT-03` | Directional Sun Light & Sun Bounce | `qrUploadDirectionalLight` (`uniqueID`, irradiance `color`, unit `direction`, `angularDiameterDegrees`), `sunBounceRange` (m), `sunBounceScale` | Shadow map pass + sun NEE + GI | Max **1** directional light per frame; supply unit direction pointing along light travel or toward sky per host convention consistently with procedural sun; convert `sunBounceRange` to meters. | `Conditional` | Outdoor sky areas cast crisp/soft directional shadows and bright indirect sun bounce matches sun elevation/color. |
| `LGT-04` | Spherical & Spot Dynamic Lights | `qrUploadSphericalLight` (`uniqueID`, metric `position`, `radius`, relative emitted power `color`, `spot` unused), `qrUploadSpotLight` (+ unit `direction`, `angleInner`/`angleOuter` radians), `lightUniqueIdIgnoreFirstPersonViewerShadows` | `<= QR_MAX_REGISTERED_LIGHTS = 4095` GPU lights | Re-upload all active lights every frame; pass spot half-angles in **radians** (never degrees -> broken full-sphere cones); avoid `r + g + b < 0.0001` dim drops; link player muzzle/flashlight ID in `lightUniqueIdIgnoreFirstPersonViewerShadows` to avoid self-shadowing from third-person viewer body. | `Required` | Dynamic torches, explosions, muzzle flashes, and flashlights illuminate rooms with accurate shadows and spotlight cones. |
| `LGT-05` | Polygonal, Textured Area & DTAL Emissive Lights | `qrUploadPolygonalLight`, `qrUploadTexturedAreaLight`, `qrUploadTexturedAreaLights`, `qrUploadDtalGroups` (`<= QR_DTAL_MAX_UPLOAD_MEMBERS = 131072`), `BuildEditorDynamicMeshAreaLights` | Surface/brush DTAL illumination | Supply radiance `color` and metric `area` in **m²**; for dynamic emissive meshes, pass world-space Quake-unit geometry into `BuildEditorDynamicMeshAreaLights` + `UploadEmissiveLights`, and set `QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT` only when NOT using DTAL. | `Conditional` | Emissive panels, lava/ceilings, and glowing screens cast natural soft area shadows without noisy fireflies. |
| `LGT-06` | Cascaded GPU LightGrid & Reach Overrides | `lightGridEnabled = 1`, optional `qrSetLightGridReachOverrides(instance, pUniqueIds, pReaches, count)` | `qrGetLightGridStats`, `qrGetLightGridList`, `qrGetLightGridTail` | Convert explicit `pReaches` overrides to meters and match by persistent `uniqueID`; verify `qrGetLightGridStats` shows populated cells without unexpected dropped lights. | `Required` | Distant/large lights reach across rooms cleanly and `LightGrid` stats confirm zero systematic overflow/culling errors. |
| `LGT-07` | Direct ReSTIR, Adaptive ReSTIR (`v0.93.0`) & NEE | `restirEnabled = 1`, `restirCandidates` (`1..64`, default `8`), `restirAdaptive = 1`, `neeLightSamples` (`1..2`) | Direct 1-shadow-ray ReSTIR + sparse-cell multi-NEE | When `idTech8Configured == QR_TRUE`, pass `restirAdaptive = 1` explicitly so sparse cells (`<= 4` local lights, no tail) use multi-sample NEE cleanly instead of noisy 1-winner resampling; clamp `neeLightSamples` to `1..2`. | `Required` | Dense multi-light rooms resolve smoothly in 1 shadow ray while sparse corridors show zero shadow noise. |
| `LGT-08` | World Radiance Cache (WRC) | `radianceCacheEnabled = 1`, `radianceCacheSplitEnabled = 1`, `radianceCacheCellSize` (`0.25 m`), `radianceCacheLodDistance` (`25.6 m`), `radianceCacheAge` (`30`) | Persistent 262k-entry GPU radiance hash + warmup | Convert `radianceCacheCellSize` and `radianceCacheLodDistance` to meters; keep `radianceCacheSplitEnabled = 1` for indirect dispatch + same-frame warmup so secondary hits don't lag dark for 1 frame. | `Required` | Multi-bounce indirect lighting fills deep interiors smoothly on frame 1 of turning around corners. |
| `LGT-09` | Irradiance Volumes (Cascades & Streaming Local Rooms) | `lightVolumeEnabled = 1`, `lightVolumeWeight` (`0.25`), `lightVolumeRays` (`16..64`), `lightVolumeLocalCount` (`<= 100`), `lightVolumeLocal[]` / `qrGenerateLocalLightVolumes` | 6 toroidal cascades + 32 active `10³` local slots | Populate `QrLightVolumeLocal::origin` + `halfExtents` (or `bounds`) in **meters** (`<= QR_LIGHT_VOLUME_MAX_LOCAL = 100`) on indoor maps for crisp doorway/room isolation; leave `count = 0` safely on simple/open arenas. | `Required` | Rooms separated by thin walls do not leak bright outdoor/neighbor indirect light through walls. |
| `LGT-10` | Final Gather & Standalone 3-Tier Specular | `finalGatherEnabled = 1`, `finalGatherQuality` (`0` = 1/2x1/2, `1` = 1/4x1/4), `giBounceRays`; `enableSecondBounceForIndirect` | `RhiIdTech8GiPass` + standalone `RhiIdTech8Specular` | Keep `finalGatherEnabled = 1` unless deliberately selecting legacy `RtQ2Indirect` + `restirGiEnabled`; ensure `motion` vectors and `FIRST_PERSON` visibility tags are intact so GI/SSR temporal isolation works. | `Required` | Diffuse indirect bounce and glossy/Hi-Z specular reflections stabilize without black trailing artifacts. |
| `LGT-11` | Relief POM SSDO, Contact Shadows & Denoiser | `ssdoEnabled = 1`, `ssdoStrength` (`1.0`), `ssdoRadius` (`0.45 m`), `denoiserEnabled = 1`, `QrDrawFrameTexturesParams::fltEnable` (`[1] = 1.0f` Streamlined Compose) | High-freq crevice AO + contact shadows + denoised final | Convert `ssdoRadius` to meters; keep `denoiserEnabled = 1` in normal play; never wipe temporal history unpredictably across frames. | `Required` | Corners, cracks, and POM surfaces have grounded contact shadows and crisp denoised shading. |
| `LGT-12` | Transparency / Light-Shaft Froxels & Async Compute | `transparencyFroxelEnabled = 1`, `transparencyFroxelQuality` (`0..2`), `transparencyFroxelBlend` (`1.0`), `asyncComputeEnabled = 1` | Merged SH4 froxel volume + multi-window async overlap | Works automatically across Wave 3 queues when enabled; keep quality in `[0..2]` and blend in `[0..1]`. | `Required` | Light shafts, fog, and translucent particles integrate smoothly without async race hazards or 4K timeouts. |
| `LGT-13` | Cluster Sky Visibility vs Clusterless Mode | Optional `qrUploadClusterSkyVisibility` (`<= 8191` non-solid clusters folded, 1-shifted bitset, `QrVertex::cluster = c + 1`); OR omit for clusterless (`cluster = 0`, `QR_CLUSTER_NONE` `~0u` on volumetric smoke) | Sky sun culling & volumetric smoke sunlight | **Clusterless trap:** leaving `cluster = 0` on volumetric smoke puffs drops direct sun in `CmSmokeLight`; pass `QR_CLUSTER_NONE` (`~0u`) on unclustered smoke. **BSP trap:** exceeding `8192` (`Q2_MAX_CLUSTERS`) crashes/truncates unless leaves are spatially folded and split-plane vertices nudged away from solid cluster `0`. | `Conditional` | Indoor rooms stay free of wasted sky-ray queries, large `BSP2`/`BSP30`/`.proc` maps work `<= 8191`, and clusterless smoke catches sunbeams. |
| `LGT-14` | Lightstyles, Deferred Uploads & Wave 3 Profiling | `QrDrawFrameTexturesParams::lightStyleScales[0..63]` + 1-based `QrVertex::lightStyles`, `qrBeginDeferredLightUploads`/`End`/`Flush` | `qrGetIdTech8GpuTimings` | Ensure animated lightstyles (`0..63`) feed `lightStyleScales` every frame; wrap task-worker light uploads cleanly in Begin/End/Flush. | `Conditional` | Flickering/switchable lights modulate geometry and coupled particle emitters; parallel light producers cause zero stalls. |

## 4. Common Partial / Stub Failure Modes

- **`LGT-01` (Zeroed `idTech8Configured = QR_TRUE` Struct):** Zero-initializing `QrDrawFrameIlluminationParams` and setting `idTech8Configured = QR_TRUE` silently turns off `LightGrid`, `ReSTIR`, `restirAdaptive`, `WRC`, `FinalGather`, `SSDO`, and `Denoiser`.
- **`LGT-02` (Sequential `0..N` Frame-Local `uniqueID`s):** Assigning `i++` every frame looks identical on a screenshot but destroys temporal ReSTIR and causes constant `LightVolume` / `FinalGather` invalidation during movement.
- **`LGT-04` (Degrees Passed to `qrUploadSpotLight`):** Passing Quake/Doom angle degrees directly to `angleInner`/`angleOuter` (which expect **half-angle radians**) breaks flashlight/spotlight cones.
- **`LGT-13` (Unclustered Smoke Missing Sun / >8192 Cluster Overflow):** Forgetting `QR_CLUSTER_NONE` on clusterless volumetric smoke leaves smoke permanently shadowed; forgetting leaf folding breaks huge `BSP2`/`BSP30` maps.

## 5. Reference Host & Cross-Engine Notes

- **Reference host (Quake / id Tech 1):** See `Quake/rt_lights.c`, `Quake/rt_light_volume_local.c`, `Quake/rt_idtech8_policy.c`, `Quake/rt_dtal_groups.c`, and `Quake/gl_rlight.c` for persistent light `uniqueID` generation, local room volume extraction, and adaptive ReSTIR cvar wiring.
- **Cross-engine adaptations (id Tech 2 / GoldSrc / id Tech 3 / id Tech 4 / custom):**
  - **id Tech 4 (Doom 3):** Lighting is 100% dynamic (`renderLight_t`); preserve persistent entity/light indices as `uniqueID`s, convert explicit Doom 3 light radius/projection volumes cleanly, and run clusterless (`~0u` on volumetric smoke) or via area-graph clusters (`<= 8191`).
  - **GoldSrc / Quake 1 (`BSP2`):** Fold `> 8191` BSP leaves spatially (`<= 8191` clusters) and honor `spawnflags & 1` initially-off lights.

## 6. Agent Audit Template

Evaluate every row in Section 3 against the target host codebase and assign exactly one status per ID:
- **`PASS`**: All SDK inputs are wired with real non-stub values, all SDK outputs/drains are consumed, and host responsibilities hold across all game modules/expansions.
- **`PARTIAL`**: Core call exists, but one or more fields, module toggles (`restirAdaptive` etc.), unit conversions, or edge cases are missing.
- **`STUB`**: API call is present only as a placeholder (e.g., per-frame sequential `uniqueID`s, zeroed `QrDrawFrameIlluminationParams` with `idTech8Configured = QR_TRUE`).
- **`MISSING`**: Feature is not wired in the host at all.
- **`N/A`**: Explicitly inapplicable to this engine/game (only valid for `Conditional` / `Optional` rows with justification).

```markdown
| ID | Status | Host Files / Symbols | Gap / Evidence |
|---|---|---|---|
| `LGT-01` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `LGT-02` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `LGT-03` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `LGT-04` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `LGT-05` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `LGT-06` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `LGT-07` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `LGT-08` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `LGT-09` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `LGT-10` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `LGT-11` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `LGT-12` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `LGT-13` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `LGT-14` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
```
