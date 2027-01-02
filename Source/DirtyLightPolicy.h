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

// Pure (GPU-free) classification helpers that turn a light-grid source appear, disappear,
// move, or power change into a tiered DirtyLightAabb decision and spatial half-extent.

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace qray
{

constexpr float kDirtyLightMinPower = 0.25f;
constexpr float kDirtyLightExtinctionMinPower = 0.08f;
constexpr float kDirtyLightMinDeltaPower = 0.20f;
constexpr float kDirtyLightProbeFlushPower = 0.50f;
constexpr float kDirtyLightScreenStalePower = 6.0f;
constexpr float kDirtyLightMoveScreenStalePower = 16.0f;
constexpr uint32_t kDirtyLightTtlMajorFrames = 8u;
constexpr uint32_t kDirtyLightTtlModerateFrames = 5u;
constexpr uint32_t kDirtyLightTtlMinorFrames = 4u;

struct DirtyLightDecision
{
    bool     emit = false;
    uint32_t screenStaleFrames = 0u;
    uint32_t probeStaleFrames = 0u;
    uint32_t ttlFrames = 0u;
};

// Bounds the dirty AABB half-extent in metres from light reach and luminous power.
inline float ComputeDirtyLightHalfExtent(float reach, float power, bool isExtinction = false)
{
    const float maxExtent = isExtinction ? 16.0f : 12.0f;
    const float powerScale = (isExtinction && power >= kDirtyLightMinPower)
        ? 24.0f
        : (isExtinction ? 8.0f : 3.5f);
    const float reachBound = std::clamp(std::isfinite(reach) ? reach : 4.0f, 1.5f, maxExtent);
    const float powerBound = std::clamp(std::sqrt(std::max(power, 0.0f) * powerScale), 0.75f, maxExtent);
    return std::min(reachBound, powerBound);
}

inline DirtyLightDecision ClassifyDirtyLightDropTier(float effectivePower)
{
    if (effectivePower >= kDirtyLightScreenStalePower)
    {
        return { true, 2u, kDirtyLightTtlMajorFrames, kDirtyLightTtlMajorFrames };
    }
    if (effectivePower >= kDirtyLightProbeFlushPower)
    {
        return { true, 0u, kDirtyLightTtlModerateFrames, kDirtyLightTtlModerateFrames };
    }
    return { true, 0u, 0u, kDirtyLightTtlMinorFrames };
}

// Classifies a light-grid change into suppress / geometry-only / probe-flush / screen-stale tiers.
inline DirtyLightDecision ClassifyDirtyLightChange(float effectivePower, float deltaPower,
                                                   bool movedOnly, bool isPowerDrop = true,
                                                   bool isExtinction = false)
{
    const bool useExtFloor = (!movedOnly && isPowerDrop && isExtinction);
    const float minPower = useExtFloor ? kDirtyLightExtinctionMinPower : kDirtyLightMinPower;
    const float minDelta = useExtFloor ? kDirtyLightExtinctionMinPower : kDirtyLightMinDeltaPower;
    if (!std::isfinite(effectivePower) || !std::isfinite(deltaPower) || effectivePower < minPower)
    {
        return {};
    }
    if (movedOnly)
    {
        const uint32_t stale = (effectivePower >= kDirtyLightMoveScreenStalePower) ? 1u : 0u;
        return { true, stale, 0u, kDirtyLightTtlMinorFrames };
    }
    if (deltaPower < minDelta)
    {
        return {};
    }
    if (!isPowerDrop)
    {
        return { true, 0u, 0u, kDirtyLightTtlMinorFrames };
    }
    return ClassifyDirtyLightDropTier(effectivePower);
}

} // namespace qray
