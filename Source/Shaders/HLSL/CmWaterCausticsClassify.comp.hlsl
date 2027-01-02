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
// Zero-RayQuery pre-classifier for water caustics: emits only half-res 8x8 tiles near visible
// liquid pools to the indirect trace queue, clears stale half-res texels when a tile becomes
// inactive, and enqueues affected full-res upsample tiles (deduplicated via frameTag).

#define DESC_SET_CAUSTICS_CLASSIFY 0

#include "ShaderCommonHLSLFunc.hlsli"
#include "WaterCaustics.hlsli"

[[vk::binding(0, DESC_SET_CAUSTICS_CLASSIFY)]] ConstantBuffer<WaterCausticsParams_BT> causticsParams;
[[vk::binding(1, DESC_SET_CAUSTICS_CLASSIFY)]] StructuredBuffer<ShWaterCausticsPool>  causticsPools;
[[vk::binding(2, DESC_SET_CAUSTICS_CLASSIFY)]] Texture2D<float4>                      g_causticsSurfacePosition;
[[vk::binding(3, DESC_SET_CAUSTICS_CLASSIFY)]] Texture2D<uint4>                       g_causticsNormalGeometry;
[[vk::binding(4, DESC_SET_CAUSTICS_CLASSIFY)]] Texture2D<uint4>                       g_causticsIsSky;
[[vk::binding(5, DESC_SET_CAUSTICS_CLASSIFY)]] Texture2D<float4>                      g_causticsThroughput;
[[vk::binding(6, DESC_SET_CAUSTICS_CLASSIFY)]] Texture2D<uint>                        g_causticsTileMaskPrev;
[[vk::binding(7, DESC_SET_CAUSTICS_CLASSIFY), vk::image_format("rgba16f")]]
RWTexture2D<float4> g_outWaterCaustics;
[[vk::binding(8, DESC_SET_CAUSTICS_CLASSIFY), vk::image_format("r8ui")]]
RWTexture2D<uint> g_outCausticsTileMask;
[[vk::binding(9, DESC_SET_CAUSTICS_CLASSIFY)]] RWStructuredBuffer<uint>               g_causticsActiveTiles;
[[vk::binding(10, DESC_SET_CAUSTICS_CLASSIFY)]] RWStructuredBuffer<uint>              g_causticsTraceArgs;
[[vk::binding(11, DESC_SET_CAUSTICS_CLASSIFY)]] RWStructuredBuffer<uint>              g_causticsUpsampleTiles;
[[vk::binding(12, DESC_SET_CAUSTICS_CLASSIFY)]] RWStructuredBuffer<uint>              g_causticsUpsampleArgs;
[[vk::binding(13, DESC_SET_CAUSTICS_CLASSIFY)]] RWStructuredBuffer<uint>              g_causticsUpsampleSeen;

groupshared uint s_tileActive;
groupshared uint s_tilePrevNonZero;

void causticsEnqueueUpsampleTilesForHalfTile(const uint tileX,
                                             const uint tileY,
                                             const uint halfSep,
                                             const uint fullW,
                                             const uint fullH,
                                             const uint halfH,
                                             const uint frameTag)
{
    if (fullW == 0u || fullH == 0u || halfSep == 0u)
    {
        return;
    }

    const uint tileStartHx = tileX * 8u;
    const uint tileEndHx = min(tileStartHx + 7u, max(halfSep * 2u, 1u) - 1u);
    const int tapStep = clamp(int(round(float(halfH) / 300.0)), 1, 3);
    const uint haloX = uint(tapStep) * 4u + 4u;
    const uint haloY = uint(tapStep) * 2u + 2u;

    const uint fullTilesX = (fullW + 7u) >> 3u;
    const uint fullTilesY = (fullH + 7u) >> 3u;

    const uint py0 = tileY * 16u;
    const uint py1 = min(py0 + 15u, fullH - 1u);
    const uint minPy = (py0 > haloY) ? (py0 - haloY) : 0u;
    const uint maxPy = min(py1 + haloY, fullH - 1u);
    const uint fy0 = minPy >> 3u;
    const uint fy1 = min(maxPy >> 3u, fullTilesY - 1u);

    // Emit the full-res tile rectangle for whichever parity field(s) this 8x8 half-res tile overlaps.
    for (uint pass = 0u; pass < 2u; pass++)
    {
        const uint fieldStart = (pass == 0u) ? 0u : halfSep;
        const uint fieldEnd = (pass == 0u) ? halfSep : (halfSep * 2u);
        const uint ov0 = max(tileStartHx, fieldStart);
        const uint ov1 = min(tileEndHx, fieldEnd - 1u);
        if (ov0 > ov1)
        {
            continue;
        }
        const uint fhx0 = ov0 - fieldStart;
        const uint fhx1 = ov1 - fieldStart;
        const uint px0 = fhx0 * 4u;
        const uint px1 = min(fhx1 * 4u + 3u, fullW - 1u);
        const uint minPx = (px0 > haloX) ? (px0 - haloX) : 0u;
        const uint maxPx = min(px1 + haloX, fullW - 1u);
        const uint fx0 = minPx >> 3u;
        const uint fx1 = min(maxPx >> 3u, fullTilesX - 1u);

        for (uint fy = fy0; fy <= fy1; fy++)
        {
            for (uint fx = fx0; fx <= fx1; fx++)
            {
                const uint idx = fy * fullTilesX + fx;
                uint prevTag = 0u;
                InterlockedExchange(g_causticsUpsampleSeen[idx], frameTag, prevTag);
                if (prevTag != frameTag)
                {
                    uint dst = 0u;
                    InterlockedAdd(g_causticsUpsampleArgs[0], 1u, dst);
                    g_causticsUpsampleTiles[dst] = (fx & 0xFFFFu) | ((fy & 0xFFFFu) << 16u);
                }
            }
        }
    }
}

[numthreads(8, 8, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID,
          uint3 groupID : SV_GroupID,
          uint groupIndex : SV_GroupIndex)
{
    const WaterCausticsParams_BT params = causticsParams;
    const uint2 halfPix = dispatchThreadID.xy;
    const bool inBounds = (halfPix.x < params.halfAndSepSize.x) && (halfPix.y < params.halfAndSepSize.y);

    if (groupIndex == 0u)
    {
        s_tileActive = 0u;
        s_tilePrevNonZero = (g_causticsTileMaskPrev.Load(int3(int2(groupID.xy), 0)) != 0u) ? 1u : 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    const uint poolCount = min(params.countsAndSize.x, WATER_CAUSTICS_MAX_POOLS);
    const uint halfSep = params.halfAndSepSize.z;
    const uint fullW = params.countsAndSize.y;
    const uint fullH = params.countsAndSize.z;
    const float3 worldUp = params.worldUpAndTime.xyz;
    const float3 axisX = params.axisXAndIntensity.xyz;
    const float3 axisY = params.axisYAndReflected.xyz;
    const float maxDist = max(params.tuning.z, 0.5);
    const float unitScale = max(params.tuning.w, 1e-3);
    const float reflMaxDist = min(maxDist, 7.5 * unitScale);
    const float poolMargin = 1.65 * unitScale;
    const bool evalReflected = params.axisYAndReflected.w > 1e-4;

    if (inBounds && poolCount != 0u && params.axisXAndIntensity.w > 1e-4 &&
        fullW > 0u && fullH > 0u && halfSep > 0u)
    {
        const bool isOddField = (halfPix.x >= halfSep);
        const uint fieldHx = isOddField ? (halfPix.x - halfSep) : halfPix.x;
        const uint xOffset = isOddField ? 1u : 0u;
        const uint lastParityX = (fullW > xOffset) ? (fullW - 1u - (((fullW - 1u) ^ xOffset) & 1u)) : 0u;
        const uint lastEvenY = (fullH - 1u) & ~1u;
        const int2 ipos = int2(
            int(min(fieldHx * 4u + xOffset, lastParityX)),
            int(min(halfPix.y * 2u, lastEvenY)));

        if (g_causticsIsSky.Load(int3(ipos, 0)).r == 0u &&
            (!isOddField || (g_causticsThroughput.Load(int3(ipos, 0)).a > 0.5)))
        {
            const float3 surfPos = g_causticsSurfacePosition.Load(int3(ipos, 0)).xyz;
            if (all(isfinite(surfPos)) &&
                max(abs(surfPos.x), max(abs(surfPos.y), abs(surfPos.z))) < (SURFACE_POSITION_INCORRECT - 1.0))
            {
                const float2 pXY = float2(dot(surfPos, axisX), dot(surfPos, axisY));
                const float pZ = dot(surfPos, worldUp);
                const float cullReachSq = (maxDist * 1.15) * (maxDist * 1.15);
                const float reflCullReachSq = (reflMaxDist * 1.15) * (reflMaxDist * 1.15);

                for (uint pi = 0u; pi < poolCount; pi++)
                {
                    const ShWaterCausticsPool pool = causticsPools[pi];
                    const float dz = pZ - pool.planeAndMeta.x;
                    const float absDz = abs(dz);
                    const float sideMaxDist = (dz > 0.0) ? reflMaxDist : maxDist;
                    if ((dz > 0.0 && !evalReflected) || absDz > sideMaxDist || absDz < 0.02 * unitScale)
                    {
                        continue;
                    }
                    const float2 dEdge = max(max(pool.minMaxXY.xy - pXY, pXY - pool.minMaxXY.zw), (float2)0.0);
                    const float horizDist2 = dot(dEdge, dEdge);
                    const float sideCullReachSq = (dz > 0.0) ? reflCullReachSq : cullReachSq;
                    if (horizDist2 <= sideCullReachSq)
                    {
                        InterlockedOr(s_tileActive, 1u);
                        break;
                    }
                }
            }
        }
    }

    GroupMemoryBarrierWithGroupSync();

    if (s_tileActive != 0u)
    {
        if (groupIndex == 0u)
        {
            uint dst = 0u;
            InterlockedAdd(g_causticsTraceArgs[0], 1u, dst);
            g_causticsActiveTiles[dst] = (groupID.x & 0xFFFFu) | ((groupID.y & 0xFFFFu) << 16u);
        }
        return;
    }

    // Tile is inactive: clear stale half-res texels and enqueue full-res upsample tiles to clear them.
    if (s_tilePrevNonZero != 0u)
    {
        if (inBounds)
        {
            g_outWaterCaustics[int2(halfPix)] = (float4)0.0;
        }
        if (groupIndex == 0u)
        {
            g_outCausticsTileMask[int2(groupID.xy)] = 0u;
            causticsEnqueueUpsampleTilesForHalfTile(
                groupID.x, groupID.y, halfSep, fullW, fullH,
                params.halfAndSepSize.y, params.countsAndSize.w);
        }
    }
    else if (groupIndex == 0u)
    {
        g_outCausticsTileMask[int2(groupID.xy)] = 0u;
    }
}
