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

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace
{

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr float kRadToDeg = 180.0f / kPi;

struct PresetStore
{
	std::vector<qr_dismember_preset_t> items;
};

PresetStore g_presets;

int ToLowerAscii (unsigned char c)
{
	if (c >= 'A' && c <= 'Z')
		return c + ('a' - 'A');
	return c;
}

int StrCaseEq (const char *a, const char *b)
{
	if (!a || !b)
		return 0;
	while (*a != '\0' && *b != '\0')
	{
		if (ToLowerAscii (static_cast<unsigned char> (*a)) != ToLowerAscii (static_cast<unsigned char> (*b)))
			return 0;
		a++;
		b++;
	}
	return (*a == '\0' && *b == '\0') ? 1 : 0;
}

void CopyStr (char *dst, size_t cap, const char *src)
{
	if (!dst || cap == 0u)
		return;
	if (!src)
	{
		dst[0] = '\0';
		return;
	}
	size_t len = std::strlen (src);
	if (len >= cap)
		len = cap - 1u;
	if (len > 0u)
		std::memcpy (dst, src, len);
	dst[len] = '\0';
}

void NormalizeVec3Fallback (float v[3], const float fallback[3])
{
	const float len = std::sqrt (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
	if (len > 1e-6f)
	{
		v[0] /= len;
		v[1] /= len;
		v[2] /= len;
	}
	else
	{
		v[0] = fallback[0];
		v[1] = fallback[1];
		v[2] = fallback[2];
	}
}

void NormalizeVec3DefaultZ (float v[3])
{
	static constexpr float kFallbackZ[3] = {0.0f, 0.0f, 1.0f};
	NormalizeVec3Fallback (v, kFallbackZ);
}

float WrapAngleDeg360 (float deg)
{
	if (!std::isfinite (deg))
		return 0.0f;
	float w = std::fmod (deg, 360.0f);
	if (w < 0.0f)
		w += 360.0f;
	if (w >= 359.9999f || std::fabs (w) < 1e-5f)
		w = 0.0f;
	return w;
}

float AngleDiffSq3 (const float cand[3], const float ref[3])
{
	float sum = 0.0f;
	for (int i = 0; i < 3; i++)
	{
		float d = std::fmod (cand[i] - ref[i], 360.0f);
		if (d > 180.0f)
			d -= 360.0f;
		if (d <= -180.0f)
			d += 360.0f;
		sum += d * d;
	}
	return sum;
}

void SanitizeCutDef (qr_cut_plane_def_t *cut, int cut_idx)
{
	if (cut->name[0] == '\0')
		std::snprintf (cut->name, sizeof (cut->name), "limb_%d", cut_idx + 1);
	if (cut->parent_piece < 0 || cut->parent_piece > cut_idx)
		cut->parent_piece = 0;
	if (cut->kind > QR_CUT_KIND_TORSO)
		cut->kind = QR_CUT_KIND_LIMB;
	if (cut->zone > QR_CUT_ZONE_FULL_ONLY)
		cut->zone = QR_CUT_ZONE_AUTO;

	if (cut->has_rot != 0u)
	{
		for (int a = 0; a < 3; a++)
			cut->rot_deg[a] = WrapAngleDeg360 (cut->rot_deg[a]);
		QR_DismemberPresets_ComputeCutBasis (cut, nullptr, nullptr, cut->normal);
	}
	else
	{
		float u[3] {}, v[3] {};
		NormalizeVec3DefaultZ (cut->normal);
		QR_DismemberPresets_ComputeCutBasis (cut, u, v, cut->normal);
		QR_DismemberPresets_BasisToEulerXYZDeg (u, v, cut->normal, cut->rot_deg, nullptr);
	}

	if (cut->half_size[0] < 1.0f)
		cut->half_size[0] = 14.0f;
	if (cut->half_size[1] < 1.0f)
		cut->half_size[1] = 14.0f;
	if (cut->depth < 2.0f)
		cut->depth = 32.0f;
}

void SanitizePreset (qr_dismember_preset_t *p)
{
	char norm[64] {};
	QR_DismemberPresets_NormalizeModelName (p->model_name, norm, sizeof (norm));
	CopyStr (p->model_name, sizeof (p->model_name), norm);
	if (p->tier_override > QR_TIER_OVR_NOGIB)
		p->tier_override = QR_TIER_OVR_AUTO;
	if (p->ref_frame < 0)
		p->ref_frame = 0;
	if (p->num_cuts > QR_CUT_MAX_PLANES)
		p->num_cuts = QR_CUT_MAX_PLANES;
	for (uint32_t i = 0u; i < p->num_cuts; i++)
		SanitizeCutDef (&p->cuts[i], static_cast<int> (i));
}

int FindExactIndex (const std::vector<qr_dismember_preset_t> &items, const char *norm_name, uint64_t topo_hash)
{
	for (uint32_t i = 0u; i < static_cast<uint32_t> (items.size ()); i++)
	{
		if (std::strcmp (items[i].model_name, norm_name) == 0 && items[i].topology_hash == topo_hash)
			return static_cast<int> (i);
	}
	return -1;
}

int UpsertIntoVector (std::vector<qr_dismember_preset_t> &items, const qr_dismember_preset_t *in_preset)
{
	if (!in_preset || in_preset->model_name[0] == '\0')
		return 0;

	qr_dismember_preset_t clean = *in_preset;
	SanitizePreset (&clean);
	if (clean.model_name[0] == '\0')
		return 0;

	const int idx = FindExactIndex (items, clean.model_name, clean.topology_hash);
	if (idx >= 0)
	{
		items[static_cast<size_t> (idx)] = clean;
		return 1;
	}

	items.push_back (clean);
	return 1;
}

/* -------------------------------------------------------------------------
   Dependency-free YAML parsing helpers
   ------------------------------------------------------------------------- */

std::string_view TrimView (std::string_view sv)
{
	size_t b = 0u;
	size_t e = sv.size ();
	while (b < e && (sv[b] == ' ' || sv[b] == '\t' || sv[b] == '\r' || sv[b] == '\n'))
		b++;
	while (e > b && (sv[e - 1u] == ' ' || sv[e - 1u] == '\t' || sv[e - 1u] == '\r' || sv[e - 1u] == '\n'))
		e--;
	return sv.substr (b, e - b);
}

std::string_view StripUnquotedComment (std::string_view sv)
{
	bool in_quote = false;
	char quote_ch = '\0';
	for (size_t i = 0u; i < sv.size (); i++)
	{
		const char c = sv[i];
		if (in_quote)
		{
			if (c == quote_ch)
				in_quote = false;
			continue;
		}
		if (c == '"' || c == '\'')
		{
			in_quote = true;
			quote_ch = c;
			continue;
		}
		if (c == '#' && (i == 0u || sv[i - 1u] == ' ' || sv[i - 1u] == '\t'))
			return TrimView (sv.substr (0u, i));
	}
	return TrimView (sv);
}

std::string UnquoteScalar (std::string_view sv)
{
	sv = TrimView (sv);
	if (sv.size () >= 2u && ((sv.front () == '"' && sv.back () == '"') || (sv.front () == '\'' && sv.back () == '\'')))
		sv = sv.substr (1u, sv.size () - 2u);
	return std::string (sv);
}

size_t CountIndent (std::string_view line)
{
	size_t i = 0u;
	while (i < line.size () && line[i] == ' ')
		i++;
	return i;
}

bool SplitYamlKeyValue (std::string_view trimmed, std::string &out_key, std::string &out_val)
{
	bool in_quote = false;
	char quote_ch = '\0';
	for (size_t i = 0u; i < trimmed.size (); i++)
	{
		const char c = trimmed[i];
		if (in_quote)
		{
			if (c == quote_ch)
				in_quote = false;
			continue;
		}
		if (c == '"' || c == '\'')
		{
			in_quote = true;
			quote_ch = c;
			continue;
		}
		if (c == ':' && (i + 1u == trimmed.size () || trimmed[i + 1u] == ' ' || trimmed[i + 1u] == '\t'))
		{
			out_key = UnquoteScalar (trimmed.substr (0u, i));
			out_val = UnquoteScalar (StripUnquotedComment (trimmed.substr (i + 1u)));
			return !out_key.empty ();
		}
	}
	return false;
}

bool ParseFloatList (std::string_view text, float *out_vals, size_t count)
{
	text = TrimView (text);
	if (text.size () >= 2u && text.front () == '[' && text.back () == ']')
		text = text.substr (1u, text.size () - 2u);

	size_t idx = 0u;
	size_t pos = 0u;
	while (pos < text.size () && idx < count)
	{
		const size_t      comma = text.find (',', pos);
		const std::string item =
		    std::string (TrimView (comma == std::string_view::npos ? text.substr (pos) : text.substr (pos, comma - pos)));
		if (!item.empty ())
		{
			char       *endp = nullptr;
			const float v = std::strtof (item.c_str (), &endp);
			if (endp != item.c_str () && std::isfinite (v))
				out_vals[idx++] = v;
		}
		if (comma == std::string_view::npos)
			break;
		pos = comma + 1u;
	}
	return idx == count;
}

uint64_t ParseHexU64Str (const std::string &s)
{
	if (s.empty ())
		return 0ull;
	const char *p = s.c_str ();
	if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X'))
		p += 2;
	char                    *endp = nullptr;
	const unsigned long long v = std::strtoull (p, &endp, 16);
	return (endp != p) ? static_cast<uint64_t> (v) : 0ull;
}

uint8_t ParseTierString (const char *s)
{
	if (!s)
		return QR_TIER_OVR_AUTO;
	if (StrCaseEq (s, "normal") || StrCaseEq (s, "small") || StrCaseEq (s, "medium"))
		return QR_TIER_OVR_NORMAL;
	if (StrCaseEq (s, "large"))
		return QR_TIER_OVR_LARGE;
	if (StrCaseEq (s, "no_gib") || StrCaseEq (s, "nogib") || StrCaseEq (s, "none"))
		return QR_TIER_OVR_NOGIB;
	return QR_TIER_OVR_AUTO;
}

uint8_t ParseKindString (const char *s)
{
	if (!s)
		return QR_CUT_KIND_LIMB;
	if (StrCaseEq (s, "weapon") || StrCaseEq (s, "prop"))
		return QR_CUT_KIND_WEAPON;
	if (StrCaseEq (s, "torso") || StrCaseEq (s, "body"))
		return QR_CUT_KIND_TORSO;
	return QR_CUT_KIND_LIMB;
}

uint8_t ParseZoneString (const char *s)
{
	if (!s)
		return QR_CUT_ZONE_AUTO;
	if (StrCaseEq (s, "upper"))
		return QR_CUT_ZONE_UPPER;
	if (StrCaseEq (s, "lower"))
		return QR_CUT_ZONE_LOWER;
	if (StrCaseEq (s, "full") || StrCaseEq (s, "full_only"))
		return QR_CUT_ZONE_FULL_ONLY;
	return QR_CUT_ZONE_AUTO;
}

struct ParsedCutEntry
{
	qr_cut_plane_def_t cut {};
	std::string        parent_name = "body";
	bool               parent_is_numeric = false;
	int                parent_num = 0;
};

void ApplyCutParentField (const std::string &val, ParsedCutEntry &out)
{
	if (val.empty () || StrCaseEq (val.c_str (), "body"))
	{
		out.parent_name = "body";
		out.parent_is_numeric = false;
		out.parent_num = 0;
	}
	else if (std::isdigit (static_cast<unsigned char> (val[0])))
	{
		out.parent_is_numeric = true;
		out.parent_num = std::atoi (val.c_str ());
	}
	else
	{
		out.parent_name = val;
		out.parent_is_numeric = false;
	}
}

bool ApplyCutVecOrSizeField (const std::string &key, const std::string &val, ParsedCutEntry &out)
{
	if (key == "pos")
		return ParseFloatList (val, out.cut.pos, 3u), true;
	if (key == "normal")
	{
		if (ParseFloatList (val, out.cut.normal, 3u))
			NormalizeVec3DefaultZ (out.cut.normal);
		return true;
	}
	if (key == "rot")
	{
		if (ParseFloatList (val, out.cut.rot_deg, 3u))
			out.cut.has_rot = 1u;
		return true;
	}
	if (key == "half_size")
		return ParseFloatList (val, out.cut.half_size, 2u), true;
	if (key == "size")
	{
		float sz[2] = {28.0f, 28.0f};
		if (ParseFloatList (val, sz, 2u))
		{
			out.cut.half_size[0] = 0.5f * sz[0];
			out.cut.half_size[1] = 0.5f * sz[1];
		}
		return true;
	}
	return false;
}

void ApplyCutField (const std::string &key, const std::string &val, ParsedCutEntry &out)
{
	if (key == "name")
		CopyStr (out.cut.name, sizeof (out.cut.name), val.c_str ());
	else if (key == "parent")
		ApplyCutParentField (val, out);
	else if (key == "kind")
		out.cut.kind = ParseKindString (val.c_str ());
	else if (key == "zone")
		out.cut.zone = ParseZoneString (val.c_str ());
	else if (key == "depth")
	{
		char       *endp = nullptr;
		const float d = std::strtof (val.c_str (), &endp);
		if (endp != val.c_str () && std::isfinite (d))
			out.cut.depth = d;
	}
	else
		(void)ApplyCutVecOrSizeField (key, val, out);
}

void FinalizeParsedPreset (qr_dismember_preset_t &preset, const std::vector<ParsedCutEntry> &entries)
{
	preset.num_cuts = static_cast<uint32_t> (std::min<size_t> (entries.size (), QR_CUT_MAX_PLANES));
	for (uint32_t i = 0u; i < preset.num_cuts; i++)
		preset.cuts[i] = entries[i].cut;

	for (uint32_t i = 0u; i < preset.num_cuts; i++)
	{
		if (entries[i].parent_is_numeric)
		{
			preset.cuts[i].parent_piece = entries[i].parent_num;
		}
		else if (!StrCaseEq (entries[i].parent_name.c_str (), "body"))
		{
			int resolved = 0;
			for (uint32_t j = 0u; j < i; j++)
			{
				if (StrCaseEq (preset.cuts[j].name, entries[i].parent_name.c_str ()))
				{
					resolved = static_cast<int> (j) + 1;
					break;
				}
			}
			preset.cuts[i].parent_piece = resolved;
		}
	}
	SanitizePreset (&preset);
}

void AssignModelKeyFromHeader (const std::string &key, qr_dismember_preset_t &preset)
{
	const size_t hash_pos = key.find ('#');
	if (hash_pos != std::string::npos)
	{
		char norm[64] {};
		QR_DismemberPresets_NormalizeModelName (key.substr (0u, hash_pos).c_str (), norm, sizeof (norm));
		CopyStr (preset.model_name, sizeof (preset.model_name), norm);
		preset.topology_hash = ParseHexU64Str (key.substr (hash_pos + 1u));
	}
	else
	{
		char norm[64] {};
		QR_DismemberPresets_NormalizeModelName (key.c_str (), norm, sizeof (norm));
		CopyStr (preset.model_name, sizeof (preset.model_name), norm);
	}
}

bool IsPresetLevelKey (const std::string &key)
{
	return key == "model" || key == "topology_hash" || key == "tier" || key == "ref_frame" || key == "cuts";
}

struct YamlParseCtx
{
	bool                                in_models = false;
	bool                                in_current_preset = false;
	bool                                in_cuts = false;
	size_t                              models_indent = 0u;
	size_t                              preset_indent = 0u;
	size_t                              cut_field_seq_indent = 0u;
	uint8_t                             source_scope = 0u;
	std::string                         pending_float_key;
	std::vector<float>                  pending_floats;
	qr_dismember_preset_t               current {};
	std::vector<ParsedCutEntry>         current_cuts;
	std::vector<qr_dismember_preset_t> *dst = nullptr;
};

void FlushPendingFloatSeq (YamlParseCtx &ctx)
{
	if (!ctx.pending_float_key.empty () && !ctx.current_cuts.empty ())
	{
		ParsedCutEntry &ce = ctx.current_cuts.back ();
		if (ctx.pending_float_key == "pos" && ctx.pending_floats.size () >= 3u)
			std::copy_n (ctx.pending_floats.data (), 3u, ce.cut.pos);
		else if (ctx.pending_float_key == "normal" && ctx.pending_floats.size () >= 3u)
		{
			std::copy_n (ctx.pending_floats.data (), 3u, ce.cut.normal);
			NormalizeVec3DefaultZ (ce.cut.normal);
		}
		else if (ctx.pending_float_key == "rot" && ctx.pending_floats.size () >= 3u)
		{
			std::copy_n (ctx.pending_floats.data (), 3u, ce.cut.rot_deg);
			ce.cut.has_rot = 1u;
		}
		else if (ctx.pending_float_key == "half_size" && ctx.pending_floats.size () >= 2u)
			std::copy_n (ctx.pending_floats.data (), 2u, ce.cut.half_size);
		else if (ctx.pending_float_key == "size" && ctx.pending_floats.size () >= 2u)
		{
			ce.cut.half_size[0] = 0.5f * ctx.pending_floats[0];
			ce.cut.half_size[1] = 0.5f * ctx.pending_floats[1];
		}
	}
	ctx.pending_float_key.clear ();
	ctx.pending_floats.clear ();
	ctx.cut_field_seq_indent = 0u;
}

void FlushCurrentYamlPreset (YamlParseCtx &ctx)
{
	FlushPendingFloatSeq (ctx);
	if (ctx.in_current_preset && ctx.current.model_name[0] != '\0')
	{
		FinalizeParsedPreset (ctx.current, ctx.current_cuts);
		UpsertIntoVector (*ctx.dst, &ctx.current);
	}
	ctx.current = {};
	ctx.current.source_scope = ctx.source_scope;
	ctx.current_cuts.clear ();
	ctx.in_current_preset = false;
	ctx.in_cuts = false;
}

bool TryConsumePendingFloatItem (YamlParseCtx &ctx, std::string_view trimmed, size_t indent)
{
	if (ctx.pending_float_key.empty ())
		return false;
	if (trimmed.front () == '-' && indent >= ctx.cut_field_seq_indent)
	{
		const std::string item = UnquoteScalar (trimmed.substr (1u));
		char             *endp = nullptr;
		const float       v = std::strtof (item.c_str (), &endp);
		if (endp != item.c_str () && std::isfinite (v))
			ctx.pending_floats.push_back (v);
		return true;
	}
	FlushPendingFloatSeq (ctx);
	return false;
}

bool IsPendingSeqCutKey (const std::string &key)
{
	return key == "pos" || key == "normal" || key == "rot" || key == "half_size" || key == "size";
}

void ApplyPresetField (YamlParseCtx &ctx, const std::string &key, const std::string &val)
{
	if (key == "model" && !val.empty ())
	{
		char norm[64] {};
		QR_DismemberPresets_NormalizeModelName (val.c_str (), norm, sizeof (norm));
		CopyStr (ctx.current.model_name, sizeof (ctx.current.model_name), norm);
	}
	else if (key == "topology_hash")
		ctx.current.topology_hash = ParseHexU64Str (val);
	else if (key == "tier")
		ctx.current.tier_override = ParseTierString (val.c_str ());
	else if (key == "ref_frame")
		ctx.current.ref_frame = std::max (0, std::atoi (val.c_str ()));
	else if (key == "cuts")
		ctx.in_cuts = (val != "[]" && !StrCaseEq (val.c_str (), "[]"));
}

void ProcessPresetBodyLine (YamlParseCtx &ctx, std::string_view trimmed, size_t indent)
{
	if (TryConsumePendingFloatItem (ctx, trimmed, indent))
		return;
	if (trimmed.front () == '-')
	{
		if (ctx.in_cuts && ctx.current_cuts.size () < QR_CUT_MAX_PLANES)
		{
			ParsedCutEntry ce;
			QR_DismemberPresets_InitDefaultCut (&ce.cut, static_cast<int> (ctx.current_cuts.size ()));
			ctx.current_cuts.push_back (std::move (ce));
			std::string k, v;
			if (SplitYamlKeyValue (TrimView (trimmed.substr (1u)), k, v))
				ApplyCutField (k, v, ctx.current_cuts.back ());
		}
		return;
	}
	std::string key, val;
	if (!SplitYamlKeyValue (trimmed, key, val))
		return;
	if (ctx.in_cuts && !ctx.current_cuts.empty ())
	{
		if (IsPresetLevelKey (key) && indent <= ctx.preset_indent + 4u)
			ctx.in_cuts = false;
		else if (val.empty () && IsPendingSeqCutKey (key))
		{
			ctx.pending_float_key = key;
			ctx.pending_floats.clear ();
			ctx.cut_field_seq_indent = indent;
			return;
		}
		else
		{
			ApplyCutField (key, val, ctx.current_cuts.back ());
			return;
		}
	}
	ApplyPresetField (ctx, key, val);
}

void ProcessYamlLine (YamlParseCtx &ctx, const std::string &raw_line)
{
	const std::string_view trimmed = StripUnquotedComment (raw_line);
	if (trimmed.empty ())
		return;
	const size_t indent = CountIndent (raw_line);
	if (indent == 0u)
	{
		std::string key, val;
		if (SplitYamlKeyValue (trimmed, key, val) && key == "models")
		{
			FlushCurrentYamlPreset (ctx);
			ctx.in_models = true;
			ctx.models_indent = indent;
		}
		else if (key != "version")
		{
			FlushCurrentYamlPreset (ctx);
			ctx.in_models = false;
		}
		return;
	}
	if (!ctx.in_models || indent <= ctx.models_indent)
		return;
	if (!ctx.in_current_preset || indent <= ctx.preset_indent)
	{
		std::string key, val;
		if (SplitYamlKeyValue (trimmed, key, val) && (val.empty () || val == "{}"))
		{
			FlushCurrentYamlPreset (ctx);
			if (val != "{}")
			{
				ctx.in_current_preset = true;
				ctx.preset_indent = indent;
				AssignModelKeyFromHeader (key, ctx.current);
			}
		}
		return;
	}
	ProcessPresetBodyLine (ctx, trimmed, indent);
}

void ParseYamlBufferInternal (const char *yaml_text, size_t len, uint8_t source_scope,
                              std::vector<qr_dismember_preset_t> &dst)
{
	if (!yaml_text || len == 0u)
		return;

	YamlParseCtx ctx {};
	ctx.source_scope = source_scope;
	ctx.current.source_scope = source_scope;
	ctx.dst = &dst;

	std::istringstream stream (std::string (yaml_text, len));
	std::string        raw_line;
	while (std::getline (stream, raw_line))
	{
		if (!raw_line.empty () && raw_line.back () == '\r')
			raw_line.pop_back ();
		ProcessYamlLine (ctx, raw_line);
	}
	FlushCurrentYamlPreset (ctx);
}

/* -------------------------------------------------------------------------
   YAML formatting helpers
   ------------------------------------------------------------------------- */

struct StrBuf
{
	char  *data = nullptr;
	size_t len = 0u;
	size_t cap = 0u;
	bool   oom = false;
};

void BufAppendFmt (StrBuf &sb, const char *fmt, ...)
{
	if (sb.oom)
		return;

	char    stack[512];
	va_list ap;
	va_start (ap, fmt);
	const int needed = std::vsnprintf (stack, sizeof (stack), fmt, ap);
	va_end (ap);
	if (needed < 0)
		return;

	const size_t req = sb.len + static_cast<size_t> (needed) + 1u;
	if (req > sb.cap)
	{
		size_t ncap = (sb.cap > 0u) ? sb.cap : 4096u;
		while (ncap < req)
			ncap *= 2u;
		char *ndata = static_cast<char *> (std::realloc (sb.data, ncap));
		if (!ndata)
		{
			sb.oom = true;
			return;
		}
		sb.data = ndata;
		sb.cap = ncap;
	}

	if (static_cast<size_t> (needed) < sizeof (stack))
	{
		std::memcpy (sb.data + sb.len, stack, static_cast<size_t> (needed));
	}
	else
	{
		va_start (ap, fmt);
		std::vsnprintf (sb.data + sb.len, static_cast<size_t> (needed) + 1u, fmt, ap);
		va_end (ap);
	}
	sb.len += static_cast<size_t> (needed);
	sb.data[sb.len] = '\0';
}

const char *TierToStr (uint8_t t)
{
	switch (t)
	{
	case QR_TIER_OVR_NORMAL: return "normal";
	case QR_TIER_OVR_LARGE: return "large";
	case QR_TIER_OVR_NOGIB: return "no_gib";
	default: return "auto";
	}
}

const char *KindToStr (uint8_t k)
{
	switch (k)
	{
	case QR_CUT_KIND_WEAPON: return "weapon";
	case QR_CUT_KIND_TORSO: return "torso";
	default: return "limb";
	}
}

const char *ZoneToStr (uint8_t z)
{
	switch (z)
	{
	case QR_CUT_ZONE_UPPER: return "upper";
	case QR_CUT_ZONE_LOWER: return "lower";
	case QR_CUT_ZONE_FULL_ONLY: return "full";
	default: return "auto";
	}
}

int FormatPresetSpanYaml (const qr_dismember_preset_t *items, uint32_t count, int scope_filter, char **out_text,
                          size_t *out_len)
{
	if (!out_text)
		return 0;

	StrBuf sb;
	BufAppendFmt (sb, "# QuakeRay Authored Model Dismemberment Presets\n");
	BufAppendFmt (sb, "version: 1\n");
	BufAppendFmt (sb, "models:\n");

	for (uint32_t i = 0u; i < count; i++)
	{
		const qr_dismember_preset_t &p = items[i];
		if (scope_filter >= 0 && static_cast<int> (p.source_scope) != scope_filter)
			continue;

		char norm[64] {};
		QR_DismemberPresets_NormalizeModelName (p.model_name, norm, sizeof (norm));
		if (norm[0] == '\0')
			continue;

		BufAppendFmt (sb, "  \"%s#%016llx\":\n", norm, static_cast<unsigned long long> (p.topology_hash));
		BufAppendFmt (sb, "    model: \"%s\"\n", norm);
		BufAppendFmt (sb, "    topology_hash: \"%016llx\"\n", static_cast<unsigned long long> (p.topology_hash));
		BufAppendFmt (sb, "    tier: %s\n", TierToStr (p.tier_override));
		BufAppendFmt (sb, "    ref_frame: %d\n", std::max (0, p.ref_frame));
		if (p.num_cuts == 0u)
		{
			BufAppendFmt (sb, "    cuts: []\n");
			continue;
		}
		BufAppendFmt (sb, "    cuts:\n");
		const uint32_t ncuts = std::min<uint32_t> (p.num_cuts, QR_CUT_MAX_PLANES);
		for (uint32_t c = 0u; c < ncuts; c++)
		{
			const qr_cut_plane_def_t &cut = p.cuts[c];
			const char               *par = (cut.parent_piece > 0 && static_cast<uint32_t> (cut.parent_piece) <= c)
			                                    ? p.cuts[cut.parent_piece - 1].name
			                                    : "body";
			BufAppendFmt (sb, "      - name: \"%s\"\n", cut.name);
			BufAppendFmt (sb, "        parent: \"%s\"\n", par);
			BufAppendFmt (sb, "        kind: %s\n", KindToStr (cut.kind));
			BufAppendFmt (sb, "        zone: %s\n", ZoneToStr (cut.zone));
			BufAppendFmt (sb, "        pos: [%.4f, %.4f, %.4f]\n", cut.pos[0], cut.pos[1], cut.pos[2]);
			BufAppendFmt (sb, "        normal: [%.5f, %.5f, %.5f]\n", cut.normal[0], cut.normal[1], cut.normal[2]);
			if (cut.has_rot != 0u)
			{
				BufAppendFmt (sb, "        rot: [%.2f, %.2f, %.2f]\n", WrapAngleDeg360 (cut.rot_deg[0]),
				              WrapAngleDeg360 (cut.rot_deg[1]), WrapAngleDeg360 (cut.rot_deg[2]));
			}
			BufAppendFmt (sb, "        size: [%.3f, %.3f]\n", cut.half_size[0] * 2.0f, cut.half_size[1] * 2.0f);
			BufAppendFmt (sb, "        depth: %.3f\n", cut.depth);
		}
	}

	if (sb.oom || !sb.data)
	{
		std::free (sb.data);
		return 0;
	}
	*out_text = sb.data;
	if (out_len)
		*out_len = sb.len;
	return 1;
}

} // namespace

extern "C" {

void QR_DismemberPresets_NormalizeModelName (const char *in_name, char *out_name, size_t out_cap)
{
	size_t i = 0u;
	if (!out_name || out_cap == 0u)
		return;
	if (!in_name)
	{
		out_name[0] = '\0';
		return;
	}
	while (*in_name == '/' || *in_name == '\\')
		in_name++;
	while (*in_name != '\0' && i + 1u < out_cap)
	{
		char c = *in_name++;
		c = (c == '\\') ? '/' : static_cast<char> (ToLowerAscii (static_cast<unsigned char> (c)));
		out_name[i++] = c;
	}
	out_name[i] = '\0';
}

void QR_DismemberPresets_EulerXYZDegToBasis (const float rot_deg[3], float out_u[3], float out_v[3], float out_n[3])
{
	static constexpr float kFallbackU[3] = {1.0f, 0.0f, 0.0f};
	static constexpr float kFallbackV[3] = {0.0f, 1.0f, 0.0f};
	static constexpr float kFallbackN[3] = {0.0f, 0.0f, 1.0f};

	const float rx = (rot_deg ? rot_deg[0] : 0.0f) * kDegToRad;
	const float ry = (rot_deg ? rot_deg[1] : 0.0f) * kDegToRad;
	const float rz = (rot_deg ? rot_deg[2] : 0.0f) * kDegToRad;
	const float cx = std::cos (rx), sx = std::sin (rx);
	const float cy = std::cos (ry), sy = std::sin (ry);
	const float cz = std::cos (rz), sz = std::sin (rz);

	float u[3] = {cz * cy, sz * cy, -sy};
	float n[3] = {cz * sy * cx + sz * sx, sz * sy * cx - cz * sx, cy * cx};
	NormalizeVec3Fallback (n, kFallbackN);
	NormalizeVec3Fallback (u, kFallbackU);

	float v[3] = {
		n[1] * u[2] - n[2] * u[1],
		n[2] * u[0] - n[0] * u[2],
		n[0] * u[1] - n[1] * u[0],
	};
	NormalizeVec3Fallback (v, kFallbackV);

	float u_ortho[3] = {
		v[1] * n[2] - v[2] * n[1],
		v[2] * n[0] - v[0] * n[2],
		v[0] * n[1] - v[1] * n[0],
	};
	NormalizeVec3Fallback (u_ortho, u);

	if (out_u)
		std::memcpy (out_u, u_ortho, sizeof (u_ortho));
	if (out_v)
		std::memcpy (out_v, v, sizeof (v));
	if (out_n)
		std::memcpy (out_n, n, sizeof (n));
}

void QR_DismemberPresets_BasisToEulerXYZDeg (const float u[3], const float v[3], const float n[3],
                                             float out_rot_deg[3], const float *opt_ref_rot_deg)
{
	if (!u || !v || !n || !out_rot_deg)
		return;

	const float sin_y = std::clamp (-u[2], -1.0f, 1.0f);
	if (std::fabs (u[2]) < 0.99999f)
	{
		const float ry1 = std::asin (sin_y);
		const float b1[3] = {
			WrapAngleDeg360 (std::atan2 (v[2], n[2]) * kRadToDeg),
			WrapAngleDeg360 (ry1 * kRadToDeg),
			WrapAngleDeg360 (std::atan2 (u[1], u[0]) * kRadToDeg),
		};
		const float b2[3] = {
			WrapAngleDeg360 (std::atan2 (-v[2], -n[2]) * kRadToDeg),
			WrapAngleDeg360 ((kPi - ry1) * kRadToDeg),
			WrapAngleDeg360 (std::atan2 (-u[1], -u[0]) * kRadToDeg),
		};
		const float *best = b1;
		if (opt_ref_rot_deg != nullptr && AngleDiffSq3 (b2, opt_ref_rot_deg) < AngleDiffSq3 (b1, opt_ref_rot_deg))
			best = b2;
		std::copy_n (best, 3u, out_rot_deg);
		return;
	}

	const float rz = (opt_ref_rot_deg != nullptr) ? WrapAngleDeg360 (opt_ref_rot_deg[2]) : 0.0f;
	if (u[2] <= -0.99999f)
	{
		const float diff_deg = std::atan2 (v[0], v[1]) * kRadToDeg;
		out_rot_deg[0] = WrapAngleDeg360 (rz + diff_deg);
		out_rot_deg[1] = 90.0f;
		out_rot_deg[2] = rz;
	}
	else
	{
		const float sum_deg = std::atan2 (-v[0], v[1]) * kRadToDeg;
		out_rot_deg[0] = WrapAngleDeg360 (sum_deg - rz);
		out_rot_deg[1] = 270.0f;
		out_rot_deg[2] = rz;
	}
}

void QR_DismemberPresets_ComputeCutBasis (const qr_cut_plane_def_t *cut, float out_u[3], float out_v[3], float out_n[3])
{
	static constexpr float kFallbackV[3] = {0.0f, 1.0f, 0.0f};
	if (cut && cut->has_rot != 0u)
	{
		QR_DismemberPresets_EulerXYZDegToBasis (cut->rot_deg, out_u, out_v, out_n);
		return;
	}

	float n[3] = {0.0f, 0.0f, 1.0f};
	if (cut)
		std::memcpy (n, cut->normal, sizeof (n));
	NormalizeVec3DefaultZ (n);

	float       u[3] {}, v[3] {};
	const float horiz = std::hypot (n[0], n[1]);
	if (horiz > 1e-5f)
	{
		u[0] = -n[1] / horiz;
		u[1] = n[0] / horiz;
		u[2] = 0.0f;
		v[0] = n[1] * u[2] - n[2] * u[1];
		v[1] = n[2] * u[0] - n[0] * u[2];
		v[2] = n[0] * u[1] - n[1] * u[0];
		NormalizeVec3Fallback (v, kFallbackV);
	}
	else
	{
		u[0] = 0.0f;
		u[1] = 1.0f;
		u[2] = 0.0f;
		v[0] = (n[2] >= 0.0f) ? -1.0f : 1.0f;
		v[1] = 0.0f;
		v[2] = 0.0f;
	}
	if (out_u)
		std::memcpy (out_u, u, sizeof (u));
	if (out_v)
		std::memcpy (out_v, v, sizeof (v));
	if (out_n)
		std::memcpy (out_n, n, sizeof (n));
}

void QR_DismemberPresets_InitDefaultCut (qr_cut_plane_def_t *out_cut, int index)
{
	if (!out_cut)
		return;
	*out_cut = {};
	std::snprintf (out_cut->name, sizeof (out_cut->name), "limb_%d", index + 1);
	out_cut->parent_piece = 0;
	out_cut->kind = QR_CUT_KIND_LIMB;
	out_cut->zone = QR_CUT_ZONE_AUTO;
	out_cut->normal[2] = 1.0f;
	out_cut->half_size[0] = 14.0f;
	out_cut->half_size[1] = 14.0f;
	out_cut->depth = 32.0f;
}

void QR_DismemberPresets_Init (void)
{
}

void QR_DismemberPresets_Clear (void)
{
	g_presets.items.clear ();
}

void QR_DismemberPresets_Shutdown (void)
{
	std::vector<qr_dismember_preset_t> ().swap (g_presets.items);
}

int QR_DismemberPresets_Upsert (const qr_dismember_preset_t *preset)
{
	return UpsertIntoVector (g_presets.items, preset);
}

int QR_DismemberPresets_Remove (const char *model_name, uint64_t topo_hash)
{
	if (!model_name)
		return 0;
	char norm[64] {};
	QR_DismemberPresets_NormalizeModelName (model_name, norm, sizeof (norm));
	const int idx = FindExactIndex (g_presets.items, norm, topo_hash);
	if (idx < 0)
		return 0;
	g_presets.items.erase (g_presets.items.begin () + idx);
	return 1;
}

const qr_dismember_preset_t *QR_DismemberPresets_Find (const char *model_name, uint64_t topo_hash)
{
	if (!model_name || model_name[0] == '\0')
		return nullptr;

	char norm[64] {};
	QR_DismemberPresets_NormalizeModelName (model_name, norm, sizeof (norm));
	int wildcard_idx = -1;

	for (size_t i = 0u; i < g_presets.items.size (); i++)
	{
		if (std::strcmp (g_presets.items[i].model_name, norm) != 0)
			continue;
		if (topo_hash != 0ull && g_presets.items[i].topology_hash == topo_hash)
			return &g_presets.items[i];
		if (g_presets.items[i].topology_hash == 0ull && wildcard_idx < 0)
			wildcard_idx = static_cast<int> (i);
	}
	if (topo_hash == 0ull)
	{
		for (size_t i = 0u; i < g_presets.items.size (); i++)
		{
			if (std::strcmp (g_presets.items[i].model_name, norm) == 0)
				return &g_presets.items[i];
		}
	}
	return (wildcard_idx >= 0) ? &g_presets.items[static_cast<size_t> (wildcard_idx)] : nullptr;
}

int QR_DismemberPresets_HasKind (const qr_dismember_preset_t *preset, uint8_t kind)
{
	if (!preset)
		return 0;
	for (uint32_t i = 0u; i < preset->num_cuts; i++)
	{
		if (preset->cuts[i].kind == kind)
			return 1;
	}
	return 0;
}

int QR_DismemberPresets_HasSeverableCuts (const qr_dismember_preset_t *preset)
{
	if (!preset)
		return 0;
	for (uint32_t i = 0u; i < preset->num_cuts; i++)
	{
		if (preset->cuts[i].kind == QR_CUT_KIND_LIMB || preset->cuts[i].kind == QR_CUT_KIND_TORSO)
			return 1;
	}
	return 0;
}

uint32_t QR_DismemberPresets_Count (void)
{
	return static_cast<uint32_t> (g_presets.items.size ());
}

const qr_dismember_preset_t *QR_DismemberPresets_GetByIndex (uint32_t index)
{
	return (index < g_presets.items.size ()) ? &g_presets.items[index] : nullptr;
}

void *QR_DismemberPresets_TakeSnapshot (void)
{
	auto *snap = new (std::nothrow) PresetStore ();
	if (!snap)
		return nullptr;
	snap->items = g_presets.items;
	return snap;
}

void QR_DismemberPresets_RestoreSnapshot (void *snapshot, int free_snapshot)
{
	auto *snap = static_cast<PresetStore *> (snapshot);
	if (!snap)
		return;
	g_presets.items = snap->items;
	if (free_snapshot)
		delete snap;
}

void QR_DismemberPresets_FreeSnapshot (void *snapshot)
{
	delete static_cast<PresetStore *> (snapshot);
}

int QR_DismemberPresets_LoadYamlBuffer (const char *yaml_text, size_t len, uint8_t source_scope)
{
	QR_DismemberPresets_Init ();
	if (!yaml_text || len == 0u)
		return 0;
	ParseYamlBufferInternal (yaml_text, len, source_scope, g_presets.items);
	return 1;
}

int QR_DismemberPresets_FormatYaml (int scope_filter, char **out_text, size_t *out_len)
{
	return FormatPresetSpanYaml (g_presets.items.data (), static_cast<uint32_t> (g_presets.items.size ()),
	                             scope_filter, out_text, out_len);
}

void QR_DismemberPresets_FreeBuffer (void *buf)
{
	std::free (buf);
}

int QR_DismemberPresets_WriteFile (const char *os_path, int scope_filter)
{
	char  *text = nullptr;
	size_t len = 0u;
	if (!os_path || os_path[0] == '\0')
		return 0;
	if (!QR_DismemberPresets_FormatYaml (scope_filter, &text, &len))
		return 0;

	FILE *f = std::fopen (os_path, "wb");
	if (!f)
	{
		std::free (text);
		return 0;
	}
	const bool write_ok = (len == 0u || std::fwrite (text, 1u, len, f) == len);
	std::fclose (f);
	std::free (text);
	return write_ok ? 1 : 0;
}

int QR_DismemberPresets_ParseYamlToArray (const char *yaml_text, size_t len, uint8_t source_scope,
                                          qr_dismember_preset_t **out_presets, uint32_t *out_count)
{
	if (!out_presets || !out_count)
		return 0;
	*out_presets = nullptr;
	*out_count = 0u;
	if (!yaml_text || len == 0u)
		return 1;

	std::vector<qr_dismember_preset_t> parsed;
	ParseYamlBufferInternal (yaml_text, len, source_scope, parsed);
	if (parsed.empty ())
		return 1;

	auto *arr = static_cast<qr_dismember_preset_t *> (std::malloc (parsed.size () * sizeof (qr_dismember_preset_t)));
	if (!arr)
		return 0;
	std::memcpy (arr, parsed.data (), parsed.size () * sizeof (qr_dismember_preset_t));
	*out_presets = arr;
	*out_count = static_cast<uint32_t> (parsed.size ());
	return 1;
}

int QR_DismemberPresets_FormatArrayYaml (const qr_dismember_preset_t *presets, uint32_t count, char **out_text,
                                         size_t *out_len)
{
	return FormatPresetSpanYaml (presets, count, -1, out_text, out_len);
}

void QR_DismemberPresets_FreeArray (qr_dismember_preset_t *presets)
{
	std::free (presets);
}

} // extern "C"
