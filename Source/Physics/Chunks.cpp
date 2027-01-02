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

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <deque>
#include <unordered_map>
#include <vector>

namespace qr_phys
{

namespace
{

constexpr size_t kMaxFrozenChunks = 4096u;
constexpr size_t kMaxChunkImpactQueue = 32u;

struct ChunkSlot
{
	bool                                active = false;
	JPH::BodyID                         body_id;
	const void                         *model_key = nullptr;
	int                                 skinnum = 0;
	std::vector<std::vector<QrVertex>>  surf_verts;
	std::vector<std::vector<uint32_t>>  surf_indices;
	std::vector<QrVertex>               cap_verts;
	std::vector<uint32_t>               cap_indices;
	std::vector<qr_chunk_surf_render_t> surf_views;
	qr_chunk_surf_render_t              cap_view {};
	QrTransform                         render_transform {};
	float                               prev_pos_qu[3] {};
	float                               curr_pos_qu[3] {};
	double                              age_sec = 0.0;
	double                              last_impact_sound_age = -10.0;
	int                                 impact_sound_count = 0;
	float                               settle_sec = 0.0f;
	bool                                sleeping = false;
	bool                                synced_at_rest = false;
	int                                 in_liquid = 0;
	int                                 cluster = 0;
	bool                                is_weapon_prop = false;
	bool                                is_heavy_remnant = false;
	JPH::RefConst<JPH::Shape>           shape;
	float                               mass_kg = 5.0f;
	float                               mover_hold_sec = 0.0f;
	uint64_t                            last_wake_gen = 0u;
	uint64_t                            spawn_seq = 0u;
};

struct FrozenChunk
{
	uint32_t                            unique_slot_id = 0u;
	const void                         *model_key = nullptr;
	int                                 skinnum = 0;
	std::vector<std::vector<QrVertex>>  surf_verts;
	std::vector<std::vector<uint32_t>>  surf_indices;
	std::vector<QrVertex>               cap_verts;
	std::vector<uint32_t>               cap_indices;
	std::vector<qr_chunk_surf_render_t> surf_views;
	qr_chunk_surf_render_t              cap_view {};
	QrTransform                         render_transform {};
	float                               pos_qu[3] {};
	JPH::RVec3                          pos_m = JPH::RVec3::sZero ();
	JPH::Quat                           rot = JPH::Quat::sIdentity ();
	JPH::RefConst<JPH::Shape>           shape;
	JPH::AABox                          world_bounds_m;
	float                               mass_kg = 5.0f;
	int                                 cluster = 0;
	bool                                is_weapon_prop = false;
	bool                                is_heavy_remnant = false;
	bool                                allow_static_promote = true;
	bool                                promoted_to_static = false;
	bool                                wall_pinned = false;
};

constexpr float  kFrozenGridCellMeters = 1.0f;
constexpr size_t kMaxFrozenCellsPerChunk = 64u;
constexpr size_t kMaxFrozenCellsPerQuery = 512u;

struct FrozenCellKey
{
	int32_t x = 0;
	int32_t y = 0;
	int32_t z = 0;

	bool operator== (const FrozenCellKey &o) const = default;
};

struct FrozenCellHash
{
	size_t operator() (const FrozenCellKey &k) const noexcept
	{
		uint64_t h = static_cast<uint64_t> (static_cast<uint32_t> (k.x)) * 73856093ull;
		h ^= static_cast<uint64_t> (static_cast<uint32_t> (k.y)) * 19349663ull;
		h ^= static_cast<uint64_t> (static_cast<uint32_t> (k.z)) * 83492791ull;
		h ^= h >> 33u;
		h *= 0xff51afd7ed558ccdull;
		h ^= h >> 33u;
		return static_cast<size_t> (h);
	}
};

std::array<ChunkSlot, QR_MAX_ACTIVE_CHUNKS> g_chunks;
std::vector<FrozenChunk>                    g_frozen_chunks;
std::unordered_map<FrozenCellKey, std::vector<uint32_t>, FrozenCellHash> g_frozen_grid;
std::vector<uint32_t>                       g_frozen_oversized;
std::vector<uint32_t>                       g_frozen_visit_stamp;
uint32_t                                    g_frozen_visit_gen = 1u;
std::vector<uint32_t>                       g_frozen_query_scratch;
constexpr size_t                               kMaxSubstepImpacts = 2048u;
std::array<ChunkRawImpact, kMaxSubstepImpacts> g_substep_impacts_ring;
std::atomic<uint32_t>                          g_substep_impact_count {0u};
std::deque<qr_chunk_impact_t>               g_impact_queue;
uint64_t                                    g_chunk_seq = 1u;
uint32_t                                    g_frozen_seq = 1u;
uint64_t                                    g_frozen_static_mut_gen = 1u;

bool ComputeFrozenCellRange (const JPH::AABox &box, size_t max_cells, int32_t out_min[3], int32_t out_max[3])
{
	const float mn[3] = {box.mMin.GetX (), box.mMin.GetY (), box.mMin.GetZ ()};
	const float mx[3] = {box.mMax.GetX (), box.mMax.GetY (), box.mMax.GetZ ()};
	uint64_t    total = 1u;
	for (int a = 0; a < 3; a++)
	{
		if (!std::isfinite (mn[a]) || !std::isfinite (mx[a]) || mn[a] > mx[a])
			return false;
		const float lo = std::clamp (mn[a] / kFrozenGridCellMeters, -1.0e6f, 1.0e6f);
		const float hi = std::clamp (mx[a] / kFrozenGridCellMeters, -1.0e6f, 1.0e6f);
		out_min[a] = static_cast<int32_t> (std::floor (lo));
		out_max[a] = static_cast<int32_t> (std::floor (hi));
		const uint64_t span = static_cast<uint64_t> (out_max[a] - out_min[a]) + 1u;
		if (span > max_cells || total > max_cells / span)
			return false;
		total *= span;
	}
	return true;
}

void SwapPopIndex (std::vector<uint32_t> &vec, uint32_t idx)
{
	for (size_t i = 0u; i < vec.size (); i++)
	{
		if (vec[i] == idx)
		{
			vec[i] = vec.back ();
			vec.pop_back ();
			return;
		}
	}
}

void GridInsertFrozenChunk (uint32_t idx)
{
	int32_t mn[3] {}, mx[3] {};
	if (!ComputeFrozenCellRange (g_frozen_chunks[idx].world_bounds_m, kMaxFrozenCellsPerChunk, mn, mx))
	{
		g_frozen_oversized.push_back (idx);
		return;
	}
	for (int32_t z = mn[2]; z <= mx[2]; z++)
	{
		for (int32_t y = mn[1]; y <= mx[1]; y++)
		{
			for (int32_t x = mn[0]; x <= mx[0]; x++)
				g_frozen_grid[{x, y, z}].push_back (idx);
		}
	}
}

void GridRemoveFrozenChunk (uint32_t idx)
{
	int32_t mn[3] {}, mx[3] {};
	if (!ComputeFrozenCellRange (g_frozen_chunks[idx].world_bounds_m, kMaxFrozenCellsPerChunk, mn, mx))
	{
		SwapPopIndex (g_frozen_oversized, idx);
		return;
	}
	for (int32_t z = mn[2]; z <= mx[2]; z++)
	{
		for (int32_t y = mn[1]; y <= mx[1]; y++)
		{
			for (int32_t x = mn[0]; x <= mx[0]; x++)
			{
				const auto it = g_frozen_grid.find ({x, y, z});
				if (it == g_frozen_grid.end ())
					continue;
				SwapPopIndex (it->second, idx);
				if (it->second.empty ())
					g_frozen_grid.erase (it);
			}
		}
	}
}

void RemoveFrozenChunkAt (size_t idx)
{
	const size_t last = g_frozen_chunks.size () - 1u;
	GridRemoveFrozenChunk (static_cast<uint32_t> (idx));
	if (idx != last)
	{
		GridRemoveFrozenChunk (static_cast<uint32_t> (last));
		g_frozen_chunks[idx] = std::move (g_frozen_chunks[last]);
		GridInsertFrozenChunk (static_cast<uint32_t> (idx));
	}
	g_frozen_chunks.pop_back ();
}

uint32_t NextFrozenVisitGen ()
{
	if (g_frozen_visit_stamp.size () < g_frozen_chunks.size ())
		g_frozen_visit_stamp.resize (g_frozen_chunks.size (), 0u);
	if (++g_frozen_visit_gen == 0u)
	{
		std::fill (g_frozen_visit_stamp.begin (), g_frozen_visit_stamp.end (), 0u);
		g_frozen_visit_gen = 1u;
	}
	return g_frozen_visit_gen;
}

void QueryFrozenGridForBox (const JPH::AABox &box, uint32_t stamp, std::vector<uint32_t> &out_indices)
{
	int32_t mn[3] {}, mx[3] {};
	if (!ComputeFrozenCellRange (box, kMaxFrozenCellsPerQuery, mn, mx))
	{
		for (uint32_t i = 0u; i < static_cast<uint32_t> (g_frozen_chunks.size ()); i++)
		{
			if (g_frozen_visit_stamp[i] != stamp)
			{
				g_frozen_visit_stamp[i] = stamp;
				out_indices.push_back (i);
			}
		}
		return;
	}
	for (uint32_t i : g_frozen_oversized)
	{
		if (g_frozen_visit_stamp[i] != stamp)
		{
			g_frozen_visit_stamp[i] = stamp;
			out_indices.push_back (i);
		}
	}
	for (int32_t z = mn[2]; z <= mx[2]; z++)
	{
		for (int32_t y = mn[1]; y <= mx[1]; y++)
		{
			for (int32_t x = mn[0]; x <= mx[0]; x++)
			{
				const auto it = g_frozen_grid.find ({x, y, z});
				if (it == g_frozen_grid.end ())
					continue;
				for (uint32_t i : it->second)
				{
					if (g_frozen_visit_stamp[i] != stamp)
					{
						g_frozen_visit_stamp[i] = stamp;
						out_indices.push_back (i);
					}
				}
			}
		}
	}
}

void BumpFrozenStaticMutGen ()
{
	if (++g_frozen_static_mut_gen == 0u)
		g_frozen_static_mut_gen = 1u;
}

void RetireChunkSlot (ChunkSlot &slot)
{
	PhysicsWorldState &w = GetWorldState ();
	if (w.initialized && w.physics_system && !slot.body_id.IsInvalid ())
	{
		JPH::BodyInterface &bi = w.physics_system->GetBodyInterface ();
		if (bi.IsAdded (slot.body_id))
			bi.RemoveBody (slot.body_id);
		bi.DestroyBody (slot.body_id);
	}
	slot.body_id = JPH::BodyID ();
	slot.shape = nullptr;
	slot.surf_verts.clear ();
	slot.surf_indices.clear ();
	slot.cap_verts.clear ();
	slot.cap_indices.clear ();
	slot.surf_views.clear ();
	slot.cap_view = {};
	slot.active = false;
	slot.age_sec = 0.0;
	slot.last_impact_sound_age = -10.0;
	slot.impact_sound_count = 0;
	slot.settle_sec = 0.0f;
	slot.is_weapon_prop = false;
	slot.is_heavy_remnant = false;
	slot.mass_kg = 5.0f;
	slot.mover_hold_sec = 0.0f;
	slot.last_wake_gen = 0u;
	slot.model_key = nullptr;
}

void BuildChunkViews (const std::vector<std::vector<QrVertex>> &surf_verts,
                      const std::vector<std::vector<uint32_t>> &surf_indices, const std::vector<QrVertex> &cap_verts,
                      const std::vector<uint32_t> &cap_indices, std::vector<qr_chunk_surf_render_t> &out_surf_views,
                      qr_chunk_surf_render_t &out_cap_view)
{
	out_surf_views.assign (surf_verts.size (), {});
	for (size_t s = 0u; s < surf_verts.size (); s++)
	{
		if (!surf_verts[s].empty () && !surf_indices[s].empty ())
		{
			out_surf_views[s] = {surf_verts[s].data (), static_cast<uint32_t> (surf_verts[s].size ()),
			                     surf_indices[s].data (), static_cast<uint32_t> (surf_indices[s].size ())};
		}
	}
	if (!cap_verts.empty () && !cap_indices.empty ())
	{
		out_cap_view = {cap_verts.data (), static_cast<uint32_t> (cap_verts.size ()), cap_indices.data (),
		                static_cast<uint32_t> (cap_indices.size ())};
	}
	else
	{
		out_cap_view = {};
	}
}

void UpdateChunkTransformFromJolt (ChunkSlot &slot, const JPH::BodyInterface &bi)
{
	const JPH::RMat44 m = bi.GetWorldTransform (slot.body_id);
	const JPH::RVec3  t = m.GetTranslation ();
	slot.prev_pos_qu[0] = slot.curr_pos_qu[0];
	slot.prev_pos_qu[1] = slot.curr_pos_qu[1];
	slot.prev_pos_qu[2] = slot.curr_pos_qu[2];

	for (int c = 0; c < 3; c++)
	{
		const JPH::Vec4 col = m.GetColumn4 (c);
		slot.render_transform.matrix[0][c] = col.GetX ();
		slot.render_transform.matrix[1][c] = col.GetY ();
		slot.render_transform.matrix[2][c] = col.GetZ ();
	}
	slot.curr_pos_qu[0] = static_cast<float> (t.GetX ()) * UnitsPerMeter ();
	slot.curr_pos_qu[1] = static_cast<float> (t.GetY ()) * UnitsPerMeter ();
	slot.curr_pos_qu[2] = static_cast<float> (t.GetZ ()) * UnitsPerMeter ();
	slot.render_transform.matrix[0][3] = slot.curr_pos_qu[0];
	slot.render_transform.matrix[1][3] = slot.curr_pos_qu[1];
	slot.render_transform.matrix[2][3] = slot.curr_pos_qu[2];
}

struct ChunkBodyOpts
{
	float            mass_kg = 5.0f;
	bool             is_weapon_prop = false;
	bool             is_heavy_remnant = false;
	JPH::EActivation activation = JPH::EActivation::Activate;
};

JPH::BodyID CreateChunkBodyEx (JPH::BodyInterface &bi, const JPH::RefConst<JPH::Shape> &shape, const JPH::RVec3 &pos_m,
                               const JPH::Quat &rot, const ChunkBodyOpts &opts)
{
	JPH::BodyCreationSettings bcs (shape, pos_m, rot, JPH::EMotionType::Dynamic, Layers::CHUNKS);
	bcs.mMotionQuality = JPH::EMotionQuality::LinearCast;
	bcs.mFriction = opts.is_weapon_prop ? 0.80f : (opts.is_heavy_remnant ? 0.85f : 0.65f);
	bcs.mRestitution = opts.is_weapon_prop ? 0.05f : (opts.is_heavy_remnant ? 0.04f : 0.22f);
	bcs.mLinearDamping = opts.is_heavy_remnant ? 0.45f : 0.25f;
	bcs.mAngularDamping = opts.is_weapon_prop ? 2.0f : (opts.is_heavy_remnant ? 1.40f : 0.35f);
	bcs.mAllowSleeping = true;
	bcs.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
	bcs.mMassPropertiesOverride.mMass =
	    opts.is_heavy_remnant ? std::clamp (opts.mass_kg, 10.0f, 55.0f) : std::clamp (opts.mass_kg, 1.2f, 35.0f);
	return bi.CreateAndAddBody (bcs, opts.activation);
}

JPH::BodyID CreateChunkBody (JPH::BodyInterface &bi, const JPH::RefConst<JPH::Shape> &shape, const JPH::RVec3 &pos_m,
                             const JPH::Quat &rot, float mass_kg, bool is_weapon_prop, bool is_heavy_remnant)
{
	return CreateChunkBodyEx (bi, shape, pos_m, rot, {mass_kg, is_weapon_prop, is_heavy_remnant, JPH::EActivation::Activate});
}

bool ChunkProbeTouchesMover (const JPH::AABox &probe)
{
	if (WorldInternal_BoxTouchesKinematicBrush (probe))
		return true;
	g_frozen_query_scratch.clear ();
	QueryFrozenGridForBox (probe, NextFrozenVisitGen (), g_frozen_query_scratch);
	for (uint32_t idx : g_frozen_query_scratch)
	{
		const FrozenChunk &other = g_frozen_chunks[idx];
		if (!other.allow_static_promote && other.world_bounds_m.Overlaps (probe))
			return true;
	}
	PhysicsWorldState &w = GetWorldState ();
	if (w.physics_system)
	{
		const JPH::BodyLockInterface &bli = w.physics_system->GetBodyLockInterface ();
		for (const ChunkSlot &other_dyn : g_chunks)
		{
			if (!other_dyn.active || other_dyn.mover_hold_sec <= 0.0f || other_dyn.body_id.IsInvalid ())
				continue;
			JPH::BodyLockRead lock (bli, other_dyn.body_id);
			if (lock.Succeeded () && lock.GetBody ().GetWorldSpaceBounds ().Overlaps (probe))
				return true;
		}
	}
	return false;
}

void EvictOneFrozenChunkIfFull ()
{
	if (g_frozen_chunks.size () < kMaxFrozenChunks)
		return;

	size_t   evict_idx = 0u;
	bool     found_unpinned = false;
	uint32_t oldest_id = 0u;
	for (size_t i = 0u; i < g_frozen_chunks.size (); i++)
	{
		if (g_frozen_chunks[i].wall_pinned)
			continue;
		const uint32_t uid = g_frozen_chunks[i].unique_slot_id;
		if (!found_unpinned || static_cast<int32_t> (uid - oldest_id) < 0)
		{
			found_unpinned = true;
			oldest_id = uid;
			evict_idx = i;
		}
	}
	if (g_frozen_chunks[evict_idx].promoted_to_static)
		BumpFrozenStaticMutGen ();
	RemoveFrozenChunkAt (evict_idx);
}

void FreezeChunkSlot (ChunkSlot &slot, JPH::BodyInterface &bi)
{
	if (!slot.active)
		return;

	JPH::RVec3 pos_m (slot.curr_pos_qu[0] * MetersPerUnit (), slot.curr_pos_qu[1] * MetersPerUnit (),
	                  slot.curr_pos_qu[2] * MetersPerUnit ());
	JPH::Quat  rot = JPH::Quat::sIdentity ();
	JPH::AABox world_bounds_m (JPH::Vec3 (pos_m) - JPH::Vec3::sReplicate (0.08f),
	                           JPH::Vec3 (pos_m) + JPH::Vec3::sReplicate (0.08f));
	JPH::RefConst<JPH::Shape> shape = slot.shape;
	PhysicsWorldState        &w = GetWorldState ();

	if (!slot.body_id.IsInvalid ())
	{
		if (bi.IsAdded (slot.body_id))
		{
			UpdateChunkTransformFromJolt (slot, bi);
			if (w.physics_system)
			{
				JPH::BodyLockRead lock (w.physics_system->GetBodyLockInterface (), slot.body_id);
				if (lock.Succeeded ())
				{
					const JPH::Body &b = lock.GetBody ();
					pos_m = b.GetPosition ();
					rot = b.GetRotation ();
					world_bounds_m = b.GetWorldSpaceBounds ();
					if (!shape)
						shape = b.GetShape ();
				}
			}
			bi.RemoveBody (slot.body_id);
		}
		bi.DestroyBody (slot.body_id);
		slot.body_id = JPH::BodyID ();
	}

	EvictOneFrozenChunkIfFull ();

	JPH::AABox probe = world_bounds_m;
	probe.mMin -= JPH::Vec3 (0.10f, 0.10f, 0.25f);
	probe.mMax += JPH::Vec3 (0.10f, 0.10f, 0.10f);
	const bool allow_static = !ChunkProbeTouchesMover (probe);

	g_frozen_chunks.emplace_back ();
	FrozenChunk &fc = g_frozen_chunks.back ();
	fc.unique_slot_id = g_frozen_seq++;
	if (g_frozen_seq == 0u)
		g_frozen_seq = 1u;
	fc.model_key = slot.model_key;
	fc.skinnum = slot.skinnum;
	fc.render_transform = slot.render_transform;
	for (int k = 0; k < 3; k++)
		fc.pos_qu[k] = slot.curr_pos_qu[k];
	fc.pos_m = pos_m;
	fc.rot = rot;
	fc.shape = shape;
	fc.world_bounds_m = world_bounds_m;
	fc.mass_kg = slot.mass_kg;
	fc.cluster = slot.cluster;
	fc.is_weapon_prop = slot.is_weapon_prop;
	fc.is_heavy_remnant = slot.is_heavy_remnant;
	fc.allow_static_promote = allow_static;
	fc.promoted_to_static = false;
	fc.surf_verts = std::move (slot.surf_verts);
	fc.surf_indices = std::move (slot.surf_indices);
	fc.cap_verts = std::move (slot.cap_verts);
	fc.cap_indices = std::move (slot.cap_indices);
	BuildChunkViews (fc.surf_verts, fc.surf_indices, fc.cap_verts, fc.cap_indices, fc.surf_views, fc.cap_view);
	GridInsertFrozenChunk (static_cast<uint32_t> (g_frozen_chunks.size () - 1u));
	RetireChunkSlot (slot);
}

ChunkSlot *FindOldestDynamicChunk (uint64_t protected_wake_gen = 0u)
{
	ChunkSlot *oldest = nullptr;
	for (auto &s : g_chunks)
	{
		if (!s.active)
			continue;
		if (protected_wake_gen != 0u && s.last_wake_gen == protected_wake_gen)
			continue;
		if (!oldest)
		{
			oldest = &s;
			continue;
		}
		const bool s_on_mover = (s.mover_hold_sec > 0.0f);
		const bool o_on_mover = (oldest->mover_hold_sec > 0.0f);
		if (!s_on_mover && o_on_mover)
			oldest = &s;
		else if (s_on_mover == o_on_mover &&
		         ((s.sleeping && !oldest->sleeping) ||
		          (s.sleeping == oldest->sleeping && s.spawn_seq < oldest->spawn_seq)))
			oldest = &s;
	}
	return oldest;
}

ChunkSlot *AllocateChunkSlot (JPH::BodyInterface &bi, uint64_t protected_wake_gen = 0u)
{
	for (auto &s : g_chunks)
	{
		if (!s.active)
			return &s;
	}
	ChunkSlot *victim = FindOldestDynamicChunk (protected_wake_gen);
	if (victim)
		FreezeChunkSlot (*victim, bi);
	return victim;
}

bool ThawFrozenChunk (FrozenChunk &fc, JPH::BodyInterface &bi, uint64_t wake_gen, JPH::AABox *out_bounds_m)
{
	if (!fc.shape)
		return false;

	ChunkSlot *slot = AllocateChunkSlot (bi, wake_gen);
	if (!slot)
		return false;

	const JPH::BodyID bid =
	    CreateChunkBody (bi, fc.shape, fc.pos_m, fc.rot, fc.mass_kg, fc.is_weapon_prop, fc.is_heavy_remnant);
	if (bid.IsInvalid ())
	{
		RetireChunkSlot (*slot);
		return false;
	}

	slot->body_id = bid;
	slot->active = true;
	slot->is_weapon_prop = fc.is_weapon_prop;
	slot->is_heavy_remnant = fc.is_heavy_remnant;
	slot->model_key = fc.model_key;
	slot->skinnum = fc.skinnum;
	slot->shape = std::move (fc.shape);
	slot->mass_kg = fc.mass_kg;
	slot->age_sec = 0.0;
	slot->last_impact_sound_age = -10.0;
	slot->impact_sound_count = 0;
	slot->settle_sec = 0.0f;
	slot->sleeping = false;
	slot->synced_at_rest = false;
	slot->in_liquid = 0;
	slot->cluster = fc.cluster;
	slot->mover_hold_sec = 0.10f;
	slot->last_wake_gen = wake_gen;
	slot->spawn_seq = g_chunk_seq++;
	slot->surf_verts = std::move (fc.surf_verts);
	slot->surf_indices = std::move (fc.surf_indices);
	slot->cap_verts = std::move (fc.cap_verts);
	slot->cap_indices = std::move (fc.cap_indices);
	BuildChunkViews (slot->surf_verts, slot->surf_indices, slot->cap_verts, slot->cap_indices, slot->surf_views,
	                 slot->cap_view);

	UpdateChunkTransformFromJolt (*slot, bi);
	for (int k = 0; k < 3; k++)
		slot->prev_pos_qu[k] = slot->curr_pos_qu[k];
	if (out_bounds_m)
		*out_bounds_m = fc.world_bounds_m;
	return true;
}

JPH::RefConst<JPH::Shape> BuildChunkShape (const std::vector<JPH::Vec3> &hull_pts_m, const float half_ext_qu[3])
{
	if (hull_pts_m.size () >= 4u)
	{
		JPH::ConvexHullShapeSettings chs (hull_pts_m.data (), static_cast<int> (hull_pts_m.size ()), 0.015f);
		JPH::Shape::ShapeResult      res = chs.Create ();
		if (!res.HasError ())
			return res.Get ();
	}

	const JPH::Vec3 he (std::max (0.04f, half_ext_qu[0] * MetersPerUnit ()),
	                    std::max (0.04f, half_ext_qu[1] * MetersPerUnit ()),
	                    std::max (0.04f, half_ext_qu[2] * MetersPerUnit ()));
	JPH::BoxShapeSettings bss (he);
	bss.mConvexRadius = std::min ({0.015f, he.GetX () * 0.25f, he.GetY () * 0.25f, he.GetZ () * 0.25f});
	JPH::Shape::ShapeResult bres = bss.Create ();
	return bres.HasError () ? nullptr : bres.Get ();
}

void AccumulateCutSurface (const qr_cut_surface_t &src, const float *skin_mats12, uint32_t num_bones,
                           std::vector<QrVertex> &dst_v, std::vector<uint32_t> &dst_i, double sum_p[3],
                           float min_p[3], float max_p[3], size_t &total_v)
{
	if (src.num_verts == 0u || src.num_indices == 0u || !src.verts || !src.indices)
		return;
	dst_v.resize (src.num_verts);
	dst_i.assign (src.indices, src.indices + src.num_indices);
	QR_MeshCut_EvalSurface (&src, skin_mats12, num_bones, nullptr, dst_v.data ());
	for (const QrVertex &qv : dst_v)
	{
		for (int a = 0; a < 3; a++)
		{
			sum_p[a] += qv.position[a];
			min_p[a] = std::min (min_p[a], qv.position[a]);
			max_p[a] = std::max (max_p[a], qv.position[a]);
		}
		total_v++;
	}
}

void CenterAndSampleSurface (const float com_qu[3], size_t step, std::vector<QrVertex> &verts,
                             const std::vector<uint32_t> &idx, qr_chunk_surf_render_t &view,
                             std::vector<JPH::Vec3> &out_hull_m, size_t &cursor)
{
	for (QrVertex &qv : verts)
	{
		qv.position[0] -= com_qu[0];
		qv.position[1] -= com_qu[1];
		qv.position[2] -= com_qu[2];
		if ((cursor % step) == 0u && out_hull_m.size () < QR_CUT_MAX_HULL_POINTS)
		{
			out_hull_m.emplace_back (qv.position[0] * MetersPerUnit (),
			                         qv.position[1] * MetersPerUnit (),
			                         qv.position[2] * MetersPerUnit ());
		}
		cursor++;
	}
	if (!verts.empty () && !idx.empty ())
		view = {verts.data (), static_cast<uint32_t> (verts.size ()), idx.data (),
		        static_cast<uint32_t> (idx.size ())};
}

bool ComputePosedChunkGeometry (const qr_cut_piece_t &piece, const float *skin_mats12, uint32_t num_bones,
                                ChunkSlot &slot, float out_com_qu[3], float out_he_qu[3],
                                std::vector<JPH::Vec3> &out_hull_m)
{
	slot.surf_verts.assign (piece.num_surfaces, {});
	slot.surf_indices.assign (piece.num_surfaces, {});
	slot.surf_views.assign (piece.num_surfaces, {});

	double sum_p[3] {};
	size_t total_v = 0u;
	float  min_p[3] {1e30f, 1e30f, 1e30f}, max_p[3] {-1e30f, -1e30f, -1e30f};

	for (uint32_t s = 0u; s < piece.num_surfaces; s++)
		AccumulateCutSurface (piece.surfaces[s], skin_mats12, num_bones, slot.surf_verts[s], slot.surf_indices[s],
		                      sum_p, min_p, max_p, total_v);
	AccumulateCutSurface (piece.meat_cap, skin_mats12, num_bones, slot.cap_verts, slot.cap_indices, sum_p, min_p,
	                      max_p, total_v);
	if (total_v == 0u)
		return false;

	for (int a = 0; a < 3; a++)
	{
		out_com_qu[a] = static_cast<float> (sum_p[a] / static_cast<double> (total_v));
		out_he_qu[a] = std::max (2.0f, 0.5f * (max_p[a] - min_p[a]));
	}

	out_hull_m.clear ();
	const size_t step = std::max<size_t> (1u, total_v / QR_CUT_MAX_HULL_POINTS);
	size_t       cursor = 0u;
	for (uint32_t s = 0u; s < piece.num_surfaces; s++)
		CenterAndSampleSurface (out_com_qu, step, slot.surf_verts[s], slot.surf_indices[s], slot.surf_views[s],
		                        out_hull_m, cursor);
	CenterAndSampleSurface (out_com_qu, step, slot.cap_verts, slot.cap_indices, slot.cap_view, out_hull_m, cursor);
	return true;
}

void ApplyInitialChunkVelocity (JPH::BodyInterface &bi, const JPH::BodyID &bid, const ChunkSpawnReq &req,
                                const float com_qu[3], uint64_t seq)
{
	const qr_ragdoll_impulse_t zero_imp {};
	const qr_ragdoll_impulse_t &imp = req.imp ? *req.imp : zero_imp;
	JPH::Vec3                   dir (com_qu[0] - imp.hit_pos_qu[0], com_qu[1] - imp.hit_pos_qu[1],
	                                 com_qu[2] - imp.hit_pos_qu[2]);
	if (dir.LengthSq () < 1e-4f)
		dir = JPH::Vec3 (std::cos (static_cast<float> (seq) * 1.7f), std::sin (static_cast<float> (seq) * 2.3f), 0.5f);
	dir = dir.Normalized ();

	float lin_speed_qu = std::clamp (210.0f + imp.damage * 2.1f, 220.0f, 580.0f) * std::clamp (req.impulse_scale, 0.25f, 3.0f);
	float lift_qu = 135.0f + static_cast<float> ((seq * 37u) % 105u);
	float spin_rate = 4.5f + static_cast<float> ((seq * 19u) % 60u) * 0.11f;
	if (req.is_weapon_prop)
	{
		if (imp.is_explosion)
		{
			lin_speed_qu = std::clamp (120.0f + imp.damage * 1.1f, 120.0f, 320.0f);
			lift_qu = 75.0f + static_cast<float> ((seq * 23u) % 45u);
			spin_rate = 3.2f + static_cast<float> ((seq * 17u) % 30u) * 0.08f;
		}
		else
		{
			lin_speed_qu = 38.0f * std::clamp (req.impulse_scale, 0.5f, 1.5f);
			lift_qu = 22.0f + static_cast<float> ((seq * 13u) % 22u);
			spin_rate = 1.6f + static_cast<float> ((seq * 11u) % 25u) * 0.05f;
		}
	}
	else if (req.is_heavy_remnant)
	{
		lin_speed_qu *= 0.42f;
		lift_qu = 38.0f + static_cast<float> ((seq * 19u) % 28u);
		spin_rate *= 0.45f;
	}

	JPH::Vec3 vel_m = dir * (lin_speed_qu * MetersPerUnit ());
	vel_m.SetZ (vel_m.GetZ () + lift_qu * MetersPerUnit ());
	if (req.base_vel_qu)
	{
		vel_m += JPH::Vec3 (req.base_vel_qu[0] * MetersPerUnit (),
		                    req.base_vel_qu[1] * MetersPerUnit (),
		                    req.base_vel_qu[2] * MetersPerUnit ());
	}

	const JPH::Vec3 spin_axis = dir.Cross (JPH::Vec3::sAxisZ ()).NormalizedOr (JPH::Vec3::sAxisX ());
	const JPH::Vec3 ang_vel = req.is_weapon_prop
	                              ? JPH::Vec3::sZero ()
	                              : spin_axis * spin_rate + JPH::Vec3 (0.0f, 0.0f, (seq & 1u) ? 2.0f : -2.0f);
	bi.SetLinearAndAngularVelocity (bid, vel_m, ang_vel);
}

void EnforceMaxChunkLimit (int max_chunks, JPH::BodyInterface &bi)
{
	const uint32_t limit = static_cast<uint32_t> (std::clamp (max_chunks, 1, QR_MAX_ACTIVE_CHUNKS));
	while (ChunksInternal_CountDynamic () > limit)
	{
		ChunkSlot *victim = FindOldestDynamicChunk ();
		if (!victim)
			break;
		FreezeChunkSlot (*victim, bi);
	}
}

struct ChunkRenderSrc
{
	uint32_t                             slot_id;
	const void                          *model_key;
	int                                  skinnum;
	const QrTransform                   &xf;
	const float                         *prev_qu;
	const float                         *curr_qu;
	double                               age_sec;
	bool                                 sleeping;
	int                                  cluster;
	const std::vector<qr_chunk_surf_render_t> &surf_views;
	const qr_chunk_surf_render_t        &cap_view;
	bool                                 is_weapon_prop;
	bool                                 promoted_to_static;
};

void FillChunkRender (qr_chunk_render_t &out, const ChunkRenderSrc &src)
{
	out.active = 1;
	out.slot_id = src.slot_id;
	out.model_key = src.model_key;
	out.skinnum = src.skinnum;
	out.transform = src.xf;
	for (int k = 0; k < 3; k++)
	{
		out.prev_pos_qu[k] = src.prev_qu[k];
		out.curr_pos_qu[k] = src.curr_qu[k];
	}
	out.age_sec = src.age_sec;
	out.sleeping = src.sleeping ? 1 : 0;
	out.cluster = src.cluster;
	out.num_surfaces = static_cast<uint32_t> (src.surf_views.size ());
	out.surfaces = src.surf_views.data ();
	out.meat_cap = src.cap_view;
	out.is_weapon_prop = src.is_weapon_prop ? 1 : 0;
	out.promoted_to_static = src.promoted_to_static ? 1 : 0;
}

void WakeDynamicSlotsInBox (const JPH::AABox &box, uint64_t wake_gen, const JPH::BodyLockInterface &bli,
                           JPH::BodyInterface &bi)
{
	for (ChunkSlot &s : g_chunks)
	{
		if (!s.active || s.body_id.IsInvalid ())
			continue;
		bool touches = false;
		{
			JPH::BodyLockRead lock (bli, s.body_id);
			touches = lock.Succeeded () && lock.GetBody ().GetWorldSpaceBounds ().Overlaps (box);
		}
		if (!touches)
			continue;
		bi.ActivateBody (s.body_id);
		s.sleeping = false;
		s.synced_at_rest = false;
		s.settle_sec = 0.0f;
		s.mover_hold_sec = 0.10f;
		s.last_wake_gen = wake_gen;
		if (s.age_sec > 1.0)
			s.age_sec = 1.0;
	}
}

bool BoxOverlapsAnyFrontier (const JPH::AABox &fbox, const std::vector<JPH::AABox> &frontier)
{
	for (const JPH::AABox &fb : frontier)
	{
		if (fbox.Overlaps (fb))
			return true;
	}
	return false;
}

bool RunFrozenWakePass (const std::vector<JPH::AABox> &frontier, JPH::BodyInterface &bi, uint64_t wake_gen,
                        std::vector<JPH::AABox> &out_next_frontier)
{
	out_next_frontier.clear ();
	if (g_frozen_chunks.empty () || frontier.empty ())
		return true;

	g_frozen_query_scratch.clear ();
	const uint32_t stamp = NextFrozenVisitGen ();
	for (const JPH::AABox &fb : frontier)
		QueryFrozenGridForBox (fb, stamp, g_frozen_query_scratch);

	std::vector<uint32_t> to_remove;
	for (uint32_t idx : g_frozen_query_scratch)
	{
		const FrozenChunk &fc = g_frozen_chunks[idx];
		if (!fc.wall_pinned && BoxOverlapsAnyFrontier (fc.world_bounds_m, frontier))
			to_remove.push_back (idx);
	}
	if (to_remove.empty ())
		return true;

	std::sort (to_remove.begin (), to_remove.end (), std::greater<uint32_t> ());
	std::vector<FrozenChunk> to_thaw;
	to_thaw.reserve (to_remove.size ());
	for (uint32_t idx : to_remove)
	{
		to_thaw.push_back (std::move (g_frozen_chunks[idx]));
		RemoveFrozenChunkAt (static_cast<size_t> (idx));
	}

	for (size_t i = 0u; i < to_thaw.size (); i++)
	{
		FrozenChunk &fc = to_thaw[i];
		JPH::AABox   thawed_bounds;
		if (!ThawFrozenChunk (fc, bi, wake_gen, &thawed_bounds))
		{
			for (size_t rem = i; rem < to_thaw.size (); rem++)
			{
				g_frozen_chunks.push_back (std::move (to_thaw[rem]));
				GridInsertFrozenChunk (static_cast<uint32_t> (g_frozen_chunks.size () - 1u));
			}
			return false;
		}
		if (fc.promoted_to_static)
			BumpFrozenStaticMutGen ();

		thawed_bounds.mMin -= JPH::Vec3 (0.15f, 0.15f, 0.10f);
		thawed_bounds.mMax += JPH::Vec3 (0.15f, 0.15f, 0.30f);
		out_next_frontier.push_back (thawed_bounds);
	}
	return true;
}

const ChunkRawImpact *FindBestChunkImpact (const ChunkRawImpact *raw, uint32_t count, uint32_t body_raw)
{
	if (!raw)
		return nullptr;
	const ChunkRawImpact *best = nullptr;
	for (uint32_t i = 0u; i < count; i++)
	{
		const ChunkRawImpact &ev = raw[i];
		if (ev.body_raw == body_raw && ev.speed_m_s >= 1.35f && (!best || ev.speed_m_s > best->speed_m_s))
			best = &ev;
	}
	return best;
}

int SpawnWallPinnedFrozenPiece (const ChunkSpawnReq &req)
{
	ChunkSlot              tmp {};
	float                  com_qu[3] {}, he_qu[3] {};
	std::vector<JPH::Vec3> hull_pts_m;
	if (!ComputePosedChunkGeometry (*req.piece, req.skin_mats12, req.num_bones, tmp, com_qu, he_qu, hull_pts_m))
		return 0;

	EvictOneFrozenChunkIfFull ();
	g_frozen_chunks.emplace_back ();
	FrozenChunk &fc = g_frozen_chunks.back ();
	fc.unique_slot_id = g_frozen_seq++;
	if (g_frozen_seq == 0u)
		g_frozen_seq = 1u;
	fc.model_key = req.model_key;
	fc.skinnum = req.skinnum;
	fc.render_transform = {};
	fc.render_transform.matrix[0][0] = 1.0f;
	fc.render_transform.matrix[1][1] = 1.0f;
	fc.render_transform.matrix[2][2] = 1.0f;
	for (int k = 0; k < 3; k++)
	{
		fc.pos_qu[k] = com_qu[k];
		fc.render_transform.matrix[k][3] = com_qu[k];
	}
	const JPH::RVec3 com_m (com_qu[0] * MetersPerUnit (), com_qu[1] * MetersPerUnit (), com_qu[2] * MetersPerUnit ());
	const JPH::Vec3  he_m (std::max (0.04f, he_qu[0] * MetersPerUnit ()), std::max (0.04f, he_qu[1] * MetersPerUnit ()),
	                       std::max (0.04f, he_qu[2] * MetersPerUnit ()));
	fc.pos_m = com_m;
	fc.rot = JPH::Quat::sIdentity ();
	fc.world_bounds_m = JPH::AABox (JPH::Vec3 (com_m) - he_m, JPH::Vec3 (com_m) + he_m);
	fc.mass_kg = req.is_heavy_remnant ? std::clamp (req.mass_kg, 10.0f, 55.0f) : std::clamp (req.mass_kg, 1.2f, 35.0f);
	fc.is_weapon_prop = req.is_weapon_prop;
	fc.is_heavy_remnant = req.is_heavy_remnant;
	fc.wall_pinned = true;
	fc.surf_verts = std::move (tmp.surf_verts);
	fc.surf_indices = std::move (tmp.surf_indices);
	fc.cap_verts = std::move (tmp.cap_verts);
	fc.cap_indices = std::move (tmp.cap_indices);
	BuildChunkViews (fc.surf_verts, fc.surf_indices, fc.cap_verts, fc.cap_indices, fc.surf_views, fc.cap_view);
	GridInsertFrozenChunk (static_cast<uint32_t> (g_frozen_chunks.size () - 1u));
	return 1;
}

bool ShouldFreezeActiveChunk (ChunkSlot &s, JPH::BodyInterface &bi, float dt)
{
	const bool   awake = bi.IsActive (s.body_id);
	const float  lin_thresh = s.is_heavy_remnant ? 0.14f : 0.08f;
	const float  ang_thresh = s.is_heavy_remnant ? 0.40f : 0.25f;
	const double min_age = s.is_heavy_remnant ? 0.30 : 0.35;
	const float  min_settle = s.is_heavy_remnant ? 0.25f : 0.30f;
	if (awake && dt > 0.0f)
	{
		const bool slow = bi.GetLinearVelocity (s.body_id).LengthSq () < (lin_thresh * lin_thresh) &&
		                  bi.GetAngularVelocity (s.body_id).LengthSq () < (ang_thresh * ang_thresh);
		s.settle_sec = slow ? (s.settle_sec + dt) : 0.0f;
	}
	return !awake || (s.age_sec >= min_age && s.settle_sec >= min_settle) || s.age_sec >= 12.0;
}

bool UpdateSingleActiveChunk (ChunkSlot &s, JPH::BodyInterface &bi, float dt)
{
	if (dt > 0.0f)
	{
		s.age_sec += static_cast<double> (dt);
		s.mover_hold_sec = std::max (0.0f, s.mover_hold_sec - dt);
	}
	if (s.mover_hold_sec > 0.0f)
	{
		s.settle_sec = 0.0f;
		if (!bi.IsActive (s.body_id))
			bi.ActivateBody (s.body_id);
		UpdateChunkTransformFromJolt (s, bi);
		return true;
	}
	if (ShouldFreezeActiveChunk (s, bi, dt))
	{
		FreezeChunkSlot (s, bi);
		return false;
	}
	UpdateChunkTransformFromJolt (s, bi);
	return true;
}

} // namespace

void ChunksInternal_ClearAll ()
{
	bool had_promoted = false;
	for (const FrozenChunk &fc : g_frozen_chunks)
	{
		if (fc.promoted_to_static)
		{
			had_promoted = true;
			break;
		}
	}
	for (auto &s : g_chunks)
	{
		if (s.active)
			RetireChunkSlot (s);
	}
	g_frozen_chunks.clear ();
	g_frozen_grid.clear ();
	g_frozen_oversized.clear ();
	g_frozen_visit_stamp.clear ();
	g_frozen_query_scratch.clear ();
	g_frozen_visit_gen = 1u;
	if (had_promoted)
		BumpFrozenStaticMutGen ();
	g_substep_impact_count.store (0u, std::memory_order_release);
	g_impact_queue.clear ();
	g_chunk_seq = 1u;
	g_frozen_seq = 1u;
}

void ChunksInternal_WakeInBox (const JPH::AABox &box, uint64_t wake_gen)
{
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system)
		return;

	const JPH::BodyLockInterface &bli = w.physics_system->GetBodyLockInterface ();
	JPH::BodyInterface           &bi = w.physics_system->GetBodyInterface ();
	WakeDynamicSlotsInBox (box, wake_gen, bli, bi);
	if (g_frozen_chunks.empty ())
		return;

	std::vector<JPH::AABox> frontier {box};
	std::vector<JPH::AABox> next_frontier;
	for (int pass = 0; pass < 4 && !frontier.empty () && !g_frozen_chunks.empty (); pass++)
	{
		if (!RunFrozenWakePass (frontier, bi, wake_gen, next_frontier))
			break;
		frontier.swap (next_frontier);
	}
}

void ChunksInternal_BeginSubstepContacts ()
{
	g_substep_impact_count.store (0u, std::memory_order_release);
}

void ChunksInternal_RecordImpact (const ChunkRawImpact &c)
{
	constexpr uint32_t kCap = static_cast<uint32_t> (kMaxSubstepImpacts);
	if (g_substep_impact_count.load (std::memory_order_relaxed) >= kCap)
		return;
	const uint32_t idx = g_substep_impact_count.fetch_add (1u, std::memory_order_relaxed);
	if (idx < kCap)
		g_substep_impacts_ring[idx] = c;
}

void ChunksInternal_EvaluateImpacts ()
{
	if (g_substep_impact_count.load (std::memory_order_acquire) == 0u)
		return;

	const uint32_t raw_count = g_substep_impact_count.exchange (0u, std::memory_order_acq_rel);
	const uint32_t count = std::min (raw_count, static_cast<uint32_t> (kMaxSubstepImpacts));

	for (ChunkSlot &s : g_chunks)
	{
		if (!s.active || s.body_id.IsInvalid () || s.age_sec < 0.04 ||
		    (s.age_sec - s.last_impact_sound_age) < 0.16 || s.impact_sound_count >= 3)
			continue;

		const ChunkRawImpact *best =
		    FindBestChunkImpact (g_substep_impacts_ring.data (), count, s.body_id.GetIndexAndSequenceNumber ());
		if (!best)
			continue;

		if (g_impact_queue.size () >= kMaxChunkImpactQueue)
			g_impact_queue.pop_front ();
		qr_chunk_impact_t out {};
		std::copy_n (best->pos_qu, 3, out.pos_qu);
		out.speed_m_s = best->speed_m_s;
		out.chunk_seq = s.spawn_seq;
		out.is_weapon_prop = s.is_weapon_prop ? 1 : 0;
		out.is_heavy_remnant = s.is_heavy_remnant ? 1 : 0;
		out.in_liquid = s.in_liquid;
		out.bounce_index = s.impact_sound_count;
		g_impact_queue.push_back (out);

		s.last_impact_sound_age = s.age_sec;
		s.impact_sound_count++;
	}
}

void ChunksInternal_ApplyLiquidForces (float dt)
{
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system)
		return;
	JPH::BodyInterface &bi = w.physics_system->GetBodyInterface ();
	const float         dampVert = std::exp (-4.2f * dt);
	const float         dampHoriz = std::exp (-1.8f * dt);
	const float         buoyancyStep = 16.4f * dt;

	for (const auto &s : g_chunks)
	{
		if (!s.active || !s.in_liquid || s.sleeping || s.body_id.IsInvalid ())
			continue;
		if (!bi.IsActive (s.body_id))
			continue;
		const JPH::Vec3 v = bi.GetLinearVelocity (s.body_id);
		const JPH::Vec3 wvel = bi.GetAngularVelocity (s.body_id);
		const float     vz = v.GetZ ();
		const float     quadVert = 1.0f / (1.0f + 0.50f * std::fabs (vz) * dt);
		const float     horizSpeed = std::hypot (v.GetX (), v.GetY ());
		const float     quadHoriz = 1.0f / (1.0f + 0.25f * horizSpeed * dt);
		float           nextVx = v.GetX () * (dampHoriz * quadHoriz);
		float           nextVy = v.GetY () * (dampHoriz * quadHoriz);
		const float     nextVz = vz * (dampVert * quadVert) + buoyancyStep;

		const float     angRate = s.is_heavy_remnant ? 0.70f : 1.00f;
		const float     angSpeed = wvel.Length ();
		const float     dampAng = std::exp (-angRate * dt) / (1.0f + 0.10f * angSpeed * dt);
		JPH::Vec3       nextW = wvel * dampAng;

		const float sinkFactor = std::clamp ((-vz - 0.18f) / 0.65f, 0.0f, 1.0f);
		if (sinkFactor > 0.0f)
		{
			const float phase =
			    static_cast<float> (s.age_sec) * 2.1f + static_cast<float> (s.spawn_seq & 1023u) * 1.6180339f;
			const float swayScale = s.is_heavy_remnant ? 0.30f : 0.48f;
			const float tumbleScale = s.is_heavy_remnant ? 0.85f : 1.35f;
			nextVx += std::cos (phase * 0.85f) * (swayScale * sinkFactor * dt);
			nextVy += std::sin (phase * 0.73f) * (swayScale * sinkFactor * dt);
			nextW += JPH::Vec3 (std::sin (phase), std::cos (phase * 0.77f), std::sin (phase * 0.53f + 1.1f)) *
			         (tumbleScale * sinkFactor * dt);
		}

		bi.SetLinearAndAngularVelocity (s.body_id, JPH::Vec3 (nextVx, nextVy, nextVz), nextW);
	}
}

uint32_t ChunksInternal_CountDynamic ()
{
	uint32_t dyn = 0u;
	for (const auto &s : g_chunks)
	{
		if (s.active)
			dyn++;
	}
	return dyn;
}

uint32_t ChunksInternal_CountActive (uint32_t *out_sleeping)
{
	uint32_t dyn = 0u, sleep = static_cast<uint32_t> (g_frozen_chunks.size ());
	for (const auto &s : g_chunks)
	{
		if (!s.active)
			continue;
		dyn++;
		if (s.sleeping)
			sleep++;
	}
	if (out_sleeping)
		*out_sleeping = sleep;
	return dyn + static_cast<uint32_t> (g_frozen_chunks.size ());
}

void ChunksInternal_ApplyBlast (const float pos_qu[3], float radius_qu, float damage)
{
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system || !pos_qu || radius_qu <= 1.0f)
		return;

	const JPH::Vec3 org_m (pos_qu[0] * MetersPerUnit (), pos_qu[1] * MetersPerUnit (),
	                       pos_qu[2] * MetersPerUnit ());
	const float     rad_m = radius_qu * MetersPerUnit ();
	JPH::BodyInterface &bi = w.physics_system->GetBodyInterface ();

	for (auto &s : g_chunks)
	{
		if (!s.active || s.body_id.IsInvalid () || s.is_heavy_remnant)
			continue;
		const JPH::Vec3 p_m (bi.GetPosition (s.body_id));
		JPH::Vec3       dir = p_m - org_m;
		const float     dist = dir.Length ();
		if (dist > rad_m)
			continue;
		dir = (dist > 1e-4f) ? (dir / dist) : JPH::Vec3::sAxisZ ();
		dir.SetZ (dir.GetZ () + 0.45f);
		dir = dir.Normalized ();
		const float falloff = 1.0f - (dist / rad_m);
		const float dv = std::clamp (2.0f + 0.04f * damage, 2.5f, 8.5f) * falloff;
		bi.ActivateBody (s.body_id);
		bi.AddImpulse (s.body_id, dir * (5.5f * dv * Tuning::kExplosionImpulseScale));
		bi.AddAngularImpulse (s.body_id, dir.Cross (JPH::Vec3::sAxisZ ()).NormalizedOr (JPH::Vec3::sAxisX ()) *
		                                         (0.4f * dv * Tuning::kExplosionImpulseScale));
		s.sleeping = false;
		s.synced_at_rest = false;
	}
}

int ChunksInternal_SpawnPiece (const ChunkSpawnReq &req)
{
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system || !req.piece || !req.skin_mats12 || req.num_bones == 0u)
		return 0;

	if (req.wall_pinned)
		return SpawnWallPinnedFrozenPiece (req);

	JPH::BodyInterface &bi = w.physics_system->GetBodyInterface ();
	ChunkSlot          *slot = AllocateChunkSlot (bi);
	if (!slot)
		return 0;

	float                  com_qu[3] {}, he_qu[3] {};
	std::vector<JPH::Vec3> hull_pts_m;
	if (!ComputePosedChunkGeometry (*req.piece, req.skin_mats12, req.num_bones, *slot, com_qu, he_qu, hull_pts_m))
	{
		RetireChunkSlot (*slot);
		return 0;
	}

	JPH::RefConst<JPH::Shape> shape = BuildChunkShape (hull_pts_m, he_qu);
	if (!shape)
	{
		RetireChunkSlot (*slot);
		return 0;
	}

	const JPH::RVec3 start_m (com_qu[0] * MetersPerUnit (), com_qu[1] * MetersPerUnit (),
	                          com_qu[2] * MetersPerUnit ());
	const float clamped_mass =
	    req.is_heavy_remnant ? std::clamp (req.mass_kg, 10.0f, 55.0f) : std::clamp (req.mass_kg, 1.2f, 35.0f);
	slot->body_id = CreateChunkBody (bi, shape, start_m, JPH::Quat::sIdentity (), clamped_mass, req.is_weapon_prop,
	                                 req.is_heavy_remnant);
	if (slot->body_id.IsInvalid ())
	{
		RetireChunkSlot (*slot);
		return 0;
	}

	slot->active = true;
	slot->is_weapon_prop = req.is_weapon_prop;
	slot->is_heavy_remnant = req.is_heavy_remnant;
	slot->model_key = req.model_key;
	slot->skinnum = req.skinnum;
	slot->shape = shape;
	slot->mass_kg = clamped_mass;
	slot->age_sec = 0.0;
	slot->last_impact_sound_age = -10.0;
	slot->impact_sound_count = 0;
	slot->settle_sec = 0.0f;
	slot->sleeping = false;
	slot->synced_at_rest = false;
	slot->in_liquid = 0;
	slot->cluster = 0;
	slot->mover_hold_sec = 0.0f;
	slot->last_wake_gen = 0u;
	slot->spawn_seq = g_chunk_seq++;
	slot->curr_pos_qu[0] = com_qu[0];
	slot->curr_pos_qu[1] = com_qu[1];
	slot->curr_pos_qu[2] = com_qu[2];

	ApplyInitialChunkVelocity (bi, slot->body_id, req, com_qu, slot->spawn_seq);
	UpdateChunkTransformFromJolt (*slot, bi);
	slot->prev_pos_qu[0] = slot->curr_pos_qu[0];
	slot->prev_pos_qu[1] = slot->curr_pos_qu[1];
	slot->prev_pos_qu[2] = slot->curr_pos_qu[2];
	return 1;
}

void FillChunkShapeDebugInfo (const JPH::Shape *shape, const JPH::RMat44 &com_xf, float upm,
                              DebugColliderCollector &out, qr_physics_debug_collider_t &desc)
{
	if (!shape)
	{
		desc.shape_type = QR_PHYS_DEBUG_SHAPE_AABB;
		for (int a = 0; a < 3; a++)
			desc.half_extents_qu[a] = 0.5f * (desc.bounds_max_qu[a] - desc.bounds_min_qu[a]);
		return;
	}
	if (shape->GetSubType () == JPH::EShapeSubType::ConvexHull)
	{
		DebugCollector_AddShapeHullEdges (out, desc, shape, com_xf, JPH::Vec3::sZero (), upm);
		const JPH::Vec3 he = shape->GetLocalBounds ().GetExtent ();
		desc.half_extents_qu[0] = he.GetX () * upm;
		desc.half_extents_qu[1] = he.GetY () * upm;
		desc.half_extents_qu[2] = he.GetZ () * upm;
		return;
	}
	if (shape->GetSubType () == JPH::EShapeSubType::Box)
	{
		const JPH::Vec3 he = static_cast<const JPH::BoxShape *> (shape)->GetHalfExtent ();
		desc.shape_type = QR_PHYS_DEBUG_SHAPE_BOX;
		desc.half_extents_qu[0] = he.GetX () * upm;
		desc.half_extents_qu[1] = he.GetY () * upm;
		desc.half_extents_qu[2] = he.GetZ () * upm;
		return;
	}
	desc.shape_type = QR_PHYS_DEBUG_SHAPE_AABB;
	for (int a = 0; a < 3; a++)
		desc.half_extents_qu[a] = 0.5f * (desc.bounds_max_qu[a] - desc.bounds_min_qu[a]);
}

uint32_t BuildChunkCommonFlags (bool sleeping, bool wall_pinned, bool is_weapon, bool is_heavy, bool promoted)
{
	uint32_t flags = 0u;
	if (sleeping)
		flags |= QR_PHYS_DEBUG_FLAG_SLEEPING;
	if (wall_pinned)
		flags |= QR_PHYS_DEBUG_FLAG_WALL_PINNED;
	if (is_weapon)
		flags |= QR_PHYS_DEBUG_FLAG_WEAPON_PROP;
	if (is_heavy)
		flags |= QR_PHYS_DEBUG_FLAG_HEAVY_REMNANT;
	if (promoted)
		flags |= QR_PHYS_DEBUG_FLAG_PROMOTED_STATIC;
	return flags;
}

void CollectSingleDynamicChunkCollider (const ChunkSlot &slot, const JPH::BodyLockInterface &bli,
                                        DebugColliderCollector &out)
{
	if (!slot.active || slot.body_id.IsInvalid ())
		return;
	JPH::BodyLockRead lock (bli, slot.body_id);
	if (!lock.Succeeded ())
		return;

	const JPH::Body &body = lock.GetBody ();
	const float      upm = UnitsPerMeter ();
	const JPH::RVec3 p = body.GetPosition ();
	const JPH::Quat  q = body.GetRotation ();

	qr_physics_debug_collider_t desc {};
	desc.category = QR_PHYS_DEBUG_CAT_CHUNK_DYNAMIC;
	desc.flags = BuildChunkCommonFlags (!body.IsActive (), false, slot.is_weapon_prop, slot.is_heavy_remnant, false);
	desc.source_id = slot.spawn_seq;
	DebugCollector_SetBoundsFromAABox (body.GetWorldSpaceBounds (), upm, desc);
	desc.pos_qu[0] = static_cast<float> (p.GetX ()) * upm;
	desc.pos_qu[1] = static_cast<float> (p.GetY ()) * upm;
	desc.pos_qu[2] = static_cast<float> (p.GetZ ()) * upm;
	desc.rot_quat[0] = q.GetX ();
	desc.rot_quat[1] = q.GetY ();
	desc.rot_quat[2] = q.GetZ ();
	desc.rot_quat[3] = q.GetW ();
	FillChunkShapeDebugInfo (body.GetShape (), body.GetCenterOfMassTransform (), upm, out, desc);
	DebugCollector_AddCollider (out, desc);
}

void CollectSingleFrozenChunkCollider (const FrozenChunk &fc, DebugColliderCollector &out)
{
	const float upm = UnitsPerMeter ();

	qr_physics_debug_collider_t desc {};
	desc.category = QR_PHYS_DEBUG_CAT_CHUNK_FROZEN;
	desc.flags = BuildChunkCommonFlags (true, fc.wall_pinned, fc.is_weapon_prop, fc.is_heavy_remnant,
	                                    fc.promoted_to_static);
	desc.source_id = fc.unique_slot_id;
	DebugCollector_SetBoundsFromAABox (fc.world_bounds_m, upm, desc);
	desc.pos_qu[0] = static_cast<float> (fc.pos_m.GetX ()) * upm;
	desc.pos_qu[1] = static_cast<float> (fc.pos_m.GetY ()) * upm;
	desc.pos_qu[2] = static_cast<float> (fc.pos_m.GetZ ()) * upm;
	desc.rot_quat[0] = fc.rot.GetX ();
	desc.rot_quat[1] = fc.rot.GetY ();
	desc.rot_quat[2] = fc.rot.GetZ ();
	desc.rot_quat[3] = fc.rot.GetW ();

	const JPH::Vec3   com_off = fc.shape ? (fc.rot * fc.shape->GetCenterOfMass ()) : JPH::Vec3::sZero ();
	const JPH::RMat44 com_xf = JPH::RMat44::sRotationTranslation (fc.rot, fc.pos_m + com_off);
	FillChunkShapeDebugInfo (fc.shape.GetPtr (), com_xf, upm, out, desc);
	DebugCollector_AddCollider (out, desc);
}

void ChunksInternal_CollectDebugColliders (uint32_t mask, DebugColliderCollector &out)
{
	PhysicsWorldState &w = GetWorldState ();
	if ((mask & QR_PHYS_DEBUG_DYNAMIC_CHUNKS) != 0u && w.initialized && w.physics_system)
	{
		const JPH::BodyLockInterface &bli = w.physics_system->GetBodyLockInterface ();
		for (const ChunkSlot &slot : g_chunks)
			CollectSingleDynamicChunkCollider (slot, bli, out);
	}
	if ((mask & QR_PHYS_DEBUG_FROZEN_CHUNKS) != 0u)
	{
		for (const FrozenChunk &fc : g_frozen_chunks)
			CollectSingleFrozenChunkCollider (fc, out);
	}
}

struct DismemberSpawnPrep
{
	uint32_t           num_bones = 1u;
	std::vector<float> skin_mats;
	float              base_vel_qu[3] {};
	qr_cut_piece_t     init {};
};

bool PrepareDismemberSpawn (const qr_ragdoll_spawn_desc_t *desc, DismemberSpawnPrep &out)
{
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system || !desc || !desc->surfaces || desc->num_surfaces == 0u)
		return false;
	if (!desc->rig && !desc->template_verts)
		return false;

	out.num_bones = desc->rig ? std::max<uint32_t> (1u, desc->rig->num_bones) : 1u;
	std::vector<float> world_mats (static_cast<size_t> (out.num_bones) * 12u, 0.0f);
	out.skin_mats.assign (static_cast<size_t> (out.num_bones) * 12u, 0.0f);
	if (desc->rig)
	{
		RagdollInternal_EvalPoseSkinMats (*desc->rig, desc->pose1, desc->pose2, desc->blend, desc->curr_entity_mat12,
		                                  world_mats.data (), out.skin_mats.data ());
	}
	else
	{
		std::memcpy (out.skin_mats.data (), desc->curr_entity_mat12, 12u * sizeof (float));
	}

	const float dt = std::clamp (desc->entity_dt > 1e-4f ? desc->entity_dt : 0.05f, 0.016f, 0.1f);
	out.base_vel_qu[0] = ((desc->curr_entity_mat12[3] - desc->prev_entity_mat12[3]) / dt) * 0.45f;
	out.base_vel_qu[1] = ((desc->curr_entity_mat12[7] - desc->prev_entity_mat12[7]) / dt) * 0.45f;
	out.base_vel_qu[2] = ((desc->curr_entity_mat12[11] - desc->prev_entity_mat12[11]) / dt) * 0.45f;

	qr_cut_mesh_in_t cin {};
	cin.rig = desc->rig;
	cin.template_verts = desc->template_verts;
	cin.num_template_verts = desc->num_template_verts;
	cin.surfaces = desc->surfaces;
	cin.num_surfaces = desc->num_surfaces;
	for (int k = 0; k < 4; k++)
		cin.meat_uv_box[k] = desc->meat_uv_box[k];
	cin.ref_positions_xyz = desc->ref_positions_xyz;
	return QR_MeshCut_BuildInitialPiece (&cin, &out.init) != 0;
}

int SpawnWeaponPieceArray (const DismemberSpawnPrep &prep, const qr_ragdoll_spawn_desc_t &desc,
                           qr_cut_piece_t *weapons, int w_count)
{
	int spawned = 0;
	for (int i = 0; i < w_count; i++)
	{
		const ChunkSpawnReq wreq {&weapons[i], prep.skin_mats.data (), prep.num_bones, desc.model_key, desc.skinnum,
		                          4.5f,        prep.base_vel_qu,       &desc.impulse,  desc.impulse_scale, true};
		spawned += ChunksInternal_SpawnPiece (wreq);
	}
	QR_MeshCut_FreePieces (weapons, static_cast<uint32_t> (std::max (0, w_count)));
	return spawned;
}

int SpawnPresetOrRigChunks (const DismemberSpawnPrep &prep, const qr_ragdoll_spawn_desc_t &desc,
                              qr_cut_piece_t *init_body, qr_cut_piece_t *pieces, qr_cut_piece_t *weapons, int &io_wc)
{
	const qr_dismember_zone_t zone = static_cast<qr_dismember_zone_t> (desc.impulse.dismember_zone);
	const bool                is_md5 = (desc.rig != nullptr && desc.rig->is_native_md5 != 0u);
	int                       body_mod = 0;
	if (desc.preset && QR_DismemberPresets_HasSeverableCuts (desc.preset))
	{
		if (desc.rig != nullptr)
			io_wc = QR_MeshCut_ExtractDetachedWeapons (desc.rig, init_body, weapons, 4u, &body_mod);
		const uint32_t                 rem_w = (io_wc < 4) ? static_cast<uint32_t> (4 - io_wc) : 0u;
		int                            preset_w = 0;
		const qr_cut_preset_zone_req_t zreq {desc.rig, init_body, desc.preset, desc.meat_uv_box, zone};
		qr_cut_preset_zone_out_t       zout {pieces, (rem_w > 0u) ? (weapons + io_wc) : nullptr, &preset_w,
		                                     QR_CUT_MAX_PIECES, rem_w};
		const int                      cnt = QR_MeshCut_ApplyPresetZone (&zreq, &zout);
		io_wc += preset_w;
		return cnt;
	}
	if (desc.rig != nullptr)
	{
		io_wc = QR_MeshCut_ExtractDetachedWeapons (desc.rig, init_body, weapons, 4u, &body_mod);
		if (!is_md5)
			QR_MeshCut_SanitizeClassicBodyWeights (desc.rig, init_body);
		return QR_MeshCut_DismemberPieceZone (desc.rig, init_body, zone, desc.meat_uv_box, pieces, QR_CUT_MAX_PIECES);
	}
	(void)prep;
	return 0;
}

static bool IsFiniteChunkVec3 (const float v[3])
{
	return std::isfinite (v[0]) && std::isfinite (v[1]) && std::isfinite (v[2]);
}

static JPH::Quat SanitizeChunkQuat (const float q[4])
{
	if (!std::isfinite (q[0]) || !std::isfinite (q[1]) || !std::isfinite (q[2]) || !std::isfinite (q[3]))
		return JPH::Quat::sIdentity ();
	const JPH::Quat out (q[0], q[1], q[2], q[3]);
	return (out.LengthSq () > 1e-8f) ? out.Normalized () : JPH::Quat::sIdentity ();
}

static void BuildTransformFromPosRotQu (const JPH::RVec3 &pos_m, const JPH::Quat &rot, float out_pos_qu[3],
                                        QrTransform &out_xf)
{
	const JPH::Mat44 m = JPH::Mat44::sRotation (rot);
	for (int c = 0; c < 3; c++)
	{
		const JPH::Vec4 col = m.GetColumn4 (c);
		out_xf.matrix[0][c] = col.GetX ();
		out_xf.matrix[1][c] = col.GetY ();
		out_xf.matrix[2][c] = col.GetZ ();
	}
	out_pos_qu[0] = static_cast<float> (pos_m.GetX ()) * UnitsPerMeter ();
	out_pos_qu[1] = static_cast<float> (pos_m.GetY ()) * UnitsPerMeter ();
	out_pos_qu[2] = static_cast<float> (pos_m.GetZ ()) * UnitsPerMeter ();
	out_xf.matrix[0][3] = out_pos_qu[0];
	out_xf.matrix[1][3] = out_pos_qu[1];
	out_xf.matrix[2][3] = out_pos_qu[2];
}

static void AccumulateHullBounds (const std::vector<QrVertex> &verts, float min_p[3], float max_p[3], size_t &total_v)
{
	for (const QrVertex &qv : verts)
	{
		if (!IsFiniteChunkVec3 (qv.position))
			continue;
		for (int a = 0; a < 3; a++)
		{
			min_p[a] = std::min (min_p[a], qv.position[a]);
			max_p[a] = std::max (max_p[a], qv.position[a]);
		}
		total_v++;
	}
}

static void SampleHullPoints (const std::vector<QrVertex> &verts, size_t step, std::vector<JPH::Vec3> &out_hull_m,
                              size_t &cursor)
{
	for (const QrVertex &qv : verts)
	{
		if (!IsFiniteChunkVec3 (qv.position))
			continue;
		if ((cursor % step) == 0u && out_hull_m.size () < QR_CUT_MAX_HULL_POINTS)
		{
			out_hull_m.emplace_back (qv.position[0] * MetersPerUnit (),
			                         qv.position[1] * MetersPerUnit (),
			                         qv.position[2] * MetersPerUnit ());
		}
		cursor++;
	}
}

static void BuildChunkHullFromVerts (const std::vector<std::vector<QrVertex>> &surf_verts,
                                     const std::vector<QrVertex> &cap_verts,
                                     std::vector<JPH::Vec3> &out_hull_m, float out_he_qu[3])
{
	float  min_p[3] {1e30f, 1e30f, 1e30f};
	float  max_p[3] {-1e30f, -1e30f, -1e30f};
	size_t total_v = 0u;
	for (const auto &sv : surf_verts)
		AccumulateHullBounds (sv, min_p, max_p, total_v);
	AccumulateHullBounds (cap_verts, min_p, max_p, total_v);

	out_hull_m.clear ();
	if (total_v == 0u)
	{
		out_he_qu[0] = out_he_qu[1] = out_he_qu[2] = 2.0f;
		return;
	}
	for (int a = 0; a < 3; a++)
		out_he_qu[a] = std::max (2.0f, 0.5f * (max_p[a] - min_p[a]));

	const size_t step = std::max<size_t> (1u, total_v / QR_CUT_MAX_HULL_POINTS);
	size_t       cursor = 0u;
	for (const auto &sv : surf_verts)
		SampleHullPoints (sv, step, out_hull_m, cursor);
	SampleHullPoints (cap_verts, step, out_hull_m, cursor);
}

static void CopyDynamicChunkToRecord (const ChunkSlot &s, const JPH::BodyInterface &bi, SavedChunkRecord &rec)
{
	rec.model_key = s.model_key;
	rec.skinnum = s.skinnum;
	rec.is_frozen = false;
	const JPH::RVec3 p = bi.GetPosition (s.body_id);
	const JPH::Quat  r = bi.GetRotation (s.body_id);
	const JPH::Vec3  lv = bi.GetLinearVelocity (s.body_id);
	const JPH::Vec3  av = bi.GetAngularVelocity (s.body_id);
	rec.pos_m[0] = static_cast<float> (p.GetX ());
	rec.pos_m[1] = static_cast<float> (p.GetY ());
	rec.pos_m[2] = static_cast<float> (p.GetZ ());
	rec.rot[0] = r.GetX ();
	rec.rot[1] = r.GetY ();
	rec.rot[2] = r.GetZ ();
	rec.rot[3] = r.GetW ();
	rec.lin_vel_m[0] = lv.GetX ();
	rec.lin_vel_m[1] = lv.GetY ();
	rec.lin_vel_m[2] = lv.GetZ ();
	rec.ang_vel_m[0] = av.GetX ();
	rec.ang_vel_m[1] = av.GetY ();
	rec.ang_vel_m[2] = av.GetZ ();
	rec.mass_kg = s.mass_kg;
	rec.age_sec = s.age_sec;
	rec.settle_sec = s.settle_sec;
	rec.mover_hold_sec = s.mover_hold_sec;
	rec.cluster = s.cluster;
	rec.in_liquid = s.in_liquid;
	rec.sleeping = !bi.IsActive (s.body_id);
	rec.is_weapon_prop = s.is_weapon_prop;
	rec.is_heavy_remnant = s.is_heavy_remnant;
	rec.surf_verts = s.surf_verts;
	rec.surf_indices = s.surf_indices;
	rec.cap_verts = s.cap_verts;
	rec.cap_indices = s.cap_indices;
}

static void CopyFrozenChunkToRecord (const FrozenChunk &fc, SavedChunkRecord &rec)
{
	rec.model_key = fc.model_key;
	rec.skinnum = fc.skinnum;
	rec.is_frozen = true;
	rec.pos_m[0] = static_cast<float> (fc.pos_m.GetX ());
	rec.pos_m[1] = static_cast<float> (fc.pos_m.GetY ());
	rec.pos_m[2] = static_cast<float> (fc.pos_m.GetZ ());
	rec.rot[0] = fc.rot.GetX ();
	rec.rot[1] = fc.rot.GetY ();
	rec.rot[2] = fc.rot.GetZ ();
	rec.rot[3] = fc.rot.GetW ();
	rec.mass_kg = fc.mass_kg;
	rec.cluster = fc.cluster;
	rec.sleeping = true;
	rec.is_weapon_prop = fc.is_weapon_prop;
	rec.is_heavy_remnant = fc.is_heavy_remnant;
	rec.allow_static_promote = fc.allow_static_promote;
	rec.wall_pinned = fc.wall_pinned;
	rec.surf_verts = fc.surf_verts;
	rec.surf_indices = fc.surf_indices;
	rec.cap_verts = fc.cap_verts;
	rec.cap_indices = fc.cap_indices;
}

void ChunksInternal_CollectSaveRecords (std::vector<SavedChunkRecord> &out)
{
	out.clear ();
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system)
		return;
	const JPH::BodyInterface &bi = w.physics_system->GetBodyInterface ();
	for (const auto &s : g_chunks)
	{
		if (!s.active || s.body_id.IsInvalid ())
			continue;
		SavedChunkRecord rec;
		CopyDynamicChunkToRecord (s, bi, rec);
		out.push_back (std::move (rec));
	}
	for (const auto &fc : g_frozen_chunks)
	{
		SavedChunkRecord rec;
		CopyFrozenChunkToRecord (fc, rec);
		out.push_back (std::move (rec));
	}
}

static bool RestoreDynamicChunkRecord (SavedChunkRecord &rec, const void *resolved_model_key,
                                       const JPH::RVec3 &pos_m, const JPH::Quat &rot,
                                       const JPH::RefConst<JPH::Shape> &shape, float mass_kg)
{
	PhysicsWorldState  &w = GetWorldState ();
	JPH::BodyInterface &bi = w.physics_system->GetBodyInterface ();
	ChunkSlot          *slot = AllocateChunkSlot (bi);
	if (!slot)
		return false;

	const ChunkBodyOpts body_opts {
		mass_kg,
		rec.is_weapon_prop,
		rec.is_heavy_remnant,
		rec.sleeping ? JPH::EActivation::DontActivate : JPH::EActivation::Activate,
	};
	slot->body_id = CreateChunkBodyEx (bi, shape, pos_m, rot, body_opts);
	if (slot->body_id.IsInvalid ())
	{
		RetireChunkSlot (*slot);
		return false;
	}
	if (!rec.sleeping)
	{
		const JPH::Vec3 lv = IsFiniteChunkVec3 (rec.lin_vel_m)
		                         ? JPH::Vec3 (rec.lin_vel_m[0], rec.lin_vel_m[1], rec.lin_vel_m[2])
		                         : JPH::Vec3::sZero ();
		const JPH::Vec3 av = IsFiniteChunkVec3 (rec.ang_vel_m)
		                         ? JPH::Vec3 (rec.ang_vel_m[0], rec.ang_vel_m[1], rec.ang_vel_m[2])
		                         : JPH::Vec3::sZero ();
		bi.SetLinearAndAngularVelocity (slot->body_id, lv, av);
	}
	slot->active = true;
	slot->model_key = resolved_model_key;
	slot->skinnum = rec.skinnum;
	slot->shape = shape;
	slot->mass_kg = mass_kg;
	slot->age_sec = std::isfinite (rec.age_sec) ? std::max (0.0, rec.age_sec) : 0.0;
	slot->last_impact_sound_age = slot->age_sec;
	slot->impact_sound_count = 3;
	slot->settle_sec = std::isfinite (rec.settle_sec) ? std::max (0.0f, rec.settle_sec) : 0.0f;
	slot->mover_hold_sec = std::isfinite (rec.mover_hold_sec) ? std::max (0.0f, rec.mover_hold_sec) : 0.0f;
	slot->sleeping = rec.sleeping;
	slot->synced_at_rest = rec.sleeping;
	slot->in_liquid = rec.in_liquid;
	slot->cluster = rec.cluster;
	slot->is_weapon_prop = rec.is_weapon_prop;
	slot->is_heavy_remnant = rec.is_heavy_remnant;
	slot->last_wake_gen = 0u;
	slot->spawn_seq = g_chunk_seq++;
	slot->surf_verts = std::move (rec.surf_verts);
	slot->surf_indices = std::move (rec.surf_indices);
	slot->cap_verts = std::move (rec.cap_verts);
	slot->cap_indices = std::move (rec.cap_indices);
	BuildChunkViews (slot->surf_verts, slot->surf_indices, slot->cap_verts, slot->cap_indices, slot->surf_views,
	                 slot->cap_view);
	UpdateChunkTransformFromJolt (*slot, bi);
	for (int k = 0; k < 3; k++)
		slot->prev_pos_qu[k] = slot->curr_pos_qu[k];
	return true;
}

static bool RestoreFrozenChunkRecord (SavedChunkRecord &rec, const void *resolved_model_key,
                                      const JPH::RVec3 &pos_m, const JPH::Quat &rot,
                                      const JPH::RefConst<JPH::Shape> &shape, float mass_kg)
{
	EvictOneFrozenChunkIfFull ();
	g_frozen_chunks.emplace_back ();
	FrozenChunk &fc = g_frozen_chunks.back ();
	fc.unique_slot_id = g_frozen_seq++;
	if (g_frozen_seq == 0u)
		g_frozen_seq = 1u;
	fc.model_key = resolved_model_key;
	fc.skinnum = rec.skinnum;
	fc.pos_m = pos_m;
	fc.rot = rot;
	BuildTransformFromPosRotQu (pos_m, rot, fc.pos_qu, fc.render_transform);
	fc.shape = shape;
	fc.world_bounds_m = shape->GetLocalBounds ().Transformed (JPH::Mat44::sRotationTranslation (rot, JPH::Vec3 (pos_m)));
	fc.mass_kg = mass_kg;
	fc.cluster = rec.cluster;
	fc.is_weapon_prop = rec.is_weapon_prop;
	fc.is_heavy_remnant = rec.is_heavy_remnant;
	fc.allow_static_promote = rec.allow_static_promote;
	fc.promoted_to_static = false;
	fc.wall_pinned = rec.wall_pinned;
	fc.surf_verts = std::move (rec.surf_verts);
	fc.surf_indices = std::move (rec.surf_indices);
	fc.cap_verts = std::move (rec.cap_verts);
	fc.cap_indices = std::move (rec.cap_indices);
	BuildChunkViews (fc.surf_verts, fc.surf_indices, fc.cap_verts, fc.cap_indices, fc.surf_views, fc.cap_view);
	GridInsertFrozenChunk (static_cast<uint32_t> (g_frozen_chunks.size () - 1u));
	return true;
}

bool ChunksInternal_RestoreFromRecord (SavedChunkRecord &rec, const void *resolved_model_key)
{
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system || !IsFiniteChunkVec3 (rec.pos_m))
		return false;

	const JPH::RVec3       pos_m (rec.pos_m[0], rec.pos_m[1], rec.pos_m[2]);
	const JPH::Quat        rot = SanitizeChunkQuat (rec.rot);
	const float            mass_kg = std::isfinite (rec.mass_kg)
	                                     ? (rec.is_heavy_remnant ? std::clamp (rec.mass_kg, 10.0f, 55.0f)
	                                                             : std::clamp (rec.mass_kg, 1.2f, 35.0f))
	                                     : 5.0f;
	std::vector<JPH::Vec3> hull_pts_m;
	float                  he_qu[3] {};
	BuildChunkHullFromVerts (rec.surf_verts, rec.cap_verts, hull_pts_m, he_qu);
	JPH::RefConst<JPH::Shape> shape = BuildChunkShape (hull_pts_m, he_qu);
	if (!shape)
		return false;

	if (rec.is_frozen)
		return RestoreFrozenChunkRecord (rec, resolved_model_key, pos_m, rot, shape, mass_kg);
	return RestoreDynamicChunkRecord (rec, resolved_model_key, pos_m, rot, shape, mass_kg);
}

} // namespace qr_phys

extern "C" {

int QR_PhysicsCore_SpawnDismemberedChunks (const qr_ragdoll_spawn_desc_t *desc)
{
	using namespace qr_phys;
	DismemberSpawnPrep prep {};
	if (!PrepareDismemberSpawn (desc, prep))
		return 0;

	std::array<qr_cut_piece_t, 4>                   weapons {};
	std::array<qr_cut_piece_t, QR_CUT_MAX_PIECES>   pieces {};
	int                                             w_count = 0;
	const int                                       count =
	    SpawnPresetOrRigChunks (prep, *desc, &prep.init, pieces.data (), weapons.data (), w_count);
	QR_MeshCut_FreePiece (&prep.init);

	int                       spawned = SpawnWeaponPieceArray (prep, *desc, weapons.data (), w_count);
	const qr_dismember_zone_t zone = static_cast<qr_dismember_zone_t> (desc->impulse.dismember_zone);
	int                       limb_count = 0;
	for (int i = 0; i < count; i++)
		limb_count += (pieces[i].root_part != 0) ? 1 : 0;
	const bool  split_remnant = (zone != QR_DISMEMBER_FULL && count >= 2 && limb_count > 0);
	const float limb_mass = split_remnant
	                            ? std::max (2.0f, (0.45f * desc->total_mass_kg) / static_cast<float> (limb_count))
	                            : std::max (2.0f, desc->total_mass_kg / std::max (1, count));
	const float remnant_mass = std::max (4.0f, 0.55f * desc->total_mass_kg);
	for (int i = 0; i < count; i++)
	{
		const bool          heavy = split_remnant && (pieces[i].root_part == 0);
		const ChunkSpawnReq req {&pieces[i], prep.skin_mats.data (), prep.num_bones, desc->model_key, desc->skinnum,
		                         heavy ? remnant_mass : limb_mass, prep.base_vel_qu, &desc->impulse,
		                         desc->impulse_scale, false, heavy};
		spawned += ChunksInternal_SpawnPiece (req);
	}
	QR_MeshCut_FreePieces (pieces.data (), static_cast<uint32_t> (count));
	return spawned;
}

int QR_PhysicsCore_SpawnDetachedWeaponsOnly (const qr_ragdoll_spawn_desc_t *desc)
{
	using namespace qr_phys;
	DismemberSpawnPrep prep {};
	if (!PrepareDismemberSpawn (desc, prep))
		return 0;

	std::array<qr_cut_piece_t, 4> weapons {};
	int                           body_mod = 0;
	int                           w_count = 0;
	if (desc->rig != nullptr)
		w_count = QR_MeshCut_ExtractDetachedWeapons (desc->rig, &prep.init, weapons.data (), 4u, &body_mod);
	if ((desc->rig == nullptr || desc->rig->is_native_md5 == 0u) && desc->preset &&
	    QR_DismemberPresets_HasKind (desc->preset, QR_CUT_KIND_WEAPON))
	{
		const uint32_t rem_w = (w_count < 4) ? static_cast<uint32_t> (4 - w_count) : 0u;
		if (rem_w > 0u)
			w_count += QR_MeshCut_ApplyPresetWeapons (desc->rig, desc->preset, &prep.init, desc->meat_uv_box,
			                                          weapons.data () + w_count, rem_w, nullptr);
	}
	QR_MeshCut_FreePiece (&prep.init);
	return SpawnWeaponPieceArray (prep, *desc, weapons.data (), w_count);
}

void QR_PhysicsCore_UpdateChunks (float dt, int max_chunks)
{
	using namespace qr_phys;
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system)
		return;

	JPH::BodyInterface &bi = w.physics_system->GetBodyInterface ();
	EnforceMaxChunkLimit (max_chunks, bi);
	for (auto &s : g_chunks)
	{
		if (s.active && !s.body_id.IsInvalid ())
			(void)UpdateSingleActiveChunk (s, bi, dt);
	}
}

int QR_PhysicsCore_GetChunkRender (uint32_t slot_idx, qr_chunk_render_t *out_render)
{
	using namespace qr_phys;
	if (slot_idx >= QR_MAX_ACTIVE_CHUNKS || !out_render)
		return 0;
	const ChunkSlot &s = g_chunks[slot_idx];
	if (!s.active)
	{
		*out_render = {};
		return 0;
	}
	const ChunkRenderSrc src {slot_idx, s.model_key, s.skinnum,   s.render_transform, s.prev_pos_qu,
	                          s.curr_pos_qu, s.age_sec, s.sleeping, s.cluster,       s.surf_views,
	                          s.cap_view,    s.is_weapon_prop, false};
	FillChunkRender (*out_render, src);
	return 1;
}

uint32_t QR_PhysicsCore_GetDynamicChunkCount (void)
{
	return qr_phys::ChunksInternal_CountDynamic ();
}

uint32_t QR_PhysicsCore_GetFrozenChunkCount (void)
{
	return static_cast<uint32_t> (qr_phys::g_frozen_chunks.size ());
}

int QR_PhysicsCore_GetFrozenChunkRender (uint32_t frozen_idx, qr_chunk_render_t *out_render)
{
	using namespace qr_phys;
	if (frozen_idx >= g_frozen_chunks.size () || !out_render)
		return 0;
	const FrozenChunk   &fc = g_frozen_chunks[frozen_idx];
	const ChunkRenderSrc src {fc.unique_slot_id, fc.model_key, fc.skinnum,   fc.render_transform, fc.pos_qu,
	                          fc.pos_qu,         0.0,          true,         fc.cluster,       fc.surf_views,
	                          fc.cap_view,       fc.is_weapon_prop, fc.promoted_to_static};
	FillChunkRender (*out_render, src);
	return 1;
}

void QR_PhysicsCore_SetFrozenChunkCluster (uint32_t frozen_idx, int cluster)
{
	using namespace qr_phys;
	if (frozen_idx < g_frozen_chunks.size ())
		g_frozen_chunks[frozen_idx].cluster = cluster;
}

void QR_PhysicsCore_GetFrozenStaticState (uint32_t *out_promoted, uint32_t *out_pending, uint64_t *out_mut_gen)
{
	using namespace qr_phys;
	uint32_t promoted = 0u;
	uint32_t pending = 0u;
	for (const FrozenChunk &fc : g_frozen_chunks)
	{
		if (fc.promoted_to_static)
			promoted++;
		else if (fc.allow_static_promote)
			pending++;
	}
	if (out_promoted)
		*out_promoted = promoted;
	if (out_pending)
		*out_pending = pending;
	if (out_mut_gen)
		*out_mut_gen = g_frozen_static_mut_gen;
}

void QR_PhysicsCore_PromoteFrozenChunksToStatic (void)
{
	using namespace qr_phys;
	for (FrozenChunk &fc : g_frozen_chunks)
	{
		if (fc.allow_static_promote)
			fc.promoted_to_static = true;
	}
}

void QR_PhysicsCore_ResetFrozenStaticPromotion (void)
{
	using namespace qr_phys;
	bool changed = false;
	for (FrozenChunk &fc : g_frozen_chunks)
	{
		if (fc.promoted_to_static)
		{
			fc.promoted_to_static = false;
			changed = true;
		}
	}
	if (changed)
		BumpFrozenStaticMutGen ();
}

int QR_PhysicsCore_PopChunkImpact (qr_chunk_impact_t *out_impact)
{
	using namespace qr_phys;
	if (g_impact_queue.empty ())
		return 0;

	const qr_chunk_impact_t front = g_impact_queue.front ();
	g_impact_queue.pop_front ();
	if (out_impact)
		*out_impact = front;
	return 1;
}

void QR_PhysicsCore_SetChunkEnv (uint32_t slot_idx, int in_liquid, int cluster)
{
	using namespace qr_phys;
	if (slot_idx >= QR_MAX_ACTIVE_CHUNKS)
		return;
	ChunkSlot &s = g_chunks[slot_idx];
	if (!s.active)
		return;
	s.in_liquid = in_liquid ? 1 : 0;
	s.cluster = cluster;
}

int QR_PhysicsCore_ApplyExplosionEx (const qr_physics_explosion_desc_t *desc, qr_physics_explosion_out_t *out)
{
	using namespace qr_phys;
	if (out && out->sever_count)
		*out->sever_count = 0;
	if (!desc || desc->radius_qu <= 1.0f)
		return 0;

	const float mins_qu[3] = {desc->pos_qu[0] - desc->radius_qu, desc->pos_qu[1] - desc->radius_qu,
	                          desc->pos_qu[2] - desc->radius_qu};
	const float maxs_qu[3] = {desc->pos_qu[0] + desc->radius_qu, desc->pos_qu[1] + desc->radius_qu,
	                          desc->pos_qu[2] + desc->radius_qu};
	QR_PhysicsCore_WakeBodiesInBox (mins_qu, maxs_qu);

	int retired = 0;
	ChunksInternal_ApplyBlast (desc->pos_qu, desc->radius_qu, desc->damage);
	RagdollInternal_ApplyBlast (desc, out, &retired);
	if (desc->affect_rigid_bodies != 0)
		RigidBodiesInternal_ApplyBlast (desc);
	return retired;
}

int QR_PhysicsCore_ApplyExplosion (const float pos_qu[3], float radius_qu, float damage, int allow_dismember,
                                   int *out_retired_ents, int max_retired)
{
	if (!pos_qu)
		return 0;
	const qr_physics_explosion_desc_t desc {
		{pos_qu[0], pos_qu[1], pos_qu[2]},
		radius_qu,
		damage,
		qr_phys::GetWorldState ().config.default_explosion_weapon_class,
		0,
		allow_dismember,
		1,
	};
	qr_physics_explosion_out_t out {out_retired_ents, nullptr, nullptr, max_retired, 0};
	return QR_PhysicsCore_ApplyExplosionEx (&desc, &out);
}

} // extern "C"
