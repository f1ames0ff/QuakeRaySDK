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

#include "TransparencyFroxelVolume.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace qray
{

namespace
{

constexpr float kPi = 3.14159265358979323846f;

bool IsProbeValid(const TransparencyFroxelProbe &probe)
{
    return std::isfinite(probe.sh[0][0]) && probe.sh[0][0] >= 0.0f;
}

bool ComputeTrilinearCoords(const float position[3], const float origin[3],
                            const float size[3], const uint32_t dims[3],
                            uint32_t outBase[3], float outFrac[3])
{
    for (int axis = 0; axis < 3; axis++)
    {
        const uint32_t dim = dims[axis];
        const float cell = size[axis] / float(dim);
        const float index = (position[axis] - origin[axis]) / cell - 0.5f;

        if (index < -0.5f || index > float(dim - 1) + 0.5f)
        {
            return false;
        }

        const float value = std::floor(index);
        outBase[axis] = uint32_t(std::max(0.0f, std::min(value, float(dim - 2))));
        outFrac[axis] = std::clamp(index - float(outBase[axis]), 0.0f, 1.0f);
    }
    return true;
}

void AccumulateWeightedProbe(const TransparencyFroxelProbe &probe, float weight,
                             float sh[4][3], float &validWeight)
{
    if (!IsProbeValid(probe))
    {
        return;
    }

    validWeight += weight;
    for (uint32_t band = 0; band < 4; band++)
    {
        for (uint32_t channel = 0; channel < 3; channel++)
        {
            sh[band][channel] += probe.sh[band][channel] * weight;
        }
    }
}

void ScaleSh(float sh[4][3], float factor)
{
    for (uint32_t band = 0; band < 4; band++)
    {
        for (uint32_t channel = 0; channel < 3; channel++)
        {
            sh[band][channel] *= factor;
        }
    }
}

} // namespace

TransparencyFroxelVolume::TransparencyFroxelVolume(uint32_t dimX, uint32_t dimY, uint32_t dimZ)
    : dims{ std::max(dimX, 2u), std::max(dimY, 2u), std::max(dimZ, 2u) }
    , probes(size_t(dims[0]) * size_t(dims[1]) * size_t(dims[2]))
{
    const float defaultOrigin[3] = { -16.0f, -16.0f, -16.0f };
    const float defaultSize[3] = { 32.0f, 32.0f, 32.0f };
    SetBounds(defaultOrigin, defaultSize);
}

void TransparencyFroxelVolume::GetTierDimensions(uint32_t quality, uint32_t outDims[3])
{
    if (outDims == nullptr)
    {
        return;
    }

    if (quality == 0u)
    {
        outDims[0] = kLowDimX;
        outDims[1] = kLowDimY;
        outDims[2] = kLowDimZ;
    }
    else if (quality == 2u)
    {
        outDims[0] = kHighDimX;
        outDims[1] = kHighDimY;
        outDims[2] = kHighDimZ;
    }
    else
    {
        outDims[0] = kDimX;
        outDims[1] = kDimY;
        outDims[2] = kDimZ;
    }
}

float TransparencyFroxelVolume::FrustumSliceToDistance(float slice01, float nearD, float farD)
{
    const float safeNear = std::max(nearD, 0.05f);
    const float safeFar = std::max(farD, safeNear + 1.0f);
    const float t = std::clamp(slice01, 0.0f, 1.0f);
    return safeNear * std::pow(safeFar / safeNear, t);
}

float TransparencyFroxelVolume::FrustumDistanceToSlice(float dist, float nearD, float farD)
{
    const float safeNear = std::max(nearD, 0.05f);
    const float safeFar = std::max(farD, safeNear + 1.0f);
    if (!std::isfinite(dist) || !(dist >= safeNear))
    {
        return -1.0f;
    }
    if (dist > safeFar)
    {
        return 2.0f;
    }
    return std::log(dist / safeNear) / std::log(safeFar / safeNear);
}

void TransparencyFroxelVolume::ComputeSnappedOrigin(const float cameraPosition[3],
                                                    const float boxSize[3],
                                                    const uint32_t gridDims[3],
                                                    float outOrigin[3])
{
    if (cameraPosition == nullptr || boxSize == nullptr || gridDims == nullptr || outOrigin == nullptr)
    {
        return;
    }

    for (int axis = 0; axis < 3; axis++)
    {
        const float dim = float(std::max(gridDims[axis], 1u));
        const float sizeAxis = std::max(boxSize[axis], 1.0f);
        const float cell = sizeAxis / dim;
        const float snappedCam = std::floor(cameraPosition[axis] / cell + 0.5f) * cell;
        outOrigin[axis] = snappedCam - 0.5f * sizeAxis;
    }
}

void TransparencyFroxelVolume::SetBounds(const float newOrigin[3], const float newSize[3])
{
    for (int axis = 0; axis < 3; axis++)
    {
        origin[axis] = newOrigin[axis];
        size[axis] = std::max(newSize[axis], 1.0f);
    }
}

bool TransparencyFroxelVolume::GetBounds(float outOrigin[3], float outSize[3]) const
{
    if (outOrigin == nullptr || outSize == nullptr)
    {
        return false;
    }

    std::memcpy(outOrigin, origin, sizeof(origin));
    std::memcpy(outSize, size, sizeof(size));
    return true;
}

void TransparencyFroxelVolume::GetDimensions(uint32_t outDims[3]) const
{
    if (outDims == nullptr)
    {
        return;
    }

    std::memcpy(outDims, dims, sizeof(dims));
}

uint32_t TransparencyFroxelVolume::GetProbeCount() const
{
    return dims[0] * dims[1] * dims[2];
}

TransparencyFroxelProbe &TransparencyFroxelVolume::Probe(uint32_t x, uint32_t y, uint32_t z)
{
    const uint32_t index = (z * dims[1] + y) * dims[0] + x;
    return probes[index];
}

const TransparencyFroxelProbe &TransparencyFroxelVolume::Probe(uint32_t x, uint32_t y, uint32_t z) const
{
    const uint32_t index = (z * dims[1] + y) * dims[0] + x;
    return probes[index];
}

void TransparencyFroxelVolume::AccumulateRadiance(const float direction[3], const float rgb[3],
                                                   float sh[4][3])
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

void TransparencyFroxelVolume::NormalizeSh(float sh[4][3], uint32_t sampleCount)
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

void TransparencyFroxelVolume::EvaluateIrradiance(const float sh[4][3], const float normal[3],
                                                   float outRgb[3])
{
    const float lenSq = normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2];
    const float invLen = (std::isfinite(lenSq) && lenSq > 1e-12f) ? (1.0f / std::sqrt(lenSq)) : 0.0f;
    const float nx = invLen > 0.0f ? (normal[0] * invLen) : 0.0f;
    const float ny = invLen > 0.0f ? (normal[1] * invLen) : 0.0f;
    const float nz = invLen > 0.0f ? (normal[2] * invLen) : 0.0f;

    for (uint32_t channel = 0; channel < 3; channel++)
    {
        const float irradiance = 0.886227f * sh[0][channel] +
                                 1.023328f * (sh[1][channel] * nx + sh[2][channel] * ny + sh[3][channel] * nz);
        outRgb[channel] = std::max(irradiance, 0.0f);
    }
}

bool TransparencyFroxelVolume::SampleIrradiance(const float position[3], const float normal[3],
                                                float outRgb[3]) const
{
    if (position == nullptr || normal == nullptr || outRgb == nullptr)
    {
        return false;
    }

    uint32_t base[3] = {};
    float frac[3] = {};
    if (!ComputeTrilinearCoords(position, origin, size, dims, base, frac))
    {
        return false;
    }

    float sh[4][3] = {};
    float validWeight = 0.0f;

    for (uint32_t corner = 0; corner < 8u; corner++)
    {
        const uint32_t dx = corner & 1u;
        const uint32_t dy = (corner >> 1u) & 1u;
        const uint32_t dz = (corner >> 2u) & 1u;
        const float wx = dx != 0u ? frac[0] : (1.0f - frac[0]);
        const float wy = dy != 0u ? frac[1] : (1.0f - frac[1]);
        const float wz = dz != 0u ? frac[2] : (1.0f - frac[2]);
        AccumulateWeightedProbe(Probe(base[0] + dx, base[1] + dy, base[2] + dz),
                                wx * wy * wz, sh, validWeight);
    }

    if (!(validWeight > 1e-6f))
    {
        outRgb[0] = outRgb[1] = outRgb[2] = 0.0f;
        return false;
    }

    ScaleSh(sh, 1.0f / validWeight);
    EvaluateIrradiance(sh, normal, outRgb);
    return true;
}

}
