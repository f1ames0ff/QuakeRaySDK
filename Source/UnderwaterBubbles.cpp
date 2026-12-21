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

#include "UnderwaterBubbles.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace qray
{
namespace
{

constexpr uint32_t MAX_TRACKED_SMOKE_PUFFS = 256u;
constexpr uint32_t MAX_TRACKED_MOVERS = 128u;
constexpr uint32_t MAX_SMOKE_BURSTS_PER_FRAME = 32u;
constexpr uint32_t MAX_SMOKE_BUBBLES_PER_FRAME = 144u;
constexpr uint32_t MAX_MOVER_BURSTS_PER_FRAME = 24u;
constexpr uint32_t MAX_MOVER_BUBBLES_PER_FRAME = 72u;

struct MediumObb
{
    float invRows[3][4] = {};
    QrParticleMediumKind kind = QR_PARTICLE_MEDIUM_AIR;
    int32_t priority = 0;
};

struct BubbleBurstSpec
{
    float origin[3] = {};
    float direction[3] = { 0.0f, 0.0f, 1.0f };
    float originJitterRadius = 0.05f;
    float spawnHalfExtents[3] = {};
    float coneHalfAngleRad = 1.05f;
    float speedMin = 0.25f;
    float speedMax = 0.85f;
    float sizeMin = 0.022f;
    float sizeMax = 0.048f;
    float lifeMin = 0.65f;
    float lifeMax = 1.50f;
    float buoyancy = 0.55f;
    float gravityScale = -0.18f;
    uint32_t count = 1u;
    uint32_t cluster = 0u;
    QrParticleMediumKind medium = QR_PARTICLE_MEDIUM_WATER;
};

struct SmokePuffDedupeKey
{
    float pos[3] = {};
    float radius = 0.0f;
    float age01 = 0.0f;
    float seed = 0.0f;

    bool operator==(const SmokePuffDedupeKey &other) const
    {
        return pos[0] == other.pos[0] && pos[1] == other.pos[1] && pos[2] == other.pos[2] &&
               radius == other.radius && age01 == other.age01 && seed == other.seed;
    }
};

bool IsFinite3(const float v[3])
{
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

bool IsZeroTransform(const QrTransform &xform)
{
    for (int r = 0; r < 3; r++)
    {
        for (int c = 0; c < 4; c++)
        {
            if (xform.matrix[r][c] != 0.0f)
            {
                return false;
            }
        }
    }
    return true;
}

bool BuildMediumObb(const QrMediumVolume &vol, MediumObb &out)
{
    const auto &m = vol.worldFromLocal.matrix;
    const float c00 = m[1][1] * m[2][2] - m[1][2] * m[2][1];
    const float c01 = -(m[1][0] * m[2][2] - m[1][2] * m[2][0]);
    const float c02 = m[1][0] * m[2][1] - m[1][1] * m[2][0];
    const float det = m[0][0] * c00 + m[0][1] * c01 + m[0][2] * c02;
    if (!std::isfinite(det) || std::fabs(det) < 1e-8f)
    {
        return false;
    }

    const float invDet = 1.0f / det;
    const float adj[3][3] = {
        { c00, -(m[0][1] * m[2][2] - m[0][2] * m[2][1]), m[0][1] * m[1][2] - m[0][2] * m[1][1] },
        { c01, m[0][0] * m[2][2] - m[0][2] * m[2][0], -(m[0][0] * m[1][2] - m[0][2] * m[1][0]) },
        { c02, -(m[0][0] * m[2][1] - m[0][1] * m[2][0]), m[0][0] * m[1][1] - m[0][1] * m[1][0] },
    };
    const float tx = m[0][3];
    const float ty = m[1][3];
    const float tz = m[2][3];
    for (int r = 0; r < 3; r++)
    {
        out.invRows[r][0] = adj[r][0] * invDet;
        out.invRows[r][1] = adj[r][1] * invDet;
        out.invRows[r][2] = adj[r][2] * invDet;
        out.invRows[r][3] = -(out.invRows[r][0] * tx + out.invRows[r][1] * ty + out.invRows[r][2] * tz);
    }
    out.kind = vol.kind;
    out.priority = vol.priority;
    return true;
}

bool ContainsPoint(const MediumObb &obb, const float p[3])
{
    for (int r = 0; r < 3; r++)
    {
        const float l = obb.invRows[r][0] * p[0] +
                        obb.invRows[r][1] * p[1] +
                        obb.invRows[r][2] * p[2] +
                        obb.invRows[r][3];
        if (!std::isfinite(l) || std::fabs(l) > 1.00001f)
        {
            return false;
        }
    }
    return true;
}

QrParticleMediumKind EvaluateMediumObbs(const std::vector<MediumObb> &obbs, const float p[3])
{
    if (!IsFinite3(p))
    {
        return QR_PARTICLE_MEDIUM_AIR;
    }
    bool found = false;
    int32_t bestPriority = 0;
    QrParticleMediumKind bestKind = QR_PARTICLE_MEDIUM_AIR;
    for (const MediumObb &obb : obbs)
    {
        if (!ContainsPoint(obb, p))
        {
            continue;
        }
        const bool isLiquid = (obb.kind == QR_PARTICLE_MEDIUM_WATER || obb.kind == QR_PARTICLE_MEDIUM_SLIME);
        const bool bestIsLiquid = (bestKind == QR_PARTICLE_MEDIUM_WATER || bestKind == QR_PARTICLE_MEDIUM_SLIME);
        if (!found || obb.priority > bestPriority ||
            (obb.priority == bestPriority && isLiquid && !bestIsLiquid))
        {
            found = true;
            bestPriority = obb.priority;
            bestKind = obb.kind;
        }
    }
    return (bestKind == QR_PARTICLE_MEDIUM_WATER || bestKind == QR_PARTICLE_MEDIUM_SLIME)
               ? bestKind
               : QR_PARTICLE_MEDIUM_AIR;
}

void BuildMediumObbsFromSpan(const QrMediumVolume *pVolumes,
                             uint32_t count,
                             std::vector<MediumObb> &outObbs)
{
    outObbs.clear();
    if (pVolumes == nullptr || count == 0u)
    {
        return;
    }
    outObbs.reserve(count);
    for (uint32_t i = 0u; i < count; i++)
    {
        MediumObb obb;
        if (BuildMediumObb(pVolumes[i], obb))
        {
            outObbs.push_back(obb);
        }
    }
}

void BuildMediumObbs(const std::vector<QrMediumVolume> &volumes, std::vector<MediumObb> &outObbs)
{
    BuildMediumObbsFromSpan(
        volumes.empty() ? nullptr : volumes.data(),
        static_cast<uint32_t>(volumes.size()),
        outObbs);
}

void NormalizeUp(const float worldUp[3], float outUp[3])
{
    const float lenSq = worldUp[0] * worldUp[0] + worldUp[1] * worldUp[1] + worldUp[2] * worldUp[2];
    if (!std::isfinite(lenSq) || lenSq <= 1e-8f)
    {
        outUp[0] = 0.0f;
        outUp[1] = 0.0f;
        outUp[2] = 1.0f;
        return;
    }
    const float invLen = 1.0f / std::sqrt(lenSq);
    outUp[0] = worldUp[0] * invLen;
    outUp[1] = worldUp[1] * invLen;
    outUp[2] = worldUp[2] * invLen;
}

void TransformPoint(const QrTransform &xform, bool zeroXform, const float inPos[3], float outPos[3])
{
    if (zeroXform)
    {
        std::memcpy(outPos, inPos, sizeof(float) * 3u);
        return;
    }
    const auto &m = xform.matrix;
    outPos[0] = m[0][0] * inPos[0] + m[0][1] * inPos[1] + m[0][2] * inPos[2] + m[0][3];
    outPos[1] = m[1][0] * inPos[0] + m[1][1] * inPos[1] + m[1][2] * inPos[2] + m[1][3];
    outPos[2] = m[2][0] * inPos[0] + m[2][1] * inPos[1] + m[2][2] * inPos[2] + m[2][3];
}

float ComputeMaxColumnScale(const QrTransform &xform, bool zeroXform)
{
    if (zeroXform)
    {
        return 1.0f;
    }
    const auto &m = xform.matrix;
    float maxLenSq = 0.0f;
    for (int col = 0; col < 3; col++)
    {
        const float lenSq = m[0][col] * m[0][col] + m[1][col] * m[1][col] + m[2][col] * m[2][col];
        maxLenSq = std::max(maxLenSq, lenSq);
    }
    return maxLenSq > 1e-8f ? std::sqrt(maxLenSq) : 1.0f;
}

bool TryResolveTriangle(const QrRasterizedGeometryUploadInfo &info,
                        uint32_t triIndex,
                        const QrVertex *&v0,
                        const QrVertex *&v1,
                        const QrVertex *&v2)
{
    const uint32_t base = triIndex * 3u;
    if (info.pIndices != nullptr && info.indexCount > 0u)
    {
        const uint32_t *idx = static_cast<const uint32_t *>(info.pIndices);
        const uint32_t i0 = idx[base + 0u];
        const uint32_t i1 = idx[base + 1u];
        const uint32_t i2 = idx[base + 2u];
        if (i0 >= info.vertexCount || i1 >= info.vertexCount || i2 >= info.vertexCount)
        {
            return false;
        }
        v0 = &info.pVertices[i0];
        v1 = &info.pVertices[i1];
        v2 = &info.pVertices[i2];
        return true;
    }
    v0 = &info.pVertices[base + 0u];
    v1 = &info.pVertices[base + 1u];
    v2 = &info.pVertices[base + 2u];
    return true;
}

float EstimateTriSpreadRadius(const float p0[3], const float p1[3], const float p2[3])
{
    const float d01 = std::hypot(std::hypot(p1[0] - p0[0], p1[1] - p0[1]), p1[2] - p0[2]);
    const float d12 = std::hypot(std::hypot(p2[0] - p1[0], p2[1] - p1[1]), p2[2] - p1[2]);
    const float d20 = std::hypot(std::hypot(p0[0] - p2[0], p0[1] - p2[1]), p0[2] - p2[2]);
    return std::clamp(std::max(d01, std::max(d12, d20)) * 0.35f, 0.06f, 0.45f);
}

void CopyAirPrefixTriangles(const QrRasterizedGeometryUploadInfo &info,
                              uint32_t triCount,
                              uint32_t stripStartTri,
                              std::vector<QrVertex> &outVertices)
{
    outVertices.clear();
    outVertices.reserve(size_t(triCount - 1u) * 3u);
    for (uint32_t prev = 0u; prev < stripStartTri; prev++)
    {
        const QrVertex *pv0 = nullptr;
        const QrVertex *pv1 = nullptr;
        const QrVertex *pv2 = nullptr;
        if (TryResolveTriangle(info, prev, pv0, pv1, pv2))
        {
            outVertices.push_back(*pv0);
            outVertices.push_back(*pv1);
            outVertices.push_back(*pv2);
        }
    }
}

void BuildSmokeEventFromTri(const QrVertex &v0,
                            const float p0[3],
                            const float p1[3],
                            const float p2[3],
                            float radiusScale,
                            QrParticleMediumKind medium,
                            const float center[3],
                            UnderwaterSmokeEvent &outEvent)
{
    const float rawRadius = std::isfinite(v0.normal[1]) ? (v0.normal[1] * radiusScale) : 0.0f;
    const float radius = (rawRadius > 1e-4f)
                             ? std::clamp(rawRadius, 0.04f, 0.85f)
                             : EstimateTriSpreadRadius(p0, p1, p2);
    const float age01 = std::isfinite(v0.normal[0]) ? std::clamp(v0.normal[0], 0.0f, 1.0f) : 0.0f;
    const float seed = std::isfinite(v0.normal[2]) ? v0.normal[2] : 0.0f;
    float alpha = (std::isfinite(v0.texCoordLayer1[0]) && v0.texCoordLayer1[0] > 1e-4f)
                      ? std::clamp(v0.texCoordLayer1[0], 0.0f, 1.0f)
                      : (static_cast<float>((v0.packedColor >> 24u) & 0xFFu) / 255.0f);
    if (alpha <= 1e-4f)
    {
        alpha = 0.6f;
    }

    std::memcpy(outEvent.position, center, sizeof(outEvent.position));
    outEvent.radius = radius;
    outEvent.age01 = age01;
    outEvent.seed = seed;
    outEvent.alpha = alpha;
    outEvent.medium = medium;
    outEvent.cluster = v0.cluster;
}

bool ContainsDedupeKey(const std::vector<SmokePuffDedupeKey> &seen, const SmokePuffDedupeKey &key)
{
    for (const SmokePuffDedupeKey &existing : seen)
    {
        if (existing == key)
        {
            return true;
        }
    }
    return false;
}

uint32_t FloatBitsCanonical(float f)
{
    if (f == 0.0f)
    {
        return 0u;
    }
    uint32_t bits = 0u;
    std::memcpy(&bits, &f, sizeof(bits));
    return bits;
}

uint64_t HashMix64(uint64_t h)
{
    h ^= h >> 33u;
    h *= 0xff51afd7ed558ccdllu;
    h ^= h >> 33u;
    h *= 0xc4ceb9fe1a85ec53llu;
    h ^= h >> 33u;
    return h;
}

uint64_t MakeSmokeKey(const UnderwaterSmokeEvent &ev)
{
    if (ev.seed != 0.0f)
    {
        return HashMix64(uint64_t(FloatBitsCanonical(ev.seed)) | (uint64_t(ev.medium) << 32u));
    }
    const int64_t qx = static_cast<int64_t>(std::floor(ev.position[0] * 2.0f));
    const int64_t qy = static_cast<int64_t>(std::floor(ev.position[1] * 2.0f));
    const int64_t qz = static_cast<int64_t>(std::floor(ev.position[2] * 2.0f));
    uint64_t h = uint64_t(qx) * 73856093llu;
    h ^= uint64_t(qy) * 19349663llu;
    h ^= uint64_t(qz) * 83492791llu;
    return HashMix64(h ^ (uint64_t(ev.medium) << 40u));
}

QrParticleBurstInfo MakeBubbleBurst(const BubbleBurstSpec &spec)
{
    QrParticleBurstInfo b = {};
    std::memcpy(b.origin.data, spec.origin, sizeof(b.origin.data));
    std::memcpy(b.direction.data, spec.direction, sizeof(b.direction.data));
    std::memcpy(b.spawnBoxHalfExtents.data, spec.spawnHalfExtents, sizeof(b.spawnBoxHalfExtents.data));
    b.coneHalfAngleRadians = spec.coneHalfAngleRad;
    b.count = spec.count;
    b.originJitterRadius = spec.originJitterRadius;
    b.speedMin = spec.speedMin;
    b.speedMax = spec.speedMax;
    b.sizeStartMin = spec.sizeMin;
    b.sizeStartMax = spec.sizeMax;
    b.sizeEndScale = 1.15f;
    b.lifetimeMin = spec.lifeMin;
    b.lifetimeMax = spec.lifeMax;
    b.gravityScale = spec.gravityScale;
    b.drag = 1.6f;
    b.restitution = 0.10f;
    b.friction = 0.20f;
    b.cluster = spec.cluster;
    b.renderMode = QR_GPU_PARTICLE_RENDER_BUBBLE;
    b.flags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT |
              QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT |
              QR_GPU_PARTICLE_FLAG_POP_ON_LIQUID_EXIT_BIT;
    b.mediumResponse.buoyancy = spec.buoyancy;
    b.mediumResponse.dragScale = 1.0f;
    b.mediumResponse.turbulenceScale = 0.85f;
    const bool isSlime = (spec.medium == QR_PARTICLE_MEDIUM_SLIME);
    b.colorStart = isSlime ? QrFloat4D{ { 0.76f, 0.96f, 0.72f, 0.86f } }
                           : QrFloat4D{ { 0.85f, 0.94f, 1.00f, 0.86f } };
    b.colorEnd = isSlime ? QrFloat4D{ { 0.72f, 0.92f, 0.68f, 0.50f } }
                         : QrFloat4D{ { 0.85f, 0.94f, 1.00f, 0.50f } };
    return b;
}

struct MoverMotionInfo
{
    float center[3] = {};
    float prevCenter[3] = {};
    float spawnOrigin[3] = {};
    float halfExtents[3] = {};
    float velocity[3] = {};
    float speed = 0.0f;
    float downSpeed = 0.0f;
    QrParticleMediumKind medium = QR_PARTICLE_MEDIUM_AIR;
};

bool IsValidMoverBounds(const LiquidWakeMoverBounds &mover)
{
    return mover.allowAutoSplash && mover.hasPrev &&
           IsFinite3(mover.min) && IsFinite3(mover.max) &&
           IsFinite3(mover.prevMin) && IsFinite3(mover.prevMax);
}

bool IsSubmergedBubbleMedium(QrParticleMediumKind medium)
{
    return medium == QR_PARTICLE_MEDIUM_WATER || medium == QR_PARTICLE_MEDIUM_SLIME;
}

bool ComputeSubmergedMoverMetrics(const LiquidWakeMoverBounds &mover,
                                  const std::vector<MediumObb> &obbs,
                                  const float worldUp[3],
                                  float dt,
                                  MoverMotionInfo &out)
{
    if (!IsValidMoverBounds(mover))
    {
        return false;
    }
    for (int k = 0; k < 3; k++)
    {
        if (mover.max[k] < mover.min[k] || mover.prevMax[k] < mover.prevMin[k])
        {
            return false;
        }
        out.center[k] = 0.5f * (mover.min[k] + mover.max[k]);
        out.prevCenter[k] = 0.5f * (mover.prevMin[k] + mover.prevMax[k]);
        out.halfExtents[k] = std::max(0.0f, 0.5f * (mover.max[k] - mover.min[k]));
        out.velocity[k] = (out.center[k] - out.prevCenter[k]) / dt;
    }

    const float speedSq = out.velocity[0] * out.velocity[0] +
                          out.velocity[1] * out.velocity[1] +
                          out.velocity[2] * out.velocity[2];
    if (!std::isfinite(speedSq) || speedSq <= 0.08f * 0.08f)
    {
        return false;
    }
    out.speed = std::sqrt(speedSq);
    out.downSpeed = -(out.velocity[0] * worldUp[0] +
                      out.velocity[1] * worldUp[1] +
                      out.velocity[2] * worldUp[2]);
    if (out.downSpeed < 0.06f && out.speed < 0.40f)
    {
        return false;
    }

    std::memcpy(out.spawnOrigin, out.center, sizeof(out.spawnOrigin));
    out.medium = EvaluateMediumObbs(obbs, out.center);
    if (out.medium == QR_PARTICLE_MEDIUM_AIR)
    {
        const float upExtent = std::fabs(worldUp[0]) * out.halfExtents[0] +
                               std::fabs(worldUp[1]) * out.halfExtents[1] +
                               std::fabs(worldUp[2]) * out.halfExtents[2];
        const float lowerProbe[3] = {
            out.center[0] - worldUp[0] * (upExtent * 0.45f),
            out.center[1] - worldUp[1] * (upExtent * 0.45f),
            out.center[2] - worldUp[2] * (upExtent * 0.45f),
        };
        out.medium = EvaluateMediumObbs(obbs, lowerProbe);
        if (IsSubmergedBubbleMedium(out.medium))
        {
            std::memcpy(out.spawnOrigin, lowerProbe, sizeof(out.spawnOrigin));
            for (int k = 0; k < 3; k++)
            {
                out.halfExtents[k] *= (1.0f - 0.5f * std::fabs(worldUp[k]));
            }
        }
    }
    return IsSubmergedBubbleMedium(out.medium);
}

uint32_t SelectSmokeBubbleCount(const UnderwaterSmokeEvent &ev, bool isFresh, float cooldown)
{
    if (isFresh)
    {
        const float radiusScale = std::clamp(ev.radius * 26.0f, 3.0f, 10.0f);
        const uint32_t raw =
            static_cast<uint32_t>(std::lround(radiusScale * std::clamp(ev.alpha * 1.2f, 0.55f, 1.0f)));
        return std::clamp(raw, 2u, 10u);
    }
    if (cooldown <= 0.0f && ev.age01 < 0.72f)
    {
        return (ev.radius >= 0.20f) ? 2u : 1u;
    }
    return 0u;
}

BubbleBurstSpec BuildSmokeBubbleSpec(const UnderwaterSmokeEvent &ev,
                                     const float up[3],
                                     uint32_t count)
{
    BubbleBurstSpec spec;
    std::memcpy(spec.origin, ev.position, sizeof(spec.origin));
    std::memcpy(spec.direction, up, sizeof(spec.direction));
    spec.originJitterRadius = std::clamp(ev.radius * 0.65f, 0.04f, 0.35f);
    spec.coneHalfAngleRad = 1.25f;
    spec.speedMin = 0.25f;
    spec.speedMax = 0.85f;
    spec.sizeMin = std::clamp(ev.radius * 0.14f, 0.018f, 0.036f);
    spec.sizeMax = std::clamp(ev.radius * 0.26f, 0.032f, 0.068f);
    spec.lifeMin = 0.75f;
    spec.lifeMax = 1.65f;
    spec.buoyancy = (ev.medium == QR_PARTICLE_MEDIUM_SLIME) ? 0.42f : 0.55f;
    spec.count = count;
    spec.cluster = ev.cluster;
    spec.medium = ev.medium;
    return spec;
}

uint32_t ComputeMoverEmitCount(float speed,
                               float downSpeed,
                               float sizeFactor,
                               float dt,
                               float &emitAccumulator)
{
    const float sinkBoost = downSpeed > 0.06f ? (1.0f + std::min(downSpeed, 3.0f) * 1.4f) : 0.7f;
    const float ratePerSec = std::clamp((4.0f + speed * 8.0f) * sizeFactor * sinkBoost, 3.0f, 34.0f);
    emitAccumulator = std::min(emitAccumulator + ratePerSec * dt, 8.0f);
    const uint32_t count = static_cast<uint32_t>(std::floor(emitAccumulator));
    emitAccumulator -= static_cast<float>(count);
    return count;
}

BubbleBurstSpec BuildMoverBubbleSpec(const MoverMotionInfo &motion,
                                     const float up[3],
                                     float sizeFactor,
                                     uint32_t count)
{
    BubbleBurstSpec spec;
    std::memcpy(spec.origin, motion.spawnOrigin, sizeof(spec.origin));
    spec.direction[0] = up[0] + std::clamp(motion.velocity[0] * 0.12f, -0.35f, 0.35f);
    spec.direction[1] = up[1] + std::clamp(motion.velocity[1] * 0.12f, -0.35f, 0.35f);
    spec.direction[2] = up[2] + std::clamp(motion.velocity[2] * 0.12f, -0.35f, 0.35f);
    NormalizeUp(spec.direction, spec.direction);
    spec.originJitterRadius = 0.03f;
    for (int k = 0; k < 3; k++)
    {
        spec.spawnHalfExtents[k] = std::clamp(motion.halfExtents[k] * 0.65f, 0.02f, 0.42f);
    }
    spec.coneHalfAngleRad = 1.05f;
    spec.speedMin = 0.18f;
    spec.speedMax = 0.55f + std::min(motion.speed * 0.25f, 0.45f);
    spec.sizeMin = 0.018f * std::clamp(sizeFactor, 0.75f, 1.25f);
    spec.sizeMax = 0.044f * std::clamp(sizeFactor, 0.75f, 1.35f);
    spec.lifeMin = 0.70f;
    spec.lifeMax = 1.55f;
    spec.buoyancy = (motion.medium == QR_PARTICLE_MEDIUM_SLIME) ? 0.42f : 0.55f;
    spec.count = count;
    spec.medium = motion.medium;
    return spec;
}

} // namespace

QrParticleMediumKind FindWaterOrSlimeMediumAt(const std::vector<QrMediumVolume> &volumes,
                                              const float worldPos[3])
{
    if (volumes.empty() || worldPos == nullptr)
    {
        return QR_PARTICLE_MEDIUM_AIR;
    }
    std::vector<MediumObb> obbs;
    BuildMediumObbs(volumes, obbs);
    return EvaluateMediumObbs(obbs, worldPos);
}

bool FilterUnderwaterSmokeUpload(const QrRasterizedGeometryUploadInfo &info,
                                 const std::vector<QrMediumVolume> &volumes,
                                 std::vector<QrVertex> &outFilteredVertices,
                                 std::vector<uint32_t> &outFilteredIndices,
                                 std::vector<UnderwaterSmokeEvent> &outEvents)
{
    if (volumes.empty() || info.pVertices == nullptr || info.vertexCount < 3u)
    {
        return false;
    }
    const bool indexed = (info.pIndices != nullptr && info.indexCount > 0u);
    const uint32_t elemCount = indexed ? info.indexCount : info.vertexCount;
    const uint32_t triCount = elemCount / 3u;
    if (triCount == 0u)
    {
        return false;
    }

    std::vector<MediumObb> obbs;
    BuildMediumObbs(volumes, obbs);
    if (obbs.empty())
    {
        return false;
    }

    const bool zeroXform = IsZeroTransform(info.transform);
    const float radiusScale = ComputeMaxColumnScale(info.transform, zeroXform);
    std::vector<SmokePuffDedupeKey> batchSeen;
    bool anyStripped = false;

    for (uint32_t t = 0u; t < triCount; t++)
    {
        const QrVertex *v0 = nullptr;
        const QrVertex *v1 = nullptr;
        const QrVertex *v2 = nullptr;
        if (!TryResolveTriangle(info, t, v0, v1, v2))
        {
            return false;
        }
        float p0[3] = {};
        float p1[3] = {};
        float p2[3] = {};
        TransformPoint(info.transform, zeroXform, v0->position, p0);
        TransformPoint(info.transform, zeroXform, v1->position, p1);
        TransformPoint(info.transform, zeroXform, v2->position, p2);
        const float center[3] = {
            (p0[0] + p1[0] + p2[0]) / 3.0f,
            (p0[1] + p1[1] + p2[1]) / 3.0f,
            (p0[2] + p1[2] + p2[2]) / 3.0f,
        };
        const QrParticleMediumKind medium = EvaluateMediumObbs(obbs, center);
        if (medium == QR_PARTICLE_MEDIUM_AIR)
        {
            if (anyStripped)
            {
                outFilteredVertices.push_back(*v0);
                outFilteredVertices.push_back(*v1);
                outFilteredVertices.push_back(*v2);
            }
            continue;
        }

        if (!anyStripped)
        {
            anyStripped = true;
            outFilteredIndices.clear();
            CopyAirPrefixTriangles(info, triCount, t, outFilteredVertices);
        }

        UnderwaterSmokeEvent ev;
        BuildSmokeEventFromTri(*v0, p0, p1, p2, radiusScale, medium, center, ev);
        const SmokePuffDedupeKey key{
            { ev.position[0], ev.position[1], ev.position[2] },
            ev.radius,
            ev.age01,
            ev.seed,
        };
        if (!ContainsDedupeKey(batchSeen, key))
        {
            batchSeen.push_back(key);
            outEvents.push_back(ev);
        }
    }

    return anyStripped;
}

UnderwaterBubbleEmitter::TrackedSmokePuff &UnderwaterBubbleEmitter::AcquireSmokeSlot(
    uint64_t key, bool &outExisted)
{
    for (TrackedSmokePuff &entry : trackedSmoke)
    {
        if (entry.key == key)
        {
            outExisted = true;
            return entry;
        }
    }
    outExisted = false;
    if (trackedSmoke.size() >= MAX_TRACKED_SMOKE_PUFFS)
    {
        auto oldest = std::min_element(trackedSmoke.begin(), trackedSmoke.end(),
                                       [](const TrackedSmokePuff &a, const TrackedSmokePuff &b)
                                       { return a.lastSeenTime < b.lastSeenTime; });
        *oldest = TrackedSmokePuff{};
        oldest->key = key;
        return *oldest;
    }
    trackedSmoke.push_back(TrackedSmokePuff{});
    trackedSmoke.back().key = key;
    return trackedSmoke.back();
}

UnderwaterBubbleEmitter::TrackedSubmergedMover &UnderwaterBubbleEmitter::AcquireMoverSlot(
    const float prevCenter[3], float downSpeed, bool &outExisted)
{
    TrackedSubmergedMover *matched = nullptr;
    float bestDistSq = 0.18f * 0.18f;
    for (TrackedSubmergedMover &tm : trackedMovers)
    {
        if (tm.matchedThisFrame)
        {
            continue;
        }
        const float dx = tm.lastCenter[0] - prevCenter[0];
        const float dy = tm.lastCenter[1] - prevCenter[1];
        const float dz = tm.lastCenter[2] - prevCenter[2];
        const float dSq = dx * dx + dy * dy + dz * dz;
        if (dSq <= bestDistSq)
        {
            bestDistSq = dSq;
            matched = &tm;
        }
    }

    if (matched != nullptr)
    {
        outExisted = true;
        return *matched;
    }

    outExisted = false;
    if (trackedMovers.size() >= MAX_TRACKED_MOVERS)
    {
        auto oldest = std::min_element(trackedMovers.begin(), trackedMovers.end(),
                                       [](const TrackedSubmergedMover &a, const TrackedSubmergedMover &b)
                                       { return a.lastSeenTime < b.lastSeenTime; });
        *oldest = TrackedSubmergedMover{};
        oldest->emitAccumulator = (downSpeed > 0.25f) ? 0.85f : 0.35f;
        return *oldest;
    }

    trackedMovers.push_back(TrackedSubmergedMover{});
    trackedMovers.back().emitAccumulator = (downSpeed > 0.25f) ? 0.85f : 0.35f;
    return trackedMovers.back();
}

void UnderwaterBubbleEmitter::Clear()
{
    trackedSmoke.clear();
    trackedMovers.clear();
    frameCounter = 0u;
}

void UnderwaterBubbleEmitter::EmitFromSmokeEvents(const UnderwaterBubbleFrameContext &ctx,
                                                  const std::vector<UnderwaterSmokeEvent> &events,
                                                  std::vector<QrParticleBurstInfo> &outBursts)
{
    if (events.empty() || ctx.dt <= 0.0f)
    {
        return;
    }

    const float effectiveDt = std::clamp(ctx.dt, 0.0f, 0.1f);
    for (TrackedSmokePuff &entry : trackedSmoke)
    {
        entry.cooldown = std::max(0.0f, entry.cooldown - effectiveDt);
    }

    float up[3] = {};
    NormalizeUp(ctx.worldUp, up);
    uint32_t burstsThisFrame = 0u;
    uint32_t bubblesThisFrame = 0u;

    for (const UnderwaterSmokeEvent &ev : events)
    {
        if (burstsThisFrame >= MAX_SMOKE_BURSTS_PER_FRAME || bubblesThisFrame >= MAX_SMOKE_BUBBLES_PER_FRAME)
        {
            break;
        }
        if (ev.age01 >= 0.92f)
        {
            continue;
        }

        bool existed = false;
        TrackedSmokePuff &slot = AcquireSmokeSlot(MakeSmokeKey(ev), existed);
        const bool isFresh = !existed || (ev.age01 + 0.05f < slot.lastAge01);
        uint32_t count = SelectSmokeBubbleCount(ev, isFresh, slot.cooldown);
        slot.lastAge01 = ev.age01;
        slot.lastSeenTime = ctx.simTime;
        if (count == 0u)
        {
            continue;
        }

        slot.cooldown = isFresh ? 0.13f : 0.16f;
        count = std::min(count, MAX_SMOKE_BUBBLES_PER_FRAME - bubblesThisFrame);
        outBursts.push_back(MakeBubbleBurst(BuildSmokeBubbleSpec(ev, up, count)));
        burstsThisFrame++;
        bubblesThisFrame += count;
    }

    trackedSmoke.erase(
        std::remove_if(trackedSmoke.begin(), trackedSmoke.end(),
                       [&](const TrackedSmokePuff &entry)
                       { return (ctx.simTime - entry.lastSeenTime) > 1.5f; }),
        trackedSmoke.end());
}

void UnderwaterBubbleEmitter::EmitFromSubmergedMovers(const UnderwaterBubbleFrameContext &ctx,
                                                      const std::vector<LiquidWakeMoverBounds> &movers,
                                                      std::vector<QrParticleBurstInfo> &outBursts)
{
    if (ctx.dt <= 0.0f || ctx.pMediumVolumes == nullptr || ctx.mediumVolumeCount == 0u || movers.empty())
    {
        return;
    }

    std::vector<MediumObb> obbs;
    BuildMediumObbsFromSpan(ctx.pMediumVolumes, ctx.mediumVolumeCount, obbs);
    if (obbs.empty())
    {
        return;
    }

    for (TrackedSubmergedMover &tm : trackedMovers)
    {
        tm.matchedThisFrame = false;
    }

    float up[3] = {};
    NormalizeUp(ctx.worldUp, up);
    const float effectiveDt = std::clamp(ctx.dt, 0.0f, 0.1f);
    uint32_t burstsThisFrame = 0u;
    uint32_t bubblesThisFrame = 0u;

    for (const LiquidWakeMoverBounds &mover : movers)
    {
        if (burstsThisFrame >= MAX_MOVER_BURSTS_PER_FRAME || bubblesThisFrame >= MAX_MOVER_BUBBLES_PER_FRAME)
        {
            break;
        }

        MoverMotionInfo motion;
        if (!ComputeSubmergedMoverMetrics(mover, obbs, up, effectiveDt, motion))
        {
            continue;
        }

        bool existed = false;
        TrackedSubmergedMover &slot = AcquireMoverSlot(motion.prevCenter, motion.downSpeed, existed);
        slot.matchedThisFrame = true;
        std::memcpy(slot.lastCenter, motion.center, sizeof(slot.lastCenter));
        slot.lastSeenTime = ctx.simTime;

        const float volume = std::max(motion.halfExtents[0] * 2.0f, 0.10f) *
                             std::max(motion.halfExtents[1] * 2.0f, 0.10f) *
                             std::max(motion.halfExtents[2] * 2.0f, 0.10f);
        const float sizeFactor = std::clamp(std::cbrt(volume), 0.30f, 1.45f);
        const uint32_t emitCount = ComputeMoverEmitCount(
            motion.speed, motion.downSpeed, sizeFactor, effectiveDt, slot.emitAccumulator);
        if (emitCount == 0u)
        {
            continue;
        }

        const uint32_t cappedCount = std::min(emitCount, MAX_MOVER_BUBBLES_PER_FRAME - bubblesThisFrame);
        outBursts.push_back(MakeBubbleBurst(BuildMoverBubbleSpec(motion, up, sizeFactor, cappedCount)));
        burstsThisFrame++;
        bubblesThisFrame += cappedCount;
    }

    trackedMovers.erase(
        std::remove_if(trackedMovers.begin(), trackedMovers.end(),
                       [&](const TrackedSubmergedMover &tm)
                       { return !tm.matchedThisFrame && (ctx.simTime - tm.lastSeenTime) > 0.75f; }),
        trackedMovers.end());
    frameCounter++;
}

} // namespace qray
