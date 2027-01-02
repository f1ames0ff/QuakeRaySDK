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

#include "PhysicsInternal.hpp"

#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/RegisterTypes.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <mutex>
#include <vector>

namespace qr_phys
{

namespace
{

std::mutex g_debug_factory_mutex;

struct ScopedJoltDebugFactory
{
	bool owns_factory = false;

	ScopedJoltDebugFactory ()
	{
		JPH::RegisterDefaultAllocator ();
		if (!JPH::Factory::sInstance)
		{
			JPH::Factory::sInstance = new JPH::Factory ();
			JPH::RegisterTypes ();
			owns_factory = true;
		}
	}

	~ScopedJoltDebugFactory ()
	{
		if (owns_factory && JPH::Factory::sInstance)
		{
			JPH::UnregisterTypes ();
			delete JPH::Factory::sInstance;
			JPH::Factory::sInstance = nullptr;
		}
	}

	ScopedJoltDebugFactory (const ScopedJoltDebugFactory &) = delete;
	ScopedJoltDebugFactory &operator= (const ScopedJoltDebugFactory &) = delete;
};

uint64_t PackEdgeKey (uint32_t a, uint32_t b)
{
	const uint32_t lo = std::min (a, b);
	const uint32_t hi = std::max (a, b);
	return (static_cast<uint64_t> (lo) << 32) | static_cast<uint64_t> (hi);
}

void CollectUniqueHullEdges (const JPH::ConvexHullShape &hull, std::vector<uint64_t> &out_keys)
{
	out_keys.clear ();
	const JPH::uint num_faces = hull.GetNumFaces ();
	std::vector<JPH::uint> face_verts;
	for (JPH::uint f = 0u; f < num_faces; f++)
	{
		const JPH::uint nv = hull.GetNumVerticesInFace (f);
		if (nv < 2u)
			continue;
		if (face_verts.size () < nv)
			face_verts.resize (nv);
		hull.GetFaceVertices (f, nv, face_verts.data ());
		for (JPH::uint i = 0u; i < nv; i++)
		{
			const uint32_t a = static_cast<uint32_t> (face_verts[i]);
			const uint32_t b = static_cast<uint32_t> (face_verts[(i + 1u) % nv]);
			if (a != b)
				out_keys.push_back (PackEdgeKey (a, b));
		}
	}
	std::sort (out_keys.begin (), out_keys.end ());
	out_keys.erase (std::unique (out_keys.begin (), out_keys.end ()), out_keys.end ());
}

void EmitLocalBoxEdges (const float he_qu[3], DebugColliderCollector &col, qr_physics_debug_collider_t &desc)
{
	const float corners[8][3] = {
		{-he_qu[0], -he_qu[1], -he_qu[2]}, {+he_qu[0], -he_qu[1], -he_qu[2]},
		{+he_qu[0], +he_qu[1], -he_qu[2]}, {-he_qu[0], +he_qu[1], -he_qu[2]},
		{-he_qu[0], -he_qu[1], +he_qu[2]}, {+he_qu[0], -he_qu[1], +he_qu[2]},
		{+he_qu[0], +he_qu[1], +he_qu[2]}, {-he_qu[0], +he_qu[1], +he_qu[2]},
	};
	static constexpr int kEdges[12][2] = {
		{0, 1}, {1, 2}, {2, 3}, {3, 0},
		{4, 5}, {5, 6}, {6, 7}, {7, 4},
		{0, 4}, {1, 5}, {2, 6}, {3, 7},
	};
	desc.first_hull_edge = col.total_hull_edges;
	for (const auto &edge : kEdges)
		DebugCollector_EmitSegment (col, corners[edge[0]], corners[edge[1]]);
	desc.num_hull_edges = col.total_hull_edges - desc.first_hull_edge;
}

JPH::RefConst<JPH::Shape> BuildChunkDebugBoxShape (const float half_extents_qu[3], float mpu)
{
	const JPH::Vec3 he_m (std::max (0.04f, half_extents_qu[0] * mpu),
	                      std::max (0.04f, half_extents_qu[1] * mpu),
	                      std::max (0.04f, half_extents_qu[2] * mpu));
	JPH::BoxShapeSettings bss (he_m);
	bss.mConvexRadius = std::min ({0.015f, he_m.GetX () * 0.25f, he_m.GetY () * 0.25f, he_m.GetZ () * 0.25f});
	JPH::Shape::ShapeResult bres = bss.Create ();
	return bres.HasError () ? nullptr : bres.Get ();
}

JPH::RefConst<JPH::Shape> BuildChunkDebugHullShape (const qr_chunk_collider_debug_in_t &in, float mpu)
{
	if (!in.points_local_qu || in.num_points < 4u)
		return nullptr;

	std::vector<JPH::Vec3> pts_m;
	pts_m.reserve (in.num_points);
	for (uint32_t i = 0u; i < in.num_points; i++)
	{
		pts_m.emplace_back (in.points_local_qu[i * 3u + 0u] * mpu,
		                    in.points_local_qu[i * 3u + 1u] * mpu,
		                    in.points_local_qu[i * 3u + 2u] * mpu);
	}
	JPH::ConvexHullShapeSettings chs (pts_m.data (), static_cast<int> (pts_m.size ()), 0.015f);
	JPH::Shape::ShapeResult      res = chs.Create ();
	return res.HasError () ? nullptr : res.Get ();
}

void FinalizeHullBuildResult (const JPH::Shape *shape, float upm, DebugColliderCollector &col,
                              qr_physics_debug_collider_t &out_desc)
{
	const JPH::Vec3  local_shift_m = shape->GetCenterOfMass ();
	const JPH::AABox local_bounds = shape->GetLocalBounds ();
	const JPH::AABox shifted_bounds (local_bounds.mMin + local_shift_m, local_bounds.mMax + local_shift_m);
	DebugCollector_SetBoundsFromAABox (shifted_bounds, upm, out_desc);
	const JPH::Vec3 he_m = local_bounds.GetExtent ();
	out_desc.half_extents_qu[0] = he_m.GetX () * upm;
	out_desc.half_extents_qu[1] = he_m.GetY () * upm;
	out_desc.half_extents_qu[2] = he_m.GetZ () * upm;
	DebugCollector_AddShapeHullEdges (col, out_desc, shape, JPH::RMat44::sIdentity (), local_shift_m, upm);
}

void FinalizeBoxBuildResult (const float half_extents_qu[3], float mpu, float upm,
                             DebugColliderCollector &col, qr_physics_debug_collider_t &out_desc)
{
	out_desc.shape_type = QR_PHYS_DEBUG_SHAPE_BOX;
	out_desc.half_extents_qu[0] = std::max (0.04f, half_extents_qu[0] * mpu) * upm;
	out_desc.half_extents_qu[1] = std::max (0.04f, half_extents_qu[1] * mpu) * upm;
	out_desc.half_extents_qu[2] = std::max (0.04f, half_extents_qu[2] * mpu) * upm;
	for (int a = 0; a < 3; a++)
	{
		out_desc.bounds_min_qu[a] = -out_desc.half_extents_qu[a];
		out_desc.bounds_max_qu[a] = +out_desc.half_extents_qu[a];
	}
	EmitLocalBoxEdges (out_desc.half_extents_qu, col, out_desc);
}

} // namespace

void DebugCollector_AddCollider (DebugColliderCollector &col, const qr_physics_debug_collider_t &desc)
{
	if (col.colliders && col.total_colliders < col.max_colliders)
		col.colliders[col.total_colliders] = desc;
	col.total_colliders++;
}

void DebugCollector_EmitSegment (DebugColliderCollector &col, const float p0_qu[3], const float p1_qu[3])
{
	if (col.hull_edges && col.total_hull_edges < col.max_hull_edges)
	{
		qr_physics_debug_segment_t &seg = col.hull_edges[col.total_hull_edges];
		for (int a = 0; a < 3; a++)
		{
			seg.p0_qu[a] = p0_qu[a];
			seg.p1_qu[a] = p1_qu[a];
		}
	}
	col.total_hull_edges++;
}

void DebugCollector_SetBoundsFromAABox (const JPH::AABox &box_m, float units_per_meter,
                                        qr_physics_debug_collider_t &out)
{
	out.bounds_min_qu[0] = box_m.mMin.GetX () * units_per_meter;
	out.bounds_min_qu[1] = box_m.mMin.GetY () * units_per_meter;
	out.bounds_min_qu[2] = box_m.mMin.GetZ () * units_per_meter;
	out.bounds_max_qu[0] = box_m.mMax.GetX () * units_per_meter;
	out.bounds_max_qu[1] = box_m.mMax.GetY () * units_per_meter;
	out.bounds_max_qu[2] = box_m.mMax.GetZ () * units_per_meter;
}

void DebugCollector_AddShapeHullEdges (DebugColliderCollector &col, qr_physics_debug_collider_t &desc,
                                       const JPH::Shape *shape, const JPH::RMat44 &com_xf,
                                       const JPH::Vec3 &local_shift_m, float units_per_meter)
{
	if (!shape || shape->GetSubType () != JPH::EShapeSubType::ConvexHull)
		return;

	const auto *hull = static_cast<const JPH::ConvexHullShape *> (shape);
	desc.shape_type = QR_PHYS_DEBUG_SHAPE_CONVEX_HULL;
	desc.first_hull_edge = col.total_hull_edges;

	std::vector<uint64_t> edge_keys;
	CollectUniqueHullEdges (*hull, edge_keys);
	const JPH::uint num_pts = hull->GetNumPoints ();
	for (uint64_t key : edge_keys)
	{
		const uint32_t ia = static_cast<uint32_t> (key >> 32);
		const uint32_t ib = static_cast<uint32_t> (key & 0xFFFFFFFFu);
		if (ia >= num_pts || ib >= num_pts)
			continue;
		const JPH::RVec3 wa = com_xf * JPH::RVec3 (hull->GetPoint (ia) + local_shift_m);
		const JPH::RVec3 wb = com_xf * JPH::RVec3 (hull->GetPoint (ib) + local_shift_m);
		const float      p0[3] = {
			static_cast<float> (wa.GetX ()) * units_per_meter,
			static_cast<float> (wa.GetY ()) * units_per_meter,
			static_cast<float> (wa.GetZ ()) * units_per_meter,
		};
		const float p1[3] = {
			static_cast<float> (wb.GetX ()) * units_per_meter,
			static_cast<float> (wb.GetY ()) * units_per_meter,
			static_cast<float> (wb.GetZ ()) * units_per_meter,
		};
		DebugCollector_EmitSegment (col, p0, p1);
	}
	desc.num_hull_edges = col.total_hull_edges - desc.first_hull_edge;
}

} // namespace qr_phys

extern "C" {

uint32_t QR_PhysicsCore_CollectDebugColliders (const qr_physics_debug_query_t *query)
{
	using namespace qr_phys;
	if (!query)
		return 0u;

	if (query->out_total_colliders)
		*query->out_total_colliders = 0u;
	if (query->out_total_hull_edges)
		*query->out_total_hull_edges = 0u;

	const uint32_t mask = (query->category_mask != 0u) ? query->category_mask
	                                                 : static_cast<uint32_t> (QR_PHYS_DEBUG_ALL);
	DebugColliderCollector col;
	col.colliders = query->colliders;
	col.max_colliders = query->max_colliders;
	col.hull_edges = query->hull_edges;
	col.max_hull_edges = query->max_hull_edges;

	if ((mask & QR_PHYS_DEBUG_RAGDOLLS) != 0u)
		RagdollInternal_CollectDebugColliders (col);
	if ((mask & (QR_PHYS_DEBUG_DYNAMIC_CHUNKS | QR_PHYS_DEBUG_FROZEN_CHUNKS)) != 0u)
		ChunksInternal_CollectDebugColliders (mask, col);
	if ((mask & (QR_PHYS_DEBUG_KINEMATIC_BRUSHES | QR_PHYS_DEBUG_GENERIC_BODIES)) != 0u)
		WorldInternal_CollectDebugColliders (mask, col);
	if ((mask & (QR_PHYS_DEBUG_RIGID_BODIES | QR_PHYS_DEBUG_KINEMATIC_ACTORS)) != 0u)
		RigidBodiesInternal_CollectDebugColliders (mask, col);

	if (query->out_total_colliders)
		*query->out_total_colliders = col.total_colliders;
	if (query->out_total_hull_edges)
		*query->out_total_hull_edges = col.total_hull_edges;

	return query->colliders ? std::min (col.total_colliders, col.max_colliders) : col.total_colliders;
}

int QR_PhysicsCore_BuildChunkDebugCollider (const qr_chunk_collider_debug_in_t *in,
                                            qr_chunk_collider_debug_out_t *out)
{
	using namespace qr_phys;
	if (!in || !out)
		return 0;

	std::lock_guard<std::mutex> lock (g_debug_factory_mutex);
	ScopedJoltDebugFactory      factory_guard;

	out->collider = {};
	out->collider.category = QR_PHYS_DEBUG_CAT_CHUNK_DYNAMIC;
	out->collider.rot_quat[3] = 1.0f;
	if (out->out_total_edges)
		*out->out_total_edges = 0u;

	const float mpu = (in->meters_per_unit > 1e-6f) ? in->meters_per_unit : QR_PHYSICS_DEFAULT_METERS_PER_UNIT;
	const float upm = 1.0f / mpu;

	DebugColliderCollector col;
	col.hull_edges = out->edges;
	col.max_hull_edges = out->max_edges;

	JPH::RefConst<JPH::Shape> hull_shape = BuildChunkDebugHullShape (*in, mpu);
	if (hull_shape && hull_shape->GetSubType () == JPH::EShapeSubType::ConvexHull)
	{
		FinalizeHullBuildResult (hull_shape.GetPtr (), upm, col, out->collider);
	}
	else
	{
		JPH::RefConst<JPH::Shape> box_shape = BuildChunkDebugBoxShape (in->half_extents_qu, mpu);
		if (!box_shape)
			return 0;
		FinalizeBoxBuildResult (in->half_extents_qu, mpu, upm, col, out->collider);
	}

	if (out->out_total_edges)
		*out->out_total_edges = col.total_hull_edges;
	return 1;
}

} // extern "C"
