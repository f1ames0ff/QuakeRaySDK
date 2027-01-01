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

#include "EditorUndoHistory.h"

#include <utility>

namespace
{

const std::string &EmptyUndoLabel()
{
    static const std::string kEmpty;
    return kEmpty;
}

bool SkyOrSettingsDiffer(const EditorUndoState &prev, const EditorUndoState &next)
{
    return !(prev.settings == next.settings) || !(prev.sun == next.sun) ||
           !(prev.skyGlobals == next.skyGlobals) || !(prev.skyLevel == next.skyLevel) ||
           !(prev.skyRendered == next.skyRendered) || prev.skyGlobal != next.skyGlobal;
}

bool LightsDiffer(const EditorUndoState &prev, const EditorUndoState &next)
{
    return prev.mapLights != next.mapLights || prev.customLights != next.customLights ||
           prev.emitterLightOverrides != next.emitterLightOverrides;
}

} // namespace

std::string DescribeEditorUndoChange(const EditorUndoState &prev, const EditorUndoState &next)
{
    struct CategoryCheck
    {
        bool changed;
        const char *label;
    };

    const CategoryCheck checks[] = {
        { prev.modifiedMaterials != next.modifiedMaterials, "Materials" },
        { prev.decorations != next.decorations ||
              prev.hasSavedDecorations != next.hasSavedDecorations,
          "Models" },
        { LightsDiffer(prev, next), "Lights" },
        { prev.levelEffects != next.levelEffects ||
              prev.hasSavedEffects != next.hasSavedEffects,
          "Effects" },
        { prev.entityEffects != next.entityEffects, "Entity FX" },
        { prev.particleEmitters != next.particleEmitters || prev.vectorFields != next.vectorFields,
          "Particles" },
        { prev.localLightVolumes != next.localLightVolumes ||
              prev.hasSavedLocalVolumes != next.hasSavedLocalVolumes,
          "Local Volumes" },
        { prev.overlayState != next.overlayState ||
              prev.hasSavedOverlays != next.hasSavedOverlays,
          "Overlays" },
        { prev.surfaceState != next.surfaceState ||
              prev.hasSavedSurfaces != next.hasSavedSurfaces,
          "Surfaces & Groups" },
        { SkyOrSettingsDiffer(prev, next), "Sky & Settings" },
    };

    const char *matches[9] = {};
    size_t matchCount = 0;

    for (const CategoryCheck &check : checks)
    {
        if (check.changed)
        {
            matches[matchCount++] = check.label;
        }
    }

    if (matchCount == 0u)
    {
        return "Edit";
    }
    if (matchCount == 1u)
    {
        return matches[0];
    }
    if (matchCount == 2u)
    {
        return std::string(matches[0]) + " + " + matches[1];
    }
    return "Scene";
}

EditorUndoHistory::EditorUndoHistory(size_t maxSteps)
    : m_maxSteps(maxSteps > 0u ? maxSteps : 1u)
{
}

void EditorUndoHistory::Clear()
{
    m_initialized = false;
    m_materialOrigin.clear();
    m_current = EditorUndoSnapshot{};
    m_undoStack.clear();
    m_redoStack.clear();
}

void EditorUndoHistory::Reset(const EditorMaterialTable &initialMaterials,
                              EditorUndoSnapshot initialSnapshot)
{
    Clear();
    for (size_t i = 0; i < initialMaterials.Count(); i++)
    {
        m_materialOrigin.emplace(initialMaterials.NameAt(i), initialMaterials.At(i));
    }
    m_current = std::move(initialSnapshot);
    m_current.state.modifiedMaterials = CaptureModifiedMaterials(initialMaterials);
    m_current.label.clear();
    m_initialized = true;
}

const std::string &EditorUndoHistory::NextUndoLabel() const
{
    if (!CanUndo())
    {
        return EmptyUndoLabel();
    }
    return m_current.label;
}

const std::string &EditorUndoHistory::NextRedoLabel() const
{
    if (!CanRedo())
    {
        return EmptyUndoLabel();
    }
    return m_redoStack.back().label;
}

void EditorUndoHistory::RegisterInitialMaterialIfAbsent(const std::string &name,
                                                        const EditorMaterialParams &params)
{
    if (m_initialized && !name.empty())
    {
        m_materialOrigin.try_emplace(name, params);
    }
}

std::map<std::string, EditorMaterialParams> EditorUndoHistory::CaptureModifiedMaterials(
    const EditorMaterialTable &materials) const
{
    std::map<std::string, EditorMaterialParams> modified;
    for (size_t i = 0; i < materials.Count(); i++)
    {
        const std::string &name = materials.NameAt(i);
        const EditorMaterialParams &params = materials.At(i);
        const auto origIt = m_materialOrigin.find(name);
        if (origIt == m_materialOrigin.end() || !(origIt->second == params))
        {
            modified.emplace(name, params);
        }
    }
    return modified;
}

void EditorUndoHistory::PushUndoEntry(EditorUndoSnapshot entry)
{
    m_undoStack.push_back(std::move(entry));
    while (m_undoStack.size() > m_maxSteps)
    {
        m_undoStack.pop_front();
    }
}

bool EditorUndoHistory::CommitIfChanged(EditorUndoSnapshot nextSnapshot)
{
    if (!m_initialized)
    {
        return false;
    }

    if (nextSnapshot.state == m_current.state)
    {
        m_current.selection = std::move(nextSnapshot.selection);
        return false;
    }

    if (nextSnapshot.label.empty())
    {
        nextSnapshot.label = DescribeEditorUndoChange(m_current.state, nextSnapshot.state);
    }

    PushUndoEntry(std::move(m_current));
    m_current = std::move(nextSnapshot);
    m_redoStack.clear();
    return true;
}

const EditorUndoSnapshot *EditorUndoHistory::Undo(std::string *outLabel)
{
    if (!CanUndo())
    {
        return nullptr;
    }

    if (outLabel != nullptr)
    {
        *outLabel = m_current.label;
    }

    m_redoStack.push_back(std::move(m_current));
    m_current = std::move(m_undoStack.back());
    m_undoStack.pop_back();
    return &m_current;
}

const EditorUndoSnapshot *EditorUndoHistory::Redo(std::string *outLabel)
{
    if (!CanRedo())
    {
        return nullptr;
    }

    if (outLabel != nullptr)
    {
        *outLabel = m_redoStack.back().label;
    }

    PushUndoEntry(std::move(m_current));
    m_current = std::move(m_redoStack.back());
    m_redoStack.pop_back();
    return &m_current;
}

bool ApplyEditorUndoMaterials(EditorMaterialTable &materials,
                              const std::map<std::string, EditorMaterialParams> &origin,
                              const std::map<std::string, EditorMaterialParams> &modified)
{
    bool changed = false;

    for (size_t i = 0; i < materials.Count(); i++)
    {
        const std::string &name = materials.NameAt(i);
        const auto modIt = modified.find(name);
        if (modIt != modified.end())
        {
            if (!(materials.At(i) == modIt->second))
            {
                materials.At(i) = modIt->second;
                changed = true;
            }
            continue;
        }

        const auto origIt = origin.find(name);
        const EditorMaterialParams fallback =
            (origIt != origin.end()) ? origIt->second : EditorMaterialParams{};
        if (!(materials.At(i) == fallback))
        {
            materials.At(i) = fallback;
            changed = true;
        }
    }

    for (const auto &kv : modified)
    {
        if (materials.IndexOf(kv.first) >= 0)
        {
            continue;
        }
        const int32_t idx = materials.Ensure(kv.first);
        if (idx >= 0)
        {
            materials.At(size_t(idx)) = kv.second;
            changed = true;
        }
    }

    return changed;
}

std::vector<std::string> CollectDirtyMaterialNames(
    const EditorMaterialTable &current, const EditorMaterialTable &baseline,
    const std::function<EditorMaterialParams(const std::string &)> &defaultLookup)
{
    std::vector<std::string> dirty;
    for (size_t i = 0; i < current.Count(); i++)
    {
        const std::string &name = current.NameAt(i);
        const EditorMaterialParams &curParams = current.At(i);
        const int32_t baseIdx = baseline.IndexOf(name);
        const EditorMaterialParams baseParams =
            baseIdx >= 0 ? baseline.At(size_t(baseIdx))
                         : (defaultLookup ? defaultLookup(name) : EditorMaterialParams{});
        if (!(curParams == baseParams))
        {
            dirty.push_back(name);
        }
    }
    return dirty;
}
