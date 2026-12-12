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

#include <cstdint>
#include <string>

#include "Scene.h"

struct ImDrawList;

inline constexpr float kEditorGizmoLengthUnits = 12.0f;
inline constexpr float kEditorGizmoArcRadius = kEditorGizmoLengthUnits * 1.2f;
inline constexpr float kEditorGizmoGrabPixels = 10.0f;
inline constexpr float kEditorGizmoCenterGrabPixels = 10.0f;
inline constexpr float kEditorGizmoArcGrabPixels = 10.0f;
inline constexpr float kEditorGizmoClickPixels = 2.0f;

enum class EditorGizmoPart : uint8_t
{
    None = 0,
    Center,
    Axis,
    Arc,
    RotateArc = Arc,
};

struct EditorGizmoConfig
{
    float arrowLength = 12.0f;
    float arcRadiusScale = 1.2f;
    float axisGrabPixels = 10.0f;
    float centerGrabPixels = 10.0f; // <= 0 disables center hit-testing
    float arcGrabPixels = 10.0f;
    float strokeThickness = 6.0f;
    float arrowHeadLengthFraction = 0.28f;
    float arrowHeadBaseWidth = 6.0f;
    float rotateDegreesPerPixel = 0.5f;
    bool snapTranslationToInt = true;
    uint8_t rotationArcMask = 0u; // bit k enables a 300-deg rotation arc around axes[k]
    uint32_t hoverColor = 0u;     // 0 -> default yellow
    uint32_t axisColors[3] = { 0u, 0u, 0u }; // 0 -> default RGB
};

struct EditorGizmoPose
{
    float origin[3] = {};
    float axes[3][3] = {
        { 1.0f, 0.0f, 0.0f },
        { 0.0f, 1.0f, 0.0f },
        { 0.0f, 0.0f, 1.0f },
    };
};

using EditorGizmoBasis = EditorGizmoPose;

struct EditorGizmoHit
{
    EditorGizmoPart part = EditorGizmoPart::None;
    int32_t axis = -1;
    float distance = 1e30f;
    float dir[2] = {};
    float screenDir[2] = {};
    float pixelsPerUnit = 0.0f;
    float arcTangent[2] = {};
    float pointWorld[3] = {};
};

// Reusable 3D viewport transform gizmo (translation axis arrows + optional rotation arcs),
// extracted from the Light Editor and shared across Light Editor and Physics Editor.
class EditorTransformGizmo
{
public:
    static bool ProjectWorldPoint(const EditorCameraBasis &cam, const float point[3], float &outX,
                                  float &outY);
    static void RotateVectorAroundAxis(const float axis[3], const float vec[3], float degrees,
                                       float outVec[3]);
    static void BuildSpotBasis(bool isSpot, const float direction[3], float outAxes[3][3]);
    static void BuildNormalBasis(const float normal[3], float outAxes[3][3]);

    EditorGizmoHit HitTest(const EditorCameraBasis &cam, const EditorGizmoPose &pose,
                           const EditorGizmoConfig &config, float cursorX, float cursorY) const;
    void UpdateHover(const EditorCameraBasis &cam, const EditorGizmoPose &pose,
                     const EditorGizmoConfig &config, float cursorX, float cursorY,
                     bool uiWantsMouse, bool externalCenterActive = false);
    void ClearHover();

    bool BeginDrag(const EditorCameraBasis &cam, const EditorGizmoPose &pose,
                   const EditorGizmoConfig &config, float cursorX, float cursorY,
                   const float startDirWorld[3] = nullptr);
    bool ComputeDragTranslationWorld(float cursorX, float cursorY, float outDeltaWorld[3]) const;
    bool ComputeDragRotationDegrees(float cursorX, float cursorY, float &outDeltaDeg);
    bool ComputeDragDirectionWorld(const float camForward[3], float cursorX, float cursorY,
                                   float outDirWorld[3]);
    void EndDrag();

    void Draw(ImDrawList *drawList, const EditorCameraBasis &cam, const EditorGizmoPose &pose,
              const EditorGizmoConfig &config) const;
    std::string FormatAxesLog(const EditorCameraBasis &cam, const EditorGizmoPose &pose,
                              const EditorGizmoConfig &config) const;

    bool IsDragging() const { return m_dragging; }
    bool IsDraggingRotation() const
    {
        return m_dragging && m_dragPart == EditorGizmoPart::RotateArc;
    }
    EditorGizmoPart DragPart() const { return m_dragPart; }
    int32_t DragAxis() const { return m_dragAxis; }
    EditorGizmoPart HoverPart() const { return m_hoverPart; }
    int32_t HoverAxis() const { return m_hoverAxis; }
    const float *DragAxisWorld() const { return m_dragAxisWorld; }
    const float *DragStartDirWorld() const { return m_dragStartDirWorld; }

private:
    EditorGizmoPart m_hoverPart = EditorGizmoPart::None;
    int32_t m_hoverAxis = -1;

    bool m_dragging = false;
    EditorGizmoPart m_dragPart = EditorGizmoPart::None;
    int32_t m_dragAxis = -1;
    float m_dragAxisWorld[3] = {};
    float m_dragStartDirWorld[3] = { 1.0f, 0.0f, 0.0f };
    float m_dragStartCursor[2] = {};
    float m_dragScreenDir[2] = {};
    float m_dragPixelsPerUnit = 0.0f;
    bool m_dragSnapToInt = true;
    float m_dragRotateDegPerPx = 0.5f;
    float m_dragOriginScreen[2] = {};
    float m_dragLastCursorAngleRad = 0.0f;
    float m_dragAccumDeg = 0.0f;
    float m_dragViewDotAxis = 1.0f;
    bool m_dragRotationEdgeOn = false;
    float m_dragArcTangentScreen[2] = { 1.0f, 0.0f };
};

bool ProjectEditorGizmoWorldPoint(const EditorCameraBasis &cam, const float point[3],
                                  float &outX, float &outY);

void DrawEditorGizmo(ImDrawList *drawList, const EditorCameraBasis &cam,
                     const EditorGizmoBasis &basis, uint8_t arcAxisMask,
                     EditorGizmoPart hoverPart, int32_t hoverAxis);

EditorGizmoHit HitTestEditorGizmo(const EditorCameraBasis &cam, const EditorGizmoBasis &basis,
                                  uint8_t arcAxisMask, float cursorX, float cursorY);
