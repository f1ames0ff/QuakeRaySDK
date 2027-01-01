// Copyright (c) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License along
// with this program; if not, write to the Free Software Foundation, Inc.,
// 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
//

#ifndef QR_PHYSICS_INTERNAL_HPP
#define QR_PHYSICS_INTERNAL_HPP

#include <qray/physics.h>

#include <Jolt/Jolt.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/FixedSizeFreeList.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/JobSystemWithBarrier.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Geometry/AABox.h>
#include <Jolt/Physics/Body/BodyActivationListener.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayer.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include <algorithm>
#include <memory>
#include <vector>

namespace JPH
{
class Body;
class ContactManifold;
} // namespace JPH

namespace qr_phys
{

namespace Tuning
{
/* Game-feel tuning for ragdolls and dismembered chunks. */
constexpr float kExplosionImpulseScale = 2.0f;
constexpr float kHitAngularImpulseScale = 2.0f;
constexpr float kJointFrictionScale = 0.071875f;
constexpr float kJointAngleScale = 2.0f;
constexpr float kRagdollLinearDamping = 0.25f;
constexpr float kRagdollAngularDamping = 1.0f;
} // namespace Tuning

namespace Layers
{
static constexpr JPH::ObjectLayer NON_MOVING = 0;
static constexpr JPH::ObjectLayer KINEMATIC_BRUSH = 1;
static constexpr JPH::ObjectLayer RAGDOLL = 2;
static constexpr JPH::ObjectLayer CHUNKS = 3; /* Phase 2 dismembered chunk layer */
static constexpr JPH::ObjectLayer RIGID_BODY = 4;
static constexpr JPH::ObjectLayer RIGID_DEBRIS = 5;
static constexpr JPH::ObjectLayer KINEMATIC_ACTOR = 6;
static constexpr JPH::ObjectLayer NUM_LAYERS = 7;
} // namespace Layers

namespace BroadPhaseLayers
{
static constexpr JPH::BroadPhaseLayer NON_MOVING (0);
static constexpr JPH::BroadPhaseLayer MOVING (1);
static constexpr JPH::uint NUM_LAYERS = 2;
} // namespace BroadPhaseLayers

struct PhysicsWorldState
{
	bool                               initialized = false;
	qr_physics_config_t                config {};
	float                              meters_per_unit = QR_PHYSICS_DEFAULT_METERS_PER_UNIT;
	float                              units_per_meter = 1.0f / QR_PHYSICS_DEFAULT_METERS_PER_UNIT;
	std::unique_ptr<JPH::TempAllocatorImpl> temp_allocator;
	std::unique_ptr<JPH::JobSystem>         job_system;
	std::unique_ptr<JPH::PhysicsSystem>     physics_system;
	JPH::BodyID                        world_body_id;
	double                             time_accum = 0.0;
};

struct RagdollEnvContact
{
	int      entnum = -1;
	uint32_t rag_body_raw = 0u;
	uint32_t other_body_raw = 0u;
	float    normal_into_rag[3] {};
	float    penetration_m = 0.0f;
	bool     other_is_kinematic = false;
	bool     other_is_moving = false;
};

PhysicsWorldState &GetWorldState ();

inline float MetersPerUnit ()
{
	return GetWorldState ().meters_per_unit;
}

inline float UnitsPerMeter ()
{
	return GetWorldState ().units_per_meter;
}

inline float EvalWeaponImpulseScale (int weapon_class)
{
	const qr_physics_config_t &cfg = GetWorldState ().config;
	return cfg.weapon_impulse_scale ? cfg.weapon_impulse_scale (weapon_class, cfg.user_data) : 1.0f;
}

inline int EvalSeverCount (int weapon_class, float damage, uint32_t cut_seed, int is_large, int has_quad,
                           int remaining_parts)
{
	const qr_physics_config_t &cfg = GetWorldState ().config;
	if (cfg.compute_sever_count)
	{
		return cfg.compute_sever_count (weapon_class, damage, cut_seed, is_large, has_quad, remaining_parts,
		                                cfg.user_data);
	}
	(void)weapon_class;
	(void)cut_seed;
	if (remaining_parts <= 0)
		return 0;
	if (is_large)
		return (damage >= 20.0f) ? 1 : 0;
	const float eff = damage * (has_quad ? 2.0f : 1.0f);
	if (eff >= 90.0f)
		return std::min (remaining_parts, 3);
	if (eff >= 45.0f)
		return std::min (remaining_parts, 2);
	return 1;
}

inline uint32_t EvalHitFlags (int weapon_class, float damage, int has_quad)
{
	const qr_physics_config_t &cfg = GetWorldState ().config;
	if (cfg.classify_hit)
		return cfg.classify_hit (weapon_class, damage, has_quad, cfg.user_data);
	uint32_t flags = QR_PHYSICS_HIT_WALL_PIN;
	if ((has_quad != 0 && damage >= 20.0f) || damage >= 35.0f)
		flags |= QR_PHYSICS_HIT_HEAVY_SEVER;
	return flags;
}
struct DebugColliderCollector;
bool               WorldInternal_BoxTouchesKinematicBrush (const JPH::AABox &box);
void               WorldInternal_WakeBodiesAroundBox (const JPH::AABox &raw_box, uint64_t wake_gen);
void               RigidBodiesInternal_ClearAll ();
void               RigidBodiesInternal_WakeInBox (const JPH::AABox &box);
void               RigidBodiesInternal_BeginSubstepContacts ();
void               RigidBodiesInternal_RecordContact (const JPH::Body &inBody1, const JPH::Body &inBody2,
                                                      const JPH::ContactManifold &inManifold, bool is_added);
void               RigidBodiesInternal_ApplyLiquidForces (float dt);
void               RigidBodiesInternal_ApplyBlast (const qr_physics_explosion_desc_t *desc);
uint32_t           RigidBodiesInternal_CountActive (uint32_t *out_awake, uint32_t *out_sleeping);
bool               RigidBodiesInternal_HasPendingKinematicMove ();
void               RigidBodiesInternal_ClearPendingKinematicMove ();
bool               RigidBodiesInternal_IsPlayerActorBody (uint32_t body_raw);
int                RigidBodiesInternal_FindOtherUserTag (uint32_t body_raw, int *out_is_rb, int *out_is_kin);
void               RigidBodiesInternal_CollectDebugColliders (uint32_t mask, DebugColliderCollector &out);
void               WorldInternal_CollectDebugColliders (uint32_t mask, DebugColliderCollector &out);
void               RagdollInternal_CollectDebugColliders (DebugColliderCollector &out);
void               ChunksInternal_CollectDebugColliders (uint32_t mask, DebugColliderCollector &out);
void               RagdollInternal_ClearAll ();
void               RagdollInternal_WakeInBox (const JPH::AABox &box);
void               RagdollInternal_AdvanceAges (float dt);
void               RagdollInternal_ApplyLiquidForces (float dt);
uint32_t           RagdollInternal_CountActive (uint32_t *out_awake, uint32_t *out_sleeping);
void               RagdollInternal_BeginSubstepContacts ();
void               RagdollInternal_RecordEnvContact (const RagdollEnvContact &c);
void               RagdollInternal_EvaluateCrushes ();
void               RagdollInternal_PreStepWallPins (float dt);
void               RagdollInternal_PostStepWallPins ();
void               RagdollInternal_ApplyBlast (const qr_physics_explosion_desc_t *desc,
                                               qr_physics_explosion_out_t *out, int *io_retired_count);
int                RagdollInternal_Raycast (const float start_qu[3], const float end_qu[3], int *out_entnum,
                                            float out_hit_pos_qu[3]);
int                RagdollInternal_Sweep (const float start_qu[3], const float end_qu[3], float radius_qu,
                                          int ignore_entnum, int *out_entnum, float out_hit_pos_qu[3],
                                          float out_hit_normal[3], float *out_fraction);
int                RagdollInternal_ApplyHitRay (const qr_physics_hit_ray_desc_t *desc,
                                                qr_physics_hit_ray_out_t *out);
void               RagdollInternal_EvalPoseSkinMats (const qr_rig_t &rig, int p1, int p2, float blend,
                                                     const float ent_mat12[12], float *out_world_mats,
                                                     float *out_skin_mats);

struct ChunkSpawnReq
{
	const qr_cut_piece_t       *piece = nullptr;
	const float                *skin_mats12 = nullptr;
	uint32_t                    num_bones = 0u;
	const void                 *model_key = nullptr;
	int                         skinnum = 0;
	float                       mass_kg = 5.0f;
	const float                *base_vel_qu = nullptr;
	const qr_ragdoll_impulse_t *imp = nullptr;
	float                       impulse_scale = 1.0f;
	bool                        is_weapon_prop = false;
	bool                        is_heavy_remnant = false;
	bool                        wall_pinned = false;
};

struct ChunkRawImpact
{
	uint32_t body_raw = 0u;
	float    pos_qu[3] {};
	float    speed_m_s = 0.0f;
};

void               ChunksInternal_ClearAll ();
void               ChunksInternal_WakeInBox (const JPH::AABox &box, uint64_t wake_gen);
void               ChunksInternal_BeginSubstepContacts ();
void               ChunksInternal_RecordImpact (const ChunkRawImpact &c);
void               ChunksInternal_EvaluateImpacts ();
void               ChunksInternal_ApplyLiquidForces (float dt);
uint32_t           ChunksInternal_CountDynamic ();
uint32_t           ChunksInternal_CountActive (uint32_t *out_sleeping);
void               ChunksInternal_ApplyBlast (const float pos_qu[3], float radius_qu, float damage);
int                ChunksInternal_SpawnPiece (const ChunkSpawnReq &req);

struct SavedRagdollBodyState
{
	float pos_m[3] {};
	float rot[4] {0.0f, 0.0f, 0.0f, 1.0f};
	float lin_vel_m[3] {};
	float ang_vel_m[3] {};
};

struct SavedRagdollRecord
{
	const void                        *model_key = nullptr;
	int                                entnum = -1;
	int                                skinnum = 0;
	int                                cluster = 0;
	int                                in_liquid = 0;
	float                              total_mass_kg = 75.0f;
	float                              meat_uv_box[4] {0.14f, 0.25f, 0.36f, 0.75f};
	uint64_t                           disabled_part_mask = 0ull;
	uint64_t                           severed_preset_cut_mask = 0ull;
	uint32_t                           sever_gen = 0u;
	float                              post_death_damage = 0.0f;
	double                             age_sec = 0.0;
	double                             last_sever_age = -10.0;
	bool                               sleeping = false;
	bool                               is_severed = false;
	bool                               limb_severed = false;
	bool                               weapons_extracted = false;
	bool                               is_large = false;
	bool                               allow_post_death_dismember = true;
	uint8_t                            wall_pin_state = 0u;
	uint32_t                           pin_part_idx = 0u;
	float                              pin_part_radius_m = 0.08f;
	float                              pin_flight_sec = 0.0f;
	float                              pin_wall_pos_m[3] {};
	float                              pin_anchor_m[3] {};
	float                              pin_wall_normal[3] {1.0f, 0.0f, 0.0f};
	float                              pin_dir[3] {1.0f, 0.0f, 0.0f};
	float                              pin_local_com_m[3] {};
	uint32_t                           rig_num_parts = 0u;
	std::vector<SavedRagdollBodyState> bodies;
	qr_cut_piece_t                     severed_body {};
};

struct SavedChunkRecord
{
	const void                        *model_key = nullptr;
	int                                skinnum = 0;
	bool                               is_frozen = false;
	float                              pos_m[3] {};
	float                              rot[4] {0.0f, 0.0f, 0.0f, 1.0f};
	float                              lin_vel_m[3] {};
	float                              ang_vel_m[3] {};
	float                              mass_kg = 5.0f;
	double                             age_sec = 0.0;
	float                              settle_sec = 0.0f;
	float                              mover_hold_sec = 0.0f;
	int                                cluster = 0;
	int                                in_liquid = 0;
	bool                               sleeping = false;
	bool                               is_weapon_prop = false;
	bool                               is_heavy_remnant = false;
	bool                               allow_static_promote = true;
	bool                               wall_pinned = false;
	std::vector<std::vector<QrVertex>> surf_verts;
	std::vector<std::vector<uint32_t>> surf_indices;
	std::vector<QrVertex>              cap_verts;
	std::vector<uint32_t>              cap_indices;
};

void               RagdollInternal_CollectSaveRecords (std::vector<SavedRagdollRecord> &out);
bool               RagdollInternal_RestoreFromRecord (SavedRagdollRecord &rec,
                                                      const qr_physics_resolved_model_t &resolved);
void               ChunksInternal_CollectSaveRecords (std::vector<SavedChunkRecord> &out);
bool               ChunksInternal_RestoreFromRecord (SavedChunkRecord &rec, const void *resolved_model_key);

struct DebugColliderCollector
{
	qr_physics_debug_collider_t *colliders = nullptr;
	uint32_t                     max_colliders = 0u;
	uint32_t                     total_colliders = 0u;
	qr_physics_debug_segment_t  *hull_edges = nullptr;
	uint32_t                     max_hull_edges = 0u;
	uint32_t                     total_hull_edges = 0u;
};

void DebugCollector_AddCollider (DebugColliderCollector &col, const qr_physics_debug_collider_t &desc);
void DebugCollector_EmitSegment (DebugColliderCollector &col, const float p0_qu[3], const float p1_qu[3]);
void DebugCollector_AddShapeHullEdges (DebugColliderCollector &col, qr_physics_debug_collider_t &desc,
                                       const JPH::Shape *shape, const JPH::RMat44 &com_xf,
                                       const JPH::Vec3 &local_shift_m, float units_per_meter);
void DebugCollector_SetBoundsFromAABox (const JPH::AABox &box_m, float units_per_meter,
                                        qr_physics_debug_collider_t &out);

} // namespace qr_phys

#endif // QR_PHYSICS_INTERNAL_HPP
