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
// GPU-side probe record, SH helpers and cascade/local lookup. The constants and lookup math
// match Source/LightVolume.h/.cpp; the CPU oracle stays the reference for the tests. The volume
// update pass refreshes one of the six cascades (plus one active local volume when present) per
// frame, and both indirect final-gather and second-bounce volume queries sample local-first.

#ifndef LIGHT_VOLUME_GPU_HLSLI_
#define LIGHT_VOLUME_GPU_HLSLI_

#define Q2_LIGHT_VOLUME_CASCADES 6u
#define Q2_LIGHT_VOLUME_DIM 16u
#define Q2_LIGHT_VOLUME_PROBES_PER_CASCADE (Q2_LIGHT_VOLUME_DIM * Q2_LIGHT_VOLUME_DIM * Q2_LIGHT_VOLUME_DIM)
#define Q2_LIGHT_VOLUME_LOCAL_DIM 10u
#define Q2_LIGHT_VOLUME_PROBES_PER_LOCAL (Q2_LIGHT_VOLUME_LOCAL_DIM * Q2_LIGHT_VOLUME_LOCAL_DIM * Q2_LIGHT_VOLUME_LOCAL_DIM)
#define Q2_LIGHT_VOLUME_CASCADE_PROBE_COUNT (Q2_LIGHT_VOLUME_CASCADES * Q2_LIGHT_VOLUME_PROBES_PER_CASCADE)
#define Q2_LIGHT_VOLUME_MAX_LOCAL 8u
#define Q2_LIGHT_VOLUME_TOTAL_PROBES (Q2_LIGHT_VOLUME_CASCADE_PROBE_COUNT + Q2_LIGHT_VOLUME_MAX_LOCAL * Q2_LIGHT_VOLUME_PROBES_PER_LOCAL)
#define Q2_LIGHT_VOLUME_STAGE_OFFSET Q2_LIGHT_VOLUME_TOTAL_PROBES
#define Q2_LIGHT_VOLUME_STAGE_COUNT (Q2_LIGHT_VOLUME_PROBES_PER_CASCADE + Q2_LIGHT_VOLUME_PROBES_PER_LOCAL)
// The renderer scene is metric (the camera uniform is in meters, e.g. camera.x 12 for
// Quake x 480). Cascade 0 spans 16 m at 1 m probe spacing and each cascade scrolls on a
// world-aligned toroidal integer lattice so moving cameras never invalidate stationary interior probes.
#define Q2_LIGHT_VOLUME_BASE_BOUNDS 16.0
#define Q2_LIGHT_VOLUME_SNAP 1.0
#define Q2_LIGHT_VOLUME_PI 3.14159265358979323846

struct ShLightVolumeProbe
{
    float  sh[4][3];
    // x: validity [0,1], y: mean frontface hit distance (m),
    // z: mean squared frontface hit distance (m^2), w: bit-cast uint packed world cell tag.
    float4 meta;
};

struct ShLightVolumeInvocation
{
    uint   probeIndex;
    uint   stageIndex;
    uint   probeLocalIndex;
    uint   seedSalt;
    uint   cellTag;
    float  cellSize;
    float3 probePosition;
};

struct ShLightVolumeBoxQuery
{
    float3 position;
    float3 normal;
    bool   useNormalWeight;
};

struct ShLightVolumeCorner
{
    uint   probeIndex;
    uint   expectedTag;
    float3 position;
    float  trilinearWeight;
};

#define Q2_LIGHT_VOLUME_MAX_RAYS 64u

// One packed visibility record per probe ray for the split update: the raygen writes it, the
// cache-shading raygen reconstructs the hit from it.
struct ShLightVolumeHit
{
    ShPayload payload;
    uint     valid;
    uint     pad0;
    uint     pad1;
    uint     pad2;
};

#if defined(DESC_SET_LIGHT_SOURCES)
[[vk::binding(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_PROBES, DESC_SET_LIGHT_SOURCES)]]
RWStructuredBuffer<ShLightVolumeProbe> lightVolumeProbes;

[[vk::binding(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_HITS, DESC_SET_LIGHT_SOURCES)]]
RWStructuredBuffer<ShLightVolumeHit> lightVolumeHits;
#endif

uint q2LightVolumeHashMix32(uint x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

uint q2LightVolumeWrapSlot(const int worldCell)
{
    return uint(worldCell) & (Q2_LIGHT_VOLUME_DIM - 1u);
}

int q2LightVolumeUnwrapWorldCell(const int baseCell, const uint slot)
{
    const uint baseSlot = q2LightVolumeWrapSlot(baseCell);
    const uint offset = (slot - baseSlot) & (Q2_LIGHT_VOLUME_DIM - 1u);
    return baseCell + int(offset);
}

uint q2LightVolumePackCellTag(const uint volumeId, const int3 cellCoord)
{
    uint hash = q2LightVolumeHashMix32(volumeId + 1u);
    hash = q2LightVolumeHashMix32(hash ^ uint(cellCoord.x));
    hash = q2LightVolumeHashMix32(hash ^ uint(cellCoord.y));
    hash = q2LightVolumeHashMix32(hash ^ uint(cellCoord.z));
    return (hash & 0x1FFFFFFFu) | 0x40000000u;
}

float q2LightVolumeBounds(const uint cascade)
{
    return Q2_LIGHT_VOLUME_BASE_BOUNDS * exp2(float(cascade));
}

float q2LightVolumeCascadeCellSize(const uint cascade)
{
    return q2LightVolumeBounds(cascade) / float(Q2_LIGHT_VOLUME_DIM);
}

int3 q2LightVolumeCascadeBaseCell(const uint cascade)
{
    const float cellSize = q2LightVolumeCascadeCellSize(cascade);
    const int halfDim = int(Q2_LIGHT_VOLUME_DIM / 2u);
    return int3(floor(globalUniform.cameraPosition.xyz / cellSize + 0.5)) - halfDim;
}

float3 q2LightVolumeCascadeOrigin(const uint cascade)
{
    const float cellSize = q2LightVolumeCascadeCellSize(cascade);
    const int3 baseCell = q2LightVolumeCascadeBaseCell(cascade);
    return (float3(baseCell) + float(Q2_LIGHT_VOLUME_DIM) * 0.5) * cellSize;
}

float3 q2LightVolumeOrigin()
{
    return q2LightVolumeCascadeOrigin(0u);
}

uint q2LightVolumeCascadeToroidalIndex(const uint cascade, const int3 worldCell)
{
    const uint x = q2LightVolumeWrapSlot(worldCell.x);
    const uint y = q2LightVolumeWrapSlot(worldCell.y);
    const uint z = q2LightVolumeWrapSlot(worldCell.z);
    return cascade * Q2_LIGHT_VOLUME_PROBES_PER_CASCADE +
           (z * Q2_LIGHT_VOLUME_DIM + y) * Q2_LIGHT_VOLUME_DIM + x;
}

// Finest cascade containing the point, or -1 outside all of them.
int q2LightVolumeFindCascade(const float3 position)
{
    for (uint cascade = 0u; cascade < Q2_LIGHT_VOLUME_CASCADES; cascade++)
    {
        const float half = q2LightVolumeBounds(cascade) * 0.5;
        const float3 origin = q2LightVolumeCascadeOrigin(cascade);
        const float3 delta = abs(position - origin);

        if (delta.x <= half + 1e-4 && delta.y <= half + 1e-4 && delta.z <= half + 1e-4)
        {
            return int(cascade);
        }
    }

    return -1;
}

void q2LightVolumeAccumulate(const float3 direction, const float3 radiance, inout float sh[4][3])
{
    const float basis[4] =
    {
        0.282095,
        0.488603 * direction.x,
        0.488603 * direction.y,
        0.488603 * direction.z,
    };

    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            sh[band][channel] += radiance[channel] * basis[band];
        }
    }
}

void q2LightVolumeNormalize(inout float sh[4][3], const uint sampleCount)
{
    if (sampleCount == 0u)
    {
        for (uint band = 0u; band < 4u; band++)
        {
            for (uint channel = 0u; channel < 3u; channel++)
            {
                sh[band][channel] = 0.0;
            }
        }

        return;
    }

    const float scale = 4.0 * Q2_LIGHT_VOLUME_PI / float(sampleCount);

    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            sh[band][channel] *= scale;
        }
    }
}

// Number of hand-placed local volumes uploaded this frame (lightVolumeParams.w).
uint q2LightVolumeLocalCount()
{
    return min(uint(globalUniform.lightVolumeParams.w + 0.5), Q2_LIGHT_VOLUME_MAX_LOCAL);
}

// Smallest containing local volume, or -1. Local volumes take precedence over the cascades,
// matching LightVolume::FindLocalVolume on the CPU.
int q2LightVolumeFindLocal(const float3 position)
{
    int best = -1;
    float bestBounds = 1e30;
    const uint count = q2LightVolumeLocalCount();

    for (uint i = 0u; i < count; i++)
    {
        const float4 volume = globalUniform.lightVolumeLocalParams[i];

        if (!(volume.w > 0.0))
        {
            continue;
        }

        const float half = volume.w * 0.5;
        const float3 delta = abs(position - volume.xyz);

        if (delta.x <= half + 1e-4 && delta.y <= half + 1e-4 && delta.z <= half + 1e-4 && volume.w < bestBounds)
        {
            best = int(i);
            bestBounds = volume.w;
        }
    }

    return best;
}

bool q2LightVolumeResolveInvocation(const uint invocation, out ShLightVolumeInvocation outInv)
{
    outInv = (ShLightVolumeInvocation)0;

    if (invocation < Q2_LIGHT_VOLUME_PROBES_PER_CASCADE)
    {
        const uint cascade = globalUniform.frameId % Q2_LIGHT_VOLUME_CASCADES;
        const uint slotX = invocation % Q2_LIGHT_VOLUME_DIM;
        const uint slotY = (invocation / Q2_LIGHT_VOLUME_DIM) % Q2_LIGHT_VOLUME_DIM;
        const uint slotZ = invocation / (Q2_LIGHT_VOLUME_DIM * Q2_LIGHT_VOLUME_DIM);
        const int3 baseCell = q2LightVolumeCascadeBaseCell(cascade);
        const int3 worldCell = int3(
            q2LightVolumeUnwrapWorldCell(baseCell.x, slotX),
            q2LightVolumeUnwrapWorldCell(baseCell.y, slotY),
            q2LightVolumeUnwrapWorldCell(baseCell.z, slotZ));

        outInv.probeIndex = cascade * Q2_LIGHT_VOLUME_PROBES_PER_CASCADE + invocation;
        outInv.stageIndex = Q2_LIGHT_VOLUME_STAGE_OFFSET + invocation;
        outInv.probeLocalIndex = invocation;
        outInv.seedSalt = cascade;
        outInv.cellTag = q2LightVolumePackCellTag(cascade, worldCell);
        outInv.cellSize = q2LightVolumeCascadeCellSize(cascade);
        outInv.probePosition = (float3(worldCell) + 0.5) * outInv.cellSize;
        return true;
    }

    const uint localVolumeCount = q2LightVolumeLocalCount();
    if (localVolumeCount == 0u)
    {
        return false;
    }

    const uint localProbe = invocation - Q2_LIGHT_VOLUME_PROBES_PER_CASCADE;
    if (localProbe >= Q2_LIGHT_VOLUME_PROBES_PER_LOCAL)
    {
        return false;
    }

    const uint slot = globalUniform.frameId % localVolumeCount;
    const float4 volume = globalUniform.lightVolumeLocalParams[slot];
    if (!(volume.w > 0.0))
    {
        return false;
    }

    const uint x = localProbe % Q2_LIGHT_VOLUME_LOCAL_DIM;
    const uint y = (localProbe / Q2_LIGHT_VOLUME_LOCAL_DIM) % Q2_LIGHT_VOLUME_LOCAL_DIM;
    const uint z = localProbe / (Q2_LIGHT_VOLUME_LOCAL_DIM * Q2_LIGHT_VOLUME_LOCAL_DIM);

    outInv.probeIndex = Q2_LIGHT_VOLUME_CASCADE_PROBE_COUNT +
        slot * Q2_LIGHT_VOLUME_PROBES_PER_LOCAL + localProbe;
    outInv.stageIndex = Q2_LIGHT_VOLUME_STAGE_OFFSET + invocation;
    outInv.probeLocalIndex = localProbe;
    outInv.seedSalt = Q2_LIGHT_VOLUME_CASCADES + slot;
    outInv.cellTag = q2LightVolumePackCellTag(
        Q2_LIGHT_VOLUME_CASCADES + slot, int3(int(x), int(y), int(z)));
    outInv.cellSize = volume.w / float(Q2_LIGHT_VOLUME_LOCAL_DIM);
    outInv.probePosition = volume.xyz - volume.w * 0.5 +
        (float3(float(x), float(y), float(z)) + 0.5) * outInv.cellSize;
    return true;
}

float q2LightVolumeComputeCornerWeight(
    const ShLightVolumeBoxQuery query,
    const ShLightVolumeProbe probe,
    const ShLightVolumeCorner corner,
    const float cellSize)
{
    if (corner.trilinearWeight <= 0.0 || asuint(probe.meta.w) != corner.expectedTag)
    {
        return 0.0;
    }

    const float validity = probe.meta.x;
    if (!isfinite(validity) || !(validity > 0.0))
    {
        return 0.0;
    }

    float weight = corner.trilinearWeight * min(validity, 1.0);
    const float3 delta = corner.position - query.position;
    const float dist = length(delta);

    if (query.useNormalWeight && dist > 1e-4)
    {
        const float dotN = dot(delta / dist, query.normal);
        if (dotN <= 0.0)
        {
            return 0.0;
        }
        weight *= smoothstep(0.0, 0.25, dotN);
    }

    const float meanDist = probe.meta.y;
    if (isfinite(meanDist) && meanDist > 0.0 && dist > meanDist)
    {
        const float meanDistSq = isfinite(probe.meta.z) ? probe.meta.z : (meanDist * meanDist);
        const float minVar = (cellSize * 0.05) * (cellSize * 0.05);
        const float variance = max(abs(meanDistSq - meanDist * meanDist), minVar);
        const float diff = dist - meanDist;
        const float chebyshev = variance / (variance + diff * diff);
        weight *= chebyshev * chebyshev * chebyshev;
    }

    return weight;
}

bool q2AccumulateLightVolumeBox(
    const bool isCascade,
    const uint volumeIndex,
    const float3 boxOrigin,
    const float bounds,
    const ShLightVolumeBoxQuery query,
    out float outIntegrated[4][3])
{
    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            outIntegrated[band][channel] = 0.0;
        }
    }

    const uint dim = isCascade ? Q2_LIGHT_VOLUME_DIM : Q2_LIGHT_VOLUME_LOCAL_DIM;
    const float cellSize = bounds / float(dim);
    const float3 index = (query.position - boxOrigin) / cellSize + float(dim) * 0.5;

    int3 base;
    float3 frac;
    for (uint axis = 0u; axis < 3u; axis++)
    {
        const float baseValue = floor(index[axis] - 0.5);
        base[axis] = clamp(int(baseValue), 0, int(dim) - 2);
        frac[axis] = clamp(index[axis] - 0.5 - float(base[axis]), 0.0, 1.0);
    }

    const int3 gridBase = isCascade ? q2LightVolumeCascadeBaseCell(volumeIndex) : int3(0, 0, 0);
    const uint volumeTagId = isCascade ? volumeIndex : (Q2_LIGHT_VOLUME_CASCADES + volumeIndex);
    const uint localVolumeStart = Q2_LIGHT_VOLUME_CASCADE_PROBE_COUNT +
        volumeIndex * Q2_LIGHT_VOLUME_PROBES_PER_LOCAL;

    float weightSum = 0.0;
    for (uint dz = 0u; dz < 2u; dz++)
    {
        const float wz = dz != 0u ? frac.z : (1.0 - frac.z);
        for (uint dy = 0u; dy < 2u; dy++)
        {
            const float wy = dy != 0u ? frac.y : (1.0 - frac.y);
            for (uint dx = 0u; dx < 2u; dx++)
            {
                const float wx = dx != 0u ? frac.x : (1.0 - frac.x);
                const int3 cellCoord = gridBase + base + int3(int(dx), int(dy), int(dz));

                ShLightVolumeCorner corner;
                corner.trilinearWeight = wx * wy * wz;
                corner.expectedTag = q2LightVolumePackCellTag(volumeTagId, cellCoord);
                if (isCascade)
                {
                    corner.probeIndex = q2LightVolumeCascadeToroidalIndex(volumeIndex, cellCoord);
                    corner.position = (float3(cellCoord) + 0.5) * cellSize;
                }
                else
                {
                    corner.probeIndex = localVolumeStart +
                        uint((cellCoord.z * int(dim) + cellCoord.y) * int(dim) + cellCoord.x);
                    corner.position = boxOrigin - bounds * 0.5 + (float3(cellCoord) + 0.5) * cellSize;
                }

                const ShLightVolumeProbe probe = lightVolumeProbes[corner.probeIndex];
                const float w = q2LightVolumeComputeCornerWeight(query, probe, corner, cellSize);
                if (w <= 0.0)
                {
                    continue;
                }

                for (uint band = 0u; band < 4u; band++)
                {
                    for (uint channel = 0u; channel < 3u; channel++)
                    {
                        outIntegrated[band][channel] += probe.sh[band][channel] * w;
                    }
                }
                weightSum += w;
            }
        }
    }

    if (!(weightSum > 0.05))
    {
        return false;
    }

    const float invWeight = 1.0 / weightSum;
    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            outIntegrated[band][channel] *= invWeight;
        }
    }

    return true;
}

bool q2InterpolateLightVolumeShOriented(
    const float3 position,
    const float3 normal,
    const bool useNormalWeight,
    out float outIntegrated[4][3])
{
    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            outIntegrated[band][channel] = 0.0;
        }
    }

    if (!(globalUniform.lightVolumeParams.x > 0.0))
    {
        return false;
    }

    const float lenSq = dot(normal, normal);
    ShLightVolumeBoxQuery query;
    query.position = position;
    query.normal = (isfinite(lenSq) && lenSq > 1e-12) ? (normal * rsqrt(lenSq)) : float3(0.0, 0.0, 1.0);
    query.useNormalWeight = useNormalWeight && isfinite(lenSq) && lenSq > 1e-12;

    const int local = q2LightVolumeFindLocal(position);
    if (local >= 0)
    {
        const float4 volume = globalUniform.lightVolumeLocalParams[uint(local)];
        if (q2AccumulateLightVolumeBox(false, uint(local), volume.xyz, volume.w, query, outIntegrated))
        {
            return true;
        }
    }

    const int firstCascade = q2LightVolumeFindCascade(position);
    if (firstCascade >= 0)
    {
        const uint maxCascade = min(uint(firstCascade) + 2u, Q2_LIGHT_VOLUME_CASCADES);
        for (uint cascade = uint(firstCascade); cascade < maxCascade; cascade++)
        {
            const float bounds = q2LightVolumeBounds(cascade);
            const float3 origin = q2LightVolumeCascadeOrigin(cascade);
            if (q2AccumulateLightVolumeBox(true, cascade, origin, bounds, query, outIntegrated))
            {
                return true;
            }
        }
    }

    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            outIntegrated[band][channel] = 0.0;
        }
    }
    return false;
}

bool q2InterpolateLightVolumeSh(const float3 position, out float outIntegrated[4][3])
{
    return q2InterpolateLightVolumeShOriented(position, float3(0.0, 0.0, 1.0), false, outIntegrated);
}

// Evaluates Ramamoorthi-Hanrahan irradiance matching LightVolume::EvaluateIrradiance on the CPU.
bool q2EvaluateLightVolumeIrradiance(const float3 position, const float3 normal, out float3 outIrradiance)
{
    outIrradiance = (float3)0.0;

    const float lenSq = dot(normal, normal);
    const float3 n = (isfinite(lenSq) && lenSq > 1e-12) ? (normal * rsqrt(lenSq)) : float3(0.0, 0.0, 1.0);

    float integrated[4][3];
    if (!q2InterpolateLightVolumeShOriented(position, n, isfinite(lenSq) && lenSq > 1e-12, integrated))
    {
        return false;
    }

    const float basis[4] =
    {
        0.886227,
        1.023328 * n.x,
        1.023328 * n.y,
        1.023328 * n.z,
    };

    for (uint channel = 0u; channel < 3u; channel++)
    {
        float irradiance = 0.0;
        for (uint band = 0u; band < 4u; band++)
        {
            irradiance += integrated[band][channel] * basis[band];
        }
        outIrradiance[channel] = max(irradiance, 0.0);
    }

    return true;
}

float3 q2SampleVolumeRayDirection(const uint rayIndex, const uint rayCount, const float2 u)
{
    const float denom = float(max(rayCount, 1u));
    const float z = clamp(1.0 - 2.0 * (float(rayIndex) + clamp(u.x, 0.0, 0.9999)) / denom, -1.0, 1.0);
    const float r = sqrt(max(1.0 - z * z, 0.0));
    const float phi = 2.39996323 * float(rayIndex) + 6.28318530 * u.y;
    return float3(r * cos(phi), r * sin(phi), z);
}

void q2StoreLightVolumeProbeEma(
    const uint readProbeIndex,
    const uint writeStageIndex,
    const float sh[4][3],
    const float validity,
    const float meanDist,
    const float meanDistSq,
    const uint cellTag,
    const float blendAlpha)
{
    const ShLightVolumeProbe prev = lightVolumeProbes[readProbeIndex];
    const uint prevTag = asuint(prev.meta.w);
    const float prevValidity = prev.meta.x;
    const float prevSum = prev.sh[0][0] + prev.sh[0][1] + prev.sh[0][2];
    const bool hasValidHistory =
        (globalUniform.frameId >= Q2_LIGHT_VOLUME_CASCADES) &&
        (globalUniform.restirParams.z == 0u) &&
        (prevTag == cellTag) &&
        isfinite(prevValidity) && (prevValidity > 0.0) &&
        isfinite(prevSum);

    if (!isfinite(validity) || !(validity > 0.0))
    {
        const float decayAlpha = clamp(blendAlpha, 0.1, 1.0);
        const float decayedValidity = hasValidHistory ? (saturate(prevValidity) * (1.0 - decayAlpha)) : 0.0;
        if (decayedValidity >= 0.2)
        {
            for (uint band = 0u; band < 4u; band++)
            {
                for (uint channel = 0u; channel < 3u; channel++)
                {
                    lightVolumeProbes[writeStageIndex].sh[band][channel] =
                        isfinite(prev.sh[band][channel]) ? prev.sh[band][channel] : 0.0;
                }
            }
            const float prevDist = isfinite(prev.meta.y) ? prev.meta.y : 0.0;
            const float prevDistSq = isfinite(prev.meta.z) ? prev.meta.z : 0.0;
            lightVolumeProbes[writeStageIndex].meta =
                float4(decayedValidity, prevDist, prevDistSq, asfloat(cellTag));
            return;
        }

        for (uint band = 0u; band < 4u; band++)
        {
            for (uint channel = 0u; channel < 3u; channel++)
            {
                lightVolumeProbes[writeStageIndex].sh[band][channel] = 0.0;
            }
        }
        lightVolumeProbes[writeStageIndex].meta = float4(0.0, 0.0, 0.0, asfloat(cellTag));
        return;
    }

    const float alpha = hasValidHistory ? saturate(blendAlpha) : 1.0;

    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            const float curVal = isfinite(sh[band][channel]) ? sh[band][channel] : 0.0;
            const float prevVal = isfinite(prev.sh[band][channel]) ? prev.sh[band][channel] : curVal;
            lightVolumeProbes[writeStageIndex].sh[band][channel] =
                alpha >= 1.0 ? curVal : lerp(prevVal, curVal, alpha);
        }
    }

    const float safeValidity = saturate(validity);
    if (alpha >= 1.0)
    {
        lightVolumeProbes[writeStageIndex].meta = float4(safeValidity, meanDist, meanDistSq, asfloat(cellTag));
        return;
    }

    const float safePrevValidity = isfinite(prevValidity) ? saturate(prevValidity) : safeValidity;
    const float prevDist = isfinite(prev.meta.y) ? prev.meta.y : meanDist;
    const float prevDistSq = isfinite(prev.meta.z) ? prev.meta.z : meanDistSq;
    lightVolumeProbes[writeStageIndex].meta = float4(
        lerp(safePrevValidity, safeValidity, alpha),
        lerp(prevDist, meanDist, alpha),
        lerp(prevDistSq, meanDistSq, alpha),
        asfloat(cellTag));
}

#endif
