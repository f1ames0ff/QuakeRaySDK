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
[[vk::binding(18, DESC_SET_SSDO_DENOISE)]] SamplerState g_ssdoLinearSampler;

groupshared uint2 s_raw[10][10];
groupshared float s_depth[10][10];
groupshared uint  s_norm[10][10];
groupshared float s_pom_fp[10][10];

uint2 ssdoPackHalf4(const float4 v)
{
    const float4 c = clamp(v, (float4)-65500.0, (float4)65500.0);
    return uint2(
        f32tof16(c.x) | (f32tof16(c.y) << 16u),
        f32tof16(c.z) | (f32tof16(c.w) << 16u));
}

float4 ssdoUnpackHalf4(const uint2 p)
{
    return float4(
        f16tof32(p.x & 0xFFFFu),
        f16tof32(p.x >> 16u),
        f16tof32(p.y & 0xFFFFu),
        f16tof32(p.y >> 16u));
}

[numthreads(8, 8, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID,
          uint3 groupThreadID : SV_GroupThreadID,
          uint  groupIndex : SV_GroupIndex,
          uint3 groupID : SV_GroupID)
{
    const int width = int(globalUniform.renderWidth);
    const int height = int(globalUniform.renderHeight);
    const int activeField = int(globalUniform.frameId & 1u);

    const int2 tileOrigin = int2(groupID.xy) * 8 - int2(1, 1);
    const int2 maxReg = max(int2(width - 1, height - 1), int2(0, 0));
    const uint cLx = groupThreadID.x + 1u;
    const uint cLy = groupThreadID.y + 1u;
    float4 surfPosEnc = (float4)0.0;
    float4 centerMotion = (float4)0.0;
    if (width > 0 && height > 0)
    {
        const int2 cReg = clamp(int2(dispatchThreadID.xy), int2(0, 0), maxReg);
        const int2 cCb = getCheckerboardPix(cReg);
        const bool cTraced = (isRegularPixOdd(cReg) == activeField);
        const float cDepth = g_ssdoViewDepth.Load(int3(cCb, 0)).r;
        const uint cNorm = g_ssdoNormal.Load(int3(cCb, 0)).r;
        const bool cValidDepth = (cDepth > 0.0 && cDepth <= globalUniform.rayLength);
        float cPom = 0.0;
        bool cFp = false;
        if (cValidDepth)
        {
            centerMotion = g_ssdoMotion.Load(int3(cCb, 0));
            surfPosEnc = g_ssdoSurfacePosition.Load(int3(cCb, 0));
            cPom = max(centerMotion.w, 0.0);
            cFp = (asuint(surfPosEnc.w) & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u;
        }
        s_raw[cLy][cLx] = (cTraced && cValidDepth)
            ? ssdoPackHalf4(g_ssdoRaw.Load(int3(cReg.x >> 1, cReg.y, 0)))
            : uint2(0u, 0u);
        s_depth[cLy][cLx] = cDepth;
        s_norm[cLy][cLx] = cNorm;
        s_pom_fp[cLy][cLx] = cFp ? -(cPom + 1.0) : cPom;

        if (groupIndex < 36u)
        {
            uint lx;
            uint ly;
            if (groupIndex < 10u)
            {
                lx = groupIndex;
                ly = 0u;
            }
            else if (groupIndex < 20u)
            {
                lx = groupIndex - 10u;
                ly = 9u;
            }
            else if (groupIndex < 28u)
            {
                lx = 0u;
                ly = groupIndex - 19u;
            }
            else
            {
                lx = 9u;
                ly = groupIndex - 27u;
            }
            const int2 lReg = clamp(tileOrigin + int2(int(lx), int(ly)), int2(0, 0), maxReg);
            if (isRegularPixOdd(lReg) == activeField)
            {
                const int2 lCb = getCheckerboardPix(lReg);
                const float lDepth = g_ssdoViewDepth.Load(int3(lCb, 0)).r;
                if (lDepth > 0.0 && lDepth <= globalUniform.rayLength)
                {
                    const uint lNorm = g_ssdoNormal.Load(int3(lCb, 0)).r;
                    const float lPom = max(g_ssdoMotion.Load(int3(lCb, 0)).w, 0.0);
                    const float lSurfW = g_ssdoSurfacePosition.Load(int3(lCb, 0)).w;
                    const bool lFp = (asuint(lSurfW) & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u;
                    s_raw[ly][lx] = ssdoPackHalf4(g_ssdoRaw.Load(int3(lReg.x >> 1, lReg.y, 0)));
                    s_depth[ly][lx] = lDepth;
                    s_norm[ly][lx] = lNorm;
                    s_pom_fp[ly][lx] = lFp ? -(lPom + 1.0) : lPom;
                }
                else
                {
                    s_depth[ly][lx] = lDepth;
                    s_raw[ly][lx] = uint2(0u, 0u);
                    s_pom_fp[ly][lx] = 0.0;
                }
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();

    const int2 regPix = int2(dispatchThreadID.xy);
    if (regPix.x >= width || regPix.y >= height)
    {
        return;
    }

    const int2 cbPix = getCheckerboardPix(regPix);
    const float depthCurr = s_depth[cLy][cLx];
    const float3 surfNorm = decodeNormal(s_norm[cLy][cLx]);
    const bool skipSsdo = (g_ssdoIsSky.Load(int3(cbPix, 0)).r != 0u) ||
                          !(depthCurr > 0.0 && depthCurr <= globalUniform.rayLength);

    if (globalUniform.ssdoParams.x <= 0.5 || skipSsdo)
    {
        g_outSsdoHistory[regPix] = float4(surfNorm, 1.0);
        g_outSsdoMeta[regPix] = float2(1.0, 0.0);
        return;
    }

    const uint surfFlags = asuint(surfPosEnc.w);
    const bool isDynamic = (surfFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC)) != 0u;
    const bool isMovable = (surfFlags & SURFACE_FLAG_MOVABLE) != 0u;
    const bool isMovingEntity = isDynamic || isMovable;
    const float centerPomEnc = s_pom_fp[cLy][cLx];
    const bool isFirstPerson = (centerPomEnc < 0.0);
    const float centerPomDist = isFirstPerson ? (-centerPomEnc - 1.0) : centerPomEnc;

    const bool centerTraced = (isRegularPixOdd(regPix) == activeField);
    float3 sumBent = (float3)0.0;
    float sumVis = 0.0;
    float sumW = 0.0;
    float visMin = 1.0;
    float visMax = 0.0;
    if (centerTraced)
    {
        const float4 centerRaw = ssdoUnpackHalf4(s_raw[cLy][cLx]);
        sumBent = centerRaw.xyz;
        sumVis = centerRaw.w;
        sumW = 1.0;
        visMin = centerRaw.w;
        visMax = centerRaw.w;
    }

    const float depthTol = max(depthCurr * 0.012, 0.006);
    const int2 tapOffs[4] = {
        centerTraced ? int2(-1, -1) : int2(-1,  0),
        centerTraced ? int2( 1, -1) : int2( 1,  0),
        centerTraced ? int2(-1,  1) : int2( 0, -1),
        centerTraced ? int2( 1,  1) : int2( 0,  1)
    };

    [unroll]
    for (int ti = 0; ti < 4; ti++)
    {
        const int2 off = tapOffs[ti];
        const int2 nReg = regPix + off;
        if (nReg.x < 0 || nReg.y < 0 || nReg.x >= width || nReg.y >= height)
        {
            continue;
        }
        const int nLx = int(cLx) + off.x;
        const int nLy = int(cLy) + off.y;
        const float nPomEnc = s_pom_fp[nLy][nLx];
        const bool nIsFirstPerson = (nPomEnc < 0.0);
        if (nIsFirstPerson != isFirstPerson)
        {
            continue;
        }
        const float nDepth = s_depth[nLy][nLx];
        if (!(nDepth > 0.0 && nDepth <= globalUniform.rayLength))
        {
            continue;
        }
        const float3 nNorm = decodeNormal(s_norm[nLy][nLx]);
        const float nDot = saturate(dot(surfNorm, nNorm));
        if (nDot <= 0.40)
        {
            continue;
        }
        const float nPomDist = nIsFirstPerson ? (-nPomEnc - 1.0) : nPomEnc;
        const float depthTerm = square((nDepth - depthCurr) / depthTol);
        const float pomTerm = square((nPomDist - centerPomDist) / 0.008);
        const float expArg = depthTerm + pomTerm;
        if (expArg > 9.2)
        {
            continue;
        }
        const float n2 = nDot * nDot;
        const float n4 = n2 * n2;
        const float n8 = n4 * n4;
        const float n16 = n8 * n8;
        const float w = n16 * exp(-expArg);
        if (w <= 1e-4)
        {
            continue;
        }
        const float4 nRaw = ssdoUnpackHalf4(s_raw[nLy][nLx]);
        sumBent += nRaw.xyz * w;
        sumVis += nRaw.w * w;
        sumW += w;
        visMin = min(visMin, nRaw.w);
        visMax = max(visMax, nRaw.w);
    }

    const bool hasSpatial = (sumW > 1e-5);
    const float3 currBent = hasSpatial ? safeNormalize(sumBent / sumW) : surfNorm;
    const float currVis = hasSpatial ? saturate(sumVis / sumW) : 1.0;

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

        const float maxDistD = isMovingEntity ? 0.22 : 0.06;
        const float minGeoDot = isMovingEntity ? 0.30 : 0.80;
        const float maxPDist = isMovingEntity ? 0.08 : 0.035;
        const float3 expectedPosPrev = (isMovingEntity && depthCurr > 1e-4 && (depthCurr + motionZ) > 1e-4)
            ? getPrevWorldPosFromMotion(getPixelUVWithJitter(regPix) + motion.xy, depthCurr + motionZ)
            : surfPos;

        const int2 pNear = clamp(int2(floor(posPrev)), int2(0, 0), int2(width - 1, height - 1));
        const float4 nearPosPrevEnc = g_ssdoSurfacePositionPrev.Load(int3(getCheckerboardPix(pNear), 0));
        const uint nearPrevFlags = asuint(nearPosPrevEnc.w);
        const bool nearPrevIsDynamic = (nearPrevFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC)) != 0u;
        const bool nearPrevIsMovable = (nearPrevFlags & SURFACE_FLAG_MOVABLE) != 0u;
        const bool nearPrevIsFirstPerson = (nearPrevFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u;
        const float nearPDist = abs(dot(expectedPosPrev - nearPosPrevEnc.xyz, surfGeoNorm)) / max(depthCurr, 0.25);
        const bool nearPlaneAndFlagsOk =
            (nearPrevIsDynamic == isDynamic) &&
            (nearPrevIsMovable == isMovable) &&
            (nearPrevIsFirstPerson == isFirstPerson) &&
            (nearPDist < maxPDist);

        const bool allInBounds =
            (posLd.x >= 0.0 && posLd.y >= 0.0 && int(posLd.x) + 1 < width && int(posLd.y) + 1 < height);
        uint validMask = 0u;
        [unroll]
        for (int i = 0; i < 4; i++)
        {
            const float w = bWeights[i];
            const int2 p = int2(posLd) + off[i];
            if (w <= 1e-4 || p.x < 0 || p.y < 0 || p.x >= width || p.y >= height)
            {
                continue;
            }
            const int2 pCb = getCheckerboardPix(p);
            const float dPrev = g_ssdoViewDepthPrev.Load(int3(pCb, 0)).r;
            const uint gNormPrevEnc = g_ssdoNormalGeometryPrev.Load(int3(pCb, 0)).r;

            const float distD = abs(depthCurr - dPrev + motionZ) / max(depthCurr, 1e-4);
            const float3 gNormP = decodeNormal(gNormPrevEnc);
            const bool depthAndNormOk =
                (dPrev > 0.0 && dPrev <= globalUniform.rayLength) &&
                (distD < maxDistD) &&
                (dot(surfGeoNorm, gNormP) > minGeoDot);
            if (depthAndNormOk)
            {
                validMask |= (1u << uint(i));
            }
        }

        if (allInBounds && nearPlaneAndFlagsOk && validMask == 0xFu)
        {
            const float2 prevUv = posPrev / float2(float(width), float(height));
            histAccum = g_ssdoPrevHistory.SampleLevel(g_ssdoLinearSampler, prevUv, 0.0);
            histLenAccum = g_ssdoPrevMeta.SampleLevel(g_ssdoLinearSampler, prevUv, 0.0).x;
            wAccum = 1.0;
        }
        else
        {
            [unroll]
            for (int i = 0; i < 4; i++)
            {
                if ((validMask & (1u << uint(i))) == 0u)
                {
                    continue;
                }
                const float w = bWeights[i];
                const int2 p = int2(posLd) + off[i];
                bool valid = nearPlaneAndFlagsOk;
                if (!valid)
                {
                    const int2 pCb = getCheckerboardPix(p);
                    const float4 posPrevEnc = g_ssdoSurfacePositionPrev.Load(int3(pCb, 0));
                    const uint prevFlags = asuint(posPrevEnc.w);
                    const bool prevIsDynamic = (prevFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC)) != 0u;
                    const bool prevIsMovable = (prevFlags & SURFACE_FLAG_MOVABLE) != 0u;
                    const bool prevIsFirstPerson = (prevFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u;
                    const float pDist = abs(dot(expectedPosPrev - posPrevEnc.xyz, surfGeoNorm)) / max(depthCurr, 0.25);
                    valid = (prevIsDynamic == isDynamic) &&
                            (prevIsMovable == isMovable) &&
                            (prevIsFirstPerson == isFirstPerson) &&
                            (pDist < maxPDist);
                }
                if (valid)
                {
                    histAccum += g_ssdoPrevHistory.Load(int3(p, 0)) * w;
                    histLenAccum += g_ssdoPrevMeta.Load(int3(p, 0)).x * w;
                    wAccum += w;
                }
            }
        }

        if (wAccum > 1e-4)
        {
            histAccum /= wAccum;
            histLenAccum /= wAccum;
            if (hasSpatial)
            {
                const float margin = max((visMax - visMin) * 0.75, 0.08);
                const float clampedHistVis = clamp(histAccum.w, saturate(visMin - margin), saturate(visMax + margin));
                outHistLen = min(histLenAccum + 1.0, 8.0);
                const float alpha = max(1.0 / outHistLen, 0.125);
                outVis = lerp(clampedHistVis, currVis, alpha);
                outBent = safeNormalize(lerp(safeNormalize(histAccum.xyz), currBent, alpha));
            }
            else
            {
                outHistLen = min(histLenAccum, 8.0);
                outVis = saturate(histAccum.w);
                outBent = safeNormalize(histAccum.xyz);
            }
        }
    }

    g_outSsdoHistory[regPix] = float4(outBent, saturate(outVis));
    g_outSsdoMeta[regPix] = float2(outHistLen, 0.0);
}
