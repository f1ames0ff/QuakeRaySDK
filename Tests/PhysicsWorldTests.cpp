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

#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <iostream>
#include <mutex>
#include <thread>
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

struct ExternalQueuePool
{
	struct WorkItem
	{
		qr_physics_job_fn fn = nullptr;
		void             *ctx = nullptr;
	};

	std::mutex              mutex;
	std::condition_variable cv;
	std::deque<WorkItem>    queue;
	bool                    stop = false;
	std::vector<std::thread> workers;
	std::atomic<uint32_t>   submittedCount {0u};

	explicit ExternalQueuePool (size_t workerCount)
	{
		for (size_t i = 0; i < workerCount; ++i)
		{
			workers.emplace_back ([this] () { WorkerMain (); });
		}
	}

	~ExternalQueuePool ()
	{
		{
			std::lock_guard<std::mutex> lock (mutex);
			stop = true;
		}
		cv.notify_all ();
		for (std::thread &worker : workers)
		{
			if (worker.joinable ())
				worker.join ();
		}
	}

	void WorkerMain ()
	{
		for (;;)
		{
			WorkItem item;
			{
				std::unique_lock<std::mutex> lock (mutex);
				cv.wait (lock, [this] () { return stop || !queue.empty (); });
				if (stop && queue.empty ())
					return;
				item = queue.front ();
				queue.pop_front ();
			}
			if (item.fn != nullptr)
				item.fn (item.ctx);
		}
	}

	static int Submit (qr_physics_job_fn fn, void *jobCtx, void *userData)
	{
		auto *self = static_cast<ExternalQueuePool *> (userData);
		if (self == nullptr || fn == nullptr)
			return 0;
		{
			std::lock_guard<std::mutex> lock (self->mutex);
			if (self->stop)
				return 0;
			self->queue.push_back ({fn, jobCtx});
		}
		self->submittedCount.fetch_add (1u, std::memory_order_relaxed);
		self->cv.notify_one ();
		return 1;
	}

	static int GetConcurrency (void *userData)
	{
		auto *self = static_cast<const ExternalQueuePool *> (userData);
		return self ? static_cast<int> (self->workers.size ()) : 1;
	}
};

void TestExternalJobSystemWorkers ()
{
	ExternalQueuePool pool (4u);
	qr_physics_config_t cfg {};
	cfg.submit_job = &ExternalQueuePool::Submit;
	cfg.get_max_concurrency = &ExternalQueuePool::GetConcurrency;
	cfg.job_user_data = &pool;
	QR_PhysicsCore_InitEx (&cfg);
	BuildTestWorldFloor ();

	const float           half[3] = {8.0f, 8.0f, 8.0f};
	std::vector<uint32_t> bodies;
	for (int i = 0; i < 6; ++i)
	{
		const float start[3] = {-160.0f + float (i) * 48.0f, 32.0f, 48.0f + float (i) * 8.0f};
		const uint32_t body = QR_PhysicsCore_CreateTestBoxBody (start, half, 35.0f);
		Check (body != 0u, "External job system creates falling body");
		bodies.push_back (body);
	}

	for (int f = 0; f < 180; ++f)
		QR_PhysicsCore_Step (1.0f / 60.0f);

	Check (pool.submittedCount.load (std::memory_order_relaxed) > 0u,
	       "External job system dispatches Jolt jobs to host workers");
	for (uint32_t body : bodies)
	{
		float pos[3] {};
		int   active = 1;
		Check (QR_PhysicsCore_GetTestBodyState (body, pos, &active) != 0, "External job body valid");
		Check (pos[2] >= 7.0f && pos[2] <= 9.0f, "External job body settles on z=0 floor");
		Check (active == 0, "External job body sleeps after settling");
		QR_PhysicsCore_DestroyTestBody (body);
	}

	QR_PhysicsCore_ClearDynamic ();
	QR_PhysicsCore_Shutdown ();
}

int RejectAllExternalJobs (qr_physics_job_fn fn, void *jobCtx, void *userData)
{
	(void)fn;
	(void)jobCtx;
	auto *attempts = static_cast<std::atomic<uint32_t> *> (userData);
	if (attempts != nullptr)
		attempts->fetch_add (1u, std::memory_order_relaxed);
	return 0;
}

void TestExternalJobSystemInlineFallback ()
{
	std::atomic<uint32_t> attempts {0u};
	qr_physics_config_t   cfg {};
	cfg.submit_job = &RejectAllExternalJobs;
	cfg.job_user_data = &attempts;
	QR_PhysicsCore_InitEx (&cfg);
	BuildTestWorldFloor ();

	const float    start[3] = {64.0f, -64.0f, 64.0f};
	const float    half[3] = {8.0f, 8.0f, 8.0f};
	const uint32_t body = QR_PhysicsCore_CreateTestBoxBody (start, half, 40.0f);
	Check (body != 0u, "Inline fallback creates test body");

	for (int f = 0; f < 180; ++f)
		QR_PhysicsCore_Step (1.0f / 60.0f);

	float pos[3] {};
	int   active = 1;
	Check (attempts.load (std::memory_order_relaxed) > 0u, "Saturated queue triggers inline fallback path");
	Check (QR_PhysicsCore_GetTestBodyState (body, pos, &active) != 0, "Inline fallback body state valid");
	Check (pos[2] >= 7.0f && pos[2] <= 9.0f, "Inline fallback body settles on floor");
	Check (active == 0, "Inline fallback body sleeps cleanly");
	QR_PhysicsCore_DestroyTestBody (body);

	QR_PhysicsCore_ClearDynamic ();
	QR_PhysicsCore_Shutdown ();
}

} // namespace

void TestRigidBodiesBoxAndHullDropSleep ()
{
	QR_PhysicsCore_Init ();
	BuildTestWorldFloor ();

	qr_rigid_body_desc_t box {};
	box.user_tag = 10;
	box.shape_type = QR_RIGID_SHAPE_BOX;
	box.pos_qu[0] = -80.0f;
	box.pos_qu[2] = 64.0f;
	box.quat_xyzw[3] = 1.0f;
	box.half_extents_qu[0] = 12.0f;
	box.half_extents_qu[1] = 12.0f;
	box.half_extents_qu[2] = 12.0f;
	box.mass_kg = 20.0f;
	box.friction = 0.7f;
	box.restitution = 0.05f;
	box.linear_damping = 0.05f;
	box.angular_damping = 0.1f;
	box.gravity_factor = 1.0f;
	const uint32_t box_h = QR_PhysicsCore_CreateRigidBody (&box);

	const float hull_pts[24] = {
		-10, -10, -10, 10, -10, -10, 10, 10, -10, -10, 10, -10,
		-10, -10,  10, 10, -10,  10, 10, 10,  10, -10, 10,  10,
	};
	qr_rigid_body_desc_t hull = box;
	hull.user_tag = 11;
	hull.shape_type = QR_RIGID_SHAPE_CONVEX_HULL;
	hull.pos_qu[0] = 80.0f;
	hull.hull_points_local_qu = hull_pts;
	hull.num_hull_points = 8u;
	const uint32_t hull_h = QR_PhysicsCore_CreateRigidBody (&hull);
	Check (box_h != 0u && hull_h != 0u, "CreateRigidBody BOX and CONVEX_HULL succeed");

	for (int f = 0; f < 180; f++)
		QR_PhysicsCore_StepFixed (1.0f / 60.0f);

	qr_rigid_body_state_t bs {};
	qr_rigid_body_state_t hs {};
	Check (QR_PhysicsCore_GetRigidBodyState (box_h, &bs) != 0 && QR_PhysicsCore_GetRigidBodyState (hull_h, &hs) != 0,
	       "GetRigidBodyState succeeds for box and hull");
	Check (bs.pos_qu[2] >= 11.0f && bs.pos_qu[2] <= 13.0f && bs.is_active == 0 && bs.has_ground_contact == 1,
	       "BOX drops onto floor, reports ground contact, and sleeps");
	Check (hs.pos_qu[2] >= 9.0f && hs.pos_qu[2] <= 11.0f && hs.is_active == 0 && hs.has_ground_contact == 1,
	       "CONVEX_HULL drops onto floor, reports ground contact, and sleeps");

	qr_physics_stats_t stats {};
	QR_PhysicsCore_GetStats (&stats);
	Check (stats.active_rigid_bodies == 2u && stats.sleeping_rigid_bodies == 2u, "Stats count sleeping rigid bodies");

	QR_PhysicsCore_ClearDynamic ();
	QR_PhysicsCore_Shutdown ();
}

void TestRigidBodyCylinderRoll ()
{
	QR_PhysicsCore_Init ();
	BuildTestWorldFloor ();

	qr_rigid_body_desc_t cyl {};
	cyl.user_tag = 20;
	cyl.shape_type = QR_RIGID_SHAPE_CYLINDER;
	cyl.pos_qu[2] = 20.0f;
	cyl.quat_xyzw[3] = 1.0f;
	cyl.radius_qu = 12.0f;
	cyl.half_height_qu = 20.0f;
	cyl.cylinder_axis = 2;
	cyl.half_extents_qu[0] = 12.0f;
	cyl.half_extents_qu[1] = 12.0f;
	cyl.half_extents_qu[2] = 20.0f;
	cyl.mass_kg = 25.0f;
	cyl.friction = 0.65f;
	cyl.restitution = 0.1f;
	cyl.linear_damping = 0.04f;
	cyl.angular_damping = 0.08f;
	cyl.gravity_factor = 1.0f;
	const uint32_t h = QR_PhysicsCore_CreateRigidBody (&cyl);
	Check (h != 0u, "CreateRigidBody CYLINDER succeeds");

	for (int f = 0; f < 60; f++)
		QR_PhysicsCore_StepFixed (1.0f / 60.0f);

	const float imp[3] = {180.0f, 0.0f, 0.0f};
	const float pt[3] = {0.0f, 0.0f, 36.0f};
	QR_PhysicsCore_ApplyRigidBodyImpulse (h, imp, pt);

	for (int f = 0; f < 120; f++)
		QR_PhysicsCore_StepFixed (1.0f / 60.0f);

	qr_rigid_body_state_t s {};
	QR_PhysicsCore_GetRigidBodyState (h, &s);
	const bool tilted = std::fabs (s.quat_xyzw[0]) + std::fabs (s.quat_xyzw[1]) > 0.25f;
	Check (s.pos_qu[0] > 40.0f && tilted, "Vertical Z-axis CYLINDER tips and rolls under lateral off-center impulse");

	QR_PhysicsCore_ClearDynamic ();
	QR_PhysicsCore_Shutdown ();
}

void TestRigidBodyStackWakeAndMotionSwitch ()
{
	QR_PhysicsCore_Init ();
	BuildTestWorldFloor ();

	qr_rigid_body_desc_t d {};
	d.shape_type = QR_RIGID_SHAPE_BOX;
	d.quat_xyzw[3] = 1.0f;
	d.half_extents_qu[0] = 12.0f;
	d.half_extents_qu[1] = 12.0f;
	d.half_extents_qu[2] = 12.0f;
	d.mass_kg = 20.0f;
	d.friction = 0.7f;
	d.gravity_factor = 1.0f;

	d.user_tag = 30;
	d.pos_qu[2] = 12.0f;
	const uint32_t bot = QR_PhysicsCore_CreateRigidBody (&d);
	d.user_tag = 31;
	d.pos_qu[2] = 36.0f;
	const uint32_t top = QR_PhysicsCore_CreateRigidBody (&d);

	for (int f = 0; f < 180; f++)
		QR_PhysicsCore_StepFixed (1.0f / 60.0f);

	qr_rigid_body_state_t top_s {};
	QR_PhysicsCore_GetRigidBodyState (top, &top_s);
	Check (top_s.is_active == 0 && top_s.pos_qu[2] > 34.0f, "Upper stacked box sleeps cleanly atop lower box");

	QR_PhysicsCore_DestroyRigidBody (bot);
	for (int f = 0; f < 90; f++)
		QR_PhysicsCore_StepFixed (1.0f / 60.0f);
	QR_PhysicsCore_GetRigidBodyState (top, &top_s);
	Check (top_s.pos_qu[2] < 14.0f, "Destroying lower box wakes upper sleeping box so it falls");

	QR_PhysicsCore_SetRigidBodyMotion (top, 1);
	const float target_pos[3] = {100.0f, 0.0f, 64.0f};
	const float id_q[4] = {0.0f, 0.0f, 0.0f, 1.0f};
	for (int f = 0; f < 30; f++)
	{
		QR_PhysicsCore_MoveRigidBodyKinematic (top, target_pos, id_q, 1.0f / 60.0f);
		QR_PhysicsCore_StepFixed (1.0f / 60.0f);
	}
	QR_PhysicsCore_GetRigidBodyState (top, &top_s);
	Check (top_s.is_kinematic == 1 && top_s.pos_qu[2] > 60.0f, "KINEMATIC switch moves body cleanly");

	QR_PhysicsCore_SetRigidBodyMotion (top, 0);
	for (int f = 0; f < 90; f++)
		QR_PhysicsCore_StepFixed (1.0f / 60.0f);
	QR_PhysicsCore_GetRigidBodyState (top, &top_s);
	Check (top_s.is_kinematic == 0 && top_s.pos_qu[2] < 14.0f, "Switching back to DYNAMIC lets body fall");

	QR_PhysicsCore_ClearDynamic ();
	QR_PhysicsCore_Shutdown ();
}

void TestRigidBodyContactQueueAndActors ()
{
	QR_PhysicsCore_Init ();
	BuildTestWorldFloor ();

	qr_rigid_body_desc_t d {};
	d.user_tag = 40;
	d.shape_type = QR_RIGID_SHAPE_BOX;
	d.pos_qu[2] = 120.0f;
	d.quat_xyzw[3] = 1.0f;
	d.half_extents_qu[0] = 12.0f;
	d.half_extents_qu[1] = 12.0f;
	d.half_extents_qu[2] = 12.0f;
	d.mass_kg = 20.0f;
	d.friction = 0.6f;
	d.gravity_factor = 1.0f;
	d.lin_vel_qu[2] = -200.0f;
	const uint32_t drop_h = QR_PhysicsCore_CreateRigidBody (&d);

	bool saw_impact = false;
	for (int f = 0; f < 120; f++)
	{
		QR_PhysicsCore_StepFixed (1.0f / 60.0f);
		qr_rigid_body_contact_t c {};
		while (QR_PhysicsCore_PopRigidBodyContact (&c) != 0)
		{
			if (c.handle == drop_h && c.user_tag == 40 && c.other_user_tag == -1 && c.closing_speed_qu >= 35.0f &&
			    c.normal_into_body[2] > 0.7f)
			{
				saw_impact = true;
			}
		}
	}
	Check (saw_impact, "PopRigidBodyContact reports high-speed floor impact with valid normal and world tag");

	// Monster actor knocks rigid body sideways.
	qr_rigid_body_desc_t crate = d;
	crate.user_tag = 41;
	crate.pos_qu[0] = 40.0f;
	crate.pos_qu[1] = 128.0f;
	crate.pos_qu[2] = 12.0f;
	crate.lin_vel_qu[2] = 0.0f;
	const uint32_t crate_h = QR_PhysicsCore_CreateRigidBody (&crate);

	// Crate under player feet must not be pushed down/rejected by player actor OnContactValidate.
	qr_rigid_body_desc_t step_crate = crate;
	step_crate.user_tag = 42;
	step_crate.pos_qu[0] = -128.0f;
	step_crate.pos_qu[1] = -128.0f;
	step_crate.pos_qu[2] = 12.0f;
	const uint32_t step_h = QR_PhysicsCore_CreateRigidBody (&step_crate);

	qr_kinematic_actor_sync_t actors[2] {};
	actors[0].actor_key = 1ull;
	actors[0].user_tag = 100;
	actors[0].is_player = 0;
	actors[0].center_qu[0] = 0.0f;
	actors[0].center_qu[1] = 128.0f;
	actors[0].center_qu[2] = 36.0f;
	actors[0].half_extents_qu[0] = 16.0f;
	actors[0].half_extents_qu[1] = 16.0f;
	actors[0].half_extents_qu[2] = 36.0f;

	actors[1].actor_key = 2ull;
	actors[1].user_tag = 0;
	actors[1].is_player = 1;
	actors[1].center_qu[0] = -128.0f;
	actors[1].center_qu[1] = -128.0f;
	actors[1].center_qu[2] = 58.0f;
	actors[1].half_extents_qu[0] = 16.0f;
	actors[1].half_extents_qu[1] = 16.0f;
	actors[1].half_extents_qu[2] = 36.0f;

	for (int f = 0; f < 60; f++)
	{
		actors[0].center_qu[0] += 1.5f;
		actors[1].center_qu[0] += 0.5f;
		actors[1].center_qu[2] = 56.0f;
		QR_PhysicsCore_SyncKinematicActors (actors, 2u, 1.0f / 60.0f);
		QR_PhysicsCore_StepFixed (1.0f / 60.0f);
	}

	qr_rigid_body_state_t cs {};
	qr_rigid_body_state_t ss {};
	QR_PhysicsCore_GetRigidBodyState (crate_h, &cs);
	QR_PhysicsCore_GetRigidBodyState (step_h, &ss);
	Check (cs.pos_qu[0] > 75.0f, "Monster KINEMATIC_ACTOR pushes RIGID_BODY");
	Check (std::fabs (ss.pos_qu[0] + 128.0f) < 1.0f, "Player KINEMATIC_ACTOR standing atop RIGID_BODY is ignored");

	// Also verify kinematic door pushes RIGID_BODY.
	std::vector<float>    dv;
	std::vector<uint32_t> di;
	BuildBoxMesh (8.0f, 32.0f, 32.0f, dv, di);
	qr_kinematic_sync_t door {};
	door.brush_key = 500ull;
	door.mesh = {dv.data (), static_cast<uint32_t> (dv.size () / 3u), di.data (), static_cast<uint32_t> (di.size ())};
	door.origin_qu[0] = 200.0f;
	door.origin_qu[1] = -128.0f;
	door.origin_qu[2] = 32.0f;
	qr_rigid_body_desc_t door_crate = crate;
	door_crate.user_tag = 43;
	door_crate.pos_qu[0] = 228.0f;
	door_crate.pos_qu[1] = -128.0f;
	door_crate.pos_qu[2] = 12.0f;
	const uint32_t door_h = QR_PhysicsCore_CreateRigidBody (&door_crate);
	for (int f = 0; f < 60; f++)
	{
		door.origin_qu[0] += 1.2f;
		QR_PhysicsCore_SyncKinematicBrushes (&door, 1u, 1.0f / 60.0f);
		QR_PhysicsCore_StepFixed (1.0f / 60.0f);
	}
	qr_rigid_body_state_t ds {};
	QR_PhysicsCore_GetRigidBodyState (door_h, &ds);
	Check (ds.pos_qu[0] > 260.0f, "Kinematic door pushes RIGID_BODY");

	QR_PhysicsCore_ClearDynamic ();
	QR_PhysicsCore_Shutdown ();
}

void TestRigidBodyZeroGravityAndFlatShard ()
{
	QR_PhysicsCore_Init ();
	BuildTestWorldFloor ();

	qr_rigid_body_desc_t float_b {};
	float_b.user_tag = 50;
	float_b.shape_type = QR_RIGID_SHAPE_BOX;
	float_b.pos_qu[2] = 100.0f;
	float_b.quat_xyzw[3] = 1.0f;
	float_b.half_extents_qu[0] = 8.0f;
	float_b.half_extents_qu[1] = 8.0f;
	float_b.half_extents_qu[2] = 8.0f;
	float_b.mass_kg = 10.0f;
	float_b.gravity_factor = 0.0f;
	const uint32_t fh = QR_PhysicsCore_CreateRigidBody (&float_b);

	const float flat_quad[12] = {-12, -12, 0, 12, -12, 0, 12, 12, 0, -12, 12, 0};
	qr_rigid_body_desc_t shard {};
	shard.user_tag = 51;
	shard.shape_type = QR_RIGID_SHAPE_CONVEX_HULL;
	shard.flags = QR_RIGID_FLAG_DEBRIS;
	shard.pos_qu[0] = 80.0f;
	shard.pos_qu[2] = 48.0f;
	shard.quat_xyzw[3] = 1.0f;
	shard.hull_points_local_qu = flat_quad;
	shard.num_hull_points = 4u;
	shard.half_extents_qu[0] = 12.0f;
	shard.half_extents_qu[1] = 12.0f;
	shard.half_extents_qu[2] = 1.0f;
	shard.mass_kg = 1.5f;
	shard.gravity_factor = 1.0f;
	const uint32_t sh = QR_PhysicsCore_CreateRigidBody (&shard);
	Check (fh != 0u && sh != 0u, "Zero-gravity box and flat 2D shard create cleanly");

	for (int f = 0; f < 120; f++)
		QR_PhysicsCore_StepFixed (1.0f / 60.0f);

	qr_rigid_body_state_t fs {};
	qr_rigid_body_state_t ss {};
	QR_PhysicsCore_GetRigidBodyState (fh, &fs);
	QR_PhysicsCore_GetRigidBodyState (sh, &ss);
	Check (std::fabs (fs.pos_qu[2] - 100.0f) < 0.25f, "gravity_factor=0 keeps body floating");
	if (!(ss.pos_qu[2] >= 0.0f && ss.pos_qu[2] < 5.0f))
		std::cerr << "  flat shard pos=(" << ss.pos_qu[0] << "," << ss.pos_qu[1] << "," << ss.pos_qu[2] << ") active=" << ss.is_active << "\n";
	Check (ss.pos_qu[2] >= 0.0f && ss.pos_qu[2] < 5.0f, "Extruded flat 2D polygon shard lands cleanly on floor");

	QR_PhysicsCore_ClearDynamic ();
	QR_PhysicsCore_Shutdown ();
}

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
	TestExternalJobSystemWorkers ();
	TestExternalJobSystemInlineFallback ();
	TestRigidBodiesBoxAndHullDropSleep ();
	TestRigidBodyCylinderRoll ();
	TestRigidBodyStackWakeAndMotionSwitch ();
	TestRigidBodyContactQueueAndActors ();
	TestRigidBodyZeroGravityAndFlatShard ();

	if (g_failures > 0)
	{
		std::cerr << g_failures << " check(s) failed\n";
		return 1;
	}
	std::cout << "qray_physics_world_tests PASSED\n";
	return 0;
}
