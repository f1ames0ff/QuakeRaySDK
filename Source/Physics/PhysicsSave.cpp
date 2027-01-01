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

#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace qr_phys
{

namespace
{

constexpr uint32_t kSnapshotMagic = 0x51525053u; // 'QRPS'
constexpr uint32_t kSnapshotVersion = 1u;
constexpr uint32_t kMaxModels = 4096u;
constexpr uint32_t kMaxRecords = 8192u;
constexpr uint32_t kMaxBodies = 128u;
constexpr uint32_t kMaxSurfaces = 256u;
constexpr uint32_t kMaxVertsPerSurf = 65536u;
constexpr uint32_t kMaxIndicesPerSurf = 262144u;
constexpr uint32_t kMaxStringLen = 512u;
constexpr size_t   kMaxSnapshotBytes = 64u * 1024u * 1024u;

class ByteWriter
{
public:
	bool ok () const
	{
		return m_ok;
	}

	const std::vector<uint8_t> &data () const
	{
		return m_buf;
	}

	void WriteBytes (const void *src, size_t n)
	{
		if (!m_ok || n == 0u)
			return;
		if (m_buf.size () + n > kMaxSnapshotBytes)
		{
			m_ok = false;
			return;
		}
		const auto *p = static_cast<const uint8_t *> (src);
		m_buf.insert (m_buf.end (), p, p + n);
	}

	void WriteU8 (uint8_t v)
	{
		WriteBytes (&v, 1u);
	}

	void WriteU32 (uint32_t v)
	{
		const uint8_t b[4] = {
			static_cast<uint8_t> (v & 0xFFu),
			static_cast<uint8_t> ((v >> 8) & 0xFFu),
			static_cast<uint8_t> ((v >> 16) & 0xFFu),
			static_cast<uint8_t> ((v >> 24) & 0xFFu),
		};
		WriteBytes (b, 4u);
	}

	void WriteI32 (int32_t v)
	{
		WriteU32 (static_cast<uint32_t> (v));
	}

	void WriteU64 (uint64_t v)
	{
		WriteU32 (static_cast<uint32_t> (v & 0xFFFFFFFFull));
		WriteU32 (static_cast<uint32_t> ((v >> 32) & 0xFFFFFFFFull));
	}

	void WriteF32 (float v)
	{
		uint32_t bits = 0u;
		std::memcpy (&bits, &v, sizeof (bits));
		WriteU32 (bits);
	}

	void WriteF64 (double v)
	{
		uint64_t bits = 0ull;
		std::memcpy (&bits, &v, sizeof (bits));
		WriteU64 (bits);
	}

	void WriteF32Array (const float *arr, size_t n)
	{
		for (size_t i = 0u; i < n; i++)
			WriteF32 (arr[i]);
	}

	void WriteString (const std::string &s)
	{
		if (s.size () > kMaxStringLen)
		{
			m_ok = false;
			return;
		}
		WriteU32 (static_cast<uint32_t> (s.size ()));
		WriteBytes (s.data (), s.size ());
	}

private:
	std::vector<uint8_t> m_buf;
	bool                 m_ok = true;
};

class ByteReader
{
public:
	ByteReader (const uint8_t *buf, size_t size) : m_buf (buf), m_size (size) {}

	bool ok () const
	{
		return m_ok;
	}

	bool ReadBytes (void *dst, size_t n)
	{
		if (!m_ok || n > m_size - m_pos)
		{
			m_ok = false;
			return false;
		}
		if (n > 0u)
			std::memcpy (dst, m_buf + m_pos, n);
		m_pos += n;
		return true;
	}

	uint8_t ReadU8 ()
	{
		uint8_t v = 0u;
		ReadBytes (&v, 1u);
		return v;
	}

	uint32_t ReadU32 ()
	{
		uint8_t b[4] {};
		if (!ReadBytes (b, 4u))
			return 0u;
		return static_cast<uint32_t> (b[0]) | (static_cast<uint32_t> (b[1]) << 8) |
		       (static_cast<uint32_t> (b[2]) << 16) | (static_cast<uint32_t> (b[3]) << 24);
	}

	int32_t ReadI32 ()
	{
		return static_cast<int32_t> (ReadU32 ());
	}

	uint64_t ReadU64 ()
	{
		const uint64_t lo = ReadU32 ();
		const uint64_t hi = ReadU32 ();
		return lo | (hi << 32);
	}

	float ReadF32 ()
	{
		const uint32_t bits = ReadU32 ();
		float          v = 0.0f;
		std::memcpy (&v, &bits, sizeof (v));
		return v;
	}

	double ReadF64 ()
	{
		const uint64_t bits = ReadU64 ();
		double         v = 0.0;
		std::memcpy (&v, &bits, sizeof (v));
		return v;
	}

	void ReadF32Array (float *arr, size_t n)
	{
		for (size_t i = 0u; i < n; i++)
			arr[i] = ReadF32 ();
	}

	std::string ReadString ()
	{
		const uint32_t len = ReadU32 ();
		if (!m_ok || len > kMaxStringLen || len > m_size - m_pos)
		{
			m_ok = false;
			return {};
		}
		std::string s (len, '\0');
		if (len > 0u)
			ReadBytes (s.data (), len);
		return s;
	}

private:
	const uint8_t *m_buf = nullptr;
	size_t         m_size = 0u;
	size_t         m_pos = 0u;
	bool           m_ok = true;
};

struct ModelTable
{
	std::unordered_map<const void *, uint32_t> map;
	std::vector<std::string>                   ids;

	bool ResolveOrAdd (const void *key, qr_physics_model_key_to_id_fn fn, void *ud, uint32_t &out_idx)
	{
		if (!key)
			return false;
		const auto it = map.find (key);
		if (it != map.end ())
		{
			out_idx = it->second;
			return true;
		}
		const char *id = fn (key, ud);
		if (!id || id[0] == '\0' || ids.size () >= kMaxModels)
			return false;
		const std::string id_str (id);
		if (id_str.size () > kMaxStringLen)
			return false;
		out_idx = static_cast<uint32_t> (ids.size ());
		map.emplace (key, out_idx);
		ids.push_back (id_str);
		return true;
	}
};

void WriteCutSurface (ByteWriter &w, const qr_cut_surface_t &surf)
{
	const uint32_t nv = (surf.verts && surf.num_verts > 0u) ? surf.num_verts : 0u;
	const uint32_t ni = (surf.indices && surf.num_indices > 0u) ? surf.num_indices : 0u;
	w.WriteU32 (nv);
	w.WriteU32 (ni);
	for (uint32_t i = 0u; i < nv; i++)
	{
		const qr_cut_vert_t &v = surf.verts[i];
		w.WriteF32Array (v.uv, 2u);
		w.WriteU32 (v.color);
		w.WriteF32Array (v.ref_pos, 3u);
		for (uint32_t k = 0u; k < QR_RIG_MAX_WEIGHTS; k++)
			w.WriteU8 (v.skin.bone_idx[k]);
		w.WriteF32Array (v.skin.weight, QR_RIG_MAX_WEIGHTS);
		w.WriteF32Array (v.skin.bind_pos, 3u);
		w.WriteF32Array (v.skin.bind_normal, 3u);
	}
	for (uint32_t i = 0u; i < ni; i++)
		w.WriteU32 (surf.indices[i]);
}

bool ReadCutSurface (ByteReader &r, qr_cut_surface_t &out)
{
	out = {};
	const uint32_t nv = r.ReadU32 ();
	const uint32_t ni = r.ReadU32 ();
	if (!r.ok () || nv > kMaxVertsPerSurf || ni > kMaxIndicesPerSurf)
		return false;
	if (nv > 0u)
	{
		out.verts = static_cast<qr_cut_vert_t *> (std::calloc (nv, sizeof (qr_cut_vert_t)));
		if (!out.verts)
			return false;
		out.num_verts = nv;
		for (uint32_t i = 0u; i < nv; i++)
		{
			qr_cut_vert_t &v = out.verts[i];
			r.ReadF32Array (v.uv, 2u);
			v.color = r.ReadU32 ();
			r.ReadF32Array (v.ref_pos, 3u);
			for (uint32_t k = 0u; k < QR_RIG_MAX_WEIGHTS; k++)
				v.skin.bone_idx[k] = r.ReadU8 ();
			r.ReadF32Array (v.skin.weight, QR_RIG_MAX_WEIGHTS);
			r.ReadF32Array (v.skin.bind_pos, 3u);
			r.ReadF32Array (v.skin.bind_normal, 3u);
		}
	}
	if (ni > 0u)
	{
		out.indices = static_cast<uint32_t *> (std::malloc (static_cast<size_t> (ni) * sizeof (uint32_t)));
		if (!out.indices)
		{
			std::free (out.verts);
			out = {};
			return false;
		}
		out.num_indices = ni;
		for (uint32_t i = 0u; i < ni; i++)
		{
			const uint32_t idx = r.ReadU32 ();
			if (idx >= nv)
			{
				std::free (out.verts);
				std::free (out.indices);
				out = {};
				return false;
			}
			out.indices[i] = idx;
		}
	}
	return r.ok ();
}

void WriteCutPiece (ByteWriter &w, const qr_cut_piece_t &piece)
{
	w.WriteU64 (piece.part_mask);
	w.WriteI32 (piece.root_part);
	w.WriteU8 (piece.root_bone);
	w.WriteF32Array (piece.bind_com_qu, 3u);
	w.WriteF32Array (piece.half_extents_qu, 3u);
	const uint32_t nh = (piece.num_hull_pts <= QR_CUT_MAX_HULL_POINTS) ? piece.num_hull_pts : 0u;
	w.WriteU32 (nh);
	w.WriteF32Array (piece.hull_pts_local_qu, static_cast<size_t> (nh) * 3u);
	const uint32_t ns = (piece.surfaces && piece.num_surfaces > 0u) ? piece.num_surfaces : 0u;
	w.WriteU32 (ns);
	for (uint32_t s = 0u; s < ns; s++)
		WriteCutSurface (w, piece.surfaces[s]);
	WriteCutSurface (w, piece.meat_cap);
}

bool ReadCutPiece (ByteReader &r, qr_cut_piece_t &out)
{
	out = {};
	out.part_mask = r.ReadU64 ();
	out.root_part = r.ReadI32 ();
	out.root_bone = r.ReadU8 ();
	r.ReadF32Array (out.bind_com_qu, 3u);
	r.ReadF32Array (out.half_extents_qu, 3u);
	const uint32_t nh = r.ReadU32 ();
	if (!r.ok () || nh > QR_CUT_MAX_HULL_POINTS)
		return false;
	out.num_hull_pts = nh;
	r.ReadF32Array (out.hull_pts_local_qu, static_cast<size_t> (nh) * 3u);
	const uint32_t ns = r.ReadU32 ();
	if (!r.ok () || ns > kMaxSurfaces)
		return false;
	if (ns > 0u)
	{
		out.surfaces = static_cast<qr_cut_surface_t *> (std::calloc (ns, sizeof (qr_cut_surface_t)));
		if (!out.surfaces)
			return false;
		out.num_surfaces = ns;
		for (uint32_t s = 0u; s < ns; s++)
		{
			if (!ReadCutSurface (r, out.surfaces[s]))
			{
				QR_MeshCut_FreePiece (&out);
				return false;
			}
		}
	}
	if (!ReadCutSurface (r, out.meat_cap))
	{
		QR_MeshCut_FreePiece (&out);
		return false;
	}
	return r.ok ();
}

void WriteChunkMesh (ByteWriter &w, const std::vector<QrVertex> &verts, const std::vector<uint32_t> &indices)
{
	w.WriteU32 (static_cast<uint32_t> (verts.size ()));
	w.WriteU32 (static_cast<uint32_t> (indices.size ()));
	for (const QrVertex &v : verts)
	{
		w.WriteF32Array (v.position, 3u);
		w.WriteF32Array (v.normal, 3u);
		w.WriteF32Array (v.texCoord, 2u);
		w.WriteU32 (v.packedColor);
	}
	for (uint32_t idx : indices)
		w.WriteU32 (idx);
}

bool ReadChunkMesh (ByteReader &r, std::vector<QrVertex> &verts, std::vector<uint32_t> &indices)
{
	verts.clear ();
	indices.clear ();
	const uint32_t nv = r.ReadU32 ();
	const uint32_t ni = r.ReadU32 ();
	if (!r.ok () || nv > kMaxVertsPerSurf || ni > kMaxIndicesPerSurf)
		return false;
	verts.resize (nv);
	for (uint32_t i = 0u; i < nv; i++)
	{
		QrVertex v {};
		r.ReadF32Array (v.position, 3u);
		r.ReadF32Array (v.normal, 3u);
		r.ReadF32Array (v.texCoord, 2u);
		v.packedColor = r.ReadU32 ();
		verts[i] = v;
	}
	indices.resize (ni);
	for (uint32_t i = 0u; i < ni; i++)
	{
		const uint32_t idx = r.ReadU32 ();
		if (idx >= nv)
			return false;
		indices[i] = idx;
	}
	return r.ok ();
}

void WriteRagdollRecord (ByteWriter &w, uint32_t model_idx, const SavedRagdollRecord &rec)
{
	w.WriteU32 (model_idx);
	w.WriteI32 (rec.entnum);
	w.WriteI32 (rec.skinnum);
	w.WriteI32 (rec.cluster);
	w.WriteI32 (rec.in_liquid);
	w.WriteF32 (rec.total_mass_kg);
	w.WriteF32Array (rec.meat_uv_box, 4u);
	w.WriteU64 (rec.disabled_part_mask);
	w.WriteU64 (rec.severed_preset_cut_mask);
	w.WriteU32 (rec.sever_gen);
	w.WriteF32 (rec.post_death_damage);
	w.WriteF64 (rec.age_sec);
	w.WriteF64 (rec.last_sever_age);
	w.WriteU8 (rec.sleeping ? 1u : 0u);
	w.WriteU8 (rec.is_severed ? 1u : 0u);
	w.WriteU8 (rec.limb_severed ? 1u : 0u);
	w.WriteU8 (rec.weapons_extracted ? 1u : 0u);
	w.WriteU8 (rec.is_large ? 1u : 0u);
	w.WriteU8 (rec.allow_post_death_dismember ? 1u : 0u);
	w.WriteU8 (rec.wall_pin_state);
	w.WriteU32 (rec.pin_part_idx);
	w.WriteF32 (rec.pin_part_radius_m);
	w.WriteF32 (rec.pin_flight_sec);
	w.WriteF32Array (rec.pin_wall_pos_m, 3u);
	w.WriteF32Array (rec.pin_anchor_m, 3u);
	w.WriteF32Array (rec.pin_wall_normal, 3u);
	w.WriteF32Array (rec.pin_dir, 3u);
	w.WriteF32Array (rec.pin_local_com_m, 3u);
	w.WriteU32 (rec.rig_num_parts);
	w.WriteU32 (static_cast<uint32_t> (rec.bodies.size ()));
	for (const SavedRagdollBodyState &b : rec.bodies)
	{
		w.WriteF32Array (b.pos_m, 3u);
		w.WriteF32Array (b.rot, 4u);
		w.WriteF32Array (b.lin_vel_m, 3u);
		w.WriteF32Array (b.ang_vel_m, 3u);
	}
	if (rec.is_severed)
		WriteCutPiece (w, rec.severed_body);
}

struct ParsedRagdoll
{
	uint32_t                    model_idx = 0u;
	SavedRagdollRecord          rec;
	qr_physics_resolved_model_t resolved {};
};

struct ParsedChunk
{
	uint32_t         model_idx = 0u;
	bool             has_model = false;
	SavedChunkRecord rec;
	const void      *resolved_model_key = nullptr;
};

void FreeParsedRagdolls (std::vector<ParsedRagdoll> &list)
{
	for (ParsedRagdoll &item : list)
		QR_MeshCut_FreePiece (&item.rec.severed_body);
	list.clear ();
}

bool ReadRagdollRecord (ByteReader &r, uint32_t model_count, ParsedRagdoll &out)
{
	out.model_idx = r.ReadU32 ();
	if (out.model_idx >= model_count)
		return false;
	SavedRagdollRecord &rec = out.rec;
	rec.entnum = r.ReadI32 ();
	rec.skinnum = r.ReadI32 ();
	rec.cluster = r.ReadI32 ();
	rec.in_liquid = r.ReadI32 ();
	rec.total_mass_kg = r.ReadF32 ();
	r.ReadF32Array (rec.meat_uv_box, 4u);
	rec.disabled_part_mask = r.ReadU64 ();
	rec.severed_preset_cut_mask = r.ReadU64 ();
	rec.sever_gen = r.ReadU32 ();
	rec.post_death_damage = r.ReadF32 ();
	rec.age_sec = r.ReadF64 ();
	rec.last_sever_age = r.ReadF64 ();
	rec.sleeping = r.ReadU8 () != 0u;
	rec.is_severed = r.ReadU8 () != 0u;
	rec.limb_severed = r.ReadU8 () != 0u;
	rec.weapons_extracted = r.ReadU8 () != 0u;
	rec.is_large = r.ReadU8 () != 0u;
	rec.allow_post_death_dismember = r.ReadU8 () != 0u;
	rec.wall_pin_state = r.ReadU8 ();
	rec.pin_part_idx = r.ReadU32 ();
	rec.pin_part_radius_m = r.ReadF32 ();
	rec.pin_flight_sec = r.ReadF32 ();
	r.ReadF32Array (rec.pin_wall_pos_m, 3u);
	r.ReadF32Array (rec.pin_anchor_m, 3u);
	r.ReadF32Array (rec.pin_wall_normal, 3u);
	r.ReadF32Array (rec.pin_dir, 3u);
	r.ReadF32Array (rec.pin_local_com_m, 3u);
	rec.rig_num_parts = r.ReadU32 ();
	const uint32_t body_count = r.ReadU32 ();
	if (!r.ok () || body_count == 0u || body_count > kMaxBodies || rec.entnum < 0)
		return false;
	rec.bodies.resize (body_count);
	for (uint32_t i = 0u; i < body_count; i++)
	{
		SavedRagdollBodyState &b = rec.bodies[i];
		r.ReadF32Array (b.pos_m, 3u);
		r.ReadF32Array (b.rot, 4u);
		r.ReadF32Array (b.lin_vel_m, 3u);
		r.ReadF32Array (b.ang_vel_m, 3u);
	}
	if (rec.is_severed && !ReadCutPiece (r, rec.severed_body))
		return false;
	return r.ok ();
}

void WriteChunkRecord (ByteWriter &w, bool has_model, uint32_t model_idx, const SavedChunkRecord &rec)
{
	w.WriteU8 (has_model ? 1u : 0u);
	w.WriteU32 (model_idx);
	w.WriteI32 (rec.skinnum);
	w.WriteU8 (rec.is_frozen ? 1u : 0u);
	w.WriteF32Array (rec.pos_m, 3u);
	w.WriteF32Array (rec.rot, 4u);
	w.WriteF32Array (rec.lin_vel_m, 3u);
	w.WriteF32Array (rec.ang_vel_m, 3u);
	w.WriteF32 (rec.mass_kg);
	w.WriteF64 (rec.age_sec);
	w.WriteF32 (rec.settle_sec);
	w.WriteF32 (rec.mover_hold_sec);
	w.WriteI32 (rec.cluster);
	w.WriteI32 (rec.in_liquid);
	w.WriteU8 (rec.sleeping ? 1u : 0u);
	w.WriteU8 (rec.is_weapon_prop ? 1u : 0u);
	w.WriteU8 (rec.is_heavy_remnant ? 1u : 0u);
	w.WriteU8 (rec.allow_static_promote ? 1u : 0u);
	w.WriteU8 (rec.wall_pinned ? 1u : 0u);
	const uint32_t ns = static_cast<uint32_t> (rec.surf_verts.size ());
	w.WriteU32 (ns);
	for (uint32_t s = 0u; s < ns; s++)
		WriteChunkMesh (w, rec.surf_verts[s], rec.surf_indices[s]);
	WriteChunkMesh (w, rec.cap_verts, rec.cap_indices);
}

bool ReadChunkRecord (ByteReader &r, uint32_t model_count, ParsedChunk &out)
{
	out.has_model = r.ReadU8 () != 0u;
	out.model_idx = r.ReadU32 ();
	if (out.has_model && out.model_idx >= model_count)
		return false;
	SavedChunkRecord &rec = out.rec;
	rec.skinnum = r.ReadI32 ();
	rec.is_frozen = r.ReadU8 () != 0u;
	r.ReadF32Array (rec.pos_m, 3u);
	r.ReadF32Array (rec.rot, 4u);
	r.ReadF32Array (rec.lin_vel_m, 3u);
	r.ReadF32Array (rec.ang_vel_m, 3u);
	rec.mass_kg = r.ReadF32 ();
	rec.age_sec = r.ReadF64 ();
	rec.settle_sec = r.ReadF32 ();
	rec.mover_hold_sec = r.ReadF32 ();
	rec.cluster = r.ReadI32 ();
	rec.in_liquid = r.ReadI32 ();
	rec.sleeping = r.ReadU8 () != 0u;
	rec.is_weapon_prop = r.ReadU8 () != 0u;
	rec.is_heavy_remnant = r.ReadU8 () != 0u;
	rec.allow_static_promote = r.ReadU8 () != 0u;
	rec.wall_pinned = r.ReadU8 () != 0u;
	const uint32_t ns = r.ReadU32 ();
	if (!r.ok () || ns > kMaxSurfaces)
		return false;
	rec.surf_verts.resize (ns);
	rec.surf_indices.resize (ns);
	for (uint32_t s = 0u; s < ns; s++)
	{
		if (!ReadChunkMesh (r, rec.surf_verts[s], rec.surf_indices[s]))
			return false;
	}
	return ReadChunkMesh (r, rec.cap_verts, rec.cap_indices) && r.ok ();
}

bool ReadModelTable (ByteReader &r, std::vector<std::string> &models)
{
	const uint32_t model_count = r.ReadU32 ();
	if (!r.ok () || model_count > kMaxModels)
		return false;
	models.reserve (model_count);
	for (uint32_t i = 0u; i < model_count; i++)
	{
		std::string id = r.ReadString ();
		if (!r.ok () || id.empty ())
			return false;
		models.push_back (std::move (id));
	}
	return true;
}

bool ReadRagdollRecords (ByteReader &r, uint32_t model_count, std::vector<ParsedRagdoll> &ragdolls)
{
	const uint32_t rag_count = r.ReadU32 ();
	if (!r.ok () || rag_count > QR_MAX_ACTIVE_RAGDOLLS)
		return false;
	ragdolls.resize (rag_count);
	for (uint32_t i = 0u; i < rag_count; i++)
	{
		if (!ReadRagdollRecord (r, model_count, ragdolls[i]))
			return false;
	}
	return true;
}

bool ReadChunkRecords (ByteReader &r, uint32_t model_count, std::vector<ParsedChunk> &chunks)
{
	const uint32_t chunk_count = r.ReadU32 ();
	if (!r.ok () || chunk_count > kMaxRecords)
		return false;
	chunks.resize (chunk_count);
	for (uint32_t i = 0u; i < chunk_count; i++)
	{
		if (!ReadChunkRecord (r, model_count, chunks[i]))
			return false;
	}
	return true;
}

bool ParseAndValidateSnapshot (const uint8_t *buf, size_t size, std::vector<std::string> &models,
                               std::vector<ParsedRagdoll> &ragdolls, std::vector<ParsedChunk> &chunks)
{
	ByteReader r (buf, size);
	if (r.ReadU32 () != kSnapshotMagic || r.ReadU32 () != kSnapshotVersion)
		return false;
	if (!ReadModelTable (r, models))
		return false;
	const uint32_t model_count = static_cast<uint32_t> (models.size ());
	return ReadRagdollRecords (r, model_count, ragdolls) && ReadChunkRecords (r, model_count, chunks) && r.ok ();
}

struct ChunkEntry
{
	bool     has_model = false;
	uint32_t model_idx = 0u;
	size_t   idx = 0u;
};

void CollectSaveEntries (const std::vector<SavedRagdollRecord> &ragdolls, const std::vector<SavedChunkRecord> &chunks,
                         qr_physics_model_key_to_id_fn fn, void *ud, ModelTable &table,
                         std::vector<std::pair<uint32_t, size_t>> &rag_entries, std::vector<ChunkEntry> &chunk_entries)
{
	rag_entries.reserve (ragdolls.size ());
	for (size_t i = 0u; i < ragdolls.size (); i++)
	{
		uint32_t mid = 0u;
		if (table.ResolveOrAdd (ragdolls[i].model_key, fn, ud, mid))
			rag_entries.emplace_back (mid, i);
	}
	chunk_entries.reserve (chunks.size ());
	for (size_t i = 0u; i < chunks.size (); i++)
	{
		uint32_t   mid = 0u;
		const bool has_m = table.ResolveOrAdd (chunks[i].model_key, fn, ud, mid);
		if (chunks[i].model_key != nullptr && !has_m)
			continue;
		chunk_entries.push_back ({has_m, mid, i});
	}
}

bool CopyBytesToSnapshot (const std::vector<uint8_t> &bytes, uint8_t **out_buf, size_t *out_size)
{
	auto *copy = static_cast<uint8_t *> (std::malloc (bytes.size ()));
	if (!copy)
		return false;
	std::memcpy (copy, bytes.data (), bytes.size ());
	*out_buf = copy;
	*out_size = bytes.size ();
	return true;
}

bool WriteSnapshotPayload (const ModelTable &table, const std::vector<SavedRagdollRecord> &ragdolls,
                           const std::vector<std::pair<uint32_t, size_t>> &rag_entries,
                           const std::vector<SavedChunkRecord> &chunks,
                           const std::vector<ChunkEntry> &chunk_entries, ByteWriter &w)
{
	w.WriteU32 (kSnapshotMagic);
	w.WriteU32 (kSnapshotVersion);
	w.WriteU32 (static_cast<uint32_t> (table.ids.size ()));
	for (const std::string &id : table.ids)
		w.WriteString (id);
	w.WriteU32 (static_cast<uint32_t> (rag_entries.size ()));
	for (const auto &entry : rag_entries)
		WriteRagdollRecord (w, entry.first, ragdolls[entry.second]);
	w.WriteU32 (static_cast<uint32_t> (chunk_entries.size ()));
	for (const ChunkEntry &entry : chunk_entries)
		WriteChunkRecord (w, entry.has_model, entry.model_idx, chunks[entry.idx]);
	return w.ok ();
}

bool IsResolvedRagdollModelValid (const ParsedRagdoll &item, const qr_physics_resolved_model_t &resolved)
{
	return resolved.rig && resolved.model_key && resolved.template_verts &&
	       resolved.num_template_verts == resolved.rig->num_vbo_verts &&
	       resolved.surfaces && resolved.num_surfaces > 0u &&
	       item.rec.rig_num_parts == resolved.rig->num_parts;
}

bool ResolveAllRagdolls (const std::vector<std::string> &models, std::vector<ParsedRagdoll> &ragdolls,
                         qr_physics_resolve_model_fn resolve_model, void *user_data)
{
	for (ParsedRagdoll &item : ragdolls)
	{
		qr_physics_resolved_model_t resolved {};
		if (!resolve_model (models[item.model_idx].c_str (), 1, &resolved, user_data) ||
		    !IsResolvedRagdollModelValid (item, resolved))
			return false;
		item.resolved = resolved;
	}
	return true;
}

bool ResolveAllChunks (const std::vector<std::string> &models, std::vector<ParsedChunk> &chunks,
                       qr_physics_resolve_model_fn resolve_model, void *user_data)
{
	for (ParsedChunk &item : chunks)
	{
		if (!item.has_model)
			continue;
		qr_physics_resolved_model_t resolved {};
		if (!resolve_model (models[item.model_idx].c_str (), 0, &resolved, user_data) || !resolved.model_key)
			return false;
		item.resolved_model_key = resolved.model_key;
	}
	return true;
}

} // namespace

} // namespace qr_phys

extern "C" {

int QR_PhysicsCore_SerializeState (qr_physics_model_key_to_id_fn model_key_to_id, void *user_data,
                                   uint8_t **out_buf, size_t *out_size)
{
	using namespace qr_phys;
	if (out_buf)
		*out_buf = nullptr;
	if (out_size)
		*out_size = 0u;
	if (!model_key_to_id || !out_buf || !out_size)
		return 0;

	PhysicsWorldState &world = GetWorldState ();
	if (!world.initialized || !world.physics_system)
		return 0;

	std::vector<SavedRagdollRecord>          ragdolls;
	std::vector<SavedChunkRecord>            chunks;
	ModelTable                               table;
	std::vector<std::pair<uint32_t, size_t>> rag_entries;
	std::vector<ChunkEntry>                  chunk_entries;
	RagdollInternal_CollectSaveRecords (ragdolls);
	ChunksInternal_CollectSaveRecords (chunks);
	CollectSaveEntries (ragdolls, chunks, model_key_to_id, user_data, table, rag_entries, chunk_entries);

	ByteWriter w;
	if (!WriteSnapshotPayload (table, ragdolls, rag_entries, chunks, chunk_entries, w))
		return 0;
	return CopyBytesToSnapshot (w.data (), out_buf, out_size) ? 1 : 0;
}

void QR_PhysicsCore_FreeSnapshot (uint8_t *buf)
{
	std::free (buf);
}

int QR_PhysicsCore_DeserializeState (const uint8_t *buf, size_t size,
                                     qr_physics_resolve_model_fn resolve_model,
                                     qr_physics_on_ragdoll_restored_fn on_ragdoll_restored, void *user_data)
{
	using namespace qr_phys;
	PhysicsWorldState &world = GetWorldState ();
	if (!world.initialized || !world.physics_system || !buf || size == 0u || size > kMaxSnapshotBytes ||
	    !resolve_model)
		return 0;

	std::vector<std::string>   models;
	std::vector<ParsedRagdoll> ragdolls;
	std::vector<ParsedChunk>   chunks;
	if (!ParseAndValidateSnapshot (buf, size, models, ragdolls, chunks) ||
	    !ResolveAllRagdolls (models, ragdolls, resolve_model, user_data) ||
	    !ResolveAllChunks (models, chunks, resolve_model, user_data))
	{
		FreeParsedRagdolls (ragdolls);
		return 0;
	}

	QR_PhysicsCore_ClearDynamic ();
	for (ParsedRagdoll &item : ragdolls)
	{
		if (RagdollInternal_RestoreFromRecord (item.rec, item.resolved) && on_ragdoll_restored)
			on_ragdoll_restored (item.rec.entnum, item.resolved.model_key, item.rec.skinnum, user_data);
	}
	FreeParsedRagdolls (ragdolls);
	for (ParsedChunk &item : chunks)
		(void)ChunksInternal_RestoreFromRecord (item.rec, item.resolved_model_key);
	return 1;
}

} // extern "C"
