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

#include "EditorGizmo.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>

namespace
{

constexpr ImU32 kGizmoHoverColor = IM_COL32(255, 214, 64, 255);
constexpr ImU32 kGizmoAxisColors[3] = {
    IM_COL32(255, 64, 64, 255),
    IM_COL32(64, 255, 64, 255),
    IM_COL32(64, 128, 255, 255),
};
constexpr float kGizmoHeadLength = 0.28f;
constexpr int kGizmoArcSegs = 24;
constexpr size_t kGizmoArcPointCount = size_t(kGizmoArcSegs) + 1;
constexpr float kGizmoArcSweepDeg = 300.0f;
constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;

float DistanceToSegment2D(float px, float py, float x0, float y0, float x1, float y1)
{
    const float dx = x1 - x0;
    const float dy = y1 - y0;
    const float lengthSquared = dx * dx + dy * dy;
    float t = 0.0f;

    if (lengthSquared > 0.0f)
    {
        t = std::clamp(((px - x0) * dx + (py - y0) * dy) / lengthSquared, 0.0f, 1.0f);
    }

    const float closestX = x0 + dx * t;
    const float closestY = y0 + dy * t;
    return std::hypot(px - closestX, py - closestY);
}

struct GizmoArrowGeo
{
    float tip[3] = {};
    float head[2][3] = {};
};

GizmoArrowGeo BuildGizmoArrowGeo(const EditorCameraBasis &cam, const EditorGizmoBasis &basis,
                                 int32_t axis)
{
    GizmoArrowGeo geo;
    const float *pos = basis.origin;
    const float *adir = basis.axes[axis];
    const float *tup = basis.axes[(axis + 1) % 3];

    for (int k = 0; k < 3; k++)
    {
        geo.tip[k] = pos[k] + kEditorGizmoLengthUnits * adir[k];
    }

    const float depth = (pos[0] - cam.origin[0]) * cam.forward[0] +
                        (pos[1] - cam.origin[1]) * cam.forward[1] +
                        (pos[2] - cam.origin[2]) * cam.forward[2];
    const float widthScale = std::clamp(depth * 0.003f, 0.4f, 8.0f);

    for (int side = 0; side < 2; side++)
    {
        const float sign = (side == 0) ? 1.0f : -1.0f;
        for (int k = 0; k < 3; k++)
        {
            geo.head[side][k] = geo.tip[k] - kEditorGizmoLengthUnits * kGizmoHeadLength * adir[k] +
                                sign * widthScale * 6.0f * tup[k];
        }
    }

    return geo;
}

bool BuildGizmoArcPoints(const EditorCameraBasis &cam, const EditorGizmoBasis &basis,
                         int32_t axis, std::array<ImVec2, kGizmoArcPointCount> &outPts)
{
    const float *u = basis.axes[(axis + 1) % 3];
    const float *v = basis.axes[(axis + 2) % 3];
    const float *center = basis.origin;

    for (size_t i = 0; i < kGizmoArcPointCount; i++)
    {
        const float a = (kGizmoArcSweepDeg * float(i) / float(kGizmoArcSegs)) * kDegToRad;
        const float cs = std::cos(a);
        const float sn = std::sin(a);
        const float p[3] = {
            center[0] + kEditorGizmoArcRadius * (cs * u[0] + sn * v[0]),
            center[1] + kEditorGizmoArcRadius * (cs * u[1] + sn * v[1]),
            center[2] + kEditorGizmoArcRadius * (cs * u[2] + sn * v[2]),
        };

        if (!ProjectEditorGizmoWorldPoint(cam, p, outPts[i].x, outPts[i].y))
        {
            return false;
        }
    }

    return true;
}

void DrawGizmoArc(ImDrawList *drawList, const EditorCameraBasis &cam, const EditorGizmoBasis &basis,
                  int32_t axis, ImU32 color)
{
    std::array<ImVec2, kGizmoArcPointCount> pts = {};
    if (!BuildGizmoArcPoints(cam, basis, axis, pts))
    {
        return;
    }

    drawList->AddPolyline(pts.data(), int(kGizmoArcPointCount), color, ImDrawFlags_None, 6.0f);

    constexpr float kEndAngle = kGizmoArcSweepDeg * kDegToRad;
    constexpr float kHeadAngle = 28.0f * kDegToRad;
    constexpr float kHeadLen = kEditorGizmoArcRadius * 0.22f;

    const float *u = basis.axes[(axis + 1) % 3];
    const float *v = basis.axes[(axis + 2) % 3];
    const float *center = basis.origin;

    const float ec = std::cos(kEndAngle);
    const float es = std::sin(kEndAngle);
    const float ch = std::cos(kHeadAngle);
    const float sh = std::sin(kHeadAngle);
    const float ex = pts[kGizmoArcPointCount - 1].x;
    const float ey = pts[kGizmoArcPointCount - 1].y;

    for (int i = 0; i < 2; i++)
    {
        const float side = (i == 0) ? 1.0f : -1.0f;
        float wing[3] = {};
        for (int k = 0; k < 3; k++)
        {
            const float radial = ec * u[k] + es * v[k];
            const float tangent = -es * u[k] + ec * v[k];
            wing[k] = center[k] + kEditorGizmoArcRadius * radial +
                      kHeadLen * (-ch * tangent + side * sh * radial);
        }

        float wx = 0.0f;
        float wy = 0.0f;
        if (ProjectEditorGizmoWorldPoint(cam, wing, wx, wy))
        {
            drawList->AddLine(ImVec2(ex, ey), ImVec2(wx, wy), color, 6.0f);
        }
    }
}

struct AxisArrowHit
{
    bool valid = false;
    float distance = 1e30f;
    float dir[2] = {};
    float pixelsPerUnit = 0.0f;
};

AxisArrowHit HitTestGizmoAxisArrow(const EditorCameraBasis &cam, const EditorGizmoBasis &basis,
                                   int32_t axis, float cursorX, float cursorY)
{
    float originX = 0.0f;
    float originY = 0.0f;
    const GizmoArrowGeo geo = BuildGizmoArrowGeo(cam, basis, axis);
    float tipX = 0.0f;
    float tipY = 0.0f;

    if (!ProjectEditorGizmoWorldPoint(cam, basis.origin, originX, originY) ||
        !ProjectEditorGizmoWorldPoint(cam, geo.tip, tipX, tipY))
    {
        return {};
    }

    const float dx = tipX - originX;
    const float dy = tipY - originY;
    const float pixelLength = std::hypot(dx, dy);
    if (pixelLength < 4.0f)
    {
        return {};
    }

    AxisArrowHit hit;
    hit.valid = true;
    hit.distance = DistanceToSegment2D(cursorX, cursorY, originX, originY, tipX, tipY);
    hit.dir[0] = dx / pixelLength;
    hit.dir[1] = dy / pixelLength;
    hit.pixelsPerUnit = pixelLength / kEditorGizmoLengthUnits;

    for (int side = 0; side < 2; side++)
    {
        float hx = 0.0f;
        float hy = 0.0f;
        if (ProjectEditorGizmoWorldPoint(cam, geo.head[side], hx, hy))
        {
            hit.distance =
                std::min(hit.distance, DistanceToSegment2D(cursorX, cursorY, tipX, tipY, hx, hy));
        }
    }
    return hit;
}

bool HitTestGizmoArc(const EditorCameraBasis &cam, const EditorGizmoBasis &basis, int32_t axis,
                     float cursorX, float cursorY, float &outDist, float outTangent[2])
{
    std::array<ImVec2, kGizmoArcPointCount> pts = {};
    if (!BuildGizmoArcPoints(cam, basis, axis, pts))
    {
        return false;
    }

    outDist = 1e30f;
    size_t bestSeg = 0;
    for (size_t i = 0; i + 1 < kGizmoArcPointCount; i++)
    {
        const float d =
            DistanceToSegment2D(cursorX, cursorY, pts[i].x, pts[i].y, pts[i + 1].x, pts[i + 1].y);
        if (d < outDist)
        {
            outDist = d;
            bestSeg = i;
        }
    }

    const float tx = pts[bestSeg + 1].x - pts[bestSeg].x;
    const float ty = pts[bestSeg + 1].y - pts[bestSeg].y;
    const float len = std::hypot(tx, ty);
    if (len > 1.0e-4f)
    {
        outTangent[0] = tx / len;
        outTangent[1] = ty / len;
    }
    else
    {
        outTangent[0] = 1.0f;
        outTangent[1] = 0.0f;
    }
    return true;
}

} // namespace

bool ProjectEditorGizmoWorldPoint(const EditorCameraBasis &cam, const float point[3],
                                  float &outX, float &outY)
{
    if (cam.viewportWidth <= 0.0f || cam.viewportHeight <= 0.0f)
    {
        return false;
    }

    const float relative[3] = {
        point[0] - cam.origin[0],
        point[1] - cam.origin[1],
        point[2] - cam.origin[2],
    };

    const float depth = relative[0] * cam.forward[0] + relative[1] * cam.forward[1] +
                        relative[2] * cam.forward[2];
    if (depth <= 1.0e-3f)
    {
        return false;
    }

    const float horizontal = relative[0] * cam.right[0] + relative[1] * cam.right[1] +
                             relative[2] * cam.right[2];
    const float vertical = relative[0] * cam.up[0] + relative[1] * cam.up[1] +
                           relative[2] * cam.up[2];

    const float ndcX = horizontal / (depth * cam.tanHalfFovX);
    const float ndcY = vertical / (depth * cam.tanHalfFovY);

    outX = (ndcX * 0.5f + 0.5f) * cam.viewportWidth;
    outY = (1.0f - (ndcY * 0.5f + 0.5f)) * cam.viewportHeight;
    return true;
}

void DrawEditorGizmo(ImDrawList *drawList, const EditorCameraBasis &cam,
                     const EditorGizmoBasis &basis, uint8_t arcAxisMask,
                     EditorGizmoPart hoverPart, int32_t hoverAxis)
{
    if (drawList == nullptr)
    {
        return;
    }

    float originX = 0.0f;
    float originY = 0.0f;
    if (!ProjectEditorGizmoWorldPoint(cam, basis.origin, originX, originY))
    {
        return;
    }

    for (int32_t axis = 0; axis < 3; axis++)
    {
        const GizmoArrowGeo geo = BuildGizmoArrowGeo(cam, basis, axis);
        float tipX = 0.0f;
        float tipY = 0.0f;
        if (!ProjectEditorGizmoWorldPoint(cam, geo.tip, tipX, tipY))
        {
            continue;
        }

        const ImU32 color = (hoverPart == EditorGizmoPart::Axis && axis == hoverAxis)
                                ? kGizmoHoverColor
                                : kGizmoAxisColors[axis];
        drawList->AddLine(ImVec2(originX, originY), ImVec2(tipX, tipY), color, 6.0f);

        for (int side = 0; side < 2; side++)
        {
            float headX = 0.0f;
            float headY = 0.0f;
            if (ProjectEditorGizmoWorldPoint(cam, geo.head[side], headX, headY))
            {
                drawList->AddLine(ImVec2(tipX, tipY), ImVec2(headX, headY), color, 6.0f);
            }
        }
    }

    for (int32_t axis = 0; axis < 3; axis++)
    {
        if ((arcAxisMask & (1u << axis)) == 0u)
        {
            continue;
        }
        const ImU32 color = (hoverPart == EditorGizmoPart::Arc && axis == hoverAxis)
                                ? kGizmoHoverColor
                                : kGizmoAxisColors[axis];
        DrawGizmoArc(drawList, cam, basis, axis, color);
    }
}

EditorGizmoHit HitTestEditorGizmo(const EditorCameraBasis &cam, const EditorGizmoBasis &basis,
                                  uint8_t arcAxisMask, float cursorX, float cursorY)
{
    float originX = 0.0f;
    float originY = 0.0f;
    if (!ProjectEditorGizmoWorldPoint(cam, basis.origin, originX, originY))
    {
        return {};
    }

    const float originDist = std::hypot(cursorX - originX, cursorY - originY);
    if (originDist <= kEditorGizmoCenterGrabPixels)
    {
        return { EditorGizmoPart::Center, -1, originDist, {}, 0.0f, {} };
    }

    EditorGizmoHit best;
    for (int32_t axis = 0; axis < 3; axis++)
    {
        const AxisArrowHit ah = HitTestGizmoAxisArrow(cam, basis, axis, cursorX, cursorY);
        if (ah.valid && ah.distance <= kEditorGizmoGrabPixels && ah.distance < best.distance)
        {
            best.part = EditorGizmoPart::Axis;
            best.axis = axis;
            best.distance = ah.distance;
            best.dir[0] = ah.dir[0];
            best.dir[1] = ah.dir[1];
            best.pixelsPerUnit = ah.pixelsPerUnit;
        }
    }

    for (int32_t axis = 0; axis < 3; axis++)
    {
        if ((arcAxisMask & (1u << axis)) == 0u)
        {
            continue;
        }
        float arcDist = 0.0f;
        float tangent[2] = {};
        if (HitTestGizmoArc(cam, basis, axis, cursorX, cursorY, arcDist, tangent) &&
            arcDist <= kEditorGizmoArcGrabPixels && arcDist < best.distance)
        {
            best.part = EditorGizmoPart::Arc;
            best.axis = axis;
            best.distance = arcDist;
            best.arcTangent[0] = tangent[0];
            best.arcTangent[1] = tangent[1];
        }
    }

    return best;
}
