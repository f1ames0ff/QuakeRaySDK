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

#define MATERIAL_MAX_ALBEDO_LAYERS 1

#define DESC_SET_TLAS           0
#define DESC_SET_WATER_MURK     1
#define DESC_SET_GLOBAL_UNIFORM 2
#define DESC_SET_TEXTURES       3
#define DESC_SET_LIGHT_SOURCES  4
#define DESC_SET_CLOUD_SHADOW   5

#include "ShaderCommonHLSLFunc.hlsli"
#include "BRDF.hlsli"
#include "Media.hlsli"
#include "UnderwaterAtmosphere.hlsli"
#include "Light.hlsli"
#include "Q2LightGrid.hlsli"
#include "LightVolumeGpu.hlsli"
#include "CloudShadowWorld.hlsli"
#include "WaterMurkCommon.hlsli"

[[vk::binding(BINDING_ACCELERATION_STRUCTURE_MAIN, DESC_SET_TLAS)]]
RaytracingAccelerationStructure topLevelAS;

[[vk::binding(0, DESC_SET_WATER_MURK)]] ConstantBuffer<WaterMurkParams_BT> murkParams;
[[vk::binding(1, DESC_SET_WATER_MURK)]] Texture2D<float4>                  g_murkSurfacePosition;
[[vk::binding(2, DESC_SET_WATER_MURK)]] Texture2D<float4>                  g_murkViewDirection;
[[vk::binding(3, DESC_SET_WATER_MURK)]] Texture2D<float4>                  g_murkThroughput;
[[vk::binding(4, DESC_SET_WATER_MURK)]] Texture2D<float4>                  g_murkGodRaysThroughputDist;
[[vk::binding(5, DESC_SET_WATER_MURK)]] Texture2D<uint4>                   g_murkIsSky;
[[vk::binding(6, DESC_SET_WATER_MURK)]] Texture2D<float4>                  g_murkColorPrev;
[[vk::binding(7, DESC_SET_WATER_MURK)]] Texture2D<float4>                  g_murkGuidePrev;
[[vk::binding(8, DESC_SET_WATER_MURK), vk::image_format("rgba16f")]]
RWTexture2D<float4> g_murkColorOut;
[[vk::binding(9, DESC_SET_WATER_MURK), vk::image_format("rgba32f")]]
RWTexture2D<float4> g_murkGuideOut;
[[vk::binding(10, DESC_SET_WATER_MURK)]] Texture2D<uint> g_murkTileMaskPrev;
[[vk::binding(11, DESC_SET_WATER_MURK), vk::image_format("r8ui")]]
RWTexture2D<uint> g_murkTileMask;
[[vk::binding(12, DESC_SET_WATER_MURK)]] RWStructuredBuffer<uint> g_murkBboxState;

groupshared uint s_tileHasLiquid;
groupshared uint s_tilePrevNonZero;

uint waterMurkPcgHash(uint v)
{
    const uint state = v * 747796405u + 2891336453u;
    const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float waterMurkRand01(inout uint rng)
{
    rng = waterMurkPcgHash(rng);
    return (float)(rng & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

uint waterMurkShadowMask()
{
    const uint baseMask = (globalUniform.rayCullMaskWorld_Shadow != 0u)
        ? globalUniform.rayCullMaskWorld_Shadow
        : globalUniform.rayCullMaskWorld;
    return baseMask & ~uint(INSTANCE_MASK_GLASS | INSTANCE_MASK_REFRACT);
}

uint waterMurkSunMask()
{
    const uint baseMask = (globalUniform.rayCullMaskWorld != 0u)
        ? globalUniform.rayCullMaskWorld
        : waterMurkShadowMask();
    return baseMask & ~uint(INSTANCE_MASK_GLASS | INSTANCE_MASK_REFRACT);
}

bool waterMurkShadowVisible(const float3 origin, const float3 dir, const float maxDistance)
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
    query.TraceRayInline(topLevelAS, RAY_FLAG_NONE, waterMurkShadowMask(), rayDesc);

    while (query.Proceed())
    {
    }

    return query.CommittedStatus() == COMMITTED_NOTHING;
}

bool waterMurkSunVisible(const float3 origin, const float3 toSun, const float maxDistance)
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
    query.TraceRayInline(topLevelAS, RAY_FLAG_NONE, waterMurkSunMask(), rayDesc);

    while (query.Proceed())
    {
    }

    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        return usesSky && ((query.CommittedInstanceID() & uint(INSTANCE_CUSTOM_INDEX_FLAG_SKY)) != 0u);
    }

    return !usesSky;
}

float waterMurkTraceOpaqueDist(const float3 origin, const float3 dir, const float maxDistance)
{
    if (!(maxDistance > 5e-4))
    {
        return maxDistance;
    }

    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER> query;
    RayDesc rayDesc;
    rayDesc.Origin = origin;
    rayDesc.Direction = dir;
    rayDesc.TMin = 2.5e-4;
    rayDesc.TMax = maxDistance;
    query.TraceRayInline(topLevelAS, RAY_FLAG_NONE, waterMurkShadowMask(), rayDesc);

    while (query.Proceed())
    {
    }

    return (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) ? query.CommittedRayT() : maxDistance;
}

float3 waterMurkDiffuseStepPos(
    const float3 stepPos,
    const float3 segOrigin,
    const float3 worldUp,
    const float  tSample,
    const bool   isAcid,
    const float  murkSoftness,
    inout uint   rng)
{
    const float baseDiffR = isAcid
        ? clamp(0.14 + 0.24 * tSample, 0.14, 0.85)
        : clamp(0.18 + 0.34 * tSample, 0.18, 1.25);
    const float diffR = baseDiffR * clamp(murkSoftness, 0.0, 2.0);
    if (!(diffR > 1e-4))
    {
        return stepPos;
    }
    const float z = 2.0 * waterMurkRand01(rng) - 1.0;
    const float phi = 6.2831853 * waterMurkRand01(rng);
    const float rxy = sqrt(max(1.0 - z * z, 0.0));
    const float3 jDir = float3(rxy * cos(phi), rxy * sin(phi), z);
    const float r = diffR * 0.5 * (waterMurkRand01(rng) + waterMurkRand01(rng));
    float3 offset = jDir * r;

    const float upStep = dot(stepPos - segOrigin, worldUp);
    if (upStep < -0.02)
    {
        const float maxUpDelta = max(-0.04 - upStep, 0.0);
        const float upOff = dot(offset, worldUp);
        if (upOff > maxUpDelta)
        {
            offset -= worldUp * (upOff - maxUpDelta);
        }
    }

    const float offLen = length(offset);
    if (!(offLen > 1e-4))
    {
        return stepPos;
    }

    const float3 offDir = offset / offLen;
    const float hitDist = waterMurkTraceOpaqueDist(stepPos, offDir, offLen);
    const float safeLen = (hitDist < offLen) ? max(hitDist - 0.06, 0.0) : offLen;
    return stepPos + offDir * safeLen;
}

float3 waterMurkSampleStepLighting(
    const float3 litPos,
    const float  depthFrac,
    const float  murkSoftness,
    const float  msGain,
    const bool   reuseVisibility,
    inout uint   cachedVisFlags,
    inout uint   rng)
{
    const float inv4Pi = 1.0 / (4.0 * 3.14159265358979323846);
    float3 lEnv = (float3)0.0;

    if (globalUniform.lightVolumeParams.x > 0.5)
    {
        float lvSh[4][3];
        if (q2SampleLightVolumeShChebyshev(litPos, lvSh))
        {
            lEnv += max(float3(lvSh[0][0], lvSh[0][1], lvSh[0][2]), (float3)0.0) * 0.282095;
        }
    }

    if (globalUniform.directionalLightExists != 0u)
    {
        const DirectionalLight sun = decodeAsDirectionalLight(lightSources[LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET]);
        const float2 sunRnd = float2(waterMurkRand01(rng), waterMurkRand01(rng));
        const LightSample sunSample = sampleDirectionalLight(sun, litPos, sunRnd);
        const float3 diff = sunSample.position - litPos;
        const float dist = length(diff);
        if (dist > 1e-5 && sunSample.dw > 0.0 && (getLuminance(sunSample.color) * sunSample.dw) > 1e-6)
        {
            const float3 toSun = diff / dist;
            bool sunVis = false;
            if (reuseVisibility && (cachedVisFlags & 4u) != 0u)
            {
                sunVis = (cachedVisFlags & 1u) != 0u;
            }
            else
            {
                sunVis = waterMurkSunVisible(litPos, toSun, dist);
                cachedVisFlags = (cachedVisFlags & ~1u) | 4u | (sunVis ? 1u : 0u);
            }
            if (sunVis)
            {
#ifdef DESC_SET_CLOUD_SHADOW
                const float cloudTrans = getCloudSunTransmittance(litPos, toSun, true);
#else
                const float cloudTrans = 1.0;
#endif
                lEnv += max(sunSample.color, (float3)0.0) * (sunSample.dw * cloudTrans * inv4Pi);
            }
        }
    }

    if (globalUniform.lightCount > 0u)
    {
        const int gridCell = q2GetLightGridCell(litPos);
        const uint gridCount = q2GetLightGridCount(gridCell);
        if (gridCount > 0u)
        {
            const uint count = min(gridCount, 6u);
            float weightSum = 0.0;
            float selWeight = 0.0;
            float3 selPos = litPos;
            float3 selRad = (float3)0.0;

            for (uint i = 0u; i < count; i++)
            {
                const uint li = q2GetLightGridLight(gridCell, i);
                if (li == uint(LIGHT_INDEX_NONE) ||
                    li < uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) ||
                    li >= uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) + globalUniform.lightCount)
                {
                    continue;
                }

                const float2 pointRnd = float2(waterMurkRand01(rng), waterMurkRand01(rng));
                const float2 memberRnd = float2(waterMurkRand01(rng), waterMurkRand01(rng));
                float memberPdf = 1.0;
                const LightSample s = waterMurkSampleSoftLight(
                    lightSources[li], litPos, pointRnd, memberRnd, depthFrac, murkSoftness, memberPdf);
                const float3 lDiff = s.position - litPos;
                const float dist2 = dot(lDiff, lDiff);
                const float softCoreReg = dist2 / (dist2 + 0.25);
                const float dw = (memberPdf > 1e-6 ? (s.dw / memberPdf) : 0.0) * softCoreReg;
                float3 rad = max(s.color * dw, (float3)0.0);
                const float candLum = getLuminance(rad);
                if (candLum > 16.0)
                {
                    rad *= 16.0 / candLum;
                }
                const float w = min(candLum, 16.0);
                if (w > 1e-6)
                {
                    weightSum += w;
                    if (waterMurkRand01(rng) * weightSum < w)
                    {
                        selPos = s.position;
                        selRad = rad;
                        selWeight = w;
                    }
                }
            }

            if (selWeight > 1e-6 && weightSum > 1e-6)
            {
                const float3 diff = selPos - litPos;
                const float dist = length(diff);
                if (dist > 1e-5)
                {
                    const float3 toLight = diff / dist;
                    bool localVis = false;
                    if (reuseVisibility && (cachedVisFlags & 8u) != 0u)
                    {
                        localVis = (cachedVisFlags & 2u) != 0u;
                    }
                    else
                    {
                        localVis = waterMurkShadowVisible(litPos, toLight, dist);
                        cachedVisFlags = (cachedVisFlags & ~2u) | 8u | (localVis ? 2u : 0u);
                    }
                    if (localVis)
                    {
                        lEnv += selRad * ((weightSum / selWeight) * inv4Pi);
                    }
                }
            }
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

bool waterMurkReprojectHistory(
    const float3 segOrigin,
    const float  segLen,
    const bool   isAcid,
    out float4   outPrevColor)
{
    outPrevColor = (float4)0.0;
    if (murkParams.meta.y == 0u)
    {
        return false;
    }

    const float4 clipPrev = mul(globalUniform.projectionPrev, mul(globalUniform.viewPrev, float4(segOrigin, 1.0)));
    if (!(clipPrev.w > 1e-5))
    {
        return false;
    }

    const float2 prevUv = (clipPrev.xy / clipPrev.w) * 0.5 + 0.5;
    if (any(!isfinite(prevUv)) || any(prevUv < 0.0) || any(prevUv > 1.0))
    {
        return false;
    }

    const int2 halfSize = int2((int)murkParams.dims.x, (int)murkParams.dims.y);
    const float2 prevHalfPos = prevUv * float2(halfSize) - 0.5;
    const int2 b0 = int2(floor(prevHalfPos));
    const float2 fracPos = saturate(prevHalfPos - float2(b0));
    const float maxOriginDrift = max(0.45, 0.12 * length(segOrigin - globalUniform.cameraPosition.xyz));

    float4 sum = (float4)0.0;
    float weightSum = 0.0;

    [unroll]
    for (int dy = 0; dy <= 1; dy++)
    {
        const float wy = (dy == 0) ? (1.0 - fracPos.y) : fracPos.y;
        [unroll]
        for (int dx = 0; dx <= 1; dx++)
        {
            const float wx = (dx == 0) ? (1.0 - fracPos.x) : fracPos.x;
            const int2 c = b0 + int2(dx, dy);
            if (c.x < 0 || c.y < 0 || c.x >= halfSize.x || c.y >= halfSize.y)
            {
                continue;
            }

            const float4 tapGuide = g_murkGuidePrev.Load(int3(c, 0));
            const float tapLen = abs(tapGuide.w);
            if (!isfinite(tapGuide.w) || tapLen <= 0.05 || (tapGuide.w < 0.0) != isAcid)
            {
                continue;
            }

            const float relLenDiff = abs(tapLen - segLen) / max(segLen, 0.25);
            if (relLenDiff >= 0.25 || !all(isfinite(tapGuide.xyz)))
            {
                continue;
            }

            if (length(tapGuide.xyz - segOrigin) >= maxOriginDrift)
            {
                continue;
            }

            const float4 tapCol = g_murkColorPrev.Load(int3(c, 0));
            if (!all(isfinite(tapCol)))
            {
                continue;
            }

            const float w = wx * wy;
            sum += tapCol * w;
            weightSum += w;
        }
    }

    if (!(weightSum > 1e-4))
    {
        return false;
    }

    outPrevColor = sum / weightSum;
    return true;
}

bool findOddLiquidPixel(
    const int2  halfCoord,
    out uint    outMedia,
    out float3  outSegEnd,
    out float3  outSegDir,
    out float   outSegLen,
    out float3  outEntryT,
    out float3  outExitT)
{
    outMedia = MEDIA_TYPE_VACUUM;
    outSegEnd = (float3)0.0;
    outSegDir = (float3)0.0;
    outSegLen = 0.0;
    outEntryT = (float3)1.0;
    outExitT = (float3)1.0;

    const int sep = (int)murkParams.meta.x;
    const int minX = sep;
    const int maxX = sep + max((int)murkParams.dims.z, 1) - 1;
    const int maxY = max((int)murkParams.dims.w, 1) - 1;

    [unroll]
    for (int dy = 0; dy <= 1; dy++)
    {
        [unroll]
        for (int dx = 0; dx <= 1; dx++)
        {
            const int2 cbPix = int2(
                clamp(sep + halfCoord.x * 2 + dx, minX, maxX),
                clamp(halfCoord.y * 2 + dy, 0, maxY));
            const float4 throughputSample = g_murkThroughput.Load(int3(cbPix, 0));
            const uint media = waterMurkDecodeLiquidMedia(throughputSample);
            if (media == MEDIA_TYPE_VACUUM)
            {
                continue;
            }

            if (g_murkIsSky.Load(int3(cbPix, 0)).r != 0u)
            {
                continue;
            }

            const float4 segData = g_murkGodRaysThroughputDist.Load(int3(cbPix, 0));
            const float segLen = segData.a;
            const float3 segEnd = g_murkSurfacePosition.Load(int3(cbPix, 0)).xyz;
            const float3 rawDir = g_murkViewDirection.Load(int3(cbPix, 0)).xyz;
            const float dirLen2 = dot(rawDir, rawDir);
            if (!isfinite(segLen) || !(segLen > 0.05) ||
                !all(isfinite(segEnd)) || !(dirLen2 > 1e-6))
            {
                continue;
            }

            outMedia = media;
            outSegEnd = segEnd;
            outSegDir = rawDir * rsqrt(dirLen2);
            outSegLen = segLen;
            outEntryT = segData.rgb;
            outExitT = throughputSample.rgb;
            return true;
        }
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

    uint media = MEDIA_TYPE_VACUUM;
    float3 segEnd = (float3)0.0;
    float3 segDir = (float3)0.0;
    float segLen = 0.0;
    float3 entryT = (float3)1.0;
    float3 exitT = (float3)1.0;
    float3 segOrigin = (float3)0.0;
    bool pixelHasLiquid = false;

    if (inBounds &&
        cameraDry &&
        globalUniform.debugShowFlags == 0u &&
        (murkIntensity > 1e-4) && (murkDensity > 1e-4) &&
        findOddLiquidPixel(tid, media, segEnd, segDir, segLen, entryT, exitT))
    {
        segOrigin = segEnd - segDir * segLen;
        if (all(isfinite(segOrigin)))
        {
            pixelHasLiquid = true;
            InterlockedOr(s_tileHasLiquid, 1u);
        }
    }

    GroupMemoryBarrierWithGroupSync();

    const bool tileHasLiquid = (s_tileHasLiquid != 0u);
    const bool tilePrevNonZero = (s_tilePrevNonZero != 0u);
    if (groupIndex == 0u)
    {
        g_murkTileMask[int2(groupID.xy)] = tileHasLiquid ? 1u : 0u;
        if (tileHasLiquid)
        {
            const uint maxHxLimit = max(murkParams.dims.x, 1u) - 1u;
            const uint maxHyLimit = max(murkParams.dims.y, 1u) - 1u;
            const uint minHx = min(groupID.x * 8u, maxHxLimit);
            const uint minHy = min(groupID.y * 8u, maxHyLimit);
            const uint maxHx = min(groupID.x * 8u + 7u, maxHxLimit);
            const uint maxHy = min(groupID.y * 8u + 7u, maxHyLimit);
            InterlockedMin(g_murkBboxState[6], minHx);
            InterlockedMin(g_murkBboxState[7], minHy);
            InterlockedMax(g_murkBboxState[8], maxHx);
            InterlockedMax(g_murkBboxState[9], maxHy);
        }
    }

    if (!tileHasLiquid)
    {
        if (inBounds && tilePrevNonZero)
        {
            g_murkColorOut[tid] = (float4)0.0;
            g_murkGuideOut[tid] = (float4)0.0;
        }
        return;
    }

    if (!inBounds)
    {
        return;
    }

    if (!pixelHasLiquid)
    {
        g_murkColorOut[tid] = (float4)0.0;
        g_murkGuideOut[tid] = (float4)0.0;
        return;
    }

    const bool isAcid = (media == MEDIA_TYPE_ACID);
    const float signedLen = isAcid ? -segLen : segLen;
    const float clearStart = isAcid ? 0.15 : 0.35;
    const float clearRamp = isAcid ? 0.55 : 1.15;
    const float maxMarchedDist = isAcid ? 10.0 : 20.0;
    const float tStart = min(clearStart, segLen);
    const float effEnd = min(segLen, maxMarchedDist);

    if (!(effEnd > tStart + 0.02))
    {
        g_murkColorOut[tid] = (float4)0.0;
        g_murkGuideOut[tid] = float4(segOrigin, signedLen);
        return;
    }

    float4 prevColor = (float4)0.0;
    const bool hasHistory = waterMurkReprojectHistory(segOrigin, segLen, isAcid, prevColor);
    const int stepCount = hasHistory ? 2 : 3;
    const bool isShallowSegment = (effEnd - tStart) < 0.95;

    float3 activeWaterColor = globalUniform.waterColorAndDensity.rgb;
    const float3 mediaExt = waterMurkRecoverMediaExt(media, entryT, exitT, segLen, activeWaterColor);
    const float3 scatterAlbedo = underwaterMurkScatterAlbedo(media, activeWaterColor, murkIntensity);
    const float3 worldUp = (dot(globalUniform.worldUpVector.xyz, globalUniform.worldUpVector.xyz) > 1e-4)
        ? normalize(globalUniform.worldUpVector.xyz)
        : float3(0.0, 0.0, 1.0);
    const float3 drift = isAcid
        ? (float3(0.08, -0.06, 0.0) + worldUp * 0.14)
        : float3(0.18, 0.11, 0.02);
    const float noiseFreq = isAcid ? 0.55 : 0.35;
    const float baseSigma = (isAcid ? 0.17 : 0.078) * murkDensity;
    const float msGain = isAcid ? 1.55 : 1.30;
    const float maxAlpha = isAcid ? 0.72 : 0.58;

    uint rng = waterMurkPcgHash((uint)tid.x ^ waterMurkPcgHash((uint)tid.y ^ waterMurkPcgHash(murkParams.meta.z * 747796405u + 1u)));
    const float rawSoft = asfloat(murkParams.meta.w);
    const float murkSoftness = isfinite(rawSoft) ? clamp(rawSoft, 0.0, 2.0) : 1.0;
    const float dt = (effEnd - tStart) / (float)stepCount;
    float3 accumRgb = (float3)0.0;
    float3 mediaTrans = exp(-tStart * mediaExt);
    float murkTrans = 1.0;
    uint cachedVisFlags = 0u;

    for (int step = 0; step < stepCount; step++)
    {
        const float jitterT = lerp(0.08, 0.92, waterMurkRand01(rng));
        const float tSample = tStart + ((float)step + jitterT) * dt;
        const float nearFade = smoothstep(clearStart, clearStart + clearRamp, tSample);
        const float3 stepPos = segOrigin + segDir * min(tSample, max(segLen - 0.06, 0.02));
        const float turb = underwaterValueNoise3D(stepPos * noiseFreq - drift * globalUniform.time);
        const float sigma = baseSigma * nearFade * lerp(0.86, 1.14, turb) * saturate(murkIntensity);
        if (sigma > 1e-5)
        {
            const float depthFrac = saturate(tSample / 3.0);
            const float3 litPos = waterMurkDiffuseStepPos(stepPos, segOrigin, worldUp, tSample, isAcid, murkSoftness, rng);
            const bool reuseVis = isShallowSegment && ((step & 1) != 0);
            const float3 lEnv = waterMurkSampleStepLighting(litPos, depthFrac, murkSoftness, msGain, reuseVis, cachedVisFlags, rng);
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
    float4 curVal = float4(
        min(max(accumRgb * alphaScale, (float3)0.0), (float3)60000.0),
        murkAlpha);
    if (!all(isfinite(curVal)))
    {
        curVal = (float4)0.0;
    }

    float4 result = curVal;
    if (hasHistory)
    {
        const float curLum = getLuminance(curVal.rgb);
        const float prevLum = getLuminance(prevColor.rgb);
        const bool flashDelta = abs(curLum - prevLum) > 0.08 &&
            (curLum > prevLum * 3.5 || prevLum > curLum * 3.5);
        const float blendW = flashDelta ? 0.45 : 0.90;
        result = lerp(curVal, prevColor, blendW);
    }

    g_murkColorOut[tid] = float4(min(max(result.rgb, (float3)0.0), (float3)60000.0), saturate(result.a));
    g_murkGuideOut[tid] = float4(segOrigin, signedLen);
}
