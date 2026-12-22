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

// sprite_effects.h -- engine-agnostic replacement of sprite effects (steam jets,
// smoke, sparks, flames, bubbles) by volumetric smoke and GPU particles.
//
// Header-only C++20 layer on top of the public qray.h API; it needs no GPU for
// its CPU core (rules, sprite tracking, smoke simulation, emitter routing), so it
// is testable without a device. Every spatial value is in meters, seconds and
// m/s: a host converts at its own boundary (see docs/features/particles-fx-and-decals.md).
//
// Host contract:
//  * SetRules / SetCustomEmitters / Reset run on the main thread while no worker
//    reads the runtime (between frames). The tables are published immutable, so
//    ShouldHide is safe to call from parallel entity draw tasks.
//  * Step and the Collect/Build functions run on one thread per frame, after every
//    sprite of the frame has been observed (e.g. in the single-threaded viewmodel
//    task of the Quake host).

#ifndef QRAY_SPRITE_EFFECTS_H
#define QRAY_SPRITE_EFFECTS_H

#include <qray/qray.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace qray::fx
{

inline constexpr uint32_t kMaxSmokePuffs = 2048u;
inline constexpr uint32_t kMaxGpuEmitters = 128u;
inline constexpr float    kMovingSpeed = 0.25f;     // m/s above which a sprite is a flying puff
inline constexpr float    kNozzleMergeRadius = 0.45f; // m: births this close share one nozzle
inline constexpr double   kNozzleHoldSeconds = 0.35;  // a nozzle stops this long after its last birth
inline constexpr float    kRebornJumpMeters = 2.0f;   // one-step displacement that means "another sprite"

struct Vec3
{
    float x = 0.0f, y = 0.0f, z = 0.0f;
};

inline Vec3  operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3  operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3  operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float Dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline float Length(Vec3 a) { return std::sqrt(Dot(a, a)); }
inline Vec3  Normalized(Vec3 a, Vec3 fallback = {0.0f, 0.0f, 1.0f})
{
    const float l = Length(a);
    return l > 1e-6f ? a * (1.0f / l) : fallback;
}
inline Vec3 FromArray(const float v[3]) { return {v[0], v[1], v[2]}; }

enum class Tracking : uint32_t
{
    Auto = 0,       // flying puffs become a nozzle, anything else a continuous emitter
    Continuous,     // an emitter that lives as long as the sprite is observed
    PuffStream,     // births of moving sprites feed one virtual nozzle
    BurstOnSpawn,   // one burst when the sprite appears or its frame wraps
};

enum class DirMode : uint32_t
{
    Auto = 0,       // velocity -> entity forward -> wall normal -> +Z
    Velocity,
    EntityAngles,
    SurfaceNormal,
    Fixed,
};

enum class PresetId : uint32_t
{
    None = 0,
    SteamJet,
    SmokePlume,
    FireEmbers,
    SparksShower,
    WaterBubbles,
    MagicMist,
    SteamDroplets,
    MagicOrbs,
    Count
};

struct SmokeLayer
{
    bool  enabled = false;
    float color[3] = {0.78f, 0.82f, 0.86f};
    float alpha = 0.8f;
    float density = 1.5f;
    float sizeStart = 0.25f;     // m
    float sizeEnd = 1.1f;        // m
    float speedMin = 1.6f;       // m/s
    float speedMax = 3.0f;
    float coneHalfAngle = 0.25f; // rad
    float lifetimeMin = 0.8f;    // s
    float lifetimeMax = 1.5f;
    float drag = 2.5f;           // 1/s
    float buoyancy = 0.5f;       // m/s^2 upwards
    float spawnRate = 20.0f;     // puffs/s while the source is active
    float burstCount = 12.0f;    // puffs of a BurstOnSpawn
    float originJitter = 0.05f;  // m
    float noise[4] = {2.0f, 4.0f, 4.0f, 0.2f};  // smokeNoise: shape, medium, detail (1/m), wind (m/s)
    float look[4] = {1.0f, 0.25f, 2.0f, 1.0f};  // smokeLook: displace, breakup, edge power, edge gain
};

struct GpuLayer
{
    bool                enabled = false;
    float               spawnRate = 0.0f;   // particles/s (continuous sources)
    QrParticleBurstInfo burst = {};         // template: origin/direction/cluster are filled per source
    bool                curl = false;       // a curl-noise vector field around the source
    float               curlIntensity = 3.0f;   // m/s^2
    float               curlMaxSpeed = 4.0f;    // m/s
    float               curlFrequency = 1.5f;   // 1/m
    float               curlScrollSpeed = 0.6f; // m/s
    float               curlRadius = 1.5f;      // m, half extent of the field box
};

struct EffectPreset
{
    SmokeLayer            smoke;
    GpuLayer              gpu;
    std::vector<GpuLayer> extraGpu;
};

struct SpriteRule
{
    std::string  asset;                 // normalized by Normalize()
    bool         enabled = true;
    bool         hideSprite = true;
    bool         keepSpriteLight = true;
    Tracking     tracking = Tracking::Auto;
    DirMode      directionMode = DirMode::Auto;
    Vec3         fixedDirection = {0.0f, 0.0f, 1.0f};
    Vec3         offset = {};           // m, world space
    float        sizeScale = 1.0f;
    EffectPreset effect;
};

// A per-map exception for the sprite near `anchor`: it carries the complete
// settings that replace the rule's. For a puff stream the anchor is the nozzle,
// so `matchRadius` should cover the whole jet when the override hides sprites.
struct SpriteOverride
{
    SpriteRule settings;
    Vec3       anchor = {};
    float      matchRadius = 0.5f;      // m
};

// A map-placed suppression zone (from Level Effects SpriteEmitter): hides matching
// sprites inside `radius` and continues hiding those instances along their flight.
struct SuppressionZone
{
    Vec3        origin = {};
    float       radius = 1.5f;          // m
    std::string spriteFilter;           // normalized path/substring; empty matches any sprite in radius
    bool        keepSpriteLight = true;
    bool        enabled = true;
};

struct CustomEmitter
{
    uint64_t     uniqueID = 0;
    Vec3         origin = {};
    Vec3         direction = {0.0f, 0.0f, 1.0f};
    uint32_t     cluster = 0;
    bool         enabled = true;
    bool         syncToSource = false;
    float        sourceHoldSeconds = 0.75f;
    float        suppressRadius = 0.0f; // m
    std::string  spriteFilter;          // normalized path/substring; empty matches any sprite or classic particle
    bool         hideClassicParticles = true;
    float        sizeScale = 1.0f;
    EffectPreset effect;
};

struct Observation
{
    const char *asset = nullptr;
    uint64_t    instanceId = 0;
    float       origin[3] = {};
    float       prevOrigin[3] = {};
    float       prevDt = 0.0f;           // seconds between prevOrigin and origin, 0 = unknown
    float       forward[3] = {};         // zero = none
    float       wallNormal[3] = {};      // zero = none
    float       radius = 0.0f;
    float       alpha = 1.0f;
    uint32_t    frame = 0;
    uint32_t    cluster = 0;
    bool        isStatic = false;
};

struct HostCallbacks
{
    bool     (*pointInSolid)(const float posMeters[3], void *user) = nullptr;
    uint32_t (*clusterAt)(const float posMeters[3], void *user) = nullptr;
    void      *user = nullptr;
};

// What the editor draws and picks: every live source of the frame.
struct Site
{
    enum Kind : uint32_t { Sprite = 0, Nozzle = 1, Custom = 2 };
    Kind        kind = Sprite;
    uint64_t    id = 0;
    std::string asset;
    Vec3        origin;
    Vec3        direction;
    bool        active = false;
    bool        hidden = false;
};

inline std::string Normalize(const char *name)
{
    std::string s = name ? name : "";
    for (char &c : s)
    {
        c = c == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

inline void SetPresetColor(QrFloat4D &c, float r, float g, float bl, float a)
{
    c.data[0] = r;
    c.data[1] = g;
    c.data[2] = bl;
    c.data[3] = a;
}

inline void InitWaterBubblesPreset(EffectPreset &p, QrParticleBurstInfo &b)
{
    p.gpu.enabled = true;
    p.gpu.spawnRate = 8.0f;
    p.gpu.curl = true;
    p.gpu.curlIntensity = 0.85f;
    p.gpu.curlMaxSpeed = 0.9f;
    b.coneHalfAngleRadians = 0.35f;
    b.originJitterRadius = 0.08f;
    b.speedMin = 0.25f;
    b.speedMax = 0.70f;
    b.sizeStartMin = 0.016f;
    b.sizeStartMax = 0.036f;
    b.sizeEndScale = 1.15f;
    b.lifetimeMin = 1.8f;
    b.lifetimeMax = 3.6f;
    b.gravityScale = -0.18f;
    b.drag = 1.6f;
    b.renderMode = QR_GPU_PARTICLE_RENDER_BUBBLE;
    b.flags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT |
              QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT |
              QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT |
              QR_GPU_PARTICLE_FLAG_POP_ON_LIQUID_EXIT_BIT;
    b.mediumResponse.buoyancy = 0.85f;
    b.mediumResponse.dragScale = 1.2f;
    b.mediumResponse.entrySpeedRetention = 0.5f;
    b.mediumResponse.turbulenceScale = 0.9f;
    SetPresetColor(b.colorStart, 0.85f, 0.94f, 1.0f, 0.78f);
    SetPresetColor(b.colorEnd, 0.85f, 0.94f, 1.0f, 0.38f);
}

inline EffectPreset BuiltInPreset(PresetId id)
{
    EffectPreset p;
    QrParticleBurstInfo &b = p.gpu.burst;
    b.count = 1u;
    b.sizeEndScale = 1.0f;
    b.material = QR_NO_MATERIAL;

    switch (id)
    {
    case PresetId::SteamJet:
        p.smoke.enabled = true;
        break;
    case PresetId::SmokePlume:
        p.smoke.enabled = true;
        p.smoke.color[0] = 0.32f; p.smoke.color[1] = 0.31f; p.smoke.color[2] = 0.30f;
        p.smoke.alpha = 0.9f; p.smoke.sizeStart = 0.3f; p.smoke.sizeEnd = 1.8f;
        p.smoke.speedMin = 0.6f; p.smoke.speedMax = 1.4f; p.smoke.coneHalfAngle = 0.5f;
        p.smoke.lifetimeMin = 1.8f; p.smoke.lifetimeMax = 3.2f; p.smoke.drag = 1.2f;
        p.smoke.buoyancy = 1.4f; p.smoke.spawnRate = 10.0f;
        break;
    case PresetId::FireEmbers:
        p.smoke.enabled = true;
        p.smoke.color[0] = 0.18f; p.smoke.color[1] = 0.17f; p.smoke.color[2] = 0.16f;
        p.smoke.alpha = 0.55f; p.smoke.sizeStart = 0.2f; p.smoke.sizeEnd = 1.0f;
        p.smoke.speedMin = 0.4f; p.smoke.speedMax = 1.0f; p.smoke.coneHalfAngle = 0.45f;
        p.smoke.lifetimeMin = 1.2f; p.smoke.lifetimeMax = 2.2f; p.smoke.buoyancy = 1.8f; p.smoke.spawnRate = 5.0f;
        p.gpu.enabled = true;
        p.gpu.spawnRate = 12.0f;
        p.gpu.curl = true;
        b.coneHalfAngleRadians = 0.6f; b.originJitterRadius = 0.05f;
        b.speedMin = 0.8f; b.speedMax = 2.4f; b.sizeStartMin = 0.012f; b.sizeStartMax = 0.026f; b.sizeEndScale = 0.2f;
        b.lifetimeMin = 0.8f; b.lifetimeMax = 1.8f; b.gravityScale = -0.15f; b.drag = 0.8f; b.emission = 30.0f;
        b.renderMode = QR_GPU_PARTICLE_RENDER_SPARK;
        b.flags = QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT | QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT |
                  QR_GPU_PARTICLE_FLAG_ADDITIVE_BLEND_BIT;
        SetPresetColor(b.colorStart, 1.0f, 0.55f, 0.15f, 1.0f);
        SetPresetColor(b.colorEnd, 0.9f, 0.1f, 0.02f, 0.0f);
        break;
    case PresetId::SparksShower:
        p.gpu.enabled = true;
        p.gpu.spawnRate = 40.0f;
        b.coneHalfAngleRadians = 0.5f; b.originJitterRadius = 0.03f;
        b.speedMin = 4.0f; b.speedMax = 12.0f; b.sizeStartMin = 0.013f; b.sizeStartMax = 0.03f; b.sizeEndScale = 0.15f;
        b.velocityStretch = 0.011f; b.lifetimeMin = 0.6f; b.lifetimeMax = 1.5f; b.gravityScale = 1.15f; b.drag = 0.65f;
        b.restitution = 0.58f; b.friction = 0.25f; b.emission = 34.0f;
        b.renderMode = QR_GPU_PARTICLE_RENDER_SPARK;
        b.flags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT |
                  QR_GPU_PARTICLE_FLAG_ADDITIVE_BLEND_BIT;
        SetPresetColor(b.colorStart, 1.0f, 0.78f, 0.30f, 1.0f);
        SetPresetColor(b.colorEnd, 1.0f, 0.14f, 0.02f, 0.0f);
        break;
    case PresetId::WaterBubbles:
        InitWaterBubblesPreset(p, b);
        break;
    case PresetId::MagicMist:
        p.smoke.enabled = true;
        p.smoke.color[0] = 0.55f; p.smoke.color[1] = 0.35f; p.smoke.color[2] = 0.95f;
        p.smoke.alpha = 0.6f; p.smoke.sizeStart = 0.3f; p.smoke.sizeEnd = 1.4f;
        p.smoke.speedMin = 0.2f; p.smoke.speedMax = 0.7f; p.smoke.coneHalfAngle = 1.2f;
        p.smoke.lifetimeMin = 1.5f; p.smoke.lifetimeMax = 2.5f; p.smoke.buoyancy = 0.3f; p.smoke.spawnRate = 8.0f;
        p.gpu.enabled = true;
        p.gpu.spawnRate = 14.0f;
        p.gpu.curl = true;
        b.coneHalfAngleRadians = 1.3f; b.originJitterRadius = 0.15f;
        b.speedMin = 0.2f; b.speedMax = 0.9f; b.sizeStartMin = 0.01f; b.sizeStartMax = 0.022f; b.sizeEndScale = 0.1f;
        b.lifetimeMin = 1.0f; b.lifetimeMax = 2.4f; b.gravityScale = -0.05f; b.drag = 0.9f; b.emission = 24.0f;
        b.renderMode = QR_GPU_PARTICLE_RENDER_SPARK;
        b.flags = QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT | QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT |
                  QR_GPU_PARTICLE_FLAG_ADDITIVE_BLEND_BIT;
        SetPresetColor(b.colorStart, 0.8f, 0.55f, 1.0f, 1.0f);
        SetPresetColor(b.colorEnd, 0.4f, 0.2f, 0.9f, 0.0f);
        break;
    case PresetId::SteamDroplets:
        p.smoke.enabled = true;
        p.gpu.enabled = true;
        p.gpu.spawnRate = 6.0f;
        b.coneHalfAngleRadians = 0.35f; b.originJitterRadius = 0.05f;
        b.speedMin = 1.0f; b.speedMax = 2.5f; b.sizeStartMin = 0.012f; b.sizeStartMax = 0.025f;
        b.lifetimeMin = 1.5f; b.lifetimeMax = 3.0f; b.gravityScale = 1.0f; b.drag = 0.3f;
        b.restitution = 0.1f; b.friction = 0.9f;
        b.renderMode = QR_GPU_PARTICLE_RENDER_LIQUID;
        b.flags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT;
        SetPresetColor(b.colorStart, 0.75f, 0.85f, 0.95f, 0.9f);
        SetPresetColor(b.colorEnd, 0.75f, 0.85f, 0.95f, 0.5f);
        break;
    case PresetId::MagicOrbs:
        p.gpu.enabled = true;
        p.gpu.spawnRate = 14.0f;
        p.gpu.curl = true;
        b.coneHalfAngleRadians = 0.7f; b.originJitterRadius = 0.08f;
        b.speedMin = 0.5f; b.speedMax = 1.8f; b.sizeStartMin = 0.032f; b.sizeStartMax = 0.055f; b.sizeEndScale = 0.25f;
        b.lifetimeMin = 1.0f; b.lifetimeMax = 2.0f; b.gravityScale = -0.15f; b.drag = 0.8f; b.emission = 1.8f;
        b.renderMode = QR_GPU_PARTICLE_RENDER_GLOW_ORB;
        b.flags = QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT | QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT;
        b.coreColorPreserve = 1.0f;
        SetPresetColor(b.colorStart, 1.0f, 0.08f, 0.06f, 0.95f);
        SetPresetColor(b.colorEnd, 0.75f, 0.02f, 0.02f, 0.0f);
        break;
    default:
        break;
    }
    return p;
}

class Runtime
{
public:
    // ---- authoring tables (main thread, between frames) ----

    void SetRules(std::vector<SpriteRule> rules, std::vector<SpriteOverride> overrides)
    {
        const Table *cur = table_.load(std::memory_order_acquire);
        PublishTable(std::move(rules), std::move(overrides), cur ? cur->zones : std::vector<SuppressionZone>{});
    }

    void SetSuppressionZones(std::vector<SuppressionZone> zones)
    {
        std::vector<SpriteRule> rules;
        std::vector<SpriteOverride> overrides;
        if (const Table *cur = table_.load(std::memory_order_acquire))
        {
            rules.reserve(cur->rules.size());
            for (const auto &kv : cur->rules)
            {
                rules.push_back(kv.second);
            }
            overrides = cur->overrides;
        }
        PublishTable(std::move(rules), std::move(overrides), std::move(zones));
        ClearBornHidden();
    }

    void SetTables(std::vector<SpriteRule> rules, std::vector<SpriteOverride> overrides,
                   std::vector<SuppressionZone> zones)
    {
        PublishTable(std::move(rules), std::move(overrides), std::move(zones));
        ClearBornHidden();
    }

    void SetCustomEmitters(std::vector<CustomEmitter> emitters)
    {
        customs_ = std::move(emitters);
        for (CustomEmitter &ce : customs_)
        {
            ce.spriteFilter = Normalize(ce.spriteFilter.c_str());
        }
    }
    void SetHostCallbacks(const HostCallbacks &cb) { host_ = cb; }
    // An editor that holds the game still keeps the puff streams it has found running: no
    // new puffs are born, so without this every nozzle would stop after the hold time.
    void SetHoldNozzles(bool hold) { holdNozzles_ = hold; }
    // Editor previews have no live QuakeC server spawning map particles/sprites, so ignore syncToSource.
    void SetIgnoreSourceSync(bool ignore) { ignoreSourceSync_ = ignore; }

    // Called from host classic particle spawners (e.g. svc_particle / misc_particle) to wake
    // matching syncToSource emitters and optionally suppress classic particles inside suppressRadius.
    bool ObserveClassicParticle(double simTime, const float originMeters[3])
    {
        if (!originMeters)
        {
            return false;
        }
        const Vec3 pos = FromArray(originMeters);
        bool hide = false;
        for (const CustomEmitter &ce : customs_)
        {
            if (!ce.enabled || ce.suppressRadius <= 0.0f || !ce.spriteFilter.empty())
            {
                continue;
            }
            const Vec3 d = pos - ce.origin;
            if (Dot(d, d) <= ce.suppressRadius * ce.suppressRadius)
            {
                customLastActivity_[ce.uniqueID] = simTime;
                if (ce.hideClassicParticles)
                {
                    hide = true;
                }
            }
        }
        if (!hide)
        {
            if (const Table *t = table_.load(std::memory_order_acquire))
            {
                for (const SuppressionZone &z : t->zones)
                {
                    if (!z.enabled || z.radius <= 0.0f || !z.spriteFilter.empty())
                    {
                        continue;
                    }
                    const Vec3 d = pos - z.origin;
                    if (Dot(d, d) <= z.radius * z.radius)
                    {
                        hide = true;
                        break;
                    }
                }
            }
        }
        return hide;
    }

    // ---- lock-free read, callable from the parallel entity draw tasks ----

    bool ShouldHide(const char *asset, uint64_t instanceId, const float origin[3],
                    bool *outKeepLight = nullptr) const
    {
        if (outKeepLight)
        {
            *outKeepLight = false;
        }
        const Table *t = table_.load(std::memory_order_acquire);
        if (!t || !origin)
        {
            return false;
        }
        const std::string key = Normalize(asset);
        const Vec3 pos = FromArray(origin);
        SpriteRule cfg;
        if (Resolve(*t, key, pos, cfg) && cfg.enabled && cfg.hideSprite)
        {
            if (outKeepLight)
            {
                *outKeepLight = cfg.keepSpriteLight;
            }
            return true;
        }
        bool zoneKeepLight = true;
        if (MatchZone(*t, key, pos, zoneKeepLight) ||
            (instanceId != 0 && FindBornHidden(instanceId, pos, zoneKeepLight)))
        {
            if (outKeepLight)
            {
                *outKeepLight = zoneKeepLight;
            }
            return true;
        }
        return false;
    }

    bool ShouldHide(const char *asset, const float origin[3], bool *outKeepLight = nullptr) const
    {
        return ShouldHide(asset, 0u, origin, outKeepLight);
    }

    bool HasRuleFor(const char *asset, const float origin[3]) const
    {
        const Table *t = table_.load(std::memory_order_acquire);
        if (!t)
        {
            return false;
        }
        const std::string key = Normalize(asset);
        const Vec3 pos = FromArray(origin);
        SpriteRule cfg;
        if (Resolve(*t, key, pos, cfg) && cfg.enabled)
        {
            return true;
        }
        for (const CustomEmitter &ce : customs_)
        {
            if (!ce.enabled || !ce.syncToSource || ce.suppressRadius <= 0.0f ||
                !MatchesFilter(key, ce.spriteFilter))
            {
                continue;
            }
            const Vec3 d = pos - ce.origin;
            if (Dot(d, d) <= ce.suppressRadius * ce.suppressRadius)
            {
                return true;
            }
        }
        return false;
    }

    bool HasActiveEffects() const
    {
        if (!puffs_.empty() || !nozzles_.empty() || !continuous_.empty())
        {
            return true;
        }
        for (const CustomEmitter &ce : customs_)
        {
            if (ce.enabled)
            {
                return true;
            }
        }
        const Table *t = table_.load(std::memory_order_acquire);
        if (!t)
        {
            return false;
        }
        if (!t->rules.empty() || !t->overrides.empty())
        {
            return true;
        }
        return std::any_of(t->zones.begin(), t->zones.end(),
                           [](const SuppressionZone &z) { return z.enabled && z.radius > 0.0f; });
    }

    void Reset()
    {
        instances_.clear();
        nozzles_.clear();
        continuous_.clear();
        puffs_.clear();
        pendingBursts_.clear();
        sites_.clear();
        customAccum_.clear();
        customLastActivity_.clear();
        PublishBornHidden(std::vector<BornHiddenEntry>{});
    }

    // ---- one frame ----

    void Step(double simTime, float dt, bool frozen, const float camPos[3],
              const Observation *obs, size_t obsCount)
    {
        cam_ = FromArray(camPos);
        const float dtc = frozen ? 0.0f : std::clamp(dt, 0.0f, 0.1f);
        ++step_;
        const Table *t = table_.load(std::memory_order_acquire);

        if (t)
        {
            for (size_t i = 0; i < obsCount; ++i)
            {
                Observe(*t, simTime, obs[i]);
            }
        }
        if (holdNozzles_)
        {
            for (Nozzle &n : nozzles_)
            {
                n.lastFeed = simTime;
            }
        }
        RetireStale(simTime);
        EmitAll(simTime, dtc);
        AdvancePuffs(dtc);
        BuildSites(simTime);
        RebuildBornHiddenSnapshot();
    }

    // ---- outputs ----

    struct SmokeBatch
    {
        float                noise[4];
        float                look[4];
        std::vector<QrVertex> vertices;   // 6 per puff, back to front
    };

    // Back-to-front puffs, split into runs of identical noise/look settings.
    void BuildSmokeBatches(std::vector<SmokeBatch> &out) const
    {
        out.clear();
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

        static const float kCorners[6][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, -1}, {1, 1}, {-1, 1}};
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
            const uint32_t packed = PackColor(p.color[0], p.color[1], p.color[2]);
            for (int c = 0; c < 6; ++c)
            {
                QrVertex v = {};
                v.position[0] = p.pos.x; v.position[1] = p.pos.y; v.position[2] = p.pos.z;
                v.packedColor = packed;
                v.texCoord[0] = kCorners[c][0]; v.texCoord[1] = kCorners[c][1];
                v.normal[0] = age01; v.normal[1] = size; v.normal[2] = p.seed;
                v.texCoordLayer1[0] = p.alpha; v.texCoordLayer1[1] = p.density;
                v.cluster = p.cluster;
                out.back().vertices.push_back(v);
            }
        }
    }

    // GPU emitters and curl fields for the frame, nearest sources first.
    void CollectGpu(std::vector<QrParticleEmitterInfo> &emitters, std::vector<QrVectorFieldVolume> &fields) const
    {
        emitters.clear();
        fields.clear();
        struct Cand { float d2; const Source *s; };
        std::vector<Source> sources;
        GatherSources(sources);
        std::vector<Cand> cands;
        for (const Source &s : sources)
        {
            if (HasAnyGpuLayer(s.effect))
            {
                const Vec3 d = s.origin - cam_;
                cands.push_back({Dot(d, d), &s});
            }
        }
        std::sort(cands.begin(), cands.end(), [](const Cand &a, const Cand &b) { return a.d2 < b.d2; });

        for (const Cand &c : cands)
        {
            const Source &s = *c.s;
            AppendSourceGpuEmitters(s, emitters);
            if (s.effect.gpu.curl && HasActiveGpuLayer(s.effect) && fields.size() < QR_MAX_VECTOR_FIELD_VOLUMES)
            {
                fields.push_back(BuildCurlFieldVolume(s));
            }
        }
    }

    std::vector<QrParticleBurstInfo> TakeBursts()
    {
        std::vector<QrParticleBurstInfo> out;
        out.swap(pendingBursts_);
        return out;
    }

    const std::vector<Site> &Sites() const { return sites_; }
    size_t LivePuffs() const { return puffs_.size(); }
    size_t ActiveNozzles() const { return nozzles_.size(); }
    size_t ActiveContinuous() const { return continuous_.size(); }
    uint64_t DroppedPuffs() const { return dropped_; }
    void SeedRandom(uint32_t seed) { rng_ = seed ? seed : 1u; }

    // Submits only the volumetric smoke batches for the frame (useful when another
    // layer owns particle emitters / vector fields upload and merges CollectGpu()).
    QrResult SubmitSmoke(QrInstance instance) const
    {
        std::vector<SmokeBatch> batches;
        BuildSmokeBatches(batches);
        for (SmokeBatch &b : batches)
        {
            QrRasterizedGeometryUploadInfo info = {};
            info.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT;
            info.vertexCount = static_cast<uint32_t>(b.vertices.size());
            info.pVertices = b.vertices.data();
            info.transform.matrix[0][0] = 1.0f; info.transform.matrix[1][1] = 1.0f; info.transform.matrix[2][2] = 1.0f;
            info.color.data[0] = info.color.data[1] = info.color.data[2] = info.color.data[3] = 1.0f;
            info.material = QR_NO_MATERIAL;
            info.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE | QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST |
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

    // Submits the frame to the instance through the public API: the smoke as
    // rasterized geometry, then the emitters and the fields.
    QrResult Submit(QrInstance instance) const
    {
        QrResult r = SubmitSmoke(instance);
        if (r != QR_SUCCESS)
        {
            return r;
        }
        std::vector<QrParticleEmitterInfo> emitters;
        std::vector<QrVectorFieldVolume> fields;
        CollectGpu(emitters, fields);
        r = qrUploadParticleEmitters(instance, static_cast<uint32_t>(emitters.size()),
                                     emitters.empty() ? nullptr : emitters.data());
        if (r != QR_SUCCESS)
        {
            return r;
        }
        r = qrSetVectorFieldVolumes(instance, static_cast<uint32_t>(fields.size()), fields.empty() ? nullptr : fields.data());
        return r;
    }

private:
    struct Table
    {
        std::unordered_map<std::string, SpriteRule> rules;
        std::vector<SpriteOverride>                 overrides;
        std::vector<SuppressionZone>                zones;
    };

    struct Instance
    {
        Vec3     firstOrigin, lastOrigin, velocity;
        double   lastTime = 0.0;
        uint64_t lastStep = 0;
        uint32_t lastFrame = 0;
        uint32_t seen = 0;
        bool     velocityKnown = false;
        bool     fed = false;          // fed a nozzle already
        bool     burstDone = false;
        bool     bornHidden = false;
        bool     bornKeepLight = true;
    };

    struct BornHiddenEntry
    {
        uint64_t instanceId = 0;
        Vec3     lastOrigin = {};
        bool     keepLight = true;
    };

    struct Nozzle
    {
        uint64_t    id = 0;
        std::string key;
        SpriteRule  cfg;
        Vec3        origin, direction;
        double      lastFeed = 0.0;
        float       accum = 0.0f;
        uint32_t    cluster = 0;
    };

    struct Continuous
    {
        std::string key;
        SpriteRule  cfg;
        Vec3        origin, direction;
        uint64_t    lastStep = 0;
        float       accum = 0.0f;
        uint32_t    cluster = 0;
    };

    struct Puff
    {
        Vec3     pos, vel;
        float    age = 0, life = 1, sizeStart = 0.2f, sizeEnd = 1.0f, alpha = 1, density = 1, seed = 0;
        float    drag = 0, buoyancy = 0, color[3] = {1, 1, 1};
        float    noise[4] = {}, look[4] = {};
        uint32_t cluster = 0;
    };

    struct Source
    {
        uint64_t     uniqueId = 0;
        Vec3         origin, direction;
        float        sizeScale = 1.0f;
        uint32_t     cluster = 0;
        EffectPreset effect;
    };

    static bool HasAnyGpuLayer(const EffectPreset &fx)
    {
        if (fx.gpu.enabled || fx.gpu.curl)
        {
            return true;
        }
        return std::any_of(fx.extraGpu.begin(), fx.extraGpu.end(), [](const GpuLayer &g) { return g.enabled; });
    }

    static bool HasActiveGpuLayer(const EffectPreset &fx)
    {
        if (fx.gpu.enabled && fx.gpu.spawnRate > 0.0f)
        {
            return true;
        }
        return std::any_of(fx.extraGpu.begin(), fx.extraGpu.end(),
                           [](const GpuLayer &g) { return g.enabled && g.spawnRate > 0.0f; });
    }

    static void AppendSourceGpuEmitters(const Source &s, std::vector<QrParticleEmitterInfo> &emitters)
    {
        auto pushLayer = [&](const GpuLayer &g, uint64_t layerId) {
            if (!g.enabled || g.spawnRate <= 0.0f || emitters.size() >= kMaxGpuEmitters)
            {
                return;
            }
            QrParticleEmitterInfo e = {};
            e.uniqueID = layerId;
            e.spawnRate = g.spawnRate;
            e.lightStyleIndex = QR_PARTICLE_NO_LIGHT_STYLE;
            e.burst = FillBurstFromLayer(s, g, 1u);
            emitters.push_back(e);
        };
        pushLayer(s.effect.gpu, s.uniqueId);
        for (size_t li = 0; li < s.effect.extraGpu.size(); ++li)
        {
            pushLayer(s.effect.extraGpu[li], s.uniqueId | (static_cast<uint64_t>(li + 1u) << 32u));
        }
    }

    static QrVectorFieldVolume BuildCurlFieldVolume(const Source &s)
    {
        const GpuLayer &g = s.effect.gpu;
        QrVectorFieldVolume v = {};
        v.kind = QR_VECTOR_FIELD_KIND_CURL_NOISE;
        const Vec3 centre = s.origin + s.direction * (g.curlRadius * 0.5f);
        const float r = g.curlRadius * s.sizeScale;
        v.worldFromLocal.matrix[0][0] = r; v.worldFromLocal.matrix[1][1] = r; v.worldFromLocal.matrix[2][2] = r;
        v.worldFromLocal.matrix[0][3] = centre.x; v.worldFromLocal.matrix[1][3] = centre.y;
        v.worldFromLocal.matrix[2][3] = centre.z;
        v.intensity = g.curlIntensity; v.maxSpeed = g.curlMaxSpeed; v.tightness = 0.0f; v.edgeFalloff = 0.4f;
        v.curlFrequency = g.curlFrequency; v.curlScrollSpeed = g.curlScrollSpeed;
        return v;
    }

    // ---- rule resolution ----

    static bool Resolve(const Table &t, const std::string &key, Vec3 origin, SpriteRule &out)
    {
        const SpriteOverride *best = nullptr;
        float bestD2 = 0.0f;
        for (const SpriteOverride &o : t.overrides)
        {
            if (o.settings.asset != key)
            {
                continue;
            }
            const Vec3 d = origin - o.anchor;
            const float d2 = Dot(d, d);
            if (d2 <= o.matchRadius * o.matchRadius && (!best || d2 < bestD2))
            {
                best = &o;
                bestD2 = d2;
            }
        }
        if (best)
        {
            out = best->settings;
            return true;
        }
        const auto it = t.rules.find(key);
        if (it == t.rules.end())
        {
            return false;
        }
        out = it->second;
        return true;
    }

    static bool MatchesFilter(const std::string &assetNorm, const std::string &filterNorm)
    {
        return filterNorm.empty() || assetNorm.find(filterNorm) != std::string::npos;
    }

    static bool MatchZone(const Table &t, const std::string &key, Vec3 origin, bool &outKeepLight)
    {
        const SuppressionZone *best = nullptr;
        float bestD2 = 0.0f;
        for (const SuppressionZone &z : t.zones)
        {
            if (!z.enabled || z.radius <= 0.0f || !MatchesFilter(key, z.spriteFilter))
            {
                continue;
            }
            const Vec3 d = origin - z.origin;
            const float d2 = Dot(d, d);
            if (d2 <= z.radius * z.radius && (!best || d2 < bestD2))
            {
                best = &z;
                bestD2 = d2;
            }
        }
        if (!best)
        {
            return false;
        }
        outKeepLight = best->keepSpriteLight;
        return true;
    }

    bool FindBornHidden(uint64_t instanceId, Vec3 origin, bool &outKeepLight) const
    {
        const std::vector<BornHiddenEntry> *entries = bornHidden_.load(std::memory_order_acquire);
        if (!entries || entries->empty())
        {
            return false;
        }
        const auto it = std::lower_bound(entries->begin(), entries->end(), instanceId,
                                         [](const BornHiddenEntry &e, uint64_t id) { return e.instanceId < id; });
        if (it == entries->end() || it->instanceId != instanceId)
        {
            return false;
        }
        if (Length(origin - it->lastOrigin) > kRebornJumpMeters)
        {
            return false;
        }
        outKeepLight = it->keepLight;
        return true;
    }

    void PublishTable(std::vector<SpriteRule> rules, std::vector<SpriteOverride> overrides,
                      std::vector<SuppressionZone> zones)
    {
        auto table = std::make_unique<Table>();
        for (SpriteRule &r : rules)
        {
            r.asset = Normalize(r.asset.c_str());
            table->rules[r.asset] = r;
        }
        for (SpriteOverride &o : overrides)
        {
            o.settings.asset = Normalize(o.settings.asset.c_str());
            table->overrides.push_back(o);
        }
        for (SuppressionZone &z : zones)
        {
            z.spriteFilter = Normalize(z.spriteFilter.c_str());
            table->zones.push_back(std::move(z));
        }
        Publish(std::move(table));
    }

    void Publish(std::unique_ptr<Table> table)
    {
        const Table *fresh = table.get();
        retired_.push_back(std::move(table));
        table_.store(fresh, std::memory_order_release);
        // Older tables stay alive until the next Reset-free publish batch: a draw
        // task may still hold the pointer it loaded, so only drop the ones two
        // generations old.
        if (retired_.size() > 3)
        {
            retired_.erase(retired_.begin());
        }
    }

    void PublishBornHidden(std::vector<BornHiddenEntry> entries)
    {
        auto snapshot = std::make_unique<std::vector<BornHiddenEntry>>(std::move(entries));
        const std::vector<BornHiddenEntry> *fresh = snapshot.get();
        retiredBornHidden_.push_back(std::move(snapshot));
        bornHidden_.store(fresh, std::memory_order_release);
        if (retiredBornHidden_.size() > 3)
        {
            retiredBornHidden_.erase(retiredBornHidden_.begin());
        }
    }

    void ClearBornHidden()
    {
        for (auto &kv : instances_)
        {
            kv.second.bornHidden = false;
        }
        PublishBornHidden(std::vector<BornHiddenEntry>{});
    }

    void RebuildBornHiddenSnapshot()
    {
        std::vector<BornHiddenEntry> entries;
        for (const auto &kv : instances_)
        {
            if (kv.second.bornHidden && kv.second.lastStep == step_)
            {
                entries.push_back({kv.first, kv.second.lastOrigin, kv.second.bornKeepLight});
            }
        }
        std::sort(entries.begin(), entries.end(),
                  [](const BornHiddenEntry &a, const BornHiddenEntry &b) { return a.instanceId < b.instanceId; });
        PublishBornHidden(std::move(entries));
    }

    // ---- frame stages ----

    float Rand01()
    {
        rng_ ^= rng_ << 13;
        rng_ ^= rng_ >> 17;
        rng_ ^= rng_ << 5;
        return static_cast<float>(rng_ & 0xFFFFFFu) / 16777216.0f;
    }
    float RandRange(float lo, float hi) { return lo + (hi - lo) * Rand01(); }

    Vec3 ConeDirection(Vec3 axis, float halfAngle)
    {
        axis = Normalized(axis);
        const Vec3 helper = std::fabs(axis.z) < 0.9f ? Vec3{0, 0, 1} : Vec3{1, 0, 0};
        const Vec3 u = Normalized({axis.y * helper.z - axis.z * helper.y, axis.z * helper.x - axis.x * helper.z,
                                   axis.x * helper.y - axis.y * helper.x});
        const Vec3 v = {axis.y * u.z - axis.z * u.y, axis.z * u.x - axis.x * u.z, axis.x * u.y - axis.y * u.x};
        const float cosT = 1.0f - Rand01() * (1.0f - std::cos(halfAngle));
        const float sinT = std::sqrt(std::max(0.0f, 1.0f - cosT * cosT));
        const float phi = Rand01() * 6.2831853f;
        return axis * cosT + u * (sinT * std::cos(phi)) + v * (sinT * std::sin(phi));
    }

    Vec3 ResolveDirection(const SpriteRule &cfg, const Observation &o, const Instance &inst) const
    {
        switch (cfg.directionMode)
        {
        case DirMode::Fixed:
            return Normalized(cfg.fixedDirection);
        case DirMode::Velocity:
            if (inst.velocityKnown && Length(inst.velocity) > 1e-4f)
            {
                return Normalized(inst.velocity);
            }
            break;
        case DirMode::EntityAngles:
            if (Length(FromArray(o.forward)) > 1e-4f)
            {
                return Normalized(FromArray(o.forward));
            }
            break;
        case DirMode::SurfaceNormal:
            if (Length(FromArray(o.wallNormal)) > 1e-4f)
            {
                return Normalized(FromArray(o.wallNormal));
            }
            break;
        case DirMode::Auto:
            if (inst.velocityKnown && Length(inst.velocity) > kMovingSpeed)
            {
                return Normalized(inst.velocity);
            }
            if (Length(FromArray(o.forward)) > 1e-4f)
            {
                return Normalized(FromArray(o.forward));
            }
            if (Length(FromArray(o.wallNormal)) > 1e-4f)
            {
                return Normalized(FromArray(o.wallNormal));
            }
            break;
        }
        return {0.0f, 0.0f, 1.0f};
    }

    std::unordered_map<uint64_t, Instance>::iterator FindLiveInstance(uint64_t instanceId, Vec3 origin)
    {
        auto it = instances_.find(instanceId);
        // A host may reuse an id for a different sprite (a freed entity slot taken by the
        // next puff): an id that was not seen last step, or that jumped, is a new sprite.
        if (it != instances_.end() &&
            (step_ - it->second.lastStep > 1 || Length(origin - it->second.lastOrigin) > kRebornJumpMeters))
        {
            instances_.erase(it);
            it = instances_.end();
        }
        return it;
    }

    struct ZoneTouch
    {
        bool inZone = false;
        bool keepLight = true;
    };

    struct TouchOutcome
    {
        bool born = false;
        bool wrapped = false;
    };

    Instance &TouchInstance(std::unordered_map<uint64_t, Instance>::iterator it, Vec3 origin,
                            double now, const Observation &o, ZoneTouch zone, TouchOutcome &outcome)
    {
        outcome.born = (it == instances_.end());
        if (outcome.born)
        {
            Instance fresh;
            fresh.firstOrigin = origin;
            fresh.lastOrigin = origin;
            fresh.lastTime = now;
            fresh.lastFrame = o.frame;
            fresh.bornHidden = zone.inZone;
            fresh.bornKeepLight = zone.keepLight;
            it = instances_.emplace(o.instanceId, fresh).first;
        }
        Instance &inst = it->second;
        outcome.wrapped = !outcome.born && o.frame < inst.lastFrame;
        ++inst.seen;
        const Vec3 hostVelocity = o.prevDt > 1e-3f ? (origin - FromArray(o.prevOrigin)) * (1.0f / o.prevDt) : Vec3{};
        // A host that copies the new origin into the previous one on a spawn (Quake does) reports
        // a zero velocity for a sprite that is merely new: that is "unknown", not "standing still".
        if (o.prevDt > 1e-3f && !(outcome.born && Length(hostVelocity) < 1e-4f))
        {
            inst.velocity = hostVelocity;
            inst.velocityKnown = true;
        }
        else if (!outcome.born && now > inst.lastTime + 1e-4)
        {
            inst.velocity = (origin - inst.lastOrigin) * static_cast<float>(1.0 / (now - inst.lastTime));
            inst.velocityKnown = true;
        }
        if (zone.inZone && inst.bornHidden)
        {
            inst.bornKeepLight = zone.keepLight;
        }
        inst.lastOrigin = origin;
        inst.lastTime = now;
        inst.lastStep = step_;
        inst.lastFrame = o.frame;
        return inst;
    }

    static Tracking ResolveTrackingMode(const SpriteRule &cfg, const Observation &o, const Instance &inst,
                                        bool &outUndecided)
    {
        outUndecided = false;
        if (cfg.tracking != Tracking::Auto)
        {
            return cfg.tracking;
        }
        if (o.isStatic)
        {
            return Tracking::Continuous;
        }
        if (inst.velocityKnown)
        {
            return Length(inst.velocity) > kMovingSpeed ? Tracking::PuffStream : Tracking::Continuous;
        }
        if (inst.seen >= 3)
        {
            return Tracking::Continuous; // never seen moving (a frozen clock measures nothing)
        }
        outUndecided = true;
        return Tracking::Auto;
    }

    void TouchCustomEmittersForSprite(const std::string &key, Vec3 origin, double now)
    {
        for (const CustomEmitter &ce : customs_)
        {
            if (!ce.enabled || !ce.syncToSource || ce.suppressRadius <= 0.0f ||
                !MatchesFilter(key, ce.spriteFilter))
            {
                continue;
            }
            const Vec3 d = origin - ce.origin;
            if (Dot(d, d) <= ce.suppressRadius * ce.suppressRadius)
            {
                customLastActivity_[ce.uniqueID] = now;
            }
        }
    }

    void ApplyTrackedSprite(const std::string &key, const SpriteRule &cfg, const Observation &o,
                            Instance &inst, double now, bool wrapped)
    {
        bool undecided = false;
        const Tracking mode = ResolveTrackingMode(cfg, o, inst, undecided);
        if (undecided)
        {
            return; // undecided until the sprite has moved (or stayed) for a frame
        }

        const Vec3 origin = FromArray(o.origin);
        const Vec3 dir = ResolveDirection(cfg, o, inst);
        switch (mode)
        {
        case Tracking::PuffStream:
            if (!inst.fed)
            {
                inst.fed = true;
                FeedNozzle(key, cfg, inst.firstOrigin, dir, now, o.cluster);
            }
            break;
        case Tracking::Continuous:
        {
            Continuous &c = continuous_[o.instanceId];
            c.key = key;
            c.cfg = cfg;
            c.origin = origin + cfg.offset;
            c.direction = dir;
            c.lastStep = step_;
            c.cluster = o.cluster;
            break;
        }
        case Tracking::BurstOnSpawn:
            if (!inst.burstDone || wrapped)
            {
                inst.burstDone = true;
                FireBurst(cfg, origin + cfg.offset, dir, o.cluster);
            }
            break;
        case Tracking::Auto:
            break;
        }
    }

    void Observe(const Table &t, double now, const Observation &o)
    {
        if (!o.asset || o.alpha <= 0.0f)
        {
            return;
        }
        const std::string key = Normalize(o.asset);
        const Vec3 origin = FromArray(o.origin);
        TouchCustomEmittersForSprite(key, origin, now);

        SpriteRule cfg;
        const bool hasRule = Resolve(t, key, origin, cfg) && cfg.enabled;
        ZoneTouch zone;
        zone.inZone = MatchZone(t, key, origin, zone.keepLight);
        const auto it = FindLiveInstance(o.instanceId, origin);
        const bool prevBornHidden = (it != instances_.end()) && it->second.bornHidden;
        if (!hasRule && !zone.inZone && !prevBornHidden)
        {
            return;
        }

        TouchOutcome outcome;
        Instance &inst = TouchInstance(it, origin, now, o, zone, outcome);
        if (hasRule)
        {
            ApplyTrackedSprite(key, cfg, o, inst, now, outcome.wrapped);
        }
    }

    void FeedNozzle(const std::string &key, const SpriteRule &cfg, Vec3 birth, Vec3 dir, double now, uint32_t cluster)
    {
        for (Nozzle &n : nozzles_)
        {
            if (n.key == key && Length(n.origin - (birth + cfg.offset)) <= kNozzleMergeRadius)
            {
                n.lastFeed = now;
                n.cfg = cfg;
                n.direction = Normalized(n.direction * 0.5f + dir * 0.5f, dir);
                n.cluster = cluster;
                return;
            }
        }
        Nozzle n;
        n.id = ++nozzleCounter_;
        n.key = key;
        n.cfg = cfg;
        n.origin = birth + cfg.offset;
        n.direction = dir;
        n.lastFeed = now;
        n.cluster = cluster;
        nozzles_.push_back(n);
    }

    void RetireStale(double now)
    {
        for (auto it = instances_.begin(); it != instances_.end();)
        {
            it = (step_ - it->second.lastStep > 2 && now - it->second.lastTime > 1.0) ? instances_.erase(it) : std::next(it);
        }
        for (auto it = continuous_.begin(); it != continuous_.end();)
        {
            it = it->second.lastStep != step_ ? continuous_.erase(it) : std::next(it);
        }
        nozzles_.erase(std::remove_if(nozzles_.begin(), nozzles_.end(),
                                      [&](const Nozzle &n) { return now - n.lastFeed > kNozzleHoldSeconds + 2.0; }),
                       nozzles_.end());
    }

    void EmitAll(double now, float dt)
    {
        for (Nozzle &n : nozzles_)
        {
            if (now - n.lastFeed <= kNozzleHoldSeconds)
            {
                EmitSmoke(n.cfg.effect.smoke, n.cfg.sizeScale, n.origin, n.direction, n.cluster, n.accum, dt);
            }
        }
        for (auto &kv : continuous_)
        {
            Continuous &c = kv.second;
            EmitSmoke(c.cfg.effect.smoke, c.cfg.sizeScale, c.origin, c.direction, c.cluster, c.accum, dt);
        }
        for (const CustomEmitter &ce : customs_)
        {
            if (IsCustomActive(ce, now))
            {
                float &acc = customAccum_[ce.uniqueID];
                EmitSmoke(ce.effect.smoke, ce.sizeScale, ce.origin, ce.direction, ce.cluster, acc, dt);
            }
            else
            {
                customAccum_[ce.uniqueID] = 0.0f;
            }
        }
    }

    bool NozzleActive(const Nozzle &n, double now) const { return now - n.lastFeed <= kNozzleHoldSeconds; }

    void EmitSmoke(const SmokeLayer &s, float sizeScale, Vec3 origin, Vec3 dir, uint32_t cluster, float &accum, float dt)
    {
        if (!s.enabled || dt <= 0.0f)
        {
            return;
        }
        accum += s.spawnRate * dt;
        const int n = static_cast<int>(accum);
        accum -= static_cast<float>(n);
        for (int i = 0; i < n; ++i)
        {
            SpawnPuff(s, sizeScale, origin, dir, cluster);
        }
    }

    void SpawnPuff(const SmokeLayer &s, float sizeScale, Vec3 origin, Vec3 dir, uint32_t cluster)
    {
        if (puffs_.size() >= kMaxSmokePuffs)
        {
            ++dropped_;
            puffs_.erase(puffs_.begin()); // recycle the oldest (the pool is ordered by birth)
        }
        Puff p;
        const Vec3 jitter = {RandRange(-s.originJitter, s.originJitter), RandRange(-s.originJitter, s.originJitter),
                             RandRange(-s.originJitter, s.originJitter)};
        p.pos = origin + jitter;
        p.vel = ConeDirection(dir, s.coneHalfAngle) * RandRange(s.speedMin, s.speedMax);
        p.life = std::max(0.05f, RandRange(s.lifetimeMin, s.lifetimeMax));
        p.sizeStart = s.sizeStart * sizeScale * RandRange(0.8f, 1.2f);
        p.sizeEnd = s.sizeEnd * sizeScale;
        p.alpha = s.alpha;
        p.density = s.density;
        p.seed = Rand01();
        p.drag = s.drag;
        p.buoyancy = s.buoyancy;
        std::memcpy(p.color, s.color, sizeof(p.color));
        std::memcpy(p.noise, s.noise, sizeof(p.noise));
        std::memcpy(p.look, s.look, sizeof(p.look));
        p.cluster = cluster;
        puffs_.push_back(p);
    }

    void AdvancePuffs(float dt)
    {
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
            MovePuff(p, dt);
            if (host_.clusterAt)
            {
                const float pos[3] = {p.pos.x, p.pos.y, p.pos.z};
                const uint32_t c = host_.clusterAt(pos, host_.user);
                if (c)
                {
                    p.cluster = c;
                }
            }
            ++i;
        }
    }

    bool Solid(Vec3 v) const
    {
        if (!host_.pointInSolid)
        {
            return false;
        }
        const float pos[3] = {v.x, v.y, v.z};
        return host_.pointInSolid(pos, host_.user);
    }

    void MovePuff(Puff &p, float dt) const
    {
        const Vec3 next = p.pos + p.vel * dt;
        if (!Solid(next))
        {
            p.pos = next;
            return;
        }
        const Vec3 slideH = {next.x, next.y, p.pos.z};
        const Vec3 slideV = {p.pos.x, p.pos.y, next.z};
        if (!Solid(slideH))
        {
            p.pos = slideH;
            p.vel.z = 0.0f;
        }
        else if (!Solid(slideV))
        {
            p.pos = slideV;
            p.vel.x = p.vel.y = 0.0f;
        }
        else
        {
            p.vel = {};
        }
    }

    void FireBurst(const SpriteRule &cfg, Vec3 origin, Vec3 dir, uint32_t cluster)
    {
        const EffectPreset &e = cfg.effect;
        if (e.smoke.enabled)
        {
            for (int i = 0; i < static_cast<int>(e.smoke.burstCount); ++i)
            {
                SpawnPuff(e.smoke, cfg.sizeScale, origin, dir, cluster);
            }
        }
        if (e.gpu.enabled)
        {
            Source s;
            s.origin = origin;
            s.direction = dir;
            s.sizeScale = cfg.sizeScale;
            s.cluster = cluster;
            s.effect = e;
            QrParticleBurstInfo b = FillBurst(s, std::max(1u, e.gpu.burst.count > 1u ? e.gpu.burst.count : 24u));
            pendingBursts_.push_back(b);
        }
    }

    static QrParticleBurstInfo FillBurstFromLayer(const Source &s, const GpuLayer &g, uint32_t count)
    {
        QrParticleBurstInfo b = g.burst;
        b.origin.data[0] = s.origin.x; b.origin.data[1] = s.origin.y; b.origin.data[2] = s.origin.z;
        b.direction.data[0] = s.direction.x; b.direction.data[1] = s.direction.y; b.direction.data[2] = s.direction.z;
        b.cluster = s.cluster;
        b.count = count;
        b.sizeStartMin *= s.sizeScale;
        b.sizeStartMax *= s.sizeScale;
        return b;
    }

    static QrParticleBurstInfo FillBurst(const Source &s, uint32_t count)
    {
        return FillBurstFromLayer(s, s.effect.gpu, count);
    }

    bool IsCustomActive(const CustomEmitter &ce, double now) const
    {
        if (!ce.enabled)
        {
            return false;
        }
        if (!ce.syncToSource || ignoreSourceSync_)
        {
            return true;
        }
        const auto it = customLastActivity_.find(ce.uniqueID);
        return it != customLastActivity_.end() && it->second >= 0.0 &&
               (now - it->second) <= static_cast<double>(std::max(0.05f, ce.sourceHoldSeconds));
    }

    void GatherSources(std::vector<Source> &out) const
    {
        for (const Nozzle &n : nozzles_)
        {
            // active nozzles only: the emitter would otherwise keep spawning after the jet stopped
            if (n.lastFeed + kNozzleHoldSeconds >= lastNow_)
            {
                Source s;
                s.uniqueId = (1ull << 60) | n.id;
                s.origin = n.origin; s.direction = n.direction; s.sizeScale = n.cfg.sizeScale;
                s.cluster = n.cluster; s.effect = n.cfg.effect;
                out.push_back(s);
            }
        }
        for (const auto &kv : continuous_)
        {
            Source s;
            s.uniqueId = (2ull << 60) | (kv.first & 0x0FFFFFFFFFFFFFFFull);
            s.origin = kv.second.origin; s.direction = kv.second.direction; s.sizeScale = kv.second.cfg.sizeScale;
            s.cluster = kv.second.cluster; s.effect = kv.second.cfg.effect;
            out.push_back(s);
        }
        for (const CustomEmitter &ce : customs_)
        {
            if (!IsCustomActive(ce, lastNow_))
            {
                continue;
            }
            Source s;
            s.uniqueId = (3ull << 60) | (ce.uniqueID & 0x0FFFFFFFFFFFFFFFull);
            s.origin = ce.origin; s.direction = Normalized(ce.direction); s.sizeScale = ce.sizeScale;
            s.cluster = ce.cluster; s.effect = ce.effect;
            out.push_back(s);
        }
    }

    void BuildSites(double now)
    {
        lastNow_ = now;
        sites_.clear();
        for (const Nozzle &n : nozzles_)
        {
            Site s;
            s.kind = Site::Nozzle; s.id = n.id; s.asset = n.key; s.origin = n.origin; s.direction = n.direction;
            s.active = NozzleActive(n, now); s.hidden = n.cfg.hideSprite;
            sites_.push_back(s);
        }
        for (const auto &kv : continuous_)
        {
            Site s;
            s.kind = Site::Sprite; s.id = kv.first; s.asset = kv.second.key; s.origin = kv.second.origin;
            s.direction = kv.second.direction; s.active = true; s.hidden = kv.second.cfg.hideSprite;
            sites_.push_back(s);
        }
        for (const CustomEmitter &ce : customs_)
        {
            Site s;
            s.kind = Site::Custom; s.id = ce.uniqueID; s.origin = ce.origin; s.direction = ce.direction;
            s.active = IsCustomActive(ce, now);
            sites_.push_back(s);
        }
    }

    static uint32_t PackColor(float r, float g, float b)
    {
        auto q = [](float v) { return static_cast<uint32_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
        return 0xFF000000u | (q(b) << 16) | (q(g) << 8) | q(r);
    }

    std::atomic<const Table *>                            table_{nullptr};
    std::vector<std::unique_ptr<Table>>                   retired_;
    std::atomic<const std::vector<BornHiddenEntry> *>     bornHidden_{nullptr};
    std::vector<std::unique_ptr<std::vector<BornHiddenEntry>>> retiredBornHidden_;
    HostCallbacks                         host_;
    std::vector<CustomEmitter>            customs_;
    std::unordered_map<uint64_t, float>   customAccum_;
    std::unordered_map<uint64_t, double>  customLastActivity_;
    std::unordered_map<uint64_t, Instance> instances_;
    std::vector<Nozzle>                   nozzles_;
    std::unordered_map<uint64_t, Continuous> continuous_;
    std::vector<Puff>                     puffs_;
    std::vector<QrParticleBurstInfo>      pendingBursts_;
    std::vector<Site>                     sites_;
    Vec3                                  cam_;
    bool                                  holdNozzles_ = false;
    bool                                  ignoreSourceSync_ = false;
    double                                lastNow_ = 0.0;
    uint64_t                              step_ = 0;
    uint64_t                              nozzleCounter_ = 0;
    uint64_t                              dropped_ = 0;
    uint32_t                              rng_ = 0x9E3779B9u;
};

} // namespace qray::fx

#endif // QRAY_SPRITE_EFFECTS_H
