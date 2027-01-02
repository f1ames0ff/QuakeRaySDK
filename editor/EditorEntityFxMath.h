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
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

// Shared coordinate-frame math between the Entity FX preview runtime, the preview model upload,
// the viewport wireframe overlays, and the 3D transform gizmo.

inline bool ShouldAppendEntityFxBuiltInCatalog(const EditorFormatAdapter *adapter)
{
    return adapter == nullptr || adapter->populateEffectCatalog == nullptr;
}

inline std::vector<std::string> CollectEntityFxBaseGameDirs()
{
    std::vector<std::string> baseDirs;
    if (const EditorFormatAdapter *adapter = GetEditorFormatAdapter();
        adapter != nullptr && !adapter->extraBaseGameDirs.empty())
    {
        for (const std::string &dir : adapter->extraBaseGameDirs)
        {
            if (!dir.empty())
            {
                baseDirs.push_back(dir);
            }
        }
    }
    if (baseDirs.empty())
    {
        baseDirs.emplace_back("id1");
    }
    return baseDirs;
}

inline std::string ResolveEditorBaseEffectsYamlPath(const std::string &activePath,
                                                    const std::string &gamePath,
                                                    const std::string &initialGamePath)
{
    const std::vector<std::string> baseDirs = CollectEntityFxBaseGameDirs();
    std::vector<std::filesystem::path> candidates;
    if (!gamePath.empty())
    {
        const std::filesystem::path gp = std::filesystem::path(gamePath).lexically_normal();
        for (const std::string &dir : baseDirs)
        {
            candidates.push_back(gp.parent_path() / dir / "qray.effects.yaml");
            candidates.push_back(gp.parent_path().parent_path() / dir / "qray.effects.yaml");
        }
    }
    if (!initialGamePath.empty())
    {
        const std::filesystem::path igp =
            std::filesystem::path(initialGamePath).lexically_normal();
        for (const std::string &dir : baseDirs)
        {
            candidates.push_back(igp / dir / "qray.effects.yaml");
        }
        candidates.push_back(igp / "qray.effects.yaml");
    }
    std::error_code activeEc;
    const std::filesystem::path activeNorm =
        activePath.empty() ? std::filesystem::path{}
                           : std::filesystem::weakly_canonical(activePath, activeEc);
    for (const std::filesystem::path &cand : candidates)
    {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(cand, ec))
        {
            continue;
        }
        std::error_code cEc;
        const std::filesystem::path cnorm = std::filesystem::weakly_canonical(cand, cEc);
        if (cEc || activeEc || activeNorm.empty() || cnorm != activeNorm)
        {
            return cand.string();
        }
    }
    return {};
}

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
    frame.visualScale = std::max(modelScale, 1e-4f);
    std::copy_n(motionOffsetUnits, 3, frame.motionOffsetUnits);
    std::copy_n(frameCenterRaw, 3, frame.frameCenterRaw);
    std::memcpy(frame.rotation, rotation, sizeof(frame.rotation));
    const float scaledRaw[3] = {
        hasModel ? frameCenterRaw[0] * frame.visualScale : 0.0f,
        hasModel ? frameCenterRaw[1] * frame.visualScale : 0.0f,
        hasModel ? frameCenterRaw[2] * frame.visualScale : 0.0f,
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

inline constexpr uint64_t kEntityFxLevelEntityBaseInstanceId = 0x30000000ull;

struct EditorLevelEntityFxCollectOptions
{
    bool showDynamicLevelEntities = true;
    uint32_t categoryMask = 0xFFFFFFFFu;
};

inline bool IsLevelEntityVisibleForEffects(const EditorLevelEntity &ent,
                                           const EditorLevelEntityFxCollectOptions &opts)
{
    if (!ent.isDynamic || ent.bakedIntoWorld)
    {
        return true;
    }
    if (!opts.showDynamicLevelEntities)
    {
        return false;
    }
    const uint32_t bit = uint32_t(ent.category);
    return bit < 32u && (opts.categoryMask & (1u << bit)) != 0u;
}

inline uint64_t MakeLevelEntityFxInstanceId(size_t entityIndex, size_t partIndexPlusOne)
{
    return kEntityFxLevelEntityBaseInstanceId | (uint64_t(entityIndex) << 16u) |
           (uint64_t(partIndexPlusOne) & 0xFFFFull);
}

inline bool EndsWithPrtExtension(std::string_view path)
{
    if (path.size() < 4u)
    {
        return false;
    }
    const std::string_view ext = path.substr(path.size() - 4u);
    return ext[0] == '.' &&
           std::tolower(static_cast<unsigned char>(ext[1])) == 'p' &&
           std::tolower(static_cast<unsigned char>(ext[2])) == 'r' &&
           std::tolower(static_cast<unsigned char>(ext[3])) == 't';
}

inline void FillEntityObservationTransformFromRotation(const float originUnits[3],
                                                       const float rotation[3][3],
                                                       qray::fx::EntityObservation &outObs)
{
    for (int a = 0; a < 3; ++a)
    {
        outObs.origin[a] = originUnits[a] / kEditorUnitsPerMeter;
        outObs.prevOrigin[a] = outObs.origin[a];
    }
    const float rawFwd[3] = { rotation[0][0], rotation[1][0], rotation[2][0] };
    const float rawLeft[3] = { rotation[0][1], rotation[1][1], rotation[2][1] };
    const float rawUp[3] = { rotation[0][2], rotation[1][2], rotation[2][2] };
    const float fbFwd[3] = { 1.0f, 0.0f, 0.0f };
    const float fbLeft[3] = { 0.0f, 1.0f, 0.0f };
    const float fbUp[3] = { 0.0f, 0.0f, 1.0f };
    NormalizeEntityFxVec3(rawFwd, fbFwd, outObs.forward);
    NormalizeEntityFxVec3(rawLeft, fbLeft, outObs.left);
    NormalizeEntityFxVec3(rawUp, fbUp, outObs.up);
    outObs.transformValid = true;
}

inline void AppendPartlessLevelEntityFxObservation(
    const EditorScene &scene, const qray::fx::EntityEffectsRuntime &fxRuntime, size_t entIdx,
    const EditorLevelEntity &ent, std::vector<qray::fx::EntityObservation> &outObs)
{
    if (ent.className.empty() ||
        !fxRuntime.HasBindingFor(qray::fx::EffectBindingSection::EntityFx, ent.className.c_str(),
                                 nullptr, nullptr))
    {
        return;
    }
    qray::fx::EntityObservation o = {};
    o.instanceId = MakeLevelEntityFxInstanceId(entIdx, 0u);
    o.classname = ent.className.c_str();
    FillEntityObservationTransformFromRotation(ent.origin, ent.rotation, o);
    o.radius = 0.25f;
    const uint32_t cluster = ResolveEditorLightCluster(scene, ent.origin);
    o.cluster = cluster == QR_CLUSTER_NONE ? 0u : cluster;
    o.isStatic = !ent.isDynamic || ent.bakedIntoWorld;
    outObs.push_back(o);
}

inline void AppendPartLevelEntityFxObservations(
    const EditorScene &scene, const qray::fx::EntityEffectsRuntime &fxRuntime, size_t entIdx,
    const EditorLevelEntity &ent, std::vector<qray::fx::EntityObservation> &outObs)
{
    bool consumedClassname = false;
    for (size_t partIdx = 0u; partIdx < ent.parts.size(); ++partIdx)
    {
        const EditorLevelEntityPart &part = ent.parts[partIdx];
        if (part.hidden)
        {
            continue;
        }
        const char *clsPtr =
            (!consumedClassname && !ent.className.empty()) ? ent.className.c_str() : nullptr;
        consumedClassname = true;
        const char *mdlPtr = part.modelPath.empty() ? nullptr : part.modelPath.c_str();
        const char *declPtr =
            (mdlPtr != nullptr && EndsWithPrtExtension(part.modelPath)) ? mdlPtr : nullptr;
        if (!fxRuntime.HasBindingFor(qray::fx::EffectBindingSection::EntityFx, clsPtr, mdlPtr,
                                     declPtr))
        {
            continue;
        }
        qray::fx::EntityObservation o = {};
        o.instanceId = MakeLevelEntityFxInstanceId(entIdx, partIdx + 1u);
        o.classname = clsPtr;
        o.model = mdlPtr;
        o.particleDecl = declPtr;
        FillEntityObservationTransformFromRotation(part.origin, part.rotation, o);
        o.radius = std::max(0.05f, 0.25f * std::fabs(part.scale));
        const uint32_t cluster = ResolveEditorLightCluster(scene, part.origin);
        o.cluster = cluster == QR_CLUSTER_NONE ? 0u : cluster;
        o.isStatic = !ent.isDynamic || ent.bakedIntoWorld;
        outObs.push_back(o);
    }
}

inline void CollectLevelEntityFxObservations(
    const EditorScene &scene, const qray::fx::EntityEffectsRuntime &fxRuntime,
    const EditorLevelEntityFxCollectOptions &opts, std::vector<qray::fx::EntityObservation> &outObs)
{
    for (size_t entIdx = 0u; entIdx < scene.levelEntities.size(); ++entIdx)
    {
        const EditorLevelEntity &ent = scene.levelEntities[entIdx];
        if (!IsLevelEntityVisibleForEffects(ent, opts))
        {
            continue;
        }
        if (ent.parts.empty())
        {
            AppendPartlessLevelEntityFxObservation(scene, fxRuntime, entIdx, ent, outObs);
        }
        else
        {
            AppendPartLevelEntityFxObservations(scene, fxRuntime, entIdx, ent, outObs);
        }
    }
}
