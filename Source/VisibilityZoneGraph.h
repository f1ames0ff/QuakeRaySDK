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

#include <qray/qray.h>

#include <array>
#include <bit>
#include <cstdint>
#include <vector>

#include "LightGrid.h"

namespace qray
{

constexpr float kVisibilityZoneUnboundedReachMeters = 200.0f;

class ZoneBitset
{
public:
    void Resize(uint32_t bitCount)
    {
        numBits = bitCount;
        words.assign((bitCount + 63u) >> 6u, 0ull);
    }

    void ClearAll() noexcept
    {
        for (uint64_t &w : words)
        {
            w = 0ull;
        }
    }

    void SetAll() noexcept
    {
        for (uint64_t &w : words)
        {
            w = ~0ull;
        }
        const uint32_t rem = numBits & 63u;
        if (rem != 0u && !words.empty())
        {
            words.back() = (uint64_t(1u) << rem) - 1ull;
        }
    }

    void Set(uint32_t bit) noexcept
    {
        if (bit < numBits)
        {
            words[bit >> 6u] |= (uint64_t(1u) << (bit & 63u));
        }
    }

    void Clear(uint32_t bit) noexcept
    {
        if (bit < numBits)
        {
            words[bit >> 6u] &= ~(uint64_t(1u) << (bit & 63u));
        }
    }

    bool Test(uint32_t bit) const noexcept
    {
        if (bit >= numBits)
        {
            return false;
        }
        return (words[bit >> 6u] & (uint64_t(1u) << (bit & 63u))) != 0ull;
    }

    void OrWith(const ZoneBitset &other) noexcept
    {
        const size_t n = words.size() < other.words.size() ? words.size() : other.words.size();
        for (size_t i = 0u; i < n; ++i)
        {
            words[i] |= other.words[i];
        }
    }

    void AndWith(const ZoneBitset &other) noexcept
    {
        const size_t n = words.size() < other.words.size() ? words.size() : other.words.size();
        for (size_t i = 0u; i < n; ++i)
        {
            words[i] &= other.words[i];
        }
        for (size_t i = n; i < words.size(); ++i)
        {
            words[i] = 0ull;
        }
    }

    bool Intersects(const ZoneBitset &other) const noexcept
    {
        const size_t n = words.size() < other.words.size() ? words.size() : other.words.size();
        for (size_t i = 0u; i < n; ++i)
        {
            if ((words[i] & other.words[i]) != 0ull)
            {
                return true;
            }
        }
        return false;
    }

    bool Any() const noexcept
    {
        for (uint64_t w : words)
        {
            if (w != 0ull)
            {
                return true;
            }
        }
        return false;
    }

    uint32_t PopCount() const noexcept
    {
        uint32_t total = 0u;
        for (uint64_t w : words)
        {
            total += static_cast<uint32_t>(std::popcount(w));
        }
        return total;
    }

    uint32_t Size() const noexcept { return numBits; }
    const std::vector<uint64_t> &Words() const noexcept { return words; }

private:
    uint32_t numBits = 0u;
    std::vector<uint64_t> words;
};

struct VisibilityZoneMetric
{
    float aabbMin[3] = {};
    float aabbMax[3] = {};
    QrVisibilityZoneFlags flags = 0u;
};

struct VisibilityPortalMetric
{
    uint32_t zoneA = QR_VISIBILITY_ZONE_NONE;
    uint32_t zoneB = QR_VISIBILITY_ZONE_NONE;
    float aabbMin[3] = {};
    float aabbMax[3] = {};
    QrVisibilityPortalFlags flags = 0u;
    bool hasBounds = false;
};

struct VisibilityZoneLightQuery
{
    float origin[3] = {};
    float emitNormal[3] = {};
    bool hasEmitNormal = false;
    float radius = 0.0f;
    float reach = 0.0f;
    const LightGridObb *pObb = nullptr;
    uint32_t explicitZoneId = QR_VISIBILITY_ZONE_NONE;
};

struct VisibilityZoneFrameState
{
    uint64_t topologyGeneration = 0u;
    bool active = false;
    bool failSafeAllActive = false;
    bool hasPortals = false;
    bool hasPvs = false;
    bool cullStaticActive = false;
    bool cullLightsActive = false;
    bool cullDynamicActive = false;
    bool cullEffectsActive = false;
    uint32_t zoneCount = 0u;
    uint32_t totalPortals = 0u;
    uint32_t closedPortals = 0u;
    ZoneBitset openReachableZones;
    ZoneBitset visibleZones;
    ZoneBitset activeGeomZones;
    std::vector<uint8_t> portalClosed;
    std::vector<std::array<float, 6>> closedBoundaryPortalAabbs;
};

class VisibilityZoneGraph;

struct VisibilityZoneEvalContext
{
    const VisibilityZoneGraph *pGraph = nullptr;
    VisibilityZoneFrameState *pState = nullptr;
};

class VisibilityZoneGraph
{
public:
    void Clear();

    bool UploadTopology(const std::vector<VisibilityZoneMetric> &inZones,
                        const std::vector<VisibilityPortalMetric> &inPortals,
                        const uint8_t *pPvsMatrix,
                        uint32_t pvsRowStrideBytes,
                        const std::vector<uint32_t> &inClusterToZone,
                        QrVisibilityTopologyFlags inFlags);

    bool SetPortalStates(const uint32_t *pPortalIndices,
                         const QrVisibilityPortalFlags *pFlags,
                         uint32_t count);

    bool SetCameraZone(uint32_t zoneIndex);

    bool HasTopology() const noexcept { return !zones.empty() && (hasPortals || hasPvs); }
    bool HasAutoBlockerPortals() const noexcept { return hasAutoBlockerPortals; }
    uint64_t GetTopologyGeneration() const noexcept { return topologyGeneration; }
    uint32_t GetZoneCount() const noexcept { return static_cast<uint32_t>(zones.size()); }
    uint32_t GetPortalCount() const noexcept { return static_cast<uint32_t>(portals.size()); }
    QrVisibilityTopologyFlags GetTopologyFlags() const noexcept { return topologyFlags; }

    void EvaluateFrame(const float cameraPos[3],
                       const std::vector<std::array<float, 6>> &opaqueBlockerAabbs,
                       VisibilityZoneFrameState &outState) const;

    bool IsLightVisible(const VisibilityZoneFrameState &state,
                        const VisibilityZoneLightQuery &query,
                        ZoneBitset &ioSurvivingLightZones,
                        ZoneBitset &ioBridgeZones) const;

    void FinalizeGeomZones(VisibilityZoneFrameState &state,
                           const ZoneBitset &survivingLightZones,
                           const ZoneBitset &lightBridgeZones) const;

    bool IsWorldAabbVisible(const VisibilityZoneFrameState &state,
                            const float aabbMin[3],
                            const float aabbMax[3],
                            const ZoneBitset &zoneMask,
                            bool protectClosedBoundaryPortals) const noexcept;

    uint32_t MapClusterToZone(uint32_t cluster) const noexcept;
    void CollectOverlappingZones(const float aabbMin[3],
                                 const float aabbMax[3],
                                 std::vector<uint32_t> &outZones) const;

private:
    struct PortalEdge
    {
        uint32_t neighborZone = 0u;
        uint32_t portalIndex = 0u;
    };

    bool BuildPvs(uint32_t zoneCount, const uint8_t *pPvsMatrix, uint32_t pvsRowStrideBytes);
    bool BuildPortals(uint32_t zoneCount, const std::vector<VisibilityPortalMetric> &inPortals);
    void ResolveCameraZones(const float cameraPos[3], std::vector<uint32_t> &outCamZones) const;
    void ComputePortalClosure(const std::vector<std::array<float, 6>> &opaqueBlockerAabbs,
                              std::vector<uint8_t> &outClosed,
                              uint32_t &outClosedCount) const;
    void FloodOpenPortals(const std::vector<uint32_t> &seedZones,
                          const std::vector<uint8_t> &portalClosed,
                          ZoneBitset &outReachable) const;
    void ComputePvsUnion(const std::vector<uint32_t> &seedZones, ZoneBitset &outUnion) const;
    void RebuildClosedBoundaryAabbs(VisibilityZoneFrameState &state,
                                    const ZoneBitset &activeZones) const;
    void ResolveLightZones(const VisibilityZoneLightQuery &query,
                           std::vector<uint32_t> &outLightZones) const;
    void ExpandLightBridgeZones(const VisibilityZoneFrameState &state,
                                uint32_t lightZone,
                                uint32_t visibleZone,
                                ZoneBitset &ioBridgeZones) const;
    bool PvsTest(uint32_t zoneA, uint32_t zoneB) const noexcept;

    uint64_t topologyGeneration = 0u;
    bool hasPortals = false;
    bool hasPvs = false;
    bool hasAutoBlockerPortals = false;
    QrVisibilityTopologyFlags topologyFlags = QR_VISIBILITY_TOPOLOGY_CULL_ALL_BITS;
    uint32_t cameraZoneOverride = QR_VISIBILITY_ZONE_NONE;

    std::vector<VisibilityZoneMetric> zones;
    std::vector<VisibilityPortalMetric> portals;
    std::vector<std::vector<PortalEdge>> adjacency;
    std::vector<ZoneBitset> pvsRows;
    std::vector<uint32_t> clusterToZone;
};

} // namespace qray
