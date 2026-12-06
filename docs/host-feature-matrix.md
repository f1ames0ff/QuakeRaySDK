# Host feature matrix

This index connects a host-visible feature to the public SDK interface. Quake
cvar names are examples of one adapter's configuration; they are not exported
by the SDK.

| Feature | Public interface | Quake-host controls / notes |
|---|---|---|
| Initialization | `qrCreateInstance` or `qray::qrCreateInstanceWithGpuRequirements`, `qrSetSpatialConvention`, `qrStartFrame` | Host owns the window and supplies spatial convention; the SDK owns device lifetime. |
| Geometry | `qrUploadGeometry`, `qrUploadRasterizedGeometry`, `qrUploadParticles` | Current raster/dynamic uploads are frame-scoped. |
| Static scene | `qrBeginStaticGeometries`, `qrSubmitStaticGeometries` | Map lifetime until invalidation. |
| Sky | `QrDrawFrameSkyParams.skyType` | `rt_physical_sky`, `r_fastsky`; see [sky-and-atmosphere.md](sky-and-atmosphere.md). |
| Clouds | Procedural cloud block | `rt_sky_clouds*`; values are packed into `skyCubemapRotationTransform`. |
| Sun disc | `QrDrawFrameSkyParams.sunDisc*` | `rt_sky_sun_color`, `rt_sky_sun_disc`, `rt_sky_sun_size`; see [sun-and-god-rays.md](sun-and-god-rays.md). |
| Sun lighting | `qrUploadDirectionalLight` | `rt_physical_sun`, `rt_sky_sun`, pitch/yaw; one directional light max. |
| God rays | `QrDrawFrameSkyParams.godRays*` | `rt_sky_godrays*`; needs a directional light or raster-sky bright point. `godRaysQuality` (`0..4`) actively maps to `sunStepScale` (`{2.0, 1.5, 1.0, 0.75, 0.5}`). |
| Spherical/spot lights | `qrUploadSphericalLight`, `qrUploadSpotLight` | `RT_UploadAllDlights`, custom lights; per-frame upload. |
| Polygonal/textured area lights | `qrUploadPolygonalLight`, `qrUploadTexturedAreaLight(s)` | Geometry and material are host-supplied. |
| DTAL | `qrUploadDtalGroups` | Group/member arrays, per-frame; see [lights-and-sampling.md](lights-and-sampling.md). |
| Cluster light lists | `qrUploadWorldLights`, `qrUploadClusterLightSources`, sliced API | Topology and PVS belong to host; IDs are not meters. |
| Cascaded light grid | `lightGridEnabled`, `qrSetLightGridReachOverrides` (`rt_light_grid`) | Host-independent GPU 8-cascade grid (`CmBuildLightGrid`, `ShLightGridObb` 15-axis SAT culling); optional BSP reach & overrides. |
| NEE | `neeLightSamples` | `rt_nee_samples`, clamped to `1..2`. |
| ReSTIR | `restirEnabled`, `restirCandidates` | `rt_restir`, `rt_restir_candidates`; grid/global RIS with `prevToCur` remap. |
| 0-shading Final Gather & Specular | `finalGatherEnabled`, `finalGatherQuality`, `giBounceRays` | `rt_final_gather*`; 3-tier `(1/2)x(1/2)` or `(1/4)x(1/4)` RGB 2-band SH + same-frame WRC warmup + `hitDistance` FP16 denoiser + standalone 3-tier `RhiIdTech8Specular` (`Hi-Z SSR -> RayQuery -> LightVolume`). |
| ReSTIR GI | `restirGiEnabled` | `rt_restir_gi`; temporal/spatial bounce reuse on sets 9/10 with ASVGF when `finalGatherEnabled == 0`. |
| Irradiance volumes | `lightVolumeEnabled`, `lightVolumeWeight`, `lightVolumeRays`, `lightVolumeLocal*`, `qrGenerateLocalLightVolumes` | `rt_light_volume*`; compute `RayQuery` 6 cascades + 32 active streaming `10^3` local slots (from up to `100` `halfExtents` volumes) + octahedral atlas + `kDirtyLightTtlFrames = 8` invalidation. |
| World radiance cache | `radianceCacheEnabled`, `radianceCacheCellSize`, `radianceCacheLodDistance`, `radianceCacheAge`, `radianceCacheSplitEnabled` | `rt_radiance_cache*`; 262k-entry 16 B GPU hash cache + compacted `DispatchIndirect` split & same-frame warmup shade. |
| Transparency & light-shaft froxels | `transparencyFroxelEnabled`, `transparencyFroxelQuality`, `transparencyFroxelBlend` | `rt_transparency_froxel*`; merged single-pass Wronski exponential SH4 `CmLightShaftVolume` (`64x36x32` / `96x54x48` / `128x72x64`, `>= 64 m` far floor) for glass, volumetric fog, and GPU/raster particles. |
| Micro-occlusion (SSDO) & Contact Shadows | `ssdoEnabled`, `ssdoStrength`, `ssdoRadius` | `rt_ssdo*`; Relief POM (`Q2ViewDepth` + `Motion.w`) horizon AO, attenuated baked cavity AO, cone specular occlusion, and post-ReSTIR contact shadows. |
| Async Compute | `asyncComputeEnabled` | `rt_async_compute`; multi-window overlap `#1a` (LightGrid + sky-flag LightVolumeTrace + PrepareWrc), `#1b` (LightVolume Shade+Integrate), and `#2` (SSDO) with dedicated async `RayStats`. |
| Denoiser | `denoiserEnabled` | `rt_denoiser`; no public history-reset function. |
| Sun in GI | `sunBounceRange`, `sunBounceScale` | `rt_sky_sun_bounce_range/scale`; range is meters. |
| Reflection/refraction | `QrDrawFrameReflectRefractParams` | `rt_reflrefr_depth`, IOR, water/acid, glass flags. |
| Fog | `QrDrawFrameLevelFogParams`, `qrSetFogVolumes` | Level fog in inverse meters; local volumes in meters. |
| Volumetric fog | `QrDrawFrameVolumetricParams` | `rt_volume_*`; distinct from clouds. Only `volumetricFar` is active (controls volumetric / light-shaft far range via `ResolveVolumetricCameraFar`); remaining fields are bypassed while `coreQ2RTX = 1u` in `CmPrepareFinal.comp.hlsl`. |
| Raster order | Upload order inside emitted categories | Transparent ordering is host-owned; see [api.md](api.md#rasterized-scene-overlays-particles-decals-and-portals). |
| Screen effects | `QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SWAPCHAIN`, post-effect blocks | Host builds UI/HUD geometry; painter order is preserved. |
| Particles/smoke | `qrUploadParticles`, raster geometry | `r_particles_points`; alpha, ordering and emitter lights are host choices. |
| GPU physics particles & vector fields | `qrSpawnParticleBurst`, `qrUploadParticleEmitters`, `qrResetGpuParticles`, `qrCreateVectorField`, `qrDestroyVectorField`, `qrSetVectorFieldVolumes` | Persistent GPU simulation with `RayQuery` world collision (`SPARK`, `BILLBOARD`, `RETRO_SQUARE`, `DEBRIS_3D`, `LIQUID`) and up to 16 3D vector field volumes (`.fga` LUT or procedural). |
| Decals | `qrUploadDecal` | Frame-scoped upload; material owns alpha. |
| Resolution/upscaler | `QrDrawFrameRenderResolutionParams` | Query availability with `qrIsRenderUpscaleTechniqueAvailable`. |
| Tone mapping/bloom/post | Corresponding `QrDrawFrame*Params` blocks | All are per-frame pointers or embedded values (`QrPostEffectCRT` / `pCRT` removed in `1.08.0000`). |
| Lens flare | `QrPostEffectsLensFlareParams` (`pLensFlare`) | Spherical cinema-optics rim arc, coated ghosts, veiling glare (`rt_lens_flare*`). |
| Distortion & reactive mask | `qrUploadDistortions`, `QrDistortionPrimitive`, `QrPostEffectsDistortionParams` (`pDistortion`) | Per-frame heat haze / shockwave / vortex emitters (`QR_MAX_DISTORTION_PRIMITIVES = 64`) and waves; reactive mask feeds FSR 3.1 and Q2 TAAU (`rt_distortion*`). |
| Color grading | `QrPostEffectsColorGradingParams` (`pColorGrading`) | Temperature, tint, contrast/pivot, saturation, vibrance, lift/gamma/gain (`rt_color_grading`, `rt_grade_*`). |
| Motion blur | `QrPostEffectsMotionBlurParams` (`pMotionBlur`) | Per-object and optional camera velocity blur, max radius, first-person weapon toggle (`rt_motionblur*`). |
| Diagnostics | `qrGetFrameStats`, `qrGetFrameStatsEx`, `qrGetIdTech8GpuTimings`, `qrGetClusterLightStats`, debug flags | Values are measurements; they are not quality/feature switches. |

## Lifecycle

```text
qrCreateInstance
  -> qrSetSpatialConvention
  -> persistent materials/cubemaps/static scene
  -> per frame: qrStartFrame
       dynamic geometry, raster data, lights, particles, decals, distortions
       fill QrDrawFrameInfo and pointer blocks
       qrDrawFrame
```

Static resources live until replacement or teardown. Dynamic geometry, raster
data, particles, decals, distortions, ordinary lights and frame parameter blocks
are frame-scoped. Materials, cubemaps and fog volumes are persistent handles.

## Contract boundaries

- Cvars are Quake configuration, not public renderer API.
- `rt_enable_pvs=0` is a locked Quake host policy; it is not an SDK capability.
- `r_tasks` is retired; the engine render frame is task-based.
- `QrDrawFrameIlluminationParams::maxBounceShadows` and
  `QrInstanceCreateInfo::godRaysQuality` are currently present but not consumed
  by the active RHI paths; per-frame `QrDrawFrameSkyParams::godRaysQuality`
  (`0..4`) IS actively wired to `sunStepScale` (`{2.0, 1.5, 1.0, 0.75, 0.5}`).
- In `QrDrawFrameVolumetricParams`, only `volumetricFar` is active under
  `coreQ2RTX = 1u` (`VulkanDevice.cpp`); `enable`, `useSimpleDepthBased`,
  `ambientColor`, `scaterring`, `sourceColor`, `sourceDirection`, and
  `sourceAssymetry` are bypassed in `CmPrepareFinal.comp.hlsl`.
- There is no public general-purpose temporal-history reset.
- The SDK is source-level; there is no promised binary plugin ABI.
- Binary host-specific formats and asset decoders stay in the adapter.

For complete function and lifetime rules, use [api.md](api.md),
[embedding.md](embedding.md), and [host-contract.md](host-contract.md).
