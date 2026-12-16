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

#ifndef UNDERWATER_ATMOSPHERE_HLSLI_
#define UNDERWATER_ATMOSPHERE_HLSLI_

float underwaterSunCausticShimmer(float3 worldPos, float3 sunDir, float3 worldUp, float time)
{
    const float3 up = (dot(worldUp, worldUp) > 1e-4) ? normalize(worldUp) : float3(0.0, 0.0, 1.0);
    const float3 refAxis = (abs(up.z) < 0.9) ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    const float3 t0 = normalize(cross(up, refAxis));
    const float3 t1 = cross(up, t0);
    const float sunUp = max(abs(dot(sunDir, up)), 0.25);
    const float3 proj = worldPos - sunDir * (dot(worldPos, up) / sunUp);
    const float2 p = float2(dot(proj, t0), dot(proj, t1));
    const float w1 = sin(dot(p, float2(1.45, 0.85)) + time * 1.15);
    const float w2 = sin(dot(p, float2(-0.95, 1.60)) - time * 0.90 + 1.3);
    const float w3 = sin(dot(p, float2(2.30, -1.75)) + time * 1.55 + 2.4);
    const float ridge = saturate(0.5 + 0.5 * (w1 * 0.45 + w2 * 0.35 + w3 * 0.20));
    return lerp(0.72, 1.28, ridge * ridge);
}

uint decodeThroughputSegmentMedia(float throughputAlpha, uint fallbackMedia)
{
    const float enc = abs(throughputAlpha);
    if (enc < 0.75)
    {
        return fallbackMedia;
    }
    return min(uint(round(enc) - 1.0), MEDIA_TYPE_ACID);
}

float underwaterIgn(float2 p)
{
    const float3 magic = float3(0.06711056, 0.00583715, 52.9829189);
    return frac(magic.z * frac(dot(p, magic.xy)));
}

uint3 underwaterHash33u(int3 cell)
{
    uint3 q = uint3(cell) * uint3(1664525u, 1013904223u, 374761393u);
    q.x += q.y * q.z;
    q.y += q.z * q.x;
    q.z += q.x * q.y;
    q ^= (q >> 16u);
    q.x += q.y * q.z;
    q.y += q.z * q.x;
    q.z += q.x * q.y;
    return q;
}

float3 underwaterHash33f(int3 cell)
{
    const uint3 h = underwaterHash33u(cell);
    return float3(h & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

float underwaterHash31f(int3 cell)
{
    const uint h = underwaterHash33u(cell).x;
    return float(h & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

float underwaterValueNoise3D(float3 p)
{
    const float3 f = floor(p);
    const int3 c0 = int3(f);
    const float3 t = p - f;
    const float3 u = t * t * (3.0 - 2.0 * t);

    const float n000 = underwaterHash31f(c0 + int3(0, 0, 0));
    const float n100 = underwaterHash31f(c0 + int3(1, 0, 0));
    const float n010 = underwaterHash31f(c0 + int3(0, 1, 0));
    const float n110 = underwaterHash31f(c0 + int3(1, 1, 0));
    const float n001 = underwaterHash31f(c0 + int3(0, 0, 1));
    const float n101 = underwaterHash31f(c0 + int3(1, 0, 1));
    const float n011 = underwaterHash31f(c0 + int3(0, 1, 1));
    const float n111 = underwaterHash31f(c0 + int3(1, 1, 1));

    const float nx00 = lerp(n000, n100, u.x);
    const float nx10 = lerp(n010, n110, u.x);
    const float nx01 = lerp(n001, n101, u.x);
    const float nx11 = lerp(n011, n111, u.x);
    const float nxy0 = lerp(nx00, nx10, u.y);
    const float nxy1 = lerp(nx01, nx11, u.y);
    return lerp(nxy0, nxy1, u.z);
}

float underwaterFbm2(float3 p)
{
    return 0.65 * underwaterValueNoise3D(p) + 0.35 * underwaterValueNoise3D(p * 2.13 + float3(11.7, 23.1, 5.9));
}

#ifdef DESC_SET_GLOBAL_UNIFORM
float3 underwaterMediaTransmittance(uint media, float distance)
{
    float3 extinction = (float3)0.0;
    const float d = max(distance, 0.0);

    if (media == MEDIA_TYPE_WATER)
    {
        extinction = -log(max(globalUniform.waterColorAndDensity.rgb, (float3)1e-6));
    }
    else if (media == MEDIA_TYPE_ACID)
    {
        extinction = -log(max(globalUniform.acidColorAndDensity.rgb, (float3)1e-6));
        extinction *= max(1.0, sqrt(max(globalUniform.acidColorAndDensity.a, 0.0)));
    }

    return exp(-d * extinction);
}

float3 underwaterMediumTint(uint media)
{
    if (media == MEDIA_TYPE_ACID)
    {
        const float3 rawAcid = saturate(globalUniform.acidColorAndDensity.rgb);
        const float maxCh = max(rawAcid.r, max(rawAcid.g, rawAcid.b));
        const float3 normAcid = (maxCh > 1e-4) ? (rawAcid / maxCh) : float3(0.45, 0.85, 0.25);
        const float3 slimeBase = float3(0.32, 0.46, 0.11);
        const float3 scaled = float3(0.28, 0.44, 0.14) * lerp(float3(0.75, 1.0, 0.65), normAcid, 0.70);
        return lerp(slimeBase, scaled, 0.75);
    }

    const float3 rawWater = saturate(globalUniform.waterColorAndDensity.rgb);
    const float maxCh = max(rawWater.r, max(rawWater.g, rawWater.b));
    const float3 normWater = (maxCh > 1e-4) ? (rawWater / maxCh) : float3(0.30, 0.78, 0.85);
    const float3 oceanBase = float3(0.08, 0.30, 0.36);
    const float3 scaled = float3(0.16, 0.38, 0.44) * lerp(float3(0.65, 0.95, 1.0), normWater, 0.70);
    return lerp(oceanBase, scaled, 0.70);
}

float3 underwaterMurkScatterAlbedo(const uint media, const float3 activeWaterColor, const float murkIntensity)
{
    const float inten = clamp(murkIntensity, 0.0, 2.0);
    if (media == MEDIA_TYPE_ACID)
    {
        const float3 rawAcid = saturate(globalUniform.acidColorAndDensity.rgb);
        const float maxCh = max(rawAcid.r, max(rawAcid.g, rawAcid.b));
        const float3 normAcid = (maxCh > 1e-4) ? (rawAcid / maxCh) : float3(0.45, 0.85, 0.25);
        const float3 slimeBase = float3(0.24, 0.78, 0.08);
        const float3 scaled = float3(0.28, 0.82, 0.10) * lerp(float3(0.60, 1.0, 0.45), normAcid, 0.65);
        const float3 tint = lerp(slimeBase, scaled, 0.65);
        const float tintPeak = max(tint.r, max(tint.g, tint.b));
        const float3 normTint = (tintPeak > 1e-4) ? (tint / tintPeak) : float3(0.32, 1.0, 0.10);
        return clamp(normTint * (0.48 * inten), (float3)0.0, (float3)0.72);
    }

    const float3 rawWater = saturate(activeWaterColor);
    const float maxCh = max(rawWater.r, max(rawWater.g, rawWater.b));
    const float3 normWater = (maxCh > 1e-4) ? (rawWater / maxCh) : float3(0.30, 0.78, 0.85);
    const float3 oceanBase = float3(0.08, 0.30, 0.36);
    const float3 scaled = float3(0.16, 0.38, 0.44) * lerp(float3(0.65, 0.95, 1.0), normWater, 0.70);
    const float3 tint = lerp(oceanBase, scaled, 0.70);
    const float tintPeak = max(tint.r, max(tint.g, tint.b));
    const float3 normTint = (tintPeak > 1e-4) ? (tint / tintPeak) : float3(0.30, 0.85, 1.0);
    return clamp(normTint * (0.56 * inten), (float3)0.0, (float3)0.80);
}
#endif

#if defined(DESC_SET_FRAMEBUFFERS) && defined(DESC_SET_GLOBAL_UNIFORM)
void computeUnderwaterDistanceSample(
    int2 renderPix,
    out float outWaterDist,
    out float outSceneDist,
    out bool outIsFirstPerson,
    out bool outExitedLiquid,
    out bool outWasSplit)
{
    const int2 cbPix = getCheckerboardPix(renderPix);
    const float depthWorld = framebufDepthWorld_Sampled.Load(int3(cbPix, 0)).x;
    const float q2ViewDepth = framebufQ2ViewDepth_Sampled.Load(int3(cbPix, 0)).x;
    const float throughputA = framebufThroughput_Sampled.Load(int3(cbPix, 0)).a;
    const float4 surfPos = framebufSurfacePosition_Sampled.Load(int3(cbPix, 0));

    const bool depthIsSky = !isfinite(depthWorld) || depthWorld <= 0.0 || depthWorld > globalUniform.rayLength;
    const float safeRayLen = max(globalUniform.rayLength, 1.0);
    outSceneDist = depthIsSky ? safeRayLen : min(depthWorld, safeRayLen);
    outWasSplit = (throughputA > 0.5);

    if (q2ViewDepth >= 0.0)
    {
        const uint surfFlags = asuint(surfPos.w);
        outIsFirstPerson = !depthIsSky &&
            ((surfFlags & (INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON |
                           INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON_VIEWER)) != 0u);
        outWaterDist = outSceneDist;
        outExitedLiquid = false;
        return;
    }

    outIsFirstPerson = false;
    const uint segMedia = decodeThroughputSegmentMedia(throughputA, MEDIA_TYPE_VACUUM);
    outExitedLiquid = (segMedia != globalUniform.cameraMediaType);

    if (outExitedLiquid)
    {
        const float4 segData = framebufQ2GodRaysThroughputDist_Sampled.Load(int3(cbPix, 0));
        const bool segIsSky = depthIsSky || !isfinite(segData.w) || segData.w > globalUniform.rayLength;
        if (segIsSky)
        {
            const float exitDist = all(isfinite(segData.rgb))
                ? length(segData.rgb - globalUniform.cameraPosition.xyz)
                : outSceneDist;
            outWaterDist = clamp(exitDist, 0.0, safeRayLen);
        }
        else
        {
            outWaterDist = clamp(outSceneDist - max(segData.w, 0.0), 0.0, safeRayLen);
        }
        return;
    }

    outWaterDist = outSceneDist;
}

void computeUnderwaterDistance(
    int2 renderPix,
    out float outWaterDist,
    out float outSceneDist,
    out bool outIsFirstPerson,
    out bool outExitedLiquid)
{
    bool wasSplit = false;
    computeUnderwaterDistanceSample(renderPix, outWaterDist, outSceneDist,
                                    outIsFirstPerson, outExitedLiquid, wasSplit);

    if (!outIsFirstPerson && wasSplit && !outExitedLiquid && globalUniform.renderWidth > 1.0)
    {
        const int maxX = max(int(globalUniform.renderWidth) - 1, 0);
        const int2 pairPix = int2(clamp(renderPix.x ^ 1, 0, maxX), renderPix.y);
        float pairWaterDist = 0.0;
        float pairSceneDist = 0.0;
        bool pairFp = false;
        bool pairExited = false;
        bool pairSplit = false;
        computeUnderwaterDistanceSample(pairPix, pairWaterDist, pairSceneDist,
                                        pairFp, pairExited, pairSplit);
        if (pairExited && pairSplit)
        {
            outWaterDist = pairWaterDist;
            outExitedLiquid = true;
        }
    }
}
#endif

#if defined(Q2_REFL_REFR_SHADER)
float3 underwaterMurkSamplePoolVolume(const float3 pos, const float msGain)
{
    float3 lEnv = (float3)0.0;
    float froxWeight = 0.0;

    if (globalUniform.transparencyFroxelParams.x == 1u)
    {
        float3 sh0;
        float edgeFade;
        if (q2SampleTransparencyFroxelL0(pos, sh0, edgeFade))
        {
            lEnv = max(sh0, (float3)0.0) * 0.282095;
            froxWeight = saturate(edgeFade);
        }
    }

    if (froxWeight < 0.999 && globalUniform.lightVolumeParams.x > 0.5)
    {
        float lvSh[4][3];
        if (q2SampleLightVolumeShChebyshev(pos, lvSh))
        {
            const float3 lvEnv = max(float3(lvSh[0][0], lvSh[0][1], lvSh[0][2]), (float3)0.0) * 0.282095;
            lEnv = lerp(lvEnv, lEnv, froxWeight);
        }
    }

    lEnv = all(isfinite(lEnv)) ? max(lEnv, (float3)0.0) : (float3)0.0;
    lEnv *= max(msGain, 0.0);
    if (isSdrLightingMode())
    {
        lEnv = sdrBoundIrradiance(lEnv, 1.8);
    }
    return lEnv;
}

float4 q2EvalLiquidMurkSegment(
    const float3 segOrigin,
    const float3 segDir,
    const float  segLen,
    const uint   media,
    const float3 activeWaterColor,
    const float  activeWaterDensity,
    const float3 entryThroughput)
{
    if ((media != MEDIA_TYPE_WATER && media != MEDIA_TYPE_ACID) ||
        globalUniform.debugShowFlags != 0u ||
        !isfinite(segLen) || !(segLen > 0.05) ||
        !all(isfinite(segOrigin)) || !all(isfinite(segDir)) || !all(isfinite(entryThroughput)))
    {
        return (float4)0.0;
    }

    const float murkIntensity = isfinite(globalUniform.transparencyFroxelBlendParams.y)
        ? clamp(globalUniform.transparencyFroxelBlendParams.y, 0.0, 2.0)
        : 0.0;
    const float murkDensity = isfinite(globalUniform.transparencyFroxelBlendParams.z)
        ? clamp(globalUniform.transparencyFroxelBlendParams.z, 0.0, 3.0)
        : 0.0;
    if (!(murkIntensity > 1e-4) || !(murkDensity > 1e-4))
    {
        return (float4)0.0;
    }

    const bool isAcid = (media == MEDIA_TYPE_ACID);
    const float3 mediaExt = isAcid
        ? (-log(max(globalUniform.acidColorAndDensity.rgb, (float3)MEDIA_EXTINCTION_MIN_COLOR)) *
           max(1.0, sqrt(max(globalUniform.acidColorAndDensity.a, 0.0))))
        : (-log(max(activeWaterColor, (float3)MEDIA_EXTINCTION_MIN_COLOR)) *
           max(activeWaterDensity, 0.0));

    const float3 scatterAlbedo = underwaterMurkScatterAlbedo(media, activeWaterColor, murkIntensity);
    const float3 worldUp = (dot(globalUniform.worldUpVector.xyz, globalUniform.worldUpVector.xyz) > 1e-4)
        ? normalize(globalUniform.worldUpVector.xyz)
        : float3(0.0, 0.0, 1.0);
    const float3 drift = isAcid
        ? (float3(0.08, -0.06, 0.0) + worldUp * 0.14)
        : float3(0.18, 0.11, 0.02);
    const float noiseFreq = isAcid ? 0.55 : 0.35;
    const float clearStart = isAcid ? 0.15 : 0.35;
    const float clearRamp = isAcid ? 0.55 : 1.15;
    const float baseSigma = (isAcid ? 0.17 : 0.078) * murkDensity;
    const float msGain = isAcid ? 1.55 : 1.30;
    const float maxMarchedDist = isAcid ? 10.0 : 20.0;
    const float maxAlpha = isAcid ? 0.72 : 0.58;

    const float tStart = min(clearStart, segLen);
    const float effEnd = min(segLen, maxMarchedDist);
    if (!(effEnd > tStart + 0.02))
    {
        return (float4)0.0;
    }

    const float marchLen = effEnd - tStart;
    const float dt = marchLen * 0.25;
    float3 accumRgb = (float3)0.0;
    float3 mediaTrans = exp(-tStart * mediaExt);
    float murkTrans = 1.0;

    [unroll]
    for (int step = 0; step < 4; step++)
    {
        const float tMid = tStart + (float(step) + 0.5) * dt;
        const float nearFade = smoothstep(clearStart, clearStart + clearRamp, tMid);
        const float3 stepPos = segOrigin + segDir * min(tMid, max(segLen - 0.10, 0.02));
        const float turb = underwaterValueNoise3D(stepPos * noiseFreq - drift * globalUniform.time);
        const float sigma = baseSigma * nearFade * lerp(0.86, 1.14, turb) * saturate(murkIntensity);
        if (sigma > 1e-5)
        {
            const float3 lEnv = underwaterMurkSamplePoolVolume(stepPos, msGain);
            const float3 totalExt = mediaExt + (float3)sigma;
            const float3 stepWeight = ((float3)sigma / max(totalExt, (float3)1e-4)) *
                ((float3)1.0 - exp(-totalExt * dt));
            accumRgb += (mediaTrans * murkTrans) * stepWeight * (scatterAlbedo * lEnv);
            murkTrans *= exp(-sigma * dt);
        }
        mediaTrans *= exp(-mediaExt * dt);
    }

    const float rawAlpha = saturate(1.0 - murkTrans);
    const float murkAlpha = min(rawAlpha, maxAlpha);
    const float alphaScale = (rawAlpha > 1e-5) ? (murkAlpha / rawAlpha) : 0.0;
    const float3 outRgb = min(
        max(accumRgb * alphaScale * max(entryThroughput, (float3)0.0), (float3)0.0),
        (float3)60000.0);

    if (!all(isfinite(outRgb)) || !isfinite(murkAlpha))
    {
        return (float4)0.0;
    }

    return float4(outRgb, saturate(murkAlpha));
}
#endif

#endif
