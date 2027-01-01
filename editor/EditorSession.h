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

#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <qray/level_effects.h>

#include "EditorMaterial.h"

struct EditorScene;
struct QrDistortionPrimitive;

// The session of the game editor: an edit lives in memory until Apply writes it into
// qray.materials.yaml for a material and into the level's own section of qray.lights.yaml for the
// sky, the fog and the custom lights, and Save keeps the previous file as
// qray.backup_materials.yaml or qray.backup_lights.yaml. The standalone editor derives the paths
// from --materials, --lights and the scene, defaulting to the scene's own folder, so a session
// started next to a map edits the files that map would load.
struct EditorSessionPaths
{
    std::string materials;
    std::string materialsBackup;
    std::string effects;
    std::string effectsBackup;
    std::string lights;
    std::string lightsBackup;
    std::string dismember;
    std::string dismemberBackup;
    std::string models;
    std::string modelsBackup;
    std::string fxRecipes;
    std::string fxRecipesBackup;
    // The level section the lights file is keyed by: the map's base name without its extension,
    // lower case, exactly as RT_CustomLights_LevelKey derives it.
    std::string level;
};

EditorSessionPaths BuildEditorSessionPaths(const std::string &materialsOverride,
                                           const std::string &lightsOverride,
                                           const std::string &scenePath,
                                           const std::string &modelsOverride = {},
                                           const std::string &effectsOverride = {});

// The level section of qray.lights.yaml, in the units the file uses: `origin` is a map-space
// position, `radius` is metres (a Quake unit is 0.025 m, so RT_CUSTOM_RADIUS_DEFAULT's 0.4 is
// sixteen of the renderer's units), the angles are degrees, and `intensity` is the scale the game
// gives a custom light directly: RT_FIXUP_LIGHT_INTENSITY alone rather than the fixup divided by
// rt_elight_normaliz a map light's `light` key goes through, so one unit is
// kEditorCustomLightIntensityUnits of the editor's own value. The defaults are the ones
// RT_CustomLights_Ensure starts an entry with.
struct EditorLevelLight
{
    std::string className;
    std::string entityName;
    bool dynamicEntity = false;
    float origin[3] = {};
    bool hasOffset = false;
    float offset[3] = {};
    float radius = 0.4f;
    float intensity = 3.0f;
    float color[3] = { 1.0f, 1.0f, 1.0f };
    bool spot = false;
    float direction[3] = { 1.0f, 0.0f, 0.0f };
    float angleInner = 0.0f;
    float angleOuter = 30.0f;
    bool lightShafts = false;
    float lightShaftsPower = 1.0f;
    float lightShaftsDistance = 0.0f;
    float lightShaftsFalloff = 1.0f;
    bool heatHaze = false;
    float heatHazeStrength = 1.0f;
    float heatHazeRadius = 0.75f;
    float heatHazeHeight = 1.5f;
    int32_t style = 0;
    bool enabled = true;
    bool forceRasterize = false;

    bool operator==(const EditorLevelLight &) const = default;
};

// The fog of the level section, in the scale the `fog` console command takes: the renderer divides
// the density by 64, so a mid-range 0.05 fades the distance instead of everything.
struct EditorLevelFog
{
    float color[3] = { 1.0f, 1.0f, 1.0f };
    float density = 0.0f;
    bool enabled = false;
};

// The keys of the level's `sky:` block, in the order rt_lights.c writes them. The
// sky is the one block the game's editor keeps in two scopes -- the config's globals
// and the level's own overrides -- so a value here is the console text of one
// rt_sky_* cvar rather than a parsed field: the game compares those strings to
// decide what a level still overrides.
constexpr int32_t kEditorSkyKeyCount = 65;
extern const char *const kEditorSkyKeyNames[kEditorSkyKeyCount];

// The slot `name` occupies in kEditorSkyKeyNames, or -1 when the sky does not own it.
// Matched case-insensitively, the way the loader resolves a key.
int32_t EditorSkyKeyIndex(const std::string &name);
// One `sky:` value as the block spells it: floats in the block's own number spelling, integers and
// switches as `%d`, colours as `r g b` in 0..255 the way rt_sky_color is written.
std::string FormatSkyText(float value);
std::string FormatSkyText(int32_t value);
std::string FormatSkyText(bool value);
std::string FormatSkyText(const float color[3]);

// One level's `sky:` block. A slot that is clear inherits the global scope, which is
// what the game's rt_sky_level_set[] records, and an empty value writes no key at
// all, so a level keeps its own text for everything the author did not touch.
struct EditorLevelSky
{
    std::string values[kEditorSkyKeyCount];
    bool set[kEditorSkyKeyCount] = {};

    // The lines inside the block that have no slot: a cvar a newer build knows, or a comment. Kept
    // as they were written and written back after the managed keys, so a save that keeps the block
    // cannot drop what the panel cannot show. A save that drops the block drops them with it.
    std::vector<std::string> extra;

    bool Empty() const;
    bool operator==(const EditorLevelSky &) const = default;
};

// Per-emitter dynamic light override from the `qray_lights:` section of `qray.lights.yaml`.
// Mirrors Quake/rt_lights.c `rt_light_t`.
struct EditorEmitterLightOverride
{
    std::string name;
    bool hasRadius = false;
    float radius = 0.5f;
    bool hasIntensity = false;
    float intensity = 1.0f;
    bool hasOffset = false;
    float offset[3] = {};
    bool hasColor = false;
    float color[3] = { 1.0f, 1.0f, 1.0f };
    bool hasSpot = false;
    bool spot = false;
    bool hasDir = false;
    float dir[3] = { 0.0f, 0.0f, 1.0f };
    bool hasAngles = false;
    float angleInner = 0.0f;
    float angleOuter = 30.0f;
    bool hasLightShafts = false;
    bool lightShafts = false;
    bool hasLightShaftsPower = false;
    float lightShaftsPower = 1.0f;
    bool hasLightShaftsDistance = false;
    float lightShaftsDistance = 0.0f;
    bool hasLightShaftsFalloff = false;
    float lightShaftsFalloff = 1.0f;
    bool hasHeatHaze = false;
    bool heatHaze = false;
    bool hasHeatHazeStrength = false;
    float heatHazeStrength = 1.0f;
    bool hasHeatHazeRadius = false;
    float heatHazeRadius = 0.75f;
    bool hasHeatHazeHeight = false;
    float heatHazeHeight = 1.5f;
    bool forceRasterize = false;
    bool hasStyle = false;
    int32_t style = 0;
    bool groupEdit = true;
    bool enabled = true;

    bool operator==(const EditorEmitterLightOverride &) const = default;
};

// The names rt_custom_style_names carries, in the engine's own order: the index is the
// d_lightstylevalue[] slot a map's `style` key also selects, so the file's `style:` key holds the
// name and the editor holds the index.
constexpr int32_t kEditorStyleCount = 12;
extern const char *const kEditorStyleNames[kEditorStyleCount];

// Authorable 3D volume / sprite-replacement effects saved per level in `qray.lights.yaml` under `<level>: effects:`.
using EditorEffectShape = qray::fx::LevelEffectShape;
using EditorSmokeEmitterSpec = qray::fx::SmokeEmitterSpec;
using EditorGpuEmitterSpec = qray::fx::GpuEmitterSpec;
using EditorLevelEffect = qray::fx::LevelEffect;

// The section as the editor writes it: `<level>:` with a `sky:` block, a `fog:` block, a `lights:`
// block, and an `effects:` block -- the order QR_CustomWriteLevel / EditorSession writes them.
std::string RenderEditorLevelSection(const std::string &level, const EditorLevelSky &sky,
                                     const EditorLevelFog &fog,
                                     const std::vector<EditorLevelLight> &lights,
                                     bool includeEmptyLights = false,
                                     const std::vector<EditorLevelEffect> &effects = {},
                                     bool includeEmptyEffects = false);

std::vector<EditorLevelEffect> GenerateLavaHeatEffectsFromScene(const EditorScene &scene);

// Map sprite / FX spawner entities (misc_particle, misc_smoke, .spr models...) get one sprite
// emitter each. Markers and emitters are paired one-to-one (closest pairs first, within a few
// units), so two markers side by side are never served by a single neighbour's emitter.
struct EditorSpriteMarker;
// For every marker, the index of the sprite emitter it owns in `effects`, or -1.
std::vector<int32_t> AssignSpriteMarkerEmitters(const std::vector<EditorSpriteMarker> &markers,
                                                const std::vector<EditorLevelEffect> &effects);
EditorLevelEffect MakeSpriteMarkerEmitter(const EditorSpriteMarker &marker,
                                          const std::vector<EditorLevelEffect> &existing);
// Appends an emitter for every marker of the scene that has none yet; returns how many.
size_t AppendSpriteMarkerEmitters(const EditorScene &scene, std::vector<EditorLevelEffect> &effects);
void ComputeEffectBoundsUnits(const EditorLevelEffect &effect, float outMin[3], float outMax[3]);
int32_t PickEffectVolume(const std::vector<EditorLevelEffect> &effects, const float rayOrigin[3],
                         const float rayDir[3], float &outDistance);
QrDistortionPrimitive MakeDistortionPrimitiveFromEffect(const EditorLevelEffect &effect,
                                                      uint32_t seedIndex);

// Authorable 10x10x10 non-uniform AABB local irradiance volumes saved per level under
// `<level>: local_volumes:` in `qray.lights.yaml` (map-space Quake units).
struct EditorLocalLightVolume
{
    std::string name;
    float origin[3] = {};
    float halfExtents[3] = { 160.0f, 160.0f, 120.0f };
    bool enabled = true;

    bool operator==(const EditorLocalLightVolume &) const = default;
};

std::vector<EditorLocalLightVolume> GenerateEditorLocalLightVolumes(const EditorScene &scene);
int32_t PickLocalLightVolume(const std::vector<EditorLocalLightVolume> &volumes,
                             const float rayOrigin[3], const float rayDir[3], float &outDistance);
void ReadEditorLocalLightVolumesYaml(std::string_view yamlText, const std::string &levelKey,
                                     std::vector<EditorLocalLightVolume> &outVolumes,
                                     bool &outHasBlock);
std::string RenderEditorLocalLightVolumesYaml(const std::vector<EditorLocalLightVolume> &volumes,
                                              bool includeEmpty = false);
void MergeEditorLocalLightVolumesYaml(std::string &ioYamlText, const std::string &levelKey,
                                      const std::vector<EditorLocalLightVolume> &volumes,
                                      bool writeBlock);

bool IsSavedStandardLightEntry(const EditorLevelLight &entry);
bool HasSavedStandardLightsBlock(const std::vector<EditorLevelLight> &entries);

std::string RenderEmitterLightsBlock(const std::vector<EditorEmitterLightOverride> &emitters);
std::string MergeEmitterLightsYaml(const std::string &yamlText,
                                   const std::vector<EditorEmitterLightOverride> &emitters);

// One touched material, as the panel left it.
struct EditorMaterialEntry
{
    std::string name;
    EditorMaterialParams params;
    bool clearDefaultEmissive = false;
    bool clearDefaultEmissiveEnabled = false;
    bool clearDefaultNormals = false;
    bool clearDefaultHeight = false;
    bool clearDefaultGloss = false;
    bool clearDefaultGlossEnabled = false;
    bool clearDefaultMirror = false;
};

// The target qray.materials.yaml. The editor owns eleven of the file's keys and the file may
// carry thirty more it cannot express, plus comments and formatting, so an entry is merged key
// by key: the keys the editor owns are rewritten in canonical order and every other line of the
// entry is kept byte for byte. A name the target did not carry is appended.
class EditorMaterialsDocument
{
public:
    // Reads the target. A missing file is not an error - the writer then emits the header and
    // the qray_materials: key - but an unreadable one is reported through `error`.
    bool Load(const std::string &path, std::string &error);
    bool LoadFromText(std::string text);

    bool Exists() const { return m_exists; }
    const std::string &Text() const { return m_text; }
    std::vector<std::string> MaterialNames() const;
    bool HasMaterial(const std::string &name) const;
    bool HasMaterialWithPrefix(const std::string &prefix) const;
    // Reads the keys the editor owns out of `name`'s entry. Keys the entry does not carry leave
    // the matching field of `params` untouched.
    bool ReadMaterial(const std::string &name, EditorMaterialParams &params) const;

    // The merged text. Entries are matched case-insensitively, the way the loader resolves them.
    std::string WriteMerged(const std::vector<EditorMaterialEntry> &entries) const;

private:
    void RebuildNameIndex();
    size_t FindEntry(const std::string &name) const;

    std::string m_text;
    std::vector<std::string> m_sortedNames;
    bool m_exists = false;
};

// The target qray.lights.yaml, which `RT_CustomLights_ChangeMap` reads: a mapping of level names,
// each a section holding the level's `fog:`, its `lights:` and the game's own `sky:` settings.
// The editor owns all three - the section's other keys and every other level's section are kept
// byte for byte, so a file the game's editor also writes survives a session. The fog block is
// fully rewritten, the sky block keeps whatever it holds that is not one of its twenty-five keys,
// and a light entry keeps the keys the editor cannot express, which is what preserves an entry's
// `offset:`.
class EditorLevelDocument
{
public:
    bool Load(const std::string &path, std::string &error);
    bool LoadFromText(std::string text);

    bool Exists() const { return m_exists; }
    const std::string &Text() const { return m_text; }

    // What a level's section holds. `present` tells a section the file does not carry from one it
    // carries without fog or without lights, which is what a discard needs: without a section the
    // editor's own state is the only one there is.
    struct ReadResult
    {
        bool present = false;
        bool hasFog = false;
        bool hasLights = false;
        // The level carries a `sky:` block: that is what opens the game's editor in
        // level scope rather than in global scope.
        bool hasSky = false;
        bool hasEffects = false;
        EditorLevelSky sky;
        EditorLevelFog fog;
        std::vector<EditorLevelLight> lights;
        std::vector<EditorLevelEffect> effects;
    };

    ReadResult ReadLevel(const std::string &level) const;
    std::vector<EditorEmitterLightOverride> ReadEmitterLights() const;

    // The merged text. The section's `sky:`, `fog:`, `lights:` and `effects:` blocks are replaced
    // where they stand and appended to a section that does not carry them yet; a level the file did
    // not carry at all gets its section appended at the end.
    std::string WriteMerged(const std::string &level, const EditorLevelSky &sky,
                            const EditorLevelFog &fog,
                            const std::vector<EditorLevelLight> &lights,
                            bool includeEmptyLights = false,
                            const std::vector<EditorLevelEffect> &effects = {},
                            bool includeEmptyEffects = false) const;

private:
    std::string m_text;
    bool m_exists = false;
};

// Writes through `<path>.tmp` and moves it over the target, so a failure leaves the previous
// generation intact instead of a truncated file.
bool WriteEditorFile(const std::string &path, const std::string &text, std::string &error);
bool CopyEditorFile(const std::string &from, const std::string &to, std::string &error);
