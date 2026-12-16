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

#include <qray/physics.h>

#include <cmath>
#include <cstdint>
#include <iostream>
#include <vector>

namespace
{

int g_failures = 0;

void Check (bool condition, const char *message)
{
	if (!condition)
	{
		std::cerr << "FAIL: " << message << "\n";
		g_failures++;
	}
}

void BuildBoxMesh (float hx, float hy, float hz, std::vector<float> &verts, std::vector<uint32_t> &indices)
{
	const float p[8][3] = {
		{-hx, -hy, -hz}, {+hx, -hy, -hz}, {+hx, +hy, -hz}, {-hx, +hy, -hz},
		{-hx, -hy, +hz}, {+hx, -hy, +hz}, {+hx, +hy, +hz}, {-hx, +hy, +hz},
	};
	for (const auto &v : p)
	{
		verts.push_back (v[0]);
		verts.push_back (v[1]);
		verts.push_back (v[2]);
	}
	const uint32_t faces[12][3] = {
		{0, 2, 1}, {0, 3, 2}, {4, 5, 6}, {4, 6, 7},
		{0, 1, 5}, {0, 5, 4}, {3, 7, 6}, {3, 6, 2},
		{0, 4, 7}, {0, 7, 3}, {1, 2, 6}, {1, 6, 5},
	};
	for (const auto &f : faces)
	{
		indices.push_back (f[0]);
		indices.push_back (f[1]);
		indices.push_back (f[2]);
	}
}

void BuildTestWorldFloor ()
{
	const float verts[] = {
		-512.0f, -512.0f, 0.0f, 512.0f, -512.0f, 0.0f, 512.0f, 512.0f, 0.0f, -512.0f, 512.0f, 0.0f,
	};
	const uint32_t       indices[] = {0u, 1u, 2u, 0u, 2u, 3u};
	const qr_mesh_desc_t mesh = {verts, 4u, indices, 6u};
	QR_PhysicsCore_SetWorldMesh (&mesh);
}

void TestDropAndSleep ()
{
	const float    start[3] = {-128.0f, 0.0f, 64.0f};
	const float    half[3] = {8.0f, 8.0f, 8.0f};
	const uint32_t body = QR_PhysicsCore_CreateTestBoxBody (start, half, 40.0f);
	Check (body != 0u, "CreateTestBoxBody succeeds");

	for (int f = 0; f < 180; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);

	float pos[3] {};
	int   active = 1;
	Check (QR_PhysicsCore_GetTestBodyState (body, pos, &active) != 0, "GetTestBodyState returns resting box");
	Check (pos[2] >= 7.2f && pos[2] <= 9.0f, "Box rests cleanly on z=0 floor");
	Check (active == 0, "Box automatically sleeps after settling");
	QR_PhysicsCore_DestroyTestBody (body);
}

void TestKinematicLiftWakeAndDoorPush ()
{
	std::vector<float>    plat_v, door_v;
	std::vector<uint32_t> plat_i, door_i;
	BuildBoxMesh (48.0f, 48.0f, 4.0f, plat_v, plat_i);
	BuildBoxMesh (8.0f, 48.0f, 32.0f, door_v, door_i);

	const float    box_pos[3] = {-200.0f, -200.0f, 16.0f};
	const float    box_half[3] = {8.0f, 8.0f, 8.0f};
	const uint32_t plat_box = QR_PhysicsCore_CreateTestBoxBody (box_pos, box_half, 40.0f);

	qr_kinematic_sync_t sync[2] {};
	sync[0].brush_key = 101ull;
	sync[0].mesh = {plat_v.data (), static_cast<uint32_t> (plat_v.size () / 3u), plat_i.data (),
	                static_cast<uint32_t> (plat_i.size ())};
	sync[0].origin_qu[0] = -200.0f;
	sync[0].origin_qu[1] = -200.0f;
	sync[0].origin_qu[2] = 4.0f;

	sync[1].brush_key = 102ull;
	sync[1].mesh = {door_v.data (), static_cast<uint32_t> (door_v.size () / 3u), door_i.data (),
	                static_cast<uint32_t> (door_i.size ())};
	sync[1].origin_qu[0] = 160.0f;
	sync[1].origin_qu[1] = 0.0f;
	sync[1].origin_qu[2] = 32.0f;

	const float    door_box_start[3] = {190.0f, 0.0f, 24.0f};
	const uint32_t door_box = QR_PhysicsCore_CreateTestBoxBody (door_box_start, box_half, 35.0f);

	for (int f = 0; f < 150; f++)
	{
		QR_PhysicsCore_SyncKinematicBrushes (sync, 2u, 1.0f / 60.0f);
		QR_PhysicsCore_Step (1.0f / 60.0f);
	}

	for (int f = 0; f < 90; f++)
	{
		if (f < 60)
		{
			sync[0].origin_qu[2] += 0.8f;
			sync[1].origin_qu[0] += 1.33f;
		}
		QR_PhysicsCore_SyncKinematicBrushes (sync, 2u, 1.0f / 60.0f);
		QR_PhysicsCore_Step (1.0f / 60.0f);
	}

	float p_plat[3] {}, p_door[3] {};
	QR_PhysicsCore_GetTestBodyState (plat_box, p_plat, nullptr);
	QR_PhysicsCore_GetTestBodyState (door_box, p_door, nullptr);
	Check (p_plat[2] >= 60.0f, "Sleeping box wakes up and rides kinematic lift");
	Check (p_door[0] >= 225.0f, "Moving kinematic door pushes dynamic body");

	QR_PhysicsCore_DestroyTestBody (plat_box);
	QR_PhysicsCore_DestroyTestBody (door_box);
}

void TestCustomScaleUnitConfig ()
{
	qr_physics_config_t cfg {};
	cfg.meters_per_unit = 0.1f; // 10 units = 1 meter -> higher gravity acceleration in units/s^2
	QR_PhysicsCore_InitEx (&cfg);
	BuildTestWorldFloor ();

	const float    start[3] = {0.0f, 0.0f, 100.0f};
	const float    half[3] = {5.0f, 5.0f, 5.0f};
	const uint32_t body = QR_PhysicsCore_CreateTestBoxBody (start, half, 20.0f);
	Check (body != 0u, "Body created with custom meters_per_unit");

	for (int f = 0; f < 30; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);
	float pos_custom[3] {};
	QR_PhysicsCore_GetTestBodyState (body, pos_custom, nullptr);
	QR_PhysicsCore_DestroyTestBody (body);

	QR_PhysicsCore_ClearDynamic ();
	QR_PhysicsCore_Shutdown ();

	// With mpu=0.1, g=20 m/s^2 = 200 units/s^2 -> drop in 0.5s is ~25 units (from 100 down to ~75),
	// whereas mpu=0.025 (g=800 units/s^2) hits the floor in <0.5s.
	Check (pos_custom[2] > 65.0f && pos_custom[2] < 85.0f, "Custom meters_per_unit governs simulation scale");
}

void TestBuildChunkDebugColliderBeforeAndAfterInit ()
{
	const float cx = 10.0f, cy = -5.0f, cz = 4.0f;
	const float h = 6.0f;
	const float pts[24] = {
		cx - h, cy - h, cz - h, cx + h, cy - h, cz - h, cx + h, cy + h, cz - h, cx - h, cy + h, cz - h,
		cx - h, cy - h, cz + h, cx + h, cy - h, cz + h, cx + h, cy + h, cz + h, cx - h, cy + h, cz + h,
	};
	qr_chunk_collider_debug_in_t in {};
	in.points_local_qu = pts;
	in.num_points = 8u;
	in.half_extents_qu[0] = h;
	in.half_extents_qu[1] = h;
	in.half_extents_qu[2] = h;
	in.meters_per_unit = QR_PHYSICS_DEFAULT_METERS_PER_UNIT;

	qr_physics_debug_segment_t    segs[64] {};
	uint32_t                      total_edges = 0u;
	qr_chunk_collider_debug_out_t out {};
	out.edges = segs;
	out.max_edges = 64u;
	out.out_total_edges = &total_edges;

	// Must work cleanly before QR_PhysicsCore_Init (and leave no leaked Factory for LSan).
	Check (QR_PhysicsCore_BuildChunkDebugCollider (&in, &out) == 1,
	       "BuildChunkDebugCollider succeeds standalone before Init");
	Check (out.collider.shape_type == QR_PHYS_DEBUG_SHAPE_CONVEX_HULL && total_edges >= 12u,
	       "Off-origin cube produces Jolt CONVEX_HULL edges");

	bool aligned = (total_edges > 0u);
	for (uint32_t i = 0u; i < total_edges && i < 64u; i++)
	{
		for (const float *pt : {segs[i].p0_qu, segs[i].p1_qu})
		{
			if (pt[0] < cx - h - 0.5f || pt[0] > cx + h + 0.5f ||
			    pt[1] < cy - h - 0.5f || pt[1] > cy + h + 0.5f ||
			    pt[2] < cz - h - 0.5f || pt[2] > cz + h + 0.5f)
			{
				aligned = false;
			}
		}
	}
	Check (aligned, "BuildChunkDebugCollider edges stay aligned in caller local space (COM preserved)");

	const float deg_pts[6] = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
	in.points_local_qu = deg_pts;
	in.num_points = 2u;
	in.half_extents_qu[0] = 3.0f;
	in.half_extents_qu[1] = 4.0f;
	in.half_extents_qu[2] = 5.0f;
	Check (QR_PhysicsCore_BuildChunkDebugCollider (&in, &out) == 1,
	       "Degenerate point cloud falls back cleanly");
	Check (out.collider.shape_type == QR_PHYS_DEBUG_SHAPE_BOX && total_edges == 12u,
	       "Degenerate point cloud yields BOX with 12 wireframe edges");
}

void TestCollectDebugCollidersBrushesAndTestBoxes ()
{
	QR_PhysicsCore_Init ();
	BuildTestWorldFloor ();

	std::vector<float>    brush_v;
	std::vector<uint32_t> brush_i;
	BuildBoxMesh (24.0f, 24.0f, 8.0f, brush_v, brush_i);

	qr_kinematic_sync_t sync {};
	sync.brush_key = 777ull;
	sync.mesh = {brush_v.data (), static_cast<uint32_t> (brush_v.size () / 3u), brush_i.data (),
	             static_cast<uint32_t> (brush_i.size ())};
	sync.origin_qu[0] = 64.0f;
	sync.origin_qu[1] = -32.0f;
	sync.origin_qu[2] = 8.0f;
	QR_PhysicsCore_SyncKinematicBrushes (&sync, 1u, 1.0f / 60.0f);

	const float    box_start[3] = {0.0f, 0.0f, 16.0f};
	const float    box_half[3] = {8.0f, 8.0f, 8.0f};
	const uint32_t box_id = QR_PhysicsCore_CreateTestBoxBody (box_start, box_half, 20.0f);

	uint32_t                 total_all = 0u;
	qr_physics_debug_query_t count_q {};
	count_q.category_mask = QR_PHYS_DEBUG_ALL;
	count_q.out_total_colliders = &total_all;
	const uint32_t count_ret = QR_PhysicsCore_CollectDebugColliders (&count_q);
	Check (count_ret == 2u && total_all == 2u, "Count query reports 1 kinematic brush + 1 test box");

	std::vector<qr_physics_debug_collider_t> cols (4u);
	qr_physics_debug_query_t                 fill_q {};
	fill_q.category_mask = QR_PHYS_DEBUG_KINEMATIC_BRUSHES | QR_PHYS_DEBUG_GENERIC_BODIES;
	fill_q.colliders = cols.data ();
	fill_q.max_colliders = 4u;
	fill_q.out_total_colliders = &total_all;
	const uint32_t filled = QR_PhysicsCore_CollectDebugColliders (&fill_q);
	Check (filled == 2u, "Filled query retrieves both colliders");

	bool saw_brush = false;
	bool saw_box = false;
	for (uint32_t i = 0u; i < filled; i++)
	{
		if (cols[i].category == QR_PHYS_DEBUG_CAT_KINEMATIC_BRUSH && cols[i].source_id == 777ull)
		{
			saw_brush = (cols[i].shape_type == QR_PHYS_DEBUG_SHAPE_AABB &&
			             cols[i].bounds_min_qu[0] <= 41.0f && cols[i].bounds_max_qu[0] >= 87.0f);
		}
		else if (cols[i].category == QR_PHYS_DEBUG_CAT_GENERIC_BODY && cols[i].source_id == box_id)
		{
			saw_box = (cols[i].shape_type == QR_PHYS_DEBUG_SHAPE_BOX &&
			           std::fabs (cols[i].half_extents_qu[0] - 8.0f) < 0.1f &&
			           (cols[i].flags & QR_PHYS_DEBUG_FLAG_SLEEPING) == 0u);
		}
	}
	Check (saw_brush, "Kinematic brush debug AABB matches world placement");
	Check (saw_box, "Active test box debug collider matches half extents and active flag");

	for (int f = 0; f < 180; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);

	fill_q.category_mask = QR_PHYS_DEBUG_GENERIC_BODIES;
	const uint32_t box_only = QR_PhysicsCore_CollectDebugColliders (&fill_q);
	Check (box_only == 1u && (cols[0].flags & QR_PHYS_DEBUG_FLAG_SLEEPING) != 0u,
	       "Category filter isolates settled box with SLEEPING flag");

	QR_PhysicsCore_DestroyTestBody (box_id);
	QR_PhysicsCore_ClearDynamic ();
	QR_PhysicsCore_Shutdown ();
}

} // namespace

int main ()
{
	TestBuildChunkDebugColliderBeforeAndAfterInit ();

	QR_PhysicsCore_Init ();
	BuildTestWorldFloor ();
	TestDropAndSleep ();
	TestKinematicLiftWakeAndDoorPush ();
	QR_PhysicsCore_ClearDynamic ();
	QR_PhysicsCore_Shutdown ();

	TestCustomScaleUnitConfig ();
	TestCollectDebugCollidersBrushesAndTestBoxes ();

	if (g_failures > 0)
	{
		std::cerr << g_failures << " check(s) failed\n";
		return 1;
	}
	std::cout << "qray_physics_world_tests PASSED\n";
	return 0;
}
