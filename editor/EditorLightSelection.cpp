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

#include "EditorLightSelection.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <unordered_set>

namespace
{

bool FloatNear(float a, float b, float eps = 1e-4f)
{
    return std::fabs(a - b) <= eps;
}

bool ColorNear(const float a[3], const float b[3])
{
    return FloatNear(a[0], b[0], 1e-3f) && FloatNear(a[1], b[1], 1e-3f) &&
           FloatNear(a[2], b[2], 1e-3f);
}

void NormalizeDirVec3(float vec[3])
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
        vec[0] = 0.0f;
        vec[1] = 0.0f;
        vec[2] = 1.0f;
    }
}

void MergeSortedUnique(std::vector<int32_t> &target, const std::vector<int32_t> *existing)
{
    if (existing != nullptr)
    {
        target.insert(target.end(), existing->begin(), existing->end());
    }
    std::sort(target.begin(), target.end());
    target.erase(std::unique(target.begin(), target.end()), target.end());
}

bool IsGroupEditEmitter(const EditorLight &l, bool isCustom)
{
    return !isCustom && l.emitterUniqueID != 0 && l.groupEdit;
}

int32_t EffectiveLightStyleIndex(const EditorLight &l, bool isCustom)
{
    if (!isCustom && l.emitterUniqueID != 0 && !l.hasStyle)
    {
        return 0;
    }
    return std::clamp(l.style, 0, kEditorStyleCount - 1) + 1;
}

void AccumulateLightCounts(const EditorLight &l, bool isCustom, MultiLightAggregate &agg)
{
    agg.count++;
    if (isCustom)
    {
        agg.customCount++;
    }
    else if (l.emitterUniqueID != 0)
    {
        agg.emitterCount++;
    }
    else
    {
        agg.mapEntityCount++;
    }

    agg.anyHasOffset = agg.anyHasOffset || l.hasOffset;
    agg.anySpot = agg.anySpot || l.spot;
    agg.anyLightShafts = agg.anyLightShafts || l.lightShafts;
    agg.anyHeatHaze = agg.anyHeatHaze || l.heatHaze;
}

void InitLightAggregateFromFirst(const EditorLight &l, bool isCustom, MultiLightAggregate &agg)
{
    agg.enabled = l.enabled;
    std::copy_n(l.position, 3, agg.position);
    agg.hasOffset = l.hasOffset;
    std::copy_n(l.offset, 3, agg.offset);
    agg.radiusUnits = l.radius;
    agg.intensity = l.intensity;
    std::copy_n(l.tint, 3, agg.tint);
    agg.styleIndex = EffectiveLightStyleIndex(l, isCustom);
    agg.style = agg.styleIndex > 0 ? (agg.styleIndex - 1) : -1;
    agg.spot = l.spot;
    std::copy_n(l.direction, 3, agg.direction);
    agg.angleInner = l.angleInner;
    agg.angleOuter = l.angleOuter;
    agg.lightShafts = l.lightShafts;
    agg.lightShaftsPower = l.lightShaftsPower;
    agg.lightShaftsDistance = l.lightShaftsDistance;
    agg.lightShaftsFalloff = l.lightShaftsFalloff;
    agg.heatHaze = l.heatHaze;
    agg.heatHazeStrength = l.heatHazeStrength;
    agg.heatHazeRadius = l.heatHazeRadius;
    agg.heatHazeHeight = l.heatHazeHeight;
    agg.forceRasterize = l.forceRasterize;
}

void AccumulateLightDirection(const EditorLight &l, bool isCustom,
                              const EditorLight *&firstDirLight, MultiLightAggregate &agg)
{
    if (IsGroupEditEmitter(l, isCustom))
    {
        return;
    }
    if (firstDirLight == nullptr)
    {
        firstDirLight = &l;
        std::copy_n(l.direction, 3, agg.direction);
        return;
    }
    for (int axis = 0; axis < 3; ++axis)
    {
        if (!FloatNear(l.direction[axis], firstDirLight->direction[axis]))
        {
            agg.mixedDirectionAxes |= uint8_t(1u << axis);
        }
    }
}

void CompareLightRadiometryDiffs(const EditorLight &l, const EditorLight &first, bool isCustom,
                                 MultiLightAggregate &agg)
{
    agg.mixedEnabled = agg.mixedEnabled || (l.enabled != first.enabled);
    agg.mixedHasOffset = agg.mixedHasOffset || (l.hasOffset != first.hasOffset);
    agg.mixedRadius = agg.mixedRadius || !FloatNear(l.radius, first.radius);
    agg.mixedIntensity = agg.mixedIntensity || !FloatNear(l.intensity, first.intensity);
    agg.mixedColor = agg.mixedColor || !ColorNear(l.tint, first.tint);
    if (EffectiveLightStyleIndex(l, isCustom) != agg.styleIndex)
    {
        agg.mixedStyle = true;
    }
    agg.mixedForceRasterize = agg.mixedForceRasterize || (l.forceRasterize != first.forceRasterize);
}

void CompareLightSpatialAndConeDiffs(const EditorLight &l, const EditorLight &first,
                                      MultiLightAggregate &agg)
{
    for (int axis = 0; axis < 3; ++axis)
    {
        if (!FloatNear(l.position[axis], first.position[axis]))
        {
            agg.mixedPositionAxes |= uint8_t(1u << axis);
        }
        if (!FloatNear(l.offset[axis], first.offset[axis]))
        {
            agg.mixedOffsetAxes |= uint8_t(1u << axis);
        }
    }
    agg.mixedSpot = agg.mixedSpot || (l.spot != first.spot);
    agg.mixedAngleInner = agg.mixedAngleInner || !FloatNear(l.angleInner, first.angleInner);
    agg.mixedAngleOuter = agg.mixedAngleOuter || !FloatNear(l.angleOuter, first.angleOuter);
    agg.mixedLightShafts = agg.mixedLightShafts || (l.lightShafts != first.lightShafts);
    agg.mixedLightShaftsPower =
        agg.mixedLightShaftsPower || !FloatNear(l.lightShaftsPower, first.lightShaftsPower);
    agg.mixedLightShaftsDistance =
        agg.mixedLightShaftsDistance || !FloatNear(l.lightShaftsDistance, first.lightShaftsDistance);
    agg.mixedLightShaftsFalloff =
        agg.mixedLightShaftsFalloff || !FloatNear(l.lightShaftsFalloff, first.lightShaftsFalloff);
    agg.mixedHeatHaze = agg.mixedHeatHaze || (l.heatHaze != first.heatHaze);
    agg.mixedHeatHazeStrength =
        agg.mixedHeatHazeStrength || !FloatNear(l.heatHazeStrength, first.heatHazeStrength);
    agg.mixedHeatHazeRadius =
        agg.mixedHeatHazeRadius || !FloatNear(l.heatHazeRadius, first.heatHazeRadius);
    agg.mixedHeatHazeHeight =
        agg.mixedHeatHazeHeight || !FloatNear(l.heatHazeHeight, first.heatHazeHeight);
}

int32_t EmitterStyleIndex(const EditorEmitterLightOverride &ov)
{
    return ov.hasStyle ? (std::clamp(ov.style, 0, kEditorStyleCount - 1) + 1) : 0;
}

void InitEmitterAggregateFromFirst(const EditorEmitterLightOverride &first,
                                   MultiEmitterAggregate &agg)
{
    agg.enabled = first.enabled;
    agg.hasOffset = first.hasOffset;
    agg.radius = first.radius;
    agg.intensity = first.intensity;
    std::copy_n(first.offset, 3, agg.offset);
    std::copy_n(first.color, 3, agg.color);
    agg.styleIndex = EmitterStyleIndex(first);
    agg.spot = first.spot;
    std::copy_n(first.dir, 3, agg.dir);
    agg.angleInner = first.angleInner;
    agg.angleOuter = first.angleOuter;
    agg.lightShafts = first.lightShafts;
    agg.lightShaftsPower = first.lightShaftsPower;
    agg.lightShaftsDistance = first.lightShaftsDistance;
    agg.lightShaftsFalloff = first.lightShaftsFalloff;
    agg.heatHaze = first.heatHaze;
    agg.heatHazeStrength = first.heatHazeStrength;
    agg.heatHazeRadius = first.heatHazeRadius;
    agg.heatHazeHeight = first.heatHazeHeight;
    agg.forceRasterize = first.forceRasterize;
}

void AccumulateEmitterDirection(const EditorEmitterLightOverride &ov,
                                const EditorEmitterLightOverride *&firstInstance,
                                MultiEmitterAggregate &agg)
{
    if (ov.groupEdit)
    {
        return;
    }
    if (firstInstance == nullptr)
    {
        firstInstance = &ov;
        std::copy_n(ov.dir, 3, agg.dir);
        return;
    }
    for (int axis = 0; axis < 3; ++axis)
    {
        if (!FloatNear(ov.dir[axis], firstInstance->dir[axis]))
        {
            agg.mixedDirAxes |= uint8_t(1u << axis);
        }
    }
}

void AccumulateEmitterEffectDiffs(const EditorEmitterLightOverride &ov,
                                  const EditorEmitterLightOverride &first,
                                  MultiEmitterAggregate &agg)
{
    agg.mixedLightShafts = agg.mixedLightShafts || (ov.lightShafts != first.lightShafts);
    agg.mixedLightShaftsPower =
        agg.mixedLightShaftsPower || !FloatNear(ov.lightShaftsPower, first.lightShaftsPower);
    agg.mixedLightShaftsDistance = agg.mixedLightShaftsDistance ||
                                   !FloatNear(ov.lightShaftsDistance, first.lightShaftsDistance);
    agg.mixedLightShaftsFalloff =
        agg.mixedLightShaftsFalloff || !FloatNear(ov.lightShaftsFalloff, first.lightShaftsFalloff);
    agg.mixedHeatHaze = agg.mixedHeatHaze || (ov.heatHaze != first.heatHaze);
    agg.mixedHeatHazeStrength =
        agg.mixedHeatHazeStrength || !FloatNear(ov.heatHazeStrength, first.heatHazeStrength);
    agg.mixedHeatHazeRadius =
        agg.mixedHeatHazeRadius || !FloatNear(ov.heatHazeRadius, first.heatHazeRadius);
    agg.mixedHeatHazeHeight =
        agg.mixedHeatHazeHeight || !FloatNear(ov.heatHazeHeight, first.heatHazeHeight);
}

void AccumulateEmitterFieldDiffs(const EditorEmitterLightOverride &ov,
                                 const EditorEmitterLightOverride &first,
                                 MultiEmitterAggregate &agg)
{
    agg.mixedEnabled = agg.mixedEnabled || (ov.enabled != first.enabled);
    agg.mixedHasOffset = agg.mixedHasOffset || (ov.hasOffset != first.hasOffset);
    agg.mixedRadius = agg.mixedRadius || !FloatNear(ov.radius, first.radius);
    agg.mixedIntensity = agg.mixedIntensity || !FloatNear(ov.intensity, first.intensity);
    for (int axis = 0; axis < 3; ++axis)
    {
        if (!FloatNear(ov.offset[axis], first.offset[axis]))
        {
            agg.mixedOffsetAxes |= uint8_t(1u << axis);
        }
    }
    agg.mixedColor = agg.mixedColor || !ColorNear(ov.color, first.color);
    agg.mixedStyle = agg.mixedStyle || (EmitterStyleIndex(ov) != agg.styleIndex);
    agg.mixedSpot = agg.mixedSpot || (ov.spot != first.spot);
    agg.mixedAngleInner = agg.mixedAngleInner || !FloatNear(ov.angleInner, first.angleInner);
    agg.mixedAngleOuter = agg.mixedAngleOuter || !FloatNear(ov.angleOuter, first.angleOuter);
    agg.mixedForceRasterize =
        agg.mixedForceRasterize || (ov.forceRasterize != first.forceRasterize);
    AccumulateEmitterEffectDiffs(ov, first, agg);
}

void ScanVisibleLightsInto(const LightProjectionCamera &cam, const std::vector<EditorLight> &list,
                           const MarqueeRect &rect, std::vector<int32_t> &out)
{
    for (size_t i = 0; i < list.size(); ++i)
    {
        float pos[3] = {};
        ComputeEffectiveLightOrigin(list[i], pos);
        float sx = 0.0f;
        float sy = 0.0f;
        if (!ProjectLightWorldPoint(cam, pos, sx, sy) || !IsProjectedPointVisible(cam, sx, sy))
        {
            continue;
        }
        if (sx >= rect.minX && sx <= rect.maxX && sy >= rect.minY && sy <= rect.maxY)
        {
            out.push_back(int32_t(i));
        }
    }
}

} // namespace

void ComputeEffectiveLightOrigin(const EditorLight &light, float outPos[3])
{
    const float ox = light.hasOffset ? light.offset[0] : 0.0f;
    const float oy = light.hasOffset ? light.offset[1] : 0.0f;
    const float oz = light.hasOffset ? light.offset[2] : 0.0f;
    outPos[0] = light.position[0] + ox;
    outPos[1] = light.position[1] + oy;
    outPos[2] = light.position[2] + oz;
}

bool ProjectLightWorldPoint(const LightProjectionCamera &cam, const float point[3], float &outX,
                            float &outY)
{
    if (cam.viewportWidth <= 0.0f || cam.viewportHeight <= 0.0f || cam.tanHalfFovX <= 0.0f ||
        cam.tanHalfFovY <= 0.0f)
    {
        return false;
    }

    const float rel[3] = {
        point[0] - cam.origin[0],
        point[1] - cam.origin[1],
        point[2] - cam.origin[2],
    };

    const float depth =
        rel[0] * cam.forward[0] + rel[1] * cam.forward[1] + rel[2] * cam.forward[2];
    if (depth <= 1e-3f)
    {
        return false;
    }

    const float horiz = rel[0] * cam.right[0] + rel[1] * cam.right[1] + rel[2] * cam.right[2];
    const float vert = rel[0] * cam.up[0] + rel[1] * cam.up[1] + rel[2] * cam.up[2];
    const float ndcX = horiz / (depth * cam.tanHalfFovX);
    const float ndcY = vert / (depth * cam.tanHalfFovY);

    outX = (ndcX * 0.5f + 0.5f) * cam.viewportWidth;
    outY = (1.0f - (ndcY * 0.5f + 0.5f)) * cam.viewportHeight;
    return true;
}

bool IsProjectedPointVisible(const LightProjectionCamera &cam, float screenX, float screenY)
{
    const float maxX = cam.visibleMaxX >= 0.0f ? std::min(cam.visibleMaxX, cam.viewportWidth)
                                               : cam.viewportWidth;
    const float maxY = cam.visibleMaxY >= 0.0f ? std::min(cam.visibleMaxY, cam.viewportHeight)
                                               : cam.viewportHeight;
    return screenX >= cam.visibleMinX && screenX < maxX && screenY >= cam.visibleMinY &&
           screenY < maxY;
}

bool IsMarqueeDragPastThreshold(float startX, float startY, float endX, float endY,
                                float thresholdPx)
{
    return std::hypot(endX - startX, endY - startY) >= thresholdPx;
}

MarqueeRect NormalizeMarqueeRect(float startX, float startY, float endX, float endY)
{
    MarqueeRect rect;
    rect.minX = std::min(startX, endX);
    rect.maxX = std::max(startX, endX);
    rect.minY = std::min(startY, endY);
    rect.maxY = std::max(startY, endY);
    return rect;
}

MarqueeLightSelectionResult SelectVisibleLightsInMarquee(
    const LightProjectionCamera &cam, const std::vector<EditorLight> &mapLights,
    const std::vector<EditorLight> &customLights, const MarqueeSelectionQuery &query)
{
    const MarqueeRect rect =
        NormalizeMarqueeRect(query.startX, query.startY, query.endX, query.endY);

    MarqueeLightSelectionResult result;
    ScanVisibleLightsInto(cam, mapLights, rect, result.mapIndices);
    ScanVisibleLightsInto(cam, customLights, rect, result.customIndices);

    if (query.additive)
    {
        MergeSortedUnique(result.mapIndices, query.existingMap);
        MergeSortedUnique(result.customIndices, query.existingCustom);
    }

    return result;
}

MultiLightAggregate AggregateMultiLightState(const std::vector<const EditorLight *> &lights,
                                             const std::vector<bool> *isCustomFlags)
{
    MultiLightAggregate agg;
    if (lights.empty())
    {
        return agg;
    }

    const EditorLight *first = nullptr;
    const EditorLight *firstDirLight = nullptr;
    for (size_t i = 0; i < lights.size(); ++i)
    {
        const EditorLight *l = lights[i];
        if (l == nullptr)
        {
            continue;
        }
        const bool isCustom =
            (isCustomFlags != nullptr && i < isCustomFlags->size()) ? (*isCustomFlags)[i] : false;
        AccumulateLightCounts(*l, isCustom, agg);
        AccumulateLightDirection(*l, isCustom, firstDirLight, agg);

        if (first == nullptr)
        {
            first = l;
            InitLightAggregateFromFirst(*l, isCustom, agg);
            continue;
        }

        CompareLightRadiometryDiffs(*l, *first, isCustom, agg);
        CompareLightSpatialAndConeDiffs(*l, *first, agg);
    }

    if (firstDirLight != nullptr)
    {
        std::copy_n(firstDirLight->direction, 3, agg.direction);
    }
    agg.allCustom = agg.count > 0 && agg.customCount == agg.count;
    agg.allEmitters = agg.count > 0 && agg.emitterCount == agg.count;
    return agg;
}

void ResolveLightClusterFromEffectivePos(const EditorScene &scene, EditorLight &light)
{
    float effective[3] = {};
    ComputeEffectiveLightOrigin(light, effective);
    light.cluster = ResolveEditorLightCluster(scene, effective);
    if (light.cluster == 0 || light.cluster == QR_CLUSTER_NONE)
    {
        light.cluster = ResolveEditorLightCluster(scene, light.position);
    }
}

void ApplyBatchLightEnabled(const std::vector<EditorLight *> &lights, bool enabled)
{
    for (EditorLight *l : lights)
    {
        if (l != nullptr)
        {
            l->enabled = enabled;
        }
    }
}

void ApplyBatchLightOrigin(const EditorScene &scene, const std::vector<EditorLight *> &lights,
                           uint8_t axisMask, const float position[3])
{
    for (EditorLight *l : lights)
    {
        if (l == nullptr)
        {
            continue;
        }
        for (int axis = 0; axis < 3; ++axis)
        {
            if ((axisMask & (1u << axis)) != 0)
            {
                l->position[axis] = position[axis];
            }
        }
        ResolveLightClusterFromEffectivePos(scene, *l);
    }
}

void ApplyBatchLightHasOffset(const EditorScene &scene, const std::vector<EditorLight *> &lights,
                              bool hasOffset)
{
    for (EditorLight *l : lights)
    {
        if (l != nullptr)
        {
            l->hasOffset = hasOffset;
            ResolveLightClusterFromEffectivePos(scene, *l);
        }
    }
}

void ApplyBatchLightOffset(const EditorScene &scene, const std::vector<EditorLight *> &lights,
                           uint8_t axisMask, const float offset[3])
{
    for (EditorLight *l : lights)
    {
        if (l == nullptr)
        {
            continue;
        }
        for (int axis = 0; axis < 3; ++axis)
        {
            if ((axisMask & (1u << axis)) != 0)
            {
                l->offset[axis] = offset[axis];
            }
        }
        ResolveLightClusterFromEffectivePos(scene, *l);
    }
}

void ApplyBatchLightRadiusUnits(const std::vector<EditorLight *> &lights, float radiusUnits)
{
    for (EditorLight *l : lights)
    {
        if (l != nullptr)
        {
            l->radius = std::max(radiusUnits, 0.5f);
        }
    }
}

void ApplyBatchLightIntensity(const std::vector<EditorLight *> &lights, float intensity)
{
    for (EditorLight *l : lights)
    {
        if (l != nullptr)
        {
            SetEditorLightIntensity(*l, intensity);
        }
    }
}

void ApplyBatchLightTint(const std::vector<EditorLight *> &lights, const float tint[3])
{
    for (EditorLight *l : lights)
    {
        if (l != nullptr)
        {
            SetEditorLightTint(*l, tint);
            l->hasColor = true;
        }
    }
}

void ApplyBatchLightStyle(const std::vector<EditorLight *> &lights, int32_t style)
{
    const int32_t clamped = std::clamp(style, 0, kEditorStyleCount - 1);
    for (EditorLight *l : lights)
    {
        if (l != nullptr)
        {
            l->style = clamped;
            l->hasStyle = true;
        }
    }
}

void ApplyBatchLightSpot(const std::vector<EditorLight *> &lights, bool spot)
{
    for (EditorLight *l : lights)
    {
        if (l != nullptr)
        {
            l->spot = spot;
            if (spot)
            {
                ClampEditorLightCone(*l);
            }
        }
    }
}

void ApplyBatchLightDirection(const std::vector<EditorLight *> &lights, uint8_t axisMask,
                              const float direction[3])
{
    for (EditorLight *l : lights)
    {
        if (l == nullptr)
        {
            continue;
        }
        for (int axis = 0; axis < 3; ++axis)
        {
            if ((axisMask & (1u << axis)) != 0)
            {
                l->direction[axis] = direction[axis];
            }
        }
        NormalizeDirVec3(l->direction);
    }
}

void ApplyBatchLightAngleInner(const std::vector<EditorLight *> &lights, float angleInner)
{
    for (EditorLight *l : lights)
    {
        if (l != nullptr)
        {
            l->angleInner = angleInner;
            if (l->angleOuter < l->angleInner)
            {
                l->angleOuter = l->angleInner;
            }
            ClampEditorLightCone(*l);
        }
    }
}

void ApplyBatchLightAngleOuter(const std::vector<EditorLight *> &lights, float angleOuter)
{
    for (EditorLight *l : lights)
    {
        if (l != nullptr)
        {
            l->angleOuter = angleOuter;
            if (l->angleInner > l->angleOuter)
            {
                l->angleInner = l->angleOuter;
            }
            ClampEditorLightCone(*l);
        }
    }
}

void ApplyBatchLightShafts(const std::vector<EditorLight *> &lights, bool enabled)
{
    for (EditorLight *l : lights)
    {
        if (l != nullptr)
        {
            l->lightShafts = enabled;
        }
    }
}

void ApplyBatchLightShaftsPower(const std::vector<EditorLight *> &lights, float power)
{
    for (EditorLight *l : lights)
    {
        if (l != nullptr)
        {
            l->lightShaftsPower = std::max(0.0f, power);
        }
    }
}

void ApplyBatchLightShaftsDistance(const std::vector<EditorLight *> &lights, float distance)
{
    for (EditorLight *l : lights)
    {
        if (l != nullptr)
        {
            l->lightShaftsDistance = std::max(0.0f, distance);
        }
    }
}

void ApplyBatchLightShaftsFalloff(const std::vector<EditorLight *> &lights, float falloff)
{
    for (EditorLight *l : lights)
    {
        if (l != nullptr)
        {
            l->lightShaftsFalloff = std::max(0.0f, falloff);
        }
    }
}

void ApplyBatchLightHeatHaze(const std::vector<EditorLight *> &lights, bool enabled)
{
    for (EditorLight *l : lights)
    {
        if (l != nullptr)
        {
            l->heatHaze = enabled;
        }
    }
}

void ApplyBatchLightHeatHazeStrength(const std::vector<EditorLight *> &lights, float strength)
{
    for (EditorLight *l : lights)
    {
        if (l != nullptr)
        {
            l->heatHazeStrength = std::clamp(strength, 0.0f, 16.0f);
        }
    }
}

void ApplyBatchLightHeatHazeRadius(const std::vector<EditorLight *> &lights, float radius)
{
    for (EditorLight *l : lights)
    {
        if (l != nullptr)
        {
            l->heatHazeRadius = std::clamp(radius, 0.05f, 25.0f);
        }
    }
}

void ApplyBatchLightHeatHazeHeight(const std::vector<EditorLight *> &lights, float height)
{
    for (EditorLight *l : lights)
    {
        if (l != nullptr)
        {
            l->heatHazeHeight = std::clamp(height, 0.05f, 25.0f);
        }
    }
}

void ApplyBatchLightForceRasterize(const std::vector<EditorLight *> &lights, bool forceRasterize)
{
    for (EditorLight *l : lights)
    {
        if (l != nullptr)
        {
            l->forceRasterize = forceRasterize;
        }
    }
}

void ApplyEmitterDirectionAxes(EditorEmitterLightOverride &ov, uint8_t axisMask, const float dir[3])
{
    if (ov.groupEdit || axisMask == 0)
    {
        return;
    }
    for (int axis = 0; axis < 3; ++axis)
    {
        if ((axisMask & uint8_t(1u << axis)) != 0)
        {
            ov.dir[axis] = dir[axis];
        }
    }
    NormalizeDirVec3(ov.dir);
    ov.hasDir = true;
}

void ApplyEmitterAimDirection(EditorEmitterLightOverride &ov, const float dir[3])
{
    if (ov.groupEdit)
    {
        return;
    }
    std::copy_n(dir, 3, ov.dir);
    NormalizeDirVec3(ov.dir);
    ov.hasDir = true;
}

void ApplyEmitterStyleIndex(EditorEmitterLightOverride &ov, int32_t styleIndex)
{
    if (styleIndex <= 0)
    {
        ov.hasStyle = false;
        ov.style = 0;
        return;
    }
    ov.hasStyle = true;
    ov.style = std::clamp(styleIndex - 1, 0, kEditorStyleCount - 1);
}

MultiEmitterAggregate AggregateMultiEmitterOverrides(
    const std::vector<EditorEmitterLightOverride> &overrides)
{
    MultiEmitterAggregate agg;
    if (overrides.empty())
    {
        return agg;
    }

    agg.count = overrides.size();
    const EditorEmitterLightOverride &first = overrides[0];
    InitEmitterAggregateFromFirst(first, agg);

    const EditorEmitterLightOverride *firstInstance = nullptr;
    for (const EditorEmitterLightOverride &ov : overrides)
    {
        agg.anyHasOffset = agg.anyHasOffset || ov.hasOffset;
        agg.anySpot = agg.anySpot || ov.spot;
        agg.anyLightShafts = agg.anyLightShafts || ov.lightShafts;
        agg.anyHeatHaze = agg.anyHeatHaze || ov.heatHaze;
        agg.anyGroupEdit = agg.anyGroupEdit || ov.groupEdit;
        agg.anyInstanceEdit = agg.anyInstanceEdit || !ov.groupEdit;
        AccumulateEmitterDirection(ov, firstInstance, agg);
        AccumulateEmitterFieldDiffs(ov, first, agg);
    }

    return agg;
}

namespace
{
std::string LowerAscii(const std::string &text)
{
    std::string out = text;
    for (char &c : out)
    {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

bool SameOffsetVec3(const float a[3], const float b[3])
{
    return FloatNear(a[0], b[0]) && FloatNear(a[1], b[1]) && FloatNear(a[2], b[2]);
}

struct MapLightClassDiff
{
    bool enabled = false;
    bool hasOffset = false;
    bool offset = false;
    bool radius = false;
    bool intensity = false;
    bool color = false;
    bool style = false;
    bool spot = false;
    bool direction = false;
    bool angleInner = false;
    bool angleOuter = false;
    bool lightShafts = false;
    bool lightShaftsPower = false;
    bool lightShaftsDistance = false;
    bool lightShaftsFalloff = false;
    bool heatHaze = false;
    bool heatHazeStrength = false;
    bool heatHazeRadius = false;
    bool heatHazeHeight = false;
    bool forceRasterize = false;

    bool any() const
    {
        const bool flags[] = {
            enabled,         hasOffset,         offset,       radius,
            intensity,       color,             style,        spot,
            direction,       angleInner,        angleOuter,   lightShafts,
            lightShaftsPower, lightShaftsDistance, lightShaftsFalloff, heatHaze,
            heatHazeStrength, heatHazeRadius,   heatHazeHeight, forceRasterize,
        };
        for (bool flag : flags)
        {
            if (flag)
            {
                return true;
            }
        }
        return false;
    }
};

MapLightClassDiff ComputeMapLightClassDiff(const EditorLight &before, const EditorLight &after)
{
    MapLightClassDiff d;
    d.enabled = after.enabled != before.enabled;
    d.hasOffset = after.hasOffset != before.hasOffset;
    d.offset = !SameOffsetVec3(after.offset, before.offset);
    d.radius = !FloatNear(after.radius, before.radius);
    d.intensity = !FloatNear(after.intensity, before.intensity);
    d.color = (after.hasColor != before.hasColor) || !ColorNear(after.tint, before.tint);
    d.style = (after.style != before.style) || (after.hasStyle != before.hasStyle);
    d.spot = after.spot != before.spot;
    d.direction = !SameOffsetVec3(after.direction, before.direction);
    d.angleInner = !FloatNear(after.angleInner, before.angleInner);
    d.angleOuter = !FloatNear(after.angleOuter, before.angleOuter);
    d.lightShafts = after.lightShafts != before.lightShafts;
    d.lightShaftsPower = !FloatNear(after.lightShaftsPower, before.lightShaftsPower);
    d.lightShaftsDistance = !FloatNear(after.lightShaftsDistance, before.lightShaftsDistance);
    d.lightShaftsFalloff = !FloatNear(after.lightShaftsFalloff, before.lightShaftsFalloff);
    d.heatHaze = after.heatHaze != before.heatHaze;
    d.heatHazeStrength = !FloatNear(after.heatHazeStrength, before.heatHazeStrength);
    d.heatHazeRadius = !FloatNear(after.heatHazeRadius, before.heatHazeRadius);
    d.heatHazeHeight = !FloatNear(after.heatHazeHeight, before.heatHazeHeight);
    d.forceRasterize = after.forceRasterize != before.forceRasterize;
    return d;
}

void ApplyMapLightBasicDiff(const EditorScene &scene, const MapLightClassDiff &diff,
                            const EditorLight &after, EditorLight &peer)
{
    if (diff.enabled)
    {
        peer.enabled = after.enabled;
    }
    if (diff.hasOffset)
    {
        peer.hasOffset = after.hasOffset;
    }
    if (diff.offset)
    {
        std::copy_n(after.offset, 3, peer.offset);
    }
    if (diff.hasOffset || diff.offset)
    {
        ResolveLightClusterFromEffectivePos(scene, peer);
    }
    if (diff.radius)
    {
        peer.radius = after.radius;
    }
    if (diff.intensity)
    {
        SetEditorLightIntensity(peer, after.intensity);
    }
    if (diff.color)
    {
        SetEditorLightTint(peer, after.tint);
        peer.hasColor = after.hasColor;
    }
}

void ApplyMapLightSpotAndStyleDiff(const MapLightClassDiff &diff, const EditorLight &after,
                                   EditorLight &peer)
{
    if (diff.style)
    {
        peer.style = after.style;
        peer.hasStyle = after.hasStyle;
    }
    if (diff.spot)
    {
        peer.spot = after.spot;
    }
    if (diff.direction)
    {
        std::copy_n(after.direction, 3, peer.direction);
    }
    if (diff.angleInner)
    {
        peer.angleInner = after.angleInner;
    }
    if (diff.angleOuter)
    {
        peer.angleOuter = after.angleOuter;
    }
    if (diff.angleInner || diff.angleOuter || diff.spot)
    {
        ClampEditorLightCone(peer);
    }
    if (diff.forceRasterize)
    {
        peer.forceRasterize = after.forceRasterize;
    }
}

void ApplyMapLightEffectsDiff(const MapLightClassDiff &diff, const EditorLight &after,
                              EditorLight &peer)
{
    if (diff.lightShafts)
    {
        peer.lightShafts = after.lightShafts;
    }
    if (diff.lightShaftsPower)
    {
        peer.lightShaftsPower = after.lightShaftsPower;
    }
    if (diff.lightShaftsDistance)
    {
        peer.lightShaftsDistance = after.lightShaftsDistance;
    }
    if (diff.lightShaftsFalloff)
    {
        peer.lightShaftsFalloff = after.lightShaftsFalloff;
    }
    if (diff.heatHaze)
    {
        peer.heatHaze = after.heatHaze;
    }
    if (diff.heatHazeStrength)
    {
        peer.heatHazeStrength = after.heatHazeStrength;
    }
    if (diff.heatHazeRadius)
    {
        peer.heatHazeRadius = after.heatHazeRadius;
    }
    if (diff.heatHazeHeight)
    {
        peer.heatHazeHeight = after.heatHazeHeight;
    }
}

bool MatchesAnyOverrideKey(const std::string &name, const std::vector<std::string> &keys)
{
    const std::string lower = LowerAscii(name);
    return std::find(keys.begin(), keys.end(), lower) != keys.end();
}

void EraseOverridesMatchingKeys(std::vector<EditorEmitterLightOverride> &list,
                                const std::vector<std::string> &keys)
{
    list.erase(std::remove_if(list.begin(), list.end(),
                              [&keys](const EditorEmitterLightOverride &ov) {
                                  return MatchesAnyOverrideKey(ov.name, keys);
                              }),
               list.end());
}

const EditorEmitterLightOverride *FindFirstOverrideMatchingKeys(
    const std::vector<EditorEmitterLightOverride> &list, const std::vector<std::string> &keys)
{
    for (const std::string &key : keys)
    {
        if (const EditorEmitterLightOverride *found = FindEmitterOverrideExact(list, key))
        {
            return found;
        }
    }
    return nullptr;
}

EditorEmitterLightOverride *FindMutableOverrideMatchingKeys(
    std::vector<EditorEmitterLightOverride> &list, const std::vector<std::string> &keys)
{
    for (const std::string &key : keys)
    {
        for (EditorEmitterLightOverride &ov : list)
        {
            if (LowerAscii(ov.name) == key)
            {
                return &ov;
            }
        }
    }
    return nullptr;
}

bool RestoreOverrideByKeys(std::vector<EditorEmitterLightOverride> &current,
                           const std::vector<EditorEmitterLightOverride> &baseline,
                           const std::vector<std::string> &keys)
{
    const EditorEmitterLightOverride *basePtr = FindFirstOverrideMatchingKeys(baseline, keys);
    EditorEmitterLightOverride *currPtr = FindMutableOverrideMatchingKeys(current, keys);
    if (basePtr == nullptr && currPtr == nullptr)
    {
        return false;
    }
    if (basePtr == nullptr)
    {
        EraseOverridesMatchingKeys(current, keys);
        return true;
    }
    const EditorEmitterLightOverride baseCopy = *basePtr;
    if (currPtr != nullptr)
    {
        if (*currPtr == baseCopy)
        {
            return false;
        }
        *currPtr = baseCopy;
        return true;
    }
    current.push_back(baseCopy);
    return true;
}
} // namespace

std::string NormalizeEmitterNameBase(const std::string &name)
{
    const size_t hashPos = name.find('#');
    std::string out = LowerAscii(hashPos == std::string::npos ? name : name.substr(0, hashPos));
    for (char &c : out)
    {
        if (c == '*')
        {
            c = '#';
        }
    }

    const size_t dot = out.find_last_of('.');
    if (dot != std::string::npos && out.find(':', dot) == std::string::npos)
    {
        out.erase(dot);
    }

    return out;
}

void BuildEmitterOverrideCandidates(const std::string &name, std::vector<std::string> &outNames)
{
    const std::string base = NormalizeEmitterNameBase(name);
    auto pushUnique = [&outNames](const std::string &val) {
        if (!val.empty() && std::find(outNames.begin(), outNames.end(), val) == outNames.end())
        {
            outNames.push_back(val);
        }
    };

    pushUnique(base);
    if (base.compare(0, 9, "textures/") == 0)
    {
        pushUnique(base.substr(9));
    }
    else if (base.find('/') == std::string::npos && base.find(':') == std::string::npos)
    {
        pushUnique("textures/" + base);
    }

    const size_t colon = base.find(':');
    if (colon != std::string::npos)
    {
        pushUnique(NormalizeEmitterNameBase(base.substr(0, colon)));
        pushUnique(base.substr(0, colon));
    }
}

const EditorEmitterLightOverride *FindEmitterOverrideExact(
    const std::vector<EditorEmitterLightOverride> &list, const std::string &key)
{
    for (const EditorEmitterLightOverride &ov : list)
    {
        if (LowerAscii(ov.name) == key)
        {
            return &ov;
        }
    }
    return nullptr;
}

bool ResetSingleEmitterOverride(const std::string &className, uint64_t emitterUniqueID,
                                std::vector<EditorEmitterLightOverride> &current,
                                const std::vector<EditorEmitterLightOverride> &baseline)
{
    if (emitterUniqueID == 0 || className.empty())
    {
        return false;
    }

    std::vector<std::string> candidates;
    BuildEmitterOverrideCandidates(className, candidates);
    if (candidates.empty())
    {
        return false;
    }

    const std::string suffix = "#" + std::to_string(emitterUniqueID);
    std::vector<std::string> instanceKeys;
    instanceKeys.reserve(candidates.size());
    for (const std::string &cand : candidates)
    {
        instanceKeys.push_back(cand + suffix);
    }

    if (FindFirstOverrideMatchingKeys(baseline, instanceKeys) != nullptr ||
        FindFirstOverrideMatchingKeys(current, instanceKeys) != nullptr)
    {
        return RestoreOverrideByKeys(current, baseline, instanceKeys);
    }
    return RestoreOverrideByKeys(current, baseline, candidates);
}

size_t CountLeadingBspLights(const std::vector<EditorLight> &lights)
{
    size_t count = 0;
    for (const EditorLight &l : lights)
    {
        if (l.emitterUniqueID != 0)
        {
            break;
        }
        count++;
    }
    return count;
}

size_t CountMapLightsInClass(const std::vector<EditorLight> &lights, const std::string &className)
{
    if (className.empty())
    {
        return 0;
    }
    const std::string target = LowerAscii(className);
    size_t count = 0;
    for (const EditorLight &l : lights)
    {
        if (l.emitterUniqueID == 0 && LowerAscii(l.className) == target)
        {
            count++;
        }
    }
    return count;
}

size_t PropagateMapLightClassEdit(const EditorScene &scene, std::vector<EditorLight> &lights,
                                  size_t editedIndex, const EditorLight &before)
{
    if (editedIndex >= lights.size() || lights[editedIndex].emitterUniqueID != 0 ||
        lights[editedIndex].className.empty())
    {
        return 0;
    }

    const EditorLight after = lights[editedIndex];
    const MapLightClassDiff diff = ComputeMapLightClassDiff(before, after);
    if (!diff.any())
    {
        return 0;
    }

    const std::string targetClass = LowerAscii(after.className);
    size_t updated = 0;
    for (size_t i = 0; i < lights.size(); ++i)
    {
        if (i == editedIndex || lights[i].emitterUniqueID != 0 ||
            LowerAscii(lights[i].className) != targetClass)
        {
            continue;
        }
        ApplyMapLightBasicDiff(scene, diff, after, lights[i]);
        ApplyMapLightSpotAndStyleDiff(diff, after, lights[i]);
        ApplyMapLightEffectsDiff(diff, after, lights[i]);
        updated++;
    }
    return updated;
}

const EditorLight *BaselineMapLightAt(int32_t lightIndex,
                                      const std::vector<EditorLight> &sceneLights,
                                      const std::vector<EditorLight> &baselineMapLights)
{
    if (lightIndex < 0)
    {
        return nullptr;
    }

    const size_t idx = size_t(lightIndex);
    const size_t currentBspCount = CountLeadingBspLights(sceneLights);
    const size_t baselineBspCount = CountLeadingBspLights(baselineMapLights);
    if (currentBspCount != baselineBspCount || idx >= currentBspCount ||
        idx >= baselineMapLights.size())
    {
        return nullptr;
    }

    return &baselineMapLights[idx];
}

const EditorLight *BaselineCustomLightAt(int32_t customIndex,
                                         const std::vector<EditorLight> &customLights,
                                         const std::vector<EditorLight> &baselineCustomLights)
{
    if (customIndex < 0 || customLights.size() != baselineCustomLights.size())
    {
        return nullptr;
    }
    const size_t idx = size_t(customIndex);
    return idx < baselineCustomLights.size() ? &baselineCustomLights[idx] : nullptr;
}

namespace
{

EditorLight SanitizeLightForCopy(const EditorLight &src)
{
    EditorLight copy = src;
    if (copy.hasOffset)
    {
        for (int axis = 0; axis < 3; ++axis)
        {
            copy.position[axis] += copy.offset[axis];
            copy.offset[axis] = 0.0f;
        }
        copy.hasOffset = false;
    }
    copy.className.clear();
    copy.entityName.clear();
    copy.dynamicEntity = false;
    copy.emitterUniqueID = 0;
    copy.modelSizeMeters = 0.0f;
    copy.enabled = true;
    return copy;
}

void AppendCopiedFromList(const std::vector<EditorLight> &source,
                          const std::vector<int32_t> &multi, int32_t single,
                          std::vector<EditorLight> &out)
{
    std::vector<int32_t> indices = multi;
    if (indices.empty() && single >= 0)
    {
        indices.push_back(single);
    }
    indices.erase(std::remove_if(indices.begin(), indices.end(),
                                 [limit = source.size()](int32_t idx) {
                                     return idx < 0 || size_t(idx) >= limit;
                                 }),
                  indices.end());
    std::sort(indices.begin(), indices.end());
    indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
    for (int32_t idx : indices)
    {
        out.push_back(SanitizeLightForCopy(source[size_t(idx)]));
    }
}

} // namespace

std::vector<EditorLight> BuildCopiedLights(const std::vector<EditorLight> &sceneLights,
                                           const std::vector<int32_t> &selectedScene,
                                           int32_t singleScene,
                                           const std::vector<EditorLight> &customLights,
                                           const std::vector<int32_t> &selectedCustom,
                                           int32_t singleCustom)
{
    std::vector<EditorLight> out;
    AppendCopiedFromList(sceneLights, selectedScene, singleScene, out);
    AppendCopiedFromList(customLights, selectedCustom, singleCustom, out);
    return out;
}

std::vector<EditorLight> BuildPastedLights(EditorLightClipboard &clipboard,
                                           const float cameraPos[3],
                                           const float cameraForward[3], float stepUnits,
                                           float spawnDistanceUnits)
{
    if (clipboard.lights.empty() || cameraPos == nullptr || cameraForward == nullptr)
    {
        return {};
    }

    const float dx = cameraPos[0] - clipboard.copyCameraPos[0];
    const float dy = cameraPos[1] - clipboard.copyCameraPos[1];
    const float dz = cameraPos[2] - clipboard.copyCameraPos[2];
    const float distSq = dx * dx + dy * dy + dz * dz;
    const float forwardDot = cameraForward[0] * clipboard.copyCameraForward[0] +
                             cameraForward[1] * clipboard.copyCameraForward[1] +
                             cameraForward[2] * clipboard.copyCameraForward[2];

    if (distSq < 32.0f * 32.0f && forwardDot > 0.9f)
    {
        clipboard.pasteCount++;
        std::vector<EditorLight> pasted = clipboard.lights;
        const float zShift = stepUnits * float(clipboard.pasteCount);
        for (EditorLight &l : pasted)
        {
            l.position[2] += zShift;
        }
        return pasted;
    }

    double cx = 0.0;
    double cy = 0.0;
    double cz = 0.0;
    for (const EditorLight &l : clipboard.lights)
    {
        cx += double(l.position[0]);
        cy += double(l.position[1]);
        cz += double(l.position[2]);
    }
    const double inv = 1.0 / double(clipboard.lights.size());
    const float centroid[3] = { float(cx * inv), float(cy * inv), float(cz * inv) };

    const float forwardLen = std::sqrt(cameraForward[0] * cameraForward[0] +
                                       cameraForward[1] * cameraForward[1] +
                                       cameraForward[2] * cameraForward[2]);
    const float invLen = forwardLen > 1e-6f ? (1.0f / forwardLen) : 0.0f;
    const float normForward[3] = {
        forwardLen > 1e-6f ? cameraForward[0] * invLen : 1.0f,
        forwardLen > 1e-6f ? cameraForward[1] * invLen : 0.0f,
        forwardLen > 1e-6f ? cameraForward[2] * invLen : 0.0f,
    };

    const float target[3] = {
        cameraPos[0] + normForward[0] * spawnDistanceUnits,
        cameraPos[1] + normForward[1] * spawnDistanceUnits,
        cameraPos[2] + normForward[2] * spawnDistanceUnits,
    };
    const float delta[3] = {
        target[0] - centroid[0],
        target[1] - centroid[1],
        target[2] - centroid[2],
    };

    for (EditorLight &l : clipboard.lights)
    {
        l.position[0] += delta[0];
        l.position[1] += delta[1];
        l.position[2] += delta[2];
    }
    std::copy_n(cameraPos, 3, clipboard.copyCameraPos);
    std::copy_n(cameraForward, 3, clipboard.copyCameraForward);
    clipboard.pasteCount = 0u;
    return clipboard.lights;
}

namespace
{

bool IsStaticTorchOrFlameClass(std::string_view className)
{
    std::string lower(className);
    for (char &ch : lower)
    {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return lower == "light_torch_small_walltorch" || lower == "light_flame_large_yellow" ||
           lower == "light_flame_small_yellow" || lower == "light_flame_small_white" ||
           lower == "light_candle" || lower == "light_flame_gas" || lower == "light_lantern";
}

float PointDistSq3(const float a[3], const float b[3])
{
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    const float dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}

int32_t FindBestMatchingBspLight(const std::vector<EditorLight> &bspLights,
                                 const std::vector<bool> &usedBsp,
                                 const EditorAliasInstance &inst)
{
    int32_t bestIdx = -1;
    float bestDistSq = 0.0f;
    for (size_t b = 0; b < bspLights.size(); b++)
    {
        if (usedBsp[b] || !EditorMapLightMatchesAliasInstance(bspLights[b], inst))
        {
            continue;
        }
        const float distSq = PointDistSq3(bspLights[b].position, inst.origin);
        if (bestIdx < 0 || distSq < bestDistSq)
        {
            bestIdx = int32_t(b);
            bestDistSq = distSq;
        }
    }
    return bestIdx;
}

void MarkAlreadyUsedBspLights(const std::vector<EditorLight> &sceneLights,
                              const std::vector<EditorLight> &bspLights,
                              std::vector<bool> &usedBsp)
{
    for (const EditorLight &existingLight : sceneLights)
    {
        if (existingLight.emitterUniqueID != 0u)
        {
            continue;
        }
        for (size_t b = 0; b < bspLights.size(); b++)
        {
            if (!usedBsp[b] &&
                PointDistSq3(existingLight.position, bspLights[b].position) <= 4.0f)
            {
                usedBsp[b] = true;
                break;
            }
        }
    }
}

bool MapLightMatchesAliasOrigin(const EditorLight &light, const EditorAliasInstance &inst)
{
    const bool sameXy = std::fabs(light.position[0] - inst.origin[0]) <= 2.0f &&
                        std::fabs(light.position[1] - inst.origin[1]) <= 2.0f;
    if (!sameXy)
    {
        return false;
    }
    if (std::fabs(light.position[2] - inst.origin[2]) <= 2.0f)
    {
        return true;
    }
    return IsStaticTorchOrFlameClass(light.className) &&
           std::fabs(light.position[2] - (inst.origin[2] + 0.75f * kEditorUnitsPerMeter)) <=
               2.0f;
}

bool MapLightInsideAliasBounds(const EditorLight &light, const EditorAliasInstance &inst)
{
    if (!inst.hasBounds)
    {
        return false;
    }
    const float eps = inst.isDecoration ? 0.5f : 0.0f;
    const float offX = light.hasOffset ? light.offset[0] : 0.0f;
    const float offY = light.hasOffset ? light.offset[1] : 0.0f;
    const float offZ = light.hasOffset ? light.offset[2] : 0.0f;
    const float eff[3] = { light.position[0] + offX, light.position[1] + offY,
                           light.position[2] + offZ };
    return eff[0] >= inst.boundsMin[0] - eps && eff[0] <= inst.boundsMax[0] + eps &&
           eff[1] >= inst.boundsMin[1] - eps && eff[1] <= inst.boundsMax[1] + eps &&
           eff[2] >= inst.boundsMin[2] - eps && eff[2] <= inst.boundsMax[2] + eps;
}

} // namespace

bool EditorMapLightMatchesAliasInstance(const EditorLight &light, const EditorAliasInstance &inst)
{
    return inst.aliasInstanceId != 0u &&
           (MapLightMatchesAliasOrigin(light, inst) || MapLightInsideAliasBounds(light, inst));
}

std::string EditorLightModelBaseName(std::string_view name)
{
    while (!name.empty() && (name.front() == '"' || name.front() == '\''))
    {
        name.remove_prefix(1);
    }
    while (!name.empty() && (name.back() == '"' || name.back() == '\''))
    {
        name.remove_suffix(1);
    }
    const size_t slashForward = name.rfind('/');
    const size_t slashBack = name.rfind('\\');
    size_t start = 0u;
    if (slashForward != std::string_view::npos)
    {
        start = slashForward + 1u;
    }
    if (slashBack != std::string_view::npos && slashBack + 1u > start)
    {
        start = slashBack + 1u;
    }
    std::string_view base = name.substr(start);
    const size_t colonPos = base.find(':');
    const size_t hashPos = base.find('#');
    const size_t end = std::min(colonPos, hashPos);
    if (end != std::string_view::npos)
    {
        base = base.substr(0u, end);
    }
    std::string out(base);
    for (char &ch : out)
    {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

std::vector<std::string> DefaultEditorLightModels()
{
    if (const EditorFormatAdapter *adapter = GetEditorFormatAdapter(); adapter != nullptr)
    {
        return adapter->defaultLightModels;
    }
    return {
        "flame.mdl",  "flame2.mdl",    "flame3.mdl",     "candle.mdl",   "lantern.mdl",
        "lavaball.mdl", "proj_balllava.mdl", "laser.mdl", "s_light.spr", "b_light.spr",
    };
}

std::vector<std::string> ParseEditorLightModelList(std::string_view text)
{
    std::vector<std::string> out;
    std::unordered_set<std::string> seen;
    size_t pos = 0u;
    while (pos < text.size())
    {
        const auto isSep = [](unsigned char c) {
            return std::isspace(c) != 0 || c == ',' || c == ';';
        };
        while (pos < text.size() && isSep(static_cast<unsigned char>(text[pos])))
        {
            pos++;
        }
        const size_t start = pos;
        while (pos < text.size() && !isSep(static_cast<unsigned char>(text[pos])))
        {
            pos++;
        }
        if (pos > start)
        {
            std::string normalized = EditorLightModelBaseName(text.substr(start, pos - start));
            if (!normalized.empty() && seen.insert(normalized).second)
            {
                out.push_back(std::move(normalized));
            }
        }
    }
    return out;
}

std::string FormatEditorLightModelList(const std::vector<std::string> &models)
{
    std::string out;
    for (size_t i = 0; i < models.size(); i++)
    {
        if (models[i].empty())
        {
            continue;
        }
        if (!out.empty())
        {
            out += ' ';
        }
        out += models[i];
    }
    return out;
}

bool EditorModelPathMatchesLightModelList(std::string_view modelPath,
                                          const std::vector<std::string> &models)
{
    if (models.empty() || modelPath.empty())
    {
        return false;
    }
    const std::string modelBase = EditorLightModelBaseName(modelPath);
    if (modelBase.empty())
    {
        return false;
    }
    for (const std::string &entry : models)
    {
        const std::string entryBase = EditorLightModelBaseName(entry);
        if (!entryBase.empty() && modelBase == entryBase)
        {
            return true;
        }
    }
    return false;
}

bool EditorAliasMatchesLightModelList(const EditorAliasInstance &inst,
                                      const std::vector<std::string> &models)
{
    if (models.empty())
    {
        return false;
    }
    if (EditorModelPathMatchesLightModelList(inst.modelName, models))
    {
        return true;
    }
    return EditorModelPathMatchesLightModelList(inst.textureName, models);
}

const EditorAliasInstance *FindAttachedAliasInstanceForLight(const EditorScene &scene,
                                                             const EditorLight &light)
{
    for (const EditorAliasInstance &inst : scene.aliasInstances)
    {
        if (light.emitterUniqueID != 0u)
        {
            if (inst.uniqueID == light.emitterUniqueID)
            {
                return &inst;
            }
        }
        else if (EditorMapLightMatchesAliasInstance(light, inst))
        {
            return &inst;
        }
    }
    return nullptr;
}

bool IsProtectedModelLight(const EditorScene &scene, const EditorLight &light,
                           const std::vector<std::string> &models)
{
    if (light.emitterUniqueID != 0u)
    {
        return true;
    }
    const EditorAliasInstance *inst = FindAttachedAliasInstanceForLight(scene, light);
    return inst != nullptr && EditorAliasMatchesLightModelList(*inst, models);
}

int32_t FindEditorLightForAliasInstance(const EditorScene &scene, const EditorAliasInstance &inst)
{
    if (inst.uniqueID != 0u)
    {
        for (size_t i = 0; i < scene.lights.size(); i++)
        {
            if (scene.lights[i].emitterUniqueID == inst.uniqueID)
            {
                return int32_t(i);
            }
        }
    }
    int32_t disabledMatch = -1;
    for (size_t i = 0; i < scene.lights.size(); i++)
    {
        const EditorLight &l = scene.lights[i];
        if (l.emitterUniqueID != 0u || !EditorMapLightMatchesAliasInstance(l, inst))
        {
            continue;
        }
        if (l.enabled)
        {
            return int32_t(i);
        }
        if (disabledMatch < 0)
        {
            disabledMatch = int32_t(i);
        }
    }
    return disabledMatch;
}

EditorLight BuildFallbackLightForAliasInstance(const EditorScene &scene,
                                               const EditorAliasInstance &inst)
{
    EditorLight light;
    if (inst.isDecoration && inst.hasBounds)
    {
        light.position[0] = 0.5f * (inst.boundsMin[0] + inst.boundsMax[0]);
        light.position[1] = 0.5f * (inst.boundsMin[1] + inst.boundsMax[1]);
        const float height = inst.boundsMax[2] - inst.boundsMin[2];
        const float zFrac = height > 0.0f ? 0.65f : 0.5f;
        light.position[2] = inst.boundsMin[2] + zFrac * height;
    }
    else
    {
        std::copy_n(inst.origin, 3, light.position);
        if (IsStaticTorchOrFlameClass(inst.className))
        {
            light.position[2] += 0.75f * kEditorUnitsPerMeter;
        }
    }
    light.radius = 0.4f * kEditorUnitsPerMeter;
    light.className = inst.isDecoration
                          ? std::string("light_decoration")
                          : (!inst.className.empty() ? inst.className : std::string("light"));
    light.enabled = true;
    static constexpr float kWhite[3] = { 1.0f, 1.0f, 1.0f };
    SetEditorLightTint(light, kWhite);
    SetEditorLightIntensity(light, 300.0f);
    light.cluster = ResolveEditorLightCluster(scene, light.position);
    if (light.cluster == 0u || light.cluster == QR_CLUSTER_NONE)
    {
        light.cluster = ResolveEditorLightCluster(scene, inst.origin);
    }
    return light;
}

ModelLightRestoreResult RestoreLightsForAliasInstances(
    EditorScene &scene, const std::vector<EditorLight> &bspLights,
    const std::vector<const EditorAliasInstance *> &targets)
{
    ModelLightRestoreResult result;
    std::vector<bool> usedBsp(bspLights.size(), false);
    MarkAlreadyUsedBspLights(scene.lights, bspLights, usedBsp);

    for (const EditorAliasInstance *inst : targets)
    {
        if (inst == nullptr)
        {
            continue;
        }
        const int32_t existing = FindEditorLightForAliasInstance(scene, *inst);
        if (existing >= 0)
        {
            EditorLight &light = scene.lights[size_t(existing)];
            if (light.emitterUniqueID != 0u)
            {
                if (!light.enabled)
                {
                    result.emitterUniqueIDsToEnable.push_back(light.emitterUniqueID);
                }
            }
            else if (!light.enabled)
            {
                light.enabled = true;
                result.reenabledMap++;
            }
            continue;
        }

        const int32_t bspIdx =
            inst->isDecoration ? -1 : FindBestMatchingBspLight(bspLights, usedBsp, *inst);
        EditorLight restored;
        if (bspIdx >= 0)
        {
            usedBsp[size_t(bspIdx)] = true;
            restored = bspLights[size_t(bspIdx)];
            restored.enabled = true;
        }
        else
        {
            restored = BuildFallbackLightForAliasInstance(scene, *inst);
        }
        const size_t insertPos = CountLeadingBspLights(scene.lights);
        scene.lights.insert(scene.lights.begin() + std::ptrdiff_t(insertPos),
                            std::move(restored));
        result.added++;
    }
    return result;
}
