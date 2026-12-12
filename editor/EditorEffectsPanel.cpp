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
#include "EditorGui.h"
#include "EditorSession.h"
#include "EditorViewport.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace
{

constexpr float kEffectPi = 3.14159265358979323846f;
constexpr float kEffectGizmoLengthUnits = 64.0f;
constexpr float kEffectGizmoHeadRatio = 0.22f;
constexpr float kEffectGizmoGrabPixels = 12.0f;

bool FxAlmostEq(float a, float b)
{
    return std::fabs(a - b) <= 1e-4f;
}

bool FxVec3Eq(const float a[3], const float b[3])
{
    return FxAlmostEq(a[0], b[0]) && FxAlmostEq(a[1], b[1]) && FxAlmostEq(a[2], b[2]);
}

void EffectPivotUnits(const EditorLevelEffect &fx, float outPos[3])
{
    outPos[0] = fx.origin[0];
    outPos[1] = fx.origin[1];
    outPos[2] = fx.origin[2];
    if (fx.shape == EditorEffectShape::HeatBox)
    {
        outPos[2] += 0.5f * std::max(0.1f, fx.size[2]) * kEditorUnitsPerMeter;
    }
}

void EffectAxisVector(int32_t axis, float outDir[3])
{
    outDir[0] = (axis == 0) ? 1.0f : 0.0f;
    outDir[1] = (axis == 1) ? 1.0f : 0.0f;
    outDir[2] = (axis == 2) ? 1.0f : 0.0f;
}

float FxDistToSegment(float px, float py, float ax, float ay, float bx, float by)
{
    const float dx = bx - ax;
    const float dy = by - ay;
    const float lenSq = dx * dx + dy * dy;
    if (lenSq <= 1e-6f)
    {
        return std::hypot(px - ax, py - ay);
    }
    const float t = std::clamp(((px - ax) * dx + (py - ay) * dy) / lenSq, 0.0f, 1.0f);
    return std::hypot(px - (ax + dx * t), py - (ay + dy * t));
}

void ApplyLavaPoolPreset(EditorLevelEffect &fx)
{
    fx.shape = EditorEffectShape::HeatBox;
    fx.strength = 0.65f;
    fx.frequency = 1.15f;
    fx.speed = 0.75f;
    fx.dispersion = 0.14f;
}

void ApplyTorchPlumePreset(EditorLevelEffect &fx)
{
    fx.shape = EditorEffectShape::HeatCylinder;
    fx.radius = 0.48f;
    fx.height = 1.35f;
    fx.strength = 0.74f;
    fx.frequency = 2.80f;
    fx.speed = 1.40f;
    fx.dispersion = 0.14f;
}

void DrawClippedSeg(ImDrawList *draw, const EditorCameraBasis &cam, const float a[3],
                    const float b[3], ImU32 color, float thickness)
{
    float seg[4] = {};
    if (ProjectClippedEdge(cam, a, b, seg))
    {
        draw->AddLine(ImVec2(seg[0], seg[1]), ImVec2(seg[2], seg[3]), color, thickness);
    }
}

void DrawWireHeatBox(ImDrawList *draw, const EditorCameraBasis &cam, const EditorLevelEffect &fx,
                     ImU32 color, float thickness)
{
    float bMin[3] = {};
    float bMax[3] = {};
    ComputeEffectBoundsUnits(fx, bMin, bMax);
    EmitClippedAabbOutline(draw, cam, bMin, bMax, color, thickness);

    const float cx = 0.5f * (bMin[0] + bMax[0]);
    const float cy = 0.5f * (bMin[1] + bMax[1]);
    const float zLo = bMin[2] + 0.20f * (bMax[2] - bMin[2]);
    const float zHi = bMin[2] + 0.80f * (bMax[2] - bMin[2]);
    const float wing = std::clamp(0.18f * std::min(bMax[0] - bMin[0], bMax[1] - bMin[1]),
                                  6.0f, 18.0f);
    const float stemLo[3] = { cx, cy, zLo };
    const float stemHi[3] = { cx, cy, zHi };
    const float armL[3] = { cx - wing, cy, zHi - wing };
    const float armR[3] = { cx + wing, cy, zHi - wing };
    DrawClippedSeg(draw, cam, stemLo, stemHi, color, thickness);
    DrawClippedSeg(draw, cam, stemHi, armL, color, thickness);
    DrawClippedSeg(draw, cam, stemHi, armR, color, thickness);
}

void DrawWireHeatCylinder(ImDrawList *draw, const EditorCameraBasis &cam,
                          const EditorLevelEffect &fx, ImU32 color, float thickness)
{
    constexpr int kSegs = 16;
    const float r = std::max(0.05f, fx.radius) * kEditorUnitsPerMeter;
    const float h = std::max(0.10f, fx.height) * kEditorUnitsPerMeter;
    const float z0 = fx.origin[2];
    const float z1 = z0 + h;

    for (int i = 0; i < kSegs; i++)
    {
        const float a0 = (2.0f * kEffectPi * float(i)) / float(kSegs);
        const float a1 = (2.0f * kEffectPi * float(i + 1)) / float(kSegs);
        const float c0 = std::cos(a0);
        const float s0 = std::sin(a0);
        const float c1 = std::cos(a1);
        const float s1 = std::sin(a1);

        const float botA[3] = { fx.origin[0] + r * c0, fx.origin[1] + r * s0, z0 };
        const float botB[3] = { fx.origin[0] + r * c1, fx.origin[1] + r * s1, z0 };
        const float topA[3] = { fx.origin[0] + r * c0, fx.origin[1] + r * s0, z1 };
        const float topB[3] = { fx.origin[0] + r * c1, fx.origin[1] + r * s1, z1 };
        DrawClippedSeg(draw, cam, botA, botB, color, thickness);
        DrawClippedSeg(draw, cam, topA, topB, color, thickness);
        if ((i % 4) == 0)
        {
            DrawClippedSeg(draw, cam, botA, topA, color, thickness);
        }
    }
}

void DrawEffectPlacementPrompt(ImDrawList *draw, EditorEffectShape shape, uint32_t clientWidth)
{
    const char *msg = (shape == EditorEffectShape::HeatCylinder)
                          ? "Click surface in viewport to place heat cylinder (Esc cancels)"
                          : "Click surface in viewport to place heat box (Esc cancels)";
    const ImVec2 sz = ImGui::CalcTextSize(msg);
    const ImVec2 pos(float(clientWidth) * 0.5f - sz.x * 0.5f,
                     ImGui::GetFrameHeight() + 16.0f * EditorGuiScale());
    draw->AddText(ImVec2(pos.x + 1.0f, pos.y + 1.0f), IM_COL32(0, 0, 0, 200), msg);
    draw->AddText(pos, IM_COL32(255, 196, 102, 255), msg);
}

std::string MakeUniqueEffectName(const std::vector<EditorLevelEffect> &list, const char *prefix)
{
    for (int idx = 1; idx < 4096; idx++)
    {
        const std::string candidate = std::string(prefix) + "_" + std::to_string(idx);
        const bool exists = std::any_of(list.begin(), list.end(),
                                        [&candidate](const EditorLevelEffect &fx) {
                                            return fx.name == candidate;
                                        });
        if (!exists)
        {
            return candidate;
        }
    }
    return prefix;
}

const EditorLevelEffect *BaselineEffectAt(int32_t index,
                                          const std::vector<EditorLevelEffect> &live,
                                          const std::vector<EditorLevelEffect> &baseline)
{
    if (index < 0 || size_t(index) >= live.size() || live.size() != baseline.size())
    {
        return nullptr;
    }
    return &baseline[size_t(index)];
}

bool DrawEffectNameRow(EditorLevelEffect &fx, const EditorLevelEffect *base)
{
    const float scale = EditorGuiScale();
    const float labelW = kEditorGuiLabelWidth * scale;
    const float resetW = (kEditorGuiResetSize + 8.0f) * scale;
    char buf[64] = {};
    std::snprintf(buf, sizeof(buf), "%s", fx.name.c_str());

    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("name");
    ImGui::SameLine(labelW);
    ImGui::SetNextItemWidth(std::max(40.0f, ImGui::GetContentRegionAvail().x - resetW));
    const bool edited = ImGui::InputText("##effect_name", buf, sizeof(buf));
    if (edited)
    {
        fx.name = buf;
    }

    const bool changed = base != nullptr && fx.name != base->name;
    ImGui::SameLine();
    if (EditorGuiResetButton("##reset_effect_name", changed) && base != nullptr)
    {
        fx.name = base->name;
        return true;
    }
    return edited;
}

void DrawEffectShapeRow(EditorLevelEffect &fx, const EditorLevelEffect *base)
{
    int32_t shapeIdx = (fx.shape == EditorEffectShape::HeatCylinder) ? 1 : 0;
    const int32_t baseShapeIdx =
        (base != nullptr && base->shape == EditorEffectShape::HeatCylinder) ? 1 : 0;
    static constexpr const char *kShapes[] = { "Heat Box (Lava / Zone)", "Heat Cylinder (Plume)" };
    bool resetShape = false;
    const bool changed = base != nullptr && shapeIdx != baseShapeIdx;
    if (EditorGuiCombo("shape", &shapeIdx, kShapes, 2,
                       { changed, true, "3D bounds shape for heat refraction.", nullptr, &resetShape }))
    {
        fx.shape = (shapeIdx == 1) ? EditorEffectShape::HeatCylinder : EditorEffectShape::HeatBox;
    }
    if (resetShape)
    {
        fx.shape = (baseShapeIdx == 1) ? EditorEffectShape::HeatCylinder : EditorEffectShape::HeatBox;
    }
}

void DrawEffectOriginRow(EditorLevelEffect &fx, const EditorLevelEffect *base)
{
    bool resetOrigin = false;
    const bool originChanged = base != nullptr && !FxVec3Eq(fx.origin, base->origin);
    EditorGuiVec3Input("origin", fx.origin, 1.0f,
                       { originChanged, true, "Volume base center in map Quake units.", "%.0f",
                         &resetOrigin });
    if (resetOrigin && base != nullptr)
    {
        std::copy_n(base->origin, 3, fx.origin);
    }
}

void DrawEffectPresetButtons(EditorLevelEffect &fx)
{
    ImGui::Spacing();
    if (ImGui::Button("Lava Pool Preset"))
    {
        ApplyLavaPoolPreset(fx);
    }
    ImGui::SameLine();
    if (ImGui::Button("Torch Plume Preset"))
    {
        ApplyTorchPlumePreset(fx);
    }
}

struct EffectSliderSpec
{
    const char *label;
    float minVal;
    float maxVal;
    const char *tip;
    const char *fmt;
};

void DrawEffectSliderWithReset(const EffectSliderSpec &spec, float &value, float defaultValue,
                               bool hasBase)
{
    bool reset = false;
    EditorGuiSliderFloat(spec.label, &value, spec.minVal, spec.maxVal,
                         { hasBase && !FxAlmostEq(value, defaultValue), true, spec.tip,
                           spec.fmt, &reset });
    if (reset)
    {
        value = defaultValue;
    }
}

void DrawHeatBoxDimensions(EditorLevelEffect &fx, const EditorLevelEffect *base)
{
    static constexpr const char *kSizeNames[3] = { "size_x", "size_y", "size_z" };
    static constexpr float kSizeMax[3] = { 40.0f, 40.0f, 12.0f };
    for (int axis = 0; axis < 3; axis++)
    {
        const float defVal = base != nullptr ? base->size[axis] : fx.size[axis];
        const EffectSliderSpec spec = { kSizeNames[axis], 0.2f, kSizeMax[axis],
                                        "Volume extent along this axis in meters.", "%.2f m" };
        DrawEffectSliderWithReset(spec, fx.size[axis], defVal, base != nullptr);
    }

    const float defFeather = base != nullptr ? base->radius : 0.0f;
    const char *featherFmt = fx.radius <= 0.0f ? "auto" : "%.2f m";
    const EffectSliderSpec featherSpec = {
        "edge_feather", 0.0f, 4.0f, "Horizontal edge fade width in meters (0 = automatic).",
        featherFmt
    };
    DrawEffectSliderWithReset(featherSpec, fx.radius, defFeather, base != nullptr);
}

void DrawHeatCylinderDimensions(EditorLevelEffect &fx, const EditorLevelEffect *base)
{
    const float defRadius = base != nullptr ? base->radius : 0.48f;
    const EffectSliderSpec radSpec = {
        "radius", 0.1f, 10.0f, "Heat plume cylinder radius in meters.", "%.2f m"
    };
    DrawEffectSliderWithReset(radSpec, fx.radius, defRadius, base != nullptr);

    const float defHeight = base != nullptr ? base->height : 1.5f;
    const EffectSliderSpec heightSpec = {
        "height", 0.1f, 12.0f, "Heat plume cylinder height in meters.", "%.2f m"
    };
    DrawEffectSliderWithReset(heightSpec, fx.height, defHeight, base != nullptr);
}

void DrawEffectDimensions(EditorLevelEffect &fx, const EditorLevelEffect *base)
{
    if (fx.shape == EditorEffectShape::HeatBox)
    {
        DrawHeatBoxDimensions(fx, base);
        return;
    }
    DrawHeatCylinderDimensions(fx, base);
}

void DrawEffectPhysicsSliders(EditorLevelEffect &fx, const EditorLevelEffect *base)
{
    struct FieldSpec
    {
        const char *label;
        float EditorLevelEffect::*member;
        float minVal;
        float maxVal;
        const char *tip;
    };
    static constexpr FieldSpec kFields[] = {
        { "strength", &EditorLevelEffect::strength, 0.0f, 4.0f, "Optical refraction intensity." },
        { "frequency", &EditorLevelEffect::frequency, 0.2f, 6.0f, "Turbulence wave spatial frequency." },
        { "speed", &EditorLevelEffect::speed, 0.0f, 5.0f, "Rising convection speed." },
        { "dispersion", &EditorLevelEffect::dispersion, 0.0f, 1.0f, "Chromatic shimmer spread." },
    };

    for (const FieldSpec &field : kFields)
    {
        float &val = fx.*(field.member);
        const float defVal = base != nullptr ? ((*base).*(field.member)) : val;
        bool reset = false;
        EditorGuiSliderFloat(field.label, &val, field.minVal, field.maxVal,
                             { base != nullptr && !FxAlmostEq(val, defVal), true, field.tip,
                               "%.2f", &reset });
        if (reset)
        {
            val = defVal;
        }
    }
}

const char *EffectsTabResetTooltip(int32_t tab)
{
    switch (static_cast<EditorEffectsTab>(tab))
    {
    case EditorEffectsTab::Volumes:
        return "Reset selected or all heat-haze volumes to baseline";
    case EditorEffectsTab::Emitters:
        return "Restore particle emitters to session baseline";
    case EditorEffectsTab::Fields:
        return "Restore vector fields to session baseline";
    case EditorEffectsTab::Bursts:
        return "Clear active bursts/stains and restore burst HDR bloom sliders";
    case EditorEffectsTab::PostFx:
    default:
        return "Reset post-processing and system parameters to baseline";
    }
}

ImU32 EffectWireframeColor(const EditorLevelEffect &fx, bool activeVolumesTab, bool isSel,
                          bool isHov)
{
    if (!activeVolumesTab)
    {
        return fx.enabled ? IM_COL32(255, 148, 48, 110) : IM_COL32(128, 128, 128, 65);
    }
    if (isHov)
    {
        return IM_COL32(255, 214, 64, 255);
    }
    if (isSel)
    {
        return IM_COL32(255, 255, 255, 255);
    }
    return fx.enabled ? IM_COL32(255, 148, 48, 210) : IM_COL32(128, 128, 128, 130);
}

void DrawEffectVolumeWireframe(ImDrawList *draw, const EditorCameraBasis &cam,
                               const EditorLevelEffect &fx, bool activeVolumesTab, bool isSel,
                               bool isHov)
{
    const ImU32 color = EffectWireframeColor(fx, activeVolumesTab, isSel, isHov);
    float thick = 1.2f;
    if (activeVolumesTab)
    {
        thick = (isSel || isHov) ? 2.4f : 1.75f;
    }
    if (fx.shape == EditorEffectShape::HeatCylinder)
    {
        DrawWireHeatCylinder(draw, cam, fx, color, thick);
        return;
    }
    DrawWireHeatBox(draw, cam, fx, color, thick);
}

} // namespace

bool EditorApp::ShouldWriteEmptyEffectsBlock() const
{
    return m_runtime.hasSavedEffects ||
           m_levelDocument.ReadLevel(m_sessionPaths.level).hasEffects ||
           !GenerateLavaHeatEffectsFromScene(m_scene).empty();
}

void EditorApp::AddLevelEffect(EditorEffectShape shape, bool fromPickPoint)
{
    EditorLevelEffect fx;
    if (shape == EditorEffectShape::HeatBox)
    {
        ApplyLavaPoolPreset(fx);
        fx.name = MakeUniqueEffectName(m_levelEffects, "zone");
        fx.size[0] = 3.2f;
        fx.size[1] = 3.2f;
        fx.size[2] = 2.2f;
        fx.radius = 0.0f;
    }
    else
    {
        ApplyTorchPlumePreset(fx);
        fx.name = MakeUniqueEffectName(m_levelEffects, "plume");
    }

    if (fromPickPoint && m_hasPickPoint)
    {
        for (int axis = 0; axis < 3; axis++)
        {
            fx.origin[axis] = std::round(m_pickPoint[axis]);
        }
    }
    else
    {
        float side[3] = {};
        float up[3] = {};
        float forward[3] = {};
        ViewBasis(side, up, forward);
        for (int axis = 0; axis < 3; axis++)
        {
            fx.origin[axis] = std::round(m_cameraPosition[axis] + forward[axis] * 160.0f);
        }
    }

    m_levelEffects.push_back(std::move(fx));
    m_selectedEffect = int32_t(m_levelEffects.size() - 1);
    m_levelTouched = true;
    PrintMessage(("effects: added " + m_levelEffects.back().name).c_str(), this);
}

void EditorApp::CloneSelectedEffect()
{
    if (m_selectedEffect < 0 || size_t(m_selectedEffect) >= m_levelEffects.size())
    {
        return;
    }
    EditorLevelEffect copy = m_levelEffects[size_t(m_selectedEffect)];
    copy.name = MakeUniqueEffectName(m_levelEffects,
                                     copy.name.empty() ? "effect" : copy.name.c_str());
    copy.origin[0] += 32.0f;
    m_levelEffects.push_back(std::move(copy));
    m_selectedEffect = int32_t(m_levelEffects.size() - 1);
    m_levelTouched = true;
}

void EditorApp::CopySelectedEffect()
{
    if (m_selectedEffect < 0 || size_t(m_selectedEffect) >= m_levelEffects.size())
    {
        return;
    }
    m_effectClipboard = m_levelEffects[size_t(m_selectedEffect)];
    m_hasEffectClipboard = true;
    Notify("copied effect volume");
}

void EditorApp::PasteCopiedEffect()
{
    if (!m_hasEffectClipboard)
    {
        return;
    }
    EditorLevelEffect pasted = m_effectClipboard;
    pasted.name = MakeUniqueEffectName(m_levelEffects,
                                       pasted.name.empty() ? "effect" : pasted.name.c_str());
    pasted.origin[0] += 32.0f;
    m_levelEffects.push_back(std::move(pasted));
    m_selectedEffect = int32_t(m_levelEffects.size() - 1);
    m_levelTouched = true;
    Notify("pasted effect volume");
}

void EditorApp::RemoveSelectedEffect()
{
    if (m_selectedEffect < 0 || size_t(m_selectedEffect) >= m_levelEffects.size())
    {
        return;
    }
    FinishEffectGizmoDrag(false);
    const std::string removedName = m_levelEffects[size_t(m_selectedEffect)].name;
    m_levelEffects.erase(m_levelEffects.begin() + std::ptrdiff_t(m_selectedEffect));
    m_hoverEffect = -1;
    m_hoverEffectGizmoAxis = -1;
    if (m_levelEffects.empty())
    {
        m_selectedEffect = -1;
    }
    else if (m_selectedEffect >= int32_t(m_levelEffects.size()))
    {
        m_selectedEffect = int32_t(m_levelEffects.size() - 1);
    }
    m_levelTouched = true;
    PrintMessage(("effects: removed " + removedName).c_str(), this);
}

void EditorApp::FocusSelectedEffect()
{
    if (m_selectedEffect < 0 || size_t(m_selectedEffect) >= m_levelEffects.size())
    {
        return;
    }
    float pivot[3] = {};
    EffectPivotUnits(m_levelEffects[size_t(m_selectedEffect)], pivot);
    m_cameraPosition[0] = pivot[0] - 128.0f;
    m_cameraPosition[1] = pivot[1] - 128.0f;
    m_cameraPosition[2] = pivot[2] + 96.0f;

    const float dx = pivot[0] - m_cameraPosition[0];
    const float dy = pivot[1] - m_cameraPosition[1];
    const float dz = pivot[2] - m_cameraPosition[2];
    const float horiz = std::hypot(dx, dy);
    if (horiz > 1e-4f || std::fabs(dz) > 1e-4f)
    {
        m_cameraYaw = std::atan2(dy, dx);
        m_cameraPitch = std::clamp(std::atan2(dz, std::max(horiz, 1e-4f)), -1.45f, 1.45f);
    }
}

void EditorApp::GenerateLavaEffectsInEditor()
{
    m_levelEffects = GenerateLavaHeatEffectsFromScene(m_scene);
    m_selectedEffect = m_levelEffects.empty() ? -1 : 0;
    m_hoverEffect = -1;
    m_hoverEffectGizmoAxis = -1;
    m_levelTouched = true;
    const std::string msg =
        "effects: generated " + std::to_string(m_levelEffects.size()) + " lava heat volume(s)";
    PrintMessage(msg.c_str(), this);
    Notify(msg);
}

void EditorApp::DrawEffectsVolumeToolbar(bool hasSelection)
{
    if (ImGui::Button("Place Box"))
    {
        m_effectPlaceShape = EditorEffectShape::HeatBox;
        m_effectPlacing = true;
        SetCursorMode(false);
    }
    ImGui::SameLine();
    if (ImGui::Button("Place Cylinder"))
    {
        m_effectPlaceShape = EditorEffectShape::HeatCylinder;
        m_effectPlacing = true;
        SetCursorMode(false);
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!hasSelection);
    if (ImGui::Button("Clone"))
    {
        CloneSelectedEffect();
    }
    ImGui::SameLine();
    if (ImGui::Button("Delete"))
    {
        RemoveSelectedEffect();
    }
    ImGui::EndDisabled();

    if (ImGui::Button("Generate from Lava"))
    {
        GenerateLavaEffectsInEditor();
    }
    if (ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("Scan the level for lava pools and build rectangular heat-haze zones above them.");
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!hasSelection);
    if (ImGui::Button("Focus"))
    {
        FocusSelectedEffect();
    }
    ImGui::EndDisabled();
}

void EditorApp::DrawEffectsVolumeList()
{
    const float listHeight = std::min(168.0f * EditorGuiScale(),
                                      std::max(72.0f * EditorGuiScale(),
                                               float(m_levelEffects.size()) * 24.0f * EditorGuiScale()));
    if (ImGui::BeginChild("##EffectVolumeList", ImVec2(0.0f, listHeight), ImGuiChildFlags_Borders))
    {
        for (size_t i = 0; i < m_levelEffects.size(); i++)
        {
            const EditorLevelEffect &fx = m_levelEffects[i];
            const char *tag = (fx.shape == EditorEffectShape::HeatCylinder) ? "[Cyl]" : "[Box]";
            std::string label = std::string(tag) + " " +
                                (fx.name.empty() ? ("effect #" + std::to_string(i + 1)) : fx.name);
            if (!fx.enabled)
            {
                label += " [off]";
            }
            const bool selected = (m_selectedEffect == int32_t(i));
            if (ImGui::Selectable((label + "##fx_" + std::to_string(i)).c_str(), selected))
            {
                m_selectedEffect = int32_t(i);
            }
        }
    }
    ImGui::EndChild();
}

void EditorApp::DrawSelectedEffectInspector()
{
    EditorLevelEffect &fx = m_levelEffects[size_t(m_selectedEffect)];
    const EditorLevelEffect *base =
        BaselineEffectAt(m_selectedEffect, m_levelEffects, m_baselineEffects);

    EditorGuiSectionHeader("Selected Volume");
    const bool baseEn = base != nullptr ? base->enabled : true;
    bool resetEn = false;
    EditorGuiCheckbox("enabled", &fx.enabled,
                      { base != nullptr && fx.enabled != baseEn, true,
                        "Enable or disable this effect volume.", nullptr, &resetEn });
    if (resetEn)
    {
        fx.enabled = baseEn;
    }

    DrawEffectNameRow(fx, base);
    DrawEffectShapeRow(fx, base);
    DrawEffectOriginRow(fx, base);
    DrawEffectDimensions(fx, base);
    DrawEffectPhysicsSliders(fx, base);
    DrawEffectPresetButtons(fx);
}

void EditorApp::DrawEffectsVolumesTab()
{
    const bool hasSel = m_selectedEffect >= 0 && size_t(m_selectedEffect) < m_levelEffects.size();
    DrawEffectsVolumeToolbar(hasSel);

    EditorGuiSectionHeader("Effect Volumes", "Saved per level in qray.lights.yaml (effects:).");
    if (m_levelEffects.empty())
    {
        ImGui::TextDisabled("No effect volumes on this level. Place a box/cylinder or generate from lava.");
        return;
    }

    if (m_selectedEffect < 0 || size_t(m_selectedEffect) >= m_levelEffects.size())
    {
        m_selectedEffect = 0;
    }

    DrawEffectsVolumeList();
    DrawSelectedEffectInspector();
}

void EditorApp::ResetActiveEffectsTab()
{
    switch (static_cast<EditorEffectsTab>(m_effectsTab))
    {
    case EditorEffectsTab::Volumes:
        FinishEffectGizmoDrag(false);
        if (m_selectedEffect >= 0 && size_t(m_selectedEffect) < m_levelEffects.size() &&
            m_levelEffects.size() == m_baselineEffects.size())
        {
            m_levelEffects[size_t(m_selectedEffect)] = m_baselineEffects[size_t(m_selectedEffect)];
        }
        else
        {
            m_levelEffects = m_baselineEffects;
            m_selectedEffect = m_levelEffects.empty() ? -1 : 0;
        }
        ClearDirtyFlagIfClean();
        break;
    case EditorEffectsTab::Emitters:
        FinishParticleGizmoDrag(false);
        m_runtime.particleEmitters = m_baselineParticleEmitters;
        m_selectedParticleEmitter = m_runtime.particleEmitters.empty()
                                        ? -1
                                        : std::clamp(m_selectedParticleEmitter, 0,
                                                     int32_t(m_runtime.particleEmitters.size()) - 1);
        m_runtime.particlesDirty = true;
        ClearDirtyFlagIfClean();
        break;
    case EditorEffectsTab::Fields:
        FinishParticleGizmoDrag(false);
        m_runtime.vectorFields = m_baselineVectorFields;
        m_selectedVectorField = m_runtime.vectorFields.empty()
                                    ? -1
                                    : std::clamp(m_selectedVectorField, 0,
                                                 int32_t(m_runtime.vectorFields.size()) - 1);
        m_runtime.particlesDirty = true;
        ClearDirtyFlagIfClean();
        break;
    case EditorEffectsTab::Bursts:
        m_settings.bloomIntensity = m_baselineSettings.bloomIntensity;
        m_settings.bloomThreshold = m_baselineSettings.bloomThreshold;
        if (m_instance != nullptr)
        {
            qrResetGpuParticles(m_instance);
            qrClearSurfaceStains(m_instance);
        }
        ClearDirtyFlagIfClean();
        break;
    case EditorEffectsTab::PostFx:
    default:
        ResetSystemTab();
        break;
    }
}

void EditorApp::DrawEffectsEditorPanel()
{
    if (!EditorGuiBeginPanel("EFFECTS & VFX", float(m_clientWidth), float(m_clientHeight)))
    {
        EditorGuiEndPanel();
        return;
    }
    m_panelVisible = true;
    m_panelLeft = ImGui::GetWindowPos().x;

    DrawPanelActionBar(false);
    const int32_t prevTab = m_effectsTab;
    bool resetClicked = false;
    EditorGuiTabs(kEditorEffectsTabLabels, static_cast<int32_t>(EditorEffectsTab::Count),
                  &m_effectsTab, true, &resetClicked, EffectsTabResetTooltip(m_effectsTab));
    if (m_effectsTab != prevTab)
    {
        m_effectPlacing = false;
        FinishEffectGizmoDrag(false);
        FinishParticleGizmoDrag(false);
    }
    if (resetClicked)
    {
        ResetActiveEffectsTab();
    }

    if (IsEditorEffectsParticleTab(m_effectsTab))
    {
        DrawParticleGizmoToolbarBar();
    }

    EditorGuiBeginScroll("##EffectsScroll");
    switch (static_cast<EditorEffectsTab>(m_effectsTab))
    {
    case EditorEffectsTab::Volumes:
        DrawEffectsVolumesTab();
        break;
    case EditorEffectsTab::Emitters:
        DrawParticleEmittersTab();
        break;
    case EditorEffectsTab::Fields:
        DrawParticleVectorFieldsTab();
        break;
    case EditorEffectsTab::Bursts:
        DrawParticleBurstsTab();
        break;
    case EditorEffectsTab::PostFx:
    default:
        DrawPostProcessingSection();
        break;
    }
    EditorGuiEndScroll();
    EditorGuiEndPanel();
}

void EditorApp::DrawSelectedEffectGizmo(ImDrawList *draw)
{
    if (m_selectedEffect < 0 || size_t(m_selectedEffect) >= m_levelEffects.size())
    {
        return;
    }

    static constexpr ImU32 kAxisColors[3] = {
        IM_COL32(255, 64, 64, 255),
        IM_COL32(64, 255, 64, 255),
        IM_COL32(64, 128, 255, 255),
    };
    float origin[3] = {};
    EffectPivotUnits(m_levelEffects[size_t(m_selectedEffect)], origin);
    float ox = 0.0f;
    float oy = 0.0f;
    if (!ProjectPoint(origin, ox, oy))
    {
        return;
    }

    for (int32_t axis = 0; axis < 3; axis++)
    {
        float dir[3] = {};
        EffectAxisVector(axis, dir);
        const float tip[3] = {
            origin[0] + kEffectGizmoLengthUnits * dir[0],
            origin[1] + kEffectGizmoLengthUnits * dir[1],
            origin[2] + kEffectGizmoLengthUnits * dir[2],
        };
        float tx = 0.0f;
        float ty = 0.0f;
        if (ProjectPoint(tip, tx, ty))
        {
            const ImU32 col =
                (axis == m_hoverEffectGizmoAxis) ? IM_COL32(255, 214, 64, 255) : kAxisColors[axis];
            draw->AddLine(ImVec2(ox, oy), ImVec2(tx, ty), col, 5.0f);
        }
    }
}

void EditorApp::DrawEffectsEditorViewportExtras()
{
    if (m_choosingMode || IsModelPreviewActive() || m_editorMode != EditorMode::Effects ||
        !HasEditorEffectsViewportOverlays(m_effectsTab) || m_clientWidth == 0 ||
        m_clientHeight == 0)
    {
        return;
    }

    ImDrawList *draw = ImGui::GetBackgroundDrawList();
    if (draw == nullptr)
    {
        return;
    }

    const EditorCameraBasis cam = CameraBasis();
    const bool activeVolumesTab = IsEditorEffectsVolumeTab(m_effectsTab);
    for (size_t i = 0; i < m_levelEffects.size(); i++)
    {
        const bool isSel = activeVolumesTab && (m_selectedEffect == int32_t(i));
        const bool isHov = activeVolumesTab && (m_hoverEffect == int32_t(i));
        DrawEffectVolumeWireframe(draw, cam, m_levelEffects[i], activeVolumesTab, isSel, isHov);
    }

    if (!activeVolumesTab)
    {
        return;
    }

    DrawSelectedEffectGizmo(draw);

    if (m_effectPlacing)
    {
        DrawEffectPlacementPrompt(draw, m_effectPlaceShape, m_clientWidth);
    }
}

void EditorApp::HandleEffectsModePick(const float direction[3], float surfaceDistance,
                                      bool hitSurface, const EditorFacePick &facePick)
{
    if (m_effectPlacing)
    {
        const float dist = hitSurface ? std::max(16.0f, surfaceDistance) : 160.0f;
        m_hasPickPoint = true;
        m_pickCluster = 0;
        for (int axis = 0; axis < 3; axis++)
        {
            m_pickPoint[axis] = m_cameraPosition[axis] + direction[axis] * dist;
        }
        AddLevelEffect(m_effectPlaceShape, true);
        if (hitSurface && facePick.surface >= 0 && size_t(facePick.surface) < m_scene.surfaces.size() &&
            m_scene.surfaces[size_t(facePick.surface)].kind == EditorSurfaceKind::Lava &&
            m_effectPlaceShape == EditorEffectShape::HeatBox && m_selectedEffect >= 0)
        {
            ApplyLavaPoolPreset(m_levelEffects[size_t(m_selectedEffect)]);
        }
        m_effectPlacing = false;
        m_effectsTab = static_cast<int32_t>(EditorEffectsTab::Volumes);
        SetCursorMode(true);
        return;
    }

    float hitDist = 0.0f;
    const int32_t hitIdx = PickEffectVolume(m_levelEffects, m_cameraPosition, direction, hitDist);
    m_selectedEffect = hitIdx;
    if (hitIdx >= 0)
    {
        m_effectsTab = static_cast<int32_t>(EditorEffectsTab::Volumes);
        SetCursorMode(true);
    }
}

void EditorApp::UpdateEffectsHover()
{
    m_hoverEffect = -1;
    m_hoverEffectGizmoAxis = -1;

    if (m_editorMode != EditorMode::Effects || !IsEditorEffectsVolumeTab(m_effectsTab))
    {
        return;
    }

    if (m_showPanel && m_ui.WantsMouse())
    {
        return;
    }

    if (m_showPanel && m_selectedEffect >= 0 && size_t(m_selectedEffect) < m_levelEffects.size())
    {
        if (m_effectGizmoDragging)
        {
            m_hoverEffectGizmoAxis = m_effectGizmoAxis;
            return;
        }
        float dirUnused[2] = {};
        float ppuUnused = 0.0f;
        m_hoverEffectGizmoAxis = HitTestEffectGizmoAxis(
            m_ui.MouseX(), m_ui.MouseY(), dirUnused, ppuUnused);
        if (m_hoverEffectGizmoAxis >= 0)
        {
            return;
        }
    }

    float dir[3] = {};
    if (!CursorDirection(dir))
    {
        return;
    }
    float dist = 0.0f;
    m_hoverEffect = PickEffectVolume(m_levelEffects, m_cameraPosition, dir, dist);
}

int32_t EditorApp::HitTestEffectGizmoAxis(float cursorX, float cursorY, float outDir[2],
                                          float &outPixelsPerUnit) const
{
    if (m_selectedEffect < 0 || size_t(m_selectedEffect) >= m_levelEffects.size())
    {
        return -1;
    }

    float origin[3] = {};
    EffectPivotUnits(m_levelEffects[size_t(m_selectedEffect)], origin);
    float ox = 0.0f;
    float oy = 0.0f;
    if (!ProjectPoint(origin, ox, oy))
    {
        return -1;
    }

    int32_t bestAxis = -1;
    float bestDist = 1e30f;
    for (int32_t axis = 0; axis < 3; axis++)
    {
        float dir[3] = {};
        EffectAxisVector(axis, dir);
        const float tip[3] = {
            origin[0] + kEffectGizmoLengthUnits * dir[0],
            origin[1] + kEffectGizmoLengthUnits * dir[1],
            origin[2] + kEffectGizmoLengthUnits * dir[2],
        };
        float tx = 0.0f;
        float ty = 0.0f;
        if (!ProjectPoint(tip, tx, ty))
        {
            continue;
        }
        const float dx = tx - ox;
        const float dy = ty - oy;
        const float pixLen = std::hypot(dx, dy);
        if (pixLen < 4.0f)
        {
            continue;
        }
        const float d = FxDistToSegment(cursorX, cursorY, ox, oy, tx, ty);
        if (d <= kEffectGizmoGrabPixels && d < bestDist)
        {
            bestDist = d;
            bestAxis = axis;
            outDir[0] = dx / pixLen;
            outDir[1] = dy / pixLen;
            outPixelsPerUnit = pixLen / kEffectGizmoLengthUnits;
        }
    }
    return bestAxis;
}

bool EditorApp::BeginEffectGizmoDrag(float cursorX, float cursorY)
{
    float bestDir[2] = {};
    float bestPpu = 0.0f;
    const int32_t bestAxis = HitTestEffectGizmoAxis(cursorX, cursorY, bestDir, bestPpu);
    if (bestAxis < 0)
    {
        return false;
    }

    m_effectGizmoDragging = true;
    m_effectGizmoAxis = bestAxis;
    m_effectGizmoStart[0] = cursorX;
    m_effectGizmoStart[1] = cursorY;
    m_effectGizmoDirection[0] = bestDir[0];
    m_effectGizmoDirection[1] = bestDir[1];
    m_effectGizmoPixelsPerUnit = bestPpu;
    std::copy_n(m_levelEffects[size_t(m_selectedEffect)].origin, 3, m_effectGizmoOrigin);
    return true;
}

void EditorApp::UpdateEffectGizmoDrag(float cursorX, float cursorY)
{
    if (!m_effectGizmoDragging || m_selectedEffect < 0 ||
        size_t(m_selectedEffect) >= m_levelEffects.size() || !(m_effectGizmoPixelsPerUnit > 0.0f))
    {
        return;
    }

    const float travelled = (cursorX - m_effectGizmoStart[0]) * m_effectGizmoDirection[0] +
                            (cursorY - m_effectGizmoStart[1]) * m_effectGizmoDirection[1];
    const float delta = std::round(travelled / m_effectGizmoPixelsPerUnit);
    float dir[3] = {};
    EffectAxisVector(m_effectGizmoAxis, dir);
    EditorLevelEffect &fx = m_levelEffects[size_t(m_selectedEffect)];
    for (int axis = 0; axis < 3; axis++)
    {
        fx.origin[axis] = m_effectGizmoOrigin[axis] + delta * dir[axis];
    }
}

void EditorApp::FinishEffectGizmoDrag(bool kept)
{
    if (!m_effectGizmoDragging)
    {
        return;
    }
    m_effectGizmoDragging = false;
    if (!kept && m_selectedEffect >= 0 && size_t(m_selectedEffect) < m_levelEffects.size())
    {
        std::copy_n(m_effectGizmoOrigin, 3, m_levelEffects[size_t(m_selectedEffect)].origin);
    }
    else if (kept)
    {
        m_levelTouched = true;
    }
}
