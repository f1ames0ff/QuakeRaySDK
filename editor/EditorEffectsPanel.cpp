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
#include "EditorFieldCatalog.h"
#include "EditorGui.h"
#include "EditorSession.h"
#include "EditorViewport.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace
{

constexpr float kEffectPi = 3.14159265358979323846f;
constexpr float kEffectGizmoLengthUnits = 64.0f;
constexpr float kEffectGizmoGrabPixels = 12.0f;
constexpr float kSpriteMarkerPickRadiusUnits = 24.0f;

bool FxAlmostEq(float a, float b)
{
    return std::fabs(a - b) <= 1e-4f;
}

bool FxVec3Eq(const float a[3], const float b[3])
{
    return FxAlmostEq(a[0], b[0]) && FxAlmostEq(a[1], b[1]) && FxAlmostEq(a[2], b[2]);
}

bool FxVec4Eq(const float a[4], const float b[4])
{
    return FxVec3Eq(a, b) && FxAlmostEq(a[3], b[3]);
}

std::string FxLower(std::string s)
{
    for (char &c : s)
    {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string FxBasename(const std::string &path)
{
    const size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

void NormalizeDirOrUp(float dir[3])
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
        dir[0] = 0.0f;
        dir[1] = 0.0f;
        dir[2] = 1.0f;
    }
}

void FocusCameraAtPoint(float camPos[3], float &yaw, float &pitch, const float target[3])
{
    camPos[0] = target[0] - 128.0f;
    camPos[1] = target[1] - 128.0f;
    camPos[2] = target[2] + 96.0f;

    const float dx = target[0] - camPos[0];
    const float dy = target[1] - camPos[1];
    const float dz = target[2] - camPos[2];
    const float horiz = std::hypot(dx, dy);
    if (horiz > 1e-4f || std::fabs(dz) > 1e-4f)
    {
        yaw = std::atan2(dy, dx);
        pitch = std::clamp(std::atan2(dz, std::max(horiz, 1e-4f)), -1.45f, 1.45f);
    }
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

void BuildOrthoBasis(const float axis[3], float outU[3], float outV[3])
{
    float n[3] = { axis[0], axis[1], axis[2] };
    NormalizeDirOrUp(n);
    const float ref[3] = { std::fabs(n[2]) < 0.9f ? 0.0f : 1.0f, 0.0f, std::fabs(n[2]) < 0.9f ? 1.0f : 0.0f };
    outU[0] = n[1] * ref[2] - n[2] * ref[1];
    outU[1] = n[2] * ref[0] - n[0] * ref[2];
    outU[2] = n[0] * ref[1] - n[1] * ref[0];
    NormalizeDirOrUp(outU);
    outV[0] = n[1] * outU[2] - n[2] * outU[1];
    outV[1] = n[2] * outU[0] - n[0] * outU[2];
    outV[2] = n[0] * outU[1] - n[1] * outU[0];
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

void DrawCircle3D(ImDrawList *draw, const EditorCameraBasis &cam, const float center[3],
                  const float u[3], const float v[3], float radius, int segs, ImU32 color,
                  float thickness)
{
    for (int i = 0; i < segs; i++)
    {
        const float a0 = (2.0f * kEffectPi * float(i)) / float(segs);
        const float a1 = (2.0f * kEffectPi * float(i + 1)) / float(segs);
        const float c0 = std::cos(a0);
        const float s0 = std::sin(a0);
        const float c1 = std::cos(a1);
        const float s1 = std::sin(a1);
        float p0[3] = {};
        float p1[3] = {};
        for (int k = 0; k < 3; k++)
        {
            p0[k] = center[k] + radius * (c0 * u[k] + s0 * v[k]);
            p1[k] = center[k] + radius * (c1 * u[k] + s1 * v[k]);
        }
        DrawClippedSeg(draw, cam, p0, p1, color, thickness);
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

void DrawWireOrientedCylinder(ImDrawList *draw, const EditorCameraBasis &cam, const float base[3],
                              const float axis[3], float radiusUnits, float heightUnits,
                              ImU32 color, float thickness)
{
    constexpr int kSegs = 16;
    float dir[3] = { axis[0], axis[1], axis[2] };
    NormalizeDirOrUp(dir);
    float u[3] = {};
    float v[3] = {};
    BuildOrthoBasis(dir, u, v);
    const float r = std::max(0.05f * kEditorUnitsPerMeter, radiusUnits);
    const float h = std::max(0.05f * kEditorUnitsPerMeter, heightUnits);
    const float topCenter[3] = {
        base[0] + dir[0] * h,
        base[1] + dir[1] * h,
        base[2] + dir[2] * h,
    };
    DrawCircle3D(draw, cam, base, u, v, r, kSegs, color, thickness);
    DrawCircle3D(draw, cam, topCenter, u, v, r, kSegs, color, thickness);
    for (int i = 0; i < 4; i++)
    {
        const float a = (2.0f * kEffectPi * float(i)) / 4.0f;
        const float c = std::cos(a);
        const float s = std::sin(a);
        const float bot[3] = {
            base[0] + r * (c * u[0] + s * v[0]),
            base[1] + r * (c * u[1] + s * v[1]),
            base[2] + r * (c * u[2] + s * v[2]),
        };
        const float top[3] = {
            topCenter[0] + r * (c * u[0] + s * v[0]),
            topCenter[1] + r * (c * u[1] + s * v[1]),
            topCenter[2] + r * (c * u[2] + s * v[2]),
        };
        DrawClippedSeg(draw, cam, bot, top, color, thickness);
    }
}

void DrawWireHeatCylinder(ImDrawList *draw, const EditorCameraBasis &cam,
                          const EditorLevelEffect &fx, ImU32 color, float thickness)
{
    const float up[3] = { 0.0f, 0.0f, 1.0f };
    const float r = std::max(0.05f, fx.radius) * kEditorUnitsPerMeter;
    const float h = std::max(0.10f, fx.height) * kEditorUnitsPerMeter;
    DrawWireOrientedCylinder(draw, cam, fx.origin, up, r, h, color, thickness);
}

void DrawWireSpriteEmitter(ImDrawList *draw, const EditorCameraBasis &cam,
                           const EditorLevelEffect &fx, bool selected, ImU32 color, float thickness)
{
    float dir[3] = { fx.direction[0], fx.direction[1], fx.direction[2] };
    NormalizeDirOrUp(dir);
    float u[3] = {};
    float v[3] = {};
    BuildOrthoBasis(dir, u, v);

    const float coneLen = std::max(28.0f, 1.4f * fx.sizeScale * kEditorUnitsPerMeter);
    const float tip[3] = {
        fx.origin[0] + dir[0] * coneLen,
        fx.origin[1] + dir[1] * coneLen,
        fx.origin[2] + dir[2] * coneLen,
    };
    DrawClippedSeg(draw, cam, fx.origin, tip, color, thickness * 1.25f);

    const float coneAngle =
        fx.smoke.enabled ? fx.smoke.coneHalfAngle : (fx.gpu.enabled ? fx.gpu.coneHalfAngle : 0.35f);
    const float coneR = std::clamp(coneLen * std::tan(std::clamp(coneAngle, 0.05f, 1.2f)), 8.0f, 80.0f);
    DrawCircle3D(draw, cam, tip, u, v, coneR, 16, color, thickness * 0.9f);
    for (int i = 0; i < 4; i++)
    {
        const float a = (2.0f * kEffectPi * float(i)) / 4.0f;
        const float c = std::cos(a);
        const float s = std::sin(a);
        const float rim[3] = {
            tip[0] + coneR * (c * u[0] + s * v[0]),
            tip[1] + coneR * (c * u[1] + s * v[1]),
            tip[2] + coneR * (c * u[2] + s * v[2]),
        };
        DrawClippedSeg(draw, cam, fx.origin, rim, color, thickness * 0.8f);
    }

    if (fx.heatHaze)
    {
        const float heatR = std::max(0.05f, fx.radius) * kEditorUnitsPerMeter;
        const float heatH =
            qray::fx::ResolveLevelEffectHeatHeightMeters(fx) * kEditorUnitsPerMeter;
        const ImU32 heatCol = fx.enabled
                                  ? IM_COL32(118, 224, 255, selected ? 230 : 135)
                                  : IM_COL32(128, 128, 128, 90);
        DrawWireOrientedCylinder(draw, cam, fx.origin, dir, heatR, heatH, heatCol,
                                 selected ? 1.8f : 1.15f);
    }

    if (fx.hideSprites && fx.suppressRadius > 0.05f && selected)
    {
        const float supR = fx.suppressRadius * kEditorUnitsPerMeter;
        const ImU32 supCol = IM_COL32(84, 214, 255, 130);
        const float wx[3] = { 1.0f, 0.0f, 0.0f };
        const float wy[3] = { 0.0f, 1.0f, 0.0f };
        const float wz[3] = { 0.0f, 0.0f, 1.0f };
        DrawCircle3D(draw, cam, fx.origin, wx, wy, supR, 24, supCol, 1.4f);
        DrawCircle3D(draw, cam, fx.origin, wx, wz, supR, 24, supCol, 1.2f);
        DrawCircle3D(draw, cam, fx.origin, wy, wz, supR, 24, supCol, 1.2f);
    }
}

EditorGizmoPose BuildSpriteEmitterGizmoPose(const EditorLevelEffect &fx)
{
    EditorGizmoPose pose;
    std::copy_n(fx.origin, 3, pose.origin);
    EditorTransformGizmo::BuildSpotBasis(true, fx.direction, pose.axes);
    return pose;
}

EditorGizmoConfig SpriteEmitterGizmoConfig()
{
    EditorGizmoConfig cfg;
    cfg.arrowLength = 48.0f;
    cfg.arcRadiusScale = 1.15f;
    cfg.axisGrabPixels = 12.0f;
    cfg.centerGrabPixels = 0.0f;
    cfg.arcGrabPixels = 12.0f;
    cfg.strokeThickness = 5.0f;
    cfg.snapTranslationToInt = true;
    cfg.rotationArcMask = 0x7u;
    return cfg;
}

void DrawMapSpriteMarkersViewport(ImDrawList *draw, const EditorCameraBasis &cam,
                                  const std::vector<EditorSpriteMarker> &markers,
                                  const std::vector<EditorLevelEffect> &effects)
{
    const std::vector<int32_t> owner = AssignSpriteMarkerEmitters(markers, effects);
    for (size_t mi = 0; mi < markers.size(); mi++)
    {
        const EditorSpriteMarker &m = markers[mi];
        float sx = 0.0f;
        float sy = 0.0f;
        if (!EditorTransformGizmo::ProjectWorldPoint(cam, m.origin, sx, sy))
        {
            continue;
        }
        const bool covered = owner[mi] >= 0;
        const ImU32 col = covered ? IM_COL32(84, 210, 128, 175) : IM_COL32(84, 224, 255, 235);
        const float r = covered ? 6.0f : 8.0f;
        const ImVec2 pts[4] = {
            ImVec2(sx, sy - r),
            ImVec2(sx + r, sy),
            ImVec2(sx, sy + r),
            ImVec2(sx - r, sy),
        };
        draw->AddPolyline(pts, 4, col, ImDrawFlags_Closed, 1.8f);

        const float tip[3] = {
            m.origin[0] + m.direction[0] * 28.0f,
            m.origin[1] + m.direction[1] * 28.0f,
            m.origin[2] + m.direction[2] * 28.0f,
        };
        DrawClippedSeg(draw, cam, m.origin, tip, col, 1.5f);

        const float dx = m.origin[0] - cam.origin[0];
        const float dy = m.origin[1] - cam.origin[1];
        const float dz = m.origin[2] - cam.origin[2];
        if (!covered && dx * dx + dy * dy + dz * dz < 640.0f * 640.0f)
        {
            const std::string tag = !m.spriteModel.empty() ? FxBasename(m.spriteModel) : m.className;
            draw->AddText(ImVec2(sx + 10.0f, sy - 7.0f), col, tag.c_str());
        }
    }
}

void DrawEffectPlacementPrompt(ImDrawList *draw, EditorEffectShape shape, uint32_t clientWidth)
{
    const char *msg = "Click surface in viewport to place heat box (Esc cancels)";
    if (shape == EditorEffectShape::HeatCylinder)
    {
        msg = "Click surface in viewport to place heat cylinder (Esc cancels)";
    }
    else if (shape == EditorEffectShape::SpriteEmitter)
    {
        msg = "Click surface in viewport to place FX emitter (Esc cancels)";
    }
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
    bool resetName = false;
    const bool changed = base != nullptr && fx.name != base->name;
    bool edited = EditorGuiTextInput("effect.name", fx.name, 64u,
                                     { changed, true, nullptr, nullptr, &resetName });
    if (resetName && base != nullptr)
    {
        fx.name = base->name;
        edited = true;
    }
    return edited;
}

bool DrawEffectGroupRow(EditorLevelEffect &fx, const EditorLevelEffect *base,
                        const std::vector<EditorLevelEffect> &allEffects)
{
    const float scale = EditorGuiScale();
    const float labelW = kEditorGuiLabelWidth * scale;
    const float pickW = 50.0f * scale;
    const float resetW = (kEditorGuiResetSize + 8.0f) * scale;
    const float spacingX = ImGui::GetStyle().ItemSpacing.x;
    char buf[96] = {};
    std::snprintf(buf, sizeof(buf), "%s", fx.group.c_str());

    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(EditorFieldDisplayName("effect.group"));
    if (ImGui::IsItemHovered())
    {
        if (const char *tip = EditorFieldDescription("effect.group"))
        {
            ImGui::SetTooltip("%s", tip);
        }
    }
    ImGui::SameLine(labelW);
    ImGui::SetNextItemWidth(std::max(40.0f, ImGui::GetContentRegionAvail().x - pickW - resetW - spacingX));
    bool edited = ImGui::InputTextWithHint("##effect_group", "e.g. misc_particle:PORTAL", buf, sizeof(buf));
    if (edited)
    {
        fx.group = buf;
    }
    ImGui::SameLine();
    if (ImGui::Button("Pick##group_pick", ImVec2(pickW, 0.0f)))
    {
        ImGui::OpenPopup("##EffectGroupPicker");
    }
    if (ImGui::BeginPopup("##EffectGroupPicker"))
    {
        if (ImGui::MenuItem("(Clear group)"))
        {
            fx.group.clear();
            edited = true;
        }
        std::vector<std::string> tags;
        for (const EditorLevelEffect &e : allEffects)
        {
            if (!e.group.empty())
            {
                tags.push_back(e.group);
            }
        }
        std::sort(tags.begin(), tags.end());
        tags.erase(std::unique(tags.begin(), tags.end()), tags.end());
        if (!tags.empty())
        {
            ImGui::Separator();
            for (const std::string &tag : tags)
            {
                if (ImGui::MenuItem(tag.c_str(), nullptr, fx.group == tag))
                {
                    fx.group = tag;
                    edited = true;
                }
            }
        }
        ImGui::EndPopup();
    }

    const bool changed = base != nullptr && fx.group != base->group;
    ImGui::SameLine();
    if (EditorGuiResetButton("##reset_effect_group", changed) && base != nullptr)
    {
        fx.group = base->group;
        return true;
    }
    return edited;
}

bool DrawEffectShapeRow(EditorLevelEffect &fx, const EditorLevelEffect *base)
{
    int32_t shapeIdx = static_cast<int32_t>(fx.shape);
    const int32_t baseShapeIdx = base != nullptr ? static_cast<int32_t>(base->shape) : shapeIdx;
    static constexpr const char *kShapes[] = {
        "Heat Box (Lava / Zone)",
        "Heat Cylinder (Plume)",
        "Sprite / FX Emitter",
    };
    bool resetShape = false;
    const bool changed = base != nullptr && shapeIdx != baseShapeIdx;
    bool edited = EditorGuiCombo("effect.shape", &shapeIdx, kShapes, 3,
                                 { changed, true, nullptr, nullptr, &resetShape });
    if (edited)
    {
        fx.shape = static_cast<EditorEffectShape>(std::clamp(shapeIdx, 0, 2));
        if (fx.shape == EditorEffectShape::SpriteEmitter && !fx.smoke.enabled && !fx.gpu.enabled)
        {
            const qray::fx::PresetId p = (fx.preset == qray::fx::PresetId::None)
                                             ? qray::fx::PresetId::SteamJet
                                             : fx.preset;
            qray::fx::ApplyPresetToLevelEffect(fx, p);
            fx.suppressRadius = std::max(fx.suppressRadius, 1.5f);
        }
    }
    if (resetShape && base != nullptr)
    {
        fx.shape = base->shape;
        edited = true;
    }
    return edited;
}

bool DrawEffectOriginRow(EditorLevelEffect &fx, const EditorLevelEffect *base)
{
    bool resetOrigin = false;
    const bool originChanged = base != nullptr && !FxVec3Eq(fx.origin, base->origin);
    bool edited = EditorGuiVec3Input("effect.origin", fx.origin, 1.0f,
                                     { originChanged, true, nullptr, "%.0f", &resetOrigin });
    if (resetOrigin && base != nullptr)
    {
        std::copy_n(base->origin, 3, fx.origin);
        edited = true;
    }
    return edited;
}

bool DrawEffectDirectionRow(EditorLevelEffect &fx, const EditorLevelEffect *base)
{
    bool resetDir = false;
    const bool changed = base != nullptr && !FxVec3Eq(fx.direction, base->direction);
    bool edited = EditorGuiVec3Input("effect.direction", fx.direction, 0.05f,
                                     { changed, true, nullptr, "%.2f", &resetDir });
    if (resetDir && base != nullptr)
    {
        std::copy_n(base->direction, 3, fx.direction);
        edited = true;
    }

    struct AxisBtn
    {
        const char *label;
        float       vec[3];
    };
    static constexpr AxisBtn kAxes[] = {
        { "+Z", { 0, 0, 1 } }, { "-Z", { 0, 0, -1 } }, { "+X", { 1, 0, 0 } },
        { "-X", { -1, 0, 0 } }, { "+Y", { 0, 1, 0 } }, { "-Y", { 0, -1, 0 } },
    };
    if (ImGui::Button("Normalize"))
    {
        NormalizeDirOrUp(fx.direction);
        edited = true;
    }
    for (const AxisBtn &btn : kAxes)
    {
        ImGui::SameLine();
        if (ImGui::Button(btn.label))
        {
            std::copy_n(btn.vec, 3, fx.direction);
            edited = true;
        }
    }
    return edited;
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
    const char *fieldId;
    float minVal;
    float maxVal;
    const char *fmt;
};

bool DrawEffectSliderWithReset(const EffectSliderSpec &spec, float &value, float defaultValue,
                               bool hasBase)
{
    bool reset = false;
    bool edited = EditorGuiSliderFloat(spec.fieldId, &value, spec.minVal, spec.maxVal,
                                       { hasBase && !FxAlmostEq(value, defaultValue), true,
                                         nullptr, spec.fmt, &reset });
    if (reset)
    {
        value = defaultValue;
        edited = true;
    }
    return edited;
}

template <size_t N, typename StructT>
struct MemberSliderRule
{
    const char *fieldId;
    float StructT::*member;
    float minVal;
    float maxVal;
    const char *fmt;
};

template <typename StructT, size_t N>
bool DrawMemberSliderTable(StructT &target, const StructT *baseTarget,
                           const MemberSliderRule<N, StructT> (&rules)[N])
{
    bool edited = false;
    for (size_t i = 0; i < N; i++)
    {
        float &val = target.*(rules[i].member);
        const float defVal = baseTarget ? ((*baseTarget).*(rules[i].member)) : val;
        const EffectSliderSpec spec = { rules[i].fieldId, rules[i].minVal, rules[i].maxVal,
                                        rules[i].fmt };
        edited |= DrawEffectSliderWithReset(spec, val, defVal, baseTarget != nullptr);
    }
    return edited;
}

bool DrawHeatBoxDimensions(EditorLevelEffect &fx, const EditorLevelEffect *base)
{
    bool edited = false;
    static constexpr const char *kSizeIds[3] = { "effect.size_x", "effect.size_y", "effect.size_z" };
    static constexpr float kSizeMax[3] = { 40.0f, 40.0f, 12.0f };
    for (int axis = 0; axis < 3; axis++)
    {
        const float defVal = base != nullptr ? base->size[axis] : fx.size[axis];
        const EffectSliderSpec spec = { kSizeIds[axis], 0.2f, kSizeMax[axis], "%.2f m" };
        edited |= DrawEffectSliderWithReset(spec, fx.size[axis], defVal, base != nullptr);
    }

    const float defFeather = base != nullptr ? base->radius : 0.0f;
    const char *featherFmt = fx.radius <= 0.0f ? "auto" : "%.2f m";
    const EffectSliderSpec featherSpec = { "effect.edge_feather", 0.0f, 4.0f, featherFmt };
    edited |= DrawEffectSliderWithReset(featherSpec, fx.radius, defFeather, base != nullptr);
    return edited;
}

bool DrawHeatCylinderDimensions(EditorLevelEffect &fx, const EditorLevelEffect *base)
{
    bool edited = false;
    const float defRadius = base != nullptr ? base->radius : 0.48f;
    const EffectSliderSpec radSpec = { "effect.radius", 0.1f, 10.0f, "%.2f m" };
    edited |= DrawEffectSliderWithReset(radSpec, fx.radius, defRadius, base != nullptr);

    const float defHeight = base != nullptr ? base->height : 1.5f;
    const EffectSliderSpec heightSpec = { "effect.height", 0.1f, 12.0f, "%.2f m" };
    edited |= DrawEffectSliderWithReset(heightSpec, fx.height, defHeight, base != nullptr);
    return edited;
}

bool DrawEffectPhysicsSliders(EditorLevelEffect &fx, const EditorLevelEffect *base)
{
    static constexpr MemberSliderRule<4, EditorLevelEffect> kFields[4] = {
        { "effect.strength", &EditorLevelEffect::strength, 0.0f, 4.0f, "%.2f" },
        { "effect.frequency", &EditorLevelEffect::frequency, 0.2f, 6.0f, "%.2f" },
        { "effect.speed", &EditorLevelEffect::speed, 0.0f, 5.0f, "%.2f" },
        { "effect.dispersion", &EditorLevelEffect::dispersion, 0.0f, 1.0f, "%.2f" },
    };
    return DrawMemberSliderTable(fx, base, kFields);
}

bool DrawSmokeLayerControls(EditorLevelEffect &fx, const EditorLevelEffect *base)
{
    EditorGuiSectionHeader("Volumetric Smoke Layer");
    const auto *baseSmoke = base ? &base->smoke : nullptr;
    bool edited = false;
    bool resetEn = false;
    const bool baseEn = baseSmoke ? baseSmoke->enabled : fx.smoke.enabled;
    edited |= EditorGuiCheckbox("effect.smoke_enabled", &fx.smoke.enabled,
                                { baseSmoke && fx.smoke.enabled != baseEn, true, nullptr, nullptr,
                                  &resetEn });
    if (resetEn && baseSmoke)
    {
        fx.smoke.enabled = baseEn;
    }
    if (!fx.smoke.enabled)
    {
        return edited;
    }

    bool resetCol = false;
    const bool colChanged = baseSmoke && !FxVec3Eq(fx.smoke.color, baseSmoke->color);
    edited |= EditorGuiColorHex("effect.smoke_color", fx.smoke.color,
                                { colChanged, true, nullptr, nullptr, &resetCol });
    if (resetCol && baseSmoke)
    {
        std::copy_n(baseSmoke->color, 3, fx.smoke.color);
        edited = true;
    }

    static constexpr MemberSliderRule<13, qray::fx::SmokeEmitterSpec> kSmokeRules[13] = {
        { "effect.smoke_alpha", &qray::fx::SmokeEmitterSpec::alpha, 0.0f, 2.0f, "%.2f" },
        { "effect.smoke_density", &qray::fx::SmokeEmitterSpec::density, 0.0f, 8.0f, "%.2f" },
        { "effect.smoke_spawn_rate", &qray::fx::SmokeEmitterSpec::spawnRate, 0.0f, 120.0f, "%.1f /s" },
        { "effect.smoke_size_start", &qray::fx::SmokeEmitterSpec::sizeStart, 0.02f, 4.0f, "%.2f m" },
        { "effect.smoke_size_end", &qray::fx::SmokeEmitterSpec::sizeEnd, 0.05f, 8.0f, "%.2f m" },
        { "effect.smoke_speed_min", &qray::fx::SmokeEmitterSpec::speedMin, 0.0f, 20.0f, "%.2f m/s" },
        { "effect.smoke_speed_max", &qray::fx::SmokeEmitterSpec::speedMax, 0.0f, 20.0f, "%.2f m/s" },
        { "effect.smoke_cone_angle", &qray::fx::SmokeEmitterSpec::coneHalfAngle, 0.0f, 3.14f, "%.2f rad" },
        { "effect.smoke_life_min", &qray::fx::SmokeEmitterSpec::lifetimeMin, 0.05f, 12.0f, "%.2f s" },
        { "effect.smoke_life_max", &qray::fx::SmokeEmitterSpec::lifetimeMax, 0.05f, 12.0f, "%.2f s" },
        { "effect.smoke_drag", &qray::fx::SmokeEmitterSpec::drag, 0.0f, 10.0f, "%.2f" },
        { "effect.smoke_buoyancy", &qray::fx::SmokeEmitterSpec::buoyancy, -10.0f, 10.0f, "%.2f" },
        { "effect.smoke_jitter", &qray::fx::SmokeEmitterSpec::originJitter, 0.0f, 2.0f, "%.2f m" },
    };
    edited |= DrawMemberSliderTable(fx.smoke, baseSmoke, kSmokeRules);
    if (ImGui::TreeNode("Noise & Look Styling"))
    {
        edited |= ImGui::InputFloat4("smoke_noise", fx.smoke.noise, "%.2f");
        edited |= ImGui::InputFloat4("smoke_look", fx.smoke.look, "%.2f");
        ImGui::TreePop();
    }
    return edited;
}

bool DrawGpuFlagToggles(qray::fx::GpuEmitterSpec &gpu, const qray::fx::GpuEmitterSpec *baseGpu)
{
    struct FlagSpec
    {
        const char *label;
        uint32_t    bit;
    };
    static constexpr FlagSpec kFlags[] = {
        { "effect.collide_world", QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT },
        { "effect.self_lit", QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT },
        { "effect.additive_blend", QR_GPU_PARTICLE_FLAG_ADDITIVE_BLEND_BIT },
        { "effect.rest_on_floor", QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT },
        { "effect.affected_by_media", QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT },
        { "effect.pop_on_liquid_exit", QR_GPU_PARTICLE_FLAG_POP_ON_LIQUID_EXIT_BIT },
    };
    bool edited = false;
    for (const FlagSpec &f : kFlags)
    {
        bool checked = (gpu.flags & f.bit) != 0u;
        const bool baseChecked = baseGpu ? ((baseGpu->flags & f.bit) != 0u) : checked;
        bool resetFlag = false;
        if (EditorGuiCheckbox(f.label, &checked,
                              { baseGpu && checked != baseChecked, true, nullptr, nullptr,
                                &resetFlag }))
        {
            gpu.flags = checked ? (gpu.flags | f.bit) : (gpu.flags & ~f.bit);
            edited = true;
        }
        if (resetFlag && baseGpu)
        {
            gpu.flags = baseChecked ? (gpu.flags | f.bit) : (gpu.flags & ~f.bit);
            edited = true;
        }
    }
    return edited;
}

bool DrawGpuCurlControls(qray::fx::GpuEmitterSpec &gpu, const qray::fx::GpuEmitterSpec *baseGpu)
{
    bool edited = false;
    bool resetCurl = false;
    const bool baseCurl = baseGpu ? baseGpu->curl : gpu.curl;
    edited |= EditorGuiCheckbox("effect.gpu_curl_noise", &gpu.curl,
                                { baseGpu && gpu.curl != baseCurl, true, nullptr, nullptr,
                                  &resetCurl });
    if (resetCurl && baseGpu)
    {
        gpu.curl = baseCurl;
    }
    if (!gpu.curl)
    {
        return edited;
    }

    static constexpr MemberSliderRule<5, qray::fx::GpuEmitterSpec> kCurlRules[5] = {
        { "effect.curl_intensity", &qray::fx::GpuEmitterSpec::curlIntensity, 0.0f, 20.0f, "%.2f" },
        { "effect.curl_max_speed", &qray::fx::GpuEmitterSpec::curlMaxSpeed, 0.0f, 25.0f, "%.2f m/s" },
        { "effect.curl_frequency", &qray::fx::GpuEmitterSpec::curlFrequency, 0.05f, 10.0f, "%.2f" },
        { "effect.curl_scroll_speed", &qray::fx::GpuEmitterSpec::curlScrollSpeed, 0.0f, 10.0f, "%.2f" },
        { "effect.curl_radius", &qray::fx::GpuEmitterSpec::curlRadius, 0.1f, 12.0f, "%.2f m" },
    };
    edited |= DrawMemberSliderTable(gpu, baseGpu, kCurlRules);
    return edited;
}

void SyncSharedVectorFieldFlag(EditorLevelEffect &fx, bool enabled)
{
    for (size_t li = 0; li < fx.GpuLayerCount(); ++li)
    {
        uint32_t &flags = fx.GpuLayerAt(li).flags;
        flags = enabled ? (flags | QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT)
                        : (flags & ~QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT);
    }
}

bool DrawSharedVectorFieldControls(EditorLevelEffect &fx, const EditorLevelEffect *base)
{
    EditorGuiSectionHeader("Vector Field",
                           "Shared curl-noise vector field affecting all particle layers in this emitter (1 GPU volume).");
    const auto *baseGpu = base ? &base->gpu : nullptr;
    const bool prevCurl = fx.gpu.curl;
    const bool edited = DrawGpuCurlControls(fx.gpu, baseGpu);
    if (fx.gpu.curl != prevCurl)
    {
        SyncSharedVectorFieldFlag(fx, fx.gpu.curl);
    }
    return edited;
}

void CopyGpuLayerBody(qray::fx::GpuEmitterSpec &dst, const qray::fx::GpuEmitterSpec &src)
{
    const bool keepCurl = dst.curl;
    const float keepInt = dst.curlIntensity;
    const float keepMax = dst.curlMaxSpeed;
    const float keepFreq = dst.curlFrequency;
    const float keepScroll = dst.curlScrollSpeed;
    const float keepRad = dst.curlRadius;
    const uint32_t keepVfBit = dst.flags & QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT;
    dst = src;
    dst.curl = keepCurl;
    dst.curlIntensity = keepInt;
    dst.curlMaxSpeed = keepMax;
    dst.curlFrequency = keepFreq;
    dst.curlScrollSpeed = keepScroll;
    dst.curlRadius = keepRad;
    dst.flags = (dst.flags & ~QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT) | keepVfBit;
}

qray::fx::GpuEmitterSpec MakeGpuLayerFromPreset(qray::fx::PresetId id)
{
    qray::fx::GpuEmitterSpec spec = qray::fx::FromGpuLayer(qray::fx::BuiltInPreset(id).gpu);
    spec.enabled = true;
    spec.curl = false;
    return spec;
}

void RemoveGpuLayerAt(EditorLevelEffect &fx, size_t idx)
{
    if (fx.GpuLayerCount() <= 1u || idx >= fx.GpuLayerCount())
    {
        return;
    }
    if (idx == 0u)
    {
        CopyGpuLayerBody(fx.gpu, fx.extraGpuLayers[0]);
        fx.extraGpuLayers.erase(fx.extraGpuLayers.begin());
    }
    else
    {
        fx.extraGpuLayers.erase(fx.extraGpuLayers.begin() + (idx - 1u));
    }
}

bool DrawGpuLayerRenderMode(qray::fx::GpuEmitterSpec &gpu, const qray::fx::GpuEmitterSpec *baseGpu)
{
    static constexpr const char *kModes[8] = {
        "Spark", "Billboard", "Retro Square", "Debris 3D", "Liquid", "Nail 3D", "Glow Orb", "Bubble",
    };
    int32_t mode = std::clamp(int32_t(gpu.renderMode), 0, 7);
    const int32_t baseMode = baseGpu ? std::clamp(int32_t(baseGpu->renderMode), 0, 7) : mode;
    bool resetMode = false;
    bool edited = false;
    if (EditorGuiCombo("effect.render_mode", &mode, kModes, 8,
                       { baseGpu && mode != baseMode, true, nullptr, nullptr, &resetMode }))
    {
        gpu.renderMode = uint32_t(mode);
        edited = true;
    }
    if (resetMode && baseGpu)
    {
        gpu.renderMode = baseGpu->renderMode;
        edited = true;
    }
    return edited;
}

bool DrawGpuLayerColors(qray::fx::GpuEmitterSpec &gpu, const qray::fx::GpuEmitterSpec *baseGpu)
{
    bool edited = false;
    bool resetC0 = false;
    edited |= EditorGuiColorHex("effect.color_start", gpu.colorStart,
                                { baseGpu && !FxVec4Eq(gpu.colorStart, baseGpu->colorStart),
                                  true, nullptr, nullptr, &resetC0 });
    if (resetC0 && baseGpu)
    {
        std::copy_n(baseGpu->colorStart, 4, gpu.colorStart);
        edited = true;
    }
    bool resetC1 = false;
    edited |= EditorGuiColorHex("effect.color_end", gpu.colorEnd,
                                { baseGpu && !FxVec4Eq(gpu.colorEnd, baseGpu->colorEnd), true,
                                  nullptr, nullptr, &resetC1 });
    if (resetC1 && baseGpu)
    {
        std::copy_n(baseGpu->colorEnd, 4, gpu.colorEnd);
        edited = true;
    }

    const EffectSliderSpec a0Spec = { "effect.alpha_start", 0.0f, 1.0f, "%.2f" };
    edited |= DrawEffectSliderWithReset(a0Spec, gpu.colorStart[3],
                                        baseGpu ? baseGpu->colorStart[3] : gpu.colorStart[3],
                                        baseGpu != nullptr);
    const EffectSliderSpec a1Spec = { "effect.alpha_end", 0.0f, 1.0f, "%.2f" };
    edited |= DrawEffectSliderWithReset(a1Spec, gpu.colorEnd[3],
                                        baseGpu ? baseGpu->colorEnd[3] : gpu.colorEnd[3],
                                        baseGpu != nullptr);
    return edited;
}

bool DrawSingleGpuLayerBody(qray::fx::GpuEmitterSpec &gpu, const qray::fx::GpuEmitterSpec *baseGpu)
{
    static constexpr qray::fx::PresetId kLayerPresetIds[] = {
        qray::fx::PresetId::None,         qray::fx::PresetId::MagicOrbs,
        qray::fx::PresetId::FireEmbers,   qray::fx::PresetId::SparksShower,
        qray::fx::PresetId::MagicMist,    qray::fx::PresetId::WaterBubbles,
        qray::fx::PresetId::SteamDroplets,
    };
    static constexpr const char *kLayerPresetLabels[] = {
        "Apply preset to this layer...", "Magic Orbs",    "Fire & Embers", "Sparks Shower",
        "Magic Mist",                    "Water Bubbles", "Steam & Droplets",
    };

    bool edited = false;
    bool resetEn = false;
    const bool baseEn = baseGpu ? baseGpu->enabled : gpu.enabled;
    edited |= EditorGuiCheckbox("effect.layer_enabled", &gpu.enabled,
                                { baseGpu && gpu.enabled != baseEn, true, nullptr, nullptr,
                                  &resetEn });
    if (resetEn && baseGpu)
    {
        gpu.enabled = baseEn;
        edited = true;
    }

    int32_t presetChoice = 0;
    if (EditorGuiCombo("effect.layer_preset", &presetChoice, kLayerPresetLabels, 7,
                       { false, true }) &&
        presetChoice > 0)
    {
        CopyGpuLayerBody(gpu, MakeGpuLayerFromPreset(kLayerPresetIds[std::clamp(presetChoice, 1, 6)]));
        edited = true;
    }

    if (!gpu.enabled)
    {
        ImGui::TextDisabled("Layer muted - enable layer_enabled above to edit.");
        return edited;
    }

    edited |= DrawGpuLayerRenderMode(gpu, baseGpu);
    edited |= DrawGpuLayerColors(gpu, baseGpu);

    static constexpr MemberSliderRule<17, qray::fx::GpuEmitterSpec> kGpuSliders[17] = {
        { "effect.gpu_spawn_rate", &qray::fx::GpuEmitterSpec::spawnRate, 0.0f, 500.0f, "%.1f /s" },
        { "effect.gpu_cone_angle", &qray::fx::GpuEmitterSpec::coneHalfAngle, 0.0f, 3.14f, "%.2f rad" },
        { "effect.gpu_jitter", &qray::fx::GpuEmitterSpec::originJitter, 0.0f, 2.0f, "%.2f m" },
        { "effect.gpu_speed_min", &qray::fx::GpuEmitterSpec::speedMin, 0.0f, 30.0f, "%.2f m/s" },
        { "effect.gpu_speed_max", &qray::fx::GpuEmitterSpec::speedMax, 0.0f, 30.0f, "%.2f m/s" },
        { "effect.size_start_min", &qray::fx::GpuEmitterSpec::sizeStartMin, 0.002f, 0.5f, "%.3f m" },
        { "effect.size_start_max", &qray::fx::GpuEmitterSpec::sizeStartMax, 0.002f, 0.5f, "%.3f m" },
        { "effect.size_end_scale", &qray::fx::GpuEmitterSpec::sizeEndScale, 0.0f, 4.0f, "%.2f" },
        { "effect.hdr_emission", &qray::fx::GpuEmitterSpec::emission, 0.0f, 50.0f, "%.2f" },
        { "effect.core_whiteness", &qray::fx::GpuEmitterSpec::coreWhiteness, 0.0f, 1.0f, "%.2f" },
        { "effect.velocity_stretch", &qray::fx::GpuEmitterSpec::velocityStretch, 0.0f, 0.5f, "%.3f" },
        { "effect.gpu_life_min", &qray::fx::GpuEmitterSpec::lifetimeMin, 0.02f, 12.0f, "%.2f s" },
        { "effect.gpu_life_max", &qray::fx::GpuEmitterSpec::lifetimeMax, 0.02f, 12.0f, "%.2f s" },
        { "effect.gravity_scale", &qray::fx::GpuEmitterSpec::gravityScale, -4.0f, 4.0f, "%.2f" },
        { "effect.gpu_drag", &qray::fx::GpuEmitterSpec::drag, 0.0f, 10.0f, "%.2f" },
        { "effect.restitution", &qray::fx::GpuEmitterSpec::restitution, 0.0f, 1.0f, "%.2f" },
        { "effect.friction", &qray::fx::GpuEmitterSpec::friction, 0.0f, 2.0f, "%.2f" },
    };
    edited |= DrawMemberSliderTable(gpu, baseGpu, kGpuSliders);
    edited |= DrawGpuFlagToggles(gpu, baseGpu);
    return edited;
}

void AppendSyncedGpuLayer(EditorLevelEffect &fx, qray::fx::GpuEmitterSpec layerSpec,
                          int32_t &forceOpenLayer)
{
    layerSpec.flags = fx.gpu.curl
        ? (layerSpec.flags | QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT)
        : (layerSpec.flags & ~QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT);
    fx.extraGpuLayers.push_back(layerSpec);
    forceOpenLayer = int32_t(fx.GpuLayerCount() - 1u);
}

void ActivateHeatShimmerLayer(EditorLevelEffect &fx, bool &mutedHeatLayer, bool &forceOpenHeatLayer)
{
    fx.heatHaze = true;
    fx.height = 0.0f;
    if (fx.radius <= 0.0f)
    {
        fx.radius = 0.75f;
    }
    if (fx.strength <= 0.0f)
    {
        fx.strength = 0.45f;
    }
    mutedHeatLayer = false;
    forceOpenHeatLayer = true;
}

bool DrawAddGpuLayerBar(EditorLevelEffect &fx, bool hasHeatLayer, int32_t &forceOpenLayer,
                        bool &mutedHeatLayer, bool &forceOpenHeatLayer)
{
    bool edited = false;
    const char *addBtns[3] = { "+ Add Layer", "+ Add Heat Shimmer", "+ Add From Preset..." };
    const bool addEn[3] = { fx.GpuLayerCount() < 16u, !hasHeatLayer,
                            fx.GpuLayerCount() < 16u || !hasHeatLayer };
    const int32_t addClick = EditorGuiButtonRow(addBtns, addEn, 3);
    if (addClick == 0)
    {
        const qray::fx::PresetId defPreset =
            (fx.gpu.renderMode == QR_GPU_PARTICLE_RENDER_GLOW_ORB) ? qray::fx::PresetId::FireEmbers
                                                                   : qray::fx::PresetId::MagicOrbs;
        AppendSyncedGpuLayer(fx, MakeGpuLayerFromPreset(defPreset), forceOpenLayer);
        edited = true;
    }
    else if (addClick == 1 && !hasHeatLayer)
    {
        ActivateHeatShimmerLayer(fx, mutedHeatLayer, forceOpenHeatLayer);
        edited = true;
    }
    else if (addClick == 2)
    {
        ImGui::OpenPopup("##AddGpuLayerPresetPopup");
    }

    if (ImGui::BeginPopup("##AddGpuLayerPresetPopup"))
    {
        static constexpr struct
        {
            const char *label;
            qray::fx::PresetId id;
        } kAddPresets[] = {
            { "Magic Orbs (Red Glowing Spheres)", qray::fx::PresetId::MagicOrbs },
            { "Fire & Embers", qray::fx::PresetId::FireEmbers },
            { "Sparks Shower", qray::fx::PresetId::SparksShower },
            { "Magic Mist Particles", qray::fx::PresetId::MagicMist },
            { "Water Bubbles", qray::fx::PresetId::WaterBubbles },
            { "Steam Droplets", qray::fx::PresetId::SteamDroplets },
        };
        if (fx.GpuLayerCount() < 16u)
        {
            for (const auto &p : kAddPresets)
            {
                if (ImGui::MenuItem(p.label))
                {
                    AppendSyncedGpuLayer(fx, MakeGpuLayerFromPreset(p.id), forceOpenLayer);
                    edited = true;
                }
            }
        }
        if (!hasHeatLayer)
        {
            if (fx.GpuLayerCount() < 16u)
            {
                ImGui::Separator();
            }
            if (ImGui::MenuItem("Heat Shimmer (Hot Air)"))
            {
                ActivateHeatShimmerLayer(fx, mutedHeatLayer, forceOpenHeatLayer);
                edited = true;
            }
        }
        ImGui::EndPopup();
    }
    return edited;
}

bool DrawGpuLayerCardActions(EditorLevelEffect &fx, qray::fx::GpuEmitterSpec &layer, size_t li,
                             int32_t &duplicateIdx, int32_t &deleteIdx)
{
    static qray::fx::GpuEmitterSpec s_layerClipboard;
    static bool s_hasLayerClipboard = false;

    const char *actBtns[4] = { "Duplicate", "Copy", "Paste", "Delete" };
    const bool actEn[4] = {
        fx.GpuLayerCount() < 16u,
        true,
        s_hasLayerClipboard,
        fx.GpuLayerCount() > 1u,
    };
    const int32_t act = EditorGuiButtonRow(actBtns, actEn, 4);
    if (act == 0)
    {
        duplicateIdx = int32_t(li);
    }
    else if (act == 1)
    {
        s_layerClipboard = layer;
        s_hasLayerClipboard = true;
    }
    else if (act == 2 && s_hasLayerClipboard)
    {
        CopyGpuLayerBody(layer, s_layerClipboard);
        return true;
    }
    else if (act == 3)
    {
        deleteIdx = int32_t(li);
    }
    return false;
}

bool DrawGpuLayerCard(EditorLevelEffect &fx, const EditorLevelEffect *base, size_t li,
                      int32_t &forceOpenLayer, int32_t &duplicateIdx, int32_t &deleteIdx)
{
    static constexpr const char *kModes[8] = {
        "Spark", "Billboard", "Retro Square", "Debris 3D", "Liquid", "Nail 3D", "Glow Orb", "Bubble",
    };
    qray::fx::GpuEmitterSpec &layer = fx.GpuLayerAt(li);
    const qray::fx::GpuEmitterSpec *baseLayer =
        (base && li < base->GpuLayerCount()) ? &base->GpuLayerAt(li) : nullptr;
    const int32_t mIdx = std::clamp(int32_t(layer.renderMode), 0, 7);

    ImGui::PushID(int(li) + 1000);
    if (forceOpenLayer == int32_t(li))
    {
        ImGui::SetNextItemOpen(true, ImGuiCond_Always);
        forceOpenLayer = -1;
    }
    char cardHeader[160] = {};
    std::snprintf(cardHeader, sizeof(cardHeader), "%sLayer %zu - %s (%.0f/s)###gpu_layer_card",
                  layer.enabled ? "" : "[OFF] ", li + 1u, kModes[mIdx], layer.spawnRate);

    const ImVec4 hdrTint(
        std::clamp(0.16f + 0.28f * layer.colorStart[0], 0.14f, 0.50f),
        std::clamp(0.18f + 0.28f * layer.colorStart[1], 0.16f, 0.50f),
        std::clamp(0.24f + 0.28f * layer.colorStart[2], 0.20f, 0.55f),
        layer.enabled ? 0.85f : 0.40f);
    ImGui::PushStyleColor(ImGuiCol_Header, hdrTint);
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered,
                          ImVec4(hdrTint.x + 0.08f, hdrTint.y + 0.08f, hdrTint.z + 0.08f, 0.95f));
    const ImGuiTreeNodeFlags flags =
        (li == 0u ? ImGuiTreeNodeFlags_DefaultOpen : ImGuiTreeNodeFlags_None);
    const bool open = ImGui::CollapsingHeader(cardHeader, flags);
    ImGui::PopStyleColor(2);

    bool edited = false;
    if (open)
    {
        const float indentPx = 8.0f * EditorGuiScale();
        ImGui::Indent(indentPx);
        edited |= DrawGpuLayerCardActions(fx, layer, li, duplicateIdx, deleteIdx);
        edited |= DrawSingleGpuLayerBody(layer, baseLayer);
        ImGui::Unindent(indentPx);
        ImGui::Spacing();
    }
    ImGui::PopID();
    return edited;
}

struct HeatShimmerClipboard
{
    float radius = 0.75f;
    float height = 0.0f;
    float strength = 0.45f;
    float frequency = 1.15f;
    float speed = 0.75f;
    float dispersion = 0.14f;
};

bool DrawHeatShimmerLayerActions(EditorLevelEffect &fx, bool &mutedHeatLayer, bool &outDeleted)
{
    static HeatShimmerClipboard s_heatClipboard;
    static bool s_hasHeatClipboard = false;

    const char *actBtns[3] = { "Copy", "Paste", "Delete" };
    const bool actEn[3] = { true, s_hasHeatClipboard, true };
    const int32_t act = EditorGuiButtonRow(actBtns, actEn, 3);
    if (act == 0)
    {
        s_heatClipboard = { fx.radius, fx.height, fx.strength,
                            fx.frequency, fx.speed, fx.dispersion };
        s_hasHeatClipboard = true;
    }
    else if (act == 1 && s_hasHeatClipboard)
    {
        fx.radius = s_heatClipboard.radius;
        fx.height = s_heatClipboard.height;
        fx.strength = s_heatClipboard.strength;
        fx.frequency = s_heatClipboard.frequency;
        fx.speed = s_heatClipboard.speed;
        fx.dispersion = s_heatClipboard.dispersion;
        return true;
    }
    else if (act == 2)
    {
        fx.heatHaze = false;
        mutedHeatLayer = false;
        outDeleted = true;
        return true;
    }
    return false;
}

bool DrawHeatShimmerLayerBody(EditorLevelEffect &fx, const EditorLevelEffect *base,
                              bool &mutedHeatLayer)
{
    bool edited = false;
    bool resetEn = false;
    const bool baseEn = base ? base->heatHaze : fx.heatHaze;
    const bool prevEn = fx.heatHaze;
    edited |= EditorGuiCheckbox("effect.heat_layer_enabled", &fx.heatHaze,
                                { base && fx.heatHaze != baseEn, true, nullptr, nullptr,
                                  &resetEn });
    if (resetEn && base)
    {
        fx.heatHaze = baseEn;
        edited = true;
    }
    if (fx.heatHaze != prevEn)
    {
        mutedHeatLayer = !fx.heatHaze;
    }

    if (!fx.heatHaze)
    {
        ImGui::TextDisabled("Layer muted - enable Layer Enabled above to edit.");
        return edited;
    }

    const float defRadius = base ? base->radius : 0.75f;
    const EffectSliderSpec radSpec = { "effect.radius", 0.1f, 10.0f, "%.2f m" };
    edited |= DrawEffectSliderWithReset(radSpec, fx.radius, defRadius, base != nullptr);

    const float resolvedHeight = qray::fx::ResolveLevelEffectHeatHeightMeters(fx);
    char heightFmt[48] = {};
    if (fx.height <= 0.0f)
    {
        std::snprintf(heightFmt, sizeof(heightFmt), "auto (%.2f m)", resolvedHeight);
    }
    else
    {
        std::snprintf(heightFmt, sizeof(heightFmt), "%%.2f m");
    }
    const float defHeight = base ? base->height : 0.0f;
    const EffectSliderSpec heightSpec = { "effect.heat_layer_height", 0.0f, 12.0f, heightFmt };
    if (DrawEffectSliderWithReset(heightSpec, fx.height, defHeight, base != nullptr))
    {
        if (fx.height > 0.0f && fx.height < 0.05f)
        {
            fx.height = 0.0f;
        }
        edited = true;
    }

    edited |= DrawEffectPhysicsSliders(fx, base);
    return edited;
}

bool DrawHeatShimmerLayerCard(EditorLevelEffect &fx, const EditorLevelEffect *base, size_t layerIdx,
                              bool &forceOpenHeatLayer, bool &mutedHeatLayer)
{
    ImGui::PushID("heat_shimmer_layer");
    if (forceOpenHeatLayer)
    {
        ImGui::SetNextItemOpen(true, ImGuiCond_Always);
        forceOpenHeatLayer = false;
    }

    const float resolvedH = qray::fx::ResolveLevelEffectHeatHeightMeters(fx);
    char cardHeader[192] = {};
    if (fx.height <= 0.0f)
    {
        std::snprintf(cardHeader, sizeof(cardHeader),
                      "%sLayer %zu - Heat Shimmer (r=%.2fm, auto %.2fm)###heat_shimmer_layer_card",
                      fx.heatHaze ? "" : "[OFF] ", layerIdx + 1u, fx.radius, resolvedH);
    }
    else
    {
        std::snprintf(cardHeader, sizeof(cardHeader),
                      "%sLayer %zu - Heat Shimmer (r=%.2fm, h=%.2fm)###heat_shimmer_layer_card",
                      fx.heatHaze ? "" : "[OFF] ", layerIdx + 1u, fx.radius, fx.height);
    }

    const ImVec4 hdrTint(0.16f, 0.34f, 0.42f, fx.heatHaze ? 0.85f : 0.40f);
    ImGui::PushStyleColor(ImGuiCol_Header, hdrTint);
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered,
                          ImVec4(hdrTint.x + 0.08f, hdrTint.y + 0.08f, hdrTint.z + 0.08f, 0.95f));
    const bool open = ImGui::CollapsingHeader(cardHeader, ImGuiTreeNodeFlags_None);
    ImGui::PopStyleColor(2);

    bool edited = false;
    if (open)
    {
        const float indentPx = 8.0f * EditorGuiScale();
        ImGui::Indent(indentPx);
        bool deleted = false;
        edited |= DrawHeatShimmerLayerActions(fx, mutedHeatLayer, deleted);
        if (!deleted)
        {
            edited |= DrawHeatShimmerLayerBody(fx, base, mutedHeatLayer);
        }
        ImGui::Unindent(indentPx);
        ImGui::Spacing();
    }
    ImGui::PopID();
    return edited;
}

bool DrawEffectLayerControls(EditorLevelEffect &fx, const EditorLevelEffect *base,
                             bool &mutedHeatLayer)
{
    static int32_t s_forceOpenLayer = -1;
    static bool s_forceOpenHeatLayer = false;

    const bool hasHeatLayer = fx.heatHaze || mutedHeatLayer;
    const size_t totalLayers = fx.GpuLayerCount() + (hasHeatLayer ? 1u : 0u);
    char hdrTitle[64] = {};
    std::snprintf(hdrTitle, sizeof(hdrTitle), "Layers (%zu)", totalLayers);
    EditorGuiSectionHeader(hdrTitle,
                           "Effect layers for this emitter (GPU particles and Heat Shimmer). Shared vector field controls live in the Vector Field section above.");
    bool edited =
        DrawAddGpuLayerBar(fx, hasHeatLayer, s_forceOpenLayer, mutedHeatLayer, s_forceOpenHeatLayer);

    int32_t deleteIdx = -1;
    int32_t duplicateIdx = -1;
    for (size_t li = 0; li < fx.GpuLayerCount(); ++li)
    {
        edited |= DrawGpuLayerCard(fx, base, li, s_forceOpenLayer, duplicateIdx, deleteIdx);
    }

    if (hasHeatLayer)
    {
        edited |= DrawHeatShimmerLayerCard(fx, base, fx.GpuLayerCount(), s_forceOpenHeatLayer,
                                           mutedHeatLayer);
    }

    if (duplicateIdx >= 0 && fx.GpuLayerCount() < 16u)
    {
        qray::fx::GpuEmitterSpec dup = fx.GpuLayerAt(size_t(duplicateIdx));
        dup.curl = false;
        AppendSyncedGpuLayer(fx, dup, s_forceOpenLayer);
        edited = true;
    }
    else if (deleteIdx >= 0 && fx.GpuLayerCount() > 1u)
    {
        RemoveGpuLayerAt(fx, size_t(deleteIdx));
        edited = true;
    }
    return edited;
}

bool DrawEffectBoolWithReset(const char *fieldId, bool &value, bool baseValue, bool hasBase)
{
    bool reset = false;
    bool edited = EditorGuiCheckbox(fieldId, &value,
                                    { hasBase && value != baseValue, true, nullptr, nullptr, &reset });
    if (reset && hasBase)
    {
        value = baseValue;
        edited = true;
    }
    return edited;
}

bool DrawSpritePresetControls(EditorLevelEffect &fx, const EditorLevelEffect *base)
{
    static constexpr qray::fx::PresetId kPresetIds[] = {
        qray::fx::PresetId::None,         qray::fx::PresetId::SteamJet,
        qray::fx::PresetId::SmokePlume,   qray::fx::PresetId::FireEmbers,
        qray::fx::PresetId::SparksShower, qray::fx::PresetId::WaterBubbles,
        qray::fx::PresetId::MagicMist,    qray::fx::PresetId::SteamDroplets,
        qray::fx::PresetId::MagicOrbs,
    };
    static constexpr const char *kPresetLabels[] = {
        "Custom",        "Steam Jet",     "Smoke Plume",      "Fire & Embers",
        "Sparks Shower", "Water Bubbles", "Magic Mist",       "Steam & Droplets",
        "Magic Orbs",
    };
    int32_t presetIdx = 0;
    for (int32_t k = 0; k < 9; k++)
    {
        if (kPresetIds[k] == fx.preset)
        {
            presetIdx = k;
            break;
        }
    }
    const int32_t basePreset = base ? int32_t(base->preset) : int32_t(fx.preset);
    bool resetPreset = false;
    bool edited = false;
    if (EditorGuiCombo("effect.preset", &presetIdx, kPresetLabels, 9,
                       { base && int32_t(fx.preset) != basePreset, true, nullptr, nullptr,
                         &resetPreset }))
    {
        qray::fx::ApplyPresetToLevelEffect(fx, kPresetIds[std::clamp(presetIdx, 0, 8)]);
        edited = true;
    }
    if (resetPreset && base)
    {
        fx.preset = base->preset;
        fx.smoke = base->smoke;
        fx.gpu = base->gpu;
        fx.extraGpuLayers = base->extraGpuLayers;
        edited = true;
    }
    return edited;
}

bool DrawSpriteSuppressionFields(EditorLevelEffect &fx, const EditorLevelEffect *base,
                                 bool &outOpenPicker)
{
    EditorGuiSectionHeader("Sprite Suppression", "Hide nearby map sprites inside suppress_radius.");
    bool edited = DrawEffectBoolWithReset("effect.hide_sprites", fx.hideSprites,
                                          base ? base->hideSprites : true, base != nullptr);
    edited |= DrawEffectBoolWithReset(
        "effect.sync_to_source", fx.syncToSource, base ? base->syncToSource : fx.syncToSource,
        base != nullptr);

    const EffectSliderSpec supSpec = { "effect.suppress_radius", 0.0f, 20.0f, "%.2f m" };
    edited |= DrawEffectSliderWithReset(supSpec, fx.suppressRadius,
                                        base ? base->suppressRadius : 1.5f, base != nullptr);

    char filterBuf[128] = {};
    std::snprintf(filterBuf, sizeof(filterBuf), "%s", fx.spriteFilter.c_str());
    const float scale = EditorGuiScale();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("sprite_filter");
    ImGui::SameLine(kEditorGuiLabelWidth * scale);
    ImGui::SetNextItemWidth(std::max(40.0f, ImGui::GetContentRegionAvail().x - 86.0f * scale));
    if (ImGui::InputTextWithHint("##sprite_filter", "any .spr in radius", filterBuf, sizeof(filterBuf)))
    {
        fx.spriteFilter = filterBuf;
        edited = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Pick .spr"))
    {
        outOpenPicker = true;
    }

    edited |= DrawEffectBoolWithReset("effect.keep_sprite_light", fx.keepSpriteLight,
                                      base ? base->keepSpriteLight : true, base != nullptr);
    return edited;
}

ImU32 EffectWireframeColor(const EditorLevelEffect &fx, bool activeVolumesTab, bool isSel,
                          bool isHov, bool isPeer)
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
    if (isPeer)
    {
        return IM_COL32(96, 176, 255, 235);
    }
    return fx.enabled ? IM_COL32(255, 148, 48, 210) : IM_COL32(128, 128, 128, 130);
}

void DrawEffectWireframe(ImDrawList *draw, const EditorCameraBasis &cam, const EditorLevelEffect &fx,
                         bool activeVolumesTab, bool isSel, bool isHov, bool isPeer)
{
    const bool sel = activeVolumesTab && isSel;
    const bool hov = activeVolumesTab && isHov;
    const bool peer = activeVolumesTab && isPeer;
    const ImU32 color = EffectWireframeColor(fx, activeVolumesTab, sel, hov, peer);
    float thick = 1.2f;
    if (activeVolumesTab)
    {
        thick = (sel || hov || peer) ? 2.4f : 1.75f;
    }

    if (fx.shape == EditorEffectShape::HeatCylinder)
    {
        DrawWireHeatCylinder(draw, cam, fx, color, thick);
    }
    else if (fx.shape == EditorEffectShape::SpriteEmitter)
    {
        DrawWireSpriteEmitter(draw, cam, fx, sel, color, thick);
    }
    else
    {
        DrawWireHeatBox(draw, cam, fx, color, thick);
    }
}

const char *EffectsTabResetTooltip(int32_t tab)
{
    switch (static_cast<EditorEffectsTab>(tab))
    {
    case EditorEffectsTab::Volumes:
        return "Reset selected or all heat-haze volumes to baseline";
    case EditorEffectsTab::Entities:
        return "Reset entity/event effect bindings to session baseline";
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
    if (shape == EditorEffectShape::SpriteEmitter)
    {
        fx = qray::fx::MakeDefaultSpriteEmitter(qray::fx::PresetId::SteamJet);
        fx.name = MakeUniqueEffectName(m_levelEffects, "fx_emitter");
    }
    else if (shape == EditorEffectShape::HeatBox)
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
    m_runtime.particlesDirty = true;
    PrintMessage(("effects: added " + m_levelEffects.back().name).c_str(), this);
}

int32_t EditorApp::CreateOrSelectReplacementEffect(const EditorSpriteMarker &marker)
{
    const std::vector<int32_t> owner = AssignSpriteMarkerEmitters(m_scene.spriteMarkers, m_levelEffects);
    const EditorSpriteMarker *first = m_scene.spriteMarkers.data();
    if (&marker >= first && &marker < first + m_scene.spriteMarkers.size())
    {
        const int32_t own = owner[size_t(&marker - first)];
        if (own >= 0)
        {
            m_selectedEffect = own;
            m_effectsTab = static_cast<int32_t>(EditorEffectsTab::Volumes);
            return m_selectedEffect;
        }
    }

    m_levelEffects.push_back(MakeSpriteMarkerEmitter(marker, m_levelEffects));
    m_selectedEffect = int32_t(m_levelEffects.size() - 1);
    m_effectsTab = static_cast<int32_t>(EditorEffectsTab::Volumes);
    m_levelTouched = true;
    m_runtime.particlesDirty = true;
    PrintMessage(("effects: replaced " + m_levelEffects.back().name).c_str(), this);
    return m_selectedEffect;
}

int32_t EditorApp::PickMapSpriteMarker(const float rayOrigin[3], const float rayDir[3],
                                         float &outDistance) const
{
    if (!m_showMapFxMarkers || m_scene.spriteMarkers.empty())
    {
        return -1;
    }
    int32_t best = -1;
    float bestDist = 1e30f;
    const float r2 = kSpriteMarkerPickRadiusUnits * kSpriteMarkerPickRadiusUnits;
    for (size_t i = 0; i < m_scene.spriteMarkers.size(); i++)
    {
        const float *c = m_scene.spriteMarkers[i].origin;
        const float oc[3] = { c[0] - rayOrigin[0], c[1] - rayOrigin[1], c[2] - rayOrigin[2] };
        const float proj = oc[0] * rayDir[0] + oc[1] * rayDir[1] + oc[2] * rayDir[2];
        if (proj <= 0.0f || proj >= bestDist)
        {
            continue;
        }
        const float d2 = (oc[0] * oc[0] + oc[1] * oc[1] + oc[2] * oc[2]) - proj * proj;
        if (d2 <= r2)
        {
            best = int32_t(i);
            bestDist = proj;
        }
    }
    outDistance = best >= 0 ? bestDist : 0.0f;
    return best;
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
    m_runtime.particlesDirty = true;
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
    m_runtime.particlesDirty = true;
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
    m_mutedHeatShimmerEffect = -1;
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
    m_runtime.particlesDirty = true;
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
    FocusCameraAtPoint(m_cameraPosition, m_cameraYaw, m_cameraPitch, pivot);
}

void EditorApp::GenerateLavaEffectsInEditor()
{
    m_levelEffects = GenerateLavaHeatEffectsFromScene(m_scene);
    m_selectedEffect = m_levelEffects.empty() ? -1 : 0;
    m_mutedHeatShimmerEffect = -1;
    m_hoverEffect = -1;
    m_hoverEffectGizmoAxis = -1;
    m_levelTouched = true;
    m_runtime.particlesDirty = true;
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
    if (ImGui::Button("Place FX Emitter"))
    {
        m_effectPlaceShape = EditorEffectShape::SpriteEmitter;
        m_effectPlacing = true;
        SetCursorMode(false);
    }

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
    ImGui::SameLine();
    if (ImGui::Button("Focus"))
    {
        FocusSelectedEffect();
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    if (ImGui::Button("Generate from Lava"))
    {
        GenerateLavaEffectsInEditor();
    }
    if (ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("Scan the level for lava pools and build rectangular heat-haze zones above them.");
    }
    if (!m_scene.spriteMarkers.empty())
    {
        ImGui::Checkbox("Show Map FX Markers", &m_showMapFxMarkers);
    }
}

void EditorApp::DrawEffectsVolumeList()
{
    static constexpr const char *kFxStatus[3] = { "Status: All", "Enabled", "Disabled [off]" };
    ImGui::SetNextItemWidth(160.0f * EditorGuiScale());
    ImGui::Combo("##EffectsStatusFilter", &m_effectsStatusFilter, kFxStatus, 3);

    const float listHeight = std::min(168.0f * EditorGuiScale(),
                                      std::max(72.0f * EditorGuiScale(),
                                               float(m_levelEffects.size()) * 24.0f * EditorGuiScale()));
    if (ImGui::BeginChild("##EffectVolumeList", ImVec2(0.0f, listHeight), ImGuiChildFlags_Borders))
    {
        for (size_t i = 0; i < m_levelEffects.size(); i++)
        {
            const EditorLevelEffect &fx = m_levelEffects[i];
            if (m_effectsStatusFilter == 1 && !fx.enabled)
            {
                continue;
            }
            if (m_effectsStatusFilter == 2 && fx.enabled)
            {
                continue;
            }
            const char *tag = "[Box]";
            if (fx.shape == EditorEffectShape::HeatCylinder)
            {
                tag = "[Cyl]";
            }
            else if (fx.shape == EditorEffectShape::SpriteEmitter)
            {
                tag = "[FX]";
            }
            std::string label = std::string(tag) + " " +
                                (fx.name.empty() ? ("effect #" + std::to_string(i + 1)) : fx.name);
            if (!fx.enabled)
            {
                label += " [off]";
            }
            if (IsEffectGroupPeer(i))
            {
                label += " [group]";
            }
            const bool selected = (m_selectedEffect == int32_t(i));
            if (ImGui::Selectable((label + "##fx_" + std::to_string(i)).c_str(), selected))
            {
                m_selectedEffect = int32_t(i);
            }
            if (!fx.group.empty() && ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("group: %s", fx.group.c_str());
            }
        }
    }
    ImGui::EndChild();
}

void EditorApp::DrawMapSpriteMarkersPanel()
{
    if (m_scene.spriteMarkers.empty())
    {
        return;
    }
    const std::string header =
        "Map Sprite / FX Entities (" + std::to_string(m_scene.spriteMarkers.size()) + ")";
    if (!ImGui::CollapsingHeader(header.c_str()))
    {
        return;
    }

    const float listH = std::min(168.0f * EditorGuiScale(),
                                 std::max(64.0f * EditorGuiScale(),
                                          float(m_scene.spriteMarkers.size()) * 26.0f * EditorGuiScale()));
    const std::vector<int32_t> owner = AssignSpriteMarkerEmitters(m_scene.spriteMarkers, m_levelEffects);
    if (ImGui::BeginChild("##MapFxMarkersList", ImVec2(0.0f, listH), ImGuiChildFlags_Borders))
    {
        for (size_t i = 0; i < m_scene.spriteMarkers.size(); i++)
        {
            const EditorSpriteMarker &m = m_scene.spriteMarkers[i];
            const bool covered = owner[i] >= 0;
            const std::string detail =
                !m.spriteModel.empty() ? FxBasename(m.spriteModel) : m.className;
            const std::string rowLabel =
                std::string(covered ? "[FX OK] " : "[Map] ") + detail + " (" + m.className + ")";
            ImGui::PushID(int(i));
            ImGui::AlignTextToFramePadding();
            if (ImGui::SmallButton("Focus"))
            {
                FocusCameraAtPoint(m_cameraPosition, m_cameraYaw, m_cameraPitch, m.origin);
            }
            ImGui::SameLine();
            if (ImGui::SmallButton(covered ? "Select" : "Replace"))
            {
                CreateOrSelectReplacementEffect(m);
            }
            ImGui::SameLine();
            ImGui::TextUnformatted(rowLabel.c_str());
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
}

void EditorApp::DrawSpriteFilterPopup(EditorLevelEffect &fx)
{
    if (!ImGui::BeginPopup("##SpriteFilterPicker"))
    {
        return;
    }
    ImGui::TextUnformatted("Select .spr asset filter");
    ImGui::InputTextWithHint("##spr_search", "Filter .spr...", m_spriteFilterSearch,
                             sizeof(m_spriteFilterSearch));
    ImGui::SameLine();
    if (ImGui::Button("Clear Filter"))
    {
        fx.spriteFilter.clear();
        m_levelTouched = true;
        ImGui::CloseCurrentPopup();
    }
    ImGui::Separator();

    std::vector<EditorAssetCatalogEntry> entries;
    m_assets.ListFilesWithPrefixAndExtension("", ".spr", entries);
    std::vector<std::string> files;
    files.reserve(entries.size() + m_scene.spriteMarkers.size());
    for (const EditorAssetCatalogEntry &entry : entries)
    {
        if (!entry.path.empty() &&
            std::find(files.begin(), files.end(), entry.path) == files.end())
        {
            files.push_back(entry.path);
        }
    }
    for (const EditorSpriteMarker &m : m_scene.spriteMarkers)
    {
        if (!m.spriteModel.empty() &&
            std::find(files.begin(), files.end(), m.spriteModel) == files.end())
        {
            files.push_back(m.spriteModel);
        }
    }
    std::sort(files.begin(), files.end());

    const std::string needle = FxLower(m_spriteFilterSearch);
    const float h = 180.0f * EditorGuiScale();
    if (ImGui::BeginChild("##SprPickerList", ImVec2(280.0f * EditorGuiScale(), h),
                          ImGuiChildFlags_Borders))
    {
        for (const std::string &path : files)
        {
            if (!needle.empty() && FxLower(path).find(needle) == std::string::npos)
            {
                continue;
            }
            const bool isCur = FxLower(fx.spriteFilter) == FxLower(path);
            if (ImGui::Selectable(path.c_str(), isCur))
            {
                fx.spriteFilter = path;
                m_levelTouched = true;
                ImGui::CloseCurrentPopup();
            }
        }
    }
    ImGui::EndChild();
    ImGui::EndPopup();
}

void EditorApp::DrawSpriteEmitterInspector(EditorLevelEffect &fx, const EditorLevelEffect *base)
{
    bool edited = DrawSpritePresetControls(fx, base);
    edited |= DrawEffectOriginRow(fx, base);
    edited |= DrawEffectDirectionRow(fx, base);
    const EffectSliderSpec scaleSpec = { "effect.size_scale", 0.1f, 4.0f, "%.2f" };
    edited |= DrawEffectSliderWithReset(scaleSpec, fx.sizeScale, base ? base->sizeScale : 1.0f,
                                        base != nullptr);

    bool openSpritePicker = false;
    edited |= DrawSpriteSuppressionFields(fx, base, openSpritePicker);
    if (openSpritePicker)
    {
        ImGui::OpenPopup("##SpriteFilterPicker");
    }
    DrawSpriteFilterPopup(fx);

    edited |= DrawSharedVectorFieldControls(fx, base);
    edited |= DrawSmokeLayerControls(fx, base);
    bool mutedHeatLayer = (m_mutedHeatShimmerEffect == m_selectedEffect) && !fx.heatHaze;
    edited |= DrawEffectLayerControls(fx, base, mutedHeatLayer);
    if (mutedHeatLayer)
    {
        m_mutedHeatShimmerEffect = m_selectedEffect;
    }
    else if (m_mutedHeatShimmerEffect == m_selectedEffect)
    {
        m_mutedHeatShimmerEffect = -1;
    }

    if (edited)
    {
        m_levelTouched = true;
        m_runtime.particlesDirty = true;
    }
}

void EditorApp::DrawSelectedEffectInspector()
{
    const size_t selIndex = size_t(m_selectedEffect);
    EditorLevelEffect &fx = m_levelEffects[selIndex];
    const EditorLevelEffect *base =
        BaselineEffectAt(m_selectedEffect, m_levelEffects, m_baselineEffects);

    EditorGuiSectionHeader("Selected Effect");
    // The row may paste settings onto the selection (and its group); the snapshot below is taken
    // after it, so the paste is not propagated a second time as an edit.
    DrawEffectGroupAndClipboardRow(fx);
    const EditorLevelEffect before = fx;

    const bool baseEn = base != nullptr ? base->enabled : true;
    bool resetEn = false;
    bool edited = EditorGuiCheckbox("effect.enabled", &fx.enabled,
                                    { base != nullptr && fx.enabled != baseEn, true, nullptr,
                                      nullptr, &resetEn });
    if (resetEn)
    {
        fx.enabled = baseEn;
    }

    edited |= DrawEffectNameRow(fx, base);
    if (fx.shape == EditorEffectShape::SpriteEmitter)
    {
        edited |= DrawEffectGroupRow(fx, base, m_levelEffects);
    }
    edited |= DrawEffectShapeRow(fx, base);

    if (fx.shape == EditorEffectShape::SpriteEmitter)
    {
        DrawSpriteEmitterInspector(fx, base);
    }
    else
    {
        edited |= DrawEffectOriginRow(fx, base);
        edited |= (fx.shape == EditorEffectShape::HeatBox) ? DrawHeatBoxDimensions(fx, base)
                                                           : DrawHeatCylinderDimensions(fx, base);
        edited |= DrawEffectPhysicsSliders(fx, base);
        DrawEffectPresetButtons(fx);
    }

    if (edited || !(fx == before))
    {
        m_levelTouched = true;
        m_runtime.particlesDirty = true;
    }
    if (m_effectGroupEdit && !(fx == before))
    {
        PropagateEffectGroupEdit(selIndex, before);
    }
}

bool EditorApp::IsEffectGroupPeer(size_t index) const
{
    if (!m_effectGroupEdit || m_selectedEffect < 0 ||
        size_t(m_selectedEffect) >= m_levelEffects.size() || index >= m_levelEffects.size() ||
        index == size_t(m_selectedEffect))
    {
        return false;
    }
    return qray::fx::LevelEffectsShareGroup(
        m_levelEffects[size_t(m_selectedEffect)], m_levelEffects[index],
        static_cast<qray::fx::LevelEffectGroupMode>(std::clamp(m_effectGroupMode, 0, 3)));
}

size_t EditorApp::CountEffectGroupPeers(int32_t index) const
{
    if (index < 0 || size_t(index) >= m_levelEffects.size())
    {
        return 0;
    }
    const auto mode = static_cast<qray::fx::LevelEffectGroupMode>(std::clamp(m_effectGroupMode, 0, 3));
    size_t count = 0;
    for (const EditorLevelEffect &other : m_levelEffects)
    {
        count += qray::fx::LevelEffectsShareGroup(m_levelEffects[size_t(index)], other, mode) ? 1u : 0u;
    }
    return count;
}

void EditorApp::PropagateEffectGroupEdit(size_t index, const EditorLevelEffect &before)
{
    if (index >= m_levelEffects.size())
    {
        return;
    }
    const qray::fx::LevelEffectFieldDelta delta =
        qray::fx::ComputeLevelEffectDelta(before, m_levelEffects[index]);
    if (delta.empty())
    {
        return; // only per-instance fields (name, group, position, direction, sprite filter) changed
    }
    // Peers are matched against the settings before the edit, so editing the field that defines
    // the group (the preset) still carries the whole group along.
    const auto mode = static_cast<qray::fx::LevelEffectGroupMode>(std::clamp(m_effectGroupMode, 0, 3));
    for (size_t i = 0; i < m_levelEffects.size(); i++)
    {
        if (i != index && qray::fx::LevelEffectsShareGroup(before, m_levelEffects[i], mode))
        {
            qray::fx::ApplyLevelEffectDelta(m_levelEffects[i], delta);
        }
    }
}

void EditorApp::CopySelectedEffectSettings()
{
    if (m_selectedEffect < 0 || size_t(m_selectedEffect) >= m_levelEffects.size())
    {
        return;
    }
    m_effectSettingsClipboard = m_levelEffects[size_t(m_selectedEffect)];
    m_hasEffectSettingsClipboard = true;
    Notify("copied effect settings from " + m_effectSettingsClipboard.name);
}

void EditorApp::PasteEffectSettingsToSelection()
{
    if (!m_hasEffectSettingsClipboard || m_selectedEffect < 0 ||
        size_t(m_selectedEffect) >= m_levelEffects.size())
    {
        return;
    }
    const size_t sel = size_t(m_selectedEffect);
    const EditorLevelEffect selectedBefore = m_levelEffects[sel];
    const auto mode = static_cast<qray::fx::LevelEffectGroupMode>(std::clamp(m_effectGroupMode, 0, 3));
    size_t pasted = 0;
    for (size_t i = 0; i < m_levelEffects.size(); i++)
    {
        const bool target =
            i == sel || (m_effectGroupEdit &&
                         qray::fx::LevelEffectsShareGroup(selectedBefore, m_levelEffects[i], mode));
        if (target)
        {
            qray::fx::CopyLevelEffectSettings(m_levelEffects[i], m_effectSettingsClipboard);
            pasted++;
        }
    }
    m_levelTouched = true;
    m_runtime.particlesDirty = true;
    Notify("pasted effect settings onto " + std::to_string(pasted) +
           (pasted == 1 ? " effect" : " effects"));
}

void EditorApp::DrawEffectGroupAndClipboardRow(EditorLevelEffect &fx)
{
    EditorGuiCheckbox("effect.group_edit", &m_effectGroupEdit, { false, true });
    if (m_effectGroupEdit)
    {
        if (fx.shape == EditorEffectShape::SpriteEmitter)
        {
            static constexpr const char *kModes[] = {
                "same group", "same sprite", "same preset", "all FX emitters"
            };
            EditorGuiCombo("effect.group_by", &m_effectGroupMode, kModes, 4, { false, true });
        }
        const size_t peerCount = CountEffectGroupPeers(m_selectedEffect);
        if (fx.shape == EditorEffectShape::SpriteEmitter && m_effectGroupMode == 0)
        {
            const std::string gKey = qray::fx::LevelEffectGroupKey(fx);
            if (gKey.empty())
            {
                ImGui::TextDisabled("ungrouped - editing only this effect (set group below)");
            }
            else
            {
                ImGui::TextDisabled("editing %zu effect(s) in '%s' (highlighted blue)",
                                    peerCount, gKey.c_str());
            }
        }
        else
        {
            ImGui::TextDisabled("editing %zu effect(s) of this group (highlighted blue)",
                                peerCount);
        }
    }

    if (ImGui::Button("Copy Settings"))
    {
        CopySelectedEffectSettings();
    }
    if (ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("Copy all settings of this effect (Ctrl+Shift+C).");
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!m_hasEffectSettingsClipboard);
    if (ImGui::Button(m_effectGroupEdit ? "Paste Settings to Group" : "Paste Settings"))
    {
        PasteEffectSettingsToSelection();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    {
        ImGui::SetTooltip("Paste the copied settings (Ctrl+Shift+V). Name, position, direction, "
                          "sprite filter and enabled state are kept.%s",
                          m_hasEffectSettingsClipboard
                              ? ("\nfrom: " + m_effectSettingsClipboard.name).c_str()
                              : "");
    }
    ImGui::EndDisabled();
}

void EditorApp::DrawEffectsVolumesTab()
{
    const bool hasSel = m_selectedEffect >= 0 && size_t(m_selectedEffect) < m_levelEffects.size();
    DrawEffectsVolumeToolbar(hasSel);

    EditorGuiSectionHeader("Level Effects", "Saved per level in qray.lights.yaml (effects:).");
    DrawMapSpriteMarkersPanel();

    if (m_levelEffects.empty())
    {
        ImGui::TextDisabled("No level effects yet. Place a Heat Box/Cylinder, FX Emitter, or replace a map sprite above.");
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
        m_mutedHeatShimmerEffect = -1;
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
        m_runtime.particlesDirty = true;
        ClearDirtyFlagIfClean();
        break;
    case EditorEffectsTab::Entities:
        FinishEntityFxGizmoDrag(false);
        ResetActiveEntityFx();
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
        FinishEntityFxGizmoDrag(false);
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
    case EditorEffectsTab::Entities:
        DrawEffectsEntityFxTab();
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

    const EditorLevelEffect &fx = m_levelEffects[size_t(m_selectedEffect)];
    if (fx.shape == EditorEffectShape::SpriteEmitter)
    {
        m_effectTransformGizmo.Draw(draw, CameraBasis(), BuildSpriteEmitterGizmoPose(fx),
                                    SpriteEmitterGizmoConfig());
        return;
    }

    static constexpr ImU32 kAxisColors[3] = {
        IM_COL32(255, 64, 64, 255),
        IM_COL32(64, 255, 64, 255),
        IM_COL32(64, 128, 255, 255),
    };
    float origin[3] = {};
    EffectPivotUnits(fx, origin);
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
    const bool showMarkersTab =
        activeVolumesTab || m_effectsTab == static_cast<int32_t>(EditorEffectsTab::Emitters);
    if (showMarkersTab && m_showMapFxMarkers)
    {
        DrawMapSpriteMarkersViewport(draw, cam, m_scene.spriteMarkers, m_levelEffects);
    }

    for (size_t i = 0; i < m_levelEffects.size(); i++)
    {
        DrawEffectWireframe(draw, cam, m_levelEffects[i], activeVolumesTab,
                            m_selectedEffect == int32_t(i), m_hoverEffect == int32_t(i),
                            IsEffectGroupPeer(i));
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
    if (hitIdx >= 0)
    {
        m_selectedEffect = hitIdx;
        m_effectsTab = static_cast<int32_t>(EditorEffectsTab::Volumes);
        SetCursorMode(true);
        return;
    }

    float markerDist = 0.0f;
    const int32_t markerIdx = PickMapSpriteMarker(m_cameraPosition, direction, markerDist);
    if (markerIdx >= 0)
    {
        CreateOrSelectReplacementEffect(m_scene.spriteMarkers[size_t(markerIdx)]);
        SetCursorMode(true);
        return;
    }
    m_selectedEffect = -1;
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
        const EditorLevelEffect &fx = m_levelEffects[size_t(m_selectedEffect)];
        if (m_effectGizmoDragging)
        {
            m_hoverEffectGizmoAxis = m_effectGizmoAxis;
            return;
        }
        if (fx.shape == EditorEffectShape::SpriteEmitter)
        {
            m_effectTransformGizmo.UpdateHover(CameraBasis(), BuildSpriteEmitterGizmoPose(fx),
                                               SpriteEmitterGizmoConfig(), m_ui.MouseX(),
                                               m_ui.MouseY(), false);
            if (m_effectTransformGizmo.HoverPart() != EditorGizmoPart::None)
            {
                m_hoverEffectGizmoAxis = m_effectTransformGizmo.HoverAxis();
                return;
            }
        }
        else
        {
            m_effectTransformGizmo.ClearHover();
            float dirUnused[2] = {};
            float ppuUnused = 0.0f;
            m_hoverEffectGizmoAxis = HitTestEffectGizmoAxis(
                m_ui.MouseX(), m_ui.MouseY(), dirUnused, ppuUnused);
            if (m_hoverEffectGizmoAxis >= 0)
            {
                return;
            }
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
    if (m_selectedEffect < 0 || size_t(m_selectedEffect) >= m_levelEffects.size())
    {
        return false;
    }
    EditorLevelEffect &fx = m_levelEffects[size_t(m_selectedEffect)];
    if (fx.shape == EditorEffectShape::SpriteEmitter)
    {
        std::copy_n(fx.direction, 3, m_effectGizmoStartDir);
        NormalizeDirOrUp(m_effectGizmoStartDir);
        if (!m_effectTransformGizmo.BeginDrag(CameraBasis(), BuildSpriteEmitterGizmoPose(fx),
                                              SpriteEmitterGizmoConfig(), cursorX, cursorY,
                                              m_effectGizmoStartDir))
        {
            return false;
        }
        m_effectGizmoDragging = true;
        m_effectGizmoAxis = m_effectTransformGizmo.DragAxis();
        std::copy_n(fx.origin, 3, m_effectGizmoOrigin);
        return true;
    }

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
    std::copy_n(fx.origin, 3, m_effectGizmoOrigin);
    return true;
}

void EditorApp::UpdateEffectGizmoDrag(float cursorX, float cursorY)
{
    if (!m_effectGizmoDragging || m_selectedEffect < 0 ||
        size_t(m_selectedEffect) >= m_levelEffects.size())
    {
        return;
    }

    EditorLevelEffect &fx = m_levelEffects[size_t(m_selectedEffect)];
    if (fx.shape == EditorEffectShape::SpriteEmitter && m_effectTransformGizmo.IsDragging())
    {
        if (m_effectTransformGizmo.IsDraggingRotation())
        {
            float newDir[3] = {};
            if (m_effectTransformGizmo.ComputeDragDirectionWorld(CameraBasis().forward, cursorX,
                                                                 cursorY, newDir))
            {
                std::copy_n(newDir, 3, fx.direction);
            }
        }
        else
        {
            float delta[3] = {};
            if (m_effectTransformGizmo.ComputeDragTranslationWorld(cursorX, cursorY, delta))
            {
                for (int axis = 0; axis < 3; axis++)
                {
                    fx.origin[axis] = m_effectGizmoOrigin[axis] + delta[axis];
                }
            }
        }
        m_runtime.particlesDirty = true;
        return;
    }

    if (!(m_effectGizmoPixelsPerUnit > 0.0f))
    {
        return;
    }
    const float travelled = (cursorX - m_effectGizmoStart[0]) * m_effectGizmoDirection[0] +
                            (cursorY - m_effectGizmoStart[1]) * m_effectGizmoDirection[1];
    const float delta = std::round(travelled / m_effectGizmoPixelsPerUnit);
    float dir[3] = {};
    EffectAxisVector(m_effectGizmoAxis, dir);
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
    const bool wasTransformGizmo = m_effectTransformGizmo.IsDragging();
    if (wasTransformGizmo)
    {
        m_effectTransformGizmo.EndDrag();
    }
    if (!kept && m_selectedEffect >= 0 && size_t(m_selectedEffect) < m_levelEffects.size())
    {
        EditorLevelEffect &fx = m_levelEffects[size_t(m_selectedEffect)];
        std::copy_n(m_effectGizmoOrigin, 3, fx.origin);
        if (wasTransformGizmo)
        {
            std::copy_n(m_effectGizmoStartDir, 3, fx.direction);
        }
    }
    else if (kept)
    {
        m_levelTouched = true;
        m_runtime.particlesDirty = true;
    }
}
