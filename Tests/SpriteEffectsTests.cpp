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

#include <qray/sprite_effects.h>
#include <qray/level_effects.h>

#include <cmath>
#include <cstdio>

namespace
{

using namespace qray::fx;

int g_failures = 0;
int g_checks = 0;

void Check(bool condition, const char *label)
{
    ++g_checks;
    if (!condition)
    {
        ++g_failures;
        std::printf("FAIL: %s\n", label);
    }
}

SpriteRule SteamRule(const char *asset)
{
    SpriteRule r;
    r.asset = asset;
    r.effect = BuiltInPreset(PresetId::SteamJet);
    return r;
}

Observation Obs(const char *asset, uint64_t id, Vec3 origin, Vec3 prev, float prevDt, bool isStatic = false)
{
    Observation o;
    o.asset = asset;
    o.instanceId = id;
    o.origin[0] = origin.x; o.origin[1] = origin.y; o.origin[2] = origin.z;
    o.prevOrigin[0] = prev.x; o.prevOrigin[1] = prev.y; o.prevOrigin[2] = prev.z;
    o.prevDt = prevDt;
    o.isStatic = isStatic;
    return o;
}

const float kCam[3] = {0.0f, 0.0f, 0.0f};

bool SolidAboveZ5(const float p[3], void *) { return p[2] > 5.0f; }

void TestRulesAndOverrides()
{
    Runtime rt;
    SpriteRule rule = SteamRule("Progs\\S_Steam.spr");
    rule.keepSpriteLight = true;
    SpriteOverride ov;
    ov.settings = SteamRule("progs/s_steam.spr");
    ov.settings.hideSprite = false;
    ov.anchor = {10.0f, 0.0f, 0.0f};
    ov.matchRadius = 1.0f;
    rt.SetRules({rule}, {ov});

    const float farPos[3] = {0, 0, 0};
    const float nearPos[3] = {10.2f, 0.1f, 0.0f};
    bool keep = false;
    Check(rt.ShouldHide("progs/s_steam.spr", farPos, &keep) && keep, "rule hides sprite (case/backslash normalized) and keeps its light");
    Check(!rt.ShouldHide("progs/s_steam.spr", nearPos, &keep), "per-map override near its anchor wins over the global rule");
    Check(!rt.ShouldHide("progs/other.spr", farPos), "unknown asset is untouched");

    SpriteRule off = rule;
    off.enabled = false;
    rt.SetRules({off}, {});
    Check(!rt.ShouldHide("progs/s_steam.spr", farPos), "disabled rule does not hide");
}

void TestPuffStreamNozzle()
{
    Runtime rt;
    rt.SeedRandom(7);
    SpriteRule r = SteamRule("progs/s_steam.spr");
    rt.SetRules({r}, {});

    double now = 0.0;
    uint64_t id = 1;
    // QuakeC spawns a puff every 0.1 s that flies along +X at 2 m/s from the nozzle at (1,0,0).
    for (int tick = 0; tick < 10; ++tick)
    {
        const Observation o = Obs("progs/s_steam.spr", id++, {1.0f + 0.2f, 0, 0}, {1.0f, 0, 0}, 0.1f);
        rt.Step(now, 0.1f, false, kCam, &o, 1);
        now += 0.1;
    }
    Check(rt.ActiveNozzles() == 1, "ten births at one place coalesce into one nozzle");
    Check(rt.LivePuffs() > 0, "the nozzle spawns smoke puffs");
    bool aimedX = false;
    for (const Site &s : rt.Sites())
    {
        if (s.kind == Site::Nozzle)
        {
            aimedX = s.direction.x > 0.99f && s.active;
        }
    }
    Check(aimedX, "nozzle direction is inferred from puff velocity");

    // The game stops spawning: the jet must stop within the hold time and the puffs fade out.
    for (int tick = 0; tick < 5; ++tick)
    {
        rt.Step(now, 0.1f, false, kCam, nullptr, 0);
        now += 0.1;
    }
    std::vector<QrParticleEmitterInfo> emitters;
    std::vector<QrVectorFieldVolume> fields;
    rt.CollectGpu(emitters, fields);
    bool anyActive = false;
    for (const Site &s : rt.Sites())
    {
        anyActive = anyActive || (s.kind == Site::Nozzle && s.active);
    }
    Check(!anyActive, "nozzle goes inactive after the births stop");
    for (int tick = 0; tick < 60; ++tick)
    {
        rt.Step(now, 0.1f, false, kCam, nullptr, 0);
        now += 0.1;
    }
    Check(rt.LivePuffs() == 0, "all puffs of a stopped jet dissipate");
    Check(rt.ActiveNozzles() == 0, "stale nozzle is retired");
}

void TestStationaryAndBurst()
{
    Runtime rt;
    rt.SeedRandom(3);
    SpriteRule r = SteamRule("progs/s_light.spr");
    r.tracking = Tracking::Auto;
    rt.SetRules({r}, {});

    double now = 0.0;
    for (int tick = 0; tick < 5; ++tick)
    {
        const Observation o = Obs("progs/s_light.spr", 42, {2, 2, 2}, {2, 2, 2}, 0.1f, true);
        rt.Step(now, 0.1f, false, kCam, &o, 1);
        now += 0.1;
    }
    Check(rt.ActiveContinuous() == 1 && rt.LivePuffs() > 0, "a static sprite becomes a continuous emitter");
    rt.Step(now, 0.1f, false, kCam, nullptr, 0);
    Check(rt.ActiveContinuous() == 0, "the emitter stops as soon as the sprite is gone");

    Runtime burst;
    burst.SeedRandom(5);
    SpriteRule br = SteamRule("progs/s_explod.spr");
    br.tracking = Tracking::BurstOnSpawn;
    br.effect = BuiltInPreset(PresetId::SparksShower);
    burst.SetRules({br}, {});
    now = 0.0;
    int bursts = 0;
    for (int tick = 0; tick < 6; ++tick)
    {
        Observation o = Obs("progs/s_explod.spr", 9, {0, 0, 1}, {0, 0, 1}, 0.0f);
        o.frame = static_cast<uint32_t>(tick);
        burst.Step(now, 0.05f, false, kCam, &o, 1);
        bursts += static_cast<int>(burst.TakeBursts().size());
        now += 0.05;
    }
    Check(bursts == 1, "burst-on-spawn fires exactly once while the sprite animates");
    Observation wrap = Obs("progs/s_explod.spr", 9, {0, 0, 1}, {0, 0, 1}, 0.0f);
    wrap.frame = 0;
    burst.Step(now, 0.05f, false, kCam, &wrap, 1);
    Check(burst.TakeBursts().size() == 1, "a frame wrap fires the burst again");
}

void TestDirectionFallback()
{
    Runtime rt;
    SpriteRule r = SteamRule("a.spr");
    rt.SetRules({r}, {});
    Observation o = Obs("a.spr", 1, {0, 0, 0}, {0, 0, 0}, 0.0f, true);
    o.wallNormal[0] = 1.0f;
    rt.Step(0.0, 0.1f, false, kCam, &o, 1);
    Check(rt.Sites().size() == 1 && rt.Sites()[0].direction.x > 0.99f, "no velocity/forward -> wall normal");
    Observation none = Obs("a.spr", 2, {5, 0, 0}, {5, 0, 0}, 0.0f, true);
    rt.Step(0.1, 0.1f, false, kCam, &none, 1);
    bool up = false;
    for (const Site &s : rt.Sites())
    {
        up = up || (s.id == 2 && s.direction.z > 0.99f);
    }
    Check(up, "nothing known -> +Z");
    SpriteRule fixed = r;
    fixed.directionMode = DirMode::Fixed;
    fixed.fixedDirection = {0, 1, 0};
    rt.SetRules({fixed}, {});
    Observation f = Obs("a.spr", 3, {0, 0, 0}, {0, 0, 0}, 0.0f, true);
    rt.Step(0.2, 0.1f, false, kCam, &f, 1);
    bool y = false;
    for (const Site &s : rt.Sites())
    {
        y = y || (s.id == 3 && s.direction.y > 0.99f);
    }
    Check(y, "fixed direction mode");
}

void TestSmokeSimulation()
{
    Runtime rt;
    rt.SeedRandom(11);
    HostCallbacks cb;
    cb.pointInSolid = SolidAboveZ5;
    rt.SetHostCallbacks(cb);

    CustomEmitter ce;
    ce.uniqueID = 1;
    ce.origin = {0, 0, 4.9f};
    ce.direction = {0, 0, 1};
    ce.effect = BuiltInPreset(PresetId::SmokePlume);
    ce.effect.smoke.spawnRate = 60.0f;
    ce.effect.smoke.coneHalfAngle = 0.0f;
    rt.SetCustomEmitters({ce});

    double now = 0.0;
    for (int i = 0; i < 40; ++i)
    {
        rt.Step(now, 0.05f, false, kCam, nullptr, 0);
        now += 0.05;
    }
    std::vector<Runtime::SmokeBatch> batches;
    const float cam[3] = {0, 0, 0};
    rt.Step(now, 0.0f, false, cam, nullptr, 0);
    rt.BuildSmokeBatches(batches);
    Check(!batches.empty() && !batches[0].vertices.empty(), "smoke vertices are produced");
    bool belowCeiling = true;
    for (const auto &b : batches)
    {
        for (const QrVertex &v : b.vertices)
        {
            belowCeiling = belowCeiling && v.position[2] <= 5.0f + 1e-3f;
        }
    }
    Check(belowCeiling, "puffs never enter solid space (wall slide)");

    // Back to front: farther puffs come first.
    float prev = 1e9f;
    bool ordered = true;
    for (const auto &b : batches)
    {
        for (size_t i = 0; i < b.vertices.size(); i += 6)
        {
            const QrVertex &v = b.vertices[i];
            const float d2 = v.position[0] * v.position[0] + v.position[1] * v.position[1] + v.position[2] * v.position[2];
            ordered = ordered && d2 <= prev + 1e-4f;
            prev = d2;
        }
    }
    Check(ordered, "puffs are sorted back to front");

    // Frozen world: nothing ages or spawns.
    const size_t before = rt.LivePuffs();
    rt.Step(now, 0.1f, true, kCam, nullptr, 0);
    Check(rt.LivePuffs() == before, "a frozen step neither spawns nor ages puffs");
}

void TestGpuRouting()
{
    Runtime rt;
    std::vector<CustomEmitter> list;
    for (uint64_t i = 0; i < 200; ++i)
    {
        CustomEmitter ce;
        ce.uniqueID = i + 1;
        ce.origin = {static_cast<float>(i), 0, 0};
        ce.effect = BuiltInPreset(PresetId::FireEmbers);
        list.push_back(ce);
    }
    rt.SetCustomEmitters(list);
    rt.Step(0.0, 0.1f, false, kCam, nullptr, 0);

    std::vector<QrParticleEmitterInfo> emitters;
    std::vector<QrVectorFieldVolume> fields;
    rt.CollectGpu(emitters, fields);
    Check(emitters.size() == kMaxGpuEmitters, "GPU emitters are capped");
    Check(fields.size() == QR_MAX_VECTOR_FIELD_VOLUMES, "curl fields are capped to the SDK limit");
    Check(emitters.front().burst.origin.data[0] < emitters.back().burst.origin.data[0], "nearest sources come first");
    Check(fields.front().kind == QR_VECTOR_FIELD_KIND_CURL_NOISE, "curl field kind");
    Check(emitters.front().uniqueID != emitters.back().uniqueID, "emitter ids are distinct");
}

void TestIdReuse()
{
    Runtime rt;
    SpriteRule r = SteamRule("progs/s_steam.spr");
    r.tracking = Tracking::PuffStream;
    rt.SetRules({r}, {});
    double now = 0.0;
    // id 5 is a puff at nozzle A, then its slot is freed for a step and taken by a puff at nozzle B.
    Observation a = Obs("progs/s_steam.spr", 5, {0.2f, 0, 0}, {0, 0, 0}, 0.1f);
    rt.Step(now, 0.1f, false, kCam, &a, 1);
    now += 0.1;
    rt.Step(now, 0.1f, false, kCam, nullptr, 0);
    now += 0.1;
    Observation b = Obs("progs/s_steam.spr", 5, {20.2f, 0, 0}, {20.0f, 0, 0}, 0.1f);
    rt.Step(now, 0.1f, false, kCam, &b, 1);
    Check(rt.ActiveNozzles() == 2, "a reused sprite id that was unseen for a step is a new sprite");

    Runtime jump;
    jump.SetRules({r}, {});
    now = 0.0;
    Observation j1 = Obs("progs/s_steam.spr", 6, {0.2f, 0, 0}, {0, 0, 0}, 0.1f);
    jump.Step(now, 0.1f, false, kCam, &j1, 1);
    now += 0.1;
    Observation j2 = Obs("progs/s_steam.spr", 6, {30.2f, 0, 0}, {30.0f, 0, 0}, 0.1f);
    jump.Step(now, 0.1f, false, kCam, &j2, 1);
    Check(jump.ActiveNozzles() == 2, "a reused id that jumped between steps is a new sprite");
}

void TestQuakeSpawnSemantics()
{
    // Quake copies the new origin into the previous one when an entity appears.
    Runtime rt;
    rt.SetRules({SteamRule("progs/s_steam.spr")}, {});
    double now = 0.0;
    Observation first = Obs("progs/s_steam.spr", 1, {1, 0, 0}, {1, 0, 0}, 0.1f);
    rt.Step(now, 0.1f, false, kCam, &first, 1);
    Check(rt.ActiveNozzles() == 0 && rt.ActiveContinuous() == 0, "a newborn with a zero host velocity stays undecided");
    now += 0.1;
    Observation second = Obs("progs/s_steam.spr", 1, {1.2f, 0, 0}, {1, 0, 0}, 0.1f);
    rt.Step(now, 0.1f, false, kCam, &second, 1);
    Check(rt.ActiveNozzles() == 1, "the next observation shows it moving and feeds a nozzle");

    // A frozen clock measures nothing: a sprite that is never seen moving ends up continuous.
    Runtime frozen;
    frozen.SetRules({SteamRule("progs/s_steam.spr")}, {});
    for (int i = 0; i < 3; ++i)
    {
        Observation o = Obs("progs/s_steam.spr", 2, {5, 0, 0}, {5, 0, 0}, 0.0f);
        frozen.Step(0.0, 0.1f, true, kCam, &o, 1);
    }
    Check(frozen.ActiveContinuous() == 1, "a sprite never seen moving becomes a continuous emitter");
}

void TestHoldNozzles()
{
    Runtime rt;
    rt.SetRules({SteamRule("progs/s_steam.spr")}, {});
    double now = 0.0;
    uint64_t id = 1;
    for (int tick = 0; tick < 3; ++tick)
    {
        const Observation o = Obs("progs/s_steam.spr", id++, {1.2f, 0, 0}, {1.0f, 0, 0}, 0.1f);
        rt.Step(now, 0.1f, false, kCam, &o, 1);
        now += 0.1;
    }
    Check(rt.ActiveNozzles() == 1, "a nozzle exists");
    rt.SetHoldNozzles(true);
    for (int tick = 0; tick < 30; ++tick)
    {
        rt.Step(now, 0.1f, false, kCam, nullptr, 0);
        now += 0.1;
    }
    bool active = false;
    for (const Site &s : rt.Sites())
    {
        active = active || (s.kind == Site::Nozzle && s.active);
    }
    Check(active && rt.LivePuffs() > 0, "a held nozzle keeps emitting without new births");
    rt.SetHoldNozzles(false);
    for (int tick = 0; tick < 5; ++tick)
    {
        rt.Step(now, 0.1f, false, kCam, nullptr, 0);
        now += 0.1;
    }
    active = false;
    for (const Site &s : rt.Sites())
    {
        active = active || (s.kind == Site::Nozzle && s.active);
    }
    Check(!active, "the nozzle stops once the hold is released");
}

void TestSuppressionZonesAndBirthTracking()
{
    Runtime rt;
    SuppressionZone zone;
    zone.origin = {0.0f, 0.0f, 0.0f};
    zone.radius = 1.5f;
    zone.spriteFilter = "s_steam.spr";
    zone.keepSpriteLight = false;
    zone.enabled = true;
    rt.SetSuppressionZones({zone});

    bool keep = true;
    const float pIn[3] = {0.4f, 0.0f, 0.0f};
    const float pOut1[3] = {1.9f, 0.0f, 0.0f};
    const float pOut2[3] = {3.2f, 0.0f, 0.0f};
    const float pJump[3] = {20.0f, 0.0f, 0.0f};

    Check(rt.ShouldHide("progs/s_steam.spr", 101u, pIn, &keep) && !keep,
          "suppression zone hides matching sprite inside radius with keepLight=false");
    Check(!rt.ShouldHide("progs/s_explod.spr", 102u, pIn, &keep),
          "suppression zone sprite_filter ignores non-matching sprite");
    Check(!rt.ShouldHide("progs/s_steam.spr", 103u, pOut2, &keep),
          "sprite spawned outside zone is not hidden");

    // Frame 1: observe puff 101u inside zone
    const Observation f1 = Obs("progs/s_steam.spr", 101u, {0.4f, 0.0f, 0.0f}, {0.4f, 0.0f, 0.0f}, 0.0f);
    rt.Step(1.0, 0.05f, false, kCam, &f1, 1);

    // Frame 2: puff 101u flies outside radius (1.5m delta <= kRebornJumpMeters) -> stays hidden
    keep = true;
    Check(rt.ShouldHide("progs/s_steam.spr", 101u, pOut1, &keep) && !keep,
          "born-hidden sprite stays hidden after flying outside suppression radius");
    const Observation f2 = Obs("progs/s_steam.spr", 101u, {1.9f, 0.0f, 0.0f}, {0.4f, 0.0f, 0.0f}, 0.05f);
    rt.Step(1.05, 0.05f, false, kCam, &f2, 1);

    // Frame 3: flies even further -> continues hidden along entire flight trajectory
    Check(rt.ShouldHide("progs/s_steam.spr", 101u, pOut2, &keep) && !keep,
          "born-hidden sprite stays hidden on subsequent trajectory steps");

    // Reused entity slot jumps > kRebornJumpMeters away -> not mistakenly hidden
    Check(!rt.ShouldHide("progs/s_steam.spr", 101u, pJump, &keep),
          "reused instanceId jumping beyond kRebornJumpMeters is not hidden");

    // Clearing zones reveals sprites immediately
    rt.SetSuppressionZones({});
    Check(!rt.ShouldHide("progs/s_steam.spr", 101u, pIn, &keep),
          "clearing suppression zones reveals sprites immediately");
}

void VerifyLevelEffectsRoundTrip(const std::vector<LevelEffect> &effects)
{
    std::string dumped = "ad_swamp:\n  effects:\n";
    for (const LevelEffect &e : effects)
    {
        dumped += RenderLevelEffectEntry(e, {}, 2u);
    }
    std::vector<LevelEffect> reloaded;
    bool reloadedBlock = false;
    const bool parsedOk = ParseLevelEffectsYaml(dumped, "ad_swamp", reloaded, &reloadedBlock);
    Check(parsedOk && reloadedBlock && reloaded == effects,
          "RenderLevelEffectEntry -> ParseLevelEffectsYaml lossless round-trip");

    std::vector<CustomEmitter> ce;
    std::vector<SuppressionZone> zones;
    BuildRuntimeTablesFromLevelEffects(reloaded, ce, zones);
    const bool ceOk = ce.size() == 1 && std::fabs(ce[0].origin.x - 1.0f) < 1e-4f;
    const bool zoneOk = zones.size() == 1 && std::fabs(zones[0].radius - 1.75f) < 1e-4f && !zones[0].keepSpriteLight;
    Check(ceOk && zoneOk,
          "BuildRuntimeTablesFromLevelEffects converts Quake origin to meters and emits zone");
}

void TestLevelEffectsYamlAndRuntimeTables()
{
    const char *yaml =
        "ad_swamp:\n"
        "  effects:\n"
        "    - shape: heat_box\n"
        "      name: pit_1\n"
        "      origin: 80 0 -64\n"
        "      size: 4 2 2.2\n"
        "      edge_feather: 0.45\n"
        "      strength: 0.75\n"
        "      enabled: false\n"
        "    - shape: sprite_emitter\n"
        "      name: steam_vent\n"
        "      origin: 40 80 120\n"
        "      direction: 0 0 1\n"
        "      gpu_spawn_rate: 77\n"
        "      preset: sparks_shower\n"
        "      hide_sprites: true\n"
        "      suppress_radius: 1.75\n"
        "      sprite_filter: progs/s_steam.spr\n"
        "      keep_sprite_light: false\n"
        "      heat_haze: true\n"
        "      radius: 0.8\n"
        "      height: 2.4\n"
        "      strength: 0.55\n";

    std::vector<LevelEffect> effects;
    bool hasBlock = false;
    Check(ParseLevelEffectsYaml(yaml, "maps/ad_swamp.bsp", effects, &hasBlock) && hasBlock,
          "ParseLevelEffectsYaml finds ad_swamp effects block");
    Check(effects.size() == 2, "parsed both HeatBox and SpriteEmitter entries");
    if (effects.size() != 2)
    {
        return;
    }

    Check(effects[0].shape == LevelEffectShape::HeatBox && !effects[0].enabled,
          "HeatBox enabled/feather parsed cleanly");
    const QrDistortionPrimitive hb = MakeDistortionPrimitiveMeters(effects[0], 1u);
    Check(std::fabs(hb.axis.data[2] - 1.1f) < 1e-4f,
          "HeatBox half-height hz equals 0.5 * size[2]");

    const LevelEffect &se = effects[1];
    const bool seRateOk = se.shape == LevelEffectShape::SpriteEmitter && se.preset == PresetId::SparksShower;
    const bool seOverrideOk = se.gpu.enabled && std::fabs(se.gpu.spawnRate - 77.0f) < 1e-4f;
    Check(seRateOk && seOverrideOk && se.heatHaze && !se.keepSpriteLight,
          "two-pass field apply lets gpu_spawn_rate override preset even when listed before preset");
    Check(LevelEffectHasDistortion(se), "SpriteEmitter with heat_haze produces distortion");
    VerifyLevelEffectsRoundTrip(effects);
}

} // namespace

namespace
{

LevelEffect MakeLayeredOrbEmitter()
{
    LevelEffect layered = MakeDefaultSpriteEmitter(PresetId::MagicOrbs);
    layered.syncToSource = true;
    layered.gpu.curl = true;
    GpuEmitterSpec layer2 = layered.gpu;
    layer2.renderMode = QR_GPU_PARTICLE_RENDER_SPARK;
    layer2.spawnRate = 25.0f;
    layer2.curl = false;
    layered.extraGpuLayers.push_back(layer2);
    return layered;
}

void StepCollectLevelEffectGpu(const std::vector<LevelEffect> &effects, bool ignoreSync,
                               std::vector<QrParticleEmitterInfo> &gpuEm,
                               std::vector<QrVectorFieldVolume> &gpuFields)
{
    std::vector<CustomEmitter> ceList;
    std::vector<SuppressionZone> zones;
    BuildRuntimeTablesFromLevelEffects(effects, ceList, zones);
    Runtime rt;
    rt.SetCustomEmitters(ceList);
    rt.SetTables({}, {}, zones);
    rt.SetIgnoreSourceSync(ignoreSync);
    rt.Step(1.0, 0.05f, false, kCam, nullptr, 0);
    rt.CollectGpu(gpuEm, gpuFields);
}

void TestGroupMatchingAndTags()
{
    LevelEffect a = MakeDefaultSpriteEmitter(PresetId::SteamJet);
    a.spriteFilter = "progs/s_steam.spr";
    LevelEffect b = MakeDefaultSpriteEmitter(PresetId::SteamJet);
    b.spriteFilter = "PROGS\\S_Steam.spr";
    LevelEffect c = MakeDefaultSpriteEmitter(PresetId::SparksShower);
    c.spriteFilter = "progs/s_spark.spr";

    Check(LevelEffectsShareGroup(a, b, LevelEffectGroupMode::SameSprite),
          "same sprite matches normalized sprite filters");
    Check(LevelEffectsShareGroup(a, b, LevelEffectGroupMode::SameGroup),
          "same group matches normalized sprite filters");
    Check(!LevelEffectsShareGroup(a, c, LevelEffectGroupMode::SameSprite),
          "distinct sprite filters stay separate in SameSprite");
    Check(!LevelEffectsShareGroup(a, c, LevelEffectGroupMode::SameGroup),
          "distinct sprite filters stay separate in SameGroup");
    Check(!LevelEffectsShareGroup(a, c, LevelEffectGroupMode::SamePreset) &&
              LevelEffectsShareGroup(a, c, LevelEffectGroupMode::SameShape),
          "group modes: preset / shape");

    LevelEffect emptyA = MakeDefaultSpriteEmitter(PresetId::SteamJet);
    LevelEffect emptyB = MakeDefaultSpriteEmitter(PresetId::SteamJet);
    emptyA.spriteFilter.clear();
    emptyB.spriteFilter.clear();
    Check(!LevelEffectsShareGroup(emptyA, emptyB, LevelEffectGroupMode::SameGroup),
          "empty group does not match peers");
    Check(!LevelEffectsShareGroup(emptyA, emptyB, LevelEffectGroupMode::SameSprite),
          "empty sprite_filter does not match peers");
    Check(LevelEffectsShareGroup(emptyA, emptyA, LevelEffectGroupMode::SameGroup),
          "ungrouped emitter still matches itself");

    LevelEffect g1 = emptyA;
    LevelEffect g2 = emptyB;
    g1.group = "misc_particle:PORTAL";
    g2.group = "misc_particle:portal";
    LevelEffect g3 = emptyB;
    g3.group = "misc_particle:ALTAR";
    Check(LevelEffectsShareGroup(g1, g2, LevelEffectGroupMode::SameGroup),
          "explicit group tags match case-insensitively");
    Check(!LevelEffectsShareGroup(g1, g3, LevelEffectGroupMode::SameGroup),
          "different explicit group tags stay separate");

    std::vector<LevelEffect> parsedGroup;
    const std::string groupYaml = "start:\n  effects:\n" + RenderLevelEffectEntry(g1, {}, 2u);
    Check(ParseLevelEffectsYaml(groupYaml, "start", parsedGroup) && parsedGroup.size() == 1u,
          "group tag parses cleanly through YAML");
    Check(parsedGroup[0].group == "misc_particle:PORTAL", "group tag preserves value through YAML");

    LevelEffect gBefore = g1;
    g1.group = "misc_particle:JUMPPAD";
    Check(ComputeLevelEffectDelta(gBefore, g1).empty(),
          "editing group tag stays per-instance and does not propagate to peers");
}

void TestGroupEditDeltaAndClipboard()
{
    LevelEffect a = MakeDefaultSpriteEmitter(PresetId::SteamJet);
    a.name = "vent_a";
    a.origin[0] = 100.0f;
    a.direction[0] = 1.0f; a.direction[2] = 0.0f;
    a.spriteFilter = "progs/s_steam.spr";

    LevelEffect peer = MakeDefaultSpriteEmitter(PresetId::SteamJet);
    peer.name = "vent_b";
    peer.origin[0] = -300.0f;
    peer.spriteFilter = "PROGS\\S_Steam.spr";
    peer.smoke.alpha = 0.33f;

    LevelEffect before = a;
    a.gpu.enabled = true;
    a.gpu.spawnRate = 64.0f;
    a.heatHaze = true;
    a.origin[1] = 55.0f;
    ApplyLevelEffectDelta(peer, ComputeLevelEffectDelta(before, a));
    Check(peer.gpu.enabled && std::fabs(peer.gpu.spawnRate - 64.0f) < 1e-4f,
          "group delta carries edited gpu settings");
    Check(peer.heatHaze && std::fabs(peer.smoke.alpha - 0.33f) < 1e-4f,
          "group delta carries heat_haze and keeps peer settings");
    Check(std::fabs(peer.origin[0] + 300.0f) < 1e-4f && std::fabs(peer.origin[1]) < 1e-4f,
          "group delta keeps peer origin");
    Check(peer.name == "vent_b" && peer.spriteFilter == "PROGS\\S_Steam.spr",
          "group delta keeps peer name and sprite filter");

    before = a;
    a.heatHaze = false;
    a.enabled = false;
    ApplyLevelEffectDelta(peer, ComputeLevelEffectDelta(before, a));
    Check(!peer.heatHaze && !peer.enabled, "omitted-default keys (heat_haze, enabled) propagate when cleared");

    before = a;
    ApplyPresetToLevelEffect(a, PresetId::FireEmbers);
    a.gpu.spawnRate = 7.0f;
    ApplyLevelEffectDelta(peer, ComputeLevelEffectDelta(before, a));
    Check(peer.preset == PresetId::FireEmbers && std::fabs(peer.gpu.spawnRate - 7.0f) < 1e-4f,
          "preset delta applies before its refinements");
    Check(peer.smoke.color[0] == a.smoke.color[0], "preset delta copies preset smoke color");

    before = a;
    a.origin[2] += 40.0f;
    a.direction[1] = 1.0f;
    Check(ComputeLevelEffectDelta(before, a).empty(), "moving or rotating an effect is not a group edit");

    LevelEffect dst = MakeDefaultSpriteEmitter(PresetId::SparksShower);
    dst.name = "spark_1";
    dst.group = "misc_spark";
    dst.spriteFilter = "progs/s_spark.spr";
    dst.origin[0] = 9.0f;
    dst.enabled = true;
    CopyLevelEffectSettings(dst, a);
    Check(dst.name == "spark_1" && dst.group == "misc_spark", "paste settings keeps name and group");
    Check(std::fabs(dst.origin[0] - 9.0f) < 1e-4f && dst.spriteFilter == "progs/s_spark.spr",
          "paste settings keeps origin and sprite filter");
    Check(dst.enabled && dst.preset == a.preset && dst.gpu == a.gpu && dst.smoke == a.smoke,
          "paste settings copies preset and layers while keeping enabled state");
}

void TestGlowOrbYamlAndGroupDelta()
{
    LevelEffect orb = MakeDefaultSpriteEmitter(PresetId::MagicOrbs);
    const GpuLayer orbGpu = ToGpuLayer(orb.gpu);
    Check(orb.gpu.renderMode == QR_GPU_PARTICLE_RENDER_GLOW_ORB && std::fabs(orb.gpu.coreWhiteness) < 1e-4f,
          "MagicOrbs preset uses Glow Orb and coreWhiteness=0");
    Check(std::fabs(orbGpu.burst.coreColorPreserve - 1.0f) < 1e-4f &&
              std::fabs(FromGpuLayer(orbGpu).coreWhiteness) < 1e-4f,
          "coreColorPreserve converts cleanly between GpuLayer and GpuEmitterSpec");

    std::vector<LevelEffect> parsedOrbs;
    const std::string orbYaml = "start:\n  effects:\n" + RenderLevelEffectEntry(orb, {}, 2u);
    Check(ParseLevelEffectsYaml(orbYaml, "start", parsedOrbs) && parsedOrbs.size() == 1u,
          "MagicOrbs YAML parses cleanly");
    Check(parsedOrbs[0].preset == PresetId::MagicOrbs &&
              parsedOrbs[0].gpu.renderMode == QR_GPU_PARTICLE_RENDER_GLOW_ORB &&
              std::fabs(parsedOrbs[0].gpu.coreWhiteness) < 1e-4f,
          "YAML round-trip preserves MagicOrbs preset, glow_orb mode, and gpu_core_whiteness");

    LevelEffect orbPeer = orb;
    LevelEffect orbBefore = orb;
    orb.gpu.coreWhiteness = 1.0f;
    ApplyLevelEffectDelta(orbPeer, ComputeLevelEffectDelta(orbBefore, orb));
    Check(std::fabs(orbPeer.gpu.coreWhiteness - 1.0f) < 1e-4f,
          "omitted-default gpu_core_whiteness=1 propagates in group edit");
}

void TestMultiLayerYamlRoundTrip()
{
    LevelEffect layered = MakeLayeredOrbEmitter();
    const std::string layeredYaml = "start:\n  effects:\n" + RenderLevelEffectEntry(layered, {}, 2u);
    std::vector<LevelEffect> parsedLayered;
    Check(ParseLevelEffectsYaml(layeredYaml, "start", parsedLayered) && parsedLayered.size() == 1u,
          "multi-layer GPU emitter parses through YAML");
    Check(parsedLayered[0].GpuLayerCount() == 2u &&
              parsedLayered[0].extraGpuLayers[0].renderMode == QR_GPU_PARTICLE_RENDER_SPARK,
          "multi-layer YAML preserves layer count and extra layer mode");
    Check(std::fabs(parsedLayered[0].extraGpuLayers[0].spawnRate - 25.0f) < 1e-4f,
          "multi-layer YAML preserves extra layer spawn rate");

    std::vector<QrParticleEmitterInfo> gpuEm;
    std::vector<QrVectorFieldVolume> gpuFields;
    StepCollectLevelEffectGpu(parsedLayered, true, gpuEm, gpuFields);
    Check(gpuEm.size() == 2u && gpuEm[0].uniqueID != gpuEm[1].uniqueID,
          "multi-layer emitter outputs 2 GPU emitters with distinct IDs");
    Check(gpuFields.size() == 1u, "multi-layer emitter shares 1 vector field");

    LevelEffect mutedLayer0 = layered;
    mutedLayer0.gpu.enabled = false;
    const std::string mutedYaml = "start:\n  effects:\n" + RenderLevelEffectEntry(mutedLayer0, {}, 2u);
    std::vector<LevelEffect> parsedMuted;
    Check(ParseLevelEffectsYaml(mutedYaml, "start", parsedMuted) && parsedMuted.size() == 1u,
          "muted Layer 0 parses cleanly through YAML");
    Check(!parsedMuted[0].gpu.enabled && parsedMuted[0].gpu.curl,
          "muted Layer 0 preserves shared curl field in YAML");
    Check(parsedMuted[0].GpuLayerCount() == 2u && parsedMuted[0].extraGpuLayers[0].enabled,
          "muted Layer 0 keeps Layer 1 enabled in YAML");
    StepCollectLevelEffectGpu(parsedMuted, true, gpuEm, gpuFields);
    Check(gpuEm.size() == 1u && gpuFields.size() == 1u,
          "muted Layer 0 still emits Layer 1 and shared vector field");

    LevelEffect layerResetPeer = layered;
    LevelEffect layerResetBefore = layered;
    layered.extraGpuLayers[0].coreWhiteness = 1.0f;
    ApplyLevelEffectDelta(layerResetPeer, ComputeLevelEffectDelta(layerResetBefore, layered));
    Check(std::fabs(layerResetPeer.extraGpuLayers[0].coreWhiteness - 1.0f) < 1e-4f,
          "omitted-default gpu2_core_whiteness=1 propagates in group edit");

    LevelEffect sharedVfFx = layered;
    sharedVfFx.gpu.curl = true;
    sharedVfFx.gpu.flags &= ~QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT;
    sharedVfFx.extraGpuLayers[0].flags &= ~QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT;
    StepCollectLevelEffectGpu({sharedVfFx}, true, gpuEm, gpuFields);
    Check(gpuEm.size() == 2u && gpuFields.size() == 1u, "shared curl builds 2 emitters and 1 vector field");
    const bool bothVfSet = ((gpuEm[0].burst.flags & QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT) != 0u) &&
                           ((gpuEm[1].burst.flags & QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT) != 0u);
    Check(bothVfSet, "shared curl propagates vector_fields flag to every GPU layer");

    sharedVfFx.gpu.curl = false;
    StepCollectLevelEffectGpu({sharedVfFx}, true, gpuEm, gpuFields);
    Check(gpuEm.size() == 2u && gpuFields.empty(), "disabling shared curl removes vector field volume");
    const bool bothVfCleared =
        ((gpuEm[0].burst.flags & QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT) == 0u) &&
        ((gpuEm[1].burst.flags & QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT) == 0u);
    Check(bothVfCleared, "disabling shared curl clears vector_fields flag on every GPU layer");
}

void TestSourceActivationSync()
{
    const LevelEffect layered = MakeLayeredOrbEmitter();
    std::vector<CustomEmitter> ceList;
    std::vector<SuppressionZone> zones;
    BuildRuntimeTablesFromLevelEffects({layered}, ceList, zones);

    Runtime rtSync;
    rtSync.SetCustomEmitters(ceList);
    rtSync.SetTables({}, {}, zones);
    rtSync.Step(1.0, 0.05f, false, kCam, nullptr, 0);
    std::vector<QrParticleEmitterInfo> gpuEm;
    std::vector<QrVectorFieldVolume> gpuFields;
    rtSync.CollectGpu(gpuEm, gpuFields);
    Check(gpuEm.empty() && gpuFields.empty(),
          "syncToSource emitter stays dormant until source particle/sprite is active");

    const float hitOrigin[3] = {0.1f, 0.0f, 0.0f};
    Check(rtSync.ObserveClassicParticle(1.1, hitOrigin),
          "ObserveClassicParticle suppresses classic particle inside suppressRadius");
    rtSync.Step(1.1, 0.05f, false, kCam, nullptr, 0);
    rtSync.CollectGpu(gpuEm, gpuFields);
    Check(gpuEm.size() == 2u && gpuFields.size() == 1u,
          "ObserveClassicParticle wakes syncToSource emitter");

    rtSync.Step(2.5, 0.05f, false, kCam, nullptr, 0);
    rtSync.CollectGpu(gpuEm, gpuFields);
    Check(gpuEm.empty(),
          "syncToSource emitter goes dormant again after sourceHoldSeconds");
}

void TestWaterBubblePresetAndYaml()
{
    LevelEffect bub = MakeDefaultSpriteEmitter(PresetId::WaterBubbles);
    Check(bub.gpu.renderMode == QR_GPU_PARTICLE_RENDER_BUBBLE,
          "WaterBubbles level effect preset must default to QR_GPU_PARTICLE_RENDER_BUBBLE");
    Check((bub.gpu.flags & QR_GPU_PARTICLE_FLAG_POP_ON_LIQUID_EXIT_BIT) != 0u &&
              (bub.gpu.flags & QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT) != 0u,
          "WaterBubbles level effect preset must enable media interaction and surface pop");
    const GpuLayer roundTripLayer = qray::fx::ToGpuLayer(bub.gpu);
    Check(roundTripLayer.burst.renderMode == QR_GPU_PARTICLE_RENDER_BUBBLE &&
              roundTripLayer.burst.mediumResponse.buoyancy > 0.5f,
          "ToGpuLayer must preserve bubble render mode and assign underwater buoyancy");

    const std::string yaml = "start:\n  effects:\n" + RenderLevelEffectEntry(bub, {}, 2u);
    std::vector<LevelEffect> parsed;
    Check(ParseLevelEffectsYaml(yaml, "start", parsed) && parsed.size() == 1u &&
              parsed[0].gpu.renderMode == QR_GPU_PARTICLE_RENDER_BUBBLE &&
              RenderModeFromName("bubble", 0u) == QR_GPU_PARTICLE_RENDER_BUBBLE,
          "WaterBubbles YAML round-trip preserves render_mode: bubble");
}

void TestSpriteEmitterHeatShimmerAxisAndAutoHeight()
{
    LevelEffect se = MakeDefaultSpriteEmitter(PresetId::SmokePlume);
    se.origin[0] = 40.0f;
    se.origin[1] = 80.0f;
    se.origin[2] = 120.0f;
    se.direction[0] = 1.0f;
    se.direction[1] = 0.0f;
    se.direction[2] = 1.0f;
    se.heatHaze = true;
    se.radius = 0.6f;
    se.height = 2.4f;
    se.strength = 0.7f;

    const float invSqrt2 = 0.70710678f;
    const QrDistortionPrimitive manual = MakeDistortionPrimitiveMeters(se, 1u);
    Check(manual.type == QR_DISTORTION_TYPE_HEAT_HAZE &&
              std::fabs(manual.position.data[0] - 1.0f) < 1e-4f &&
              std::fabs(manual.position.data[1] - 2.0f) < 1e-4f &&
              std::fabs(manual.position.data[2] - 3.0f) < 1e-4f,
          "Heat Shimmer cylinder base anchors at emitter origin in meters");
    Check(std::fabs(manual.axis.data[0] - invSqrt2) < 1e-4f &&
              std::fabs(manual.axis.data[1]) < 1e-4f &&
              std::fabs(manual.axis.data[2] - invSqrt2) < 1e-4f,
          "Heat Shimmer cylinder axis aligns with 45-degree emitter direction");
    Check(std::fabs(manual.height - 2.4f) < 1e-4f,
          "Heat Shimmer uses explicit manual height when > 0");

    se.height = 0.0f;
    const float autoSmokeH = EstimateLevelEffectAxisLengthMeters(se);
    const QrDistortionPrimitive autoPrim = MakeDistortionPrimitiveMeters(se, 2u);
    Check(std::fabs(autoPrim.height - autoSmokeH) < 1e-4f && autoSmokeH > 0.25f,
          "Heat Shimmer auto height matches estimated smoke reach when height == 0");

    LevelEffect faster = se;
    faster.smoke.speedMin *= 2.0f;
    faster.smoke.speedMax *= 2.0f;
    faster.smoke.lifetimeMin *= 1.5f;
    faster.smoke.lifetimeMax *= 1.5f;
    Check(EstimateLevelEffectAxisLengthMeters(faster) > autoSmokeH,
          "Heat Shimmer auto height grows when smoke speed and lifetime increase");

    LevelEffect gpuOnly = MakeDefaultSpriteEmitter(PresetId::SparksShower);
    gpuOnly.direction[0] = 1.0f;
    gpuOnly.direction[1] = 0.0f;
    gpuOnly.direction[2] = 0.0f;
    gpuOnly.height = 0.0f;
    const float gpuAutoH = EstimateLevelEffectAxisLengthMeters(gpuOnly);
    Check(gpuAutoH > 0.25f && gpuAutoH <= 12.0f,
          "Heat Shimmer auto height falls back to enabled GPU layer reach");

    LevelEffect emptyDir = gpuOnly;
    emptyDir.smoke.enabled = false;
    emptyDir.gpu.enabled = false;
    emptyDir.extraGpuLayers.clear();
    Check(std::fabs(EstimateLevelEffectAxisLengthMeters(emptyDir) - 2.0f) < 1e-4f,
          "Heat Shimmer auto height falls back to 2.0 m when no active particle layer exists");

    std::vector<LevelEffect> parsed;
    const std::string yaml = "start:\n  effects:\n" + RenderLevelEffectEntry(se, {}, 2u);
    Check(ParseLevelEffectsYaml(yaml, "start", parsed) && parsed.size() == 1u &&
              std::fabs(parsed[0].height) < 1e-4f,
          "YAML round-trip preserves height: 0 (auto) for SpriteEmitter Heat Shimmer");

    LevelEffect peer = se;
    peer.height = 3.5f;
    LevelEffect before = se;
    before.height = 1.25f;
    ApplyLevelEffectDelta(peer, ComputeLevelEffectDelta(before, se));
    Check(std::fabs(peer.height) < 1e-4f,
          "group edit delta propagates height: 0 (auto) to peers");
}

} // namespace

int main()
{
    TestGroupMatchingAndTags();
    TestGroupEditDeltaAndClipboard();
    TestGlowOrbYamlAndGroupDelta();
    TestMultiLayerYamlRoundTrip();
    TestSourceActivationSync();
    TestWaterBubblePresetAndYaml();
    TestSpriteEmitterHeatShimmerAxisAndAutoHeight();
    TestRulesAndOverrides();
    TestPuffStreamNozzle();
    TestIdReuse();
    TestHoldNozzles();
    TestQuakeSpawnSemantics();
    TestStationaryAndBurst();
    TestDirectionFallback();
    TestSmokeSimulation();
    TestGpuRouting();
    TestSuppressionZonesAndBirthTracking();
    TestLevelEffectsYamlAndRuntimeTables();

    if (g_failures != 0)
    {
        std::printf("%d of %d checks failed\n", g_failures, g_checks);
        return 1;
    }
    std::printf("%d checks passed\n", g_checks);
    return 0;
}
