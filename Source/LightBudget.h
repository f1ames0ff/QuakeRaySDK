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

// Pure, dependency-free budget rules and tail-pool packing helpers of the light buffers, shared by
// LightManager / VulkanDevice and the CPU/GPU regression tests (Tests/LightGridTests.cpp,
// Tests/IdTech8LightingGpuSmoke.cpp).

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "qray/qray.h"

namespace qray
{

// Resolves Direct ReSTIR enable and candidate count from QrDrawFrameIlluminationParams:
// when idTech8Configured == QR_FALSE (legacy zero-initialized struct), Direct ReSTIR defaults ON
// (enabled = 1, candidates = 8 unless explicitly > 0); when configured, host values pass through.
inline void ResolveEffectiveRestirParams(bool idTech8Configured,
                                         uint32_t requestedEnabled,
                                         uint32_t requestedCandidates,
                                         uint32_t &outEnabled,
                                         uint32_t &outCandidates)
{
    if (!idTech8Configured)
    {
        outEnabled = 1u;
        outCandidates = requestedCandidates > 0u ? std::clamp(requestedCandidates, 1u, 64u) : 8u;
        return;
    }

    outEnabled = requestedEnabled != 0u ? 1u : 0u;
    outCandidates = std::clamp(requestedCandidates, 1u, 64u);
}

// The per-(cluster, slot, side) visibility counters (144 MiB, a 48 MiB clear per frame) are only
// consumed on the legacy cluster-list fallback path:
//   * Nothing reads or writes them when no cluster lists have been published.
//   * RtRaygenDirect only calls q2AccumulateLightStats when !useRestir && !sampledFromGrid, and
//     RtQ2Indirect only runs when Final Gather is off and !sampledFromGrid.
//   * When the cascaded light grid is active (covering 4096 m around the camera) or both ReSTIR
//     and Final Gather are active, skipping stats allocation and per-frame fills saves 144 MiB
//     VRAM + 48 MiB/frame transfer traffic while keeping the non-grid cluster fallback intact.
inline uint32_t ResolveEffectiveLightStatsMode(uint32_t requestedMode,
                                               bool restirActive,
                                               bool lightGridActive,
                                               bool finalGatherActive,
                                               bool hasClusterLists)
{
    if (requestedMode == 0u || !hasClusterLists)
    {
        return 0u;
    }

    if (lightGridActive || (restirActive && finalGatherActive))
    {
        return 0u;
    }

    return requestedMode;
}

// Capacity (in elements) of a lazily grown cluster-list buffer: monotonic power-of-two growth
// starting from at least 'minCapacity' once demand exceeds 'currentCapacity', capped at
// 'maxCapacity'.
inline uint32_t GrowClusterListCapacity(uint32_t currentCapacity, uint32_t demand,
                                        uint32_t minCapacity, uint32_t maxCapacity)
{
    if (demand <= currentCapacity)
    {
        return currentCapacity;
    }

    uint64_t cap = minCapacity > 0u ? minCapacity : 1u;
    while (cap < uint64_t(demand))
    {
        cap <<= 1u;
    }

    return cap > uint64_t(maxCapacity) ? maxCapacity : uint32_t(cap);
}

// IEEE-754 safe packing of (poolBase < 262144, 1 <= poolCount <= 3968) into ShLightGridTail::
// tailInvProb (float): bit 30 is forced to 1 and bit 31 to 0, while the top 7 bits of
// (poolCount - 1) <= 0xF7F land in exponent bits [29:23] <= 123, so the resulting exponent lies
// strictly in [128, 251] — always a finite, normal, positive float (never subnormal/Inf/NaN).
constexpr uint32_t kLightGridTailPoolMaxCount = 3968u;
constexpr uint32_t kLightGridTailPoolBaseMask = 0x3FFFFu;
constexpr uint32_t kLightGridTailPoolTagMask = 0xC0000000u;
constexpr uint32_t kLightGridTailPoolTagValue = 0x40000000u;

inline bool PackLightGridTailPoolDesc(uint32_t poolBase, uint32_t poolCount, uint32_t poolCapacity, float &outFloat)
{
    if (poolCount == 0u || poolCount > kLightGridTailPoolMaxCount ||
        poolBase > kLightGridTailPoolBaseMask ||
        uint64_t(poolBase) + uint64_t(poolCount) > uint64_t(poolCapacity))
    {
        return false;
    }

    const uint32_t bits =
        kLightGridTailPoolTagValue | (poolBase & kLightGridTailPoolBaseMask) | (((poolCount - 1u) & 0xFFFu) << 18u);
    std::memcpy(&outFloat, &bits, sizeof(outFloat));
    return std::isfinite(outFloat) && outFloat > 0.0f;
}

inline bool UnpackLightGridTailPoolDesc(float encodedFloat, uint32_t poolCapacity,
                                        uint32_t &outPoolBase, uint32_t &outPoolCount)
{
    uint32_t bits = 0u;
    std::memcpy(&bits, &encodedFloat, sizeof(bits));
    if ((bits & kLightGridTailPoolTagMask) != kLightGridTailPoolTagValue)
    {
        return false;
    }

    const uint32_t base = bits & kLightGridTailPoolBaseMask;
    const uint32_t count = ((bits >> 18u) & 0xFFFu) + 1u;
    if (count > kLightGridTailPoolMaxCount || uint64_t(base) + uint64_t(count) > uint64_t(poolCapacity))
    {
        return false;
    }

    outPoolBase = base;
    outPoolCount = count;
    return true;
}

// Mirrors q2LightGridTailHash in Source/Shaders/Q2LightGrid.hlsli for CPU unit verification.
inline uint32_t LightGridTailFrameHash(uint32_t cell, uint32_t frameId)
{
    uint32_t v = cell ^ (frameId * 0x9e3779b9u) ^ 0x6a09e667u;
    v ^= v >> 16u;
    v *= 0x7feb352du;
    v ^= v >> 15u;
    v *= 0x846ca68bu;
    v ^= v >> 16u;
    return v;
}

// Internal test-only diagnostics (implemented in Source/qray.cpp + VulkanDevice.cpp, not part of
// the public C ABI) so GPU smoke tests can directly verify lazy VRAM and dispatch counts.
struct LightMemoryDiagnostics
{
    uint64_t lightStatsDeviceBytes = 0;
    uint64_t lightStatsFillCount = 0;
    uint64_t clusterListDeviceBytes = 0;
    uint64_t clusterListStagingBytes = 0;
    uint64_t lightVolumeProbesDeviceBytes = 0;
    uint64_t lightGridIdsDeviceBytes = 0;
    uint64_t gridBuildDispatchCount = 0;
};

bool GetLightMemoryDiagnostics(QrInstance qrInstance, LightMemoryDiagnostics &outDiagnostics);

}
