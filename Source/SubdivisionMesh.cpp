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

#include "SubdivisionMesh.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <numeric>
#include <unordered_map>
#include <vector>

#include "Generated/ShaderCommonC.h"

namespace qray
{

namespace
{

constexpr float kPi                = 3.14159265358979323846f;
constexpr float kSmoothNormalCos25 = 0.906307787f; // cos(25 deg)
constexpr float kCreaseTurnCos60   = 0.5f;         // cos(60 deg)
constexpr float kFlatFaceCos       = 0.9999f;
constexpr float kFlatNormalCos     = 0.9999f;
constexpr float kFlatBoundaryCos   = 0.9999619f;   // cos(0.5 deg)
constexpr float kMaxPhongClamp     = 0.35f;

struct Vec3
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

inline Vec3 LoadPos(const QrVertex &v) { return { v.position[0], v.position[1], v.position[2] }; }
inline Vec3 LoadNrm(const QrVertex &v) { return { v.normal[0], v.normal[1], v.normal[2] }; }
inline Vec3 Sub(const Vec3 &a, const Vec3 &b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
inline Vec3 Add(const Vec3 &a, const Vec3 &b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
inline Vec3 Scale(const Vec3 &a, float s) { return { a.x * s, a.y * s, a.z * s }; }
inline float Dot(const Vec3 &a, const Vec3 &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 Cross(const Vec3 &a, const Vec3 &b)
{
    return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}
inline float LenSq(const Vec3 &a) { return Dot(a, a); }
inline float Len(const Vec3 &a) { return std::sqrt(LenSq(a)); }

inline Vec3 SafeNormalize(const Vec3 &a)
{
    const float l2 = LenSq(a);
    if (!(l2 > 1e-20f) || !std::isfinite(l2))
    {
        return { 0.0f, 0.0f, 1.0f };
    }
    const float inv = 1.0f / std::sqrt(l2);
    return { a.x * inv, a.y * inv, a.z * inv };
}

struct UnionFind
{
    std::vector<uint32_t> parent;

    explicit UnionFind(uint32_t n) : parent(n)
    {
        std::iota(parent.begin(), parent.end(), 0u);
    }

    uint32_t Find(uint32_t x)
    {
        uint32_t root = x;
        while (parent[root] != root)
        {
            root = parent[root];
        }
        while (parent[x] != root)
        {
            const uint32_t next = parent[x];
            parent[x] = root;
            x = next;
        }
        return root;
    }

    void Unite(uint32_t a, uint32_t b)
    {
        const uint32_t ra = Find(a);
        const uint32_t rb = Find(b);
        if (ra != rb)
        {
            parent[std::max(ra, rb)] = std::min(ra, rb);
        }
    }
};

struct QuantPosKey
{
    int64_t x = 0;
    int64_t y = 0;
    int64_t z = 0;
    bool operator==(const QuantPosKey &o) const noexcept = default;
};

struct QuantPosKeyHash
{
    size_t operator()(const QuantPosKey &k) const noexcept
    {
        uint64_t h = static_cast<uint64_t>(k.x) * 0x9e3779b97f4a7c15ull;
        h ^= static_cast<uint64_t>(k.y) * 0xbf58476d1ce4e5b9ull;
        h ^= static_cast<uint64_t>(k.z) * 0x94d049bb133111ebull;
        return static_cast<size_t>(h ^ (h >> 30u));
    }
};

struct EdgeKeyU32
{
    uint32_t a = 0u;
    uint32_t b = 0u;
    uint32_t shell = 0u;
    bool operator==(const EdgeKeyU32 &o) const noexcept = default;
};

struct EdgeKeyU32Hash
{
    size_t operator()(const EdgeKeyU32 &k) const noexcept
    {
        uint64_t h = (uint64_t(k.a) << 32u) | uint64_t(k.b);
        h ^= uint64_t(k.shell) * 0x9e3779b97f4a7c15ull;
        return static_cast<size_t>(h ^ (h >> 33u));
    }
};

struct UndirEdgeKey
{
    uint32_t a = 0u;
    uint32_t b = 0u;
    UndirEdgeKey() = default;
    UndirEdgeKey(uint32_t u, uint32_t v) : a(std::min(u, v)), b(std::max(u, v)) {}
    bool operator==(const UndirEdgeKey &o) const noexcept = default;
};

struct UndirEdgeKeyHash
{
    size_t operator()(const UndirEdgeKey &k) const noexcept
    {
        const uint64_t h = (uint64_t(k.a) << 32u) | uint64_t(k.b);
        return static_cast<size_t>(h ^ (h >> 31u));
    }
};

struct TriKey
{
    uint32_t p0 = 0u;
    uint32_t p1 = 0u;
    uint32_t p2 = 0u;
    bool operator==(const TriKey &o) const noexcept = default;
};

struct TriKeyHash
{
    size_t operator()(const TriKey &k) const noexcept
    {
        uint64_t h = uint64_t(k.p0) * 0x9e3779b97f4a7c15ull;
        h ^= uint64_t(k.p1) * 0xbf58476d1ce4e5b9ull;
        h ^= uint64_t(k.p2) * 0x94d049bb133111ebull;
        return static_cast<size_t>(h ^ (h >> 29u));
    }
};

using Stencil = std::vector<ShSubdWeightEntry>;

void NormalizeStencil(Stencil &terms)
{
    if (terms.empty())
    {
        return;
    }
    std::sort(terms.begin(), terms.end(), [](const ShSubdWeightEntry &a, const ShSubdWeightEntry &b) {
        return a.baseVertex < b.baseVertex;
    });
    size_t write = 0u;
    float sum = 0.0f;
    for (size_t i = 0u; i < terms.size(); ++i)
    {
        if (write > 0u && terms[write - 1u].baseVertex == terms[i].baseVertex)
        {
            terms[write - 1u].weight += terms[i].weight;
        }
        else
        {
            terms[write++] = terms[i];
        }
    }
    terms.resize(write);
    write = 0u;
    for (size_t i = 0u; i < terms.size(); ++i)
    {
        if (std::fabs(terms[i].weight) > 1e-7f)
        {
            sum += terms[i].weight;
            terms[write++] = terms[i];
        }
    }
    terms.resize(write);
    if (std::fabs(sum) > 1e-7f)
    {
        const float inv = 1.0f / sum;
        for (ShSubdWeightEntry &e : terms)
        {
            e.weight *= inv;
        }
    }
}

void AppendScaledStencil(Stencil &dst, const Stencil &src, float scale)
{
    if (std::fabs(scale) <= 1e-7f)
    {
        return;
    }
    for (const ShSubdWeightEntry &e : src)
    {
        dst.push_back({ e.baseVertex, e.weight * scale });
    }
}

bool StencilsEqual(const Stencil &a, const Stencil &b)
{
    if (a.size() != b.size())
    {
        return false;
    }
    for (size_t i = 0u; i < a.size(); ++i)
    {
        if (a[i].baseVertex != b[i].baseVertex || std::fabs(a[i].weight - b[i].weight) > 1e-6f)
        {
            return false;
        }
    }
    return true;
}

Vec3 EvalStencilPos(const Stencil &st, const QrVertex *pVerts)
{
    Vec3 p;
    for (const ShSubdWeightEntry &e : st)
    {
        p = Add(p, Scale(LoadPos(pVerts[e.baseVertex]), e.weight));
    }
    return p;
}

struct CornerProv
{
    uint32_t triIndex = 0u;
    float    u        = 0.0f;
    float    v        = 0.0f;
};

struct FaceCorner
{
    uint32_t   posNode  = 0u;
    uint32_t   normNode = 0u;
    uint32_t   origVert = 0u;
    CornerProv prov     = {};
};

struct PolyFace
{
    std::array<FaceCorner, 4> corners = {};
    uint32_t                  count   = 3u;
    uint32_t                  shell   = 0u;
};

struct HalfEdgeRec
{
    uint32_t face     = 0u;
    uint32_t local    = 0u;
    uint32_t v0       = 0u;
    uint32_t v1       = 0u;
    uint32_t shell    = 0u;
    int32_t  opposite = -1;
};

struct CoarseBuildData
{
    const QrVertex           *verts    = nullptr;
    uint32_t                  vertCount = 0u;
    std::vector<uint32_t>     indices;
    std::vector<uint32_t>     posGroups;
    std::vector<uint32_t>     triShells;
    std::vector<Vec3>         triNormals;
    std::vector<HalfEdgeRec>  halfEdges;
    std::vector<uint8_t>      heIsCrease;
    std::vector<uint8_t>      heIsBoundary;
    float                     maxEdgeLen = 0.0f;
    uint32_t                  posNodeCount = 0u;
    uint32_t                  normNodeCount = 0u;
    std::vector<uint32_t>     vertToPosNode;
    std::vector<uint32_t>     cornerToNormNode;
    std::vector<uint32_t>     posNodeRepVert;
    std::vector<uint32_t>     normNodeRepVert;
    std::vector<uint32_t>     coarseSectorRep;
};

Vec3 SanitizePos(const QrVertex &v) noexcept
{
    return {
        std::isfinite(v.position[0]) ? v.position[0] : 0.0f,
        std::isfinite(v.position[1]) ? v.position[1] : 0.0f,
        std::isfinite(v.position[2]) ? v.position[2] : 0.0f,
    };
}

float ComputeWeldEpsilon(const QrVertex *pVerts, uint32_t vertCount) noexcept
{
    if (vertCount == 0u)
    {
        return 1e-5f;
    }
    Vec3 lo = SanitizePos(pVerts[0]);
    Vec3 hi = lo;
    for (uint32_t i = 1u; i < vertCount; ++i)
    {
        const Vec3 p = SanitizePos(pVerts[i]);
        lo.x = std::min(lo.x, p.x);
        lo.y = std::min(lo.y, p.y);
        lo.z = std::min(lo.z, p.z);
        hi.x = std::max(hi.x, p.x);
        hi.y = std::max(hi.y, p.y);
        hi.z = std::max(hi.z, p.z);
    }
    const float diag = Len(Sub(hi, lo));
    return std::max(1e-5f, diag * 1e-5f);
}

uint32_t FindNearbyPosGroup(const QuantPosKey &cell,
                            const Vec3 &p,
                            float epsSq,
                            const std::unordered_map<QuantPosKey, std::vector<uint32_t>, QuantPosKeyHash> &grid,
                            const std::vector<Vec3> &groupPos)
{
    for (int64_t dz = -1; dz <= 1; ++dz)
    {
        for (int64_t dy = -1; dy <= 1; ++dy)
        {
            for (int64_t dx = -1; dx <= 1; ++dx)
            {
                const auto it = grid.find({ cell.x + dx, cell.y + dy, cell.z + dz });
                if (it == grid.end())
                {
                    continue;
                }
                for (uint32_t g : it->second)
                {
                    if (LenSq(Sub(p, groupPos[g])) <= epsSq)
                    {
                        return g;
                    }
                }
            }
        }
    }
    return UINT32_MAX;
}

std::vector<uint32_t> BuildPositionGroups(const QrVertex *pVerts, uint32_t vertCount)
{
    const float eps = ComputeWeldEpsilon(pVerts, vertCount);
    const float epsSq = eps * eps;
    const double invCell = 1.0 / double(eps);

    std::unordered_map<QuantPosKey, std::vector<uint32_t>, QuantPosKeyHash> grid;
    grid.reserve(vertCount);
    std::vector<Vec3> groupPos;
    groupPos.reserve(vertCount);
    std::vector<uint32_t> groups(vertCount, 0u);

    for (uint32_t i = 0u; i < vertCount; ++i)
    {
        const Vec3 p = SanitizePos(pVerts[i]);
        const QuantPosKey cell{
            static_cast<int64_t>(std::floor(double(p.x) * invCell)),
            static_cast<int64_t>(std::floor(double(p.y) * invCell)),
            static_cast<int64_t>(std::floor(double(p.z) * invCell)),
        };
        uint32_t g = FindNearbyPosGroup(cell, p, epsSq, grid, groupPos);
        if (g == UINT32_MAX)
        {
            g = static_cast<uint32_t>(groupPos.size());
            groupPos.push_back(p);
            grid[cell].push_back(g);
        }
        groups[i] = g;
    }
    return groups;
}

void ClassifyTriangleShells(const CoarseBuildData &data, std::vector<uint32_t> &outShells)
{
    const uint32_t triCount = static_cast<uint32_t>(data.indices.size() / 3u);
    outShells.assign(triCount, 0u);
    std::unordered_map<TriKey, std::array<uint32_t, 2>, TriKeyHash> seen;
    seen.reserve(triCount);

    for (uint32_t t = 0u; t < triCount; ++t)
    {
        std::array<uint32_t, 3> p = {
            data.posGroups[data.indices[t * 3u + 0u]],
            data.posGroups[data.indices[t * 3u + 1u]],
            data.posGroups[data.indices[t * 3u + 2u]],
        };
        uint32_t minSlot = 0u;
        if (p[1] < p[minSlot])
        {
            minSlot = 1u;
        }
        if (p[2] < p[minSlot])
        {
            minSlot = 2u;
        }
        const uint32_t a = p[minSlot];
        const uint32_t b = p[(minSlot + 1u) % 3u];
        const uint32_t c = p[(minSlot + 2u) % 3u];
        const bool flipped = (b > c);
        const TriKey key = flipped ? TriKey{ a, c, b } : TriKey{ a, b, c };
        auto &counts = seen[key];
        const uint32_t side = flipped ? 1u : 0u;
        outShells[t] = counts[side]++;
    }
}

void PairUniqueEdges(const std::vector<uint32_t> &indices,
                     std::unordered_map<EdgeKeyU32, std::vector<uint32_t>, EdgeKeyU32Hash> &buckets,
                     std::vector<HalfEdgeRec> &halfEdges)
{
    (void)indices;
    for (const auto &[key, list] : buckets)
    {
        if (list.size() != 1u)
        {
            continue;
        }
        const EdgeKeyU32 rev{ key.b, key.a, key.shell };
        const auto revIt = buckets.find(rev);
        if (revIt == buckets.end() || revIt->second.size() != 1u)
        {
            continue;
        }
        const uint32_t heA = list[0];
        const uint32_t heB = revIt->second[0];
        if (halfEdges[heA].opposite < 0 && halfEdges[heB].opposite < 0)
        {
            halfEdges[heA].opposite = static_cast<int32_t>(heB);
            halfEdges[heB].opposite = static_cast<int32_t>(heA);
        }
    }
}

void BuildCoarseHalfEdgesAndWeld(CoarseBuildData &data, UnionFind &posUf)
{
    const uint32_t triCount = static_cast<uint32_t>(data.indices.size() / 3u);
    data.halfEdges.resize(size_t(triCount) * 3u);
    data.triNormals.resize(triCount);
    float maxEdgeSq = 0.0f;

    std::unordered_map<EdgeKeyU32, std::vector<uint32_t>, EdgeKeyU32Hash> idxBuckets;
    idxBuckets.reserve(data.halfEdges.size());

    for (uint32_t t = 0u; t < triCount; ++t)
    {
        const uint32_t i0 = data.indices[t * 3u + 0u];
        const uint32_t i1 = data.indices[t * 3u + 1u];
        const uint32_t i2 = data.indices[t * 3u + 2u];
        const Vec3 p0 = LoadPos(data.verts[i0]);
        const Vec3 p1 = LoadPos(data.verts[i1]);
        const Vec3 p2 = LoadPos(data.verts[i2]);
        data.triNormals[t] = SafeNormalize(Cross(Sub(p1, p0), Sub(p2, p0)));
        maxEdgeSq = std::max(maxEdgeSq, LenSq(Sub(p1, p0)));
        maxEdgeSq = std::max(maxEdgeSq, LenSq(Sub(p2, p1)));
        maxEdgeSq = std::max(maxEdgeSq, LenSq(Sub(p0, p2)));

        const uint32_t vArr[3] = { i0, i1, i2 };
        for (uint32_t c = 0u; c < 3u; ++c)
        {
            const uint32_t heIdx = t * 3u + c;
            const uint32_t va = vArr[c];
            const uint32_t vb = vArr[(c + 1u) % 3u];
            data.halfEdges[heIdx] = { t, c, va, vb, data.triShells[t], -1 };
            const EdgeKeyU32 idxKey{ va, vb, data.triShells[t] };
            idxBuckets[idxKey].push_back(heIdx);
        }
    }
    data.maxEdgeLen = std::sqrt(maxEdgeSq);

    PairUniqueEdges(data.indices, idxBuckets, data.halfEdges);

    std::unordered_map<EdgeKeyU32, std::vector<uint32_t>, EdgeKeyU32Hash> posBuckets;
    for (uint32_t i = 0u; i < data.halfEdges.size(); ++i)
    {
        if (data.halfEdges[i].opposite >= 0)
        {
            continue;
        }
        const HalfEdgeRec &he = data.halfEdges[i];
        const EdgeKeyU32 posKey{ data.posGroups[he.v0], data.posGroups[he.v1], he.shell };
        posBuckets[posKey].push_back(i);
    }
    PairUniqueEdges(data.indices, posBuckets, data.halfEdges);

    for (const HalfEdgeRec &he : data.halfEdges)
    {
        if (he.opposite >= 0)
        {
            const HalfEdgeRec &opp = data.halfEdges[he.opposite];
            posUf.Unite(he.v0, opp.v1);
            posUf.Unite(he.v1, opp.v0);
        }
    }
}

void ClassifyCoarseEdges(CoarseBuildData &data, const SubdBuildConfig &config)
{
    const size_t heCount = data.halfEdges.size();
    data.heIsCrease.assign(heCount, 0u);
    data.heIsBoundary.assign(heCount, 0u);
    const bool hasAngle = config.creaseAngleDeg > 0.0f && config.creaseAngleDeg < 179.9f;
    const float cosCrease = hasAngle ? std::cos(config.creaseAngleDeg * kPi / 180.0f) : -2.0f;

    for (size_t i = 0u; i < heCount; ++i)
    {
        const HalfEdgeRec &he = data.halfEdges[i];
        if (he.opposite < 0)
        {
            data.heIsBoundary[i] = 1u;
            data.heIsCrease[i] = 1u;
            continue;
        }
        const HalfEdgeRec &opp = data.halfEdges[he.opposite];
        bool isCrease = false;
        if (config.hasAuthoredNormals)
        {
            if (hasAngle && he.v0 != opp.v1)
            {
                const float d0 = Dot(SafeNormalize(LoadNrm(data.verts[he.v0])),
                                     SafeNormalize(LoadNrm(data.verts[opp.v1])));
                isCrease = isCrease || (d0 < cosCrease);
            }
            if (hasAngle && he.v1 != opp.v0)
            {
                const float d1 = Dot(SafeNormalize(LoadNrm(data.verts[he.v1])),
                                     SafeNormalize(LoadNrm(data.verts[opp.v0])));
                isCrease = isCrease || (d1 < cosCrease);
            }
        }
        else if (hasAngle)
        {
            const float faceDot = Dot(data.triNormals[he.face], data.triNormals[opp.face]);
            isCrease = faceDot < cosCrease;
        }
        data.heIsCrease[i] = isCrease ? 1u : 0u;
    }
}

void AssignCoarseTopologyAndNormalNodes(CoarseBuildData &data, UnionFind &posUf)
{
    data.vertToPosNode.assign(data.vertCount, 0u);
    std::unordered_map<uint32_t, uint32_t> posRootToNode;
    for (uint32_t v = 0u; v < data.vertCount; ++v)
    {
        const uint32_t root = posUf.Find(v);
        const auto [it, inserted] = posRootToNode.emplace(root, static_cast<uint32_t>(posRootToNode.size()));
        data.vertToPosNode[v] = it->second;
        if (inserted)
        {
            data.posNodeRepVert.push_back(v);
        }
    }
    data.posNodeCount = static_cast<uint32_t>(posRootToNode.size());

    const uint32_t cornerCount = static_cast<uint32_t>(data.halfEdges.size());
    UnionFind normUf(cornerCount);
    for (uint32_t i = 0u; i < cornerCount; ++i)
    {
        const HalfEdgeRec &he = data.halfEdges[i];
        if (he.opposite < 0 || data.heIsCrease[i] != 0u)
        {
            continue;
        }
        const HalfEdgeRec &opp = data.halfEdges[he.opposite];
        const uint32_t c0A = he.face * 3u + he.local;
        const uint32_t c1A = he.face * 3u + (he.local + 1u) % 3u;
        const uint32_t c0B = opp.face * 3u + (opp.local + 1u) % 3u;
        const uint32_t c1B = opp.face * 3u + opp.local;
        normUf.Unite(c0A, c0B);
        normUf.Unite(c1A, c1B);
    }

    data.cornerToNormNode.assign(cornerCount, 0u);
    data.coarseSectorRep.assign(data.vertCount, 0u);
    std::unordered_map<uint32_t, uint32_t> normRootToNode;
    for (uint32_t c = 0u; c < cornerCount; ++c)
    {
        const uint32_t root = normUf.Find(c);
        const uint32_t origV = data.indices[c];
        const auto [it, inserted] = normRootToNode.emplace(root, static_cast<uint32_t>(normRootToNode.size()));
        data.cornerToNormNode[c] = it->second;
        if (inserted)
        {
            data.normNodeRepVert.push_back(origV);
        }
        data.coarseSectorRep[origV] = data.normNodeRepVert[it->second];
    }
    data.normNodeCount = static_cast<uint32_t>(normRootToNode.size());
}

bool HasCurvedBoundary(const CoarseBuildData &data)
{
    std::unordered_map<uint32_t, std::vector<uint32_t>> bndAdj;
    for (size_t i = 0u; i < data.halfEdges.size(); ++i)
    {
        if (data.heIsBoundary[i] == 0u)
        {
            continue;
        }
        const uint32_t a = data.vertToPosNode[data.halfEdges[i].v0];
        const uint32_t b = data.vertToPosNode[data.halfEdges[i].v1];
        if (a != b)
        {
            bndAdj[a].push_back(b);
            bndAdj[b].push_back(a);
        }
    }
    for (const auto &[node, nbrs] : bndAdj)
    {
        if (nbrs.size() != 2u)
        {
            continue;
        }
        const Vec3 p = LoadPos(data.verts[data.posNodeRepVert[node]]);
        const Vec3 d0 = SafeNormalize(Sub(p, LoadPos(data.verts[data.posNodeRepVert[nbrs[0]]])));
        const Vec3 d1 = SafeNormalize(Sub(LoadPos(data.verts[data.posNodeRepVert[nbrs[1]]]), p));
        const float turnDot = Dot(d0, d1);
        if (turnDot >= kCreaseTurnCos60 && turnDot < kFlatBoundaryCos)
        {
            return true;
        }
    }
    return false;
}

bool IsFlatPassThroughMesh(const CoarseBuildData &data, const SubdBuildConfig &config)
{
    for (size_t i = 0u; i < data.halfEdges.size(); ++i)
    {
        const HalfEdgeRec &he = data.halfEdges[i];
        if (he.opposite < 0 || data.heIsCrease[i] != 0u)
        {
            continue;
        }
        const HalfEdgeRec &opp = data.halfEdges[he.opposite];
        if (Dot(data.triNormals[he.face], data.triNormals[opp.face]) < kFlatFaceCos)
        {
            return false;
        }
        if (config.hasAuthoredNormals)
        {
            const uint32_t vOpp = data.indices[he.face * 3u + (he.local + 2u) % 3u];
            if (Dot(SafeNormalize(LoadNrm(data.verts[he.v0])),
                    SafeNormalize(LoadNrm(data.verts[he.v1]))) < kFlatNormalCos ||
                Dot(SafeNormalize(LoadNrm(data.verts[he.v0])),
                    SafeNormalize(LoadNrm(data.verts[vOpp]))) < kFlatNormalCos)
            {
                return false;
            }
        }
    }
    return !HasCurvedBoundary(data);
}

struct TopoEdgeInfo
{
    uint32_t nodeA       = 0u;
    uint32_t nodeB       = 0u;
    bool     isBoundary  = false;
    bool     isCrease    = false;
    uint32_t faceCount   = 0u;
    std::array<uint32_t, 2> faces = {};
    std::array<uint32_t, 2> oppPosNode = {};
    std::array<uint32_t, 2> oppNormNode = {};
};

struct MeshLevelState
{
    std::vector<PolyFace> faces;
    std::vector<Stencil>  posStencils;
    std::vector<Stencil>  normStencils;
    std::vector<uint8_t>  posPhongMask;
    std::vector<uint32_t> posNodeRepVert;
};

struct EdgeTopologyMap
{
    std::vector<TopoEdgeInfo>                           edges;
    std::unordered_map<UndirEdgeKey, uint32_t, UndirEdgeKeyHash> lookup;
    std::vector<std::vector<uint32_t>>                  vertexEdges;
    std::vector<std::vector<uint32_t>>                  vertexFaces;
};

EdgeTopologyMap BuildEdgeTopology(const std::vector<PolyFace> &faces,
                                  uint32_t nodeCount,
                                  const std::vector<uint8_t> &faceEdgeCrease,
                                  bool useNormNodes)
{
    EdgeTopologyMap map;
    map.vertexEdges.resize(nodeCount);
    map.vertexFaces.resize(nodeCount);

    for (uint32_t f = 0u; f < faces.size(); ++f)
    {
        const PolyFace &face = faces[f];
        for (uint32_t e = 0u; e < face.count; ++e)
        {
            const uint32_t n0 = useNormNodes ? face.corners[e].normNode : face.corners[e].posNode;
            const uint32_t n1 = useNormNodes
                                    ? face.corners[(e + 1u) % face.count].normNode
                                    : face.corners[(e + 1u) % face.count].posNode;
            map.vertexFaces[n0].push_back(f);
            const UndirEdgeKey key(n0, n1);
            auto [it, inserted] = map.lookup.emplace(key, static_cast<uint32_t>(map.edges.size()));
            if (inserted)
            {
                TopoEdgeInfo info;
                info.nodeA = key.a;
                info.nodeB = key.b;
                if (key.a == key.b)
                {
                    info.isBoundary = true;
                    info.isCrease = true;
                    map.edges.push_back(info);
                }
                else
                {
                    map.edges.push_back(info);
                    map.vertexEdges[key.a].push_back(it->second);
                    map.vertexEdges[key.b].push_back(it->second);
                }
            }
            TopoEdgeInfo &edge = map.edges[it->second];
            if (edge.faceCount < 2u)
            {
                edge.faces[edge.faceCount] = f;
                if (face.count == 3u)
                {
                    const FaceCorner &opp = face.corners[(e + 2u) % 3u];
                    edge.oppPosNode[edge.faceCount] = opp.posNode;
                    edge.oppNormNode[edge.faceCount] = opp.normNode;
                }
            }
            edge.faceCount++;
            if (faceEdgeCrease[size_t(f) * 4u + e] != 0u)
            {
                edge.isCrease = true;
            }
        }
    }

    for (TopoEdgeInfo &edge : map.edges)
    {
        if (edge.faceCount == 1u)
        {
            edge.isBoundary = true;
            edge.isCrease = true;
        }
        else if (edge.faceCount > 2u)
        {
            edge.isCrease = true;
        }
    }
    return map;
}

bool IsSmoothTurnAtVertex(uint32_t node,
                          uint32_t nbrA,
                          uint32_t nbrB,
                          const std::vector<Stencil> &stencils,
                          const QrVertex *pVerts)
{
    const Vec3 p = EvalStencilPos(stencils[node], pVerts);
    const Vec3 d0 = SafeNormalize(Sub(p, EvalStencilPos(stencils[nbrA], pVerts)));
    const Vec3 d1 = SafeNormalize(Sub(EvalStencilPos(stencils[nbrB], pVerts), p));
    return Dot(d0, d1) >= kCreaseTurnCos60;
}

uint32_t OtherEdgeNode(const TopoEdgeInfo &e, uint32_t v)
{
    return (e.nodeA == v) ? e.nodeB : e.nodeA;
}

Stencil ComputeCreaseVertexStencil(uint32_t node,
                                   uint32_t nbr0,
                                   uint32_t nbr1,
                                   const std::vector<Stencil> &prevStencils,
                                   const QrVertex *pVerts)
{
    Stencil out;
    if (IsSmoothTurnAtVertex(node, nbr0, nbr1, prevStencils, pVerts))
    {
        AppendScaledStencil(out, prevStencils[node], 0.75f);
        AppendScaledStencil(out, prevStencils[nbr0], 0.125f);
        AppendScaledStencil(out, prevStencils[nbr1], 0.125f);
    }
    else
    {
        AppendScaledStencil(out, prevStencils[node], 1.0f);
    }
    NormalizeStencil(out);
    return out;
}

Stencil ComputeLoopVertexRule(uint32_t node,
                              const EdgeTopologyMap &topo,
                              const std::vector<Stencil> &prevStencils,
                              const QrVertex *pVerts,
                              uint8_t &outPhongMask)
{
    std::vector<uint32_t> bndNbrs;
    std::vector<uint32_t> creaseNbrs;
    std::vector<uint32_t> allNbrs;
    for (uint32_t eIdx : topo.vertexEdges[node])
    {
        const TopoEdgeInfo &e = topo.edges[eIdx];
        const uint32_t nbr = OtherEdgeNode(e, node);
        if (nbr == node)
        {
            continue;
        }
        allNbrs.push_back(nbr);
        if (e.isBoundary)
        {
            bndNbrs.push_back(nbr);
        }
        else if (e.isCrease)
        {
            creaseNbrs.push_back(nbr);
        }
    }

    if (!bndNbrs.empty())
    {
        outPhongMask = 0u;
        return (bndNbrs.size() == 2u)
                   ? ComputeCreaseVertexStencil(node, bndNbrs[0], bndNbrs[1], prevStencils, pVerts)
                   : prevStencils[node];
    }
    if (creaseNbrs.size() >= 3u)
    {
        outPhongMask = 0u;
        return prevStencils[node];
    }
    if (creaseNbrs.size() == 2u)
    {
        outPhongMask = 0u;
        return ComputeCreaseVertexStencil(node, creaseNbrs[0], creaseNbrs[1], prevStencils, pVerts);
    }

    outPhongMask = creaseNbrs.empty() ? 255u : 0u;
    const size_t n = allNbrs.size();
    if (n == 0u)
    {
        return prevStencils[node];
    }
    const float c = 0.375f + 0.25f * std::cos(2.0f * kPi / float(n));
    const float beta = (0.625f - c * c) / float(n);
    Stencil out;
    AppendScaledStencil(out, prevStencils[node], 1.0f - float(n) * beta);
    for (uint32_t nbr : allNbrs)
    {
        AppendScaledStencil(out, prevStencils[nbr], beta);
    }
    NormalizeStencil(out);
    return out;
}

Stencil ComputeCatmullVertexRule(uint32_t node,
                                 const EdgeTopologyMap &topo,
                                 const std::vector<Stencil> &prevStencils,
                                 const std::vector<Stencil> &facePoints,
                                 const QrVertex *pVerts,
                                 uint8_t &outPhongMask)
{
    std::vector<uint32_t> bndNbrs;
    std::vector<uint32_t> creaseNbrs;
    std::vector<uint32_t> allNbrs;
    for (uint32_t eIdx : topo.vertexEdges[node])
    {
        const TopoEdgeInfo &e = topo.edges[eIdx];
        const uint32_t nbr = OtherEdgeNode(e, node);
        if (nbr == node)
        {
            continue;
        }
        allNbrs.push_back(nbr);
        if (e.isBoundary)
        {
            bndNbrs.push_back(nbr);
        }
        else if (e.isCrease)
        {
            creaseNbrs.push_back(nbr);
        }
    }

    if (!bndNbrs.empty())
    {
        outPhongMask = 0u;
        return (bndNbrs.size() == 2u)
                   ? ComputeCreaseVertexStencil(node, bndNbrs[0], bndNbrs[1], prevStencils, pVerts)
                   : prevStencils[node];
    }
    if (creaseNbrs.size() >= 3u)
    {
        outPhongMask = 0u;
        return prevStencils[node];
    }
    if (creaseNbrs.size() == 2u)
    {
        outPhongMask = 0u;
        return ComputeCreaseVertexStencil(node, creaseNbrs[0], creaseNbrs[1], prevStencils, pVerts);
    }

    outPhongMask = creaseNbrs.empty() ? 255u : 0u;
    const size_t n = allNbrs.size();
    const size_t fCount = topo.vertexFaces[node].size();
    if (n < 3u || fCount != n)
    {
        return prevStencils[node];
    }
    const float invN2 = 1.0f / float(n * n);
    Stencil out;
    AppendScaledStencil(out, prevStencils[node], float(n - 2u) / float(n));
    for (uint32_t fIdx : topo.vertexFaces[node])
    {
        AppendScaledStencil(out, facePoints[fIdx], invN2);
    }
    for (uint32_t nbr : allNbrs)
    {
        AppendScaledStencil(out, prevStencils[nbr], invN2);
    }
    NormalizeStencil(out);
    return out;
}

CornerProv AvgProv(const CornerProv &a, const CornerProv &b)
{
    if (a.triIndex == b.triIndex)
    {
        return { a.triIndex, 0.5f * (a.u + b.u), 0.5f * (a.v + b.v) };
    }
    return a;
}

CornerProv AvgProvPair(const FaceCorner &a, const FaceCorner &b, const CoarseBuildData &data)
{
    if (a.prov.triIndex == b.prov.triIndex)
    {
        return { a.prov.triIndex, 0.5f * (a.prov.u + b.prov.u), 0.5f * (a.prov.v + b.prov.v) };
    }
    // Check if b.origVert is a corner of a.prov.triIndex (or vice versa) along a shared non-seam edge.
    constexpr float kU[3] = { 0.0f, 1.0f, 0.0f };
    constexpr float kV[3] = { 0.0f, 0.0f, 1.0f };
    for (uint32_t c = 0u; c < 3u; ++c)
    {
        if (data.indices[a.prov.triIndex * 3u + c] == b.origVert)
        {
            return { a.prov.triIndex, 0.5f * (a.prov.u + kU[c]), 0.5f * (a.prov.v + kV[c]) };
        }
    }
    for (uint32_t c = 0u; c < 3u; ++c)
    {
        if (data.indices[b.prov.triIndex * 3u + c] == a.origVert)
        {
            return { b.prov.triIndex, 0.5f * (b.prov.u + kU[c]), 0.5f * (b.prov.v + kV[c]) };
        }
    }
    return a.prov;
}

CornerProv AvgProvFace(const PolyFace &face)
{
    const uint32_t t = face.corners[0].prov.triIndex;
    float sumU = 0.0f;
    float sumV = 0.0f;
    bool sameTri = true;
    for (uint32_t i = 0u; i < face.count; ++i)
    {
        if (face.corners[i].prov.triIndex != t)
        {
            sameTri = false;
            break;
        }
        sumU += face.corners[i].prov.u;
        sumV += face.corners[i].prov.v;
    }
    if (sameTri)
    {
        const float inv = 1.0f / float(face.count);
        return { t, sumU * inv, sumV * inv };
    }
    // Merged quad (cA, cD, cB, cC): corners 0 and 2 are the shared diagonal inside triangle t.
    if (face.count == 4u && face.corners[2].prov.triIndex == t)
    {
        return AvgProv(face.corners[0].prov, face.corners[2].prov);
    }
    return face.corners[0].prov;
}

std::vector<uint8_t> BuildLevel0CreaseFlags(const CoarseBuildData &data,
                                             const std::vector<PolyFace> &faces)
{
    std::vector<uint8_t> flags(faces.size() * 4u, 0u);
    for (uint32_t f = 0u; f < faces.size(); ++f)
    {
        for (uint32_t e = 0u; e < 3u; ++e)
        {
            flags[size_t(f) * 4u + e] = data.heIsCrease[size_t(f) * 3u + e];
        }
    }
    return flags;
}

void RunLoopIteration(MeshLevelState &state,
                      std::vector<uint8_t> &faceEdgeCrease,
                      const QrVertex *pVerts)
{
    const uint32_t oldPosCount = static_cast<uint32_t>(state.posStencils.size());
    const uint32_t oldNormCount = static_cast<uint32_t>(state.normStencils.size());
    const EdgeTopologyMap posTopo = BuildEdgeTopology(state.faces, oldPosCount, faceEdgeCrease, false);
    const EdgeTopologyMap normTopo = BuildEdgeTopology(state.faces, oldNormCount, faceEdgeCrease, true);

    MeshLevelState next;
    next.posStencils.resize(oldPosCount + posTopo.edges.size());
    next.posPhongMask.resize(oldPosCount + posTopo.edges.size(), 255u);
    for (uint32_t n = 0u; n < oldPosCount; ++n)
    {
        next.posStencils[n] = ComputeLoopVertexRule(n, posTopo, state.posStencils, pVerts, next.posPhongMask[n]);
    }
    for (uint32_t e = 0u; e < posTopo.edges.size(); ++e)
    {
        const TopoEdgeInfo &info = posTopo.edges[e];
        Stencil st;
        if (info.isCrease || info.isBoundary || info.faceCount != 2u)
        {
            AppendScaledStencil(st, state.posStencils[info.nodeA], 0.5f);
            AppendScaledStencil(st, state.posStencils[info.nodeB], 0.5f);
            next.posPhongMask[oldPosCount + e] = 0u;
        }
        else
        {
            AppendScaledStencil(st, state.posStencils[info.nodeA], 0.375f);
            AppendScaledStencil(st, state.posStencils[info.nodeB], 0.375f);
            AppendScaledStencil(st, state.posStencils[info.oppPosNode[0]], 0.125f);
            AppendScaledStencil(st, state.posStencils[info.oppPosNode[1]], 0.125f);
            next.posPhongMask[oldPosCount + e] = 255u;
        }
        NormalizeStencil(st);
        next.posStencils[oldPosCount + e] = std::move(st);
    }

    next.normStencils.resize(oldNormCount + normTopo.edges.size());
    for (uint32_t n = 0u; n < oldNormCount; ++n)
    {
        uint8_t dummy = 0u;
        next.normStencils[n] = ComputeLoopVertexRule(n, normTopo, state.normStencils, pVerts, dummy);
    }
    for (uint32_t e = 0u; e < normTopo.edges.size(); ++e)
    {
        const TopoEdgeInfo &info = normTopo.edges[e];
        Stencil st;
        if (info.isCrease || info.isBoundary || info.faceCount != 2u)
        {
            AppendScaledStencil(st, state.normStencils[info.nodeA], 0.5f);
            AppendScaledStencil(st, state.normStencils[info.nodeB], 0.5f);
        }
        else
        {
            AppendScaledStencil(st, state.normStencils[info.nodeA], 0.375f);
            AppendScaledStencil(st, state.normStencils[info.nodeB], 0.375f);
            AppendScaledStencil(st, state.normStencils[info.oppNormNode[0]], 0.125f);
            AppendScaledStencil(st, state.normStencils[info.oppNormNode[1]], 0.125f);
        }
        NormalizeStencil(st);
        next.normStencils[oldNormCount + e] = std::move(st);
    }

    std::vector<uint8_t> nextCrease(state.faces.size() * 4u * 4u, 0u);
    next.faces.reserve(state.faces.size() * 4u);
    for (uint32_t f = 0u; f < state.faces.size(); ++f)
    {
        const PolyFace &pf = state.faces[f];
        FaceCorner mid[3] = {};
        uint8_t ec[3] = {};
        for (uint32_t e = 0u; e < 3u; ++e)
        {
            const FaceCorner &a = pf.corners[e];
            const FaceCorner &b = pf.corners[(e + 1u) % 3u];
            const uint32_t pe = posTopo.lookup.at(UndirEdgeKey(a.posNode, b.posNode));
            const uint32_t ne = normTopo.lookup.at(UndirEdgeKey(a.normNode, b.normNode));
            mid[e] = { oldPosCount + pe, oldNormCount + ne, a.origVert, AvgProv(a.prov, b.prov) };
            ec[e] = faceEdgeCrease[size_t(f) * 4u + e];
        }
        const uint32_t baseF = static_cast<uint32_t>(next.faces.size());
        next.faces.push_back({ { pf.corners[0], mid[0], mid[2], {} }, 3u, pf.shell });
        next.faces.push_back({ { mid[0], pf.corners[1], mid[1], {} }, 3u, pf.shell });
        next.faces.push_back({ { mid[2], mid[1], pf.corners[2], {} }, 3u, pf.shell });
        next.faces.push_back({ { mid[0], mid[1], mid[2], {} }, 3u, pf.shell });
        nextCrease[size_t(baseF + 0u) * 4u + 0u] = ec[0];
        nextCrease[size_t(baseF + 0u) * 4u + 2u] = ec[2];
        nextCrease[size_t(baseF + 1u) * 4u + 0u] = ec[0];
        nextCrease[size_t(baseF + 1u) * 4u + 1u] = ec[1];
        nextCrease[size_t(baseF + 2u) * 4u + 1u] = ec[1];
        nextCrease[size_t(baseF + 2u) * 4u + 2u] = ec[2];
    }

    state = std::move(next);
    faceEdgeCrease = std::move(nextCrease);
}

bool TryScoreQuadPair(const CoarseBuildData &data,
                      uint32_t heA,
                      uint32_t heB,
                      float &outScore)
{
    const HalfEdgeRec &a = data.halfEdges[heA];
    const HalfEdgeRec &b = data.halfEdges[heB];
    if (data.heIsCrease[heA] != 0u || data.heIsBoundary[heA] != 0u)
    {
        return false;
    }
    if (a.v0 != b.v1 || a.v1 != b.v0)
    {
        return false; // avoid merging across UV seams
    }
    const float coplanar = Dot(data.triNormals[a.face], data.triNormals[b.face]);
    if (coplanar < kSmoothNormalCos25)
    {
        return false;
    }

    const uint32_t vA = a.v0;
    const uint32_t vB = a.v1;
    const uint32_t vC = data.indices[a.face * 3u + (a.local + 2u) % 3u];
    const uint32_t vD = data.indices[b.face * 3u + (b.local + 2u) % 3u];
    const uint32_t q[4] = { vA, vD, vB, vC };
    float minSin = 1.0f;
    for (uint32_t i = 0u; i < 4u; ++i)
    {
        const Vec3 prev = LoadPos(data.verts[q[(i + 3u) % 4u]]);
        const Vec3 curr = LoadPos(data.verts[q[i]]);
        const Vec3 next = LoadPos(data.verts[q[(i + 1u) % 4u]]);
        const Vec3 e0 = SafeNormalize(Sub(prev, curr));
        const Vec3 e1 = SafeNormalize(Sub(next, curr));
        const float d = Dot(e0, e1);
        const float angCos = std::clamp(d, -1.0f, 1.0f);
        if (angCos > 0.81915f || angCos < -0.81915f) // require angles within [35, 145] deg
        {
            return false;
        }
        const float s = Len(Cross(e0, e1));
        minSin = std::min(minSin, s);
    }
    outScore = coplanar * 2.0f + minSin;
    return true;
}

void BuildAutoQuadrangulatedFaces(const CoarseBuildData &data,
                                  const std::vector<FaceCorner> &triCorners,
                                  std::vector<PolyFace> &outFaces,
                                  std::vector<uint8_t> &outCreases)
{
    struct Candidate
    {
        uint32_t heA   = 0u;
        uint32_t heB   = 0u;
        float    score = 0.0f;
    };
    const uint32_t triCount = static_cast<uint32_t>(data.indices.size() / 3u);
    std::vector<Candidate> cands;
    for (uint32_t i = 0u; i < data.halfEdges.size(); ++i)
    {
        const int32_t opp = data.halfEdges[i].opposite;
        if (opp < 0 || uint32_t(opp) < i)
        {
            continue;
        }
        float score = 0.0f;
        if (TryScoreQuadPair(data, i, uint32_t(opp), score))
        {
            cands.push_back({ i, uint32_t(opp), score });
        }
    }
    std::sort(cands.begin(), cands.end(), [](const Candidate &x, const Candidate &y) {
        return x.score > y.score;
    });

    std::vector<uint8_t> used(triCount, 0u);
    outFaces.reserve(triCount);
    outCreases.reserve(size_t(triCount) * 4u);

    for (const Candidate &c : cands)
    {
        const HalfEdgeRec &a = data.halfEdges[c.heA];
        const HalfEdgeRec &b = data.halfEdges[c.heB];
        if (used[a.face] != 0u || used[b.face] != 0u)
        {
            continue;
        }
        used[a.face] = 1u;
        used[b.face] = 1u;

        const uint32_t cA = a.face * 3u + a.local;
        const uint32_t cB = a.face * 3u + (a.local + 1u) % 3u;
        const uint32_t cC = a.face * 3u + (a.local + 2u) % 3u;
        const uint32_t cD = b.face * 3u + (b.local + 2u) % 3u;

        PolyFace q;
        q.count = 4u;
        q.shell = a.shell;
        q.corners[0] = triCorners[cA];
        q.corners[1] = triCorners[cD];
        q.corners[2] = triCorners[cB];
        q.corners[3] = triCorners[cC];
        outFaces.push_back(q);

        outCreases.push_back(data.heIsCrease[b.face * 3u + (b.local + 1u) % 3u]);
        outCreases.push_back(data.heIsCrease[b.face * 3u + (b.local + 2u) % 3u]);
        outCreases.push_back(data.heIsCrease[a.face * 3u + (a.local + 1u) % 3u]);
        outCreases.push_back(data.heIsCrease[a.face * 3u + (a.local + 2u) % 3u]);
    }

    for (uint32_t t = 0u; t < triCount; ++t)
    {
        if (used[t] != 0u)
        {
            continue;
        }
        PolyFace pf;
        pf.count = 3u;
        pf.shell = data.triShells[t];
        pf.corners[0] = triCorners[t * 3u + 0u];
        pf.corners[1] = triCorners[t * 3u + 1u];
        pf.corners[2] = triCorners[t * 3u + 2u];
        outFaces.push_back(pf);
        outCreases.push_back(data.heIsCrease[t * 3u + 0u]);
        outCreases.push_back(data.heIsCrease[t * 3u + 1u]);
        outCreases.push_back(data.heIsCrease[t * 3u + 2u]);
        outCreases.push_back(0u);
    }
}

void EmitCatmullChildQuads(const MeshLevelState &state,
                           const std::vector<uint8_t> &faceEdgeCrease,
                           const EdgeTopologyMap &posTopo,
                           const EdgeTopologyMap &normTopo,
                           const CoarseBuildData &data,
                           MeshLevelState &next,
                           std::vector<uint8_t> &nextCrease)
{
    const uint32_t posFaceBase = static_cast<uint32_t>(state.posStencils.size());
    const uint32_t faceCount = static_cast<uint32_t>(state.faces.size());
    const uint32_t posEdgeBase = posFaceBase + faceCount;
    const uint32_t normFaceBase = static_cast<uint32_t>(state.normStencils.size());
    const uint32_t normEdgeBase = normFaceBase + faceCount;

    size_t totalChildQuads = 0u;
    for (const PolyFace &pf : state.faces)
    {
        totalChildQuads += pf.count;
    }
    nextCrease.assign(totalChildQuads * 4u, 0u);
    next.faces.reserve(totalChildQuads);

    for (uint32_t f = 0u; f < faceCount; ++f)
    {
        const PolyFace &pf = state.faces[f];
        const FaceCorner fCorner{ posFaceBase + f, normFaceBase + f, pf.corners[0].origVert, AvgProvFace(pf) };
        FaceCorner edgeCorners[4] = {};
        for (uint32_t e = 0u; e < pf.count; ++e)
        {
            const FaceCorner &a = pf.corners[e];
            const FaceCorner &b = pf.corners[(e + 1u) % pf.count];
            const uint32_t pe = posTopo.lookup.at(UndirEdgeKey(a.posNode, b.posNode));
            const uint32_t ne = normTopo.lookup.at(UndirEdgeKey(a.normNode, b.normNode));
            edgeCorners[e] = { posEdgeBase + pe, normEdgeBase + ne, a.origVert, AvgProvPair(a, b, data) };
        }
        for (uint32_t k = 0u; k < pf.count; ++k)
        {
            const uint32_t prev = (k + pf.count - 1u) % pf.count;
            const uint32_t qIdx = static_cast<uint32_t>(next.faces.size());
            next.faces.push_back({ { pf.corners[k], edgeCorners[k], fCorner, edgeCorners[prev] }, 4u, pf.shell });
            nextCrease[size_t(qIdx) * 4u + 0u] = faceEdgeCrease[size_t(f) * 4u + k];
            nextCrease[size_t(qIdx) * 4u + 3u] = faceEdgeCrease[size_t(f) * 4u + prev];
        }
    }
}

void RunCatmullClarkIteration(MeshLevelState &state,
                              std::vector<uint8_t> &faceEdgeCrease,
                              const CoarseBuildData &data)
{
    const QrVertex *pVerts = data.verts;
    const uint32_t oldPosCount = static_cast<uint32_t>(state.posStencils.size());
    const uint32_t oldNormCount = static_cast<uint32_t>(state.normStencils.size());
    const uint32_t faceCount = static_cast<uint32_t>(state.faces.size());
    const EdgeTopologyMap posTopo = BuildEdgeTopology(state.faces, oldPosCount, faceEdgeCrease, false);
    const EdgeTopologyMap normTopo = BuildEdgeTopology(state.faces, oldNormCount, faceEdgeCrease, true);

    const uint32_t posFaceBase = oldPosCount;
    const uint32_t posEdgeBase = posFaceBase + faceCount;
    const uint32_t normFaceBase = oldNormCount;
    const uint32_t normEdgeBase = normFaceBase + faceCount;

    std::vector<Stencil> posFacePts(faceCount);
    std::vector<Stencil> normFacePts(faceCount);
    for (uint32_t f = 0u; f < faceCount; ++f)
    {
        const PolyFace &pf = state.faces[f];
        const float inv = 1.0f / float(pf.count);
        for (uint32_t k = 0u; k < pf.count; ++k)
        {
            AppendScaledStencil(posFacePts[f], state.posStencils[pf.corners[k].posNode], inv);
            AppendScaledStencil(normFacePts[f], state.normStencils[pf.corners[k].normNode], inv);
        }
        NormalizeStencil(posFacePts[f]);
        NormalizeStencil(normFacePts[f]);
    }

    MeshLevelState next;
    next.posStencils.resize(posEdgeBase + posTopo.edges.size());
    next.posPhongMask.resize(next.posStencils.size(), 255u);
    for (uint32_t n = 0u; n < oldPosCount; ++n)
    {
        next.posStencils[n] = ComputeCatmullVertexRule(
            n, posTopo, state.posStencils, posFacePts, pVerts, next.posPhongMask[n]);
    }
    for (uint32_t f = 0u; f < faceCount; ++f)
    {
        next.posStencils[posFaceBase + f] = posFacePts[f];
        next.posPhongMask[posFaceBase + f] = 255u;
    }
    for (uint32_t e = 0u; e < posTopo.edges.size(); ++e)
    {
        const TopoEdgeInfo &info = posTopo.edges[e];
        Stencil st;
        if (info.isCrease || info.isBoundary || info.faceCount != 2u)
        {
            AppendScaledStencil(st, state.posStencils[info.nodeA], 0.5f);
            AppendScaledStencil(st, state.posStencils[info.nodeB], 0.5f);
            next.posPhongMask[posEdgeBase + e] = 0u;
        }
        else
        {
            AppendScaledStencil(st, state.posStencils[info.nodeA], 0.25f);
            AppendScaledStencil(st, state.posStencils[info.nodeB], 0.25f);
            AppendScaledStencil(st, posFacePts[info.faces[0]], 0.25f);
            AppendScaledStencil(st, posFacePts[info.faces[1]], 0.25f);
            next.posPhongMask[posEdgeBase + e] = 255u;
        }
        NormalizeStencil(st);
        next.posStencils[posEdgeBase + e] = std::move(st);
    }

    next.normStencils.resize(normEdgeBase + normTopo.edges.size());
    for (uint32_t n = 0u; n < oldNormCount; ++n)
    {
        uint8_t dummy = 0u;
        next.normStencils[n] = ComputeCatmullVertexRule(
            n, normTopo, state.normStencils, normFacePts, pVerts, dummy);
    }
    for (uint32_t f = 0u; f < faceCount; ++f)
    {
        next.normStencils[normFaceBase + f] = normFacePts[f];
    }
    for (uint32_t e = 0u; e < normTopo.edges.size(); ++e)
    {
        const TopoEdgeInfo &info = normTopo.edges[e];
        Stencil st;
        if (info.isCrease || info.isBoundary || info.faceCount != 2u)
        {
            AppendScaledStencil(st, state.normStencils[info.nodeA], 0.5f);
            AppendScaledStencil(st, state.normStencils[info.nodeB], 0.5f);
        }
        else
        {
            AppendScaledStencil(st, state.normStencils[info.nodeA], 0.25f);
            AppendScaledStencil(st, state.normStencils[info.nodeB], 0.25f);
            AppendScaledStencil(st, normFacePts[info.faces[0]], 0.25f);
            AppendScaledStencil(st, normFacePts[info.faces[1]], 0.25f);
        }
        NormalizeStencil(st);
        next.normStencils[normEdgeBase + e] = std::move(st);
    }

    std::vector<uint8_t> nextCrease;
    EmitCatmullChildQuads(state, faceEdgeCrease, posTopo, normTopo, data, next, nextCrease);

    state = std::move(next);
    faceEdgeCrease = std::move(nextCrease);
}

struct OutVertKey
{
    uint32_t posNode   = 0u;
    uint32_t normNode  = 0u;
    uint32_t coarseTri = 0u;
    uint32_t packedBary = 0u;
    bool operator==(const OutVertKey &o) const noexcept = default;
};

struct OutVertKeyHash
{
    size_t operator()(const OutVertKey &k) const noexcept
    {
        uint64_t h = (uint64_t(k.posNode) << 32u) | uint64_t(k.normNode);
        h ^= (uint64_t(k.coarseTri) << 32u) | uint64_t(k.packedBary);
        return static_cast<size_t>(h ^ (h >> 27u));
    }
};

uint32_t AppendWeights(std::vector<ShSubdWeightEntry> &dst, const Stencil &st)
{
    const uint32_t offset = static_cast<uint32_t>(dst.size());
    dst.insert(dst.end(), st.begin(), st.end());
    return offset;
}

std::vector<uint8_t> BuildPosMultiNormMask(const MeshLevelState &state)
{
    std::vector<uint32_t> uniqueNorm(state.posStencils.size(), UINT32_MAX);
    std::vector<uint8_t> multiNorm(state.posStencils.size(), 0u);
    for (const PolyFace &pf : state.faces)
    {
        for (uint32_t k = 0u; k < pf.count; ++k)
        {
            const uint32_t pn = pf.corners[k].posNode;
            const uint32_t nn = pf.corners[k].normNode;
            if (uniqueNorm[pn] == UINT32_MAX)
            {
                uniqueNorm[pn] = nn;
            }
            else if (uniqueNorm[pn] != nn)
            {
                multiNorm[pn] = 1u;
            }
        }
    }
    return multiNorm;
}

void FinalizeStencilTable(const CoarseBuildData &data,
                          const MeshLevelState &state,
                          SubdStencilTable &outTable)
{
    outTable.isPassThrough = false;
    outTable.coarseVertexCount = data.vertCount;
    outTable.maxEdgeLength = data.maxEdgeLen;
    outTable.coarseSectorRep = data.coarseSectorRep;

    const std::vector<uint8_t> posMultiNorm = BuildPosMultiNormMask(state);
    std::vector<uint32_t> posOffsets(state.posStencils.size(), UINT32_MAX);
    std::vector<uint32_t> normOffsets(state.normStencils.size(), UINT32_MAX);
    std::unordered_map<OutVertKey, uint32_t, OutVertKeyHash> vertMap;
    vertMap.reserve(state.faces.size() * 2u);

    auto emitCorner = [&](const FaceCorner &fc) -> uint32_t {
        const uint32_t packedBary = PackSubdBary(fc.prov.u, fc.prov.v);
        const OutVertKey key{ fc.posNode, fc.normNode, fc.prov.triIndex, packedBary };
        const auto [it, inserted] = vertMap.emplace(key, static_cast<uint32_t>(outTable.outVerts.size()));
        if (!inserted)
        {
            return it->second;
        }
        const Stencil &ps = state.posStencils[fc.posNode];
        const Stencil &ns = state.normStencils[fc.normNode];
        Stencil fallbackPos;
        const Stencil &effPs = [&]() -> const Stencil & {
            if (!ps.empty())
            {
                return ps;
            }
            fallbackPos.push_back({ data.indices[fc.prov.triIndex * 3u], 1.0f });
            return fallbackPos;
        }();
        if (posOffsets[fc.posNode] == UINT32_MAX)
        {
            posOffsets[fc.posNode] = AppendWeights(outTable.weights, effPs);
        }
        const bool reusePos = ns.empty() || StencilsEqual(effPs, ns) || ns.size() > 255u;
        uint32_t normOffset = posOffsets[fc.posNode];
        uint32_t normCount = 0u;
        if (!reusePos)
        {
            if (normOffsets[fc.normNode] == UINT32_MAX)
            {
                normOffsets[fc.normNode] = AppendWeights(outTable.weights, ns);
            }
            normOffset = normOffsets[fc.normNode];
            normCount = static_cast<uint32_t>(ns.size());
        }

        const uint8_t effPhongMask =
            (posMultiNorm[fc.posNode] == 0u && (!reusePos || StencilsEqual(effPs, ns)))
                ? state.posPhongMask[fc.posNode]
                : 0u;
        ShSubdOutputVertexDesc desc = {};
        desc.posWeightOffset = posOffsets[fc.posNode];
        desc.posCountNormCountPhong = PackSubdCountsAndPhong(
            static_cast<uint32_t>(effPs.size()), normCount, effPhongMask);
        desc.normWeightOffset = normOffset;
        desc.packedBary = packedBary;
        desc.corner0 = data.indices[fc.prov.triIndex * 3u + 0u];
        desc.corner1 = data.indices[fc.prov.triIndex * 3u + 1u];
        desc.corner2 = data.indices[fc.prov.triIndex * 3u + 2u];
        outTable.outVerts.push_back(desc);
        return it->second;
    };

    outTable.indices.reserve(state.faces.size() * 6u);
    for (const PolyFace &pf : state.faces)
    {
        const uint32_t v0 = emitCorner(pf.corners[0]);
        const uint32_t v1 = emitCorner(pf.corners[1]);
        const uint32_t v2 = emitCorner(pf.corners[2]);
        outTable.indices.push_back(v0);
        outTable.indices.push_back(v1);
        outTable.indices.push_back(v2);
        if (pf.count == 4u)
        {
            const uint32_t v3 = emitCorner(pf.corners[3]);
            outTable.indices.push_back(v0);
            outTable.indices.push_back(v2);
            outTable.indices.push_back(v3);
        }
    }

    outTable.subdVertexCount = static_cast<uint32_t>(outTable.outVerts.size());
    outTable.subdIndexCount = static_cast<uint32_t>(outTable.indices.size());
}

uint32_t LerpPackedColor(uint32_t c0, uint32_t c1, uint32_t c2, float b0, float b1, float b2)
{
    uint32_t out = 0u;
    for (uint32_t shift = 0u; shift < 32u; shift += 8u)
    {
        const float ch = float((c0 >> shift) & 0xFFu) * b0 +
                         float((c1 >> shift) & 0xFFu) * b1 +
                         float((c2 >> shift) & 0xFFu) * b2;
        const uint32_t q = static_cast<uint32_t>(std::lround(std::clamp(ch, 0.0f, 255.0f)));
        out |= (q & 0xFFu) << shift;
    }
    return out;
}

Vec3 GetVertPos(const QrVertex &v) noexcept
{
    return { v.position[0], v.position[1], v.position[2] };
}

Vec3 GetVertPos(const ShVertex &v) noexcept
{
    return { v.posX, v.posY, v.posZ };
}

Vec3 GetVertNormal(const QrVertex &v) noexcept
{
    return { v.normal[0], v.normal[1], v.normal[2] };
}

Vec3 GetVertNormal(const ShVertex &v) noexcept
{
    float n[3] = {};
    UnpackSubdOctNormalU32(v.packedNormal, n);
    return { n[0], n[1], n[2] };
}

void GetVertUvs(const QrVertex &v, float uv0[2], float uv1[2], float uv2[2]) noexcept
{
    uv0[0] = v.texCoord[0];
    uv0[1] = v.texCoord[1];
    uv1[0] = v.texCoordLayer1[0];
    uv1[1] = v.texCoordLayer1[1];
    uv2[0] = v.texCoordLayer2[0];
    uv2[1] = v.texCoordLayer2[1];
}

void GetVertUvs(const ShVertex &v, float uv0[2], float uv1[2], float uv2[2]) noexcept
{
    uv0[0] = v.texCoordU;
    uv0[1] = v.texCoordV;
    uv1[0] = v.texCoordLayer1U;
    uv1[1] = v.texCoordLayer1V;
    uv2[0] = v.texCoordLayer2U;
    uv2[1] = v.texCoordLayer2V;
}

void WriteEvalVert(QrVertex &outV,
                   const Vec3 &pOut,
                   const Vec3 &nSubd,
                   const float uv0[2],
                   const float uv1[2],
                   const float uv2[2],
                   uint32_t packedColor,
                   uint32_t cluster,
                   uint32_t lightStyles) noexcept
{
    outV = {};
    outV.position[0] = pOut.x;
    outV.position[1] = pOut.y;
    outV.position[2] = pOut.z;
    outV.normal[0] = nSubd.x;
    outV.normal[1] = nSubd.y;
    outV.normal[2] = nSubd.z;
    for (int i = 0; i < 2; ++i)
    {
        outV.texCoord[i] = uv0[i];
        outV.texCoordLayer1[i] = uv1[i];
        outV.texCoordLayer2[i] = uv2[i];
    }
    outV.packedColor = packedColor;
    outV.cluster = cluster;
    outV.lightStyles = lightStyles;
}

void WriteEvalVert(ShVertex &outV,
                   const Vec3 &pOut,
                   const Vec3 &nSubd,
                   const float uv0[2],
                   const float uv1[2],
                   const float uv2[2],
                   uint32_t packedColor,
                   uint32_t cluster,
                   uint32_t lightStyles) noexcept
{
    const float nArr[3] = { nSubd.x, nSubd.y, nSubd.z };
    outV = {};
    outV.posX = pOut.x;
    outV.posY = pOut.y;
    outV.posZ = pOut.z;
    outV.packedNormal = PackSubdOctNormalU32(nArr);
    outV.texCoordU = uv0[0];
    outV.texCoordV = uv0[1];
    outV.texCoordLayer1U = uv1[0];
    outV.texCoordLayer1V = uv1[1];
    outV.texCoordLayer2U = uv2[0];
    outV.texCoordLayer2V = uv2[1];
    outV.packedColor = packedColor;
    outV.cluster = cluster;
    outV.lightStyles = lightStyles;
}

template <typename TVert>
void EvalSubdVertexCommon(const TVert *pCoarse,
                          const SubdStencilTable &table,
                          const ShSubdOutputVertexDesc &desc,
                          const SubdEvalOptions &options,
                          TVert &outV,
                          uint32_t *outPackedBaseN)
{
    const uint32_t posOffset = desc.posWeightOffset;
    const uint32_t posCount = desc.posCountNormCountPhong & 0xFFFFu;
    const uint32_t normCount = (desc.posCountNormCountPhong >> 16u) & 0xFFu;
    const float phongMask = float((desc.posCountNormCountPhong >> 24u) & 0xFFu) / 255.0f;

    Vec3 pCC;
    Vec3 nAcc;
    for (uint32_t k = 0u; k < posCount; ++k)
    {
        const ShSubdWeightEntry &w = table.weights[posOffset + k];
        const TVert &src = pCoarse[w.baseVertex];
        const Vec3 sp = GetVertPos(src);
        pCC.x += sp.x * w.weight;
        pCC.y += sp.y * w.weight;
        pCC.z += sp.z * w.weight;
        if (normCount == 0u)
        {
            const Vec3 sn = GetVertNormal(src);
            nAcc.x += sn.x * w.weight;
            nAcc.y += sn.y * w.weight;
            nAcc.z += sn.z * w.weight;
        }
    }
    if (normCount > 0u)
    {
        for (uint32_t k = 0u; k < normCount; ++k)
        {
            const ShSubdWeightEntry &w = table.weights[desc.normWeightOffset + k];
            const Vec3 sn = GetVertNormal(pCoarse[w.baseVertex]);
            nAcc.x += sn.x * w.weight;
            nAcc.y += sn.y * w.weight;
            nAcc.z += sn.z * w.weight;
        }
    }
    const Vec3 nSubd = SafeNormalize(nAcc);

    Vec3 pOut = pCC;
    const float effPhong = std::clamp(options.phongStrength, 0.0f, 1.0f) * phongMask;
    if (effPhong > 1e-4f)
    {
        const uint32_t phongOffset = (normCount > 0u) ? desc.normWeightOffset : posOffset;
        const uint32_t phongCount = (normCount > 0u) ? normCount : posCount;
        float proj = 0.0f;
        float maxDistSq = 0.0f;
        for (uint32_t k = 0u; k < phongCount; ++k)
        {
            const ShSubdWeightEntry &w = table.weights[phongOffset + k];
            const TVert &src = pCoarse[w.baseVertex];
            const Vec3 d = Sub(GetVertPos(src), pCC);
            const Vec3 nk = GetVertNormal(src);
            proj += w.weight * Dot(d, nk);
            maxDistSq = std::max(maxDistSq, LenSq(d));
        }
        const float maxOff = kMaxPhongClamp * std::sqrt(maxDistSq);
        proj = std::clamp(proj, -maxOff, maxOff);
        pOut = Add(pCC, Scale(nSubd, effPhong * proj));
    }

    const float b1 = float(desc.packedBary & 0xFFFFu) / 65535.0f;
    const float b2 = float((desc.packedBary >> 16u) & 0xFFFFu) / 65535.0f;
    const float b0 = std::max(0.0f, 1.0f - b1 - b2);
    const TVert &c0 = pCoarse[desc.corner0];
    const TVert &c1 = pCoarse[desc.corner1];
    const TVert &c2 = pCoarse[desc.corner2];

    float c0Uv0[2] = {}, c0Uv1[2] = {}, c0Uv2[2] = {};
    float c1Uv0[2] = {}, c1Uv1[2] = {}, c1Uv2[2] = {};
    float c2Uv0[2] = {}, c2Uv1[2] = {}, c2Uv2[2] = {};
    GetVertUvs(c0, c0Uv0, c0Uv1, c0Uv2);
    GetVertUvs(c1, c1Uv0, c1Uv1, c1Uv2);
    GetVertUvs(c2, c2Uv0, c2Uv1, c2Uv2);
    float uv0[2] = {};
    float uv1[2] = {};
    float uv2[2] = {};
    for (int i = 0; i < 2; ++i)
    {
        uv0[i] = c0Uv0[i] * b0 + c1Uv0[i] * b1 + c2Uv0[i] * b2;
        uv1[i] = c0Uv1[i] * b0 + c1Uv1[i] * b1 + c2Uv1[i] * b2;
        uv2[i] = c0Uv2[i] * b0 + c1Uv2[i] * b1 + c2Uv2[i] * b2;
    }

    const uint32_t packedColor = LerpPackedColor(c0.packedColor, c1.packedColor, c2.packedColor, b0, b1, b2);
    const TVert &dom = (b1 >= b0 && b1 >= b2) ? c1 : ((b2 >= b0) ? c2 : c0);
    uint32_t outCluster = dom.cluster & 0xFFFFu;
    uint32_t packed16 = 0u;
    if (options.bakedNormalBasis)
    {
        const Vec3 n0 = GetVertNormal(c0);
        const Vec3 n1 = GetVertNormal(c1);
        const Vec3 n2 = GetVertNormal(c2);
        const Vec3 bn = SafeNormalize({
            n0.x * b0 + n1.x * b1 + n2.x * b2,
            n0.y * b0 + n1.y * b1 + n2.y * b2,
            n0.z * b0 + n1.z * b1 + n2.z * b2,
        });
        const float arr[3] = { bn.x, bn.y, bn.z };
        packed16 = static_cast<uint32_t>(PackSubdOctNormalU16(arr));
        outCluster |= (packed16 << 16u);
    }
    if (outPackedBaseN != nullptr)
    {
        *outPackedBaseN = packed16;
    }
    WriteEvalVert(outV, pOut, nSubd, uv0, uv1, uv2, packedColor, outCluster, dom.lightStyles);
}

bool PopulateCoarseIndices(const QrVertex *pVertices,
                           uint32_t vertexCount,
                           const uint32_t *pIndices,
                           uint32_t indexCount,
                           CoarseBuildData &data)
{
    data.verts = pVertices;
    data.vertCount = vertexCount;
    if (pIndices != nullptr && indexCount >= 3u)
    {
        const uint32_t clampedIdx = (indexCount / 3u) * 3u;
        data.indices.assign(pIndices, pIndices + clampedIdx);
    }
    else
    {
        const uint32_t clampedIdx = (vertexCount / 3u) * 3u;
        data.indices.resize(clampedIdx);
        std::iota(data.indices.begin(), data.indices.end(), 0u);
    }
    if (data.indices.size() < 3u)
    {
        return false;
    }
    for (uint32_t idx : data.indices)
    {
        if (idx >= vertexCount)
        {
            return false;
        }
    }
    return true;
}

void InitLevel0StateAndCorners(const CoarseBuildData &data,
                               MeshLevelState &state,
                               std::vector<FaceCorner> &triCorners)
{
    state.posStencils.resize(data.posNodeCount);
    state.posPhongMask.assign(data.posNodeCount, 255u);
    state.posNodeRepVert = data.posNodeRepVert;
    for (uint32_t n = 0u; n < data.posNodeCount; ++n)
    {
        state.posStencils[n].push_back({ data.posNodeRepVert[n], 1.0f });
    }
    state.normStencils.resize(data.normNodeCount);
    for (uint32_t n = 0u; n < data.normNodeCount; ++n)
    {
        state.normStencils[n].push_back({ data.normNodeRepVert[n], 1.0f });
    }

    const uint32_t triCount = static_cast<uint32_t>(data.indices.size() / 3u);
    triCorners.resize(size_t(triCount) * 3u);
    constexpr float kU[3] = { 0.0f, 1.0f, 0.0f };
    constexpr float kV[3] = { 0.0f, 0.0f, 1.0f };
    for (uint32_t t = 0u; t < triCount; ++t)
    {
        for (uint32_t c = 0u; c < 3u; ++c)
        {
            const uint32_t corner = t * 3u + c;
            const uint32_t v = data.indices[corner];
            triCorners[corner] = { data.vertToPosNode[v], data.cornerToNormNode[corner], v, { t, kU[c], kV[c] } };
        }
    }
}

void RunSubdSchemeIterations(const CoarseBuildData &data,
                             const std::vector<FaceCorner> &triCorners,
                             const SubdBuildConfig &config,
                             uint32_t level,
                             MeshLevelState &state)
{
    std::vector<uint8_t> faceEdgeCrease;
    if (config.scheme == QR_SUBDIVISION_SCHEME_CATMULL_CLARK)
    {
        BuildAutoQuadrangulatedFaces(data, triCorners, state.faces, faceEdgeCrease);
        for (uint32_t it = 0u; it < level; ++it)
        {
            RunCatmullClarkIteration(state, faceEdgeCrease, data);
        }
        return;
    }

    const uint32_t triCount = static_cast<uint32_t>(data.indices.size() / 3u);
    state.faces.reserve(triCount);
    for (uint32_t t = 0u; t < triCount; ++t)
    {
        PolyFace pf;
        pf.count = 3u;
        pf.shell = data.triShells[t];
        pf.corners = { triCorners[t * 3u + 0u], triCorners[t * 3u + 1u], triCorners[t * 3u + 2u], {} };
        state.faces.push_back(pf);
    }
    faceEdgeCrease = BuildLevel0CreaseFlags(data, state.faces);
    for (uint32_t it = 0u; it < level; ++it)
    {
        RunLoopIteration(state, faceEdgeCrease, data.verts);
    }
}

} // namespace

SubdStencilTable BuildSubdivisionStencilTable(const QrVertex *pVertices,
                                              uint32_t vertexCount,
                                              const uint32_t *pIndices,
                                              uint32_t indexCount,
                                              const SubdBuildConfig &config)
{
    SubdStencilTable result;
    const uint32_t level = std::min(config.level, 2u);
    if (pVertices == nullptr || vertexCount < 3u || level == 0u)
    {
        return result;
    }

    CoarseBuildData data;
    if (!PopulateCoarseIndices(pVertices, vertexCount, pIndices, indexCount, data))
    {
        return result;
    }

    data.posGroups = BuildPositionGroups(pVertices, vertexCount);
    ClassifyTriangleShells(data, data.triShells);
    UnionFind posUf(vertexCount);
    BuildCoarseHalfEdgesAndWeld(data, posUf);
    ClassifyCoarseEdges(data, config);
    AssignCoarseTopologyAndNormalNodes(data, posUf);

    if (IsFlatPassThroughMesh(data, config))
    {
        return result;
    }

    MeshLevelState state;
    std::vector<FaceCorner> triCorners;
    InitLevel0StateAndCorners(data, state, triCorners);
    RunSubdSchemeIterations(data, triCorners, config, level, state);
    FinalizeStencilTable(data, state, result);
    return result;
}

void GenerateCoarseSectorNormals(const QrVertex *pSrcVertices,
                                 uint32_t vertexCount,
                                 const uint32_t *pIndices,
                                 uint32_t indexCount,
                                 bool invertNormals,
                                 std::vector<QrVertex> &ioVertices)
{
    ioVertices.assign(pSrcVertices, pSrcVertices + vertexCount);
    if (vertexCount < 3u)
    {
        return;
    }
    const bool useIdx = (pIndices != nullptr && indexCount >= 3u);
    const uint32_t triCount = useIdx ? (indexCount / 3u) : (vertexCount / 3u);
    const float sign = invertNormals ? -1.0f : 1.0f;

    std::vector<Vec3> accum(vertexCount);
    for (uint32_t t = 0u; t < triCount; ++t)
    {
        const uint32_t i0 = useIdx ? pIndices[t * 3u + 0u] : (t * 3u + 0u);
        const uint32_t i1 = useIdx ? pIndices[t * 3u + 1u] : (t * 3u + 1u);
        const uint32_t i2 = useIdx ? pIndices[t * 3u + 2u] : (t * 3u + 2u);
        if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount)
        {
            continue;
        }
        const Vec3 p0 = LoadPos(pSrcVertices[i0]);
        const Vec3 p1 = LoadPos(pSrcVertices[i1]);
        const Vec3 p2 = LoadPos(pSrcVertices[i2]);
        const Vec3 e01 = Sub(p1, p0);
        const Vec3 e02 = Sub(p2, p0);
        const Vec3 raw = Cross(e01, e02);
        if (!(LenSq(raw) > 1e-20f))
        {
            continue;
        }
        const Vec3 fn = Scale(SafeNormalize(raw), sign);
        const Vec3 u01 = SafeNormalize(e01);
        const Vec3 u02 = SafeNormalize(e02);
        const Vec3 u12 = SafeNormalize(Sub(p2, p1));
        const float a0 = std::atan2(Len(Cross(u01, u02)), std::clamp(Dot(u01, u02), -1.0f, 1.0f));
        const float a1 = std::atan2(Len(Cross(Scale(u01, -1.0f), u12)),
                                    std::clamp(Dot(Scale(u01, -1.0f), u12), -1.0f, 1.0f));
        const float a2 = std::max(0.0f, kPi - a0 - a1);
        accum[i0] = Add(accum[i0], Scale(fn, a0));
        accum[i1] = Add(accum[i1], Scale(fn, a1));
        accum[i2] = Add(accum[i2], Scale(fn, a2));
    }

    for (uint32_t v = 0u; v < vertexCount; ++v)
    {
        const Vec3 n = SafeNormalize(accum[v]);
        ioVertices[v].normal[0] = n.x;
        ioVertices[v].normal[1] = n.y;
        ioVertices[v].normal[2] = n.z;
    }
}

void EvaluateSubdivisionCpu(const QrVertex *pCoarseVertices,
                            uint32_t coarseVertexCount,
                            const SubdStencilTable &table,
                            const SubdEvalOptions &options,
                            std::vector<QrVertex> &outVertices,
                            std::vector<uint32_t> *outPackedBaseNormals)
{
    if (pCoarseVertices == nullptr || table.isPassThrough || coarseVertexCount < table.coarseVertexCount)
    {
        outVertices.clear();
        if (outPackedBaseNormals != nullptr)
        {
            outPackedBaseNormals->clear();
        }
        return;
    }

    outVertices.resize(table.subdVertexCount);
    if (outPackedBaseNormals != nullptr)
    {
        outPackedBaseNormals->resize(table.subdVertexCount);
    }
    for (uint32_t i = 0u; i < table.subdVertexCount; ++i)
    {
        uint32_t *dstPacked = (outPackedBaseNormals != nullptr) ? &(*outPackedBaseNormals)[i] : nullptr;
        EvalSubdVertexCommon(pCoarseVertices, table, table.outVerts[i], options, outVertices[i], dstPacked);
    }
}

void EvaluateSubdivisionShVertexCpu(const ShVertex *pCoarseVertices,
                                    uint32_t coarseVertexCount,
                                    const SubdStencilTable &table,
                                    const SubdEvalOptions &options,
                                    std::vector<ShVertex> &outVertices)
{
    if (pCoarseVertices == nullptr || table.isPassThrough || coarseVertexCount < table.coarseVertexCount)
    {
        outVertices.clear();
        return;
    }

    outVertices.resize(table.subdVertexCount);
    for (uint32_t i = 0u; i < table.subdVertexCount; ++i)
    {
        EvalSubdVertexCommon(pCoarseVertices, table, table.outVerts[i], options, outVertices[i], nullptr);
    }
}

} // namespace qray
