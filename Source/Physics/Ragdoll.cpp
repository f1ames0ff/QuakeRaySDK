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

#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/GroupFilterTable.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Constraints/PointConstraint.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Physics/Ragdoll/Ragdoll.h>
#include <Jolt/Skeleton/Skeleton.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace qr_phys
{

namespace
{

struct RagdollSlot
{
	enum class WallPinState : uint8_t
	{
		None = 0,
		Armed = 1,
		Pinned = 2
	};

	JPH::RVec3                          pin_wall_pos_m = JPH::RVec3::sZero ();
	JPH::RVec3                          pin_anchor_m = JPH::RVec3::sZero ();
	JPH::Vec3                           pin_wall_normal = JPH::Vec3::sAxisX ();
	JPH::Vec3                           pin_dir = JPH::Vec3::sAxisX ();
	JPH::Vec3                           pin_local_com_m = JPH::Vec3::sZero ();
	const void                         *model_key = nullptr;
	const qr_rig_t                     *rig = nullptr;
	std::unique_ptr<JPH::Ragdoll>       ragdoll;
	uint64_t                            skin_eval_count = 0u;
	uint64_t                            spawn_seq = 0u;
	JPH::Ref<JPH::TwoBodyConstraint>    pin_constraint;
	uint64_t                            disabled_part_mask = 0ull;
	uint64_t                            severed_preset_cut_mask = 0ull;
	double                              age_sec = 0.0;
	double                              last_sever_age = -10.0;
	std::vector<QrVertex>               skinned_verts;
	std::vector<int>                    part_to_body;
	std::vector<std::vector<QrVertex>>  severed_surf_verts;
	std::vector<qr_chunk_surf_render_t> severed_surf_views;
	std::vector<QrVertex>               severed_cap_verts;
	std::vector<QrVertex>               tpl_verts;
	std::vector<qr_cut_surf_in_t>       surf_slices;
	std::vector<std::vector<uint32_t>>  surf_indices_owned;
	std::vector<float>                  ref_positions_xyz;
	std::vector<qr_vert_skin_t>         sanitized_vert_skins;
	std::vector<float>                  world_mats_scratch;
	std::vector<float>                  skin_mats_scratch;
	qr_chunk_surf_render_t              severed_cap_view {};
	qr_cut_piece_t                      severed_body {};
	qr_dismember_preset_t               preset_copy {};
	int                                 entnum = -1;
	int                                 cluster = 0;
	int                                 in_liquid = 0;
	int                                 crush_ticks = 0;
	uint32_t                            pin_part_idx = 0u;
	float                               pin_part_radius_m = 0.08f;
	float                               pin_flight_sec = 0.0f;
	uint32_t                            sever_gen = 0u;
	float                               post_death_damage = 0.0f;
	int                                 skinnum = 0;
	float                               total_mass_kg = 75.0f;
	float                               pelvis_world_qu[3] {};
	float                               meat_uv_box[4] {0.14f, 0.25f, 0.36f, 0.75f};
	QrTransform                         render_transform {};
	bool                                active = false;
	bool                                sleeping = false;
	bool                                skinned_at_rest = false;
	bool                                is_severed = false;
	bool                                limb_severed = false;
	bool                                weapons_extracted = false;
	bool                                is_large = false;
	bool                                allow_post_death_dismember = true;
	WallPinState                        wall_pin_state = WallPinState::None;
	bool                                has_preset = false;
};

constexpr int                                   kDirectEntMapLimit = 4096;

std::array<RagdollSlot, QR_MAX_ACTIVE_RAGDOLLS> g_slots;
std::array<int8_t, kDirectEntMapLimit>          g_ent_to_slot = [] {
	std::array<int8_t, kDirectEntMapLimit> a {};
	a.fill (-1);
	return a;
} ();
std::unordered_map<int, int>                    g_ent_to_slot_overflow;
bool                                            g_dismember_enabled = true;
uint64_t                                        g_next_spawn_seq = 1u;
JPH::CollisionGroup::GroupID                    g_next_group_id = 1u;
constexpr size_t                                   kMaxSubstepContacts = 4096u;
std::array<RagdollEnvContact, kMaxSubstepContacts> g_substep_contacts_ring;
std::atomic<uint32_t>                              g_substep_contact_count {0u};
std::array<std::vector<const RagdollEnvContact *>, QR_MAX_ACTIVE_RAGDOLLS> g_slot_contacts_scratch;
std::vector<qr_ragdoll_crush_t>                 g_crushed_queue;
std::vector<qr_wall_pin_event_t>                g_wall_pin_events;

int FindSlotIdxByEnt (int entnum)
{
	if (entnum >= 0 && entnum < kDirectEntMapLimit)
		return static_cast<int> (g_ent_to_slot[static_cast<size_t> (entnum)]);
	const auto it = g_ent_to_slot_overflow.find (entnum);
	return (it != g_ent_to_slot_overflow.end ()) ? it->second : -1;
}

void RegisterSlotEnt (const RagdollSlot &slot, int entnum)
{
	const int slot_idx = static_cast<int> (&slot - g_slots.data ());
	if (slot_idx < 0 || slot_idx >= QR_MAX_ACTIVE_RAGDOLLS)
		return;
	if (entnum >= 0 && entnum < kDirectEntMapLimit)
		g_ent_to_slot[static_cast<size_t> (entnum)] = static_cast<int8_t> (slot_idx);
	else
		g_ent_to_slot_overflow[entnum] = slot_idx;
}

void UnregisterSlotEnt (const RagdollSlot &slot)
{
	if (!slot.active)
		return;
	const int slot_idx = static_cast<int> (&slot - g_slots.data ());
	if (slot.entnum >= 0 && slot.entnum < kDirectEntMapLimit)
	{
		if (g_ent_to_slot[static_cast<size_t> (slot.entnum)] == static_cast<int8_t> (slot_idx))
			g_ent_to_slot[static_cast<size_t> (slot.entnum)] = -1;
	}
	else
	{
		const auto it = g_ent_to_slot_overflow.find (slot.entnum);
		if (it != g_ent_to_slot_overflow.end () && it->second == slot_idx)
			g_ent_to_slot_overflow.erase (it);
	}
}

void DestroyCachedRagdollSettings (void *ptr)
{
	delete static_cast<JPH::Ref<JPH::RagdollSettings> *> (ptr);
}

JPH::Quat QuatFromArray (const float q[4])
{
	JPH::Quat out (q[0], q[1], q[2], q[3]);
	const float len_sq = out.LengthSq ();
	return (len_sq > 1e-8f) ? out.Normalized () : JPH::Quat::sIdentity ();
}

JPH::Quat NlerpShortest (const float q1_in[4], const float q2_in[4], float t)
{
	JPH::Quat q1 = QuatFromArray (q1_in);
	JPH::Quat q2 = QuatFromArray (q2_in);
	if (q1.Dot (q2) < 0.0f)
		q2 = -q2;
	return JPH::Quat (q1.GetXYZW () * (1.0f - t) + q2.GetXYZW () * t).Normalized ();
}

void BuildOrthonormalFrame (const float t_in[3], const float p_in[3], const float t_fallback[3],
                             const float p_fallback[3], JPH::Vec3 &out_t, JPH::Vec3 &out_p)
{
	out_t = JPH::Vec3 (t_in[0], t_in[1], t_in[2]);
	if (out_t.LengthSq () <= 1e-6f)
		out_t = JPH::Vec3 (t_fallback[0], t_fallback[1], t_fallback[2]);
	out_t = (out_t.LengthSq () > 1e-6f) ? out_t.Normalized () : JPH::Vec3::sAxisZ ();

	out_p = JPH::Vec3 (p_in[0], p_in[1], p_in[2]);
	if (out_p.LengthSq () <= 1e-6f)
		out_p = JPH::Vec3 (p_fallback[0], p_fallback[1], p_fallback[2]);
	out_p -= out_t * out_t.Dot (out_p);
	out_p = (out_p.LengthSq () > 1e-6f) ? out_p.Normalized () : out_t.GetNormalizedPerpendicular ();
}

void BuildSwingTwistForPart (const qr_phys_part_t &src, float mass_scale, JPH::RagdollSettings::Part &dst)
{
	JPH::Vec3 parent_twist, parent_plane, child_twist, child_plane;
	BuildOrthonormalFrame (src.parent_twist_axis_model, src.parent_plane_axis_model,
	                       src.twist_axis_model, src.plane_axis_model, parent_twist, parent_plane);
	BuildOrthonormalFrame (src.twist_axis_model, src.plane_axis_model,
	                       src.twist_axis_model, src.plane_axis_model, child_twist, child_plane);

	auto *st = new JPH::SwingTwistConstraintSettings ();
	st->mSpace = JPH::EConstraintSpace::WorldSpace;
	const JPH::RVec3 pivot (src.pivot_model[0] * MetersPerUnit (),
	                        src.pivot_model[1] * MetersPerUnit (),
	                        src.pivot_model[2] * MetersPerUnit ());
	st->mPosition1 = pivot;
	st->mPosition2 = pivot;
	st->mTwistAxis1 = parent_twist;
	st->mTwistAxis2 = child_twist;
	st->mPlaneAxis1 = parent_plane;
	st->mPlaneAxis2 = child_plane;
	st->mNormalHalfConeAngle = std::clamp (src.normal_half_cone_rad * Tuning::kJointAngleScale, 0.05f, 1.0f);
	st->mPlaneHalfConeAngle = std::clamp (src.plane_half_cone_rad * Tuning::kJointAngleScale, 0.05f, 1.0f);
	st->mTwistMinAngle = std::clamp (src.twist_min_rad * Tuning::kJointAngleScale, -0.5f, 0.0f);
	st->mTwistMaxAngle = std::clamp (src.twist_max_rad * Tuning::kJointAngleScale, 0.0f, 0.5f);
	st->mMaxFrictionTorque =
	    std::max (1.5f * Tuning::kJointFrictionScale, src.max_friction_torque * mass_scale * Tuning::kJointFrictionScale);
	dst.mToParent = st;
}

JPH::RefConst<JPH::Shape> BuildPartShape (const qr_phys_part_t &src)
{
	const float half_h = src.half_height * MetersPerUnit ();
	const float radius = std::max (0.025f, src.radius * MetersPerUnit ());

	JPH::Ref<JPH::ShapeSettings> inner;
	if (half_h >= 0.005f)
		inner = new JPH::CapsuleShapeSettings (half_h, radius);
	else
		inner = new JPH::SphereShapeSettings (std::max (radius, 0.03f));

	const JPH::Vec3 offset (src.shape_offset[0] * MetersPerUnit (),
	                        src.shape_offset[1] * MetersPerUnit (),
	                        src.shape_offset[2] * MetersPerUnit ());
	const JPH::Quat rot = QuatFromArray (src.shape_quat);
	JPH::RotatedTranslatedShapeSettings rt_settings (offset, rot, inner);
	JPH::Shape::ShapeResult             res = rt_settings.Create ();
	if (res.HasError ())
		return nullptr;
	return res.Get ();
}

JPH::Ref<JPH::RagdollSettings> BuildFilteredRagdollSettings (const qr_rig_t *rig, float total_mass_kg,
                                                            uint64_t disabled_mask, std::vector<int> &out_part_to_body)
{
	out_part_to_body.assign (rig->num_parts, -1);
	std::vector<uint32_t> kept;
	for (uint32_t p = 0u; p < rig->num_parts; p++)
	{
		if (p == 0u || (disabled_mask & (1ull << p)) == 0ull)
		{
			out_part_to_body[p] = static_cast<int> (kept.size ());
			kept.push_back (p);
		}
	}

	auto *skel = new JPH::Skeleton ();
	for (uint32_t p : kept)
	{
		const qr_bone_t &bone = rig->bones[rig->parts[p].bone_index];
		int              par_part = rig->parts[p].parent_part;
		while (par_part >= 0 && out_part_to_body[par_part] < 0)
			par_part = rig->parts[par_part].parent_part;
		skel->AddJoint (bone.name, (par_part >= 0) ? out_part_to_body[par_part] : -1);
	}
	skel->CalculateParentJointIndices ();

	JPH::Ref<JPH::RagdollSettings> settings = new JPH::RagdollSettings ();
	settings->mSkeleton = skel;
	settings->mParts.resize (kept.size ());

	std::vector<JPH::Mat44> bind_mats (kept.size ());
	const float             mass_total = std::clamp (total_mass_kg, 15.0f, 500.0f);

	for (size_t i = 0u; i < kept.size (); i++)
	{
		const qr_phys_part_t       &src = rig->parts[kept[i]];
		const qr_bone_t            &bone = rig->bones[src.bone_index];
		JPH::RagdollSettings::Part &dst = settings->mParts[i];
		JPH::RefConst<JPH::Shape>   shape = BuildPartShape (src);
		if (!shape)
			return nullptr;

		dst.SetShape (shape);
		const JPH::RVec3 pos (bone.bind_pos[0] * MetersPerUnit (),
		                      bone.bind_pos[1] * MetersPerUnit (),
		                      bone.bind_pos[2] * MetersPerUnit ());
		const JPH::Quat  rot = QuatFromArray (bone.bind_quat);
		dst.mPosition = pos;
		dst.mRotation = rot;
		dst.mObjectLayer = Layers::RAGDOLL;
		dst.mMotionType = JPH::EMotionType::Dynamic;
		dst.mLinearDamping = Tuning::kRagdollLinearDamping;
		dst.mAngularDamping = Tuning::kRagdollAngularDamping;
		dst.mFriction = 0.65f;
		dst.mRestitution = 0.08f;
		dst.mAllowSleeping = true;
		dst.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
		dst.mMassPropertiesOverride.mMass = std::max (1.2f, mass_total * src.mass_fraction);
		bind_mats[i] = JPH::Mat44::sRotationTranslation (rot, JPH::Vec3 (pos));

		if (src.parent_part >= 0 && out_part_to_body[src.parent_part] >= 0)
			BuildSwingTwistForPart (src, mass_total / 75.0f, dst);
	}

	settings->Stabilize ();
	settings->DisableParentChildCollisions (bind_mats.data (), 0.015f);
	return settings;
}

JPH::RagdollSettings *GetOrBuildSettings (qr_rig_t *rig, float total_mass_kg, std::vector<int> &out_part_to_body)
{
	if (rig->physics_cache)
	{
		out_part_to_body.resize (rig->num_parts);
		for (uint32_t p = 0u; p < rig->num_parts; p++)
			out_part_to_body[p] = static_cast<int> (p);
		return static_cast<JPH::Ref<JPH::RagdollSettings> *> (rig->physics_cache)->GetPtr ();
	}

	JPH::Ref<JPH::RagdollSettings> built = BuildFilteredRagdollSettings (rig, total_mass_kg, 0ull, out_part_to_body);
	if (!built)
		return nullptr;

	auto *holder = new JPH::Ref<JPH::RagdollSettings> (std::move (built));
	rig->physics_cache = holder;
	rig->free_physics_cache = DestroyCachedRagdollSettings;
	return holder->GetPtr ();
}

void RemoveSlotWallPinConstraint (RagdollSlot &slot)
{
	if (!slot.pin_constraint)
		return;

	PhysicsWorldState &w = GetWorldState ();
	if (w.initialized && w.physics_system)
		w.physics_system->RemoveConstraint (slot.pin_constraint.GetPtr ());
	slot.pin_constraint = nullptr;
}

void RetireSlot (RagdollSlot &slot)
{
	RemoveSlotWallPinConstraint (slot);
	if (slot.ragdoll)
	{
		slot.ragdoll->RemoveFromPhysicsSystem (true);
		slot.ragdoll.reset ();
	}
	QR_MeshCut_FreePiece (&slot.severed_body);
	slot.severed_surf_verts.clear ();
	slot.severed_surf_views.clear ();
	slot.severed_cap_verts.clear ();
	slot.severed_cap_view = {};
	slot.tpl_verts.clear ();
	slot.surf_slices.clear ();
	slot.surf_indices_owned.clear ();
	slot.part_to_body.clear ();
	slot.skinned_verts.clear ();
	UnregisterSlotEnt (slot);
	slot.active = false;
	slot.is_severed = false;
	slot.limb_severed = false;
	slot.weapons_extracted = false;
	slot.is_large = false;
	slot.allow_post_death_dismember = true;
	slot.wall_pin_state = RagdollSlot::WallPinState::None;
	slot.pin_part_idx = 0u;
	slot.pin_wall_pos_m = JPH::RVec3::sZero ();
	slot.pin_anchor_m = JPH::RVec3::sZero ();
	slot.pin_wall_normal = JPH::Vec3::sAxisX ();
	slot.pin_dir = JPH::Vec3::sAxisX ();
	slot.pin_local_com_m = JPH::Vec3::sZero ();
	slot.pin_part_radius_m = 0.08f;
	slot.pin_flight_sec = 0.0f;
	slot.disabled_part_mask = 0ull;
	slot.severed_preset_cut_mask = 0ull;
	slot.age_sec = 0.0;
	slot.last_sever_age = -10.0;
	slot.sever_gen = 0u;
	slot.post_death_damage = 0.0f;
	slot.entnum = -1;
	slot.model_key = nullptr;
	slot.rig = nullptr;
	slot.crush_ticks = 0;
	slot.has_preset = false;
	slot.ref_positions_xyz.clear ();
	slot.sanitized_vert_skins.clear ();
	slot.world_mats_scratch.clear ();
	slot.skin_mats_scratch.clear ();
}

RagdollSlot *FindSlotByEnt (int entnum)
{
	const int slot_idx = FindSlotIdxByEnt (entnum);
	if (slot_idx < 0 || slot_idx >= QR_MAX_ACTIVE_RAGDOLLS)
		return nullptr;
	RagdollSlot &slot = g_slots[static_cast<size_t> (slot_idx)];
	return (slot.active && slot.entnum == entnum) ? &slot : nullptr;
}

RagdollSlot *PickVictimSlotToRetire ()
{
	RagdollSlot *best = nullptr;
	for (auto &slot : g_slots)
	{
		if (!slot.active)
			continue;
		if (!best)
		{
			best = &slot;
			continue;
		}
		const bool s_pin = (slot.wall_pin_state != RagdollSlot::WallPinState::None);
		const bool b_pin = (best->wall_pin_state != RagdollSlot::WallPinState::None);
		if (s_pin != b_pin)
		{
			if (!s_pin)
				best = &slot;
			continue;
		}
		if (slot.sleeping != best->sleeping)
		{
			if (slot.sleeping)
				best = &slot;
			continue;
		}
		if (slot.spawn_seq < best->spawn_seq)
			best = &slot;
	}
	return best;
}

RagdollSlot *AllocateRagdollSlot (int entnum)
{
	if (RagdollSlot *existing = FindSlotByEnt (entnum))
	{
		RetireSlot (*existing);
		return existing;
	}

	for (auto &slot : g_slots)
	{
		if (!slot.active)
			return &slot;
	}

	RagdollSlot *victim = PickVictimSlotToRetire ();
	if (!victim)
		victim = &g_slots[0];
	RetireSlot (*victim);
	return victim;
}

void EvalInterpolatedBoneWorld (const qr_rig_t &rig, int b, int p1, int p2, float blend,
                                const float ent_mat12[12], JPH::RVec3 &out_pos_m, JPH::Quat &out_rot)
{
	const uint32_t c1 = static_cast<uint32_t> (std::clamp (p1, 0, static_cast<int> (rig.num_poses) - 1));
	const uint32_t c2 = static_cast<uint32_t> (std::clamp (p2, 0, static_cast<int> (rig.num_poses) - 1));
	const qr_pose_bone_t &pb1 = rig.anim_poses[c1 * rig.num_bones + static_cast<uint32_t> (b)];
	const qr_pose_bone_t &pb2 = rig.anim_poses[c2 * rig.num_bones + static_cast<uint32_t> (b)];

	const float     t = std::clamp (blend, 0.0f, 1.0f);
	const float     mpos[3] = {
		pb1.pos[0] + (pb2.pos[0] - pb1.pos[0]) * t,
		pb1.pos[1] + (pb2.pos[1] - pb1.pos[1]) * t,
		pb1.pos[2] + (pb2.pos[2] - pb1.pos[2]) * t,
	};
	const JPH::Quat mrot = NlerpShortest (pb1.quat, pb2.quat, t);
	float           mmat[12], mq[4] = {mrot.GetX (), mrot.GetY (), mrot.GetZ (), mrot.GetW ()};
	float           wmat[12], wpos[3], wq[4];

	QR_Rig_Mat34FromPosQuat (mpos, mq, mmat);
	QR_Rig_Mat34Mul (ent_mat12, mmat, wmat);
	QR_Rig_PosQuatFromMat34 (wmat, wpos, wq);

	out_pos_m = JPH::RVec3 (wpos[0] * MetersPerUnit (),
	                        wpos[1] * MetersPerUnit (),
	                        wpos[2] * MetersPerUnit ());
	out_rot = QuatFromArray (wq);
}

void ComputeSpawnBaseVelQu (const qr_ragdoll_spawn_desc_t &desc, float out_vel_qu[3])
{
	const float dt = std::clamp (desc.entity_dt > 1e-4f ? desc.entity_dt : 0.05f, 0.016f, 0.1f);
	for (int a = 0; a < 3; a++)
	{
		const size_t idx = static_cast<size_t> (a) * 4u + 3u;
		out_vel_qu[a] = ((desc.curr_entity_mat12[idx] - desc.prev_entity_mat12[idx]) / dt) * 0.45f;
	}
	const float l2 = out_vel_qu[0] * out_vel_qu[0] + out_vel_qu[1] * out_vel_qu[1] + out_vel_qu[2] * out_vel_qu[2];
	const float max_qu = 2.5f * UnitsPerMeter ();
	if (l2 > max_qu * max_qu)
	{
		const float sc = max_qu / std::sqrt (l2);
		for (int a = 0; a < 3; a++)
			out_vel_qu[a] *= sc;
	}
}

float WeaponImpulseScale (int weapon_class)
{
	return EvalWeaponImpulseScale (weapon_class);
}

void ApplyExplosionSpawnImpulse (JPH::BodyInterface &bi, const RagdollSlot &slot, const qr_ragdoll_spawn_desc_t &desc,
                                 const std::vector<JPH::Mat44> &body_mats, float total_mass_kg, float mass_scale,
                                 const JPH::RVec3 &hit_m)
{
	const qr_rig_t &rig = *desc.rig;
	JPH::Ragdoll   *ragdoll = slot.ragdoll.get ();
	const float     dv =
	    std::clamp (1.6f + 0.044f * desc.impulse.damage, 2.2f, 7.2f) * mass_scale * desc.impulse_scale;
	const float total_j = total_mass_kg * dv * Tuning::kExplosionImpulseScale;
	for (uint32_t p = 0u; p < rig.num_parts; p++)
	{
		const int bi_idx = slot.part_to_body[p];
		if (bi_idx < 0)
			continue;
		const JPH::Vec3 body_p = body_mats[static_cast<size_t> (bi_idx)].GetTranslation ();
		JPH::Vec3       dir = body_p - JPH::Vec3 (hit_m);
		const float     dist = dir.Length ();
		dir = (dist > 1e-4f) ? (dir / dist) : JPH::Vec3::sAxisZ ();
		dir.SetZ (dir.GetZ () + 0.25f);
		dir = dir.Normalized ();
		const float falloff = 1.0f / (1.0f + 0.55f * dist);
		bi.AddImpulse (ragdoll->GetBodyID (bi_idx), dir * (total_j * falloff * rig.parts[p].mass_fraction));
	}
}

uint32_t FindClosestPartToHit (const qr_rig_t &rig, const RagdollSlot &slot, const std::vector<JPH::Mat44> &body_mats,
                               const JPH::RVec3 &hit_m)
{
	uint32_t best_p = 0u;
	float    best_d2 = 1e30f;
	for (uint32_t p = 0u; p < rig.num_parts; p++)
	{
		const int bi_idx = slot.part_to_body[p];
		if (bi_idx < 0)
			continue;
		const float d2 = (body_mats[static_cast<size_t> (bi_idx)].GetTranslation () - JPH::Vec3 (hit_m)).LengthSq ();
		if (d2 < best_d2)
		{
			best_d2 = d2;
			best_p = p;
		}
	}
	return best_p;
}

JPH::Vec3 ComputeSlotWeightedCom (const qr_rig_t &rig, const RagdollSlot &slot,
                                  const std::vector<JPH::Mat44> &body_mats, float &out_com_w)
{
	JPH::Vec3 com_m = JPH::Vec3::sZero ();
	out_com_w = 0.0f;
	for (uint32_t p = 0u; p < rig.num_parts; p++)
	{
		const int bi_idx = slot.part_to_body[p];
		if (bi_idx < 0)
			continue;
		const float w = rig.parts[p].mass_fraction;
		com_m += body_mats[static_cast<size_t> (bi_idx)].GetTranslation () * w;
		out_com_w += w;
	}
	if (out_com_w > 1e-5f)
		com_m /= out_com_w;
	return com_m;
}

void ApplyDirectHitSpawnImpulse (JPH::BodyInterface &bi, const RagdollSlot &slot, const qr_ragdoll_spawn_desc_t &desc,
                                 const std::vector<JPH::Mat44> &body_mats, float total_mass_kg, float mass_scale,
                                 const JPH::RVec3 &hit_m)
{
	const qr_rig_t &rig = *desc.rig;
	JPH::Ragdoll   *ragdoll = slot.ragdoll.get ();
	const uint32_t  best_p = FindClosestPartToHit (rig, slot, body_mats, hit_m);

	const float dv = std::clamp (0.75f + 0.072f * desc.impulse.damage, 0.90f, 7.20f) * mass_scale *
	                 desc.impulse_scale * WeaponImpulseScale (desc.impulse.weapon_class);
	const float total_j = total_mass_kg * dv;
	JPH::Vec3   dir (desc.impulse.hit_dir[0], desc.impulse.hit_dir[1], desc.impulse.hit_dir[2]);
	dir = (dir.LengthSq () > 1e-6f) ? dir.Normalized () : JPH::Vec3::sAxisX ();
	const float z_lift = std::clamp (0.12f + 0.0022f * desc.impulse.damage, 0.12f, 0.28f);
	dir.SetZ (dir.GetZ () + z_lift);
	dir = dir.Normalized ();

	const float part_mass = std::max (1.2f, total_mass_kg * rig.parts[best_p].mass_fraction);
	const float local_j = std::min (0.45f * total_j, part_mass * 5.5f);
	bi.AddImpulse (ragdoll->GetBodyID (slot.part_to_body[best_p]), dir * local_j, hit_m);
	const float body_j = std::max (0.0f, total_j - local_j);

	float           com_w = 0.0f;
	const JPH::Vec3 com_m = ComputeSlotWeightedCom (rig, slot, body_mats, com_w);
	const JPH::Vec3 lever = JPH::Vec3 (hit_m) - com_m;
	JPH::Vec3       spin_j = lever.Cross (dir * (Tuning::kHitAngularImpulseScale * 0.35f * total_j));
	const float     max_spin_j = std::max (4.0f, total_mass_kg * 0.45f * Tuning::kHitAngularImpulseScale);
	if (spin_j.LengthSq () > max_spin_j * max_spin_j)
		spin_j = spin_j.Normalized () * max_spin_j;

	const float inv_com_w = (com_w > 1e-5f) ? (1.0f / com_w) : 1.0f;
	for (uint32_t p = 0u; p < rig.num_parts; p++)
	{
		const int bi_idx = slot.part_to_body[p];
		if (bi_idx < 0)
			continue;
		const JPH::BodyID bid = ragdoll->GetBodyID (bi_idx);
		bi.AddImpulse (bid, dir * (body_j * rig.parts[p].mass_fraction * inv_com_w));
		if (p == 0u || rig.bones[rig.parts[p].bone_index].semantic_tag == QR_BONE_SPINE)
			bi.AddAngularImpulse (bid, spin_j * 0.5f);
	}

	const int  best_bi = slot.part_to_body[best_p];
	const bool best_is_anchor =
	    (best_p == 0u || rig.bones[rig.parts[best_p].bone_index].semantic_tag == QR_BONE_SPINE);
	if (best_bi >= 0 && !best_is_anchor)
		bi.AddAngularImpulse (ragdoll->GetBodyID (best_bi), spin_j * 0.5f);
}

void ApplySpawnImpulse (JPH::BodyInterface &bi, const RagdollSlot &slot, const qr_ragdoll_spawn_desc_t &desc,
                        const std::vector<JPH::Mat44> &body_mats, float total_mass_kg)
{
	if (!desc.impulse.has_impulse || desc.impulse_scale <= 0.0f)
		return;

	const JPH::RVec3 hit_m (desc.impulse.hit_pos_qu[0] * MetersPerUnit (),
	                        desc.impulse.hit_pos_qu[1] * MetersPerUnit (),
	                        desc.impulse.hit_pos_qu[2] * MetersPerUnit ());
	const float      mass_scale = std::clamp (75.0f / std::max (total_mass_kg, 35.0f), 0.55f, 1.35f);

	if (desc.impulse.is_explosion && !desc.impulse.is_direct_hit)
		ApplyExplosionSpawnImpulse (bi, slot, desc, body_mats, total_mass_kg, mass_scale, hit_m);
	else
		ApplyDirectHitSpawnImpulse (bi, slot, desc, body_mats, total_mass_kg, mass_scale, hit_m);
}

class StaticWallLayerFilter final : public JPH::ObjectLayerFilter
{
public:
	bool ShouldCollide (JPH::ObjectLayer inLayer) const override
	{
		return inLayer == Layers::NON_MOVING;
	}
};

class RagdollOnlyLayerFilter final : public JPH::ObjectLayerFilter
{
public:
	bool ShouldCollide (JPH::ObjectLayer inLayer) const override
	{
		return inLayer == Layers::RAGDOLL;
	}
};

class OnlyEntBodyFilter final : public JPH::BodyFilter
{
public:
	explicit OnlyEntBodyFilter (int entnum) : m_entnum (entnum) {}

	bool ShouldCollideLocked (const JPH::Body &inBody) const override
	{
		return m_entnum > 0 && static_cast<int> (inBody.GetUserData ()) == m_entnum;
	}

private:
	int m_entnum = -1;
};

int FindSlotBodyPartIdx (const RagdollSlot &slot, const JPH::BodyID &bid)
{
	if (!slot.ragdoll || !slot.rig || bid.IsInvalid ())
		return -1;
	for (uint32_t p = 0u; p < slot.rig->num_parts && p < slot.part_to_body.size (); p++)
	{
		const int bi_idx = slot.part_to_body[p];
		if (bi_idx >= 0 && slot.ragdoll->GetBodyID (bi_idx) == bid)
			return static_cast<int> (p);
	}
	return -1;
}

bool ExtractPinFlightDir (const qr_ragdoll_spawn_desc_t &desc, JPH::Vec3 &out_dir)
{
	const JPH::Vec3 raw (desc.impulse.hit_dir[0], desc.impulse.hit_dir[1], desc.impulse.hit_dir[2]);
	const float     len2 = raw.LengthSq ();
	if (len2 <= 1e-6f)
		return false;
	out_dir = raw / std::sqrt (len2);
	return true;
}

bool IsWallPinEligibleSpawn (const qr_ragdoll_spawn_desc_t &desc, bool is_large)
{
	const uint32_t flags = EvalHitFlags (desc.impulse.weapon_class, desc.impulse.damage, desc.impulse.has_quad);
	return desc.allow_wall_pin != 0 && !is_large && desc.impulse.has_impulse != 0 &&
	       desc.impulse.is_direct_hit != 0 && desc.impulse.is_explosion == 0 &&
	       (flags & QR_PHYSICS_HIT_WALL_PIN) != 0u;
}

bool RaycastStaticWallForPin (const JPH::RVec3 &from_m, const JPH::Vec3 &pin_dir, JPH::RVec3 &out_wall_pos_m,
                              JPH::Vec3 &out_wall_normal)
{
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system)
		return false;

	constexpr float kCos45 = 0.70710678f;
	const float     kMaxWallDistM = 144.0f * MetersPerUnit ();
	constexpr float kBackstepM = 0.08f;

	const JPH::RVec3                         ray_start_m = from_m - JPH::RVec3 (pin_dir * kBackstepM);
	const JPH::RRayCast                      ray (ray_start_m, pin_dir * (kMaxWallDistM + kBackstepM));
	const JPH::SpecifiedBroadPhaseLayerFilter bp (BroadPhaseLayers::NON_MOVING);
	const StaticWallLayerFilter              obj;
	JPH::RayCastResult                       hit;
	if (!w.physics_system->GetNarrowPhaseQuery ().CastRay (ray, hit, bp, obj))
		return false;

	out_wall_pos_m = ray.GetPointOnRay (hit.mFraction);
	const float along_m = JPH::Vec3 (out_wall_pos_m - from_m).Dot (pin_dir);
	if (along_m < -0.12f || along_m > kMaxWallDistM)
		return false;

	JPH::Vec3 n = -pin_dir;
	{
		JPH::BodyLockRead lock (w.physics_system->GetBodyLockInterface (), hit.mBodyID);
		if (lock.Succeeded ())
		{
			const JPH::Vec3 sn = lock.GetBody ().GetWorldSpaceSurfaceNormal (hit.mSubShapeID2, out_wall_pos_m);
			if (sn.LengthSq () > 1e-6f)
				n = sn.Normalized ();
		}
	}
	if (n.Dot (pin_dir) > 0.0f)
		n = -n;
	if (std::fabs (n.GetZ ()) > 0.55f)
		return false;
	if (pin_dir.Dot (-n) < kCos45)
		return false;

	out_wall_normal = n;
	return true;
}

void ComputeWallPinLocalCom (const RagdollSlot &slot, const JPH::BodyID &pin_body_id, const JPH::RVec3 &body_hit_m,
                             uint32_t part_idx, JPH::Vec3 &out_local_com_m, float &out_radius_m)
{
	PhysicsWorldState &w = GetWorldState ();
	const float        r_m = std::max (0.025f, slot.rig->parts[part_idx].radius * MetersPerUnit ());
	const float        half_h_m = std::max (0.0f, slot.rig->parts[part_idx].half_height * MetersPerUnit ());
	const float        max_com_dist = std::max (r_m, half_h_m) * 1.15f;

	JPH::Vec3 lc = JPH::Vec3::sZero ();
	if (w.physics_system)
	{
		JPH::BodyLockRead lock (w.physics_system->GetBodyLockInterface (), pin_body_id);
		if (lock.Succeeded ())
		{
			lc = JPH::Vec3 (lock.GetBody ().GetInverseCenterOfMassTransform () * body_hit_m);
			const float lc_len2 = lc.LengthSq ();
			if (lc_len2 > max_com_dist * max_com_dist && lc_len2 > 1e-8f)
				lc = lc * (max_com_dist / std::sqrt (lc_len2));
		}
	}
	out_local_com_m = lc;
	out_radius_m = r_m;
}

bool FindStruckPartForWallPin (const RagdollSlot &slot, const float hit_pos_qu[3], const JPH::Vec3 &pin_dir,
                               uint32_t &out_part_idx, JPH::BodyID &out_body_id, JPH::RVec3 &out_body_hit_m)
{
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system || !slot.ragdoll || !slot.rig || slot.entnum <= 0)
		return false;

	const JPH::RVec3 hit_m (hit_pos_qu[0] * MetersPerUnit (), hit_pos_qu[1] * MetersPerUnit (),
	                        hit_pos_qu[2] * MetersPerUnit ());
	const float      back_m = 24.0f * MetersPerUnit ();
	const float      span_m = 80.0f * MetersPerUnit ();
	const JPH::RVec3 seg_start_m = hit_m - JPH::RVec3 (pin_dir * back_m);

	const JPH::SpecifiedBroadPhaseLayerFilter bp (BroadPhaseLayers::MOVING);
	const RagdollOnlyLayerFilter              obj;
	const OnlyEntBodyFilter                   ent_filter (slot.entnum);

	const JPH::RRayCast ray (seg_start_m, pin_dir * span_m);
	JPH::RayCastResult  hit;
	if (w.physics_system->GetNarrowPhaseQuery ().CastRay (ray, hit, bp, obj, ent_filter))
	{
		const int p = FindSlotBodyPartIdx (slot, hit.mBodyID);
		if (p >= 0)
		{
			out_part_idx = static_cast<uint32_t> (p);
			out_body_id = hit.mBodyID;
			out_body_hit_m = ray.GetPointOnRay (hit.mFraction);
			return true;
		}
	}

	const JPH::SphereShape sphere (4.5f * MetersPerUnit ());
	const JPH::RShapeCast  sc = JPH::RShapeCast::sFromWorldTransform (
        &sphere, JPH::Vec3::sReplicate (1.0f), JPH::RMat44::sTranslation (seg_start_m), pin_dir * span_m);
	JPH::ShapeCastSettings sc_settings;
	sc_settings.mBackFaceModeConvex = JPH::EBackFaceMode::CollideWithBackFaces;
	JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector;
	w.physics_system->GetNarrowPhaseQuery ().CastShape (sc, sc_settings, seg_start_m, collector, bp, obj, ent_filter);
	if (collector.HadHit ())
	{
		const JPH::ShapeCastResult &res = collector.mHit;
		const int                   p = FindSlotBodyPartIdx (slot, res.mBodyID2);
		if (p >= 0)
		{
			out_part_idx = static_cast<uint32_t> (p);
			out_body_id = res.mBodyID2;
			out_body_hit_m = seg_start_m + JPH::RVec3 (res.mContactPointOn2);
			return true;
		}
	}

	JPH::BodyInterface &bi = w.physics_system->GetBodyInterface ();
	int                 best_p = -1;
	float               best_perp2 = 1e30f;
	JPH::RVec3          best_pt = hit_m;
	for (uint32_t p = 0u; p < slot.rig->num_parts && p < slot.part_to_body.size (); p++)
	{
		const int bi_idx = slot.part_to_body[p];
		if (bi_idx < 0)
			continue;
		const JPH::BodyID bid = slot.ragdoll->GetBodyID (bi_idx);
		const JPH::RVec3  com_m = bi.GetCenterOfMassPosition (bid);
		const JPH::Vec3   delta = JPH::Vec3 (com_m - hit_m);
		const float       t = std::clamp (delta.Dot (pin_dir), -0.35f, 0.75f);
		const JPH::RVec3  line_pt = hit_m + JPH::RVec3 (pin_dir * t);
		const float       perp2 = JPH::Vec3 (com_m - line_pt).LengthSq ();
		if (perp2 < best_perp2)
		{
			best_perp2 = perp2;
			best_p = static_cast<int> (p);
			best_pt = com_m;
		}
	}
	if (best_p < 0)
		return false;

	out_part_idx = static_cast<uint32_t> (best_p);
	out_body_id = slot.ragdoll->GetBodyID (slot.part_to_body[best_p]);
	out_body_hit_m = best_pt;
	return true;
}

bool AttachSlotWallPinConstraint (RagdollSlot &slot)
{
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system || !slot.active || !slot.ragdoll ||
	    slot.pin_part_idx >= slot.part_to_body.size ())
		return false;

	const int bi_idx = slot.part_to_body[slot.pin_part_idx];
	if (bi_idx < 0)
		return false;
	const JPH::BodyID pin_body_id = slot.ragdoll->GetBodyID (bi_idx);
	if (pin_body_id.IsInvalid ())
		return false;

	RemoveSlotWallPinConstraint (slot);

	JPH::BodyInterface &bi = w.physics_system->GetBodyInterface ();
	{
		JPH::BodyLockWrite lock (w.physics_system->GetBodyLockInterface (), pin_body_id);
		if (!lock.Succeeded ())
			return false;
		if (JPH::MotionProperties *mp = lock.GetBody ().GetMotionProperties ())
			mp->SetAngularDamping (2.2f);
	}

	JPH::PointConstraintSettings ps;
	ps.mSpace = JPH::EConstraintSpace::LocalToBodyCOM;
	ps.mPoint1 = slot.pin_anchor_m;
	ps.mPoint2 = JPH::RVec3 (slot.pin_local_com_m);

	JPH::TwoBodyConstraint *constraint = bi.CreateConstraint (&ps, JPH::BodyID (), pin_body_id);
	if (!constraint)
		return false;

	w.physics_system->AddConstraint (constraint);
	slot.pin_constraint = constraint;
	bi.ActivateBody (pin_body_id);
	return true;
}

void LockWallPin (RagdollSlot &slot)
{
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system || !slot.active || !slot.ragdoll ||
	    slot.pin_part_idx >= slot.part_to_body.size ())
		return;

	const int bi_idx = slot.part_to_body[slot.pin_part_idx];
	if (bi_idx < 0)
		return;

	JPH::BodyInterface &bi = w.physics_system->GetBodyInterface ();
	const JPH::BodyID   pin_body_id = slot.ragdoll->GetBodyID (bi_idx);
	const JPH::RVec3    cur_anchor_m = bi.GetCenterOfMassTransform (pin_body_id) * slot.pin_local_com_m;
	const JPH::Vec3     corr = JPH::Vec3 (slot.pin_anchor_m - cur_anchor_m);
	if (corr.LengthSq () > 1e-6f && corr.LengthSq () <= 0.25f * 0.25f)
		bi.SetPosition (pin_body_id, bi.GetPosition (pin_body_id) + JPH::RVec3 (corr), JPH::EActivation::Activate);

	const size_t nb = slot.ragdoll->GetBodyCount ();
	for (size_t i = 0u; i < nb; i++)
	{
		const JPH::BodyID id = slot.ragdoll->GetBodyID (static_cast<int> (i));
		if (id == pin_body_id)
		{
			bi.SetLinearAndAngularVelocity (id, JPH::Vec3::sZero (), bi.GetAngularVelocity (id) * 0.2f);
		}
		else
		{
			JPH::Vec3   v = bi.GetLinearVelocity (id) * 0.65f;
			const float into_wall = v.Dot (-slot.pin_wall_normal);
			if (into_wall > 0.0f)
				v += slot.pin_wall_normal * into_wall;
			bi.SetLinearVelocity (id, v);
		}
	}

	if (!AttachSlotWallPinConstraint (slot))
	{
		slot.wall_pin_state = RagdollSlot::WallPinState::None;
		return;
	}

	slot.wall_pin_state = RagdollSlot::WallPinState::Pinned;
	slot.sleeping = false;
	slot.skinned_at_rest = false;

	qr_wall_pin_event_t ev {};
	ev.entnum = slot.entnum;
	ev.part_idx = slot.pin_part_idx;
	ev.wall_pos_qu[0] = static_cast<float> (slot.pin_wall_pos_m.GetX ()) * UnitsPerMeter ();
	ev.wall_pos_qu[1] = static_cast<float> (slot.pin_wall_pos_m.GetY ()) * UnitsPerMeter ();
	ev.wall_pos_qu[2] = static_cast<float> (slot.pin_wall_pos_m.GetZ ()) * UnitsPerMeter ();
	ev.pin_anchor_qu[0] = static_cast<float> (slot.pin_anchor_m.GetX ()) * UnitsPerMeter ();
	ev.pin_anchor_qu[1] = static_cast<float> (slot.pin_anchor_m.GetY ()) * UnitsPerMeter ();
	ev.pin_anchor_qu[2] = static_cast<float> (slot.pin_anchor_m.GetZ ()) * UnitsPerMeter ();
	ev.wall_normal[0] = slot.pin_wall_normal.GetX ();
	ev.wall_normal[1] = slot.pin_wall_normal.GetY ();
	ev.wall_normal[2] = slot.pin_wall_normal.GetZ ();
	ev.pin_dir[0] = slot.pin_dir.GetX ();
	ev.pin_dir[1] = slot.pin_dir.GetY ();
	ev.pin_dir[2] = slot.pin_dir.GetZ ();
	ev.part_radius_qu = slot.pin_part_radius_m * UnitsPerMeter ();

	uint32_t h = static_cast<uint32_t> (slot.entnum) * 747796405u;
	h ^= static_cast<uint32_t> (slot.spawn_seq) * 2891336453u;
	h ^= static_cast<uint32_t> (std::lrintf (ev.wall_pos_qu[0] * 17.0f + ev.wall_pos_qu[2] * 31.0f)) * 277803737u;
	h ^= h >> 16u;
	ev.bleed_duration_sec = 1.0f + 2.0f * (static_cast<float> (h & 0xFFFFu) / 65535.0f);
	g_wall_pin_events.push_back (ev);
}

bool TryArmWallPin (RagdollSlot &slot, const qr_ragdoll_spawn_desc_t &desc, JPH::BodyInterface &bi)
{
	if (!IsWallPinEligibleSpawn (desc, slot.is_large))
		return false;

	JPH::Vec3 pin_dir;
	if (!ExtractPinFlightDir (desc, pin_dir))
		return false;

	uint32_t    part_idx = 0u;
	JPH::BodyID pin_body_id;
	JPH::RVec3  body_hit_m = JPH::RVec3::sZero ();
	if (!FindStruckPartForWallPin (slot, desc.impulse.hit_pos_qu, pin_dir, part_idx, pin_body_id, body_hit_m))
		return false;

	JPH::RVec3 wall_pos_m = JPH::RVec3::sZero ();
	JPH::Vec3  wall_normal = JPH::Vec3::sAxisX ();
	if (!RaycastStaticWallForPin (body_hit_m, pin_dir, wall_pos_m, wall_normal))
		return false;

	JPH::Vec3 local_com_m = JPH::Vec3::sZero ();
	float     part_radius_m = 0.08f;
	ComputeWallPinLocalCom (slot, pin_body_id, body_hit_m, part_idx, local_com_m, part_radius_m);

	const float standoff_m = std::clamp (part_radius_m * 0.70f, 0.04f, 0.09f);
	slot.wall_pin_state = RagdollSlot::WallPinState::Armed;
	slot.pin_part_idx = part_idx;
	slot.pin_wall_pos_m = wall_pos_m;
	slot.pin_anchor_m = wall_pos_m + JPH::RVec3 (wall_normal * standoff_m);
	slot.pin_wall_normal = wall_normal;
	slot.pin_dir = pin_dir;
	slot.pin_local_com_m = local_com_m;
	slot.pin_part_radius_m = part_radius_m;
	slot.pin_flight_sec = 0.0f;

	const JPH::RVec3 cur_anchor_m = bi.GetCenterOfMassTransform (pin_body_id) * local_com_m;
	const JPH::Vec3  to_anchor = JPH::Vec3 (slot.pin_anchor_m - cur_anchor_m);
	const float      dist_m = to_anchor.Length ();
	if (dist_m <= 0.14f)
	{
		LockWallPin (slot);
		return true;
	}

	const JPH::Vec3 launch_dir = to_anchor / dist_m;
	const float     launch_speed = std::clamp (dist_m / 0.14f, 6.5f, 13.5f);
	const size_t    nb = slot.ragdoll->GetBodyCount ();
	for (size_t i = 0u; i < nb; i++)
	{
		const JPH::BodyID id = slot.ragdoll->GetBodyID (static_cast<int> (i));
		const float       spd = (id == pin_body_id) ? launch_speed : (launch_speed * 0.80f);
		bi.SetLinearAndAngularVelocity (id, launch_dir * spd, JPH::Vec3::sZero ());
	}
	return true;
}

void ClampClassicSingleBonePose (const qr_rig_t &rig, uint32_t p, int par_p,
                                 std::vector<JPH::RVec3> &part_pos_m, std::vector<JPH::Quat> &part_rot)
{
	const qr_phys_part_t &src = rig.parts[p];
	const uint8_t         b = src.bone_index;
	const uint8_t         par_b = rig.parts[par_p].bone_index;
	const JPH::Quat       rot_par_bind = QuatFromArray (rig.bones[par_b].bind_quat);
	const JPH::Quat       rot_c_bind = QuatFromArray (rig.bones[b].bind_quat);
	const JPH::Quat       q_bind_rel = rot_par_bind.Conjugated () * rot_c_bind;
	const JPH::Quat       q_cur_rel = part_rot[par_p].Conjugated () * part_rot[p];
	JPH::Quat             q_delta = q_bind_rel.Conjugated () * q_cur_rel;
	if (q_delta.GetW () < 0.0f)
		q_delta = -q_delta;

	const float ang = 2.0f * std::acos (std::clamp (q_delta.GetW (), -1.0f, 1.0f));
	const float max_ang =
	    std::clamp (std::max (src.normal_half_cone_rad, src.plane_half_cone_rad) * Tuning::kJointAngleScale * 1.15f,
	                0.20f, 1.05f);
	if (ang > max_ang)
	{
		const JPH::Vec3 axis (q_delta.GetX (), q_delta.GetY (), q_delta.GetZ ());
		q_delta = (axis.LengthSq () > 1e-8f) ? JPH::Quat::sRotation (axis.Normalized (), max_ang)
		                                     : JPH::Quat::sIdentity ();
	}

	part_rot[p] = (part_rot[par_p] * q_bind_rel * q_delta).Normalized ();

	const JPH::Vec3 piv_m (src.pivot_model[0] * MetersPerUnit (), src.pivot_model[1] * MetersPerUnit (),
	                       src.pivot_model[2] * MetersPerUnit ());
	const JPH::Vec3 pos_par_bind_m (rig.bones[par_b].bind_pos[0] * MetersPerUnit (),
	                                rig.bones[par_b].bind_pos[1] * MetersPerUnit (),
	                                rig.bones[par_b].bind_pos[2] * MetersPerUnit ());
	const JPH::Vec3 pos_c_bind_m (rig.bones[b].bind_pos[0] * MetersPerUnit (),
	                              rig.bones[b].bind_pos[1] * MetersPerUnit (),
	                              rig.bones[b].bind_pos[2] * MetersPerUnit ());
	const JPH::Vec3 piv_in_par = rot_par_bind.Conjugated () * (piv_m - pos_par_bind_m);
	const JPH::Vec3 piv_in_c = rot_c_bind.Conjugated () * (piv_m - pos_c_bind_m);
	part_pos_m[p] =
	    part_pos_m[par_p] + JPH::RVec3 (part_rot[par_p] * piv_in_par) - JPH::RVec3 (part_rot[p] * piv_in_c);
}

void ClampClassicInitialPose (const qr_rig_t &rig, const RagdollSlot &slot, std::vector<JPH::RVec3> &part_pos_m,
                              std::vector<JPH::Quat> &part_rot)
{
	std::vector<uint8_t> done (rig.num_parts, 0u);
	for (uint32_t pass = 0u; pass < rig.num_parts; pass++)
	{
		bool progress = false;
		for (uint32_t p = 0u; p < rig.num_parts; p++)
		{
			if (done[p])
				continue;
			if (slot.part_to_body[p] < 0)
			{
				done[p] = 1u;
				continue;
			}
			int par_p = rig.parts[p].parent_part;
			while (par_p >= 0 && slot.part_to_body[par_p] < 0)
				par_p = rig.parts[par_p].parent_part;
			if (par_p >= 0 && !done[par_p])
				continue;
			if (par_p >= 0)
				ClampClassicSingleBonePose (rig, p, par_p, part_pos_m, part_rot);
			done[p] = 1u;
			progress = true;
		}
		if (!progress)
			break;
	}
}

void ApplyInitialPoseAndVelocities (RagdollSlot &slot, const qr_ragdoll_spawn_desc_t &desc, float total_mass_kg)
{
	const qr_rig_t         &rig = *desc.rig;
	const size_t            num_bodies = slot.ragdoll->GetBodyCount ();
	std::vector<JPH::Mat44> curr_mats (num_bodies);
	std::vector<JPH::RVec3> part_pos_m (rig.num_parts, JPH::RVec3::sZero ());
	std::vector<JPH::Quat>  part_rot (rig.num_parts, JPH::Quat::sIdentity ());

	for (uint32_t p = 0u; p < rig.num_parts; p++)
	{
		if (slot.part_to_body[p] < 0)
			continue;
		const int b = rig.parts[p].bone_index;
		EvalInterpolatedBoneWorld (rig, b, desc.pose1, desc.pose2, desc.blend, desc.curr_entity_mat12, part_pos_m[p],
		                           part_rot[p]);
	}

	if (rig.is_native_md5 == 0u)
		ClampClassicInitialPose (rig, slot, part_pos_m, part_rot);

	for (uint32_t p = 0u; p < rig.num_parts; p++)
	{
		const int bi_idx = slot.part_to_body[p];
		if (bi_idx < 0)
			continue;
		curr_mats[static_cast<size_t> (bi_idx)] = JPH::Mat44::sRotationTranslation (part_rot[p], JPH::Vec3 (part_pos_m[p]));
	}

	slot.ragdoll->SetPose (JPH::RVec3::sZero (), curr_mats.data (), true);
	slot.ragdoll->AddToPhysicsSystem (JPH::EActivation::Activate, true);
	slot.ragdoll->ResetWarmStart ();

	float base_vel_qu[3] {};
	ComputeSpawnBaseVelQu (desc, base_vel_qu);
	const JPH::Vec3 base_vel_m (base_vel_qu[0] * MetersPerUnit (),
	                            base_vel_qu[1] * MetersPerUnit (),
	                            base_vel_qu[2] * MetersPerUnit ());

	JPH::BodyInterface &bi = GetWorldState ().physics_system->GetBodyInterface ();
	for (size_t i = 0u; i < num_bodies; i++)
		bi.SetLinearAndAngularVelocity (slot.ragdoll->GetBodyID (static_cast<int> (i)), base_vel_m,
		                                JPH::Vec3::sZero ());

	if (!TryArmWallPin (slot, desc, bi))
		ApplySpawnImpulse (bi, slot, desc, curr_mats, total_mass_kg);
}

void SkinVertexLBS (const qr_vert_skin_t &vs, const QrVertex &tpl, const std::vector<float> &skin_mats12,
                    int cluster, QrVertex &out)
{
	float pos[3] = {0.0f, 0.0f, 0.0f};
	float nrm[3] = {0.0f, 0.0f, 0.0f};

	for (int k = 0; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
	{
		const float w = vs.weight[k];
		if (w <= 0.0f)
			continue;

		const float *m = &skin_mats12[static_cast<size_t> (vs.bone_idx[k]) * 12u];
		pos[0] += w * (m[0] * vs.bind_pos[0] + m[1] * vs.bind_pos[1] + m[2] * vs.bind_pos[2] + m[3]);
		pos[1] += w * (m[4] * vs.bind_pos[0] + m[5] * vs.bind_pos[1] + m[6] * vs.bind_pos[2] + m[7]);
		pos[2] += w * (m[8] * vs.bind_pos[0] + m[9] * vs.bind_pos[1] + m[10] * vs.bind_pos[2] + m[11]);

		nrm[0] += w * (m[0] * vs.bind_normal[0] + m[1] * vs.bind_normal[1] + m[2] * vs.bind_normal[2]);
		nrm[1] += w * (m[4] * vs.bind_normal[0] + m[5] * vs.bind_normal[1] + m[6] * vs.bind_normal[2]);
		nrm[2] += w * (m[8] * vs.bind_normal[0] + m[9] * vs.bind_normal[1] + m[10] * vs.bind_normal[2]);
	}

	const float len2 = nrm[0] * nrm[0] + nrm[1] * nrm[1] + nrm[2] * nrm[2];
	if (len2 > 1e-10f)
	{
		const float inv = 1.0f / std::sqrt (len2);
		nrm[0] *= inv;
		nrm[1] *= inv;
		nrm[2] *= inv;
	}
	else
	{
		nrm[0] = 0.0f;
		nrm[1] = 0.0f;
		nrm[2] = 1.0f;
	}

	out = tpl;
	out.position[0] = pos[0];
	out.position[1] = pos[1];
	out.position[2] = pos[2];
	out.normal[0] = nrm[0];
	out.normal[1] = nrm[1];
	out.normal[2] = nrm[2];
	out.cluster = (cluster > 0) ? static_cast<uint32_t> (cluster) : 0u;
}

void ExtractSlotWorldAndSkinMats (const RagdollSlot &slot, std::vector<float> &world_mats,
                                   std::vector<float> &skin_mats, float out_pelvis_qu[3], bool pelvis_relative)
{
	const qr_rig_t           &rig = *slot.rig;
	const JPH::BodyInterface &bi = GetWorldState ().physics_system->GetBodyInterface ();
	world_mats.assign (rig.num_bones * 12u, 0.0f);
	skin_mats.assign (rig.num_bones * 12u, 0.0f);

	for (uint32_t p = 0u; p < rig.num_parts; p++)
	{
		const int bi_idx = slot.part_to_body[p];
		if (bi_idx < 0)
			continue;
		const JPH::RMat44 m = bi.GetWorldTransform (slot.ragdoll->GetBodyID (bi_idx));
		const JPH::RVec3  t = m.GetTranslation ();
		float            *dst = &world_mats[static_cast<size_t> (rig.parts[p].bone_index) * 12u];

		for (int c = 0; c < 3; c++)
		{
			const JPH::Vec4 col = m.GetColumn4 (c);
			dst[0 * 4 + c] = col.GetX ();
			dst[1 * 4 + c] = col.GetY ();
			dst[2 * 4 + c] = col.GetZ ();
		}
		dst[3] = static_cast<float> (t.GetX ()) * UnitsPerMeter ();
		dst[7] = static_cast<float> (t.GetY ()) * UnitsPerMeter ();
		dst[11] = static_cast<float> (t.GetZ ()) * UnitsPerMeter ();

		if (p == 0u && out_pelvis_qu)
		{
			out_pelvis_qu[0] = dst[3];
			out_pelvis_qu[1] = dst[7];
			out_pelvis_qu[2] = dst[11];
		}
	}

	for (uint32_t p = 0u; p < rig.num_parts; p++)
	{
		if (slot.part_to_body[p] >= 0)
			continue;
		int par = rig.parts[p].parent_part;
		while (par >= 0 && slot.part_to_body[par] < 0)
			par = rig.parts[par].parent_part;
		const uint8_t pb = (par >= 0) ? rig.parts[par].bone_index : rig.parts[0].bone_index;
		const uint8_t cb = rig.parts[p].bone_index;
		float         bind_c[12], rel_c[12];
		QR_Rig_Mat34FromPosQuat (rig.bones[cb].bind_pos, rig.bones[cb].bind_quat, bind_c);
		QR_Rig_Mat34Mul (rig.bones[pb].inv_bind_mat, bind_c, rel_c);
		QR_Rig_Mat34Mul (&world_mats[static_cast<size_t> (pb) * 12u], rel_c,
		                 &world_mats[static_cast<size_t> (cb) * 12u]);
	}

	for (uint32_t b = 0u; b < rig.num_bones; b++)
	{
		if (rig.bones[b].phys_part < 0)
		{
			const int16_t fb = rig.bones[b].follow_bone;
			QR_Rig_Mat34Mul (&world_mats[static_cast<size_t> (fb) * 12u],
			                 rig.bones[b].follow_rel_mat,
			                 &world_mats[static_cast<size_t> (b) * 12u]);
		}

		float rel_world[12];
		std::memcpy (rel_world, &world_mats[static_cast<size_t> (b) * 12u], sizeof (rel_world));
		if (pelvis_relative && out_pelvis_qu)
		{
			rel_world[3] -= out_pelvis_qu[0];
			rel_world[7] -= out_pelvis_qu[1];
			rel_world[11] -= out_pelvis_qu[2];
		}
		QR_Rig_Mat34Mul (rel_world, rig.bones[b].inv_bind_mat, &skin_mats[static_cast<size_t> (b) * 12u]);
	}
}

void UpdateSlotSkinning (RagdollSlot &slot)
{
	const qr_rig_t &rig = *slot.rig;
	ExtractSlotWorldAndSkinMats (slot, slot.world_mats_scratch, slot.skin_mats_scratch, slot.pelvis_world_qu, true);

	std::memset (&slot.render_transform, 0, sizeof (slot.render_transform));
	slot.render_transform.matrix[0][0] = 1.0f;
	slot.render_transform.matrix[1][1] = 1.0f;
	slot.render_transform.matrix[2][2] = 1.0f;
	slot.render_transform.matrix[0][3] = slot.pelvis_world_qu[0];
	slot.render_transform.matrix[1][3] = slot.pelvis_world_qu[1];
	slot.render_transform.matrix[2][3] = slot.pelvis_world_qu[2];

	if (slot.is_severed)
	{
		const uint32_t cl_u = (slot.cluster > 0) ? static_cast<uint32_t> (slot.cluster) : 0u;
		for (uint32_t s = 0u; s < slot.severed_body.num_surfaces; s++)
		{
			if (slot.severed_surf_verts[s].empty ())
				continue;
			QR_MeshCut_EvalSurface (&slot.severed_body.surfaces[s], slot.skin_mats_scratch.data (), rig.num_bones,
			                        nullptr, slot.severed_surf_verts[s].data ());
			for (QrVertex &qv : slot.severed_surf_verts[s])
				qv.cluster = cl_u;
		}
		if (!slot.severed_cap_verts.empty ())
		{
			QR_MeshCut_EvalSurface (&slot.severed_body.meat_cap, slot.skin_mats_scratch.data (), rig.num_bones,
			                        nullptr, slot.severed_cap_verts.data ());
			for (QrVertex &qv : slot.severed_cap_verts)
				qv.cluster = cl_u;
		}
	}
	if (!slot.limb_severed && !slot.skinned_verts.empty ())
	{
		const qr_vert_skin_t *skins =
		    (slot.sanitized_vert_skins.size () == rig.num_vbo_verts) ? slot.sanitized_vert_skins.data () : rig.vert_skins;
		for (uint32_t v = 0u; v < rig.num_vbo_verts && v < slot.skinned_verts.size (); v++)
			SkinVertexLBS (skins[v], slot.skinned_verts[v], slot.skin_mats_scratch, slot.cluster, slot.skinned_verts[v]);
	}

	slot.skin_eval_count++;
}

float ComputeMaxJointSeparationMeters (const JPH::Ragdoll &rag, const JPH::BodyInterface &bi)
{
	float        max_sep = 0.0f;
	const size_t n = rag.GetConstraintCount ();

	for (size_t i = 0u; i < n; i++)
	{
		const JPH::TwoBodyConstraint *tc = rag.GetConstraint (static_cast<int> (i));
		if (!tc || !tc->GetBody1 () || !tc->GetBody2 ())
			continue;

		const JPH::RVec3 p1 = bi.GetCenterOfMassTransform (tc->GetBody1 ()->GetID ()) *
		                      tc->GetConstraintToBody1Matrix ().GetTranslation ();
		const JPH::RVec3 p2 = bi.GetCenterOfMassTransform (tc->GetBody2 ()->GetID ()) *
		                      tc->GetConstraintToBody2Matrix ().GetTranslation ();
		const float sep = static_cast<float> ((p1 - p2).Length ());
		if (sep > max_sep)
			max_sep = sep;
	}
	return max_sep;
}

bool CheckContactPairPinch (const RagdollEnvContact &a, const RagdollEnvContact &b, float pen_sum)
{
	if (!a.other_is_moving && !b.other_is_moving)
		return false;
	const float dot = a.normal_into_rag[0] * b.normal_into_rag[0] +
	                  a.normal_into_rag[1] * b.normal_into_rag[1] +
	                  a.normal_into_rag[2] * b.normal_into_rag[2];
	if (a.other_body_raw == b.other_body_raw && dot > -0.55f)
		return false;
	return dot < -0.35f && pen_sum > 0.025f;
}

int EvaluateContactPinchDelta (std::vector<const RagdollEnvContact *> &bucket, bool &out_touches_kinematic,
                               bool &out_touches_moving, float &out_max_pen)
{
	out_touches_kinematic = false;
	out_touches_moving = false;
	out_max_pen = 0.0f;
	for (const RagdollEnvContact *cp : bucket)
	{
		out_touches_kinematic |= cp->other_is_kinematic;
		out_touches_moving |= cp->other_is_moving;
		out_max_pen = std::max (out_max_pen, cp->penetration_m);
	}
	if (!out_touches_moving || bucket.size () < 2u)
		return 0;

	std::sort (bucket.begin (), bucket.end (),
	           [] (const RagdollEnvContact *a, const RagdollEnvContact *b) {
		           return a->penetration_m > b->penetration_m;
	           });

	int   delta = 0;
	float needed_pen = 0.025f;
	for (size_t i = 0u; i + 1u < bucket.size (); i++)
	{
		const RagdollEnvContact &a = *bucket[i];
		if (a.penetration_m + bucket[i + 1u]->penetration_m <= needed_pen)
			break;
		for (size_t j = i + 1u; j < bucket.size (); j++)
		{
			const float pen_sum = a.penetration_m + bucket[j]->penetration_m;
			if (pen_sum <= needed_pen)
				break;
			if (!CheckContactPairPinch (a, *bucket[j], pen_sum))
				continue;
			if (pen_sum > 0.075f)
				return 3;
			delta = 1;
			needed_pen = 0.075f;
		}
	}
	return delta;
}

int EvaluateSlotCrushDelta (const RagdollSlot &slot, std::vector<const RagdollEnvContact *> &bucket,
                            const JPH::BodyInterface &bi)
{
	bool  touches_kinematic = false;
	bool  touches_moving = false;
	float max_pen = 0.0f;
	int   delta = EvaluateContactPinchDelta (bucket, touches_kinematic, touches_moving, max_pen);

	if (!touches_kinematic && !touches_moving)
		return 0;

	const float max_sep = ComputeMaxJointSeparationMeters (*slot.ragdoll, bi);
	if (touches_moving && max_sep > 0.24f)
		delta = std::max (delta, 3);
	else if (touches_kinematic && max_sep > 0.09f)
		delta = std::max (delta, 1);
	else if (touches_moving && max_pen > 0.08f)
		delta = std::max (delta, 1);

	return delta;
}

void InitSeveredRenderBuffers (RagdollSlot &slot)
{
	const qr_cut_piece_t &body = slot.severed_body;
	slot.severed_surf_verts.assign (body.num_surfaces, {});
	slot.severed_surf_views.assign (body.num_surfaces, {});
	for (uint32_t s = 0u; s < body.num_surfaces; s++)
	{
		if (body.surfaces[s].num_verts > 0u && body.surfaces[s].num_indices > 0u)
		{
			slot.severed_surf_verts[s].resize (body.surfaces[s].num_verts);
			slot.severed_surf_views[s] = {
				slot.severed_surf_verts[s].data (),
				body.surfaces[s].num_verts,
				body.surfaces[s].indices,
				body.surfaces[s].num_indices,
			};
		}
	}
	if (body.meat_cap.num_verts > 0u && body.meat_cap.num_indices > 0u)
	{
		slot.severed_cap_verts.resize (body.meat_cap.num_verts);
		slot.severed_cap_view = {
			slot.severed_cap_verts.data (),
			body.meat_cap.num_verts,
			body.meat_cap.indices,
			body.meat_cap.num_indices,
		};
	}
	else
	{
		slot.severed_cap_verts.clear ();
		slot.severed_cap_view = {};
	}
}

struct SlotMeshMetaParams
{
	const qr_rig_t              *rig = nullptr;
	const void                  *model_key = nullptr;
	const QrVertex              *template_verts = nullptr;
	uint32_t                     num_template_verts = 0u;
	const qr_cut_surf_in_t      *surfaces = nullptr;
	uint32_t                     num_surfaces = 0u;
	const float                 *ref_positions_xyz = nullptr;
	const qr_dismember_preset_t *preset = nullptr;
	const float                 *meat_uv_box = nullptr;
	int                          skinnum = 0;
	float                        total_mass_kg = 75.0f;
	bool                         is_large = false;
	bool                         allow_post_death_dismember = true;
};

void AssignSlotMeshMeta (RagdollSlot &slot, const SlotMeshMetaParams &p)
{
	slot.rig = p.rig;
	slot.model_key = p.model_key;
	slot.skinnum = p.skinnum;
	slot.total_mass_kg = p.total_mass_kg;
	slot.is_large = p.is_large;
	slot.allow_post_death_dismember = p.allow_post_death_dismember;
	if (p.preset)
	{
		slot.has_preset = true;
		slot.preset_copy = *p.preset;
	}
	else
		slot.has_preset = false;
	if (p.ref_positions_xyz && p.num_template_verts > 0u)
		slot.ref_positions_xyz.assign (p.ref_positions_xyz,
		                               p.ref_positions_xyz + static_cast<size_t> (p.num_template_verts) * 3u);
	else
		slot.ref_positions_xyz.clear ();
	const bool has_uv = p.meat_uv_box && (p.meat_uv_box[2] > p.meat_uv_box[0] && p.meat_uv_box[3] > p.meat_uv_box[1]);
	const float def_uv[4] = {0.14f, 0.25f, 0.36f, 0.75f};
	for (int k = 0; k < 4; k++)
		slot.meat_uv_box[k] = has_uv ? p.meat_uv_box[k] : def_uv[k];

	slot.tpl_verts.assign (p.template_verts, p.template_verts + p.num_template_verts);
	slot.surf_slices.clear ();
	slot.surf_indices_owned.clear ();
	if (!p.surfaces || p.num_surfaces == 0u)
		return;

	slot.surf_slices.resize (p.num_surfaces);
	slot.surf_indices_owned.resize (p.num_surfaces);
	for (uint32_t s = 0u; s < p.num_surfaces; s++)
	{
		const qr_cut_surf_in_t &in_s = p.surfaces[s];
		slot.surf_indices_owned[s].assign (in_s.local_indices, in_s.local_indices + in_s.num_indices);
		slot.surf_slices[s] = {
			in_s.first_vert,
			in_s.num_verts,
			in_s.num_indices,
			slot.surf_indices_owned[s].data (),
		};
	}
}

void SaveSlotMeshMeta (RagdollSlot &slot, const qr_ragdoll_spawn_desc_t &desc)
{
	const SlotMeshMetaParams p {
		desc.rig,
		desc.model_key,
		desc.template_verts,
		desc.num_template_verts,
		desc.surfaces,
		desc.num_surfaces,
		desc.ref_positions_xyz,
		desc.preset,
		desc.meat_uv_box,
		desc.skinnum,
		desc.total_mass_kg,
		(desc.tier_hint == 2) || (desc.tier_hint == 0 && desc.total_mass_kg >= 110.0f),
		(desc.disable_post_death_dismember == 0),
	};
	AssignSlotMeshMeta (slot, p);
}

bool TryBuildSlotCutInput (const RagdollSlot &slot, qr_cut_mesh_in_t &out_cin)
{
	if (!slot.rig || slot.tpl_verts.empty () || slot.surf_slices.empty ())
		return false;
	out_cin.rig = slot.rig;
	out_cin.template_verts = slot.tpl_verts.data ();
	out_cin.num_template_verts = static_cast<uint32_t> (slot.tpl_verts.size ());
	out_cin.surfaces = slot.surf_slices.data ();
	out_cin.num_surfaces = static_cast<uint32_t> (slot.surf_slices.size ());
	for (int k = 0; k < 4; k++)
		out_cin.meat_uv_box[k] = slot.meat_uv_box[k];
	out_cin.ref_positions_xyz = !slot.ref_positions_xyz.empty () ? slot.ref_positions_xyz.data () : nullptr;
	return true;
}

struct WeaponSpawnCtx
{
	const qr_rig_t             *rig;
	const float                *skin_mats12;
	const void                 *model_key;
	int                         skinnum;
	const float                *base_vel_qu;
	const qr_ragdoll_impulse_t *imp;
	float                       impulse_scale;
};

int SpawnExtractedWeaponsForBody (const WeaponSpawnCtx &ctx, qr_cut_piece_t &io_body)
{
	std::array<qr_cut_piece_t, 4> weapons {};
	int                           body_mod = 0;
	const int w_count = QR_MeshCut_ExtractDetachedWeapons (ctx.rig, &io_body, weapons.data (), 4u, &body_mod);
	for (int i = 0; i < w_count; i++)
	{
		const ChunkSpawnReq wreq {&weapons[i], ctx.skin_mats12, ctx.rig->num_bones, ctx.model_key, ctx.skinnum,
		                          4.5f,        ctx.base_vel_qu, ctx.imp,            ctx.impulse_scale, true};
		ChunksInternal_SpawnPiece (wreq);
	}
	QR_MeshCut_FreePieces (weapons.data (), static_cast<uint32_t> (w_count));
	return body_mod;
}

int DismemberActiveSlotToChunks (RagdollSlot &slot, const qr_ragdoll_impulse_t &imp, float impulse_scale)
{
	qr_cut_mesh_in_t cin {};
	if (!TryBuildSlotCutInput (slot, cin))
		return 0;

	const qr_rig_t &rig = *slot.rig;
	const bool      is_md5 = (rig.is_native_md5 != 0u);
	const bool      use_preset =
	    (!is_md5 && slot.has_preset && QR_DismemberPresets_HasSeverableCuts (&slot.preset_copy));

	std::vector<float> world_mats, skin_mats;
	ExtractSlotWorldAndSkinMats (slot, world_mats, skin_mats, nullptr, false);

	int                   spawned = 0;
	const float           zero_vel[3] {};
	const qr_cut_piece_t *src_torso = nullptr;
	qr_cut_piece_t        built_body {};
	if (slot.is_severed && slot.severed_body.num_surfaces > 0u)
	{
		src_torso = &slot.severed_body;
	}
	else if (QR_MeshCut_BuildInitialPiece (&cin, &built_body))
	{
		const WeaponSpawnCtx wctx {slot.rig, skin_mats.data (), slot.model_key, slot.skinnum, zero_vel, &imp,
		                           impulse_scale};
		SpawnExtractedWeaponsForBody (wctx, built_body);
		if (!is_md5 && !use_preset)
			QR_MeshCut_SanitizeClassicBodyWeights (slot.rig, &built_body);
		src_torso = &built_body;
	}
	else
		return 0;

	std::array<qr_cut_piece_t, QR_CUT_MAX_PIECES> pieces {};
	std::array<qr_cut_piece_t, 4>                 weapons {};
	int                                           w_count = 0;
	const qr_dismember_zone_t                     zone = static_cast<qr_dismember_zone_t> (imp.dismember_zone);
	int                                           count = 0;
	if (use_preset)
	{
		const qr_cut_preset_zone_req_t zreq {slot.rig, src_torso, &slot.preset_copy, slot.meat_uv_box, zone};
		qr_cut_preset_zone_out_t       zout {pieces.data (), weapons.data (), &w_count, QR_CUT_MAX_PIECES, 4u};
		count = QR_MeshCut_ApplyPresetZone (&zreq, &zout);
	}
	else
	{
		count = QR_MeshCut_DismemberPieceZone (slot.rig, src_torso, zone, slot.meat_uv_box, pieces.data (),
		                                       QR_CUT_MAX_PIECES);
	}
	if (src_torso == &built_body)
		QR_MeshCut_FreePiece (&built_body);
	for (int i = 0; i < w_count; i++)
	{
		const ChunkSpawnReq wreq {&weapons[i], skin_mats.data (), rig.num_bones, slot.model_key, slot.skinnum,
		                          4.5f,        zero_vel,          &imp,          impulse_scale, true};
		spawned += ChunksInternal_SpawnPiece (wreq);
	}
	QR_MeshCut_FreePieces (weapons.data (), static_cast<uint32_t> (w_count));
	const float mass_each = std::max (2.0f, slot.total_mass_kg / std::max (1, count));
	for (int i = 0; i < count; i++)
	{
		const ChunkSpawnReq req {&pieces[i], skin_mats.data (), rig.num_bones, slot.model_key, slot.skinnum,
		                         mass_each,  zero_vel,          &imp,          impulse_scale, false};
		spawned += ChunksInternal_SpawnPiece (req);
	}
	QR_MeshCut_FreePieces (pieces.data (), static_cast<uint32_t> (count));
	return spawned;
}

struct ChunkPieceListReq
{
	const qr_cut_piece_t       *pieces = nullptr;
	int                         count = 0;
	const float                *sm12 = nullptr;
	uint32_t                    num_bones = 0u;
	const void                 *model_key = nullptr;
	int                         skinnum = 0;
	float                       piece_mass_kg = 1.0f;
	const float                *base_vel_qu = nullptr;
	const qr_ragdoll_impulse_t &imp;
	float                       impulse_scale = 1.0f;
	bool                        is_weapon = false;
};

void SpawnChunkPiecesList (const ChunkPieceListReq &creq)
{
	for (int i = 0; i < creq.count; i++)
	{
		const ChunkSpawnReq req {&creq.pieces[i],
		                         creq.sm12,
		                         creq.num_bones,
		                         creq.model_key,
		                         creq.skinnum,
		                         creq.piece_mass_kg,
		                         creq.base_vel_qu,
		                         &creq.imp,
		                         creq.impulse_scale,
		                         creq.is_weapon};
		ChunksInternal_SpawnPiece (req);
	}
}

struct CutLimbsReq
{
	const qr_rig_t              *rig = nullptr;
	const qr_dismember_preset_t *preset = nullptr;
	const float                 *wm12 = nullptr;
	const float                 *sm12 = nullptr;
	const qr_ragdoll_impulse_t  &imp;
	float                        impulse_scale = 1.0f;
	const void                  *model_key = nullptr;
	int                          skinnum = 0;
	const float                 *base_vel_qu = nullptr;
	const float                 *meat_uv_box = nullptr;
	int                          max_sever = 0;
	uint64_t                     skip_preset_cut_mask = 0ull;
	uint64_t                     skip_part_mask = 0ull;
	bool                         extract_weapons = true;
	bool                         allow_sector_fallback = false;
	bool                         has_wall_pin = false;
	uint32_t                     wall_pin_part_idx = 0u;
	float                        wall_pin_anchor_qu[3] {};
};

struct CutLimbsRes
{
	qr_cut_piece_t body {};
	uint64_t       disabled_part_mask = 0ull;
	uint64_t       severed_preset_cut_mask = 0ull;
	uint64_t       exhausted_preset_cut_mask = 0ull;
	uint64_t       exhausted_part_mask = 0ull;
	bool           pin_transferred_to_chunk = false;
};

float MinPosedPieceDistSq (const qr_cut_piece_t &piece, const float *sm12, uint32_t num_bones, const float target_qu[3])
{
	float best_d2 = 1e30f;
	if (!sm12 || num_bones == 0u)
		return best_d2;

	std::vector<QrVertex> verts;
	for (uint32_t s = 0u; s < piece.num_surfaces; s++)
	{
		const qr_cut_surface_t &src = piece.surfaces[s];
		if (src.num_verts == 0u || !src.verts)
			continue;
		verts.resize (src.num_verts);
		QR_MeshCut_EvalSurface (&src, sm12, num_bones, nullptr, verts.data ());
		for (const QrVertex &qv : verts)
		{
			const float dx = qv.position[0] - target_qu[0];
			const float dy = qv.position[1] - target_qu[1];
			const float dz = qv.position[2] - target_qu[2];
			const float d2 = dx * dx + dy * dy + dz * dz;
			if (d2 < best_d2)
				best_d2 = d2;
		}
	}
	return best_d2;
}

void SpawnSeveredLimbsWithPinCheck (const CutLimbsReq &req, qr_cut_piece_t *limbs, int l_count, uint64_t removed_mask,
                                    CutLimbsRes &res)
{
	int pinned_limb_idx = -1;
	if (req.has_wall_pin && l_count > 0)
	{
		const float body_d2 = MinPosedPieceDistSq (res.body, req.sm12, req.rig->num_bones, req.wall_pin_anchor_qu);
		int         best_i = -1;
		float       best_limb_d2 = 1e30f;
		for (int i = 0; i < l_count; i++)
		{
			const float d2 = MinPosedPieceDistSq (limbs[i], req.sm12, req.rig->num_bones, req.wall_pin_anchor_qu);
			if (d2 < best_limb_d2)
			{
				best_limb_d2 = d2;
				best_i = i;
			}
		}
		const bool part_masked =
		    (req.wall_pin_part_idx > 0u && (removed_mask & (1ull << req.wall_pin_part_idx)) != 0ull);
		if (best_i >= 0 && ((part_masked && best_limb_d2 <= 32.0f * 32.0f) ||
		                    (best_limb_d2 < body_d2 && best_limb_d2 <= 14.0f * 14.0f)))
		{
			pinned_limb_idx = best_i;
			res.pin_transferred_to_chunk = true;
		}
	}

	for (int i = 0; i < l_count; i++)
	{
		const ChunkSpawnReq lreq {&limbs[i],       req.sm12,       req.rig->num_bones,
		                          req.model_key,   req.skinnum,    8.0f,
		                          req.base_vel_qu, &req.imp,       req.impulse_scale,
		                          false,           false,          (i == pinned_limb_idx)};
		ChunksInternal_SpawnPiece (lreq);
	}
	QR_MeshCut_FreePieces (limbs, static_cast<uint32_t> (l_count));
}

bool CutSlotClosestLimbsMasked (const CutLimbsReq &req, const qr_cut_piece_t &src_body, CutLimbsRes &res)
{
	res = {};
	if (!req.rig || req.max_sever <= 0)
		return false;

	const int  clamped_sever = std::max (1, req.max_sever);
	const bool is_md5 = (req.rig->is_native_md5 != 0u);

	if (!is_md5 && req.preset && QR_DismemberPresets_HasKind (req.preset, QR_CUT_KIND_LIMB))
	{
		std::array<qr_cut_piece_t, QR_CUT_MAX_PIECES> limbs {};
		std::array<qr_cut_piece_t, 4>                 weapons {};
		int                                           w_count = 0;
		uint64_t                                      removed_mask = 0ull;
		uint64_t                                      sev_cuts = 0ull;
		uint64_t                                      exh_cuts = 0ull;
		const qr_cut_sever_req_t sreq {req.rig,
		                               &src_body,
		                               req.preset,
		                               req.sm12,
		                               req.imp.hit_pos_qu,
		                               req.meat_uv_box,
		                               req.skip_preset_cut_mask,
		                               req.imp.cut_seed,
		                               clamped_sever,
		                               req.extract_weapons ? 1 : 0};
		qr_cut_sever_out_t sout {&res.body,   limbs.data (), weapons.data (), &w_count, &removed_mask, &sev_cuts,
		                         &exh_cuts,   QR_CUT_MAX_PIECES, 4u};
		const int          l_count = QR_MeshCut_ApplyPresetSeverN (&sreq, &sout);
		const ChunkPieceListReq wlist {weapons.data (), w_count,         req.sm12,          req.rig->num_bones,
		                               req.model_key,  req.skinnum,     4.5f,              req.base_vel_qu,
		                               req.imp,        req.impulse_scale, true};
		SpawnChunkPiecesList (wlist);
		QR_MeshCut_FreePieces (weapons.data (), static_cast<uint32_t> (std::max (0, w_count)));
		res.exhausted_preset_cut_mask = exh_cuts;
		if (l_count > 0)
		{
			SpawnSeveredLimbsWithPinCheck (req, limbs.data (), l_count, removed_mask, res);
			res.disabled_part_mask = removed_mask;
			res.severed_preset_cut_mask = sev_cuts;
			return true;
		}
		QR_MeshCut_FreePiece (&res.body);
		return false;
	}

	if (QR_MeshCut_CountNonTorsoParts (req.rig, nullptr) > 0)
	{
		std::array<qr_cut_piece_t, QR_CUT_MAX_PIECES> limbs {};
		uint64_t                                      removed_mask = 0ull;
		uint64_t                                      exh_parts = 0ull;
		const qr_cut_sever_req_t sreq {req.rig,           &src_body, nullptr,        req.wm12,
		                               req.imp.hit_pos_qu, req.meat_uv_box, req.skip_part_mask, req.imp.cut_seed,
		                               clamped_sever,      0};
		qr_cut_sever_out_t sout {&res.body, limbs.data (), nullptr, nullptr, &removed_mask, nullptr, &exh_parts,
		                         QR_CUT_MAX_PIECES, 0u};
		const int          l_count = QR_MeshCut_SeverClosestRigParts (&sreq, &sout);
		res.exhausted_part_mask = exh_parts;
		if (l_count > 0)
		{
			SpawnSeveredLimbsWithPinCheck (req, limbs.data (), l_count, removed_mask, res);
			res.disabled_part_mask = removed_mask;
			return true;
		}
		QR_MeshCut_FreePiece (&res.body);
		return false;
	}

	if (!req.allow_sector_fallback)
		return false;

	std::array<qr_cut_piece_t, 4> sectors {};
	uint64_t                      sector_mask = 0ull;
	const uint32_t                seed = req.imp.cut_seed
	                                         ? req.imp.cut_seed
	                                         : static_cast<uint32_t> (static_cast<int> (req.imp.hit_pos_qu[0] * 13.0f) ^
	                                                                  static_cast<int> (req.imp.hit_pos_qu[1] * 31.0f) ^
	                                                                  static_cast<int> (req.imp.hit_pos_qu[2] * 53.0f));
	const qr_cut_sector_req_t secreq {req.rig, &src_body, req.sm12, req.imp.hit_pos_qu, req.meat_uv_box, seed};
	qr_cut_sector_out_t       secout {&res.body, sectors.data (), &sector_mask, 4u};
	const int                 sc = QR_MeshCut_SeverMdlImpactSector (&secreq, &secout);
	if (sc <= 0)
	{
		QR_MeshCut_FreePiece (&res.body);
		return false;
	}
	const ChunkPieceListReq slist {sectors.data (), sc,              req.sm12,          req.rig->num_bones,
	                               req.model_key,  req.skinnum,     8.0f,              req.base_vel_qu,
	                               req.imp,        req.impulse_scale, false};
	SpawnChunkPiecesList (slist);
	QR_MeshCut_FreePieces (sectors.data (), static_cast<uint32_t> (sc));
	res.disabled_part_mask = sector_mask;
	return true;
}

int CountRemainingLimbsForSlot (const RagdollSlot &slot)
{
	if (!slot.rig)
		return 0;
	const bool                   is_md5 = (slot.rig->is_native_md5 != 0u);
	const qr_dismember_preset_t *preset = (!is_md5 && slot.has_preset) ? &slot.preset_copy : nullptr;
	return QR_MeshCut_CountRemainingNonTorsoParts (slot.rig, preset, slot.severed_preset_cut_mask,
	                                               slot.disabled_part_mask);
}

void ComputeSlotPelvisVelQu (const RagdollSlot &slot, const JPH::BodyInterface &bi, float out_vel_qu[3])
{
	out_vel_qu[0] = 0.0f;
	out_vel_qu[1] = 0.0f;
	out_vel_qu[2] = 0.0f;
	if (!slot.ragdoll || slot.ragdoll->GetBodyCount () == 0u)
		return;
	const JPH::Vec3 v_m = bi.GetLinearVelocity (slot.ragdoll->GetBodyID (0));
	out_vel_qu[0] = v_m.GetX () * UnitsPerMeter ();
	out_vel_qu[1] = v_m.GetY () * UnitsPerMeter ();
	out_vel_qu[2] = v_m.GetZ () * UnitsPerMeter ();
	const float l2 = out_vel_qu[0] * out_vel_qu[0] + out_vel_qu[1] * out_vel_qu[1] + out_vel_qu[2] * out_vel_qu[2];
	const float kMaxVelQu = 160.0f;
	if (l2 > kMaxVelQu * kMaxVelQu)
	{
		const float sc = kMaxVelQu / std::sqrt (l2);
		for (int a = 0; a < 3; a++)
			out_vel_qu[a] *= sc;
	}
}

struct ProgressiveSeverOut
{
	int  *retired_ents = nullptr;
	int   max_retired = 0;
	int  *io_retired_count = nullptr;
	bool  retired = false;
	float sever_pos_qu[3] {};
};

void RetireSlotToLimblessTorsoChunk (RagdollSlot &slot, const qr_cut_piece_t &torso_body,
                                     const std::vector<float> &skin_mats, const qr_ragdoll_impulse_t &imp,
                                     ProgressiveSeverOut &out, bool wall_pinned_torso = false)
{
	PhysicsWorldState &w = GetWorldState ();
	float              pelvis_vel_qu[3] {};
	if (w.initialized && w.physics_system)
		ComputeSlotPelvisVelQu (slot, w.physics_system->GetBodyInterface (), pelvis_vel_qu);

	const float         torso_mass = std::max (12.0f, 0.45f * slot.total_mass_kg);
	const ChunkSpawnReq torso_req {&torso_body, skin_mats.data (), slot.rig->num_bones, slot.model_key,
	                               slot.skinnum, torso_mass,       pelvis_vel_qu,       &imp,
	                               0.85f,        false,            true,                wall_pinned_torso};
	ChunksInternal_SpawnPiece (torso_req);

	const int ent = slot.entnum;
	RetireSlot (slot);
	if (out.retired_ents && out.io_retired_count && *out.io_retired_count < out.max_retired)
		out.retired_ents[(*out.io_retired_count)++] = ent;
}

bool RebuildSlotRagdollWithMask (RagdollSlot &slot, uint64_t new_disabled_mask, qr_cut_piece_t new_body)
{
	const qr_rig_t                &rig = *slot.rig;
	std::vector<int>               new_p2b;
	JPH::Ref<JPH::RagdollSettings> settings =
	    BuildFilteredRagdollSettings (slot.rig, slot.total_mass_kg, new_disabled_mask, new_p2b);
	if (!settings)
	{
		QR_MeshCut_FreePiece (&new_body);
		return false;
	}

	PhysicsWorldState            &w = GetWorldState ();
	std::unique_ptr<JPH::Ragdoll> new_rag (
	    settings->CreateRagdoll (g_next_group_id++, static_cast<uint64_t> (slot.entnum), w.physics_system.get ()));
	if (!new_rag)
	{
		QR_MeshCut_FreePiece (&new_body);
		return false;
	}

	const bool keep_pin = (slot.wall_pin_state == RagdollSlot::WallPinState::Pinned);
	if (keep_pin)
		RemoveSlotWallPinConstraint (slot);

	JPH::BodyInterface      &bi = w.physics_system->GetBodyInterface ();
	const size_t             new_count = new_rag->GetBodyCount ();
	std::vector<JPH::Mat44>  mats (new_count, JPH::Mat44::sIdentity ());
	std::vector<JPH::Vec3>   lin_vels (new_count, JPH::Vec3::sZero ());
	std::vector<JPH::Vec3>   ang_vels (new_count, JPH::Vec3::sZero ());
	for (uint32_t p = 0u; p < rig.num_parts; p++)
	{
		if (new_p2b[p] < 0 || slot.part_to_body[p] < 0)
			continue;
		const JPH::BodyID old_id = slot.ragdoll->GetBodyID (slot.part_to_body[p]);
		const size_t      ni = static_cast<size_t> (new_p2b[p]);
		mats[ni] = bi.GetWorldTransform (old_id).ToMat44 ();
		lin_vels[ni] = bi.GetLinearVelocity (old_id);
		ang_vels[ni] = bi.GetAngularVelocity (old_id);
	}

	slot.ragdoll->RemoveFromPhysicsSystem (true);
	slot.ragdoll = std::move (new_rag);
	slot.part_to_body = std::move (new_p2b);
	slot.disabled_part_mask = new_disabled_mask;
	slot.is_severed = true;
	slot.limb_severed = true;
	slot.sever_gen++;
	slot.skinned_verts.clear ();
	QR_MeshCut_FreePiece (&slot.severed_body);
	slot.severed_body = new_body;
	new_body = {};
	InitSeveredRenderBuffers (slot);

	slot.ragdoll->SetPose (JPH::RVec3::sZero (), mats.data (), true);
	slot.ragdoll->AddToPhysicsSystem (JPH::EActivation::Activate, true);
	for (size_t i = 0u; i < new_count; i++)
		bi.SetLinearAndAngularVelocity (slot.ragdoll->GetBodyID (static_cast<int> (i)), lin_vels[i], ang_vels[i]);

	if (keep_pin)
	{
		if (slot.pin_part_idx >= slot.part_to_body.size () || slot.part_to_body[slot.pin_part_idx] < 0 ||
		    !AttachSlotWallPinConstraint (slot))
			slot.wall_pin_state = RagdollSlot::WallPinState::None;
	}

	slot.sleeping = false;
	slot.skinned_at_rest = false;
	UpdateSlotSkinning (slot);
	return true;
}

void ComputeCurrentSlotVelQu (const RagdollSlot &slot, float out_vel_qu[3])
{
	out_vel_qu[0] = 0.0f;
	out_vel_qu[1] = 0.0f;
	out_vel_qu[2] = 0.0f;
	PhysicsWorldState &w = GetWorldState ();
	if (w.initialized && w.physics_system)
		ComputeSlotPelvisVelQu (slot, w.physics_system->GetBodyInterface (), out_vel_qu);
}

const qr_cut_piece_t *PrepareProgressiveSeverSource (RagdollSlot &slot, const std::vector<float> &skin_mats,
                                                     const qr_ragdoll_impulse_t &imp, float impulse_scale,
                                                     qr_cut_piece_t &out_init)
{
	if (slot.is_severed && slot.severed_body.num_surfaces > 0u)
		return &slot.severed_body;

	qr_cut_mesh_in_t cin {};
	if (!TryBuildSlotCutInput (slot, cin) || !QR_MeshCut_BuildInitialPiece (&cin, &out_init))
		return nullptr;

	if (!slot.weapons_extracted)
	{
		float base_vel_qu[3] {};
		ComputeCurrentSlotVelQu (slot, base_vel_qu);
		const WeaponSpawnCtx wctx {slot.rig,    skin_mats.data (), slot.model_key, slot.skinnum,
		                           base_vel_qu, &imp,              impulse_scale};
		SpawnExtractedWeaponsForBody (wctx, out_init);
		slot.weapons_extracted = true;
	}
	if (slot.rig->is_native_md5 == 0u)
		QR_MeshCut_SanitizeClassicBodyWeights (slot.rig, &out_init);
	return &out_init;
}

bool RetireExhaustedSlot (RagdollSlot &slot, const qr_cut_piece_t &torso_body, const std::vector<float> &skin_mats,
                          const qr_ragdoll_impulse_t &imp, ProgressiveSeverOut &out)
{
	for (int k = 0; k < 3; k++)
		out.sever_pos_qu[k] = slot.pelvis_world_qu[k];
	const bool torso_pinned = (slot.wall_pin_state == RagdollSlot::WallPinState::Pinned);
	RetireSlotToLimblessTorsoChunk (slot, torso_body, skin_mats, imp, out, torso_pinned);
	out.retired = true;
	return true;
}

struct ProgressiveCutArgs
{
	const std::vector<float>   &world_mats;
	const std::vector<float>   &skin_mats;
	const float                *base_vel_qu = nullptr;
	const qr_ragdoll_impulse_t &imp;
	float                       impulse_scale = 1.0f;
	int                         sever_n = 1;
	bool                        slot_pinned = false;
};

CutLimbsReq BuildProgressiveCutReq (const RagdollSlot &slot, const ProgressiveCutArgs &args)
{
	const qr_dismember_preset_t *preset = slot.has_preset ? &slot.preset_copy : nullptr;
	return CutLimbsReq {slot.rig,
	                    preset,
	                    args.world_mats.data (),
	                    args.skin_mats.data (),
	                    args.imp,
	                    args.impulse_scale,
	                    slot.model_key,
	                    slot.skinnum,
	                    args.base_vel_qu,
	                    slot.meat_uv_box,
	                    args.sever_n,
	                    slot.severed_preset_cut_mask,
	                    slot.disabled_part_mask,
	                    !slot.weapons_extracted,
	                    false,
	                    args.slot_pinned,
	                    slot.pin_part_idx,
	                    {static_cast<float> (slot.pin_anchor_m.GetX ()) * UnitsPerMeter (),
	                     static_cast<float> (slot.pin_anchor_m.GetY ()) * UnitsPerMeter (),
	                     static_cast<float> (slot.pin_anchor_m.GetZ ()) * UnitsPerMeter ()}};
}

bool ApplyProgressiveSeverCutResult (RagdollSlot &slot, CutLimbsRes &io_cres, const std::vector<float> &skin_mats,
                                     const qr_ragdoll_impulse_t &imp, uint64_t new_disabled_mask,
                                     int remaining_after, ProgressiveSeverOut &out)
{
	slot.last_sever_age = slot.age_sec;
	for (int k = 0; k < 3; k++)
		out.sever_pos_qu[k] = imp.has_impulse ? imp.hit_pos_qu[k] : slot.pelvis_world_qu[k];

	if (remaining_after <= 0)
	{
		const bool torso_pinned = (slot.wall_pin_state == RagdollSlot::WallPinState::Pinned);
		RetireSlotToLimblessTorsoChunk (slot, io_cres.body, skin_mats, imp, out, torso_pinned);
		QR_MeshCut_FreePiece (&io_cres.body);
		out.retired = true;
		return true;
	}
	const qr_cut_piece_t body_copy = io_cres.body;
	io_cres.body = {};
	return RebuildSlotRagdollWithMask (slot, new_disabled_mask, body_copy);
}

bool CanSeverActiveSlot (const RagdollSlot &slot)
{
	/* Grace period prevents a killing non-gib blast on frame T from also severing
	 * the newly spawned corpse on frame T before it begins its fall. */
	return slot.active && slot.ragdoll && slot.rig && !slot.surf_slices.empty () && slot.allow_post_death_dismember &&
	       slot.age_sec >= 0.05 && (slot.age_sec - slot.last_sever_age) >= 0.12;
}

uint64_t UpdateMasksAfterCut (RagdollSlot &slot, const CutLimbsRes &cres, bool cut_ok, bool slot_pinned)
{
	slot.weapons_extracted = true;
	slot.severed_preset_cut_mask |= (cres.severed_preset_cut_mask | cres.exhausted_preset_cut_mask);
	uint64_t new_disabled_mask = slot.disabled_part_mask | cres.disabled_part_mask | cres.exhausted_part_mask;
	if (cut_ok && cres.pin_transferred_to_chunk)
	{
		RemoveSlotWallPinConstraint (slot);
		slot.wall_pin_state = RagdollSlot::WallPinState::None;
	}
	else if (slot_pinned && slot.pin_part_idx < 64u)
		new_disabled_mask &= ~(1ull << slot.pin_part_idx);
	slot.disabled_part_mask = new_disabled_mask;
	return new_disabled_mask;
}

bool ProgressiveSeverActiveSlot (RagdollSlot &slot, const qr_ragdoll_impulse_t &imp, float impulse_scale,
                                 ProgressiveSeverOut &out)
{
	out.retired = false;
	if (!CanSeverActiveSlot (slot))
		return false;

	std::vector<float> world_mats, skin_mats;
	ExtractSlotWorldAndSkinMats (slot, world_mats, skin_mats, nullptr, false);

	qr_cut_piece_t        init {};
	const qr_cut_piece_t *src_body = PrepareProgressiveSeverSource (slot, skin_mats, imp, impulse_scale, init);
	if (!src_body)
		return false;

	const int remaining_before = CountRemainingLimbsForSlot (slot);
	if (remaining_before <= 0)
	{
		const bool retired = slot.limb_severed && RetireExhaustedSlot (slot, *src_body, skin_mats, imp, out);
		QR_MeshCut_FreePiece (&init);
		return retired;
	}

	const bool slot_pinned = (slot.wall_pin_state == RagdollSlot::WallPinState::Pinned);
	const int  sever_n = std::max (1, EvalSeverCount (imp.weapon_class, imp.damage, imp.cut_seed, slot.is_large ? 1 : 0,
	                                                 imp.has_quad, remaining_before));
	float      base_vel_qu[3] {};
	ComputeCurrentSlotVelQu (slot, base_vel_qu);

	const CutLimbsReq creq = BuildProgressiveCutReq (
	    slot, ProgressiveCutArgs {world_mats, skin_mats, base_vel_qu, imp, impulse_scale, sever_n, slot_pinned});
	CutLimbsRes    cres {};
	const bool     cut_ok = CutSlotClosestLimbsMasked (creq, *src_body, cres);
	const uint64_t new_disabled_mask = UpdateMasksAfterCut (slot, cres, cut_ok, slot_pinned);
	const int      remaining_after = CountRemainingLimbsForSlot (slot);
	if (cut_ok)
	{
		QR_MeshCut_FreePiece (&init);
		return ApplyProgressiveSeverCutResult (slot, cres, skin_mats, imp, new_disabled_mask, remaining_after, out);
	}

	QR_MeshCut_FreePiece (&cres.body);
	const bool retired =
	    (remaining_after <= 0 && slot.limb_severed) && RetireExhaustedSlot (slot, *src_body, skin_mats, imp, out);
	QR_MeshCut_FreePiece (&init);
	return retired;
}

RagdollSlot *FindSlotByBodyID (const JPH::BodyID &bid)
{
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system || bid.IsInvalid ())
		return nullptr;

	const int ent_hint = static_cast<int> (w.physics_system->GetBodyInterfaceNoLock ().GetUserData (bid));
	if (RagdollSlot *hint_slot = FindSlotByEnt (ent_hint))
	{
		if (hint_slot->ragdoll)
		{
			const size_t nb = hint_slot->ragdoll->GetBodyCount ();
			for (size_t i = 0u; i < nb; i++)
			{
				if (hint_slot->ragdoll->GetBodyID (static_cast<int> (i)) == bid)
					return hint_slot;
			}
		}
	}

	for (auto &slot : g_slots)
	{
		if (!slot.active || !slot.ragdoll)
			continue;
		const size_t nb = slot.ragdoll->GetBodyCount ();
		for (size_t i = 0u; i < nb; i++)
		{
			if (slot.ragdoll->GetBodyID (static_cast<int> (i)) == bid)
				return &slot;
		}
	}
	return nullptr;
}

class RagdollIgnoreEntBodyFilter final : public JPH::BodyFilter
{
public:
	explicit RagdollIgnoreEntBodyFilter (int ignore_entnum) : m_ignore_entnum (ignore_entnum) {}

	bool ShouldCollideLocked (const JPH::Body &inBody) const override
	{
		return m_ignore_entnum <= 0 || static_cast<int> (inBody.GetUserData ()) != m_ignore_entnum;
	}

private:
	int m_ignore_entnum = -1;
};

struct RagdollSweepReq
{
	const float *start_qu = nullptr;
	const float *end_qu = nullptr;
	float        radius_qu = 0.0f;
	int          ignore_entnum = -1;
};

struct RagdollSweepHit
{
	RagdollSlot *slot = nullptr;
	JPH::BodyID  body_id;
	float        hit_pos_qu[3] {};
	float        hit_normal[3] {0.0f, 0.0f, 1.0f};
	float        fraction = 0.0f;
};

struct SweepNarrowCtx
{
	const PhysicsWorldState              &w;
	const JPH::SpecifiedBroadPhaseLayerFilter &bp;
	const RagdollOnlyLayerFilter         &obj;
	const RagdollIgnoreEntBodyFilter     &body_filter;
	JPH::RVec3                            start_m;
	JPH::Vec3                             delta_m;
};

bool HasSweepableRagdollSlot (int ignore_entnum)
{
	for (const auto &s : g_slots)
	{
		if (s.active && s.ragdoll && (ignore_entnum <= 0 || s.entnum != ignore_entnum))
			return true;
	}
	return false;
}

bool SweepRagdollByRay (const SweepNarrowCtx &ctx, RagdollSweepHit &out_hit, JPH::RVec3 &hp_m, JPH::Vec3 &hit_n)
{
	const JPH::RRayCast ray (ctx.start_m, ctx.delta_m);
	JPH::RayCastResult  hit;
	if (!ctx.w.physics_system->GetNarrowPhaseQuery ().CastRay (ray, hit, ctx.bp, ctx.obj, ctx.body_filter))
		return false;
	RagdollSlot *slot = FindSlotByBodyID (hit.mBodyID);
	if (!slot)
		return false;

	out_hit.slot = slot;
	out_hit.body_id = hit.mBodyID;
	out_hit.fraction = std::clamp (hit.mFraction, 0.0f, 1.0f);
	hp_m = ray.GetPointOnRay (hit.mFraction);
	hit_n = -ctx.delta_m.Normalized ();
	JPH::BodyLockRead lock (ctx.w.physics_system->GetBodyLockInterface (), hit.mBodyID);
	if (lock.Succeeded ())
	{
		const JPH::Vec3 n = lock.GetBody ().GetWorldSpaceSurfaceNormal (hit.mSubShapeID2, hp_m);
		if (n.LengthSq () > 1e-6f)
			hit_n = n.Normalized ();
	}
	return true;
}

bool SweepRagdollBySphereCast (const SweepNarrowCtx &ctx, const JPH::SphereShape &sphere, RagdollSweepHit &out_hit,
                               JPH::RVec3 &hp_m, JPH::Vec3 &hit_n)
{
	const JPH::RShapeCast sc = JPH::RShapeCast::sFromWorldTransform (
	    &sphere, JPH::Vec3::sReplicate (1.0f), JPH::RMat44::sTranslation (ctx.start_m), ctx.delta_m);
	JPH::ShapeCastSettings sc_settings;
	sc_settings.mBackFaceModeConvex = JPH::EBackFaceMode::CollideWithBackFaces;
	JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector;
	ctx.w.physics_system->GetNarrowPhaseQuery ().CastShape (sc, sc_settings, ctx.start_m, collector, ctx.bp, ctx.obj,
	                                                        ctx.body_filter);
	if (!collector.HadHit ())
		return false;
	const JPH::ShapeCastResult &res = collector.mHit;
	RagdollSlot                *slot = FindSlotByBodyID (res.mBodyID2);
	if (!slot)
		return false;

	out_hit.slot = slot;
	out_hit.body_id = res.mBodyID2;
	out_hit.fraction = std::clamp (res.mFraction, 0.0f, 1.0f);
	hp_m = ctx.start_m + JPH::RVec3 (res.mContactPointOn2);
	const JPH::Vec3 pen_n = -res.mPenetrationAxis;
	hit_n = (pen_n.LengthSq () > 1e-6f) ? pen_n.Normalized () : -ctx.delta_m.Normalized ();
	return true;
}

bool SweepRagdollBySphereOverlap (const SweepNarrowCtx &ctx, const JPH::SphereShape &sphere, RagdollSweepHit &out_hit,
                                  JPH::RVec3 &hp_m, JPH::Vec3 &hit_n)
{
	JPH::CollideShapeSettings cs_settings;
	JPH::ClosestHitCollisionCollector<JPH::CollideShapeCollector> collector;
	ctx.w.physics_system->GetNarrowPhaseQuery ().CollideShape (&sphere, JPH::Vec3::sReplicate (1.0f),
	                                                           JPH::RMat44::sTranslation (ctx.start_m), cs_settings,
	                                                           ctx.start_m, collector, ctx.bp, ctx.obj, ctx.body_filter);
	if (!collector.HadHit ())
		return false;
	const JPH::CollideShapeResult &res = collector.mHit;
	RagdollSlot                   *slot = FindSlotByBodyID (res.mBodyID2);
	if (!slot)
		return false;

	out_hit.slot = slot;
	out_hit.body_id = res.mBodyID2;
	out_hit.fraction = 0.0f;
	hp_m = ctx.start_m + JPH::RVec3 (res.mContactPointOn2);
	const JPH::Vec3 pen_n = -res.mPenetrationAxis;
	hit_n = (pen_n.LengthSq () > 1e-6f) ? pen_n.Normalized () : JPH::Vec3::sAxisZ ();
	return true;
}

bool SweepRagdollSlot (const RagdollSweepReq &req, RagdollSweepHit &out_hit)
{
	out_hit = {};
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system || !req.start_qu || !req.end_qu ||
	    !HasSweepableRagdollSlot (req.ignore_entnum))
		return false;

	const JPH::RVec3 start_m (req.start_qu[0] * MetersPerUnit (), req.start_qu[1] * MetersPerUnit (),
	                          req.start_qu[2] * MetersPerUnit ());
	const JPH::Vec3  delta_m ((req.end_qu[0] - req.start_qu[0]) * MetersPerUnit (),
	                          (req.end_qu[1] - req.start_qu[1]) * MetersPerUnit (),
	                          (req.end_qu[2] - req.start_qu[2]) * MetersPerUnit ());
	const float      delta_len_sq = delta_m.LengthSq ();

	const JPH::SpecifiedBroadPhaseLayerFilter bp (BroadPhaseLayers::MOVING);
	const RagdollOnlyLayerFilter           obj;
	const RagdollIgnoreEntBodyFilter       body_filter (req.ignore_entnum);
	const SweepNarrowCtx                 ctx {w, bp, obj, body_filter, start_m, delta_m};

	bool       matched = false;
	JPH::RVec3 hp_m = start_m;
	JPH::Vec3  hit_n = JPH::Vec3::sAxisZ ();
	if (delta_len_sq >= 1e-8f)
		matched = SweepRagdollByRay (ctx, out_hit, hp_m, hit_n);

	if (!matched && req.radius_qu > 0.0f)
	{
		const JPH::SphereShape sphere (std::max (req.radius_qu * MetersPerUnit (), 0.01f));
		matched = (delta_len_sq >= 1e-8f) ? SweepRagdollBySphereCast (ctx, sphere, out_hit, hp_m, hit_n)
		                                  : SweepRagdollBySphereOverlap (ctx, sphere, out_hit, hp_m, hit_n);
	}
	if (!matched)
		return false;

	out_hit.hit_pos_qu[0] = static_cast<float> (hp_m.GetX ()) * UnitsPerMeter ();
	out_hit.hit_pos_qu[1] = static_cast<float> (hp_m.GetY ()) * UnitsPerMeter ();
	out_hit.hit_pos_qu[2] = static_cast<float> (hp_m.GetZ ()) * UnitsPerMeter ();
	out_hit.hit_normal[0] = hit_n.GetX ();
	out_hit.hit_normal[1] = hit_n.GetY ();
	out_hit.hit_normal[2] = hit_n.GetZ ();
	return true;
}

size_t CollectDirtyRagdollSlots (std::array<size_t, QR_MAX_ACTIVE_RAGDOLLS> &out_indices)
{
	size_t count = 0u;
	for (size_t s = 0u; s < g_slots.size (); s++)
	{
		RagdollSlot &slot = g_slots[s];
		if (!slot.active || !slot.ragdoll)
			continue;

		const bool awake = slot.ragdoll->IsActive (true);
		slot.sleeping = !awake;
		if (!awake && slot.skinned_at_rest && slot.skin_eval_count > 0u)
			continue;
		slot.skinned_at_rest = !awake;
		out_indices[count++] = s;
	}
	return count;
}

void DispatchParallelRagdollSkinning (JPH::JobSystem &js,
                                      const std::array<size_t, QR_MAX_ACTIVE_RAGDOLLS> &dirty_indices,
                                      size_t dirty_count)
{
	JPH::JobSystem::Barrier *barrier = js.CreateBarrier ();
	if (!barrier)
	{
		for (size_t i = 0u; i < dirty_count; i++)
			UpdateSlotSkinning (g_slots[dirty_indices[i]]);
		return;
	}

	std::array<JPH::JobSystem::JobHandle, QR_MAX_ACTIVE_RAGDOLLS> handles {};
	for (size_t i = 0u; i < dirty_count; i++)
	{
		RagdollSlot *slot = &g_slots[dirty_indices[i]];
		handles[i] = js.CreateJob ("RagdollSkinLBS", JPH::Color::sCyan,
		                           [slot] () { UpdateSlotSkinning (*slot); });
	}
	barrier->AddJobs (handles.data (), static_cast<JPH::uint> (dirty_count));
	js.WaitForJobs (barrier);
	js.DestroyBarrier (barrier);
}

} // namespace

void RagdollInternal_AdvanceAges (float dt)
{
	if (dt <= 0.0f)
		return;
	for (auto &slot : g_slots)
	{
		if (slot.active)
			slot.age_sec += static_cast<double> (dt);
	}
}

void RagdollInternal_EvalPoseSkinMats (const qr_rig_t &rig, int p1, int p2, float blend, const float ent_mat12[12],
                                       float *out_world_mats, float *out_skin_mats)
{
	for (uint32_t b = 0u; b < rig.num_bones; b++)
	{
		JPH::RVec3 pos_m;
		JPH::Quat  rot;
		EvalInterpolatedBoneWorld (rig, static_cast<int> (b), p1, p2, blend, ent_mat12, pos_m, rot);
		const float pos_qu[3] = {
			static_cast<float> (pos_m.GetX ()) * UnitsPerMeter (),
			static_cast<float> (pos_m.GetY ()) * UnitsPerMeter (),
			static_cast<float> (pos_m.GetZ ()) * UnitsPerMeter (),
		};
		const float q[4] = {rot.GetX (), rot.GetY (), rot.GetZ (), rot.GetW ()};
		float      *wm = out_world_mats + static_cast<size_t> (b) * 12u;
		QR_Rig_Mat34FromPosQuat (pos_qu, q, wm);
		QR_Rig_Mat34Mul (wm, rig.bones[b].inv_bind_mat, out_skin_mats + static_cast<size_t> (b) * 12u);
	}
}

void RagdollInternal_ClearAll ()
{
	for (auto &slot : g_slots)
	{
		if (slot.active)
			RetireSlot (slot);
	}
	g_ent_to_slot.fill (-1);
	g_ent_to_slot_overflow.clear ();
	g_substep_contact_count.store (0u, std::memory_order_release);
	for (auto &bucket : g_slot_contacts_scratch)
		bucket.clear ();
	g_crushed_queue.clear ();
	g_wall_pin_events.clear ();
	g_next_spawn_seq = 1u;
}

static bool ValidateCutSurfaceBones (const qr_cut_surface_t &surf, uint32_t num_bones)
{
	if (!surf.verts && surf.num_verts > 0u)
		return false;
	for (uint32_t v = 0u; v < surf.num_verts; v++)
	{
		for (uint32_t k = 0u; k < QR_RIG_MAX_WEIGHTS; k++)
		{
			if (surf.verts[v].skin.weight[k] > 0.0f && surf.verts[v].skin.bone_idx[k] >= num_bones)
				return false;
		}
	}
	return true;
}

static bool ValidateCutPieceBones (const qr_cut_piece_t &piece, uint32_t num_bones)
{
	if (piece.num_surfaces > 0u && !piece.surfaces)
		return false;
	for (uint32_t s = 0u; s < piece.num_surfaces; s++)
	{
		if (!ValidateCutSurfaceBones (piece.surfaces[s], num_bones))
			return false;
	}
	return ValidateCutSurfaceBones (piece.meat_cap, num_bones);
}

static void CopyVec3FromJolt (const JPH::Vec3 &v, float out[3])
{
	out[0] = v.GetX ();
	out[1] = v.GetY ();
	out[2] = v.GetZ ();
}

static void CopyRVec3FromJolt (const JPH::RVec3 &v, float out[3])
{
	out[0] = static_cast<float> (v.GetX ());
	out[1] = static_cast<float> (v.GetY ());
	out[2] = static_cast<float> (v.GetZ ());
}

static void FillSavedRagdollRecord (const RagdollSlot &slot, const JPH::BodyInterface &bi, SavedRagdollRecord &rec)
{
	rec.model_key = slot.model_key;
	rec.entnum = slot.entnum;
	rec.skinnum = slot.skinnum;
	rec.cluster = slot.cluster;
	rec.in_liquid = slot.in_liquid;
	rec.total_mass_kg = slot.total_mass_kg;
	std::memcpy (rec.meat_uv_box, slot.meat_uv_box, sizeof (rec.meat_uv_box));
	rec.disabled_part_mask = slot.disabled_part_mask;
	rec.severed_preset_cut_mask = slot.severed_preset_cut_mask;
	rec.sever_gen = slot.sever_gen;
	rec.post_death_damage = slot.post_death_damage;
	rec.age_sec = slot.age_sec;
	rec.last_sever_age = slot.last_sever_age;
	rec.sleeping = !slot.ragdoll->IsActive (true);
	rec.is_severed = slot.is_severed;
	rec.limb_severed = slot.limb_severed;
	rec.weapons_extracted = slot.weapons_extracted;
	rec.is_large = slot.is_large;
	rec.allow_post_death_dismember = slot.allow_post_death_dismember;
	rec.wall_pin_state = static_cast<uint8_t> (slot.wall_pin_state);
	rec.pin_part_idx = slot.pin_part_idx;
	rec.pin_part_radius_m = slot.pin_part_radius_m;
	rec.pin_flight_sec = slot.pin_flight_sec;
	CopyRVec3FromJolt (slot.pin_wall_pos_m, rec.pin_wall_pos_m);
	CopyRVec3FromJolt (slot.pin_anchor_m, rec.pin_anchor_m);
	CopyVec3FromJolt (slot.pin_wall_normal, rec.pin_wall_normal);
	CopyVec3FromJolt (slot.pin_dir, rec.pin_dir);
	CopyVec3FromJolt (slot.pin_local_com_m, rec.pin_local_com_m);
	rec.rig_num_parts = slot.rig->num_parts;

	const size_t body_count = slot.ragdoll->GetBodyCount ();
	rec.bodies.resize (body_count);
	for (size_t i = 0u; i < body_count; i++)
	{
		const JPH::BodyID bid = slot.ragdoll->GetBodyID (static_cast<int> (i));
		SavedRagdollBodyState &bs = rec.bodies[i];
		CopyRVec3FromJolt (bi.GetPosition (bid), bs.pos_m);
		const JPH::Quat rot = bi.GetRotation (bid);
		bs.rot[0] = rot.GetX ();
		bs.rot[1] = rot.GetY ();
		bs.rot[2] = rot.GetZ ();
		bs.rot[3] = rot.GetW ();
		CopyVec3FromJolt (bi.GetLinearVelocity (bid), bs.lin_vel_m);
		CopyVec3FromJolt (bi.GetAngularVelocity (bid), bs.ang_vel_m);
	}
	if (slot.is_severed)
		rec.severed_body = slot.severed_body;
}

void RagdollInternal_CollectSaveRecords (std::vector<SavedRagdollRecord> &out)
{
	out.clear ();
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system)
		return;
	const JPH::BodyInterface &bi = w.physics_system->GetBodyInterface ();
	for (const auto &slot : g_slots)
	{
		if (!slot.active || !slot.ragdoll || !slot.rig)
			continue;
		SavedRagdollRecord rec;
		FillSavedRagdollRecord (slot, bi, rec);
		out.push_back (std::move (rec));
	}
}

static bool IsFiniteVec3 (const float v[3])
{
	return std::isfinite (v[0]) && std::isfinite (v[1]) && std::isfinite (v[2]);
}

static bool BuildRestoredBodyMats (const SavedRagdollRecord &rec, std::vector<JPH::Mat44> &mats)
{
	mats.resize (rec.bodies.size ());
	for (size_t i = 0u; i < rec.bodies.size (); i++)
	{
		const SavedRagdollBodyState &b = rec.bodies[i];
		if (!IsFiniteVec3 (b.pos_m) || !std::isfinite (b.rot[0]) || !std::isfinite (b.rot[1]) ||
		    !std::isfinite (b.rot[2]) || !std::isfinite (b.rot[3]))
			return false;
		const JPH::Quat rot = QuatFromArray (b.rot);
		mats[i] = JPH::Mat44::sRotationTranslation (rot, JPH::Vec3 (b.pos_m[0], b.pos_m[1], b.pos_m[2]));
	}
	return true;
}

static void RepopulateRestoredClassicSkins (RagdollSlot &slot, const qr_physics_resolved_model_t &resolved)
{
	qr_cut_mesh_in_t cin {};
	qr_cut_piece_t   init {};
	if (!TryBuildSlotCutInput (slot, cin) || !QR_MeshCut_BuildInitialPiece (&cin, &init))
		return;
	QR_MeshCut_SanitizeClassicBodyWeights (resolved.rig, &init);
	if (resolved.rig->vert_skins && resolved.rig->num_vbo_verts > 0u)
	{
		slot.sanitized_vert_skins.assign (resolved.rig->vert_skins,
		                                  resolved.rig->vert_skins + resolved.rig->num_vbo_verts);
		for (uint32_t s = 0u; s < init.num_surfaces && s < resolved.num_surfaces; s++)
		{
			const uint32_t          fv = resolved.surfaces[s].first_vert;
			const qr_cut_surface_t &ss = init.surfaces[s];
			for (uint32_t v = 0u; v < ss.num_verts; v++)
			{
				const uint32_t gv = fv + v;
				if (gv < resolved.rig->num_vbo_verts)
					slot.sanitized_vert_skins[gv] = ss.verts[v].skin;
			}
		}
	}
	QR_MeshCut_FreePiece (&init);
}

static void ApplyRestoredSlotMetadata (RagdollSlot &slot, const SavedRagdollRecord &rec)
{
	slot.active = true;
	slot.entnum = rec.entnum;
	RegisterSlotEnt (slot, rec.entnum);
	slot.disabled_part_mask = rec.disabled_part_mask;
	slot.severed_preset_cut_mask = rec.severed_preset_cut_mask;
	slot.is_severed = rec.is_severed;
	slot.limb_severed = rec.limb_severed;
	slot.weapons_extracted = rec.weapons_extracted;
	slot.sever_gen = rec.sever_gen;
	slot.post_death_damage = rec.post_death_damage;
	slot.age_sec = rec.age_sec;
	slot.last_sever_age = rec.last_sever_age;
	slot.cluster = rec.cluster;
	slot.in_liquid = rec.in_liquid;
	slot.crush_ticks = 0;
	slot.skin_eval_count = 0u;
	slot.spawn_seq = g_next_spawn_seq++;
	const uint8_t pin_st = (rec.wall_pin_state <= static_cast<uint8_t> (RagdollSlot::WallPinState::Pinned))
	                           ? rec.wall_pin_state
	                           : 0u;
	slot.wall_pin_state = static_cast<RagdollSlot::WallPinState> (pin_st);
	slot.pin_part_idx = rec.pin_part_idx;
	slot.pin_part_radius_m = rec.pin_part_radius_m;
	slot.pin_flight_sec = rec.pin_flight_sec;
	slot.pin_wall_pos_m = JPH::RVec3 (rec.pin_wall_pos_m[0], rec.pin_wall_pos_m[1], rec.pin_wall_pos_m[2]);
	slot.pin_anchor_m = JPH::RVec3 (rec.pin_anchor_m[0], rec.pin_anchor_m[1], rec.pin_anchor_m[2]);
	slot.pin_wall_normal = JPH::Vec3 (rec.pin_wall_normal[0], rec.pin_wall_normal[1], rec.pin_wall_normal[2]);
	slot.pin_dir = JPH::Vec3 (rec.pin_dir[0], rec.pin_dir[1], rec.pin_dir[2]);
	slot.pin_local_com_m = JPH::Vec3 (rec.pin_local_com_m[0], rec.pin_local_com_m[1], rec.pin_local_com_m[2]);
}

static bool IsResolvedModelValidForRagdoll (const SavedRagdollRecord &rec,
                                            const qr_physics_resolved_model_t &resolved)
{
	if (!resolved.rig || !resolved.model_key || !resolved.template_verts || !resolved.surfaces)
		return false;
	if (resolved.num_template_verts != resolved.rig->num_vbo_verts || resolved.num_surfaces == 0u)
		return false;
	if (rec.rig_num_parts != resolved.rig->num_parts || rec.entnum < 0)
		return false;
	return !rec.is_severed || ValidateCutPieceBones (rec.severed_body, resolved.rig->num_bones);
}

static void ApplyRestoredBodyVelocities (RagdollSlot &slot, const SavedRagdollRecord &rec,
                                         JPH::BodyInterface &bi)
{
	for (size_t i = 0u; i < rec.bodies.size (); i++)
	{
		const SavedRagdollBodyState &bs = rec.bodies[i];
		const JPH::Vec3 lv = IsFiniteVec3 (bs.lin_vel_m)
		                         ? JPH::Vec3 (bs.lin_vel_m[0], bs.lin_vel_m[1], bs.lin_vel_m[2])
		                         : JPH::Vec3::sZero ();
		const JPH::Vec3 av = IsFiniteVec3 (bs.ang_vel_m)
		                         ? JPH::Vec3 (bs.ang_vel_m[0], bs.ang_vel_m[1], bs.ang_vel_m[2])
		                         : JPH::Vec3::sZero ();
		bi.SetLinearAndAngularVelocity (slot.ragdoll->GetBodyID (static_cast<int> (i)), lv, av);
	}
}

static std::unique_ptr<JPH::Ragdoll> CreateRagdollInstanceForRecord (
    PhysicsWorldState &w, const SavedRagdollRecord &rec, const qr_physics_resolved_model_t &resolved,
    std::vector<int> &out_part_to_body)
{
	const bool                     use_filtered = (rec.disabled_part_mask != 0ull || rec.limb_severed);
	JPH::Ref<JPH::RagdollSettings> filtered_holder;
	JPH::RagdollSettings          *settings = nullptr;
	if (use_filtered)
	{
		filtered_holder = BuildFilteredRagdollSettings (resolved.rig, rec.total_mass_kg,
		                                                rec.disabled_part_mask, out_part_to_body);
		settings = filtered_holder.GetPtr ();
	}
	else
		settings = GetOrBuildSettings (resolved.rig, rec.total_mass_kg, out_part_to_body);
	if (!settings)
		return nullptr;

	std::unique_ptr<JPH::Ragdoll> rag (
		settings->CreateRagdoll (g_next_group_id++, static_cast<uint64_t> (rec.entnum), w.physics_system.get ()));
	if (!rag || rag->GetBodyCount () != rec.bodies.size ())
		return nullptr;
	return rag;
}

static void PopulateRestoredSlotMeshes (RagdollSlot &slot, SavedRagdollRecord &rec,
                                        const qr_physics_resolved_model_t &resolved)
{
	if (rec.is_severed)
	{
		slot.severed_body = rec.severed_body;
		rec.severed_body = {};
		InitSeveredRenderBuffers (slot);
	}
	if (!rec.limb_severed)
	{
		slot.skinned_verts.assign (resolved.template_verts, resolved.template_verts + resolved.num_template_verts);
		if (resolved.rig->is_native_md5 == 0u && !rec.is_severed)
			RepopulateRestoredClassicSkins (slot, resolved);
	}
}

static void FinalizeRestoredRagdollPhysics (RagdollSlot &slot, const SavedRagdollRecord &rec,
                                            const std::vector<JPH::Mat44> &mats, JPH::BodyInterface &bi)
{
	slot.ragdoll->SetPose (JPH::RVec3::sZero (), mats.data (), true);
	slot.ragdoll->AddToPhysicsSystem (rec.sleeping ? JPH::EActivation::DontActivate : JPH::EActivation::Activate, true);
	slot.ragdoll->ResetWarmStart ();
	if (!rec.sleeping)
		ApplyRestoredBodyVelocities (slot, rec, bi);
	if (slot.wall_pin_state == RagdollSlot::WallPinState::Pinned)
	{
		if (slot.pin_part_idx >= slot.part_to_body.size () || slot.part_to_body[slot.pin_part_idx] < 0 ||
		    !AttachSlotWallPinConstraint (slot))
			slot.wall_pin_state = RagdollSlot::WallPinState::None;
	}
	UpdateSlotSkinning (slot);
	const bool now_sleeping = !slot.ragdoll->IsActive (true);
	slot.sleeping = now_sleeping;
	slot.skinned_at_rest = now_sleeping;
}

bool RagdollInternal_RestoreFromRecord (SavedRagdollRecord &rec, const qr_physics_resolved_model_t &resolved)
{
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system || !IsResolvedModelValidForRagdoll (rec, resolved))
		return false;

	std::vector<JPH::Mat44> mats;
	if (!BuildRestoredBodyMats (rec, mats))
		return false;

	std::vector<int>              part_to_body;
	std::unique_ptr<JPH::Ragdoll> rag = CreateRagdollInstanceForRecord (w, rec, resolved, part_to_body);
	if (!rag)
		return false;

	RagdollSlot *slot = AllocateRagdollSlot (rec.entnum);
	if (!slot)
		return false;

	const SlotMeshMetaParams mp {
		resolved.rig,
		resolved.model_key,
		resolved.template_verts,
		resolved.num_template_verts,
		resolved.surfaces,
		resolved.num_surfaces,
		resolved.ref_positions_xyz,
		resolved.preset,
		rec.meat_uv_box,
		rec.skinnum,
		rec.total_mass_kg,
		rec.is_large,
		rec.allow_post_death_dismember,
	};
	AssignSlotMeshMeta (*slot, mp);
	ApplyRestoredSlotMetadata (*slot, rec);
	slot->ragdoll = std::move (rag);
	slot->part_to_body = std::move (part_to_body);
	PopulateRestoredSlotMeshes (*slot, rec, resolved);
	FinalizeRestoredRagdollPhysics (*slot, rec, mats, w.physics_system->GetBodyInterface ());
	return true;
}

void RagdollInternal_PreStepWallPins (float dt)
{
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system || dt <= 0.0f)
		return;

	JPH::BodyInterface &bi = w.physics_system->GetBodyInterface ();
	for (auto &slot : g_slots)
	{
		if (!slot.active || !slot.ragdoll || slot.wall_pin_state != RagdollSlot::WallPinState::Armed ||
		    slot.pin_part_idx >= slot.part_to_body.size ())
			continue;

		const int bi_idx = slot.part_to_body[slot.pin_part_idx];
		if (bi_idx < 0)
		{
			slot.wall_pin_state = RagdollSlot::WallPinState::None;
			continue;
		}

		slot.pin_flight_sec += dt;
		const JPH::BodyID pin_body_id = slot.ragdoll->GetBodyID (bi_idx);
		const JPH::RVec3  cur_anchor_m = bi.GetCenterOfMassTransform (pin_body_id) * slot.pin_local_com_m;
		const JPH::Vec3   to_anchor = JPH::Vec3 (slot.pin_anchor_m - cur_anchor_m);
		const float       dist_m = to_anchor.Length ();
		const float       fwd_rem = to_anchor.Dot (slot.pin_dir);
		const float       lat_dist = (to_anchor - slot.pin_dir * fwd_rem).Length ();

		if (slot.pin_flight_sec > 0.45f || lat_dist > 0.75f)
		{
			slot.wall_pin_state = RagdollSlot::WallPinState::None;
			continue;
		}
		if (dist_m <= 0.14f || (fwd_rem <= 0.04f && lat_dist <= 0.35f))
		{
			LockWallPin (slot);
			continue;
		}

		const float     speed = std::clamp (dist_m / std::max (dt, 0.04f), 6.5f, 14.0f);
		const JPH::Vec3 desired_vel = (to_anchor / dist_m) * speed;
		bi.ActivateBody (pin_body_id);
		bi.SetLinearVelocity (pin_body_id, desired_vel);
	}
}

void RagdollInternal_PostStepWallPins ()
{
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system)
		return;

	JPH::BodyInterface &bi = w.physics_system->GetBodyInterface ();
	for (auto &slot : g_slots)
	{
		if (!slot.active || !slot.ragdoll || slot.wall_pin_state != RagdollSlot::WallPinState::Armed ||
		    slot.pin_part_idx >= slot.part_to_body.size ())
			continue;

		const int bi_idx = slot.part_to_body[slot.pin_part_idx];
		if (bi_idx < 0)
		{
			slot.wall_pin_state = RagdollSlot::WallPinState::None;
			continue;
		}

		const JPH::BodyID pin_body_id = slot.ragdoll->GetBodyID (bi_idx);
		const JPH::RVec3  cur_anchor_m = bi.GetCenterOfMassTransform (pin_body_id) * slot.pin_local_com_m;
		const JPH::Vec3   to_anchor = JPH::Vec3 (slot.pin_anchor_m - cur_anchor_m);
		const float       dist_m = to_anchor.Length ();
		const float       fwd_rem = to_anchor.Dot (slot.pin_dir);
		const float       lat_dist = (to_anchor - slot.pin_dir * fwd_rem).Length ();
		if (dist_m <= 0.14f || (fwd_rem <= 0.04f && lat_dist <= 0.35f))
			LockWallPin (slot);
	}
}

void RagdollInternal_BeginSubstepContacts ()
{
	g_substep_contact_count.store (0u, std::memory_order_release);
}

void RagdollInternal_RecordEnvContact (const RagdollEnvContact &c)
{
	constexpr uint32_t kCap = static_cast<uint32_t> (kMaxSubstepContacts);
	if (g_substep_contact_count.load (std::memory_order_relaxed) >= kCap)
		return;
	const uint32_t idx = g_substep_contact_count.fetch_add (1u, std::memory_order_relaxed);
	if (idx < kCap)
		g_substep_contacts_ring[idx] = c;
}

bool IsSlotEligibleForCrushEval (const RagdollSlot &slot)
{
	return slot.active && slot.ragdoll && !slot.sleeping &&
	       slot.wall_pin_state != RagdollSlot::WallPinState::Pinned;
}

void EvaluateSingleSlotCrush (RagdollSlot &slot, std::vector<const RagdollEnvContact *> &contacts,
                              const JPH::BodyInterface &bi)
{
	if (!IsSlotEligibleForCrushEval (slot))
		return;

	const int delta = EvaluateSlotCrushDelta (slot, contacts, bi);
	if (delta > 0)
		slot.crush_ticks += delta;
	else if (slot.crush_ticks > 0)
		slot.crush_ticks--;

	if (slot.crush_ticks < 3)
		return;

	const JPH::RVec3   p = bi.GetPosition (slot.ragdoll->GetBodyID (0));
	qr_ragdoll_crush_t crush {};
	crush.entnum = slot.entnum;
	crush.pos_qu[0] = static_cast<float> (p.GetX ()) * UnitsPerMeter ();
	crush.pos_qu[1] = static_cast<float> (p.GetY ()) * UnitsPerMeter ();
	crush.pos_qu[2] = static_cast<float> (p.GetZ ()) * UnitsPerMeter ();
	crush.chunks_spawned = 0;
	if (g_dismember_enabled && !slot.surf_slices.empty ())
	{
		qr_ragdoll_impulse_t imp {};
		imp.has_impulse = 1;
		imp.is_explosion = 1;
		imp.damage = 70.0f;
		imp.hit_pos_qu[0] = crush.pos_qu[0];
		imp.hit_pos_qu[1] = crush.pos_qu[1];
		imp.hit_pos_qu[2] = crush.pos_qu[2] - 8.0f;
		crush.chunks_spawned = DismemberActiveSlotToChunks (slot, imp, 0.85f);
	}
	g_crushed_queue.push_back (crush);
	RetireSlot (slot);
}

void RagdollInternal_EvaluateCrushes ()
{
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system)
		return;

	const uint32_t raw_count = g_substep_contact_count.exchange (0u, std::memory_order_acq_rel);
	const uint32_t count = std::min (raw_count, static_cast<uint32_t> (kMaxSubstepContacts));

	for (auto &bucket : g_slot_contacts_scratch)
		bucket.clear ();
	for (uint32_t i = 0u; i < count; i++)
	{
		const RagdollEnvContact &c = g_substep_contacts_ring[i];
		const int                slot_idx = FindSlotIdxByEnt (c.entnum);
		if (slot_idx < 0 || slot_idx >= QR_MAX_ACTIVE_RAGDOLLS)
			continue;
		const RagdollSlot &slot = g_slots[static_cast<size_t> (slot_idx)];
		if (!IsSlotEligibleForCrushEval (slot))
			continue;
		g_slot_contacts_scratch[static_cast<size_t> (slot_idx)].push_back (&c);
	}

	const JPH::BodyInterface &bi = w.physics_system->GetBodyInterface ();
	for (size_t s = 0u; s < g_slots.size (); s++)
		EvaluateSingleSlotCrush (g_slots[s], g_slot_contacts_scratch[s], bi);
}

void RagdollInternal_ApplyLiquidForces (float dt)
{
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system)
		return;

	const float         dampVert = std::exp (-4.4f * dt);
	const float         dampHoriz = std::exp (-2.1f * dt);
	const float         dampAng = std::exp (-1.75f * dt);
	const float         buoyancyStep = 17.2f * dt;
	JPH::BodyInterface &bi = w.physics_system->GetBodyInterface ();

	for (const auto &slot : g_slots)
	{
		if (!slot.active || !slot.ragdoll || !slot.in_liquid || slot.sleeping)
			continue;

		const size_t n = slot.ragdoll->GetBodyCount ();
		for (size_t i = 0u; i < n; i++)
		{
			const JPH::BodyID id = slot.ragdoll->GetBodyID (static_cast<int> (i));
			if (!bi.IsActive (id))
				continue;
			const JPH::Vec3 v = bi.GetLinearVelocity (id);
			const JPH::Vec3 wvel = bi.GetAngularVelocity (id);
			const float     vz = v.GetZ ();
			const float     quadVert = 1.0f / (1.0f + 0.55f * std::fabs (vz) * dt);
			const float     horizSpeed = std::hypot (v.GetX (), v.GetY ());
			const float     quadHoriz = 1.0f / (1.0f + 0.25f * horizSpeed * dt);
			const float     linScaleH = dampHoriz * quadHoriz;
			const JPH::Vec3 nextV (v.GetX () * linScaleH, v.GetY () * linScaleH,
			                       vz * (dampVert * quadVert) + buoyancyStep);
			bi.SetLinearAndAngularVelocity (id, nextV, wvel * dampAng);
		}
	}
}

void ApplyBlastImpulseToSlot (RagdollSlot &slot, JPH::BodyInterface &bi, const JPH::Vec3 &org_m,
                              const JPH::Vec3 &p_m, float dist_m, float rad_m, float damage)
{
	slot.ragdoll->Activate (true);
	slot.sleeping = false;
	slot.skinned_at_rest = false;
	JPH::Vec3       dir = p_m - org_m;
	const float     len = dir.Length ();
	dir = (len > 1e-4f) ? (dir / len) : JPH::Vec3::sAxisZ ();
	dir.SetZ (dir.GetZ () + 0.35f);
	dir = dir.Normalized ();
	const float  falloff = std::max (0.0f, 1.0f - (dist_m / rad_m));
	const float  dv = std::clamp (1.6f + 0.03f * damage, 1.8f, 6.0f) * falloff;
	const size_t nb = slot.ragdoll->GetBodyCount ();
	for (size_t i = 0u; i < nb; i++)
		bi.AddImpulse (slot.ragdoll->GetBodyID (static_cast<int> (i)),
		               dir * (8.0f * dv * Tuning::kExplosionImpulseScale));
}

float ComputeSlotMinDistToBlast (const RagdollSlot &slot, const JPH::BodyInterface &bi, const JPH::Vec3 &org_m)
{
	float        min_dist_m = (JPH::Vec3 (bi.GetPosition (slot.ragdoll->GetBodyID (0))) - org_m).Length ();
	const size_t nb = slot.ragdoll->GetBodyCount ();
	for (size_t i = 1u; i < nb; i++)
	{
		const JPH::Vec3 bp_m (bi.GetPosition (slot.ragdoll->GetBodyID (static_cast<int> (i))));
		min_dist_m = std::min (min_dist_m, (bp_m - org_m).Length ());
	}
	return min_dist_m;
}

qr_ragdoll_impulse_t MakeBlastSeverImpulse (const qr_physics_explosion_desc_t &desc, const RagdollSlot &slot,
                                            int eff_wpn, float eff_dmg)
{
	qr_ragdoll_impulse_t imp {};
	imp.has_impulse = 1;
	imp.is_explosion = 1;
	imp.damage = eff_dmg;
	imp.weapon_class = eff_wpn;
	imp.has_quad = desc.has_quad;
	for (int k = 0; k < 3; k++)
		imp.hit_pos_qu[k] = desc.pos_qu[k];
	uint32_t seed = static_cast<uint32_t> (slot.entnum) * 747796405u;
	seed ^= static_cast<uint32_t> (std::lrintf (desc.pos_qu[0] * 13.0f)) * 277803737u;
	seed ^= static_cast<uint32_t> (std::lrintf (desc.pos_qu[1] * 17.0f)) * 1597334677u;
	seed ^= static_cast<uint32_t> (std::lrintf (slot.age_sec * 100.0)) * 2891336453u;
	imp.cut_seed = seed ? seed : 1u;
	return imp;
}

bool TryBlastSeverSlot (RagdollSlot &slot, const qr_physics_explosion_desc_t &desc, int eff_wpn, float eff_dmg,
                        qr_physics_explosion_out_t *out, int *io_retired_count)
{
	const qr_ragdoll_impulse_t imp = MakeBlastSeverImpulse (desc, slot, eff_wpn, eff_dmg);
	ProgressiveSeverOut        sout {out ? out->retired_ents : nullptr, out ? out->max_retired : 0, io_retired_count};
	if (!ProgressiveSeverActiveSlot (slot, imp, 1.05f, sout))
		return false;

	if (!sout.retired && out && out->sever_pos_qu && out->sever_count && *out->sever_count < out->max_sever_pos)
	{
		const int idx = (*out->sever_count)++;
		for (int k = 0; k < 3; k++)
			out->sever_pos_qu[idx][k] = sout.sever_pos_qu[k];
	}
	return sout.retired;
}

struct BlastEvalCtx
{
	JPH::BodyInterface        &bi;
	JPH::Vec3                  org_m;
	float                      rad_m = 0.0f;
	int                        eff_wpn = 0;
	qr_physics_explosion_out_t *out = nullptr;
	int                       *io_retired_count = nullptr;
};

void ApplyBlastToSingleSlot (RagdollSlot &slot, const qr_physics_explosion_desc_t &desc, const BlastEvalCtx &ctx)
{
	const float min_dist_m = ComputeSlotMinDistToBlast (slot, ctx.bi, ctx.org_m);
	if (min_dist_m > ctx.rad_m)
		return;

	const float falloff = std::max (0.0f, 1.0f - (min_dist_m / ctx.rad_m));
	float       eff_dmg = desc.damage * falloff;
	if (desc.has_quad != 0 && desc.damage <= 160.0f)
		eff_dmg *= 4.0f;

	if (desc.allow_dismember && g_dismember_enabled && eff_dmg >= 40.0f && min_dist_m <= 0.78f * ctx.rad_m &&
	    TryBlastSeverSlot (slot, desc, ctx.eff_wpn, eff_dmg, ctx.out, ctx.io_retired_count))
		return;

	const JPH::Vec3 cur_pelvis_m (ctx.bi.GetPosition (slot.ragdoll->GetBodyID (0)));
	ApplyBlastImpulseToSlot (slot, ctx.bi, ctx.org_m, cur_pelvis_m, min_dist_m, ctx.rad_m, desc.damage);
}

void RagdollInternal_ApplyBlast (const qr_physics_explosion_desc_t *desc, qr_physics_explosion_out_t *out,
                                 int *io_retired_count)
{
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system || !desc || desc->radius_qu <= 1.0f)
		return;

	const JPH::Vec3 org_m (desc->pos_qu[0] * MetersPerUnit (), desc->pos_qu[1] * MetersPerUnit (),
	                       desc->pos_qu[2] * MetersPerUnit ());
	const BlastEvalCtx ctx {w.physics_system->GetBodyInterface (),
	                        org_m,
	                        desc->radius_qu * MetersPerUnit (),
	                        (desc->weapon_class != 0) ? desc->weapon_class : w.config.default_explosion_weapon_class,
	                        out,
	                        io_retired_count};

	for (auto &slot : g_slots)
	{
		if (slot.active && slot.ragdoll)
			ApplyBlastToSingleSlot (slot, *desc, ctx);
	}
}

int RagdollInternal_Sweep (const float start_qu[3], const float end_qu[3], float radius_qu, int ignore_entnum,
                           int *out_entnum, float out_hit_pos_qu[3], float out_hit_normal[3], float *out_fraction)
{
	const RagdollSweepReq req {start_qu, end_qu, radius_qu, ignore_entnum};
	RagdollSweepHit       hit {};
	if (!SweepRagdollSlot (req, hit) || !hit.slot)
		return 0;

	if (out_entnum)
		*out_entnum = hit.slot->entnum;
	if (out_hit_pos_qu)
		std::copy_n (hit.hit_pos_qu, 3, out_hit_pos_qu);
	if (out_hit_normal)
		std::copy_n (hit.hit_normal, 3, out_hit_normal);
	if (out_fraction)
		*out_fraction = hit.fraction;
	return 1;
}

int RagdollInternal_Raycast (const float start_qu[3], const float end_qu[3], int *out_entnum, float out_hit_pos_qu[3])
{
	return RagdollInternal_Sweep (start_qu, end_qu, 0.0f, -1, out_entnum, out_hit_pos_qu, nullptr, nullptr);
}

JPH::Vec3 ComputeHitRayDir (const float start_qu[3], const float end_qu[3], const float hit_normal[3])
{
	const JPH::Vec3 delta_qu (end_qu[0] - start_qu[0], end_qu[1] - start_qu[1], end_qu[2] - start_qu[2]);
	JPH::Vec3       ray_dir = (delta_qu.LengthSq () >= 1e-6f)
	                              ? delta_qu.Normalized ()
	                              : JPH::Vec3 (-hit_normal[0], -hit_normal[1], -hit_normal[2]);
	return (ray_dir.LengthSq () < 1e-6f) ? JPH::Vec3::sAxisX () : ray_dir.Normalized ();
}

bool TryHitRaySeverSlot (RagdollSlot &slot, const qr_physics_hit_ray_desc_t &desc, const float hit_pos_qu[3],
                         const JPH::Vec3 &ray_dir, uint32_t hit_flags, qr_physics_hit_ray_out_t *out,
                         bool &out_retired_now)
{
	out_retired_now = false;
	const bool is_heavy = (hit_flags & QR_PHYSICS_HIT_HEAVY_SEVER) != 0u;

	qr_ragdoll_impulse_t imp {};
	imp.has_impulse = 1;
	imp.is_direct_hit = 1;
	imp.is_explosion = ((hit_flags & QR_PHYSICS_HIT_EXPLOSION) != 0u) ? 1 : 0;
	imp.weapon_class = desc.weapon_class;
	imp.has_quad = desc.has_quad;
	imp.damage = is_heavy ? desc.damage : slot.post_death_damage;
	imp.cut_seed = desc.cut_seed ? desc.cut_seed : 1u;
	std::copy_n (hit_pos_qu, 3, imp.hit_pos_qu);
	imp.hit_dir[0] = ray_dir.GetX ();
	imp.hit_dir[1] = ray_dir.GetY ();
	imp.hit_dir[2] = ray_dir.GetZ ();

	int                 retired = 0;
	ProgressiveSeverOut sout {out ? out->retired_ents : nullptr, out ? out->max_retired : 0, &retired};
	if (!ProgressiveSeverActiveSlot (slot, imp, 1.0f, sout))
	{
		if (!is_heavy)
			slot.post_death_damage = std::min (slot.post_death_damage, 40.0f);
		return false;
	}
	slot.post_death_damage = 0.0f;
	if (out && out->severed)
		*out->severed = 1;
	if (out && out->retired_count)
		*out->retired_count = retired;
	out_retired_now = sout.retired;
	return true;
}

void ApplyHitRayPushImpulse (RagdollSlot &slot, JPH::BodyInterface &bi, const JPH::BodyID &target_id,
                             const float hit_pos_qu[3], const JPH::Vec3 &ray_dir, float damage, int weapon_class)
{
	const JPH::RVec3 hp_m (hit_pos_qu[0] * MetersPerUnit (), hit_pos_qu[1] * MetersPerUnit (),
	                       hit_pos_qu[2] * MetersPerUnit ());
	const float      mass_scale = std::clamp (75.0f / std::max (slot.total_mass_kg, 35.0f), 0.55f, 1.35f);
	const float      dv =
	    std::clamp (0.65f + 0.055f * damage, 0.8f, 6.2f) * mass_scale * WeaponImpulseScale (weapon_class);
	JPH::Vec3 push = ray_dir;
	push.SetZ (push.GetZ () + 0.22f);
	push = push.Normalized ();
	const float total_j = slot.total_mass_kg * dv;
	bi.AddImpulse (target_id, push * (0.45f * total_j), hp_m);
	const size_t nb = slot.ragdoll->GetBodyCount ();
	for (size_t i = 0u; i < nb; i++)
		bi.AddImpulse (slot.ragdoll->GetBodyID (static_cast<int> (i)),
		               push * ((0.55f * total_j) / static_cast<float> (std::max<size_t> (1u, nb))));
}

void InitHitRayOutputs (qr_physics_hit_ray_out_t *out)
{
	if (!out)
		return;
	if (out->hit_entnum)
		*out->hit_entnum = 0;
	if (out->retired_count)
		*out->retired_count = 0;
	if (out->severed)
		*out->severed = 0;
}

void PublishHitRaySlotInfo (const RagdollSlot &slot, const RagdollSweepHit &hit, qr_physics_hit_ray_out_t *out)
{
	if (!out)
		return;
	if (out->hit_entnum)
		*out->hit_entnum = slot.entnum;
	if (out->hit_pos_qu)
		std::copy_n (hit.hit_pos_qu, 3, out->hit_pos_qu);
}

bool MaybeSeverHitRaySlot (RagdollSlot &slot, const qr_physics_hit_ray_desc_t &desc, const RagdollSweepHit &hit,
                           const JPH::Vec3 &ray_dir, qr_physics_hit_ray_out_t *out, bool &out_retired_now)
{
	out_retired_now = false;
	const uint32_t hit_flags = EvalHitFlags (desc.weapon_class, desc.damage, desc.has_quad);
	const bool     is_heavy = (hit_flags & QR_PHYSICS_HIT_HEAVY_SEVER) != 0u;
	constexpr float kAccumSeverThreshold = 20.0f;
	if (!is_heavy)
		slot.post_death_damage += std::max (0.0f, desc.damage);
	const bool try_sever =
	    (is_heavy || slot.post_death_damage >= kAccumSeverThreshold) && desc.allow_dismember && g_dismember_enabled;
	if (!try_sever)
		return false;
	return TryHitRaySeverSlot (slot, desc, hit.hit_pos_qu, ray_dir, hit_flags, out, out_retired_now);
}

int RagdollInternal_ApplyHitRay (const qr_physics_hit_ray_desc_t *desc, qr_physics_hit_ray_out_t *out)
{
	InitHitRayOutputs (out);
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system || !desc)
		return 0;

	const RagdollSweepReq req {desc->start_qu, desc->end_qu, desc->radius_qu, desc->ignore_entnum};
	RagdollSweepHit       hit {};
	if (!SweepRagdollSlot (req, hit) || !hit.slot)
		return 0;

	RagdollSlot *slot = hit.slot;
	PublishHitRaySlotInfo (*slot, hit, out);

	const JPH::Vec3 ray_dir = ComputeHitRayDir (desc->start_qu, desc->end_qu, hit.hit_normal);
	bool            retired_now = false;
	const bool      rebuilt_ragdoll = MaybeSeverHitRaySlot (*slot, *desc, hit, ray_dir, out, retired_now);
	if (retired_now || !slot->active || !slot->ragdoll)
		return 1;

	JPH::BodyInterface &bi = w.physics_system->GetBodyInterface ();
	slot->ragdoll->Activate (true);
	slot->sleeping = false;
	slot->skinned_at_rest = false;

	const bool        use_hit_body = !rebuilt_ragdoll && bi.IsAdded (hit.body_id);
	const JPH::BodyID target_id = use_hit_body ? hit.body_id : slot->ragdoll->GetBodyID (0);
	ApplyHitRayPushImpulse (*slot, bi, target_id, hit.hit_pos_qu, ray_dir, desc->damage, desc->weapon_class);
	return 1;
}

uint32_t RagdollInternal_CountActive (uint32_t *out_awake, uint32_t *out_sleeping)
{
	uint32_t total = 0u, awake = 0u, sleep = 0u;
	for (const auto &slot : g_slots)
	{
		if (!slot.active)
			continue;
		total++;
		if (slot.sleeping)
			sleep++;
		else
			awake++;
	}
	if (out_awake)
		*out_awake = awake;
	if (out_sleeping)
		*out_sleeping = sleep;
	return total;
}

void RagdollInternal_WakeInBox (const JPH::AABox &box)
{
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system)
		return;

	const JPH::BodyLockInterface &bli = w.physics_system->GetBodyLockInterface ();
	for (auto &slot : g_slots)
	{
		if (!slot.active || !slot.ragdoll)
			continue;

		bool         touches = false;
		const size_t nb = slot.ragdoll->GetBodyCount ();
		for (size_t i = 0u; i < nb; i++)
		{
			const JPH::BodyID bid = slot.ragdoll->GetBodyID (static_cast<int> (i));
			if (bid.IsInvalid ())
				continue;
			JPH::BodyLockRead lock (bli, bid);
			if (lock.Succeeded () && lock.GetBody ().GetWorldSpaceBounds ().Overlaps (box))
			{
				touches = true;
				break;
			}
		}
		if (touches)
		{
			slot.ragdoll->Activate (true);
			slot.sleeping = false;
			slot.skinned_at_rest = false;
		}
	}
}

void CollectSingleRagdollBodyCollider (const RagdollSlot &slot, size_t body_index, const JPH::BodyLockInterface &bli,
                                       DebugColliderCollector &out)
{
	const JPH::BodyID bid = slot.ragdoll->GetBodyID (static_cast<int> (body_index));
	if (bid.IsInvalid ())
		return;
	JPH::BodyLockRead lock (bli, bid);
	if (!lock.Succeeded ())
		return;

	const JPH::Body  &body = lock.GetBody ();
	const float       upm = UnitsPerMeter ();
	JPH::RVec3        world_pos = body.GetPosition ();
	JPH::Quat         world_rot = body.GetRotation ();
	const JPH::Shape *leaf_shape = body.GetShape ();
	if (leaf_shape && leaf_shape->GetSubType () == JPH::EShapeSubType::RotatedTranslated)
	{
		const auto *rt = static_cast<const JPH::RotatedTranslatedShape *> (leaf_shape);
		world_pos = world_pos + world_rot * rt->GetPosition ();
		world_rot = (world_rot * rt->GetRotation ()).Normalized ();
		leaf_shape = rt->GetInnerShape ();
	}

	qr_physics_debug_collider_t desc {};
	desc.category = QR_PHYS_DEBUG_CAT_RAGDOLL_PART;
	if (slot.sleeping)
		desc.flags |= QR_PHYS_DEBUG_FLAG_SLEEPING;
	if (slot.wall_pin_state == RagdollSlot::WallPinState::Pinned)
		desc.flags |= QR_PHYS_DEBUG_FLAG_WALL_PINNED;
	desc.source_id = (static_cast<uint64_t> (static_cast<uint32_t> (slot.entnum)) << 16) |
	                 static_cast<uint64_t> (body_index & 0xFFFFu);
	DebugCollector_SetBoundsFromAABox (body.GetWorldSpaceBounds (), upm, desc);
	desc.pos_qu[0] = static_cast<float> (world_pos.GetX ()) * upm;
	desc.pos_qu[1] = static_cast<float> (world_pos.GetY ()) * upm;
	desc.pos_qu[2] = static_cast<float> (world_pos.GetZ ()) * upm;
	desc.rot_quat[0] = world_rot.GetX ();
	desc.rot_quat[1] = world_rot.GetY ();
	desc.rot_quat[2] = world_rot.GetZ ();
	desc.rot_quat[3] = world_rot.GetW ();

	if (leaf_shape && leaf_shape->GetSubType () == JPH::EShapeSubType::Capsule)
	{
		const auto *cap = static_cast<const JPH::CapsuleShape *> (leaf_shape);
		desc.shape_type = QR_PHYS_DEBUG_SHAPE_CAPSULE;
		desc.radius_qu = cap->GetRadius () * upm;
		desc.half_height_qu = cap->GetHalfHeightOfCylinder () * upm;
	}
	else if (leaf_shape && leaf_shape->GetSubType () == JPH::EShapeSubType::Sphere)
	{
		const auto *sph = static_cast<const JPH::SphereShape *> (leaf_shape);
		desc.shape_type = QR_PHYS_DEBUG_SHAPE_SPHERE;
		desc.radius_qu = sph->GetRadius () * upm;
	}
	else
	{
		desc.shape_type = QR_PHYS_DEBUG_SHAPE_AABB;
		for (int a = 0; a < 3; a++)
			desc.half_extents_qu[a] = 0.5f * (desc.bounds_max_qu[a] - desc.bounds_min_qu[a]);
	}
	DebugCollector_AddCollider (out, desc);
}

void RagdollInternal_CollectDebugColliders (DebugColliderCollector &out)
{
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system)
		return;

	const JPH::BodyLockInterface &bli = w.physics_system->GetBodyLockInterface ();
	for (const auto &slot : g_slots)
	{
		if (!slot.active || !slot.ragdoll)
			continue;
		const size_t nb = slot.ragdoll->GetBodyCount ();
		for (size_t i = 0u; i < nb; i++)
			CollectSingleRagdollBodyCollider (slot, i, bli, out);
	}
}

struct SpawnMeshBuildState
{
	qr_cut_piece_t body {};
	uint64_t       disabled_mask = 0ull;
	bool           has_cut_mesh = false;
	bool           limb_severed = false;
};

struct SpawnMatsCtx
{
	const std::vector<float> &wm;
	const std::vector<float> &sm;
	const float              *base_vel_qu = nullptr;
};

void ExtractPresetSpawnWeapons (const qr_ragdoll_spawn_desc_t &desc, RagdollSlot &slot, qr_cut_piece_t &init,
                                const float *sm12, const float base_vel_qu[3], int &io_body_mod)
{
	std::array<qr_cut_piece_t, 4> weapons {};
	int                           preset_mod = 0;
	const int w_count = QR_MeshCut_ApplyPresetWeapons (desc.rig, desc.preset, &init, slot.meat_uv_box, weapons.data (),
	                                                   4u, &preset_mod);
	if (preset_mod != 0)
		io_body_mod = 1;
	const ChunkPieceListReq wlist {weapons.data (), w_count,          sm12,         desc.rig->num_bones,
	                               desc.model_key,  desc.skinnum,     4.5f,         base_vel_qu,
	                               desc.impulse,    desc.impulse_scale, true};
	SpawnChunkPiecesList (wlist);
	QR_MeshCut_FreePieces (weapons.data (), static_cast<uint32_t> (w_count));
}

void RecordSanitizedVertSkins (const qr_ragdoll_spawn_desc_t &desc, RagdollSlot &slot, const qr_cut_piece_t &init,
                               int body_mod)
{
	const qr_rig_t &rig = *desc.rig;
	if (body_mod != 0 || desc.sever_closest_limb > 0 || !rig.vert_skins || rig.num_vbo_verts == 0u)
		return;
	slot.sanitized_vert_skins.assign (rig.vert_skins, rig.vert_skins + rig.num_vbo_verts);
	for (uint32_t s = 0u; s < init.num_surfaces && s < desc.num_surfaces; s++)
	{
		const uint32_t          fv = desc.surfaces[s].first_vert;
		const qr_cut_surface_t &ss = init.surfaces[s];
		for (uint32_t v = 0u; v < ss.num_verts; v++)
		{
			const uint32_t gv = fv + v;
			if (gv < rig.num_vbo_verts)
				slot.sanitized_vert_skins[gv] = ss.verts[v].skin;
		}
	}
}

bool TrySeverSpawnLimb (RagdollSlot &slot, const qr_ragdoll_spawn_desc_t &desc, qr_cut_piece_t &init,
                        const SpawnMatsCtx &mats, SpawnMeshBuildState &out_state)
{
	const CutLimbsReq creq {desc.rig,
	                        desc.preset,
	                        mats.wm.data (),
	                        mats.sm.data (),
	                        desc.impulse,
	                        desc.impulse_scale,
	                        desc.model_key,
	                        desc.skinnum,
	                        mats.base_vel_qu,
	                        slot.meat_uv_box,
	                        desc.sever_closest_limb,
	                        0ull,
	                        0ull,
	                        true,
	                        true};
	CutLimbsRes       cres {};
	if (!CutSlotClosestLimbsMasked (creq, init, cres))
		return false;

	QR_MeshCut_FreePiece (&init);
	out_state.disabled_mask = cres.disabled_part_mask | cres.exhausted_part_mask;
	slot.severed_preset_cut_mask = cres.severed_preset_cut_mask | cres.exhausted_preset_cut_mask;
	slot.weapons_extracted = true;
	out_state.body = cres.body;
	out_state.has_cut_mesh = true;
	out_state.limb_severed = true;
	return true;
}

void QueryPresetWeaponSpawnMode (const qr_ragdoll_spawn_desc_t &desc, bool &out_has_weapons, bool &out_preset_handles_sever)
{
	const bool classic_preset = (desc.rig && desc.rig->is_native_md5 == 0u && desc.preset != nullptr);
	out_has_weapons = classic_preset && QR_DismemberPresets_HasKind (desc.preset, QR_CUT_KIND_WEAPON);
	out_preset_handles_sever =
	    classic_preset && (desc.sever_closest_limb > 0) && QR_DismemberPresets_HasKind (desc.preset, QR_CUT_KIND_LIMB);
}

void FinalizeUnseveredSpawnMesh (RagdollSlot &slot, qr_cut_piece_t &init, int body_mod, SpawnMeshBuildState &out_state)
{
	slot.weapons_extracted = true;
	if (body_mod != 0)
	{
		out_state.body = init;
		out_state.has_cut_mesh = true;
	}
	else
		QR_MeshCut_FreePiece (&init);
}

void PrepareSpawnMeshState (RagdollSlot &slot, const qr_ragdoll_spawn_desc_t &desc, SpawnMeshBuildState &out_state)
{
	out_state = {};
	slot.sanitized_vert_skins.clear ();
	slot.severed_preset_cut_mask = 0ull;
	slot.weapons_extracted = false;

	qr_cut_mesh_in_t cin {};
	qr_cut_piece_t   init {};
	if (!desc.surfaces || desc.num_surfaces == 0u || !TryBuildSlotCutInput (slot, cin) ||
	    !QR_MeshCut_BuildInitialPiece (&cin, &init))
		return;

	const qr_rig_t    &rig = *desc.rig;
	std::vector<float> wm (rig.num_bones * 12u, 0.0f), sm (rig.num_bones * 12u, 0.0f);
	RagdollInternal_EvalPoseSkinMats (rig, desc.pose1, desc.pose2, desc.blend, desc.curr_entity_mat12, wm.data (),
	                                  sm.data ());

	float base_vel_qu[3] {};
	ComputeSpawnBaseVelQu (desc, base_vel_qu);
	const WeaponSpawnCtx wctx {desc.rig,    sm.data (),     desc.model_key, desc.skinnum,
	                           base_vel_qu, &desc.impulse, desc.impulse_scale};
	int                  body_mod = SpawnExtractedWeaponsForBody (wctx, init);

	bool has_preset_weapons = false;
	bool preset_handles_sever = false;
	QueryPresetWeaponSpawnMode (desc, has_preset_weapons, preset_handles_sever);
	if (has_preset_weapons && !preset_handles_sever)
		ExtractPresetSpawnWeapons (desc, slot, init, sm.data (), base_vel_qu, body_mod);

	if (rig.is_native_md5 == 0u)
	{
		QR_MeshCut_SanitizeClassicBodyWeights (desc.rig, &init);
		RecordSanitizedVertSkins (desc, slot, init, body_mod);
	}

	if (desc.sever_closest_limb > 0)
	{
		if (TrySeverSpawnLimb (slot, desc, init, SpawnMatsCtx {wm, sm, base_vel_qu}, out_state))
			return;
		if (has_preset_weapons && preset_handles_sever)
			ExtractPresetSpawnWeapons (desc, slot, init, sm.data (), base_vel_qu, body_mod);
	}
	FinalizeUnseveredSpawnMesh (slot, init, body_mod, out_state);
}

void DisableSeverIfWallPinCandidate (qr_ragdoll_spawn_desc_t &spawn_desc, bool is_large)
{
	if (spawn_desc.sever_closest_limb <= 0 || !IsWallPinEligibleSpawn (spawn_desc, is_large))
		return;
	JPH::Vec3 pin_dir;
	if (!ExtractPinFlightDir (spawn_desc, pin_dir))
		return;
	const JPH::RVec3 hit_m (spawn_desc.impulse.hit_pos_qu[0] * MetersPerUnit (),
	                        spawn_desc.impulse.hit_pos_qu[1] * MetersPerUnit (),
	                        spawn_desc.impulse.hit_pos_qu[2] * MetersPerUnit ());
	JPH::RVec3 wall_pos_m;
	JPH::Vec3  wall_n;
	if (RaycastStaticWallForPin (hit_m, pin_dir, wall_pos_m, wall_n))
		spawn_desc.sever_closest_limb = 0;
}

std::unique_ptr<JPH::Ragdoll> CreateSpawnRagdollInstance (const qr_ragdoll_spawn_desc_t &spawn_desc,
                                                          PhysicsWorldState &w, uint64_t disabled_mask,
                                                          bool limb_severed, std::vector<int> &part_to_body)
{
	JPH::Ref<JPH::RagdollSettings> filtered_holder;
	JPH::RagdollSettings          *settings = nullptr;
	if (limb_severed)
	{
		filtered_holder =
		    BuildFilteredRagdollSettings (spawn_desc.rig, spawn_desc.total_mass_kg, disabled_mask, part_to_body);
		settings = filtered_holder.GetPtr ();
	}
	else
		settings = GetOrBuildSettings (spawn_desc.rig, spawn_desc.total_mass_kg, part_to_body);
	if (!settings)
		return nullptr;

	return std::unique_ptr<JPH::Ragdoll> (settings->CreateRagdoll (
	    g_next_group_id++, static_cast<uint64_t> (spawn_desc.entnum), w.physics_system.get ()));
}

void InitSpawnedSlotState (RagdollSlot &slot, const qr_ragdoll_spawn_desc_t &desc, std::unique_ptr<JPH::Ragdoll> rag,
                           std::vector<int> part_to_body, const SpawnMeshBuildState &mesh_state)
{
	slot.active = true;
	slot.entnum = desc.entnum;
	RegisterSlotEnt (slot, desc.entnum);
	slot.model_key = desc.model_key;
	slot.rig = desc.rig;
	slot.ragdoll = std::move (rag);
	slot.part_to_body = std::move (part_to_body);
	slot.disabled_part_mask = mesh_state.disabled_mask;
	slot.is_severed = mesh_state.has_cut_mesh;
	slot.limb_severed = mesh_state.limb_severed;
	slot.severed_body = mesh_state.body;
	if (mesh_state.has_cut_mesh)
		InitSeveredRenderBuffers (slot);
	if (!mesh_state.limb_severed)
		slot.skinned_verts.assign (desc.template_verts, desc.template_verts + desc.num_template_verts);

	slot.cluster = 0;
	slot.in_liquid = 0;
	slot.sleeping = false;
	slot.skinned_at_rest = false;
	slot.crush_ticks = 0;
	slot.skin_eval_count = 0u;
	slot.spawn_seq = g_next_spawn_seq++;
	slot.age_sec = 0.0;
	slot.last_sever_age = -10.0;
	slot.sever_gen = 0u;
	slot.post_death_damage = 0.0f;

	ApplyInitialPoseAndVelocities (slot, desc, desc.total_mass_kg);
	UpdateSlotSkinning (slot);
}

} // namespace qr_phys

extern "C" {

int QR_PhysicsCore_SpawnRagdoll (const qr_ragdoll_spawn_desc_t *desc)
{
	using namespace qr_phys;
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system || !desc || !desc->rig || !desc->template_verts ||
	    desc->num_template_verts != desc->rig->num_vbo_verts)
		return 0;

	RagdollSlot *slot = AllocateRagdollSlot (desc->entnum);
	if (!slot)
		return 0;

	SaveSlotMeshMeta (*slot, *desc);
	qr_ragdoll_spawn_desc_t spawn_desc = *desc;
	DisableSeverIfWallPinCandidate (spawn_desc, slot->is_large);

	SpawnMeshBuildState mesh_state;
	PrepareSpawnMeshState (*slot, spawn_desc, mesh_state);

	std::vector<int>              part_to_body;
	std::unique_ptr<JPH::Ragdoll> rag = CreateSpawnRagdollInstance (
	    spawn_desc, w, mesh_state.disabled_mask, mesh_state.limb_severed, part_to_body);
	if (!rag)
	{
		QR_MeshCut_FreePiece (&mesh_state.body);
		RetireSlot (*slot);
		return 0;
	}

	InitSpawnedSlotState (*slot, spawn_desc, std::move (rag), std::move (part_to_body), mesh_state);
	return 1;
}

void QR_PhysicsCore_RetireRagdoll (int entnum)
{
	using namespace qr_phys;
	if (RagdollSlot *slot = FindSlotByEnt (entnum))
		RetireSlot (*slot);
}

void QR_PhysicsCore_SetRagdollLiquid (int entnum, int in_liquid)
{
	using namespace qr_phys;
	if (RagdollSlot *slot = FindSlotByEnt (entnum))
		slot->in_liquid = in_liquid ? 1 : 0;
}

void QR_PhysicsCore_SetRagdollCluster (int entnum, int cluster)
{
	using namespace qr_phys;
	if (RagdollSlot *slot = FindSlotByEnt (entnum))
	{
		if (slot->cluster != cluster)
		{
			slot->cluster = cluster;
			if (!slot->sleeping)
				slot->skinned_at_rest = false;
		}
	}
}

static void EnforceActiveRagdollLimit (uint32_t limit)
{
	using namespace qr_phys;
	while (RagdollInternal_CountActive (nullptr, nullptr) > limit)
	{
		RagdollSlot *victim = PickVictimSlotToRetire ();
		if (!victim)
			break;
		RetireSlot (*victim);
	}
}

void QR_PhysicsCore_UpdateRagdollsSkinning (int max_active_limit)
{
	using namespace qr_phys;
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system)
		return;

	const uint32_t limit = static_cast<uint32_t> (std::clamp (max_active_limit, 1, QR_MAX_ACTIVE_RAGDOLLS));
	EnforceActiveRagdollLimit (limit);

	std::array<size_t, QR_MAX_ACTIVE_RAGDOLLS> dirty_indices {};
	const size_t                               dirty_count = CollectDirtyRagdollSlots (dirty_indices);
	if (dirty_count == 0u)
		return;

	if (dirty_count >= 2u && w.job_system != nullptr && w.job_system->GetMaxConcurrency () > 1)
	{
		DispatchParallelRagdollSkinning (*w.job_system, dirty_indices, dirty_count);
		return;
	}
	for (size_t i = 0u; i < dirty_count; i++)
		UpdateSlotSkinning (g_slots[dirty_indices[i]]);
}

void QR_PhysicsCore_SetDismemberEnabled (int enabled)
{
	qr_phys::g_dismember_enabled = (enabled != 0);
}

int QR_PhysicsCore_GetRagdollRender (int entnum, const void *model_key, qr_ragdoll_render_t *out_render)
{
	using namespace qr_phys;
	const RagdollSlot *slot = FindSlotByEnt (entnum);
	if (!slot || !slot->active || slot->model_key != model_key || (!slot->is_severed && slot->skinned_verts.empty ()))
		return 0;

	if (out_render)
	{
		out_render->active = 1;
		out_render->model_key = slot->model_key;
		const bool expose_full = !slot->limb_severed && !slot->skinned_verts.empty ();
		out_render->vertices = expose_full ? slot->skinned_verts.data () : nullptr;
		out_render->num_vertices = expose_full ? static_cast<uint32_t> (slot->skinned_verts.size ()) : 0u;
		out_render->transform = slot->render_transform;
		out_render->pelvis_world_qu[0] = slot->pelvis_world_qu[0];
		out_render->pelvis_world_qu[1] = slot->pelvis_world_qu[1];
		out_render->pelvis_world_qu[2] = slot->pelvis_world_qu[2];
		out_render->cluster = slot->cluster;
		out_render->sleeping = slot->sleeping ? 1 : 0;
		out_render->is_severed = slot->is_severed ? 1 : 0;
		out_render->limb_severed = slot->limb_severed ? 1 : 0;
		out_render->sever_gen = slot->sever_gen;
		out_render->skin_eval_count = slot->skin_eval_count;
	}
	return 1;
}

int QR_PhysicsCore_GetSeveredRagdollSurface (int entnum, const void *model_key, uint32_t surf_idx,
                                             qr_chunk_surf_render_t *out_surf)
{
	using namespace qr_phys;
	const RagdollSlot *slot = FindSlotByEnt (entnum);
	if (!slot || !slot->active || !slot->is_severed || slot->model_key != model_key ||
	    surf_idx >= slot->severed_surf_views.size ())
		return 0;
	if (out_surf)
		*out_surf = slot->severed_surf_views[surf_idx];
	return 1;
}

uint32_t QR_PhysicsCore_GetSeveredRagdollSurfaceCount (int entnum, const void *model_key)
{
	using namespace qr_phys;
	const RagdollSlot *slot = FindSlotByEnt (entnum);
	if (!slot || !slot->active || !slot->is_severed || slot->model_key != model_key)
		return 0u;
	return static_cast<uint32_t> (slot->severed_surf_views.size ());
}

int QR_PhysicsCore_GetSeveredRagdollCap (int entnum, const void *model_key, qr_chunk_surf_render_t *out_cap)
{
	using namespace qr_phys;
	const RagdollSlot *slot = FindSlotByEnt (entnum);
	if (!slot || !slot->active || !slot->is_severed || slot->model_key != model_key ||
	    slot->severed_cap_view.num_indices == 0u)
		return 0;
	if (out_cap)
		*out_cap = slot->severed_cap_view;
	return 1;
}

int QR_PhysicsCore_GetRagdollPartWorldPos (int entnum, uint32_t part_idx, float out_pos_qu[3])
{
	using namespace qr_phys;
	const RagdollSlot *slot = FindSlotByEnt (entnum);
	if (!slot || !slot->active || !slot->ragdoll || !slot->rig || part_idx >= slot->rig->num_parts)
		return 0;
	int bi_idx = slot->part_to_body[part_idx];
	if (bi_idx < 0)
		bi_idx = 0;

	const JPH::RVec3 p = GetWorldState ().physics_system->GetBodyInterface ().GetPosition (
		slot->ragdoll->GetBodyID (bi_idx));
	if (out_pos_qu)
	{
		out_pos_qu[0] = static_cast<float> (p.GetX ()) * UnitsPerMeter ();
		out_pos_qu[1] = static_cast<float> (p.GetY ()) * UnitsPerMeter ();
		out_pos_qu[2] = static_cast<float> (p.GetZ ()) * UnitsPerMeter ();
	}
	return 1;
}

void QR_PhysicsCore_WakeRagdollsInBox (const float mins_qu[3], const float maxs_qu[3])
{
	using namespace qr_phys;
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system || !mins_qu || !maxs_qu)
		return;

	const JPH::AABox box (JPH::Vec3 (mins_qu[0] * MetersPerUnit (),
	                                 mins_qu[1] * MetersPerUnit (),
	                                 mins_qu[2] * MetersPerUnit ()),
	                      JPH::Vec3 (maxs_qu[0] * MetersPerUnit (),
	                                 maxs_qu[1] * MetersPerUnit (),
	                                 maxs_qu[2] * MetersPerUnit ()));
	JPH::SpecifiedBroadPhaseLayerFilter bp (BroadPhaseLayers::MOVING);
	class RagdollOrChunkLayerFilter final : public JPH::ObjectLayerFilter
	{
	public:
		bool ShouldCollide (JPH::ObjectLayer inLayer) const override
		{
			return inLayer == Layers::RAGDOLL || inLayer == Layers::CHUNKS;
		}
	};
	RagdollOrChunkLayerFilter obj;
	w.physics_system->GetBodyInterface ().ActivateBodiesInAABox (box, bp, obj);
	RagdollInternal_WakeInBox (box);
}

int QR_PhysicsCore_PopCrushedRagdoll (qr_ragdoll_crush_t *out_crush)
{
	using namespace qr_phys;
	if (g_crushed_queue.empty ())
		return 0;

	const qr_ragdoll_crush_t front = g_crushed_queue.front ();
	g_crushed_queue.erase (g_crushed_queue.begin ());
	if (out_crush)
		*out_crush = front;
	return 1;
}

int QR_PhysicsCore_PopWallPinEvent (qr_wall_pin_event_t *out_event)
{
	using namespace qr_phys;
	if (g_wall_pin_events.empty ())
		return 0;

	const qr_wall_pin_event_t front = g_wall_pin_events.front ();
	g_wall_pin_events.erase (g_wall_pin_events.begin ());
	if (out_event)
		*out_event = front;
	return 1;
}

int QR_PhysicsCore_IsRagdollWallPinned (int entnum)
{
	using namespace qr_phys;
	const RagdollSlot *slot = FindSlotByEnt (entnum);
	return (slot && slot->active && slot->wall_pin_state == RagdollSlot::WallPinState::Pinned) ? 1 : 0;
}

int QR_PhysicsCore_GetRagdollWallPinState (int entnum, int *out_pinned, uint32_t *out_part_idx,
                                            float out_anchor_qu[3])
{
	using namespace qr_phys;
	const RagdollSlot *slot = FindSlotByEnt (entnum);
	const bool         pinned = (slot && slot->active && slot->wall_pin_state == RagdollSlot::WallPinState::Pinned);
	if (out_pinned)
		*out_pinned = pinned ? 1 : 0;
	if (!pinned)
		return 0;

	if (out_part_idx)
		*out_part_idx = slot->pin_part_idx;
	if (out_anchor_qu)
	{
		out_anchor_qu[0] = static_cast<float> (slot->pin_anchor_m.GetX ()) * UnitsPerMeter ();
		out_anchor_qu[1] = static_cast<float> (slot->pin_anchor_m.GetY ()) * UnitsPerMeter ();
		out_anchor_qu[2] = static_cast<float> (slot->pin_anchor_m.GetZ ()) * UnitsPerMeter ();
	}
	return 1;
}

int QR_PhysicsCore_HasActiveRagdolls (void)
{
	using namespace qr_phys;
	return (RagdollInternal_CountActive (nullptr, nullptr) > 0u) ? 1 : 0;
}

int QR_PhysicsCore_RaycastRagdolls (const float start_qu[3], const float end_qu[3], int *out_entnum,
                                     float out_hit_pos_qu[3])
{
	return qr_phys::RagdollInternal_Raycast (start_qu, end_qu, out_entnum, out_hit_pos_qu);
}

int QR_PhysicsCore_SweepRagdolls (const float start_qu[3], const float end_qu[3], float radius_qu, int ignore_entnum,
                                   int *out_entnum, float out_hit_pos_qu[3], float out_hit_normal[3],
                                   float *out_fraction)
{
	return qr_phys::RagdollInternal_Sweep (start_qu, end_qu, radius_qu, ignore_entnum, out_entnum, out_hit_pos_qu,
	                                       out_hit_normal, out_fraction);
}

int QR_PhysicsCore_ApplyHitRay (const qr_physics_hit_ray_desc_t *desc, qr_physics_hit_ray_out_t *out)
{
	return qr_phys::RagdollInternal_ApplyHitRay (desc, out);
}

} // extern "C"
