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

#include "Scene.h"

struct ImDrawList;

inline constexpr float kEditorGizmoLengthUnits = 12.0f;
inline constexpr float kEditorGizmoArcRadius = kEditorGizmoLengthUnits * 1.2f;
inline constexpr float kEditorGizmoGrabPixels = 10.0f;
inline constexpr float kEditorGizmoCenterGrabPixels = 10.0f;
inline constexpr float kEditorGizmoArcGrabPixels = 10.0f;
inline constexpr float kEditorGizmoClickPixels = 2.0f;

enum class EditorGizmoPart
{
    None,
    Center,
    Axis,
    Arc,
};

struct EditorGizmoBasis
{
    float origin[3] = {};
    float axes[3][3] = {
        { 1.0f, 0.0f, 0.0f },
        { 0.0f, 1.0f, 0.0f },
        { 0.0f, 0.0f, 1.0f },
    };
};

struct EditorGizmoHit
{
    EditorGizmoPart part = EditorGizmoPart::None;
    int32_t axis = -1;
    float distance = 1e30f;
    float dir[2] = {};
    float pixelsPerUnit = 0.0f;
    float arcTangent[2] = {};
};

bool ProjectEditorGizmoWorldPoint(const EditorCameraBasis &cam, const float point[3],
                                  float &outX, float &outY);

void DrawEditorGizmo(ImDrawList *drawList, const EditorCameraBasis &cam,
                     const EditorGizmoBasis &basis, uint8_t arcAxisMask,
                     EditorGizmoPart hoverPart, int32_t hoverAxis);

EditorGizmoHit HitTestEditorGizmo(const EditorCameraBasis &cam, const EditorGizmoBasis &basis,
                                  uint8_t arcAxisMask, float cursorX, float cursorY);
