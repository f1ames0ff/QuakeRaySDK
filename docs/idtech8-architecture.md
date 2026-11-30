# id Tech 8 Lighting Architecture in QuakeRaySDK

QuakeRaySDK implements a Wave 2 id Tech 8-inspired GPU lighting pipeline built
atop NVRHI/Vulkan, with host-independent light feeding, Async Compute prepass
overlap, and full parity between clusterless hosts and Quake BSP hosts.

## Overview of the Pipeline Modules

1. **Cascaded GPU Light Grid (`LightGrid.{h,cpp}`, `CmBuildLightGrid.comp.hlsl`, `Q2LightGrid.hlsli`)**
   - 8 nested spatial cascades (base span 32 m, cell size 2 m, camera snap 16 m, `16x16x16` per cascade = 32,768 cells).
   - Stores up to **128 light IDs per cell** (16 MiB) using `4x4x4` groupshared culling and directional masks, plus a **streaming per-cell tail reservoir** (`{tailLightIndex, tailWeightSum}` at Set 6 binding 23, 256 KiB) for candidates beyond the top-128 heap.
   - `LightManager` populates `ShLightGridSource` directly from frame-uploaded local lights in metric coordinates whenever `lightGridEnabled != 0` — clusterless hosts receive the full GPU grid automatically, while hosts uploading `qrUploadClusterLightSources` apply custom reach refinement on top.
   - CPU oracle `LightGrid::Build` is evaluated lazily only when `qrGetLightGridStats` or `qrGetLightGridList` is called.

2. **Direct ReSTIR (`RestirReservoir.h`, `Restir.hlsli`, `RestirSampling.hlsli`)**
   - Ping-pong pixel reservoirs (`2 x W x H x 16 B`, M-cap 64) at Set 6 binding 17.
   - Uses unbiased Wyman 2023 Pairwise MIS, strict 1 shadow ray per pixel, and temporal history remapping (`prev.lightIndex` through `BINDING_LIGHT_SOURCES_INDEX_PREV_TO_CUR`) before G-buffer surface validation and spatial reuse.

3. **World Radiance Cache (`RadianceCache.{h,cpp}`, `RadianceCache.hlsli`, `CmPrepareWrcIndirect.comp.hlsl`)**
   - **262,144 entries x 16 B (`RadianceCacheEntry`, 4 MiB)** at Set 6 binding 19 + **262,144 x 4 B active tags (1 MiB)** at Set 6 binding 22 (**5 MiB total**), packing RGB9E5 radiance, spatial/LOD key, 9-bit quantized normal, and 4-slot `globallycoherent` linear probing.
   - Unique active hit cells are compacted into `Q2_WRC_ACTIVE_CELLS` (`WRC_MAX_ACTIVE_CELLS = 65,536`, Set 6 binding 24) with indirect dispatch arguments in `Q2_WRC_INDIRECT_ARGS` (Set 6 binding 25), eliminating redundant per-ray inline shading via `DispatchIndirect`.
   - Automatically cleared when runtime `radianceCacheParams` (`cellSize` / `lodDistance`) change or on world-cache invalidation.

4. **Compute `RayQuery` Cascaded & Local Irradiance Volumes (`LightVolume.{h,cpp}`, `LightVolumeGpu.hlsli`, `LightVolumeShade.hlsli`, `CmLightVolumeTrace.comp.hlsl`, `CmLightVolumeShade.comp.hlsl`, `CmLightVolumeIntegrate.comp.hlsl`)**
   - 6 toroidal cascades (`16^3` each = 24,576 probes) + up to **`QR_LIGHT_VOLUME_MAX_LOCAL = 100` local `10^3` volumes** (`124,576 x 64 B` = **7.60 MiB** at Set 6 binding 18).
   - Updated asynchronously/separately via compute **`RayQuery` visibility tracing (`CmLightVolumeTrace`)**, writing compact **16 B `ShLightVolumeHit` records** (`Set 6 binding 21`), compacted cache shading (`CmPrepareWrcIndirect` -> `CmLightVolumeShade`), and octahedral integration (`CmLightVolumeIntegrate`) into GPU atlases: `8x8` inner + `1 px` border (`10x10` tile stride, `256` probes/row) in **`RGB9E5`/`R32UI` color (`binding 27`)** and **`RG16F` directional visibility (`binding 28`)** with Chebyshev weighting and EMA hysteresis.
   - Supports sky radiance sampling during volume shading and **targeted dirty-AABB invalidation** (`Set 6 binding 29`, up to 16 dynamic mover AABB pairs) alongside ranged clearing when local volumes (`[24,576..124,575]`) are edited.

5. **0-Shading 3-Tier Final Gather & Separable FP16 GI Denoiser (`RhiIdTech8GiPass.{h,cpp}`, `FinalGatherCommon.hlsli`, `CmFinalGather.comp.hlsl`, `CmGiDenoiseSeparable.comp.hlsl`, `CmGiUpscaleTemporal.comp.hlsl`, `IdTech8GiCompose.hlsli`)**
   - When `finalGatherEnabled != 0` (**SDK/Wave 2 default ON**), `CmFinalGather` runs at **`(1/2)x(1/2)`** (`finalGatherQuality = 0`) or **`(1/4)x(1/4)`** (`finalGatherQuality = 1`) with separated diffuse and roughness-gated GGX specular rays and **0 indirect shadow rays**.
   - Each bounce hit resolves radiance across three tiers (`fgResolveHitRadiance`):
     1. **Tier 1:** Screen-Space Cache (`PreFinal` previous-frame reprojection).
     2. **Tier 2:** World Radiance Cache (`RadianceCache`).
     3. **Tier 3:** Octahedral/SH Irradiance Volumes (`LightVolume`, local-first then cascades).
   - Reconstructed via a 2-stride separable `groupshared` FP16 SH filter (`CmGiDenoiseSeparable` with horizontal/vertical `stride=1` + `stride=3` passes weighted by geometric normals) and a 4-tap Poisson upscale + 24-frame temporal accumulation pass (`CmGiUpscaleTemporal`), bound into `CmQ2Atrous` and `CmQ2Adapter`.
   - When `finalGatherEnabled == 0`, the renderer falls back cleanly to the path-traced indirect pass (`RtQ2Indirect.rgen.hlsl`) + optional ReSTIR GI (`RestirGiReservoir.h`, `RestirGi.hlsli`, ping-pong bounce reservoirs on Sets 9/10) + ASVGF low-frequency path.

6. **Screen-Space Horizon SSDO & Specular Occlusion (`CmSsdoTrace.comp.hlsl`, `CmSsdoDenoiseTemporal.comp.hlsl`)**
   - When `ssdoEnabled != 0` (**SDK/Wave 2 default ON**), `CmSsdoTrace` + `CmSsdoDenoiseTemporal` compute horizon-based micro-occlusion, bent normals, multi-bounce AO, and specular occlusion using `ssdoStrength` (`[0, 2]`, default `1.0`) and `ssdoRadius` (metric default `0.45 m`, `18 u` in host units).
   - Composited into both `CmQ2Atrous` and `CmQ2Adapter` for crisp normal-map crevice contact shadows and character/weapon specular occlusion without altering traced BLAS/TLAS macro-occlusion.

7. **Unified Frustum-Aligned Transparency & Volumetric Froxels (`TransparencyFroxelVolume.{h,cpp}`, `TransparencyFroxels.hlsli`, `CmBuildTransparencyFroxels.comp.hlsl`)**
   - Frustum-aligned Wronski SH4 probe grid (Set 6 binding 20, **48 B per probe**), lazily allocated for the active tier (`48 B` stand-in when off):
     - `0` (Low): `64 x 36 x 32` (`3.38 MiB`)
     - `1` (Medium, default): `96 x 54 x 48` (`11.39 MiB`)
     - `2` (High): `128 x 72 x 64` (`27.00 MiB`)
   - Unlit/wall probes and disabled frames emit a `sh[0][0] = -1.0` sentinel; consumers (`GlassPaint.hlsli`, `ParticleProxies.hlsli`, `RsParticle.frag.hlsl`, `RsSmoke.frag.hlsl`) gate on `lightVolumeParams.x > 0.5`, renormalize valid corners, and blend with `transparencyFroxelBlend`.

## GPU Descriptor Layout, Async Compute & Frame Ordering

- **Set 6 (`RhiRtDirectPass::lightLayout`)** includes id Tech 8 bindings:
  - `12..16, 23`: `Q2_LIGHT_GRID_{OFFSETS,IDS,HEADER,SOURCES,COUNTS,TAIL}` (`CmBuildLightGrid` dispatches `4x4x32` groups of `[numthreads(4,4,4)]`)
  - `17`: `Q2_RESTIR_RESERVOIRS`
  - `18, 21, 26..29`: `Q2_LIGHT_VOLUME_{PROBES,HITS,LOCAL,OCTA_COLOR,OCTA_VIS,DIRTY_AABBS}`
  - `19, 22, 24, 25`: `Q2_RADIANCE_CACHE`, `Q2_RADIANCE_CACHE_ACTIVE`, `Q2_WRC_ACTIVE_CELLS`, `Q2_WRC_INDIRECT_ARGS`
  - `20`: `Q2_TRANSPARENCY_FROXELS`
- **Sets 9 & 10 (`RhiRtIndirectPass`)**: ReSTIR GI bounce reservoirs (UAV 0) and GI motion vectors (SRV 0).
- **Prepass, Async Compute Overlap & Frame Ordering** (`NvrhiFrameSkeleton`):
  1. `PrepareIdTech8LightSet`: idempotent per `frameId` (`RhiRtDirectPass::EnsureLightSet` — light copies, pending clears, stats fill, and `CmBuildLightGrid`).
  2. When `asyncComputeEnabled != 0` (**default ON**) and `RhiFrameContext::HasAsyncCompute()` is true, `StartAsyncIdTech8PrepassIfEnabled` submits graphics prep, opens the compute queue (`BeginAsyncCompute` -> `RecordIdTech8VolumeAndFroxels` -> `EndAsyncCompute`), and overlaps volume `RayQuery` tracing/shading/integration + frustum froxel building concurrently with independent graphics prepass work before `FinishIdTech8Prepass` calls `WaitGraphicsOnAsyncCompute`. Otherwise `RecordIdTech8LightingPrepass` records the volume + froxel stages inline before `RhiLightShaftVolumePass`, `RhiRtReflRefrPass`, `RhiRtDirectPass`, and `RhiIdTech8GiPass` / `RhiRtIndirectPass`.
  3. After direct/indirect/final-gather passes complete, `RhiRtComposePass` runs denoiser & composite shaders (`CmQ2Atrous` / `CmQ2Adapter`) and `RhiIdTech8GiPass::CaptureScreenRadiance` updates the Tier 1 `PreFinal` history buffer for the next frame's Final Gather.
- **Lazy Volumetric Targets & Cache Invalidation Policy**: `RhiLightShaftVolumePass` allocates its 3D frustum targets lazily on the first active frame. Screen-space history invalidation (`InvalidateScreenHistory` + `RhiIdTech8GiPass::InvalidateHistory` on `>2.5 m` jumps, UI transitions, or denoiser/FG toggles) is separated from world-cache invalidation (`InvalidateWorldCaches` on static-geometry reload or `>128 m` teleports).

## C ABI Defaults & Metric Boundary

All id Tech 8 configuration fields live at the end of `QrDrawFrameIlluminationParams` in [qray.h](../Include/qray/qray.h) behind `QrBool32 idTech8Configured`:

- Zero-initialized `QrDrawFrameIlluminationParams` (`idTech8Configured == QR_FALSE`) or `pIlluminationParams == nullptr` selects **Wave 2 SDK defaults ON**: `lightGridEnabled = 1`, `lightVolumeEnabled = 1` (`weight = 0.25f`, `rays = 16`), `radianceCacheEnabled = 1` (`0.25 m` cell / `25.6 m` LOD / `30` frames), `radianceCacheSplitEnabled = 1`, `transparencyFroxelEnabled = 1` (`quality = 1`, `blend = 1.0f`), `finalGatherEnabled = 1` (`quality = 0`), `ssdoEnabled = 1` (`strength = 1.0f`, `radius = 0.45 m`), `asyncComputeEnabled = 1`, and `restirGiEnabled = 0`.
- Setting `idTech8Configured = QR_TRUE` lets hosts or deterministic GPU tests override any subset explicitly.
- Metric conversion for `radianceCacheCellSize`, `radianceCacheLodDistance`, `ssdoRadius`, and `lightVolumeLocal` runs at the single host boundary in `SpatialFrame.cpp` (and `EditorSpatial.cpp` for `quakerayeditor`).
