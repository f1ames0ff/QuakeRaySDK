# id Tech 8 Lighting Architecture in QuakeRaySDK

QuakeRaySDK implements a six-module id Tech 8-inspired GPU lighting pipeline built
atop NVRHI/Vulkan, with host-independent light feeding and full parity between
cluster-less hosts and Quake BSP hosts.

## Overview of the Six Modules

1. **Cascaded GPU Light Grid (`LightGrid.{h,cpp}`, `CmBuildLightGrid.comp.hlsl`, `Q2LightGrid.hlsli`)**
   - 8 nested spatial cascades (base span 32 m, cell size 2 m, camera snap 16 m, 16x16x16 per cascade = 32,768 cells).
   - Stores up to **128 light IDs per cell** (16 MiB) using importance ranking, plus a **streaming per-cell tail reservoir** (`{tailLightIndex, tailWeightSum}` in Set 6 binding 23, 256 KiB) for candidates beyond the top-128 min-heap so dense maps never abruptly drop to uniform global sampling.
   - `LightManager` populates `ShLightGridSource` directly from frame-uploaded local lights in metric coordinates whenever `lightGridEnabled != 0` — clusterless hosts (`Q3: RT`, `Q2`, standalone `quakerayeditor`) receive the full GPU grid automatically, while hosts uploading `qrUploadClusterLightSources` apply custom reach refinement on top.
   - CPU oracle `LightGrid::Build` is evaluated lazily only when `qrGetLightGridStats` or `qrGetLightGridList` is called.

2. **Direct ReSTIR (`RestirReservoir.h`, `Restir.hlsli`, `RestirSampling.hlsli`)**
   - Ping-pong pixel reservoirs (2 x W x H x 16 B, M-cap 64) at Set 6 binding 17.
   - Temporal history remaps `prev.lightIndex` through `BINDING_LIGHT_SOURCES_INDEX_PREV_TO_CUR` before G-buffer surface validation and 4 spatial taps, eliminating single-frame flashes when dynamic lights spawn or expire.

3. **World Radiance Cache (`RadianceCache.{h,cpp}`, `RadianceCache.hlsli`)**
   - 262,144 entries x 32 B (8 MiB, Set 6 binding 19) + 262,144 x 4 B active tags (1 MiB, Set 6 binding 22) = **9 MiB total**, keyed by spatial cell, LOD distance, 9-bit quantized normal, and 4-slot linear probing.
   - Populated on first indirect bounces (`RtQ2Indirect.rgen.hlsl`) and queried/populated during volume probe shading.
   - Automatically cleared when runtime `radianceCacheParams` (`cellSize` / `lodDistance`) change or on world-cache invalidation.

4. **Cascaded & Local Irradiance Volumes (`LightVolume.{h,cpp}`, `LightVolumeGpu.hlsli`, `LightVolumeShade.hlsli`, `RtLightVolume*.rgen.hlsl`, `CmCommitLightVolume.comp.hlsl`)**
   - 6 spatial cascades (`16^3` each = 24,576 probes) + up to 8 host-placed `10^3` local SH4 probe volumes (8,000 probes) + a 5,096-probe commit staging tail (`37,672 x 64 B` = **2.30 MiB** at Set 6 binding 18).
   - Probe updates write staged results into the tail (`offset 32,576`) while multi-bounce reads sample the immutable `[0..32,575]` range; `CmCommitLightVolume.comp.hlsl` commits updated probes after shading so intra-dispatch sibling reads never race.
   - Supports monolithic trace+shade (`RtLightVolume.rgen.hlsl`) and split visibility + deferred cache shading (`RtLightVolumeShade.rgen.hlsl` over Set 6 binding 21 hit records, gated on `RhiRtDirectPass::IsVolumeSplitReady()`). Split hit records are lazily sized to `activeProbes x configuredRays x 64 B` (**4.00 MiB** at default 16 rays / 0 local volumes up to **19.91 MiB** at 64 rays + local volumes; 64 B stand-in when disabled or monolithic).
   - Editing local volumes performs a ranged clear of only the local-volume probe region (`[24,576..32,575]`), preserving all 6 cascades.

5. **ReSTIR GI + ASVGF Integration (`RestirGiReservoir.h`, `RestirGi.hlsli`, `RtQ2Indirect.rgen.hlsl`)**
   - Ping-pong bounce reservoirs (2 x W x R x 48 B at Set 9 binding 0) paired with screen-space motion vectors (`FB_IMAGE_INDEX_MOTION_DLSS` at Set 10 binding 0).
   - Indexes regular screen coordinates (`getRegularPixFromCheckerboardPix`), validates receiver normal age/direction and previous-frame G-buffer geometry, verifies visibility, and feeds `shadingWeight = q2GiWeight(reservoir)` into `q2ShadeIndirect` alongside bounce emission regularization and specular clamping.
   - Allocates a 96-byte stand-in buffer when disabled at runtime.

6. **Camera-Centered Transparency Froxels (`TransparencyFroxelVolume.{h,cpp}`, `TransparencyFroxels.hlsli`, `CmBuildTransparencyFroxels.comp.hlsl`)**
   - Camera-centered 32.0 m Z-up SH4 probe cube (Set 6 binding 20), **lazily allocated for the active tier** (`48 B` stand-in when off, `0.75 MiB` low, `6.00 MiB` medium, `48.00 MiB` high).
   - Z-up quality tiers (`X x Y x Z`): `0` = `32x32x16`, `1` = `64x64x32`, `2` = `128x128x64`.
   - Unlit/wall probes and disabled-volume frames write a `sh[0][0] = -1.0` sentinel; trilinear consumers gate on `lightVolumeParams.x > 0.5`, renormalize only valid (`sh[0][0] >= 0.0`) corners, and preserve fallback ambient when no valid corner exists.
   - Sampled by glass paint shading (`GlassPaint.hlsli`), traced particle stand-ins behind glass (`ParticleProxies.hlsli`), rasterized particles reconstructed at view depth (`RsParticle.frag.hlsl`), and smoke billboards (`RsSmoke.frag.hlsl`) with aligned `SMOKE_AMBIENT_GAIN` scaling and smooth 16 m box-boundary fading.

## GPU Descriptor Layout & Frame Ordering

- **Set 6 (`RhiRtDirectPass::lightLayout`)** adds bindings:
  - `12..16, 23`: `Q2_LIGHT_GRID_{OFFSETS,IDS,HEADER,SOURCES,COUNTS,TAIL}` (`CmBuildLightGrid` dispatches `4x4x32` workgroups of `[numthreads(4,4,4)]`)
  - `17`: `Q2_RESTIR_RESERVOIRS`
  - `18, 21`: `Q2_LIGHT_VOLUME_{PROBES,HITS}`
  - `19, 22`: `Q2_RADIANCE_CACHE{,_ACTIVE}`
  - `20`: `Q2_TRANSPARENCY_FROXELS`
- **Set 9 & Set 10 (`RhiRtIndirectPass`)**: ReSTIR GI reservoirs (UAV 0) and GI motion vectors (SRV 0).
- **Hoisted Prepass & Frame Ordering**: `NvrhiFrameSkeleton::RecordIdTech8LightingPrepass` executes after primary visibility/decals and **before** `RhiLightShaftVolumePass`, `RhiRtReflRefrPass` (`GlassPaint` / `ParticleProxies`), `RhiRtDirectPass`, `RhiRtIndirectPass`, and `RhiRasterOverlayPass`:
  1. `RhiRtDirectPass::EnsureLightSet` (idempotent per `frameId`: light copies, pending clears, stats fill, and `CmBuildLightGrid`).
  2. `RhiRtDirectPass::DispatchLightVolume` (monolithic or split `RtLightVolume*.rgen` -> `CmCommitLightVolume.comp` -> UAV barrier on probes & WRC).
  3. `RhiRtDirectPass::DispatchTransparencyFroxels` (`CmBuildTransparencyFroxels.comp` -> UAV barrier on froxels).
  Each stage uses its own internal GPU timer query outside `GPU_PASS_REFLREFR` and `GPU_PASS_DIRECT` without altering `QR_GPU_PASS_COUNT`.
- **Lazy Volumetric Targets & Cache Invalidation Policy**: `RhiLightShaftVolumePass` allocates its 3D frustum targets lazily on the first active frame (and releases them when disabled/idle). Screen-space history invalidation (`InvalidateScreenHistory` on `>2.5 m` jumps, UI returns, or denoiser toggles) is separated from world-cache invalidation (`InvalidateWorldCaches` on static-geometry reload / `preprocessStatic` or `>128 m` teleports).

## C ABI Defaults & Metric Boundary

All id Tech 8 configuration fields live at the end of `QrDrawFrameIlluminationParams` in [qray.h](../Include/qray/qray.h) behind `QrBool32 idTech8Configured`:

- Zero-initialized `QrDrawFrameIlluminationParams` (`idTech8Configured == QR_FALSE`) or `pIlluminationParams == nullptr` selects **SDK defaults ON** (`lightGridEnabled`, `lightVolumeEnabled`, `radianceCacheEnabled`, `radianceCacheSplitEnabled`, `restirGiEnabled`, and `transparencyFroxelEnabled`).
- Setting `idTech8Configured = QR_TRUE` lets hosts or deterministic GPU tests opt in or disable individual features explicitly.
- Metric conversion for `radianceCacheCellSize`, `radianceCacheLodDistance`, and `lightVolumeLocal` runs at the single host boundary in `SpatialFrame.cpp` (and `EditorSpatial.cpp` for `quakerayeditor`).
