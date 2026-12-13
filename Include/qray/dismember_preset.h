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

#ifndef QRAY_DISMEMBER_PRESET_H
#define QRAY_DISMEMBER_PRESET_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define QR_CUT_MAX_PLANES 16u

typedef enum qr_cut_kind_e
{
	QR_CUT_KIND_LIMB = 0,
	QR_CUT_KIND_WEAPON = 1,
	QR_CUT_KIND_TORSO = 2
} qr_cut_kind_t;

typedef enum qr_cut_zone_rule_e
{
	QR_CUT_ZONE_AUTO = 0,
	QR_CUT_ZONE_UPPER = 1,
	QR_CUT_ZONE_LOWER = 2,
	QR_CUT_ZONE_FULL_ONLY = 3
} qr_cut_zone_rule_t;

typedef enum qr_tier_override_e
{
	QR_TIER_OVR_AUTO = 0,
	QR_TIER_OVR_NORMAL = 1,
	QR_TIER_OVR_LARGE = 2,
	QR_TIER_OVR_NOGIB = 3
} qr_tier_override_t;

typedef struct qr_cut_plane_def_s
{
	char    name[32];
	int     parent_piece; /* 0 = body, 1..k = piece produced by cuts[k-1] */
	uint8_t kind;         /* qr_cut_kind_t */
	uint8_t zone;         /* qr_cut_zone_rule_t */
	float   pos[3];       /* center point on cutting card in ref_frame model units */
	float   normal[3];    /* unit normal pointing into detached side */
	float   rot_deg[3];   /* optional full 3-axis XYZ Euler angles in degrees [0..360) */
	uint8_t has_rot;      /* non-zero when rot_deg defines the full (u, v, normal) basis */
	float   half_size[2]; /* card half-width, half-height in model units */
	float   depth;        /* reach along +normal in model units */
} qr_cut_plane_def_t;

typedef struct qr_dismember_preset_s
{
	char               model_name[64];
	uint64_t           topology_hash; /* 0 matches any topology for model_name */
	uint8_t            tier_override; /* qr_tier_override_t */
	uint8_t            source_scope;  /* 0 = base game, 1 = active mod override */
	int                ref_frame;
	uint32_t           num_cuts;
	qr_cut_plane_def_t cuts[QR_CUT_MAX_PLANES];
} qr_dismember_preset_t;

/* Global runtime preset store */
void QR_DismemberPresets_Init (void);
void QR_DismemberPresets_Clear (void);
void QR_DismemberPresets_Shutdown (void);

int  QR_DismemberPresets_LoadYamlBuffer (const char *yaml_text, size_t len, uint8_t source_scope);
int  QR_DismemberPresets_FormatYaml (int scope_filter, char **out_text, size_t *out_len);
void QR_DismemberPresets_FreeBuffer (void *buf);
int  QR_DismemberPresets_WriteFile (const char *os_path, int scope_filter);

const qr_dismember_preset_t *QR_DismemberPresets_Find (const char *model_name, uint64_t topo_hash);
int                          QR_DismemberPresets_HasKind (const qr_dismember_preset_t *preset, uint8_t kind);
int                          QR_DismemberPresets_HasSeverableCuts (const qr_dismember_preset_t *preset);
int                          QR_DismemberPresets_Upsert (const qr_dismember_preset_t *preset);
int                          QR_DismemberPresets_Remove (const char *model_name, uint64_t topo_hash);

uint32_t                     QR_DismemberPresets_Count (void);
const qr_dismember_preset_t *QR_DismemberPresets_GetByIndex (uint32_t index);

void *QR_DismemberPresets_TakeSnapshot (void);
void  QR_DismemberPresets_RestoreSnapshot (void *snapshot, int free_snapshot);
void  QR_DismemberPresets_FreeSnapshot (void *snapshot);

/* Stateless YAML array helpers (used by standalone editor / tools without mutating global store) */
int  QR_DismemberPresets_ParseYamlToArray (const char *yaml_text, size_t len, uint8_t source_scope,
                                           qr_dismember_preset_t **out_presets, uint32_t *out_count);
int  QR_DismemberPresets_FormatArrayYaml (const qr_dismember_preset_t *presets, uint32_t count, char **out_text,
                                          size_t *out_len);
void QR_DismemberPresets_FreeArray (qr_dismember_preset_t *presets);

/* Cut plane normalization and orientation basis helpers */
void QR_DismemberPresets_InitDefaultCut (qr_cut_plane_def_t *out_cut, int index);
void QR_DismemberPresets_NormalizeModelName (const char *in_name, char *out_name, size_t out_cap);
void QR_DismemberPresets_ComputeCutBasis (const qr_cut_plane_def_t *cut, float out_u[3], float out_v[3],
                                          float out_n[3]);
void QR_DismemberPresets_EulerXYZDegToBasis (const float rot_deg[3], float out_u[3], float out_v[3],
                                             float out_n[3]);
void QR_DismemberPresets_BasisToEulerXYZDeg (const float u[3], const float v[3], const float n[3],
                                             float out_rot_deg[3], const float *opt_ref_rot_deg);

#ifdef __cplusplus
}
#endif

#endif // QRAY_DISMEMBER_PRESET_H
