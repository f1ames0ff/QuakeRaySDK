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
// CPU reference for the transparency froxel irradiance volume: 64 x 32 x 64 froxels,
// each holding a 4-coefficient RGB SH probe.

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
    static constexpr uint32_t kDimX = 64;
    static constexpr uint32_t kDimY = 32;
    static constexpr uint32_t kDimZ = 64;
    static constexpr uint32_t kProbeCount = kDimX * kDimY * kDimZ;

    static constexpr uint32_t kLowDimX = 32;
    static constexpr uint32_t kLowDimY = 16;
    static constexpr uint32_t kLowDimZ = 32;
    static constexpr uint32_t kHighDimX = 128;
    static constexpr uint32_t kHighDimY = 64;
    static constexpr uint32_t kHighDimZ = 128;
    static constexpr uint32_t kHighProbeCount = kHighDimX * kHighDimY * kHighDimZ;

    TransparencyFroxelVolume();

    void SetBounds(const float origin[3], const float size[3]);
    bool GetBounds(float outOrigin[3], float outSize[3]) const;

    bool SampleIrradiance(const float position[3], const float normal[3], float outRgb[3]) const;

    TransparencyFroxelProbe &Probe(uint32_t x, uint32_t y, uint32_t z);
    const TransparencyFroxelProbe &Probe(uint32_t x, uint32_t y, uint32_t z) const;

    static void AccumulateRadiance(const float direction[3], const float rgb[3], float sh[4][3]);
    static void NormalizeSh(float sh[4][3], uint32_t sampleCount);
    static void EvaluateIrradiance(const float sh[4][3], const float normal[3], float outRgb[3]);

private:
    float origin[3] = {};
    float size[3] = {};
    std::vector<TransparencyFroxelProbe> probes;
};

}
