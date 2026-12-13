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

#ifndef QRAY_MESH_CUT_H
#define QRAY_MESH_CUT_H

#include <qray/dismember_preset.h>
#include <qray/qray.h>
#include <qray/rig.h>

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define QR_CUT_MAX_HULL_POINTS 48u
#define QR_CUT_MAX_PIECES      16u

typedef enum qr_dismember_zone_e
{
	QR_DISMEMBER_FULL = 0,
	QR_DISMEMBER_UPPER = 1,
	QR_DISMEMBER_LOWER = 2
} qr_dismember_zone_t;

typedef struct qr_cut_surf_in_s
{
	uint32_t        first_vert;
	uint32_t        num_verts;
	uint32_t        num_indices;
	const uint32_t *local_indices; /* surface-local vertex indices */
} qr_cut_surf_in_t;

typedef struct qr_cut_mesh_in_s
{
	const qr_rig_t         *rig; /* optional (may be NULL when ref_positions_xyz + template_verts are supplied) */
	const QrVertex         *template_verts; /* read position + texCoord + packedColor */
	uint32_t                num_template_verts;
	const qr_cut_surf_in_t *surfaces;
	uint32_t                num_surfaces;
	float                   meat_uv_box[4];    /* u_min, v_min, u_max, v_max */
	const float            *ref_positions_xyz; /* optional [num_template_verts * 3] static ref_frame xyz */
} qr_cut_mesh_in_t;

typedef struct qr_cut_vert_s
{
	float          uv[2];
	uint32_t       color;
	float          ref_pos[3]; /* static ref_frame coordinates in model units */
	qr_vert_skin_t skin;       /* bind_pos, bind_normal in model units + 4 bone weights */
} qr_cut_vert_t;

typedef struct qr_cut_surface_s
{
	qr_cut_vert_t *verts;
	uint32_t       num_verts;
	uint32_t      *indices;
	uint32_t       num_indices;
} qr_cut_surface_t;

typedef struct qr_cut_piece_s
{
	qr_cut_surface_t *surfaces;
	uint32_t          num_surfaces;
	qr_cut_surface_t  meat_cap;
	uint64_t          part_mask;
	int               root_part;
	uint8_t           root_bone;
	float             bind_com_qu[3];
	float             hull_pts_local_qu[QR_CUT_MAX_HULL_POINTS * 3u];
	uint32_t          num_hull_pts;
	float             half_extents_qu[3];
} qr_cut_piece_t;

typedef struct qr_cut_seam_seg_s
{
	float p0[3];
	float p1[3];
} qr_cut_seam_seg_t;

int QR_MeshCut_BuildInitialPiece (const qr_cut_mesh_in_t *in, qr_cut_piece_t *out_piece);
int QR_MeshCut_SeverPieceByPart (const qr_rig_t *rig, const qr_cut_piece_t *src_piece, int target_part,
                                 const float meat_uv_box[4], qr_cut_piece_t *out_proximal,
                                 qr_cut_piece_t *out_distal);
int QR_MeshCut_SeverLimb (const qr_cut_mesh_in_t *in, int target_part, qr_cut_piece_t *out_body,
                          qr_cut_piece_t *out_limb);
int QR_MeshCut_DismemberPiece (const qr_rig_t *rig, const qr_cut_piece_t *src_torso, const float meat_uv_box[4],
                               qr_cut_piece_t *out_pieces, uint32_t max_pieces);
int QR_MeshCut_DismemberPieceZone (const qr_rig_t *rig, const qr_cut_piece_t *src_torso,
                                   qr_dismember_zone_t zone, const float meat_uv_box[4],
                                   qr_cut_piece_t *out_pieces, uint32_t max_pieces);
int QR_MeshCut_DismemberPieceMdlGrid (const qr_rig_t *rig, const qr_cut_piece_t *src_body,
                                      qr_dismember_zone_t zone, uint32_t seed, const float meat_uv_box[4],
                                      qr_cut_piece_t *out_pieces, uint32_t max_pieces);
typedef struct qr_cut_sector_req_s
{
	const qr_rig_t       *rig;
	const qr_cut_piece_t *src_body;
	const float          *skin_mats12;
	const float          *hit_pos_world_qu;
	const float          *meat_uv_box;
	uint32_t              seed;
} qr_cut_sector_req_t;

typedef struct qr_cut_sector_out_s
{
	qr_cut_piece_t *body;
	qr_cut_piece_t *sectors;
	uint64_t       *disabled_part_mask;
	uint32_t        max_sectors;
} qr_cut_sector_out_t;

typedef struct qr_cut_slice_plane_req_s
{
	const qr_rig_t           *rig;
	const qr_cut_piece_t     *src_piece;
	const qr_cut_plane_def_t *plane;
	const float              *opt_body_ref_centroid_xyz;
	const float              *meat_uv_box;
	int                       is_root_body;
} qr_cut_slice_plane_req_t;

typedef struct qr_cut_slice_plane_out_s
{
	qr_cut_piece_t     *kept;
	qr_cut_piece_t     *detached;
	qr_cut_seam_seg_t **seam_segs;
	uint32_t           *seam_count;
} qr_cut_slice_plane_out_t;

typedef struct qr_cut_preset_zone_req_s
{
	const qr_rig_t              *rig;
	const qr_cut_piece_t        *src_body;
	const qr_dismember_preset_t *preset;
	const float                 *meat_uv_box;
	qr_dismember_zone_t          zone;
} qr_cut_preset_zone_req_t;

typedef struct qr_cut_preset_zone_out_s
{
	qr_cut_piece_t *pieces;
	qr_cut_piece_t *weapons;
	int            *weapon_count;
	uint32_t        max_pieces;
	uint32_t        max_weapons;
} qr_cut_preset_zone_out_t;

typedef struct qr_cut_sever_req_s
{
	const qr_rig_t              *rig;
	const qr_cut_piece_t        *src_body;
	const qr_dismember_preset_t *preset;
	const float                 *mats12;
	const float                 *hit_pos_world_qu;
	const float                 *meat_uv_box;
	uint64_t                     skip_mask;
	uint32_t                     cut_seed;
	int                          max_sever;
	int                          extract_weapons;
} qr_cut_sever_req_t;

typedef struct qr_cut_sever_out_s
{
	qr_cut_piece_t *body;
	qr_cut_piece_t *limbs;
	qr_cut_piece_t *weapons;
	int            *weapon_count;
	uint64_t       *disabled_part_mask;
	uint64_t       *severed_cut_mask;
	uint64_t       *exhausted_mask;
	uint32_t        max_limbs;
	uint32_t        max_weapons;
} qr_cut_sever_out_t;

int QR_MeshCut_SeverMdlImpactSector (const qr_cut_sector_req_t *req, qr_cut_sector_out_t *out);
int QR_MeshCut_DismemberFullBody (const qr_cut_mesh_in_t *in, qr_cut_piece_t *out_pieces, uint32_t max_pieces);
int QR_MeshCut_ExtractDetachedWeapons (const qr_rig_t *rig, qr_cut_piece_t *io_body, qr_cut_piece_t *out_weapons,
                                       uint32_t max_weapons, int *out_body_modified);
void QR_MeshCut_SanitizeClassicBodyWeights (const qr_rig_t *rig, qr_cut_piece_t *io_body);

int QR_MeshCut_SliceByBoundedPlane (const qr_rig_t *rig, const qr_cut_piece_t *src_piece,
                                    const qr_cut_plane_def_t *plane, const float meat_uv_box[4],
                                    qr_cut_piece_t *out_kept, qr_cut_piece_t *out_detached);
int QR_MeshCut_SliceByBoundedPlaneEx (const qr_cut_slice_plane_req_t *req, qr_cut_slice_plane_out_t *out);
void QR_MeshCut_FreeSeamSegs (qr_cut_seam_seg_t *segs);

int QR_MeshCut_EvalPresetAllPieces (const qr_rig_t *rig, const qr_cut_piece_t *src_body,
                                    const qr_dismember_preset_t *preset, const float meat_uv_box[4],
                                    qr_cut_piece_t *out_pieces, uint32_t max_pieces);
int QR_MeshCut_ApplyPresetWeapons (const qr_rig_t *rig, const qr_dismember_preset_t *preset, qr_cut_piece_t *io_body,
                                   const float meat_uv_box[4], qr_cut_piece_t *out_weapons, uint32_t max_weapons,
                                   int *out_body_modified);
int QR_MeshCut_ApplyPresetZone (const qr_cut_preset_zone_req_t *req, qr_cut_preset_zone_out_t *out);
int QR_MeshCut_CountNonTorsoParts (const qr_rig_t *rig, const qr_dismember_preset_t *preset);
int QR_MeshCut_CountRemainingNonTorsoParts (const qr_rig_t *rig, const qr_dismember_preset_t *preset,
                                            uint64_t severed_preset_cut_mask, uint64_t disabled_part_mask);
int QR_MeshCut_ApplyPresetSeverN (const qr_cut_sever_req_t *req, qr_cut_sever_out_t *out);
int QR_MeshCut_SeverClosestRigParts (const qr_cut_sever_req_t *req, qr_cut_sever_out_t *out);

void QR_MeshCut_FinalizePieceBounds (const qr_rig_t *rig, const float *bone_world_mats12, qr_cut_piece_t *piece);
void QR_MeshCut_EvalSurface (const qr_cut_surface_t *surf, const float *bone_world_mats12, uint32_t num_bones,
                             const float *inv_root_mat12, QrVertex *out_verts);
void QR_MeshCut_FreePiece (qr_cut_piece_t *piece);
void QR_MeshCut_FreePieces (qr_cut_piece_t *pieces, uint32_t count);

#ifdef __cplusplus
}
#endif

#endif // QRAY_MESH_CUT_H
