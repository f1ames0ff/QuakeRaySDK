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

    const float far[3] = {0, 0, 0};
    const float near[3] = {10.2f, 0.1f, 0.0f};
    bool keep = false;
    Check(rt.ShouldHide("progs/s_steam.spr", far, &keep) && keep, "rule hides sprite (case/backslash normalized) and keeps its light");
    Check(!rt.ShouldHide("progs/s_steam.spr", near, &keep), "per-map override near its anchor wins over the global rule");
    Check(!rt.ShouldHide("progs/other.spr", far), "unknown asset is untouched");

    SpriteRule off = rule;
    off.enabled = false;
    rt.SetRules({off}, {});
    Check(!rt.ShouldHide("progs/s_steam.spr", far), "disabled rule does not hide");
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

} // namespace

int main()
{
    TestRulesAndOverrides();
    TestPuffStreamNozzle();
    TestIdReuse();
    TestHoldNozzles();
    TestQuakeSpawnSemantics();
    TestStationaryAndBurst();
    TestDirectionFallback();
    TestSmokeSimulation();
    TestGpuRouting();

    if (g_failures != 0)
    {
        std::printf("%d of %d checks failed\n", g_failures, g_checks);
        return 1;
    }
    std::printf("%d checks passed\n", g_checks);
    return 0;
}
