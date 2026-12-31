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
// Full-resolution Wave 3 Slice 2 Indirect Specular bilateral spatial reconstruction
// and virtual-parallax temporal accumulation (separated from Final Gather diffuse).

#define DESC_SET_SPEC_UPSCALE 0
#define DESC_SET_GLOBAL_UNIFORM 1
#include "ShaderCommonHLSLFunc.hlsli"
#include "BRDF.hlsli"
#include "FinalGatherCommon.hlsli"

struct SpecUpscalePush
{
    uint historyReset;
};
[[vk::push_constant]] ConstantBuffer<SpecUpscalePush> g_spPush;

[[vk::binding(0,  DESC_SET_SPEC_UPSCALE)]] Texture2D<float4> g_spRaw;
[[vk::binding(1,  DESC_SET_SPEC_UPSCALE)]] Texture2D<uint4>  g_spGiDiffuse;
[[vk::binding(2,  DESC_SET_SPEC_UPSCALE)]] Texture2D<uint4>  g_spNormal;
[[vk::binding(3,  DESC_SET_SPEC_UPSCALE)]] Texture2D<uint4>  g_spNormalGeometry;
[[vk::binding(4,  DESC_SET_SPEC_UPSCALE)]] Texture2D<float4> g_spMetallicRoughness;
[[vk::binding(5,  DESC_SET_SPEC_UPSCALE)]] Texture2D<float4> g_spSurfacePosition;
[[vk::binding(6,  DESC_SET_SPEC_UPSCALE)]] Texture2D<float4> g_spViewDirection;
[[vk::binding(7,  DESC_SET_SPEC_UPSCALE)]] Texture2D<float4> g_spThroughput;
[[vk::binding(8,  DESC_SET_SPEC_UPSCALE)]] Texture2D<float4> g_spMotion;
[[vk::binding(9,  DESC_SET_SPEC_UPSCALE)]] Texture2D<float4> g_spViewDepth;
[[vk::binding(10, DESC_SET_SPEC_UPSCALE)]] Texture2D<float4> g_spViewDepthPrev;
[[vk::binding(11, DESC_SET_SPEC_UPSCALE)]] Texture2D<uint4>  g_spNormalGeometryPrev;
[[vk::binding(12, DESC_SET_SPEC_UPSCALE)]] Texture2D<float4> g_spSurfacePositionPrev;
[[vk::binding(13, DESC_SET_SPEC_UPSCALE)]] Texture2D<uint4>  g_spIsSky;
[[vk::binding(14, DESC_SET_SPEC_UPSCALE)]] Texture2D<float4> g_spPrevSpecular;
[[vk::binding(15, DESC_SET_SPEC_UPSCALE)]] Texture2D<float4> g_spPrevMoments;

[[vk::binding(20, DESC_SET_SPEC_UPSCALE), vk::image_format("rgba16f")]] RWTexture2D<float4> g_spOutSpecular;
[[vk::binding(21, DESC_SET_SPEC_UPSCALE), vk::image_format("r11g11b10f")]] RWTexture2D<float4> g_spOutMoments;

// Cooperative 8x8 FG grid tile per 8x8 pixel workgroup (for step in {2, 4}, baseFg spans <= 4x4 + radius 2).
groupshared float  s_spDepth[8][8];
groupshared uint2  s_spFlagsReg[8][8];
groupshared float3 s_spPos[8][8];
groupshared uint2  s_spNormGeo[8][8];
groupshared float  s_spRough[8][8];
groupshared float4 s_spRaw[8][8];

void preloadSpecFgTile(const uint3 groupID, const uint3 groupThreadID, const int step, const int2 maxFg, const int width, const int height)
{
    const int ly = int(groupThreadID.y);
    const int lx = int(groupThreadID.x);
    if (step == 4 && (lx >= 6 || ly >= 6))
    {
        s_spFlagsReg[ly][lx] = uint2(0u, 0u);
        return;
    }
    const int2 minFg = (int2(groupID.xy) * 8) / step - int2(2, 2);
    const int2 tapFg = minFg + int2(lx, ly);

    if (tapFg.x < 0 || tapFg.y < 0 || tapFg.x > maxFg.x || tapFg.y > maxFg.y)
    {
        s_spFlagsReg[ly][lx] = uint2(0u, 0u);
        return;
    }

    const int2 tapReg = q2FgSampleCoord(tapFg, step, globalUniform.frameId, width, height);
    const int2 tapCb = getCheckerboardPix(tapReg);

    const float tapDepth = g_spViewDepth.Load(int3(tapCb, 0)).r;
    if (!(abs(tapDepth) <= globalUniform.rayLength) || (g_spThroughput.Load(int3(tapCb, 0)).a > 0.5))
    {
        s_spFlagsReg[ly][lx] = uint2(0u, 0u);
        return;
    }

    const float4 tapPosEnc = g_spSurfacePosition.Load(int3(tapCb, 0));
    const uint tapFlags = asuint(tapPosEnc.a);
    uint packedFlags = 1u;
    if ((tapFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u)
    {
        packedFlags |= 2u;
    }
    if ((tapFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC)) != 0u)
    {
        packedFlags |= 4u;
    }
    if ((tapFlags & SURFACE_FLAG_MOVABLE) != 0u)
    {
        packedFlags |= 8u;
    }
    if ((tapFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON_VIEWER)) != 0u)
    {
        packedFlags |= 16u;
    }

    const float tapPomDist = max(g_spMotion.Load(int3(tapCb, 0)).w, 0.0);
    const float3 tapRayDir = safeNormalize(getRayDir(getPixelUVWithJitter(tapReg)));
    const float3 tapPos = (tapDepth > 0.0)
        ? (globalUniform.cameraPosition.xyz + tapRayDir * max(tapDepth - tapPomDist, 1e-4))
        : tapPosEnc.xyz;

    s_spDepth[ly][lx] = tapDepth;
    s_spFlagsReg[ly][lx] = uint2(packedFlags, (uint(tapReg.x) & 0xFFFFu) | (uint(tapReg.y) << 16));
    s_spPos[ly][lx] = tapPos;
    s_spNormGeo[ly][lx] = uint2(g_spNormal.Load(int3(tapCb, 0)).r, g_spNormalGeometry.Load(int3(tapCb, 0)).r);
    s_spRough[ly][lx] = g_spMetallicRoughness.Load(int3(tapCb, 0)).y;
    s_spRaw[ly][lx] = g_spRaw.Load(int3(tapFg, 0));
}

bool spProjectStaticMotion(const float3 worldPos, out float2 outMotion)
{
    const float4 clipCur = mul(globalUniform.projection, mul(globalUniform.view, float4(worldPos, 1.0)));
    const float4 clipPrev = mul(globalUniform.projectionPrev, mul(globalUniform.viewPrev, float4(worldPos, 1.0)));
    if (clipCur.w <= 1e-4 || clipPrev.w <= 1e-4)
    {
        outMotion = (float2)0.0;
        return false;
    }

    const float2 screenCur = (clipCur.xy / clipCur.w) * 0.5 + 0.5;
    const float2 screenPrev = (clipPrev.xy / clipPrev.w) * 0.5 + 0.5;
    outMotion = screenPrev - screenCur;
    return true;
}

float2 spProjectAnisoAxis(const float3 surfPos, const float3 surfNorm, const float3 surfGeoNorm,
                          const float3 viewDir, const float2 viewSize)
{
    const float3 axisNormal = (abs(dot(surfNorm, viewDir)) > 0.05) ? surfNorm : surfGeoNorm;
    const float3 reflDir = reflect(viewDir, axisNormal);
    float3 tangentWorld = reflDir - axisNormal * dot(reflDir, axisNormal);
    const float tLenSq = dot(tangentWorld, tangentWorld);
    if (tLenSq < 1e-6)
    {
        return float2(1.0, 0.0);
    }
    tangentWorld *= rsqrt(tLenSq);

    const float4 clip0 = mul(globalUniform.projection, mul(globalUniform.view, float4(surfPos, 1.0)));
    const float4 clipDir = mul(globalUniform.projection, mul(globalUniform.view, float4(tangentWorld, 0.0)));
    if (clip0.w <= 1e-4)
    {
        return float2(1.0, 0.0);
    }
    const float2 dirPx = (clipDir.xy * clip0.w - clip0.xy * clipDir.w) * viewSize;
    const float lenSq = dot(dirPx, dirPx);
    if (lenSq < 1e-6)
    {
        return float2(1.0, 0.0);
    }
    return dirPx * rsqrt(lenSq);
}

bool spEvalTap(const int2 regPix, const int2 localFg, const int step,
               const float3 surfPos, const float3 surfNorm, const float3 surfGeoNorm,
               const float depthCurr, const float roughness, const float planeTol,
               const float3 anisoParams,
               const bool isFirstPerson, const bool isDynamic, const bool isMovable,
               const bool isViewer,
               out float4 outTapSpec, out float outW)
{
    outTapSpec = (float4)0.0;
    outW = 0.0;

    const uint2 flagsReg = s_spFlagsReg[localFg.y][localFg.x];
    const uint packedFlags = flagsReg.x;
    if ((packedFlags & 1u) == 0u)
    {
        return false;
    }

    const float tapDepth = s_spDepth[localFg.y][localFg.x];
    if ((depthCurr * tapDepth) <= 0.0)
    {
        return false;
    }

    const bool tapFirstPerson = ((packedFlags & 2u) != 0u);
    const bool tapViewer = ((packedFlags & 16u) != 0u);
    if (tapFirstPerson != isFirstPerson || tapViewer != isViewer)
    {
        return false;
    }
    const bool tapDynamic = ((packedFlags & 4u) != 0u);
    const bool tapMovable = ((packedFlags & 8u) != 0u);
    if ((tapDynamic != isDynamic || tapMovable != isMovable) &&
        abs(depthCurr - tapDepth) > max(0.04 * abs(depthCurr), 0.015))
    {
        return false;
    }

    const float3 tapPos = s_spPos[localFg.y][localFg.x];
    const float tapPlaneErr = abs(dot(tapPos - surfPos, surfGeoNorm));
    if (tapPlaneErr > planeTol)
    {
        return false;
    }

    const uint2 ng = s_spNormGeo[localFg.y][localFg.x];
    const float3 tapGeoNorm = decodeNormal(ng.y);
    const float geoDot = saturate(dot(surfGeoNorm, tapGeoNorm));
    if (geoDot <= 0.45)
    {
        return false;
    }

    const float tapRough = s_spRough[localFg.y][localFg.x];
    const float3 tapNorm = decodeNormal(ng.x);
    const float nDot = saturate(dot(surfNorm, tapNorm));
    if (nDot <= 0.20)
    {
        return false;
    }

    const int2 tapReg = int2(int(flagsReg.y & 0xFFFFu), int(flagsReg.y >> 16));
    const float4 rawTap = s_spRaw[localFg.y][localFg.x];
    if (rawTap.a < -1000.0)
    {
        return false;
    }

    const float2 deltaPx = float2(regPix - tapReg);
    const float baseSigma = lerp(isFirstPerson ? 1.45 : 1.15, 3.20, smoothstep(0.01, 0.35, roughness)) * max(float(step) * 0.5, 1.0);
    const float anisoRatio = max(anisoParams.z, 1.0);
    const float2 anisoAxis = anisoParams.xy;
    const float2 anisoPerp = float2(-anisoAxis.y, anisoAxis.x);
    const float dAlong = dot(deltaPx, anisoAxis);
    const float dPerp = dot(deltaPx, anisoPerp);
    const float sigmaAlong = baseSigma * anisoRatio;
    const float sigmaPerp = baseSigma;
    const float expArg =
        -0.5 * ((dAlong * dAlong) / max(sigmaAlong * sigmaAlong, 0.25) +
                (dPerp * dPerp) / max(sigmaPerp * sigmaPerp, 0.25)) -
        square(tapPlaneErr / max(planeTol * 0.5, 1e-3)) -
        square((tapRough - roughness) / max(0.08, 0.25 * roughness));
    const float wSpecNorm = pow(nDot, lerp(16.0, 2.5, smoothstep(0.02, 0.30, roughness)));
    const float w = exp(expArg) * wSpecNorm;
    if (w <= 1e-5)
    {
        return false;
    }

    outTapSpec = rawTap;
    outW = w;
    return true;
}

[numthreads(8, 8, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID, uint3 groupID : SV_GroupID, uint3 groupThreadID : SV_GroupThreadID)
{
    const int width = int(globalUniform.renderWidth);
    const int height = int(globalUniform.renderHeight);
    const int step = q2FgGridStep(globalUniform.finalGatherParams.y);
    const int2 gridDim = q2FgGridDim(width, height, step);
    const int2 maxFg = max(gridDim - int2(1, 1), int2(0, 0));

    preloadSpecFgTile(groupID, groupThreadID, step, maxFg, width, height);
    GroupMemoryBarrierWithGroupSync();

    const int2 regPix = int2(dispatchThreadID.xy);
    if (regPix.x >= width || regPix.y >= height)
    {
        return;
    }

    const int2 cbPix = getCheckerboardPix(regPix);
    const float depthCurr = g_spViewDepth.Load(int3(cbPix, 0)).r;
    const bool isSky = (g_spIsSky.Load(int3(cbPix, 0)).r != 0u) ||
                       !(abs(depthCurr) <= globalUniform.rayLength);
    const bool isSplitSurface = (g_spThroughput.Load(int3(cbPix, 0)).a > 0.5);
    if (isSky || isSplitSurface)
    {
        g_spOutSpecular[regPix] = (float4)0.0;
        g_spOutMoments[regPix] = (float4)0.0;
        return;
    }

    const float2 metalRough = g_spMetallicRoughness.Load(int3(cbPix, 0)).xy;
    const float roughness = metalRough.y;
    if (metalRough.x <= 0.002 && roughness >= 0.795)
    {
        g_spOutSpecular[regPix] = (float4)0.0;
        g_spOutMoments[regPix] = (float4)0.0;
        return;
    }

    const float3 surfNorm = decodeNormal(g_spNormal.Load(int3(cbPix, 0)).r);
    const float3 surfGeoNorm = decodeNormal(g_spNormalGeometry.Load(int3(cbPix, 0)).r);
    const float4 surfPosEnc = g_spSurfacePosition.Load(int3(cbPix, 0));
    const float4 motion = g_spMotion.Load(int3(cbPix, 0));
    const float geomDepthCurr = max(depthCurr - max(motion.w, 0.0), 1e-4);
    const float3 primaryRayDir = safeNormalize(getRayDir(getPixelUVWithJitter(regPix)));
    const float3 surfPos = (depthCurr > 0.0)
        ? (globalUniform.cameraPosition.xyz + primaryRayDir * geomDepthCurr)
        : surfPosEnc.xyz;
    const uint instFlags = asuint(surfPosEnc.a);
    const bool isDynamic = (instFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC)) != 0u;
    const bool isMovable = (instFlags & SURFACE_FLAG_MOVABLE) != 0u;
    const bool isFirstPerson = (instFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u;
    const bool isViewer = (instFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON_VIEWER)) != 0u;
    const float4 viewDirAndDist = g_spViewDirection.Load(int3(cbPix, 0));
    const float3 viewDir = (depthCurr > 0.0) ? primaryRayDir : safeNormalize(viewDirAndDist.xyz);

    const float ndotvGeo = abs(dot(surfGeoNorm, viewDir));
    const float grazing = smoothstep(0.45, 0.10, ndotvGeo);
    const float planeTol = max(abs(depthCurr) * (isDynamic ? 0.06 : lerp(0.035, 0.10, grazing)), 0.03);
    const bool validPrimary = (depthCurr > 1e-4) && (dot(surfGeoNorm, surfGeoNorm) > 0.5);
    const float anisoRatio = validPrimary ? lerp(1.0, 3.0, grazing) : 1.0;
    const float2 anisoAxis = (validPrimary && anisoRatio > 1.01)
        ? spProjectAnisoAxis(surfPos, surfNorm, surfGeoNorm, viewDir, float2(float(width), float(height)))
        : float2(1.0, 0.0);
    const float3 anisoParams = float3(anisoAxis, anisoRatio);

    const float3 giDiffuse = decodeE5B9G9R9(g_spGiDiffuse.Load(int3(regPix, 0)).r);
    const float NdotV = q2MacroBoundedNdotV(surfNorm, surfGeoNorm, -viewDir, roughness);
    const float3 specColorFallback = getSpecularColor(float3(0.5, 0.5, 0.5), metalRough.x);
    float3 giSpecEnv = giDiffuse;
    if (globalUniform.sdrLightingParams.x > 0.0)
    {
        const float sdrProbeScale = min(
            globalUniform.sdrLightingParams.z / max(globalUniform.sdrLightingParams.x, 1.0),
            0.40);
        giSpecEnv = sdrBoundSurfaceRadiance(max(giDiffuse, (float3)0.0) * sdrProbeScale, 1.0);
    }
    const float3 giSpecFallback = giSpecEnv * q2EvalEnvBrdfDemod(specColorFallback, roughness, NdotV);

    const int2 minFg = (int2(groupID.xy) * 8) / step - int2(2, 2);
    const float2 fgCont = (float2(regPix) + 0.5) / float(step) - 0.5;
    const int2 baseFg = clamp(int2(floor(fgCont + 0.5)), int2(0, 0), maxFg);
    const int tapRadius = (roughness > 0.02 || isFirstPerson) ? 2 : 1;

    float3 sumSpec = (float3)0.0;
    float sumSpecHit = 0.0;
    float sumDynHitW = 0.0;
    float sumSpecW = 0.0;
    float sumSpecWSq = 0.0;
    float3 specMin = (float3)1e9;
    float3 specMax = (float3)0.0;
    int validTapCount = 0;

    // Single-pass 5x5 gather with deferred top-2 outlier clamping (halves spEvalTap calls).
    float3 peak1Rgb = (float3)0.0;
    float peak1Hit = 0.0;
    float peak1W = 0.0;
    float peak1Lum = -1.0;
    float3 peak2Rgb = (float3)0.0;
    float peak2Hit = 0.0;
    float peak2W = 0.0;
    float peak2Lum = -1.0;
    float logLumSum = 0.0;
    float logW = 0.0;

    for (int dy = -tapRadius; dy <= tapRadius; dy++)
    {
        for (int dx = -tapRadius; dx <= tapRadius; dx++)
        {
            const int2 tapFg = baseFg + int2(dx, dy);
            if (tapFg.x < 0 || tapFg.y < 0 || tapFg.x > maxFg.x || tapFg.y > maxFg.y)
            {
                continue;
            }
            float4 tapSpec;
            float w;
            if (!spEvalTap(regPix, tapFg - minFg, step, surfPos, surfNorm, surfGeoNorm,
                           depthCurr, roughness, planeTol, anisoParams,
                           isFirstPerson, isDynamic, isMovable, isViewer, tapSpec, w))
            {
                continue;
            }
            validTapCount++;
            const float tapLum = max(getLuminance(tapSpec.rgb), 0.0);
            const float tapAbsHit = abs(tapSpec.w);
            logLumSum += w * log(0.05 + tapLum);
            logW += w;
            sumSpecW += w;
            sumSpecWSq += w * w;
            sumDynHitW += (tapSpec.w < 0.0) ? w : 0.0;

            float3 flushRgb = tapSpec.rgb;
            float flushHit = tapAbsHit;
            float flushW = w;
            if (tapLum > peak1Lum)
            {
                flushRgb = peak2Rgb;
                flushHit = peak2Hit;
                flushW = peak2W;
                peak2Rgb = peak1Rgb;
                peak2Hit = peak1Hit;
                peak2W = peak1W;
                peak2Lum = peak1Lum;
                peak1Rgb = tapSpec.rgb;
                peak1Hit = tapAbsHit;
                peak1W = w;
                peak1Lum = tapLum;
            }
            else if (tapLum > peak2Lum)
            {
                flushRgb = peak2Rgb;
                flushHit = peak2Hit;
                flushW = peak2W;
                peak2Rgb = tapSpec.rgb;
                peak2Hit = tapAbsHit;
                peak2W = w;
                peak2Lum = tapLum;
            }
            if (flushW > 0.0)
            {
                sumSpec += flushRgb * flushW;
                sumSpecHit += flushHit * flushW;
                specMin = min(specMin, flushRgb);
                specMax = max(specMax, flushRgb);
            }
        }
    }

    const bool afSpec = (globalUniform.antiFireflyEnabled != 0u);
    const float geoLum = (logW > 1e-5) ? max(exp(logLumSum / logW) - 0.05, 0.0) : 0.0;
    const float tapFloorBias = lerp(afSpec ? 0.14 : 0.22, afSpec ? 0.015 : 0.030, smoothstep(0.06, 0.28, roughness));
    const float tapLumCap = (validTapCount >= 3)
        ? max(geoLum * lerp(afSpec ? 4.5 : 6.0, afSpec ? 1.55 : 2.1, smoothstep(0.0, 0.25, roughness)),
              geoLum + tapFloorBias)
        : 1e9;
    const float baseMaxLum = getLuminance(specMax);
    if (baseMaxLum > tapLumCap && baseMaxLum > 1e-6)
    {
        specMax *= (tapLumCap / baseMaxLum);
    }
    if (peak1W > 0.0)
    {
        const float3 c1 = (peak1Lum > tapLumCap && peak1Lum > 1e-6)
            ? (peak1Rgb * (tapLumCap / peak1Lum))
            : peak1Rgb;
        sumSpec += c1 * peak1W;
        sumSpecHit += peak1Hit * peak1W;
        specMin = min(specMin, c1);
        specMax = max(specMax, c1);
    }
    if (peak2W > 0.0)
    {
        const float3 c2 = (peak2Lum > tapLumCap && peak2Lum > 1e-6)
            ? (peak2Rgb * (tapLumCap / peak2Lum))
            : peak2Rgb;
        sumSpec += c2 * peak2W;
        sumSpecHit += peak2Hit * peak2W;
        specMin = min(specMin, c2);
        specMax = max(specMax, c2);
    }

    const float effTaps = (sumSpecWSq > 1e-10) ? ((sumSpecW * sumSpecW) / sumSpecWSq) : 0.0;
    float3 currSpec = (sumSpecW > 1e-4) ? (sumSpec / sumSpecW) : giSpecFallback;
    const float currSpecHitDist = (sumSpecW > 1e-4) ? (sumSpecHit / sumSpecW) : max(viewDirAndDist.w, 0.0);
    const float dynHitFrac = (sumSpecW > 1e-4) ? saturate(sumDynHitW / sumSpecW) : 0.0;
    if (!all(isfinite(currSpec)))
    {
        currSpec = (float3)0.0;
    }

    const float3 effMin = (sumSpecW > 1e-4) ? specMin : giSpecFallback;
    const float3 effMax = (sumSpecW > 1e-4) ? specMax : giSpecFallback;

    const bool allowTemporal = (g_spPush.historyReset == 0u) && (globalUniform.restirParams.z == 0u);

    const float2 jitterDelta = float2(
        globalUniform.jitterX - globalUniform.jitterPrevX,
        globalUniform.jitterY - globalUniform.jitterPrevY);

    float currSpecLum = getLuminance(currSpec);
    float3 outSpec = currSpec;
    float outSpecHistLen = 1.0;
    float outFastSpecLum = currSpecLum;

    if (allowTemporal)
    {
        float2 staticMotion = motion.xy;
        float dynBlend = 1.0;
        const bool hasStaticMotion = validPrimary && spProjectStaticMotion(surfPos, staticMotion);
        if (hasStaticMotion)
        {
            const float objPx = length((motion.xy - staticMotion) * float2(float(width), float(height)));
            dynBlend = saturate((objPx - 0.5) / 2.0);
        }

        const float roughBlend = smoothstep(0.06, 0.38, roughness);
        float2 motionSpec = motion.xy;
        float specVirtWeight = 0.0;
        float2 virtMotion = motion.xy;
        if (validPrimary && !isFirstPerson && currSpecHitDist > 0.0 &&
            spProjectStaticMotion(surfPos + viewDir * currSpecHitDist, virtMotion))
        {
            const float surfBlend = max(roughBlend, dynBlend);
            specVirtWeight = (1.0 - surfBlend) * (1.0 - dynHitFrac);
            motionSpec = lerp(motion.xy, virtMotion, specVirtWeight);
        }

        const float2 posPrevSpec = (float2(regPix) + 0.5 + jitterDelta) + motionSpec * float2(float(width), float(height));
        const float2 posLdS = floor(posPrevSpec - 0.5);
        const float2 subpixS = frac(posPrevSpec - 0.5 - posLdS);
        const int2 offS[4] = { int2(0, 0), int2(1, 0), int2(0, 1), int2(1, 1) };
        const float bWeightsS[4] = {
            (1.0 - subpixS.x) * (1.0 - subpixS.y),
            subpixS.x * (1.0 - subpixS.y),
            (1.0 - subpixS.x) * subpixS.y,
            subpixS.x * subpixS.y
        };

        float3 histSpec = (float3)0.0;
        float3 momAccS = (float3)0.0;
        float wAccS = 0.0;
        const float motionZ = (depthCurr < 0.0) ? -motion.z : motion.z;

        [unroll]
        for (int i = 0; i < 4; i++)
        {
            const int2 p = int2(posLdS) + offS[i];
            if (p.x < 0 || p.y < 0 || p.x >= width || p.y >= height)
            {
                continue;
            }
            const int2 pCb = getCheckerboardPix(p);
            const float dPrev = g_spViewDepthPrev.Load(int3(pCb, 0)).r;
            if (!(abs(dPrev) <= globalUniform.rayLength) || (depthCurr * dPrev) <= 0.0)
            {
                continue;
            }
            const uint prevTagFlags = asuint(g_spSurfacePositionPrev.Load(int3(pCb, 0)).a);
            const bool prevFirstPerson = ((prevTagFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u);
            const bool prevViewer = ((prevTagFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON_VIEWER)) != 0u);
            const bool prevDynamic = ((prevTagFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC)) != 0u);
            const bool prevMovable = ((prevTagFlags & SURFACE_FLAG_MOVABLE) != 0u);
            if (prevFirstPerson != isFirstPerson ||
                prevViewer != isViewer ||
                prevDynamic != isDynamic ||
                prevMovable != isMovable)
            {
                continue;
            }
            const float3 gNormPrev = decodeNormal(g_spNormalGeometryPrev.Load(int3(pCb, 0)).r);
            const float depthTolMult = (depthCurr < 0.0 && !isDynamic && !isMovable && !isViewer) ? 0.25 : 1.0;
            const float distD = abs(depthCurr - dPrev + motionZ) / max(abs(depthCurr), 1e-4) * depthTolMult;
            if (distD < lerp(0.10, 0.30, grazing) && dot(surfGeoNorm, gNormPrev) > 0.70)
            {
                const float w = bWeightsS[i];
                histSpec += g_spPrevSpecular.Load(int3(p, 0)).rgb * w;
                momAccS += g_spPrevMoments.Load(int3(p, 0)).xyz * w;
                wAccS += w;
            }
        }

        if (wAccS > 1e-4)
        {
            histSpec /= wAccS;
            momAccS /= wAccS;
            const float histLenS = momAccS.x;
            const float histSpecLum = getLuminance(histSpec);
            const float prevFastS = (histLenS >= 0.5) ? momAccS.y : histSpecLum;
            const float prevSlowS = (histLenS >= 0.5) ? momAccS.z : histSpecLum;
            const bool afSpec = (globalUniform.antiFireflyEnabled != 0u);

            const float resScale = 1080.0 / max(float(height), 1.0);
            const float motionPx = length(motion.xy * float2(float(width), float(height))) * resScale * (1.0 - 0.90 * specVirtWeight);
            float2 fpEnvMotion = motion.xy;
            float fpEnvShiftPx = 0.0;
            if (isFirstPerson && validPrimary &&
                spProjectStaticMotion(globalUniform.cameraPosition.xyz + viewDir * max(currSpecHitDist, 3.0), fpEnvMotion))
            {
                fpEnvShiftPx = length((motion.xy - fpEnvMotion) * float2(float(width), float(height))) * resScale;
            }
            const float motionAntilag = isFirstPerson
                ? clamp(fpEnvShiftPx * 0.005, 0.0, 0.32)
                : saturate(motionPx * 0.04);

            const float rawCurrSpecLum = currSpecLum;
            const float refSpecHi = max(rawCurrSpecLum, getLuminance(effMax));
            // Rough surfaces (r >= 0.38) use LightVolume refit directly rather than pre-filtered giDiffuse;
            // keep stationaryRough active to smooth probe refreshes/cascade steps while hugeFlashDrop handles abrupt drops.
            const float tracedRough = roughBlend;
            const float flashFloor = max(getLuminance(giDiffuse) * 8.0 + 0.35, refSpecHi * 6.0 + 0.35);
            const float hugeFlashDrop = saturate((histSpecLum - flashFloor) / max(histSpecLum, 0.5));
            const float stationaryRough = isFirstPerson
                ? 0.0
                : (tracedRough * (1.0 - saturate(motionPx * 0.15)) * (1.0 - hugeFlashDrop));

            const float3 nbSpan = max(effMax - effMin, (float3)0.0);
            const float tapTrust = saturate((effTaps - 1.5) / 3.5);
            const float3 wideMargin = max(max(histSpec, currSpec) * 1.25, (float3)0.25);
            const float3 tightMargin = max(nbSpan * lerp(1.10, 0.90, roughBlend), (float3)0.06);
            const float3 specMargin = lerp(wideMargin, tightMargin, tapTrust);
            const float3 clampedSpec = clamp(histSpec, max(effMin - specMargin, (float3)0.0), effMax + specMargin);
            const float clampBlend = lerp(lerp(0.25, 0.90, tapTrust) * (1.0 - 0.92 * stationaryRough), 0.95, dynHitFrac);
            histSpec = lerp(histSpec, clampedSpec, clampBlend);

            const float riseConfS = min(getLuminance(effMin), min(prevFastS, rawCurrSpecLum));
            const float riseSpec = (riseConfS > histSpecLum * 1.15 + 0.01)
                ? saturate((riseConfS - histSpecLum) / max(riseConfS, 0.05))
                : 0.0;
            const float spikeMultS = lerp(afSpec ? 1.75 : 2.25, afSpec ? 1.32 : 1.65, roughBlend);
            const float roughSpikeBias = lerp(afSpec ? 0.10 : 0.18, afSpec ? 0.012 : 0.025, smoothstep(0.06, 0.28, roughness));
            const float roughGiBias = lerp(0.12, 0.015, smoothstep(0.06, 0.28, roughness));
            const float spikeCap = max(
                histSpecLum * spikeMultS + roughSpikeBias,
                getLuminance(giDiffuse) * (afSpec ? 1.6 : 2.1) + roughGiBias);
            const float fastSeedS = (riseSpec < 0.30 && motionAntilag * 0.5 < 0.28)
                ? min(rawCurrSpecLum, max(spikeCap * 2.5, histSpecLum + 0.50))
                : rawCurrSpecLum;
            const float candFastS = lerp(prevFastS, fastSeedS, 0.55);
            const float dropSpec = (histSpecLum > refSpecHi)
                ? saturate((histSpecLum - refSpecHi) / max(histSpecLum, 0.03))
                : 0.0;
            const float fastForGradS = (candFastS > prevSlowS) ? prevFastS : candFastS;
            const float fastGradS = (riseSpec < 0.30 && candFastS > prevSlowS)
                ? 0.0
                : (abs(fastForGradS - prevSlowS) / max(max(fastForGradS, prevSlowS), 0.04));
            const float coherentNb = smoothstep(2.5, 0.6, getLuminance(nbSpan) / max(max(rawCurrSpecLum, histSpecLum), 0.05));
            const float effectiveTapTrust = max(tapTrust, (sumSpecW <= 1e-4 ? smoothstep(0.25, 0.60, dropSpec) * 0.75 : smoothstep(0.40, 0.70, dropSpec) * 0.65));
            const float lumAntilag = max(
                smoothstep(0.16, 0.50, dropSpec),
                max(smoothstep(0.24, 0.65, fastGradS), smoothstep(0.24, 0.68, riseSpec)))
                * effectiveTapTrust * coherentNb * (1.0 - 0.92 * stationaryRough);
            const float totalAntilag = max(motionAntilag * 0.5, lumAntilag);

            if (histLenS >= 1.5 && totalAntilag < 0.28)
            {
                if (currSpecLum > spikeCap && currSpecLum > 1e-6)
                {
                    const float excess = currSpecLum - spikeCap;
                    const float kneeGainS = lerp(0.45, 0.12, smoothstep(0.08, 0.26, roughness));
                    const float softLum = spikeCap + (excess * spikeCap * kneeGainS) / (excess + spikeCap * 1.5);
                    currSpec *= (softLum / currSpecLum);
                    currSpecLum = softLum;
                }
            }
            outFastSpecLum = lerp(prevFastS, (totalAntilag >= 0.28 ? currSpecLum : fastSeedS), lerp(0.55, 0.25, stationaryRough));

            const float baseMaxHistLen = isFirstPerson
                ? lerp(18.0, 8.0, saturate(fpEnvShiftPx * 0.015))
                : lerp(15.0, 32.0, smoothstep(0.04, 0.35, roughness));
            const float maxHistLen = lerp(baseMaxHistLen, 4.0, dynHitFrac);
            outSpecHistLen = min(histLenS * pow(1.0 - totalAntilag, 4.0) + 1.0, maxHistLen);
            const float alphaSpec = lerp(max(1.0 / outSpecHistLen, 1.0 / maxHistLen), 1.0, totalAntilag);
            outSpec = lerp(histSpec, currSpec, alphaSpec);
        }
    }

    const float3 cleanSpec = all(isfinite(outSpec)) ? max(outSpec, (float3)0.0) : (float3)0.0;
    const float specLum = getLuminance(cleanSpec);
    const float cleanFastS = isfinite(outFastSpecLum) ? max(outFastSpecLum, 0.0) : (isfinite(specLum) ? specLum : 0.0);
    const float cleanSlowS = isfinite(specLum) ? specLum : 0.0;
    g_spOutSpecular[regPix] = float4(cleanSpec, currSpecHitDist);
    g_spOutMoments[regPix] = float4(clamp(float3(outSpecHistLen, cleanFastS, cleanSlowS), (float3)0.0, (float3)65000.0), 0.0);
}
