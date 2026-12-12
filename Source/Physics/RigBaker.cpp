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

#include <qray/rig_baker.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace
{

struct Vec3
{
	float x = 0.0f;
	float y = 0.0f;
	float z = 0.0f;

	Vec3 operator+ (const Vec3 &r) const { return {x + r.x, y + r.y, z + r.z}; }
	Vec3 operator- (const Vec3 &r) const { return {x - r.x, y - r.y, z - r.z}; }
	Vec3 operator* (float s) const { return {x * s, y * s, z * s}; }
};

float Dot (const Vec3 &a, const Vec3 &b)
{
	return a.x * b.x + a.y * b.y + a.z * b.z;
}

float LenSq (const Vec3 &a)
{
	return Dot (a, a);
}

Vec3 MinVec3 (const Vec3 &a, const Vec3 &b)
{
	return {std::min (a.x, b.x), std::min (a.y, b.y), std::min (a.z, b.z)};
}

Vec3 MaxVec3 (const Vec3 &a, const Vec3 &b)
{
	return {std::max (a.x, b.x), std::max (a.y, b.y), std::max (a.z, b.z)};
}

struct Quat
{
	float x = 0.0f;
	float y = 0.0f;
	float z = 0.0f;
	float w = 1.0f;
};

struct RigidSE3
{
	float mat[12] {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
};

Vec3 TransformPoint (const RigidSE3 &tf, const Vec3 &p)
{
	return {
		tf.mat[0] * p.x + tf.mat[1] * p.y + tf.mat[2] * p.z + tf.mat[3],
		tf.mat[4] * p.x + tf.mat[5] * p.y + tf.mat[6] * p.z + tf.mat[7],
		tf.mat[8] * p.x + tf.mat[9] * p.y + tf.mat[10] * p.z + tf.mat[11],
	};
}

RigidSE3 ComposeFromRotTrans (const float r9[9], const Vec3 &t)
{
	RigidSE3 out;
	out.mat[0] = r9[0];
	out.mat[1] = r9[1];
	out.mat[2] = r9[2];
	out.mat[3] = t.x;
	out.mat[4] = r9[3];
	out.mat[5] = r9[4];
	out.mat[6] = r9[5];
	out.mat[7] = t.y;
	out.mat[8] = r9[6];
	out.mat[9] = r9[7];
	out.mat[10] = r9[8];
	out.mat[11] = t.z;
	return out;
}

void QuatToRot3x3 (const Quat &q, float r9[9])
{
	const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
	const float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
	const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;

	r9[0] = 1.0f - 2.0f * (yy + zz);
	r9[1] = 2.0f * (xy - wz);
	r9[2] = 2.0f * (xz + wy);
	r9[3] = 2.0f * (xy + wz);
	r9[4] = 1.0f - 2.0f * (xx + zz);
	r9[5] = 2.0f * (yz - wx);
	r9[6] = 2.0f * (xz - wy);
	r9[7] = 2.0f * (yz + wx);
	r9[8] = 1.0f - 2.0f * (xx + yy);
}

void ApplyJacobiRotation4x4 (double a[4][4], double v[4][4], int p, int q)
{
	const double apq = a[p][q];
	if (std::fabs (apq) <= 1e-12)
		return;
	const double tau = (a[q][q] - a[p][p]) / (2.0 * apq);
	const double t = (tau >= 0.0) ? (1.0 / (tau + std::sqrt (1.0 + tau * tau)))
	                              : (-1.0 / (-tau + std::sqrt (1.0 + tau * tau)));
	const double c = 1.0 / std::sqrt (1.0 + t * t);
	const double s = t * c;

	a[p][p] -= t * apq;
	a[q][q] += t * apq;
	a[p][q] = a[q][p] = 0.0;

	for (int k = 0; k < 4; k++)
	{
		if (k != p && k != q)
		{
			const double akp = a[k][p], akq = a[k][q];
			a[k][p] = a[p][k] = c * akp - s * akq;
			a[k][q] = a[q][k] = s * akp + c * akq;
		}
		const double vkp = v[k][p], vkq = v[k][q];
		v[k][p] = c * vkp - s * vkq;
		v[k][q] = s * vkp + c * vkq;
	}
}

void JacobiMaxEig4x4 (double a[4][4], double v[4][4])
{
	for (int r = 0; r < 4; r++)
		for (int c = 0; c < 4; c++)
			v[r][c] = (r == c) ? 1.0 : 0.0;

	for (int sweep = 0; sweep < 20; sweep++)
	{
		for (int p = 0; p < 3; p++)
		{
			for (int q = p + 1; q < 4; q++)
				ApplyJacobiRotation4x4 (a, v, p, q);
		}
	}
}

void BuildKabschQuaternionMatrix (const double s[3][3], double nmat[4][4])
{
	nmat[0][0] = s[0][0] + s[1][1] + s[2][2];
	nmat[1][1] = s[0][0] - s[1][1] - s[2][2];
	nmat[2][2] = -s[0][0] + s[1][1] - s[2][2];
	nmat[3][3] = -s[0][0] - s[1][1] + s[2][2];
	nmat[0][1] = nmat[1][0] = s[1][2] - s[2][1];
	nmat[0][2] = nmat[2][0] = s[2][0] - s[0][2];
	nmat[0][3] = nmat[3][0] = s[0][1] - s[1][0];
	nmat[1][2] = nmat[2][1] = s[0][1] + s[1][0];
	nmat[1][3] = nmat[3][1] = s[2][0] + s[0][2];
	nmat[2][3] = nmat[3][2] = s[1][2] + s[2][1];
}

RigidSE3 SolveWeightedKabsch (const std::vector<Vec3> &src, const std::vector<Vec3> &dst,
                              const std::vector<float> &weights)
{
	Vec3   p_bar {}, q_bar {};
	double w_sum = 0.0;

	for (size_t i = 0u; i < src.size (); i++)
	{
		const double w = static_cast<double> (weights[i]);
		if (w <= 1e-9)
			continue;
		p_bar = p_bar + src[i] * static_cast<float> (w);
		q_bar = q_bar + dst[i] * static_cast<float> (w);
		w_sum += w;
	}
	if (w_sum <= 1e-8)
		return {};

	const float inv_w = static_cast<float> (1.0 / w_sum);
	p_bar = p_bar * inv_w;
	q_bar = q_bar * inv_w;

	double s[3][3] {};
	for (size_t i = 0u; i < src.size (); i++)
	{
		const double w = static_cast<double> (weights[i]);
		if (w <= 1e-9)
			continue;
		const Vec3   dp = src[i] - p_bar;
		const Vec3   dq = dst[i] - q_bar;
		const double pa[3] = {dp.x, dp.y, dp.z};
		const double qa[3] = {dq.x, dq.y, dq.z};
		for (int a = 0; a < 3; a++)
			for (int b = 0; b < 3; b++)
				s[a][b] += w * pa[a] * qa[b];
	}

	double nmat[4][4] {}, eigvec[4][4] {};
	BuildKabschQuaternionMatrix (s, nmat);
	JacobiMaxEig4x4 (nmat, eigvec);
	int best_col = 0;
	for (int c = 1; c < 4; c++)
	{
		if (nmat[c][c] > nmat[best_col][best_col])
			best_col = c;
	}

	const Quat q_opt {
		static_cast<float> (eigvec[1][best_col]),
		static_cast<float> (eigvec[2][best_col]),
		static_cast<float> (eigvec[3][best_col]),
		static_cast<float> (eigvec[0][best_col]),
	};
	float r9[9] {};
	QuatToRot3x3 (q_opt, r9);
	const Vec3 rp {
		r9[0] * p_bar.x + r9[1] * p_bar.y + r9[2] * p_bar.z,
		r9[3] * p_bar.x + r9[4] * p_bar.y + r9[5] * p_bar.z,
		r9[6] * p_bar.x + r9[7] * p_bar.y + r9[8] * p_bar.z,
	};
	return ComposeFromRotTrans (r9, q_bar - rp);
}

std::string NormalizeLower (std::string s)
{
	for (char &ch : s)
	{
		if (ch == '\\')
			ch = '/';
		else
			ch = static_cast<char> (std::tolower (static_cast<unsigned char> (ch)));
	}
	return s;
}

bool StrContainsCI (const std::string &hay, const char *needle)
{
	return NormalizeLower (hay).find (NormalizeLower (needle)) != std::string::npos;
}

bool ContainsAnyCI (const std::string &hay, const std::initializer_list<const char *> &kws)
{
	const std::string low = NormalizeLower (hay);
	for (const char *kw : kws)
	{
		if (low.find (kw) != std::string::npos)
			return true;
	}
	return false;
}

bool IsFlashJointName (const std::string &name)
{
	if (StrContainsCI (name, "backweapon"))
		return false;
	return ContainsAnyCI (name, {"flame", "muzzle", "flash", "bolt_"});
}

bool IsWeaponJointName (const std::string &name)
{
	if (StrContainsCI (name, "backweapon") || IsFlashJointName (name))
		return false;
	return ContainsAnyCI (name, {"gun", "chainsaw", "sword", "axe", "hammer", "mallet", "mace", "spear", "lance",
	                             "halberd", "blaster", "rifle", "shotgun", "weapon"});
}

enum class CompRole : uint8_t
{
	kBody = 0,
	kFlash,
	kWeapon,
};

struct MeshCompInfo
{
	std::vector<uint32_t> verts;
	Vec3                  bmin {1e30f, 1e30f, 1e30f};
	Vec3                  bmax {-1e30f, -1e30f, -1e30f};
	Vec3                  cent {};
	float                 span = 0.0f;
	float                 max_rel_jump = 0.0f;
	CompRole              role = CompRole::kBody;
};

struct WeldedMesh
{
	uint32_t                           num_welded = 0u;
	std::vector<uint32_t>              vbo_to_welded;
	std::vector<Vec3>                  pose_pos; /* [num_poses * num_welded] */
	std::vector<std::vector<uint32_t>> adj;
	std::vector<MeshCompInfo>          comps;
};

struct RigSolution
{
	uint32_t                            num_bones = 0u;
	uint32_t                            f_ref = 0u;
	std::vector<std::string>            bone_names;
	std::vector<int>                    parents;
	std::vector<std::array<uint8_t, 4>> w_idx;
	std::vector<std::array<float, 4>>   w_val;
	std::vector<Vec3>                   bind_pos;
	std::vector<RigidSE3>               bone_xforms; /* [num_poses * num_bones], delta from f_ref */
};

Vec3 GetMeshVertPos (const qr_rig_bake_mesh_t &m, uint32_t f, uint32_t v)
{
	const size_t idx = (static_cast<size_t> (f) * m.num_verts + v) * 3u;
	return {
		m.pose_positions_xyz[idx + 0u],
		m.pose_positions_xyz[idx + 1u],
		m.pose_positions_xyz[idx + 2u],
	};
}

uint32_t SelectReferenceBindPose (const qr_rig_bake_mesh_t &m)
{
	if (m.force_ref_pose >= 0 && static_cast<uint32_t> (m.force_ref_pose) < m.num_poses)
		return static_cast<uint32_t> (m.force_ref_pose);
	if (!m.pose_names)
		return 0u;

	const char *const kPref[] = {"hover", "stand", "idle", "mfstand", "wrthfrme", "eelswim", "scredy", "wait"};
	for (const char *kw : kPref)
	{
		for (uint32_t f = 0u; f < m.num_poses; f++)
		{
			const char *pname = m.pose_names[f] ? m.pose_names[f] : "";
			const std::string low = NormalizeLower (pname);
			if (low.find (kw) != std::string::npos && !QR_Rig_IsDeathFrameName (pname))
				return f;
		}
	}
	for (uint32_t f = 0u; f < m.num_poses; f++)
	{
		const char *pname = m.pose_names[f] ? m.pose_names[f] : "";
		if (!QR_Rig_IsDeathFrameName (pname))
			return f;
	}
	return 0u;
}

void BuildWeldedAdjacency (const qr_rig_bake_mesh_t &m, WeldedMesh &wm)
{
	wm.adj.assign (wm.num_welded, {});
	for (uint32_t si = 0u; si < m.num_surfaces; si++)
	{
		const qr_rig_bake_surface_t &s = m.surfaces[si];
		if (!s.indices)
			continue;
		for (uint32_t i = 0u; i + 2u < s.num_indices; i += 3u)
		{
			if (s.indices[i + 0u] >= s.num_verts || s.indices[i + 1u] >= s.num_verts ||
			    s.indices[i + 2u] >= s.num_verts)
				continue;
			const uint32_t w[3] = {
				wm.vbo_to_welded[s.first_vert + s.indices[i + 0u]],
				wm.vbo_to_welded[s.first_vert + s.indices[i + 1u]],
				wm.vbo_to_welded[s.first_vert + s.indices[i + 2u]],
			};
			for (int e = 0; e < 3; e++)
			{
				const uint32_t a = w[e], b = w[(e + 1) % 3];
				if (a != b)
				{
					wm.adj[a].push_back (b);
					wm.adj[b].push_back (a);
				}
			}
		}
	}
	for (auto &lst : wm.adj)
	{
		std::sort (lst.begin (), lst.end ());
		lst.erase (std::unique (lst.begin (), lst.end ()), lst.end ());
	}
}

Vec3 ComputeSubsetCentroidAtPose (const WeldedMesh &wm, uint32_t f, const std::vector<uint32_t> &verts)
{
	if (verts.empty ())
		return {};
	Vec3         sum {};
	const size_t base = static_cast<size_t> (f) * wm.num_welded;
	for (uint32_t u : verts)
		sum = sum + wm.pose_pos[base + u];
	return sum * (1.0f / static_cast<float> (verts.size ()));
}

void ExtractConnectedComponents (const qr_rig_bake_mesh_t &m, uint32_t f_ref, WeldedMesh &wm)
{
	const uint32_t            nu = wm.num_welded;
	std::vector<int>          visited (nu, -1);
	std::vector<MeshCompInfo> raw_comps;

	for (uint32_t i = 0u; i < nu; i++)
	{
		if (visited[i] >= 0)
			continue;
		MeshCompInfo ci;
		ci.verts.push_back (i);
		visited[i] = 1;
		for (size_t h = 0u; h < ci.verts.size (); h++)
		{
			for (uint32_t nb : wm.adj[ci.verts[h]])
			{
				if (visited[nb] < 0)
				{
					visited[nb] = 1;
					ci.verts.push_back (nb);
				}
			}
		}
		raw_comps.push_back (std::move (ci));
	}
	if (raw_comps.empty ())
		return;

	std::sort (raw_comps.begin (), raw_comps.end (),
	           [] (const MeshCompInfo &a, const MeshCompInfo &b) { return a.verts.size () > b.verts.size (); });

	const size_t ref_base = static_cast<size_t> (f_ref) * nu;
	const Vec3   main_ref_c = ComputeSubsetCentroidAtPose (wm, f_ref, raw_comps[0].verts);

	for (size_t ci = 0u; ci < raw_comps.size (); ci++)
	{
		MeshCompInfo &c = raw_comps[ci];
		for (uint32_t u : c.verts)
		{
			const Vec3 &p = wm.pose_pos[ref_base + u];
			c.bmin = MinVec3 (c.bmin, p);
			c.bmax = MaxVec3 (c.bmax, p);
			c.cent = c.cent + p;
		}
		c.cent = c.cent * (1.0f / static_cast<float> (c.verts.size ()));
		c.span = std::sqrt (LenSq (c.bmax - c.bmin));

		if (ci > 0u)
		{
			const Vec3     rel0 = c.cent - main_ref_c;
			const uint32_t step = std::max (1u, m.num_poses / 24u);
			for (uint32_t f = 0u; f < m.num_poses; f += step)
			{
				const Vec3 relf = ComputeSubsetCentroidAtPose (wm, f, c.verts) -
				                  ComputeSubsetCentroidAtPose (wm, f, raw_comps[0].verts);
				c.max_rel_jump = std::max (c.max_rel_jump, std::sqrt (LenSq (relf - rel0)));
			}
		}
	}
	wm.comps = std::move (raw_comps);
}

WeldedMesh BuildWeldedMesh (const qr_rig_bake_mesh_t &m, uint32_t f_ref)
{
	WeldedMesh                                          wm;
	const uint32_t                                      nv = m.num_verts;
	std::vector<uint32_t>                               welded_rep;
	std::unordered_map<uint64_t, std::vector<uint32_t>> grid;
	wm.vbo_to_welded.resize (nv, 0u);

	for (uint32_t v = 0u; v < nv; v++)
	{
		const Vec3     p = GetMeshVertPos (m, f_ref, v);
		const uint64_t qx = static_cast<uint64_t> (static_cast<int64_t> (std::llround (p.x * 16.0f)));
		const uint64_t qy = static_cast<uint64_t> (static_cast<int64_t> (std::llround (p.y * 16.0f)));
		const uint64_t qz = static_cast<uint64_t> (static_cast<int64_t> (std::llround (p.z * 16.0f)));
		const uint64_t key = (qx * 73856093ull) ^ (qy * 19349663ull) ^ (qz * 83492791ull);

		uint32_t found = UINT32_MAX;
		for (uint32_t cand : grid[key])
		{
			if (LenSq (GetMeshVertPos (m, f_ref, welded_rep[cand]) - p) < 0.0036f)
			{
				found = cand;
				break;
			}
		}
		if (found == UINT32_MAX)
		{
			found = static_cast<uint32_t> (welded_rep.size ());
			welded_rep.push_back (v);
			grid[key].push_back (found);
		}
		wm.vbo_to_welded[v] = found;
	}

	wm.num_welded = static_cast<uint32_t> (welded_rep.size ());
	wm.pose_pos.resize (static_cast<size_t> (m.num_poses) * wm.num_welded);
	for (uint32_t f = 0u; f < m.num_poses; f++)
	{
		for (uint32_t u = 0u; u < wm.num_welded; u++)
			wm.pose_pos[static_cast<size_t> (f) * wm.num_welded + u] = GetMeshVertPos (m, f, welded_rep[u]);
	}
	BuildWeldedAdjacency (m, wm);
	ExtractConnectedComponents (m, f_ref, wm);
	return wm;
}

qr_rig_archetype_t ResolveAutoArchetype (qr_rig_archetype_t req, const Vec3 &span)
{
	if (req != QR_RIG_ARCHETYPE_AUTO)
		return req;
	if (span.x > 2.2f * span.z && span.x > 2.0f * span.y)
		return QR_RIG_ARCHETYPE_SERPENT;
	if (span.x > 1.35f * span.z && span.z >= 0.45f * span.x)
		return QR_RIG_ARCHETYPE_QUADRUPED;
	return QR_RIG_ARCHETYPE_BIPED;
}

bool HasMirrorTwinComponent (const std::vector<MeshCompInfo> &comps, size_t idx, float mid_y, float span_y, float span_z)
{
	const MeshCompInfo &c = comps[idx];
	for (size_t j = 1u; j < comps.size (); j++)
	{
		if (j == idx)
			continue;
		const MeshCompInfo &o = comps[j];
		const float         sym_y = std::fabs ((c.cent.y - mid_y) + (o.cent.y - mid_y));
		const float         dz = std::fabs (c.cent.z - o.cent.z);
		const float         ratio =
		    static_cast<float> (c.verts.size ()) / static_cast<float> (std::max<size_t> (1u, o.verts.size ()));
		if (sym_y < 0.22f * span_y && dz < 0.22f * span_z && ratio >= 0.5f && ratio <= 2.0f)
			return true;
	}
	return false;
}

bool LeavesBothBipedArmsIfRemoved (const WeldedMesh &wm, uint32_t f_ref, size_t drop_ci)
{
	const MeshCompInfo &mc = wm.comps[0];
	const float         mid_y = 0.5f * (mc.bmin.y + mc.bmax.y);
	const float         sy = std::max (1.0f, mc.bmax.y - mc.bmin.y);
	const float         sz = std::max (1.0f, mc.bmax.z - mc.bmin.z);
	const size_t        base = static_cast<size_t> (f_ref) * wm.num_welded;
	int                 left_n = 0, right_n = 0;

	for (size_t ci = 0u; ci < wm.comps.size (); ci++)
	{
		if (ci == drop_ci || wm.comps[ci].role != CompRole::kBody)
			continue;
		for (uint32_t u : wm.comps[ci].verts)
		{
			const Vec3 &p = wm.pose_pos[base + u];
			if (p.z < mc.bmin.z + 0.42f * sz)
				continue;
			if (p.y > mid_y + 0.16f * sy)
				left_n++;
			else if (p.y < mid_y - 0.16f * sy)
				right_n++;
		}
	}
	return left_n >= 6 && right_n >= 6;
}

bool IsCompStrictlyInsideBounds (const MeshCompInfo &c, const MeshCompInfo &mc)
{
	return (c.bmin.x > mc.bmin.x && c.bmax.x < mc.bmax.x) && (c.bmin.y > mc.bmin.y && c.bmax.y < mc.bmax.y) &&
	       (c.bmin.z > mc.bmin.z && c.bmax.z < mc.bmax.z);
}

bool IsFlashComponentCandidate (const WeldedMesh &wm, size_t ci, float mid_y, float sy, float sz)
{
	const MeshCompInfo &c = wm.comps[ci];
	if (!IsCompStrictlyInsideBounds (c, wm.comps[0]))
		return false;
	if (c.verts.size () > 18u || c.span >= 10.0f || c.max_rel_jump <= 6.0f)
		return false;
	return !HasMirrorTwinComponent (wm.comps, ci, mid_y, sy, sz);
}

bool IsCenteredSymmetricComp (const MeshCompInfo &c, const MeshCompInfo &mc, float mid_y, float sy)
{
	const float comp_wy = std::max (1.0f, c.bmax.y - c.bmin.y);
	if (std::fabs (c.cent.y - mid_y) >= 0.16f * sy)
		return false;
	if (std::fabs ((c.bmin.y - mid_y) + (c.bmax.y - mid_y)) >= 0.25f * comp_wy)
		return false;
	return c.bmax.x <= mc.bmax.x + 8.0f;
}

bool IsLateralOrProtrudingWeaponComp (const MeshCompInfo &c, const MeshCompInfo &mc, float mid_y, float sy)
{
	const float comp_wy = std::max (1.0f, c.bmax.y - c.bmin.y);
	if (std::fabs (c.cent.y - mid_y) > 0.22f * sy || c.bmax.x > mc.bmax.x + 8.0f)
		return true;
	return c.bmin.z < mc.bmin.z - 8.0f && comp_wy < 0.35f * sy;
}

bool IsWeaponComponentCandidate (uint32_t f_ref, qr_rig_archetype_t arch, const WeldedMesh &wm, size_t ci, float mid_y,
                                 float sy, float sz)
{
	if (arch != QR_RIG_ARCHETYPE_BIPED && arch != QR_RIG_ARCHETYPE_FLYER)
		return false;
	const MeshCompInfo &c = wm.comps[ci];
	if (c.verts.size () < 4u || c.verts.size () > wm.num_welded * 42u / 100u || c.span < 12.0f)
		return false;
	if (HasMirrorTwinComponent (wm.comps, ci, mid_y, sy, sz) || IsCenteredSymmetricComp (c, wm.comps[0], mid_y, sy))
		return false;
	if (!IsLateralOrProtrudingWeaponComp (c, wm.comps[0], mid_y, sy))
		return false;
	return arch != QR_RIG_ARCHETYPE_BIPED || LeavesBothBipedArmsIfRemoved (wm, f_ref, ci);
}

void ClassifySecondaryComponents (uint32_t f_ref, qr_rig_archetype_t arch, bool detect_weapons, WeldedMesh &wm)
{
	if (wm.comps.size () <= 1u)
		return;
	const MeshCompInfo &mc = wm.comps[0];
	const float         mid_y = 0.5f * (mc.bmin.y + mc.bmax.y);
	const float         sy = std::max (1.0f, mc.bmax.y - mc.bmin.y);
	const float         sz = std::max (1.0f, mc.bmax.z - mc.bmin.z);

	for (size_t ci = 1u; ci < wm.comps.size (); ci++)
	{
		if (IsFlashComponentCandidate (wm, ci, mid_y, sy, sz))
			wm.comps[ci].role = CompRole::kFlash;
		else if (detect_weapons && IsWeaponComponentCandidate (f_ref, arch, wm, ci, mid_y, sy, sz))
			wm.comps[ci].role = CompRole::kWeapon;
	}
}

void NormalizeVertWeights4 (std::array<uint8_t, 4> &idx, std::array<float, 4> &val)
{
	float sum = 0.0f;
	for (int k = 0; k < 4; k++)
	{
		val[k] = std::max (0.0f, val[k]);
		sum += val[k];
	}
	if (sum <= 1e-6f)
	{
		idx = {0u, 0u, 0u, 0u};
		val = {1.0f, 0.0f, 0.0f, 0.0f};
		return;
	}
	for (int k = 0; k < 4; k++)
		val[k] /= sum;
}

void AssignTop4FromDense (const std::vector<float> &dense, std::array<uint8_t, 4> &out_idx,
                          std::array<float, 4> &out_val)
{
	std::vector<std::pair<float, int>> pairs;
	pairs.reserve (dense.size ());
	for (size_t b = 0u; b < dense.size (); b++)
	{
		if (dense[b] > 1e-5f)
			pairs.emplace_back (-dense[b], static_cast<int> (b));
	}
	std::sort (pairs.begin (), pairs.end ());
	out_idx = {0u, 0u, 0u, 0u};
	out_val = {0.0f, 0.0f, 0.0f, 0.0f};
	for (size_t k = 0u; k < std::min<size_t> (4u, pairs.size ()); k++)
	{
		out_idx[k] = static_cast<uint8_t> (pairs[k].second);
		out_val[k] = -pairs[k].first;
	}
	NormalizeVertWeights4 (out_idx, out_val);
}

void MergeBoneIntoTarget (int src_b, int dst_b, RigSolution &sol)
{
	if (src_b == dst_b || src_b <= 0 || dst_b < 0)
		return;
	for (size_t u = 0u; u < sol.w_idx.size (); u++)
	{
		std::vector<float> dense (sol.num_bones, 0.0f);
		for (int k = 0; k < 4; k++)
		{
			const int b = (sol.w_idx[u][k] == static_cast<uint8_t> (src_b)) ? dst_b : sol.w_idx[u][k];
			dense[static_cast<size_t> (b)] += sol.w_val[u][k];
		}
		AssignTop4FromDense (dense, sol.w_idx[u], sol.w_val[u]);
	}
	for (size_t b = 0u; b < sol.num_bones; b++)
	{
		if (sol.parents[b] == src_b)
			sol.parents[b] = dst_b;
	}
}

void CountVboVertsPerBone (const qr_rig_bake_mesh_t &m, const WeldedMesh &wm, const RigSolution &sol,
                           std::vector<int> &out_counts)
{
	out_counts.assign (sol.num_bones, 0);
	for (uint32_t v = 0u; v < m.num_verts; v++)
	{
		const uint32_t u = wm.vbo_to_welded[v];
		for (int k = 0; k < 4; k++)
		{
			if (sol.w_val[u][k] >= 0.20f)
				out_counts[sol.w_idx[u][k]]++;
		}
	}
}

int FindDenseBodyChildBone (const RigSolution &sol, const std::vector<int> &counts, int parent_b)
{
	for (int c = 1; c < static_cast<int> (sol.num_bones); c++)
	{
		if (sol.parents[c] != parent_b || counts[c] < 4)
			continue;
		if (!IsWeaponJointName (sol.bone_names[c]) && !IsFlashJointName (sol.bone_names[c]))
			return c;
	}
	return -1;
}

bool BoneHasAnyPositiveWeight (const RigSolution &sol, int b)
{
	for (size_t u = 0u; u < sol.w_idx.size (); u++)
	{
		for (int k = 0; k < 4; k++)
		{
			if (sol.w_idx[u][k] == static_cast<uint8_t> (b) && sol.w_val[u][k] > 1e-4f)
				return true;
		}
	}
	return false;
}

bool TryMergeSingleSparseBone (const std::vector<int> &counts, int b, RigSolution &sol)
{
	if (counts[b] >= 4 || !BoneHasAnyPositiveWeight (sol, b))
		return false;
	if (IsFlashJointName (sol.bone_names[b]) || IsWeaponJointName (sol.bone_names[b]))
		return false;

	const int child_b = FindDenseBodyChildBone (sol, counts, b);
	if (StrContainsCI (sol.bone_names[b], "neck") && child_b >= 0)
	{
		sol.parents[child_b] = sol.parents[b];
		MergeBoneIntoTarget (b, child_b, sol);
		return true;
	}
	if (child_b >= 0 && ContainsAnyCI (sol.bone_names[b], {"upper", "thigh"}))
	{
		MergeBoneIntoTarget (child_b, b, sol);
		return true;
	}
	if (sol.parents[b] >= 0)
	{
		MergeBoneIntoTarget (b, sol.parents[b], sol);
		return true;
	}
	return false;
}

void ConsolidateSparseLimbBones (const qr_rig_bake_mesh_t &m, const WeldedMesh &wm, RigSolution &sol)
{
	for (int pass = 0; pass < 4; pass++)
	{
		std::vector<int> counts;
		CountVboVertsPerBone (m, wm, sol, counts);
		bool changed = false;

		for (int b = static_cast<int> (sol.num_bones) - 1; b >= 1; b--)
		{
			if (TryMergeSingleSparseBone (counts, b, sol))
			{
				changed = true;
				break;
			}
		}
		if (!changed)
			break;
	}
}

void CompactUnusedBones (RigSolution &sol)
{
	std::vector<bool> used (sol.num_bones, false);
	used[0] = true;
	for (size_t u = 0u; u < sol.w_idx.size (); u++)
	{
		for (int k = 0; k < 4; k++)
		{
			if (sol.w_val[u][k] > 1e-4f)
				used[sol.w_idx[u][k]] = true;
		}
	}
	for (int b = static_cast<int> (sol.num_bones) - 1; b >= 1; b--)
	{
		if (used[b] && sol.parents[b] >= 0)
			used[sol.parents[b]] = true;
	}

	std::vector<int>         remap (sol.num_bones, 0);
	std::vector<std::string> new_names;
	std::vector<int>         new_parents;
	for (uint32_t b = 0u; b < sol.num_bones; b++)
	{
		if (!used[b])
			continue;
		remap[b] = static_cast<int> (new_names.size ());
		new_names.push_back (sol.bone_names[b]);
		new_parents.push_back ((sol.parents[b] >= 0) ? remap[sol.parents[b]] : -1);
	}
	for (size_t u = 0u; u < sol.w_idx.size (); u++)
	{
		for (int k = 0; k < 4; k++)
			sol.w_idx[u][k] = static_cast<uint8_t> (remap[sol.w_idx[u][k]]);
	}
	sol.num_bones = static_cast<uint32_t> (new_names.size ());
	sol.bone_names = std::move (new_names);
	sol.parents = std::move (new_parents);
}

void MergeSparseNeckIntoHead (const WeldedMesh &wm, RigSolution &sol)
{
	for (uint32_t nb = 1u; nb < sol.num_bones; nb++)
	{
		if (!StrContainsCI (sol.bone_names[nb], "neck") || IsWeaponJointName (sol.bone_names[nb]) ||
		    IsFlashJointName (sol.bone_names[nb]))
			continue;

		int hb = -1;
		for (uint32_t c = 1u; c < sol.num_bones; c++)
		{
			if (sol.parents[c] == static_cast<int> (nb) && !IsWeaponJointName (sol.bone_names[c]) &&
			    !IsFlashJointName (sol.bone_names[c]) && ContainsAnyCI (sol.bone_names[c], {"head", "skull", "face"}))
			{
				hb = static_cast<int> (c);
				break;
			}
		}
		if (hb < 0)
			continue;

		uint32_t neck_u = 0u;
		for (uint32_t u = 0u; u < wm.num_welded; u++)
		{
			if (sol.w_idx[u][0] == static_cast<uint8_t> (nb))
				neck_u++;
		}
		if (neck_u < 8u)
		{
			sol.parents[static_cast<size_t> (hb)] = sol.parents[nb];
			MergeBoneIntoTarget (static_cast<int> (nb), hb, sol);
			CompactUnusedBones (sol);
			return;
		}
	}
}

struct HeadMeasureStats
{
	Vec3     bmin {1e30f, 1e30f, 1e30f};
	Vec3     bmax {-1e30f, -1e30f, -1e30f};
	Vec3     hsum {};
	uint32_t body_u = 0u;
	uint32_t head_u = 0u;
};

int FindHeadBoneIdx (const RigSolution &sol)
{
	for (uint32_t b = 1u; b < sol.num_bones; b++)
	{
		if (!IsWeaponJointName (sol.bone_names[b]) && !IsFlashJointName (sol.bone_names[b]) &&
		    ContainsAnyCI (sol.bone_names[b], {"head", "skull", "face"}))
			return static_cast<int> (b);
	}
	return -1;
}

bool IsBodyJointIndex (const RigSolution &sol, uint8_t b)
{
	return b < sol.num_bones && !IsWeaponJointName (sol.bone_names[b]) && !IsFlashJointName (sol.bone_names[b]);
}

HeadMeasureStats MeasureBodyAndHeadVerts (const WeldedMesh &wm, const RigSolution &sol, int head_b)
{
	HeadMeasureStats   st;
	const size_t       ref_base = static_cast<size_t> (sol.f_ref) * wm.num_welded;
	for (uint32_t u = 0u; u < wm.num_welded; u++)
	{
		const uint8_t b0 = sol.w_idx[u][0];
		if (!IsBodyJointIndex (sol, b0))
			continue;
		const Vec3 &p = wm.pose_pos[ref_base + u];
		st.bmin = MinVec3 (st.bmin, p);
		st.bmax = MaxVec3 (st.bmax, p);
		st.body_u++;
		if (b0 == static_cast<uint8_t> (head_b))
		{
			st.hsum = st.hsum + p;
			st.head_u++;
		}
	}
	return st;
}

void ExpandUndersizedHead (const WeldedMesh &wm, RigSolution &sol)
{
	const int head_b = FindHeadBoneIdx (sol);
	if (head_b < 0)
		return;

	const HeadMeasureStats st = MeasureBodyAndHeadVerts (wm, sol, head_b);
	if (st.body_u < 60u || st.head_u * 100u >= st.body_u * 10u)
		return;

	const Vec3  span = st.bmax - st.bmin;
	const Vec3  hc = (st.head_u > 0u) ? (st.hsum * (1.0f / static_cast<float> (st.head_u)))
	                                  : Vec3 {0.5f * (st.bmin.x + st.bmax.x), 0.5f * (st.bmin.y + st.bmax.y), st.bmax.z};
	const float z_cut = st.bmin.z + 0.76f * span.z;
	const float rad = 0.30f * std::max (span.x, span.y);
	const float rad2 = rad * rad;
	const size_t ref_base = static_cast<size_t> (sol.f_ref) * wm.num_welded;

	std::vector<std::pair<float, uint32_t>> cands;
	for (uint32_t u = 0u; u < wm.num_welded; u++)
	{
		const uint8_t b0 = sol.w_idx[u][0];
		if (!IsBodyJointIndex (sol, b0) ||
		    !ContainsAnyCI (sol.bone_names[b0], {"chest", "spine", "torso", "root", "hip", "body"}))
			continue;
		const Vec3 &p = wm.pose_pos[ref_base + u];
		const float dx = p.x - hc.x;
		const float dy = p.y - hc.y;
		if (p.z >= z_cut && (dx * dx + dy * dy) <= rad2)
			cands.emplace_back (-p.z, u);
	}
	std::sort (cands.begin (), cands.end ());

	const uint32_t max_head = std::max<uint32_t> (st.head_u, (st.body_u * 22u) / 100u);
	uint32_t       cur_head = st.head_u;
	for (const auto &[neg_z, u] : cands)
	{
		(void)neg_z;
		if (cur_head >= max_head)
			break;
		sol.w_idx[u] = {static_cast<uint8_t> (head_b), 0u, 0u, 0u};
		sol.w_val[u] = {1.0f, 0.0f, 0.0f, 0.0f};
		cur_head++;
	}
}

void RefineHeadAndNeckWeights (const WeldedMesh &wm, uint32_t flags, RigSolution &sol)
{
	if ((flags & QR_RIG_BAKE_REFINE_HEAD_NECK) == 0u || wm.num_welded == 0u)
		return;
	MergeSparseNeckIntoHead (wm, sol);
	ExpandUndersizedHead (wm, sol);
}

bool IsInBoneSubtree (const std::vector<int> &parents, int b, int root_sub)
{
	int cur = b;
	for (int hop = 0; hop < 32 && cur >= 0; hop++)
	{
		if (cur == root_sub)
			return true;
		cur = parents[cur];
	}
	return false;
}

void ComputeWeightedBoneCentroids (const WeldedMesh &wm, const RigSolution &sol, std::vector<Vec3> &cent)
{
	const uint32_t     nb = sol.num_bones;
	const uint32_t     nu = wm.num_welded;
	const size_t       ref_base = static_cast<size_t> (sol.f_ref) * nu;
	std::vector<float> mass (nb, 0.0f);
	cent.assign (nb, Vec3 {});

	for (uint32_t u = 0u; u < nu; u++)
	{
		const Vec3 &p = wm.pose_pos[ref_base + u];
		for (int k = 0; k < 4; k++)
		{
			const uint8_t b = sol.w_idx[u][k];
			const float   w = sol.w_val[u][k];
			cent[b] = cent[b] + p * w;
			mass[b] += w;
		}
	}
	for (uint32_t b = 0u; b < nb; b++)
	{
		if (mass[b] > 1e-4f)
			cent[b] = cent[b] * (1.0f / mass[b]);
	}
}

Vec3 FindClosestSubtreeVertToPoint (const WeldedMesh &wm, const RigSolution &sol, int root_b, const Vec3 &target,
                                    const Vec3 &fallback)
{
	const size_t ref_base = static_cast<size_t> (sol.f_ref) * wm.num_welded;
	float        best_d2 = 1e30f;
	Vec3         best_p = fallback;
	for (uint32_t u = 0u; u < wm.num_welded; u++)
	{
		if (!IsInBoneSubtree (sol.parents, sol.w_idx[u][0], root_b))
			continue;
		const float d2 = LenSq (wm.pose_pos[ref_base + u] - target);
		if (d2 < best_d2)
		{
			best_d2 = d2;
			best_p = wm.pose_pos[ref_base + u];
		}
	}
	return best_p;
}

bool ComputeConnectedSeamMidpoint (const WeldedMesh &wm, const RigSolution &sol, int root_b, Vec3 &out_mid)
{
	const size_t ref_base = static_cast<size_t> (sol.f_ref) * wm.num_welded;
	Vec3         seam_sum {};
	float        seam_cnt = 0.0f;
	for (uint32_t u = 0u; u < wm.num_welded; u++)
	{
		if (!IsInBoneSubtree (sol.parents, sol.w_idx[u][0], root_b))
			continue;
		for (uint32_t v_nb : wm.adj[u])
		{
			if (!IsInBoneSubtree (sol.parents, sol.w_idx[v_nb][0], root_b))
			{
				seam_sum = seam_sum + (wm.pose_pos[ref_base + u] + wm.pose_pos[ref_base + v_nb]) * 0.5f;
				seam_cnt += 1.0f;
			}
		}
	}
	if (seam_cnt <= 0.0f)
		return false;
	out_mid = seam_sum * (1.0f / seam_cnt);
	return true;
}

void ComputeSeamBindPositions (const WeldedMesh &wm, RigSolution &sol)
{
	const uint32_t    nb = sol.num_bones;
	std::vector<Vec3> cent;
	ComputeWeightedBoneCentroids (wm, sol, cent);

	sol.bind_pos.assign (nb, cent[0]);
	for (uint32_t b = 1u; b < nb; b++)
	{
		if (IsWeaponJointName (sol.bone_names[b]) || IsFlashJointName (sol.bone_names[b]))
		{
			sol.bind_pos[b] = cent[b];
			continue;
		}
		Vec3 seam_mid {};
		if (ComputeConnectedSeamMidpoint (wm, sol, static_cast<int> (b), seam_mid))
		{
			sol.bind_pos[b] = seam_mid;
			continue;
		}
		const Vec3 pcent = (sol.parents[b] >= 0) ? cent[sol.parents[b]] : cent[0];
		sol.bind_pos[b] = FindClosestSubtreeVertToPoint (wm, sol, static_cast<int> (b), pcent, cent[b]);
	}
}

void FitPoseBoneTransforms (const qr_rig_bake_mesh_t &m, const WeldedMesh &wm, RigSolution &sol)
{
	const uint32_t nb = sol.num_bones;
	const uint32_t nu = wm.num_welded;
	sol.bone_xforms.assign (static_cast<size_t> (m.num_poses) * nb, RigidSE3 {});

	for (uint32_t f = 0u; f < m.num_poses; f++)
	{
		if (f == sol.f_ref)
			continue;
		RigidSE3 *frame_b = sol.bone_xforms.data () + static_cast<size_t> (f) * nb;
		for (int pass = 0; pass < 2; pass++)
		{
			for (uint32_t b = 0u; b < nb; b++)
			{
				std::vector<Vec3>  src, dst;
				std::vector<float> kw;
				for (uint32_t u = 0u; u < nu; u++)
				{
					float wb = 0.0f;
					for (int k = 0; k < 4; k++)
					{
						if (sol.w_idx[u][k] == static_cast<uint8_t> (b))
							wb += sol.w_val[u][k];
					}
					if (wb <= 0.05f)
						continue;
					const Vec3 p0 = wm.pose_pos[static_cast<size_t> (sol.f_ref) * nu + u];
					const Vec3 pf = wm.pose_pos[static_cast<size_t> (f) * nu + u];
					Vec3       other {};
					for (int k = 0; k < 4; k++)
					{
						const uint8_t bk = sol.w_idx[u][k];
						const float   wk = sol.w_val[u][k];
						if (wk > 0.0f && bk != static_cast<uint8_t> (b))
							other = other + TransformPoint (frame_b[bk], p0) * wk;
					}
					src.push_back (p0);
					dst.push_back ((pf - other) * (1.0f / wb));
					kw.push_back (wb * wb);
				}
				if (src.size () >= 3u)
					frame_b[b] = SolveWeightedKabsch (src, dst, kw);
				else if (sol.parents[b] >= 0)
					frame_b[b] = frame_b[sol.parents[b]];
			}
		}
	}
}

void OverrideDetectedFlashVerts (const WeldedMesh &wm, RigSolution &sol)
{
	bool has_flash_verts = false;
	for (const MeshCompInfo &c : wm.comps)
	{
		if (c.role == CompRole::kFlash)
			has_flash_verts = true;
	}
	if (!has_flash_verts)
		return;

	int flash_b = -1;
	int chest_b = 0;
	for (uint32_t b = 0u; b < sol.num_bones; b++)
	{
		if (IsFlashJointName (sol.bone_names[b]))
			flash_b = static_cast<int> (b);
		if (ContainsAnyCI (sol.bone_names[b], {"chest", "spine"}))
			chest_b = static_cast<int> (b);
	}
	if (flash_b < 0)
	{
		flash_b = static_cast<int> (sol.num_bones++);
		sol.bone_names.emplace_back ("flame");
		sol.parents.push_back (chest_b);
	}
	for (size_t ci = 0u; ci < wm.comps.size (); ci++)
	{
		if (wm.comps[ci].role != CompRole::kFlash)
			continue;
		for (uint32_t u : wm.comps[ci].verts)
		{
			sol.w_idx[u] = {static_cast<uint8_t> (flash_b), 0u, 0u, 0u};
			sol.w_val[u] = {1.0f, 0.0f, 0.0f, 0.0f};
		}
	}
}

Vec3 GetRefVertPos (const float *xyz, uint32_t idx)
{
	const size_t o = static_cast<size_t> (idx) * 3u;
	return {xyz[o + 0u], xyz[o + 1u], xyz[o + 2u]};
}

float ComputeFrame0AvgNnDist (const WeldedMesh &wm, const qr_rig_bake_ref_t &ref)
{
	if (wm.num_welded == 0u || ref.num_verts == 0u || !ref.f0_positions_xyz)
		return 1e30f;
	float sum = 0.0f;
	for (uint32_t u = 0u; u < wm.num_welded; u++)
	{
		const Vec3 &p = wm.pose_pos[u];
		float       best_d2 = 1e30f;
		for (uint32_t mi = 0u; mi < ref.num_verts; mi++)
			best_d2 = std::min (best_d2, LenSq (p - GetRefVertPos (ref.f0_positions_xyz, mi)));
		sum += std::sqrt (best_d2);
	}
	return sum / static_cast<float> (wm.num_welded);
}

bool CheckMultiFrameSyncMatch (const qr_rig_bake_mesh_t &m, const WeldedMesh &wm, const qr_rig_bake_ref_t &ref)
{
	if (ref.num_traj_frames == 0u || !ref.traj_frame_indices || !ref.traj_positions_xyz)
		return false;
	if ((m.flags & QR_RIG_BAKE_ALLOW_TRAJ_SYNC) == 0u || m.num_poses < ref.ref_num_frames)
		return false;
	if (m.num_poses != ref.ref_num_frames && ref.allow_pose_count_mismatch == 0)
		return false;

	const float    max_traj = (ref.max_traj_nn_dist > 0.0f) ? ref.max_traj_nn_dist : 3.65f;
	float          sum_d = 0.0f;
	const uint32_t nt = ref.num_traj_frames;
	const uint32_t mv_n = ref.num_verts;

	for (uint32_t u = 0u; u < wm.num_welded; u++)
	{
		float best_d2 = 1e30f;
		for (uint32_t mi = 0u; mi < mv_n; mi++)
		{
			float d2 = 0.0f;
			for (uint32_t ti = 0u; ti < nt; ti++)
			{
				const uint32_t f = ref.traj_frame_indices[ti];
				if (f >= m.num_poses)
					return false;
				const Vec3 ref_p = GetRefVertPos (ref.traj_positions_xyz + static_cast<size_t> (ti) * mv_n * 3u, mi);
				d2 += LenSq (wm.pose_pos[static_cast<size_t> (f) * wm.num_welded + u] - ref_p);
			}
			best_d2 = std::min (best_d2, d2 / static_cast<float> (nt));
		}
		sum_d += std::sqrt (best_d2);
	}
	return (sum_d / static_cast<float> (wm.num_welded)) <= max_traj;
}

void TransferWeightsFromRefVerts (const WeldedMesh &wm, const qr_rig_bake_ref_t &ref, bool use_traj, RigSolution &sol)
{
	const uint32_t nu = wm.num_welded;
	const uint32_t mv_n = ref.num_verts;
	const uint32_t nt = ref.num_traj_frames;
	sol.w_idx.resize (nu);
	sol.w_val.resize (nu);

	for (uint32_t u = 0u; u < nu; u++)
	{
		std::array<std::pair<float, uint32_t>, 4> best {{{1e30f, 0u}, {1e30f, 0u}, {1e30f, 0u}, {1e30f, 0u}}};
		for (uint32_t mi = 0u; mi < mv_n; mi++)
		{
			float d2 = 0.0f;
			if (use_traj)
			{
				for (uint32_t ti = 0u; ti < nt; ti++)
				{
					const uint32_t f = ref.traj_frame_indices[ti];
					const Vec3     ref_p = GetRefVertPos (ref.traj_positions_xyz + static_cast<size_t> (ti) * mv_n * 3u, mi);
					d2 += LenSq (wm.pose_pos[static_cast<size_t> (f) * nu + u] - ref_p);
				}
				d2 /= static_cast<float> (nt);
			}
			else
			{
				d2 = LenSq (wm.pose_pos[u] - GetRefVertPos (ref.f0_positions_xyz, mi));
			}
			if (d2 < best[3].first)
			{
				best[3] = {d2, mi};
				for (int k = 3; k > 0 && best[k].first < best[k - 1].first; k--)
					std::swap (best[k], best[k - 1]);
			}
		}

		std::vector<float> dense (sol.num_bones, 0.0f);
		for (const auto &[d2, mi] : best)
		{
			const float                    inv_w = 1.0f / (d2 + 0.5f);
			const qr_rig_bake_ref_vert_t  &rv = ref.verts[mi];
			for (uint32_t wi = 0u; wi < rv.num_weights; wi++)
			{
				const uint32_t gi = rv.first_weight + wi;
				if (gi >= ref.num_weights)
					continue;
				const qr_rig_bake_ref_weight_t &rw = ref.weights[gi];
				if (rw.canon_joint >= 0 && static_cast<uint32_t> (rw.canon_joint) < sol.num_bones)
					dense[static_cast<size_t> (rw.canon_joint)] += inv_w * rw.bias;
			}
		}
		AssignTop4FromDense (dense, sol.w_idx[u], sol.w_val[u]);
	}
}

bool TryBuildFromRefSkeleton (const qr_rig_bake_mesh_t &m, const qr_rig_bake_ref_t &ref, WeldedMesh &wm,
                              RigSolution &out_sol)
{
	if (ref.num_joints == 0u || ref.num_joints > QR_MAX_RIG_BONES || !ref.joint_names || !ref.joint_parents ||
	    ref.num_verts == 0u || !ref.verts || !ref.weights || !ref.f0_positions_xyz)
		return false;

	wm = BuildWeldedMesh (m, 0u);
	const float max_f0 = (ref.max_f0_nn_dist > 0.0f) ? ref.max_f0_nn_dist : 3.60f;
	if (ComputeFrame0AvgNnDist (wm, ref) > max_f0)
		return false;

	const bool use_traj = CheckMultiFrameSyncMatch (m, wm, ref);
	ClassifySecondaryComponents (0u, QR_RIG_ARCHETYPE_BIPED, false, wm);

	out_sol = {};
	out_sol.f_ref = 0u;
	out_sol.num_bones = ref.num_joints;
	out_sol.bone_names.reserve (ref.num_joints);
	out_sol.parents.assign (ref.joint_parents, ref.joint_parents + ref.num_joints);
	for (uint32_t j = 0u; j < ref.num_joints; j++)
		out_sol.bone_names.emplace_back (ref.joint_names[j] ? ref.joint_names[j] : "");

	TransferWeightsFromRefVerts (wm, ref, use_traj, out_sol);
	OverrideDetectedFlashVerts (wm, out_sol);
	ConsolidateSparseLimbBones (m, wm, out_sol);
	CompactUnusedBones (out_sol);
	RefineHeadAndNeckWeights (wm, m.flags, out_sol);
	ComputeSeamBindPositions (wm, out_sol);
	FitPoseBoneTransforms (m, wm, out_sol);
	return out_sol.num_bones >= 4u;
}

void SetupArchetypeBones (qr_rig_archetype_t arch, RigSolution &sol)
{
	auto add = [&] (const char *name, int par) {
		sol.bone_names.emplace_back (name);
		sol.parents.push_back (par);
	};

	if (arch == QR_RIG_ARCHETYPE_SERPENT)
	{
		add ("pelvis", -1);
		add ("chest", 0);
		add ("head", 1);
		add ("tail_1", 0);
		add ("tail_2", 3);
		return;
	}
	if (arch == QR_RIG_ARCHETYPE_FLYER)
	{
		add ("pelvis", -1);
		add ("chest", 0);
		add ("head", 1);
		add ("upper_arm_L", 1);
		add ("upper_arm_R", 1);
		add ("tail_1", 0);
		return;
	}
	if (arch == QR_RIG_ARCHETYPE_ARACHNID || arch == QR_RIG_ARCHETYPE_QUADRUPED)
	{
		add ("pelvis", -1);
		add ("chest", 0);
		add ("head", 1);
		add ("upper_arm_L", 1);
		add ("upper_arm_R", 1);
		add ("upper_leg_L", 0);
		add ("upper_leg_R", 0);
		add ("tail_1", 0);
		return;
	}
	add ("pelvis", -1);
	add ("chest", 0);
	add ("head", 1);
	add ("upper_arm_L", 1);
	add ("lower_arm_L", 3);
	add ("upper_arm_R", 1);
	add ("lower_arm_R", 5);
	add ("upper_leg_L", 0);
	add ("lower_leg_L", 7);
	add ("upper_leg_R", 0);
	add ("lower_leg_R", 9);
}

int ClassifySerpentVert (float nx)
{
	if (nx > 0.24f)
		return 2;
	if (nx > 0.02f)
		return 1;
	if (nx > -0.18f)
		return 0;
	return (nx > -0.34f) ? 3 : 4;
}

int ClassifyFlyerVert (float nx, float ny, float nz)
{
	if ((nz > 0.70f || nx > 0.26f) && std::fabs (ny) < 0.20f)
		return 2;
	if (nz >= 0.30f && std::fabs (ny) > 0.17f)
		return (ny > 0.0f) ? 3 : 4;
	if (nz < 0.34f)
		return 5;
	return (nz >= 0.50f) ? 1 : 0;
}

int ClassifyQuadrupedVert (float nx, float ny, float nz)
{
	if (nx > 0.20f && std::fabs (ny) < 0.22f)
		return 2;
	if (nx < -0.18f && (std::fabs (ny) < 0.22f || nz > 0.62f))
		return 7;
	if (ny > 0.14f)
		return (nx >= 0.0f) ? 3 : 5;
	if (ny < -0.14f)
		return (nx >= 0.0f) ? 4 : 6;
	return (nx >= 0.0f) ? 1 : 0;
}

int ClassifyBipedVert (float ny, float nz)
{
	if (nz > 0.74f && std::fabs (ny) < 0.22f)
		return 2;
	if (nz < 0.43f)
	{
		if (ny >= 0.0f)
			return (nz < 0.21f) ? 8 : 7;
		return (nz < 0.21f) ? 10 : 9;
	}
	if (ny > 0.19f)
		return (ny > 0.33f || nz < 0.56f) ? 4 : 3;
	if (ny < -0.19f)
		return (ny < -0.33f || nz < 0.56f) ? 6 : 5;
	return (nz >= 0.56f) ? 1 : 0;
}

int ClassifyTemplateBodyVert (qr_rig_archetype_t arch, float nx, float ny, float nz)
{
	if (arch == QR_RIG_ARCHETYPE_SERPENT)
		return ClassifySerpentVert (nx);
	if (arch == QR_RIG_ARCHETYPE_FLYER)
		return ClassifyFlyerVert (nx, ny, nz);
	if (arch == QR_RIG_ARCHETYPE_ARACHNID || arch == QR_RIG_ARCHETYPE_QUADRUPED)
		return ClassifyQuadrupedVert (nx, ny, nz);
	return ClassifyBipedVert (ny, nz);
}

void SmoothParentChildSeamWeights (const WeldedMesh &wm, RigSolution &sol)
{
	const uint32_t                            nu = wm.num_welded;
	const std::vector<std::array<uint8_t, 4>> prev_idx = sol.w_idx;

	for (uint32_t u = 0u; u < nu; u++)
	{
		const int b0 = prev_idx[u][0];
		if (IsWeaponJointName (sol.bone_names[b0]) || IsFlashJointName (sol.bone_names[b0]) || wm.adj[u].empty ())
			continue;

		std::vector<float> dense (sol.num_bones, 0.0f);
		dense[b0] = 0.86f;
		float nb_w = 0.0f;
		for (uint32_t nb_u : wm.adj[u])
		{
			const int bn = prev_idx[nb_u][0];
			if (bn == b0 || sol.parents[b0] == bn || sol.parents[bn] == b0)
			{
				dense[bn] += 0.14f / static_cast<float> (wm.adj[u].size ());
				nb_w += 0.14f / static_cast<float> (wm.adj[u].size ());
			}
		}
		dense[b0] += (0.14f - nb_w);
		AssignTop4FromDense (dense, sol.w_idx[u], sol.w_val[u]);
	}
}

void BuildFromAnatomicalTemplate (const qr_rig_bake_mesh_t &m, WeldedMesh &wm, RigSolution &sol)
{
	const uint32_t f_ref = SelectReferenceBindPose (m);
	wm = BuildWeldedMesh (m, f_ref);
	if (wm.comps.empty ())
		return;

	const Vec3               raw_span = wm.comps[0].bmax - wm.comps[0].bmin;
	const qr_rig_archetype_t arch = ResolveAutoArchetype (m.archetype, raw_span);
	const bool               detect_weapons = (m.flags & QR_RIG_BAKE_DETECT_WEAPONS) != 0u;
	ClassifySecondaryComponents (f_ref, arch, detect_weapons, wm);

	Vec3         bmin {1e30f, 1e30f, 1e30f}, bmax {-1e30f, -1e30f, -1e30f};
	const size_t ref_base = static_cast<size_t> (f_ref) * wm.num_welded;
	for (const MeshCompInfo &c : wm.comps)
	{
		if (c.role != CompRole::kBody)
			continue;
		for (uint32_t u : c.verts)
		{
			bmin = MinVec3 (bmin, wm.pose_pos[ref_base + u]);
			bmax = MaxVec3 (bmax, wm.pose_pos[ref_base + u]);
		}
	}
	const Vec3 span {
		std::max (1.0f, bmax.x - bmin.x),
		std::max (1.0f, bmax.y - bmin.y),
		std::max (1.0f, bmax.z - bmin.z),
	};
	const Vec3 mid = (bmin + bmax) * 0.5f;

	sol = {};
	sol.f_ref = f_ref;
	SetupArchetypeBones (arch, sol);
	sol.num_bones = static_cast<uint32_t> (sol.bone_names.size ());
	sol.w_idx.assign (wm.num_welded, {0u, 0u, 0u, 0u});
	sol.w_val.assign (wm.num_welded, {1.0f, 0.0f, 0.0f, 0.0f});

	for (size_t ci = 0u; ci < wm.comps.size (); ci++)
	{
		const MeshCompInfo &c = wm.comps[ci];
		if (c.role == CompRole::kBody)
		{
			for (uint32_t u : c.verts)
			{
				const Vec3 &p = wm.pose_pos[ref_base + u];
				const int   b = ClassifyTemplateBodyVert (arch, (p.x - mid.x) / span.x, (p.y - mid.y) / span.y,
				                                          (p.z - bmin.z) / span.z);
				sol.w_idx[u][0] = static_cast<uint8_t> (b);
			}
		}
		else if (c.role == CompRole::kWeapon)
		{
			int hand_par = 1;
			if (arch == QR_RIG_ARCHETYPE_BIPED)
				hand_par = (c.cent.y >= mid.y) ? 4 : 6;
			else if (arch == QR_RIG_ARCHETYPE_FLYER)
				hand_par = (c.cent.y >= mid.y) ? 3 : 4;
			const uint8_t wb = static_cast<uint8_t> (sol.num_bones++);
			sol.bone_names.push_back ("weapon_" + std::to_string (wb));
			sol.parents.push_back (hand_par);
			for (uint32_t u : c.verts)
				sol.w_idx[u][0] = wb;
		}
	}

	OverrideDetectedFlashVerts (wm, sol);
	SmoothParentChildSeamWeights (wm, sol);
	ConsolidateSparseLimbBones (m, wm, sol);
	CompactUnusedBones (sol);
	RefineHeadAndNeckWeights (wm, m.flags, sol);
	ComputeSeamBindPositions (wm, sol);
	FitPoseBoneTransforms (m, wm, sol);
}

qr_rig_t *AssembleBakedRig (const qr_rig_bake_mesh_t &m, const WeldedMesh &wm, const RigSolution &sol)
{
	const uint32_t nb = sol.num_bones;
	const uint32_t nv = m.num_verts;
	if (nb == 0u || nb > QR_MAX_RIG_BONES || sol.bind_pos.size () != nb)
		return nullptr;

	std::vector<float>             bind_mats (nb * 12u, 0.0f);
	std::vector<qr_md5_joint_in_t> joints (nb);
	constexpr float                kIdentityQuat[4] = {0.0f, 0.0f, 0.0f, 1.0f};
	for (uint32_t b = 0u; b < nb; b++)
	{
		const float bp[3] = {sol.bind_pos[b].x, sol.bind_pos[b].y, sol.bind_pos[b].z};
		QR_Rig_Mat34FromPosQuat (bp, kIdentityQuat, bind_mats.data () + b * 12u);
		joints[b] = {sol.bone_names[b].c_str (), sol.parents[b], bind_mats.data () + b * 12u};
	}

	std::vector<float> pose_mats (static_cast<size_t> (m.num_poses) * nb * 12u, 0.0f);
	for (uint32_t f = 0u; f < m.num_poses; f++)
	{
		for (uint32_t b = 0u; b < nb; b++)
		{
			const RigidSE3 &xf = sol.bone_xforms[static_cast<size_t> (f) * nb + b];
			QR_Rig_Mat34Mul (xf.mat, bind_mats.data () + b * 12u,
			                 pose_mats.data () + (static_cast<size_t> (f) * nb + b) * 12u);
		}
	}

	std::vector<qr_md5_vert_in_t>   vin (nv);
	std::vector<qr_md5_weight_in_t> win (static_cast<size_t> (nv) * 4u);
	for (uint32_t v = 0u; v < nv; v++)
	{
		const Vec3     p = GetMeshVertPos (m, sol.f_ref, v);
		const uint32_t u = wm.vbo_to_welded[v];
		vin[v] = {v * 4u, 4u, {p.x, p.y, p.z}};
		for (int k = 0; k < 4; k++)
			win[v * 4u + k] = {sol.w_idx[u][k], sol.w_val[u][k]};
	}

	std::vector<qr_md5_surf_in_t> surfs (m.num_surfaces);
	for (uint32_t s = 0u; s < m.num_surfaces; s++)
	{
		surfs[s] = {
			m.surfaces[s].first_vert,
			m.surfaces[s].num_verts,
			m.surfaces[s].num_indices,
			m.surfaces[s].indices,
			vin.data () + m.surfaces[s].first_vert,
			static_cast<uint32_t> (win.size ()),
			win.data (),
		};
	}

	std::vector<const char *> pnames (m.num_poses, "");
	if (m.pose_names)
	{
		for (uint32_t f = 0u; f < m.num_poses; f++)
			pnames[f] = m.pose_names[f] ? m.pose_names[f] : "";
	}

	const qr_md5_build_desc_t desc = {
		nb, joints.data (), m.num_surfaces, surfs.data (), nv, m.num_poses, pose_mats.data (), pnames.data (),
	};
	qr_rig_t *rig = QR_Rig_BuildFromMD5 (&desc);
	if (!rig)
		return nullptr;

	QR_Rig_ApplyDefaultPartRules (rig);
	return rig;
}

} // namespace

extern "C" {

qr_rig_t *QR_RigBaker_Bake (const qr_rig_bake_mesh_t *mesh, const qr_rig_bake_ref_t *opt_ref)
{
	if (!mesh || mesh->num_verts < 12u || mesh->num_poses == 0u || !mesh->pose_positions_xyz ||
	    mesh->num_surfaces == 0u || !mesh->surfaces)
		return nullptr;

	WeldedMesh  wm;
	RigSolution sol;
	if (!opt_ref || !TryBuildFromRefSkeleton (*mesh, *opt_ref, wm, sol))
		BuildFromAnatomicalTemplate (*mesh, wm, sol);

	return AssembleBakedRig (*mesh, wm, sol);
}

} // extern "C"
