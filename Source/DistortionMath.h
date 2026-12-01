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

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace qray
{

inline constexpr uint32_t kMaxDistortionPrimitives = 64u;

enum class DistortionPrimitiveType : uint32_t
{
    HeatHaze = 0,
    Shockwave = 1,
    Vortex = 2,
    HeatBox = 3,
};

struct DistortionPrimitive
{
    DistortionPrimitiveType type = DistortionPrimitiveType::HeatHaze;
    float position[3] = {};
    float axis[3] = {};
    float radius = 0.0f;
    float height = 0.0f;
    float strength = 0.0f;
    float frequency = 1.0f;
    float speed = 1.0f;
    float dispersion = 0.0f;
    float rimHighlight = 0.0f;
    float fade = 1.0f;
    float seed = 0.0f;
};

// 64-byte std430 GPU primitive payload mirroring ShDistortionPrimitive in DistortionCommon.hlsli.
struct GpuDistortionPrimitive
{
    float posRadius[4] = {};   // xyz = world position (m), w = radius (m)
    float axisHeight[4] = {};  // xyz = normalized axis (or 0 -> worldUpVector), w = height (m)
    float params0[4] = {};     // x = strength * typeScale, y = frequency, z = speed, w = dispersion * chromaticScale
    float params1[4] = {};     // x = type (0/1/2), y = rimHighlight, z = fade, w = seed
};

static_assert(sizeof(GpuDistortionPrimitive) == 64, "GpuDistortionPrimitive must match 64-byte std430 layout");
static_assert(alignof(GpuDistortionPrimitive) >= 4, "GpuDistortionPrimitive must be 4-byte aligned");

struct DistortionCamera
{
    float position[3] = { 0.0f, 0.0f, 0.0f };
    float forward[3] = { 0.0f, 0.0f, -1.0f };
    float right[3] = { 1.0f, 0.0f, 0.0f };
    float up[3] = { 0.0f, 1.0f, 0.0f };
    float tanHalfFovX = 1.0f;
    float tanHalfFovY = 1.0f;
    float nearPlane = 0.01f;
    float farPlane = 10000.0f;
};

struct DistortionCullScales
{
    float heatHazeScale = 1.0f;
    float shockwaveScale = 1.0f;
    float vortexScale = 1.0f;
    float chromaticScale = 1.0f;
};

struct DistortionCullInputs
{
    const DistortionPrimitive *primitives = nullptr;
    uint32_t primitiveCount = 0;
    DistortionCamera camera = {};
    bool enableFrustumCulling = true;
    float worldUpVector[3] = { 0.0f, 0.0f, 1.0f };
    DistortionCullScales scales = {};
    uint32_t maxOutput = kMaxDistortionPrimitives;
};

namespace detail
{

inline float SanitizeFinite(float v, float fallback = 0.0f)
{
    return std::isfinite(v) ? v : fallback;
}

inline float SanitizeNonNegative(float v)
{
    return (std::isfinite(v) && v > 0.0f) ? v : 0.0f;
}

inline bool IsFiniteVec3(const float v[3])
{
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

inline float Dot3(const float a[3], const float b[3])
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

inline bool TryNormalizeVec3(const float src[3], float threshold, float dst[3])
{
    const float sx = SanitizeFinite(src[0]);
    const float sy = SanitizeFinite(src[1]);
    const float sz = SanitizeFinite(src[2]);
    const float lenSq = sx * sx + sy * sy + sz * sz;
    if (!(lenSq > threshold * threshold))
    {
        dst[0] = 0.0f;
        dst[1] = 0.0f;
        dst[2] = 0.0f;
        return false;
    }

    const float invLen = 1.0f / std::sqrt(lenSq);
    dst[0] = sx * invLen;
    dst[1] = sy * invLen;
    dst[2] = sz * invLen;
    return true;
}

inline float TypeScaleForPrimitive(DistortionPrimitiveType type, const DistortionCullScales &scales)
{
    switch (type)
    {
        case DistortionPrimitiveType::HeatHaze:
        case DistortionPrimitiveType::HeatBox:
            return SanitizeNonNegative(scales.heatHazeScale);
        case DistortionPrimitiveType::Shockwave:
            return SanitizeNonNegative(scales.shockwaveScale);
        case DistortionPrimitiveType::Vortex:
            return SanitizeNonNegative(scales.vortexScale);
        default:
            return 0.0f;
    }
}

struct BoundSphere
{
    float center[3] = {};
    float radius = 0.0f;
};

inline BoundSphere ComputeBoundingSphere(const DistortionPrimitive &src,
                                         const float *plumeUp,
                                         float radius,
                                         float height)
{
    BoundSphere sphere;
    sphere.center[0] = src.position[0];
    sphere.center[1] = src.position[1];
    sphere.center[2] = src.position[2];

    if (src.type == DistortionPrimitiveType::HeatBox)
    {
        const float hx = SanitizeNonNegative(src.axis[0]);
        const float hy = SanitizeNonNegative(src.axis[1]);
        const float hz = SanitizeNonNegative(src.axis[2]);
        sphere.radius = std::sqrt(hx * hx + hy * hy + hz * hz);
        return sphere;
    }

    if (src.type == DistortionPrimitiveType::HeatHaze)
    {
        const float halfH = 0.5f * height;
        sphere.center[0] += plumeUp[0] * halfH;
        sphere.center[1] += plumeUp[1] * halfH;
        sphere.center[2] += plumeUp[2] * halfH;
        sphere.radius = radius + halfH;
        return sphere;
    }

    if (src.type == DistortionPrimitiveType::Shockwave)
    {
        const float shellThickness = height > 1e-4f ? height : std::max(radius * 0.25f, 0.15f);
        sphere.radius = radius + 0.5f * shellThickness;
        return sphere;
    }

    if (height > 1e-4f)
    {
        const float halfH = 0.5f * height;
        sphere.radius = std::sqrt(radius * radius + halfH * halfH);
    }
    else
    {
        sphere.radius = radius;
    }
    return sphere;
}

inline bool IsSphereInCameraFrustum(const float center[3], float boundRadius, const DistortionCamera &cam)
{
    const float delta[3] = {
        center[0] - cam.position[0],
        center[1] - cam.position[1],
        center[2] - cam.position[2],
    };

    const float forwardDist = Dot3(delta, cam.forward);
    if (forwardDist + boundRadius < cam.nearPlane || forwardDist - boundRadius > cam.farPlane)
    {
        return false;
    }

    const float tanX = SanitizeNonNegative(cam.tanHalfFovX);
    const float tanY = SanitizeNonNegative(cam.tanHalfFovY);
    const float secX = std::sqrt(1.0f + tanX * tanX);
    const float secY = std::sqrt(1.0f + tanY * tanY);

    const float rightDist = std::abs(Dot3(delta, cam.right));
    if (rightDist > forwardDist * tanX + boundRadius * secX)
    {
        return false;
    }

    const float upDist = std::abs(Dot3(delta, cam.up));
    return upDist <= forwardDist * tanY + boundRadius * secY;
}

struct PackedDistortionCandidate
{
    float surfaceDist = 0.0f;
    float centerDistSq = 0.0f;
    GpuDistortionPrimitive gpu = {};
};

inline bool TryBuildCandidate(const DistortionPrimitive &src,
                              const DistortionCullInputs &inputs,
                              const float normalizedWorldUp[3],
                              PackedDistortionCandidate &outCandidate)
{
    if (!IsFiniteVec3(src.position))
    {
        return false;
    }

    const float typeScale = TypeScaleForPrimitive(src.type, inputs.scales);
    const float strength = SanitizeNonNegative(src.strength);
    const float fade = std::clamp(SanitizeNonNegative(src.fade), 0.0f, 1.0f);
    const float effectiveStrength = strength * typeScale * fade;
    if (!(effectiveStrength > 1e-6f))
    {
        return false;
    }

    const float radius = SanitizeNonNegative(src.radius);
    const float height = SanitizeNonNegative(src.height);
    float packedAxis[3] = {};
    BoundSphere bound;

    if (src.type == DistortionPrimitiveType::HeatBox)
    {
        packedAxis[0] = SanitizeNonNegative(src.axis[0]);
        packedAxis[1] = SanitizeNonNegative(src.axis[1]);
        packedAxis[2] = SanitizeNonNegative(src.axis[2]);
        if (!(packedAxis[0] > 1e-4f && packedAxis[1] > 1e-4f && packedAxis[2] > 1e-4f))
        {
            return false;
        }
        bound = ComputeBoundingSphere(src, normalizedWorldUp, radius, height);
    }
    else
    {
        if (!(radius > 1e-5f))
        {
            return false;
        }
        const bool hasAxis = TryNormalizeVec3(src.axis, 1e-3f, packedAxis);
        const float *plumeUp = hasAxis ? packedAxis : normalizedWorldUp;
        bound = ComputeBoundingSphere(src, plumeUp, radius, height);
    }

    if (inputs.enableFrustumCulling && !IsSphereInCameraFrustum(bound.center, bound.radius, inputs.camera))
    {
        return false;
    }

    const float dx = bound.center[0] - inputs.camera.position[0];
    const float dy = bound.center[1] - inputs.camera.position[1];
    const float dz = bound.center[2] - inputs.camera.position[2];
    const float centerDistSq = dx * dx + dy * dy + dz * dz;
    const float centerDist = std::sqrt(centerDistSq);

    outCandidate.surfaceDist = std::max(0.0f, centerDist - bound.radius);
    outCandidate.centerDistSq = centerDistSq;

    GpuDistortionPrimitive &gpu = outCandidate.gpu;
    gpu.posRadius[0] = src.position[0];
    gpu.posRadius[1] = src.position[1];
    gpu.posRadius[2] = src.position[2];
    gpu.posRadius[3] = radius;

    gpu.axisHeight[0] = packedAxis[0];
    gpu.axisHeight[1] = packedAxis[1];
    gpu.axisHeight[2] = packedAxis[2];
    gpu.axisHeight[3] = height;

    gpu.params0[0] = strength * typeScale;
    gpu.params0[1] = SanitizeNonNegative(src.frequency);
    gpu.params0[2] = SanitizeNonNegative(src.speed);
    gpu.params0[3] = SanitizeNonNegative(src.dispersion) * SanitizeNonNegative(inputs.scales.chromaticScale);

    gpu.params1[0] = static_cast<float>(static_cast<uint32_t>(src.type));
    gpu.params1[1] = SanitizeNonNegative(src.rimHighlight);
    gpu.params1[2] = fade;
    gpu.params1[3] = SanitizeFinite(src.seed);
    return true;
}

} // namespace detail

// Extracts DistortionCamera from column-major ShGlobalUniform invView & projection matrices.
inline bool ExtractDistortionCameraFromUniform(const float invView[16],
                                               const float projection[16],
                                               float nearPlane,
                                               float farPlane,
                                               DistortionCamera &outCamera)
{
    if (invView == nullptr || projection == nullptr)
    {
        return false;
    }

    const float pos[3] = { invView[12], invView[13], invView[14] };
    const float rightRaw[3] = { invView[0], invView[1], invView[2] };
    const float upRaw[3] = { invView[4], invView[5], invView[6] };
    const float fwdRaw[3] = { -invView[8], -invView[9], -invView[10] };

    if (!detail::IsFiniteVec3(pos) ||
        !detail::TryNormalizeVec3(rightRaw, 1e-4f, outCamera.right) ||
        !detail::TryNormalizeVec3(upRaw, 1e-4f, outCamera.up) ||
        !detail::TryNormalizeVec3(fwdRaw, 1e-4f, outCamera.forward))
    {
        return false;
    }

    const float projX = std::abs(detail::SanitizeFinite(projection[0]));
    const float projY = std::abs(detail::SanitizeFinite(projection[5]));
    if (!(projX > 1e-5f) || !(projY > 1e-5f))
    {
        return false;
    }

    outCamera.position[0] = pos[0];
    outCamera.position[1] = pos[1];
    outCamera.position[2] = pos[2];
    outCamera.tanHalfFovX = 1.0f / projX;
    outCamera.tanHalfFovY = 1.0f / projY;

    const float p10 = detail::SanitizeFinite(projection[10]);
    const float p14 = detail::SanitizeFinite(projection[14]);
    float derivedNear = 0.01f;
    float derivedFar = 10000.0f;
    if (p10 < -1.0f && p14 < 0.0f)
    {
        derivedNear = p14 / p10;
        derivedFar = p14 / (p10 + 1.0f);
    }

    const float safeNear = detail::SanitizeNonNegative(nearPlane);
    const float safeFar = detail::SanitizeNonNegative(farPlane);
    outCamera.nearPlane = safeNear > 0.0f ? safeNear : std::max(derivedNear, 1e-4f);
    outCamera.farPlane = safeFar > outCamera.nearPlane ? safeFar : std::max(derivedFar, outCamera.nearPlane + 1.0f);
    return true;
}

// Sanitizes, frustum-culls, distance-sorts, and packs up to kMaxDistortionPrimitives primitives.
inline uint32_t CullAndPackDistortions(const DistortionCullInputs &inputs, GpuDistortionPrimitive *outPacked)
{
    if (inputs.primitives == nullptr || inputs.primitiveCount == 0 || outPacked == nullptr || inputs.maxOutput == 0)
    {
        return 0;
    }

    float normalizedUp[3] = { 0.0f, 0.0f, 1.0f };
    if (!detail::TryNormalizeVec3(inputs.worldUpVector, 1e-4f, normalizedUp))
    {
        normalizedUp[0] = 0.0f;
        normalizedUp[1] = 0.0f;
        normalizedUp[2] = 1.0f;
    }

    std::vector<detail::PackedDistortionCandidate> candidates;
    candidates.reserve(std::min(inputs.primitiveCount, 256u));

    for (uint32_t i = 0; i < inputs.primitiveCount; ++i)
    {
        detail::PackedDistortionCandidate candidate;
        if (detail::TryBuildCandidate(inputs.primitives[i], inputs, normalizedUp, candidate))
        {
            candidates.push_back(candidate);
        }
    }

    const uint32_t limit = std::min(inputs.maxOutput, kMaxDistortionPrimitives);
    const uint32_t count = std::min(static_cast<uint32_t>(candidates.size()), limit);
    if (count == 0)
    {
        return 0;
    }

    auto cmp = [](const detail::PackedDistortionCandidate &a, const detail::PackedDistortionCandidate &b)
    {
        if (a.surfaceDist != b.surfaceDist)
        {
            return a.surfaceDist < b.surfaceDist;
        }
        return a.centerDistSq < b.centerDistSq;
    };

    if (candidates.size() > count)
    {
        std::nth_element(candidates.begin(), candidates.begin() + count, candidates.end(), cmp);
    }
    std::sort(candidates.begin(), candidates.begin() + count, cmp);

    for (uint32_t i = 0; i < count; ++i)
    {
        outPacked[i] = candidates[i].gpu;
    }
    return count;
}

} // namespace qray
