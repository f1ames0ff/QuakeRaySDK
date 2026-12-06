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
// 3x3 bilateral spatial denoise + temporal accumulation (maxHist = 8) with
// neighborhood visibility clamping for SSDO bent-normal + micro-visibility.

#define DESC_SET_SSDO_DENOISE 0
#define DESC_SET_GLOBAL_UNIFORM 1
#include "ShaderCommonHLSLFunc.hlsli"

struct SsdoDenoisePush
{
    uint historyReset;
};
[[vk::push_constant]] ConstantBuffer<SsdoDenoisePush> g_ssdoPush;

[[vk::binding(0,  DESC_SET_SSDO_DENOISE)]] Texture2D<float4> g_ssdoRaw;
[[vk::binding(1,  DESC_SET_SSDO_DENOISE)]] Texture2D<uint4>  g_ssdoNormal;
[[vk::binding(2,  DESC_SET_SSDO_DENOISE)]] Texture2D<uint4>  g_ssdoNormalGeometry;
[[vk::binding(3,  DESC_SET_SSDO_DENOISE)]] Texture2D<float4> g_ssdoSurfacePosition;
[[vk::binding(4,  DESC_SET_SSDO_DENOISE)]] Texture2D<float4> g_ssdoMotion;
[[vk::binding(5,  DESC_SET_SSDO_DENOISE)]] Texture2D<float4> g_ssdoViewDepth;
[[vk::binding(6,  DESC_SET_SSDO_DENOISE)]] Texture2D<float4> g_ssdoViewDepthPrev;
[[vk::binding(7,  DESC_SET_SSDO_DENOISE)]] Texture2D<uint4>  g_ssdoNormalGeometryPrev;
[[vk::binding(8,  DESC_SET_SSDO_DENOISE)]] Texture2D<float4> g_ssdoSurfacePositionPrev;
[[vk::binding(9,  DESC_SET_SSDO_DENOISE)]] Texture2D<uint4>  g_ssdoIsSky;
[[vk::binding(10, DESC_SET_SSDO_DENOISE)]] Texture2D<float4> g_ssdoPrevHistory;
[[vk::binding(11, DESC_SET_SSDO_DENOISE)]] Texture2D<float2> g_ssdoPrevMeta;

[[vk::binding(16, DESC_SET_SSDO_DENOISE), vk::image_format("rgba16f")]] RWTexture2D<float4> g_outSsdoHistory;
[[vk::binding(17, DESC_SET_SSDO_DENOISE), vk::image_format("rg16f")]]   RWTexture2D<float2> g_outSsdoMeta;

[numthreads(8, 8, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const int width = int(globalUniform.renderWidth);
    const int height = int(globalUniform.renderHeight);
    const int2 regPix = int2(dispatchThreadID.xy);
    if (regPix.x >= width || regPix.y >= height)
    {
        return;
    }

    const int2 cbPix = getCheckerboardPix(regPix);
    const float depthCurr = g_ssdoViewDepth.Load(int3(cbPix, 0)).r;
    const float3 surfNorm = decodeNormal(g_ssdoNormal.Load(int3(cbPix, 0)).r);
    const bool skipSsdo = (g_ssdoIsSky.Load(int3(cbPix, 0)).r != 0u) ||
                          !(depthCurr > 0.0 && depthCurr <= globalUniform.rayLength);

    if (globalUniform.ssdoParams.x <= 0.5 || skipSsdo)
    {
        g_outSsdoHistory[regPix] = float4(surfNorm, 1.0);
        g_outSsdoMeta[regPix] = float2(1.0, 0.0);
        return;
    }

    const float4 surfPosEnc = g_ssdoSurfacePosition.Load(int3(cbPix, 0));
    const uint surfFlags = asuint(surfPosEnc.w);
    const bool isDynamic = (surfFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC)) != 0u;
    const bool isFirstPerson = (surfFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u;
    const float4 centerRaw = g_ssdoRaw.Load(int3(regPix, 0));
    const float4 centerMotion = g_ssdoMotion.Load(int3(cbPix, 0));
    const float centerPomDist = max(centerMotion.w, 0.0);
    float3 sumBent = centerRaw.xyz;
    float sumVis = centerRaw.w;
    float sumW = 1.0;
    float visMin = centerRaw.w;
    float visMax = centerRaw.w;

    const float depthTol = max(depthCurr * 0.012, 0.006);

    [unroll]
    for (int dy = -1; dy <= 1; dy++)
    {
        [unroll]
        for (int dx = -1; dx <= 1; dx++)
        {
            if (dx == 0 && dy == 0)
            {
                continue;
            }
            const int2 nReg = regPix + int2(dx, dy);
            if (nReg.x < 0 || nReg.y < 0 || nReg.x >= width || nReg.y >= height)
            {
                continue;
            }
            const int2 nCb = getCheckerboardPix(nReg);
            const bool nIsFirstPerson =
                (asuint(g_ssdoSurfacePosition.Load(int3(nCb, 0)).w) & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u;
            if (nIsFirstPerson != isFirstPerson)
            {
                continue;
            }
            const float nDepth = g_ssdoViewDepth.Load(int3(nCb, 0)).r;
            if (!(nDepth > 0.0 && nDepth <= globalUniform.rayLength))
            {
                continue;
            }
            const float3 nNorm = decodeNormal(g_ssdoNormal.Load(int3(nCb, 0)).r);
            const float nDot = saturate(dot(surfNorm, nNorm));
            if (nDot <= 0.40)
            {
                continue;
            }
            const float nPomDist = max(g_ssdoMotion.Load(int3(nCb, 0)).w, 0.0);
            const float w = pow(nDot, 16.0) *
                            exp(-square((nDepth - depthCurr) / depthTol)) *
                            exp(-square((nPomDist - centerPomDist) / 0.008));
            if (w <= 1e-4)
            {
                continue;
            }
            const float4 nRaw = g_ssdoRaw.Load(int3(nReg, 0));
            sumBent += nRaw.xyz * w;
            sumVis += nRaw.w * w;
            sumW += w;
            visMin = min(visMin, nRaw.w);
            visMax = max(visMax, nRaw.w);
        }
    }

    const float3 currBent = safeNormalize(sumBent / max(sumW, 1e-5));
    const float currVis = saturate(sumVis / max(sumW, 1e-5));

    float3 outBent = currBent;
    float outVis = currVis;
    float outHistLen = 1.0;

    if (g_ssdoPush.historyReset == 0u && globalUniform.restirParams.z == 0u)
    {
        const float3 surfPos = surfPosEnc.xyz;
        const float3 surfGeoNorm = decodeNormal(g_ssdoNormalGeometry.Load(int3(cbPix, 0)).r);
        const float4 motion = centerMotion;
        const float motionZ = motion.z;

        const float2 jitterDelta = float2(
            globalUniform.jitterX - globalUniform.jitterPrevX,
            globalUniform.jitterY - globalUniform.jitterPrevY);
        const float2 posPrev = (float2(regPix) + 0.5 + jitterDelta) + motion.xy * float2(float(width), float(height));
        const float2 posLd = floor(posPrev - 0.5);
        const float2 subpix = frac(posPrev - 0.5 - posLd);
        const int2 off[4] = { int2(0, 0), int2(1, 0), int2(0, 1), int2(1, 1) };
        const float bWeights[4] = {
            (1.0 - subpix.x) * (1.0 - subpix.y),
            subpix.x * (1.0 - subpix.y),
            (1.0 - subpix.x) * subpix.y,
            subpix.x * subpix.y
        };

        float4 histAccum = (float4)0.0;
        float histLenAccum = 0.0;
        float wAccum = 0.0;

        [unroll]
        for (int i = 0; i < 4; i++)
        {
            const int2 p = int2(posLd) + off[i];
            if (p.x < 0 || p.y < 0 || p.x >= width || p.y >= height)
            {
                continue;
            }
            const int2 pCb = getCheckerboardPix(p);
            const float dPrev = g_ssdoViewDepthPrev.Load(int3(pCb, 0)).r;
            if (!(dPrev > 0.0 && dPrev <= globalUniform.rayLength))
            {
                continue;
            }
            const float4 posPrevEnc = g_ssdoSurfacePositionPrev.Load(int3(pCb, 0));
            const uint prevFlags = asuint(posPrevEnc.w);
            const bool prevIsDynamic = (prevFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC)) != 0u;
            const bool prevIsFirstPerson = (prevFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u;
            if (prevIsDynamic != isDynamic || prevIsFirstPerson != isFirstPerson)
            {
                continue;
            }
            const float3 posP = posPrevEnc.xyz;
            const float3 gNormP = decodeNormal(g_ssdoNormalGeometryPrev.Load(int3(pCb, 0)).r);
            const float pDist = abs(dot(surfPos - posP, surfGeoNorm)) / max(depthCurr, 0.25);
            const float distD = abs(depthCurr - dPrev + motionZ) / max(depthCurr, 1e-4);

            if (pDist < (isDynamic ? 0.12 : 0.035) && distD < (isDynamic ? 0.22 : 0.06) &&
                dot(surfGeoNorm, gNormP) > (isDynamic ? 0.30 : 0.80))
            {
                const float w = bWeights[i];
                histAccum += g_ssdoPrevHistory.Load(int3(p, 0)) * w;
                histLenAccum += g_ssdoPrevMeta.Load(int3(p, 0)).x * w;
                wAccum += w;
            }
        }

        if (wAccum > 1e-4)
        {
            histAccum /= wAccum;
            histLenAccum /= wAccum;
            const float margin = max((visMax - visMin) * 0.75, 0.08);
            const float clampedHistVis = clamp(histAccum.w, saturate(visMin - margin), saturate(visMax + margin));
            outHistLen = min(histLenAccum + 1.0, 8.0);
            const float alpha = max(1.0 / outHistLen, 0.125);
            outVis = lerp(clampedHistVis, currVis, alpha);
            outBent = safeNormalize(lerp(safeNormalize(histAccum.xyz), currBent, alpha));
        }
    }

    g_outSsdoHistory[regPix] = float4(outBent, saturate(outVis));
    g_outSsdoMeta[regPix] = float2(outHistLen, 0.0);
}
