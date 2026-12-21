# Feature Checklist: id Tech 8 GPU Lighting, GI, ReSTIR & Light Management

> **Parent Guide:** [../agent-integration-guide.md](../agent-integration-guide.md) | **API Headers:** `Include/qray/qray.h`, `editor/EditorDtalPipeline.h` | **SDK Scope:** `qray::renderer` (+ `editor/` DTAL pipeline in Mode B) | **SDK Version:** `0.94.0` (`QR_API_VERSION 1.12.0000`)

## 1. Scope, Applicability & Mode A vs Mode B Ownership

- **What this feature provides:** Host-independent GPU lighting and global illumination (`LightGrid`, `Direct ReSTIR` + `Adaptive ReSTIR`, `World Radiance Cache`, toroidal + local room `LightVolume`, `FinalGather`, standalone 3-tier `IndirectSpecular`, Relief POM `SSDO` + contact shadows, merged `TransparencyFroxels`, async compute overlap, and `Streamlined Compose` denoising), directional/spherical/spot/polygonal/DTAL light uploads, optional cluster `skyVis`, and lightstyles.
- **Applies to:** Every host rendering 3D lit geometry through `QuakeRaySDK`. Legacy CPU PVS light lists do not exist.
- **Mode A vs Mode B ownership:**
  - **Mode A (Pure C ABI host):** Host uploads all active lights per frame with stable `uniqueID`s (`LGT-02`..`LGT-05`) and either passes `pIlluminationParams = nullptr` for full GPU GI/ReSTIR defaults or populates every `QrDrawFrameIlluminationParams` field (`LGT-01`, `LGT-06`..`LGT-14`).
  - **Mode B (`EditorSceneRuntime` + `EditorFormatAdapter` host):** `EditorSceneRuntime` automatically uploads authored static map lights, sun, static DTAL groups, local `LightVolume` boxes, `QrDrawFrameIlluminationParams`, and `qrUploadClusterSkyVisibility`, while the host runtime **must still** upload gameplay dynamic lights (muzzle flashes, rockets, flashlights, switchable `lightStyleScales`) with **disjoint, frame-stable `uniqueID`s** (`>= 0x4000000000000000ull`) and dynamic mesh DTAL (`BuildEditorDynamicMeshAreaLights`).

## 2. Lifecycle & Exact Call Order

```text
[Map Load]
  (BSP/portal hosts only) Fold non-solid clusters to <= 8191 -> qrUploadClusterSkyVisibility
  (Optional indoor room isolation) qrGenerateLocalLightVolumes (<= QR_LIGHT_VOLUME_MAX_LOCAL = 100, meters)
  (Mode B) EditorSceneRuntime::UploadStaticGeometry builds static DTAL & UploadWorldClusters uploads skyVis

[Per Frame (inside qrStartFrame .. qrDrawFrame)]
  Optional parallel worker light bracket: qrBeginDeferredLightUploads
    -> qrUploadDirectionalLight (AT MOST 1 per frame! Stable uniqueID)
    -> qrUploadSphericalLight (stable uniqueID across frames, metric position & radius)
    -> qrUploadSpotLight (stable uniqueID, half-angles angleInner/angleOuter in RADIANS)
    -> qrUploadPolygonalLight / qrUploadTexturedAreaLight / qrUploadTexturedAreaLights / qrUploadDtalGroups
  Optional parallel worker light bracket end: qrEndDeferredLightUploads -> qrFlushDeferredLightUploads
  -> Optional: qrSetLightGridReachOverrides (metric reaches keyed by persistent uniqueID)
  -> Populate QrDrawFrameTexturesParams::lightStyleScales[0..63] (default 1.0f for all unused slots!)
  -> Populate QrDrawFrameInfo::pIlluminationParams:
       - Pass nullptr (recommended baseline) -> enables ALL id Tech 8 GI/ReSTIR modules with calibrated defaults
       - OR pass non-null QrDrawFrameIlluminationParams with ALL fields explicitly initialized!
  -> qrDrawFrame
```

## 3. Host Implementation Contract Matrix

| ID | Sub-Feature / Behavior | SDK Inputs (Exact Calls, Structs & Non-Zero Fields) | SDK Outputs (Drains / Queries) | Host Responsibilities & Common Stub Traps | Tier | Verification Criterion |
|---|---|---|---|---|---|---|
| `LGT-01` | `QrDrawFrameIlluminationParams` Defaults vs Full Configuration | `QrDrawFrameInfo::pIlluminationParams` (`nullptr` for full SDK defaults; OR non-null `QrDrawFrameIlluminationParams` with `idTech8Configured = QR_TRUE`, `cellWorldSize = 2.0f`, `denoiserEnabled = QR_TRUE`, `giBounceRays = 1.0f`, and all module toggles explicitly populated) | All 8 GPU GI/lighting passes active | **Critical zero-struct trap:** Passing a non-null zero-initialized `QrDrawFrameIlluminationParams` (even if `idTech8Configured == QR_FALSE`!) clamps `cellWorldSize` to `2.5e-5 m` and sets `denoiserEnabled = 0` and `giBounceRays = 0` — and if `idTech8Configured == QR_TRUE`, turns off `lightGridEnabled`, `restirEnabled`, `restirAdaptive`, `lightVolumeEnabled`, `radianceCacheEnabled`, `finalGatherEnabled`, `ssdoEnabled`, `transparencyFroxelEnabled`, and `asyncComputeEnabled`! | `Required` | Indirect bounce, ReSTIR direct shadows, SSDO, and denoising are all active without black rooms or noisy un-denoised output. |
| `LGT-02` | Frame-Stable Persistent Light `uniqueID`s | `uniqueID` field on `QrDirectionalLightUploadInfo`, `QrSphericalLightUploadInfo`, `QrSpotLightUploadInfo`, `QrPolygonalLightUploadInfo`, `QrTexturedAreaLightUploadInfo`, `QrDtalGroupUploadInfo` | Temporal ReSTIR `prevToCur` reservoir remap & stable `LightVolume` / `FinalGather` history | Keep every logical light's `uniqueID` **constant across frames** while it moves, flickers, or changes radius! Assigning `0, 1, 2, ...` per frame breaks ReSTIR temporal reuse and invalidates `LightVolume` (`8`-frame TTL) + `FinalGather` every single frame. Keep dynamic IDs disjoint from static/editor IDs (`>= 0x4000000000000000ull`). | `Required` | Moving rockets/flashlights converge cleanly without shadow shimmering or constant `LightVolume` probe spikes. |
| `LGT-03` | Directional Sun Light & Indirect Sun Bounce | `qrUploadDirectionalLight` (`QrDirectionalLightUploadInfo`: stable `uniqueID`, irradiance `color`, unit `direction`, `angularDiameterDegrees`), `QrDrawFrameIlluminationParams::sunBounceRange` (in **meters**), `sunBounceScale` | Shadow map + direct sun NEE + multi-bounce GI sun | Call `qrUploadDirectionalLight` **at most once per frame** (a second call fails validation); align `direction` with `QrDrawFrameSkyParams::proceduralSunDirection`; convert `sunBounceRange` to **meters**. | `Conditional` | Outdoor sky areas cast directional shadows and indirect sun bounce tracks solar angle and color. |
| `LGT-04` | Spherical & Spot Dynamic Lights (`<= 4095`) | `qrUploadSphericalLight` (`QrSphericalLightUploadInfo`: stable `uniqueID`, metric `position`, metric `radius`, emitted power `color`), `qrUploadSpotLight` (`QrSpotLightUploadInfo`: unit `direction`, `angleInner` & `angleOuter` in **radians**), `QrDrawFrameInfo::lightUniqueIdIgnoreFirstPersonViewerShadows` | Registered GPU lights (`<= QR_MAX_REGISTERED_LIGHTS = 4095`) | Re-upload active dynamic lights every frame in **meters**; pass `angleInner` and `angleOuter` as **half-angles in radians** (`angleInner <= angleOuter`, never degrees!); skip dead lights (`r + g + b < 0.0001f`); set `lightUniqueIdIgnoreFirstPersonViewerShadows` to the player muzzle/flashlight `uniqueID` so the `FIRST_PERSON_VIEWER` shadow body never blocks the player's own flashlight/muzzle flash. | `Required` | Muzzle flashes, rockets, torches, and flashlights illuminate geometry with accurate soft shadows and cone angles. |
| `LGT-05` | Polygonal, Textured Area & Clipped Dynamic DTAL Lights | `qrUploadPolygonalLight` (`QrPolygonalLightUploadInfo`), `qrUploadTexturedAreaLight`, `qrUploadTexturedAreaLights` (`QrTexturedAreaLightUploadInfo`), `qrUploadDtalGroups` (`QrDtalGroupUploadBatch`, `QrDtalGroupUploadInfo`, `QrDtalMemberUpload`, `<= QR_DTAL_MAX_UPLOAD_MEMBERS = 131072`), `BuildEditorDynamicMeshAreaLights` | Surface & dynamic mesh area-light illumination | Pass metric positions and `area` in **m²**; for glowing dynamic models in Mode B, clip emissive UV islands via `BuildEditorDynamicMeshAreaLights` (world-space host units, disjoint `nextUniqueId`) into `sceneRuntime.UploadEmissiveLights`, and set `QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT` only when DTAL is NOT emitted for that surface. | `Conditional` | Glowing wall panels, lava brushes, and emissive monster/weapon parts cast soft area light without fireflies or double emission. |
| `LGT-06` | Cascaded GPU LightGrid & Metric Reach Overrides | `QrDrawFrameIlluminationParams::lightGridEnabled = QR_TRUE`, optional `qrSetLightGridReachOverrides(instance, pUniqueIds, pReaches, count)` | `qrGetLightGridStats` (`QrLightGridStats`), `qrGetLightGridList`, `qrGetLightGridTail` (`QrLightGridTailEntry`) | Convert `pReaches` overrides to **meters** and key them by the light's persistent `uniqueID`; verify `qrGetLightGridStats` shows populated cells without systematic overflow. | `Required` | Large/distant lights reach intended rooms cleanly and `QrLightGridStats` reports zero unexpected light drops. |
| `LGT-07` | Direct ReSTIR, Adaptive ReSTIR (`v0.93.0`) & NEE | `QrDrawFrameIlluminationParams` (`restirEnabled = QR_TRUE`, `restirCandidates` `1..64` default `8`, `restirAdaptive = QR_TRUE`, `neeLightSamples` `1..2`) | 1-shadow-ray ReSTIR in dense cells + multi-NEE in sparse cells | Whenever `idTech8Configured == QR_TRUE`, explicitly set `restirAdaptive = QR_TRUE` so sparse cells (`<= 4` local lights, no tail) use clean direct NEE instead of 1-winner resampling; clamp `neeLightSamples` to `1..2`. | `Required` | Dense multi-light rooms resolve smoothly in 1 shadow ray while sparse hallways show zero shadow grain. |
| `LGT-08` | World Radiance Cache (WRC) | `QrDrawFrameIlluminationParams` (`radianceCacheEnabled = QR_TRUE`, `radianceCacheSplitEnabled = QR_TRUE`, `radianceCacheCellSize = 0.25f` m, `radianceCacheLodDistance = 25.6f` m, `radianceCacheAge = 30`) | 262k-entry GPU radiance hash + same-frame warmup | Convert `radianceCacheCellSize` and `radianceCacheLodDistance` to **meters**; keep `radianceCacheSplitEnabled = QR_TRUE` so newly disoccluded corners warm up on the same frame. | `Required` | Multi-bounce indirect GI illuminates deep rooms without 1-frame dark disocclusion lag. |
| `LGT-09` | Toroidal & Local Room Irradiance Volumes (`LightVolume`) | `QrDrawFrameIlluminationParams` (`lightVolumeEnabled = QR_TRUE`, `lightVolumeWeight = 0.25f`, `lightVolumeRays` `16..64`, `lightVolumeLocalCount <= 100`, `lightVolumeLocal[]` of `QrLightVolumeLocal`), `qrGenerateLocalLightVolumes` (`QrLocalLightVolumeGenInfo`) | 6 toroidal cascades + 32 streaming `10x10x10` room volumes | Supply `QrLightVolumeLocal` (`origin` and `halfExtents` in **meters**, `<= QR_LIGHT_VOLUME_MAX_LOCAL = 100`) or generate them at map load via `qrGenerateLocalLightVolumes` so thin indoor walls do not leak neighbor-room GI. | `Required` | Adjacent bright and dark rooms separated by thin walls show zero indirect light bleed. |
| `LGT-10` | Final Gather & Standalone 3-Tier Specular GI | `QrDrawFrameIlluminationParams` (`finalGatherEnabled = QR_TRUE`, `finalGatherQuality` `0` half-res / `1` quarter-res, `giBounceRays = 1.0f`, `restirGiEnabled`, `enableSecondBounceForIndirect`) | Diffuse SH Final Gather + `Hi-Z SSR -> RayQuery -> LightVolume` specular | Keep `finalGatherEnabled = QR_TRUE` (only set `restirGiEnabled = QR_TRUE` when intentionally testing legacy `finalGatherEnabled = QR_FALSE`); ensure viewmodel uses `QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON` so GI/SSR history stays clean around weapon edges. | `Required` | Diffuse indirect bounce and glossy reflections stabilize cleanly without dark weapon-border ghosting. |
| `LGT-11` | Relief POM SSDO, Contact Shadows & Denoiser | `QrDrawFrameIlluminationParams` (`ssdoEnabled = QR_TRUE`, `ssdoStrength = 1.0f`, `ssdoRadius = 0.45f` m, `denoiserEnabled = QR_TRUE`), `QrDrawFrameTexturesParams::fltEnable` | Crevice micro-occlusion, contact shadows & Streamlined Compose denoising | Pass `ssdoRadius` in **meters**; keep `denoiserEnabled = QR_TRUE` during gameplay. | `Required` | Corners, Relief POM bricks, and small props have grounded contact shadows and noise-free lighting. |
| `LGT-12` | Transparency / Light-Shaft Froxels & Async Compute | `QrDrawFrameIlluminationParams` (`transparencyFroxelEnabled = QR_TRUE`, `transparencyFroxelQuality` `0..2`, `transparencyFroxelBlend = 1.0f`, `asyncComputeEnabled = QR_TRUE`) | Merged SH4 froxel volume + async compute overlap | Keep `transparencyFroxelQuality` in `0..2` and `transparencyFroxelBlend` in `0.0f..1.0f`. | `Required` | Glass, fog, light shafts, and particles receive unified volumetric lighting without 4K frame-time spikes. |
| `LGT-13` | Cluster Sky Visibility (`<= 8191`) vs Clusterless Mode | Optional `qrUploadClusterSkyVisibility` (`QrClusterSkyVisibilityUploadInfo`: `clusterCount <= 8192`, 1-shifted `pSkyVisibilityMask`, `QrVertex::cluster = c + 1`); OR omit for clusterless (`QrVertex::cluster = 0`, `QR_CLUSTER_NONE` `~0u` on volumetric smoke) | Indoor sky-ray skipping & outdoor smoke sun lighting | **Clusterless rule:** When omitting `qrUploadClusterSkyVisibility`, set `QrVertex::cluster = QR_CLUSTER_NONE` (`~0u`) on volumetric smoke vertices (`FX-06`), because `cluster == 0` disables direct sunlight on smoke! **BSP rule:** If a map has `> 8191` non-solid leaves (`BSP2`, `BSP30`), fold leaves spatially to `<= 8191` clusters and nudge split-plane vertices out of solid cluster `0`. | `Conditional` | Indoor rooms skip wasted sky rays, huge `> 8191`-leaf maps load without overflow, and clusterless volumetric smoke receives sunlight. |
| `LGT-14` | Animated Lightstyles, Deferred Parallel Uploads & Timings | `QrDrawFrameTexturesParams::lightStyleScales[0..63]` + 1-based `QrVertex::lightStyles`, `qrBeginDeferredLightUploads`, `qrEndDeferredLightUploads`, `qrFlushDeferredLightUploads` | `qrGetIdTech8GpuTimings` (`QrIdTech8GpuTimings`) | Initialize all 64 `lightStyleScales` to `1.0f` and update active engine styles (`'a'..'z'`) every frame; pair `qrBeginDeferredLightUploads` with `qrEndDeferredLightUploads` + `qrFlushDeferredLightUploads` before `qrDrawFrame`. | `Conditional` | Flickering/switchable lights modulate world surfaces and coupled particle emitters; parallel light tasks cause zero races. |

## 4. Copy-Paste Minimal Wiring Snippets

### Stable Light `uniqueID` Namespaces + Dynamic Spherical & Spot Light Upload

```cpp
// Disjoint host runtime light uniqueID namespaces (>= 0x4000000000000000ull avoids ALL EditorSceneRuntime IDs!)
static constexpr uint64_t kHostLightBaseEntity     = 0x4100000000000000ull; // + persistent edict/entity slot
static constexpr uint64_t kHostLightBaseDlight     = 0x4200000000000000ull; // + persistent dlight slot + spawnGen*4096
static constexpr uint64_t kHostLightPlayerMuzzle   = 0x4300000000000001ull; // linked to lightUniqueIdIgnoreFirstPersonViewerShadows

// 1. Dynamic point light (positions & radius in METERS!)
QrSphericalLightUploadInfo point = {};
point.uniqueID = kHostLightBaseEntity + static_cast<uint64_t>(entitySlot); // STABLE across frames!
point.position = { { posQu[0] * kMetersPerUnit, posQu[1] * kMetersPerUnit, posQu[2] * kMetersPerUnit } };
point.radius = sourceRadiusQu * kMetersPerUnit; // e.g. 0.05f..0.25f m
point.color = { { linearR * intensity, linearG * intensity, linearB * intensity } };
if (point.color.data[0] + point.color.data[1] + point.color.data[2] >= 0.0001f)
{
    qrUploadSphericalLight(instance, &point);
}

// 2. Dynamic flashlight / spotlight (half-angles in RADIANS!)
QrSpotLightUploadInfo spot = {};
spot.uniqueID = kHostLightPlayerMuzzle;
spot.position = { { eyeQu[0] * kMetersPerUnit, eyeQu[1] * kMetersPerUnit, eyeQu[2] * kMetersPerUnit } };
spot.direction = { { fwd[0], fwd[1], fwd[2] } }; // Unit vector
spot.radius = 0.04f;                             // 4 cm emitter disc radius in meters
spot.angleInner = 12.0f * (3.14159265f / 180.0f);
spot.angleOuter = 24.0f * (3.14159265f / 180.0f);
spot.color = { { 6.0f, 5.6f, 4.8f } };
qrUploadSpotLight(instance, &spot);

drawInfo.lightUniqueIdIgnoreFirstPersonViewerShadows = { kHostLightPlayerMuzzle, QR_TRUE };
```

## 5. Critical Invariants, Forbidden Shortcuts & No-Op Fields

- **FORBIDDEN:** Sequential per-frame light numbering (`light.uniqueID = frameLightCounter++`). Every moving or flickering light MUST keep the same `uniqueID` from spawn until death.
- **FORBIDDEN:** Passing a non-null zero-initialized `QrDrawFrameIlluminationParams` to `QrDrawFrameInfo::pIlluminationParams` (either pass `nullptr` for full calibrated defaults, or populate **every** field including `cellWorldSize = 2.0f`, `denoiserEnabled = QR_TRUE`, `giBounceRays = 1.0f`, and `restirAdaptive = QR_TRUE`).
- **FORBIDDEN:** Passing degrees instead of **half-angle radians** to `QrSpotLightUploadInfo::angleInner` / `angleOuter`.
- **FORBIDDEN:** Uploading more than **1** directional light (`qrUploadDirectionalLight`) in the same frame.
- **FORBIDDEN:** Leaving `QrVertex::cluster = 0` on volumetric smoke puffs when running clusterless (always use `QR_CLUSTER_NONE` = `~0u`).
- **Deprecated / No-Op Fields (Leave Zero — Do Not Wire):**
  - `QrDrawFrameIlluminationParams::maxBounceShadows` — unused by active RHI lighting passes.

## 6. Reference Host Files & Cross-Engine Notes

- **Reference host (Quake / id Tech 1):** See `Quake/rt_lights.c`, `Quake/rt_light_volume_local.c`, `Quake/rt_idtech8_policy.c`, `Quake/rt_dtal_groups.c`, and `Quake/gl_rlight.c`.
- **Cross-engine adaptations:**
  - **id Tech 4 (Doom 3 / RoE):** All `renderLight_t` lights are dynamic; key `uniqueID` by persistent light handle/slot (never per-frame visible-light list index!), convert Doom 3 light box/frustum reaches to meters, and wire both base `neo/game` and `neo/d3xp` weapon/flashlight light IDs.
  - **GoldSrc / Quake 1 (`BSP2`):** Fold `> 8191` BSP leaves spatially (`<= 8191`) before `qrUploadClusterSkyVisibility`, extract `light_environment` as `qrUploadDirectionalLight`, and honor `spawnflags & 1` initially-off switchable lights via `lightStyleScales`.

## 7. Agent Audit Template

Evaluate every row in Section 3 against the target host codebase and assign exactly one status per ID (every `PASS` MUST cite exact `file:line` evidence):
- **`PASS`**: All SDK inputs are wired with stable `uniqueID`s, metric units (`m`, `m²`, radians), and complete illumination/lightstyle defaults.
- **`PARTIAL`**: Core call exists, but `restirAdaptive`, `lightUniqueIdIgnoreFirstPersonViewerShadows`, `QR_CLUSTER_NONE` smoke, or metric reach conversion is missing.
- **`STUB`**: Sequential `0..N` per-frame `uniqueID`s, degrees in spot angles, or zeroed `QrDrawFrameIlluminationParams`.
- **`MISSING`**: Feature is not wired in the host at all.
- **`N/A`**: Explicitly inapplicable (`Conditional` rows only, with justification).

```markdown
| ID | Status | Host Files / Symbols (`file:line`) | Gap / Evidence |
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
