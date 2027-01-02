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

#include "LiquidWaveMesh.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <queue>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace qray
{

namespace
{

constexpr uint64_t kSteepSplitUniqueIdMask = 0x517CC1B727220A95ull;
constexpr uint32_t kMaxSubdivisionRounds = 6u;
constexpr uint32_t kHardRestVertexCap = 64000u;

struct Vec3
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

Vec3 operator+(const Vec3 &a, const Vec3 &b)
{
    return { a.x + b.x, a.y + b.y, a.z + b.z };
}

Vec3 operator-(const Vec3 &a, const Vec3 &b)
{
    return { a.x - b.x, a.y - b.y, a.z - b.z };
}

Vec3 operator*(const Vec3 &a, float s)
{
    return { a.x * s, a.y * s, a.z * s };
}

float Dot(const Vec3 &a, const Vec3 &b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

Vec3 Cross(const Vec3 &a, const Vec3 &b)
{
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x,
    };
}

float Length(const Vec3 &a)
{
    return std::sqrt(Dot(a, a));
}

Vec3 SafeNormalize(const Vec3 &v, const Vec3 &fallback)
{
    const float len = Length(v);
    if (!std::isfinite(len) || len <= 1e-8f)
    {
        return fallback;
    }
    const float inv = 1.0f / len;
    return { v.x * inv, v.y * inv, v.z * inv };
}

Vec3 TransformPoint(const QrTransform &t, const float p[3])
{
    return {
        t.matrix[0][0] * p[0] + t.matrix[0][1] * p[1] + t.matrix[0][2] * p[2] + t.matrix[0][3],
        t.matrix[1][0] * p[0] + t.matrix[1][1] * p[1] + t.matrix[1][2] * p[2] + t.matrix[1][3],
        t.matrix[2][0] * p[0] + t.matrix[2][1] * p[1] + t.matrix[2][2] * p[2] + t.matrix[2][3],
    };
}

Vec3 TransformDirRowMajor(const float m[3][4], const Vec3 &v)
{
    return {
        m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z,
        m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z,
        m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z,
    };
}

Vec3 TransformDirTransposeRowMajor(const float m[3][4], const Vec3 &v)
{
    return {
        m[0][0] * v.x + m[1][0] * v.y + m[2][0] * v.z,
        m[0][1] * v.x + m[1][1] * v.y + m[2][1] * v.z,
        m[0][2] * v.x + m[1][2] * v.y + m[2][2] * v.z,
    };
}

void BuildGeomTransform(const QrTransform &src, ShLiquidWaveGeomTransform &outT)
{
    for (int r = 0; r < 3; r++)
    {
        outT.model3x3[r][0] = src.matrix[r][0];
        outT.model3x3[r][1] = src.matrix[r][1];
        outT.model3x3[r][2] = src.matrix[r][2];
        outT.model3x3[r][3] = 0.0f;
    }

    const float a00 = src.matrix[0][0], a01 = src.matrix[0][1], a02 = src.matrix[0][2];
    const float a10 = src.matrix[1][0], a11 = src.matrix[1][1], a12 = src.matrix[1][2];
    const float a20 = src.matrix[2][0], a21 = src.matrix[2][1], a22 = src.matrix[2][2];

    const float c00 = a11 * a22 - a12 * a21;
    const float c01 = -(a10 * a22 - a12 * a20);
    const float c02 = a10 * a21 - a11 * a20;
    const float det = a00 * c00 + a01 * c01 + a02 * c02;

    if (!std::isfinite(det) || std::abs(det) < 1e-12f)
    {
        for (int r = 0; r < 3; r++)
        {
            for (int c = 0; c < 4; c++)
            {
                outT.localFromWorld[r][c] = (r == c) ? 1.0f : 0.0f;
                outT.model3x3[r][c] = (r == c) ? 1.0f : 0.0f;
            }
        }
        return;
    }

    const float invDet = 1.0f / det;
    const float inv[3][3] = {
        { c00 * invDet, -(a01 * a22 - a02 * a21) * invDet, (a01 * a12 - a02 * a11) * invDet },
        { c01 * invDet, (a00 * a22 - a02 * a20) * invDet, -(a00 * a12 - a02 * a10) * invDet },
        { c02 * invDet, -(a00 * a21 - a01 * a20) * invDet, (a00 * a11 - a01 * a10) * invDet },
    };

    const float tx = src.matrix[0][3];
    const float ty = src.matrix[1][3];
    const float tz = src.matrix[2][3];
    for (int r = 0; r < 3; r++)
    {
        outT.localFromWorld[r][0] = inv[r][0];
        outT.localFromWorld[r][1] = inv[r][1];
        outT.localFromWorld[r][2] = inv[r][2];
        outT.localFromWorld[r][3] = -(inv[r][0] * tx + inv[r][1] * ty + inv[r][2] * tz);
    }
}

struct QuantKey
{
    int64_t x = 0;
    int64_t y = 0;
    int64_t z = 0;

    bool operator==(const QuantKey &other) const
    {
        return x == other.x && y == other.y && z == other.z;
    }
    bool operator<(const QuantKey &other) const
    {
        if (x != other.x)
        {
            return x < other.x;
        }
        if (y != other.y)
        {
            return y < other.y;
        }
        return z < other.z;
    }
};

struct QuantKeyHash
{
    size_t operator()(const QuantKey &k) const
    {
        uint64_t h = uint64_t(k.x) * 0x9E3779B97F4A7C15ull;
        h ^= uint64_t(k.y) * 0xBF58476D1CE4E5B9ull;
        h ^= uint64_t(k.z) * 0x94D049BB133111EBull;
        return size_t(h ^ (h >> 32));
    }
};

QuantKey MakeQuantKey(const Vec3 &p)
{
    const double inv = 1.0 / double(LIQUID_WAVE_WELD_QUANT_METERS);
    return {
        int64_t(std::llround(double(p.x) * inv)),
        int64_t(std::llround(double(p.y) * inv)),
        int64_t(std::llround(double(p.z) * inv)),
    };
}

struct WorldEdgeKey
{
    QuantKey a;
    QuantKey b;

    bool operator==(const WorldEdgeKey &other) const
    {
        return a == other.a && b == other.b;
    }
    bool operator<(const WorldEdgeKey &other) const
    {
        return (a == other.a) ? (b < other.b) : (a < other.a);
    }
};

WorldEdgeKey MakeWorldEdgeKey(const QuantKey &u, const QuantKey &v)
{
    return (u < v) ? WorldEdgeKey{ u, v } : WorldEdgeKey{ v, u };
}

struct WorldEdgeKeyHash
{
    size_t operator()(const WorldEdgeKey &e) const
    {
        QuantKeyHash qh;
        const uint64_t h0 = uint64_t(qh(e.a));
        const uint64_t h1 = uint64_t(qh(e.b));
        return size_t(h0 ^ (h1 * 0x9E3779B97F4A7C15ull + 0x9E3779B97F4A7C15ull + (h0 << 6) + (h0 >> 2)));
    }
};

struct LocalEdgeKey
{
    uint32_t a = 0;
    uint32_t b = 0;

    bool operator==(const LocalEdgeKey &other) const
    {
        return a == other.a && b == other.b;
    }
};

LocalEdgeKey MakeLocalEdgeKey(uint32_t u, uint32_t v)
{
    return (u < v) ? LocalEdgeKey{ u, v } : LocalEdgeKey{ v, u };
}

struct LocalEdgeKeyHash
{
    size_t operator()(const LocalEdgeKey &e) const
    {
        return size_t((uint64_t(e.a) << 32) | uint64_t(e.b));
    }
};

void GetMediumPhysicsDefaults(QrParticleMediumKind medium,
                            float &outWaveSpeed,
                            float &outDamping,
                            float &outMaxAmplitude)
{
    switch (medium)
    {
        case QR_PARTICLE_MEDIUM_SLIME:
            outWaveSpeed = 1.9f;
            outDamping = 1.30f;
            outMaxAmplitude = 0.12f;
            break;
        case QR_PARTICLE_MEDIUM_LAVA:
            outWaveSpeed = 2.15f;
            outDamping = 0.72f;
            outMaxAmplitude = 0.28f;
            break;
        case QR_PARTICLE_MEDIUM_WATER:
        default:
            outWaveSpeed = 2.6f;
            outDamping = 1.15f;
            outMaxAmplitude = 0.16f;
            break;
    }
}

uint32_t LerpPackedColor(uint32_t c0, uint32_t c1)
{
    uint32_t out = 0u;
    for (int i = 0; i < 4; i++)
    {
        const uint32_t shift = uint32_t(i * 8);
        const uint32_t b0 = (c0 >> shift) & 0xFFu;
        const uint32_t b1 = (c1 >> shift) & 0xFFu;
        out |= (((b0 + b1 + 1u) >> 1) & 0xFFu) << shift;
    }
    return out;
}

QrVertex InterpolateVertex(const QrVertex &a, const QrVertex &b)
{
    QrVertex v = {};
    for (int i = 0; i < 3; i++)
    {
        v.position[i] = 0.5f * (a.position[i] + b.position[i]);
    }
    const Vec3 n = SafeNormalize(
        { a.normal[0] + b.normal[0], a.normal[1] + b.normal[1], a.normal[2] + b.normal[2] },
        { a.normal[0], a.normal[1], a.normal[2] });
    v.normal[0] = n.x;
    v.normal[1] = n.y;
    v.normal[2] = n.z;
    for (int i = 0; i < 2; i++)
    {
        v.texCoord[i] = 0.5f * (a.texCoord[i] + b.texCoord[i]);
        v.texCoordLayer1[i] = 0.5f * (a.texCoordLayer1[i] + b.texCoordLayer1[i]);
        v.texCoordLayer2[i] = 0.5f * (a.texCoordLayer2[i] + b.texCoordLayer2[i]);
    }
    v.packedColor = LerpPackedColor(a.packedColor, b.packedColor);
    v.cluster = (a.cluster != 0u) ? a.cluster : b.cluster;
    v.lightStyles = a.lightStyles;
    return v;
}

struct TriIndices
{
    uint32_t v[3] = {};
};

struct WorkBatch
{
    uint64_t sourceUniqueID = 0;
    QrGeometryUploadInfo info = {};
    QrParticleMediumKind medium = QR_PARTICLE_MEDIUM_AIR;
    bool hasLocalBounds = false;
    QrFloat3D localMin = {};
    QrFloat3D localMax = {};
    ShLiquidWaveGeomTransform transform = {};
    std::vector<QrVertex> verts;
    std::vector<Vec3> worldPos;
    std::vector<QuantKey> worldKeys;
    std::vector<TriIndices> tris;
    std::vector<int32_t> triPoolIndex;
};

struct ExtractedBatches
{
    std::vector<WorkBatch> horiz;
    std::vector<WorkBatch> steep;
};

void AppendCompactSubmesh(const QueuedStaticLiquidUpload &src,
                          const std::vector<TriIndices> &subTris,
                          bool isSteepSplit,
                          WorkBatch &dst)
{
    dst.sourceUniqueID = src.sourceUniqueID != 0 ? src.sourceUniqueID : src.info.uniqueID;
    dst.info = src.info;
    if (isSteepSplit)
    {
        dst.info.uniqueID = src.info.uniqueID ^ kSteepSplitUniqueIdMask;
    }
    dst.medium = src.medium;
    dst.hasLocalBounds = src.hasLocalBounds;
    dst.localMin = src.localMin;
    dst.localMax = src.localMax;
    BuildGeomTransform(src.info.transform, dst.transform);

    std::unordered_map<uint32_t, uint32_t> remap;
    remap.reserve(subTris.size() * 2u);
    dst.tris.reserve(subTris.size());

    for (const TriIndices &t : subTris)
    {
        TriIndices outTri;
        for (int k = 0; k < 3; k++)
        {
            const uint32_t srcIdx = t.v[k];
            auto it = remap.find(srcIdx);
            if (it == remap.end())
            {
                const uint32_t newIdx = static_cast<uint32_t>(dst.verts.size());
                remap[srcIdx] = newIdx;
                dst.verts.push_back(src.vertices[srcIdx]);
                const Vec3 wp = TransformPoint(src.info.transform, src.vertices[srcIdx].position);
                dst.worldPos.push_back(wp);
                dst.worldKeys.push_back(MakeQuantKey(wp));
                outTri.v[k] = newIdx;
            }
            else
            {
                outTri.v[k] = it->second;
            }
        }
        dst.tris.push_back(outTri);
    }
}

void ClassifyUploadTriangles(const QueuedStaticLiquidUpload &src,
                             const Vec3 &up,
                             std::vector<TriIndices> &horizTris,
                             std::vector<TriIndices> &steepTris)
{
    const bool hasIndices = !src.indices.empty();
    const uint32_t elemCount = hasIndices ? uint32_t(src.indices.size()) : uint32_t(src.vertices.size());
    const uint32_t triCount = elemCount / 3u;
    for (uint32_t t = 0u; t < triCount; t++)
    {
        const uint32_t i0 = hasIndices ? src.indices[t * 3u + 0u] : (t * 3u + 0u);
        const uint32_t i1 = hasIndices ? src.indices[t * 3u + 1u] : (t * 3u + 1u);
        const uint32_t i2 = hasIndices ? src.indices[t * 3u + 2u] : (t * 3u + 2u);
        if (i0 >= src.vertices.size() || i1 >= src.vertices.size() || i2 >= src.vertices.size())
        {
            continue;
        }

        const Vec3 w0 = TransformPoint(src.info.transform, src.vertices[i0].position);
        const Vec3 w1 = TransformPoint(src.info.transform, src.vertices[i1].position);
        const Vec3 w2 = TransformPoint(src.info.transform, src.vertices[i2].position);
        const Vec3 rawN = Cross(w1 - w0, w2 - w0);
        const float len = Length(rawN);
        const bool isHoriz = (len > 1e-8f) && (std::abs(Dot(rawN * (1.0f / len), up)) >= LIQUID_WAVE_MIN_UP_DOT);
        (isHoriz ? horizTris : steepTris).push_back({ { i0, i1, i2 } });
    }
}

ExtractedBatches SplitInputUploads(const std::vector<QueuedStaticLiquidUpload> &inputs, const Vec3 &up)
{
    ExtractedBatches result;
    for (const QueuedStaticLiquidUpload &src : inputs)
    {
        std::vector<TriIndices> horizTris;
        std::vector<TriIndices> steepTris;
        ClassifyUploadTriangles(src, up, horizTris, steepTris);

        const bool splitBoth = !horizTris.empty() && !steepTris.empty();
        if (!horizTris.empty())
        {
            WorkBatch b;
            AppendCompactSubmesh(src, horizTris, false, b);
            result.horiz.push_back(std::move(b));
        }
        if (!steepTris.empty())
        {
            WorkBatch b;
            AppendCompactSubmesh(src, steepTris, splitBoth, b);
            result.steep.push_back(std::move(b));
        }
    }
    return result;
}

struct UpTri2D
{
    float ax = 0.0f;
    float ay = 0.0f;
    float bx = 0.0f;
    float by = 0.0f;
    float cx = 0.0f;
    float cy = 0.0f;
    float minX = 0.0f;
    float maxX = 0.0f;
    float minY = 0.0f;
    float maxY = 0.0f;
    float meanZ = 0.0f;
};

uint64_t MakeUndersideBucketKey(QrParticleMediumKind medium, int32_t zBucket)
{
    return (uint64_t(uint32_t(medium)) << 32u) | uint64_t(static_cast<uint32_t>(zBucket));
}

bool PointInTri2D(float px, float py, const UpTri2D &t)
{
    if (px < t.minX - 0.01f || px > t.maxX + 0.01f || py < t.minY - 0.01f || py > t.maxY + 0.01f)
    {
        return false;
    }
    const float e0 = (t.bx - t.ax) * (py - t.ay) - (t.by - t.ay) * (px - t.ax);
    const float e1 = (t.cx - t.bx) * (py - t.by) - (t.cy - t.by) * (px - t.bx);
    const float e2 = (t.ax - t.cx) * (py - t.cy) - (t.ay - t.cy) * (px - t.cx);
    const float area2 = std::abs((t.bx - t.ax) * (t.cy - t.ay) - (t.by - t.ay) * (t.cx - t.ax));
    const float eps = std::max(area2 * 0.02f, 1e-4f);
    return (e0 >= -eps && e1 >= -eps && e2 >= -eps) || (e0 <= eps && e1 <= eps && e2 <= eps);
}

bool HasMatchingUpTri(const std::unordered_map<uint64_t, std::vector<UpTri2D>> &upBuckets,
                      QrParticleMediumKind medium,
                      float cx,
                      float cy,
                      float meanZ)
{
    const int32_t baseBucket = int32_t(std::lround(double(meanZ) / 0.04));
    for (int32_t dz = -1; dz <= 1; dz++)
    {
        const auto it = upBuckets.find(MakeUndersideBucketKey(medium, baseBucket + dz));
        if (it == upBuckets.end())
        {
            continue;
        }
        for (const UpTri2D &ut : it->second)
        {
            if (std::abs(meanZ - ut.meanZ) <= 0.04f && PointInTri2D(cx, cy, ut))
            {
                return true;
            }
        }
    }
    return false;
}

void CompactWorkBatchVertices(WorkBatch &b, std::vector<TriIndices> &&keptTris)
{
    std::vector<int32_t> remap(b.verts.size(), -1);
    std::vector<QrVertex> newVerts;
    std::vector<Vec3> newWorldPos;
    std::vector<QuantKey> newWorldKeys;
    newVerts.reserve(b.verts.size());
    newWorldPos.reserve(b.worldPos.size());
    newWorldKeys.reserve(b.worldKeys.size());

    for (TriIndices &t : keptTris)
    {
        for (int k = 0; k < 3; k++)
        {
            const uint32_t oldIdx = t.v[k];
            if (remap[oldIdx] < 0)
            {
                remap[oldIdx] = static_cast<int32_t>(newVerts.size());
                newVerts.push_back(b.verts[oldIdx]);
                newWorldPos.push_back(b.worldPos[oldIdx]);
                newWorldKeys.push_back(b.worldKeys[oldIdx]);
            }
            t.v[k] = static_cast<uint32_t>(remap[oldIdx]);
        }
    }

    b.verts = std::move(newVerts);
    b.worldPos = std::move(newWorldPos);
    b.worldKeys = std::move(newWorldKeys);
    b.tris = std::move(keptTris);
}

void CollectUpwardTriangles(const std::vector<WorkBatch> &horizBatches,
                            const Vec3 &up,
                            const Vec3 &axisX,
                            const Vec3 &axisY,
                            std::unordered_map<uint64_t, std::vector<UpTri2D>> &upBuckets)
{
    for (const WorkBatch &b : horizBatches)
    {
        for (const TriIndices &t : b.tris)
        {
            const Vec3 &w0 = b.worldPos[t.v[0]];
            const Vec3 &w1 = b.worldPos[t.v[1]];
            const Vec3 &w2 = b.worldPos[t.v[2]];
            if (Dot(Cross(w1 - w0, w2 - w0), up) <= 0.0f)
            {
                continue;
            }
            UpTri2D ut = {};
            ut.ax = Dot(w0, axisX);
            ut.ay = Dot(w0, axisY);
            ut.bx = Dot(w1, axisX);
            ut.by = Dot(w1, axisY);
            ut.cx = Dot(w2, axisX);
            ut.cy = Dot(w2, axisY);
            ut.minX = std::min({ ut.ax, ut.bx, ut.cx });
            ut.maxX = std::max({ ut.ax, ut.bx, ut.cx });
            ut.minY = std::min({ ut.ay, ut.by, ut.cy });
            ut.maxY = std::max({ ut.ay, ut.by, ut.cy });
            ut.meanZ = (Dot(w0, up) + Dot(w1, up) + Dot(w2, up)) * (1.0f / 3.0f);
            const int32_t zBucket = int32_t(std::lround(double(ut.meanZ) / 0.04));
            upBuckets[MakeUndersideBucketKey(b.medium, zBucket)].push_back(ut);
        }
    }
}

void RemoveCoplanarUndersideTriangles(std::vector<WorkBatch> &horizBatches,
                                     const Vec3 &up,
                                     const Vec3 &axisX,
                                     const Vec3 &axisY)
{
    std::unordered_map<uint64_t, std::vector<UpTri2D>> upBuckets;
    CollectUpwardTriangles(horizBatches, up, axisX, axisY, upBuckets);
    if (upBuckets.empty())
    {
        return;
    }

    for (WorkBatch &b : horizBatches)
    {
        std::vector<TriIndices> keptTris;
        keptTris.reserve(b.tris.size());
        bool droppedAny = false;
        for (const TriIndices &t : b.tris)
        {
            const Vec3 &w0 = b.worldPos[t.v[0]];
            const Vec3 &w1 = b.worldPos[t.v[1]];
            const Vec3 &w2 = b.worldPos[t.v[2]];
            if (Dot(Cross(w1 - w0, w2 - w0), up) >= 0.0f)
            {
                keptTris.push_back(t);
                continue;
            }
            const Vec3 c = (w0 + w1 + w2) * (1.0f / 3.0f);
            if (HasMatchingUpTri(upBuckets, b.medium, Dot(c, axisX), Dot(c, axisY), Dot(c, up)))
            {
                droppedAny = true;
                continue;
            }
            keptTris.push_back(t);
        }
        if (droppedAny)
        {
            CompactWorkBatchVertices(b, std::move(keptTris));
        }
    }

    horizBatches.erase(
        std::remove_if(horizBatches.begin(), horizBatches.end(),
                       [](const WorkBatch &b) { return b.tris.empty(); }),
        horizBatches.end());
}

float ComputeAdaptiveTargetEdge(const std::vector<WorkBatch> &horizBatches)
{
    uint64_t estSubTris = 0u;
    uint64_t rawVerts = 0u;
    for (const WorkBatch &b : horizBatches)
    {
        rawVerts += b.verts.size();
        for (const TriIndices &t : b.tris)
        {
            const float e0 = Length(b.worldPos[t.v[1]] - b.worldPos[t.v[0]]);
            const float e1 = Length(b.worldPos[t.v[2]] - b.worldPos[t.v[1]]);
            const float e2 = Length(b.worldPos[t.v[0]] - b.worldPos[t.v[2]]);
            const float maxE = std::max(e0, std::max(e1, e2));
            const float ratio = std::max(maxE / LIQUID_WAVE_TARGET_EDGE_DEFAULT, 1.0f);
            const uint32_t levels = uint32_t(std::clamp(int(std::ceil(std::log2(ratio))), 0, 6));
            estSubTris += 1ull << (2u * levels);
        }
    }

    const uint64_t estVerts = rawVerts + (estSubTris * 6ull) / 10ull;
    if (estVerts <= LIQUID_WAVE_MAX_REST_VERTICES)
    {
        return LIQUID_WAVE_TARGET_EDGE_DEFAULT;
    }
    const float scale = std::sqrt(float(estVerts) / float(LIQUID_WAVE_MAX_REST_VERTICES));
    return std::clamp(LIQUID_WAVE_TARGET_EDGE_DEFAULT * scale,
                      LIQUID_WAVE_TARGET_EDGE_DEFAULT, LIQUID_WAVE_TARGET_EDGE_MAX);
}

using SplitEdgeSet = std::unordered_set<WorldEdgeKey, WorldEdgeKeyHash>;

void CollectRoundSplitEdges(const std::vector<WorkBatch> &horizBatches,
                            float targetEdge,
                            SplitEdgeSet &outEdges)
{
    outEdges.clear();
    const float threshSq = targetEdge * targetEdge;
    for (const WorkBatch &b : horizBatches)
    {
        for (const TriIndices &t : b.tris)
        {
            for (int e = 0; e < 3; e++)
            {
                const uint32_t i0 = t.v[e];
                const uint32_t i1 = t.v[(e + 1) % 3];
                const Vec3 d = b.worldPos[i1] - b.worldPos[i0];
                if (Dot(d, d) > threshSq && !(b.worldKeys[i0] == b.worldKeys[i1]))
                {
                    outEdges.insert(MakeWorldEdgeKey(b.worldKeys[i0], b.worldKeys[i1]));
                }
            }
        }
    }
}

uint32_t GetOrCreateMidVertex(WorkBatch &b,
                              uint32_t i0,
                              uint32_t i1,
                              std::unordered_map<LocalEdgeKey, uint32_t, LocalEdgeKeyHash> &midCache)
{
    const LocalEdgeKey key = MakeLocalEdgeKey(i0, i1);
    auto it = midCache.find(key);
    if (it != midCache.end())
    {
        return it->second;
    }

    const uint32_t newIdx = static_cast<uint32_t>(b.verts.size());
    b.verts.push_back(InterpolateVertex(b.verts[i0], b.verts[i1]));
    const Vec3 wp = (b.worldPos[i0] + b.worldPos[i1]) * 0.5f;
    b.worldPos.push_back(wp);
    b.worldKeys.push_back(MakeQuantKey(wp));
    midCache[key] = newIdx;
    return newIdx;
}

using MidVertexCache = std::unordered_map<LocalEdgeKey, uint32_t, LocalEdgeKeyHash>;

uint32_t ComputeSplitEdgeMask(const WorkBatch &b,
                              const TriIndices &t,
                              const SplitEdgeSet &splitEdges,
                              bool outSplit[3])
{
    uint32_t mask = 0u;
    for (int e = 0; e < 3; e++)
    {
        const QuantKey &ka = b.worldKeys[t.v[e]];
        const QuantKey &kb = b.worldKeys[t.v[(e + 1) % 3]];
        outSplit[e] = !(ka == kb) && (splitEdges.find(MakeWorldEdgeKey(ka, kb)) != splitEdges.end());
        if (outSplit[e])
        {
            mask |= (1u << uint32_t(e));
        }
    }
    return mask;
}

void EmitTwoSplitEdgesTriangle(WorkBatch &b,
                               const TriIndices &t,
                               const bool split[3],
                               MidVertexCache &midCache,
                               std::vector<TriIndices> &nextTris)
{
    // Rotate so the unsplit edge is (v2 -> v0)
    const int base = !split[2] ? 0 : (!split[0] ? 1 : 2);
    const uint32_t v0 = t.v[base];
    const uint32_t v1 = t.v[(base + 1) % 3];
    const uint32_t v2 = t.v[(base + 2) % 3];
    const uint32_t m0 = GetOrCreateMidVertex(b, v0, v1, midCache);
    const uint32_t m1 = GetOrCreateMidVertex(b, v1, v2, midCache);
    const Vec3 d0 = b.worldPos[v1] - b.worldPos[v0];
    const Vec3 d1 = b.worldPos[v2] - b.worldPos[v1];
    const float len0Sq = Dot(d0, d0);
    const float len1Sq = Dot(d1, d1);
    const float maxLenSq = std::max(len0Sq, len1Sq);
    const bool pickFirstDiag =
        (std::abs(len0Sq - len1Sq) > 1e-5f * maxLenSq)
            ? (len0Sq > len1Sq)
            : (MakeWorldEdgeKey(b.worldKeys[m0], b.worldKeys[v2]) <
               MakeWorldEdgeKey(b.worldKeys[v0], b.worldKeys[m1]));
    if (pickFirstDiag)
    {
        nextTris.push_back({ { v0, m0, v2 } });
        nextTris.push_back({ { m0, v1, m1 } });
        nextTris.push_back({ { m0, m1, v2 } });
    }
    else
    {
        nextTris.push_back({ { v0, m0, m1 } });
        nextTris.push_back({ { m0, v1, m1 } });
        nextTris.push_back({ { v0, m1, v2 } });
    }
}

void EmitSplitTriangle(WorkBatch &b,
                       const TriIndices &t,
                       const SplitEdgeSet &splitEdges,
                       MidVertexCache &midCache,
                       std::vector<TriIndices> &nextTris)
{
    bool split[3] = {};
    const uint32_t mask = ComputeSplitEdgeMask(b, t, splitEdges, split);
    if (mask == 0u)
    {
        nextTris.push_back(t);
        return;
    }

    if (mask == 7u)
    {
        const uint32_t m0 = GetOrCreateMidVertex(b, t.v[0], t.v[1], midCache);
        const uint32_t m1 = GetOrCreateMidVertex(b, t.v[1], t.v[2], midCache);
        const uint32_t m2 = GetOrCreateMidVertex(b, t.v[2], t.v[0], midCache);
        nextTris.push_back({ { t.v[0], m0, m2 } });
        nextTris.push_back({ { m0, t.v[1], m1 } });
        nextTris.push_back({ { m2, m1, t.v[2] } });
        nextTris.push_back({ { m0, m1, m2 } });
        return;
    }

    if (mask == 1u || mask == 2u || mask == 4u)
    {
        const int base = split[0] ? 0 : (split[1] ? 1 : 2);
        const uint32_t v0 = t.v[base];
        const uint32_t v1 = t.v[(base + 1) % 3];
        const uint32_t v2 = t.v[(base + 2) % 3];
        const uint32_t m0 = GetOrCreateMidVertex(b, v0, v1, midCache);
        nextTris.push_back({ { v0, m0, v2 } });
        nextTris.push_back({ { m0, v1, v2 } });
        return;
    }

    EmitTwoSplitEdgesTriangle(b, t, split, midCache, nextTris);
}

void ApplySubdivisionRound(WorkBatch &b, const SplitEdgeSet &splitEdges)
{
    std::unordered_map<LocalEdgeKey, uint32_t, LocalEdgeKeyHash> midCache;
    midCache.reserve(b.tris.size());
    std::vector<TriIndices> nextTris;
    nextTris.reserve(b.tris.size() * 4u);
    for (const TriIndices &t : b.tris)
    {
        EmitSplitTriangle(b, t, splitEdges, midCache, nextTris);
    }
    b.tris.swap(nextTris);
}

void SubdivideConformalRounds(ExtractedBatches &batches, float targetEdge)
{
    SplitEdgeSet splitEdges;
    for (uint32_t round = 0u; round < kMaxSubdivisionRounds; round++)
    {
        uint32_t totalHorizVerts = 0u;
        for (const WorkBatch &b : batches.horiz)
        {
            totalHorizVerts += static_cast<uint32_t>(b.verts.size());
        }
        if (totalHorizVerts >= LIQUID_WAVE_MAX_REST_VERTICES)
        {
            break;
        }

        CollectRoundSplitEdges(batches.horiz, targetEdge, splitEdges);
        if (splitEdges.empty())
        {
            break;
        }

        // Guard against overshooting kHardRestVertexCap on a single uniform round.
        if (totalHorizVerts > 0u && totalHorizVerts * 2u > kHardRestVertexCap && round > 0u)
        {
            break;
        }

        for (WorkBatch &b : batches.horiz)
        {
            ApplySubdivisionRound(b, splitEdges);
        }
        for (WorkBatch &b : batches.steep)
        {
            ApplySubdivisionRound(b, splitEdges);
        }
    }
}

struct PoolTriNode
{
    uint32_t batch = 0;
    uint32_t tri = 0;
    float height = 0.0f;
    QrParticleMediumKind medium = QR_PARTICLE_MEDIUM_AIR;
};

struct PoolAxisFrame
{
    Vec3 up;
    Vec3 axisX;
    Vec3 axisY;
};

using EdgeOwnerMap = std::unordered_map<WorldEdgeKey, std::vector<uint32_t>, WorldEdgeKeyHash>;

void BuildPoolTriGraph(std::vector<WorkBatch> &horizBatches,
                       const Vec3 &up,
                       std::vector<PoolTriNode> &nodes,
                       EdgeOwnerMap &edgeOwners)
{
    for (uint32_t bi = 0u; bi < horizBatches.size(); bi++)
    {
        WorkBatch &b = horizBatches[bi];
        b.triPoolIndex.assign(b.tris.size(), -1);
        for (uint32_t ti = 0u; ti < b.tris.size(); ti++)
        {
            const TriIndices &t = b.tris[ti];
            const Vec3 c = (b.worldPos[t.v[0]] + b.worldPos[t.v[1]] + b.worldPos[t.v[2]]) * (1.0f / 3.0f);
            const uint32_t nodeIdx = static_cast<uint32_t>(nodes.size());
            nodes.push_back({ bi, ti, Dot(c, up), b.medium });
            for (int e = 0; e < 3; e++)
            {
                const QuantKey &ka = b.worldKeys[t.v[e]];
                const QuantKey &kb = b.worldKeys[t.v[(e + 1) % 3]];
                if (!(ka == kb))
                {
                    edgeOwners[MakeWorldEdgeKey(ka, kb)].push_back(nodeIdx);
                }
            }
        }
    }
}

LiquidPoolSurface FloodFillSinglePool(uint32_t root,
                                      int32_t poolIndex,
                                      std::vector<WorkBatch> &horizBatches,
                                      const std::vector<PoolTriNode> &nodes,
                                      const EdgeOwnerMap &edgeOwners,
                                      const PoolAxisFrame &frame,
                                      std::vector<uint8_t> &visited)
{
    std::queue<uint32_t> q;
    visited[root] = 1u;
    q.push(root);

    LiquidPoolSurface pool;
    pool.minXY[0] = std::numeric_limits<float>::max();
    pool.minXY[1] = std::numeric_limits<float>::max();
    pool.maxXY[0] = -std::numeric_limits<float>::max();
    pool.maxXY[1] = -std::numeric_limits<float>::max();
    pool.medium = nodes[root].medium;
    GetMediumPhysicsDefaults(pool.medium, pool.waveSpeed, pool.damping, pool.maxAmplitude);

    double heightSum = 0.0;
    uint32_t count = 0u;

    while (!q.empty())
    {
        const uint32_t cur = q.front();
        q.pop();
        const PoolTriNode &tn = nodes[cur];
        WorkBatch &b = horizBatches[tn.batch];
        b.triPoolIndex[tn.tri] = poolIndex;
        heightSum += double(tn.height);
        count++;

        const TriIndices &tri = b.tris[tn.tri];
        for (int k = 0; k < 3; k++)
        {
            const Vec3 &wp = b.worldPos[tri.v[k]];
            const float x = Dot(wp, frame.axisX);
            const float y = Dot(wp, frame.axisY);
            pool.minXY[0] = std::min(pool.minXY[0], x);
            pool.minXY[1] = std::min(pool.minXY[1], y);
            pool.maxXY[0] = std::max(pool.maxXY[0], x);
            pool.maxXY[1] = std::max(pool.maxXY[1], y);
        }

        for (int e = 0; e < 3; e++)
        {
            const QuantKey &ka = b.worldKeys[tri.v[e]];
            const QuantKey &kb = b.worldKeys[tri.v[(e + 1) % 3]];
            if (ka == kb)
            {
                continue;
            }
            const auto it = edgeOwners.find(MakeWorldEdgeKey(ka, kb));
            if (it == edgeOwners.end())
            {
                continue;
            }
            for (uint32_t nb : it->second)
            {
                if (visited[nb] == 0u && nodes[nb].medium == pool.medium &&
                    std::abs(nodes[nb].height - tn.height) <= 0.25f)
                {
                    visited[nb] = 1u;
                    q.push(nb);
                }
            }
        }
    }

    pool.planeHeight = (count > 0u) ? float(heightSum / double(count)) : 0.0f;
    pool.zBucket = int32_t(std::lround(double(pool.planeHeight) / double(LIQUID_WAVE_Z_QUANT_METERS)));
    return pool;
}

std::vector<int32_t> BuildBatchVertexPoolMap(const WorkBatch &b)
{
    std::vector<int32_t> vertPool(b.verts.size(), -1);
    for (size_t ti = 0u; ti < b.tris.size(); ti++)
    {
        const int32_t pi = b.triPoolIndex[ti];
        if (pi < 0)
        {
            continue;
        }
        for (int k = 0; k < 3; k++)
        {
            if (vertPool[b.tris[ti].v[k]] < 0)
            {
                vertPool[b.tris[ti].v[k]] = pi;
            }
        }
    }
    return vertPool;
}

int32_t FindCoarseTriPoolIndex(const WorkBatch &b,
                               const TriIndices &ct,
                               const std::vector<int32_t> &vertPool,
                               const Vec3 &up,
                               const std::vector<LiquidPoolSurface> &pools)
{
    const Vec3 &w0 = b.worldPos[ct.v[0]];
    const Vec3 &w1 = b.worldPos[ct.v[1]];
    const Vec3 &w2 = b.worldPos[ct.v[2]];
    const float meanH = Dot((w0 + w1 + w2) * (1.0f / 3.0f), up);

    for (int k = 0; k < 3; k++)
    {
        if (ct.v[k] < vertPool.size() && vertPool[ct.v[k]] >= 0)
        {
            const int32_t cand = vertPool[ct.v[k]];
            if (size_t(cand) < pools.size() &&
                std::abs(meanH - pools[size_t(cand)].planeHeight) <= 0.30f)
            {
                return cand;
            }
        }
    }
    return -1;
}

void PopulatePoolsCoarseTris2D(const std::vector<WorkBatch> &horizBatches,
                               const std::vector<std::vector<TriIndices>> &coarseHorizTris,
                               const PoolAxisFrame &frame,
                               std::vector<LiquidPoolSurface> &outPools)
{
    for (size_t bi = 0u; bi < horizBatches.size() && bi < coarseHorizTris.size(); bi++)
    {
        const WorkBatch &b = horizBatches[bi];
        const std::vector<int32_t> vertPool = BuildBatchVertexPoolMap(b);
        for (const TriIndices &ct : coarseHorizTris[bi])
        {
            if (ct.v[0] >= b.worldPos.size() || ct.v[1] >= b.worldPos.size() || ct.v[2] >= b.worldPos.size())
            {
                continue;
            }
            const int32_t pi = FindCoarseTriPoolIndex(b, ct, vertPool, frame.up, outPools);
            if (pi < 0 || size_t(pi) >= outPools.size())
            {
                continue;
            }

            const Vec3 &w0 = b.worldPos[ct.v[0]];
            const Vec3 &w1 = b.worldPos[ct.v[1]];
            const Vec3 &w2 = b.worldPos[ct.v[2]];
            LiquidPoolTri2D t2 = {};
            t2.ax = Dot(w0, frame.axisX);
            t2.ay = Dot(w0, frame.axisY);
            t2.bx = Dot(w1, frame.axisX);
            t2.by = Dot(w1, frame.axisY);
            t2.cx = Dot(w2, frame.axisX);
            t2.cy = Dot(w2, frame.axisY);
            t2.minX = std::min({ t2.ax, t2.bx, t2.cx });
            t2.maxX = std::max({ t2.ax, t2.bx, t2.cx });
            t2.minY = std::min({ t2.ay, t2.by, t2.cy });
            t2.maxY = std::max({ t2.ay, t2.by, t2.cy });
            outPools[size_t(pi)].tris2D.push_back(t2);
        }
    }
}

void ClusterPools(std::vector<WorkBatch> &horizBatches,
                  const std::vector<std::vector<TriIndices>> &coarseHorizTris,
                  const Vec3 &up,
                  const Vec3 &axisX,
                  const Vec3 &axisY,
                  std::vector<LiquidPoolSurface> &outPools)
{
    std::vector<PoolTriNode> nodes;
    EdgeOwnerMap edgeOwners;
    BuildPoolTriGraph(horizBatches, up, nodes, edgeOwners);

    const PoolAxisFrame frame = { up, axisX, axisY };
    std::vector<uint8_t> visited(nodes.size(), 0u);
    for (uint32_t root = 0u; root < nodes.size(); root++)
    {
        if (visited[root] != 0u)
        {
            continue;
        }
        const int32_t poolIndex = static_cast<int32_t>(outPools.size());
        outPools.push_back(FloodFillSinglePool(
            root, poolIndex, horizBatches, nodes, edgeOwners, frame, visited));
    }

    PopulatePoolsCoarseTris2D(horizBatches, coarseHorizTris, frame, outPools);
}

struct QuantNormalKey
{
    QuantKey pos;
    int8_t upSign = 1;

    bool operator==(const QuantNormalKey &o) const
    {
        return pos == o.pos && upSign == o.upSign;
    }
};

struct QuantNormalKeyHash
{
    size_t operator()(const QuantNormalKey &k) const
    {
        return QuantKeyHash{}(k.pos) ^ (uint64_t(uint8_t(k.upSign)) * 0x9E3779B97F4A7C15ull);
    }
};

struct GraphEdge
{
    QuantKey to;
    float dist = 0.0f;
};

struct EdgeSideCounts
{
    uint32_t up = 0u;
    uint32_t down = 0u;
};

using EdgeSideMap = std::unordered_map<WorldEdgeKey, EdgeSideCounts, WorldEdgeKeyHash>;
using EdgePosMap = std::unordered_map<WorldEdgeKey, std::pair<Vec3, Vec3>, WorldEdgeKeyHash>;
using ShoreAdjMap = std::unordered_map<QuantKey, std::vector<GraphEdge>, QuantKeyHash>;

void AccumulateHorizEdgesAndNormals(const std::vector<WorkBatch> &horizBatches,
                                    const Vec3 &up,
                                    EdgeSideMap &horizEdgeCount,
                                    EdgePosMap &edgePositions,
                                    std::unordered_map<QuantNormalKey, Vec3, QuantNormalKeyHash> &outSmoothNormals)
{
    for (const WorkBatch &b : horizBatches)
    {
        for (const TriIndices &t : b.tris)
        {
            const Vec3 &w0 = b.worldPos[t.v[0]];
            const Vec3 &w1 = b.worldPos[t.v[1]];
            const Vec3 &w2 = b.worldPos[t.v[2]];
            const Vec3 areaN = Cross(w1 - w0, w2 - w0);
            const int8_t sign = (Dot(areaN, up) >= 0.0f) ? 1 : -1;
            for (int k = 0; k < 3; k++)
            {
                const QuantNormalKey nk = { b.worldKeys[t.v[k]], sign };
                outSmoothNormals[nk] = outSmoothNormals[nk] + areaN;

                const QuantKey &ka = b.worldKeys[t.v[k]];
                const QuantKey &kb = b.worldKeys[t.v[(k + 1) % 3]];
                if (ka == kb)
                {
                    continue;
                }
                const WorldEdgeKey ek = MakeWorldEdgeKey(ka, kb);
                EdgeSideCounts &counts = horizEdgeCount[ek];
                if (sign > 0)
                {
                    counts.up++;
                }
                else
                {
                    counts.down++;
                }
                edgePositions[ek] = { b.worldPos[t.v[k]], b.worldPos[t.v[(k + 1) % 3]] };
            }
        }
    }
}

void CollectSteepBoundaryEdges(const std::vector<WorkBatch> &steepBatches, SplitEdgeSet &steepEdges)
{
    for (const WorkBatch &b : steepBatches)
    {
        for (const TriIndices &t : b.tris)
        {
            for (int e = 0; e < 3; e++)
            {
                const QuantKey &ka = b.worldKeys[t.v[e]];
                const QuantKey &kb = b.worldKeys[t.v[(e + 1) % 3]];
                if (!(ka == kb))
                {
                    steepEdges.insert(MakeWorldEdgeKey(ka, kb));
                }
            }
        }
    }
}

void RunShoreDistanceDijkstra(const ShoreAdjMap &adj,
                              const std::vector<QuantKey> &boundarySeeds,
                              std::unordered_map<QuantKey, float, QuantKeyHash> &outShoreDist)
{
    using HeapEntry = std::pair<float, QuantKey>;
    struct HeapCompare
    {
        bool operator()(const HeapEntry &a, const HeapEntry &b) const { return a.first > b.first; }
    };
    std::priority_queue<HeapEntry, std::vector<HeapEntry>, HeapCompare> pq;

    for (const QuantKey &seed : boundarySeeds)
    {
        if (outShoreDist.try_emplace(seed, 0.0f).second)
        {
            pq.push({ 0.0f, seed });
        }
    }

    while (!pq.empty())
    {
        const auto [d, cur] = pq.top();
        pq.pop();
        if (d > outShoreDist[cur] + 1e-6f || d >= LIQUID_WAVE_SHORE_FADE_METERS)
        {
            continue;
        }
        const auto it = adj.find(cur);
        if (it == adj.end())
        {
            continue;
        }
        for (const GraphEdge &ge : it->second)
        {
            const float nd = d + ge.dist;
            if (nd >= LIQUID_WAVE_SHORE_FADE_METERS)
            {
                continue;
            }
            auto dstIt = outShoreDist.find(ge.to);
            if (dstIt == outShoreDist.end())
            {
                outShoreDist.emplace(ge.to, nd);
                pq.push({ nd, ge.to });
            }
            else if (nd < dstIt->second)
            {
                dstIt->second = nd;
                pq.push({ nd, ge.to });
            }
        }
    }
}

void ComputeShoreAndNormals(const ExtractedBatches &batches,
                            const Vec3 &up,
                            std::unordered_map<QuantKey, float, QuantKeyHash> &outShoreDist,
                            std::unordered_map<QuantNormalKey, Vec3, QuantNormalKeyHash> &outSmoothNormals)
{
    EdgeSideMap horizEdgeCount;
    EdgePosMap edgePositions;
    AccumulateHorizEdgesAndNormals(batches.horiz, up, horizEdgeCount, edgePositions, outSmoothNormals);

    SplitEdgeSet steepEdges;
    CollectSteepBoundaryEdges(batches.steep, steepEdges);

    ShoreAdjMap adj;
    std::vector<QuantKey> boundarySeeds;
    for (const auto &[ek, counts] : horizEdgeCount)
    {
        const auto &pts = edgePositions[ek];
        const float d = Length(pts.second - pts.first);
        adj[ek.a].push_back({ ek.b, d });
        adj[ek.b].push_back({ ek.a, d });
        if (counts.up == 1u || counts.down == 1u || steepEdges.find(ek) != steepEdges.end())
        {
            boundarySeeds.push_back(ek.a);
            boundarySeeds.push_back(ek.b);
        }
    }

    RunShoreDistanceDijkstra(adj, boundarySeeds, outShoreDist);

    for (auto &[nk, n] : outSmoothNormals)
    {
        const Vec3 fallback = { up.x * float(nk.upSign), up.y * float(nk.upSign), up.z * float(nk.upSign) };
        n = SafeNormalize(n, fallback);
    }
}

void FinalizeWorkBatchUpload(const WorkBatch &src, bool isWaveSurface, LiquidWaveBuildResult &out)
{
    QueuedStaticLiquidUpload upload;
    upload.sourceUniqueID = src.sourceUniqueID != 0 ? src.sourceUniqueID : src.info.uniqueID;
    upload.info = src.info;
    if (isWaveSurface)
    {
        upload.info.flags &= ~uint32_t(QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT |
                                       QR_GEOMETRY_UPLOAD_GENERATE_INVERTED_NORMALS_BIT |
                                       QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT);
    }
    upload.vertices = src.verts;
    upload.indices.reserve(src.tris.size() * 3u);
    for (const TriIndices &t : src.tris)
    {
        upload.indices.push_back(t.v[0]);
        upload.indices.push_back(t.v[1]);
        upload.indices.push_back(t.v[2]);
    }
    upload.hasLocalBounds = src.hasLocalBounds;
    upload.localMin = src.localMin;
    upload.localMax = src.localMax;
    upload.medium = src.medium;
    upload.RefreshPointers();

    out.outputs.push_back(std::move(upload));
    out.outputIsWaveSurface.push_back(isWaveSurface);
}

void AppendHorizontalRestVertices(WorkBatch &b,
                                  const Vec3 &up,
                                  const std::unordered_map<QuantKey, float, QuantKeyHash> &shoreDist,
                                  const std::unordered_map<QuantNormalKey, Vec3, QuantNormalKeyHash> &smoothNormals,
                                  LiquidWaveBuildResult &out)
{
    std::vector<int32_t> vertPool(b.verts.size(), -1);
    std::vector<int8_t> vertUpSign(b.verts.size(), 1);
    for (uint32_t ti = 0u; ti < b.tris.size(); ti++)
    {
        const TriIndices &t = b.tris[ti];
        const Vec3 areaN = Cross(b.worldPos[t.v[1]] - b.worldPos[t.v[0]], b.worldPos[t.v[2]] - b.worldPos[t.v[0]]);
        const int8_t sign = (Dot(areaN, up) >= 0.0f) ? 1 : -1;
        const int32_t pi = b.triPoolIndex[ti];
        for (int k = 0; k < 3; k++)
        {
            if (vertPool[t.v[k]] < 0)
            {
                vertPool[t.v[k]] = pi;
                vertUpSign[t.v[k]] = sign;
            }
        }
    }

    const uint32_t transformIndex = static_cast<uint32_t>(out.transforms.size());
    out.transforms.push_back(b.transform);

    const uint32_t restOffset = static_cast<uint32_t>(out.restVertices.size());
    for (uint32_t vi = 0u; vi < b.verts.size(); vi++)
    {
        const QuantKey &qk = b.worldKeys[vi];
        const auto sdIt = shoreDist.find(qk);
        const float dist = (sdIt != shoreDist.end()) ? sdIt->second : LIQUID_WAVE_SHORE_FADE_METERS;
        const float s = std::clamp(dist / LIQUID_WAVE_SHORE_FADE_METERS, 0.0f, 1.0f);
        const float shoreWeight = s * s * (3.0f - 2.0f * s);

        const int8_t sign = vertUpSign[vi];
        const Vec3 fallbackN = { up.x * float(sign), up.y * float(sign), up.z * float(sign) };
        const auto nIt = smoothNormals.find({ qk, sign });
        const Vec3 worldN = (nIt != smoothNormals.end()) ? nIt->second : fallbackN;
        const Vec3 localN = SafeNormalize(
            TransformDirTransposeRowMajor(b.transform.model3x3, worldN),
            { b.verts[vi].normal[0], b.verts[vi].normal[1], b.verts[vi].normal[2] });
        b.verts[vi].normal[0] = localN.x;
        b.verts[vi].normal[1] = localN.y;
        b.verts[vi].normal[2] = localN.z;

        const int32_t poolIdx = vertPool[vi];
        int32_t zBucket = 0;
        float maxAmp = 0.0f;
        if (poolIdx >= 0 && uint32_t(poolIdx) < out.pools.size())
        {
            zBucket = out.pools[poolIdx].zBucket;
            maxAmp = out.pools[poolIdx].maxAmplitude;
        }
        else
        {
            float unusedSpd = 0.0f;
            float unusedDamp = 0.0f;
            GetMediumPhysicsDefaults(b.medium, unusedSpd, unusedDamp, maxAmp);
            zBucket = int32_t(std::lround(double(Dot(b.worldPos[vi], up)) / double(LIQUID_WAVE_Z_QUANT_METERS)));
        }

        ShLiquidWaveRestVertex rv = {};
        rv.worldRestPosAndShore[0] = b.worldPos[vi].x;
        rv.worldRestPosAndShore[1] = b.worldPos[vi].y;
        rv.worldRestPosAndShore[2] = b.worldPos[vi].z;
        rv.worldRestPosAndShore[3] = shoreWeight;
        rv.worldRestNormalAndMaxAmp[0] = worldN.x;
        rv.worldRestNormalAndMaxAmp[1] = worldN.y;
        rv.worldRestNormalAndMaxAmp[2] = worldN.z;
        rv.worldRestNormalAndMaxAmp[3] = maxAmp;
        rv.transformIndex = transformIndex;
        rv.packedPoolAndMedium = PackLiquidPoolAndMedium(zBucket, b.medium);
        out.restVertices.push_back(rv);
    }

    LiquidWaveBatchMeta meta;
    meta.uniqueID = b.info.uniqueID;
    meta.restVertexOffset = restOffset;
    meta.restVertexCount = static_cast<uint32_t>(b.verts.size());
    meta.medium = b.medium;
    out.batches.push_back(meta);
}

} // namespace

void BuildLiquidWaveBasis(const float sceneUp[3], float outAxisX[3], float outAxisY[3])
{
    const Vec3 up = SafeNormalize({ sceneUp[0], sceneUp[1], sceneUp[2] }, { 0.0f, 0.0f, 1.0f });
    const bool useZRef = std::abs(up.z) < 0.9f;
    const Vec3 ref = { 0.0f, useZRef ? 0.0f : 1.0f, useZRef ? 1.0f : 0.0f };
    const Vec3 ax = SafeNormalize(Cross(ref, up), { 1.0f, 0.0f, 0.0f });
    const Vec3 ay = SafeNormalize(Cross(up, ax), { 0.0f, 1.0f, 0.0f });
    outAxisX[0] = ax.x;
    outAxisX[1] = ax.y;
    outAxisX[2] = ax.z;
    outAxisY[0] = ay.x;
    outAxisY[1] = ay.y;
    outAxisY[2] = ay.z;
}

QrParticleMediumKind ClassifyStaticLiquidGeometry(const QrGeometryUploadInfo &info)
{
    if (info.geomType != QR_GEOMETRY_TYPE_STATIC ||
        info.vertexCount == 0u ||
        info.pVertices == nullptr ||
        info.visibilityType == QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON ||
        info.visibilityType == QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON_VIEWER ||
        info.visibilityType == QR_GEOMETRY_VISIBILITY_TYPE_SKY ||
        info.passThroughType == QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT ||
        info.passThroughType == QR_GEOMETRY_PASS_THROUGH_TYPE_PORTAL ||
        info.passThroughType == QR_GEOMETRY_PASS_THROUGH_TYPE_MIRROR)
    {
        return QR_PARTICLE_MEDIUM_AIR;
    }

    if (info.passThroughType == QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_ONLY_REFLECT ||
        info.passThroughType == QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT)
    {
        return QR_PARTICLE_MEDIUM_WATER;
    }

    if (info.passThroughType == QR_GEOMETRY_PASS_THROUGH_TYPE_ACID_REFLECT_REFRACT)
    {
        return QR_PARTICLE_MEDIUM_SLIME;
    }

    if ((info.flags & QR_GEOMETRY_UPLOAD_TURB_WARP_BIT) != 0u)
    {
        return QR_PARTICLE_MEDIUM_LAVA;
    }

    return QR_PARTICLE_MEDIUM_AIR;
}

uint32_t PackLiquidPoolAndMedium(int32_t zBucket, QrParticleMediumKind medium)
{
    const int32_t clampedZ = std::clamp(zBucket, -32768, 32767);
    const uint32_t biasedZ = static_cast<uint32_t>(clampedZ + 32768) & 0xFFFFu;
    const uint32_t medBits = (static_cast<uint32_t>(medium) & 0xFu) << 16u;
    return biasedZ | medBits;
}

LiquidWaveBuildResult BuildSubdividedLiquidStaticMeshes(const std::vector<QueuedStaticLiquidUpload> &inputs,
                                                        const float sceneUp[3])
{
    LiquidWaveBuildResult out;
    const Vec3 up = SafeNormalize({ sceneUp[0], sceneUp[1], sceneUp[2] }, { 0.0f, 0.0f, 1.0f });
    out.sceneUp[0] = up.x;
    out.sceneUp[1] = up.y;
    out.sceneUp[2] = up.z;

    if (inputs.empty())
    {
        return out;
    }

    float rawAx[3] = {};
    float rawAy[3] = {};
    BuildLiquidWaveBasis(out.sceneUp, rawAx, rawAy);
    const Vec3 axisX = { rawAx[0], rawAx[1], rawAx[2] };
    const Vec3 axisY = { rawAy[0], rawAy[1], rawAy[2] };

    ExtractedBatches batches = SplitInputUploads(inputs, up);
    RemoveCoplanarUndersideTriangles(batches.horiz, up, axisX, axisY);
    if (!batches.horiz.empty())
    {
        std::vector<std::vector<TriIndices>> coarseHorizTris;
        coarseHorizTris.reserve(batches.horiz.size());
        for (const WorkBatch &b : batches.horiz)
        {
            coarseHorizTris.push_back(b.tris);
        }

        const float targetEdge = ComputeAdaptiveTargetEdge(batches.horiz);
        SubdivideConformalRounds(batches, targetEdge);
        ClusterPools(batches.horiz, coarseHorizTris, up, axisX, axisY, out.pools);

        std::unordered_map<QuantKey, float, QuantKeyHash> shoreDist;
        std::unordered_map<QuantNormalKey, Vec3, QuantNormalKeyHash> smoothNormals;
        ComputeShoreAndNormals(batches, up, shoreDist, smoothNormals);

        for (WorkBatch &b : batches.horiz)
        {
            AppendHorizontalRestVertices(b, up, shoreDist, smoothNormals, out);
            FinalizeWorkBatchUpload(b, true, out);
        }
    }

    for (WorkBatch &b : batches.steep)
    {
        FinalizeWorkBatchUpload(b, false, out);
    }

    return out;
}

namespace
{

bool PointInPoolTri2D(float px, float py, const LiquidPoolTri2D &t)
{
    if (px < t.minX - 1e-4f || px > t.maxX + 1e-4f || py < t.minY - 1e-4f || py > t.maxY + 1e-4f)
    {
        return false;
    }
    const float e0 = (t.bx - t.ax) * (py - t.ay) - (t.by - t.ay) * (px - t.ax);
    const float e1 = (t.cx - t.bx) * (py - t.by) - (t.cy - t.by) * (px - t.bx);
    const float e2 = (t.ax - t.cx) * (py - t.cy) - (t.ay - t.cy) * (px - t.cx);
    const float area2 = std::abs((t.bx - t.ax) * (t.cy - t.ay) - (t.by - t.ay) * (t.cx - t.ax));
    const float eps = std::max(area2 * 0.005f, 1e-5f);
    return (e0 >= -eps && e1 >= -eps && e2 >= -eps) || (e0 <= eps && e1 <= eps && e2 <= eps);
}

bool PointInPool2D(float px, float py, const LiquidPoolSurface &pool)
{
    if (px < pool.minXY[0] || px > pool.maxXY[0] ||
        py < pool.minXY[1] || py > pool.maxXY[1])
    {
        return false;
    }
    if (pool.tris2D.empty())
    {
        return true;
    }
    for (const LiquidPoolTri2D &t : pool.tris2D)
    {
        if (PointInPoolTri2D(px, py, t))
        {
            return true;
        }
    }
    return false;
}

struct WakeAxisFrame
{
    Vec3 up;
    Vec3 axisX;
    Vec3 axisY;
};

struct WakeProbeEnv
{
    const std::vector<LiquidPoolSurface> *pools = nullptr;
    WakeAxisFrame frame;
    size_t maxImpulses = 0u;
    std::vector<LiquidAutoSplashEvent> *autoSplashes = nullptr;
    size_t maxAutoSplashes = 0u;
};

struct WakeProbeMotion
{
    Vec3 curCenter;
    float radiusFootprint = 0.0f;
    float zMin = 0.0f;
    float zMax = 0.0f;
    float prevZMin = 0.0f;
    float curCenterH = 0.0f;
    float prevCenterH = 0.0f;
    float equivSize = 0.0f;
    Vec3 vel;
    bool hasPrev = false;
    bool isCamera = false;
    bool allowAutoSplash = false;
};

struct MoverExtent
{
    Vec3 center;
    float radius = 0.0f;
    float zMin = 0.0f;
    float zMax = 0.0f;
    float volume = 0.0f;
};

QrLiquidWaveImpulseInfo BuildPlungeRingImpulse(const Vec3 &surfacePos,
                                               const Vec3 &vel,
                                               float vz,
                                               float radiusFootprint,
                                               float equivSize,
                                               QrParticleMediumKind medium)
{
    const bool isLava = (medium == QR_PARTICLE_MEDIUM_LAVA);
    const float sizeBoost = std::clamp(equivSize / 0.72f, 0.45f, 2.00f);
    QrLiquidWaveImpulseInfo ring = {};
    ring.position = { { surfacePos.x, surfacePos.y, surfacePos.z } };
    ring.velocity = { { vel.x, vel.y, vel.z } };
    ring.radius = isLava
        ? std::clamp(radiusFootprint * 1.45f, 0.52f, 1.65f)
        : std::clamp(radiusFootprint * 1.15f, 0.25f, 1.30f);
    ring.strength = isLava
        ? std::clamp((1.10f + 0.42f * std::min(-vz, 8.0f)) * sizeBoost, 0.95f, 3.40f)
        : std::clamp((0.45f + 0.22f * std::min(-vz, 8.0f)) * sizeBoost, 0.35f, 2.50f);
    ring.medium = medium;
    ring.flags = QR_LIQUID_WAVE_IMPULSE_RING_BIT;
    return ring;
}

QrLiquidWaveImpulseInfo BuildWadeWakeImpulse(const Vec3 &surfacePos,
                                             const Vec3 &horizVel,
                                             float horizSpeed,
                                             float radiusFootprint,
                                             QrParticleMediumKind medium)
{
    const bool isLava = (medium == QR_PARTICLE_MEDIUM_LAVA);
    QrLiquidWaveImpulseInfo wake = {};
    wake.position = { { surfacePos.x, surfacePos.y, surfacePos.z } };
    wake.velocity = { { horizVel.x, horizVel.y, horizVel.z } };
    wake.radius = isLava
        ? std::clamp(radiusFootprint * 1.25f, 0.46f, 1.45f)
        : std::clamp(radiusFootprint * 0.95f, 0.22f, 1.10f);
    wake.strength = isLava
        ? std::clamp(0.20f * horizSpeed * std::clamp(radiusFootprint / 0.35f, 0.85f, 1.7f),
                     0.16f, 1.80f)
        : std::clamp(0.08f * horizSpeed * std::clamp(radiusFootprint / 0.35f, 0.7f, 1.6f),
                     0.06f, 0.95f);
    wake.medium = medium;
    wake.flags = QR_LIQUID_WAVE_IMPULSE_WAKE_BIT;
    return wake;
}

struct WakeKinematics
{
    float cx = 0.0f;
    float cy = 0.0f;
    float vz = 0.0f;
    Vec3 horizVel;
    float horizSpeed = 0.0f;
};

bool IsProbeTouchingPool(const LiquidPoolSurface &pool,
                         const WakeProbeMotion &probe,
                         const WakeKinematics &kin,
                         bool &outSpansSurface,
                         bool &outCrossedDown)
{
    if (!PointInPool2D(kin.cx, kin.cy, pool))
    {
        return false;
    }
    const float plane = pool.planeHeight;
    outSpansSurface = (probe.zMin <= plane - 0.02f) && (probe.zMax >= plane + 0.02f);
    const bool zMinCrossed = (probe.prevZMin > plane) && (probe.zMin <= plane);
    const bool centerCrossed = !probe.isCamera && (probe.prevCenterH > plane) && (probe.curCenterH <= plane);
    outCrossedDown = probe.hasPrev && (zMinCrossed || centerCrossed);
    return outSpansSurface || outCrossedDown;
}

LiquidAutoSplashEvent BuildAutoSplashEvent(const Vec3 &surfacePos,
                                           const Vec3 &up,
                                           const WakeProbeMotion &probe,
                                           const WakeKinematics &kin,
                                           QrParticleMediumKind medium)
{
    constexpr float kRefLinearSizeMeters = 0.48f;
    const float equiv = std::max(probe.equivSize, 0.05f);
    const float impactSpeed = std::max(-kin.vz, Length(probe.vel) * 0.65f);

    LiquidAutoSplashEvent ev = {};
    ev.position[0] = surfacePos.x;
    ev.position[1] = surfacePos.y;
    ev.position[2] = surfacePos.z;
    ev.normal[0] = up.x;
    ev.normal[1] = up.y;
    ev.normal[2] = up.z;
    ev.velocity[0] = probe.vel.x;
    ev.velocity[1] = probe.vel.y;
    ev.velocity[2] = probe.vel.z;
    ev.sizeScale = std::clamp(equiv / kRefLinearSizeMeters, 0.25f, 3.60f);
    ev.impactEnergy = std::clamp(impactSpeed / 4.2f, 0.50f, 2.20f);
    ev.medium = medium;
    return ev;
}

bool IsSplashableMedium(QrParticleMediumKind medium)
{
    return medium == QR_PARTICLE_MEDIUM_WATER ||
           medium == QR_PARTICLE_MEDIUM_SLIME ||
           medium == QR_PARTICLE_MEDIUM_LAVA;
}

bool ShouldEmitAutoSplash(const LiquidPoolSurface &pool,
                          const WakeProbeEnv &env,
                          const WakeProbeMotion &probe,
                          const WakeKinematics &kin,
                          bool crossedDown)
{
    return crossedDown && kin.vz < -0.45f && !probe.isCamera && probe.allowAutoSplash &&
           env.autoSplashes != nullptr && env.autoSplashes->size() < env.maxAutoSplashes &&
           IsSplashableMedium(pool.medium);
}

bool ShouldEmitPlungeRing(bool crossedDown, float vz, size_t impulseCount, size_t maxImpulses)
{
    return crossedDown && vz < -0.5f && impulseCount < maxImpulses;
}

bool ShouldEmitWadeWake(bool spansSurface, float horizSpeed, size_t impulseCount, size_t maxImpulses)
{
    return spansSurface && horizSpeed > 0.25f && impulseCount < maxImpulses;
}

void TryEmitPoolProbeImpulses(const LiquidPoolSurface &pool,
                              const WakeProbeEnv &env,
                              const WakeProbeMotion &probe,
                              const WakeKinematics &kin,
                              std::vector<QrLiquidWaveImpulseInfo> &outImpulses)
{
    bool spansSurface = false;
    bool crossedDown = false;
    if (!IsProbeTouchingPool(pool, probe, kin, spansSurface, crossedDown))
    {
        return;
    }

    const float planeDelta = pool.planeHeight - Dot(probe.curCenter, env.frame.up);
    const Vec3 surfacePos = probe.curCenter + env.frame.up * planeDelta;

    if (ShouldEmitPlungeRing(crossedDown, kin.vz, outImpulses.size(), env.maxImpulses))
    {
        outImpulses.push_back(BuildPlungeRingImpulse(
            surfacePos, probe.vel, kin.vz, probe.radiusFootprint, probe.equivSize, pool.medium));
    }

    if (ShouldEmitAutoSplash(pool, env, probe, kin, crossedDown))
    {
        env.autoSplashes->push_back(BuildAutoSplashEvent(
            surfacePos, env.frame.up, probe, kin, pool.medium));
    }

    if (ShouldEmitWadeWake(spansSurface, kin.horizSpeed, outImpulses.size(), env.maxImpulses))
    {
        outImpulses.push_back(BuildWadeWakeImpulse(
            surfacePos, kin.horizVel, kin.horizSpeed, probe.radiusFootprint, pool.medium));
    }
}

void EmitProbeImpulsesForPools(const WakeProbeEnv &env,
                               const WakeProbeMotion &probe,
                               std::vector<QrLiquidWaveImpulseInfo> &outImpulses)
{
    if (env.pools == nullptr)
    {
        return;
    }

    const bool impulseRoom = outImpulses.size() < env.maxImpulses;
    const bool splashRoom = env.autoSplashes != nullptr && env.autoSplashes->size() < env.maxAutoSplashes;
    if (!impulseRoom && !splashRoom)
    {
        return;
    }

    const float vz = Dot(probe.vel, env.frame.up);
    const Vec3 horizVel = probe.vel - env.frame.up * vz;
    const WakeKinematics kin = {
        Dot(probe.curCenter, env.frame.axisX),
        Dot(probe.curCenter, env.frame.axisY),
        vz,
        horizVel,
        Length(horizVel),
    };

    for (const LiquidPoolSurface &pool : *env.pools)
    {
        const bool stillNeedsImpulse = outImpulses.size() < env.maxImpulses;
        const bool stillNeedsSplash =
            env.autoSplashes != nullptr && env.autoSplashes->size() < env.maxAutoSplashes;
        if (!stillNeedsImpulse && !stillNeedsSplash)
        {
            break;
        }
        TryEmitPoolProbeImpulses(pool, env, probe, kin, outImpulses);
    }
}

MoverExtent ComputeMoverHorizontalExtent(const WakeAxisFrame &frame,
                                         const float pmin[3],
                                         const float pmax[3])
{
    MoverExtent ext;
    ext.center = { 0.5f * (pmin[0] + pmax[0]), 0.5f * (pmin[1] + pmax[1]), 0.5f * (pmin[2] + pmax[2]) };
    const Vec3 half = { 0.5f * (pmax[0] - pmin[0]), 0.5f * (pmax[1] - pmin[1]), 0.5f * (pmax[2] - pmin[2]) };
    const float hx = std::abs(half.x * frame.axisX.x) + std::abs(half.y * frame.axisX.y) + std::abs(half.z * frame.axisX.z);
    const float hy = std::abs(half.x * frame.axisY.x) + std::abs(half.y * frame.axisY.y) + std::abs(half.z * frame.axisY.z);
    const float hz = std::abs(half.x * frame.up.x) + std::abs(half.y * frame.up.y) + std::abs(half.z * frame.up.z);
    ext.radius = std::hypot(hx, hy);
    const float ch = Dot(ext.center, frame.up);
    ext.zMin = ch - hz;
    ext.zMax = ch + hz;
    const float sx = std::max(pmax[0] - pmin[0], 0.02f);
    const float sy = std::max(pmax[1] - pmin[1], 0.02f);
    const float sz = std::max(pmax[2] - pmin[2], 0.02f);
    ext.volume = sx * sy * sz;
    return ext;
}

void RecordCameraPrevPos(const LiquidWakeGenerateInput &in, LiquidWakeGenerateOutput &out)
{
    if (in.hasCameraPos && in.cameraPos != nullptr && out.cameraState != nullptr)
    {
        out.cameraState->prevPos[0] = in.cameraPos[0];
        out.cameraState->prevPos[1] = in.cameraPos[1];
        out.cameraState->prevPos[2] = in.cameraPos[2];
        out.cameraState->hasPrev = true;
    }
}

void EmitCameraWakeProbe(const WakeProbeEnv &probeEnv,
                         const LiquidWakeGenerateInput &in,
                         LiquidWakeGenerateOutput &out)
{
    if (!in.hasCameraPos || in.cameraPos == nullptr || out.cameraState == nullptr)
    {
        return;
    }

    const Vec3 cam = { in.cameraPos[0], in.cameraPos[1], in.cameraPos[2] };
    const float ch = Dot(cam, probeEnv.frame.up);

    if (out.cameraState->hasPrev)
    {
        const Vec3 prev = {
            out.cameraState->prevPos[0],
            out.cameraState->prevPos[1],
            out.cameraState->prevPos[2],
        };
        const Vec3 delta = cam - prev;
        if (Length(delta) <= 4.0f)
        {
            const float prevH = Dot(prev, probeEnv.frame.up);
            const WakeProbeMotion camProbe = {
                cam,
                0.42f,
                ch - 1.10f,
                ch + 0.15f,
                prevH - 1.10f,
                ch,
                prevH,
                0.85f,
                delta * (1.0f / in.dt),
                true,
                true,
                false,
            };
            EmitProbeImpulsesForPools(probeEnv, camProbe, *out.impulses);
        }
    }

    out.cameraState->prevPos[0] = cam.x;
    out.cameraState->prevPos[1] = cam.y;
    out.cameraState->prevPos[2] = cam.z;
    out.cameraState->hasPrev = true;
}

bool BuildMoverWakeProbe(const WakeAxisFrame &frame,
                         const LiquidWakeMoverBounds &m,
                         float invDt,
                         WakeProbeMotion &outProbe)
{
    if (!m.hasPrev)
    {
        return false;
    }

    const MoverExtent curExt = ComputeMoverHorizontalExtent(frame, m.min, m.max);
    if (curExt.radius <= 0.01f || curExt.radius > 8.0f || (curExt.zMax - curExt.zMin) > 8.0f)
    {
        return false;
    }

    const MoverExtent prevExt = ComputeMoverHorizontalExtent(frame, m.prevMin, m.prevMax);
    const Vec3 delta = curExt.center - prevExt.center;
    if (Length(delta) > 4.0f)
    {
        return false;
    }

    outProbe = {
        curExt.center,
        std::clamp(curExt.radius * 0.7f, 0.22f, 1.15f),
        curExt.zMin,
        curExt.zMax,
        prevExt.zMin,
        Dot(curExt.center, frame.up),
        Dot(prevExt.center, frame.up),
        std::cbrt(curExt.volume),
        delta * invDt,
        true,
        false,
        m.allowAutoSplash,
    };
    return true;
}

bool HasWakeOutputCapacity(const LiquidWakeGenerateOutput &out)
{
    return out.impulses->size() < out.maxImpulses ||
           (out.autoSplashes != nullptr && out.autoSplashes->size() < out.maxAutoSplashes);
}

} // namespace

void GenerateAutomaticLiquidWake(const LiquidWakeGenerateInput &in,
                                 LiquidWakeGenerateOutput &out)
{
    if (in.pools == nullptr || in.pools->empty() || out.impulses == nullptr)
    {
        return;
    }

    if (in.dt <= 1e-5f)
    {
        RecordCameraPrevPos(in, out);
        return;
    }

    const float defaultUp[3] = { 0.0f, 0.0f, 1.0f };
    const float *upSrc = (in.sceneUp != nullptr) ? in.sceneUp : defaultUp;
    const Vec3 up = SafeNormalize({ upSrc[0], upSrc[1], upSrc[2] }, { 0.0f, 0.0f, 1.0f });
    float rawAx[3] = {};
    float rawAy[3] = {};
    BuildLiquidWaveBasis(upSrc, rawAx, rawAy);
    const WakeAxisFrame frame = {
        up,
        { rawAx[0], rawAx[1], rawAx[2] },
        { rawAy[0], rawAy[1], rawAy[2] },
    };
    const WakeProbeEnv probeEnv = {
        in.pools, frame, out.maxImpulses, out.autoSplashes, out.maxAutoSplashes,
    };

    EmitCameraWakeProbe(probeEnv, in, out);

    if (in.movers == nullptr)
    {
        return;
    }

    const float invDt = 1.0f / in.dt;
    for (const LiquidWakeMoverBounds &m : *in.movers)
    {
        if (!HasWakeOutputCapacity(out))
        {
            break;
        }
        WakeProbeMotion moverProbe = {};
        if (BuildMoverWakeProbe(frame, m, invDt, moverProbe))
        {
            EmitProbeImpulsesForPools(probeEnv, moverProbe, *out.impulses);
        }
    }
}

void GenerateAutomaticLiquidWakeImpulses(const std::vector<LiquidPoolSurface> &pools,
                                         const float sceneUp[3],
                                         const float cameraPos[3],
                                         bool hasCameraPos,
                                         const std::vector<LiquidWakeMoverBounds> &movers,
                                         float dt,
                                         LiquidWakeCameraState &ioCameraState,
                                         std::vector<QrLiquidWaveImpulseInfo> &outImpulses,
                                         size_t maxImpulses)
{
    const LiquidWakeGenerateInput in = {
        &pools, sceneUp, cameraPos, hasCameraPos, &movers, dt,
    };
    LiquidWakeGenerateOutput out = {};
    out.cameraState = &ioCameraState;
    out.impulses = &outImpulses;
    out.maxImpulses = maxImpulses;
    GenerateAutomaticLiquidWake(in, out);
}

} // namespace qray
