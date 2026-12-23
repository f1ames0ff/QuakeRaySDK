# Feature Checklist: Particles, Volumetric Smoke, Vector Fields, Decals & Level FX

> **Parent Guide:** [../agent-integration-guide.md](../agent-integration-guide.md) | **API Headers:** `Include/qray/qray.h`, `Include/qray/level_effects.h`, `Include/qray/sprite_effects.h`, `Include/qray/entity_effects.h`, `editor/EditorParticles.h` | **SDK Scope:** `qray::renderer` (+ optional `editor/` shared runtime) | **SDK Version:** `0.97.0` (`QR_API_VERSION 1.12.0000`)

## 1. Scope, Applicability & Mode A vs Mode B Ownership

- **What this feature provides:** Strict routing between ray-traced solids and raster FX, G-buffer PBR decals (`qrUploadDecal`), clipped surface raster decals, additive/HDR sprite hygiene, radiance-lit raster particles + behind-glass proxy gating, 3D ray-marched volumetric smoke (including behind glass/water), persistent GPU physics particles + lightstyle emitters, 3D vector fields, hydrodynamic medium volumes, authored `<level>: effects:` (`level_effects.h`), and classic sprite replacement (`qray::fx::Runtime` in `sprite_effects.h`).
- **Applies to:** Every host spawning combat impacts, decals, smoke, sparks, explosions, flames, or authored level FX.
- **Mode A vs Mode B ownership:**
  - **Mode A (Pure C ABI / C++20 host):** Host wires all applicable rows directly (`FX-01`..`FX-10`), optionally including header-only `Include/qray/level_effects.h` and `Include/qray/sprite_effects.h`.
  - **Mode B (`EditorSceneRuntime` + `EditorFormatAdapter` host):** `EditorSceneRuntime::StepAndUploadLevelEffects`, `UploadParticleSystems`, and `UploadStaticGeometry` (`UploadMediumVolumes`) automatically load and step `<level>: effects:`, `particle_emitters:`, `vector_fields:`, and static liquid `QrMediumVolume`s — **however**, the host runtime **still owns** gameplay combat decals (`FX-02`, `FX-03`), sprites/explosions (`FX-01`, `FX-04`), lit raster/GPU weapon bursts (`FX-05`, `FX-07`), and calling `ShouldHide` / `ObserveClassicParticle` when iterating classic engine sprite entities (`FX-10`)!

## 2. Lifecycle & Exact Call Order

```text
[Map Load]
  qrResetGpuParticles
  -> qrSetMediumVolumes(instance, count <= 256, pMediumVolumesInMeters)
  -> Optional: qrCreateVectorField -> qrSetVectorFieldVolumes(instance, count <= 16, pFieldVolumesInMeters)
  -> Initialize qray::fx::Runtime:
       fx.Reset() -> fx.SetHostCallbacks({pointInSolid, clusterAt, user})
       -> fx.SetTables(rules, overrides, zones) -> fx.SetCustomEmitters(customEmitters)

[Per Frame (STRICT UPLOAD ORDER INSIDE qrStartFrame .. qrDrawFrame!)]
  1. Surface decals FIRST (clipped raster decals + qrUploadDecal) -- MUST precede explosions/smoke!
  2. Classic sprite loop: query fx.ShouldHide(asset, instanceId, originMeters, &keepLight)
       (if hidden, skip sprite quad, emit its dlight only if keepLight == true, record qray::fx::Observation)
  3. Step fx.Step(simTime, dt, frozen, camPosMeters, obs.data(), obs.size())
  4. World translucent FX / beams / additive shells (qrUploadRasterizedGeometry RENDER_TYPE_DEFAULT)
  5. Lit raster particles (QR_RASTERIZED_GEOMETRY_STATE_PARTICLE [+ PARTICLE_SPRITE] + qrSetParticleProxyGate)
  6. Point particles (qrUploadParticles)
  7. Volumetric smoke (QR_RASTERIZED_GEOMETRY_STATE_SMOKE + fx.SubmitSmoke(instance))
  8. Merge GPU emitters & vector fields ONCE:
       fx.CollectGpu(mergedEmitters, mergedFields)  <-- clears vectors FIRST, so call BEFORE appending host items!
       -> append host QrParticleEmitterInfo & QrVectorFieldVolume entries
       -> qrUploadParticleEmitters(instance, count, data)
       -> qrSetVectorFieldVolumes(instance, count, data)
       -> spawn fx.TakeBursts() + host weapon impacts via qrSpawnParticleBurst
  9. qrDrawFrame

[Map Unload / Teardown]
  fx.Reset() -> qrResetGpuParticles -> qrSetMediumVolumes(instance, 0, nullptr)
  -> qrSetVectorFieldVolumes(instance, 0, nullptr) -> qrDestroyVectorField
```

## 3. Host Implementation Contract Matrix

| ID | Sub-Feature / Behavior | SDK Inputs (Exact Calls, Structs & Non-Zero Fields) | SDK Outputs (Drains / Queries) | Host Responsibilities & Common Stub Traps | Tier | Verification Criterion |
|---|---|---|---|---|---|---|
| `FX-01` | Traced vs Raster vs Point Particle Routing | `qrUploadRasterizedGeometry` (`QrRasterizedGeometryUploadInfo` with `QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT`, `QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE \| QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST`, explicit `blendFuncSrc` / `blendFuncDst`), `qrUploadParticles` (`QrParticleUploadInfo`, `QrParticlePoint`) | Clean ray-traced vs rasterized separation | NEVER send sprites (`.spr`, `.sp2`), beams, lasers, muzzle flashes, or translucent explosion models to `qrUploadGeometry` (produces black cards or refractive glass blocks!); note `qrUploadParticles` uses fixed `QR_BLEND_FACTOR_SRC_ALPHA` / `QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA`. | `Required` | Explosions, beams, flames, and sprites blend cleanly without casting solid RT shadows or refracting like glass. |
| `FX-02` | G-Buffer PBR Decals (`qrUploadDecal`) | `qrUploadDecal` (`QrDecalUploadInfo`: `transform` mapping `[-0.5, +0.5]^3` box in **meters**, `material`, `opacity` `0..1`, `emissiveHeat` `0..1`, `QR_DECAL_UPLOAD_DYNAMIC_ONLY_BIT`), `QR_GEOMETRY_UPLOAD_RECEIVE_DECALS_BIT` on dynamic brush movers | Screen-space / G-buffer PBR decal projection | Re-upload active decals every frame in **meters**; use `QR_DECAL_UPLOAD_DYNAMIC_ONLY_BIT` for wounds/marks projected only onto dynamic models; set `QR_GEOMETRY_UPLOAD_RECEIVE_DECALS_BIT` on moving doors/lifts that should receive projected world decals. | `Conditional` | PBR bullet/scorch/blood decals modify albedo/normal/roughness accurately on walls and moving doors. |
| `FX-03` | Clipped Surface Raster Decals & Upload Ordering | Clip against world triangles (`6-plane` box), bias slightly toward viewer, upload via `qrUploadRasterizedGeometry` **BEFORE** explosions/sprites/smoke | Proper depth/blend layering | Drop fake engine blob shadows (`markShadow`, `textures/sfx/shadow`); upload untouched RGBA for multiplicative darken decals (`QR_BLEND_FACTOR_ZERO` / `QR_BLEND_FACTOR_ONE_MINUS_SRC_COLOR`); use additive `QR_BLEND_FACTOR_SRC_ALPHA` / `QR_BLEND_FACTOR_ONE` for plasma/energy scorches; **upload ALL decals BEFORE explosions** or darken decals punch black holes into fireballs! | `Conditional` | Scorch marks wrap corners cleanly, fake blob shadows are absent, and explosions glow unbroken in front of wall burns. |
| `FX-04` | Sprite, Additive Shell & HDR Exposure Hygiene | `qrUploadRasterizedGeometry` (`color` linear float multiplier, camera-left `+left -> u = 0.0f`, CCW `{0,1,2, 0,2,3}` winding) | Clean HDR additive & alpha sprites | Detect 32-bit effect sprites with opaque alpha (`all(alpha >= 250)`) and switch them to additive `QR_BLEND_FACTOR_ONE` / `QR_BLEND_FACTOR_ONE` so they never render as black rectangles; never dim 8-bit sRGB textures on the CPU; CPU backface-cull closed 3D powerup shells (`tcGen environment`). | `Required` | No black boxes around torches/plasma, armor/quad shells gleam cleanly in HDR, and text/number sprites are never mirrored. |
| `FX-05` | Radiance-Lit Raster Particles & Behind-Glass Proxy Gate | `QR_RASTERIZED_GEOMETRY_STATE_PARTICLE`, `QR_RASTERIZED_GEOMETRY_STATE_PARTICLE_SPRITE`, **non-zero** `smokeLook = { { 0.0f, directGain, lightGain, lightFloor } }`, `qrSetParticleProxyGate`, `QrDrawFrameReflectRefractParams::glassParticles = QR_TRUE` | World-Radiance-Cache-lit particles & refracted behind-glass particles | **Two `smokeLook` traps:** (1) Leaving `smokeLook == {0,0,0,0}` makes `PARTICLE` quads **pitch black**! (2) Setting `smokeLook.data[0] > 0.5f` activates false-color debug visualization! Set `QrVertex::cluster = QR_CLUSTER_NONE` (`~0u`) ONLY on self-lit sparks; keep real world lighting on dust/debris/retro squares so dark rooms never show glowing gray squares; pair `PARTICLE_SPRITE` + `qrSetParticleProxyGate` + `glassParticles = QR_TRUE`. | `Conditional` | Particles darken naturally in dark rooms, brighten near torches, and refract cleanly through glass and water without double-drawing. |
| `FX-06` | 3D Ray-Marched Volumetric & Legacy Smoke (`SMOKE`) | `QR_RASTERIZED_GEOMETRY_STATE_SMOKE`, `qrSetSmokeRenderMode` (`QR_SMOKE_RENDER_MODE_VOLUMETRIC` vs `QR_SMOKE_RENDER_MODE_LEGACY`), `qrSetSmokeWindDirection`, vertex packing (`position` = center m, `texCoord` = `[-1,+1]`, `normal` = `{age01, sizeMeters, seed}`, `texCoordLayer1` = `{alpha, density}`, `cluster`), `smokeNoise`, `smokeLook` | `qrGetSmokeRenderMode`, `qrGetSmokeWindDirection`, volumetric smoke behind glass/water | **Mutual-exclusion rule:** Combining `QR_RASTERIZED_GEOMETRY_STATE_SMOKE` with `QR_RASTERIZED_GEOMETRY_STATE_PARTICLE`, `QR_RASTERIZED_GEOMETRY_STATE_PARTICLE_SPRITE`, or `QR_RASTERIZED_GEOMETRY_STATE_DEPTH_ONLY` returns `QR_WRONG_ARGUMENT`! Sort puffs back-to-front; pass `cluster = QR_CLUSTER_NONE` (`~0u`) on clusterless hosts so smoke receives direct sun. | `Conditional` | Volumetric smoke billows in 3D, catches sunbeams and local lights, refracts behind glass/water, and never triggers `QR_WRONG_ARGUMENT`. |
| `FX-07` | GPU Physics Particles (Bursts & Persistent Emitters) | `qrSpawnParticleBurst` (`QrParticleBurstInfo` in **meters** & **m/s**, `QrParticleStainParams`, `QrParticleMediumResponse`), `qrUploadParticleEmitters` (`QrParticleEmitterInfo` with stable `uniqueID`, `<= 128`), `qrResetGpuParticles`, `QR_GPU_PARTICLE_RENDER_SPARK` / `BILLBOARD` / `RETRO_SQUARE` / `DEBRIS_3D` / `LIQUID` / `NAIL_3D` / `GLOW_ORB`, `lightStyleIndex` | GPU `RayQuery` collisions, Radiance Cache lighting, behind-glass/underwater RT visibility | Convert origin, speeds, sizes, and `spawnBoxHalfExtents` to **meters**; set `lightStyleIndex = QR_PARTICLE_NO_LIGHT_STYLE` (`~0u`) when uncoupled; do NOT set `QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT` on non-emissive `RETRO_SQUARE` / `DEBRIS_3D` / `LIQUID` impacts (so they sample the World Radiance Cache in dark rooms!); call `qrResetGpuParticles` on map load/`vid_restart`. | `Conditional` | Bullet chips, retro squares, blood drops, and sparks collide with walls, respect dark-room GI, and refract underwater / behind glass. |
| `FX-08` | 3D Vector Field Volumes (`<= 16`) | `qrCreateVectorField` (`QrVectorFieldCreateInfo`), `qrSetVectorFieldVolumes(instance, count, pVolumes)` (`QrVectorFieldVolume`, `<= QR_MAX_VECTOR_FIELD_VOLUMES = 16`, `worldFromLocal` mapping `[-1,+1]^3` -> world **meters**), `qrDestroyVectorField` | GPU curl/wind/vortex particle advection | Build `worldFromLocal` in **meters**; set `QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT` on affected bursts/emitters; clear (`qrSetVectorFieldVolumes(instance, 0, nullptr)`) and call `qrDestroyVectorField` on map unload. | `Conditional` | Embers, steam, and dust swirl inside wind/chimney/vortex volumes and release handles cleanly on map change. |
| `FX-09` | Hydrodynamic Medium Volumes (`<= 256`) | `qrSetMediumVolumes(instance, count, pVolumes)` (`QrMediumVolume`, `<= QR_MAX_MEDIUM_VOLUMES = 256`, `worldFromLocal` mapping `[-1,+1]^3` -> world **meters**, `kind`, `priority`, `density`, `viscosity`, `quenchStrength`, `hazardStrength`, `flowVelocity` in **m/s**) | Underwater particle drag, buoyancy, spark quenching & refraction | Extract map water/slime/lava brush AABBs in **meters** and upload via `qrSetMediumVolumes` at map load; tag bursts with `QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT` (plus `EXTINGUISH_IN_LIQUID_BIT` / `POP_ON_LIQUID_EXIT_BIT` / `KILL_ON_LIQUID_ENTRY_BIT`); clear (`count = 0`) on map unload. | `Conditional` | Sparks extinguish on entering water, underwater debris/blood slows and drifts with current, and particles refract accurately underwater. |
| `FX-10` | Authored Level Effects (`level_effects.h`), Classic Sprite Replacement (`sprite_effects.h`) & Entity/Event FX (`entity_effects.h`) | `qray::fx::ParseLevelEffectsYaml` (`qray::fx::LevelEffect`, `LevelEffectShape`, `LevelEffectGroupMode`, `SmokeEmitterSpec`, `GpuEmitterSpec`, `ParsedEffectField`, `MakeDistortionPrimitiveMeters`); `qray::fx::Runtime` (`HostCallbacks`, `SpriteRule`, `SpriteOverride`, `SuppressionZone`, `CustomEmitter`, `Observation`, `Tracking`, `DirMode`, `PresetId`, `EffectPreset`, `SmokeLayer`, `GpuLayer`, `Site`, `ZoneTouch`, `TouchOutcome`): `SetTables`, `SetCustomEmitters`, `SetHostCallbacks`, `ShouldHide`, `ObserveClassicParticle`, `Step`, `SubmitSmoke`, `CollectGpu`, `TakeBursts`, `Reset`; `qray::fx::EntityEffectsRuntime` (`EntityEffectsDocument`, `EffectBinding`, `EffectBindingSection`, `EffectMatchType`, `EffectSlot`, `EffectSlotType`, `EffectSlotTrigger`, `EffectOffsetSpace`, `EffectDirectionMode`, `EffectDistortionType`, `GpuParticleSlotSpec`, `SmokeSlotSpec`, `DistortionSlotSpec`, `LightFlashSlotSpec`, `EffectRecipe`, `EffectRecipeDocument`, `EntityEffectHostCallbacks`, `EntityObservation`, `EventTrigger`, `EntityEffectLightOutput`, `EntityState`, `ActiveTimedEffect`, `SlotPose`, `SlotSpawnFrame`, `SlotEvalContext`, `CompiledRule`, `CompiledTable`, `FrameGpuEmitter`, `FrameSmokeEmitter`, `FileStamp`, `YamlLine`) | Replaced volumetric plumes (`<= 2048` puffs, `DroppedPuffs`, `SmokeBatch`), `<= 128` GPU emitters, `<= 16` curl fields, heat-haze `QrDistortionPrimitive`s, entity/event FX slots | **Critical merge rule:** `Runtime::Submit(instance)` overwrites `qrUploadParticleEmitters` and `qrSetVectorFieldVolumes`, and `Runtime::CollectGpu(emitters, fields)` calls `.clear()` on both vectors first! Whenever the host also uploads its own emitters or vector fields, NEVER call `fx.Submit(instance)` — instead call `fx.SubmitSmoke(instance)`, call `fx.CollectGpu(emitters, fields)` **FIRST**, append host emitters/fields second, upload once, and drain `fx.TakeBursts()` into `qrSpawnParticleBurst`! Ensure `matchRadius` on `PuffStream` overrides covers the whole flying puff jet (`0.45 m` nozzle grouping, `0.35 s` timeout); for `EntityEffectsRuntime`, load `qray.effects.yaml` / `qray.fx_recipes.yaml` and merge `CollectGpuEmitters`, `CollectDistortions`, `CollectLights`, `TakeBursts`, and `SubmitSmoke`. | `Optional` | Classic torch/flame/steam sprites and entity/event bindings hide cleanly (preserving optional dlight), replaced by volumetric smoke + GPU embers without wiping host emitters. |

## 4. Copy-Paste Minimal Wiring Snippets

### Exact `qray::fx::Runtime` Frame Step & Non-Destructive Emitter/Vector-Field Merge (`sprite_effects.h`)

```cpp
// 1. During classic sprite entity collection (thread-safe lock-free ShouldHide):
bool keepLight = true;
if (fxRuntime.ShouldHide(spriteModelName, entityUniqueId, spriteOriginMeters, &keepLight))
{
    if (keepLight)
    {
        EmitSpriteDynamicLight(entityUniqueId, spriteOriginMeters);
    }
    qray::fx::Observation obs = {};
    obs.asset = spriteModelName;
    obs.instanceId = entityUniqueId;
    memcpy(obs.origin, spriteOriginMeters, sizeof(obs.origin));
    obs.frame = static_cast<uint32_t>(entityFrame);
    frameObservations.push_back(obs);
    return; // Skip drawing legacy 2D sprite card!
}

// 2. Once per frame after collecting observations (inside qrStartFrame .. qrDrawFrame):
fxRuntime.Step(simTimeSeconds, frameDtSeconds, isGamePaused, cameraPosMeters,
               frameObservations.data(), frameObservations.size());

// Upload ONLY volumetric smoke batches first:
fxRuntime.SubmitSmoke(instance);

// CRITICAL: CollectGpu() calls emitters.clear() and fields.clear() internally!
// Call CollectGpu() FIRST, then append host emitters and vector fields!
std::vector<QrParticleEmitterInfo> emitters;
std::vector<QrVectorFieldVolume> fields;
fxRuntime.CollectGpu(emitters, fields);

for (const QrParticleEmitterInfo &hostEm : hostEmitters)
{
    if (emitters.size() < QR_MAX_PARTICLE_EMITTERS) emitters.push_back(hostEm);
}
for (const QrVectorFieldVolume &hostVf : hostVectorFields)
{
    if (fields.size() < QR_MAX_VECTOR_FIELD_VOLUMES) fields.push_back(hostVf);
}

qrUploadParticleEmitters(instance, static_cast<uint32_t>(emitters.size()),
                         emitters.empty() ? nullptr : emitters.data());
qrSetVectorFieldVolumes(instance, static_cast<uint32_t>(fields.size()),
                        fields.empty() ? nullptr : fields.data());

for (const QrParticleBurstInfo &burst : fxRuntime.TakeBursts())
{
    qrSpawnParticleBurst(instance, &burst);
}
```

### Lit Raster Particles (`smokeLook` Non-Zero Contract)

```cpp
QrRasterizedGeometryUploadInfo litPart = {};
litPart.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT;
litPart.vertexCount = vertCount;
litPart.pVertices = metricParticleVerts;
litPart.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE |
                        QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST |
                        QR_RASTERIZED_GEOMETRY_STATE_PARTICLE |
                        QR_RASTERIZED_GEOMETRY_STATE_PARTICLE_SPRITE;
litPart.blendFuncSrc = QR_BLEND_FACTOR_SRC_ALPHA;
litPart.blendFuncDst = QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
litPart.color = { { 1.0f, 1.0f, 1.0f, 1.0f } };
litPart.transform = { { { 1,0,0,0 }, { 0,1,0,0 }, { 0,0,1,0 } } };
// [0] MUST be 0.0f (>0.5 enables debug false-color!); [1]=directGain, [2]=giGain, [3]=ambientFloor
litPart.smokeLook = { { 0.0f, 1.0f, 1.0f, 0.02f } };
qrUploadRasterizedGeometry(instance, &litPart, nullptr, nullptr);
```

### Sprite Tracking Reference (`qray::fx::Tracking`)

| Classic Sprite Pattern | `qray::fx::Tracking` Mode | Runtime Conversion Behavior |
|---|---|---|
| Flying short-lived puffs (QuakeC steam jet) | `Tracking::PuffStream` / `Tracking::Auto` | Births within `0.45 m` merge into one virtual nozzle aligned to puff velocity; stops `0.35 s` after last birth (`2048` puff cap). |
| Stationary looping sprite (torch flame, brazier) | `Tracking::Continuous` / `Tracking::Auto` | Maintains an active smoke/GPU emitter for as long as the sprite is observed each step (`> 2 m` jump starts a new instance). |
| One-shot animated burst (explosion, teleport) | `Tracking::BurstOnSpawn` | Queues one burst in `TakeBursts()` on first appearance or when animation frame wraps. |

## 5. Critical Invariants, Forbidden Shortcuts & No-Op Fields

- **FORBIDDEN:** Inventing direct vector getter methods on `qray::fx::Runtime` — `Include/qray/sprite_effects.h` exposes ONLY `fx.CollectGpu(emitters, fields)`, `fx.SubmitSmoke(instance)`, `fx.Submit(instance)`, and `fx.TakeBursts()`.
- **FORBIDDEN:** Calling `fx.CollectGpu(emitters, fields)` *after* pushing host emitters into `emitters` (`CollectGpu` clears both vectors first!), or calling `fx.Submit(instance)` when the host has its own emitters/vector fields.
- **FORBIDDEN:** Submitting sprites, beams, or explosion billboards through `qrUploadGeometry`.
- **FORBIDDEN:** Uploading darken wall decals *after* explosion sprites/smoke (punches black silhouettes through explosions).
- **FORBIDDEN:** Leaving `QrRasterizedGeometryUploadInfo::smokeLook` zero-initialized on `QR_RASTERIZED_GEOMETRY_STATE_PARTICLE` (renders pitch black) or setting `smokeLook.data[0] > 0.5f` in production (debug false-color mode).
- **FORBIDDEN:** Combining `QR_RASTERIZED_GEOMETRY_STATE_SMOKE` with `QR_RASTERIZED_GEOMETRY_STATE_PARTICLE`, `QR_RASTERIZED_GEOMETRY_STATE_PARTICLE_SPRITE`, or `QR_RASTERIZED_GEOMETRY_STATE_DEPTH_ONLY`.
- **FORBIDDEN:** Setting `QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT` on non-glowing dust, debris, or retro-square wall-hit bursts (causes bright unlit gray squares in pitch-dark rooms).

## 6. Reference Host Files & Cross-Engine Notes

- **Reference host (Quake / id Tech 1):** See `Quake/r_gpu_part.c`, `Quake/r_smoke.c`, `Quake/r_part.c`, `Quake/rt_distortions.c`, `Quake/cl_tent.c`, and `Quake/rt_effects_bridge.cpp`.
- **Tuned adaptation examples:** [../examples/weapon-impacts-and-decals.md](../examples/weapon-impacts-and-decals.md) (decals, pinned 3D nails, impact bursts) and [../examples/combat-vfx-smoke-and-distortions.md](../examples/combat-vfx-smoke-and-distortions.md) (explosions, volumetric smoke, barrel heat, distortions, combat matrix).
- **Cross-engine adaptations:**
  - **id Tech 3 / RtCW / id Tech 4:** Route `RT_SPRITE`, `RT_RAIL_CORE`, `RT_LIGHTNING`, and particle stages exclusively through `qrUploadRasterizedGeometry` / `qrSpawnParticleBurst`; strip `markShadow` blob decals; extract liquid brush/area volumes into `qrSetMediumVolumes` so underwater gunfire and sparks behave and refract physically.

## 7. Agent Audit Template

Evaluate every row in Section 3 against the target host codebase and assign exactly one status per ID (every `PASS` MUST cite exact `file:line` evidence):
- **`PASS`**: All FX pipelines, decal upload ordering, non-zero `smokeLook`, Radiance-Cache particle lighting, medium volumes, and `CollectGpu` merges are wired cleanly.
- **`PARTIAL`**: Core calls exist, but decal-before-explosion order, `glassParticles` proxy gating, `qrSetMediumVolumes`, or `CollectGpu` merge order is incomplete.
- **`STUB`**: Zeroed `smokeLook`, `SELF_LIT_BIT` on all bursts, unscaled non-metric volumes, or `fx.Submit` overwriting host emitters.
- **`MISSING`**: Feature is not wired in the host at all.
- **`N/A`**: Explicitly inapplicable (`Conditional` / `Optional` rows only, with justification).

```markdown
| ID | Status | Host Files / Symbols (`file:line`) | Gap / Evidence |
|---|---|---|---|
| `FX-01` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `FX-02` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `FX-03` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `FX-04` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `FX-05` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `FX-06` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `FX-07` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `FX-08` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `FX-09` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `FX-10` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
```
