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

#include "VisibilityChunkGraph.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <unordered_map>

namespace qray
{
namespace
{

constexpr float kClusterSplitMaxMeters = 16.0f;
constexpr float kSpatialTargetMeters = 10.0f;
constexpr uint32_t kSpatialTargetGeomsPerChunk = 6u;
constexpr float kCameraJumpResetDistSq = 16.0f;
constexpr float kCameraKeepAliveDistSq = 2.25f;
constexpr float kDirtyMoverWakeRadius = 3.0f;
constexpr float kFrustumChunkPadMeters = 0.25f;
constexpr float kLightUnboundedReachMeters = 200.0f;
constexpr float kSameRoomMinOverlapMeters = 0.15f;
constexpr size_t kMaxBvhTriangles = 200000u;
constexpr uint32_t kBvhLeafMaxTris = 8u;
constexpr uint32_t kBvhStackDepth = 64u;

bool IsFinite3(const float v[3]) noexcept
{
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

bool IsValidAabb(const float minB[3], const float maxB[3]) noexcept
{
    return IsFinite3(minB) && IsFinite3(maxB) &&
           minB[0] <= maxB[0] && minB[1] <= maxB[1] && minB[2] <= maxB[2];
}

void ExpandAabb(float dstMin[3], float dstMax[3], const float pMin[3], const float pMax[3]) noexcept
{
    for (int k = 0; k < 3; ++k)
    {
        dstMin[k] = std::min(dstMin[k], pMin[k]);
        dstMax[k] = std::max(dstMax[k], pMax[k]);
    }
}

void InitEmptyAabb(float outMin[3], float outMax[3]) noexcept
{
    constexpr float kInf = std::numeric_limits<float>::infinity();
    outMin[0] = outMin[1] = outMin[2] = kInf;
    outMax[0] = outMax[1] = outMax[2] = -kInf;
}

float AabbMaxExtent(const float minB[3], const float maxB[3], int &outAxis) noexcept
{
    float best = -1.0f;
    outAxis = 0;
    for (int k = 0; k < 3; ++k)
    {
        const float ext = maxB[k] - minB[k];
        if (ext > best)
        {
            best = ext;
            outAxis = k;
        }
    }
    return best;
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

float AabbToAabbDistSq(const float aMin[3], const float aMax[3],
                       const float bMin[3], const float bMax[3]) noexcept
{
    float distSq = 0.0f;
    for (int k = 0; k < 3; ++k)
    {
        float gap = 0.0f;
        if (aMax[k] < bMin[k])
        {
            gap = bMin[k] - aMax[k];
        }
        else if (bMax[k] < aMin[k])
        {
            gap = aMin[k] - bMax[k];
        }
        distSq += gap * gap;
    }
    return distSq;
}

bool AabbsDeeplyOverlap(const VisibilityChunkDesc &a, const VisibilityChunkDesc &b) noexcept
{
    for (int k = 0; k < 3; ++k)
    {
        const float overlap = std::min(a.aabbMax[k], b.aabbMax[k]) - std::max(a.aabbMin[k], b.aabbMin[k]);
        if (overlap <= kSameRoomMinOverlapMeters)
        {
            return false;
        }
    }
    return true;
}

bool PointInsideAabb(const float p[3], const float minB[3], const float maxB[3]) noexcept
{
    return p[0] >= minB[0] && p[0] <= maxB[0] &&
           p[1] >= minB[1] && p[1] <= maxB[1] &&
           p[2] >= minB[2] && p[2] <= maxB[2];
}

float AabbVolume(const float minB[3], const float maxB[3]) noexcept
{
    return std::max(0.0f, maxB[0] - minB[0]) *
           std::max(0.0f, maxB[1] - minB[1]) *
           std::max(0.0f, maxB[2] - minB[2]);
}

bool NormalizePlane(float plane[4]) noexcept
{
    const float lenSq = plane[0] * plane[0] + plane[1] * plane[1] + plane[2] * plane[2];
    if (!std::isfinite(lenSq) || lenSq <= 1.0e-12f || !std::isfinite(plane[3]))
    {
        return false;
    }
    const float invLen = 1.0f / std::sqrt(lenSq);
    for (int k = 0; k < 4; ++k)
    {
        plane[k] *= invLen;
    }
    return true;
}

struct GeomGroup
{
    std::vector<uint32_t> geomIndices;
    float aabbMin[3] = {};
    float aabbMax[3] = {};
    float centroid[3] = {};
    float maxExtent = 0.0f;
    int splitAxis = 0;
};

void ComputeGroupBounds(GeomGroup &group, const std::vector<VisibilityChunkInputGeom> &geoms) noexcept
{
    InitEmptyAabb(group.aabbMin, group.aabbMax);
    double sum[3] = { 0.0, 0.0, 0.0 };
    for (uint32_t idx : group.geomIndices)
    {
        const VisibilityChunkInputGeom &g = geoms[idx];
        ExpandAabb(group.aabbMin, group.aabbMax, g.aabbMin, g.aabbMax);
        for (int k = 0; k < 3; ++k)
        {
            sum[k] += 0.5 * (double(g.aabbMin[k]) + double(g.aabbMax[k]));
        }
    }
    const double inv = group.geomIndices.empty() ? 0.0 : (1.0 / double(group.geomIndices.size()));
    for (int k = 0; k < 3; ++k)
    {
        group.centroid[k] = static_cast<float>(sum[k] * inv);
    }
    group.maxExtent = AabbMaxExtent(group.aabbMin, group.aabbMax, group.splitAxis);
}

std::pair<GeomGroup, GeomGroup> SplitGroupByMedian(
    GeomGroup &src, const std::vector<VisibilityChunkInputGeom> &geoms)
{
    const int axis = src.splitAxis;
    const size_t mid = src.geomIndices.size() / 2u;
    std::nth_element(
        src.geomIndices.begin(),
        src.geomIndices.begin() + static_cast<ptrdiff_t>(mid),
        src.geomIndices.end(),
        [&](uint32_t a, uint32_t b) {
            const float ca = geoms[a].aabbMin[axis] + geoms[a].aabbMax[axis];
            const float cb = geoms[b].aabbMin[axis] + geoms[b].aabbMax[axis];
            return ca < cb;
        });

    GeomGroup left;
    GeomGroup right;
    left.geomIndices.assign(src.geomIndices.begin(), src.geomIndices.begin() + static_cast<ptrdiff_t>(mid));
    right.geomIndices.assign(src.geomIndices.begin() + static_cast<ptrdiff_t>(mid), src.geomIndices.end());
    ComputeGroupBounds(left, geoms);
    ComputeGroupBounds(right, geoms);
    return { std::move(left), std::move(right) };
}

void MergeGroupsDownToCap(std::vector<GeomGroup> &groups,
                          const std::vector<VisibilityChunkInputGeom> &geoms)
{
    if (groups.size() <= kMaxVisibilityChunks)
    {
        return;
    }

    std::vector<std::vector<uint32_t>> bins(1u);
    bins[0].reserve(groups.size());
    for (uint32_t i = 0u; i < static_cast<uint32_t>(groups.size()); ++i)
    {
        bins[0].push_back(i);
    }

    while (bins.size() < kMaxVisibilityChunks)
    {
        int bestBin = -1;
        float bestExtent = -1.0f;
        int bestAxis = 0;
        for (size_t b = 0u; b < bins.size(); ++b)
        {
            if (bins[b].size() < 2u)
            {
                continue;
            }
            float bMin[3];
            float bMax[3];
            InitEmptyAabb(bMin, bMax);
            for (uint32_t gi : bins[b])
            {
                ExpandAabb(bMin, bMax, groups[gi].centroid, groups[gi].centroid);
            }
            int axis = 0;
            const float ext = AabbMaxExtent(bMin, bMax, axis);
            if (ext > bestExtent)
            {
                bestExtent = ext;
                bestBin = static_cast<int>(b);
                bestAxis = axis;
            }
        }
        if (bestBin < 0)
        {
            break;
        }
        std::vector<uint32_t> &src = bins[static_cast<size_t>(bestBin)];
        const size_t mid = src.size() / 2u;
        std::nth_element(
            src.begin(),
            src.begin() + static_cast<ptrdiff_t>(mid),
            src.end(),
            [&](uint32_t a, uint32_t b) {
                return groups[a].centroid[bestAxis] < groups[b].centroid[bestAxis];
            });
        std::vector<uint32_t> right(src.begin() + static_cast<ptrdiff_t>(mid), src.end());
        src.resize(mid);
        bins.push_back(std::move(right));
    }

    std::vector<GeomGroup> merged;
    merged.reserve(bins.size());
    for (const auto &bin : bins)
    {
        if (bin.empty())
        {
            continue;
        }
        GeomGroup g;
        for (uint32_t gi : bin)
        {
            g.geomIndices.insert(g.geomIndices.end(),
                                 groups[gi].geomIndices.begin(),
                                 groups[gi].geomIndices.end());
        }
        ComputeGroupBounds(g, geoms);
        merged.push_back(std::move(g));
    }
    groups = std::move(merged);
}

int SelectNextSplitGroup(const std::vector<GeomGroup> &groups, bool clusterMode) noexcept
{
    int bestExtentIdx = -1;
    float bestExtent = clusterMode ? kClusterSplitMaxMeters : kSpatialTargetMeters;
    int bestCountIdx = -1;
    size_t bestCount = kSpatialTargetGeomsPerChunk;

    for (size_t i = 0u; i < groups.size(); ++i)
    {
        if (groups[i].geomIndices.size() < 2u)
        {
            continue;
        }
        if (groups[i].maxExtent > bestExtent)
        {
            bestExtent = groups[i].maxExtent;
            bestExtentIdx = static_cast<int>(i);
        }
        if (!clusterMode && groups[i].geomIndices.size() > bestCount)
        {
            bestCount = groups[i].geomIndices.size();
            bestCountIdx = static_cast<int>(i);
        }
    }
    return bestExtentIdx >= 0 ? bestExtentIdx : bestCountIdx;
}

std::vector<GeomGroup> PartitionClusteredGeoms(
    const std::vector<uint32_t> &validIndices,
    const std::vector<VisibilityChunkInputGeom> &geoms)
{
    std::unordered_map<uint32_t, std::vector<uint32_t>> byCluster;
    for (uint32_t idx : validIndices)
    {
        byCluster[geoms[idx].primaryCluster].push_back(idx);
    }

    std::vector<GeomGroup> groups;
    groups.reserve(byCluster.size());
    for (auto &[cluster, indices] : byCluster)
    {
        GeomGroup g;
        g.geomIndices = std::move(indices);
        ComputeGroupBounds(g, geoms);
        groups.push_back(std::move(g));
    }

    while (groups.size() < kMaxVisibilityChunks)
    {
        const int idx = SelectNextSplitGroup(groups, true);
        if (idx < 0)
        {
            break;
        }
        auto [left, right] = SplitGroupByMedian(groups[static_cast<size_t>(idx)], geoms);
        groups[static_cast<size_t>(idx)] = std::move(left);
        groups.push_back(std::move(right));
    }

    MergeGroupsDownToCap(groups, geoms);
    return groups;
}

std::vector<GeomGroup> PartitionSpatialGeoms(
    const std::vector<uint32_t> &validIndices,
    const std::vector<VisibilityChunkInputGeom> &geoms)
{
    GeomGroup root;
    root.geomIndices = validIndices;
    ComputeGroupBounds(root, geoms);

    std::vector<GeomGroup> groups;
    groups.push_back(std::move(root));
    while (groups.size() < kMaxVisibilityChunks)
    {
        const int idx = SelectNextSplitGroup(groups, false);
        if (idx < 0)
        {
            break;
        }
        auto [left, right] = SplitGroupByMedian(groups[static_cast<size_t>(idx)], geoms);
        groups[static_cast<size_t>(idx)] = std::move(left);
        groups.push_back(std::move(right));
    }
    return groups;
}

struct BvhTri
{
    float v0[3];
    float e1[3];
    float e2[3];
    float minB[3];
    float maxB[3];
    float centroid[3];
};

struct BvhNode
{
    float minB[3] = {};
    float maxB[3] = {};
    uint32_t leftOrFirst = 0u;
    uint32_t right = 0u;
    uint32_t triCount = 0u;
};

struct BvhRay
{
    float origin[3];
    float dir[3];
    float invDir[3];
    float tMin;
    float tMax;
};

BvhRay MakeBvhRay(const float a[3], const float b[3], float dist) noexcept
{
    BvhRay r = {};
    const float invDist = 1.0f / dist;
    const float pad = std::min(0.05f, dist * 0.05f);
    r.tMin = pad;
    r.tMax = dist - pad;
    for (int k = 0; k < 3; ++k)
    {
        r.origin[k] = a[k];
        r.dir[k] = (b[k] - a[k]) * invDist;
        r.invDir[k] = (std::fabs(r.dir[k]) > 1.0e-8f) ? (1.0f / r.dir[k]) : 1.0e30f;
    }
    return r;
}

bool IntersectRayAabb(const BvhRay &r, const float minB[3], const float maxB[3]) noexcept
{
    float t0 = r.tMin;
    float t1 = r.tMax;
    for (int k = 0; k < 3; ++k)
    {
        if (std::fabs(r.dir[k]) <= 1.0e-8f)
        {
            if (r.origin[k] < minB[k] || r.origin[k] > maxB[k])
            {
                return false;
            }
            continue;
        }
        float nearT = (minB[k] - r.origin[k]) * r.invDir[k];
        float farT = (maxB[k] - r.origin[k]) * r.invDir[k];
        if (nearT > farT)
        {
            std::swap(nearT, farT);
        }
        t0 = std::max(t0, nearT);
        t1 = std::min(t1, farT);
        if (t0 > t1)
        {
            return false;
        }
    }
    return true;
}

bool IntersectRayTriangle(const BvhRay &r, const BvhTri &tri) noexcept
{
    const float px = r.dir[1] * tri.e2[2] - r.dir[2] * tri.e2[1];
    const float py = r.dir[2] * tri.e2[0] - r.dir[0] * tri.e2[2];
    const float pz = r.dir[0] * tri.e2[1] - r.dir[1] * tri.e2[0];
    const float det = tri.e1[0] * px + tri.e1[1] * py + tri.e1[2] * pz;
    if (std::fabs(det) <= 1.0e-8f)
    {
        return false;
    }
    const float invDet = 1.0f / det;
    const float tx = r.origin[0] - tri.v0[0];
    const float ty = r.origin[1] - tri.v0[1];
    const float tz = r.origin[2] - tri.v0[2];
    const float u = (tx * px + ty * py + tz * pz) * invDet;
    if (u < 0.0f || u > 1.0f)
    {
        return false;
    }
    const float qx = ty * tri.e1[2] - tz * tri.e1[1];
    const float qy = tz * tri.e1[0] - tx * tri.e1[2];
    const float qz = tx * tri.e1[1] - ty * tri.e1[0];
    const float v = (r.dir[0] * qx + r.dir[1] * qy + r.dir[2] * qz) * invDet;
    if (v < 0.0f || (u + v) > 1.0f)
    {
        return false;
    }
    const float t = (tri.e2[0] * qx + tri.e2[1] * qy + tri.e2[2] * qz) * invDet;
    return t > r.tMin && t < r.tMax;
}

class OccluderBvh
{
public:
    explicit OccluderBvh(const std::vector<std::array<float, 9>> &rawTris)
    {
        if (rawTris.empty())
        {
            return;
        }
        const size_t stride = (rawTris.size() + kMaxBvhTriangles - 1u) / kMaxBvhTriangles;
        tris.reserve(std::min(rawTris.size(), kMaxBvhTriangles));
        for (size_t i = 0u; i < rawTris.size(); i += stride)
        {
            const auto &rt = rawTris[i];
            BvhTri tri = {};
            InitEmptyAabb(tri.minB, tri.maxB);
            bool ok = true;
            for (size_t v = 0u; v < 3u; ++v)
            {
                const float p[3] = { rt[v * 3u], rt[v * 3u + 1u], rt[v * 3u + 2u] };
                ok = ok && IsFinite3(p);
                ExpandAabb(tri.minB, tri.maxB, p, p);
            }
            if (!ok)
            {
                continue;
            }
            for (size_t k = 0u; k < 3u; ++k)
            {
                tri.v0[k] = rt[k];
                tri.e1[k] = rt[3u + k] - rt[k];
                tri.e2[k] = rt[6u + k] - rt[k];
                tri.centroid[k] = (rt[k] + rt[3u + k] + rt[6u + k]) * (1.0f / 3.0f);
            }
            tris.push_back(tri);
        }
        if (tris.empty())
        {
            return;
        }
        triOrder.resize(tris.size());
        for (uint32_t i = 0u; i < static_cast<uint32_t>(tris.size()); ++i)
        {
            triOrder[i] = i;
        }
        nodes.reserve(tris.size() * 2u);
        BuildNode(0u, static_cast<uint32_t>(tris.size()));
    }

    bool Empty() const noexcept { return nodes.empty(); }

    bool AnyHit(const float a[3], const float b[3]) const noexcept
    {
        if (nodes.empty())
        {
            return false;
        }
        const float dx = b[0] - a[0];
        const float dy = b[1] - a[1];
        const float dz = b[2] - a[2];
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (!(dist > 1.0e-4f))
        {
            return false;
        }
        const BvhRay ray = MakeBvhRay(a, b, dist);
        uint32_t stack[kBvhStackDepth];
        uint32_t top = 0u;
        stack[top++] = 0u;
        while (top > 0u)
        {
            const BvhNode &node = nodes[stack[--top]];
            if (!IntersectRayAabb(ray, node.minB, node.maxB))
            {
                continue;
            }
            if (node.triCount > 0u)
            {
                for (uint32_t i = 0u; i < node.triCount; ++i)
                {
                    if (IntersectRayTriangle(ray, tris[triOrder[node.leftOrFirst + i]]))
                    {
                        return true;
                    }
                }
                continue;
            }
            if (top + 2u <= kBvhStackDepth)
            {
                stack[top++] = node.leftOrFirst;
                stack[top++] = node.right;
            }
        }
        return false;
    }

private:
    uint32_t BuildNode(uint32_t start, uint32_t count)
    {
        const uint32_t nodeIdx = static_cast<uint32_t>(nodes.size());
        nodes.emplace_back();
        float minB[3];
        float maxB[3];
        float cMin[3];
        float cMax[3];
        InitEmptyAabb(minB, maxB);
        InitEmptyAabb(cMin, cMax);
        for (uint32_t i = start; i < start + count; ++i)
        {
            const BvhTri &tri = tris[triOrder[i]];
            ExpandAabb(minB, maxB, tri.minB, tri.maxB);
            ExpandAabb(cMin, cMax, tri.centroid, tri.centroid);
        }
        for (int k = 0; k < 3; ++k)
        {
            nodes[nodeIdx].minB[k] = minB[k];
            nodes[nodeIdx].maxB[k] = maxB[k];
        }
        int axis = 0;
        const float centExtent = AabbMaxExtent(cMin, cMax, axis);
        if (count <= kBvhLeafMaxTris || centExtent <= 1.0e-5f)
        {
            nodes[nodeIdx].leftOrFirst = start;
            nodes[nodeIdx].triCount = count;
            return nodeIdx;
        }
        const uint32_t midOffset = count / 2u;
        const ptrdiff_t startOff = static_cast<ptrdiff_t>(start);
        std::nth_element(
            triOrder.begin() + startOff,
            triOrder.begin() + startOff + static_cast<ptrdiff_t>(midOffset),
            triOrder.begin() + startOff + static_cast<ptrdiff_t>(count),
            [&](uint32_t a, uint32_t b) {
                return tris[a].centroid[axis] < tris[b].centroid[axis];
            });
        const uint32_t leftIdx = BuildNode(start, midOffset);
        const uint32_t rightIdx = BuildNode(start + midOffset, count - midOffset);
        nodes[nodeIdx].leftOrFirst = leftIdx;
        nodes[nodeIdx].right = rightIdx;
        nodes[nodeIdx].triCount = 0u;
        return nodeIdx;
    }

    std::vector<BvhTri> tris;
    std::vector<uint32_t> triOrder;
    std::vector<BvhNode> nodes;
};

int DominantSeparationAxis(const VisibilityChunkDesc &a, const VisibilityChunkDesc &b) noexcept
{
    int axis = 0;
    float best = -1.0f;
    for (int k = 0; k < 3; ++k)
    {
        const float d = std::fabs(b.centroid[k] - a.centroid[k]);
        if (d > best)
        {
            best = d;
            axis = k;
        }
    }
    return axis;
}

bool AreChunksStaticallyConnected(const VisibilityChunkDesc &a,
                                  const VisibilityChunkDesc &b,
                                  const OccluderBvh &bvh) noexcept
{
    if (bvh.Empty() || AabbsDeeplyOverlap(a, b))
    {
        return true;
    }

    const int axis0 = DominantSeparationAxis(a, b);
    const int axis1 = (axis0 + 1) % 3;
    const int axis2 = (axis0 + 2) % 3;

    static constexpr float kFracs[9][2] = {
        { 0.50f, 0.50f },
        { 0.15f, 0.50f },
        { 0.85f, 0.50f },
        { 0.50f, 0.15f },
        { 0.50f, 0.85f },
        { 0.15f, 0.15f },
        { 0.85f, 0.15f },
        { 0.15f, 0.85f },
        { 0.85f, 0.85f },
    };

    for (const auto &f : kFracs)
    {
        float pA[3] = {};
        float pB[3] = {};
        pA[axis0] = a.centroid[axis0];
        pB[axis0] = b.centroid[axis0];
        pA[axis1] = a.aabbMin[axis1] + (a.aabbMax[axis1] - a.aabbMin[axis1]) * f[0];
        pA[axis2] = a.aabbMin[axis2] + (a.aabbMax[axis2] - a.aabbMin[axis2]) * f[1];
        pB[axis1] = b.aabbMin[axis1] + (b.aabbMax[axis1] - b.aabbMin[axis1]) * f[0];
        pB[axis2] = b.aabbMin[axis2] + (b.aabbMax[axis2] - b.aabbMin[axis2]) * f[1];
        if (!bvh.AnyHit(pA, pB))
        {
            return true;
        }
    }
    return false;
}

} // namespace

FrustumPlanes FrustumPlanes::ExtractFrustumPlanes(const float m[16]) noexcept
{
    FrustumPlanes out = {};
    if (m == nullptr)
    {
        return out;
    }

    // Column-major matrix M (clip = M * world) for Vulkan NDC x,y in [-w, w], z in [0, w].
    // Row r is (m[r], m[4 + r], m[8 + r], m[12 + r]).
    const float rows[4][4] = {
        { m[0], m[4], m[8], m[12] },
        { m[1], m[5], m[9], m[13] },
        { m[2], m[6], m[10], m[14] },
        { m[3], m[7], m[11], m[15] },
    };

    for (int k = 0; k < 4; ++k)
    {
        out.planes[0][k] = rows[3][k] + rows[0][k]; // Left
        out.planes[1][k] = rows[3][k] - rows[0][k]; // Right
        out.planes[2][k] = rows[3][k] + rows[1][k]; // Bottom (or top if Y-flipped)
        out.planes[3][k] = rows[3][k] - rows[1][k]; // Top (or bottom if Y-flipped)
        out.planes[4][k] = rows[2][k];              // Near (z >= 0)
        out.planes[5][k] = rows[3][k] - rows[2][k]; // Far (z <= w)
    }

    for (int p = 0; p < 6; ++p)
    {
        if (!NormalizePlane(out.planes[p]))
        {
            return FrustumPlanes{};
        }
    }
    out.valid = true;
    return out;
}

bool FrustumPlanes::IntersectsAabb(const float minB[3], const float maxB[3], float pad) const noexcept
{
    if (!valid || minB == nullptr || maxB == nullptr)
    {
        return true;
    }
    for (int p = 0; p < 6; ++p)
    {
        const float *pl = planes[p];
        const float px = (pl[0] >= 0.0f) ? (maxB[0] + pad) : (minB[0] - pad);
        const float py = (pl[1] >= 0.0f) ? (maxB[1] + pad) : (minB[1] - pad);
        const float pz = (pl[2] >= 0.0f) ? (maxB[2] + pad) : (minB[2] - pad);
        if (pl[0] * px + pl[1] * py + pl[2] * pz + pl[3] < 0.0f)
        {
            return false;
        }
    }
    return true;
}

bool FrustumPlanes::IntersectsSphere(const float center[3], float radius) const noexcept
{
    if (!valid || center == nullptr)
    {
        return true;
    }
    for (int p = 0; p < 6; ++p)
    {
        const float *pl = planes[p];
        if (pl[0] * center[0] + pl[1] * center[1] + pl[2] * center[2] + pl[3] < -radius)
        {
            return false;
        }
    }
    return true;
}

void VisibilityChunkGraph::Reset()
{
    staticGeneration = 0u;
    cullingActive = false;
    initialized = false;
    prevCamChunk = 0u;
    prevCameraPos[0] = prevCameraPos[1] = prevCameraPos[2] = 0.0f;
    lastFrameId = 0u;
    chunks.clear();
    connectivity.clear();
    holdFrames.clear();
    activeMask = {};
}

namespace
{

bool HasExcessiveMapWideGeoms(const std::vector<uint32_t> &validIndices,
                              const std::vector<VisibilityChunkInputGeom> &geoms,
                              const float worldMin[3],
                              const float worldMax[3]) noexcept
{
    int axis = 0;
    const float worldExtent = AabbMaxExtent(worldMin, worldMax, axis);
    if (!(worldExtent > 1.0e-3f) || validIndices.empty())
    {
        return false;
    }
    const float spanThreshold = 0.60f * worldExtent;
    size_t mapWideCount = 0u;
    for (uint32_t idx : validIndices)
    {
        int gAxis = 0;
        if (AabbMaxExtent(geoms[idx].aabbMin, geoms[idx].aabbMax, gAxis) > spanThreshold)
        {
            ++mapWideCount;
        }
    }
    return mapWideCount * 5u >= validIndices.size() * 2u;
}

bool HasExcessiveChunkOverlap(const std::vector<VisibilityChunkDesc> &chunkList,
                              const float worldMin[3],
                              const float worldMax[3]) noexcept
{
    const size_t count = chunkList.size();
    if (count < 2u)
    {
        return true;
    }
    const float worldVol = AabbVolume(worldMin, worldMax);
    float sumChunkVol = 0.0f;
    for (size_t i = 0u; i < count; ++i)
    {
        sumChunkVol += AabbVolume(chunkList[i].aabbMin, chunkList[i].aabbMax);
    }
    if (worldVol > 1.0e-3f && sumChunkVol > 1.35f * worldVol)
    {
        return true;
    }
    size_t deepOverlapPairs = 0u;
    for (size_t a = 0u; a < count; ++a)
    {
        for (size_t b = a + 1u; b < count; ++b)
        {
            if (AabbsDeeplyOverlap(chunkList[a], chunkList[b]))
            {
                ++deepOverlapPairs;
            }
        }
    }
    return deepOverlapPairs * 2u > count;
}

bool CollectValidChunkGeoms(const std::vector<VisibilityChunkInputGeom> &geoms,
                            std::vector<uint32_t> &validIndices,
                            float worldMin[3],
                            float worldMax[3])
{
    std::unordered_map<uint32_t, uint8_t> nonZeroClusters;
    for (uint32_t i = 0u; i < static_cast<uint32_t>(geoms.size()); ++i)
    {
        if (!IsValidAabb(geoms[i].aabbMin, geoms[i].aabbMax))
        {
            continue;
        }
        validIndices.push_back(i);
        ExpandAabb(worldMin, worldMax, geoms[i].aabbMin, geoms[i].aabbMax);
        if (geoms[i].primaryCluster != 0u && geoms[i].primaryCluster != UINT32_MAX)
        {
            nonZeroClusters.emplace(geoms[i].primaryCluster, 1u);
        }
    }
    return nonZeroClusters.size() > 1u;
}

uint32_t PopulateChunksFromGroups(const std::vector<GeomGroup> &groups,
                                  std::vector<VisibilityChunkDesc> &outChunks,
                                  std::vector<uint32_t> &outChunkIdPerGeom)
{
    const uint32_t count = static_cast<uint32_t>(std::min<size_t>(groups.size(), kMaxVisibilityChunks));
    outChunks.resize(count);
    for (uint32_t c = 0u; c < count; ++c)
    {
        const GeomGroup &g = groups[c];
        VisibilityChunkDesc &desc = outChunks[c];
        for (int k = 0; k < 3; ++k)
        {
            desc.aabbMin[k] = g.aabbMin[k];
            desc.aabbMax[k] = g.aabbMax[k];
            desc.centroid[k] = g.centroid[k];
        }
        desc.geomCount = static_cast<uint32_t>(g.geomIndices.size());
        for (uint32_t gi : g.geomIndices)
        {
            outChunkIdPerGeom[gi] = c;
        }
    }
    return count;
}

void BuildChunkConnectivity(const std::vector<VisibilityChunkDesc> &chunkList,
                            const std::vector<std::array<float, 9>> &opaqueOccluderTris,
                            std::vector<VisibilityMask512> &outConnectivity)
{
    const uint32_t count = static_cast<uint32_t>(chunkList.size());
    outConnectivity.assign(count, VisibilityMask512{});
    const OccluderBvh bvh(opaqueOccluderTris);
    for (uint32_t a = 0u; a < count; ++a)
    {
        outConnectivity[a].Set(a);
        for (uint32_t b = a + 1u; b < count; ++b)
        {
            if (AreChunksStaticallyConnected(chunkList[a], chunkList[b], bvh))
            {
                outConnectivity[a].Set(b);
                outConnectivity[b].Set(a);
            }
        }
    }
}

void ApplyGpuFeedbackMask(const uint32_t gpuVisWords[kVisibilityChunkMaskWords],
                          uint32_t count,
                          std::vector<uint32_t> &holdFrames,
                          std::vector<uint8_t> &refreshed) noexcept
{
    if (gpuVisWords == nullptr)
    {
        return;
    }
    VisibilityMask512 gpuMask;
    gpuMask.FromUint32Words(gpuVisWords);
    for (uint32_t c = 0u; c < count; ++c)
    {
        if (gpuMask.Test(c))
        {
            holdFrames[c] = kVisibilityHysteresisFrames;
            refreshed[c] = 1u;
        }
    }
}

void ApplyFrustumVisibilityMask(const VisibilityMask512 &camConn,
                                const std::vector<VisibilityChunkDesc> &chunkList,
                                const FrustumPlanes &frustum,
                                std::vector<uint32_t> &holdFrames,
                                std::vector<uint8_t> &refreshed) noexcept
{
    const uint32_t count = static_cast<uint32_t>(chunkList.size());
    for (uint32_t c = 0u; c < count; ++c)
    {
        if (camConn.Test(c) &&
            frustum.IntersectsAabb(chunkList[c].aabbMin, chunkList[c].aabbMax, kFrustumChunkPadMeters))
        {
            holdFrames[c] = kVisibilityHysteresisFrames;
            refreshed[c] = 1u;
        }
    }
}

} // namespace

void VisibilityChunkGraph::Build(uint32_t staticGen,
                                 const std::vector<VisibilityChunkInputGeom> &geoms,
                                 const std::vector<std::array<float, 9>> &opaqueOccluderTris,
                                 std::vector<uint32_t> &outChunkIdPerGeom)
{
    Reset();
    staticGeneration = staticGen;
    outChunkIdPerGeom.assign(geoms.size(), 0u);
    if (geoms.size() < kMinGeometriesForChunking)
    {
        return;
    }

    std::vector<uint32_t> validIndices;
    validIndices.reserve(geoms.size());
    float worldMin[3];
    float worldMax[3];
    InitEmptyAabb(worldMin, worldMax);
    const bool hasMultipleClusters = CollectValidChunkGeoms(geoms, validIndices, worldMin, worldMax);

    int worldAxis = 0;
    if (validIndices.size() < kMinGeometriesForChunking ||
        AabbMaxExtent(worldMin, worldMax, worldAxis) < kMinWorldExtentForChunking ||
        HasExcessiveMapWideGeoms(validIndices, geoms, worldMin, worldMax))
    {
        return;
    }

    const std::vector<GeomGroup> groups = hasMultipleClusters
                                              ? PartitionClusteredGeoms(validIndices, geoms)
                                              : PartitionSpatialGeoms(validIndices, geoms);
    if (groups.empty())
    {
        return;
    }

    const uint32_t count = PopulateChunksFromGroups(groups, chunks, outChunkIdPerGeom);
    if (HasExcessiveChunkOverlap(chunks, worldMin, worldMax))
    {
        outChunkIdPerGeom.assign(geoms.size(), 0u);
        Reset();
        return;
    }

    BuildChunkConnectivity(chunks, opaqueOccluderTris, connectivity);

    holdFrames.assign(count, 0u);
    activeMask = {};
    cullingActive = true;
}

uint32_t VisibilityChunkGraph::FindCameraChunk(const float cameraPos[3]) const noexcept
{
    uint32_t bestContain = UINT32_MAX;
    float bestVolume = std::numeric_limits<float>::infinity();
    uint32_t bestNearest = 0u;
    float bestDistSq = std::numeric_limits<float>::infinity();

    for (uint32_t c = 0u; c < static_cast<uint32_t>(chunks.size()); ++c)
    {
        const VisibilityChunkDesc &ch = chunks[c];
        if (PointInsideAabb(cameraPos, ch.aabbMin, ch.aabbMax))
        {
            const float vol = AabbVolume(ch.aabbMin, ch.aabbMax);
            if (vol < bestVolume)
            {
                bestVolume = vol;
                bestContain = c;
            }
            continue;
        }
        const float d2 = PointToAabbDistSq(cameraPos, ch.aabbMin, ch.aabbMax);
        if (d2 < bestDistSq)
        {
            bestDistSq = d2;
            bestNearest = c;
        }
    }
    return bestContain != UINT32_MAX ? bestContain : bestNearest;
}

void VisibilityChunkGraph::WakeChunkAndNeighbors(uint32_t chunkId,
                                                   std::vector<uint8_t> &refreshed) noexcept
{
    if (chunkId >= chunks.size())
    {
        return;
    }
    const VisibilityMask512 &conn = connectivity[chunkId];
    for (uint32_t c = 0u; c < static_cast<uint32_t>(chunks.size()); ++c)
    {
        if (conn.Test(c))
        {
            holdFrames[c] = kVisibilityHysteresisFrames;
            refreshed[c] = 1u;
        }
    }
}

void VisibilityChunkGraph::RefreshNearbyChunks(uint32_t camChunk,
                                                 const float cameraPos[3],
                                                 std::vector<uint8_t> &refreshed) noexcept
{
    const VisibilityMask512 &camConn = connectivity[camChunk];
    for (uint32_t c = 0u; c < static_cast<uint32_t>(chunks.size()); ++c)
    {
        if (camConn.Test(c) &&
            PointToAabbDistSq(cameraPos, chunks[c].aabbMin, chunks[c].aabbMax) <= kCameraKeepAliveDistSq)
        {
            holdFrames[c] = kVisibilityHysteresisFrames;
            refreshed[c] = 1u;
        }
    }
}

void VisibilityChunkGraph::RefreshDirtyMoverChunks(
    const std::vector<std::array<float, 6>> &dirtyMoverAabbs,
    std::vector<uint8_t> &refreshed) noexcept
{
    const uint32_t count = static_cast<uint32_t>(chunks.size());
    VisibilityMask512 liveMask = activeMask;
    for (uint32_t i = 0u; i < count; ++i)
    {
        if (refreshed[i] != 0u || holdFrames[i] > 0u)
        {
            liveMask.Set(i);
        }
    }

    const float wakeDistSq = kDirtyMoverWakeRadius * kDirtyMoverWakeRadius;
    VisibilityMask512 wakeMask;
    for (const auto &box : dirtyMoverAabbs)
    {
        const float bMin[3] = { box[0], box[1], box[2] };
        const float bMax[3] = { box[3], box[4], box[5] };
        if (!IsValidAabb(bMin, bMax))
        {
            continue;
        }
        for (uint32_t c = 0u; c < count; ++c)
        {
            if (!connectivity[c].Intersects(liveMask))
            {
                continue;
            }
            if (AabbToAabbDistSq(chunks[c].aabbMin, chunks[c].aabbMax, bMin, bMax) <= wakeDistSq)
            {
                wakeMask.OrWith(connectivity[c]);
            }
        }
    }
    for (uint32_t c = 0u; c < count; ++c)
    {
        if (wakeMask.Test(c))
        {
            holdFrames[c] = kVisibilityHysteresisFrames;
            refreshed[c] = 1u;
        }
    }
}

void VisibilityChunkGraph::FinalizeActiveMask(const std::vector<uint8_t> &refreshed) noexcept
{
    activeMask = {};
    for (uint32_t c = 0u; c < static_cast<uint32_t>(chunks.size()); ++c)
    {
        if (refreshed[c] == 0u && holdFrames[c] > 0u)
        {
            --holdFrames[c];
        }
        if (holdFrames[c] > 0u)
        {
            activeMask.Set(c);
        }
    }
}

void VisibilityChunkGraph::UpdateFrameVisibility(
    const float cameraPos[3],
    const FrustumPlanes &frustum,
    const uint32_t gpuVisWords[kVisibilityChunkMaskWords],
    bool hasValidGpuFeedback,
    const std::vector<std::array<float, 6>> &dirtyMoverAabbs,
    uint32_t frameId)
{
    if (!cullingActive || chunks.empty() || cameraPos == nullptr || !IsFinite3(cameraPos))
    {
        return;
    }

    const uint32_t count = static_cast<uint32_t>(chunks.size());
    std::vector<uint8_t> refreshed(count, 0u);
    const uint32_t camChunk = FindCameraChunk(cameraPos);

    const float dx = cameraPos[0] - prevCameraPos[0];
    const float dy = cameraPos[1] - prevCameraPos[1];
    const float dz = cameraPos[2] - prevCameraPos[2];
    const float camMoveDistSq = dx * dx + dy * dy + dz * dz;
    if (!initialized || camChunk != prevCamChunk || camMoveDistSq > kCameraJumpResetDistSq)
    {
        WakeChunkAndNeighbors(camChunk, refreshed);
    }

    holdFrames[camChunk] = kVisibilityHysteresisFrames;
    refreshed[camChunk] = 1u;
    RefreshNearbyChunks(camChunk, cameraPos, refreshed);

    if (hasValidGpuFeedback)
    {
        ApplyGpuFeedbackMask(gpuVisWords, count, holdFrames, refreshed);
    }
    else
    {
        ApplyFrustumVisibilityMask(connectivity[camChunk], chunks, frustum, holdFrames, refreshed);
    }

    if (!dirtyMoverAabbs.empty())
    {
        RefreshDirtyMoverChunks(dirtyMoverAabbs, refreshed);
    }

    FinalizeActiveMask(refreshed);
    initialized = true;
    prevCamChunk = camChunk;
    prevCameraPos[0] = cameraPos[0];
    prevCameraPos[1] = cameraPos[1];
    prevCameraPos[2] = cameraPos[2];
    lastFrameId = frameId;
}

VisibilityChunkSnapshot VisibilityChunkGraph::GetSnapshot() const noexcept
{
    VisibilityChunkSnapshot snap = {};
    snap.staticGeneration = staticGeneration;
    snap.chunkCount = static_cast<uint32_t>(chunks.size());
    snap.cullingActive = cullingActive;
    snap.chunks = chunks.empty() ? nullptr : chunks.data();
    snap.activeMask = activeMask;
    snap.connectivity = connectivity.empty() ? nullptr : connectivity.data();
    return snap;
}

VisibilityMask512 VisibilityChunkGraph::ComputeLightChunkMask(const float origin[3],
                                                              float reach) const noexcept
{
    VisibilityMask512 sphereMask;
    if (!cullingActive || chunks.empty() || origin == nullptr || !IsFinite3(origin))
    {
        return sphereMask;
    }
    const bool finiteReach = std::isfinite(reach);
    const bool bypassWallMask = !finiteReach || reach >= kLightUnboundedReachMeters;
    if (finiteReach && reach <= 0.0f)
    {
        return sphereMask;
    }

    const float reachSq = finiteReach ? (reach * reach) : 0.0f;
    bool insideAny = false;
    VisibilityMask512 homeConn;
    const uint32_t count = static_cast<uint32_t>(chunks.size());
    for (uint32_t c = 0u; c < count; ++c)
    {
        const VisibilityChunkDesc &ch = chunks[c];
        if (!finiteReach || PointToAabbDistSq(origin, ch.aabbMin, ch.aabbMax) <= reachSq)
        {
            sphereMask.Set(c);
        }
        if (PointInsideAabb(origin, ch.aabbMin, ch.aabbMax))
        {
            insideAny = true;
            homeConn.OrWith(connectivity[c]);
        }
    }

    if (insideAny && !bypassWallMask)
    {
        sphereMask.AndWith(homeConn);
    }
    return sphereMask;
}

} // namespace qray
