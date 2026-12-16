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

#include "EditorApp.h"
#include "EditorGizmo.h"
#include "EditorGui.h"
#include "EditorLightSelection.h"
#include "EditorOverlayPipeline.h"
#include "EditorViewport.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace
{

constexpr float kOverlayGizmoClickEpsilon = 2.0f;

struct OverlayEditFlags
{
    bool changed = false;
    bool staticChanged = false;
    bool focusRequested = false;
};

struct LevelOverlayFilter
{
    int32_t categoryFilter = -1;
    const char *search = "";
    bool showHidden = true;
    bool modifiedOnly = false;
    int32_t statusFilter = 0;
    int32_t groupFilter = 0;
    int32_t colorFilter = 0;
};

struct LevelSelectionRefs
{
    int32_t &primary;
    std::vector<int32_t> &multi;
    int32_t &otherPrimary;
    std::vector<int32_t> &otherMulti;
};

struct AuthoredPlacementDefaults
{
    EditorOverlayCategory category = EditorOverlayCategory::Decal;
    EditorOverlayBlendMode blend = EditorOverlayBlendMode::Alpha;
    float width = 48.0f;
    float height = 48.0f;
    float normalOffset = 0.35f;
    bool clip = true;
    bool promote = false;
    std::string texture;
};

struct OverlayViewportDrawOpts
{
    bool showBounds = true;
    int32_t catFilter = -1;
    int32_t hoverOverlay = -1;
    size_t mapCount = 0;
};

struct DecalPlacementRay
{
    const EditorFacePick *facePick = nullptr;
    const float *camPos = nullptr;
    const float *direction = nullptr;
    const float *camRight = nullptr;
};

std::string OvLower(std::string_view text)
{
    std::string out(text);
    for (char &c : out)
    {
        c = char(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

bool OvContainsIgnoreCase(std::string_view haystack, const char *needle)
{
    if (needle == nullptr || needle[0] == '\0')
    {
        return true;
    }
    return OvLower(haystack).find(OvLower(needle)) != std::string::npos;
}

bool ContainsIdx(const std::vector<int32_t> &indices, int32_t target)
{
    return std::find(indices.begin(), indices.end(), target) != indices.end();
}

void ApplyListClickSelection(std::vector<int32_t> &list, int32_t &primary, int32_t idx,
                             bool additive)
{
    if (!additive)
    {
        list.clear();
        list.push_back(idx);
        primary = idx;
        return;
    }

    const auto it = std::find(list.begin(), list.end(), idx);
    if (it != list.end())
    {
        list.erase(it);
        primary = list.empty() ? -1 : list.back();
    }
    else
    {
        list.push_back(idx);
        primary = idx;
    }
}

std::string UniqueAuthoredDecalName(const std::vector<EditorAuthoredDecal> &decals,
                                    const std::string &texPath)
{
    std::string stem = std::filesystem::path(texPath).stem().string();
    if (stem.empty())
    {
        stem = "decal";
    }
    for (int idx = 1; idx < 10000; idx++)
    {
        const std::string candidate = stem + "_" + std::to_string(idx);
        const bool exists = std::any_of(decals.begin(), decals.end(),
                                        [&](const EditorAuthoredDecal &d) {
                                            return d.name == candidate;
                                        });
        if (!exists)
        {
            return candidate;
        }
    }
    return stem;
}

EditorGizmoBasis BuildAuthoredDecalGizmoBasis(const EditorAuthoredDecal &decal)
{
    EditorGizmoBasis basis;
    std::copy_n(decal.origin, 3, basis.origin);
    BuildEditorAuthoredDecalBasis(decal.normal, decal.tangent, decal.rotationDeg, basis.axes[0],
                                  basis.axes[1], basis.axes[2]);
    return basis;
}

bool AnyPromotedMapOverlayInScene(const EditorScene &scene, const EditorOverlayLevelState &state,
                                  const EditorMaterialTable &materials, size_t mapCount)
{
    for (const EditorOverlayInstanceOverride &ov : state.overrides)
    {
        if (ov.promoteToTraced)
        {
            return true;
        }
    }
    for (size_t i = 0; i < mapCount; i++)
    {
        const int32_t idx = materials.IndexOf(scene.overlaySurfaces[i].shaderName);
        if (idx >= 0 && EditorMaterialPromotesOverlayToTraced(materials.At(size_t(idx))))
        {
            return true;
        }
    }
    return false;
}

bool MatchesLevelOverlayStatusGroupFilter(const EditorOverlayLevelState &state,
                                         const EditorResolvedOverlayState &resolved,
                                         const LevelOverlayFilter &filter)
{
    if ((!filter.showHidden && !resolved.effectiveVisible) ||
        (filter.statusFilter == 1 && !resolved.effectiveVisible) ||
        (filter.statusFilter == 2 && resolved.effectiveVisible))
    {
        return false;
    }
    if (filter.groupFilter == 1 && !resolved.groupName.empty())
    {
        return false;
    }
    if (filter.groupFilter >= 2)
    {
        const size_t gIdx = size_t(filter.groupFilter - 2);
        if (gIdx >= state.groups.size() ||
            OvLower(resolved.groupName) != OvLower(state.groups[gIdx].name))
        {
            return false;
        }
    }
    return true;
}

bool MatchesLevelOverlayColorAndSearch(const EditorOverlaySurface &surf,
                                       const EditorResolvedOverlayState &resolved,
                                       const LevelOverlayFilter &filter)
{
    if (filter.colorFilter == 1 && !resolved.hasEffectiveColor)
    {
        return false;
    }
    if (filter.colorFilter >= 2 &&
        ClassifyEditorColorHue(resolved.effectiveColor) !=
            EditorColorHueBucket(filter.colorFilter - 1))
    {
        return false;
    }
    if (filter.search != nullptr && filter.search[0] != '\0')
    {
        return OvContainsIgnoreCase(surf.shaderName, filter.search) ||
               OvContainsIgnoreCase(surf.instanceKey, filter.search) ||
               OvContainsIgnoreCase(surf.instanceTag, filter.search) ||
               OvContainsIgnoreCase(resolved.groupName, filter.search);
    }
    return true;
}

bool MatchesLevelOverlayFilter(const EditorScene &scene, const EditorOverlayLevelState &state,
                               size_t index, int32_t matchedOv, const LevelOverlayFilter &filter)
{
    const EditorOverlaySurface &surf = scene.overlaySurfaces[index];
    const EditorResolvedOverlayState resolved =
        ResolveEditorOverlayInstanceState(scene, state, index, matchedOv);

    if (filter.categoryFilter >= 0 && int32_t(resolved.category) != filter.categoryFilter)
    {
        return false;
    }
    if (!MatchesLevelOverlayStatusGroupFilter(state, resolved, filter))
    {
        return false;
    }
    if (filter.modifiedOnly && matchedOv < 0)
    {
        return false;
    }
    return MatchesLevelOverlayColorAndSearch(surf, resolved, filter);
}

std::array<size_t, size_t(EditorOverlayCategory::Count)> ComputeLevelCategoryCounts(
    const EditorScene &scene, const EditorOverlayLevelState &state, size_t mapCount,
    const std::vector<int32_t> &overrideMap)
{
    std::array<size_t, size_t(EditorOverlayCategory::Count)> counts = {};
    for (size_t i = 0; i < mapCount; i++)
    {
        const int32_t matchedOv = (i < overrideMap.size()) ? overrideMap[i] : -1;
        const EditorResolvedOverlayState resolved =
            ResolveEditorOverlayInstanceState(scene, state, i, matchedOv);
        const size_t catIdx = size_t(resolved.category);
        if (catIdx < counts.size())
        {
            counts[catIdx]++;
        }
    }
    return counts;
}

std::string FormatOverlayTags(const EditorResolvedOverlayState &resolved, bool modified)
{
    std::string tags;
    if (resolved.visibility == EditorOverlayVisibility::Deleted)
    {
        tags += "[D]";
    }
    else if (!resolved.enabled)
    {
        tags += "[Off]";
    }
    else if (!resolved.effectiveVisible)
    {
        tags += "[H]";
    }
    else if (resolved.visibility == EditorOverlayVisibility::Visible)
    {
        tags += "[V]";
    }
    if (!resolved.groupName.empty())
    {
        tags += "[" + resolved.groupName + "]";
    }
    if (resolved.hasEffectiveColor)
    {
        tags += "[Clr]";
    }
    if (resolved.promoteToTraced)
    {
        tags += "[PBR]";
    }
    if (modified && tags.empty())
    {
        tags += "[*]";
    }
    return tags;
}

std::string FormatOverlayRgbHex(const float rgb[3])
{
    const uint32_t r = uint32_t(std::clamp(std::lround(rgb[0] * 255.0f), 0l, 255l));
    const uint32_t g = uint32_t(std::clamp(std::lround(rgb[1] * 255.0f), 0l, 255l));
    const uint32_t b = uint32_t(std::clamp(std::lround(rgb[2] * 255.0f), 0l, 255l));
    char buf[16] = {};
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X", r, g, b);
    return buf;
}

bool DrawOverlayGroupComboRow(const EditorOverlayLevelState &state, std::string &groupName,
                              bool dirty, bool &resetOut)
{
    std::vector<std::string> items = { "<None>" };
    int32_t sel = 0;
    for (size_t i = 0; i < state.groups.size(); i++)
    {
        items.push_back(state.groups[i].name);
        if (!groupName.empty() && OvLower(groupName) == OvLower(state.groups[i].name))
        {
            sel = int32_t(i) + 1;
        }
    }
    EditorGuiComboModel model{
        int32_t(items.size()),
        [&items](int32_t idx) { return items[size_t(idx)].c_str(); },
    };
    const bool changed = EditorGuiComboFiltered("overlay.group", &sel, model,
                                                { dirty, true, nullptr, nullptr, &resetOut });
    if (resetOut)
    {
        groupName.clear();
        return true;
    }
    if (changed)
    {
        groupName =
            (sel > 0 && size_t(sel - 1) < state.groups.size()) ? state.groups[size_t(sel - 1)].name
                                                               : std::string();
    }
    return changed;
}

const char *const *OverlayColorFilterItems()
{
    static constexpr const char *kItems[7] = {
        "Color: Any",
        "Has Tint / Host Color",
        "Neutral / White",
        "Warm (Red/Orange)",
        "Yellow / Green",
        "Cool (Cyan/Blue)",
        "Purple / Pink",
    };
    return kItems;
}

bool DrawOverlayVisibilityRow(EditorOverlayVisibility &vis, bool dirty, bool &resetOut)
{
    static constexpr const char *kVisLabels[] = {
        "Auto (Preset)",
        "Visible (Force)",
        "Hidden",
        "Deleted",
    };
    int32_t sel = int32_t(vis);
    const bool changed = EditorGuiCombo("overlay.visibility", &sel, kVisLabels, 4,
                                        { dirty, true, nullptr, nullptr, &resetOut });
    if (changed)
    {
        vis = EditorOverlayVisibility(std::clamp(sel, 0, 3));
    }
    return changed;
}

bool DrawOverlayCategoryComboRow(const char *id, EditorOverlayCategory &cat, bool dirty,
                                 bool &resetOut)
{
    static constexpr const char *kCatLabels[] = {
        "Decal",
        "Signage / Text",
        "Fake Shadow",
        "Fake Light Flare",
        "Sprite / FX",
    };
    int32_t sel = int32_t(cat);
    const bool changed = EditorGuiCombo(id, &sel, kCatLabels, 5,
                                        { dirty, true, nullptr, nullptr, &resetOut });
    if (changed)
    {
        cat = EditorOverlayCategory(std::clamp(sel, 0, 4));
    }
    return changed;
}

bool DrawOverlayBlendComboRow(EditorOverlayBlendMode &mode, bool includeInherit, bool dirty,
                              bool &resetOut)
{
    static constexpr const char *kAllModes[] = {
        "Inherit Shader",
        "Alpha Blend",
        "Darken / Multiply",
        "Additive Glow",
        "Alpha Cutout",
        "Black Matte (Alpha)",
        "White Matte (Alpha)",
        "Screen",
    };
    if (includeInherit)
    {
        int32_t sel = int32_t(mode);
        const bool changed = EditorGuiCombo("overlay.blend_mode", &sel, kAllModes, 8,
                                            { dirty, true, nullptr, nullptr, &resetOut });
        if (changed)
        {
            mode = EditorOverlayBlendMode(std::clamp(sel, 0, 7));
        }
        return changed;
    }

    int32_t sel = std::max(0, int32_t(mode) - 1);
    const bool changed = EditorGuiCombo("overlay.blend_mode", &sel, kAllModes + 1, 7,
                                        { dirty, true, nullptr, nullptr, &resetOut });
    if (changed)
    {
        mode = EditorOverlayBlendMode(std::clamp(sel + 1, 1, 7));
    }
    return changed;
}

void DrawCategoryFilterButtons(size_t mapCount,
                               const std::array<size_t, size_t(EditorOverlayCategory::Count)> &counts,
                               int32_t &categoryFilter)
{
    struct ChipDef
    {
        int32_t filterVal;
        const char *shortLabel;
    };
    static constexpr ChipDef kChips[] = {
        { -1, "All" },
        { int32_t(EditorOverlayCategory::Decal), "Decals" },
        { int32_t(EditorOverlayCategory::Signage), "Signage" },
        { int32_t(EditorOverlayCategory::FakeShadow), "Shadows" },
        { int32_t(EditorOverlayCategory::FakeFlare), "Flares" },
        { int32_t(EditorOverlayCategory::SpriteFx), "FX" },
    };

    const float avail = ImGui::GetContentRegionAvail().x;
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    float lineUsed = 0.0f;
    for (size_t c = 0; c < std::size(kChips); c++)
    {
        const ChipDef &chip = kChips[c];
        const size_t n = (chip.filterVal < 0) ? mapCount : counts[size_t(chip.filterVal)];
        const std::string label = std::string(chip.shortLabel) + " (" + std::to_string(n) + ")";
        const float w = EditorGuiFitButtonWidth(label.c_str(), 44.0f);
        if (c > 0 && lineUsed + spacing + w <= avail)
        {
            ImGui::SameLine();
            lineUsed += spacing + w;
        }
        else
        {
            lineUsed = w;
        }
        const bool active = (categoryFilter == chip.filterVal);
        if (active)
        {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.24f, 0.50f, 0.78f, 1.0f));
        }
        if (ImGui::Button(label.c_str(), ImVec2(w, 0.0f)))
        {
            categoryFilter = chip.filterVal;
        }
        if (active)
        {
            ImGui::PopStyleColor();
        }
    }
}

uint32_t ResolveMapOverlayOutlineColor(EditorOverlayCategory category, bool selected, bool hovered)
{
    if (selected)
    {
        return IM_COL32(255, 255, 255, 240);
    }
    if (hovered)
    {
        return IM_COL32(255, 224, 96, 230);
    }
    switch (category)
    {
    case EditorOverlayCategory::FakeShadow:
        return IM_COL32(190, 96, 255, 145);
    case EditorOverlayCategory::FakeFlare:
        return IM_COL32(255, 196, 80, 155);
    case EditorOverlayCategory::Signage:
        return IM_COL32(96, 215, 255, 145);
    case EditorOverlayCategory::SpriteFx:
        return IM_COL32(96, 240, 165, 145);
    default:
        return IM_COL32(120, 185, 255, 130);
    }
}

void DrawPlacementPromptBanner(ImDrawList *drawList, const std::string &texName, uint32_t width)
{
    if (drawList == nullptr)
    {
        return;
    }
    const float scale = EditorGuiScale();
    const std::string label =
        texName.empty() ? "Click a level surface to place decal (Esc cancels)"
                        : ("Click surface to place '" + texName + "' (Esc cancels)");
    const ImVec2 sz = ImGui::CalcTextSize(label.c_str());
    const float px = 0.5f * float(width) - sz.x * 0.5f;
    const float py = 36.0f * scale;
    drawList->AddRectFilled(ImVec2(px - 10.0f * scale, py - 5.0f * scale),
                            ImVec2(px + sz.x + 10.0f * scale, py + sz.y + 5.0f * scale),
                            IM_COL32(20, 24, 30, 210), 4.0f * scale);
    drawList->AddText(ImVec2(px, py), IM_COL32(255, 220, 110, 255), label.c_str());
}

void NormalizeAxisSafe(float v[3], const float fallback[3])
{
    const float lenSq = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
    if (lenSq > 1.0e-10f)
    {
        const float inv = 1.0f / std::sqrt(lenSq);
        v[0] *= inv;
        v[1] *= inv;
        v[2] *= inv;
    }
    else
    {
        std::copy_n(fallback, 3, v);
    }
}

void DrawRtPresetsSection(EditorOverlayLevelState &state, bool anyPromotedInScene,
                          OverlayEditFlags &flags)
{
    EditorGuiSectionHeader("RT Cleanup Presets");
    bool &hideShadow = state.hiddenCategories[size_t(EditorOverlayCategory::FakeShadow)];
    bool &hideFlare = state.hiddenCategories[size_t(EditorOverlayCategory::FakeFlare)];
    bool &hideSprite = state.hiddenCategories[size_t(EditorOverlayCategory::SpriteFx)];

    const char *toggleLabels[3] = {
        hideShadow ? "Restore Shadows" : "Hide Shadows",
        hideFlare ? "Restore Flares" : "Hide Flares",
        hideSprite ? "Restore FX" : "Hide FX",
    };
    const bool en3[3] = { true, true, true };
    const int32_t act = EditorGuiButtonRow(toggleLabels, en3, 3);
    if (act == 0)
    {
        hideShadow = !hideShadow;
        flags.changed = true;
        flags.staticChanged |= anyPromotedInScene;
    }
    else if (act == 1)
    {
        hideFlare = !hideFlare;
        flags.changed = true;
        flags.staticChanged |= anyPromotedInScene;
    }
    else if (act == 2)
    {
        hideSprite = !hideSprite;
        flags.changed = true;
        flags.staticChanged |= anyPromotedInScene;
    }

    const bool hasAnyChanges = !state.IsEmpty();
    const bool rtEn[2] = { !(hideShadow && hideFlare), hasAnyChanges };
    const char *rtLabels[2] = { "RT Clean (Hide Shadows+Flares)", "Restore All Overlays" };
    const int32_t rtAct = EditorGuiButtonRow(rtLabels, rtEn, 2);
    if (rtAct == 0)
    {
        hideShadow = true;
        hideFlare = true;
        flags.changed = true;
        flags.staticChanged |= anyPromotedInScene;
    }
    else if (rtAct == 1)
    {
        flags.staticChanged |= anyPromotedInScene;
        state.hiddenCategories.fill(false);
        state.overrides.clear();
        flags.changed = true;
    }
}

void ResolveMultiSelectTargets(int32_t primary, const std::vector<int32_t> &multi, size_t maxCount,
                               std::vector<int32_t> &outTargets)
{
    outTargets.clear();
    for (int32_t idx : multi)
    {
        if (idx >= 0 && size_t(idx) < maxCount && !ContainsIdx(outTargets, idx))
        {
            outTargets.push_back(idx);
        }
    }
    if (outTargets.empty() && primary >= 0 && size_t(primary) < maxCount)
    {
        outTargets.push_back(primary);
    }
}

void ApplyBatchMapOverlayVisibility(const EditorScene &scene, EditorOverlayLevelState &state,
                                    const std::vector<int32_t> &targets,
                                    EditorOverlayVisibility vis, bool &outStatic)
{
    for (int32_t idx : targets)
    {
        EditorOverlayInstanceOverride &ov =
            GetOrCreateEditorOverlayOverride(scene, state, size_t(idx));
        outStatic |= ov.promoteToTraced;
        ov.visibility = vis;
    }
    PruneIdentityOverlayOverrides(state);
}

void DrawFilteredOverlayInstanceList(const EditorScene &scene,
                                     const EditorOverlayLevelState &state,
                                     const std::vector<int32_t> &overrideMap,
                                     const std::vector<int32_t> &filtered,
                                     LevelSelectionRefs sel)
{
    const float listH = std::max(120.0f * EditorGuiScale(),
                                 std::min(220.0f * EditorGuiScale(),
                                          float(std::max<size_t>(4u, filtered.size())) *
                                              ImGui::GetTextLineHeightWithSpacing()));
    if (ImGui::BeginChild("##OverlayInstanceList", ImVec2(0.0f, listH), ImGuiChildFlags_Borders))
    {
        const bool additive = ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeyShift;
        for (int32_t idx : filtered)
        {
            const EditorOverlaySurface &surf = scene.overlaySurfaces[size_t(idx)];
            const int32_t matchedOv =
                (size_t(idx) < overrideMap.size()) ? overrideMap[size_t(idx)] : -1;
            const EditorResolvedOverlayState resolved =
                ResolveEditorOverlayInstanceState(scene, state, size_t(idx), matchedOv);
            const std::string tags = FormatOverlayTags(resolved, matchedOv >= 0);
            const std::string rowLabel =
                (tags.empty() ? "" : (tags + " ")) +
                std::string(EditorOverlayCategoryLabel(resolved.category)) + ": " +
                surf.shaderName + "##ov_" + std::to_string(idx);
            const bool isSel = (sel.primary == idx) || ContainsIdx(sel.multi, idx);
            if (ImGui::Selectable(rowLabel.c_str(), isSel))
            {
                ApplyListClickSelection(sel.multi, sel.primary, idx, additive);
                sel.otherPrimary = -1;
                sel.otherMulti.clear();
            }
        }
    }
    ImGui::EndChild();
}

void DrawSingleOverlayIdentityControls(const EditorScene &scene, EditorOverlayLevelState &state,
                                       int32_t idx, const EditorResolvedOverlayState &resolved,
                                       OverlayEditFlags &flags)
{
    const EditorOverlaySurface &surf = scene.overlaySurfaces[size_t(idx)];
    const bool hasOv = resolved.overrideIndex >= 0;
    ImGui::TextWrapped("%s", surf.shaderName.c_str());
    ImGui::TextDisabled("Key: %s%s", surf.instanceKey.c_str(),
                        surf.hasBounds ? "" : " | Bounds: (none)");

    EditorOverlayCategory cat = resolved.category;
    bool resetCat = false;
    const bool catDirty =
        hasOv && state.overrides[size_t(resolved.overrideIndex)].hasCategoryOverride;
    if (DrawOverlayCategoryComboRow("overlay.category", cat, catDirty, resetCat) || resetCat)
    {
        EditorOverlayInstanceOverride &ov =
            GetOrCreateEditorOverlayOverride(scene, state, size_t(idx));
        ov.hasCategoryOverride = !resetCat;
        if (!resetCat)
        {
            ov.categoryOverride = cat;
        }
        flags.changed = true;
    }

    EditorOverlayVisibility vis = resolved.visibility;
    bool resetVis = false;
    if (DrawOverlayVisibilityRow(vis, vis != EditorOverlayVisibility::Inherit, resetVis) || resetVis)
    {
        EditorOverlayInstanceOverride &ov =
            GetOrCreateEditorOverlayOverride(scene, state, size_t(idx));
        ov.visibility = resetVis ? EditorOverlayVisibility::Inherit : vis;
        flags.staticChanged |= ov.promoteToTraced;
        flags.changed = true;
    }
}

void DrawSingleOverlayBlendAndOffsetControls(const EditorScene &scene,
                                             EditorOverlayLevelState &state, int32_t idx,
                                             const EditorResolvedOverlayState &resolved,
                                             OverlayEditFlags &flags)
{
    EditorOverlayBlendMode blend = resolved.blendMode;
    bool resetBlend = false;
    if (DrawOverlayBlendComboRow(blend, true, blend != EditorOverlayBlendMode::Inherit,
                                 resetBlend) ||
        resetBlend)
    {
        EditorOverlayInstanceOverride &ov =
            GetOrCreateEditorOverlayOverride(scene, state, size_t(idx));
        ov.blendMode = resetBlend ? EditorOverlayBlendMode::Inherit : blend;
        flags.staticChanged |= ov.promoteToTraced;
        flags.changed = true;
    }

    float normOffset = resolved.normalOffset;
    bool resetOffset = false;
    if (EditorGuiSliderFloat("overlay.normal_offset", &normOffset, -4.0f, 8.0f,
                             { std::fabs(normOffset) > 1.0e-4f, true, nullptr, "%.2f u",
                               &resetOffset }) ||
        resetOffset)
    {
        EditorOverlayInstanceOverride &ov =
            GetOrCreateEditorOverlayOverride(scene, state, size_t(idx));
        ov.normalOffset = resetOffset ? 0.0f : std::clamp(normOffset, -4.0f, 8.0f);
        flags.staticChanged |= ov.promoteToTraced;
        flags.changed = true;
    }
}

void DrawSingleOverlayPromoteAndActions(const EditorScene &scene, EditorOverlayLevelState &state,
                                        int32_t idx, const EditorResolvedOverlayState &resolved,
                                        OverlayEditFlags &flags)
{
    const EditorOverlaySurface &surf = scene.overlaySurfaces[size_t(idx)];
    const bool hasOv = resolved.overrideIndex >= 0;

    bool promote = resolved.promoteToTraced;
    bool resetPromote = false;
    if (EditorGuiCheckbox("overlay.promote_traced", &promote,
                          { promote, !surf.tracedBase, nullptr, nullptr, &resetPromote }) ||
        resetPromote)
    {
        EditorOverlayInstanceOverride &ov =
            GetOrCreateEditorOverlayOverride(scene, state, size_t(idx));
        ov.promoteToTraced = resetPromote ? false : promote;
        flags.staticChanged = true;
        flags.changed = true;
    }

    const bool btnEn[2] = { hasOv, surf.hasBounds };
    const char *btnLabels[2] = { "Restore Instance", "Focus (F)" };
    const int32_t act = EditorGuiButtonRow(btnLabels, btnEn, 2);
    if (act == 0 && hasOv)
    {
        flags.staticChanged |= state.overrides[size_t(resolved.overrideIndex)].promoteToTraced;
        state.overrides.erase(state.overrides.begin() + resolved.overrideIndex);
        flags.changed = true;
    }
    else if (act == 1)
    {
        flags.focusRequested = true;
    }
}

void DrawSingleOverlayDisplayControls(const EditorScene &scene, EditorOverlayLevelState &state,
                                      int32_t idx, const EditorResolvedOverlayState &resolved,
                                      OverlayEditFlags &flags)
{
    float opacity = resolved.opacity;
    bool resetOpacity = false;
    if (EditorGuiSliderFloat("overlay.opacity", &opacity, 0.0f, 1.0f,
                             { std::fabs(opacity - 1.0f) > 1.0e-4f, true, nullptr, "%.2f",
                               &resetOpacity }) ||
        resetOpacity)
    {
        EditorOverlayInstanceOverride &ov =
            GetOrCreateEditorOverlayOverride(scene, state, size_t(idx));
        ov.opacity = resetOpacity ? 1.0f : std::clamp(opacity, 0.0f, 1.0f);
        flags.staticChanged |= ov.promoteToTraced;
        flags.changed = true;
    }

    DrawSingleOverlayBlendAndOffsetControls(scene, state, idx, resolved, flags);
    DrawSingleOverlayPromoteAndActions(scene, state, idx, resolved, flags);
}

void DrawSingleOverlayColorControl(const EditorScene &scene, EditorOverlayLevelState &state,
                                   int32_t idx, const EditorResolvedOverlayState &resolved,
                                   OverlayEditFlags &flags)
{
    const EditorOverlaySurface &surf = scene.overlaySurfaces[size_t(idx)];
    const bool hasOv = resolved.overrideIndex >= 0;

    if (surf.hasInstanceColor)
    {
        const ImVec4 hc(surf.instanceColor[0], surf.instanceColor[1], surf.instanceColor[2], 1.0f);
        ImGui::ColorButton("##HostOvCol", hc, ImGuiColorEditFlags_NoTooltip,
                           ImVec2(14.0f * EditorGuiScale(), 14.0f * EditorGuiScale()));
        ImGui::SameLine();
        ImGui::TextDisabled("Host Color %s", FormatOverlayRgbHex(surf.instanceColor).c_str());
    }

    const bool hasCustomCol = hasOv && state.overrides[size_t(resolved.overrideIndex)].hasColor;
    float colBuf[3] = { resolved.effectiveColor[0], resolved.effectiveColor[1],
                        resolved.effectiveColor[2] };
    bool resetCol = false;
    if (EditorGuiColorRow("overlay.tint_color", colBuf,
                          { hasCustomCol, true, nullptr, nullptr,
                            hasCustomCol ? &resetCol : nullptr }) ||
        resetCol)
    {
        EditorOverlayInstanceOverride &ov =
            GetOrCreateEditorOverlayOverride(scene, state, size_t(idx));
        if (resetCol)
        {
            ov.hasColor = false;
            std::fill_n(ov.color, 3, 1.0f);
        }
        else
        {
            ov.hasColor = true;
            std::copy_n(colBuf, 3, ov.color);
        }
        flags.staticChanged |= ov.promoteToTraced;
        flags.changed = true;
    }
}

void DrawSingleOverlayEmissiveControls(const EditorScene &scene, EditorOverlayLevelState &state,
                                       int32_t idx, const EditorResolvedOverlayState &resolved,
                                       OverlayEditFlags &flags)
{
    const bool hasOv = resolved.overrideIndex >= 0;
    bool allowEmit =
        hasOv ? state.overrides[size_t(resolved.overrideIndex)].allowEmissive : true;
    bool resetAllowEmit = false;
    if (EditorGuiCheckbox("overlay.allow_emissive", &allowEmit,
                          { !allowEmit, true, nullptr, nullptr, &resetAllowEmit }) ||
        resetAllowEmit)
    {
        EditorOverlayInstanceOverride &ov =
            GetOrCreateEditorOverlayOverride(scene, state, size_t(idx));
        ov.allowEmissive = resetAllowEmit ? true : allowEmit;
        flags.staticChanged |= ov.promoteToTraced;
        flags.changed = true;
    }

    float emitScale =
        hasOv ? state.overrides[size_t(resolved.overrideIndex)].emissiveScale : 1.0f;
    bool resetEmitScale = false;
    if (EditorGuiSliderFloat("overlay.emissive_scale", &emitScale, 0.0f, 8.0f,
                             { std::fabs(emitScale - 1.0f) > 1.0e-4f, true, nullptr, "%.2fx",
                               &resetEmitScale }) ||
        resetEmitScale)
    {
        EditorOverlayInstanceOverride &ov =
            GetOrCreateEditorOverlayOverride(scene, state, size_t(idx));
        ov.emissiveScale = resetEmitScale ? 1.0f : std::clamp(emitScale, 0.0f, 8.0f);
        flags.staticChanged |= ov.promoteToTraced;
        flags.changed = true;
    }
}

void DrawSingleOverlayColorAndGroupRows(const EditorScene &scene, EditorOverlayLevelState &state,
                                         int32_t idx, const EditorResolvedOverlayState &resolved,
                                         OverlayEditFlags &flags)
{
    bool instEnabled = resolved.enabled;
    bool resetEn = false;
    if (EditorGuiCheckbox("overlay.instance_enabled", &instEnabled,
                          { !instEnabled, true, nullptr, nullptr, &resetEn }) ||
        resetEn)
    {
        EditorOverlayInstanceOverride &ov =
            GetOrCreateEditorOverlayOverride(scene, state, size_t(idx));
        ov.enabled = resetEn ? true : instEnabled;
        flags.staticChanged |= ov.promoteToTraced;
        flags.changed = true;
    }

    std::string grp = resolved.groupName;
    bool resetGrp = false;
    if (DrawOverlayGroupComboRow(state, grp, !grp.empty(), resetGrp) || resetGrp)
    {
        EditorOverlayInstanceOverride &ov =
            GetOrCreateEditorOverlayOverride(scene, state, size_t(idx));
        ov.group = resetGrp ? std::string() : grp;
        flags.staticChanged |= ov.promoteToTraced;
        flags.changed = true;
    }

    DrawSingleOverlayColorControl(scene, state, idx, resolved, flags);
    DrawSingleOverlayEmissiveControls(scene, state, idx, resolved, flags);
}

void DrawSingleMapOverlayInspector(const EditorScene &scene, EditorOverlayLevelState &state,
                                   int32_t idx, OverlayEditFlags &flags)
{
    const EditorResolvedOverlayState resolved =
        ResolveEditorOverlayInstanceState(scene, state, size_t(idx));
    EditorGuiSectionHeader("Selected Instance");
    DrawSingleOverlayIdentityControls(scene, state, idx, resolved, flags);
    DrawSingleOverlayColorAndGroupRows(scene, state, idx, resolved, flags);
    DrawSingleOverlayDisplayControls(scene, state, idx, resolved, flags);
    PruneIdentityOverlayOverrides(state);
}

void DrawMultiOverlayDisplayControls(const EditorScene &scene, EditorOverlayLevelState &state,
                                     const std::vector<int32_t> &targets, OverlayEditFlags &flags)
{
    const EditorResolvedOverlayState firstRes =
        ResolveEditorOverlayInstanceState(scene, state, size_t(targets.front()));

    float opacity = firstRes.opacity;
    bool resetOpacity = false;
    if (EditorGuiSliderFloat("overlay.opacity", &opacity, 0.0f, 1.0f,
                             { false, true, nullptr, "%.2f", &resetOpacity }) ||
        resetOpacity)
    {
        const float val = resetOpacity ? 1.0f : std::clamp(opacity, 0.0f, 1.0f);
        for (int32_t idx : targets)
        {
            EditorOverlayInstanceOverride &ov =
                GetOrCreateEditorOverlayOverride(scene, state, size_t(idx));
            ov.opacity = val;
            flags.staticChanged |= ov.promoteToTraced;
        }
        flags.changed = true;
    }

    EditorOverlayBlendMode blend = firstRes.blendMode;
    bool resetBlend = false;
    if (DrawOverlayBlendComboRow(blend, true, false, resetBlend) || resetBlend)
    {
        const EditorOverlayBlendMode val = resetBlend ? EditorOverlayBlendMode::Inherit : blend;
        for (int32_t idx : targets)
        {
            EditorOverlayInstanceOverride &ov =
                GetOrCreateEditorOverlayOverride(scene, state, size_t(idx));
            ov.blendMode = val;
            flags.staticChanged |= ov.promoteToTraced;
        }
        flags.changed = true;
    }

    float normOffset = firstRes.normalOffset;
    bool resetOffset = false;
    if (EditorGuiSliderFloat("overlay.normal_offset", &normOffset, -4.0f, 8.0f,
                             { false, true, nullptr, "%.2f u", &resetOffset }) ||
        resetOffset)
    {
        const float val = resetOffset ? 0.0f : std::clamp(normOffset, -4.0f, 8.0f);
        for (int32_t idx : targets)
        {
            EditorOverlayInstanceOverride &ov =
                GetOrCreateEditorOverlayOverride(scene, state, size_t(idx));
            ov.normalOffset = val;
            flags.staticChanged |= ov.promoteToTraced;
        }
        flags.changed = true;
    }
}

void DrawMultiOverlayActions(const EditorScene &scene, EditorOverlayLevelState &state,
                             const std::vector<int32_t> &targets, OverlayEditFlags &flags)
{
    const EditorOverlaySurface &firstSurf = scene.overlaySurfaces[size_t(targets.front())];
    const EditorResolvedOverlayState firstRes =
        ResolveEditorOverlayInstanceState(scene, state, size_t(targets.front()));

    bool promote = firstRes.promoteToTraced;
    bool resetPromote = false;
    if (EditorGuiCheckbox("overlay.promote_traced", &promote,
                          { false, !firstSurf.tracedBase, nullptr, nullptr, &resetPromote }) ||
        resetPromote)
    {
        const bool val = resetPromote ? false : promote;
        for (int32_t idx : targets)
        {
            if (!scene.overlaySurfaces[size_t(idx)].tracedBase)
            {
                GetOrCreateEditorOverlayOverride(scene, state, size_t(idx)).promoteToTraced = val;
                flags.staticChanged = true;
            }
        }
        flags.changed = true;
    }

    const bool en[2] = { true, true };
    const char *labels[2] = { "Delete Selected", "Restore Selected" };
    const int32_t act = EditorGuiButtonRow(labels, en, 2);
    if (act == 0)
    {
        ApplyBatchMapOverlayVisibility(scene, state, targets, EditorOverlayVisibility::Deleted,
                                       flags.staticChanged);
        flags.changed = true;
    }
    else if (act == 1)
    {
        ApplyBatchMapOverlayVisibility(scene, state, targets, EditorOverlayVisibility::Inherit,
                                       flags.staticChanged);
        flags.changed = true;
    }
}

void DrawMultiOverlayGroupAndEnabledControls(const EditorScene &scene,
                                              EditorOverlayLevelState &state,
                                              const std::vector<int32_t> &targets,
                                              const EditorResolvedOverlayState &firstRes,
                                              OverlayEditFlags &flags)
{
    bool instEn = firstRes.enabled;
    bool resetEn = false;
    if (EditorGuiCheckbox("overlay.instance_enabled", &instEn,
                          { false, true, nullptr, nullptr, &resetEn }) ||
        resetEn)
    {
        const bool val = resetEn ? true : instEn;
        for (int32_t idx : targets)
        {
            EditorOverlayInstanceOverride &ov =
                GetOrCreateEditorOverlayOverride(scene, state, size_t(idx));
            ov.enabled = val;
            flags.staticChanged |= ov.promoteToTraced;
        }
        flags.changed = true;
    }

    std::string grp = firstRes.groupName;
    bool resetGrp = false;
    if (DrawOverlayGroupComboRow(state, grp, false, resetGrp) || resetGrp)
    {
        const std::string chosen = resetGrp ? std::string() : grp;
        for (int32_t idx : targets)
        {
            EditorOverlayInstanceOverride &ov =
                GetOrCreateEditorOverlayOverride(scene, state, size_t(idx));
            ov.group = chosen;
            flags.staticChanged |= ov.promoteToTraced;
        }
        flags.changed = true;
    }
}

void DrawMultiOverlayEmissiveControls(const EditorScene &scene, EditorOverlayLevelState &state,
                                      const std::vector<int32_t> &targets,
                                      const EditorResolvedOverlayState &firstRes,
                                      OverlayEditFlags &flags)
{
    bool allowEmit = firstRes.effectiveAllowEmissive;
    bool resetEmit = false;
    if (EditorGuiCheckbox("overlay.allow_emissive", &allowEmit,
                          { false, true, nullptr, nullptr, &resetEmit }) ||
        resetEmit)
    {
        const bool val = resetEmit ? true : allowEmit;
        for (int32_t idx : targets)
        {
            EditorOverlayInstanceOverride &ov =
                GetOrCreateEditorOverlayOverride(scene, state, size_t(idx));
            ov.allowEmissive = val;
            flags.staticChanged |= ov.promoteToTraced;
        }
        flags.changed = true;
    }

    float emitScale = firstRes.effectiveEmissiveScale;
    bool resetScale = false;
    if (EditorGuiSliderFloat("overlay.emissive_scale", &emitScale, 0.0f, 8.0f,
                             { false, true, nullptr, "%.2fx", &resetScale }) ||
        resetScale)
    {
        const float val = resetScale ? 1.0f : std::clamp(emitScale, 0.0f, 8.0f);
        for (int32_t idx : targets)
        {
            EditorOverlayInstanceOverride &ov =
                GetOrCreateEditorOverlayOverride(scene, state, size_t(idx));
            ov.emissiveScale = val;
            flags.staticChanged |= ov.promoteToTraced;
        }
        flags.changed = true;
    }
}

void DrawMultiOverlayGroupAndColorControls(const EditorScene &scene,
                                            EditorOverlayLevelState &state,
                                            const std::vector<int32_t> &targets,
                                            const EditorResolvedOverlayState &firstRes,
                                            OverlayEditFlags &flags)
{
    DrawMultiOverlayGroupAndEnabledControls(scene, state, targets, firstRes, flags);

    float colBuf[3] = { firstRes.effectiveColor[0], firstRes.effectiveColor[1],
                        firstRes.effectiveColor[2] };
    bool resetCol = false;
    if (EditorGuiColorRow("overlay.tint_color", colBuf,
                          { false, true, nullptr, nullptr, &resetCol }) ||
        resetCol)
    {
        for (int32_t idx : targets)
        {
            EditorOverlayInstanceOverride &ov =
                GetOrCreateEditorOverlayOverride(scene, state, size_t(idx));
            if (resetCol)
            {
                ov.hasColor = false;
                std::fill_n(ov.color, 3, 1.0f);
            }
            else
            {
                ov.hasColor = true;
                std::copy_n(colBuf, 3, ov.color);
            }
            flags.staticChanged |= ov.promoteToTraced;
        }
        flags.changed = true;
    }

    DrawMultiOverlayEmissiveControls(scene, state, targets, firstRes, flags);
}

void DrawMultiMapOverlayInspector(const EditorScene &scene, EditorOverlayLevelState &state,
                                  const std::vector<int32_t> &targets, OverlayEditFlags &flags)
{
    EditorGuiSectionHeader("Selected Instances");
    ImGui::TextDisabled("%zu instances selected", targets.size());

    const EditorResolvedOverlayState firstRes =
        ResolveEditorOverlayInstanceState(scene, state, size_t(targets.front()));
    EditorOverlayVisibility vis = firstRes.visibility;
    bool resetVis = false;
    if (DrawOverlayVisibilityRow(vis, false, resetVis) || resetVis)
    {
        ApplyBatchMapOverlayVisibility(scene, state, targets,
                                       resetVis ? EditorOverlayVisibility::Inherit : vis,
                                       flags.staticChanged);
        flags.changed = true;
    }

    DrawMultiOverlayGroupAndColorControls(scene, state, targets, firstRes, flags);
    DrawMultiOverlayDisplayControls(scene, state, targets, flags);
    DrawMultiOverlayActions(scene, state, targets, flags);
    PruneIdentityOverlayOverrides(state);
}

bool DrawAuthoredDecalGeometryFields(const EditorScene &scene, EditorAuthoredDecal &dec,
                                     const EditorMaterialTable *materials, bool &geomRebuilt,
                                     OverlayEditFlags &flags)
{
    bool changed = false;
    if (EditorGuiVec3Input("overlay.decal_origin", dec.origin, 1.0f))
    {
        changed = true;
        geomRebuilt = true;
    }
    if (EditorGuiVec3Input("overlay.decal_normal", dec.normal, 0.05f))
    {
        static const float kUp[3] = { 0.0f, 0.0f, 1.0f };
        NormalizeAxisSafe(dec.normal, kUp);
        changed = true;
        geomRebuilt = true;
    }
    if (EditorGuiSliderFloat("overlay.decal_width", &dec.width, 2.0f, 512.0f,
                             { false, true, nullptr, "%.1f u" }))
    {
        changed = true;
        geomRebuilt = true;
    }
    if (EditorGuiSliderFloat("overlay.decal_height", &dec.height, 2.0f, 512.0f,
                             { false, true, nullptr, "%.1f u" }))
    {
        changed = true;
        geomRebuilt = true;
    }
    if (EditorGuiSliderFloat("overlay.decal_depth", &dec.depth, 1.0f, 64.0f,
                             { false, true, nullptr, "%.1f u" }))
    {
        changed = true;
        geomRebuilt = true;
    }
    if (EditorGuiSliderFloat("overlay.decal_rotation", &dec.rotationDeg, -180.0f, 180.0f,
                             { false, true, nullptr, "%.1f deg" }))
    {
        changed = true;
        geomRebuilt = true;
    }

    const bool snapEn[2] = { true, true };
    const char *snapLabels[2] = { "Snap to Surface", "Focus (F)" };
    const int32_t act = EditorGuiButtonRow(snapLabels, snapEn, 2);
    if (act == 0)
    {
        const float rayDir[3] = { -dec.normal[0], -dec.normal[1], -dec.normal[2] };
        const float rayStart[3] = {
            dec.origin[0] + dec.normal[0] * 16.0f,
            dec.origin[1] + dec.normal[1] * 16.0f,
            dec.origin[2] + dec.normal[2] * 16.0f,
        };
        const EditorFacePick hit = PickSceneFace(scene, rayStart, rayDir, materials);
        if (hit.surface >= 0 && hit.face >= 0)
        {
            std::copy_n(hit.point, 3, dec.origin);
            const EditorSurface &surf = scene.surfaces[size_t(hit.surface)];
            if (size_t(hit.face) < surf.faces.size())
            {
                std::copy_n(surf.faces[size_t(hit.face)].normal, 3, dec.normal);
            }
            changed = true;
            geomRebuilt = true;
        }
    }
    else if (act == 1)
    {
        flags.focusRequested = true;
    }

    if (geomRebuilt && dec.promoteToTraced)
    {
        flags.staticChanged = true;
    }
    return changed;
}

void DrawAuthoredDecalColorAndEmitControls(EditorAuthoredDecal &dec, OverlayEditFlags &flags)
{
    bool resetAuthCol = false;
    if (EditorGuiColorRow("overlay.tint_color", dec.color,
                          { dec.hasColor, true, nullptr, nullptr,
                            dec.hasColor ? &resetAuthCol : nullptr }) ||
        resetAuthCol)
    {
        if (resetAuthCol)
        {
            dec.hasColor = false;
            std::fill_n(dec.color, 3, 1.0f);
        }
        else
        {
            dec.hasColor = true;
        }
        flags.changed = true;
        flags.staticChanged |= dec.promoteToTraced;
    }
    if (EditorGuiCheckbox("overlay.allow_emissive", &dec.allowEmissive))
    {
        flags.changed = true;
        flags.staticChanged |= dec.promoteToTraced;
    }
    if (EditorGuiSliderFloat("overlay.emissive_scale", &dec.emissiveScale, 0.0f, 8.0f,
                             { std::fabs(dec.emissiveScale - 1.0f) > 1.0e-4f, true, nullptr,
                               "%.2fx" }))
    {
        dec.emissiveScale = std::clamp(dec.emissiveScale, 0.0f, 8.0f);
        flags.changed = true;
        flags.staticChanged |= dec.promoteToTraced;
    }
}

void DrawAuthoredDecalSurfaceOptions(EditorAuthoredDecal &dec, bool &geomRebuilt,
                                     OverlayEditFlags &flags)
{
    bool resetIgnored = false;
    if (EditorGuiSliderFloat("overlay.opacity", &dec.opacity, 0.0f, 1.0f,
                             { false, true, nullptr, "%.2f" }))
    {
        dec.opacity = std::clamp(dec.opacity, 0.0f, 1.0f);
        flags.changed = true;
        flags.staticChanged |= dec.promoteToTraced;
    }
    if (DrawOverlayBlendComboRow(dec.blendMode, false, false, resetIgnored))
    {
        flags.changed = true;
        flags.staticChanged |= dec.promoteToTraced;
    }
    if (EditorGuiSliderFloat("overlay.normal_offset", &dec.normalOffset, -4.0f, 8.0f,
                             { false, true, nullptr, "%.2f u" }))
    {
        flags.changed = true;
        geomRebuilt = true;
        flags.staticChanged |= dec.promoteToTraced;
    }
    if (EditorGuiCheckbox("overlay.decal_clip", &dec.clipToSurface))
    {
        flags.changed = true;
        geomRebuilt = true;
        flags.staticChanged |= dec.promoteToTraced;
    }
    if (EditorGuiCheckbox("overlay.decal_two_sided", &dec.twoSided))
    {
        flags.changed = true;
        geomRebuilt = true;
        flags.staticChanged |= dec.promoteToTraced;
    }
    if (EditorGuiCheckbox("overlay.promote_traced", &dec.promoteToTraced))
    {
        flags.changed = true;
        flags.staticChanged = true;
    }
}

void DrawSelectedAuthoredDecalInspector(const EditorScene &scene,
                                        const EditorOverlayLevelState &state,
                                        EditorAuthoredDecal &dec,
                                        const EditorMaterialTable *materials,
                                        bool &outTexChanged, bool &outBrowseTex,
                                        OverlayEditFlags &flags)
{
    EditorGuiSectionHeader("Selected Authored Decal");
    bool geomRebuilt = false;
    bool resetIgnored = false;
    flags.changed |= EditorGuiTextInput("overlay.decal_name", dec.name);
    if (EditorGuiTexturePath("overlay.decal_texture", dec.texture, &outBrowseTex))
    {
        outTexChanged = true;
        flags.changed = true;
        flags.staticChanged |= dec.promoteToTraced;
    }
    flags.changed |= DrawOverlayCategoryComboRow("overlay.category", dec.category, false,
                                                 resetIgnored);
    if (EditorGuiCheckbox("overlay.decal_enabled", &dec.enabled))
    {
        flags.changed = true;
        flags.staticChanged |= dec.promoteToTraced;
    }
    if (DrawOverlayGroupComboRow(state, dec.group, !dec.group.empty(), resetIgnored))
    {
        flags.changed = true;
        flags.staticChanged |= dec.promoteToTraced;
    }
    DrawAuthoredDecalColorAndEmitControls(dec, flags);
    flags.changed |= DrawAuthoredDecalGeometryFields(scene, dec, materials, geomRebuilt, flags);
    DrawAuthoredDecalSurfaceOptions(dec, geomRebuilt, flags);
    if (geomRebuilt)
    {
        outTexChanged = true;
    }
}

void DrawMapOverlayBoundsExtras(ImDrawList *drawList, const EditorCameraBasis &cam,
                                const EditorScene &scene, const EditorOverlayLevelState &state,
                                const LevelSelectionRefs &sel, const OverlayViewportDrawOpts &opts)
{
    const std::vector<int32_t> overrideMap =
        MatchEditorOverlayOverrides(scene, state.overrides, opts.mapCount);
    for (size_t i = 0; i < opts.mapCount; i++)
    {
        const EditorOverlaySurface &surf = scene.overlaySurfaces[i];
        if (!surf.hasBounds)
        {
            continue;
        }
        const int32_t matchedOv = (i < overrideMap.size()) ? overrideMap[i] : -1;
        const EditorResolvedOverlayState resolved =
            ResolveEditorOverlayInstanceState(scene, state, i, matchedOv);
        const bool isSel = (sel.primary == int32_t(i)) || ContainsIdx(sel.multi, int32_t(i));
        const bool isHov = (opts.hoverOverlay == int32_t(i));
        if (!isSel && !isHov && (!opts.showBounds || !resolved.effectiveVisible))
        {
            continue;
        }
        if (!isSel && opts.catFilter >= 0 && int32_t(resolved.category) != opts.catFilter)
        {
            continue;
        }
        const uint32_t color = ResolveMapOverlayOutlineColor(resolved.category, isSel, isHov);
        EmitClippedAabbOutline(drawList, cam, surf.boundsMin, surf.boundsMax, color,
                               isSel ? 2.0f : 1.2f);
    }
}

void DrawAuthoredDecalViewportExtras(ImDrawList *drawList, const EditorCameraBasis &cam,
                                     const std::vector<EditorAuthoredDecal> &decals,
                                     const std::vector<EditorAuthoredDecalMesh> &meshes,
                                     const LevelSelectionRefs &sel, int32_t hoverAuthored)
{
    const size_t meshCount = std::min(decals.size(), meshes.size());
    for (size_t i = 0; i < meshCount; i++)
    {
        const EditorAuthoredDecalMesh &mesh = meshes[i];
        if (!mesh.valid)
        {
            continue;
        }
        const bool isSel = (sel.primary == int32_t(i)) || ContainsIdx(sel.multi, int32_t(i));
        const bool isHov = (hoverAuthored == int32_t(i));
        const uint32_t color = isSel ? IM_COL32(255, 255, 255, 240)
                                     : (isHov ? IM_COL32(255, 224, 96, 230)
                                              : IM_COL32(110, 235, 210, 175));
        EmitClippedAabbOutline(drawList, cam, mesh.boundsMin, mesh.boundsMax, color,
                               isSel ? 2.0f : 1.3f);
    }
}

EditorAuthoredDecal BuildPlacedDecalFromPick(const EditorScene &scene, const DecalPlacementRay &ray,
                                             const AuthoredPlacementDefaults &def,
                                             const std::vector<EditorAuthoredDecal> &existing)
{
    const EditorFacePick &facePick = *ray.facePick;
    EditorAuthoredDecal dec;
    dec.name = UniqueAuthoredDecalName(existing, def.texture);
    dec.texture = def.texture;
    dec.category = def.category;
    dec.blendMode = def.blend;
    dec.width = def.width;
    dec.height = def.height;
    dec.normalOffset = def.normalOffset;
    dec.clipToSurface = def.clip;
    dec.promoteToTraced = def.promote;
    if (facePick.surface >= 0 && size_t(facePick.surface) < scene.surfaces.size())
    {
        std::copy_n(facePick.point, 3, dec.origin);
        const EditorSurface &surf = scene.surfaces[size_t(facePick.surface)];
        if (facePick.face >= 0 && size_t(facePick.face) < surf.faces.size())
        {
            std::copy_n(surf.faces[size_t(facePick.face)].normal, 3, dec.normal);
        }
        else
        {
            for (int k = 0; k < 3; k++)
            {
                dec.normal[k] = -ray.direction[k];
            }
        }
    }
    else
    {
        for (int k = 0; k < 3; k++)
        {
            dec.origin[k] = ray.camPos[k] + ray.direction[k] * 128.0f;
            dec.normal[k] = -ray.direction[k];
        }
    }
    ComputeDefaultDecalTangent(dec.normal, ray.camRight, dec.tangent);
    return dec;
}

} // namespace

void EditorApp::OpenTextureBrowserForAuthoredDecal(bool forSelectedDecal)
{
    m_textureBrowserTarget = forSelectedDecal ? TextureBrowserTarget::AuthoredDecalSelected
                                              : TextureBrowserTarget::AuthoredDecalNew;
    m_textureBrowserMaterial =
        forSelectedDecal ? "__authored_decal_selected__" : "__authored_decal_new__";
    m_textureBrowserRequested = true;
}

void EditorApp::ClearOverlayModeTransientState()
{
    m_selectedOverlay = -1;
    m_selectedOverlays.clear();
    m_hoverOverlay = -1;
    m_selectedAuthoredDecal = -1;
    m_selectedAuthoredDecals.clear();
    m_hoverAuthoredDecal = -1;
    m_overlayPlacing = false;
    m_hoverOverlayGizmoPart = EditorGizmoPart::None;
    m_hoverOverlayGizmoAxis = -1;
    m_overlayGizmoDragging = false;
    m_overlayGrabDragging = false;
    m_overlayGrabMoved = false;
}

void EditorApp::MarkOverlaysEdited(bool needsStaticReupload)
{
    m_overlaysChanged = true;
    if (needsStaticReupload)
    {
        m_overlaysNeedStaticReupload = true;
    }
    m_levelTouched = true;
    m_sessionDirty = true;
}

void EditorApp::ResetActiveOverlaysTab()
{
    bool hadPromoted = false;
    if (m_overlaysTab == 0)
    {
        hadPromoted = AnyPromotedMapOverlayInScene(m_scene, m_runtime.overlayState, m_materials,
                                                   m_runtime.BaseOverlaySurfaceCount());
        m_runtime.overlayState.hiddenCategories.fill(false);
        m_runtime.overlayState.groups.clear();
        m_runtime.overlayState.overrides.clear();
        m_selectedOverlay = -1;
        m_selectedOverlays.clear();
        m_selectedOverlayGroup = -1;
        MarkOverlaysEdited(hadPromoted);
        Notify("Restored all map overlays to default");
    }
    else
    {
        for (const EditorAuthoredDecal &dec : m_runtime.overlayState.authoredDecals)
        {
            hadPromoted |= dec.promoteToTraced;
        }
        m_runtime.overlayState.authoredDecals.clear();
        m_runtime.RebuildAuthoredDecalCache();
        m_selectedAuthoredDecal = -1;
        m_selectedAuthoredDecals.clear();
        MarkOverlaysEdited(hadPromoted);
        Notify("Cleared authored decals");
    }
}

void EditorApp::DrawOverlaysEditorPanel()
{
    if (!EditorGuiBeginPanel("DECALS & OVERLAYS", float(m_clientWidth), float(m_clientHeight)))
    {
        EditorGuiEndPanel();
        return;
    }
    m_panelVisible = true;
    m_panelLeft = ImGui::GetWindowPos().x;

    DrawPanelActionBar(false);
    bool resetClicked = false;
    EditorGuiTabs(kEditorOverlaysTabLabels, static_cast<int32_t>(EditorOverlaysTab::Count),
                  &m_overlaysTab, true, &resetClicked,
                  "Reset current tab overlays to defaults");
    if (resetClicked)
    {
        ResetActiveOverlaysTab();
    }

    EditorGuiBeginScroll("##OverlaysScroll");
    if (m_overlaysTab == static_cast<int32_t>(EditorOverlaysTab::Authored))
    {
        DrawOverlaysAuthoredTab();
    }
    else
    {
        DrawOverlaysLevelTab();
    }
    EditorGuiEndScroll();
    EditorGuiEndPanel();
}

namespace
{

struct DecalGroupUiSelection
{
    int32_t &selectedGroup;
    char *newGroupName = nullptr;
    size_t newGroupCap = 0;
    const std::vector<int32_t> &mapTargets;
    const std::vector<int32_t> &authoredTargets;
    int32_t &primaryMap;
    std::vector<int32_t> &multiMap;
    int32_t &primaryAuth;
    std::vector<int32_t> &multiAuth;
};

size_t CountDecalGroupMembers(const EditorOverlayLevelState &state, const std::string &groupName)
{
    const std::string want = OvLower(groupName);
    size_t cnt = 0;
    for (const EditorOverlayInstanceOverride &ov : state.overrides)
    {
        if (!ov.group.empty() && OvLower(ov.group) == want)
        {
            cnt++;
        }
    }
    for (const EditorAuthoredDecal &dec : state.authoredDecals)
    {
        if (!dec.group.empty() && OvLower(dec.group) == want)
        {
            cnt++;
        }
    }
    return cnt;
}

void AssignTargetsToDecalGroup(const EditorScene &scene, EditorOverlayLevelState &state,
                               const DecalGroupUiSelection &sel, const std::string &grpName,
                               OverlayEditFlags &flags)
{
    for (int32_t idx : sel.mapTargets)
    {
        EditorOverlayInstanceOverride &ov =
            GetOrCreateEditorOverlayOverride(scene, state, size_t(idx));
        ov.group = grpName;
        flags.staticChanged |= ov.promoteToTraced;
    }
    for (int32_t idx : sel.authoredTargets)
    {
        if (idx >= 0 && size_t(idx) < state.authoredDecals.size())
        {
            state.authoredDecals[size_t(idx)].group = grpName;
            flags.staticChanged |= state.authoredDecals[size_t(idx)].promoteToTraced;
        }
    }
    PruneIdentityOverlayOverrides(state);
    flags.changed = true;
}

void RemoveTargetsFromDecalGroup(const EditorScene &scene, EditorOverlayLevelState &state,
                                 const DecalGroupUiSelection &sel, const std::string &grpLower,
                                 OverlayEditFlags &flags)
{
    for (int32_t idx : sel.mapTargets)
    {
        EditorOverlayInstanceOverride &ov =
            GetOrCreateEditorOverlayOverride(scene, state, size_t(idx));
        if (OvLower(ov.group) == grpLower)
        {
            ov.group.clear();
            flags.staticChanged |= ov.promoteToTraced;
        }
    }
    for (int32_t idx : sel.authoredTargets)
    {
        if (idx >= 0 && size_t(idx) < state.authoredDecals.size() &&
            OvLower(state.authoredDecals[size_t(idx)].group) == grpLower)
        {
            state.authoredDecals[size_t(idx)].group.clear();
            flags.staticChanged |= state.authoredDecals[size_t(idx)].promoteToTraced;
        }
    }
    PruneIdentityOverlayOverrides(state);
    flags.changed = true;
}

void SelectDecalGroupMembers(const EditorScene &scene, const EditorOverlayLevelState &state,
                             DecalGroupUiSelection &sel, const std::string &grpLower)
{
    const std::vector<int32_t> ovMap =
        MatchEditorOverlayOverrides(scene, state.overrides, scene.overlaySurfaces.size());
    sel.multiMap.clear();
    sel.multiAuth.clear();
    for (size_t i = 0; i < ovMap.size(); i++)
    {
        const int32_t ovIdx = ovMap[i];
        if (ovIdx >= 0 && OvLower(state.overrides[size_t(ovIdx)].group) == grpLower)
        {
            sel.multiMap.push_back(int32_t(i));
        }
    }
    sel.primaryMap = sel.multiMap.empty() ? -1 : sel.multiMap.front();
    sel.primaryAuth = -1;
}

void DeleteDecalGroupAndMembers(EditorOverlayLevelState &state, DecalGroupUiSelection &sel,
                                 const std::string &grpLower, bool anyPromotedInScene,
                                 OverlayEditFlags &flags)
{
    for (EditorOverlayInstanceOverride &ov : state.overrides)
    {
        if (OvLower(ov.group) == grpLower)
        {
            ov.group.clear();
        }
    }
    for (EditorAuthoredDecal &dec : state.authoredDecals)
    {
        if (OvLower(dec.group) == grpLower)
        {
            dec.group.clear();
        }
    }
    state.groups.erase(state.groups.begin() + sel.selectedGroup);
    sel.selectedGroup = std::min(sel.selectedGroup, int32_t(state.groups.size()) - 1);
    PruneIdentityOverlayOverrides(state);
    flags.staticChanged |= anyPromotedInScene;
    flags.changed = true;
}

void ApplyDecalGroupAction(const EditorScene &scene, EditorOverlayLevelState &state,
                           DecalGroupUiSelection &sel, int32_t gAct, bool anyPromotedInScene,
                           OverlayEditFlags &flags)
{
    if (gAct < 0 || sel.selectedGroup < 0 || size_t(sel.selectedGroup) >= state.groups.size())
    {
        return;
    }
    const std::string grpName = state.groups[size_t(sel.selectedGroup)].name;
    const std::string grpLower = OvLower(grpName);
    switch (gAct)
    {
    case 0:
        AssignTargetsToDecalGroup(scene, state, sel, grpName, flags);
        break;
    case 1:
        RemoveTargetsFromDecalGroup(scene, state, sel, grpLower, flags);
        break;
    case 2:
        SelectDecalGroupMembers(scene, state, sel, grpLower);
        break;
    case 3:
        DeleteDecalGroupAndMembers(state, sel, grpLower, anyPromotedInScene, flags);
        break;
    default:
        break;
    }
}

void DrawSelectedDecalGroupProperties(EditorOverlayGroup &grp, bool anyPromotedInScene,
                                      OverlayEditFlags &flags)
{
    if (EditorGuiCheckbox("overlay.group_enabled", &grp.enabled))
    {
        flags.staticChanged |= anyPromotedInScene;
        flags.changed = true;
    }
    if (EditorGuiCheckbox("overlay.group_emissive", &grp.allowEmissive))
    {
        flags.staticChanged |= anyPromotedInScene;
        flags.changed = true;
    }
    bool resetGrpCol = false;
    if (EditorGuiColorRow("overlay.group_color", grp.color,
                          { grp.hasColor, true, nullptr, nullptr,
                            grp.hasColor ? &resetGrpCol : nullptr }) ||
        resetGrpCol)
    {
        if (resetGrpCol)
        {
            grp.hasColor = false;
            std::fill_n(grp.color, 3, 1.0f);
        }
        else
        {
            grp.hasColor = true;
        }
        flags.staticChanged |= anyPromotedInScene;
        flags.changed = true;
    }
    if (EditorGuiSliderFloat("overlay.group_emissive_scale", &grp.emissiveScale, 0.0f, 8.0f,
                             { std::fabs(grp.emissiveScale - 1.0f) > 1.0e-4f, true, nullptr,
                               "%.2fx" }))
    {
        grp.emissiveScale = std::clamp(grp.emissiveScale, 0.0f, 8.0f);
        flags.staticChanged |= anyPromotedInScene;
        flags.changed = true;
    }
}

std::string TrimOverlayGroupInputName(const char *raw)
{
    std::string name = raw != nullptr ? raw : "";
    while (!name.empty() && name.front() == ' ')
    {
        name.erase(name.begin());
    }
    while (!name.empty() && name.back() == ' ')
    {
        name.pop_back();
    }
    return name;
}

void DrawCreateDecalGroupRow(EditorOverlayLevelState &state, DecalGroupUiSelection &sel,
                             OverlayEditFlags &flags)
{
    ImGui::SetNextItemWidth(std::max(120.0f * EditorGuiScale(),
                                     ImGui::GetContentRegionAvail().x - 95.0f * EditorGuiScale()));
    ImGui::InputTextWithHint("##NewDecalGroup", "Group (e.g. hidden, red_glow)",
                             sel.newGroupName, sel.newGroupCap);
    ImGui::SameLine();
    if (!ImGui::Button("Add Group##Decal"))
    {
        return;
    }
    std::string name = TrimOverlayGroupInputName(sel.newGroupName);
    if (name.empty())
    {
        name = "group_" + std::to_string(state.groups.size() + 1u);
    }
    if (FindEditorOverlayGroupIndex(state, name) < 0)
    {
        EditorOverlayGroup grp;
        grp.name = name;
        grp.enabled = (OvLower(name) != "hidden");
        state.groups.push_back(grp);
        sel.selectedGroup = int32_t(state.groups.size()) - 1;
        sel.newGroupName[0] = '\0';
        flags.changed = true;
    }
}

void DrawDecalGroupListWidget(const EditorOverlayLevelState &state, DecalGroupUiSelection &sel)
{
    const float grpH = std::min(120.0f * EditorGuiScale(),
                                std::max(44.0f * EditorGuiScale(),
                                         float(state.groups.size()) * 24.0f * EditorGuiScale()));
    if (ImGui::BeginChild("##DecalGroupList", ImVec2(0.0f, grpH), ImGuiChildFlags_Borders))
    {
        for (size_t g = 0; g < state.groups.size(); g++)
        {
            const EditorOverlayGroup &grp = state.groups[g];
            std::string lbl;
            if (!grp.enabled)
            {
                lbl += "[Off] ";
            }
            if (!grp.allowEmissive)
            {
                lbl += "[NoEmit] ";
            }
            lbl += grp.name + " (" + std::to_string(CountDecalGroupMembers(state, grp.name)) +
                   ")##decGrp_" + std::to_string(g);
            if (ImGui::Selectable(lbl.c_str(), sel.selectedGroup == int32_t(g)))
            {
                sel.selectedGroup = int32_t(g);
            }
        }
    }
    ImGui::EndChild();
}

void DrawDecalGroupsSection(const EditorScene &scene, EditorOverlayLevelState &state,
                            DecalGroupUiSelection sel, bool anyPromotedInScene,
                            OverlayEditFlags &flags)
{
    EditorGuiSectionHeader("Decal Groups",
                           "Group identically-named decals to share color tint, emission, or enable/disable.");

    DrawCreateDecalGroupRow(state, sel, flags);

    if (sel.selectedGroup >= int32_t(state.groups.size()))
    {
        sel.selectedGroup = int32_t(state.groups.size()) - 1;
    }
    if (state.groups.empty())
    {
        ImGui::TextDisabled("No decal groups created for this level.");
        return;
    }

    DrawDecalGroupListWidget(state, sel);

    const bool validGrp =
        sel.selectedGroup >= 0 && size_t(sel.selectedGroup) < state.groups.size();
    const bool hasAnyTargets = !sel.mapTargets.empty() || !sel.authoredTargets.empty();
    const bool btnsEn[4] = {
        validGrp && hasAnyTargets,
        validGrp && hasAnyTargets,
        validGrp,
        validGrp,
    };
    const char *btnLbls[4] = { "Add Selected", "Remove Sel", "Select Group", "Delete Group" };
    const int32_t gAct = EditorGuiButtonRow(btnLbls, btnsEn, 4);
    if (!validGrp)
    {
        return;
    }
    ApplyDecalGroupAction(scene, state, sel, gAct, anyPromotedInScene, flags);
    if (gAct != 3 && sel.selectedGroup >= 0 && size_t(sel.selectedGroup) < state.groups.size())
    {
        DrawSelectedDecalGroupProperties(state.groups[size_t(sel.selectedGroup)],
                                         anyPromotedInScene, flags);
    }
}

} // namespace

void EditorApp::DrawOverlaysLevelTab()
{
    const size_t mapCount = m_runtime.BaseOverlaySurfaceCount();
    EditorOverlayLevelState &state = m_runtime.overlayState;
    OverlayEditFlags flags;
    const bool anyPromoted =
        AnyPromotedMapOverlayInScene(m_scene, state, m_materials, mapCount);
    DrawRtPresetsSection(state, anyPromoted, flags);

    std::vector<int32_t> targets;
    ResolveMultiSelectTargets(m_selectedOverlay, m_selectedOverlays, mapCount, targets);
    std::vector<int32_t> authTargets;
    ResolveMultiSelectTargets(m_selectedAuthoredDecal, m_selectedAuthoredDecals,
                              state.authoredDecals.size(), authTargets);
    const DecalGroupUiSelection grpSel{
        m_selectedOverlayGroup,
        m_newOverlayGroupName,
        sizeof(m_newOverlayGroupName),
        targets,
        authTargets,
        m_selectedOverlay,
        m_selectedOverlays,
        m_selectedAuthoredDecal,
        m_selectedAuthoredDecals,
    };
    DrawDecalGroupsSection(m_scene, state, grpSel, anyPromoted, flags);

    EditorGuiSectionHeader("Filter & View");
    const std::vector<int32_t> overrideMap =
        MatchEditorOverlayOverrides(m_scene, state.overrides, mapCount);
    const std::array<size_t, size_t(EditorOverlayCategory::Count)> counts =
        ComputeLevelCategoryCounts(m_scene, state, mapCount, overrideMap);
    DrawCategoryFilterButtons(mapCount, counts, m_overlayCategoryFilter);

    static constexpr const char *kOvStatus[3] = { "Status: All", "Enabled", "Disabled" };
    const float halfW =
        std::max(85.0f * EditorGuiScale(), ImGui::GetContentRegionAvail().x * 0.48f);
    ImGui::SetNextItemWidth(halfW);
    ImGui::Combo("##OvStatusFilter", &m_overlayStatusFilter, kOvStatus, 3);
    ImGui::SameLine();
    std::vector<std::string> grpFilterItems = { "Group: All", "<Ungrouped>" };
    for (const EditorOverlayGroup &grp : state.groups)
    {
        grpFilterItems.push_back(grp.name);
    }
    if (m_overlayGroupFilter >= int32_t(grpFilterItems.size()))
    {
        m_overlayGroupFilter = 0;
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##OvGroupFilter", grpFilterItems[size_t(m_overlayGroupFilter)].c_str()))
    {
        for (int32_t i = 0; i < int32_t(grpFilterItems.size()); i++)
        {
            if (ImGui::Selectable(grpFilterItems[size_t(i)].c_str(), m_overlayGroupFilter == i))
            {
                m_overlayGroupFilter = i;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::Combo("##OvColorFilter", &m_overlayColorFilter, OverlayColorFilterItems(), 7);

    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##OverlaySearch", "Search shader / key / group...", m_overlaySearch,
                             sizeof(m_overlaySearch));
    EditorGuiCheckbox("overlay.show_hidden", &m_overlayShowHidden);
    EditorGuiCheckbox("overlay.modified_only", &m_overlayModifiedOnly);
    EditorGuiCheckbox("overlay.show_bounds", &m_overlayShowBounds);

    const LevelOverlayFilter filter{
        m_overlayCategoryFilter,
        m_overlaySearch,
        m_overlayShowHidden,
        m_overlayModifiedOnly,
        m_overlayStatusFilter,
        m_overlayGroupFilter,
        m_overlayColorFilter,
    };
    std::vector<int32_t> filtered;
    filtered.reserve(mapCount);
    for (size_t i = 0; i < mapCount; i++)
    {
        const int32_t matchedOv = (i < overrideMap.size()) ? overrideMap[i] : -1;
        if (MatchesLevelOverlayFilter(m_scene, state, i, matchedOv, filter))
        {
            filtered.push_back(int32_t(i));
        }
    }

    ImGui::TextDisabled("Showing %zu of %zu instances", filtered.size(), mapCount);
    const LevelSelectionRefs selRefs{
        m_selectedOverlay,
        m_selectedOverlays,
        m_selectedAuthoredDecal,
        m_selectedAuthoredDecals,
    };
    DrawFilteredOverlayInstanceList(m_scene, state, overrideMap, filtered, selRefs);

    ResolveMultiSelectTargets(m_selectedOverlay, m_selectedOverlays, mapCount, targets);
    if (targets.size() == 1u)
    {
        DrawSingleMapOverlayInspector(m_scene, state, targets.front(), flags);
    }
    else if (targets.size() > 1u)
    {
        DrawMultiMapOverlayInspector(m_scene, state, targets, flags);
    }
    else
    {
        ImGui::TextDisabled("Click an overlay in the list or viewport (Ctrl/drag box to multi-select).");
    }

    if (flags.changed)
    {
        MarkOverlaysEdited(flags.staticChanged);
    }
    if (flags.focusRequested)
    {
        FocusSelectedOverlayOrDecal();
    }
}

void EditorApp::DrawOverlaysPlaceNewDecalSection()
{
    EditorGuiSectionHeader("Place New Decal");
    bool browseNew = false;
    if (EditorGuiTexturePath("overlay.decal_texture", m_overlayPlaceTexture, &browseNew))
    {
        ResolveOrLoadTexture(m_overlayPlaceTexture);
    }
    if (browseNew)
    {
        OpenTextureBrowserForAuthoredDecal(false);
    }

    bool dummyReset = false;
    DrawOverlayCategoryComboRow("overlay.category", m_overlayPlaceCategory, false, dummyReset);
    DrawOverlayBlendComboRow(m_overlayPlaceBlend, false, false, dummyReset);
    EditorGuiSliderFloat("overlay.decal_width", &m_overlayPlaceWidth, 4.0f, 256.0f,
                         { false, true, nullptr, "%.1f u" });
    EditorGuiSliderFloat("overlay.decal_height", &m_overlayPlaceHeight, 4.0f, 256.0f,
                         { false, true, nullptr, "%.1f u" });
    EditorGuiSliderFloat("overlay.normal_offset", &m_overlayPlaceNormalOffset, -4.0f, 8.0f,
                         { false, true, nullptr, "%.2f u" });
    EditorGuiCheckbox("overlay.decal_clip", &m_overlayPlaceClip);
    EditorGuiCheckbox("overlay.promote_traced", &m_overlayPlacePromote);

    const char *placeLabel = m_overlayPlacing ? "Cancel Surface Placement" : "Place Decal on Surface";
    if (ImGui::Button(placeLabel, ImVec2(-FLT_MIN, 0.0f)))
    {
        m_overlayPlacing = !m_overlayPlacing;
        SetCursorMode(true);
    }
}

namespace
{

std::string FormatAuthoredDecalListRowLabel(size_t i, const EditorAuthoredDecal &dec)
{
    std::string label = dec.enabled ? "" : "[Off] ";
    if (dec.promoteToTraced)
    {
        label += "[PBR] ";
    }
    label += (dec.name.empty() ? dec.texture : dec.name) + "##auth_" + std::to_string(i);
    return label;
}

} // namespace

void EditorApp::DrawOverlaysAuthoredDecalListSection()
{
    EditorOverlayLevelState &state = m_runtime.overlayState;
    EditorGuiSectionHeader("Authored Decals");
    auto &decals = state.authoredDecals;
    if (ImGui::BeginChild("##AuthoredDecalsList",
                          ImVec2(0.0f, 120.0f * EditorGuiScale()), ImGuiChildFlags_Borders))
    {
        const bool additive = ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeyShift;
        for (size_t i = 0; i < decals.size(); i++)
        {
            const std::string label = FormatAuthoredDecalListRowLabel(i, decals[i]);
            const bool isSel = (m_selectedAuthoredDecal == int32_t(i)) ||
                               ContainsIdx(m_selectedAuthoredDecals, int32_t(i));
            if (ImGui::Selectable(label.c_str(), isSel))
            {
                ApplyListClickSelection(m_selectedAuthoredDecals, m_selectedAuthoredDecal,
                                        int32_t(i), additive);
                m_selectedOverlay = -1;
                m_selectedOverlays.clear();
            }
        }
    }
    ImGui::EndChild();

    const bool hasSel =
        m_selectedAuthoredDecal >= 0 && size_t(m_selectedAuthoredDecal) < decals.size();
    const bool actEn[3] = { hasSel, hasSel, !decals.empty() };
    const char *actLabels[3] = { "Duplicate", "Delete", "Clear All" };
    const int32_t act = EditorGuiButtonRow(actLabels, actEn, 3);
    if (act == 0 && hasSel)
    {
        DuplicateSelectedAuthoredDecals();
    }
    else if (act == 1 && hasSel)
    {
        RemoveSelectedOverlaysOrDecals();
    }
    else if (act == 2 && !decals.empty())
    {
        ResetActiveOverlaysTab();
    }
}

void EditorApp::DrawOverlaysAuthoredTab()
{
    DrawOverlaysPlaceNewDecalSection();
    DrawOverlaysAuthoredDecalListSection();

    EditorOverlayLevelState &state = m_runtime.overlayState;
    auto &decals = state.authoredDecals;
    if (m_selectedAuthoredDecal < 0 || size_t(m_selectedAuthoredDecal) >= decals.size())
    {
        return;
    }

    EditorAuthoredDecal &dec = decals[size_t(m_selectedAuthoredDecal)];
    OverlayEditFlags flags;
    bool texOrGeomDirty = false;
    bool browseSel = false;
    DrawSelectedAuthoredDecalInspector(m_scene, state, dec, &m_materials, texOrGeomDirty,
                                       browseSel, flags);
    if (browseSel)
    {
        OpenTextureBrowserForAuthoredDecal(true);
    }
    if (texOrGeomDirty)
    {
        ResolveOrLoadTexture(dec.texture);
        m_runtime.RebuildAuthoredDecalCache();
    }
    if (flags.changed)
    {
        MarkOverlaysEdited(flags.staticChanged);
    }
    if (flags.focusRequested)
    {
        FocusSelectedOverlayOrDecal();
    }
}

void EditorApp::DrawOverlaysEditorViewportExtras(ImDrawList *drawList,
                                                 const EditorCameraBasis &cam)
{
    if (drawList == nullptr || m_choosingMode || m_editorMode != EditorMode::Overlays ||
        m_clientWidth == 0 || m_clientHeight == 0)
    {
        return;
    }

    const size_t mapCount = m_runtime.BaseOverlaySurfaceCount();
    const EditorOverlayLevelState &state = m_runtime.overlayState;
    const LevelSelectionRefs selRefs{
        m_selectedOverlay,
        m_selectedOverlays,
        m_selectedAuthoredDecal,
        m_selectedAuthoredDecals,
    };
    const OverlayViewportDrawOpts drawOpts{
        m_overlayShowBounds,
        m_overlayCategoryFilter,
        m_hoverOverlay,
        mapCount,
    };
    DrawMapOverlayBoundsExtras(drawList, cam, m_scene, state, selRefs, drawOpts);
    const LevelSelectionRefs authSel{
        m_selectedAuthoredDecal,
        m_selectedAuthoredDecals,
        m_selectedOverlay,
        m_selectedOverlays,
    };
    DrawAuthoredDecalViewportExtras(drawList, cam, state.authoredDecals,
                                    m_runtime.authoredDecalMeshes, authSel, m_hoverAuthoredDecal);

    if (m_showPanel && m_selectedAuthoredDecal >= 0 &&
        size_t(m_selectedAuthoredDecal) < state.authoredDecals.size() &&
        m_selectedAuthoredDecals.size() <= 1u)
    {
        const EditorGizmoBasis basis = BuildAuthoredDecalGizmoBasis(
            state.authoredDecals[size_t(m_selectedAuthoredDecal)]);
        DrawEditorGizmo(drawList, cam, basis, 0u, m_hoverOverlayGizmoPart, m_hoverOverlayGizmoAxis);
    }

    if (m_overlayPlacing)
    {
        DrawPlacementPromptBanner(drawList, m_overlayPlaceTexture, m_clientWidth);
    }
}

void EditorApp::UpdateAuthoredDecalGizmoHover()
{
    const auto &decals = m_runtime.overlayState.authoredDecals;
    if (!m_showPanel || m_overlayPlacing || m_selectedAuthoredDecal < 0 ||
        size_t(m_selectedAuthoredDecal) >= decals.size() ||
        m_selectedAuthoredDecals.size() > 1u)
    {
        return;
    }
    const EditorGizmoBasis basis =
        BuildAuthoredDecalGizmoBasis(decals[size_t(m_selectedAuthoredDecal)]);
    const EditorGizmoHit hit =
        HitTestEditorGizmo(CameraBasis(), basis, 0u, m_ui.MouseX(), m_ui.MouseY());
    m_hoverOverlayGizmoPart = hit.part;
    m_hoverOverlayGizmoAxis = hit.axis;
}

void EditorApp::UpdateOverlaysViewportHoverPick()
{
    float dir[3] = {};
    if (m_hoverOverlayGizmoPart != EditorGizmoPart::None || m_overlayPlacing ||
        !CursorDirection(dir))
    {
        return;
    }
    const EditorOverlayPickOptions opts{
        m_runtime.BaseOverlaySurfaceCount(),
        m_overlayShowHidden,
    };
    const EditorOverlayPickResult pick =
        PickEditorOverlayInstance(m_scene, m_runtime.overlayState,
                                  m_runtime.authoredDecalMeshes, m_cameraPosition, dir, opts);
    if (!pick.hit)
    {
        return;
    }
    if (pick.isAuthored)
    {
        m_hoverAuthoredDecal = pick.index;
    }
    else
    {
        m_hoverOverlay = pick.index;
    }
}

void EditorApp::UpdateOverlaysHover()
{
    m_hoverOverlay = -1;
    m_hoverAuthoredDecal = -1;
    m_hoverOverlayGizmoPart = EditorGizmoPart::None;
    m_hoverOverlayGizmoAxis = -1;

    if (m_editorMode != EditorMode::Overlays)
    {
        return;
    }
    if (m_overlayGizmoDragging)
    {
        m_hoverOverlayGizmoPart = EditorGizmoPart::Axis;
        m_hoverOverlayGizmoAxis = m_overlayGizmoAxis;
        return;
    }
    if (m_overlayGrabDragging)
    {
        m_hoverOverlayGizmoPart = EditorGizmoPart::Center;
        return;
    }
    if (m_showPanel && m_ui.WantsMouse())
    {
        return;
    }

    UpdateAuthoredDecalGizmoHover();
    UpdateOverlaysViewportHoverPick();
}

void EditorApp::HandleOverlaysModePick(const EditorFacePick &facePick, const float direction[3])
{
    if (m_overlayPlacing)
    {
        if (m_overlayPlaceTexture.empty() && !m_textureBrowserCatalogBuilt)
        {
            RebuildTextureBrowserCatalog();
        }
        std::string tex = m_overlayPlaceTexture;
        if (tex.empty() && !m_textureBrowserCatalog.empty())
        {
            tex = m_textureBrowserCatalog.front().name;
        }
        if (tex.empty())
        {
            Notify("Select a decal texture before placing");
            return;
        }

        float side[3] = {};
        float up[3] = {};
        float fwd[3] = {};
        ViewBasis(side, up, fwd);
        const AuthoredPlacementDefaults defaults{
            m_overlayPlaceCategory, m_overlayPlaceBlend, m_overlayPlaceWidth,
            m_overlayPlaceHeight,   m_overlayPlaceNormalOffset, m_overlayPlaceClip,
            m_overlayPlacePromote,  tex,
        };
        const DecalPlacementRay ray{ &facePick, m_cameraPosition, direction, side };
        const EditorAuthoredDecal dec =
            BuildPlacedDecalFromPick(m_scene, ray, defaults, m_runtime.overlayState.authoredDecals);

        ResolveOrLoadTexture(dec.texture);
        m_runtime.overlayState.authoredDecals.push_back(dec);
        m_runtime.RebuildAuthoredDecalCache();
        m_selectedAuthoredDecal = int32_t(m_runtime.overlayState.authoredDecals.size()) - 1;
        m_selectedAuthoredDecals = { m_selectedAuthoredDecal };
        m_selectedOverlay = -1;
        m_selectedOverlays.clear();
        m_overlaysTab = static_cast<int32_t>(EditorOverlaysTab::Authored);
        m_overlayPlacing = false;
        MarkOverlaysEdited(dec.promoteToTraced);
        Notify("Placed decal '" + dec.name + "'");
        return;
    }

    const EditorOverlayPickOptions opts{
        m_runtime.BaseOverlaySurfaceCount(),
        m_overlayShowHidden,
    };
    const EditorOverlayPickResult pick =
        PickEditorOverlayInstance(m_scene, m_runtime.overlayState,
                                  m_runtime.authoredDecalMeshes, m_cameraPosition, direction, opts);
    if (!pick.hit)
    {
        if (!m_pendingAdditivePick)
        {
            m_selectedOverlay = -1;
            m_selectedOverlays.clear();
            m_selectedAuthoredDecal = -1;
            m_selectedAuthoredDecals.clear();
        }
        return;
    }

    if (pick.isAuthored)
    {
        ApplyListClickSelection(m_selectedAuthoredDecals, m_selectedAuthoredDecal, pick.index,
                                m_pendingAdditivePick);
        if (!m_pendingAdditivePick)
        {
            m_selectedOverlay = -1;
            m_selectedOverlays.clear();
        }
        m_overlaysTab = static_cast<int32_t>(EditorOverlaysTab::Authored);
    }
    else
    {
        ApplyListClickSelection(m_selectedOverlays, m_selectedOverlay, pick.index,
                                m_pendingAdditivePick);
        if (!m_pendingAdditivePick)
        {
            m_selectedAuthoredDecal = -1;
            m_selectedAuthoredDecals.clear();
        }
        m_overlaysTab = static_cast<int32_t>(EditorOverlaysTab::Level);
    }
}

void EditorApp::CommitOverlayMarqueeSelection()
{
    const EditorOverlayMarqueeQuery query{
        m_marqueeStart[0],
        m_marqueeStart[1],
        m_marqueeEnd[0],
        m_marqueeEnd[1],
        m_marqueeAdditive,
        m_overlayShowHidden,
        m_overlayCategoryFilter,
        m_runtime.BaseOverlaySurfaceCount(),
        &m_selectedOverlays,
        &m_selectedAuthoredDecals,
    };
    const EditorOverlayMarqueeResult res = SelectVisibleOverlaysInMarquee(
        MarqueeCamera(), m_scene, m_runtime.overlayState, m_runtime.authoredDecalMeshes, query);
    m_selectedOverlays = res.mapIndices;
    m_selectedAuthoredDecals = res.authoredIndices;
    m_selectedOverlay = m_selectedOverlays.empty() ? -1 : m_selectedOverlays.front();
    m_selectedAuthoredDecal =
        m_selectedAuthoredDecals.empty() ? -1 : m_selectedAuthoredDecals.front();
    if (m_selectedOverlays.empty() && !m_selectedAuthoredDecals.empty())
    {
        m_overlaysTab = static_cast<int32_t>(EditorOverlaysTab::Authored);
    }
    else if (!m_selectedOverlays.empty() && m_selectedAuthoredDecals.empty())
    {
        m_overlaysTab = static_cast<int32_t>(EditorOverlaysTab::Level);
    }
}

bool EditorApp::BeginOverlayGizmoDrag(float cursorX, float cursorY)
{
    const auto &decals = m_runtime.overlayState.authoredDecals;
    if (m_editorMode != EditorMode::Overlays || m_selectedAuthoredDecal < 0 ||
        size_t(m_selectedAuthoredDecal) >= decals.size() || m_selectedAuthoredDecals.size() > 1u)
    {
        return false;
    }

    const EditorAuthoredDecal &dec = decals[size_t(m_selectedAuthoredDecal)];
    const EditorGizmoBasis basis = BuildAuthoredDecalGizmoBasis(dec);
    const EditorGizmoHit hit = HitTestEditorGizmo(CameraBasis(), basis, 0u, cursorX, cursorY);
    if (hit.part != EditorGizmoPart::Axis || hit.axis < 0 || hit.axis > 2)
    {
        return false;
    }

    m_overlayGizmoDragging = true;
    m_overlayGizmoAxis = hit.axis;
    m_overlayGizmoStart[0] = cursorX;
    m_overlayGizmoStart[1] = cursorY;
    std::copy_n(hit.dir, 2, m_overlayGizmoDir);
    m_overlayGizmoPixelsPerUnit = hit.pixelsPerUnit;
    std::copy_n(dec.origin, 3, m_overlayGizmoOriginStart);
    return true;
}

void EditorApp::UpdateOverlayGizmoDrag(float cursorX, float cursorY)
{
    auto &decals = m_runtime.overlayState.authoredDecals;
    if (!m_overlayGizmoDragging || m_selectedAuthoredDecal < 0 ||
        size_t(m_selectedAuthoredDecal) >= decals.size() || m_overlayGizmoPixelsPerUnit <= 0.0f)
    {
        return;
    }

    EditorAuthoredDecal &dec = decals[size_t(m_selectedAuthoredDecal)];
    const EditorGizmoBasis basis = BuildAuthoredDecalGizmoBasis(dec);
    const float travelled = (cursorX - m_overlayGizmoStart[0]) * m_overlayGizmoDir[0] +
                            (cursorY - m_overlayGizmoStart[1]) * m_overlayGizmoDir[1];
    const float delta = std::round(travelled / m_overlayGizmoPixelsPerUnit);
    for (int k = 0; k < 3; k++)
    {
        dec.origin[k] = m_overlayGizmoOriginStart[k] + delta * basis.axes[m_overlayGizmoAxis][k];
    }
    m_runtime.RebuildAuthoredDecalCache();
}

void EditorApp::FinishOverlayGizmoDrag(bool kept)
{
    if (!m_overlayGizmoDragging)
    {
        return;
    }
    m_overlayGizmoDragging = false;
    auto &decals = m_runtime.overlayState.authoredDecals;
    if (m_selectedAuthoredDecal < 0 || size_t(m_selectedAuthoredDecal) >= decals.size())
    {
        return;
    }
    EditorAuthoredDecal &dec = decals[size_t(m_selectedAuthoredDecal)];
    if (!kept)
    {
        std::copy_n(m_overlayGizmoOriginStart, 3, dec.origin);
        m_runtime.RebuildAuthoredDecalCache();
    }
    else
    {
        MarkOverlaysEdited(dec.promoteToTraced);
    }
}

bool EditorApp::BeginOverlayGrab()
{
    const auto &decals = m_runtime.overlayState.authoredDecals;
    if (m_editorMode != EditorMode::Overlays || m_selectedAuthoredDecal < 0 ||
        size_t(m_selectedAuthoredDecal) >= decals.size() || m_selectedAuthoredDecals.size() > 1u)
    {
        return false;
    }

    const EditorAuthoredDecal &dec = decals[size_t(m_selectedAuthoredDecal)];
    float sx = 0.0f;
    float sy = 0.0f;
    if (!ProjectPoint(dec.origin, sx, sy) ||
        std::hypot(m_ui.MouseX() - sx, m_ui.MouseY() - sy) > kEditorGizmoCenterGrabPixels)
    {
        return false;
    }

    m_overlayGrabDragging = true;
    m_overlayGrabMoved = false;
    m_overlayGrabStart[0] = m_ui.MouseX();
    m_overlayGrabStart[1] = m_ui.MouseY();
    std::copy_n(dec.origin, 3, m_overlayGrabOriginStart);
    std::copy_n(dec.normal, 3, m_overlayGrabNormalStart);
    std::copy_n(dec.tangent, 3, m_overlayGrabTangentStart);
    return true;
}

void EditorApp::UpdateOverlayGrab()
{
    auto &decals = m_runtime.overlayState.authoredDecals;
    if (!m_overlayGrabDragging || m_selectedAuthoredDecal < 0 ||
        size_t(m_selectedAuthoredDecal) >= decals.size())
    {
        return;
    }
    if (!m_looking)
    {
        const float travel = std::abs(m_ui.MouseX() - m_overlayGrabStart[0]) +
                             std::abs(m_ui.MouseY() - m_overlayGrabStart[1]);
        if (travel < kOverlayGizmoClickEpsilon)
        {
            return;
        }
    }

    float dir[3] = {};
    if (!CursorDirection(dir))
    {
        return;
    }
    m_overlayGrabMoved = true;
    EditorAuthoredDecal &dec = decals[size_t(m_selectedAuthoredDecal)];
    const EditorFacePick hit = PickSceneFace(m_scene, m_cameraPosition, dir, &m_materials);
    if (hit.surface >= 0 && size_t(hit.surface) < m_scene.surfaces.size())
    {
        std::copy_n(hit.point, 3, dec.origin);
        const EditorSurface &surf = m_scene.surfaces[size_t(hit.surface)];
        if (hit.face >= 0 && size_t(hit.face) < surf.faces.size())
        {
            std::copy_n(surf.faces[size_t(hit.face)].normal, 3, dec.normal);
        }
        float side[3] = {};
        float up[3] = {};
        float fwd[3] = {};
        ViewBasis(side, up, fwd);
        ComputeDefaultDecalTangent(dec.normal, side, dec.tangent);
    }
    else
    {
        for (int k = 0; k < 3; k++)
        {
            dec.origin[k] = m_cameraPosition[k] + dir[k] * 128.0f;
        }
    }
    m_runtime.RebuildAuthoredDecalCache();
}

void EditorApp::FinishOverlayGrab(bool kept)
{
    if (!m_overlayGrabDragging)
    {
        return;
    }
    const bool moved = m_overlayGrabMoved;
    m_overlayGrabDragging = false;
    m_overlayGrabMoved = false;
    auto &decals = m_runtime.overlayState.authoredDecals;
    if (m_selectedAuthoredDecal < 0 || size_t(m_selectedAuthoredDecal) >= decals.size())
    {
        return;
    }
    EditorAuthoredDecal &dec = decals[size_t(m_selectedAuthoredDecal)];
    if (!kept)
    {
        std::copy_n(m_overlayGrabOriginStart, 3, dec.origin);
        std::copy_n(m_overlayGrabNormalStart, 3, dec.normal);
        std::copy_n(m_overlayGrabTangentStart, 3, dec.tangent);
        m_runtime.RebuildAuthoredDecalCache();
    }
    else if (moved)
    {
        MarkOverlaysEdited(dec.promoteToTraced);
    }
}

void EditorApp::CopySelectedAuthoredDecal()
{
    const auto &decals = m_runtime.overlayState.authoredDecals;
    if (m_selectedAuthoredDecal < 0 || size_t(m_selectedAuthoredDecal) >= decals.size())
    {
        return;
    }
    m_authoredDecalClipboard = decals[size_t(m_selectedAuthoredDecal)];
    m_hasAuthoredDecalClipboard = true;
    Notify("Copied authored decal");
}

void EditorApp::PasteCopiedAuthoredDecal()
{
    if (!m_hasAuthoredDecalClipboard)
    {
        return;
    }
    EditorAuthoredDecal copy = m_authoredDecalClipboard;
    copy.name = UniqueAuthoredDecalName(m_runtime.overlayState.authoredDecals, copy.texture);
    if (m_hasPickPoint)
    {
        std::copy_n(m_pickPoint, 3, copy.origin);
    }
    else
    {
        copy.origin[0] += 8.0f;
    }
    m_runtime.overlayState.authoredDecals.push_back(copy);
    m_runtime.RebuildAuthoredDecalCache();
    m_selectedAuthoredDecal = int32_t(m_runtime.overlayState.authoredDecals.size()) - 1;
    m_selectedAuthoredDecals = { m_selectedAuthoredDecal };
    m_overlaysTab = static_cast<int32_t>(EditorOverlaysTab::Authored);
    MarkOverlaysEdited(copy.promoteToTraced);
    Notify("Pasted authored decal");
}

void EditorApp::DuplicateSelectedAuthoredDecals()
{
    std::vector<int32_t> targets;
    ResolveMultiSelectTargets(m_selectedAuthoredDecal, m_selectedAuthoredDecals,
                              m_runtime.overlayState.authoredDecals.size(), targets);
    if (targets.empty())
    {
        return;
    }
    std::vector<int32_t> created;
    bool anyPromoted = false;
    for (int32_t idx : targets)
    {
        EditorAuthoredDecal copy = m_runtime.overlayState.authoredDecals[size_t(idx)];
        copy.name = UniqueAuthoredDecalName(m_runtime.overlayState.authoredDecals, copy.texture);
        float u[3] = {};
        float v[3] = {};
        float n[3] = {};
        BuildEditorAuthoredDecalBasis(copy.normal, copy.tangent, copy.rotationDeg, u, v, n);
        for (int k = 0; k < 3; k++)
        {
            copy.origin[k] += u[k] * 8.0f;
        }
        m_runtime.overlayState.authoredDecals.push_back(copy);
        created.push_back(int32_t(m_runtime.overlayState.authoredDecals.size()) - 1);
        anyPromoted |= copy.promoteToTraced;
    }
    m_runtime.RebuildAuthoredDecalCache();
    m_selectedAuthoredDecals = created;
    m_selectedAuthoredDecal = created.empty() ? -1 : created.front();
    MarkOverlaysEdited(anyPromoted);
    Notify("Duplicated authored decal(s)");
}

void EditorApp::RemoveSelectedOverlaysOrDecals()
{
    bool changed = false;
    bool staticChanged = false;
    if (m_overlaysTab == static_cast<int32_t>(EditorOverlaysTab::Authored) ||
        m_selectedAuthoredDecal >= 0 || !m_selectedAuthoredDecals.empty())
    {
        std::vector<int32_t> targets;
        ResolveMultiSelectTargets(m_selectedAuthoredDecal, m_selectedAuthoredDecals,
                                  m_runtime.overlayState.authoredDecals.size(), targets);
        std::sort(targets.rbegin(), targets.rend());
        auto &decals = m_runtime.overlayState.authoredDecals;
        for (int32_t idx : targets)
        {
            staticChanged |= decals[size_t(idx)].promoteToTraced;
            decals.erase(decals.begin() + idx);
            changed = true;
        }
        if (changed)
        {
            m_runtime.RebuildAuthoredDecalCache();
            m_selectedAuthoredDecal =
                decals.empty() ? -1 : std::min(targets.back(), int32_t(decals.size()) - 1);
            if (m_selectedAuthoredDecal >= 0)
            {
                m_selectedAuthoredDecals = { m_selectedAuthoredDecal };
            }
            else
            {
                m_selectedAuthoredDecals.clear();
            }
        }
    }

    std::vector<int32_t> mapTargets;
    ResolveMultiSelectTargets(m_selectedOverlay, m_selectedOverlays,
                              m_runtime.BaseOverlaySurfaceCount(), mapTargets);
    if (!mapTargets.empty())
    {
        ApplyBatchMapOverlayVisibility(m_scene, m_runtime.overlayState, mapTargets,
                                       EditorOverlayVisibility::Deleted, staticChanged);
        changed = true;
    }
    if (changed)
    {
        MarkOverlaysEdited(staticChanged);
    }
}

void EditorApp::ToggleHideSelectedOverlaysOrDecals()
{
    bool changed = false;
    bool staticChanged = false;
    if (!m_selectedAuthoredDecals.empty() || m_selectedAuthoredDecal >= 0)
    {
        std::vector<int32_t> targets;
        ResolveMultiSelectTargets(m_selectedAuthoredDecal, m_selectedAuthoredDecals,
                                  m_runtime.overlayState.authoredDecals.size(), targets);
        for (int32_t idx : targets)
        {
            EditorAuthoredDecal &dec = m_runtime.overlayState.authoredDecals[size_t(idx)];
            dec.enabled = !dec.enabled;
            staticChanged |= dec.promoteToTraced;
            changed = true;
        }
    }

    std::vector<int32_t> mapTargets;
    ResolveMultiSelectTargets(m_selectedOverlay, m_selectedOverlays,
                              m_runtime.BaseOverlaySurfaceCount(), mapTargets);
    for (int32_t idx : mapTargets)
    {
        const EditorResolvedOverlayState res =
            ResolveEditorOverlayInstanceState(m_scene, m_runtime.overlayState, size_t(idx));
        const EditorOverlayVisibility nextVis = res.effectiveVisible
                                                    ? EditorOverlayVisibility::Hidden
                                                    : EditorOverlayVisibility::Visible;
        EditorOverlayInstanceOverride &ov =
            GetOrCreateEditorOverlayOverride(m_scene, m_runtime.overlayState, size_t(idx));
        staticChanged |= ov.promoteToTraced;
        ov.visibility = nextVis;
        changed = true;
    }
    if (changed)
    {
        PruneIdentityOverlayOverrides(m_runtime.overlayState);
        MarkOverlaysEdited(staticChanged);
    }
}

void EditorApp::FocusSelectedOverlayOrDecal()
{
    float target[3] = {};
    float dist = 96.0f;
    bool haveTarget = false;
    if (m_selectedAuthoredDecal >= 0 &&
        size_t(m_selectedAuthoredDecal) < m_runtime.overlayState.authoredDecals.size())
    {
        const EditorAuthoredDecal &dec =
            m_runtime.overlayState.authoredDecals[size_t(m_selectedAuthoredDecal)];
        std::copy_n(dec.origin, 3, target);
        dist = std::max(64.0f, std::max(dec.width, dec.height) * 1.5f);
        haveTarget = true;
    }
    else if (m_selectedOverlay >= 0 &&
             size_t(m_selectedOverlay) < m_runtime.BaseOverlaySurfaceCount())
    {
        const EditorOverlaySurface &surf = m_scene.overlaySurfaces[size_t(m_selectedOverlay)];
        if (surf.hasBounds)
        {
            std::copy_n(surf.center, 3, target);
            const float dx = surf.boundsMax[0] - surf.boundsMin[0];
            const float dy = surf.boundsMax[1] - surf.boundsMin[1];
            const float dz = surf.boundsMax[2] - surf.boundsMin[2];
            dist = std::max(64.0f, std::sqrt(dx * dx + dy * dy + dz * dz) * 1.25f);
            haveTarget = true;
        }
    }
    if (!haveTarget)
    {
        return;
    }

    m_cameraPosition[0] = target[0] - dist * 0.7f;
    m_cameraPosition[1] = target[1] - dist * 0.7f;
    m_cameraPosition[2] = target[2] + dist * 0.45f;
    const float dx = target[0] - m_cameraPosition[0];
    const float dy = target[1] - m_cameraPosition[1];
    const float dz = target[2] - m_cameraPosition[2];
    const float horiz = std::hypot(dx, dy);
    m_cameraYaw = std::atan2(dy, dx) * (180.0f / 3.14159265358979323846f);
    m_cameraPitch = std::atan2(dz, std::max(1.0e-4f, horiz)) * (180.0f / 3.14159265358979323846f);
}
