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

#include <qray/entity_effects.h>

#include "EditorSpatial.h"

#include <algorithm>
#include <cmath>
#include <cstring>

// Shared coordinate-frame math between the Entity FX preview runtime, the preview model upload,
// the viewport wireframe overlays, and the 3D transform gizmo.

inline float ComputeStablePreviewModelRadius(const EditorPreviewModel &model)
{
    float maxRadius = 1.0f;
    for (const EditorPreviewModelFrame &f : model.frames)
    {
        maxRadius = std::max(maxRadius, f.radius);
    }
    return maxRadius;
}

struct EntityFxPreviewFrame
{
    bool valid = false;
    bool hasModel = false;
    float worldCenter[3] = {};
    float entityOriginUnits[3] = {};
    float motionOffsetUnits[3] = {};
    float frameCenterRaw[3] = {};
    float rotation[3][3] = {
        { 1.0f, 0.0f, 0.0f },
        { 0.0f, 1.0f, 0.0f },
        { 0.0f, 0.0f, 1.0f },
    };
    float forward[3] = { 1.0f, 0.0f, 0.0f };
    float left[3] = { 0.0f, 1.0f, 0.0f };
    float up[3] = { 0.0f, 0.0f, 1.0f };
    float visualScale = 1.0f;
};

struct EntityFxSlotWorldPose
{
    float originUnits[3] = {};
    float dirWorld[3] = { 1.0f, 0.0f, 0.0f };
    float axesWorld[3][3] = {
        { 1.0f, 0.0f, 0.0f },
        { 0.0f, 1.0f, 0.0f },
        { 0.0f, 0.0f, 1.0f },
    };
};

inline void ComputeEntityFxOrbitRotation(const EditorCameraBasis &cam, float yaw, float pitch,
                                         float outRotation[3][3])
{
    const float col0[3] = { -cam.forward[0], -cam.forward[1], -cam.forward[2] };
    const float col1[3] = { cam.right[0], cam.right[1], cam.right[2] };
    const float col2[3] = { cam.up[0], cam.up[1], cam.up[2] };

    const float cy = std::cos(yaw);
    const float sy = std::sin(yaw);
    const float cp = std::cos(pitch);
    const float sp = std::sin(pitch);

    const float r[3][3] = {
        { cp * cy, -cp * sy, sp },
        { sy, cy, 0.0f },
        { -sp * cy, sp * sy, cp },
    };

    for (int row = 0; row < 3; ++row)
    {
        for (int col = 0; col < 3; ++col)
        {
            outRotation[row][col] =
                col0[row] * r[0][col] + col1[row] * r[1][col] + col2[row] * r[2][col];
        }
    }
}

inline float ComputeScreenRelativeWorldUnits(const EditorCameraBasis &cam,
                                             const float originUnits[3], float desiredPixels)
{
    const float rel[3] = {
        originUnits[0] - cam.origin[0],
        originUnits[1] - cam.origin[1],
        originUnits[2] - cam.origin[2],
    };
    const float depth = std::max(
        rel[0] * cam.forward[0] + rel[1] * cam.forward[1] + rel[2] * cam.forward[2], 0.5f);
    const float tanY = std::max(cam.tanHalfFovY, 0.05f);
    const float viewH = std::max(cam.viewportHeight, 1.0f);
    return desiredPixels * depth * tanY / (0.5f * viewH);
}

inline float ComputeEntityFxGizmoArrowLength(const EditorCameraBasis &cam,
                                             const float originUnits[3])
{
    (void)cam.viewportHeight;
    constexpr float kDesiredRingDiameterPx = 200.0f;
    constexpr float kArcRadiusScale = 1.15f;
    constexpr float kDesiredArrowPixels = (0.5f * kDesiredRingDiameterPx) / kArcRadiusScale;
    return ComputeScreenRelativeWorldUnits(cam, originUnits, kDesiredArrowPixels);
}

inline EntityFxPreviewFrame BuildEntityFxPreviewFrame(const float centerUnits[3], float modelScale,
                                                      const float rotation[3][3],
                                                      const float frameCenterRaw[3],
                                                      const float motionOffsetUnits[3],
                                                      bool hasModel)
{
    EntityFxPreviewFrame frame;
    frame.valid = true;
    frame.hasModel = hasModel;
    frame.visualScale = hasModel ? std::max(modelScale, 1e-4f) : 1.0f;
    std::copy_n(motionOffsetUnits, 3, frame.motionOffsetUnits);
    std::copy_n(frameCenterRaw, 3, frame.frameCenterRaw);
    std::memcpy(frame.rotation, rotation, sizeof(frame.rotation));
    const float scaledRaw[3] = {
        frameCenterRaw[0] * frame.visualScale,
        frameCenterRaw[1] * frame.visualScale,
        frameCenterRaw[2] * frame.visualScale,
    };
    for (int a = 0; a < 3; ++a)
    {
        frame.worldCenter[a] = centerUnits[a] + frame.motionOffsetUnits[a];
        frame.forward[a] = rotation[a][0];
        frame.left[a] = rotation[a][1];
        frame.up[a] = rotation[a][2];
        const float rotatedCenter = rotation[a][0] * scaledRaw[0] +
                                    rotation[a][1] * scaledRaw[1] +
                                    rotation[a][2] * scaledRaw[2];
        frame.entityOriginUnits[a] = frame.worldCenter[a] - rotatedCenter;
    }
    return frame;
}

inline void NormalizeEntityFxVec3(const float v[3], const float fallback[3], float out[3])
{
    const float len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (len > 1e-6f)
    {
        out[0] = v[0] / len;
        out[1] = v[1] / len;
        out[2] = v[2] / len;
    }
    else
    {
        std::copy_n(fallback, 3, out);
    }
}

inline void RotateEntityFxWorldToLocal(const float rot[3][3], const float worldVec[3],
                                       float outLocal[3])
{
    outLocal[0] = rot[0][0] * worldVec[0] + rot[1][0] * worldVec[1] + rot[2][0] * worldVec[2];
    outLocal[1] = rot[0][1] * worldVec[0] + rot[1][1] * worldVec[1] + rot[2][1] * worldVec[2];
    outLocal[2] = rot[0][2] * worldVec[0] + rot[1][2] * worldVec[1] + rot[2][2] * worldVec[2];
}

inline EntityFxSlotWorldPose ComputeEntityFxSlotWorldPose(const EntityFxPreviewFrame &frame,
                                                          const qray::fx::EffectBinding &binding,
                                                          const qray::fx::EffectSlot &slot,
                                                          const float velocityMeters[3])
{
    EntityFxSlotWorldPose pose;
    const float scaleUnits = frame.visualScale * kEditorUnitsPerMeter * binding.scale;
    if (slot.offsetSpace == qray::fx::EffectOffsetSpace::Local)
    {
        for (int row = 0; row < 3; ++row)
        {
            pose.originUnits[row] =
                frame.entityOriginUnits[row] +
                scaleUnits * (frame.forward[row] * slot.offset[0] +
                              frame.left[row] * slot.offset[1] + frame.up[row] * slot.offset[2]);
        }
        for (int a = 0; a < 3; ++a)
        {
            pose.axesWorld[0][a] = frame.forward[a];
            pose.axesWorld[1][a] = frame.left[a];
            pose.axesWorld[2][a] = frame.up[a];
        }
    }
    else
    {
        for (int row = 0; row < 3; ++row)
        {
            pose.originUnits[row] = frame.entityOriginUnits[row] + scaleUnits * slot.offset[row];
        }
    }

    const float d[3] = { slot.direction[0], slot.direction[1], slot.direction[2] };
    const float vel[3] = { velocityMeters ? velocityMeters[0] : 0.0f,
                           velocityMeters ? velocityMeters[1] : 0.0f,
                           velocityMeters ? velocityMeters[2] : 0.0f };
    switch (slot.directionMode)
    {
    case qray::fx::EffectDirectionMode::Velocity:
        NormalizeEntityFxVec3(vel, frame.forward, pose.dirWorld);
        break;
    case qray::fx::EffectDirectionMode::ReverseVelocity:
    {
        const float negVel[3] = { -vel[0], -vel[1], -vel[2] };
        const float negFwd[3] = { -frame.forward[0], -frame.forward[1], -frame.forward[2] };
        NormalizeEntityFxVec3(negVel, negFwd, pose.dirWorld);
        break;
    }
    case qray::fx::EffectDirectionMode::SurfaceNormal:
        std::copy_n(frame.forward, 3, pose.dirWorld);
        break;
    case qray::fx::EffectDirectionMode::World:
    {
        const float worldFallback[3] = { 0.0f, 0.0f, 1.0f };
        NormalizeEntityFxVec3(d, worldFallback, pose.dirWorld);
        break;
    }
    case qray::fx::EffectDirectionMode::Local:
    default:
    {
        const float worldDir[3] = {
            frame.forward[0] * d[0] + frame.left[0] * d[1] + frame.up[0] * d[2],
            frame.forward[1] * d[0] + frame.left[1] * d[1] + frame.up[1] * d[2],
            frame.forward[2] * d[0] + frame.left[2] * d[1] + frame.up[2] * d[2],
        };
        NormalizeEntityFxVec3(worldDir, frame.forward, pose.dirWorld);
        break;
    }
    }
    return pose;
}
