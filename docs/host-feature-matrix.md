# Host feature matrix

> **Audit & Completeness Contracts:** For full per-feature host obligations, non-stub field requirements, output drains, and agent audit checklists, see the [SDK Feature Directory](agent-integration-guide.md#sdk-feature-directory--host-implementation-checklists) under [features/](features/core-rendering-and-world.md).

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
| Cluster sky visibility | `qrUploadClusterSkyVisibility` | Optional per-cluster sky-visibility bitset (`<= 8191` clusters; omitted/clusterless defaults all sky-visible). |
| Cascaded light grid | `lightGridEnabled`, `qrSetLightGridReachOverrides` (`rt_light_grid`) | Host-independent GPU 8-cascade grid (`CmBuildLightGrid`, `ShLightGridObb` 15-axis SAT culling); optional BSP reach & overrides. |
| NEE | `neeLightSamples` | `rt_nee_samples`, clamped to `1..2`. |
| ReSTIR & Adaptive ReSTIR | `restirEnabled`, `restirCandidates`, `restirAdaptive` | `rt_restir`, `rt_restir_candidates`, `rt_restir_adaptive`; grid/global RIS with `prevToCur` remap and multi-sample NEE in sparse LightGrid cells (`<= 4` lights, no tail). |
| 0-shading Final Gather & Specular | `finalGatherEnabled`, `finalGatherQuality`, `giBounceRays` | `rt_final_gather*`; 3-tier `(1/2)x(1/2)` or `(1/4)x(1/4)` RGB 2-band SH + same-frame WRC warmup + `hitDistance` FP16 denoiser + standalone 3-tier `RhiIdTech8Specular` (`Hi-Z SSR -> RayQuery -> LightVolume`). |
| ReSTIR GI | `restirGiEnabled` | `rt_restir_gi`; temporal/spatial bounce reuse on sets 9/10 with ASVGF when `finalGatherEnabled == 0`. |
| Irradiance volumes | `lightVolumeEnabled`, `lightVolumeWeight`, `lightVolumeRays`, `lightVolumeLocal*`, `qrGenerateLocalLightVolumes` | `rt_light_volume*`; compute `RayQuery` 6 cascades + 32 active streaming `10^3` local slots (from up to `100` `halfExtents` volumes) + octahedral atlas + `kDirtyLightTtlFrames = 8` invalidation. |
| World radiance cache | `radianceCacheEnabled`, `radianceCacheCellSize`, `radianceCacheLodDistance`, `radianceCacheAge`, `radianceCacheSplitEnabled` | `rt_radiance_cache*`; 262k-entry 16 B GPU hash cache + compacted `DispatchIndirect` split & same-frame warmup shade. |
| Transparency & light-shaft froxels | `transparencyFroxelEnabled`, `transparencyFroxelQuality`, `transparencyFroxelBlend` | `rt_transparency_froxel*`; merged single-pass Wronski exponential SH4 `CmLightShaftVolume` (`64x36x32` / `96x54x48` / `128x72x64`, `>= 64 m` far floor) for glass, volumetric fog, and GPU/raster particles. |
| Micro-occlusion (SSDO) & Contact Shadows | `ssdoEnabled`, `ssdoStrength`, `ssdoRadius` | `rt_ssdo*`; Relief POM (`Q2ViewDepth` + `Motion.w`) horizon AO, attenuated baked cavity AO, cone specular occlusion, and post-ReSTIR contact shadows. |
| Async Compute | `asyncComputeEnabled` | `rt_async_compute`; multi-window overlap `#1a` (LightGrid + sky-flag LightVolumeTrace + PrepareWrc), `#1b` (LightVolume Shade+Integrate), and `#2` (SSDO) with dedicated async `RayStats`. |
| Denoiser | `denoiserEnabled` | `rt_denoiser`; no public history-reset function. |
| Sun in GI | `sunBounceRange`, `sunBounceScale` | `rt_sky_sun_bounce_range/scale`; range is meters. |
| Reflection/refraction | `QrDrawFrameReflectRefractParams`, `QrWaterMaterialParams` (`QR_GEOMETRY_UPLOAD_WATER_PARAMS_BIT`), `QR_GEOMETRY_UPLOAD_SUBSURFACE_BIT` | `rt_reflrefr_depth`, IOR, water/acid, glass flags, per-material water/waterfall optics, and SSS. |
| Water & acid caustics | `QrDrawFrameReflectRefractParams.caustics*` (`causticsConfigured`, `causticsEnabled`, `causticsMaxDistance`) | Hybrid underwater refracted & above-water reflected caustics (`rt_water_caustics*`); active by default unless `causticsConfigured = QR_TRUE` zeroes them. |
| Fog | `QrDrawFrameLevelFogParams`, `qrSetFogVolumes` | Level fog in inverse meters; local volumes in meters. |
| Volumetric fog | `QrDrawFrameVolumetricParams` | `rt_volume_*`; distinct from clouds. Only `volumetricFar` is active (controls volumetric / light-shaft far range via `ResolveVolumetricCameraFar`); remaining fields are bypassed while `coreQ2RTX = 1u` in `CmPrepareFinal.comp.hlsl`. |
| Raster order | Upload order inside emitted categories | Transparent ordering is host-owned; see [api.md](api.md#rasterized-scene-overlays-particles-decals-and-portals). |
| Screen effects | `QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SWAPCHAIN`, post-effect blocks | Host builds UI/HUD geometry; painter order is preserved. |
| Particles/smoke | `qrUploadParticles`, `qrSetSmokeRenderMode`, `qrSetSmokeWindDirection`, raster geometry | `r_particles_points`, `rt_volumetric_smoke`; alpha, ordering, `smokeLook`, and emitter lights are host choices. |
| GPU physics particles & vector fields | `qrSpawnParticleBurst`, `qrUploadParticleEmitters`, `qrResetGpuParticles`, `qrCreateVectorField`, `qrDestroyVectorField`, `qrSetVectorFieldVolumes`, `qrSetMediumVolumes` | Persistent GPU simulation with `RayQuery` world collision (`SPARK`, `BILLBOARD`, `RETRO_SQUARE`, `DEBRIS_3D`, `LIQUID`, `NAIL_3D`, `GLOW_ORB`), up to 16 3D vector fields, and 256 medium volumes. |
| Authored level effects | `qray::fx::Runtime` (`Include/qray/level_effects.h`, `sprite_effects.h`) | Sprite replacement presets, heat boxes/cylinders, and merged smoke/GPU emitter lifetimes via `<level>: effects:`. |
| Decals | `qrUploadDecal` (`QR_DECAL_UPLOAD_DYNAMIC_ONLY_BIT`), clipped raster decals | G-buffer decals (`stainObjectId` / `RECEIVE_DECALS_BIT`) and clipped world decals submitted before explosions/smoke. |
| Surface stains | `qrStampSurfaceStain`, `qrClearSurfaceStains`, `qrGetSurfaceStainStats`, `surfaceStainWetReflections` | Persistent blood/acid/water/lava/scorch tiles (1024 sparse `64x64` tiles) with wetness decay. |
| Liquid splashes & waves | `qrSpawnLiquidSplash`, `qrBuildLiquidSplashBursts`, `qrAddLiquidWaveImpulse` (`RING_BIT`, `WAKE_BIT`) | Event-driven splashes and 128-tile wave ripples across `WATER` / `SLIME` / `LAVA`. |
| `ScreenLiquids` & underwater | `QrPostEffectsScreenLiquidsParams`, `qrAddScreenLiquidSplash`, `qrTriggerScreenLiquidEmerge`, `qrResetScreenLiquids`, `qrConsumeGpuParticleScreenHits`, `QrPostEffectsUnderwaterParams` | Managed water/acid emerge droplets, combat/GPU-particle screen drops, and submerged murk/blur. |
| Resolution/upscaler & Frame Gen | `QrDrawFrameRenderResolutionParams`, `qrIsRenderUpscaleTechniqueAvailable`, `qrSetFrameGeneration`, `qrIsFrameGenerationAvailable`, `qrGetFrameGenerationStatus` | Dynamic runtime queries on both Windows & Linux (FSR 3 / FSR 4 / DLSS); strict VSync under Frame Generation. |
| HDR display & async readback | `qrSetHdrDisplay`, `qrGetHdrDisplayStatus`, `qrGetFrameReadbackRequirements`, `qrRequestFrameReadback`, `qrGetFrameReadbackStatus` | HDR swapchain telemetry and non-blocking frame-pumped screenshot readback. |
| Tone mapping/bloom/post | Corresponding `QrDrawFrame*Params` blocks, `Include/qray/effects_policy.h` (`qrGetDefaultEffectsSettings`) | All are per-frame pointers or embedded values (`QrPostEffectCRT` / `pCRT` removed in `1.08.0000`; `QrPostEffectsLensFlareParams` / `pLensFlare` and `composeFlareMs` removed in `1.12.0000`). |
| Distortion & reactive mask | `qrUploadDistortions`, `QrDistortionPrimitive`, `QrPostEffectsDistortionParams` (`pDistortion`) | Per-frame heat haze / shockwave / vortex emitters (`QR_MAX_DISTORTION_PRIMITIVES = 64`) and waves; reactive mask feeds FSR 3.1 and Q2 TAAU (`rt_distortion*`). |
| Color grading | `QrPostEffectsColorGradingParams` (`pColorGrading`) | Temperature, tint, contrast/pivot, saturation, vibrance, lift/gamma/gain (`rt_color_grading`, `rt_grade_*`). |
| Motion blur | `QrPostEffectsMotionBlurParams` (`pMotionBlur`) | Per-object and optional camera velocity blur, max radius, first-person weapon toggle (`rt_motionblur*`). |
| Spatial audio (`qray::audio`) | `Include/qray/audio_{device,acoustics,efx}.h`: `qrAudioConfigureLocalHrtfPath`, `qrAudioBuildContextAttrs`, `qrAudioSelectBestResampler`, `qrAudioGetProbeRayDir`, `qrAudioCombineRoomHits`, `qrAudioEfx*` | Neutral 128-tap HRTF (`quakeray-neutral.mhr`), 13-ray Z-up room probe, listener underwater EFX, bidirectional occlusion & `across_water`; see [features/spatial-audio.md](features/spatial-audio.md). |
| Rigging & dismemberment (`qray::dismember`) | `Include/qray/{rig,rig_baker,dismember_preset,mesh_cut}.h`: `QR_Rig_BuildFromMD5`, `QR_Rig_Deserialize`, `QR_RigBaker_Bake`, `QR_DismemberPresets_*`, `QR_MeshCut_*` | MD5 skeletal or `.qrig` SSDR rigs, bounded-plane YAML presets (`qray.dismember.yaml`), and capped mesh slicing; see [features/physics-and-dismemberment.md](features/physics-and-dismemberment.md). |
| Jolt physics & debug colliders (`qray::physics`) | `Include/qray/physics.h`: `QR_PhysicsCore_InitEx`, `SetWorldMesh`, `SyncKinematicBrushes`, `SpawnRagdoll`, `SpawnDismemberedChunks`, `ApplyHitRay`, `ApplyExplosion*`, `Pop*`, `CollectDebugColliders` | Up to 64 ragdolls & 96 chunks, live-pose + velocity inertia, liquid/glass filtering, progressive corpse slicing, wall-pinning, liquids, and wireframe colliders; see [features/physics-and-dismemberment.md](features/physics-and-dismemberment.md). |
| Shared editor runtime (`EditorSceneRuntime`) | `editor/EditorSceneRuntime.h`, `Scene.h`, `Assets.h`, `EditorOverlayPipeline.h` | Single shared static BSP/material/DTAL/surface/overlay/YAML pipeline + VFS bridge & `Play Level`; see [features/editor-runtime-and-adapter.md](features/editor-runtime-and-adapter.md). |
| Profiler & shared overlay (`qray::profiler`) | `Include/qray/{profiler,profiler_overlay}.h`: `qrProfilerInit`, `FrameBegin`/`End`, `Begin`/`End`/`Sample`/`SetGauge`, `SubmitAsync`/`RecordAsync`, `TryPublish`, `CaptureSnapshot`, `OverlayUpdate`/`OverlayDraw`, `RecordStart`/`Sample`/`Stop`, `FormatStatsCsv*`/`BenchCsv*` | Shared budgets (`12.5/16.67 ms`, `2.5/5.0 ms`), 6-tab ImGui overlay (`qray::profiler_overlay`), and canonical CSV schema; see [features/diagnostics-and-profiling.md](features/diagnostics-and-profiling.md). |
| Diagnostics | `qrGetFrameStats`, `qrGetFrameStatsEx`, `qrGetIdTech8GpuTimings`, `qrGetLightGridStats`, `qrGetComposePostGpuTimings`, debug flags | Values are measurements; they are not quality/feature switches. |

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
