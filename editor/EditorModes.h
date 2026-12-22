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

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <string_view>

// Top-level standalone editor workspace modes.
enum class EditorWorkspaceMode : uint8_t
{
    Material = 0,
    Light = 1,
    Effects = 2,
    Physics = 3,
    Decorations = 4,
    Overlays = 5,
};

// Tab indices inside the Material Editor workspace mode.
enum class EditorMaterialTab : int32_t
{
    Materials = 0,
    Models = 1,
    Entities = 2,
    Liquids = 3,
    System = 4,
    Count = 5,
};

inline constexpr const char *kEditorMaterialTabLabels[static_cast<size_t>(EditorMaterialTab::Count)] = {
    "Materials",
    "Models",
    "Surfaces & Groups",
    "Liquids",
    "System",
};

// Tab indices inside the Light Editor workspace mode.
enum class EditorLightTab : int32_t
{
    Entity = 0,
    Custom = 1,
    Global = 2,
    SkySun = 3,
    CloudsFog = 4,
    LocalGi = 5,
    System = 6,
    Count = 7,
};

inline constexpr const char *kEditorLightTabLabels[static_cast<size_t>(EditorLightTab::Count)] = {
    "Entity",
    "Custom",
    "Global",
    "Sky & Sun",
    "Clouds & Fog",
    "Local GI",
    "System",
};

constexpr bool IsEditorLightSelectionTab(int32_t tab)
{
    return tab == static_cast<int32_t>(EditorLightTab::Entity) ||
           tab == static_cast<int32_t>(EditorLightTab::Custom);
}

constexpr bool IsEditorLightLocalGiTab(int32_t tab)
{
    return tab == static_cast<int32_t>(EditorLightTab::LocalGi);
}

// Unified tab indices inside the Effects & VFX workspace mode.
enum class EditorEffectsTab : int32_t
{
    Volumes = 0,
    Entities = 1,
    Emitters = 2,
    Fields = 3,
    Bursts = 4,
    PostFx = 5,
    Count = 6,
};

inline constexpr const char *kEditorEffectsTabLabels[static_cast<size_t>(EditorEffectsTab::Count)] = {
    "Volumes",
    "Entity",
    "Emitter",
    "Fields",
    "Bursts",
    "Post-FX",
};

constexpr bool IsEditorEffectsVolumeTab(int32_t tab)
{
    return tab == static_cast<int32_t>(EditorEffectsTab::Volumes);
}

constexpr bool IsEditorEffectsEntityTab(int32_t tab)
{
    return tab == static_cast<int32_t>(EditorEffectsTab::Entities);
}

constexpr bool IsEditorEffectsParticleTab(int32_t tab)
{
    return tab == static_cast<int32_t>(EditorEffectsTab::Emitters) ||
           tab == static_cast<int32_t>(EditorEffectsTab::Fields) ||
           tab == static_cast<int32_t>(EditorEffectsTab::Bursts);
}

constexpr bool HasEditorEffectsViewportOverlays(int32_t tab)
{
    return IsEditorEffectsVolumeTab(tab) || IsEditorEffectsEntityTab(tab) ||
           IsEditorEffectsParticleTab(tab);
}

// Tab indices inside the Decals & Overlays workspace mode.
enum class EditorOverlaysTab : int32_t
{
    Level = 0,
    Authored = 1,
    Count = 2,
};

inline constexpr const char *kEditorOverlaysTabLabels[static_cast<size_t>(EditorOverlaysTab::Count)] = {
    "Level Overlays",
    "Authored Decals",
};

// Target mode and tab resolved from the CLI `--tab` argument.
struct EditorInitialTabResolution
{
    EditorWorkspaceMode mode = EditorWorkspaceMode::Material;
    int32_t tabIndex = 0;
    bool matched = false;
};

inline bool EditorAsciiEqualsIgnoreCase(std::string_view a, std::string_view b)
{
    if (a.size() != b.size())
    {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i)
    {
        const unsigned char ca = static_cast<unsigned char>(a[i]);
        const unsigned char cb = static_cast<unsigned char>(b[i]);
        if (std::tolower(ca) != std::tolower(cb))
        {
            return false;
        }
    }
    return true;
}

inline EditorInitialTabResolution ResolveEditorInitialTab(std::string_view tabName)
{
    struct InitialTabSpec
    {
        std::string_view name;
        EditorWorkspaceMode mode;
        int32_t tabIndex;
    };
    static constexpr InitialTabSpec kSpecs[] = {
        { "Entity", EditorWorkspaceMode::Light, static_cast<int32_t>(EditorLightTab::Entity) },
        { "Custom", EditorWorkspaceMode::Light, static_cast<int32_t>(EditorLightTab::Custom) },
        { "Global", EditorWorkspaceMode::Light, static_cast<int32_t>(EditorLightTab::Global) },
        { "Sky", EditorWorkspaceMode::Light, static_cast<int32_t>(EditorLightTab::SkySun) },
        { "Sun", EditorWorkspaceMode::Light, static_cast<int32_t>(EditorLightTab::SkySun) },
        { "SkySun", EditorWorkspaceMode::Light, static_cast<int32_t>(EditorLightTab::SkySun) },
        { "SkyAndSun", EditorWorkspaceMode::Light, static_cast<int32_t>(EditorLightTab::SkySun) },
        { "Cosmic", EditorWorkspaceMode::Light, static_cast<int32_t>(EditorLightTab::SkySun) },
        { "Clouds", EditorWorkspaceMode::Light, static_cast<int32_t>(EditorLightTab::CloudsFog) },
        { "CloudsFog", EditorWorkspaceMode::Light, static_cast<int32_t>(EditorLightTab::CloudsFog) },
        { "Volumetrics", EditorWorkspaceMode::Light, static_cast<int32_t>(EditorLightTab::CloudsFog) },
        { "Atmosphere", EditorWorkspaceMode::Light, static_cast<int32_t>(EditorLightTab::CloudsFog) },
        { "Fog", EditorWorkspaceMode::Light, static_cast<int32_t>(EditorLightTab::CloudsFog) },
        { "LocalGI", EditorWorkspaceMode::Light, static_cast<int32_t>(EditorLightTab::LocalGi) },
        { "LocalVolumes", EditorWorkspaceMode::Light, static_cast<int32_t>(EditorLightTab::LocalGi) },
        { "LightSystem", EditorWorkspaceMode::Light, static_cast<int32_t>(EditorLightTab::System) },
        { "Models", EditorWorkspaceMode::Material, static_cast<int32_t>(EditorMaterialTab::Models) },
        { "MDL", EditorWorkspaceMode::Material, static_cast<int32_t>(EditorMaterialTab::Models) },
        { "Entities", EditorWorkspaceMode::Material, static_cast<int32_t>(EditorMaterialTab::Entities) },
        { "Liquids", EditorWorkspaceMode::Material, static_cast<int32_t>(EditorMaterialTab::Liquids) },
        { "Water", EditorWorkspaceMode::Material, static_cast<int32_t>(EditorMaterialTab::Liquids) },
        { "Acid", EditorWorkspaceMode::Material, static_cast<int32_t>(EditorMaterialTab::Liquids) },
        { "System", EditorWorkspaceMode::Material, static_cast<int32_t>(EditorMaterialTab::System) },
        { "Render", EditorWorkspaceMode::Material, static_cast<int32_t>(EditorMaterialTab::System) },
        { "Effects", EditorWorkspaceMode::Effects, static_cast<int32_t>(EditorEffectsTab::Volumes) },
        { "Volumes", EditorWorkspaceMode::Effects, static_cast<int32_t>(EditorEffectsTab::Volumes) },
        { "EffectsEntities", EditorWorkspaceMode::Effects, static_cast<int32_t>(EditorEffectsTab::Entities) },
        { "EntityFx", EditorWorkspaceMode::Effects, static_cast<int32_t>(EditorEffectsTab::Entities) },
        { "EntityEffects", EditorWorkspaceMode::Effects, static_cast<int32_t>(EditorEffectsTab::Entities) },
        { "Projectiles", EditorWorkspaceMode::Effects, static_cast<int32_t>(EditorEffectsTab::Entities) },
        { "EventBindings", EditorWorkspaceMode::Effects, static_cast<int32_t>(EditorEffectsTab::Entities) },
        { "Emitters", EditorWorkspaceMode::Effects, static_cast<int32_t>(EditorEffectsTab::Emitters) },
        { "Fields", EditorWorkspaceMode::Effects, static_cast<int32_t>(EditorEffectsTab::Fields) },
        { "VectorFields", EditorWorkspaceMode::Effects, static_cast<int32_t>(EditorEffectsTab::Fields) },
        { "Bursts", EditorWorkspaceMode::Effects, static_cast<int32_t>(EditorEffectsTab::Bursts) },
        { "BurstTester", EditorWorkspaceMode::Effects, static_cast<int32_t>(EditorEffectsTab::Bursts) },
        { "Particles", EditorWorkspaceMode::Effects, static_cast<int32_t>(EditorEffectsTab::Bursts) },
        { "VFX", EditorWorkspaceMode::Effects, static_cast<int32_t>(EditorEffectsTab::Bursts) },
        { "EffectsGlobal", EditorWorkspaceMode::Effects, static_cast<int32_t>(EditorEffectsTab::PostFx) },
        { "PostFX", EditorWorkspaceMode::Effects, static_cast<int32_t>(EditorEffectsTab::PostFx) },
        { "Post-FX", EditorWorkspaceMode::Effects, static_cast<int32_t>(EditorEffectsTab::PostFx) },
        { "Physics", EditorWorkspaceMode::Physics, 0 },
        { "Dismember", EditorWorkspaceMode::Physics, 0 },
        { "Decorations", EditorWorkspaceMode::Decorations, 0 },
        { "Props", EditorWorkspaceMode::Decorations, 0 },
        { "ModelsLayer", EditorWorkspaceMode::Decorations, 0 },
        { "Decals", EditorWorkspaceMode::Overlays, static_cast<int32_t>(EditorOverlaysTab::Level) },
        { "Overlays", EditorWorkspaceMode::Overlays, static_cast<int32_t>(EditorOverlaysTab::Level) },
        { "DecalsAndOverlays", EditorWorkspaceMode::Overlays,
          static_cast<int32_t>(EditorOverlaysTab::Level) },
        { "AuthoredDecals", EditorWorkspaceMode::Overlays,
          static_cast<int32_t>(EditorOverlaysTab::Authored) },
    };

    for (const InitialTabSpec &spec : kSpecs)
    {
        if (EditorAsciiEqualsIgnoreCase(tabName, spec.name))
        {
            return EditorInitialTabResolution{ spec.mode, spec.tabIndex, true };
        }
    }
    return EditorInitialTabResolution{};
}

// Single-step action taken when Escape is pressed inside the standalone editor.
enum class EditorEscapeAction : uint8_t
{
    None = 0,
    CloseTopPopup,
    DismissModalPrompt,
    CloseOpenLevelDialog,
    CloseOpenModDialog,
    CloseAiTextureDialog,
    CloseDecorBrowseDialog,
    CloseTextureBrowser,
    DismissModeChooser,
    DismissEmptySceneChooser,
    CancelPlacement,
    CancelMarquee,
    CancelActiveDrag,
    CancelActiveTextInput,
    HideInspectorPanel,
};

// Snapshot of active editor UI layers consulted to dismiss the topmost window on Escape.
struct EditorEscapeState
{
    bool hasOpenPopup = false;
    bool hasModalPrompt = false;
    bool openLevelDialog = false;
    bool openModDialog = false;
    bool aiTextureDialog = false;
    bool decorBrowseDialog = false;
    bool textureBrowser = false;
    bool sceneLoaded = false;
    bool choosingMode = false;
    bool emptySceneChooserVisible = false;
    bool activePlacement = false;
    bool activeMarquee = false;
    bool activeDrag = false;
    bool wantsTextInput = false;
    bool showPanel = false;
};

// Resolves the topmost active window, popup, or interaction to dismiss on Escape without exiting.
constexpr EditorEscapeAction ResolveEditorEscapeAction(const EditorEscapeState &state)
{
    struct EscapeRule
    {
        bool active;
        EditorEscapeAction action;
    };
    const EscapeRule rules[] = {
        { state.hasOpenPopup, EditorEscapeAction::CloseTopPopup },
        { state.hasModalPrompt, EditorEscapeAction::DismissModalPrompt },
        { state.openLevelDialog, EditorEscapeAction::CloseOpenLevelDialog },
        { state.openModDialog, EditorEscapeAction::CloseOpenModDialog },
        { state.aiTextureDialog, EditorEscapeAction::CloseAiTextureDialog },
        { state.decorBrowseDialog, EditorEscapeAction::CloseDecorBrowseDialog },
        { state.textureBrowser, EditorEscapeAction::CloseTextureBrowser },
        { state.sceneLoaded && state.choosingMode, EditorEscapeAction::DismissModeChooser },
        { !state.sceneLoaded && state.emptySceneChooserVisible,
          EditorEscapeAction::DismissEmptySceneChooser },
        { state.activePlacement, EditorEscapeAction::CancelPlacement },
        { state.activeMarquee, EditorEscapeAction::CancelMarquee },
        { state.activeDrag, EditorEscapeAction::CancelActiveDrag },
        { state.wantsTextInput, EditorEscapeAction::CancelActiveTextInput },
        { state.showPanel, EditorEscapeAction::HideInspectorPanel },
    };
    for (const EscapeRule &rule : rules)
    {
        if (rule.active)
        {
            return rule.action;
        }
    }
    return EditorEscapeAction::None;
}
