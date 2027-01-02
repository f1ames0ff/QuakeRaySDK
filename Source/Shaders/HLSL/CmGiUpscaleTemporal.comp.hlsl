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
// Full-resolution Wave 3 bilateral 3x3 upscale, bent-normal SH evaluation
// (with LightVolume octahedral fallback), and trust-gated temporal accumulation
// for Final Gather diffuse GI.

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

// Cooperative 6x6 FG grid tile per 8x8 pixel workgroup (for step in {2, 4}, baseFg spans <= 4x4 + 1px border).
groupshared float  s_fgDepth[6][6];
groupshared uint   s_fgFlags[6][6];
groupshared uint   s_fgRegPix[6][6];
groupshared float3 s_fgPos[6][6];
groupshared uint   s_fgGeoNorm[6][6];
groupshared float4 s_fgShR[6][6];
groupshared float4 s_fgShG[6][6];
groupshared float4 s_fgShB[6][6];

void preloadGiFgTile(const uint3 groupID, const uint groupIndex, const int step, const int2 maxFg, const int width, const int height)
{
    if (groupIndex >= 36u)
    {
        return;
    }

    const int2 minFg = (int2(groupID.xy) * 8) / step - int2(1, 1);
    const int ly = int(groupIndex / 6u);
    const int lx = int(groupIndex % 6u);
    const int2 tapFg = minFg + int2(lx, ly);

    if (tapFg.x < 0 || tapFg.y < 0 || tapFg.x > maxFg.x || tapFg.y > maxFg.y)
    {
        s_fgFlags[ly][lx] = 0u;
        return;
    }

    const float2 tapMeta = g_upDiffuseMeta.Load(int3(tapFg, 0)).xy;
    if (tapMeta.y < 0.5)
    {
        s_fgFlags[ly][lx] = 0u;
        return;
    }

    const int2 tapReg = q2FgSampleCoord(tapFg, step, globalUniform.frameId, width, height);
    const int2 tapCb = getCheckerboardPix(tapReg);
    const float tapDepth = g_upViewDepth.Load(int3(tapCb, 0)).r;
    if (!(abs(tapDepth) <= globalUniform.rayLength))
    {
        s_fgFlags[ly][lx] = 0u;
        return;
    }

    const float4 tapPosEnc = g_upSurfacePosition.Load(int3(tapCb, 0));
    const uint tapFlags = asuint(tapPosEnc.a);
    uint packedFlags = 1u;
    if ((tapFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC)) != 0u)
    {
        packedFlags |= 2u;
    }
    if ((tapFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u)
    {
        packedFlags |= 4u;
    }
    if ((tapFlags & SURFACE_FLAG_MOVABLE) != 0u)
    {
        packedFlags |= 8u;
    }

    const float tapPomDist = max(g_upMotion.Load(int3(tapCb, 0)).w, 0.0);
    const float3 tapRayDir = safeNormalize(getRayDir(getPixelUVWithJitter(tapReg)));
    const float3 tapPos = (tapDepth > 0.0)
        ? (globalUniform.cameraPosition.xyz + tapRayDir * max(tapDepth - tapPomDist, 1e-4))
        : tapPosEnc.xyz;

    s_fgDepth[ly][lx] = tapDepth;
    s_fgFlags[ly][lx] = packedFlags;
    s_fgRegPix[ly][lx] = (uint(tapReg.x) & 0xFFFFu) | (uint(tapReg.y) << 16);
    s_fgPos[ly][lx] = tapPos;
    s_fgGeoNorm[ly][lx] = g_upNormalGeometry.Load(int3(tapCb, 0)).r;
    s_fgShR[ly][lx] = g_upDiffuseShR.Load(int3(tapFg, 0));
    s_fgShG[ly][lx] = g_upDiffuseShG.Load(int3(tapFg, 0));
    s_fgShB[ly][lx] = g_upDiffuseShB.Load(int3(tapFg, 0));
}

[numthreads(8, 8, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID, uint3 groupID : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    const int width = int(globalUniform.renderWidth);
    const int height = int(globalUniform.renderHeight);
    const int step = q2FgGridStep(globalUniform.finalGatherParams.y);
    const int2 gridDim = q2FgGridDim(width, height, step);
    const int2 maxFg = max(gridDim - int2(1, 1), int2(0, 0));

    preloadGiFgTile(groupID, groupIndex, step, maxFg, width, height);
    GroupMemoryBarrierWithGroupSync();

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
    const float4 motion = g_upMotion.Load(int3(cbPix, 0));
    const float geomDepthCurr = max(depthCurr - max(motion.w, 0.0), 1e-4);
    const float3 primaryRayDir = safeNormalize(getRayDir(getPixelUVWithJitter(regPix)));
    const float3 surfPos = (depthCurr > 0.0)
        ? (globalUniform.cameraPosition.xyz + primaryRayDir * geomDepthCurr)
        : surfPosEnc.xyz;
    const uint surfFlags = asuint(surfPosEnc.a);
    const bool isDynamic = (surfFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC)) != 0u;
    const bool isMovable = (surfFlags & SURFACE_FLAG_MOVABLE) != 0u;
    const bool isFirstPerson = (surfFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u;
    const bool isMovingEntity = isDynamic || isMovable;
    const float4 viewDirAndDist = g_upViewDirection.Load(int3(cbPix, 0));
    const float3 viewDir = (depthCurr > 0.0) ? primaryRayDir : safeNormalize(viewDirAndDist.xyz);

    const float ndotvGeo = abs(dot(surfGeoNorm, viewDir));
    const float grazing = smoothstep(0.45, 0.10, ndotvGeo);
    const float planeTol = max(abs(depthCurr) * (isDynamic ? 0.06 : lerp(0.035, 0.10, grazing)), 0.03);

    const int2 minFg = (int2(groupID.xy) * 8) / step - int2(1, 1);
    const float2 fgCont = (float2(regPix) + 0.5) / float(step) - 0.5;
    const int2 baseFg = clamp(int2(floor(fgCont + 0.5)), int2(0, 0), maxFg);
    const int regSplitParity = isRegularPixOdd(regPix);
    const bool isSplitSurface = (depthCurr < 0.0);

    float4 sumShR = (float4)0.0;
    float4 sumShG = (float4)0.0;
    float4 sumShB = (float4)0.0;
    float sumDiffW = 0.0;
    float sumDiffWSq = 0.0;
    int validTapCount = 0;

    float3 evalN = surfNorm;
    if (globalUniform.ssdoParams.x > 0.5 && depthCurr > 0.0)
    {
        const float bentWeight = saturate(globalUniform.ssdoParams.y) *
                                 (isDynamic ? (1.0 - smoothstep(1.5, 5.0, depthCurr)) : 1.0);
        if (bentWeight > 1e-3)
        {
            const float4 ssdoVal = g_upSsdoHistory.Load(int3(regPix, 0));
            const float3 bentN = safeNormalize(ssdoVal.xyz);
            if (all(isfinite(bentN)) && dot(bentN, bentN) > 0.5)
            {
                evalN = safeNormalize(lerp(surfNorm, bentN, bentWeight));
            }
        }
    }

    float3 diffMin = (float3)1e9;
    float3 diffMax = (float3)0.0;
    const float sigmaPx = max(float(step) * 1.15, 1.0);

    [unroll]
    for (int dy = -1; dy <= 1; dy++)
    {
        [unroll]
        for (int dx = -1; dx <= 1; dx++)
        {
            const int2 tapFg = baseFg + int2(dx, dy);
            if (tapFg.x < 0 || tapFg.y < 0 || tapFg.x > maxFg.x || tapFg.y > maxFg.y)
            {
                continue;
            }
            const int2 localFg = tapFg - minFg;
            const uint packedFlags = s_fgFlags[localFg.y][localFg.x];
            if ((packedFlags & 1u) == 0u)
            {
                continue;
            }
            const uint packedReg = s_fgRegPix[localFg.y][localFg.x];
            const int2 tapReg = int2(int(packedReg & 0xFFFFu), int(packedReg >> 16));
            if (isSplitSurface && isRegularPixOdd(tapReg) != regSplitParity)
            {
                continue;
            }

            const float tapDepth = s_fgDepth[localFg.y][localFg.x];
            if ((depthCurr * tapDepth) <= 0.0)
            {
                continue;
            }

            const bool tapIsDynamic = (packedFlags & 2u) != 0u;
            const bool tapIsFirstPerson = (packedFlags & 4u) != 0u;
            const bool tapIsMovable = (packedFlags & 8u) != 0u;
            if (tapIsDynamic != isDynamic || tapIsFirstPerson != isFirstPerson || tapIsMovable != isMovable)
            {
                continue;
            }

            const float3 tapPos = s_fgPos[localFg.y][localFg.x];
            const float tapPlaneErr = abs(dot(tapPos - surfPos, surfGeoNorm));
            if (tapPlaneErr > planeTol)
            {
                continue;
            }

            const float3 tapGeoNorm = decodeNormal(s_fgGeoNorm[localFg.y][localFg.x]);
            const float geoDot = saturate(dot(surfGeoNorm, tapGeoNorm));
            if (geoDot <= (isDynamic ? 0.35 : 0.45))
            {
                continue;
            }

            const float geoDot2 = geoDot * geoDot;
            const float geoDot4 = geoDot2 * geoDot2;
            const float wNorm = isDynamic ? geoDot4 : (geoDot4 * geoDot4);
            const float2 deltaPx = float2(regPix - tapReg);
            const float wDiff = exp(
                -square(tapPlaneErr / max(planeTol * 0.5, 1e-3)) -
                0.5 * dot(deltaPx, deltaPx) / (sigmaPx * sigmaPx)) * wNorm;
            if (wDiff <= 1e-5)
            {
                continue;
            }

            const float4 tapShR = s_fgShR[localFg.y][localFg.x];
            const float4 tapShG = s_fgShG[localFg.y][localFg.x];
            const float4 tapShB = s_fgShB[localFg.y][localFg.x];
            sumShR += tapShR * wDiff;
            sumShG += tapShG * wDiff;
            sumShB += tapShB * wDiff;
            sumDiffW += wDiff;
            sumDiffWSq += wDiff * wDiff;
            validTapCount++;

            const float3 tapRgb = q2FgEvalRgbSH(tapShR, tapShG, tapShB, evalN);
            diffMin = min(diffMin, tapRgb);
            diffMax = max(diffMax, tapRgb);
        }
    }

    const bool hasValidTaps = (sumDiffW > 1e-4);
    const bool hasConsensusBounds = (validTapCount >= 3);
    const float effTaps = (sumDiffWSq > 1e-10) ? ((sumDiffW * sumDiffW) / sumDiffWSq) : 0.0;
    float dirtyMode = 0.0;
    const float dirtyWeight = isMovingEntity
        ? q2LightVolumeLightDirtyWeight(surfPos, 0.15, 0.50, dirtyMode)
        : q2LightVolumePointDirtyWeight(surfPos, 0.15, 0.50, dirtyMode);
    const bool surfDirty = (dirtyWeight > 1e-3);

    float3 currDiff = (float3)0.0;
    if (hasValidTaps)
    {
        const float invDiffW = 1.0 / sumDiffW;
        currDiff = q2FgEvalRgbSH(sumShR * invDiffW, sumShG * invDiffW, sumShB * invDiffW, evalN);
    }
    else
    {
        float3 fallbackIrr = (float3)0.0;
        if (isDynamic)
        {
            q2EvaluateLightVolumeIrradianceGeo(surfPos, evalN, surfGeoNorm, fallbackIrr);
        }
        else
        {
            q2SampleLightVolumeOctahedralGeo(surfPos, evalN, surfGeoNorm, -viewDir, fallbackIrr);
        }
        currDiff = max(fallbackIrr * (1.0 / M_PI), (float3)0.0);
    }

    if (isDynamic && depthCurr > 0.0 && hasValidTaps)
    {
        float3 lvIrr = (float3)0.0;
        if (q2EvaluateLightVolumeIrradianceGeo(surfPos, evalN, surfGeoNorm, lvIrr))
        {
            const float3 lvDiff = max(lvIrr * (1.0 / M_PI), (float3)0.0);
            if (dirtyWeight < 0.999)
            {
                const bool afDyn = (globalUniform.antiFireflyEnabled != 0u);
                const float3 lvCap = lvDiff * (afDyn ? 1.65 : 2.10) + (float3)(afDyn ? 0.015 : 0.025);
                const float3 lvExcess = max(currDiff - lvCap, (float3)0.0);
                const float3 lvClamped = min(currDiff, lvCap) + lvExcess / (1.0 + lvExcess / max(lvCap, (float3)0.015));
                currDiff = lerp(lvClamped, currDiff, dirtyWeight);
            }
            float dynDistT = smoothstep(3.0, 8.0, depthCurr) * lerp(0.85, 0.35, dirtyWeight);
            const float currFgLum = getLuminance(currDiff);
            const float lvLum = getLuminance(lvDiff);
            if (lvLum > currFgLum * 2.0 + 0.002)
            {
                const float darkGate = smoothstep(0.0, 0.04, currFgLum / max(lvLum, 1e-4));
                dynDistT *= saturate((currFgLum * 2.0 + 0.02 * darkGate) / max(lvLum, 1e-4));
            }
            currDiff = lerp(currDiff, lvDiff, dynDistT);
        }
    }

    if (!all(isfinite(currDiff)))
    {
        currDiff = (float3)0.0;
    }

    // Temporal accumulation (Mattausch diffuse GI with trust-gated antilag and spike clamping)
    const bool allowTemporal = (g_giUpscalePush.historyReset == 0u) && (globalUniform.restirParams.z == 0u);
    const bool validPrimary = (depthCurr > 1e-4) && (dot(surfGeoNorm, surfGeoNorm) > 0.5);

    const float2 jitterDelta = float2(
        globalUniform.jitterX - globalUniform.jitterPrevX,
        globalUniform.jitterY - globalUniform.jitterPrevY);

    float currLum = getLuminance(currDiff);
    float3 outDiff = currDiff;
    float outDiffHistLen = 1.0;
    float outFastLum = currLum;

    if (allowTemporal)
    {
        const int2 histFieldMin = int2(0, 0);
        const int2 histFieldMax = int2(width, height);
        const int centerParity = (regPix.x + regPix.y) & 1;
        const float2 posPrevDiff =
            (float2(regPix) + 0.5 + jitterDelta) + motion.xy * float2(float(width), float(height));
        const float2 posLd = floor(posPrevDiff - 0.5);
        const float2 subpix = frac(posPrevDiff - 0.5 - posLd);
        const float bWeights[4] = {
            (1.0 - subpix.x) * (1.0 - subpix.y),
            subpix.x * (1.0 - subpix.y),
            (1.0 - subpix.x) * subpix.y,
            subpix.x * subpix.y
        };
        const int2 basePrev = isSplitSurface ? (int2(floor(posPrevDiff)) - int2(1, 1)) : int2(posLd);
        const int tapSide = isSplitSurface ? 3 : 2;
        const int tapCount = tapSide * tapSide;

        float3 histDiff = (float3)0.0;
        float3 momAcc = (float3)0.0;
        float wAcc = 0.0;
        const float motionZ = isSplitSurface ? -motion.z : motion.z;
        const bool useMotionPosPrev = isMovingEntity && validPrimary && !isSplitSurface && (geomDepthCurr + motionZ) > 1e-4;
        const float3 expectedPosPrev = useMotionPosPrev
            ? getPrevWorldPosFromMotion(getPixelUVWithJitter(regPix) + motion.xy, geomDepthCurr + motionZ)
            : surfPos;
        const float relTol = lerp(0.10, 0.35, grazing);
        const float minGeoDot = isMovingEntity ? 0.35 : (isSplitSurface ? 0.70 : 0.80);

        for (int i = 0; i < tapCount; i++)
        {
            const int2 p = basePrev + int2(i % tapSide, i / tapSide);
            if (p.x < histFieldMin.x || p.y < histFieldMin.y || p.x >= histFieldMax.x || p.y >= histFieldMax.y)
            {
                continue;
            }
            if (isSplitSurface && (((p.x + p.y) & 1) != centerParity))
            {
                continue;
            }
            const int2 pCb = p;
            const int2 pReg = p;
            const float dPrev = g_upViewDepthPrev.Load(int3(pCb, 0)).r;
            if (!(abs(dPrev) <= globalUniform.rayLength) || (depthCurr * dPrev) <= 0.0)
            {
                continue;
            }
            const float4 posPrevEnc = g_upSurfacePositionPrev.Load(int3(pCb, 0));
            const uint prevFlags = asuint(posPrevEnc.a);
            const bool prevIsDynamic = (prevFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC)) != 0u;
            const bool prevIsFirstPerson = (prevFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u;
            const bool prevIsMovable = (prevFlags & SURFACE_FLAG_MOVABLE) != 0u;
            if ((prevIsFirstPerson != isFirstPerson) ||
                (prevIsMovable != isMovable) ||
                (isDynamic && !prevIsDynamic) ||
                (!isSplitSurface && !isDynamic && prevIsDynamic))
            {
                continue;
            }
            const float3 posPrev = posPrevEnc.xyz;
            const float3 gNormPrev = decodeNormal(g_upNormalGeometryPrev.Load(int3(pCb, 0)).r);
            const float distD = abs(depthCurr - dPrev + motionZ) / max(abs(depthCurr), 1e-4) * (isSplitSurface ? 0.25 : 1.0);
            const float pDist = abs(dot(expectedPosPrev - posPrev, surfGeoNorm)) / max(abs(depthCurr), 0.25);
            const float maxPDist = isMovingEntity ? 0.08 : 0.035;
            const float maxDistD = isMovingEntity ? max(relTol, 0.22) : (validPrimary ? relTol : 0.10);
            if ((!validPrimary || pDist < maxPDist) &&
                distD < maxDistD &&
                dot(surfGeoNorm, gNormPrev) > minGeoDot)
            {
                float w;
                if (isSplitSurface)
                {
                    const float2 d = (float2(p) + 0.5) - posPrevDiff;
                    w = max(0.0, 1.0 - 0.5 * abs(d.x)) * max(0.0, 1.0 - 0.5 * abs(d.y));
                }
                else
                {
                    w = bWeights[i];
                }
                if (w > 1e-4)
                {
                    histDiff += decodeE5B9G9R9(g_upPrevDiffuse.Load(int3(pReg, 0)).r) * w;
                    momAcc += g_upPrevMoments.Load(int3(pReg, 0)).xyz * w;
                    wAcc += w;
                }
            }
        }

        if (isMovingEntity && wAcc <= 1e-4)
        {
            const int2 rescueBase = int2(round(posPrevDiff - 0.5));
            const int2 rescueOff[4] = { int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1) };
            [unroll]
            for (int r = 0; r < 4; r++)
            {
                const int2 p = rescueBase + rescueOff[r];
                if (p.x < histFieldMin.x || p.y < histFieldMin.y || p.x >= histFieldMax.x || p.y >= histFieldMax.y)
                {
                    continue;
                }
                if (isSplitSurface && (((p.x + p.y) & 1) != centerParity))
                {
                    continue;
                }
                const int2 pCb = p;
                const int2 pReg = p;
                const float dPrev = g_upViewDepthPrev.Load(int3(pCb, 0)).r;
                if (!(abs(dPrev) <= globalUniform.rayLength) || (depthCurr * dPrev) <= 0.0)
                {
                    continue;
                }
                const float4 posPrevEnc = g_upSurfacePositionPrev.Load(int3(pCb, 0));
                const uint prevFlags = asuint(posPrevEnc.a);
                const bool prevIsDynamic = (prevFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC)) != 0u;
                const bool prevIsFirstPerson = (prevFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u;
                const bool prevIsMovable = (prevFlags & SURFACE_FLAG_MOVABLE) != 0u;
                if (prevIsDynamic != isDynamic || prevIsMovable != isMovable || prevIsFirstPerson != isFirstPerson)
                {
                    continue;
                }
                const float3 gNormPrev = decodeNormal(g_upNormalGeometryPrev.Load(int3(pCb, 0)).r);
                const float distD = abs(depthCurr - dPrev + motionZ) / max(abs(depthCurr), 1e-4) * (isSplitSurface ? 0.25 : 1.0);
                if (distD < 0.22 && dot(surfGeoNorm, gNormPrev) > 0.25)
                {
                    histDiff += decodeE5B9G9R9(g_upPrevDiffuse.Load(int3(pReg, 0)).r);
                    momAcc += g_upPrevMoments.Load(int3(pReg, 0)).xyz;
                    wAcc += 1.0;
                }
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

            const float motionPx = length(motion.xy * float2(float(width), float(height)));
            const bool dynMoving = isDynamic && (motionPx > 0.75);
            const float activeWeight = dynMoving ? 1.0 : dirtyWeight;
            const bool activeChange = (activeWeight > 1e-3);
            const bool af = (globalUniform.antiFireflyEnabled != 0u);

            const float activeSunBounce = (globalUniform.directionalLightExists != 0u)
                ? max(globalUniform.sunBounce.z, 0.0)
                : 0.0;
            float3 lvAmbientDiff = (float3)0.0;
            float lvAmbientLum = 0.0;
            bool hasLvAmbient = false;
            if (!dynMoving && !isMovingEntity && globalUniform.lightVolumeParams.x > 0.0)
            {
                float3 lvAmbIrr = (float3)0.0;
                if (q2SampleLightVolumeOctahedralGeo(surfPos, evalN, surfGeoNorm, -viewDir, lvAmbIrr))
                {
                    lvAmbientDiff = max(lvAmbIrr * (1.0 / M_PI), (float3)0.0) * 0.92;
                    lvAmbientLum = getLuminance(lvAmbientDiff);
                    hasLvAmbient = true;
                }
            }
            const bool probeStaleHere = q2LightVolumeIsProbeHistoryStale(surfPos, 1.5);
            uint dirtyMinFrame = 0u;
            const bool isFirstScreenStaleFrame =
                surfDirty && (dirtyMode > 1.5) &&
                q2LightVolumeGetDirtyMinFrame(surfPos, 0.50, dirtyMinFrame) &&
                (dirtyMinFrame >= globalUniform.frameId);
            const int surfCascade = q2LightVolumeFindCascade(surfPos);
            const int scheduledCascade = int(max(q2LightVolumeLocal[0].z, 0.0) + 0.5);
            const bool cascadeUnflushedThisFrame =
                isFirstScreenStaleFrame && (surfCascade >= 0) && (surfCascade != scheduledCascade);
            if (!activeChange)
            {
                // Stationary surface with no nearby dirty light or moving occluder AABB:
                // disable luminance drop/rise antilag so sparse 1-spp Final Gather hits on
                // small non-NEE emissive strips integrate smoothly instead of popping hollow rings.
                const float minSpikeHist = af ? 1.5 : (isMovingEntity ? 2.0 : 4.0);
                if (wAcc > 0.2 && histLenAcc >= minSpikeHist)
                {
                    const float warmT = saturate((histLenAcc - 1.5) / 4.5);
                    const float steadyMult = isSplitSurface ? (af ? 1.24 : 1.55) : (af ? 1.28 : (isMovingEntity ? 1.45 : 1.80));
                    const float spikeMult = lerp(af ? 1.80 : (isMovingEntity ? 1.95 : 2.25), steadyMult, warmT);
                    const float refHistForSpike = (!isMovingEntity && hasLvAmbient && !probeStaleHere)
                        ? max(histLum, lvAmbientLum)
                        : histLum;
                    const float baseSpikeBias = max(refHistForSpike * 0.10, af ? 0.0010 : (isMovingEntity ? 0.003 : 0.004));
                    const float sunSpikeAllowance = activeSunBounce * 0.35;
                    const float spikeBias = (activeSunBounce > 0.0)
                        ? max(baseSpikeBias, min(sunSpikeAllowance, refHistForSpike * 4.0 + sunSpikeAllowance * 0.25))
                        : baseSpikeBias;
                    const float spikeCap = refHistForSpike * spikeMult + spikeBias;
                    if (currLum > spikeCap && currLum > 1e-6)
                    {
                        const float excess = currLum - spikeCap;
                        const float baseKneeGain = af ? lerp(0.40, 0.25, warmT) : 0.45;
                        const float kneeGain = (activeSunBounce > 0.0 && currLum <= activeSunBounce)
                            ? max(baseKneeGain, 0.65)
                            : baseKneeGain;
                        const float softLum = spikeCap + (excess * spikeCap * kneeGain) / (excess + spikeCap * 1.5);
                        currDiff *= (softLum / currLum);
                        currLum = softLum;
                    }
                }

                outFastLum = lerp(prevFast, currLum, 0.25);
                const float maxHistLen = isSplitSurface ? 32.0 : (isMovingEntity ? 20.0 : (af ? 40.0 : 32.0));
                if (!hasValidTaps)
                {
                    outDiffHistLen = min(histLenAcc + 0.25, maxHistLen);
                    const float alphaDiff = min(max(1.0 / outDiffHistLen, 1.0 / maxHistLen), 0.06);
                    outDiff = lerp(histDiff, currDiff, alphaDiff);
                }
                else
                {
                    float stationaryMaxHist = maxHistLen;
                    const float stationaryRefHi = hasConsensusBounds
                        ? max(currLum, max(prevFast, getLuminance(diffMax)))
                        : max(currLum, prevFast);
                    if (!isSplitSurface && !isMovingEntity && histLenAcc >= 6.0 &&
                        histLum > stationaryRefHi * 2.5 + 0.025 &&
                        hasLvAmbient)
                    {
                        const float lvStatLum = lvAmbientLum * (1.0 / 0.92);
                        if (histLum > lvStatLum * 1.8 + 0.025)
                        {
                            const float staleT = saturate((histLum - max(stationaryRefHi * 2.5, lvStatLum * 1.8) - 0.025) /
                                                          max(histLum, 0.05));
                            stationaryMaxHist = lerp(maxHistLen, 6.0, staleT);
                        }
                    }
                    outDiffHistLen = min(histLenAcc + 1.0, stationaryMaxHist);
                    const float alphaDiff = max(1.0 / outDiffHistLen, 1.0 / stationaryMaxHist);
                    outDiff = lerp(histDiff, currDiff, alphaDiff);
                }
            }
            else
            {
                const float3 lvFloorDiff = (!dynMoving && !isMovingEntity && hasLvAmbient && !cascadeUnflushedThisFrame)
                    ? lvAmbientDiff
                    : (float3)0.0;
                const float lvFloorLum = getLuminance(lvFloorDiff);

                const float tapTrust = hasValidTaps ? saturate((effTaps - 1.25) / 2.75) : 0.0;
                const float rawCurrLum = currLum;
                const float minTapLum = hasConsensusBounds ? getLuminance(diffMin) : min(prevFast, rawCurrLum);
                const float riseTapLum = (surfDirty && hasConsensusBounds && activeSunBounce > 0.0)
                    ? min(rawCurrLum, max(minTapLum, prevFast))
                    : minTapLum;
                const float riseConf = (surfDirty && !af && histLum < 0.015)
                    ? rawCurrLum
                    : (hasConsensusBounds ? min(riseTapLum, surfDirty ? rawCurrLum : min(prevFast, rawCurrLum)) : 0.0);
                const float riseMult = af ? 1.25 : 1.22;
                const float riseBias = af ? 0.004 : 0.006;
                const bool riseTriggered = surfDirty
                    ? (riseConf > histLum * riseMult + riseBias)
                    : (riseConf > histLum * 1.15 + 0.006);
                const float riseRatio = riseTriggered
                    ? saturate((riseConf - histLum) / max(riseConf, 0.04))
                    : 0.0;

                const float spikeMult = isSplitSurface ? lerp(1.35, 1.85, tapTrust) : lerp(1.55, 2.35, tapTrust);
                const float refHistForSpike = max(histLum, lvFloorLum);
                const float baseSpikeBias = max(refHistForSpike * 0.15, af ? 0.0018 : 0.010);
                const float sunSpikeAllowance = activeSunBounce * 0.35;
                const float spikeBias = (activeSunBounce > 0.0)
                    ? max(baseSpikeBias, min(sunSpikeAllowance, refHistForSpike * 4.0 + sunSpikeAllowance * 0.25))
                    : baseSpikeBias;
                const float histSpikeCap = refHistForSpike * spikeMult + spikeBias;
                const float consensusCap = minTapLum * (af ? 1.60 : 1.85) + spikeBias;
                const float spikeCap = lerp(histSpikeCap, max(histSpikeCap, consensusCap), dirtyWeight);
                if ((riseRatio * dirtyWeight) < 0.40 && wAcc > 0.2 && histLenAcc >= 2.0)
                {
                    if (currLum > spikeCap && currLum > 1e-6)
                    {
                        const float excess = currLum - spikeCap;
                        const float kneeGain = (activeSunBounce > 0.0 && currLum <= activeSunBounce)
                            ? 0.65
                            : 0.60;
                        const float kneeDenom = (activeSunBounce > 0.0) ? 1.5 : 2.0;
                        const float softLum = spikeCap + (excess * spikeCap * kneeGain) / (excess + spikeCap * kneeDenom);
                        currDiff *= (softLum / currLum);
                        currLum = softLum;
                    }
                }

                const float refCurrHi = hasConsensusBounds ? max(currLum, getLuminance(diffMax)) : currLum;
                const float refDropHi = max(refCurrHi, lvFloorLum);
                const float dropRatio = (histLum > refDropHi)
                    ? saturate((histLum - refDropHi) / max(histLum, af ? 0.040 : 0.030))
                    : 0.0;
                const float candFast = lerp(prevFast, currLum, 0.55);
                outFastLum = candFast;
                const float effCandFast = (!dynMoving && !isMovingEntity && !cascadeUnflushedThisFrame)
                    ? max(candFast, min(prevSlow, lvFloorLum))
                    : candFast;
                const float fastGrad = abs(effCandFast - prevSlow) / max(max(effCandFast, prevSlow), 0.04);

                const float nbSpanLum = hasConsensusBounds ? getLuminance(max(diffMax - diffMin, (float3)0.0)) : 0.0;
                const float coherentNb = hasConsensusBounds
                    ? smoothstep(2.0, 0.45, nbSpanLum / max((isSplitSurface ? currLum : max(currLum, histLum)), 0.005))
                    : ((!isSplitSurface && hasValidTaps && dropRatio > 0.35) ? 1.0 : 0.0);
                const float effectiveTapTrust = (!isSplitSurface && hasValidTaps && dropRatio > 0.45)
                    ? max(tapTrust, smoothstep(0.40, 0.70, dropRatio) * 0.75)
                    : tapTrust;
                const float rawAntilag = max(
                    smoothstep(0.18, 0.52, dropRatio),
                    max(smoothstep(0.24, 0.65, fastGrad), smoothstep(0.26, 0.68, riseRatio)));
                const float dynDropCap = lerp(0.22, 0.85, smoothstep(0.25, 0.65, dropRatio));
                const float nonDirtyCap = isSplitSurface ? 0.12 : (isDynamic ? dynDropCap : 0.90);
                float antilag = min(rawAntilag * effectiveTapTrust * coherentNb, nonDirtyCap) * activeWeight;
                if (surfDirty)
                {
                    const float dirtyDropRatio = (histLum > refDropHi)
                        ? saturate((histLum - refDropHi) / max(histLum, af ? 0.010 : 0.004))
                        : 0.0;
                    const float dropCap = af
                        ? lerp(0.18, 1.0, smoothstep(0.035, 0.22, histLum))
                        : lerp(0.35, 1.0, smoothstep(0.010, 0.045, histLum));
                    const float riseCap = af
                        ? lerp(0.12, 1.0, smoothstep(0.080, 0.32, riseTapLum))
                        : 1.0;
                    const float modeCap = (dirtyMode >= 0.5) ? 1.0 : 0.65;
                    const float dirtyCoherence = max(
                        coherentNb,
                        smoothstep(0.62, 0.80, dirtyDropRatio) * (hasValidTaps ? 1.0 : 0.5));
                    const float dirtyDrop =
                        smoothstep(af ? 0.32 : 0.30, af ? 0.65 : 0.62, dirtyDropRatio) * dropCap * modeCap * dirtyCoherence;
                    const float dirtyRise =
                        smoothstep(af ? 0.38 : 0.35, af ? 0.72 : 0.68, riseRatio) * riseCap * modeCap * coherentNb * 0.75;
                    antilag = max(antilag, max(dirtyDrop, dirtyRise) * dirtyWeight * (hasValidTaps ? 1.0 : 0.5));
                }
                if (cascadeUnflushedThisFrame)
                {
                    antilag = min(antilag, 0.35);
                }

                const float baseMaxHist = isSplitSurface ? 32.0 : (isMovingEntity ? 20.0 : (af ? 40.0 : 32.0));
                const float dirtyMaxHist = isSplitSurface ? 24.0 : 16.0;
                const float maxHistLen = lerp(baseMaxHist, dirtyMaxHist, activeWeight);
                const float3 flushTarget = (!dynMoving && !isMovingEntity && !cascadeUnflushedThisFrame)
                    ? max(currDiff, lvFloorDiff)
                    : currDiff;
                if (!hasValidTaps && dirtyWeight < 0.5)
                {
                    const float clearDrop = (!isSplitSurface && histLum > max(currLum, lvFloorLum) * 2.5 + 0.015)
                        ? smoothstep(0.35, 0.70, dropRatio)
                        : 0.0;
                    outDiffHistLen = min(histLenAcc * (1.0 - clearDrop * 0.65) + 0.25, maxHistLen);
                    const float alphaDiff = max(
                        min(max(1.0 / outDiffHistLen, 1.0 / maxHistLen), 0.10),
                        clearDrop * 0.65);
                    outDiff = lerp(histDiff, flushTarget, alphaDiff);
                }
                else
                {
                    outDiffHistLen = min(histLenAcc * pow(1.0 - antilag, 4.0) + 1.0, maxHistLen);
                    const float baseAlpha = max(1.0 / outDiffHistLen, 1.0 / maxHistLen);
                    const float3 normalOut = lerp(histDiff, currDiff, baseAlpha);
                    const float excessAntilag = saturate((antilag - baseAlpha) / max(1.0 - baseAlpha, 1e-4));
                    outDiff = lerp(normalOut, flushTarget, excessAntilag);
                }
            }
        }
    }

    const float3 cleanDiff = all(isfinite(outDiff)) ? max(outDiff, (float3)0.0) : (float3)0.0;
    const float diffLum = getLuminance(cleanDiff);
    const float cleanFast = isfinite(outFastLum) ? max(outFastLum, 0.0) : (isfinite(diffLum) ? diffLum : 0.0);
    const float cleanSlow = isfinite(diffLum) ? diffLum : 0.0;
    g_upOutDiffuse[regPix] = uint4(encodeE5B9G9R9(cleanDiff), 0u, 0u, 0u);
    g_upOutMoments[regPix] = float4(outDiffHistLen, cleanFast, cleanSlow, 0.0);
}
