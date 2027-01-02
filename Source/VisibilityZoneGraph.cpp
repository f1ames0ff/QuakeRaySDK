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

#include "VisibilityZoneGraph.h"

#include <algorithm>
#include <cmath>
#include <queue>

namespace qray
{
namespace
{

constexpr float kCameraZonePadMeters = 0.05f;
constexpr float kPortalProtectPadMeters = 0.05f;
constexpr float kBlockerThinPadMeters = 0.05f;
constexpr float kBlockerUvTolMeters = 0.002f;
constexpr float kPortalSampleInsetMeters = 0.002f;
constexpr float kPortalMinOpeningMeters = 0.004f;
constexpr float kLightNormalNudgeMaxMeters = 0.05f;
constexpr float kLightNormalNudgeMinMeters = 0.01f;
constexpr float kLightFallbackBoxHalfMeters = 0.05f;

bool IsFinite3(const float v[3]) noexcept
{
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

bool IsValidAabb(const float minB[3], const float maxB[3]) noexcept
{
    return IsFinite3(minB) && IsFinite3(maxB) &&
           minB[0] <= maxB[0] && minB[1] <= maxB[1] && minB[2] <= maxB[2];
}

void SanitizeAabb(const float inMin[3], const float inMax[3],
                  float outMin[3], float outMax[3]) noexcept
{
    for (int k = 0; k < 3; ++k)
    {
        outMin[k] = std::min(inMin[k], inMax[k]);
        outMax[k] = std::max(inMin[k], inMax[k]);
    }
}

bool PointInsideAabb(const float p[3], const float minB[3],
                     const float maxB[3], float pad = 0.0f) noexcept
{
    return p[0] >= (minB[0] - pad) && p[0] <= (maxB[0] + pad) &&
           p[1] >= (minB[1] - pad) && p[1] <= (maxB[1] + pad) &&
           p[2] >= (minB[2] - pad) && p[2] <= (maxB[2] + pad);
}

bool AabbsOverlap(const float aMin[3], const float aMax[3],
                  const float bMin[3], const float bMax[3],
                  float pad = 0.0f) noexcept
{
    return aMin[0] <= (bMax[0] + pad) && aMax[0] >= (bMin[0] - pad) &&
           aMin[1] <= (bMax[1] + pad) && aMax[1] >= (bMin[1] - pad) &&
           aMin[2] <= (bMax[2] + pad) && aMax[2] >= (bMin[2] - pad);
}

float PointToAabbDistSq(const float p[3], const float minB[3], const float maxB[3]) noexcept
{
    float distSq = 0.0f;
    for (int k = 0; k < 3; ++k)
    {
        float d = 0.0f;
        if (p[k] < minB[k])
        {
            d = minB[k] - p[k];
        }
        else if (p[k] > maxB[k])
        {
            d = p[k] - maxB[k];
        }
        distSq += d * d;
    }
    return distSq;
}

int FindThinAxis(const float minB[3], const float maxB[3]) noexcept
{
    int thinAxis = 0;
    float bestExt = maxB[0] - minB[0];
    for (int k = 1; k < 3; ++k)
    {
        const float ext = maxB[k] - minB[k];
        if (ext < bestExt)
        {
            bestExt = ext;
            thinAxis = k;
        }
    }
    return thinAxis;
}

struct ClippedRect2D
{
    float u0 = 0.0f;
    float v0 = 0.0f;
    float u1 = 0.0f;
    float v1 = 0.0f;
};

struct PortalSamplePlane
{
    int axisU = 0;
    int axisV = 1;
    int thinAxis = 2;
    float thinMin = 0.0f;
    float thinMax = 0.0f;
    float u0 = 0.0f;
    float u1 = 0.0f;
    float v0 = 0.0f;
    float v1 = 0.0f;
};

void CollectClippedPortalBlockers(const PortalSamplePlane &plane,
                                  const std::vector<std::array<float, 6>> &blockers,
                                  std::vector<ClippedRect2D> &outRects,
                                  std::vector<float> &outUs,
                                  std::vector<float> &outVs)
{
    outRects.clear();
    outUs = { plane.u0, plane.u1 };
    outVs = { plane.v0, plane.v1 };
    for (const auto &b : blockers)
    {
        if (b[plane.thinAxis] > plane.thinMax || b[plane.thinAxis + 3] < plane.thinMin)
        {
            continue;
        }
        const float cu0 = std::max(plane.u0, b[plane.axisU] - kBlockerUvTolMeters);
        const float cu1 = std::min(plane.u1, b[plane.axisU + 3] + kBlockerUvTolMeters);
        const float cv0 = std::max(plane.v0, b[plane.axisV] - kBlockerUvTolMeters);
        const float cv1 = std::min(plane.v1, b[plane.axisV + 3] + kBlockerUvTolMeters);
        if (cu1 <= cu0 || cv1 <= cv0)
        {
            continue;
        }
        outRects.push_back({ cu0, cv0, cu1, cv1 });
        outUs.push_back(cu0);
        outUs.push_back(cu1);
        outVs.push_back(cv0);
        outVs.push_back(cv1);
    }
    std::sort(outUs.begin(), outUs.end());
    std::sort(outVs.begin(), outVs.end());
}

bool IsPointCoveredByRects(float su, float sv, const std::vector<ClippedRect2D> &rects) noexcept
{
    for (const ClippedRect2D &r : rects)
    {
        if (su >= r.u0 && su <= r.u1 && sv >= r.v0 && sv <= r.v1)
        {
            return true;
        }
    }
    return false;
}

bool IsPortalSealedByOpaqueBlockers(const VisibilityPortalMetric &portal,
                                    const std::vector<std::array<float, 6>> &blockers) noexcept
{
    if (!portal.hasBounds || blockers.empty())
    {
        return false;
    }
    const int thinAxis = FindThinAxis(portal.aabbMin, portal.aabbMax);
    const int axisU = (thinAxis + 1) % 3;
    const int axisV = (thinAxis + 2) % 3;
    const float extU = portal.aabbMax[axisU] - portal.aabbMin[axisU];
    const float extV = portal.aabbMax[axisV] - portal.aabbMin[axisV];
    if (extU <= kPortalMinOpeningMeters || extV <= kPortalMinOpeningMeters)
    {
        return false;
    }

    const PortalSamplePlane plane{
        axisU,
        axisV,
        thinAxis,
        portal.aabbMin[thinAxis] - kBlockerThinPadMeters,
        portal.aabbMax[thinAxis] + kBlockerThinPadMeters,
        portal.aabbMin[axisU] + kPortalSampleInsetMeters,
        portal.aabbMax[axisU] - kPortalSampleInsetMeters,
        portal.aabbMin[axisV] + kPortalSampleInsetMeters,
        portal.aabbMax[axisV] - kPortalSampleInsetMeters,
    };

    try
    {
        std::vector<ClippedRect2D> rects;
        std::vector<float> us;
        std::vector<float> vs;
        CollectClippedPortalBlockers(plane, blockers, rects, us, vs);
        if (rects.empty())
        {
            return false;
        }
        for (size_t i = 0u; i + 1u < us.size(); ++i)
        {
            if (us[i + 1u] - us[i] <= 1.0e-5f)
            {
                continue;
            }
            const float midU = 0.5f * (us[i] + us[i + 1u]);
            for (size_t j = 0u; j + 1u < vs.size(); ++j)
            {
                if (vs[j + 1u] - vs[j] <= 1.0e-5f)
                {
                    continue;
                }
                const float midV = 0.5f * (vs[j] + vs[j + 1u]);
                if (!IsPointCoveredByRects(midU, midV, rects))
                {
                    return false;
                }
            }
        }
        return true;
    }
    catch (...)
    {
        return false;
    }
}

void ComputeEmitterAabb(const VisibilityZoneLightQuery &query,
                        float outMin[3],
                        float outMax[3]) noexcept
{
    if (query.pObb != nullptr && query.pObb->active)
    {
        const LightGridObb &obb = *query.pObb;
        for (int k = 0; k < 3; ++k)
        {
            const float half = std::fabs(obb.axisX[k]) * obb.halfExtents[0] +
                               std::fabs(obb.axisY[k]) * obb.halfExtents[1] +
                               std::fabs(obb.axisZ[k]) * obb.halfExtents[2];
            outMin[k] = obb.center[k] - half;
            outMax[k] = obb.center[k] + half;
        }
        return;
    }
    const float r = std::max(std::isfinite(query.radius) ? query.radius : 0.0f,
                             kLightFallbackBoxHalfMeters);
    for (int k = 0; k < 3; ++k)
    {
        outMin[k] = query.origin[k] - r;
        outMax[k] = query.origin[k] + r;
    }
}

bool TryComputeLightProbePos(const VisibilityZoneLightQuery &query, float outPos[3]) noexcept
{
    for (int k = 0; k < 3; ++k)
    {
        outPos[k] = query.origin[k];
    }
    if (!query.hasEmitNormal || !IsFinite3(query.emitNormal))
    {
        return true;
    }
    const float nx = query.emitNormal[0];
    const float ny = query.emitNormal[1];
    const float nz = query.emitNormal[2];
    const float lenSq = nx * nx + ny * ny + nz * nz;
    if (lenSq <= 1.0e-8f)
    {
        return true;
    }
    const float invLen = 1.0f / std::sqrt(lenSq);
    const float r = std::isfinite(query.radius) ? std::max(query.radius, 0.0f) : 0.0f;
    const float nudge = std::min(kLightNormalNudgeMaxMeters,
                                 std::max(kLightNormalNudgeMinMeters, r * 0.25f));
    outPos[0] += nx * invLen * nudge;
    outPos[1] += ny * invLen * nudge;
    outPos[2] += nz * invLen * nudge;
    return true;
}

bool TestZoneFlagsSolid(QrVisibilityZoneFlags flags) noexcept
{
    return (flags & QR_VISIBILITY_ZONE_SOLID_BIT) != 0u;
}

bool TestZoneFlagsAlwaysActive(QrVisibilityZoneFlags flags) noexcept
{
    return (flags & QR_VISIBILITY_ZONE_ALWAYS_ACTIVE_BIT) != 0u;
}

} // namespace

void VisibilityZoneGraph::Clear()
{
    zones.clear();
    portals.clear();
    adjacency.clear();
    pvsRows.clear();
    clusterToZone.clear();
    hasPortals = false;
    hasPvs = false;
    hasAutoBlockerPortals = false;
    topologyFlags = QR_VISIBILITY_TOPOLOGY_CULL_ALL_BITS;
    cameraZoneOverride = QR_VISIBILITY_ZONE_NONE;
    ++topologyGeneration;
}

bool VisibilityZoneGraph::BuildPvs(uint32_t zoneCount,
                                   const uint8_t *pPvsMatrix,
                                   uint32_t pvsRowStrideBytes)
{
    if (pPvsMatrix == nullptr)
    {
        return true;
    }
    const uint32_t minStride = (zoneCount + 7u) >> 3u;
    const uint32_t stride = (pvsRowStrideBytes == 0u) ? minStride : pvsRowStrideBytes;
    if (stride < minStride)
    {
        return false;
    }

    pvsRows.resize(zoneCount);
    for (uint32_t r = 0u; r < zoneCount; ++r)
    {
        pvsRows[r].Resize(zoneCount);
        pvsRows[r].Set(r);
    }

    for (uint32_t a = 0u; a < zoneCount; ++a)
    {
        const uint8_t *row = pPvsMatrix + static_cast<size_t>(a) * stride;
        for (uint32_t b = 0u; b < zoneCount; ++b)
        {
            if ((row[b >> 3u] & (1u << (b & 7u))) != 0u)
            {
                pvsRows[a].Set(b);
                pvsRows[b].Set(a);
            }
        }
    }
    hasPvs = true;
    return true;
}

bool VisibilityZoneGraph::BuildPortals(uint32_t zoneCount,
                                       const std::vector<VisibilityPortalMetric> &inPortals)
{
    adjacency.assign(zoneCount, {});
    portals.clear();
    portals.reserve(inPortals.size());
    hasAutoBlockerPortals = false;

    for (const VisibilityPortalMetric &src : inPortals)
    {
        if (src.zoneA >= zoneCount || src.zoneB >= zoneCount || src.zoneA == src.zoneB)
        {
            return false;
        }
        VisibilityPortalMetric p = src;
        if (p.hasBounds && IsFinite3(p.aabbMin) && IsFinite3(p.aabbMax))
        {
            SanitizeAabb(src.aabbMin, src.aabbMax, p.aabbMin, p.aabbMax);
        }
        else
        {
            p.hasBounds = false;
        }
        if ((p.flags & QR_VISIBILITY_PORTAL_AUTO_BLOCKER_BIT) != 0u && p.hasBounds)
        {
            hasAutoBlockerPortals = true;
        }

        const uint32_t portalIdx = static_cast<uint32_t>(portals.size());
        portals.push_back(p);
        adjacency[p.zoneA].push_back({ p.zoneB, portalIdx });
        adjacency[p.zoneB].push_back({ p.zoneA, portalIdx });
    }
    hasPortals = !portals.empty();
    return true;
}

bool VisibilityZoneGraph::UploadTopology(const std::vector<VisibilityZoneMetric> &inZones,
                                         const std::vector<VisibilityPortalMetric> &inPortals,
                                         const uint8_t *pPvsMatrix,
                                         uint32_t pvsRowStrideBytes,
                                         const std::vector<uint32_t> &inClusterToZone,
                                         QrVisibilityTopologyFlags inFlags)
{
    if (inZones.empty())
    {
        Clear();
        return true;
    }
    if (inZones.size() > QR_VISIBILITY_MAX_ZONES)
    {
        return false;
    }

    const uint32_t zoneCount = static_cast<uint32_t>(inZones.size());
    std::vector<VisibilityZoneMetric> sanitizedZones(zoneCount);
    for (uint32_t i = 0u; i < zoneCount; ++i)
    {
        if (!IsFinite3(inZones[i].aabbMin) || !IsFinite3(inZones[i].aabbMax))
        {
            return false;
        }
        SanitizeAabb(inZones[i].aabbMin, inZones[i].aabbMax,
                     sanitizedZones[i].aabbMin, sanitizedZones[i].aabbMax);
        sanitizedZones[i].flags = inZones[i].flags;
    }

    VisibilityZoneGraph next;
    next.topologyGeneration = topologyGeneration + 1u;
    next.zones = std::move(sanitizedZones);
    next.topologyFlags = (inFlags == 0u) ? QR_VISIBILITY_TOPOLOGY_CULL_ALL_BITS : inFlags;
    if (!next.BuildPortals(zoneCount, inPortals) ||
        !next.BuildPvs(zoneCount, pPvsMatrix, pvsRowStrideBytes))
    {
        return false;
    }

    next.clusterToZone.resize(inClusterToZone.size(), QR_VISIBILITY_ZONE_NONE);
    for (size_t i = 0u; i < inClusterToZone.size(); ++i)
    {
        if (inClusterToZone[i] < zoneCount)
        {
            next.clusterToZone[i] = inClusterToZone[i];
        }
    }

    *this = std::move(next);
    return true;
}

bool VisibilityZoneGraph::SetPortalStates(const uint32_t *pPortalIndices,
                                          const QrVisibilityPortalFlags *pFlags,
                                          uint32_t count)
{
    if (count == 0u)
    {
        return true;
    }
    if (pFlags == nullptr)
    {
        return false;
    }
    for (uint32_t i = 0u; i < count; ++i)
    {
        const uint32_t idx = (pPortalIndices != nullptr) ? pPortalIndices[i] : i;
        if (idx >= portals.size())
        {
            return false;
        }
        portals[idx].flags = pFlags[i];
    }

    hasAutoBlockerPortals = false;
    for (const VisibilityPortalMetric &p : portals)
    {
        if ((p.flags & QR_VISIBILITY_PORTAL_AUTO_BLOCKER_BIT) != 0u && p.hasBounds)
        {
            hasAutoBlockerPortals = true;
            break;
        }
    }
    return true;
}

bool VisibilityZoneGraph::SetCameraZone(uint32_t zoneIndex)
{
    if (zoneIndex != QR_VISIBILITY_ZONE_NONE && zoneIndex >= zones.size())
    {
        return false;
    }
    cameraZoneOverride = zoneIndex;
    return true;
}

void VisibilityZoneGraph::ResolveCameraZones(const float cameraPos[3],
                                             std::vector<uint32_t> &outCamZones) const
{
    outCamZones.clear();
    if (cameraZoneOverride != QR_VISIBILITY_ZONE_NONE && cameraZoneOverride < zones.size())
    {
        outCamZones.push_back(cameraZoneOverride);
        return;
    }
    if (cameraPos == nullptr || !IsFinite3(cameraPos))
    {
        return;
    }

    const uint32_t count = static_cast<uint32_t>(zones.size());
    for (uint32_t z = 0u; z < count; ++z)
    {
        if (!TestZoneFlagsSolid(zones[z].flags) &&
            PointInsideAabb(cameraPos, zones[z].aabbMin, zones[z].aabbMax, 0.0f))
        {
            outCamZones.push_back(z);
        }
    }
    if (!outCamZones.empty())
    {
        return;
    }
    for (uint32_t z = 0u; z < count; ++z)
    {
        if (!TestZoneFlagsSolid(zones[z].flags) &&
            PointInsideAabb(cameraPos, zones[z].aabbMin, zones[z].aabbMax, kCameraZonePadMeters))
        {
            outCamZones.push_back(z);
        }
    }
}

void VisibilityZoneGraph::ComputePortalClosure(
    const std::vector<std::array<float, 6>> &opaqueBlockerAabbs,
    std::vector<uint8_t> &outClosed,
    uint32_t &outClosedCount) const
{
    outClosed.assign(portals.size(), 0u);
    outClosedCount = 0u;
    for (size_t i = 0u; i < portals.size(); ++i)
    {
        const VisibilityPortalMetric &p = portals[i];
        bool closed = (p.flags & QR_VISIBILITY_PORTAL_CLOSED_BIT) != 0u;
        if (!closed && (p.flags & QR_VISIBILITY_PORTAL_AUTO_BLOCKER_BIT) != 0u)
        {
            closed = IsPortalSealedByOpaqueBlockers(p, opaqueBlockerAabbs);
        }
        if (closed)
        {
            outClosed[i] = 1u;
            ++outClosedCount;
        }
    }
}

void VisibilityZoneGraph::FloodOpenPortals(const std::vector<uint32_t> &seedZones,
                                           const std::vector<uint8_t> &portalClosed,
                                           ZoneBitset &outReachable) const
{
    const uint32_t count = static_cast<uint32_t>(zones.size());
    outReachable.Resize(count);
    std::queue<uint32_t> q;
    for (uint32_t z : seedZones)
    {
        if (z < count && !outReachable.Test(z))
        {
            outReachable.Set(z);
            q.push(z);
        }
    }
    while (!q.empty())
    {
        const uint32_t cur = q.front();
        q.pop();
        for (const PortalEdge &edge : adjacency[cur])
        {
            if (portalClosed[edge.portalIndex] != 0u)
            {
                continue;
            }
            if (!outReachable.Test(edge.neighborZone))
            {
                outReachable.Set(edge.neighborZone);
                q.push(edge.neighborZone);
            }
        }
    }
}

void VisibilityZoneGraph::ComputePvsUnion(const std::vector<uint32_t> &seedZones,
                                          ZoneBitset &outUnion) const
{
    const uint32_t count = static_cast<uint32_t>(zones.size());
    outUnion.Resize(count);
    for (uint32_t z : seedZones)
    {
        if (z < pvsRows.size())
        {
            outUnion.OrWith(pvsRows[z]);
        }
    }
}

void VisibilityZoneGraph::RebuildClosedBoundaryAabbs(VisibilityZoneFrameState &state,
                                                     const ZoneBitset &activeZones) const
{
    state.closedBoundaryPortalAabbs.clear();
    for (size_t i = 0u; i < portals.size(); ++i)
    {
        const VisibilityPortalMetric &p = portals[i];
        const bool isClosed = (i < state.portalClosed.size()) && (state.portalClosed[i] != 0u);
        if (!isClosed || !p.hasBounds)
        {
            continue;
        }
        if (activeZones.Test(p.zoneA) || activeZones.Test(p.zoneB))
        {
            state.closedBoundaryPortalAabbs.push_back({
                p.aabbMin[0], p.aabbMin[1], p.aabbMin[2],
                p.aabbMax[0], p.aabbMax[1], p.aabbMax[2],
            });
        }
    }
}

void VisibilityZoneGraph::EvaluateFrame(
    const float cameraPos[3],
    const std::vector<std::array<float, 6>> &opaqueBlockerAabbs,
    VisibilityZoneFrameState &outState) const
{
    outState = {};
    outState.topologyGeneration = topologyGeneration;
    outState.zoneCount = static_cast<uint32_t>(zones.size());
    outState.totalPortals = static_cast<uint32_t>(portals.size());
    outState.hasPortals = hasPortals;
    outState.hasPvs = hasPvs;

    if (!HasTopology())
    {
        return;
    }

    outState.active = true;
    outState.cullStaticActive = (topologyFlags & QR_VISIBILITY_TOPOLOGY_CULL_STATIC_BIT) != 0u;
    outState.cullLightsActive = (topologyFlags & QR_VISIBILITY_TOPOLOGY_CULL_LIGHTS_BIT) != 0u;
    outState.cullDynamicActive = (topologyFlags & QR_VISIBILITY_TOPOLOGY_CULL_DYNAMIC_BIT) != 0u;
    outState.cullEffectsActive = (topologyFlags & QR_VISIBILITY_TOPOLOGY_CULL_EFFECTS_BIT) != 0u;

    ComputePortalClosure(opaqueBlockerAabbs, outState.portalClosed, outState.closedPortals);

    std::vector<uint32_t> camZones;
    ResolveCameraZones(cameraPos, camZones);

    outState.openReachableZones.Resize(outState.zoneCount);
    outState.visibleZones.Resize(outState.zoneCount);
    if (camZones.empty())
    {
        outState.failSafeAllActive = true;
        outState.openReachableZones.SetAll();
        outState.visibleZones.SetAll();
        outState.activeGeomZones = outState.visibleZones;
        return;
    }

    if (hasPortals)
    {
        FloodOpenPortals(camZones, outState.portalClosed, outState.openReachableZones);
    }
    else
    {
        outState.openReachableZones.SetAll();
    }

    if (hasPvs)
    {
        ComputePvsUnion(camZones, outState.visibleZones);
        if (hasPortals)
        {
            outState.visibleZones.AndWith(outState.openReachableZones);
        }
    }
    else
    {
        outState.visibleZones = outState.openReachableZones;
    }

    for (uint32_t z = 0u; z < outState.zoneCount; ++z)
    {
        if (TestZoneFlagsAlwaysActive(zones[z].flags))
        {
            outState.openReachableZones.Set(z);
            outState.visibleZones.Set(z);
        }
    }

    outState.activeGeomZones = outState.visibleZones;
    RebuildClosedBoundaryAabbs(outState, outState.activeGeomZones);
}

bool VisibilityZoneGraph::PvsTest(uint32_t zoneA, uint32_t zoneB) const noexcept
{
    if (!hasPvs)
    {
        return true;
    }
    if (zoneA >= pvsRows.size() || zoneB >= pvsRows.size())
    {
        return false;
    }
    return pvsRows[zoneA].Test(zoneB);
}

void VisibilityZoneGraph::ResolveLightZones(const VisibilityZoneLightQuery &query,
                                            std::vector<uint32_t> &outLightZones) const
{
    outLightZones.clear();
    const uint32_t count = static_cast<uint32_t>(zones.size());
    if (query.explicitZoneId < count)
    {
        outLightZones.push_back(query.explicitZoneId);
        return;
    }

    float probePos[3] = {};
    TryComputeLightProbePos(query, probePos);
    for (uint32_t z = 0u; z < count; ++z)
    {
        if (!TestZoneFlagsSolid(zones[z].flags) &&
            PointInsideAabb(probePos, zones[z].aabbMin, zones[z].aabbMax, 0.0f))
        {
            outLightZones.push_back(z);
        }
    }
    if (!outLightZones.empty())
    {
        return;
    }

    float eMin[3] = {};
    float eMax[3] = {};
    ComputeEmitterAabb(query, eMin, eMax);
    for (uint32_t z = 0u; z < count; ++z)
    {
        if (!TestZoneFlagsSolid(zones[z].flags) &&
            AabbsOverlap(eMin, eMax, zones[z].aabbMin, zones[z].aabbMax, 0.0f))
        {
            outLightZones.push_back(z);
        }
    }
}

void VisibilityZoneGraph::ExpandLightBridgeZones(const VisibilityZoneFrameState &state,
                                                 uint32_t lightZone,
                                                 uint32_t visibleZone,
                                                 ZoneBitset &ioBridgeZones) const
{
    if (lightZone == visibleZone || lightZone >= zones.size() || visibleZone >= zones.size())
    {
        return;
    }
    const VisibilityZoneMetric &zl = zones[lightZone];
    const VisibilityZoneMetric &zv = zones[visibleZone];
    float spanMin[3] = {};
    float spanMax[3] = {};
    for (int k = 0; k < 3; ++k)
    {
        spanMin[k] = std::min(zl.aabbMin[k], zv.aabbMin[k]);
        spanMax[k] = std::max(zl.aabbMax[k], zv.aabbMax[k]);
    }
    for (uint32_t m = 0u; m < state.zoneCount; ++m)
    {
        if (TestZoneFlagsSolid(zones[m].flags))
        {
            continue;
        }
        if (state.hasPortals && !state.openReachableZones.Test(m))
        {
            continue;
        }
        if (PvsTest(m, lightZone) && PvsTest(m, visibleZone) &&
            AabbsOverlap(zones[m].aabbMin, zones[m].aabbMax, spanMin, spanMax, 0.0f))
        {
            ioBridgeZones.Set(m);
        }
    }
}

bool VisibilityZoneGraph::IsLightVisible(const VisibilityZoneFrameState &state,
                                         const VisibilityZoneLightQuery &query,
                                         ZoneBitset &ioSurvivingLightZones,
                                         ZoneBitset &ioBridgeZones) const
{
    if (!state.cullLightsActive || state.failSafeAllActive ||
        query.explicitZoneId == QR_VISIBILITY_ZONE_GLOBAL ||
        !IsFinite3(query.origin) ||
        !std::isfinite(query.reach) ||
        query.reach >= kVisibilityZoneUnboundedReachMeters)
    {
        return true;
    }

    std::vector<uint32_t> lightZones;
    ResolveLightZones(query, lightZones);
    if (lightZones.empty())
    {
        return true;
    }

    if (!state.hasPvs)
    {
        bool anyOpen = false;
        for (uint32_t zL : lightZones)
        {
            if (state.openReachableZones.Test(zL))
            {
                ioSurvivingLightZones.Set(zL);
                anyOpen = true;
            }
        }
        return anyOpen;
    }

    const float maxDist = std::max(0.0f, query.reach) +
                          std::max(0.0f, std::isfinite(query.radius) ? query.radius : 0.0f);
    const float maxDistSq = maxDist * maxDist;
    bool survived = false;
    for (uint32_t zL : lightZones)
    {
        if (state.hasPortals && !state.openReachableZones.Test(zL))
        {
            continue;
        }
        const ZoneBitset &vis = state.visibleZones;
        for (uint32_t zV = 0u; zV < state.zoneCount; ++zV)
        {
            if (!vis.Test(zV) || !PvsTest(zL, zV))
            {
                continue;
            }
            if (PointToAabbDistSq(query.origin, zones[zV].aabbMin, zones[zV].aabbMax) <= maxDistSq)
            {
                survived = true;
                ioSurvivingLightZones.Set(zL);
                if (!vis.Test(zL))
                {
                    ExpandLightBridgeZones(state, zL, zV, ioBridgeZones);
                }
            }
        }
    }
    return survived;
}

void VisibilityZoneGraph::FinalizeGeomZones(VisibilityZoneFrameState &state,
                                            const ZoneBitset &survivingLightZones,
                                            const ZoneBitset &lightBridgeZones) const
{
    if (!state.active || state.failSafeAllActive)
    {
        return;
    }

    if (!state.hasPvs)
    {
        state.activeGeomZones = state.openReachableZones;
        return;
    }

    state.activeGeomZones = state.visibleZones;
    state.activeGeomZones.OrWith(survivingLightZones);
    state.activeGeomZones.OrWith(lightBridgeZones);
    if (state.hasPortals)
    {
        state.activeGeomZones.AndWith(state.openReachableZones);
    }

    RebuildClosedBoundaryAabbs(state, state.activeGeomZones);
}

bool VisibilityZoneGraph::IsWorldAabbVisible(const VisibilityZoneFrameState &state,
                                             const float aabbMin[3],
                                             const float aabbMax[3],
                                             const ZoneBitset &zoneMask,
                                             bool protectClosedBoundaryPortals) const noexcept
{
    if (!state.active || state.failSafeAllActive || !IsValidAabb(aabbMin, aabbMax))
    {
        return true;
    }

    if (protectClosedBoundaryPortals)
    {
        for (const auto &pBox : state.closedBoundaryPortalAabbs)
        {
            const float pMin[3] = { pBox[0], pBox[1], pBox[2] };
            const float pMax[3] = { pBox[3], pBox[4], pBox[5] };
            if (AabbsOverlap(aabbMin, aabbMax, pMin, pMax, kPortalProtectPadMeters))
            {
                return true;
            }
        }
    }

    bool overlapsAnyZone = false;
    const uint32_t count = static_cast<uint32_t>(zones.size());
    for (uint32_t z = 0u; z < count; ++z)
    {
        if (TestZoneFlagsSolid(zones[z].flags))
        {
            continue;
        }
        if (AabbsOverlap(aabbMin, aabbMax, zones[z].aabbMin, zones[z].aabbMax, 0.0f))
        {
            overlapsAnyZone = true;
            if (zoneMask.Test(z))
            {
                return true;
            }
        }
    }
    return !overlapsAnyZone;
}

uint32_t VisibilityZoneGraph::MapClusterToZone(uint32_t cluster) const noexcept
{
    if (cluster >= clusterToZone.size())
    {
        return QR_VISIBILITY_ZONE_NONE;
    }
    return clusterToZone[cluster];
}

void VisibilityZoneGraph::CollectOverlappingZones(const float aabbMin[3],
                                                  const float aabbMax[3],
                                                  std::vector<uint32_t> &outZones) const
{
    outZones.clear();
    if (!IsValidAabb(aabbMin, aabbMax))
    {
        return;
    }
    const uint32_t count = static_cast<uint32_t>(zones.size());
    for (uint32_t z = 0u; z < count; ++z)
    {
        if (!TestZoneFlagsSolid(zones[z].flags) &&
            AabbsOverlap(aabbMin, aabbMax, zones[z].aabbMin, zones[z].aabbMax, 0.0f))
        {
            outZones.push_back(z);
        }
    }
}

} // namespace qray
