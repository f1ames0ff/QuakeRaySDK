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

#define GRID_ID_INVALID 0xFFFFFFFFu
#define LIGHT_GRID_TILE_SIZE 256u

groupshared uint s_tileCount;
groupshared uint s_tileIndices[LIGHT_GRID_TILE_SIZE];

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

[numthreads(64, 1, 1)]
void main(uint3 dispatchThreadId : SV_DispatchThreadID, uint3 groupThreadId : SV_GroupThreadID)
{
    const uint cell = dispatchThreadId.x;

    if (cell < uint(Q2_LIGHT_GRID_HEADER_WORDS))
    {
        gridOffsets[cell] = gridHeader[cell];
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

    gridCounts[cell] = 0u;

    ShLightGridTail emptyTail;
    emptyTail.packedIndexAndBeta = uint(LIGHT_INDEX_NONE);
    emptyTail.tailInvProb = 0.0;
    gridTail[cell] = emptyTail;

    if (gridHeader[0] == 0u)
    {
        return;
    }

    const uint sourceCount = min(gridHeader[34], uint(Q2_LIGHT_GRID_SOURCE_CAPACITY));
    if (sourceCount == 0u)
    {
        return;
    }

    const uint frameSeed = gridHeader[35];
    const uint cellsPerCascade = uint(Q2_LIGHT_GRID_CELLS) / uint(Q2_LIGHT_GRID_CASCADES);
    const uint groupBaseCell = cell & ~63u;
    const uint cascade = cell / cellsPerCascade;
    const uint local = cell % cellsPerCascade;
    const uint x = local & 15u;
    const uint y = (local >> 4u) & 15u;
    const uint z = local >> 8u;

    const float cellSize = asfloat(gridHeader[26u + cascade]);
    const float3 origin = float3(
        asfloat(gridHeader[2u + cascade * 3u + 0u]),
        asfloat(gridHeader[2u + cascade * 3u + 1u]),
        asfloat(gridHeader[2u + cascade * 3u + 2u]));
    const float3 center = origin + (float3(x, y, z) + 0.5) * cellSize;
    const float halfCell = cellSize * 0.5;

    // All 64 threads of a workgroup form one 16 x 4 x 1 cell brick within one cascade.
    const uint groupLocalBase = groupBaseCell % cellsPerCascade;
    const uint yBase = (groupLocalBase >> 4u) & 12u;
    const float3 brickCenter = origin + float3(8.0, float(yBase) + 2.0, float(z) + 0.5) * cellSize;
    const float3 brickHalf = float3(8.0, 2.0, 0.5) * cellSize;

    uint bestPacked[Q2_LIGHT_GRID_MAX_IDS_PER_CELL];
    uint heapCount = 0u;

    uint  tailCount = 0u;
    float tailWeightSum = 0.0;
    uint  tailSelectedIndex = uint(LIGHT_INDEX_NONE);
    float tailSelectedScore = 0.0;

    for (uint tileBase = 0u; tileBase < sourceCount; tileBase += LIGHT_GRID_TILE_SIZE)
    {
        if (groupThreadId.x == 0u)
        {
            s_tileCount = 0u;
        }
        GroupMemoryBarrierWithGroupSync();

        const uint tileEnd = min(sourceCount, tileBase + LIGHT_GRID_TILE_SIZE);
        for (uint srcIdx = tileBase + groupThreadId.x; srcIdx < tileEnd; srcIdx += 64u)
        {
            const ShLightGridSource source = gridSources[srcIdx];
            if (source.lightIndex >= uint(LIGHT_INDEX_NONE))
            {
                continue;
            }

            const float influence = source.originReach.w + source.radius + 0.8;
            const float3 delta = max(abs(source.originReach.xyz - brickCenter) - brickHalf, 0.0);
            if (dot(delta, delta) <= influence * influence)
            {
                uint slot;
                InterlockedAdd(s_tileCount, 1u, slot);
                s_tileIndices[slot] = srcIdx;
            }
        }
        GroupMemoryBarrierWithGroupSync();

        const uint tileCount = s_tileCount;
        for (uint tileItem = 0u; tileItem < tileCount; tileItem++)
        {
            const ShLightGridSource source = gridSources[s_tileIndices[tileItem]];
            const float influence = source.originReach.w + source.radius + 0.8;
            const float3 delta = max(abs(source.originReach.xyz - center) - halfCell, 0.0);
            const float dist2 = dot(delta, delta);
            if (dist2 > influence * influence)
            {
                continue;
            }

            const float cellScale = halfCell * halfCell * 0.5;
            const float scale = max(cellScale, max(6.25e-4, source.radius * source.radius));
            const float weight = source.power > 0.0 ? source.power : 1.0;
            const float score = weight / (dist2 + scale);
            if (!(score > 0.0) || isinf(score))
            {
                continue;
            }

            const uint candId = source.lightIndex & 0xFFFFu;
            const uint entry = q2PackGridEntry(score, candId);

            if (heapCount < uint(Q2_LIGHT_GRID_MAX_IDS_PER_CELL))
            {
                bestPacked[heapCount] = entry;
                uint idx = heapCount;
                heapCount++;

                while (idx > 0u)
                {
                    const uint parent = (idx - 1u) >> 1u;
                    if (bestPacked[parent] <= bestPacked[idx])
                    {
                        break;
                    }
                    const uint swapVal = bestPacked[parent];
                    bestPacked[parent] = bestPacked[idx];
                    bestPacked[idx] = swapVal;
                    idx = parent;
                }
            }
            else if (entry <= bestPacked[0])
            {
                q2StreamTailCandidate(candId, score, cell, frameSeed, tailCount, tailWeightSum,
                                      tailSelectedIndex, tailSelectedScore);
            }
            else
            {
                const uint evicted = bestPacked[0];
                q2StreamTailCandidate(evicted & 0xFFFFu, q2UnpackGridScore(evicted), cell, frameSeed,
                                      tailCount, tailWeightSum, tailSelectedIndex, tailSelectedScore);
                bestPacked[0] = entry;

                uint root = 0u;
                for (;;)
                {
                    uint child = root * 2u + 1u;
                    if (child >= uint(Q2_LIGHT_GRID_MAX_IDS_PER_CELL))
                    {
                        break;
                    }

                    if (child + 1u < uint(Q2_LIGHT_GRID_MAX_IDS_PER_CELL) && bestPacked[child + 1u] < bestPacked[child])
                    {
                        child++;
                    }

                    if (bestPacked[child] >= bestPacked[root])
                    {
                        break;
                    }

                    const uint swapVal = bestPacked[root];
                    bestPacked[root] = bestPacked[child];
                    bestPacked[child] = swapVal;
                    root = child;
                }
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }

    // Heapsort min-heap into strictly descending order so prefix-limited readers (froxels, glass,
    // smoke, and top-K importance sampling) see the strongest cell lights in slots 0..K-1.
    for (uint sortEnd = heapCount; sortEnd > 1u; sortEnd--)
    {
        const uint minVal = bestPacked[0];
        bestPacked[0] = bestPacked[sortEnd - 1u];
        bestPacked[sortEnd - 1u] = minVal;

        const uint heapLimit = sortEnd - 1u;
        uint root = 0u;
        for (;;)
        {
            uint child = root * 2u + 1u;
            if (child >= heapLimit)
            {
                break;
            }
            if (child + 1u < heapLimit && bestPacked[child + 1u] < bestPacked[child])
            {
                child++;
            }
            if (bestPacked[child] >= bestPacked[root])
            {
                break;
            }
            const uint swapVal = bestPacked[root];
            bestPacked[root] = bestPacked[child];
            bestPacked[child] = swapVal;
            root = child;
        }
    }

    float fastMassSum = 0.0;
    for (uint i = 0u; i < heapCount; i++)
    {
        fastMassSum += q2UnpackGridScore(bestPacked[i]);
    }

    const uint cdfBudget = (heapCount > 0u && heapCount <= 16383u) ? (16383u - heapCount) : 0u;
    const float invFastMassSum = (fastMassSum > 1e-12) ? (1.0 / fastMassSum) : 0.0;
    const float invHeapCount = (heapCount > 0u) ? (1.0 / float(heapCount)) : 0.0;
    float accumScore = 0.0;
    uint prevCdf = 0u;

    for (uint i = 0u; i < heapCount; i++)
    {
        const uint packed = bestPacked[i];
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

    for (uint i = heapCount; i < uint(Q2_LIGHT_GRID_MAX_IDS_PER_CELL); i++)
    {
        gridIds[base + i] = GRID_ID_INVALID;
    }

    gridCounts[cell] = heapCount;

    if (tailSelectedIndex < uint(LIGHT_INDEX_NONE) && tailWeightSum > 0.0 && tailSelectedScore > 0.0)
    {
        const float rawBeta = tailWeightSum / max(fastMassSum + tailWeightSum, 1e-12);
        const float beta = clamp(rawBeta, 0.05, 0.50);
        const uint qBeta = uint(clamp(beta, 0.0, 1.0) * 65535.0 + 0.5) & 0xFFFFu;

        ShLightGridTail tail;
        tail.packedIndexAndBeta = (tailSelectedIndex & 0xFFFFu) | (qBeta << 16u);
        tail.tailInvProb = tailWeightSum / tailSelectedScore;
        gridTail[cell] = tail;
    }
}
