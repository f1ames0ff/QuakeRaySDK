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

#include "UnderwaterLiquidClouds.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace qray
{
namespace
{

struct WaterObb
{
    float invRows[3][4] = {};
    float rowLens[3] = {};
    float normals[3][3] = {};
};

bool BuildWaterObb(const QrMediumVolume &vol, WaterObb &out)
{
    if (vol.kind != QR_PARTICLE_MEDIUM_WATER)
    {
        return false;
    }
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
        const float lenSq = out.invRows[r][0] * out.invRows[r][0] +
                            out.invRows[r][1] * out.invRows[r][1] +
                            out.invRows[r][2] * out.invRows[r][2];
        if (!std::isfinite(lenSq) || lenSq <= 1e-10f)
        {
            return false;
        }
        out.rowLens[r] = std::sqrt(lenSq);
        const float invLen = 1.0f / out.rowLens[r];
        out.normals[r][0] = out.invRows[r][0] * invLen;
        out.normals[r][1] = out.invRows[r][1] * invLen;
        out.normals[r][2] = out.invRows[r][2] * invLen;
    }
    return true;
}

void BuildWaterObbs(const std::vector<QrMediumVolume> &volumes, std::vector<WaterObb> &outObbs)
{
    outObbs.clear();
    outObbs.reserve(volumes.size());
    for (const QrMediumVolume &v : volumes)
    {
        WaterObb obb;
        if (BuildWaterObb(v, obb))
        {
            outObbs.push_back(obb);
        }
    }
}

void WorldToLocal(const WaterObb &obb, const float p[3], float outLocal[3])
{
    for (int r = 0; r < 3; r++)
    {
        outLocal[r] = obb.invRows[r][0] * p[0] +
                      obb.invRows[r][1] * p[1] +
                      obb.invRows[r][2] * p[2] +
                      obb.invRows[r][3];
    }
}

size_t FindContainingWaterObb(const std::vector<WaterObb> &obbs,
                              const float p[3],
                              float outLocal[3])
{
    size_t bestIdx = obbs.size();
    float bestScore = -1.0f;
    for (size_t i = 0; i < obbs.size(); i++)
    {
        float l[3] = {};
        WorldToLocal(obbs[i], p, l);
        if (std::fabs(l[0]) <= 1.00001f &&
            std::fabs(l[1]) <= 1.00001f &&
            std::fabs(l[2]) <= 1.00001f)
        {
            const float mx = (1.0f - std::min(std::fabs(l[0]), 1.0f)) / obbs[i].rowLens[0];
            const float my = (1.0f - std::min(std::fabs(l[1]), 1.0f)) / obbs[i].rowLens[1];
            const float mz = (1.0f - std::min(std::fabs(l[2]), 1.0f)) / obbs[i].rowLens[2];
            const float score = std::min(mx, std::min(my, mz));
            if (bestIdx >= obbs.size() || score > bestScore)
            {
                bestIdx = i;
                bestScore = score;
                std::copy_n(l, 3, outLocal);
            }
        }
    }
    return bestIdx;
}

bool AnyWaterContains(const std::vector<WaterObb> &obbs, const float p[3])
{
    float localUnused[3] = {};
    return FindContainingWaterObb(obbs, p, localUnused) < obbs.size();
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

float ComputeRayExitDist(const WaterObb &obb, const float localPos[3], const float unitDir[3])
{
    float tExit = 1e6f;
    for (int r = 0; r < 3; r++)
    {
        const float dLocal = obb.invRows[r][0] * unitDir[0] +
                             obb.invRows[r][1] * unitDir[1] +
                             obb.invRows[r][2] * unitDir[2];
        if (std::fabs(dLocal) <= 1e-6f)
        {
            continue;
        }
        const float target = (dLocal > 0.0f) ? 1.0f : -1.0f;
        const float tAxis = std::max(0.0f, (target - localPos[r]) / dLocal);
        tExit = std::min(tExit, tAxis);
    }
    return tExit;
}

float MeasureUnionExteriorDist(const std::vector<WaterObb> &obbs,
                               const float startPos[3],
                               const float unitDir[3],
                               float maxProbe,
                               bool &outHitExterior)
{
    outHitExterior = false;
    float accum = 0.0f;
    float curPos[3] = { startPos[0], startPos[1], startPos[2] };
    constexpr float kSeamStep = 0.01f;

    for (int hop = 0; hop < 24; hop++)
    {
        float localPos[3] = {};
        const size_t idx = FindContainingWaterObb(obbs, curPos, localPos);
        if (idx >= obbs.size())
        {
            outHitExterior = true;
            return accum;
        }
        const float tExit = ComputeRayExitDist(obbs[idx], localPos, unitDir);
        accum += tExit;
        if (accum >= maxProbe)
        {
            return maxProbe;
        }
        const float nextPos[3] = {
            curPos[0] + unitDir[0] * (tExit + kSeamStep),
            curPos[1] + unitDir[1] * (tExit + kSeamStep),
            curPos[2] + unitDir[2] * (tExit + kSeamStep),
        };
        if (!AnyWaterContains(obbs, nextPos))
        {
            outHitExterior = true;
            return accum;
        }
        std::copy_n(nextPos, 3, curPos);
        accum += kSeamStep;
    }

    return std::min(accum, maxProbe);
}

float MarginForExteriorDir(const float unitDir[3], const float up[3], bool hitExterior)
{
    if (!hitExterior)
    {
        return 0.0f;
    }
    const float upDot = unitDir[0] * up[0] + unitDir[1] * up[1] + unitDir[2] * up[2];
    return upDot > 0.45f
        ? UnderwaterLiquidClouds::kTopSurfaceMarginMeters
        : UnderwaterLiquidClouds::kWallMarginMeters;
}

bool NudgeCenterIntoWaterUnion(const std::vector<WaterObb> &obbs,
                               const WaterObb &obb,
                               const float up[3],
                               float minSafeRadius,
                               float ioCenter[3])
{
    constexpr float kMaxProbe = 1.25f;
    for (int a = 0; a < 3; a++)
    {
        const float dirPos[3] = { obb.normals[a][0], obb.normals[a][1], obb.normals[a][2] };
        const float dirNeg[3] = { -dirPos[0], -dirPos[1], -dirPos[2] };

        bool hitNeg = false;
        bool hitPos = false;
        const float distNeg = MeasureUnionExteriorDist(obbs, ioCenter, dirNeg, kMaxProbe, hitNeg);
        const float distPos = MeasureUnionExteriorDist(obbs, ioCenter, dirPos, kMaxProbe, hitPos);

        const float mNeg = MarginForExteriorDir(dirNeg, up, hitNeg);
        const float mPos = MarginForExteriorDir(dirPos, up, hitPos);
        const float needNeg = hitNeg ? (mNeg + minSafeRadius) : 0.0f;
        const float needPos = hitPos ? (mPos + minSafeRadius) : 0.0f;
        if (distNeg + distPos < needNeg + needPos)
        {
            return false;
        }

        float shift = 0.0f;
        if (hitNeg && distNeg < needNeg)
        {
            shift = needNeg - distNeg;
        }
        else if (hitPos && distPos < needPos)
        {
            shift = -(needPos - distPos);
        }

        for (int i = 0; i < 3; i++)
        {
            ioCenter[i] += dirPos[i] * shift;
        }
    }

    return AnyWaterContains(obbs, ioCenter);
}

float ComputeMinUnionClearance(const std::vector<WaterObb> &obbs,
                               const WaterObb &obb,
                               const float up[3],
                               const float center[3])
{
    constexpr float kMaxProbe = 1.25f;
    float minClearance = 0.75f;

    for (int a = 0; a < 3; a++)
    {
        for (float sign : { -1.0f, 1.0f })
        {
            const float d[3] = {
                obb.normals[a][0] * sign,
                obb.normals[a][1] * sign,
                obb.normals[a][2] * sign,
            };
            bool hitExt = false;
            const float dist = MeasureUnionExteriorDist(obbs, center, d, kMaxProbe, hitExt);
            const float margin = MarginForExteriorDir(d, up, hitExt);
            minClearance = std::min(minClearance, dist - margin);
        }
    }

    constexpr float kInvSqrt3 = 0.577350269f;
    for (int mask = 0; mask < 8; mask++)
    {
        const float sx = (mask & 1) ? 1.0f : -1.0f;
        const float sy = (mask & 2) ? 1.0f : -1.0f;
        const float sz = (mask & 4) ? 1.0f : -1.0f;
        float d[3] = {
            (sx * obb.normals[0][0] + sy * obb.normals[1][0] + sz * obb.normals[2][0]) * kInvSqrt3,
            (sx * obb.normals[0][1] + sy * obb.normals[1][1] + sz * obb.normals[2][1]) * kInvSqrt3,
            (sx * obb.normals[0][2] + sy * obb.normals[1][2] + sz * obb.normals[2][2]) * kInvSqrt3,
        };
        NormalizeUp(d, d);
        bool hitExt = false;
        const float dist = MeasureUnionExteriorDist(obbs, center, d, kMaxProbe, hitExt);
        const float margin = MarginForExteriorDir(d, up, hitExt);
        minClearance = std::min(minClearance, dist - margin);
    }

    return std::max(0.0f, minClearance);
}

// Clamps ioCenter strictly inside the union of inset water volumes (bridging internal BSP seams)
// and returns the maximum safe radius around the clamped center so the sphere remains wholly in water.
bool ConstrainCenterAndMaxRadius(const std::vector<WaterObb> &obbs,
                                 const float up[3],
                                 float ioCenter[3],
                                 float &outMaxRadius)
{
    outMaxRadius = 0.0f;
    float localUnused[3] = {};
    const size_t bestIdx = FindContainingWaterObb(obbs, ioCenter, localUnused);
    if (bestIdx >= obbs.size())
    {
        return false;
    }

    constexpr float kMinSafeRadiusMeters = 0.08f;
    constexpr float kNudgeRadiusMeters = 0.085f;
    const WaterObb &obb = obbs[bestIdx];
    if (!NudgeCenterIntoWaterUnion(obbs, obb, up, kNudgeRadiusMeters, ioCenter))
    {
        return false;
    }

    const float clearance = ComputeMinUnionClearance(obbs, obb, up, ioCenter);
    outMaxRadius = std::clamp(clearance, 0.0f, 0.75f);
    return outMaxRadius >= kMinSafeRadiusMeters;
}

void ResolveCloudTint(const LiquidCloudEvent &ev, float outTint[3])
{
    const float maxTint = std::max(ev.tint[0], std::max(ev.tint[1], ev.tint[2]));
    if (ev.kind == LiquidCloudKind::Acid)
    {
        if (maxTint > 0.02f && ev.tint[1] > ev.tint[0] && ev.tint[1] > ev.tint[2])
        {
            const float invMax = 0.14f / std::max(ev.tint[1], 1e-4f);
            outTint[0] = std::clamp(ev.tint[0] * invMax, 0.008f, 0.055f);
            outTint[1] = 0.14f;
            outTint[2] = std::clamp(ev.tint[2] * invMax, 0.0f, 0.012f);
            return;
        }
        outTint[0] = 0.039f;
        outTint[1] = 0.14f;
        outTint[2] = 0.004f;
        return;
    }

    outTint[0] = 0.055f;
    outTint[1] = 0.0f;
    outTint[2] = 0.0f;
}

uint32_t PackLinearColor8(const float rgb[3])
{
    auto packChannel = [](float v) -> uint32_t {
        return static_cast<uint32_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)) & 0xFFu;
    };
    return packChannel(rgb[0]) | (packChannel(rgb[1]) << 8u) | (packChannel(rgb[2]) << 16u) | (0xFFu << 24u);
}

float Smoothstep(float edge0, float edge1, float x)
{
    const float t = std::clamp((x - edge0) / std::max(edge1 - edge0, 1e-6f), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

template <typename CloudList>
bool TryCoalesceCloud(CloudList &clouds,
                      const LiquidCloudEvent &ev,
                      const std::vector<WaterObb> &obbs,
                      const float up[3],
                      const float pos[3])
{
    constexpr float kCoalesceRadiusSq = 0.42f * 0.42f;
    for (auto &c : clouds)
    {
        if (c.kind != ev.kind || c.age > 0.95f)
        {
            continue;
        }
        const float dx = c.center[0] - pos[0];
        const float dy = c.center[1] - pos[1];
        const float dz = c.center[2] - pos[2];
        if (dx * dx + dy * dy + dz * dz <= kCoalesceRadiusSq)
        {
            for (int i = 0; i < 3; i++)
            {
                c.center[i] = c.center[i] * 0.80f + pos[i] * 0.20f;
            }
            float mergedMaxRadius = 0.0f;
            if (ConstrainCenterAndMaxRadius(obbs, up, c.center, mergedMaxRadius))
            {
                c.radiusMax = std::min(std::min(c.radiusMax + 0.06f, 0.75f), mergedMaxRadius);
            }
            c.baseDensity = std::min(c.baseDensity + 0.55f, 7.6f);
            c.age = std::min(c.age, 0.25f);
            return true;
        }
    }
    return false;
}

template <typename CloudList>
void EvictOldestCloudIfFull(CloudList &clouds, size_t maxClouds)
{
    if (clouds.size() < maxClouds)
    {
        return;
    }
    auto oldest = std::max_element(clouds.begin(), clouds.end(),
                                   [](const auto &a, const auto &b) {
                                       return (a.age / std::max(a.lifetime, 0.01f)) <
                                              (b.age / std::max(b.lifetime, 0.01f));
                                   });
    if (oldest != clouds.end())
    {
        clouds.erase(oldest);
    }
}

bool IsFiniteVec3(const float v[3])
{
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

} // namespace

void UnderwaterLiquidClouds::Clear()
{
    clouds.clear();
}

void UnderwaterLiquidClouds::AddEvent(const LiquidCloudEvent &ev,
                                      const std::vector<QrMediumVolume> &mediumVolumes,
                                      const float worldUp[3])
{
    if (!IsFiniteVec3(ev.position))
    {
        return;
    }

    std::vector<WaterObb> obbs;
    BuildWaterObbs(mediumVolumes, obbs);
    if (obbs.empty())
    {
        return;
    }

    float up[3] = {};
    NormalizeUp(worldUp, up);

    float pos[3] = { ev.position[0], ev.position[1], ev.position[2] };
    float maxSafeRadius = 0.0f;
    if (!ConstrainCenterAndMaxRadius(obbs, up, pos, maxSafeRadius))
    {
        return;
    }

    if (TryCoalesceCloud(clouds, ev, obbs, up, pos))
    {
        return;
    }

    EvictOldestCloudIfFull(clouds, MAX_CLOUDS);

    Cloud nc;
    const bool isAcid = (ev.kind == LiquidCloudKind::Acid);
    nc.kind = ev.kind;
    std::copy_n(pos, 3, nc.center);
    const float sizeFactor = std::clamp(ev.size / 0.03f, 0.65f, 1.85f);
    const float targetMax = (isAcid ? 0.50f : 0.56f) * std::sqrt(sizeFactor);
    nc.radiusMax = std::min(targetMax, maxSafeRadius);
    const float baseStart = (isAcid ? 0.16f : 0.18f) * std::sqrt(sizeFactor);
    nc.radiusStart = std::min(baseStart, nc.radiusMax * 0.65f);
    nc.lifetime = isAcid ? 4.8f : 5.5f;
    nc.baseAlpha = isAcid ? 0.92f : 0.95f;
    nc.baseDensity = isAcid ? 4.4f : 5.4f;
    ResolveCloudTint(ev, nc.tint);
    nc.seed = static_cast<float>(nextSeedCounter++) * 3.17f;
    nc.cluster = (ev.cluster != 0u && ev.cluster != UINT32_MAX) ? ev.cluster : 0xFFFFFFFFu;
    const float driftSign = (nextSeedCounter & 1u) ? 1.0f : -1.0f;
    for (int i = 0; i < 3; i++)
    {
        nc.driftVel[i] = up[i] * 0.025f;
    }
    nc.driftVel[0] += driftSign * 0.018f;
    nc.driftVel[1] -= driftSign * 0.014f;
    clouds.push_back(nc);
}

void UnderwaterLiquidClouds::Step(float dt,
                                  const std::vector<QrMediumVolume> &mediumVolumes,
                                  const float worldUp[3],
                                  std::vector<VolumetricSmokePuff> &outPuffs)
{
    outPuffs.clear();
    if (clouds.empty())
    {
        return;
    }

    std::vector<WaterObb> obbs;
    BuildWaterObbs(mediumVolumes, obbs);
    if (obbs.empty())
    {
        clouds.clear();
        return;
    }

    float up[3] = {};
    NormalizeUp(worldUp, up);
    const float clampedDt = std::clamp(dt, 0.0f, 0.1f);
    const float damp = std::exp(-2.2f * clampedDt);

    size_t writeIdx = 0;
    for (size_t i = 0; i < clouds.size(); i++)
    {
        Cloud c = clouds[i];
        c.age += clampedDt;
        if (c.age >= c.lifetime)
        {
            continue;
        }

        for (int k = 0; k < 3; k++)
        {
            c.center[k] += c.driftVel[k] * clampedDt;
            c.driftVel[k] *= damp;
        }

        float maxSafeRadius = 0.0f;
        if (!ConstrainCenterAndMaxRadius(obbs, up, c.center, maxSafeRadius))
        {
            continue;
        }

        const float age01 = std::clamp(c.age / std::max(c.lifetime, 0.01f), 0.0f, 1.0f);
        const float expandT = std::sqrt(std::min(age01 * 1.35f, 1.0f));
        const float radius = std::min(c.radiusStart + (c.radiusMax - c.radiusStart) * expandT, maxSafeRadius);
        const float fadeIn = Smoothstep(0.0f, 0.15f, c.age);
        const float densityScale = 1.0f - 0.45f * age01;

        VolumetricSmokePuff puff = {};
        puff.centerRadius[0] = c.center[0];
        puff.centerRadius[1] = c.center[1];
        puff.centerRadius[2] = c.center[2];
        puff.centerRadius[3] = radius;
        puff.ageSeedAlphaDens[0] = age01;
        puff.ageSeedAlphaDens[1] = c.seed;
        puff.ageSeedAlphaDens[2] = c.baseAlpha * fadeIn;
        puff.ageSeedAlphaDens[3] = c.baseDensity * densityScale;
        puff.noiseParams[0] = 2.0f;
        puff.noiseParams[1] = 3.8f;
        puff.noiseParams[2] = 6.0f;
        puff.noiseParams[3] = 0.14f;
        puff.lookParams[0] = 0.85f;
        puff.lookParams[1] = 0.28f;
        puff.lookParams[2] = 1.55f;
        puff.lookParams[3] = 1.65f;
        puff.packedColor = PackLinearColor8(c.tint);
        puff.cluster = c.cluster;
        puff.textureIndex = 0xFFFFFFFFu;
        puff.flags = SMOKE_PUFF_FLAG_LIQUID_CLOUD;

        outPuffs.push_back(puff);
        clouds[writeIdx++] = c;
    }
    clouds.resize(writeIdx);
}

} // namespace qray
