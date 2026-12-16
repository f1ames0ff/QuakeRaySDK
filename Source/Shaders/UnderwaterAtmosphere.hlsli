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
    return clamp(normTint * (0.56 * inten), (float3)0.0, (float3)0.82);
}

uint underwaterMurkShadowMask()
{
    const uint baseMask = (globalUniform.rayCullMaskWorld_Shadow != 0u)
        ? globalUniform.rayCullMaskWorld_Shadow
        : globalUniform.rayCullMaskWorld;
    return baseMask & ~uint(INSTANCE_MASK_GLASS | INSTANCE_MASK_REFRACT);
}

uint underwaterMurkSunMask()
{
    const uint baseMask = (globalUniform.rayCullMaskWorld != 0u)
        ? globalUniform.rayCullMaskWorld
        : underwaterMurkShadowMask();
    return baseMask & ~uint(INSTANCE_MASK_GLASS | INSTANCE_MASK_REFRACT);
}

bool underwaterMurkShadowVisible(const float3 origin, const float3 dir, const float maxDistance)
{
    if (!(maxDistance > 5e-4))
    {
        return true;
    }

    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER> query;
    RayDesc rayDesc;
    rayDesc.Origin = origin;
    rayDesc.Direction = dir;
    rayDesc.TMin = 2.5e-4;
    rayDesc.TMax = max(2.5e-4, maxDistance - 2.5e-4);
    query.TraceRayInline(topLevelAS, RAY_FLAG_NONE, underwaterMurkShadowMask(), rayDesc);

    while (query.Proceed())
    {
    }

    return query.CommittedStatus() == COMMITTED_NOTHING;
}

bool underwaterMurkSunVisible(const float3 origin, const float3 toSun, const float maxDistance)
{
    const bool usesSky =
        ((globalUniform.rayCullMaskWorld & uint(INSTANCE_MASK_WORLD_2)) != 0u) &&
        ((globalUniform.rayCullMaskWorld_Shadow & uint(INSTANCE_MASK_WORLD_2)) == 0u);
    if (!(maxDistance > 5e-4))
    {
        return !usesSky;
    }

    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER> query;
    RayDesc rayDesc;
    rayDesc.Origin = origin;
    rayDesc.Direction = toSun;
    rayDesc.TMin = 2.5e-4;
    rayDesc.TMax = max(5e-4, maxDistance - 2.5e-4);
    query.TraceRayInline(topLevelAS, RAY_FLAG_NONE, underwaterMurkSunMask(), rayDesc);

    while (query.Proceed())
    {
    }

    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        return usesSky && ((query.CommittedInstanceID() & uint(INSTANCE_CUSTOM_INDEX_FLAG_SKY)) != 0u);
    }

    return !usesSky;
}

float3 underwaterMurkEvalFallbackDirect(const float3 pos, const float3 rayDir, const float gPhase)
{
    const float inv4Pi = 1.0 / (4.0 * 3.14159265358979323846);
    const float gWindow = 3.0 * clamp(gPhase, -0.25, 0.25);
    float3 direct = (float3)0.0;

    if (globalUniform.directionalLightExists != 0u)
    {
        const DirectionalLight sun = decodeAsDirectionalLight(lightSources[LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET]);
        const LightSample sunSample = sampleDirectionalLight(sun, pos, float2(0.5, 0.5));
        const float3 diff = sunSample.position - pos;
        const float dist = length(diff);
        if (dist > 1e-5 && sunSample.dw > 0.0 && (getLuminance(sunSample.color) * sunSample.dw) > 1e-6)
        {
            const float3 toSun = diff / dist;
            if (underwaterMurkSunVisible(pos, toSun, dist))
            {
#ifdef DESC_SET_CLOUD_SHADOW
                const float cloudTrans = getCloudSunTransmittance(pos, toSun, true);
#else
                const float cloudTrans = 1.0;
#endif
                const float phase = inv4Pi * (1.0 + gWindow * dot(toSun, rayDir));
                direct += max(sunSample.color, (float3)0.0) * (sunSample.dw * cloudTrans * phase);
            }
        }
    }

    if (globalUniform.lightCount > 0u)
    {
        const int gridCell = q2GetLightGridCell(pos);
        const uint gridCount = q2GetLightGridCount(gridCell);
        if (gridCount > 0u)
        {
            const uint count = min(gridCount, 16u);
            float bestLum[2] = { 0.0, 0.0 };
            float3 bestPos[2] = { (float3)0.0, (float3)0.0 };
            float3 bestRad[2] = { (float3)0.0, (float3)0.0 };

            for (uint i = 0u; i < count; i++)
            {
                const uint li = q2GetLightGridLight(gridCell, i);
                if (li == uint(LIGHT_INDEX_NONE) ||
                    li < uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) ||
                    li >= uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) + globalUniform.lightCount)
                {
                    continue;
                }

                float memberPdf = 1.0;
                const LightSample s = sampleLightNee(lightSources[li], pos,
                                                     float2(0.5, 0.5), float2(0.5, 0.5), memberPdf);
                const float3 lDiff = s.position - pos;
                const float dist2 = dot(lDiff, lDiff);
                const float softCoreReg = dist2 / (dist2 + 0.25);
                const float dw = (memberPdf > 1e-6 ? (s.dw / memberPdf) : 0.0) * softCoreReg;
                const float lum = getLuminance(s.color) * dw;
                if (!(lum > 1e-6))
                {
                    continue;
                }

                if (lum > bestLum[0])
                {
                    bestLum[1] = bestLum[0];
                    bestPos[1] = bestPos[0];
                    bestRad[1] = bestRad[0];
                    bestLum[0] = lum;
                    bestPos[0] = s.position;
                    bestRad[0] = s.color * dw;
                }
                else if (lum > bestLum[1])
                {
                    bestLum[1] = lum;
                    bestPos[1] = s.position;
                    bestRad[1] = s.color * dw;
                }
            }

            for (uint k = 0u; k < 2u; k++)
            {
                if (bestLum[k] > 1e-6)
                {
                    const float3 diff = bestPos[k] - pos;
                    const float dist = length(diff);
                    if (dist > 1e-5)
                    {
                        const float3 toLight = diff / dist;
                        if (underwaterMurkShadowVisible(pos, toLight, dist))
                        {
                            float3 rad = max(bestRad[k], (float3)0.0);
                            const float contribLum = getLuminance(rad);
                            if (contribLum > 16.0)
                            {
                                rad *= 16.0 / contribLum;
                            }
                            const float phase = inv4Pi * (1.0 + gWindow * dot(toLight, rayDir));
                            direct += rad * phase;
                        }
                    }
                }
            }
        }
    }

    return direct;
}

float3 underwaterMurkSampleLighting(const float3 pos, const float3 rayDir, const float gPhase, const float msGain)
{
    float3 froxelLight = (float3)0.0;
    float froxelBlend = 0.0;

    if (globalUniform.transparencyFroxelParams.x != 0u && globalUniform.lightVolumeParams.x > 0.5)
    {
        float froxSh[4][3];
        float froxFade = 0.0;
        if (q2SampleTransparencyFroxelSh(pos, froxSh, froxFade))
        {
            if (globalUniform.transparencyFroxelParams.x == 2u)
            {
                return float3(0.0, 10.0, 0.0);
            }
            froxelLight = q2TransparencyFroxelInScatter(froxSh, rayDir, gPhase);
            froxelBlend = q2TransparencyFroxelBlendWeight(froxFade);
        }
    }

    float3 lEnv = froxelLight;
    if (froxelBlend < 0.999)
    {
        float3 fallbackIndirect = (float3)0.0;
        if (globalUniform.lightVolumeParams.x > 0.5)
        {
            float lvSh[4][3];
            if (q2SampleLightVolumeShChebyshev(pos, lvSh))
            {
                fallbackIndirect = q2TransparencyFroxelInScatter(lvSh, rayDir, gPhase);
            }
        }
        else
        {
            const float3 upVec = (dot(globalUniform.worldUpVector.xyz, globalUniform.worldUpVector.xyz) > 1e-4)
                ? normalize(globalUniform.worldUpVector.xyz)
                : float3(0.0, 0.0, 1.0);
            if (underwaterMurkSunVisible(pos, upVec, max(globalUniform.rayLength, 1.0)))
            {
                fallbackIndirect = max(getSkyAmbientMultiplied(upVec, SKY_DIFFUSE_BOUNCE_LOD), (float3)0.0) * 0.35;
            }
        }

        const float3 fallbackDirect = underwaterMurkEvalFallbackDirect(pos, rayDir, gPhase);
        lEnv = lerp(fallbackDirect + fallbackIndirect, froxelLight, froxelBlend);
    }

    lEnv = all(isfinite(lEnv)) ? max(lEnv, (float3)0.0) : (float3)0.0;
    lEnv *= max(msGain, 0.0);
    if (isSdrLightingMode())
    {
        lEnv = sdrBoundIrradiance(lEnv, 4.0);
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
    const float noiseFreq = isAcid ? 0.85 : 0.48;
    const float baseSigma = (isAcid ? 0.24 : 0.10) * murkDensity;
    const float msGain = isAcid ? 1.25 : 1.35;
    const float effLen = min(segLen, isAcid ? 10.0 : 24.0);
    const float edges[5] = { 0.0, 0.12, 0.34, 0.64, 1.0 };

    float3 transMedia = (float3)1.0;
    float transMurk = 1.0;
    float3 inScatter = (float3)0.0;

    [unroll]
    for (int k = 0; k < 4; k++)
    {
        const float t0 = edges[k] * effLen;
        const float t1 = edges[k + 1] * effLen;
        const float ds = max(t1 - t0, 0.0);
        const float3 samplePos = segOrigin + segDir * (0.5 * (t0 + t1));
        const float turbFbm = underwaterFbm2(samplePos * noiseFreq - drift * globalUniform.time);
        const float sigmaMurk = baseSigma * lerp(0.78, 1.22, turbFbm);
        const float3 lEnv = underwaterMurkSampleLighting(samplePos, segDir, 0.12, msGain);
        const float3 stepMediaHalf = exp(-(0.5 * ds) * mediaExt);
        const float stepMurkT = exp(-sigmaMurk * ds);

        inScatter += transMedia * stepMediaHalf * transMurk * (scatterAlbedo * lEnv) * (1.0 - stepMurkT);
        transMedia *= stepMediaHalf * stepMediaHalf;
        transMurk *= stepMurkT;
    }

    if (segLen > effLen)
    {
        transMurk *= exp(-baseSigma * (segLen - effLen));
    }

    const float murkAlpha = min(1.0 - transMurk, isAcid ? 0.90 : 0.82) * saturate(murkIntensity);
    const float3 outRgb = min(max(inScatter * max(entryThroughput, (float3)0.0), (float3)0.0), (float3)60000.0);
    if (!all(isfinite(outRgb)) || !isfinite(murkAlpha))
    {
        return (float4)0.0;
    }

    return float4(outRgb, saturate(murkAlpha));
}
#endif

#endif
