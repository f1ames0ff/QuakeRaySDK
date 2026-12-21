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
#include "EditorParticles.h"
#include "EditorSession.h"
#include "EditorSpatial.h"
#include "EditorViewport.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>

struct EditorParticleBridge
{
    struct GizmoContext
    {
        EditorSceneRuntime &runtime;
        int32_t &selectedEmitter;
        int32_t &selectedField;
        int32_t effectsTab;
        bool hasPick;
        float *pickPoint;
        float *pickNormal;
        EditorApp::ParticleGizmoState &gizmo;
    };

    struct UiContext
    {
        EditorSceneRuntime &runtime;
        const EditorRenderSettings &baselineSettings;
        QrInstance instance = nullptr;
        const float *cameraPos = nullptr;
        float viewForward[3] = {};
        bool hasPick = false;
        const float *pickPoint = nullptr;
        const float *pickNormal = nullptr;
        EditorApp::ParticleGizmoState &gizmo;
        bool &previewLightStyles;
        std::vector<EditorEffectPresetDef> &effectPresets;
        std::vector<EditorEffectBindingDef> &globalBindings;
        std::function<void()> saveEffects;
        std::function<void()> saveLevel;
        std::function<void()> markLevelDirty;
        std::function<void()> markEffectsDirty;
        const std::vector<EditorSpriteMarker> &spriteMarkers;
        bool &showMapFxMarkers;
        std::function<void(const float[3])> focusPoint;
    };

    static GizmoContext MakeGizmoContext(EditorApp &app)
    {
        return GizmoContext{
            app.m_runtime,   app.m_selectedParticleEmitter, app.m_selectedVectorField,
            app.m_effectsTab, app.m_hasPickPoint,            app.m_pickPoint,
            app.m_pickNormal, app.m_particleGizmo,
        };
    }

    static UiContext MakeUiContext(EditorApp &app)
    {
        float side[3] = {};
        float up[3] = {};
        float fwd[3] = {};
        app.ViewBasis(side, up, fwd);
        UiContext ctx{
            app.m_runtime,       app.m_baselineSettings, app.m_instance,
            app.m_cameraPosition, {},                    app.m_hasPickPoint,
            app.m_pickPoint,     app.m_pickNormal,       app.m_particleGizmo,
            app.m_previewLightStyles,
            app.m_effectPresets,
            app.m_globalEffectBindings,
            [&app]() { app.SaveEffectsSession(); },
            [&app]() { app.SaveLevelLightsSession(); },
            [&app]() { app.m_levelTouched = true; app.m_sessionDirty = true; },
            [&app]() { app.m_effectsTouched = true; app.m_sessionDirty = true; },
            app.m_scene.spriteMarkers,
            app.m_showMapFxMarkers,
            [&app](const float pt[3]) {
                app.m_cameraPosition[0] = pt[0] - 128.0f;
                app.m_cameraPosition[1] = pt[1] - 128.0f;
                app.m_cameraPosition[2] = pt[2] + 96.0f;
                const float dx = pt[0] - app.m_cameraPosition[0];
                const float dy = pt[1] - app.m_cameraPosition[1];
                const float dz = pt[2] - app.m_cameraPosition[2];
                const float horiz = std::hypot(dx, dy);
                if (horiz > 1e-4f || std::fabs(dz) > 1e-4f)
                {
                    app.m_cameraYaw = std::atan2(dy, dx);
                    app.m_cameraPitch = std::clamp(std::atan2(dz, std::max(horiz, 1e-4f)), -1.45f, 1.45f);
                }
            },
        };
        std::copy_n(fwd, 3, ctx.viewForward);
        return ctx;
    }
};

namespace
{

using ParticleGizmoContext = EditorParticleBridge::GizmoContext;
using ParticleUiContext = EditorParticleBridge::UiContext;

constexpr float kGizmoDegToRad = 3.14159265358979323846f / 180.0f;

constexpr int kBoxEdgeIndices[12][2] = {
    { 0, 1 }, { 2, 3 }, { 4, 5 }, { 6, 7 },
    { 0, 2 }, { 1, 3 }, { 4, 6 }, { 5, 7 },
    { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 },
};

void EmitWorldSegment(ImDrawList *drawList, const EditorCameraBasis &cam, const float a[3],
                      const float b[3], ImU32 color, float thickness)
{
    float seg[4] = {};
    if (ProjectClippedEdge(cam, a, b, seg))
    {
        drawList->AddLine(ImVec2(seg[0], seg[1]), ImVec2(seg[2], seg[3]), color, thickness);
    }
}

void BuildOrthonormalFrame(const float dirIn[3], float outFwd[3], float outRight[3], float outUp[3])
{
    const float lenSq = dirIn[0] * dirIn[0] + dirIn[1] * dirIn[1] + dirIn[2] * dirIn[2];
    const float invLen = lenSq > 1e-8f ? (1.0f / std::sqrt(lenSq)) : 1.0f;
    outFwd[0] = lenSq > 1e-8f ? dirIn[0] * invLen : 0.0f;
    outFwd[1] = lenSq > 1e-8f ? dirIn[1] * invLen : 0.0f;
    outFwd[2] = lenSq > 1e-8f ? dirIn[2] * invLen : 1.0f;

    const float ref[3] = {
        std::abs(outFwd[2]) < 0.9f ? 0.0f : 1.0f,
        0.0f,
        std::abs(outFwd[2]) < 0.9f ? 1.0f : 0.0f,
    };
    outRight[0] = outFwd[1] * ref[2] - outFwd[2] * ref[1];
    outRight[1] = outFwd[2] * ref[0] - outFwd[0] * ref[2];
    outRight[2] = outFwd[0] * ref[1] - outFwd[1] * ref[0];
    const float rLen = std::sqrt(outRight[0] * outRight[0] + outRight[1] * outRight[1] + outRight[2] * outRight[2]);
    if (rLen > 1e-6f)
    {
        outRight[0] /= rLen;
        outRight[1] /= rLen;
        outRight[2] /= rLen;
    }
    outUp[0] = outRight[1] * outFwd[2] - outRight[2] * outFwd[1];
    outUp[1] = outRight[2] * outFwd[0] - outRight[0] * outFwd[2];
    outUp[2] = outRight[0] * outFwd[1] - outRight[1] * outFwd[0];
}

void DrawEmitterGizmo(ImDrawList *drawList, const EditorCameraBasis &cam,
                      const EditorParticleEmitterDef &em, bool selected)
{
    const ImU32 color = selected ? IM_COL32(255, 200, 72, 240)
                                 : (em.enabled ? IM_COL32(255, 130, 56, 170) : IM_COL32(140, 140, 140, 110));
    const float thick = selected ? 2.2f : 1.4f;
    const float cross = 8.0f;
    for (int axis = 0; axis < 3; axis++)
    {
        float a[3] = { em.origin[0], em.origin[1], em.origin[2] };
        float b[3] = { em.origin[0], em.origin[1], em.origin[2] };
        a[axis] -= cross;
        b[axis] += cross;
        EmitWorldSegment(drawList, cam, a, b, color, thick);
    }

    float fwd[3] = {}, right[3] = {}, up[3] = {};
    BuildOrthonormalFrame(em.direction, fwd, right, up);
    const float len = 36.0f;
    const float rad = len * std::tan(std::clamp(em.coneHalfAngleDeg, 2.0f, 80.0f) * kGizmoDegToRad);
    const float tip[3] = {
        em.origin[0] + fwd[0] * len,
        em.origin[1] + fwd[1] * len,
        em.origin[2] + fwd[2] * len,
    };
    EmitWorldSegment(drawList, cam, em.origin, tip, color, thick);

    for (int i = 0; i < 4; i++)
    {
        const float angle = float(i) * (3.14159265f * 0.5f);
        const float c = std::cos(angle) * rad;
        const float s = std::sin(angle) * rad;
        const float rim[3] = {
            tip[0] + right[0] * c + up[0] * s,
            tip[1] + right[1] * c + up[1] * s,
            tip[2] + right[2] * c + up[2] * s,
        };
        EmitWorldSegment(drawList, cam, em.origin, rim, color, 1.3f);
    }

    if (em.spawnBoxHalfExtents[0] > 0.0f || em.spawnBoxHalfExtents[1] > 0.0f ||
        em.spawnBoxHalfExtents[2] > 0.0f)
    {
        const float boxMin[3] = {
            em.origin[0] - em.spawnBoxHalfExtents[0],
            em.origin[1] - em.spawnBoxHalfExtents[1],
            em.origin[2] - em.spawnBoxHalfExtents[2],
        };
        const float boxMax[3] = {
            em.origin[0] + em.spawnBoxHalfExtents[0],
            em.origin[1] + em.spawnBoxHalfExtents[1],
            em.origin[2] + em.spawnBoxHalfExtents[2],
        };
        const ImU32 boxCol = selected ? IM_COL32(120, 220, 255, 210) : IM_COL32(90, 175, 225, 115);
        EmitClippedAabbOutline(drawList, cam, boxMin, boxMax, boxCol, selected ? 1.6f : 1.1f);
    }
}

void DrawVectorFieldGizmo(ImDrawList *drawList, const EditorCameraBasis &cam,
                          const EditorVectorFieldDef &vf, bool selected)
{
    const ImU32 color = selected ? IM_COL32(90, 235, 255, 235)
                                 : (vf.enabled ? IM_COL32(64, 180, 230, 165) : IM_COL32(130, 130, 140, 100));
    const float thick = selected ? 2.1f : 1.3f;

    float corners[8][3] = {};
    ComputeEditorVectorFieldBoxCorners(vf, corners);
    for (int e = 0; e < 12; e++)
    {
        EmitWorldSegment(drawList, cam, corners[kBoxEdgeIndices[e][0]], corners[kBoxEdgeIndices[e][1]],
                         color, thick);
    }

    float flowAxis[3] = {};
    ComputeEditorVectorFieldFlowAxis(vf, flowAxis);
    const float arrowLen = 40.0f;
    const float endPt[3] = {
        vf.center[0] + flowAxis[0] * arrowLen,
        vf.center[1] + flowAxis[1] * arrowLen,
        vf.center[2] + flowAxis[2] * arrowLen,
    };
    EmitWorldSegment(drawList, cam, vf.center, endPt, IM_COL32(180, 255, 160, 230), thick + 0.4f);
}

constexpr int kGizmoRingSegs = 36;
constexpr float kGizmoGrabRadiusPx = 11.0f;
constexpr float kGizmoPickRadiusPx = 14.0f;

struct ParticleGizmoBasis
{
    bool valid = false;
    EditorApp::ParticleGizmoTarget target = EditorApp::ParticleGizmoTarget::None;
    std::string label;
    float center[3] = {};
    float rotAxes[3][3] = {};
    float ringRadius = 32.0f;
    float arrowLen = 40.0f;
};

struct ParticleGizmoHit
{
    EditorApp::ParticleGizmoHandle handle = EditorApp::ParticleGizmoHandle::None;
    int32_t axis = -1;
    float scoreDist = 1e30f;
    float tangent[2] = {};
    float pixelsPerUnit = 1.0f;
    float worldAxis[3] = {};
};

bool ProjectCamPoint(const EditorCameraBasis &cam, const float pt[3], float &outX, float &outY)
{
    const float rel[3] = {
        pt[0] - cam.origin[0],
        pt[1] - cam.origin[1],
        pt[2] - cam.origin[2],
    };
    const float depth = rel[0] * cam.forward[0] + rel[1] * cam.forward[1] + rel[2] * cam.forward[2];
    if (depth <= 1e-2f || cam.viewportWidth <= 0.0f || cam.viewportHeight <= 0.0f)
    {
        return false;
    }
    const float hx = rel[0] * cam.right[0] + rel[1] * cam.right[1] + rel[2] * cam.right[2];
    const float hy = rel[0] * cam.up[0] + rel[1] * cam.up[1] + rel[2] * cam.up[2];
    const float ndcX = hx / (depth * cam.tanHalfFovX);
    const float ndcY = hy / (depth * cam.tanHalfFovY);
    outX = (ndcX * 0.5f + 0.5f) * cam.viewportWidth;
    outY = (1.0f - (ndcY * 0.5f + 0.5f)) * cam.viewportHeight;
    return true;
}

float DistPointToSegment2D(float px, float py, const float seg[4])
{
    const float dx = seg[2] - seg[0];
    const float dy = seg[3] - seg[1];
    const float lenSq = dx * dx + dy * dy;
    const float t = lenSq > 1e-6f
                        ? std::clamp(((px - seg[0]) * dx + (py - seg[1]) * dy) / lenSq, 0.0f, 1.0f)
                        : 0.0f;
    const float qx = seg[0] + t * dx;
    const float qy = seg[1] + t * dy;
    return std::hypot(px - qx, py - qy);
}

ImU32 GizmoAxisColor(int axis, uint8_t alpha, bool active)
{
    if (active)
    {
        return IM_COL32(255, 232, 64, alpha);
    }
    if (axis == 0)
    {
        return IM_COL32(255, 78, 78, alpha);
    }
    if (axis == 1)
    {
        return IM_COL32(72, 242, 96, alpha);
    }
    return IM_COL32(80, 158, 255, alpha);
}

void ClampParticleSelections(ParticleGizmoContext &ctx)
{
    const int32_t emCount = static_cast<int32_t>(ctx.runtime.particleEmitters.size());
    const int32_t vfCount = static_cast<int32_t>(ctx.runtime.vectorFields.size());
    ctx.selectedEmitter = std::clamp(ctx.selectedEmitter, emCount > 0 ? 0 : -1, emCount - 1);
    ctx.selectedField = std::clamp(ctx.selectedField, vfCount > 0 ? 0 : -1, vfCount - 1);
}

EditorApp::ParticleGizmoTarget ResolveTabDefaultTarget(const ParticleGizmoContext &ctx,
                                                       bool emValid, bool vfValid)
{
    if (ctx.effectsTab == static_cast<int32_t>(EditorEffectsTab::Emitters))
    {
        return emValid ? EditorApp::ParticleGizmoTarget::Emitter
                       : (vfValid ? EditorApp::ParticleGizmoTarget::VectorField
                                  : EditorApp::ParticleGizmoTarget::None);
    }
    if (ctx.effectsTab == static_cast<int32_t>(EditorEffectsTab::Fields))
    {
        return vfValid ? EditorApp::ParticleGizmoTarget::VectorField
                       : (emValid ? EditorApp::ParticleGizmoTarget::Emitter
                                  : EditorApp::ParticleGizmoTarget::None);
    }
    if (ctx.effectsTab != static_cast<int32_t>(EditorEffectsTab::Bursts))
    {
        return EditorApp::ParticleGizmoTarget::None;
    }
    if (ctx.hasPick)
    {
        return EditorApp::ParticleGizmoTarget::BurstAim;
    }
    if (vfValid)
    {
        return EditorApp::ParticleGizmoTarget::VectorField;
    }
    return emValid ? EditorApp::ParticleGizmoTarget::Emitter
                   : EditorApp::ParticleGizmoTarget::None;
}

void SyncActiveParticleGizmoTarget(ParticleGizmoContext &ctx)
{
    ClampParticleSelections(ctx);
    if (!IsEditorEffectsParticleTab(ctx.effectsTab))
    {
        ctx.gizmo.activeTarget = EditorApp::ParticleGizmoTarget::None;
        return;
    }
    if (ctx.gizmo.dragging)
    {
        return;
    }

    const int32_t emCount = static_cast<int32_t>(ctx.runtime.particleEmitters.size());
    const int32_t vfCount = static_cast<int32_t>(ctx.runtime.vectorFields.size());
    const bool emValid = ctx.selectedEmitter >= 0 && ctx.selectedEmitter < emCount;
    const bool vfValid = ctx.selectedField >= 0 && ctx.selectedField < vfCount;

    if (ctx.effectsTab == static_cast<int32_t>(EditorEffectsTab::Bursts))
    {
        const bool keepEm = ctx.gizmo.activeTarget == EditorApp::ParticleGizmoTarget::Emitter && emValid;
        const bool keepVf = ctx.gizmo.activeTarget == EditorApp::ParticleGizmoTarget::VectorField && vfValid;
        const bool keepAim = ctx.gizmo.activeTarget == EditorApp::ParticleGizmoTarget::BurstAim && ctx.hasPick;
        if (keepEm || keepVf || keepAim)
        {
            return;
        }
    }
    ctx.gizmo.activeTarget = ResolveTabDefaultTarget(ctx, emValid, vfValid);
}

void AssignIdentityAxes(float outAxes[3][3])
{
    for (int r = 0; r < 3; r++)
    {
        for (int c = 0; c < 3; c++)
        {
            outAxes[r][c] = (r == c) ? 1.0f : 0.0f;
        }
    }
}

ParticleGizmoBasis BuildParticleGizmoBasis(ParticleGizmoContext &ctx, const EditorCameraBasis &cam)
{
    SyncActiveParticleGizmoTarget(ctx);
    ParticleGizmoBasis basis;
    AssignIdentityAxes(basis.rotAxes);
    basis.target = ctx.gizmo.activeTarget;

    if (basis.target == EditorApp::ParticleGizmoTarget::Emitter && ctx.selectedEmitter >= 0 &&
        size_t(ctx.selectedEmitter) < ctx.runtime.particleEmitters.size())
    {
        const EditorParticleEmitterDef &em = ctx.runtime.particleEmitters[size_t(ctx.selectedEmitter)];
        std::copy_n(em.origin, 3, basis.center);
        basis.label = "Emitter: " + em.name;
        basis.valid = true;
    }
    else if (basis.target == EditorApp::ParticleGizmoTarget::VectorField && ctx.selectedField >= 0 &&
             size_t(ctx.selectedField) < ctx.runtime.vectorFields.size())
    {
        const EditorVectorFieldDef &vf = ctx.runtime.vectorFields[size_t(ctx.selectedField)];
        std::copy_n(vf.center, 3, basis.center);
        float rot[3][3] = {};
        BuildEditorEulerRotation3x3(vf.anglesDeg, rot);
        for (int ax = 0; ax < 3; ax++)
        {
            basis.rotAxes[ax][0] = rot[0][ax];
            basis.rotAxes[ax][1] = rot[1][ax];
            basis.rotAxes[ax][2] = rot[2][ax];
        }
        basis.label = "Field: " + vf.name;
        basis.valid = true;
    }
    else if (basis.target == EditorApp::ParticleGizmoTarget::BurstAim && ctx.hasPick &&
             ctx.pickPoint != nullptr)
    {
        std::copy_n(ctx.pickPoint, 3, basis.center);
        basis.label = "Burst Aim";
        basis.valid = true;
    }

    if (basis.valid)
    {
        const float rel[3] = {
            basis.center[0] - cam.origin[0],
            basis.center[1] - cam.origin[1],
            basis.center[2] - cam.origin[2],
        };
        const float depth =
            std::max(1.0f, rel[0] * cam.forward[0] + rel[1] * cam.forward[1] + rel[2] * cam.forward[2]);
        basis.ringRadius = std::clamp(depth * 0.16f, 16.0f, 115.0f);
        basis.arrowLen = basis.ringRadius * 1.24f;
    }
    return basis;
}

void ComputeRingSegmentPoints(const ParticleGizmoBasis &basis, const float u[3], const float v[3],
                              int segIdx, float outP0[3], float outP1[3], float outMidDir[3])
{
    const float step = (2.0f * 3.14159265f) / float(kGizmoRingSegs);
    const float a0 = step * float(segIdx);
    const float a1 = step * float(segIdx + 1);
    const float aMid = 0.5f * (a0 + a1);
    const float c0 = std::cos(a0), s0 = std::sin(a0);
    const float c1 = std::cos(a1), s1 = std::sin(a1);
    for (int k = 0; k < 3; k++)
    {
        outP0[k] = basis.center[k] + basis.ringRadius * (c0 * u[k] + s0 * v[k]);
        outP1[k] = basis.center[k] + basis.ringRadius * (c1 * u[k] + s1 * v[k]);
        outMidDir[k] = std::cos(aMid) * u[k] + std::sin(aMid) * v[k];
    }
}

bool IsRingFrontFacing(const EditorCameraBasis &cam, const float center[3], const float midDir[3])
{
    const float toCam[3] = {
        cam.origin[0] - center[0],
        cam.origin[1] - center[1],
        cam.origin[2] - center[2],
    };
    return (midDir[0] * toCam[0] + midDir[1] * toCam[1] + midDir[2] * toCam[2]) >= -0.05f;
}

void DrawParticleRotationRing(ImDrawList *drawList, const EditorCameraBasis &cam,
                              const ParticleGizmoBasis &basis, int axis, bool highlighted)
{
    float dummy[3] = {}, u[3] = {}, v[3] = {};
    BuildOrthonormalFrame(basis.rotAxes[axis], dummy, u, v);

    for (int s = 0; s < kGizmoRingSegs; s++)
    {
        float p0[3] = {}, p1[3] = {}, midDir[3] = {};
        ComputeRingSegmentPoints(basis, u, v, s, p0, p1, midDir);
        const bool front = IsRingFrontFacing(cam, basis.center, midDir);
        const ImU32 col = GizmoAxisColor(axis, front ? 240u : 68u, highlighted);
        const float thick = highlighted ? (front ? 3.8f : 2.0f) : (front ? 2.6f : 1.3f);

        float seg[4] = {};
        if (ProjectClippedEdge(cam, p0, p1, seg))
        {
            if (highlighted && front)
            {
                drawList->AddLine(ImVec2(seg[0], seg[1]), ImVec2(seg[2], seg[3]),
                                  IM_COL32(0, 0, 0, 180), thick + 2.0f);
            }
            drawList->AddLine(ImVec2(seg[0], seg[1]), ImVec2(seg[2], seg[3]), col, thick);
        }
    }
}

void DrawParticleMoveArrow(ImDrawList *drawList, const EditorCameraBasis &cam,
                           const ParticleGizmoBasis &basis, int axis, bool highlighted)
{
    const float axisVec[3] = {
        axis == 0 ? 1.0f : 0.0f,
        axis == 1 ? 1.0f : 0.0f,
        axis == 2 ? 1.0f : 0.0f,
    };
    const float tip[3] = {
        basis.center[0] + axisVec[0] * basis.arrowLen,
        basis.center[1] + axisVec[1] * basis.arrowLen,
        basis.center[2] + axisVec[2] * basis.arrowLen,
    };
    const ImU32 col = GizmoAxisColor(axis, 245u, highlighted);
    const float thick = highlighted ? 3.8f : 2.6f;

    float seg[4] = {};
    if (ProjectClippedEdge(cam, basis.center, tip, seg))
    {
        drawList->AddLine(ImVec2(seg[0], seg[1]), ImVec2(seg[2], seg[3]),
                          IM_COL32(0, 0, 0, 170), thick + 2.0f);
        drawList->AddLine(ImVec2(seg[0], seg[1]), ImVec2(seg[2], seg[3]), col, thick);
    }

    float dummy[3] = {}, sideA[3] = {}, sideB[3] = {};
    BuildOrthonormalFrame(axisVec, dummy, sideA, sideB);
    const float headLen = basis.arrowLen * 0.16f;
    const float headRad = basis.arrowLen * 0.06f;
    for (int side = -1; side <= 1; side += 2)
    {
        const float wing[3] = {
            tip[0] - axisVec[0] * headLen + sideA[0] * (float(side) * headRad),
            tip[1] - axisVec[1] * headLen + sideA[1] * (float(side) * headRad),
            tip[2] - axisVec[2] * headLen + sideA[2] * (float(side) * headRad),
        };
        EmitWorldSegment(drawList, cam, tip, wing, col, thick);
    }
}

void DrawBadgeCircle(ImDrawList *drawList, const EditorCameraBasis &cam,
                     const float pos[3], bool active, ImU32 baseCol)
{
    float sx = 0.0f, sy = 0.0f;
    if (ProjectCamPoint(cam, pos, sx, sy))
    {
        const ImU32 activeCol = IM_COL32(255, 228, 96, 245);
        drawList->AddCircleFilled(ImVec2(sx, sy), active ? 5.5f : 4.2f, active ? activeCol : baseCol);
        drawList->AddCircle(ImVec2(sx, sy), active ? 6.5f : 5.0f, IM_COL32(15, 18, 24, 220), 0, 1.5f);
    }
}

void DrawParticleSelectableBadges(ImDrawList *drawList, const EditorCameraBasis &cam,
                                  const ParticleGizmoContext &ctx)
{
    for (size_t i = 0; i < ctx.runtime.particleEmitters.size(); i++)
    {
        const bool active =
            ctx.gizmo.activeTarget == EditorApp::ParticleGizmoTarget::Emitter &&
            int32_t(i) == ctx.selectedEmitter;
        DrawBadgeCircle(drawList, cam, ctx.runtime.particleEmitters[i].origin, active,
                        IM_COL32(255, 145, 64, 210));
    }
    for (size_t i = 0; i < ctx.runtime.vectorFields.size(); i++)
    {
        const bool active =
            ctx.gizmo.activeTarget == EditorApp::ParticleGizmoTarget::VectorField &&
            int32_t(i) == ctx.selectedField;
        DrawBadgeCircle(drawList, cam, ctx.runtime.vectorFields[i].center, active,
                        IM_COL32(80, 220, 255, 215));
    }
    if (ctx.gizmo.activeTarget == EditorApp::ParticleGizmoTarget::BurstAim && ctx.hasPick &&
        ctx.pickPoint != nullptr && ctx.pickNormal != nullptr)
    {
        const float tip[3] = {
            ctx.pickPoint[0] + ctx.pickNormal[0] * 44.0f,
            ctx.pickPoint[1] + ctx.pickNormal[1] * 44.0f,
            ctx.pickPoint[2] + ctx.pickNormal[2] * 44.0f,
        };
        EmitWorldSegment(drawList, cam, ctx.pickPoint, tip, IM_COL32(255, 225, 72, 245), 2.6f);
    }
}

void DrawParticleGizmoManipulator(ImDrawList *drawList, const EditorCameraBasis &cam,
                                  const ParticleGizmoBasis &basis,
                                  const EditorApp::ParticleGizmoState &gizmo)
{
    if (!basis.valid)
    {
        return;
    }
    const EditorApp::ParticleGizmoHandle activeHandle =
        gizmo.dragging ? gizmo.dragHandle : gizmo.hoverHandle;
    const int32_t activeAxis = gizmo.dragging ? gizmo.dragAxis : gizmo.hoverAxis;

    if (gizmo.tool != EditorApp::ParticleGizmoTool::TranslateOnly)
    {
        for (int ax = 0; ax < 3; ax++)
        {
            const bool hi = (activeHandle == EditorApp::ParticleGizmoHandle::RotateRing) && (activeAxis == ax);
            DrawParticleRotationRing(drawList, cam, basis, ax, hi);
        }
    }
    if (gizmo.tool != EditorApp::ParticleGizmoTool::RotateOnly)
    {
        for (int ax = 0; ax < 3; ax++)
        {
            const bool hi = (activeHandle == EditorApp::ParticleGizmoHandle::MoveAxis) && (activeAxis == ax);
            DrawParticleMoveArrow(drawList, cam, basis, ax, hi);
        }
    }
}

void HitTestRingAxis(const EditorCameraBasis &cam, const ParticleGizmoBasis &basis,
                     int axis, ImVec2 cursor, ParticleGizmoHit &best)
{
    float dummy[3] = {}, u[3] = {}, v[3] = {};
    BuildOrthonormalFrame(basis.rotAxes[axis], dummy, u, v);

    for (int s = 0; s < kGizmoRingSegs; s++)
    {
        float p0[3] = {}, p1[3] = {}, midDir[3] = {};
        ComputeRingSegmentPoints(basis, u, v, s, p0, p1, midDir);
        float seg[4] = {};
        if (!ProjectClippedEdge(cam, p0, p1, seg))
        {
            continue;
        }
        const float d = DistPointToSegment2D(cursor.x, cursor.y, seg);
        const bool front = IsRingFrontFacing(cam, basis.center, midDir);
        const float scored = d + (front ? 0.0f : 3.0f);
        if (d > kGizmoGrabRadiusPx || scored >= best.scoreDist)
        {
            continue;
        }

        const float offset[3] = {
            basis.ringRadius * midDir[0],
            basis.ringRadius * midDir[1],
            basis.ringRadius * midDir[2],
        };
        float nextOffset[3] = {};
        RotateEditorVectorAroundAxis(offset, basis.rotAxes[axis], 2.0f, nextOffset);
        const float hitPt[3] = { basis.center[0] + offset[0], basis.center[1] + offset[1], basis.center[2] + offset[2] };
        const float stepPt[3] = { basis.center[0] + nextOffset[0] * basis.ringRadius,
                                  basis.center[1] + nextOffset[1] * basis.ringRadius,
                                  basis.center[2] + nextOffset[2] * basis.ringRadius };
        float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
        if (!ProjectCamPoint(cam, hitPt, x0, y0) || !ProjectCamPoint(cam, stepPt, x1, y1))
        {
            continue;
        }
        const float tLen = std::hypot(x1 - x0, y1 - y0);
        best.handle = EditorApp::ParticleGizmoHandle::RotateRing;
        best.axis = axis;
        best.scoreDist = scored;
        best.tangent[0] = tLen > 1e-4f ? (x1 - x0) / tLen : 1.0f;
        best.tangent[1] = tLen > 1e-4f ? (y1 - y0) / tLen : 0.0f;
        std::copy_n(basis.rotAxes[axis], 3, best.worldAxis);
    }
}

void HitTestMoveArrows(const EditorCameraBasis &cam, const ParticleGizmoBasis &basis,
                       ImVec2 cursor, ParticleGizmoHit &best)
{
    for (int ax = 0; ax < 3; ax++)
    {
        const float axisVec[3] = {
            ax == 0 ? 1.0f : 0.0f,
            ax == 1 ? 1.0f : 0.0f,
            ax == 2 ? 1.0f : 0.0f,
        };
        const float tip[3] = {
            basis.center[0] + axisVec[0] * basis.arrowLen,
            basis.center[1] + axisVec[1] * basis.arrowLen,
            basis.center[2] + axisVec[2] * basis.arrowLen,
        };
        float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
        if (!ProjectCamPoint(cam, basis.center, x0, y0) || !ProjectCamPoint(cam, tip, x1, y1))
        {
            continue;
        }
        const float seg[4] = { x0, y0, x1, y1 };
        const float d = DistPointToSegment2D(cursor.x, cursor.y, seg);
        const float len = std::hypot(x1 - x0, y1 - y0);
        if (d <= kGizmoGrabRadiusPx && len >= 8.0f && d < best.scoreDist)
        {
            best.handle = EditorApp::ParticleGizmoHandle::MoveAxis;
            best.axis = ax;
            best.scoreDist = d;
            best.tangent[0] = (x1 - x0) / len;
            best.tangent[1] = (y1 - y0) / len;
            best.pixelsPerUnit = len / basis.arrowLen;
            std::copy_n(axisVec, 3, best.worldAxis);
        }
    }
}

ParticleGizmoHit HitTestParticleGizmo(const EditorCameraBasis &cam, const ParticleGizmoBasis &basis,
                                      const EditorApp::ParticleGizmoState &gizmo, ImVec2 cursor)
{
    ParticleGizmoHit best;
    if (!basis.valid)
    {
        return best;
    }
    if (gizmo.tool != EditorApp::ParticleGizmoTool::RotateOnly)
    {
        HitTestMoveArrows(cam, basis, cursor, best);
    }
    if (gizmo.tool != EditorApp::ParticleGizmoTool::TranslateOnly)
    {
        for (int ax = 0; ax < 3; ax++)
        {
            HitTestRingAxis(cam, basis, ax, cursor, best);
        }
    }
    return best;
}

void BackupOrRestoreGizmoTarget(ParticleGizmoContext &ctx, bool restore)
{
    auto &g = ctx.gizmo;
    if (g.activeTarget == EditorApp::ParticleGizmoTarget::Emitter && ctx.selectedEmitter >= 0 &&
        size_t(ctx.selectedEmitter) < ctx.runtime.particleEmitters.size())
    {
        EditorParticleEmitterDef &em = ctx.runtime.particleEmitters[size_t(ctx.selectedEmitter)];
        if (restore)
        {
            std::copy_n(g.backupPos, 3, em.origin);
            std::copy_n(g.backupDir, 3, em.direction);
            em.cluster = ResolveEditorLightCluster(ctx.runtime.scene, em.origin);
            ctx.runtime.particlesDirty = true;
        }
        else
        {
            std::copy_n(em.origin, 3, g.backupPos);
            std::copy_n(em.direction, 3, g.backupDir);
        }
        return;
    }
    if (g.activeTarget == EditorApp::ParticleGizmoTarget::VectorField && ctx.selectedField >= 0 &&
        size_t(ctx.selectedField) < ctx.runtime.vectorFields.size())
    {
        EditorVectorFieldDef &vf = ctx.runtime.vectorFields[size_t(ctx.selectedField)];
        if (restore)
        {
            std::copy_n(g.backupPos, 3, vf.center);
            std::copy_n(g.backupAnglesDeg, 3, vf.anglesDeg);
            ctx.runtime.particlesDirty = true;
        }
        else
        {
            std::copy_n(vf.center, 3, g.backupPos);
            std::copy_n(vf.anglesDeg, 3, g.backupAnglesDeg);
        }
        return;
    }
    if (g.activeTarget == EditorApp::ParticleGizmoTarget::BurstAim && ctx.pickPoint != nullptr &&
        ctx.pickNormal != nullptr)
    {
        if (restore)
        {
            std::copy_n(g.backupPos, 3, ctx.pickPoint);
            std::copy_n(g.backupDir, 3, ctx.pickNormal);
        }
        else
        {
            std::copy_n(ctx.pickPoint, 3, g.backupPos);
            std::copy_n(ctx.pickNormal, 3, g.backupDir);
        }
    }
}

void TranslatePoint3(const float base[3], float deltaUnits, const float axis[3], float out[3])
{
    for (int k = 0; k < 3; k++)
    {
        out[k] = base[k] + deltaUnits * axis[k];
    }
}

void ApplyParticleGizmoDragDelta(ParticleGizmoContext &ctx, float deltaUnits, float deltaDeg)
{
    const auto &g = ctx.gizmo;
    const bool rot = (g.dragHandle == EditorApp::ParticleGizmoHandle::RotateRing);

    if (g.activeTarget == EditorApp::ParticleGizmoTarget::Emitter && ctx.selectedEmitter >= 0 &&
        size_t(ctx.selectedEmitter) < ctx.runtime.particleEmitters.size())
    {
        EditorParticleEmitterDef &em = ctx.runtime.particleEmitters[size_t(ctx.selectedEmitter)];
        if (rot)
        {
            RotateEditorVectorAroundAxis(g.backupDir, g.worldAxis, deltaDeg, em.direction);
        }
        else
        {
            TranslatePoint3(g.backupPos, deltaUnits, g.worldAxis, em.origin);
            em.cluster = ResolveEditorLightCluster(ctx.runtime.scene, em.origin);
        }
        ctx.runtime.particlesDirty = true;
        return;
    }
    if (g.activeTarget == EditorApp::ParticleGizmoTarget::VectorField && ctx.selectedField >= 0 &&
        size_t(ctx.selectedField) < ctx.runtime.vectorFields.size())
    {
        EditorVectorFieldDef &vf = ctx.runtime.vectorFields[size_t(ctx.selectedField)];
        if (rot)
        {
            RotateEditorEulerAnglesAroundAxis(g.backupAnglesDeg, g.worldAxis, deltaDeg, vf.anglesDeg);
        }
        else
        {
            TranslatePoint3(g.backupPos, deltaUnits, g.worldAxis, vf.center);
        }
        ctx.runtime.particlesDirty = true;
        return;
    }
    if (g.activeTarget == EditorApp::ParticleGizmoTarget::BurstAim && ctx.pickPoint != nullptr &&
        ctx.pickNormal != nullptr)
    {
        if (rot)
        {
            RotateEditorVectorAroundAxis(g.backupDir, g.worldAxis, deltaDeg, ctx.pickNormal);
        }
        else
        {
            TranslatePoint3(g.backupPos, deltaUnits, g.worldAxis, ctx.pickPoint);
        }
    }
}

void ResetActiveParticleGizmoRotation(ParticleGizmoContext &ctx)
{
    SyncActiveParticleGizmoTarget(ctx);
    if (ctx.gizmo.activeTarget == EditorApp::ParticleGizmoTarget::Emitter && ctx.selectedEmitter >= 0 &&
        size_t(ctx.selectedEmitter) < ctx.runtime.particleEmitters.size())
    {
        EditorParticleEmitterDef &em = ctx.runtime.particleEmitters[size_t(ctx.selectedEmitter)];
        em.direction[0] = 0.0f;
        em.direction[1] = 0.0f;
        em.direction[2] = 1.0f;
        ctx.runtime.particlesDirty = true;
    }
    else if (ctx.gizmo.activeTarget == EditorApp::ParticleGizmoTarget::VectorField && ctx.selectedField >= 0 &&
             size_t(ctx.selectedField) < ctx.runtime.vectorFields.size())
    {
        EditorVectorFieldDef &vf = ctx.runtime.vectorFields[size_t(ctx.selectedField)];
        std::fill_n(vf.anglesDeg, 3, 0.0f);
        ctx.runtime.particlesDirty = true;
    }
    else if (ctx.gizmo.activeTarget == EditorApp::ParticleGizmoTarget::BurstAim &&
             ctx.pickNormal != nullptr)
    {
        ctx.pickNormal[0] = 0.0f;
        ctx.pickNormal[1] = 0.0f;
        ctx.pickNormal[2] = 1.0f;
    }
}

const char *ActiveGizmoTargetLabel(const ParticleGizmoContext &ctx)
{
    if (ctx.gizmo.activeTarget == EditorApp::ParticleGizmoTarget::Emitter && ctx.selectedEmitter >= 0 &&
        size_t(ctx.selectedEmitter) < ctx.runtime.particleEmitters.size())
    {
        return ctx.runtime.particleEmitters[size_t(ctx.selectedEmitter)].name.c_str();
    }
    if (ctx.gizmo.activeTarget == EditorApp::ParticleGizmoTarget::VectorField && ctx.selectedField >= 0 &&
        size_t(ctx.selectedField) < ctx.runtime.vectorFields.size())
    {
        return ctx.runtime.vectorFields[size_t(ctx.selectedField)].name.c_str();
    }
    if (ctx.gizmo.activeTarget == EditorApp::ParticleGizmoTarget::BurstAim && ctx.hasPick)
    {
        return "Surface Burst Aim";
    }
    return "None";
}

void DrawParticleGizmoToolbar(ParticleGizmoContext &ctx)
{
    SyncActiveParticleGizmoTarget(ctx);
    static constexpr const char *kToolNames[3] = { "Move + Rotate", "Rotate", "Move" };
    int32_t toolIdx = static_cast<int32_t>(ctx.gizmo.tool);
    if (EditorGuiCombo("particle.gizmo_tool", &toolIdx, kToolNames, 3))
    {
        ctx.gizmo.tool = static_cast<EditorApp::ParticleGizmoTool>(toolIdx);
    }
    ImGui::Text("Gizmo Target: %s", ActiveGizmoTargetLabel(ctx));
    ImGui::SameLine();
    if (ImGui::SmallButton("Reset Rotation"))
    {
        ResetActiveParticleGizmoRotation(ctx);
    }
}

void DrawParticleHdrBloomSection(EditorRenderSettings &settings,
                                 const EditorRenderSettings &baseline)
{
    EditorGuiSectionHeader("Scene HDR Bloom",
                           "Optical post-effect Bloom reacting to HDR particle and scene radiance.");
    bool resetInt = false;
    EditorGuiSliderFloat(
        "rt_bloom_intensity", &settings.bloomIntensity, 0.0f, 0.12f,
        { std::abs(settings.bloomIntensity - baseline.bloomIntensity) > 1e-5f, true, nullptr,
          "%.3f", &resetInt });
    if (resetInt)
    {
        settings.bloomIntensity = baseline.bloomIntensity;
    }

    bool resetThr = false;
    EditorGuiSliderFloat(
        "rt_bloom_threshold", &settings.bloomThreshold, 0.5f, 20.0f,
        { std::abs(settings.bloomThreshold - baseline.bloomThreshold) > 1e-4f, true, nullptr,
          "%.2f", &resetThr });
    if (resetThr)
    {
        settings.bloomThreshold = baseline.bloomThreshold;
    }
}

void SpawnInteractiveBurstAt(const EditorSceneRuntime &runtime, QrInstance instance,
                             EditorParticlePreset preset, const float originUnits[3],
                             const float normal[3], float scale, float emissionScale,
                             float impactEnergy)
{
    float launchPos[3] = { originUnits[0], originUnits[1], originUnits[2] };
    if (preset == EditorParticlePreset::WeatherRain && normal[2] > 0.25f)
    {
        launchPos[2] += 96.0f;
    }
    else if (preset == EditorParticlePreset::WaterDrip && normal[2] > 0.25f)
    {
        launchPos[2] += 48.0f;
    }
    runtime.SpawnPresetBurst(instance, preset, launchPos, normal, scale, emissionScale, impactEnergy);
}

void DrawBurstTesterTab(const ParticleUiContext &ctx, bool &clickArmed,
                        EditorParticlePreset &preset, float &scale,
                        float &impactEnergy, float &emissionScale)
{
    EditorGuiSectionHeader("Interactive Surface Burst Tester",
                           "Click 3D geometry in the viewport or fire a preset burst immediately.");
    EditorGuiCheckbox("particle.click_to_burst", &clickArmed, { clickArmed, true });

    static constexpr int32_t kPresetCount = int32_t(EditorParticlePreset::Count) - 1;
    std::array<const char *, size_t(kPresetCount)> presetNames = {};
    for (int32_t i = 0; i < kPresetCount; i++)
    {
        presetNames[size_t(i)] = EditorParticlePresetLabel(static_cast<EditorParticlePreset>(i + 1));
    }
    int32_t presetIdx = std::clamp(int32_t(preset) - 1, 0, kPresetCount - 1);
    if (EditorGuiCombo("particle.burst_preset", &presetIdx, presetNames.data(), kPresetCount))
    {
        preset = static_cast<EditorParticlePreset>(presetIdx + 1);
    }
    EditorGuiSliderFloat("particle.burst_scale", &scale, 0.25f, 4.0f,
                         { false, true, nullptr, "%.2f" });
    EditorGuiSliderFloat("particle.impact_energy", &impactEnergy, 0.25f, 3.0f,
                         { false, true, nullptr, "%.2fx" });
    if (ImGui::SmallButton("Bullet (0.3x)"))
    {
        scale = 0.30f;
        impactEnergy = 0.85f;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Monster (1.0x)"))
    {
        scale = 1.0f;
        impactEnergy = 1.0f;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Rocket / Shambler (2.8x)"))
    {
        scale = 2.80f;
        impactEnergy = 1.60f;
    }
    EditorGuiSliderFloat("particle.hdr_brightness", &emissionScale, 0.0f, 5.0f,
                         { false, true, nullptr, "%.2fx" });

    ImGui::BeginDisabled(!ctx.hasPick || ctx.instance == nullptr);
    if (ImGui::Button("Fire at Pick Point", ImVec2(-1.0f, 0.0f)))
    {
        SpawnInteractiveBurstAt(ctx.runtime, ctx.instance, preset, ctx.pickPoint, ctx.pickNormal,
                                scale, emissionScale, impactEnergy);
    }
    ImGui::EndDisabled();

    ImGui::BeginDisabled(ctx.instance == nullptr);
    if (ImGui::Button("Fire Ahead of Camera", ImVec2(-1.0f, 0.0f)))
    {
        const float origin[3] = {
            ctx.cameraPos[0] + ctx.viewForward[0] * 96.0f,
            ctx.cameraPos[1] + ctx.viewForward[1] * 96.0f,
            ctx.cameraPos[2] + ctx.viewForward[2] * 96.0f,
        };
        const float up[3] = { 0.0f, 0.0f, 1.0f };
        ctx.runtime.SpawnPresetBurst(ctx.instance, preset, origin, up, scale, emissionScale,
                                     impactEnergy);
    }
    if (ImGui::Button("Clear Active GPU Particles", ImVec2(-1.0f, 0.0f)))
    {
        qrResetGpuParticles(ctx.instance);
    }
    if (ImGui::Button("Clear Surface Stains", ImVec2(-1.0f, 0.0f)))
    {
        qrClearSurfaceStains(ctx.instance);
    }
    ImGui::EndDisabled();

    QrSurfaceStainStats stainStats = {};
    if (ctx.instance != nullptr && qrGetSurfaceStainStats(ctx.instance, &stainStats) == QR_SUCCESS)
    {
        ImGui::Text("Surface Stains: %u / %u tiles",
                    stainStats.activeTiles, stainStats.maxTiles);
    }

    DrawParticleHdrBloomSection(ctx.runtime.settings, ctx.baselineSettings);
}

void DrawEmitterTransformAndRates(EditorParticleEmitterDef &em, bool &dirty)
{
    EditorGuiSectionHeader("Transform & Emission");
    dirty |= EditorGuiCheckbox("particle.enabled", &em.enabled);
    dirty |= EditorGuiVec3Input("particle.origin", em.origin, 2.0f);
    dirty |= EditorGuiVec3Input("particle.direction", em.direction, 0.05f);
    dirty |= EditorGuiSliderFloat("particle.cone_half_angle", &em.coneHalfAngleDeg, 0.0f, 180.0f,
                                  { false, true, nullptr, "%.1f deg" });
    dirty |= EditorGuiSliderFloat("particle.spawn_rate", &em.spawnRate, 0.0f, 500.0f,
                                  { false, true, nullptr, "%.1f /s" });
    int32_t burstCount = static_cast<int32_t>(em.burstCount);
    if (EditorGuiSliderInt("particle.burst_count", &burstCount, 1, 2048))
    {
        em.burstCount = static_cast<uint32_t>(burstCount);
        dirty = true;
    }
    dirty |= EditorGuiSliderFloat("particle.origin_jitter", &em.originJitterUnits, 0.0f, 64.0f,
                                  { false, true, nullptr, "%.1f u" });
    dirty |= EditorGuiVec3Input("particle.spawn_box_half_extents", em.spawnBoxHalfExtents, 4.0f);
    dirty |= EditorGuiSliderFloat("particle.speed_min", &em.speedMinUnits, 0.0f, 1000.0f,
                                  { false, true, nullptr, "%.1f u/s" });
    dirty |= EditorGuiSliderFloat("particle.speed_max", &em.speedMaxUnits, 0.0f, 1200.0f,
                                  { false, true, nullptr, "%.1f u/s" });
}

void DrawEmitterAppearanceAndPhysics(EditorParticleEmitterDef &em, bool &dirty)
{
    static constexpr const char *kModeNames[7] = {
        "Spark", "Billboard", "Retro Square", "Debris 3D", "Liquid", "Nail 3D", "Glow Orb"
    };
    EditorGuiSectionHeader("Rendering & Physics");
    int32_t modeIdx = static_cast<int32_t>(em.renderMode);
    if (EditorGuiCombo("particle.render_mode", &modeIdx, kModeNames, 7))
    {
        em.renderMode = static_cast<QrGpuParticleRenderMode>(modeIdx);
        dirty = true;
    }
    dirty |= EditorGuiSliderFloat("particle.size_min", &em.sizeStartMinUnits, 0.5f, 32.0f,
                                  { false, true, nullptr, "%.2f u" });
    dirty |= EditorGuiSliderFloat("particle.size_max", &em.sizeStartMaxUnits, 0.5f, 48.0f,
                                  { false, true, nullptr, "%.2f u" });
    dirty |= EditorGuiSliderFloat("particle.size_end_scale", &em.sizeEndScale, 0.0f, 4.0f);
    dirty |= EditorGuiSliderFloat("particle.velocity_stretch", &em.velocityStretch, 0.0f, 0.15f,
                                  { false, true, nullptr, "%.3f s" });
    dirty |= EditorGuiSliderFloat("particle.lifetime_min", &em.lifetimeMin, 0.05f, 12.0f);
    dirty |= EditorGuiSliderFloat("particle.lifetime_max", &em.lifetimeMax, 0.05f, 15.0f);
    dirty |= EditorGuiSliderFloat("particle.gravity_scale", &em.gravityScale, -2.0f, 3.0f);
    dirty |= EditorGuiSliderFloat("particle.drag", &em.drag, 0.0f, 8.0f);
    dirty |= EditorGuiSliderFloat("particle.restitution", &em.restitution, 0.0f, 1.0f);
    dirty |= EditorGuiSliderFloat("particle.friction", &em.friction, 0.0f, 1.0f);
    dirty |= EditorGuiColorHex("particle.color_start", em.colorStart);
    dirty |= EditorGuiColorHex("particle.color_end", em.colorEnd);
    dirty |= EditorGuiSliderFloat("particle.hdr_emission", &em.emission, 0.0f, 150.0f,
                                  { false, true, nullptr, "%.1f" });
    dirty |= EditorGuiSliderFloat("particle.spin_speed", &em.spinSpeed, -20.0f, 20.0f);
    dirty |= EditorGuiCheckbox("particle.collide_world", &em.collideWorld);
    dirty |= EditorGuiCheckbox("particle.rest_on_floor", &em.restOnFloor);
    dirty |= EditorGuiCheckbox("particle.kill_on_collision", &em.killOnCollision);
    dirty |= EditorGuiCheckbox("particle.kill_on_liquid_entry", &em.killOnLiquidEntry);
    dirty |= EditorGuiCheckbox("particle.shatter_on_collision", &em.shatterOnCollision);
    dirty |= EditorGuiCheckbox("particle.soft_depth_fade", &em.softDepthFade);
    dirty |= EditorGuiCheckbox("particle.affected_by_fields", &em.affectedByVectorFields);
    dirty |= EditorGuiCheckbox("particle.self_lit", &em.selfLit);
    dirty |= EditorGuiCheckbox("particle.additive_blend", &em.additiveBlend);
}

void DrawEmitterMediumSection(EditorParticleEmitterDef &em, bool &dirty)
{
    EditorGuiSectionHeader("Medium Interaction (Water / Slime / Lava)",
                           "Controls how particles react when entering or moving inside host medium volumes.");
    dirty |= EditorGuiCheckbox("particle.affected_by_media", &em.affectedByMedia);
    if (!em.affectedByMedia)
    {
        return;
    }
    dirty |= EditorGuiCheckbox("particle.extinguish_in_liquid", &em.extinguishInLiquid);
    dirty |= EditorGuiCheckbox("particle.pop_on_liquid_exit", &em.popOnLiquidExit);
    dirty |= EditorGuiCheckbox("particle.float_on_surface", &em.floatOnSurface);
    dirty |= EditorGuiCheckbox("particle.no_floor_rest_in_liquid", &em.noFloorRestInLiquid);
    dirty |= EditorGuiSliderFloat("particle.buoyancy", &em.buoyancy, -1.0f, 3.0f);
    dirty |= EditorGuiSliderFloat("particle.medium_drag_scale", &em.mediumDragScale, 0.0f, 5.0f);
    dirty |= EditorGuiSliderFloat("particle.quench_rate", &em.quenchRate, 0.0f, 30.0f);
    dirty |= EditorGuiSliderFloat("particle.hazard_decay_rate", &em.hazardDecayRate, 0.0f, 20.0f);
    dirty |= EditorGuiSliderFloat("particle.entry_speed_retention", &em.entrySpeedRetention, 0.02f, 1.0f);
    dirty |= EditorGuiSliderFloat("particle.medium_turbulence_scale", &em.mediumTurbulenceScale, 0.0f, 3.0f);
}

void DrawEmitterLightStyleStatus(const ParticleUiContext &ctx, const EditorParticleEmitterDef &em)
{
    float distUnits = -1.0f;
    const uint32_t resolved = ResolveEditorEmitterLightStyle(
        em, ctx.runtime.scene, ctx.runtime.customLights, 256.0f, &distUnits);
    if (resolved == QR_PARTICLE_NO_LIGHT_STYLE)
    {
        ImGui::TextDisabled("Auto-link: no animated light within 256 u");
        return;
    }
    const char *name = resolved < uint32_t(kEditorStyleCount) ? kEditorStyleNames[resolved] : "custom";
    ImGui::TextColored(ImVec4(0.45f, 0.85f, 1.0f, 1.0f), "Auto-linked: #%u %s (%.0f u)",
                       resolved, name, distUnits);
}

void DrawEmitterSurfaceStainsSection(EditorParticleEmitterDef &em, bool &dirty)
{
    EditorGuiSectionHeader("Surface Stains (Persistent PBR)",
                           "Leave persistent wet/pigmented/hot stains where particles hit static geometry.");
    dirty |= EditorGuiCheckbox("particle.leave_surface_stain", &em.leaveStain);
    if (!em.leaveStain)
    {
        return;
    }

    static constexpr const char *kStainKinds[7] = {
        "None", "Blood", "Acid", "Water", "Lava", "Scorch", "Custom"
    };
    int32_t kindIdx = std::clamp(int32_t(em.stainKind), 0, 6);
    if (EditorGuiCombo("particle.stain_kind", &kindIdx, kStainKinds, 7))
    {
        em.stainKind = static_cast<QrSurfaceStainKind>(kindIdx);
        dirty = true;
    }
    dirty |= EditorGuiSliderFloat("particle.stain_radius", &em.stainRadiusUnits, 0.0f, 20.0f,
                                  { false, true, nullptr, "%.1f u" });
    dirty |= EditorGuiSliderFloat("particle.stain_opacity", &em.stainOpacity, 0.0f, 1.0f,
                                  { false, true, nullptr, "%.2f" });
    dirty |= EditorGuiSliderFloat("particle.stain_wetness", &em.stainWetness, 0.0f, 1.0f,
                                  { false, true, nullptr, "%.2f" });
    dirty |= EditorGuiSliderFloat("particle.stain_heat", &em.stainHeat, 0.0f, 1.0f,
                                  { false, true, nullptr, "%.2f" });
    if (EditorGuiColorHex("particle.stain_color", em.stainColor))
    {
        if (em.preset == EditorParticlePreset::AcidSplash)
        {
            em.preset = EditorParticlePreset::Custom;
        }
        dirty = true;
    }
}

void DrawEmitterLightStyleSection(const ParticleUiContext &ctx, EditorParticleEmitterDef &em,
                                  bool &dirty)
{
    EditorGuiSectionHeader("Light Style Sync (Short-Circuit / Flicker)",
                           "Drive emitter bursts or spawn rate from lightStyleScales[style].");
    static constexpr const char *kStyleModes[5] = {
        "None", "Modulate", "Flicker Burst (Short-Circuit)", "On Low", "On High"
    };
    int32_t modeIdx = std::clamp(int32_t(em.lightStyleMode), 0, 4);
    if (EditorGuiCombo("particle.light_style_mode", &modeIdx, kStyleModes, 5))
    {
        em.lightStyleMode = static_cast<QrParticleLightStyleMode>(modeIdx);
        dirty = true;
    }
    if (em.lightStyleMode == QR_PARTICLE_LIGHT_STYLE_NONE)
    {
        return;
    }

    dirty |= EditorGuiCheckbox("particle.auto_nearest_light", &em.lightStyleAuto);
    if (em.lightStyleAuto)
    {
        DrawEmitterLightStyleStatus(ctx, em);
    }
    else
    {
        int32_t presetStyle = std::clamp(em.lightStyleIndex, 0, kEditorStyleCount - 1);
        if (EditorGuiCombo("particle.style_preset", &presetStyle, kEditorStyleNames,
                           kEditorStyleCount))
        {
            em.lightStyleIndex = presetStyle;
            dirty = true;
        }
        dirty |= EditorGuiSliderInt("particle.style_index", &em.lightStyleIndex, 0,
                                    int32_t(QR_LIGHT_STYLE_COUNT) - 1);
    }

    dirty |= EditorGuiSliderFloat("particle.style_threshold", &em.lightStyleThreshold, 0.02f, 1.50f,
                                  { false, true, nullptr, "%.2f" });
    if (em.lightStyleMode == QR_PARTICLE_LIGHT_STYLE_FLICKER_BURST)
    {
        dirty |= EditorGuiSliderFloat("particle.style_cooldown", &em.lightStyleCooldown, 0.0f, 1.0f,
                                      { false, true, nullptr, "%.2f s" });
    }
    EditorGuiCheckbox("particle.preview_light_styles", &ctx.previewLightStyles);
}

void SpawnEmitterItem(const ParticleUiContext &ctx, int32_t &selectedIdx, const float pos[3])
{
    EditorParticleEmitterDef em;
    ApplyEditorParticlePreset(EditorParticlePreset::FireEmbers, em);
    em.name = "emitter_" + std::to_string(ctx.runtime.particleEmitters.size());
    std::copy_n(pos, 3, em.origin);
    std::copy_n(ctx.pickNormal, 3, em.direction);
    em.cluster = ResolveEditorLightCluster(ctx.runtime.scene, em.origin);
    em.cluster = em.cluster == QR_CLUSTER_NONE ? 0u : em.cluster;
    ctx.runtime.particleEmitters.push_back(em);
    selectedIdx = static_cast<int32_t>(ctx.runtime.particleEmitters.size() - 1);
    ctx.runtime.particlesDirty = true;
}

void DrawEmitterQuickBurstButton(const ParticleUiContext &ctx, const EditorParticleEmitterDef &em)
{
    ImGui::BeginDisabled(ctx.instance == nullptr);
    if (ImGui::Button("Fire Single Burst Now", ImVec2(-1.0f, 0.0f)))
    {
        QrParticleBurstInfo burst = BuildEditorBurstQuakeUnits(em);
        EditorMetersParticleBurst(burst);
        qrSpawnParticleBurst(ctx.instance, &burst);
    }
    ImGui::EndDisabled();
}

void DrawEmitterList(const ParticleUiContext &ctx, int32_t &selectedIdx)
{
    static int s_emitterStatusFilter = 0;
    static constexpr const char *kEmitStatus[3] = { "Status: All", "Enabled", "Disabled [off]" };
    ImGui::SetNextItemWidth(150.0f * EditorGuiScale());
    ImGui::Combo("##EmitterStatusFilter", &s_emitterStatusFilter, kEmitStatus, 3);

    for (size_t i = 0; i < ctx.runtime.particleEmitters.size(); i++)
    {
        const EditorParticleEmitterDef &em = ctx.runtime.particleEmitters[i];
        if (s_emitterStatusFilter == 1 && !em.enabled)
        {
            continue;
        }
        if (s_emitterStatusFilter == 2 && em.enabled)
        {
            continue;
        }
        const std::string itemLabel =
            std::to_string(i) + ": " + em.name + (em.enabled ? "" : " [off]") + "##Emitter" +
            std::to_string(i);
        if (ImGui::Selectable(itemLabel.c_str(), int32_t(i) == selectedIdx))
        {
            selectedIdx = static_cast<int32_t>(i);
            ctx.gizmo.activeTarget = EditorApp::ParticleGizmoTarget::Emitter;
        }
    }
}

void DrawPresetReferenceSection(const ParticleUiContext &ctx, EditorParticleEmitterDef &em, bool &dirty)
{
    EditorGuiSectionHeader("Global Preset / Map Event Binding",
                           "Reference a global qray.effects.yaml preset and optionally bind this marker to a game event.");
    std::vector<const char *> names;
    names.push_back("(inline emitter definition)");
    int32_t refIdx = 0;
    for (size_t i = 0; i < ctx.effectPresets.size(); ++i)
    {
        names.push_back(ctx.effectPresets[i].name.c_str());
        if (!em.presetRef.empty() && em.presetRef == ctx.effectPresets[i].name)
        {
            refIdx = int32_t(i) + 1;
        }
    }
    int32_t newRef = refIdx;
    if (EditorGuiCombo("particle.preset_ref", &newRef, names.data(), int32_t(names.size())))
    {
        if (newRef <= 0 || size_t(newRef - 1) >= ctx.effectPresets.size())
        {
            em.presetRef.clear();
        }
        else
        {
            const EditorEffectPresetDef &preset = ctx.effectPresets[size_t(newRef - 1)];
            const std::string keepName = em.name;
            const float keepOrigin[3] = { em.origin[0], em.origin[1], em.origin[2] };
            const float keepDir[3] = { em.direction[0], em.direction[1], em.direction[2] };
            const uint32_t keepCluster = em.cluster;
            const std::string keepEvent = em.eventName;
            const std::string keepEntity = em.targetEntity;
            const std::string keepClass = em.targetClass;
            const int32_t keepTrigger = em.triggerMode;
            const bool keepReplace = em.replaceGlobal;
            const bool keepEnabled = em.enabled;
            em = preset.emitter;
            em.name = keepName;
            std::copy_n(keepOrigin, 3, em.origin);
            std::copy_n(keepDir, 3, em.direction);
            em.cluster = keepCluster;
            em.eventName = keepEvent;
            em.targetEntity = keepEntity;
            em.targetClass = keepClass;
            em.triggerMode = keepTrigger;
            em.replaceGlobal = keepReplace;
            em.enabled = keepEnabled;
            em.presetRef = preset.name;
        }
        dirty = true;
    }
    static constexpr const char *kTriggerModes[2] = { "Continuous emitter", "On game event" };
    int32_t trigger = std::clamp(em.triggerMode, 0, 1);
    if (EditorGuiCombo("particle.trigger_mode", &trigger, kTriggerModes, 2))
    {
        em.triggerMode = trigger;
        dirty = true;
    }
    if (em.triggerMode == 1)
    {
        dirty |= EditorGuiTextInput("particle.event_name", em.eventName);
        dirty |= EditorGuiTextInput("particle.target_entity", em.targetEntity);
        dirty |= EditorGuiTextInput("particle.target_class", em.targetClass);
        dirty |= EditorGuiCheckbox("particle.replace_global", &em.replaceGlobal);
    }
}

void DrawEffectBindingsList(const ParticleUiContext &ctx, std::vector<EditorEffectBindingDef> &bindings,
                            bool levelScope, std::function<void()> saveFn)
{
    ImGui::SeparatorText(levelScope ? "Level Event Bindings" : "Global Event Bindings");
    ImGui::PushID(levelScope ? "level_bindings" : "global_bindings");
    static int32_t selectedGlobal = -1;
    static int32_t selectedLevel = -1;
    int32_t &selected = levelScope ? selectedLevel : selectedGlobal;
    if (ImGui::Button(levelScope ? "Add Level Binding" : "Add Global Binding"))
    {
        bindings.emplace_back();
        bindings.back().preset = ctx.effectPresets.empty() ? std::string() : ctx.effectPresets[0].name;
        selected = int32_t(bindings.size()) - 1;
        if (levelScope) ctx.markLevelDirty();
        else ctx.markEffectsDirty();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(selected < 0 || size_t(selected) >= bindings.size());
    if (ImGui::Button(levelScope ? "Delete Level Binding" : "Delete Global Binding"))
    {
        bindings.erase(bindings.begin() + selected);
        selected = std::min(selected, int32_t(bindings.size()) - 1);
        if (levelScope) ctx.markLevelDirty();
        else ctx.markEffectsDirty();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(levelScope ? "Save Level Bindings" : "Save Global Effects Config"))
    {
        saveFn();
    }
    if (bindings.empty())
    {
        ImGui::PopID();
        return;
    }
    if (selected < 0 || size_t(selected) >= bindings.size())
    {
        selected = 0;
    }
    for (int32_t i = 0; i < int32_t(bindings.size()); ++i)
    {
        const EditorEffectBindingDef &item = bindings[size_t(i)];
        std::string evLabel = item.event.empty() ? "*" : item.event;
        if (!item.asset.empty())
        {
            evLabel += " [" + item.asset + "]";
        }
        const std::string presetLabel = item.preset.empty() ? "(disabled)" : item.preset;
        const std::string row = std::to_string(i) + ": " + evLabel + " -> " + presetLabel +
                                "##bind" + std::to_string(i);
        if (ImGui::Selectable(row.c_str(), i == selected))
        {
            selected = i;
        }
    }
    EditorEffectBindingDef &b = bindings[size_t(selected)];
    bool dirty = false;
    dirty |= EditorGuiTextInput("binding.event", b.event);
    dirty |= EditorGuiTextInput("binding.asset", b.asset);
    dirty |= EditorGuiTextInput("binding.target_entity", b.targetEntity);
    dirty |= EditorGuiTextInput("binding.target_class", b.targetClass);
    std::vector<const char *> presetNames;
    int32_t presetIdx = -1;
    for (size_t i = 0; i < ctx.effectPresets.size(); ++i)
    {
        presetNames.push_back(ctx.effectPresets[i].name.c_str());
        if (ctx.effectPresets[i].name == b.preset)
        {
            presetIdx = int32_t(i);
        }
    }
    if (!presetNames.empty())
    {
        int32_t chosen = presetIdx;
        if (EditorGuiCombo("binding.preset", &chosen, presetNames.data(), int32_t(presetNames.size())))
        {
            b.preset = ctx.effectPresets[size_t(chosen)].name;
            dirty = true;
        }
    }
    else
    {
        dirty |= EditorGuiTextInput("binding.preset_text", b.preset);
    }
    dirty |= EditorGuiSliderFloat("binding.scale", &b.scale, 0.1f, 4.0f, { false, true, nullptr, "%.2f" });
    if (ImGui::InputFloat3(levelScope ? "binding.offset##level" : "binding.offset##global", b.offset))
    {
        dirty = true;
    }
    dirty |= EditorGuiCheckbox("binding.replace_global", &b.replaceGlobal);
    if (dirty)
    {
        if (levelScope) ctx.markLevelDirty();
        else ctx.markEffectsDirty();
    }
    ImGui::PopID();
}

void DrawGlobalPresetSection(const ParticleUiContext &ctx, EditorParticleEmitterDef *selectedEmitter, bool &dirty)
{
    ImGui::SeparatorText("Global Effect Presets");
    static int32_t selectedPreset = -1;
    if (ImGui::Button("New Preset From Selected Emitter"))
    {
        EditorEffectPresetDef p;
        int suffix = int(ctx.effectPresets.size()) + 1;
        auto nameExists = [&](const std::string &n) {
            for (const auto &existing : ctx.effectPresets) if (existing.name == n) return true;
            return false;
        };
        do { p.name = "preset_" + std::to_string(suffix++); } while (nameExists(p.name));
        if (selectedEmitter)
        {
            p.emitter = *selectedEmitter;
            p.emitter.presetRef.clear();
            p.emitter.eventName.clear();
            p.emitter.targetEntity.clear();
            p.emitter.targetClass.clear();
            p.emitter.triggerMode = 0;
            p.emitter.replaceGlobal = false;
        }
        else
        {
            ApplyEditorParticlePreset(EditorParticlePreset::FireEmbers, p.emitter);
        }
        ctx.effectPresets.push_back(std::move(p));
        selectedPreset = int32_t(ctx.effectPresets.size()) - 1;
        ctx.markEffectsDirty();
    }
    ImGui::SameLine();
    if (ImGui::Button("Save Global Effects Config"))
    {
        ctx.saveEffects();
    }
    if (selectedPreset < 0 || size_t(selectedPreset) >= ctx.effectPresets.size())
    {
        if (!ctx.effectPresets.empty())
        {
            selectedPreset = 0;
        }
        else
        {
            return;
        }
    }
    EditorEffectPresetDef &preset = ctx.effectPresets[size_t(selectedPreset)];
    for (int32_t i = 0; i < int32_t(ctx.effectPresets.size()); ++i)
    {
        const EditorEffectPresetDef &p = ctx.effectPresets[size_t(i)];
        const std::string label = std::to_string(i) + ": " + p.name + "##preset" + std::to_string(i);
        if (ImGui::Selectable(label.c_str(), i == selectedPreset))
        {
            selectedPreset = i;
        }
    }
    bool effectsDirty = false;
    std::string newPresetName = preset.name;
    if (EditorGuiTextInput("preset.name", newPresetName) && !newPresetName.empty() &&
        newPresetName != preset.name)
    {
        const std::string oldName = preset.name;
        for (EditorParticleEmitterDef &em : ctx.runtime.particleEmitters)
        {
            if (em.presetRef == oldName) em.presetRef = newPresetName;
        }
        for (EditorEffectBindingDef &b : ctx.globalBindings)
        {
            if (b.preset == oldName) b.preset = newPresetName;
        }
        for (EditorEffectBindingDef &b : ctx.runtime.levelEffectBindings)
        {
            if (b.preset == oldName) b.preset = newPresetName;
        }
        preset.name = newPresetName;
        effectsDirty = true;
    }
    effectsDirty |= EditorGuiCheckbox("preset.enabled", &preset.enabled);
    if (selectedEmitter && ImGui::Button("Apply Preset to Selected Emitter"))
    {
        const std::string keepName = selectedEmitter->name;
        const float keepOrigin[3] = { selectedEmitter->origin[0], selectedEmitter->origin[1], selectedEmitter->origin[2] };
        const float keepDir[3] = { selectedEmitter->direction[0], selectedEmitter->direction[1], selectedEmitter->direction[2] };
        const uint32_t keepCluster = selectedEmitter->cluster;
        const std::string keepEvent = selectedEmitter->eventName;
        const std::string keepEntity = selectedEmitter->targetEntity;
        const std::string keepClass = selectedEmitter->targetClass;
        const int32_t keepTrigger = selectedEmitter->triggerMode;
        const bool keepReplace = selectedEmitter->replaceGlobal;
        *selectedEmitter = preset.emitter;
        selectedEmitter->name = keepName;
        std::copy_n(keepOrigin, 3, selectedEmitter->origin);
        std::copy_n(keepDir, 3, selectedEmitter->direction);
        selectedEmitter->cluster = keepCluster;
        selectedEmitter->eventName = keepEvent;
        selectedEmitter->targetEntity = keepEntity;
        selectedEmitter->targetClass = keepClass;
        selectedEmitter->triggerMode = keepTrigger;
        selectedEmitter->replaceGlobal = keepReplace;
        selectedEmitter->presetRef = preset.name;
        selectedEmitter->enabled = true;
        dirty = true;
    }
    if (selectedEmitter && ImGui::Button("Overwrite Preset With Selected Emitter"))
    {
        preset.emitter = *selectedEmitter;
        preset.emitter.presetRef.clear();
        preset.emitter.eventName.clear();
        preset.emitter.targetEntity.clear();
        preset.emitter.targetClass.clear();
        preset.emitter.triggerMode = 0;
        preset.emitter.replaceGlobal = false;
        effectsDirty = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Delete Preset"))
    {
        const std::string deletedName = preset.name;
        for (EditorParticleEmitterDef &em : ctx.runtime.particleEmitters)
        {
            if (em.presetRef == deletedName) em.presetRef.clear();
        }
        for (EditorEffectBindingDef &b : ctx.globalBindings)
        {
            if (b.preset == deletedName) b.preset.clear();
        }
        for (EditorEffectBindingDef &b : ctx.runtime.levelEffectBindings)
        {
            if (b.preset == deletedName) b.preset.clear();
        }
        ctx.effectPresets.erase(ctx.effectPresets.begin() + selectedPreset);
        selectedPreset = std::min(selectedPreset, int32_t(ctx.effectPresets.size()) - 1);
        effectsDirty = true;
        ctx.markLevelDirty();
    }
    if (effectsDirty)
    {
        ctx.markEffectsDirty();
    }
}

void DrawSelectedEmitterInspector(const ParticleUiContext &ctx, int32_t selectedIdx, uint32_t pickCluster)
{
    EditorParticleEmitterDef &em = ctx.runtime.particleEmitters[size_t(selectedIdx)];
    bool dirty = EditorGuiTextInput("particle.name", em.name);
    int32_t presetIdx = static_cast<int32_t>(em.preset);
    static constexpr int32_t kAllPresetCount = int32_t(EditorParticlePreset::Count);
    std::array<const char *, size_t(kAllPresetCount)> kPresets = {};
    for (int32_t i = 0; i < kAllPresetCount; i++)
    {
        kPresets[size_t(i)] = EditorParticlePresetLabel(static_cast<EditorParticlePreset>(i));
    }
    if (EditorGuiCombo("particle.apply_preset", &presetIdx, kPresets.data(), kAllPresetCount))
    {
        ApplyEditorParticlePreset(static_cast<EditorParticlePreset>(presetIdx), em);
        dirty = true;
    }
    if (ctx.hasPick && ImGui::Button("Move Origin to Pick Point"))
    {
        std::copy_n(ctx.pickPoint, 3, em.origin);
        std::copy_n(ctx.pickNormal, 3, em.direction);
        em.cluster = pickCluster;
        dirty = true;
    }
    DrawPresetReferenceSection(ctx, em, dirty);
    DrawEmitterQuickBurstButton(ctx, em);
    DrawEmitterTransformAndRates(em, dirty);
    DrawEmitterAppearanceAndPhysics(em, dirty);
    DrawEmitterMediumSection(em, dirty);
    DrawEmitterSurfaceStainsSection(em, dirty);
    DrawEmitterLightStyleSection(ctx, em, dirty);
    if (dirty)
    {
        ctx.runtime.particlesDirty = true;
    }
}

void ResetParticleGizmoDragState(EditorApp::ParticleGizmoState &gizmo)
{
    gizmo.dragging = false;
    gizmo.dragHandle = EditorApp::ParticleGizmoHandle::None;
    gizmo.dragAxis = -1;
    gizmo.hoverHandle = EditorApp::ParticleGizmoHandle::None;
    gizmo.hoverAxis = -1;
}

void DrawMapFxPointsForParticles(const ParticleUiContext &ctx, int32_t &selectedIdx,
                                 uint32_t pickCluster)
{
    if (ctx.spriteMarkers.empty())
    {
        return;
    }
    const std::string header =
        "Map FX Points (" + std::to_string(ctx.spriteMarkers.size()) + ")";
    if (!ImGui::CollapsingHeader(header.c_str(), ImGuiTreeNodeFlags_DefaultOpen))
    {
        return;
    }

    ImGui::Checkbox("Show Map FX Markers in Viewport", &ctx.showMapFxMarkers);

    static int32_t assignPresetIdx = 0;
    if (!ctx.effectPresets.empty())
    {
        assignPresetIdx =
            std::clamp(assignPresetIdx, 0, int32_t(ctx.effectPresets.size()) - 1);
        std::vector<const char *> presetNames;
        presetNames.reserve(ctx.effectPresets.size());
        for (const EditorEffectPresetDef &p : ctx.effectPresets)
        {
            presetNames.push_back(p.name.c_str());
        }
        ImGui::SetNextItemWidth(180.0f * EditorGuiScale());
        ImGui::Combo("Preset to Assign##mapfx", &assignPresetIdx, presetNames.data(),
                     int32_t(presetNames.size()));
    }

    auto findNearbyEmitter = [&](const float origin[3]) -> int32_t {
        constexpr float kRadiusSq = 16.0f * 16.0f;
        for (size_t i = 0; i < ctx.runtime.particleEmitters.size(); ++i)
        {
            const float *eo = ctx.runtime.particleEmitters[i].origin;
            const float dx = eo[0] - origin[0];
            const float dy = eo[1] - origin[1];
            const float dz = eo[2] - origin[2];
            if (dx * dx + dy * dy + dz * dz <= kRadiusSq)
            {
                return int32_t(i);
            }
        }
        return -1;
    };

    const float listH = std::min(
        196.0f * EditorGuiScale(),
        std::max(64.0f * EditorGuiScale(),
                 float(ctx.spriteMarkers.size()) * 26.0f * EditorGuiScale()));
    if (ImGui::BeginChild("##ParticleMapFxPoints", ImVec2(0.0f, listH), ImGuiChildFlags_Borders))
    {
        for (size_t i = 0; i < ctx.spriteMarkers.size(); ++i)
        {
            const EditorSpriteMarker &m = ctx.spriteMarkers[i];
            const int32_t existingIdx = findNearbyEmitter(m.origin);
            std::string asset = m.spriteModel;
            const size_t slash = asset.find_last_of("/\\");
            if (slash != std::string::npos)
            {
                asset = asset.substr(slash + 1);
            }
            if (asset.empty())
            {
                asset = m.className;
            }

            std::string status = "[Map]";
            if (existingIdx >= 0)
            {
                const EditorParticleEmitterDef &ex =
                    ctx.runtime.particleEmitters[size_t(existingIdx)];
                status = ex.presetRef.empty() ? "[Inline]" : "[" + ex.presetRef + "]";
            }

            ImGui::PushID(int(i));
            ImGui::AlignTextToFramePadding();
            if (ImGui::SmallButton("Focus"))
            {
                if (ctx.focusPoint)
                {
                    ctx.focusPoint(m.origin);
                }
            }
            ImGui::SameLine();
            const char *actionLabel =
                !ctx.effectPresets.empty()
                    ? (existingIdx >= 0 ? "Assign" : "Place+Assign")
                    : (existingIdx >= 0 ? "Select" : "Emitter");
            if (ImGui::SmallButton(actionLabel))
            {
                int32_t targetIdx = existingIdx;
                if (targetIdx < 0)
                {
                    EditorParticleEmitterDef em;
                    ApplyEditorParticlePreset(EditorParticlePreset::ElectricShortCircuit, em);
                    em.name = asset;
                    std::copy_n(m.origin, 3, em.origin);
                    std::copy_n(m.direction, 3, em.direction);
                    em.cluster = pickCluster;
                    em.triggerMode = 0;
                    em.enabled = true;
                    ctx.runtime.particleEmitters.push_back(std::move(em));
                    targetIdx = int32_t(ctx.runtime.particleEmitters.size()) - 1;
                }
                if (!ctx.effectPresets.empty() && assignPresetIdx >= 0 &&
                    size_t(assignPresetIdx) < ctx.effectPresets.size())
                {
                    const EditorEffectPresetDef &preset =
                        ctx.effectPresets[size_t(assignPresetIdx)];
                    EditorParticleEmitterDef &em =
                        ctx.runtime.particleEmitters[size_t(targetIdx)];
                    const std::string keepName = em.name;
                    const float keepOrigin[3] = { em.origin[0], em.origin[1], em.origin[2] };
                    const float keepDir[3] = { em.direction[0], em.direction[1], em.direction[2] };
                    const uint32_t keepCluster = em.cluster;
                    em = preset.emitter;
                    em.name = keepName;
                    std::copy_n(keepOrigin, 3, em.origin);
                    std::copy_n(keepDir, 3, em.direction);
                    em.cluster = keepCluster;
                    em.triggerMode = 0;
                    em.enabled = true;
                    em.presetRef = preset.name;
                }
                selectedIdx = targetIdx;
                ctx.gizmo.activeTarget = EditorApp::ParticleGizmoTarget::Emitter;
                ctx.runtime.particlesDirty = true;
                ctx.markLevelDirty();
            }
            ImGui::SameLine();
            ImGui::TextUnformatted((status + " " + asset + " (" + m.className + ")").c_str());
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
}

void DrawEmittersTab(const ParticleUiContext &ctx, int32_t &selectedIdx, uint32_t pickCluster)
{
    const float placePos[3] = {
        ctx.hasPick ? ctx.pickPoint[0] : ctx.cameraPos[0] + ctx.viewForward[0] * 96.0f,
        ctx.hasPick ? ctx.pickPoint[1] : ctx.cameraPos[1] + ctx.viewForward[1] * 96.0f,
        ctx.hasPick ? ctx.pickPoint[2] : ctx.cameraPos[2] + ctx.viewForward[2] * 96.0f,
    };
    if (ImGui::Button("Add Emitter"))
    {
        SpawnEmitterItem(ctx, selectedIdx, placePos);
        ctx.gizmo.activeTarget = EditorApp::ParticleGizmoTarget::Emitter;
    }
    ImGui::SameLine();
    const bool validIdx = selectedIdx >= 0 && size_t(selectedIdx) < ctx.runtime.particleEmitters.size();
    ImGui::BeginDisabled(!validIdx);
    if (ImGui::Button("Delete Emitter"))
    {
        ResetParticleGizmoDragState(ctx.gizmo);
        ctx.runtime.particleEmitters.erase(ctx.runtime.particleEmitters.begin() + selectedIdx);
        selectedIdx = std::min(selectedIdx, static_cast<int32_t>(ctx.runtime.particleEmitters.size()) - 1);
        ctx.runtime.particlesDirty = true;
    }
    ImGui::EndDisabled();

    DrawEmitterList(ctx, selectedIdx);
    DrawMapFxPointsForParticles(ctx, selectedIdx, pickCluster);

    EditorParticleEmitterDef *selectedEmitter =
        (selectedIdx >= 0 && size_t(selectedIdx) < ctx.runtime.particleEmitters.size())
            ? &ctx.runtime.particleEmitters[size_t(selectedIdx)]
            : nullptr;
    if (selectedEmitter)
    {
        DrawSelectedEmitterInspector(ctx, selectedIdx, pickCluster);
    }
    bool presetDirty = false;
    DrawGlobalPresetSection(ctx, selectedEmitter, presetDirty);
    if (presetDirty && selectedEmitter)
    {
        ctx.runtime.particlesDirty = true;
    }
    DrawEffectBindingsList(ctx, ctx.globalBindings, false, ctx.saveEffects);
    DrawEffectBindingsList(ctx, ctx.runtime.levelEffectBindings, true, ctx.saveLevel);
}

void DrawVectorFieldInspector(const ParticleUiContext &ctx, int32_t selectedIdx)
{
    if (selectedIdx < 0 || size_t(selectedIdx) >= ctx.runtime.vectorFields.size())
    {
        return;
    }

    EditorVectorFieldDef &vf = ctx.runtime.vectorFields[size_t(selectedIdx)];
    bool dirty = false;

    EditorGuiSectionHeader("Vector Field Properties");
    dirty |= EditorGuiTextInput("vfield.name", vf.name);
    dirty |= EditorGuiCheckbox("vfield.enabled", &vf.enabled);

    static constexpr const char *kKindNames[5] = {
        "LUT 3D (.fga)", "Curl Noise", "Vortex", "Point Force", "Directional"
    };
    int32_t kindIdx = static_cast<int32_t>(vf.kind);
    if (EditorGuiCombo("vfield.kind", &kindIdx, kKindNames, 5))
    {
        vf.kind = static_cast<QrVectorFieldKind>(kindIdx);
        dirty = true;
    }

    if (vf.kind == QR_VECTOR_FIELD_KIND_LUT_3D)
    {
        dirty |= EditorGuiTextInput("vfield.fga_path", vf.fgaPath);
        if (ImGui::Button("Reload .fga Cache"))
        {
            ctx.runtime.vectorFieldCache.erase(vf.fgaPath);
            dirty = true;
        }
    }

    dirty |= EditorGuiVec3Input("vfield.center", vf.center, 4.0f);
    if (ctx.hasPick && ImGui::Button("Move Box to Pick Point"))
    {
        std::copy_n(ctx.pickPoint, 3, vf.center);
        dirty = true;
    }
    dirty |= EditorGuiVec3Input("vfield.half_extents", vf.halfExtents, 4.0f);
    dirty |= EditorGuiVec3Input("vfield.angles_deg", vf.anglesDeg, 1.0f);
    dirty |= EditorGuiVec3Input("vfield.axis", vf.axis, 0.05f);
    dirty |= EditorGuiSliderFloat("vfield.intensity", &vf.intensityUnits, 0.0f, 1600.0f,
                                  { false, true, nullptr, "%.1f" });
    dirty |= EditorGuiSliderFloat("vfield.max_speed", &vf.maxSpeedUnits, 10.0f, 1600.0f,
                                  { false, true, nullptr, "%.1f u/s" });
    dirty |= EditorGuiSliderFloat("vfield.tightness", &vf.tightness, 0.0f, 1.0f);
    dirty |= EditorGuiSliderFloat("vfield.edge_falloff", &vf.edgeFalloff, 0.0f, 1.0f);
    dirty |= EditorGuiSliderFloat("vfield.curl_frequency", &vf.curlFrequencyPerUnit, 0.001f, 0.25f,
                                  { false, true, nullptr, "%.3f /u" });
    dirty |= EditorGuiSliderFloat("vfield.curl_scroll_speed", &vf.curlScrollUnitsPerSec, -400.0f, 400.0f,
                                  { false, true, nullptr, "%.1f u/s" });
    if (dirty)
    {
        ctx.runtime.particlesDirty = true;
    }
}

void DrawVectorFieldsTab(const ParticleUiContext &ctx, int32_t &selectedIdx)
{
    const float placePos[3] = {
        ctx.hasPick ? ctx.pickPoint[0] : ctx.cameraPos[0] + ctx.viewForward[0] * 128.0f,
        ctx.hasPick ? ctx.pickPoint[1] : ctx.cameraPos[1] + ctx.viewForward[1] * 128.0f,
        ctx.hasPick ? ctx.pickPoint[2] : ctx.cameraPos[2] + ctx.viewForward[2] * 128.0f,
    };
    if (ImGui::Button("Add Vector Field"))
    {
        EditorVectorFieldDef vf;
        vf.name = "field_" + std::to_string(ctx.runtime.vectorFields.size());
        std::copy_n(placePos, 3, vf.center);
        ctx.runtime.vectorFields.push_back(vf);
        selectedIdx = static_cast<int32_t>(ctx.runtime.vectorFields.size() - 1);
        ctx.gizmo.activeTarget = EditorApp::ParticleGizmoTarget::VectorField;
        ctx.runtime.particlesDirty = true;
    }
    ImGui::SameLine();
    const bool validIdx = selectedIdx >= 0 && size_t(selectedIdx) < ctx.runtime.vectorFields.size();
    ImGui::BeginDisabled(!validIdx);
    if (ImGui::Button("Delete Vector Field"))
    {
        ResetParticleGizmoDragState(ctx.gizmo);
        ctx.runtime.vectorFields.erase(ctx.runtime.vectorFields.begin() + selectedIdx);
        selectedIdx = std::min(selectedIdx, static_cast<int32_t>(ctx.runtime.vectorFields.size()) - 1);
        ctx.runtime.particlesDirty = true;
    }
    ImGui::EndDisabled();

    for (size_t i = 0; i < ctx.runtime.vectorFields.size(); i++)
    {
        const std::string itemLabel =
            std::to_string(i) + ": " + ctx.runtime.vectorFields[i].name + "##VField" + std::to_string(i);
        if (ImGui::Selectable(itemLabel.c_str(), int32_t(i) == selectedIdx))
        {
            selectedIdx = static_cast<int32_t>(i);
            ctx.gizmo.activeTarget = EditorApp::ParticleGizmoTarget::VectorField;
        }
    }

    DrawVectorFieldInspector(ctx, selectedIdx);
}

uint32_t SubtleMediumOutlineColor(EditorParticleMediumType kind)
{
    switch (kind)
    {
    case EditorParticleMediumType::Water:
        return IM_COL32(64, 200, 255, 110);
    case EditorParticleMediumType::Slime:
        return IM_COL32(110, 235, 85, 110);
    case EditorParticleMediumType::Lava:
        return IM_COL32(255, 110, 45, 110);
    case EditorParticleMediumType::Custom:
    case EditorParticleMediumType::None:
    default:
        return IM_COL32(195, 130, 255, 110);
    }
}

void DrawSubtleParticleMediumVolumes(ImDrawList *drawList, const EditorCameraBasis &cam,
                                     const std::vector<EditorResolvedMediumVolume> &volumes)
{
    const float thickness = 1.2f * EditorGuiScale();
    for (const EditorResolvedMediumVolume &vol : volumes)
    {
        EmitClippedAabbOutline(drawList, cam, vol.boundsMinUnits, vol.boundsMaxUnits,
                               SubtleMediumOutlineColor(vol.kind), thickness);
    }
}

struct ParticleBadgePickState
{
    float cursorX = 0.0f;
    float cursorY = 0.0f;
    float bestDist = kGizmoPickRadiusPx;
    EditorApp::ParticleGizmoTarget bestTarget = EditorApp::ParticleGizmoTarget::None;
    int32_t bestIdx = -1;
};

void ConsiderParticleBadgePoint(const EditorCameraBasis &cam, const float worldPos[3],
                                EditorApp::ParticleGizmoTarget target, int32_t index,
                                ParticleBadgePickState &pick)
{
    float sx = 0.0f;
    float sy = 0.0f;
    if (!ProjectCamPoint(cam, worldPos, sx, sy))
    {
        return;
    }
    const float d = std::hypot(pick.cursorX - sx, pick.cursorY - sy);
    if (d <= pick.bestDist)
    {
        pick.bestDist = d;
        pick.bestTarget = target;
        pick.bestIdx = index;
    }
}

} // namespace

void EditorApp::HandleParticleModePick(const EditorFacePick &facePick)
{
    if (facePick.surface < 0 || size_t(facePick.surface) >= m_scene.surfaces.size())
    {
        m_hasPickPoint = false;
        PrintMessage("pick: nothing under the cursor", this);
        return;
    }

    const EditorSurface &surf = m_scene.surfaces[size_t(facePick.surface)];
    if (facePick.face >= 0 && size_t(facePick.face) < surf.faces.size())
    {
        std::copy_n(surf.faces[size_t(facePick.face)].normal, 3, m_pickNormal);
    }
    else
    {
        m_pickNormal[0] = 0.0f;
        m_pickNormal[1] = 0.0f;
        m_pickNormal[2] = 1.0f;
    }

    m_hasPickPoint = true;
    m_pickCluster = facePick.cluster;
    std::copy_n(facePick.point, 3, m_pickPoint);
    const bool onBurstsTab = (m_effectsTab == static_cast<int32_t>(EditorEffectsTab::Bursts));
    if (onBurstsTab)
    {
        m_particleGizmo.activeTarget = ParticleGizmoTarget::BurstAim;
    }

    if (m_burstTestClickArmed && onBurstsTab && m_instance != nullptr)
    {
        SpawnInteractiveBurstAt(m_runtime, m_instance, m_burstTestPreset, facePick.point,
                                m_pickNormal, m_burstTestScale, m_burstTestEmissionScale,
                                m_burstTestImpactEnergy);
    }
}

void EditorApp::UpdateParticleGizmoHover(float cursorX, float cursorY, bool uiWantsMouse)
{
    m_particleGizmo.hoverHandle = ParticleGizmoHandle::None;
    m_particleGizmo.hoverAxis = -1;
    if (m_editorMode != EditorMode::Effects || !IsEditorEffectsParticleTab(m_effectsTab) ||
        !m_showPanel)
    {
        return;
    }
    if (m_particleGizmo.dragging)
    {
        m_particleGizmo.hoverHandle = m_particleGizmo.dragHandle;
        m_particleGizmo.hoverAxis = m_particleGizmo.dragAxis;
        return;
    }
    if (uiWantsMouse)
    {
        return;
    }

    ParticleGizmoContext gCtx = EditorParticleBridge::MakeGizmoContext(*this);
    const EditorCameraBasis cam = CameraBasis();
    const ParticleGizmoBasis basis = BuildParticleGizmoBasis(gCtx, cam);
    const ParticleGizmoHit hit = HitTestParticleGizmo(cam, basis, m_particleGizmo, ImVec2(cursorX, cursorY));
    m_particleGizmo.hoverHandle = hit.handle;
    m_particleGizmo.hoverAxis = hit.axis;
}

bool EditorApp::BeginParticleGizmoDrag(float cursorX, float cursorY)
{
    if (m_editorMode != EditorMode::Effects || !IsEditorEffectsParticleTab(m_effectsTab) ||
        !m_showPanel)
    {
        return false;
    }
    ParticleGizmoContext gCtx = EditorParticleBridge::MakeGizmoContext(*this);
    const EditorCameraBasis cam = CameraBasis();
    const ParticleGizmoBasis basis = BuildParticleGizmoBasis(gCtx, cam);
    const ParticleGizmoHit hit = HitTestParticleGizmo(cam, basis, m_particleGizmo, ImVec2(cursorX, cursorY));
    if (hit.handle == ParticleGizmoHandle::None)
    {
        return false;
    }

    m_particleGizmo.dragging = true;
    m_particleGizmo.dragHandle = hit.handle;
    m_particleGizmo.dragAxis = hit.axis;
    m_particleGizmo.startCursor[0] = cursorX;
    m_particleGizmo.startCursor[1] = cursorY;
    m_particleGizmo.screenTangent[0] = hit.tangent[0];
    m_particleGizmo.screenTangent[1] = hit.tangent[1];
    m_particleGizmo.pixelsPerUnit = hit.pixelsPerUnit;
    std::copy_n(hit.worldAxis, 3, m_particleGizmo.worldAxis);
    BackupOrRestoreGizmoTarget(gCtx, false);
    return true;
}

void EditorApp::UpdateParticleGizmoDrag(float cursorX, float cursorY)
{
    if (!m_particleGizmo.dragging || m_editorMode != EditorMode::Effects ||
        !IsEditorEffectsParticleTab(m_effectsTab))
    {
        return;
    }

    const float travelled =
        (cursorX - m_particleGizmo.startCursor[0]) * m_particleGizmo.screenTangent[0] +
        (cursorY - m_particleGizmo.startCursor[1]) * m_particleGizmo.screenTangent[1];
    const float deltaUnits =
        m_particleGizmo.pixelsPerUnit > 1e-4f ? std::round(travelled / m_particleGizmo.pixelsPerUnit) : 0.0f;
    const float deltaDeg = travelled * 0.65f;

    ParticleGizmoContext gCtx = EditorParticleBridge::MakeGizmoContext(*this);
    ApplyParticleGizmoDragDelta(gCtx, deltaUnits, deltaDeg);
}

void EditorApp::FinishParticleGizmoDrag(bool kept)
{
    if (!m_particleGizmo.dragging)
    {
        return;
    }
    if (!kept)
    {
        ParticleGizmoContext gCtx = EditorParticleBridge::MakeGizmoContext(*this);
        BackupOrRestoreGizmoTarget(gCtx, true);
    }
    m_particleGizmo.dragging = false;
    m_particleGizmo.dragHandle = ParticleGizmoHandle::None;
    m_particleGizmo.dragAxis = -1;
}

bool EditorApp::TryPickParticleViewportItem(float cursorX, float cursorY)
{
    if (m_editorMode != EditorMode::Effects || !IsEditorEffectsParticleTab(m_effectsTab) ||
        !m_showPanel)
    {
        return false;
    }

    const EditorCameraBasis cam = CameraBasis();
    ParticleBadgePickState pick{ cursorX, cursorY };
    for (size_t i = 0; i < m_runtime.particleEmitters.size(); i++)
    {
        ConsiderParticleBadgePoint(cam, m_runtime.particleEmitters[i].origin,
                                   ParticleGizmoTarget::Emitter, static_cast<int32_t>(i), pick);
    }
    for (size_t i = 0; i < m_runtime.vectorFields.size(); i++)
    {
        ConsiderParticleBadgePoint(cam, m_runtime.vectorFields[i].center,
                                   ParticleGizmoTarget::VectorField, static_cast<int32_t>(i), pick);
    }

    if (pick.bestIdx < 0)
    {
        return false;
    }
    m_particleGizmo.activeTarget = pick.bestTarget;
    if (pick.bestTarget == ParticleGizmoTarget::Emitter)
    {
        m_selectedParticleEmitter = pick.bestIdx;
        if (m_effectsTab == static_cast<int32_t>(EditorEffectsTab::Fields))
        {
            m_effectsTab = static_cast<int32_t>(EditorEffectsTab::Emitters);
        }
    }
    else if (pick.bestTarget == ParticleGizmoTarget::VectorField)
    {
        m_selectedVectorField = pick.bestIdx;
        if (m_effectsTab == static_cast<int32_t>(EditorEffectsTab::Emitters))
        {
            m_effectsTab = static_cast<int32_t>(EditorEffectsTab::Fields);
        }
    }
    return true;
}

void EditorApp::DrawParticleEditorViewportExtras(ImDrawList *drawList, const EditorCameraBasis &cam,
                                                 bool showWorldExtras)
{
    if (!showWorldExtras || m_editorMode != EditorMode::Effects ||
        !HasEditorEffectsViewportOverlays(m_effectsTab) || drawList == nullptr)
    {
        return;
    }

    const bool activeParticleTab = IsEditorEffectsParticleTab(m_effectsTab);
    for (size_t i = 0; i < m_runtime.particleEmitters.size(); i++)
    {
        const bool selected = activeParticleTab &&
                              m_particleGizmo.activeTarget == ParticleGizmoTarget::Emitter &&
                              int32_t(i) == m_selectedParticleEmitter;
        DrawEmitterGizmo(drawList, cam, m_runtime.particleEmitters[i], selected);
    }

    for (size_t i = 0; i < m_runtime.vectorFields.size(); i++)
    {
        const bool selected = activeParticleTab &&
                              m_particleGizmo.activeTarget == ParticleGizmoTarget::VectorField &&
                              int32_t(i) == m_selectedVectorField;
        DrawVectorFieldGizmo(drawList, cam, m_runtime.vectorFields[i], selected);
    }
    DrawSubtleParticleMediumVolumes(drawList, cam, m_runtime.resolvedMediumVolumes);

    if (!activeParticleTab)
    {
        return;
    }

    ParticleGizmoContext gCtx = EditorParticleBridge::MakeGizmoContext(*this);
    const ParticleGizmoBasis basis = BuildParticleGizmoBasis(gCtx, cam);
    DrawParticleSelectableBadges(drawList, cam, gCtx);
    DrawParticleGizmoManipulator(drawList, cam, basis, m_particleGizmo);
}

void EditorApp::RemoveSelectedParticleEmitter()
{
    if (m_selectedParticleEmitter < 0 ||
        size_t(m_selectedParticleEmitter) >= m_runtime.particleEmitters.size())
    {
        return;
    }
    FinishParticleGizmoDrag(false);
    m_runtime.particleEmitters.erase(m_runtime.particleEmitters.begin() +
                                     std::ptrdiff_t(m_selectedParticleEmitter));
    m_selectedParticleEmitter = std::min(
        m_selectedParticleEmitter, static_cast<int32_t>(m_runtime.particleEmitters.size()) - 1);
    m_runtime.particlesDirty = true;
}

void EditorApp::RemoveSelectedVectorField()
{
    if (m_selectedVectorField < 0 ||
        size_t(m_selectedVectorField) >= m_runtime.vectorFields.size())
    {
        return;
    }
    FinishParticleGizmoDrag(false);
    m_runtime.vectorFields.erase(m_runtime.vectorFields.begin() +
                                 std::ptrdiff_t(m_selectedVectorField));
    m_selectedVectorField = std::min(
        m_selectedVectorField, static_cast<int32_t>(m_runtime.vectorFields.size()) - 1);
    m_runtime.particlesDirty = true;
}

void EditorApp::DrawParticleGizmoToolbarBar()
{
    ParticleGizmoContext gCtx = EditorParticleBridge::MakeGizmoContext(*this);
    DrawParticleGizmoToolbar(gCtx);
}

void EditorApp::DrawParticleBurstsTab()
{
    const ParticleUiContext ctx = EditorParticleBridge::MakeUiContext(*this);
    DrawBurstTesterTab(ctx, m_burstTestClickArmed, m_burstTestPreset, m_burstTestScale,
                       m_burstTestImpactEnergy, m_burstTestEmissionScale);
}

void EditorApp::DrawParticleEmittersTab()
{
    const ParticleUiContext ctx = EditorParticleBridge::MakeUiContext(*this);
    DrawEmittersTab(ctx, m_selectedParticleEmitter, m_pickCluster);
}

void EditorApp::DrawParticleVectorFieldsTab()
{
    const ParticleUiContext ctx = EditorParticleBridge::MakeUiContext(*this);
    DrawVectorFieldsTab(ctx, m_selectedVectorField);
}
