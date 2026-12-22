# Lights, DTAL and direct sampling

Hosts upload logical lights after `qrStartFrame` and before `qrDrawFrame`.
Light upload records are frame inputs; referenced arrays are consumed
synchronously. Re-upload every logical light that should exist in the current
frame.

## Light kinds

| Kind | Public record | Important fields |
|---|---|---|
| Directional | `QrDirectionalLightUploadInfo` | `uniqueID`, `color`, `direction`, `angularDiameterDegrees` |
| Spherical point | `QrSphericalLightUploadInfo` | `uniqueID`, `color`, `position`, `radius`, `normal` |
| Spot | `QrSpotLightUploadInfo` | `uniqueID`, `color`, `position`, `direction`, `radius`, inner/outer half-angles |
| Polygonal | `QrPolygonalLightUploadInfo` | `uniqueID`, `color`, three positions |
| Textured area | `QrTexturedAreaLightUploadInfo` | geometry, material, area, cone/projector fields |
| DTAL group | `QrDtalGroupUploadInfo` + members | bounds, reach, material, power, area and member range |

Positions, radii, reaches and bounds are meters. Areas are square meters.
Directions are unit vectors. Spot cone half-angles are radians. Light color
follows [spatial-contract.md](spatial-contract.md): directional is irradiance,
while spherical/spot/polygonal use relative emitted power and textured-area/DTAL
use radiance.

There can be one directional light per frame. The other light types may be
uploaded multiple times.

## Stable identity and lifetime

`uniqueID` identifies one logical light across moves, fixes, and frames. Keep it
stable while the light changes color, intensity, radius, or position. Use a new
ID only when a different light replaces it.

All ordinary light uploads are frame-scoped. A host with persistent game lights
still re-uploads them each frame. Parallel host producers can record lights into
up to `QR_MAX_DEFERRED_LIGHT_UPLOAD_SLOTS` (`64`) isolated `thread_local`
slots (`0 .. 63`, e.g., slot `0` on the owner/world thread and `1u + workerIdx`
on worker threads) without mutex contention, then flush once before
`qrDrawFrame`:

```c
qrBeginDeferredLightUploads(instance, slot); /* slot in 0..63 */
/* producer on that slot calls ordinary qrUpload...Light functions */
qrEndDeferredLightUploads(instance);
/* after joining workers: */
qrFlushDeferredLightUploads(instance);
```

## Quake lights and dlights

Quake's dynamic lights, map lights and emissive geometry are host-side
producers:

| Quake source | Public result |
|---|---|
| `RT_UploadAllDlights` | Per-frame spherical or spot lights derived from `cl_dlights` |
| `RT_UploadAllElights` | Authored map lights |
| `RT_AddEmissiveLight` / alias emissive lights | Emissive surface light registration |
| World-model lights | Polygonal/world-light uploads and cluster sources |

There is no `qrUploadDlight`; another host maps its transient point/cone light
to `qrUploadSphericalLight` or `qrUploadSpotLight`. Quake's
`rt_dlight_intensity` and `rt_dlight_radius` are host defaults, not SDK fields.

## DTAL

DTAL uploads two arrays in one call:

```c
QrDtalGroupUploadBatch batch = {0};
batch.groupCount = groupCount;
batch.pGroups = groups;
batch.memberCount = memberCount;
batch.pMembers = members;
qrUploadDtalGroups(instance, &batch);
```

Each group selects its member slice with `memberBase` and `memberCount`.
`QR_DTAL_MAX_UPLOAD_MEMBERS` is `131072`; `QR_MAX_REGISTERED_LIGHTS` is
`4095`. The group's `center`, bounds, `reach`, `boundsRadius` and member
positions/areas are metric. Normals, UVs, probabilities and `estimatedPower`
are not converted.

The SDK computes DTAL and cluster LOD internally. Host code chooses the source,
identity and budget, not the internal distance group.

## LightGrid, ReSTIR, and NEE

Local lighting uses a host-independent GPU pipeline:

```text
per-frame local lights (spherical / spot / polygonal / DTAL)
  -> optional qrUploadClusterSkyVisibility / qrSetLightGridReachOverrides
  -> qrDrawFrame
```

Cluster IDs and `skyVis` bits (`<= 8192` clusters) are topology, not spatial
units. Omitting `qrUploadClusterSkyVisibility` requests the SDK's all-sky-visible
fallback (`0xFF`, suitable for clusterless hosts passing `QrVertex::cluster = 0`).
`rt_enable_pvs=0` is a legacy host policy, not a public SDK switch.

NEE evaluates explicit light samples in the direct pass:

- `QrDrawFrameIlluminationParams.neeLightSamples` is clamped to `1..2`.
- `lightGridEnabled` builds a host-independent 8-cascade world-space light grid
  on the GPU (`CmBuildLightGrid`, 128 IDs per cell plus per-cell streaming tail
  reservoir) directly from the frame's uploaded metric lights; when the host
  also calls `qrSetLightGridReachOverrides`, per-light reach overrides refine
  culling bounds without blocking clusterless hosts.
- `restirEnabled` enables temporal + spatial Direct ReSTIR resampling over the
  light grid (or global light list when grid cells are uncovered), remapping
  previous-frame light indices through `BINDING_LIGHT_SOURCES_INDEX_PREV_TO_CUR`.
- `restirCandidates` is clamped to `1..64`.
- Invalid or lighting-less geometry should be rejected on the host; the SDK
  already drops zero/degenerate area lights.

Quake maps `rt_nee_samples`, `rt_light_grid`, `rt_restir` and `rt_restir_candidates`
to those fields. They are host controls, not renderer cvars. See
[idtech8-architecture.md](idtech8-architecture.md) for buffer layouts and defaults.

## Validation

1. Move each light across cascades without changing `uniqueID`.
2. Verify spherical, spot, polygonal, textured-area and DTAL paths separately.
3. Toggle each light and confirm the changed contribution disappears.
4. Test the 4095 registered-light and 131072 DTAL-member limits.
5. Exercise omitted-`skyVis` fallback and map teardown.
6. Inspect light-grid saturation and per-cell lists via `qrGetLightGridStats` / `qrGetLightGridList`.
