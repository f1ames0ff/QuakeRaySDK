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
// Unified frustum transparency froxel light-scattering fill. One thread owns one SH4 probe:
// initializes from the world Light Volume SH, then injects shadowed directional sun and top-2
// direct local lights from the Light Grid via inline RayQuery.

#define DESC_SET_TLAS 0
#define DESC_SET_GLOBAL_UNIFORM 2
#define DESC_SET_TEXTURES 4
#define DESC_SET_LIGHT_SOURCES 6
#define TRANSPARENCY_FROXELS_WRITEABLE 1

#include "ShaderCommonHLSL.hlsli"
#include "ShaderCommonHLSLFunc.hlsli"
#include "Light.hlsli"
#include "Q2LightGrid.hlsli"
#include "LightVolumeGpu.hlsli"
#include "TransparencyFroxels.hlsli"

[[vk::binding(0, DESC_SET_TLAS)]] RaytracingAccelerationStructure topLevelAS;

#define Q2_FROXEL_SHADOW_EPS 0.0025
#define Q2_FROXEL_GRID_SCAN 16u

bool froxelShadowVisible(const float3 origin, const float3 dir, const float maxDistance)
{
    if (!(maxDistance > Q2_FROXEL_SHADOW_EPS * 2.0))
    {
        return true;
    }

    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH |
             RAY_FLAG_SKIP_CLOSEST_HIT_SHADER> query;

    RayDesc rayDesc;
    rayDesc.Origin = origin;
    rayDesc.Direction = dir;
    rayDesc.TMin = Q2_FROXEL_SHADOW_EPS;
    rayDesc.TMax = max(Q2_FROXEL_SHADOW_EPS, maxDistance - Q2_FROXEL_SHADOW_EPS);

    query.TraceRayInline(topLevelAS,
                         RAY_FLAG_NONE,
                         globalUniform.rayCullMaskWorld | INSTANCE_MASK_REFRACT,
                         rayDesc);

    while (query.Proceed())
    {
    }

    return query.CommittedStatus() == COMMITTED_NOTHING;
}

void writeInvalidFroxelProbe(const uint probeIndex)
{
    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            transparencyFroxels[probeIndex].sh[band][channel] = 0.0;
        }
    }
    transparencyFroxels[probeIndex].sh[0][0] = -1.0;
}

[numthreads(64, 1, 1)]
void main(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint probeIndex = dispatchThreadId.x;

    if (globalUniform.transparencyFroxelParams.x == 0u || probeIndex >= q2TransparencyFroxelCount())
    {
        return;
    }

    if (!(globalUniform.lightVolumeParams.x > 0.5))
    {
        writeInvalidFroxelProbe(probeIndex);
        return;
    }

    const uint3 dimU = q2TransparencyFroxelDim();
    const uint x = probeIndex % dimU.x;
    const uint y = (probeIndex / dimU.x) % dimU.y;
    const uint z = probeIndex / (dimU.x * dimU.y);
    const float3 position = q2TransparencyFroxelCellWorldPos(uint3(x, y, z), dimU);

    float sh[4][3];
    const bool hasVolume = q2InterpolateLightVolumeSh(position, sh) && isfinite(sh[0][0]);
    if (!hasVolume)
    {
        writeInvalidFroxelProbe(probeIndex);
        return;
    }

    if (globalUniform.directionalLightExists != 0)
    {
        const DirectionalLight sun = decodeAsDirectionalLight(lightSources[LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET]);
        const LightSample sunSample = sampleDirectionalLight(sun, position, float2(0.5, 0.5));
        const float3 diff = sunSample.position - position;
        const float dist = length(diff);
        if (dist > 1e-5 && sunSample.dw > 0.0)
        {
            const float3 toSun = diff / dist;
            if (froxelShadowVisible(position, toSun, dist))
            {
                q2TransparencyFroxelAccumulate(toSun, sunSample.color * sunSample.dw, sh);
            }
        }
    }

    const int gridCell = q2GetLightGridCell(position);
    const uint gridCount = q2GetLightGridCount(gridCell);
    if (gridCount > 0u)
    {
        const uint count = min(gridCount, Q2_FROXEL_GRID_SCAN);
        float bestLum[2] = { 0.0, 0.0 };
        float3 bestPos[2] = { (float3)0.0, (float3)0.0 };
        float3 bestRad[2] = { (float3)0.0, (float3)0.0 };

        for (uint i = 0u; i < count; i++)
        {
            const uint li = q2GetLightGridLight(gridCell, i);
            if (li == uint(LIGHT_INDEX_NONE) ||
                li < uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) ||
                li >= uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) + globalUniform.lightCount)
            {
                continue;
            }

            float memberPdf = 1.0;
            const LightSample s = sampleLightNee(lightSources[li], position,
                                                 float2(0.5, 0.5), float2(0.5, 0.5), memberPdf);
            const float dw = memberPdf > 1e-6 ? (s.dw / memberPdf) : 0.0;
            const float lum = getLuminance(s.color) * dw;
            if (!(lum > 1e-6))
            {
                continue;
            }

            if (lum > bestLum[0])
            {
                bestLum[1] = bestLum[0];
                bestPos[1] = bestPos[0];
                bestRad[1] = bestRad[0];
                bestLum[0] = lum;
                bestPos[0] = s.position;
                bestRad[0] = s.color * dw;
            }
            else if (lum > bestLum[1])
            {
                bestLum[1] = lum;
                bestPos[1] = s.position;
                bestRad[1] = s.color * dw;
            }
        }

        for (uint k = 0u; k < 2u; k++)
        {
            if (bestLum[k] > 1e-6)
            {
                const float3 diff = bestPos[k] - position;
                const float dist = length(diff);
                if (dist > 1e-5)
                {
                    const float3 toLight = diff / dist;
                    if (froxelShadowVisible(position, toLight, dist))
                    {
                        q2TransparencyFroxelAccumulate(toLight, bestRad[k], sh);
                    }
                }
            }
        }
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
