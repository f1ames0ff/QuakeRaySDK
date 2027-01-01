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

#ifndef QRAY_PHYSICS_H
#define QRAY_PHYSICS_H

#include <qray/dismember_preset.h>
#include <qray/mesh_cut.h>
#include <qray/rig.h>

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define QR_PHYSICS_DEFAULT_METERS_PER_UNIT 0.025f
#define QR_MAX_ACTIVE_RAGDOLLS             64
#define QR_MAX_ACTIVE_CHUNKS               96

enum
{
	QR_PHYSICS_HIT_HEAVY_SEVER = 1u << 0,
	QR_PHYSICS_HIT_EXPLOSION   = 1u << 1,
	QR_PHYSICS_HIT_WALL_PIN    = 1u << 2
};

typedef float    (*qr_weapon_impulse_scale_fn) (int weapon_class, void *user_data);
typedef int      (*qr_compute_sever_count_fn) (int weapon_class, float damage, uint32_t cut_seed, int is_large,
                                               int has_quad, int remaining_parts, void *user_data);
typedef uint32_t (*qr_classify_hit_fn) (int weapon_class, float damage, int has_quad, void *user_data);
typedef void     (*qr_physics_job_fn) (void *job_ctx);
typedef int      (*qr_physics_submit_job_fn) (qr_physics_job_fn fn, void *job_ctx, void *user_data);
typedef int      (*qr_physics_get_max_concurrency_fn) (void *user_data);

typedef struct qr_physics_config_s
{
	float                             meters_per_unit; /* <= 0 -> QR_PHYSICS_DEFAULT_METERS_PER_UNIT */
	int                               default_explosion_weapon_class;
	qr_weapon_impulse_scale_fn        weapon_impulse_scale; /* NULL -> 1.0f */
	qr_compute_sever_count_fn         compute_sever_count;  /* NULL -> generic damage default */
	qr_classify_hit_fn                classify_hit;         /* NULL -> generic damage/flag default */
	void                             *user_data;
	qr_physics_submit_job_fn          submit_job;          /* NULL -> internal Jolt thread pool */
	qr_physics_get_max_concurrency_fn get_max_concurrency; /* NULL -> 1 when submit_job is set */
	void                             *job_user_data;       /* opaque pointer passed to job callbacks */
} qr_physics_config_t;

typedef struct qr_mesh_desc_s
{
	const float    *vertices_xyz; /* packed xyz floats in host world units */
	uint32_t        num_vertices;
	const uint32_t *indices;
	uint32_t        num_indices;
} qr_mesh_desc_t;

typedef struct qr_kinematic_sync_s
{
	uint64_t       brush_key;
	qr_mesh_desc_t mesh; /* only used when brush_key is not yet registered */
	float          origin_qu[3];
	float          angles_deg[3]; /* pitch, yaw, roll in degrees */
	int            user_tag;
	int            is_static;
	int            has_quat;
	float          quat_xyzw[4];
} qr_kinematic_sync_t;

typedef struct qr_ragdoll_impulse_s
{
	int      has_impulse;
	int      is_explosion;
	float    hit_pos_qu[3];
	float    hit_dir[3];
	float    damage;
	int      sever_limb;     /* 1 when partial-ragdoll limb severing requested */
	int      dismember_zone; /* qr_dismember_zone_t: 0=FULL, 1=UPPER, 2=LOWER */
	uint32_t cut_seed;       /* deterministic seed for boundary/rig-part dismember selection */
	int      is_direct_hit;  /* 1 for hitscan / direct projectile trajectory */
	int      allow_gib;      /* 1 iff host gib threshold passed */
	int      weapon_class;   /* opaque host weapon class identifier */
	int      has_quad;       /* 1 if attacker had damage multiplier / quad */
	int      sever_count;    /* desired number of limbs to sever on partial ragdoll (0 = none) */
} qr_ragdoll_impulse_t;

typedef struct qr_ragdoll_spawn_desc_s
{
	int                          entnum;
	const void                  *model_key;
	qr_rig_t                    *rig;
	float                        total_mass_kg;
	int                          pose1;
	int                          pose2;
	float                        blend;
	int                          prev_pose1;
	int                          prev_pose2;
	float                        prev_blend;
	float                        pose_dt;
	float                        curr_entity_mat12[12];
	float                        prev_entity_mat12[12];
	float                        entity_dt;
	const QrVertex              *template_verts; /* model pose vertices for texCoord/packedColor */
	uint32_t                     num_template_verts;
	float                        impulse_scale;
	qr_ragdoll_impulse_t         impulse;
	const qr_cut_surf_in_t      *surfaces;
	uint32_t                     num_surfaces;
	int                          skinnum;
	float                        meat_uv_box[4];
	int                          sever_closest_limb;
	const qr_dismember_preset_t *preset;                       /* optional authored preset */
	const float                 *ref_positions_xyz;            /* optional [num_template_verts * 3] ref_frame xyz */
	int                          tier_hint;                    /* 0 = auto from mass, 1 = small/med, 2 = large */
	int                          disable_post_death_dismember; /* 1 for nogib bodies */
	int                          allow_wall_pin;               /* 1 for bodies eligible for wall pinning */
} qr_ragdoll_spawn_desc_t;

typedef struct qr_wall_pin_event_s
{
	int      entnum;
	uint32_t part_idx;
	float    wall_pos_qu[3];
	float    pin_anchor_qu[3];
	float    wall_normal[3];
	float    pin_dir[3];
	float    part_radius_qu;
	float    bleed_duration_sec;
} qr_wall_pin_event_t;

typedef struct qr_chunk_surf_render_s
{
	const QrVertex *vertices;
	uint32_t        num_vertices;
	const uint32_t *indices;
	uint32_t        num_indices;
} qr_chunk_surf_render_t;

typedef struct qr_chunk_render_s
{
	int                           active;
	uint32_t                      slot_id;
	const void                   *model_key;
	int                           skinnum;
	QrTransform                   transform;
	float                         prev_pos_qu[3];
	float                         curr_pos_qu[3];
	double                        age_sec;
	int                           sleeping;
	int                           cluster;
	uint32_t                      num_surfaces;
	const qr_chunk_surf_render_t *surfaces;
	qr_chunk_surf_render_t        meat_cap;
	int                           is_weapon_prop;
	int                           promoted_to_static;
} qr_chunk_render_t;

typedef struct qr_ragdoll_render_s
{
	int             active;
	const void     *model_key;
	const QrVertex *vertices;
	uint32_t        num_vertices;
	QrTransform     transform;
	float           pelvis_world_qu[3];
	int             cluster;
	int             sleeping;
	int             is_severed;
	int             limb_severed;
	uint32_t        sever_gen;
	uint64_t        skin_eval_count;
} qr_ragdoll_render_t;

typedef struct qr_physics_stats_s
{
	uint32_t active_ragdolls;
	uint32_t awake_ragdolls;
	uint32_t sleeping_ragdolls;
	uint32_t kinematic_brushes;
	uint32_t active_chunks;
	uint32_t dynamic_chunks;
	uint32_t sleeping_chunks;
	uint32_t active_rigid_bodies;
	uint32_t awake_rigid_bodies;
	uint32_t sleeping_rigid_bodies;
} qr_physics_stats_t;

enum
{
	QR_PHYS_DEBUG_RAGDOLLS          = 1u << 0,
	QR_PHYS_DEBUG_DYNAMIC_CHUNKS    = 1u << 1,
	QR_PHYS_DEBUG_FROZEN_CHUNKS     = 1u << 2,
	QR_PHYS_DEBUG_KINEMATIC_BRUSHES = 1u << 3,
	QR_PHYS_DEBUG_GENERIC_BODIES    = 1u << 4,
	QR_PHYS_DEBUG_RIGID_BODIES      = 1u << 5,
	QR_PHYS_DEBUG_KINEMATIC_ACTORS  = 1u << 6,
	QR_PHYS_DEBUG_ALL               = 0x7Fu
};

typedef enum qr_physics_debug_category_e
{
	QR_PHYS_DEBUG_CAT_RAGDOLL_PART    = 0,
	QR_PHYS_DEBUG_CAT_CHUNK_DYNAMIC   = 1,
	QR_PHYS_DEBUG_CAT_CHUNK_FROZEN    = 2,
	QR_PHYS_DEBUG_CAT_KINEMATIC_BRUSH = 3,
	QR_PHYS_DEBUG_CAT_GENERIC_BODY    = 4,
	QR_PHYS_DEBUG_CAT_RIGID_BODY      = 5,
	QR_PHYS_DEBUG_CAT_RIGID_DEBRIS    = 6,
	QR_PHYS_DEBUG_CAT_KINEMATIC_ACTOR = 7
} qr_physics_debug_category_t;

typedef enum qr_physics_debug_shape_e
{
	QR_PHYS_DEBUG_SHAPE_AABB        = 0,
	QR_PHYS_DEBUG_SHAPE_BOX         = 1,
	QR_PHYS_DEBUG_SHAPE_SPHERE      = 2,
	QR_PHYS_DEBUG_SHAPE_CAPSULE     = 3,
	QR_PHYS_DEBUG_SHAPE_CONVEX_HULL = 4
} qr_physics_debug_shape_t;

enum
{
	QR_PHYS_DEBUG_FLAG_SLEEPING        = 1u << 0,
	QR_PHYS_DEBUG_FLAG_WALL_PINNED     = 1u << 1,
	QR_PHYS_DEBUG_FLAG_WEAPON_PROP     = 1u << 2,
	QR_PHYS_DEBUG_FLAG_HEAVY_REMNANT   = 1u << 3,
	QR_PHYS_DEBUG_FLAG_PROMOTED_STATIC = 1u << 4
};

typedef struct qr_physics_debug_segment_s
{
	float p0_qu[3];
	float p1_qu[3];
} qr_physics_debug_segment_t;

typedef struct qr_physics_debug_collider_s
{
	qr_physics_debug_category_t category;
	qr_physics_debug_shape_t    shape_type;
	uint32_t                    flags;
	uint64_t                    source_id;
	float                       bounds_min_qu[3];
	float                       bounds_max_qu[3];
	float                       pos_qu[3];
	float                       rot_quat[4]; /* x, y, z, w */
	float                       half_extents_qu[3];
	float                       radius_qu;
	float                       half_height_qu;
	uint32_t                    first_hull_edge;
	uint32_t                    num_hull_edges;
} qr_physics_debug_collider_t;

typedef struct qr_physics_debug_query_s
{
	uint32_t                     category_mask;
	qr_physics_debug_collider_t *colliders;
	uint32_t                     max_colliders;
	qr_physics_debug_segment_t  *hull_edges;
	uint32_t                     max_hull_edges;
	uint32_t                    *out_total_colliders;
	uint32_t                    *out_total_hull_edges;
} qr_physics_debug_query_t;

typedef struct qr_chunk_collider_debug_in_s
{
	const float *points_local_qu; /* packed xyz floats relative to piece COM in host units */
	uint32_t     num_points;
	float        half_extents_qu[3];
	float        meters_per_unit; /* <= 0 -> QR_PHYSICS_DEFAULT_METERS_PER_UNIT */
} qr_chunk_collider_debug_in_t;

typedef struct qr_chunk_collider_debug_out_s
{
	qr_physics_debug_collider_t collider;
	qr_physics_debug_segment_t *edges;
	uint32_t                    max_edges;
	uint32_t                   *out_total_edges;
} qr_chunk_collider_debug_out_t;

typedef struct qr_ragdoll_crush_s
{
	int   entnum;
	float pos_qu[3];
	int   chunks_spawned;
} qr_ragdoll_crush_t;

typedef struct qr_chunk_impact_s
{
	float    pos_qu[3];
	float    speed_m_s;
	uint64_t chunk_seq;
	int      is_weapon_prop;
	int      is_heavy_remnant;
	int      in_liquid;
	int      bounce_index;
} qr_chunk_impact_t;

typedef struct qr_physics_explosion_desc_s
{
	float pos_qu[3];
	float radius_qu;
	float damage;
	int   weapon_class;
	int   has_quad;
	int   allow_dismember;
	int   affect_rigid_bodies;
} qr_physics_explosion_desc_t;

typedef enum qr_rigid_shape_type_e
{
	QR_RIGID_SHAPE_BOX         = 0,
	QR_RIGID_SHAPE_CYLINDER    = 1,
	QR_RIGID_SHAPE_CONVEX_HULL = 2
} qr_rigid_shape_type_t;

enum
{
	QR_RIGID_FLAG_DEBRIS          = 1u << 0,
	QR_RIGID_FLAG_START_SLEEPING  = 1u << 1,
	QR_RIGID_FLAG_START_KINEMATIC = 1u << 2,
	QR_RIGID_FLAG_CONTINUOUS      = 1u << 3,
	QR_RIGID_FLAG_NO_SLEEP        = 1u << 4
};

typedef struct qr_rigid_body_desc_s
{
	int                   user_tag;
	qr_rigid_shape_type_t shape_type;
	uint32_t              flags;
	float                 pos_qu[3];
	float                 quat_xyzw[4];
	float                 half_extents_qu[3];
	float                 local_offset_qu[3];
	float                 radius_qu;
	float                 half_height_qu;
	int                   cylinder_axis; /* 0 = X, 1 = Y, 2 = Z */
	const float          *hull_points_local_qu;
	uint32_t              num_hull_points;
	float                 mass_kg;
	float                 friction;
	float                 restitution;
	float                 linear_damping;
	float                 angular_damping;
	float                 gravity_factor;
	float                 lin_vel_qu[3];
	float                 ang_vel_rad[3];
} qr_rigid_body_desc_t;

typedef struct qr_rigid_body_state_s
{
	float pos_qu[3];
	float quat_xyzw[4];
	float lin_vel_qu[3];
	float ang_vel_rad[3];
	int   is_active;
	int   is_kinematic;
	int   has_ground_contact;
} qr_rigid_body_state_t;

typedef struct qr_rigid_body_contact_s
{
	uint32_t handle;
	int      user_tag;
	int      other_user_tag;
	int      other_is_rigid_body;
	int      other_is_kinematic;
	float    contact_pos_qu[3];
	float    normal_into_body[3];
	float    closing_speed_qu;
} qr_rigid_body_contact_t;

typedef struct qr_kinematic_actor_sync_s
{
	uint64_t actor_key;
	int      user_tag;
	int      is_player;
	float    center_qu[3];
	float    half_extents_qu[3];
} qr_kinematic_actor_sync_t;

typedef struct qr_physics_explosion_out_s
{
	int  *retired_ents;
	float (*sever_pos_qu)[3];
	int  *sever_count;
	int   max_retired;
	int   max_sever_pos;
} qr_physics_explosion_out_t;

typedef struct qr_physics_hit_ray_desc_s
{
	float    start_qu[3];
	float    end_qu[3];
	float    radius_qu;
	float    damage;
	int      ignore_entnum;
	int      weapon_class;
	int      has_quad;
	uint32_t cut_seed;
	int      allow_dismember;
} qr_physics_hit_ray_desc_t;

typedef struct qr_physics_hit_ray_out_s
{
	int   *hit_entnum;
	int   *retired_ents;
	int   *retired_count;
	float *hit_pos_qu;
	int   *severed;
	int    max_retired;
} qr_physics_hit_ray_out_t;

void QR_PhysicsCore_Init (void);
void QR_PhysicsCore_InitEx (const qr_physics_config_t *config);
void QR_PhysicsCore_Shutdown (void);
void QR_PhysicsCore_SetWorldMesh (const qr_mesh_desc_t *world_mesh);
void QR_PhysicsCore_ClearDynamic (void);
void QR_PhysicsCore_ClearRagdollsOnly (void);
void QR_PhysicsCore_SyncKinematicBrushes (const qr_kinematic_sync_t *brushes, uint32_t count, float dt);
int  QR_PhysicsCore_HasKinematicBrush (uint64_t brush_key);
void QR_PhysicsCore_Step (float dt);
void QR_PhysicsCore_StepFixed (float dt);
void QR_PhysicsCore_GetStats (qr_physics_stats_t *out_stats);
void QR_PhysicsCore_WakeBodiesInBox (const float mins_qu[3], const float maxs_qu[3]);

uint32_t QR_PhysicsCore_CreateRigidBody (const qr_rigid_body_desc_t *desc);
void     QR_PhysicsCore_DestroyRigidBody (uint32_t handle);
void     QR_PhysicsCore_ClearRigidBodies (void);
void     QR_PhysicsCore_SetRigidBodyPose (uint32_t handle, const float pos_qu[3], const float quat_xyzw[4], int wake);
void     QR_PhysicsCore_MoveRigidBodyKinematic (uint32_t handle, const float pos_qu[3], const float quat_xyzw[4],
                                                float dt);
void     QR_PhysicsCore_SetRigidBodyVelocity (uint32_t handle, const float lin_vel_qu[3], const float ang_vel_rad[3],
                                              int wake);
void     QR_PhysicsCore_SetRigidBodyMotion (uint32_t handle, int is_kinematic);
void     QR_PhysicsCore_SetRigidBodyGravityFactor (uint32_t handle, float gravity_factor);
void     QR_PhysicsCore_SetRigidBodyCollisionEnabled (uint32_t handle, int enabled);
void     QR_PhysicsCore_SetRigidBodyLiquid (uint32_t handle, int in_liquid);
void     QR_PhysicsCore_SetRigidBodySleeping (uint32_t handle, int sleeping);
void     QR_PhysicsCore_ApplyRigidBodyImpulse (uint32_t handle, const float impulse_ns[3],
                                               const float world_point_qu[3]);
void     QR_PhysicsCore_ApplyRigidBodyForce (uint32_t handle, const float force_n[3],
                                             const float world_point_qu[3]);
int      QR_PhysicsCore_GetRigidBodyState (uint32_t handle, qr_rigid_body_state_t *out_state);
int      QR_PhysicsCore_PopRigidBodyContact (qr_rigid_body_contact_t *out_contact);
void     QR_PhysicsCore_SyncKinematicActors (const qr_kinematic_actor_sync_t *actors, uint32_t count, float dt);

int  QR_PhysicsCore_SpawnRagdoll (const qr_ragdoll_spawn_desc_t *desc);
void QR_PhysicsCore_RetireRagdoll (int entnum);
void QR_PhysicsCore_SetRagdollLiquid (int entnum, int in_liquid);
void QR_PhysicsCore_SetRagdollCluster (int entnum, int cluster);
void QR_PhysicsCore_UpdateRagdollsSkinning (int max_active_limit);
int  QR_PhysicsCore_GetRagdollRender (int entnum, const void *model_key, qr_ragdoll_render_t *out_render);
int  QR_PhysicsCore_GetRagdollPartWorldPos (int entnum, uint32_t part_idx, float out_pos_qu[3]);
int  QR_PhysicsCore_GetSeveredRagdollSurface (int entnum, const void *model_key, uint32_t surf_idx,
                                              qr_chunk_surf_render_t *out_surf);
uint32_t QR_PhysicsCore_GetSeveredRagdollSurfaceCount (int entnum, const void *model_key);
int      QR_PhysicsCore_GetSeveredRagdollCap (int entnum, const void *model_key, qr_chunk_surf_render_t *out_cap);
void     QR_PhysicsCore_WakeRagdollsInBox (const float mins_qu[3], const float maxs_qu[3]);
int      QR_PhysicsCore_PopCrushedRagdoll (qr_ragdoll_crush_t *out_crush);
int      QR_PhysicsCore_PopWallPinEvent (qr_wall_pin_event_t *out_event);
int      QR_PhysicsCore_IsRagdollWallPinned (int entnum);
int      QR_PhysicsCore_GetRagdollWallPinState (int entnum, int *out_pinned, uint32_t *out_part_idx,
                                                float out_anchor_qu[3]);
int      QR_PhysicsCore_HasActiveRagdolls (void);
int      QR_PhysicsCore_RaycastRagdolls (const float start_qu[3], const float end_qu[3], int *out_entnum,
                                         float out_hit_pos_qu[3]);
int      QR_PhysicsCore_SweepRagdolls (const float start_qu[3], const float end_qu[3], float radius_qu, int ignore_entnum,
                                       int *out_entnum, float out_hit_pos_qu[3], float out_hit_normal[3],
                                       float *out_fraction);
int      QR_PhysicsCore_ApplyHitRay (const qr_physics_hit_ray_desc_t *desc, qr_physics_hit_ray_out_t *out);

int      QR_PhysicsCore_SpawnDismemberedChunks (const qr_ragdoll_spawn_desc_t *desc);
int      QR_PhysicsCore_SpawnDetachedWeaponsOnly (const qr_ragdoll_spawn_desc_t *desc);
void     QR_PhysicsCore_SetDismemberEnabled (int enabled);
void     QR_PhysicsCore_UpdateChunks (float dt, int max_chunks);
int      QR_PhysicsCore_GetChunkRender (uint32_t slot_idx, qr_chunk_render_t *out_render);
void     QR_PhysicsCore_SetChunkEnv (uint32_t slot_idx, int in_liquid, int cluster);
uint32_t QR_PhysicsCore_GetDynamicChunkCount (void);
uint32_t QR_PhysicsCore_GetFrozenChunkCount (void);
int      QR_PhysicsCore_GetFrozenChunkRender (uint32_t frozen_idx, qr_chunk_render_t *out_render);
void     QR_PhysicsCore_SetFrozenChunkCluster (uint32_t frozen_idx, int cluster);
void     QR_PhysicsCore_GetFrozenStaticState (uint32_t *out_promoted, uint32_t *out_pending, uint64_t *out_mut_gen);
void     QR_PhysicsCore_PromoteFrozenChunksToStatic (void);
void     QR_PhysicsCore_ResetFrozenStaticPromotion (void);
int      QR_PhysicsCore_PopChunkImpact (qr_chunk_impact_t *out_impact);
int      QR_PhysicsCore_ApplyExplosion (const float pos_qu[3], float radius_qu, float damage, int allow_dismember,
                                        int *out_retired_ents, int max_retired);
int      QR_PhysicsCore_ApplyExplosionEx (const qr_physics_explosion_desc_t *desc, qr_physics_explosion_out_t *out);

uint32_t QR_PhysicsCore_CreateTestBoxBody (const float center_qu[3], const float half_extents_qu[3], float mass_kg);
int      QR_PhysicsCore_GetTestBodyState (uint32_t body_id, float out_pos_qu[3], int *out_is_active);
void     QR_PhysicsCore_DestroyTestBody (uint32_t body_id);

typedef struct qr_physics_resolved_model_s
{
	const void                  *model_key;
	qr_rig_t                    *rig;
	const QrVertex              *template_verts;
	uint32_t                     num_template_verts;
	const qr_cut_surf_in_t      *surfaces;
	uint32_t                     num_surfaces;
	const float                 *ref_positions_xyz;
	const qr_dismember_preset_t *preset;
} qr_physics_resolved_model_t;

typedef const char *(*qr_physics_model_key_to_id_fn) (const void *model_key, void *user_data);
typedef int         (*qr_physics_resolve_model_fn) (const char *model_id, int for_ragdoll,
                                                    qr_physics_resolved_model_t *out_model, void *user_data);
typedef void        (*qr_physics_on_ragdoll_restored_fn) (int entnum, const void *model_key, int skinnum,
                                                            void *user_data);

int  QR_PhysicsCore_SerializeState (qr_physics_model_key_to_id_fn model_key_to_id, void *user_data,
                                    uint8_t **out_buf, size_t *out_size);
void QR_PhysicsCore_FreeSnapshot (uint8_t *buf);
int  QR_PhysicsCore_DeserializeState (const uint8_t *buf, size_t size,
                                      qr_physics_resolve_model_fn resolve_model,
                                      qr_physics_on_ragdoll_restored_fn on_ragdoll_restored, void *user_data);

uint32_t QR_PhysicsCore_CollectDebugColliders (const qr_physics_debug_query_t *query);
int      QR_PhysicsCore_BuildChunkDebugCollider (const qr_chunk_collider_debug_in_t *in,
                                                 qr_chunk_collider_debug_out_t *out);

#ifdef __cplusplus
}
#endif

#endif // QRAY_PHYSICS_H
