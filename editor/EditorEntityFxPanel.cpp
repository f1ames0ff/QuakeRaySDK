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
#include "EditorFxWidgets.h"
#include "EditorGui.h"
#include "EditorNativeEffectPreview.h"
#include "EditorSession.h"
#include "EditorViewport.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace
{

std::string LowerEff(std::string s)
{
    for (char &c : s)
    {
        if (c >= 'A' && c <= 'Z')
        {
            c = char(c - 'A' + 'a');
        }
    }
    return s;
}

std::string NormalizeMatchKeyEff(const std::string &s)
{
    std::string out = LowerEff(s);
    for (char &c : out)
    {
        if (c == '\\')
        {
            c = '/';
        }
    }
    while (out.size() >= 2 && out[0] == '.' && out[1] == '/')
    {
        out.erase(0, 2);
    }
    return out;
}

std::string UniqueBindingName(const std::vector<qray::fx::EffectBinding> &list,
                              const std::string &baseName)
{
    const std::string base = baseName.empty() ? std::string("effect") : baseName;
    auto exists = [&](const std::string &cand) {
        const std::string low = LowerEff(cand);
        for (const qray::fx::EffectBinding &b : list)
        {
            if (LowerEff(b.name) == low)
            {
                return true;
            }
        }
        return false;
    };
    if (!exists(base))
    {
        return base;
    }
    for (int i = 2; i < 1000; ++i)
    {
        const std::string cand = base + "_" + std::to_string(i);
        if (!exists(cand))
        {
            return cand;
        }
    }
    return base;
}

std::string UniqueRecipeName(const std::vector<qray::fx::EffectRecipe> &list,
                             const std::string &baseName)
{
    const std::string base = baseName.empty() ? std::string("New_Recipe") : baseName;
    auto exists = [&](const std::string &cand) {
        const std::string low = LowerEff(cand);
        for (const qray::fx::EffectRecipe &r : list)
        {
            if (LowerEff(r.name) == low)
            {
                return true;
            }
        }
        return false;
    };
    if (!exists(base))
    {
        return base;
    }
    for (int i = 2; i < 1000; ++i)
    {
        const std::string cand = base + "_" + std::to_string(i);
        if (!exists(cand))
        {
            return cand;
        }
    }
    return base;
}

void SanitizeSingleLineEff(std::string &s)
{
    for (char &c : s)
    {
        if (c == '\r' || c == '\n' || c == '#')
        {
            c = ' ';
        }
    }
}

void NormalizeDirEff(float dir[3])
{
    const float len = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
    if (len > 1e-5f)
    {
        dir[0] /= len;
        dir[1] /= len;
        dir[2] /= len;
    }
    else
    {
        dir[0] = 1.0f;
        dir[1] = 0.0f;
        dir[2] = 0.0f;
    }
}

ImU32 SlotTypeAccent(qray::fx::EffectSlotType type, bool enabled)
{
    const int a = enabled ? 240 : 110;
    switch (type)
    {
    case qray::fx::EffectSlotType::GpuParticles:
        return IM_COL32(255, 156, 64, a);
    case qray::fx::EffectSlotType::VolumetricSmoke:
        return IM_COL32(168, 196, 224, a);
    case qray::fx::EffectSlotType::Distortion:
        return IM_COL32(118, 224, 255, a);
    case qray::fx::EffectSlotType::LightFlash:
    default:
        return IM_COL32(255, 232, 108, a);
    }
}

const char *SlotTypeDisplayLabel(qray::fx::EffectSlotType type)
{
    switch (type)
    {
    case qray::fx::EffectSlotType::GpuParticles:
        return "GPU Particles";
    case qray::fx::EffectSlotType::VolumetricSmoke:
        return "Volumetric Smoke";
    case qray::fx::EffectSlotType::Distortion:
        return "Distortion";
    case qray::fx::EffectSlotType::LightFlash:
    default:
        return "Light Flash";
    }
}

struct EntityFxPreviewMotion
{
    float velocity[3] = {};
    float simulatedTravelMeters = -1.0f;
};

EntityFxPreviewMotion ComputeEntityFxPreviewMotion(int32_t motionMode, double simTime, float speed,
                                                   float dt, const EditorCameraBasis &cam,
                                                   const EntityFxPreviewFrame &frame,
                                                   float outOffsetUnits[3])
{
    EntityFxPreviewMotion out;
    outOffsetUnits[0] = outOffsetUnits[1] = outOffsetUnits[2] = 0.0f;
    const float s = frame.visualScale;
    const float rgt[3] = { cam.right[0], cam.right[1], cam.right[2] };
    const float up[3] = { cam.up[0], cam.up[1], cam.up[2] };
    if (motionMode == 1) // Wind Tunnel: model stays steady, wind/trail streams along -modelForward.
    {
        for (int a = 0; a < 3; ++a)
        {
            out.velocity[a] = frame.forward[a] * speed * s;
        }
        out.simulatedTravelMeters = speed * dt;
    }
    else if (motionMode == 2) // Orbit Flight: model and effect move together.
    {
        const float ang = float(simTime) * speed * 1.6f;
        const float rad = 0.18f;
        const float u = rad * std::cos(ang);
        const float v = rad * std::sin(ang) * 0.7f;
        const float radUnits = s * kEditorUnitsPerMeter;
        for (int a = 0; a < 3; ++a)
        {
            outOffsetUnits[a] = (rgt[a] * u + up[a] * v) * radUnits;
            out.velocity[a] = (rgt[a] * (-std::sin(ang)) + up[a] * (std::cos(ang) * 0.7f)) *
                              (rad * speed * 1.6f * s);
        }
    }
    else if (motionMode == 3) // Oscillate: model and effect oscillate together.
    {
        const float ang = float(simTime) * speed * 1.8f;
        const float amp = 0.15f;
        const float radUnits = s * kEditorUnitsPerMeter;
        for (int a = 0; a < 3; ++a)
        {
            outOffsetUnits[a] = up[a] * (amp * std::sin(ang) * radUnits);
            out.velocity[a] = up[a] * (amp * speed * 1.8f * std::cos(ang) * s);
        }
    }
    else // Stationary
    {
        out.simulatedTravelMeters = 0.0f;
    }
    return out;
}

struct Circle3DStyle
{
    ImU32 color = 0;
    float thickness = 1.0f;
    int segs = 16;
};

void DrawClippedSegFx(ImDrawList *draw, const EditorCameraBasis &cam, const float a[3],
                      const float b[3], ImU32 color, float thickness)
{
    float seg[4] = {};
    if (ProjectClippedEdge(cam, a, b, seg))
    {
        draw->AddLine(ImVec2(seg[0], seg[1]), ImVec2(seg[2], seg[3]), color, thickness);
    }
}

void DrawCircle3DFx(ImDrawList *draw, const EditorCameraBasis &cam, const float center[3],
                    const float u[3], const float v[3], float radius, const Circle3DStyle &style)
{
    for (int i = 0; i < style.segs; ++i)
    {
        const float a0 = 6.2831853f * float(i) / float(style.segs);
        const float a1 = 6.2831853f * float(i + 1) / float(style.segs);
        float p0[3] = {};
        float p1[3] = {};
        for (int k = 0; k < 3; ++k)
        {
            p0[k] = center[k] + radius * (std::cos(a0) * u[k] + std::sin(a0) * v[k]);
            p1[k] = center[k] + radius * (std::cos(a1) * u[k] + std::sin(a1) * v[k]);
        }
        DrawClippedSegFx(draw, cam, p0, p1, style.color, style.thickness);
    }
}

bool SameModelKey(const std::string &a, const std::string &b)
{
    const std::string na = NormalizeMatchKeyEff(a);
    const std::string nb = NormalizeMatchKeyEff(b);
    if (na == nb)
    {
        return true;
    }
    if (na.empty() || nb.empty())
    {
        return false;
    }
    return NormalizeMatchKeyEff(std::filesystem::path(na).filename().string()) ==
           NormalizeMatchKeyEff(std::filesystem::path(nb).filename().string());
}

} // namespace

std::string EditorApp::EffectsFingerprint() const
{
    qray::fx::EntityEffectsDocument doc;
    doc.version = 1;
    doc.bindings = m_entityFx.bindings;
    return qray::fx::FormatEntityEffectsYaml(doc);
}

bool EditorApp::HasUnsavedEffectsChanges() const
{
    return m_sceneLoaded && m_entityFx.bindings != m_entityFx.baselineBindings;
}

void EditorApp::LoadEffectsSession()
{
    std::string error;
    m_entityFx.baseDoc = qray::fx::EntityEffectsDocument{};
    m_entityFx.activeDoc = qray::fx::EntityEffectsDocument{};
    m_entityFx.baseEffectsPath = ResolveEditorBaseEffectsYamlPath(
        m_sessionPaths.effects, m_gamePath, m_initialGamePath);
    if (!m_entityFx.baseEffectsPath.empty())
    {
        std::string baseErr;
        const std::string baseText = [&]() {
            std::ifstream f(m_entityFx.baseEffectsPath, std::ios::binary);
            std::string s((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            return s;
        }();
        if (!baseText.empty())
        {
            qray::fx::ParseEntityEffectsYaml(baseText, m_entityFx.baseDoc, &baseErr);
        }
    }
    m_effectPresets.clear();
    m_globalEffectBindings.clear();
    {
        std::ifstream f(m_sessionPaths.effects, std::ios::binary);
        if (f.good())
        {
            std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            if (!text.empty())
            {
                if (!qray::fx::ParseEntityEffectsYaml(text, m_entityFx.activeDoc, &error))
                {
                    PrintMessage(("entity fx: " + error).c_str(), this);
                }
                ReadEditorGlobalEffectsYaml(text, m_effectPresets, m_globalEffectBindings);
            }
        }
    }
    m_effectsFingerprint = RenderEditorGlobalEffectsYaml(m_effectPresets, m_globalEffectBindings);
    m_effectsTouched = false;
    const qray::fx::EntityEffectsDocument merged =
        qray::fx::MergeEntityEffectsDocuments(m_entityFx.baseDoc, m_entityFx.activeDoc);
    m_entityFx.bindings = merged.bindings;
    m_entityFx.baselineBindings = m_entityFx.bindings;
    m_entityFx.hasLoadedSession = true;

    m_runtime.ConfigureEntityEffectsWatchPaths(
        m_sessionPaths.effects, m_entityFx.baseEffectsPath);

    // Load built-in + user recipes from qray.fx_recipes.yaml.
    m_entityFx.builtInRecipes = qray::fx::MakeBuiltInEffectRecipes();
    m_entityFx.userRecipesDoc = qray::fx::EffectRecipeDocument{};
    {
        std::ifstream f(m_sessionPaths.fxRecipes, std::ios::binary);
        if (f.good())
        {
            std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            if (!text.empty())
            {
                qray::fx::ParseEffectRecipeDocumentYaml(text, m_entityFx.userRecipesDoc, &error);
            }
        }
    }
    const qray::fx::EffectRecipeDocument mergedRecipes = qray::fx::MergeRecipeDocuments(
        qray::fx::EffectRecipeDocument{ 1, m_entityFx.builtInRecipes }, m_entityFx.userRecipesDoc);
    m_entityFx.recipes = mergedRecipes.recipes;
    if (!m_entityFx.recipes.empty() &&
        (m_entityFx.selectedRecipe < 0 ||
         size_t(m_entityFx.selectedRecipe) >= m_entityFx.recipes.size()))
    {
        m_entityFx.selectedRecipe = 0;
    }
    m_entityFx.recipeEditing = false;
    m_entityFx.catalogDirty = true;
    m_entityFx.previewDocDirty = true;
    m_entityFx.mapDocDirty = true;
    m_entityFx.previewRuntime.Reset();
    ResetNativeEntityFxPreviewState(true);

    if (!m_entityFx.bindings.empty())
    {
        m_entityFx.selectedBinding = std::clamp(m_entityFx.selectedBinding, 0,
                                                int32_t(m_entityFx.bindings.size()) - 1);
        m_entityFx.selectedSlot = std::clamp(
            m_entityFx.selectedSlot, -1,
            int32_t(m_entityFx.bindings[size_t(m_entityFx.selectedBinding)].slots.size()) - 1);
    }
    else
    {
        m_entityFx.selectedBinding = -1;
        m_entityFx.selectedSlot = -1;
    }

    PrintMessage(("entity fx: " + m_sessionPaths.effects + " (" +
                  std::to_string(m_entityFx.bindings.size()) + " binding(s), " +
                  std::to_string(m_entityFx.recipes.size()) + " recipe(s))")
                     .c_str(),
                 this);
}

bool EditorApp::SaveEffectsSession()
{
    if (m_sessionPaths.effects.empty())
    {
        return false;
    }
    std::string error;
    std::error_code ec;
    if (std::filesystem::is_regular_file(std::filesystem::path(m_sessionPaths.effects), ec))
    {
        if (!CopyEditorFile(m_sessionPaths.effects, m_sessionPaths.effectsBackup, error))
        {
            PrintMessage(("entity fx: " + error).c_str(), this);
            return false;
        }
    }
    qray::fx::EntityEffectsDocument doc;
    doc.version = 1;
    doc.bindings = m_entityFx.bindings;
    const std::string text = qray::fx::FormatEntityEffectsYaml(doc);
    if (!WriteEditorFile(m_sessionPaths.effects, text, error))
    {
        PrintMessage(("entity fx: " + error).c_str(), this);
        Notify(error);
        return false;
    }
    m_entityFx.activeDoc = doc;
    m_entityFx.baselineBindings = m_entityFx.bindings;
    m_effectsFingerprint = RenderEditorGlobalEffectsYaml(m_effectPresets, m_globalEffectBindings);
    m_effectsTouched = false;
    m_runtime.ConfigureEntityEffectsWatchPaths(m_sessionPaths.effects,
                                               m_entityFx.baseEffectsPath);
    m_entityFx.mapDocDirty = true;
    PrintMessage(("entity fx: saved " + m_sessionPaths.effects).c_str(), this);
    return true;
}

void EditorApp::MarkEntityFxEdited(bool rebuildPreview)
{
    if (rebuildPreview)
    {
        m_entityFx.previewDocDirty = true;
    }
    m_entityFx.mapDocDirty = true;
    m_entityFx.catalogDirty = true;
    if (m_playProcess.handle != 0 && m_entityFx.liveSyncPlayLevel && m_entityFx.autoSaveLive)
    {
        m_entityFx.pendingAutoSave = true;
        m_entityFx.pendingAutoSaveTime = m_frameTimeSeconds + 0.15;
    }
    else
    {
        m_sessionDirty = true;
    }
}

void EditorApp::ProcessPendingEntityFxAutoSave()
{
    if (!m_entityFx.pendingAutoSave)
    {
        return;
    }
    if (m_frameTimeSeconds < m_entityFx.pendingAutoSaveTime)
    {
        return;
    }
    m_entityFx.pendingAutoSave = false;
    const bool ok = SaveEffectsSession();
    m_entityFx.statusNotice = ok ? "Live-saved qray.effects.yaml" : "Live-save failed";
    m_entityFx.statusNoticeTime = m_frameTimeSeconds;
    if (ok)
    {
        Notify("live-saved qray.effects.yaml");
    }
}

void EditorApp::AddEntityFxCatalogItem(const EditorApp::EntityFxCatalogItem &item)
{
    if (item.matchKey.empty())
    {
        return;
    }
    const std::string key = std::to_string(int(item.section)) + "|" +
                            std::to_string(int(item.matchType)) + "|" +
                            NormalizeMatchKeyEff(item.matchKey);
    for (EntityFxCatalogItem &existing : m_entityFx.catalog)
    {
        const std::string ekey = std::to_string(int(existing.section)) + "|" +
                                 std::to_string(int(existing.matchType)) + "|" +
                                 NormalizeMatchKeyEff(existing.matchKey);
        if (ekey == key)
        {
            if (existing.previewModel.empty() && !item.previewModel.empty())
            {
                existing.previewModel = item.previewModel;
            }
            return;
        }
    }
    m_entityFx.catalog.push_back(item);
}

void EditorApp::AppendEntityFxBuiltInCatalog()
{
    struct BuiltInEntry
    {
        const char *display;
        const char *category;
        const char *match;
        qray::fx::EffectMatchType type;
        qray::fx::EffectBindingSection section;
        const char *defaultEvent;
        const char *previewModel;
    };
    static constexpr BuiltInEntry kEntries[] = {
        { "projectile_fireball", "Entity", "projectile_fireball", qray::fx::EffectMatchType::Classname,
          qray::fx::EffectBindingSection::EntityFx, "", "" },
        { "rocket", "Entity", "rocket", qray::fx::EffectMatchType::Classname,
          qray::fx::EffectBindingSection::EntityFx, "", "" },
        { "grenade", "Entity", "grenade", qray::fx::EffectMatchType::Classname,
          qray::fx::EffectBindingSection::EntityFx, "", "" },
        { "plasma_ball", "Entity", "plasma_ball", qray::fx::EffectMatchType::Classname,
          qray::fx::EffectBindingSection::EntityFx, "", "" },
        { "rocket.mdl", "Model", "progs/rocket.mdl", qray::fx::EffectMatchType::Model,
          qray::fx::EffectBindingSection::EntityFx, "", "progs/rocket.mdl" },
        { "missile.mdl", "Model", "progs/missile.mdl", qray::fx::EffectMatchType::Model,
          qray::fx::EffectBindingSection::EntityFx, "", "progs/missile.mdl" },
        { "imp_fireball_impact.prt", "Particle Decl", "imp_fireball_impact.prt",
          qray::fx::EffectMatchType::ParticleDecl, qray::fx::EffectBindingSection::EntityFx,
          "impact", "" },
        { "rocket_explosion.prt", "Particle Decl", "rocket_explosion.prt",
          qray::fx::EffectMatchType::ParticleDecl, qray::fx::EffectBindingSection::EntityFx,
          "impact", "" },
        { "enforcer_blaster.prt", "Particle Decl", "enforcer_blaster.prt",
          qray::fx::EffectMatchType::ParticleDecl, qray::fx::EffectBindingSection::EntityFx,
          "muzzle", "" },
        { "fireball impact", "Event", "impact", qray::fx::EffectMatchType::Event,
          qray::fx::EffectBindingSection::EventBinding, "impact", "" },
        { "rocket explosion", "Event", "rocket_explosion", qray::fx::EffectMatchType::Event,
          qray::fx::EffectBindingSection::EventBinding, "impact", "" },
        { "plasma impact", "Event", "plasma_impact", qray::fx::EffectMatchType::Event,
          qray::fx::EffectBindingSection::EventBinding, "impact", "" },
    };
    for (const BuiltInEntry &e : kEntries)
    {
        EntityFxCatalogItem item;
        item.displayName = e.display;
        item.category = e.category;
        item.matchKey = e.match;
        item.matchType = e.type;
        item.section = e.section;
        item.defaultEvent = e.defaultEvent;
        item.previewModel = e.previewModel;
        item.source = "builtin";
        AddEntityFxCatalogItem(item);
    }
}

void EditorApp::AppendEntityFxSceneCatalog()
{
    for (const EditorAliasInstance &inst : m_scene.aliasInstances)
    {
        if (!inst.className.empty())
        {
            EntityFxCatalogItem item;
            item.displayName = inst.className + " (" + inst.modelName + ")";
            item.category = "Entity";
            item.matchKey = inst.className;
            item.matchType = qray::fx::EffectMatchType::Classname;
            item.section = qray::fx::EffectBindingSection::EntityFx;
            item.previewModel = inst.modelName;
            AddEntityFxCatalogItem(item);
        }
        if (!inst.modelName.empty())
        {
            EntityFxCatalogItem item;
            item.displayName = inst.modelName;
            item.category = "Model";
            item.matchKey = inst.modelName;
            item.matchType = qray::fx::EffectMatchType::Model;
            item.section = qray::fx::EffectBindingSection::EntityFx;
            item.previewModel = inst.modelName;
            AddEntityFxCatalogItem(item);
        }
    }
    for (const EditorSpriteMarker &m : m_scene.spriteMarkers)
    {
        if (!m.spriteModel.empty())
        {
            EntityFxCatalogItem item;
            item.displayName = m.spriteModel + " (" + m.className + ")";
            item.category = "Sprite";
            item.matchKey = m.spriteModel;
            item.matchType = qray::fx::EffectMatchType::Model;
            item.section = qray::fx::EffectBindingSection::EntityFx;
            item.previewModel = m.spriteModel;
            AddEntityFxCatalogItem(item);
        }
    }
    for (const EditorLevelEntity &ent : m_scene.levelEntities)
    {
        std::string firstVisibleModel;
        for (const EditorLevelEntityPart &part : ent.parts)
        {
            if (part.hidden || part.modelPath.empty())
            {
                continue;
            }
            const bool isPrt = EndsWithPrtExtension(part.modelPath);
            if (!isPrt && firstVisibleModel.empty())
            {
                firstVisibleModel = part.modelPath;
            }
            EntityFxCatalogItem item;
            item.displayName = part.modelPath;
            item.category = isPrt ? "Particle Decl" : "Model";
            item.matchKey = part.modelPath;
            item.matchType = isPrt ? qray::fx::EffectMatchType::ParticleDecl
                                   : qray::fx::EffectMatchType::Model;
            item.section = qray::fx::EffectBindingSection::EntityFx;
            item.previewModel = isPrt ? std::string{} : part.modelPath;
            AddEntityFxCatalogItem(item);
        }
        if (!ent.className.empty())
        {
            EntityFxCatalogItem item;
            item.displayName =
                firstVisibleModel.empty() ? ent.className : (ent.className + " (" + firstVisibleModel + ")");
            item.category = "Entity";
            item.matchKey = ent.className;
            item.matchType = qray::fx::EffectMatchType::Classname;
            item.section = qray::fx::EffectBindingSection::EntityFx;
            item.previewModel = firstVisibleModel;
            AddEntityFxCatalogItem(item);
        }
    }
}

void EditorApp::RebuildEntityFxCatalog()
{
    m_entityFx.catalog.clear();
    const EditorFormatAdapter *adapter = GetEditorFormatAdapter();
    if (ShouldAppendEntityFxBuiltInCatalog(adapter))
    {
        AppendEntityFxBuiltInCatalog();
    }

    if (adapter != nullptr && adapter->populateEffectCatalog != nullptr)
    {
        std::vector<EditorEffectCatalogEntry> adapterEntries;
        adapter->populateEffectCatalog(m_assets, m_scene, adapterEntries);
        for (const EditorEffectCatalogEntry &e : adapterEntries)
        {
            EntityFxCatalogItem item;
            item.displayName = e.displayName.empty() ? e.matchKey : e.displayName;
            item.category = e.category.empty() ? "Engine Catalog" : e.category;
            item.matchKey = e.matchKey;
            item.matchType = static_cast<qray::fx::EffectMatchType>(
                std::clamp(int(e.matchType), 0, 3));
            item.section = static_cast<qray::fx::EffectBindingSection>(
                std::clamp(int(e.section), 0, 1));
            item.defaultEvent = e.defaultEvent;
            item.previewModel = e.previewModel;
            item.source = e.source;
            AddEntityFxCatalogItem(item);
        }
    }

    AppendEntityFxSceneCatalog();

    for (const EditorAssetCatalogEntry &m : m_modelCatalog)
    {
        EntityFxCatalogItem item;
        item.displayName = m.path;
        item.category = "Model";
        item.matchKey = m.path;
        item.matchType = qray::fx::EffectMatchType::Model;
        item.section = qray::fx::EffectBindingSection::EntityFx;
        item.previewModel = m.path;
        item.source = m.source;
        AddEntityFxCatalogItem(item);
    }
    for (const qray::fx::EffectBinding &b : m_entityFx.bindings)
    {
        EntityFxCatalogItem item;
        item.displayName = (b.name.empty() ? b.match : b.name) + " [" + b.match + "]";
        item.category = (b.section == qray::fx::EffectBindingSection::EventBinding) ? "Event"
                                                                                   : "Configured";
        item.matchKey = b.match;
        item.matchType = b.matchType;
        item.section = b.section;
        item.defaultEvent = b.eventFilter;
        item.previewModel = b.previewModel;
        AddEntityFxCatalogItem(item);
    }

    std::sort(m_entityFx.catalog.begin(), m_entityFx.catalog.end(),
              [](const EntityFxCatalogItem &a, const EntityFxCatalogItem &b) {
                  if (a.category != b.category)
                  {
                      return a.category < b.category;
                  }
                  return a.displayName < b.displayName;
              });
    m_entityFx.catalogDirty = false;
}

int32_t EditorApp::FindModelCatalogIndexForPath(const std::string &modelPath) const
{
    if (modelPath.empty())
    {
        return -1;
    }
    const std::string want = NormalizeMatchKeyEff(modelPath);
    const std::string wantBase = NormalizeMatchKeyEff(std::filesystem::path(want).filename().string());
    for (size_t i = 0; i < m_modelCatalog.size(); ++i)
    {
        const std::string p = NormalizeMatchKeyEff(m_modelCatalog[i].path);
        const std::string base = NormalizeMatchKeyEff(std::filesystem::path(p).filename().string());
        if (p == want || base == want || base == wantBase)
        {
            return int32_t(i);
        }
    }
    return -1;
}

void EditorApp::LoadFallbackEntityFxPreviewModel()
{
    int32_t fallback = -1;
    if (m_selectedModelCatalog >= 0 && size_t(m_selectedModelCatalog) < m_modelCatalog.size())
    {
        fallback = m_selectedModelCatalog;
    }
    else
    {
        for (size_t i = 0; i < m_modelCatalog.size(); ++i)
        {
            if (IsLikelyCharacterCatalogModel(m_modelCatalog[i].path))
            {
                fallback = int32_t(i);
                break;
            }
        }
        if (fallback < 0)
        {
            fallback = 0;
        }
    }
    if (fallback < 0)
    {
        return;
    }
    const std::string fallbackPath = m_modelCatalog[size_t(fallback)].path;
    if (fallbackPath == m_entityFx.previewFailedModel)
    {
        return;
    }
    if (SelectPreviewModel(fallback))
    {
        m_entityFx.previewFailedModel.clear();
    }
    else
    {
        m_entityFx.previewFailedModel = fallbackPath;
    }
}

std::string EditorApp::ResolveEntityFxWantedModelPath(const std::string &modelPath) const
{
    if (!modelPath.empty())
    {
        return modelPath;
    }
    if (m_entityFx.showNativePreview && m_entityFx.nativePreview.hasEffect &&
        !m_entityFx.nativePreview.hidePreviewModel &&
        !m_entityFx.nativePreview.previewModelPath.empty())
    {
        return m_entityFx.nativePreview.previewModelPath;
    }
    if (m_entityFx.selectedBinding >= 0 &&
        size_t(m_entityFx.selectedBinding) < m_entityFx.bindings.size())
    {
        const qray::fx::EffectBinding &b = m_entityFx.bindings[size_t(m_entityFx.selectedBinding)];
        if (!b.previewModel.empty())
        {
            return b.previewModel;
        }
        if (b.matchType == qray::fx::EffectMatchType::Model && !b.match.empty())
        {
            return b.match;
        }
    }
    if (m_entityFx.hasSelectedCatalogItem)
    {
        if (!m_entityFx.selectedCatalogItem.previewModel.empty())
        {
            return m_entityFx.selectedCatalogItem.previewModel;
        }
        if (m_entityFx.selectedCatalogItem.matchType == qray::fx::EffectMatchType::Model &&
            !m_entityFx.selectedCatalogItem.matchKey.empty())
        {
            return m_entityFx.selectedCatalogItem.matchKey;
        }
    }
    return {};
}

bool EditorApp::ShouldRenderEntityFxPreviewModel() const
{
    if (!IsModelPreviewActive())
    {
        return false;
    }
    const std::string wanted = ResolveEntityFxWantedModelPath({});
    const bool hasWantedModel = !wanted.empty() && SameModelKey(m_previewModelPath, wanted);
    const qray::fx::EffectBinding *binding =
        (m_entityFx.selectedBinding >= 0 &&
         size_t(m_entityFx.selectedBinding) < m_entityFx.bindings.size())
            ? &m_entityFx.bindings[size_t(m_entityFx.selectedBinding)]
            : nullptr;
    return !ShouldSuppressEntityFxPreviewModel(hasWantedModel, m_entityFx.nativePreview,
                                               m_entityFx.showNativePreview, binding,
                                               m_entityFx.applyHideInPreview);
}

bool EditorApp::TrySelectEntityFxPreviewModel(const std::string &wanted)
{
    if (wanted.empty())
    {
        return false;
    }
    const int32_t idx = FindModelCatalogIndexForPath(wanted);
    if (idx < 0)
    {
        return false;
    }
    if (SelectPreviewModel(idx))
    {
        m_entityFx.previewFailedModel.clear();
        return true;
    }
    m_entityFx.previewFailedModel = wanted;
    return false;
}

void EditorApp::EnsureEntityFxPreviewModel(const std::string &modelPath)
{
    if (!m_sceneLoaded || m_modelCatalog.empty())
    {
        return;
    }
    const std::string wanted = ResolveEntityFxWantedModelPath(modelPath);
    if (wanted.empty())
    {
        return;
    }
    if (m_previewModelLoaded && SameModelKey(m_previewModelPath, wanted))
    {
        return;
    }
    if (wanted == m_entityFx.previewFailedModel)
    {
        return;
    }
    TrySelectEntityFxPreviewModel(wanted);
}

void EditorApp::ResetNativeEntityFxPreviewState(bool bumpGeneration)
{
    m_entityFx.nativePreview = EditorNativeEffectFrame{};
    m_entityFx.nativeReferenceRadiusUnits = 16.0f;
    m_entityFx.nativeLastEventSimTime = -1.0;
    m_entityFx.nativeResetRequested = true;
    m_entityFx.nativeAutoTriggeredForSelection = false;
    if (bumpGeneration)
    {
        ++m_entityFx.nativeSelectionGeneration;
    }
}

void EditorApp::SelectEntityFxBinding(int32_t idx, bool updatePreviewModel)
{
    const bool bindingChanged = (idx != m_entityFx.selectedBinding);
    if (idx < 0 || size_t(idx) >= m_entityFx.bindings.size())
    {
        m_entityFx.selectedBinding = -1;
        m_entityFx.selectedSlot = -1;
        m_entityFx.previewDocDirty = true;
        if (bindingChanged)
        {
            ResetNativeEntityFxPreviewState(true);
        }
        return;
    }
    m_entityFx.selectedBinding = idx;
    const qray::fx::EffectBinding &b = m_entityFx.bindings[size_t(idx)];
    m_entityFx.selectedSlot = b.slots.empty() ? -1 : 0;
    m_entityFx.previewRuntime.Reset();
    m_entityFx.previewHasPrevOrigin = false;
    m_entityFx.previewDocDirty = true;
    if (bindingChanged)
    {
        ResetNativeEntityFxPreviewState(true);
    }
    if (updatePreviewModel)
    {
        if (!b.previewModel.empty())
        {
            EnsureEntityFxPreviewModel(b.previewModel);
        }
        else if (b.matchType == qray::fx::EffectMatchType::Model)
        {
            EnsureEntityFxPreviewModel(b.match);
        }
    }
}

bool EditorApp::IsEntityFxPreviewActive() const
{
    return m_sceneLoaded && !m_choosingMode && m_editorMode == EditorMode::Effects &&
           IsEditorEffectsEntityTab(m_effectsTab);
}

bool EditorApp::IsLiveSyncPlayProcess() const
{
    return m_playProcess.handle != 0 && m_entityFx.liveSyncPlayLevel;
}

uint32_t EditorApp::PreviewClusterAtMeters(const float posMeters[3], void *user)
{
    const auto *app = static_cast<const EditorApp *>(user);
    if (!app || !posMeters)
    {
        return 0u;
    }
    const float pt[3] = {
        posMeters[0] * kEditorUnitsPerMeter,
        posMeters[1] * kEditorUnitsPerMeter,
        posMeters[2] * kEditorUnitsPerMeter,
    };
    const uint32_t cluster = ResolveEditorLightCluster(app->m_runtime.scene, pt);
    return cluster == QR_CLUSTER_NONE ? 0u : cluster;
}

bool EditorApp::PreviewPointInSolidMeters(const float posMeters[3], void *user)
{
    const auto *app = static_cast<const EditorApp *>(user);
    if (!app || !posMeters || app->m_runtime.scene.nodes.empty())
    {
        return false;
    }
    const float pt[3] = {
        posMeters[0] * kEditorUnitsPerMeter,
        posMeters[1] * kEditorUnitsPerMeter,
        posMeters[2] * kEditorUnitsPerMeter,
    };
    const int32_t leaf = FindEditorSceneLeafAtPoint(app->m_runtime.scene, pt);
    if (leaf < 0 || size_t(leaf) >= app->m_runtime.scene.worldClusters.contents.size())
    {
        return false;
    }
    return app->m_runtime.scene.worldClusters.contents[size_t(leaf)] == -2; // CONTENTS_SOLID
}

QrMaterial EditorApp::PreviewResolveTextureMaterial(const char *texturePath, void *user)
{
    auto *app = static_cast<EditorApp *>(user);
    if (!app || app->m_instance == nullptr)
    {
        return QR_NO_MATERIAL;
    }
    return app->m_runtime.ResolveParticleTextureMaterial(app->m_instance, &app->m_assets,
                                                         texturePath);
}

void EditorApp::SyncEntityFxRuntime()
{
    if (!m_entityFx.previewCallbacksBound)
    {
        qray::fx::EntityEffectHostCallbacks cb;
        cb.pointInSolid = &EditorApp::PreviewPointInSolidMeters;
        cb.clusterAt = &EditorApp::PreviewClusterAtMeters;
        cb.resolveTextureMaterial = &EditorApp::PreviewResolveTextureMaterial;
        cb.user = this;
        m_entityFx.previewRuntime.SetHostCallbacks(cb);
        m_entityFx.previewCallbacksBound = true;
    }
    if (!m_entityFx.previewDocDirty)
    {
        return;
    }
    qray::fx::EntityEffectsDocument previewDoc;
    previewDoc.version = 1;
    if (m_entityFx.selectedBinding >= 0 &&
        size_t(m_entityFx.selectedBinding) < m_entityFx.bindings.size())
    {
        const qray::fx::EffectBinding &b = m_entityFx.bindings[size_t(m_entityFx.selectedBinding)];
        if (b.enabled)
        {
            previewDoc.bindings.push_back(b);
        }
    }
    m_entityFx.previewRuntime.SetDocument(previewDoc);
    m_entityFx.syncedPreviewDoc = previewDoc;
    m_entityFx.previewDocDirty = false;
}

void EditorApp::SyncMapEntityEffectsDocument()
{
    if (!m_entityFx.mapDocDirty)
    {
        return;
    }
    qray::fx::EntityEffectsDocument liveDoc;
    liveDoc.version = 1;
    liveDoc.bindings = m_entityFx.bindings;
    m_runtime.entityEffectsRuntime.SetDocument(liveDoc);
    m_entityFx.mapDocDirty = false;
    m_runtime.particlesDirty = true;
}

void EditorApp::StepMapEntityEffects(float deltaSeconds)
{
    if (IsEntityFxPreviewActive())
    {
        if (!m_entityFx.wasPreviewActive)
        {
            m_runtime.entityEffectsRuntime.Reset();
            m_runtime.particlesDirty = true;
            m_entityFx.wasPreviewActive = true;
        }
        return;
    }
    if (m_entityFx.wasPreviewActive)
    {
        m_runtime.entityEffectsRuntime.Reset();
        m_runtime.particlesDirty = true;
        m_entityFx.wasPreviewActive = false;
    }
    SyncMapEntityEffectsDocument();
    if (!m_runtime.entityEffectsRuntime.HasActiveEffects())
    {
        return;
    }
    std::vector<qray::fx::EntityObservation> obs;
    obs.reserve(m_scene.aliasInstances.size() + m_scene.spriteMarkers.size() +
                m_scene.levelEntities.size());
    for (size_t i = 0; i < m_scene.aliasInstances.size(); ++i)
    {
        const EditorAliasInstance &inst = m_scene.aliasInstances[i];
        if (!m_runtime.entityEffectsRuntime.HasBindingFor(
                qray::fx::EffectBindingSection::EntityFx, inst.className.c_str(),
                inst.modelName.c_str(), nullptr))
        {
            continue;
        }
        qray::fx::EntityObservation o = {};
        o.instanceId = inst.uniqueID != 0u ? inst.uniqueID : (0x100000ull + uint64_t(i));
        o.classname = inst.className.c_str();
        o.model = inst.modelName.c_str();
        for (int a = 0; a < 3; ++a)
        {
            o.origin[a] = inst.origin[a] / kEditorUnitsPerMeter;
            o.prevOrigin[a] = o.origin[a];
        }
        o.radius = std::max(0.05f, inst.modelSizeMeters);
        const uint32_t cluster = ResolveEditorLightCluster(m_scene, inst.origin);
        o.cluster = cluster == QR_CLUSTER_NONE ? 0u : cluster;
        o.isStatic = true;
        o.transformValid = true;
        obs.push_back(o);
    }
    for (size_t i = 0; i < m_scene.spriteMarkers.size(); ++i)
    {
        const EditorSpriteMarker &m = m_scene.spriteMarkers[i];
        if (!m_runtime.entityEffectsRuntime.HasBindingFor(
                qray::fx::EffectBindingSection::EntityFx, m.className.c_str(),
                m.spriteModel.c_str(), nullptr))
        {
            continue;
        }
        qray::fx::EntityObservation o = {};
        o.instanceId = 0x200000ull + uint64_t(i);
        o.classname = m.className.c_str();
        o.model = m.spriteModel.c_str();
        for (int a = 0; a < 3; ++a)
        {
            o.origin[a] = m.origin[a] / kEditorUnitsPerMeter;
            o.prevOrigin[a] = o.origin[a];
        }
        o.radius = 0.25f;
        const uint32_t cluster = ResolveEditorLightCluster(m_scene, m.origin);
        o.cluster = cluster == QR_CLUSTER_NONE ? 0u : cluster;
        o.isStatic = true;
        o.transformValid = true;
        obs.push_back(o);
    }
    EditorLevelEntityFxCollectOptions entOpts;
    entOpts.showDynamicLevelEntities = m_showDynamicLevelEntities;
    entOpts.categoryMask = m_levelEntityCategoryMask;
    CollectLevelEntityFxObservations(m_scene, m_runtime.entityEffectsRuntime, entOpts, obs);
    m_runtime.StepEntityEffects(m_instance, m_cameraPosition, deltaSeconds, obs.data(), obs.size(),
                                &m_assets);
}

void EditorApp::TriggerEntityFxPreviewEvent()
{
    ++m_entityFx.nativeEventTriggerCount;
    m_entityFx.nativeLastEventSimTime = m_entityFx.previewSimTime;
    if (m_entityFx.selectedBinding < 0 ||
        size_t(m_entityFx.selectedBinding) >= m_entityFx.bindings.size())
    {
        return;
    }
    const qray::fx::EffectBinding &b = m_entityFx.bindings[size_t(m_entityFx.selectedBinding)];
    qray::fx::EventTrigger trig = {};
    const std::string matchStr = b.match;
    if (b.matchType == qray::fx::EffectMatchType::Event)
    {
        trig.eventName = matchStr.c_str();
    }
    else if (b.matchType == qray::fx::EffectMatchType::ParticleDecl)
    {
        trig.particleDecl = matchStr.c_str();
        trig.eventName = b.eventFilter.empty() ? "impact" : b.eventFilter.c_str();
    }
    else if (b.matchType == qray::fx::EffectMatchType::Model)
    {
        trig.model = matchStr.c_str();
        trig.eventName = b.eventFilter.empty() ? "impact" : b.eventFilter.c_str();
    }
    else
    {
        trig.classname = matchStr.c_str();
        trig.eventName = b.eventFilter.empty() ? "impact" : b.eventFilter.c_str();
    }
    const EntityFxPreviewFrame frame = ComputeEntityFxPreviewFrame();
    m_entityFx.previewRuntime.SetVisualScale(frame.visualScale);
    for (int a = 0; a < 3; ++a)
    {
        trig.origin[a] = frame.entityOriginUnits[a] / kEditorUnitsPerMeter;
        trig.direction[a] = frame.forward[a];
        trig.normal[a] = frame.forward[a];
        trig.forward[a] = frame.forward[a];
        trig.left[a] = frame.left[a];
        trig.up[a] = frame.up[a];
    }
    trig.cluster = m_entityFx.previewCluster;
    m_entityFx.previewRuntime.TriggerEvent(m_entityFx.previewSimTime, trig);
}

void EditorApp::ApplyEntityFxRecipeToBinding(int32_t recipeIndex, bool replaceSlots)
{
    if (recipeIndex < 0 || size_t(recipeIndex) >= m_entityFx.recipes.size())
    {
        return;
    }
    if (m_entityFx.selectedBinding < 0 ||
        size_t(m_entityFx.selectedBinding) >= m_entityFx.bindings.size())
    {
        return;
    }
    const qray::fx::EffectRecipe &recipe = m_entityFx.recipes[size_t(recipeIndex)];
    qray::fx::EffectBinding &binding = m_entityFx.bindings[size_t(m_entityFx.selectedBinding)];
    if (replaceSlots || binding.slots.empty())
    {
        binding.slots = recipe.slots;
    }
    else
    {
        for (const qray::fx::EffectSlot &slot : recipe.slots)
        {
            binding.slots.push_back(slot);
        }
    }
    m_entityFx.selectedSlot = binding.slots.empty() ? -1 : int32_t(binding.slots.size() - 1);
    MarkEntityFxEdited(true);
    Notify("applied recipe: " + recipe.name);
}

void EditorApp::SaveEntityFxRecipesToDisk()
{
    if (m_sessionPaths.fxRecipes.empty())
    {
        return;
    }
    std::string error;
    std::error_code ec;
    if (std::filesystem::is_regular_file(std::filesystem::path(m_sessionPaths.fxRecipes), ec))
    {
        CopyEditorFile(m_sessionPaths.fxRecipes, m_sessionPaths.fxRecipesBackup, error);
    }
    const std::string text = qray::fx::FormatEffectRecipeDocumentYaml(m_entityFx.userRecipesDoc);
    if (!WriteEditorFile(m_sessionPaths.fxRecipes, text, error))
    {
        PrintMessage(("fx recipes: " + error).c_str(), this);
        Notify(error);
        return;
    }
    PrintMessage(("fx recipes: saved " + m_sessionPaths.fxRecipes).c_str(), this);
}

void EditorApp::ResetActiveEntityFx()
{
    m_entityFx.bindings = m_entityFx.baselineBindings;
    m_entityFx.selectedBinding =
        m_entityFx.bindings.empty()
            ? -1
            : std::clamp(m_entityFx.selectedBinding, 0, int32_t(m_entityFx.bindings.size()) - 1);
    m_entityFx.selectedSlot = -1;
    m_entityFx.previewRuntime.Reset();
    ResetNativeEntityFxPreviewState(true);
    m_entityFx.previewHasPrevOrigin = false;
    m_entityFx.previewDocDirty = true;
    m_entityFx.mapDocDirty = true;
    m_entityFx.catalogDirty = true;
    ClearDirtyFlagIfClean();
}

void EditorApp::StepEntityFxPreviewRuntime(float dt, const EditorCameraBasis &cam)
{
    m_entityFx.previewRuntime.SetVisualScale(m_entityFx.previewVisualScale);
    const float camMeters[3] = {
        cam.origin[0] / kEditorUnitsPerMeter,
        cam.origin[1] / kEditorUnitsPerMeter,
        cam.origin[2] / kEditorUnitsPerMeter,
    };
    const bool hasBinding = m_entityFx.selectedBinding >= 0 &&
                            size_t(m_entityFx.selectedBinding) < m_entityFx.bindings.size();
    if (!hasBinding)
    {
        m_entityFx.previewRuntime.Step(m_entityFx.previewSimTime, dt, false, camMeters, nullptr, 0);
    }
    else
    {
        const qray::fx::EffectBinding &b = m_entityFx.bindings[size_t(m_entityFx.selectedBinding)];
        qray::fx::EntityObservation obs = {};
        obs.instanceId = 1;
        obs.classname = b.matchType == qray::fx::EffectMatchType::Classname ? b.match.c_str() : "";
        obs.model = b.matchType == qray::fx::EffectMatchType::Model
                        ? b.match.c_str()
                        : (b.previewModel.empty() ? m_previewModelPath.c_str() : b.previewModel.c_str());
        obs.particleDecl = b.matchType == qray::fx::EffectMatchType::ParticleDecl
                               ? b.match.c_str()
                               : "";
        obs.eventTag = b.eventFilter.empty() ? nullptr : b.eventFilter.c_str();
        std::copy_n(m_entityFx.previewOrigin, 3, obs.origin);
        std::copy_n(m_entityFx.previewPrevOrigin, 3, obs.prevOrigin);
        std::copy_n(m_entityFx.previewVelocity, 3, obs.velocity);
        std::copy_n(m_entityFx.previewForward, 3, obs.forward);
        std::copy_n(m_entityFx.previewLeft, 3, obs.left);
        std::copy_n(m_entityFx.previewUp, 3, obs.up);
        std::copy_n(m_entityFx.previewForward, 3, obs.surfaceNormal);
        obs.radius = 0.25f;
        obs.prevDt = dt;
        obs.cluster = m_entityFx.previewCluster;
        obs.hasPrevOrigin = m_entityFx.previewHasPrevOrigin;
        obs.simulatedTravelMeters = m_entityFx.previewSimulatedTravelMeters;
        obs.transformValid = true;
        m_entityFx.previewRuntime.Step(m_entityFx.previewSimTime, dt, false, camMeters, &obs, 1);
    }
    if ((!hasBinding && !m_entityFx.nativePreview.hasEffect) ||
        m_entityFx.autoPulseInterval <= 0.01f)
    {
        return;
    }
    m_entityFx.autoPulseTimer += double(dt);
    if (m_entityFx.autoPulseTimer >= double(m_entityFx.autoPulseInterval))
    {
        m_entityFx.autoPulseTimer = 0.0;
        TriggerEntityFxPreviewEvent();
    }
}

void EditorApp::EvaluateNativeEntityFxPreview(float dt, const EditorCameraBasis &cam,
                                              const EntityFxPreviewFrame &frame,
                                              const float localVelocityUnits[3])
{
    const EditorFormatAdapter *adapter = GetEditorFormatAdapter();
    if (!m_entityFx.showNativePreview || adapter == nullptr ||
        adapter->evaluateNativeEffectPreview == nullptr)
    {
        m_entityFx.nativePreview = EditorNativeEffectFrame{};
        m_entityFx.nativeReferenceRadiusUnits = 16.0f;
        return;
    }

    EditorNativeEffectEvalRequest req;
    if (m_entityFx.selectedBinding >= 0 &&
        size_t(m_entityFx.selectedBinding) < m_entityFx.bindings.size())
    {
        const qray::fx::EffectBinding &b = m_entityFx.bindings[size_t(m_entityFx.selectedBinding)];
        req.section = uint8_t(b.section);
        req.matchType = uint8_t(b.matchType);
        req.matchKey = b.match;
        req.eventFilter = b.eventFilter;
        req.previewModel = b.previewModel;
    }
    else if (m_entityFx.hasSelectedCatalogItem)
    {
        const EntityFxCatalogItem &item = m_entityFx.selectedCatalogItem;
        req.section = uint8_t(item.section);
        req.matchType = uint8_t(item.matchType);
        req.matchKey = item.matchKey;
        req.eventFilter = item.defaultEvent;
        req.previewModel = item.previewModel;
    }
    else
    {
        m_entityFx.nativePreview = EditorNativeEffectFrame{};
        m_entityFx.nativeReferenceRadiusUnits = 16.0f;
        return;
    }

    req.assets = &m_assets;
    req.scene = &m_scene;
    req.simTime = m_entityFx.previewSimTime;
    req.deltaTime = dt;
    req.eventAge = (m_entityFx.nativeLastEventSimTime >= 0.0)
                       ? (m_entityFx.previewSimTime - m_entityFx.nativeLastEventSimTime)
                       : -1.0;
    req.eventTriggerCount = m_entityFx.nativeEventTriggerCount;
    req.selectionGeneration = m_entityFx.nativeSelectionGeneration;
    req.resetRequested = m_entityFx.nativeResetRequested;
    req.motionMode = m_entityFx.motionMode;
    req.flightSpeedUnits = std::max(0.5f, m_entityFx.flightSpeed) * kEditorUnitsPerMeter;
    std::copy_n(frame.entityOriginUnits, 3, req.originUnits);
    for (int a = 0; a < 3; ++a)
    {
        req.velocityUnits[a] = m_entityFx.previewVelocity[a] * kEditorUnitsPerMeter;
        req.prevOriginUnits[a] = req.originUnits[a] - req.velocityUnits[a] * dt;
    }
    std::copy_n(frame.forward, 3, req.forward);
    std::copy_n(frame.left, 3, req.left);
    std::copy_n(frame.up, 3, req.up);
    std::copy_n(localVelocityUnits, 3, req.localVelocityUnits);
    req.visualScale = frame.visualScale;
    std::copy_n(cam.origin, 3, req.cameraOriginUnits);
    std::copy_n(cam.forward, 3, req.cameraForward);
    std::copy_n(cam.right, 3, req.cameraRight);
    std::copy_n(cam.up, 3, req.cameraUp);

    m_entityFx.nativeResetRequested = false;
    m_entityFx.nativePreview = EditorNativeEffectFrame{};
    if (!adapter->evaluateNativeEffectPreview(req, m_entityFx.nativePreview) ||
        !m_entityFx.nativePreview.hasEffect)
    {
        m_entityFx.nativePreview = EditorNativeEffectFrame{};
        m_entityFx.nativeReferenceRadiusUnits = 16.0f;
        return;
    }

    if (m_entityFx.nativePreview.isOneShotEvent && !m_entityFx.nativeAutoTriggeredForSelection)
    {
        m_entityFx.nativeAutoTriggeredForSelection = true;
        ++m_entityFx.nativeEventTriggerCount;
        m_entityFx.nativeLastEventSimTime = m_entityFx.previewSimTime;
        req.eventAge = 0.0;
        req.eventTriggerCount = m_entityFx.nativeEventTriggerCount;
        req.resetRequested = false;
        m_entityFx.nativePreview = EditorNativeEffectFrame{};
        if (!adapter->evaluateNativeEffectPreview(req, m_entityFx.nativePreview) ||
            !m_entityFx.nativePreview.hasEffect)
        {
            m_entityFx.nativePreview = EditorNativeEffectFrame{};
            m_entityFx.nativeReferenceRadiusUnits = 16.0f;
            return;
        }
    }

    m_entityFx.nativeReferenceRadiusUnits =
        EstimateNativeEffectReferenceRadiusUnits(m_entityFx.nativePreview);
    if (!m_entityFx.nativePreview.hidePreviewModel &&
        !m_entityFx.nativePreview.previewModelPath.empty())
    {
        EnsureEntityFxPreviewModel(m_entityFx.nativePreview.previewModelPath);
    }
}

QrMaterial EditorApp::ResolveNativeEffectMaterial(const std::string &materialName,
                                                  bool cleanAdditiveBlack, bool addScreenEmission)
{
    if (m_instance == nullptr)
    {
        return QR_NO_MATERIAL;
    }
    auto tryOverlay = [&](const std::string &imageName) -> QrMaterial {
        if (imageName.empty())
        {
            return QR_NO_MATERIAL;
        }
        EditorOverlayMaterialRequest req;
        req.imageName = imageName;
        req.clampMap = true;
        req.cleanAdditiveBlack = cleanAdditiveBlack;
        req.addScreenEmission = addScreenEmission;
        return m_runtime.overlayCache.GetOverlayStageMaterial(m_instance, m_assets, m_scene, req);
    };
    if (!materialName.empty())
    {
        const int32_t matIdx = m_materials.IndexOf(materialName);
        if (matIdx >= 0)
        {
            const EditorMaterialParams &params = m_materials.At(size_t(matIdx));
            if (!params.baseTexture.empty())
            {
                if (const QrMaterial mat = tryOverlay(params.baseTexture); mat != QR_NO_MATERIAL)
                {
                    return mat;
                }
                if (const QrMaterial mat = m_runtime.ResolveParticleTextureMaterial(
                        m_instance, &m_assets, params.baseTexture.c_str());
                    mat != QR_NO_MATERIAL)
                {
                    return mat;
                }
            }
        }
        const std::string catalogTex = FindExtraMaterialPreviewTexture(materialName);
        if (const QrMaterial mat = tryOverlay(catalogTex); mat != QR_NO_MATERIAL)
        {
            return mat;
        }
        if (const QrMaterial mat = tryOverlay(materialName); mat != QR_NO_MATERIAL)
        {
            return mat;
        }
        if (const QrMaterial mat = m_runtime.ResolveParticleTextureMaterial(
                m_instance, &m_assets, materialName.c_str());
            mat != QR_NO_MATERIAL)
        {
            return mat;
        }
    }
    return m_runtime.overlayCache.GetSoftParticleFallbackMaterial(m_instance);
}

void EditorApp::UploadNativeEffectPreviewGeometry()
{
    if (!IsEntityFxPreviewActive() || !m_entityFx.showNativePreview ||
        !m_entityFx.nativePreview.hasEffect || m_instance == nullptr)
    {
        return;
    }
    const qray::fx::EffectBinding *binding =
        (m_entityFx.selectedBinding >= 0 &&
         size_t(m_entityFx.selectedBinding) < m_entityFx.bindings.size())
            ? &m_entityFx.bindings[size_t(m_entityFx.selectedBinding)]
            : nullptr;
    NativeEffectPreviewModifiers mods =
        ComputeNativeEffectPreviewModifiers(binding, m_entityFx.applyHideInPreview);
    mods.vertexColorGamma = true;

    const EntityFxPreviewFrame frame = ComputeEntityFxPreviewFrame();
    const EditorCameraBasis cam = CameraBasis();

    std::vector<NativeEffectRasterBatch> rasterBatches;
    BuildNativeEffectRasterBatches(m_entityFx.nativePreview, frame, cam, mods, rasterBatches);
    for (const NativeEffectRasterBatch &batch : rasterBatches)
    {
        if (batch.vertices.empty() || batch.indices.empty())
        {
            continue;
        }
        const QrMaterial mat = ResolveNativeEffectMaterial(
            batch.materialName, batch.cleanAdditiveBlack, batch.addScreenEmission);
        if (mat == QR_NO_MATERIAL)
        {
            continue;
        }
        QrRasterizedGeometryUploadInfo upload = {};
        upload.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT;
        upload.vertexCount = uint32_t(batch.vertices.size());
        upload.pVertices = batch.vertices.data();
        upload.indexCount = uint32_t(batch.indices.size());
        upload.pIndices = batch.indices.data();
        upload.transform.matrix[0][0] = 1.0f;
        upload.transform.matrix[1][1] = 1.0f;
        upload.transform.matrix[2][2] = 1.0f;
        upload.color = { { batch.color[0], batch.color[1], batch.color[2], batch.color[3] } };
        upload.texCoordScale[0] = 1.0f;
        upload.texCoordScale[1] = 1.0f;
        upload.material = mat;
        upload.pipelineState = batch.pipelineState;
        upload.blendFuncSrc = batch.blendSrc;
        upload.blendFuncDst = batch.blendDst;
        qrUploadRasterizedGeometry(m_instance, &upload, nullptr, nullptr);
    }

    std::vector<NativeEffectRaytracedMeshUpload> rtMeshes;
    BuildNativeEffectRaytracedMeshes(m_entityFx.nativePreview, frame, mods, rtMeshes);
    for (size_t mi = 0u; mi < rtMeshes.size(); ++mi)
    {
        const NativeEffectRaytracedMeshUpload &m = rtMeshes[mi];
        const QrMaterial mat = ResolveNativeEffectMaterial(
            m.materialName, m.cleanAdditiveBlack, m.addScreenEmission);
        if (mat == QR_NO_MATERIAL)
        {
            continue;
        }
        QrGeometryUploadInfo upload = {};
        upload.uniqueID = kNativeEffectPreviewMeshBaseUniqueId + uint64_t(mi);
        upload.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
        upload.passThroughType = m.passThrough;
        upload.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON;
        upload.vertexCount = uint32_t(m.vertices.size());
        upload.pVertices = m.vertices.data();
        upload.indexCount = uint32_t(m.indices.size());
        upload.pIndices = m.indices.data();
        upload.transform.matrix[0][0] = 1.0f;
        upload.transform.matrix[1][1] = 1.0f;
        upload.transform.matrix[2][2] = 1.0f;
        upload.layerColors[0] = { { m.color[0], m.color[1], m.color[2], m.color[3] } };
        upload.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        upload.geomMaterial.layerMaterials[0] = mat;
        upload.texCoordScale[0] = 1.0f;
        upload.texCoordScale[1] = 1.0f;
        upload.defaultRoughness = 0.8f;
        upload.defaultEmission = m.emissive;
        upload.clusterOverride = m_entityFx.previewCluster;
        qrUploadGeometry(m_instance, &upload);
    }
}

void EditorApp::UploadNativeEffectPreviewLights(QrResult &lastResult)
{
    if (!IsEntityFxPreviewActive() || !m_entityFx.showNativePreview ||
        !m_entityFx.nativePreview.hasEffect || m_instance == nullptr || lastResult != QR_SUCCESS)
    {
        return;
    }
    const qray::fx::EffectBinding *binding =
        (m_entityFx.selectedBinding >= 0 &&
         size_t(m_entityFx.selectedBinding) < m_entityFx.bindings.size())
            ? &m_entityFx.bindings[size_t(m_entityFx.selectedBinding)]
            : nullptr;
    const NativeEffectPreviewModifiers mods =
        ComputeNativeEffectPreviewModifiers(binding, m_entityFx.applyHideInPreview);
    std::vector<EditorLight> nativeLights;
    BuildNativeEffectPreviewLights(m_entityFx.nativePreview, ComputeEntityFxPreviewFrame(), mods,
                                   m_entityFx.previewCluster, nativeLights);
    for (size_t i = 0u; i < nativeLights.size() && lastResult == QR_SUCCESS; ++i)
    {
        UploadLight(nativeLights[i], kNativeEffectPreviewLightBaseUniqueId + uint64_t(i),
                    lastResult);
    }
}

void EditorApp::RefreshEntityFxPreviewEmitters()
{
    const bool hadExtras = !m_runtime.extraPreviewEmitters.empty() ||
                           !m_runtime.extraPreviewVectorFields.empty();
    m_runtime.extraPreviewEmitters.clear();
    m_runtime.extraPreviewVectorFields.clear();
    if (!IsEntityFxPreviewActive())
    {
        if (hadExtras)
        {
            m_runtime.particlesDirty = true;
        }
        return;
    }
    m_entityFx.previewRuntime.CollectGpuEmitters(m_runtime.extraPreviewEmitters,
                                                  m_runtime.extraPreviewVectorFields);
    const bool hasExtras = !m_runtime.extraPreviewEmitters.empty() ||
                           !m_runtime.extraPreviewVectorFields.empty();
    if (hasExtras || hadExtras)
    {
        m_runtime.particlesDirty = true;
    }
}

void EditorApp::AdvanceEntityFxPreview(float deltaSeconds)
{
    if (!IsEntityFxPreviewActive())
    {
        return;
    }
    SyncEntityFxRuntime();
    const float dt = std::clamp(deltaSeconds, 0.0f, 0.1f);
    m_entityFx.previewSimTime += double(dt);

    if (ShouldRenderEntityFxPreviewModel() && m_entityFx.previewPlayAnim &&
        m_previewModel.frames.size() > 1)
    {
        m_entityFx.animAccumulator += dt;
        constexpr float kInterval = 0.10f;
        while (m_entityFx.animAccumulator >= kInterval)
        {
            m_entityFx.animAccumulator -= kInterval;
            m_previewModelFrame =
                (m_previewModelFrame + 1) % int32_t(m_previewModel.frames.size());
        }
    }

    const EditorCameraBasis cam = CameraBasis();
    std::fill_n(m_entityFx.previewMotionOffsetUnits, 3, 0.0f);
    const EntityFxPreviewFrame baseFrame = ComputeEntityFxPreviewFrame();
    float motionOffset[3] = {};
    const EntityFxPreviewMotion motion = ComputeEntityFxPreviewMotion(
        m_entityFx.motionMode, m_entityFx.previewSimTime,
        std::max(0.5f, m_entityFx.flightSpeed), dt, cam, baseFrame, motionOffset);
    std::copy_n(motionOffset, 3, m_entityFx.previewMotionOffsetUnits);
    const EntityFxPreviewFrame frame = ComputeEntityFxPreviewFrame();

    std::copy_n(frame.worldCenter, 3, m_entityFx.previewWorldCenter);
    std::copy_n(frame.entityOriginUnits, 3, m_entityFx.previewEntityOriginUnits);
    std::copy_n(&frame.rotation[0][0], 9, &m_entityFx.previewRotation[0][0]);
    m_entityFx.previewScale = frame.visualScale;
    m_entityFx.previewVisualScale = frame.visualScale;

    uint32_t previewCluster = ResolveEditorLightCluster(m_scene, frame.entityOriginUnits);
    if (previewCluster == 0u || previewCluster == QR_CLUSTER_NONE)
    {
        previewCluster = ResolveEditorLightCluster(m_scene, m_cameraPosition);
    }
    m_entityFx.previewCluster = previewCluster == QR_CLUSTER_NONE ? 0u : previewCluster;

    for (int a = 0; a < 3; ++a)
    {
        m_entityFx.previewOrigin[a] = frame.entityOriginUnits[a] / kEditorUnitsPerMeter;
        m_entityFx.previewVelocity[a] = motion.velocity[a];
        m_entityFx.previewForward[a] = frame.forward[a];
        m_entityFx.previewLeft[a] = frame.left[a];
        m_entityFx.previewUp[a] = frame.up[a];
        m_entityFx.previewPrevOrigin[a] =
            m_entityFx.previewOrigin[a] - motion.velocity[a] * dt;
    }
    m_entityFx.previewHasPrevOrigin = dt > 1e-4f;
    m_entityFx.previewSimulatedTravelMeters = motion.simulatedTravelMeters;

    const float worldVelUnits[3] = {
        motion.velocity[0] * kEditorUnitsPerMeter,
        motion.velocity[1] * kEditorUnitsPerMeter,
        motion.velocity[2] * kEditorUnitsPerMeter,
    };
    float localVelUnits[3] = {};
    RotateEntityFxWorldToLocal(frame.rotation, worldVelUnits, localVelUnits);
    EvaluateNativeEntityFxPreview(dt, cam, frame, localVelUnits);

    StepEntityFxPreviewRuntime(dt, cam);
    if (m_instance != nullptr)
    {
        m_entityFx.previewRuntime.SubmitSmoke(m_instance);
        m_entityFx.previewRuntime.SubmitBursts(m_instance);
    }
}

// ---- UI: panel sections ----

void EditorApp::DrawEffectsEntityFxTab()
{
    if (m_entityFx.catalogDirty)
    {
        RebuildEntityFxCatalog();
    }
    EnsureEntityFxPreviewModel({});

    EditorGuiSectionHeader("Live Sync & File",
                           "qray.effects.yaml is hot-reloaded by hosts; Live Sync keeps the "
                           "editor interactive during Play Level.");
    ImGui::TextWrapped("%s", m_sessionPaths.effects.c_str());
    ImGui::TextDisabled("Recipes: %s", m_sessionPaths.fxRecipes.c_str());
    EditorGuiCheckbox("entity_fx.live_sync", &m_entityFx.liveSyncPlayLevel);
    if (m_entityFx.liveSyncPlayLevel)
    {
        ImGui::SameLine();
        EditorGuiCheckbox("entity_fx.auto_save", &m_entityFx.autoSaveLive);
    }
    if (EditorGuiIconButton("fx_reload", EditorGuiIcon::Reload, 0u, "Reload qray.effects.yaml"))
    {
        LoadEffectsSession();
        Notify("reloaded qray.effects.yaml");
    }
    ImGui::SameLine();
    if (EditorGuiIconButton("fx_save", EditorGuiIcon::Save, IM_COL32(130, 224, 155, 255),
                            "Save qray.effects.yaml"))
    {
        if (SaveEffectsSession())
        {
            Notify("saved qray.effects.yaml");
        }
    }
    if (!m_entityFx.statusNotice.empty() &&
        m_frameTimeSeconds - m_entityFx.statusNoticeTime < 4.0)
    {
        ImGui::TextColored(ImVec4(0.45f, 0.95f, 0.55f, 1.0f), "%s", m_entityFx.statusNotice.c_str());
    }

    DrawEntityFxCatalogSection();
    DrawEntityFxPreviewSection();
    DrawEntityFxBindingInspector();
    DrawEntityFxSlotsSection();
    DrawEntityFxRecipesSection();
}

bool EditorApp::EntityFxCatalogMatchesCategory(const EntityFxCatalogItem &item,
                                                int32_t filter) const
{
    if (filter == 1)
    {
        for (const qray::fx::EffectBinding &b : m_entityFx.bindings)
        {
            if (b.section == item.section && b.matchType == item.matchType &&
                NormalizeMatchKeyEff(b.match) == NormalizeMatchKeyEff(item.matchKey))
            {
                return true;
            }
        }
        return false;
    }
    if (filter == 2)
    {
        return item.category == "Entity" || item.category == "Sprite";
    }
    if (filter == 3)
    {
        return item.category == "Model";
    }
    if (filter == 4)
    {
        return item.matchType == qray::fx::EffectMatchType::ParticleDecl ||
               item.category == "Particle Decl";
    }
    if (filter == 5)
    {
        return item.section == qray::fx::EffectBindingSection::EventBinding;
    }
    return true;
}

bool EditorApp::EntityFxCatalogMatchesFilter(const EntityFxCatalogItem &item, int32_t filter,
                                             const std::string &needle) const
{
    if (!EntityFxCatalogMatchesCategory(item, filter))
    {
        return false;
    }
    if (needle.empty())
    {
        return true;
    }
    return LowerEff(item.displayName).find(needle) != std::string::npos ||
           LowerEff(item.matchKey).find(needle) != std::string::npos ||
           LowerEff(item.category).find(needle) != std::string::npos;
}

void EditorApp::DrawEntityFxCatalogToolbar()
{
    ImGui::InputTextWithHint("##entity_fx_search", "Filter catalog...", m_entityFx.searchBuf,
                             sizeof(m_entityFx.searchBuf));
    static constexpr const char *kFilters[] = {
        "All", "Configured", "Entities", "Models", "Particle Decls", "Events"
    };
    ImGui::Combo("##entity_fx_filter", &m_entityFx.categoryFilter, kFilters, 6);

    if (ImGui::Button("+ Entity FX"))
    {
        qray::fx::EffectBinding b;
        b.section = qray::fx::EffectBindingSection::EntityFx;
        if (m_entityFx.hasSelectedCatalogItem &&
            m_entityFx.selectedCatalogItem.section == qray::fx::EffectBindingSection::EntityFx)
        {
            b.name = UniqueBindingName(m_entityFx.bindings, m_entityFx.selectedCatalogItem.matchKey);
            b.matchType = m_entityFx.selectedCatalogItem.matchType;
            b.match = m_entityFx.selectedCatalogItem.matchKey;
            b.eventFilter = m_entityFx.selectedCatalogItem.defaultEvent;
            b.previewModel = m_entityFx.selectedCatalogItem.previewModel;
        }
        else if (!m_previewModelPath.empty())
        {
            b.name = UniqueBindingName(m_entityFx.bindings, "entity_fx");
            b.matchType = qray::fx::EffectMatchType::Model;
            b.match = m_previewModelPath;
            b.previewModel = m_previewModelPath;
        }
        else
        {
            b.name = UniqueBindingName(m_entityFx.bindings, "entity_fx");
            b.match = "classname";
            b.matchType = qray::fx::EffectMatchType::Classname;
        }
        m_entityFx.bindings.push_back(std::move(b));
        SelectEntityFxBinding(int32_t(m_entityFx.bindings.size() - 1), false);
        MarkEntityFxEdited(true);
    }
    ImGui::SameLine();
    if (ImGui::Button("+ Event"))
    {
        qray::fx::EffectBinding b;
        b.name = UniqueBindingName(m_entityFx.bindings, "event_fx");
        b.section = qray::fx::EffectBindingSection::EventBinding;
        b.matchType = qray::fx::EffectMatchType::Event;
        b.match = "event_name";
        m_entityFx.bindings.push_back(std::move(b));
        SelectEntityFxBinding(int32_t(m_entityFx.bindings.size() - 1), false);
        MarkEntityFxEdited(true);
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(m_entityFx.selectedBinding < 0);
    if (EditorGuiIconButton("fx_copy_binding", EditorGuiIcon::Copy,
                            m_entityFx.selectedBinding >= 0 ? 0u : IM_COL32(110, 118, 128, 255),
                            "Copy Binding", true))
    {
        m_entityFx.bindingClipboard = m_entityFx.bindings[size_t(m_entityFx.selectedBinding)];
        m_entityFx.hasBindingClipboard = true;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!m_entityFx.hasBindingClipboard);
    if (EditorGuiIconButton("fx_paste_binding", EditorGuiIcon::Paste,
                            m_entityFx.hasBindingClipboard ? 0u : IM_COL32(110, 118, 128, 255),
                            "Paste Binding", true))
    {
        qray::fx::EffectBinding pasted = m_entityFx.bindingClipboard;
        pasted.name = UniqueBindingName(m_entityFx.bindings, pasted.name + "_copy");
        m_entityFx.bindings.push_back(std::move(pasted));
        SelectEntityFxBinding(int32_t(m_entityFx.bindings.size() - 1), false);
        MarkEntityFxEdited(true);
    }
    ImGui::EndDisabled();
}

int32_t EditorApp::FindEntityFxCatalogBinding(const EntityFxCatalogItem &item) const
{
    for (size_t bi = 0; bi < m_entityFx.bindings.size(); ++bi)
    {
        const qray::fx::EffectBinding &b = m_entityFx.bindings[bi];
        if (b.section == item.section && b.matchType == item.matchType &&
            NormalizeMatchKeyEff(b.match) == NormalizeMatchKeyEff(item.matchKey))
        {
            return int32_t(bi);
        }
    }
    return -1;
}

int32_t EditorApp::CreateEntityFxBindingFromCatalog(const EntityFxCatalogItem &item)
{
    const int32_t existing = FindEntityFxCatalogBinding(item);
    if (existing >= 0)
    {
        return existing;
    }
    qray::fx::EffectBinding b;
    b.name = UniqueBindingName(m_entityFx.bindings, item.matchKey);
    b.section = item.section;
    b.matchType = item.matchType;
    b.match = item.matchKey;
    b.eventFilter = item.defaultEvent;
    b.previewModel = item.previewModel;
    m_entityFx.bindings.push_back(std::move(b));
    MarkEntityFxEdited(true);
    return int32_t(m_entityFx.bindings.size() - 1);
}

void EditorApp::SelectEntityFxCatalogItem(const EntityFxCatalogItem &item)
{
    m_entityFx.selectedCatalogItem = item;
    m_entityFx.hasSelectedCatalogItem = true;
    m_entityFx.previewSimTime = 0.0;
    m_entityFx.autoPulseTimer = 0.0;
    ResetNativeEntityFxPreviewState(true);
    const int32_t found = FindEntityFxCatalogBinding(item);
    if (found >= 0)
    {
        SelectEntityFxBinding(found, true);
        return;
    }
    SelectEntityFxBinding(-1, false);
    if (!item.previewModel.empty())
    {
        EnsureEntityFxPreviewModel(item.previewModel);
    }
    else if (item.matchType == qray::fx::EffectMatchType::Model)
    {
        EnsureEntityFxPreviewModel(item.matchKey);
    }
}

namespace
{

int CountCatalogItemBindings(const std::vector<qray::fx::EffectBinding> &bindings,
                             const EditorApp::EntityFxCatalogItem &item)
{
    int count = 0;
    const std::string key = NormalizeMatchKeyEff(item.matchKey);
    for (const qray::fx::EffectBinding &b : bindings)
    {
        if (b.section == item.section && b.matchType == item.matchType &&
            NormalizeMatchKeyEff(b.match) == key)
        {
            ++count;
        }
    }
    return count;
}

bool IsCatalogItemSelected(bool hasSelected, const EditorApp::EntityFxCatalogItem &selected,
                           const EditorApp::EntityFxCatalogItem &item)
{
    return hasSelected && selected.section == item.section &&
           selected.matchType == item.matchType &&
           NormalizeMatchKeyEff(selected.matchKey) == NormalizeMatchKeyEff(item.matchKey);
}

std::string FormatCatalogItemLabel(const EditorApp::EntityFxCatalogItem &item, int boundCount)
{
    std::string label = "[" + item.category + "] " + item.displayName;
    if (boundCount <= 0)
    {
        return label;
    }
    label += EditorGuiHasIconFont()
                 ? ("  [" + std::string(EditorGuiIconGlyph(EditorGuiIcon::Plug)) + " " +
                    std::to_string(boundCount) + "]")
                 : ("  [bound: " + std::to_string(boundCount) + "]");
    return label;
}

} // namespace

void EditorApp::DrawEntityFxCatalogList(const std::string &needle)
{
    ImGui::BeginChild("##entity_fx_catalog", ImVec2(-1.0f, 150.0f * EditorGuiScale()), true);
    int visibleCount = 0;
    for (size_t ci = 0; ci < m_entityFx.catalog.size(); ++ci)
    {
        const EntityFxCatalogItem &item = m_entityFx.catalog[ci];
        if (!EntityFxCatalogMatchesFilter(item, m_entityFx.categoryFilter, needle))
        {
            continue;
        }
        ++visibleCount;
        const int boundCount = CountCatalogItemBindings(m_entityFx.bindings, item);
        const bool isSelected = IsCatalogItemSelected(m_entityFx.hasSelectedCatalogItem,
                                                      m_entityFx.selectedCatalogItem, item);
        const std::string label = FormatCatalogItemLabel(item, boundCount);
        if (ImGui::Selectable((label + "###efcat" + std::to_string(ci)).c_str(), isSelected))
        {
            SelectEntityFxCatalogItem(item);
        }
        if (ImGui::IsItemHovered() && !item.source.empty())
        {
            ImGui::SetTooltip("%s\nSource: %s", item.matchKey.c_str(), item.source.c_str());
        }
    }
    if (visibleCount == 0)
    {
        ImGui::TextDisabled("No matching catalog entries. Use '+ Entity FX' or '+ Event' to add one.");
    }
    ImGui::EndChild();
}

void EditorApp::DrawEntityFxCatalogSection()
{
    EditorGuiSectionHeader("Entity / Projectile / Event Catalog",
                           "Select an entity classname, model, particle decl, or event to bind "
                           "effects to. Hosts can populate extra entries via EditorFormatAdapter.");
    DrawEntityFxCatalogToolbar();
    const std::string needle =
        m_entityFx.searchBuf[0] != '\0' ? LowerEff(m_entityFx.searchBuf) : std::string();
    DrawEntityFxCatalogList(needle);
}

void EditorApp::DrawEntityFxPreviewSection()
{
    EditorGuiSectionHeader("Model & Motion Preview",
                           "Preview native game effects and bound SDK trails, smoke, distortion "
                           "and light flashes live in the 3D viewport.");
    if (ShouldRenderEntityFxPreviewModel())
    {
        if (m_previewModel.frames.size() > 1)
        {
            const int32_t maxFrame = int32_t(m_previewModel.frames.size()) - 1;
            ImGui::SliderInt("Anim Frame", &m_previewModelFrame, 0, maxFrame);
            ImGui::SameLine();
            ImGui::Checkbox("Play", &m_entityFx.previewPlayAnim);
        }
        DrawModelTabSkinSelector();
    }
    EditorGuiCheckbox("entity_fx.show_native_preview", &m_entityFx.showNativePreview);
    ImGui::SameLine();
    EditorGuiCheckbox("entity_fx.apply_hide_original", &m_entityFx.applyHideInPreview);
    EditorGuiCheckbox("entity_fx.preview_light", &m_entityFx.previewLight);
    ImGui::SameLine();
    EditorGuiCheckbox("entity_fx.preview_autorotate", &m_entityFx.previewAutoRotate);
    if (ImGui::Button("Reset View"))
    {
        ResetPreviewView();
        m_entityFx.previewRuntime.Reset();
        m_entityFx.previewHasPrevOrigin = false;
        m_entityFx.previewSimTime = 0.0;
        m_entityFx.autoPulseTimer = 0.0;
        ResetNativeEntityFxPreviewState(false);
    }

    static constexpr const char *kMotionModes[] = {
        "Stationary", "Wind Tunnel (Trail)", "Orbit Flight", "Oscillate"
    };
    ImGui::Combo("Motion Mode", &m_entityFx.motionMode, kMotionModes, 4);
    ImGui::SliderFloat("Flight Speed", &m_entityFx.flightSpeed, 0.0f, 25.0f, "%.1f m/s");
    ImGui::SliderFloat("Auto-Pulse (s)", &m_entityFx.autoPulseInterval, 0.0f, 4.0f,
                       "%.2f s (0=off)");

    if (EditorGuiIconButton("fx_trigger_event", EditorGuiIcon::TriggerEvent,
                            IM_COL32(255, 206, 92, 255), "Trigger Event / Impact (Space)"))
    {
        TriggerEntityFxPreviewEvent();
    }
    ImGui::SameLine();
    if (EditorGuiIconButton("fx_clear_particles", EditorGuiIcon::Clear,
                            IM_COL32(215, 224, 236, 255), "Clear Particles"))
    {
        m_entityFx.previewRuntime.Reset();
        m_entityFx.previewHasPrevOrigin = false;
        m_entityFx.previewSimTime = 0.0;
        m_entityFx.autoPulseTimer = 0.0;
        ResetNativeEntityFxPreviewState(false);
    }

    const EditorFormatAdapter *adapter = GetEditorFormatAdapter();
    if (!m_entityFx.showNativePreview)
    {
        ImGui::TextDisabled("Native effect preview hidden.");
    }
    else if (adapter == nullptr || adapter->evaluateNativeEffectPreview == nullptr)
    {
        ImGui::TextDisabled("Native preview: host adapter does not provide evaluateNativeEffectPreview.");
    }
    else if (m_entityFx.nativePreview.hasEffect)
    {
        const EditorNativeEffectFrame &nf = m_entityFx.nativePreview;
        ImGui::TextColored(ImVec4(0.55f, 0.90f, 1.0f, 1.0f),
                           "Native FX: %zu sprite(s), %zu mesh(es), %zu light(s), %zu distortion(s)%s",
                           nf.sprites.size(), nf.meshes.size(), nf.lights.size(),
                           nf.distortions.size(),
                           nf.isOneShotEvent ? " [Space/Auto-Pulse]" : "");
        if (!nf.statusLabel.empty())
        {
            ImGui::TextDisabled("%s", nf.statusLabel.c_str());
        }
    }
    else if (m_entityFx.hasSelectedCatalogItem || m_entityFx.selectedBinding >= 0)
    {
        ImGui::TextDisabled("Native preview: no native effect data reported for this selection.");
    }
}

namespace
{

bool HasNonDefaultOriginalModifiers(const qray::fx::EffectBinding &b)
{
    return std::fabs(b.originalColorScale - 1.0f) > 1e-4f ||
           std::fabs(b.originalEmissiveScale - 1.0f) > 1e-4f ||
           std::fabs(b.originalLightColorTint[0] - 1.0f) > 1e-4f ||
           std::fabs(b.originalLightColorTint[1] - 1.0f) > 1e-4f ||
           std::fabs(b.originalLightColorTint[2] - 1.0f) > 1e-4f ||
           std::fabs(b.originalLightIntensityScale - 1.0f) > 1e-4f ||
           std::fabs(b.originalLightRadiusScale - 1.0f) > 1e-4f;
}

bool DrawOriginalModifierSlider(const char *id, float &value, float minV, float maxV)
{
    bool reset = false;
    const bool changed = std::fabs(value - 1.0f) > 1e-4f;
    bool edited = EditorGuiSliderFloat(id, &value, minV, maxV,
                                       { changed, true, nullptr, "%.2f", &reset });
    if (reset)
    {
        value = 1.0f;
        edited = true;
    }
    return edited;
}

void DrawEntityFxOriginalModifiersBlock(qray::fx::EffectBinding &b, bool &edited)
{
    if (b.hideOriginal && !b.keepOriginalLight)
    {
        return;
    }
    const ImGuiTreeNodeFlags flags =
        HasNonDefaultOriginalModifiers(b) ? ImGuiTreeNodeFlags_DefaultOpen : ImGuiTreeNodeFlags_None;
    if (!ImGui::TreeNodeEx("Original Sprite / Light Modifiers", flags))
    {
        return;
    }
    if (!b.hideOriginal)
    {
        edited |= DrawOriginalModifierSlider("entity_fx.original_color_scale",
                                             b.originalColorScale, 0.0f, 5.0f);
        edited |= DrawOriginalModifierSlider("entity_fx.original_emissive_scale",
                                             b.originalEmissiveScale, 0.0f, 10.0f);
    }
    bool resetTint = false;
    const bool tintChanged = std::fabs(b.originalLightColorTint[0] - 1.0f) > 1e-4f ||
                             std::fabs(b.originalLightColorTint[1] - 1.0f) > 1e-4f ||
                             std::fabs(b.originalLightColorTint[2] - 1.0f) > 1e-4f;
    edited |= EditorGuiColorHex("entity_fx.original_light_color_tint", b.originalLightColorTint,
                                { tintChanged, true, nullptr, nullptr, &resetTint });
    if (resetTint)
    {
        b.originalLightColorTint[0] = 1.0f;
        b.originalLightColorTint[1] = 1.0f;
        b.originalLightColorTint[2] = 1.0f;
        edited = true;
    }
    edited |= DrawOriginalModifierSlider("entity_fx.original_light_intensity_scale",
                                         b.originalLightIntensityScale, 0.0f, 10.0f);
    edited |= DrawOriginalModifierSlider("entity_fx.original_light_radius_scale",
                                         b.originalLightRadiusScale, 0.05f, 5.0f);
    ImGui::TreePop();
}

} // namespace

void EditorApp::DrawEntityFxBindingMatchFields(qray::fx::EffectBinding &b, bool &edited)
{
    static constexpr const char *kSections[] = { "entity_fx", "event_bindings" };
    int32_t secIdx = b.section == qray::fx::EffectBindingSection::EventBinding ? 1 : 0;
    if (EditorGuiCombo("entity_fx.section", &secIdx, kSections, 2))
    {
        b.section = static_cast<qray::fx::EffectBindingSection>(secIdx);
        if (b.section == qray::fx::EffectBindingSection::EventBinding &&
            b.matchType == qray::fx::EffectMatchType::Classname)
        {
            b.matchType = qray::fx::EffectMatchType::Event;
        }
        edited = true;
    }

    static constexpr const char *kMatchTypes[] = {
        "classname", "model", "particle_decl", "event"
    };
    int32_t mtIdx = int32_t(b.matchType);
    if (EditorGuiCombo("entity_fx.match_type", &mtIdx, kMatchTypes, 4))
    {
        b.matchType = static_cast<qray::fx::EffectMatchType>(std::clamp(mtIdx, 0, 3));
        edited = true;
    }
    edited |= EditorGuiTextInput("entity_fx.name", b.name, 64u);
    edited |= EditorGuiTextInput("entity_fx.match", b.match, 128u);
    if (b.section == qray::fx::EffectBindingSection::EventBinding || !b.eventFilter.empty())
    {
        edited |= EditorGuiTextInput("entity_fx.event_filter", b.eventFilter, 64u);
    }
    edited |= EditorGuiCheckbox("entity_fx.hide_original", &b.hideOriginal);
    if (b.hideOriginal)
    {
        edited |= EditorGuiCheckbox("entity_fx.keep_original_light", &b.keepOriginalLight);
    }
    edited |= EditorGuiSliderFloat("entity_fx.scale", &b.scale, 0.05f, 5.0f,
                                   { false, true, nullptr, "%.2f" });
    DrawEntityFxOriginalModifiersBlock(b, edited);
}

void EditorApp::DrawEntityFxBindingInspector()
{
    EditorGuiSectionHeader("Binding Settings");
    if (m_entityFx.selectedBinding < 0 ||
        size_t(m_entityFx.selectedBinding) >= m_entityFx.bindings.size())
    {
        if (m_entityFx.hasSelectedCatalogItem)
        {
            ImGui::TextWrapped("Selected: [%s] %s", m_entityFx.selectedCatalogItem.category.c_str(),
                               m_entityFx.selectedCatalogItem.displayName.c_str());
            ImGui::TextDisabled("No effect binding configured yet.");
            if (ImGui::Button("+ Create Binding"))
            {
                const int32_t created =
                    CreateEntityFxBindingFromCatalog(m_entityFx.selectedCatalogItem);
                SelectEntityFxBinding(created, false);
            }
        }
        else
        {
            ImGui::TextDisabled("Select an item above or click '+ Entity FX' / '+ Event' to bind effects.");
        }
        return;
    }
    qray::fx::EffectBinding &b = m_entityFx.bindings[size_t(m_entityFx.selectedBinding)];
    bool edited = EditorGuiCheckbox("entity_fx.enabled", &b.enabled);
    DrawEntityFxBindingMatchFields(b, edited);

    bool deleted = false;
    ImGui::BeginDisabled(m_entityFx.bindings.empty());
    if (ImGui::Button("Delete Binding"))
    {
        const int32_t rem = m_entityFx.selectedBinding;
        if (rem >= 0 && size_t(rem) < m_entityFx.bindings.size())
        {
            m_entityFx.bindings.erase(m_entityFx.bindings.begin() + ptrdiff_t(rem));
            SelectEntityFxBinding(std::min(rem, int32_t(m_entityFx.bindings.size()) - 1), false);
            MarkEntityFxEdited(true);
            deleted = true;
        }
    }
    ImGui::EndDisabled();
    if (deleted)
    {
        return;
    }
    ImGui::SameLine();
    const std::string focusModel = ResolveEntityFxWantedModelPath({});
    if (ImGui::Button("Focus Model") && !focusModel.empty())
    {
        EnsureEntityFxPreviewModel(focusModel);
        ResetPreviewView();
    }

    if (edited)
    {
        MarkEntityFxEdited(true);
        const std::string wantedModel = ResolveEntityFxWantedModelPath({});
        if (!wantedModel.empty())
        {
            EnsureEntityFxPreviewModel(wantedModel);
        }
    }
}

namespace
{

bool DrawEntityFxSlotIdentityFields(qray::fx::EffectSlot &slot)
{
    bool edited = EditorGuiCheckbox("entity_fx.slot.enabled", &slot.enabled);
    edited |= EditorGuiTextInput("entity_fx.slot.name", slot.name, 64u);

    static constexpr const char *kSlotTypes[] = {
        "GPU Particles", "Volumetric Smoke", "Distortion", "Light Flash"
    };
    int32_t stIdx = int32_t(slot.type);
    if (EditorGuiCombo("entity_fx.slot.type", &stIdx, kSlotTypes, 4))
    {
        slot.type = static_cast<qray::fx::EffectSlotType>(std::clamp(stIdx, 0, 3));
        edited = true;
    }
    static constexpr const char *kTriggers[] = {
        "Continuous", "Trail Distance", "On Spawn", "On Impact", "On Death"
    };
    int32_t trIdx = int32_t(slot.trigger);
    if (EditorGuiCombo("entity_fx.slot.trigger", &trIdx, kTriggers, 5))
    {
        slot.trigger = static_cast<qray::fx::EffectSlotTrigger>(std::clamp(trIdx, 0, 4));
        edited = true;
    }
    return edited;
}

bool DrawEntityFxSlotPoseFields(qray::fx::EffectSlot &slot)
{
    bool edited = EditorGuiTextInput("entity_fx.slot.attach_tag", slot.attachTag, 48u);
    edited |= EditorGuiVec3Input("entity_fx.slot.offset", slot.offset, 0.02f,
                                 { false, true, nullptr, "%.2f" });
    static constexpr const char *kSpaces[] = { "Local", "World" };
    int32_t spIdx = slot.offsetSpace == qray::fx::EffectOffsetSpace::World ? 1 : 0;
    if (EditorGuiCombo("entity_fx.slot.offset_space", &spIdx, kSpaces, 2))
    {
        slot.offsetSpace = spIdx == 1 ? qray::fx::EffectOffsetSpace::World
                                      : qray::fx::EffectOffsetSpace::Local;
        edited = true;
    }
    edited |= EditorGuiVec3Input("entity_fx.slot.direction", slot.direction, 0.05f,
                                 { false, true, nullptr, "%.2f" });
    static constexpr const char *kDirModes[] = {
        "Local", "Velocity", "Reverse Velocity", "Surface Normal", "World"
    };
    int32_t dmIdx = int32_t(slot.directionMode);
    if (EditorGuiCombo("entity_fx.slot.direction_mode", &dmIdx, kDirModes, 5))
    {
        slot.directionMode =
            static_cast<qray::fx::EffectDirectionMode>(std::clamp(dmIdx, 0, 4));
        edited = true;
    }
    if (ImGui::Button("Normalize Dir"))
    {
        NormalizeDirEff(slot.direction);
        edited = true;
    }
    edited |= EditorGuiSliderFloat("entity_fx.slot.scale", &slot.scale, 0.05f, 10.0f,
                                   { false, true, nullptr, "%.2f" });
    edited |= EditorGuiSliderFloat("entity_fx.slot.delay", &slot.delay, 0.0f, 10.0f,
                                   { false, true, nullptr, "%.2f s" });
    edited |= EditorGuiSliderFloat("entity_fx.slot.duration", &slot.duration, 0.0f, 10.0f,
                                   { false, true, nullptr, "%.2f s" });
    return edited;
}

bool IsEntityFxSlotTimedEvent(const qray::fx::EffectSlot &slot,
                              qray::fx::EffectBindingSection section)
{
    if (slot.trigger == qray::fx::EffectSlotTrigger::OnImpact ||
        slot.trigger == qray::fx::EffectSlotTrigger::OnDeath)
    {
        return true;
    }
    const bool spawnTimed = slot.trigger == qray::fx::EffectSlotTrigger::OnSpawn && slot.duration > 0.0f;
    const bool eventTimed = section == qray::fx::EffectBindingSection::EventBinding &&
                            slot.duration > 0.0f;
    return spawnTimed || eventTimed;
}

bool DrawEntityFxSlotSpecFields(qray::fx::EffectSlot &slot, const qray::fx::EffectSlot *baseSlot,
                                qray::fx::EffectBindingSection section,
                                bool *outBrowseGpuTexture)
{
    const bool timedEvent = IsEntityFxSlotTimedEvent(slot, section);
    const bool sameBaseType = baseSlot != nullptr && baseSlot->type == slot.type;
    if (slot.type == qray::fx::EffectSlotType::GpuParticles)
    {
        return DrawFxGpuSpecFields(slot.gpu, sameBaseType ? &baseSlot->gpu : nullptr, timedEvent,
                                   outBrowseGpuTexture);
    }
    if (slot.type == qray::fx::EffectSlotType::VolumetricSmoke)
    {
        return DrawFxSmokeSpecFields(slot.smoke, sameBaseType ? &baseSlot->smoke : nullptr,
                                     timedEvent);
    }
    if (slot.type == qray::fx::EffectSlotType::Distortion)
    {
        return DrawFxDistortionSpecFields(slot.distortion,
                                          sameBaseType ? &baseSlot->distortion : nullptr,
                                          timedEvent);
    }
    return DrawFxLightSpecFields(slot.light, sameBaseType ? &baseSlot->light : nullptr,
                                 timedEvent);
}

} // namespace

bool EditorApp::DrawEntityFxSlotBody(qray::fx::EffectSlot &slot,
                                     const qray::fx::EffectSlot *baseSlot,
                                     qray::fx::EffectBindingSection section,
                                     bool *outBrowseGpuTexture)
{
    bool edited = DrawEntityFxSlotIdentityFields(slot);
    edited |= DrawEntityFxSlotPoseFields(slot);
    edited |= DrawEntityFxSlotSpecFields(slot, baseSlot, section, outBrowseGpuTexture);
    return edited;
}

void EditorApp::DrawEntityFxSlotToolbar(std::vector<qray::fx::EffectSlot> &slots,
                                        int32_t &selectedSlot, bool &ioEdited)
{
    struct AddBtn
    {
        const char *id;
        const char *tooltip;
        EditorGuiIcon icon;
        qray::fx::EffectSlotType type;
    };
    static constexpr AddBtn kAdds[] = {
        { "add_gpu", "Add GPU Particles", EditorGuiIcon::GpuParticles,
          qray::fx::EffectSlotType::GpuParticles },
        { "add_smoke", "Add Volumetric Smoke", EditorGuiIcon::VolumetricSmoke,
          qray::fx::EffectSlotType::VolumetricSmoke },
        { "add_distortion", "Add Distortion", EditorGuiIcon::Distortion,
          qray::fx::EffectSlotType::Distortion },
        { "add_light", "Add Light Flash", EditorGuiIcon::LightFlash,
          qray::fx::EffectSlotType::LightFlash },
    };
    for (size_t i = 0; i < 4; ++i)
    {
        if (i > 0)
        {
            ImGui::SameLine();
        }
        if (EditorGuiIconButton(kAdds[i].id, kAdds[i].icon,
                                SlotTypeAccent(kAdds[i].type, true), kAdds[i].tooltip))
        {
            slots.push_back(qray::fx::MakeDefaultEffectSlot(kAdds[i].type));
            selectedSlot = int32_t(slots.size()) - 1;
            ioEdited = true;
        }
    }
}

void EditorApp::DrawEntityFxRecipePopupMenu(bool &ioEdited)
{
    if (ImGui::Button("+ Recipe..."))
    {
        ImGui::OpenPopup("##EntityFxRecipePopup");
    }
    if (!ImGui::BeginPopup("##EntityFxRecipePopup"))
    {
        return;
    }
    ImGui::SeparatorText("Replace Slots With Recipe");
    for (size_t ri = 0; ri < m_entityFx.recipes.size(); ++ri)
    {
        const auto &r = m_entityFx.recipes[ri];
        const std::string label = r.name + " (" + std::to_string(r.slots.size()) + " slots)";
        if (ImGui::MenuItem(label.c_str()))
        {
            ApplyEntityFxRecipeToBinding(int32_t(ri), true);
            ioEdited = true;
        }
        if (ImGui::IsItemHovered() && !r.description.empty())
        {
            ImGui::SetTooltip("%s", r.description.c_str());
        }
    }
    ImGui::Separator();
    ImGui::SeparatorText("Append Recipe Slots");
    for (size_t ri = 0; ri < m_entityFx.recipes.size(); ++ri)
    {
        const auto &r = m_entityFx.recipes[ri];
        const std::string label = r.name + "###append" + std::to_string(ri);
        if (ImGui::MenuItem(label.c_str()))
        {
            ApplyEntityFxRecipeToBinding(int32_t(ri), false);
            ioEdited = true;
        }
    }
    ImGui::EndPopup();
}

void EditorApp::DrawEntityFxSlotActions(std::vector<qray::fx::EffectSlot> &slots,
                                        int32_t &selectedSlot, size_t slotIndex,
                                        int32_t &deleteSlot, bool &ioEdited)
{
    const uint32_t activeCol = IM_COL32(215, 224, 236, 255);
    const uint32_t disabledCol = IM_COL32(110, 118, 128, 255);

    const bool canUp = slotIndex > 0;
    ImGui::BeginDisabled(!canUp);
    if (EditorGuiIconButton("slot_up", EditorGuiIcon::MoveUp, canUp ? activeCol : disabledCol,
                            "Move slot up", true))
    {
        std::swap(slots[slotIndex], slots[slotIndex - 1]);
        selectedSlot = int32_t(slotIndex - 1);
        ioEdited = true;
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    const bool canDown = slotIndex + 1 < slots.size();
    ImGui::BeginDisabled(!canDown);
    if (EditorGuiIconButton("slot_down", EditorGuiIcon::MoveDown,
                            canDown ? activeCol : disabledCol, "Move slot down", true))
    {
        std::swap(slots[slotIndex], slots[slotIndex + 1]);
        selectedSlot = int32_t(slotIndex + 1);
        ioEdited = true;
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    const bool canCopy = slots.size() < 32u;
    ImGui::BeginDisabled(!canCopy);
    if (EditorGuiIconButton("slot_copy", EditorGuiIcon::Copy, canCopy ? activeCol : disabledCol,
                            "Copy slot", true))
    {
        m_entityFx.slotClipboard = slots[slotIndex];
        m_entityFx.hasSlotClipboard = true;
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    const bool canPaste = m_entityFx.hasSlotClipboard && slots.size() < 32u;
    ImGui::BeginDisabled(!canPaste);
    if (EditorGuiIconButton("slot_paste", EditorGuiIcon::Paste,
                            canPaste ? activeCol : disabledCol, "Paste slot", true))
    {
        slots.push_back(m_entityFx.slotClipboard);
        selectedSlot = int32_t(slots.size()) - 1;
        ioEdited = true;
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    if (EditorGuiIconButton("slot_delete", EditorGuiIcon::Delete,
                            IM_COL32(238, 118, 118, 255), "Delete slot"))
    {
        deleteSlot = int32_t(slotIndex);
    }
}

void EditorApp::DrawEntityFxSlotList(std::vector<qray::fx::EffectSlot> &slots,
                                     int32_t &selectedSlot,
                                     qray::fx::EffectBindingSection section,
                                     const std::vector<qray::fx::EffectSlot> *baseSlots,
                                     bool allowRecipePopup, bool &ioEdited)
{
    DrawEntityFxSlotToolbar(slots, selectedSlot, ioEdited);
    if (allowRecipePopup)
    {
        ImGui::SameLine();
        DrawEntityFxRecipePopupMenu(ioEdited);
    }

    int32_t deleteSlot = -1;
    for (size_t si = 0; si < slots.size(); ++si)
    {
        qray::fx::EffectSlot &slot = slots[si];
        const qray::fx::EffectSlot *baseSlot =
            (baseSlots != nullptr && si < baseSlots->size()) ? &(*baseSlots)[si] : nullptr;
        ImGui::PushID(int(si) + 50);
        ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.20f, 0.24f, 0.30f, 0.85f));
        const bool defaultOpen = si == size_t(std::max(0, selectedSlot)) || si == 0u;
        const bool open = ImGui::CollapsingHeader(
            (slot.name + " [" + SlotTypeDisplayLabel(slot.type) + "]" +
             (slot.enabled ? "" : " (OFF)") + "###fx_slot")
                .c_str(),
            defaultOpen ? ImGuiTreeNodeFlags_DefaultOpen : ImGuiTreeNodeFlags_None);
        ImGui::PopStyleColor();
        if (ImGui::IsItemClicked())
        {
            selectedSlot = int32_t(si);
        }
        if (open)
        {
            ImGui::Indent(8.0f * EditorGuiScale());
            DrawEntityFxSlotActions(slots, selectedSlot, si, deleteSlot, ioEdited);
            bool browseGpuTex = false;
            ioEdited |= DrawEntityFxSlotBody(slot, baseSlot, section, &browseGpuTex);
            if (browseGpuTex)
            {
                m_textureBrowserTarget = allowRecipePopup
                                             ? TextureBrowserTarget::EntityFxGpuSlot
                                             : TextureBrowserTarget::EntityFxRecipeGpuSlot;
                m_entityFx.textureBrowserSlotIndex = int32_t(si);
                m_textureBrowserMaterial = "##entity_fx_gpu_texture";
                m_textureBrowserRequested = true;
            }
            ImGui::Unindent(8.0f * EditorGuiScale());
        }
        ImGui::PopID();
    }
    if (deleteSlot >= 0 && size_t(deleteSlot) < slots.size())
    {
        slots.erase(slots.begin() + ptrdiff_t(deleteSlot));
        selectedSlot = slots.empty() ? -1 : std::clamp(deleteSlot, 0, int32_t(slots.size()) - 1);
        ioEdited = true;
    }
}

void EditorApp::DrawEntityFxSlotsSection()
{
    if (m_entityFx.selectedBinding < 0 ||
        size_t(m_entityFx.selectedBinding) >= m_entityFx.bindings.size())
    {
        return;
    }
    qray::fx::EffectBinding &b = m_entityFx.bindings[size_t(m_entityFx.selectedBinding)];
    char hdr[64] = {};
    std::snprintf(hdr, sizeof(hdr), "Effect Slots (%zu)", b.slots.size());
    EditorGuiSectionHeader(hdr, "Attach GPU particles, volumetric smoke, distortion and light "
                                "flash layers to this entity or event.");
    bool edited = false;
    ImGui::PushID("entity_fx_binding_slots");
    DrawEntityFxSlotList(b.slots, m_entityFx.selectedSlot, b.section, nullptr, true, edited);
    ImGui::PopID();
    if (edited)
    {
        MarkEntityFxEdited(true);
    }
}

int32_t EditorApp::FindEntityFxRecipeIndex(const std::string &name, bool userOnly) const
{
    const std::string low = LowerEff(name);
    const auto &list =
        userOnly ? m_entityFx.userRecipesDoc.recipes : m_entityFx.recipes;
    for (size_t i = 0; i < list.size(); ++i)
    {
        if (LowerEff(list[i].name) == low)
        {
            return int32_t(i);
        }
    }
    return -1;
}

void EditorApp::ReloadEntityFxMergedRecipes()
{
    m_entityFx.userRecipesDoc.version = 1;
    const auto merged = qray::fx::MergeRecipeDocuments(
        qray::fx::EffectRecipeDocument{ 1, m_entityFx.builtInRecipes },
        m_entityFx.userRecipesDoc);
    m_entityFx.recipes = merged.recipes;
    if (m_entityFx.recipes.empty())
    {
        m_entityFx.selectedRecipe = -1;
    }
    else
    {
        m_entityFx.selectedRecipe =
            std::clamp(m_entityFx.selectedRecipe, 0, int32_t(m_entityFx.recipes.size()) - 1);
    }
}

void EditorApp::DrawEntityFxRecipeCreateButtons()
{
    if (ImGui::Button("Save Current Slots as New Recipe"))
    {
        if (m_entityFx.selectedBinding >= 0 &&
            size_t(m_entityFx.selectedBinding) < m_entityFx.bindings.size())
        {
            const auto &b = m_entityFx.bindings[size_t(m_entityFx.selectedBinding)];
            qray::fx::EffectRecipe rec;
            rec.name = UniqueRecipeName(m_entityFx.userRecipesDoc.recipes, "Recipe_" + b.name);
            rec.category = "Custom";
            rec.description = "Saved from binding " + b.name;
            rec.slots = b.slots;
            m_entityFx.userRecipesDoc.recipes.push_back(rec);
            ReloadEntityFxMergedRecipes();
            const int32_t mergedIdx = FindEntityFxRecipeIndex(rec.name, false);
            if (mergedIdx >= 0)
            {
                m_entityFx.selectedRecipe = mergedIdx;
            }
            m_entityFx.workingRecipe = rec;
            m_entityFx.recipeOriginalName = rec.name;
            m_entityFx.recipeModified = false;
            m_entityFx.recipeEditing = true;
            m_entityFx.selectedSlot = rec.slots.empty() ? -1 : 0;
            SaveEntityFxRecipesToDisk();
            Notify("saved recipe: " + rec.name);
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("+ New Blank Recipe"))
    {
        qray::fx::EffectRecipe rec;
        rec.name = UniqueRecipeName(m_entityFx.userRecipesDoc.recipes, "New_Recipe");
        rec.category = "Custom";
        rec.description = "User-defined effect template";
        m_entityFx.userRecipesDoc.recipes.push_back(rec);
        ReloadEntityFxMergedRecipes();
        const int32_t mergedIdx = FindEntityFxRecipeIndex(rec.name, false);
        if (mergedIdx >= 0)
        {
            m_entityFx.selectedRecipe = mergedIdx;
        }
        m_entityFx.workingRecipe = rec;
        m_entityFx.recipeOriginalName = rec.name;
        m_entityFx.recipeModified = false;
        m_entityFx.recipeEditing = true;
        m_entityFx.selectedSlot = -1;
        SaveEntityFxRecipesToDisk();
        Notify("created recipe: " + rec.name);
    }
}

void EditorApp::DrawEntityFxRecipeSelector()
{
    if (m_entityFx.recipes.empty())
    {
        return;
    }
    if (m_entityFx.selectedRecipe < 0 ||
        size_t(m_entityFx.selectedRecipe) >= m_entityFx.recipes.size())
    {
        m_entityFx.selectedRecipe = 0;
    }
    if (!m_entityFx.recipeEditing)
    {
        m_entityFx.workingRecipe = m_entityFx.recipes[size_t(m_entityFx.selectedRecipe)];
        m_entityFx.recipeOriginalName = m_entityFx.workingRecipe.name;
        m_entityFx.recipeModified = false;
    }
    const char *curLabel = m_entityFx.recipes[size_t(m_entityFx.selectedRecipe)].name.c_str();
    if (ImGui::BeginCombo("##fx_recipe_combo", curLabel))
    {
        for (size_t ri = 0; ri < m_entityFx.recipes.size(); ++ri)
        {
            const bool sel = int32_t(ri) == m_entityFx.selectedRecipe;
            std::string itemLabel = m_entityFx.recipes[ri].name;
            if (FindEntityFxRecipeIndex(itemLabel, true) >= 0)
            {
                itemLabel += " (user)";
            }
            itemLabel += "###r" + std::to_string(ri);
            if (ImGui::Selectable(itemLabel.c_str(), sel))
            {
                m_entityFx.selectedRecipe = int32_t(ri);
                m_entityFx.workingRecipe = m_entityFx.recipes[ri];
                m_entityFx.recipeOriginalName = m_entityFx.workingRecipe.name;
                m_entityFx.recipeModified = false;
                m_entityFx.recipeEditing = true;
                m_entityFx.selectedSlot = m_entityFx.workingRecipe.slots.empty() ? -1 : 0;
            }
        }
        ImGui::EndCombo();
    }
    DrawEntityFxRecipeApplyButtons();
}

void EditorApp::DrawEntityFxRecipeApplyButtons()
{
    const char *applyLabel = m_entityFx.recipeEditing ? "Apply Working Recipe to Binding"
                                                      : "Apply to Binding";
    if (ImGui::Button(applyLabel))
    {
        const auto &r = m_entityFx.recipeEditing
                            ? m_entityFx.workingRecipe
                            : m_entityFx.recipes[size_t(m_entityFx.selectedRecipe)];
        if (m_entityFx.selectedBinding >= 0 &&
            size_t(m_entityFx.selectedBinding) < m_entityFx.bindings.size())
        {
            qray::fx::EffectBinding &binding =
                m_entityFx.bindings[size_t(m_entityFx.selectedBinding)];
            binding.slots = r.slots;
            m_entityFx.selectedSlot =
                binding.slots.empty() ? -1 : int32_t(binding.slots.size()) - 1;
            MarkEntityFxEdited(true);
            Notify("applied recipe: " + r.name);
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(m_entityFx.recipeEditing ? "Close Recipe Editor" : "Edit Recipe"))
    {
        m_entityFx.recipeEditing = !m_entityFx.recipeEditing;
        if (m_entityFx.recipeEditing)
        {
            m_entityFx.workingRecipe = m_entityFx.recipes[size_t(m_entityFx.selectedRecipe)];
            m_entityFx.recipeOriginalName = m_entityFx.workingRecipe.name;
            m_entityFx.recipeModified = false;
            m_entityFx.selectedSlot = m_entityFx.workingRecipe.slots.empty() ? -1 : 0;
        }
        else
        {
            m_entityFx.recipeModified = false;
        }
    }
}

void EditorApp::DrawEntityFxRecipeEditorFields()
{
    qray::fx::EffectRecipe &r = m_entityFx.workingRecipe;
    bool edited = false;
    char nameBuf[64] = {};
    std::snprintf(nameBuf, sizeof(nameBuf), "%s", r.name.c_str());
    if (ImGui::InputText("Recipe Name", nameBuf, sizeof(nameBuf)))
    {
        r.name = nameBuf;
        edited = true;
    }
    char catBuf[48] = {};
    std::snprintf(catBuf, sizeof(catBuf), "%s", r.category.c_str());
    if (ImGui::InputText("Category", catBuf, sizeof(catBuf)))
    {
        r.category = catBuf;
        edited = true;
    }
    char descBuf[160] = {};
    std::snprintf(descBuf, sizeof(descBuf), "%s", r.description.c_str());
    if (ImGui::InputText("Description", descBuf, sizeof(descBuf)))
    {
        r.description = descBuf;
        edited = true;
    }

    const std::string originalKey =
        m_entityFx.recipeOriginalName.empty() ? r.name : m_entityFx.recipeOriginalName;
    const int32_t savedIdx = FindEntityFxRecipeIndex(originalKey, false);
    if (FindEntityFxRecipeIndex(originalKey, true) >= 0)
    {
        ImGui::TextDisabled("Built-in/user recipe with custom override active.");
    }
    if (ImGui::Button("Overwrite Slots From Current Binding"))
    {
        if (m_entityFx.selectedBinding >= 0 &&
            size_t(m_entityFx.selectedBinding) < m_entityFx.bindings.size() &&
            !m_entityFx.bindings[size_t(m_entityFx.selectedBinding)].slots.empty())
        {
            r.slots = m_entityFx.bindings[size_t(m_entityFx.selectedBinding)].slots;
            m_entityFx.selectedSlot = int32_t(r.slots.size()) - 1;
            edited = true;
            Notify("copied binding slots into recipe: " + r.name);
        }
    }
    ImGui::Text("Slots in recipe: %zu%s", r.slots.size(),
                m_entityFx.recipeModified ? "  (unsaved)" : "");
    const std::vector<qray::fx::EffectSlot> *savedSlots =
        (savedIdx >= 0 && size_t(savedIdx) < m_entityFx.recipes.size())
            ? &m_entityFx.recipes[size_t(savedIdx)].slots
            : nullptr;
    bool slotEdited = false;
    ImGui::PushID("entity_fx_recipe_slots");
    DrawEntityFxSlotList(r.slots, m_entityFx.selectedSlot,
                         qray::fx::EffectBindingSection::EntityFx, savedSlots, false, slotEdited);
    ImGui::PopID();
    if (edited || slotEdited)
    {
        m_entityFx.recipeModified = true;
    }
}

void EditorApp::SaveWorkingEntityFxRecipe()
{
    qray::fx::EffectRecipe &r = m_entityFx.workingRecipe;
    SanitizeSingleLineEff(r.name);
    SanitizeSingleLineEff(r.category);
    SanitizeSingleLineEff(r.description);
    if (r.name.empty())
    {
        Notify("recipe name cannot be empty");
        return;
    }
    const std::string originalKey =
        m_entityFx.recipeOriginalName.empty() ? r.name : m_entityFx.recipeOriginalName;
    int32_t replaceIdx = FindEntityFxRecipeIndex(originalKey, true);
    if (replaceIdx < 0)
    {
        replaceIdx = FindEntityFxRecipeIndex(r.name, true);
    }
    if (replaceIdx >= 0)
    {
        m_entityFx.userRecipesDoc.recipes[size_t(replaceIdx)] = r;
    }
    else
    {
        m_entityFx.userRecipesDoc.recipes.push_back(r);
    }
    ReloadEntityFxMergedRecipes();
    const int32_t mergedIdx = FindEntityFxRecipeIndex(r.name, false);
    if (mergedIdx >= 0)
    {
        m_entityFx.selectedRecipe = mergedIdx;
    }
    SaveEntityFxRecipesToDisk();
    m_entityFx.recipeOriginalName = r.name;
    m_entityFx.recipeModified = false;
    m_entityFx.recipeEditing = false;
    Notify("saved recipe: " + r.name);
}

void EditorApp::RevertEntityFxWorkingRecipe(int32_t savedIdx)
{
    if (savedIdx < 0 || size_t(savedIdx) >= m_entityFx.recipes.size())
    {
        return;
    }
    m_entityFx.workingRecipe = m_entityFx.recipes[size_t(savedIdx)];
    m_entityFx.recipeOriginalName = m_entityFx.workingRecipe.name;
    m_entityFx.recipeModified = false;
    m_entityFx.selectedSlot = m_entityFx.workingRecipe.slots.empty() ? -1 : 0;
}

void EditorApp::DeleteEntityFxWorkingRecipeOverride()
{
    const std::string originalKey = m_entityFx.recipeOriginalName.empty()
                                        ? m_entityFx.workingRecipe.name
                                        : m_entityFx.recipeOriginalName;
    const int32_t delIdx = FindEntityFxRecipeIndex(originalKey, true);
    if (delIdx < 0)
    {
        return;
    }
    const std::string deletedName = m_entityFx.userRecipesDoc.recipes[size_t(delIdx)].name;
    m_entityFx.userRecipesDoc.recipes.erase(m_entityFx.userRecipesDoc.recipes.begin() +
                                            ptrdiff_t(delIdx));
    ReloadEntityFxMergedRecipes();
    const int32_t mergedIdx = FindEntityFxRecipeIndex(deletedName, false);
    m_entityFx.selectedRecipe = mergedIdx >= 0 ? mergedIdx : 0;
    SaveEntityFxRecipesToDisk();
    m_entityFx.recipeEditing = false;
    m_entityFx.recipeModified = false;
    Notify("deleted user recipe override: " + deletedName);
}

void EditorApp::DrawEntityFxRecipeEditorActions()
{
    const std::string originalKey = m_entityFx.recipeOriginalName.empty()
                                        ? m_entityFx.workingRecipe.name
                                        : m_entityFx.recipeOriginalName;
    const int32_t savedIdx = FindEntityFxRecipeIndex(originalKey, false);
    const bool hasUserOverride = FindEntityFxRecipeIndex(originalKey, true) >= 0;

    if (ImGui::Button("Save Recipe"))
    {
        SaveWorkingEntityFxRecipe();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(savedIdx < 0);
    if (ImGui::Button("Revert Changes"))
    {
        RevertEntityFxWorkingRecipe(savedIdx);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!hasUserOverride);
    if (ImGui::Button("Delete User Override"))
    {
        DeleteEntityFxWorkingRecipeOverride();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Cancel"))
    {
        m_entityFx.recipeEditing = false;
        m_entityFx.recipeModified = false;
        if (m_entityFx.selectedRecipe >= 0 &&
            size_t(m_entityFx.selectedRecipe) < m_entityFx.recipes.size())
        {
            m_entityFx.workingRecipe = m_entityFx.recipes[size_t(m_entityFx.selectedRecipe)];
            m_entityFx.recipeOriginalName = m_entityFx.workingRecipe.name;
        }
    }
}

void EditorApp::DrawEntityFxRecipesSection()
{
    EditorGuiSectionHeader("Effect Recipes (Templates)",
                           "Built-in and custom recipes stored in qray.fx_recipes.yaml. "
                           "You can edit existing templates, create new ones, and override built-ins.");
    DrawEntityFxRecipeCreateButtons();
    DrawEntityFxRecipeSelector();
    if (m_entityFx.recipeEditing)
    {
        DrawEntityFxRecipeEditorFields();
        DrawEntityFxRecipeEditorActions();
    }
}

// ---- viewport overlays & 3D gizmo ----

namespace
{

void BuildEntityFxGizmoConfig(const EditorCameraBasis &cam, const float originUnits[3],
                              const qray::fx::EffectSlot &slot, EditorGizmoConfig &outCfg)
{
    outCfg = EditorGizmoConfig{};
    outCfg.arrowLength = ComputeEntityFxGizmoArrowLength(cam, originUnits);
    outCfg.arcRadiusScale = 1.15f;
    outCfg.axisGrabPixels = 11.0f;
    outCfg.centerGrabPixels = 0.0f;
    outCfg.arcGrabPixels = 11.0f;
    outCfg.strokeThickness = 4.2f;
    outCfg.snapTranslationToInt = false;
    outCfg.rotationArcMask =
        (slot.directionMode == qray::fx::EffectDirectionMode::Local ||
         slot.directionMode == qray::fx::EffectDirectionMode::World)
            ? 0x7u
            : 0u;
}

void BuildPerpendicularBasisFx(const float axis[3], float outU[3], float outV[3])
{
    float a[3] = { axis[0], axis[1], axis[2] };
    const float len = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    if (len > 1e-5f)
    {
        a[0] /= len;
        a[1] /= len;
        a[2] /= len;
    }
    else
    {
        a[0] = 0.0f;
        a[1] = 0.0f;
        a[2] = 1.0f;
    }
    const bool useZ = std::fabs(a[2]) < 0.9f;
    const float ref[3] = { useZ ? 0.0f : 1.0f, 0.0f, useZ ? 1.0f : 0.0f };
    outU[0] = a[1] * ref[2] - a[2] * ref[1];
    outU[1] = a[2] * ref[0] - a[0] * ref[2];
    outU[2] = a[0] * ref[1] - a[1] * ref[0];
    const float uLen = std::sqrt(outU[0] * outU[0] + outU[1] * outU[1] + outU[2] * outU[2]);
    if (uLen > 1e-5f)
    {
        outU[0] /= uLen;
        outU[1] /= uLen;
        outU[2] /= uLen;
    }
    else
    {
        outU[0] = 1.0f;
        outU[1] = 0.0f;
        outU[2] = 0.0f;
    }
    outV[0] = a[1] * outU[2] - a[2] * outU[1];
    outV[1] = a[2] * outU[0] - a[0] * outU[2];
    outV[2] = a[0] * outU[1] - a[1] * outU[0];
}

void DrawOrientedCylinderFx(ImDrawList *draw, const EditorCameraBasis &cam, const float base[3],
                            const float axis[3], float radiusUnits, float heightUnits,
                            const Circle3DStyle &style)
{
    float u[3] = {};
    float v[3] = {};
    BuildPerpendicularBasisFx(axis, u, v);
    DrawCircle3DFx(draw, cam, base, u, v, radiusUnits, style);
    const float top[3] = {
        base[0] + axis[0] * heightUnits,
        base[1] + axis[1] * heightUnits,
        base[2] + axis[2] * heightUnits,
    };
    DrawCircle3DFx(draw, cam, top, u, v, radiusUnits, style);
    for (int i = 0; i < 4; ++i)
    {
        const float ang = 6.2831853f * 0.25f * float(i);
        const float ca = std::cos(ang);
        const float sa = std::sin(ang);
        float bpt[3] = {};
        float tpt[3] = {};
        for (int k = 0; k < 3; ++k)
        {
            const float rk = radiusUnits * (ca * u[k] + sa * v[k]);
            bpt[k] = base[k] + rk;
            tpt[k] = top[k] + rk;
        }
        DrawClippedSegFx(draw, cam, bpt, tpt, style.color, style.thickness * 0.8f);
    }
}

void DrawAxisAlignedBoxFx(ImDrawList *draw, const EditorCameraBasis &cam, const float center[3],
                          const float half[3], const Circle3DStyle &style)
{
    float corners[8][3] = {};
    for (int i = 0; i < 8; ++i)
    {
        corners[i][0] = center[0] + ((i & 1) ? half[0] : -half[0]);
        corners[i][1] = center[1] + ((i & 2) ? half[1] : -half[1]);
        corners[i][2] = center[2] + ((i & 4) ? half[2] : -half[2]);
    }
    static constexpr int kEdges[12][2] = {
        { 0, 1 }, { 2, 3 }, { 4, 5 }, { 6, 7 },
        { 0, 2 }, { 1, 3 }, { 4, 6 }, { 5, 7 },
        { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 },
    };
    for (const auto &e : kEdges)
    {
        DrawClippedSegFx(draw, cam, corners[e[0]], corners[e[1]], style.color, style.thickness);
    }
}

void DrawLightFlashWireframeFx(ImDrawList *draw, const EditorCameraBasis &cam, const float origin[3],
                               const float dirWorld[3], const qray::fx::LightFlashSlotSpec &light,
                               float radiusUnits, const Circle3DStyle &style)
{
    float u[3] = {};
    float v[3] = {};
    BuildPerpendicularBasisFx(dirWorld, u, v);
    DrawCircle3DFx(draw, cam, origin, u, v, radiusUnits, style);
    DrawCircle3DFx(draw, cam, origin, u, dirWorld, radiusUnits, style);
    if (!light.spot)
    {
        return;
    }
    const float halfDeg =
        std::clamp(light.angleOuterDeg > 0.1f ? light.angleOuterDeg : 45.0f, 5.0f, 85.0f);
    const float coneLen = std::max(radiusUnits * 1.6f, 0.35f);
    const float coneR = coneLen * std::tan(halfDeg * (3.14159265f / 180.0f));
    const float center[3] = {
        origin[0] + dirWorld[0] * coneLen,
        origin[1] + dirWorld[1] * coneLen,
        origin[2] + dirWorld[2] * coneLen,
    };
    DrawCircle3DFx(draw, cam, center, u, v, coneR, style);
    for (int i = 0; i < 4; ++i)
    {
        const float ang = 6.2831853f * 0.25f * float(i);
        const float ca = std::cos(ang);
        const float sa = std::sin(ang);
        float rim[3] = {};
        for (int k = 0; k < 3; ++k)
        {
            rim[k] = center[k] + coneR * (ca * u[k] + sa * v[k]);
        }
        DrawClippedSegFx(draw, cam, origin, rim, style.color, style.thickness * 0.75f);
    }
}

} // namespace

void EditorApp::UpdateEntityFxGizmoHover(float cursorX, float cursorY, bool uiWantsMouse)
{
    if (!IsEntityFxPreviewActive() || uiWantsMouse || m_entityFx.selectedBinding < 0 ||
        size_t(m_entityFx.selectedBinding) >= m_entityFx.bindings.size())
    {
        m_entityFx.gizmo.ClearHover();
        return;
    }
    const auto &b = m_entityFx.bindings[size_t(m_entityFx.selectedBinding)];
    if (m_entityFx.selectedSlot < 0 || size_t(m_entityFx.selectedSlot) >= b.slots.size())
    {
        m_entityFx.gizmo.ClearHover();
        return;
    }
    if (m_entityFx.gizmo.IsDragging())
    {
        return;
    }
    const auto &slot = b.slots[size_t(m_entityFx.selectedSlot)];
    const EntityFxPreviewFrame frame = ComputeEntityFxPreviewFrame();
    const EntityFxSlotWorldPose slotPose =
        ComputeEntityFxSlotWorldPose(frame, b, slot, m_entityFx.previewVelocity);
    EditorGizmoPose pose;
    std::copy_n(slotPose.originUnits, 3, pose.origin);
    std::memcpy(pose.axes, slotPose.axesWorld, sizeof(pose.axes));
    const EditorCameraBasis cam = CameraBasis();
    EditorGizmoConfig cfg;
    BuildEntityFxGizmoConfig(cam, pose.origin, slot, cfg);
    m_entityFx.gizmo.UpdateHover(cam, pose, cfg, cursorX, cursorY, false);
}

bool EditorApp::BeginEntityFxGizmoDrag(const EditorEvent &event)
{
    if (!IsEntityFxPreviewActive() || m_entityFx.selectedBinding < 0 ||
        size_t(m_entityFx.selectedBinding) >= m_entityFx.bindings.size())
    {
        return false;
    }
    auto &b = m_entityFx.bindings[size_t(m_entityFx.selectedBinding)];
    if (m_entityFx.selectedSlot < 0 || size_t(m_entityFx.selectedSlot) >= b.slots.size())
    {
        return false;
    }
    auto &slot = b.slots[size_t(m_entityFx.selectedSlot)];
    const EntityFxPreviewFrame frame = ComputeEntityFxPreviewFrame();
    std::copy_n(slot.offset, 3, m_entityFx.gizmoStartOffset);
    std::copy_n(slot.direction, 3, m_entityFx.gizmoStartDirection);
    NormalizeDirEff(m_entityFx.gizmoStartDirection);
    std::memcpy(m_entityFx.gizmoStartRot, frame.rotation, sizeof(m_entityFx.gizmoStartRot));
    m_entityFx.gizmoStartScale = std::max(frame.visualScale, 1e-4f);
    m_entityFx.gizmoStartOffsetSpace = slot.offsetSpace;
    m_entityFx.gizmoStartDirMode = slot.directionMode;

    const EntityFxSlotWorldPose slotPose =
        ComputeEntityFxSlotWorldPose(frame, b, slot, m_entityFx.previewVelocity);
    EditorGizmoPose pose;
    std::copy_n(slotPose.originUnits, 3, pose.origin);
    std::memcpy(pose.axes, slotPose.axesWorld, sizeof(pose.axes));
    const EditorCameraBasis cam = CameraBasis();
    EditorGizmoConfig cfg;
    BuildEntityFxGizmoConfig(cam, pose.origin, slot, cfg);
    return m_entityFx.gizmo.BeginDrag(cam, pose, cfg, event.x, event.y, slotPose.dirWorld);
}

bool EditorApp::UpdateEntityFxGizmoDrag(float cursorX, float cursorY)
{
    if (!m_entityFx.gizmo.IsDragging() || m_entityFx.selectedBinding < 0 ||
        size_t(m_entityFx.selectedBinding) >= m_entityFx.bindings.size())
    {
        return false;
    }
    auto &b = m_entityFx.bindings[size_t(m_entityFx.selectedBinding)];
    if (m_entityFx.selectedSlot < 0 || size_t(m_entityFx.selectedSlot) >= b.slots.size())
    {
        return false;
    }
    auto &slot = b.slots[size_t(m_entityFx.selectedSlot)];
    if (m_entityFx.gizmo.IsDraggingRotation())
    {
        if (m_entityFx.gizmoStartDirMode != qray::fx::EffectDirectionMode::Local &&
            m_entityFx.gizmoStartDirMode != qray::fx::EffectDirectionMode::World)
        {
            return false;
        }
        float newDir[3] = {};
        if (!m_entityFx.gizmo.ComputeDragDirectionWorld(CameraBasis().forward, cursorX, cursorY,
                                                        newDir))
        {
            return false;
        }
        if (m_entityFx.gizmoStartDirMode == qray::fx::EffectDirectionMode::Local)
        {
            RotateEntityFxWorldToLocal(m_entityFx.gizmoStartRot, newDir, slot.direction);
        }
        else
        {
            std::copy_n(newDir, 3, slot.direction);
        }
        NormalizeDirEff(slot.direction);
        MarkEntityFxEdited(true);
        return true;
    }

    float deltaUnits[3] = {};
    if (!m_entityFx.gizmo.ComputeDragTranslationWorld(cursorX, cursorY, deltaUnits))
    {
        return false;
    }
    const float scalePart = (std::fabs(b.scale) > 1e-4f) ? b.scale : 1.0f;
    const float invDenom =
        1.0f / (scalePart * m_entityFx.gizmoStartScale * kEditorUnitsPerMeter);
    float deltaLocal[3] = {};
    if (m_entityFx.gizmoStartOffsetSpace == qray::fx::EffectOffsetSpace::Local)
    {
        RotateEntityFxWorldToLocal(m_entityFx.gizmoStartRot, deltaUnits, deltaLocal);
        deltaLocal[0] *= invDenom;
        deltaLocal[1] *= invDenom;
        deltaLocal[2] *= invDenom;
    }
    else
    {
        deltaLocal[0] = deltaUnits[0] * invDenom;
        deltaLocal[1] = deltaUnits[1] * invDenom;
        deltaLocal[2] = deltaUnits[2] * invDenom;
    }
    for (int a = 0; a < 3; ++a)
    {
        slot.offset[a] = m_entityFx.gizmoStartOffset[a] + deltaLocal[a];
    }
    MarkEntityFxEdited(true);
    return true;
}

bool EditorApp::UpdateEntityFxGizmoDragFromEvent(const EditorEvent &event)
{
    if (m_looking || !m_entityFx.gizmo.IsDragging())
    {
        return false;
    }
    return UpdateEntityFxGizmoDrag(event.x, event.y);
}

void EditorApp::FinishEntityFxGizmoDrag(bool kept)
{
    if (!m_entityFx.gizmo.IsDragging())
    {
        return;
    }
    m_entityFx.gizmo.EndDrag();
    if (!kept && m_entityFx.selectedBinding >= 0 &&
        size_t(m_entityFx.selectedBinding) < m_entityFx.bindings.size())
    {
        auto &b = m_entityFx.bindings[size_t(m_entityFx.selectedBinding)];
        if (m_entityFx.selectedSlot >= 0 && size_t(m_entityFx.selectedSlot) < b.slots.size())
        {
            auto &slot = b.slots[size_t(m_entityFx.selectedSlot)];
            std::copy_n(m_entityFx.gizmoStartOffset, 3, slot.offset);
            std::copy_n(m_entityFx.gizmoStartDirection, 3, slot.direction);
            MarkEntityFxEdited(true);
        }
    }
}

void EditorApp::HandleEntityFxViewportMouseButton(const EditorEvent &event)
{
    if (!IsEntityFxPreviewActive())
    {
        return;
    }
    if (event.button == 0 && event.down)
    {
        if (m_ui.WantsMouse())
        {
            return;
        }
        if (BeginEntityFxGizmoDrag(event))
        {
            m_entityFx.orbitPressWasClick = false;
            return;
        }
        m_entityFx.orbitPressWasClick = true;
        m_entityFx.orbitPressCursor[0] = event.x;
        m_entityFx.orbitPressCursor[1] = event.y;
        m_lastMouseX = int32_t(std::lround(event.x));
        m_lastMouseY = int32_t(std::lround(event.y));
        m_previewModelDragging = true;
    }
    else if (event.button == 0 && !event.down)
    {
        if (m_entityFx.gizmo.IsDragging())
        {
            FinishEntityFxGizmoDrag(true);
        }
        else if (m_entityFx.orbitPressWasClick)
        {
            m_entityFx.orbitPressWasClick = false;
            if (!m_ui.WantsMouse() &&
                std::fabs(event.x - m_entityFx.orbitPressCursor[0]) < 3.0f &&
                std::fabs(event.y - m_entityFx.orbitPressCursor[1]) < 3.0f)
            {
                // Short click in viewport triggers preview event for quick inspection.
                TriggerEntityFxPreviewEvent();
            }
        }
        m_previewModelDragging = false;
    }
}

void EditorApp::DrawEntityFxViewportExtras(ImDrawList *drawList, const EditorCameraBasis &cam)
{
    if (!m_entityFx.gizmo.IsDragging())
    {
        UpdateEntityFxGizmoHover(m_ui.MouseX(), m_ui.MouseY(), m_showPanel && m_ui.WantsMouse());
    }
    if (!IsEntityFxPreviewActive() || m_choosingMode)
    {
        return;
    }
    const EntityFxPreviewFrame frame = ComputeEntityFxPreviewFrame();
    const float triadLen = ComputeScreenRelativeWorldUnits(cam, frame.entityOriginUnits, 40.0f);
    const float tx[3] = { frame.entityOriginUnits[0] + triadLen, frame.entityOriginUnits[1],
                          frame.entityOriginUnits[2] };
    const float ty[3] = { frame.entityOriginUnits[0], frame.entityOriginUnits[1] + triadLen,
                          frame.entityOriginUnits[2] };
    const float tz[3] = { frame.entityOriginUnits[0], frame.entityOriginUnits[1],
                          frame.entityOriginUnits[2] + triadLen };
    DrawClippedSegFx(drawList, cam, frame.entityOriginUnits, tx, IM_COL32(235, 84, 84, 210), 1.6f);
    DrawClippedSegFx(drawList, cam, frame.entityOriginUnits, ty, IM_COL32(84, 224, 96, 210), 1.6f);
    DrawClippedSegFx(drawList, cam, frame.entityOriginUnits, tz, IM_COL32(92, 152, 255, 210), 1.6f);

    if (m_entityFx.selectedBinding < 0 ||
        size_t(m_entityFx.selectedBinding) >= m_entityFx.bindings.size())
    {
        return;
    }
    const qray::fx::EffectBinding &b = m_entityFx.bindings[size_t(m_entityFx.selectedBinding)];

    for (size_t si = 0; si < b.slots.size(); ++si)
    {
        const qray::fx::EffectSlot &slot = b.slots[si];
        if (!slot.enabled)
        {
            continue;
        }
        const EntityFxSlotWorldPose slotPose =
            ComputeEntityFxSlotWorldPose(frame, b, slot, m_entityFx.previewVelocity);
        const float *origin = slotPose.originUnits;
        const bool sel = int32_t(si) == m_entityFx.selectedSlot;
        const ImU32 col = SlotTypeAccent(slot.type, true);
        const float thick = sel ? 2.4f : 1.4f;
        DrawClippedSegFx(drawList, cam, frame.entityOriginUnits, origin,
                         IM_COL32(190, 200, 220, 140), 1.2f);
        const float dirLen = ComputeScreenRelativeWorldUnits(cam, origin, 56.0f);
        const float tip[3] = {
            origin[0] + slotPose.dirWorld[0] * dirLen,
            origin[1] + slotPose.dirWorld[1] * dirLen,
            origin[2] + slotPose.dirWorld[2] * dirLen,
        };
        DrawClippedSegFx(drawList, cam, origin, tip, col, thick);

        const float scaleUnits =
            std::max(0.01f, b.scale * frame.visualScale * slot.scale) * kEditorUnitsPerMeter;
        const Circle3DStyle style{ col, thick, 20 };
        if (slot.type == qray::fx::EffectSlotType::Distortion)
        {
            if (slot.distortion.type == qray::fx::EffectDistortionType::HeatBox)
            {
                const float half[3] = {
                    std::max(0.005f, slot.distortion.boxSize[0] * 0.5f) * scaleUnits,
                    std::max(0.005f, slot.distortion.boxSize[1] * 0.5f) * scaleUnits,
                    std::max(0.005f, slot.distortion.boxSize[2] * 0.5f) * scaleUnits,
                };
                DrawAxisAlignedBoxFx(drawList, cam, origin, half, style);
            }
            else
            {
                const float rUnits = std::max(0.005f, slot.distortion.radius) * scaleUnits;
                const float hUnits = std::max(0.005f, slot.distortion.height) * scaleUnits;
                DrawOrientedCylinderFx(drawList, cam, origin, slotPose.dirWorld, rUnits, hUnits,
                                       style);
            }
        }
        else if (slot.type == qray::fx::EffectSlotType::LightFlash)
        {
            const float rUnits = std::max(0.005f, slot.light.radius) * scaleUnits;
            DrawLightFlashWireframeFx(drawList, cam, origin, slotPose.dirWorld, slot.light, rUnits,
                                      style);
        }
    }

    if (m_entityFx.selectedSlot >= 0 && size_t(m_entityFx.selectedSlot) < b.slots.size())
    {
        const qray::fx::EffectSlot &slot = b.slots[size_t(m_entityFx.selectedSlot)];
        const EntityFxSlotWorldPose slotPose =
            ComputeEntityFxSlotWorldPose(frame, b, slot, m_entityFx.previewVelocity);
        EditorGizmoPose pose;
        std::copy_n(slotPose.originUnits, 3, pose.origin);
        std::memcpy(pose.axes, slotPose.axesWorld, sizeof(pose.axes));
        EditorGizmoConfig cfg;
        BuildEntityFxGizmoConfig(cam, pose.origin, slot, cfg);
        m_entityFx.gizmo.Draw(drawList, cam, pose, cfg);
    }
}
