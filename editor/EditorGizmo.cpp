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

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr int kArcSegments = 24;
constexpr size_t kArcPointCount = size_t(kArcSegments) + 1;
constexpr float kArcSweepDeg = 300.0f;
constexpr float kReferenceArrowLength = 12.0f;

float DistanceToSegment(float px, float py, float x0, float y0, float x1, float y1)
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

ImU32 ResolveHoverColor(const EditorGizmoConfig &config)
{
    return (config.hoverColor != 0u) ? ImU32(config.hoverColor) : IM_COL32(255, 214, 64, 255);
}

ImU32 ResolveAxisColor(const EditorGizmoConfig &config, int32_t axis)
{
    static constexpr ImU32 kDefaultAxisColors[3] = {
        IM_COL32(255, 64, 64, 255),
        IM_COL32(64, 255, 64, 255),
        IM_COL32(64, 128, 255, 255),
    };
    const uint32_t custom = config.axisColors[axis];
    return (custom != 0u) ? ImU32(custom) : kDefaultAxisColors[axis];
}

void NormalizeOrFallback(float vec[3], const float fallback[3])
{
    const float len = std::sqrt(vec[0] * vec[0] + vec[1] * vec[1] + vec[2] * vec[2]);
    if (len > 1e-6f)
    {
        vec[0] /= len;
        vec[1] /= len;
        vec[2] /= len;
    }
    else
    {
        std::copy_n(fallback, 3, vec);
    }
}

struct GizmoArrowGeo
{
    float tip[3] = {};
    float head[2][3] = {};
};

GizmoArrowGeo BuildArrowGeo(const EditorCameraBasis &cam, const EditorGizmoPose &pose,
                            const EditorGizmoConfig &config, int32_t axis)
{
    GizmoArrowGeo geo;
    const float *adir = pose.axes[axis];
    const float *tup = pose.axes[(axis + 1) % 3];

    for (int k = 0; k < 3; k++)
    {
        geo.tip[k] = pose.origin[k] + config.arrowLength * adir[k];
    }

    // Scale wing bounds relative to Light Editor's 12 QU baseline so scaled gizmos keep the
    // same arrowhead silhouette regardless of model preview size.
    const float depth = (pose.origin[0] - cam.origin[0]) * cam.forward[0] +
                        (pose.origin[1] - cam.origin[1]) * cam.forward[1] +
                        (pose.origin[2] - cam.origin[2]) * cam.forward[2];
    const float scaleFactor = std::max(config.arrowLength / kReferenceArrowLength, 1e-3f);
    const float widthScale =
        std::clamp(depth * 0.003f, 0.4f * scaleFactor, 8.0f * scaleFactor);
    const float wingSpan = widthScale * config.arrowHeadBaseWidth;

    for (int side = 0; side < 2; side++)
    {
        const float sign = (side == 0) ? 1.0f : -1.0f;
        for (int k = 0; k < 3; k++)
        {
            geo.head[side][k] =
                geo.tip[k] - config.arrowLength * config.arrowHeadLengthFraction * adir[k] +
                sign * wingSpan * tup[k];
        }
    }

    return geo;
}

bool BuildArcPoints(const EditorCameraBasis &cam, const EditorGizmoPose &pose,
                    const EditorGizmoConfig &config, int32_t axis,
                    std::array<ImVec2, kArcPointCount> &outPts,
                    std::array<std::array<float, 3>, kArcPointCount> *outWorldPts = nullptr)
{
    const float arcRadius = config.arrowLength * config.arcRadiusScale;
    const float *u = pose.axes[(axis + 1) % 3];
    const float *v = pose.axes[(axis + 2) % 3];

    for (size_t i = 0; i < kArcPointCount; i++)
    {
        const float angle = (kArcSweepDeg * float(i) / float(kArcSegments)) * kDegToRad;
        const float cs = std::cos(angle);
        const float sn = std::sin(angle);
        const float p[3] = {
            pose.origin[0] + arcRadius * (cs * u[0] + sn * v[0]),
            pose.origin[1] + arcRadius * (cs * u[1] + sn * v[1]),
            pose.origin[2] + arcRadius * (cs * u[2] + sn * v[2]),
        };

        if (outWorldPts != nullptr)
        {
            (*outWorldPts)[i] = { p[0], p[1], p[2] };
        }
        if (!EditorTransformGizmo::ProjectWorldPoint(cam, p, outPts[i].x, outPts[i].y))
        {
            return false;
        }
    }

    return true;
}

void DrawRotationArc(ImDrawList *drawList, const EditorCameraBasis &cam,
                     const EditorGizmoPose &pose, const EditorGizmoConfig &config, int32_t axis,
                     ImU32 color)
{
    std::array<ImVec2, kArcPointCount> pts = {};
    if (!BuildArcPoints(cam, pose, config, axis, pts))
    {
        return;
    }

    drawList->AddPolyline(pts.data(), int(kArcPointCount), color, ImDrawFlags_None,
                          config.strokeThickness);

    const float arcRadius = config.arrowLength * config.arcRadiusScale;
    constexpr float kEndAngle = kArcSweepDeg * kDegToRad;
    constexpr float kHeadAngle = 28.0f * kDegToRad;
    const float headLen = arcRadius * 0.22f;

    const float *u = pose.axes[(axis + 1) % 3];
    const float *v = pose.axes[(axis + 2) % 3];
    const float ec = std::cos(kEndAngle);
    const float es = std::sin(kEndAngle);
    const float ch = std::cos(kHeadAngle);
    const float sh = std::sin(kHeadAngle);
    const float ex = pts[kArcPointCount - 1].x;
    const float ey = pts[kArcPointCount - 1].y;

    for (int i = 0; i < 2; i++)
    {
        const float side = (i == 0) ? 1.0f : -1.0f;
        float wing[3] = {};
        for (int k = 0; k < 3; k++)
        {
            const float radial = ec * u[k] + es * v[k];
            const float tangent = -es * u[k] + ec * v[k];
            wing[k] = pose.origin[k] + arcRadius * radial +
                      headLen * (-ch * tangent + side * sh * radial);
        }

        float wx = 0.0f;
        float wy = 0.0f;
        if (EditorTransformGizmo::ProjectWorldPoint(cam, wing, wx, wy))
        {
            drawList->AddLine(ImVec2(ex, ey), ImVec2(wx, wy), color, config.strokeThickness);
        }
    }
}

EditorGizmoHit HitTestAxisArrow(const EditorCameraBasis &cam, const EditorGizmoPose &pose,
                                const EditorGizmoConfig &config, int32_t axis, float cursorX,
                                float cursorY)
{
    float originX = 0.0f;
    float originY = 0.0f;
    const GizmoArrowGeo geo = BuildArrowGeo(cam, pose, config, axis);
    float tipX = 0.0f;
    float tipY = 0.0f;

    if (!EditorTransformGizmo::ProjectWorldPoint(cam, pose.origin, originX, originY) ||
        !EditorTransformGizmo::ProjectWorldPoint(cam, geo.tip, tipX, tipY))
    {
        return {};
    }

    const float dx = tipX - originX;
    const float dy = tipY - originY;
    const float pixelLength = std::hypot(dx, dy);
    if (pixelLength < 4.0f || config.arrowLength <= 1e-6f)
    {
        return {};
    }

    EditorGizmoHit hit;
    hit.part = EditorGizmoPart::Axis;
    hit.axis = axis;
    hit.distance = DistanceToSegment(cursorX, cursorY, originX, originY, tipX, tipY);
    hit.screenDir[0] = dx / pixelLength;
    hit.screenDir[1] = dy / pixelLength;
    hit.pixelsPerUnit = pixelLength / config.arrowLength;

    for (int side = 0; side < 2; side++)
    {
        float hx = 0.0f;
        float hy = 0.0f;
        if (EditorTransformGizmo::ProjectWorldPoint(cam, geo.head[side], hx, hy))
        {
            hit.distance = std::min(
                hit.distance, DistanceToSegment(cursorX, cursorY, tipX, tipY, hx, hy));
        }
    }

    return hit;
}

bool HitTestRotationArc(const EditorCameraBasis &cam, const EditorGizmoPose &pose,
                        const EditorGizmoConfig &config, int32_t axis, float cursorX,
                        float cursorY, float &outDist, float outPointWorld[3])
{
    std::array<ImVec2, kArcPointCount> pts = {};
    std::array<std::array<float, 3>, kArcPointCount> worldPts = {};
    if (!BuildArcPoints(cam, pose, config, axis, pts, &worldPts))
    {
        return false;
    }

    outDist = 1e30f;
    for (size_t i = 0; i + 1 < kArcPointCount; i++)
    {
        const float dx = pts[i + 1].x - pts[i].x;
        const float dy = pts[i + 1].y - pts[i].y;
        const float lenSq = dx * dx + dy * dy;
        const float t = (lenSq > 0.0f)
                            ? std::clamp(((cursorX - pts[i].x) * dx + (cursorY - pts[i].y) * dy) /
                                             lenSq,
                                         0.0f, 1.0f)
                            : 0.0f;
        const float d = std::hypot(cursorX - (pts[i].x + dx * t), cursorY - (pts[i].y + dy * t));
        if (d < outDist)
        {
            outDist = d;
            for (int k = 0; k < 3; k++)
            {
                outPointWorld[k] =
                    worldPts[i][k] + (worldPts[i + 1][k] - worldPts[i][k]) * t;
            }
        }
    }
    return true;
}

} // namespace

bool EditorTransformGizmo::ProjectWorldPoint(const EditorCameraBasis &cam, const float point[3],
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
    if (depth <= 1e-3f)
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

void EditorTransformGizmo::RotateVectorAroundAxis(const float axis[3], const float vec[3],
                                                  float degrees, float outVec[3])
{
    const float rad = degrees * kDegToRad;
    const float cs = std::cos(rad);
    const float sn = std::sin(rad);
    const float dot = axis[0] * vec[0] + axis[1] * vec[1] + axis[2] * vec[2];
    const float cross[3] = {
        axis[1] * vec[2] - axis[2] * vec[1],
        axis[2] * vec[0] - axis[0] * vec[2],
        axis[0] * vec[1] - axis[1] * vec[0],
    };

    for (int i = 0; i < 3; i++)
    {
        outVec[i] = vec[i] * cs + cross[i] * sn + axis[i] * dot * (1.0f - cs);
    }

    static constexpr float kFallback[3] = { 1.0f, 0.0f, 0.0f };
    NormalizeOrFallback(outVec, kFallback);
}

void EditorTransformGizmo::BuildSpotBasis(bool isSpot, const float direction[3],
                                          float outAxes[3][3])
{
    for (int a = 0; a < 3; a++)
    {
        outAxes[a][0] = (a == 0) ? 1.0f : 0.0f;
        outAxes[a][1] = (a == 1) ? 1.0f : 0.0f;
        outAxes[a][2] = (a == 2) ? 1.0f : 0.0f;
    }

    if (!isSpot)
    {
        return;
    }

    const float length = std::hypot(direction[0], direction[1]);
    if (length > 1e-6f)
    {
        outAxes[0][0] = direction[0] / length;
        outAxes[0][1] = direction[1] / length;
        outAxes[1][0] = -direction[1] / length;
        outAxes[1][1] = direction[0] / length;
    }
}

void EditorTransformGizmo::BuildNormalBasis(const float normal[3], float outAxes[3][3])
{
    static constexpr float kFallbackN[3] = { 0.0f, 0.0f, 1.0f };
    std::copy_n(normal, 3, outAxes[0]);
    NormalizeOrFallback(outAxes[0], kFallbackN);

    const float *n = outAxes[0];
    const float horiz = std::hypot(n[0], n[1]);
    if (horiz > 1e-5f)
    {
        outAxes[1][0] = -n[1] / horiz;
        outAxes[1][1] = n[0] / horiz;
        outAxes[1][2] = 0.0f;

        outAxes[2][0] = n[1] * outAxes[1][2] - n[2] * outAxes[1][1];
        outAxes[2][1] = n[2] * outAxes[1][0] - n[0] * outAxes[1][2];
        outAxes[2][2] = n[0] * outAxes[1][1] - n[1] * outAxes[1][0];
        static constexpr float kFallbackV[3] = { 0.0f, 1.0f, 0.0f };
        NormalizeOrFallback(outAxes[2], kFallbackV);
    }
    else
    {
        outAxes[1][0] = 0.0f;
        outAxes[1][1] = 1.0f;
        outAxes[1][2] = 0.0f;

        outAxes[2][0] = (n[2] >= 0.0f) ? -1.0f : 1.0f;
        outAxes[2][1] = 0.0f;
        outAxes[2][2] = 0.0f;
    }
}

EditorGizmoHit EditorTransformGizmo::HitTest(const EditorCameraBasis &cam,
                                             const EditorGizmoPose &pose,
                                             const EditorGizmoConfig &config, float cursorX,
                                             float cursorY) const
{
    float originX = 0.0f;
    float originY = 0.0f;
    if (!ProjectWorldPoint(cam, pose.origin, originX, originY))
    {
        return {};
    }

    if (config.centerGrabPixels > 0.0f)
    {
        const float originDist = std::hypot(cursorX - originX, cursorY - originY);
        if (originDist <= config.centerGrabPixels)
        {
            return { EditorGizmoPart::Center, -1, originDist, {}, 0.0f };
        }
    }

    EditorGizmoHit best;
    for (int32_t axis = 0; axis < 3; axis++)
    {
        const EditorGizmoHit ah = HitTestAxisArrow(cam, pose, config, axis, cursorX, cursorY);
        if (ah.part == EditorGizmoPart::Axis && ah.distance <= config.axisGrabPixels &&
            ah.distance < best.distance)
        {
            best = ah;
        }
    }

    for (int32_t axis = 0; axis < 3; axis++)
    {
        if ((config.rotationArcMask & uint8_t(1u << axis)) == 0u)
        {
            continue;
        }
        float arcDist = 0.0f;
        float arcWorldPt[3] = {};
        if (HitTestRotationArc(cam, pose, config, axis, cursorX, cursorY, arcDist, arcWorldPt) &&
            arcDist <= config.arcGrabPixels && arcDist < best.distance)
        {
            best.part = EditorGizmoPart::RotateArc;
            best.axis = axis;
            best.distance = arcDist;
            best.screenDir[0] = 0.0f;
            best.screenDir[1] = 0.0f;
            best.pixelsPerUnit = 0.0f;
            std::copy_n(arcWorldPt, 3, best.pointWorld);
        }
    }

    return best;
}

void EditorTransformGizmo::UpdateHover(const EditorCameraBasis &cam, const EditorGizmoPose &pose,
                                       const EditorGizmoConfig &config, float cursorX,
                                       float cursorY, bool uiWantsMouse, bool externalCenterActive)
{
    if (m_dragging)
    {
        m_hoverPart = m_dragPart;
        m_hoverAxis = m_dragAxis;
        return;
    }

    if (externalCenterActive)
    {
        m_hoverPart = EditorGizmoPart::Center;
        m_hoverAxis = -1;
        return;
    }

    m_hoverPart = EditorGizmoPart::None;
    m_hoverAxis = -1;
    if (uiWantsMouse)
    {
        return;
    }

    const EditorGizmoHit hit = HitTest(cam, pose, config, cursorX, cursorY);
    m_hoverPart = hit.part;
    m_hoverAxis = hit.axis;
}

void EditorTransformGizmo::ClearHover()
{
    m_hoverPart = EditorGizmoPart::None;
    m_hoverAxis = -1;
}

bool EditorTransformGizmo::BeginDrag(const EditorCameraBasis &cam, const EditorGizmoPose &pose,
                                     const EditorGizmoConfig &config, float cursorX,
                                     float cursorY, const float startDirWorld[3])
{
    const EditorGizmoHit hit = HitTest(cam, pose, config, cursorX, cursorY);
    if (hit.part == EditorGizmoPart::None || hit.part == EditorGizmoPart::Center || hit.axis < 0 ||
        hit.axis > 2)
    {
        return false;
    }

    m_dragging = true;
    m_dragPart = hit.part;
    m_dragAxis = hit.axis;
    m_hoverPart = hit.part;
    m_hoverAxis = hit.axis;
    m_dragStartCursor[0] = cursorX;
    m_dragStartCursor[1] = cursorY;
    std::copy_n(pose.axes[hit.axis], 3, m_dragAxisWorld);
    m_dragScreenDir[0] = hit.screenDir[0];
    m_dragScreenDir[1] = hit.screenDir[1];
    m_dragPixelsPerUnit = hit.pixelsPerUnit;
    m_dragSnapToInt = config.snapTranslationToInt;
    m_dragRotateDegPerPx = config.rotateDegreesPerPixel;

    static constexpr float kFallbackDir[3] = { 1.0f, 0.0f, 0.0f };
    if (startDirWorld != nullptr)
    {
        std::copy_n(startDirWorld, 3, m_dragStartDirWorld);
        NormalizeOrFallback(m_dragStartDirWorld, kFallbackDir);
    }
    else
    {
        std::copy_n(pose.axes[0], 3, m_dragStartDirWorld);
        NormalizeOrFallback(m_dragStartDirWorld, kFallbackDir);
    }

    if (hit.part == EditorGizmoPart::RotateArc)
    {
        if (!ProjectWorldPoint(cam, pose.origin, m_dragOriginScreen[0], m_dragOriginScreen[1]))
        {
            m_dragOriginScreen[0] = cursorX;
            m_dragOriginScreen[1] = cursorY;
        }
        m_dragAccumDeg = 0.0f;
        m_dragViewDotAxis = cam.forward[0] * m_dragAxisWorld[0] +
                            cam.forward[1] * m_dragAxisWorld[1] +
                            cam.forward[2] * m_dragAxisWorld[2];
        m_dragRotationEdgeOn = std::fabs(m_dragViewDotAxis) < 0.20f;
        m_dragLastCursorAngleRad =
            std::atan2(cursorY - m_dragOriginScreen[1], cursorX - m_dragOriginScreen[0]);

        m_dragArcTangentScreen[0] = (hit.axis == 1) ? 0.0f : 1.0f;
        m_dragArcTangentScreen[1] = (hit.axis == 1) ? 1.0f : 0.0f;
        const float rel[3] = {
            hit.pointWorld[0] - pose.origin[0],
            hit.pointWorld[1] - pose.origin[1],
            hit.pointWorld[2] - pose.origin[2],
        };
        float tangent3D[3] = {
            m_dragAxisWorld[1] * rel[2] - m_dragAxisWorld[2] * rel[1],
            m_dragAxisWorld[2] * rel[0] - m_dragAxisWorld[0] * rel[2],
            m_dragAxisWorld[0] * rel[1] - m_dragAxisWorld[1] * rel[0],
        };
        const float tLen = std::sqrt(tangent3D[0] * tangent3D[0] + tangent3D[1] * tangent3D[1] +
                                     tangent3D[2] * tangent3D[2]);
        if (tLen > 1e-5f)
        {
            const float step = std::max(0.25f, config.arrowLength * config.arcRadiusScale * 0.25f);
            const float p1[3] = {
                hit.pointWorld[0] + tangent3D[0] * (step / tLen),
                hit.pointWorld[1] + tangent3D[1] * (step / tLen),
                hit.pointWorld[2] + tangent3D[2] * (step / tLen),
            };
            float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
            if (ProjectWorldPoint(cam, hit.pointWorld, x0, y0) &&
                ProjectWorldPoint(cam, p1, x1, y1))
            {
                const float sLen = std::hypot(x1 - x0, y1 - y0);
                if (sLen > 1e-3f)
                {
                    m_dragArcTangentScreen[0] = (x1 - x0) / sLen;
                    m_dragArcTangentScreen[1] = (y1 - y0) / sLen;
                }
            }
        }
    }

    return true;
}

bool EditorTransformGizmo::ComputeDragTranslationWorld(float cursorX, float cursorY,
                                                       float outDeltaWorld[3]) const
{
    if (!m_dragging || m_dragPart != EditorGizmoPart::Axis || m_dragPixelsPerUnit <= 0.0f)
    {
        return false;
    }

    const float travelled = (cursorX - m_dragStartCursor[0]) * m_dragScreenDir[0] +
                            (cursorY - m_dragStartCursor[1]) * m_dragScreenDir[1];
    float units = travelled / m_dragPixelsPerUnit;
    if (m_dragSnapToInt)
    {
        units = std::round(units);
    }

    for (int k = 0; k < 3; k++)
    {
        outDeltaWorld[k] = units * m_dragAxisWorld[k];
    }
    return true;
}

bool EditorTransformGizmo::ComputeDragRotationDegrees(float cursorX, float cursorY,
                                                      float &outDeltaDeg)
{
    if (!m_dragging || m_dragPart != EditorGizmoPart::RotateArc)
    {
        return false;
    }

    if (m_dragRotationEdgeOn)
    {
        const float travelled = (cursorX - m_dragStartCursor[0]) * m_dragArcTangentScreen[0] +
                                (cursorY - m_dragStartCursor[1]) * m_dragArcTangentScreen[1];
        m_dragAccumDeg = travelled * m_dragRotateDegPerPx;
    }
    else
    {
        const float dx = cursorX - m_dragOriginScreen[0];
        const float dy = cursorY - m_dragOriginScreen[1];
        if (std::hypot(dx, dy) >= 6.0f)
        {
            const float curAngle = std::atan2(dy, dx);
            float dRad = curAngle - m_dragLastCursorAngleRad;
            while (dRad > kPi)
            {
                dRad -= 2.0f * kPi;
            }
            while (dRad <= -kPi)
            {
                dRad += 2.0f * kPi;
            }
            m_dragLastCursorAngleRad = curAngle;
            const float sign = (m_dragViewDotAxis >= 0.0f) ? 1.0f : -1.0f;
            m_dragAccumDeg += sign * dRad * (180.0f / kPi);
        }
    }

    outDeltaDeg = m_dragAccumDeg;
    return true;
}

bool EditorTransformGizmo::ComputeDragDirectionWorld(const float camForward[3], float cursorX,
                                                     float cursorY, float outDirWorld[3])
{
    (void)camForward;
    float deltaDeg = 0.0f;
    if (!ComputeDragRotationDegrees(cursorX, cursorY, deltaDeg))
    {
        return false;
    }

    RotateVectorAroundAxis(m_dragAxisWorld, m_dragStartDirWorld, deltaDeg, outDirWorld);
    return true;
}

void EditorTransformGizmo::EndDrag()
{
    m_dragging = false;
    m_dragPart = EditorGizmoPart::None;
    m_dragAxis = -1;
}

void EditorTransformGizmo::Draw(ImDrawList *drawList, const EditorCameraBasis &cam,
                                const EditorGizmoPose &pose, const EditorGizmoConfig &config) const
{
    if (drawList == nullptr)
    {
        return;
    }

    float originX = 0.0f;
    float originY = 0.0f;
    if (!ProjectWorldPoint(cam, pose.origin, originX, originY))
    {
        return;
    }

    const ImU32 hoverCol = ResolveHoverColor(config);
    for (int32_t axis = 0; axis < 3; axis++)
    {
        const GizmoArrowGeo geo = BuildArrowGeo(cam, pose, config, axis);
        float tipX = 0.0f;
        float tipY = 0.0f;
        if (!ProjectWorldPoint(cam, geo.tip, tipX, tipY))
        {
            continue;
        }

        const bool active = (m_hoverPart == EditorGizmoPart::Axis && m_hoverAxis == axis);
        const ImU32 color = active ? hoverCol : ResolveAxisColor(config, axis);
        drawList->AddLine(ImVec2(originX, originY), ImVec2(tipX, tipY), color,
                          config.strokeThickness);

        for (int side = 0; side < 2; side++)
        {
            float headX = 0.0f;
            float headY = 0.0f;
            if (ProjectWorldPoint(cam, geo.head[side], headX, headY))
            {
                drawList->AddLine(ImVec2(tipX, tipY), ImVec2(headX, headY), color,
                                  config.strokeThickness);
            }
        }
    }

    for (int32_t axis = 0; axis < 3; axis++)
    {
        if ((config.rotationArcMask & uint8_t(1u << axis)) == 0u)
        {
            continue;
        }
        const bool active = (m_hoverPart == EditorGizmoPart::RotateArc && m_hoverAxis == axis);
        const ImU32 color = active ? hoverCol : ResolveAxisColor(config, axis);
        DrawRotationArc(drawList, cam, pose, config, axis, color);
    }
}

std::string EditorTransformGizmo::FormatAxesLog(const EditorCameraBasis &cam,
                                                const EditorGizmoPose &pose,
                                                const EditorGizmoConfig &config) const
{
    float originX = 0.0f;
    float originY = 0.0f;
    if (!ProjectWorldPoint(cam, pose.origin, originX, originY))
    {
        return {};
    }

    std::string axes;
    for (int32_t axis = 0; axis < 3; axis++)
    {
        const float tip[3] = {
            pose.origin[0] + config.arrowLength * pose.axes[axis][0],
            pose.origin[1] + config.arrowLength * pose.axes[axis][1],
            pose.origin[2] + config.arrowLength * pose.axes[axis][2],
        };
        float tipX = 0.0f;
        float tipY = 0.0f;
        if (ProjectWorldPoint(cam, tip, tipX, tipY))
        {
            axes += " " + std::to_string(axis) + " " + std::to_string(int32_t(originX)) + "," +
                    std::to_string(int32_t(originY)) + " " + std::to_string(int32_t(tipX)) + "," +
                    std::to_string(int32_t(tipY));
        }
    }
    return axes;
}

namespace legacy_gizmo_detail
{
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

struct LegacyGizmoArrowGeo
{
    float tip[3] = {};
    float head[2][3] = {};
};

LegacyGizmoArrowGeo BuildGizmoArrowGeo(const EditorCameraBasis &cam, const EditorGizmoBasis &basis,
                                 int32_t axis)
{
    LegacyGizmoArrowGeo geo;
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
    const LegacyGizmoArrowGeo geo = BuildGizmoArrowGeo(cam, basis, axis);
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
} // namespace legacy_gizmo_detail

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
    using namespace legacy_gizmo_detail;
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
        const LegacyGizmoArrowGeo geo = BuildGizmoArrowGeo(cam, basis, axis);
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
    using namespace legacy_gizmo_detail;
    float originX = 0.0f;
    float originY = 0.0f;
    if (!ProjectEditorGizmoWorldPoint(cam, basis.origin, originX, originY))
    {
        return {};
    }

    const float originDist = std::hypot(cursorX - originX, cursorY - originY);
    if (originDist <= kEditorGizmoCenterGrabPixels)
    {
        EditorGizmoHit centerHit{};
        centerHit.part = EditorGizmoPart::Center;
        centerHit.distance = originDist;
        return centerHit;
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
