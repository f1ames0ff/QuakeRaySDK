# Feature Checklist: Jolt Ragdoll Physics, Dismemberment & Wall-Pinning

> **Parent Guide:** [../agent-integration-guide.md](../agent-integration-guide.md) | **API Headers:** `Include/qray/physics.h`, `Include/qray/rig.h`, `Include/qray/rig_baker.h`, `Include/qray/dismember_preset.h`, `Include/qray/mesh_cut.h` | **SDK Scope:** `qray::dismember` + `qray::physics` (`QR_BUILD_DISMEMBER=ON`, `QR_BUILD_PHYSICS=ON`, JoltPhysics) | **SDK Version:** `0.94.0` (`QR_API_VERSION 1.12.0000`)

## 1. Scope, Applicability & Mode A vs Mode B Ownership

- **What this feature provides:** Articulated Jolt ragdoll physics (`<= 64` active ragdolls with CPU LBS skinning), bounded-plane and bone-weighted mesh slicing with textured meat caps (`<= 96` dynamic chunks + frozen/static BLAS promotion), weapon detachment, progressive post-death corpse dismemberment, wall-pinning with nails and bleeding streams, kinematic door/lift crushing, underwater buoyancy/slow-sinking, and wireframe collision debug boxes.
- **Applies to:** Every host integrating `qray::dismember` and `qray::physics`.
- **Mode A vs Mode B ownership:**
  - **Identical in Mode A and Mode B:** `quakerayeditor` authors `qray.dismember.yaml` presets and previews cuts, while **100% of runtime combat hooks, damage accumulation, world collision filtering, kinematic door sync, queue draining, and severed/chunk rendering (`PHYS-00`..`PHYS-13`) belong to the host engine and ALL of its game/expansion modules**!

### SDK Header Responsibility Boundary (Do Not Call Internal Slicer Functions Manually!)

| Header | Who Calls It | Exact Rule for Host Agents |
|---|---|---|
| `Include/qray/physics.h` (`QR_PhysicsCore_*`) | **Host runtime** | Primary runtime API — host calls `QR_PhysicsCore_*` for init, world/kinematic sync, spawns, hits, explosions, step, drains, and rendering. |
| `Include/qray/rig_baker.h` (`QR_RigBaker_Bake`) | **Offline `qrig_baker` CLI** (or build-time tool) | Bakes vertex-animated morph models (`.mdl`, `.md2`, `.md3`) into `.qrig` files (`QR_Rig_Serialize`); do NOT run slow SSDR baking at map load! |
| `Include/qray/rig.h` (`QR_Rig_*`) | **Host model loader** | Call `QR_Rig_BuildFromMD5` (skeletal `.md5mesh`/glTF) or `QR_Rig_Deserialize` (`.qrig`), `QR_Rig_ComputeTopologyHash`, `QR_Rig_ApplyDefaultPartRules`, `QR_Rig_IsDeathFrameName`, `QR_Rig_Free`, `QR_Rig_FreeBuffer`. Rigid math helpers (`QR_Rig_Mat34FromPosQuat`, `QR_Rig_PosQuatFromMat34`, `QR_Rig_Mat34Mul`, `QR_Rig_Mat34InvertRigid`, `QR_Rig_QuatMul`, `QR_Rig_QuatRotateVec`) are utility helpers. |
| `Include/qray/dismember_preset.h` (`QR_DismemberPresets_*`) | **Host runtime (read-only 6 funcs)** vs **`quakerayeditor` (authoring)** | Host runtime ONLY calls `QR_DismemberPresets_Init`, `QR_DismemberPresets_Clear`, `QR_DismemberPresets_LoadYamlBuffer`, `QR_DismemberPresets_Find`, `QR_DismemberPresets_Count`, `QR_DismemberPresets_Shutdown` (plus optional `QR_DismemberPresets_HasSeverableCuts`, `QR_DismemberPresets_HasKind`, `QR_DismemberPresets_NormalizeModelName`). The remaining 16 mutator/YAML-writer/snapshot functions are internal to `quakerayeditor`. |
| `Include/qray/mesh_cut.h` (`QR_MeshCut_*`) | **Internal to `qray::physics` & `quakerayeditor`** | `qray::physics` calls `QR_MeshCut_*` automatically during `QR_PhysicsCore_SpawnRagdoll`, `QR_PhysicsCore_SpawnDismemberedChunks`, `QR_PhysicsCore_SpawnDetachedWeaponsOnly`, `QR_PhysicsCore_ApplyHitRay`, and `QR_PhysicsCore_ApplyExplosionEx`. **Do NOT call the 24 `QR_MeshCut_*` functions directly in game code!** |

## 2. Lifecycle & Exact Call Order

```text
[Offline Asset Build (Vertex-Morph Engines Only)]
  Run qrig_baker (QR_RigBaker_Bake + QR_Rig_Serialize) -> ship *.qrig + qray.dismember.yaml

[Engine Startup]
  QR_DismemberPresets_Init()
  -> QR_PhysicsCore_InitEx(&initCfg)  -- MUST pass non-null callbacks + meters_per_unit!

[Map & Model Load]
  QR_DismemberPresets_Clear()
  -> QR_DismemberPresets_LoadYamlBuffer(baseYaml, len, 0) + LoadYamlBuffer(modYaml, len, 1)
  -> Per monster model: QR_Rig_BuildFromMD5 or QR_Rig_Deserialize + QR_Rig_ComputeTopologyHash
       + QR_Rig_ApplyDefaultPartRules + flag death frames via QR_Rig_IsDeathFrameName
  -> QR_PhysicsCore_ClearDynamic() + QR_PhysicsCore_ResetFrozenStaticPromotion()
  -> QR_PhysicsCore_SetWorldMesh(&filteredSolidMesh) -- EXCLUDE sky, water/slime/lava, glass, triggers, clips!

[Combat & Death Hooks (Server / Game DLL -- Base Game AND All Expansions!)]
  On every hit: accumulate real hit_pos_qu, hit_dir, damage (sum shotgun pellets!), weapon_class, has_quad
  On monster death:
    - Intact or Partial sever: clamp overkill health to -1 (blocks native gibs), queue kill + sever_count
    - Full dismemberment: hide entity, call QR_PhysicsCore_SpawnDismemberedChunks
        (if return <= 0, fall back to intact QR_PhysicsCore_SpawnRagdoll!)
        (or call QR_PhysicsCore_SpawnDetachedWeaponsOnly when native gibs are kept)
  On corpse hitscan/projectile/melee: QR_PhysicsCore_ApplyHitRay (allow_dismember = 1, real weapon/damage/seed!)
      (optional custom queries: QR_PhysicsCore_RaycastRagdolls / QR_PhysicsCore_SweepRagdolls)
  On explosion: QR_PhysicsCore_ApplyExplosionEx (or QR_PhysicsCore_ApplyExplosion) + QR_PhysicsCore_WakeRagdollsInBox
      -> hide every entity returned in out.retired_ents!

[Per Frame (Client / Renderer Step)]
  1. While monster is alive (!pose_is_death): cache LAST LIVE POSE + previous-frame transform & real dt!
  2. Spawn newly killed ragdolls via QR_PhysicsCore_SpawnRagdoll using cached live pose + prev_entity_mat12 != curr
  3. Update submerged & cluster state:
       QR_PhysicsCore_SetRagdollLiquid, QR_PhysicsCore_SetRagdollCluster, QR_PhysicsCore_SetChunkEnv
  4. Sync doors/lifts/platforms:
       check QR_PhysicsCore_HasKinematicBrush -> QR_PhysicsCore_SyncKinematicBrushes(..., dt)
  5. If unpaused (dt > 0):
       QR_PhysicsCore_Step(std::min(dt, 0.05f))
       -> DRAIN ALL 3 EVENT QUEUES EVERY FRAME:
            while (QR_PhysicsCore_PopWallPinEvent(&pinEv))     { ... }
            while (QR_PhysicsCore_PopCrushedRagdoll(&crushEv)) { ... }
            while (QR_PhysicsCore_PopChunkImpact(&impEv))      { ... }
  6. QR_PhysicsCore_UpdateRagdollsSkinning(maxRagdolls) -> QR_PhysicsCore_UpdateChunks(dt, maxChunks)
  7. Render ragdolls:
       QR_PhysicsCore_GetRagdollRender -> if is_severed: render ALL QR_PhysicsCore_GetSeveredRagdollSurfaceCount
       surfaces via QR_PhysicsCore_GetSeveredRagdollSurface AND meat stump via QR_PhysicsCore_GetSeveredRagdollCap!
       Sync separate head/attachment models via QR_PhysicsCore_GetRagdollPartWorldPos!
  8. Render dynamic chunks (0..QR_PhysicsCore_GetDynamicChunkCount()-1 via QR_PhysicsCore_GetChunkRender)
     AND frozen chunks (0..QR_PhysicsCore_GetFrozenChunkCount()-1 via QR_PhysicsCore_GetFrozenChunkRender,
     QR_PhysicsCore_SetFrozenChunkCluster, QR_PhysicsCore_GetFrozenStaticState, QR_PhysicsCore_PromoteFrozenChunksToStatic)
  9. Optional debug wireframes: QR_PhysicsCore_CollectDebugColliders + QR_PhysicsCore_BuildChunkDebugCollider

[Map Unload / Model Reload / Shutdown]
  Ragdoll-only toggle off : QR_PhysicsCore_ClearRagdollsOnly()
  Map change / vid_restart: QR_PhysicsCore_ClearDynamic() -> QR_PhysicsCore_SetWorldMesh(nullptr)
  Engine exit             : QR_Rig_Free(rig) -> QR_DismemberPresets_Shutdown() -> QR_PhysicsCore_Shutdown()
```

## 3. Host Implementation Contract Matrix

| ID | Sub-Feature / Behavior | SDK Inputs (Exact Calls, Structs & Non-Zero Fields) | SDK Outputs (Drains / Queries) | Host Responsibilities & Common Stub Traps | Tier | Verification Criterion |
|---|---|---|---|---|---|---|
| `PHYS-00` | Offline `.qrig` Baking (`qrig_baker`) vs Native Skeletal Rig Build | `QR_RigBaker_Bake` (`Include/qray/rig_baker.h`) + `QR_Rig_Serialize` / `QR_Rig_FreeBuffer` (`qrig_baker` CLI) for morph models; OR `QR_Rig_BuildFromMD5` (`Include/qray/rig.h`) for skeletal models | `.qrig` asset files or runtime `qr_rig_t` (`is_native_md5 = 1`) | Bake morph models offline with `qrig_baker` (optionally transferring Tier-1 reference weights via `qr_rig_bake_ref_t`) and ship `.qrig` files in game archives; build skeletal `.md5mesh`/glTF rigs directly via `QR_Rig_BuildFromMD5`. | `Required` | Every monster model in base game and expansions has a valid loaded `qr_rig_t` without map-load stalls. |
| `PHYS-01` | Jolt World Initialization & Gameplay Weapon Callbacks | `QR_PhysicsCore_InitEx` (`meters_per_unit`, `default_explosion_weapon_class`, non-null `weapon_impulse_scale`, `compute_sever_count`, `classify_hit` returning `QR_PHYSICS_HIT_HEAVY_SEVER` / `QR_PHYSICS_HIT_EXPLOSION` / `QR_PHYSICS_HIT_WALL_PIN`), `QR_PhysicsCore_SetDismemberEnabled` | Initialized Jolt physics core | Do NOT use bare `QR_PhysicsCore_Init` or pass `nullptr` callbacks — leaving `classify_hit == nullptr` disables heavy severing and wall-pinning! Pair with `QR_PhysicsCore_Shutdown` on exit. | `Required` | Weapon classes produce distinct impulses, sever counts, heavy-sever flags, and wall-pin eligibility. |
| `PHYS-02` | Runtime Rig Validation, Death-Frame Tagging & YAML Presets | `QR_Rig_Deserialize`, `QR_Rig_ComputeTopologyHash`, `QR_Rig_ApplyDefaultPartRules`, `QR_Rig_IsDeathFrameName`, `QR_Rig_Free`; `QR_DismemberPresets_Init`, `QR_DismemberPresets_Clear`, `QR_DismemberPresets_LoadYamlBuffer`, `QR_DismemberPresets_Find`, `QR_DismemberPresets_Count`, `QR_DismemberPresets_Shutdown` | Validated `qr_rig_t` & `qr_dismember_preset_t` | Match `QR_Rig_ComputeTopologyHash` against loaded mesh indices; populate `pose_is_death[]` via `QR_Rig_IsDeathFrameName` + engine animation defs so death frames are never mistaken for live poses; load both base-game (`scope = 0`) and active-mod (`scope = 1`) `qray.dismember.yaml`. | `Required` | Topology mismatches reject safely, death frames are flagged 100%, and mod `qray.dismember.yaml` overrides win cleanly. |
| `PHYS-03` | Static World Collision Mesh & Strict Non-Solid Filtering | `QR_PhysicsCore_SetWorldMesh(&mesh)` on map load (`QR_PhysicsCore_SetWorldMesh(nullptr)` on unload) in host world units | Static Jolt `MeshShape` | **Critical surface-filter trap:** EXCLUDE sky, decals/overlays, triggers, clip/areaportal/shadow hulls, **ALL water/slime/lava liquid surfaces**, and **breakable/pass-through glass** from `QR_PhysicsCore_SetWorldMesh`! Including water or glass makes corpses bounce off water pools like concrete floors! | `Required` | Ragdolls and gib chunks sink through water surfaces into pools and never float on invisible triggers or sky. |
| `PHYS-04` | Kinematic Doors, Lifts, Platforms & Corpse Crushing | `QR_PhysicsCore_HasKinematicBrush`, `QR_PhysicsCore_SyncKinematicBrushes(brushes, count, dt)`, `QR_PhysicsCore_WakeRagdollsInBox` | **MUST DRAIN:** `QR_PhysicsCore_PopCrushedRagdoll` every frame! | Sync all moving brush entities (`*1..*N` doors, lifts, trains, `idMover`/`idDoor`) every frame, supplying triangle mesh data only when `QR_PhysicsCore_HasKinematicBrush(key) == 0`; drain `QR_PhysicsCore_PopCrushedRagdoll` every frame to hide crushed entities and trigger blood/gore audio. | `Conditional` | Corpses ride moving lifts, wake when platforms start moving, and burst into chunks when crushed by closing doors. |
| `PHYS-05` | Hit Accumulation, Monster Mass/Thresholds & 3-Way Kill Planner | Capture real `hit_pos_qu`, `hit_dir`, `damage`, `weapon_class`, `has_quad` (Quad / Berserk), `is_direct_hit`, `is_explosion`, deterministic `cut_seed`, real monster mass/tier -> `QR_PhysicsCore_SpawnRagdoll` / `QR_PhysicsCore_SpawnDismemberedChunks` | 3-way kill outcome (intact / partial sever / full chunks) | Sum multi-pellet shotgun hits within the same server tick; capture actual world ray/projectile impact point (**NEVER hardcode entity center!**); map Quad/Berserk to `has_quad`; clamp overkill `health = -1` for intact/partial modes so native engine gibs do not double-spawn; fall back to intact `QR_PhysicsCore_SpawnRagdoll` if `QR_PhysicsCore_SpawnDismemberedChunks` returns `<= 0`. | `Required` | Limbs sever near the actual struck body part, shotgun blasts aggregate damage, and native gibs never double-spawn. |
| `PHYS-06` | Pre-Death Live Spawn Pose & Real Movement Velocity Inertia | Cache last live pose (`!pose_is_death`) + previous-frame `prev_entity_mat12` and real `entity_dt` while monster is alive -> pass into `qr_ragdoll_spawn_desc_t` | Momentum-preserving ragdoll transition | **Two classic bugs:** (1) Sampling the animator *after* it already switched to frame 0 of a death animation makes corpses snap/pop; (2) Setting `prev_entity_mat12 = curr_entity_mat12` with hardcoded `entity_dt = 1.0f / 60.0f` kills 100% of running/leaping velocity! | `Required` | Leaping/running monsters seamlessly carry forward momentum from their exact live stride pose at death. |
| `PHYS-07` | Ragdoll Step, Severed Surfaces, Meat Caps & Attached Heads | `QR_PhysicsCore_Step(dt <= 0.05f)` (skip when paused), `QR_PhysicsCore_UpdateRagdollsSkinning`, `QR_PhysicsCore_RetireRagdoll`, `QR_PhysicsCore_HasActiveRagdolls` | `QR_PhysicsCore_GetRagdollRender`, `QR_PhysicsCore_GetSeveredRagdollSurfaceCount`, `QR_PhysicsCore_GetSeveredRagdollSurface`, `QR_PhysicsCore_GetSeveredRagdollCap`, `QR_PhysicsCore_GetRagdollPartWorldPos` | When `render.is_severed != 0`, render **ALL** surfaces `0 .. QR_PhysicsCore_GetSeveredRagdollSurfaceCount - 1` via `QR_PhysicsCore_GetSeveredRagdollSurface` **AND** the wound cap via `QR_PhysicsCore_GetSeveredRagdollCap` bound to the host meat material; drive separate head/helmet entities (e.g. Doom 3 `def_head`) from `QR_PhysicsCore_GetRagdollPartWorldPos`; call `QR_PhysicsCore_RetireRagdoll` on entity free/respawn/model change. | `Required` | Severed corpses display sealed bloody meat caps, separate head models track Jolt neck bones, and pause freezes ragdolls. |
| `PHYS-08` | Dynamic & Frozen Chunks, Detached Weapons & Impact Audio | `QR_PhysicsCore_SpawnDismemberedChunks`, `QR_PhysicsCore_SpawnDetachedWeaponsOnly`, `QR_PhysicsCore_UpdateChunks`, `QR_PhysicsCore_SetFrozenChunkCluster`, `QR_PhysicsCore_PromoteFrozenChunksToStatic`, `QR_PhysicsCore_ResetFrozenStaticPromotion` | `QR_PhysicsCore_GetDynamicChunkCount`, `QR_PhysicsCore_GetChunkRender`, `QR_PhysicsCore_GetFrozenChunkCount`, `QR_PhysicsCore_GetFrozenChunkRender`, `QR_PhysicsCore_GetFrozenStaticState`, **MUST DRAIN:** `QR_PhysicsCore_PopChunkImpact` | Render **BOTH** dynamic (`QR_PhysicsCore_GetChunkRender`) **AND** sleeping/frozen (`QR_PhysicsCore_GetFrozenChunkRender`) chunks — omitting frozen chunks makes gibs vanish 2 seconds after landing! Drain `QR_PhysicsCore_PopChunkImpact` every frame for flesh/weapon bounce audio and blood stains. | `Required` | Severed limbs and dropped weapons bounce with audio, leave stains, and stay visible permanently after freezing without BLAS spikes. |
| `PHYS-09` | Progressive Post-Death Corpse Shooting & Explosions | `QR_PhysicsCore_ApplyHitRay` (`allow_dismember = 1`, real `weapon_class`, `damage`, `has_quad`, `cut_seed`), optional `QR_PhysicsCore_RaycastRagdolls` / `QR_PhysicsCore_SweepRagdolls`, `QR_PhysicsCore_ApplyExplosionEx` (or `QR_PhysicsCore_ApplyExplosion`) | `qr_physics_hit_ray_out_t`, `qr_physics_explosion_out_t` (`retired_ents`, `severed`, `chunks_spawned`) | **Stub trap:** Calling `QR_PhysicsCore_ApplyHitRay` with `weapon_class = 0, allow_dismember = 0, cut_seed = 0` turns corpses into uncuttable punching bags! Always pass real weapon/damage/`allow_dismember = 1`, wire all rocket/grenade/barrel blasts to `QR_PhysicsCore_ApplyExplosionEx`, and hide every entity ID listed in `out.retired_ents`! | `Required` | Shooting corpses blows off remaining limbs progressively (`>= 20` dmg), and nearby explosions launch or gib dead bodies. |
| `PHYS-10` | Wall-Pinning, Persistent Nails & Timed Blood Streams | Return `QR_PHYSICS_HIT_WALL_PIN` from `classify_hit` for nail/stake/bolt weapons; set `allow_wall_pin = 1` on eligible non-boss spawns | **MUST DRAIN:** `QR_PhysicsCore_PopWallPinEvent` every frame; `QR_PhysicsCore_IsRagdollWallPinned`, `QR_PhysicsCore_GetRagdollWallPinState` | Drain `QR_PhysicsCore_PopWallPinEvent` to spawn a visible nail/stake prop at `wall_pos_qu`/`pin_dir`, play impact audio, run a `1..3 s` blood-drip emitter, and prevent PVS/distance entity culling from retiring pinned corpses (`QR_PhysicsCore_IsRagdollWallPinned`). | `Optional` | Nail/stake kills pin monsters to walls with visible nails and dripping blood; pinned bodies stay suspended until blasted loose. |
| `PHYS-11` | Underwater / Liquid Drag, Buoyancy & Cluster Sync | Query host world liquid contents at pelvis & chunk origins every frame -> `QR_PhysicsCore_SetRagdollLiquid`, `QR_PhysicsCore_SetRagdollCluster`, `QR_PhysicsCore_SetChunkEnv` | Hydrodynamic drag, tumbling slow-sinking & accurate RT lighting cluster | Poll liquid contents for every active ragdoll and dynamic chunk each frame (requires `PHYS-03` water exclusion from `QR_PhysicsCore_SetWorldMesh`!). | `Conditional` | Corpses and gibs falling into water slow down on entry, drift/tumble gently, and light accurately underwater. |
| `PHYS-12` | Wireframe Collision Debug & Map/Toggle Cleanup | `QR_PhysicsCore_CollectDebugColliders`, `QR_PhysicsCore_BuildChunkDebugCollider` (`QR_RASTERIZED_GEOMETRY_STATE_FORCE_LINE_LIST`), `QR_PhysicsCore_ClearDynamic`, `QR_PhysicsCore_ClearRagdollsOnly`, `QR_PhysicsCore_GetStats` | Debug collider line segments & `qr_physics_stats_t` (for `PROF-07`) | Call `QR_PhysicsCore_ClearRagdollsOnly` when user disables ragdolls while keeping chunks alive, and `QR_PhysicsCore_ClearDynamic` on map change/`vid_restart`. (`QR_PhysicsCore_CreateTestBoxBody`, `QR_PhysicsCore_GetTestBodyState`, `QR_PhysicsCore_DestroyTestBody` are unit-test-only helpers.) | `Optional` | Collision wireframe cvar draws live ragdoll capsules, chunk hulls, and kinematic doors; map resets leak zero bodies. |
| `PHYS-13` | Consistent Enable-Cvar Gating & 100% Expansion Module Parity | Check physics enable cvar (`rt_ragdoll` / `r_qrayPhysics`) at **every** physics entry point; wire **ALL** game modules/expansions (`neo/game` **AND** `neo/d3xp`, `id1` + `hipnotic`/`rogue`, SP + MP) | Zero unguarded calls when disabled; identical behavior in expansions | Guard `QR_PhysicsCore_ApplyHitRay`, `QR_PhysicsCore_ApplyExplosion*`, `QR_PhysicsCore_GetRagdollPartWorldPos`, `QR_PhysicsCore_Step`, and chunk uploads under the enable cvar; **automatic FAIL** if an expansion module in the same repository (`neo/d3xp`, mission pack DLL) is left unwired! | `Required` | Disabling physics cleanly bypasses all Jolt hooks; playing expansion campaigns has 100% identical ragdoll/dismemberment behavior. |
| `PHYS-14` | Save/Load Snapshot Serialization (Ragdolls, Meat Caps & Chunks) | `QR_PhysicsCore_SerializeState`, `QR_PhysicsCore_FreeSnapshot`, `QR_PhysicsCore_DeserializeState` (`qr_physics_resolved_model_t`) | Engine-agnostic binary snapshot preserving active/sleeping ragdolls, severed meshes, meat caps, and dynamic/frozen chunks | Always free the returned buffer via `QR_PhysicsCore_FreeSnapshot`. Deserialization is transactional: it validates magic, version, bounds, and bone indices before clearing live dynamic state, registers restored ragdolls for lookup, and inserts restored frozen chunks into the spatial wake grid. | `Optional` | Quickload and cold save loads preserve intact/severed ragdolls, bloody meat caps, and resting/moving chunks without corrupting live state on invalid blobs. |
| `PHYS-15` | Level Rigid Bodies, Kinematic Actors & Fixed-Step Simulation | `QR_PhysicsCore_CreateRigidBody`, `QR_PhysicsCore_DestroyRigidBody`, `QR_PhysicsCore_ClearRigidBodies`, `QR_PhysicsCore_SetRigidBodyPose`, `QR_PhysicsCore_MoveRigidBodyKinematic`, `QR_PhysicsCore_SetRigidBodyVelocity`, `QR_PhysicsCore_SetRigidBodyMotion`, `QR_PhysicsCore_SetRigidBodyGravityFactor`, `QR_PhysicsCore_SetRigidBodyCollisionEnabled`, `QR_PhysicsCore_SetRigidBodySleeping`, `QR_PhysicsCore_SetRigidBodyLiquid`, `QR_PhysicsCore_ApplyRigidBodyImpulse`, `QR_PhysicsCore_ApplyRigidBodyForce`, `QR_PhysicsCore_SyncKinematicActors`, `QR_PhysicsCore_WakeBodiesInBox`, `QR_PhysicsCore_StepFixed` | `QR_PhysicsCore_GetRigidBodyState`, `QR_PhysicsCore_PopRigidBodyContact` | Create dynamic/kinematic convex-hull or box rigid bodies for level props, barrels, items, and shards; sync live actor capsules via `QR_PhysicsCore_SyncKinematicActors`; step with `QR_PhysicsCore_StepFixed` (when game-driven) and drain `QR_PhysicsCore_PopRigidBodyContact` every tic. | `Optional` | Level props collide with world geometry, doors, actors, and weapons with stable resting/sleeping behavior and zero contact leaks. |

## 4. Copy-Paste Minimal Wiring Snippets

### Complete `QR_PhysicsCore_InitEx` + Post-Death `QR_PhysicsCore_ApplyHitRay` & Per-Frame Queue Drains

```cpp
// 1. Startup initialization with real gameplay callbacks (NEVER pass nullptr callbacks!)
qr_physics_init_t physCfg = {};
physCfg.meters_per_unit = kMetersPerUnit; // e.g. 0.025f (40 u/m) or 0.0254f (Doom 3 inches)
physCfg.default_explosion_weapon_class = MY_WPN_ROCKET;
physCfg.weapon_impulse_scale = MyWeaponImpulseScaleCallback;
physCfg.compute_sever_count  = MyComputeSeverCountCallback;
physCfg.classify_hit         = MyClassifyHitCallback; // returns QR_PHYSICS_HIT_HEAVY_SEVER | WALL_PIN | EXPLOSION
QR_DismemberPresets_Init();
QR_PhysicsCore_InitEx(&physCfg);

// 2. Shooting lying corpses (REAL weapon_class, damage, cut_seed, and allow_dismember = 1!)
if (IsQrayPhysicsEnabled())
{
    qr_physics_hit_ray_desc_t ray = {};
    VectorCopy(traceStartQu, ray.start_qu);
    VectorCopy(traceEndQu, ray.end_qu);
    ray.weapon_class = hitWeaponClass;
    ray.damage = hitDamage;
    ray.has_quad = playerHasQuadOrBerserk ? 1 : 0;
    ray.allow_dismember = IsQrayDismemberEnabled() ? 1 : 0; // NEVER hardcode 0!
    ray.cut_seed = NextDeterministicCutSeed();
    ray.impulse_scale = cvarImpulseScale;

    qr_physics_hit_ray_out_t out = {};
    if (QR_PhysicsCore_ApplyHitRay(&ray, &out))
    {
        for (int k = 0; k < out.num_retired_ents; ++k)
        {
            HideGibbedCorpseEntity(out.retired_ents[k]);
        }
        SpawnBloodImpact(out.hit_pos_qu, out.severed != 0);
    }
}

// 3. Per-frame step & MANDATORY drain of all 3 output queues:
if (IsQrayPhysicsEnabled() && frameDt > 0.0f && !isGamePaused)
{
    SyncAllMovingDoorsAndLifts(frameDt); // QR_PhysicsCore_HasKinematicBrush + QR_PhysicsCore_SyncKinematicBrushes
    QR_PhysicsCore_Step(std::min(frameDt, 0.05f));

    qr_wall_pin_event_t pinEv = {};
    while (QR_PhysicsCore_PopWallPinEvent(&pinEv))     HandleWallPinNailAndBleed(pinEv);

    qr_ragdoll_crush_t crushEv = {};
    while (QR_PhysicsCore_PopCrushedRagdoll(&crushEv)) HideAndGoreCrushedCorpse(crushEv);

    qr_chunk_impact_t impEv = {};
    while (QR_PhysicsCore_PopChunkImpact(&impEv))      PlayChunkBounceSoundAndStain(impEv);
}
```

## 5. Critical Invariants, Forbidden Shortcuts & No-Op Fields

- **FORBIDDEN:** Abbreviating `QR_PhysicsCore_*` names or calling internal `QR_MeshCut_*` functions directly from gameplay code.
- **FORBIDDEN:** Including water, slime, lava, or breakable/pass-through glass triangles in `QR_PhysicsCore_SetWorldMesh`.
- **FORBIDDEN:** Calling `QR_PhysicsCore_ApplyHitRay` with `weapon_class = 0`, `allow_dismember = 0`, or `cut_seed = 0`, or omitting `QR_PhysicsCore_ApplyExplosionEx` / `QR_PhysicsCore_ApplyExplosion` on grenade/rocket/barrel blasts.
- **FORBIDDEN:** Setting `prev_entity_mat12 = curr_entity_mat12` or hardcoding hit coordinates to entity bounding-box center on `QR_PhysicsCore_SpawnRagdoll` / `QR_PhysicsCore_SpawnDismemberedChunks`.
- **FORBIDDEN:** Rendering only dynamic chunks (`QR_PhysicsCore_GetChunkRender`) while ignoring frozen chunks (`QR_PhysicsCore_GetFrozenChunkRender`), or rendering a severed ragdoll without `QR_PhysicsCore_GetSeveredRagdollCap`.
- **FORBIDDEN:** Wiring base game code (`neo/game`) while leaving expansion modules (`neo/d3xp`, mission packs) untouched.

## 6. Reference Host Files & Cross-Engine Notes

- **Reference host (Quake / id Tech 1):** See `Quake/sv_gibs.c`, `Quake/qr_physics_host.c`, `Quake/qr_monster_rules.c`, `Quake/r_alias.c`, `Quake/r_pinned_nails.c`, `tests/physics_world_tests.cpp`, and `tests/rig_loader_tests.cpp`.
- **Tuned adaptation example:** [../examples/ragdoll-and-dismemberment.md](../examples/ragdoll-and-dismemberment.md) (exact callbacks, Jolt constants, mass tiers, queue drains, and corpse interaction).
- **Cross-engine adaptations:**
  - **id Tech 4 (Doom 3 + Resurrection of Evil):** Wire **both** `neo/game` and `neo/d3xp`; exclude `CONTENTS_WATER` / translucent glass / shadow hulls from `QR_PhysicsCore_SetWorldMesh`; sync `idDoor` / `idPlat` / `idMover` brushes via `QR_PhysicsCore_SyncKinematicBrushes`; capture pre-death live MD5 pose + previous frame entity matrix + accumulated shotgun pellet impulse + Berserk flag (`has_quad`); replace zero-stub `idAF::ApplyImpulse` with full `QR_PhysicsCore_ApplyHitRay` (`allow_dismember = 1`) and hook `RadiusDamage` to `QR_PhysicsCore_ApplyExplosionEx`; guard `QR_PhysicsCore_GetRagdollPartWorldPos` head attachment under `r_qrayPhysics`.

## 7. Agent Audit Template

Evaluate every row in Section 3 against the target host codebase and assign exactly one status per ID (every `PASS` MUST cite exact `file:line` evidence across **all** game/expansion modules):
- **`PASS`**: All SDK inputs use real non-stub gameplay data, all 3 event queues are drained, severed caps + frozen chunks render, water/glass are excluded from world collision, and all expansions are wired.
- **`PARTIAL`**: Core call exists, but water/glass filtering, kinematic doors, frozen chunks, cvar guards, or expansion modules (`d3xp`) are incomplete.
- **`STUB`**: `QR_PhysicsCore_ApplyHitRay` called with `allow_dismember = 0` / `weapon_class = 0`, `prev_entity_mat12 == curr_entity_mat12`, or hit point hardcoded to entity center.
- **`MISSING`**: Subsystem hook is absent (e.g., no `QR_PhysicsCore_ApplyExplosionEx`, no `QR_PhysicsCore_SyncKinematicBrushes`, no `QR_PhysicsCore_SetRagdollLiquid`).
- **`N/A`**: Explicitly inapplicable (`Conditional` / `Optional` rows, or host compiled with `QR_BUILD_PHYSICS=OFF`).

```markdown
| ID | Status | Host Files / Symbols (`file:line`) | Gap / Evidence |
|---|---|---|---|
| `PHYS-00` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `PHYS-01` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `PHYS-02` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `PHYS-03` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `PHYS-04` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `PHYS-05` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `PHYS-06` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `PHYS-07` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `PHYS-08` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `PHYS-09` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `PHYS-10` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `PHYS-11` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `PHYS-12` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `PHYS-13` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `PHYS-14` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `PHYS-15` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
```
