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
#include <cstring>
#include <iostream>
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

struct TestMonsterFixture
{
	qr_rig_t             *rig = nullptr;
	std::vector<QrVertex> template_verts;
	std::vector<uint32_t> indices;
};

struct MeshBuildInput
{
	std::vector<qr_md5_vert_in_t>   verts;
	std::vector<qr_md5_weight_in_t> weights;
	std::vector<uint32_t>           indices;
};

void AppendPartVerts (float cx, float cy, float cz, float r, uint32_t joint, MeshBuildInput &mesh)
{
	const float p[8][3] = {
		{cx - r, cy - r, cz - r}, {cx + r, cy - r, cz - r},
		{cx + r, cy + r, cz - r}, {cx - r, cy + r, cz - r},
		{cx - r, cy - r, cz + r}, {cx + r, cy - r, cz + r},
		{cx + r, cy + r, cz + r}, {cx - r, cy + r, cz + r},
	};
	const uint32_t base = static_cast<uint32_t> (mesh.verts.size ());
	for (const auto &pt : p)
	{
		qr_md5_vert_in_t v {};
		v.first_weight = static_cast<uint32_t> (mesh.weights.size ());
		v.num_weights = 1u;
		v.bind_pos[0] = pt[0];
		v.bind_pos[1] = pt[1];
		v.bind_pos[2] = pt[2];
		mesh.verts.push_back (v);
		mesh.weights.push_back ({joint, 1.0f});
	}
	const uint32_t f[12][3] = {
		{0, 2, 1}, {0, 3, 2}, {4, 5, 6}, {4, 6, 7},
		{0, 1, 5}, {0, 5, 4}, {3, 7, 6}, {3, 6, 2},
		{0, 4, 7}, {0, 7, 3}, {1, 2, 6}, {1, 6, 5},
	};
	for (const auto &tri : f)
	{
		mesh.indices.push_back (base + tri[0]);
		mesh.indices.push_back (base + tri[1]);
		mesh.indices.push_back (base + tri[2]);
	}
}

TestMonsterFixture BuildTestMonster ()
{
	const float q_id[4] = {0.0f, 0.0f, 0.0f, 1.0f};
	const float jpos[5][3] = {
		{0, 0, 20}, {0, 0, 36}, {0, 12, 38}, {0, -12, 38}, {0, 0, 6},
	};
	const char *names[5] = {"pelvis", "spine", "arm_l", "arm_r", "leg"};
	const int   pars[5] = {-1, 0, 1, 1, 0};

	float             bind_mats[5 * 12] {};
	qr_md5_joint_in_t joints[5] {};
	for (int j = 0; j < 5; j++)
	{
		QR_Rig_Mat34FromPosQuat (jpos[j], q_id, bind_mats + j * 12);
		joints[j] = {names[j], pars[j], bind_mats + j * 12};
	}

	MeshBuildInput mesh;
	AppendPartVerts (0, 0, 20, 4, 0u, mesh);
	AppendPartVerts (0, 0, 36, 4, 1u, mesh);
	AppendPartVerts (0, 12, 38, 3, 2u, mesh);
	AppendPartVerts (0, -12, 38, 3, 3u, mesh);
	AppendPartVerts (0, 0, 8, 4, 4u, mesh);

	float pose_mats[2 * 5 * 12] {};
	std::memcpy (pose_mats, bind_mats, sizeof (bind_mats));
	const float q_arm[4] = {0.0f, 0.0f, 0.382683f, 0.923880f};
	for (int j = 0; j < 5; j++)
		QR_Rig_Mat34FromPosQuat (jpos[j], (j == 2 || j == 3) ? q_arm : q_id, pose_mats + 5 * 12 + j * 12);

	const char          *pnames[2] = {"stand1", "death1"};
	qr_md5_surf_in_t     surf = {0u, static_cast<uint32_t> (mesh.verts.size ()),
	                             static_cast<uint32_t> (mesh.indices.size ()), mesh.indices.data (),
	                             mesh.verts.data (), static_cast<uint32_t> (mesh.weights.size ()), mesh.weights.data ()};
	qr_md5_build_desc_t  desc = {5u, joints, 1u, &surf, static_cast<uint32_t> (mesh.verts.size ()), 2u, pose_mats,
	                             pnames};

	TestMonsterFixture fix;
	fix.rig = QR_Rig_BuildFromMD5 (&desc);
	fix.template_verts.resize (mesh.verts.size ());
	for (size_t i = 0; i < mesh.verts.size (); i++)
	{
		fix.template_verts[i].position[0] = mesh.verts[i].bind_pos[0];
		fix.template_verts[i].position[1] = mesh.verts[i].bind_pos[1];
		fix.template_verts[i].position[2] = mesh.verts[i].bind_pos[2];
		fix.template_verts[i].normal[2] = 1.0f;
		fix.template_verts[i].packedColor = 0xffffffffu;
	}
	fix.indices = std::move (mesh.indices);
	return fix;
}

void BuildFloorAndWall ()
{
	// Floor at z=0 plus solid -X facing wall at x=+64
	const float verts[] = {
		-1024.0f, -1024.0f, 0.0f, 1024.0f, -1024.0f, 0.0f, 1024.0f, 1024.0f, 0.0f, -1024.0f, 1024.0f, 0.0f,
		64.0f,   -256.0f, 0.0f, 64.0f,   -256.0f, 256.0f, 64.0f,   256.0f, 256.0f, 64.0f,   256.0f, 0.0f,
	};
	const uint32_t       indices[] = {0u, 1u, 2u, 0u, 2u, 3u, 4u, 5u, 6u, 4u, 6u, 7u};
	const qr_mesh_desc_t mesh = {verts, 8u, indices, 12u};
	QR_PhysicsCore_SetWorldMesh (&mesh);
}

enum TestWeaponKind
{
	kWpnLight = 1,
	kWpnLowScale = 2,
	kWpnWallPin = 3,
	kWpnHeavyBlast = 4,
};

float TestImpulseScale (int wpn, void *)
{
	return (wpn == kWpnLowScale) ? 0.25f : 1.0f;
}

int TestSeverCount (int, float dmg, uint32_t, int is_large, int, int rem, void *)
{
	if (rem <= 0)
		return 0;
	if (is_large)
		return 1;
	return (dmg >= 60.0f && rem >= 2) ? 2 : 1;
}

uint32_t TestClassifyHit (int wpn, float dmg, int has_quad, void *)
{
	uint32_t f = 0u;
	if (wpn == kWpnWallPin)
		f |= QR_PHYSICS_HIT_WALL_PIN;
	if (wpn == kWpnHeavyBlast)
		f |= QR_PHYSICS_HIT_HEAVY_SEVER | QR_PHYSICS_HIT_EXPLOSION;
	else if (dmg >= 35.0f || (has_quad != 0 && dmg >= 20.0f))
		f |= QR_PHYSICS_HIT_HEAVY_SEVER;
	return f;
}

qr_ragdoll_spawn_desc_t MakeSpawnDesc (int entnum, const TestMonsterFixture &fix, float x, float z)
{
	qr_ragdoll_spawn_desc_t desc {};
	desc.entnum = entnum;
	desc.model_key = fix.rig;
	desc.rig = fix.rig;
	desc.total_mass_kg = 70.0f;
	desc.pose_dt = 0.1f;
	desc.entity_dt = 0.1f;
	desc.curr_entity_mat12[0] = 1.0f;
	desc.curr_entity_mat12[5] = 1.0f;
	desc.curr_entity_mat12[10] = 1.0f;
	desc.curr_entity_mat12[3] = x;
	desc.curr_entity_mat12[11] = z;
	std::memcpy (desc.prev_entity_mat12, desc.curr_entity_mat12, sizeof (desc.prev_entity_mat12));
	desc.template_verts = fix.template_verts.data ();
	desc.num_template_verts = static_cast<uint32_t> (fix.template_verts.size ());
	desc.impulse_scale = 1.0f;
	return desc;
}

void TestPolicyCallbacksAndWallPin (const TestMonsterFixture &fix)
{
	qr_physics_config_t cfg {};
	cfg.default_explosion_weapon_class = kWpnHeavyBlast;
	cfg.weapon_impulse_scale = &TestImpulseScale;
	cfg.compute_sever_count = &TestSeverCount;
	cfg.classify_hit = &TestClassifyHit;
	QR_PhysicsCore_InitEx (&cfg);
	QR_PhysicsCore_SetDismemberEnabled (1);
	BuildFloorAndWall ();

	// 1. Custom weapon_impulse_scale verification
	auto measure_dx = [&] (int eid, int wpn) {
		qr_ragdoll_spawn_desc_t d = MakeSpawnDesc (eid, fix, 0.0f, 32.0f);
		d.impulse.has_impulse = 1;
		d.impulse.is_direct_hit = 1;
		d.impulse.weapon_class = wpn;
		d.impulse.damage = 25.0f;
		d.impulse.hit_pos_qu[2] = 56.0f;
		d.impulse.hit_dir[0] = -1.0f;
		Check (QR_PhysicsCore_SpawnRagdoll (&d) == 1, "SpawnRagdoll succeeds for impulse test");
		for (int f = 0; f < 10; f++)
			QR_PhysicsCore_Step (1.0f / 60.0f);
		qr_ragdoll_render_t r {};
		QR_PhysicsCore_UpdateRagdollsSkinning (32);
		QR_PhysicsCore_GetRagdollRender (eid, fix.rig, &r);
		QR_PhysicsCore_RetireRagdoll (eid);
		return -r.pelvis_world_qu[0];
	};
	const float dx_full = measure_dx (1, kWpnLight);
	const float dx_low = measure_dx (2, kWpnLowScale);
	Check (dx_low > 0.0f && dx_low < dx_full * 0.55f, "Host weapon_impulse_scale callback scales knockback");

	// 2. Wall-pin + blast immunity
	qr_ragdoll_spawn_desc_t pin_d = MakeSpawnDesc (3, fix, 34.0f, 40.0f);
	pin_d.allow_wall_pin = 1;
	pin_d.tier_hint = 1;
	pin_d.impulse.has_impulse = 1;
	pin_d.impulse.is_direct_hit = 1;
	pin_d.impulse.weapon_class = kWpnWallPin;
	pin_d.impulse.damage = 18.0f;
	pin_d.impulse.hit_pos_qu[0] = 34.0f;
	pin_d.impulse.hit_pos_qu[1] = 12.0f;
	pin_d.impulse.hit_pos_qu[2] = 76.0f;
	pin_d.impulse.hit_dir[0] = 1.0f;
	Check (QR_PhysicsCore_SpawnRagdoll (&pin_d) == 1, "Spawn wall-pin candidate");
	for (int f = 0; f < 15; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);

	qr_wall_pin_event_t ev {};
	int                 got_pin = 0;
	while (QR_PhysicsCore_PopWallPinEvent (&ev))
	{
		if (ev.entnum == 3)
			got_pin = 1;
	}
	Check (got_pin == 1 && QR_PhysicsCore_IsRagdollWallPinned (3) == 1, "Wall-pin event emitted and state active");

	int         retired[4] {};
	const float blast[3] = {ev.pin_anchor_qu[0], ev.pin_anchor_qu[1], ev.pin_anchor_qu[2]};
	QR_PhysicsCore_ApplyExplosion (blast, 200.0f, 150.0f, 1, retired, 4);
	Check (QR_PhysicsCore_IsRagdollWallPinned (3) == 1, "Pinned ragdoll survives blast and remains pinned");

	QR_PhysicsCore_ClearDynamic ();
	QR_PhysicsCore_Shutdown ();
}

void TestDefaultNeutralPoliciesPostDeathHit (const TestMonsterFixture &fix)
{
	QR_PhysicsCore_Init ();
	QR_PhysicsCore_SetDismemberEnabled (1);
	BuildFloorAndWall ();

	const qr_cut_surf_in_t surf_in = {0u, static_cast<uint32_t> (fix.template_verts.size ()),
	                                  static_cast<uint32_t> (fix.indices.size ()), fix.indices.data ()};
	qr_ragdoll_spawn_desc_t d = MakeSpawnDesc (10, fix, 0.0f, 30.0f);
	d.surfaces = &surf_in;
	d.num_surfaces = 1u;
	d.meat_uv_box[2] = 1.0f;
	d.meat_uv_box[3] = 1.0f;
	Check (QR_PhysicsCore_SpawnRagdoll (&d) == 1, "Spawn ragdoll under default SDK config");
	for (int f = 0; f < 25; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);

	qr_ragdoll_render_t r {};
	QR_PhysicsCore_UpdateRagdollsSkinning (32);
	Check (QR_PhysicsCore_GetRagdollRender (10, fix.rig, &r) == 1, "Ragdoll render active");

	const float s[3] = {r.pelvis_world_qu[0] - 80.0f, r.pelvis_world_qu[1], r.pelvis_world_qu[2] + 4.0f};
	const float e[3] = {r.pelvis_world_qu[0] + 80.0f, r.pelvis_world_qu[1], r.pelvis_world_qu[2] + 4.0f};
	int         hit_ent = -1, retired_cnt = 0, severed = 0;
	float       hit_pos[3] {};
	const qr_physics_hit_ray_desc_t rdesc {
		{s[0], s[1], s[2]}, {e[0], e[1], e[2]}, 4.0f, 50.0f, -1, 0, 0, 123u, 1,
	};
	qr_physics_hit_ray_out_t rout {&hit_ent, nullptr, &retired_cnt, hit_pos, &severed, 0};
	const int                hit = QR_PhysicsCore_ApplyHitRay (&rdesc, &rout);
	Check (hit == 1 && hit_ent == 10, "Default SDK hit ray detects settled ragdoll");

	QR_PhysicsCore_ClearDynamic ();
	QR_PhysicsCore_Shutdown ();
}

void TestRagdollUnderwaterSlowSinking (const TestMonsterFixture &fix)
{
	QR_PhysicsCore_Init ();
	QR_PhysicsCore_SetDismemberEnabled (1);
	BuildFloorAndWall ();

	qr_ragdoll_spawn_desc_t air_d = MakeSpawnDesc (20, fix, -120.0f, 160.0f);
	qr_ragdoll_spawn_desc_t water_d = MakeSpawnDesc (21, fix, 160.0f, 160.0f);
	Check (QR_PhysicsCore_SpawnRagdoll (&air_d) == 1, "Spawn air ragdoll for sinking comparison");
	Check (QR_PhysicsCore_SpawnRagdoll (&water_d) == 1, "Spawn water ragdoll for sinking comparison");
	QR_PhysicsCore_SetRagdollLiquid (21, 1);

	for (int f = 0; f < 30; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);

	qr_ragdoll_render_t air30 {};
	qr_ragdoll_render_t water30 {};
	QR_PhysicsCore_UpdateRagdollsSkinning (32);
	Check (QR_PhysicsCore_GetRagdollRender (20, fix.rig, &air30) == 1, "Air ragdoll render at 0.5s");
	Check (QR_PhysicsCore_GetRagdollRender (21, fix.rig, &water30) == 1, "Water ragdoll render at 0.5s");
	Check (air30.pelvis_world_qu[2] + 35.0f < water30.pelvis_world_qu[2],
	       "Water ragdoll must sink markedly slower than air ragdoll at 0.5s");
	Check (water30.pelvis_world_qu[2] < 178.0f && water30.pelvis_world_qu[2] > 120.0f,
	       "Water ragdoll must begin gentle downward sink at 0.5s");

	for (int f = 0; f < 60; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);

	qr_ragdoll_render_t air90 {};
	qr_ragdoll_render_t water90 {};
	QR_PhysicsCore_UpdateRagdollsSkinning (32);
	Check (QR_PhysicsCore_GetRagdollRender (20, fix.rig, &air90) == 1, "Air ragdoll render at 1.5s");
	Check (QR_PhysicsCore_GetRagdollRender (21, fix.rig, &water90) == 1, "Water ragdoll render at 1.5s");
	Check (air90.pelvis_world_qu[2] < 45.0f, "Air ragdoll should reach floor by 1.5s");
	Check (water90.pelvis_world_qu[2] < water30.pelvis_world_qu[2] - 5.0f &&
	           water90.pelvis_world_qu[2] > 60.0f,
	       "Water ragdoll should still be gently sinking above floor at 1.5s");

	for (int f = 0; f < 360; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);

	qr_ragdoll_render_t water450 {};
	QR_PhysicsCore_UpdateRagdollsSkinning (32);
	Check (QR_PhysicsCore_GetRagdollRender (21, fix.rig, &water450) == 1, "Water ragdoll render at 7.5s");
	Check (water450.pelvis_world_qu[2] < 50.0f,
	       "Water ragdoll must eventually settle onto floor instead of hanging mid-water");

	QR_PhysicsCore_ClearDynamic ();
	QR_PhysicsCore_Shutdown ();
}

struct ChunkSnap
{
	bool  valid = false;
	float pos[3] {};
	float mat[3][4] {};
};

void StepActiveChunksWet (int frames)
{
	auto markAllChunksWet = [] () {
		for (uint32_t s = 0u; s < QR_MAX_ACTIVE_CHUNKS; s++)
		{
			qr_chunk_render_t cr {};
			if (QR_PhysicsCore_GetChunkRender (s, &cr) && cr.active)
				QR_PhysicsCore_SetChunkEnv (s, 1, 0);
		}
	};
	markAllChunksWet ();
	for (int f = 0; f < frames; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, 64);
		markAllChunksWet ();
	}
}

void TestUnderwaterChunksPreserveRotationAndDrift (const TestMonsterFixture &fix)
{
	QR_PhysicsCore_Init ();
	QR_PhysicsCore_SetDismemberEnabled (1);
	BuildFloorAndWall ();

	const qr_cut_surf_in_t surf_in = {0u, static_cast<uint32_t> (fix.template_verts.size ()),
	                                  static_cast<uint32_t> (fix.indices.size ()), fix.indices.data ()};
	qr_ragdoll_spawn_desc_t d = MakeSpawnDesc (30, fix, -120.0f, 160.0f);
	d.prev_entity_mat12[3] = -134.0f;
	d.prev_entity_mat12[11] = 160.0f;
	d.surfaces = &surf_in;
	d.num_surfaces = 1u;
	d.meat_uv_box[2] = 1.0f;
	d.meat_uv_box[3] = 1.0f;
	d.impulse.has_impulse = 1;
	d.impulse.is_explosion = 1;
	d.impulse.damage = 140.0f;
	d.impulse.allow_gib = 1;
	d.impulse.hit_pos_qu[0] = -120.0f;
	d.impulse.hit_pos_qu[1] = 0.0f;
	d.impulse.hit_pos_qu[2] = 175.0f;
	d.impulse.hit_dir[0] = 1.0f;
	d.impulse.hit_dir[1] = 0.25f;
	d.impulse.hit_dir[2] = -0.15f;
	Check (QR_PhysicsCore_SpawnDismemberedChunks (&d) >= 1, "Spawn dismembered chunks for water rotation test");
	Check (QR_PhysicsCore_GetDynamicChunkCount () > 0u, "Dynamic chunks spawned");

	StepActiveChunksWet (15);

	ChunkSnap snaps[QR_MAX_ACTIVE_CHUNKS] {};
	for (uint32_t s = 0u; s < QR_MAX_ACTIVE_CHUNKS; s++)
	{
		qr_chunk_render_t cr {};
		if (QR_PhysicsCore_GetChunkRender (s, &cr) && cr.active)
		{
			snaps[s].valid = true;
			std::memcpy (snaps[s].pos, cr.curr_pos_qu, sizeof (snaps[s].pos));
			std::memcpy (snaps[s].mat, cr.transform.matrix, sizeof (snaps[s].mat));
		}
	}

	StepActiveChunksWet (60);

	float maxRotDiff = 0.0f;
	float maxHorizDrift = 0.0f;
	float minZDrop = 1e9f;
	int   compared = 0;
	for (uint32_t s = 0u; s < QR_MAX_ACTIVE_CHUNKS; s++)
	{
		if (!snaps[s].valid)
			continue;
		qr_chunk_render_t cr {};
		if (!QR_PhysicsCore_GetChunkRender (s, &cr) || !cr.active)
			continue;
		compared++;
		float rotDiff = 0.0f;
		for (int r = 0; r < 3; r++)
			for (int c = 0; c < 3; c++)
				rotDiff += std::fabs (cr.transform.matrix[r][c] - snaps[s].mat[r][c]);
		maxRotDiff = std::max (maxRotDiff, rotDiff);
		const float dx = cr.curr_pos_qu[0] - snaps[s].pos[0];
		const float dy = cr.curr_pos_qu[1] - snaps[s].pos[1];
		maxHorizDrift = std::max (maxHorizDrift, std::hypot (dx, dy));
		minZDrop = std::min (minZDrop, snaps[s].pos[2] - cr.curr_pos_qu[2]);
	}
	Check (compared > 0, "Chunks remain active mid-sink at 0.9s");
	Check (maxRotDiff > 0.12f, "Underwater chunks preserve gentle rotation instead of dropping rigid");
	Check (maxHorizDrift > 2.0f, "Underwater chunks keep natural horizontal glide/sway");
	Check (minZDrop > 5.0f, "Underwater chunks sink downward steadily");

	StepActiveChunksWet (360);
	Check (QR_PhysicsCore_GetFrozenChunkCount () > 0u,
	       "Underwater chunks eventually settle onto the floor and freeze");

	QR_PhysicsCore_ClearDynamic ();
	QR_PhysicsCore_Shutdown ();
}

bool VerifyChunkEdgesInBounds (const qr_physics_debug_collider_t &c,
                                 const std::vector<qr_physics_debug_segment_t> &edges)
{
	for (uint32_t e = c.first_hull_edge; e < c.first_hull_edge + c.num_hull_edges; e++)
	{
		if (edges[e].p0_qu[0] < c.bounds_min_qu[0] - 2.0f || edges[e].p0_qu[0] > c.bounds_max_qu[0] + 2.0f)
			return false;
	}
	return true;
}

void VerifyCollectedRagdollAndChunkColliders (const std::vector<qr_physics_debug_collider_t> &cols,
                                              const std::vector<qr_physics_debug_segment_t> &edges,
                                              uint32_t filled, int min_rag_parts)
{
	uint32_t rag_parts = 0u, dyn_chunks = 0u, hull_chunks = 0u;
	bool     bounds_ok = true;
	for (uint32_t i = 0u; i < filled; i++)
	{
		const qr_physics_debug_collider_t &c = cols[i];
		if (c.pos_qu[0] < c.bounds_min_qu[0] - 1.0f || c.pos_qu[0] > c.bounds_max_qu[0] + 1.0f)
			bounds_ok = false;
		if (c.category == QR_PHYS_DEBUG_CAT_RAGDOLL_PART)
		{
			rag_parts++;
			const bool valid_shape = (c.shape_type == QR_PHYS_DEBUG_SHAPE_CAPSULE ||
			                          c.shape_type == QR_PHYS_DEBUG_SHAPE_SPHERE);
			if (!(c.radius_qu > 0.0f && valid_shape))
				bounds_ok = false;
		}
		else if (c.category == QR_PHYS_DEBUG_CAT_CHUNK_DYNAMIC)
		{
			dyn_chunks++;
			if (c.shape_type == QR_PHYS_DEBUG_SHAPE_CONVEX_HULL && c.num_hull_edges > 0u)
			{
				hull_chunks++;
				bounds_ok = bounds_ok && VerifyChunkEdgesInBounds (c, edges);
			}
		}
	}
	Check (static_cast<int> (rag_parts) >= min_rag_parts, "Collected all ragdoll capsule/sphere part colliders");
	Check (dyn_chunks > 0u && hull_chunks > 0u, "Collected dynamic chunk Jolt convex hull colliders");
	Check (bounds_ok, "Ragdoll & chunk collider shapes and hull edges stay within world AABBs");
}

void TestCollectRagdollAndChunkDebugColliders (const TestMonsterFixture &fix)
{
	QR_PhysicsCore_Init ();
	QR_PhysicsCore_SetDismemberEnabled (1);
	BuildFloorAndWall ();

	const qr_cut_surf_in_t surf_in = {0u, static_cast<uint32_t> (fix.template_verts.size ()),
	                                  static_cast<uint32_t> (fix.indices.size ()), fix.indices.data ()};

	qr_ragdoll_spawn_desc_t rag = MakeSpawnDesc (20, fix, -64.0f, 36.0f);
	rag.surfaces = &surf_in;
	rag.num_surfaces = 1u;
	Check (QR_PhysicsCore_SpawnRagdoll (&rag) == 1, "Spawn ragdoll for debug collider test");

	qr_ragdoll_spawn_desc_t chunk_desc = MakeSpawnDesc (21, fix, -128.0f, 36.0f);
	chunk_desc.surfaces = &surf_in;
	chunk_desc.num_surfaces = 1u;
	chunk_desc.impulse.has_impulse = 1;
	chunk_desc.impulse.damage = 60.0f;
	chunk_desc.impulse.dismember_zone = QR_DISMEMBER_FULL;
	chunk_desc.impulse.hit_pos_qu[0] = -128.0f;
	chunk_desc.impulse.hit_pos_qu[2] = 56.0f;
	const int spawned_chunks = QR_PhysicsCore_SpawnDismemberedChunks (&chunk_desc);
	Check (spawned_chunks > 0, "Spawned dismembered chunks for debug collider test");

	for (int f = 0; f < 5; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, 96);
	}

	uint32_t                 total_cols = 0u, total_edges = 0u;
	qr_physics_debug_query_t count_q {};
	count_q.category_mask = QR_PHYS_DEBUG_ALL;
	count_q.out_total_colliders = &total_cols;
	count_q.out_total_hull_edges = &total_edges;
	QR_PhysicsCore_CollectDebugColliders (&count_q);
	Check (total_cols > 0u && total_edges > 0u, "Debug query counts ragdoll parts + convex hull chunk edges");

	std::vector<qr_physics_debug_collider_t> cols (total_cols);
	std::vector<qr_physics_debug_segment_t>  edges (std::max<uint32_t> (total_edges, 1u));
	qr_physics_debug_query_t                 fill_q {};
	fill_q.category_mask = QR_PHYS_DEBUG_ALL;
	fill_q.colliders = cols.data ();
	fill_q.max_colliders = total_cols;
	fill_q.hull_edges = edges.data ();
	fill_q.max_hull_edges = static_cast<uint32_t> (edges.size ());
	fill_q.out_total_colliders = &total_cols;
	fill_q.out_total_hull_edges = &total_edges;
	const uint32_t filled = QR_PhysicsCore_CollectDebugColliders (&fill_q);

	VerifyCollectedRagdollAndChunkColliders (cols, edges, filled, fix.rig->num_parts);

	for (int f = 0; f < 180; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, 96);
	}
	uint32_t                 frozen_total = 0u, frozen_edges = 0u;
	qr_physics_debug_query_t frozen_q {};
	frozen_q.category_mask = QR_PHYS_DEBUG_FROZEN_CHUNKS;
	frozen_q.out_total_colliders = &frozen_total;
	frozen_q.out_total_hull_edges = &frozen_edges;
	QR_PhysicsCore_CollectDebugColliders (&frozen_q);
	Check (frozen_total > 0u, "Frozen chunk colliders remain inspectable after settling");

	QR_PhysicsCore_ClearDynamic ();
	QR_PhysicsCore_Shutdown ();
}

} // namespace

namespace qr_phys
{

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

struct ChunkRawImpact
{
	uint32_t body_raw = 0u;
	float    pos_qu[3] {};
	float    speed_m_s = 0.0f;
};

void RagdollInternal_BeginSubstepContacts ();
void RagdollInternal_RecordEnvContact (const RagdollEnvContact &c);
void RagdollInternal_EvaluateCrushes ();
void ChunksInternal_BeginSubstepContacts ();
void ChunksInternal_RecordImpact (const ChunkRawImpact &c);
void ChunksInternal_EvaluateImpacts ();

} // namespace qr_phys

namespace
{

int SeqInlineSubmitJob (void (*) (void *), void *, void *)
{
	return 0;
}

int SeqMaxConcurrency (void *)
{
	return 1;
}

struct RagdollSkinSnapshot
{
	float                 pelvis[3] {};
	uint32_t              skin_eval_count = 0u;
	std::vector<QrVertex> verts;
};

std::vector<RagdollSkinSnapshot> RunMultiRagdollSkinningPass (const TestMonsterFixture &fix,
                                                              bool forceSequential)
{
	constexpr int kCount = 6;
	if (forceSequential)
	{
		qr_physics_config_t cfg {};
		cfg.submit_job = &SeqInlineSubmitJob;
		cfg.get_max_concurrency = &SeqMaxConcurrency;
		QR_PhysicsCore_InitEx (&cfg);
	}
	else
	{
		QR_PhysicsCore_Init ();
	}
	BuildFloorAndWall ();

	for (int i = 0; i < kCount; ++i)
	{
		const float x = -600.0f + static_cast<float> (i) * 240.0f;
		qr_ragdoll_spawn_desc_t d = MakeSpawnDesc (100 + i, fix, x, 120.0f);
		Check (QR_PhysicsCore_SpawnRagdoll (&d) == 1, "Spawn ragdoll for parallel skinning parity");
	}
	for (int f = 0; f < 12; ++f)
		QR_PhysicsCore_Step (1.0f / 60.0f);

	QR_PhysicsCore_UpdateRagdollsSkinning (32);

	std::vector<RagdollSkinSnapshot> out;
	out.reserve (kCount);
	for (int i = 0; i < kCount; ++i)
	{
		qr_ragdoll_render_t r {};
		const int ok = QR_PhysicsCore_GetRagdollRender (100 + i, fix.rig, &r);
		Check (ok == 1 && r.vertices != nullptr && r.num_vertices == fix.template_verts.size (),
		       "Multi-ragdoll render output valid");
		RagdollSkinSnapshot snap;
		std::memcpy (snap.pelvis, r.pelvis_world_qu, sizeof (snap.pelvis));
		snap.skin_eval_count = r.skin_eval_count;
		if (r.vertices != nullptr && r.num_vertices > 0u)
			snap.verts.assign (r.vertices, r.vertices + r.num_vertices);
		out.push_back (std::move (snap));
	}

	QR_PhysicsCore_ClearDynamic ();
	QR_PhysicsCore_Shutdown ();
	return out;
}

bool AreRagdollSnapshotsClose (const RagdollSkinSnapshot &a, const RagdollSkinSnapshot &b)
{
	if (a.skin_eval_count != b.skin_eval_count || a.verts.size () != b.verts.size ())
		return false;
	for (int axis = 0; axis < 3; ++axis)
	{
		if (std::fabs (a.pelvis[axis] - b.pelvis[axis]) > 1e-4f)
			return false;
	}
	for (size_t v = 0u; v < a.verts.size (); ++v)
	{
		for (int axis = 0; axis < 3; ++axis)
		{
			if (std::fabs (a.verts[v].position[axis] - b.verts[v].position[axis]) > 1e-4f)
				return false;
		}
	}
	return true;
}

void TestMultiRagdollParallelSkinningParity (const TestMonsterFixture &fix)
{
	const auto seq = RunMultiRagdollSkinningPass (fix, true);
	const auto par = RunMultiRagdollSkinningPass (fix, false);
	Check (seq.size () == par.size (), "Parallel and sequential ragdoll counts match");

	bool allClose = (seq.size () == par.size ());
	for (size_t i = 0u; i < seq.size () && allClose; ++i)
		allClose = AreRagdollSnapshotsClose (seq[i], par[i]);
	Check (allClose, "Parallel multi-ragdoll skinning matches sequential output");
}

void RecordRingOverflowWave (uint32_t numThreads, uint32_t contactsPerThread, uint32_t impactsPerThread)
{
	std::atomic<uint32_t> ready {0u};
	std::atomic<bool>     go {false};
	std::vector<std::thread> workers;
	workers.reserve (numThreads);
	for (uint32_t t = 0u; t < numThreads; ++t)
	{
		workers.emplace_back ([&, t] () {
			ready.fetch_add (1u, std::memory_order_release);
			while (!go.load (std::memory_order_acquire))
				std::this_thread::yield ();
			for (uint32_t i = 0u; i < contactsPerThread; ++i)
			{
				qr_phys::RagdollEnvContact c {};
				c.entnum = -1;
				c.rag_body_raw = t * 1000u + i;
				c.normal_into_rag[2] = 1.0f;
				c.penetration_m = 0.01f;
				qr_phys::RagdollInternal_RecordEnvContact (c);
			}
			for (uint32_t i = 0u; i < impactsPerThread; ++i)
			{
				qr_phys::ChunkRawImpact imp {};
				imp.body_raw = 0xFFFFFFFFu;
				imp.pos_qu[0] = static_cast<float> (t);
				imp.speed_m_s = 2.0f + static_cast<float> (i) * 0.01f;
				qr_phys::ChunksInternal_RecordImpact (imp);
			}
		});
	}
	while (ready.load (std::memory_order_acquire) < numThreads)
		std::this_thread::yield ();
	go.store (true, std::memory_order_release);
	for (std::thread &w : workers)
		w.join ();
}

void TestConcurrentContactAndImpactRings (const TestMonsterFixture &fix)
{
	QR_PhysicsCore_Init ();
	QR_PhysicsCore_SetDismemberEnabled (1);
	BuildFloorAndWall ();

	const qr_cut_surf_in_t surf_in = {0u, static_cast<uint32_t> (fix.template_verts.size ()),
	                                  static_cast<uint32_t> (fix.indices.size ()), fix.indices.data ()};
	qr_ragdoll_spawn_desc_t rag = MakeSpawnDesc (70, fix, -64.0f, 36.0f);
	rag.surfaces = &surf_in;
	rag.num_surfaces = 1u;
	Check (QR_PhysicsCore_SpawnRagdoll (&rag) == 1, "Spawn ragdoll for ring overflow test");

	qr_ragdoll_spawn_desc_t chunk_desc = MakeSpawnDesc (71, fix, -128.0f, 36.0f);
	chunk_desc.surfaces = &surf_in;
	chunk_desc.num_surfaces = 1u;
	chunk_desc.impulse.has_impulse = 1;
	chunk_desc.impulse.damage = 60.0f;
	chunk_desc.impulse.dismember_zone = QR_DISMEMBER_FULL;
	chunk_desc.impulse.hit_pos_qu[0] = -128.0f;
	chunk_desc.impulse.hit_pos_qu[2] = 56.0f;
	Check (QR_PhysicsCore_SpawnDismemberedChunks (&chunk_desc) > 0, "Spawn chunks for ring overflow test");

	for (int f = 0; f < 4; ++f)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, 96);
	}

	// Exceed both kMaxSubstepContacts (4096) and kMaxSubstepImpacts (2048) concurrently from 8 threads.
	qr_phys::RagdollInternal_BeginSubstepContacts ();
	qr_phys::ChunksInternal_BeginSubstepContacts ();
	RecordRingOverflowWave (8u, 1024u, 512u);
	qr_phys::RagdollInternal_EvaluateCrushes ();
	qr_phys::ChunksInternal_EvaluateImpacts ();

	qr_ragdoll_render_t r {};
	QR_PhysicsCore_UpdateRagdollsSkinning (32);
	Check (QR_PhysicsCore_GetRagdollRender (70, fix.rig, &r) == 1, "Ragdoll unaffected by overflow drain");
	Check (QR_PhysicsCore_GetDynamicChunkCount () > 0u, "Chunks unaffected by overflow drain");

	// Reset and run a follow-up wave to verify counters reset cleanly after evaluation.
	qr_phys::RagdollInternal_BeginSubstepContacts ();
	qr_phys::ChunksInternal_BeginSubstepContacts ();
	RecordRingOverflowWave (4u, 8u, 8u);
	qr_phys::RagdollInternal_EvaluateCrushes ();
	qr_phys::ChunksInternal_EvaluateImpacts ();

	QR_PhysicsCore_ClearDynamic ();
	QR_PhysicsCore_Shutdown ();
}

struct SnapshotTestCtx
{
	const TestMonsterFixture *fix = nullptr;
	const qr_cut_surf_in_t   *surf_in = nullptr;
	int                       restored_ragdolls = 0;
};

const char *TestModelKeyToId (const void *key, void *ud)
{
	const auto *ctx = static_cast<const SnapshotTestCtx *> (ud);
	return (key == ctx->fix->rig) ? "models/test/monster.md5mesh" : nullptr;
}

int TestResolveModel (const char *model_id, int, qr_physics_resolved_model_t *out, void *ud)
{
	const auto *ctx = static_cast<const SnapshotTestCtx *> (ud);
	if (!model_id || std::strcmp (model_id, "models/test/monster.md5mesh") != 0)
		return 0;
	out->model_key = ctx->fix->rig;
	out->rig = ctx->fix->rig;
	out->template_verts = ctx->fix->template_verts.data ();
	out->num_template_verts = static_cast<uint32_t> (ctx->fix->template_verts.size ());
	out->surfaces = ctx->surf_in;
	out->num_surfaces = 1u;
	out->ref_positions_xyz = nullptr;
	out->preset = nullptr;
	return 1;
}

void TestOnRagdollRestored (int, const void *, int, void *ud)
{
	static_cast<SnapshotTestCtx *> (ud)->restored_ragdolls++;
}

struct SnapshotBaseline
{
	qr_ragdoll_render_t    intact {};
	qr_ragdoll_render_t    partial {};
	uint32_t               part_surfs = 0u;
	int                    part_has_cap = 0;
	qr_chunk_surf_render_t part_cap {};
	uint32_t               frozen = 0u;
	uint32_t               dyn = 0u;
	uint32_t               cap_verts = 0u;
	uint32_t               cap_idx = 0u;
	float                  first_frozen_pos[3] {};
	bool                   have_first_frozen = false;
};

void MeasureFrozenChunkCaps (uint32_t count, uint32_t &out_verts, uint32_t &out_idx, float *out_first_pos,
                             bool *out_have_first)
{
	out_verts = 0u;
	out_idx = 0u;
	if (out_have_first)
		*out_have_first = false;
	for (uint32_t i = 0u; i < count; i++)
	{
		qr_chunk_render_t fc {};
		if (!QR_PhysicsCore_GetFrozenChunkRender (i, &fc) || !fc.active)
			continue;
		if (out_have_first && !*out_have_first && out_first_pos)
		{
			std::memcpy (out_first_pos, fc.curr_pos_qu, 3u * sizeof (float));
			*out_have_first = true;
		}
		out_verts += fc.meat_cap.num_vertices;
		out_idx += fc.meat_cap.num_indices;
	}
}

SnapshotBaseline SpawnSnapshotTestScene (const TestMonsterFixture &fix, const qr_cut_surf_in_t &surf_in)
{
	auto fill_cut_desc = [&] (int eid, float x, float z) {
		qr_ragdoll_spawn_desc_t d = MakeSpawnDesc (eid, fix, x, z);
		d.surfaces = &surf_in;
		d.num_surfaces = 1u;
		d.meat_uv_box[2] = 1.0f;
		d.meat_uv_box[3] = 1.0f;
		d.skinnum = eid * 10;
		return d;
	};

	qr_ragdoll_spawn_desc_t d_intact = fill_cut_desc (20, -120.0f, 30.0f);
	Check (QR_PhysicsCore_SpawnRagdoll (&d_intact) == 1, "Snapshot: spawn intact ragdoll");

	qr_ragdoll_spawn_desc_t d_part = fill_cut_desc (21, 0.0f, 30.0f);
	d_part.sever_closest_limb = 1;
	d_part.impulse.has_impulse = 1;
	d_part.impulse.is_direct_hit = 1;
	d_part.impulse.sever_limb = 1;
	d_part.impulse.sever_count = 1;
	d_part.impulse.damage = 70.0f;
	d_part.impulse.hit_pos_qu[1] = 12.0f;
	d_part.impulse.hit_pos_qu[2] = 68.0f;
	d_part.impulse.hit_dir[0] = 1.0f;
	Check (QR_PhysicsCore_SpawnRagdoll (&d_part) == 1, "Snapshot: spawn partial dismembered ragdoll");

	qr_ragdoll_spawn_desc_t d_full = fill_cut_desc (22, 120.0f, 30.0f);
	d_full.impulse.has_impulse = 1;
	d_full.impulse.is_explosion = 1;
	d_full.impulse.damage = 120.0f;
	d_full.impulse.hit_pos_qu[0] = 120.0f;
	d_full.impulse.hit_pos_qu[2] = 40.0f;
	Check (QR_PhysicsCore_SpawnDismemberedChunks (&d_full) > 0, "Snapshot: spawn full dismember chunks");

	for (int f = 0; f < 240; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateRagdollsSkinning (32);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, QR_MAX_ACTIVE_CHUNKS);
	}

	SnapshotBaseline base;
	Check (QR_PhysicsCore_GetRagdollRender (20, fix.rig, &base.intact) == 1, "Snapshot: intact before active");
	Check (QR_PhysicsCore_GetRagdollRender (21, fix.rig, &base.partial) == 1, "Snapshot: partial before active");
	Check (base.partial.is_severed == 1 && base.partial.limb_severed == 1, "Snapshot: partial before severed");
	base.part_surfs = QR_PhysicsCore_GetSeveredRagdollSurfaceCount (21, fix.rig);
	base.part_has_cap = QR_PhysicsCore_GetSeveredRagdollCap (21, fix.rig, &base.part_cap);
	base.frozen = QR_PhysicsCore_GetFrozenChunkCount ();
	base.dyn = QR_PhysicsCore_GetDynamicChunkCount ();
	MeasureFrozenChunkCaps (base.frozen, base.cap_verts, base.cap_idx, base.first_frozen_pos,
	                        &base.have_first_frozen);
	Check (base.frozen + base.dyn > 0u, "Snapshot: chunks exist before save");
	return base;
}

void VerifyRestoredSnapshot (const TestMonsterFixture &fix, const SnapshotBaseline &base,
                             qr_ragdoll_render_t &out_intact, uint32_t &out_dyn)
{
	qr_ragdoll_render_t part_after {};
	Check (QR_PhysicsCore_GetRagdollRender (20, fix.rig, &out_intact) == 1, "Snapshot: intact after active");
	Check (QR_PhysicsCore_GetRagdollRender (21, fix.rig, &part_after) == 1, "Snapshot: partial after active");
	Check (std::fabs (out_intact.pelvis_world_qu[0] - base.intact.pelvis_world_qu[0]) < 0.05f &&
	           std::fabs (out_intact.pelvis_world_qu[2] - base.intact.pelvis_world_qu[2]) < 0.05f,
	       "Snapshot: intact pelvis position matches");
	Check (out_intact.sleeping == base.intact.sleeping, "Snapshot: intact sleep state preserved");
	Check (part_after.is_severed == 1 && part_after.limb_severed == 1, "Snapshot: partial severed flags preserved");
	Check (std::fabs (part_after.pelvis_world_qu[0] - base.partial.pelvis_world_qu[0]) < 0.05f &&
	           std::fabs (part_after.pelvis_world_qu[2] - base.partial.pelvis_world_qu[2]) < 0.05f,
	       "Snapshot: partial pelvis position matches");
	Check (QR_PhysicsCore_GetSeveredRagdollSurfaceCount (21, fix.rig) == base.part_surfs,
	       "Snapshot: partial severed surface count preserved");
	qr_chunk_surf_render_t part_cap_after {};
	const int              part_has_cap_after = QR_PhysicsCore_GetSeveredRagdollCap (21, fix.rig, &part_cap_after);
	Check (part_has_cap_after == base.part_has_cap &&
	           part_cap_after.num_vertices == base.part_cap.num_vertices &&
	           part_cap_after.num_indices == base.part_cap.num_indices,
	       "Snapshot: partial meat cap geometry preserved");

	const uint32_t frozen_after = QR_PhysicsCore_GetFrozenChunkCount ();
	out_dyn = QR_PhysicsCore_GetDynamicChunkCount ();
	Check (frozen_after == base.frozen && out_dyn == base.dyn, "Snapshot: chunk counts preserved");
	uint32_t cap_verts_after = 0u, cap_idx_after = 0u;
	MeasureFrozenChunkCaps (frozen_after, cap_verts_after, cap_idx_after, nullptr, nullptr);
	Check (cap_verts_after == base.cap_verts && cap_idx_after == base.cap_idx,
	       "Snapshot: frozen chunk meat caps preserved");
}

void VerifyPostRestoreBehavior (const TestMonsterFixture &fix, const SnapshotBaseline &base,
                                const qr_ragdoll_render_t &intact_after, uint32_t dyn_after)
{
	if (intact_after.sleeping)
	{
		for (int f = 0; f < 10; f++)
			QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateRagdollsSkinning (32);
		qr_ragdoll_render_t intact_stepped {};
		QR_PhysicsCore_GetRagdollRender (20, fix.rig, &intact_stepped);
		Check (std::fabs (intact_stepped.pelvis_world_qu[2] - intact_after.pelvis_world_qu[2]) < 0.05f,
		       "Snapshot: sleeping ragdoll stays at rest");
	}
	if (base.have_first_frozen)
	{
		const float box_v[] = {
			-24.0f, -24.0f, -24.0f, 24.0f, -24.0f, -24.0f, 24.0f, 24.0f, -24.0f, -24.0f, 24.0f, -24.0f,
			-24.0f, -24.0f,  24.0f, 24.0f, -24.0f,  24.0f, 24.0f, 24.0f,  24.0f, -24.0f, 24.0f,  24.0f,
		};
		const uint32_t box_i[] = {
			0u, 2u, 1u, 0u, 3u, 2u, 4u, 5u, 6u, 4u, 6u, 7u, 0u, 1u, 5u, 0u, 5u, 4u,
			2u, 3u, 7u, 2u, 7u, 6u, 1u, 2u, 6u, 1u, 6u, 5u, 3u, 0u, 4u, 3u, 4u, 7u,
		};
		qr_kinematic_sync_t brush {};
		brush.brush_key = 9001ull;
		brush.mesh = {box_v, 8u, box_i, 36u};
		std::memcpy (brush.origin_qu, base.first_frozen_pos, sizeof (brush.origin_qu));
		QR_PhysicsCore_SyncKinematicBrushes (&brush, 1u, 1.0f / 60.0f);
		brush.origin_qu[2] += 4.0f;
		QR_PhysicsCore_SyncKinematicBrushes (&brush, 1u, 1.0f / 60.0f);
		Check (QR_PhysicsCore_GetDynamicChunkCount () > dyn_after,
		       "Snapshot: restored frozen chunk wakes into dynamic pool");
	}
	const float s[3] = {intact_after.pelvis_world_qu[0] - 80.0f, intact_after.pelvis_world_qu[1],
	                    intact_after.pelvis_world_qu[2] + 4.0f};
	const float e[3] = {intact_after.pelvis_world_qu[0] + 80.0f, intact_after.pelvis_world_qu[1],
	                    intact_after.pelvis_world_qu[2] + 4.0f};
	int         hit_ent = -1, retired_cnt = 0, severed = 0;
	float       hit_pos[3] {};
	const qr_physics_hit_ray_desc_t rdesc {
		{s[0], s[1], s[2]}, {e[0], e[1], e[2]}, 4.0f, 80.0f, -1, 0, 0, 456u, 1,
	};
	qr_physics_hit_ray_out_t rout {&hit_ent, nullptr, &retired_cnt, hit_pos, &severed, 0};
	Check (QR_PhysicsCore_ApplyHitRay (&rdesc, &rout) == 1 && hit_ent == 20,
	       "Snapshot: post-load hit ray detects restored ragdoll");
}

void TestSnapshotRoundTrip (const TestMonsterFixture &fix)
{
	QR_PhysicsCore_Init ();
	QR_PhysicsCore_SetDismemberEnabled (1);
	BuildFloorAndWall ();

	const qr_cut_surf_in_t surf_in = {0u, static_cast<uint32_t> (fix.template_verts.size ()),
	                                  static_cast<uint32_t> (fix.indices.size ()), fix.indices.data ()};
	const SnapshotBaseline base = SpawnSnapshotTestScene (fix, surf_in);

	SnapshotTestCtx ctx {&fix, &surf_in, 0};
	uint8_t        *blob = nullptr;
	size_t          blob_size = 0u;
	Check (QR_PhysicsCore_SerializeState (&TestModelKeyToId, &ctx, &blob, &blob_size) == 1 && blob && blob_size > 0u,
	       "Snapshot: serialize succeeds");

	const uint8_t bad_magic[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
	Check (QR_PhysicsCore_DeserializeState (bad_magic, sizeof (bad_magic), &TestResolveModel,
	                                        &TestOnRagdollRestored, &ctx) == 0,
	       "Snapshot: bad magic rejected");
	Check (QR_PhysicsCore_DeserializeState (blob, blob_size / 2u, &TestResolveModel,
	                                        &TestOnRagdollRestored, &ctx) == 0,
	       "Snapshot: truncated blob rejected");
	Check (QR_PhysicsCore_HasActiveRagdolls () == 1, "Snapshot: live state intact after rejected load");

	QR_PhysicsCore_ClearDynamic ();
	Check (QR_PhysicsCore_HasActiveRagdolls () == 0 && QR_PhysicsCore_GetFrozenChunkCount () == 0u,
	       "Snapshot: cleared dynamic state before restore");

	Check (QR_PhysicsCore_DeserializeState (blob, blob_size, &TestResolveModel,
	                                        &TestOnRagdollRestored, &ctx) == 1,
	       "Snapshot: deserialize succeeds");
	Check (ctx.restored_ragdolls == 2, "Snapshot: both ragdolls reported restored");
	QR_PhysicsCore_FreeSnapshot (blob);

	qr_ragdoll_render_t intact_after {};
	uint32_t            dyn_after = 0u;
	VerifyRestoredSnapshot (fix, base, intact_after, dyn_after);
	VerifyPostRestoreBehavior (fix, base, intact_after, dyn_after);

	QR_PhysicsCore_ClearDynamic ();
	QR_PhysicsCore_Shutdown ();
}

} // namespace

int main ()
{
	TestMonsterFixture fix = BuildTestMonster ();
	Check (fix.rig != nullptr, "BuildTestMonster rig constructed");
	if (fix.rig)
	{
		TestPolicyCallbacksAndWallPin (fix);
		TestDefaultNeutralPoliciesPostDeathHit (fix);
		TestRagdollUnderwaterSlowSinking (fix);
		TestUnderwaterChunksPreserveRotationAndDrift (fix);
		TestCollectRagdollAndChunkDebugColliders (fix);
		TestMultiRagdollParallelSkinningParity (fix);
		TestConcurrentContactAndImpactRings (fix);
		TestSnapshotRoundTrip (fix);
		QR_Rig_Free (fix.rig);
	}
	if (g_failures > 0)
	{
		std::cerr << g_failures << " check(s) failed\n";
		return 1;
	}
	std::cout << "qray_ragdoll_runtime_tests PASSED\n";
	return 0;
}
