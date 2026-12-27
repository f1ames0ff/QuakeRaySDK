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

// level_effects.h -- shared Level Effects schema, presets, YAML parser/serializer
// and runtime bridge for both QuakeRaySDK tools (quakerayeditor) and hosts.
// Header-only C++20 without external YAML dependencies.

#ifndef QRAY_LEVEL_EFFECTS_H
#define QRAY_LEVEL_EFFECTS_H

#include <qray/sprite_effects.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace qray::fx
{

inline constexpr float kUnitsPerMeter = 40.0f;

// Authorable 3D volume / sprite-replacement effects saved per level in
// `qray.lights.yaml` under `<level>: effects:`.
enum class LevelEffectShape : uint8_t
{
    HeatBox = 0,
    HeatCylinder = 1,
    SpriteEmitter = 2,
};

struct SmokeEmitterSpec
{
    bool  enabled = false;
    float color[3] = { 0.78f, 0.82f, 0.86f };
    float alpha = 0.8f;
    float density = 1.5f;
    float sizeStart = 0.25f;
    float sizeEnd = 1.1f;
    float speedMin = 1.6f;
    float speedMax = 3.0f;
    float coneHalfAngle = 0.25f;
    float lifetimeMin = 0.8f;
    float lifetimeMax = 1.5f;
    float drag = 2.5f;
    float buoyancy = 0.5f;
    float spawnRate = 20.0f;
    float originJitter = 0.05f;
    float noise[4] = { 2.0f, 4.0f, 4.0f, 0.2f };
    float look[4] = { 1.0f, 0.25f, 2.0f, 1.0f };

    bool operator==(const SmokeEmitterSpec &) const = default;
};

struct GpuEmitterSpec
{
    bool     enabled = false;
    float    spawnRate = 0.0f;
    uint32_t renderMode = QR_GPU_PARTICLE_RENDER_SPARK;
    uint32_t flags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT;
    float    colorStart[4] = { 1.0f, 0.75f, 0.3f, 1.0f };
    float    colorEnd[4] = { 1.0f, 0.25f, 0.05f, 0.0f };
    float    coneHalfAngle = 0.6f;
    float    originJitter = 0.05f;
    float    speedMin = 2.0f;
    float    speedMax = 6.0f;
    float    sizeStartMin = 0.015f;
    float    sizeStartMax = 0.03f;
    float    sizeEndScale = 1.0f;
    float    emission = 0.0f;
    float    coreWhiteness = 1.0f;
    float    velocityStretch = 0.0f;
    float    lifetimeMin = 0.6f;
    float    lifetimeMax = 1.4f;
    float    gravityScale = 1.0f;
    float    drag = 0.5f;
    float    restitution = 0.35f;
    float    friction = 0.4f;
    bool     curl = false;
    float    curlIntensity = 3.0f;
    float    curlMaxSpeed = 4.0f;
    float    curlFrequency = 1.5f;
    float    curlScrollSpeed = 0.6f;
    float    curlRadius = 1.5f;

    bool operator==(const GpuEmitterSpec &) const = default;
};

struct LevelEffect
{
    LevelEffectShape shape = LevelEffectShape::HeatBox;
    std::string      name;
    std::string      group;
    float            origin[3] = {};                 // Map-space Quake units
    float            size[3] = { 3.2f, 3.2f, 2.0f }; // Meters (HeatBox)
    float            radius = 0.0f;                  // Meters: cylinder radius, heat feather, or emitter heat radius
    float            height = 1.5f;                  // Meters: cylinder / emitter heat height
    float            strength = 0.65f;
    float            frequency = 1.15f;
    float            speed = 0.75f;
    float            dispersion = 0.14f;
    bool             enabled = true;

    // SpriteEmitter settings (`shape == LevelEffectShape::SpriteEmitter`)
    float            direction[3] = { 0.0f, 0.0f, 1.0f };
    float            sizeScale = 1.0f;
    PresetId         preset = PresetId::SteamJet;
    bool             hideSprites = true;
    bool             syncToSource = false;
    float            suppressRadius = 1.5f;          // Meters
    std::string      spriteFilter;                   // Empty = match any sprite inside suppressRadius
    bool             keepSpriteLight = true;
    bool             heatHaze = false;
    SmokeEmitterSpec smoke;
    GpuEmitterSpec   gpu;
    std::vector<GpuEmitterSpec> extraGpuLayers;

    size_t GpuLayerCount() const { return 1u + extraGpuLayers.size(); }
    GpuEmitterSpec &GpuLayerAt(size_t idx) { return idx == 0u ? gpu : extraGpuLayers[idx - 1u]; }
    const GpuEmitterSpec &GpuLayerAt(size_t idx) const { return idx == 0u ? gpu : extraGpuLayers[idx - 1u]; }
    bool AnyGpuLayerEnabled() const
    {
        if (gpu.enabled)
        {
            return true;
        }
        for (const GpuEmitterSpec &g : extraGpuLayers)
        {
            if (g.enabled)
            {
                return true;
            }
        }
        return false;
    }

    bool operator==(const LevelEffect &) const = default;
};

struct ParsedEffectField
{
    std::string      key;
    std::string_view value;
    std::string_view rawLine;
};

namespace detail
{

inline bool IsSpace(char c)
{
    return c == ' ' || c == '\t';
}

inline std::string_view StripLineEnd(std::string_view s)
{
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r'))
    {
        s.remove_suffix(1);
    }
    return s;
}

inline std::string_view Trim(std::string_view s)
{
    while (!s.empty() && IsSpace(s.front()))
    {
        s.remove_prefix(1);
    }
    while (!s.empty() && (IsSpace(s.back()) || s.back() == '\r' || s.back() == '\n'))
    {
        s.remove_suffix(1);
    }
    return s;
}

inline std::string Lowercase(std::string_view text)
{
    std::string out(text);
    for (char &c : out)
    {
        if (c >= 'A' && c <= 'Z')
        {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return out;
}

inline std::string FormatFloat(float value)
{
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.6g", static_cast<double>(value));
    return buffer;
}

inline std::string FormatVec3(const float v[3])
{
    return FormatFloat(v[0]) + " " + FormatFloat(v[1]) + " " + FormatFloat(v[2]);
}

inline std::string FormatVec4(const float v[4])
{
    return FormatFloat(v[0]) + " " + FormatFloat(v[1]) + " " + FormatFloat(v[2]) + " " +
           FormatFloat(v[3]);
}

inline float FloatOf(std::string_view value, float fallback)
{
    const std::string text(Trim(value));
    if (text.empty())
    {
        return fallback;
    }
    char *end = nullptr;
    const float parsed = std::strtof(text.c_str(), &end);
    return end == text.c_str() ? fallback : parsed;
}

inline uint32_t UIntOf(std::string_view value, uint32_t fallback)
{
    const std::string text(Trim(value));
    if (text.empty())
    {
        return fallback;
    }
    char *end = nullptr;
    const unsigned long parsed = std::strtoul(text.c_str(), &end, 0);
    return end == text.c_str() ? fallback : static_cast<uint32_t>(parsed);
}

inline bool BoolOf(std::string_view value, bool fallback)
{
    const std::string text = Lowercase(Trim(value));
    if (text == "true" || text == "1" || text == "yes")
    {
        return true;
    }
    if (text == "false" || text == "0" || text == "no")
    {
        return false;
    }
    return fallback;
}

inline std::string TextOf(std::string_view value)
{
    std::string text(Trim(value));
    if (text.size() >= 2 && (text.front() == '"' || text.front() == '\'') && text.back() == text.front())
    {
        text = text.substr(1, text.size() - 2);
    }
    return Lowercase(text) == "none" ? std::string() : text;
}

inline size_t ParseFloats(std::string_view value, float *out, size_t maxCount)
{
    const std::string s(value);
    const char *p = s.c_str();
    size_t count = 0;
    while (*p && count < maxCount)
    {
        while (*p && (IsSpace(*p) || *p == ',' || *p == '[' || *p == ']'))
        {
            ++p;
        }
        if (!*p)
        {
            break;
        }
        char *end = nullptr;
        const float v = std::strtof(p, &end);
        if (end == p)
        {
            break;
        }
        out[count++] = v;
        p = end;
    }
    return count;
}

inline bool ParseVec3(std::string_view value, float out[3])
{
    float tmp[3] = {};
    if (ParseFloats(value, tmp, 3) < 3)
    {
        return false;
    }
    std::memcpy(out, tmp, sizeof(tmp));
    return true;
}

inline bool ParseVec4(std::string_view value, float out[4])
{
    float tmp[4] = {};
    const size_t n = ParseFloats(value, tmp, 4);
    if (n < 3)
    {
        return false;
    }
    if (n == 3)
    {
        tmp[3] = out[3];
    }
    std::memcpy(out, tmp, sizeof(tmp));
    return true;
}

inline size_t LeadingWhitespace(std::string_view line)
{
    size_t count = 0;
    while (count < line.size() && IsSpace(line[count]))
    {
        ++count;
    }
    return count;
}

inline bool IsBodyLine(std::string_view line)
{
    return line.empty() || IsSpace(line[0]) || line[0] == '\r' || line[0] == '\n' || line[0] == '#';
}

inline std::string_view ValueOf(std::string_view line)
{
    const size_t colon = line.find(':');
    if (colon == std::string_view::npos)
    {
        return {};
    }
    size_t start = colon + 1;
    while (start < line.size() && IsSpace(line[start]))
    {
        ++start;
    }
    size_t end = start;
    while (end < line.size() && line[end] != '\r' && line[end] != '\n')
    {
        if (line[end] == '#' && (end == start || IsSpace(line[end - 1])))
        {
            break;
        }
        ++end;
    }
    while (end > start && IsSpace(line[end - 1]))
    {
        --end;
    }
    return line.substr(start, end - start);
}

inline std::string_view KeyOf(std::string_view line)
{
    const size_t start = LeadingWhitespace(line);
    if (start >= line.size() || line[start] == '#' || line[start] == '-')
    {
        return {};
    }
    const size_t colon = line.find(':', start);
    if (colon == std::string_view::npos || colon == start)
    {
        return {};
    }
    return Trim(line.substr(start, colon - start));
}

inline std::string_view ItemKeyOf(std::string_view line)
{
    const size_t start = LeadingWhitespace(line);
    if (start + 1 >= line.size() || line[start] != '-' || !IsSpace(line[start + 1]))
    {
        return {};
    }
    size_t keyStart = start + 1;
    while (keyStart < line.size() && IsSpace(line[keyStart]))
    {
        ++keyStart;
    }
    const size_t colon = line.find(':', keyStart);
    if (colon == std::string_view::npos || colon == keyStart)
    {
        return {};
    }
    return Trim(line.substr(keyStart, colon - keyStart));
}

inline std::string LevelKeyOf(std::string_view mapOrPath)
{
    size_t base = 0;
    for (size_t i = 0; i < mapOrPath.size(); ++i)
    {
        if (mapOrPath[i] == '/' || mapOrPath[i] == '\\')
        {
            base = i + 1;
        }
    }
    std::string key(mapOrPath.substr(base));
    const size_t dot = key.find_last_of('.');
    if (dot != std::string::npos)
    {
        key.erase(dot);
    }
    return Lowercase(key);
}

inline std::string TopLevelKeyOf(std::string_view line)
{
    if (line.empty() || IsSpace(line[0]) || line[0] == '#' || line[0] == '-')
    {
        return {};
    }
    const size_t colon = line.find(':');
    if (colon == std::string_view::npos || colon == 0)
    {
        return {};
    }
    std::string raw = Lowercase(Trim(line.substr(0, colon)));
    if (raw.size() >= 2 && (raw.front() == '"' || raw.front() == '\'') && raw.back() == raw.front())
    {
        raw = raw.substr(1, raw.size() - 2);
    }
    return raw;
}

} // namespace detail

inline const char *ShapeKeyName(LevelEffectShape shape)
{
    switch (shape)
    {
    case LevelEffectShape::HeatCylinder:
        return "heat_cylinder";
    case LevelEffectShape::SpriteEmitter:
        return "sprite_emitter";
    case LevelEffectShape::HeatBox:
    default:
        return "heat_box";
    }
}

inline LevelEffectShape ShapeFromName(std::string_view value)
{
    const std::string lower = detail::Lowercase(detail::TextOf(value));
    if (lower == "heat_cylinder" || lower == "cylinder")
    {
        return LevelEffectShape::HeatCylinder;
    }
    if (lower == "sprite_emitter" || lower == "emitter" || lower == "sprite")
    {
        return LevelEffectShape::SpriteEmitter;
    }
    return LevelEffectShape::HeatBox;
}

inline const char *PresetKeyName(PresetId id)
{
    switch (id)
    {
    case PresetId::SteamJet:
        return "steam_jet";
    case PresetId::SmokePlume:
        return "smoke_plume";
    case PresetId::FireEmbers:
        return "fire_embers";
    case PresetId::SparksShower:
        return "sparks_shower";
    case PresetId::WaterBubbles:
        return "water_bubbles";
    case PresetId::MagicMist:
        return "magic_mist";
    case PresetId::SteamDroplets:
        return "steam_droplets";
    case PresetId::MagicOrbs:
        return "magic_orbs";
    case PresetId::None:
    default:
        return "custom";
    }
}

inline const char *PresetDisplayLabel(PresetId id)
{
    switch (id)
    {
    case PresetId::SteamJet:
        return "Steam Jet";
    case PresetId::SmokePlume:
        return "Smoke Plume";
    case PresetId::FireEmbers:
        return "Fire & Embers";
    case PresetId::SparksShower:
        return "Sparks Shower";
    case PresetId::WaterBubbles:
        return "Water Bubbles";
    case PresetId::MagicMist:
        return "Magic Mist";
    case PresetId::SteamDroplets:
        return "Steam & Droplets";
    case PresetId::MagicOrbs:
        return "Magic Orbs";
    case PresetId::None:
    default:
        return "Custom";
    }
}

inline PresetId PresetFromName(std::string_view value)
{
    struct Entry
    {
        const char *alias;
        PresetId    id;
    };
    static constexpr Entry kEntries[] = {
        { "steam_jet", PresetId::SteamJet },
        { "steamjet", PresetId::SteamJet },
        { "steam", PresetId::SteamJet },
        { "smoke_plume", PresetId::SmokePlume },
        { "smokeplume", PresetId::SmokePlume },
        { "smoke", PresetId::SmokePlume },
        { "fire_embers", PresetId::FireEmbers },
        { "fireembers", PresetId::FireEmbers },
        { "fire", PresetId::FireEmbers },
        { "embers", PresetId::FireEmbers },
        { "sparks_shower", PresetId::SparksShower },
        { "sparksshower", PresetId::SparksShower },
        { "sparks", PresetId::SparksShower },
        { "spark", PresetId::SparksShower },
        { "water_bubbles", PresetId::WaterBubbles },
        { "waterbubbles", PresetId::WaterBubbles },
        { "bubbles", PresetId::WaterBubbles },
        { "water", PresetId::WaterBubbles },
        { "magic_mist", PresetId::MagicMist },
        { "magicmist", PresetId::MagicMist },
        { "magic", PresetId::MagicMist },
        { "mist", PresetId::MagicMist },
        { "steam_droplets", PresetId::SteamDroplets },
        { "steamdroplets", PresetId::SteamDroplets },
        { "droplets", PresetId::SteamDroplets },
        { "magic_orbs", PresetId::MagicOrbs },
        { "magicorbs", PresetId::MagicOrbs },
        { "orbs", PresetId::MagicOrbs },
    };
    const std::string lower = detail::Lowercase(detail::TextOf(value));
    for (const Entry &e : kEntries)
    {
        if (lower == e.alias)
        {
            return e.id;
        }
    }
    return PresetId::None;
}

inline const char *RenderModeKeyName(uint32_t mode)
{
    switch (mode)
    {
    case QR_GPU_PARTICLE_RENDER_BILLBOARD:
        return "billboard";
    case QR_GPU_PARTICLE_RENDER_RETRO_SQUARE:
        return "retro_square";
    case QR_GPU_PARTICLE_RENDER_DEBRIS_3D:
        return "debris_3d";
    case QR_GPU_PARTICLE_RENDER_LIQUID:
        return "liquid";
    case QR_GPU_PARTICLE_RENDER_NAIL_3D:
        return "nail_3d";
    case QR_GPU_PARTICLE_RENDER_GLOW_ORB:
        return "glow_orb";
    case QR_GPU_PARTICLE_RENDER_BUBBLE:
        return "bubble";
    case QR_GPU_PARTICLE_RENDER_SPARK:
    default:
        return "spark";
    }
}

inline uint32_t RenderModeFromName(std::string_view value, uint32_t fallback)
{
    struct Alias
    {
        const char *name;
        uint32_t    mode;
    };
    static constexpr Alias kAliases[] = {
        { "spark", QR_GPU_PARTICLE_RENDER_SPARK },
        { "0", QR_GPU_PARTICLE_RENDER_SPARK },
        { "billboard", QR_GPU_PARTICLE_RENDER_BILLBOARD },
        { "1", QR_GPU_PARTICLE_RENDER_BILLBOARD },
        { "retro_square", QR_GPU_PARTICLE_RENDER_RETRO_SQUARE },
        { "retro", QR_GPU_PARTICLE_RENDER_RETRO_SQUARE },
        { "2", QR_GPU_PARTICLE_RENDER_RETRO_SQUARE },
        { "debris_3d", QR_GPU_PARTICLE_RENDER_DEBRIS_3D },
        { "debris", QR_GPU_PARTICLE_RENDER_DEBRIS_3D },
        { "3", QR_GPU_PARTICLE_RENDER_DEBRIS_3D },
        { "liquid", QR_GPU_PARTICLE_RENDER_LIQUID },
        { "4", QR_GPU_PARTICLE_RENDER_LIQUID },
        { "nail_3d", QR_GPU_PARTICLE_RENDER_NAIL_3D },
        { "nail", QR_GPU_PARTICLE_RENDER_NAIL_3D },
        { "5", QR_GPU_PARTICLE_RENDER_NAIL_3D },
        { "glow_orb", QR_GPU_PARTICLE_RENDER_GLOW_ORB },
        { "orb", QR_GPU_PARTICLE_RENDER_GLOW_ORB },
        { "6", QR_GPU_PARTICLE_RENDER_GLOW_ORB },
        { "bubble", QR_GPU_PARTICLE_RENDER_BUBBLE },
        { "7", QR_GPU_PARTICLE_RENDER_BUBBLE },
    };
    const std::string lower = detail::Lowercase(detail::TextOf(value));
    for (const Alias &a : kAliases)
    {
        if (lower == a.name)
        {
            return a.mode;
        }
    }
    return fallback;
}

inline SmokeLayer ToSmokeLayer(const SmokeEmitterSpec &s)
{
    SmokeLayer out;
    out.enabled = s.enabled;
    std::memcpy(out.color, s.color, sizeof(out.color));
    out.alpha = s.alpha;
    out.density = s.density;
    out.sizeStart = s.sizeStart;
    out.sizeEnd = s.sizeEnd;
    out.speedMin = s.speedMin;
    out.speedMax = s.speedMax;
    out.coneHalfAngle = s.coneHalfAngle;
    out.lifetimeMin = s.lifetimeMin;
    out.lifetimeMax = s.lifetimeMax;
    out.drag = s.drag;
    out.buoyancy = s.buoyancy;
    out.spawnRate = s.spawnRate;
    out.originJitter = s.originJitter;
    std::memcpy(out.noise, s.noise, sizeof(out.noise));
    std::memcpy(out.look, s.look, sizeof(out.look));
    return out;
}

inline SmokeEmitterSpec FromSmokeLayer(const SmokeLayer &s)
{
    SmokeEmitterSpec out;
    out.enabled = s.enabled;
    std::memcpy(out.color, s.color, sizeof(out.color));
    out.alpha = s.alpha;
    out.density = s.density;
    out.sizeStart = s.sizeStart;
    out.sizeEnd = s.sizeEnd;
    out.speedMin = s.speedMin;
    out.speedMax = s.speedMax;
    out.coneHalfAngle = s.coneHalfAngle;
    out.lifetimeMin = s.lifetimeMin;
    out.lifetimeMax = s.lifetimeMax;
    out.drag = s.drag;
    out.buoyancy = s.buoyancy;
    out.spawnRate = s.spawnRate;
    out.originJitter = s.originJitter;
    std::memcpy(out.noise, s.noise, sizeof(out.noise));
    std::memcpy(out.look, s.look, sizeof(out.look));
    return out;
}

inline GpuLayer ToGpuLayer(const GpuEmitterSpec &g)
{
    GpuLayer out;
    out.enabled = g.enabled;
    out.spawnRate = g.spawnRate;
    out.curl = g.curl;
    out.curlIntensity = g.curlIntensity;
    out.curlMaxSpeed = g.curlMaxSpeed;
    out.curlFrequency = g.curlFrequency;
    out.curlScrollSpeed = g.curlScrollSpeed;
    out.curlRadius = g.curlRadius;
    QrParticleBurstInfo &b = out.burst;
    b.count = 1u;
    b.material = QR_NO_MATERIAL;
    b.renderMode = static_cast<QrGpuParticleRenderMode>(g.renderMode);
    b.flags = g.flags;
    std::memcpy(b.colorStart.data, g.colorStart, sizeof(b.colorStart.data));
    std::memcpy(b.colorEnd.data, g.colorEnd, sizeof(b.colorEnd.data));
    b.coneHalfAngleRadians = g.coneHalfAngle;
    b.originJitterRadius = g.originJitter;
    b.speedMin = g.speedMin;
    b.speedMax = g.speedMax;
    b.sizeStartMin = g.sizeStartMin;
    b.sizeStartMax = g.sizeStartMax;
    b.sizeEndScale = g.sizeEndScale;
    b.emission = g.emission;
    b.coreColorPreserve = std::clamp(1.0f - g.coreWhiteness, 0.0f, 1.0f);
    b.velocityStretch = g.velocityStretch;
    b.lifetimeMin = g.lifetimeMin;
    b.lifetimeMax = g.lifetimeMax;
    b.gravityScale = g.gravityScale;
    b.drag = g.drag;
    b.restitution = g.restitution;
    b.friction = g.friction;
    if (b.renderMode == QR_GPU_PARTICLE_RENDER_BUBBLE)
    {
        b.mediumResponse.buoyancy = 0.85f;
        b.mediumResponse.dragScale = 1.2f;
        b.mediumResponse.entrySpeedRetention = 0.5f;
        b.mediumResponse.turbulenceScale = 0.9f;
    }
    return out;
}

inline GpuEmitterSpec FromGpuLayer(const GpuLayer &g)
{
    GpuEmitterSpec out;
    out.enabled = g.enabled;
    out.spawnRate = g.spawnRate;
    out.curl = g.curl;
    out.curlIntensity = g.curlIntensity;
    out.curlMaxSpeed = g.curlMaxSpeed;
    out.curlFrequency = g.curlFrequency;
    out.curlScrollSpeed = g.curlScrollSpeed;
    out.curlRadius = g.curlRadius;
    const QrParticleBurstInfo &b = g.burst;
    out.renderMode = b.renderMode;
    out.flags = b.flags;
    std::memcpy(out.colorStart, b.colorStart.data, sizeof(out.colorStart));
    std::memcpy(out.colorEnd, b.colorEnd.data, sizeof(out.colorEnd));
    out.coneHalfAngle = b.coneHalfAngleRadians;
    out.originJitter = b.originJitterRadius;
    out.speedMin = b.speedMin;
    out.speedMax = b.speedMax;
    out.sizeStartMin = b.sizeStartMin;
    out.sizeStartMax = b.sizeStartMax;
    out.sizeEndScale = b.sizeEndScale;
    out.emission = b.emission;
    out.coreWhiteness = std::clamp(1.0f - b.coreColorPreserve, 0.0f, 1.0f);
    out.velocityStretch = b.velocityStretch;
    out.lifetimeMin = b.lifetimeMin;
    out.lifetimeMax = b.lifetimeMax;
    out.gravityScale = b.gravityScale;
    out.drag = b.drag;
    out.restitution = b.restitution;
    out.friction = b.friction;
    return out;
}

inline void ApplyPresetToLevelEffect(LevelEffect &effect, PresetId preset)
{
    effect.preset = preset;
    if (preset == PresetId::None)
    {
        return;
    }
    const EffectPreset builtIn = BuiltInPreset(preset);
    effect.smoke = FromSmokeLayer(builtIn.smoke);
    effect.gpu = FromGpuLayer(builtIn.gpu);
    effect.extraGpuLayers.clear();
}

inline LevelEffect MakeDefaultSpriteEmitter(PresetId preset = PresetId::SteamJet)
{
    LevelEffect effect;
    effect.shape = LevelEffectShape::SpriteEmitter;
    effect.radius = 0.75f;
    effect.height = 2.0f;
    effect.strength = 0.45f;
    effect.hideSprites = true;
    effect.suppressRadius = 1.5f;
    effect.keepSpriteLight = true;
    effect.heatHaze = false;
    ApplyPresetToLevelEffect(effect, preset);
    return effect;
}

inline bool LevelEffectHasDistortion(const LevelEffect &effect)
{
    if (!effect.enabled)
    {
        return false;
    }
    if (effect.shape == LevelEffectShape::SpriteEmitter)
    {
        return effect.heatHaze && effect.strength > 0.0f;
    }
    return true;
}

namespace detail
{

inline float MaxAxisTravelMeters(float v0, float accelAlongAxis, float drag, float lifetime)
{
    const float t = std::max(0.0f, lifetime);
    if (t <= 1e-4f)
    {
        return 0.0f;
    }
    const float k = std::max(0.0f, drag);
    auto evalPos = [v0, accelAlongAxis, k](float s) {
        if (k > 1e-4f)
        {
            const float vt = accelAlongAxis / k;
            return (v0 - vt) * (1.0f - std::exp(-k * s)) / k + vt * s;
        }
        return v0 * s + 0.5f * accelAlongAxis * s * s;
    };
    float maxPos = std::max(0.0f, evalPos(t));
    if (v0 > 1e-4f && accelAlongAxis < -1e-4f)
    {
        float tApex = t;
        if (k > 1e-4f)
        {
            const float ratio = 1.0f - (k * v0) / accelAlongAxis;
            tApex = ratio > 1e-5f ? std::log(ratio) / k : t;
        }
        else
        {
            tApex = -v0 / accelAlongAxis;
        }
        if (tApex > 0.0f && tApex < t)
        {
            maxPos = std::max(maxPos, evalPos(tApex));
        }
    }
    return maxPos;
}

} // namespace detail

inline Vec3 ResolveLevelEffectAxis(const LevelEffect &effect)
{
    return Normalized({ effect.direction[0], effect.direction[1], effect.direction[2] },
                      { 0.0f, 0.0f, 1.0f });
}

inline float EstimateLevelEffectAxisLengthMeters(const LevelEffect &effect)
{
    const Vec3 dir = ResolveLevelEffectAxis(effect);
    const float scale = std::max(0.05f, effect.sizeScale);
    if (effect.smoke.enabled)
    {
        const float v0 = 0.5f * (std::max(0.0f, effect.smoke.speedMin) +
                                 std::max(0.0f, effect.smoke.speedMax));
        const float life = 0.5f * (std::max(0.0f, effect.smoke.lifetimeMin) +
                                   std::max(0.0f, effect.smoke.lifetimeMax));
        const float accel = effect.smoke.buoyancy * dir.z;
        const float reach = detail::MaxAxisTravelMeters(v0, accel, effect.smoke.drag, life) +
                            0.5f * std::max(0.0f, effect.smoke.sizeEnd) * scale;
        if (reach > 0.05f)
        {
            return std::clamp(reach, 0.25f, 12.0f);
        }
    }
    else
    {
        float best = 0.0f;
        for (size_t li = 0; li < effect.GpuLayerCount(); ++li)
        {
            const GpuEmitterSpec &g = effect.GpuLayerAt(li);
            if (!g.enabled)
            {
                continue;
            }
            const float v0 = 0.5f * (std::max(0.0f, g.speedMin) + std::max(0.0f, g.speedMax));
            const float life =
                0.5f * (std::max(0.0f, g.lifetimeMin) + std::max(0.0f, g.lifetimeMax));
            const float accel = -9.81f * g.gravityScale * dir.z;
            best = std::max(best, detail::MaxAxisTravelMeters(v0, accel, g.drag, life));
        }
        if (best > 0.05f)
        {
            return std::clamp(best, 0.25f, 12.0f);
        }
    }
    return 2.0f;
}

inline float ResolveLevelEffectHeatHeightMeters(const LevelEffect &effect)
{
    if (effect.shape == LevelEffectShape::SpriteEmitter && effect.height <= 0.0f)
    {
        return EstimateLevelEffectAxisLengthMeters(effect);
    }
    return std::max(0.05f, effect.height);
}

inline QrDistortionPrimitive MakeDistortionPrimitiveMeters(const LevelEffect &effect, uint32_t seedIndex)
{
    QrDistortionPrimitive prim = {};
    prim.strength = std::max(0.0f, effect.strength);
    prim.frequency = std::max(0.05f, effect.frequency);
    prim.speed = std::max(0.0f, effect.speed);
    prim.dispersion = std::max(0.0f, effect.dispersion);
    prim.rimHighlight = 0.0f;
    prim.fade = 1.0f;
    prim.seed = static_cast<float>(seedIndex) * 0.67f;

    const float ox = effect.origin[0] / kUnitsPerMeter;
    const float oy = effect.origin[1] / kUnitsPerMeter;
    const float oz = effect.origin[2] / kUnitsPerMeter;

    if (effect.shape == LevelEffectShape::HeatBox)
    {
        const float hx = std::max(0.05f, 0.5f * effect.size[0]);
        const float hy = std::max(0.05f, 0.5f * effect.size[1]);
        const float hz = std::max(0.05f, 0.5f * effect.size[2]);
        const float surfaceDip = std::min(0.12f, hz * 0.25f);
        prim.type = QR_DISTORTION_TYPE_HEAT_BOX;
        prim.position = { { ox, oy, oz + hz - surfaceDip } };
        prim.axis = { { hx, hy, hz } };
        prim.radius = std::max(0.0f, effect.radius);
        prim.height = 2.0f * hz;
        return prim;
    }

    prim.type = QR_DISTORTION_TYPE_HEAT_HAZE;
    prim.position = { { ox, oy, oz } };
    if (effect.shape == LevelEffectShape::SpriteEmitter)
    {
        const Vec3 axis = ResolveLevelEffectAxis(effect);
        prim.axis = { { axis.x, axis.y, axis.z } };
        prim.radius = std::max(0.05f, effect.radius);
        prim.height = ResolveLevelEffectHeatHeightMeters(effect);
        return prim;
    }

    prim.axis = { { 0.0f, 0.0f, 0.0f } };
    prim.radius = std::max(0.05f, effect.radius);
    prim.height = std::max(0.05f, effect.height);
    return prim;
}

inline void BuildRuntimeTablesFromLevelEffects(const std::vector<LevelEffect> &effects,
                                               std::vector<CustomEmitter> &outEmitters,
                                               std::vector<SuppressionZone> &outZones,
                                               uint32_t (*clusterAtMeters)(const float posMeters[3], void *user) = nullptr,
                                               void *user = nullptr)
{
    outEmitters.clear();
    outZones.clear();
    for (size_t i = 0; i < effects.size(); ++i)
    {
        const LevelEffect &e = effects[i];
        if (e.shape != LevelEffectShape::SpriteEmitter)
        {
            continue;
        }
        const float posMeters[3] = {
            e.origin[0] / kUnitsPerMeter,
            e.origin[1] / kUnitsPerMeter,
            e.origin[2] / kUnitsPerMeter,
        };
        const uint32_t cluster = clusterAtMeters ? clusterAtMeters(posMeters, user) : 0u;
        if (e.enabled && (e.smoke.enabled || e.AnyGpuLayerEnabled()))
        {
            CustomEmitter ce;
            ce.uniqueID = static_cast<uint64_t>(i + 1);
            ce.origin = { posMeters[0], posMeters[1], posMeters[2] };
            ce.direction = Normalized({ e.direction[0], e.direction[1], e.direction[2] });
            ce.cluster = cluster;
            ce.enabled = true;
            ce.syncToSource = e.syncToSource;
            ce.suppressRadius = e.suppressRadius;
            ce.spriteFilter = Normalize(e.spriteFilter.c_str());
            ce.hideClassicParticles = e.hideSprites;
            ce.sizeScale = std::max(0.05f, e.sizeScale);
            ce.effect.smoke = ToSmokeLayer(e.smoke);
            ce.effect.gpu = ToGpuLayer(e.gpu);
            ce.effect.extraGpu.reserve(e.extraGpuLayers.size());
            const bool useVf = e.gpu.curl;
            auto syncVfBit = [useVf](uint32_t &flags) {
                flags = useVf ? (flags | QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT)
                              : (flags & ~QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT);
            };
            syncVfBit(ce.effect.gpu.burst.flags);
            for (const GpuEmitterSpec &extra : e.extraGpuLayers)
            {
                GpuLayer layer = ToGpuLayer(extra);
                syncVfBit(layer.burst.flags);
                ce.effect.extraGpu.push_back(layer);
            }
            outEmitters.push_back(std::move(ce));
        }
        if (e.enabled && e.hideSprites && e.suppressRadius > 0.0f)
        {
            SuppressionZone zone;
            zone.origin = { posMeters[0], posMeters[1], posMeters[2] };
            zone.radius = e.suppressRadius;
            zone.spriteFilter = Normalize(e.spriteFilter.c_str());
            zone.keepSpriteLight = e.keepSpriteLight;
            zone.enabled = true;
            outZones.push_back(std::move(zone));
        }
    }
}

namespace detail
{

inline bool ApplyFloatField(std::string_view key, std::string_view value, LevelEffect &effect)
{
    struct Rule
    {
        const char *key;
        float LevelEffect::*member;
        float minVal;
        float maxVal;
    };
    static constexpr Rule kRules[] = {
        { "edge_feather", &LevelEffect::radius, 0.0f, 25.0f },
        { "radius", &LevelEffect::radius, 0.0f, 25.0f },
        { "height", &LevelEffect::height, 0.0f, 25.0f },
        { "strength", &LevelEffect::strength, 0.0f, 8.0f },
        { "frequency", &LevelEffect::frequency, 0.05f, 20.0f },
        { "speed", &LevelEffect::speed, 0.0f, 20.0f },
        { "dispersion", &LevelEffect::dispersion, 0.0f, 4.0f },
        { "size_scale", &LevelEffect::sizeScale, 0.05f, 10.0f },
        { "suppress_radius", &LevelEffect::suppressRadius, 0.0f, 50.0f },
    };
    for (const Rule &r : kRules)
    {
        if (key == r.key)
        {
            float &field = effect.*(r.member);
            field = std::clamp(FloatOf(value, field), r.minVal, r.maxVal);
            return true;
        }
    }
    return false;
}

inline bool ApplySmokeFloatField(std::string_view key, std::string_view value, SmokeEmitterSpec &smoke)
{
    struct Rule
    {
        const char *key;
        float SmokeEmitterSpec::*member;
        float minVal;
        float maxVal;
    };
    static constexpr Rule kRules[] = {
        { "smoke_alpha", &SmokeEmitterSpec::alpha, 0.0f, 4.0f },
        { "smoke_density", &SmokeEmitterSpec::density, 0.0f, 20.0f },
        { "smoke_size_start", &SmokeEmitterSpec::sizeStart, 0.01f, 20.0f },
        { "smoke_size_end", &SmokeEmitterSpec::sizeEnd, 0.01f, 20.0f },
        { "smoke_speed_min", &SmokeEmitterSpec::speedMin, 0.0f, 50.0f },
        { "smoke_speed_max", &SmokeEmitterSpec::speedMax, 0.0f, 50.0f },
        { "smoke_cone_half_angle", &SmokeEmitterSpec::coneHalfAngle, 0.0f, 3.1416f },
        { "smoke_lifetime_min", &SmokeEmitterSpec::lifetimeMin, 0.05f, 30.0f },
        { "smoke_lifetime_max", &SmokeEmitterSpec::lifetimeMax, 0.05f, 30.0f },
        { "smoke_drag", &SmokeEmitterSpec::drag, 0.0f, 20.0f },
        { "smoke_buoyancy", &SmokeEmitterSpec::buoyancy, -20.0f, 20.0f },
        { "smoke_spawn_rate", &SmokeEmitterSpec::spawnRate, 0.0f, 500.0f },
        { "smoke_origin_jitter", &SmokeEmitterSpec::originJitter, 0.0f, 10.0f },
    };
    for (const Rule &r : kRules)
    {
        if (key == r.key)
        {
            float &field = smoke.*(r.member);
            field = std::clamp(FloatOf(value, field), r.minVal, r.maxVal);
            return true;
        }
    }
    return false;
}

inline bool ApplyGpuFloatField(std::string_view key, std::string_view value, GpuEmitterSpec &gpu)
{
    struct Rule
    {
        const char *key;
        float GpuEmitterSpec::*member;
        float minVal;
        float maxVal;
    };
    static constexpr Rule kRules[] = {
        { "gpu_spawn_rate", &GpuEmitterSpec::spawnRate, 0.0f, 5000.0f },
        { "gpu_cone_half_angle", &GpuEmitterSpec::coneHalfAngle, 0.0f, 3.1416f },
        { "gpu_origin_jitter", &GpuEmitterSpec::originJitter, 0.0f, 10.0f },
        { "gpu_speed_min", &GpuEmitterSpec::speedMin, 0.0f, 100.0f },
        { "gpu_speed_max", &GpuEmitterSpec::speedMax, 0.0f, 100.0f },
        { "gpu_size_start_min", &GpuEmitterSpec::sizeStartMin, 0.001f, 5.0f },
        { "gpu_size_start_max", &GpuEmitterSpec::sizeStartMax, 0.001f, 5.0f },
        { "gpu_size_end_scale", &GpuEmitterSpec::sizeEndScale, 0.0f, 10.0f },
        { "gpu_emission", &GpuEmitterSpec::emission, 0.0f, 200.0f },
        { "gpu_core_whiteness", &GpuEmitterSpec::coreWhiteness, 0.0f, 1.0f },
        { "gpu_velocity_stretch", &GpuEmitterSpec::velocityStretch, 0.0f, 2.0f },
        { "gpu_lifetime_min", &GpuEmitterSpec::lifetimeMin, 0.02f, 30.0f },
        { "gpu_lifetime_max", &GpuEmitterSpec::lifetimeMax, 0.02f, 30.0f },
        { "gpu_gravity_scale", &GpuEmitterSpec::gravityScale, -10.0f, 10.0f },
        { "gpu_drag", &GpuEmitterSpec::drag, 0.0f, 20.0f },
        { "gpu_restitution", &GpuEmitterSpec::restitution, 0.0f, 1.0f },
        { "gpu_friction", &GpuEmitterSpec::friction, 0.0f, 2.0f },
        { "gpu_curl_intensity", &GpuEmitterSpec::curlIntensity, 0.0f, 50.0f },
        { "gpu_curl_max_speed", &GpuEmitterSpec::curlMaxSpeed, 0.0f, 50.0f },
        { "gpu_curl_frequency", &GpuEmitterSpec::curlFrequency, 0.05f, 20.0f },
        { "gpu_curl_scroll_speed", &GpuEmitterSpec::curlScrollSpeed, 0.0f, 20.0f },
        { "gpu_curl_radius", &GpuEmitterSpec::curlRadius, 0.05f, 25.0f },
    };
    for (const Rule &r : kRules)
    {
        if (key == r.key)
        {
            float &field = gpu.*(r.member);
            field = std::clamp(FloatOf(value, field), r.minVal, r.maxVal);
            return true;
        }
    }
    return false;
}

inline bool ApplyLevelEffectVectorField(std::string_view key, std::string_view value, LevelEffect &effect)
{
    if (key == "origin")
    {
        ParseVec3(value, effect.origin);
        return true;
    }
    if (key == "size")
    {
        if (ParseVec3(value, effect.size))
        {
            for (float &extent : effect.size)
            {
                extent = std::clamp(extent, 0.05f, 100.0f);
            }
        }
        return true;
    }
    if (key == "direction" || key == "dir")
    {
        ParseVec3(value, effect.direction);
        return true;
    }
    if (key == "smoke_color")
    {
        ParseVec3(value, effect.smoke.color);
        return true;
    }
    if (key == "smoke_noise")
    {
        ParseVec4(value, effect.smoke.noise);
        return true;
    }
    if (key == "smoke_look")
    {
        ParseVec4(value, effect.smoke.look);
        return true;
    }
    if (key == "gpu_color_start")
    {
        ParseVec4(value, effect.gpu.colorStart);
        return true;
    }
    if (key == "gpu_color_end")
    {
        ParseVec4(value, effect.gpu.colorEnd);
        return true;
    }
    return false;
}

inline bool ApplyLevelEffectBoolOrMetaField(std::string_view key, std::string_view value, LevelEffect &effect)
{
    if (key == "name")
    {
        effect.name = TextOf(value);
        return true;
    }
    if (key == "group")
    {
        effect.group = TextOf(value);
        return true;
    }
    if (key == "sprite_filter")
    {
        effect.spriteFilter = TextOf(value);
        return true;
    }
    if (key == "enabled")
    {
        effect.enabled = BoolOf(value, effect.enabled);
        return true;
    }
    if (key == "hide_sprites")
    {
        effect.hideSprites = BoolOf(value, effect.hideSprites);
        return true;
    }
    if (key == "sync_to_source")
    {
        effect.syncToSource = BoolOf(value, effect.syncToSource);
        return true;
    }
    if (key == "keep_sprite_light")
    {
        effect.keepSpriteLight = BoolOf(value, effect.keepSpriteLight);
        return true;
    }
    if (key == "heat_haze")
    {
        effect.heatHaze = BoolOf(value, effect.heatHaze);
        return true;
    }
    if (key == "smoke_enabled")
    {
        effect.smoke.enabled = BoolOf(value, effect.smoke.enabled);
        return true;
    }
    if (key == "gpu_enabled")
    {
        effect.gpu.enabled = BoolOf(value, effect.gpu.enabled);
        return true;
    }
    if (key == "gpu_curl")
    {
        effect.gpu.curl = BoolOf(value, effect.gpu.curl);
        return true;
    }
    if (key == "gpu_render_mode")
    {
        effect.gpu.renderMode = RenderModeFromName(value, effect.gpu.renderMode);
        return true;
    }
    if (key == "gpu_flags")
    {
        effect.gpu.flags = UIntOf(value, effect.gpu.flags);
        return true;
    }
    return false;
}

inline void RenderSmokeLayerFields(const SmokeEmitterSpec &sm, const std::string &field, bool writeBodyAlways,
                                   std::string &text)
{
    text += field + "smoke_enabled: " + (sm.enabled ? "true\n" : "false\n");
    if (!sm.enabled && !writeBodyAlways)
    {
        return;
    }
    text += field + "smoke_color: " + FormatVec3(sm.color) + "\n";
    text += field + "smoke_alpha: " + FormatFloat(sm.alpha) + "\n";
    text += field + "smoke_density: " + FormatFloat(sm.density) + "\n";
    text += field + "smoke_size_start: " + FormatFloat(sm.sizeStart) + "\n";
    text += field + "smoke_size_end: " + FormatFloat(sm.sizeEnd) + "\n";
    text += field + "smoke_speed_min: " + FormatFloat(sm.speedMin) + "\n";
    text += field + "smoke_speed_max: " + FormatFloat(sm.speedMax) + "\n";
    text += field + "smoke_cone_half_angle: " + FormatFloat(sm.coneHalfAngle) + "\n";
    text += field + "smoke_lifetime_min: " + FormatFloat(sm.lifetimeMin) + "\n";
    text += field + "smoke_lifetime_max: " + FormatFloat(sm.lifetimeMax) + "\n";
    text += field + "smoke_drag: " + FormatFloat(sm.drag) + "\n";
    text += field + "smoke_buoyancy: " + FormatFloat(sm.buoyancy) + "\n";
    text += field + "smoke_spawn_rate: " + FormatFloat(sm.spawnRate) + "\n";
    text += field + "smoke_origin_jitter: " + FormatFloat(sm.originJitter) + "\n";
    text += field + "smoke_noise: " + FormatVec4(sm.noise) + "\n";
    text += field + "smoke_look: " + FormatVec4(sm.look) + "\n";
}

inline void RenderSingleGpuLayerFields(const GpuEmitterSpec &gpu, const std::string &prefix,
                                       const std::string &field, bool writeBodyAlways, bool writeCurl,
                                       std::string &text)
{
    text += field + prefix + "enabled: " + (gpu.enabled ? "true\n" : "false\n");
    if (!gpu.enabled && !writeBodyAlways)
    {
        return;
    }
    text += field + prefix + "spawn_rate: " + FormatFloat(gpu.spawnRate) + "\n";
    text += field + prefix + "render_mode: " + RenderModeKeyName(gpu.renderMode) + "\n";
    text += field + prefix + "flags: " + std::to_string(gpu.flags) + "\n";
    text += field + prefix + "color_start: " + FormatVec4(gpu.colorStart) + "\n";
    text += field + prefix + "color_end: " + FormatVec4(gpu.colorEnd) + "\n";
    text += field + prefix + "cone_half_angle: " + FormatFloat(gpu.coneHalfAngle) + "\n";
    text += field + prefix + "origin_jitter: " + FormatFloat(gpu.originJitter) + "\n";
    text += field + prefix + "speed_min: " + FormatFloat(gpu.speedMin) + "\n";
    text += field + prefix + "speed_max: " + FormatFloat(gpu.speedMax) + "\n";
    text += field + prefix + "size_start_min: " + FormatFloat(gpu.sizeStartMin) + "\n";
    text += field + prefix + "size_start_max: " + FormatFloat(gpu.sizeStartMax) + "\n";
    text += field + prefix + "size_end_scale: " + FormatFloat(gpu.sizeEndScale) + "\n";
    text += field + prefix + "emission: " + FormatFloat(gpu.emission) + "\n";
    if (std::fabs(gpu.coreWhiteness - 1.0f) > 1e-4f)
    {
        text += field + prefix + "core_whiteness: " + FormatFloat(gpu.coreWhiteness) + "\n";
    }
    text += field + prefix + "velocity_stretch: " + FormatFloat(gpu.velocityStretch) + "\n";
    text += field + prefix + "lifetime_min: " + FormatFloat(gpu.lifetimeMin) + "\n";
    text += field + prefix + "lifetime_max: " + FormatFloat(gpu.lifetimeMax) + "\n";
    text += field + prefix + "gravity_scale: " + FormatFloat(gpu.gravityScale) + "\n";
    text += field + prefix + "drag: " + FormatFloat(gpu.drag) + "\n";
    text += field + prefix + "restitution: " + FormatFloat(gpu.restitution) + "\n";
    text += field + prefix + "friction: " + FormatFloat(gpu.friction) + "\n";
    if (!writeCurl)
    {
        return;
    }
    text += field + prefix + "curl: " + (gpu.curl ? "true\n" : "false\n");
    if (gpu.curl)
    {
        text += field + prefix + "curl_intensity: " + FormatFloat(gpu.curlIntensity) + "\n";
        text += field + prefix + "curl_max_speed: " + FormatFloat(gpu.curlMaxSpeed) + "\n";
        text += field + prefix + "curl_frequency: " + FormatFloat(gpu.curlFrequency) + "\n";
        text += field + prefix + "curl_scroll_speed: " + FormatFloat(gpu.curlScrollSpeed) + "\n";
        text += field + prefix + "curl_radius: " + FormatFloat(gpu.curlRadius) + "\n";
    }
}

inline void RenderSpriteEmitterFields(const LevelEffect &effect, const std::string &field, std::string &text)
{
    text += field + "direction: " + FormatVec3(effect.direction) + "\n";
    if (std::fabs(effect.sizeScale - 1.0f) > 1e-4f)
    {
        text += field + "size_scale: " + FormatFloat(effect.sizeScale) + "\n";
    }
    text += field + "preset: " + PresetKeyName(effect.preset) + "\n";
    text += field + "hide_sprites: " + (effect.hideSprites ? "true\n" : "false\n");
    text += field + "sync_to_source: " + (effect.syncToSource ? "true\n" : "false\n");
    text += field + "suppress_radius: " + FormatFloat(effect.suppressRadius) + "\n";
    if (!effect.spriteFilter.empty())
    {
        text += field + "sprite_filter: " + effect.spriteFilter + "\n";
    }
    text += field + "keep_sprite_light: " + (effect.keepSpriteLight ? "true\n" : "false\n");
    if (effect.heatHaze)
    {
        text += field + "heat_haze: true\n";
        text += field + "radius: " + FormatFloat(effect.radius) + "\n";
        text += field + "height: " + FormatFloat(effect.height) + "\n";
        text += field + "strength: " + FormatFloat(effect.strength) + "\n";
        text += field + "frequency: " + FormatFloat(effect.frequency) + "\n";
        text += field + "speed: " + FormatFloat(effect.speed) + "\n";
        text += field + "dispersion: " + FormatFloat(effect.dispersion) + "\n";
    }

    const bool forceWriteGpu = (effect.preset == PresetId::None) || !effect.extraGpuLayers.empty();
    RenderSmokeLayerFields(effect.smoke, field, effect.preset == PresetId::None, text);
    if (!effect.extraGpuLayers.empty())
    {
        text += field + "gpu_layer_count: " + std::to_string(effect.GpuLayerCount()) + "\n";
    }
    RenderSingleGpuLayerFields(effect.gpu, "gpu_", field, forceWriteGpu, true, text);
    for (size_t li = 0; li < effect.extraGpuLayers.size(); ++li)
    {
        const std::string prefix = "gpu" + std::to_string(li + 2u) + "_";
        RenderSingleGpuLayerFields(effect.extraGpuLayers[li], prefix, field, true, false, text);
    }
}

inline bool ParseIndexedGpuKey(std::string_view key, size_t &outLayerIdx, std::string &outSubKey)
{
    if (key.size() < 6 || key.compare(0, 3, "gpu") != 0 || key[3] < '0' || key[3] > '9')
    {
        return false;
    }
    size_t pos = 3;
    size_t num = 0;
    while (pos < key.size() && key[pos] >= '0' && key[pos] <= '9')
    {
        num = num * 10u + static_cast<size_t>(key[pos] - '0');
        ++pos;
    }
    if (num < 2u || num > 16u || pos >= key.size() || key[pos] != '_')
    {
        return false;
    }
    outLayerIdx = num - 1u;
    outSubKey = "gpu_" + std::string(key.substr(pos + 1u));
    return true;
}

inline bool ApplySingleGpuLayerField(std::string_view key, std::string_view value, GpuEmitterSpec &gpu)
{
    if (key == "gpu_enabled")
    {
        gpu.enabled = BoolOf(value, gpu.enabled);
        return true;
    }
    if (key == "gpu_render_mode")
    {
        gpu.renderMode = RenderModeFromName(value, gpu.renderMode);
        return true;
    }
    if (key == "gpu_flags")
    {
        gpu.flags = UIntOf(value, gpu.flags);
        return true;
    }
    if (key == "gpu_color_start")
    {
        ParseVec4(value, gpu.colorStart);
        return true;
    }
    if (key == "gpu_color_end")
    {
        ParseVec4(value, gpu.colorEnd);
        return true;
    }
    return ApplyGpuFloatField(key, value, gpu);
}

} // namespace detail

inline bool ApplyLevelEffectField(std::string_view key, std::string_view value, LevelEffect &effect)
{
    if (key == "shape")
    {
        effect.shape = ShapeFromName(value);
        if (effect.shape == LevelEffectShape::SpriteEmitter)
        {
            if (effect.radius <= 0.0f)
            {
                effect.radius = 0.75f;
            }
            if (effect.height <= 0.0f)
            {
                effect.height = 2.0f;
            }
        }
        return true;
    }
    if (key == "preset")
    {
        ApplyPresetToLevelEffect(effect, PresetFromName(value));
        return true;
    }
    if (key == "gpu_layer_count")
    {
        const uint32_t count = std::clamp(detail::UIntOf(value, 1u), 1u, 16u);
        effect.extraGpuLayers.resize(count - 1u);
        return true;
    }
    size_t layerIdx = 0;
    std::string subKey;
    if (detail::ParseIndexedGpuKey(key, layerIdx, subKey))
    {
        if (effect.extraGpuLayers.size() < layerIdx)
        {
            effect.extraGpuLayers.resize(layerIdx);
        }
        return detail::ApplySingleGpuLayerField(subKey, value, effect.extraGpuLayers[layerIdx - 1u]);
    }
    return detail::ApplyLevelEffectBoolOrMetaField(key, value, effect) ||
           detail::ApplyLevelEffectVectorField(key, value, effect) ||
           detail::ApplyFloatField(key, value, effect) ||
           detail::ApplySmokeFloatField(key, value, effect.smoke) ||
           detail::ApplyGpuFloatField(key, value, effect.gpu);
}

// Applies parsed entry fields in two passes so `shape` and `preset` seed defaults before
// field overrides regardless of key order in hand-written YAML.
inline void ApplyParsedEffectFields(const std::vector<ParsedEffectField> &fields,
                                    LevelEffect &effect,
                                    std::vector<std::string> *outExtra = nullptr)
{
    bool hasPreset = false;
    bool hasSyncToSource = false;
    for (const ParsedEffectField &f : fields)
    {
        if (f.key == "shape")
        {
            effect.shape = ShapeFromName(f.value);
        }
        else if (f.key == "preset")
        {
            hasPreset = true;
            effect.preset = PresetFromName(f.value);
        }
        else if (f.key == "sync_to_source")
        {
            hasSyncToSource = true;
        }
    }
    if (effect.shape == LevelEffectShape::SpriteEmitter)
    {
        effect.radius = 0.75f;
        effect.height = 2.0f;
        effect.strength = 0.45f;
        ApplyPresetToLevelEffect(effect, hasPreset ? effect.preset : PresetId::SteamJet);
    }
    for (const ParsedEffectField &f : fields)
    {
        if (f.key == "shape" || f.key == "preset")
        {
            continue;
        }
        if (!ApplyLevelEffectField(f.key, f.value, effect) && outExtra)
        {
            outExtra->push_back(std::string(detail::StripLineEnd(f.rawLine)));
        }
    }
    if (effect.shape == LevelEffectShape::SpriteEmitter && !hasSyncToSource)
    {
        effect.syncToSource = effect.hideSprites;
    }
    if (effect.shape == LevelEffectShape::HeatCylinder)
    {
        effect.height = std::max(0.05f, effect.height);
    }
}

inline std::string RenderLevelEffectEntry(const LevelEffect &effect,
                                          const std::vector<std::string> &extra,
                                          size_t childIndent)
{
    const std::string head(childIndent + 2, ' ');
    const std::string field(childIndent + 4, ' ');
    std::string text;

    text += head + "- shape: " + ShapeKeyName(effect.shape) + "\n";
    if (!effect.name.empty())
    {
        text += field + "name: " + effect.name + "\n";
    }
    if (!effect.group.empty())
    {
        text += field + "group: " + effect.group + "\n";
    }
    text += field + "origin: " + detail::FormatVec3(effect.origin) + "\n";
    if (effect.shape == LevelEffectShape::HeatBox)
    {
        text += field + "size: " + detail::FormatVec3(effect.size) + "\n";
        if (effect.radius > 0.0f)
        {
            text += field + "edge_feather: " + detail::FormatFloat(effect.radius) + "\n";
        }
    }
    else if (effect.shape == LevelEffectShape::HeatCylinder)
    {
        text += field + "radius: " + detail::FormatFloat(effect.radius) + "\n";
        text += field + "height: " + detail::FormatFloat(effect.height) + "\n";
    }
    else
    {
        detail::RenderSpriteEmitterFields(effect, field, text);
    }

    if (effect.shape != LevelEffectShape::SpriteEmitter)
    {
        text += field + "strength: " + detail::FormatFloat(effect.strength) + "\n";
        text += field + "frequency: " + detail::FormatFloat(effect.frequency) + "\n";
        text += field + "speed: " + detail::FormatFloat(effect.speed) + "\n";
        text += field + "dispersion: " + detail::FormatFloat(effect.dispersion) + "\n";
    }
    if (!effect.enabled)
    {
        text += field + "enabled: false\n";
    }
    for (const std::string &line : extra)
    {
        text += line + "\n";
    }
    return text;
}

// ---- group editing & settings clipboard ----

// How effects are grouped for group editing (the Effects counterpart of the Light Editor's
// per-class `group_edit`). Heat boxes and cylinders always group by shape.
enum class LevelEffectGroupMode : uint8_t
{
    SameGroup = 0,  // explicit `group` tag (case-insensitive), falling back to non-empty `sprite_filter`
    SameSprite = 1, // non-empty `sprite_filter` only (empty never matches empty)
    SamePreset = 2, // same `preset`
    SameShape = 3,  // every effect of the same shape (all FX emitters)
};

inline std::string LevelEffectGroupKey(const LevelEffect &e)
{
    const std::string g = detail::Lowercase(detail::TextOf(e.group));
    if (!g.empty())
    {
        return g;
    }
    const std::string spr = Normalize(e.spriteFilter.c_str());
    if (!spr.empty())
    {
        return "spr:" + spr;
    }
    return {};
}

inline bool LevelEffectsShareGroup(const LevelEffect &a, const LevelEffect &b, LevelEffectGroupMode mode)
{
    if (&a == &b)
    {
        return true;
    }
    if (a.shape != b.shape)
    {
        return false;
    }
    if (a.shape != LevelEffectShape::SpriteEmitter || mode == LevelEffectGroupMode::SameShape)
    {
        return true;
    }
    if (mode == LevelEffectGroupMode::SamePreset)
    {
        return a.preset == b.preset;
    }
    if (mode == LevelEffectGroupMode::SameSprite)
    {
        const std::string sa = Normalize(a.spriteFilter.c_str());
        const std::string sb = Normalize(b.spriteFilter.c_str());
        return !sa.empty() && sa == sb;
    }
    const std::string ga = LevelEffectGroupKey(a);
    const std::string gb = LevelEffectGroupKey(b);
    return !ga.empty() && ga == gb;
}

// Pastes every setting of `src` onto `dst` while keeping what belongs to the instance itself:
// its name, group, position, direction, sprite filter and enabled state.
inline void CopyLevelEffectSettings(LevelEffect &dst, const LevelEffect &src)
{
    LevelEffect out = src;
    out.name = dst.name;
    out.group = dst.group;
    std::memcpy(out.origin, dst.origin, sizeof(out.origin));
    std::memcpy(out.direction, dst.direction, sizeof(out.direction));
    out.spriteFilter = dst.spriteFilter;
    out.enabled = dst.enabled;
    dst = std::move(out);
}

// The keys an edit changed, as `key: value` pairs of the YAML form. Applying them to a group peer
// changes exactly what the user edited and leaves the peer's other settings alone.
using LevelEffectFieldDelta = std::vector<std::pair<std::string, std::string>>;

namespace detail
{

inline void CollectEntryFields(const LevelEffect &effect, LevelEffectFieldDelta &out)
{
    out.clear();
    const std::string text = RenderLevelEffectEntry(effect, {}, 0u);
    size_t pos = 0;
    while (pos < text.size())
    {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos)
        {
            nl = text.size();
        }
        std::string_view line = Trim(std::string_view(text).substr(pos, nl - pos));
        pos = nl + 1;
        if (line.size() >= 2 && line[0] == '-' && IsSpace(line[1]))
        {
            line = Trim(line.substr(2));
        }
        const size_t colon = line.find(':');
        if (colon == std::string_view::npos || colon == 0)
        {
            continue;
        }
        out.emplace_back(std::string(Trim(line.substr(0, colon))), std::string(Trim(line.substr(colon + 1))));
    }
}

inline bool IsPerInstanceKey(std::string_view key)
{
    return key == "shape" || key == "name" || key == "group" || key == "origin" ||
           key == "direction" || key == "sprite_filter";
}

// The value a key stands for when the writer omits it (it only writes non-defaults for these).
inline const char *OmittedKeyDefault(std::string_view key)
{
    if (key == "size_scale")
    {
        return "1";
    }
    if (key == "heat_haze")
    {
        return "false";
    }
    if (key == "enabled")
    {
        return "true";
    }
    if (key == "edge_feather")
    {
        return "0";
    }
    if (key == "gpu_core_whiteness")
    {
        return "1";
    }
    if (key == "gpu_layer_count")
    {
        return "1";
    }
    size_t layerIdx = 0;
    std::string subKey;
    if (ParseIndexedGpuKey(key, layerIdx, subKey) && subKey == "gpu_core_whiteness")
    {
        return "1";
    }
    return nullptr;
}

inline const std::string *FindField(const LevelEffectFieldDelta &fields, const std::string &key)
{
    for (const auto &kv : fields)
    {
        if (kv.first == key)
        {
            return &kv.second;
        }
    }
    return nullptr;
}

} // namespace detail

inline LevelEffectFieldDelta ComputeLevelEffectDelta(const LevelEffect &before, const LevelEffect &after)
{
    LevelEffectFieldDelta beforeFields;
    LevelEffectFieldDelta afterFields;
    detail::CollectEntryFields(before, beforeFields);
    detail::CollectEntryFields(after, afterFields);

    LevelEffectFieldDelta delta;
    for (const auto &kv : afterFields)
    {
        if (detail::IsPerInstanceKey(kv.first))
        {
            continue;
        }
        const std::string *old = detail::FindField(beforeFields, kv.first);
        if (old == nullptr || *old != kv.second)
        {
            delta.push_back(kv);
        }
    }
    for (const auto &kv : beforeFields)
    {
        const char *def = detail::OmittedKeyDefault(kv.first);
        if (def != nullptr && detail::FindField(afterFields, kv.first) == nullptr)
        {
            delta.emplace_back(kv.first, def);
        }
    }
    // A preset resets both layers, so it has to land before the fields that refine it.
    std::stable_partition(delta.begin(), delta.end(),
                          [](const std::pair<std::string, std::string> &kv) { return kv.first == "preset"; });
    return delta;
}

inline void ApplyLevelEffectDelta(LevelEffect &effect, const LevelEffectFieldDelta &delta)
{
    for (const auto &kv : delta)
    {
        ApplyLevelEffectField(kv.first, kv.second, effect);
    }
}

namespace detail
{

inline void SplitLines(std::string_view text, std::vector<std::string_view> &outLines)
{
    outLines.clear();
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF)
    {
        text.remove_prefix(3);
    }
    size_t pos = 0;
    while (pos < text.size())
    {
        const size_t nl = text.find('\n', pos);
        if (nl == std::string_view::npos)
        {
            outLines.push_back(StripLineEnd(text.substr(pos)));
            break;
        }
        outLines.push_back(StripLineEnd(text.substr(pos, nl - pos)));
        pos = nl + 1;
    }
}

inline size_t MinSectionChildIndent(const std::vector<std::string_view> &lines, size_t first, size_t secEnd)
{
    size_t childIndent = 0;
    for (size_t k = first; k < secEnd; ++k)
    {
        if (KeyOf(lines[k]).empty())
        {
            continue;
        }
        const size_t ind = LeadingWhitespace(lines[k]);
        if (childIndent == 0 || ind < childIndent)
        {
            childIndent = ind;
        }
    }
    return childIndent == 0 ? 2 : childIndent;
}

inline bool FindEffectsSubBlock(const std::vector<std::string_view> &lines, size_t first, size_t secEnd,
                                size_t childIndent, size_t &outFirst, size_t &outLast)
{
    for (size_t k = first; k < secEnd; ++k)
    {
        if (Lowercase(KeyOf(lines[k])) != "effects" || LeadingWhitespace(lines[k]) != childIndent)
        {
            continue;
        }
        outFirst = k + 1;
        outLast = outFirst;
        while (outLast < secEnd && IsBodyLine(lines[outLast]))
        {
            if (LeadingWhitespace(lines[outLast]) <= childIndent && !KeyOf(lines[outLast]).empty())
            {
                break;
            }
            ++outLast;
        }
        return true;
    }
    return false;
}

inline bool FindEffectsBlockRange(const std::vector<std::string_view> &lines, const std::string &targetLevel,
                                  size_t &outFirst, size_t &outLast)
{
    for (size_t i = 0; i < lines.size(); ++i)
    {
        const std::string topKey = TopLevelKeyOf(lines[i]);
        if (topKey.empty() || LevelKeyOf(topKey) != targetLevel)
        {
            continue;
        }
        size_t secEnd = i + 1;
        while (secEnd < lines.size() && IsBodyLine(lines[secEnd]))
        {
            ++secEnd;
        }
        const size_t childIndent = MinSectionChildIndent(lines, i + 1, secEnd);
        if (FindEffectsSubBlock(lines, i + 1, secEnd, childIndent, outFirst, outLast))
        {
            return true;
        }
    }
    return false;
}

} // namespace detail

inline bool ParseLevelEffectsYaml(std::string_view yamlText, std::string_view levelName,
                                  std::vector<LevelEffect> &outEffects, bool *outHasBlock = nullptr)
{
    outEffects.clear();
    if (outHasBlock)
    {
        *outHasBlock = false;
    }
    const std::string target = detail::LevelKeyOf(levelName);
    if (target.empty())
    {
        return false;
    }
    std::vector<std::string_view> lines;
    detail::SplitLines(yamlText, lines);
    size_t first = 0;
    size_t last = 0;
    if (!detail::FindEffectsBlockRange(lines, target, first, last))
    {
        return false;
    }
    if (outHasBlock)
    {
        *outHasBlock = true;
    }

    size_t i = first;
    while (i < last)
    {
        const std::string_view headLine = lines[i];
        const std::string firstKey = detail::Lowercase(detail::ItemKeyOf(headLine));
        if (firstKey.empty())
        {
            ++i;
            continue;
        }
        std::vector<ParsedEffectField> fields;
        fields.push_back({ firstKey, detail::ValueOf(headLine), headLine });
        const size_t indent = detail::LeadingWhitespace(headLine);
        ++i;
        while (i < last)
        {
            const std::string_view line = lines[i];
            if (!detail::ItemKeyOf(line).empty() || !detail::IsBodyLine(line))
            {
                break;
            }
            if (detail::LeadingWhitespace(line) <= indent && !detail::KeyOf(line).empty())
            {
                break;
            }
            const std::string key = detail::Lowercase(detail::KeyOf(line));
            if (!key.empty())
            {
                fields.push_back({ key, detail::ValueOf(line), line });
            }
            ++i;
        }
        LevelEffect effect;
        ApplyParsedEffectFields(fields, effect);
        outEffects.push_back(std::move(effect));
    }
    return true;
}

} // namespace qray::fx

#endif // QRAY_LEVEL_EFFECTS_H
