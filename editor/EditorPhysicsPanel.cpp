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
#include "EditorDismember.h"
#include "EditorGizmo.h"
#include "EditorGui.h"
#include "EditorPhysicsDebug.h"
#include "EditorSpatial.h"

#ifdef QR_EDITOR_HAS_JOLT_PHYSICS
#include <qray/physics.h>
#endif

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <vector>

namespace
{

constexpr uint64_t kPhysicsPreviewBaseUniqueId = 0x72000000ULL;
constexpr float kPhysicsGizmoArrowLength = 2.35f;
constexpr float kPhysicsGizmoStrokeThickness = 4.5f;

std::string LowercaseCopy(const std::string &s)
{
    std::string out = s;
    for (char &c : out)
    {
        if (c >= 'A' && c <= 'Z')
        {
            c = char(c - 'A' + 'a');
        }
    }
    return out;
}

bool ContainsAsciiCI(const std::string &hay, const char *needle)
{
    if (needle == nullptr || needle[0] == '\0')
    {
        return true;
    }
    const std::string lowHay = LowercaseCopy(hay);
    const std::string lowNeedle = LowercaseCopy(needle);
    return lowHay.find(lowNeedle) != std::string::npos;
}

std::filesystem::path CanonicalOrNormal(const std::filesystem::path &p)
{
    std::error_code ec;
    const std::filesystem::path canon = std::filesystem::weakly_canonical(p, ec);
    return ec ? p.lexically_normal() : canon;
}

std::string ResolveBaseDismemberYamlPath(const std::string &activePath, const std::string &gamePath,
                                         const std::string &initialGamePath)
{
    const std::filesystem::path activeCanon =
        activePath.empty() ? std::filesystem::path{}
                           : CanonicalOrNormal(std::filesystem::path(activePath));
    std::vector<std::filesystem::path> candidates;
    if (!gamePath.empty())
    {
        const std::filesystem::path modPath = std::filesystem::path(gamePath).lexically_normal();
        candidates.push_back(modPath.parent_path() / "id1" / "qray.dismember.yaml");
        candidates.push_back(modPath.parent_path().parent_path() / "id1" / "qray.dismember.yaml");
    }
    if (!initialGamePath.empty())
    {
        candidates.push_back(std::filesystem::path(initialGamePath).lexically_normal() /
                             "qray.dismember.yaml");
    }

    std::error_code ec;
    for (const std::filesystem::path &cand : candidates)
    {
        if (std::filesystem::is_regular_file(cand, ec) && CanonicalOrNormal(cand) != activeCanon)
        {
            return cand.string();
        }
    }
    return {};
}

int32_t FindPresetIndex(const std::vector<EditorDismemberPreset> &presets,
                        const std::string &normModelName)
{
    for (size_t i = 0; i < presets.size(); i++)
    {
        if (NormalizeDismemberModelName(presets[i].modelName) == normModelName)
        {
            return int32_t(i);
        }
    }
    return -1;
}

bool PresetIsEmptyDefault(const EditorDismemberPreset &p)
{
    return p.cuts.empty() && p.tier == EditorDismemberTier::Auto && p.refFrame == 0;
}

void UpsertOrErasePreset(std::vector<EditorDismemberPreset> &presets,
                         const EditorDismemberPreset &working)
{
    const std::string norm = NormalizeDismemberModelName(working.modelName);
    if (norm.empty())
    {
        return;
    }
    const int32_t idx = FindPresetIndex(presets, norm);
    if (PresetIsEmptyDefault(working))
    {
        if (idx >= 0)
        {
            presets.erase(presets.begin() + ptrdiff_t(idx));
        }
        return;
    }
    EditorDismemberPreset clean = working;
    clean.modelName = norm;
    if (idx >= 0)
    {
        presets[size_t(idx)] = std::move(clean);
    }
    else
    {
        presets.push_back(std::move(clean));
    }
}

EditorDismemberPreset ResolveBaselineDismemberPreset(
    const std::string &norm, int32_t maxFrame,
    const std::vector<EditorDismemberPreset> &baselinePresets,
    const std::vector<EditorDismemberPreset> &baseModPresets)
{
    EditorDismemberPreset result;
    const int32_t baseIdx = FindPresetIndex(baselinePresets, norm);
    if (baseIdx >= 0)
    {
        result = baselinePresets[size_t(baseIdx)];
    }
    else
    {
        const int32_t inheritedIdx = FindPresetIndex(baseModPresets, norm);
        if (inheritedIdx >= 0)
        {
            result = baseModPresets[size_t(inheritedIdx)];
        }
    }
    result.modelName = norm;
    result.refFrame = std::clamp(result.refFrame, 0, std::max(0, maxFrame));
    return result;
}

uint32_t DrawPhysicsClipboardRow(const char *actionId, const std::string &fullLabel, bool canPaste,
                                 bool canRemove)
{
    const float startX = ImGui::GetCursorPosX();
    const float availW = EditorGuiRowAvailWidth();
    const float actionsW = EditorGuiBlockActionsWidth(canRemove);
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float maxTextW = std::max(80.0f * EditorGuiScale(), availW - actionsW - spacing);
    const std::string shown = EditorGuiEllipsize(fullLabel.c_str(), maxTextW);

    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", shown.c_str());
    if (shown != fullLabel && ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("%s", fullLabel.c_str());
    }
    ImGui::SameLine(startX + availW - actionsW);
    return EditorGuiBlockActions(actionId, true, canPaste, canRemove);
}

void CutLocalToWorldPoint(const float localPos[3], const float worldCenter[3], float scale,
                          const float rotation[3][3], float outWorld[3])
{
    for (int row = 0; row < 3; row++)
    {
        outWorld[row] = worldCenter[row] +
                        scale * (rotation[row][0] * localPos[0] + rotation[row][1] * localPos[1] +
                                 rotation[row][2] * localPos[2]);
    }
}

void CutLocalVecToWorldDir(const float localVec[3], const float rotation[3][3], float outWorld[3])
{
    for (int row = 0; row < 3; row++)
    {
        outWorld[row] = rotation[row][0] * localVec[0] + rotation[row][1] * localVec[1] +
                        rotation[row][2] * localVec[2];
    }
}

void WorldDirToCutLocalVec(const float worldVec[3], const float rotation[3][3], float outLocal[3])
{
    for (int col = 0; col < 3; col++)
    {
        outLocal[col] = rotation[0][col] * worldVec[0] + rotation[1][col] * worldVec[1] +
                        rotation[2][col] * worldVec[2];
    }
}

void RemapCutParentsAfterErase(std::vector<EditorCutPlaneDef> &cuts, int32_t removedIdx)
{
    const int32_t removedPiece = removedIdx + 1;
    for (size_t i = 0; i < cuts.size(); i++)
    {
        if (cuts[i].parentPiece == removedPiece)
        {
            cuts[i].parentPiece = 0;
        }
        else if (cuts[i].parentPiece > removedPiece)
        {
            cuts[i].parentPiece -= 1;
        }
        if (cuts[i].parentPiece > int32_t(i))
        {
            cuts[i].parentPiece = 0;
        }
    }
}

std::string MakeUniqueCutName(const std::vector<EditorCutPlaneDef> &cuts,
                              const std::string &preferred)
{
    const auto isUsed = [&](const std::string &candidate) {
        const std::string low = LowercaseCopy(candidate);
        for (const EditorCutPlaneDef &c : cuts)
        {
            if (LowercaseCopy(c.name) == low)
            {
                return true;
            }
        }
        return false;
    };

    if (!preferred.empty() && !isUsed(preferred))
    {
        return preferred;
    }

    for (size_t idx = 1; idx <= cuts.size() + 1; idx++)
    {
        std::string candidate = "limb_" + std::to_string(idx);
        if (!isUsed(candidate))
        {
            return candidate;
        }
    }
    return "limb_" + std::to_string(cuts.size() + 1);
}

int32_t PickDefaultPhysicsModelIndex(const std::vector<EditorAssetCatalogEntry> &catalog)
{
    for (size_t i = 0; i < catalog.size(); i++)
    {
        if (IsLikelyCharacterCatalogModel(catalog[i].path))
        {
            return int32_t(i);
        }
    }
    return catalog.empty() ? -1 : 0;
}

bool EditCutNameInput(std::string &name)
{
    char buf[48] = {};
    std::snprintf(buf, sizeof(buf), "%s", name.c_str());
    const float labelW = kEditorGuiLabelWidth * EditorGuiScale();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Cut Name");
    ImGui::SameLine(labelW);
    ImGui::SetNextItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x));
    if (ImGui::InputText("##phys_cut_name", buf, sizeof(buf)))
    {
        name = buf;
        if (name.size() > 31)
        {
            name.resize(31);
        }
        return true;
    }
    return false;
}

void RotatePointEulerDeg(const float p[3], const float anglesRad[3], float out[3])
{
    const float cx = std::cos(anglesRad[0]), sx = std::sin(anglesRad[0]);
    const float cy = std::cos(anglesRad[1]), sy = std::sin(anglesRad[1]);
    const float cz = std::cos(anglesRad[2]), sz = std::sin(anglesRad[2]);
    // Roll around X, pitch around Y, yaw around Z
    const float x1 = p[0];
    const float y1 = p[1] * cx - p[2] * sx;
    const float z1 = p[1] * sx + p[2] * cx;
    const float x2 = x1 * cy + z1 * sy;
    const float y2 = y1;
    const float z2 = -x1 * sy + z1 * cy;
    out[0] = x2 * cz - y2 * sz;
    out[1] = x2 * sz + y2 * cz;
    out[2] = z2;
}

} // namespace

void EditorApp::ApplyCutParentPoint(const PhysicsCutParentTransform &xf, const float localPos[3],
                                    float outLocal[3])
{
    if (xf.hasSim)
    {
        const float rel[3] = {
            localPos[0] - xf.pivot[0],
            localPos[1] - xf.pivot[1],
            localPos[2] - xf.pivot[2],
        };
        float rotPos[3] = {};
        RotatePointEulerDeg(rel, xf.angles, rotPos);
        outLocal[0] = xf.pivot[0] + rotPos[0] + xf.offset[0];
        outLocal[1] = xf.pivot[1] + rotPos[1] + xf.offset[1];
        outLocal[2] = xf.pivot[2] + rotPos[2] + xf.offset[2];
        return;
    }

    outLocal[0] = localPos[0] + xf.offset[0];
    outLocal[1] = localPos[1] + xf.offset[1];
    outLocal[2] = localPos[2] + xf.offset[2];
}

namespace
{

const float *ResolveStaticCutParentOffset(const EditorDismemberEvalResult &eval, int32_t cutIndex)
{
    static constexpr float kZeroOffset[3] = { 0.0f, 0.0f, 0.0f };
    if (cutIndex >= 0 && size_t(cutIndex) < eval.cutVisualOffsetLocal.size())
    {
        return eval.cutVisualOffsetLocal[size_t(cutIndex)].data();
    }
    return kZeroOffset;
}

void CrossVec3(const float a[3], const float b[3], float out[3])
{
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

void BuildPhysicsCutGizmo(const EditorCutPlaneDef &cut, const EditorPreviewModelFrame &activeFrame,
                          const float parentOffsetLocal[3], bool gizmoLocalSpace,
                          const float worldCenter[3], float scale, const float rotation[3][3],
                          EditorGizmoPose &outPose, EditorGizmoConfig &outConfig)
{
    const float shiftedLocalOrig[3] = {
        cut.pos[0] - activeFrame.center[0] + parentOffsetLocal[0],
        cut.pos[1] - activeFrame.center[1] + parentOffsetLocal[1],
        cut.pos[2] - activeFrame.center[2] + parentOffsetLocal[2],
    };
    CutLocalToWorldPoint(shiftedLocalOrig, worldCenter, scale, rotation, outPose.origin);

    float localAxes[3][3] = {
        { 1.0f, 0.0f, 0.0f },
        { 0.0f, 1.0f, 0.0f },
        { 0.0f, 0.0f, 1.0f },
    };
    if (gizmoLocalSpace)
    {
        ComputeCutPlaneBasis(cut, localAxes[0], localAxes[1], localAxes[2]);
    }
    for (int a = 0; a < 3; a++)
    {
        CutLocalVecToWorldDir(localAxes[a], rotation, outPose.axes[a]);
    }

    outConfig = EditorGizmoConfig{};
    outConfig.arrowLength = kPhysicsGizmoArrowLength;
    outConfig.strokeThickness = kPhysicsGizmoStrokeThickness;
    outConfig.centerGrabPixels = 0.0f;
    outConfig.snapTranslationToInt = false;
    outConfig.rotationArcMask = uint8_t((1u << 0) | (1u << 1) | (1u << 2));
}

} // namespace

const EditorDismemberPreset *EditorApp::FindActiveOrBaseDismemberPreset(
    const std::string &modelPath) const
{
    const std::string norm = NormalizeDismemberModelName(modelPath);
    const int32_t activeIdx = FindPresetIndex(m_physics.activePresets, norm);
    if (activeIdx >= 0)
    {
        return &m_physics.activePresets[size_t(activeIdx)];
    }
    const int32_t baseIdx = FindPresetIndex(m_physics.baseModPresets, norm);
    if (baseIdx >= 0)
    {
        return &m_physics.baseModPresets[size_t(baseIdx)];
    }
    return nullptr;
}

void EditorApp::ResetPhysicsRuntimeResources()
{
    FinishPhysicsGizmoDrag(false);
    m_physics.clickToCutMode = false;
    m_physics.gizmo.ClearHover();
    m_physics.orbitPressWasClick = false;
    m_physics.meatCapTextureIndex = -1;
    m_physics.greyClayTextureIndex = -1;
    m_physics.simActive = false;
    m_physics.simElapsed = 0.0f;
    m_physics.simPieces.clear();
    m_physics.previewModelColliderCache = {};
    m_physics.previewModelColliderKey.clear();
    m_physics.lastCollisionStats = {};
    m_physics.evalDirty = true;
}

void EditorApp::EnsurePhysicsJoltInitialized()
{
#ifdef QR_EDITOR_HAS_JOLT_PHYSICS
    if (!m_physics.joltInitialized)
    {
        qr_physics_config_t cfg{};
        cfg.meters_per_unit = 1.0f / kEditorUnitsPerMeter;
        QR_PhysicsCore_InitEx(&cfg);
        m_physics.joltInitialized = true;
    }
#endif
}

void EditorApp::LoadDismemberSession()
{
    std::string error;
    m_physics.baseModPresets.clear();
    m_physics.baseDoc = EditorDismemberDocument{};
    m_physics.basePath = ResolveBaseDismemberYamlPath(m_sessionPaths.dismember, m_gamePath,
                                                      m_initialGamePath);
    if (!m_physics.basePath.empty())
    {
        std::string baseErr;
        if (m_physics.baseDoc.Load(m_physics.basePath, baseErr))
        {
            m_physics.baseModPresets = m_physics.baseDoc.ReadAll();
        }
    }

    m_physics.activeDoc = EditorDismemberDocument{};
    if (!m_physics.activeDoc.Load(m_sessionPaths.dismember, error))
    {
        PrintMessage(("dismember session: " + error).c_str(), this);
        m_physics.activePresets.clear();
    }
    else
    {
        m_physics.activePresets = m_physics.activeDoc.ReadAll();
    }
    m_physics.baselinePresets = m_physics.activePresets;
    m_physics.simActive = false;
    m_physics.simPieces.clear();
    m_physics.evalDirty = true;
    SyncPhysicsPresetForCurrentModel();

    PrintMessage(("dismember: " + m_sessionPaths.dismember + " (" +
                  std::to_string(m_physics.activePresets.size()) + " preset(s))")
                     .c_str(),
                 this);
}

bool EditorApp::HasUnsavedDismemberChanges() const
{
    if (!m_sceneLoaded)
    {
        return false;
    }
    return EditorDismemberDocument::FormatPresetsYaml(m_physics.activePresets) !=
           EditorDismemberDocument::FormatPresetsYaml(m_physics.baselinePresets);
}

bool EditorApp::SaveDismemberSession()
{
    if (m_sessionPaths.dismember.empty())
    {
        return false;
    }
    std::string error;
    if (m_physics.activeDoc.Exists() &&
        !CopyEditorFile(m_sessionPaths.dismember, m_sessionPaths.dismemberBackup, error))
    {
        PrintMessage(("dismember: " + error).c_str(), this);
        Notify(error);
        return false;
    }
    const std::string text = EditorDismemberDocument::FormatPresetsYaml(m_physics.activePresets);
    if (!WriteEditorFile(m_sessionPaths.dismember, text, error))
    {
        PrintMessage(("dismember: " + error).c_str(), this);
        Notify(error);
        return false;
    }
    std::string reloadErr;
    m_physics.activeDoc.Load(m_sessionPaths.dismember, reloadErr);
    m_physics.baselinePresets = m_physics.activePresets;
    PrintMessage(("dismember: saved " + m_sessionPaths.dismember).c_str(), this);
    Notify("saved " + m_sessionPaths.dismember);
    return true;
}

void EditorApp::SyncPhysicsPresetForCurrentModel()
{
    m_physics.simActive = false;
    m_physics.simPieces.clear();
    m_physics.previewModelColliderCache = {};
    m_physics.previewModelColliderKey.clear();
    m_physics.evalDirty = true;

    const std::string norm = NormalizeDismemberModelName(m_previewModelPath);
    if (norm.empty())
    {
        m_physics.workingPreset = EditorDismemberPreset{};
        m_physics.selectedCut = -1;
        return;
    }

    if (const EditorDismemberPreset *existing = FindActiveOrBaseDismemberPreset(norm))
    {
        m_physics.workingPreset = *existing;
    }
    else
    {
        m_physics.workingPreset = EditorDismemberPreset{};
        m_physics.workingPreset.modelName = norm;
    }

    if (!m_previewModel.frames.empty())
    {
        m_physics.workingPreset.refFrame =
            std::clamp(m_physics.workingPreset.refFrame, 0,
                       int32_t(m_previewModel.frames.size()) - 1);
    }
    else
    {
        m_physics.workingPreset.refFrame = 0;
    }

    m_physics.selectedCut = m_physics.workingPreset.cuts.empty() ? -1 : 0;
    if (m_physicsCutOverride >= 0 &&
        size_t(m_physicsCutOverride) < m_physics.workingPreset.cuts.size())
    {
        m_physics.selectedCut = m_physicsCutOverride;
        m_physicsCutOverride = -1;
    }
}

void EditorApp::EnsurePhysicsEvalFresh()
{
    if (!m_physics.evalDirty || m_previewModel.frames.empty())
    {
        return;
    }
    EvaluateDismemberPreview(m_previewModel, m_physics.workingPreset, m_previewModelFrame,
                             m_physics.explodeAmount, m_physics.previewZone, m_physics.cachedEval);
    m_physics.evalDirty = false;
}

void EditorApp::MarkPhysicsPresetEdited()
{
    UpsertOrErasePreset(m_physics.activePresets, m_physics.workingPreset);
    m_physics.evalDirty = true;
    m_sessionDirty = true;
}

void EditorApp::CopyPhysicsPreset()
{
    if (!m_previewModelLoaded || m_previewModel.frames.empty())
    {
        return;
    }

    const std::string norm = NormalizeDismemberModelName(m_previewModelPath);
    m_physics.presetClipboard = m_physics.workingPreset;
    m_physics.presetClipboard.modelName = norm;
    m_physics.hasPresetClipboard = true;
    Notify("copied physics preset: " + norm + " (" +
           std::to_string(m_physics.presetClipboard.cuts.size()) +
           (m_physics.presetClipboard.cuts.size() == 1u ? " cut)" : " cuts)"));
}

void EditorApp::PastePhysicsPreset()
{
    if (!m_previewModelLoaded || m_previewModel.frames.empty() || !m_physics.hasPresetClipboard)
    {
        return;
    }

    FinishPhysicsGizmoDrag(false);
    m_physics.simActive = false;
    m_physics.simPieces.clear();

    const std::string norm = NormalizeDismemberModelName(m_previewModelPath);
    m_physics.workingPreset.modelName = norm;
    const int32_t maxFrame = int32_t(m_previewModel.frames.size()) - 1;
    ApplyCopiedDismemberPreset(m_physics.presetClipboard, maxFrame, m_physics.workingPreset);
    m_physics.selectedCut = m_physics.workingPreset.cuts.empty() ? -1 : 0;
    MarkPhysicsPresetEdited();
    Notify("pasted " + std::to_string(m_physics.workingPreset.cuts.size()) +
           (m_physics.workingPreset.cuts.size() == 1u ? " cut into " : " cuts into ") + norm);
}

void EditorApp::ResetCurrentPhysicsPresetToBaseline()
{
    if (!m_previewModelLoaded || m_previewModel.frames.empty())
    {
        return;
    }

    FinishPhysicsGizmoDrag(false);
    m_physics.simActive = false;
    m_physics.simPieces.clear();

    const std::string norm = NormalizeDismemberModelName(m_previewModelPath);
    const int32_t maxFrame = int32_t(m_previewModel.frames.size()) - 1;
    m_physics.workingPreset = ResolveBaselineDismemberPreset(
        norm, maxFrame, m_physics.baselinePresets, m_physics.baseModPresets);
    if (FindPresetIndex(m_physics.baselinePresets, norm) >= 0)
    {
        UpsertOrErasePreset(m_physics.activePresets, m_physics.workingPreset);
    }
    else if (const int32_t activeIdx = FindPresetIndex(m_physics.activePresets, norm);
             activeIdx >= 0)
    {
        m_physics.activePresets.erase(m_physics.activePresets.begin() + ptrdiff_t(activeIdx));
    }

    m_physics.selectedCut = m_physics.workingPreset.cuts.empty() ? -1 : 0;
    m_physics.evalDirty = true;
    Notify("reset physics preset: " + norm);
}

void EditorApp::EnsurePhysicsPreviewReady()
{
    if (!m_sceneLoaded || m_modelCatalog.empty())
    {
        return;
    }
    if (!m_physicsModelOverride.empty())
    {
        const std::string want = NormalizeDismemberModelName(m_physicsModelOverride);
        m_physicsModelOverride.clear();
        for (size_t i = 0; i < m_modelCatalog.size(); i++)
        {
            if (NormalizeDismemberModelName(m_modelCatalog[i].path) == want)
            {
                SelectPreviewModel(int32_t(i));
                return;
            }
        }
    }
    if (!m_previewModelLoaded)
    {
        const int32_t idx =
            (m_selectedModelCatalog >= 0 && size_t(m_selectedModelCatalog) < m_modelCatalog.size())
                ? m_selectedModelCatalog
                : PickDefaultPhysicsModelIndex(m_modelCatalog);
        if (idx >= 0)
        {
            SelectPreviewModel(idx);
        }
    }
    else if (NormalizeDismemberModelName(m_physics.workingPreset.modelName) !=
             NormalizeDismemberModelName(m_previewModelPath))
    {
        SyncPhysicsPresetForCurrentModel();
    }
}

float EditorApp::ComputeSimPieceMinRelZ(const EditorSlicedPiece &pc,
                                        const PhysicsSimPiece &sp) const
{
    float pieceMinRelZ = sp.localMinZOffset;
    bool hasVerts = false;
    for (const EditorSlicedSubMesh &sm : pc.subMeshes)
    {
        for (const QrVertex &v : sm.vertices)
        {
            const float rel[3] = {
                v.position[0] - pc.posedCentroidLocal[0],
                v.position[1] - pc.posedCentroidLocal[1],
                v.position[2] - pc.posedCentroidLocal[2],
            };
            float rot[3] = {};
            RotatePointEulerDeg(rel, sp.angles, rot);
            pieceMinRelZ = hasVerts ? std::min(pieceMinRelZ, rot[2]) : rot[2];
            hasVerts = true;
        }
    }
    return pieceMinRelZ;
}

void EditorApp::ResolveSimPieceFloorBounce(const EditorSlicedPiece &pc, float floorZ,
                                           PhysicsSimPiece &sp)
{
    const float pieceMinRelZ = ComputeSimPieceMinRelZ(pc, sp);
    const float minWorldZ = pc.posedCentroidLocal[2] + sp.offset[2] + pieceMinRelZ;
    if (minWorldZ >= floorZ)
    {
        return;
    }
    sp.offset[2] += floorZ - minWorldZ;
    if (sp.velocity[2] >= 0.0f)
    {
        return;
    }
    sp.velocity[2] = -sp.velocity[2] * 0.34f;
    sp.velocity[0] *= 0.65f;
    sp.velocity[1] *= 0.65f;
    for (int a = 0; a < 3; a++)
    {
        sp.angVel[a] *= 0.45f;
    }
    if (std::fabs(sp.velocity[2]) < 14.0f &&
        std::hypot(sp.velocity[0], sp.velocity[1]) < 12.0f)
    {
        sp.velocity[0] = sp.velocity[1] = sp.velocity[2] = 0.0f;
        sp.angVel[0] = sp.angVel[1] = sp.angVel[2] = 0.0f;
        sp.sleeping = true;
    }
}

void EditorApp::AdvancePhysicsSimPieces(float dt)
{
    m_physics.simElapsed += dt;
    const float floorZ = m_physics.simFloorZ;
    const size_t count = std::min(m_physics.simPieces.size(), m_physics.cachedEval.pieces.size());
    for (size_t i = 0; i < count; i++)
    {
        PhysicsSimPiece &sp = m_physics.simPieces[i];
        if (sp.sleeping)
        {
            continue;
        }
        const EditorSlicedPiece &pc = m_physics.cachedEval.pieces[i];
        sp.velocity[2] -= 380.0f * dt;
        for (int a = 0; a < 3; a++)
        {
            sp.offset[a] += sp.velocity[a] * dt;
            sp.angles[a] += sp.angVel[a] * dt;
        }
        ResolveSimPieceFloorBounce(pc, floorZ, sp);
    }
}

void EditorApp::AdvancePhysicsPreview(float deltaSeconds)
{
    if (!IsModelPreviewActive() || m_editorMode != EditorMode::Physics)
    {
        return;
    }

    if (m_physics.playAnim && m_previewModel.frames.size() > 1)
    {
        m_physics.animAccumulator += deltaSeconds;
        constexpr float kFrameInterval = 0.10f;
        while (m_physics.animAccumulator >= kFrameInterval)
        {
            m_physics.animAccumulator -= kFrameInterval;
            m_previewModelFrame = (m_previewModelFrame + 1) % int32_t(m_previewModel.frames.size());
            m_physics.evalDirty = true;
        }
    }

    if (m_physics.simActive && !m_physics.simPieces.empty())
    {
        AdvancePhysicsSimPieces(std::min(deltaSeconds, 0.05f));
    }
}

void EditorApp::EnsurePhysicsPreviewTextures()
{
    if (m_physics.meatCapTextureIndex < 0)
    {
        const EditorTexture capTex = BuildProceduralMeatCapTexture();
        m_physics.meatCapTextureIndex = RegisterOrUpdateGeneratedTexture(
            capTex.name, capTex.width, capTex.height, capTex.rgba);
    }
    if (m_physics.greyClayTextureIndex < 0)
    {
        const EditorTexture greyTex = BuildNeutralGreyClayTexture();
        m_physics.greyClayTextureIndex = RegisterOrUpdateGeneratedTexture(
            greyTex.name, greyTex.width, greyTex.height, greyTex.rgba);
    }
}

QrMaterial EditorApp::ResolvePhysicsClayMaterial(int32_t texIndex) const
{
    if (texIndex >= 0 && size_t(texIndex) < m_textureMaterials.size())
    {
        return m_textureMaterials[size_t(texIndex)];
    }
    return m_material;
}

void EditorApp::TransformPhysicsPieceVerts(const EditorSlicedPiece &pc, const PhysicsSimPiece *sp,
                                           uint32_t cluster, std::vector<QrVertex> &verts) const
{
    const float *offset = (sp != nullptr) ? sp->offset : pc.explodeOffsetLocal;
    for (QrVertex &v : verts)
    {
        if (sp != nullptr)
        {
            const float rel[3] = {
                v.position[0] - pc.posedCentroidLocal[0],
                v.position[1] - pc.posedCentroidLocal[1],
                v.position[2] - pc.posedCentroidLocal[2],
            };
            float rotPos[3] = {};
            RotatePointEulerDeg(rel, sp->angles, rotPos);
            v.position[0] = pc.posedCentroidLocal[0] + rotPos[0] + offset[0];
            v.position[1] = pc.posedCentroidLocal[1] + rotPos[1] + offset[1];
            v.position[2] = pc.posedCentroidLocal[2] + rotPos[2] + offset[2];
            float rotN[3] = {};
            RotatePointEulerDeg(v.normal, sp->angles, rotN);
            v.normal[0] = rotN[0];
            v.normal[1] = rotN[1];
            v.normal[2] = rotN[2];
        }
        else
        {
            v.position[0] += offset[0];
            v.position[1] += offset[1];
            v.position[2] += offset[2];
        }
        v.cluster = cluster;
    }
}

void ApplyPhysicsPieceUploadTransform(const float rotation[3][3], float scale, const float worldCenter[3],
                                      QrGeometryUploadInfo &upload)
{
    for (int r = 0; r < 3; r++)
    {
        for (int c = 0; c < 3; c++)
        {
            upload.transform.matrix[r][c] = rotation[r][c] * scale;
        }
        upload.transform.matrix[r][3] = worldCenter[r];
    }
}

void ApplyPhysicsPieceClayAppearance(bool isSelectedPiece, const QrMaterial &greyMat,
                                     QrGeometryUploadInfo &upload)
{
    upload.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    upload.defaultRoughness = 0.78f;
    upload.geomMaterial.layerMaterials[0] = greyMat;
    upload.layerColors[0] = isSelectedPiece ? QrFloat4D{ 1.0f, 0.85f, 0.65f, 1.0f }
                                            : QrFloat4D{ 1.0f, 1.0f, 1.0f, 1.0f };
}

void EditorApp::UploadPhysicsPieceSubMeshes(size_t pieceIdx, size_t skinIdx,
                                            const PhysicsPreviewPose &pose,
                                            std::vector<QrVertex> &meterVertices)
{
    (void)meterVertices;
    const EditorSlicedPiece &pc = m_physics.cachedEval.pieces[pieceIdx];
    const PhysicsSimPiece *sp = (m_physics.simActive && pieceIdx < m_physics.simPieces.size())
                                    ? &m_physics.simPieces[pieceIdx]
                                    : nullptr;
    const QrMaterial greyMat = ResolvePhysicsClayMaterial(m_physics.greyClayTextureIndex);
    const bool isSelectedPiece = m_physics.highlightSelected && m_physics.selectedCut >= 0 &&
                                 pc.cutIndex == m_physics.selectedCut;

    for (size_t si = 0; si < pc.subMeshes.size(); si++)
    {
        const EditorSlicedSubMesh &sm = pc.subMeshes[si];
        if (sm.vertices.empty() || sm.indices.empty())
        {
            continue;
        }
        std::vector<QrVertex> verts = sm.vertices;
        TransformPhysicsPieceVerts(pc, sp, pose.cluster, verts);

        std::string skinName = sm.materialName;
        if (!m_previewModel.hasMultiSections && skinIdx < m_previewModel.skins.size())
        {
            skinName = m_previewModel.skins[skinIdx].name;
        }
        EditorMaterialParams params;
        const int32_t matIdx = m_materials.IndexOf(skinName);
        if (matIdx >= 0 && size_t(matIdx) < m_materials.Count())
        {
            params = m_materials.At(size_t(matIdx));
        }

        QrGeometryUploadInfo upload = {};
        upload.uniqueID =
            kPhysicsPreviewBaseUniqueId + uint64_t(pieceIdx) * 32ULL + uint64_t(si) * 2ULL;
        upload.flags = QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT;
        upload.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
        upload.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON;
        upload.vertexCount = uint32_t(verts.size());
        upload.pVertices = verts.data();
        upload.indexCount = uint32_t(sm.indices.size());
        upload.pIndices = sm.indices.data();
        upload.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;

        if (m_physics.greyLighting)
        {
            ApplyPhysicsPieceClayAppearance(isSelectedPiece, greyMat, upload);
        }
        else
        {
            const QrGeometryPassThroughType pt = sm.alphaTested
                                                    ? QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED
                                                    : QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
            upload.geomMaterial.layerMaterials[0] = ResolvePreviewMaterial(skinName, params);
            ApplyEditorMaterial(params, pt, upload);
            if (isSelectedPiece)
            {
                upload.layerColors[0].data[0] *= 1.18f;
                upload.layerColors[0].data[1] *= 0.92f;
                upload.layerColors[0].data[2] *= 0.78f;
            }
        }

        ApplyPhysicsPieceUploadTransform(pose.rotation, pose.scale, pose.worldCenter, upload);
        EditorMetersGeometryTransformOnly(upload);
        qrUploadGeometry(m_instance, &upload);
    }
}

void EditorApp::UploadPhysicsPieceCap(size_t pieceIdx, const PhysicsPreviewPose &pose,
                                      std::vector<QrVertex> &meterVertices)
{
    (void)meterVertices;
    const EditorSlicedPiece &pc = m_physics.cachedEval.pieces[pieceIdx];
    if (pc.capVertices.empty() || pc.capIndices.empty())
    {
        return;
    }
    const PhysicsSimPiece *sp = (m_physics.simActive && pieceIdx < m_physics.simPieces.size())
                                    ? &m_physics.simPieces[pieceIdx]
                                    : nullptr;
    std::vector<QrVertex> verts = pc.capVertices;
    TransformPhysicsPieceVerts(pc, sp, pose.cluster, verts);

    const QrMaterial greyMat = ResolvePhysicsClayMaterial(m_physics.greyClayTextureIndex);
    const QrMaterial meatMat = ResolvePhysicsClayMaterial(m_physics.meatCapTextureIndex);
    QrGeometryUploadInfo capUpload = {};
    capUpload.uniqueID = kPhysicsPreviewBaseUniqueId + uint64_t(pieceIdx) * 32ULL + 30ULL;
    capUpload.flags = QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT;
    capUpload.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
    capUpload.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON;
    capUpload.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    capUpload.defaultRoughness = 0.65f;
    capUpload.vertexCount = uint32_t(verts.size());
    capUpload.pVertices = verts.data();
    capUpload.indexCount = uint32_t(pc.capIndices.size());
    capUpload.pIndices = pc.capIndices.data();
    capUpload.layerColors[0] = m_physics.greyLighting ? QrFloat4D{ 0.55f, 0.25f, 0.25f, 1.0f }
                                                      : QrFloat4D{ 1.0f, 1.0f, 1.0f, 1.0f };
    capUpload.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    capUpload.geomMaterial.layerMaterials[0] = m_physics.greyLighting ? greyMat : meatMat;
    for (int r = 0; r < 3; r++)
    {
        for (int c = 0; c < 3; c++)
        {
            capUpload.transform.matrix[r][c] = pose.rotation[r][c] * pose.scale;
        }
        capUpload.transform.matrix[r][3] = pose.worldCenter[r];
    }
    EditorMetersGeometryTransformOnly(capUpload);
    qrUploadGeometry(m_instance, &capUpload);
}

void EditorApp::UploadPhysicsPreviewModel(const float worldCenter[3], float scale,
                                            const float rotation[3][3], uint32_t cluster)
{
    if (m_instance == nullptr || m_previewModel.frames.empty())
    {
        return;
    }
    EnsurePhysicsPreviewTextures();
    EnsurePhysicsEvalFresh();

    const size_t skinIdx = m_previewModel.skins.empty()
                               ? 0u
                               : std::clamp<size_t>(size_t(std::max(0, m_previewModelSkin)), 0u,
                                                    m_previewModel.skins.size() - 1u);
    const PhysicsPreviewPose pose{ worldCenter, rotation, cluster, scale };
    std::vector<QrVertex> meterVertices;
    for (size_t pi = 0; pi < m_physics.cachedEval.pieces.size(); pi++)
    {
        UploadPhysicsPieceSubMeshes(pi, skinIdx, pose, meterVertices);
        UploadPhysicsPieceCap(pi, pose, meterVertices);
    }
}

void EditorApp::UpdatePhysicsGizmoHover(float cursorX, float cursorY, bool uiWantsMouse)
{
    if (m_choosingMode || HasModalOpen() || !m_showPanel || m_editorMode != EditorMode::Physics)
    {
        return;
    }
    EnsurePhysicsEvalFresh();
    if (m_physics.simActive || !m_previewModelLoaded || m_previewModel.frames.empty() ||
        m_physics.selectedCut < 0 || size_t(m_physics.selectedCut) >= m_physics.workingPreset.cuts.size())
    {
        if (!m_physics.gizmo.IsDragging())
        {
            m_physics.gizmo.ClearHover();
        }
        return;
    }

    float worldCenter[3] = {};
    float scale = 1.0f;
    float rotation[3][3] = {};
    ComputePreviewPose(worldCenter, scale, rotation);
    const size_t fIdx = std::clamp<size_t>(size_t(std::max(0, m_previewModelFrame)), 0,
                                           m_previewModel.frames.size() - 1);
    const float *parentOff =
        ResolveStaticCutParentOffset(m_physics.cachedEval, m_physics.selectedCut);
    EditorGizmoPose pose;
    EditorGizmoConfig config;
    BuildPhysicsCutGizmo(m_physics.workingPreset.cuts[size_t(m_physics.selectedCut)],
                         m_previewModel.frames[fIdx], parentOff, m_physics.gizmoLocalSpace,
                         worldCenter, scale, rotation, pose, config);
    m_physics.gizmo.UpdateHover(CameraBasis(), pose, config, cursorX, cursorY, uiWantsMouse);
}

bool EditorApp::TryBeginPhysicsGizmoDrag(const EditorEvent &event)
{
    if (m_physics.simActive || m_physics.selectedCut < 0 ||
        size_t(m_physics.selectedCut) >= m_physics.workingPreset.cuts.size() ||
        m_previewModel.frames.empty())
    {
        return false;
    }
    float worldCenter[3] = {};
    float scale = 1.0f;
    float rotation[3][3] = {};
    ComputePreviewPose(worldCenter, scale, rotation);
    const size_t fIdx = std::clamp<size_t>(size_t(std::max(0, m_previewModelFrame)), 0,
                                           m_previewModel.frames.size() - 1);
    const EditorCutPlaneDef &cut = m_physics.workingPreset.cuts[size_t(m_physics.selectedCut)];
    const float *parentOff =
        ResolveStaticCutParentOffset(m_physics.cachedEval, m_physics.selectedCut);
    EditorGizmoPose pose;
    EditorGizmoConfig config;
    BuildPhysicsCutGizmo(cut, m_previewModel.frames[fIdx], parentOff, m_physics.gizmoLocalSpace,
                         worldCenter, scale, rotation, pose, config);
    if (!m_physics.gizmo.BeginDrag(CameraBasis(), pose, config, event.x, event.y, pose.axes[2]))
    {
        return false;
    }
    m_physics.dragStartScale = std::max(scale, 1e-4f);
    for (int r = 0; r < 3; r++)
    {
        std::copy_n(rotation[r], 3, m_physics.dragStartRotation[r]);
    }
    std::copy_n(cut.pos, 3, m_physics.dragStartPos);
    std::copy_n(cut.normal, 3, m_physics.dragStartNormal);
    std::copy_n(cut.rotDeg, 3, m_physics.dragStartRotDeg);
    std::copy_n(cut.rotDeg, 3, m_physics.dragPrevRotDeg);
    m_physics.dragStartHasRot = cut.hasRot;
    ComputeCutPlaneBasis(cut, m_physics.dragStartBasisLocal[0], m_physics.dragStartBasisLocal[1],
                         m_physics.dragStartBasisLocal[2]);
    m_physics.orbitPressWasClick = false;
    return true;
}

bool EditorApp::TryPlaceClickCutAtCursor(const EditorEvent &event)
{
    (void)event;
    if (!m_previewModelLoaded || m_previewModel.frames.empty())
    {
        return false;
    }
    float rayDir[3] = {};
    if (!CursorDirection(rayDir))
    {
        return false;
    }
    float worldCenter[3] = {};
    float scale = 1.0f;
    float rotation[3][3] = {};
    ComputePreviewPose(worldCenter, scale, rotation);
    const EditorModelRayHit hit = RaycastDismemberPieces(
        m_physics.cachedEval.pieces, worldCenter, scale, rotation, m_cameraPosition, rayDir);
    if (!hit.hit)
    {
        if (m_physics.clickToCutMode)
        {
            Notify("click directly on the 3D model surface to place a cut");
            return true;
        }
        return false;
    }
    if (m_physics.workingPreset.cuts.size() >= kEditorMaxCutPlanes)
    {
        Notify("maximum 16 cut planes per model reached");
        return true;
    }
    EditorCutPlaneDef newCut;
    if (!EstimateBoundedCutAtHit(m_previewModel, m_physics.workingPreset.refFrame, hit,
                                 m_physics.workingPreset.cuts.size(), newCut))
    {
        return false;
    }
    newCut.name = MakeUniqueCutName(m_physics.workingPreset.cuts, newCut.name);
    m_physics.workingPreset.cuts.push_back(std::move(newCut));
    m_physics.selectedCut = int32_t(m_physics.workingPreset.cuts.size()) - 1;
    m_physics.clickToCutMode = false;
    m_physics.simActive = false;
    MarkPhysicsPresetEdited();
    PrintMessage(("physics: placed cut '" + m_physics.workingPreset.cuts.back().name + "'").c_str(),
                 this);
    return true;
}

bool EditorApp::TrySelectPhysicsCutAtCursor(const EditorEvent &event)
{
    m_physics.orbitPressWasClick = false;
    const float moved = std::hypot(event.x - m_physics.orbitPressCursor[0],
                                   event.y - m_physics.orbitPressCursor[1]);
    if (moved >= 3.0f || !m_previewModelLoaded || m_ui.WantsMouse())
    {
        return false;
    }
    float rayDir[3] = {};
    if (!CursorDirection(rayDir))
    {
        return false;
    }
    float worldCenter[3] = {};
    float scale = 1.0f;
    float rotation[3][3] = {};
    ComputePreviewPose(worldCenter, scale, rotation);
    const EditorModelRayHit hit = RaycastDismemberPieces(
        m_physics.cachedEval.pieces, worldCenter, scale, rotation, m_cameraPosition, rayDir);
    if (hit.hit && hit.pieceIndex > 0)
    {
        m_physics.selectedCut = hit.pieceIndex - 1;
    }
    return false;
}

bool EditorApp::HandlePhysicsViewportMouseButton(const EditorEvent &event)
{
    if (event.button != 0)
    {
        return false;
    }
    EnsurePhysicsEvalFresh();
    if (event.down && !m_ui.WantsMouse())
    {
        const bool shiftHeld = event.modifiers.shift || m_keys[size_t(EditorKey::Shift)];
        if (!shiftHeld && TryBeginPhysicsGizmoDrag(event))
        {
            return true;
        }
        if ((shiftHeld || m_physics.clickToCutMode) && TryPlaceClickCutAtCursor(event))
        {
            return true;
        }
        m_physics.orbitPressWasClick = true;
        m_physics.orbitPressCursor[0] = event.x;
        m_physics.orbitPressCursor[1] = event.y;
        return false;
    }
    if (!event.down)
    {
        if (m_physics.gizmo.IsDragging())
        {
            FinishPhysicsGizmoDrag(true);
            return true;
        }
        if (m_physics.orbitPressWasClick)
        {
            return TrySelectPhysicsCutAtCursor(event);
        }
    }
    return false;
}

bool EditorApp::UpdatePhysicsGizmoDrag(float cursorX, float cursorY)
{
    if (!m_physics.gizmo.IsDragging() || m_physics.selectedCut < 0 ||
        size_t(m_physics.selectedCut) >= m_physics.workingPreset.cuts.size())
    {
        return false;
    }

    EditorCutPlaneDef &cut = m_physics.workingPreset.cuts[size_t(m_physics.selectedCut)];
    if (m_physics.gizmo.IsDraggingRotation())
    {
        float deltaDeg = 0.0f;
        if (!m_physics.gizmo.ComputeDragRotationDegrees(cursorX, cursorY, deltaDeg))
        {
            return false;
        }
        float axisLocal[3] = {};
        WorldDirToCutLocalVec(m_physics.gizmo.DragAxisWorld(), m_physics.dragStartRotation,
                              axisLocal);
        NormalizeCutNormal(axisLocal);
        float rotAxes[3][3] = {};
        for (int a = 0; a < 3; a++)
        {
            EditorTransformGizmo::RotateVectorAroundAxis(axisLocal, m_physics.dragStartBasisLocal[a],
                                                         deltaDeg, rotAxes[a]);
        }
        float u[3] = { rotAxes[0][0], rotAxes[0][1], rotAxes[0][2] };
        NormalizeCutNormal(u);
        float n[3] = {};
        CrossVec3(u, rotAxes[1], n);
        NormalizeCutNormal(n);
        float v[3] = {};
        CrossVec3(n, u, v);
        NormalizeCutNormal(v);

        BasisToEulerXYZDeg(u, v, n, cut.rotDeg, m_physics.dragPrevRotDeg);
        std::copy_n(cut.rotDeg, 3, m_physics.dragPrevRotDeg);
        std::copy_n(n, 3, cut.normal);
        cut.hasRot = true;
    }
    else
    {
        float worldDelta[3] = {};
        if (!m_physics.gizmo.ComputeDragTranslationWorld(cursorX, cursorY, worldDelta))
        {
            return false;
        }
        float localDelta[3] = {};
        WorldDirToCutLocalVec(worldDelta, m_physics.dragStartRotation, localDelta);
        const float invScale = 1.0f / std::max(m_physics.dragStartScale, 1e-4f);
        for (int a = 0; a < 3; a++)
        {
            cut.pos[a] = m_physics.dragStartPos[a] + localDelta[a] * invScale;
        }
    }

    MarkPhysicsPresetEdited();
    return true;
}

void EditorApp::FinishPhysicsGizmoDrag(bool kept)
{
    if (!m_physics.gizmo.IsDragging())
    {
        return;
    }
    if (!kept && m_physics.selectedCut >= 0 &&
        size_t(m_physics.selectedCut) < m_physics.workingPreset.cuts.size())
    {
        EditorCutPlaneDef &cut = m_physics.workingPreset.cuts[size_t(m_physics.selectedCut)];
        std::copy_n(m_physics.dragStartPos, 3, cut.pos);
        std::copy_n(m_physics.dragStartNormal, 3, cut.normal);
        std::copy_n(m_physics.dragStartRotDeg, 3, cut.rotDeg);
        cut.hasRot = m_physics.dragStartHasRot;
        MarkPhysicsPresetEdited();
    }
    m_physics.gizmo.EndDrag();
}

EditorApp::PhysicsCutParentTransform EditorApp::ResolvePhysicsCutParentTransform(
    size_t cutIdx) const
{
    PhysicsCutParentTransform parentXf;
    if (cutIdx < m_physics.cachedEval.cutVisualOffsetLocal.size())
    {
        std::copy_n(m_physics.cachedEval.cutVisualOffsetLocal[cutIdx].data(), 3, parentXf.offset);
    }
    if (!m_physics.simActive)
    {
        return parentXf;
    }
    const int32_t effPar = (cutIdx < m_physics.cachedEval.cutEffectiveParentPiece.size())
                               ? m_physics.cachedEval.cutEffectiveParentPiece[cutIdx]
                               : 0;
    const size_t simCount = std::min(m_physics.simPieces.size(), m_physics.cachedEval.pieces.size());
    for (size_t pi = 0; pi < simCount; pi++)
    {
        if (m_physics.cachedEval.pieces[pi].pieceIndex == effPar)
        {
            const EditorSlicedPiece &pc = m_physics.cachedEval.pieces[pi];
            const PhysicsSimPiece &sp = m_physics.simPieces[pi];
            parentXf.hasSim = true;
            std::copy_n(pc.posedCentroidLocal, 3, parentXf.pivot);
            std::copy_n(sp.angles, 3, parentXf.angles);
            std::copy_n(sp.offset, 3, parentXf.offset);
            break;
        }
    }
    return parentXf;
}

void EditorApp::DrawPhysicsSelectedCutQuad(ImDrawList *drawList, const EditorCameraBasis &cam,
                                           const PhysicsCutParentTransform &parentXf,
                                           const PhysicsPreviewPose &pose) const
{
    const size_t cutIdx = size_t(m_physics.selectedCut);
    const size_t fIdx = std::clamp<size_t>(size_t(std::max(0, m_previewModelFrame)), 0,
                                           m_previewModel.frames.size() - 1);
    const EditorPreviewModelFrame &activeFrame = m_previewModel.frames[fIdx];
    const EditorCutPlaneDef &cut = m_physics.workingPreset.cuts[cutIdx];

    float uLocal[3] = {}, vLocal[3] = {}, nLocal[3] = {};
    ComputeCutPlaneBasis(cut, uLocal, vLocal, nLocal);
    const float localOrig[3] = {
        cut.pos[0] - activeFrame.center[0],
        cut.pos[1] - activeFrame.center[1],
        cut.pos[2] - activeFrame.center[2],
    };
    const float hw = std::max(2.0f, cut.halfSize[0]);
    const float hh = std::max(2.0f, cut.halfSize[1]);
    const float signs[4][2] = { { -1.0f, -1.0f }, { 1.0f, -1.0f }, { 1.0f, 1.0f }, { -1.0f, 1.0f } };
    ImVec2 quadPx[4] = {};
    bool quadVisible = true;
    for (int i = 0; i < 4; i++)
    {
        float cornerLocal[3] = {};
        for (int a = 0; a < 3; a++)
        {
            cornerLocal[a] =
                localOrig[a] + uLocal[a] * (signs[i][0] * hw) + vLocal[a] * (signs[i][1] * hh);
        }
        float shiftedLocal[3] = {}, cornerWorld[3] = {};
        ApplyCutParentPoint(parentXf, cornerLocal, shiftedLocal);
        CutLocalToWorldPoint(shiftedLocal, pose.worldCenter, pose.scale, pose.rotation, cornerWorld);
        quadVisible &=
            EditorTransformGizmo::ProjectWorldPoint(cam, cornerWorld, quadPx[i].x, quadPx[i].y);
    }
    if (quadVisible)
    {
        drawList->AddQuadFilled(quadPx[0], quadPx[1], quadPx[2], quadPx[3],
                                IM_COL32(60, 195, 255, 58));
        drawList->AddQuad(quadPx[0], quadPx[1], quadPx[2], quadPx[3], IM_COL32(90, 225, 255, 235),
                          1.8f);
    }
}

void EditorApp::DrawPhysicsSelectedCutSeams(ImDrawList *drawList, const EditorCameraBasis &cam,
                                            const PhysicsCutParentTransform &parentXf,
                                            const PhysicsPreviewPose &pose) const
{
    const size_t cutIdx = size_t(m_physics.selectedCut);
    if (cutIdx >= m_physics.cachedEval.cutSeamSegmentsLocal.size())
    {
        return;
    }
    for (const std::array<float, 6> &seg : m_physics.cachedEval.cutSeamSegmentsLocal[cutIdx])
    {
        float s0[3] = {}, s1[3] = {}, w0[3] = {}, w1[3] = {};
        ApplyCutParentPoint(parentXf, &seg[0], s0);
        ApplyCutParentPoint(parentXf, &seg[3], s1);
        CutLocalToWorldPoint(s0, pose.worldCenter, pose.scale, pose.rotation, w0);
        CutLocalToWorldPoint(s1, pose.worldCenter, pose.scale, pose.rotation, w1);
        float sx0 = 0.0f, sy0 = 0.0f, sx1 = 0.0f, sy1 = 0.0f;
        if (EditorTransformGizmo::ProjectWorldPoint(cam, w0, sx0, sy0) &&
            EditorTransformGizmo::ProjectWorldPoint(cam, w1, sx1, sy1))
        {
            drawList->AddLine(ImVec2(sx0, sy0), ImVec2(sx1, sy1), IM_COL32(255, 110, 48, 240), 2.4f);
        }
    }
}

void EditorApp::DrawMaterialPreviewCollisionBoxes(ImDrawList *drawList,
                                                  const EditorCameraBasis &cam)
{
    if (m_previewModel.frames.empty())
    {
        return;
    }
    const std::string key = m_previewModelPath + ":" + std::to_string(m_previewModelFrame);
    if (m_physics.previewModelColliderKey != key)
    {
        m_physics.previewModelColliderKey = key;
        BuildPreviewModelFrameCollider(m_previewModel, m_previewModelFrame,
                                       m_physics.previewModelColliderCache);
    }
    if (!m_physics.previewModelColliderCache.valid)
    {
        return;
    }

    float worldCenter[3] = {};
    float scale = 1.0f;
    float rotation[3][3] = {};
    ComputePreviewPose(worldCenter, scale, rotation);
    const EditorPreviewColliderPose pose{ worldCenter, rotation, scale };
    DrawEditorPreviewModelCollider(drawList, cam, m_physics.previewModelColliderCache, pose);
    m_physics.lastCollisionStats.previewPieceCount = 1u;
}

void EditorApp::DrawGlobalPhysicsCollisionOverlay(ImDrawList *drawList,
                                                  const EditorCameraBasis &cam)
{
    if (!m_physics.showCollisionBoxes || m_choosingMode || drawList == nullptr || !m_sceneLoaded)
    {
        return;
    }
    EnsurePhysicsJoltInitialized();
    m_physics.lastCollisionStats = {};
    const float lineScale = EditorGuiScale();

    std::vector<EditorCollisionCollider> joltColliders;
    CollectLiveJoltSceneColliders(joltColliders);
    for (const EditorCollisionCollider &col : joltColliders)
    {
        DrawEditorCollisionCollider(drawList, cam, col, lineScale);
    }
    m_physics.lastCollisionStats.joltCount = uint32_t(joltColliders.size());

    for (EditorCollisionCollider &hostCol : m_scene.collisionColliders)
    {
        EnsureColliderHullEdges(hostCol);
        DrawEditorCollisionCollider(drawList, cam, hostCol, lineScale);
    }
    m_physics.lastCollisionStats.hostPropCount = uint32_t(m_scene.collisionColliders.size());

    const uint8_t *pal = m_palette.size() >= 768 ? m_palette.data() : nullptr;
    const auto resolveDecorModel = [this, pal](const std::string &path) -> const EditorPreviewModel * {
        return m_runtime.GetOrLoadDecorationModel(path, m_assets, pal, nullptr);
    };
    std::vector<EditorCollisionCollider> fallbackProps;
    CollectScenePropFallbackColliders(m_scene, m_runtime.decorations, resolveDecorModel,
                                      fallbackProps);
    for (const EditorCollisionCollider &propCol : fallbackProps)
    {
        DrawEditorCollisionCollider(drawList, cam, propCol, lineScale);
    }
    m_physics.lastCollisionStats.scenePropCount = uint32_t(fallbackProps.size());

    if (!IsModelPreviewActive() || m_previewModel.frames.empty())
    {
        return;
    }

    if (m_editorMode == EditorMode::Physics)
    {
        EnsurePhysicsEvalFresh();
        float worldCenter[3] = {};
        float scale = 1.0f;
        float rotation[3][3] = {};
        ComputePreviewPose(worldCenter, scale, rotation);
        std::vector<EditorPhysicsSimPoseRef> simRefs;
        if (m_physics.simActive)
        {
            simRefs.reserve(m_physics.simPieces.size());
            for (const PhysicsSimPiece &sp : m_physics.simPieces)
            {
                EditorPhysicsSimPoseRef ref;
                std::copy_n(sp.offset, 3, ref.offset);
                std::copy_n(sp.angles, 3, ref.angles);
                simRefs.push_back(ref);
            }
        }
        for (EditorSlicedPiece &pc : m_physics.cachedEval.pieces)
        {
            EnsureSlicedPieceColliderWireframe(pc);
        }
        const EditorSlicedPieceOverlayPose pose{
            worldCenter,
            rotation,
            scale,
            m_physics.simActive,
            m_physics.simFloorZ,
            m_physics.selectedCut,
            m_physics.highlightSelected,
        };
        DrawEditorSlicedPieceColliders(drawList, cam, m_physics.cachedEval.pieces, simRefs,
                                       m_physics.workingPreset.cuts, pose);
        m_physics.lastCollisionStats.previewPieceCount =
            uint32_t(m_physics.cachedEval.pieces.size());
    }
    else
    {
        DrawMaterialPreviewCollisionBoxes(drawList, cam);
    }
}

void EditorApp::DrawPhysicsEditorViewportExtras(ImDrawList *drawList, const EditorCameraBasis &cam)
{
    if (m_choosingMode || m_editorMode != EditorMode::Physics || drawList == nullptr || !m_showPanel)
    {
        return;
    }
    EnsurePhysicsEvalFresh();
    if (!IsModelPreviewActive() || m_previewModel.frames.empty() || m_physics.selectedCut < 0 ||
        size_t(m_physics.selectedCut) >= m_physics.workingPreset.cuts.size())
    {
        return;
    }

    const size_t cutIdx = size_t(m_physics.selectedCut);
    const PhysicsCutParentTransform parentXf = ResolvePhysicsCutParentTransform(cutIdx);
    float worldCenter[3] = {};
    float scale = 1.0f;
    float rotation[3][3] = {};
    ComputePreviewPose(worldCenter, scale, rotation);
    const PhysicsPreviewPose pose{ worldCenter, rotation, 0u, scale };

    DrawPhysicsSelectedCutQuad(drawList, cam, parentXf, pose);
    DrawPhysicsSelectedCutSeams(drawList, cam, parentXf, pose);

    if (!m_physics.simActive)
    {
        const size_t fIdx = std::clamp<size_t>(size_t(std::max(0, m_previewModelFrame)), 0,
                                               m_previewModel.frames.size() - 1);
        EditorGizmoPose gizmoPose;
        EditorGizmoConfig gizmoCfg;
        BuildPhysicsCutGizmo(m_physics.workingPreset.cuts[cutIdx], m_previewModel.frames[fIdx],
                             parentXf.offset, m_physics.gizmoLocalSpace, worldCenter, scale,
                             rotation, gizmoPose, gizmoCfg);
        m_physics.gizmo.Draw(drawList, cam, gizmoPose, gizmoCfg);
    }
}

void EditorApp::TriggerPhysicsDropSimulation()
{
    EnsurePhysicsEvalFresh();
    FinishPhysicsGizmoDrag(false);
    m_physics.gizmo.ClearHover();
    m_physics.simPieces.assign(m_physics.cachedEval.pieces.size(), PhysicsSimPiece{});
    float bodyC[3] = {};
    if (!m_physics.cachedEval.pieces.empty())
    {
        std::copy_n(m_physics.cachedEval.pieces[0].posedCentroidLocal, 3, bodyC);
    }

    float modelMinZ = 1e30f;
    bool hasAnyVert = false;
    for (size_t i = 0; i < m_physics.cachedEval.pieces.size(); i++)
    {
        const EditorSlicedPiece &pc = m_physics.cachedEval.pieces[i];
        PhysicsSimPiece &sp = m_physics.simPieces[i];
        float pieceMinZ = 1e30f;
        bool hasPieceVert = false;
        for (const EditorSlicedSubMesh &sm : pc.subMeshes)
        {
            for (const QrVertex &v : sm.vertices)
            {
                modelMinZ = hasAnyVert ? std::min(modelMinZ, v.position[2]) : v.position[2];
                pieceMinZ = hasPieceVert ? std::min(pieceMinZ, v.position[2]) : v.position[2];
                hasAnyVert = true;
                hasPieceVert = true;
            }
        }
        sp.localMinZOffset = hasPieceVert ? (pieceMinZ - pc.posedCentroidLocal[2]) : -4.0f;

        if (i == 0)
        {
            sp.velocity[0] = -18.0f;
            sp.velocity[1] = 4.0f;
            sp.velocity[2] = 32.0f;
            sp.angVel[0] = 0.6f;
            sp.angVel[1] = 1.9f;
            sp.angVel[2] = 0.5f;
            continue;
        }
        float dx = pc.posedCentroidLocal[0] - bodyC[0];
        float dy = pc.posedCentroidLocal[1] - bodyC[1];
        float dz = pc.posedCentroidLocal[2] - bodyC[2];
        const float len = std::max(1e-3f, std::sqrt(dx * dx + dy * dy + dz * dz));
        dx /= len;
        dy /= len;
        dz /= len;
        const float signSpin = (i & 1u) ? 1.0f : -1.0f;
        sp.velocity[0] = dx * 72.0f + float((int(i * 37) % 19) - 9) * 1.4f;
        sp.velocity[1] = dy * 72.0f + float((int(i * 53) % 19) - 9) * 1.4f;
        sp.velocity[2] = dz * 48.0f + 68.0f;
        sp.angVel[0] = signSpin * (4.8f + float(i % 4) * 1.1f);
        sp.angVel[1] = -signSpin * (5.2f + float(i % 3) * 1.3f);
        sp.angVel[2] = signSpin * (3.6f + float((i + 1) % 3) * 1.4f);
    }
    m_physics.simFloorZ = hasAnyVert ? (modelMinZ - 2.0f) : -24.0f;
    m_physics.simActive = true;
    m_physics.simElapsed = 0.0f;
}

void EditorApp::DrawPhysicsModelBrowserSection()
{
    EditorGuiSectionHeader("Model Browser",
                           "Select a model to author manual dismemberment cut planes.");
    ImGui::InputTextWithHint("##phys_search", "Filter models...", m_physics.modelSearch,
                             sizeof(m_physics.modelSearch));
    ImGui::Checkbox("Monsters / Characters only", &m_physics.filterCharactersOnly);
    ImGui::SameLine();
    ImGui::Checkbox("Unconfigured only", &m_physics.filterUnconfiguredOnly);

    std::vector<int32_t> visibleModels;
    visibleModels.reserve(m_modelCatalog.size());
    for (size_t i = 0; i < m_modelCatalog.size(); i++)
    {
        const std::string &path = m_modelCatalog[i].path;
        if (m_physics.filterCharactersOnly && !IsLikelyCharacterCatalogModel(path))
        {
            continue;
        }
        if (m_physics.filterUnconfiguredOnly)
        {
            const EditorDismemberPreset *found = FindActiveOrBaseDismemberPreset(path);
            if (found != nullptr && !found->cuts.empty())
            {
                continue;
            }
        }
        if (!ContainsAsciiCI(path, m_physics.modelSearch))
        {
            continue;
        }
        visibleModels.push_back(int32_t(i));
    }

    ImGui::BeginChild("##phys_models", ImVec2(-1.0f, 138.0f * EditorGuiScale()), true);
    if (visibleModels.empty())
    {
        ImGui::TextDisabled("No matching models found.");
    }
    else
    {
        ImGuiListClipper clipper;
        clipper.Begin(int(visibleModels.size()));
        while (clipper.Step())
        {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; row++)
            {
                const int32_t idx = visibleModels[size_t(row)];
                const std::string &path = m_modelCatalog[size_t(idx)].path;
                const EditorDismemberPreset *found = FindActiveOrBaseDismemberPreset(path);
                std::string label = path;
                if (found != nullptr)
                {
                    label += "  [" + std::to_string(found->cuts.size()) + " cuts]";
                }
                const bool selected = idx == m_selectedModelCatalog;
                if (ImGui::Selectable((label + "##pm" + std::to_string(idx)).c_str(), selected))
                {
                    SelectPreviewModel(idx);
                }
            }
        }
    }
    ImGui::EndChild();
}

void EditorApp::DrawPhysicsPresetPreviewSection()
{
    EditorGuiSectionHeader("Preset & Preview",
                           "Inspect cuts across animation frames, lighting, and explosion separation.");
    const int32_t maxFrame = int32_t(m_previewModel.frames.size()) - 1;
    const std::string normModel = NormalizeDismemberModelName(m_previewModelPath);
    const EditorDismemberPreset basePreset = ResolveBaselineDismemberPreset(
        normModel, maxFrame, m_physics.baselinePresets, m_physics.baseModPresets);
    const bool canResetPreset = (m_physics.workingPreset != basePreset);
    const uint32_t presetActions = DrawPhysicsClipboardRow(
        "##physcp", "Model: " + normModel, m_physics.hasPresetClipboard, canResetPreset);
    if ((presetActions & kEditorGuiActionCopy) != 0)
    {
        CopyPhysicsPreset();
    }
    if ((presetActions & kEditorGuiActionPaste) != 0 && m_physics.hasPresetClipboard)
    {
        PastePhysicsPreset();
    }
    if ((presetActions & kEditorGuiActionRemove) != 0 && canResetPreset)
    {
        ResetCurrentPhysicsPresetToBaseline();
    }

    static constexpr const char *kTierNames[] = { "Auto", "Normal", "Large (1 limb)", "No Gib" };
    int32_t tierIdx = int32_t(m_physics.workingPreset.tier);
    if (EditorGuiCombo("physics.gib_tier", &tierIdx, kTierNames, 4))
    {
        m_physics.workingPreset.tier = static_cast<EditorDismemberTier>(tierIdx);
        MarkPhysicsPresetEdited();
    }

    if (maxFrame > 0)
    {
        if (EditorGuiSliderInt("physics.ref_frame", &m_physics.workingPreset.refFrame, 0, maxFrame))
        {
            MarkPhysicsPresetEdited();
        }
        if (EditorGuiSliderInt("physics.anim_frame", &m_previewModelFrame, 0, maxFrame))
        {
            m_physics.evalDirty = true;
        }
        ImGui::Checkbox("Play Anim", &m_physics.playAnim);
        ImGui::SameLine();
        if (ImGui::Button("Use Current as Ref"))
        {
            m_physics.workingPreset.refFrame = m_previewModelFrame;
            MarkPhysicsPresetEdited();
        }
    }

    static constexpr const char *kPreviewZones[] = { "All Cuts", "Upper Hit", "Lower Hit", "Full Gib" };
    int32_t pz = int32_t(m_physics.previewZone);
    if (EditorGuiCombo("physics.preview_zone", &pz, kPreviewZones, 4))
    {
        m_physics.previewZone = static_cast<EditorDismemberPreviewZone>(pz);
        m_physics.evalDirty = true;
    }
    if (EditorGuiSliderFloat("physics.explode_amount", &m_physics.explodeAmount, 0.0f, 48.0f,
                             { false, true, nullptr, "%.1f QU" }))
    {
        m_physics.evalDirty = true;
        m_physics.simActive = false;
    }
    EditorGuiCheckbox("physics.grey_lighting", &m_physics.greyLighting);
    EditorGuiCheckbox("physics.highlight_selected", &m_physics.highlightSelected);

    const float halfW = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
    if (ImGui::Button("Test Drop / Burst", ImVec2(halfW, 0.0f)))
    {
        TriggerPhysicsDropSimulation();
    }
    ImGui::SameLine();
    if (ImGui::Button("Reset Pose", ImVec2(halfW, 0.0f)))
    {
        m_physics.simActive = false;
        ResetPreviewView();
    }
}

void EditorApp::DrawPhysicsCutListSection()
{
    EditorGuiSectionHeader("Cut Planes (Shift+LMB on Model)",
                           "Bounded rectangular planes cut only the targeted limb island.");
    const float halfW = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
    if (ImGui::Button(m_physics.clickToCutMode ? "Click on Model: ARMED" : "Click on Model",
                      ImVec2(halfW, 0.0f)))
    {
        m_physics.clickToCutMode = !m_physics.clickToCutMode;
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(m_physics.workingPreset.cuts.size() >= kEditorMaxCutPlanes);
    if (ImGui::Button("+ Add Cut Plane", ImVec2(halfW, 0.0f)))
    {
        const size_t safeRef = std::clamp<size_t>(
            size_t(std::max(0, m_physics.workingPreset.refFrame)), 0u,
            m_previewModel.frames.size() - 1u);
        EditorCutPlaneDef nc = MakeDefaultCutPlane(m_physics.workingPreset.cuts.size(),
                                                   &m_previewModel.frames[safeRef]);
        nc.name = MakeUniqueCutName(m_physics.workingPreset.cuts, nc.name);
        m_physics.workingPreset.cuts.push_back(nc);
        m_physics.selectedCut = int32_t(m_physics.workingPreset.cuts.size()) - 1;
        MarkPhysicsPresetEdited();
    }
    ImGui::EndDisabled();

    const bool hasCut = m_physics.selectedCut >= 0 &&
                        size_t(m_physics.selectedCut) < m_physics.workingPreset.cuts.size();
    const float btn3W =
        (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * 2.0f) / 3.0f;
    ImGui::BeginDisabled(!hasCut || m_physics.workingPreset.cuts.size() >= kEditorMaxCutPlanes);
    if (ImGui::Button("Copy Opposite L/R", ImVec2(btn3W, 0.0f)))
    {
        EditorCutPlaneDef mirrored = m_physics.workingPreset.cuts[size_t(m_physics.selectedCut)];
        MirrorCutPlaneLeftRight(mirrored);
        mirrored.name = MakeUniqueCutName(m_physics.workingPreset.cuts, mirrored.name);
        m_physics.workingPreset.cuts.push_back(std::move(mirrored));
        m_physics.selectedCut = int32_t(m_physics.workingPreset.cuts.size()) - 1;
        MarkPhysicsPresetEdited();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!hasCut);
    if (ImGui::Button("Delete Cut", ImVec2(btn3W, 0.0f)))
    {
        const int32_t rem = m_physics.selectedCut;
        m_physics.workingPreset.cuts.erase(m_physics.workingPreset.cuts.begin() + ptrdiff_t(rem));
        RemapCutParentsAfterErase(m_physics.workingPreset.cuts, rem);
        m_physics.selectedCut = std::min(rem, int32_t(m_physics.workingPreset.cuts.size()) - 1);
        MarkPhysicsPresetEdited();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(m_physics.workingPreset.cuts.empty());
    if (ImGui::Button("Clear All", ImVec2(btn3W, 0.0f)))
    {
        m_physics.workingPreset.cuts.clear();
        m_physics.selectedCut = -1;
        MarkPhysicsPresetEdited();
    }
    ImGui::EndDisabled();

    for (size_t i = 0; i < m_physics.workingPreset.cuts.size(); i++)
    {
        const EditorCutPlaneDef &c = m_physics.workingPreset.cuts[i];
        const uint32_t tris =
            i < m_physics.cachedEval.cutDetachedTris.size() ? m_physics.cachedEval.cutDetachedTris[i] : 0;
        const std::string line = std::to_string(i + 1) + ": " + c.name + " [" +
                                 std::to_string(tris) + " tris]##cut" + std::to_string(i);
        if (tris == 0)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 190, 90, 255));
        }
        if (ImGui::Selectable(line.c_str(), int32_t(i) == m_physics.selectedCut))
        {
            m_physics.selectedCut = int32_t(i);
        }
        if (tris == 0)
        {
            ImGui::PopStyleColor();
        }
    }
}

bool EditorApp::DrawSelectedCutClipboardActions(EditorCutPlaneDef &cut)
{
    bool edited = false;
    const uint32_t cutActions = DrawPhysicsClipboardRow("##cutcp", "Cut: " + cut.name,
                                                        m_physics.hasCutClipboard, false);
    if ((cutActions & kEditorGuiActionCopy) != 0)
    {
        m_physics.cutClipboard = cut;
        m_physics.hasCutClipboard = true;
        Notify("copied cut: " + cut.name);
    }
    if ((cutActions & kEditorGuiActionPaste) != 0 && m_physics.hasCutClipboard)
    {
        FinishPhysicsGizmoDrag(false);
        m_physics.simActive = false;
        m_physics.simPieces.clear();
        ApplyCopiedCutPlane(m_physics.cutClipboard, m_physics.selectedCut, cut);
        edited = true;
        Notify("pasted cut into " + cut.name);
    }
    return edited;
}

bool EditorApp::DrawSelectedCutParentCombo(EditorCutPlaneDef &cut)
{
    std::vector<std::string> parentLabels = { "0: Body" };
    std::vector<const char *> parentPtrs;
    for (int32_t p = 0; p < m_physics.selectedCut; p++)
    {
        parentLabels.push_back(std::to_string(p + 1) + ": " +
                               m_physics.workingPreset.cuts[size_t(p)].name);
    }
    parentPtrs.reserve(parentLabels.size());
    for (const std::string &pl : parentLabels)
    {
        parentPtrs.push_back(pl.c_str());
    }
    cut.parentPiece = std::clamp(cut.parentPiece, 0, int32_t(parentPtrs.size()) - 1);
    return EditorGuiCombo("physics.cut_parent", &cut.parentPiece, parentPtrs.data(),
                          int32_t(parentPtrs.size()));
}

void EditorApp::DrawSelectedPhysicsCutInspector()
{
    if (m_physics.selectedCut < 0 ||
        size_t(m_physics.selectedCut) >= m_physics.workingPreset.cuts.size())
    {
        return;
    }
    EditorGuiSectionHeader("Selected Cut Properties");
    EditorCutPlaneDef &cut = m_physics.workingPreset.cuts[size_t(m_physics.selectedCut)];
    bool edited = DrawSelectedCutClipboardActions(cut);
    edited |= EditCutNameInput(cut.name);

    static constexpr const char *kKinds[] = { "Limb", "Weapon", "Torso" };
    int32_t kindIdx = int32_t(cut.kind);
    if (EditorGuiCombo("physics.cut_kind", &kindIdx, kKinds, 3))
    {
        cut.kind = static_cast<EditorCutKind>(kindIdx);
        edited = true;
    }

    static constexpr const char *kZones[] = { "Auto", "Upper Hit", "Lower Hit", "Full Only" };
    int32_t zoneIdx = int32_t(cut.zone);
    if (EditorGuiCombo("physics.cut_zone", &zoneIdx, kZones, 4))
    {
        cut.zone = static_cast<EditorCutZone>(zoneIdx);
        edited = true;
    }

    edited |= DrawSelectedCutParentCombo(cut);
    edited |= EditorGuiVec3Input("physics.cut_pos", cut.pos, 0.25f);
    if (EditorGuiVec3Input("physics.cut_rot", cut.rotDeg, 0.5f))
    {
        SyncCutNormalFromRot(cut);
        edited = true;
    }
    static constexpr const char *kGizmoSpaces[] = { "Local (Plane)", "Model (XYZ)" };
    int32_t spaceIdx = m_physics.gizmoLocalSpace ? 0 : 1;
    if (EditorGuiCombo("physics.gizmo_space", &spaceIdx, kGizmoSpaces, 2))
    {
        m_physics.gizmoLocalSpace = (spaceIdx == 0);
    }

    float fullW = cut.halfSize[0] * 2.0f;
    float fullH = cut.halfSize[1] * 2.0f;
    if (EditorGuiSliderFloat("physics.card_width", &fullW, 4.0f, 128.0f,
                             { false, true, nullptr, "%.1f" }))
    {
        cut.halfSize[0] = 0.5f * fullW;
        edited = true;
    }
    if (EditorGuiSliderFloat("physics.card_height", &fullH, 4.0f, 128.0f,
                             { false, true, nullptr, "%.1f" }))
    {
        cut.halfSize[1] = 0.5f * fullH;
        edited = true;
    }

    if (edited)
    {
        MarkPhysicsPresetEdited();
    }
}

void EditorApp::DrawPhysicsGlobalSystemSection()
{
    EditorGuiSectionHeader(
        "Global / System",
        "Global physics debug overlays across the 3D scene and model preview.");
    bool resetCollision = false;
    EditorGuiRowOpts collisionOpts;
    collisionOpts.changed = m_physics.showCollisionBoxes;
    collisionOpts.resetClicked = &resetCollision;
    EditorGuiCheckbox("physics.collision_boxes", &m_physics.showCollisionBoxes, collisionOpts);
    if (resetCollision)
    {
        m_physics.showCollisionBoxes = false;
    }
    if (m_physics.showCollisionBoxes)
    {
        ImGui::TextDisabled("Active wireframes: %u preview | %u Jolt | %u host | %u map props",
                            m_physics.lastCollisionStats.previewPieceCount,
                            m_physics.lastCollisionStats.joltCount,
                            m_physics.lastCollisionStats.hostPropCount,
                            m_physics.lastCollisionStats.scenePropCount);
    }
}

void EditorApp::DrawPhysicsEditorPanel()
{
    if (!EditorGuiBeginPanel("PHYSICS EDITOR", float(m_clientWidth), float(m_clientHeight)))
    {
        EditorGuiEndPanel();
        return;
    }
    m_panelVisible = true;
    m_panelLeft = ImGui::GetWindowPos().x;

    EnsurePhysicsPreviewReady();
    DrawPanelActionBar(false);
    EditorGuiBeginScroll("##PhysicsScroll");

    DrawPhysicsGlobalSystemSection();
    DrawPhysicsModelBrowserSection();
    if (!m_previewModelLoaded || m_previewModel.frames.empty())
    {
        ImGui::TextDisabled("Select a model above to configure cut planes.");
        EditorGuiEndScroll();
        EditorGuiEndPanel();
        return;
    }

    DrawPhysicsPresetPreviewSection();
    DrawPhysicsCutListSection();
    DrawSelectedPhysicsCutInspector();

    EditorGuiEndScroll();
    EditorGuiEndPanel();
}
