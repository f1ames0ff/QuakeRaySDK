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

#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/CylinderShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace qr_phys
{

namespace
{

constexpr float  kPiF = 3.14159265358979323846f;
constexpr float  kGravityMag = 20.0f;
constexpr float  kMinShapeExtentM = 0.02f;
constexpr float  kCoplanarThresholdM = 0.015f;
constexpr float  kCoplanarExtrudeHalfM = 0.0125f;
constexpr float  kContactMinClosingSpeedQu = 35.0f;
constexpr size_t kMaxQueuedContacts = 128u;
constexpr float  kActorShapeRebuildThresholdM = 0.05f;
constexpr float  kPlayerWakeFootLiftM = 0.08f;

struct RigidBodyEntry
{
	uint32_t              handle = 0u;
	JPH::BodyID           body_id;
	int                   user_tag = -1;
	qr_rigid_shape_type_t shape_type = QR_RIGID_SHAPE_BOX;
	uint32_t              flags = 0u;
	float                 mass_kg = 10.0f;
	float                 gravity_factor = 1.0f;
	float                 half_extents_qu[3] = {8.0f, 8.0f, 8.0f};
	float                 local_offset_qu[3] {};
	float                 radius_qu = 8.0f;
	float                 half_height_qu = 8.0f;
	int                   cylinder_axis = 2;
	bool                  collision_enabled = true;
	bool                  is_kinematic = false;
	bool                  in_liquid = false;
	bool                  has_ground_contact = false;
};

struct BodyLookupEntry
{
	uint32_t body_raw = 0u;
	uint32_t handle = 0u;
	int      user_tag = -1;
	bool     is_debris = false;
};

struct KinematicActorEntry
{
	uint64_t    actor_key = 0u;
	JPH::BodyID body_id;
	int         user_tag = -1;
	bool        is_player = false;
	JPH::Vec3   half_extents_m = JPH::Vec3::sReplicate (0.3f);
	JPH::RVec3  last_pos_m = JPH::RVec3::sZero ();
	uint64_t    last_sync = 0u;
};

std::unordered_map<uint32_t, RigidBodyEntry>      g_rigid_bodies;
std::unordered_map<uint32_t, uint32_t>            g_body_to_handle;
std::unordered_map<uint64_t, KinematicActorEntry> g_kinematic_actors;
std::vector<BodyLookupEntry>                      g_body_lookup_snapshot;
std::vector<uint32_t>                             g_player_actor_body_raws;
std::deque<qr_rigid_body_contact_t>               g_contact_queue;
std::unordered_set<uint32_t>                      g_ground_contact_handles;
std::mutex                                        g_contact_mutex;
uint32_t                                          g_next_handle = 1u;
uint64_t                                          g_actor_sync_gen = 0u;
bool                                              g_lookup_dirty = true;
bool                                              g_pending_kinematic_move = false;

JPH::Quat NormalizeQuatOrIdentity (const float q_xyzw[4])
{
	if (!q_xyzw)
		return JPH::Quat::sIdentity ();
	const JPH::Quat q (q_xyzw[0], q_xyzw[1], q_xyzw[2], q_xyzw[3]);
	const float     len_sq = q.LengthSq ();
	if (!(len_sq > 1.0e-8f))
		return JPH::Quat::sIdentity ();
	return q / std::sqrt (len_sq);
}

JPH::Quat CylinderAxisRotation (int cylinder_axis)
{
	if (cylinder_axis == 2)
		return JPH::Quat::sRotation (JPH::Vec3::sAxisX (), 0.5f * kPiF);
	if (cylinder_axis == 0)
		return JPH::Quat::sRotation (JPH::Vec3::sAxisZ (), -0.5f * kPiF);
	return JPH::Quat::sIdentity ();
}

JPH::RefConst<JPH::Shape> WrapOffsetAndRotation (const JPH::RefConst<JPH::Shape> &inner, const JPH::Vec3 &offset_m,
                                                 const JPH::Quat &rot)
{
	const bool need_rot = std::fabs (rot.GetW () - 1.0f) > 1.0e-5f || rot.GetXYZ ().LengthSq () > 1.0e-8f;
	if (!need_rot && offset_m.LengthSq () <= 1.0e-8f)
		return inner;

	JPH::RotatedTranslatedShapeSettings rt (offset_m, rot, inner);
	JPH::Shape::ShapeResult             res = rt.Create ();
	return res.HasError () ? inner : res.Get ();
}

JPH::RefConst<JPH::Shape> BuildBoxShape (const float half_extents_qu[3], const float local_offset_qu[3], float mpu)
{
	const JPH::Vec3 he (std::max (kMinShapeExtentM, half_extents_qu[0] * mpu),
	                    std::max (kMinShapeExtentM, half_extents_qu[1] * mpu),
	                    std::max (kMinShapeExtentM, half_extents_qu[2] * mpu));
	JPH::BoxShapeSettings settings (he);
	settings.mConvexRadius = std::min ({0.015f, he.GetX () * 0.25f, he.GetY () * 0.25f, he.GetZ () * 0.25f});
	JPH::Shape::ShapeResult res = settings.Create ();
	if (res.HasError ())
		return nullptr;

	const JPH::Vec3 offset_m (local_offset_qu[0] * mpu, local_offset_qu[1] * mpu, local_offset_qu[2] * mpu);
	return WrapOffsetAndRotation (res.Get (), offset_m, JPH::Quat::sIdentity ());
}

JPH::RefConst<JPH::Shape> BuildCylinderShape (const qr_rigid_body_desc_t &desc, float mpu)
{
	const float     radius_m = std::max (kMinShapeExtentM, desc.radius_qu * mpu);
	const float     half_h_m = std::max (kMinShapeExtentM, desc.half_height_qu * mpu);
	const float     convex_r = std::min ({0.015f, radius_m * 0.25f, half_h_m * 0.25f});
	JPH::CylinderShapeSettings settings (half_h_m, radius_m, convex_r);
	JPH::Shape::ShapeResult    res = settings.Create ();
	if (res.HasError ())
		return BuildBoxShape (desc.half_extents_qu, desc.local_offset_qu, mpu);

	const JPH::Vec3 offset_m (desc.local_offset_qu[0] * mpu, desc.local_offset_qu[1] * mpu,
	                          desc.local_offset_qu[2] * mpu);
	return WrapOffsetAndRotation (res.Get (), offset_m, CylinderAxisRotation (desc.cylinder_axis));
}

bool TryComputePlaneNormal (const JPH::Array<JPH::Vec3> &pts, JPH::Vec3 &out_normal, float &out_max_dev)
{
	if (pts.size () < 3u)
		return false;

	const JPH::Vec3 p0 = pts[0];
	size_t          idx1 = 0u;
	float           best_d1 = 0.0f;
	for (size_t i = 1u; i < pts.size (); i++)
	{
		const float d = (pts[i] - p0).LengthSq ();
		if (d > best_d1)
		{
			best_d1 = d;
			idx1 = i;
		}
	}
	if (best_d1 < 1.0e-6f)
		return false;

	const JPH::Vec3 e1 = pts[idx1] - p0;
	const JPH::Vec3 dir1 = e1.Normalized ();
	JPH::Vec3       best_n = JPH::Vec3::sZero ();
	float           best_area = 0.0f;
	for (size_t i = 1u; i < pts.size (); i++)
	{
		const JPH::Vec3 c = dir1.Cross (pts[i] - p0);
		const float     a = c.LengthSq ();
		if (a > best_area)
		{
			best_area = a;
			best_n = c;
		}
	}
	if (best_area < 1.0e-8f)
		return false;

	out_normal = best_n.Normalized ();
	out_max_dev = 0.0f;
	for (const JPH::Vec3 &p : pts)
		out_max_dev = std::max (out_max_dev, std::fabs ((p - p0).Dot (out_normal)));
	return true;
}

bool ExtrudeIfCoplanar (JPH::Array<JPH::Vec3> &pts)
{
	JPH::Vec3 normal = JPH::Vec3::sAxisZ ();
	float     max_dev = 0.0f;
	if (!TryComputePlaneNormal (pts, normal, max_dev) || max_dev >= kCoplanarThresholdM)
		return false;

	const size_t base_count = pts.size ();
	pts.reserve (base_count * 2u);
	for (size_t i = 0u; i < base_count; i++)
	{
		const JPH::Vec3 p = pts[i];
		pts[i] = p + normal * kCoplanarExtrudeHalfM;
		pts.push_back (p - normal * kCoplanarExtrudeHalfM);
	}
	return true;
}

JPH::RefConst<JPH::Shape> BuildHullOrFallbackShape (const qr_rigid_body_desc_t &desc, float mpu)
{
	if (!desc.hull_points_local_qu || desc.num_hull_points < 3u)
		return BuildBoxShape (desc.half_extents_qu, desc.local_offset_qu, mpu);

	JPH::Array<JPH::Vec3> pts;
	pts.reserve (desc.num_hull_points * 2u);
	for (uint32_t i = 0u; i < desc.num_hull_points; i++)
	{
		const float *p = desc.hull_points_local_qu + i * 3u;
		pts.emplace_back (p[0] * mpu, p[1] * mpu, p[2] * mpu);
	}
	const bool extruded = ExtrudeIfCoplanar (pts);

	JPH::ConvexHullShapeSettings hull_settings (pts);
	hull_settings.mMaxConvexRadius = extruded ? (kCoplanarExtrudeHalfM * 0.4f) : 0.015f;
	JPH::Shape::ShapeResult res = hull_settings.Create ();
	if (res.HasError ())
		return BuildBoxShape (desc.half_extents_qu, desc.local_offset_qu, mpu);
	return res.Get ();
}

JPH::RefConst<JPH::Shape> BuildRigidShape (const qr_rigid_body_desc_t &desc, float mpu)
{
	if (desc.shape_type == QR_RIGID_SHAPE_CYLINDER)
		return BuildCylinderShape (desc, mpu);
	if (desc.shape_type == QR_RIGID_SHAPE_CONVEX_HULL)
		return BuildHullOrFallbackShape (desc, mpu);
	return BuildBoxShape (desc.half_extents_qu, desc.local_offset_qu, mpu);
}

void RebuildLookupSnapshotIfDirty ()
{
	if (!g_lookup_dirty)
		return;
	g_body_lookup_snapshot.clear ();
	g_body_lookup_snapshot.reserve (g_rigid_bodies.size ());
	for (const auto &kv : g_rigid_bodies)
	{
		const RigidBodyEntry &e = kv.second;
		if (e.body_id.IsInvalid ())
			continue;
		BodyLookupEntry item;
		item.body_raw = e.body_id.GetIndexAndSequenceNumber ();
		item.handle = e.handle;
		item.user_tag = e.user_tag;
		item.is_debris = (e.flags & QR_RIGID_FLAG_DEBRIS) != 0u;
		g_body_lookup_snapshot.push_back (item);
	}
	std::sort (g_body_lookup_snapshot.begin (), g_body_lookup_snapshot.end (),
	           [] (const BodyLookupEntry &a, const BodyLookupEntry &b) { return a.body_raw < b.body_raw; });
	g_lookup_dirty = false;
}

const BodyLookupEntry *LookupSnapshotEntry (uint32_t body_raw)
{
	const auto it = std::lower_bound (
	    g_body_lookup_snapshot.begin (), g_body_lookup_snapshot.end (), body_raw,
	    [] (const BodyLookupEntry &a, uint32_t raw) { return a.body_raw < raw; });
	if (it == g_body_lookup_snapshot.end () || it->body_raw != body_raw)
		return nullptr;
	return &(*it);
}

void RebuildPlayerActorList ()
{
	g_player_actor_body_raws.clear ();
	for (const auto &kv : g_kinematic_actors)
	{
		if (kv.second.is_player && !kv.second.body_id.IsInvalid ())
			g_player_actor_body_raws.push_back (kv.second.body_id.GetIndexAndSequenceNumber ());
	}
	std::sort (g_player_actor_body_raws.begin (), g_player_actor_body_raws.end ());
}

RigidBodyEntry *FindRigidBody (uint32_t handle)
{
	if (handle == 0u)
		return nullptr;
	const auto it = g_rigid_bodies.find (handle);
	return (it != g_rigid_bodies.end ()) ? &it->second : nullptr;
}

void RecordSingleBodyContact (const JPH::Body &rb_body, const JPH::Body &other_body, const JPH::Vec3 &n_into_rb,
                              const JPH::ContactManifold &inManifold, bool is_added)
{
	const BodyLookupEntry *entry = LookupSnapshotEntry (rb_body.GetID ().GetIndexAndSequenceNumber ());
	if (!entry)
		return;

	const bool ground_hit = (n_into_rb.GetZ () > 0.7f);
	if (!is_added && !ground_hit)
		return;

	const float     upm = UnitsPerMeter ();
	const JPH::Vec3 rel_vel = other_body.GetLinearVelocity () - rb_body.GetLinearVelocity ();
	const float     closing_qu = rel_vel.Dot (n_into_rb) * upm;

	std::lock_guard<std::mutex> lock (g_contact_mutex);
	if (ground_hit)
		g_ground_contact_handles.insert (entry->handle);
	if (!is_added || closing_qu < kContactMinClosingSpeedQu || g_contact_queue.size () >= kMaxQueuedContacts)
		return;

	const JPH::ObjectLayer other_layer = other_body.GetObjectLayer ();
	const JPH::RVec3 cp = !inManifold.mRelativeContactPointsOn1.empty ()
	                          ? inManifold.GetWorldSpaceContactPointOn1 (0)
	                          : rb_body.GetCenterOfMassPosition ();

	qr_rigid_body_contact_t ev {};
	ev.handle = entry->handle;
	ev.user_tag = entry->user_tag;
	ev.other_user_tag = static_cast<int> (static_cast<int64_t> (other_body.GetUserData ()));
	ev.other_is_rigid_body = (other_layer == Layers::RIGID_BODY || other_layer == Layers::RIGID_DEBRIS) ? 1 : 0;
	ev.other_is_kinematic =
	    (other_layer == Layers::KINEMATIC_BRUSH || other_layer == Layers::KINEMATIC_ACTOR) ? 1 : 0;
	ev.contact_pos_qu[0] = static_cast<float> (cp.GetX ()) * upm;
	ev.contact_pos_qu[1] = static_cast<float> (cp.GetY ()) * upm;
	ev.contact_pos_qu[2] = static_cast<float> (cp.GetZ ()) * upm;
	ev.normal_into_body[0] = n_into_rb.GetX ();
	ev.normal_into_body[1] = n_into_rb.GetY ();
	ev.normal_into_body[2] = n_into_rb.GetZ ();
	ev.closing_speed_qu = closing_qu;
	g_contact_queue.push_back (ev);
}

void EmitCylinderWireframe (const RigidBodyEntry &entry, const JPH::RVec3 &pos_m, const JPH::Quat &rot, float upm,
                            DebugColliderCollector &col, qr_physics_debug_collider_t &desc)
{
	constexpr int kSegs = 12;
	const float   r_m = std::max (kMinShapeExtentM, entry.radius_qu * MetersPerUnit ());
	const float   hh_m = std::max (kMinShapeExtentM, entry.half_height_qu * MetersPerUnit ());
	const JPH::Vec3 off_m (entry.local_offset_qu[0] * MetersPerUnit (),
	                       entry.local_offset_qu[1] * MetersPerUnit (),
	                       entry.local_offset_qu[2] * MetersPerUnit ());
	const JPH::Quat axis_q = CylinderAxisRotation (entry.cylinder_axis);
	const JPH::RMat44 xf = JPH::RMat44::sRotationTranslation (rot, pos_m) *
	                       JPH::RMat44::sRotationTranslation (axis_q, off_m);

	JPH::Vec3 bot[kSegs];
	JPH::Vec3 top[kSegs];
	for (int i = 0; i < kSegs; i++)
	{
		const float ang = (2.0f * kPiF * static_cast<float> (i)) / static_cast<float> (kSegs);
		const float x = std::cos (ang) * r_m;
		const float z = std::sin (ang) * r_m;
		bot[i] = JPH::Vec3 (x, -hh_m, z);
		top[i] = JPH::Vec3 (x, +hh_m, z);
	}

	auto emit_edge = [&] (const JPH::Vec3 &la, const JPH::Vec3 &lb) {
		const JPH::RVec3 wa = xf * la;
		const JPH::RVec3 wb = xf * lb;
		const float      p0[3] = {static_cast<float> (wa.GetX ()) * upm, static_cast<float> (wa.GetY ()) * upm,
		                          static_cast<float> (wa.GetZ ()) * upm};
		const float      p1[3] = {static_cast<float> (wb.GetX ()) * upm, static_cast<float> (wb.GetY ()) * upm,
		                          static_cast<float> (wb.GetZ ()) * upm};
		DebugCollector_EmitSegment (col, p0, p1);
	};

	desc.shape_type = QR_PHYS_DEBUG_SHAPE_CONVEX_HULL;
	desc.first_hull_edge = col.total_hull_edges;
	for (int i = 0; i < kSegs; i++)
	{
		const int j = (i + 1) % kSegs;
		emit_edge (bot[i], bot[j]);
		emit_edge (top[i], top[j]);
		emit_edge (bot[i], top[i]);
	}
	desc.num_hull_edges = col.total_hull_edges - desc.first_hull_edge;
}

void CollectSingleRigidBodyCollider (const RigidBodyEntry &entry, const JPH::BodyInterface &bi,
                                     const JPH::BodyLockInterface &bli, DebugColliderCollector &out)
{
	if (entry.body_id.IsInvalid () || !bi.IsAdded (entry.body_id))
		return;
	JPH::BodyLockRead lock (bli, entry.body_id);
	if (!lock.Succeeded ())
		return;

	const JPH::Body &body = lock.GetBody ();
	const float      upm = UnitsPerMeter ();
	const JPH::RVec3 p = body.GetPosition ();
	const JPH::Quat  q = body.GetRotation ();

	qr_physics_debug_collider_t desc {};
	desc.category =
	    ((entry.flags & QR_RIGID_FLAG_DEBRIS) != 0u) ? QR_PHYS_DEBUG_CAT_RIGID_DEBRIS : QR_PHYS_DEBUG_CAT_RIGID_BODY;
	desc.flags = body.IsActive () ? 0u : static_cast<uint32_t> (QR_PHYS_DEBUG_FLAG_SLEEPING);
	desc.source_id = entry.handle;
	DebugCollector_SetBoundsFromAABox (body.GetWorldSpaceBounds (), upm, desc);
	desc.rot_quat[0] = q.GetX ();
	desc.rot_quat[1] = q.GetY ();
	desc.rot_quat[2] = q.GetZ ();
	desc.rot_quat[3] = q.GetW ();

	const JPH::Shape *shape = body.GetShape ();
	if (entry.shape_type == QR_RIGID_SHAPE_CYLINDER)
	{
		desc.pos_qu[0] = static_cast<float> (p.GetX ()) * upm;
		desc.pos_qu[1] = static_cast<float> (p.GetY ()) * upm;
		desc.pos_qu[2] = static_cast<float> (p.GetZ ()) * upm;
		desc.radius_qu = entry.radius_qu;
		desc.half_height_qu = entry.half_height_qu;
		EmitCylinderWireframe (entry, p, q, upm, out, desc);
	}
	else if (shape && shape->GetSubType () == JPH::EShapeSubType::ConvexHull)
	{
		desc.pos_qu[0] = static_cast<float> (p.GetX ()) * upm;
		desc.pos_qu[1] = static_cast<float> (p.GetY ()) * upm;
		desc.pos_qu[2] = static_cast<float> (p.GetZ ()) * upm;
		DebugCollector_AddShapeHullEdges (out, desc, shape, body.GetCenterOfMassTransform (), JPH::Vec3::sZero (), upm);
		for (int a = 0; a < 3; a++)
			desc.half_extents_qu[a] = 0.5f * (desc.bounds_max_qu[a] - desc.bounds_min_qu[a]);
	}
	else
	{
		const JPH::Vec3 off_m (entry.local_offset_qu[0] * MetersPerUnit (),
		                       entry.local_offset_qu[1] * MetersPerUnit (),
		                       entry.local_offset_qu[2] * MetersPerUnit ());
		const JPH::RVec3 center_m = p + q * off_m;
		desc.shape_type = QR_PHYS_DEBUG_SHAPE_BOX;
		desc.pos_qu[0] = static_cast<float> (center_m.GetX ()) * upm;
		desc.pos_qu[1] = static_cast<float> (center_m.GetY ()) * upm;
		desc.pos_qu[2] = static_cast<float> (center_m.GetZ ()) * upm;
		for (int a = 0; a < 3; a++)
			desc.half_extents_qu[a] = std::max (0.5f, entry.half_extents_qu[a]);
	}
	DebugCollector_AddCollider (out, desc);
}

void SyncSingleKinematicActor (const qr_kinematic_actor_sync_t &src, float dt, uint64_t sync_gen)
{
	PhysicsWorldState  &world = GetWorldState ();
	JPH::BodyInterface &bi = world.physics_system->GetBodyInterface ();
	const float         mpu = MetersPerUnit ();
	const JPH::RVec3    target_pos (src.center_qu[0] * mpu, src.center_qu[1] * mpu, src.center_qu[2] * mpu);
	const JPH::Vec3     half_ext (std::max (0.05f, src.half_extents_qu[0] * mpu),
	                              std::max (0.05f, src.half_extents_qu[1] * mpu),
	                              std::max (0.05f, src.half_extents_qu[2] * mpu));

	KinematicActorEntry &entry = g_kinematic_actors[src.actor_key];
	const bool           need_shape = entry.body_id.IsInvalid () ||
	                        std::fabs (entry.half_extents_m.GetX () - half_ext.GetX ()) > kActorShapeRebuildThresholdM ||
	                        std::fabs (entry.half_extents_m.GetY () - half_ext.GetY ()) > kActorShapeRebuildThresholdM ||
	                        std::fabs (entry.half_extents_m.GetZ () - half_ext.GetZ ()) > kActorShapeRebuildThresholdM;
	if (need_shape)
	{
		if (!entry.body_id.IsInvalid ())
		{
			if (bi.IsAdded (entry.body_id))
				bi.RemoveBody (entry.body_id);
			bi.DestroyBody (entry.body_id);
			entry.body_id = JPH::BodyID ();
		}

		JPH::BoxShapeSettings shape_settings (half_ext);
		shape_settings.mConvexRadius =
		    std::min ({0.015f, half_ext.GetX () * 0.25f, half_ext.GetY () * 0.25f, half_ext.GetZ () * 0.25f});
		JPH::Shape::ShapeResult shape_res = shape_settings.Create ();
		if (shape_res.HasError ())
			return;

		JPH::BodyCreationSettings bcs (shape_res.Get (), target_pos, JPH::Quat::sIdentity (),
		                               JPH::EMotionType::Kinematic, Layers::KINEMATIC_ACTOR);
		bcs.mOverrideMassProperties = JPH::EOverrideMassProperties::MassAndInertiaProvided;
		bcs.mMassPropertiesOverride.mMass = 120.0f;
		bcs.mMassPropertiesOverride.mInertia = JPH::Mat44::sIdentity ();
		bcs.mFriction = 0.25f;
		bcs.mRestitution = 0.0f;
		bcs.mUserData = static_cast<uint64_t> (static_cast<int64_t> (src.user_tag));
		entry.body_id = bi.CreateAndAddBody (bcs, JPH::EActivation::DontActivate);
		entry.actor_key = src.actor_key;
		entry.half_extents_m = half_ext;
		entry.last_pos_m = target_pos;
	}
	else if (!entry.last_pos_m.IsClose (target_pos, 1.0e-5f))
	{
		JPH::AABox wake_box (entry.last_pos_m - half_ext, entry.last_pos_m + half_ext);
		wake_box.Encapsulate (JPH::AABox (target_pos - half_ext, target_pos + half_ext));
		if (src.is_player != 0)
			wake_box.mMin.SetZ (wake_box.mMin.GetZ () + kPlayerWakeFootLiftM);
		WorldInternal_WakeBodiesAroundBox (wake_box, sync_gen);
		bi.MoveKinematic (entry.body_id, target_pos, JPH::Quat::sIdentity (), std::max (dt, 1.0e-4f));
		entry.last_pos_m = target_pos;
		g_pending_kinematic_move = true;
	}
	else if (bi.IsActive (entry.body_id))
	{
		bi.SetLinearAndAngularVelocity (entry.body_id, JPH::Vec3::sZero (), JPH::Vec3::sZero ());
		bi.DeactivateBody (entry.body_id);
	}

	entry.user_tag = src.user_tag;
	entry.is_player = (src.is_player != 0);
	entry.last_sync = sync_gen;
}

} // namespace

void RigidBodiesInternal_ClearAll ()
{
	PhysicsWorldState &world = GetWorldState ();
	if (world.physics_system)
	{
		JPH::BodyInterface &bi = world.physics_system->GetBodyInterface ();
		for (auto &kv : g_rigid_bodies)
		{
			if (!kv.second.body_id.IsInvalid ())
			{
				if (bi.IsAdded (kv.second.body_id))
					bi.RemoveBody (kv.second.body_id);
				bi.DestroyBody (kv.second.body_id);
			}
		}
		for (auto &kv : g_kinematic_actors)
		{
			if (!kv.second.body_id.IsInvalid ())
			{
				if (bi.IsAdded (kv.second.body_id))
					bi.RemoveBody (kv.second.body_id);
				bi.DestroyBody (kv.second.body_id);
			}
		}
	}
	g_rigid_bodies.clear ();
	g_body_to_handle.clear ();
	g_kinematic_actors.clear ();
	g_body_lookup_snapshot.clear ();
	g_player_actor_body_raws.clear ();
	{
		std::lock_guard<std::mutex> lock (g_contact_mutex);
		g_contact_queue.clear ();
		g_ground_contact_handles.clear ();
	}
	g_next_handle = 1u;
	g_actor_sync_gen = 0u;
	g_lookup_dirty = true;
	g_pending_kinematic_move = false;
}

void RigidBodiesInternal_WakeInBox (const JPH::AABox &box)
{
	PhysicsWorldState &world = GetWorldState ();
	if (!world.physics_system)
		return;
	JPH::BodyInterface           &bi = world.physics_system->GetBodyInterface ();
	const JPH::BodyLockInterface &bli = world.physics_system->GetBodyLockInterface ();
	for (const auto &kv : g_rigid_bodies)
	{
		const RigidBodyEntry &e = kv.second;
		if (e.is_kinematic || e.body_id.IsInvalid () || !bi.IsAdded (e.body_id))
			continue;
		bool overlaps = false;
		{
			JPH::BodyLockRead lock (bli, e.body_id);
			if (lock.Succeeded () && !lock.GetBody ().IsActive () &&
			    lock.GetBody ().GetWorldSpaceBounds ().Overlaps (box))
			{
				overlaps = true;
			}
		}
		if (overlaps)
			bi.ActivateBody (e.body_id);
	}
}

void RigidBodiesInternal_BeginSubstepContacts ()
{
	RebuildLookupSnapshotIfDirty ();
	PhysicsWorldState &world = GetWorldState ();
	if (!world.physics_system)
		return;
	const JPH::BodyInterface &bi = world.physics_system->GetBodyInterface ();
	std::lock_guard<std::mutex> lock (g_contact_mutex);
	for (auto it = g_ground_contact_handles.begin (); it != g_ground_contact_handles.end ();)
	{
		const auto rit = g_rigid_bodies.find (*it);
		if (rit == g_rigid_bodies.end () || rit->second.body_id.IsInvalid () || !bi.IsAdded (rit->second.body_id))
			it = g_ground_contact_handles.erase (it);
		else if (bi.IsActive (rit->second.body_id))
			it = g_ground_contact_handles.erase (it);
		else
			++it;
	}
}

void RigidBodiesInternal_RecordContact (const JPH::Body &inBody1, const JPH::Body &inBody2,
                                        const JPH::ContactManifold &inManifold, bool is_added)
{
	const JPH::ObjectLayer l1 = inBody1.GetObjectLayer ();
	const JPH::ObjectLayer l2 = inBody2.GetObjectLayer ();
	const bool             rb1 = (l1 == Layers::RIGID_BODY || l1 == Layers::RIGID_DEBRIS);
	const bool             rb2 = (l2 == Layers::RIGID_BODY || l2 == Layers::RIGID_DEBRIS);
	if (!rb1 && !rb2)
		return;

	const float n_len = inManifold.mWorldSpaceNormal.Length ();
	if (n_len <= 1.0e-6f)
		return;
	const JPH::Vec3 n12 = inManifold.mWorldSpaceNormal / n_len;
	if (rb1)
		RecordSingleBodyContact (inBody1, inBody2, -n12, inManifold, is_added);
	if (rb2)
		RecordSingleBodyContact (inBody2, inBody1, n12, inManifold, is_added);
}

void RigidBodiesInternal_ApplyLiquidForces (float dt)
{
	PhysicsWorldState &world = GetWorldState ();
	if (!world.physics_system || dt <= 0.0f)
		return;
	JPH::BodyInterface &bi = world.physics_system->GetBodyInterface ();
	const float         lin_damp = std::exp (-3.5f * dt);
	const float         ang_damp = std::exp (-4.0f * dt);
	for (const auto &kv : g_rigid_bodies)
	{
		const RigidBodyEntry &e = kv.second;
		if (!e.in_liquid || e.is_kinematic || e.body_id.IsInvalid () || !bi.IsAdded (e.body_id) ||
		    !bi.IsActive (e.body_id))
		{
			continue;
		}
		const float buoy_z = 0.65f * kGravityMag * e.mass_kg * std::max (0.0f, e.gravity_factor);
		bi.AddForce (e.body_id, JPH::Vec3 (0.0f, 0.0f, buoy_z));
		bi.SetLinearAndAngularVelocity (e.body_id, bi.GetLinearVelocity (e.body_id) * lin_damp,
		                                bi.GetAngularVelocity (e.body_id) * ang_damp);
	}
}

void RigidBodiesInternal_ApplyBlast (const qr_physics_explosion_desc_t *desc)
{
	PhysicsWorldState &world = GetWorldState ();
	if (!world.physics_system || !desc || desc->radius_qu <= 1.0f || desc->damage <= 0.0f)
		return;

	const float         mpu = MetersPerUnit ();
	const JPH::RVec3    origin_m (desc->pos_qu[0] * mpu, desc->pos_qu[1] * mpu, desc->pos_qu[2] * mpu);
	const float         radius_m = desc->radius_qu * mpu;
	JPH::BodyInterface &bi = world.physics_system->GetBodyInterface ();
	for (const auto &kv : g_rigid_bodies)
	{
		const RigidBodyEntry &e = kv.second;
		if (e.is_kinematic || e.body_id.IsInvalid () || !bi.IsAdded (e.body_id))
			continue;
		const JPH::RVec3 pos_m = bi.GetCenterOfMassPosition (e.body_id);
		const JPH::Vec3  delta (pos_m - origin_m);
		const float      dist_m = delta.Length ();
		if (dist_m >= radius_m)
			continue;
		const float     falloff = 1.0f - (dist_m / radius_m);
		const JPH::Vec3 dir = (dist_m > 1.0e-4f) ? (delta / dist_m) : JPH::Vec3::sAxisZ ();
		const float     mag = std::clamp (desc->damage * 1.15f * falloff, 0.0f, 450.0f);
		bi.AddImpulse (e.body_id, (dir + JPH::Vec3 (0.0f, 0.0f, 0.35f)).Normalized () * mag);
	}
}

uint32_t RigidBodiesInternal_CountActive (uint32_t *out_awake, uint32_t *out_sleeping)
{
	uint32_t awake = 0u;
	uint32_t sleeping = 0u;
	PhysicsWorldState &world = GetWorldState ();
	if (world.physics_system)
	{
		const JPH::BodyInterface &bi = world.physics_system->GetBodyInterface ();
		for (const auto &kv : g_rigid_bodies)
		{
			const RigidBodyEntry &e = kv.second;
			if (e.body_id.IsInvalid () || !bi.IsAdded (e.body_id))
				continue;
			if (bi.IsActive (e.body_id))
				awake++;
			else
				sleeping++;
		}
	}
	if (out_awake)
		*out_awake = awake;
	if (out_sleeping)
		*out_sleeping = sleeping;
	return awake + sleeping;
}

bool RigidBodiesInternal_HasPendingKinematicMove ()
{
	return g_pending_kinematic_move;
}

void RigidBodiesInternal_ClearPendingKinematicMove ()
{
	g_pending_kinematic_move = false;
}

bool RigidBodiesInternal_IsPlayerActorBody (uint32_t body_raw)
{
	return std::binary_search (g_player_actor_body_raws.begin (), g_player_actor_body_raws.end (), body_raw);
}

int RigidBodiesInternal_FindOtherUserTag (uint32_t body_raw, int *out_is_rb, int *out_is_kin)
{
	const BodyLookupEntry *e = LookupSnapshotEntry (body_raw);
	if (out_is_rb)
		*out_is_rb = e ? 1 : 0;
	if (out_is_kin)
		*out_is_kin = 0;
	return e ? e->user_tag : -1;
}

void RigidBodiesInternal_CollectDebugColliders (uint32_t mask, DebugColliderCollector &out)
{
	PhysicsWorldState &world = GetWorldState ();
	if (!world.initialized || !world.physics_system)
		return;
	const JPH::BodyInterface     &bi = world.physics_system->GetBodyInterface ();
	const JPH::BodyLockInterface &bli = world.physics_system->GetBodyLockInterface ();
	const float                   upm = UnitsPerMeter ();

	if ((mask & QR_PHYS_DEBUG_RIGID_BODIES) != 0u)
	{
		for (const auto &kv : g_rigid_bodies)
			CollectSingleRigidBodyCollider (kv.second, bi, bli, out);
	}
	if ((mask & QR_PHYS_DEBUG_KINEMATIC_ACTORS) != 0u)
	{
		for (const auto &kv : g_kinematic_actors)
		{
			const KinematicActorEntry &a = kv.second;
			if (a.body_id.IsInvalid () || !bi.IsAdded (a.body_id))
				continue;
			JPH::BodyLockRead lock (bli, a.body_id);
			if (!lock.Succeeded ())
				continue;
			const JPH::Body &body = lock.GetBody ();
			const JPH::RVec3 p = body.GetPosition ();

			qr_physics_debug_collider_t desc {};
			desc.category = QR_PHYS_DEBUG_CAT_KINEMATIC_ACTOR;
			desc.shape_type = QR_PHYS_DEBUG_SHAPE_BOX;
			desc.flags = body.IsActive () ? 0u : static_cast<uint32_t> (QR_PHYS_DEBUG_FLAG_SLEEPING);
			desc.source_id = a.actor_key;
			DebugCollector_SetBoundsFromAABox (body.GetWorldSpaceBounds (), upm, desc);
			desc.pos_qu[0] = static_cast<float> (p.GetX ()) * upm;
			desc.pos_qu[1] = static_cast<float> (p.GetY ()) * upm;
			desc.pos_qu[2] = static_cast<float> (p.GetZ ()) * upm;
			desc.rot_quat[3] = 1.0f;
			desc.half_extents_qu[0] = a.half_extents_m.GetX () * upm;
			desc.half_extents_qu[1] = a.half_extents_m.GetY () * upm;
			desc.half_extents_qu[2] = a.half_extents_m.GetZ () * upm;
			DebugCollector_AddCollider (out, desc);
		}
	}
}

} // namespace qr_phys

extern "C" {

uint32_t QR_PhysicsCore_CreateRigidBody (const qr_rigid_body_desc_t *desc)
{
	using namespace qr_phys;
	PhysicsWorldState &world = GetWorldState ();
	if (!desc)
		return 0u;
	if (!world.initialized)
		QR_PhysicsCore_Init ();
	if (!world.physics_system)
		return 0u;

	const float               mpu = MetersPerUnit ();
	JPH::RefConst<JPH::Shape> shape = BuildRigidShape (*desc, mpu);
	if (!shape)
		return 0u;

	const bool is_debris = (desc->flags & QR_RIGID_FLAG_DEBRIS) != 0u;
	const bool is_kin = (desc->flags & QR_RIGID_FLAG_START_KINEMATIC) != 0u;
	const bool start_sleeping = !is_kin && (desc->flags & QR_RIGID_FLAG_START_SLEEPING) != 0u;

	const JPH::RVec3 pos (desc->pos_qu[0] * mpu, desc->pos_qu[1] * mpu, desc->pos_qu[2] * mpu);
	const JPH::Quat  rot = NormalizeQuatOrIdentity (desc->quat_xyzw);
	JPH::BodyCreationSettings bcs (shape, pos, rot,
	                               is_kin ? JPH::EMotionType::Kinematic : JPH::EMotionType::Dynamic,
	                               is_debris ? Layers::RIGID_DEBRIS : Layers::RIGID_BODY);
	bcs.mAllowDynamicOrKinematic = true;
	bcs.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
	bcs.mMassPropertiesOverride.mMass = std::clamp (desc->mass_kg, 0.2f, 500.0f);
	bcs.mFriction = std::clamp (desc->friction, 0.0f, 1.0f);
	bcs.mRestitution = std::clamp (desc->restitution, 0.0f, 1.0f);
	bcs.mLinearDamping = std::clamp (desc->linear_damping, 0.0f, 1.0f);
	bcs.mAngularDamping = std::clamp (desc->angular_damping, 0.0f, 1.0f);
	bcs.mGravityFactor = desc->gravity_factor;
	bcs.mAllowSleeping = (desc->flags & QR_RIGID_FLAG_NO_SLEEP) == 0u;
	bcs.mMotionQuality =
	    ((desc->flags & (QR_RIGID_FLAG_CONTINUOUS | QR_RIGID_FLAG_DEBRIS)) != 0u) ? JPH::EMotionQuality::LinearCast
	                                                                             : JPH::EMotionQuality::Discrete;
	bcs.mMaxLinearVelocity = 60.0f;
	bcs.mMaxAngularVelocity = 35.0f;
	bcs.mLinearVelocity = JPH::Vec3 (desc->lin_vel_qu[0] * mpu, desc->lin_vel_qu[1] * mpu, desc->lin_vel_qu[2] * mpu);
	bcs.mAngularVelocity = JPH::Vec3 (desc->ang_vel_rad[0], desc->ang_vel_rad[1], desc->ang_vel_rad[2]);
	bcs.mUserData = static_cast<uint64_t> (static_cast<int64_t> (desc->user_tag));

	JPH::BodyInterface &bi = world.physics_system->GetBodyInterface ();
	const JPH::BodyID   id =
	    bi.CreateAndAddBody (bcs, start_sleeping ? JPH::EActivation::DontActivate : JPH::EActivation::Activate);
	if (id.IsInvalid ())
		return 0u;

	const uint32_t handle = g_next_handle++;
	if (g_next_handle == 0u)
		g_next_handle = 1u;

	RigidBodyEntry entry;
	entry.handle = handle;
	entry.body_id = id;
	entry.user_tag = desc->user_tag;
	entry.shape_type = desc->shape_type;
	entry.flags = desc->flags;
	entry.mass_kg = bcs.mMassPropertiesOverride.mMass;
	entry.gravity_factor = desc->gravity_factor;
	for (int a = 0; a < 3; a++)
	{
		entry.half_extents_qu[a] = desc->half_extents_qu[a];
		entry.local_offset_qu[a] = desc->local_offset_qu[a];
	}
	entry.radius_qu = desc->radius_qu;
	entry.half_height_qu = desc->half_height_qu;
	entry.cylinder_axis = desc->cylinder_axis;
	entry.is_kinematic = is_kin;
	g_rigid_bodies[handle] = entry;
	g_body_to_handle[id.GetIndexAndSequenceNumber ()] = handle;
	g_lookup_dirty = true;
	return handle;
}

void QR_PhysicsCore_DestroyRigidBody (uint32_t handle)
{
	using namespace qr_phys;
	const auto it = g_rigid_bodies.find (handle);
	if (it == g_rigid_bodies.end ())
		return;

	PhysicsWorldState &world = GetWorldState ();
	if (world.physics_system && !it->second.body_id.IsInvalid ())
	{
		JPH::BodyInterface &bi = world.physics_system->GetBodyInterface ();
		if (bi.IsAdded (it->second.body_id))
		{
			JPH::AABox box;
			{
				JPH::BodyLockRead lock (world.physics_system->GetBodyLockInterface (), it->second.body_id);
				if (lock.Succeeded ())
					box = lock.GetBody ().GetWorldSpaceBounds ();
			}
			bi.RemoveBody (it->second.body_id);
			if (box.IsValid ())
				WorldInternal_WakeBodiesAroundBox (box, 0u);
		}
		bi.DestroyBody (it->second.body_id);
		g_body_to_handle.erase (it->second.body_id.GetIndexAndSequenceNumber ());
	}
	g_rigid_bodies.erase (it);
	g_lookup_dirty = true;
}

void QR_PhysicsCore_ClearRigidBodies (void)
{
	qr_phys::RigidBodiesInternal_ClearAll ();
}

void QR_PhysicsCore_SetRigidBodyPose (uint32_t handle, const float pos_qu[3], const float quat_xyzw[4], int wake)
{
	using namespace qr_phys;
	RigidBodyEntry *e = FindRigidBody (handle);
	if (!e || !pos_qu || !GetWorldState ().physics_system)
		return;
	const float         mpu = MetersPerUnit ();
	JPH::BodyInterface &bi = GetWorldState ().physics_system->GetBodyInterface ();
	if (!bi.IsAdded (e->body_id))
		return;
	bi.SetPositionAndRotation (e->body_id, JPH::RVec3 (pos_qu[0] * mpu, pos_qu[1] * mpu, pos_qu[2] * mpu),
	                           NormalizeQuatOrIdentity (quat_xyzw),
	                           wake ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
	{
		std::lock_guard<std::mutex> lock (g_contact_mutex);
		g_ground_contact_handles.erase (handle);
	}
}

void QR_PhysicsCore_MoveRigidBodyKinematic (uint32_t handle, const float pos_qu[3], const float quat_xyzw[4], float dt)
{
	using namespace qr_phys;
	RigidBodyEntry *e = FindRigidBody (handle);
	if (!e || !pos_qu || !GetWorldState ().physics_system)
		return;
	JPH::BodyInterface &bi = GetWorldState ().physics_system->GetBodyInterface ();
	if (!bi.IsAdded (e->body_id))
		return;
	const float      mpu = MetersPerUnit ();
	const JPH::RVec3 target_pos (pos_qu[0] * mpu, pos_qu[1] * mpu, pos_qu[2] * mpu);
	const JPH::Quat  target_rot = NormalizeQuatOrIdentity (quat_xyzw);
	if (!e->is_kinematic)
	{
		bi.SetMotionType (e->body_id, JPH::EMotionType::Kinematic, JPH::EActivation::Activate);
		e->is_kinematic = true;
	}
	bi.MoveKinematic (e->body_id, target_pos, target_rot, std::max (dt, 1.0e-4f));
	g_pending_kinematic_move = true;
}

void QR_PhysicsCore_SetRigidBodyVelocity (uint32_t handle, const float lin_vel_qu[3], const float ang_vel_rad[3],
                                          int wake)
{
	using namespace qr_phys;
	RigidBodyEntry *e = FindRigidBody (handle);
	if (!e || !GetWorldState ().physics_system)
		return;
	JPH::BodyInterface &bi = GetWorldState ().physics_system->GetBodyInterface ();
	if (!bi.IsAdded (e->body_id))
		return;
	const float     mpu = MetersPerUnit ();
	const JPH::Vec3 lv = lin_vel_qu ? JPH::Vec3 (lin_vel_qu[0] * mpu, lin_vel_qu[1] * mpu, lin_vel_qu[2] * mpu)
	                                : bi.GetLinearVelocity (e->body_id);
	const JPH::Vec3 av =
	    ang_vel_rad ? JPH::Vec3 (ang_vel_rad[0], ang_vel_rad[1], ang_vel_rad[2]) : bi.GetAngularVelocity (e->body_id);
	bi.SetLinearAndAngularVelocity (e->body_id, lv, av);
	if (wake)
		bi.ActivateBody (e->body_id);
}

void QR_PhysicsCore_SetRigidBodyMotion (uint32_t handle, int is_kinematic)
{
	using namespace qr_phys;
	RigidBodyEntry *e = FindRigidBody (handle);
	if (!e || !GetWorldState ().physics_system)
		return;
	const bool want_kin = (is_kinematic != 0);
	if (e->is_kinematic == want_kin)
		return;
	JPH::BodyInterface &bi = GetWorldState ().physics_system->GetBodyInterface ();
	bi.SetMotionType (e->body_id, want_kin ? JPH::EMotionType::Kinematic : JPH::EMotionType::Dynamic,
	                  JPH::EActivation::Activate);
	e->is_kinematic = want_kin;
}

void QR_PhysicsCore_SetRigidBodyGravityFactor (uint32_t handle, float gravity_factor)
{
	using namespace qr_phys;
	RigidBodyEntry *e = FindRigidBody (handle);
	if (!e || !GetWorldState ().physics_system)
		return;
	e->gravity_factor = gravity_factor;
	JPH::BodyInterface &bi = GetWorldState ().physics_system->GetBodyInterface ();
	bi.SetGravityFactor (e->body_id, gravity_factor);
	if (!e->is_kinematic && bi.IsAdded (e->body_id))
		bi.ActivateBody (e->body_id);
}

void QR_PhysicsCore_SetRigidBodyCollisionEnabled (uint32_t handle, int enabled)
{
	using namespace qr_phys;
	RigidBodyEntry *e = FindRigidBody (handle);
	if (!e || !GetWorldState ().physics_system)
		return;
	const bool want = (enabled != 0);
	if (e->collision_enabled == want)
		return;
	JPH::BodyInterface &bi = GetWorldState ().physics_system->GetBodyInterface ();
	if (want)
		bi.AddBody (e->body_id, JPH::EActivation::Activate);
	else if (bi.IsAdded (e->body_id))
		bi.RemoveBody (e->body_id);
	e->collision_enabled = want;
}

void QR_PhysicsCore_SetRigidBodyLiquid (uint32_t handle, int in_liquid)
{
	using namespace qr_phys;
	RigidBodyEntry *e = FindRigidBody (handle);
	if (e)
		e->in_liquid = (in_liquid != 0);
}

void QR_PhysicsCore_SetRigidBodySleeping (uint32_t handle, int sleeping)
{
	using namespace qr_phys;
	RigidBodyEntry *e = FindRigidBody (handle);
	if (!e || !GetWorldState ().physics_system)
		return;
	JPH::BodyInterface &bi = GetWorldState ().physics_system->GetBodyInterface ();
	if (!bi.IsAdded (e->body_id))
		return;
	if (sleeping)
		bi.DeactivateBody (e->body_id);
	else
		bi.ActivateBody (e->body_id);
}

void QR_PhysicsCore_ApplyRigidBodyImpulse (uint32_t handle, const float impulse_ns[3], const float world_point_qu[3])
{
	using namespace qr_phys;
	RigidBodyEntry *e = FindRigidBody (handle);
	if (!e || e->is_kinematic || !impulse_ns || !GetWorldState ().physics_system)
		return;
	JPH::BodyInterface &bi = GetWorldState ().physics_system->GetBodyInterface ();
	if (!bi.IsAdded (e->body_id))
		return;
	const JPH::Vec3 imp (impulse_ns[0], impulse_ns[1], impulse_ns[2]);
	if (world_point_qu)
	{
		const float mpu = MetersPerUnit ();
		bi.AddImpulse (e->body_id, imp,
		               JPH::RVec3 (world_point_qu[0] * mpu, world_point_qu[1] * mpu, world_point_qu[2] * mpu));
	}
	else
	{
		bi.AddImpulse (e->body_id, imp);
	}
}

void QR_PhysicsCore_ApplyRigidBodyForce (uint32_t handle, const float force_n[3], const float world_point_qu[3])
{
	using namespace qr_phys;
	RigidBodyEntry *e = FindRigidBody (handle);
	if (!e || e->is_kinematic || !force_n || !GetWorldState ().physics_system)
		return;
	JPH::BodyInterface &bi = GetWorldState ().physics_system->GetBodyInterface ();
	if (!bi.IsAdded (e->body_id))
		return;
	const JPH::Vec3 force (force_n[0], force_n[1], force_n[2]);
	if (world_point_qu)
	{
		const float mpu = MetersPerUnit ();
		bi.AddForce (e->body_id, force,
		             JPH::RVec3 (world_point_qu[0] * mpu, world_point_qu[1] * mpu, world_point_qu[2] * mpu));
	}
	else
	{
		bi.AddForce (e->body_id, force);
	}
}

int QR_PhysicsCore_GetRigidBodyState (uint32_t handle, qr_rigid_body_state_t *out_state)
{
	using namespace qr_phys;
	RigidBodyEntry *e = FindRigidBody (handle);
	if (!e || !out_state || !GetWorldState ().physics_system)
		return 0;
	const JPH::BodyInterface &bi = GetWorldState ().physics_system->GetBodyInterface ();
	if (!bi.IsAdded (e->body_id))
		return 0;

	JPH::RVec3 p;
	JPH::Quat  q;
	bi.GetPositionAndRotation (e->body_id, p, q);
	const JPH::Vec3 lv = bi.GetLinearVelocity (e->body_id);
	const JPH::Vec3 av = bi.GetAngularVelocity (e->body_id);
	const float     upm = UnitsPerMeter ();

	out_state->pos_qu[0] = static_cast<float> (p.GetX ()) * upm;
	out_state->pos_qu[1] = static_cast<float> (p.GetY ()) * upm;
	out_state->pos_qu[2] = static_cast<float> (p.GetZ ()) * upm;
	out_state->quat_xyzw[0] = q.GetX ();
	out_state->quat_xyzw[1] = q.GetY ();
	out_state->quat_xyzw[2] = q.GetZ ();
	out_state->quat_xyzw[3] = q.GetW ();
	out_state->lin_vel_qu[0] = lv.GetX () * upm;
	out_state->lin_vel_qu[1] = lv.GetY () * upm;
	out_state->lin_vel_qu[2] = lv.GetZ () * upm;
	out_state->ang_vel_rad[0] = av.GetX ();
	out_state->ang_vel_rad[1] = av.GetY ();
	out_state->ang_vel_rad[2] = av.GetZ ();
	out_state->is_active = bi.IsActive (e->body_id) ? 1 : 0;
	out_state->is_kinematic = e->is_kinematic ? 1 : 0;
	{
		std::lock_guard<std::mutex> lock (g_contact_mutex);
		e->has_ground_contact = (g_ground_contact_handles.find (handle) != g_ground_contact_handles.end ());
	}
	out_state->has_ground_contact = e->has_ground_contact ? 1 : 0;
	return 1;
}

int QR_PhysicsCore_PopRigidBodyContact (qr_rigid_body_contact_t *out_contact)
{
	using namespace qr_phys;
	std::lock_guard<std::mutex> lock (g_contact_mutex);
	if (g_contact_queue.empty ())
		return 0;
	if (out_contact)
		*out_contact = g_contact_queue.front ();
	g_contact_queue.pop_front ();
	return 1;
}

void QR_PhysicsCore_SyncKinematicActors (const qr_kinematic_actor_sync_t *actors, uint32_t count, float dt)
{
	using namespace qr_phys;
	PhysicsWorldState &world = GetWorldState ();
	if (!world.initialized || !world.physics_system)
		return;

	g_actor_sync_gen++;
	for (uint32_t i = 0u; i < count; i++)
		SyncSingleKinematicActor (actors[i], dt, g_actor_sync_gen);

	JPH::BodyInterface &bi = world.physics_system->GetBodyInterface ();
	for (auto it = g_kinematic_actors.begin (); it != g_kinematic_actors.end ();)
	{
		if (it->second.last_sync != g_actor_sync_gen)
		{
			if (!it->second.body_id.IsInvalid ())
			{
				if (bi.IsAdded (it->second.body_id))
					bi.RemoveBody (it->second.body_id);
				bi.DestroyBody (it->second.body_id);
			}
			it = g_kinematic_actors.erase (it);
		}
		else
		{
			++it;
		}
	}
	RebuildPlayerActorList ();
}

} // extern "C"
