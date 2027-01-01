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

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include <qray/entity_effects.h>

#include "EditorDecorations.h"
#include "EditorMaterial.h"
#include "EditorOverlayPipeline.h"
#include "EditorParticles.h"
#include "EditorSession.h"
#include "EditorSettings.h"
#include "Scene.h"

inline constexpr size_t kEditorUndoMaxSteps = 100;

struct EditorUndoSelection
{
    int32_t selectedMaterial = -1;
    int32_t selectedLight = -1;
    std::vector<int32_t> selectedLights;
    int32_t selectedCustomLight = -1;
    std::vector<int32_t> selectedCustomLights;
    int32_t selectedEffect = -1;
    int32_t selectedEntityFxBinding = -1;
    int32_t selectedEntityFxSlot = -1;
    int32_t selectedParticleEmitter = -1;
    int32_t selectedVectorField = -1;
    int32_t selectedDecoration = -1;
    int32_t selectedLocalVolume = -1;
    int32_t selectedOverlay = -1;
    std::vector<int32_t> selectedOverlays;
    int32_t selectedAuthoredDecal = -1;
    std::vector<int32_t> selectedAuthoredDecals;
    std::vector<int32_t> selectedSurfaceIslands;
    std::vector<std::pair<int32_t, int32_t>> selectedSurfaceFaces;
};

struct EditorUndoState
{
    std::map<std::string, EditorMaterialParams> modifiedMaterials;
    EditorRenderSettings settings;
    EditorSunState sun;
    EditorLevelSky skyGlobals;
    EditorLevelSky skyLevel;
    EditorLevelSky skyRendered;
    bool skyGlobal = true;
    std::vector<EditorLight> mapLights;
    std::vector<EditorLight> customLights;
    std::vector<EditorEmitterLightOverride> emitterLightOverrides;
    std::vector<EditorLevelEffect> levelEffects;
    bool hasSavedEffects = false;
    std::vector<qray::fx::EffectBinding> entityEffects;
    std::vector<EditorParticleEmitterDef> particleEmitters;
    std::vector<EditorVectorFieldDef> vectorFields;
    std::vector<EditorModelDecoration> decorations;
    bool hasSavedDecorations = false;
    std::vector<EditorLocalLightVolume> localLightVolumes;
    bool hasSavedLocalVolumes = false;
    EditorOverlayLevelState overlayState;
    bool hasSavedOverlays = false;
    EditorSurfaceLevelState surfaceState;
    bool hasSavedSurfaces = false;

    bool operator==(const EditorUndoState &) const = default;
};

struct EditorUndoSnapshot
{
    EditorUndoState state;
    EditorUndoSelection selection;
    std::string label;
};

std::string DescribeEditorUndoChange(const EditorUndoState &prev, const EditorUndoState &next);

class EditorUndoHistory
{
public:
    explicit EditorUndoHistory(size_t maxSteps = kEditorUndoMaxSteps);

    void Clear();
    void Reset(const EditorMaterialTable &initialMaterials, EditorUndoSnapshot initialSnapshot);

    bool IsInitialized() const { return m_initialized; }
    size_t MaxSteps() const { return m_maxSteps; }
    size_t UndoCount() const { return m_undoStack.size(); }
    size_t RedoCount() const { return m_redoStack.size(); }
    bool CanUndo() const { return m_initialized && !m_undoStack.empty(); }
    bool CanRedo() const { return m_initialized && !m_redoStack.empty(); }

    const std::string &NextUndoLabel() const;
    const std::string &NextRedoLabel() const;
    const EditorUndoSnapshot &Current() const { return m_current; }
    const std::map<std::string, EditorMaterialParams> &MaterialOrigin() const
    {
        return m_materialOrigin;
    }

    void RegisterInitialMaterialIfAbsent(const std::string &name,
                                         const EditorMaterialParams &params);
    std::map<std::string, EditorMaterialParams> CaptureModifiedMaterials(
        const EditorMaterialTable &materials) const;

    bool CommitIfChanged(EditorUndoSnapshot nextSnapshot);
    const EditorUndoSnapshot *Undo(std::string *outLabel = nullptr);
    const EditorUndoSnapshot *Redo(std::string *outLabel = nullptr);

private:
    void PushUndoEntry(EditorUndoSnapshot entry);

    size_t m_maxSteps = kEditorUndoMaxSteps;
    bool m_initialized = false;
    std::map<std::string, EditorMaterialParams> m_materialOrigin;
    EditorUndoSnapshot m_current;
    std::deque<EditorUndoSnapshot> m_undoStack;
    std::deque<EditorUndoSnapshot> m_redoStack;
};

bool ApplyEditorUndoMaterials(EditorMaterialTable &materials,
                              const std::map<std::string, EditorMaterialParams> &origin,
                              const std::map<std::string, EditorMaterialParams> &modified);

std::vector<std::string> CollectDirtyMaterialNames(
    const EditorMaterialTable &current, const EditorMaterialTable &baseline,
    const std::function<EditorMaterialParams(const std::string &)> &defaultLookup);
