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

#include <qray/entity_effects.h>

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace
{

int g_burstStubCalls = 0;

} // namespace

extern "C" QrResult QRCONV qrSpawnParticleBurst(QrInstance, const QrParticleBurstInfo *)
{
    ++g_burstStubCalls;
    return QR_SUCCESS;
}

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

bool Near(float a, float b, float eps = 1e-3f)
{
    return std::fabs(a - b) <= eps;
}

const char *kSampleYaml = R"(
version: 1

entity_fx:
  - name: enforcer_blaster
    enabled: true
    match_type: model
    match: laser.mdl
    preview_model: progs/laser.mdl
    hide_original: true
    keep_original_light: true
    scale: 1.25
    custom_unknown_binding_key: keep_me
    slots:
      - name: plasma_sparks
        type: gpu_particles
        trigger: continuous
        offset: -0.15 0 0
        offset_space: local
        direction: -1 0 0
        direction_mode: reverse_velocity
        gpu_spawn_rate: 60
        gpu_render_mode: spark
        gpu_color_start: 1 0.85 0.25 1
        gpu_color_end: 1 0.3 0.05 0
        gpu_emission: 28
        gpu_curl: true
        burst_count: 12
      - name: bolt_smoke
        type: volumetric_smoke
        trigger: trail_distance
        smoke_emit_per_meter: 10
        smoke_color: 0.2 0.16 0.12
        smoke_spawn_rate: 15
      - name: bolt_heat
        type: distortion
        trigger: continuous
        distortion_type: heat_haze
        radius: 0.22
        radius_end: 0.22
        height: 0.45
        strength: 0.55
      - name: bolt_light
        type: light_flash
        trigger: continuous
        light_color: 1 0.78 0.22
        light_intensity: 4.5
        light_radius: 0.14
        light_flicker_amp: 0.12
        light_flicker_freq: 18

  - name: imp_fireball
    match_type: classname
    match: projectile_fireball
    slots:
      - name: fire_core
        type: gpu_particles
        preset: fire_embers
        gpu_spawn_rate: 85

event_bindings:
  - name: imp_fireball_impact
    match_type: particle_decl
    match: imp_fireball_impact.prt
    event: impact
    hide_original: true
    slots:
      - name: impact_sparks
        type: gpu_particles
        trigger: on_impact
        direction_mode: surface_normal
        burst_count: 64
      - name: impact_wave
        type: distortion
        trigger: on_impact
        duration: 0.4
        distortion_type: shockwave
        radius: 0.15
        radius_end: 2.4
        height: 0.35
        strength: 0.9
        rim_highlight: 0.35
      - name: impact_flash
        type: light_flash
        trigger: on_impact
        duration: 0.3
        light_color: 1 0.52 0.14
        light_intensity: 12
        light_radius: 0.35
        light_decay_power: 2.2
)";

void TestYamlRoundTrip()
{
    EntityEffectsDocument doc;
    std::string err;
    Check(ParseEntityEffectsYaml(kSampleYaml, doc, &err), "parse sample qray.effects.yaml");
    Check(doc.bindings.size() == 3u, "sample has 3 bindings");
    if (doc.bindings.size() < 3u)
    {
        return;
    }

    const EffectBinding &blaster = doc.bindings[0];
    Check(blaster.name == "enforcer_blaster", "binding name parsed");
    Check(blaster.section == EffectBindingSection::EntityFx, "binding section entity_fx");
    Check(blaster.matchType == EffectMatchType::Model, "binding match type model");
    Check(blaster.match == "laser.mdl", "binding match string");
    Check(blaster.hideOriginal, "hide_original parsed");
    Check(blaster.keepOriginalLight, "keep_original_light parsed");
    Check(Near(blaster.scale, 1.25f), "binding scale parsed");
    Check(!blaster.extraLines.empty() &&
              blaster.extraLines[0] == "custom_unknown_binding_key: keep_me",
          "unknown binding key preserved");
    Check(blaster.slots.size() == 4u, "blaster has 4 slots");
    if (blaster.slots.size() == 4u)
    {
        Check(blaster.slots[0].type == EffectSlotType::GpuParticles, "slot 0 gpu_particles");
        Check(blaster.slots[0].gpu.emitter.curl, "slot 0 curl enabled");
        Check(Near(blaster.slots[0].gpu.emitter.spawnRate, 60.0f), "slot 0 spawn rate");
        Check(blaster.slots[1].type == EffectSlotType::VolumetricSmoke, "slot 1 smoke");
        Check(blaster.slots[1].trigger == EffectSlotTrigger::TrailDistance, "slot 1 trail trigger");
        Check(Near(blaster.slots[1].smoke.emitPerMeter, 10.0f), "slot 1 emit per meter");
        Check(blaster.slots[2].type == EffectSlotType::Distortion, "slot 2 distortion");
        Check(blaster.slots[3].type == EffectSlotType::LightFlash, "slot 3 light_flash");
    }

    const EffectBinding &eventB = doc.bindings[2];
    Check(eventB.section == EffectBindingSection::EventBinding, "event binding section");
    Check(eventB.matchType == EffectMatchType::ParticleDecl, "event binding particle_decl");
    Check(eventB.eventFilter == "impact", "event binding filter");
    Check(eventB.slots.size() == 3u, "event binding has 3 slots");
    if (eventB.slots.size() == 3u)
    {
        Check(eventB.slots[1].distortion.type == EffectDistortionType::Shockwave, "shockwave parsed");
        Check(Near(eventB.slots[1].distortion.radiusEnd, 2.4f), "shockwave radius_end parsed");
    }

    const std::string text = FormatEntityEffectsYaml(doc);
    EntityEffectsDocument reparsed;
    Check(ParseEntityEffectsYaml(text, reparsed), "reparse formatted qray.effects.yaml");
    Check(reparsed == doc, "YAML round-trip exact equality");

    // Base + mod merge overrides matching binding and keeps the rest.
    EntityEffectsDocument modDoc;
    EffectBinding modBlaster = blaster;
    modBlaster.hideOriginal = false;
    modBlaster.scale = 2.0f;
    modDoc.bindings.push_back(modBlaster);
    const EntityEffectsDocument merged = MergeEntityEffectsDocuments(doc, modDoc);
    Check(merged.bindings.size() == 3u, "merge keeps binding count");
    Check(!merged.bindings[0].hideOriginal && Near(merged.bindings[0].scale, 2.0f),
          "merge overrides matching binding");
    Check(merged.bindings[1].name == "imp_fireball", "merge keeps unmatched binding");
}

void TestRecipesAndUserMerge()
{
    const EffectRecipeDocument builtIn{ 1, MakeBuiltInEffectRecipes() };
    Check(builtIn.recipes.size() == 6u, "six built-in recipes");
    Check(builtIn.recipes[0].name == "Fireball Trail", "recipe 0 name");
    Check(builtIn.recipes[3].name == "Explosion Impact", "recipe 3 name");
    Check(builtIn.recipes[3].slots.size() == 4u, "explosion recipe has 4 slots");

    // User overrides one built-in recipe and adds a new custom recipe.
    EffectRecipeDocument userDoc;
    EffectRecipe edited = builtIn.recipes[1];
    edited.description = "Edited by user";
    userDoc.recipes.push_back(edited);

    EffectRecipe custom;
    custom.name = "My Acid Spit";
    custom.description = "Custom green trail";
    custom.category = "Boss";
    EffectSlot acidSlot = MakeDefaultEffectSlot(EffectSlotType::GpuParticles);
    acidSlot.name = "acid_drops";
    acidSlot.gpu.emitter.colorStart[0] = 0.25f;
    acidSlot.gpu.emitter.colorStart[1] = 1.0f;
    acidSlot.gpu.emitter.colorStart[2] = 0.15f;
    custom.slots.push_back(acidSlot);
    userDoc.recipes.push_back(custom);

    const std::string recipeYaml = FormatEffectRecipeDocumentYaml(userDoc);
    EffectRecipeDocument parsedUser;
    Check(ParseEffectRecipeDocumentYaml(recipeYaml, parsedUser), "parse user recipes yaml");
    Check(parsedUser.recipes.size() == 2u, "parsed 2 user recipes");
    if (parsedUser.recipes.size() == 2u)
    {
        Check(parsedUser.recipes[0].description == "Edited by user", "edited recipe field round-trip");
        Check(parsedUser.recipes[1].name == "My Acid Spit", "custom recipe name round-trip");
    }

    const EffectRecipeDocument merged = MergeRecipeDocuments(builtIn, parsedUser);
    Check(merged.recipes.size() == 7u, "merged recipes count is 6 + 1 custom");
    Check(merged.recipes[1].description == "Edited by user", "user edit overrides built-in recipe");
    Check(merged.recipes[6].name == "My Acid Spit", "custom recipe appended");
}

void TestMatchingAndHide()
{
    EntityEffectsDocument doc;
    ParseEntityEffectsYaml(kSampleYaml, doc);
    EntityEffectsRuntime rt;
    rt.SetDocument(doc);

    bool keep = false;
    // Model match by basename: "progs/laser.mdl" matches "laser.mdl".
    Check(rt.ShouldHideOriginal("weapon_blaster", "progs/laser.mdl", nullptr, nullptr, &keep),
          "ShouldHideOriginal matches model basename");
    Check(keep, "keep_original_light reported true");
    // Model match by full path normalized backslash.
    Check(rt.ShouldHideOriginal("anything", "PROGS\\Laser.MDL", nullptr), "ShouldHideOriginal case/backslash");
    // Unmatched entity.
    Check(!rt.ShouldHideOriginal("monster_zombie", "progs/zombie.mdl", nullptr), "unmatched not hidden");

    // Event filter: binding with event_filter only matches when eventTag matches.
    EntityEffectsDocument filterDoc;
    EffectBinding filtered;
    filtered.name = "filtered_fx";
    filtered.section = EffectBindingSection::EntityFx;
    filtered.matchType = EffectMatchType::Classname;
    filtered.match = "filtered_entity";
    filtered.eventFilter = "fly";
    filtered.hideOriginal = true;
    filterDoc.bindings.push_back(filtered);
    EntityEffectsRuntime filterRt;
    filterRt.SetDocument(filterDoc);
    Check(filterRt.ShouldHideOriginal("filtered_entity", nullptr, nullptr, "fly"),
          "event_filter allows matching eventTag");
    Check(!filterRt.ShouldHideOriginal("filtered_entity", nullptr, nullptr, "impact"),
          "event_filter blocks non-matching eventTag");
    Check(filterRt.ShouldHideOriginal("filtered_entity", nullptr, nullptr, nullptr),
          "event_filter allows generic hide query without eventTag");

    // Event binding hide via particle decl.
    Check(rt.ShouldHideEvent("impact", "particles/Imp_Fireball_Impact.prt"),
          "ShouldHideEvent matches particle decl");
    Check(rt.HasBindingFor(EffectBindingSection::EntityFx, "projectile_fireball", nullptr, nullptr),
          "HasBindingFor classname");
    Check(rt.HasBindingFor(EffectBindingSection::EventBinding, nullptr, nullptr,
                           "imp_fireball_impact.prt"),
          "HasBindingFor event particle decl");
}

void TestSimulationTransformsAndTrail()
{
    EntityEffectsDocument doc;
    ParseEntityEffectsYaml(kSampleYaml, doc);
    EntityEffectsRuntime rt;
    rt.SetDocument(doc);
    rt.SeedRandom(123u);

    const float cam[3] = { 0, 0, 0 };
    // First step: spawn entity at (10, 0, 0) moving +X at 5 m/s.
    EntityObservation obs = {};
    obs.instanceId = 1;
    obs.classname = "weapon_blaster";
    obs.model = "progs/laser.mdl";
    obs.origin[0] = 10.0f;
    obs.origin[1] = 0.0f;
    obs.origin[2] = 0.0f;
    obs.velocity[0] = 5.0f;
    obs.forward[0] = 1.0f;
    obs.forward[1] = 0.0f;
    obs.forward[2] = 0.0f;
    obs.cluster = 7;

    rt.Step(0.0, 0.016f, false, cam, &obs, 1);

    // Expect 1 GPU emitter, 1 curl field, 1 distortion, 1 light from the 4 slots.
    Check(rt.ActiveEmitters() >= 1u, "continuous gpu emitter active");
    Check(rt.ActiveDistortions() == 1u, "continuous distortion active");
    Check(rt.ActiveLights() == 1u, "continuous light active");

    std::vector<QrParticleEmitterInfo> emitters;
    std::vector<QrVectorFieldVolume> fields;
    rt.CollectGpuEmitters(emitters, fields);
    Check(emitters.size() == 1u && fields.size() == 1u, "emitter and curl field collected");
    if (!emitters.empty())
    {
        Check(emitters[0].uniqueID >= 0x6000000000000000ull, "emitter uniqueID in reserved range");
        // offset = (-0.15, 0, 0) * bindingScale 1.25 = -0.1875 along forward +X -> 9.8125
        Check(Near(emitters[0].burst.origin.data[0], 10.0f - 0.1875f),
              "local offset applied along entity forward");
        // direction_mode = reverse_velocity -> -(+X) = (-1, 0, 0)
        Check(Near(emitters[0].burst.direction.data[0], -1.0f), "reverse_velocity direction applied");
    }

    std::vector<QrDistortionPrimitive> dists;
    rt.CollectDistortions(dists);
    Check(dists.size() == 1u && dists[0].type == QR_DISTORTION_TYPE_HEAT_HAZE,
          "heat haze distortion collected");
    if (!dists.empty())
    {
        Check(Near(dists[0].radius, 0.22f * 1.25f), "distortion radius scaled by binding scale");
    }

    std::vector<EntityEffectLightOutput> lights;
    rt.CollectLights(lights);
    Check(lights.size() == 1u, "light output collected");
    if (!lights.empty())
    {
        Check(lights[0].uniqueID >= 0x6000000000000000ull, "light uniqueID in reserved range");
        Check(Near(lights[0].radius, 0.14f * 1.25f), "light radius scaled");
    }

    // Move entity for 10 frames (5 m/s * 0.05s = 0.25 m total -> at least 2 trail puffs).
    for (int f = 1; f <= 10; ++f)
    {
        obs.origin[0] = 10.0f + float(f) * 0.05f;
        rt.Step(double(f) * 0.005, 0.005f, false, cam, &obs, 1);
    }
    Check(rt.LivePuffs() >= 2u, "trail_distance emitted volumetric smoke puffs");

    // Trigger impact event on imp_fireball_impact.prt.
    EventTrigger trig = {};
    trig.eventName = "impact";
    trig.particleDecl = "imp_fireball_impact.prt";
    trig.origin[0] = 2.0f;
    trig.origin[1] = 0.0f;
    trig.origin[2] = 0.0f;
    trig.normal[2] = 1.0f;
    rt.TriggerEvent(0.1, trig);
    rt.Step(0.12, 0.016f, false, cam, &obs, 1);

    std::vector<QrParticleBurstInfo> bursts;
    rt.TakeBursts(bursts);
    Check(bursts.size() == 1u && bursts[0].count == 64u, "event impact gpu burst emitted");

    // Step to observe shockwave expansion and light decay.
    rt.Step(0.20, 0.08f, false, cam, &obs, 1);
    dists.clear();
    lights.clear();
    rt.CollectDistortions(dists);
    rt.CollectLights(lights);
    Check(dists.size() == 2u, "continuous + shockwave distortions emitted");
    Check(lights.size() == 2u, "continuous + flash lights emitted");
    float shockRadius = 0.0f;
    for (const QrDistortionPrimitive &d : dists)
    {
        if (d.type == QR_DISTORTION_TYPE_SHOCKWAVE)
        {
            shockRadius = d.radius;
            Check(d.fade < 1.0f, "shockwave fading over duration");
        }
    }
    Check(shockRadius > 0.15f, "shockwave radius expanded beyond start radius");

    // Advance well past duration after the blaster entity disappears.
    for (int k = 0; k < 8; ++k)
    {
        rt.Step(0.4 + double(k) * 0.1, 0.1f, false, cam, nullptr, 0);
    }
    dists.clear();
    lights.clear();
    rt.CollectDistortions(dists);
    rt.CollectLights(lights);
    Check(dists.empty(), "timed shockwave and dead entity distortions expired");
    Check(lights.empty(), "timed flash and dead entity lights expired");
}

void TestCompositeAppendAndDelay()
{
    EntityEffectsDocument doc;
    EffectBinding b;
    b.name = "delayed_evt";
    b.section = EffectBindingSection::EventBinding;
    b.matchType = EffectMatchType::Event;
    b.match = "te_spark";
    EffectSlot delayed = MakeDefaultEffectSlot(EffectSlotType::LightFlash);
    delayed.trigger = EffectSlotTrigger::OnImpact;
    delayed.delay = 0.1f;
    delayed.duration = 0.2f;
    delayed.light.intensity = 5.0f;
    b.slots.push_back(delayed);
    doc.bindings.push_back(b);

    EntityEffectsRuntime rt;
    rt.SetDocument(doc);
    const float cam[3] = { 0, 0, 0 };

    EventTrigger trig = {};
    trig.eventName = "te_spark";
    trig.origin[0] = 1.0f;
    rt.TriggerEvent(0.0, trig);
    rt.Step(0.02, 0.02f, false, cam);
    std::vector<EntityEffectLightOutput> lights = { EntityEffectLightOutput{ 999u } };
    rt.CollectLights(lights);
    Check(lights.size() == 1u, "delayed effect does not fire before delay");

    rt.Step(0.10, 0.04f, false, cam);
    lights = { EntityEffectLightOutput{ 999u } };
    rt.CollectLights(lights);
    Check(lights.size() == 1u, "delayed effect still waiting at partial delay");

    rt.Step(0.16, 0.06f, false, cam);
    lights = { EntityEffectLightOutput{ 999u } };
    rt.CollectLights(lights);
    Check(lights.size() == 2u && lights[0].uniqueID == 999u,
          "CollectLights appends without overwriting existing entry");
}

void TestHotReload()
{
    namespace fs = std::filesystem;
    const fs::path tmpDir = fs::temp_directory_path() / "qray_entity_fx_test";
    std::error_code ec;
    fs::create_directories(tmpDir, ec);
    const fs::path yamlPath = tmpDir / "qray.effects.yaml";
    const fs::path basePath = tmpDir / "base_effects.yaml";

    auto writeFile = [](const fs::path &p, const std::string &content) {
        std::ofstream f(p, std::ios::binary | std::ios::trunc);
        f << content;
    };

    writeFile(basePath,
              "version: 1\nentity_fx:\n"
              "  - name: base_fx\n"
              "    match_type: classname\n"
              "    match: base_monster\n"
              "    hide_original: true\n"
              "    slots:\n"
              "      - name: glow\n"
              "        type: light_flash\n"
              "        light_intensity: 2\n");
    writeFile(yamlPath,
              "version: 1\nentity_fx:\n"
              "  - name: mod_fx\n"
              "    match_type: classname\n"
              "    match: projectile_fireball\n"
              "    hide_original: true\n"
              "    slots:\n"
              "      - name: glow\n"
              "        type: light_flash\n"
              "        light_intensity: 3\n");

    EntityEffectsRuntime rt;
    rt.SetWatchPaths({ basePath.string(), yamlPath.string() });
    Check(rt.ReloadNow(), "initial ReloadNow succeeds");
    Check(rt.ShouldHideOriginal("base_monster", nullptr, nullptr), "base file loaded");
    Check(rt.ShouldHideOriginal("projectile_fireball", nullptr, nullptr), "override file loaded");
    const uint64_t rev0 = rt.Revision();

    // Edit override file to change intensity and disable hide_original.
    writeFile(yamlPath,
              "version: 1\nentity_fx:\n"
              "  - name: mod_fx\n"
              "    match_type: classname\n"
              "    match: projectile_fireball\n"
              "    hide_original: false\n"
              "    slots:\n"
              "      - name: glow\n"
              "        type: light_flash\n"
              "        light_intensity: 9.5\n");
    std::this_thread::sleep_for(std::chrono::milliseconds(30));

    std::string summary;
    Check(rt.PollHotReload(1.0, 0.25f, &summary), "PollHotReload detects file edit");
    Check(rt.Revision() > rev0, "Revision incremented on hot reload");
    Check(!rt.ShouldHideOriginal("projectile_fireball", nullptr, nullptr),
          "updated hide_original=false took effect live");
    Check(rt.ShouldHideOriginal("base_monster", nullptr, nullptr),
          "base binding preserved after override reload");

    // Corrupt file: last valid table must stay active.
    const uint64_t revValid = rt.Revision();
    writeFile(yamlPath, "::: not valid yaml");
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    Check(!rt.PollHotReload(2.0, 0.25f, &summary), "corrupt file reload fails safely");
    Check(rt.Revision() == revValid, "corrupt file does not bump revision");
    Check(rt.ShouldHideOriginal("base_monster", nullptr, nullptr),
          "last valid table preserved on corrupt file");

    fs::remove(basePath, ec);
    fs::remove(yamlPath, ec);
    fs::remove(tmpDir, ec);
}

void TestEntityImpactTrigger()
{
    EntityEffectsDocument doc;
    EffectBinding b;
    b.name = "rocket_hit";
    b.section = EffectBindingSection::EntityFx;
    b.matchType = EffectMatchType::Classname;
    b.match = "rocket";
    EffectSlot continuous = MakeDefaultEffectSlot(EffectSlotType::GpuParticles);
    continuous.trigger = EffectSlotTrigger::Continuous;
    continuous.gpu.burstCount = 10;
    EffectSlot impact = MakeDefaultEffectSlot(EffectSlotType::GpuParticles);
    impact.trigger = EffectSlotTrigger::OnImpact;
    impact.gpu.burstCount = 32;
    b.slots.push_back(continuous);
    b.slots.push_back(impact);
    doc.bindings.push_back(b);

    EntityEffectsDocument filteredDoc;
    EffectBinding fb = b;
    fb.name = "rocket_hit_filtered";
    fb.eventFilter = "muzzle";
    filteredDoc.bindings.push_back(fb);

    const float cam[3] = { 0, 0, 0 };
    EntityEffectsRuntime rt;
    rt.SetDocument(doc);
    EventTrigger trig = {};
    trig.classname = "rocket";
    trig.eventName = "impact";
    trig.origin[0] = 3.0f;
    rt.TriggerEvent(0.0, trig);
    rt.Step(0.02, 0.02f, false, cam);
    std::vector<QrParticleBurstInfo> bursts;
    rt.TakeBursts(bursts);
    Check(bursts.size() == 1u && bursts[0].count == 32u,
          "entity binding OnImpact slot fires via TriggerEvent without filter");

    EntityEffectsRuntime filteredRt;
    filteredRt.SetDocument(filteredDoc);
    EventTrigger muzzle = trig;
    muzzle.eventName = "impact";
    filteredRt.TriggerEvent(0.0, muzzle);
    filteredRt.Step(0.02, 0.02f, false, cam);
    bursts.clear();
    filteredRt.TakeBursts(bursts);
    Check(bursts.empty(), "entity binding event_filter blocks non-matching TriggerEvent");
    muzzle.eventName = "muzzle";
    filteredRt.TriggerEvent(0.04, muzzle);
    filteredRt.Step(0.06, 0.02f, false, cam);
    bursts.clear();
    filteredRt.TakeBursts(bursts);
    Check(bursts.size() == 1u && bursts[0].count == 32u,
          "entity binding event_filter allows matching TriggerEvent");
}

struct VisualScaleSnapshot
{
    QrParticleEmitterInfo emitter = {};
    QrVectorFieldVolume field = {};
    QrDistortionPrimitive distortion = {};
    EntityEffectLightOutput light = {};
    Runtime::SmokeBatch smoke = {};
    bool hasEmitter = false;
    bool hasField = false;
    bool hasDistortion = false;
    bool hasLight = false;
    bool hasSmoke = false;
};

bool CaptureVisualScaleSnapshot(const EntityEffectsDocument &doc, float scale,
                                VisualScaleSnapshot &out)
{
    EntityEffectsRuntime rt;
    rt.SetDocument(doc);
    rt.SetVisualScale(scale);
    rt.SeedRandom(123u);
    const float cam[3] = { 0, 0, 0 };
    EntityObservation obs = {};
    obs.instanceId = 1;
    obs.classname = "rocket";
    obs.origin[0] = 10.0f;
    obs.forward[0] = 1.0f;
    obs.left[1] = 1.0f;
    obs.up[2] = 1.0f;
    obs.simulatedTravelMeters = 0.5f;
    rt.Step(0.0, 0.1f, false, cam, &obs, 1);
    rt.Step(0.1, 0.1f, false, cam, &obs, 1);

    std::vector<QrParticleEmitterInfo> emitters;
    std::vector<QrVectorFieldVolume> fields;
    rt.CollectGpuEmitters(emitters, fields);
    std::vector<QrDistortionPrimitive> dists;
    rt.CollectDistortions(dists);
    std::vector<EntityEffectLightOutput> lights;
    rt.CollectLights(lights);
    std::vector<Runtime::SmokeBatch> smoke;
    rt.BuildSmokeBatches(smoke);
    if (!emitters.empty())
    {
        out.emitter = emitters[0];
        out.hasEmitter = true;
    }
    if (!fields.empty())
    {
        out.field = fields[0];
        out.hasField = true;
    }
    if (!dists.empty())
    {
        out.distortion = dists[0];
        out.hasDistortion = true;
    }
    if (!lights.empty())
    {
        out.light = lights[0];
        out.hasLight = true;
    }
    if (!smoke.empty() && !smoke[0].vertices.empty())
    {
        out.smoke = smoke[0];
        out.hasSmoke = true;
    }
    return out.hasEmitter && out.hasField && out.hasDistortion && out.hasLight && out.hasSmoke;
}

EntityEffectsDocument MakeScaledProportionDoc()
{
    EntityEffectsDocument doc;
    EffectBinding b;
    b.name = "scaled_rocket";
    b.matchType = EffectMatchType::Classname;
    b.match = "rocket";
    b.scale = 1.0f;

    EffectSlot gpu = MakeDefaultEffectSlot(EffectSlotType::GpuParticles);
    gpu.name = "gpu";
    gpu.offset[0] = 0.5f;
    gpu.gpu.emitter.spawnRate = 40.0f;
    gpu.gpu.emitter.speedMin = 2.0f;
    gpu.gpu.emitter.speedMax = 4.0f;
    gpu.gpu.emitter.gravityScale = 1.5f;
    gpu.gpu.emitter.sizeStartMin = 0.1f;
    gpu.gpu.emitter.sizeStartMax = 0.1f;
    gpu.gpu.emitter.curl = true;
    gpu.gpu.emitter.curlRadius = 1.0f;
    gpu.gpu.emitter.curlIntensity = 3.0f;
    gpu.gpu.emitter.curlMaxSpeed = 4.0f;
    gpu.gpu.emitter.curlFrequency = 1.5f;
    gpu.gpu.emitter.curlScrollSpeed = 0.6f;

    EffectSlot smoke = MakeDefaultEffectSlot(EffectSlotType::VolumetricSmoke);
    smoke.name = "smoke";
    smoke.trigger = EffectSlotTrigger::TrailDistance;
    smoke.offset[0] = 0.4f;
    smoke.smoke.burstCount = 2.0f;
    smoke.smoke.emitPerMeter = 10.0f;
    smoke.smoke.emitter.speedMin = 1.0f;
    smoke.smoke.emitter.speedMax = 1.0f;
    smoke.smoke.emitter.buoyancy = 0.5f;
    smoke.smoke.emitter.drag = 2.0f;
    smoke.smoke.emitter.sizeStart = 0.2f;
    smoke.smoke.emitter.sizeEnd = 0.4f;
    smoke.smoke.emitter.noise[0] = 2.0f;
    smoke.smoke.emitter.noise[1] = 4.0f;
    smoke.smoke.emitter.noise[2] = 4.0f;
    smoke.smoke.emitter.noise[3] = 0.2f;

    EffectSlot heat = MakeDefaultEffectSlot(EffectSlotType::Distortion);
    heat.name = "heat";
    heat.offset[0] = 0.3f;
    heat.distortion.type = EffectDistortionType::HeatHaze;
    heat.distortion.radius = 0.3f;
    heat.distortion.radiusEnd = 0.3f;
    heat.distortion.height = 0.5f;
    heat.distortion.frequency = 2.0f;
    heat.distortion.speed = 1.5f;

    EffectSlot glow = MakeDefaultEffectSlot(EffectSlotType::LightFlash);
    glow.name = "glow";
    glow.offset[0] = 0.2f;
    glow.light.color[0] = 1.0f;
    glow.light.color[1] = 1.0f;
    glow.light.color[2] = 1.0f;
    glow.light.intensity = 4.0f;
    glow.light.radius = 0.2f;
    glow.light.lightShafts = true;
    glow.light.lightShaftsDistance = 2.0f;

    b.slots = { gpu, smoke, heat, glow };
    doc.bindings.push_back(b);
    return doc;
}

void TestRotatedBasisLocalVsWorld()
{
    EntityEffectsDocument doc;
    EffectBinding b;
    b.name = "rocket_fx";
    b.matchType = EffectMatchType::Classname;
    b.match = "rocket";

    EffectSlot localSlot = MakeDefaultEffectSlot(EffectSlotType::GpuParticles);
    localSlot.name = "local_slot";
    localSlot.offset[0] = 1.0f;
    localSlot.offset[1] = 0.5f;
    localSlot.offset[2] = -0.25f;
    localSlot.offsetSpace = EffectOffsetSpace::Local;
    localSlot.direction[0] = 0.0f;
    localSlot.direction[1] = 1.0f;
    localSlot.direction[2] = 0.0f;
    localSlot.directionMode = EffectDirectionMode::Local;

    EffectSlot worldSlot = MakeDefaultEffectSlot(EffectSlotType::GpuParticles);
    worldSlot.name = "world_slot";
    worldSlot.offset[0] = 1.0f;
    worldSlot.offset[1] = 0.5f;
    worldSlot.offset[2] = -0.25f;
    worldSlot.offsetSpace = EffectOffsetSpace::World;
    worldSlot.direction[0] = 0.0f;
    worldSlot.direction[1] = 1.0f;
    worldSlot.direction[2] = 0.0f;
    worldSlot.directionMode = EffectDirectionMode::World;

    b.slots = { localSlot, worldSlot };
    doc.bindings.push_back(b);

    EntityEffectsRuntime rt;
    rt.SetDocument(doc);
    const float cam[3] = { 0, 0, 0 };
    EntityObservation obs = {};
    obs.instanceId = 1;
    obs.classname = "rocket";
    obs.origin[0] = 2.0f;
    obs.origin[1] = 3.0f;
    obs.origin[2] = 4.0f;
    const float fwd[3] = { 0.6f, 0.8f, 0.0f };
    const float left[3] = { -0.8f, 0.6f, 0.0f };
    const float up[3] = { 0.0f, 0.0f, 1.0f };
    std::copy_n(fwd, 3, obs.forward);
    std::copy_n(left, 3, obs.left);
    std::copy_n(up, 3, obs.up);
    obs.simulatedTravelMeters = 0.0f;
    rt.Step(0.0, 0.016f, false, cam, &obs, 1);

    std::vector<QrParticleEmitterInfo> emitters;
    std::vector<QrVectorFieldVolume> fields;
    rt.CollectGpuEmitters(emitters, fields);
    Check(emitters.size() == 2u, "both local and world slots emitted");
    if (emitters.size() != 2u)
    {
        return;
    }
    Check(Near(emitters[0].burst.origin.data[0], 2.0f + 0.6f - 0.4f),
          "local offset X rotates with model basis");
    Check(Near(emitters[0].burst.origin.data[1], 3.0f + 0.8f + 0.3f),
          "local offset Y rotates with model basis");
    Check(Near(emitters[0].burst.origin.data[2], 4.0f - 0.25f),
          "local offset Z rotates with model basis");
    Check(Near(emitters[0].burst.direction.data[0], left[0]) &&
              Near(emitters[0].burst.direction.data[1], left[1]) &&
              Near(emitters[0].burst.direction.data[2], left[2]),
          "local direction rotates with model basis");
    Check(Near(emitters[1].burst.origin.data[0], 3.0f) &&
              Near(emitters[1].burst.origin.data[1], 3.5f) &&
              Near(emitters[1].burst.origin.data[2], 3.75f),
          "world offset stays fixed under model rotation");
    Check(Near(emitters[1].burst.direction.data[0], 0.0f) &&
              Near(emitters[1].burst.direction.data[1], 1.0f) &&
              Near(emitters[1].burst.direction.data[2], 0.0f),
          "world direction stays fixed under model rotation");
}

void TestVisualScaleProportions()
{
    const EntityEffectsDocument doc = MakeScaledProportionDoc();
    VisualScaleSnapshot s1;
    VisualScaleSnapshot s2;
    Check(CaptureVisualScaleSnapshot(doc, 1.0f, s1), "capture visual scale 1.0 outputs");
    Check(CaptureVisualScaleSnapshot(doc, 0.25f, s2), "capture visual scale 0.25 outputs");
    const float k = 0.25f;

    Check(Near(s2.emitter.burst.origin.data[0] - 10.0f,
               (s1.emitter.burst.origin.data[0] - 10.0f) * k),
          "visual scale scales emitter offset");
    Check(Near(s2.emitter.burst.speedMin, s1.emitter.burst.speedMin * k) &&
              Near(s2.emitter.burst.speedMax, s1.emitter.burst.speedMax * k) &&
              Near(s2.emitter.burst.gravityScale, s1.emitter.burst.gravityScale * k),
          "visual scale scales particle speed and gravity");
    Check(Near(s2.emitter.burst.sizeStartMin, s1.emitter.burst.sizeStartMin * k),
          "visual scale scales particle size");
    Check(Near(s2.field.worldFromLocal.matrix[0][0], s1.field.worldFromLocal.matrix[0][0] * k) &&
              Near(s2.field.worldFromLocal.matrix[0][3] - 10.0f,
                   (s1.field.worldFromLocal.matrix[0][3] - 10.0f) * k),
          "visual scale scales curl field volume and center");
    Check(Near(s2.field.intensity, s1.field.intensity * k) &&
              Near(s2.field.maxSpeed, s1.field.maxSpeed * k) &&
              Near(s2.field.curlFrequency, s1.field.curlFrequency / k) &&
              Near(s2.field.curlScrollSpeed, s1.field.curlScrollSpeed * k),
          "visual scale scales curl field rates dimensionally");
    Check(Near(s2.distortion.radius, s1.distortion.radius * k) &&
              Near(s2.distortion.height, s1.distortion.height * k) &&
              Near(s2.distortion.position.data[0] - 10.0f,
                   (s1.distortion.position.data[0] - 10.0f) * k),
          "visual scale scales distortion geometry and position");
    Check(Near(s2.distortion.frequency, s1.distortion.frequency / k) &&
              Near(s2.distortion.speed, s1.distortion.speed * k),
          "visual scale scales distortion frequency and speed dimensionally");
    Check(Near(s2.light.radius, s1.light.radius * k) &&
              Near(s2.light.color[0], s1.light.color[0] * k * k) &&
              Near(s2.light.lightShaftsDistance, s1.light.lightShaftsDistance * k),
          "visual scale scales light radius, shaft distance, and s^2 irradiance");
    Check(s2.smoke.vertices.size() == s1.smoke.vertices.size() && !s1.smoke.vertices.empty(),
          "visual scale preserves smoke puff count for same real distance");
    Check(Near(s2.smoke.noise[0], s1.smoke.noise[0] / k) &&
              Near(s2.smoke.noise[1], s1.smoke.noise[1] / k) &&
              Near(s2.smoke.noise[2], s1.smoke.noise[2] / k) &&
              Near(s2.smoke.noise[3], s1.smoke.noise[3] * k),
          "visual scale scales smoke noise frequency and wind dimensionally");
    if (!s1.smoke.vertices.empty() && !s2.smoke.vertices.empty())
    {
        const QrVertex &v1 = s1.smoke.vertices[0];
        const QrVertex &v2 = s2.smoke.vertices[0];
        Check(Near(v2.position[0] - 10.0f, (v1.position[0] - 10.0f) * k) &&
                  Near(v2.position[2], v1.position[2] * k),
              "visual scale scales smoke puff displacement and buoyancy");
        Check(Near(v2.normal[1], v1.normal[1] * k), "visual scale scales smoke puff size");
    }
}

void TestSimulatedTravelAndBurstClearing()
{
    EntityEffectsDocument doc;
    EffectBinding b;
    b.name = "wind_and_burst";
    b.matchType = EffectMatchType::Classname;
    b.match = "rocket";
    EffectSlot smoke = MakeDefaultEffectSlot(EffectSlotType::VolumetricSmoke);
    smoke.name = "trail";
    smoke.trigger = EffectSlotTrigger::TrailDistance;
    smoke.smoke.emitPerMeter = 10.0f;
    smoke.smoke.burstCount = 1.0f;
    smoke.smoke.emitter.spawnRate = 0.0f;
    EffectSlot impact = MakeDefaultEffectSlot(EffectSlotType::GpuParticles);
    impact.name = "impact_burst";
    impact.trigger = EffectSlotTrigger::OnImpact;
    impact.gpu.burstCount = 17u;
    b.slots = { smoke, impact };
    doc.bindings.push_back(b);

    EntityEffectsRuntime rt;
    rt.SetDocument(doc);
    rt.SeedRandom(7u);
    const float cam[3] = { 0, 0, 0 };
    EntityObservation obs = {};
    obs.instanceId = 1;
    obs.classname = "rocket";
    obs.forward[0] = 1.0f;
    obs.left[1] = 1.0f;
    obs.up[2] = 1.0f;
    obs.simulatedTravelMeters = 0.0f;
    rt.Step(0.0, 0.05f, false, cam, &obs, 1);
    obs.origin[0] = 0.4f;
    rt.Step(0.05, 0.05f, false, cam, &obs, 1);
    Check(rt.LivePuffs() == 0u, "stationary spin (travel=0) emits no trail puffs");

    obs.origin[0] = 0.0f;
    obs.simulatedTravelMeters = 0.2f;
    for (int f = 0; f < 3; ++f)
    {
        rt.Step(0.1 + 0.05 * double(f), 0.05f, false, cam, &obs, 1);
    }
    Check(rt.LivePuffs() > 0u, "wind tunnel (simulatedTravelMeters>0) emits trail puffs");

    EntityEffectsRuntime burstRt;
    burstRt.SetDocument(doc);
    EventTrigger trig = {};
    trig.classname = "rocket";
    trig.eventName = "impact";
    trig.origin[0] = 1.0f;
    burstRt.TriggerEvent(0.0, trig);
    burstRt.Step(0.02, 0.02f, false, cam);
    burstRt.Step(0.04, 0.02f, false, cam);
    std::vector<QrParticleBurstInfo> bursts;
    burstRt.TakeBursts(bursts);
    Check(bursts.empty(), "Step clears stale pendingBursts from earlier frames");

    burstRt.TriggerEvent(0.06, trig);
    burstRt.Step(0.08, 0.02f, false, cam);
    bursts.clear();
    burstRt.TakeBursts(bursts);
    Check(bursts.size() == 1u && bursts[0].count == 17u,
          "fresh triggered burst delivered once");
}

void TestContinuousSmokeAcrossHighFpsFrames()
{
    EntityEffectsDocument doc;
    EffectBinding b;
    b.name = "continuous_smoke";
    b.matchType = EffectMatchType::Classname;
    b.match = "torch";
    EffectSlot smoke = MakeDefaultEffectSlot(EffectSlotType::VolumetricSmoke);
    smoke.trigger = EffectSlotTrigger::Continuous;
    smoke.smoke.emitter.enabled = true;
    smoke.smoke.emitter.spawnRate = 18.0f;
    b.slots = { smoke };
    doc.bindings.push_back(b);

    EntityEffectsRuntime rt;
    rt.SetDocument(doc);
    rt.SeedRandom(42u);
    const float cam[3] = { 0.0f, 0.0f, 0.0f };
    EntityObservation obs = {};
    obs.instanceId = 1u;
    obs.classname = "torch";
    obs.origin[0] = 2.0f;
    obs.forward[0] = 1.0f;
    obs.left[1] = 1.0f;
    obs.up[2] = 1.0f;

    constexpr float kDt60 = 1.0f / 60.0f;
    for (int f = 0; f < 30; ++f)
    {
        rt.Step(double(f) * double(kDt60), kDt60, false, cam, &obs, 1);
    }
    Check(rt.LivePuffs() >= 5u,
          "continuous volumetric smoke accumulates across 60fps frames where spawnRate*dt < 1");

    std::vector<Runtime::SmokeBatch> batches;
    rt.BuildSmokeBatches(batches);
    Check(!batches.empty() && !batches[0].vertices.empty(),
          "continuous volumetric smoke builds non-empty smoke batches");
}

void TestMultiInstanceUniqueIds()
{
    EntityEffectsDocument doc;
    EffectBinding b;
    b.name = "torch_fx";
    b.matchType = EffectMatchType::Classname;
    b.match = "light_torch_small_walltorch";

    EffectSlot gpu = MakeDefaultEffectSlot(EffectSlotType::GpuParticles);
    gpu.trigger = EffectSlotTrigger::Continuous;
    gpu.gpu.emitter.enabled = true;
    gpu.gpu.emitter.spawnRate = 10.0f;

    EffectSlot smoke = MakeDefaultEffectSlot(EffectSlotType::VolumetricSmoke);
    smoke.trigger = EffectSlotTrigger::Continuous;
    smoke.smoke.emitter.enabled = true;
    smoke.smoke.emitter.spawnRate = 12.0f;

    EffectSlot light = MakeDefaultEffectSlot(EffectSlotType::LightFlash);
    light.trigger = EffectSlotTrigger::Continuous;
    light.light.intensity = 4.0f;

    b.slots = { gpu, smoke, light };
    doc.bindings.push_back(b);

    EntityEffectsRuntime rt;
    rt.SetDocument(doc);
    rt.SeedRandom(7u);

    const float cam[3] = { 0.0f, 0.0f, 0.0f };
    EntityObservation obs[3] = {};
    for (int i = 0; i < 3; ++i)
    {
        obs[i].instanceId = uint64_t(100) + uint64_t(i);
        obs[i].classname = "light_torch_small_walltorch";
        obs[i].model = "progs/flame.mdl";
        obs[i].origin[0] = float(i + 1) * 5.0f;
        obs[i].forward[0] = 1.0f;
        obs[i].left[1] = 1.0f;
        obs[i].up[2] = 1.0f;
    }

    rt.Step(0.05, 0.05f, false, cam, obs, 3);

    std::vector<QrParticleEmitterInfo> emitters;
    std::vector<QrVectorFieldVolume> fields;
    rt.CollectGpuEmitters(emitters, fields);
    std::set<uint64_t> emitterIds;
    for (const QrParticleEmitterInfo &e : emitters)
    {
        Check(e.uniqueID >= kEntityFxEmitterBaseUniqueId, "torch emitter uniqueID in range");
        emitterIds.insert(e.uniqueID);
    }
    Check(emitters.size() == 3u && emitterIds.size() == 3u,
          "3 torches produce 3 distinct GPU emitter uniqueIDs");

    std::vector<EntityEffectLightOutput> lights;
    rt.CollectLights(lights);
    std::set<uint64_t> lightIds;
    for (const EntityEffectLightOutput &l : lights)
    {
        Check(l.uniqueID >= kEntityFxLightBaseUniqueId, "torch light uniqueID in range");
        lightIds.insert(l.uniqueID);
    }
    Check(lights.size() == 3u && lightIds.size() == 3u,
          "3 torches produce 3 distinct light uniqueIDs");

    Check(rt.LivePuffs() >= 3u, "smoke puffs spawned across multiple torches");
}

void TestNearestCameraSorting()
{
    EntityEffectsDocument doc;
    EffectBinding b;
    b.name = "sorted_fx";
    b.matchType = EffectMatchType::Model;
    b.match = "progs/flame.mdl";

    EffectSlot gpu = MakeDefaultEffectSlot(EffectSlotType::GpuParticles);
    gpu.trigger = EffectSlotTrigger::Continuous;
    gpu.gpu.emitter.enabled = true;
    gpu.gpu.emitter.spawnRate = 5.0f;
    gpu.gpu.emitter.curl = true;

    EffectSlot dist = MakeDefaultEffectSlot(EffectSlotType::Distortion);
    dist.trigger = EffectSlotTrigger::Continuous;

    EffectSlot light = MakeDefaultEffectSlot(EffectSlotType::LightFlash);
    light.trigger = EffectSlotTrigger::Continuous;
    light.light.intensity = 2.0f;

    b.slots = { gpu, dist, light };
    doc.bindings.push_back(b);

    EntityEffectsRuntime rt;
    rt.SetDocument(doc);
    const float cam[3] = { 0.0f, 0.0f, 0.0f };
    const float xs[10] = { 50.0f, 9.0f, 30.0f, 2.0f, 40.0f, 5.0f, 20.0f, 1.0f, 15.0f, 60.0f };
    EntityObservation obs[10] = {};
    for (int i = 0; i < 10; ++i)
    {
        obs[i].instanceId = uint64_t(10) + uint64_t(i);
        obs[i].model = "progs/flame.mdl";
        obs[i].origin[0] = xs[i];
        obs[i].forward[0] = 1.0f;
        obs[i].left[1] = 1.0f;
        obs[i].up[2] = 1.0f;
    }

    rt.Step(0.016, 0.016f, false, cam, obs, 10);

    std::vector<QrParticleEmitterInfo> emitters;
    std::vector<QrVectorFieldVolume> fields;
    rt.CollectGpuEmitters(emitters, fields, 3u);
    Check(emitters.size() == 3u && Near(emitters[0].burst.origin.data[0], 1.0f) &&
              Near(emitters[1].burst.origin.data[0], 2.0f) &&
              Near(emitters[2].burst.origin.data[0], 5.0f),
          "CollectGpuEmitters keeps 3 nearest emitters");

    std::vector<QrDistortionPrimitive> dists;
    rt.CollectDistortions(dists, 3u);
    Check(dists.size() == 3u && Near(dists[0].position.data[0], 1.0f) &&
              Near(dists[1].position.data[0], 2.0f) && Near(dists[2].position.data[0], 5.0f),
          "CollectDistortions keeps 3 nearest distortions");

    std::vector<EntityEffectLightOutput> lights;
    rt.CollectLights(lights, 3u);
    Check(lights.size() == 3u && Near(lights[0].position[0], 1.0f) &&
              Near(lights[1].position[0], 2.0f) && Near(lights[2].position[0], 5.0f),
          "CollectLights keeps 3 nearest lights");
}

void TestSmokeDisabledRoundTrip()
{
    const std::string yaml =
        "version: 1\n"
        "entity_fx:\n"
        "  - name: disabled_smoke\n"
        "    match_type: classname\n"
        "    match: torch\n"
        "    slots:\n"
        "      - name: smoke\n"
        "        type: volumetric_smoke\n"
        "        trigger: continuous\n"
        "        smoke_enabled: false\n"
        "        smoke_spawn_rate: 20\n";
    EntityEffectsDocument parsed;
    Check(ParseEntityEffectsYaml(yaml, parsed), "parse disabled smoke yaml");
    Check(parsed.bindings.size() == 1u && parsed.bindings[0].slots.size() == 1u &&
              !parsed.bindings[0].slots[0].smoke.emitter.enabled,
          "smoke_enabled: false preserved on parse");

    const std::string saved = FormatEntityEffectsYaml(parsed);
    EntityEffectsDocument reparsed;
    Check(ParseEntityEffectsYaml(saved, reparsed) &&
              reparsed.bindings.size() == 1u && reparsed.bindings[0].slots.size() == 1u &&
              !reparsed.bindings[0].slots[0].smoke.emitter.enabled,
          "smoke_enabled: false round-trips through YAML");

    EntityEffectsRuntime rt;
    rt.SetDocument(reparsed);
    const float cam[3] = { 0.0f, 0.0f, 0.0f };
    EntityObservation obs = {};
    obs.instanceId = 1u;
    obs.classname = "torch";
    obs.forward[0] = 1.0f;
    obs.left[1] = 1.0f;
    obs.up[2] = 1.0f;
    rt.Step(0.05, 0.05f, false, cam, &obs, 1);
    Check(rt.LivePuffs() == 0u, "disabled smoke slot spawns no puffs");
}

void TestBaseDocumentMergeAndFallback()
{
    const std::filesystem::path tmpPath =
        std::filesystem::temp_directory_path() / "qray_entity_fx_base_override_test.yaml";
    std::error_code ec;
    std::filesystem::remove(tmpPath, ec);

    EntityEffectsDocument baseDoc;
    EffectBinding baseA;
    baseA.name = "base_a";
    baseA.matchType = EffectMatchType::Classname;
    baseA.match = "torch_a";
    baseA.scale = 1.0f;
    EffectBinding baseB;
    baseB.name = "base_b";
    baseB.matchType = EffectMatchType::Classname;
    baseB.match = "torch_b";
    baseB.scale = 1.5f;
    baseDoc.bindings = { baseA, baseB };

    EntityEffectsRuntime rt;
    rt.SetBaseDocument(baseDoc);
    rt.SetWatchPaths({ tmpPath.string() });
    Check(rt.ReloadNow(), "ReloadNow succeeds with missing loose override");
    Check(rt.Document().bindings.size() == 2u, "falls back to base bindings when override absent");

    {
        std::ofstream f(tmpPath, std::ios::binary | std::ios::trunc);
        f << "version: 1\n"
             "entity_fx:\n"
             "  - name: override_a\n"
             "    match_type: classname\n"
             "    match: torch_a\n"
             "    scale: 2.5\n"
             "  - name: loose_c\n"
             "    match_type: model\n"
             "    match: progs/flame.mdl\n";
    }
    Check(rt.ReloadNow(), "ReloadNow merges loose override on top of base");
    Check(rt.Document().bindings.size() == 3u, "merged doc keeps base_b + override_a + loose_c");
    bool sawOverride = false;
    for (const EffectBinding &b : rt.Document().bindings)
    {
        if (b.match == "torch_a" && Near(b.scale, 2.5f))
        {
            sawOverride = true;
        }
    }
    Check(sawOverride, "loose override replaces matching base binding");
    std::filesystem::remove(tmpPath, ec);
}

void TestSubmitBurstsDrainsOnce()
{
    EntityEffectsDocument doc;
    EffectBinding b;
    b.name = "burst_once";
    b.matchType = EffectMatchType::Classname;
    b.match = "rocket";
    EffectSlot gpu = MakeDefaultEffectSlot(EffectSlotType::GpuParticles);
    gpu.trigger = EffectSlotTrigger::OnSpawn;
    gpu.gpu.burstCount = 12u;
    b.slots = { gpu };
    doc.bindings.push_back(b);

    EntityEffectsRuntime rt;
    rt.SetDocument(doc);
    const float cam[3] = { 0.0f, 0.0f, 0.0f };
    EntityObservation obs = {};
    obs.instanceId = 99u;
    obs.classname = "rocket";
    obs.forward[0] = 1.0f;
    obs.left[1] = 1.0f;
    obs.up[2] = 1.0f;
    rt.Step(0.016, 0.016f, false, cam, &obs, 1);

    g_burstStubCalls = 0;
    const QrInstance dummy = reinterpret_cast<QrInstance>(static_cast<uintptr_t>(1));
    Check(rt.SubmitBursts(dummy) == QR_SUCCESS && g_burstStubCalls == 1,
          "SubmitBursts emits queued burst once");
    Check(rt.SubmitBursts(dummy) == QR_SUCCESS && g_burstStubCalls == 1,
          "second SubmitBursts does not re-emit drained burst");
    std::vector<QrParticleBurstInfo> leftover;
    rt.TakeBursts(leftover);
    Check(leftover.empty(), "TakeBursts empty after SubmitBursts");
}

void TestGpuParticleTextureCallback()
{
    struct TexCtx
    {
        int calls = 0;
        std::string lastPath;
        QrMaterial returned = 42u;
    } ctx;

    auto resolveTex = [](const char *path, void *user) -> QrMaterial {
        auto *c = static_cast<TexCtx *>(user);
        ++c->calls;
        c->lastPath = path ? path : "";
        return c->lastPath == "textures/particles/spark" ? c->returned : QR_NO_MATERIAL;
    };

    EntityEffectsDocument doc;
    EffectBinding b;
    b.name = "textured_particles";
    b.matchType = EffectMatchType::Classname;
    b.match = "plasma_bolt";

    EffectSlot contTextured = MakeDefaultEffectSlot(EffectSlotType::GpuParticles);
    contTextured.name = "cont_tex";
    contTextured.trigger = EffectSlotTrigger::Continuous;
    contTextured.gpu.emitter.spawnRate = 20.0f;
    contTextured.gpu.texture = "textures/particles/spark";

    EffectSlot contPlain = MakeDefaultEffectSlot(EffectSlotType::GpuParticles);
    contPlain.name = "cont_plain";
    contPlain.trigger = EffectSlotTrigger::Continuous;
    contPlain.gpu.emitter.spawnRate = 10.0f;

    EffectSlot burstTextured = MakeDefaultEffectSlot(EffectSlotType::GpuParticles);
    burstTextured.name = "burst_tex";
    burstTextured.trigger = EffectSlotTrigger::OnSpawn;
    burstTextured.gpu.burstCount = 8u;
    burstTextured.gpu.texture = "textures/particles/spark";

    b.slots = { contTextured, contPlain, burstTextured };
    doc.bindings.push_back(b);

    EntityEffectsRuntime rt;
    EntityEffectHostCallbacks cb;
    cb.resolveTextureMaterial = resolveTex;
    cb.user = &ctx;
    rt.SetHostCallbacks(cb);
    rt.SetDocument(doc);

    const float cam[3] = { 0.0f, 0.0f, 0.0f };
    EntityObservation obs = {};
    obs.instanceId = 7u;
    obs.classname = "plasma_bolt";
    obs.forward[0] = 1.0f;
    obs.left[1] = 1.0f;
    obs.up[2] = 1.0f;
    rt.Step(0.016, 0.016f, false, cam, &obs, 1);

    std::vector<QrParticleEmitterInfo> emitters;
    std::vector<QrVectorFieldVolume> fields;
    rt.CollectGpuEmitters(emitters, fields, 16u);
    Check(emitters.size() == 2u, "two continuous GPU emitters emitted");
    if (emitters.size() == 2u)
    {
        Check(emitters[0].burst.material == 42u, "continuous textured emitter resolves material");
        Check(emitters[1].burst.material == QR_NO_MATERIAL,
              "continuous untextured emitter keeps QR_NO_MATERIAL");
    }

    std::vector<QrParticleBurstInfo> bursts;
    rt.TakeBursts(bursts);
    Check(bursts.size() == 1u && bursts[0].material == 42u,
          "OnSpawn burst resolves textured material");
    Check(ctx.calls == 2, "callback skipped for empty texture path");

    EntityEffectsRuntime rtNoCb;
    rtNoCb.SetDocument(doc);
    rtNoCb.Step(0.016, 0.016f, false, cam, &obs, 1);
    emitters.clear();
    rtNoCb.CollectGpuEmitters(emitters, fields, 16u);
    Check(emitters.size() == 2u && emitters[0].burst.material == QR_NO_MATERIAL,
          "null resolveTextureMaterial falls back safely to QR_NO_MATERIAL");
}

void CheckOriginalModifierDefaultsOmitted()
{
    EntityEffectsDocument defaultDoc;
    EffectBinding defB;
    defB.name = "neutral";
    defB.matchType = EffectMatchType::Classname;
    defB.match = "torch";
    defaultDoc.bindings.push_back(defB);
    const std::string defYaml = FormatEntityEffectsYaml(defaultDoc);
    Check(defYaml.find("original_color_scale") == std::string::npos,
          "neutral original_color_scale omitted");
    Check(defYaml.find("original_emissive_scale") == std::string::npos,
          "neutral original_emissive_scale omitted");
    Check(defYaml.find("original_light_color_tint") == std::string::npos,
          "neutral original_light_color_tint omitted");
    Check(defYaml.find("original_light_intensity_scale") == std::string::npos,
          "neutral original_light_intensity_scale omitted");
    Check(defYaml.find("original_light_radius_scale") == std::string::npos,
          "neutral original_light_radius_scale omitted");
}

void CheckOriginalModifierClamping()
{
    const char *clampYaml = R"(
version: 1
entity_fx:
  - name: clamped
    match_type: classname
    match: flare
    original_color_scale: -5
    original_emissive_scale: 99
    original_light_color_tint: -1 2 9
    original_light_intensity_scale: -2
    original_light_radius_scale: 0.001
)";
    EntityEffectsDocument clampedDoc;
    Check(ParseEntityEffectsYaml(clampYaml, clampedDoc), "parse out-of-range modifiers");
    if (clampedDoc.bindings.size() != 1u)
    {
        Check(false, "clamped doc has 1 binding");
        return;
    }
    const EffectBinding &cb = clampedDoc.bindings[0];
    Check(Near(cb.originalColorScale, 0.0f), "color scale clamped to 0");
    Check(Near(cb.originalEmissiveScale, 20.0f), "emissive scale clamped to 20");
    Check(Near(cb.originalLightColorTint[0], 0.0f), "tint R clamped to 0");
    Check(Near(cb.originalLightColorTint[1], 2.0f), "tint G preserved");
    Check(Near(cb.originalLightColorTint[2], 4.0f), "tint B clamped to 4");
    Check(Near(cb.originalLightIntensityScale, 0.0f), "intensity scale clamped to 0");
    Check(Near(cb.originalLightRadiusScale, 0.05f), "radius scale clamped to 0.05");
}

void CheckOriginalModifierQueries(const EntityEffectsDocument &parsed)
{
    EntityEffectsRuntime rt;
    rt.SetDocument(parsed);
    const OriginalEffectModifiers miss = rt.QueryOriginalModifiers("other", "other.mdl", nullptr);
    Check(!miss.matched, "unmatched QueryOriginalModifiers matched is false");
    Check(Near(miss.colorScale, 1.0f), "unmatched colorScale neutral");
    Check(Near(miss.lightIntensityScale, 1.0f), "unmatched lightIntensityScale neutral");

    const OriginalEffectModifiers single =
        rt.QueryOriginalModifiers("torch_fire", "other.mdl", nullptr);
    Check(single.matched, "single-rule matched is true");
    Check(Near(single.colorScale, 0.5f), "single-rule colorScale");
    Check(Near(single.emissiveScale, 2.0f), "single-rule emissiveScale");
    Check(Near(single.lightColorTint[0], 1.0f), "single-rule tint R");
    Check(Near(single.lightColorTint[1], 0.5f), "single-rule tint G");
    Check(Near(single.lightColorTint[2], 0.25f), "single-rule tint B");
    Check(Near(single.lightIntensityScale, 1.5f), "single-rule intensity");
    Check(Near(single.lightRadiusScale, 0.8f), "single-rule radius");

    const OriginalEffectModifiers multi =
        rt.QueryOriginalModifiers("torch_fire", "flame.mdl", nullptr);
    Check(multi.matched, "multi-rule matched is true");
    Check(multi.keepOriginalLight, "multi-rule ORs keepOriginalLight");
    Check(Near(multi.lightIntensityScale, 3.0f), "multi-rule multiplies intensity");
    Check(Near(multi.colorScale, 0.5f), "multi-rule preserves colorScale");
    Check(Near(multi.lightRadiusScale, 0.8f), "multi-rule preserves radiusScale");
}

void TestOriginalEffectModifiersYamlAndQuery()
{
    CheckOriginalModifierDefaultsOmitted();

    const char *modYaml = R"(
version: 1
entity_fx:
  - name: tint_a
    match_type: classname
    match: torch_fire
    original_color_scale: 0.5
    original_emissive_scale: 2.0
    original_light_color_tint: 1 0.5 0.25
    original_light_intensity_scale: 1.5
    original_light_radius_scale: 0.8
  - name: tint_b
    match_type: model
    match: flame.mdl
    keep_original_light: true
    original_light_intensity_scale: 2.0
)";
    EntityEffectsDocument parsed;
    Check(ParseEntityEffectsYaml(modYaml, parsed), "parse original modifiers YAML");
    Check(parsed.bindings.size() == 2u, "parsed 2 modifier bindings");
    if (parsed.bindings.size() == 2u)
    {
        const std::string saved = FormatEntityEffectsYaml(parsed);
        EntityEffectsDocument reparsed;
        Check(ParseEntityEffectsYaml(saved, reparsed), "reparse original modifiers YAML");
        Check(reparsed == parsed, "original modifiers round-trip identically");
    }

    CheckOriginalModifierClamping();
    CheckOriginalModifierQueries(parsed);
}

} // namespace

int main()
{
    TestYamlRoundTrip();
    TestRecipesAndUserMerge();
    TestMatchingAndHide();
    TestSimulationTransformsAndTrail();
    TestCompositeAppendAndDelay();
    TestEntityImpactTrigger();
    TestRotatedBasisLocalVsWorld();
    TestVisualScaleProportions();
    TestSimulatedTravelAndBurstClearing();
    TestContinuousSmokeAcrossHighFpsFrames();
    TestMultiInstanceUniqueIds();
    TestNearestCameraSorting();
    TestSmokeDisabledRoundTrip();
    TestBaseDocumentMergeAndFallback();
    TestSubmitBurstsDrainsOnce();
    TestGpuParticleTextureCallback();
    TestOriginalEffectModifiersYamlAndQuery();
    TestHotReload();

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
