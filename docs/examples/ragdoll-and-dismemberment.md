# Reference Example: Ragdoll Physics, Dismemberment & Wall-Pinning

> **Normative contract:** [../features/physics-and-dismemberment.md](../features/physics-and-dismemberment.md) | **Overview:** [README.md](README.md) | **Host references:** `Quake/qr_physics_host.c`, `Quake/qr_monster_rules.c`, `Quake/sv_gibs.c`, `Quake/r_alias.c`, `Quake/r_pinned_nails.c`, `Quake/cl_tent.c`

In `QuakeRaySDK`, all JoltPhysics simulation, CPU linear-blend skinning, bounded-plane/bone-weighted mesh slicing with textured meat caps (`QR_MeshCut_*`), chunk freezing, and wall-pin constraints live inside the SDK (`qray::physics`). **Host engines never call `QR_MeshCut_*` directly.** The host supplies rigs, presets, filtered world/mover collision meshes, real combat damage/death hooks, per-frame queue drains, and geometry rendering.

---

## 1. Initialization & Gameplay Callbacks

Call `QR_DismemberPresets_Init()` followed by `QR_PhysicsCore_InitEx(&cfg)` once at engine startup (`Quake/qr_physics_host.c`, `Quake/qr_monster_rules.c`).

> **Critical:** Never call bare `QR_PhysicsCore_Init` or leave `classify_hit == nullptr`; omitting `classify_hit` disables heavy severing and wall-pinning.

### QuakeRay `qr_physics_config_t` Setup

- `meters_per_unit`: `0.025f` (`40 QU = 1 m`; e.g., use `0.0254f` for Doom 3 inches).
- `default_explosion_weapon_class`: rocket launcher class.
- `weapon_impulse_scale(weapon_class)`:
  - Shotgun: `0.375f`
  - Super Shotgun: `0.75f`
  - All other weapons: `1.0f`
- `compute_sever_count(weapon_class, damage, cut_seed, is_large, has_quad, remaining_parts)`:
  - Large monsters (`is_large != 0`): `has_quad ? 2 : 1` part (clamped to `remaining_parts`).
  - Lightning weapon: all `remaining_parts`.
  - Axe / Shotgun / Nailgun / Super Nailgun: `1..1`.
  - Super Shotgun: `2..3` (interpolated across `damage = 20..60` plus `cut_seed` fractional jitter).
  - Rocket / Grenade / Explosive: `3..5` (interpolated across `damage = 40..140` plus `cut_seed` fractional jitter).
- `classify_hit(weapon_class, damage, has_quad)`:
  - Super Nailgun -> `QR_PHYSICS_HIT_WALL_PIN`
  - Rocket / Grenade / Explosive -> `QR_PHYSICS_HIT_EXPLOSION | QR_PHYSICS_HIT_HEAVY_SEVER`
  - Super Shotgun (`damage >= 20`), Lightning (`damage >= 18`), Quad/Berserk (`damage >= 20`), or any hit with `damage >= 35` -> `QR_PHYSICS_HIT_HEAVY_SEVER`

### SDK Internal Jolt Tuning (`Source/Physics/PhysicsInternal.hpp`)

For cross-engine consistency, note the built-in SDK tuning constants applied on top of your host callbacks:

| Constant | Value |
|---|---|
| `kExplosionImpulseScale` | `2.0f` |
| `kHitAngularImpulseScale` | `2.0f` |
| `kJointFrictionScale` | `0.071875f` |
| `kJointAngleScale` | `2.0f` |
| `kRagdollLinearDamping` | `0.25f` |
| `kRagdollAngularDamping` | `1.0f` |

### Monster Mass Tiers & Exclusions (`Quake/qr_monster_rules.c`)

| Tier | Example Archetypes | Total Mass | Wall-Pin Allowed? |
|---|---|---|---|
| Small | Dog, fish, soldier/grunt, spawn, spider | `35 kg` | Yes (non-boss) |
| Medium | Default humanoid monsters | `75 kg` | Yes (non-boss) |
| Large | Shambler, Shalrath/Vore, Ogre, Hell Knight, Fiend/Demon, Golem | `150 kg` | **No** (`allow_wall_pin = 0`) |
| Excluded bosses | Chthon, Shub-Niggurath, Armagon, Dragon, Overlord, `bossflag != 0` | Excluded | **No** |

Custom rules and exclusions are loaded from `qray.physics.yaml` (and `gfx/qray.physics.yaml`).

---

## 2. Rig Loading, Presets & World Collision Filtering

1. **Rigs:**
   - **Skeletal models (`.md5mesh` / glTF):** build at runtime with `QR_Rig_BuildFromMD5` (`Quake/gl_model.c`).
   - **Vertex-morph models (`.mdl` / `.md2` / `.md3`):** bake offline with `qrig_baker` into `.qrig`, then validate at load with `QR_Rig_ComputeTopologyHash` and `QR_Rig_Deserialize`.
   - Call `QR_Rig_ApplyDefaultPartRules(rig)` plus any game-specific rules (e.g., keeping a Shambler's head non-severable) and mark death frames in `rig->pose_is_death[]` using `QR_Rig_IsDeathFrameName`.
2. **Dismemberment presets:** On map load call `QR_DismemberPresets_Clear()`, then `QR_DismemberPresets_LoadYamlBuffer` for base game (`scope = 0`) first and active mod (`scope = 1`) second so mod overrides win.
3. **Static world mesh (`QR_PhysicsCore_SetWorldMesh`):** Build a clean solid triangle mesh with deduplicated vertices and collinear T-junctions stripped, oriented along each face's outward normal.
   - **Mandatory exclusions:** sky (`SURF_DRAWSKY`), **all water/slime/lava surfaces (`SURF_DRAWTURB`)**, breakable or pass-through glass, `*trigger*` brushes, and clip hulls. Leaving liquid surfaces in the mesh causes ragdolls and chunks to bounce off water pools like concrete.

---

## 3. Hit Accumulation, Live Pose Cache & 3-Way Kill Planner

1. **Server / Game-DLL damage tracking (`Quake/sv_gibs.c`):**
   - Capture the **actual world impact coordinate `hit_pos_qu`** (from trace or projectile origin clamped to the target AABB — **never hardcode the entity center**), normalized `hit_dir`, `damage`, `weapon_class`, `has_quad` (Quad Damage / Berserk), `is_direct_hit`, `is_explosion`, and a deterministic `cut_seed`.
   - Aggregate multi-pellet shotgun hits on the same target within `0.02 s`, weighting `hit_pos_qu` and `hit_dir` by per-pellet damage.
2. **Pre-death live pose & inertia cache (client-side, every frame while alive):**
   - Record `live_pose1`, `live_pose2`, `live_blend`, and `live_ent_mat12` while `!rig->pose_is_death[pose2]`.
   - Record `prev_entity_mat12` and real `entity_dt = clamp(cl.time - hist.time, 0.016f, 0.10f)`.
   - **Avoid two classic bugs:** (a) never spawn from death-animation frame 0 (causes visible snapping), and (b) never pass `prev_entity_mat12 == curr_entity_mat12` (kills running/leaping momentum).
   - Exception: if spawning from an older cached live snapshot (`spawn_from_snapshot == true`), copy `curr_entity_mat12` into `prev_entity_mat12` with `entity_dt = 0.05f` so you do not fabricate fake velocity from the death-pose transform.
3. **3-way kill outcome (`QR_Monster_ResolveKillDismember`):**
   - **Intact ragdoll (`sever_count == 0`):** clamp overkill `health` to `-1` (suppressing native engine gibs) and spawn via `QR_PhysicsCore_SpawnRagdoll(&desc)`.
   - **Partial sever (`0 < sever_count < total_non_torso`):** clamp `health` to `-1`, set `desc.sever_closest_limb = sever_count` in `QR_PhysicsCore_SpawnRagdoll(&desc)` (SDK slices nearest limb(s), spawns chunks, and builds the meat cap), spawn blood burst (`count = 48`), and play gore audio.
   - **Full dismemberment (`sever_count >= total_non_torso`):** hide the entity and call `QR_PhysicsCore_SpawnDismemberedChunks(&desc)`; if it returns `<= 0`, fall back to intact `QR_PhysicsCore_SpawnRagdoll(&desc)`.
   - Bind `meat_uv_box = {0.14f, 0.25f, 0.36f, 0.75f}` and resolve the host meat texture (`progs/gib3.mdl` -> `progs/zom_gib.mdl` -> `progs/gib1.mdl` in Quake).

---

## 4. Per-Frame Step, Mandatory Queue Drains & Rendering

Execute in this order each frame (`Quake/qr_physics_host.c`, `Quake/r_alias.c`):

1. **Environment & cluster sync:**
   - For every active ragdoll (`pelvis_world_qu`) and dynamic chunk (`curr_pos_qu`), test host liquid contents and update `QR_PhysicsCore_SetRagdollLiquid`, `QR_PhysicsCore_SetRagdollCluster`, and `QR_PhysicsCore_SetChunkEnv`.
   - For every awake, non-weapon dynamic chunk younger than `2.2 s` that moved at least `0.0375 m` (`1.5 QU`, `distSq >= 2.25f`), emit a blood trail (`R_GpuParticles_SpawnGibTrail`).
2. **Kinematic movers:** Sync every active moving brush (`*1..*N` doors, lifts, platforms) via `QR_PhysicsCore_SyncKinematicBrushes`. Supply triangle mesh buffers only when `QR_PhysicsCore_HasKinematicBrush(key) == 0`.
3. **Physics step & mandatory queue drains (skip when paused / frozen):**
   - Call `QR_PhysicsCore_Step(min(dt, 0.05f))`.
   - **Drain `QR_PhysicsCore_PopWallPinEvent(&ev)`:**
     - Move the dead server edict origin to `ev.pin_anchor_qu`.
     - Attach a permanent 3D nail + `DYNAMIC_ONLY` blood-nail wound decal (`R_PinnedNails_AddPermanentWallPin`).
     - Play `weapons/tink1.wav` (`vol = 0.55`) and `zombie/z_hit.wav` (`vol = 0.70`).
     - Emit a blood splash at `ev.pin_anchor_qu + 0.0375 m * ev.wall_normal` (`1.5 QU`, `count = 18`).
     - Start a timed wall-pin bleeding stream lasting `clamp(ev.bleed_duration_sec, 1.0f, 3.0f)` seconds, emitting `3 + int(remainingFrac * 5.0f)` drops every `0.055..0.095 s` via `R_GpuParticles_SpawnBloodStream`.
     - Guard entity retirement with `QR_PhysicsCore_IsRagdollWallPinned(entnum)` so PVS culling does not drop pinned corpses.
   - **Drain `QR_PhysicsCore_PopCrushedRagdoll(&crush)`:** hide the corpse (`crushed_hidden = 1`), spawn blood (`count = 48` at `pos + 0.20 m Z`), and play crush/gib audio.
   - **Drain `QR_PhysicsCore_PopChunkImpact(&imp)`:** play up to the **3 fastest impacts per frame** (`weapons/tink1.wav` for weapon props; `zombie/z_miss.wav` / `zombie/z_fall.wav` for flesh). Scale volume across speed `1.35..8.0 m/s`, bounce index (`1.0 / 0.68 / 0.45`), and submerged state (`0.55` in liquid).
4. **Skinning & chunk updates:** Call `QR_PhysicsCore_UpdateRagdollsSkinning(max_active = 32)` and `QR_PhysicsCore_UpdateChunks(dt, max_chunks = 96)`.
5. **Render ragdolls:**
   - Query `QR_Ragdoll_GetRenderState`. When `is_severed != 0`, upload **every** surface `0 .. QR_PhysicsCore_GetSeveredRagdollSurfaceCount - 1` via `QR_PhysicsCore_GetSeveredRagdollSurface` **and** the wound stump via `QR_PhysicsCore_GetSeveredRagdollCap` bound to the meat texture with `QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT`.
6. **Render chunks:** Upload **both** dynamic chunks (`QR_PhysicsCore_GetChunkRender`) **and** frozen/sleeping chunks (`QR_PhysicsCore_GetFrozenChunkRender`) plus each chunk's `meat_cap` — omitting frozen chunks causes severed limbs to disappear ~2 seconds after coming to rest.

---

## 5. Post-Death Corpse Shooting, Explosions & Beam Sweeps

- **Direct hits (`QR_PhysicsCore_ApplyHitRay`):** Always pass real `weapon_class`, `damage`, `has_quad`, `cut_seed`, and `allow_dismember = 1`.
  - If `retired_count > 0`: hide every retired entity and play gore audio.
  - Else if `severed != 0`: emit blood burst (`count = 48`) and limb-sever sound (`vol = 0.75`).
  - Else: emit blood burst (`count = 10` nailgun, `18` super nailgun, `14` other).
- **Explosions (`QR_PhysicsCore_WakeRagdollsInBox` + `QR_PhysicsCore_ApplyExplosionEx`):**
  - Default blast radius: `5.5 m` (`220 QU`) for standard explosions, `6.0 m` (`240 QU`) for tarbaby explosions, default damage `120.0` (overridden by server explosion hint when available within `1.2 m / 48 QU` and `0.25 s`).
  - Hide every entity in `retired_ents`, and at each `sever_pos[i]` spawn blood (`count = 48`) plus limb-sever audio (`vol = 0.75`).
- **Continuous beams (`QR_PhysicsCore_SweepRagdolls`):** Sweep with radius `0.1125 m` (`4.5 QU`) to truncate lightning beams on corpses and spawn lightning impact sparks at `rag_hit` (`Quake/cl_tent.c`).
