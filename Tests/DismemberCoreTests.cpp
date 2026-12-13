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

#include <qray/dismember_preset.h>
#include <qray/mesh_cut.h>
#include <qray/rig.h>
#include <qray/rig_baker.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace
{

int g_failures = 0;

void Check (bool cond, const char *msg)
{
	if (!cond)
	{
		std::cerr << "FAIL: " << msg << "\n";
		g_failures++;
	}
}

struct BoxExtents
{
	float center[3];
	float half[3];
};

void AppendBox (const BoxExtents &box, std::vector<QrVertex> &verts, std::vector<uint32_t> &indices)
{
	const float cx = box.center[0], cy = box.center[1], cz = box.center[2];
	const float hx = box.half[0], hy = box.half[1], hz = box.half[2];
	const float p[8][3] = {
		{cx - hx, cy - hy, cz - hz}, {cx + hx, cy - hy, cz - hz},
		{cx + hx, cy + hy, cz - hz}, {cx - hx, cy + hy, cz - hz},
		{cx - hx, cy - hy, cz + hz}, {cx + hx, cy - hy, cz + hz},
		{cx + hx, cy + hy, cz + hz}, {cx - hx, cy + hy, cz + hz},
	};
	const uint32_t base = static_cast<uint32_t> (verts.size ());
	for (const auto &pt : p)
	{
		QrVertex v {};
		v.position[0] = pt[0];
		v.position[1] = pt[1];
		v.position[2] = pt[2];
		v.normal[2] = 1.0f;
		v.packedColor = 0xFFFFFFFFu;
		verts.push_back (v);
	}
	const uint32_t faces[12][3] = {
		{0, 2, 1}, {0, 3, 2}, {4, 5, 6}, {4, 6, 7},
		{0, 1, 5}, {0, 5, 4}, {3, 7, 6}, {3, 6, 2},
		{0, 4, 7}, {0, 7, 3}, {1, 2, 6}, {1, 6, 5},
	};
	for (const auto &f : faces)
	{
		indices.push_back (base + f[0]);
		indices.push_back (base + f[1]);
		indices.push_back (base + f[2]);
	}
}

void TestYamlAndBasisRoundTrip ()
{
	QR_DismemberPresets_Init ();
	QR_DismemberPresets_Clear ();

	qr_dismember_preset_t p {};
	std::snprintf (p.model_name, sizeof (p.model_name), "MODELS\\CHARACTER\\GRUNT.MDL");
	p.topology_hash = 0x1122334455667788ull;
	p.tier_override = QR_TIER_OVR_NORMAL;
	p.source_scope = 1u;
	p.ref_frame = 2;
	p.num_cuts = 2u;

	QR_DismemberPresets_InitDefaultCut (&p.cuts[0], 0);
	std::snprintf (p.cuts[0].name, sizeof (p.cuts[0].name), "arm_r");
	p.cuts[0].zone = QR_CUT_ZONE_UPPER;
	p.cuts[0].pos[1] = 10.0f;
	p.cuts[0].normal[0] = 0.0f;
	p.cuts[0].normal[1] = 1.0f;
	p.cuts[0].normal[2] = 0.0f;
	p.cuts[0].half_size[0] = 7.5f;
	p.cuts[0].half_size[1] = 6.5f;
	p.cuts[0].depth = 18.0f;

	QR_DismemberPresets_InitDefaultCut (&p.cuts[1], 1);
	std::snprintf (p.cuts[1].name, sizeof (p.cuts[1].name), "weapon");
	p.cuts[1].parent_piece = 1;
	p.cuts[1].kind = QR_CUT_KIND_WEAPON;
	p.cuts[1].rot_deg[0] = 15.0f;
	p.cuts[1].rot_deg[1] = 35.0f;
	p.cuts[1].rot_deg[2] = 120.0f;
	p.cuts[1].has_rot = 1u;

	Check (QR_DismemberPresets_Upsert (&p) == 1, "Preset upsert succeeds");
	char  *yaml = nullptr;
	size_t ylen = 0u;
	Check (QR_DismemberPresets_FormatYaml (1, &yaml, &ylen) == 1 && yaml != nullptr, "FormatYaml succeeds");

	QR_DismemberPresets_Clear ();
	Check (QR_DismemberPresets_LoadYamlBuffer (yaml, ylen, 1u) == 1, "LoadYamlBuffer succeeds");
	const qr_dismember_preset_t *got = QR_DismemberPresets_Find ("models/character/grunt.mdl", 0x1122334455667788ull);
	Check (got != nullptr, "Normalized model lookup finds preset");
	if (got)
	{
		Check (got->tier_override == QR_TIER_OVR_NORMAL && got->ref_frame == 2 && got->num_cuts == 2u,
		       "Tier/ref_frame/cut count roundtrip");
		Check (got->cuts[1].parent_piece == 1 && got->cuts[1].kind == QR_CUT_KIND_WEAPON &&
		       got->cuts[1].has_rot == 1u,
		       "Child parent/kind/rot roundtrip");
		Check (std::fabs (got->cuts[0].half_size[0] - 7.5f) < 0.01f && std::fabs (got->cuts[0].depth - 18.0f) < 0.01f,
		       "Half-size and depth roundtrip");
	}

	qr_dismember_preset_t *arr = nullptr;
	uint32_t               count = 0u;
	Check (QR_DismemberPresets_ParseYamlToArray (yaml, ylen, 0u, &arr, &count) == 1 && count == 1u,
	       "Stateless ParseYamlToArray succeeds");
	QR_DismemberPresets_FreeArray (arr);
	QR_DismemberPresets_FreeBuffer (yaml);
	QR_DismemberPresets_Shutdown ();

	const float rot_in[3] = {24.0f, 38.0f, 145.0f};
	float       u[3] {}, v[3] {}, n[3] {}, rot_out[3] {};
	QR_DismemberPresets_EulerXYZDegToBasis (rot_in, u, v, n);
	QR_DismemberPresets_BasisToEulerXYZDeg (u, v, n, rot_out, rot_in);
	Check (std::fabs (rot_out[0] - rot_in[0]) < 0.05f && std::fabs (rot_out[1] - rot_in[1]) < 0.05f &&
	       std::fabs (rot_out[2] - rot_in[2]) < 0.05f,
	       "Euler <-> orthonormal basis roundtrip accurate");
}

void TestGenericRigBakerAndMeshCut ()
{
	std::vector<QrVertex> verts;
	std::vector<uint32_t> indices;
	AppendBox ({{0.0f, 0.0f, 20.0f}, {6.0f, 6.0f, 14.0f}}, verts, indices);   // torso
	AppendBox ({{0.0f, 12.0f, 26.0f}, {3.0f, 8.0f, 3.0f}}, verts, indices);  // arm_L
	AppendBox ({{0.0f, -12.0f, 26.0f}, {3.0f, 8.0f, 3.0f}}, verts, indices); // arm_R
	AppendBox ({{0.0f, 4.0f, 2.0f}, {3.0f, 3.0f, 8.0f}}, verts, indices);    // leg_L
	AppendBox ({{0.0f, -4.0f, 2.0f}, {3.0f, 3.0f, 8.0f}}, verts, indices);   // leg_R
	AppendBox ({{0.0f, 0.0f, 38.0f}, {4.0f, 4.0f, 5.0f}}, verts, indices);   // head

	const uint32_t     nv = static_cast<uint32_t> (verts.size ());
	const uint32_t     np = 2u;
	std::vector<float> pose_xyz (static_cast<size_t> (np) * nv * 3u, 0.0f);
	for (uint32_t f = 0u; f < np; f++)
	{
		for (uint32_t v = 0u; v < nv; v++)
		{
			const size_t o = (static_cast<size_t> (f) * nv + v) * 3u;
			pose_xyz[o + 0u] = verts[v].position[0];
			pose_xyz[o + 1u] = verts[v].position[1];
			pose_xyz[o + 2u] = verts[v].position[2] + ((f == 1u) ? 0.5f : 0.0f);
		}
	}
	const char                 *pnames[2] = {"stand1", "death1"};
	const qr_rig_bake_surface_t surf_in = {0u, nv, static_cast<uint32_t> (indices.size ()), indices.data ()};
	const qr_rig_bake_mesh_t    bmesh = {
		nv, np, pose_xyz.data (), pnames, 1u, &surf_in, QR_RIG_ARCHETYPE_AUTO, QR_RIG_BAKE_REFINE_HEAD_NECK, -1,
	};
	qr_rig_t *rig = QR_RigBaker_Bake (&bmesh, nullptr);
	Check (rig != nullptr, "QR_RigBaker_Bake succeeds on synthetic biped mesh");
	if (rig)
	{
		Check (rig->num_parts >= 4u && rig->num_vbo_verts == nv && rig->num_poses == np,
		       "Baked rig has valid part count, vertex count, and poses");
		uint8_t *blob = nullptr;
		size_t   bsz = 0u;
		Check (QR_Rig_Serialize (rig, &blob, &bsz) == 1 && blob != nullptr && bsz > 64u, "QR_Rig_Serialize succeeds");
		qr_rig_t *loaded = QR_Rig_Deserialize (blob, bsz, rig->mesh_topology_hash, nv);
		Check (loaded != nullptr && loaded->num_parts == rig->num_parts, "QR_Rig_Deserialize roundtrips cleanly");
		QR_Rig_Free (loaded);
		QR_Rig_FreeBuffer (blob);
	}
	QR_Rig_Free (rig);

	// Bounded-plane mesh cut with rig == nullptr + seam segment output (editor path)
	const qr_cut_surf_in_t csurf = {0u, nv, static_cast<uint32_t> (indices.size ()), indices.data ()};
	qr_cut_mesh_in_t       cin {};
	cin.rig = nullptr;
	cin.template_verts = verts.data ();
	cin.num_template_verts = nv;
	cin.surfaces = &csurf;
	cin.num_surfaces = 1u;
	cin.meat_uv_box[2] = 1.0f;
	cin.meat_uv_box[3] = 1.0f;

	qr_cut_piece_t body {};
	Check (QR_MeshCut_BuildInitialPiece (&cin, &body) == 1, "QR_MeshCut_BuildInitialPiece succeeds with rig==NULL");

	qr_cut_plane_def_t plane {};
	QR_DismemberPresets_InitDefaultCut (&plane, 0);
	plane.pos[1] = 12.0f;
	plane.pos[2] = 26.0f;
	plane.normal[0] = 0.0f;
	plane.normal[1] = 1.0f;
	plane.normal[2] = 0.0f;
	plane.half_size[0] = 8.0f;
	plane.half_size[1] = 8.0f;
	plane.depth = 16.0f;

	qr_cut_piece_t           kept {}, det {};
	qr_cut_seam_seg_t       *seams = nullptr;
	uint32_t                 seam_cnt = 0u;
	const qr_cut_slice_plane_req_t sreq {nullptr, &body, &plane, nullptr, cin.meat_uv_box, 1};
	qr_cut_slice_plane_out_t sout {&kept, &det, &seams, &seam_cnt};
	const int                ok = QR_MeshCut_SliceByBoundedPlaneEx (&sreq, &sout);
	Check (ok == 1, "QR_MeshCut_SliceByBoundedPlaneEx succeeds on synthetic arm box");
	Check (kept.meat_cap.num_indices > 0u && det.meat_cap.num_indices > 0u,
	       "Bounded slice generates capped meat faces on both pieces");
	Check (seams != nullptr && seam_cnt > 0u, "Bounded slice outputs seam segments for editor overlay");

	QR_MeshCut_FreeSeamSegs (seams);
	QR_MeshCut_FreePiece (&kept);
	QR_MeshCut_FreePiece (&det);
	QR_MeshCut_FreePiece (&body);
}

void TestPrimaryIslandDominatesUntouchedBackpack ()
{
	// Primary body (1800 sq units) with an unwelded backpack (792 sq units, ~30.6% > 25% total) near the head:
	// slicing off the smaller head with an inverted normal must keep the large body intact.
	std::vector<QrVertex> verts;
	std::vector<uint32_t> indices;
	const float           z_rings[7] = {0.0f, 10.0f, 20.0f, 30.0f, 34.0f, 36.0f, 40.0f};
	const float           xy[4][2] = {{-5.0f, -5.0f}, {5.0f, -5.0f}, {5.0f, 5.0f}, {-5.0f, 5.0f}};
	const uint32_t        col_base = static_cast<uint32_t> (verts.size ());
	for (float zr : z_rings)
	{
		for (const auto &c : xy)
		{
			QrVertex v {};
			v.position[0] = c[0];
			v.position[1] = c[1];
			v.position[2] = zr;
			v.normal[2] = 1.0f;
			v.packedColor = 0xFFFFFFFFu;
			verts.push_back (v);
		}
	}
	for (uint32_t r = 0u; r < 6u; r++)
	{
		const uint32_t b = col_base + r * 4u;
		const uint32_t t = col_base + (r + 1u) * 4u;
		for (uint32_t c = 0u; c < 4u; c++)
		{
			const uint32_t cn = (c + 1u) & 3u;
			indices.push_back (b + c);
			indices.push_back (b + cn);
			indices.push_back (t + cn);
			indices.push_back (b + c);
			indices.push_back (t + cn);
			indices.push_back (t + c);
		}
	}
	// Bottom cap (z = 0) and top cap (z = 40)
	indices.push_back (col_base + 0u);
	indices.push_back (col_base + 2u);
	indices.push_back (col_base + 1u);
	indices.push_back (col_base + 0u);
	indices.push_back (col_base + 3u);
	indices.push_back (col_base + 2u);
	const uint32_t top = col_base + 6u * 4u;
	indices.push_back (top + 0u);
	indices.push_back (top + 1u);
	indices.push_back (top + 2u);
	indices.push_back (top + 0u);
	indices.push_back (top + 2u);
	indices.push_back (top + 3u);

	AppendBox ({{-12.0f, 0.0f, 30.0f}, {3.0f, 6.0f, 9.0f}}, verts, indices); // unwelded backpack: x in [-15, -9], z in [21, 39]

	const uint32_t         nv = static_cast<uint32_t> (verts.size ());
	const qr_cut_surf_in_t csurf = {0u, nv, static_cast<uint32_t> (indices.size ()), indices.data ()};
	qr_cut_mesh_in_t       cin {};
	cin.template_verts = verts.data ();
	cin.num_template_verts = nv;
	cin.surfaces = &csurf;
	cin.num_surfaces = 1u;
	cin.meat_uv_box[2] = 1.0f;
	cin.meat_uv_box[3] = 1.0f;

	qr_cut_piece_t body {};
	Check (QR_MeshCut_BuildInitialPiece (&cin, &body) == 1,
	       "TestPrimaryIslandDominatesUntouchedBackpack: BuildInitialPiece succeeds");

	qr_cut_plane_def_t head_cut {};
	QR_DismemberPresets_InitDefaultCut (&head_cut, 0);
	std::snprintf (head_cut.name, sizeof (head_cut.name), "head");
	head_cut.pos[0] = 0.0f;
	head_cut.pos[1] = 0.0f;
	head_cut.pos[2] = 35.0f;
	// Inverted normal pointing into the torso, restricted in X/Y so it only slices the primary body column.
	head_cut.normal[0] = 0.0f;
	head_cut.normal[1] = 0.0f;
	head_cut.normal[2] = -1.0f;
	head_cut.half_size[0] = 5.5f;
	head_cut.half_size[1] = 5.5f;
	head_cut.depth = 12.0f;

	qr_cut_piece_t kept {}, det {};
	const int      ok = QR_MeshCut_SliceByBoundedPlane (nullptr, &body, &head_cut, cin.meat_uv_box, &kept, &det);
	Check (ok == 1, "Primary island cut with inverted normal succeeds");
	if (ok == 1)
	{
		auto piece_z_range = [] (const qr_cut_piece_t &pc, float &out_zmin, float &out_zmax) {
			out_zmin = 1e30f;
			out_zmax = -1e30f;
			for (uint32_t s = 0u; s < pc.num_surfaces; s++)
			{
				const qr_cut_surface_t &ss = pc.surfaces[s];
				for (uint32_t v = 0u; v < ss.num_verts; v++)
				{
					const float z = ss.verts[v].ref_pos[2];
					if (z < out_zmin)
						out_zmin = z;
					if (z > out_zmax)
						out_zmax = z;
				}
			}
		};
		float k_min_z = 0.0f, k_max_z = 0.0f, d_min_z = 0.0f, d_max_z = 0.0f;
		piece_z_range (kept, k_min_z, k_max_z);
		piece_z_range (det, d_min_z, d_max_z);
		Check (k_min_z < 1.0f && d_min_z > 34.0f && d_max_z > 39.0f,
		       "Primary body stays in kept while smaller head goes to detached even with large backpack island");
	}
	QR_MeshCut_FreePiece (&kept);
	QR_MeshCut_FreePiece (&det);
	QR_MeshCut_FreePiece (&body);
}

void TestBodyParentedCutAfterBodySplit ()
{
	std::vector<QrVertex> verts;
	std::vector<uint32_t> indices;
	AppendBox ({{0.0f, 0.0f, 5.0f}, {6.0f, 6.0f, 25.0f}}, verts, indices); // z in [-20, 30]

	const uint32_t         nv = static_cast<uint32_t> (verts.size ());
	const qr_cut_surf_in_t csurf = {0u, nv, static_cast<uint32_t> (indices.size ()), indices.data ()};
	qr_cut_mesh_in_t       cin {};
	cin.template_verts = verts.data ();
	cin.num_template_verts = nv;
	cin.surfaces = &csurf;
	cin.num_surfaces = 1u;
	cin.meat_uv_box[2] = 1.0f;
	cin.meat_uv_box[3] = 1.0f;

	qr_cut_piece_t body {};
	Check (QR_MeshCut_BuildInitialPiece (&cin, &body) == 1,
	       "TestBodyParentedCutAfterBodySplit: BuildInitialPiece succeeds");

	qr_dismember_preset_t preset {};
	std::snprintf (preset.model_name, sizeof (preset.model_name), "progs/split_test.mdl");
	preset.num_cuts = 2u;

	QR_DismemberPresets_InitDefaultCut (&preset.cuts[0], 0);
	std::snprintf (preset.cuts[0].name, sizeof (preset.cuts[0].name), "body");
	preset.cuts[0].parent_piece = 0;
	preset.cuts[0].pos[2] = 10.0f;
	preset.cuts[0].normal[0] = 0.0f;
	preset.cuts[0].normal[1] = 0.0f;
	preset.cuts[0].normal[2] = 1.0f;
	preset.cuts[0].half_size[0] = 10.0f;
	preset.cuts[0].half_size[1] = 10.0f;
	preset.cuts[0].depth = 12.0f;

	QR_DismemberPresets_InitDefaultCut (&preset.cuts[1], 1);
	std::snprintf (preset.cuts[1].name, sizeof (preset.cuts[1].name), "head_tip");
	preset.cuts[1].parent_piece = 0; // parent: "body", physically lives on detached half z in [10, 30]
	preset.cuts[1].pos[2] = 22.0f;
	preset.cuts[1].normal[0] = 0.0f;
	preset.cuts[1].normal[1] = 0.0f;
	preset.cuts[1].normal[2] = 1.0f;
	preset.cuts[1].half_size[0] = 10.0f;
	preset.cuts[1].half_size[1] = 10.0f;
	preset.cuts[1].depth = 12.0f;

	qr_cut_piece_t                 pieces[QR_CUT_MAX_PIECES] {};
	const qr_cut_preset_zone_req_t zreq {nullptr, &body, &preset, cin.meat_uv_box, QR_DISMEMBER_FULL};
	qr_cut_preset_zone_out_t       zout {pieces, nullptr, nullptr, QR_CUT_MAX_PIECES, 0u};
	const int                      np = QR_MeshCut_ApplyPresetZone (&zreq, &zout);
	Check (np == 3, "Body-parented limb cut on detached half after body split yields 3 pieces");
	QR_MeshCut_FreePieces (pieces, static_cast<uint32_t> (np > 0 ? np : 0));
	QR_MeshCut_FreePiece (&body);
}

} // namespace

int main ()
{
	TestYamlAndBasisRoundTrip ();
	TestGenericRigBakerAndMeshCut ();
	TestPrimaryIslandDominatesUntouchedBackpack ();
	TestBodyParentedCutAfterBodySplit ();
	if (g_failures > 0)
	{
		std::cerr << g_failures << " check(s) failed\n";
		return 1;
	}
	std::cout << "qray_dismember_tests PASSED\n";
	return 0;
}
