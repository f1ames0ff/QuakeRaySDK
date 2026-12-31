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
#define Q2_LIGHT_VOLUME_MAX_LOCAL 100u
#define Q2_LIGHT_VOLUME_MAX_ACTIVE_LOCAL 32u
// The probe buffer covers the ACTIVE local slots only: every local probe is addressed by its slot.
#define Q2_LIGHT_VOLUME_TOTAL_PROBES (Q2_LIGHT_VOLUME_CASCADE_PROBE_COUNT + Q2_LIGHT_VOLUME_MAX_ACTIVE_LOCAL * Q2_LIGHT_VOLUME_PROBES_PER_LOCAL)
#define Q2_LIGHT_VOLUME_OCTA_INNER 8u
#define Q2_LIGHT_VOLUME_OCTA_BORDER 1u
#define Q2_LIGHT_VOLUME_OCTA_STRIDE 10u
#define Q2_LIGHT_VOLUME_OCTA_PROBES_PER_ROW 256u
#define Q2_LIGHT_VOLUME_MAX_DIRTY_AABBS 16u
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
    float  convergeAlpha;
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
#define Q2_LIGHT_VOLUME_HIT_FLAG_VALID 1u
#define Q2_LIGHT_VOLUME_HIT_FLAG_SKY 2u
#define Q2_LIGHT_VOLUME_HIT_FLAG_SHADED 4u
#define Q2_LIGHT_VOLUME_HIT_FLAG_READ_WRC_SLOT 8u

// Compact 16-byte probe hit record for compute trace -> DispatchIndirect shade -> octahedral integrate.
struct ShLightVolumeHit
{
    uint word0;
    uint word1;
    uint packedBaryAndFlags;
    uint hitDistanceBits;
};

uint q2PackLightVolumeHitBaryAndFlags(const float2 bary, const uint flags)
{
    const uint bu = uint(clamp(bary.x, 0.0, 1.0) * 16383.0 + 0.5) & 0x3FFFu;
    const uint bv = uint(clamp(bary.y, 0.0, 1.0) * 16383.0 + 0.5) & 0x3FFFu;
    return bu | (bv << 14u) | ((flags & 0xFu) << 28u);
}

float2 q2UnpackLightVolumeHitBary(const uint packed)
{
    return float2(float(packed & 0x3FFFu), float((packed >> 14u) & 0x3FFFu)) * (1.0 / 16383.0);
}

uint q2UnpackLightVolumeHitFlags(const uint packed)
{
    return (packed >> 28u) & 0xFu;
}

#if defined(DESC_SET_LIGHT_SOURCES)
[[vk::binding(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_PROBES, DESC_SET_LIGHT_SOURCES)]]
#if defined(QR_LIGHT_VOLUME_PROBES_WRITEABLE)
RWStructuredBuffer<ShLightVolumeProbe> lightVolumeProbes;
#else
StructuredBuffer<ShLightVolumeProbe> lightVolumeProbes;
#endif

[[vk::binding(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_HITS, DESC_SET_LIGHT_SOURCES)]]
#if defined(QR_LIGHT_VOLUME_HITS_WRITEABLE)
RWStructuredBuffer<ShLightVolumeHit> lightVolumeHits;
#else
StructuredBuffer<ShLightVolumeHit> lightVolumeHits;
#endif

[[vk::binding(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_LOCAL, DESC_SET_LIGHT_SOURCES)]]
StructuredBuffer<float4> q2LightVolumeLocal;

#if defined(QR_LIGHT_VOLUME_OCTA_WRITEABLE)
[[vk::binding(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_COLOR, DESC_SET_LIGHT_SOURCES), vk::image_format("r32ui")]]
RWTexture2D<uint4> q2LightVolumeOctaColor;

[[vk::binding(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_VIS, DESC_SET_LIGHT_SOURCES), vk::image_format("rg16f")]]
RWTexture2D<float4> q2LightVolumeOctaVis;
#else
[[vk::binding(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_COLOR, DESC_SET_LIGHT_SOURCES)]]
Texture2D<uint4> q2LightVolumeOctaColor;

[[vk::binding(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_VIS, DESC_SET_LIGHT_SOURCES)]]
Texture2D<float4> q2LightVolumeOctaVis;
#endif

[[vk::binding(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_DIRTY_AABBS, DESC_SET_LIGHT_SOURCES)]]
StructuredBuffer<float4> q2LightVolumeDirtyAabbs;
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

// Number of active streamed local volume slots uploaded this frame (q2LightVolumeLocal[0].x).
uint q2LightVolumeLocalCount()
{
    return min(uint(max(q2LightVolumeLocal[0].x, 0.0) + 0.5), Q2_LIGHT_VOLUME_MAX_ACTIVE_LOCAL);
}

uint q2LightVolumeLocalTagId(const uint slot, const float rawSalt)
{
    return Q2_LIGHT_VOLUME_CASCADES + slot + uint(max(rawSalt, 0.0) + 0.5) * 64u;
}

// Smallest containing warmed local volume slot, or -1. Cold slots (age == 0) fall through to
// global cascades so newly streamed/teleported slots never flash black or sky before convergence.
int q2LightVolumeFindLocalEx(const float3 position, out float outWarmupWeight)
{
    outWarmupWeight = 0.0;
    int best = -1;
    float bestHalfVol = 1e30;
    const uint count = q2LightVolumeLocalCount();

    for (uint i = 0u; i < count; i++)
    {
        const float4 row0 = q2LightVolumeLocal[1u + i * 2u];
        const float4 row1 = q2LightVolumeLocal[1u + i * 2u + 1u];
        if (!(row0.w > 0.5) || !(row1.x > 0.0 && row1.y > 0.0 && row1.z > 0.0))
        {
            continue;
        }

        const float3 delta = abs(position - row0.xyz);
        const float halfVol = row1.x * row1.y * row1.z;
        if (all(delta <= row1.xyz + 1e-4) && halfVol < bestHalfVol)
        {
            best = int(i);
            bestHalfVol = halfVol;
            outWarmupWeight = saturate(row0.w * (1.0 / 3.0));
        }
    }

    return best;
}

int q2LightVolumeFindLocal(const float3 position)
{
    float dummyWarmup = 0.0;
    return q2LightVolumeFindLocalEx(position, dummyWarmup);
}

bool q2LightVolumeHasScreenStaleDirtyAabb()
{
    const uint dirtyCount = min(globalUniform.finalGatherParams.z, Q2_LIGHT_VOLUME_MAX_DIRTY_AABBS);
    [unroll]
    for (uint i = 0u; i < Q2_LIGHT_VOLUME_MAX_DIRTY_AABBS; i++)
    {
        if (i < dirtyCount && q2LightVolumeDirtyAabbs[i * 2u].w > 1.5)
        {
            return true;
        }
    }
    return false;
}

bool q2LightVolumeResolveInvocation(const uint invocation, out ShLightVolumeInvocation outInv)
{
    outInv = (ShLightVolumeInvocation)0;

    if (invocation < Q2_LIGHT_VOLUME_PROBES_PER_CASCADE)
    {
        const float4 schedHeader = q2LightVolumeLocal[0];
        const bool forceCascade0 = q2LightVolumeHasScreenStaleDirtyAabb();
        const uint schedCascade = min(uint(max(schedHeader.z, 0.0) + 0.5), Q2_LIGHT_VOLUME_CASCADES - 1u);
        const uint cutAge = uint(max(schedHeader.w, 0.0) + 0.5);
        const uint cascade = forceCascade0 ? 0u : schedCascade;
        const uint slotX = invocation % Q2_LIGHT_VOLUME_DIM;
        const uint slotY = (invocation / Q2_LIGHT_VOLUME_DIM) % Q2_LIGHT_VOLUME_DIM;
        const uint slotZ = invocation / (Q2_LIGHT_VOLUME_DIM * Q2_LIGHT_VOLUME_DIM);
        const int3 baseCell = q2LightVolumeCascadeBaseCell(cascade);
        const int3 worldCell = int3(
            q2LightVolumeUnwrapWorldCell(baseCell.x, slotX),
            q2LightVolumeUnwrapWorldCell(baseCell.y, slotY),
            q2LightVolumeUnwrapWorldCell(baseCell.z, slotZ));

        outInv.probeIndex = cascade * Q2_LIGHT_VOLUME_PROBES_PER_CASCADE + invocation;
        outInv.stageIndex = outInv.probeIndex;
        outInv.probeLocalIndex = invocation;
        outInv.seedSalt = cascade;
        outInv.cellTag = q2LightVolumePackCellTag(cascade, worldCell);
        outInv.cellSize = q2LightVolumeCascadeCellSize(cascade);
        outInv.convergeAlpha = (cutAge < 6u) ? (1.0 / float(cutAge / 3u + 1u)) : 0.0;
        outInv.probePosition = (float3(worldCell) + 0.5) * outInv.cellSize;
        return true;
    }

    const uint localProbe = invocation - Q2_LIGHT_VOLUME_PROBES_PER_CASCADE;
    if (localProbe >= Q2_LIGHT_VOLUME_PROBES_PER_LOCAL)
    {
        return false;
    }

    const int schedSlot = int(max(q2LightVolumeLocal[0].y, 0.0) + 0.5) - 1;
    if (schedSlot < 0 || uint(schedSlot) >= q2LightVolumeLocalCount())
    {
        return false;
    }

    const uint slot = uint(schedSlot);
    const float4 row0 = q2LightVolumeLocal[1u + slot * 2u];
    const float4 row1 = q2LightVolumeLocal[1u + slot * 2u + 1u];
    if (!(row1.x > 0.0 && row1.y > 0.0 && row1.z > 0.0))
    {
        return false;
    }

    const uint x = localProbe % Q2_LIGHT_VOLUME_LOCAL_DIM;
    const uint y = (localProbe / Q2_LIGHT_VOLUME_LOCAL_DIM) % Q2_LIGHT_VOLUME_LOCAL_DIM;
    const uint z = localProbe / (Q2_LIGHT_VOLUME_LOCAL_DIM * Q2_LIGHT_VOLUME_LOCAL_DIM);
    const float3 cellSize3 = (row1.xyz * 2.0) / float(Q2_LIGHT_VOLUME_LOCAL_DIM);
    const uint tagId = q2LightVolumeLocalTagId(slot, row1.w);

    outInv.probeIndex = Q2_LIGHT_VOLUME_CASCADE_PROBE_COUNT +
        slot * Q2_LIGHT_VOLUME_PROBES_PER_LOCAL + localProbe;
    outInv.stageIndex = outInv.probeIndex;
    outInv.probeLocalIndex = localProbe;
    outInv.seedSalt = tagId;
    outInv.cellTag = q2LightVolumePackCellTag(tagId, int3(int(x), int(y), int(z)));
    outInv.cellSize = max(cellSize3.x, max(cellSize3.y, cellSize3.z));
    outInv.convergeAlpha = 1.0 / max(row0.w, 1.0);
    outInv.probePosition = row0.xyz - row1.xyz +
        (float3(float(x), float(y), float(z)) + 0.5) * cellSize3;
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
    const uint volumeTagId,
    const float3 boxOrigin,
    const float3 halfExtents,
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
    const float3 cellSize3 = (halfExtents * 2.0) / float(dim);
    const float minCellSize = min(cellSize3.x, min(cellSize3.y, cellSize3.z));
    const float3 index = (query.position - boxOrigin) / cellSize3 + float(dim) * 0.5;

    int3 base;
    float3 frac;
    for (uint axis = 0u; axis < 3u; axis++)
    {
        const float baseValue = floor(index[axis] - 0.5);
        base[axis] = clamp(int(baseValue), 0, int(dim) - 2);
        frac[axis] = clamp(index[axis] - 0.5 - float(base[axis]), 0.0, 1.0);
    }

    const int3 gridBase = isCascade ? q2LightVolumeCascadeBaseCell(volumeIndex) : int3(0, 0, 0);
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
                    corner.position = (float3(cellCoord) + 0.5) * cellSize3.x;
                }
                else
                {
                    corner.probeIndex = localVolumeStart +
                        uint((cellCoord.z * int(dim) + cellCoord.y) * int(dim) + cellCoord.x);
                    corner.position = boxOrigin - halfExtents + (float3(cellCoord) + 0.5) * cellSize3;
                }

                const ShLightVolumeProbe probe = lightVolumeProbes[corner.probeIndex];
                const float w = q2LightVolumeComputeCornerWeight(query, probe, corner, minCellSize);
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

    float warmupWeight = 0.0;
    bool hasLocal = false;
    float localIntegrated[4][3];
    const int local = q2LightVolumeFindLocalEx(position, warmupWeight);
    if (local >= 0)
    {
        const uint slot = uint(local);
        const float4 row0 = q2LightVolumeLocal[1u + slot * 2u];
        const float4 row1 = q2LightVolumeLocal[1u + slot * 2u + 1u];
        const uint tagId = q2LightVolumeLocalTagId(slot, row1.w);
        if (q2AccumulateLightVolumeBox(false, slot, tagId, row0.xyz, row1.xyz, query, localIntegrated))
        {
            if (warmupWeight >= 0.999)
            {
                outIntegrated = localIntegrated;
                return true;
            }
            hasLocal = true;
        }
    }

    const int firstCascade = q2LightVolumeFindCascade(position);
    if (firstCascade >= 0)
    {
        const uint maxCascade = min(uint(firstCascade) + 2u, Q2_LIGHT_VOLUME_CASCADES);
        for (uint cascade = uint(firstCascade); cascade < maxCascade; cascade++)
        {
            const float half = q2LightVolumeBounds(cascade) * 0.5;
            const float3 origin = q2LightVolumeCascadeOrigin(cascade);
            if (q2AccumulateLightVolumeBox(true, cascade, cascade, origin, (float3)half, query, outIntegrated))
            {
                if (hasLocal)
                {
                    for (uint b = 0u; b < 4u; b++)
                    {
                        for (uint c = 0u; c < 3u; c++)
                        {
                            outIntegrated[b][c] = lerp(outIntegrated[b][c], localIntegrated[b][c], warmupWeight);
                        }
                    }
                }
                return true;
            }
        }
    }

    if (hasLocal)
    {
        outIntegrated = localIntegrated;
        return true;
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

// Evaluates Ramamoorthi-Hanrahan irradiance matching LightVolume::EvaluateIrradiance on the CPU,
// using macro geoNormal for half-space probe culling and shadingNormal for directional irradiance.
bool q2EvaluateLightVolumeIrradianceGeo(
    const float3 position, const float3 shadingNormal, const float3 geoNormal, out float3 outIrradiance)
{
    outIrradiance = (float3)0.0;

    const float lenSq = dot(shadingNormal, shadingNormal);
    const float3 n = (isfinite(lenSq) && lenSq > 1e-12)
        ? (shadingNormal * rsqrt(lenSq))
        : float3(0.0, 0.0, 1.0);
    const float geoLenSq = dot(geoNormal, geoNormal);
    const bool hasGeo = isfinite(geoLenSq) && geoLenSq > 1e-12;
    const float3 cullN = hasGeo ? (geoNormal * rsqrt(geoLenSq)) : n;

    float integrated[4][3];
    if (!q2InterpolateLightVolumeShOriented(position, cullN, hasGeo || (isfinite(lenSq) && lenSq > 1e-12), integrated))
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

// Evaluates Ramamoorthi-Hanrahan irradiance matching LightVolume::EvaluateIrradiance on the CPU.
bool q2EvaluateLightVolumeIrradiance(const float3 position, const float3 normal, out float3 outIrradiance)
{
    return q2EvaluateLightVolumeIrradianceGeo(position, normal, normal, outIrradiance);
}

float3 q2SampleVolumeRayDirection(const uint rayIndex, const uint rayCount, const float2 u)
{
    const float denom = float(max(rayCount, 1u));
    const float z = clamp(1.0 - 2.0 * (float(rayIndex) + clamp(u.x, 0.0, 0.9999)) / denom, -1.0, 1.0);
    const float r = sqrt(max(1.0 - z * z, 0.0));
    const float phi = 2.39996323 * float(rayIndex) + 6.28318530 * u.y;
    return float3(r * cos(phi), r * sin(phi), z);
}

#if defined(QR_LIGHT_VOLUME_PROBES_WRITEABLE)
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

bool q2LightVolumeIsPointDirty(const float3 position, const float expandMargin)
{
    const uint dirtyCount = min(globalUniform.finalGatherParams.z, Q2_LIGHT_VOLUME_MAX_DIRTY_AABBS);
    for (uint i = 0u; i < dirtyCount; i++)
    {
        const float3 bmin = q2LightVolumeDirtyAabbs[i * 2u].xyz - expandMargin;
        const float3 bmax = q2LightVolumeDirtyAabbs[i * 2u + 1u].xyz + expandMargin;
        if (all(position >= bmin) && all(position <= bmax))
        {
            return true;
        }
    }
    return false;
}

bool q2LightVolumeIsScreenHistoryStale(const float3 position, const float expandMargin)
{
    const uint dirtyCount = min(globalUniform.finalGatherParams.z, Q2_LIGHT_VOLUME_MAX_DIRTY_AABBS);
    for (uint i = 0u; i < dirtyCount; i++)
    {
        const float4 bminW = q2LightVolumeDirtyAabbs[i * 2u];
        if (!(bminW.w > 1.5))
        {
            continue;
        }
        const float3 bmin = bminW.xyz - expandMargin;
        const float3 bmax = q2LightVolumeDirtyAabbs[i * 2u + 1u].xyz + expandMargin;
        if (all(position >= bmin) && all(position <= bmax))
        {
            return true;
        }
    }
    return false;
}

bool q2LightVolumeIsProbeHistoryStale(const float3 position, const float expandMargin)
{
    const uint dirtyCount = min(globalUniform.finalGatherParams.z, Q2_LIGHT_VOLUME_MAX_DIRTY_AABBS);
    for (uint i = 0u; i < dirtyCount; i++)
    {
        const float4 bminW = q2LightVolumeDirtyAabbs[i * 2u];
        if (!(bminW.w > 0.5))
        {
            continue;
        }
        const float3 bmin = bminW.xyz - expandMargin;
        const float3 bmax = q2LightVolumeDirtyAabbs[i * 2u + 1u].xyz + expandMargin;
        if (all(position >= bmin) && all(position <= bmax))
        {
            return true;
        }
    }
    return false;
}

bool q2LightVolumeIsLightDirty(const float3 position, const float expandMargin)
{
    const uint dirtyCount = min(globalUniform.finalGatherParams.z, Q2_LIGHT_VOLUME_MAX_DIRTY_AABBS);
    for (uint i = 0u; i < dirtyCount; i++)
    {
        const float4 bmaxW = q2LightVolumeDirtyAabbs[i * 2u + 1u];
        if (asuint(bmaxW.w) == 0u)
        {
            continue;
        }
        const float3 bmin = q2LightVolumeDirtyAabbs[i * 2u].xyz - expandMargin;
        const float3 bmax = bmaxW.xyz + expandMargin;
        if (all(position >= bmin) && all(position <= bmax))
        {
            return true;
        }
    }
    return false;
}

float q2LightVolumeDirtyWeightImpl(const float3 position, const float innerPad, const float feather,
                                   const bool lightsOnly, out float outMaxMode)
{
    float maxW = 0.0;
    outMaxMode = 0.0;
    const uint dirtyCount = min(globalUniform.finalGatherParams.z, Q2_LIGHT_VOLUME_MAX_DIRTY_AABBS);
    for (uint i = 0u; i < dirtyCount; i++)
    {
        const float4 bmaxW = q2LightVolumeDirtyAabbs[i * 2u + 1u];
        if (lightsOnly && asuint(bmaxW.w) == 0u)
        {
            continue;
        }
        const float4 bminW = q2LightVolumeDirtyAabbs[i * 2u];
        const float3 bmin = bminW.xyz - innerPad;
        const float3 bmax = bmaxW.xyz + innerPad;
        const float3 q = max(max(bmin - position, position - bmax), (float3)0.0);
        const float dist = length(q);
        const float w = (feather > 1e-4) ? smoothstep(feather, 0.0, dist) : ((dist <= 0.0) ? 1.0 : 0.0);
        if (w > 0.0)
        {
            maxW = max(maxW, w);
            outMaxMode = max(outMaxMode, bminW.w);
        }
    }
    return maxW;
}

float q2LightVolumePointDirtyWeight(const float3 position, const float innerPad, const float feather,
                                    out float outMaxMode)
{
    return q2LightVolumeDirtyWeightImpl(position, innerPad, feather, false, outMaxMode);
}

float q2LightVolumeLightDirtyWeight(const float3 position, const float innerPad, const float feather,
                                    out float outMaxMode)
{
    return q2LightVolumeDirtyWeightImpl(position, innerPad, feather, true, outMaxMode);
}

bool q2LightVolumeGetDirtyMinFrame(const float3 position, const float expandMargin, out uint outMinFrame)
{
    outMinFrame = 0u;
    bool dirty = false;
    const uint dirtyCount = min(globalUniform.finalGatherParams.z, Q2_LIGHT_VOLUME_MAX_DIRTY_AABBS);
    for (uint i = 0u; i < dirtyCount; i++)
    {
        const float3 bmin = q2LightVolumeDirtyAabbs[i * 2u].xyz - expandMargin;
        const float4 bmaxW = q2LightVolumeDirtyAabbs[i * 2u + 1u];
        const float3 bmax = bmaxW.xyz + expandMargin;
        if (all(position >= bmin) && all(position <= bmax))
        {
            dirty = true;
            const uint tag = asuint(bmaxW.w);
            const uint reqFrame = (tag > 0u) ? (tag - 1u) : globalUniform.frameId;
            outMinFrame = max(outMinFrame, reqFrame);
        }
    }
    return dirty;
}

float2 q2OctaEncode(const float3 direction)
{
    const float absSum = abs(direction.x) + abs(direction.y) + abs(direction.z);
    if (!(absSum > 1e-6))
    {
        return float2(0.5, 0.5);
    }

    float3 p = direction / absSum;
    if (p.z < 0.0)
    {
        const float2 signNotZero = float2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0);
        p.xy = (1.0 - abs(p.yx)) * signNotZero;
    }

    return clamp(p.xy * 0.5 + 0.5, (float2)0.0, (float2)1.0);
}

float3 q2OctaDecode(const float2 uv)
{
    const float2 oct = clamp(uv, (float2)0.0, (float2)1.0) * 2.0 - 1.0;
    float3 n = float3(oct.x, oct.y, 1.0 - abs(oct.x) - abs(oct.y));
    if (n.z < 0.0)
    {
        const float2 signNotZero = float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
        n.xy = (1.0 - abs(n.yx)) * signNotZero;
    }
    return safeNormalize(n);
}

int2 q2ProbeAtlasOrigin(const uint probeIndex)
{
    const uint perRow = max(globalUniform.lightVolumeAtlasParams.z, 1u);
    return int2(
        int((probeIndex % perRow) * Q2_LIGHT_VOLUME_OCTA_STRIDE),
        int((probeIndex / perRow) * Q2_LIGHT_VOLUME_OCTA_STRIDE));
}

int2 q2MapOctaBorderTexel(const int2 localCoord)
{
    const int maxInner = int(Q2_LIGHT_VOLUME_OCTA_INNER);
    const int lastTile = int(Q2_LIGHT_VOLUME_OCTA_STRIDE) - 1;
    const bool xMin = (localCoord.x == 0);
    const bool xMax = (localCoord.x == lastTile);
    const bool yMin = (localCoord.y == 0);
    const bool yMax = (localCoord.y == lastTile);

    if ((xMin || xMax) && (yMin || yMax))
    {
        return int2(xMin ? maxInner : 1, yMin ? maxInner : 1);
    }
    if (xMin || xMax)
    {
        return int2(xMin ? 1 : maxInner, (maxInner + 1) - clamp(localCoord.y, 1, maxInner));
    }
    if (yMin || yMax)
    {
        return int2((maxInner + 1) - clamp(localCoord.x, 1, maxInner), yMin ? 1 : maxInner);
    }
    return clamp(localCoord, int2(1, 1), int2(maxInner, maxInner));
}

float3 q2SampleOctaColorTile4Tap(const int2 tileOrigin, const float2 uv)
{
    const float2 f = uv * float(Q2_LIGHT_VOLUME_OCTA_INNER) + 0.5;
    const int2 p0 = clamp(int2(floor(f)), int2(0, 0), int2(int(Q2_LIGHT_VOLUME_OCTA_STRIDE) - 2, int(Q2_LIGHT_VOLUME_OCTA_STRIDE) - 2));
    const float2 t = saturate(f - float2(p0));

    const float3 c00 = decodeE5B9G9R9(q2LightVolumeOctaColor[tileOrigin + p0].x);
    const float3 c10 = decodeE5B9G9R9(q2LightVolumeOctaColor[tileOrigin + p0 + int2(1, 0)].x);
    const float3 c01 = decodeE5B9G9R9(q2LightVolumeOctaColor[tileOrigin + p0 + int2(0, 1)].x);
    const float3 c11 = decodeE5B9G9R9(q2LightVolumeOctaColor[tileOrigin + p0 + int2(1, 1)].x);

    return lerp(lerp(c00, c10, t.x), lerp(c01, c11, t.x), t.y);
}

float2 q2SampleOctaVisTile4Tap(const int2 tileOrigin, const float2 uv)
{
    const float2 f = uv * float(Q2_LIGHT_VOLUME_OCTA_INNER) + 0.5;
    const int2 p0 = clamp(int2(floor(f)), int2(0, 0), int2(int(Q2_LIGHT_VOLUME_OCTA_STRIDE) - 2, int(Q2_LIGHT_VOLUME_OCTA_STRIDE) - 2));
    const float2 t = saturate(f - float2(p0));

    const float2 v00 = q2LightVolumeOctaVis[tileOrigin + p0].xy;
    const float2 v10 = q2LightVolumeOctaVis[tileOrigin + p0 + int2(1, 0)].xy;
    const float2 v01 = q2LightVolumeOctaVis[tileOrigin + p0 + int2(0, 1)].xy;
    const float2 v11 = q2LightVolumeOctaVis[tileOrigin + p0 + int2(1, 1)].xy;

    return lerp(lerp(v00, v10, t.x), lerp(v01, v11, t.x), t.y);
}

float3 q2EvalLightVolumeShIrradiance(const float sh[4][3], const float3 normal)
{
    const float lenSq = dot(normal, normal);
    const float3 n = (isfinite(lenSq) && lenSq > 1e-12) ? (normal * rsqrt(lenSq)) : (float3)0.0;

    float3 outIrradiance = (float3)0.0;
    for (uint channel = 0u; channel < 3u; channel++)
    {
        const float irradiance = 0.886227 * sh[0][channel] +
                                 1.023328 * (sh[1][channel] * n.x +
                                             sh[2][channel] * n.y +
                                             sh[3][channel] * n.z);
        outIrradiance[channel] = max(irradiance, 0.0);
    }
    return outIrradiance;
}

bool q2AccumulateLightVolumeShChebyshevBox(
    const bool isCascade,
    const uint volumeIndex,
    const uint volumeTagId,
    const float3 boxOrigin,
    const float3 halfExtents,
    const float3 position,
    const float3 normal,
    const bool useNormalWeight,
    out float outSh[4][3])
{
    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            outSh[band][channel] = 0.0;
        }
    }

    const uint dim = isCascade ? Q2_LIGHT_VOLUME_DIM : Q2_LIGHT_VOLUME_LOCAL_DIM;
    const float3 cellSize3 = (halfExtents * 2.0) / float(dim);
    const float minCellSize = min(cellSize3.x, min(cellSize3.y, cellSize3.z));
    const float3 index = (position - boxOrigin) / cellSize3 + float(dim) * 0.5;

    int3 base;
    float3 frac;
    for (uint axis = 0u; axis < 3u; axis++)
    {
        const float baseValue = floor(index[axis] - 0.5);
        base[axis] = clamp(int(baseValue), 0, int(dim) - 2);
        frac[axis] = clamp(index[axis] - 0.5 - float(base[axis]), 0.0, 1.0);
    }

    const int3 gridBase = isCascade ? q2LightVolumeCascadeBaseCell(volumeIndex) : int3(0, 0, 0);
    const uint localVolumeStart = Q2_LIGHT_VOLUME_CASCADE_PROBE_COUNT +
        volumeIndex * Q2_LIGHT_VOLUME_PROBES_PER_LOCAL;

    const uint maxAtlasProbes = globalUniform.lightVolumeAtlasParams.w;
    const bool atlasReady = (globalUniform.lightVolumeAtlasParams.x > 0u && maxAtlasProbes > 0u);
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
                const uint probeIdx = isCascade
                    ? q2LightVolumeCascadeToroidalIndex(volumeIndex, cellCoord)
                    : (localVolumeStart + uint((cellCoord.z * int(dim) + cellCoord.y) * int(dim) + cellCoord.x));
                if (probeIdx >= Q2_LIGHT_VOLUME_TOTAL_PROBES)
                {
                    continue;
                }

                const ShLightVolumeProbe probe = lightVolumeProbes[probeIdx];
                const uint expectedTag = q2LightVolumePackCellTag(volumeTagId, cellCoord);
                const float validity = probe.meta.x;
                if (asuint(probe.meta.w) != expectedTag || !isfinite(validity) || !(validity > 0.0))
                {
                    continue;
                }

                const float3 probePos = isCascade
                    ? ((float3(cellCoord) + 0.5) * cellSize3.x)
                    : (boxOrigin - halfExtents + (float3(cellCoord) + 0.5) * cellSize3);

                float w = wx * wy * wz * min(validity, 1.0);
                const float3 toProbe = probePos - position;
                const float dist = length(toProbe);
                if (useNormalWeight && dist > 1e-4)
                {
                    const float dotN = dot(toProbe / dist, normal);
                    if (dotN <= 0.0)
                    {
                        continue;
                    }
                    w *= smoothstep(0.0, 0.25, dotN);
                }

                float dirMeanDist = probe.meta.y;
                float dirMeanDistSq = probe.meta.z;
                if (atlasReady && probeIdx < maxAtlasProbes && dist > 1e-4)
                {
                    const int2 tileOrigin = q2ProbeAtlasOrigin(probeIdx);
                    const float2 visUv = q2OctaEncode(-toProbe / dist);
                    const float2 visMoments = q2SampleOctaVisTile4Tap(tileOrigin, visUv);
                    if (isfinite(visMoments.x) && visMoments.x > 0.0)
                    {
                        dirMeanDist = visMoments.x;
                        dirMeanDistSq = isfinite(visMoments.y) ? visMoments.y : probe.meta.z;
                    }
                }

                if (isfinite(dirMeanDist) && dirMeanDist > 0.0 && dist > dirMeanDist)
                {
                    const float safeMeanSq = isfinite(dirMeanDistSq) ? dirMeanDistSq : (dirMeanDist * dirMeanDist);
                    const float minVar = (minCellSize * 0.05) * (minCellSize * 0.05);
                    const float variance = max(abs(safeMeanSq - dirMeanDist * dirMeanDist), minVar);
                    const float diff = dist - dirMeanDist;
                    const float chebyshev = variance / (variance + diff * diff);
                    w *= chebyshev * chebyshev * chebyshev;
                }

                if (w <= 0.0)
                {
                    continue;
                }

                for (uint band = 0u; band < 4u; band++)
                {
                    for (uint channel = 0u; channel < 3u; channel++)
                    {
                        outSh[band][channel] += probe.sh[band][channel] * w;
                    }
                }
                weightSum += w;
            }
        }
    }

    if (!(weightSum > 1e-4))
    {
        return false;
    }

    const float invWeight = 1.0 / max(weightSum, 0.02);
    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            outSh[band][channel] *= invWeight;
        }
    }

    return true;
}

bool q2SampleLightVolumeShChebyshevOriented(
    const float3 position,
    const float3 normal,
    const bool useNormalWeight,
    out float outSh[4][3])
{
    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            outSh[band][channel] = 0.0;
        }
    }

    if (!(globalUniform.lightVolumeParams.x > 0.0))
    {
        return false;
    }

    const float lenSq = dot(normal, normal);
    const float3 safeNormal = (isfinite(lenSq) && lenSq > 1e-12) ? (normal * rsqrt(lenSq)) : (float3)0.0;
    const bool normalWeight = useNormalWeight && isfinite(lenSq) && lenSq > 1e-12;

    float warmupWeight = 0.0;
    bool hasLocal = false;
    float localSh[4][3];
    const int local = q2LightVolumeFindLocalEx(position, warmupWeight);
    if (local >= 0)
    {
        const uint slot = uint(local);
        const float4 row0 = q2LightVolumeLocal[1u + slot * 2u];
        const float4 row1 = q2LightVolumeLocal[1u + slot * 2u + 1u];
        const uint tagId = q2LightVolumeLocalTagId(slot, row1.w);
        if (q2AccumulateLightVolumeShChebyshevBox(false, slot, tagId, row0.xyz, row1.xyz,
                                                  position, safeNormal, normalWeight, localSh))
        {
            if (warmupWeight >= 0.999)
            {
                outSh = localSh;
                return true;
            }
            hasLocal = true;
        }
    }

    const int firstCascade = q2LightVolumeFindCascade(position);
    if (firstCascade >= 0)
    {
        for (uint cascade = uint(firstCascade); cascade < Q2_LIGHT_VOLUME_CASCADES; cascade++)
        {
            const float half = q2LightVolumeBounds(cascade) * 0.5;
            const float3 origin = q2LightVolumeCascadeOrigin(cascade);
            if (q2AccumulateLightVolumeShChebyshevBox(true, cascade, cascade, origin, (float3)half,
                                                      position, safeNormal, normalWeight, outSh))
            {
                if (hasLocal)
                {
                    for (uint b = 0u; b < 4u; b++)
                    {
                        for (uint c = 0u; c < 3u; c++)
                        {
                            outSh[b][c] = lerp(outSh[b][c], localSh[b][c], warmupWeight);
                        }
                    }
                }
                return true;
            }
        }
    }

    if (hasLocal)
    {
        outSh = localSh;
        return true;
    }

    return q2InterpolateLightVolumeShOriented(position, safeNormal, normalWeight, outSh);
}

bool q2SampleLightVolumeShChebyshev(const float3 position, out float outSh[4][3])
{
    return q2SampleLightVolumeShChebyshevOriented(position, (float3)0.0, false, outSh);
}

bool q2AccumulateOctahedralBox(
    const bool isCascade,
    const uint volumeIndex,
    const uint volumeTagId,
    const float3 boxOrigin,
    const float3 halfExtents,
    const float3 position,
    const float3 normal,
    const float2 normalUv,
    out float3 outIrradiance)
{
    outIrradiance = (float3)0.0;
    const uint maxAtlasProbes = globalUniform.lightVolumeAtlasParams.w;
    if (globalUniform.lightVolumeAtlasParams.x == 0u || maxAtlasProbes == 0u)
    {
        return false;
    }

    const uint dim = isCascade ? Q2_LIGHT_VOLUME_DIM : Q2_LIGHT_VOLUME_LOCAL_DIM;
    const float3 cellSize3 = (halfExtents * 2.0) / float(dim);
    const float minCellSize = min(cellSize3.x, min(cellSize3.y, cellSize3.z));
    const float3 index = (position - boxOrigin) / cellSize3 + float(dim) * 0.5;

    int3 base;
    float3 frac;
    for (uint axis = 0u; axis < 3u; axis++)
    {
        const float baseValue = floor(index[axis] - 0.5);
        base[axis] = clamp(int(baseValue), 0, int(dim) - 2);
        frac[axis] = clamp(index[axis] - 0.5 - float(base[axis]), 0.0, 1.0);
    }

    const int3 gridBase = isCascade ? q2LightVolumeCascadeBaseCell(volumeIndex) : int3(0, 0, 0);
    const uint localVolumeStart = Q2_LIGHT_VOLUME_CASCADE_PROBE_COUNT +
        volumeIndex * Q2_LIGHT_VOLUME_PROBES_PER_LOCAL;

    float3 irrSum = (float3)0.0;
    float weightSum = 0.0;
    bool hitUnallocatedProbe = false;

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
                const uint probeIdx = isCascade
                    ? q2LightVolumeCascadeToroidalIndex(volumeIndex, cellCoord)
                    : (localVolumeStart + uint((cellCoord.z * int(dim) + cellCoord.y) * int(dim) + cellCoord.x));
                if (probeIdx >= maxAtlasProbes)
                {
                    hitUnallocatedProbe = true;
                    continue;
                }

                const ShLightVolumeProbe probe = lightVolumeProbes[probeIdx];
                const uint expectedTag = q2LightVolumePackCellTag(volumeTagId, cellCoord);
                const float validity = probe.meta.x;
                if (asuint(probe.meta.w) != expectedTag || !isfinite(validity) || !(validity > 0.0))
                {
                    continue;
                }

                const float3 probePos = isCascade
                    ? ((float3(cellCoord) + 0.5) * cellSize3.x)
                    : (boxOrigin - halfExtents + (float3(cellCoord) + 0.5) * cellSize3);

                float w = wx * wy * wz * min(validity, 1.0);
                const float3 toProbe = probePos - position;
                const float dist = length(toProbe);
                if (dist > 1e-4)
                {
                    const float dotN = dot(toProbe / dist, normal);
                    if (dotN <= 0.0)
                    {
                        continue;
                    }
                    w *= smoothstep(0.0, 0.25, dotN);
                }

                const int2 tileOrigin = q2ProbeAtlasOrigin(probeIdx);
                const float2 visUv = (dist > 1e-4) ? q2OctaEncode(-toProbe / dist) : normalUv;
                const float2 visMoments = q2SampleOctaVisTile4Tap(tileOrigin, visUv);
                const float dirMeanDist = (isfinite(visMoments.x) && visMoments.x > 0.0) ? visMoments.x : probe.meta.y;
                const float dirMeanDistSq = (isfinite(visMoments.x) && visMoments.x > 0.0 && isfinite(visMoments.y))
                    ? visMoments.y
                    : probe.meta.z;

                if (isfinite(dirMeanDist) && dirMeanDist > 0.0 && dist > dirMeanDist)
                {
                    const float minVar = (minCellSize * 0.05) * (minCellSize * 0.05);
                    const float variance = max(abs(dirMeanDistSq - dirMeanDist * dirMeanDist), minVar);
                    const float diff = dist - dirMeanDist;
                    const float chebyshev = variance / (variance + diff * diff);
                    w *= chebyshev * chebyshev * chebyshev;
                }

                if (w <= 0.0)
                {
                    continue;
                }

                const float3 tileIrr = q2SampleOctaColorTile4Tap(tileOrigin, normalUv);
                irrSum += tileIrr * w;
                weightSum += w;
            }
        }
    }

    if (hitUnallocatedProbe && !(weightSum > 0.05))
    {
        return false;
    }
    if (!(weightSum > 0.05))
    {
        return false;
    }

    outIrradiance = max(irrSum / max(weightSum, 0.02), (float3)0.0);
    return true;
}

bool q2AccumulateOctahedralBoxPair(
    const bool isCascade,
    const uint volumeIndex,
    const uint volumeTagId,
    const float3 boxOrigin,
    const float3 halfExtents,
    const float3 position,
    const float3 normal,
    const float2 uvA,
    const float2 uvB,
    out float3 outIrrA,
    out float3 outIrrB)
{
    outIrrA = (float3)0.0;
    outIrrB = (float3)0.0;
    const uint maxAtlasProbes = globalUniform.lightVolumeAtlasParams.w;
    if (globalUniform.lightVolumeAtlasParams.x == 0u || maxAtlasProbes == 0u)
    {
        return false;
    }

    const uint dim = isCascade ? Q2_LIGHT_VOLUME_DIM : Q2_LIGHT_VOLUME_LOCAL_DIM;
    const float3 cellSize3 = (halfExtents * 2.0) / float(dim);
    const float minCellSize = min(cellSize3.x, min(cellSize3.y, cellSize3.z));
    const float3 index = (position - boxOrigin) / cellSize3 + float(dim) * 0.5;

    int3 base;
    float3 frac;
    for (uint axis = 0u; axis < 3u; axis++)
    {
        const float baseValue = floor(index[axis] - 0.5);
        base[axis] = clamp(int(baseValue), 0, int(dim) - 2);
        frac[axis] = clamp(index[axis] - 0.5 - float(base[axis]), 0.0, 1.0);
    }

    const int3 gridBase = isCascade ? q2LightVolumeCascadeBaseCell(volumeIndex) : int3(0, 0, 0);
    const uint localVolumeStart = Q2_LIGHT_VOLUME_CASCADE_PROBE_COUNT +
        volumeIndex * Q2_LIGHT_VOLUME_PROBES_PER_LOCAL;

    float3 irrSumA = (float3)0.0;
    float3 irrSumB = (float3)0.0;
    float weightSum = 0.0;
    bool hitUnallocatedProbe = false;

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
                const uint probeIdx = isCascade
                    ? q2LightVolumeCascadeToroidalIndex(volumeIndex, cellCoord)
                    : (localVolumeStart + uint((cellCoord.z * int(dim) + cellCoord.y) * int(dim) + cellCoord.x));
                if (probeIdx >= maxAtlasProbes)
                {
                    hitUnallocatedProbe = true;
                    continue;
                }

                const ShLightVolumeProbe probe = lightVolumeProbes[probeIdx];
                const uint expectedTag = q2LightVolumePackCellTag(volumeTagId, cellCoord);
                const float validity = probe.meta.x;
                if (asuint(probe.meta.w) != expectedTag || !isfinite(validity) || !(validity > 0.0))
                {
                    continue;
                }

                const float3 probePos = isCascade
                    ? ((float3(cellCoord) + 0.5) * cellSize3.x)
                    : (boxOrigin - halfExtents + (float3(cellCoord) + 0.5) * cellSize3);

                float w = wx * wy * wz * min(validity, 1.0);
                const float3 toProbe = probePos - position;
                const float dist = length(toProbe);
                if (dist > 1e-4)
                {
                    const float dotN = dot(toProbe / dist, normal);
                    if (dotN <= 0.0)
                    {
                        continue;
                    }
                    w *= smoothstep(0.0, 0.25, dotN);
                }

                const int2 tileOrigin = q2ProbeAtlasOrigin(probeIdx);
                const float2 visUv = (dist > 1e-4) ? q2OctaEncode(-toProbe / dist) : uvB;
                const float2 visMoments = q2SampleOctaVisTile4Tap(tileOrigin, visUv);
                const float dirMeanDist = (isfinite(visMoments.x) && visMoments.x > 0.0) ? visMoments.x : probe.meta.y;
                const float dirMeanDistSq = (isfinite(visMoments.x) && visMoments.x > 0.0 && isfinite(visMoments.y))
                    ? visMoments.y
                    : probe.meta.z;

                if (isfinite(dirMeanDist) && dirMeanDist > 0.0 && dist > dirMeanDist)
                {
                    const float minVar = (minCellSize * 0.05) * (minCellSize * 0.05);
                    const float variance = max(abs(dirMeanDistSq - dirMeanDist * dirMeanDist), minVar);
                    const float diff = dist - dirMeanDist;
                    const float chebyshev = variance / (variance + diff * diff);
                    w *= chebyshev * chebyshev * chebyshev;
                }

                if (w <= 0.0)
                {
                    continue;
                }

                irrSumA += q2SampleOctaColorTile4Tap(tileOrigin, uvA) * w;
                irrSumB += q2SampleOctaColorTile4Tap(tileOrigin, uvB) * w;
                weightSum += w;
            }
        }
    }

    if ((hitUnallocatedProbe && !(weightSum > 0.05)) || !(weightSum > 0.05))
    {
        return false;
    }

    const float invW = 1.0 / max(weightSum, 0.02);
    outIrrA = max(irrSumA * invW, (float3)0.0);
    outIrrB = max(irrSumB * invW, (float3)0.0);
    return true;
}

bool q2SampleLightVolumeOctahedralPairGeo(
    const float3 position, const float3 dirA, const float3 dirB, const float3 geoNormal,
    const float3 viewDir, out float3 outIrrA, out float3 outIrrB)
{
    outIrrA = (float3)0.0;
    outIrrB = (float3)0.0;
    if (!(globalUniform.lightVolumeParams.x > 0.0))
    {
        return false;
    }

    const float lenSqA = dot(dirA, dirA);
    const float3 nA = (isfinite(lenSqA) && lenSqA > 1e-12) ? (dirA * rsqrt(lenSqA)) : float3(0.0, 0.0, 1.0);
    const float lenSqB = dot(dirB, dirB);
    const float3 nB = (isfinite(lenSqB) && lenSqB > 1e-12) ? (dirB * rsqrt(lenSqB)) : float3(0.0, 0.0, 1.0);
    const float geoLenSq = dot(geoNormal, geoNormal);
    const float3 cullN = (isfinite(geoLenSq) && geoLenSq > 1e-12) ? (geoNormal * rsqrt(geoLenSq)) : nB;
    const float2 uvA = q2OctaEncode(nA);
    const float2 uvB = q2OctaEncode(nB);

    if (globalUniform.lightVolumeAtlasParams.x > 0u && globalUniform.lightVolumeAtlasParams.w > 0u)
    {
        float warmupWeight = 0.0;
        bool hasLocal = false;
        float3 localIrrA = (float3)0.0;
        float3 localIrrB = (float3)0.0;
        const int local = q2LightVolumeFindLocalEx(position, warmupWeight);
        if (local >= 0)
        {
            const uint slot = uint(local);
            const float4 row0 = q2LightVolumeLocal[1u + slot * 2u];
            const float4 row1 = q2LightVolumeLocal[1u + slot * 2u + 1u];
            const uint tagId = q2LightVolumeLocalTagId(slot, row1.w);
            if (q2AccumulateOctahedralBoxPair(false, slot, tagId, row0.xyz, row1.xyz, position, cullN, uvA, uvB, localIrrA, localIrrB))
            {
                if (warmupWeight >= 0.999)
                {
                    outIrrA = localIrrA;
                    outIrrB = localIrrB;
                    return true;
                }
                hasLocal = true;
            }
        }

        const int firstCascade = q2LightVolumeFindCascade(position);
        if (firstCascade >= 0)
        {
            const uint maxCascade = min(uint(firstCascade) + 2u, Q2_LIGHT_VOLUME_CASCADES);
            for (uint cascade = uint(firstCascade); cascade < maxCascade; cascade++)
            {
                const float half = q2LightVolumeBounds(cascade) * 0.5;
                const float3 origin = q2LightVolumeCascadeOrigin(cascade);
                if (q2AccumulateOctahedralBoxPair(true, cascade, cascade, origin, (float3)half, position, cullN, uvA, uvB, outIrrA, outIrrB))
                {
                    if (hasLocal)
                    {
                        outIrrA = lerp(outIrrA, localIrrA, warmupWeight);
                        outIrrB = lerp(outIrrB, localIrrB, warmupWeight);
                    }
                    return true;
                }
            }
        }

        if (hasLocal)
        {
            outIrrA = localIrrA;
            outIrrB = localIrrB;
            return true;
        }
    }

    const bool okA = q2EvaluateLightVolumeIrradianceGeo(position, nA, cullN, outIrrA);
    const bool okB = q2EvaluateLightVolumeIrradianceGeo(position, nB, cullN, outIrrB);
    return okA || okB;
}

bool q2SampleLightVolumeOctahedralGeo(
    const float3 position, const float3 shadingNormal, const float3 geoNormal,
    const float3 viewDir, out float3 outIrradiance)
{
    outIrradiance = (float3)0.0;
    if (!(globalUniform.lightVolumeParams.x > 0.0))
    {
        return false;
    }

    const float lenSq = dot(shadingNormal, shadingNormal);
    const float3 n = (isfinite(lenSq) && lenSq > 1e-12)
        ? (shadingNormal * rsqrt(lenSq))
        : float3(0.0, 0.0, 1.0);
    const float geoLenSq = dot(geoNormal, geoNormal);
    const float3 cullN = (isfinite(geoLenSq) && geoLenSq > 1e-12) ? (geoNormal * rsqrt(geoLenSq)) : n;
    const float2 normalUv = q2OctaEncode(n);

    if (globalUniform.lightVolumeAtlasParams.x > 0u && globalUniform.lightVolumeAtlasParams.w > 0u)
    {
        float warmupWeight = 0.0;
        bool hasLocal = false;
        float3 localIrr = (float3)0.0;
        const int local = q2LightVolumeFindLocalEx(position, warmupWeight);
        if (local >= 0)
        {
            const uint slot = uint(local);
            const float4 row0 = q2LightVolumeLocal[1u + slot * 2u];
            const float4 row1 = q2LightVolumeLocal[1u + slot * 2u + 1u];
            const uint tagId = q2LightVolumeLocalTagId(slot, row1.w);
            if (q2AccumulateOctahedralBox(false, slot, tagId, row0.xyz, row1.xyz, position, cullN, normalUv, localIrr))
            {
                if (warmupWeight >= 0.999)
                {
                    outIrradiance = localIrr;
                    return true;
                }
                hasLocal = true;
            }
        }

        const int firstCascade = q2LightVolumeFindCascade(position);
        if (firstCascade >= 0)
        {
            const uint maxCascade = min(uint(firstCascade) + 2u, Q2_LIGHT_VOLUME_CASCADES);
            for (uint cascade = uint(firstCascade); cascade < maxCascade; cascade++)
            {
                const float half = q2LightVolumeBounds(cascade) * 0.5;
                const float3 origin = q2LightVolumeCascadeOrigin(cascade);
                if (q2AccumulateOctahedralBox(true, cascade, cascade, origin, (float3)half, position, cullN, normalUv, outIrradiance))
                {
                    if (hasLocal)
                    {
                        outIrradiance = lerp(outIrradiance, localIrr, warmupWeight);
                    }
                    return true;
                }
            }
        }

        if (hasLocal)
        {
            outIrradiance = localIrr;
            return true;
        }
    }

    return q2EvaluateLightVolumeIrradianceGeo(position, n, cullN, outIrradiance);
}

bool q2SampleLightVolumeOctahedral(
    const float3 position, const float3 normal, const float3 viewDir, out float3 outIrradiance)
{
    return q2SampleLightVolumeOctahedralGeo(position, normal, normal, viewDir, outIrradiance);
}

#endif
