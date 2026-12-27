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

#include "ShaderCommonHLSL.hlsli"

[[vk::binding(0, 0)]] StructuredBuffer<uint> gridHeader;
[[vk::binding(1, 0)]] StructuredBuffer<ShLightGridSource> gridSources;
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> gridOffsets;
[[vk::binding(3, 0)]] RWStructuredBuffer<uint> gridIds;
[[vk::binding(4, 0)]] RWStructuredBuffer<uint> gridCounts;
[[vk::binding(5, 0)]] RWStructuredBuffer<ShLightGridTail> gridTail;
[[vk::binding(6, 0)]] StructuredBuffer<ShLightGridObb> gridObbs;
[[vk::binding(7, 0)]] StructuredBuffer<uint> gridSourceChunkMasks;
[[vk::binding(8, 0)]] StructuredBuffer<ShVisibilityChunkAabb> gridChunkAabbs;

#define LIGHT_GRID_BIT_WORDS (Q2_LIGHT_GRID_SOURCE_CAPACITY / 32)
#define LIGHT_GRID_ACTIVE_MASK_WORDS ((LIGHT_GRID_BIT_WORDS + 31) / 32)

groupshared uint s_lightBits[LIGHT_GRID_BIT_WORDS];
groupshared uint s_needsObbBits[LIGHT_GRID_BIT_WORDS];
groupshared uint s_needsDirBits[LIGHT_GRID_BIT_WORDS];
groupshared uint s_activeWordMask[LIGHT_GRID_ACTIVE_MASK_WORDS];
groupshared uint s_brickChunkMask[CHUNK_VIS_MASK_WORDS];
groupshared uint s_brickHasChunks;

bool q2AabbOverlapsRange(const float3 aMin, const float3 aMax, const float3 bMin, const float3 bMax)
{
    return all(aMin <= bMax) && all(bMin <= aMax);
}

bool q2BrickChunkMaskIntersectsSource(const uint srcIdx)
{
    const uint baseWord = srcIdx * uint(CHUNK_VIS_MASK_WORDS);
    [unroll]
    for (uint w = 0u; w < uint(CHUNK_VIS_MASK_WORDS); w++)
    {
        if ((s_brickChunkMask[w] & gridSourceChunkMasks[baseWord + w]) != 0u)
        {
            return true;
        }
    }
    return false;
}

bool q2ChunkMaskIntersectsSource(const uint mask[CHUNK_VIS_MASK_WORDS], const uint srcIdx)
{
    const uint baseWord = srcIdx * uint(CHUNK_VIS_MASK_WORDS);
    [unroll]
    for (uint w = 0u; w < uint(CHUNK_VIS_MASK_WORDS); w++)
    {
        if ((mask[w] & gridSourceChunkMasks[baseWord + w]) != 0u)
        {
            return true;
        }
    }
    return false;
}

float3 q2DecodeGridDir(const uint pad)
{
    const float2 oct =
        float2(float((pad >> 8u) & 0xFFu), float((pad >> 16u) & 0xFFu)) * (2.0 / 255.0) - 1.0;
    float3 n = float3(oct.x, oct.y, 1.0 - abs(oct.x) - abs(oct.y));
    if (n.z < 0.0)
    {
        const float2 signNotZero = float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
        n.xy = (1.0 - abs(n.yx)) * signNotZero;
    }
    return normalize(n);
}

bool q2GridDirectionalCull(const ShLightGridSource source, const float3 boxCenter,
                           const float3 boxHalf, const float influence)
{
    const uint coneByte = source.pad >> 24u;
    if (coneByte == 0u)
    {
        return false;
    }

    const float3 dir = q2DecodeGridDir(source.pad);
    const float3 toBox = boxCenter - source.originReach.xyz;

    // Conservative half-space test: reject only when the entire AABB lies strictly behind the
    // emitter plane (including octahedral direction quantization slack).
    const float maxForward = dot(toBox, dir) + dot(abs(dir), boxHalf);
    const float planeSlack = 0.06 + 0.02 * influence;
    if (maxForward < -planeSlack)
    {
        return true;
    }

    if (coneByte > 1u)
    {
        const float cosCone = float(coneByte - 1u) * (1.0 / 255.0);
        const float sinCone = sqrt(max(0.0, 1.0 - cosCone * cosCone));
        const float axial = dot(toBox, dir);
        const float distSq = dot(toBox, toBox);
        const float radial = sqrt(max(0.0, distSq - axial * axial));
        const float boundRadius = length(boxHalf) + source.radius + 0.06;
        if (radial * cosCone - axial * sinCone > boundRadius)
        {
            return true;
        }
    }

    return false;
}

bool q2GridObbCull(const ShLightGridObb obb, const float3 boxCenter, const float3 boxHalf)
{
    if (!(obb.centerFlags.w > 0.5))
    {
        return false;
    }

    const float3 d = boxCenter - obb.centerFlags.xyz;
    const float3 u0 = obb.axisXExtent.xyz;
    const float3 u1 = obb.axisYExtent.xyz;
    const float3 u2 = obb.axisZExtent.xyz;
    const float3 e = float3(obb.axisXExtent.w, obb.axisYExtent.w, obb.axisZExtent.w);

    const float3 au0 = abs(u0) + 1.0e-4;
    const float3 au1 = abs(u1) + 1.0e-4;
    const float3 au2 = abs(u2) + 1.0e-4;

    const float3 worldProj = au0 * e.x + au1 * e.y + au2 * e.z;
    if (any(abs(d) > boxHalf + worldProj))
    {
        return true;
    }

    if (abs(dot(d, u0)) > dot(boxHalf, au0) + e.x ||
        abs(dot(d, u1)) > dot(boxHalf, au1) + e.y ||
        abs(dot(d, u2)) > dot(boxHalf, au2) + e.z)
    {
        return true;
    }

    const float3 u[3] = { u0, u1, u2 };
    const float3 au[3] = { au0, au1, au2 };
    [unroll]
    for (uint j = 0u; j < 3u; j++)
    {
        const uint j1 = (j + 1u) % 3u;
        const uint j2 = (j + 2u) % 3u;

        const float lhsX = abs(d.z * u[j].y - d.y * u[j].z);
        const float rAX = boxHalf.y * au[j].z + boxHalf.z * au[j].y;
        const float rBX = e[j1] * au[j2].x + e[j2] * au[j1].x;
        if (lhsX > rAX + rBX)
        {
            return true;
        }

        const float lhsY = abs(d.x * u[j].z - d.z * u[j].x);
        const float rAY = boxHalf.z * au[j].x + boxHalf.x * au[j].z;
        const float rBY = e[j1] * au[j2].y + e[j2] * au[j1].y;
        if (lhsY > rAY + rBY)
        {
            return true;
        }

        const float lhsZ = abs(d.y * u[j].x - d.x * u[j].y);
        const float rAZ = boxHalf.x * au[j].y + boxHalf.y * au[j].x;
        const float rBZ = e[j1] * au[j2].z + e[j2] * au[j1].z;
        if (lhsZ > rAZ + rBZ)
        {
            return true;
        }
    }

    return false;
}

uint q2PackGridEntry(const float score, const uint candId)
{
    const float clampedScore = min(score, 1.0e30);
    const uint  qScore = clamp(asuint(clampedScore) >> 15u, 1u, 0xFFFEu);
    return (qScore << 16u) | (candId & 0xFFFFu);
}

float q2UnpackGridScore(const uint packed)
{
    return asfloat((packed >> 16u) << 15u);
}

float q2GridReachScoreWindow(const float dist2, const float rawReach, const float influence)
{
    if (!(rawReach > 0.0) || rawReach >= 199.0 || !(influence > 0.0))
    {
        return 1.0;
    }
    const float x2 = saturate(dist2 / max(influence * influence * 1.02, 1.0e-6));
    const float om = saturate(1.0 - x2 * x2);
    return om * om;
}

// The per-cell candidate test and score shared by the fast-list pass and the tail-pool pass, so
// both see exactly the same candidate set and the same packed entries.
bool q2EvalGridCandidate(const uint srcIdx, const float3 center, const float halfCell, const float cellScale,
                         const bool checkDir, const bool checkObb,
                         const uint cellChunkMask[CHUNK_VIS_MASK_WORDS], const bool cellHasChunks,
                         out uint outEntry, out float outScore, out uint outCandId)
{
    outEntry = 0u;
    outScore = 0.0;
    outCandId = 0u;

    const ShLightGridSource source = gridSources[srcIdx];
    const float influence = source.originReach.w + source.radius + 0.8;
    const float3 delta = max(abs(source.originReach.xyz - center) - halfCell, 0.0);
    const float dist2 = dot(delta, delta);
    if (dist2 > influence * influence)
    {
        return false;
    }

    if (cellHasChunks && !q2ChunkMaskIntersectsSource(cellChunkMask, srcIdx))
    {
        return false;
    }

    const float3 cellHalfVec = (float3)halfCell;
    if (checkDir && q2GridDirectionalCull(source, center, cellHalfVec, influence))
    {
        return false;
    }
    if (checkObb && q2GridObbCull(gridObbs[srcIdx], center, cellHalfVec))
    {
        return false;
    }

    const float scale = max(cellScale, max(6.25e-4, source.radius * source.radius));
    const float weight = (source.power > 0.0 ? source.power : 1.0) *
                         q2GridReachScoreWindow(dist2, source.originReach.w, influence);
    const float score = weight / (dist2 + scale);
    if (!(score > 0.0) || !isfinite(score))
    {
        return false;
    }

    outCandId = source.lightIndex & 0xFFFFu;
    outEntry = q2PackGridEntry(score, outCandId);
    outScore = score;
    return true;
}

// Tail pool (Q2_LIGHT_GRID_TAIL_POOL_*, appended to gridIds): instead of one reservoir pick drawn
// with a per-frame seed (which forced a full grid rebuild every frame to stay decorrelated), every
// tail candidate of the cell is stored with its running score prefix, and the readers draw the tail
// light per frame (q2TryReadLightGridTail). A static scene then never rebuilds. Returns the number
// of entries written, 0 when the pool is full (the cell keeps the single seeded reservoir pick).
uint q2WriteGridTailPool(const uint cell, const uint tailCount, const uint heapMin, const float3 center,
                         const float halfCell, const float cellScale,
                         const uint cellChunkMask[CHUNK_VIS_MASK_WORDS], const bool cellHasChunks,
                         out uint outPoolBase, out float outTotal)
{
    outPoolBase = 0u;
    outTotal = 0.0;
    if (tailCount == 0u || tailCount > 3968u ||
        gridIds[uint(Q2_LIGHT_GRID_TAIL_POOL_BASE)] >= uint(Q2_LIGHT_GRID_TAIL_POOL_CAPACITY))
    {
        return 0u;
    }

    uint poolBase = 0u;
    InterlockedAdd(gridIds[uint(Q2_LIGHT_GRID_TAIL_POOL_BASE)], tailCount, poolBase);
    if (poolBase + tailCount > uint(Q2_LIGHT_GRID_TAIL_POOL_CAPACITY))
    {
        return 0u;
    }

    const uint first = uint(Q2_LIGHT_GRID_TAIL_POOL_BASE) + 4u + 2u * poolBase;
    const float3 cellHalfVec = (float3)halfCell;
    uint written = 0u;
    float prefix = 0.0;
    for (uint maskIdx = 0u; maskIdx < uint(LIGHT_GRID_ACTIVE_MASK_WORDS); maskIdx++)
    {
        uint activeMask = s_activeWordMask[maskIdx];
        while (activeMask != 0u)
        {
            const uint wordBit = firstbitlow(activeMask);
            activeMask &= activeMask - 1u;
            const uint wordIdx = (maskIdx << 5u) | wordBit;
            uint bits = s_lightBits[wordIdx];
            const uint dirBits = s_needsDirBits[wordIdx];
            const uint obbBits = s_needsObbBits[wordIdx];
            while (bits != 0u)
            {
                const uint bit = firstbitlow(bits);
                const uint bitMask = 1u << bit;
                bits &= bits - 1u;
                const uint srcIdx = (wordIdx << 5u) | bit;

                const ShLightGridSource source = gridSources[srcIdx];
                const float influence = source.originReach.w + source.radius + 0.8;
                const float3 delta = max(abs(source.originReach.xyz - center) - halfCell, 0.0);
                const float dist2 = dot(delta, delta);
                if (dist2 > influence * influence)
                {
                    continue;
                }
                if (cellHasChunks && !q2ChunkMaskIntersectsSource(cellChunkMask, srcIdx))
                {
                    continue;
                }

                const float scale = max(cellScale, max(6.25e-4, source.radius * source.radius));
                const float weight = (source.power > 0.0 ? source.power : 1.0) *
                                     q2GridReachScoreWindow(dist2, source.originReach.w, influence);
                const float score = weight / (dist2 + scale);
                if (!(score > 0.0) || !isfinite(score))
                {
                    continue;
                }

                const uint candId = source.lightIndex & 0xFFFFu;
                const uint entry = q2PackGridEntry(score, candId);
                // Fast-reject top-K kept entries (and excess entries) before OBB/directional tests.
                if (entry >= heapMin || written >= tailCount)
                {
                    continue;
                }
                if ((dirBits & bitMask) != 0u && q2GridDirectionalCull(source, center, cellHalfVec, influence))
                {
                    continue;
                }
                if ((obbBits & bitMask) != 0u && q2GridObbCull(gridObbs[srcIdx], center, cellHalfVec))
                {
                    continue;
                }

                prefix += score;
                gridIds[first + 2u * written] = candId;
                gridIds[first + 2u * written + 1u] = asuint(prefix);
                written++;
            }
        }
    }

    outPoolBase = poolBase;
    outTotal = prefix;
    return (prefix > 0.0 && isfinite(prefix)) ? written : 0u;
}

uint q2GridHash(uint v)
{
    v ^= v >> 16u;
    v *= 0x7feb352du;
    v ^= v >> 15u;
    v *= 0x846ca68bu;
    v ^= v >> 16u;
    return v;
}

void q2StreamTailCandidate(const uint candIndex, const float candScore, const uint cell,
                           const uint frameSeed, inout uint tailCount, inout float tailWeightSum,
                           inout uint tailSelectedIndex, inout float tailSelectedScore)
{
    if (!(candScore > 0.0) || candIndex >= uint(LIGHT_INDEX_NONE))
    {
        return;
    }

    tailCount++;
    tailWeightSum += candScore;
    const uint h = q2GridHash(cell ^ (tailCount * 0x9e3779b9u) ^ (candIndex * 0x85ebca6bu) ^ frameSeed);
    const float u = float(h >> 8u) * (1.0 / 16777216.0);

    if (tailSelectedIndex == uint(LIGHT_INDEX_NONE) || u * tailWeightSum < candScore)
    {
        tailSelectedIndex = candIndex;
        tailSelectedScore = candScore;
    }
}

// Dispatched as (4, 4, 32): 4x4x4 compact 3D cell cubes across 8 cascades
// (cascade = groupId.z / 4, tileZ = groupId.z % 4, tileX = groupId.x, tileY = groupId.y).
[numthreads(4, 4, 4)]
void main(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID, uint groupIndex : SV_GroupIndex)
{
    const uint cascade = groupId.z >> 2u;
    const uint tileZ   = groupId.z & 3u;
    const uint tileX   = groupId.x;
    const uint tileY   = groupId.y;

    const uint x = (tileX << 2u) + groupThreadId.x;
    const uint y = (tileY << 2u) + groupThreadId.y;
    const uint z = (tileZ << 2u) + groupThreadId.z;

    const uint cellsPerCascade = uint(Q2_LIGHT_GRID_CELLS) / uint(Q2_LIGHT_GRID_CASCADES);
    const uint cell = cascade * cellsPerCascade +
                      (z * uint(Q2_LIGHT_GRID_DIM) + y) * uint(Q2_LIGHT_GRID_DIM) + x;

    if (groupId.x == 0u && groupId.y == 0u && groupId.z == 0u &&
        groupIndex < uint(Q2_LIGHT_GRID_HEADER_WORDS))
    {
        gridOffsets[groupIndex] = gridHeader[groupIndex];
    }

    if (cell >= uint(Q2_LIGHT_GRID_CELLS))
    {
        return;
    }

    const uint offsetBase = uint(Q2_LIGHT_GRID_HEADER_WORDS) + cell;
    const uint base = cell * uint(Q2_LIGHT_GRID_MAX_IDS_PER_CELL);

    gridOffsets[offsetBase] = base;
    if (cell + 1u == uint(Q2_LIGHT_GRID_CELLS))
    {
        gridOffsets[offsetBase + 1u] = base + uint(Q2_LIGHT_GRID_MAX_IDS_PER_CELL);
    }

    ShLightGridTail emptyTail;
    emptyTail.packedIndexAndBeta = uint(LIGHT_INDEX_NONE);
    emptyTail.tailInvProb = 0.0;

    if (gridHeader[0] == 0u)
    {
        gridCounts[cell] = 0u;
        gridTail[cell] = emptyTail;
        return;
    }

    const uint sourceCount = min(gridHeader[34], uint(Q2_LIGHT_GRID_SOURCE_CAPACITY));
    if (sourceCount == 0u)
    {
        gridCounts[cell] = 0u;
        gridTail[cell] = emptyTail;
        return;
    }

    const uint frameSeed = gridHeader[35];
    const uint chunkCount = min(gridHeader[36], uint(VISIBILITY_CHUNK_MAX_COUNT));
    const float cellSize = asfloat(gridHeader[26u + cascade]);
    const float3 origin = float3(
        asfloat(gridHeader[2u + cascade * 3u + 0u]),
        asfloat(gridHeader[2u + cascade * 3u + 1u]),
        asfloat(gridHeader[2u + cascade * 3u + 2u]));
    const float3 center = origin + (float3(x, y, z) + 0.5) * cellSize;
    const float halfCell = cellSize * 0.5;

    // All 64 threads of a workgroup form one compact 4 x 4 x 4 cell brick within one cascade.
    const float3 brickCenter = origin + (float3(tileX, tileY, tileZ) * 4.0 + 2.0) * cellSize;
    const float3 brickHalf = (float3)(2.0 * cellSize);

    const uint activeWords = (sourceCount + 31u) >> 5u;
    for (uint w = groupIndex; w < activeWords; w += 64u)
    {
        s_lightBits[w] = 0u;
        s_needsObbBits[w] = 0u;
        s_needsDirBits[w] = 0u;
    }
    if (groupIndex < uint(LIGHT_GRID_ACTIVE_MASK_WORDS))
    {
        s_activeWordMask[groupIndex] = 0u;
    }
    if (groupIndex < uint(CHUNK_VIS_MASK_WORDS))
    {
        s_brickChunkMask[groupIndex] = 0u;
    }
    if (groupIndex == 0u)
    {
        s_brickHasChunks = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    if (chunkCount > 0u)
    {
        const float3 brickMin = brickCenter - brickHalf - 0.5;
        const float3 brickMax = brickCenter + brickHalf + 0.5;
        for (uint c = groupIndex; c < chunkCount; c += 64u)
        {
            const ShVisibilityChunkAabb cb = gridChunkAabbs[c];
            if (q2AabbOverlapsRange(cb.aabbMinPad.xyz, cb.aabbMaxPad.xyz, brickMin, brickMax))
            {
                InterlockedOr(s_brickChunkMask[c >> 5u], 1u << (c & 31u));
                InterlockedOr(s_brickHasChunks, 1u);
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }

    const uint cascadeBit = 1u << cascade;
    for (uint srcIdx = groupIndex; srcIdx < sourceCount; srcIdx += 64u)
    {
        const ShLightGridSource source = gridSources[srcIdx];
        if ((source.pad & cascadeBit) == 0u || source.lightIndex >= uint(LIGHT_INDEX_NONE))
        {
            continue;
        }

        const float influence = source.originReach.w + source.radius + 0.8;
        const float3 delta = max(abs(source.originReach.xyz - brickCenter) - brickHalf, 0.0);
        if (dot(delta, delta) > influence * influence)
        {
            continue;
        }

        if (s_brickHasChunks != 0u && !q2BrickChunkMaskIntersectsSource(srcIdx))
        {
            continue;
        }

        bool needsDir = false;
        const uint coneByte = source.pad >> 24u;
        if (coneByte != 0u)
        {
            if (q2GridDirectionalCull(source, brickCenter, brickHalf, influence))
            {
                continue;
            }
            if (coneByte > 1u)
            {
                needsDir = true;
            }
            else
            {
                const float3 dir = q2DecodeGridDir(source.pad);
                const float3 toBrick = brickCenter - source.originReach.xyz;
                const float minForward = dot(toBrick, dir) - dot(abs(dir), brickHalf);
                const float planeSlack = 0.06 + 0.02 * influence;
                needsDir = (minForward < -planeSlack);
            }
        }

        bool needsObb = false;
        const ShLightGridObb obb = gridObbs[srcIdx];
        if (obb.centerFlags.w > 0.5)
        {
            if (q2GridObbCull(obb, brickCenter, brickHalf))
            {
                continue;
            }
            const float3 dBrick = brickCenter - obb.centerFlags.xyz;
            const float3 u0 = obb.axisXExtent.xyz;
            const float3 u1 = obb.axisYExtent.xyz;
            const float3 u2 = obb.axisZExtent.xyz;
            const bool insideBrickObb =
                (abs(dot(dBrick, u0)) + dot(brickHalf, abs(u0)) + 1.0e-3 <= obb.axisXExtent.w) &&
                (abs(dot(dBrick, u1)) + dot(brickHalf, abs(u1)) + 1.0e-3 <= obb.axisYExtent.w) &&
                (abs(dot(dBrick, u2)) + dot(brickHalf, abs(u2)) + 1.0e-3 <= obb.axisZExtent.w);
            needsObb = !insideBrickObb;
        }

        const uint wordIdx = srcIdx >> 5u;
        const uint bitMask = 1u << (srcIdx & 31u);
        InterlockedOr(s_lightBits[wordIdx], bitMask);
        InterlockedOr(s_activeWordMask[wordIdx >> 5u], 1u << (wordIdx & 31u));
        if (needsDir)
        {
            InterlockedOr(s_needsDirBits[wordIdx], bitMask);
        }
        if (needsObb)
        {
            InterlockedOr(s_needsObbBits[wordIdx], bitMask);
        }
    }
    GroupMemoryBarrierWithGroupSync();

    uint cellChunkMask[CHUNK_VIS_MASK_WORDS];
    [unroll]
    for (uint w = 0u; w < uint(CHUNK_VIS_MASK_WORDS); w++)
    {
        cellChunkMask[w] = 0u;
    }
    bool cellHasChunks = false;
    if (s_brickHasChunks != 0u)
    {
        const float3 cellMin = center - (float3)(halfCell + 0.25);
        const float3 cellMax = center + (float3)(halfCell + 0.25);
        for (uint w = 0u; w < uint(CHUNK_VIS_MASK_WORDS); w++)
        {
            uint m = s_brickChunkMask[w];
            while (m != 0u)
            {
                const uint b = firstbitlow(m);
                m &= m - 1u;
                const uint c = (w << 5u) | b;
                const ShVisibilityChunkAabb cb = gridChunkAabbs[c];
                if (q2AabbOverlapsRange(cb.aabbMinPad.xyz, cb.aabbMaxPad.xyz, cellMin, cellMax))
                {
                    cellChunkMask[w] |= (1u << b);
                    cellHasChunks = true;
                }
            }
        }
    }

    uint heap[Q2_LIGHT_GRID_MAX_IDS_PER_CELL];
    uint heapCount = 0u;
    uint heapMin = 0u;

    uint  tailCount = 0u;
    float tailWeightSum = 0.0;
    uint  tailSelectedIndex = uint(LIGHT_INDEX_NONE);
    float tailSelectedScore = 0.0;

    const float cellScale = halfCell * halfCell * 0.5;

    for (uint maskIdx = 0u; maskIdx < uint(LIGHT_GRID_ACTIVE_MASK_WORDS); maskIdx++)
    {
        uint activeMask = s_activeWordMask[maskIdx];
        while (activeMask != 0u)
        {
            const uint wordBit = firstbitlow(activeMask);
            activeMask &= activeMask - 1u;
            const uint wordIdx = (maskIdx << 5u) | wordBit;
            uint bits = s_lightBits[wordIdx];
            const uint dirBits = s_needsDirBits[wordIdx];
            const uint obbBits = s_needsObbBits[wordIdx];

            while (bits != 0u)
            {
                const uint bit = firstbitlow(bits);
                const uint bitMask = 1u << bit;
                bits &= bits - 1u;
                const uint srcIdx = (wordIdx << 5u) | bit;
                uint entry;
                float score;
                uint candId;
                if (!q2EvalGridCandidate(srcIdx, center, halfCell, cellScale,
                                         (dirBits & bitMask) != 0u, (obbBits & bitMask) != 0u,
                                         cellChunkMask, cellHasChunks,
                                         entry, score, candId))
                {
                    continue;
                }

                if (heapCount < uint(Q2_LIGHT_GRID_MAX_IDS_PER_CELL))
                {
                    heap[heapCount] = entry;
                    uint idx = heapCount;
                    heapCount++;

                    while (idx > 0u)
                    {
                        const uint parent = (idx - 1u) >> 1u;
                        const uint parentVal = heap[parent];
                        const uint curVal = heap[idx];
                        if (parentVal <= curVal)
                        {
                            break;
                        }
                        heap[parent] = curVal;
                        heap[idx] = parentVal;
                        idx = parent;
                    }
                    if (heapCount == uint(Q2_LIGHT_GRID_MAX_IDS_PER_CELL))
                    {
                        heapMin = heap[0];
                    }
                }
                else if (entry <= heapMin)
                {
                    q2StreamTailCandidate(candId, score, cell, frameSeed, tailCount, tailWeightSum,
                                          tailSelectedIndex, tailSelectedScore);
                }
                else
                {
                    const uint evicted = heapMin;
                    q2StreamTailCandidate(evicted & 0xFFFFu, q2UnpackGridScore(evicted), cell, frameSeed,
                                          tailCount, tailWeightSum, tailSelectedIndex, tailSelectedScore);
                    heap[0] = entry;

                    uint root = 0u;
                    for (;;)
                    {
                        uint child = root * 2u + 1u;
                        if (child >= uint(Q2_LIGHT_GRID_MAX_IDS_PER_CELL))
                        {
                            break;
                        }

                        uint childVal = heap[child];
                        if (child + 1u < uint(Q2_LIGHT_GRID_MAX_IDS_PER_CELL))
                        {
                            const uint rightVal = heap[child + 1u];
                            if (rightVal < childVal)
                            {
                                child++;
                                childVal = rightVal;
                            }
                        }

                        const uint rootVal = heap[root];
                        if (childVal >= rootVal)
                        {
                            break;
                        }

                        heap[root] = childVal;
                        heap[child] = rootVal;
                        root = child;
                    }
                    heapMin = heap[0];
                }
            }
        }
    }

    gridCounts[cell] = heapCount;
    if (heapCount == 0u)
    {
        gridTail[cell] = emptyTail;
        return;
    }

    // Heapsort min-heap into strictly descending order so prefix-limited readers (froxels, glass,
    // smoke, and top-K importance sampling) see the strongest cell lights in slots 0..K-1.
    for (uint sortEnd = heapCount; sortEnd > 1u; sortEnd--)
    {
        const uint heapLimit = sortEnd - 1u;
        const uint minVal = heap[0];
        heap[0] = heap[heapLimit];
        heap[heapLimit] = minVal;

        uint root = 0u;
        for (;;)
        {
            uint child = root * 2u + 1u;
            if (child >= heapLimit)
            {
                break;
            }
            uint childVal = heap[child];
            if (child + 1u < heapLimit)
            {
                const uint rightVal = heap[child + 1u];
                if (rightVal < childVal)
                {
                    child++;
                    childVal = rightVal;
                }
            }
            const uint rootVal = heap[root];
            if (childVal >= rootVal)
            {
                break;
            }
            heap[root] = childVal;
            heap[child] = rootVal;
            root = child;
        }
    }

    float fastMassSum = 0.0;
    for (uint i = 0u; i < heapCount; i++)
    {
        fastMassSum += q2UnpackGridScore(heap[i]);
    }

    const uint cdfBudget = (heapCount > 0u && heapCount <= 16383u) ? (16383u - heapCount) : 0u;
    const float invFastMassSum = (fastMassSum > 1e-12) ? (1.0 / fastMassSum) : 0.0;
    const float invHeapCount = (heapCount > 0u) ? (1.0 / float(heapCount)) : 0.0;
    float accumScore = 0.0;
    uint prevCdf = 0u;

    for (uint i = 0u; i < heapCount; i++)
    {
        const uint packed = heap[i];
        const float score = q2UnpackGridScore(packed);
        accumScore += score;

        const float scoreFrac = clamp(accumScore * invFastMassSum, 0.0, 1.0);
        const float unifFrac = float(i + 1u) * invHeapCount;
        const float mixFrac = 0.75 * scoreFrac + 0.25 * unifFrac;

        uint cdfVal = (i + 1u) + uint(mixFrac * float(cdfBudget) + 0.5);
        const uint maxCdf = 16383u - (heapCount - 1u - i);
        cdfVal = clamp(cdfVal, prevCdf + 1u, maxCdf);
        if (i + 1u == heapCount)
        {
            cdfVal = 16383u;
        }
        prevCdf = cdfVal;
        gridIds[base + i] = (packed & 0xFFFFu) | ((cdfVal & 0x3FFFu) << 16u);
    }

    if (tailSelectedIndex < uint(LIGHT_INDEX_NONE) && tailWeightSum > 0.0 && tailSelectedScore > 0.0)
    {
        const float rawBeta = tailWeightSum / max(fastMassSum + tailWeightSum, 1e-12);
        const float beta = clamp(rawBeta, 0.05, 0.50);
        const uint qBeta = uint(clamp(beta, 0.0, 1.0) * 65535.0 + 0.5) & 0xFFFFu;

        ShLightGridTail tail;
        tail.packedIndexAndBeta = (tailSelectedIndex & 0xFFFFu) | (qBeta << 16u);
        tail.tailInvProb = tailWeightSum / tailSelectedScore;

        // heap is sorted descending: its last kept entry is the smallest one.
        uint poolBase;
        float poolTotal;
        const uint poolCount = q2WriteGridTailPool(cell, tailCount, heap[heapCount - 1u], center,
                                                   halfCell, cellScale, cellChunkMask, cellHasChunks,
                                                   poolBase, poolTotal);
        if (poolCount > 0u)
        {
            const float poolBeta = clamp(poolTotal / max(fastMassSum + poolTotal, 1e-12), 0.05, 0.50);
            const uint qPoolBeta = uint(poolBeta * 65535.0 + 0.5) & 0xFFFFu;
            tail.packedIndexAndBeta = uint(Q2_LIGHT_GRID_TAIL_POOL_SENTINEL) | (qPoolBeta << 16u);
            // Bit 30 = 1, bit 31 = 0, top 7 bits of (poolCount - 1) <= 0xF7F -> exponent in [128, 251],
            // always a finite normal positive IEEE-754 float (never subnormal/Inf/NaN).
            tail.tailInvProb = asfloat(0x40000000u | (poolBase & 0x3FFFFu) | (((poolCount - 1u) & 0xFFFu) << 18u));
        }
        gridTail[cell] = tail;
    }
    else
    {
        gridTail[cell] = emptyTail;
    }
}
