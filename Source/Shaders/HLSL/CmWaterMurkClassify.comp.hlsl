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
// Zero-RayQuery pre-classifier for above-water liquid murk: emits only active 8x8 quarter-res
// tiles containing liquid segments to CmWaterMurk indirect dispatch, clears stale tiles directly,
// and updates the tile mask + bbox accumulators consumed by CmWaterMurkIndirect.

#define DESC_SET_WATER_MURK_CLASSIFY 0
#define DESC_SET_GLOBAL_UNIFORM      1

#include "ShaderCommonHLSLFunc.hlsli"
#include "WaterMurkCommon.hlsli"

[[vk::binding(0, DESC_SET_WATER_MURK_CLASSIFY)]] ConstantBuffer<WaterMurkParams_BT> murkParams;
[[vk::binding(1, DESC_SET_WATER_MURK_CLASSIFY)]] Texture2D<float4>                  g_murkSurfacePosition;
[[vk::binding(2, DESC_SET_WATER_MURK_CLASSIFY)]] Texture2D<float4>                  g_murkViewDirection;
[[vk::binding(3, DESC_SET_WATER_MURK_CLASSIFY)]] Texture2D<float4>                  g_murkThroughput;
[[vk::binding(4, DESC_SET_WATER_MURK_CLASSIFY)]] Texture2D<float4>                  g_murkGodRaysThroughputDist;
[[vk::binding(5, DESC_SET_WATER_MURK_CLASSIFY)]] Texture2D<uint4>                   g_murkIsSky;
[[vk::binding(6, DESC_SET_WATER_MURK_CLASSIFY)]] Texture2D<uint>                    g_murkTileMaskPrev;
[[vk::binding(7, DESC_SET_WATER_MURK_CLASSIFY), vk::image_format("rgba16f")]]
RWTexture2D<float4> g_murkColorOut;
[[vk::binding(8, DESC_SET_WATER_MURK_CLASSIFY), vk::image_format("rgba32f")]]
RWTexture2D<float4> g_murkGuideOut;
[[vk::binding(9, DESC_SET_WATER_MURK_CLASSIFY), vk::image_format("r8ui")]]
RWTexture2D<uint> g_murkTileMask;
[[vk::binding(10, DESC_SET_WATER_MURK_CLASSIFY)]] RWStructuredBuffer<uint>          g_murkBboxState;
[[vk::binding(11, DESC_SET_WATER_MURK_CLASSIFY)]] RWStructuredBuffer<uint>          g_murkActiveTiles;
[[vk::binding(12, DESC_SET_WATER_MURK_CLASSIFY)]] RWStructuredBuffer<uint>          g_murkTraceArgs;

groupshared uint s_tileHasLiquid;
groupshared uint s_tilePrevNonZero;

bool classifyFindOddLiquidPixel(const int2 halfCoord)
{
    const int sep = (int)murkParams.meta.x;
    const int minX = sep;
    const int maxX = sep + max((int)murkParams.dims.z, 1) - 1;
    const int maxY = max((int)murkParams.dims.w, 1) - 1;

    const int2 kOffsets[4] = { int2(1, 0), int2(2, 1), int2(0, 2), int2(3, 3) };
    [unroll]
    for (int k = 0; k < 4; k++)
    {
        const int2 cbPix = int2(
            clamp(sep + halfCoord.x * 4 + kOffsets[k].x, minX, maxX),
            clamp(halfCoord.y * 4 + kOffsets[k].y, 0, maxY));
        const float4 throughputSample = g_murkThroughput.Load(int3(cbPix, 0));
        if (waterMurkDecodeLiquidMedia(throughputSample) == MEDIA_TYPE_VACUUM)
        {
            continue;
        }
        if (g_murkIsSky.Load(int3(cbPix, 0)).r != 0u)
        {
            continue;
        }
        const float segLen = g_murkGodRaysThroughputDist.Load(int3(cbPix, 0)).a;
        const float3 segEnd = g_murkSurfacePosition.Load(int3(cbPix, 0)).xyz;
        const float3 rawDir = g_murkViewDirection.Load(int3(cbPix, 0)).xyz;
        const float dirLen2 = dot(rawDir, rawDir);
        if (!isfinite(segLen) || !(segLen > 0.05) ||
            !all(isfinite(segEnd)) || !(dirLen2 > 1e-6))
        {
            continue;
        }
        return true;
    }
    return false;
}

[numthreads(8, 8, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID,
          uint3 groupID : SV_GroupID,
          uint groupIndex : SV_GroupIndex)
{
    if (groupIndex == 0u)
    {
        s_tileHasLiquid = 0u;
        s_tilePrevNonZero = (g_murkTileMaskPrev.Load(int3(int2(groupID.xy), 0)) != 0u) ? 1u : 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    const int2 tid = int2(dispatchThreadID.xy);
    const bool inBounds = (tid.x < (int)murkParams.dims.x && tid.y < (int)murkParams.dims.y);
    const float murkIntensity = isfinite(globalUniform.transparencyFroxelBlendParams.y)
        ? clamp(globalUniform.transparencyFroxelBlendParams.y, 0.0, 2.0)
        : 0.0;
    const float murkDensity = isfinite(globalUniform.transparencyFroxelBlendParams.z)
        ? clamp(globalUniform.transparencyFroxelBlendParams.z, 0.0, 3.0)
        : 0.0;
    const bool cameraDry =
        globalUniform.cameraMediaType != MEDIA_TYPE_WATER &&
        globalUniform.cameraMediaType != MEDIA_TYPE_ACID;

    if (inBounds && cameraDry &&
        (globalUniform.debugShowFlags & ~uint(DEBUG_SHOW_FLAG_RAY_STATS)) == 0u &&
        (murkIntensity > 1e-4) && (murkDensity > 1e-4) &&
        classifyFindOddLiquidPixel(tid))
    {
        InterlockedOr(s_tileHasLiquid, 1u);
    }

    GroupMemoryBarrierWithGroupSync();

    const bool tileHasLiquid = (s_tileHasLiquid != 0u);
    if (groupIndex == 0u)
    {
        g_murkTileMask[int2(groupID.xy)] = tileHasLiquid ? 1u : 0u;
        if (tileHasLiquid)
        {
            const uint maxHxLimit = max(murkParams.dims.x, 1u) - 1u;
            const uint maxHyLimit = max(murkParams.dims.y, 1u) - 1u;
            InterlockedMin(g_murkBboxState[6], min(groupID.x * 8u, maxHxLimit));
            InterlockedMin(g_murkBboxState[7], min(groupID.y * 8u, maxHyLimit));
            InterlockedMax(g_murkBboxState[8], min(groupID.x * 8u + 7u, maxHxLimit));
            InterlockedMax(g_murkBboxState[9], min(groupID.y * 8u + 7u, maxHyLimit));

            uint dst = 0u;
            InterlockedAdd(g_murkTraceArgs[0], 1u, dst);
            g_murkActiveTiles[dst] = (groupID.x & 0xFFFFu) | ((groupID.y & 0xFFFFu) << 16u);
        }
    }

    if (!tileHasLiquid && inBounds && s_tilePrevNonZero != 0u)
    {
        g_murkColorOut[tid] = (float4)0.0;
        g_murkGuideOut[tid] = (float4)0.0;
    }
}
