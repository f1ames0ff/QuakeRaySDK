# Host Feature Matrix & Master Audit Scorecard

> **Normative Per-Feature Checklists:** Every row below maps directly to one of the **12 Host Implementation Checklists** under [`docs/features/`](features/build-packaging-and-assets.md) and the execution protocol in [agent-integration-guide.md](agent-integration-guide.md).

Use this file in two ways:
1. **Quick Feature -> SDK Header Lookup** (Section 1).
2. **Master Host Audit Scorecard** (Section 2) when auditing or signing off a host engine port across all 12 SDK areas (`126` total check IDs).

---

## 1. Subsystem -> Public Interface Index

| # | Checklist | ID Range | Primary Headers & Build Files | Key Public Entry Points |
|---|---|---|---|---|
| 1 | [features/build-packaging-and-assets.md](features/build-packaging-and-assets.md) | `BLD-01`..`BLD-08` | `CMakeLists.txt`, `editor/CMakeLists.txt`, `cmake/nvrhi-max-binding-layouts.patch` | `QR_BUILD_AUDIO`, `QR_BUILD_DISMEMBER`, `QR_BUILD_PHYSICS`, `QR_BUILD_EDITOR`, `QR_STATIC`, `QR_USE_SURFACE_WIN32` / `QR_USE_SURFACE_XLIB`, runtime `.spv`/BlueNoise/WaterNormal/font/HRTF/FFX/`quakeray_ai_worker` staging |
| 2 | [features/core-rendering-and-world.md](features/core-rendering-and-world.md) | `CORE-01`..`CORE-12` | `Include/qray/qray.h`, `Include/qray/host_contract.h`, `Include/qray/gpu_context.h` | `qrCreateInstance`, `qray::qrCreateInstanceWithGpuRequirements`, `qray::qrGetGpuContext`, `qray::qrSetGpuFrameHooks`, `qrSetSpatialConvention`, `qrStartFrame`, `qrIsSuspended`, `qrBeginStaticGeometries`, `qrUploadGeometry`, `qrSubmitStaticGeometries`, `qrUpdateGeometryTransform`, `qrUpdateGeometryTexCoords`, `qrUploadRasterizedGeometry`, `qrUploadPortal`, `qrUploadLanePush`/`qrUploadLanePop`, `qrDrawFrame`, `qrDestroyInstance` |
| 3 | [features/materials-and-optics.md](features/materials-and-optics.md) | `MAT-01`..`MAT-11` | `Include/qray/qray.h`, `editor/EditorMaterial.h`, `editor/EditorOverlayPipeline.h` | `qrCreateMaterial`, `qrCreateAnimatedMaterial`, `qrChangeAnimatedMaterialFrame`, `qrCanUpdateMaterialContents`, `qrUpdateMaterialContents`, `qrReplaceMaterialContents`, `qrUpdateGeometryMaterial`, `qrUpdateGeometryMaterials`, `qrDestroyMaterial`, `QrGeometryMaterialUpdateInfo`, `QrWaterMaterialParams`, `QrDrawFrameReflectRefractParams`, `QrDrawFrameTexturesParams`, `EditorOverlayBlendMode` |
| 4 | [features/lighting-and-gi.md](features/lighting-and-gi.md) | `LGT-01`..`LGT-14` | `Include/qray/qray.h`, `editor/EditorDtalPipeline.h` | `QrDrawFrameIlluminationParams`, `qrUploadDirectionalLight`, `qrUploadSphericalLight`, `qrUploadSpotLight`, `qrUploadPolygonalLight`, `qrUploadTexturedAreaLight`, `qrUploadTexturedAreaLights`, `qrUploadDtalGroups`, `qrSetLightGridReachOverrides`, `qrGenerateLocalLightVolumes`, `qrUploadClusterSkyVisibility`, `qrBeginDeferredLightUploads`/`qrEndDeferredLightUploads`/`qrFlushDeferredLightUploads` |
| 5 | [features/sky-fog-and-atmosphere.md](features/sky-fog-and-atmosphere.md) | `SKY-01`..`SKY-08` | `Include/qray/qray.h` | `QR_GEOMETRY_VISIBILITY_TYPE_SKY`, `QrDrawFrameSkyParams`, `QrSkyPlanet`, `qrCreateCubemap`, `qrDestroyCubemap`, `QrDrawFrameLevelFogParams`, `qrSetFogVolumes`, `QrDrawFrameVolumetricParams` |
| 6 | [features/particles-fx-and-decals.md](features/particles-fx-and-decals.md) | `FX-01`..`FX-10` | `Include/qray/qray.h`, `Include/qray/level_effects.h`, `Include/qray/sprite_effects.h` | `qrUploadDecal`, `qrUploadParticles`, `qrSetParticleProxyGate`, `qrSetSmokeRenderMode`, `qrSetSmokeWindDirection`, `qrSpawnParticleBurst`, `qrUploadParticleEmitters`, `qrResetGpuParticles`, `qrCreateVectorField`, `qrSetVectorFieldVolumes`, `qrSetMediumVolumes`, `qray::fx::ParseLevelEffectsYaml`, `qray::fx::Runtime` (`SubmitSmoke`, `CollectGpu`, `TakeBursts`) |
| 7 | [features/liquids-stains-and-postfx.md](features/liquids-stains-and-postfx.md) | `LIQ-01`..`LIQ-10` | `Include/qray/qray.h`, `Include/qray/effects_policy.h` | `qrStampSurfaceStain`, `qrClearSurfaceStains`, `qrSpawnLiquidSplash`, `qrBuildLiquidSplashBursts`, `qrAddLiquidWaveImpulse`, `qrAddScreenLiquidSplash`, `qrTriggerScreenLiquidEmerge`, `qrResetScreenLiquids`, `qrConsumeGpuParticleScreenHits`, `qrUploadDistortions`, `qrGetDefaultEffectsSettings`, `qrIsLegacyExposureMeteringTuple`, `qrGetTonemapMenu*`, `qrStepTonemapMenuValue`, `qrGetEffectsSlider*`, `QrDrawFramePostEffectsParams` |
| 8 | [features/upscaling-hdr-and-readback.md](features/upscaling-hdr-and-readback.md) | `UPS-01`..`UPS-06` | `Include/qray/qray.h`, `Include/qray/effects_policy.h` | `QrDrawFrameRenderResolutionParams`, `qrIsRenderUpscaleTechniqueAvailable`, `qrSetFrameGeneration`, `qrIsFrameGenerationAvailable`, `qrGetFrameGenerationStatus`, `qrSetHdrDisplay`, `qrGetHdrDisplayStatus`, `qrGetHdrDisplayMenuLabel`, `qrToggleHdrDisplayMenuMode`, `qrGetFrameReadbackRequirements`, `qrRequestFrameReadback`, `qrGetFrameReadbackStatus` |
| 9 | [features/spatial-audio.md](features/spatial-audio.md) | `AUD-01`..`AUD-10` | `Include/qray/audio_device.h`, `Include/qray/audio_acoustics.h`, `Include/qray/audio_efx.h` | `qrAudioConfigureLocalHrtfPath`, `qrAudioBuildContextAttrs`, `qrAudioSelectBestResampler`, `qrAudioGetProbeRayDir`, `qrAudioGetProbeSkyWeight`, `qrAudioCombineRoomHits`, `qrAudioDistanceAttenuation`, `qrAudioClassAttenuationScale`, `qrAudioClassGainBoost`, `qrAudioClassReverbWeight`, `qrAudioEfxInit`, `qrAudioEfxUpdateRoom`, `qrAudioEfxComputeSourceGain`, `qrAudioEfxApplySource`, `qrAudioEfxShutdown` |
| 10 | [features/physics-and-dismemberment.md](features/physics-and-dismemberment.md) | `PHYS-00`..`PHYS-15` | `Include/qray/physics.h`, `Include/qray/rig.h`, `Include/qray/rig_baker.h`, `Include/qray/dismember_preset.h`, `Include/qray/mesh_cut.h` | `QR_RigBaker_Bake`, `QR_Rig_BuildFromMD5`, `QR_Rig_Deserialize`, `QR_DismemberPresets_Init`/`LoadYamlBuffer`/`Find`, `QR_PhysicsCore_InitEx`, `QR_PhysicsCore_SetWorldMesh`, `QR_PhysicsCore_SyncKinematicBrushes`, `QR_PhysicsCore_SpawnRagdoll`, `QR_PhysicsCore_SpawnDismemberedChunks`, `QR_PhysicsCore_Step`, `QR_PhysicsCore_ApplyHitRay`, `QR_PhysicsCore_ApplyExplosionEx`, `QR_PhysicsCore_PopCrushedRagdoll`, `QR_PhysicsCore_PopWallPinEvent`, `QR_PhysicsCore_PopChunkImpact`, `QR_PhysicsCore_SerializeState`, `QR_PhysicsCore_FreeSnapshot`, `QR_PhysicsCore_DeserializeState`, `QR_PhysicsCore_CreateRigidBody`, `QR_PhysicsCore_StepFixed` |
| 11 | [features/editor-runtime-and-adapter.md](features/editor-runtime-and-adapter.md) | `ED-01`..`ED-11` | `editor/EditorSceneRuntime.h`, `editor/Scene.h`, `editor/Assets.h`, `editor/EditorSession.h` | `RegisterEditorFormatAdapter`, `EditorFormatAdapter` (`extraMapExtensions`, `populateMaterialDefaults`, `buildPlayLevelCommand`, etc.), `EditorAssetSource::SetVfsCallbacks`, `EditorSceneRuntime` (`LoadBspSceneMemory`, `ApplyMaterialsDocuments`, `CreateTextureMaterials`, `UploadStaticGeometry`, `ReleaseGpuResources`, `RecreatePoolAndSkyMaterials`, `ResolveDynamicMaterial`), `EditorDrawFrame` |
| 12 | [features/diagnostics-and-profiling.md](features/diagnostics-and-profiling.md) | `PROF-01`..`PROF-10` | `Include/qray/profiler.h`, `Include/qray/profiler_overlay.h` | `qrProfilerInit`, `qrProfilerRegisterScope`, `qrProfilerRegisterCounter`, `qrProfilerFrameBegin`, `qrProfilerFrameCaptured`, `qrProfilerBegin`, `qrProfilerEnd`, `qrProfilerRecordRenderer`, `qrProfilerSubmitAsync`, `qrProfilerRecordAsync`, `qrProfilerFrameEnd`, `qrProfilerTryPublish`, `qrProfilerOverlayUpdate`, `qrProfilerOverlayDraw`, `qrProfilerRecordStart`/`Sample`/`Stop`, `qrProfilerBenchBegin`/`End` |

---

## 2. Master Host Audit Scorecard Template

Copy this table when auditing a host repository and link each area to its filled per-ID table from `docs/features/*.md`:

```markdown
| # | Subsystem Checklist | Total IDs | PASS | PARTIAL | STUB | MISSING | N/A | Blocking Gaps (`ID: file:line`) |
|---|---|---|---|---|---|---|---|---|
| 1 | `build-packaging-and-assets.md` (`BLD-01`..`BLD-08`) | 8 | 0 | 0 | 0 | 0 | 0 | |
| 2 | `core-rendering-and-world.md` (`CORE-01`..`CORE-12`) | 12 | 0 | 0 | 0 | 0 | 0 | |
| 3 | `materials-and-optics.md` (`MAT-01`..`MAT-11`) | 11 | 0 | 0 | 0 | 0 | 0 | |
| 4 | `lighting-and-gi.md` (`LGT-01`..`LGT-14`) | 14 | 0 | 0 | 0 | 0 | 0 | |
| 5 | `sky-fog-and-atmosphere.md` (`SKY-01`..`SKY-08`) | 8 | 0 | 0 | 0 | 0 | 0 | |
| 6 | `particles-fx-and-decals.md` (`FX-01`..`FX-10`) | 10 | 0 | 0 | 0 | 0 | 0 | |
| 7 | `liquids-stains-and-postfx.md` (`LIQ-01`..`LIQ-10`) | 10 | 0 | 0 | 0 | 0 | 0 | |
| 8 | `upscaling-hdr-and-readback.md` (`UPS-01`..`UPS-06`) | 6 | 0 | 0 | 0 | 0 | 0 | |
| 9 | `spatial-audio.md` (`AUD-01`..`AUD-10`) | 10 | 0 | 0 | 0 | 0 | 0 | |
| 10 | `physics-and-dismemberment.md` (`PHYS-00`..`PHYS-15`) | 16 | 0 | 0 | 0 | 0 | 0 | |
| 11 | `editor-runtime-and-adapter.md` (`ED-01`..`ED-11`) | 11 | 0 | 0 | 0 | 0 | 0 | |
| 12 | `diagnostics-and-profiling.md` (`PROF-01`..`PROF-10`) | 10 | 0 | 0 | 0 | 0 | 0 | |
| **Total** | **All 12 Checklists** | **126** | **0** | **0** | **0** | **0** | **0** | |
```

---

## 3. Global SDK Contract Boundaries

- Host cvar names (`rt_*`, `r_qray*`) are host configuration, not SDK symbols; canonical defaults and slider/menu helpers live in `Include/qray/effects_policy.h`.
- Static resources (`QrMaterial`, `QrCubemap`, `QrVectorField`, static BVH, `QrFogVolume`, `QrMediumVolume`) persist until explicit replacement/destruction; dynamic geometry, raster draws, lights, bursts, decals, and distortions are frame-scoped.
- Deprecated / inactive fields that hosts must leave zero/null:
  - `QrInstanceCreateInfo::godRaysQuality` (use `QrDrawFrameSkyParams::godRaysQuality` `0..4`);
  - `QrDrawFrameIlluminationParams::maxBounceShadows`;
  - `QrDrawFrameVolumetricParams` fields other than `volumetricFar`;
  - `QrDrawFramePostEffectsParams::pWaterDrops` and `pScreenDrops` (superseded by `pScreenLiquids`).
- For deep architectural references on individual subsystems, see [api.md](api.md), [embedding.md](embedding.md), [spatial-contract.md](spatial-contract.md), [host-contract.md](host-contract.md), [host-driver-contract.md](host-driver-contract.md), [gpu-context.md](gpu-context.md), [idtech8-architecture.md](idtech8-architecture.md), [lights-and-sampling.md](lights-and-sampling.md), [gi-and-denoiser.md](gi-and-denoiser.md), [sky-and-atmosphere.md](sky-and-atmosphere.md), [sun-and-god-rays.md](sun-and-god-rays.md), and [editor-parity.md](editor-parity.md).
