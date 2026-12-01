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

#ifndef CAUSTICS_HLSLI_
#define CAUSTICS_HLSLI_
#include "CausticsConstants.h"
#define CAUSTICS_DEBUG_OFF 0
#define CAUSTICS_DEBUG_PHOTONS 1
#define CAUSTICS_DEBUG_GRID 2
#define CAUSTICS_DEBUG_PREVIEW 3
#define CAUSTICS_DEBUG_MEDIA_REFR 4
#define CAUSTICS_DEBUG_MEDIA_OWN 5
#define CAUSTICS_FLAG_TRACE_VALID 1u
#define CAUSTICS_FLAG_REFL_VALID 2u
struct CausticsParams_BT
{
    float4 sunDirection;
    float4 sunColor;
    float4 gridMinAndTexel;
    uint4 gridSize;
    float4 gatherParams;
    float4 sourceMinAndStep;
};

struct CausticsPhoton
{
    float4 position;
    float4 normal;
    float4 power;
    float4 footprintX;
    float4 footprintY;
};

struct CausticsMapParams_BT
{
    float4 mapMinAndTexel;
    float4 lightRight;
    float4 lightUp;
    float4 lightDir;
    uint4 mapSize;
};

uint causticsHashCell(const int3 cell, const uint bucketCount, const uint level)
{
    const uint hash = (uint)cell.x * 73856093u ^ (uint)cell.y * 19349663u ^
                      (uint)cell.z * 83492791u ^ level * 2654435761u;
    return hash % max(bucketCount, 1u);
}

uint causticsOrderedFloat(const float value)
{
    const uint bits = asuint(value);
    return (bits & 0x80000000u) != 0u ? ~bits : bits ^ 0x80000000u;
}

float causticsDecodeOrderedFloat(const uint value)
{
    return asfloat((value & 0x80000000u) != 0u ? value ^ 0x80000000u : ~value);
}

void causticsMapAddSaturating(RWStructuredBuffer<uint> energy, const uint index, const uint add)
{
    uint old = energy[index];
    while (true)
    {
        const uint sum = old + add;
        const uint next = sum < old ? 0xFFFFFFFFu : sum;
        uint original;
        InterlockedCompareExchange(energy[index], old, next, original);
        if (original == old)
        {
            return;
        }
        old = original;
    }
}

bool causticsMapAccumulate(const float3 position, const float3 power,
                           const CausticsMapParams_BT map,
                           RWStructuredBuffer<uint> energy,
                           RWStructuredBuffer<uint> depth)
{
    const uint resolution = map.mapSize.x;
    if (resolution == 0u)
    {
        return false;
    }
    const float2 projected = float2(dot(position, map.lightRight.xyz),
                                    dot(position, map.lightUp.xyz));
    const float2 uv = (projected - map.mapMinAndTexel.xy) * map.mapMinAndTexel.w;
    if (any(uv < 0.0) || any(uv >= (float)resolution))
    {
        return false;
    }
    const uint2 texel = min((uint2)uv, uint2(resolution - 1u, resolution - 1u));
    const uint index = texel.y * resolution + texel.x;
    const float scalarPower = dot(power, float3(0.2126, 0.7152, 0.0722));
    const uint add = (uint)clamp(scalarPower * map.lightRight.w, 0.0, 4294967295.0);
    if (add != 0u)
    {
        causticsMapAddSaturating(energy, index, add);
    }
    const uint depthValue = causticsOrderedFloat(dot(position, map.lightDir.xyz));
    InterlockedMin(depth[index], depthValue);
    return true;
}

bool causticsSampleMap(const float3 position, const float3 normal,
                       const CausticsMapParams_BT map,
                       const StructuredBuffer<uint> energy,
                       const StructuredBuffer<uint> depth,
                       out float irradiance)
{
    irradiance = 0.0;
    const uint resolution = map.mapSize.x;
    if (resolution == 0u)
    {
        return false;
    }
    const float2 projected = float2(dot(position, map.lightRight.xyz),
                                    dot(position, map.lightUp.xyz));
    const float2 uv = (projected - map.mapMinAndTexel.xy) * map.mapMinAndTexel.w;
    if (any(uv < 0.0) || any(uv >= (float)resolution))
    {
        return false;
    }
    const float normalDotLight = abs(dot(normal, map.lightDir.xyz));
    if (normalDotLight < 0.1)
    {
        return false;
    }
    const float positionDepth = dot(position, map.lightDir.xyz);
    const float2 base = floor(uv - (float2)0.5);
    const float2 fraction = frac(uv - (float2)0.5);
    const int res = (int)resolution;
    float sum = 0.0;
    float weightSum = 0.0;
    [unroll]
    for (int y = 0; y < 2; y++)
    {
        [unroll]
        for (int x = 0; x < 2; x++)
        {
            const int2 texel = clamp(int2(base) + int2(x, y), int2(0, 0), int2(res - 1, res - 1));
            const uint rawDepth = depth[texel.y * res + texel.x];
            if (rawDepth == 0xFFFFFFFFu)
            {
                continue;
            }
            if (abs(causticsDecodeOrderedFloat(rawDepth) - positionDepth) > map.lightDir.w)
            {
                continue;
            }
            const float weight = (x != 0 ? fraction.x : 1.0 - fraction.x) *
                                 (y != 0 ? fraction.y : 1.0 - fraction.y);
            sum += (float)energy[texel.y * res + texel.x] * weight;
            weightSum += weight;
        }
    }
    if (weightSum <= 0.0)
    {
        return false;
    }
    const float texelSize = map.mapMinAndTexel.z;
    const float storedEnergy = (sum / weightSum) / max(map.lightRight.w, 1.0);
    irradiance = max(0.0, storedEnergy) * normalDotLight / max(texelSize * texelSize, 1e-6);
    return true;
}

float causticsSurfaceKernel(const float distanceSquared, const float radius)
{
    const float radiusSquared = radius * radius;
    return 2.0 * max(0.0, 1.0 - distanceSquared / radiusSquared) / (3.141592653589793 * radiusSquared);
}

float causticsBeamKernel(const float3 delta, const CausticsPhoton photon)
{
    const float a = photon.footprintX.w;
    const float b = photon.footprintY.w;
    if (a <= 0.0 || b <= 0.0)
    {
        return 0.0;
    }
    const float u = dot(delta, photon.footprintX.xyz) / a;
    const float v = dot(delta, photon.footprintY.xyz) / b;
    return 2.0 * max(0.0, 1.0 - u * u - v * v) / (3.141592653589793 * a * b);
}

bool queryCausticsPhotons(const float3 position, const float3 normal,
                          const CausticsParams_BT params,
                          const StructuredBuffer<CausticsPhoton> photons,
                          const StructuredBuffer<uint> indices,
                          out float3 irradiance, out float photonCount, const bool presenceOnly)
{
    irradiance = (float3)0.0;
    photonCount = 0.0;
    const uint recordCount = params.gridSize.x * params.gridSize.x;
    const float radius = params.gatherParams.x;
    const float2 domainMax = params.gridMinAndTexel.xy + params.gridMinAndTexel.z * params.gridSize.x;

    if (recordCount == 0u || radius <= 0.0 || !all(isfinite(position)) || !all(isfinite(normal)) ||
        any(position.xy < params.gridMinAndTexel.xy) || any(position.xy >= domainMax) ||
        dot(normal, normal) < 1e-6)
    {
        return false;
    }

    const float3 surfaceNormal = normalize(normal);
    uint levelMask = indices[0] & ((1u << (CAUSTICS_MAX_BIN_LEVEL + 1u)) - 1u);
    while (levelMask != 0u)
    {
        const uint level = (uint)firstbitlow(levelMask);
        levelMask &= levelMask - 1u;
        const float cellSize = radius * float(1u << level);
        const uint boundsIndex = 1u + level * CAUSTICS_BIN_LEVEL_WORDS;
        const float3 boundsMin = float3(
            causticsDecodeOrderedFloat(indices[boundsIndex]),
            causticsDecodeOrderedFloat(indices[boundsIndex + 1u]),
            causticsDecodeOrderedFloat(indices[boundsIndex + 2u]));
        const float3 boundsMax = float3(
            causticsDecodeOrderedFloat(indices[boundsIndex + 3u]),
            causticsDecodeOrderedFloat(indices[boundsIndex + 4u]),
            causticsDecodeOrderedFloat(indices[boundsIndex + 5u]));
        const float maximumSupport = asfloat(indices[boundsIndex + 6u]);
        if (maximumSupport <= 0.0 || any(position < boundsMin - maximumSupport) ||
            any(position > boundsMax + maximumSupport))
        {
            continue;
        }
        const int3 firstCell = (int3)floor((position - maximumSupport) / cellSize);
        const int3 lastCell = (int3)floor((position + maximumSupport) / cellSize);
        const float projectionExtent = 0.5 * cellSize *
            (abs(surfaceNormal.x) + abs(surfaceNormal.y) + abs(surfaceNormal.z));
        for (int z = firstCell.z; z <= lastCell.z; z++)
        {
            for (int y = firstCell.y; y <= lastCell.y; y++)
            {
                for (int x = firstCell.x; x <= lastCell.x; x++)
                {
                    const int3 cell = int3(x, y, z);
                    const float3 cellMin = float3(cell) * cellSize;
                    const float3 cellMax = cellMin + cellSize;
                    const float3 closestDelta = max(max(cellMin - position, position - cellMax), (float3)0.0);
                    const float planeDistance = abs(dot(cellMin + 0.5 * cellSize - position, surfaceNormal));
                    if (planeDistance > projectionExtent + params.gatherParams.y ||
                        dot(closestDelta, closestDelta) >= maximumSupport * maximumSupport)
                    {
                        continue;
                    }
                    uint index = indices[CAUSTICS_INDEX_HEADER_WORDS + causticsHashCell(cell, recordCount, level)];
                    uint visited = 0u;
                    while (index < recordCount && visited < recordCount)
                    {
                        const CausticsPhoton photon = photons[index];
                        const float3 delta = photon.position.xyz - position;
                        const float support = max(photon.footprintX.w, photon.footprintY.w);
                        if (photon.position.w != 0.0 && (uint)photon.normal.w == level &&
                            all((int3)floor(photon.position.xyz / cellSize) == cell) &&
                            dot(delta, delta) < support * support &&
                            abs(dot(delta, surfaceNormal)) <= params.gatherParams.y &&
                            dot(surfaceNormal, photon.normal.xyz) >= 0.9)
                        {
                            const float weight = causticsBeamKernel(delta, photon);
                            if (weight > 0.0)
                            {
                                if (presenceOnly)
                                {
                                    photonCount = 1.0;
                                    return true;
                                }
                                irradiance += photon.power.rgb * weight;
                                photonCount += 1.0;
                            }
                        }
                        index = indices[CAUSTICS_INDEX_HEADER_WORDS + recordCount + index];
                        visited++;
                    }
                }
            }
        }
    }
    return true;
}

bool gatherCausticsPhotons(const float3 position, const float3 normal,
                          const CausticsParams_BT params,
                          const StructuredBuffer<CausticsPhoton> photons,
                          const StructuredBuffer<uint> indices,
                          out float3 irradiance, out float photonCount)
{
    return queryCausticsPhotons(position, normal, params, photons, indices,
                                irradiance, photonCount, false);
}
#endif
