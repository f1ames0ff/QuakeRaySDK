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

#include <qray/mesh_cut.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <utility>
#include <vector>

namespace
{

struct Vec2
{
	float x = 0.0f, y = 0.0f;
};

struct Vec3
{
	float x = 0.0f, y = 0.0f, z = 0.0f;
};

inline Vec3 Sub3 (const Vec3 &a, const Vec3 &b)
{
	return {a.x - b.x, a.y - b.y, a.z - b.z};
}

inline Vec3 Add3 (const Vec3 &a, const Vec3 &b)
{
	return {a.x + b.x, a.y + b.y, a.z + b.z};
}

inline Vec3 Scale3 (const Vec3 &a, float s)
{
	return {a.x * s, a.y * s, a.z * s};
}

inline float Dot3 (const Vec3 &a, const Vec3 &b)
{
	return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline Vec3 Cross3 (const Vec3 &a, const Vec3 &b)
{
	return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

inline float LenSq3 (const Vec3 &a)
{
	return Dot3 (a, a);
}

inline float Len3 (const Vec3 &a)
{
	return std::sqrt (Dot3 (a, a));
}

inline Vec3 Norm3 (const Vec3 &a, const Vec3 &fb)
{
	const float l = Len3 (a);
	if (l <= 1e-6f)
		return fb;
	return {a.x / l, a.y / l, a.z / l};
}

inline void TransformPointMat12 (const float m[12], const float p[3], float out[3])
{
	out[0] = m[0] * p[0] + m[1] * p[1] + m[2] * p[2] + m[3];
	out[1] = m[4] * p[0] + m[5] * p[1] + m[6] * p[2] + m[7];
	out[2] = m[8] * p[0] + m[9] * p[1] + m[10] * p[2] + m[11];
}

inline void TransformDirMat12 (const float m[12], const float d[3], float out[3])
{
	out[0] = m[0] * d[0] + m[1] * d[1] + m[2] * d[2];
	out[1] = m[4] * d[0] + m[5] * d[1] + m[6] * d[2];
	out[2] = m[8] * d[0] + m[9] * d[1] + m[10] * d[2];
}

void ComputeBasisFromNormal (const Vec3 &n, Vec3 &out_t, Vec3 &out_b)
{
	const Vec3  unit_n = Norm3 (n, {0.0f, 0.0f, 1.0f});
	const float horiz = std::hypot (unit_n.x, unit_n.y);
	if (horiz > 1e-5f)
	{
		out_t = {-unit_n.y / horiz, unit_n.x / horiz, 0.0f};
		out_b = Norm3 (Cross3 (unit_n, out_t), {0.0f, 1.0f, 0.0f});
	}
	else
	{
		out_t = {0.0f, 1.0f, 0.0f};
		out_b = {(unit_n.z >= 0.0f) ? -1.0f : 1.0f, 0.0f, 0.0f};
	}
}

int BoneToPartIdx (const qr_rig_t *rig, uint8_t b)
{
	int cur = static_cast<int> (b);
	for (int hop = 0; hop < 8 && cur >= 0 && cur < static_cast<int> (rig->num_bones); hop++)
	{
		if (rig->bones[cur].phys_part >= 0)
			return rig->bones[cur].phys_part;
		if (rig->bones[cur].follow_bone >= 0)
			cur = rig->bones[cur].follow_bone;
		else
			cur = rig->bones[cur].parent;
	}
	return 0;
}

float SubtreeWeightSum (const qr_rig_t *rig, const qr_vert_skin_t &skin, uint64_t mask)
{
	float sum = 0.0f;
	for (int k = 0; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
	{
		if (skin.weight[k] <= 0.0f)
			continue;
		const int p = BoneToPartIdx (rig, skin.bone_idx[k]);
		if (p >= 0 && p < 64 && (mask & (1ull << static_cast<uint32_t> (p))) != 0ull)
			sum += skin.weight[k];
	}
	return sum;
}

void AddFallbackSkinWeight (qr_vert_skin_t &skin, uint8_t fallback_bone, float extra)
{
	for (int k = 0; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
	{
		if (skin.bone_idx[k] == fallback_bone && skin.weight[k] > 0.0f)
		{
			skin.weight[k] += extra;
			return;
		}
	}
	for (int k = 0; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
	{
		if (skin.weight[k] == 0.0f)
		{
			skin.bone_idx[k] = fallback_bone;
			skin.weight[k] = extra;
			return;
		}
	}
}

void RemapVertexSkinToSide (const qr_rig_t *rig, qr_vert_skin_t &skin, uint64_t target_mask, bool keep_target,
                            uint8_t fallback_bone)
{
	float kept_sum = 0.0f;
	float removed_sum = 0.0f;
	for (int k = 0; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
	{
		if (skin.weight[k] <= 0.0f)
			continue;
		const int  p = BoneToPartIdx (rig, skin.bone_idx[k]);
		const bool in_target = (p >= 0 && p < 64 && (target_mask & (1ull << static_cast<uint32_t> (p))) != 0ull);
		if (in_target == keep_target)
			kept_sum += skin.weight[k];
		else
		{
			removed_sum += skin.weight[k];
			skin.weight[k] = 0.0f;
		}
	}

	if (kept_sum <= 1e-4f)
	{
		skin.bone_idx[0] = fallback_bone;
		skin.weight[0] = 1.0f;
		for (int k = 1; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
			skin.weight[k] = 0.0f;
		return;
	}
	if (removed_sum > 1e-4f)
		AddFallbackSkinWeight (skin, fallback_bone, removed_sum);

	float total = 0.0f;
	for (int k = 0; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
		total += skin.weight[k];
	if (total > 1e-6f)
	{
		const float inv = 1.0f / total;
		for (int k = 0; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
			skin.weight[k] *= inv;
	}
}

qr_cut_vert_t MakeSkinnedCapVert (const Vec3 &pos, const Vec3 &nrm, const Vec2 &uv, const qr_vert_skin_t &sk,
                                  const Vec3 *opt_ref_pos = nullptr)
{
	qr_cut_vert_t v {};
	v.uv[0] = uv.x;
	v.uv[1] = uv.y;
	v.color = 0xFFFFFFFFu;
	v.ref_pos[0] = opt_ref_pos ? opt_ref_pos->x : pos.x;
	v.ref_pos[1] = opt_ref_pos ? opt_ref_pos->y : pos.y;
	v.ref_pos[2] = opt_ref_pos ? opt_ref_pos->z : pos.z;
	v.skin = sk;
	v.skin.bind_pos[0] = pos.x;
	v.skin.bind_pos[1] = pos.y;
	v.skin.bind_pos[2] = pos.z;
	v.skin.bind_normal[0] = nrm.x;
	v.skin.bind_normal[1] = nrm.y;
	v.skin.bind_normal[2] = nrm.z;
	return v;
}

qr_cut_vert_t MakeRigidCapVert (const Vec3 &pos, const Vec3 &nrm, const Vec2 &uv, uint8_t bone_idx,
                                const Vec3 *opt_ref_pos = nullptr)
{
	qr_vert_skin_t sk {};
	sk.bone_idx[0] = bone_idx;
	sk.weight[0] = 1.0f;
	return MakeSkinnedCapVert (pos, nrm, uv, sk, opt_ref_pos);
}

void BlendVertSkin (const qr_vert_skin_t &a, const qr_vert_skin_t &b, float t, qr_vert_skin_t &out_skin)
{
	const float u = 1.0f - t;
	struct BW
	{
		uint8_t bone;
		float   w;
	};
	std::array<BW, 8> merged {};
	int               mc = 0;
	auto              accum = [&] (const qr_vert_skin_t &src, float scale) {
		for (int k = 0; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
		{
			if (src.weight[k] <= 0.0f)
				continue;
			bool found = false;
			for (int j = 0; j < mc; j++)
			{
				if (merged[j].bone == src.bone_idx[k])
				{
					merged[j].w += src.weight[k] * scale;
					found = true;
					break;
				}
			}
			if (!found && mc < 8)
				merged[mc++] = {src.bone_idx[k], src.weight[k] * scale};
		}
	};
	accum (a, u);
	accum (b, t);
	std::sort (merged.begin (), merged.begin () + mc, [] (const BW &x, const BW &y) { return x.w > y.w; });

	float sum = 0.0f;
	const int take = std::min (mc, static_cast<int> (QR_RIG_MAX_WEIGHTS));
	for (int k = 0; k < take; k++)
		sum += merged[k].w;
	for (int k = 0; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
	{
		out_skin.bone_idx[k] = 0u;
		out_skin.weight[k] = 0.0f;
	}
	if (sum > 1e-6f)
	{
		for (int k = 0; k < take; k++)
		{
			out_skin.bone_idx[k] = merged[k].bone;
			out_skin.weight[k] = merged[k].w / sum;
		}
	}
	else
	{
		out_skin.bone_idx[0] = a.bone_idx[0];
		out_skin.weight[0] = 1.0f;
	}
}

qr_cut_vert_t LerpCutVert (const qr_cut_vert_t &a, const qr_cut_vert_t &b, float t)
{
	qr_cut_vert_t out {};
	const float   u = 1.0f - t;
	out.uv[0] = a.uv[0] * u + b.uv[0] * t;
	out.uv[1] = a.uv[1] * u + b.uv[1] * t;
	out.color = (t < 0.5f) ? a.color : b.color;
	for (int k = 0; k < 3; k++)
	{
		out.ref_pos[k] = a.ref_pos[k] * u + b.ref_pos[k] * t;
		out.skin.bind_pos[k] = a.skin.bind_pos[k] * u + b.skin.bind_pos[k] * t;
		out.skin.bind_normal[k] = a.skin.bind_normal[k] * u + b.skin.bind_normal[k] * t;
	}
	const Vec3 n = Norm3 ({out.skin.bind_normal[0], out.skin.bind_normal[1], out.skin.bind_normal[2]}, {0, 0, 1});
	out.skin.bind_normal[0] = n.x;
	out.skin.bind_normal[1] = n.y;
	out.skin.bind_normal[2] = n.z;
	BlendVertSkin (a.skin, b.skin, t, out.skin);
	return out;
}

struct CutPlaneCfg
{
	const qr_rig_t *rig;
	Vec3            plane_pos;
	Vec3            plane_n;
	uint64_t        target_mask;
	uint8_t         prox_bone;
	uint8_t         dist_bone;
	bool            pure_geom = false;
};

struct SurfBuild
{
	std::vector<qr_cut_vert_t> verts;
	std::vector<uint32_t>      indices;
	std::vector<int32_t>       src_remap;
};

uint32_t PushRemappedVert (const CutPlaneCfg &cfg, const qr_cut_surface_t &src_surf, uint32_t src_v, bool to_dist,
                           uint8_t fb_bone, SurfBuild &dst)
{
	if (dst.src_remap[src_v] >= 0)
		return static_cast<uint32_t> (dst.src_remap[src_v]);
	qr_cut_vert_t v = src_surf.verts[src_v];
	if (!cfg.pure_geom)
		RemapVertexSkinToSide (cfg.rig, v.skin, cfg.target_mask, to_dist, fb_bone);
	const uint32_t id = static_cast<uint32_t> (dst.verts.size ());
	dst.verts.push_back (v);
	dst.src_remap[src_v] = static_cast<int32_t> (id);
	return id;
}

void EmitSplitTriangles (const uint32_t count, const uint32_t ids[4], SurfBuild &dst)
{
	if (count < 3u)
		return;
	dst.indices.push_back (ids[0]);
	dst.indices.push_back (ids[1]);
	dst.indices.push_back (ids[2]);
	if (count == 4u)
	{
		dst.indices.push_back (ids[0]);
		dst.indices.push_back (ids[2]);
		dst.indices.push_back (ids[3]);
	}
}

qr_cut_vert_t MakeCrossingVert (const qr_cut_vert_t &va, const qr_cut_vert_t &vb, float t, const Vec3 &pos3,
                                uint8_t rigid_bone)
{
	qr_cut_vert_t v = LerpCutVert (va, vb, t);
	v.skin.bind_pos[0] = pos3.x;
	v.skin.bind_pos[1] = pos3.y;
	v.skin.bind_pos[2] = pos3.z;
	v.skin.bone_idx[0] = rigid_bone;
	v.skin.weight[0] = 1.0f;
	for (int q = 1; q < static_cast<int> (QR_RIG_MAX_WEIGHTS); q++)
		v.skin.weight[q] = 0.0f;
	return v;
}

using WeldGridMap = std::unordered_map<uint64_t, std::vector<uint32_t>>;

uint64_t PackWeldCellKey (int ix, int iy, int iz)
{
	const uint64_t ux = static_cast<uint64_t> (ix + 524288) & 0xFFFFFull;
	const uint64_t uy = static_cast<uint64_t> (iy + 524288) & 0xFFFFFull;
	const uint64_t uz = static_cast<uint64_t> (iz + 524288) & 0xFFFFFull;
	return (ux << 40) | (uy << 20) | uz;
}

uint32_t WeldPosInGrid (const Vec3 &p, float eps, std::vector<Vec3> &canon, WeldGridMap &grid)
{
	const float cell_inv = 1.0f / std::max (eps, 0.25f);
	const float eps2 = eps * eps;
	const int   cx = static_cast<int> (std::floor (p.x * cell_inv));
	const int   cy = static_cast<int> (std::floor (p.y * cell_inv));
	const int   cz = static_cast<int> (std::floor (p.z * cell_inv));

	for (int dx = -1; dx <= 1; dx++)
	{
		for (int dy = -1; dy <= 1; dy++)
		{
			for (int dz = -1; dz <= 1; dz++)
			{
				const auto it = grid.find (PackWeldCellKey (cx + dx, cy + dy, cz + dz));
				if (it == grid.end ())
					continue;
				for (uint32_t wid : it->second)
				{
					if (LenSq3 (Sub3 (canon[wid], p)) <= eps2)
						return wid;
				}
			}
		}
	}

	const uint32_t nid = static_cast<uint32_t> (canon.size ());
	canon.push_back (p);
	grid[PackWeldCellKey (cx, cy, cz)].push_back (nid);
	return nid;
}

uint32_t DsuFind (std::vector<uint32_t> &parent, uint32_t x)
{
	while (parent[x] != x)
	{
		parent[x] = parent[parent[x]];
		x = parent[x];
	}
	return x;
}

void DsuUnite (std::vector<uint32_t> &parent, uint32_t a, uint32_t b)
{
	const uint32_t ra = DsuFind (parent, a);
	const uint32_t rb = DsuFind (parent, b);
	if (ra != rb)
		parent[rb] = ra;
}

void WeldPieceBindPositions (const qr_cut_piece_t &piece, float eps, std::vector<Vec3> &canon,
                             std::vector<std::vector<uint32_t>> &out_v2w)
{
	WeldGridMap grid;
	canon.clear ();
	out_v2w.assign (piece.num_surfaces, {});
	for (uint32_t s = 0u; s < piece.num_surfaces; s++)
	{
		const qr_cut_surface_t &ss = piece.surfaces[s];
		out_v2w[s].resize (ss.num_verts, 0u);
		for (uint32_t v = 0u; v < ss.num_verts; v++)
		{
			const Vec3 p {ss.verts[v].skin.bind_pos[0], ss.verts[v].skin.bind_pos[1],
			              ss.verts[v].skin.bind_pos[2]};
			out_v2w[s][v] = WeldPosInGrid (p, eps, canon, grid);
		}
	}
}

struct WeldedCutField
{
	std::vector<Vec3>                          canon_pos;
	std::vector<Vec3>                          canon_ref_pos;
	std::vector<qr_vert_skin_t>                canon_skin;
	std::vector<float>                         canon_s;
	std::vector<std::vector<uint32_t>>         surf_v2w;
	std::vector<uint32_t>                      cap_v2w;
	std::unordered_map<uint64_t, uint32_t>     cross_map;
	std::vector<Vec3>                          cross_pos;
	std::vector<Vec3>                          cross_ref_pos;
	std::vector<Vec3>                          cross_outward_n;
	std::vector<qr_vert_skin_t>                cross_skin;
	std::vector<std::pair<uint32_t, uint32_t>> dir_edges;
};

void WeldCutSurfaceVerts (const CutPlaneCfg &cfg, const qr_cut_surface_t &ss, WeldGridMap &grid,
                          WeldedCutField &out_wf, std::vector<float> &canon_wmax, std::vector<uint32_t> &out_v2w)
{
	out_v2w.resize (ss.num_verts, 0u);
	for (uint32_t v = 0u; v < ss.num_verts; v++)
	{
		const Vec3     p {ss.verts[v].skin.bind_pos[0], ss.verts[v].skin.bind_pos[1],
		                  ss.verts[v].skin.bind_pos[2]};
		const Vec3     rp {ss.verts[v].ref_pos[0], ss.verts[v].ref_pos[1], ss.verts[v].ref_pos[2]};
		const uint32_t w = WeldPosInGrid (p, 0.05f, out_wf.canon_pos, grid);
		out_v2w[v] = w;
		if (w >= canon_wmax.size ())
		{
			canon_wmax.resize (w + 1u, 0.0f);
			out_wf.canon_skin.resize (w + 1u, ss.verts[v].skin);
			out_wf.canon_ref_pos.resize (w + 1u, rp);
		}
		if (!cfg.pure_geom && cfg.rig)
		{
			const float ws = SubtreeWeightSum (cfg.rig, ss.verts[v].skin, cfg.target_mask);
			canon_wmax[w] = std::max (canon_wmax[w], ws);
		}
	}
}

void BuildWeldedCutField (const CutPlaneCfg &cfg, const qr_cut_piece_t &src, WeldedCutField &out_wf)
{
	WeldGridMap        grid;
	std::vector<float> canon_wmax;
	out_wf.surf_v2w.resize (src.num_surfaces);

	for (uint32_t s = 0u; s < src.num_surfaces; s++)
		WeldCutSurfaceVerts (cfg, src.surfaces[s], grid, out_wf, canon_wmax, out_wf.surf_v2w[s]);
	if (cfg.pure_geom && src.meat_cap.verts && src.meat_cap.num_verts > 0u)
		WeldCutSurfaceVerts (cfg, src.meat_cap, grid, out_wf, canon_wmax, out_wf.cap_v2w);

	out_wf.canon_s.resize (out_wf.canon_pos.size (), 0.0f);
	for (size_t w = 0u; w < out_wf.canon_pos.size (); w++)
	{
		const float d_plane = Dot3 (Sub3 (out_wf.canon_pos[w], cfg.plane_pos), cfg.plane_n);
		float       sv = d_plane;
		if (!cfg.pure_geom)
		{
			const float w_sub = canon_wmax[w];
			const float penalty = (w_sub < 0.45f) ? (((0.45f - w_sub) / 0.45f) * 180.0f) : 0.0f;
			sv -= penalty;
		}
		if (std::fabs (sv) < 1e-4f)
			sv = -1e-4f;
		out_wf.canon_s[w] = sv;
	}
}

uint32_t GetOrCreateCrossId (uint32_t wi, uint32_t wj, WeldedCutField &wf, const Vec3 *opt_outward_n = nullptr)
{
	const uint32_t wlo = std::min (wi, wj);
	const uint32_t whi = std::max (wi, wj);
	const uint64_t key = (static_cast<uint64_t> (wlo) << 32) | static_cast<uint64_t> (whi);
	const auto     it = wf.cross_map.find (key);
	if (it != wf.cross_map.end ())
		return it->second;

	const float slo = wf.canon_s[wlo];
	const float shi = wf.canon_s[whi];
	const float denom = slo - shi;
	const float t = (std::fabs (denom) > 1e-6f) ? std::clamp (slo / denom, 0.0f, 1.0f) : 0.5f;
	const Vec3  mp = Add3 (wf.canon_pos[wlo], Scale3 (Sub3 (wf.canon_pos[whi], wf.canon_pos[wlo]), t));
	const Vec3  mrp =
	    (wlo < wf.canon_ref_pos.size () && whi < wf.canon_ref_pos.size ())
	        ? Add3 (wf.canon_ref_pos[wlo], Scale3 (Sub3 (wf.canon_ref_pos[whi], wf.canon_ref_pos[wlo]), t))
	        : mp;
	qr_vert_skin_t mskin {};
	if (wlo < wf.canon_skin.size () && whi < wf.canon_skin.size ())
		BlendVertSkin (wf.canon_skin[wlo], wf.canon_skin[whi], t, mskin);
	const uint32_t cid = static_cast<uint32_t> (wf.cross_pos.size ());
	wf.cross_pos.push_back (mp);
	wf.cross_ref_pos.push_back (mrp);
	if (opt_outward_n)
		wf.cross_outward_n.push_back (*opt_outward_n);
	wf.cross_skin.push_back (mskin);
	wf.cross_map[key] = cid;
	return cid;
}

struct SurfSliceCtx
{
	const CutPlaneCfg                                      &cfg;
	const qr_cut_surface_t                                 &src_surf;
	const std::vector<uint32_t>                            &v2w;
	WeldedCutField                                         &wf;
	SurfBuild                                              &prox;
	SurfBuild                                              &dist;
	std::unordered_map<uint64_t, std::pair<uint32_t, uint32_t>> surf_cross;
};

void EmitEdgeCrossingVert (SurfSliceCtx &ctx, uint32_t vi, uint32_t vj, uint32_t cid, uint32_t &out_pvid,
                           uint32_t &out_dvid)
{
	const auto it = ctx.surf_cross.find (static_cast<uint64_t> (cid));
	if (it != ctx.surf_cross.end ())
	{
		out_pvid = it->second.first;
		out_dvid = it->second.second;
		return;
	}

	const float si = ctx.wf.canon_s[ctx.v2w[vi]];
	const float sj = ctx.wf.canon_s[ctx.v2w[vj]];
	const float denom = si - sj;
	const float t_edge = (std::fabs (denom) > 1e-6f) ? std::clamp (si / denom, 0.0f, 1.0f) : 0.5f;
	qr_cut_vert_t mp = ctx.cfg.pure_geom
	                       ? LerpCutVert (ctx.src_surf.verts[vi], ctx.src_surf.verts[vj], t_edge)
	                       : MakeCrossingVert (ctx.src_surf.verts[vi], ctx.src_surf.verts[vj], t_edge,
	                                           ctx.wf.cross_pos[cid], ctx.cfg.prox_bone);
	if (ctx.cfg.pure_geom)
	{
		mp.skin.bind_pos[0] = ctx.wf.cross_pos[cid].x;
		mp.skin.bind_pos[1] = ctx.wf.cross_pos[cid].y;
		mp.skin.bind_pos[2] = ctx.wf.cross_pos[cid].z;
	}
	if (cid < ctx.wf.cross_ref_pos.size ())
	{
		mp.ref_pos[0] = ctx.wf.cross_ref_pos[cid].x;
		mp.ref_pos[1] = ctx.wf.cross_ref_pos[cid].y;
		mp.ref_pos[2] = ctx.wf.cross_ref_pos[cid].z;
	}
	qr_cut_vert_t md = mp;
	if (!ctx.cfg.pure_geom)
		md.skin.bone_idx[0] = ctx.cfg.dist_bone;

	out_pvid = static_cast<uint32_t> (ctx.prox.verts.size ());
	ctx.prox.verts.push_back (mp);
	out_dvid = static_cast<uint32_t> (ctx.dist.verts.size ());
	ctx.dist.verts.push_back (md);
	ctx.surf_cross[static_cast<uint64_t> (cid)] = {out_pvid, out_dvid};
}

void PushWholeTriIndices (const CutPlaneCfg &cfg, const qr_cut_surface_t &src_surf, const uint32_t tri_idx[3],
                          bool to_dist, uint8_t fb_bone, SurfBuild &dst)
{
	for (int k = 0; k < 3; k++)
		dst.indices.push_back (PushRemappedVert (cfg, src_surf, tri_idx[k], to_dist, fb_bone, dst));
}

struct TriClipAcc
{
	std::array<uint32_t, 4> pids {};
	uint32_t                pc = 0u;
	std::array<uint32_t, 4> dids {};
	uint32_t                dc = 0u;
	int                     c_enter = -1;
	int                     c_exit = -1;
};

void CollectTriangleCrossings (SurfSliceCtx &ctx, const uint32_t tri_idx[3], const float s[3],
                               const Vec3 *out_n_ptr, TriClipAcc &acc)
{
	for (int i = 0; i < 3; i++)
	{
		const int  j = (i + 1) % 3;
		const bool in_i = (s[i] >= 0.0f);
		if (!in_i)
			acc.pids[acc.pc++] = PushRemappedVert (ctx.cfg, ctx.src_surf, tri_idx[i], false, ctx.cfg.prox_bone, ctx.prox);
		else
			acc.dids[acc.dc++] = PushRemappedVert (ctx.cfg, ctx.src_surf, tri_idx[i], true, ctx.cfg.dist_bone, ctx.dist);

		if (in_i == (s[j] >= 0.0f))
			continue;

		const uint32_t cid = GetOrCreateCrossId (ctx.v2w[tri_idx[i]], ctx.v2w[tri_idx[j]], ctx.wf, out_n_ptr);
		uint32_t       pvid = 0u, dvid = 0u;
		EmitEdgeCrossingVert (ctx, tri_idx[i], tri_idx[j], cid, pvid, dvid);
		acc.pids[acc.pc++] = pvid;
		acc.dids[acc.dc++] = dvid;
		if (!in_i)
			acc.c_enter = static_cast<int> (cid);
		else
			acc.c_exit = static_cast<int> (cid);
	}
}

bool TryPushWholeFieldTriangle (SurfSliceCtx &ctx, const uint32_t tri_idx[3], uint8_t tag, float sign_mul, float out_s[3])
{
	if (tag == 0u || tag == 1u)
	{
		const bool to_dist = (tag == 1u);
		PushWholeTriIndices (ctx.cfg, ctx.src_surf, tri_idx, to_dist, to_dist ? ctx.cfg.dist_bone : ctx.cfg.prox_bone,
		                     to_dist ? ctx.dist : ctx.prox);
		return true;
	}
	for (int k = 0; k < 3; k++)
		out_s[k] = sign_mul * ctx.wf.canon_s[ctx.v2w[tri_idx[k]]];
	const bool all_neg = (out_s[0] < 0.0f) && (out_s[1] < 0.0f) && (out_s[2] < 0.0f);
	const bool all_pos = (out_s[0] >= 0.0f) && (out_s[1] >= 0.0f) && (out_s[2] >= 0.0f);
	if (!all_neg && !all_pos)
		return false;
	PushWholeTriIndices (ctx.cfg, ctx.src_surf, tri_idx, all_pos, all_pos ? ctx.cfg.dist_bone : ctx.cfg.prox_bone,
	                     all_pos ? ctx.dist : ctx.prox);
	return true;
}

void ClipFieldTriangle (SurfSliceCtx &ctx, const uint32_t tri_idx[3], uint8_t tag = 255u,
                        const Vec3 *opt_plane_n = nullptr)
{
	const float sign_mul = (tag == 3u) ? -1.0f : 1.0f;
	float       s[3] {};
	if (TryPushWholeFieldTriangle (ctx, tri_idx, tag, sign_mul, s))
		return;

	const Vec3  out_n = opt_plane_n ? ((tag == 3u) ? Scale3 (*opt_plane_n, -1.0f) : *opt_plane_n) : Vec3 {};
	const Vec3 *out_n_ptr = (tag == 2u || tag == 3u) ? &out_n : nullptr;

	TriClipAcc acc {};
	CollectTriangleCrossings (ctx, tri_idx, s, out_n_ptr, acc);
	EmitSplitTriangles (acc.pc, acc.pids.data (), ctx.prox);
	EmitSplitTriangles (acc.dc, acc.dids.data (), ctx.dist);
	if (acc.c_enter >= 0 && acc.c_exit >= 0 && acc.c_enter != acc.c_exit)
		ctx.wf.dir_edges.emplace_back (static_cast<uint32_t> (acc.c_exit), static_cast<uint32_t> (acc.c_enter));
}

float Cross2 (const Vec2 &o, const Vec2 &a, const Vec2 &b)
{
	return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
}

bool PointInTri2D (const Vec2 &p, const Vec2 &a, const Vec2 &b, const Vec2 &c)
{
	const float c0 = Cross2 (a, b, p);
	const float c1 = Cross2 (b, c, p);
	const float c2 = Cross2 (c, a, p);
	return (c0 >= -1e-5f && c1 >= -1e-5f && c2 >= -1e-5f);
}

void BuildConvexHullIndexed2D (const std::vector<Vec2> &pts, std::vector<uint32_t> poly,
                               std::vector<std::array<uint32_t, 3>> &out_tris)
{
	if (poly.size () < 3u)
		return;
	std::sort (poly.begin (), poly.end (), [&pts] (uint32_t ia, uint32_t ib) {
		const Vec2 &a = pts[ia];
		const Vec2 &b = pts[ib];
		return (a.x != b.x) ? (a.x < b.x) : (a.y < b.y);
	});
	poly.erase (std::unique (poly.begin (), poly.end (), [&pts] (uint32_t ia, uint32_t ib) {
		return std::hypot (pts[ia].x - pts[ib].x, pts[ia].y - pts[ib].y) < 1e-3f;
	}), poly.end ());
	if (poly.size () < 3u)
		return;

	std::vector<uint32_t> h (2u * poly.size ());
	size_t                k = 0u;
	for (uint32_t idx : poly)
	{
		while (k >= 2u && Cross2 (pts[h[k - 2u]], pts[h[k - 1u]], pts[idx]) <= 0.0f)
			k--;
		h[k++] = idx;
	}
	const size_t t = k + 1u;
	for (size_t i = poly.size (); i > 0u; i--)
	{
		const uint32_t idx = poly[i - 1u];
		while (k >= t && Cross2 (pts[h[k - 2u]], pts[h[k - 1u]], pts[idx]) <= 0.0f)
			k--;
		h[k++] = idx;
	}
	if (k > 1u)
		k--;
	h.resize (k);
	for (size_t i = 1u; i + 1u < h.size (); i++)
		out_tris.push_back ({h[0], h[i], h[i + 1u]});
}

int FindNextChainEdge (const std::vector<std::pair<uint32_t, uint32_t>> &edges,
                       const std::unordered_map<uint32_t, std::vector<size_t>> &adj,
                       const std::vector<Vec3> &pts, const std::vector<uint8_t> &used, uint32_t cur,
                       float max_snap_d2)
{
	const auto it = adj.find (cur);
	if (it != adj.end ())
	{
		for (size_t ei : it->second)
		{
			if (!used[ei])
				return static_cast<int> (ei);
		}
	}

	int   best = -1;
	float best_d2 = max_snap_d2;
	for (size_t ei = 0u; ei < edges.size (); ei++)
	{
		if (used[ei])
			continue;
		const float d2 = LenSq3 (Sub3 (pts[edges[ei].first], pts[cur]));
		if (d2 < best_d2)
		{
			best_d2 = d2;
			best = static_cast<int> (ei);
		}
	}
	return best;
}

using UndirectedAdjMap = std::unordered_map<uint32_t, std::vector<std::pair<size_t, uint32_t>>>;

bool FindUnusedUndirectedNext (const UndirectedAdjMap &uadj, const std::vector<uint8_t> &used, uint32_t cur,
                               int &out_ei, uint32_t &out_next)
{
	out_ei = -1;
	const auto it = uadj.find (cur);
	if (it == uadj.end ())
		return false;
	for (const auto &pr : it->second)
	{
		if (!used[pr.first])
		{
			out_ei = static_cast<int> (pr.first);
			out_next = pr.second;
			return true;
		}
	}
	return false;
}

void TraceSingleUndirectedLoop (const std::vector<std::pair<uint32_t, uint32_t>> &edges, const std::vector<Vec3> &pts,
                                 const UndirectedAdjMap &uadj, size_t start_ei, std::vector<uint8_t> &used,
                                 float max_close_d, std::vector<std::vector<uint32_t>> &out_loops)
{
	used[start_ei] = 1u;
	const uint32_t        start = edges[start_ei].first;
	uint32_t              cur = edges[start_ei].second;
	std::vector<uint32_t> lp {start};
	if (cur != start)
		lp.push_back (cur);

	while (cur != start && lp.size () <= edges.size () + 2u)
	{
		int      best_ei = -1;
		uint32_t best_next = 0u;
		if (!FindUnusedUndirectedNext (uadj, used, cur, best_ei, best_next))
			break;
		used[best_ei] = 1u;
		cur = best_next;
		if (cur == start || LenSq3 (Sub3 (pts[cur], pts[start])) < 0.0025f)
		{
			cur = start;
			break;
		}
		lp.push_back (cur);
	}
	if (lp.size () >= 3u && (cur == start || Len3 (Sub3 (pts[lp.back ()], pts[start])) <= max_close_d))
		out_loops.push_back (std::move (lp));
}

void AppendFallbackUndirectedLoops (const std::vector<std::pair<uint32_t, uint32_t>> &edges,
                                    const std::vector<Vec3> &pts, std::vector<uint8_t> &used,
                                    std::vector<std::vector<uint32_t>> &out_loops, float max_close_d)
{
	const size_t     n = edges.size ();
	UndirectedAdjMap uadj;
	for (size_t i = 0u; i < n; i++)
	{
		if (used[i])
			continue;
		uadj[edges[i].first].emplace_back (i, edges[i].second);
		uadj[edges[i].second].emplace_back (i, edges[i].first);
	}
	for (size_t si = 0u; si < n; si++)
	{
		if (!used[si])
			TraceSingleUndirectedLoop (edges, pts, uadj, si, used, max_close_d, out_loops);
	}
}

struct DirChainCfg
{
	const std::vector<std::pair<uint32_t, uint32_t>>        &edges;
	const std::vector<Vec3>                                 &pts;
	const std::unordered_map<uint32_t, std::vector<size_t>> &adj;
	float                                                    max_snap_d2;
	float                                                    max_close_d;
	bool                                                     undirected_fallback;
};

void TraceSingleDirectedLoop (const DirChainCfg &cfg, size_t start_ei, std::vector<uint8_t> &used,
                               std::vector<std::vector<uint32_t>> &out_loops)
{
	std::vector<size_t> walk {start_ei};
	used[start_ei] = 1u;
	const uint32_t        start = cfg.edges[start_ei].first;
	uint32_t              cur = cfg.edges[start_ei].second;
	std::vector<uint32_t> lp {start};
	if (cur != start)
		lp.push_back (cur);

	while (cur != start && lp.size () <= cfg.edges.size () + 2u)
	{
		const int next_e = FindNextChainEdge (cfg.edges, cfg.adj, cfg.pts, used, cur, cfg.max_snap_d2);
		if (next_e < 0)
			break;
		used[next_e] = 1u;
		walk.push_back (static_cast<size_t> (next_e));
		cur = cfg.edges[next_e].second;
		if (cur == start || LenSq3 (Sub3 (cfg.pts[cur], cfg.pts[start])) < 0.0025f)
		{
			cur = start;
			break;
		}
		lp.push_back (cur);
	}
	if (lp.size () >= 3u && (cur == start || Len3 (Sub3 (cfg.pts[lp.back ()], cfg.pts[start])) <= cfg.max_close_d))
		out_loops.push_back (std::move (lp));
	else if (cfg.undirected_fallback)
	{
		for (size_t wi : walk)
			used[wi] = 0u;
	}
}

void ChainDirectedIdLoops (const std::vector<std::pair<uint32_t, uint32_t>> &edges, const std::vector<Vec3> &pts,
                           std::vector<std::vector<uint32_t>> &out_loops, float max_snap_d2 = 0.25f,
                           bool undirected_fallback = false)
{
	out_loops.clear ();
	if (edges.empty ())
		return;

	std::unordered_map<uint32_t, std::vector<size_t>> adj;
	for (size_t i = 0u; i < edges.size (); i++)
		adj[edges[i].first].push_back (i);

	const float          max_close_d = undirected_fallback ? 20.0f : std::max (2.5f, std::sqrt (max_snap_d2) * 1.25f);
	const DirChainCfg    cfg {edges, pts, adj, max_snap_d2, max_close_d, undirected_fallback};
	std::vector<uint8_t> used (edges.size (), 0u);
	for (size_t si = 0u; si < edges.size (); si++)
	{
		if (!used[si])
			TraceSingleDirectedLoop (cfg, si, used, out_loops);
	}
	if (undirected_fallback)
		AppendFallbackUndirectedLoops (edges, pts, used, out_loops, max_close_d);
}

int FindConvexEarIdx2D (const std::vector<Vec2> &pts, const std::vector<uint32_t> &poly)
{
	for (size_t i = 0u; i < poly.size (); i++)
	{
		const uint32_t ip = poly[(i + poly.size () - 1u) % poly.size ()];
		const uint32_t ic = poly[i];
		const uint32_t in = poly[(i + 1u) % poly.size ()];
		if (Cross2 (pts[ip], pts[ic], pts[in]) <= 1e-5f)
			continue;
		bool contains = false;
		for (size_t j = 0u; j < poly.size (); j++)
		{
			const uint32_t ij = poly[j];
			if (ij != ip && ij != ic && ij != in && PointInTri2D (pts[ij], pts[ip], pts[ic], pts[in]))
			{
				contains = true;
				break;
			}
		}
		if (!contains)
			return static_cast<int> (i);
	}
	return -1;
}

void EarClipIndexedPolygon2D (const std::vector<Vec2> &pts, std::vector<std::array<uint32_t, 3>> &out_tris)
{
	out_tris.clear ();
	if (pts.size () < 3u)
		return;

	double area2 = 0.0;
	for (size_t i = 0u; i < pts.size (); i++)
	{
		const Vec2 &p0 = pts[i];
		const Vec2 &p1 = pts[(i + 1u) % pts.size ()];
		area2 += static_cast<double> (p0.x) * p1.y - static_cast<double> (p1.x) * p0.y;
	}
	if (std::fabs (area2) < 0.05)
		return;

	std::vector<uint32_t> poly (pts.size ());
	for (size_t i = 0u; i < pts.size (); i++)
		poly[i] = static_cast<uint32_t> (i);
	if (area2 < 0.0)
		std::reverse (poly.begin (), poly.end ());

	int guard = static_cast<int> (poly.size ()) * 4 + 8;
	while (poly.size () >= 3u && guard-- > 0)
	{
		if (poly.size () == 3u)
		{
			out_tris.push_back ({poly[0], poly[1], poly[2]});
			return;
		}
		const int best = FindConvexEarIdx2D (pts, poly);
		if (best < 0)
		{
			BuildConvexHullIndexed2D (pts, poly, out_tris);
			return;
		}
		const size_t bi = static_cast<size_t> (best);
		const size_t ip = (bi + poly.size () - 1u) % poly.size ();
		const size_t in = (bi + 1u) % poly.size ();
		out_tris.push_back ({poly[ip], poly[bi], poly[in]});
		poly.erase (poly.begin () + static_cast<ptrdiff_t> (bi));
	}
}

void AppendCapTrisToSurface (qr_cut_surface_t &dst, const std::vector<qr_cut_vert_t> &v,
                             const std::vector<uint32_t> &idx)
{
	if (v.empty () || idx.empty ())
		return;
	const uint32_t old_v = dst.num_verts;
	const uint32_t old_i = dst.num_indices;
	void *nv = std::realloc (dst.verts, static_cast<size_t> (old_v + v.size ()) * sizeof (qr_cut_vert_t));
	if (!nv)
		return;
	dst.verts = static_cast<qr_cut_vert_t *> (nv);
	void *ni = std::realloc (dst.indices, static_cast<size_t> (old_i + idx.size ()) * sizeof (uint32_t));
	if (!ni)
		return;
	dst.indices = static_cast<uint32_t *> (ni);
	std::memcpy (dst.verts + old_v, v.data (), v.size () * sizeof (qr_cut_vert_t));
	for (size_t k = 0u; k < idx.size (); k++)
		dst.indices[old_i + k] = old_v + idx[k];
	dst.num_verts = old_v + static_cast<uint32_t> (v.size ());
	dst.num_indices = old_i + static_cast<uint32_t> (idx.size ());
}

Vec3 ComputeLoopNewellNormal (const std::vector<Vec3> &pts, Vec3 &out_centroid)
{
	Vec3 newell {};
	Vec3 sum {};
	for (size_t i = 0u; i < pts.size (); i++)
	{
		const Vec3 &p0 = pts[i];
		const Vec3 &p1 = pts[(i + 1u) % pts.size ()];
		sum = Add3 (sum, p0);
		newell.x += (p0.y - p1.y) * (p0.z + p1.z);
		newell.y += (p0.z - p1.z) * (p0.x + p1.x);
		newell.z += (p0.x - p1.x) * (p0.y + p1.y);
	}
	const float inv = !pts.empty () ? (1.0f / static_cast<float> (pts.size ())) : 1.0f;
	out_centroid = Scale3 (sum, inv);
	return newell;
}

struct CapEmitCfg
{
	Vec3              fallback_n;
	const float      *meat_uv_box;
	uint8_t           prox_bone;
	uint8_t           dist_bone;
	bool              use_vertex_skins;
	qr_cut_surface_t *prox_cap;
	qr_cut_surface_t *dist_cap;
};

struct CapSideDesc
{
	const std::vector<Vec3>                  &loop_pts;
	const std::vector<Vec3>                  *loop_ref_pts = nullptr;
	const std::vector<qr_vert_skin_t>        *loop_skins = nullptr;
	const std::vector<Vec2>                  &pts2d;
	const std::vector<std::array<uint32_t, 3>> &tris_idx;
	const float                              *uv_bounds = nullptr;
	const float                              *meat_uv_box = nullptr;
	Vec3                                      nrm {};
	uint8_t                                   bone_idx = 0u;
	bool                                      flip_winding = false;
};

void AppendOrientedCapSide (const CapSideDesc &desc, qr_cut_surface_t &dst_cap)
{
	const float                span_u = std::max (desc.uv_bounds[1] - desc.uv_bounds[0], 1e-3f);
	const float                span_v = std::max (desc.uv_bounds[3] - desc.uv_bounds[2], 1e-3f);
	std::vector<qr_cut_vert_t> cv;
	std::vector<uint32_t>      ci;
	cv.reserve (desc.loop_pts.size ());
	ci.reserve (desc.tris_idx.size () * 3u);

	for (size_t i = 0u; i < desc.loop_pts.size (); i++)
	{
		const Vec2 &p2 = desc.pts2d[i];
		const Vec2  uv {
		    desc.meat_uv_box[0] + ((p2.x - desc.uv_bounds[0]) / span_u) * (desc.meat_uv_box[2] - desc.meat_uv_box[0]),
		    desc.meat_uv_box[1] + ((p2.y - desc.uv_bounds[2]) / span_v) * (desc.meat_uv_box[3] - desc.meat_uv_box[1]),
		};
		const Vec3 *rp =
		    (desc.loop_ref_pts && i < desc.loop_ref_pts->size ()) ? &(*desc.loop_ref_pts)[i] : nullptr;
		if (desc.loop_skins && i < desc.loop_skins->size ())
			cv.push_back (MakeSkinnedCapVert (desc.loop_pts[i], desc.nrm, uv, (*desc.loop_skins)[i], rp));
		else
			cv.push_back (MakeRigidCapVert (desc.loop_pts[i], desc.nrm, uv, desc.bone_idx, rp));
	}
	for (const auto &t : desc.tris_idx)
	{
		ci.push_back (t[0]);
		ci.push_back (desc.flip_winding ? t[2] : t[1]);
		ci.push_back (desc.flip_winding ? t[1] : t[2]);
	}
	AppendCapTrisToSurface (dst_cap, cv, ci);
}

void SimplifyCollinearLoop3D (std::vector<Vec3> &pts, std::vector<Vec3> *ref_pts, std::vector<qr_vert_skin_t> *skins)
{
	if (pts.size () < 4u)
		return;
	bool changed = true;
	while (changed && pts.size () >= 4u)
	{
		changed = false;
		for (size_t i = 0u; i < pts.size (); i++)
		{
			const size_t ip = (i + pts.size () - 1u) % pts.size ();
			const size_t in = (i + 1u) % pts.size ();
			const Vec3   d0 = Sub3 (pts[i], pts[ip]);
			const Vec3   d1 = Sub3 (pts[in], pts[i]);
			const float  l0 = Len3 (d0);
			const float  l1 = Len3 (d1);
			if (l0 < 0.02f || l1 < 0.02f ||
			    (Len3 (Cross3 (d0, d1)) <= 1e-4f * std::max (l0 * l1, 1e-4f) && Dot3 (d0, d1) >= 0.0f))
			{
				pts.erase (pts.begin () + static_cast<ptrdiff_t> (i));
				if (ref_pts && i < ref_pts->size ())
					ref_pts->erase (ref_pts->begin () + static_cast<ptrdiff_t> (i));
				if (skins && i < skins->size ())
					skins->erase (skins->begin () + static_cast<ptrdiff_t> (i));
				changed = true;
				break;
			}
		}
	}
}

void EmitCapForLoop3D (std::vector<Vec3> loop_pts, std::vector<Vec3> *loop_ref_pts,
                       std::vector<qr_vert_skin_t> *loop_skins, const CapEmitCfg &cfg)
{
	SimplifyCollinearLoop3D (loop_pts, loop_ref_pts, loop_skins);
	if (loop_pts.size () < 3u || (!cfg.prox_cap && !cfg.dist_cap))
		return;

	Vec3       centroid {};
	const Vec3 newell = ComputeLoopNewellNormal (loop_pts, centroid);
	if (Len3 (newell) < 0.05f)
		return;

	Vec3 cap_n = Norm3 (newell, cfg.fallback_n);
	if (Dot3 (cap_n, cfg.fallback_n) < 0.0f)
		cap_n = Scale3 (cap_n, -1.0f);

	Vec3 axis_t, axis_b;
	ComputeBasisFromNormal (cap_n, axis_t, axis_b);

	std::vector<Vec2> pts2d (loop_pts.size ());
	float             uv_bounds[4] {1e30f, -1e30f, 1e30f, -1e30f};
	for (size_t i = 0u; i < loop_pts.size (); i++)
	{
		const Vec3 rel = Sub3 (loop_pts[i], centroid);
		const Vec2 p2 {Dot3 (rel, axis_t), Dot3 (rel, axis_b)};
		pts2d[i] = p2;
		uv_bounds[0] = std::min (uv_bounds[0], p2.x);
		uv_bounds[1] = std::max (uv_bounds[1], p2.x);
		uv_bounds[2] = std::min (uv_bounds[2], p2.y);
		uv_bounds[3] = std::max (uv_bounds[3], p2.y);
	}

	std::vector<std::array<uint32_t, 3>> tris_idx;
	EarClipIndexedPolygon2D (pts2d, tris_idx);
	if (tris_idx.empty ())
		return;

	const std::vector<qr_vert_skin_t> *sk = cfg.use_vertex_skins ? loop_skins : nullptr;
	if (cfg.prox_cap)
		AppendOrientedCapSide (CapSideDesc {loop_pts, loop_ref_pts, sk, pts2d, tris_idx, uv_bounds, cfg.meat_uv_box,
		                                    cap_n, cfg.prox_bone, false},
		                       *cfg.prox_cap);
	if (cfg.dist_cap)
		AppendOrientedCapSide (CapSideDesc {loop_pts, loop_ref_pts, sk, pts2d, tris_idx, uv_bounds, cfg.meat_uv_box,
		                                    Scale3 (cap_n, -1.0f), cfg.dist_bone, true},
		                       *cfg.dist_cap);
}

void EmitMeatCapsFromCutField (const WeldedCutField &wf, const Vec3 &plane_n, const float meat_uv_box[4],
                               uint8_t prox_bone, uint8_t dist_bone, bool use_vertex_skins,
                               qr_cut_surface_t &prox_cap, qr_cut_surface_t &dist_cap)
{
	std::vector<std::vector<uint32_t>> loops;
	ChainDirectedIdLoops (wf.dir_edges, wf.cross_pos, loops, use_vertex_skins ? 1.44f : 0.25f, use_vertex_skins);
	const CapEmitCfg cfg {plane_n, meat_uv_box, prox_bone, dist_bone, use_vertex_skins, &prox_cap, &dist_cap};
	for (const auto &lp : loops)
	{
		std::vector<Vec3>           pts3;
		std::vector<Vec3>           ref_pts3;
		std::vector<qr_vert_skin_t> skins;
		pts3.reserve (lp.size ());
		ref_pts3.reserve (lp.size ());
		skins.reserve (lp.size ());
		for (uint32_t cid : lp)
		{
			pts3.push_back (wf.cross_pos[cid]);
			if (cid < wf.cross_ref_pos.size ())
				ref_pts3.push_back (wf.cross_ref_pos[cid]);
			else
				ref_pts3.push_back (wf.cross_pos[cid]);
			if (use_vertex_skins && cid < wf.cross_skin.size ())
				skins.push_back (wf.cross_skin[cid]);
		}
		CapEmitCfg loop_cfg = cfg;
		if (!lp.empty () && lp[0] < wf.cross_outward_n.size ())
			loop_cfg.fallback_n = wf.cross_outward_n[lp[0]];
		EmitCapForLoop3D (std::move (pts3), &ref_pts3, use_vertex_skins ? &skins : nullptr, loop_cfg);
	}
}

void AccumulatePieceHalfEdges (const qr_cut_surface_t &surf, std::vector<Vec3> &canon,
                               std::vector<Vec3> &canon_ref, std::vector<qr_vert_skin_t> &canon_skin, WeldGridMap &grid,
                               std::unordered_map<uint64_t, uint32_t> &he_counts)
{
	if (!surf.verts || !surf.indices || surf.num_verts == 0u || surf.num_indices < 3u)
		return;
	std::vector<uint32_t> v2w (surf.num_verts, 0u);
	for (uint32_t v = 0u; v < surf.num_verts; v++)
	{
		const Vec3 p {surf.verts[v].skin.bind_pos[0], surf.verts[v].skin.bind_pos[1],
		              surf.verts[v].skin.bind_pos[2]};
		const Vec3 rp {surf.verts[v].ref_pos[0], surf.verts[v].ref_pos[1], surf.verts[v].ref_pos[2]};
		v2w[v] = WeldPosInGrid (p, 0.06f, canon, grid);
		if (v2w[v] >= canon_skin.size ())
		{
			canon_skin.resize (v2w[v] + 1u, surf.verts[v].skin);
			canon_ref.resize (v2w[v] + 1u, rp);
		}
	}
	for (uint32_t i = 0u; i + 2u < surf.num_indices; i += 3u)
	{
		const uint32_t w[3] = {v2w[surf.indices[i]], v2w[surf.indices[i + 1u]], v2w[surf.indices[i + 2u]]};
		if (w[0] == w[1] || w[1] == w[2] || w[2] == w[0])
			continue;
		for (int k = 0; k < 3; k++)
		{
			const uint64_t key = (static_cast<uint64_t> (w[k]) << 32) | static_cast<uint64_t> (w[(k + 1) % 3]);
			he_counts[key]++;
		}
	}
}

struct OpenSealCfg
{
	Vec3        plane_pos;
	Vec3        plane_n;
	Vec3        outward_n;
	float       search_rad;
	float       max_plane_dist;
	const float *meat_uv_box;
	uint8_t     attach_bone;
	bool        use_vertex_skins;
};

void CollectOpenHalfEdges (const std::unordered_map<uint64_t, uint32_t> &he_counts,
                           std::vector<std::pair<uint32_t, uint32_t>> &out_edges)
{
	out_edges.clear ();
	for (const auto &kv : he_counts)
	{
		const uint32_t ua = static_cast<uint32_t> (kv.first >> 32);
		const uint32_t ub = static_cast<uint32_t> (kv.first & 0xFFFFFFFFull);
		const uint64_t rev = (static_cast<uint64_t> (ub) << 32) | static_cast<uint64_t> (ua);
		if (he_counts.find (rev) == he_counts.end ())
			out_edges.emplace_back (ua, ub);
	}
}

void SealOpenPieceBoundaryLoops (const OpenSealCfg &cfg, qr_cut_piece_t &piece)
{
	std::vector<Vec3>                      canon;
	std::vector<Vec3>                      canon_ref;
	std::vector<qr_vert_skin_t>            canon_skin;
	WeldGridMap                            grid;
	std::unordered_map<uint64_t, uint32_t> he_counts;

	for (uint32_t s = 0u; s < piece.num_surfaces; s++)
		AccumulatePieceHalfEdges (piece.surfaces[s], canon, canon_ref, canon_skin, grid, he_counts);
	AccumulatePieceHalfEdges (piece.meat_cap, canon, canon_ref, canon_skin, grid, he_counts);

	std::vector<std::pair<uint32_t, uint32_t>> open_edges;
	CollectOpenHalfEdges (he_counts, open_edges);
	if (open_edges.empty ())
		return;

	std::vector<std::vector<uint32_t>> loops;
	ChainDirectedIdLoops (open_edges, canon, loops, 6.25f);
	for (const auto &lp : loops)
	{
		std::vector<Vec3>           pts3;
		std::vector<Vec3>           ref_pts3;
		std::vector<qr_vert_skin_t> skins;
		pts3.reserve (lp.size ());
		ref_pts3.reserve (lp.size ());
		skins.reserve (lp.size ());
		float max_d = 0.0f;
		for (uint32_t wid : lp)
		{
			const Vec3 &p = canon[wid];
			max_d = std::max (max_d, std::fabs (Dot3 (Sub3 (p, cfg.plane_pos), cfg.plane_n)));
			pts3.push_back (p);
			ref_pts3.push_back (wid < canon_ref.size () ? canon_ref[wid] : p);
			if (cfg.use_vertex_skins && wid < canon_skin.size ())
				skins.push_back (canon_skin[wid]);
		}
		Vec3        c {};
		const Vec3  newell = ComputeLoopNewellNormal (pts3, c);
		const float area = 0.5f * Len3 (newell);
		const Vec3  hole_out_n = Scale3 (Norm3 (newell, Scale3 (cfg.outward_n, -1.0f)), -1.0f);
		if (area >= 0.25f && Len3 (Sub3 (c, cfg.plane_pos)) <= cfg.search_rad && max_d <= cfg.max_plane_dist &&
		    Dot3 (hole_out_n, cfg.outward_n) >= -0.05f)
		{
			const CapEmitCfg emit_cfg {hole_out_n, cfg.meat_uv_box, cfg.attach_bone, 0u,
			                           cfg.use_vertex_skins, &piece.meat_cap, nullptr};
			EmitCapForLoop3D (std::move (pts3), &ref_pts3, cfg.use_vertex_skins ? &skins : nullptr, emit_cfg);
		}
	}
}

void CopySurface (const qr_cut_surface_t &src, qr_cut_surface_t &dst)
{
	dst = {};
	if (src.num_verts > 0u && src.verts)
	{
		dst.verts = static_cast<qr_cut_vert_t *> (std::malloc (src.num_verts * sizeof (qr_cut_vert_t)));
		if (dst.verts)
		{
			std::memcpy (dst.verts, src.verts, src.num_verts * sizeof (qr_cut_vert_t));
			dst.num_verts = src.num_verts;
		}
	}
	if (src.num_indices > 0u && src.indices)
	{
		dst.indices = static_cast<uint32_t *> (std::malloc (src.num_indices * sizeof (uint32_t)));
		if (dst.indices)
		{
			std::memcpy (dst.indices, src.indices, src.num_indices * sizeof (uint32_t));
			dst.num_indices = src.num_indices;
		}
	}
}

void CommitSurfBuild (const SurfBuild &sb, qr_cut_surface_t &dst)
{
	dst = {};
	if (sb.verts.empty () || sb.indices.empty ())
		return;
	dst.verts = static_cast<qr_cut_vert_t *> (std::malloc (sb.verts.size () * sizeof (qr_cut_vert_t)));
	dst.indices = static_cast<uint32_t *> (std::malloc (sb.indices.size () * sizeof (uint32_t)));
	if (!dst.verts || !dst.indices)
	{
		std::free (dst.verts);
		std::free (dst.indices);
		dst = {};
		return;
	}
	dst.num_verts = static_cast<uint32_t> (sb.verts.size ());
	dst.num_indices = static_cast<uint32_t> (sb.indices.size ());
	std::memcpy (dst.verts, sb.verts.data (), dst.num_verts * sizeof (qr_cut_vert_t));
	std::memcpy (dst.indices, sb.indices.data (), dst.num_indices * sizeof (uint32_t));
}

uint32_t CountPieceTriangles (const qr_cut_piece_t &p)
{
	uint32_t total = p.meat_cap.num_indices / 3u;
	for (uint32_t s = 0u; s < p.num_surfaces; s++)
		total += p.surfaces[s].num_indices / 3u;
	return total;
}

uint32_t CountSurfaceTriangles (const qr_cut_piece_t &p)
{
	uint32_t total = 0u;
	for (uint32_t s = 0u; s < p.num_surfaces; s++)
		total += p.surfaces[s].num_indices / 3u;
	return total;
}

void AppendSampledPoints (const qr_cut_surface_t &surf, const float *mats12, uint32_t num_bones,
                          std::vector<Vec3> &out_pts)
{
	if (!surf.verts || surf.num_verts == 0u)
		return;
	for (uint32_t v = 0u; v < surf.num_verts; v++)
	{
		const qr_vert_skin_t &sk = surf.verts[v].skin;
		if (!mats12)
		{
			out_pts.push_back ({sk.bind_pos[0], sk.bind_pos[1], sk.bind_pos[2]});
			continue;
		}
		Vec3 acc {};
		for (int k = 0; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
		{
			if (sk.weight[k] <= 0.0f)
				continue;
			const uint32_t b = std::min<uint32_t> (sk.bone_idx[k], num_bones - 1u);
			float          tmp[3] {};
			TransformPointMat12 (mats12 + static_cast<size_t> (b) * 12u, sk.bind_pos, tmp);
			acc.x += tmp[0] * sk.weight[k];
			acc.y += tmp[1] * sk.weight[k];
			acc.z += tmp[2] * sk.weight[k];
		}
		out_pts.push_back (acc);
	}
}

void InitEmptyPieceLike (const qr_cut_piece_t &src, uint64_t mask, int root_part, uint8_t root_bone,
                         qr_cut_piece_t &dst)
{
	dst = {};
	dst.num_surfaces = src.num_surfaces;
	if (dst.num_surfaces > 0u)
		dst.surfaces = static_cast<qr_cut_surface_t *> (std::calloc (dst.num_surfaces, sizeof (qr_cut_surface_t)));
	dst.part_mask = mask;
	dst.root_part = root_part;
	dst.root_bone = root_bone;
}

bool ComputeCutPlaneInBind (const qr_rig_t *rig, int target_part, Vec3 &out_pos, Vec3 &out_n)
{
	const qr_phys_part_t &pt = rig->parts[target_part];
	const qr_bone_t      &bn = rig->bones[pt.bone_index];
	float                 m12[12] {};
	QR_Rig_Mat34FromPosQuat (bn.bind_pos, bn.bind_quat, m12);
	float p[3] {}, n[3] {};
	TransformPointMat12 (m12, pt.cut_plane_pos_bone, p);
	TransformDirMat12 (m12, pt.cut_plane_normal_bone, n);
	out_pos = {p[0], p[1], p[2]};
	out_n = Norm3 ({n[0], n[1], n[2]}, {0.0f, 0.0f, 1.0f});
	return Len3 ({n[0], n[1], n[2]}) > 1e-4f;
}

void CopyInitialCutSurface (const qr_cut_mesh_in_t &in, const qr_cut_surf_in_t &sin, qr_cut_surface_t &sout)
{
	if (sin.num_verts == 0u || sin.num_indices == 0u || !sin.local_indices)
		return;
	sout.verts = static_cast<qr_cut_vert_t *> (std::malloc (sin.num_verts * sizeof (qr_cut_vert_t)));
	sout.indices = static_cast<uint32_t *> (std::malloc (sin.num_indices * sizeof (uint32_t)));
	if (!sout.verts || !sout.indices)
	{
		std::free (sout.verts);
		std::free (sout.indices);
		sout = {};
		return;
	}
	sout.num_verts = sin.num_verts;
	sout.num_indices = sin.num_indices;
	for (uint32_t v = 0u; v < sin.num_verts; v++)
	{
		const uint32_t gv = sin.first_vert + v;
		qr_cut_vert_t  cv {};
		cv.color = 0xFFFFFFFFu;
		if (in.template_verts && gv < in.num_template_verts)
		{
			cv.uv[0] = in.template_verts[gv].texCoord[0];
			cv.uv[1] = in.template_verts[gv].texCoord[1];
			cv.color = in.template_verts[gv].packedColor;
		}
		if (in.rig && gv < in.rig->num_vbo_verts)
			cv.skin = in.rig->vert_skins[gv];
		else
		{
			cv.skin.bone_idx[0] = 0u;
			cv.skin.weight[0] = 1.0f;
			if (in.template_verts && gv < in.num_template_verts)
			{
				const auto &tv = in.template_verts[gv];
				cv.skin.bind_pos[0] = tv.position[0];
				cv.skin.bind_pos[1] = tv.position[1];
				cv.skin.bind_pos[2] = tv.position[2];
				const Vec3 n = Norm3 ({tv.normal[0], tv.normal[1], tv.normal[2]}, {0.0f, 0.0f, 1.0f});
				cv.skin.bind_normal[0] = n.x;
				cv.skin.bind_normal[1] = n.y;
				cv.skin.bind_normal[2] = n.z;
			}
			else
				cv.skin.bind_normal[2] = 1.0f;
		}
		if (in.ref_positions_xyz && gv < in.num_template_verts)
		{
			cv.ref_pos[0] = in.ref_positions_xyz[gv * 3u + 0u];
			cv.ref_pos[1] = in.ref_positions_xyz[gv * 3u + 1u];
			cv.ref_pos[2] = in.ref_positions_xyz[gv * 3u + 2u];
		}
		else
		{
			cv.ref_pos[0] = cv.skin.bind_pos[0];
			cv.ref_pos[1] = cv.skin.bind_pos[1];
			cv.ref_pos[2] = cv.skin.bind_pos[2];
		}
		sout.verts[v] = cv;
	}
	std::memcpy (sout.indices, sin.local_indices, sin.num_indices * sizeof (uint32_t));
}

struct SurfaceSliceOpt
{
	const std::vector<uint8_t> *tri_tags = nullptr;
	const Vec3                 *opt_plane_n = nullptr;
};

void SliceSinglePieceSurface (const CutPlaneCfg &cfg, const qr_cut_surface_t &ss, const std::vector<uint32_t> &v2w,
                              WeldedCutField &wf, qr_cut_surface_t &out_p, qr_cut_surface_t &out_d,
                              const SurfaceSliceOpt &opt = {})
{
	if (!ss.verts || !ss.indices || ss.num_verts == 0u || ss.num_indices < 3u)
		return;
	SurfBuild pb, db;
	pb.src_remap.assign (ss.num_verts, -1);
	db.src_remap.assign (ss.num_verts, -1);
	SurfSliceCtx ctx {cfg, ss, v2w, wf, pb, db, {}};
	for (uint32_t i = 0u; i + 2u < ss.num_indices; i += 3u)
	{
		const uint32_t tri[3] = {ss.indices[i], ss.indices[i + 1u], ss.indices[i + 2u]};
		const uint32_t tflat = i / 3u;
		const uint8_t  tag = (opt.tri_tags && tflat < opt.tri_tags->size ()) ? (*opt.tri_tags)[tflat] : 255u;
		if (tri[0] < ss.num_verts && tri[1] < ss.num_verts && tri[2] < ss.num_verts)
			ClipFieldTriangle (ctx, tri, tag, opt.opt_plane_n);
	}
	CommitSurfBuild (pb, out_p);
	CommitSurfBuild (db, out_d);
}

bool IsPartInDismemberZone (const qr_rig_t &rig, uint32_t p, qr_dismember_zone_t zone)
{
	if (zone == QR_DISMEMBER_FULL)
		return true;
	const uint8_t tag = rig.bones[rig.parts[p].bone_index].semantic_tag;
	if (zone == QR_DISMEMBER_UPPER)
		return tag == QR_BONE_HEAD || tag == QR_BONE_ARM_L || tag == QR_BONE_ARM_R;
	if (zone == QR_DISMEMBER_LOWER)
		return tag == QR_BONE_LEG_L || tag == QR_BONE_LEG_R || tag == QR_BONE_TAIL;
	return true;
}

std::vector<int> CollectSeverOrder (const qr_rig_t &rig, qr_dismember_zone_t zone)
{
	std::vector<int> cut_parts;
	for (uint32_t p = 1u; p < rig.num_parts; p++)
	{
		const qr_phys_part_t &pt = rig.parts[p];
		if (!pt.severable || !IsPartInDismemberZone (rig, p, zone))
			continue;
		if (pt.parent_part < 0 || !rig.parts[pt.parent_part].severable)
			cut_parts.push_back (static_cast<int> (p));
	}
	if (zone == QR_DISMEMBER_FULL)
	{
		for (uint32_t p = 1u; cut_parts.size () < 5u && p < rig.num_parts; p++)
		{
			if (rig.parts[p].severable && IsPartInDismemberZone (rig, p, zone) &&
			    std::find (cut_parts.begin (), cut_parts.end (), static_cast<int> (p)) == cut_parts.end ())
				cut_parts.push_back (static_cast<int> (p));
		}
	}
	return cut_parts;
}

bool StrContainsCI (const char *hay, const char *needle)
{
	if (!hay || !needle || !needle[0])
		return false;
	const size_t nlen = std::strlen (needle);
	for (; *hay != '\0'; hay++)
	{
		size_t k = 0u;
		while (k < nlen && std::tolower (static_cast<unsigned char> (hay[k])) ==
		                       std::tolower (static_cast<unsigned char> (needle[k])))
			k++;
		if (k == nlen)
			return true;
	}
	return false;
}

bool ContainsAnyKeywordCI (const char *name, const char *const *kws, size_t count)
{
	for (size_t i = 0u; i < count; i++)
	{
		if (StrContainsCI (name, kws[i]))
			return true;
	}
	return false;
}

bool IsFlashBoneName (const char *name)
{
	static const char *const kFlashKws[] = {"flame", "muzzle", "flash", "bolt_"};
	if (!name || !name[0] || StrContainsCI (name, "backweapon"))
		return false;
	return ContainsAnyKeywordCI (name, kFlashKws, sizeof (kFlashKws) / sizeof (kFlashKws[0]));
}

bool IsWeaponBoneName (const char *name)
{
	static const char *const kWeaponKws[] = {
		"gun",     "chainsaw", "sword",  "axe",    "hammer", "mallet", "mace",
		"spear",   "lance",    "halberd", "blaster", "rifle", "shotgun", "weapon",
	};
	if (!name || !name[0] || StrContainsCI (name, "backweapon") || IsFlashBoneName (name))
		return false;
	return ContainsAnyKeywordCI (name, kWeaponKws, sizeof (kWeaponKws) / sizeof (kWeaponKws[0]));
}

struct NamedWeaponBones
{
	std::vector<int>     wgroup;
	std::vector<uint8_t> root_bones;
	std::vector<bool>    is_flash;
};

void ClassifySpecialBones (const qr_rig_t &rig, NamedWeaponBones &out_nb)
{
	out_nb.wgroup.assign (rig.num_bones, -1);
	out_nb.is_flash.assign (rig.num_bones, false);
	out_nb.root_bones.clear ();

	for (uint32_t b = 0u; b < rig.num_bones; b++)
	{
		if (IsFlashBoneName (rig.bones[b].name))
			out_nb.is_flash[b] = true;
		else if (IsWeaponBoneName (rig.bones[b].name))
		{
			const int par = rig.bones[b].parent;
			if (par >= 0 && static_cast<uint32_t> (par) < rig.num_bones && out_nb.wgroup[par] >= 0)
				out_nb.wgroup[b] = out_nb.wgroup[par];
			else
			{
				out_nb.wgroup[b] = static_cast<int> (out_nb.root_bones.size ());
				out_nb.root_bones.push_back (static_cast<uint8_t> (b));
			}
		}
	}

	for (uint32_t pass = 0u; pass < 4u; pass++)
	{
		for (uint32_t b = 0u; b < rig.num_bones; b++)
		{
			const int par = rig.bones[b].parent;
			if (out_nb.wgroup[b] < 0 && !out_nb.is_flash[b] && rig.bones[b].phys_part < 0 &&
			    par >= 0 && static_cast<uint32_t> (par) < rig.num_bones && out_nb.wgroup[par] >= 0)
				out_nb.wgroup[b] = out_nb.wgroup[par];
		}
	}
}

uint32_t PushCopiedSurfaceVert (const qr_cut_surface_t &src, uint32_t src_v, SurfBuild &dst)
{
	if (dst.src_remap[src_v] >= 0)
		return static_cast<uint32_t> (dst.src_remap[src_v]);
	const uint32_t id = static_cast<uint32_t> (dst.verts.size ());
	dst.verts.push_back (src.verts[src_v]);
	dst.src_remap[src_v] = static_cast<int32_t> (id);
	return id;
}

void AppendTriToSurfBuild (const qr_cut_surface_t &src, const uint32_t tri[3], SurfBuild &dst)
{
	for (int k = 0; k < 3; k++)
		dst.indices.push_back (PushCopiedSurfaceVert (src, tri[k], dst));
}

float ComputeVertMaskWeightSum (const qr_vert_skin_t &skin, const std::vector<bool> &mask)
{
	float sum = 0.0f;
	for (int k = 0; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
	{
		if (skin.weight[k] > 0.0f && skin.bone_idx[k] < mask.size () && mask[skin.bone_idx[k]])
			sum += skin.weight[k];
	}
	return sum;
}

float ComputeTriGroupWeight (const qr_cut_surface_t &src, const uint32_t tri[3], const std::vector<int> &wgroup,
                             int group_id)
{
	float total = 0.0f;
	for (int k = 0; k < 3; k++)
	{
		const qr_vert_skin_t &sk = src.verts[tri[k]].skin;
		for (int w = 0; w < static_cast<int> (QR_RIG_MAX_WEIGHTS); w++)
		{
			if (sk.weight[w] > 0.0f && sk.bone_idx[w] < wgroup.size () && wgroup[sk.bone_idx[w]] == group_id)
				total += sk.weight[w];
		}
	}
	return total / 3.0f;
}

int ClassifyNamedTriTarget (const qr_cut_surface_t &src, const uint32_t tri[3], const NamedWeaponBones &nb)
{
	const int num_groups = static_cast<int> (nb.root_bones.size ());
	float     fw = 0.0f;
	for (int k = 0; k < 3; k++)
		fw += ComputeVertMaskWeightSum (src.verts[tri[k]].skin, nb.is_flash);
	if (fw >= 1.5f)
		return -2; /* drop flash */

	int   best_g = -1;
	float best_w = 0.5f;
	for (int g = 0; g < num_groups; g++)
	{
		const float gw = ComputeTriGroupWeight (src, tri, nb.wgroup, g);
		if (gw >= best_w)
		{
			best_w = gw;
			best_g = g;
		}
	}
	return best_g;
}

void CollectWeldedBuildPositions (const std::vector<std::vector<SurfBuild>> &weap_builds, uint32_t s_idx,
                                  std::vector<Vec3> &out_pts)
{
	WeldGridMap grid;
	out_pts.clear ();
	for (const auto &wb : weap_builds)
	{
		if (s_idx >= wb.size ())
			continue;
		for (const qr_cut_vert_t &v : wb[s_idx].verts)
			WeldPosInGrid ({v.skin.bind_pos[0], v.skin.bind_pos[1], v.skin.bind_pos[2]}, 0.08f, out_pts, grid);
	}
}

bool IsPointNearAnyVec3 (const Vec3 &p, const std::vector<Vec3> &pts, float max_d2)
{
	for (const Vec3 &q : pts)
	{
		if (LenSq3 (Sub3 (p, q)) <= max_d2)
			return true;
	}
	return false;
}

uint32_t FindNearestSurfVert (const qr_cut_surface_t &surf, const Vec3 &p)
{
	uint32_t best = 0u;
	float    best_d2 = 1e30f;
	for (uint32_t v = 0u; v < surf.num_verts; v++)
	{
		const Vec3 vp {surf.verts[v].skin.bind_pos[0], surf.verts[v].skin.bind_pos[1], surf.verts[v].skin.bind_pos[2]};
		const float d2 = LenSq3 (Sub3 (vp, p));
		if (d2 < best_d2)
		{
			best_d2 = d2;
			best = v;
		}
	}
	return best;
}

void AppendSurfaceHoleCap (const std::vector<Vec3> &pts3, const Vec3 &hole_out_n, qr_cut_surface_t &surf)
{
	Vec3 centroid {}, axis_t {}, axis_b {};
	ComputeLoopNewellNormal (pts3, centroid);
	ComputeBasisFromNormal (hole_out_n, axis_t, axis_b);

	std::vector<Vec2> pts2d (pts3.size ());
	for (size_t i = 0u; i < pts3.size (); i++)
	{
		const Vec3 rel = Sub3 (pts3[i], centroid);
		pts2d[i] = {Dot3 (rel, axis_t), Dot3 (rel, axis_b)};
	}
	std::vector<std::array<uint32_t, 3>> tris_idx;
	EarClipIndexedPolygon2D (pts2d, tris_idx);
	if (tris_idx.empty ())
		return;

	std::vector<qr_cut_vert_t> cv;
	std::vector<uint32_t>      ci;
	cv.reserve (pts3.size ());
	ci.reserve (tris_idx.size () * 3u);
	for (const Vec3 &p : pts3)
	{
		qr_cut_vert_t v = surf.verts[FindNearestSurfVert (surf, p)];
		v.skin.bind_pos[0] = p.x;
		v.skin.bind_pos[1] = p.y;
		v.skin.bind_pos[2] = p.z;
		v.skin.bind_normal[0] = hole_out_n.x;
		v.skin.bind_normal[1] = hole_out_n.y;
		v.skin.bind_normal[2] = hole_out_n.z;
		cv.push_back (v);
	}
	for (const auto &t : tris_idx)
	{
		ci.push_back (t[0]);
		ci.push_back (t[1]);
		ci.push_back (t[2]);
	}
	AppendCapTrisToSurface (surf, cv, ci);
}

void SealStrippedWeaponSurfaceLoops (const std::vector<std::vector<SurfBuild>> &weap_builds, uint32_t s_idx,
                                    qr_cut_surface_t &surf)
{
	if (!surf.verts || !surf.indices || surf.num_verts == 0u || surf.num_indices < 3u)
		return;
	std::vector<Vec3> w_pts;
	CollectWeldedBuildPositions (weap_builds, s_idx, w_pts);
	if (w_pts.empty ())
		return;

	std::vector<Vec3>                      canon;
	std::vector<Vec3>                      canon_ref;
	std::vector<qr_vert_skin_t>            canon_skin;
	WeldGridMap                            grid;
	std::unordered_map<uint64_t, uint32_t> he_counts;
	AccumulatePieceHalfEdges (surf, canon, canon_ref, canon_skin, grid, he_counts);

	std::vector<std::pair<uint32_t, uint32_t>> open_edges;
	CollectOpenHalfEdges (he_counts, open_edges);
	if (open_edges.empty ())
		return;

	std::vector<std::vector<uint32_t>> loops;
	ChainDirectedIdLoops (open_edges, canon, loops, 4.0f);
	for (const auto &lp : loops)
	{
		std::vector<Vec3> pts3;
		pts3.reserve (lp.size ());
		size_t near_cnt = 0u;
		for (uint32_t wid : lp)
		{
			pts3.push_back (canon[wid]);
			if (IsPointNearAnyVec3 (canon[wid], w_pts, 0.16f * 0.16f))
				near_cnt++;
		}
		if (near_cnt < 2u || near_cnt * 2u < lp.size ())
			continue;
		Vec3       c {};
		const Vec3 newell = ComputeLoopNewellNormal (pts3, c);
		if (Len3 (newell) < 0.30f)
			continue;
		const Vec3 hole_out_n = Scale3 (Norm3 (newell, {0.0f, 0.0f, 1.0f}), -1.0f);
		AppendSurfaceHoleCap (pts3, hole_out_n, surf);
	}
}

void FinalizeExtractedWeaponPiece (const qr_rig_t *rig, uint8_t root_bone, std::vector<SurfBuild> &builds,
                                   const qr_cut_piece_t &tmpl, qr_cut_piece_t &out_piece)
{
	InitEmptyPieceLike (tmpl, 0ull, -1, root_bone, out_piece);
	for (uint32_t s = 0u; s < out_piece.num_surfaces && s < builds.size (); s++)
		CommitSurfBuild (builds[s], out_piece.surfaces[s]);
	QR_MeshCut_FinalizePieceBounds (rig, nullptr, &out_piece);
}

int ApplyExtractedBodyAndWeapons (const qr_rig_t *rig, qr_cut_piece_t *io_body, std::vector<SurfBuild> &body_builds,
                                  std::vector<std::vector<SurfBuild>> &weap_builds,
                                  const std::vector<uint8_t> &root_bones, qr_cut_piece_t *out_weapons,
                                  uint32_t max_weapons)
{
	for (uint32_t s = 0u; s < io_body->num_surfaces; s++)
	{
		std::free (io_body->surfaces[s].verts);
		std::free (io_body->surfaces[s].indices);
		CommitSurfBuild (body_builds[s], io_body->surfaces[s]);
		SealStrippedWeaponSurfaceLoops (weap_builds, s, io_body->surfaces[s]);
	}
	QR_MeshCut_FinalizePieceBounds (rig, nullptr, io_body);

	uint32_t count = 0u;
	for (size_t g = 0u; g < root_bones.size () && count < max_weapons; g++)
	{
		uint32_t tris = 0u;
		for (const auto &sb : weap_builds[g])
			tris += static_cast<uint32_t> (sb.indices.size ()) / 3u;
		if (tris > 0u)
			FinalizeExtractedWeaponPiece (rig, root_bones[g], weap_builds[g], *io_body, out_weapons[count++]);
	}
	return static_cast<int> (count);
}

struct ClassicIslandPlan
{
	std::vector<std::vector<uint32_t>> tri_island;
	std::vector<int>                   island_target;
	size_t                             main_island = 0u;
	bool                               flash_by_island = false;
	std::vector<bool>                  group_by_island;
};

struct ClassicIslandStats
{
	std::vector<uint32_t>           isl_tris;
	std::vector<float>              isl_flash;
	std::vector<std::vector<float>> isl_group;
};

void AccumulateClassicCompWeights (const qr_cut_piece_t &body, const NamedWeaponBones &nb,
                                   const std::vector<std::vector<uint32_t>> &v2w, std::vector<uint32_t> &dsu,
                                   ClassicIslandPlan &plan, ClassicIslandStats &stats)
{
	const int                            num_g = static_cast<int> (nb.root_bones.size ());
	std::unordered_map<uint32_t, size_t> comp_map;
	plan.tri_island.resize (body.num_surfaces);
	for (uint32_t s = 0u; s < body.num_surfaces; s++)
	{
		const qr_cut_surface_t &ss = body.surfaces[s];
		plan.tri_island[s].resize (ss.num_indices / 3u, 0u);
		for (uint32_t i = 0u; i + 2u < ss.num_indices; i += 3u)
		{
			const uint32_t tri[3] = {ss.indices[i], ss.indices[i + 1u], ss.indices[i + 2u]};
			if (tri[0] >= ss.num_verts || tri[1] >= ss.num_verts || tri[2] >= ss.num_verts)
				continue;
			const uint32_t root = DsuFind (dsu, v2w[s][tri[0]]);
			auto           it = comp_map.find (root);
			size_t         ci = 0u;
			if (it == comp_map.end ())
			{
				ci = stats.isl_tris.size ();
				comp_map.emplace (root, ci);
				stats.isl_tris.push_back (0u);
				stats.isl_flash.push_back (0.0f);
				stats.isl_group.emplace_back (static_cast<size_t> (num_g), 0.0f);
			}
			else
				ci = it->second;
			plan.tri_island[s][i / 3u] = static_cast<uint32_t> (ci);
			stats.isl_tris[ci]++;
			for (int k = 0; k < 3; k++)
				stats.isl_flash[ci] += ComputeVertMaskWeightSum (ss.verts[tri[k]].skin, nb.is_flash);
			for (int g = 0; g < num_g; g++)
				stats.isl_group[ci][static_cast<size_t> (g)] += ComputeTriGroupWeight (ss, tri, nb.wgroup, g);
		}
	}
}

void ClassifyClassicWeaponIslands (const ClassicIslandStats &stats, int num_g, ClassicIslandPlan &plan)
{
	const size_t num_c = stats.isl_tris.size ();
	plan.island_target.assign (num_c, -1);
	plan.group_by_island.assign (static_cast<size_t> (num_g), false);
	for (size_t ci = 1u; ci < num_c; ci++)
	{
		if (stats.isl_tris[ci] > stats.isl_tris[plan.main_island])
			plan.main_island = ci;
	}

	for (size_t ci = 0u; ci < num_c; ci++)
	{
		if (ci == plan.main_island || stats.isl_tris[ci] == 0u)
			continue;
		const float mean_flash = stats.isl_flash[ci] / (3.0f * static_cast<float> (stats.isl_tris[ci]));
		if (mean_flash >= 0.50f)
		{
			plan.island_target[ci] = -2;
			plan.flash_by_island = true;
			continue;
		}
		int   best_g = -1;
		float best_gw = 0.50f;
		for (int g = 0; g < num_g; g++)
		{
			const float mean_gw = stats.isl_group[ci][static_cast<size_t> (g)] / static_cast<float> (stats.isl_tris[ci]);
			if (mean_gw >= best_gw)
			{
				best_gw = mean_gw;
				best_g = g;
			}
		}
		if (best_g >= 0)
		{
			plan.island_target[ci] = best_g;
			plan.group_by_island[static_cast<size_t> (best_g)] = true;
		}
	}
}

ClassicIslandPlan BuildClassicWeaponIslandPlan (const qr_cut_piece_t &body, const NamedWeaponBones &nb)
{
	std::vector<Vec3>                  canon;
	std::vector<std::vector<uint32_t>> v2w;
	WeldPieceBindPositions (body, 0.08f, canon, v2w);

	std::vector<uint32_t> dsu (canon.size ());
	for (size_t i = 0u; i < dsu.size (); i++)
		dsu[i] = static_cast<uint32_t> (i);

	for (uint32_t s = 0u; s < body.num_surfaces; s++)
	{
		const qr_cut_surface_t &ss = body.surfaces[s];
		for (uint32_t i = 0u; i + 2u < ss.num_indices; i += 3u)
		{
			const uint32_t i0 = ss.indices[i], i1 = ss.indices[i + 1u], i2 = ss.indices[i + 2u];
			if (i0 < ss.num_verts && i1 < ss.num_verts && i2 < ss.num_verts)
			{
				DsuUnite (dsu, v2w[s][i0], v2w[s][i1]);
				DsuUnite (dsu, v2w[s][i1], v2w[s][i2]);
			}
		}
	}

	ClassicIslandPlan  plan {};
	ClassicIslandStats stats {};
	AccumulateClassicCompWeights (body, nb, v2w, dsu, plan, stats);
	ClassifyClassicWeaponIslands (stats, static_cast<int> (nb.root_bones.size ()), plan);
	return plan;
}

int ResolveNamedTriTarget (const qr_cut_surface_t &ss, uint32_t s_idx, const uint32_t tri[3], uint32_t tri_idx,
                           const NamedWeaponBones &nb, const ClassicIslandPlan *plan)
{
	if (!plan)
		return ClassifyNamedTriTarget (ss, tri, nb);
	const uint32_t ci = plan->tri_island[s_idx][tri_idx];
	const int      itgt = plan->island_target[ci];
	if (itgt == -2 || itgt >= 0)
		return itgt;
	if (ci != plan->main_island)
		return -1;
	const int ptgt = ClassifyNamedTriTarget (ss, tri, nb);
	if (ptgt == -2 && !plan->flash_by_island)
		return -2;
	if (ptgt >= 0 && !plan->group_by_island[static_cast<size_t> (ptgt)])
		return ptgt;
	return -1;
}

bool RouteSurfaceTrisNamed (const qr_cut_surface_t &ss, uint32_t s_idx, const NamedWeaponBones &nb,
                            const ClassicIslandPlan *plan, SurfBuild &body_sb,
                            std::vector<std::vector<SurfBuild>> &weap_builds)
{
	if (!ss.verts || !ss.indices || ss.num_verts == 0u)
		return false;
	bool modified = false;
	body_sb.src_remap.assign (ss.num_verts, -1);
	for (auto &wb : weap_builds)
		wb[s_idx].src_remap.assign (ss.num_verts, -1);

	for (uint32_t i = 0u; i + 2u < ss.num_indices; i += 3u)
	{
		const uint32_t tri[3] = {ss.indices[i], ss.indices[i + 1u], ss.indices[i + 2u]};
		if (tri[0] >= ss.num_verts || tri[1] >= ss.num_verts || tri[2] >= ss.num_verts)
			continue;

		const int target = ResolveNamedTriTarget (ss, s_idx, tri, i / 3u, nb, plan);
		if (target == -2)
			modified = true;
		else if (target >= 0)
		{
			AppendTriToSurfBuild (ss, tri, weap_builds[static_cast<size_t> (target)][s_idx]);
			modified = true;
		}
		else
			AppendTriToSurfBuild (ss, tri, body_sb);
	}
	return modified;
}

int ExtractNamedWeaponPieces (const qr_rig_t *rig, const NamedWeaponBones &nb, qr_cut_piece_t *io_body,
                              qr_cut_piece_t *out_weapons, uint32_t max_weapons, int *out_modified)
{
	const int                         num_g = static_cast<int> (nb.root_bones.size ());
	std::vector<SurfBuild>            body_builds (io_body->num_surfaces);
	std::vector<std::vector<SurfBuild>> weap_builds (static_cast<size_t> (num_g),
	                                                 std::vector<SurfBuild> (io_body->num_surfaces));
	ClassicIslandPlan                 plan {};
	const ClassicIslandPlan          *plan_ptr = nullptr;
	if (rig && rig->is_native_md5 == 0u)
	{
		plan = BuildClassicWeaponIslandPlan (*io_body, nb);
		plan_ptr = &plan;
	}
	bool modified = false;

	for (uint32_t s = 0u; s < io_body->num_surfaces; s++)
		modified |= RouteSurfaceTrisNamed (io_body->surfaces[s], s, nb, plan_ptr, body_builds[s], weap_builds);

	if (!modified)
		return 0;
	*out_modified = 1;
	return ApplyExtractedBodyAndWeapons (rig, io_body, body_builds, weap_builds, nb.root_bones, out_weapons,
	                                     max_weapons);
}

void CopyPieceFull (const qr_cut_piece_t &src, qr_cut_piece_t &dst)
{
	InitEmptyPieceLike (src, src.part_mask, src.root_part, src.root_bone, dst);
	for (uint32_t s = 0u; s < src.num_surfaces; s++)
		CopySurface (src.surfaces[s], dst.surfaces[s]);
	CopySurface (src.meat_cap, dst.meat_cap);
	dst.bind_com_qu[0] = src.bind_com_qu[0];
	dst.bind_com_qu[1] = src.bind_com_qu[1];
	dst.bind_com_qu[2] = src.bind_com_qu[2];
	dst.half_extents_qu[0] = src.half_extents_qu[0];
	dst.half_extents_qu[1] = src.half_extents_qu[1];
	dst.half_extents_qu[2] = src.half_extents_qu[2];
	dst.num_hull_pts = src.num_hull_pts;
	if (src.num_hull_pts > 0u)
		std::memcpy (dst.hull_pts_local_qu, src.hull_pts_local_qu, sizeof (dst.hull_pts_local_qu));
}

uint32_t RunZoneDismemberLoop (const qr_rig_t *rig, const qr_cut_piece_t *src_torso, qr_dismember_zone_t zone,
                               const float meat_uv_box[4], qr_cut_piece_t *out_pieces, uint32_t max_pieces)
{
	qr_cut_piece_t torso {};
	CopyPieceFull (*src_torso, torso);

	const std::vector<int> cut_parts = CollectSeverOrder (*rig, zone);
	uint32_t               count = 0u;
	for (int p : cut_parts)
	{
		if (count + 2u > max_pieces)
			break;
		qr_cut_piece_t next_torso {}, limb {};
		if (QR_MeshCut_SeverPieceByPart (rig, &torso, p, meat_uv_box, &next_torso, &limb))
		{
			out_pieces[count++] = limb;
			QR_MeshCut_FreePiece (&torso);
			torso = next_torso;
		}
		else
		{
			QR_MeshCut_FreePiece (&next_torso);
			QR_MeshCut_FreePiece (&limb);
		}
	}
	if (zone != QR_DISMEMBER_FULL && count == 0u)
	{
		QR_MeshCut_FreePiece (&torso);
		return 0u;
	}
	if (CountPieceTriangles (torso) > 0u && count < max_pieces)
		out_pieces[count++] = torso;
	else
		QR_MeshCut_FreePiece (&torso);
	return count;
}

float ComputeSurfaceArea (const qr_cut_surface_t &surf, Vec3 &out_area_centroid)
{
	out_area_centroid = {};
	if (!surf.verts || !surf.indices || surf.num_indices < 3u)
		return 0.0f;
	double total = 0.0;
	Vec3   wsum {};
	for (uint32_t i = 0u; i + 2u < surf.num_indices; i += 3u)
	{
		const uint32_t i0 = surf.indices[i], i1 = surf.indices[i + 1u], i2 = surf.indices[i + 2u];
		if (i0 >= surf.num_verts || i1 >= surf.num_verts || i2 >= surf.num_verts)
			continue;
		const Vec3 p0 {surf.verts[i0].skin.bind_pos[0], surf.verts[i0].skin.bind_pos[1],
		               surf.verts[i0].skin.bind_pos[2]};
		const Vec3 p1 {surf.verts[i1].skin.bind_pos[0], surf.verts[i1].skin.bind_pos[1],
		               surf.verts[i1].skin.bind_pos[2]};
		const Vec3 p2 {surf.verts[i2].skin.bind_pos[0], surf.verts[i2].skin.bind_pos[1],
		               surf.verts[i2].skin.bind_pos[2]};
		const float area = 0.5f * Len3 (Cross3 (Sub3 (p1, p0), Sub3 (p2, p0)));
		total += static_cast<double> (area);
		wsum = Add3 (wsum, Scale3 (Add3 (Add3 (p0, p1), p2), area / 3.0f));
	}
	if (total > 1e-5)
		out_area_centroid = Scale3 (wsum, static_cast<float> (1.0 / total));
	return static_cast<float> (total);
}

float ComputePieceOuterStats (const qr_cut_piece_t &piece, Vec3 &out_centroid, Vec3 &out_bmin, Vec3 &out_bmax)
{
	out_centroid = {};
	out_bmin = {1e30f, 1e30f, 1e30f};
	out_bmax = {-1e30f, -1e30f, -1e30f};
	double total_area = 0.0;
	Vec3   wsum {};
	bool   any_v = false;
	for (uint32_t s = 0u; s < piece.num_surfaces; s++)
	{
		const qr_cut_surface_t &ss = piece.surfaces[s];
		for (uint32_t v = 0u; v < ss.num_verts; v++)
		{
			const float *p = ss.verts[v].skin.bind_pos;
			out_bmin = {std::min (out_bmin.x, p[0]), std::min (out_bmin.y, p[1]), std::min (out_bmin.z, p[2])};
			out_bmax = {std::max (out_bmax.x, p[0]), std::max (out_bmax.y, p[1]), std::max (out_bmax.z, p[2])};
			any_v = true;
		}
		Vec3        sc {};
		const float sa = ComputeSurfaceArea (ss, sc);
		total_area += static_cast<double> (sa);
		wsum = Add3 (wsum, Scale3 (sc, sa));
	}
	if (!any_v)
	{
		out_bmin = {};
		out_bmax = {};
		return 0.0f;
	}
	if (total_area > 1e-5)
		out_centroid = Scale3 (wsum, static_cast<float> (1.0 / total_area));
	else
		out_centroid = Scale3 (Add3 (out_bmin, out_bmax), 0.5f);
	return static_cast<float> (total_area);
}

void SlicePieceByGeometricPlane (const qr_rig_t *rig, const qr_cut_piece_t &src, const Vec3 &plane_pos,
                                 const Vec3 &plane_n, const float meat_uv_box[4], qr_cut_piece_t &out_neg,
                                 qr_cut_piece_t &out_pos)
{
	InitEmptyPieceLike (src, src.part_mask, src.root_part, src.root_bone, out_neg);
	InitEmptyPieceLike (src, src.part_mask, src.root_part, src.root_bone, out_pos);

	const CutPlaneCfg cfg {rig, plane_pos, plane_n, 0ull, src.root_bone, src.root_bone, true};
	WeldedCutField    wf;
	BuildWeldedCutField (cfg, src, wf);

	for (uint32_t s = 0u; s < src.num_surfaces; s++)
		SliceSinglePieceSurface (cfg, src.surfaces[s], wf.surf_v2w[s], wf, out_neg.surfaces[s],
		                         out_pos.surfaces[s]);
	if (src.meat_cap.verts && src.meat_cap.num_indices >= 3u)
		SliceSinglePieceSurface (cfg, src.meat_cap, wf.cap_v2w, wf, out_neg.meat_cap, out_pos.meat_cap);

	static const float kDefaultBox[4] = {0.14f, 0.25f, 0.36f, 0.75f};
	const float       *uv_box = meat_uv_box ? meat_uv_box : kDefaultBox;
	EmitMeatCapsFromCutField (wf, plane_n, uv_box, src.root_bone, src.root_bone, true, out_neg.meat_cap,
	                          out_pos.meat_cap);

	const OpenSealCfg neg_seal {plane_pos, plane_n, plane_n, 1e6f, 0.65f, uv_box, src.root_bone, true};
	const OpenSealCfg pos_seal {plane_pos, plane_n, Scale3 (plane_n, -1.0f), 1e6f, 0.65f, uv_box, src.root_bone, true};
	SealOpenPieceBoundaryLoops (neg_seal, out_neg);
	SealOpenPieceBoundaryLoops (pos_seal, out_pos);

	QR_MeshCut_FinalizePieceBounds (rig, nullptr, &out_neg);
	QR_MeshCut_FinalizePieceBounds (rig, nullptr, &out_pos);
}

void CompactSurfaceTris (const qr_cut_surface_t &src, const std::vector<uint32_t> &tri_list, qr_cut_surface_t &dst)
{
	dst = {};
	if (!src.verts || !src.indices || tri_list.empty ())
		return;
	SurfBuild sb;
	sb.src_remap.assign (src.num_verts, -1);
	for (uint32_t ti : tri_list)
	{
		const uint32_t base = ti * 3u;
		if (base + 2u >= src.num_indices)
			continue;
		for (int k = 0; k < 3; k++)
		{
			const uint32_t sv = src.indices[base + static_cast<uint32_t> (k)];
			if (sv >= src.num_verts)
				continue;
			if (sb.src_remap[sv] < 0)
			{
				sb.src_remap[sv] = static_cast<int32_t> (sb.verts.size ());
				sb.verts.push_back (src.verts[sv]);
			}
			sb.indices.push_back (static_cast<uint32_t> (sb.src_remap[sv]));
		}
	}
	CommitSurfBuild (sb, dst);
}

void AppendCutSurfaceInto (const qr_cut_surface_t &src, qr_cut_surface_t &dst)
{
	if (!src.verts || !src.indices || src.num_verts == 0u || src.num_indices == 0u)
		return;
	std::vector<qr_cut_vert_t> verts (src.verts, src.verts + src.num_verts);
	std::vector<uint32_t>      idx (src.indices, src.indices + src.num_indices);
	AppendCapTrisToSurface (dst, verts, idx);
}

struct Tri3D
{
	Vec3 a, b, c;
	Vec3 bmin, bmax;
};

Tri3D MakeTri3D (const Vec3 &a, const Vec3 &b, const Vec3 &c)
{
	return {
		a,
		b,
		c,
		{std::min ({a.x, b.x, c.x}), std::min ({a.y, b.y, c.y}), std::min ({a.z, b.z, c.z})},
		{std::max ({a.x, b.x, c.x}), std::max ({a.y, b.y, c.y}), std::max ({a.z, b.z, c.z})},
	};
}

float SegPointDistSq3D (const Vec3 &p, const Vec3 &a, const Vec3 &b)
{
	const Vec3  ab = Sub3 (b, a);
	const float l2 = LenSq3 (ab);
	if (l2 <= 1e-10f)
		return LenSq3 (Sub3 (p, a));
	const float t = std::clamp (Dot3 (Sub3 (p, a), ab) / l2, 0.0f, 1.0f);
	return LenSq3 (Sub3 (p, Add3 (a, Scale3 (ab, t))));
}

bool TryTriEdgeOrVertVoronoiDistSq (const Vec3 &p, const Vec3 &a, const Vec3 &b, const Vec3 &c, float d1,
                                    float d2, float &out_d2)
{
	if (d1 <= 0.0f && d2 <= 0.0f)
	{
		out_d2 = LenSq3 (Sub3 (p, a));
		return true;
	}
	const Vec3  bp = Sub3 (p, b);
	const Vec3  ab = Sub3 (b, a);
	const Vec3  ac = Sub3 (c, a);
	const float d3 = Dot3 (ab, bp), d4 = Dot3 (ac, bp);
	if (d3 >= 0.0f && d4 <= d3)
	{
		out_d2 = LenSq3 (bp);
		return true;
	}
	const float vc = d1 * d4 - d3 * d2;
	if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f && (d1 - d3) > 1e-10f)
	{
		out_d2 = LenSq3 (Sub3 (p, Add3 (a, Scale3 (ab, d1 / (d1 - d3)))));
		return true;
	}
	return false;
}

float PointTriDistSq3D (const Vec3 &p, const Vec3 &a, const Vec3 &b, const Vec3 &c)
{
	const Vec3 ab = Sub3 (b, a);
	const Vec3 ac = Sub3 (c, a);
	if (LenSq3 (Cross3 (ab, ac)) <= 1e-10f)
		return std::min ({SegPointDistSq3D (p, a, b), SegPointDistSq3D (p, b, c), SegPointDistSq3D (p, c, a)});

	const Vec3  ap = Sub3 (p, a);
	const float d1 = Dot3 (ab, ap), d2 = Dot3 (ac, ap);
	float       early_d2 = 0.0f;
	if (TryTriEdgeOrVertVoronoiDistSq (p, a, b, c, d1, d2, early_d2))
		return early_d2;

	const Vec3  bp = Sub3 (p, b);
	const float d3 = Dot3 (ab, bp), d4 = Dot3 (ac, bp);
	const float vc = d1 * d4 - d3 * d2;
	const Vec3  cp = Sub3 (p, c);
	const float d5 = Dot3 (ab, cp), d6 = Dot3 (ac, cp);
	if (d6 >= 0.0f && d5 <= d6)
		return LenSq3 (cp);

	const float vb = d5 * d2 - d1 * d6;
	if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f && (d2 - d6) > 1e-10f)
		return LenSq3 (Sub3 (p, Add3 (a, Scale3 (ac, d2 / (d2 - d6)))));

	const float va = d3 * d6 - d5 * d4;
	if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f && ((d4 - d3) + (d5 - d6)) > 1e-10f)
	{
		const float w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
		return LenSq3 (Sub3 (p, Add3 (b, Scale3 (Sub3 (c, b), w))));
	}

	const float sum = va + vb + vc;
	if (sum <= 1e-10f)
		return std::min ({SegPointDistSq3D (p, a, b), SegPointDistSq3D (p, b, c), SegPointDistSq3D (p, c, a)});
	const float inv = 1.0f / sum;
	const Vec3  closest = Add3 (a, Add3 (Scale3 (ab, vb * inv), Scale3 (ac, vc * inv)));
	return LenSq3 (Sub3 (p, closest));
}

float SegSegDistSq3D (const Vec3 &p1, const Vec3 &q1, const Vec3 &p2, const Vec3 &q2)
{
	const Vec3  d1 = Sub3 (q1, p1);
	const Vec3  d2 = Sub3 (q2, p2);
	const Vec3  r = Sub3 (p1, p2);
	const float a = LenSq3 (d1);
	const float e = LenSq3 (d2);
	const float f = Dot3 (d2, r);

	float s = 0.0f, t = 0.0f;
	if (a <= 1e-8f && e <= 1e-8f)
		return LenSq3 (r);
	if (a <= 1e-8f)
	{
		t = std::clamp (f / e, 0.0f, 1.0f);
	}
	else
	{
		const float c = Dot3 (d1, r);
		if (e <= 1e-8f)
		{
			s = std::clamp (-c / a, 0.0f, 1.0f);
		}
		else
		{
			const float b = Dot3 (d1, d2);
			const float denom = a * e - b * b;
			s = (std::fabs (denom) > 1e-10f) ? std::clamp ((b * f - c * e) / denom, 0.0f, 1.0f) : 0.0f;
			t = (b * s + f) / e;
			if (t < 0.0f)
			{
				t = 0.0f;
				s = std::clamp (-c / a, 0.0f, 1.0f);
			}
			else if (t > 1.0f)
			{
				t = 1.0f;
				s = std::clamp ((b - c) / a, 0.0f, 1.0f);
			}
		}
	}
	return LenSq3 (Sub3 (Add3 (p1, Scale3 (d1, s)), Add3 (p2, Scale3 (d2, t))));
}

bool SegPiercesTri3D (const Vec3 &p, const Vec3 &q, const Vec3 &a, const Vec3 &b, const Vec3 &c)
{
	const Vec3 n = Cross3 (Sub3 (b, a), Sub3 (c, a));
	if (LenSq3 (n) <= 1e-10f)
		return false;
	const float dp = Dot3 (Sub3 (p, a), n);
	const float dq = Dot3 (Sub3 (q, a), n);
	if (dp * dq > 0.0f)
		return false;
	const float t = (std::fabs (dp - dq) > 1e-10f) ? (dp / (dp - dq)) : 0.5f;
	return PointTriDistSq3D (Add3 (p, Scale3 (Sub3 (q, p), t)), a, b, c) <= 1e-3f;
}

float TriTriDistSq3D (const Tri3D &t1, const Tri3D &t2)
{
	const Vec3 p1[3] = {t1.a, t1.b, t1.c};
	const Vec3 p2[3] = {t2.a, t2.b, t2.c};
	for (int k = 0; k < 3; k++)
	{
		if (SegPiercesTri3D (p1[k], p1[(k + 1) % 3], t2.a, t2.b, t2.c) ||
		    SegPiercesTri3D (p2[k], p2[(k + 1) % 3], t1.a, t1.b, t1.c))
			return 0.0f;
	}
	float best = 1e30f;
	for (int k = 0; k < 3; k++)
	{
		best = std::min (best, PointTriDistSq3D (p1[k], t2.a, t2.b, t2.c));
		best = std::min (best, PointTriDistSq3D (p2[k], t1.a, t1.b, t1.c));
	}
	for (int k1 = 0; k1 < 3; k1++)
	{
		for (int k2 = 0; k2 < 3; k2++)
			best = std::min (best, SegSegDistSq3D (p1[k1], p1[(k1 + 1) % 3], p2[k2], p2[(k2 + 1) % 3]));
	}
	return best;
}

bool TrisWithinDistSq3D (const Tri3D &t1, const Tri3D &t2, float eps, float eps2)
{
	if (t1.bmax.x + eps < t2.bmin.x || t2.bmax.x + eps < t1.bmin.x || t1.bmax.y + eps < t2.bmin.y ||
	    t2.bmax.y + eps < t1.bmin.y || t1.bmax.z + eps < t2.bmin.z || t2.bmax.z + eps < t1.bmin.z)
		return false;
	return TriTriDistSq3D (t1, t2) <= eps2;
}

void AppendSurfaceTris3D (const qr_cut_surface_t &ss, std::vector<Tri3D> &out_tris, Vec3 &io_bmin, Vec3 &io_bmax)
{
	if (!ss.verts || !ss.indices || ss.num_indices < 3u)
		return;
	for (uint32_t i = 0u; i + 2u < ss.num_indices; i += 3u)
	{
		const uint32_t i0 = ss.indices[i], i1 = ss.indices[i + 1u], i2 = ss.indices[i + 2u];
		if (i0 >= ss.num_verts || i1 >= ss.num_verts || i2 >= ss.num_verts)
			continue;
		const Vec3 a {ss.verts[i0].skin.bind_pos[0], ss.verts[i0].skin.bind_pos[1],
		              ss.verts[i0].skin.bind_pos[2]};
		const Vec3 b {ss.verts[i1].skin.bind_pos[0], ss.verts[i1].skin.bind_pos[1],
		              ss.verts[i1].skin.bind_pos[2]};
		const Vec3 c {ss.verts[i2].skin.bind_pos[0], ss.verts[i2].skin.bind_pos[1],
		              ss.verts[i2].skin.bind_pos[2]};
		const Tri3D t = MakeTri3D (a, b, c);
		io_bmin = {std::min (io_bmin.x, t.bmin.x), std::min (io_bmin.y, t.bmin.y), std::min (io_bmin.z, t.bmin.z)};
		io_bmax = {std::max (io_bmax.x, t.bmax.x), std::max (io_bmax.y, t.bmax.y), std::max (io_bmax.z, t.bmax.z)};
		out_tris.push_back (t);
	}
}

float MinPieceOuterTriDistSq (const qr_cut_piece_t &pa, const qr_cut_piece_t &pb, float stop_below_d2)
{
	Vec3               mina {1e30f, 1e30f, 1e30f}, maxa {-1e30f, -1e30f, -1e30f};
	Vec3               minb {1e30f, 1e30f, 1e30f}, maxb {-1e30f, -1e30f, -1e30f};
	std::vector<Tri3D> ta, tb;
	for (uint32_t s = 0u; s < pa.num_surfaces; s++)
		AppendSurfaceTris3D (pa.surfaces[s], ta, mina, maxa);
	for (uint32_t s = 0u; s < pb.num_surfaces; s++)
		AppendSurfaceTris3D (pb.surfaces[s], tb, minb, maxb);

	float best = 1e30f;
	for (const Tri3D &a : ta)
	{
		for (const Tri3D &b : tb)
		{
			const float dx = std::max ({0.0f, a.bmin.x - b.bmax.x, b.bmin.x - a.bmax.x});
			const float dy = std::max ({0.0f, a.bmin.y - b.bmax.y, b.bmin.y - a.bmax.y});
			const float dz = std::max ({0.0f, a.bmin.z - b.bmax.z, b.bmin.z - a.bmax.z});
			if (dx * dx + dy * dy + dz * dz >= best)
				continue;
			best = std::min (best, TriTriDistSq3D (a, b));
			if (best <= stop_below_d2)
				return best;
		}
	}
	return best;
}

bool AreCompTrisWithinDist (const std::vector<Tri3D> &ta, const std::vector<Tri3D> &tb, float eps, float eps2)
{
	for (const Tri3D &a : ta)
	{
		for (const Tri3D &b : tb)
		{
			if (TrisWithinDistSq3D (a, b, eps, eps2))
				return true;
		}
	}
	return false;
}

struct IslandCompAccum
{
	std::unordered_map<uint32_t, size_t>            comp_map;
	std::vector<std::vector<std::vector<uint32_t>>> comp_surf_tris;
	std::vector<std::vector<uint32_t>>              comp_cap_tris;
	std::vector<std::vector<Tri3D>>                 comp_tris;
	std::vector<Vec3>                               comp_bmin;
	std::vector<Vec3>                               comp_bmax;
};

void WeldPieceSurfToGrid (const qr_cut_surface_t &ss, std::vector<Vec3> &canon, WeldGridMap &grid,
                          std::vector<uint32_t> &v2w)
{
	v2w.resize (ss.num_verts, 0u);
	for (uint32_t v = 0u; v < ss.num_verts; v++)
	{
		const Vec3 p {ss.verts[v].skin.bind_pos[0], ss.verts[v].skin.bind_pos[1], ss.verts[v].skin.bind_pos[2]};
		v2w[v] = WeldPosInGrid (p, 0.18f, canon, grid);
	}
}

void UniteSurfTrisInDsu (const qr_cut_surface_t &ss, const std::vector<uint32_t> &v2w, std::vector<uint32_t> &dsu)
{
	for (uint32_t i = 0u; i + 2u < ss.num_indices; i += 3u)
	{
		const uint32_t i0 = ss.indices[i], i1 = ss.indices[i + 1u], i2 = ss.indices[i + 2u];
		if (i0 < ss.num_verts && i1 < ss.num_verts && i2 < ss.num_verts)
		{
			DsuUnite (dsu, v2w[i0], v2w[i1]);
			DsuUnite (dsu, v2w[i1], v2w[i2]);
		}
	}
}

size_t FindOrInsertCompId (IslandCompAccum &acc, uint32_t root, uint32_t num_surfs)
{
	const auto it = acc.comp_map.find (root);
	if (it != acc.comp_map.end ())
		return it->second;
	const size_t cid = acc.comp_surf_tris.size ();
	acc.comp_map.emplace (root, cid);
	acc.comp_surf_tris.emplace_back (num_surfs);
	acc.comp_cap_tris.emplace_back ();
	acc.comp_tris.emplace_back ();
	acc.comp_bmin.push_back ({1e30f, 1e30f, 1e30f});
	acc.comp_bmax.push_back ({-1e30f, -1e30f, -1e30f});
	return cid;
}

void AssignSurfTrisToComps (const qr_cut_surface_t &ss, const std::vector<uint32_t> &v2w,
                            std::vector<uint32_t> &dsu, uint32_t num_surfs, int surf_idx, IslandCompAccum &acc)
{
	const uint32_t nt = ss.num_indices / 3u;
	for (uint32_t t = 0u; t < nt; t++)
	{
		const uint32_t i0 = ss.indices[t * 3u], i1 = ss.indices[t * 3u + 1u], i2 = ss.indices[t * 3u + 2u];
		if (i0 >= ss.num_verts || i1 >= ss.num_verts || i2 >= ss.num_verts)
			continue;
		const size_t cid = FindOrInsertCompId (acc, DsuFind (dsu, v2w[i0]), num_surfs);
		if (surf_idx >= 0)
			acc.comp_surf_tris[cid][static_cast<size_t> (surf_idx)].push_back (t);
		else
			acc.comp_cap_tris[cid].push_back (t);

		const Vec3 pa {ss.verts[i0].skin.bind_pos[0], ss.verts[i0].skin.bind_pos[1], ss.verts[i0].skin.bind_pos[2]};
		const Vec3 pb {ss.verts[i1].skin.bind_pos[0], ss.verts[i1].skin.bind_pos[1], ss.verts[i1].skin.bind_pos[2]};
		const Vec3 pc {ss.verts[i2].skin.bind_pos[0], ss.verts[i2].skin.bind_pos[1], ss.verts[i2].skin.bind_pos[2]};
		const Tri3D t3 = MakeTri3D (pa, pb, pc);
		acc.comp_bmin[cid] = {std::min (acc.comp_bmin[cid].x, t3.bmin.x), std::min (acc.comp_bmin[cid].y, t3.bmin.y),
		                      std::min (acc.comp_bmin[cid].z, t3.bmin.z)};
		acc.comp_bmax[cid] = {std::max (acc.comp_bmax[cid].x, t3.bmax.x), std::max (acc.comp_bmax[cid].y, t3.bmax.y),
		                      std::max (acc.comp_bmax[cid].z, t3.bmax.z)};
		acc.comp_tris[cid].push_back (t3);
	}
}

bool CompsWithinSolidDist (const IslandCompAccum &acc, size_t i, size_t j, float solid_eps, float eps2)
{
	if (acc.comp_bmax[i].x + solid_eps < acc.comp_bmin[j].x || acc.comp_bmax[j].x + solid_eps < acc.comp_bmin[i].x ||
	    acc.comp_bmax[i].y + solid_eps < acc.comp_bmin[j].y || acc.comp_bmax[j].y + solid_eps < acc.comp_bmin[i].y ||
	    acc.comp_bmax[i].z + solid_eps < acc.comp_bmin[j].z || acc.comp_bmax[j].z + solid_eps < acc.comp_bmin[i].z)
		return false;
	return AreCompTrisWithinDist (acc.comp_tris[i], acc.comp_tris[j], solid_eps, eps2);
}

void MergeNearbyComps (const IslandCompAccum &acc, uint32_t num_surfs, float solid_eps,
                       std::vector<std::vector<std::vector<uint32_t>>> &solid_surf_tris,
                       std::vector<std::vector<uint32_t>> &solid_cap_tris)
{
	const size_t          num_c = acc.comp_surf_tris.size ();
	std::vector<uint32_t> comp_dsu (num_c);
	for (size_t i = 0u; i < num_c; i++)
		comp_dsu[i] = static_cast<uint32_t> (i);
	const float eps2 = solid_eps * solid_eps;
	for (size_t i = 0u; i < num_c; i++)
	{
		for (size_t j = i + 1u; j < num_c; j++)
		{
			if (DsuFind (comp_dsu, static_cast<uint32_t> (i)) != DsuFind (comp_dsu, static_cast<uint32_t> (j)) &&
			    CompsWithinSolidDist (acc, i, j, solid_eps, eps2))
				DsuUnite (comp_dsu, static_cast<uint32_t> (i), static_cast<uint32_t> (j));
		}
	}

	std::unordered_map<uint32_t, size_t> solid_map;
	for (size_t c = 0u; c < num_c; c++)
	{
		const uint32_t r = DsuFind (comp_dsu, static_cast<uint32_t> (c));
		const auto     it = solid_map.find (r);
		size_t         sid = 0u;
		if (it == solid_map.end ())
		{
			sid = solid_surf_tris.size ();
			solid_map.emplace (r, sid);
			solid_surf_tris.emplace_back (num_surfs);
			solid_cap_tris.emplace_back ();
		}
		else
			sid = it->second;
		for (uint32_t s = 0u; s < num_surfs; s++)
		{
			const auto &tl = acc.comp_surf_tris[c][s];
			solid_surf_tris[sid][s].insert (solid_surf_tris[sid][s].end (), tl.begin (), tl.end ());
		}
		const auto &cl = acc.comp_cap_tris[c];
		solid_cap_tris[sid].insert (solid_cap_tris[sid].end (), cl.begin (), cl.end ());
	}
}

std::vector<qr_cut_piece_t> BuildRankedIslandPieces (const qr_rig_t *rig, const qr_cut_piece_t &src,
                                                     const std::vector<std::vector<std::vector<uint32_t>>> &solid_surf_tris,
                                                     const std::vector<std::vector<uint32_t>> &solid_cap_tris)
{
	std::vector<qr_cut_piece_t> out;
	if (solid_surf_tris.size () <= 1u)
	{
		if (CountSurfaceTriangles (src) > 0u)
		{
			qr_cut_piece_t cp {};
			CopyPieceFull (src, cp);
			out.push_back (cp);
		}
		return out;
	}

	std::vector<std::pair<float, qr_cut_piece_t>> ranked;
	for (size_t c = 0u; c < solid_surf_tris.size (); c++)
	{
		qr_cut_piece_t cp {};
		InitEmptyPieceLike (src, src.part_mask, src.root_part, src.root_bone, cp);
		for (uint32_t s = 0u; s < src.num_surfaces; s++)
			CompactSurfaceTris (src.surfaces[s], solid_surf_tris[c][s], cp.surfaces[s]);
		CompactSurfaceTris (src.meat_cap, solid_cap_tris[c], cp.meat_cap);
		if (CountSurfaceTriangles (cp) == 0u)
		{
			QR_MeshCut_FreePiece (&cp);
			continue;
		}
		QR_MeshCut_FinalizePieceBounds (rig, nullptr, &cp);
		Vec3        dc {}, dmin {}, dmax {};
		const float area = ComputePieceOuterStats (cp, dc, dmin, dmax);
		ranked.emplace_back (area, cp);
	}
	std::sort (ranked.begin (), ranked.end (), [] (const auto &a, const auto &b) { return a.first > b.first; });
	for (auto &kv : ranked)
		out.push_back (kv.second);
	return out;
}

std::vector<qr_cut_piece_t> SplitPieceIntoConnectedIslands (const qr_rig_t *rig, const qr_cut_piece_t &src,
                                                            float solid_eps = 1.6f)
{
	std::vector<Vec3>                  canon;
	WeldGridMap                        grid;
	std::vector<std::vector<uint32_t>> surf_v2w (src.num_surfaces);
	std::vector<uint32_t>              cap_v2w;
	for (uint32_t s = 0u; s < src.num_surfaces; s++)
		WeldPieceSurfToGrid (src.surfaces[s], canon, grid, surf_v2w[s]);
	if (src.meat_cap.verts && src.meat_cap.num_verts > 0u)
		WeldPieceSurfToGrid (src.meat_cap, canon, grid, cap_v2w);

	std::vector<uint32_t> dsu (canon.size ());
	for (size_t i = 0u; i < dsu.size (); i++)
		dsu[i] = static_cast<uint32_t> (i);
	for (uint32_t s = 0u; s < src.num_surfaces; s++)
		UniteSurfTrisInDsu (src.surfaces[s], surf_v2w[s], dsu);
	if (src.meat_cap.verts && src.meat_cap.num_indices >= 3u)
		UniteSurfTrisInDsu (src.meat_cap, cap_v2w, dsu);

	IslandCompAccum acc {};
	for (uint32_t s = 0u; s < src.num_surfaces; s++)
		AssignSurfTrisToComps (src.surfaces[s], surf_v2w[s], dsu, src.num_surfaces, static_cast<int> (s), acc);
	if (src.meat_cap.verts && src.meat_cap.num_indices >= 3u)
		AssignSurfTrisToComps (src.meat_cap, cap_v2w, dsu, src.num_surfaces, -1, acc);

	if (acc.comp_surf_tris.size () <= 1u)
	{
		std::vector<qr_cut_piece_t> single;
		if (CountSurfaceTriangles (src) > 0u)
		{
			qr_cut_piece_t cp {};
			CopyPieceFull (src, cp);
			single.push_back (cp);
		}
		return single;
	}

	std::vector<std::vector<std::vector<uint32_t>>> solid_surf_tris;
	std::vector<std::vector<uint32_t>>              solid_cap_tris;
	MergeNearbyComps (acc, src.num_surfaces, solid_eps, solid_surf_tris, solid_cap_tris);
	return BuildRankedIslandPieces (rig, src, solid_surf_tris, solid_cap_tris);
}

void FreePieceVec (std::vector<qr_cut_piece_t> &vec)
{
	for (qr_cut_piece_t &p : vec)
		QR_MeshCut_FreePiece (&p);
	vec.clear ();
}

void SortPiecesDescByArea (std::vector<qr_cut_piece_t> &pieces)
{
	if (pieces.size () <= 1u)
		return;
	std::vector<std::pair<float, qr_cut_piece_t>> ranked;
	ranked.reserve (pieces.size ());
	for (qr_cut_piece_t &p : pieces)
	{
		Vec3        c {}, bmin {}, bmax {};
		const float area = ComputePieceOuterStats (p, c, bmin, bmax);
		ranked.emplace_back (area, p);
	}
	std::sort (ranked.begin (), ranked.end (), [] (const auto &a, const auto &b) { return a.first > b.first; });
	for (size_t i = 0u; i < ranked.size (); i++)
		pieces[i] = ranked[i].second;
}

void ExtractPreexistingTinyIslands (float min_area, std::vector<qr_cut_piece_t> &io_major,
                                    std::vector<qr_cut_piece_t> &out_tiny)
{
	out_tiny.clear ();
	if (io_major.size () <= 1u)
		return;

	SortPiecesDescByArea (io_major);
	std::vector<qr_cut_piece_t> kept;
	kept.reserve (io_major.size ());
	for (size_t i = 0u; i < io_major.size (); i++)
	{
		Vec3        c {}, bmin {}, bmax {};
		const float area = ComputePieceOuterStats (io_major[i], c, bmin, bmax);
		const bool  is_major = (area >= min_area && CountSurfaceTriangles (io_major[i]) >= 6u);
		if (is_major || kept.empty ())
			kept.push_back (io_major[i]);
		else
			out_tiny.push_back (io_major[i]);
	}
	io_major = std::move (kept);
}

void ReattachNearbyTinyIslands (const qr_rig_t *rig, std::vector<qr_cut_piece_t> &tiny_list,
                                const std::vector<qr_cut_piece_t *> &targets, float max_dist = 4.5f)
{
	const float max_d2 = max_dist * max_dist;
	for (qr_cut_piece_t &tp : tiny_list)
	{
		qr_cut_piece_t *best_t = nullptr;
		float           best_d2 = max_d2 + 1e-4f;
		for (qr_cut_piece_t *cand : targets)
		{
			if (!cand || CountSurfaceTriangles (*cand) == 0u)
				continue;
			const float d2 = MinPieceOuterTriDistSq (tp, *cand, 0.01f);
			if (d2 <= max_d2 && d2 < best_d2)
			{
				best_d2 = d2;
				best_t = cand;
			}
		}
		if (best_t)
		{
			for (uint32_t s = 0u; s < best_t->num_surfaces && s < tp.num_surfaces; s++)
				AppendCutSurfaceInto (tp.surfaces[s], best_t->surfaces[s]);
			AppendCutSurfaceInto (tp.meat_cap, best_t->meat_cap);
			QR_MeshCut_FinalizePieceBounds (rig, nullptr, best_t);
		}
		QR_MeshCut_FreePiece (&tp);
	}
	tiny_list.clear ();
}

float NextRand01 (uint32_t &state)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return static_cast<float> (state & 0x00FFFFFFu) / 16777216.0f;
}

Vec3 MakeObliquePlaneNormal (const Vec3 &base_axis, const Vec3 &ortho_a, const Vec3 &ortho_b, uint32_t &rng)
{
	const float deg = 12.0f + 6.0f * NextRand01 (rng);
	const float rad = deg * (3.14159265f / 180.0f);
	const float phi = 6.2831853f * NextRand01 (rng);
	const Vec3  tilt = Add3 (Scale3 (ortho_a, std::cos (phi)), Scale3 (ortho_b, std::sin (phi)));
	return Norm3 (Add3 (Scale3 (base_axis, std::cos (rad)), Scale3 (tilt, std::sin (rad))), base_axis);
}

bool ValidateIslandsMinSize (const std::vector<qr_cut_piece_t> &islands, float min_area, uint32_t min_tris)
{
	if (islands.empty ())
		return false;
	for (const qr_cut_piece_t &p : islands)
	{
		Vec3        c {}, bmin {}, bmax {};
		const float area = ComputePieceOuterStats (p, c, bmin, bmax);
		if (CountSurfaceTriangles (p) < min_tris || area < min_area)
			return false;
	}
	return true;
}

struct PlaneGridFilter
{
	const qr_rig_t *rig = nullptr;
	Vec3            base_pos {};
	Vec3            n {};
	float           span = 0.0f;
	float           min_area = 0.0f;
	uint32_t        min_tris = 0u;
	const float    *meat_uv_box = nullptr;
	bool            wide_offsets = false;
};

bool TrySplitPieceByPlaneFiltered (const PlaneGridFilter &flt, const qr_cut_piece_t &piece,
                                   std::vector<qr_cut_piece_t> &out_neg, std::vector<qr_cut_piece_t> &out_pos)
{
	const float offsets[5] = {0.0f, 0.11f * flt.span, -0.11f * flt.span, 0.19f * flt.span, -0.19f * flt.span};
	const int   num_off = flt.wide_offsets ? 5 : 3;
	for (int oi = 0; oi < num_off; oi++)
	{
		const float    off = offsets[oi];
		qr_cut_piece_t neg {}, pos {};
		SlicePieceByGeometricPlane (flt.rig, piece, Add3 (flt.base_pos, Scale3 (flt.n, off)), flt.n, flt.meat_uv_box,
		                            neg, pos);
		if (CountSurfaceTriangles (neg) < flt.min_tris || CountSurfaceTriangles (pos) < flt.min_tris)
		{
			QR_MeshCut_FreePiece (&neg);
			QR_MeshCut_FreePiece (&pos);
			continue;
		}
		std::vector<qr_cut_piece_t> ni = SplitPieceIntoConnectedIslands (flt.rig, neg);
		std::vector<qr_cut_piece_t> pi = SplitPieceIntoConnectedIslands (flt.rig, pos);
		QR_MeshCut_FreePiece (&neg);
		QR_MeshCut_FreePiece (&pos);
		if (ValidateIslandsMinSize (ni, flt.min_area, flt.min_tris) &&
		    ValidateIslandsMinSize (pi, flt.min_area, flt.min_tris))
		{
			out_neg = std::move (ni);
			out_pos = std::move (pi);
			return true;
		}
		FreePieceVec (ni);
		FreePieceVec (pi);
	}
	return false;
}

void SubdividePiecesByPlane (const PlaneGridFilter &flt, std::vector<qr_cut_piece_t> &io_pieces, uint32_t budget)
{
	std::vector<qr_cut_piece_t> next;
	next.reserve (budget);
	for (size_t i = 0u; i < io_pieces.size (); i++)
	{
		const size_t remaining_other = io_pieces.size () - 1u - i;
		if (next.size () + remaining_other + 2u <= budget)
		{
			std::vector<qr_cut_piece_t> ni, pi;
			if (TrySplitPieceByPlaneFiltered (flt, io_pieces[i], ni, pi) &&
			    next.size () + remaining_other + ni.size () + pi.size () <= budget)
			{
				QR_MeshCut_FreePiece (&io_pieces[i]);
				for (qr_cut_piece_t &p : ni)
					next.push_back (p);
				for (qr_cut_piece_t &p : pi)
					next.push_back (p);
				continue;
			}
			FreePieceVec (ni);
			FreePieceVec (pi);
		}
		next.push_back (io_pieces[i]);
	}
	io_pieces = std::move (next);
}

struct GridPlaneTriad
{
	Vec3  zn {}, xn {}, yn {};
	Vec3  z_pos {}, x_pos {}, y_pos {};
	float span_x = 8.0f, span_y = 8.0f, span_z = 8.0f;
};

GridPlaneTriad BuildGridPlaneTriad (const Vec3 &centroid, const Vec3 &bmin, const Vec3 &bmax, uint32_t &io_rng)
{
	GridPlaneTriad t {};
	t.span_x = std::max (8.0f, bmax.x - bmin.x);
	t.span_y = std::max (8.0f, bmax.y - bmin.y);
	t.span_z = std::max (8.0f, bmax.z - bmin.z);
	t.zn = MakeObliquePlaneNormal ({0.0f, 0.0f, 1.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, io_rng);
	t.xn = MakeObliquePlaneNormal ({1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, io_rng);
	t.yn = MakeObliquePlaneNormal ({0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, io_rng);
	t.z_pos = Add3 (centroid, Scale3 (t.zn, (-0.08f + 0.16f * NextRand01 (io_rng)) * t.span_z));
	t.x_pos = Add3 (centroid, Scale3 (t.xn, (-0.08f + 0.16f * NextRand01 (io_rng)) * t.span_x));
	t.y_pos = Add3 (centroid, Scale3 (t.yn, (-0.08f + 0.16f * NextRand01 (io_rng)) * t.span_y));
	return t;
}

void PartitionIslandsByZPlane (const qr_rig_t *rig, const GridPlaneTriad &triad, float min_area,
                               const float *meat_uv_box, std::vector<qr_cut_piece_t> &base_islands,
                               std::vector<qr_cut_piece_t> &low_pieces, std::vector<qr_cut_piece_t> &high_pieces)
{
	const PlaneGridFilter z_flt {rig, triad.z_pos, triad.zn, triad.span_z, min_area, 6u, meat_uv_box, false};
	for (size_t i = 0u; i < base_islands.size (); i++)
	{
		std::vector<qr_cut_piece_t> ni, pi;
		if (TrySplitPieceByPlaneFiltered (z_flt, base_islands[i], ni, pi))
		{
			QR_MeshCut_FreePiece (&base_islands[i]);
			low_pieces.insert (low_pieces.end (), ni.begin (), ni.end ());
			high_pieces.insert (high_pieces.end (), pi.begin (), pi.end ());
			continue;
		}
		FreePieceVec (ni);
		FreePieceVec (pi);
		Vec3 ic {}, imin {}, imax {};
		ComputePieceOuterStats (base_islands[i], ic, imin, imax);
		if (Dot3 (Sub3 (ic, triad.z_pos), triad.zn) >= 0.0f)
			high_pieces.push_back (base_islands[i]);
		else
			low_pieces.push_back (base_islands[i]);
	}
}

void AppendAssignedZonePieces (std::vector<qr_cut_piece_t> &sub_pieces, std::vector<qr_cut_piece_t> &anchor_pieces,
                               std::vector<qr_cut_piece_t> &final_pieces)
{
	SortPiecesDescByArea (anchor_pieces);
	for (qr_cut_piece_t &p : sub_pieces)
	{
		p.root_part = 1;
		final_pieces.push_back (p);
	}
	for (size_t k = 0u; k < anchor_pieces.size (); k++)
	{
		anchor_pieces[k].root_part = (k == 0u) ? 0 : 1;
		final_pieces.push_back (anchor_pieces[k]);
	}
}

void ApplyFullZoneFallbackCuts (const qr_rig_t *rig, const GridPlaneTriad &triad, float total_area,
                                const float *meat_uv_box, uint32_t max_pieces,
                                std::vector<qr_cut_piece_t> &final_pieces)
{
	if (final_pieces.size () > 2u)
		return;
	const float fb_area = std::max (1.5f, 0.045f * total_area);
	if (final_pieces.size () == 1u)
	{
		const PlaneGridFilter zfb {rig, triad.z_pos, triad.zn, triad.span_z, fb_area, 4u, meat_uv_box, true};
		SubdividePiecesByPlane (zfb, final_pieces, max_pieces);
	}
	SubdividePiecesByPlane (PlaneGridFilter {rig, triad.y_pos, triad.yn, triad.span_y, fb_area, 4u, meat_uv_box, true},
	                        final_pieces, max_pieces);
	SubdividePiecesByPlane (PlaneGridFilter {rig, triad.x_pos, triad.xn, triad.span_x, fb_area, 4u, meat_uv_box, true},
	                        final_pieces, max_pieces);
	if (final_pieces.size () > 2u || final_pieces.empty () || final_pieces.size () + 1u > max_pieces)
		return;

	SortPiecesDescByArea (final_pieces);
	Vec3 c0 {}, pmin {}, pmax {};
	ComputePieceOuterStats (final_pieces[0], c0, pmin, pmax);
	const Vec3  ax_n[2] = {triad.yn, triad.xn};
	const float ax_s[2] = {std::max (6.0f, pmax.y - pmin.y), std::max (6.0f, pmax.x - pmin.x)};
	for (int a = 0; a < 2; a++)
	{
		std::vector<qr_cut_piece_t> ni, pi;
		const PlaneGridFilter       ax_flt {rig, c0, ax_n[a], ax_s[a], fb_area, 4u, meat_uv_box, true};
		if (TrySplitPieceByPlaneFiltered (ax_flt, final_pieces[0], ni, pi) &&
		    final_pieces.size () - 1u + ni.size () + pi.size () <= max_pieces)
		{
			QR_MeshCut_FreePiece (&final_pieces[0]);
			final_pieces.erase (final_pieces.begin ());
			final_pieces.insert (final_pieces.end (), ni.begin (), ni.end ());
			final_pieces.insert (final_pieces.end (), pi.begin (), pi.end ());
			break;
		}
		FreePieceVec (ni);
		FreePieceVec (pi);
	}
}

uint32_t CommitGridCutOutput (const qr_rig_t *rig, std::vector<qr_cut_piece_t> &final_pieces,
                               std::vector<qr_cut_piece_t> &tiny_details, qr_cut_piece_t *out_pieces,
                               uint32_t max_pieces)
{
	const uint32_t                out_n = std::min<uint32_t> (static_cast<uint32_t> (final_pieces.size ()), max_pieces);
	std::vector<qr_cut_piece_t *> target_ptrs;
	target_ptrs.reserve (out_n);
	for (uint32_t i = 0u; i < out_n; i++)
	{
		out_pieces[i] = final_pieces[i];
		target_ptrs.push_back (&out_pieces[i]);
	}
	for (uint32_t i = out_n; i < final_pieces.size (); i++)
		QR_MeshCut_FreePiece (&final_pieces[i]);
	ReattachNearbyTinyIslands (rig, tiny_details, target_ptrs, 4.5f);
	return out_n;
}

struct GridZoneExecCfg
{
	const qr_rig_t     *rig = nullptr;
	const GridPlaneTriad &triad;
	qr_dismember_zone_t zone = QR_DISMEMBER_FULL;
	const float        *meat_uv_box = nullptr;
	float               total_area = 0.0f;
	float               min_area = 0.0f;
	uint32_t            max_pieces = 0u;
};

bool AssembleZoneGridPieces (const GridZoneExecCfg &cfg, std::vector<qr_cut_piece_t> &low_pieces,
                             std::vector<qr_cut_piece_t> &high_pieces, std::vector<qr_cut_piece_t> &final_pieces)
{
	const bool both_sides = !low_pieces.empty () && !high_pieces.empty ();
	if ((cfg.zone == QR_DISMEMBER_UPPER || cfg.zone == QR_DISMEMBER_LOWER) && both_sides)
	{
		std::vector<qr_cut_piece_t> &sub = (cfg.zone == QR_DISMEMBER_UPPER) ? high_pieces : low_pieces;
		std::vector<qr_cut_piece_t> &anc = (cfg.zone == QR_DISMEMBER_UPPER) ? low_pieces : high_pieces;
		const uint32_t rem_budget =
		    (cfg.max_pieces > anc.size ()) ? (cfg.max_pieces - static_cast<uint32_t> (anc.size ())) : 0u;
		const PlaneGridFilter x_flt {cfg.rig,        cfg.triad.x_pos, cfg.triad.xn,     cfg.triad.span_x,
		                             cfg.min_area,   6u,              cfg.meat_uv_box, false};
		const PlaneGridFilter y_flt {cfg.rig,        cfg.triad.y_pos, cfg.triad.yn,     cfg.triad.span_y,
		                             cfg.min_area,   6u,              cfg.meat_uv_box, false};
		SubdividePiecesByPlane (cfg.zone == QR_DISMEMBER_UPPER ? x_flt : y_flt, sub, rem_budget);
		SubdividePiecesByPlane (cfg.zone == QR_DISMEMBER_UPPER ? y_flt : x_flt, sub, rem_budget);
		AppendAssignedZonePieces (sub, anc, final_pieces);
		return true;
	}
	if (cfg.zone != QR_DISMEMBER_FULL)
	{
		FreePieceVec (low_pieces);
		FreePieceVec (high_pieces);
		return false;
	}
	final_pieces.insert (final_pieces.end (), high_pieces.begin (), high_pieces.end ());
	final_pieces.insert (final_pieces.end (), low_pieces.begin (), low_pieces.end ());
	SubdividePiecesByPlane (
	    PlaneGridFilter {cfg.rig, cfg.triad.x_pos, cfg.triad.xn, cfg.triad.span_x, cfg.min_area, 6u, cfg.meat_uv_box,
	                     false},
	    final_pieces, cfg.max_pieces);
	SubdividePiecesByPlane (
	    PlaneGridFilter {cfg.rig, cfg.triad.y_pos, cfg.triad.yn, cfg.triad.span_y, cfg.min_area, 6u, cfg.meat_uv_box,
	                     false},
	    final_pieces, cfg.max_pieces);
	ApplyFullZoneFallbackCuts (cfg.rig, cfg.triad, cfg.total_area, cfg.meat_uv_box, cfg.max_pieces, final_pieces);
	for (qr_cut_piece_t &p : final_pieces)
		p.root_part = 1;
	return true;
}

uint32_t RunMdlGridCuts (const qr_rig_t *rig, const qr_cut_piece_t *src_body, qr_dismember_zone_t zone, uint32_t seed,
                         const float *meat_uv_box, qr_cut_piece_t *out_pieces, uint32_t max_pieces)
{
	Vec3        centroid {}, bmin {}, bmax {};
	const float total_area = ComputePieceOuterStats (*src_body, centroid, bmin, bmax);
	if (total_area <= 1e-4f || CountSurfaceTriangles (*src_body) < 8u)
		return 0u;

	const float    min_area = std::max (2.0f, 0.060f * total_area);
	uint32_t       rng = seed ? seed : 0xA511E9B3u;
	GridPlaneTriad triad = BuildGridPlaneTriad (centroid, bmin, bmax, rng);

	std::vector<qr_cut_piece_t> base_islands = SplitPieceIntoConnectedIslands (rig, *src_body);
	std::vector<qr_cut_piece_t> tiny_details;
	ExtractPreexistingTinyIslands (min_area, base_islands, tiny_details);
	if (base_islands.empty ())
	{
		FreePieceVec (tiny_details);
		return 0u;
	}

	std::vector<qr_cut_piece_t> low_pieces, high_pieces, final_pieces;
	PartitionIslandsByZPlane (rig, triad, min_area, meat_uv_box, base_islands, low_pieces, high_pieces);
	const GridZoneExecCfg zcfg {rig, triad, zone, meat_uv_box, total_area, min_area, max_pieces};
	if (!AssembleZoneGridPieces (zcfg, low_pieces, high_pieces, final_pieces))
	{
		FreePieceVec (tiny_details);
		return 0u;
	}
	return CommitGridCutOutput (rig, final_pieces, tiny_details, out_pieces, max_pieces);
}

Vec3 ResolveBindImpactPoint (const qr_rig_t *rig, const qr_cut_piece_t &src, const float *skin_mats12,
                             const float hit_pos_world_qu[3], const Vec3 &fallback)
{
	if (!hit_pos_world_qu)
		return fallback;
	const uint32_t nb = rig ? std::max<uint32_t> (1u, rig->num_bones) : 1u;
	float          best_d2 = 1e30f;
	Vec3           best_bind = fallback;
	for (uint32_t s = 0u; s < src.num_surfaces; s++)
	{
		const qr_cut_surface_t &ss = src.surfaces[s];
		for (uint32_t v = 0u; v < ss.num_verts; v++)
		{
			const qr_vert_skin_t &sk = ss.verts[v].skin;
			float                 wp[3] {sk.bind_pos[0], sk.bind_pos[1], sk.bind_pos[2]};
			if (skin_mats12)
			{
				wp[0] = wp[1] = wp[2] = 0.0f;
				for (int k = 0; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
				{
					if (sk.weight[k] <= 0.0f)
						continue;
					const uint32_t b = std::min<uint32_t> (sk.bone_idx[k], nb - 1u);
					float          tp[3] {};
					TransformPointMat12 (skin_mats12 + static_cast<size_t> (b) * 12u, sk.bind_pos, tp);
					for (int a = 0; a < 3; a++)
						wp[a] += tp[a] * sk.weight[k];
				}
			}
			const float dx = wp[0] - hit_pos_world_qu[0];
			const float dy = wp[1] - hit_pos_world_qu[1];
			const float dz = wp[2] - hit_pos_world_qu[2];
			const float d2 = dx * dx + dy * dy + dz * dz;
			if (d2 < best_d2)
			{
				best_d2 = d2;
				best_bind = {sk.bind_pos[0], sk.bind_pos[1], sk.bind_pos[2]};
			}
		}
	}
	return best_bind;
}

float EstimateCutSideSurfaceArea (const qr_cut_piece_t &src, const Vec3 &centroid, const Vec3 &n, float d_thresh)
{
	float pos_area = 0.0f;
	for (uint32_t s = 0u; s < src.num_surfaces; s++)
	{
		const qr_cut_surface_t &ss = src.surfaces[s];
		for (uint32_t i = 0u; i + 2u < ss.num_indices; i += 3u)
		{
			const uint32_t i0 = ss.indices[i], i1 = ss.indices[i + 1u], i2 = ss.indices[i + 2u];
			if (i0 >= ss.num_verts || i1 >= ss.num_verts || i2 >= ss.num_verts)
				continue;
			const Vec3 p0 {ss.verts[i0].skin.bind_pos[0], ss.verts[i0].skin.bind_pos[1],
			               ss.verts[i0].skin.bind_pos[2]};
			const Vec3 p1 {ss.verts[i1].skin.bind_pos[0], ss.verts[i1].skin.bind_pos[1],
			               ss.verts[i1].skin.bind_pos[2]};
			const Vec3 p2 {ss.verts[i2].skin.bind_pos[0], ss.verts[i2].skin.bind_pos[1],
			               ss.verts[i2].skin.bind_pos[2]};
			const Vec3 ctr = Scale3 (Add3 (Add3 (p0, p1), p2), 1.0f / 3.0f);
			if (Dot3 (Sub3 (ctr, centroid), n) >= d_thresh)
				pos_area += 0.5f * Len3 (Cross3 (Sub3 (p1, p0), Sub3 (p2, p0)));
		}
	}
	return pos_area;
}

uint64_t ComputeRemovedPartMask (const qr_rig_t *rig, const qr_cut_piece_t &src, const qr_cut_piece_t &kept_body)
{
	if (!rig || rig->num_parts <= 1u)
		return 0ull;
	std::array<uint32_t, 64> orig_v {}, kept_v {};
	auto accum_counts = [rig] (const qr_cut_piece_t &pc, std::array<uint32_t, 64> &counts) {
		for (uint32_t s = 0u; s < pc.num_surfaces; s++)
		{
			const qr_cut_surface_t &ss = pc.surfaces[s];
			for (uint32_t v = 0u; v < ss.num_verts; v++)
			{
				const int p = BoneToPartIdx (rig, ss.verts[v].skin.bone_idx[0]);
				if (p > 0 && p < 64)
					counts[static_cast<size_t> (p)]++;
			}
		}
	};
	accum_counts (src, orig_v);
	accum_counts (kept_body, kept_v);

	uint64_t mask = 0ull;
	for (uint32_t p = 1u; p < rig->num_parts && p < 64u; p++)
	{
		if (orig_v[p] >= 4u && kept_v[p] * 10u < orig_v[p] * 3u)
		{
			mask |= (1ull << p);
			if (rig->parts[p].severable != 0u)
				mask |= rig->parts[p].subtree_part_mask;
		}
	}
	return mask & ~1ull;
}

struct MdlSectorTrialCfg
{
	const qr_rig_t *rig = nullptr;
	Vec3            centroid {};
	float           total_area = 0.0f;
	float           min_area = 0.0f;
	const float    *uv_box = nullptr;
};

bool ComputeNormalProjMid (const qr_cut_piece_t &clean_body, const Vec3 &centroid, const Vec3 &n, float total_area,
                           float &out_dmin, float &out_dmax, float &out_t_mid)
{
	float d_min = 1e30f, d_max = -1e30f;
	for (uint32_t s = 0u; s < clean_body.num_surfaces; s++)
	{
		const qr_cut_surface_t &ss = clean_body.surfaces[s];
		for (uint32_t v = 0u; v < ss.num_verts; v++)
		{
			const Vec3 p {ss.verts[v].skin.bind_pos[0], ss.verts[v].skin.bind_pos[1],
			              ss.verts[v].skin.bind_pos[2]};
			const float d = Dot3 (Sub3 (p, centroid), n);
			d_min = std::min (d_min, d);
			d_max = std::max (d_max, d);
		}
	}
	const float span = d_max - d_min;
	if (span < 4.0f)
		return false;

	float       lo = d_min + 0.12f * span;
	float       hi = d_max - 0.12f * span;
	const float target = 0.24f * total_area;
	for (int it = 0; it < 10; it++)
	{
		const float mid = 0.5f * (lo + hi);
		if (EstimateCutSideSurfaceArea (clean_body, centroid, n, mid) > target)
			lo = mid;
		else
			hi = mid;
	}
	out_dmin = d_min;
	out_dmax = d_max;
	out_t_mid = 0.5f * (lo + hi);
	return true;
}

bool ValidateSectorSplitSizes (float total_area, const std::vector<qr_cut_piece_t> &ni,
                               const std::vector<qr_cut_piece_t> &pi)
{
	Vec3        bc {}, bmin {}, bmax {};
	const float body_area = ComputePieceOuterStats (ni[0], bc, bmin, bmax);
	float       sec_area = 0.0f;
	for (size_t k = 1u; k < ni.size (); k++)
		sec_area += ComputePieceOuterStats (ni[k], bc, bmin, bmax);
	for (const qr_cut_piece_t &p : pi)
		sec_area += ComputePieceOuterStats (p, bc, bmin, bmax);

	return body_area >= 0.45f * total_area && CountSurfaceTriangles (ni[0]) >= 12u &&
	       sec_area >= 0.09f * total_area && sec_area <= 0.50f * total_area;
}

bool TryEvaluateSectorTrial (const MdlSectorTrialCfg &cfg, const qr_cut_piece_t &clean_body, const Vec3 &n, float t_val,
                             qr_cut_piece_t *out_body, std::vector<qr_cut_piece_t> &out_sectors)
{
	qr_cut_piece_t neg {}, pos {};
	SlicePieceByGeometricPlane (cfg.rig, clean_body, Add3 (cfg.centroid, Scale3 (n, t_val)), n, cfg.uv_box, neg, pos);
	if (CountSurfaceTriangles (neg) < 12u || CountSurfaceTriangles (pos) < 6u)
	{
		QR_MeshCut_FreePiece (&neg);
		QR_MeshCut_FreePiece (&pos);
		return false;
	}
	std::vector<qr_cut_piece_t> ni = SplitPieceIntoConnectedIslands (cfg.rig, neg);
	std::vector<qr_cut_piece_t> pi = SplitPieceIntoConnectedIslands (cfg.rig, pos);
	QR_MeshCut_FreePiece (&neg);
	QR_MeshCut_FreePiece (&pos);
	if (ni.empty () || pi.empty () || !ValidateIslandsMinSize (ni, cfg.min_area, 6u) ||
	    !ValidateIslandsMinSize (pi, cfg.min_area, 6u) || !ValidateSectorSplitSizes (cfg.total_area, ni, pi))
	{
		FreePieceVec (ni);
		FreePieceVec (pi);
		return false;
	}
	*out_body = ni[0];
	out_body->root_part = 0;
	for (size_t k = 1u; k < ni.size (); k++)
	{
		ni[k].root_part = 1;
		out_sectors.push_back (ni[k]);
	}
	for (qr_cut_piece_t &p : pi)
	{
		p.root_part = 1;
		out_sectors.push_back (p);
	}
	return true;
}

bool TryMdlSectorAtNormal (const MdlSectorTrialCfg &cfg, const qr_cut_piece_t &clean_body, const Vec3 &n,
                           qr_cut_piece_t *out_body, std::vector<qr_cut_piece_t> &out_sectors)
{
	float d_min = 0.0f, d_max = 0.0f, t_mid = 0.0f;
	if (!ComputeNormalProjMid (clean_body, cfg.centroid, n, cfg.total_area, d_min, d_max, t_mid))
		return false;

	const float span = d_max - d_min;
	const float trials[6] = {
	    t_mid,
	    t_mid - 0.06f * span,
	    t_mid - 0.12f * span,
	    t_mid + 0.06f * span,
	    t_mid - 0.18f * span,
	    t_mid + 0.12f * span,
	};
	for (float t_val : trials)
	{
		if (t_val > d_min + 0.06f * span && t_val < d_max - 0.06f * span &&
		    TryEvaluateSectorTrial (cfg, clean_body, n, t_val, out_body, out_sectors))
			return true;
	}
	return false;
}

enum BoundedTriTag : uint8_t
{
	BTRI_KEPT = 0u,
	BTRI_DETACHED = 1u,
	BTRI_SPLIT_PLUS_DET = 2u,
	BTRI_SPLIT_MINUS_DET = 3u,
};

struct BoundedDisjointSet
{
	std::vector<uint32_t> parent;

	void Reset (size_t count)
	{
		parent.resize (count);
		for (size_t i = 0u; i < count; i++)
			parent[i] = static_cast<uint32_t> (i);
	}

	uint32_t Find (uint32_t x)
	{
		while (parent[x] != x)
		{
			parent[x] = parent[parent[x]];
			x = parent[x];
		}
		return x;
	}

	void Union (uint32_t a, uint32_t b)
	{
		const uint32_t ra = Find (a);
		const uint32_t rb = Find (b);
		if (ra != rb)
			parent[rb] = ra;
	}
};

uint64_t MakeBoundedEdgeKey (uint32_t a, uint32_t b)
{
	const uint32_t lo = std::min (a, b);
	const uint32_t hi = std::max (a, b);
	return (static_cast<uint64_t> (lo) << 32) | static_cast<uint64_t> (hi);
}

bool BoundedSegIntersectsRect2D (const Vec2 &p0, const Vec2 &p1, float hw, float hh)
{
	const float dx = p1.x - p0.x;
	const float dy = p1.y - p0.y;
	float       t0 = 0.0f;
	float       t1 = 1.0f;
	const float p[4] = {-dx, dx, -dy, dy};
	const float q[4] = {p0.x + hw, hw - p0.x, p0.y + hh, hh - p0.y};
	for (int i = 0; i < 4; i++)
	{
		if (std::fabs (p[i]) < 1e-7f)
		{
			if (q[i] < 0.0f)
				return false;
		}
		else
		{
			const float r = q[i] / p[i];
			if (p[i] < 0.0f)
			{
				if (r > t1)
					return false;
				if (r > t0)
					t0 = r;
			}
			else
			{
				if (r < t0)
					return false;
				if (r < t1)
					t1 = r;
			}
		}
	}
	return t0 <= t1;
}

Vec3 ComputePieceRefAreaCentroid (const qr_cut_piece_t &piece)
{
	double total_area = 0.0;
	double wx = 0.0, wy = 0.0, wz = 0.0;
	for (uint32_t s = 0u; s < piece.num_surfaces; s++)
	{
		const qr_cut_surface_t &ss = piece.surfaces[s];
		for (uint32_t i = 0u; i + 2u < ss.num_indices; i += 3u)
		{
			const uint32_t i0 = ss.indices[i], i1 = ss.indices[i + 1u], i2 = ss.indices[i + 2u];
			if (i0 >= ss.num_verts || i1 >= ss.num_verts || i2 >= ss.num_verts)
				continue;
			const Vec3 a {ss.verts[i0].ref_pos[0], ss.verts[i0].ref_pos[1], ss.verts[i0].ref_pos[2]};
			const Vec3 b {ss.verts[i1].ref_pos[0], ss.verts[i1].ref_pos[1], ss.verts[i1].ref_pos[2]};
			const Vec3 c {ss.verts[i2].ref_pos[0], ss.verts[i2].ref_pos[1], ss.verts[i2].ref_pos[2]};
			const float area = 0.5f * Len3 (Cross3 (Sub3 (b, a), Sub3 (c, a)));
			total_area += area;
			wx += static_cast<double> (area) * (a.x + b.x + c.x) / 3.0;
			wy += static_cast<double> (area) * (a.y + b.y + c.y) / 3.0;
			wz += static_cast<double> (area) * (a.z + b.z + c.z) / 3.0;
		}
	}
	return (total_area > 1e-5)
	           ? Vec3 {static_cast<float> (wx / total_area), static_cast<float> (wy / total_area),
	                   static_cast<float> (wz / total_area)}
	           : Vec3 {};
}

struct BoundedSurfTriRef
{
	uint32_t surf_idx = 0u;
	uint32_t idx0 = 0u;
	uint32_t w[3] {};
	int32_t  island_id = -1;
	uint8_t  tag = BTRI_KEPT;
};

struct BoundedCrossEntry
{
	size_t   flat_tri = 0u;
	uint64_t edge_key[2] {};
	Vec2     seg_uv[2] {};
};

struct BoundedCutPlan
{
	std::vector<std::vector<uint8_t>> surf_tri_tags;
	std::vector<uint8_t>              cap_tri_tags;
	Vec3                              plane_n {};
	Vec3                              dominant_outward_n {};
};

struct BoundedCrossFieldIn
{
	const std::vector<BoundedSurfTriRef> &tris;
	const std::vector<float>             &ref_d;
	const std::vector<float>             &ref_u;
	const std::vector<float>             &ref_v;
	float                                 hw = 0.0f;
	float                                 hh = 0.0f;
};

struct BoundedCrossLoopsOut
{
	std::vector<BoundedCrossEntry>   cross_entries;
	std::vector<std::vector<size_t>> loops;
	std::vector<int32_t>             tri_to_loop;
};

using CrossEdgeMap = std::unordered_map<uint64_t, std::vector<size_t>>;

void CollectBoundedCrossEntries (const BoundedCrossFieldIn &in, std::vector<BoundedCrossEntry> &cross_entries,
                                 CrossEdgeMap &edge_to_cross)
{
	for (size_t ti = 0u; ti < in.tris.size (); ti++)
	{
		const uint32_t *w = in.tris[ti].w;
		const int       pos_count = (in.ref_d[w[0]] > 0.0f) + (in.ref_d[w[1]] > 0.0f) + (in.ref_d[w[2]] > 0.0f);
		if (pos_count == 0 || pos_count == 3)
			continue;
		BoundedCrossEntry ce;
		ce.flat_tri = ti;
		int found = 0;
		for (int k = 0; k < 3; k++)
		{
			const uint32_t wa = w[k];
			const uint32_t wb = w[(k + 1) % 3];
			if ((in.ref_d[wa] > 0.0f) != (in.ref_d[wb] > 0.0f) && found < 2)
			{
				const float denom = in.ref_d[wa] - in.ref_d[wb];
				const float t = (std::fabs (denom) > 1e-6f) ? std::clamp (in.ref_d[wa] / denom, 0.0f, 1.0f) : 0.5f;
				ce.edge_key[found] = MakeBoundedEdgeKey (wa, wb);
				ce.seg_uv[found] = {in.ref_u[wa] + (in.ref_u[wb] - in.ref_u[wa]) * t,
				                    in.ref_v[wa] + (in.ref_v[wb] - in.ref_v[wa]) * t};
				found++;
			}
		}
		if (found == 2)
		{
			const size_t ci = cross_entries.size ();
			cross_entries.push_back (ce);
			edge_to_cross[ce.edge_key[0]].push_back (ci);
			edge_to_cross[ce.edge_key[1]].push_back (ci);
		}
	}
}

struct CrossRectLimits
{
	float hw = 0.0f;
	float hh = 0.0f;
	float max_ring_u = 0.0f;
	float max_ring_v = 0.0f;
};

bool TraceBoundedCrossLoop (const std::vector<BoundedCrossEntry> &cross_entries, const CrossEdgeMap &edge_to_cross,
                            const CrossRectLimits &lim, size_t start_ci, std::vector<uint8_t> &visited,
                            std::vector<size_t> &out_loop_tris)
{
	std::vector<size_t> queue {start_ci};
	bool                touches_card = false;
	for (size_t head = 0u; head < queue.size (); head++)
	{
		const BoundedCrossEntry &cur = cross_entries[queue[head]];
		const bool               in_bounds = std::fabs (cur.seg_uv[0].x) <= lim.max_ring_u &&
		                                     std::fabs (cur.seg_uv[0].y) <= lim.max_ring_v &&
		                                     std::fabs (cur.seg_uv[1].x) <= lim.max_ring_u &&
		                                     std::fabs (cur.seg_uv[1].y) <= lim.max_ring_v;
		if (!in_bounds)
			continue;
		out_loop_tris.push_back (cur.flat_tri);
		if (BoundedSegIntersectsRect2D (cur.seg_uv[0], cur.seg_uv[1], lim.hw, lim.hh))
			touches_card = true;
		for (int e = 0; e < 2; e++)
		{
			const auto it = edge_to_cross.find (cur.edge_key[e]);
			if (it == edge_to_cross.end ())
				continue;
			for (size_t nb : it->second)
			{
				if (!visited[nb])
				{
					visited[nb] = 1u;
					queue.push_back (nb);
				}
			}
		}
	}
	return touches_card;
}

void CollectBoundedCrossLoops (const BoundedCrossFieldIn &in, BoundedCrossLoopsOut &out)
{
	out.cross_entries.clear ();
	out.loops.clear ();
	out.tri_to_loop.assign (in.tris.size (), -1);

	CrossEdgeMap edge_to_cross;
	CollectBoundedCrossEntries (in, out.cross_entries, edge_to_cross);

	const CrossRectLimits lim {in.hw, in.hh, std::max (in.hw * 2.5f, in.hw + 12.0f),
	                           std::max (in.hh * 2.5f, in.hh + 12.0f)};
	std::vector<uint8_t>  visited (out.cross_entries.size (), 0u);
	for (size_t ci = 0u; ci < out.cross_entries.size (); ci++)
	{
		if (visited[ci])
			continue;
		visited[ci] = 1u;
		std::vector<size_t> loop_tris;
		const bool touches_card = TraceBoundedCrossLoop (out.cross_entries, edge_to_cross, lim, ci, visited, loop_tris);
		if (touches_card && loop_tris.size () >= 3u)
		{
			const int32_t lid = static_cast<int32_t> (out.loops.size ());
			for (size_t ti : loop_tris)
				out.tri_to_loop[ti] = lid;
			out.loops.push_back (std::move (loop_tris));
		}
	}
}

struct BoundedIslandPartCtx
{
	const WeldedCutField                 &wf;
	const std::vector<BoundedCrossEntry> &cross_entries;
	const std::vector<int32_t>           &tri_to_loop;
	size_t                                num_loops = 0u;
	Vec3                                  body_ref_centroid {};
	bool                                  is_root_body = false;
	bool                                  use_untouched_anchor = false;
	float                                 untouched_area = 0.0f;
	Vec3                                  untouched_anchor {};
};

struct IslandGraphState
{
	std::vector<uint8_t> loop_active;
	std::vector<int32_t> uncut_node;
	std::vector<int32_t> plus_node;
	std::vector<int32_t> minus_node;
	std::vector<int32_t> vert_owner;
	BoundedDisjointSet   dsu;
};

void LinkGraphVert (BoundedDisjointSet &dsu, std::vector<int32_t> &vert_owner, uint32_t w, uint32_t node)
{
	if (vert_owner[w] >= 0)
		dsu.Union (static_cast<uint32_t> (vert_owner[w]), node);
	else
		vert_owner[w] = static_cast<int32_t> (node);
}

void LinkGraphSeam (BoundedDisjointSet &dsu, std::unordered_map<uint64_t, uint32_t> &map, uint64_t ek, uint32_t node)
{
	const auto pr = map.emplace (ek, node);
	if (!pr.second)
		dsu.Union (pr.first->second, node);
}

void PopulateIslandGraphEdges (const std::vector<BoundedSurfTriRef> &tris, const std::vector<size_t> &isl_tris,
                               const BoundedIslandPartCtx &ctx, IslandGraphState &st)
{
	std::unordered_map<uint64_t, uint32_t> seam_plus_owner;
	std::unordered_map<uint64_t, uint32_t> seam_minus_owner;
	for (size_t ti : isl_tris)
	{
		const uint32_t *w = tris[ti].w;
		if (st.uncut_node[ti] >= 0)
		{
			const uint32_t u = static_cast<uint32_t> (st.uncut_node[ti]);
			for (int k = 0; k < 3; k++)
				LinkGraphVert (st.dsu, st.vert_owner, w[k], u);
			continue;
		}
		const uint32_t np = static_cast<uint32_t> (st.plus_node[ti]);
		const uint32_t nm = static_cast<uint32_t> (st.minus_node[ti]);
		for (int k = 0; k < 3; k++)
			LinkGraphVert (st.dsu, st.vert_owner, w[k], (ctx.wf.canon_s[w[k]] > 0.0f) ? np : nm);
		for (const BoundedCrossEntry &ce : ctx.cross_entries)
		{
			if (ce.flat_tri == ti)
			{
				LinkGraphSeam (st.dsu, seam_plus_owner, ce.edge_key[0], np);
				LinkGraphSeam (st.dsu, seam_plus_owner, ce.edge_key[1], np);
				LinkGraphSeam (st.dsu, seam_minus_owner, ce.edge_key[0], nm);
				LinkGraphSeam (st.dsu, seam_minus_owner, ce.edge_key[1], nm);
				break;
			}
		}
	}
}

bool RunIslandSideGraphPass (const std::vector<BoundedSurfTriRef> &tris, const std::vector<size_t> &isl_tris,
                             const BoundedIslandPartCtx &ctx, IslandGraphState &st)
{
	uint32_t node_count = 0u;
	for (size_t ti : isl_tris)
	{
		const int32_t lid = ctx.tri_to_loop[ti];
		if (lid >= 0 && st.loop_active[static_cast<size_t> (lid)])
		{
			st.plus_node[ti] = static_cast<int32_t> (node_count++);
			st.minus_node[ti] = static_cast<int32_t> (node_count++);
			st.uncut_node[ti] = -1;
		}
		else
		{
			st.uncut_node[ti] = static_cast<int32_t> (node_count++);
			st.plus_node[ti] = st.minus_node[ti] = -1;
		}
	}
	st.dsu.Reset (node_count);
	std::fill (st.vert_owner.begin (), st.vert_owner.end (), -1);
	PopulateIslandGraphEdges (tris, isl_tris, ctx, st);

	bool deactivated = false;
	for (size_t ti : isl_tris)
	{
		if (st.plus_node[ti] >= 0 && st.dsu.Find (static_cast<uint32_t> (st.plus_node[ti])) ==
		                                 st.dsu.Find (static_cast<uint32_t> (st.minus_node[ti])))
		{
			st.loop_active[static_cast<size_t> (ctx.tri_to_loop[ti])] = 0u;
			deactivated = true;
		}
	}
	return !deactivated;
}

bool CollectIslandCompMasks (const std::vector<size_t> &isl_tris, IslandGraphState &st,
                             std::unordered_map<uint32_t, uint8_t> &comp_mask)
{
	bool any_split = false;
	for (size_t ti : isl_tris)
	{
		if (st.plus_node[ti] >= 0)
		{
			any_split = true;
			comp_mask[st.dsu.Find (static_cast<uint32_t> (st.plus_node[ti]))] |= 1u;
			comp_mask[st.dsu.Find (static_cast<uint32_t> (st.minus_node[ti]))] |= 2u;
		}
	}
	if (!any_split)
		return false;
	for (const auto &kv : comp_mask)
	{
		if ((kv.second & 3u) == 3u)
			return false;
	}
	return true;
}

struct SideAreaAccum
{
	float area_plus = 0.0f;
	float area_minus = 0.0f;
	Vec3  sum_plus {};
	Vec3  sum_minus {};
};

void AccumulateIslandSideAreas (const std::vector<BoundedSurfTriRef> &tris, const std::vector<size_t> &isl_tris,
                                const BoundedIslandPartCtx &ctx, IslandGraphState &st,
                                const std::unordered_map<uint32_t, uint8_t> &comp_mask, SideAreaAccum &acc)
{
	for (size_t ti : isl_tris)
	{
		const uint32_t *w = tris[ti].w;
		const Vec3     &a = ctx.wf.canon_ref_pos[w[0]];
		const Vec3     &b = ctx.wf.canon_ref_pos[w[1]];
		const Vec3     &c = ctx.wf.canon_ref_pos[w[2]];
		const float     area = 0.5f * Len3 (Cross3 (Sub3 (b, a), Sub3 (c, a)));
		const Vec3      ctr = Scale3 (Add3 (Add3 (a, b), c), 1.0f / 3.0f);
		if (st.plus_node[ti] >= 0)
		{
			acc.area_plus += area * 0.5f;
			acc.area_minus += area * 0.5f;
			acc.sum_plus = Add3 (acc.sum_plus, Scale3 (ctr, area * 0.5f));
			acc.sum_minus = Add3 (acc.sum_minus, Scale3 (ctr, area * 0.5f));
			continue;
		}
		const auto    it = comp_mask.find (st.dsu.Find (static_cast<uint32_t> (st.uncut_node[ti])));
		const uint8_t mask = (it != comp_mask.end ()) ? it->second : 0u;
		if (mask == 1u)
		{
			acc.area_plus += area;
			acc.sum_plus = Add3 (acc.sum_plus, Scale3 (ctr, area));
		}
		else if (mask == 2u)
		{
			acc.area_minus += area;
			acc.sum_minus = Add3 (acc.sum_minus, Scale3 (ctr, area));
		}
	}
}

void ApplyIslandPartitionTags (std::vector<BoundedSurfTriRef> &tris, const std::vector<size_t> &isl_tris,
                               const BoundedIslandPartCtx &ctx, IslandGraphState &st,
                               const std::unordered_map<uint32_t, uint8_t> &comp_mask, const SideAreaAccum &acc,
                               bool &out_plus_det)
{
	const float min_area = std::min (acc.area_plus, acc.area_minus);
	const float max_area = std::max (acc.area_plus, acc.area_minus);
	const bool  is_secondary_island = ctx.use_untouched_anchor && (ctx.untouched_area > max_area);
	const Vec3  cent_plus = Scale3 (acc.sum_plus, 1.0f / acc.area_plus);
	const Vec3  cent_minus = Scale3 (acc.sum_minus, 1.0f / acc.area_minus);
	const Vec3 &anchor = (ctx.is_root_body && is_secondary_island) ? ctx.untouched_anchor : ctx.body_ref_centroid;
	const float dist_plus = Len3 (Sub3 (cent_plus, anchor));
	const float dist_minus = Len3 (Sub3 (cent_minus, anchor));
	// Keep primary body anchored when secondary islands dominate untouched area; near-50/50 cuts use centroid.
	const bool  prefer_smaller = ctx.is_root_body && !is_secondary_island && max_area >= 1.35f * min_area;
	const bool  dist_decides = std::fabs (dist_plus - dist_minus) > 1.0f;
	const bool  plus_det =
	    prefer_smaller ? (acc.area_plus < acc.area_minus)
	                   : (dist_decides ? (dist_plus > dist_minus) : (acc.area_plus <= acc.area_minus));
	out_plus_det = plus_det;

	for (size_t ti : isl_tris)
	{
		if (st.plus_node[ti] >= 0)
			tris[ti].tag = plus_det ? BTRI_SPLIT_PLUS_DET : BTRI_SPLIT_MINUS_DET;
		else
		{
			const auto    it = comp_mask.find (st.dsu.Find (static_cast<uint32_t> (st.uncut_node[ti])));
			const uint8_t mask = (it != comp_mask.end ()) ? it->second : 0u;
			const bool    is_det = plus_det ? (mask == 1u) : (mask == 2u);
			tris[ti].tag = is_det ? BTRI_DETACHED : BTRI_KEPT;
		}
	}
}

void PartitionBoundedIsland (std::vector<BoundedSurfTriRef> &tris, const std::vector<size_t> &isl_tris,
                             const BoundedIslandPartCtx &ctx, bool &out_any_severed, bool &out_plus_det)
{
	out_any_severed = false;
	out_plus_det = true;
	IslandGraphState st {
	    std::vector<uint8_t> (ctx.num_loops, 1u),
	    std::vector<int32_t> (tris.size (), -1),
	    std::vector<int32_t> (tris.size (), -1),
	    std::vector<int32_t> (tris.size (), -1),
	    std::vector<int32_t> (ctx.wf.canon_ref_pos.size (), -1),
	    {},
	};

	bool graph_ok = false;
	for (int pass = 0; pass < 2 && !graph_ok; pass++)
		graph_ok = RunIslandSideGraphPass (tris, isl_tris, ctx, st);
	if (!graph_ok)
		return;

	std::unordered_map<uint32_t, uint8_t> comp_mask;
	if (!CollectIslandCompMasks (isl_tris, st, comp_mask))
		return;

	SideAreaAccum acc {};
	AccumulateIslandSideAreas (tris, isl_tris, ctx, st, comp_mask, acc);
	if (acc.area_plus <= 1e-5f || acc.area_minus <= 1e-5f)
		return;

	ApplyIslandPartitionTags (tris, isl_tris, ctx, st, comp_mask, acc, out_plus_det);
	out_any_severed = true;
}

struct BoundedCutPlanOut
{
	WeldedCutField &wf;
	BoundedCutPlan &plan;
	Vec3            cut_center_bind {};
	Vec3            cut_n_bind {};
};

void WeldBoundedSurfByRef (const qr_cut_surface_t &ss, WeldedCutField &out_wf, WeldGridMap &grid,
                           std::vector<uint32_t> &v2w)
{
	v2w.resize (ss.num_verts, 0u);
	for (uint32_t v = 0u; v < ss.num_verts; v++)
	{
		const Vec3     rp {ss.verts[v].ref_pos[0], ss.verts[v].ref_pos[1], ss.verts[v].ref_pos[2]};
		const Vec3     bp {ss.verts[v].skin.bind_pos[0], ss.verts[v].skin.bind_pos[1], ss.verts[v].skin.bind_pos[2]};
		const uint32_t w = WeldPosInGrid (rp, 0.05f, out_wf.canon_ref_pos, grid);
		v2w[v] = w;
		if (w >= out_wf.canon_pos.size ())
		{
			out_wf.canon_pos.resize (w + 1u, bp);
			out_wf.canon_skin.resize (w + 1u, ss.verts[v].skin);
		}
	}
}

bool InitBoundedRefField (const qr_cut_piece_t &src, const qr_cut_plane_def_t &plane, WeldedCutField &out_wf,
                          BoundedCutPlan &out_plan, std::vector<float> &ref_u, std::vector<float> &ref_v)
{
	WeldGridMap grid;
	out_wf.surf_v2w.resize (src.num_surfaces);
	for (uint32_t s = 0u; s < src.num_surfaces; s++)
		WeldBoundedSurfByRef (src.surfaces[s], out_wf, grid, out_wf.surf_v2w[s]);
	if (src.meat_cap.verts && src.meat_cap.num_verts > 0u)
		WeldBoundedSurfByRef (src.meat_cap, out_wf, grid, out_wf.cap_v2w);

	const size_t nw = out_wf.canon_ref_pos.size ();
	if (nw < 3u)
		return false;

	const Vec3 ppos {plane.pos[0], plane.pos[1], plane.pos[2]};
	float      u_arr[3] {}, v_arr[3] {}, n_arr[3] {};
	QR_DismemberPresets_ComputeCutBasis (&plane, u_arr, v_arr, n_arr);
	const Vec3 pn {n_arr[0], n_arr[1], n_arr[2]};
	const Vec3 au {u_arr[0], u_arr[1], u_arr[2]};
	const Vec3 av {v_arr[0], v_arr[1], v_arr[2]};

	out_plan.plane_n = pn;
	out_plan.dominant_outward_n = pn;
	out_wf.canon_s.resize (nw);
	ref_u.resize (nw);
	ref_v.resize (nw);
	for (size_t w = 0u; w < nw; w++)
	{
		const Vec3 rel = Sub3 (out_wf.canon_ref_pos[w], ppos);
		float      d = Dot3 (rel, pn);
		if (std::fabs (d) < 1e-4f)
			d = (d >= 0.0f) ? 1e-4f : -1e-4f;
		out_wf.canon_s[w] = d;
		ref_u[w] = Dot3 (rel, au);
		ref_v[w] = Dot3 (rel, av);
	}
	return true;
}

bool CollectBoundedTrisAndIslands (const qr_cut_piece_t &src, const WeldedCutField &wf,
                                   std::vector<BoundedSurfTriRef> &tris,
                                   std::vector<std::vector<size_t>> &island_tris)
{
	BoundedDisjointSet vert_islands;
	vert_islands.Reset (wf.canon_ref_pos.size ());
	for (uint32_t s = 0u; s < src.num_surfaces; s++)
	{
		const qr_cut_surface_t &ss = src.surfaces[s];
		for (uint32_t i = 0u; i + 2u < ss.num_indices; i += 3u)
		{
			if (ss.indices[i] >= ss.num_verts || ss.indices[i + 1u] >= ss.num_verts ||
			    ss.indices[i + 2u] >= ss.num_verts)
				continue;
			BoundedSurfTriRef tr;
			tr.surf_idx = s;
			tr.idx0 = i;
			tr.w[0] = wf.surf_v2w[s][ss.indices[i]];
			tr.w[1] = wf.surf_v2w[s][ss.indices[i + 1u]];
			tr.w[2] = wf.surf_v2w[s][ss.indices[i + 2u]];
			vert_islands.Union (tr.w[0], tr.w[1]);
			vert_islands.Union (tr.w[1], tr.w[2]);
			tris.push_back (tr);
		}
	}
	if (tris.empty ())
		return false;

	std::unordered_map<uint32_t, int32_t> root_to_isl;
	for (size_t ti = 0u; ti < tris.size (); ti++)
	{
		const uint32_t r = vert_islands.Find (tris[ti].w[0]);
		const auto     it = root_to_isl.find (r);
		size_t         isl_id = 0u;
		if (it == root_to_isl.end ())
		{
			isl_id = island_tris.size ();
			island_tris.emplace_back ();
			root_to_isl.emplace (r, static_cast<int32_t> (isl_id));
		}
		else
			isl_id = static_cast<size_t> (it->second);
		tris[ti].island_id = static_cast<int32_t> (isl_id);
		island_tris[isl_id].push_back (ti);
	}
	return true;
}

Vec3 ComputeUntouchedAnchor (const WeldedCutField &wf, const std::vector<BoundedSurfTriRef> &tris,
                             const std::vector<std::vector<size_t>> &island_tris,
                             const std::vector<uint8_t> &island_has_loop, const Vec3 &body_ref_centroid,
                             bool &out_use_anchor, float &out_untouched_area)
{
	float total_src_area = 0.0f;
	float untouched_area = 0.0f;
	Vec3  untouched_weighted {};
	for (size_t isl = 0u; isl < island_tris.size (); isl++)
	{
		for (size_t ti : island_tris[isl])
		{
			const Vec3 &a = wf.canon_ref_pos[tris[ti].w[0]];
			const Vec3 &b = wf.canon_ref_pos[tris[ti].w[1]];
			const Vec3 &c = wf.canon_ref_pos[tris[ti].w[2]];
			const float area = 0.5f * Len3 (Cross3 (Sub3 (b, a), Sub3 (c, a)));
			total_src_area += area;
			if (!island_has_loop[isl])
			{
				const Vec3 ctr = Scale3 (Add3 (Add3 (a, b), c), 1.0f / 3.0f);
				untouched_area += area;
				untouched_weighted = Add3 (untouched_weighted, Scale3 (ctr, area));
			}
		}
	}
	out_untouched_area = untouched_area;
	out_use_anchor = (total_src_area > 1e-5f) && (untouched_area > 0.25f * total_src_area);
	return (untouched_area > 1e-5f) ? Scale3 (untouched_weighted, 1.0f / untouched_area) : body_ref_centroid;
}

struct SideVertSets
{
	std::vector<uint8_t> vert_side;
	std::vector<Vec3>    det_ref_pts;
	std::vector<Vec3>    kept_ref_pts;
	Vec3                 bind_sum {};
	size_t               det_v_cnt = 0u;
};

void CollectSplitEdgeCrossVerts (const BoundedSurfTriRef &tr, const std::vector<float> &canon_s,
                                 const std::vector<Vec3> &canon_ref_pos, bool plus_det, SideVertSets &sv)
{
	bool v_det[3] {};
	for (int k = 0; k < 3; k++)
	{
		v_det[k] = plus_det ? (canon_s[tr.w[k]] > 0.0f) : (canon_s[tr.w[k]] < 0.0f);
		sv.vert_side[tr.w[k]] |= (v_det[k] ? 2u : 1u);
	}
	for (int e = 0; e < 3; e++)
	{
		const int e2 = (e + 1) % 3;
		if (v_det[e] == v_det[e2])
			continue;
		const uint32_t wa = tr.w[e], wb = tr.w[e2];
		const float    da = canon_s[wa], db = canon_s[wb];
		const float    denom = da - db;
		const float    t = (std::fabs (denom) > 1e-6f) ? std::clamp (da / denom, 0.0f, 1.0f) : 0.5f;
		const Vec3     p_cross = Add3 (canon_ref_pos[wa], Scale3 (Sub3 (canon_ref_pos[wb], canon_ref_pos[wa]), t));
		const uint32_t w_det = v_det[e] ? wa : wb;
		const uint32_t w_kept = v_det[e] ? wb : wa;
		sv.det_ref_pts.push_back (
		    Add3 (canon_ref_pos[w_det], Scale3 (Sub3 (p_cross, canon_ref_pos[w_det]), 0.9f)));
		sv.kept_ref_pts.push_back (
		    Add3 (canon_ref_pos[w_kept], Scale3 (Sub3 (p_cross, canon_ref_pos[w_kept]), 0.9f)));
	}
}

bool SeedSideVertSets (const WeldedCutField &wf, const std::vector<BoundedSurfTriRef> &tris,
                       const std::vector<uint8_t> &island_untouched, SideVertSets &sv)
{
	const size_t nw = wf.canon_ref_pos.size ();
	sv.vert_side.assign (nw, 0u);
	bool any_det = false, any_kept = false;
	for (const BoundedSurfTriRef &tr : tris)
	{
		if (island_untouched[static_cast<size_t> (tr.island_id)] != 0u)
			continue;
		if (tr.tag == BTRI_KEPT || tr.tag == BTRI_DETACHED)
		{
			const uint8_t bit = (tr.tag == BTRI_DETACHED) ? 2u : 1u;
			if (tr.tag == BTRI_DETACHED)
				any_det = true;
			else
				any_kept = true;
			for (int k = 0; k < 3; k++)
				sv.vert_side[tr.w[k]] |= bit;
		}
		else
		{
			any_det = true;
			any_kept = true;
			CollectSplitEdgeCrossVerts (tr, wf.canon_s, wf.canon_ref_pos, tr.tag == BTRI_SPLIT_PLUS_DET, sv);
		}
	}
	if (!any_det || !any_kept)
		return false;

	for (size_t w = 0u; w < nw; w++)
	{
		if ((sv.vert_side[w] & 2u) != 0u)
		{
			sv.det_ref_pts.push_back (wf.canon_ref_pos[w]);
			sv.bind_sum = Add3 (sv.bind_sum, wf.canon_pos[w]);
			sv.det_v_cnt++;
		}
		if ((sv.vert_side[w] & 1u) != 0u)
			sv.kept_ref_pts.push_back (wf.canon_ref_pos[w]);
	}
	return true;
}

struct RefPointSpatialGrid
{
	static constexpr float kDefaultCellSize = 2.0f;
	static constexpr int   kCoordClamp = 524280;

	const std::vector<Vec3>                          *pts = nullptr;
	float                                             cell_size = kDefaultCellSize;
	float                                             inv_cell_size = 1.0f / kDefaultCellSize;
	std::unordered_map<uint64_t, std::vector<uint32_t>> cells;
	std::vector<uint32_t>                             overflow;
	int                                               min_cx = 0, max_cx = 0;
	int                                               min_cy = 0, max_cy = 0;
	int                                               min_cz = 0, max_cz = 0;
	bool                                              has_grid_pts = false;

	bool ToCell (const Vec3 &p, int &out_cx, int &out_cy, int &out_cz) const
	{
		const float sx = std::floor (p.x * inv_cell_size);
		const float sy = std::floor (p.y * inv_cell_size);
		const float sz = std::floor (p.z * inv_cell_size);
		if (!std::isfinite (sx) || !std::isfinite (sy) || !std::isfinite (sz) ||
		    std::fabs (sx) > static_cast<float> (kCoordClamp) ||
		    std::fabs (sy) > static_cast<float> (kCoordClamp) ||
		    std::fabs (sz) > static_cast<float> (kCoordClamp))
		{
			return false;
		}
		out_cx = static_cast<int> (sx);
		out_cy = static_cast<int> (sy);
		out_cz = static_cast<int> (sz);
		return true;
	}

	void Insert (uint32_t idx)
	{
		const Vec3 &p = (*pts)[idx];
		int         cx = 0, cy = 0, cz = 0;
		if (!ToCell (p, cx, cy, cz))
		{
			overflow.push_back (idx);
			return;
		}
		if (!has_grid_pts)
		{
			min_cx = max_cx = cx;
			min_cy = max_cy = cy;
			min_cz = max_cz = cz;
			has_grid_pts = true;
		}
		else
		{
			min_cx = std::min (min_cx, cx);
			max_cx = std::max (max_cx, cx);
			min_cy = std::min (min_cy, cy);
			max_cy = std::max (max_cy, cy);
			min_cz = std::min (min_cz, cz);
			max_cz = std::max (max_cz, cz);
		}
		cells[PackWeldCellKey (cx, cy, cz)].push_back (idx);
	}

	void Build (const std::vector<Vec3> &source_pts, float cell_sz = kDefaultCellSize)
	{
		pts = &source_pts;
		cell_size = std::max (cell_sz, 0.25f);
		inv_cell_size = 1.0f / cell_size;
		cells.clear ();
		overflow.clear ();
		has_grid_pts = false;
		for (uint32_t i = 0u; i < static_cast<uint32_t> (source_pts.size ()); i++)
			Insert (i);
	}

	void ScanCell (int cx, int cy, int cz, const Vec3 &p, float &io_best_d2) const
	{
		const auto it = cells.find (PackWeldCellKey (cx, cy, cz));
		if (it == cells.end ())
			return;
		const std::vector<Vec3> &arr = *pts;
		for (uint32_t idx : it->second)
			io_best_d2 = std::min (io_best_d2, LenSq3 (Sub3 (p, arr[idx])));
	}

	void ScanRing (int cx, int cy, int cz, int ring, const Vec3 &p, float &io_best_d2) const
	{
		const int x0 = std::max (cx - ring, min_cx);
		const int x1 = std::min (cx + ring, max_cx);
		const int y0 = std::max (cy - ring, min_cy);
		const int y1 = std::min (cy + ring, max_cy);
		const int z0 = std::max (cz - ring, min_cz);
		const int z1 = std::min (cz + ring, max_cz);
		for (int ix = x0; ix <= x1; ix++)
		{
			const bool bx = (ix == cx - ring || ix == cx + ring);
			for (int iy = y0; iy <= y1; iy++)
			{
				const bool bxy = bx || (iy == cy - ring || iy == cy + ring);
				for (int iz = z0; iz <= z1; iz++)
				{
					if (bxy || iz == cz - ring || iz == cz + ring)
						ScanCell (ix, iy, iz, p, io_best_d2);
				}
			}
		}
	}

	float ScanAllPointsMinDistSq (const Vec3 &p, float best_d2) const
	{
		const std::vector<Vec3> &arr = *pts;
		for (const Vec3 &q : arr)
			best_d2 = std::min (best_d2, LenSq3 (Sub3 (p, q)));
		return best_d2;
	}

	int ComputeMaxRing (float cap_d2) const
	{
		const float ring_f = std::isfinite (cap_d2)
		                         ? std::ceil (std::sqrt (std::max (cap_d2, 0.0f)) * inv_cell_size)
		                         : 4.0f;
		return (std::isfinite (ring_f) && ring_f < 3.0f)
		           ? (static_cast<int> (std::max (ring_f, 0.0f)) + 1)
		           : 4;
	}

	float ComputeRingMinOutDistSq (const Vec3 &p, int cx, int cy, int cz, int ring) const
	{
		const float min_ax = std::min (p.x - static_cast<float> (cx - ring) * cell_size,
		                               static_cast<float> (cx + ring + 1) * cell_size - p.x);
		const float min_ay = std::min (p.y - static_cast<float> (cy - ring) * cell_size,
		                               static_cast<float> (cy + ring + 1) * cell_size - p.y);
		const float min_az = std::min (p.z - static_cast<float> (cz - ring) * cell_size,
		                               static_cast<float> (cz + ring + 1) * cell_size - p.z);
		const float min_out = std::max (0.0f, std::min ({min_ax, min_ay, min_az})) * 0.9999f;
		return min_out * min_out;
	}

	float ScanGridRings (const Vec3 &p, float cap_d2, float best_d2) const
	{
		int cx = 0, cy = 0, cz = 0;
		if (!has_grid_pts || !ToCell (p, cx, cy, cz))
			return ScanAllPointsMinDistSq (p, best_d2);

		const int max_ring = ComputeMaxRing (cap_d2);
		for (int ring = 0; ring <= max_ring; ring++)
		{
			ScanRing (cx, cy, cz, ring, p, best_d2);
			const float min_out_d2 = ComputeRingMinOutDistSq (p, cx, cy, cz, ring);
			if (best_d2 <= min_out_d2 || min_out_d2 >= cap_d2)
				return best_d2;
		}
		return (cap_d2 > 1e20f) ? ScanAllPointsMinDistSq (p, best_d2) : best_d2;
	}

	float QueryMinDistSq (const Vec3 &p, float cap_d2) const
	{
		if (!pts || pts->empty ())
			return 1e30f;
		const std::vector<Vec3> &arr = *pts;
		if (arr.size () <= 16u)
			return ScanAllPointsMinDistSq (p, 1e30f);

		float best_d2 = 1e30f;
		for (uint32_t idx : overflow)
			best_d2 = std::min (best_d2, LenSq3 (Sub3 (p, arr[idx])));

		return ScanGridRings (p, cap_d2, best_d2);
	}
};

struct IslandAttachInfo
{
	size_t                island_idx = 0u;
	std::vector<uint32_t> unique_verts;
	Vec3                  bmin {1e30f, 1e30f, 1e30f};
	Vec3                  bmax {-1e30f, -1e30f, -1e30f};
	float                 kept_d2 = -1.0f;
	bool                  attached = false;
};

void CollectIslandAttachInfos (const WeldedCutField &wf, const std::vector<BoundedSurfTriRef> &tris,
                               const std::vector<std::vector<size_t>> &island_tris,
                               const std::vector<uint8_t> &island_untouched,
                               std::vector<IslandAttachInfo> &out_infos)
{
	std::vector<uint32_t> seen (wf.canon_ref_pos.size (), 0u);
	uint32_t              stamp = 1u;
	out_infos.clear ();
	for (size_t isl = 0u; isl < island_tris.size (); isl++)
	{
		if (island_untouched[isl] == 0u)
			continue;
		IslandAttachInfo info;
		info.island_idx = isl;
		for (size_t ti : island_tris[isl])
		{
			for (int k = 0; k < 3; k++)
			{
				const uint32_t w = tris[ti].w[k];
				if (seen[w] == stamp)
					continue;
				seen[w] = stamp;
				const Vec3 &p = wf.canon_ref_pos[w];
				info.unique_verts.push_back (w);
				info.bmin.x = std::min (info.bmin.x, p.x);
				info.bmin.y = std::min (info.bmin.y, p.y);
				info.bmin.z = std::min (info.bmin.z, p.z);
				info.bmax.x = std::max (info.bmax.x, p.x);
				info.bmax.y = std::max (info.bmax.y, p.y);
				info.bmax.z = std::max (info.bmax.z, p.z);
			}
		}
		stamp++;
		if (!info.unique_verts.empty ())
			out_infos.push_back (std::move (info));
	}
}

float ComputeIslandMinDistSqInGrid (const WeldedCutField &wf, const std::vector<uint32_t> &verts,
                                    const RefPointSpatialGrid &grid, float cap_d2)
{
	float best_d2 = 1e30f;
	for (uint32_t w : verts)
	{
		const float query_cap = std::min (cap_d2, best_d2);
		best_d2 = std::min (best_d2, grid.QueryMinDistSq (wf.canon_ref_pos[w], query_cap));
	}
	return best_d2;
}

bool IslandBoxOverlapsExpanded (const IslandAttachInfo &info, const Vec3 &bmin, const Vec3 &bmax, float pad)
{
	return info.bmax.x + pad >= bmin.x && info.bmin.x - pad <= bmax.x &&
	       info.bmax.y + pad >= bmin.y && info.bmin.y - pad <= bmax.y &&
	       info.bmax.z + pad >= bmin.z && info.bmin.z - pad <= bmax.z;
}

struct FloatingIslandAttachResult
{
	Vec3 added_min {1e30f, 1e30f, 1e30f};
	Vec3 added_max {-1e30f, -1e30f, -1e30f};
	bool added_any = false;
};

struct FloatingIslandAttachCtx
{
	const WeldedCutField           &wf;
	std::vector<BoundedSurfTriRef> &tris;
	SideVertSets                   &sv;
	RefPointSpatialGrid            &det_grid;
};

void AttachSingleFloatingIsland (FloatingIslandAttachCtx &ctx, const std::vector<size_t> &isl_tris,
                                 FloatingIslandAttachResult &out_result)
{
	out_result = {};
	for (size_t ti : isl_tris)
	{
		ctx.tris[ti].tag = BTRI_DETACHED;
		for (int k = 0; k < 3; k++)
		{
			const uint32_t w = ctx.tris[ti].w[k];
			if ((ctx.sv.vert_side[w] & 2u) != 0u)
				continue;
			ctx.sv.vert_side[w] = 2u;
			const uint32_t pt_idx = static_cast<uint32_t> (ctx.sv.det_ref_pts.size ());
			const Vec3    &p = ctx.wf.canon_ref_pos[w];
			ctx.sv.det_ref_pts.push_back (p);
			ctx.det_grid.Insert (pt_idx);
			ctx.sv.bind_sum = Add3 (ctx.sv.bind_sum, ctx.wf.canon_pos[w]);
			ctx.sv.det_v_cnt++;
			out_result.added_min.x = std::min (out_result.added_min.x, p.x);
			out_result.added_min.y = std::min (out_result.added_min.y, p.y);
			out_result.added_min.z = std::min (out_result.added_min.z, p.z);
			out_result.added_max.x = std::max (out_result.added_max.x, p.x);
			out_result.added_max.y = std::max (out_result.added_max.y, p.y);
			out_result.added_max.z = std::max (out_result.added_max.z, p.z);
			out_result.added_any = true;
		}
	}
}

void AttachFloatingDetachedIslands (const WeldedCutField &wf, std::vector<BoundedSurfTriRef> &tris,
                                    const std::vector<std::vector<size_t>> &island_tris,
                                    std::vector<uint8_t> &island_untouched, SideVertSets &sv)
{
	constexpr float kMaxFloatingAttachDist = 6.0f;
	constexpr float kMaxFloatingAttachDistSq = 36.0f;

	std::vector<IslandAttachInfo> infos;
	CollectIslandAttachInfos (wf, tris, island_tris, island_untouched, infos);
	if (infos.empty ())
		return;

	RefPointSpatialGrid det_grid;
	RefPointSpatialGrid kept_grid;
	det_grid.Build (sv.det_ref_pts);
	kept_grid.Build (sv.kept_ref_pts);
	FloatingIslandAttachCtx attach_ctx {wf, tris, sv, det_grid};

	std::vector<size_t> pending;
	pending.reserve (infos.size ());
	std::vector<uint8_t> in_pending (infos.size (), 1u);
	for (size_t i = 0u; i < infos.size (); i++)
		pending.push_back (i);

	size_t cursor = 0u;
	while (cursor < pending.size ())
	{
		const size_t      ii = pending[cursor++];
		in_pending[ii] = 0u;
		IslandAttachInfo &info = infos[ii];
		if (info.attached)
			continue;
		const float min_det_d2 =
		    ComputeIslandMinDistSqInGrid (wf, info.unique_verts, det_grid, kMaxFloatingAttachDistSq);
		if (min_det_d2 > kMaxFloatingAttachDistSq)
			continue;
		if (info.kept_d2 < 0.0f)
			info.kept_d2 = ComputeIslandMinDistSqInGrid (wf, info.unique_verts, kept_grid, kMaxFloatingAttachDistSq);
		if (min_det_d2 >= info.kept_d2)
			continue;

		info.attached = true;
		island_untouched[info.island_idx] = 0u;
		FloatingIslandAttachResult attach_res;
		AttachSingleFloatingIsland (attach_ctx, island_tris[info.island_idx], attach_res);
		if (!attach_res.added_any)
			continue;
		for (size_t j = 0u; j < infos.size (); j++)
		{
			if (!infos[j].attached && !in_pending[j] &&
			    IslandBoxOverlapsExpanded (infos[j], attach_res.added_min, attach_res.added_max,
			                               kMaxFloatingAttachDist))
			{
				in_pending[j] = 1u;
				pending.push_back (j);
			}
		}
	}
}

void CollectRemainingKeptVerts (const WeldedCutField &wf, const std::vector<BoundedSurfTriRef> &tris,
                                const std::vector<std::vector<size_t>> &island_tris,
                                const std::vector<uint8_t> &island_untouched, SideVertSets &sv)
{
	for (size_t isl = 0u; isl < island_tris.size (); isl++)
	{
		if (island_untouched[isl] == 0u)
			continue;
		for (size_t ti : island_tris[isl])
		{
			for (int k = 0; k < 3; k++)
			{
				const uint32_t w = tris[ti].w[k];
				if ((sv.vert_side[w] & 1u) == 0u)
				{
					sv.vert_side[w] |= 1u;
					sv.kept_ref_pts.push_back (wf.canon_ref_pos[w]);
				}
			}
		}
	}
}

void TagBoundedMeatCapTris (const qr_cut_surface_t &cap, const WeldedCutField &wf, const SideVertSets &sv,
                            std::vector<uint8_t> &out_cap_tags)
{
	if (!cap.verts || cap.num_indices < 3u)
		return;
	RefPointSpatialGrid det_grid;
	RefPointSpatialGrid kept_grid;
	det_grid.Build (sv.det_ref_pts);
	kept_grid.Build (sv.kept_ref_pts);

	const uint32_t ncap = cap.num_indices / 3u;
	out_cap_tags.assign (ncap, BTRI_KEPT);
	for (uint32_t ct = 0u; ct < ncap; ct++)
	{
		const uint32_t i0 = cap.indices[ct * 3u + 0u];
		const uint32_t i1 = cap.indices[ct * 3u + 1u];
		const uint32_t i2 = cap.indices[ct * 3u + 2u];
		if (i0 >= cap.num_verts || i1 >= cap.num_verts || i2 >= cap.num_verts)
			continue;
		const Vec3 ctr = Scale3 (Add3 (Add3 (wf.canon_ref_pos[wf.cap_v2w[i0]], wf.canon_ref_pos[wf.cap_v2w[i1]]),
		                               wf.canon_ref_pos[wf.cap_v2w[i2]]),
		                         1.0f / 3.0f);
		const float min_det_d2 = det_grid.QueryMinDistSq (ctr, 1e30f);
		const float min_kept_d2 = kept_grid.QueryMinDistSq (ctr, min_det_d2);
		if (min_det_d2 < min_kept_d2)
			out_cap_tags[ct] = BTRI_DETACHED;
	}
}

void InitIslandUntouchedFlags (const std::vector<BoundedSurfTriRef> &tris,
                                 const std::vector<std::vector<size_t>> &island_tris,
                                 std::vector<uint8_t> &out_untouched)
{
	out_untouched.assign (island_tris.size (), 1u);
	for (size_t isl = 0u; isl < island_tris.size (); isl++)
	{
		for (size_t ti : island_tris[isl])
		{
			if (tris[ti].tag != BTRI_KEPT)
			{
				out_untouched[isl] = 0u;
				break;
			}
		}
	}
}

void AssignBoundedSurfPlanTags (const qr_cut_piece_t &src, const std::vector<BoundedSurfTriRef> &tris,
                                BoundedCutPlan &out_plan)
{
	out_plan.surf_tri_tags.resize (src.num_surfaces);
	for (uint32_t s = 0u; s < src.num_surfaces; s++)
		out_plan.surf_tri_tags[s].assign (src.surfaces[s].num_indices / 3u, BTRI_KEPT);
	for (const BoundedSurfTriRef &tr : tris)
		out_plan.surf_tri_tags[tr.surf_idx][tr.idx0 / 3u] = tr.tag;
}

bool BuildBoundedCutPlan (const qr_rig_t *rig, const qr_cut_piece_t &src, const qr_cut_plane_def_t &plane,
                          const Vec3 &body_ref_centroid, bool is_root_body, BoundedCutPlanOut &out)
{
	out.wf = {};
	out.plan = {};
	std::vector<float> ref_u, ref_v;
	if (!InitBoundedRefField (src, plane, out.wf, out.plan, ref_u, ref_v))
		return false;

	std::vector<BoundedSurfTriRef>   tris;
	std::vector<std::vector<size_t>> island_tris;
	if (!CollectBoundedTrisAndIslands (src, out.wf, tris, island_tris))
		return false;

	const float          hw = std::max (2.0f, plane.half_size[0]);
	const float          hh = std::max (2.0f, plane.half_size[1]);
	BoundedCrossLoopsOut cl;
	CollectBoundedCrossLoops (BoundedCrossFieldIn {tris, out.wf.canon_s, ref_u, ref_v, hw, hh}, cl);
	if (cl.loops.empty ())
		return false;

	std::vector<uint8_t> island_has_loop (island_tris.size (), 0u);
	for (const auto &lp : cl.loops)
	{
		for (size_t ti : lp)
			island_has_loop[static_cast<size_t> (tris[ti].island_id)] = 1u;
	}

	bool       use_anchor = false;
	float      untouched_area = 0.0f;
	const Vec3 untouched_anchor = ComputeUntouchedAnchor (out.wf, tris, island_tris, island_has_loop, body_ref_centroid,
	                                                      use_anchor, untouched_area);
	const BoundedIslandPartCtx pctx {out.wf,        cl.cross_entries, cl.tri_to_loop,  cl.loops.size (), body_ref_centroid,
	                                 is_root_body,  use_anchor,       untouched_area,  untouched_anchor};
	for (size_t isl = 0u; isl < island_tris.size (); isl++)
	{
		if (!island_has_loop[isl])
			continue;
		bool any_sev = false, plus_det = true;
		PartitionBoundedIsland (tris, island_tris[isl], pctx, any_sev, plus_det);
		if (any_sev)
			out.plan.dominant_outward_n = plus_det ? out.plan.plane_n : Scale3 (out.plan.plane_n, -1.0f);
	}

	std::vector<uint8_t> island_untouched;
	InitIslandUntouchedFlags (tris, island_tris, island_untouched);
	SideVertSets sv {};
	if (!SeedSideVertSets (out.wf, tris, island_untouched, sv))
		return false;
	AttachFloatingDetachedIslands (out.wf, tris, island_tris, island_untouched, sv);
	CollectRemainingKeptVerts (out.wf, tris, island_tris, island_untouched, sv);

	AssignBoundedSurfPlanTags (src, tris, out.plan);
	TagBoundedMeatCapTris (src.meat_cap, out.wf, sv, out.plan.cap_tri_tags);

	const Vec3 ppos {plane.pos[0], plane.pos[1], plane.pos[2]};
	out.cut_center_bind = (sv.det_v_cnt > 0u) ? Scale3 (sv.bind_sum, 1.0f / static_cast<float> (sv.det_v_cnt)) : ppos;
	out.cut_n_bind = out.plan.dominant_outward_n;
	(void)rig;
	return true;
}

float ComputePieceRefCentroidZ (const qr_cut_piece_t &piece)
{
	double zsum = 0.0;
	size_t cnt = 0u;
	for (uint32_t s = 0u; s < piece.num_surfaces; s++)
	{
		const qr_cut_surface_t &ss = piece.surfaces[s];
		for (uint32_t v = 0u; v < ss.num_verts; v++)
		{
			zsum += ss.verts[v].ref_pos[2];
			cnt++;
		}
	}
	return (cnt > 0u) ? static_cast<float> (zsum / static_cast<double> (cnt)) : 0.0f;
}

void ComputePieceRefZBounds (const qr_cut_piece_t &piece, float &out_min_z, float &out_max_z)
{
	out_min_z = 1e30f;
	out_max_z = -1e30f;
	bool any = false;
	for (uint32_t s = 0u; s < piece.num_surfaces; s++)
	{
		const qr_cut_surface_t &ss = piece.surfaces[s];
		for (uint32_t v = 0u; v < ss.num_verts; v++)
		{
			out_min_z = std::min (out_min_z, ss.verts[v].ref_pos[2]);
			out_max_z = std::max (out_max_z, ss.verts[v].ref_pos[2]);
			any = true;
		}
	}
	if (!any)
	{
		out_min_z = 0.0f;
		out_max_z = 0.0f;
	}
}

Vec3 ComputePosedPieceCentroidWorld (const qr_cut_piece_t &piece, const float *skin_mats12, uint32_t num_bones)
{
	Vec3   sum {};
	size_t cnt = 0u;
	for (uint32_t s = 0u; s < piece.num_surfaces; s++)
	{
		const qr_cut_surface_t &ss = piece.surfaces[s];
		for (uint32_t v = 0u; v < ss.num_verts; v++)
		{
			const qr_vert_skin_t &sk = ss.verts[v].skin;
			if (!skin_mats12 || num_bones == 0u)
			{
				sum = Add3 (sum, {sk.bind_pos[0], sk.bind_pos[1], sk.bind_pos[2]});
				cnt++;
				continue;
			}
			float wp[3] {};
			for (int k = 0; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
			{
				if (sk.weight[k] <= 0.0f)
					continue;
				const uint32_t b = std::min<uint32_t> (sk.bone_idx[k], num_bones - 1u);
				float          tp[3] {};
				TransformPointMat12 (skin_mats12 + static_cast<size_t> (b) * 12u, sk.bind_pos, tp);
				wp[0] += tp[0] * sk.weight[k];
				wp[1] += tp[1] * sk.weight[k];
				wp[2] += tp[2] * sk.weight[k];
			}
			sum = Add3 (sum, {wp[0], wp[1], wp[2]});
			cnt++;
		}
	}
	return (cnt > 0u) ? Scale3 (sum, 1.0f / static_cast<float> (cnt)) : Vec3 {};
}

} // namespace

int QR_MeshCut_BuildInitialPiece (const qr_cut_mesh_in_t *in, qr_cut_piece_t *out_piece)
{
	if (!in || !out_piece || !in->surfaces || in->num_surfaces == 0u)
		return 0;
	if (in->rig ? !in->rig->vert_skins : !in->template_verts)
		return 0;

	*out_piece = {};
	out_piece->surfaces = static_cast<qr_cut_surface_t *> (std::calloc (in->num_surfaces, sizeof (qr_cut_surface_t)));
	if (!out_piece->surfaces)
		return 0;
	out_piece->num_surfaces = in->num_surfaces;
	out_piece->root_part = 0;
	out_piece->root_bone = (in->rig && in->rig->num_parts > 0u) ? in->rig->parts[0].bone_index : 0u;
	out_piece->part_mask =
	    (in->rig && in->rig->num_parts > 0u)
	        ? ((in->rig->num_parts >= 64u) ? ~0ull : ((1ull << in->rig->num_parts) - 1ull))
	        : 1ull;

	for (uint32_t s = 0u; s < in->num_surfaces; s++)
		CopyInitialCutSurface (*in, in->surfaces[s], out_piece->surfaces[s]);
	QR_MeshCut_FinalizePieceBounds (in->rig, nullptr, out_piece);
	return 1;
}

static bool IsSeveredPieceSplitValid (const qr_cut_piece_t &prox, const qr_cut_piece_t &dist)
{
	const uint32_t prox_tris = CountSurfaceTriangles (prox);
	const uint32_t dist_tris = CountSurfaceTriangles (dist);
	const uint32_t sum_tris = prox_tris + dist_tris;
	if (prox_tris == 0u || dist_tris == 0u)
		return false;
	if (sum_tris >= 80u && (dist_tris < 6u || prox_tris < 10u ||
	                        (dist_tris < 24u && dist_tris * 42u < sum_tris) || prox_tris * 10u < sum_tris))
		return false;
	return true;
}

int QR_MeshCut_SeverPieceByPart (const qr_rig_t *rig, const qr_cut_piece_t *src_piece, int target_part,
                                 const float meat_uv_box[4], qr_cut_piece_t *out_proximal,
                                 qr_cut_piece_t *out_distal)
{
	if (!rig || !src_piece || !out_proximal || !out_distal || target_part <= 0 ||
	    static_cast<uint32_t> (target_part) >= rig->num_parts)
		return 0;

	Vec3 plane_pos, plane_n;
	if (!ComputeCutPlaneInBind (rig, target_part, plane_pos, plane_n))
		return 0;

	const qr_phys_part_t &pt = rig->parts[target_part];
	const uint8_t         prox_bone =
	    (pt.parent_part >= 0 && static_cast<uint32_t> (pt.parent_part) < rig->num_parts)
	        ? rig->parts[pt.parent_part].bone_index
	        : rig->parts[0].bone_index;

	InitEmptyPieceLike (*src_piece, src_piece->part_mask & ~pt.subtree_part_mask, src_piece->root_part,
	                    src_piece->root_bone, *out_proximal);
	InitEmptyPieceLike (*src_piece, src_piece->part_mask & pt.subtree_part_mask, target_part, pt.bone_index,
	                    *out_distal);
	CopySurface (src_piece->meat_cap, out_proximal->meat_cap);

	const CutPlaneCfg cfg {rig, plane_pos, plane_n, pt.subtree_part_mask, prox_bone, pt.bone_index};
	WeldedCutField    wf;
	BuildWeldedCutField (cfg, *src_piece, wf);
	for (uint32_t s = 0u; s < src_piece->num_surfaces; s++)
		SliceSinglePieceSurface (cfg, src_piece->surfaces[s], wf.surf_v2w[s], wf, out_proximal->surfaces[s],
		                         out_distal->surfaces[s]);

	static const float kDefaultBox[4] = {0.14f, 0.25f, 0.36f, 0.75f};
	const float       *uv_box = meat_uv_box ? meat_uv_box : kDefaultBox;
	EmitMeatCapsFromCutField (wf, plane_n, uv_box, prox_bone, pt.bone_index, false, out_proximal->meat_cap,
	                          out_distal->meat_cap);

	const float       search_rad = std::clamp (2.8f * pt.radius, 14.0f, 26.0f);
	const OpenSealCfg prox_seal {plane_pos, plane_n, plane_n, search_rad, search_rad, uv_box, prox_bone, false};
	const OpenSealCfg dist_seal {plane_pos, plane_n, Scale3 (plane_n, -1.0f), search_rad, search_rad, uv_box,
	                             pt.bone_index, false};
	SealOpenPieceBoundaryLoops (prox_seal, *out_proximal);
	SealOpenPieceBoundaryLoops (dist_seal, *out_distal);

	if (!IsSeveredPieceSplitValid (*out_proximal, *out_distal))
	{
		QR_MeshCut_FreePiece (out_proximal);
		QR_MeshCut_FreePiece (out_distal);
		return 0;
	}

	QR_MeshCut_FinalizePieceBounds (rig, nullptr, out_proximal);
	QR_MeshCut_FinalizePieceBounds (rig, nullptr, out_distal);
	return 1;
}

int QR_MeshCut_SeverLimb (const qr_cut_mesh_in_t *in, int target_part, qr_cut_piece_t *out_body,
                          qr_cut_piece_t *out_limb)
{
	qr_cut_piece_t init {};
	if (!QR_MeshCut_BuildInitialPiece (in, &init))
		return 0;
	const int ok = QR_MeshCut_SeverPieceByPart (in->rig, &init, target_part, in->meat_uv_box, out_body, out_limb);
	QR_MeshCut_FreePiece (&init);
	return ok;
}

int QR_MeshCut_ExtractDetachedWeapons (const qr_rig_t *rig, qr_cut_piece_t *io_body, qr_cut_piece_t *out_weapons,
                                       uint32_t max_weapons, int *out_body_modified)
{
	if (out_body_modified)
		*out_body_modified = 0;
	if (!rig || !io_body || !out_weapons || max_weapons == 0u || io_body->num_surfaces == 0u)
		return 0;

	NamedWeaponBones nb {};
	ClassifySpecialBones (*rig, nb);

	const bool any_flash = std::any_of (nb.is_flash.begin (), nb.is_flash.end (), [] (bool f) { return f; });
	if (nb.root_bones.empty () && !any_flash)
		return 0;

	int  dummy_mod = 0;
	int *mod_ptr = out_body_modified ? out_body_modified : &dummy_mod;
	return ExtractNamedWeaponPieces (rig, nb, io_body, out_weapons, max_weapons, mod_ptr);
}

static void AddUniqueAdjEdge (std::vector<std::vector<uint32_t>> &adj, uint32_t a, uint32_t b)
{
	if (a != b && std::find (adj[a].begin (), adj[a].end (), b) == adj[a].end ())
		adj[a].push_back (b);
}

static bool NormalizePartWeightRow (float *row, uint32_t np)
{
	float sum = 0.0f;
	for (uint32_t p = 0u; p < np; p++)
		sum += row[p];
	if (sum <= 1e-6f)
		return false;
	const float inv = 1.0f / sum;
	for (uint32_t p = 0u; p < np; p++)
		row[p] *= inv;
	return true;
}

static uint32_t FindPrimaryPartIdx (const float *row, uint32_t np)
{
	uint32_t best = 0u;
	for (uint32_t p = 1u; p < np; p++)
	{
		if (row[p] > row[best])
			best = p;
	}
	return best;
}

static void ComputePartTreeDistances (const qr_rig_t &rig, int part_dist[QR_MAX_RIG_PARTS][QR_MAX_RIG_PARTS])
{
	const uint32_t np = rig.num_parts;
	for (uint32_t a = 0u; a < np; a++)
	{
		for (uint32_t b = a; b < np; b++)
		{
			if (a == b)
			{
				part_dist[a][b] = 0;
				continue;
			}
			int anc_depth[QR_MAX_RIG_PARTS];
			std::fill (std::begin (anc_depth), std::begin (anc_depth) + np, -1);
			int cur = static_cast<int> (a), da = 0;
			while (cur >= 0 && static_cast<uint32_t> (cur) < np && da <= static_cast<int> (np))
			{
				anc_depth[cur] = da++;
				cur = rig.parts[cur].parent_part;
			}
			int dist = 99;
			cur = static_cast<int> (b);
			int db = 0;
			while (cur >= 0 && static_cast<uint32_t> (cur) < np && db <= static_cast<int> (np))
			{
				if (anc_depth[cur] >= 0)
				{
					dist = anc_depth[cur] + db;
					break;
				}
				cur = rig.parts[cur].parent_part;
				db++;
			}
			part_dist[a][b] = part_dist[b][a] = dist;
		}
	}
}

static void BuildWeldedVertAdjacency (const qr_cut_piece_t &body, const std::vector<std::vector<uint32_t>> &v2w,
                                      uint32_t nw, std::vector<qr_vert_skin_t> &rep_skin,
                                      std::vector<std::vector<uint32_t>> &adj)
{
	std::vector<bool> has_rep (nw, false);
	rep_skin.resize (nw);
	adj.assign (nw, {});
	for (uint32_t s = 0u; s < body.num_surfaces; s++)
	{
		const qr_cut_surface_t &ss = body.surfaces[s];
		for (uint32_t v = 0u; v < ss.num_verts; v++)
		{
			const uint32_t w = v2w[s][v];
			if (!has_rep[w])
			{
				rep_skin[w] = ss.verts[v].skin;
				has_rep[w] = true;
			}
		}
		for (uint32_t i = 0u; i + 2u < ss.num_indices; i += 3u)
		{
			const uint32_t i0 = ss.indices[i], i1 = ss.indices[i + 1u], i2 = ss.indices[i + 2u];
			if (i0 >= ss.num_verts || i1 >= ss.num_verts || i2 >= ss.num_verts)
				continue;
			const uint32_t w0 = v2w[s][i0], w1 = v2w[s][i1], w2 = v2w[s][i2];
			AddUniqueAdjEdge (adj, w0, w1);
			AddUniqueAdjEdge (adj, w1, w0);
			AddUniqueAdjEdge (adj, w1, w2);
			AddUniqueAdjEdge (adj, w2, w1);
			AddUniqueAdjEdge (adj, w2, w0);
			AddUniqueAdjEdge (adj, w0, w2);
		}
	}
}

static void AssignNearestPivotForUnweighted (const qr_rig_t &rig, const std::vector<Vec3> &canon,
                                             const std::vector<bool> &has_w, std::vector<float> &pw)
{
	const uint32_t np = rig.num_parts;
	const uint32_t nw = static_cast<uint32_t> (canon.size ());
	for (uint32_t w = 0u; w < nw; w++)
	{
		if (has_w[w])
			continue;
		uint32_t best_p = 0u;
		float    best_d2 = 1e30f;
		for (uint32_t p = 0u; p < np; p++)
		{
			const Vec3  piv {rig.parts[p].pivot_model[0], rig.parts[p].pivot_model[1], rig.parts[p].pivot_model[2]};
			const float d2 = LenSq3 (Sub3 (canon[w], piv));
			if (d2 < best_d2)
			{
				best_d2 = d2;
				best_p = p;
			}
		}
		pw[static_cast<size_t> (w) * np + best_p] = 1.0f;
	}
}

static void SeedInitialPartWeights (const qr_rig_t &rig, const std::vector<qr_vert_skin_t> &rep_skin, uint32_t nw,
                                    std::vector<float> &pw, std::vector<bool> &has_w)
{
	const uint32_t np = rig.num_parts;
	for (uint32_t w = 0u; w < nw; w++)
	{
		float                 *row = &pw[static_cast<size_t> (w) * np];
		const qr_vert_skin_t &sk = rep_skin[w];
		for (int k = 0; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
		{
			if (sk.weight[k] <= 0.0f || sk.bone_idx[k] >= rig.num_bones)
				continue;
			const char *bn = rig.bones[sk.bone_idx[k]].name;
			if (IsWeaponBoneName (bn) || IsFlashBoneName (bn))
				continue;
			const int p = BoneToPartIdx (&rig, sk.bone_idx[k]);
			if (p >= 0 && static_cast<uint32_t> (p) < np)
				row[p] += sk.weight[k];
		}
		has_w[w] = NormalizePartWeightRow (row, np);
	}
}

static bool RunBodyWeightPropagateStep (uint32_t nw, uint32_t np, const std::vector<std::vector<uint32_t>> &adj,
                                         std::vector<float> &pw, std::vector<bool> &has_w)
{
	bool               changed = false;
	std::vector<bool>  next_has = has_w;
	std::vector<float> next_pw = pw;
	for (uint32_t w = 0u; w < nw; w++)
	{
		if (has_w[w])
			continue;
		float *dst = &next_pw[static_cast<size_t> (w) * np];
		bool   any_nb = false;
		for (uint32_t nb : adj[w])
		{
			if (!has_w[nb])
				continue;
			any_nb = true;
			for (uint32_t p = 0u; p < np; p++)
				dst[p] += pw[static_cast<size_t> (nb) * np + p];
		}
		if (any_nb && NormalizePartWeightRow (dst, np))
		{
			next_has[w] = true;
			changed = true;
		}
	}
	pw.swap (next_pw);
	has_w.swap (next_has);
	return changed;
}

static void SeedAndPropagateBodyWeights (const qr_rig_t &rig, const std::vector<Vec3> &canon,
                                         const std::vector<qr_vert_skin_t> &rep_skin,
                                         const std::vector<std::vector<uint32_t>> &adj, std::vector<float> &pw)
{
	const uint32_t    np = rig.num_parts;
	const uint32_t    nw = static_cast<uint32_t> (canon.size ());
	std::vector<bool> has_w (nw, false);
	SeedInitialPartWeights (rig, rep_skin, nw, pw, has_w);
	for (int iter = 0; iter < 12; iter++)
	{
		if (!RunBodyWeightPropagateStep (nw, np, adj, pw, has_w))
			break;
	}
	AssignNearestPivotForUnweighted (rig, canon, has_w, pw);
}

static void PruneAndHealBodyWeights (uint32_t nw, uint32_t np, const int part_dist[QR_MAX_RIG_PARTS][QR_MAX_RIG_PARTS],
                                     const std::vector<std::vector<uint32_t>> &adj, std::vector<float> &pw)
{
	/* Pass B: Prune weights bridging non-adjacent distant limbs (tree distance > 2). */
	for (uint32_t w = 0u; w < nw; w++)
	{
		float         *row = &pw[static_cast<size_t> (w) * np];
		const uint32_t p0 = FindPrimaryPartIdx (row, np);
		for (uint32_t p = 0u; p < np; p++)
		{
			if (part_dist[p][p0] > 2)
				row[p] = 0.0f;
		}
		if (!NormalizePartWeightRow (row, np))
			row[p0] = 1.0f;
	}

	/* Pass C: Heal isolated outlier vertices dominated by distant non-adjacent parts vs >=75% of neighbors. */
	for (int iter = 0; iter < 2; iter++)
	{
		std::vector<float> next_pw = pw;
		for (uint32_t w = 0u; w < nw; w++)
		{
			if (adj[w].empty ())
				continue;
			const float   *row = &pw[static_cast<size_t> (w) * np];
			const uint32_t p0 = FindPrimaryPartIdx (row, np);
			size_t         far_cnt = 0u;
			for (uint32_t nb : adj[w])
			{
				if (part_dist[p0][FindPrimaryPartIdx (&pw[static_cast<size_t> (nb) * np], np)] >= 3)
					far_cnt++;
			}
			if (far_cnt * 4u < adj[w].size () * 3u)
				continue;
			float *dst = &next_pw[static_cast<size_t> (w) * np];
			std::fill (dst, dst + np, 0.0f);
			for (uint32_t nb : adj[w])
			{
				for (uint32_t p = 0u; p < np; p++)
					dst[p] += pw[static_cast<size_t> (nb) * np + p];
			}
			if (!NormalizePartWeightRow (dst, np))
				dst[p0] = 1.0f;
		}
		pw.swap (next_pw);
	}
}

static void BlendSingleVertSeamWeights (uint32_t w, uint32_t np,
                                        const int part_dist[QR_MAX_RIG_PARTS][QR_MAX_RIG_PARTS],
                                        const std::vector<Vec3> &canon, const std::vector<uint32_t> &nbs,
                                        const std::vector<float> &pw, float *dst)
{
	std::array<float, QR_MAX_RIG_PARTS>                       nb_acc {};
	std::array<std::pair<float, uint32_t>, QR_MAX_RIG_PARTS> ranked {};
	const float   *row = &pw[static_cast<size_t> (w) * np];
	const uint32_t p0 = FindPrimaryPartIdx (row, np);
	float          nb_sum = 0.0f;
	for (uint32_t nb : nbs)
	{
		const float  wt = 1.0f / (Len3 (Sub3 (canon[w], canon[nb])) + 2.0f);
		const float *src = &pw[static_cast<size_t> (nb) * np];
		for (uint32_t p = 0u; p < np; p++)
		{
			if (src[p] > 0.0f && part_dist[p][p0] <= 2)
			{
				const float add = src[p] * wt;
				nb_acc[p] += add;
				nb_sum += add;
			}
		}
	}
	for (uint32_t p = 0u; p < np; p++)
	{
		const float nb_v = (nb_sum > 1e-6f) ? (nb_acc[p] / nb_sum) : row[p];
		ranked[p] = {0.55f * row[p] + 0.45f * nb_v, p};
	}
	std::sort (ranked.begin (), ranked.begin () + np, [] (const auto &a, const auto &b) { return a.first > b.first; });
	std::fill (dst, dst + np, 0.0f);
	const uint32_t take = std::min<uint32_t> (np, QR_RIG_MAX_WEIGHTS);
	for (uint32_t k = 0u; k < take; k++)
		dst[ranked[k].second] = ranked[k].first;
	if (!NormalizePartWeightRow (dst, np))
		dst[p0] = 1.0f;
}

static void SmoothAndCommitClassicSkins (const qr_rig_t &rig, const std::vector<qr_vert_skin_t> &rep_skin,
                                         const std::vector<Vec3> &canon,
                                         const std::vector<std::vector<uint32_t>> &v2w,
                                         std::vector<float> &pw, qr_cut_piece_t &io_body)
{
	const uint32_t              np = rig.num_parts;
	const uint32_t              nw = static_cast<uint32_t> (canon.size ());
	std::vector<qr_vert_skin_t> out_skins (nw);
	for (uint32_t w = 0u; w < nw; w++)
	{
		const float                                              *row = &pw[static_cast<size_t> (w) * np];
		std::array<std::pair<float, uint32_t>, QR_MAX_RIG_PARTS> ranked {};
		for (uint32_t p = 0u; p < np; p++)
			ranked[p] = {row[p], p};
		std::sort (ranked.begin (), ranked.begin () + np,
		           [] (const auto &a, const auto &b) { return a.first > b.first; });

		qr_vert_skin_t sk = rep_skin[w];
		float          sum = 0.0f;
		const uint32_t take = std::min<uint32_t> (np, QR_RIG_MAX_WEIGHTS);
		for (uint32_t k = 0u; k < QR_RIG_MAX_WEIGHTS; k++)
		{
			if (k < take && ranked[k].first > 0.0f)
			{
				sk.bone_idx[k] = rig.parts[ranked[k].second].bone_index;
				sk.weight[k] = ranked[k].first;
				sum += ranked[k].first;
			}
			else
			{
				sk.bone_idx[k] = 0u;
				sk.weight[k] = 0.0f;
			}
		}
		if (sum > 1e-6f)
		{
			const float inv = 1.0f / sum;
			for (uint32_t k = 0u; k < QR_RIG_MAX_WEIGHTS; k++)
				sk.weight[k] *= inv;
		}
		else
		{
			sk.bone_idx[0] = rig.parts[0].bone_index;
			sk.weight[0] = 1.0f;
		}
		out_skins[w] = sk;
	}

	for (uint32_t s = 0u; s < io_body.num_surfaces; s++)
	{
		qr_cut_surface_t &ss = io_body.surfaces[s];
		for (uint32_t v = 0u; v < ss.num_verts; v++)
		{
			qr_vert_skin_t       &dst_sk = ss.verts[v].skin;
			const qr_vert_skin_t &san = out_skins[v2w[s][v]];
			for (uint32_t k = 0u; k < QR_RIG_MAX_WEIGHTS; k++)
			{
				dst_sk.bone_idx[k] = san.bone_idx[k];
				dst_sk.weight[k] = san.weight[k];
			}
		}
	}
}

void QR_MeshCut_SanitizeClassicBodyWeights (const qr_rig_t *rig, qr_cut_piece_t *io_body)
{
	if (!rig || rig->is_native_md5 != 0u || !io_body || io_body->num_surfaces == 0u || rig->num_parts == 0u ||
	    rig->num_parts > QR_MAX_RIG_PARTS)
		return;

	int part_dist[QR_MAX_RIG_PARTS][QR_MAX_RIG_PARTS] {};
	ComputePartTreeDistances (*rig, part_dist);

	std::vector<Vec3>                  canon;
	std::vector<std::vector<uint32_t>> v2w;
	WeldPieceBindPositions (*io_body, 0.05f, canon, v2w);
	const uint32_t nw = static_cast<uint32_t> (canon.size ());
	if (nw == 0u)
		return;

	std::vector<qr_vert_skin_t>        rep_skin;
	std::vector<std::vector<uint32_t>> adj;
	BuildWeldedVertAdjacency (*io_body, v2w, nw, rep_skin, adj);

	const uint32_t     np = rig->num_parts;
	std::vector<float> pw (static_cast<size_t> (nw) * np, 0.0f);
	SeedAndPropagateBodyWeights (*rig, canon, rep_skin, adj, pw);
	PruneAndHealBodyWeights (nw, np, part_dist, adj, pw);

	for (int iter = 0; iter < 2; iter++)
	{
		std::vector<float> next_pw = pw;
		for (uint32_t w = 0u; w < nw; w++)
		{
			if (!adj[w].empty ())
				BlendSingleVertSeamWeights (w, np, part_dist, canon, adj[w], pw,
				                            &next_pw[static_cast<size_t> (w) * np]);
		}
		pw.swap (next_pw);
	}
	SmoothAndCommitClassicSkins (*rig, rep_skin, canon, v2w, pw, *io_body);
}

int QR_MeshCut_DismemberPieceZone (const qr_rig_t *rig, const qr_cut_piece_t *src_torso, qr_dismember_zone_t zone,
                                   const float meat_uv_box[4], qr_cut_piece_t *out_pieces, uint32_t max_pieces)
{
	if (!rig || !src_torso || !out_pieces || max_pieces == 0u)
		return 0;

	uint32_t count = RunZoneDismemberLoop (rig, src_torso, zone, meat_uv_box, out_pieces, max_pieces);
	if (zone != QR_DISMEMBER_FULL && count == 0u)
		count = RunZoneDismemberLoop (rig, src_torso, QR_DISMEMBER_FULL, meat_uv_box, out_pieces, max_pieces);
	return static_cast<int> (count);
}

int QR_MeshCut_DismemberPieceMdlGrid (const qr_rig_t *rig, const qr_cut_piece_t *src_body, qr_dismember_zone_t zone,
                                      uint32_t seed, const float meat_uv_box[4], qr_cut_piece_t *out_pieces,
                                      uint32_t max_pieces)
{
	if (!src_body || !out_pieces || max_pieces == 0u)
		return 0;

	uint32_t count = RunMdlGridCuts (rig, src_body, zone, seed, meat_uv_box, out_pieces, max_pieces);
	if (zone != QR_DISMEMBER_FULL && count == 0u)
		count = RunMdlGridCuts (rig, src_body, QR_DISMEMBER_FULL, seed, meat_uv_box, out_pieces, max_pieces);
	return static_cast<int> (count);
}

static bool MergeConnectedBaseIslands (const qr_rig_t *rig, const qr_cut_piece_t &src_body, float min_area,
                                       std::vector<qr_cut_piece_t> &tiny_details, qr_cut_piece_t &out_clean_body)
{
	std::vector<qr_cut_piece_t> base_islands = SplitPieceIntoConnectedIslands (rig, src_body);
	ExtractPreexistingTinyIslands (min_area, base_islands, tiny_details);
	if (base_islands.empty ())
	{
		FreePieceVec (tiny_details);
		return false;
	}
	out_clean_body = base_islands[0];
	for (size_t i = 1u; i < base_islands.size (); i++)
	{
		for (uint32_t s = 0u; s < out_clean_body.num_surfaces && s < base_islands[i].num_surfaces; s++)
			AppendCutSurfaceInto (base_islands[i].surfaces[s], out_clean_body.surfaces[s]);
		AppendCutSurfaceInto (base_islands[i].meat_cap, out_clean_body.meat_cap);
		QR_MeshCut_FreePiece (&base_islands[i]);
	}
	QR_MeshCut_FinalizePieceBounds (rig, nullptr, &out_clean_body);
	return true;
}

static std::array<Vec3, 7> BuildSectorCandidateNormals (const qr_cut_piece_t &clean_body,
                                                        const qr_cut_sector_req_t &req, const Vec3 &centroid,
                                                        uint32_t seed)
{
	const Vec3 h_bind = ResolveBindImpactPoint (req.rig, clean_body, req.skin_mats12, req.hit_pos_world_qu,
	                                            Add3 (centroid, {1.0f, 0.0f, 0.5f}));
	const Vec3 dir0 = Norm3 (Sub3 (h_bind, centroid), {1.0f, 0.0f, 0.25f});
	Vec3       t0 {}, b0 {};
	ComputeBasisFromNormal (dir0, t0, b0);

	uint32_t   rng = seed ? seed : 0x6F1B2C3Du;
	const Vec3 diag = Norm3 ({(h_bind.x >= centroid.x) ? 1.0f : -1.0f, (h_bind.y >= centroid.y) ? 1.0f : -1.0f,
	                          (h_bind.z >= centroid.z) ? 0.5f : -0.5f},
	                         dir0);
	return {
	    MakeObliquePlaneNormal (dir0, t0, b0, rng),
	    MakeObliquePlaneNormal (dir0, t0, b0, rng),
	    dir0,
	    MakeObliquePlaneNormal (diag, t0, b0, rng),
	    Vec3 {0.0f, (h_bind.y >= centroid.y) ? 0.966f : -0.966f, 0.259f},
	    Vec3 {0.966f, 0.0f, 0.259f},
	    Vec3 {-0.966f, 0.0f, 0.259f},
	};
}

static int PublishMdlSectorOutputs (const qr_rig_t *rig, const qr_cut_piece_t &clean_body, qr_cut_piece_t &body_out,
                                    std::vector<qr_cut_piece_t> &secs, std::vector<qr_cut_piece_t> &tiny_details,
                                    qr_cut_sector_out_t *out)
{
	if (out->disabled_part_mask)
		*out->disabled_part_mask = ComputeRemovedPartMask (rig, clean_body, body_out);
	*out->body = body_out;
	const uint32_t out_n = std::min<uint32_t> (static_cast<uint32_t> (secs.size ()), out->max_sectors);
	std::vector<qr_cut_piece_t *> target_ptrs {out->body};
	target_ptrs.reserve (1u + out_n);
	for (uint32_t i = 0u; i < out_n; i++)
	{
		out->sectors[i] = secs[i];
		target_ptrs.push_back (&out->sectors[i]);
	}
	for (uint32_t i = out_n; i < secs.size (); i++)
		QR_MeshCut_FreePiece (&secs[i]);
	ReattachNearbyTinyIslands (rig, tiny_details, target_ptrs, 4.5f);
	return static_cast<int> (out_n);
}

int QR_MeshCut_SeverMdlImpactSector (const qr_cut_sector_req_t *req, qr_cut_sector_out_t *out)
{
	if (!out)
		return 0;
	if (out->disabled_part_mask)
		*out->disabled_part_mask = 0ull;
	if (!req || !req->src_body || !out->body || !out->sectors || out->max_sectors == 0u ||
	    CountSurfaceTriangles (*req->src_body) < 18u)
		return 0;

	Vec3        centroid {}, bmin {}, bmax {};
	const float raw_area = ComputePieceOuterStats (*req->src_body, centroid, bmin, bmax);
	const float min_area = std::max (2.0f, 0.060f * raw_area);

	std::vector<qr_cut_piece_t> tiny_details;
	qr_cut_piece_t              clean_body {};
	if (!MergeConnectedBaseIslands (req->rig, *req->src_body, min_area, tiny_details, clean_body))
		return 0;

	const float               total_area = ComputePieceOuterStats (clean_body, centroid, bmin, bmax);
	const std::array<Vec3, 7> candidates = BuildSectorCandidateNormals (clean_body, *req, centroid, req->seed);
	static const float        kDefaultBox[4] = {0.14f, 0.25f, 0.36f, 0.75f};
	const float              *uv_box = req->meat_uv_box ? req->meat_uv_box : kDefaultBox;
	const MdlSectorTrialCfg   scfg {req->rig, centroid, total_area, min_area, uv_box};
	for (const Vec3 &cand : candidates)
	{
		std::vector<qr_cut_piece_t> secs;
		qr_cut_piece_t              body_out {};
		if (TryMdlSectorAtNormal (scfg, clean_body, cand, &body_out, secs))
		{
			const int out_n = PublishMdlSectorOutputs (req->rig, clean_body, body_out, secs, tiny_details, out);
			QR_MeshCut_FreePiece (&clean_body);
			return out_n;
		}
	}

	FreePieceVec (tiny_details);
	QR_MeshCut_FreePiece (&clean_body);
	return 0;
}

struct BoundedSliceReq
{
	const qr_rig_t           *rig = nullptr;
	const qr_cut_piece_t     *src_piece = nullptr;
	const qr_cut_plane_def_t *plane = nullptr;
	const Vec3               *opt_body_ref_centroid = nullptr;
	bool                      is_root_body = false;
	const float              *meat_uv_box = nullptr;
};

struct BoundedSliceOut
{
	qr_cut_piece_t    *kept = nullptr;
	qr_cut_piece_t    *detached = nullptr;
	qr_cut_seam_seg_t **seam_segs = nullptr;
	uint32_t          *seam_count = nullptr;
};

static void EmitBoundedSliceSeamSegs (const WeldedCutField &wf, BoundedSliceOut &out)
{
	if (!out.seam_segs || !out.seam_count || wf.dir_edges.empty ())
		return;
	auto *segs = static_cast<qr_cut_seam_seg_t *> (std::malloc (wf.dir_edges.size () * sizeof (qr_cut_seam_seg_t)));
	if (!segs)
		return;
	uint32_t count = 0u;
	for (const auto &e : wf.dir_edges)
	{
		if (e.first >= wf.cross_pos.size () || e.second >= wf.cross_pos.size ())
			continue;
		const Vec3 &a = wf.cross_pos[e.first];
		const Vec3 &b = wf.cross_pos[e.second];
		segs[count].p0[0] = a.x;
		segs[count].p0[1] = a.y;
		segs[count].p0[2] = a.z;
		segs[count].p1[0] = b.x;
		segs[count].p1[1] = b.y;
		segs[count].p1[2] = b.z;
		count++;
	}
	*out.seam_segs = segs;
	*out.seam_count = count;
}

static void FinalizeBoundedSliceCapsAndBounds (const BoundedSliceReq &req, const WeldedCutField &wf,
                                               const BoundedCutPlanOut &plan_out, BoundedSliceOut &out)
{
	Vec3 cap_centroid = plan_out.cut_center_bind;
	if (!wf.cross_pos.empty ())
	{
		Vec3 csum {};
		for (const Vec3 &cp : wf.cross_pos)
			csum = Add3 (csum, cp);
		cap_centroid = Scale3 (csum, 1.0f / static_cast<float> (wf.cross_pos.size ()));
	}

	static const float kDefaultBox[4] = {0.14f, 0.25f, 0.36f, 0.75f};
	const float       *uv_box = req.meat_uv_box ? req.meat_uv_box : kDefaultBox;
	EmitMeatCapsFromCutField (wf, plan_out.cut_n_bind, uv_box, req.src_piece->root_bone, req.src_piece->root_bone, true,
	                          out.kept->meat_cap, out.detached->meat_cap);

	const float search_rad = std::max (24.0f, std::max (req.plane->half_size[0], req.plane->half_size[1]) * 2.5f);
	const OpenSealCfg kept_seal {cap_centroid,      plan_out.cut_n_bind,      plan_out.cut_n_bind, search_rad, 4.0f,
	                             uv_box,            req.src_piece->root_bone, true};
	const OpenSealCfg det_seal {cap_centroid,
	                            plan_out.cut_n_bind,
	                            Scale3 (plan_out.cut_n_bind, -1.0f),
	                            search_rad,
	                            4.0f,
	                            uv_box,
	                            req.src_piece->root_bone,
	                            true};
	SealOpenPieceBoundaryLoops (kept_seal, *out.kept);
	SealOpenPieceBoundaryLoops (det_seal, *out.detached);
	QR_MeshCut_FinalizePieceBounds (req.rig, nullptr, out.kept);
	QR_MeshCut_FinalizePieceBounds (req.rig, nullptr, out.detached);
}

static int SlicePieceByBoundedPlaneInternal (const BoundedSliceReq &req, BoundedSliceOut &out)
{
	if (out.seam_segs)
		*out.seam_segs = nullptr;
	if (out.seam_count)
		*out.seam_count = 0u;
	if (!req.src_piece || !req.plane || !out.kept || !out.detached)
		return 0;
	*out.kept = {};
	*out.detached = {};
	if (CountSurfaceTriangles (*req.src_piece) == 0u)
		return 0;

	const Vec3 body_ref_c =
	    req.opt_body_ref_centroid ? *req.opt_body_ref_centroid : ComputePieceRefAreaCentroid (*req.src_piece);
	WeldedCutField    wf;
	BoundedCutPlan    plan;
	BoundedCutPlanOut plan_out {wf, plan};
	if (!BuildBoundedCutPlan (req.rig, *req.src_piece, *req.plane, body_ref_c, req.is_root_body, plan_out))
		return 0;

	InitEmptyPieceLike (*req.src_piece, req.src_piece->part_mask, req.src_piece->root_part, req.src_piece->root_bone,
	                    *out.kept);
	InitEmptyPieceLike (*req.src_piece, req.src_piece->part_mask, 1, req.src_piece->root_bone, *out.detached);

	const CutPlaneCfg cfg {req.rig, plan_out.cut_center_bind, plan_out.cut_n_bind, 0ull, req.src_piece->root_bone,
	                       req.src_piece->root_bone, true};
	for (uint32_t s = 0u; s < req.src_piece->num_surfaces; s++)
		SliceSinglePieceSurface (cfg, req.src_piece->surfaces[s], wf.surf_v2w[s], wf, out.kept->surfaces[s],
		                         out.detached->surfaces[s],
		                         SurfaceSliceOpt {&plan.surf_tri_tags[s], &plan.plane_n});
	if (req.src_piece->meat_cap.verts && req.src_piece->meat_cap.num_indices >= 3u)
		SliceSinglePieceSurface (cfg, req.src_piece->meat_cap, wf.cap_v2w, wf, out.kept->meat_cap,
		                         out.detached->meat_cap, SurfaceSliceOpt {&plan.cap_tri_tags, &plan.plane_n});

	if (CountSurfaceTriangles (*out.kept) == 0u || CountSurfaceTriangles (*out.detached) == 0u)
	{
		QR_MeshCut_FreePiece (out.kept);
		QR_MeshCut_FreePiece (out.detached);
		return 0;
	}

	EmitBoundedSliceSeamSegs (wf, out);
	FinalizeBoundedSliceCapsAndBounds (req, wf, plan_out, out);
	return 1;
}

int QR_MeshCut_SliceByBoundedPlaneEx (const qr_cut_slice_plane_req_t *req, qr_cut_slice_plane_out_t *out)
{
	if (!req || !out)
		return 0;
	Vec3 opt_c {};
	if (req->opt_body_ref_centroid_xyz)
	{
		opt_c.x = req->opt_body_ref_centroid_xyz[0];
		opt_c.y = req->opt_body_ref_centroid_xyz[1];
		opt_c.z = req->opt_body_ref_centroid_xyz[2];
	}
	const BoundedSliceReq sreq {req->rig, req->src_piece, req->plane, req->opt_body_ref_centroid_xyz ? &opt_c : nullptr,
	                            req->is_root_body != 0, req->meat_uv_box};
	BoundedSliceOut       sout {out->kept, out->detached, out->seam_segs, out->seam_count};
	return SlicePieceByBoundedPlaneInternal (sreq, sout);
}

void QR_MeshCut_FreeSeamSegs (qr_cut_seam_seg_t *segs)
{
	std::free (segs);
}

int QR_MeshCut_SliceByBoundedPlane (const qr_rig_t *rig, const qr_cut_piece_t *src_piece,
                                    const qr_cut_plane_def_t *plane, const float meat_uv_box[4],
                                    qr_cut_piece_t *out_kept, qr_cut_piece_t *out_detached)
{
	const bool            is_root_body = (src_piece != nullptr && src_piece->root_part == 0);
	const BoundedSliceReq sreq {rig, src_piece, plane, nullptr, is_root_body, meat_uv_box};
	BoundedSliceOut       sout {out_kept, out_detached};
	return SlicePieceByBoundedPlaneInternal (sreq, sout);
}

struct ChildFallbackCtx
{
	const qr_rig_t              *rig = nullptr;
	const qr_dismember_preset_t *preset = nullptr;
	qr_cut_piece_t              *pieces = nullptr;
	Vec3                         body_ref_c {};
	const float                 *meat_uv_box = nullptr;
};

static int SliceWithBodyChildFallback (const ChildFallbackCtx &ctx, uint32_t cut_idx, uint32_t &io_par,
                                       qr_cut_piece_t &out_kept, qr_cut_piece_t &out_det)
{
	const qr_cut_plane_def_t &cut = ctx.preset->cuts[cut_idx];
	BoundedSliceOut           sout {&out_kept, &out_det};
	int                       sliced = SlicePieceByBoundedPlaneInternal (
        BoundedSliceReq {ctx.rig, &ctx.pieces[io_par], &cut, &ctx.body_ref_c, io_par == 0u, ctx.meat_uv_box}, sout);
	if (!sliced && io_par != 0u)
	{
		QR_MeshCut_FreePiece (&out_kept);
		QR_MeshCut_FreePiece (&out_det);
		io_par = 0u;
		sliced = SlicePieceByBoundedPlaneInternal (
		    BoundedSliceReq {ctx.rig, &ctx.pieces[0], &cut, &ctx.body_ref_c, true, ctx.meat_uv_box}, sout);
	}
	if (!sliced && cut.parent_piece == 0 && cut.kind != QR_CUT_KIND_WEAPON)
	{
		for (uint32_t k = 1u; k <= cut_idx; k++)
		{
			if (ctx.preset->cuts[k - 1u].kind == QR_CUT_KIND_WEAPON || CountSurfaceTriangles (ctx.pieces[k]) == 0u)
				continue;
			QR_MeshCut_FreePiece (&out_kept);
			QR_MeshCut_FreePiece (&out_det);
			sliced = SlicePieceByBoundedPlaneInternal (
			    BoundedSliceReq {ctx.rig, &ctx.pieces[k], &cut, &ctx.body_ref_c, false, ctx.meat_uv_box}, sout);
			if (sliced)
			{
				io_par = k;
				break;
			}
		}
	}
	return sliced;
}

int QR_MeshCut_EvalPresetAllPieces (const qr_rig_t *rig, const qr_cut_piece_t *src_body,
                                    const qr_dismember_preset_t *preset, const float meat_uv_box[4],
                                    qr_cut_piece_t *out_pieces, uint32_t max_pieces)
{
	if (!src_body || !out_pieces || max_pieces == 0u)
		return 0;

	for (uint32_t i = 0u; i < max_pieces; i++)
		out_pieces[i] = {};

	CopyPieceFull (*src_body, out_pieces[0]);
	out_pieces[0].root_part = 0;
	if (!preset || preset->num_cuts == 0u)
		return 1;

	const Vec3             body_ref_c = ComputePieceRefAreaCentroid (*src_body);
	const uint32_t         ncuts = std::min<uint32_t> (preset->num_cuts, max_pieces - 1u);
	const ChildFallbackCtx fb_ctx {rig, preset, out_pieces, body_ref_c, meat_uv_box};
	for (uint32_t i = 0u; i < ncuts; i++)
	{
		const qr_cut_plane_def_t &cut = preset->cuts[i];
		uint32_t par = (cut.parent_piece >= 0 && static_cast<uint32_t> (cut.parent_piece) <= i)
		                   ? static_cast<uint32_t> (cut.parent_piece)
		                   : 0u;
		if (CountSurfaceTriangles (out_pieces[par]) == 0u)
			par = 0u;

		qr_cut_piece_t kept {}, det {};
		const int      sliced = SliceWithBodyChildFallback (fb_ctx, i, par, kept, det);
		if (sliced)
		{
			QR_MeshCut_FreePiece (&out_pieces[par]);
			out_pieces[par] = kept;
			out_pieces[i + 1u] = det;
			out_pieces[i + 1u].root_part = static_cast<int> (i + 1u);
		}
		else
		{
			QR_MeshCut_FreePiece (&kept);
			QR_MeshCut_FreePiece (&det);
			out_pieces[i + 1u].root_part = static_cast<int> (i + 1u);
		}
	}
	return static_cast<int> (1u + ncuts);
}

int QR_MeshCut_ApplyPresetWeapons (const qr_rig_t *rig, const qr_dismember_preset_t *preset, qr_cut_piece_t *io_body,
                                   const float meat_uv_box[4], qr_cut_piece_t *out_weapons, uint32_t max_weapons,
                                   int *out_body_modified)
{
	if (out_body_modified)
		*out_body_modified = 0;
	if (!preset || !io_body || preset->num_cuts == 0u || !QR_DismemberPresets_HasKind (preset, QR_CUT_KIND_WEAPON))
		return 0;

	const Vec3 body_ref_c = ComputePieceRefAreaCentroid (*io_body);
	uint32_t   wcount = 0u;
	for (uint32_t i = 0u; i < preset->num_cuts; i++)
	{
		if (preset->cuts[i].kind != QR_CUT_KIND_WEAPON)
			continue;
		qr_cut_piece_t        kept {}, det {};
		const BoundedSliceReq sreq {rig, io_body, &preset->cuts[i], &body_ref_c, true, meat_uv_box};
		BoundedSliceOut       sout {&kept, &det};
		if (SlicePieceByBoundedPlaneInternal (sreq, sout))
		{
			QR_MeshCut_FreePiece (io_body);
			*io_body = kept;
			if (out_body_modified)
				*out_body_modified = 1;
			if (out_weapons && wcount < max_weapons)
			{
				det.root_part = 1;
				out_weapons[wcount++] = det;
			}
			else
				QR_MeshCut_FreePiece (&det);
		}
		else
		{
			QR_MeshCut_FreePiece (&kept);
			QR_MeshCut_FreePiece (&det);
		}
	}
	return static_cast<int> (wcount);
}

static bool DoesPresetCutMatchZone (const qr_cut_plane_def_t &cut, qr_dismember_zone_t zone, float z_split,
                                    const qr_cut_piece_t *opt_detached)
{
	if (cut.kind == QR_CUT_KIND_WEAPON)
		return false;
	if (zone == QR_DISMEMBER_FULL)
		return true;
	if (cut.kind == QR_CUT_KIND_TORSO)
	{
		if (cut.zone == QR_CUT_ZONE_UPPER)
			return (zone == QR_DISMEMBER_UPPER);
		if (cut.zone == QR_CUT_ZONE_LOWER)
			return (zone == QR_DISMEMBER_LOWER);
		return false;
	}
	if (cut.zone == QR_CUT_ZONE_FULL_ONLY)
		return false;
	if (cut.zone == QR_CUT_ZONE_UPPER)
		return (zone == QR_DISMEMBER_UPPER);
	if (cut.zone == QR_CUT_ZONE_LOWER)
		return (zone == QR_DISMEMBER_LOWER);

	const float cz = opt_detached ? ComputePieceRefCentroidZ (*opt_detached) : cut.pos[2];
	const bool  is_upper = (cz >= z_split);
	return (zone == QR_DISMEMBER_UPPER) ? is_upper : !is_upper;
}

static bool ShouldSkipPresetZoneCut (const qr_cut_plane_def_t &cut, qr_dismember_zone_t zone)
{
	if (cut.kind == QR_CUT_KIND_TORSO)
	{
		if (zone == QR_DISMEMBER_FULL)
			return false;
		return !((cut.zone == QR_CUT_ZONE_UPPER && zone == QR_DISMEMBER_UPPER) ||
		         (cut.zone == QR_CUT_ZONE_LOWER && zone == QR_DISMEMBER_LOWER));
	}
	if (cut.kind != QR_CUT_KIND_LIMB)
		return false;
	if (cut.zone == QR_CUT_ZONE_FULL_ONLY)
		return zone != QR_DISMEMBER_FULL;
	return (cut.zone == QR_CUT_ZONE_UPPER && zone == QR_DISMEMBER_LOWER) ||
	       (cut.zone == QR_CUT_ZONE_LOWER && zone == QR_DISMEMBER_UPPER);
}

static void RunPresetZoneCutLoop (const qr_cut_preset_zone_req_t &req, const Vec3 &body_ref_c, float z_split,
                                  std::array<qr_cut_piece_t, QR_CUT_MAX_PLANES + 1u> &work)
{
	std::array<uint32_t, QR_CUT_MAX_PLANES + 1u> remap {};
	const ChildFallbackCtx                       fb_ctx {req.rig, req.preset, work.data (), body_ref_c, req.meat_uv_box};
	for (uint32_t i = 0u; i < req.preset->num_cuts; i++)
	{
		const qr_cut_plane_def_t &cut = req.preset->cuts[i];
		const uint32_t raw_par = (cut.parent_piece >= 0 && static_cast<uint32_t> (cut.parent_piece) <= i)
		                             ? static_cast<uint32_t> (cut.parent_piece)
		                             : 0u;
		uint32_t par = (CountSurfaceTriangles (work[remap[raw_par]]) > 0u) ? remap[raw_par] : 0u;
		if (ShouldSkipPresetZoneCut (cut, req.zone))
		{
			remap[i + 1u] = par;
			continue;
		}
		qr_cut_piece_t kept {}, det {};
		const bool     ok = SliceWithBodyChildFallback (fb_ctx, i, par, kept, det) != 0 &&
		                (cut.kind == QR_CUT_KIND_WEAPON || DoesPresetCutMatchZone (cut, req.zone, z_split, &det));
		if (ok)
		{
			QR_MeshCut_FreePiece (&work[par]);
			work[par] = kept;
			work[i + 1u] = det;
			work[i + 1u].root_part = 1;
			remap[i + 1u] = i + 1u;
		}
		else
		{
			QR_MeshCut_FreePiece (&kept);
			QR_MeshCut_FreePiece (&det);
			remap[i + 1u] = par;
		}
	}
}

static void CollectPresetZonePieces (const qr_dismember_preset_t &preset,
                                     std::array<qr_cut_piece_t, QR_CUT_MAX_PLANES + 1u> &work,
                                     std::vector<qr_cut_piece_t> &limb_chunks, qr_cut_preset_zone_out_t *out,
                                     int &io_wcount)
{
	for (uint32_t i = 0u; i < preset.num_cuts; i++)
	{
		qr_cut_piece_t &pc = work[i + 1u];
		if (CountSurfaceTriangles (pc) == 0u)
			QR_MeshCut_FreePiece (&pc);
		else if (preset.cuts[i].kind == QR_CUT_KIND_WEAPON)
		{
			if (out->weapons && static_cast<uint32_t> (io_wcount) < out->max_weapons)
			{
				pc.root_part = 1;
				out->weapons[io_wcount++] = pc;
			}
			else
				QR_MeshCut_FreePiece (&pc);
		}
		else
		{
			pc.root_part = 1;
			limb_chunks.push_back (pc);
		}
		pc = {};
	}
}

static int PublishPresetZoneOutputs (qr_dismember_zone_t zone, qr_cut_piece_t &body_rem,
                                     std::vector<qr_cut_piece_t> &limb_chunks, qr_cut_preset_zone_out_t *out,
                                     int wcount)
{
	uint32_t out_n = 0u;
	for (qr_cut_piece_t &lc : limb_chunks)
	{
		if (out_n < out->max_pieces)
			out->pieces[out_n++] = lc;
		else
			QR_MeshCut_FreePiece (&lc);
	}
	if (CountSurfaceTriangles (body_rem) > 0u && out_n < out->max_pieces)
	{
		body_rem.root_part = (zone == QR_DISMEMBER_FULL) ? 1 : 0;
		out->pieces[out_n++] = body_rem;
	}
	else
		QR_MeshCut_FreePiece (&body_rem);

	if (out->weapon_count)
		*out->weapon_count = wcount;
	return static_cast<int> (out_n);
}

int QR_MeshCut_ApplyPresetZone (const qr_cut_preset_zone_req_t *req, qr_cut_preset_zone_out_t *out)
{
	if (!out)
		return 0;
	if (out->weapon_count)
		*out->weapon_count = 0;
	if (!req || !req->src_body || !req->preset || !out->pieces || out->max_pieces == 0u ||
	    req->preset->num_cuts == 0u)
		return 0;

	const Vec3 body_ref_c = ComputePieceRefAreaCentroid (*req->src_body);
	float      z_min = 0.0f, z_max = 0.0f;
	ComputePieceRefZBounds (*req->src_body, z_min, z_max);
	const float z_split = z_min + 0.50f * (z_max - z_min);

	std::array<qr_cut_piece_t, QR_CUT_MAX_PLANES + 1u> work {};
	CopyPieceFull (*req->src_body, work[0]);
	work[0].root_part = (req->zone == QR_DISMEMBER_FULL) ? 1 : 0;
	RunPresetZoneCutLoop (*req, body_ref_c, z_split, work);

	std::vector<qr_cut_piece_t> limb_chunks;
	int                         wcount = 0;
	CollectPresetZonePieces (*req->preset, work, limb_chunks, out, wcount);

	if (req->zone != QR_DISMEMBER_FULL && limb_chunks.empty ())
	{
		QR_MeshCut_FreePiece (&work[0]);
		for (int i = 0; i < wcount; i++)
			QR_MeshCut_FreePiece (&out->weapons[i]);
		const qr_cut_preset_zone_req_t full_req {req->rig, req->src_body, req->preset, req->meat_uv_box, QR_DISMEMBER_FULL};
		qr_cut_preset_zone_out_t       full_out {out->pieces, out->weapons, out->weapon_count, out->max_pieces,
		                                   out->max_weapons};
		return QR_MeshCut_ApplyPresetZone (&full_req, &full_out);
	}
	return PublishPresetZoneOutputs (req->zone, work[0], limb_chunks, out, wcount);
}

static uint32_t HashTieBreakU32 (uint32_t x)
{
	x ^= x >> 16;
	x *= 0x7FEB352Du;
	x ^= x >> 15;
	x *= 0x846CA68Bu;
	x ^= x >> 16;
	return x;
}

static void CollectPresetNonTorsoLimbCuts (const qr_dismember_preset_t *preset, std::vector<uint32_t> &out_indices)
{
	out_indices.clear ();
	if (!preset || preset->num_cuts == 0u)
		return;

	bool has_non_full_limb = false;
	bool has_root_limb = false;
	for (uint32_t i = 0u; i < preset->num_cuts; i++)
	{
		if (preset->cuts[i].kind != QR_CUT_KIND_LIMB)
			continue;
		if (preset->cuts[i].zone != QR_CUT_ZONE_FULL_ONLY)
		{
			has_non_full_limb = true;
			if (preset->cuts[i].parent_piece == 0)
				has_root_limb = true;
		}
	}

	for (uint32_t i = 0u; i < preset->num_cuts; i++)
	{
		if (preset->cuts[i].kind != QR_CUT_KIND_LIMB)
			continue;
		if (has_non_full_limb && preset->cuts[i].zone == QR_CUT_ZONE_FULL_ONLY)
			continue;
		if (has_root_limb && preset->cuts[i].parent_piece != 0)
			continue;
		out_indices.push_back (i);
	}
}

static void CollectRigRootSeverableParts (const qr_rig_t *rig, std::vector<int> &out_parts)
{
	out_parts.clear ();
	if (!rig || rig->num_parts <= 1u)
		return;

	for (uint32_t p = 1u; p < rig->num_parts; p++)
	{
		const qr_phys_part_t &pt = rig->parts[p];
		if (!pt.severable)
			continue;
		if (pt.parent_part < 0 || static_cast<uint32_t> (pt.parent_part) >= rig->num_parts ||
		    !rig->parts[pt.parent_part].severable)
			out_parts.push_back (static_cast<int> (p));
	}
}

int QR_MeshCut_CountNonTorsoParts (const qr_rig_t *rig, const qr_dismember_preset_t *preset)
{
	if (preset != nullptr && QR_DismemberPresets_HasSeverableCuts (preset))
	{
		std::vector<uint32_t> cuts;
		CollectPresetNonTorsoLimbCuts (preset, cuts);
		if (!cuts.empty ())
			return static_cast<int> (cuts.size ());

		if (rig != nullptr)
		{
			std::vector<int> parts;
			CollectRigRootSeverableParts (rig, parts);
			if (!parts.empty ())
				return static_cast<int> (parts.size ());
		}

		int torso_cuts = 0;
		for (uint32_t i = 0u; i < preset->num_cuts; i++)
		{
			if (preset->cuts[i].kind == QR_CUT_KIND_TORSO)
				torso_cuts++;
		}
		return torso_cuts;
	}

	if (rig != nullptr)
	{
		std::vector<int> parts;
		CollectRigRootSeverableParts (rig, parts);
		return static_cast<int> (parts.size ());
	}
	return 0;
}

int QR_MeshCut_CountRemainingNonTorsoParts (const qr_rig_t *rig, const qr_dismember_preset_t *preset,
                                            uint64_t severed_preset_cut_mask, uint64_t disabled_part_mask)
{
	const bool allow_preset = (preset != nullptr && (rig == nullptr || rig->is_native_md5 == 0u) &&
	                           QR_DismemberPresets_HasKind (preset, QR_CUT_KIND_LIMB));
	if (allow_preset)
	{
		std::vector<uint32_t> cuts;
		CollectPresetNonTorsoLimbCuts (preset, cuts);
		int rem = 0;
		for (uint32_t c : cuts)
		{
			if (c < 64u && (severed_preset_cut_mask & (1ull << c)) == 0ull)
				rem++;
		}
		return rem;
	}
	if (rig != nullptr)
	{
		std::vector<int> parts;
		CollectRigRootSeverableParts (rig, parts);
		int rem = 0;
		for (int p : parts)
		{
			if (p >= 0 && p < 64 && (disabled_part_mask & (1ull << static_cast<uint32_t> (p))) == 0ull)
				rem++;
		}
		return rem;
	}
	return 0;
}

static void InitSeverOutputs (qr_cut_sever_out_t *out)
{
	if (out->weapon_count)
		*out->weapon_count = 0;
	if (out->disabled_part_mask)
		*out->disabled_part_mask = 0ull;
	if (out->severed_cut_mask)
		*out->severed_cut_mask = 0ull;
	if (out->exhausted_mask)
		*out->exhausted_mask = 0ull;
	if (out->body)
		*out->body = {};
	if (out->limbs)
	{
		for (uint32_t i = 0u; i < out->max_limbs; i++)
			out->limbs[i] = {};
	}
}

static std::vector<uint32_t> CollectEligibleSeverCuts (const qr_dismember_preset_t *preset, uint64_t skip_cut_mask)
{
	std::vector<uint32_t> all_cuts, cand;
	CollectPresetNonTorsoLimbCuts (preset, all_cuts);
	cand.reserve (all_cuts.size ());
	for (uint32_t c : all_cuts)
	{
		if (c >= 64u || (skip_cut_mask & (1ull << c)) == 0ull)
			cand.push_back (c);
	}
	return cand;
}

struct RankedSeverItem
{
	uint32_t id = 0u;
	float    d2 = 0.0f;
	uint32_t tie = 0u;
};

static std::vector<RankedSeverItem> RankPresetSeverCuts (const qr_cut_sever_req_t &req,
                                                         const qr_cut_piece_t &clean_body,
                                                         const std::vector<uint32_t> &cand_indices,
                                                         uint64_t &io_exhausted_mask)
{
	const uint32_t nb = req.rig ? std::max<uint32_t> (1u, req.rig->num_bones) : 1u;
	const Vec3     hit_p = req.hit_pos_world_qu
	                       ? Vec3 {req.hit_pos_world_qu[0], req.hit_pos_world_qu[1], req.hit_pos_world_qu[2]}
	                       : Vec3 {};
	const Vec3     body_ref_c = ComputePieceRefAreaCentroid (clean_body);
	std::vector<RankedSeverItem> ranked;
	ranked.reserve (cand_indices.size ());

	for (uint32_t cut_idx : cand_indices)
	{
		qr_cut_piece_t        tmp_kept {}, tmp_det {};
		const BoundedSliceReq sreq {req.rig, &clean_body, &req.preset->cuts[cut_idx], &body_ref_c, true, req.meat_uv_box};
		BoundedSliceOut       sout {&tmp_kept, &tmp_det};
		if (!SlicePieceByBoundedPlaneInternal (sreq, sout))
		{
			if (cut_idx < 64u)
				io_exhausted_mask |= (1ull << cut_idx);
			QR_MeshCut_FreePiece (&tmp_kept);
			QR_MeshCut_FreePiece (&tmp_det);
			continue;
		}
		const Vec3     c = ComputePosedPieceCentroidWorld (tmp_det, req.mats12, nb);
		const float    d2 = req.hit_pos_world_qu ? LenSq3 (Sub3 (c, hit_p)) : 0.0f;
		const uint32_t tie = HashTieBreakU32 (req.cut_seed ^ (cut_idx * 0x9E3779B9u));
		ranked.push_back ({cut_idx, d2, tie});
		QR_MeshCut_FreePiece (&tmp_kept);
		QR_MeshCut_FreePiece (&tmp_det);
	}
	std::sort (ranked.begin (), ranked.end (), [] (const RankedSeverItem &a, const RankedSeverItem &b) {
		return (std::fabs (a.d2 - b.d2) > 1e-3f) ? (a.d2 < b.d2) : (a.tie < b.tie);
	});
	return ranked;
}

static uint32_t ExecuteRankedPresetSeverCuts (const qr_cut_sever_req_t &req, const std::vector<RankedSeverItem> &ranked,
                                              uint32_t target_n, qr_cut_piece_t &cur_body, qr_cut_piece_t *out_limbs,
                                              uint64_t &io_severed_mask, uint64_t &io_exhausted_mask)
{
	const Vec3 body_ref_c = ComputePieceRefAreaCentroid (cur_body);
	uint32_t   out_n = 0u;
	for (const RankedSeverItem &rc : ranked)
	{
		if (out_n >= target_n)
			break;
		qr_cut_piece_t        next_body {}, det {};
		const BoundedSliceReq sreq {req.rig, &cur_body, &req.preset->cuts[rc.id], &body_ref_c, true, req.meat_uv_box};
		BoundedSliceOut       sout {&next_body, &det};
		if (!SlicePieceByBoundedPlaneInternal (sreq, sout) || CountSurfaceTriangles (next_body) < 12u ||
		    CountSurfaceTriangles (det) == 0u)
		{
			if (rc.id < 64u)
				io_exhausted_mask |= (1ull << rc.id);
			QR_MeshCut_FreePiece (&next_body);
			QR_MeshCut_FreePiece (&det);
			continue;
		}
		QR_MeshCut_FreePiece (&cur_body);
		cur_body = next_body;
		det.root_part = 1;
		out_limbs[out_n++] = det;
		if (rc.id < 64u)
			io_severed_mask |= (1ull << rc.id);
	}
	return out_n;
}

static void ResetSeverWeaponsOut (qr_cut_sever_out_t *out, int wcount)
{
	if (out->weapons)
		QR_MeshCut_FreePieces (out->weapons, static_cast<uint32_t> (wcount));
	if (out->weapon_count)
		*out->weapon_count = 0;
}

static bool IsValidPresetSeverNArgs (const qr_cut_sever_req_t *req, const qr_cut_sever_out_t *out)
{
	return req && req->src_body && req->preset && out->body && out->limbs && req->preset->num_cuts > 0u &&
	       req->max_sever > 0 && out->max_limbs > 0u;
}

int QR_MeshCut_ApplyPresetSeverN (const qr_cut_sever_req_t *req, qr_cut_sever_out_t *out)
{
	if (!out)
		return 0;
	InitSeverOutputs (out);
	if (!IsValidPresetSeverNArgs (req, out))
		return 0;

	qr_cut_piece_t clean_body {};
	CopyPieceFull (*req->src_body, clean_body);
	const int wcount = req->extract_weapons
	                       ? QR_MeshCut_ApplyPresetWeapons (req->rig, req->preset, &clean_body, req->meat_uv_box,
	                                                        out->weapons, out->max_weapons, nullptr)
	                       : 0;
	if (out->weapon_count)
		*out->weapon_count = wcount;

	const std::vector<uint32_t> cand_indices = CollectEligibleSeverCuts (req->preset, req->skip_mask);
	if (cand_indices.empty ())
	{
		ResetSeverWeaponsOut (out, wcount);
		QR_MeshCut_FreePiece (&clean_body);
		return 0;
	}

	uint64_t                           severed_mask = 0ull, exhausted_mask = 0ull;
	const std::vector<RankedSeverItem> ranked = RankPresetSeverCuts (*req, clean_body, cand_indices, exhausted_mask);

	qr_cut_piece_t cur_body {};
	CopyPieceFull (clean_body, cur_body);
	const uint32_t target_n = std::min<uint32_t> (static_cast<uint32_t> (req->max_sever), out->max_limbs);
	const uint32_t out_n =
	    ExecuteRankedPresetSeverCuts (*req, ranked, target_n, cur_body, out->limbs, severed_mask, exhausted_mask);
	if (out->exhausted_mask)
		*out->exhausted_mask = exhausted_mask;
	if (out->severed_cut_mask)
		*out->severed_cut_mask = severed_mask;
	if (out_n == 0u)
	{
		QR_MeshCut_FreePiece (&cur_body);
		QR_MeshCut_FreePiece (&clean_body);
		ResetSeverWeaponsOut (out, wcount);
		return 0;
	}
	if (out->disabled_part_mask)
		*out->disabled_part_mask = ComputeRemovedPartMask (req->rig, clean_body, cur_body);
	QR_MeshCut_FreePiece (&clean_body);
	*out->body = cur_body;
	out->body->root_part = 0;
	return static_cast<int> (out_n);
}

static float ComputePartSubtreeMinDistSq (const qr_rig_t *rig, int p, const float *world_mats12,
                                          const float *hit_pos_world_qu, const Vec3 &hit_p)
{
	if (!hit_pos_world_qu || p < 0 || static_cast<uint32_t> (p) >= rig->num_parts)
		return 0.0f;
	float          min_d2 = 1e30f;
	const uint64_t sub_mask =
	    rig->parts[p].subtree_part_mask | ((p < 64) ? (1ull << static_cast<uint32_t> (p)) : 0ull);
	for (uint32_t q = 1u; q < rig->num_parts && q < 64u; q++)
	{
		if ((sub_mask & (1ull << q)) == 0ull)
			continue;
		const uint32_t b = rig->parts[q].bone_index;
		Vec3           bpos {};
		if (world_mats12 && b < rig->num_bones)
		{
			const float *m = world_mats12 + static_cast<size_t> (b) * 12u;
			bpos = {m[3], m[7], m[11]};
		}
		else if (b < rig->num_bones)
		{
			bpos = {rig->bones[b].bind_pos[0], rig->bones[b].bind_pos[1], rig->bones[b].bind_pos[2]};
		}
		min_d2 = std::min (min_d2, LenSq3 (Sub3 (bpos, hit_p)));
	}
	return min_d2;
}

static std::vector<RankedSeverItem> RankRigRootSeverParts (const qr_cut_sever_req_t &req)
{
	std::vector<int> all_roots;
	CollectRigRootSeverableParts (req.rig, all_roots);
	const Vec3 hit_p = req.hit_pos_world_qu
	                       ? Vec3 {req.hit_pos_world_qu[0], req.hit_pos_world_qu[1], req.hit_pos_world_qu[2]}
	                       : Vec3 {};
	std::vector<RankedSeverItem> ranked;
	ranked.reserve (all_roots.size ());
	for (int p : all_roots)
	{
		if (p >= 0 && p < 64 && (req.skip_mask & (1ull << static_cast<uint32_t> (p))) != 0ull)
			continue;
		const float    min_d2 = ComputePartSubtreeMinDistSq (req.rig, p, req.mats12, req.hit_pos_world_qu, hit_p);
		const uint32_t tie = HashTieBreakU32 (req.cut_seed ^ (static_cast<uint32_t> (p) * 0x9E3779B9u));
		ranked.push_back ({static_cast<uint32_t> (p), min_d2, tie});
	}
	std::sort (ranked.begin (), ranked.end (), [] (const RankedSeverItem &a, const RankedSeverItem &b) {
		return (std::fabs (a.d2 - b.d2) > 1e-3f) ? (a.d2 < b.d2) : (a.tie < b.tie);
	});
	return ranked;
}

static uint32_t ExecuteRankedRigPartCuts (const qr_cut_sever_req_t &req, const std::vector<RankedSeverItem> &ranked,
                                          uint32_t target_n, qr_cut_piece_t &cur_body, qr_cut_piece_t *out_limbs,
                                          uint64_t &out_disabled_mask, uint64_t &out_exhausted_mask)
{
	uint32_t out_n = 0u;
	for (const RankedSeverItem &rp : ranked)
	{
		if (out_n >= target_n)
			break;
		const int      pidx = static_cast<int> (rp.id);
		qr_cut_piece_t next_body {}, limb {};
		if (!QR_MeshCut_SeverPieceByPart (req.rig, &cur_body, pidx, req.meat_uv_box, &next_body, &limb) ||
		    CountSurfaceTriangles (next_body) < 12u || CountSurfaceTriangles (limb) == 0u)
		{
			if (pidx > 0 && pidx < 64)
				out_exhausted_mask |= (req.rig->parts[pidx].subtree_part_mask | (1ull << pidx));
			QR_MeshCut_FreePiece (&next_body);
			QR_MeshCut_FreePiece (&limb);
			continue;
		}
		QR_MeshCut_FreePiece (&cur_body);
		cur_body = next_body;
		out_disabled_mask |= req.rig->parts[pidx].subtree_part_mask;
		out_limbs[out_n++] = limb;
	}
	return out_n;
}

int QR_MeshCut_SeverClosestRigParts (const qr_cut_sever_req_t *req, qr_cut_sever_out_t *out)
{
	if (!out)
		return 0;
	InitSeverOutputs (out);
	if (!req || !req->rig || !req->src_body || !out->body || !out->limbs || req->max_sever <= 0 ||
	    out->max_limbs == 0u)
		return 0;

	const std::vector<RankedSeverItem> ranked = RankRigRootSeverParts (*req);
	if (ranked.empty ())
		return 0;

	qr_cut_piece_t cur_body {};
	CopyPieceFull (*req->src_body, cur_body);
	uint64_t       disabled_mask = 0ull, exhausted_mask = 0ull;
	const uint32_t target_n = std::min<uint32_t> (static_cast<uint32_t> (req->max_sever), out->max_limbs);
	const uint32_t out_n =
	    ExecuteRankedRigPartCuts (*req, ranked, target_n, cur_body, out->limbs, disabled_mask, exhausted_mask);

	if (out->exhausted_mask)
		*out->exhausted_mask = (exhausted_mask & ~1ull);
	if (out_n == 0u)
	{
		QR_MeshCut_FreePiece (&cur_body);
		return 0;
	}
	if (out->disabled_part_mask)
		*out->disabled_part_mask = (disabled_mask & ~1ull);
	*out->body = cur_body;
	out->body->root_part = 0;
	return static_cast<int> (out_n);
}

int QR_MeshCut_DismemberPiece (const qr_rig_t *rig, const qr_cut_piece_t *src_torso, const float meat_uv_box[4],
                               qr_cut_piece_t *out_pieces, uint32_t max_pieces)
{
	return QR_MeshCut_DismemberPieceZone (rig, src_torso, QR_DISMEMBER_FULL, meat_uv_box, out_pieces, max_pieces);
}

int QR_MeshCut_DismemberFullBody (const qr_cut_mesh_in_t *in, qr_cut_piece_t *out_pieces, uint32_t max_pieces)
{
	if (!in || !in->rig || !out_pieces || max_pieces == 0u)
		return 0;

	qr_cut_piece_t torso {};
	if (!QR_MeshCut_BuildInitialPiece (in, &torso))
		return 0;
	const int count = QR_MeshCut_DismemberPiece (in->rig, &torso, in->meat_uv_box, out_pieces, max_pieces);
	QR_MeshCut_FreePiece (&torso);
	return count;
}

void QR_MeshCut_FinalizePieceBounds (const qr_rig_t *rig, const float *bone_world_mats12, qr_cut_piece_t *piece)
{
	if (!piece)
		return;
	const uint32_t    nb = rig ? std::max<uint32_t> (1u, rig->num_bones) : 1u;
	std::vector<Vec3> pts;
	for (uint32_t s = 0u; s < piece->num_surfaces; s++)
		AppendSampledPoints (piece->surfaces[s], bone_world_mats12, nb, pts);
	AppendSampledPoints (piece->meat_cap, bone_world_mats12, nb, pts);
	if (pts.empty ())
		return;

	Vec3 minp {1e30f, 1e30f, 1e30f}, maxp {-1e30f, -1e30f, -1e30f};
	Vec3 sum {};
	for (const Vec3 &p : pts)
	{
		sum = Add3 (sum, p);
		minp.x = std::min (minp.x, p.x);
		minp.y = std::min (minp.y, p.y);
		minp.z = std::min (minp.z, p.z);
		maxp.x = std::max (maxp.x, p.x);
		maxp.y = std::max (maxp.y, p.y);
		maxp.z = std::max (maxp.z, p.z);
	}
	const float inv = 1.0f / static_cast<float> (pts.size ());
	const Vec3  com {sum.x * inv, sum.y * inv, sum.z * inv};
	piece->bind_com_qu[0] = com.x;
	piece->bind_com_qu[1] = com.y;
	piece->bind_com_qu[2] = com.z;
	piece->half_extents_qu[0] = std::max (2.0f, 0.5f * (maxp.x - minp.x));
	piece->half_extents_qu[1] = std::max (2.0f, 0.5f * (maxp.y - minp.y));
	piece->half_extents_qu[2] = std::max (2.0f, 0.5f * (maxp.z - minp.z));

	const size_t step = std::max<size_t> (1u, pts.size () / QR_CUT_MAX_HULL_POINTS);
	piece->num_hull_pts = 0u;
	for (size_t i = 0u; i < pts.size () && piece->num_hull_pts < QR_CUT_MAX_HULL_POINTS; i += step)
	{
		const uint32_t k = piece->num_hull_pts++;
		piece->hull_pts_local_qu[k * 3u + 0u] = pts[i].x - com.x;
		piece->hull_pts_local_qu[k * 3u + 1u] = pts[i].y - com.y;
		piece->hull_pts_local_qu[k * 3u + 2u] = pts[i].z - com.z;
	}
}

void QR_MeshCut_EvalSurface (const qr_cut_surface_t *surf, const float *bone_world_mats12, uint32_t num_bones,
                             const float *inv_root_mat12, QrVertex *out_verts)
{
	if (!surf || !out_verts || !bone_world_mats12 || num_bones == 0u)
		return;
	for (uint32_t v = 0u; v < surf->num_verts; v++)
	{
		const qr_cut_vert_t  &src = surf->verts[v];
		const qr_vert_skin_t &sk = src.skin;
		float                 wp[3] {}, wn[3] {};
		for (int k = 0; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
		{
			const float w = sk.weight[k];
			if (w <= 0.0f)
				continue;
			const uint32_t b = std::min<uint32_t> (sk.bone_idx[k], num_bones - 1u);
			const float   *m = bone_world_mats12 + static_cast<size_t> (b) * 12u;
			float          tp[3] {}, tn[3] {};
			TransformPointMat12 (m, sk.bind_pos, tp);
			TransformDirMat12 (m, sk.bind_normal, tn);
			for (int a = 0; a < 3; a++)
			{
				wp[a] += tp[a] * w;
				wn[a] += tn[a] * w;
			}
		}

		float lp[3] {wp[0], wp[1], wp[2]}, ln[3] {wn[0], wn[1], wn[2]};
		if (inv_root_mat12)
		{
			TransformPointMat12 (inv_root_mat12, wp, lp);
			TransformDirMat12 (inv_root_mat12, wn, ln);
		}
		const Vec3 nrm = Norm3 ({ln[0], ln[1], ln[2]}, {0.0f, 0.0f, 1.0f});
		QrVertex  &dst = out_verts[v];
		dst.position[0] = lp[0];
		dst.position[1] = lp[1];
		dst.position[2] = lp[2];
		dst.normal[0] = nrm.x;
		dst.normal[1] = nrm.y;
		dst.normal[2] = nrm.z;
		dst.texCoord[0] = src.uv[0];
		dst.texCoord[1] = src.uv[1];
		dst.packedColor = src.color;
		dst.cluster = 0;
		dst.lightStyles = 0u;
	}
}

void QR_MeshCut_FreePiece (qr_cut_piece_t *piece)
{
	if (!piece)
		return;
	if (piece->surfaces)
	{
		for (uint32_t s = 0u; s < piece->num_surfaces; s++)
		{
			std::free (piece->surfaces[s].verts);
			std::free (piece->surfaces[s].indices);
		}
		std::free (piece->surfaces);
	}
	std::free (piece->meat_cap.verts);
	std::free (piece->meat_cap.indices);
	*piece = {};
}

void QR_MeshCut_FreePieces (qr_cut_piece_t *pieces, uint32_t count)
{
	if (!pieces)
		return;
	for (uint32_t i = 0u; i < count; i++)
		QR_MeshCut_FreePiece (&pieces[i]);
}
