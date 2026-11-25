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

float Clamp01(float value)
{
    return std::max(0.0f, std::min(1.0f, value));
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

void ComputeTrilinearBaseAndWeights(const float position[3], const float center[3], float cellSize,
                                    uint32_t dim, uint32_t outBase[3], float outWeights[2][2][2])
{
    float frac[3] = {};
    for (int axis = 0; axis < 3; axis++)
    {
        const float index = (position[axis] - center[axis]) / cellSize + float(dim) * 0.5f;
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

} // namespace

LightVolume::LightVolume()
{
    probes.assign(kProbeCount, LightVolumeProbe{});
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
    for (int axis = 0; axis < 3; axis++)
    {
        cameraOrigin[axis] = std::floor(origin[axis] / kSnap + 0.5f) * kSnap;
    }
}

void LightVolume::GetCameraOrigin(float outOrigin[3]) const
{
    std::memcpy(outOrigin, cameraOrigin, sizeof(cameraOrigin));
}

void LightVolume::GetCascade(uint32_t cascade, Cascade &outCascade) const
{
    assert(cascade < kCascades);

    outCascade.bounds = kBaseBounds * std::exp2(float(cascade));
    outCascade.cellSize = outCascade.bounds / float(kDim);
    std::memcpy(outCascade.origin, cameraOrigin, sizeof(cameraOrigin));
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
    assert(index < kMaxLocalVolumes);

    LocalVolume &volume = localVolumes[index];
    std::memcpy(volume.origin, origin, sizeof(volume.origin));
    volume.bounds = std::max(bounds, 0.0f);
    volume.enabled = enabled && volume.bounds > 0.0f;

    RebuildStats();
}

int32_t LightVolume::FindLocalVolume(const float position[3]) const
{
    int32_t best = -1;
    float bestBounds = 0.0f;

    for (uint32_t index = 0; index < kMaxLocalVolumes; index++)
    {
        const LocalVolume &volume = localVolumes[index];
        if (!volume.enabled || !ContainsBox(position, volume.origin, volume.bounds))
        {
            continue;
        }

        if (best < 0 || volume.bounds < bestBounds)
        {
            best = int32_t(index);
            bestBounds = volume.bounds;
        }
    }

    return best;
}

uint32_t LightVolume::GetCascadeProbeIndex(uint32_t cascade, uint32_t x, uint32_t y, uint32_t z) const
{
    assert(cascade < kCascades && x < kDim && y < kDim && z < kDim);
    return cascade * kProbesPerCascade + (z * kDim + y) * kDim + x;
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

    float center[3] = {};
    float bounds = 0.0f;
    uint32_t coordinates[3] = {};

    if (probeIndex < kCascadeProbeCount)
    {
        const uint32_t cascade = probeIndex / kProbesPerCascade;
        const uint32_t local = probeIndex % kProbesPerCascade;
        Cascade description;
        GetCascade(cascade, description);
        outCellSize = description.cellSize;
        bounds = description.bounds;
        std::memcpy(center, description.origin, sizeof(center));
        coordinates[0] = local % kDim;
        coordinates[1] = (local / kDim) % kDim;
        coordinates[2] = local / (kDim * kDim);
    }
    else
    {
        const uint32_t localIndex = (probeIndex - kCascadeProbeCount) / kProbesPerLocalVolume;
        const uint32_t local = (probeIndex - kCascadeProbeCount) % kProbesPerLocalVolume;
        if (localIndex >= kMaxLocalVolumes || !localVolumes[localIndex].enabled)
        {
            return false;
        }

        const LocalVolume &volume = localVolumes[localIndex];
        outCellSize = volume.bounds / float(kLocalDim);
        bounds = volume.bounds;
        std::memcpy(center, volume.origin, sizeof(center));
        coordinates[0] = local % kLocalDim;
        coordinates[1] = (local / kLocalDim) % kLocalDim;
        coordinates[2] = local / (kLocalDim * kLocalDim);
    }

    for (int axis = 0; axis < 3; axis++)
    {
        outPosition[axis] = center[axis] - bounds * 0.5f +
            (float(coordinates[axis]) + 0.5f) * outCellSize;
    }

    return true;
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

    uint32_t base[3] = {};
    ComputeTrilinearBaseAndWeights(position, description.origin, description.cellSize, kDim, base, outWeights);
    outCascade = uint32_t(cascade);
    outBaseIndex = GetCascadeProbeIndex(uint32_t(cascade), base[0], base[1], base[2]);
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
    const float cellSize = volume.bounds / float(kLocalDim);

    uint32_t base[3] = {};
    ComputeTrilinearBaseAndWeights(position, volume.origin, cellSize, kLocalDim, base, outWeights);
    outLocalVolume = uint32_t(localIndex);
    outBaseIndex = GetLocalProbeIndex(uint32_t(localIndex), base[0], base[1], base[2]);
    return true;
}

bool LightVolume::SampleIrradiance(const float position[3], const float normal[3], float outRgb[3]) const
{
    outRgb[0] = outRgb[1] = outRgb[2] = 0.0f;

    uint32_t baseIndex = 0;
    uint32_t localVolume = 0;
    uint32_t cascade = 0;
    uint32_t dim = kDim;
    float weights[2][2][2] = {};

    if (GetLocalLookup(position, localVolume, baseIndex, weights))
    {
        dim = kLocalDim;
    }
    else if (!GetCascadeLookup(position, cascade, baseIndex, weights))
    {
        return false;
    }

    for (uint32_t dz = 0; dz < 2; dz++)
    {
        for (uint32_t dy = 0; dy < 2; dy++)
        {
            for (uint32_t dx = 0; dx < 2; dx++)
            {
                const float weight = weights[dz][dy][dx];
                if (weight <= 0.0f)
                {
                    continue;
                }

                const uint32_t probeIndex = baseIndex + dx + dim * dy + dim * dim * dz;
                float irradiance[3] = {};
                EvaluateIrradiance(probes[probeIndex].sh, normal, irradiance);

                for (int channel = 0; channel < 3; channel++)
                {
                    outRgb[channel] += irradiance[channel] * weight;
                }
            }
        }
    }

    return true;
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
        outRgb[channel] = 0.0f;

        for (uint32_t band = 0; band < 4; band++)
        {
            outRgb[channel] += sh[band][channel] * basis[band];
        }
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

}
