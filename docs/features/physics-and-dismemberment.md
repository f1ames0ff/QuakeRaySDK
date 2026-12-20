# Feature Checklist: Jolt Ragdoll Physics, Dismemberment & Wall-Pinning

> **Parent Guide:** [../agent-integration-guide.md](../agent-integration-guide.md) | **API Headers:** `Include/qray/physics.h`, `Include/qray/rig.h`, `Include/qray/rig_baker.h`, `Include/qray/dismember_preset.h`, `Include/qray/mesh_cut.h` | **SDK Scope:** `qray::dismember` + `qray::physics` (`QR_BUILD_DISMEMBER=ON`, `QR_BUILD_PHYSICS=ON`, JoltPhysics) | **SDK Version:** `0.94.0` (`QR_API_VERSION 1.12.0000`)

## 1. Scope & Applicability

- **What this feature provides:** Skeletal/baked ragdoll physics (`<= 64` articulated Jolt ragdolls with CPU LBS skinning), bounded-plane and bone-based mesh slicing with meat caps (`<= 96` dynamic chunks + frozen/static promotion), weapon detachment, progressive post-death dismemberment (`ApplyHitRay` / `ApplyExplosion`), wall-pinning with nails and blood streams, kinematic door/lift crushing, underwater slow-sinking, and debug collision wireframes (`v0.91.0`).
- **Applies to:** Host engines integrating `qray::dismember` and `qray::physics` (id Tech 1, id Tech 2, GoldSrc, id Tech 3, id Tech 4 / Doom 3, or custom hosts).
- **Mandatory vs. optional rule:** Once Jolt physics/dismemberment is enabled on a host, world collision filtering, live spawn pose + velocity inertia, severed/meat-cap rendering, chunk freezing/impacts, corpse hit-ray/explosion wiring, consistent enable-flag gating, and all expansion game modules are `Required`; door/lift kinematics and liquid slow-sinking are `Conditional`; wall-pinning and debug wireframes are `Optional`.

## 2. Lifecycle & Call Order

```text
[Startup & Map Load]
  QR_DismemberPresets_Init -> QR_PhysicsCore_InitEx(&cfg)  -- wire real callbacks + meters_per_unit!
  -> Load rigs (QR_Rig_BuildFromMD5 or QR_Rig_Deserialize / QR_RigBaker_Bake) & qray.dismember.yaml presets
  -> QR_PhysicsCore_SetWorldMesh(&worldMesh)               -- STRICTLY filter sky/liquid/glass/triggers out!

[Combat & Kill Time (Server / Game Hooks)]
  Accumulate per-hit weapon_class, hit_pos_qu, hit_dir, damage (sum pellets!), multiplier, is_explosion
  -> Decide 3-way kill mode (intact ragdoll / partial sever + ragdoll / full chunks):
       - Intact / Partial: clamp overkill to -1 so native gibs don't fire; queue kill + impulse
       - Full Chunks: suppress native gibs, hide entity, call QR_PhysicsCore_SpawnDismemberedChunks (+ fallback!)

[Per Frame (Client / Renderer Step)]
  While entity is alive: cache last live pose (!pose_is_death) + previous frame transform & dt!
  -> Spawn waiting ragdolls from LAST LIVE POSE + distinct prev_entity_mat12 + real entity_dt
  -> Update per-entity liquid & cluster: SetRagdollLiquid, SetRagdollCluster, SetChunkEnv
  -> Sync moving doors/lifts: QR_PhysicsCore_SyncKinematicBrushes(..., dt)
  -> Tick Jolt (when unpaused): QR_PhysicsCore_Step(dt <= 0.05) -> UpdateRagdollsSkinning -> UpdateChunks
  -> DRAIN ALL OUTPUT QUEUES EVERY FRAME: PopCrushedRagdoll, PopWallPinEvent, PopChunkImpact
  -> Render ragdolls (incl. GetSeveredRagdollSurface* + GetSeveredRagdollCap!) + attached heads (GetRagdollPartWorldPos)
  -> Render dynamic + frozen chunks (GetChunkRender + GetFrozenChunkRender + instancedMeshKey / StaticPromote)
  -> Optional: CollectDebugColliders wireframe pass

[Shutdown / Map Unload]
  QR_PhysicsCore_SetWorldMesh(nullptr) -> QR_DismemberPresets_Shutdown -> QR_PhysicsCore_Shutdown
```

## 3. Host Implementation Contract Matrix

| ID | Sub-Feature / Behavior | SDK Inputs (Calls & Non-Zero Fields) | SDK Outputs (Drains / Queries) | Host Responsibilities & Common Stub Traps | Tier | Verification Criterion |
|---|---|---|---|---|---|---|
| `PHYS-01` | Initialization & Host Gameplay Callbacks | `QR_PhysicsCore_InitEx(&cfg)` (`meters_per_unit`, `default_explosion_weapon_class`, non-null `weapon_impulse_scale`, `compute_sever_count`, `classify_hit` returning `QR_PHYSICS_HIT_{HEAVY_SEVER,EXPLOSION,WALL_PIN}`), `QR_PhysicsCore_SetDismemberEnabled` | Clean Jolt world init | Never call bare `QR_PhysicsCore_Init()` or pass `nullptr` callbacks if weapon-specific sever counts/heavy sever/wall-pin matter; zeroed `classify_hit` silently breaks heavy-sever and wall-pinning! Call `QR_PhysicsCore_Shutdown` cleanly. | `Required` | Shotgun, nailgun, rocket, and lightning produce distinct impulses, sever counts, and hit classifications. |
| `PHYS-02` | Rig Loading, Baking & Dismemberment Presets | `QR_Rig_BuildFromMD5` (skeletal) or `QR_Rig_Deserialize` / `QR_RigBaker_Bake` (morph), `QR_Rig_ApplyDefaultPartRules` + host rules, `pose_is_death[]` tagging; `QR_DismemberPresets_{Init,LoadYamlBuffer,Find}` | `qr_rig_t`, `qr_dismember_preset_t` | Verify `mesh_topology_hash` + `num_vbo_verts`; populate `pose_is_death[]` (`QR_Rig_IsDeathFrameName`) accurately; load BOTH base-game and active-mod `qray.dismember.yaml` overrides (no duplicate sidecars); preserve host exclusions (e.g., Shambler unseverable head). | `Required` | All monster rigs load cleanly, authored YAML cut planes apply per mod, and death animations are flagged reliably. |
| `PHYS-03` | Static World Mesh & Non-Solid Surface Exclusion | `QR_PhysicsCore_SetWorldMesh(&mesh)` on map load (`NULL` on unload), host world units | Static `NON_MOVING` `JPH::MeshShape` | **Critical surface-filter trap:** filter OUT sky, decals/overlays, triggers, clip/monsterclip/areaportal non-solid surfaces, **WATER/SLIME/LAVA liquid surfaces**, and **breakable/pass-through glass** before building `qr_mesh_desc_t`! Including water or glass makes ragdolls/chunks bounce off water pools like concrete! | `Required` | Corpses and gibs fall INTO water pools cleanly, never float on sky/triggers, and never bounce off breakable/invisible barriers. |
| `PHYS-04` | Kinematic Doors/Lifts & Crushing | `QR_PhysicsCore_SyncKinematicBrushes(brushes, count, dt)` every frame (provide `mesh` only when `QR_PhysicsCore_HasKinematicBrush(key) == 0`), `QR_PhysicsCore_WakeRagdollsInBox` | **MUST DRAIN:** `QR_PhysicsCore_PopCrushedRagdoll` every frame! | Collect ALL active moving doors, plats, trains, and rotators every frame; when `PopCrushedRagdoll` fires, hide/retire the crushed game entity, spawn blood bursts, and play gore sound; skipping kinematic sync leaves corpses floating in closed doorways with zero crushing. | `Conditional` | Ragdolls and chunks ride moving lifts smoothly, wake when lifts move, and crush into gibs when pinned under closing doors. |
| `PHYS-05` | Damage Capture, Gib Thresholds & 3-Way Kill Planner | Capture real `hit_pos_qu`, `hit_dir`, `damage`, `weapon_class`, `has_quad` (Quad/Berserk), `is_direct_hit`, `is_explosion`, deterministic `cut_seed`; feed `QR_PhysicsCore_SpawnRagdoll` / `SpawnDismemberedChunks` | 3-way kill outcome (intact / partial / full chunks) | Accumulate multi-pellet shotgun hits in the same tick; capture real impact coordinates (NEVER hardcode entity center!); map host damage-doublers (`Quad`/`Berserk`) to `has_quad`; clamp overkill (`health = -1`) ONLY for intact-forced/`nogib` and partial-sever kills so native engine gibs don't conflict; fall back to intact ragdoll if chunk slicing yields `0` pieces. | `Required` | Killing blows sever limbs closest to the real impact point, shotgun blasts aggregate, bosses respect `nogib`, and intact/partial/full modes never double-spawn engine gibs. |
| `PHYS-06` | Last Live Spawn Pose & Velocity Inertia | Track per-entity last live pose (`!pose_is_death`) + previous-frame `prev_entity_mat12` & real `entity_dt`; feed `pose1/pose2/blend`, `curr_entity_mat12`, `prev_entity_mat12`, `entity_dt` | Natural collapse preserving momentum | **Two giant stub traps:** (1) Passing the death animation pose at `StartRagdoll` instead of rewinding to the last live pose makes corpses snap/warp unnaturally; (2) Setting `prev_entity_mat12 = curr_entity_mat12` with fixed `entity_dt = 1/60` zeroes out ALL running/leaping momentum! Cover kills outside PVS via server kill pose fallback. | `Required` | Charging/leaping monsters keep flying forward naturally from their live run/leap pose on the death frame without warping into a canned pose. |
| `PHYS-07` | Ragdoll Simulation, Severed Caps & Head Attachment | `QR_PhysicsCore_Step(dt <= 0.05)` (paused when game/PhotoCam/Observer frozen), `QR_PhysicsCore_UpdateRagdollsSkinning(<= 64)`, `QR_PhysicsCore_RetireRagdoll` | `QR_PhysicsCore_GetRagdollRender`, `GetSeveredRagdollSurfaceCount`/`Surface`, `GetSeveredRagdollCap`, `GetRagdollPartWorldPos` | When `is_severed != 0`, render **ALL** severed surfaces (`0..surfCount-1`) AND `GetSeveredRagdollCap` with the host meat texture + `meat_uv_box` (rendering only raw model surfaces hides cuts and exposes hollow backsides!); drive separately attached head/accessory models from `GetRagdollPartWorldPos`; retire entities on respawn/despawn/model swap. | `Required` | Active ragdolls deform smoothly, missing limbs show clean capped meat stumps, detached head entities align properly, and pause freezes physics cleanly. |
| `PHYS-08` | Chunks, Detached Weapons, Impacts & Freezing | `QR_PhysicsCore_SpawnDismemberedChunks`, `QR_PhysicsCore_SpawnDetachedWeaponsOnly`, `QR_PhysicsCore_UpdateChunks(dt, <= 96)`, `SetFrozenChunkCluster`, `PromoteFrozenChunksToStatic` | `GetChunkRender`, `GetFrozenChunkRender`, **MUST DRAIN:** `PopChunkImpact` every frame | Render **BOTH** dynamic (`GetChunkRender`) AND frozen (`GetFrozenChunkRender`, resolving `cluster` + instanced/static keys) chunks — forgetting frozen chunks makes resting gibs vanish after settling! Drain `PopChunkImpact` for flesh/metal bounce sounds. Drop/extract weapons cleanly (either via `ExtractDetachedWeapons` or explicit documented host `DropItems`). | `Required` | Full gib explosions scatter capped limbs/weapons, chunks bounce with flesh/tink audio, and settled gibs remain rendered cleanly without per-frame BLAS churn. |
| `PHYS-09` | Post-Death Corpse Shooting & Explosions | Wire ALL hitscan/projectile/melee hits to `QR_PhysicsCore_ApplyHitRay` with REAL `weapon_class`, `damage`, `has_quad`, `cut_seed`, **`allow_dismember = 1`**; wire ALL blasts to `QR_PhysicsCore_ApplyExplosion` / `ApplyExplosionEx` + `WakeRagdollsInBox` | `qr_physics_hit_ray_out_t` / `explosion_out_t` (`retired_ents`, `severed`, `hit_pos_qu`) | **Common stub trap:** calling `ApplyHitRay` with `weapon_class = 0, allow_dismember = 0, cut_seed = 0` disables progressive post-death dismemberment (`>= 20` dmg or heavy hit)! ALWAYS check `out->retired_ents` to hide entities that explode into full chunks, and wire explosions across both projectiles and barrels! | `Required` | Shooting lying corpses with shotgun/rail/axe pushes struck limbs, blows off remaining limbs after damage accumulation, and grenades/rockets launch/gib dead bodies. |
| `PHYS-10` | Wall-Pinning & Persistent Nail/Bleed Feedback | Tag pin weapons (`QR_PHYSICS_HIT_WALL_PIN` in `classify_hit`), pass `allow_wall_pin = 1` on eligible non-boss/non-large spawns | **MUST DRAIN:** `QR_PhysicsCore_PopWallPinEvent` every frame; `IsRagdollWallPinned` | When `PopWallPinEvent` fires: spawn persistent pin/nail visual at `wall_pos_qu`/`pin_dir`, play metallic + flesh hit sounds, start timed blood drip emitter (`bleed_duration_sec`), and update server corpse origin; prevent PVS culling from prematurely retiring `IsRagdollWallPinned(entnum)` corpses! | `Optional` | Super-nail/stake kills pin lightweight monsters against walls with visible nails and dripping blood; pins survive explosions unless shattered. |
| `PHYS-11` | Liquid / Underwater Corpse & Chunk Physics | Host queries BSP/world liquid contents at ragdoll pelvis & chunk positions -> `QR_PhysicsCore_SetRagdollLiquid`, `QR_PhysicsCore_SetRagdollCluster`, `QR_PhysicsCore_SetChunkEnv` | Hydrodynamic drag, buoyancy & tumbling slow-sinking | Query contents for BOTH active ragdolls and active chunks every frame; ensure `PHYS-03` already excluded the water surface from `SetWorldMesh` so corpses actually enter the water volume! | `Conditional` | Corpses and dismembered limbs submerged in water/acid/lava slow down immediately, tumble gently, and sink gradually. |
| `PHYS-12` | Collision Box Wireframe Debug (`v0.91.0`) | `QR_PhysicsCore_CollectDebugColliders` (`QR_PHYS_DEBUG_*` mask) & `QR_PhysicsCore_BuildChunkDebugCollider`, raster draw with `QR_RASTERIZED_GEOMETRY_STATE_FORCE_LINE_LIST` | Capsule/sphere/box/hull/AABB debug segments | Expose or wire cleanly to host collision-debug cvar / editor toggle for live hitbox inspection. | `Optional` | Toggling collision debug draws crisp wireframes matching live ragdoll parts, chunks, and moving door brushes. |
| `PHYS-13` | Consistent Enable-Flag Gating & All Game Modules | Check host physics enable cvar/flag (`rt_ragdoll`, `r_qrayPhysics`, etc.) at EVERY physics call site; mirror wiring across ALL game modules/expansions | Zero stray physics calls when disabled | Guard EVERY entry point (`Step`, `ApplyHitRay`, `ApplyExplosion*`, `GetRagdoll*`, `GetRagdollPartWorldPos`, `SyncKinematicBrushes`, `UploadChunks`) under the enable flag! If the engine ships expansion game modules (e.g., Doom 3 `game` + `d3xp`, Quake `rogue`/`hipnotic`), wire ALL modules — never leave expansion DLLs unpatched! | `Required` | Toggling physics off stops all simulation/hit-rays cleanly; playing expansions/mission packs has identical physics behavior as the base campaign. |

## 4. Common Partial / Stub Failure Modes

- **`PHYS-03` (Water/Glass Included in `SetWorldMesh`):** Uploading all map surfaces except sky turns water surfaces and breakable glass into rock-solid floors in Jolt (`Doom 3` trap!).
- **`PHYS-05` / `PHYS-06` (Hardcoded Center Hits, `prev == curr` Inertia, Death-Frame Start):** Hardcoding hit position to entity center, omitting `pose_is_death` live-pose history, and passing `prev_entity_mat12 == curr_entity_mat12` with `entity_dt = 1/60` kills directional dismemberment, natural collapse, and running momentum.
- **`PHYS-09` (Stubbed `ApplyHitRay` & Missing `ApplyExplosion`):** Calling `ApplyHitRay` with `weapon_class = 0, allow_dismember = 0` or skipping `ApplyExplosion` turns dead bodies into inert impulse dummies that ignore blasts and never dismember post-mortem.
- **`PHYS-13` (Base Game Only / Missing `d3xp` or Unguarded Call Sites):** Integrating hooks only in `neo/game` while leaving `neo/d3xp` untouched, or calling `ApplyExplosion` / `GetRagdollPartWorldPos` without checking the physics enable cvar.

## 5. Reference Host & Cross-Engine Notes

- **Reference host (Quake / id Tech 1):** See `Quake/sv_gibs.c`, `Quake/qr_physics_host.c`, `Quake/qr_monster_rules.c`, `Quake/r_alias.c`, and `Quake/r_pinned_nails.c` for complete reference coverage of every row `PHYS-01`..`PHYS-13`: QuakeC interception without `progs.dat` edits, pellet accumulation, server kill pose fallback + client live pose cache, water/sky exclusion in `BuildSubmodelMesh`, kinematic door sync + `PopCrushedRagdoll`, wall-pin nails/bleeds, severed cap rendering, frozen chunk static promotion, and liquid content polling.
- **Cross-engine adaptations (id Tech 2 / GoldSrc / id Tech 3 / id Tech 4 / custom):**
  - **id Tech 4 (Doom 3 / RoE):** Must wire BOTH `neo/game` AND `neo/d3xp`; filter water/glass/clip/shadow shaders out of `SetWorldMesh`; add kinematic mover sync (`idMover`/`idDoor`); replace `idAF` zero-stub `ApplyHitRay` with full weapon/seed/`allow_dismember = 1` + wire `ApplyExplosion` + head bone sync gating; capture real `Damage` point/pellet/Berserk context and pre-death pose/previous transform; check engine liquid contents per corpse/chunk.

## 6. Agent Audit Template

Evaluate every row in Section 3 against the target host codebase and assign exactly one status per ID:
- **`PASS`**: All SDK inputs are wired with real non-stub values, all SDK outputs/drains are consumed, and host responsibilities hold across all game modules/expansions.
- **`PARTIAL`**: Core call exists, but one or more fields, surface filters (water/glass), output drains, enable-cvar guards, or expansion modules (`d3xp` etc.) are missing.
- **`STUB`**: API call is present only as a placeholder (e.g., `ApplyHitRay` with `weapon_class = 0, allow_dismember = 0`, `prev_mat == curr_mat`, hardcoded entity center hit point, zeroed callbacks).
- **`MISSING`**: Feature is not wired in the host at all (e.g., `ApplyExplosion`, `SyncKinematicBrushes`, `SetRagdollLiquid`).
- **`N/A`**: Explicitly inapplicable to this engine/game (only valid for `Conditional` / `Optional` rows with justification).

```markdown
| ID | Status | Host Files / Symbols | Gap / Evidence |
|---|---|---|---|
| `PHYS-01` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `PHYS-02` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `PHYS-03` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `PHYS-04` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `PHYS-05` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `PHYS-06` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `PHYS-07` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `PHYS-08` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `PHYS-09` | PASS / PARTIAL / STUB / MISSING | ... | ... |
| `PHYS-10` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `PHYS-11` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `PHYS-12` | PASS / PARTIAL / STUB / MISSING / N/A | ... | ... |
| `PHYS-13` | PASS / PARTIAL / STUB / MISSING | ... | ... |
```
