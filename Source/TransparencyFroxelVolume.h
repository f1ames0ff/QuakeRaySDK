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
// CPU reference for the unified frustum transparency froxel irradiance volume:
// 96 x 54 x 48 froxels (64 x 36 x 32 low, 128 x 72 x 64 high), each holding a 4-coefficient RGB SH probe.

#pragma once

#include <cstdint>
#include <vector>

namespace qray
{

struct TransparencyFroxelProbe
{
    float sh[4][3];
};

static_assert(sizeof(TransparencyFroxelProbe) == 48,
              "TransparencyFroxelProbe has to keep the 48-byte SH4 RGB layout");

class TransparencyFroxelVolume
{
public:
    static constexpr uint32_t kDimX = 96;
    static constexpr uint32_t kDimY = 54;
    static constexpr uint32_t kDimZ = 48;
    static constexpr uint32_t kProbeCount = kDimX * kDimY * kDimZ;

    static constexpr uint32_t kLowDimX = 64;
    static constexpr uint32_t kLowDimY = 36;
    static constexpr uint32_t kLowDimZ = 32;
    static constexpr uint32_t kLowProbeCount = kLowDimX * kLowDimY * kLowDimZ;
    static constexpr uint32_t kHighDimX = 128;
    static constexpr uint32_t kHighDimY = 72;
    static constexpr uint32_t kHighDimZ = 64;
    static constexpr uint32_t kHighProbeCount = kHighDimX * kHighDimY * kHighDimZ;

    explicit TransparencyFroxelVolume(uint32_t dimX = kDimX,
                                      uint32_t dimY = kDimY,
                                      uint32_t dimZ = kDimZ);

    static void GetTierDimensions(uint32_t quality, uint32_t outDims[3]);
    static float FrustumSliceToDistance(float slice01, float nearD, float farD);
    static float FrustumDistanceToSlice(float dist, float nearD, float farD);
    static void ComputeSnappedOrigin(const float cameraPosition[3],
                                     const float boxSize[3],
                                     const uint32_t gridDims[3],
                                     float outOrigin[3]);

    void SetBounds(const float origin[3], const float size[3]);
    bool GetBounds(float outOrigin[3], float outSize[3]) const;
    void GetDimensions(uint32_t outDims[3]) const;
    uint32_t GetProbeCount() const;

    bool SampleIrradiance(const float position[3], const float normal[3], float outRgb[3]) const;

    TransparencyFroxelProbe &Probe(uint32_t x, uint32_t y, uint32_t z);
    const TransparencyFroxelProbe &Probe(uint32_t x, uint32_t y, uint32_t z) const;

    static void AccumulateRadiance(const float direction[3], const float rgb[3], float sh[4][3]);
    static void NormalizeSh(float sh[4][3], uint32_t sampleCount);
    static void EvaluateIrradiance(const float sh[4][3], const float normal[3], float outRgb[3]);

private:
    uint32_t dims[3] = { kDimX, kDimY, kDimZ };
    float origin[3] = {};
    float size[3] = {};
    std::vector<TransparencyFroxelProbe> probes;
};

}
