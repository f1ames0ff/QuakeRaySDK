# id Tech 8 Lighting Architecture in QuakeRaySDK

QuakeRaySDK implements a Wave 3 (`W3.1–W3.6`) id Tech 8-inspired GPU lighting
pipeline built atop NVRHI/Vulkan, with host-independent light feeding,
multi-window Async Compute overlap, and full parity between clusterless hosts and
Quake BSP hosts. All ray-traced passes (`CmPrimary`, `CmReflRefr`, `CmDirect`,
`CmDirectInitial`, `CmQ2Indirect`, and the Final Gather / Light Volume passes)
run as compute shaders with inline `VK_KHR_ray_query`; `VK_KHR_ray_tracing_pipeline`
and shader binding tables are not used.

## Overview of the Pipeline Modules

1. **Cascaded GPU Light Grid (`LightGrid.{h,cpp}`, `CmBuildLightGrid.comp.hlsl`, `Q2LightGrid.hlsli`)**
   - 8 nested spatial cascades (base span 32 m, cell size 2 m, camera snap 16 m, `16x16x16` per cascade = 32,768 cells).
   - Stores up to **128 light IDs per cell** (16 MiB) using `4x4x4` groupshared culling with exact **15-axis SAT oriented bounding box culling (`ShLightGridObb`)** and directional masks, plus a **streaming per-cell tail reservoir** (`{tailLightIndex, tailWeightSum}` at Set 6 binding 23, 256 KiB) for candidates beyond the top-128 heap.
   - `LightManager` populates `ShLightGridSource` directly from frame-uploaded local lights in metric coordinates whenever `lightGridEnabled != 0` — clusterless hosts receive the full GPU grid automatically, while hosts calling `qrSetLightGridReachOverrides` apply custom reach refinement on top.
   - CPU oracle `LightGrid::Build` is evaluated lazily only when `qrGetLightGridStats` or `qrGetLightGridList` is called.

2. **Direct ReSTIR (`RestirReservoir.h`, `Restir.hlsli`, `RestirSampling.hlsli`)**
   - Ping-pong pixel reservoirs (`2 x W x H x 16 B`, M-cap 64) at Set 6 binding 17.
   - Uses unbiased Wyman 2023 Pairwise MIS, strict 1 shadow ray per pixel, and temporal history remapping (`prev.lightIndex` through `BINDING_LIGHT_SOURCES_INDEX_PREV_TO_CUR`) before G-buffer surface validation and spatial reuse.

3. **World Radiance Cache (`RadianceCache.{h,cpp}`, `RadianceCache.hlsli`, `CmPrepareWrcIndirect.comp.hlsl`, `CmPrepareWrcWarmupIndirect.comp.hlsl`, `CmWrcWarmupShade.comp.hlsl`)**
   - **262,144 entries x 16 B (`RadianceCacheEntry`, 4 MiB)** at Set 6 binding 19 + **262,144 x 4 B active tags (1 MiB)** at Set 6 binding 22 (**5 MiB total**), packing RGB9E5 radiance, spatial/LOD key, 9-bit quantized normal, and 4-slot `globallycoherent` linear probing.
   - Unique active hit cells from both Light Volume rays (`CmPrepareWrcIndirect`) and Tier 2 Final Gather misses (`q2WrcWarmupCells`, `CmPrepareWrcWarmupIndirect` -> `CmWrcWarmupShade`) are compacted (`WRC_MAX_ACTIVE_CELLS = 65,536`, Set 6 binding 24) with indirect dispatch arguments (Set 6 binding 25) so same-frame secondary bounces avoid single-frame cold misses via `DispatchIndirect`.
   - Automatically cleared when runtime `radianceCacheParams` (`cellSize` / `lodDistance`) change or on world-cache invalidation.

4. **Compute `RayQuery` Cascaded & Streaming Local Irradiance Volumes (`LightVolume.{h,cpp}`, `LightVolumeGpu.hlsli`, `LightVolumeShade.hlsli`, `CmLightVolumeTrace.comp.hlsl`, `CmLightVolumeShade.comp.hlsl`, `CmLightVolumeIntegrate.comp.hlsl`)**
   - 6 toroidal cascades (`16^3` each = 24,576 probes) + **32 active `10^3` streaming local volume slots** (`32,000` local probes; **`56,576 x 64 B` = 3.45 MiB** at Set 6 binding 18) selected dynamically per frame by distance/overlap from up to **`QR_LIGHT_VOLUME_MAX_LOCAL = 100` host-supplied or auto-generated (`qrGenerateLocalLightVolumes`) non-uniform AABB (`halfExtents`) volumes**.
   - Fast cold/teleport convergence (`0.008–0.35` / `1/(age+1)` EMA hysteresis) without bright-sky white flashes.
   - Updated via compute **`RayQuery` visibility tracing (`CmLightVolumeTrace`, sky-flag-only when overlapped on Async `#1a`)**, compact **16 B `ShLightVolumeHit` records** (`Set 6 binding 21`), compacted cache shading (`CmPrepareWrcIndirect` -> `CmLightVolumeShade`), and octahedral integration (`CmLightVolumeIntegrate`) into GPU atlases: `8x8` inner + `1 px` border (`10x10` tile stride, `256` probes/row) in **`RGB9E5`/`R32UI` color (`binding 27`)** and **`RG16F` directional visibility (`binding 28`)** with Chebyshev weighting.
   - Supports sky radiance sampling during volume shading and **targeted dirty-AABB invalidation** (`Set 6 binding 29`, `kDirtyLightTtlFrames = 8`: 2 frames of `forceCascade0` + 6 frames covering all 6 round-robin cascades) alongside ranged clearing when local volume assignments change.

5. **RGB 2-Band SH Final Gather & Same-Frame WRC Warmup (`RhiIdTech8GiPass.{h,cpp}`, `FinalGatherCommon.hlsli`, `CmFinalGather.comp.hlsl`, `CmGiDenoiseSeparable.comp.hlsl`, `CmGiUpscaleTemporal.comp.hlsl`, `IdTech8GiCompose.hlsli`)**
   - When `finalGatherEnabled != 0` (**SDK/Wave 3 default ON**), `CmFinalGather` traces diffuse hemisphere rays at **`(1/2)x(1/2)`** (`finalGatherQuality = 0`) or **`(1/4)x(1/4)`** (`finalGatherQuality = 1`) with **0 indirect shadow rays**.
   - Each bounce hit resolves radiance across three tiers (`fgResolveHitRadiance`):
     1. **Tier 1:** Screen-Space Cache (`PreFinal` previous-frame reprojection).
     2. **Tier 2:** World Radiance Cache (`RadianceCache`, plus same-frame `CmPrepareWrcWarmupIndirect` / `CmWrcWarmupShade` fill for missed cells).
     3. **Tier 3:** Octahedral/SH Irradiance Volumes (`LightVolume`, local-first then cascades).
   - Stores **RGB 2-Band SH (`3 x RGBA16F + RG16F` luminance moments)** denoised via a `< 4 KiB` FP16 `groupshared` separable spatial filter (`CmGiDenoiseSeparable`, weighted by depth, normal, and `hitDistance`) and temporally upscaled in `CmGiUpscaleTemporal` into packed **`R32_UINT` (`RGB9E5`)** indirect diffuse targets (`Q2GiDiffuseSh*`) consumed by `CmQ2Atrous` / `CmQ2Adapter`.
   - When `finalGatherEnabled == 0`, the renderer falls back cleanly to the path-traced indirect pass (`CmQ2Indirect.comp.hlsl`) + optional ReSTIR GI (`RestirGiReservoir.h`, `RestirGi.hlsli`, ping-pong bounce reservoirs on Sets 9/10) + ASVGF low-frequency path; legacy full-res GI/gradient targets stay lazily stubbed at `{ 1, 1 }` (`EnsureLegacyAllocated`) until needed.

6. **Standalone 3-Tier Indirect Specular (`RhiIdTech8Specular.{h,cpp}`, `CmBuildHiZDepth.comp.hlsl`, `CmIndirectSpecularSsrRt.comp.hlsl`, `CmIndirectSpecularTemporalUpscale.comp.hlsl`)**
   - Decoupled from diffuse Final Gather and probe IDs in the light grid:
     1. **Tier 1:** Screen-space **Hi-Z SSR (`CmBuildHiZDepth` + `CmIndirectSpecularSsrRt`)** with behind-glass negative-depth support.
     2. **Tier 2:** Fallback **`RayQuery` indirect specular trace (`CmIndirectSpecularSsrRt`)** gated by glossy roughness + `WRC` / `LightVolume` irradiance evaluation.
     3. **Tier 3:** Rough/fallback evaluation directly from **`LightVolume` octahedral atlas**.
   - `CmIndirectSpecularTemporalUpscale` reconstructs glossy reflections with dynamic/first-person isolation (`isDynamic` / `FIRST_PERSON`) and path-space firefly clamping.

7. **Relief POM Screen-Space Horizon SSDO & Per-Light Contact Shadows (`CmSsdoTrace.comp.hlsl`, `CmSsdoDenoiseTemporal.comp.hlsl`, `CmDirect.comp.hlsl`)**
   - When `ssdoEnabled != 0` (**SDK/Wave 3 default ON**), `CmSsdoTrace` + `CmSsdoDenoiseTemporal` march `Q2ViewDepth` + `Motion.w` (`pomRayDist`) to capture high-frequency **Relief POM** crevice occlusion, bent normals, and cone specular occlusion (`ssdoStrength` `[0, 2]`, `ssdoRadius` `0.45 m`), while attenuating baked `computeParallaxCavityAO` (`HitInfo.hlsli`) to prevent double-darkening.
   - `CmDirect` / `DirectRestirShading.hlsli::traceScreenContactShadow` adds short-range post-ReSTIR screen-space depth-marched contact shadows on the winning direct light.
   - Dynamic and first-person (`FIRST_PERSON`) surfaces remain strictly isolated across `CmSsdoTrace` and `CmSsdoDenoiseTemporal`.

8. **Merged Single-Pass Wronski Transparency & Light-Shaft Froxels (`TransparencyFroxelVolume.{h,cpp}`, `TransparencyFroxels.hlsli`, `CmLightShaftVolume.comp.hlsl`)**
   - Frustum-aligned Wronski exponential SH4 probe grid (Set 6 binding 20, **48 B per probe**, `>= 64 m` far floor), lazily allocated for the active tier (`48 B` stand-in when off):
     - `0` (Low): `64 x 36 x 32` (`3.38 MiB`)
     - `1` (Medium, default): `96 x 54 x 48` (`11.39 MiB`)
     - `2` (High): `128 x 72 x 64` (`27.00 MiB`)
   - Merged single-pass `CmLightShaftVolume.comp.hlsl` builds direct shafts + exponential SH4 ambient simultaneously (using `1x1x1` dummy 3D targets when light shafts are dry and conditional `Assign`/`Prefix` dispatch for GPU particles/fluids). Consumers (`GlassPaint.hlsli`, `ParticleProxies.hlsli`, `RsParticle.frag.hlsl`, `RsSmoke.frag.hlsl`) gate on `lightVolumeParams.x > 0.5`, renormalize valid corners, and blend with `transparencyFroxelBlend`.

## GPU Descriptor Layout, Multi-Window Async Compute & Streamlined Compose

- **Set 6 (`RhiRtDirectPass::lightLayout`)** includes id Tech 8 bindings:
  - `12..16, 23`: `Q2_LIGHT_GRID_{OFFSETS,IDS,HEADER,SOURCES,COUNTS,TAIL}` (`CmBuildLightGrid` dispatches `4x4x32` groups of `[numthreads(4,4,4)]` with `ShLightGridObb`)
  - `17`: `Q2_RESTIR_RESERVOIRS`
  - `18, 21, 26..29`: `Q2_LIGHT_VOLUME_{PROBES,HITS,LOCAL,OCTA_COLOR,OCTA_VIS,DIRTY_AABBS}`
  - `19, 22, 24, 25`: `Q2_RADIANCE_CACHE`, `Q2_RADIANCE_CACHE_ACTIVE`, `Q2_WRC_ACTIVE_CELLS`, `Q2_WRC_INDIRECT_ARGS`
  - `20`: `Q2_TRANSPARENCY_FROXELS`
- **Sets 9 & 10 (`RhiRtIndirectPass`)**: ReSTIR GI bounce reservoirs (UAV 0) and GI motion vectors (SRV 0).
- **Dedicated Async `RayStats` (`RayStats.{h,cpp}`)**: Separate async compute stat slots (`asyncBuffers`) are summed with graphics slots (`mapped`) in `GetRays` / `GetRaysPerCategory`, eliminating concurrent buffer races across queues.
- **Multi-Window Async Compute & Frame Ordering (`NvrhiFrameSkeleton`)**:
  1. `PrepareIdTech8LightSet`: idempotent per `frameId` (`RhiRtDirectPass::EnsureLightSet` — light copies, pending clears, dedicated graphics/async `RayStats` binding).
  2. When `asyncComputeEnabled != 0` (**default ON**) and `RhiFrameContext::HasAsyncCompute()` is true:
     - **Async Window `#1a`:** `CmBuildLightGrid` + sky-flag-only `CmLightVolumeTrace` + `CmPrepareWrcIndirect` overlap `Clouds+Sky` on Graphics before `TLAS`/`BL` build.
     - **Async Window `#1b`:** `CmLightVolumeShade` + `CmLightVolumeIntegrate` overlap `RhiRtPrimaryPass` on Graphics before `Decals`.
     - **Unified Froxels:** `CmLightShaftVolume` executes on Graphics after `Decals` / `FinishIdTech8Prepass` (updating GPU particles/fluids) and before `RhiRtReflRefrPass`.
     - **Async Window `#2`:** `DispatchSsdo` (`CmSsdoTrace` + `CmSsdoDenoiseTemporal`) overlaps `RhiRtDirectPass` ReSTIR on Graphics before indirect GI/specular composition.
  3. `RhiIdTech8GiPass` runs Final Gather (`+ WRC Warmup` -> `DenoiseSeparable` -> `GiUpscaleTemporal`), `RhiIdTech8Specular` runs `Hi-Z Depth -> SSR/RT -> TemporalUpscale`, and **Streamlined Compose** replaces `CmQ2Gradient*` + `CmQ2AtrousLF` with `5x5` CLT motion antilag + **4-pass `CmQ2Atrous`** (`RGBA16F` / `PACKED_E5`, `R11G11B10F` removed), followed by `CaptureScreenRadiance` and `qrGetIdTech8GpuTimings` (`17` Slide 32 sub-pass GPU timings + framebuffer VRAM tracker).
- **Lazy Volumetric Targets & Cache Invalidation Policy**: `RhiLightShaftVolumePass` allocates its full 3D targets lazily when wet, legacy `1x1` GI/gradient targets stay stubbed until legacy mode activates, `Screen` vs `World` invalidation paths are decoupled (`screenCaptureCount` resets alongside `InvalidateFgSets()` on clears/quality switches), and teleport jumps `>128 m` invalidate world caches cleanly.

## C ABI Defaults & Metric Boundary

All id Tech 8 configuration fields live at the end of `QrDrawFrameIlluminationParams` in [qray.h](../Include/qray/qray.h) behind `QrBool32 idTech8Configured`:

- Zero-initialized `QrDrawFrameIlluminationParams` (`idTech8Configured == QR_FALSE`) or `pIlluminationParams == nullptr` selects **Wave 3 SDK defaults ON**: `lightGridEnabled = 1`, `lightVolumeEnabled = 1` (`weight = 0.25f`, `rays = 16`), `radianceCacheEnabled = 1` (`0.25 m` cell / `25.6 m` LOD / `30` frames), `radianceCacheSplitEnabled = 1`, `transparencyFroxelEnabled = 1` (`quality = 1`, `blend = 1.0f`), `finalGatherEnabled = 1` (`quality = 0`), `ssdoEnabled = 1` (`strength = 1.0f`, `radius = 0.45 m`), `asyncComputeEnabled = 1`, and `restirGiEnabled = 0`.
- Setting `idTech8Configured = QR_TRUE` lets hosts or deterministic GPU tests override any subset explicitly.
- Metric conversion for `radianceCacheCellSize`, `radianceCacheLodDistance`, `ssdoRadius`, and `lightVolumeLocal` (both scalar `bounds` and non-uniform `halfExtents`) runs at the single host boundary in `SpatialFrame.cpp` (and `EditorSpatial.cpp` for `quakerayeditor`).
