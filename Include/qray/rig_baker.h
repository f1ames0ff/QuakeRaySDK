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

#ifndef QRAY_RIG_BAKER_H
#define QRAY_RIG_BAKER_H

#include <qray/rig.h>

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum qr_rig_archetype_e
{
	QR_RIG_ARCHETYPE_AUTO = 0,
	QR_RIG_ARCHETYPE_BIPED = 1,
	QR_RIG_ARCHETYPE_FLYER = 2,
	QR_RIG_ARCHETYPE_ARACHNID = 3,
	QR_RIG_ARCHETYPE_QUADRUPED = 4,
	QR_RIG_ARCHETYPE_SERPENT = 5
} qr_rig_archetype_t;

enum
{
	QR_RIG_BAKE_DETECT_WEAPONS = 1u << 0,
	QR_RIG_BAKE_REFINE_HEAD_NECK = 1u << 1,
	QR_RIG_BAKE_ALLOW_TRAJ_SYNC = 1u << 2
};

typedef struct qr_rig_bake_surface_s
{
	uint32_t        first_vert;
	uint32_t        num_verts;
	uint32_t        num_indices;
	const uint32_t *indices;
} qr_rig_bake_surface_t;

typedef struct qr_rig_bake_mesh_s
{
	uint32_t                     num_verts;
	uint32_t                     num_poses;
	const float                 *pose_positions_xyz; /* [num_poses * num_verts * 3] */
	const char *const           *pose_names;         /* optional [num_poses] */
	uint32_t                     num_surfaces;
	const qr_rig_bake_surface_t *surfaces;
	qr_rig_archetype_t           archetype;
	uint32_t                     flags;
	int                          force_ref_pose; /* < 0 = auto select from pose_names */
} qr_rig_bake_mesh_t;

/* Optional Tier-1 reference skinned skeleton transfer (host-format agnostic: MD5/glTF/etc.) */
typedef struct qr_rig_bake_ref_weight_s
{
	int   canon_joint;
	float bias;
} qr_rig_bake_ref_weight_t;

typedef struct qr_rig_bake_ref_vert_s
{
	uint32_t first_weight;
	uint32_t num_weights;
} qr_rig_bake_ref_vert_t;

typedef struct qr_rig_bake_ref_s
{
	uint32_t                        num_joints;
	const char *const              *joint_names;
	const int                      *joint_parents;
	uint32_t                        num_verts;
	const qr_rig_bake_ref_vert_t   *verts;
	const qr_rig_bake_ref_weight_t *weights;
	uint32_t                        num_weights;
	const float                    *f0_positions_xyz;   /* [num_verts * 3] */
	uint32_t                        num_traj_frames;    /* 0 = frame-0 NN only */
	const uint32_t                 *traj_frame_indices; /* [num_traj_frames] */
	const float                    *traj_positions_xyz; /* [num_traj_frames * num_verts * 3] */
	float                           max_f0_nn_dist;     /* <= 0 -> default 3.60f */
	float                           max_traj_nn_dist;   /* <= 0 -> default 3.65f */
	int                             allow_pose_count_mismatch;
	uint32_t                        ref_num_frames;
} qr_rig_bake_ref_t;

qr_rig_t *QR_RigBaker_Bake (const qr_rig_bake_mesh_t *mesh, const qr_rig_bake_ref_t *opt_ref);

#ifdef __cplusplus
}
#endif

#endif // QRAY_RIG_BAKER_H
