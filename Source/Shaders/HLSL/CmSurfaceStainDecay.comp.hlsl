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

#include "Utils.hlsli"
#include "SurfaceStains.hlsli"

struct SurfaceStainUpdateParams_BT
{
    uint  cpuEventCount;
    uint  decayCursor;
    uint  decayTileCount;
    float simTime;
    float wetDecayRate;
    float heatDecayRate;
    float minDecayStepSec;
    float minHeatDecayStepSec;
};

[[vk::binding(0, 0)]] ConstantBuffer<SurfaceStainUpdateParams_BT> updateParams;
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> stainCounters;
[[vk::binding(2, 0)]] RWStructuredBuffer<ShStainTileMeta> tileMeta;
[[vk::binding(3, 0)]] RWStructuredBuffer<uint> pendingFreeList;
[[vk::binding(4, 0)]] Texture2DArray<float4> stainAlbedoMip0;
[[vk::binding(5, 0), vk::image_format("rg8")]] RWTexture2DArray<float2> stainSurfaceMip0;
[[vk::binding(6, 0), vk::image_format("rg8")]] RWTexture2DArray<float2> stainSurfaceMip1;
[[vk::binding(7, 0), vk::image_format("rg8")]] RWTexture2DArray<float2> stainSurfaceMip2;

groupshared uint gsAnyNonZero;
groupshared uint gsAnyWet;
groupshared uint gsAnyHeat;

[numthreads(16, 16, 1)]
void main(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    if (groupId.x >= updateParams.decayTileCount)
    {
        return;
    }

    const uint tileIndex = (updateParams.decayCursor + groupId.x) % SURFACE_STAIN_MAX_TILES;
    const ShStainTileMeta meta = tileMeta[tileIndex];

    const uint reqFlags = SURFACE_STAIN_TILE_FLAG_ACTIVE | SURFACE_STAIN_TILE_FLAG_HAS_DYNAMIC;
    if ((meta.flags & reqFlags) != reqFlags ||
        (meta.flags & SURFACE_STAIN_TILE_FLAG_PENDING_FREE) != 0u)
    {
        return;
    }

    const bool hasWet  = (meta.flags & SURFACE_STAIN_TILE_FLAG_HAS_WET) != 0u;
    const bool hasHeat = (meta.flags & SURFACE_STAIN_TILE_FLAG_HAS_HEAT) != 0u;

    const float wetDt  = max(updateParams.simTime - meta.lastDecayTime, 0.0);
    const float heatDt = max(updateParams.simTime - meta.lastHeatDecayTime, 0.0);

    const float wetRate  = max(updateParams.wetDecayRate, 0.0);
    const float heatRate = max(updateParams.heatDecayRate, 0.0);

    const float minWetStep = max(max(updateParams.minDecayStepSec, 1e-4),
                                 (wetRate > 1e-5) ? (0.005 / wetRate) : 1e6);
    const float minHeatStep = max(max(updateParams.minHeatDecayStepSec, 1e-4),
                                  (heatRate > 1e-5) ? (0.005 / heatRate) : 1e6);

    const bool doWet  = hasWet && wetRate > 0.0 && wetDt >= minWetStep;
    const bool doHeat = hasHeat && heatRate > 0.0 && heatDt >= minHeatStep;
    if (!doWet && !doHeat)
    {
        return;
    }

    const uint lx = groupThreadId.x;
    const uint ly = groupThreadId.y;
    if (lx == 0u && ly == 0u)
    {
        gsAnyNonZero = 0u;
        gsAnyWet     = 0u;
        gsAnyHeat    = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    const float wetDrop  = doWet ? (wetDt * wetRate) : 0.0;
    const float heatDrop = doHeat ? (heatDt * heatRate) : 0.0;

    uint localNonZero = 0u;
    uint localWet     = 0u;
    uint localHeat    = 0u;
    float2 mip2Sum = (float2)0.0;

    [unroll]
    for (uint dy = 0u; dy < 2u; dy++)
    {
        [unroll]
        for (uint dx = 0u; dx < 2u; dx++)
        {
            const uint m1x = lx * 2u + dx;
            const uint m1y = ly * 2u + dy;
            float2 mip1Sum = (float2)0.0;

            [unroll]
            for (uint sy = 0u; sy < 2u; sy++)
            {
                [unroll]
                for (uint sx = 0u; sx < 2u; sx++)
                {
                    const uint m0x = m1x * 2u + sx;
                    const uint m0y = m1y * 2u + sy;

                    float2 s = stainSurfaceMip0[uint3(m0x, m0y, tileIndex)];
                    if (doWet)
                    {
                        s.x = max(0.0, s.x - wetDrop);
                        if (s.x < 0.002)
                        {
                            s.x = 0.0;
                        }
                    }
                    if (doHeat)
                    {
                        s.y = max(0.0, s.y - heatDrop);
                        if (s.y < 0.002)
                        {
                            s.y = 0.0;
                        }
                    }
                    stainSurfaceMip0[uint3(m0x, m0y, tileIndex)] = s;

                    const float pigmentA = stainAlbedoMip0.Load(int4(int(m0x), int(m0y), int(tileIndex), 0)).a;
                    if (s.x > 0.002)
                    {
                        localWet = 1u;
                        localNonZero = 1u;
                    }
                    if (s.y > 0.002)
                    {
                        localHeat = 1u;
                        localNonZero = 1u;
                    }
                    if (pigmentA > 0.002)
                    {
                        localNonZero = 1u;
                    }

                    mip1Sum += s;
                }
            }

            const float2 mip1Avg = mip1Sum * 0.25;
            stainSurfaceMip1[uint3(m1x, m1y, tileIndex)] = mip1Avg;
            mip2Sum += mip1Avg;
        }
    }

    stainSurfaceMip2[uint3(lx, ly, tileIndex)] = mip2Sum * 0.25;

    if (localNonZero != 0u)
    {
        InterlockedOr(gsAnyNonZero, 1u);
    }
    if (localWet != 0u)
    {
        InterlockedOr(gsAnyWet, 1u);
    }
    if (localHeat != 0u)
    {
        InterlockedOr(gsAnyHeat, 1u);
    }
    GroupMemoryBarrierWithGroupSync();

    if (lx == 0u && ly == 0u)
    {
        if (doWet)
        {
            tileMeta[tileIndex].lastDecayTime = updateParams.simTime;
        }
        if (doHeat)
        {
            tileMeta[tileIndex].lastHeatDecayTime = updateParams.simTime;
        }

        uint newFlags = tileMeta[tileIndex].flags;
        if (gsAnyWet == 0u)
        {
            newFlags &= ~SURFACE_STAIN_TILE_FLAG_HAS_WET;
        }
        if (gsAnyHeat == 0u)
        {
            newFlags &= ~SURFACE_STAIN_TILE_FLAG_HAS_HEAT;
        }
        if (gsAnyWet == 0u && gsAnyHeat == 0u)
        {
            newFlags &= ~SURFACE_STAIN_TILE_FLAG_HAS_DYNAMIC;
        }
        if (gsAnyNonZero == 0u)
        {
            newFlags |= SURFACE_STAIN_TILE_FLAG_PENDING_FREE;
            uint freeIdx = 0u;
            InterlockedAdd(stainCounters[SURFACE_STAIN_CNT_PENDING_FREE], 1u, freeIdx);
            if (freeIdx < SURFACE_STAIN_MAX_TILES)
            {
                pendingFreeList[freeIdx] = tileIndex;
            }
        }
        tileMeta[tileIndex].flags = newFlags;
    }
}
