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

#include "LightVolume.h"
#include "RadianceCache.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>
#include <iterator>

namespace qray
{

namespace
{

constexpr float kPi = 3.14159265358979323846f;
constexpr float kEpsilon = 1e-4f;

uint32_t HashMix32(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

uint32_t WrapCascadeSlot(int32_t worldCell)
{
    static_assert((LightVolume::kDim & (LightVolume::kDim - 1u)) == 0u, "kDim must be a power of two");
    return uint32_t(worldCell) & (LightVolume::kDim - 1u);
}

int32_t UnwrapCascadeWorldCell(int32_t baseCell, uint32_t slot)
{
    const uint32_t baseSlot = WrapCascadeSlot(baseCell);
    const uint32_t offset = (slot - baseSlot) & (LightVolume::kDim - 1u);
    return baseCell + int32_t(offset);
}

float Clamp01(float value)
{
    return std::max(0.0f, std::min(1.0f, value));
}

float SmoothStep01(float edge0, float edge1, float value)
{
    const float t = Clamp01((value - edge0) / (edge1 - edge0));
    return t * t * (3.0f - 2.0f * t);
}

bool ContainsBox(const float position[3], const float center[3], float bounds)
{
    const float half = bounds * 0.5f;
    for (int axis = 0; axis < 3; axis++)
    {
        if (std::fabs(position[axis] - center[axis]) > half + kEpsilon)
        {
            return false;
        }
    }
    return true;
}

bool ContainsAabb(const float position[3], const float center[3], const float halfExtents[3])
{
    for (int axis = 0; axis < 3; axis++)
    {
        if (std::fabs(position[axis] - center[axis]) > halfExtents[axis] + kEpsilon)
        {
            return false;
        }
    }
    return true;
}

void ComputeTrilinearBaseAndWeights3D(const float position[3], const float center[3],
                                      const float cellSize3[3], uint32_t dim,
                                      uint32_t outBase[3], float outWeights[2][2][2])
{
    float frac[3] = {};
    for (int axis = 0; axis < 3; axis++)
    {
        const float index = (position[axis] - center[axis]) / cellSize3[axis] + float(dim) * 0.5f;
        const int32_t clamped = std::clamp(int32_t(std::floor(index - 0.5f)), 0, int32_t(dim) - 2);
        outBase[axis] = uint32_t(clamped);
        frac[axis] = Clamp01(index - 0.5f - float(clamped));
    }

    for (uint32_t dz = 0; dz < 2; dz++)
    {
        const float wz = dz != 0u ? frac[2] : (1.0f - frac[2]);
        for (uint32_t dy = 0; dy < 2; dy++)
        {
            const float wy = dy != 0u ? frac[1] : (1.0f - frac[1]);
            for (uint32_t dx = 0; dx < 2; dx++)
            {
                const float wx = dx != 0u ? frac[0] : (1.0f - frac[0]);
                outWeights[dz][dy][dx] = wx * wy * wz;
            }
        }
    }
}

void ComputeTrilinearBaseAndWeights(const float position[3], const float center[3], float cellSize,
                                    uint32_t dim, uint32_t outBase[3], float outWeights[2][2][2])
{
    const float cellSize3[3] = { cellSize, cellSize, cellSize };
    ComputeTrilinearBaseAndWeights3D(position, center, cellSize3, dim, outBase, outWeights);
}

struct ProbeQuery
{
    float position[3];
    float normal[3];
    float normalLen;
    bool useNormalWeight;
};

struct ProbeCorner
{
    uint32_t probeIndex;
    uint32_t expectedTag;
    float position[3];
    float trilinearWeight;
};

ProbeQuery MakeProbeQuery(const float position[3], const float normal[3])
{
    ProbeQuery query = {};
    std::memcpy(query.position, position, sizeof(query.position));
    std::memcpy(query.normal, normal, sizeof(query.normal));
    const float lenSq = normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2];
    query.normalLen = lenSq > 1e-6f ? std::sqrt(lenSq) : 0.0f;
    query.useNormalWeight = query.normalLen > 0.0f;
    return query;
}

float ComputeCornerWeight(const ProbeQuery &query, const LightVolumeProbe &probe,
                          const ProbeCorner &corner, float cellSize)
{
    if (corner.trilinearWeight <= 0.0f || LightVolume::GetProbeCellTag(probe) != corner.expectedTag)
    {
        return 0.0f;
    }

    const float validity = probe.meta[0];
    if (!(validity > 0.0f))
    {
        return 0.0f;
    }

    float weight = corner.trilinearWeight * std::min(validity, 1.0f);
    const float dx = corner.position[0] - query.position[0];
    const float dy = corner.position[1] - query.position[1];
    const float dz = corner.position[2] - query.position[2];
    const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);

    if (query.useNormalWeight && dist > kEpsilon)
    {
        const float dotN = (dx * query.normal[0] + dy * query.normal[1] + dz * query.normal[2]) /
                           (dist * query.normalLen);
        if (dotN <= 0.0f)
        {
            return 0.0f;
        }
        weight *= SmoothStep01(0.0f, 0.25f, dotN);
    }

    const float meanDist = probe.meta[1];
    if (meanDist > 0.0f && dist > meanDist)
    {
        const float meanDistSq = probe.meta[2];
        const float minVar = (cellSize * 0.05f) * (cellSize * 0.05f);
        const float variance = std::max(std::fabs(meanDistSq - meanDist * meanDist), minVar);
        const float diff = dist - meanDist;
        const float chebyshev = variance / (variance + diff * diff);
        weight *= chebyshev * chebyshev * chebyshev;
    }

    return weight;
}

} // namespace

LightVolume::LightVolume(bool allocateProbes)
{
    if (allocateProbes)
    {
        probes.assign(kProbeCount, LightVolumeProbe{});
    }
    Reset();
}

void LightVolume::Reset()
{
    std::fill(std::begin(cameraOrigin), std::end(cameraOrigin), 0.0f);
    std::fill(std::begin(localVolumes), std::end(localVolumes), LocalVolume{});
    std::fill(probes.begin(), probes.end(), LightVolumeProbe{});
    RebuildStats();
}

void LightVolume::SetCameraOrigin(const float origin[3])
{
    std::memcpy(cameraOrigin, origin, sizeof(cameraOrigin));
}

void LightVolume::GetCameraOrigin(float outOrigin[3]) const
{
    std::memcpy(outOrigin, cameraOrigin, sizeof(cameraOrigin));
}

void LightVolume::GetCascadeBaseCell(uint32_t cascade, int32_t outBaseCell[3]) const
{
    assert(cascade < kCascades);

    const float bounds = kBaseBounds * std::exp2(float(cascade));
    const float cellSize = bounds / float(kDim);
    const int32_t halfDim = int32_t(kDim / 2u);
    for (int axis = 0; axis < 3; axis++)
    {
        const int32_t centerCell = int32_t(std::floor(cameraOrigin[axis] / cellSize + 0.5f));
        outBaseCell[axis] = centerCell - halfDim;
    }
}

void LightVolume::GetCascade(uint32_t cascade, Cascade &outCascade) const
{
    assert(cascade < kCascades);

    outCascade.bounds = kBaseBounds * std::exp2(float(cascade));
    outCascade.cellSize = outCascade.bounds / float(kDim);

    int32_t baseCell[3] = {};
    GetCascadeBaseCell(cascade, baseCell);
    for (int axis = 0; axis < 3; axis++)
    {
        outCascade.origin[axis] = (float(baseCell[axis]) + float(kDim) * 0.5f) * outCascade.cellSize;
    }
}

int32_t LightVolume::FindCascade(const float position[3]) const
{
    for (uint32_t cascade = 0; cascade < kCascades; cascade++)
    {
        Cascade description;
        GetCascade(cascade, description);
        if (ContainsBox(position, description.origin, description.bounds))
        {
            return int32_t(cascade);
        }
    }

    return -1;
}

void LightVolume::SetLocalVolume(uint32_t index, const float origin[3], float bounds, bool enabled)
{
    const float half = std::max(bounds, 0.0f) * 0.5f;
    const float halfExtents[3] = { half, half, half };
    SetLocalVolumeBox(index, origin, halfExtents, enabled);
}

void LightVolume::SetLocalVolumeBox(uint32_t index, const float origin[3], const float halfExtents[3],
                                    bool enabled)
{
    assert(index < kMaxLocalVolumes);

    LocalVolume &volume = localVolumes[index];
    std::memcpy(volume.origin, origin, sizeof(volume.origin));
    float maxHalf = 0.0f;
    bool validAxes = true;
    for (int axis = 0; axis < 3; axis++)
    {
        const float h = (halfExtents != nullptr && std::isfinite(halfExtents[axis]))
            ? std::max(halfExtents[axis], 0.0f)
            : 0.0f;
        volume.halfExtents[axis] = h;
        maxHalf = std::max(maxHalf, h);
        validAxes = validAxes && (h > 0.0f);
    }
    volume.bounds = maxHalf * 2.0f;
    volume.enabled = enabled && validAxes;

    RebuildStats();
}

const LightVolume::LocalVolume &LightVolume::GetLocalVolume(uint32_t index) const
{
    assert(index < kMaxLocalVolumes);
    return localVolumes[index];
}

int32_t LightVolume::FindLocalVolume(const float position[3]) const
{
    int32_t best = -1;
    float bestHalfVolume = 0.0f;

    for (uint32_t index = 0; index < kMaxLocalVolumes; index++)
    {
        const LocalVolume &volume = localVolumes[index];
        if (!volume.enabled || !ContainsAabb(position, volume.origin, volume.halfExtents))
        {
            continue;
        }

        const float halfVolume =
            volume.halfExtents[0] * volume.halfExtents[1] * volume.halfExtents[2];
        if (best < 0 || halfVolume < bestHalfVolume)
        {
            best = int32_t(index);
            bestHalfVolume = halfVolume;
        }
    }

    return best;
}

uint32_t LightVolume::GetCascadeProbeIndex(uint32_t cascade, uint32_t x, uint32_t y, uint32_t z) const
{
    assert(cascade < kCascades && x < kDim && y < kDim && z < kDim);
    return cascade * kProbesPerCascade + (z * kDim + y) * kDim + x;
}

uint32_t LightVolume::GetCascadeToroidalProbeIndex(uint32_t cascade, const int32_t worldCell[3]) const
{
    return GetCascadeProbeIndex(
        cascade, WrapCascadeSlot(worldCell[0]), WrapCascadeSlot(worldCell[1]), WrapCascadeSlot(worldCell[2]));
}

uint32_t LightVolume::GetLocalProbeIndex(uint32_t localVolume, uint32_t x, uint32_t y, uint32_t z) const
{
    assert(localVolume < kMaxLocalVolumes && x < kLocalDim && y < kLocalDim && z < kLocalDim);
    return kCascadeProbeCount + localVolume * kProbesPerLocalVolume +
           (z * kLocalDim + y) * kLocalDim + x;
}

bool LightVolume::GetProbePosition(uint32_t probeIndex, float outPosition[3], float &outCellSize) const
{
    if (probeIndex >= kProbeCount)
    {
        return false;
    }

    if (probeIndex < kCascadeProbeCount)
    {
        const uint32_t cascade = probeIndex / kProbesPerCascade;
        const uint32_t local = probeIndex % kProbesPerCascade;
        Cascade description;
        GetCascade(cascade, description);
        outCellSize = description.cellSize;

        int32_t baseCell[3] = {};
        GetCascadeBaseCell(cascade, baseCell);
        const uint32_t slots[3] = {local % kDim, (local / kDim) % kDim, local / (kDim * kDim)};
        for (int axis = 0; axis < 3; axis++)
        {
            const int32_t worldCell = UnwrapCascadeWorldCell(baseCell[axis], slots[axis]);
            outPosition[axis] = (float(worldCell) + 0.5f) * outCellSize;
        }
        return true;
    }

    const uint32_t localIndex = (probeIndex - kCascadeProbeCount) / kProbesPerLocalVolume;
    const uint32_t local = (probeIndex - kCascadeProbeCount) % kProbesPerLocalVolume;
    if (localIndex >= kMaxLocalVolumes || !localVolumes[localIndex].enabled)
    {
        return false;
    }

    const LocalVolume &volume = localVolumes[localIndex];
    const float cellSize3[3] = {
        (volume.halfExtents[0] * 2.0f) / float(kLocalDim),
        (volume.halfExtents[1] * 2.0f) / float(kLocalDim),
        (volume.halfExtents[2] * 2.0f) / float(kLocalDim),
    };
    outCellSize = std::min({ cellSize3[0], cellSize3[1], cellSize3[2] });
    const uint32_t coordinates[3] = {
        local % kLocalDim,
        (local / kLocalDim) % kLocalDim,
        local / (kLocalDim * kLocalDim),
    };
    for (int axis = 0; axis < 3; axis++)
    {
        outPosition[axis] = volume.origin[axis] - volume.halfExtents[axis] +
            (float(coordinates[axis]) + 0.5f) * cellSize3[axis];
    }

    return true;
}

uint32_t LightVolume::PackCellTag(uint32_t volumeId, const int32_t cellCoord[3])
{
    uint32_t hash = HashMix32(volumeId + 1u);
    hash = HashMix32(hash ^ uint32_t(cellCoord[0]));
    hash = HashMix32(hash ^ uint32_t(cellCoord[1]));
    hash = HashMix32(hash ^ uint32_t(cellCoord[2]));
    return (hash & 0x1FFFFFFFu) | 0x40000000u;
}

void LightVolume::SetProbeMeta(LightVolumeProbe &probe, float validity, float meanDist,
                               float meanDistSq, uint32_t cellTag)
{
    probe.meta[0] = validity;
    probe.meta[1] = meanDist;
    probe.meta[2] = meanDistSq;
    std::memcpy(&probe.meta[3], &cellTag, sizeof(cellTag));
}

uint32_t LightVolume::GetProbeCellTag(const LightVolumeProbe &probe)
{
    uint32_t cellTag = 0u;
    std::memcpy(&cellTag, &probe.meta[3], sizeof(cellTag));
    return cellTag;
}

bool LightVolume::GetCascadeLookup(const float position[3], uint32_t &outCascade,
                                   uint32_t &outBaseIndex, float outWeights[2][2][2]) const
{
    const int32_t cascade = FindCascade(position);
    if (cascade < 0)
    {
        return false;
    }

    Cascade description;
    GetCascade(uint32_t(cascade), description);

    uint32_t localBase[3] = {};
    ComputeTrilinearBaseAndWeights(position, description.origin, description.cellSize, kDim, localBase, outWeights);

    int32_t gridBase[3] = {};
    GetCascadeBaseCell(uint32_t(cascade), gridBase);
    const int32_t worldBase[3] = {
        gridBase[0] + int32_t(localBase[0]),
        gridBase[1] + int32_t(localBase[1]),
        gridBase[2] + int32_t(localBase[2]),
    };

    outCascade = uint32_t(cascade);
    outBaseIndex = GetCascadeToroidalProbeIndex(uint32_t(cascade), worldBase);
    return true;
}

bool LightVolume::GetLocalLookup(const float position[3], uint32_t &outLocalVolume,
                                 uint32_t &outBaseIndex, float outWeights[2][2][2]) const
{
    const int32_t localIndex = FindLocalVolume(position);
    if (localIndex < 0)
    {
        return false;
    }

    const LocalVolume &volume = localVolumes[localIndex];
    const float cellSize3[3] = {
        (volume.halfExtents[0] * 2.0f) / float(kLocalDim),
        (volume.halfExtents[1] * 2.0f) / float(kLocalDim),
        (volume.halfExtents[2] * 2.0f) / float(kLocalDim),
    };

    uint32_t base[3] = {};
    ComputeTrilinearBaseAndWeights3D(position, volume.origin, cellSize3, kLocalDim, base, outWeights);
    outLocalVolume = uint32_t(localIndex);
    outBaseIndex = GetLocalProbeIndex(uint32_t(localIndex), base[0], base[1], base[2]);
    return true;
}

namespace
{

bool SampleCascadeBox(const LightVolume &volume, uint32_t cascade, const ProbeQuery &query, float outRgb[3])
{
    LightVolume::Cascade description;
    volume.GetCascade(cascade, description);

    uint32_t localBase[3] = {};
    float weights[2][2][2] = {};
    ComputeTrilinearBaseAndWeights(
        query.position, description.origin, description.cellSize, LightVolume::kDim, localBase, weights);

    int32_t gridBase[3] = {};
    volume.GetCascadeBaseCell(cascade, gridBase);

    float accum[3] = {};
    float weightSum = 0.0f;
    for (uint32_t dz = 0; dz < 2; dz++)
    {
        for (uint32_t dy = 0; dy < 2; dy++)
        {
            for (uint32_t dx = 0; dx < 2; dx++)
            {
                const int32_t cellCoord[3] = {
                    gridBase[0] + int32_t(localBase[0] + dx),
                    gridBase[1] + int32_t(localBase[1] + dy),
                    gridBase[2] + int32_t(localBase[2] + dz),
                };
                ProbeCorner corner = {};
                corner.probeIndex = volume.GetCascadeToroidalProbeIndex(cascade, cellCoord);
                corner.expectedTag = LightVolume::PackCellTag(cascade, cellCoord);
                corner.trilinearWeight = weights[dz][dy][dx];
                for (int axis = 0; axis < 3; axis++)
                {
                    corner.position[axis] = (float(cellCoord[axis]) + 0.5f) * description.cellSize;
                }

                const LightVolumeProbe &probe = volume.Probe(corner.probeIndex);
                const float w = ComputeCornerWeight(query, probe, corner, description.cellSize);
                if (w <= 0.0f)
                {
                    continue;
                }

                float irradiance[3] = {};
                LightVolume::EvaluateIrradiance(probe.sh, query.normal, irradiance);
                for (int channel = 0; channel < 3; channel++)
                {
                    accum[channel] += irradiance[channel] * w;
                }
                weightSum += w;
            }
        }
    }

    if (weightSum <= 0.05f)
    {
        return false;
    }
    for (int channel = 0; channel < 3; channel++)
    {
        outRgb[channel] = accum[channel] / weightSum;
    }
    return true;
}

bool SampleLocalBox(const LightVolume &volume, uint32_t localVolume, uint32_t baseIndex,
                    const ProbeQuery &query, const float weights[2][2][2], float outRgb[3])
{
    const uint32_t volumeStart = LightVolume::kCascadeProbeCount + localVolume * LightVolume::kProbesPerLocalVolume;
    const uint32_t localBaseFlat = baseIndex - volumeStart;
    const uint32_t baseX = localBaseFlat % LightVolume::kLocalDim;
    const uint32_t baseY = (localBaseFlat / LightVolume::kLocalDim) % LightVolume::kLocalDim;
    const uint32_t baseZ = localBaseFlat / (LightVolume::kLocalDim * LightVolume::kLocalDim);

    float accum[3] = {};
    float weightSum = 0.0f;
    for (uint32_t dz = 0; dz < 2; dz++)
    {
        for (uint32_t dy = 0; dy < 2; dy++)
        {
            for (uint32_t dx = 0; dx < 2; dx++)
            {
                const int32_t cellCoord[3] = {
                    int32_t(baseX + dx),
                    int32_t(baseY + dy),
                    int32_t(baseZ + dz),
                };
                ProbeCorner corner = {};
                corner.probeIndex = volume.GetLocalProbeIndex(localVolume, baseX + dx, baseY + dy, baseZ + dz);
                corner.expectedTag = LightVolume::PackCellTag(LightVolume::kCascades + localVolume, cellCoord);
                corner.trilinearWeight = weights[dz][dy][dx];

                float cellSize = 0.0f;
                if (!volume.GetProbePosition(corner.probeIndex, corner.position, cellSize))
                {
                    continue;
                }

                const LightVolumeProbe &probe = volume.Probe(corner.probeIndex);
                const float w = ComputeCornerWeight(query, probe, corner, cellSize);
                if (w <= 0.0f)
                {
                    continue;
                }

                float irradiance[3] = {};
                LightVolume::EvaluateIrradiance(probe.sh, query.normal, irradiance);
                for (int channel = 0; channel < 3; channel++)
                {
                    accum[channel] += irradiance[channel] * w;
                }
                weightSum += w;
            }
        }
    }

    if (weightSum <= 0.05f)
    {
        return false;
    }
    for (int channel = 0; channel < 3; channel++)
    {
        outRgb[channel] = accum[channel] / weightSum;
    }
    return true;
}

} // namespace

bool LightVolume::SampleIrradiance(const float position[3], const float normal[3], float outRgb[3]) const
{
    outRgb[0] = outRgb[1] = outRgb[2] = 0.0f;
    const ProbeQuery query = MakeProbeQuery(position, normal);

    uint32_t localVolume = 0;
    uint32_t localBaseIndex = 0;
    float localWeights[2][2][2] = {};
    if (GetLocalLookup(position, localVolume, localBaseIndex, localWeights) &&
        SampleLocalBox(*this, localVolume, localBaseIndex, query, localWeights, outRgb))
    {
        return true;
    }

    const int32_t firstCascade = FindCascade(position);
    if (firstCascade < 0)
    {
        return false;
    }

    const uint32_t maxCascade = std::min(uint32_t(firstCascade) + 2u, kCascades);
    for (uint32_t cascade = uint32_t(firstCascade); cascade < maxCascade; cascade++)
    {
        if (SampleCascadeBox(*this, cascade, query, outRgb))
        {
            return true;
        }
    }

    return false;
}

void LightVolume::AccumulateRadiance(const float direction[3], const float rgb[3], float sh[4][3])
{
    const float basis[4] =
    {
        0.282095f,
        0.488603f * direction[0],
        0.488603f * direction[1],
        0.488603f * direction[2],
    };

    for (uint32_t band = 0; band < 4; band++)
    {
        for (uint32_t channel = 0; channel < 3; channel++)
        {
            sh[band][channel] += rgb[channel] * basis[band];
        }
    }
}

void LightVolume::NormalizeSh(float sh[4][3], uint32_t sampleCount)
{
    if (sampleCount == 0)
    {
        std::memset(sh, 0, sizeof(float) * 12);
        return;
    }

    const float scale = 4.0f * kPi / float(sampleCount);

    for (uint32_t band = 0; band < 4; band++)
    {
        for (uint32_t channel = 0; channel < 3; channel++)
        {
            sh[band][channel] *= scale;
        }
    }
}

void LightVolume::EvaluateIrradiance(const float sh[4][3], const float normal[3], float outRgb[3])
{
    const float basis[4] =
    {
        0.886227f,
        1.023328f * normal[0],
        1.023328f * normal[1],
        1.023328f * normal[2],
    };

    for (uint32_t channel = 0; channel < 3; channel++)
    {
        float irradiance = 0.0f;

        for (uint32_t band = 0; band < 4; band++)
        {
            irradiance += sh[band][channel] * basis[band];
        }

        outRgb[channel] = std::max(irradiance, 0.0f);
    }
}

void LightVolume::GetUpdateSchedule(uint32_t frameIndex, uint32_t &outCascade, int32_t &outLocalVolume) const
{
    outCascade = frameIndex % kCascades;
    outLocalVolume = -1;

    const uint32_t active = stats.activeLocalVolumes;
    if (active == 0)
    {
        return;
    }

    uint32_t ordinal = frameIndex % active;
    for (uint32_t index = 0; index < kMaxLocalVolumes; index++)
    {
        if (!localVolumes[index].enabled)
        {
            continue;
        }

        if (ordinal == 0)
        {
            outLocalVolume = int32_t(index);
            return;
        }

        ordinal--;
    }
}

LightVolumeProbe &LightVolume::Probe(uint32_t probeIndex)
{
    assert(probeIndex < kProbeCount);
    return probes[probeIndex];
}

const LightVolumeProbe &LightVolume::Probe(uint32_t probeIndex) const
{
    assert(probeIndex < kProbeCount);
    return probes[probeIndex];
}

void LightVolume::EncodeOctahedral(const float direction[3], float outUv[2])
{
    const float absSum = std::fabs(direction[0]) + std::fabs(direction[1]) + std::fabs(direction[2]);
    if (absSum <= kEpsilon)
    {
        outUv[0] = 0.5f;
        outUv[1] = 0.5f;
        return;
    }

    float ox = direction[0] / absSum;
    float oy = direction[1] / absSum;
    const float oz = direction[2] / absSum;
    if (oz < 0.0f)
    {
        const float sx = ox >= 0.0f ? 1.0f : -1.0f;
        const float sy = oy >= 0.0f ? 1.0f : -1.0f;
        const float nx = (1.0f - std::fabs(oy)) * sx;
        const float ny = (1.0f - std::fabs(ox)) * sy;
        ox = nx;
        oy = ny;
    }

    outUv[0] = std::clamp(ox * 0.5f + 0.5f, 0.0f, 1.0f);
    outUv[1] = std::clamp(oy * 0.5f + 0.5f, 0.0f, 1.0f);
}

void LightVolume::DecodeOctahedral(const float uv[2], float outDirection[3])
{
    const float ox = std::clamp(uv[0], 0.0f, 1.0f) * 2.0f - 1.0f;
    const float oy = std::clamp(uv[1], 0.0f, 1.0f) * 2.0f - 1.0f;
    float nx = ox;
    float ny = oy;
    const float nz = 1.0f - std::fabs(ox) - std::fabs(oy);
    if (nz < 0.0f)
    {
        const float sx = nx >= 0.0f ? 1.0f : -1.0f;
        const float sy = ny >= 0.0f ? 1.0f : -1.0f;
        const float fx = (1.0f - std::fabs(ny)) * sx;
        const float fy = (1.0f - std::fabs(nx)) * sy;
        nx = fx;
        ny = fy;
    }

    const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (len <= kEpsilon)
    {
        outDirection[0] = 0.0f;
        outDirection[1] = 0.0f;
        outDirection[2] = 1.0f;
        return;
    }

    const float invLen = 1.0f / len;
    outDirection[0] = nx * invLen;
    outDirection[1] = ny * invLen;
    outDirection[2] = nz * invLen;
}

void LightVolume::GetProbeAtlasTileOrigin(uint32_t probeIndex, uint32_t &outTexelX, uint32_t &outTexelY)
{
    outTexelX = (probeIndex % kOctaProbesPerRow) * kOctaTileStride;
    outTexelY = (probeIndex / kOctaProbesPerRow) * kOctaTileStride;
}

void LightVolume::MapOctaBorderTexel(uint32_t localX, uint32_t localY, uint32_t &outInnerX, uint32_t &outInnerY)
{
    const uint32_t maxInner = kOctaTileInner;
    const uint32_t lastTile = kOctaTileStride - 1u;
    const bool xMin = (localX == 0u);
    const bool xMax = (localX == lastTile);
    const bool yMin = (localY == 0u);
    const bool yMax = (localY == lastTile);

    if ((xMin || xMax) && (yMin || yMax))
    {
        outInnerX = xMin ? maxInner : 1u;
        outInnerY = yMin ? maxInner : 1u;
        return;
    }
    if (xMin || xMax)
    {
        outInnerX = xMin ? 1u : maxInner;
        outInnerY = (kOctaTileInner + 1u) - std::clamp(localY, 1u, maxInner);
        return;
    }
    if (yMin || yMax)
    {
        outInnerX = (kOctaTileInner + 1u) - std::clamp(localX, 1u, maxInner);
        outInnerY = yMin ? 1u : maxInner;
        return;
    }

    outInnerX = std::clamp(localX, 1u, maxInner);
    outInnerY = std::clamp(localY, 1u, maxInner);
}

void LightVolume::SampleOctahedralTileRgb9E5(const uint32_t tileTexels[kOctaTileStride * kOctaTileStride],
                                             const float direction[3], float outRgb[3])
{
    float uv[2] = {};
    EncodeOctahedral(direction, uv);

    const float fx = uv[0] * float(kOctaTileInner) + 0.5f;
    const float fy = uv[1] * float(kOctaTileInner) + 0.5f;
    const uint32_t x0 = uint32_t(std::clamp(int(std::floor(fx)), 0, int(kOctaTileStride - 2u)));
    const uint32_t y0 = uint32_t(std::clamp(int(std::floor(fy)), 0, int(kOctaTileStride - 2u)));
    const float tx = std::clamp(fx - float(x0), 0.0f, 1.0f);
    const float ty = std::clamp(fy - float(y0), 0.0f, 1.0f);
    const float weights[4] = {
        (1.0f - tx) * (1.0f - ty),
        tx * (1.0f - ty),
        (1.0f - tx) * ty,
        tx * ty,
    };
    const uint32_t coords[4][2] = {
        { x0, y0 },
        { x0 + 1u, y0 },
        { x0, y0 + 1u },
        { x0 + 1u, y0 + 1u },
    };

    outRgb[0] = 0.0f;
    outRgb[1] = 0.0f;
    outRgb[2] = 0.0f;
    for (int tap = 0; tap < 4; tap++)
    {
        float decoded[3] = {};
        RadianceCache::DecodeRgb9E5(tileTexels[coords[tap][1] * kOctaTileStride + coords[tap][0]], decoded);
        outRgb[0] += decoded[0] * weights[tap];
        outRgb[1] += decoded[1] * weights[tap];
        outRgb[2] += decoded[2] * weights[tap];
    }
}

void LightVolume::RebuildStats()
{
    stats.cascades = kCascades;
    stats.probesPerCascade = kProbesPerCascade;
    stats.localVolumes = kMaxLocalVolumes;
    stats.activeLocalVolumes = 0;
    stats.baseBounds = kBaseBounds;

    for (const LocalVolume &volume : localVolumes)
    {
        if (volume.enabled)
        {
            stats.activeLocalVolumes++;
        }
    }
}

namespace
{

struct SlotCandidate
{
    uint32_t authoredIndex = 0;
    float distSq = 0.0f;
    float halfVol = 0.0f;
};

float PointToAabbDistSq(const float point[3], const float center[3], const float halfExtents[3])
{
    float distSq = 0.0f;
    for (int axis = 0; axis < 3; axis++)
    {
        const float p = (point != nullptr && std::isfinite(point[axis])) ? point[axis] : 0.0f;
        const float delta = std::max(0.0f, std::fabs(p - center[axis]) - halfExtents[axis]);
        distSq += delta * delta;
    }
    return distSq;
}

struct ClusterRoomBox
{
    float mins[3] = {};
    float maxs[3] = {};
    float contentVolume = 0.0f;
    bool seesSky = false;
    bool merged = false;
};

float ComputeBoxVolume(const float mins[3], const float maxs[3])
{
    const float sx = std::max(0.0f, maxs[0] - mins[0]);
    const float sy = std::max(0.0f, maxs[1] - mins[1]);
    const float sz = std::max(0.0f, maxs[2] - mins[2]);
    return sx * sy * sz;
}

float ComputeIntersectionVolume(const ClusterRoomBox &a, const ClusterRoomBox &b)
{
    float lo[3] = {};
    float hi[3] = {};
    for (int axis = 0; axis < 3; axis++)
    {
        lo[axis] = std::max(a.mins[axis], b.mins[axis]);
        hi[axis] = std::min(a.maxs[axis], b.maxs[axis]);
        if (lo[axis] >= hi[axis])
        {
            return 0.0f;
        }
    }
    return ComputeBoxVolume(lo, hi);
}

bool TryMergeClusterRoomBox(ClusterRoomBox &dst, const ClusterRoomBox &cand)
{
    if (dst.seesSky != cand.seesSky)
    {
        return false;
    }

    int sharedFaceAxes = 0;
    float unionMins[3] = {};
    float unionMaxs[3] = {};
    float maxSpan = 0.0f;
    for (int axis = 0; axis < 3; axis++)
    {
        const float gap = std::max(dst.mins[axis], cand.mins[axis]) -
                          std::min(dst.maxs[axis], cand.maxs[axis]);
        if (gap > 0.40f)
        {
            return false;
        }
        if (gap <= -0.50f)
        {
            sharedFaceAxes++;
        }
        unionMins[axis] = std::min(dst.mins[axis], cand.mins[axis]);
        unionMaxs[axis] = std::max(dst.maxs[axis], cand.maxs[axis]);
        maxSpan = std::max(maxSpan, unionMaxs[axis] - unionMins[axis]);
    }

    if (sharedFaceAxes < 2 || maxSpan > 24.0f)
    {
        return false;
    }

    const float unionVol = ComputeBoxVolume(unionMins, unionMaxs);
    const float combinedContent = dst.contentVolume + cand.contentVolume;
    if (!(unionVol > 0.0f) || combinedContent < unionVol * 0.45f)
    {
        return false;
    }

    std::memcpy(dst.mins, unionMins, sizeof(unionMins));
    std::memcpy(dst.maxs, unionMaxs, sizeof(unionMaxs));
    dst.contentVolume = std::min(combinedContent, unionVol);
    return true;
}

bool TryBuildSingleClusterRoomBox(const QrLocalLightVolumeGenInfo &info, uint32_t c,
                                  float invUnitsPerMeter, ClusterRoomBox &outBox)
{
    if (info.pClusterFlags != nullptr &&
        (info.pClusterFlags[c] & (QR_WORLD_CLUSTER_SOLID_BIT | QR_WORLD_CLUSTER_LIQUID_BIT)) != 0u)
    {
        return false;
    }

    outBox = {};
    float minSpan = 1e30f;
    float maxSpan = 0.0f;
    for (int axis = 0; axis < 3; axis++)
    {
        const float lo = info.pClusterMins[c].data[axis] * invUnitsPerMeter;
        const float hi = info.pClusterMaxs[c].data[axis] * invUnitsPerMeter;
        if (!std::isfinite(lo) || !std::isfinite(hi) || !(hi > lo))
        {
            return false;
        }
        outBox.mins[axis] = lo;
        outBox.maxs[axis] = hi;
        const float span = hi - lo;
        minSpan = std::min(minSpan, span);
        maxSpan = std::max(maxSpan, span);
    }
    if (minSpan < 1.0f || maxSpan > 96.0f)
    {
        return false;
    }

    outBox.seesSky = info.pClusterSkyVisibility != nullptr &&
                     (info.pClusterSkyVisibility[c >> 3u] & uint8_t(1u << (c & 7u))) != 0u;
    if (outBox.seesSky && maxSpan > 48.0f)
    {
        return false;
    }

    outBox.contentVolume = ComputeBoxVolume(outBox.mins, outBox.maxs);
    return outBox.contentVolume >= 6.0f;
}

void CollectClusterRoomBoxes(const QrLocalLightVolumeGenInfo &info, float invUnitsPerMeter,
                             std::vector<ClusterRoomBox> &outBoxes)
{
    if (info.pClusterMins == nullptr || info.pClusterMaxs == nullptr || info.numClusters <= 1u)
    {
        return;
    }

    outBoxes.reserve(info.numClusters);
    for (uint32_t c = 1u; c < info.numClusters; c++)
    {
        ClusterRoomBox box = {};
        if (TryBuildSingleClusterRoomBox(info, c, invUnitsPerMeter, box))
        {
            outBoxes.push_back(box);
        }
    }
}

void MergeRoomClusterBoxes(std::vector<ClusterRoomBox> &boxes)
{
    std::sort(boxes.begin(), boxes.end(), [](const ClusterRoomBox &a, const ClusterRoomBox &b)
    {
        return a.contentVolume > b.contentVolume;
    });

    std::vector<ClusterRoomBox> mergedRooms;
    mergedRooms.reserve(boxes.size());
    for (size_t i = 0; i < boxes.size(); i++)
    {
        if (boxes[i].merged)
        {
            continue;
        }
        ClusterRoomBox room = boxes[i];
        bool grew = true;
        while (grew)
        {
            grew = false;
            for (size_t j = i + 1u; j < boxes.size(); j++)
            {
                if (!boxes[j].merged && TryMergeClusterRoomBox(room, boxes[j]))
                {
                    boxes[j].merged = true;
                    grew = true;
                }
            }
        }
        mergedRooms.push_back(room);
    }

    std::sort(mergedRooms.begin(), mergedRooms.end(), [](const ClusterRoomBox &a, const ClusterRoomBox &b)
    {
        const float scoreA = ComputeBoxVolume(a.mins, a.maxs) * (a.seesSky ? 0.60f : 1.50f);
        const float scoreB = ComputeBoxVolume(b.mins, b.maxs) * (b.seesSky ? 0.60f : 1.50f);
        return scoreA > scoreB;
    });
    boxes.swap(mergedRooms);
}

void WriteVolumeFromMetersBox(const float minsM[3], const float maxsM[3], float unitsPerMeter,
                              QrLightVolumeLocal &outVol)
{
    outVol = {};
    float maxHalf = 0.0f;
    for (int axis = 0; axis < 3; axis++)
    {
        const float centerM = 0.5f * (minsM[axis] + maxsM[axis]);
        const float halfM = std::clamp(0.5f * (maxsM[axis] - minsM[axis]), 1.25f, 16.0f);
        outVol.origin.data[axis] = centerM * unitsPerMeter;
        outVol.halfExtents.data[axis] = halfM * unitsPerMeter;
        maxHalf = std::max(maxHalf, outVol.halfExtents.data[axis]);
    }
    outVol.bounds = maxHalf * 2.0f;
}

void GenerateFallbackBoundsVolumes(const QrLocalLightVolumeGenInfo &info, float unitsPerMeter,
                                   float invUnitsPerMeter, uint32_t maxOut,
                                   QrLightVolumeLocal *outVolumes, uint32_t &outCount)
{
    if (info.hasSceneBounds == QR_FALSE)
    {
        return;
    }

    float minsM[3] = {};
    float maxsM[3] = {};
    uint32_t tiles[3] = { 1u, 1u, 1u };
    for (int axis = 0; axis < 3; axis++)
    {
        minsM[axis] = info.sceneBoundsMin.data[axis] * invUnitsPerMeter;
        maxsM[axis] = info.sceneBoundsMax.data[axis] * invUnitsPerMeter;
        const float span = maxsM[axis] - minsM[axis];
        if (!std::isfinite(span) || !(span > 0.5f))
        {
            return;
        }
        tiles[axis] = std::clamp(uint32_t(std::ceil(span / 24.0f)), 1u, (axis == 2) ? 2u : 4u);
    }

    for (uint32_t tz = 0u; tz < tiles[2] && outCount < maxOut; tz++)
    {
        for (uint32_t ty = 0u; ty < tiles[1] && outCount < maxOut; ty++)
        {
            for (uint32_t tx = 0u; tx < tiles[0] && outCount < maxOut; tx++)
            {
                const uint32_t idx[3] = { tx, ty, tz };
                float subMin[3] = {};
                float subMax[3] = {};
                for (int axis = 0; axis < 3; axis++)
                {
                    const float step = (maxsM[axis] - minsM[axis]) / float(tiles[axis]);
                    subMin[axis] = minsM[axis] + float(idx[axis]) * step;
                    subMax[axis] = subMin[axis] + step;
                }
                if (outVolumes != nullptr)
                {
                    WriteVolumeFromMetersBox(subMin, subMax, unitsPerMeter, outVolumes[outCount]);
                }
                outCount++;
            }
        }
    }
}

void AssignStickySlotCandidates(const std::vector<SlotCandidate> &candidates, uint32_t slotCap,
                                const int32_t *prevAuthoredBySlot, int32_t *outAuthoredBySlot)
{
    std::vector<uint8_t> placed(candidates.size(), 0u);
    if (prevAuthoredBySlot != nullptr)
    {
        for (uint32_t slot = 0u; slot < slotCap; slot++)
        {
            const int32_t prevAuthored = prevAuthoredBySlot[slot];
            if (prevAuthored < 0)
            {
                continue;
            }
            for (size_t c = 0; c < candidates.size(); c++)
            {
                if (placed[c] == 0u && int32_t(candidates[c].authoredIndex) == prevAuthored)
                {
                    outAuthoredBySlot[slot] = prevAuthored;
                    placed[c] = 1u;
                    break;
                }
            }
        }
    }

    uint32_t nextFreeSlot = 0u;
    for (size_t c = 0; c < candidates.size(); c++)
    {
        if (placed[c] != 0u)
        {
            continue;
        }
        while (nextFreeSlot < slotCap && outAuthoredBySlot[nextFreeSlot] >= 0)
        {
            nextFreeSlot++;
        }
        if (nextFreeSlot < slotCap)
        {
            outAuthoredBySlot[nextFreeSlot++] = int32_t(candidates[c].authoredIndex);
        }
    }
}

} // namespace

uint32_t LightVolume::SelectActiveLocalSlots(const float viewPosition[3], uint32_t maxSlots,
                                             const int32_t *prevAuthoredBySlot,
                                             int32_t *outAuthoredBySlot) const
{
    const uint32_t slotCap = std::min(maxSlots, kMaxActiveLocalSlots);
    if (slotCap == 0u || outAuthoredBySlot == nullptr)
    {
        return 0u;
    }
    std::fill_n(outAuthoredBySlot, slotCap, -1);

    std::vector<SlotCandidate> candidates;
    candidates.reserve(stats.activeLocalVolumes);
    for (uint32_t i = 0u; i < kMaxLocalVolumes; i++)
    {
        const LocalVolume &vol = localVolumes[i];
        if (!vol.enabled)
        {
            continue;
        }
        SlotCandidate cand;
        cand.authoredIndex = i;
        cand.distSq = PointToAabbDistSq(viewPosition, vol.origin, vol.halfExtents);
        cand.halfVol = vol.halfExtents[0] * vol.halfExtents[1] * vol.halfExtents[2];
        candidates.push_back(cand);
    }
    if (candidates.empty())
    {
        return 0u;
    }

    std::sort(candidates.begin(), candidates.end(), [](const SlotCandidate &a, const SlotCandidate &b)
    {
        if (a.distSq != b.distSq)
        {
            return a.distSq < b.distSq;
        }
        return (a.halfVol != b.halfVol) ? (a.halfVol < b.halfVol) : (a.authoredIndex < b.authoredIndex);
    });
    if (candidates.size() > slotCap)
    {
        candidates.resize(slotCap);
    }

    AssignStickySlotCandidates(candidates, slotCap, prevAuthoredBySlot, outAuthoredBySlot);

    uint32_t activeSpan = 0u;
    for (uint32_t slot = 0u; slot < slotCap; slot++)
    {
        if (outAuthoredBySlot[slot] >= 0)
        {
            activeSpan = slot + 1u;
        }
    }
    return activeSpan;
}

QrResult LightVolume::GenerateLocalVolumes(const QrLocalLightVolumeGenInfo &info,
                                           QrLightVolumeLocal *outVolumes, uint32_t &outCount)
{
    outCount = 0u;
    const float unitsPerMeter =
        (std::isfinite(info.unitsPerMeter) && info.unitsPerMeter > 0.0f) ? info.unitsPerMeter : 1.0f;
    const float invUnitsPerMeter = 1.0f / unitsPerMeter;
    const uint32_t maxOut = (info.maxVolumes == 0u || info.maxVolumes > kMaxLocalVolumes)
        ? kMaxLocalVolumes
        : info.maxVolumes;

    std::vector<ClusterRoomBox> rooms;
    CollectClusterRoomBoxes(info, invUnitsPerMeter, rooms);
    if (rooms.empty())
    {
        GenerateFallbackBoundsVolumes(info, unitsPerMeter, invUnitsPerMeter, maxOut, outVolumes, outCount);
        return QR_SUCCESS;
    }

    MergeRoomClusterBoxes(rooms);

    std::vector<ClusterRoomBox> accepted;
    accepted.reserve(maxOut);
    for (const ClusterRoomBox &cand : rooms)
    {
        if (outCount >= maxOut)
        {
            break;
        }
        const float candVol = ComputeBoxVolume(cand.mins, cand.maxs);
        if (candVol < 8.0f)
        {
            continue;
        }

        bool redundant = false;
        for (const ClusterRoomBox &prev : accepted)
        {
            const float inter = ComputeIntersectionVolume(cand, prev);
            const float prevVol = ComputeBoxVolume(prev.mins, prev.maxs);
            if (inter >= candVol * 0.75f && candVol >= prevVol * 0.50f)
            {
                redundant = true;
                break;
            }
        }
        if (redundant)
        {
            continue;
        }

        accepted.push_back(cand);
        if (outVolumes != nullptr)
        {
            WriteVolumeFromMetersBox(cand.mins, cand.maxs, unitsPerMeter, outVolumes[outCount]);
        }
        outCount++;
    }

    return QR_SUCCESS;
}

} // namespace qray

extern "C" QrResult QRCONV qrGenerateLocalLightVolumes(const QrLocalLightVolumeGenInfo *pGenInfo,
                                                       QrLightVolumeLocal *pOutVolumes,
                                                       uint32_t *pOutCount)
{
    if (pGenInfo == nullptr || pOutCount == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }

    return qray::LightVolume::GenerateLocalVolumes(*pGenInfo, pOutVolumes, *pOutCount);
}
