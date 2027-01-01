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

// entity_effects.h -- shared Entity/Projectile/Event FX schema, built-in and
// user-editable recipes, qray.effects.yaml / qray.fx_recipes.yaml parser and
// serializer, lock-free matcher, simulation runtime, and live hot-reload.
// Header-only C++20 without external YAML dependencies.

#ifndef QRAY_ENTITY_EFFECTS_H
#define QRAY_ENTITY_EFFECTS_H

#include <qray/level_effects.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace qray::fx
{

inline constexpr uint64_t kEntityFxEmitterBaseUniqueId = 0x6900000000000000ull;
inline constexpr uint64_t kEntityFxLightBaseUniqueId = 0x6800000000000000ull;
inline constexpr uint32_t kEntityFxMaxSmokePuffs = 2048u;
inline constexpr uint32_t kEntityFxMaxGpuEmitters = 128u;
inline constexpr uint32_t kEntityFxMaxDistortions = 64u;
inline constexpr uint32_t kEntityFxMaxLightFlashes = 96u;

enum class EffectBindingSection : uint8_t
{
    EntityFx = 0,
    EventBinding = 1,
};

enum class EffectMatchType : uint8_t
{
    Classname = 0,
    Model = 1,
    ParticleDecl = 2,
    Event = 3,
};

enum class EffectSlotType : uint8_t
{
    GpuParticles = 0,
    VolumetricSmoke = 1,
    Distortion = 2,
    LightFlash = 3,
};

enum class EffectSlotTrigger : uint8_t
{
    Continuous = 0,
    TrailDistance = 1,
    OnSpawn = 2,
    OnImpact = 3,
    OnDeath = 4,
};

enum class EffectOffsetSpace : uint8_t
{
    Local = 0,
    World = 1,
};

enum class EffectDirectionMode : uint8_t
{
    Local = 0,
    Velocity = 1,
    ReverseVelocity = 2,
    SurfaceNormal = 3,
    World = 4,
};

enum class EffectDistortionType : uint8_t
{
    HeatHaze = 0,
    Shockwave = 1,
    Vortex = 2,
    HeatBox = 3,
};

struct GpuParticleSlotSpec
{
    GpuEmitterSpec emitter;
    uint32_t       burstCount = 24u;
    float          emitPerMeter = 0.0f;
    float          inheritVelocity = 0.0f;
    float          spinSpeed = 0.0f;
    std::string    texture;

    bool operator==(const GpuParticleSlotSpec &) const = default;
};

struct SmokeSlotSpec
{
    SmokeEmitterSpec emitter;
    float            burstCount = 10.0f;
    float            emitPerMeter = 0.0f;
    float            inheritVelocity = 0.0f;

    bool operator==(const SmokeSlotSpec &) const = default;
};

struct DistortionSlotSpec
{
    EffectDistortionType type = EffectDistortionType::HeatHaze;
    float                radius = 0.35f;
    float                radiusEnd = 0.35f;
    float                height = 0.75f;
    float                boxSize[3] = { 1.0f, 1.0f, 1.0f };
    float                strength = 0.65f;
    float                frequency = 1.6f;
    float                speed = 1.1f;
    float                dispersion = 0.16f;
    float                rimHighlight = 0.0f;
    float                fade = 1.0f;

    bool operator==(const DistortionSlotSpec &) const = default;
};

struct LightFlashSlotSpec
{
    float color[3] = { 1.0f, 0.72f, 0.35f };
    float intensity = 3.0f;
    float radius = 0.2f;
    bool  spot = false;
    float angleInnerDeg = 0.0f;
    float angleOuterDeg = 45.0f;
    float flickerAmplitude = 0.0f;
    float flickerFrequency = 12.0f;
    float decayPower = 2.0f;
    bool  lightShafts = false;
    float lightShaftsPower = 1.0f;
    float lightShaftsDistance = 0.0f;
    float lightShaftsFalloff = 1.0f;

    bool operator==(const LightFlashSlotSpec &) const = default;
};

struct EffectSlot
{
    std::string            name = "slot";
    EffectSlotType         type = EffectSlotType::GpuParticles;
    bool                   enabled = true;
    EffectSlotTrigger      trigger = EffectSlotTrigger::Continuous;
    std::string            attachTag;
    float                  offset[3] = {};
    EffectOffsetSpace      offsetSpace = EffectOffsetSpace::Local;
    float                  direction[3] = { 1.0f, 0.0f, 0.0f };
    EffectDirectionMode    directionMode = EffectDirectionMode::Local;
    float                  scale = 1.0f;
    float                  delay = 0.0f;
    float                  duration = 0.0f;
    PresetId               preset = PresetId::None;
    GpuParticleSlotSpec    gpu;
    SmokeSlotSpec          smoke;
    DistortionSlotSpec     distortion;
    LightFlashSlotSpec     light;
    std::vector<std::string> extraLines;

    bool operator==(const EffectSlot &) const = default;
};

struct EffectBinding
{
    std::string                    name;
    EffectBindingSection           section = EffectBindingSection::EntityFx;
    EffectMatchType                matchType = EffectMatchType::Classname;
    std::string                    match;
    std::string                    eventFilter;
    std::string                    previewModel;
    bool                           enabled = true;
    bool                           hideOriginal = false;
    bool                           keepOriginalLight = false;
    float                          scale = 1.0f;
    float                          originalColorScale = 1.0f;
    float                          originalEmissiveScale = 1.0f;
    float                          originalLightColorTint[3] = { 1.0f, 1.0f, 1.0f };
    float                          originalLightIntensityScale = 1.0f;
    float                          originalLightRadiusScale = 1.0f;
    std::vector<EffectSlot>        slots;
    std::vector<std::string>       extraLines;

    bool operator==(const EffectBinding &) const = default;
};

struct EntityEffectsDocument
{
    int                          version = 1;
    std::vector<EffectBinding>   bindings;

    bool operator==(const EntityEffectsDocument &) const = default;
};

struct EffectRecipe
{
    std::string             name;
    std::string             description;
    std::string             category = "General";
    std::vector<EffectSlot> slots;

    bool operator==(const EffectRecipe &) const = default;
};

struct EffectRecipeDocument
{
    int                       version = 1;
    std::vector<EffectRecipe> recipes;

    bool operator==(const EffectRecipeDocument &) const = default;
};

// ---- key name conversions ----

inline const char *BindingSectionKeyName(EffectBindingSection section)
{
    return section == EffectBindingSection::EventBinding ? "event_bindings" : "entity_fx";
}

inline EffectBindingSection BindingSectionFromName(std::string_view value)
{
    const std::string lower = detail::Lowercase(detail::TextOf(value));
    if (lower == "event_bindings" || lower == "events" || lower == "event")
    {
        return EffectBindingSection::EventBinding;
    }
    return EffectBindingSection::EntityFx;
}

inline const char *EffectMatchTypeKeyName(EffectMatchType type)
{
    switch (type)
    {
    case EffectMatchType::Model:
        return "model";
    case EffectMatchType::ParticleDecl:
        return "particle_decl";
    case EffectMatchType::Event:
        return "event";
    case EffectMatchType::Classname:
    default:
        return "classname";
    }
}

inline EffectMatchType EffectMatchTypeFromName(std::string_view value)
{
    const std::string lower = detail::Lowercase(detail::TextOf(value));
    if (lower == "model" || lower == "mdl")
    {
        return EffectMatchType::Model;
    }
    if (lower == "particle_decl" || lower == "particle" || lower == "decl" || lower == "prt")
    {
        return EffectMatchType::ParticleDecl;
    }
    if (lower == "event")
    {
        return EffectMatchType::Event;
    }
    return EffectMatchType::Classname;
}

inline const char *EffectSlotTypeKeyName(EffectSlotType type)
{
    switch (type)
    {
    case EffectSlotType::VolumetricSmoke:
        return "volumetric_smoke";
    case EffectSlotType::Distortion:
        return "distortion";
    case EffectSlotType::LightFlash:
        return "light_flash";
    case EffectSlotType::GpuParticles:
    default:
        return "gpu_particles";
    }
}

inline EffectSlotType EffectSlotTypeFromName(std::string_view value)
{
    const std::string lower = detail::Lowercase(detail::TextOf(value));
    if (lower == "volumetric_smoke" || lower == "smoke")
    {
        return EffectSlotType::VolumetricSmoke;
    }
    if (lower == "distortion" || lower == "heathaze" || lower == "heat_haze")
    {
        return EffectSlotType::Distortion;
    }
    if (lower == "light_flash" || lower == "light" || lower == "flash")
    {
        return EffectSlotType::LightFlash;
    }
    return EffectSlotType::GpuParticles;
}

inline const char *EffectSlotTriggerKeyName(EffectSlotTrigger trigger)
{
    switch (trigger)
    {
    case EffectSlotTrigger::TrailDistance:
        return "trail_distance";
    case EffectSlotTrigger::OnSpawn:
        return "on_spawn";
    case EffectSlotTrigger::OnImpact:
        return "on_impact";
    case EffectSlotTrigger::OnDeath:
        return "on_death";
    case EffectSlotTrigger::Continuous:
    default:
        return "continuous";
    }
}

inline EffectSlotTrigger EffectSlotTriggerFromName(std::string_view value)
{
    const std::string lower = detail::Lowercase(detail::TextOf(value));
    if (lower == "trail_distance" || lower == "trail" || lower == "trailing")
    {
        return EffectSlotTrigger::TrailDistance;
    }
    if (lower == "on_spawn" || lower == "spawn" || lower == "oneshot")
    {
        return EffectSlotTrigger::OnSpawn;
    }
    if (lower == "on_impact" || lower == "impact")
    {
        return EffectSlotTrigger::OnImpact;
    }
    if (lower == "on_death" || lower == "death" || lower == "explode")
    {
        return EffectSlotTrigger::OnDeath;
    }
    return EffectSlotTrigger::Continuous;
}

inline const char *EffectOffsetSpaceKeyName(EffectOffsetSpace space)
{
    return space == EffectOffsetSpace::World ? "world" : "local";
}

inline EffectOffsetSpace EffectOffsetSpaceFromName(std::string_view value)
{
    return detail::Lowercase(detail::TextOf(value)) == "world" ? EffectOffsetSpace::World
                                                               : EffectOffsetSpace::Local;
}

inline const char *EffectDirectionModeKeyName(EffectDirectionMode mode)
{
    switch (mode)
    {
    case EffectDirectionMode::Velocity:
        return "velocity";
    case EffectDirectionMode::ReverseVelocity:
        return "reverse_velocity";
    case EffectDirectionMode::SurfaceNormal:
        return "surface_normal";
    case EffectDirectionMode::World:
        return "world";
    case EffectDirectionMode::Local:
    default:
        return "local";
    }
}

inline EffectDirectionMode EffectDirectionModeFromName(std::string_view value)
{
    const std::string lower = detail::Lowercase(detail::TextOf(value));
    if (lower == "velocity")
    {
        return EffectDirectionMode::Velocity;
    }
    if (lower == "reverse_velocity" || lower == "opposite_velocity" || lower == "trail")
    {
        return EffectDirectionMode::ReverseVelocity;
    }
    if (lower == "surface_normal" || lower == "normal")
    {
        return EffectDirectionMode::SurfaceNormal;
    }
    if (lower == "world")
    {
        return EffectDirectionMode::World;
    }
    return EffectDirectionMode::Local;
}

inline const char *EffectDistortionTypeKeyName(EffectDistortionType type)
{
    switch (type)
    {
    case EffectDistortionType::Shockwave:
        return "shockwave";
    case EffectDistortionType::Vortex:
        return "vortex";
    case EffectDistortionType::HeatBox:
        return "heat_box";
    case EffectDistortionType::HeatHaze:
    default:
        return "heat_haze";
    }
}

inline EffectDistortionType EffectDistortionTypeFromName(std::string_view value)
{
    const std::string lower = detail::Lowercase(detail::TextOf(value));
    if (lower == "shockwave" || lower == "shock")
    {
        return EffectDistortionType::Shockwave;
    }
    if (lower == "vortex")
    {
        return EffectDistortionType::Vortex;
    }
    if (lower == "heat_box" || lower == "box")
    {
        return EffectDistortionType::HeatBox;
    }
    return EffectDistortionType::HeatHaze;
}

inline QrDistortionType ToQrDistortionType(EffectDistortionType type)
{
    switch (type)
    {
    case EffectDistortionType::Shockwave:
        return QR_DISTORTION_TYPE_SHOCKWAVE;
    case EffectDistortionType::Vortex:
        return QR_DISTORTION_TYPE_VORTEX;
    case EffectDistortionType::HeatBox:
        return QR_DISTORTION_TYPE_HEAT_BOX;
    case EffectDistortionType::HeatHaze:
    default:
        return QR_DISTORTION_TYPE_HEAT_HAZE;
    }
}

// ---- matching & normalization ----

inline std::string NormalizeEffectMatchKey(std::string_view raw, bool keepExtension = true)
{
    std::string s = detail::Lowercase(detail::Trim(raw));
    std::string out;
    out.reserve(s.size());
    for (char c : s)
    {
        out.push_back(c == '\\' ? '/' : c);
    }
    while (out.size() >= 2 && out[0] == '.' && out[1] == '/')
    {
        out.erase(0, 2);
    }
    if (!keepExtension)
    {
        const size_t slash = out.find_last_of('/');
        const size_t dot = out.find_last_of('.');
        if (dot != std::string::npos && (slash == std::string::npos || dot > slash))
        {
            out.erase(dot);
        }
    }
    return out;
}

inline std::string BasenameOfNormalizedPath(std::string_view path)
{
    const size_t slash = path.find_last_of('/');
    return slash == std::string_view::npos ? std::string(path) : std::string(path.substr(slash + 1));
}

inline std::string StemOfNormalizedPath(std::string_view path)
{
    const std::string base = BasenameOfNormalizedPath(path);
    const size_t dot = base.find_last_of('.');
    return dot == std::string::npos ? base : base.substr(0, dot);
}

inline bool GlobMatch(std::string_view pattern, std::string_view text)
{
    size_t pi = 0;
    size_t ti = 0;
    size_t starPi = std::string_view::npos;
    size_t starTi = 0;

    while (ti < text.size())
    {
        if (pi < pattern.size() && (pattern[pi] == '?' || pattern[pi] == text[ti]))
        {
            ++pi;
            ++ti;
        }
        else if (pi < pattern.size() && pattern[pi] == '*')
        {
            starPi = pi++;
            starTi = ti;
        }
        else if (starPi != std::string_view::npos)
        {
            pi = starPi + 1;
            ti = ++starTi;
        }
        else
        {
            return false;
        }
    }
    while (pi < pattern.size() && pattern[pi] == '*')
    {
        ++pi;
    }
    return pi == pattern.size();
}

inline bool MatchEffectPattern(EffectMatchType type, std::string_view pattern,
                               std::string_view value)
{
    const std::string pat = NormalizeEffectMatchKey(pattern);
    const std::string val = NormalizeEffectMatchKey(value);
    if (pat.empty() || val.empty())
    {
        return false;
    }
    if (pat == val)
    {
        return true;
    }
    const std::string base = BasenameOfNormalizedPath(val);
    const std::string stem = StemOfNormalizedPath(val);
    if (type == EffectMatchType::Model || type == EffectMatchType::ParticleDecl)
    {
        if (pat == base || (type == EffectMatchType::Model && pat == stem))
        {
            return true;
        }
        if (pat.find('/') == std::string::npos &&
            (GlobMatch(pat, base) || (type == EffectMatchType::Model && GlobMatch(pat, stem))))
        {
            return true;
        }
    }
    return GlobMatch(pat, val);
}

inline bool MatchEventFilter(std::string_view filter, std::string_view eventTag)
{
    const std::string f = NormalizeEffectMatchKey(filter);
    if (f.empty())
    {
        return true;
    }
    const std::string e = NormalizeEffectMatchKey(eventTag);
    if (e.empty())
    {
        return true;
    }
    return GlobMatch(f, e);
}

// ---- slot defaults & presets ----

inline EffectSlot MakeDefaultEffectSlot(EffectSlotType type)
{
    EffectSlot slot;
    slot.type = type;
    slot.name = EffectSlotTypeKeyName(type);
    if (type == EffectSlotType::GpuParticles)
    {
        slot.gpu.emitter.enabled = true;
        slot.gpu.emitter.spawnRate = 40.0f;
        slot.gpu.emitter.renderMode = QR_GPU_PARTICLE_RENDER_SPARK;
        slot.gpu.emitter.flags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT |
                                 QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT |
                                 QR_GPU_PARTICLE_FLAG_ADDITIVE_BLEND_BIT;
        slot.gpu.emitter.coneHalfAngle = 0.55f;
        slot.gpu.emitter.speedMin = 1.0f;
        slot.gpu.emitter.speedMax = 3.5f;
        slot.gpu.emitter.lifetimeMin = 0.4f;
        slot.gpu.emitter.lifetimeMax = 1.0f;
        slot.gpu.burstCount = 24u;
    }
    else if (type == EffectSlotType::VolumetricSmoke)
    {
        slot.smoke.emitter.enabled = true;
        slot.smoke.emitter.alpha = 0.65f;
        slot.smoke.emitter.density = 1.3f;
        slot.smoke.emitter.sizeStart = 0.2f;
        slot.smoke.emitter.sizeEnd = 0.9f;
        slot.smoke.emitter.speedMin = 0.3f;
        slot.smoke.emitter.speedMax = 0.9f;
        slot.smoke.emitter.coneHalfAngle = 0.35f;
        slot.smoke.emitter.spawnRate = 18.0f;
        slot.smoke.burstCount = 10.0f;
    }
    else if (type == EffectSlotType::Distortion)
    {
        slot.distortion.type = EffectDistortionType::HeatHaze;
        slot.distortion.radius = 0.35f;
        slot.distortion.radiusEnd = 0.35f;
        slot.distortion.height = 0.75f;
        slot.distortion.strength = 0.65f;
    }
    else
    {
        slot.light.color[0] = 1.0f;
        slot.light.color[1] = 0.72f;
        slot.light.color[2] = 0.35f;
        slot.light.intensity = 3.0f;
        slot.light.radius = 0.2f;
    }
    return slot;
}

inline void ApplyPresetToEffectSlot(EffectSlot &slot, PresetId preset)
{
    slot.preset = preset;
    if (preset == PresetId::None)
    {
        return;
    }
    const EffectPreset builtIn = BuiltInPreset(preset);
    if (slot.type == EffectSlotType::VolumetricSmoke)
    {
        slot.smoke.emitter = FromSmokeLayer(builtIn.smoke);
        slot.smoke.emitter.enabled = true;
    }
    else if (slot.type == EffectSlotType::GpuParticles)
    {
        slot.gpu.emitter = FromGpuLayer(builtIn.gpu);
        slot.gpu.emitter.enabled = true;
    }
}

// ---- built-in recipes ----

inline EffectRecipe MakeRecipeFireballTrail()
{
    EffectRecipe r;
    r.name = "Fireball Trail";
    r.description = "Warm smoke trail, curling embers, heat shimmer and flickering glow light.";
    r.category = "Projectile";
    EffectSlot smoke = MakeDefaultEffectSlot(EffectSlotType::VolumetricSmoke);
    smoke.name = "fire_smoke";
    smoke.trigger = EffectSlotTrigger::TrailDistance;
    smoke.offset[0] = -0.10f;
    smoke.direction[0] = -1.0f;
    smoke.directionMode = EffectDirectionMode::ReverseVelocity;
    smoke.smoke.burstCount = 2.0f;
    smoke.smoke.emitPerMeter = 6.0f;
    smoke.smoke.emitter.color[0] = 0.20f;
    smoke.smoke.emitter.color[1] = 0.14f;
    smoke.smoke.emitter.color[2] = 0.11f;
    smoke.smoke.emitter.alpha = 0.72f;
    smoke.smoke.emitter.sizeStart = 0.16f;
    smoke.smoke.emitter.sizeEnd = 0.85f;
    smoke.smoke.emitter.buoyancy = 0.85f;
    smoke.smoke.emitter.spawnRate = 12.0f;

    EffectSlot gpu = MakeDefaultEffectSlot(EffectSlotType::GpuParticles);
    gpu.name = "fire_embers";
    gpu.trigger = EffectSlotTrigger::Continuous;
    gpu.directionMode = EffectDirectionMode::ReverseVelocity;
    gpu.gpu.emitter.spawnRate = 55.0f;
    gpu.gpu.emitter.curl = true;
    gpu.gpu.emitter.curlRadius = 0.6f;
    gpu.gpu.emitter.coneHalfAngle = 0.85f;
    gpu.gpu.emitter.speedMin = 0.4f;
    gpu.gpu.emitter.speedMax = 1.8f;
    gpu.gpu.emitter.sizeStartMin = 0.012f;
    gpu.gpu.emitter.sizeStartMax = 0.026f;
    gpu.gpu.emitter.sizeEndScale = 0.2f;
    gpu.gpu.emitter.emission = 28.0f;
    gpu.gpu.emitter.colorStart[0] = 1.0f;
    gpu.gpu.emitter.colorStart[1] = 0.55f;
    gpu.gpu.emitter.colorStart[2] = 0.15f;
    gpu.gpu.emitter.colorEnd[0] = 0.9f;
    gpu.gpu.emitter.colorEnd[1] = 0.10f;
    gpu.gpu.emitter.colorEnd[2] = 0.02f;
    gpu.gpu.inheritVelocity = 0.25f;

    EffectSlot heat = MakeDefaultEffectSlot(EffectSlotType::Distortion);
    heat.name = "fire_heat";
    heat.distortion.type = EffectDistortionType::HeatHaze;
    heat.distortion.radius = 0.30f;
    heat.distortion.height = 0.65f;
    heat.distortion.strength = 0.70f;

    EffectSlot glow = MakeDefaultEffectSlot(EffectSlotType::LightFlash);
    glow.name = "fire_glow";
    glow.light.color[0] = 1.0f;
    glow.light.color[1] = 0.45f;
    glow.light.color[2] = 0.12f;
    glow.light.intensity = 4.5f;
    glow.light.radius = 0.22f;
    glow.light.flickerAmplitude = 0.18f;
    glow.light.flickerFrequency = 16.0f;

    r.slots = { smoke, gpu, heat, glow };
    return r;
}

inline EffectRecipe MakeRecipeEnergyBolt()
{
    EffectRecipe r;
    r.name = "Energy Bolt";
    r.description = "Cyan plasma sparks with heat distortion and cool glow light.";
    r.category = "Projectile";
    EffectSlot gpu = MakeDefaultEffectSlot(EffectSlotType::GpuParticles);
    gpu.name = "plasma_sparks";
    gpu.trigger = EffectSlotTrigger::Continuous;
    gpu.offset[0] = -0.12f;
    gpu.directionMode = EffectDirectionMode::ReverseVelocity;
    gpu.gpu.emitter.spawnRate = 65.0f;
    gpu.gpu.emitter.coneHalfAngle = 0.65f;
    gpu.gpu.emitter.speedMin = 1.5f;
    gpu.gpu.emitter.speedMax = 4.5f;
    gpu.gpu.emitter.emission = 32.0f;
    gpu.gpu.emitter.colorStart[0] = 0.35f;
    gpu.gpu.emitter.colorStart[1] = 0.88f;
    gpu.gpu.emitter.colorStart[2] = 1.0f;
    gpu.gpu.emitter.colorEnd[0] = 0.12f;
    gpu.gpu.emitter.colorEnd[1] = 0.35f;
    gpu.gpu.emitter.colorEnd[2] = 1.0f;
    gpu.gpu.inheritVelocity = 0.3f;

    EffectSlot heat = MakeDefaultEffectSlot(EffectSlotType::Distortion);
    heat.name = "bolt_heat";
    heat.distortion.type = EffectDistortionType::HeatHaze;
    heat.distortion.radius = 0.22f;
    heat.distortion.height = 0.45f;
    heat.distortion.strength = 0.55f;

    EffectSlot glow = MakeDefaultEffectSlot(EffectSlotType::LightFlash);
    glow.name = "bolt_light";
    glow.light.color[0] = 0.35f;
    glow.light.color[1] = 0.82f;
    glow.light.color[2] = 1.0f;
    glow.light.intensity = 4.0f;
    glow.light.radius = 0.16f;
    glow.light.flickerAmplitude = 0.12f;
    glow.light.flickerFrequency = 20.0f;

    r.slots = { gpu, heat, glow };
    return r;
}

inline EffectRecipe MakeRecipeRocketTrail()
{
    EffectRecipe r;
    r.name = "Rocket Trail";
    r.description = "Thick dark smoke plume, hot sparks, heat shimmer and orange flare.";
    r.category = "Projectile";
    EffectSlot smoke = MakeDefaultEffectSlot(EffectSlotType::VolumetricSmoke);
    smoke.name = "rocket_smoke";
    smoke.trigger = EffectSlotTrigger::TrailDistance;
    smoke.offset[0] = -0.25f;
    smoke.directionMode = EffectDirectionMode::ReverseVelocity;
    smoke.smoke.burstCount = 3.0f;
    smoke.smoke.emitPerMeter = 10.0f;
    smoke.smoke.emitter.color[0] = 0.28f;
    smoke.smoke.emitter.color[1] = 0.27f;
    smoke.smoke.emitter.color[2] = 0.26f;
    smoke.smoke.emitter.alpha = 0.82f;
    smoke.smoke.emitter.sizeStart = 0.22f;
    smoke.smoke.emitter.sizeEnd = 1.25f;
    smoke.smoke.emitter.speedMin = 0.5f;
    smoke.smoke.emitter.speedMax = 1.4f;
    smoke.smoke.emitter.spawnRate = 18.0f;

    EffectSlot gpu = MakeDefaultEffectSlot(EffectSlotType::GpuParticles);
    gpu.name = "rocket_embers";
    gpu.trigger = EffectSlotTrigger::TrailDistance;
    gpu.offset[0] = -0.22f;
    gpu.directionMode = EffectDirectionMode::ReverseVelocity;
    gpu.gpu.burstCount = 4u;
    gpu.gpu.emitPerMeter = 4.0f;
    gpu.gpu.emitter.spawnRate = 40.0f;
    gpu.gpu.emitter.coneHalfAngle = 0.5f;
    gpu.gpu.emitter.speedMin = 2.5f;
    gpu.gpu.emitter.speedMax = 6.5f;
    gpu.gpu.emitter.emission = 30.0f;

    EffectSlot heat = MakeDefaultEffectSlot(EffectSlotType::Distortion);
    heat.name = "rocket_heat";
    heat.distortion.radius = 0.32f;
    heat.distortion.height = 0.80f;
    heat.distortion.strength = 0.78f;

    EffectSlot glow = MakeDefaultEffectSlot(EffectSlotType::LightFlash);
    glow.name = "rocket_flare";
    glow.light.intensity = 5.5f;
    glow.light.radius = 0.26f;
    glow.light.flickerAmplitude = 0.20f;

    r.slots = { smoke, gpu, heat, glow };
    return r;
}

inline EffectRecipe MakeRecipeExplosionImpact()
{
    EffectRecipe r;
    r.name = "Explosion Impact";
    r.description = "One-shot sparks, smoke burst, expanding shockwave ring and flash.";
    r.category = "Event";
    EffectSlot gpu = MakeDefaultEffectSlot(EffectSlotType::GpuParticles);
    gpu.name = "impact_sparks";
    gpu.trigger = EffectSlotTrigger::OnImpact;
    gpu.directionMode = EffectDirectionMode::SurfaceNormal;
    gpu.gpu.burstCount = 64u;
    gpu.gpu.emitter.coneHalfAngle = 1.1f;
    gpu.gpu.emitter.speedMin = 4.0f;
    gpu.gpu.emitter.speedMax = 14.0f;
    gpu.gpu.emitter.sizeStartMin = 0.014f;
    gpu.gpu.emitter.sizeStartMax = 0.032f;
    gpu.gpu.emitter.velocityStretch = 0.012f;
    gpu.gpu.emitter.emission = 34.0f;

    EffectSlot smoke = MakeDefaultEffectSlot(EffectSlotType::VolumetricSmoke);
    smoke.name = "impact_smoke";
    smoke.trigger = EffectSlotTrigger::OnImpact;
    smoke.smoke.burstCount = 12.0f;
    smoke.smoke.emitter.color[0] = 0.22f;
    smoke.smoke.emitter.color[1] = 0.20f;
    smoke.smoke.emitter.color[2] = 0.19f;
    smoke.smoke.emitter.alpha = 0.70f;
    smoke.smoke.emitter.sizeStart = 0.25f;
    smoke.smoke.emitter.sizeEnd = 1.4f;
    smoke.smoke.emitter.buoyancy = 0.9f;

    EffectSlot shock = MakeDefaultEffectSlot(EffectSlotType::Distortion);
    shock.name = "impact_wave";
    shock.trigger = EffectSlotTrigger::OnImpact;
    shock.duration = 0.38f;
    shock.distortion.type = EffectDistortionType::Shockwave;
    shock.distortion.radius = 0.15f;
    shock.distortion.radiusEnd = 2.4f;
    shock.distortion.height = 0.35f;
    shock.distortion.strength = 0.90f;
    shock.distortion.rimHighlight = 0.35f;

    EffectSlot flash = MakeDefaultEffectSlot(EffectSlotType::LightFlash);
    flash.name = "impact_flash";
    flash.trigger = EffectSlotTrigger::OnImpact;
    flash.duration = 0.30f;
    flash.light.color[0] = 1.0f;
    flash.light.color[1] = 0.52f;
    flash.light.color[2] = 0.14f;
    flash.light.intensity = 14.0f;
    flash.light.radius = 0.35f;
    flash.light.decayPower = 2.2f;

    r.slots = { gpu, smoke, shock, flash };
    return r;
}

inline EffectRecipe MakeRecipePlasmaHit()
{
    EffectRecipe r;
    r.name = "Plasma Hit";
    r.description = "Glowing orb burst, brief vortex distortion and sharp cyan flash.";
    r.category = "Event";
    EffectSlot gpu = MakeDefaultEffectSlot(EffectSlotType::GpuParticles);
    gpu.name = "plasma_burst";
    gpu.trigger = EffectSlotTrigger::OnImpact;
    gpu.directionMode = EffectDirectionMode::SurfaceNormal;
    gpu.gpu.burstCount = 28u;
    gpu.gpu.emitter.renderMode = QR_GPU_PARTICLE_RENDER_GLOW_ORB;
    gpu.gpu.emitter.flags = QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT |
                            QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT;
    gpu.gpu.emitter.emission = 2.4f;
    gpu.gpu.emitter.coreWhiteness = 0.1f;
    gpu.gpu.emitter.colorStart[0] = 0.35f;
    gpu.gpu.emitter.colorStart[1] = 0.88f;
    gpu.gpu.emitter.colorStart[2] = 1.0f;
    gpu.gpu.emitter.colorEnd[0] = 0.15f;
    gpu.gpu.emitter.colorEnd[1] = 0.30f;
    gpu.gpu.emitter.colorEnd[2] = 1.0f;

    EffectSlot vortex = MakeDefaultEffectSlot(EffectSlotType::Distortion);
    vortex.name = "plasma_vortex";
    vortex.trigger = EffectSlotTrigger::OnImpact;
    vortex.duration = 0.35f;
    vortex.distortion.type = EffectDistortionType::Vortex;
    vortex.distortion.radius = 0.20f;
    vortex.distortion.radiusEnd = 1.4f;
    vortex.distortion.height = 0.6f;
    vortex.distortion.strength = 0.75f;
    vortex.distortion.speed = 2.2f;

    EffectSlot flash = MakeDefaultEffectSlot(EffectSlotType::LightFlash);
    flash.name = "plasma_flash";
    flash.trigger = EffectSlotTrigger::OnImpact;
    flash.duration = 0.25f;
    flash.light.color[0] = 0.35f;
    flash.light.color[1] = 0.85f;
    flash.light.color[2] = 1.0f;
    flash.light.intensity = 12.0f;
    flash.light.radius = 0.28f;

    r.slots = { gpu, vortex, flash };
    return r;
}

inline EffectRecipe MakeRecipeMagicAura()
{
    EffectRecipe r;
    r.name = "Magic Aura";
    r.description = "Floating violet mist, swirling orbs, vortex shimmer and pulsing glow.";
    r.category = "Entity";
    EffectSlot smoke = MakeDefaultEffectSlot(EffectSlotType::VolumetricSmoke);
    smoke.name = "aura_mist";
    smoke.smoke.emitter.color[0] = 0.55f;
    smoke.smoke.emitter.color[1] = 0.35f;
    smoke.smoke.emitter.color[2] = 0.95f;
    smoke.smoke.emitter.alpha = 0.55f;
    smoke.smoke.emitter.sizeStart = 0.24f;
    smoke.smoke.emitter.sizeEnd = 1.05f;
    smoke.smoke.emitter.speedMin = 0.2f;
    smoke.smoke.emitter.speedMax = 0.7f;
    smoke.smoke.emitter.coneHalfAngle = 1.2f;
    smoke.smoke.emitter.buoyancy = 0.35f;
    smoke.smoke.emitter.spawnRate = 14.0f;

    EffectSlot gpu = MakeDefaultEffectSlot(EffectSlotType::GpuParticles);
    gpu.name = "aura_orbs";
    gpu.gpu.emitter.spawnRate = 18.0f;
    gpu.gpu.emitter.curl = true;
    gpu.gpu.emitter.curlRadius = 0.75f;
    gpu.gpu.emitter.renderMode = QR_GPU_PARTICLE_RENDER_GLOW_ORB;
    gpu.gpu.emitter.flags = QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT |
                            QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT;
    gpu.gpu.emitter.coneHalfAngle = 1.1f;
    gpu.gpu.emitter.speedMin = 0.2f;
    gpu.gpu.emitter.speedMax = 1.0f;
    gpu.gpu.emitter.colorStart[0] = 0.75f;
    gpu.gpu.emitter.colorStart[1] = 0.45f;
    gpu.gpu.emitter.colorStart[2] = 1.0f;
    gpu.gpu.emitter.colorEnd[0] = 0.35f;
    gpu.gpu.emitter.colorEnd[1] = 0.15f;
    gpu.gpu.emitter.colorEnd[2] = 0.85f;
    gpu.gpu.emitter.emission = 2.2f;

    EffectSlot vortex = MakeDefaultEffectSlot(EffectSlotType::Distortion);
    vortex.name = "aura_vortex";
    vortex.distortion.type = EffectDistortionType::Vortex;
    vortex.distortion.radius = 0.45f;
    vortex.distortion.height = 0.85f;
    vortex.distortion.strength = 0.45f;
    vortex.distortion.speed = 1.4f;

    EffectSlot glow = MakeDefaultEffectSlot(EffectSlotType::LightFlash);
    glow.name = "aura_glow";
    glow.light.color[0] = 0.65f;
    glow.light.color[1] = 0.35f;
    glow.light.color[2] = 1.0f;
    glow.light.intensity = 3.5f;
    glow.light.radius = 0.25f;
    glow.light.flickerAmplitude = 0.25f;
    glow.light.flickerFrequency = 7.0f;

    r.slots = { smoke, gpu, vortex, glow };
    return r;
}

inline std::vector<EffectRecipe> MakeBuiltInEffectRecipes()
{
    return {
        MakeRecipeFireballTrail(),
        MakeRecipeEnergyBolt(),
        MakeRecipeRocketTrail(),
        MakeRecipeExplosionImpact(),
        MakeRecipePlasmaHit(),
        MakeRecipeMagicAura(),
    };
}

inline EffectRecipeDocument MergeRecipeDocuments(const EffectRecipeDocument &baseDoc,
                                                 const EffectRecipeDocument &userDoc)
{
    EffectRecipeDocument out = baseDoc;
    for (const EffectRecipe &userRecipe : userDoc.recipes)
    {
        const std::string key = detail::Lowercase(detail::Trim(userRecipe.name));
        bool replaced = false;
        for (EffectRecipe &dst : out.recipes)
        {
            if (detail::Lowercase(detail::Trim(dst.name)) == key)
            {
                dst = userRecipe;
                replaced = true;
                break;
            }
        }
        if (!replaced)
        {
            out.recipes.push_back(userRecipe);
        }
    }
    return out;
}

// ---- YAML field parsing ----

namespace detail
{

inline bool ApplyEffectSlotTransformField(std::string_view key, std::string_view value,
                                          EffectSlot &slot)
{
    if (key == "attach_tag" || key == "bone" || key == "tag")
    {
        slot.attachTag = TextOf(value);
        return true;
    }
    if (key == "offset")
    {
        ParseVec3(value, slot.offset);
        return true;
    }
    if (key == "offset_space")
    {
        slot.offsetSpace = EffectOffsetSpaceFromName(value);
        return true;
    }
    if (key == "direction" || key == "dir")
    {
        ParseVec3(value, slot.direction);
        return true;
    }
    if (key == "direction_mode")
    {
        slot.directionMode = EffectDirectionModeFromName(value);
        return true;
    }
    if (key == "scale")
    {
        slot.scale = std::clamp(FloatOf(value, slot.scale), 0.01f, 20.0f);
        return true;
    }
    if (key == "delay")
    {
        slot.delay = std::clamp(FloatOf(value, slot.delay), 0.0f, 30.0f);
        return true;
    }
    if (key == "duration")
    {
        slot.duration = std::clamp(FloatOf(value, slot.duration), 0.0f, 30.0f);
        return true;
    }
    return false;
}

inline bool ApplyEffectSlotCommonField(std::string_view key, std::string_view value,
                                       EffectSlot &slot)
{
    if (key == "name")
    {
        slot.name = TextOf(value);
        return true;
    }
    if (key == "type")
    {
        slot.type = EffectSlotTypeFromName(value);
        return true;
    }
    if (key == "enabled")
    {
        slot.enabled = BoolOf(value, slot.enabled);
        return true;
    }
    if (key == "trigger")
    {
        slot.trigger = EffectSlotTriggerFromName(value);
        return true;
    }
    if (key == "preset")
    {
        ApplyPresetToEffectSlot(slot, PresetFromName(value));
        return true;
    }
    return ApplyEffectSlotTransformField(key, value, slot);
}

inline bool ApplyEffectSlotSmokeField(std::string_view key, std::string_view value,
                                      SmokeSlotSpec &smoke)
{
    if (key == "smoke_enabled")
    {
        smoke.emitter.enabled = BoolOf(value, smoke.emitter.enabled);
        return true;
    }
    if (key == "smoke_color")
    {
        ParseVec3(value, smoke.emitter.color);
        return true;
    }
    if (key == "smoke_noise")
    {
        ParseVec4(value, smoke.emitter.noise);
        return true;
    }
    if (key == "smoke_look")
    {
        ParseVec4(value, smoke.emitter.look);
        return true;
    }
    if (key == "smoke_burst_count" || key == "smoke_burst")
    {
        smoke.burstCount = std::clamp(FloatOf(value, smoke.burstCount), 0.0f, 128.0f);
        return true;
    }
    if (key == "smoke_emit_per_meter")
    {
        smoke.emitPerMeter = std::clamp(FloatOf(value, smoke.emitPerMeter), 0.0f, 200.0f);
        return true;
    }
    if (key == "smoke_inherit_velocity")
    {
        smoke.inheritVelocity = std::clamp(FloatOf(value, smoke.inheritVelocity), -2.0f, 4.0f);
        return true;
    }
    return ApplySmokeFloatField(key, value, smoke.emitter);
}

inline bool ApplyEffectSlotGpuScalarField(std::string_view key, std::string_view value,
                                          GpuParticleSlotSpec &gpu)
{
    if (key == "curl" || key == "gpu_curl")
    {
        gpu.emitter.curl = BoolOf(value, gpu.emitter.curl);
        return true;
    }
    if (key == "burst_count" || key == "gpu_burst_count")
    {
        gpu.burstCount = std::clamp(UIntOf(value, gpu.burstCount), 1u, 2048u);
        return true;
    }
    if (key == "emit_per_meter" || key == "gpu_emit_per_meter")
    {
        gpu.emitPerMeter = std::clamp(FloatOf(value, gpu.emitPerMeter), 0.0f, 200.0f);
        return true;
    }
    if (key == "inherit_velocity" || key == "gpu_inherit_velocity")
    {
        gpu.inheritVelocity = std::clamp(FloatOf(value, gpu.inheritVelocity), -2.0f, 4.0f);
        return true;
    }
    if (key == "spin_speed" || key == "gpu_spin_speed")
    {
        gpu.spinSpeed = std::clamp(FloatOf(value, gpu.spinSpeed), -30.0f, 30.0f);
        return true;
    }
    if (key == "texture" || key == "gpu_texture")
    {
        gpu.texture = TextOf(value);
        return true;
    }
    return false;
}

inline bool ApplyEffectSlotGpuEmitterField(std::string_view key, std::string_view value,
                                           GpuParticleSlotSpec &gpu)
{
    if (key == "gpu_cone_angle" || key == "gpu_cone_half_angle")
    {
        return ApplyGpuFloatField("gpu_cone_half_angle", value, gpu.emitter);
    }
    if (key == "gpu_jitter" || key == "gpu_origin_jitter")
    {
        return ApplyGpuFloatField("gpu_origin_jitter", value, gpu.emitter);
    }
    if (key == "render_mode" || key == "gpu_render_mode")
    {
        gpu.emitter.renderMode = RenderModeFromName(value, gpu.emitter.renderMode);
        return true;
    }
    return ApplySingleGpuLayerField(key, value, gpu.emitter);
}

inline bool ApplyEffectSlotGpuField(std::string_view key, std::string_view value,
                                    GpuParticleSlotSpec &gpu)
{
    return ApplyEffectSlotGpuScalarField(key, value, gpu) ||
           ApplyEffectSlotGpuEmitterField(key, value, gpu);
}

inline bool ApplyEffectSlotDistortionField(std::string_view key, std::string_view value,
                                           DistortionSlotSpec &dist)
{
    if (key == "distortion_type" || key == "mode")
    {
        dist.type = EffectDistortionTypeFromName(value);
        return true;
    }
    if (key == "radius")
    {
        dist.radius = std::clamp(FloatOf(value, dist.radius), 0.02f, 50.0f);
        return true;
    }
    if (key == "radius_end")
    {
        dist.radiusEnd = std::clamp(FloatOf(value, dist.radiusEnd), 0.02f, 100.0f);
        return true;
    }
    if (key == "height")
    {
        dist.height = std::clamp(FloatOf(value, dist.height), 0.02f, 50.0f);
        return true;
    }
    if (key == "size")
    {
        if (ParseVec3(value, dist.boxSize))
        {
            for (float &extent : dist.boxSize)
            {
                extent = std::clamp(extent, 0.05f, 50.0f);
            }
        }
        return true;
    }
    if (key == "strength")
    {
        dist.strength = std::clamp(FloatOf(value, dist.strength), 0.0f, 8.0f);
        return true;
    }
    if (key == "frequency")
    {
        dist.frequency = std::clamp(FloatOf(value, dist.frequency), 0.05f, 20.0f);
        return true;
    }
    if (key == "speed")
    {
        dist.speed = std::clamp(FloatOf(value, dist.speed), 0.0f, 20.0f);
        return true;
    }
    if (key == "dispersion")
    {
        dist.dispersion = std::clamp(FloatOf(value, dist.dispersion), 0.0f, 4.0f);
        return true;
    }
    if (key == "rim_highlight")
    {
        dist.rimHighlight = std::clamp(FloatOf(value, dist.rimHighlight), 0.0f, 4.0f);
        return true;
    }
    if (key == "fade")
    {
        dist.fade = std::clamp(FloatOf(value, dist.fade), 0.0f, 1.0f);
        return true;
    }
    return false;
}

inline bool ApplyEffectSlotLightField(std::string_view key, std::string_view value,
                                      LightFlashSlotSpec &light)
{
    if (key == "light_color")
    {
        ParseVec3(value, light.color);
        return true;
    }
    if (key == "light_intensity")
    {
        light.intensity = std::clamp(FloatOf(value, light.intensity), 0.0f, 500.0f);
        return true;
    }
    if (key == "light_radius")
    {
        light.radius = std::clamp(FloatOf(value, light.radius), 0.02f, 20.0f);
        return true;
    }
    if (key == "light_spot")
    {
        light.spot = BoolOf(value, light.spot);
        return true;
    }
    if (key == "light_angle_inner")
    {
        light.angleInnerDeg = std::clamp(FloatOf(value, light.angleInnerDeg), 0.0f, 90.0f);
        return true;
    }
    if (key == "light_angle_outer")
    {
        light.angleOuterDeg = std::clamp(FloatOf(value, light.angleOuterDeg), 0.0f, 90.0f);
        return true;
    }
    if (key == "light_flicker_amp")
    {
        light.flickerAmplitude = std::clamp(FloatOf(value, light.flickerAmplitude), 0.0f, 2.0f);
        return true;
    }
    if (key == "light_flicker_freq")
    {
        light.flickerFrequency = std::clamp(FloatOf(value, light.flickerFrequency), 0.0f, 100.0f);
        return true;
    }
    if (key == "light_decay_power")
    {
        light.decayPower = std::clamp(FloatOf(value, light.decayPower), 0.1f, 8.0f);
        return true;
    }
    if (key == "light_shafts")
    {
        light.lightShafts = BoolOf(value, light.lightShafts);
        return true;
    }
    if (key == "light_shafts_power")
    {
        light.lightShaftsPower = std::clamp(FloatOf(value, light.lightShaftsPower), 0.0f, 20.0f);
        return true;
    }
    if (key == "light_shafts_distance")
    {
        light.lightShaftsDistance = std::clamp(FloatOf(value, light.lightShaftsDistance), 0.0f, 100.0f);
        return true;
    }
    if (key == "light_shafts_falloff")
    {
        light.lightShaftsFalloff = std::clamp(FloatOf(value, light.lightShaftsFalloff), 0.01f, 10.0f);
        return true;
    }
    return false;
}

inline bool ApplyEffectSlotField(std::string_view key, std::string_view value, EffectSlot &slot)
{
    if (ApplyEffectSlotCommonField(key, value, slot))
    {
        return true;
    }
    if (ApplyEffectSlotGpuField(key, value, slot.gpu))
    {
        return true;
    }
    if (ApplyEffectSlotSmokeField(key, value, slot.smoke))
    {
        return true;
    }
    if (ApplyEffectSlotDistortionField(key, value, slot.distortion))
    {
        return true;
    }
    return ApplyEffectSlotLightField(key, value, slot.light);
}

inline bool ApplyBindingOriginalModifierField(std::string_view key, std::string_view value,
                                              EffectBinding &binding)
{
    if (key == "original_color_scale")
    {
        binding.originalColorScale =
            std::clamp(FloatOf(value, binding.originalColorScale), 0.0f, 20.0f);
        return true;
    }
    if (key == "original_emissive_scale")
    {
        binding.originalEmissiveScale =
            std::clamp(FloatOf(value, binding.originalEmissiveScale), 0.0f, 20.0f);
        return true;
    }
    if (key == "original_light_color_tint")
    {
        ParseVec3(value, binding.originalLightColorTint);
        for (float &ch : binding.originalLightColorTint)
        {
            ch = std::clamp(ch, 0.0f, 4.0f);
        }
        return true;
    }
    if (key == "original_light_intensity_scale")
    {
        binding.originalLightIntensityScale =
            std::clamp(FloatOf(value, binding.originalLightIntensityScale), 0.0f, 20.0f);
        return true;
    }
    if (key == "original_light_radius_scale")
    {
        binding.originalLightRadiusScale =
            std::clamp(FloatOf(value, binding.originalLightRadiusScale), 0.05f, 20.0f);
        return true;
    }
    return false;
}

inline bool ApplyBindingField(std::string_view key, std::string_view value, EffectBinding &binding)
{
    if (key == "name")
    {
        binding.name = TextOf(value);
        return true;
    }
    if (key == "enabled")
    {
        binding.enabled = BoolOf(value, binding.enabled);
        return true;
    }
    if (key == "match_type" || key == "type")
    {
        binding.matchType = EffectMatchTypeFromName(value);
        return true;
    }
    if (key == "match" || key == "target")
    {
        binding.match = TextOf(value);
        return true;
    }
    if (key == "event_filter" || key == "event")
    {
        binding.eventFilter = TextOf(value);
        return true;
    }
    if (key == "preview_model")
    {
        binding.previewModel = TextOf(value);
        return true;
    }
    if (key == "hide_original")
    {
        binding.hideOriginal = BoolOf(value, binding.hideOriginal);
        return true;
    }
    if (key == "keep_original_light")
    {
        binding.keepOriginalLight = BoolOf(value, binding.keepOriginalLight);
        return true;
    }
    if (key == "scale")
    {
        binding.scale = std::clamp(FloatOf(value, binding.scale), 0.05f, 20.0f);
        return true;
    }
    return ApplyBindingOriginalModifierField(key, value, binding);
}

inline bool ApplyRecipeField(std::string_view key, std::string_view value, EffectRecipe &recipe)
{
    if (key == "name")
    {
        recipe.name = TextOf(value);
        return true;
    }
    if (key == "description")
    {
        recipe.description = TextOf(value);
        return true;
    }
    if (key == "category")
    {
        recipe.category = TextOf(value);
        return true;
    }
    return false;
}

// ---- indentation-aware YAML line reader ----

struct YamlLine
{
    int         indent = 0;
    std::string text;
};

inline std::vector<YamlLine> SplitYamlLines(std::string_view text)
{
    std::vector<YamlLine> out;
    size_t pos = 0;
    while (pos < text.size())
    {
        size_t nl = text.find('\n', pos);
        if (nl == std::string_view::npos)
        {
            nl = text.size();
        }
        std::string_view raw = text.substr(pos, nl - pos);
        pos = nl + 1;
        while (!raw.empty() && raw.back() == '\r')
        {
            raw.remove_suffix(1);
        }
        int indent = 0;
        size_t i = 0;
        while (i < raw.size() && (raw[i] == ' ' || raw[i] == '\t'))
        {
            indent += (raw[i] == '\t') ? 4 : 1;
            ++i;
        }
        std::string_view trimmed = Trim(raw.substr(i));
        if (trimmed.empty() || trimmed[0] == '#')
        {
            continue;
        }
        out.push_back({ indent, std::string(trimmed) });
    }
    return out;
}

inline bool IsListItem(std::string_view lineText)
{
    return lineText == "-" || (lineText.size() >= 2 && lineText[0] == '-' && IsSpace(lineText[1]));
}

inline std::string_view ListItemBody(std::string_view lineText)
{
    if (lineText == "-")
    {
        return {};
    }
    return Trim(lineText.substr(1));
}

inline std::string_view StripInlineYamlComment(std::string_view value)
{
    std::string_view s = Trim(value);
    for (size_t i = 0; i < s.size(); ++i)
    {
        if (s[i] == '#' && (i == 0 || IsSpace(s[i - 1])))
        {
            s = Trim(s.substr(0, i));
            break;
        }
    }
    return s;
}

inline void SplitKeyValue(std::string_view lineText, std::string_view &outKey,
                          std::string_view &outValue)
{
    const size_t colon = lineText.find(':');
    if (colon == std::string_view::npos)
    {
        outKey = Trim(lineText);
        outValue = {};
        return;
    }
    outKey = Trim(lineText.substr(0, colon));
    outValue = StripInlineYamlComment(lineText.substr(colon + 1));
}

inline bool ParseEffectSlotLines(const std::vector<YamlLine> &lines, size_t &i, int slotIndent,
                                 EffectSlot &slot)
{
    const size_t start = i;
    size_t end = start;
    while (end < lines.size() && lines[end].indent > slotIndent)
    {
        ++end;
    }
    // Pass 1: determine slot type and apply preset before overriding fields.
    bool hasPreset = false;
    PresetId preset = PresetId::None;
    for (size_t k = start; k < end; ++k)
    {
        std::string_view key;
        std::string_view value;
        SplitKeyValue(lines[k].text, key, value);
        if (key == "type")
        {
            slot.type = EffectSlotTypeFromName(value);
        }
        else if (key == "preset")
        {
            hasPreset = true;
            preset = PresetFromName(value);
        }
    }
    if (hasPreset)
    {
        ApplyPresetToEffectSlot(slot, preset);
    }
    // Pass 2: apply every other field.
    bool hasRadiusEnd = false;
    for (size_t k = start; k < end; ++k)
    {
        std::string_view key;
        std::string_view value;
        SplitKeyValue(lines[k].text, key, value);
        if (key == "type" || key == "preset")
        {
            continue;
        }
        if (key == "radius_end")
        {
            hasRadiusEnd = true;
        }
        if (!key.empty() && !ApplyEffectSlotField(key, value, slot))
        {
            slot.extraLines.push_back(std::string(Trim(lines[k].text)));
        }
    }
    if (slot.type == EffectSlotType::Distortion && !hasRadiusEnd)
    {
        slot.distortion.radiusEnd = slot.distortion.radius;
    }
    i = end;
    return true;
}

inline void ParseSlotListBlock(const std::vector<YamlLine> &lines, size_t &i, int slotsIndent,
                               EffectBinding &binding)
{
    while (i < lines.size() && lines[i].indent > slotsIndent)
    {
        if (!IsListItem(lines[i].text))
        {
            if (lines[i].indent > slotsIndent)
            {
                ++i;
                continue;
            }
            break;
        }
        const int slotIndent = lines[i].indent;
        EffectSlot slot;
        slot.type = EffectSlotType::GpuParticles;
        slot.gpu.emitter.enabled = true;
        slot.smoke.emitter.enabled = true;
        std::string_view body = ListItemBody(lines[i].text);
        if (!body.empty())
        {
            std::string_view key;
            std::string_view value;
            SplitKeyValue(body, key, value);
            if (!key.empty() && !ApplyEffectSlotField(key, value, slot) && key != "type")
            {
                slot.extraLines.push_back(std::string(body));
            }
        }
        ++i;
        ParseEffectSlotLines(lines, i, slotIndent, slot);
        if (slot.type == EffectSlotType::LightFlash && slot.enabled && slot.light.intensity <= 0.0f)
        {
            slot.light.intensity = 3.0f;
        }
        binding.slots.push_back(std::move(slot));
    }
}

inline void ParseBindingListBlock(const std::vector<YamlLine> &lines, size_t &i,
                                  EffectBindingSection section,
                                  std::vector<EffectBinding> &outBindings)
{
    while (i < lines.size())
    {
        if (!IsListItem(lines[i].text))
        {
            if (section == EffectBindingSection::EntityFx)
            {
                break;
            }
            break;
        }
        const int itemIndent = lines[i].indent;
        EffectBinding binding;
        binding.section = section;
        binding.matchType = (section == EffectBindingSection::EventBinding)
                                ? EffectMatchType::Event
                                : EffectMatchType::Classname;
        std::string_view body = ListItemBody(lines[i].text);
        if (!body.empty())
        {
            std::string_view key;
            std::string_view value;
            SplitKeyValue(body, key, value);
            if (!key.empty() && !ApplyBindingField(key, value, binding))
            {
                binding.extraLines.push_back(std::string(body));
            }
        }
        ++i;

        while (i < lines.size() && lines[i].indent > itemIndent)
        {
            std::string_view key;
            std::string_view value;
            SplitKeyValue(lines[i].text, key, value);
            if (key == "slots" && value.empty())
            {
                const int slotsIndent = lines[i].indent;
                ++i;
                ParseSlotListBlock(lines, i, slotsIndent, binding);
                continue;
            }
            if (!key.empty() && !ApplyBindingField(key, value, binding))
            {
                binding.extraLines.push_back(std::string(Trim(lines[i].text)));
            }
            ++i;
        }
        outBindings.push_back(std::move(binding));
    }
}

inline void ParseRecipeListBlock(const std::vector<YamlLine> &lines, size_t &i,
                                 std::vector<EffectRecipe> &outRecipes)
{
    while (i < lines.size() && IsListItem(lines[i].text))
    {
        const int itemIndent = lines[i].indent;
        EffectRecipe recipe;
        EffectBinding tmpBinding;
        std::string_view body = ListItemBody(lines[i].text);
        if (!body.empty())
        {
            std::string_view key;
            std::string_view value;
            SplitKeyValue(body, key, value);
            ApplyRecipeField(key, value, recipe);
        }
        ++i;
        while (i < lines.size() && lines[i].indent > itemIndent)
        {
            std::string_view key;
            std::string_view value;
            SplitKeyValue(lines[i].text, key, value);
            if (key == "slots" && value.empty())
            {
                const int slotsIndent = lines[i].indent;
                ++i;
                ParseSlotListBlock(lines, i, slotsIndent, tmpBinding);
                continue;
            }
            ApplyRecipeField(key, value, recipe);
            ++i;
        }
        recipe.slots = std::move(tmpBinding.slots);
        if (!recipe.name.empty())
        {
            outRecipes.push_back(std::move(recipe));
        }
    }
}

inline bool ApplyTopLevelSection(const std::vector<YamlLine> &lines, size_t &i,
                                 std::string_view key, std::string_view value,
                                 EntityEffectsDocument *doc, EffectRecipeDocument *recipes)
{
    if (key == "version")
    {
        const int v = int(UIntOf(value, 1u));
        if (doc)
        {
            doc->version = std::max(1, v);
        }
        if (recipes)
        {
            recipes->version = std::max(1, v);
        }
        ++i;
        return true;
    }
    if (doc && (key == "entity_fx" || key == "event_bindings"))
    {
        const EffectBindingSection section = BindingSectionFromName(key);
        ++i;
        ParseBindingListBlock(lines, i, section, doc->bindings);
        return true;
    }
    if (recipes && key == "recipes")
    {
        ++i;
        ParseRecipeListBlock(lines, i, recipes->recipes);
        return true;
    }
    return false;
}

} // namespace detail

inline bool ParseEntityEffectsYaml(std::string_view text, EntityEffectsDocument &outDoc,
                                   std::string *outError = nullptr)
{
    EntityEffectsDocument parsed;
    const std::vector<detail::YamlLine> lines = detail::SplitYamlLines(text);
    if (lines.empty())
    {
        outDoc = std::move(parsed);
        return true;
    }
    size_t recognizedTop = 0;
    size_t i = 0;
    while (i < lines.size())
    {
        const std::string_view key = detail::KeyOf(lines[i].text);
        const std::string_view value = detail::ValueOf(lines[i].text);
        if (!key.empty() &&
            (key == "version" || key == "entity_fx" || key == "event_bindings"))
        {
            ++recognizedTop;
        }
        if (!key.empty() && detail::ApplyTopLevelSection(lines, i, key, value, &parsed, nullptr))
        {
            continue;
        }
        ++i;
    }
    if (recognizedTop == 0u)
    {
        if (outError)
        {
            *outError = "unrecognized qray.effects.yaml content";
        }
        return false;
    }
    outDoc = std::move(parsed);
    return true;
}

inline bool ParseEffectRecipeDocumentYaml(std::string_view text, EffectRecipeDocument &outDoc,
                                          std::string *outError = nullptr)
{
    EffectRecipeDocument parsed;
    const std::vector<detail::YamlLine> lines = detail::SplitYamlLines(text);
    if (lines.empty())
    {
        outDoc = std::move(parsed);
        return true;
    }
    size_t recognizedTop = 0;
    size_t i = 0;
    while (i < lines.size())
    {
        const std::string_view key = detail::KeyOf(lines[i].text);
        const std::string_view value = detail::ValueOf(lines[i].text);
        if (!key.empty() && (key == "version" || key == "recipes"))
        {
            ++recognizedTop;
        }
        if (!key.empty() && detail::ApplyTopLevelSection(lines, i, key, value, nullptr, &parsed))
        {
            continue;
        }
        ++i;
    }
    if (recognizedTop == 0u)
    {
        if (outError)
        {
            *outError = "unrecognized qray.fx_recipes.yaml content";
        }
        return false;
    }
    outDoc = std::move(parsed);
    return true;
}

// ---- YAML serialization ----

namespace detail
{

inline std::string_view View2(std::string_view text)
{
    return text;
}

inline void RenderSmokeSlotYaml(const SmokeSlotSpec &sm, const std::string &ind, std::string &out)
{
    out += ind + "smoke_enabled: " + (sm.emitter.enabled ? "true\n" : "false\n");
    out += ind + "smoke_color: " + FormatVec3(sm.emitter.color) + "\n";
    out += ind + "smoke_alpha: " + FormatFloat(sm.emitter.alpha) + "\n";
    out += ind + "smoke_density: " + FormatFloat(sm.emitter.density) + "\n";
    out += ind + "smoke_size_start: " + FormatFloat(sm.emitter.sizeStart) + "\n";
    out += ind + "smoke_size_end: " + FormatFloat(sm.emitter.sizeEnd) + "\n";
    out += ind + "smoke_speed_min: " + FormatFloat(sm.emitter.speedMin) + "\n";
    out += ind + "smoke_speed_max: " + FormatFloat(sm.emitter.speedMax) + "\n";
    out += ind + "smoke_cone_half_angle: " + FormatFloat(sm.emitter.coneHalfAngle) + "\n";
    out += ind + "smoke_lifetime_min: " + FormatFloat(sm.emitter.lifetimeMin) + "\n";
    out += ind + "smoke_lifetime_max: " + FormatFloat(sm.emitter.lifetimeMax) + "\n";
    out += ind + "smoke_drag: " + FormatFloat(sm.emitter.drag) + "\n";
    out += ind + "smoke_buoyancy: " + FormatFloat(sm.emitter.buoyancy) + "\n";
    out += ind + "smoke_spawn_rate: " + FormatFloat(sm.emitter.spawnRate) + "\n";
    out += ind + "smoke_origin_jitter: " + FormatFloat(sm.emitter.originJitter) + "\n";
    out += ind + "smoke_noise: " + FormatVec4(sm.emitter.noise) + "\n";
    out += ind + "smoke_look: " + FormatVec4(sm.emitter.look) + "\n";
    out += ind + "smoke_burst_count: " + FormatFloat(sm.burstCount) + "\n";
    if (sm.emitPerMeter > 0.0f)
    {
        out += ind + "smoke_emit_per_meter: " + FormatFloat(sm.emitPerMeter) + "\n";
    }
    if (std::fabs(sm.inheritVelocity) > 1e-4f)
    {
        out += ind + "smoke_inherit_velocity: " + FormatFloat(sm.inheritVelocity) + "\n";
    }
}

inline void RenderGpuSlotYaml(const GpuParticleSlotSpec &gpu, const std::string &ind,
                              std::string &out)
{
    out += ind + "gpu_enabled: " + (gpu.emitter.enabled ? "true\n" : "false\n");
    out += ind + "gpu_spawn_rate: " + FormatFloat(gpu.emitter.spawnRate) + "\n";
    out += ind + "gpu_render_mode: " + RenderModeKeyName(gpu.emitter.renderMode) + "\n";
    out += ind + "gpu_flags: " + std::to_string(gpu.emitter.flags) + "\n";
    out += ind + "gpu_color_start: " + FormatVec4(gpu.emitter.colorStart) + "\n";
    out += ind + "gpu_color_end: " + FormatVec4(gpu.emitter.colorEnd) + "\n";
    out += ind + "gpu_cone_half_angle: " + FormatFloat(gpu.emitter.coneHalfAngle) + "\n";
    out += ind + "gpu_origin_jitter: " + FormatFloat(gpu.emitter.originJitter) + "\n";
    out += ind + "gpu_speed_min: " + FormatFloat(gpu.emitter.speedMin) + "\n";
    out += ind + "gpu_speed_max: " + FormatFloat(gpu.emitter.speedMax) + "\n";
    out += ind + "gpu_size_start_min: " + FormatFloat(gpu.emitter.sizeStartMin) + "\n";
    out += ind + "gpu_size_start_max: " + FormatFloat(gpu.emitter.sizeStartMax) + "\n";
    out += ind + "gpu_size_end_scale: " + FormatFloat(gpu.emitter.sizeEndScale) + "\n";
    out += ind + "gpu_emission: " + FormatFloat(gpu.emitter.emission) + "\n";
    if (std::fabs(gpu.emitter.coreWhiteness - 1.0f) > 1e-4f)
    {
        out += ind + "gpu_core_whiteness: " + FormatFloat(gpu.emitter.coreWhiteness) + "\n";
    }
    out += ind + "gpu_velocity_stretch: " + FormatFloat(gpu.emitter.velocityStretch) + "\n";
    out += ind + "gpu_lifetime_min: " + FormatFloat(gpu.emitter.lifetimeMin) + "\n";
    out += ind + "gpu_lifetime_max: " + FormatFloat(gpu.emitter.lifetimeMax) + "\n";
    out += ind + "gpu_gravity_scale: " + FormatFloat(gpu.emitter.gravityScale) + "\n";
    out += ind + "gpu_drag: " + FormatFloat(gpu.emitter.drag) + "\n";
    out += ind + "gpu_restitution: " + FormatFloat(gpu.emitter.restitution) + "\n";
    out += ind + "gpu_friction: " + FormatFloat(gpu.emitter.friction) + "\n";
    out += ind + "gpu_curl: " + (gpu.emitter.curl ? "true\n" : "false\n");
    if (gpu.emitter.curl)
    {
        out += ind + "gpu_curl_intensity: " + FormatFloat(gpu.emitter.curlIntensity) + "\n";
        out += ind + "gpu_curl_max_speed: " + FormatFloat(gpu.emitter.curlMaxSpeed) + "\n";
        out += ind + "gpu_curl_frequency: " + FormatFloat(gpu.emitter.curlFrequency) + "\n";
        out += ind + "gpu_curl_scroll_speed: " + FormatFloat(gpu.emitter.curlScrollSpeed) + "\n";
        out += ind + "gpu_curl_radius: " + FormatFloat(gpu.emitter.curlRadius) + "\n";
    }
    out += ind + "burst_count: " + std::to_string(gpu.burstCount) + "\n";
    if (gpu.emitPerMeter > 0.0f)
    {
        out += ind + "emit_per_meter: " + FormatFloat(gpu.emitPerMeter) + "\n";
    }
    if (std::fabs(gpu.inheritVelocity) > 1e-4f)
    {
        out += ind + "inherit_velocity: " + FormatFloat(gpu.inheritVelocity) + "\n";
    }
    if (std::fabs(gpu.spinSpeed) > 1e-4f)
    {
        out += ind + "spin_speed: " + FormatFloat(gpu.spinSpeed) + "\n";
    }
    if (!gpu.texture.empty())
    {
        out += ind + "texture: " + gpu.texture + "\n";
    }
}

inline void RenderDistortionSlotYaml(const DistortionSlotSpec &dist, const std::string &ind,
                                     std::string &out)
{
    out += ind + "distortion_type: " + EffectDistortionTypeKeyName(dist.type) + "\n";
    out += ind + "radius: " + FormatFloat(dist.radius) + "\n";
    if (std::fabs(dist.radiusEnd - dist.radius) > 1e-4f ||
        dist.type == EffectDistortionType::Shockwave)
    {
        out += ind + "radius_end: " + FormatFloat(dist.radiusEnd) + "\n";
    }
    out += ind + "height: " + FormatFloat(dist.height) + "\n";
    if (dist.type == EffectDistortionType::HeatBox)
    {
        out += ind + "size: " + FormatVec3(dist.boxSize) + "\n";
    }
    out += ind + "strength: " + FormatFloat(dist.strength) + "\n";
    out += ind + "frequency: " + FormatFloat(dist.frequency) + "\n";
    out += ind + "speed: " + FormatFloat(dist.speed) + "\n";
    out += ind + "dispersion: " + FormatFloat(dist.dispersion) + "\n";
    if (dist.rimHighlight > 1e-4f)
    {
        out += ind + "rim_highlight: " + FormatFloat(dist.rimHighlight) + "\n";
    }
    out += ind + "fade: " + FormatFloat(dist.fade) + "\n";
}

inline void RenderLightSlotYaml(const LightFlashSlotSpec &light, const std::string &ind,
                                std::string &out)
{
    out += ind + "light_color: " + FormatVec3(light.color) + "\n";
    out += ind + "light_intensity: " + FormatFloat(light.intensity) + "\n";
    out += ind + "light_radius: " + FormatFloat(light.radius) + "\n";
    if (light.spot)
    {
        out += ind + "light_spot: true\n";
        out += ind + "light_angle_inner: " + FormatFloat(light.angleInnerDeg) + "\n";
        out += ind + "light_angle_outer: " + FormatFloat(light.angleOuterDeg) + "\n";
    }
    if (light.flickerAmplitude > 1e-4f)
    {
        out += ind + "light_flicker_amp: " + FormatFloat(light.flickerAmplitude) + "\n";
        out += ind + "light_flicker_freq: " + FormatFloat(light.flickerFrequency) + "\n";
    }
    if (std::fabs(light.decayPower - 2.0f) > 1e-4f)
    {
        out += ind + "light_decay_power: " + FormatFloat(light.decayPower) + "\n";
    }
    if (light.lightShafts)
    {
        out += ind + "light_shafts: true\n";
        out += ind + "light_shafts_power: " + FormatFloat(light.lightShaftsPower) + "\n";
        out += ind + "light_shafts_distance: " + FormatFloat(light.lightShaftsDistance) + "\n";
        out += ind + "light_shafts_falloff: " + FormatFloat(light.lightShaftsFalloff) + "\n";
    }
}

inline void RenderEffectSlotYaml(const EffectSlot &slot, const std::string &headIndent,
                                 const std::string &fieldIndent, std::string &out)
{
    out += headIndent + "- name: " + slot.name + "\n";
    out += fieldIndent + "type: " + EffectSlotTypeKeyName(slot.type) + "\n";
    if (!slot.enabled)
    {
        out += fieldIndent + "enabled: false\n";
    }
    out += fieldIndent + "trigger: " + EffectSlotTriggerKeyName(slot.trigger) + "\n";
    if (!slot.attachTag.empty())
    {
        out += fieldIndent + "attach_tag: " + slot.attachTag + "\n";
    }
    out += fieldIndent + "offset: " + FormatVec3(slot.offset) + "\n";
    if (slot.offsetSpace != EffectOffsetSpace::Local)
    {
        out += fieldIndent + "offset_space: " + EffectOffsetSpaceKeyName(slot.offsetSpace) + "\n";
    }
    out += fieldIndent + "direction: " + FormatVec3(slot.direction) + "\n";
    if (slot.directionMode != EffectDirectionMode::Local)
    {
        out += fieldIndent + "direction_mode: " + EffectDirectionModeKeyName(slot.directionMode) + "\n";
    }
    if (std::fabs(slot.scale - 1.0f) > 1e-4f)
    {
        out += fieldIndent + "scale: " + FormatFloat(slot.scale) + "\n";
    }
    if (slot.delay > 1e-4f)
    {
        out += fieldIndent + "delay: " + FormatFloat(slot.delay) + "\n";
    }
    if (slot.duration > 1e-4f)
    {
        out += fieldIndent + "duration: " + FormatFloat(slot.duration) + "\n";
    }
    if (slot.preset != PresetId::None)
    {
        out += fieldIndent + "preset: " + PresetKeyName(slot.preset) + "\n";
    }
    if (slot.type == EffectSlotType::GpuParticles)
    {
        RenderGpuSlotYaml(slot.gpu, fieldIndent, out);
    }
    else if (slot.type == EffectSlotType::VolumetricSmoke)
    {
        RenderSmokeSlotYaml(slot.smoke, fieldIndent, out);
    }
    else if (slot.type == EffectSlotType::Distortion)
    {
        RenderDistortionSlotYaml(slot.distortion, fieldIndent, out);
    }
    else
    {
        RenderLightSlotYaml(slot.light, fieldIndent, out);
    }
    for (const std::string &extra : slot.extraLines)
    {
        out += fieldIndent + extra + "\n";
    }
}

inline void RenderBindingOriginalModifierYaml(const EffectBinding &binding, std::string &out)
{
    if (std::fabs(binding.originalColorScale - 1.0f) > 1e-4f)
    {
        out += "    original_color_scale: " + FormatFloat(binding.originalColorScale) + "\n";
    }
    if (std::fabs(binding.originalEmissiveScale - 1.0f) > 1e-4f)
    {
        out += "    original_emissive_scale: " + FormatFloat(binding.originalEmissiveScale) + "\n";
    }
    if (std::fabs(binding.originalLightColorTint[0] - 1.0f) > 1e-4f ||
        std::fabs(binding.originalLightColorTint[1] - 1.0f) > 1e-4f ||
        std::fabs(binding.originalLightColorTint[2] - 1.0f) > 1e-4f)
    {
        out += "    original_light_color_tint: " + FormatVec3(binding.originalLightColorTint) + "\n";
    }
    if (std::fabs(binding.originalLightIntensityScale - 1.0f) > 1e-4f)
    {
        out += "    original_light_intensity_scale: " +
               FormatFloat(binding.originalLightIntensityScale) + "\n";
    }
    if (std::fabs(binding.originalLightRadiusScale - 1.0f) > 1e-4f)
    {
        out += "    original_light_radius_scale: " +
               FormatFloat(binding.originalLightRadiusScale) + "\n";
    }
}

inline void RenderEffectBindingYaml(const EffectBinding &binding, std::string &out)
{
    out += "  - name: " + (binding.name.empty() ? std::string("effect") : binding.name) + "\n";
    if (!binding.enabled)
    {
        out += "    enabled: false\n";
    }
    out += "    match_type: " + std::string(EffectMatchTypeKeyName(binding.matchType)) + "\n";
    out += "    match: " + binding.match + "\n";
    if (!binding.eventFilter.empty())
    {
        out += "    event_filter: " + binding.eventFilter + "\n";
    }
    if (!binding.previewModel.empty())
    {
        out += "    preview_model: " + binding.previewModel + "\n";
    }
    if (binding.hideOriginal)
    {
        out += "    hide_original: true\n";
    }
    if (binding.keepOriginalLight)
    {
        out += "    keep_original_light: true\n";
    }
    if (std::fabs(binding.scale - 1.0f) > 1e-4f)
    {
        out += "    scale: " + FormatFloat(binding.scale) + "\n";
    }
    RenderBindingOriginalModifierYaml(binding, out);
    for (const std::string &extra : binding.extraLines)
    {
        out += "    " + extra + "\n";
    }
    if (!binding.slots.empty())
    {
        out += "    slots:\n";
        for (const EffectSlot &slot : binding.slots)
        {
            RenderEffectSlotYaml(slot, "      ", "        ", out);
        }
    }
}

} // namespace detail

inline std::string FormatEntityEffectsYaml(const EntityEffectsDocument &doc)
{
    std::string out;
    out += "# Entity, projectile and event effect bindings for QuakeRay.\n";
    out += "# Units: meters, seconds, m/s, degrees and linear SDK radiance.\n";
    out += "version: " + std::to_string(std::max(1, doc.version)) + "\n";

    std::string entityText;
    std::string eventText;
    for (const EffectBinding &binding : doc.bindings)
    {
        std::string &dest = (binding.section == EffectBindingSection::EventBinding) ? eventText
                                                                                    : entityText;
        detail::RenderEffectBindingYaml(binding, dest);
    }

    if (!entityText.empty())
    {
        out += "\nentity_fx:\n" + entityText;
    }
    if (!eventText.empty())
    {
        out += "\nevent_bindings:\n" + eventText;
    }
    return out;
}

inline std::string FormatEffectRecipeDocumentYaml(const EffectRecipeDocument &doc)
{
    std::string out;
    out += "# User-editable effect recipes for QuakeRay Entity FX.\n";
    out += "version: " + std::to_string(std::max(1, doc.version)) + "\n";
    out += "recipes:\n";
    for (const EffectRecipe &recipe : doc.recipes)
    {
        out += "  - name: " + recipe.name + "\n";
        if (!recipe.description.empty())
        {
            out += "    description: " + recipe.description + "\n";
        }
        if (!recipe.category.empty())
        {
            out += "    category: " + recipe.category + "\n";
        }
        out += "    slots:\n";
        for (const EffectSlot &slot : recipe.slots)
        {
            detail::RenderEffectSlotYaml(slot, "      ", "        ", out);
        }
    }
    return out;
}

inline std::string BindingMergeKey(const EffectBinding &binding)
{
    return std::string(EffectMatchTypeKeyName(binding.matchType)) + "|" +
           NormalizeEffectMatchKey(binding.match) + "|" +
           NormalizeEffectMatchKey(binding.eventFilter) + "|" +
           BindingSectionKeyName(binding.section);
}

inline EntityEffectsDocument MergeEntityEffectsDocuments(const EntityEffectsDocument &baseDoc,
                                                         const EntityEffectsDocument &overrideDoc)
{
    EntityEffectsDocument out = baseDoc;
    for (const EffectBinding &ov : overrideDoc.bindings)
    {
        const std::string key = BindingMergeKey(ov);
        bool replaced = false;
        for (EffectBinding &dst : out.bindings)
        {
            if (BindingMergeKey(dst) == key)
            {
                dst = ov;
                replaced = true;
                break;
            }
        }
        if (!replaced)
        {
            out.bindings.push_back(ov);
        }
    }
    return out;
}

// ---- runtime ----

struct EntityObservation
{
    uint64_t    instanceId = 0;
    const char *classname = nullptr;
    const char *model = nullptr;
    const char *particleDecl = nullptr;
    const char *eventTag = nullptr;
    float       origin[3] = {};
    float       prevOrigin[3] = {};
    float       velocity[3] = {};
    float       forward[3] = { 1.0f, 0.0f, 0.0f };
    float       left[3] = { 0.0f, 1.0f, 0.0f };
    float       up[3] = { 0.0f, 0.0f, 1.0f };
    float       surfaceNormal[3] = { 0.0f, 0.0f, 1.0f };
    float       radius = 0.25f;
    float       prevDt = 0.0f;
    float       simulatedTravelMeters = -1.0f; // <0: derive from origin delta; >=0: explicit distance
    uint32_t    cluster = 0;
    bool        hasPrevOrigin = false;
    bool        transformValid = false;
    bool        isStatic = false;
};

struct EventTrigger
{
    const char *eventName = nullptr;
    const char *classname = nullptr;
    const char *model = nullptr;
    const char *particleDecl = nullptr;
    float       origin[3] = {};
    float       direction[3] = { 0.0f, 0.0f, 1.0f };
    float       normal[3] = { 0.0f, 0.0f, 1.0f };
    float       forward[3] = { 1.0f, 0.0f, 0.0f };
    float       left[3] = { 0.0f, 1.0f, 0.0f };
    float       up[3] = { 0.0f, 0.0f, 1.0f };
    float       scale = 1.0f;
    uint32_t    cluster = 0;
    bool        transformValid = false;
};

struct EntityEffectHostCallbacks
{
    bool (*pointInSolid)(const float posMeters[3], void *user) = nullptr;
    uint32_t (*clusterAt)(const float posMeters[3], void *user) = nullptr;
    bool (*resolveAttachTag)(const char *tag, const EntityObservation &obs,
                             float outLocalOffsetMeters[3], void *user) = nullptr;
    QrMaterial (*resolveTextureMaterial)(const char *texturePath, void *user) = nullptr;
    void *user = nullptr;
};

struct OriginalEffectModifiers
{
    bool  matched = false;
    bool  hideOriginal = false;
    bool  keepOriginalLight = false;
    float colorScale = 1.0f;
    float emissiveScale = 1.0f;
    float lightColorTint[3] = { 1.0f, 1.0f, 1.0f };
    float lightIntensityScale = 1.0f;
    float lightRadiusScale = 1.0f;
};

struct EntityEffectLightOutput
{
    uint64_t uniqueID = 0;
    float    position[3] = {};
    float    direction[3] = { 0.0f, 0.0f, 1.0f };
    float    color[3] = { 1.0f, 1.0f, 1.0f };
    float    radius = 0.2f;
    bool     spot = false;
    float    angleInner = 0.0f;
    float    angleOuter = 0.785f;
    bool     lightShafts = false;
    float    lightShaftsPower = 1.0f;
    float    lightShaftsDistance = 0.0f;
    float    lightShaftsFalloff = 1.0f;
};

class EntityEffectsRuntime
{
public:
    EntityEffectsRuntime() = default;

    // ---- document & hot-reload configuration ----

    void SetBaseDocument(const EntityEffectsDocument &doc)
    {
        baseDoc_ = doc;
        if (watchPaths_.empty())
        {
            doc_ = baseDoc_;
            CompileAndPublish();
        }
    }

    void SetDocument(const EntityEffectsDocument &doc)
    {
        doc_ = doc;
        CompileAndPublish();
    }

    const EntityEffectsDocument &Document() const { return doc_; }
    void SetHostCallbacks(const EntityEffectHostCallbacks &cb) { host_ = cb; }
    void SeedRandom(uint32_t seed) { rng_ = seed ? seed : 1u; }
    void SetVisualScale(float scale) { visualScale_ = std::clamp(scale, 0.01f, 100.0f); }
    float VisualScale() const { return visualScale_; }

    void SetWatchPaths(std::vector<std::string> baseToOverridePaths)
    {
        watchPaths_ = std::move(baseToOverridePaths);
        nextPollTime_ = 0.0;
        RefreshWatchStamps();
    }

    uint64_t Revision() const { return revision_.load(std::memory_order_acquire); }
    uint64_t ReloadCount() const { return reloadCount_.load(std::memory_order_acquire); }

    bool ReloadNow(std::string *outSummary = nullptr)
    {
        EntityEffectsDocument merged = baseDoc_;
        bool loadedAny = !baseDoc_.bindings.empty();
        size_t loadedFiles = 0;
        std::vector<FileStamp> newStamps;
        newStamps.reserve(watchPaths_.size());

        for (const std::string &path : watchPaths_)
        {
            FileStamp stamp = QueryStamp(path);
            newStamps.push_back(stamp);
            if (!stamp.exists)
            {
                continue;
            }
            std::string text;
            if (!ReadTextFile(path, text))
            {
                if (outSummary)
                {
                    *outSummary = "entity effects: cannot read " + path;
                }
                return false;
            }
            EntityEffectsDocument parsed;
            if (!ParseEntityEffectsYaml(text, parsed))
            {
                if (outSummary)
                {
                    *outSummary = "entity effects: parse error in " + path;
                }
                return false;
            }
            if (!loadedAny)
            {
                merged = std::move(parsed);
                loadedAny = true;
            }
            else
            {
                merged = MergeEntityEffectsDocuments(merged, parsed);
            }
            ++loadedFiles;
        }

        lastStamps_ = std::move(newStamps);
        if (loadedAny)
        {
            doc_ = std::move(merged);
            CompileAndPublish();
            reloadCount_.fetch_add(1u, std::memory_order_release);
        }
        else if (!doc_.bindings.empty())
        {
            doc_ = {};
            CompileAndPublish();
        }
        if (outSummary)
        {
            *outSummary = "entity effects: reloaded " + std::to_string(doc_.bindings.size()) +
                          " binding(s) from " + std::to_string(loadedFiles) + " file(s)";
        }
        return true;
    }

    bool PollHotReload(double nowSeconds, float intervalSeconds = 0.25f,
                       std::string *outSummary = nullptr)
    {
        if (watchPaths_.empty())
        {
            return false;
        }
        if (nextPollTime_ > 0.0 && nowSeconds < nextPollTime_)
        {
            return false;
        }
        nextPollTime_ = nowSeconds + std::max(0.05, double(intervalSeconds));

        bool changed = false;
        if (lastStamps_.size() != watchPaths_.size())
        {
            changed = true;
        }
        else
        {
            for (size_t i = 0; i < watchPaths_.size(); ++i)
            {
                const FileStamp cur = QueryStamp(watchPaths_[i]);
                if (cur.exists != lastStamps_[i].exists || cur.size != lastStamps_[i].size ||
                    cur.mtime != lastStamps_[i].mtime)
                {
                    changed = true;
                    break;
                }
            }
        }
        if (!changed)
        {
            return false;
        }
        return ReloadNow(outSummary);
    }

    // ---- lock-free queries (safe from parallel draw tasks) ----

    bool ShouldHideOriginal(const char *classname, const char *model, const char *particleDecl,
                            const char *eventTag = nullptr, bool *outKeepLight = nullptr) const
    {
        if (outKeepLight)
        {
            *outKeepLight = false;
        }
        const CompiledTable *t = table_.load(std::memory_order_acquire);
        if (!t)
        {
            return false;
        }
        const std::string cls = detail::Lowercase(detail::Trim(classname ? classname : ""));
        const std::string mdl = NormalizeEffectMatchKey(model ? model : "");
        const std::string decl = NormalizeEffectMatchKey(particleDecl ? particleDecl : "");
        const std::string ev = NormalizeEffectMatchKey(eventTag ? eventTag : "");

        std::vector<size_t> cand;
        GatherMatchingRules(*t, cls, mdl, decl, "", cand);
        for (size_t idx : cand)
        {
            const CompiledRule &rule = t->rules[idx];
            if (!rule.binding.hideOriginal)
            {
                continue;
            }
            if (!MatchEventFilter(rule.filterNorm, ev))
            {
                continue;
            }
            if (outKeepLight)
            {
                *outKeepLight = rule.binding.keepOriginalLight;
            }
            return true;
        }
        return false;
    }

    OriginalEffectModifiers QueryOriginalModifiers(const char *classname, const char *model,
                                                   const char *particleDecl,
                                                   const char *eventTag = nullptr) const
    {
        OriginalEffectModifiers out;
        const CompiledTable *t = table_.load(std::memory_order_acquire);
        if (!t)
        {
            return out;
        }
        const std::string cls = detail::Lowercase(detail::Trim(classname ? classname : ""));
        const std::string mdl = NormalizeEffectMatchKey(model ? model : "");
        const std::string decl = NormalizeEffectMatchKey(particleDecl ? particleDecl : "");
        const std::string ev = NormalizeEffectMatchKey(eventTag ? eventTag : "");

        std::vector<size_t> cand;
        GatherMatchingRules(*t, cls, mdl, decl, "", cand);
        for (size_t idx : cand)
        {
            const CompiledRule &rule = t->rules[idx];
            if (!MatchEventFilter(rule.filterNorm, ev))
            {
                continue;
            }
            out.matched = true;
            out.hideOriginal = out.hideOriginal || rule.binding.hideOriginal;
            out.keepOriginalLight = out.keepOriginalLight || rule.binding.keepOriginalLight;
            out.colorScale *= rule.binding.originalColorScale;
            out.emissiveScale *= rule.binding.originalEmissiveScale;
            out.lightColorTint[0] *= rule.binding.originalLightColorTint[0];
            out.lightColorTint[1] *= rule.binding.originalLightColorTint[1];
            out.lightColorTint[2] *= rule.binding.originalLightColorTint[2];
            out.lightIntensityScale *= rule.binding.originalLightIntensityScale;
            out.lightRadiusScale *= rule.binding.originalLightRadiusScale;
        }
        return out;
    }

    bool ShouldHideEvent(const char *eventName, const char *particleDecl,
                         bool *outKeepLight = nullptr) const
    {
        if (outKeepLight)
        {
            *outKeepLight = false;
        }
        const CompiledTable *t = table_.load(std::memory_order_acquire);
        if (!t)
        {
            return false;
        }
        const std::string ev = NormalizeEffectMatchKey(eventName ? eventName : "");
        const std::string decl = NormalizeEffectMatchKey(particleDecl ? particleDecl : "");
        std::vector<size_t> cand;
        GatherMatchingRules(*t, "", "", decl, ev, cand);
        for (size_t idx : cand)
        {
            const CompiledRule &rule = t->rules[idx];
            if (!rule.binding.hideOriginal)
            {
                continue;
            }
            if (MatchesEvent(rule, ev, decl))
            {
                if (outKeepLight)
                {
                    *outKeepLight = rule.binding.keepOriginalLight;
                }
                return true;
            }
        }
        return false;
    }

    bool HasBindingFor(EffectBindingSection section, const char *classname, const char *model,
                       const char *particleDecl, const char *eventName = nullptr) const
    {
        const CompiledTable *t = table_.load(std::memory_order_acquire);
        if (!t)
        {
            return false;
        }
        const std::string cls = detail::Lowercase(detail::Trim(classname ? classname : ""));
        const std::string mdl = NormalizeEffectMatchKey(model ? model : "");
        const std::string decl = NormalizeEffectMatchKey(particleDecl ? particleDecl : "");
        const std::string ev = NormalizeEffectMatchKey(eventName ? eventName : "");
        for (const CompiledRule &rule : t->rules)
        {
            if (rule.binding.section != section)
            {
                continue;
            }
            if (section == EffectBindingSection::EntityFx)
            {
                if (MatchesObservation(rule, cls, mdl, decl))
                {
                    return true;
                }
            }
            else if (MatchesEvent(rule, ev, decl) || MatchesObservation(rule, cls, mdl, decl))
            {
                return true;
            }
        }
        return false;
    }

    bool HasActiveBindings() const
    {
        const CompiledTable *t = table_.load(std::memory_order_acquire);
        return t != nullptr && t->hasActive;
    }

    // ---- simulation per frame ----

    void TriggerEvent(double simTime, const EventTrigger &trigger)
    {
        (void)simTime;
        const CompiledTable *t = table_.load(std::memory_order_acquire);
        if (!t)
        {
            return;
        }
        const std::string ev = NormalizeEffectMatchKey(trigger.eventName ? trigger.eventName : "");
        const std::string cls = detail::Lowercase(detail::Trim(trigger.classname ? trigger.classname : ""));
        const std::string mdl = NormalizeEffectMatchKey(trigger.model ? trigger.model : "");
        const std::string decl = NormalizeEffectMatchKey(trigger.particleDecl ? trigger.particleDecl : "");

        std::vector<size_t> cand;
        GatherMatchingRules(*t, cls, mdl, decl, ev, cand);
        for (size_t idx : cand)
        {
            const CompiledRule &rule = t->rules[idx];
            if (!RuleAcceptsTrigger(rule, ev, cls, mdl, decl))
            {
                continue;
            }
            QueueTriggeredRuleSlots(rule, trigger);
        }
    }

    void Step(double simTime, float dt, bool frozen, const float camPosMeters[3],
              const EntityObservation *obs = nullptr, size_t obsCount = 0)
    {
        if (!watchPaths_.empty())
        {
            PollHotReload(simTime, 0.25f, nullptr);
        }
        if (camPosMeters)
        {
            cam_ = Vec3{ camPosMeters[0], camPosMeters[1], camPosMeters[2] };
        }
        const float dtc = frozen ? 0.0f : std::clamp(dt, 0.0f, 0.1f);
        lastSimTime_ = simTime;
        ++step_;

        frameGpuEmitters_.clear();
        frameVectorFields_.clear();
        frameSmokeEmitters_.clear();
        frameDistortions_.clear();
        frameLights_.clear();
        pendingBursts_.clear();

        ObserveEntities(simTime, dtc, obs, obsCount);
        AdvanceTimedEffects(dtc);
        AdvanceSmokePuffs(dtc);
    }

    void Reset()
    {
        entities_.clear();
        timedEffects_.clear();
        puffs_.clear();
        pendingBursts_.clear();
        frameSmokeEmitters_.clear();
        frameDistortions_.clear();
        frameLights_.clear();
        step_ = 0;
    }

    // ---- outputs ----

    void BuildSmokeBatches(std::vector<Runtime::SmokeBatch> &out) const
    {
        out.clear();
        if (puffs_.empty())
        {
            return;
        }
        std::vector<uint32_t> order(puffs_.size());
        for (uint32_t i = 0; i < order.size(); ++i)
        {
            order[i] = i;
        }
        std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
            const Vec3 da = puffs_[a].pos - cam_;
            const Vec3 db = puffs_[b].pos - cam_;
            return Dot(da, da) > Dot(db, db);
        });

        static const float kCorners[6][2] = {
            { -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, -1 }, { 1, 1 }, { -1, 1 }
        };
        for (uint32_t idx : order)
        {
            const Puff &p = puffs_[idx];
            const float age01 = std::clamp(p.age / std::max(p.life, 1e-3f), 0.0f, 1.0f);
            if (age01 >= 1.0f || p.alpha <= 1e-4f)
            {
                continue;
            }
            if (out.empty() || std::memcmp(out.back().noise, p.noise, sizeof(p.noise)) != 0 ||
                std::memcmp(out.back().look, p.look, sizeof(p.look)) != 0)
            {
                out.emplace_back();
                std::memcpy(out.back().noise, p.noise, sizeof(p.noise));
                std::memcpy(out.back().look, p.look, sizeof(p.look));
            }
            const float size = std::max(0.01f, p.sizeStart + (p.sizeEnd - p.sizeStart) * age01);
            const uint32_t packed = PackSmokeColor(p.color[0], p.color[1], p.color[2]);
            for (int c = 0; c < 6; ++c)
            {
                QrVertex v = {};
                v.position[0] = p.pos.x;
                v.position[1] = p.pos.y;
                v.position[2] = p.pos.z;
                v.packedColor = packed;
                v.texCoord[0] = kCorners[c][0];
                v.texCoord[1] = kCorners[c][1];
                v.normal[0] = age01;
                v.normal[1] = size;
                v.normal[2] = p.seed;
                v.texCoordLayer1[0] = p.alpha;
                v.texCoordLayer1[1] = p.density;
                v.cluster = p.cluster;
                out.back().vertices.push_back(v);
            }
        }
    }

    QrResult SubmitSmoke(QrInstance instance) const
    {
        if (instance == nullptr)
        {
            return QR_SUCCESS;
        }
        std::vector<Runtime::SmokeBatch> batches;
        BuildSmokeBatches(batches);
        for (const Runtime::SmokeBatch &b : batches)
        {
            QrRasterizedGeometryUploadInfo info = {};
            info.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT;
            info.vertexCount = static_cast<uint32_t>(b.vertices.size());
            info.pVertices = b.vertices.data();
            info.transform.matrix[0][0] = 1.0f;
            info.transform.matrix[1][1] = 1.0f;
            info.transform.matrix[2][2] = 1.0f;
            info.color.data[0] = info.color.data[1] = info.color.data[2] = info.color.data[3] = 1.0f;
            info.material = QR_NO_MATERIAL;
            info.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE |
                                 QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST |
                                 QR_RASTERIZED_GEOMETRY_STATE_SMOKE;
            info.blendFuncSrc = QR_BLEND_FACTOR_ONE;
            info.blendFuncDst = QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            for (int i = 0; i < 4; ++i)
            {
                info.smokeNoise.data[i] = b.noise[i];
                info.smokeLook.data[i] = b.look[i];
            }
            const QrResult r = qrUploadRasterizedGeometry(instance, &info, nullptr, nullptr);
            if (r != QR_SUCCESS)
            {
                return r;
            }
        }
        return QR_SUCCESS;
    }

    void CollectGpuEmitters(std::vector<QrParticleEmitterInfo> &appendTo,
                            std::vector<QrVectorFieldVolume> &appendFields,
                            size_t maxTotalEmitters = kMaxGpuEmitters) const
    {
        if (appendTo.size() < maxTotalEmitters && !frameGpuEmitters_.empty())
        {
            const size_t remaining = maxTotalEmitters - appendTo.size();
            if (frameGpuEmitters_.size() <= remaining)
            {
                for (const FrameGpuEmitter &e : frameGpuEmitters_)
                {
                    appendTo.push_back(e.emitter);
                }
            }
            else
            {
                const std::vector<size_t> order = SortIndicesByDistSq(
                    frameGpuEmitters_.size(), [&](size_t i) {
                        return DistSqToCam(frameGpuEmitters_[i].emitter.burst.origin.data);
                    });
                for (size_t k = 0; k < remaining; ++k)
                {
                    appendTo.push_back(frameGpuEmitters_[order[k]].emitter);
                }
            }
        }
        if (appendFields.size() < QR_MAX_VECTOR_FIELD_VOLUMES && !frameVectorFields_.empty())
        {
            const size_t remaining = QR_MAX_VECTOR_FIELD_VOLUMES - appendFields.size();
            if (frameVectorFields_.size() <= remaining)
            {
                for (const QrVectorFieldVolume &vf : frameVectorFields_)
                {
                    appendFields.push_back(vf);
                }
            }
            else
            {
                const std::vector<size_t> order = SortIndicesByDistSq(
                    frameVectorFields_.size(), [&](size_t i) {
                        const float p[3] = {
                            frameVectorFields_[i].worldFromLocal.matrix[0][3],
                            frameVectorFields_[i].worldFromLocal.matrix[1][3],
                            frameVectorFields_[i].worldFromLocal.matrix[2][3],
                        };
                        return DistSqToCam(p);
                    });
                for (size_t k = 0; k < remaining; ++k)
                {
                    appendFields.push_back(frameVectorFields_[order[k]]);
                }
            }
        }
    }

    void TakeBursts(std::vector<QrParticleBurstInfo> &appendTo)
    {
        appendTo.insert(appendTo.end(), pendingBursts_.begin(), pendingBursts_.end());
        pendingBursts_.clear();
    }

    QrResult SubmitBursts(QrInstance instance)
    {
        if (instance == nullptr)
        {
            return QR_SUCCESS;
        }
        QrResult lastResult = QR_SUCCESS;
        for (const QrParticleBurstInfo &b : pendingBursts_)
        {
            const QrResult r = qrSpawnParticleBurst(instance, &b);
            if (r != QR_SUCCESS && lastResult == QR_SUCCESS)
            {
                lastResult = r;
            }
        }
        pendingBursts_.clear();
        return lastResult;
    }

    void CollectDistortions(std::vector<QrDistortionPrimitive> &appendTo,
                            size_t maxTotal = QR_MAX_DISTORTION_PRIMITIVES) const
    {
        if (appendTo.size() >= maxTotal || frameDistortions_.empty())
        {
            return;
        }
        const size_t remaining = maxTotal - appendTo.size();
        if (frameDistortions_.size() <= remaining)
        {
            for (const QrDistortionPrimitive &d : frameDistortions_)
            {
                appendTo.push_back(d);
            }
            return;
        }
        const std::vector<size_t> order = SortIndicesByDistSq(
            frameDistortions_.size(), [&](size_t i) {
                return DistSqToCam(frameDistortions_[i].position.data);
            });
        for (size_t k = 0; k < remaining; ++k)
        {
            appendTo.push_back(frameDistortions_[order[k]]);
        }
    }

    void CollectLights(std::vector<EntityEffectLightOutput> &appendTo,
                       size_t maxTotal = kEntityFxMaxLightFlashes) const
    {
        if (appendTo.size() >= maxTotal || frameLights_.empty())
        {
            return;
        }
        const size_t remaining = maxTotal - appendTo.size();
        if (frameLights_.size() <= remaining)
        {
            for (const EntityEffectLightOutput &l : frameLights_)
            {
                appendTo.push_back(l);
            }
            return;
        }
        const std::vector<size_t> order = SortIndicesByDistSq(
            frameLights_.size(), [&](size_t i) {
                return DistSqToCam(frameLights_[i].position);
            });
        for (size_t k = 0; k < remaining; ++k)
        {
            appendTo.push_back(frameLights_[order[k]]);
        }
    }

    QrResult SubmitLights(QrInstance instance) const
    {
        if (instance == nullptr || frameLights_.empty())
        {
            return QR_SUCCESS;
        }
        const size_t limit = std::min(frameLights_.size(), size_t(kEntityFxMaxLightFlashes));
        std::vector<size_t> order;
        if (frameLights_.size() > limit)
        {
            order = SortIndicesByDistSq(
                frameLights_.size(), [&](size_t i) {
                    return DistSqToCam(frameLights_[i].position);
                });
        }
        for (size_t k = 0; k < limit; ++k)
        {
            const EntityEffectLightOutput &l = frameLights_[order.empty() ? k : order[k]];
            if (l.spot)
            {
                QrSpotLightUploadInfo info = {};
                info.uniqueID = l.uniqueID;
                info.color = { { l.color[0], l.color[1], l.color[2] } };
                info.position = { { l.position[0], l.position[1], l.position[2] } };
                info.direction = { { l.direction[0], l.direction[1], l.direction[2] } };
                info.radius = l.radius;
                info.angleInner = l.angleInner;
                info.angleOuter = l.angleOuter;
                info.lightShafts = l.lightShafts ? QR_TRUE : QR_FALSE;
                info.lightShaftsPower = l.lightShaftsPower;
                info.lightShaftsDistance = l.lightShaftsDistance;
                info.lightShaftsFalloff = l.lightShaftsFalloff;
                const QrResult r = qrUploadSpotLight(instance, &info);
                if (r != QR_SUCCESS)
                {
                    return r;
                }
            }
            else
            {
                QrSphericalLightUploadInfo info = {};
                info.uniqueID = l.uniqueID;
                info.color = { { l.color[0], l.color[1], l.color[2] } };
                info.position = { { l.position[0], l.position[1], l.position[2] } };
                info.radius = l.radius;
                info.lightShafts = l.lightShafts ? QR_TRUE : QR_FALSE;
                info.lightShaftsPower = l.lightShaftsPower;
                info.lightShaftsDistance = l.lightShaftsDistance;
                info.lightShaftsFalloff = l.lightShaftsFalloff;
                const QrResult r = qrUploadSphericalLight(instance, &info);
                if (r != QR_SUCCESS)
                {
                    return r;
                }
            }
        }
        return QR_SUCCESS;
    }

    bool HasActiveEffects() const
    {
        return HasActiveBindings() || !puffs_.empty() || !timedEffects_.empty() ||
               !frameGpuEmitters_.empty() || !frameDistortions_.empty() ||
               !frameLights_.empty() || !pendingBursts_.empty();
    }

    size_t LivePuffs() const { return puffs_.size(); }
    size_t ActiveEmitters() const { return frameGpuEmitters_.size(); }
    size_t ActiveLights() const { return frameLights_.size(); }
    size_t ActiveDistortions() const { return frameDistortions_.size(); }
    uint64_t DroppedPuffs() const { return dropped_; }

private:
    struct FileStamp
    {
        bool exists = false;
        std::filesystem::file_time_type mtime{};
        std::uintmax_t size = 0;

        bool operator==(const FileStamp &) const = default;
    };

    struct CompiledRule
    {
        EffectBinding binding;
        std::string   matchNorm;
        std::string   filterNorm;
        bool          isGlob = false;
    };

    struct CompiledTable
    {
        std::vector<CompiledRule> rules;
        std::unordered_map<std::string, std::vector<size_t>> entityByClass;
        std::unordered_map<std::string, std::vector<size_t>> entityByModel;
        std::unordered_map<std::string, std::vector<size_t>> entityByParticle;
        std::unordered_map<std::string, std::vector<size_t>> eventByEvent;
        std::unordered_map<std::string, std::vector<size_t>> eventByParticle;
        std::unordered_map<std::string, std::vector<size_t>> eventByClass;
        std::unordered_map<std::string, std::vector<size_t>> eventByModel;
        std::vector<size_t> entityGlobs;
        std::vector<size_t> eventGlobs;
        bool hasActive = false;
    };

    struct EntityState
    {
        uint64_t lastStep = 0;
        float    lastOrigin[3] = {};
        float    velocity[3] = {};
        float    forward[3] = { 1.0f, 0.0f, 0.0f };
        float    left[3] = { 0.0f, 1.0f, 0.0f };
        float    up[3] = { 0.0f, 0.0f, 1.0f };
        float    surfaceNormal[3] = { 0.0f, 0.0f, 1.0f };
        float    radius = 0.25f;
        uint32_t cluster = 0;
        std::string classname;
        std::string model;
        std::string particleDecl;
        std::string eventTag;
        std::unordered_map<uint32_t, float> trailAccums;
        std::unordered_map<uint32_t, float> smokeAccums;
    };

    struct SlotPose
    {
        Vec3     origin;
        Vec3     direction = { 1.0f, 0.0f, 0.0f };
        Vec3     velocity;
        Vec3     forward = { 1.0f, 0.0f, 0.0f };
        Vec3     left = { 0.0f, 1.0f, 0.0f };
        Vec3     up = { 0.0f, 0.0f, 1.0f };
        Vec3     normal = { 0.0f, 0.0f, 1.0f };
        float    scale = 1.0f;
        uint32_t cluster = 0;
    };

    struct SlotSpawnFrame
    {
        const float *origin = nullptr;
        const float *direction = nullptr;
        const float *forward = nullptr;
        const float *left = nullptr;
        const float *up = nullptr;
        const float *normal = nullptr;
        const float *velocity = nullptr;
        uint32_t cluster = 0;
    };

    struct ActiveTimedEffect
    {
        EffectSlot slot;
        float      bindingScale = 1.0f;
        float      delayRemaining = 0.0f;
        float      elapsed = 0.0f;
        float      duration = 0.0f;
        bool       started = false;
        float      origin[3] = {};
        float      direction[3] = { 0.0f, 0.0f, 1.0f };
        float      forward[3] = { 1.0f, 0.0f, 0.0f };
        float      left[3] = { 0.0f, 1.0f, 0.0f };
        float      up[3] = { 0.0f, 0.0f, 1.0f };
        float      normal[3] = { 0.0f, 0.0f, 1.0f };
        uint32_t   cluster = 0;
        uint64_t   uid = 0;
        float      smokeAccum = 0.0f;
    };

    struct Puff
    {
        Vec3     pos = {};
        Vec3     vel = {};
        float    age = 0.0f;
        float    life = 1.0f;
        float    sizeStart = 0.2f;
        float    sizeEnd = 1.0f;
        float    alpha = 0.8f;
        float    density = 1.5f;
        float    seed = 0.0f;
        float    drag = 2.0f;
        float    buoyancy = 0.0f;
        float    color[3] = { 1.0f, 1.0f, 1.0f };
        float    noise[4] = { 2.0f, 4.0f, 4.0f, 0.2f };
        float    look[4] = { 1.0f, 0.25f, 2.0f, 1.0f };
        uint32_t cluster = 0;
    };

    struct FrameGpuEmitter
    {
        QrParticleEmitterInfo emitter = {};
        QrVectorFieldVolume   curlField = {};
        bool                  hasCurl = false;
    };

    static bool ReadTextFile(const std::string &path, std::string &out)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file.good())
        {
            return false;
        }
        std::ostringstream ss;
        ss << file.rdbuf();
        out = ss.str();
        return true;
    }

    static FileStamp QueryStamp(const std::string &path)
    {
        FileStamp stamp;
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec))
        {
            return stamp;
        }
        stamp.exists = true;
        stamp.mtime = std::filesystem::last_write_time(path, ec);
        const auto sz = std::filesystem::file_size(path, ec);
        stamp.size = ec ? 0u : sz;
        return stamp;
    }

    void RefreshWatchStamps()
    {
        lastStamps_.clear();
        lastStamps_.reserve(watchPaths_.size());
        for (const std::string &path : watchPaths_)
        {
            lastStamps_.push_back(QueryStamp(path));
        }
    }

    static bool HasGlobChars(std::string_view s)
    {
        return s.find('*') != std::string_view::npos || s.find('?') != std::string_view::npos;
    }

    static bool RuleAcceptsTrigger(const CompiledRule &rule, const std::string &ev,
                                   const std::string &cls, const std::string &mdl,
                                   const std::string &decl)
    {
        const bool entityRule = rule.binding.section == EffectBindingSection::EntityFx;
        if (!entityRule && rule.binding.section != EffectBindingSection::EventBinding)
        {
            return false;
        }
        if (entityRule && !MatchEventFilter(rule.filterNorm, ev))
        {
            return false;
        }
        return MatchesEvent(rule, ev, decl) || MatchesObservation(rule, cls, mdl, decl);
    }

    void QueueTriggeredRuleSlots(const CompiledRule &rule, const EventTrigger &trigger)
    {
        const bool entityRule = rule.binding.section == EffectBindingSection::EntityFx;
        SlotSpawnFrame frame;
        frame.origin = trigger.origin;
        frame.direction = trigger.direction;
        frame.forward = trigger.forward;
        frame.left = trigger.left;
        frame.up = trigger.up;
        frame.normal = trigger.normal;
        frame.cluster = trigger.cluster;
        for (const EffectSlot &slot : rule.binding.slots)
        {
            if (!slot.enabled)
            {
                continue;
            }
            if (entityRule)
            {
                if (slot.trigger != EffectSlotTrigger::OnImpact)
                {
                    continue;
                }
            }
            else if (slot.trigger == EffectSlotTrigger::TrailDistance)
            {
                continue;
            }
            QueueTimedEffect(slot, rule.binding.scale * trigger.scale, frame, slot.delay, 0.0f);
        }
    }

    static CompiledRule MakeCompiledRule(const EffectBinding &b)
    {
        CompiledRule rule;
        rule.binding = b;
        rule.matchNorm = NormalizeEffectMatchKey(b.match);
        rule.filterNorm = NormalizeEffectMatchKey(b.eventFilter);
        rule.isGlob = HasGlobChars(rule.matchNorm) || HasGlobChars(rule.filterNorm);
        return rule;
    }

    static void PushRuleAliases(std::unordered_map<std::string, std::vector<size_t>> &map,
                                const std::string &norm, size_t idx, bool addStem)
    {
        const std::string base = BasenameOfNormalizedPath(norm);
        if (!base.empty() && base != norm)
        {
            map[base].push_back(idx);
        }
        if (!addStem)
        {
            return;
        }
        const std::string stem = StemOfNormalizedPath(norm);
        if (!stem.empty() && stem != norm && stem != base)
        {
            map[stem].push_back(idx);
        }
    }

    static void IndexEntityRule(CompiledTable &table, const CompiledRule &rule, size_t idx)
    {
        const EffectMatchType type = rule.binding.matchType;
        if (type == EffectMatchType::Classname)
        {
            table.entityByClass[rule.matchNorm].push_back(idx);
        }
        else if (type == EffectMatchType::Model)
        {
            table.entityByModel[rule.matchNorm].push_back(idx);
            PushRuleAliases(table.entityByModel, rule.matchNorm, idx, true);
        }
        else if (type == EffectMatchType::ParticleDecl)
        {
            table.entityByParticle[rule.matchNorm].push_back(idx);
            PushRuleAliases(table.entityByParticle, rule.matchNorm, idx, false);
        }
        if (rule.isGlob)
        {
            table.entityGlobs.push_back(idx);
        }
    }

    static void IndexEventRule(CompiledTable &table, const CompiledRule &rule, size_t idx)
    {
        const EffectMatchType type = rule.binding.matchType;
        if (type == EffectMatchType::Event)
        {
            table.eventByEvent[rule.matchNorm].push_back(idx);
        }
        else if (type == EffectMatchType::ParticleDecl)
        {
            table.eventByParticle[rule.matchNorm].push_back(idx);
            PushRuleAliases(table.eventByParticle, rule.matchNorm, idx, false);
        }
        else if (type == EffectMatchType::Classname)
        {
            table.eventByClass[rule.matchNorm].push_back(idx);
        }
        else if (type == EffectMatchType::Model)
        {
            table.eventByModel[rule.matchNorm].push_back(idx);
            PushRuleAliases(table.eventByModel, rule.matchNorm, idx, true);
        }
        if (rule.isGlob)
        {
            table.eventGlobs.push_back(idx);
        }
    }

    void CompileAndPublish()
    {
        auto table = std::make_unique<CompiledTable>();
        for (const EffectBinding &b : doc_.bindings)
        {
            if (!b.enabled)
            {
                continue;
            }
            CompiledRule rule = MakeCompiledRule(b);
            const size_t idx = table->rules.size();
            table->rules.push_back(rule);
            if (b.section == EffectBindingSection::EntityFx)
            {
                IndexEntityRule(*table, rule, idx);
            }
            else
            {
                IndexEventRule(*table, rule, idx);
            }
        }
        table->hasActive = !table->rules.empty();
        const CompiledTable *fresh = table.get();
        retired_.push_back(std::move(table));
        table_.store(fresh, std::memory_order_release);
        if (retired_.size() > 3)
        {
            retired_.erase(retired_.begin());
        }
        revision_.fetch_add(1u, std::memory_order_release);
    }

    static bool MatchesObservation(const CompiledRule &rule, const std::string &cls,
                                   const std::string &mdl, const std::string &decl)
    {
        const std::string &pat = rule.matchNorm;
        if (pat.empty())
        {
            return false;
        }
        switch (rule.binding.matchType)
        {
        case EffectMatchType::Classname:
            return !cls.empty() && (cls == pat || (rule.isGlob && GlobMatch(pat, cls)));
        case EffectMatchType::Model:
            return !mdl.empty() && MatchEffectPattern(EffectMatchType::Model, pat, mdl);
        case EffectMatchType::ParticleDecl:
            return !decl.empty() && MatchEffectPattern(EffectMatchType::ParticleDecl, pat, decl);
        case EffectMatchType::Event:
        default:
            return false;
        }
    }

    static bool MatchesEvent(const CompiledRule &rule, const std::string &ev,
                             const std::string &decl)
    {
        const std::string &pat = rule.matchNorm;
        if (pat.empty())
        {
            return false;
        }
        switch (rule.binding.matchType)
        {
        case EffectMatchType::Event:
            return !ev.empty() && (ev == pat || (rule.isGlob && GlobMatch(pat, ev)));
        case EffectMatchType::ParticleDecl:
            return !decl.empty() && MatchEffectPattern(EffectMatchType::ParticleDecl, pat, decl);
        default:
            return false;
        }
    }

    static void GatherMatchingRules(const CompiledTable &t, const std::string &cls,
                                    const std::string &mdl, const std::string &decl,
                                    const std::string &ev, std::vector<size_t> &out)
    {
        out.clear();
        auto add = [&](size_t idx) {
            if (std::find(out.begin(), out.end(), idx) == out.end())
            {
                out.push_back(idx);
            }
        };
        auto lookup = [&](const std::unordered_map<std::string, std::vector<size_t>> &map,
                          const std::string &key, const std::string &value) {
            if (value.empty())
            {
                return;
            }
            const auto it = map.find(key);
            if (it != map.end())
            {
                for (size_t idx : it->second)
                {
                    add(idx);
                }
            }
        };
        lookup(t.entityByClass, cls, cls);
        if (!mdl.empty())
        {
            lookup(t.entityByModel, mdl, mdl);
            lookup(t.entityByModel, BasenameOfNormalizedPath(mdl), mdl);
            lookup(t.entityByModel, StemOfNormalizedPath(mdl), mdl);
        }
        if (!decl.empty())
        {
            lookup(t.entityByParticle, decl, decl);
            lookup(t.entityByParticle, BasenameOfNormalizedPath(decl), decl);
            lookup(t.entityByParticle, StemOfNormalizedPath(decl), decl);
        }
        lookup(t.eventByEvent, ev, ev);
        if (!decl.empty())
        {
            lookup(t.eventByParticle, decl, decl);
            lookup(t.eventByParticle, BasenameOfNormalizedPath(decl), decl);
            lookup(t.eventByParticle, StemOfNormalizedPath(decl), decl);
        }
        lookup(t.eventByClass, cls, cls);
        if (!mdl.empty())
        {
            lookup(t.eventByModel, mdl, mdl);
            lookup(t.eventByModel, BasenameOfNormalizedPath(mdl), mdl);
            lookup(t.eventByModel, StemOfNormalizedPath(mdl), mdl);
        }
        for (size_t idx : t.entityGlobs)
        {
            if (MatchesObservation(t.rules[idx], cls, mdl, decl))
            {
                add(idx);
            }
        }
        for (size_t idx : t.eventGlobs)
        {
            if (MatchesEvent(t.rules[idx], ev, decl) || MatchesObservation(t.rules[idx], cls, mdl, decl))
            {
                add(idx);
            }
        }
    }

    SlotPose ComputeSlotPose(const EffectSlot &slot, float bindingScale,
                             const SlotSpawnFrame &frame,
                             const float attachOffset[3] = nullptr) const
    {
        SlotPose pose;
        const Vec3 fwd = Normalized({ frame.forward[0], frame.forward[1], frame.forward[2] },
                                    { 1.0f, 0.0f, 0.0f });
        const Vec3 lft = Normalized({ frame.left[0], frame.left[1], frame.left[2] },
                                    { 0.0f, 1.0f, 0.0f });
        const Vec3 upv = Normalized({ frame.up[0], frame.up[1], frame.up[2] },
                                    { 0.0f, 0.0f, 1.0f });
        const Vec3 nrm = Normalized({ frame.normal[0], frame.normal[1], frame.normal[2] },
                                    { 0.0f, 0.0f, 1.0f });
        const Vec3 vel = frame.velocity
                             ? Vec3{ frame.velocity[0], frame.velocity[1], frame.velocity[2] }
                             : Vec3{};

        const Vec3 base = { frame.origin[0], frame.origin[1], frame.origin[2] };
        const float totalScale = bindingScale * visualScale_;
        const Vec3 off = {
            (slot.offset[0] + (attachOffset ? attachOffset[0] : 0.0f)) * totalScale,
            (slot.offset[1] + (attachOffset ? attachOffset[1] : 0.0f)) * totalScale,
            (slot.offset[2] + (attachOffset ? attachOffset[2] : 0.0f)) * totalScale,
        };
        if (slot.offsetSpace == EffectOffsetSpace::World)
        {
            pose.origin = base + off;
        }
        else
        {
            pose.origin = base + fwd * off.x + lft * off.y + upv * off.z;
        }

        const Vec3 d = { slot.direction[0], slot.direction[1], slot.direction[2] };
        Vec3 dir = fwd;
        switch (slot.directionMode)
        {
        case EffectDirectionMode::Velocity:
            dir = Normalized(vel, fwd);
            break;
        case EffectDirectionMode::ReverseVelocity:
            dir = Normalized(vel * -1.0f, fwd * -1.0f);
            break;
        case EffectDirectionMode::SurfaceNormal:
            dir = nrm;
            break;
        case EffectDirectionMode::World:
            dir = Normalized(d, { 0.0f, 0.0f, 1.0f });
            break;
        case EffectDirectionMode::Local:
        default:
            dir = Normalized(fwd * d.x + lft * d.y + upv * d.z, fwd);
            break;
        }
        pose.direction = dir;
        pose.velocity = vel;
        pose.forward = fwd;
        pose.left = lft;
        pose.up = upv;
        pose.normal = nrm;
        pose.scale = std::max(0.01f, totalScale * slot.scale);
        pose.cluster = frame.cluster;
        return pose;
    }

    void FireOnDeathSlots(std::vector<size_t> &matched)
    {
        const CompiledTable *ct = table_.load(std::memory_order_acquire);
        for (auto it = entities_.begin(); it != entities_.end();)
        {
            if (it->second.lastStep != step_)
            {
                const EntityState &st = it->second;
                if (ct)
                {
                    GatherMatchingRules(*ct, st.classname, st.model, st.particleDecl, st.eventTag,
                                        matched);
                    for (size_t rIdx : matched)
                    {
                        const CompiledRule &rule = ct->rules[rIdx];
                        for (const EffectSlot &slot : rule.binding.slots)
                        {
                            if (!slot.enabled || slot.trigger != EffectSlotTrigger::OnDeath)
                            {
                                continue;
                            }
                            SlotSpawnFrame frame;
                            frame.origin = st.lastOrigin;
                            frame.direction = st.forward;
                            frame.forward = st.forward;
                            frame.left = st.left;
                            frame.up = st.up;
                            frame.normal = st.surfaceNormal;
                            frame.cluster = st.cluster;
                            QueueTimedEffect(slot, rule.binding.scale, frame, slot.delay, 0.0f);
                        }
                    }
                }
                it = entities_.erase(it);
                continue;
            }
            ++it;
        }
    }

    void ObserveEntities(double simTime, float dt, const EntityObservation *obs, size_t obsCount)
    {
        const CompiledTable *t = table_.load(std::memory_order_acquire);
        if (!t)
        {
            return;
        }
        std::vector<size_t> matched;
        for (size_t i = 0; i < obsCount; ++i)
        {
            const EntityObservation &o = obs[i];
            const std::string cls = detail::Lowercase(detail::Trim(o.classname ? o.classname : ""));
            const std::string mdl = NormalizeEffectMatchKey(o.model ? o.model : "");
            const std::string decl = NormalizeEffectMatchKey(o.particleDecl ? o.particleDecl : "");
            const std::string ev = NormalizeEffectMatchKey(o.eventTag ? o.eventTag : "");

            EntityState &state = entities_[o.instanceId];
            const Vec3 cur = { o.origin[0], o.origin[1], o.origin[2] };
            const Vec3 prev = { state.lastOrigin[0], state.lastOrigin[1], state.lastOrigin[2] };
            const bool firstSeen = (state.lastStep == 0) || (Length(cur - prev) > 4.0f);
            UpdateEntityVelocity(state, o, prev, firstSeen, dt);
            state.lastStep = step_;
            std::copy_n(o.origin, 3, state.lastOrigin);
            std::copy_n(o.forward, 3, state.forward);
            std::copy_n(o.left, 3, state.left);
            std::copy_n(o.up, 3, state.up);
            std::copy_n(o.surfaceNormal, 3, state.surfaceNormal);
            state.radius = std::max(0.05f, o.radius);
            state.cluster = o.cluster;
            state.classname = cls;
            state.model = mdl;
            state.particleDecl = decl;
            state.eventTag = ev;

            GatherMatchingRules(*t, cls, mdl, decl, ev, matched);
            for (size_t rIdx : matched)
            {
                const CompiledRule &rule = t->rules[rIdx];
                if (!MatchEventFilter(rule.filterNorm, ev))
                {
                    continue;
                }
                EvaluateEntityRules(o, state, rule, firstSeen, rIdx, prev);
            }
        }

        FireOnDeathSlots(matched);
        (void)simTime;
    }

    static void UpdateEntityVelocity(EntityState &state, const EntityObservation &o,
                                     const Vec3 &prev, bool firstSeen, float dt)
    {
        if (std::fabs(o.velocity[0]) + std::fabs(o.velocity[1]) + std::fabs(o.velocity[2]) > 1e-4f)
        {
            std::copy_n(o.velocity, 3, state.velocity);
        }
        else if (o.hasPrevOrigin && o.prevDt > 1e-4f)
        {
            for (int a = 0; a < 3; ++a)
            {
                state.velocity[a] = (o.origin[a] - o.prevOrigin[a]) / o.prevDt;
            }
        }
        else if (!firstSeen && dt > 1e-4f)
        {
            const float last[3] = { prev.x, prev.y, prev.z };
            for (int a = 0; a < 3; ++a)
            {
                state.velocity[a] = (o.origin[a] - last[a]) / dt;
            }
        }
        else if (firstSeen)
        {
            state.velocity[0] = state.velocity[1] = state.velocity[2] = 0.0f;
        }
    }

    struct SlotEvalContext
    {
        const CompiledRule *rule = nullptr;
        const EntityObservation *obs = nullptr;
        const EntityState *state = nullptr;
        size_t ruleIdx = 0;
        size_t slotIdx = 0;
    };

    bool ResolveSlotAttach(const EffectSlot &slot, const EntityObservation &o,
                           float out[3]) const
    {
        if (slot.attachTag.empty() || !host_.resolveAttachTag)
        {
            return false;
        }
        return host_.resolveAttachTag(slot.attachTag.c_str(), o, out, host_.user);
    }

    void HandleOnSpawnSlot(const EffectSlot &slot, const SlotPose &pose, bool firstSeen,
                           const SlotEvalContext &ctx)
    {
        if (!firstSeen)
        {
            return;
        }
        const CompiledRule &rule = *ctx.rule;
        const EntityObservation &o = *ctx.obs;
        const EntityState &state = *ctx.state;
        if (slot.delay > 1e-4f || slot.duration > 1e-4f)
        {
            SlotSpawnFrame frame;
            frame.origin = o.origin;
            frame.direction = state.forward;
            frame.forward = state.forward;
            frame.left = state.left;
            frame.up = state.up;
            frame.normal = state.surfaceNormal;
            frame.cluster = state.cluster;
            QueueTimedEffect(slot, rule.binding.scale, frame, slot.delay, 0.0f);
            return;
        }
        SpawnSlotBurst(slot, pose, o.origin, ctx.ruleIdx, ctx.slotIdx);
    }

    void EvaluateEntityRules(const EntityObservation &o, EntityState &state,
                             const CompiledRule &rule, bool firstSeen, size_t ruleIdx,
                             const Vec3 &prevOrigin)
    {
        const SlotEvalContext ctx{ &rule, &o, &state, ruleIdx, 0 };
        for (size_t sIdx = 0; sIdx < rule.binding.slots.size(); ++sIdx)
        {
            const EffectSlot &slot = rule.binding.slots[sIdx];
            if (!slot.enabled)
            {
                continue;
            }
            float attachOff[3] = {};
            const bool hasAttach = ResolveSlotAttach(slot, o, attachOff);
            const SlotSpawnFrame frame{
                o.origin, nullptr, state.forward, state.left, state.up,
                state.surfaceNormal, state.velocity, state.cluster,
            };
            const SlotPose pose = ComputeSlotPose(slot, rule.binding.scale, frame,
                                                  hasAttach ? attachOff : nullptr);
            if (slot.trigger == EffectSlotTrigger::OnSpawn)
            {
                SlotEvalContext slotCtx = ctx;
                slotCtx.slotIdx = sIdx;
                HandleOnSpawnSlot(slot, pose, firstSeen, slotCtx);
                continue;
            }
            if (slot.trigger == EffectSlotTrigger::OnDeath ||
                slot.trigger == EffectSlotTrigger::OnImpact)
            {
                continue;
            }
            if (slot.trigger == EffectSlotTrigger::Continuous)
            {
                AddContinuousSlotSlot(ruleIdx, sIdx, slot, pose, state.velocity, o.origin,
                                      o.instanceId);
            }
            else if (slot.trigger == EffectSlotTrigger::TrailDistance)
            {
                const Vec3 cur = FromArray(o.origin);
                const float moved =
                    firstSeen ? 0.0f
                              : (o.simulatedTravelMeters >= 0.0f
                                     ? o.simulatedTravelMeters
                                     : Length(cur - prevOrigin) / visualScale_);
                EmitTrailSlot(o, state, ruleIdx, sIdx, slot, pose, moved);
            }
        }
    }

    void EmitTrailSlot(const EntityObservation &o, EntityState &state, size_t ruleIdx,
                       size_t sIdx, const EffectSlot &slot, const SlotPose &pose, float moved)
    {
        if (slot.type == EffectSlotType::Distortion || slot.type == EffectSlotType::LightFlash)
        {
            AddContinuousSlotSlot(ruleIdx, sIdx, slot, pose, state.velocity, o.origin,
                                  o.instanceId);
            return;
        }
        if (moved <= 1e-4f)
        {
            return;
        }
        const float perMeter = slot.type == EffectSlotType::VolumetricSmoke
                                   ? slot.smoke.emitPerMeter
                                   : slot.gpu.emitPerMeter;
        const float stepDist = perMeter > 0.05f ? (1.0f / perMeter) : 0.20f;
        const uint32_t accumKey = (uint32_t(ruleIdx) << 16u) ^ uint32_t(sIdx);
        float &accum = state.trailAccums[accumKey];
        accum += moved;
        int steps = 0;
        while (accum >= stepDist && steps < 12)
        {
            accum -= stepDist;
            SpawnSlotBurst(slot, pose, o.origin, ruleIdx, sIdx);
            ++steps;
        }
    }

    static uint64_t MixEntitySlotUniqueId(uint64_t basePrefix, uint64_t instanceId,
                                          size_t ruleIdx, size_t sIdx)
    {
        uint64_t h = instanceId ^ (uint64_t(ruleIdx + 1u) * 0x9E3779B97F4A7C15ull) ^
                     (uint64_t(sIdx + 1u) * 0xBF58476D1CE4E5B9ull);
        h = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ull;
        h = (h ^ (h >> 27)) * 0x94D049BB133111EBull;
        h ^= (h >> 31);
        return basePrefix | (h & 0x00FFFFFFFFFFFFFFull);
    }

    float DistSqToCam(const float p[3]) const
    {
        const float dx = p[0] - cam_.x;
        const float dy = p[1] - cam_.y;
        const float dz = p[2] - cam_.z;
        return dx * dx + dy * dy + dz * dz;
    }

    template <typename DistFn>
    static std::vector<size_t> SortIndicesByDistSq(size_t count, DistFn &&distFn)
    {
        std::vector<size_t> order(count);
        for (size_t i = 0; i < count; ++i)
        {
            order[i] = i;
        }
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            return distFn(a) < distFn(b);
        });
        return order;
    }

    void AddContinuousSlotSlot(size_t ruleIdx, size_t sIdx, const EffectSlot &slot,
                               const SlotPose &pose, const float velocity[3],
                               const float origin[3], uint64_t instanceId)
    {
        const uint64_t emitterUid =
            MixEntitySlotUniqueId(kEntityFxEmitterBaseUniqueId, instanceId, ruleIdx, sIdx);
        const uint64_t lightUid =
            MixEntitySlotUniqueId(kEntityFxLightBaseUniqueId, instanceId, ruleIdx, sIdx);
        if (slot.type == EffectSlotType::GpuParticles && slot.gpu.emitter.enabled)
        {
            if (slot.gpu.emitter.spawnRate > 0.0f)
            {
                FrameGpuEmitter fg;
                fg.emitter = BuildGpuEmitterInfo(slot.gpu, pose, velocity, emitterUid);
                frameGpuEmitters_.push_back(fg);
            }
            if (slot.gpu.emitter.curl)
            {
                frameVectorFields_.push_back(BuildCurlField(slot.gpu.emitter, pose));
            }
        }
        else if (slot.type == EffectSlotType::VolumetricSmoke && slot.smoke.emitter.enabled)
        {
            // Continuous smoke persists its fractional spawn accumulator in EntityState::smokeAccums.
            FrameSmokeEmitter fe;
            fe.slot = slot;
            fe.pose = pose;
            fe.velocity = { velocity[0], velocity[1], velocity[2] };
            fe.instanceId = instanceId;
            fe.accumKey = (uint32_t(ruleIdx) << 16u) ^ uint32_t(sIdx);
            frameSmokeEmitters_.push_back(fe);
        }
        else if (slot.type == EffectSlotType::Distortion)
        {
            frameDistortions_.push_back(
                BuildDistortionPrimitive(slot, pose, 1.0f, 1.0f, emitterUid));
        }
        else if (slot.type == EffectSlotType::LightFlash && slot.light.intensity > 0.0f)
        {
            const float flicker = EvaluateFlicker(slot.light, lastSimTime_, lightUid);
            frameLights_.push_back(BuildLightOutput(slot.light, pose, 1.0f, flicker, lightUid));
        }
        (void)origin;
    }

    static float EvaluateFlicker(const LightFlashSlotSpec &light, double simTime, uint64_t seed)
    {
        if (light.flickerAmplitude <= 1e-4f || light.flickerFrequency <= 1e-4f)
        {
            return 1.0f;
        }
        const double phase = double(seed & 0xFFFFu) * 0.137;
        const double wave = std::sin(simTime * double(light.flickerFrequency) * 6.2831853 + phase) * 0.6 +
                            std::sin(simTime * double(light.flickerFrequency) * 2.17 * 6.2831853 + phase * 1.7) * 0.4;
        return std::clamp(1.0f + light.flickerAmplitude * float(wave), 0.05f, 2.5f);
    }

    QrMaterial ResolveParticleTextureMaterial(const std::string &texturePath) const
    {
        if (texturePath.empty() || host_.resolveTextureMaterial == nullptr)
        {
            return QR_NO_MATERIAL;
        }
        return host_.resolveTextureMaterial(texturePath.c_str(), host_.user);
    }

    QrParticleEmitterInfo BuildGpuEmitterInfo(const GpuParticleSlotSpec &gpu, const SlotPose &pose,
                                              const float velocity[3], uint64_t uid) const
    {
        const GpuLayer layer = ToGpuLayer(gpu.emitter);
        QrParticleEmitterInfo info = {};
        info.uniqueID = uid;
        info.spawnRate = gpu.emitter.spawnRate;
        info.lightStyleIndex = QR_PARTICLE_NO_LIGHT_STYLE;
        info.burst = layer.burst;
        info.burst.origin = { { pose.origin.x, pose.origin.y, pose.origin.z } };
        info.burst.direction = { { pose.direction.x, pose.direction.y, pose.direction.z } };
        info.burst.material = ResolveParticleTextureMaterial(gpu.texture);
        info.burst.cluster = pose.cluster;
        info.burst.count = 1u;
        info.burst.sizeStartMin *= pose.scale;
        info.burst.sizeStartMax *= pose.scale;
        info.burst.originJitterRadius *= pose.scale;
        info.burst.speedMin *= visualScale_;
        info.burst.speedMax *= visualScale_;
        info.burst.gravityScale *= visualScale_;
        for (int a = 0; a < 3; ++a)
        {
            info.burst.spawnBoxHalfExtents.data[a] *= visualScale_;
        }
        info.burst.stain.radius *= visualScale_;
        info.burst.spinSpeed = gpu.spinSpeed;
        if (gpu.inheritVelocity > 1e-4f)
        {
            info.burst.speedMin += Length({ velocity[0], velocity[1], velocity[2] }) * gpu.inheritVelocity;
            info.burst.speedMax += Length({ velocity[0], velocity[1], velocity[2] }) * gpu.inheritVelocity;
        }
        return info;
    }

    QrVectorFieldVolume BuildCurlField(const GpuEmitterSpec &emitter, const SlotPose &pose) const
    {
        QrVectorFieldVolume v = {};
        v.kind = QR_VECTOR_FIELD_KIND_CURL_NOISE;
        const float r = std::max(0.02f, emitter.curlRadius * pose.scale);
        const Vec3 centre = pose.origin;
        v.worldFromLocal.matrix[0][0] = r;
        v.worldFromLocal.matrix[1][1] = r;
        v.worldFromLocal.matrix[2][2] = r;
        v.worldFromLocal.matrix[0][3] = centre.x;
        v.worldFromLocal.matrix[1][3] = centre.y;
        v.worldFromLocal.matrix[2][3] = centre.z;
        v.intensity = emitter.curlIntensity * visualScale_;
        v.maxSpeed = emitter.curlMaxSpeed * visualScale_;
        v.tightness = 0.0f;
        v.edgeFalloff = 0.4f;
        v.curlFrequency = emitter.curlFrequency / visualScale_;
        v.curlScrollSpeed = emitter.curlScrollSpeed * visualScale_;
        return v;
    }

    QrDistortionPrimitive BuildDistortionPrimitive(const EffectSlot &slot, const SlotPose &pose,
                                                   float t01, float fadeMul, uint64_t seed) const
    {
        const DistortionSlotSpec &d = slot.distortion;
        QrDistortionPrimitive p = {};
        p.type = ToQrDistortionType(d.type);
        p.strength = std::max(0.0f, d.strength * fadeMul);
        p.frequency = std::max(0.05f, d.frequency / visualScale_);
        p.speed = std::max(0.0f, d.speed * visualScale_);
        p.dispersion = std::max(0.0f, d.dispersion);
        p.rimHighlight = std::max(0.0f, d.rimHighlight);
        p.fade = std::clamp(d.fade * fadeMul, 0.0f, 1.0f);
        p.seed = float(seed % 1000u) * 0.137f;

        if (d.type == EffectDistortionType::HeatBox)
        {
            p.position = { { pose.origin.x, pose.origin.y, pose.origin.z } };
            p.axis = { { std::max(0.005f, d.boxSize[0] * 0.5f * pose.scale),
                         std::max(0.005f, d.boxSize[1] * 0.5f * pose.scale),
                         std::max(0.005f, d.boxSize[2] * 0.5f * pose.scale) } };
            p.radius = 0.0f;
            p.height = std::max(0.005f, d.boxSize[2] * pose.scale);
            return p;
        }
        const float r =
            std::max(0.005f, (d.radius + (d.radiusEnd - d.radius) * t01) * pose.scale);
        p.position = { { pose.origin.x, pose.origin.y, pose.origin.z } };
        p.axis = { { pose.direction.x, pose.direction.y, pose.direction.z } };
        p.radius = r;
        p.height = std::max(0.005f, d.height * pose.scale);
        return p;
    }

    EntityEffectLightOutput BuildLightOutput(const LightFlashSlotSpec &light, const SlotPose &pose,
                                             float intensityMul, float flicker, uint64_t uid) const
    {
        EntityEffectLightOutput out;
        out.uniqueID = uid;
        const float k =
            light.intensity * intensityMul * flicker * visualScale_ * visualScale_;
        out.position[0] = pose.origin.x;
        out.position[1] = pose.origin.y;
        out.position[2] = pose.origin.z;
        out.direction[0] = pose.direction.x;
        out.direction[1] = pose.direction.y;
        out.direction[2] = pose.direction.z;
        out.color[0] = light.color[0] * k;
        out.color[1] = light.color[1] * k;
        out.color[2] = light.color[2] * k;
        out.radius = std::max(0.005f, light.radius * pose.scale);
        out.spot = light.spot;
        out.angleInner = light.angleInnerDeg * (3.14159265f / 180.0f);
        out.angleOuter = std::max(out.angleInner, light.angleOuterDeg * (3.14159265f / 180.0f));
        out.lightShafts = light.lightShafts;
        out.lightShaftsPower = std::max(0.0f, light.lightShaftsPower);
        out.lightShaftsDistance = std::max(0.0f, light.lightShaftsDistance * visualScale_);
        out.lightShaftsFalloff = std::max(0.01f, light.lightShaftsFalloff);
        return out;
    }

    void SpawnSlotBurst(const EffectSlot &slot, const SlotPose &pose, const float origin[3],
                        size_t ruleIdx, size_t slotIdx)
    {
        (void)origin;
        (void)ruleIdx;
        (void)slotIdx;
        if (slot.type == EffectSlotType::VolumetricSmoke && slot.smoke.emitter.enabled)
        {
            const int count = std::clamp(int(std::ceil(std::max(1.0f, slot.smoke.burstCount))), 1, 48);
            for (int i = 0; i < count; ++i)
            {
                SpawnPuff(slot.smoke, pose, 1.0f);
            }
        }
        else if (slot.type == EffectSlotType::GpuParticles && slot.gpu.emitter.enabled)
        {
            const GpuLayer layer = ToGpuLayer(slot.gpu.emitter);
            QrParticleBurstInfo b = layer.burst;
            b.origin = { { pose.origin.x, pose.origin.y, pose.origin.z } };
            b.direction = { { pose.direction.x, pose.direction.y, pose.direction.z } };
            b.material = ResolveParticleTextureMaterial(slot.gpu.texture);
            b.cluster = pose.cluster;
            b.count = std::max(1u, slot.gpu.burstCount);
            b.sizeStartMin *= pose.scale;
            b.sizeStartMax *= pose.scale;
            b.originJitterRadius *= pose.scale;
            b.speedMin *= visualScale_;
            b.speedMax *= visualScale_;
            b.gravityScale *= visualScale_;
            for (int a = 0; a < 3; ++a)
            {
                b.spawnBoxHalfExtents.data[a] *= visualScale_;
            }
            b.stain.radius *= visualScale_;
            b.spinSpeed = slot.gpu.spinSpeed;
            pendingBursts_.push_back(b);
        }
    }

    void QueueTimedEffect(const EffectSlot &slot, float bindingScale,
                          const SlotSpawnFrame &frame, float delay, float explicitDuration)
    {
        ActiveTimedEffect fx;
        fx.slot = slot;
        fx.bindingScale = bindingScale;
        fx.delayRemaining = std::max(0.0f, delay);
        fx.duration = explicitDuration > 0.0f ? explicitDuration : slot.duration;
        if (fx.duration <= 0.0f)
        {
            if (slot.type == EffectSlotType::Distortion)
            {
                fx.duration = 0.35f;
            }
            else if (slot.type == EffectSlotType::LightFlash)
            {
                fx.duration = 0.25f;
            }
            else
            {
                fx.duration = 0.15f;
            }
        }
        std::copy_n(frame.origin, 3, fx.origin);
        std::copy_n(frame.direction ? frame.direction : frame.forward, 3, fx.direction);
        std::copy_n(frame.forward, 3, fx.forward);
        std::copy_n(frame.left, 3, fx.left);
        std::copy_n(frame.up, 3, fx.up);
        std::copy_n(frame.normal, 3, fx.normal);
        fx.cluster = frame.cluster;
        fx.uid = kEntityFxEmitterBaseUniqueId + 0x400000000000ull + timedCounter_++;
        timedEffects_.push_back(std::move(fx));
    }

    SlotPose MakeTimedPose(const ActiveTimedEffect &fx) const
    {
        const SlotSpawnFrame frame{
            fx.origin, fx.direction, fx.forward, fx.left, fx.up,
            fx.normal, fx.direction, fx.cluster,
        };
        return ComputeSlotPose(fx.slot, fx.bindingScale, frame, nullptr);
    }

    void UpdateActiveTimedEffect(ActiveTimedEffect &fx, float dt, float t01, float fade,
                                 const SlotPose &pose)
    {
        if (fx.slot.type == EffectSlotType::GpuParticles && fx.slot.gpu.emitter.enabled &&
            fx.slot.gpu.emitter.spawnRate > 0.0f && t01 < 1.0f)
        {
            FrameGpuEmitter fg;
            fg.emitter = BuildGpuEmitterInfo(fx.slot.gpu, pose, fx.direction, fx.uid);
            frameGpuEmitters_.push_back(fg);
        }
        else if (fx.slot.type == EffectSlotType::VolumetricSmoke &&
                 fx.slot.smoke.emitter.enabled && fx.slot.smoke.emitter.spawnRate > 0.0f &&
                 t01 < 1.0f && dt > 0.0f)
        {
            fx.smokeAccum += fx.slot.smoke.emitter.spawnRate * dt * std::max(0.1f, 1.0f - t01);
            while (fx.smokeAccum >= 1.0f)
            {
                fx.smokeAccum -= 1.0f;
                SpawnPuff(fx.slot.smoke, pose, 1.0f);
            }
        }
        else if (fx.slot.type == EffectSlotType::Distortion)
        {
            frameDistortions_.push_back(
                BuildDistortionPrimitive(fx.slot, pose, t01, fade, fx.uid));
        }
        else if (fx.slot.type == EffectSlotType::LightFlash)
        {
            const float decay = std::pow(std::max(0.0f, 1.0f - t01),
                                         std::max(0.1f, fx.slot.light.decayPower));
            frameLights_.push_back(BuildLightOutput(fx.slot.light, pose, decay, 1.0f, fx.uid));
        }
    }

    void AdvanceTimedEffects(float dt)
    {
        for (size_t i = 0; i < timedEffects_.size();)
        {
            ActiveTimedEffect &fx = timedEffects_[i];
            if (fx.delayRemaining > 1e-4f)
            {
                fx.delayRemaining -= dt;
                if (fx.delayRemaining > 1e-4f)
                {
                    ++i;
                    continue;
                }
                fx.delayRemaining = 0.0f;
            }
            if (!fx.started)
            {
                fx.started = true;
                const SlotPose pose = MakeTimedPose(fx);
                SpawnSlotBurst(fx.slot, pose, fx.origin, 0, 0);
            }
            fx.elapsed += dt;
            const float t01 = std::clamp(fx.elapsed / std::max(fx.duration, 0.02f), 0.0f, 1.0f);
            const float fade = std::pow(std::max(0.0f, 1.0f - t01), 1.4f);
            const SlotPose pose = MakeTimedPose(fx);
            UpdateActiveTimedEffect(fx, dt, t01, fade, pose);

            if (fx.elapsed >= fx.duration)
            {
                timedEffects_.erase(timedEffects_.begin() + static_cast<std::ptrdiff_t>(i));
                continue;
            }
            ++i;
        }
    }

    void SpawnPuff(const SmokeSlotSpec &spec, const SlotPose &pose, float alphaMul)
    {
        if (puffs_.size() >= kEntityFxMaxSmokePuffs)
        {
            puffs_.erase(puffs_.begin());
            ++dropped_;
        }
        const SmokeEmitterSpec &sm = spec.emitter;
        Puff p;
        p.pos = pose.origin;
        const float speed = sm.speedMin + (sm.speedMax - sm.speedMin) * Rand01();
        p.vel = pose.direction * (speed * visualScale_) +
                Vec3{
                    (Rand01() - 0.5f) * sm.originJitter * 3.0f * pose.scale,
                    (Rand01() - 0.5f) * sm.originJitter * 3.0f * pose.scale,
                    (Rand01() - 0.5f) * sm.originJitter * 3.0f * pose.scale,
                };
        p.life = std::max(0.05f, sm.lifetimeMin + (sm.lifetimeMax - sm.lifetimeMin) * Rand01());
        p.sizeStart = std::max(0.005f, sm.sizeStart * pose.scale);
        p.sizeEnd = std::max(0.005f, sm.sizeEnd * pose.scale);
        p.alpha = std::clamp(sm.alpha * alphaMul, 0.0f, 4.0f);
        p.density = std::max(0.0f, sm.density);
        p.seed = Rand01();
        p.drag = std::max(0.0f, sm.drag);
        p.buoyancy = sm.buoyancy * visualScale_;
        std::memcpy(p.color, sm.color, sizeof(p.color));
        p.noise[0] = sm.noise[0] / visualScale_;
        p.noise[1] = sm.noise[1] / visualScale_;
        p.noise[2] = sm.noise[2] / visualScale_;
        p.noise[3] = sm.noise[3] * visualScale_;
        std::memcpy(p.look, sm.look, sizeof(p.look));
        p.cluster = pose.cluster;
        if (host_.clusterAt)
        {
            const float posM[3] = { p.pos.x, p.pos.y, p.pos.z };
            const uint32_t c = host_.clusterAt(posM, host_.user);
            if (c != 0u)
            {
                p.cluster = c;
            }
        }
        puffs_.push_back(p);
    }

    void AdvanceSmokePuffs(float dt)
    {
        // Spawn continuous smoke from active entity slots.
        if (dt > 0.0f && !frameSmokeEmitters_.empty())
        {
            for (const FrameSmokeEmitter &fe : frameSmokeEmitters_)
            {
                const float rate = fe.slot.smoke.emitter.spawnRate;
                if (rate <= 0.0f)
                {
                    continue;
                }
                auto entIt = entities_.find(fe.instanceId);
                if (entIt == entities_.end())
                {
                    continue;
                }
                auto [accIt, inserted] = entIt->second.smokeAccums.emplace(fe.accumKey, 1.0f);
                if (!inserted)
                {
                    accIt->second += rate * dt;
                }
                int spawned = 0;
                while (accIt->second >= 1.0f && spawned < 16)
                {
                    accIt->second -= 1.0f;
                    SpawnPuff(fe.slot.smoke, fe.pose, 1.0f);
                    ++spawned;
                }
            }
        }
        if (dt <= 0.0f)
        {
            return;
        }
        for (size_t i = 0; i < puffs_.size();)
        {
            Puff &p = puffs_[i];
            p.age += dt;
            if (p.age >= p.life)
            {
                puffs_.erase(puffs_.begin() + static_cast<std::ptrdiff_t>(i));
                continue;
            }
            p.vel = p.vel * std::exp(-p.drag * dt);
            p.vel.z += p.buoyancy * dt;
            const Vec3 next = p.pos + p.vel * dt;
            if (host_.pointInSolid)
            {
                const float posM[3] = { next.x, next.y, next.z };
                if (host_.pointInSolid(posM, host_.user))
                {
                    p.vel = {};
                    ++i;
                    continue;
                }
            }
            p.pos = next;
            ++i;
        }
    }

    static uint32_t PackSmokeColor(float r, float g, float b)
    {
        auto q = [](float v) { return static_cast<uint32_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
        return 0xFF000000u | (q(b) << 16) | (q(g) << 8) | q(r);
    }

    float Rand01()
    {
        rng_ ^= rng_ << 13;
        rng_ ^= rng_ >> 17;
        rng_ ^= rng_ << 5;
        return static_cast<float>(rng_ & 0xFFFFFFu) / 16777216.0f;
    }

    struct FrameSmokeEmitter
    {
        EffectSlot slot;
        SlotPose   pose;
        Vec3       velocity;
        uint64_t   instanceId = 0;
        uint32_t   accumKey = 0;
    };

    std::atomic<const CompiledTable *> table_{ nullptr };
    std::vector<std::unique_ptr<CompiledTable>> retired_;
    std::atomic<uint64_t> revision_{ 0 };
    std::atomic<uint64_t> reloadCount_{ 0 };

    EntityEffectsDocument baseDoc_;
    EntityEffectsDocument doc_;
    EntityEffectHostCallbacks host_;
    std::vector<std::string> watchPaths_;
    std::vector<FileStamp> lastStamps_;
    double nextPollTime_ = 0.0;
    double lastSimTime_ = 0.0;
    uint64_t step_ = 0;
    uint64_t timedCounter_ = 1;
    uint64_t dropped_ = 0;
    uint32_t rng_ = 0x9E3779B9u;
    float visualScale_ = 1.0f;

    std::unordered_map<uint64_t, EntityState> entities_;
    std::vector<ActiveTimedEffect> timedEffects_;
    std::vector<Puff> puffs_;
    std::vector<QrParticleBurstInfo> pendingBursts_;
    std::vector<FrameGpuEmitter> frameGpuEmitters_;
    std::vector<QrVectorFieldVolume> frameVectorFields_;
    std::vector<FrameSmokeEmitter> frameSmokeEmitters_;
    std::vector<QrDistortionPrimitive> frameDistortions_;
    std::vector<EntityEffectLightOutput> frameLights_;
    Vec3 cam_ = {};
};

} // namespace qray::fx

#endif // QRAY_ENTITY_EFFECTS_H
