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
// Full-resolution Wave 3 bilateral 4-tap Poisson upscale, bent-normal SH evaluation
// (with LightVolume octahedral fallback), and Mattausch temporal accumulation for
// Final Gather diffuse GI.

#define DESC_SET_GI_UPSCALE 0
#define DESC_SET_GLOBAL_UNIFORM 1
#define DESC_SET_LIGHT_SOURCES 2
#include "ShaderCommonHLSLFunc.hlsli"
#include "LightVolumeGpu.hlsli"
#include "FinalGatherCommon.hlsli"

struct GiUpscalePush
{
    uint historyReset;
};
[[vk::push_constant]] ConstantBuffer<GiUpscalePush> g_giUpscalePush;

[[vk::binding(0,  DESC_SET_GI_UPSCALE)]] Texture2D<float4> g_upDiffuseShR;
[[vk::binding(1,  DESC_SET_GI_UPSCALE)]] Texture2D<float4> g_upDiffuseShG;
[[vk::binding(2,  DESC_SET_GI_UPSCALE)]] Texture2D<float4> g_upDiffuseShB;
[[vk::binding(3,  DESC_SET_GI_UPSCALE)]] Texture2D<float4> g_upDiffuseMeta;
[[vk::binding(4,  DESC_SET_GI_UPSCALE)]] Texture2D<uint4>  g_upNormal;
[[vk::binding(5,  DESC_SET_GI_UPSCALE)]] Texture2D<uint4>  g_upNormalGeometry;
[[vk::binding(6,  DESC_SET_GI_UPSCALE)]] Texture2D<float4> g_upSurfacePosition;
[[vk::binding(7,  DESC_SET_GI_UPSCALE)]] Texture2D<float4> g_upViewDirection;
[[vk::binding(8,  DESC_SET_GI_UPSCALE)]] Texture2D<float4> g_upMotion;
[[vk::binding(9,  DESC_SET_GI_UPSCALE)]] Texture2D<float4> g_upViewDepth;
[[vk::binding(10, DESC_SET_GI_UPSCALE)]] Texture2D<float4> g_upViewDepthPrev;
[[vk::binding(11, DESC_SET_GI_UPSCALE)]] Texture2D<uint4>  g_upNormalGeometryPrev;
[[vk::binding(12, DESC_SET_GI_UPSCALE)]] Texture2D<float4> g_upSurfacePositionPrev;
[[vk::binding(13, DESC_SET_GI_UPSCALE)]] Texture2D<float4> g_upSsdoHistory;
[[vk::binding(14, DESC_SET_GI_UPSCALE)]] Texture2D<uint4>  g_upPrevDiffuse;
[[vk::binding(15, DESC_SET_GI_UPSCALE)]] Texture2D<float4> g_upPrevMoments;
[[vk::binding(16, DESC_SET_GI_UPSCALE)]] Texture2D<uint4>  g_upIsSky;

[[vk::binding(20, DESC_SET_GI_UPSCALE), vk::image_format("r32ui")]] RWTexture2D<uint4>  g_upOutDiffuse;
[[vk::binding(21, DESC_SET_GI_UPSCALE), vk::image_format("rgba16f")]] RWTexture2D<float4> g_upOutMoments;

float upInterleavedAngle(const int2 pix)
{
    const float ign = frac(52.9829189 * frac(dot(float2(pix), float2(0.06711056, 0.00583715))));
    return ign * (2.0 * M_PI);
}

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
    const float depthCurr = g_upViewDepth.Load(int3(cbPix, 0)).r;
    const bool isSky = (g_upIsSky.Load(int3(cbPix, 0)).r != 0u) ||
                       !(abs(depthCurr) <= globalUniform.rayLength);
    if (isSky)
    {
        g_upOutDiffuse[regPix] = uint4(0u, 0u, 0u, 0u);
        g_upOutMoments[regPix] = (float4)0.0;
        return;
    }

    const float3 surfNorm = decodeNormal(g_upNormal.Load(int3(cbPix, 0)).r);
    const float3 surfGeoNorm = decodeNormal(g_upNormalGeometry.Load(int3(cbPix, 0)).r);
    const float4 surfPosEnc = g_upSurfacePosition.Load(int3(cbPix, 0));
    const float3 surfPos = surfPosEnc.xyz;
    const bool isDynamic = (asuint(surfPosEnc.a) & uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC)) != 0u;
    const float4 viewDirAndDist = g_upViewDirection.Load(int3(cbPix, 0));
    const float3 viewDir = safeNormalize(viewDirAndDist.xyz);

    const float ndotvGeo = abs(dot(surfGeoNorm, viewDir));
    const float grazing = smoothstep(0.45, 0.10, ndotvGeo);
    const float planeTol = max(abs(depthCurr) * (isDynamic ? 0.06 : lerp(0.035, 0.10, grazing)), 0.03);

    const int step = q2FgGridStep(globalUniform.finalGatherParams.y);
    const int2 gridDim = q2FgGridDim(width, height, step);
    const float2 fgCont = (float2(regPix) + 0.5) / float(step) - 0.5;

    static const float2 kPoisson4[4] =
    {
        float2(-0.55, -0.35),
        float2( 0.65, -0.25),
        float2(-0.25,  0.65),
        float2( 0.50,  0.55)
    };
    const float ang = upInterleavedAngle(regPix);
    const float sAng = sin(ang);
    const float cAng = cos(ang);

    float4 sumShR = (float4)0.0;
    float4 sumShG = (float4)0.0;
    float4 sumShB = (float4)0.0;
    float sumDiffW = 0.0;

    float3 evalN = surfNorm;
    if (globalUniform.ssdoParams.x > 0.5)
    {
        const float4 ssdoVal = g_upSsdoHistory.Load(int3(regPix, 0));
        const float3 bentN = safeNormalize(ssdoVal.xyz);
        if (all(isfinite(bentN)) && dot(bentN, bentN) > 0.5)
        {
            evalN = safeNormalize(lerp(surfNorm, bentN, saturate(globalUniform.ssdoParams.y)));
        }
    }

    float3 diffMin = (float3)1e9;
    float3 diffMax = (float3)0.0;
    bool hasTapBounds = false;

    [unroll]
    for (int i = 0; i < 4; i++)
    {
        const float2 rotOff = float2(
            kPoisson4[i].x * cAng - kPoisson4[i].y * sAng,
            kPoisson4[i].x * sAng + kPoisson4[i].y * cAng);
        const int2 tapFg = clamp(int2(round(fgCont + rotOff)), int2(0, 0), max(gridDim - int2(1, 1), int2(0, 0)));
        const int2 tapReg = q2FgSampleCoord(tapFg, step, globalUniform.frameId, width, height);
        const int2 tapCb = getCheckerboardPix(tapReg);

        const float2 tapMeta = g_upDiffuseMeta.Load(int3(tapFg, 0)).xy;
        if (tapMeta.y < 0.5)
        {
            continue;
        }

        const float tapDepth = g_upViewDepth.Load(int3(tapCb, 0)).r;
        if (!(abs(tapDepth) <= globalUniform.rayLength) || (depthCurr * tapDepth) <= 0.0)
        {
            continue;
        }

        const float3 tapPos = g_upSurfacePosition.Load(int3(tapCb, 0)).xyz;
        const float tapPlaneErr = abs(dot(tapPos - surfPos, surfGeoNorm));
        if (tapPlaneErr > planeTol)
        {
            continue;
        }

        const float3 tapGeoNorm = decodeNormal(g_upNormalGeometry.Load(int3(tapCb, 0)).r);
        const float geoDot = saturate(dot(surfGeoNorm, tapGeoNorm));
        if (geoDot <= 0.45)
        {
            continue;
        }

        const float wPlane = exp(-square(tapPlaneErr / max(planeTol * 0.5, 1e-3)));
        const float wNorm = pow(geoDot, 8.0);
        const float wSpatial = exp(-0.5 * dot(rotOff, rotOff));
        const float wDiff = wPlane * wNorm * wSpatial;
        if (wDiff <= 1e-5)
        {
            continue;
        }

        const float4 tapShR = g_upDiffuseShR.Load(int3(tapFg, 0));
        const float4 tapShG = g_upDiffuseShG.Load(int3(tapFg, 0));
        const float4 tapShB = g_upDiffuseShB.Load(int3(tapFg, 0));
        sumShR += tapShR * wDiff;
        sumShG += tapShG * wDiff;
        sumShB += tapShB * wDiff;
        sumDiffW += wDiff;

        const float3 tapRgb = q2FgEvalRgbSH(tapShR, tapShG, tapShB, evalN);
        diffMin = min(diffMin, tapRgb);
        diffMax = max(diffMax, tapRgb);
        hasTapBounds = true;
    }

    float3 currDiff = (float3)0.0;
    if (sumDiffW > 1e-4)
    {
        const float invDiffW = 1.0 / sumDiffW;
        currDiff = q2FgEvalRgbSH(sumShR * invDiffW, sumShG * invDiffW, sumShB * invDiffW, evalN);
    }
    else
    {
        float3 fallbackIrr = (float3)0.0;
        q2SampleLightVolumeOctahedral(surfPos, evalN, -viewDir, fallbackIrr);
        currDiff = max(fallbackIrr * (1.0 / M_PI), (float3)0.0);
    }

    if (!all(isfinite(currDiff)))
    {
        currDiff = (float3)0.0;
    }

    // Temporal accumulation (Mattausch diffuse GI with dark-room spike clamping)
    const float4 motion = g_upMotion.Load(int3(cbPix, 0));
    const bool allowTemporal = (g_giUpscalePush.historyReset == 0u) && (globalUniform.restirParams.z == 0u);
    const bool validPrimary = (depthCurr > 1e-4) && (dot(surfGeoNorm, surfGeoNorm) > 0.5);

    const float2 jitterDelta = float2(
        globalUniform.jitterX - globalUniform.jitterPrevX,
        globalUniform.jitterY - globalUniform.jitterPrevY);

    const float currLum = getLuminance(currDiff);
    float3 outDiff = currDiff;
    float outDiffHistLen = 1.0;
    float outFastLum = currLum;

    if (allowTemporal)
    {
        const float2 posPrevDiff = (float2(regPix) + 0.5 + jitterDelta) + motion.xy * float2(float(width), float(height));
        const float2 posLd = floor(posPrevDiff - 0.5);
        const float2 subpix = frac(posPrevDiff - 0.5 - posLd);
        const int2 off[4] = { int2(0, 0), int2(1, 0), int2(0, 1), int2(1, 1) };
        const float bWeights[4] = {
            (1.0 - subpix.x) * (1.0 - subpix.y),
            subpix.x * (1.0 - subpix.y),
            (1.0 - subpix.x) * subpix.y,
            subpix.x * subpix.y
        };

        float3 histDiff = (float3)0.0;
        float3 momAcc = (float3)0.0;
        float wAcc = 0.0;
        const float motionZ = (depthCurr < 0.0) ? -motion.z : motion.z;
        const float relTol = lerp(0.10, 0.35, grazing);

        [unroll]
        for (int i = 0; i < 4; i++)
        {
            const int2 p = int2(posLd) + off[i];
            if (p.x < 0 || p.y < 0 || p.x >= width || p.y >= height)
            {
                continue;
            }
            const int2 pCb = getCheckerboardPix(p);
            const float dPrev = g_upViewDepthPrev.Load(int3(pCb, 0)).r;
            if (!(abs(dPrev) <= globalUniform.rayLength) || (depthCurr * dPrev) <= 0.0)
            {
                continue;
            }
            const float3 posPrev = g_upSurfacePositionPrev.Load(int3(pCb, 0)).xyz;
            const float3 gNormPrev = decodeNormal(g_upNormalGeometryPrev.Load(int3(pCb, 0)).r);
            const float distD = abs(depthCurr - dPrev + motionZ) / max(abs(depthCurr), 1e-4) * ((depthCurr < 0.0) ? 0.25 : 1.0);
            const float pDist = abs(dot(surfPos - posPrev, surfGeoNorm)) / max(abs(depthCurr), 0.25);
            if ((!validPrimary || pDist < (isDynamic ? 0.06 : 0.035)) &&
                distD < (validPrimary ? relTol : 0.10) &&
                dot(surfGeoNorm, gNormPrev) > (isDynamic ? 0.55 : 0.80))
            {
                const float w = bWeights[i];
                histDiff += decodeE5B9G9R9(g_upPrevDiffuse.Load(int3(p, 0)).r) * w;
                momAcc += g_upPrevMoments.Load(int3(p, 0)).xyz * w;
                wAcc += w;
            }
        }

        if (wAcc > 1e-4)
        {
            histDiff /= wAcc;
            momAcc /= wAcc;
            const float histLenAcc = momAcc.x;
            const float histLum = getLuminance(histDiff);
            const float prevFast = (histLenAcc >= 0.5) ? momAcc.y : histLum;
            const float prevSlow = (histLenAcc >= 0.5) ? momAcc.z : histLum;
            outFastLum = lerp(prevFast, currLum, 0.55);

            const float refCurrHi = hasTapBounds ? max(currLum, getLuminance(diffMax)) : currLum;
            const float dropRatio = (histLum > refCurrHi)
                ? saturate((histLum - refCurrHi) / max(histLum, 0.03))
                : 0.0;
            const bool surfDirty = q2LightVolumeIsPointDirty(surfPos, 0.35);
            const float fastForGrad = (!surfDirty && outFastLum > prevSlow) ? prevFast : outFastLum;
            const float fastGrad = abs(fastForGrad - prevSlow) / max(max(fastForGrad, prevSlow), 0.04);
            const float riseConf = surfDirty
                ? currLum
                : max(hasTapBounds ? getLuminance(diffMin) : 0.0, min(prevFast, currLum));
            const float riseRatio = (riseConf > histLum)
                ? saturate((riseConf - histLum) / max(riseConf, 0.05))
                : 0.0;

            float antilag = max(
                smoothstep(0.16, 0.50, dropRatio),
                max(smoothstep(0.22, 0.62, fastGrad), smoothstep(0.24, 0.68, riseRatio)));
            if (surfDirty)
            {
                antilag = max(antilag, smoothstep(0.08, 0.30, max(dropRatio, riseRatio)));
            }

            if (antilag < 0.35 && wAcc > 0.5 && histLenAcc >= 4.0 &&
                hasTapBounds && globalUniform.antiFireflyEnabled != 0u)
            {
                currDiff = min(currDiff, max(histDiff * 3.5 + 0.08, diffMax));
            }

            outDiffHistLen = min(histLenAcc * pow(1.0 - antilag, 4.0) + 1.0, 16.0);
            const float alphaDiff = lerp(max(1.0 / outDiffHistLen, 1.0 / 16.0), 1.0, antilag);
            outDiff = lerp(histDiff, currDiff, alphaDiff);
        }
    }

    const float3 cleanDiff = all(isfinite(outDiff)) ? max(outDiff, (float3)0.0) : (float3)0.0;
    const float diffLum = getLuminance(cleanDiff);
    const float cleanFast = isfinite(outFastLum) ? max(outFastLum, 0.0) : (isfinite(diffLum) ? diffLum : 0.0);
    const float cleanSlow = isfinite(diffLum) ? diffLum : 0.0;
    g_upOutDiffuse[regPix] = uint4(encodeE5B9G9R9(cleanDiff), 0u, 0u, 0u);
    g_upOutMoments[regPix] = float4(outDiffHistLen, cleanFast, cleanSlow, 0.0);
}
