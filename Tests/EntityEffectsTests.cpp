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
#include <string>
#include <thread>
#include <vector>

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

} // namespace

int main()
{
    TestYamlRoundTrip();
    TestRecipesAndUserMerge();
    TestMatchingAndHide();
    TestSimulationTransformsAndTrail();
    TestCompositeAppendAndDelay();
    TestEntityImpactTrigger();
    TestHotReload();

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
