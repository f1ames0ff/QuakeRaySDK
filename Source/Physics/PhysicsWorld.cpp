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

#include <Jolt/Geometry/AABox.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/RegisterTypes.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <thread>
#include <unordered_map>
#include <vector>

namespace qr_phys
{

namespace
{

constexpr float kPiF = 3.14159265358979323846f;
constexpr float kDegToRad = kPiF / 180.0f;

class QrBroadPhaseLayerInterface final : public JPH::BroadPhaseLayerInterface
{
public:
	QrBroadPhaseLayerInterface ()
	{
		mObjectToBroadPhase[Layers::NON_MOVING] = BroadPhaseLayers::NON_MOVING;
		mObjectToBroadPhase[Layers::KINEMATIC_BRUSH] = BroadPhaseLayers::MOVING;
		mObjectToBroadPhase[Layers::RAGDOLL] = BroadPhaseLayers::MOVING;
		mObjectToBroadPhase[Layers::CHUNKS] = BroadPhaseLayers::MOVING;
		mObjectToBroadPhase[Layers::RIGID_BODY] = BroadPhaseLayers::MOVING;
		mObjectToBroadPhase[Layers::RIGID_DEBRIS] = BroadPhaseLayers::MOVING;
		mObjectToBroadPhase[Layers::KINEMATIC_ACTOR] = BroadPhaseLayers::MOVING;
	}

	JPH::uint GetNumBroadPhaseLayers () const override
	{
		return BroadPhaseLayers::NUM_LAYERS;
	}

	JPH::BroadPhaseLayer GetBroadPhaseLayer (JPH::ObjectLayer inLayer) const override
	{
		return (inLayer < Layers::NUM_LAYERS) ? mObjectToBroadPhase[inLayer] : BroadPhaseLayers::MOVING;
	}

#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
	const char *GetBroadPhaseLayerName (JPH::BroadPhaseLayer inLayer) const override
	{
		if (inLayer == BroadPhaseLayers::NON_MOVING)
			return "NON_MOVING";
		if (inLayer == BroadPhaseLayers::MOVING)
			return "MOVING";
		return "INVALID";
	}
#endif

private:
	JPH::BroadPhaseLayer mObjectToBroadPhase[Layers::NUM_LAYERS];
};

class QrObjectVsBroadPhaseLayerFilter final : public JPH::ObjectVsBroadPhaseLayerFilter
{
public:
	bool ShouldCollide (JPH::ObjectLayer inLayer1, JPH::BroadPhaseLayer inLayer2) const override
	{
		if (inLayer1 == Layers::NON_MOVING || inLayer1 == Layers::KINEMATIC_BRUSH ||
		    inLayer1 == Layers::KINEMATIC_ACTOR)
		{
			return inLayer2 == BroadPhaseLayers::MOVING;
		}
		return true;
	}
};

class QrObjectLayerPairFilter final : public JPH::ObjectLayerPairFilter
{
public:
	bool ShouldCollide (JPH::ObjectLayer inObject1, JPH::ObjectLayer inObject2) const override
	{
		if (inObject1 >= Layers::NUM_LAYERS || inObject2 >= Layers::NUM_LAYERS)
			return false;
		static constexpr uint32_t kLayerMask[Layers::NUM_LAYERS] = {
			(1u << Layers::RAGDOLL) | (1u << Layers::CHUNKS) | (1u << Layers::RIGID_BODY) |
			    (1u << Layers::RIGID_DEBRIS),
			(1u << Layers::RAGDOLL) | (1u << Layers::CHUNKS) | (1u << Layers::RIGID_BODY) |
			    (1u << Layers::RIGID_DEBRIS),
			(1u << Layers::NON_MOVING) | (1u << Layers::KINEMATIC_BRUSH) | (1u << Layers::RAGDOLL) |
			    (1u << Layers::RIGID_BODY),
			(1u << Layers::NON_MOVING) | (1u << Layers::KINEMATIC_BRUSH) | (1u << Layers::RIGID_BODY),
			(1u << Layers::NON_MOVING) | (1u << Layers::KINEMATIC_BRUSH) | (1u << Layers::RAGDOLL) |
			    (1u << Layers::CHUNKS) | (1u << Layers::RIGID_BODY) | (1u << Layers::RIGID_DEBRIS) |
			    (1u << Layers::KINEMATIC_ACTOR),
			(1u << Layers::NON_MOVING) | (1u << Layers::KINEMATIC_BRUSH) | (1u << Layers::RIGID_BODY),
			(1u << Layers::RIGID_BODY),
		};
		return (kLayerMask[inObject1] & (1u << inObject2)) != 0u;
	}
};

struct KinematicBrushEntry
{
	JPH::RefConst<JPH::Shape> shape;
	JPH::BodyID               body_id;
	JPH::RVec3                target_pos = JPH::RVec3::sZero ();
	JPH::Quat                 target_rot = JPH::Quat::sIdentity ();
	JPH::RVec3                step_start_pos = JPH::RVec3::sZero ();
	JPH::Quat                 step_start_rot = JPH::Quat::sIdentity ();
	JPH::AABox                last_world_box;
	uint64_t                  last_sync = 0u;
	bool                      placed = false;
	bool                      has_world_box = false;
	bool                      is_static = false;
};

class QrContactListener final : public JPH::ContactListener
{
public:
	JPH::ValidateResult OnContactValidate (const JPH::Body &inBody1, const JPH::Body &inBody2,
	                                       JPH::RVec3Arg inBaseOffset,
	                                       const JPH::CollideShapeResult &inCollisionResult) override
	{
		(void)inBaseOffset;
		(void)inCollisionResult;
		const JPH::ObjectLayer l1 = inBody1.GetObjectLayer ();
		const JPH::ObjectLayer l2 = inBody2.GetObjectLayer ();
		const bool actor1 = (l1 == Layers::KINEMATIC_ACTOR && l2 == Layers::RIGID_BODY &&
		                     RigidBodiesInternal_IsPlayerActorBody (inBody1.GetID ().GetIndexAndSequenceNumber ()));
		const bool actor2 = (l2 == Layers::KINEMATIC_ACTOR && l1 == Layers::RIGID_BODY &&
		                     RigidBodiesInternal_IsPlayerActorBody (inBody2.GetID ().GetIndexAndSequenceNumber ()));
		if (actor1 || actor2)
		{
			const JPH::Body &actor = actor1 ? inBody1 : inBody2;
			const JPH::Body &rb = actor1 ? inBody2 : inBody1;
			if (rb.GetWorldSpaceBounds ().mMax.GetZ () <= actor.GetWorldSpaceBounds ().mMin.GetZ () + 0.08f)
				return JPH::ValidateResult::RejectAllContactsForThisBodyPair;
		}
		return JPH::ValidateResult::AcceptAllContactsForThisBodyPair;
	}

	void OnContactAdded (const JPH::Body &inBody1, const JPH::Body &inBody2, const JPH::ContactManifold &inManifold,
	                     JPH::ContactSettings &ioSettings) override
	{
		(void)ioSettings;
		HandleContact (inBody1, inBody2, inManifold);
		HandleChunkImpact (inBody1, inBody2, inManifold);
		RigidBodiesInternal_RecordContact (inBody1, inBody2, inManifold, true);
	}

	void OnContactPersisted (const JPH::Body &inBody1, const JPH::Body &inBody2,
	                         const JPH::ContactManifold &inManifold, JPH::ContactSettings &ioSettings) override
	{
		(void)ioSettings;
		HandleContact (inBody1, inBody2, inManifold);
		RigidBodiesInternal_RecordContact (inBody1, inBody2, inManifold, false);
	}

private:
	static void HandleChunkImpact (const JPH::Body &inBody1, const JPH::Body &inBody2,
	                               const JPH::ContactManifold &inManifold)
	{
		const JPH::ObjectLayer l1 = inBody1.GetObjectLayer ();
		const JPH::ObjectLayer l2 = inBody2.GetObjectLayer ();
		const bool             c1 = (l1 == Layers::CHUNKS);
		const bool             c2 = (l2 == Layers::CHUNKS);
		if (c1 == c2)
			return;

		const JPH::Body       &chunk_body = c1 ? inBody1 : inBody2;
		const JPH::Body       &env_body = c1 ? inBody2 : inBody1;
		const JPH::ObjectLayer env_layer = env_body.GetObjectLayer ();
		if (env_layer != Layers::KINEMATIC_BRUSH && env_layer != Layers::NON_MOVING &&
		    env_layer != Layers::RIGID_BODY)
			return;

		const JPH::Vec3 n_raw = c1 ? inManifold.mWorldSpaceNormal : -inManifold.mWorldSpaceNormal;
		const float     n_len = n_raw.Length ();
		if (n_len <= 1e-6f)
			return;
		const JPH::Vec3 n_out = n_raw / n_len;

		const JPH::Vec3 rel_vel = chunk_body.GetLinearVelocity () - env_body.GetLinearVelocity ();
		const float     approach = rel_vel.Dot (n_out);
		if (approach < 1.35f)
			return;

		const JPH::RVec3 cp = !inManifold.mRelativeContactPointsOn1.empty ()
		                          ? inManifold.GetWorldSpaceContactPointOn1 (0)
		                          : chunk_body.GetCenterOfMassPosition ();
		ChunkRawImpact ev;
		ev.body_raw = chunk_body.GetID ().GetIndexAndSequenceNumber ();
		ev.pos_qu[0] = static_cast<float> (cp.GetX ()) * UnitsPerMeter ();
		ev.pos_qu[1] = static_cast<float> (cp.GetY ()) * UnitsPerMeter ();
		ev.pos_qu[2] = static_cast<float> (cp.GetZ ()) * UnitsPerMeter ();
		ev.speed_m_s = approach;
		ChunksInternal_RecordImpact (ev);
	}

	static void HandleContact (const JPH::Body &inBody1, const JPH::Body &inBody2,
	                           const JPH::ContactManifold &inManifold)
	{
		if (inManifold.mPenetrationDepth <= 0.0f)
			return;

		const JPH::ObjectLayer l1 = inBody1.GetObjectLayer ();
		const JPH::ObjectLayer l2 = inBody2.GetObjectLayer ();
		const bool             rag1 = (l1 == Layers::RAGDOLL);
		const bool             rag2 = (l2 == Layers::RAGDOLL);
		if (rag1 == rag2)
			return;

		const JPH::Body       &rag_body = rag1 ? inBody1 : inBody2;
		const JPH::Body       &env_body = rag1 ? inBody2 : inBody1;
		const JPH::ObjectLayer env_layer = env_body.GetObjectLayer ();
		if (env_layer != Layers::KINEMATIC_BRUSH && env_layer != Layers::NON_MOVING)
			return;

		const int entnum = static_cast<int> (rag_body.GetUserData ());
		if (entnum <= 0)
			return;

		const JPH::Vec3 n_raw = rag2 ? inManifold.mWorldSpaceNormal : -inManifold.mWorldSpaceNormal;
		const float     n_len = n_raw.Length ();
		if (n_len <= 1e-6f)
			return;
		const JPH::Vec3 n = n_raw / n_len;

		RagdollEnvContact c;
		c.entnum = entnum;
		c.rag_body_raw = rag_body.GetID ().GetIndexAndSequenceNumber ();
		c.other_body_raw = env_body.GetID ().GetIndexAndSequenceNumber ();
		c.normal_into_rag[0] = n.GetX ();
		c.normal_into_rag[1] = n.GetY ();
		c.normal_into_rag[2] = n.GetZ ();
		c.penetration_m = inManifold.mPenetrationDepth;
		c.other_is_kinematic = (env_layer == Layers::KINEMATIC_BRUSH);
		c.other_is_moving = c.other_is_kinematic &&
		                    (env_body.GetLinearVelocity ().LengthSq () > 0.01f ||
		                     env_body.GetAngularVelocity ().LengthSq () > 0.01f);
		RagdollInternal_RecordEnvContact (c);
	}
};

QrBroadPhaseLayerInterface     g_broadphase_layers;
QrObjectVsBroadPhaseLayerFilter g_obj_vs_bp_filter;
QrObjectLayerPairFilter        g_obj_pair_filter;
QrContactListener              g_contact_listener;
PhysicsWorldState              g_world;
std::unordered_map<uint64_t, KinematicBrushEntry> g_brushes;
std::vector<JPH::BodyID>       g_test_bodies;
uint64_t                       g_brush_sync_gen = 0u;

bool IsFloatTriangleValid (const JPH::VertexList &verts, const JPH::IndexedTriangle &tri)
{
	const JPH::Vec3 a (verts[tri.mIdx[0]]);
	const JPH::Vec3 b (verts[tri.mIdx[1]]);
	const JPH::Vec3 c (verts[tri.mIdx[2]]);
	const JPH::Vec3 ab = b - a;
	const JPH::Vec3 ac = c - a;
	const JPH::Vec3 bc = c - b;
	const float     area4_sq = ab.Cross (ac).LengthSq ();
	const float     max_edge_sq = std::max ({ab.LengthSq (), ac.LengthSq (), bc.LengthSq ()});
	return (area4_sq > 1.0e-6f) && (max_edge_sq > 1.0e-6f) && (area4_sq / max_edge_sq > 1.0e-6f);
}

bool IsQuantizedTriangleValid (const JPH::VertexList &verts, const JPH::IndexedTriangle &tri,
                               const JPH::Vec3 &bounds_min, const JPH::Vec3 &compress_scale,
                               const JPH::Vec3 &decompress_scale)
{
	JPH::UVec4      q[3];
	JPH::Vec3       dec[3];
	const JPH::Vec3 half = JPH::Vec3::sReplicate (0.5f);

	for (int k = 0; k < 3; k++)
	{
		const JPH::Vec3 p (verts[tri.mIdx[k]]);
		q[k] = ((p - bounds_min) * compress_scale + half).ToInt ();
		dec[k] = bounds_min + JPH::Vec3 (q[k].ToFloat ()) * decompress_scale;
	}
	if (q[0] == q[1] || q[1] == q[2] || q[0] == q[2])
		return false;

	const JPH::Vec3 cr = (dec[1] - dec[0]).Cross (dec[2] - dec[0]);
	return cr.LengthSq () > 1.0e-8f;
}

JPH::IndexedTriangleList FilterQuantizedNonDegenerateTriangles (const JPH::VertexList &verts,
                                                                 const JPH::IndexedTriangleList &raw_tris)
{
	constexpr float kCodecMask = static_cast<float> ((1u << 21) - 1u);

	JPH::IndexedTriangleList filtered;
	filtered.reserve (raw_tris.size ());
	for (const JPH::IndexedTriangle &tri : raw_tris)
	{
		if (IsFloatTriangleValid (verts, tri))
			filtered.push_back (tri);
	}

	for (int pass = 0; pass < 2 && !filtered.empty (); pass++)
	{
		JPH::AABox bounds;
		for (const JPH::IndexedTriangle &tri : filtered)
		{
			for (uint32_t idx : tri.mIdx)
				bounds.Encapsulate (JPH::Vec3 (verts[idx]));
		}
		const JPH::Vec3 size = JPH::Vec3::sMax (bounds.GetSize (), JPH::Vec3::sReplicate (1.0e-20f));
		const JPH::Vec3 compress_scale = JPH::Vec3::sReplicate (kCodecMask) / size;
		const JPH::Vec3 decompress_scale = size / JPH::Vec3::sReplicate (kCodecMask);

		size_t write = 0u;
		for (size_t i = 0u; i < filtered.size (); i++)
		{
			if (IsQuantizedTriangleValid (verts, filtered[i], bounds.mMin, compress_scale, decompress_scale))
				filtered[write++] = filtered[i];
		}
		if (write == filtered.size ())
			break;
		filtered.resize (write);
	}
	return filtered;
}

JPH::Quat BrushAnglesToQuat (const float angles_deg[3])
{
	const float pitch = angles_deg[0] * kDegToRad;
	const float yaw = angles_deg[1] * kDegToRad;
	const float roll = angles_deg[2] * kDegToRad;

	return JPH::Quat::sRotation (JPH::Vec3::sAxisZ (), yaw) *
	       JPH::Quat::sRotation (JPH::Vec3::sAxisY (), pitch) *
	       JPH::Quat::sRotation (JPH::Vec3::sAxisX (), roll);
}

bool QuatRotClose (const JPH::Quat &a, const JPH::Quat &b, float tol_sq = 1e-6f)
{
	const JPH::Quat aligned = (a.Dot (b) < 0.0f) ? -b : b;
	return a.IsClose (aligned, tol_sq);
}

JPH::RefConst<JPH::Shape> BuildMeshShapeFromDesc (const qr_mesh_desc_t &mesh)
{
	if (!mesh.vertices_xyz || mesh.num_vertices < 3u || !mesh.indices || mesh.num_indices < 3u)
		return nullptr;

	JPH::VertexList verts;
	verts.reserve (mesh.num_vertices);
	for (uint32_t i = 0u; i < mesh.num_vertices; i++)
	{
		const float x = mesh.vertices_xyz[i * 3u + 0u] * MetersPerUnit ();
		const float y = mesh.vertices_xyz[i * 3u + 1u] * MetersPerUnit ();
		const float z = mesh.vertices_xyz[i * 3u + 2u] * MetersPerUnit ();
		verts.emplace_back (x, y, z);
	}

	JPH::IndexedTriangleList tris;
	tris.reserve (mesh.num_indices / 3u);
	for (uint32_t i = 0u; i + 2u < mesh.num_indices; i += 3u)
	{
		const uint32_t a = mesh.indices[i + 0u];
		const uint32_t b = mesh.indices[i + 1u];
		const uint32_t c = mesh.indices[i + 2u];
		if (a < mesh.num_vertices && b < mesh.num_vertices && c < mesh.num_vertices)
			tris.emplace_back (a, b, c, 0u);
	}

	tris = FilterQuantizedNonDegenerateTriangles (verts, tris);
	if (tris.empty ())
		return nullptr;

	JPH::MeshShapeSettings settings (std::move (verts), std::move (tris));
	settings.Sanitize ();
	if (settings.mIndexedTriangles.empty ())
		return nullptr;
	JPH::Shape::ShapeResult result = settings.Create ();
	if (result.HasError ())
		return nullptr;

	return result.Get ();
}

void DestroyWorldBody ()
{
	if (!g_world.physics_system || g_world.world_body_id.IsInvalid ())
		return;

	JPH::BodyInterface &bi = g_world.physics_system->GetBodyInterface ();
	if (bi.IsAdded (g_world.world_body_id))
		bi.RemoveBody (g_world.world_body_id);
	bi.DestroyBody (g_world.world_body_id);
	g_world.world_body_id = JPH::BodyID ();
}

void DestroyAllKinematicBrushes ()
{
	if (g_world.physics_system)
	{
		JPH::BodyInterface &bi = g_world.physics_system->GetBodyInterface ();
		for (auto &kv : g_brushes)
		{
			if (!kv.second.body_id.IsInvalid ())
			{
				if (bi.IsAdded (kv.second.body_id))
					bi.RemoveBody (kv.second.body_id);
				bi.DestroyBody (kv.second.body_id);
			}
		}
	}
	g_brushes.clear ();
	g_brush_sync_gen = 0u;
}

void DestroyAllTestBodies ()
{
	if (g_world.physics_system)
	{
		JPH::BodyInterface &bi = g_world.physics_system->GetBodyInterface ();
		for (const JPH::BodyID id : g_test_bodies)
		{
			if (!id.IsInvalid ())
			{
				if (bi.IsAdded (id))
					bi.RemoveBody (id);
				bi.DestroyBody (id);
			}
		}
	}
	g_test_bodies.clear ();
}

JPH::AABox ComputeShapeWorldBox (const JPH::Shape *shape, const JPH::RVec3 &pos, const JPH::Quat &rot)
{
	const JPH::RVec3  com = pos + rot * shape->GetCenterOfMass ();
	const JPH::RMat44 com_xf = JPH::RMat44::sRotationTranslation (rot, com);
	return shape->GetWorldSpaceBounds (com_xf, JPH::Vec3::sReplicate (1.0f));
}

void WakeBodiesAroundBox (const JPH::AABox &raw_box, uint64_t wake_gen)
{
	static uint64_t g_wake_gen = 1u;
	const uint64_t  eff_gen = (wake_gen != 0u) ? wake_gen : ++g_wake_gen;

	JPH::AABox world_box = raw_box;
	world_box.mMin -= JPH::Vec3 (0.25f, 0.25f, 0.25f);
	world_box.mMax += JPH::Vec3 (0.25f, 0.25f, 0.35f);

	JPH::SpecifiedBroadPhaseLayerFilter bp_filter (BroadPhaseLayers::MOVING);
	class DynamicBodyLayerFilter final : public JPH::ObjectLayerFilter
	{
	public:
		bool ShouldCollide (JPH::ObjectLayer inLayer) const override
		{
			return inLayer == Layers::RAGDOLL || inLayer == Layers::CHUNKS ||
			       inLayer == Layers::RIGID_BODY || inLayer == Layers::RIGID_DEBRIS;
		}
	};
	DynamicBodyLayerFilter obj_filter;
	g_world.physics_system->GetBodyInterface ().ActivateBodiesInAABox (world_box, bp_filter, obj_filter);
	RagdollInternal_WakeInBox (world_box);
	ChunksInternal_WakeInBox (world_box, eff_gen);
	RigidBodiesInternal_WakeInBox (world_box);
}

void ReaddCulledBrush (JPH::BodyInterface &bi, KinematicBrushEntry &entry, const JPH::RVec3 &target_pos,
                       const JPH::Quat &target_rot, uint64_t sync_gen)
{
	const bool moved_while_culled =
	    entry.has_world_box &&
	    (!entry.target_pos.IsClose (target_pos, 1e-6f) || !QuatRotClose (entry.target_rot, target_rot));
	const JPH::AABox prev_box = entry.last_world_box;

	bi.SetPositionAndRotation (entry.body_id, target_pos, target_rot, JPH::EActivation::DontActivate);
	bi.SetLinearAndAngularVelocity (entry.body_id, JPH::Vec3::sZero (), JPH::Vec3::sZero ());
	bi.AddBody (entry.body_id, JPH::EActivation::DontActivate);

	const JPH::AABox new_box = ComputeShapeWorldBox (entry.shape.GetPtr (), target_pos, target_rot);
	WakeBodiesAroundBox (new_box, sync_gen);
	if (moved_while_culled)
		WakeBodiesAroundBox (prev_box, sync_gen);

	entry.target_pos = target_pos;
	entry.target_rot = target_rot;
	entry.last_world_box = new_box;
	entry.has_world_box = true;
	entry.placed = true;
	entry.last_sync = sync_gen;
}

void SyncSingleBrush (const qr_kinematic_sync_t &src, float dt, uint64_t sync_gen)
{
	(void)dt;
	JPH::BodyInterface  &bi = g_world.physics_system->GetBodyInterface ();
	KinematicBrushEntry &entry = g_brushes[src.brush_key];

	if (!entry.shape)
		entry.shape = BuildMeshShapeFromDesc (src.mesh);
	if (!entry.shape)
		return;

	const JPH::RVec3 target_pos (src.origin_qu[0] * MetersPerUnit (),
	                             src.origin_qu[1] * MetersPerUnit (),
	                             src.origin_qu[2] * MetersPerUnit ());
	JPH::Quat target_rot = BrushAnglesToQuat (src.angles_deg);
	if (src.has_quat != 0)
	{
		const JPH::Quat q (src.quat_xyzw[0], src.quat_xyzw[1], src.quat_xyzw[2], src.quat_xyzw[3]);
		const float     len_sq = q.LengthSq ();
		if (len_sq > 1.0e-8f)
			target_rot = q / std::sqrt (len_sq);
	}
	const bool want_static = (src.is_static != 0);

	if (entry.body_id.IsInvalid ())
	{
		JPH::BodyCreationSettings bcs (entry.shape, target_pos, target_rot,
		                               want_static ? JPH::EMotionType::Static : JPH::EMotionType::Kinematic,
		                               want_static ? Layers::NON_MOVING : Layers::KINEMATIC_BRUSH);
		if (!want_static)
		{
			bcs.mOverrideMassProperties = JPH::EOverrideMassProperties::MassAndInertiaProvided;
			bcs.mMassPropertiesOverride.mMass = 1000.0f;
			bcs.mMassPropertiesOverride.mInertia = JPH::Mat44::sIdentity ();
		}
		bcs.mFriction = 0.7f;
		bcs.mRestitution = 0.05f;
		bcs.mUserData = static_cast<uint64_t> (static_cast<int64_t> (src.user_tag));
		entry.body_id = bi.CreateAndAddBody (bcs, JPH::EActivation::DontActivate);
		entry.target_pos = target_pos;
		entry.target_rot = target_rot;
		entry.last_world_box = ComputeShapeWorldBox (entry.shape.GetPtr (), target_pos, target_rot);
		entry.has_world_box = true;
		entry.placed = true;
		entry.is_static = want_static;
		entry.last_sync = sync_gen;
		return;
	}

	if (!bi.IsAdded (entry.body_id))
	{
		ReaddCulledBrush (bi, entry, target_pos, target_rot, sync_gen);
		return;
	}

	const bool target_changed = !entry.placed ||
	                            !entry.target_pos.IsClose (target_pos, 1e-6f) ||
	                            !QuatRotClose (entry.target_rot, target_rot);
	if (target_changed)
	{
		JPH::AABox curr_box = ComputeShapeWorldBox (entry.shape.GetPtr (), target_pos, target_rot);
		{
			JPH::BodyLockRead lock (g_world.physics_system->GetBodyLockInterface (), entry.body_id);
			if (lock.Succeeded ())
				curr_box = lock.GetBody ().GetWorldSpaceBounds ();
			else if (entry.has_world_box)
				curr_box = entry.last_world_box;
		}
		const JPH::AABox next_box = ComputeShapeWorldBox (entry.shape.GetPtr (), target_pos, target_rot);
		JPH::AABox       wake_box = curr_box;
		wake_box.Encapsulate (next_box);
		WakeBodiesAroundBox (wake_box, sync_gen);

		entry.target_pos = target_pos;
		entry.target_rot = target_rot;
		entry.last_world_box = next_box;
		entry.has_world_box = true;
	}
	entry.placed = true;
	entry.last_sync = sync_gen;
}

bool AnyKinematicBrushNeedsMove ()
{
	if (!g_world.physics_system)
		return false;
	const JPH::BodyInterface &bi = g_world.physics_system->GetBodyInterface ();
	for (const auto &kv : g_brushes)
	{
		const KinematicBrushEntry &e = kv.second;
		if (e.is_static || !e.placed || e.body_id.IsInvalid () || !bi.IsAdded (e.body_id))
			continue;
		JPH::RVec3 cur_p;
		JPH::Quat  cur_r;
		bi.GetPositionAndRotation (e.body_id, cur_p, cur_r);
		if (!cur_p.IsClose (e.target_pos, 1e-6f) || !QuatRotClose (cur_r, e.target_rot))
			return true;
	}
	return false;
}

bool IsPhysicsWorldIdle ()
{
	return RagdollInternal_CountActive (nullptr, nullptr) == 0u && ChunksInternal_CountDynamic () == 0u &&
	       g_world.physics_system->GetNumActiveBodies (JPH::EBodyType::RigidBody) == 0u &&
	       !AnyKinematicBrushNeedsMove () && !RigidBodiesInternal_HasPendingKinematicMove ();
}

int ConsumeSubstepPlan (double dt)
{
	constexpr double kFixedStep = 1.0 / 60.0;
	g_world.time_accum += std::clamp (dt, 0.0, 0.05);
	int    planned = 0;
	double probe = g_world.time_accum;
	while (probe >= kFixedStep && planned < 4)
	{
		probe -= kFixedStep;
		planned++;
	}
	return planned;
}

void RecordBrushStarts (JPH::BodyInterface &bi)
{
	for (auto &kv : g_brushes)
	{
		KinematicBrushEntry &e = kv.second;
		if (!e.is_static && e.placed && !e.body_id.IsInvalid () && bi.IsAdded (e.body_id))
			bi.GetPositionAndRotation (e.body_id, e.step_start_pos, e.step_start_rot);
	}
}

void AdvanceBrushesSubstep (JPH::BodyInterface &bi, float alpha, float fixed_step)
{
	for (auto &kv : g_brushes)
	{
		KinematicBrushEntry &e = kv.second;
		if (e.is_static || !e.placed || e.body_id.IsInvalid () || !bi.IsAdded (e.body_id))
			continue;
		const bool needs_move =
		    !e.step_start_pos.IsClose (e.target_pos, 1e-6f) || !QuatRotClose (e.step_start_rot, e.target_rot);
		if (needs_move)
		{
			const JPH::RVec3 sub_pos = e.step_start_pos + JPH::Vec3 (e.target_pos - e.step_start_pos) * alpha;
			const JPH::Quat  target_q = (e.step_start_rot.Dot (e.target_rot) < 0.0f) ? -e.target_rot : e.target_rot;
			bi.MoveKinematic (e.body_id, sub_pos, e.step_start_rot.SLERP (target_q, alpha), fixed_step);
		}
		else if (bi.IsActive (e.body_id))
		{
			bi.SetLinearAndAngularVelocity (e.body_id, JPH::Vec3::sZero (), JPH::Vec3::sZero ());
			bi.DeactivateBody (e.body_id);
		}
	}
}

void RunPhysicsSubstep (JPH::BodyInterface &bi, float fixed_step, float alpha)
{
	AdvanceBrushesSubstep (bi, alpha, fixed_step);
	RagdollInternal_BeginSubstepContacts ();
	ChunksInternal_BeginSubstepContacts ();
	RigidBodiesInternal_BeginSubstepContacts ();
	RagdollInternal_AdvanceAges (fixed_step);
	RagdollInternal_ApplyLiquidForces (fixed_step);
	ChunksInternal_ApplyLiquidForces (fixed_step);
	RigidBodiesInternal_ApplyLiquidForces (fixed_step);
	RagdollInternal_PreStepWallPins (fixed_step);
	g_world.physics_system->Update (fixed_step, 1, g_world.temp_allocator.get (), g_world.job_system.get ());
	RagdollInternal_PostStepWallPins ();
	RagdollInternal_EvaluateCrushes ();
	ChunksInternal_EvaluateImpacts ();
}

class QrExternalJobSystem final : public JPH::JobSystemWithBarrier
{
public:
	QrExternalJobSystem (JPH::uint inMaxJobs, JPH::uint inMaxBarriers, qr_physics_submit_job_fn submitJob,
	                     qr_physics_get_max_concurrency_fn getMaxConcurrency, void *jobUserData)
	    : JPH::JobSystemWithBarrier (inMaxBarriers), mSubmitJob (submitJob),
	      mGetMaxConcurrency (getMaxConcurrency), mJobUserData (jobUserData)
	{
		mJobs.Init (inMaxJobs, inMaxJobs);
	}

	~QrExternalJobSystem () override
	{
		while (mInFlightExternalJobs.load (std::memory_order_acquire) != 0u)
			std::this_thread::yield ();
	}

	int GetMaxConcurrency () const override
	{
		const int requested = mGetMaxConcurrency ? mGetMaxConcurrency (mJobUserData) : 1;
		return std::clamp (requested, 1, 12);
	}

	JobHandle CreateJob (const char *inJobName, JPH::ColorArg inColor, const JobFunction &inJobFunction,
	                     JPH::uint32 inNumDependencies = 0u) override
	{
		JPH::uint32 index = AvailableJobs::cInvalidObjectIndex;
		for (;;)
		{
			index = mJobs.ConstructObject (inJobName, inColor, this, inJobFunction, inNumDependencies);
			if (index != AvailableJobs::cInvalidObjectIndex)
				break;
			std::this_thread::sleep_for (std::chrono::microseconds (100));
		}
		Job      *job = &mJobs.Get (index);
		JobHandle handle (job);
		if (inNumDependencies == 0u)
			QueueJob (job);
		return handle;
	}

protected:
	void FreeJob (Job *inJob) override
	{
		mJobs.DestructObject (inJob);
	}

	void QueueJob (Job *inJob) override
	{
		inJob->AddRef ();
		mInFlightExternalJobs.fetch_add (1u, std::memory_order_acq_rel);
		if (mSubmitJob (&ExecuteExternalJob, inJob, mJobUserData) == 0)
		{
			inJob->Execute ();
			inJob->Release ();
			mInFlightExternalJobs.fetch_sub (1u, std::memory_order_release);
		}
	}

	void QueueJobs (Job **inJobs, JPH::uint inNumJobs) override
	{
		for (JPH::uint i = 0u; i < inNumJobs; ++i)
			QueueJob (inJobs[i]);
	}

private:
	static void ExecuteExternalJob (void *ctx)
	{
		auto *job = static_cast<Job *> (ctx);
		auto *self = static_cast<QrExternalJobSystem *> (job->GetJobSystem ());
		job->Execute ();
		job->Release ();
		self->mInFlightExternalJobs.fetch_sub (1u, std::memory_order_release);
	}

	using AvailableJobs = JPH::FixedSizeFreeList<Job>;

	qr_physics_submit_job_fn          mSubmitJob = nullptr;
	qr_physics_get_max_concurrency_fn mGetMaxConcurrency = nullptr;
	void                             *mJobUserData = nullptr;
	AvailableJobs                     mJobs;
	std::atomic<uint32_t>             mInFlightExternalJobs {0u};
};

} // namespace

PhysicsWorldState &GetWorldState ()
{
	return g_world;
}

void WorldInternal_WakeBodiesAroundBox (const JPH::AABox &raw_box, uint64_t wake_gen)
{
	WakeBodiesAroundBox (raw_box, wake_gen);
}

bool WorldInternal_BoxTouchesKinematicBrush (const JPH::AABox &box)
{
	if (!g_world.initialized || !g_world.physics_system)
		return false;

	const JPH::BodyInterface     &bi = g_world.physics_system->GetBodyInterface ();
	const JPH::BodyLockInterface &bli = g_world.physics_system->GetBodyLockInterface ();
	for (const auto &kv : g_brushes)
	{
		const KinematicBrushEntry &e = kv.second;
		if (!e.placed || e.body_id.IsInvalid () || !bi.IsAdded (e.body_id))
			continue;
		JPH::BodyLockRead lock (bli, e.body_id);
		if (lock.Succeeded () && lock.GetBody ().GetWorldSpaceBounds ().Overlaps (box))
			return true;
	}
	return false;
}

void CollectSingleKinematicBrushCollider (uint64_t brush_key, const KinematicBrushEntry &entry,
                                          const JPH::BodyInterface &bi, const JPH::BodyLockInterface &bli,
                                          DebugColliderCollector &out)
{
	if (!entry.placed || entry.body_id.IsInvalid () || !bi.IsAdded (entry.body_id))
		return;
	JPH::BodyLockRead lock (bli, entry.body_id);
	if (!lock.Succeeded ())
		return;

	const JPH::Body &body = lock.GetBody ();
	const float      upm = UnitsPerMeter ();

	qr_physics_debug_collider_t desc {};
	desc.category = QR_PHYS_DEBUG_CAT_KINEMATIC_BRUSH;
	desc.shape_type = QR_PHYS_DEBUG_SHAPE_AABB;
	desc.flags = body.IsActive () ? 0u : static_cast<uint32_t> (QR_PHYS_DEBUG_FLAG_SLEEPING);
	desc.source_id = brush_key;
	DebugCollector_SetBoundsFromAABox (body.GetWorldSpaceBounds (), upm, desc);
	for (int a = 0; a < 3; a++)
	{
		desc.pos_qu[a] = 0.5f * (desc.bounds_min_qu[a] + desc.bounds_max_qu[a]);
		desc.half_extents_qu[a] = std::max (0.5f, 0.5f * (desc.bounds_max_qu[a] - desc.bounds_min_qu[a]));
	}
	desc.rot_quat[3] = 1.0f;
	DebugCollector_AddCollider (out, desc);
}

void CollectSingleTestBodyCollider (const JPH::BodyID &id, const JPH::BodyInterface &bi,
                                    const JPH::BodyLockInterface &bli, DebugColliderCollector &out)
{
	if (id.IsInvalid () || !bi.IsAdded (id))
		return;
	JPH::BodyLockRead lock (bli, id);
	if (!lock.Succeeded ())
		return;

	const JPH::Body &body = lock.GetBody ();
	const float      upm = UnitsPerMeter ();
	const JPH::RVec3 p = body.GetPosition ();
	const JPH::Quat  q = body.GetRotation ();

	qr_physics_debug_collider_t desc {};
	desc.category = QR_PHYS_DEBUG_CAT_GENERIC_BODY;
	desc.flags = body.IsActive () ? 0u : static_cast<uint32_t> (QR_PHYS_DEBUG_FLAG_SLEEPING);
	desc.source_id = id.GetIndexAndSequenceNumber ();
	DebugCollector_SetBoundsFromAABox (body.GetWorldSpaceBounds (), upm, desc);
	desc.pos_qu[0] = static_cast<float> (p.GetX ()) * upm;
	desc.pos_qu[1] = static_cast<float> (p.GetY ()) * upm;
	desc.pos_qu[2] = static_cast<float> (p.GetZ ()) * upm;
	desc.rot_quat[0] = q.GetX ();
	desc.rot_quat[1] = q.GetY ();
	desc.rot_quat[2] = q.GetZ ();
	desc.rot_quat[3] = q.GetW ();

	const JPH::Shape *shape = body.GetShape ();
	if (shape && shape->GetSubType () == JPH::EShapeSubType::Box)
	{
		const JPH::Vec3 he = static_cast<const JPH::BoxShape *> (shape)->GetHalfExtent ();
		desc.shape_type = QR_PHYS_DEBUG_SHAPE_BOX;
		desc.half_extents_qu[0] = he.GetX () * upm;
		desc.half_extents_qu[1] = he.GetY () * upm;
		desc.half_extents_qu[2] = he.GetZ () * upm;
	}
	else
	{
		desc.shape_type = QR_PHYS_DEBUG_SHAPE_AABB;
		for (int a = 0; a < 3; a++)
			desc.half_extents_qu[a] = 0.5f * (desc.bounds_max_qu[a] - desc.bounds_min_qu[a]);
	}
	DebugCollector_AddCollider (out, desc);
}

void WorldInternal_CollectDebugColliders (uint32_t mask, DebugColliderCollector &out)
{
	if (!g_world.initialized || !g_world.physics_system)
		return;
	const JPH::BodyInterface     &bi = g_world.physics_system->GetBodyInterface ();
	const JPH::BodyLockInterface &bli = g_world.physics_system->GetBodyLockInterface ();
	if ((mask & QR_PHYS_DEBUG_KINEMATIC_BRUSHES) != 0u)
	{
		for (const auto &kv : g_brushes)
			CollectSingleKinematicBrushCollider (kv.first, kv.second, bi, bli, out);
	}
	if ((mask & QR_PHYS_DEBUG_GENERIC_BODIES) != 0u)
	{
		for (const JPH::BodyID id : g_test_bodies)
			CollectSingleTestBodyCollider (id, bi, bli, out);
	}
}

} // namespace qr_phys

extern "C" {

void QR_PhysicsCore_InitEx (const qr_physics_config_t *config)
{
	using namespace qr_phys;
	g_world.config = config ? *config : qr_physics_config_t {};
	const float mpu = (g_world.config.meters_per_unit > 1e-6f) ? g_world.config.meters_per_unit
	                                                           : QR_PHYSICS_DEFAULT_METERS_PER_UNIT;
	g_world.meters_per_unit = mpu;
	g_world.units_per_meter = 1.0f / mpu;
	if (g_world.initialized)
		return;

	JPH::RegisterDefaultAllocator ();
	if (!JPH::Factory::sInstance)
	{
		JPH::Factory::sInstance = new JPH::Factory ();
		JPH::RegisterTypes ();
	}

	const unsigned int hw = std::thread::hardware_concurrency ();
	const unsigned int worker_threads = std::clamp (hw > 2u ? hw - 2u : 1u, 1u, 8u);

	g_world.temp_allocator = std::make_unique<JPH::TempAllocatorImpl> (24u * 1024u * 1024u);
	if (g_world.config.submit_job != nullptr)
	{
		g_world.job_system = std::make_unique<QrExternalJobSystem> (
			JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, g_world.config.submit_job,
			g_world.config.get_max_concurrency, g_world.config.job_user_data);
	}
	else
	{
		g_world.job_system = std::make_unique<JPH::JobSystemThreadPool> (
			JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, static_cast<int> (worker_threads));
	}
	g_world.physics_system = std::make_unique<JPH::PhysicsSystem> ();

	g_world.physics_system->Init (8192, 0, 16384, 16384,
	                              g_broadphase_layers, g_obj_vs_bp_filter, g_obj_pair_filter);
	g_world.physics_system->SetContactListener (&g_contact_listener);
	g_world.physics_system->SetGravity (JPH::Vec3 (0.0f, 0.0f, -20.0f));

	JPH::PhysicsSettings settings = g_world.physics_system->GetPhysicsSettings ();
	settings.mNumVelocitySteps = 10;
	settings.mNumPositionSteps = 4;
	settings.mAllowSleeping = true;
	settings.mPointVelocitySleepThreshold = 0.03f;
	settings.mTimeBeforeSleep = 0.5f;
	g_world.physics_system->SetPhysicsSettings (settings);

	g_world.time_accum = 0.0;
	g_world.initialized = true;
}

void QR_PhysicsCore_Init (void)
{
	if (qr_phys::g_world.initialized)
		return;
	QR_PhysicsCore_InitEx (nullptr);
}

void QR_PhysicsCore_Shutdown (void)
{
	using namespace qr_phys;
	if (!g_world.initialized)
		return;

	RagdollInternal_ClearAll ();
	ChunksInternal_ClearAll ();
	RigidBodiesInternal_ClearAll ();
	DestroyAllTestBodies ();
	DestroyAllKinematicBrushes ();
	DestroyWorldBody ();

	if (g_world.physics_system)
		g_world.physics_system->SetContactListener (nullptr);
	g_world.physics_system.reset ();
	g_world.job_system.reset ();
	g_world.temp_allocator.reset ();

	if (JPH::Factory::sInstance)
	{
		JPH::UnregisterTypes ();
		delete JPH::Factory::sInstance;
		JPH::Factory::sInstance = nullptr;
	}
	g_world.initialized = false;
	g_world.config = {};
	g_world.meters_per_unit = QR_PHYSICS_DEFAULT_METERS_PER_UNIT;
	g_world.units_per_meter = 1.0f / QR_PHYSICS_DEFAULT_METERS_PER_UNIT;
}

void QR_PhysicsCore_ClearDynamic (void)
{
	using namespace qr_phys;
	if (!g_world.initialized)
		return;

	RagdollInternal_ClearAll ();
	ChunksInternal_ClearAll ();
	RigidBodiesInternal_ClearAll ();
	DestroyAllTestBodies ();
	DestroyAllKinematicBrushes ();
	g_world.time_accum = 0.0;
}

void QR_PhysicsCore_ClearRagdollsOnly (void)
{
	using namespace qr_phys;
	if (!g_world.initialized)
		return;

	RagdollInternal_ClearAll ();
}

void QR_PhysicsCore_SetWorldMesh (const qr_mesh_desc_t *world_mesh)
{
	using namespace qr_phys;
	if (!g_world.initialized)
		QR_PhysicsCore_Init ();

	RagdollInternal_ClearAll ();
	ChunksInternal_ClearAll ();
	RigidBodiesInternal_ClearAll ();
	DestroyAllTestBodies ();
	DestroyAllKinematicBrushes ();
	DestroyWorldBody ();
	g_world.time_accum = 0.0;

	if (!world_mesh)
		return;

	JPH::RefConst<JPH::Shape> shape = BuildMeshShapeFromDesc (*world_mesh);
	if (!shape)
		return;

	JPH::BodyCreationSettings bcs (shape, JPH::RVec3::sZero (), JPH::Quat::sIdentity (),
	                               JPH::EMotionType::Static, Layers::NON_MOVING);
	bcs.mFriction = 0.68f;
	bcs.mRestitution = 0.08f;
	bcs.mUserData = static_cast<uint64_t> (static_cast<int64_t> (-1));
	g_world.world_body_id = g_world.physics_system->GetBodyInterface ().CreateAndAddBody (
		bcs, JPH::EActivation::DontActivate);
	g_world.physics_system->OptimizeBroadPhase ();
}

void QR_PhysicsCore_SyncKinematicBrushes (const qr_kinematic_sync_t *brushes, uint32_t count, float dt)
{
	using namespace qr_phys;
	if (!g_world.initialized || !g_world.physics_system)
		return;

	g_brush_sync_gen++;
	for (uint32_t i = 0u; i < count; i++)
		SyncSingleBrush (brushes[i], dt, g_brush_sync_gen);

	JPH::BodyInterface &bi = g_world.physics_system->GetBodyInterface ();
	for (auto &kv : g_brushes)
	{
		if (kv.second.last_sync != g_brush_sync_gen && !kv.second.body_id.IsInvalid ())
		{
			if (bi.IsAdded (kv.second.body_id))
			{
				const JPH::AABox prev_box = kv.second.last_world_box;
				const bool       had_box = kv.second.has_world_box;
				bi.RemoveBody (kv.second.body_id);
				if (had_box)
					WakeBodiesAroundBox (prev_box, g_brush_sync_gen);
			}
			kv.second.placed = false;
		}
	}
}

int QR_PhysicsCore_HasKinematicBrush (uint64_t brush_key)
{
	using namespace qr_phys;
	const auto it = g_brushes.find (brush_key);
	return (it != g_brushes.end () && it->second.shape != nullptr) ? 1 : 0;
}

void QR_PhysicsCore_Step (float dt)
{
	using namespace qr_phys;
	if (!g_world.initialized || !g_world.physics_system || dt <= 0.0f)
		return;
	if (IsPhysicsWorldIdle ())
	{
		g_world.time_accum = 0.0;
		return;
	}

	const int planned_substeps = ConsumeSubstepPlan (static_cast<double> (dt));
	if (planned_substeps == 0)
		return;

	JPH::BodyInterface &bi = g_world.physics_system->GetBodyInterface ();
	RecordBrushStarts (bi);

	constexpr double kFixedStep = 1.0 / 60.0;
	for (int sub = 0; sub < planned_substeps; sub++)
	{
		const float alpha = static_cast<float> (sub + 1) / static_cast<float> (planned_substeps);
		RunPhysicsSubstep (bi, static_cast<float> (kFixedStep), alpha);
		g_world.time_accum -= kFixedStep;
	}
	RigidBodiesInternal_ClearPendingKinematicMove ();
}

void QR_PhysicsCore_StepFixed (float dt)
{
	using namespace qr_phys;
	if (!g_world.initialized || !g_world.physics_system || dt <= 0.0f)
		return;
	if (IsPhysicsWorldIdle ())
	{
		g_world.time_accum = 0.0;
		return;
	}

	const float         clamped_dt = std::clamp (dt, 1.0e-4f, 0.05f);
	const int           substeps = (clamped_dt > 0.025f) ? 2 : 1;
	const float         sub_dt = clamped_dt / static_cast<float> (substeps);
	JPH::BodyInterface &bi = g_world.physics_system->GetBodyInterface ();
	RecordBrushStarts (bi);

	for (int sub = 0; sub < substeps; sub++)
	{
		const float alpha = static_cast<float> (sub + 1) / static_cast<float> (substeps);
		RunPhysicsSubstep (bi, sub_dt, alpha);
	}
	g_world.time_accum = 0.0;
	RigidBodiesInternal_ClearPendingKinematicMove ();
}

void QR_PhysicsCore_WakeBodiesInBox (const float mins_qu[3], const float maxs_qu[3])
{
	using namespace qr_phys;
	if (!g_world.initialized || !g_world.physics_system || !mins_qu || !maxs_qu)
		return;
	const float mpu = MetersPerUnit ();
	JPH::AABox  box (JPH::Vec3 (mins_qu[0] * mpu, mins_qu[1] * mpu, mins_qu[2] * mpu),
	                 JPH::Vec3 (maxs_qu[0] * mpu, maxs_qu[1] * mpu, maxs_qu[2] * mpu));
	WakeBodiesAroundBox (box, 0u);
}

void QR_PhysicsCore_GetStats (qr_physics_stats_t *out_stats)
{
	using namespace qr_phys;
	if (!out_stats)
		return;

	std::memset (out_stats, 0, sizeof (*out_stats));
	out_stats->active_ragdolls = RagdollInternal_CountActive (&out_stats->awake_ragdolls, &out_stats->sleeping_ragdolls);
	out_stats->active_chunks = ChunksInternal_CountActive (&out_stats->sleeping_chunks);
	out_stats->dynamic_chunks = ChunksInternal_CountDynamic ();
	out_stats->active_rigid_bodies =
	    RigidBodiesInternal_CountActive (&out_stats->awake_rigid_bodies, &out_stats->sleeping_rigid_bodies);
	for (const auto &kv : g_brushes)
	{
		if (kv.second.placed)
			out_stats->kinematic_brushes++;
	}
}

uint32_t QR_PhysicsCore_CreateTestBoxBody (const float center_qu[3], const float half_extents_qu[3], float mass_kg)
{
	using namespace qr_phys;
	if (!g_world.initialized)
		QR_PhysicsCore_Init ();

	const JPH::Vec3 half_ext (std::max (0.02f, half_extents_qu[0] * MetersPerUnit ()),
	                          std::max (0.02f, half_extents_qu[1] * MetersPerUnit ()),
	                          std::max (0.02f, half_extents_qu[2] * MetersPerUnit ()));
	JPH::BoxShapeSettings shape_settings (half_ext);
	shape_settings.mConvexRadius = std::min ({0.015f, half_ext.GetX () * 0.25f, half_ext.GetY () * 0.25f, half_ext.GetZ () * 0.25f});
	JPH::Shape::ShapeResult shape_res = shape_settings.Create ();
	if (shape_res.HasError ())
		return JPH::BodyID::cInvalidBodyID;

	const JPH::RVec3 pos (center_qu[0] * MetersPerUnit (),
	                      center_qu[1] * MetersPerUnit (),
	                      center_qu[2] * MetersPerUnit ());
	JPH::BodyCreationSettings bcs (shape_res.Get (), pos, JPH::Quat::sIdentity (),
	                               JPH::EMotionType::Dynamic, Layers::RAGDOLL);
	bcs.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
	bcs.mMassPropertiesOverride.mMass = std::max (1.0f, mass_kg);
	bcs.mFriction = 0.65f;
	bcs.mRestitution = 0.05f;
	bcs.mAllowSleeping = true;

	JPH::BodyID id = g_world.physics_system->GetBodyInterface ().CreateAndAddBody (bcs, JPH::EActivation::Activate);
	if (!id.IsInvalid ())
		g_test_bodies.push_back (id);
	return id.GetIndexAndSequenceNumber ();
}

int QR_PhysicsCore_GetTestBodyState (uint32_t body_id, float out_pos_qu[3], int *out_is_active)
{
	using namespace qr_phys;
	JPH::BodyID id (body_id);
	if (!g_world.initialized || id.IsInvalid ())
		return 0;

	const JPH::BodyInterface &bi = g_world.physics_system->GetBodyInterface ();
	if (!bi.IsAdded (id))
		return 0;

	const JPH::RVec3 p = bi.GetPosition (id);
	if (out_pos_qu)
	{
		out_pos_qu[0] = static_cast<float> (p.GetX ()) * UnitsPerMeter ();
		out_pos_qu[1] = static_cast<float> (p.GetY ()) * UnitsPerMeter ();
		out_pos_qu[2] = static_cast<float> (p.GetZ ()) * UnitsPerMeter ();
	}
	if (out_is_active)
		*out_is_active = bi.IsActive (id) ? 1 : 0;
	return 1;
}

void QR_PhysicsCore_DestroyTestBody (uint32_t body_id)
{
	using namespace qr_phys;
	JPH::BodyID id (body_id);
	if (!g_world.initialized || id.IsInvalid ())
		return;

	JPH::BodyInterface &bi = g_world.physics_system->GetBodyInterface ();
	if (bi.IsAdded (id))
		bi.RemoveBody (id);
	bi.DestroyBody (id);
	g_test_bodies.erase (std::remove (g_test_bodies.begin (), g_test_bodies.end (), id), g_test_bodies.end ());
}

} // extern "C"
