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

#define DESC_SET_WATER_MURK_UPSAMPLE 0
#define DESC_SET_GLOBAL_UNIFORM      1

#include "ShaderCommonHLSLFunc.hlsli"
#include "Media.hlsli"
#include "Q2Fog.hlsli"
#include "UnderwaterAtmosphere.hlsli"
#include "WaterMurkCommon.hlsli"

[[vk::binding(0, DESC_SET_WATER_MURK_UPSAMPLE)]] ConstantBuffer<WaterMurkParams_BT> murkParams;
[[vk::binding(1, DESC_SET_WATER_MURK_UPSAMPLE)]] Texture2D<float4>                  g_murkColorHalf;
[[vk::binding(2, DESC_SET_WATER_MURK_UPSAMPLE)]] Texture2D<float4>                  g_murkGuideHalf;
[[vk::binding(3, DESC_SET_WATER_MURK_UPSAMPLE)]] Texture2D<float4>                  g_murkThroughput;
[[vk::binding(4, DESC_SET_WATER_MURK_UPSAMPLE)]] Texture2D<float4>                  g_murkGodRaysThroughputDist;
[[vk::binding(5, DESC_SET_WATER_MURK_UPSAMPLE)]] Texture2D<uint4>                   g_murkIsSky;
[[vk::binding(6, DESC_SET_WATER_MURK_UPSAMPLE), vk::image_format("rgba16f")]]
RWTexture2D<float4> g_outFogAccum;

[numthreads(8, 8, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const int2 tid = int2(dispatchThreadID.xy);
    const int oddW = (int)murkParams.dims.z;
    const int fullH = (int)murkParams.dims.w;
    if (tid.x >= oddW || tid.y >= fullH)
    {
        return;
    }

    if (globalUniform.cameraMediaType == MEDIA_TYPE_WATER ||
        globalUniform.cameraMediaType == MEDIA_TYPE_ACID ||
        globalUniform.debugShowFlags != 0u)
    {
        return;
    }

    const int2 cbPix = int2((int)murkParams.meta.x + tid.x, tid.y);
    if (g_murkIsSky.Load(int3(cbPix, 0)).r != 0u)
    {
        return;
    }

    const float4 throughputSample = g_murkThroughput.Load(int3(cbPix, 0));
    const uint media = waterMurkDecodeLiquidMedia(throughputSample);
    if (media == MEDIA_TYPE_VACUUM)
    {
        return;
    }

    const float4 segData = g_murkGodRaysThroughputDist.Load(int3(cbPix, 0));
    const float segLen = segData.a;
    if (!isfinite(segLen) || !(segLen > 0.05))
    {
        return;
    }

    const bool isAcid = (media == MEDIA_TYPE_ACID);
    const int halfW = max((int)murkParams.dims.x, 1);
    const int halfH = max((int)murkParams.dims.y, 1);
    const float2 hPos = (float2(tid) + 0.5) * 0.5 - 0.5;
    const int2 hCenter = clamp(int2(round(hPos)), int2(0, 0), int2(halfW - 1, halfH - 1));

    float4 accum = (float4)0.0;
    float weightSum = 0.0;
    float4 bestVal = (float4)0.0;
    float bestScore = 1e30;

    [unroll]
    for (int dy = -1; dy <= 1; dy++)
    {
        [unroll]
        for (int dx = -1; dx <= 1; dx++)
        {
            const int2 tapH = clamp(hCenter + int2(dx, dy), int2(0, 0), int2(halfW - 1, halfH - 1));
            const float4 tapGuide = g_murkGuideHalf.Load(int3(tapH, 0));
            const float tapLen = abs(tapGuide.w);
            if (!isfinite(tapGuide.w) || tapLen <= 0.05 || (tapGuide.w < 0.0) != isAcid)
            {
                continue;
            }

            const float4 tapCol = g_murkColorHalf.Load(int3(tapH, 0));
            if (!all(isfinite(tapCol)))
            {
                continue;
            }

            const float relLen = abs(tapLen - segLen) / max(segLen, 0.25);
            const float depthW = exp(-0.5 * (relLen / 0.18) * (relLen / 0.18));
            const float2 diff = float2(tapH) - hPos;
            const float spatialDist2 = dot(diff, diff);
            const float spatialW = exp(-0.5 * spatialDist2 / (0.85 * 0.85));
            const float w = spatialW * depthW;

            accum += tapCol * w;
            weightSum += w;

            const float err = relLen + 0.05 * spatialDist2;
            if (err < bestScore)
            {
                bestScore = err;
                bestVal = tapCol;
            }
        }
    }

    if (!(weightSum > 1e-5) && !(bestScore < 1e29))
    {
        return;
    }

    const float4 filtered = (weightSum > 1e-5) ? (accum / weightSum) : bestVal;
    const float3 entryT = all(isfinite(segData.rgb)) ? max(segData.rgb, (float3)0.0) : (float3)0.0;
    const float4 segMurk = float4(
        min(max(filtered.rgb * entryT, (float3)0.0), (float3)60000.0),
        saturate(filtered.a));
    if (!all(isfinite(segMurk)) || (segMurk.a <= 0.0 && max(segMurk.r, max(segMurk.g, segMurk.b)) <= 0.0))
    {
        return;
    }

    const float4 existing = g_outFogAccum[cbPix];
    const float4 safeExisting = all(isfinite(existing)) ? existing : (float4)0.0;
    g_outFogAccum[cbPix] = q2AlphaBlendPremultiplied(safeExisting, segMurk);
}
