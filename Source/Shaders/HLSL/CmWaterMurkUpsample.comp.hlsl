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
[[vk::binding(7, DESC_SET_WATER_MURK_UPSAMPLE)]] Texture2D<uint> g_murkTileMask;
[[vk::binding(8, DESC_SET_WATER_MURK_UPSAMPLE)]] StructuredBuffer<uint> g_murkBboxState;

groupshared uint s_tileActive;

[numthreads(8, 8, 1)]
void main(uint3 groupThreadID : SV_GroupThreadID,
          uint3 groupID : SV_GroupID,
          uint groupIndex : SV_GroupIndex)
{
    const uint originGx = g_murkBboxState[0];
    const uint originGy = g_murkBboxState[1];
    const int gx0 = int((originGx + groupID.x) * 8u);
    const int gy0 = int((originGy + groupID.y) * 8u);
    const int2 tid = int2(gx0 + int(groupThreadID.x), gy0 + int(groupThreadID.y));
    const int oddW = (int)murkParams.dims.z;
    const int fullH = (int)murkParams.dims.w;
    const int halfW = max((int)murkParams.dims.x, 1);
    const int halfH = max((int)murkParams.dims.y, 1);

    if (groupIndex == 0u)
    {
        uint tileActive = 0u;
        if (gx0 < oddW && gy0 < fullH && oddW > 0 && fullH > 0)
        {
            const int gx1 = min(gx0 + 7, oddW - 1);
            const int gy1 = min(gy0 + 7, fullH - 1);
            const int cx0 = clamp(int(round((float(gx0) + 0.5) * 0.25 - 0.5)) - 4, 0, halfW - 1);
            const int cx1 = clamp(int(round((float(gx1) + 0.5) * 0.25 - 0.5)) + 4, 0, halfW - 1);
            const int cy0 = clamp(int(round((float(gy0) + 0.5) * 0.25 - 0.5)) - 4, 0, halfH - 1);
            const int cy1 = clamp(int(round((float(gy1) + 0.5) * 0.25 - 0.5)) + 4, 0, halfH - 1);
            const int tileMaxX = max(int((murkParams.dims.x + 7u) >> 3u) - 1, 0);
            const int tileMaxY = max(int((murkParams.dims.y + 7u) >> 3u) - 1, 0);
            const int tx0 = clamp(cx0 >> 3, 0, tileMaxX);
            const int tx1 = clamp(cx1 >> 3, 0, tileMaxX);
            const int ty0 = clamp(cy0 >> 3, 0, tileMaxY);
            const int ty1 = clamp(cy1 >> 3, 0, tileMaxY);
            for (int ty = ty0; ty <= ty1; ty++)
            {
                for (int tx = tx0; tx <= tx1; tx++)
                {
                    tileActive |= g_murkTileMask.Load(int3(tx, ty, 0));
                }
            }
        }
        s_tileActive = tileActive;
    }
    GroupMemoryBarrierWithGroupSync();

    if (s_tileActive == 0u || tid.x >= oddW || tid.y >= fullH)
    {
        return;
    }

    if (globalUniform.cameraMediaType == MEDIA_TYPE_WATER ||
        globalUniform.cameraMediaType == MEDIA_TYPE_ACID ||
        (globalUniform.debugShowFlags & ~uint(DEBUG_SHOW_FLAG_RAY_STATS)) != 0u)
    {
        return;
    }

    const int2 cbPix = int2((int)murkParams.meta.x + tid.x, tid.y);
    const float4 throughputSample = g_murkThroughput.Load(int3(cbPix, 0));
    const uint media = waterMurkDecodeLiquidMedia(throughputSample);
    if (media == MEDIA_TYPE_VACUUM)
    {
        return;
    }

    if (g_murkIsSky.Load(int3(cbPix, 0)).r != 0u)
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
    const float2 hPos = (float2(tid) + 0.5) * 0.25 - 0.5;
    const int2 hCenter = clamp(int2(round(hPos)), int2(0, 0), int2(halfW - 1, halfH - 1));
    const float4 centerGuide = g_murkGuideHalf.Load(int3(hCenter, 0));
    const bool hasCenterOrigin = isfinite(centerGuide.w) && abs(centerGuide.w) > 0.05 &&
                                 ((centerGuide.w < 0.0) == isAcid) && all(isfinite(centerGuide.xyz));

    const float rawSoft = asfloat(murkParams.meta.w);
    const float murkSoftness = isfinite(rawSoft) ? clamp(rawSoft, 0.0, 2.0) : 1.0;
    const float softScale = (murkSoftness <= 1.0)
        ? lerp(0.45, 1.0, murkSoftness)
        : lerp(1.0, 1.55, murkSoftness - 1.0);
    const float depthT = saturate((segLen - 0.5) / 3.5);
    const float stride = lerp(0.75, 1.25, depthT) * softScale;
    const float tapStride = stride * 1.35;
    const float depthSigma = lerp(0.22, 0.38, depthT) * lerp(0.75, 1.25, saturate(murkSoftness * 0.5));
    const float spatialSigma = 1.35 * stride;
    const float maxWorldR = lerp(0.65, 1.80, depthT) * max(softScale, 0.6);
    const float invDepthSigma2 = 1.0 / (depthSigma * depthSigma);
    const float invSpatialSigma2 = 1.0 / (spatialSigma * spatialSigma);
    const float invMaxWorldR2 = 1.0 / (maxWorldR * maxWorldR);
    const float invSegLen = 1.0 / max(segLen, 0.35);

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
            const int2 tapH = clamp(int2(round(hPos + float2(dx, dy) * tapStride)), int2(0, 0), int2(halfW - 1, halfH - 1));
            if (g_murkTileMask.Load(int3(tapH >> 3, 0)) == 0u)
            {
                continue;
            }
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

            const float relLen = abs(tapLen - segLen) * invSegLen;
            const float2 diff = float2(tapH) - hPos;
            const float spatialDist2 = dot(diff, diff);
            float expArg = (relLen * relLen) * invDepthSigma2 + spatialDist2 * invSpatialSigma2;
            if (hasCenterOrigin && all(isfinite(tapGuide.xyz)))
            {
                const float3 originDiff = tapGuide.xyz - centerGuide.xyz;
                expArg += dot(originDiff, originDiff) * invMaxWorldR2;
            }
            const float w = exp(-0.5 * expArg);

            accum += tapCol * w;
            weightSum += w;

            const float err = relLen + 0.04 * spatialDist2;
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
