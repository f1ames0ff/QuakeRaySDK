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

#ifndef Q2_LIGHT_GRID_HLSLI_
#define Q2_LIGHT_GRID_HLSLI_

#define Q2_LIGHT_GRID_ID_INDEX_MASK 0xFFFFu
#define Q2_LIGHT_GRID_ID_TYPE_SHIFT 30u
#define Q2_LIGHT_GRID_ID_TYPE_MASK 3u
#define Q2_LIGHT_GRID_ID_TYPE_LIGHT 0u

int q2GetLightGridCell(const float3 p)
{
    if (q2LightGridOffsets[0] == 0u)
    {
        return -1;
    }

    const uint cascades = min(q2LightGridOffsets[1], uint(Q2_LIGHT_GRID_CASCADES));

    for (uint cascade = 0u; cascade < cascades; cascade++)
    {
        const float3 origin = float3(
            asfloat(q2LightGridOffsets[2u + cascade * 3u + 0u]),
            asfloat(q2LightGridOffsets[2u + cascade * 3u + 1u]),
            asfloat(q2LightGridOffsets[2u + cascade * 3u + 2u]));
        const float cell = asfloat(q2LightGridOffsets[2u + uint(Q2_LIGHT_GRID_CASCADES) * 3u + cascade]);

        if (!(cell > 0.0))
        {
            continue;
        }

        const float3 local = (p - origin) / cell;

        if (!(local.x >= 0.0 && local.y >= 0.0 && local.z >= 0.0 &&
              local.x < float(Q2_LIGHT_GRID_DIM) && local.y < float(Q2_LIGHT_GRID_DIM) &&
              local.z < float(Q2_LIGHT_GRID_DIM)))
        {
            continue;
        }

        const uint x = uint(local.x);
        const uint y = uint(local.y);
        const uint z = uint(local.z);
        const uint cellsPerCascade = uint(Q2_LIGHT_GRID_DIM) * uint(Q2_LIGHT_GRID_DIM) * uint(Q2_LIGHT_GRID_DIM);

        return int(cascade * cellsPerCascade + (z * uint(Q2_LIGHT_GRID_DIM) + y) * uint(Q2_LIGHT_GRID_DIM) + x);
    }

    return -1;
}

uint q2GetLightGridCount(const int gridCell)
{
    if (gridCell < 0 || gridCell >= int(Q2_LIGHT_GRID_CELLS))
    {
        return 0u;
    }

    return min(q2LightGridCounts[uint(gridCell)], uint(Q2_LIGHT_GRID_MAX_IDS_PER_CELL));
}

uint q2GetLightGridLight(const int gridCell, const uint slot)
{
    const uint count = q2GetLightGridCount(gridCell);

    if (slot >= count)
    {
        return 0xFFFFFFFFu;
    }

    const uint cell = uint(gridCell);
    const uint base = q2LightGridOffsets[uint(Q2_LIGHT_GRID_HEADER_WORDS) + cell];
    const uint id = q2LightGridIds[base + slot];

    if (((id >> Q2_LIGHT_GRID_ID_TYPE_SHIFT) & Q2_LIGHT_GRID_ID_TYPE_MASK) != Q2_LIGHT_GRID_ID_TYPE_LIGHT)
    {
        return 0xFFFFFFFFu;
    }

    return id & Q2_LIGHT_GRID_ID_INDEX_MASK;
}

uint q2LightGridTailHash(uint v)
{
    v ^= v >> 16u;
    v *= 0x7feb352du;
    v ^= v >> 15u;
    v *= 0x846ca68bu;
    v ^= v >> 16u;
    return v;
}

bool q2HasLightGridTail(const uint cell)
{
    const ShLightGridTail tail = q2LightGridTail[cell];
    const uint li = tail.packedIndexAndBeta & 0xFFFFu;
    const float beta = float(tail.packedIndexAndBeta >> 16u) * (1.0 / 65535.0);
    if (!(beta > 0.0))
    {
        return false;
    }

    if (li == uint(Q2_LIGHT_GRID_TAIL_POOL_SENTINEL))
    {
        const uint encoded = asuint(tail.tailInvProb);
        if ((encoded & 0xC0000000u) != 0x40000000u)
        {
            return false;
        }

        const uint poolBase = encoded & 0x3FFFFu;
        const uint count = ((encoded >> 18u) & 0xFFFu) + 1u;
        return count <= 3968u && poolBase + count <= uint(Q2_LIGHT_GRID_TAIL_POOL_CAPACITY);
    }

    return li < uint(LIGHT_INDEX_NONE) && tail.tailInvProb > 0.0;
}

// Tail-pool cell (CmBuildLightGrid q2WriteGridTailPool): draws one tail light from the stored
// score prefix sums using caller-provided random `uTail` in [0, 1). Because `uTail` varies per
// pixel and per candidate, adjacent pixels in a >64-light cell decorrelate cleanly instead of
// switching in frame-wide voxel lockstep.
bool q2ReadLightGridTailPoolWithU(const uint cell, const uint encoded, const float uTail,
                                  out uint outLightIndex, out float outTailInvProb)
{
    outLightIndex = uint(LIGHT_INDEX_NONE);
    outTailInvProb = 0.0;

    if ((encoded & 0xC0000000u) != 0x40000000u)
    {
        return false;
    }

    const uint poolBase = encoded & 0x3FFFFu;
    const uint count = ((encoded >> 18u) & 0xFFFu) + 1u;
    if (count > 3968u || poolBase + count > uint(Q2_LIGHT_GRID_TAIL_POOL_CAPACITY))
    {
        return false;
    }

    const uint first = uint(Q2_LIGHT_GRID_TAIL_POOL_BASE) + 4u + 2u * poolBase;
    const float total = asfloat(q2LightGridIds[first + 2u * (count - 1u) + 1u]);
    if (!(total > 0.0) || !isfinite(total))
    {
        return false;
    }

    const float target = clamp(uTail, 0.0, 0.999999) * total;

    uint lo = 0u;
    uint hi = count - 1u;
    while (lo < hi)
    {
        const uint mid = (lo + hi) >> 1u;
        if (asfloat(q2LightGridIds[first + 2u * mid + 1u]) > target)
        {
            hi = mid;
        }
        else
        {
            lo = mid + 1u;
        }
    }

    const float prefixHi = asfloat(q2LightGridIds[first + 2u * lo + 1u]);
    const float prefixLo = (lo > 0u) ? asfloat(q2LightGridIds[first + 2u * (lo - 1u) + 1u]) : 0.0;
    const float score = prefixHi - prefixLo;
    const uint li = q2LightGridIds[first + 2u * lo] & 0xFFFFu;
    if (!(score > 0.0) || li >= uint(LIGHT_INDEX_NONE))
    {
        return false;
    }

    outLightIndex = li;
    outTailInvProb = total / score;
    return true;
}

bool q2ReadLightGridTailPool(const uint cell, const uint encoded, out uint outLightIndex, out float outTailInvProb)
{
    const uint h = q2LightGridTailHash(cell ^ (globalUniform.frameId * 0x9e3779b9u) ^ 0x6a09e667u);
    const float uHash = float(h >> 8u) * (1.0 / 16777216.0);
    return q2ReadLightGridTailPoolWithU(cell, encoded, uHash, outLightIndex, outTailInvProb);
}

bool q2TryReadLightGridTailWithU(const uint cell, const float uTail,
                                 out uint outLightIndex, out float outBeta, out float outTailInvProb)
{
    const ShLightGridTail tail = q2LightGridTail[cell];
    const uint li = tail.packedIndexAndBeta & 0xFFFFu;
    const float beta = float(tail.packedIndexAndBeta >> 16u) * (1.0 / 65535.0);

    if (li == uint(Q2_LIGHT_GRID_TAIL_POOL_SENTINEL) && beta > 0.0 &&
        q2ReadLightGridTailPoolWithU(cell, asuint(tail.tailInvProb), uTail, outLightIndex, outTailInvProb))
    {
        outBeta = beta;
        return true;
    }

    if (li >= uint(LIGHT_INDEX_NONE) || !(beta > 0.0) || !(tail.tailInvProb > 0.0))
    {
        outLightIndex = uint(LIGHT_INDEX_NONE);
        outBeta = 0.0;
        outTailInvProb = 0.0;
        return false;
    }

    outLightIndex = li;
    outBeta = beta;
    outTailInvProb = tail.tailInvProb;
    return true;
}

bool q2TryReadLightGridTail(const uint cell, out uint outLightIndex, out float outBeta, out float outTailInvProb)
{
    const uint h = q2LightGridTailHash(cell ^ (globalUniform.frameId * 0x9e3779b9u) ^ 0x6a09e667u);
    const float uHash = float(h >> 8u) * (1.0 / 16777216.0);
    return q2TryReadLightGridTailWithU(cell, uHash, outLightIndex, outBeta, outTailInvProb);
}

bool q2IsLightGridCellPopulated(const int gridCell)
{
    if (gridCell < 0 || gridCell >= int(Q2_LIGHT_GRID_CELLS))
    {
        return false;
    }

    if (q2GetLightGridCount(gridCell) > 0u)
    {
        return true;
    }

    return q2HasLightGridTail(uint(gridCell));
}

void q2LightGridTangentBasis(const float3 nRaw, out float3 b1, out float3 b2)
{
    const float nLenSq = dot(nRaw, nRaw);
    const float3 n = (nLenSq > 1e-12) ? (nRaw * rsqrt(nLenSq)) : float3(0.0, 0.0, 1.0);
    if (n.z < 0.0)
    {
        const float a = 1.0 / (1.0 - n.z);
        const float b = n.x * n.y * a;
        b1 = float3(1.0 - n.x * n.x * a, -b, n.x);
        b2 = float3(b, n.y * n.y * a - 1.0, -n.y);
    }
    else
    {
        const float a = 1.0 / (1.0 + n.z);
        const float b = -n.x * n.y * a;
        b1 = float3(1.0 - n.x * n.x * a, b, -n.x);
        b2 = float3(b, 1.0 - n.y * n.y * a, -n.y);
    }
}

int q2GetLightGridCellForPixel(const float3 p, const float3 normalGeom, const int2 pix, const uint frameId)
{
    if (q2LightGridOffsets[0] == 0u)
    {
        return -1;
    }

    float3 b1;
    float3 b2;
    q2LightGridTangentBasis(normalGeom, b1, b2);

    const uint hx = q2LightGridTailHash(
        uint(pix.x) ^ (uint(pix.y) * 0x27d4eb2du) ^ (frameId * 0x9e3779b9u) ^ 0x517cc1b7u);
    const uint hy = q2LightGridTailHash(hx ^ 0xb5297a4du);
    const float2 u2 = float2(
        float(hx >> 8u) * (1.0 / 16777216.0) - 0.5,
        float(hy >> 8u) * (1.0 / 16777216.0) - 0.5);
    const float viewDepth = length(p - globalUniform.cameraPosition.xyz);

    const uint cascades = min(q2LightGridOffsets[1], uint(Q2_LIGHT_GRID_CASCADES));
    const uint cellsPerCascade =
        uint(Q2_LIGHT_GRID_DIM) * uint(Q2_LIGHT_GRID_DIM) * uint(Q2_LIGHT_GRID_DIM);
    int jitteredCell = -1;

    for (uint cascade = 0u; cascade < cascades; cascade++)
    {
        const float3 origin = float3(
            asfloat(q2LightGridOffsets[2u + cascade * 3u + 0u]),
            asfloat(q2LightGridOffsets[2u + cascade * 3u + 1u]),
            asfloat(q2LightGridOffsets[2u + cascade * 3u + 2u]));
        const float cell =
            asfloat(q2LightGridOffsets[2u + uint(Q2_LIGHT_GRID_CASCADES) * 3u + cascade]);
        if (!(cell > 0.0))
        {
            continue;
        }

        const float span = min(0.5 * cell, 0.5 * viewDepth);
        const float3 pShift = p + (b1 * u2.x + b2 * u2.y) * span;
        const float3 local = (pShift - origin) / cell;
        if (!(local.x >= 0.0 && local.y >= 0.0 && local.z >= 0.0 &&
              local.x < float(Q2_LIGHT_GRID_DIM) && local.y < float(Q2_LIGHT_GRID_DIM) &&
              local.z < float(Q2_LIGHT_GRID_DIM)))
        {
            continue;
        }

        const uint x = uint(local.x);
        const uint y = uint(local.y);
        const uint z = uint(local.z);
        jitteredCell = int(cascade * cellsPerCascade +
                           (z * uint(Q2_LIGHT_GRID_DIM) + y) * uint(Q2_LIGHT_GRID_DIM) + x);
        break;
    }

    if (jitteredCell >= 0 && q2IsLightGridCellPopulated(jitteredCell))
    {
        return jitteredCell;
    }

    return q2GetLightGridCell(p);
}

#endif
