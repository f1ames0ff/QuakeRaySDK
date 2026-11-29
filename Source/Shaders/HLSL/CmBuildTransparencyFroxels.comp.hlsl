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
// Transparency froxel light-scattering fill. One thread owns one SH4 probe: initializes from the
// world Light Volume SH without injecting unoccluded fallback sky or unshadowed local lights.

#define DESC_SET_GLOBAL_UNIFORM 2
#define DESC_SET_LIGHT_SOURCES 6

#include "ShaderCommonHLSL.hlsli"
#include "ShaderCommonHLSLFunc.hlsli"
#include "LightVolumeGpu.hlsli"
#include "TransparencyFroxels.hlsli"

#define Q2_FROXEL_BOX_ORIGIN q2TransparencyFroxelBoxOrigin()
#define Q2_FROXEL_BOX_SIZE q2TransparencyFroxelBoxSize()

[numthreads(64, 1, 1)]
void main(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint probeIndex = dispatchThreadId.x;

    if (globalUniform.transparencyFroxelParams.x == 0u || probeIndex >= q2TransparencyFroxelCount())
    {
        return;
    }

    const uint3 dimU = q2TransparencyFroxelDim();
    const uint x = probeIndex % dimU.x;
    const uint y = (probeIndex / dimU.x) % dimU.y;
    const uint z = probeIndex / (dimU.x * dimU.y);
    const float3 dim = float3(dimU);
    const float3 cell = Q2_FROXEL_BOX_SIZE / dim;
    const float3 position = Q2_FROXEL_BOX_ORIGIN + (float3(x, y, z) + 0.5) * cell;

    float sh[4][3];
    const bool hasVolume = globalUniform.lightVolumeParams.x > 0.5 &&
                           q2InterpolateLightVolumeSh(position, sh) &&
                           isfinite(sh[0][0]);

    if (!hasVolume)
    {
        for (uint band = 0u; band < 4u; band++)
        {
            for (uint channel = 0u; channel < 3u; channel++)
            {
                transparencyFroxels[probeIndex].sh[band][channel] = 0.0;
            }
        }
        // Negative L0.r sentinel marks invalid/unlit wall or disabled-volume probes so trilinear
        // consumers normalize only valid corners and preserve fallback ambient.
        transparencyFroxels[probeIndex].sh[0][0] = -1.0;
        return;
    }

    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            const float value = isfinite(sh[band][channel]) ? sh[band][channel] : 0.0;
            transparencyFroxels[probeIndex].sh[band][channel] =
                (band == 0u) ? max(value, 0.0) : value;
        }
    }
}
