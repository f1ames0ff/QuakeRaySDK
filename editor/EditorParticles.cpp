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

#include "EditorParticles.h"

#include "Assets.h"
#include "EditorSpatial.h"
#include "Scene.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>

namespace
{

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr uint64_t kMaxFgaVoxels = 4194304ull;

void NormalizeSafe3(const float in[3], float out[3], const float fallback[3])
{
    const float lenSq = in[0] * in[0] + in[1] * in[1] + in[2] * in[2];
    if (lenSq <= 1e-10f || !std::isfinite(lenSq))
    {
        std::copy_n(fallback, 3, out);
        return;
    }
    const float invLen = 1.0f / std::sqrt(lenSq);
    out[0] = in[0] * invLen;
    out[1] = in[1] * invLen;
    out[2] = in[2] * invLen;
}

void BuildEulerRotation3x3(const float anglesDeg[3], float rot[3][3])
{
    const float rx = anglesDeg[0] * kDegToRad;
    const float ry = anglesDeg[1] * kDegToRad;
    const float rz = anglesDeg[2] * kDegToRad;
    const float cx = std::cos(rx), sx = std::sin(rx);
    const float cy = std::cos(ry), sy = std::sin(ry);
    const float cz = std::cos(rz), sz = std::sin(rz);

    rot[0][0] = cz * cy;
    rot[0][1] = cz * sy * sx - sz * cx;
    rot[0][2] = cz * sy * cx + sz * sx;

    rot[1][0] = sz * cy;
    rot[1][1] = sz * sy * sx + cz * cx;
    rot[1][2] = sz * sy * cx - cz * sx;

    rot[2][0] = -sy;
    rot[2][1] = cy * sx;
    rot[2][2] = cy * cx;
}

std::string_view TrimSv(std::string_view sv)
{
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front())))
    {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back())))
    {
        sv.remove_suffix(1);
    }
    return sv;
}

std::string_view UnquoteSv(std::string_view sv)
{
    sv = TrimSv(sv);
    const bool doubleQ = sv.size() >= 2 && sv.front() == '"' && sv.back() == '"';
    const bool singleQ = sv.size() >= 2 && sv.front() == '\'' && sv.back() == '\'';
    if (doubleQ || singleQ)
    {
        sv.remove_prefix(1);
        sv.remove_suffix(1);
    }
    return sv;
}

size_t LeadingSpaces(std::string_view line)
{
    size_t i = 0;
    while (i < line.size() && line[i] == ' ')
    {
        i++;
    }
    return i;
}

bool IsMeaningfulYamlLine(std::string_view line)
{
    const std::string_view trimmed = TrimSv(line);
    return !trimmed.empty() && trimmed.front() != '#';
}

std::string FormatFloatCompact(float v)
{
    char buf[64] = {};
    std::snprintf(buf, sizeof(buf), "%.4g", double(std::abs(v) < 1e-6f ? 0.0f : v));
    return std::string(buf);
}

std::string FormatVec(const float *v, size_t count)
{
    std::string out = "[";
    for (size_t i = 0; i < count; i++)
    {
        if (i > 0)
        {
            out += ", ";
        }
        out += FormatFloatCompact(v[i]);
    }
    out += "]";
    return out;
}

bool ParseBoolValue(std::string_view val, bool fallback)
{
    val = UnquoteSv(val);
    if (val == "1" || val == "true" || val == "yes")
    {
        return true;
    }
    if (val == "0" || val == "false" || val == "no")
    {
        return false;
    }
    return fallback;
}

float ParseFloatValue(std::string_view val, float fallback)
{
    std::string s(UnquoteSv(val));
    if (s.empty())
    {
        return fallback;
    }
    char *end = nullptr;
    const float parsed = std::strtof(s.c_str(), &end);
    return (end != s.c_str() && std::isfinite(parsed)) ? parsed : fallback;
}

uint32_t ParseUIntValue(std::string_view val, uint32_t fallback)
{
    std::string s(UnquoteSv(val));
    if (s.empty())
    {
        return fallback;
    }
    char *end = nullptr;
    const unsigned long parsed = std::strtoul(s.c_str(), &end, 10);
    return end != s.c_str() ? static_cast<uint32_t>(parsed) : fallback;
}

void ParseFloatArray(std::string_view val, float *out, size_t count)
{
    val = TrimSv(val);
    if (!val.empty() && val.front() == '[')
    {
        val.remove_prefix(1);
    }
    if (!val.empty() && val.back() == ']')
    {
        val.remove_suffix(1);
    }

    size_t idx = 0;
    while (idx < count && !val.empty())
    {
        const size_t comma = val.find(',');
        const std::string_view part = comma == std::string_view::npos ? val : val.substr(0, comma);
        out[idx] = ParseFloatValue(part, out[idx]);
        idx++;
        if (comma == std::string_view::npos)
        {
            break;
        }
        val.remove_prefix(comma + 1);
    }
}

EditorParticlePreset ParsePresetName(std::string_view val)
{
    val = UnquoteSv(val);
    for (uint32_t i = 0; i < uint32_t(EditorParticlePreset::Count); i++)
    {
        const auto p = static_cast<EditorParticlePreset>(i);
        if (val == EditorParticlePresetLabel(p))
        {
            return p;
        }
    }
    return EditorParticlePreset::Custom;
}

QrGpuParticleRenderMode ParseRenderModeName(std::string_view val)
{
    static constexpr struct
    {
        const char *name;
        QrGpuParticleRenderMode mode;
    } kModes[] = {
        { "spark", QR_GPU_PARTICLE_RENDER_SPARK },
        { "billboard", QR_GPU_PARTICLE_RENDER_BILLBOARD },
        { "retro_square", QR_GPU_PARTICLE_RENDER_RETRO_SQUARE },
        { "debris_3d", QR_GPU_PARTICLE_RENDER_DEBRIS_3D },
        { "liquid", QR_GPU_PARTICLE_RENDER_LIQUID },
        { "nail_3d", QR_GPU_PARTICLE_RENDER_NAIL_3D },
        { "glow_orb", QR_GPU_PARTICLE_RENDER_GLOW_ORB },
        { "bubble", QR_GPU_PARTICLE_RENDER_BUBBLE },
    };
    val = UnquoteSv(val);
    for (const auto &entry : kModes)
    {
        if (val == entry.name)
        {
            return entry.mode;
        }
    }
    return QR_GPU_PARTICLE_RENDER_SPARK;
}

QrVectorFieldKind ParseFieldKindName(std::string_view val)
{
    static constexpr struct
    {
        const char *name;
        QrVectorFieldKind kind;
    } kKinds[] = {
        { "lut_3d", QR_VECTOR_FIELD_KIND_LUT_3D },
        { "curl_noise", QR_VECTOR_FIELD_KIND_CURL_NOISE },
        { "vortex", QR_VECTOR_FIELD_KIND_VORTEX },
        { "point_force", QR_VECTOR_FIELD_KIND_POINT_FORCE },
        { "directional", QR_VECTOR_FIELD_KIND_DIRECTIONAL },
    };
    val = UnquoteSv(val);
    for (const auto &entry : kKinds)
    {
        if (val == entry.name)
        {
            return entry.kind;
        }
    }
    return QR_VECTOR_FIELD_KIND_CURL_NOISE;
}

QrParticleLightStyleMode ParseLightStyleModeName(std::string_view val)
{
    static constexpr struct
    {
        const char *name;
        QrParticleLightStyleMode mode;
    } kModes[] = {
        { "none", QR_PARTICLE_LIGHT_STYLE_NONE },
        { "modulate", QR_PARTICLE_LIGHT_STYLE_MODULATE },
        { "flicker_burst", QR_PARTICLE_LIGHT_STYLE_FLICKER_BURST },
        { "on_low", QR_PARTICLE_LIGHT_STYLE_ON_LOW },
        { "on_high", QR_PARTICLE_LIGHT_STYLE_ON_HIGH },
    };
    val = UnquoteSv(val);
    for (const auto &entry : kModes)
    {
        if (val == entry.name)
        {
            return entry.mode;
        }
    }
    return QR_PARTICLE_LIGHT_STYLE_NONE;
}

QrSurfaceStainKind ParseSurfaceStainKindName(std::string_view val)
{
    static constexpr struct
    {
        const char *name;
        QrSurfaceStainKind kind;
    } kKinds[] = {
        { "none", QR_SURFACE_STAIN_NONE },
        { "blood", QR_SURFACE_STAIN_BLOOD },
        { "acid", QR_SURFACE_STAIN_ACID },
        { "water", QR_SURFACE_STAIN_WATER },
        { "lava", QR_SURFACE_STAIN_LAVA },
        { "scorch", QR_SURFACE_STAIN_SCORCH },
        { "custom", QR_SURFACE_STAIN_CUSTOM },
    };
    val = UnquoteSv(val);
    for (const auto &entry : kKinds)
    {
        if (val == entry.name)
        {
            return entry.kind;
        }
    }
    return QR_SURFACE_STAIN_NONE;
}

int32_t ParseLightStyleIndex(std::string_view val)
{
    static constexpr const char *kStyleNames[] = {
        "steady",        "flicker",      "slow strong pulse", "candle",       "fast strobe",
        "gentle pulse",  "flicker B",    "candle B",          "candle C",     "slow strobe",
        "fluorescent",   "slow pulse",
    };
    std::string lower(UnquoteSv(val));
    for (char &ch : lower)
    {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    for (int32_t i = 0; i < int32_t(std::size(kStyleNames)); i++)
    {
        std::string pattern(kStyleNames[i]);
        for (char &ch : pattern)
        {
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        if (lower == pattern)
        {
            return i;
        }
    }
    char *end = nullptr;
    const long parsed = std::strtol(lower.c_str(), &end, 10);
    if (end != lower.c_str())
    {
        return std::clamp(int32_t(parsed), 0, int32_t(QR_LIGHT_STYLE_COUNT) - 1);
    }
    return 0;
}

void ScanNearestAnimatedLights(const float origin[3], const std::vector<EditorLight> &lights,
                               float maxDistSq, float &bestDistSq, int32_t &bestStyle)
{
    for (const EditorLight &light : lights)
    {
        if (!light.enabled || !light.hasStyle || light.style <= 0 ||
            light.style >= int32_t(QR_LIGHT_STYLE_COUNT))
        {
            continue;
        }
        const float dx = light.position[0] - origin[0];
        const float dy = light.position[1] - origin[1];
        const float dz = light.position[2] - origin[2];
        const float distSq = dx * dx + dy * dy + dz * dz;
        if (distSq <= maxDistSq && distSq < bestDistSq)
        {
            bestDistSq = distSq;
            bestStyle = light.style;
        }
    }
}

template <typename T>
struct YamlFieldBinding
{
    const char *key;
    void (*apply)(T &dst, std::string_view val);
};

template <typename T, typename BindingArray>
void ApplyYamlBinding(const BindingArray &bindings, std::string_view key, std::string_view val, T &dst)
{
    for (const auto &b : bindings)
    {
        if (key == b.key)
        {
            b.apply(dst, val);
            return;
        }
    }
}

void ApplyEmitterField(std::string_view key, std::string_view val, EditorParticleEmitterDef &dst)
{
    using B = YamlFieldBinding<EditorParticleEmitterDef>;
    static constexpr B kBindings[] = {
        { "name", [](EditorParticleEmitterDef &d, std::string_view v) { d.name = std::string(UnquoteSv(v)); } },
        { "enabled", [](EditorParticleEmitterDef &d, std::string_view v) { d.enabled = ParseBoolValue(v, d.enabled); } },
        { "preset", [](EditorParticleEmitterDef &d, std::string_view v) { d.preset = ParsePresetName(v); } },
        { "origin", [](EditorParticleEmitterDef &d, std::string_view v) { ParseFloatArray(v, d.origin, 3); } },
        { "direction", [](EditorParticleEmitterDef &d, std::string_view v) { ParseFloatArray(v, d.direction, 3); } },
        { "cone_half_angle", [](EditorParticleEmitterDef &d, std::string_view v) { d.coneHalfAngleDeg = ParseFloatValue(v, d.coneHalfAngleDeg); } },
        { "spawn_rate", [](EditorParticleEmitterDef &d, std::string_view v) { d.spawnRate = ParseFloatValue(v, d.spawnRate); } },
        { "burst_count", [](EditorParticleEmitterDef &d, std::string_view v) { d.burstCount = ParseUIntValue(v, d.burstCount); } },
        { "origin_jitter", [](EditorParticleEmitterDef &d, std::string_view v) { d.originJitterUnits = ParseFloatValue(v, d.originJitterUnits); } },
        { "spawn_box_half_extents", [](EditorParticleEmitterDef &d, std::string_view v) { ParseFloatArray(v, d.spawnBoxHalfExtents, 3); } },
        { "speed_min", [](EditorParticleEmitterDef &d, std::string_view v) { d.speedMinUnits = ParseFloatValue(v, d.speedMinUnits); } },
        { "speed_max", [](EditorParticleEmitterDef &d, std::string_view v) { d.speedMaxUnits = ParseFloatValue(v, d.speedMaxUnits); } },
        { "size_min", [](EditorParticleEmitterDef &d, std::string_view v) { d.sizeStartMinUnits = ParseFloatValue(v, d.sizeStartMinUnits); } },
        { "size_max", [](EditorParticleEmitterDef &d, std::string_view v) { d.sizeStartMaxUnits = ParseFloatValue(v, d.sizeStartMaxUnits); } },
        { "size_end_scale", [](EditorParticleEmitterDef &d, std::string_view v) { d.sizeEndScale = ParseFloatValue(v, d.sizeEndScale); } },
        { "velocity_stretch", [](EditorParticleEmitterDef &d, std::string_view v) { d.velocityStretch = ParseFloatValue(v, d.velocityStretch); } },
        { "lifetime_min", [](EditorParticleEmitterDef &d, std::string_view v) { d.lifetimeMin = ParseFloatValue(v, d.lifetimeMin); } },
        { "lifetime_max", [](EditorParticleEmitterDef &d, std::string_view v) { d.lifetimeMax = ParseFloatValue(v, d.lifetimeMax); } },
        { "gravity_scale", [](EditorParticleEmitterDef &d, std::string_view v) { d.gravityScale = ParseFloatValue(v, d.gravityScale); } },
        { "drag", [](EditorParticleEmitterDef &d, std::string_view v) { d.drag = ParseFloatValue(v, d.drag); } },
        { "restitution", [](EditorParticleEmitterDef &d, std::string_view v) { d.restitution = ParseFloatValue(v, d.restitution); } },
        { "friction", [](EditorParticleEmitterDef &d, std::string_view v) { d.friction = ParseFloatValue(v, d.friction); } },
        { "color_start", [](EditorParticleEmitterDef &d, std::string_view v) { ParseFloatArray(v, d.colorStart, 4); } },
        { "color_end", [](EditorParticleEmitterDef &d, std::string_view v) { ParseFloatArray(v, d.colorEnd, 4); } },
        { "emission", [](EditorParticleEmitterDef &d, std::string_view v) { d.emission = ParseFloatValue(v, d.emission); } },
        { "spin_speed", [](EditorParticleEmitterDef &d, std::string_view v) { d.spinSpeed = ParseFloatValue(v, d.spinSpeed); } },
        { "render_mode", [](EditorParticleEmitterDef &d, std::string_view v) { d.renderMode = ParseRenderModeName(v); } },
        { "collide_world", [](EditorParticleEmitterDef &d, std::string_view v) { d.collideWorld = ParseBoolValue(v, d.collideWorld); } },
        { "rest_on_floor", [](EditorParticleEmitterDef &d, std::string_view v) { d.restOnFloor = ParseBoolValue(v, d.restOnFloor); } },
        { "affected_by_vector_fields", [](EditorParticleEmitterDef &d, std::string_view v) { d.affectedByVectorFields = ParseBoolValue(v, d.affectedByVectorFields); } },
        { "self_lit", [](EditorParticleEmitterDef &d, std::string_view v) { d.selfLit = ParseBoolValue(v, d.selfLit); } },
        { "additive_blend", [](EditorParticleEmitterDef &d, std::string_view v) { d.additiveBlend = ParseBoolValue(v, d.additiveBlend); } },
        { "affected_by_media", [](EditorParticleEmitterDef &d, std::string_view v) { d.affectedByMedia = ParseBoolValue(v, d.affectedByMedia); } },
        { "extinguish_in_liquid", [](EditorParticleEmitterDef &d, std::string_view v) { d.extinguishInLiquid = ParseBoolValue(v, d.extinguishInLiquid); } },
        { "pop_on_liquid_exit", [](EditorParticleEmitterDef &d, std::string_view v) { d.popOnLiquidExit = ParseBoolValue(v, d.popOnLiquidExit); } },
        { "float_on_surface", [](EditorParticleEmitterDef &d, std::string_view v) { d.floatOnSurface = ParseBoolValue(v, d.floatOnSurface); } },
        { "no_floor_rest_in_liquid", [](EditorParticleEmitterDef &d, std::string_view v) { d.noFloorRestInLiquid = ParseBoolValue(v, d.noFloorRestInLiquid); } },
        { "kill_on_collision", [](EditorParticleEmitterDef &d, std::string_view v) { d.killOnCollision = ParseBoolValue(v, d.killOnCollision); } },
        { "kill_on_liquid_entry", [](EditorParticleEmitterDef &d, std::string_view v) { d.killOnLiquidEntry = ParseBoolValue(v, d.killOnLiquidEntry); } },
        { "shatter_on_collision", [](EditorParticleEmitterDef &d, std::string_view v) { d.shatterOnCollision = ParseBoolValue(v, d.shatterOnCollision); } },
        { "soft_depth_fade", [](EditorParticleEmitterDef &d, std::string_view v) { d.softDepthFade = ParseBoolValue(v, d.softDepthFade); } },
        { "buoyancy", [](EditorParticleEmitterDef &d, std::string_view v) { d.buoyancy = ParseFloatValue(v, d.buoyancy); } },
        { "medium_drag_scale", [](EditorParticleEmitterDef &d, std::string_view v) { d.mediumDragScale = ParseFloatValue(v, d.mediumDragScale); } },
        { "quench_rate", [](EditorParticleEmitterDef &d, std::string_view v) { d.quenchRate = ParseFloatValue(v, d.quenchRate); } },
        { "hazard_decay_rate", [](EditorParticleEmitterDef &d, std::string_view v) { d.hazardDecayRate = ParseFloatValue(v, d.hazardDecayRate); } },
        { "entry_speed_retention", [](EditorParticleEmitterDef &d, std::string_view v) { d.entrySpeedRetention = ParseFloatValue(v, d.entrySpeedRetention); } },
        { "medium_turbulence_scale", [](EditorParticleEmitterDef &d, std::string_view v) { d.mediumTurbulenceScale = ParseFloatValue(v, d.mediumTurbulenceScale); } },
        { "texture", [](EditorParticleEmitterDef &d, std::string_view v) { d.textureName = std::string(UnquoteSv(v)); } },
        { "light_style_mode", [](EditorParticleEmitterDef &d, std::string_view v) { d.lightStyleMode = ParseLightStyleModeName(v); } },
        { "light_style_auto", [](EditorParticleEmitterDef &d, std::string_view v) { d.lightStyleAuto = ParseBoolValue(v, d.lightStyleAuto); } },
        { "light_style", [](EditorParticleEmitterDef &d, std::string_view v) { d.lightStyleIndex = ParseLightStyleIndex(v); } },
        { "light_style_threshold", [](EditorParticleEmitterDef &d, std::string_view v) { d.lightStyleThreshold = ParseFloatValue(v, d.lightStyleThreshold); } },
        { "light_style_cooldown", [](EditorParticleEmitterDef &d, std::string_view v) { d.lightStyleCooldown = ParseFloatValue(v, d.lightStyleCooldown); } },
        { "leave_stain", [](EditorParticleEmitterDef &d, std::string_view v) { d.leaveStain = ParseBoolValue(v, d.leaveStain); } },
        { "stain_kind", [](EditorParticleEmitterDef &d, std::string_view v) { d.stainKind = ParseSurfaceStainKindName(v); } },
        { "stain_radius", [](EditorParticleEmitterDef &d, std::string_view v) { d.stainRadiusUnits = ParseFloatValue(v, d.stainRadiusUnits); } },
        { "stain_opacity", [](EditorParticleEmitterDef &d, std::string_view v) { d.stainOpacity = ParseFloatValue(v, d.stainOpacity); } },
        { "stain_wetness", [](EditorParticleEmitterDef &d, std::string_view v) { d.stainWetness = ParseFloatValue(v, d.stainWetness); } },
        { "stain_heat", [](EditorParticleEmitterDef &d, std::string_view v) { d.stainHeat = ParseFloatValue(v, d.stainHeat); } },
        { "stain_color", [](EditorParticleEmitterDef &d, std::string_view v) { ParseFloatArray(v, d.stainColor, 3); } },
        { "preset_ref", [](EditorParticleEmitterDef &d, std::string_view v) { d.presetRef = std::string(UnquoteSv(v)); } },
        { "event", [](EditorParticleEmitterDef &d, std::string_view v) { d.eventName = std::string(UnquoteSv(v)); } },
        { "event_name", [](EditorParticleEmitterDef &d, std::string_view v) { d.eventName = std::string(UnquoteSv(v)); } },
        { "target_entity", [](EditorParticleEmitterDef &d, std::string_view v) { d.targetEntity = std::string(UnquoteSv(v)); } },
        { "target_class", [](EditorParticleEmitterDef &d, std::string_view v) { d.targetClass = std::string(UnquoteSv(v)); } },
        { "trigger", [](EditorParticleEmitterDef &d, std::string_view v) {
            const std::string_view u = UnquoteSv(v);
            d.triggerMode = (u == "1" || u == "true" || u == "on_event" || u == "event") ? 1 : 0;
        } },
        { "trigger_mode", [](EditorParticleEmitterDef &d, std::string_view v) {
            const std::string_view u = UnquoteSv(v);
            d.triggerMode = (u == "1" || u == "true" || u == "on_event" || u == "event") ? 1 : 0;
        } },
        { "replace_global", [](EditorParticleEmitterDef &d, std::string_view v) { d.replaceGlobal = ParseBoolValue(v, d.replaceGlobal); } },
    };
    ApplyYamlBinding(kBindings, key, val, dst);
}

void ApplyEffectBindingField(std::string_view key, std::string_view val, EditorEffectBindingDef &dst)
{
    if (key == "event") dst.event = std::string(UnquoteSv(val));
    else if (key == "asset") dst.asset = std::string(UnquoteSv(val));
    else if (key == "target_entity") dst.targetEntity = std::string(UnquoteSv(val));
    else if (key == "target_class") dst.targetClass = std::string(UnquoteSv(val));
    else if (key == "preset") dst.preset = std::string(UnquoteSv(val));
    else if (key == "scale") dst.scale = ParseFloatValue(val, dst.scale);
    else if (key == "offset") ParseFloatArray(val, dst.offset, 3);
    else if (key == "replace_global") dst.replaceGlobal = ParseBoolValue(val, dst.replaceGlobal);
}

void ApplyVectorFieldKey(std::string_view key, std::string_view val, EditorVectorFieldDef &dst)
{
    using B = YamlFieldBinding<EditorVectorFieldDef>;
    static constexpr B kBindings[] = {
        { "name", [](EditorVectorFieldDef &d, std::string_view v) { d.name = std::string(UnquoteSv(v)); } },
        { "enabled", [](EditorVectorFieldDef &d, std::string_view v) { d.enabled = ParseBoolValue(v, d.enabled); } },
        { "kind", [](EditorVectorFieldDef &d, std::string_view v) { d.kind = ParseFieldKindName(v); } },
        { "fga_path", [](EditorVectorFieldDef &d, std::string_view v) { d.fgaPath = std::string(UnquoteSv(v)); } },
        { "center", [](EditorVectorFieldDef &d, std::string_view v) { ParseFloatArray(v, d.center, 3); } },
        { "half_extents", [](EditorVectorFieldDef &d, std::string_view v) { ParseFloatArray(v, d.halfExtents, 3); } },
        { "angles", [](EditorVectorFieldDef &d, std::string_view v) { ParseFloatArray(v, d.anglesDeg, 3); } },
        { "axis", [](EditorVectorFieldDef &d, std::string_view v) { ParseFloatArray(v, d.axis, 3); } },
        { "intensity", [](EditorVectorFieldDef &d, std::string_view v) { d.intensityUnits = ParseFloatValue(v, d.intensityUnits); } },
        { "max_speed", [](EditorVectorFieldDef &d, std::string_view v) { d.maxSpeedUnits = ParseFloatValue(v, d.maxSpeedUnits); } },
        { "tightness", [](EditorVectorFieldDef &d, std::string_view v) { d.tightness = ParseFloatValue(v, d.tightness); } },
        { "edge_falloff", [](EditorVectorFieldDef &d, std::string_view v) { d.edgeFalloff = ParseFloatValue(v, d.edgeFalloff); } },
        { "curl_frequency", [](EditorVectorFieldDef &d, std::string_view v) { d.curlFrequencyPerUnit = ParseFloatValue(v, d.curlFrequencyPerUnit); } },
        { "curl_scroll_speed", [](EditorVectorFieldDef &d, std::string_view v) { d.curlScrollUnitsPerSec = ParseFloatValue(v, d.curlScrollUnitsPerSec); } },
    };
    ApplyYamlBinding(kBindings, key, val, dst);
}

bool SplitKeyVal(std::string_view line, std::string_view &outKey, std::string_view &outVal)
{
    const size_t colon = line.find(':');
    if (colon == std::string_view::npos)
    {
        return false;
    }
    outKey = TrimSv(line.substr(0, colon));
    outVal = TrimSv(line.substr(colon + 1));
    return !outKey.empty();
}

std::string_view StripLineEnd(std::string_view line)
{
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
    {
        line.remove_suffix(1);
    }
    return line;
}

std::vector<std::string_view> SplitLinesKeepEnd(std::string_view text)
{
    std::vector<std::string_view> lines;
    size_t pos = 0;
    while (pos < text.size())
    {
        const size_t nl = text.find('\n', pos);
        if (nl == std::string_view::npos)
        {
            lines.push_back(text.substr(pos));
            break;
        }
        lines.push_back(text.substr(pos, nl - pos + 1));
        pos = nl + 1;
    }
    return lines;
}

bool FindLevelSectionRange(const std::vector<std::string_view> &lines, const std::string &levelKey,
                           size_t &outHead, size_t &outEnd)
{
    outHead = lines.size();
    outEnd = lines.size();
    for (size_t i = 0; i < lines.size(); i++)
    {
        const std::string_view clean = StripLineEnd(lines[i]);
        if (!IsMeaningfulYamlLine(clean) || LeadingSpaces(clean) != 0)
        {
            continue;
        }
        std::string_view k, v;
        if (!SplitKeyVal(clean, k, v) || UnquoteSv(k) != levelKey)
        {
            continue;
        }
        outHead = i + 1;
        for (size_t j = outHead; j < lines.size(); j++)
        {
            const std::string_view c2 = StripLineEnd(lines[j]);
            if (IsMeaningfulYamlLine(c2) && LeadingSpaces(c2) == 0)
            {
                outEnd = j;
                break;
            }
        }
        return true;
    }
    return false;
}

std::vector<float> TokenizeFgaNumbers(std::string_view text)
{
    std::vector<float> numbers;
    size_t i = 0;
    while (i < text.size())
    {
        const char ch = text[i];
        if (std::isspace(static_cast<unsigned char>(ch)) || ch == ',')
        {
            i++;
            continue;
        }
        size_t j = i;
        while (j < text.size() && !std::isspace(static_cast<unsigned char>(text[j])) && text[j] != ',')
        {
            j++;
        }
        const std::string token(text.substr(i, j - i));
        char *end = nullptr;
        const float val = std::strtof(token.c_str(), &end);
        if (end == token.c_str() || !std::isfinite(val))
        {
            return {};
        }
        numbers.push_back(val);
        i = j;
    }
    return numbers;
}

struct MediumPresetTemplate
{
    bool affectedByMedia;
    bool extinguishInLiquid;
    bool popOnLiquidExit;
    bool floatOnSurface;
    bool noFloorRestInLiquid;
    float buoyancy;
    float dragScale;
    float quenchRate;
    float hazardDecayRate;
    float entrySpeedRetention;
    float turbulenceScale;
};

struct ExtraPresetFlags
{
    float spawnBox[3];
    float originJitter;
    bool downDirection;
    bool killOnCollision;
    bool killOnLiquidEntry;
    bool shatterOnCollision;
    bool softDepthFade;
};

struct StainPresetTemplate
{
    bool leaveStain;
    QrSurfaceStainKind kind;
    float radiusUnits;
    float opacity;
    float wetness;
    float heat;
    float color[3];
};

struct PresetTemplate
{
    EditorParticlePreset preset;
    QrGpuParticleRenderMode renderMode;
    float coneDeg;
    float spawnRate;
    uint32_t burstCount;
    float speedMin;
    float speedMax;
    float sizeMin;
    float sizeMax;
    float sizeEndScale;
    float velocityStretch;
    float lifeMin;
    float lifeMax;
    float gravityScale;
    float drag;
    float restitution;
    float friction;
    float colorStart[4];
    float colorEnd[4];
    float emission;
    float spinSpeed;
    bool collideWorld;
    bool restOnFloor;
    bool affectedByFields;
    bool selfLit;
    bool additiveBlend;
    MediumPresetTemplate medium;
    ExtraPresetFlags extra;
    StainPresetTemplate stain;
};

constexpr PresetTemplate kPresetTemplates[] = {
    {
        EditorParticlePreset::ExplosionSparks, QR_GPU_PARTICLE_RENDER_SPARK,
        72.0f, 0.0f, 96u, 160.0f, 420.0f, 2.2f, 4.6f, 0.15f, 0.035f, 0.9f, 2.1f,
        1.15f, 0.7f, 0.58f, 0.25f,
        { 1.0f, 0.76f, 0.28f, 1.0f }, { 1.0f, 0.14f, 0.02f, 0.0f },
        32.0f, 0.0f, true, false, true, true, true,
        { true, true, false, false, false, 0.15f, 2.2f, 16.0f, 0.0f, 0.20f, 0.0f },
        { { 0.0f, 0.0f, 0.0f }, 4.0f, false, false, false, false, false },
        { false, QR_SURFACE_STAIN_NONE, 0.0f, 0.0f, 0.0f, 0.0f, { 0.0f, 0.0f, 0.0f } },
    },
    {
        EditorParticlePreset::MetalStrikeSparks, QR_GPU_PARTICLE_RENDER_SPARK,
        28.0f, 0.0f, 48u, 220.0f, 500.0f, 1.6f, 3.2f, 0.10f, 0.040f, 0.6f, 1.4f,
        1.25f, 0.4f, 0.72f, 0.15f,
        { 1.0f, 0.92f, 0.65f, 1.0f }, { 1.0f, 0.30f, 0.04f, 0.0f },
        26.0f, 0.0f, true, false, true, true, true,
        { true, true, false, false, false, 0.10f, 2.0f, 15.0f, 0.0f, 0.22f, 0.0f },
        { { 0.0f, 0.0f, 0.0f }, 4.0f, false, false, false, false, false },
        { false, QR_SURFACE_STAIN_NONE, 0.0f, 0.0f, 0.0f, 0.0f, { 0.0f, 0.0f, 0.0f } },
    },
    {
        EditorParticlePreset::LightningConcreteHit, QR_GPU_PARTICLE_RENDER_DEBRIS_3D,
        46.0f, 0.0f, 24u, 95.0f, 260.0f, 2.8f, 5.8f, 0.90f, 0.0f, 2.0f, 4.5f,
        1.35f, 0.35f, 0.35f, 0.65f,
        { 0.24f, 0.22f, 0.19f, 1.0f }, { 0.16f, 0.15f, 0.13f, 1.0f },
        0.0f, 6.0f, true, true, false, false, false,
        { true, false, false, false, false, 0.70f, 1.2f, 0.0f, 1.5f, 0.45f, 0.15f },
        { { 0.0f, 0.0f, 0.0f }, 4.0f, false, false, false, false, false },
        { false, QR_SURFACE_STAIN_NONE, 0.0f, 0.0f, 0.0f, 0.0f, { 0.0f, 0.0f, 0.0f } },
    },
    {
        EditorParticlePreset::FireEmbers, QR_GPU_PARTICLE_RENDER_SPARK,
        35.0f, 48.0f, 24u, 45.0f, 110.0f, 1.4f, 2.8f, 0.25f, 0.020f, 1.4f, 3.0f,
        -0.18f, 0.9f, 0.40f, 0.25f,
        { 1.0f, 0.55f, 0.14f, 1.0f }, { 0.95f, 0.12f, 0.02f, 0.0f },
        10.0f, 0.0f, true, false, true, true, true,
        { true, true, false, false, false, 0.0f, 2.0f, 14.0f, 0.0f, 0.15f, 0.0f },
        { { 0.0f, 0.0f, 0.0f }, 4.0f, false, false, false, false, false },
        { false, QR_SURFACE_STAIN_NONE, 0.0f, 0.0f, 0.0f, 0.0f, { 0.0f, 0.0f, 0.0f } },
    },
    {
        EditorParticlePreset::WindDust, QR_GPU_PARTICLE_RENDER_BILLBOARD,
        85.0f, 30.0f, 24u, 18.0f, 55.0f, 3.5f, 7.0f, 1.60f, 0.0f, 2.4f, 4.6f,
        0.02f, 0.7f, 0.10f, 0.50f,
        { 0.85f, 0.82f, 0.76f, 0.35f }, { 0.75f, 0.72f, 0.68f, 0.0f },
        0.0f, 1.5f, true, false, true, false, false,
        { true, false, false, false, true, 0.02f, 2.5f, 2.5f, 3.0f, 0.20f, 1.0f },
        { { 0.0f, 0.0f, 0.0f }, 4.0f, false, false, false, false, false },
        { false, QR_SURFACE_STAIN_NONE, 0.0f, 0.0f, 0.0f, 0.0f, { 0.0f, 0.0f, 0.0f } },
    },
    {
        EditorParticlePreset::QuakeRetroShotgun, QR_GPU_PARTICLE_RENDER_RETRO_SQUARE,
        38.0f, 0.0f, 28u, 90.0f, 240.0f, 2.0f, 3.6f, 1.00f, 0.0f, 4.5f, 7.0f,
        1.15f, 0.45f, 0.40f, 0.62f,
        { 0.72f, 0.66f, 0.54f, 1.0f }, { 0.58f, 0.52f, 0.42f, 1.0f },
        0.0f, 0.0f, true, true, false, false, false,
        { true, false, false, false, false, 0.70f, 1.2f, 0.0f, 1.5f, 0.45f, 0.15f },
        { { 0.0f, 0.0f, 0.0f }, 4.0f, false, false, false, false, false },
        { false, QR_SURFACE_STAIN_NONE, 0.0f, 0.0f, 0.0f, 0.0f, { 0.0f, 0.0f, 0.0f } },
    },
    {
        EditorParticlePreset::QuakeRetroBlood, QR_GPU_PARTICLE_RENDER_RETRO_SQUARE,
        42.0f, 0.0f, 32u, 80.0f, 220.0f, 2.2f, 4.0f, 1.00f, 0.0f, 5.0f, 8.0f,
        1.15f, 0.40f, 0.25f, 0.75f,
        { 0.205f, 0.0f, 0.0f, 1.0f }, { 0.110f, 0.0f, 0.0f, 1.0f },
        0.0f, 0.0f, true, true, false, false, false,
        { true, false, false, true, true, 1.45f, 2.0f, 1.20f, 5.0f, 0.16f, 0.65f },
        { { 0.0f, 0.0f, 0.0f }, 4.0f, false, false, false, false, false },
        { true, QR_SURFACE_STAIN_BLOOD, 6.5f, 0.55f, 0.85f, 0.0f, { 0.068f, 0.0f, 0.0f } },
    },
    {
        EditorParticlePreset::ElectricShortCircuit, QR_GPU_PARTICLE_RENDER_SPARK,
        65.0f, 0.0f, 32u, 150.0f, 440.0f, 1.6f, 3.4f, 0.12f, 0.042f, 0.45f, 1.25f,
        1.30f, 0.45f, 0.72f, 0.18f,
        { 0.72f, 0.94f, 1.0f, 1.0f }, { 0.22f, 0.52f, 1.0f, 0.0f },
        44.0f, 0.0f, true, false, true, true, true,
        { true, false, false, false, false, 0.10f, 1.8f, 6.0f, 0.5f, 0.25f, 0.0f },
        { { 0.0f, 0.0f, 0.0f }, 4.0f, false, false, false, false, false },
        { false, QR_SURFACE_STAIN_NONE, 0.0f, 0.0f, 0.0f, 0.0f, { 0.0f, 0.0f, 0.0f } },
    },
    {
        EditorParticlePreset::WaterSplash, QR_GPU_PARTICLE_RENDER_LIQUID,
        45.0f, 0.0f, 30u, 65.0f, 195.0f, 1.6f, 2.8f, 0.78f, 0.022f, 0.45f, 0.95f,
        1.15f, 0.45f, 0.08f, 0.65f,
        { 0.45f, 0.57f, 0.68f, 0.24f }, { 0.45f, 0.57f, 0.68f, 0.20f },
        0.0f, 0.0f, true, true, false, false, false,
        { true, false, false, false, true, 0.92f, 1.2f, 0.0f, 0.0f, 0.35f, 0.25f },
        { { 0.0f, 0.0f, 0.0f }, 5.5f, false, false, true, false, false },
        { true, QR_SURFACE_STAIN_WATER, 8.5f, 0.0f, 0.95f, 0.0f, { 0.0f, 0.0f, 0.0f } },
    },
    {
        EditorParticlePreset::AcidSplash, QR_GPU_PARTICLE_RENDER_LIQUID,
        44.0f, 0.0f, 28u, 55.0f, 165.0f, 1.8f, 3.1f, 0.85f, 0.018f, 0.55f, 1.15f,
        1.25f, 0.55f, 0.05f, 0.80f,
        { 0.229f, 0.314f, 0.0068f, 0.56f }, { 0.195f, 0.267f, 0.0058f, 0.52f },
        0.0f, 0.0f, true, true, false, false, false,
        { true, false, false, false, true, 0.85f, 1.5f, 0.0f, 0.0f, 0.28f, 0.15f },
        { { 0.0f, 0.0f, 0.0f }, 5.0f, false, false, true, false, false },
        { true, QR_SURFACE_STAIN_ACID, 5.5f, 0.40f, 0.75f, 0.0f, { 0.009f, 0.0375f, 0.0025f } },
    },
    {
        EditorParticlePreset::LavaSplash, QR_GPU_PARTICLE_RENDER_LIQUID,
        42.0f, 0.0f, 26u, 65.0f, 195.0f, 1.5f, 2.7f, 0.60f, 0.015f, 1.2f, 2.6f,
        1.15f, 0.35f, 0.20f, 0.75f,
        { 0.85f, 0.08f, 0.006f, 1.0f }, { 0.18f, 0.012f, 0.002f, 0.85f },
        6.0f, 0.0f, true, true, true, true, false,
        { true, false, false, false, true, 0.65f, 1.6f, 0.0f, 1.5f, 0.25f, 0.10f },
        { { 0.0f, 0.0f, 0.0f }, 5.0f, false, false, false, false, false },
        { true, QR_SURFACE_STAIN_LAVA, 5.5f, 0.42f, 0.0f, 1.0f, { 0.065f, 0.058f, 0.052f } },
    },
    {
        EditorParticlePreset::WeatherRain, QR_GPU_PARTICLE_RENDER_LIQUID,
        4.0f, 220.0f, 48u, 460.0f, 540.0f, 1.8f, 1.8f, 1.00f, 0.032f, 1.5f, 1.8f,
        0.65f, 0.10f, 0.0f, 0.50f,
        { 0.45f, 0.57f, 0.68f, 0.26f }, { 0.45f, 0.57f, 0.68f, 0.24f },
        0.0f, 0.0f, true, false, true, false, false,
        { true, false, false, false, false, 0.85f, 1.0f, 0.0f, 0.0f, 0.35f, 0.0f },
        { { 128.0f, 128.0f, 8.0f }, 0.0f, true, false, false, true, false },
        { true, QR_SURFACE_STAIN_WATER, 8.0f, 0.0f, 0.45f, 0.0f, { 0.0f, 0.0f, 0.0f } },
    },
    {
        EditorParticlePreset::WaterDrip, QR_GPU_PARTICLE_RENDER_LIQUID,
        1.5f, 2.5f, 1u, 20.0f, 35.0f, 2.4f, 2.4f, 1.00f, 0.018f, 2.5f, 3.0f,
        1.00f, 0.05f, 0.0f, 0.50f,
        { 0.45f, 0.57f, 0.68f, 0.28f }, { 0.45f, 0.57f, 0.68f, 0.26f },
        0.0f, 0.0f, true, false, false, false, false,
        { true, false, false, false, false, 0.85f, 1.0f, 0.0f, 0.0f, 0.35f, 0.0f },
        { { 0.0f, 0.0f, 0.0f }, 1.0f, true, false, false, true, false },
        { true, QR_SURFACE_STAIN_WATER, 6.0f, 0.0f, 0.78f, 0.0f, { 0.0f, 0.0f, 0.0f } },
    },
    {
        EditorParticlePreset::VolumetricSmoke, QR_GPU_PARTICLE_RENDER_BILLBOARD,
        55.0f, 18.0f, 16u, 8.0f, 24.0f, 18.0f, 32.0f, 1.85f, 0.0f, 3.5f, 6.0f,
        -0.06f, 0.85f, 0.10f, 0.50f,
        { 0.52f, 0.53f, 0.55f, 0.28f }, { 0.42f, 0.43f, 0.45f, 0.0f },
        0.0f, 0.4f, true, false, true, false, false,
        { true, false, false, false, false, 0.15f, 2.5f, 2.0f, 0.0f, 0.25f, 0.60f },
        { { 48.0f, 48.0f, 24.0f }, 4.0f, false, false, false, false, true },
        { false, QR_SURFACE_STAIN_NONE, 0.0f, 0.0f, 0.0f, 0.0f, { 0.0f, 0.0f, 0.0f } },
    },
    {
        EditorParticlePreset::UnderwaterBubbles, QR_GPU_PARTICLE_RENDER_BUBBLE,
        28.0f, 10.0f, 14u, 10.0f, 28.0f, 0.7f, 1.5f, 1.15f, 0.0f, 1.5f, 3.2f,
        -0.16f, 1.6f, 0.0f, 0.2f,
        { 0.85f, 0.94f, 1.0f, 0.85f }, { 0.85f, 0.94f, 1.0f, 0.50f },
        0.0f, 0.0f, true, false, true, false, false,
        { true, false, true, false, true, 0.85f, 1.2f, 0.0f, 0.0f, 0.50f, 0.90f },
        { { 0.0f, 0.0f, 0.0f }, 3.5f, false, false, false, false, false },
        { false, QR_SURFACE_STAIN_NONE, 0.0f, 0.0f, 0.0f, 0.0f, { 0.0f, 0.0f, 0.0f } },
    },
};

void AppendEmitterMediumYaml(std::string &out, const EditorParticleEmitterDef &e)
{
    out += std::string("      affected_by_media: ") + (e.affectedByMedia ? "1" : "0") + "\n";
    out += std::string("      extinguish_in_liquid: ") + (e.extinguishInLiquid ? "1" : "0") + "\n";
    out += std::string("      pop_on_liquid_exit: ") + (e.popOnLiquidExit ? "1" : "0") + "\n";
    out += std::string("      float_on_surface: ") + (e.floatOnSurface ? "1" : "0") + "\n";
    out += std::string("      no_floor_rest_in_liquid: ") + (e.noFloorRestInLiquid ? "1" : "0") + "\n";
    out += "      buoyancy: " + FormatFloatCompact(e.buoyancy) + "\n";
    out += "      medium_drag_scale: " + FormatFloatCompact(e.mediumDragScale) + "\n";
    out += "      quench_rate: " + FormatFloatCompact(e.quenchRate) + "\n";
    out += "      hazard_decay_rate: " + FormatFloatCompact(e.hazardDecayRate) + "\n";
    out += "      entry_speed_retention: " + FormatFloatCompact(e.entrySpeedRetention) + "\n";
    out += "      medium_turbulence_scale: " + FormatFloatCompact(e.mediumTurbulenceScale) + "\n";
}

void AppendEmitterFlagsYaml(std::string &out, const EditorParticleEmitterDef &e)
{
    out += std::string("      collide_world: ") + (e.collideWorld ? "1" : "0") + "\n";
    out += std::string("      rest_on_floor: ") + (e.restOnFloor ? "1" : "0") + "\n";
    out += std::string("      affected_by_vector_fields: ") + (e.affectedByVectorFields ? "1" : "0") + "\n";
    out += std::string("      self_lit: ") + (e.selfLit ? "1" : "0") + "\n";
    out += std::string("      additive_blend: ") + (e.additiveBlend ? "1" : "0") + "\n";
    static constexpr struct
    {
        bool EditorParticleEmitterDef::*member;
        const char *line;
    } kOptFlags[] = {
        { &EditorParticleEmitterDef::killOnCollision, "      kill_on_collision: 1\n" },
        { &EditorParticleEmitterDef::killOnLiquidEntry, "      kill_on_liquid_entry: 1\n" },
        { &EditorParticleEmitterDef::shatterOnCollision, "      shatter_on_collision: 1\n" },
        { &EditorParticleEmitterDef::softDepthFade, "      soft_depth_fade: 1\n" },
    };
    for (const auto &entry : kOptFlags)
    {
        if (e.*(entry.member))
        {
            out += entry.line;
        }
    }
}

void AppendEmitterEventBindingYaml(std::string &out, const EditorParticleEmitterDef &e)
{
    if (!e.presetRef.empty())
    {
        out += "      preset_ref: \"" + e.presetRef + "\"\n";
    }
    if (!e.eventName.empty())
    {
        out += "      event: \"" + e.eventName + "\"\n";
    }
    if (!e.targetEntity.empty())
    {
        out += "      target_entity: \"" + e.targetEntity + "\"\n";
    }
    if (!e.targetClass.empty())
    {
        out += "      target_class: \"" + e.targetClass + "\"\n";
    }
    if (e.triggerMode != 0)
    {
        out += "      trigger: on_event\n";
    }
    if (e.replaceGlobal)
    {
        out += "      replace_global: 1\n";
    }
}

void AppendEmitterYaml(std::string &out, const EditorParticleEmitterDef &e)
{
    out += "    - name: " + (e.name.empty() ? std::string("emitter") : e.name) + "\n";
    out += std::string("      enabled: ") + (e.enabled ? "1" : "0") + "\n";
    out += std::string("      preset: ") + EditorParticlePresetLabel(e.preset) + "\n";
    out += "      origin: " + FormatVec(e.origin, 3) + "\n";
    out += "      direction: " + FormatVec(e.direction, 3) + "\n";
    out += "      cone_half_angle: " + FormatFloatCompact(e.coneHalfAngleDeg) + "\n";
    out += "      spawn_rate: " + FormatFloatCompact(e.spawnRate) + "\n";
    out += "      burst_count: " + std::to_string(e.burstCount) + "\n";
    out += "      origin_jitter: " + FormatFloatCompact(e.originJitterUnits) + "\n";
    if (e.spawnBoxHalfExtents[0] > 0.0f || e.spawnBoxHalfExtents[1] > 0.0f ||
        e.spawnBoxHalfExtents[2] > 0.0f)
    {
        out += "      spawn_box_half_extents: " + FormatVec(e.spawnBoxHalfExtents, 3) + "\n";
    }
    out += "      speed_min: " + FormatFloatCompact(e.speedMinUnits) + "\n";
    out += "      speed_max: " + FormatFloatCompact(e.speedMaxUnits) + "\n";
    out += "      size_min: " + FormatFloatCompact(e.sizeStartMinUnits) + "\n";
    out += "      size_max: " + FormatFloatCompact(e.sizeStartMaxUnits) + "\n";
    out += "      size_end_scale: " + FormatFloatCompact(e.sizeEndScale) + "\n";
    out += "      velocity_stretch: " + FormatFloatCompact(e.velocityStretch) + "\n";
    out += "      lifetime_min: " + FormatFloatCompact(e.lifetimeMin) + "\n";
    out += "      lifetime_max: " + FormatFloatCompact(e.lifetimeMax) + "\n";
    out += "      gravity_scale: " + FormatFloatCompact(e.gravityScale) + "\n";
    out += "      drag: " + FormatFloatCompact(e.drag) + "\n";
    out += "      restitution: " + FormatFloatCompact(e.restitution) + "\n";
    out += "      friction: " + FormatFloatCompact(e.friction) + "\n";
    out += "      color_start: " + FormatVec(e.colorStart, 4) + "\n";
    out += "      color_end: " + FormatVec(e.colorEnd, 4) + "\n";
    out += "      emission: " + FormatFloatCompact(e.emission) + "\n";
    out += "      spin_speed: " + FormatFloatCompact(e.spinSpeed) + "\n";
    out += std::string("      render_mode: ") + EditorParticleRenderModeLabel(e.renderMode) + "\n";
    AppendEmitterFlagsYaml(out, e);
    AppendEmitterMediumYaml(out, e);
    if (!e.textureName.empty())
    {
        out += "      texture: \"" + e.textureName + "\"\n";
    }
    if (e.lightStyleMode != QR_PARTICLE_LIGHT_STYLE_NONE)
    {
        out += std::string("      light_style_mode: ") +
               EditorParticleLightStyleModeLabel(e.lightStyleMode) + "\n";
        out += std::string("      light_style_auto: ") + (e.lightStyleAuto ? "1" : "0") + "\n";
        out += "      light_style: " + std::to_string(e.lightStyleIndex) + "\n";
        out += "      light_style_threshold: " + FormatFloatCompact(e.lightStyleThreshold) + "\n";
        out += "      light_style_cooldown: " + FormatFloatCompact(e.lightStyleCooldown) + "\n";
    }
    if (e.leaveStain)
    {
        out += "      leave_stain: 1\n";
        out += std::string("      stain_kind: ") + EditorSurfaceStainKindLabel(e.stainKind) + "\n";
        out += "      stain_radius: " + FormatFloatCompact(e.stainRadiusUnits) + "\n";
        out += "      stain_opacity: " + FormatFloatCompact(e.stainOpacity) + "\n";
        out += "      stain_wetness: " + FormatFloatCompact(e.stainWetness) + "\n";
        out += "      stain_heat: " + FormatFloatCompact(e.stainHeat) + "\n";
        out += "      stain_color: " + FormatVec(e.stainColor, 3) + "\n";
    }
    AppendEmitterEventBindingYaml(out, e);
}

void AppendVectorFieldYaml(std::string &out, const EditorVectorFieldDef &f)
{
    out += "    - name: " + (f.name.empty() ? std::string("field") : f.name) + "\n";
    out += std::string("      enabled: ") + (f.enabled ? "1" : "0") + "\n";
    out += std::string("      kind: ") + EditorVectorFieldKindLabel(f.kind) + "\n";
    if (!f.fgaPath.empty())
    {
        out += "      fga_path: \"" + f.fgaPath + "\"\n";
    }
    out += "      center: " + FormatVec(f.center, 3) + "\n";
    out += "      half_extents: " + FormatVec(f.halfExtents, 3) + "\n";
    out += "      angles: " + FormatVec(f.anglesDeg, 3) + "\n";
    out += "      axis: " + FormatVec(f.axis, 3) + "\n";
    out += "      intensity: " + FormatFloatCompact(f.intensityUnits) + "\n";
    out += "      max_speed: " + FormatFloatCompact(f.maxSpeedUnits) + "\n";
    out += "      tightness: " + FormatFloatCompact(f.tightness) + "\n";
    out += "      edge_falloff: " + FormatFloatCompact(f.edgeFalloff) + "\n";
    out += "      curl_frequency: " + FormatFloatCompact(f.curlFrequencyPerUnit) + "\n";
    out += "      curl_scroll_speed: " + FormatFloatCompact(f.curlScrollUnitsPerSec) + "\n";
}

bool IsTargetParticleBlockHeader(std::string_view line)
{
    const std::string_view clean = StripLineEnd(line);
    if (!IsMeaningfulYamlLine(clean) || LeadingSpaces(clean) > 2)
    {
        return false;
    }
    std::string_view k, v;
    return SplitKeyVal(TrimSv(clean), k, v) && (k == "particle_emitters" || k == "vector_fields");
}

void ApplyParticleItemLine(std::string_view trimmed, int active,
                           std::vector<EditorParticleEmitterDef> &outEmitters,
                           std::vector<EditorVectorFieldDef> &outFields)
{
    const bool startsItem =
        trimmed == "-" || (trimmed.size() >= 2 && trimmed[0] == '-' &&
                           std::isspace(static_cast<unsigned char>(trimmed[1])));
    std::string_view k, v;
    const std::string_view kv = startsItem ? TrimSv(trimmed.substr(2)) : trimmed;
    const bool hasKv = SplitKeyVal(kv, k, v);

    if (active == 1)
    {
        if (startsItem)
        {
            outEmitters.emplace_back();
        }
        if (hasKv && !outEmitters.empty())
        {
            ApplyEmitterField(k, v, outEmitters.back());
        }
        return;
    }

    if (startsItem)
    {
        outFields.emplace_back();
    }
    if (hasKv && !outFields.empty())
    {
        ApplyVectorFieldKey(k, v, outFields.back());
    }
}

std::string RewriteLevelParticleLines(const std::vector<std::string_view> &lines,
                                      size_t head, size_t end,
                                      const std::string &rendered, bool &outHadBlocks)
{
    std::string merged;
    bool skipping = false;
    outHadBlocks = false;
    for (size_t i = 0; i < lines.size(); i++)
    {
        if (i == end && !rendered.empty())
        {
            merged += rendered;
        }
        if (i >= head && i < end)
        {
            const std::string_view clean = StripLineEnd(lines[i]);
            if (IsMeaningfulYamlLine(clean) && LeadingSpaces(clean) <= 2)
            {
                skipping = IsTargetParticleBlockHeader(lines[i]);
                outHadBlocks = outHadBlocks || skipping;
            }
            if (skipping)
            {
                continue;
            }
        }
        merged.append(lines[i]);
    }
    return merged;
}

void AppendExplosionPresetBursts(const EditorParticleEmitterDef &base, float clampedScale,
                                 std::vector<QrParticleBurstInfo> &outBursts)
{
    EditorParticleEmitterDef sparks = base;
    sparks.burstCount = std::max(8u, uint32_t(std::round(96.0f * clampedScale)));
    sparks.emission = 32.0f;
    outBursts.push_back(BuildEditorBurstQuakeUnits(sparks));

    EditorParticleEmitterDef flash = base;
    flash.renderMode = QR_GPU_PARTICLE_RENDER_BILLBOARD;
    flash.coneHalfAngleDeg = 85.0f;
    flash.burstCount = std::max(4u, uint32_t(std::round(18.0f * clampedScale)));
    flash.originJitterUnits = 5.0f;
    flash.speedMinUnits = 20.0f;
    flash.speedMaxUnits = 95.0f;
    flash.sizeStartMinUnits = 8.5f;
    flash.sizeStartMaxUnits = 16.5f;
    flash.sizeEndScale = 1.75f;
    flash.velocityStretch = 0.0f;
    flash.lifetimeMin = 0.18f;
    flash.lifetimeMax = 0.42f;
    flash.gravityScale = -0.15f;
    flash.drag = 3.2f;
    flash.collideWorld = false;
    flash.restOnFloor = false;
    flash.affectedByVectorFields = false;
    flash.selfLit = true;
    flash.additiveBlend = true;
    flash.colorStart[0] = 1.0f; flash.colorStart[1] = 0.72f; flash.colorStart[2] = 0.26f; flash.colorStart[3] = 0.95f;
    flash.colorEnd[0] = 1.0f;   flash.colorEnd[1] = 0.16f;   flash.colorEnd[2] = 0.02f;   flash.colorEnd[3] = 0.0f;
    flash.emission = 48.0f;
    outBursts.push_back(BuildEditorBurstQuakeUnits(flash));

    EditorParticleEmitterDef cinders = base;
    cinders.renderMode = QR_GPU_PARTICLE_RENDER_SPARK;
    cinders.coneHalfAngleDeg = 68.0f;
    cinders.burstCount = std::max(4u, uint32_t(std::round(28.0f * clampedScale)));
    cinders.speedMinUnits = 55.0f;
    cinders.speedMaxUnits = 155.0f;
    cinders.sizeStartMinUnits = 1.8f;
    cinders.sizeStartMaxUnits = 3.4f;
    cinders.sizeEndScale = 0.35f;
    cinders.velocityStretch = 0.015f;
    cinders.lifetimeMin = 1.4f;
    cinders.lifetimeMax = 2.8f;
    cinders.gravityScale = 0.85f;
    cinders.drag = 0.55f;
    cinders.restitution = 0.35f;
    cinders.friction = 0.55f;
    cinders.collideWorld = true;
    cinders.restOnFloor = true;
    cinders.selfLit = true;
    cinders.additiveBlend = true;
    cinders.colorStart[0] = 1.0f;  cinders.colorStart[1] = 0.58f; cinders.colorStart[2] = 0.16f; cinders.colorStart[3] = 1.0f;
    cinders.colorEnd[0] = 0.95f;   cinders.colorEnd[1] = 0.10f;   cinders.colorEnd[2] = 0.01f;   cinders.colorEnd[3] = 0.0f;
    cinders.emission = 22.0f;
    outBursts.push_back(BuildEditorBurstQuakeUnits(cinders));
}

void AppendLightningPresetBursts(const EditorParticleEmitterDef &base, float clampedScale,
                                 std::vector<QrParticleBurstInfo> &outBursts)
{
    EditorParticleEmitterDef debris = base;
    debris.burstCount = std::max(4u, uint32_t(std::round(20.0f * clampedScale)));
    outBursts.push_back(BuildEditorBurstQuakeUnits(debris));

    EditorParticleEmitterDef arcs = base;
    ApplyEditorParticlePreset(EditorParticlePreset::MetalStrikeSparks, arcs);
    arcs.coneHalfAngleDeg = 55.0f;
    arcs.burstCount = std::max(6u, uint32_t(std::round(28.0f * clampedScale)));
    arcs.colorStart[0] = 0.72f; arcs.colorStart[1] = 0.94f; arcs.colorStart[2] = 1.0f;
    arcs.colorEnd[0] = 0.25f;   arcs.colorEnd[1] = 0.55f;   arcs.colorEnd[2] = 1.0f;
    arcs.emission = 28.0f;
    outBursts.push_back(BuildEditorBurstQuakeUnits(arcs));

    EditorParticleEmitterDef dust = base;
    ApplyEditorParticlePreset(EditorParticlePreset::WindDust, dust);
    dust.coneHalfAngleDeg = 60.0f;
    dust.burstCount = std::max(4u, uint32_t(std::round(14.0f * clampedScale)));
    dust.sizeStartMinUnits = 7.0f;
    dust.sizeStartMaxUnits = 13.0f;
    dust.sizeEndScale = 2.4f;
    dust.lifetimeMin = 0.8f;
    dust.lifetimeMax = 1.6f;
    dust.drag = 2.5f;
    dust.gravityScale = 0.12f;
    outBursts.push_back(BuildEditorBurstQuakeUnits(dust));
}

void AppendShortCircuitPresetBursts(const EditorParticleEmitterDef &base, float clampedScale,
                                    std::vector<QrParticleBurstInfo> &outBursts)
{
    EditorParticleEmitterDef sparks = base;
    sparks.burstCount = std::max(6u, uint32_t(std::round(32.0f * clampedScale)));
    outBursts.push_back(BuildEditorBurstQuakeUnits(sparks));

    EditorParticleEmitterDef arcFlash = base;
    arcFlash.renderMode = QR_GPU_PARTICLE_RENDER_BILLBOARD;
    arcFlash.coneHalfAngleDeg = 75.0f;
    arcFlash.burstCount = std::max(2u, uint32_t(std::round(6.0f * clampedScale)));
    arcFlash.originJitterUnits = 3.5f;
    arcFlash.speedMinUnits = 15.0f;
    arcFlash.speedMaxUnits = 65.0f;
    arcFlash.sizeStartMinUnits = 6.0f;
    arcFlash.sizeStartMaxUnits = 12.0f;
    arcFlash.sizeEndScale = 0.45f;
    arcFlash.velocityStretch = 0.0f;
    arcFlash.lifetimeMin = 0.08f;
    arcFlash.lifetimeMax = 0.18f;
    arcFlash.gravityScale = 0.0f;
    arcFlash.drag = 4.5f;
    arcFlash.collideWorld = false;
    arcFlash.restOnFloor = false;
    arcFlash.affectedByVectorFields = false;
    arcFlash.selfLit = true;
    arcFlash.additiveBlend = true;
    arcFlash.colorStart[0] = 0.80f; arcFlash.colorStart[1] = 0.96f; arcFlash.colorStart[2] = 1.0f; arcFlash.colorStart[3] = 0.95f;
    arcFlash.colorEnd[0] = 0.25f;   arcFlash.colorEnd[1] = 0.55f;   arcFlash.colorEnd[2] = 1.0f;   arcFlash.colorEnd[3] = 0.0f;
    arcFlash.emission = 56.0f;
    outBursts.push_back(BuildEditorBurstQuakeUnits(arcFlash));
}

} // namespace

const char *EditorParticlePresetLabel(EditorParticlePreset preset)
{
    static constexpr const char *kLabels[] = {
        "Custom",
        "ExplosionSparks",
        "MetalStrikeSparks",
        "LightningConcreteHit",
        "FireEmbers",
        "WindDust",
        "QuakeRetroShotgun",
        "QuakeRetroBlood",
        "ElectricShortCircuit",
        "WaterSplash",
        "AcidSplash",
        "LavaSplash",
        "WeatherRain",
        "WaterDrip",
        "VolumetricSmoke",
        "UnderwaterBubbles",
    };
    const uint32_t idx = uint32_t(preset);
    return idx < std::size(kLabels) ? kLabels[idx] : "Custom";
}

const char *EditorSurfaceStainKindLabel(QrSurfaceStainKind kind)
{
    static constexpr const char *kLabels[] = {
        "none", "blood", "acid", "water", "lava", "scorch", "custom"
    };
    const uint32_t idx = uint32_t(kind);
    return idx < std::size(kLabels) ? kLabels[idx] : "none";
}

const char *EditorParticleRenderModeLabel(QrGpuParticleRenderMode mode)
{
    static constexpr const char *kLabels[] = {
        "spark", "billboard", "retro_square", "debris_3d", "liquid", "nail_3d", "glow_orb", "bubble"
    };
    const uint32_t idx = uint32_t(mode);
    return idx < std::size(kLabels) ? kLabels[idx] : "spark";
}

const char *EditorParticleLightStyleModeLabel(QrParticleLightStyleMode mode)
{
    static constexpr const char *kLabels[] = {
        "none", "modulate", "flicker_burst", "on_low", "on_high"
    };
    const uint32_t idx = uint32_t(mode);
    return idx < std::size(kLabels) ? kLabels[idx] : "none";
}

const char *EditorVectorFieldKindLabel(QrVectorFieldKind kind)
{
    static constexpr const char *kLabels[] = { "lut_3d", "curl_noise", "vortex", "point_force", "directional" };
    const uint32_t idx = uint32_t(kind);
    return idx < std::size(kLabels) ? kLabels[idx] : "curl_noise";
}

uint32_t ResolveEditorEmitterLightStyle(const EditorParticleEmitterDef &def,
                                        const EditorScene &scene,
                                        const std::vector<EditorLight> &customLights,
                                        float maxSearchUnits,
                                        float *outDistanceUnits)
{
    if (outDistanceUnits != nullptr)
    {
        *outDistanceUnits = -1.0f;
    }
    if (def.lightStyleMode == QR_PARTICLE_LIGHT_STYLE_NONE)
    {
        return QR_PARTICLE_NO_LIGHT_STYLE;
    }
    if (!def.lightStyleAuto)
    {
        if (def.lightStyleIndex < 0 || def.lightStyleIndex >= int32_t(QR_LIGHT_STYLE_COUNT))
        {
            return QR_PARTICLE_NO_LIGHT_STYLE;
        }
        return static_cast<uint32_t>(def.lightStyleIndex);
    }

    const float clampedSearch = std::max(1.0f, maxSearchUnits);
    const float maxDistSq = clampedSearch * clampedSearch;
    float bestDistSq = std::numeric_limits<float>::infinity();
    int32_t bestStyle = -1;
    ScanNearestAnimatedLights(def.origin, customLights, maxDistSq, bestDistSq, bestStyle);
    ScanNearestAnimatedLights(def.origin, scene.lights, maxDistSq, bestDistSq, bestStyle);
    ScanNearestAnimatedLights(def.origin, scene.bspLights, maxDistSq, bestDistSq, bestStyle);

    if (bestStyle <= 0)
    {
        return QR_PARTICLE_NO_LIGHT_STYLE;
    }
    if (outDistanceUnits != nullptr)
    {
        *outDistanceUnits = std::sqrt(bestDistSq);
    }
    return static_cast<uint32_t>(bestStyle);
}

void ApplyEditorParticlePreset(EditorParticlePreset preset, EditorParticleEmitterDef &ioDef)
{
    ioDef.preset = preset;
    for (const PresetTemplate &t : kPresetTemplates)
    {
        if (t.preset != preset)
        {
            continue;
        }
        ioDef.renderMode = t.renderMode;
        ioDef.coneHalfAngleDeg = t.coneDeg;
        ioDef.spawnRate = t.spawnRate;
        ioDef.burstCount = t.burstCount;
        ioDef.speedMinUnits = t.speedMin;
        ioDef.speedMaxUnits = t.speedMax;
        ioDef.sizeStartMinUnits = t.sizeMin;
        ioDef.sizeStartMaxUnits = t.sizeMax;
        ioDef.sizeEndScale = t.sizeEndScale;
        ioDef.velocityStretch = t.velocityStretch;
        ioDef.lifetimeMin = t.lifeMin;
        ioDef.lifetimeMax = t.lifeMax;
        ioDef.gravityScale = t.gravityScale;
        ioDef.drag = t.drag;
        ioDef.restitution = t.restitution;
        ioDef.friction = t.friction;
        std::copy_n(t.colorStart, 4, ioDef.colorStart);
        std::copy_n(t.colorEnd, 4, ioDef.colorEnd);
        ioDef.emission = t.emission;
        ioDef.spinSpeed = t.spinSpeed;
        ioDef.collideWorld = t.collideWorld;
        ioDef.restOnFloor = t.restOnFloor;
        ioDef.affectedByVectorFields = t.affectedByFields;
        ioDef.selfLit = t.selfLit;
        ioDef.additiveBlend = t.additiveBlend;
        ioDef.affectedByMedia = t.medium.affectedByMedia;
        ioDef.extinguishInLiquid = t.medium.extinguishInLiquid;
        ioDef.popOnLiquidExit = t.medium.popOnLiquidExit;
        ioDef.floatOnSurface = t.medium.floatOnSurface;
        ioDef.noFloorRestInLiquid = t.medium.noFloorRestInLiquid;
        ioDef.buoyancy = t.medium.buoyancy;
        ioDef.mediumDragScale = t.medium.dragScale;
        ioDef.quenchRate = t.medium.quenchRate;
        ioDef.hazardDecayRate = t.medium.hazardDecayRate;
        ioDef.entrySpeedRetention = t.medium.entrySpeedRetention;
        ioDef.mediumTurbulenceScale = t.medium.turbulenceScale;
        std::copy_n(t.extra.spawnBox, 3, ioDef.spawnBoxHalfExtents);
        ioDef.originJitterUnits = t.extra.originJitter;
        if (t.extra.downDirection)
        {
            ioDef.direction[0] = 0.0f;
            ioDef.direction[1] = 0.0f;
            ioDef.direction[2] = -1.0f;
        }
        ioDef.killOnCollision = t.extra.killOnCollision;
        ioDef.killOnLiquidEntry = t.extra.killOnLiquidEntry;
        ioDef.shatterOnCollision = t.extra.shatterOnCollision;
        ioDef.softDepthFade = t.extra.softDepthFade;
        ioDef.leaveStain = t.stain.leaveStain;
        ioDef.stainKind = t.stain.kind;
        ioDef.stainRadiusUnits = t.stain.radiusUnits;
        ioDef.stainOpacity = t.stain.opacity;
        ioDef.stainWetness = t.stain.wetness;
        ioDef.stainHeat = t.stain.heat;
        std::copy_n(t.stain.color, 3, ioDef.stainColor);
        if (preset == EditorParticlePreset::ElectricShortCircuit)
        {
            ioDef.lightStyleMode = QR_PARTICLE_LIGHT_STYLE_FLICKER_BURST;
            ioDef.lightStyleAuto = true;
            ioDef.lightStyleIndex = 10;
            ioDef.lightStyleThreshold = 0.18f;
            ioDef.lightStyleCooldown = 0.08f;
        }
        else
        {
            ioDef.lightStyleMode = QR_PARTICLE_LIGHT_STYLE_NONE;
            ioDef.lightStyleAuto = false;
        }
        return;
    }
}

namespace
{

uint32_t PackEditorParticleFlags(const EditorParticleEmitterDef &def)
{
    static constexpr struct
    {
        bool EditorParticleEmitterDef::*member;
        uint32_t bit;
    } kFlagBits[] = {
        { &EditorParticleEmitterDef::collideWorld, QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT },
        { &EditorParticleEmitterDef::restOnFloor, QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT },
        { &EditorParticleEmitterDef::affectedByVectorFields,
          QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT },
        { &EditorParticleEmitterDef::selfLit, QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT },
        { &EditorParticleEmitterDef::additiveBlend, QR_GPU_PARTICLE_FLAG_ADDITIVE_BLEND_BIT },
        { &EditorParticleEmitterDef::affectedByMedia, QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT },
        { &EditorParticleEmitterDef::extinguishInLiquid,
          QR_GPU_PARTICLE_FLAG_EXTINGUISH_IN_LIQUID_BIT },
        { &EditorParticleEmitterDef::popOnLiquidExit, QR_GPU_PARTICLE_FLAG_POP_ON_LIQUID_EXIT_BIT },
        { &EditorParticleEmitterDef::floatOnSurface, QR_GPU_PARTICLE_FLAG_FLOAT_ON_SURFACE_BIT },
        { &EditorParticleEmitterDef::noFloorRestInLiquid,
          QR_GPU_PARTICLE_FLAG_NO_FLOOR_REST_IN_LIQUID_BIT },
        { &EditorParticleEmitterDef::killOnCollision, QR_GPU_PARTICLE_FLAG_KILL_ON_COLLISION_BIT },
        { &EditorParticleEmitterDef::killOnLiquidEntry, QR_GPU_PARTICLE_FLAG_KILL_ON_LIQUID_ENTRY_BIT },
        { &EditorParticleEmitterDef::shatterOnCollision,
          QR_GPU_PARTICLE_FLAG_SHATTER_ON_COLLISION_BIT },
        { &EditorParticleEmitterDef::softDepthFade, QR_GPU_PARTICLE_FLAG_SOFT_DEPTH_FADE_BIT },
        { &EditorParticleEmitterDef::leaveStain, QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT },
    };
    uint32_t flags = 0u;
    for (const auto &entry : kFlagBits)
    {
        if (def.*(entry.member))
        {
            flags |= entry.bit;
        }
    }
    return flags;
}

} // namespace

QrParticleBurstInfo BuildEditorBurstQuakeUnits(const EditorParticleEmitterDef &def, QrMaterial material)
{
    static constexpr float kUp[3] = { 0.0f, 0.0f, 1.0f };
    float dir[3] = {};
    NormalizeSafe3(def.direction, dir, kUp);

    QrParticleBurstInfo out = {};
    std::memcpy(out.origin.data, def.origin, sizeof(out.origin.data));
    std::memcpy(out.direction.data, dir, sizeof(out.direction.data));
    out.coneHalfAngleRadians = std::clamp(def.coneHalfAngleDeg, 0.0f, 180.0f) * kDegToRad;
    out.count = def.burstCount;
    out.originJitterRadius = std::max(0.0f, def.originJitterUnits);
    out.spawnBoxHalfExtents.data[0] = std::max(0.0f, def.spawnBoxHalfExtents[0]);
    out.spawnBoxHalfExtents.data[1] = std::max(0.0f, def.spawnBoxHalfExtents[1]);
    out.spawnBoxHalfExtents.data[2] = std::max(0.0f, def.spawnBoxHalfExtents[2]);
    out.speedMin = std::max(0.0f, def.speedMinUnits);
    out.speedMax = std::max(out.speedMin, def.speedMaxUnits);
    out.sizeStartMin = std::max(0.25f, def.sizeStartMinUnits);
    out.sizeStartMax = std::max(out.sizeStartMin, def.sizeStartMaxUnits);
    out.sizeEndScale = std::max(0.0f, def.sizeEndScale);
    out.velocityStretch = std::max(0.0f, def.velocityStretch);
    out.lifetimeMin = std::max(0.05f, def.lifetimeMin);
    out.lifetimeMax = std::max(out.lifetimeMin, def.lifetimeMax);
    out.gravityScale = def.gravityScale;
    out.drag = std::max(0.0f, def.drag);
    out.restitution = std::clamp(def.restitution, 0.0f, 1.0f);
    out.friction = std::clamp(def.friction, 0.0f, 1.0f);
    std::memcpy(out.colorStart.data, def.colorStart, sizeof(out.colorStart.data));
    std::memcpy(out.colorEnd.data, def.colorEnd, sizeof(out.colorEnd.data));
    out.emission = std::max(0.0f, def.emission);
    out.spinSpeed = def.spinSpeed;
    out.material = material;
    out.cluster = def.cluster;
    out.renderMode = def.renderMode;
    out.flags = PackEditorParticleFlags(def);
    out.mediumResponse.buoyancy = def.buoyancy;
    out.mediumResponse.dragScale = def.mediumDragScale > 0.0f ? def.mediumDragScale : -1.0f;
    out.mediumResponse.quenchRate = std::max(0.0f, def.quenchRate);
    out.mediumResponse.hazardDecayRate = std::max(0.0f, def.hazardDecayRate);
    out.mediumResponse.entrySpeedRetention = def.entrySpeedRetention;
    out.mediumResponse.turbulenceScale = std::max(0.0f, def.mediumTurbulenceScale);
    if (def.leaveStain)
    {
        out.stain.kind = def.stainKind;
        out.stain.radius = std::max(0.0f, def.stainRadiusUnits);
        out.stain.opacity = std::clamp(def.stainOpacity, 0.0f, 1.0f);
        out.stain.wetness = std::clamp(def.stainWetness, 0.0f, 1.0f);
        out.stain.heat = std::clamp(def.stainHeat, 0.0f, 1.0f);
        out.stain.color.data[0] = std::clamp(def.stainColor[0], 0.0f, 1.0f);
        out.stain.color.data[1] = std::clamp(def.stainColor[1], 0.0f, 1.0f);
        out.stain.color.data[2] = std::clamp(def.stainColor[2], 0.0f, 1.0f);
    }
    return out;
}

void BuildEditorLiquidSplashBurstsQuakeUnits(const EditorLiquidSplashParams &params,
                                             std::vector<QrParticleBurstInfo> &outBursts)
{
    outBursts.clear();
    QrLiquidSplashInfo info = {};
    switch (params.liquid)
    {
    case EditorParticleMediumType::Water:
        info.medium = QR_PARTICLE_MEDIUM_WATER;
        break;
    case EditorParticleMediumType::Slime:
        info.medium = QR_PARTICLE_MEDIUM_SLIME;
        break;
    case EditorParticleMediumType::Lava:
        info.medium = QR_PARTICLE_MEDIUM_LAVA;
        break;
    default:
        return;
    }

    for (int i = 0; i < 3; i++)
    {
        info.origin.data[i] = EditorMetersLength(params.origin[i]);
        info.normal.data[i] = params.normal[i];
    }
    info.cluster = params.cluster;
    info.sizeScale = params.sizeScale;
    info.impactEnergy = params.impactEnergy;
    info.emissionScale = params.emissionScale;

    const float *customSrgb = nullptr;
    if (info.medium == QR_PARTICLE_MEDIUM_WATER)
    {
        customSrgb = params.waterColor;
    }
    else if (info.medium == QR_PARTICLE_MEDIUM_SLIME)
    {
        customSrgb = params.acidColor;
    }
    if (customSrgb != nullptr)
    {
        info.useCustomColor = QR_TRUE;
        for (int i = 0; i < 3; i++)
        {
            const float c = std::clamp(std::isfinite(customSrgb[i]) ? customSrgb[i] : 1.0f, 0.01f, 1.0f);
            info.customColor.data[i] = c * c;
        }
    }

    static constexpr QrFloat3D kQuakeUp = { { 0.0f, 0.0f, 1.0f } };
    QrParticleBurstInfo bursts[4] = {};
    const uint32_t count = std::min(qrBuildLiquidSplashBursts(&info, &kQuakeUp, 4u, bursts), 4u);
    outBursts.reserve(count);
    for (uint32_t i = 0; i < count; i++)
    {
        QrParticleBurstInfo &b = bursts[i];
        for (int axis = 0; axis < 3; axis++)
        {
            b.origin.data[axis] *= kEditorUnitsPerMeter;
            b.spawnBoxHalfExtents.data[axis] *= kEditorUnitsPerMeter;
        }
        b.originJitterRadius *= kEditorUnitsPerMeter;
        b.speedMin *= kEditorUnitsPerMeter;
        b.speedMax *= kEditorUnitsPerMeter;
        b.sizeStartMin *= kEditorUnitsPerMeter;
        b.sizeStartMax *= kEditorUnitsPerMeter;
        b.stain.radius *= kEditorUnitsPerMeter;
        outBursts.push_back(b);
    }
}

void BuildEditorPresetBurstsQuakeUnits(EditorParticlePreset preset, const float origin[3],
                                       const float normal[3], uint32_t cluster, float scale,
                                       std::vector<QrParticleBurstInfo> &outBursts,
                                       float emissionScale)
{
    outBursts.clear();
    if (preset == EditorParticlePreset::WaterSplash ||
        preset == EditorParticlePreset::AcidSplash ||
        preset == EditorParticlePreset::LavaSplash)
    {
        EditorLiquidSplashParams sp;
        sp.liquid = preset == EditorParticlePreset::LavaSplash
                        ? EditorParticleMediumType::Lava
                        : (preset == EditorParticlePreset::AcidSplash
                               ? EditorParticleMediumType::Slime
                               : EditorParticleMediumType::Water);
        std::copy_n(origin, 3, sp.origin);
        std::copy_n(normal, 3, sp.normal);
        sp.cluster = cluster;
        sp.sizeScale = scale;
        sp.impactEnergy = 1.0f;
        sp.emissionScale = emissionScale;
        BuildEditorLiquidSplashBurstsQuakeUnits(sp, outBursts);
        return;
    }

    static constexpr float kUp[3] = { 0.0f, 0.0f, 1.0f };
    float dir[3] = {};
    NormalizeSafe3(normal, dir, kUp);

    const float clampedScale = std::clamp(scale, 0.1f, 8.0f);
    EditorParticleEmitterDef base;
    ApplyEditorParticlePreset(preset, base);
    for (int i = 0; i < 3; i++)
    {
        base.origin[i] = origin[i] + dir[i] * 1.5f;
        if (preset != EditorParticlePreset::WeatherRain &&
            preset != EditorParticlePreset::WaterDrip)
        {
            base.direction[i] = dir[i];
        }
    }
    base.cluster = cluster;

    if (preset == EditorParticlePreset::ExplosionSparks)
    {
        AppendExplosionPresetBursts(base, clampedScale, outBursts);
    }
    else if (preset == EditorParticlePreset::LightningConcreteHit)
    {
        AppendLightningPresetBursts(base, clampedScale, outBursts);
    }
    else if (preset == EditorParticlePreset::ElectricShortCircuit)
    {
        AppendShortCircuitPresetBursts(base, clampedScale, outBursts);
    }
    else
    {
        base.burstCount = std::max(1u, uint32_t(std::round(float(base.burstCount) * clampedScale)));
        outBursts.push_back(BuildEditorBurstQuakeUnits(base));
    }

    const float clampedEmis = std::clamp(emissionScale, 0.0f, 20.0f);
    for (QrParticleBurstInfo &b : outBursts)
    {
        b.emission *= clampedEmis;
    }
}

QrVectorFieldVolume BuildEditorVectorFieldVolumeQuakeUnits(const EditorVectorFieldDef &def,
                                                           QrVectorField fieldHandle)
{
    float rot[3][3] = {};
    BuildEulerRotation3x3(def.anglesDeg, rot);

    QrVectorFieldVolume vol = {};
    vol.field = fieldHandle;
    vol.kind = def.kind;
    for (int r = 0; r < 3; r++)
    {
        for (int c = 0; c < 3; c++)
        {
            vol.worldFromLocal.matrix[r][c] = rot[r][c] * std::max(def.halfExtents[c], 1.0f);
        }
        vol.worldFromLocal.matrix[r][3] = def.center[r];
    }
    vol.intensity = def.intensityUnits;
    vol.maxSpeed = std::max(def.maxSpeedUnits, 1.0f);
    vol.tightness = std::clamp(def.tightness, 0.0f, 1.0f);
    vol.edgeFalloff = std::clamp(def.edgeFalloff, 0.0f, 1.0f);
    vol.curlFrequency = std::max(def.curlFrequencyPerUnit, 0.0f);
    vol.curlScrollSpeed = def.curlScrollUnitsPerSec;

    float worldAxis[3] = {};
    ComputeEditorVectorFieldFlowAxis(def, worldAxis);
    std::memcpy(vol.axis.data, worldAxis, sizeof(vol.axis.data));
    return vol;
}

void BuildEditorEulerRotation3x3(const float anglesDeg[3], float outRot[3][3])
{
    BuildEulerRotation3x3(anglesDeg, outRot);
}

void ExtractEditorEulerAnglesDeg3x3(const float rot[3][3], float outAnglesDeg[3])
{
    const float sy = std::clamp(-rot[2][0], -1.0f, 1.0f);
    const float ry = std::asin(sy);
    float rx = 0.0f;
    float rz = 0.0f;
    if (std::abs(rot[2][0]) < 0.9999f)
    {
        rx = std::atan2(rot[2][1], rot[2][2]);
        rz = std::atan2(rot[1][0], rot[0][0]);
    }
    else
    {
        rx = std::atan2(-rot[1][2], rot[1][1]);
        rz = 0.0f;
    }
    const float radToDeg = 180.0f / kPi;
    outAnglesDeg[0] = rx * radToDeg;
    outAnglesDeg[1] = ry * radToDeg;
    outAnglesDeg[2] = rz * radToDeg;
}

void RotateEditorVectorAroundAxis(const float vec[3], const float unitAxis[3],
                                  float angleDegrees, float outVec[3])
{
    static constexpr float kFallback[3] = { 0.0f, 0.0f, 1.0f };
    float axis[3] = {};
    NormalizeSafe3(unitAxis, axis, kFallback);

    const float rad = angleDegrees * kDegToRad;
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    const float dot = axis[0] * vec[0] + axis[1] * vec[1] + axis[2] * vec[2];
    const float cross[3] = {
        axis[1] * vec[2] - axis[2] * vec[1],
        axis[2] * vec[0] - axis[0] * vec[2],
        axis[0] * vec[1] - axis[1] * vec[0],
    };
    const float rotated[3] = {
        vec[0] * c + cross[0] * s + axis[0] * dot * (1.0f - c),
        vec[1] * c + cross[1] * s + axis[1] * dot * (1.0f - c),
        vec[2] * c + cross[2] * s + axis[2] * dot * (1.0f - c),
    };
    NormalizeSafe3(rotated, outVec, kFallback);
}

void RotateEditorEulerAnglesAroundAxis(const float startAnglesDeg[3], const float unitAxis[3],
                                       float angleDegrees, float outAnglesDeg[3])
{
    float startRot[3][3] = {};
    BuildEulerRotation3x3(startAnglesDeg, startRot);

    float rotatedCols[3][3] = {};
    for (int col = 0; col < 3; col++)
    {
        const float srcCol[3] = { startRot[0][col], startRot[1][col], startRot[2][col] };
        float dstCol[3] = {};
        RotateEditorVectorAroundAxis(srcCol, unitAxis, angleDegrees, dstCol);
        rotatedCols[0][col] = dstCol[0];
        rotatedCols[1][col] = dstCol[1];
        rotatedCols[2][col] = dstCol[2];
    }
    ExtractEditorEulerAnglesDeg3x3(rotatedCols, outAnglesDeg);
}

void ComputeEditorVectorFieldBoxCorners(const EditorVectorFieldDef &def, float outCorners[8][3])
{
    const QrVectorFieldVolume vol = BuildEditorVectorFieldVolumeQuakeUnits(def, QR_EMPTY_VECTOR_FIELD);
    for (int i = 0; i < 8; i++)
    {
        const float lx = (i & 1) ? 1.0f : -1.0f;
        const float ly = (i & 2) ? 1.0f : -1.0f;
        const float lz = (i & 4) ? 1.0f : -1.0f;
        for (int r = 0; r < 3; r++)
        {
            outCorners[i][r] =
                vol.worldFromLocal.matrix[r][0] * lx +
                vol.worldFromLocal.matrix[r][1] * ly +
                vol.worldFromLocal.matrix[r][2] * lz +
                vol.worldFromLocal.matrix[r][3];
        }
    }
}

void ComputeEditorVectorFieldFlowAxis(const EditorVectorFieldDef &def, float outWorldAxis[3])
{
    static constexpr float kDefaultAxis[3] = { 0.0f, 0.0f, 1.0f };
    float unitLocal[3] = {};
    NormalizeSafe3(def.axis, unitLocal, kDefaultAxis);
    float rot[3][3] = {};
    BuildEulerRotation3x3(def.anglesDeg, rot);
    for (int r = 0; r < 3; r++)
    {
        outWorldAxis[r] = rot[r][0] * unitLocal[0] + rot[r][1] * unitLocal[1] + rot[r][2] * unitLocal[2];
    }
}

bool ParseEditorFgaMemory(std::string_view text, EditorFgaGrid &outGrid, std::string &error)
{
    outGrid = {};
    const std::vector<float> numbers = TokenizeFgaNumbers(text);
    if (numbers.size() < 9u)
    {
        error = "FGA file header is incomplete or contains non-numeric tokens";
        return false;
    }

    const int64_t w = int64_t(std::llround(numbers[0]));
    const int64_t h = int64_t(std::llround(numbers[1]));
    const int64_t d = int64_t(std::llround(numbers[2]));
    if (w <= 0 || h <= 0 || d <= 0)
    {
        error = "FGA grid dimensions must be strictly positive";
        return false;
    }

    const uint64_t voxels = uint64_t(w) * uint64_t(h) * uint64_t(d);
    if (voxels > kMaxFgaVoxels || numbers.size() < 9u + size_t(voxels) * 3u)
    {
        error = "FGA file vector payload does not match grid dimensions";
        return false;
    }

    outGrid.width = static_cast<uint32_t>(w);
    outGrid.height = static_cast<uint32_t>(h);
    outGrid.depth = static_cast<uint32_t>(d);
    std::copy_n(numbers.data() + 3, 3, outGrid.boundsMin);
    std::copy_n(numbers.data() + 6, 3, outGrid.boundsMax);
    outGrid.vectorsXYZ.assign(numbers.begin() + 9, numbers.begin() + 9 + ptrdiff_t(voxels * 3u));
    return true;
}

bool LoadEditorFgaFile(const std::string &path, const EditorAssetSource *assets,
                       EditorFgaGrid &outGrid, std::string &error)
{
    outGrid = {};
    if (path.empty())
    {
        error = "FGA path is empty";
        return false;
    }

    std::error_code ec;
    const std::filesystem::path fsPath(path);
    if (std::filesystem::is_regular_file(fsPath, ec))
    {
        std::ifstream file(fsPath, std::ios::binary);
        if (!file)
        {
            error = "Unable to open FGA file: " + path;
            return false;
        }
        std::ostringstream ss;
        ss << file.rdbuf();
        return ParseEditorFgaMemory(ss.str(), outGrid, error);
    }

    if (assets != nullptr)
    {
        std::vector<uint8_t> bytes;
        if (assets->ReadFile(path, bytes))
        {
            const std::string_view sv(reinterpret_cast<const char *>(bytes.data()), bytes.size());
            return ParseEditorFgaMemory(sv, outGrid, error);
        }
    }

    error = "FGA file not found: " + path;
    return false;
}

void ReadEditorLevelParticlesYaml(std::string_view yamlText, const std::string &levelKey,
                                  std::vector<EditorParticleEmitterDef> &outEmitters,
                                  std::vector<EditorVectorFieldDef> &outFields)
{
    outEmitters.clear();
    outFields.clear();
    const std::vector<std::string_view> lines = SplitLinesKeepEnd(yamlText);
    size_t head = 0, end = 0;
    if (!FindLevelSectionRange(lines, levelKey, head, end))
    {
        return;
    }

    int active = 0; // 0 = none, 1 = emitters, 2 = fields
    for (size_t i = head; i < end; i++)
    {
        const std::string_view raw = StripLineEnd(lines[i]);
        if (!IsMeaningfulYamlLine(raw))
        {
            continue;
        }
        const std::string_view trimmed = TrimSv(raw);
        if (LeadingSpaces(raw) <= 2)
        {
            std::string_view k, v;
            SplitKeyVal(trimmed, k, v);
            active = (k == "particle_emitters") ? 1 : (k == "vector_fields" ? 2 : 0);
            continue;
        }
        if (active == 0)
        {
            continue;
        }

        ApplyParticleItemLine(trimmed, active, outEmitters, outFields);
    }
}

std::string RenderEditorLevelParticlesYaml(const std::vector<EditorParticleEmitterDef> &emitters,
                                           const std::vector<EditorVectorFieldDef> &fields)
{
    std::string out;
    if (!emitters.empty())
    {
        out += "  particle_emitters:\n";
        for (const EditorParticleEmitterDef &e : emitters)
        {
            AppendEmitterYaml(out, e);
        }
    }
    if (!fields.empty())
    {
        out += "  vector_fields:\n";
        for (const EditorVectorFieldDef &f : fields)
        {
            AppendVectorFieldYaml(out, f);
        }
    }
    return out;
}

void MergeEditorLevelParticlesYaml(std::string &ioYamlText, const std::string &levelKey,
                                   const std::vector<EditorParticleEmitterDef> &emitters,
                                   const std::vector<EditorVectorFieldDef> &fields)
{
    const std::string rendered = RenderEditorLevelParticlesYaml(emitters, fields);
    const std::vector<std::string_view> lines = SplitLinesKeepEnd(ioYamlText);
    size_t head = 0, end = 0;
    if (!FindLevelSectionRange(lines, levelKey, head, end))
    {
        if (rendered.empty())
        {
            return;
        }
        if (!ioYamlText.empty() && ioYamlText.back() != '\n')
        {
            ioYamlText += '\n';
        }
        ioYamlText += levelKey + ":\n" + rendered;
        return;
    }

    bool hadBlocks = false;
    std::string merged = RewriteLevelParticleLines(lines, head, end, rendered, hadBlocks);
    if (end == lines.size() && !rendered.empty())
    {
        if (!merged.empty() && merged.back() != '\n')
        {
            merged += '\n';
        }
        merged += rendered;
    }
    if (hadBlocks || !rendered.empty())
    {
        ioYamlText = std::move(merged);
    }
}

namespace
{

std::string FormatBindingString(const std::string &v)
{
    return "\"" + v + "\"";
}

void AppendEffectBindingYaml(std::string &out, const EditorEffectBindingDef &b,
                             const std::string &itemIndent, const std::string &fieldIndent)
{
    out += itemIndent + "- event: " + FormatBindingString(b.event) + "\n";
    out += fieldIndent + "asset: " + FormatBindingString(b.asset) + "\n";
    out += fieldIndent + "target_entity: " + FormatBindingString(b.targetEntity) + "\n";
    out += fieldIndent + "target_class: " + FormatBindingString(b.targetClass) + "\n";
    out += fieldIndent + "preset: " + FormatBindingString(b.preset) + "\n";
    out += fieldIndent + "scale: " + FormatFloatCompact(b.scale) + "\n";
    out += fieldIndent + "offset: " + FormatVec(b.offset, 3) + "\n";
    out += fieldIndent + "replace_global: " + (b.replaceGlobal ? "1" : "0") + "\n";
}

std::string RenderLevelEffectBindingsYaml(const std::vector<EditorEffectBindingDef> &bindings)
{
    std::string out;
    if (bindings.empty())
    {
        return out;
    }
    out += "  effect_bindings:\n";
    for (const EditorEffectBindingDef &b : bindings)
    {
        AppendEffectBindingYaml(out, b, "    ", "      ");
    }
    return out;
}

bool IsSubBlockHeader(std::string_view line, const char *name)
{
    const std::string_view clean = StripLineEnd(line);
    if (!IsMeaningfulYamlLine(clean) || LeadingSpaces(clean) > 2)
    {
        return false;
    }
    std::string_view k, v;
    if (!SplitKeyVal(TrimSv(clean), k, v))
    {
        return false;
    }
    return UnquoteSv(k) == name;
}

void ParseBindingsRange(const std::vector<std::string_view> &lines, size_t head, size_t end,
                        std::vector<EditorEffectBindingDef> &outBindings)
{
    bool inBindings = false;
    for (size_t i = head; i < end; ++i)
    {
        const std::string_view clean = StripLineEnd(lines[i]);
        if (!IsMeaningfulYamlLine(clean))
        {
            continue;
        }
        const size_t indent = LeadingSpaces(clean);
        const std::string_view trimmed = TrimSv(clean);
        if (IsSubBlockHeader(clean, "effect_bindings"))
        {
            inBindings = true;
            continue;
        }
        if (inBindings && indent <= 2)
        {
            inBindings = false;
            continue;
        }
        if (!inBindings)
        {
            continue;
        }
        if (indent == 4 && !trimmed.empty() && trimmed[0] == '-')
        {
            outBindings.emplace_back();
        }
        if (outBindings.empty())
        {
            continue;
        }
        std::string_view logical = trimmed;
        if (!logical.empty() && logical[0] == '-')
        {
            logical = TrimSv(logical.substr(1));
        }
        std::string_view k, v;
        if (SplitKeyVal(logical, k, v))
        {
            ApplyEffectBindingField(k, v, outBindings.back());
        }
    }
}

} // namespace

std::string RenderEditorLevelEffectBindingsYaml(const std::vector<EditorEffectBindingDef> &bindings)
{
    return RenderLevelEffectBindingsYaml(bindings);
}

void ReadEditorLevelEffectBindingsYaml(std::string_view yamlText, const std::string &levelKey,
                                       std::vector<EditorEffectBindingDef> &outBindings)
{
    outBindings.clear();
    const std::vector<std::string_view> lines = SplitLinesKeepEnd(yamlText);
    size_t head = 0, end = 0;
    if (!FindLevelSectionRange(lines, levelKey, head, end))
    {
        return;
    }
    ParseBindingsRange(lines, head, end, outBindings);
}

bool SkipEffectBindingsBlock(const std::string_view line, bool &skipping)
{
    const std::string_view clean = StripLineEnd(line);
    if (IsMeaningfulYamlLine(clean) && LeadingSpaces(clean) <= 2)
    {
        if (IsSubBlockHeader(clean, "effect_bindings"))
        {
            skipping = true;
            return true;
        }
        skipping = false;
    }
    return skipping;
}

void MergeEditorLevelEffectBindingsYaml(std::string &ioYamlText, const std::string &levelKey,
                                        const std::vector<EditorEffectBindingDef> &bindings)
{
    const std::string rendered = RenderLevelEffectBindingsYaml(bindings);
    const std::vector<std::string_view> lines = SplitLinesKeepEnd(ioYamlText);
    size_t head = 0, end = 0;
    if (!FindLevelSectionRange(lines, levelKey, head, end))
    {
        if (rendered.empty())
        {
            return;
        }
        if (!ioYamlText.empty() && ioYamlText.back() != '\n')
        {
            ioYamlText += '\n';
        }
        ioYamlText += levelKey + ":\n" + rendered;
        return;
    }

    std::string merged;
    for (size_t i = 0; i < head; ++i)
    {
        merged.append(lines[i]);
    }
    bool skipping = false;
    for (size_t i = head; i < end; ++i)
    {
        if (!SkipEffectBindingsBlock(lines[i], skipping))
        {
            merged.append(lines[i]);
        }
    }
    if (!rendered.empty())
    {
        if (!merged.empty() && merged.back() != '\n')
        {
            merged += '\n';
        }
        merged += rendered;
    }
    for (size_t i = end; i < lines.size(); ++i)
    {
        merged.append(lines[i]);
    }
    ioYamlText = std::move(merged);
}

int ParseGlobalEffectsHeaderSection(std::string_view trimmed)
{
    std::string_view k, v;
    if (!SplitKeyVal(trimmed, k, v))
    {
        return -1;
    }
    const std::string_view key = UnquoteSv(k);
    if (key == "effect_presets")
    {
        return 1;
    }
    if (key == "event_bindings")
    {
        return 2;
    }
    return 0;
}

void ParseGlobalPresetLine(std::string_view trimmed, size_t indent,
                           std::vector<EditorEffectPresetDef> &outPresets,
                           bool &inPresetEmitter)
{
    if (indent == 2 && trimmed[0] == '-')
    {
        outPresets.emplace_back();
        inPresetEmitter = false;
        std::string_view k, v;
        if (SplitKeyVal(TrimSv(trimmed.substr(1)), k, v) && UnquoteSv(k) == "name")
        {
            outPresets.back().name = std::string(UnquoteSv(v));
        }
        return;
    }
    if (outPresets.empty())
    {
        return;
    }
    EditorEffectPresetDef &preset = outPresets.back();
    std::string_view k, v;
    if (!SplitKeyVal(trimmed, k, v))
    {
        return;
    }
    if (indent == 4)
    {
        const std::string_view key = UnquoteSv(k);
        if (key == "name")
        {
            preset.name = std::string(UnquoteSv(v));
            inPresetEmitter = false;
        }
        else if (key == "enabled")
        {
            preset.enabled = ParseBoolValue(v, preset.enabled);
            inPresetEmitter = false;
        }
        else if (key == "emitter")
        {
            inPresetEmitter = true;
        }
    }
    else if (inPresetEmitter && indent >= 6)
    {
        ApplyEmitterField(k, v, preset.emitter);
    }
}

void ParseGlobalBindingLine(std::string_view trimmed, size_t indent,
                            std::vector<EditorEffectBindingDef> &outBindings)
{
    if (indent == 2 && trimmed[0] == '-')
    {
        outBindings.emplace_back();
    }
    if (outBindings.empty())
    {
        return;
    }
    std::string_view logical = trimmed;
    if (!logical.empty() && logical[0] == '-')
    {
        logical = TrimSv(logical.substr(1));
    }
    std::string_view k, v;
    if (SplitKeyVal(logical, k, v))
    {
        ApplyEffectBindingField(k, v, outBindings.back());
    }
}

void ReadEditorGlobalEffectsYaml(std::string_view yamlText,
                                 std::vector<EditorEffectPresetDef> &outPresets,
                                 std::vector<EditorEffectBindingDef> &outBindings)
{
    outPresets.clear();
    outBindings.clear();
    const std::vector<std::string_view> lines = SplitLinesKeepEnd(yamlText);
    int section = 0; // 1 = effect_presets, 2 = event_bindings
    bool inPresetEmitter = false;
    for (std::string_view rawLine : lines)
    {
        const std::string_view clean = StripLineEnd(rawLine);
        if (!IsMeaningfulYamlLine(clean))
        {
            continue;
        }
        const size_t indent = LeadingSpaces(clean);
        const std::string_view trimmed = TrimSv(clean);
        if (indent == 0)
        {
            const int next = ParseGlobalEffectsHeaderSection(trimmed);
            if (next >= 0)
            {
                section = next;
                inPresetEmitter = false;
            }
            continue;
        }
        if (section == 1)
        {
            ParseGlobalPresetLine(trimmed, indent, outPresets, inPresetEmitter);
        }
        else if (section == 2)
        {
            ParseGlobalBindingLine(trimmed, indent, outBindings);
        }
    }
}

std::string RenderEditorGlobalEffectsYaml(const std::vector<EditorEffectPresetDef> &presets,
                                          const std::vector<EditorEffectBindingDef> &bindings)
{
    std::string out = "effect_presets:\n";
    for (const EditorEffectPresetDef &preset : presets)
    {
        out += "  - name: " + FormatBindingString(preset.name) + "\n";
        out += std::string("    enabled: ") + (preset.enabled ? "1" : "0") + "\n";
        out += "    emitter:\n";
        out += "      name: \"" + preset.emitter.name + "\"\n";
        std::string emitterText;
        AppendEmitterYaml(emitterText, preset.emitter);
        const std::vector<std::string_view> lines = SplitLinesKeepEnd(emitterText);
        for (size_t i = 0; i < lines.size(); ++i)
        {
            if (i == 0)
            {
                continue; // skip the "    - name" item line; preset name owns the entry
            }
            out.append(lines[i]);
        }
    }
    out += "event_bindings:\n";
    for (const EditorEffectBindingDef &b : bindings)
    {
        AppendEffectBindingYaml(out, b, "  ", "    ");
    }
    return out;
}
