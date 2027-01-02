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
// Stage 4 of the compute LightVolume update: one 8x8 workgroup per updated probe loads up to
// 64 traced/shaded rays into LDS, integrates cosine-weighted RGB9E5 octahedral irradiance and
// cos^4 directional Chebyshev depth moments, writes 10x10 mirrored borders, and updates SH4.

#define DESC_SET_GLOBAL_UNIFORM 2
#define DESC_SET_LIGHT_SOURCES 6
#define QR_LIGHT_VOLUME_PROBES_WRITEABLE 1
#define QR_LIGHT_VOLUME_OCTA_WRITEABLE 1
#define DESC_SET_CUBEMAPS 7
#define DESC_SET_RENDER_CUBEMAP 8
#include "ShaderCommonHLSL.hlsli"
#include "ShaderCommonHLSLFunc.hlsli"
#include "Random.hlsli"
#include "LightVolumeGpu.hlsli"
#include "RadianceCache.hlsli"

[[vk::binding(BINDING_CUBEMAPS, DESC_SET_CUBEMAPS)]] TextureCube globalCubemaps[];
[[vk::binding(BINDING_CUBEMAPS_SAMPLER, DESC_SET_CUBEMAPS)]] SamplerState globalCubemaps_Sampler[];
[[vk::binding(BINDING_RENDER_CUBEMAP, DESC_SET_RENDER_CUBEMAP)]] TextureCube renderCubemap;
[[vk::binding(BINDING_RENDER_CUBEMAP_SAMPLER, DESC_SET_RENDER_CUBEMAP)]] SamplerState renderCubemap_Sampler;
[[vk::binding(BINDING_RENDER_CUBEMAP_ENV, DESC_SET_RENDER_CUBEMAP)]] TextureCube renderCubemapEnv;
[[vk::binding(BINDING_RENDER_CUBEMAP_ENV_SAMPLER, DESC_SET_RENDER_CUBEMAP)]] SamplerState renderCubemapEnv_Sampler;

#define Q2_LIGHT_VOLUME_MIN_RAYS 16u
#define Q2_RNG_VOLUME_BASE 800u
#define Q2_RNG_VOLUME_STRIDE 12u
#define Q2_LV_SKY_DIFFUSE_BOUNCE_LOD 6.0

float3 evalVolumeIntegrateSkyRadiance(float3 direction)
{
    const float lod = min(Q2_LV_SKY_DIFFUSE_BOUNCE_LOD, max(globalUniform.skyAmbientLod, 0.0));
    const uint skyType = globalUniform.skyType;
    float3 col = globalUniform.skyColorDefault.xyz;

    if (skyType == SKY_TYPE_RASTERIZED_GEOMETRY)
    {
        col = renderCubemap.SampleLevel(renderCubemap_Sampler, direction, lod).rgb * globalUniform.skyColorMultiplier;
    }
    else if (skyType == SKY_TYPE_PROCEDURAL)
    {
        col = renderCubemapEnv.SampleLevel(renderCubemapEnv_Sampler, direction, lod).rgb;
    }
    else if (skyType == SKY_TYPE_CUBEMAP)
    {
        direction = mul((float3x3)globalUniform.skyCubemapRotationTransform, direction);
        col = globalCubemaps[NonUniformResourceIndex(globalUniform.skyCubemapIndex)]
                  .SampleLevel(globalCubemaps_Sampler[NonUniformResourceIndex(globalUniform.skyCubemapIndex)], direction, lod)
                  .rgb * globalUniform.skyColorMultiplier;
    }
    else
    {
        col *= globalUniform.skyColorMultiplier;
    }

    return max(col * max(globalUniform.skyLightMultiplier, 0.0), (float3)0.0);
}

groupshared float4 s_rayDirDist[Q2_LIGHT_VOLUME_MAX_RAYS];
groupshared float3 s_rayRad[Q2_LIGHT_VOLUME_MAX_RAYS];
groupshared uint   s_rayKind[Q2_LIGHT_VOLUME_MAX_RAYS];
groupshared uint   s_waveValid[8];
groupshared uint   s_waveBack[8];
groupshared float  s_waveDist[8];
groupshared float  s_waveDistSq[8];
groupshared float  s_waveLumSum[8];
groupshared float3 s_waveTop3[8];
groupshared float3 s_waveSh[8][4];
groupshared uint   s_tileColor[Q2_LIGHT_VOLUME_OCTA_INNER][Q2_LIGHT_VOLUME_OCTA_INNER];
groupshared float2 s_tileVis[Q2_LIGHT_VOLUME_OCTA_INNER][Q2_LIGHT_VOLUME_OCTA_INNER];
groupshared uint   s_probeValidRays;
groupshared uint   s_probeBackHits;
groupshared float  s_probeMeanDist;
groupshared float  s_probeMeanDistSq;
groupshared float  s_probeOutlierCap;
groupshared float  s_probeBlendAlpha;
groupshared bool   s_probeHasValidHistory;
groupshared bool   s_probeReject;

float3 insertTop3(float3 res, const float v)
{
    if (v > res.x)
    {
        return float3(v, res.x, res.y);
    }
    if (v > res.y)
    {
        return float3(res.x, v, res.y);
    }
    if (v > res.z)
    {
        res.z = v;
    }
    return res;
}

float3 mergeTop3(const float3 a, const float3 b)
{
    return insertTop3(insertTop3(insertTop3(a, b.x), b.y), b.z);
}

int2 getPerimeterCoord(const uint idx)
{
    if (idx < 10u)
    {
        return int2(int(idx), 0);
    }
    if (idx < 20u)
    {
        return int2(int(idx - 10u), 9);
    }
    if (idx < 28u)
    {
        return int2(0, int(idx - 19u));
    }
    return int2(9, int(idx - 27u));
}

[numthreads(8, 8, 1)]
void main(
    uint3 groupID : SV_GroupID,
    uint3 groupThreadID : SV_GroupThreadID,
    uint  groupIndex : SV_GroupIndex)
{
    if (!(globalUniform.lightVolumeParams.x > 0.0))
    {
        return;
    }

    const uint invocation = groupID.x;
    ShLightVolumeInvocation inv;
    if (!q2LightVolumeResolveInvocation(invocation, inv))
    {
        return;
    }

    const uint rayCount = clamp(uint(globalUniform.lightVolumeParams.z + 0.5),
                                Q2_LIGHT_VOLUME_MIN_RAYS, Q2_LIGHT_VOLUME_MAX_RAYS);

    uint myValid = 0u;
    uint myBack = 0u;
    float myDist = 0.0;
    float myDistSq = 0.0;
    float myLum = 0.0;
    float myTopLum = 0.0;

    if (groupIndex < rayCount)
    {
        const uint seed = getRandomSeed(int2(int(inv.probeLocalIndex), int(inv.seedSalt)), globalUniform.frameId);
        const uint salt = Q2_RNG_VOLUME_BASE + groupIndex * Q2_RNG_VOLUME_STRIDE;
        const float3 dir = q2SampleVolumeRayDirection(groupIndex, rayCount, rnd16_2(seed, salt));
        const ShLightVolumeHit hitRecord = lightVolumeHits[invocation * rayCount + groupIndex];
        const uint flags = q2UnpackLightVolumeHitFlags(hitRecord.packedBaryAndFlags);
        const float dist = asfloat(hitRecord.hitDistanceBits);

        float3 rad = (float3)0.0;
        uint kind = 0u;
        if ((flags & (Q2_LIGHT_VOLUME_HIT_FLAG_VALID | Q2_LIGHT_VOLUME_HIT_FLAG_SKY)) != 0u)
        {
            kind = 1u;
            if ((flags & Q2_LIGHT_VOLUME_HIT_FLAG_SHADED) != 0u)
            {
                rad = decodeE5B9G9R9(hitRecord.word0);
            }
            else if ((flags & Q2_LIGHT_VOLUME_HIT_FLAG_SKY) != 0u)
            {
                kind = 2u;
                rad = evalVolumeIntegrateSkyRadiance(dir);
            }
            else if ((flags & Q2_LIGHT_VOLUME_HIT_FLAG_READ_WRC_SLOT) != 0u &&
                     hitRecord.word0 < Q2_RADIANCE_CACHE_SIZE)
            {
                rad = decodeE5B9G9R9(radianceCache[hitRecord.word0].packedRadiance);
            }
            if (!all(isfinite(rad)))
            {
                rad = (float3)0.0;
            }
        }

        const float safeDist = isfinite(dist) ? dist : 0.0;
        const float3 safeRad = max(rad, (float3)0.0);
        const float rLum = (kind != 0u) ? getLuminance(safeRad) : 0.0;
        s_rayDirDist[groupIndex] = float4(dir, safeDist);
        s_rayRad[groupIndex] = safeRad;
        s_rayKind[groupIndex] = kind;
        myValid = (kind != 0u) ? 1u : 0u;
        myBack = (kind == 0u) ? 1u : 0u;
        myDist = (kind != 0u) ? safeDist : 0.0;
        myDistSq = (kind != 0u) ? (safeDist * safeDist) : 0.0;
        myLum = rLum;
        myTopLum = (kind == 1u) ? rLum : 0.0;
    }

    if (groupIndex == 0u)
    {
        const ShLightVolumeProbe prev = lightVolumeProbes[inv.probeIndex];
        const float prevValidity = prev.meta.x;
        const float prevSum = prev.sh[0][0] + prev.sh[0][1] + prev.sh[0][2];
        const bool hasHistory =
            (globalUniform.frameId >= Q2_LIGHT_VOLUME_CASCADES) &&
            (globalUniform.restirParams.z == 0u) &&
            (asuint(prev.meta.w) == inv.cellTag) &&
            isfinite(prevValidity) && (prevValidity > 0.0) &&
            isfinite(prevSum);

        const bool probeStale = q2LightVolumeIsProbeHistoryStale(inv.probePosition, inv.cellSize * 1.5);
        const bool isLightDirty = q2LightVolumeIsLightDirty(inv.probePosition, inv.cellSize * 1.5);
        const bool isGeomDirty = q2LightVolumeIsPointDirty(inv.probePosition, inv.cellSize * 1.5);
        const float baseAlpha = probeStale ? 1.0 : (isLightDirty ? 0.35 : (isGeomDirty ? 0.16 : 0.08));
        s_probeHasValidHistory = hasHistory;
        s_probeBlendAlpha = hasHistory
            ? saturate(max(baseAlpha, inv.convergeAlpha))
            : 1.0;
    }

    const uint laneCount = max(WaveGetLaneCount(), 1u);
    const uint waveIdx = groupIndex / laneCount;
    const uint numWaves = (64u + laneCount - 1u) / laneCount;
    const uint laneIdx = WaveGetLaneIndex();

    const uint wValid = WaveActiveSum(myValid);
    const uint wBack = WaveActiveSum(myBack);
    const float wDist = WaveActiveSum(myDist);
    const float wDistSq = WaveActiveSum(myDistSq);
    const float wLum = WaveActiveSum(myLum);
    const float l1 = WaveActiveMax(myTopLum);
    const uint first1 = WaveActiveMin((myTopLum == l1 && l1 > 0.0) ? laneIdx : 999u);
    const float v2 = (laneIdx == first1) ? 0.0 : myTopLum;
    const float l2 = WaveActiveMax(v2);
    const uint first2 = WaveActiveMin((v2 == l2 && l2 > 0.0) ? laneIdx : 999u);
    const float v3 = (laneIdx == first2) ? 0.0 : v2;
    const float l3 = WaveActiveMax(v3);

    if (WaveIsFirstLane())
    {
        s_waveValid[waveIdx] = wValid;
        s_waveBack[waveIdx] = wBack;
        s_waveDist[waveIdx] = wDist;
        s_waveDistSq[waveIdx] = wDistSq;
        s_waveLumSum[waveIdx] = wLum;
        s_waveTop3[waveIdx] = float3(l1, l2, l3);
    }

    GroupMemoryBarrierWithGroupSync();

    if (groupIndex == 0u)
    {
        uint validRays = 0u;
        uint backHits = 0u;
        float sumDist = 0.0;
        float sumDistSq = 0.0;
        float sumRayLum = 0.0;
        float3 top3 = (float3)0.0;
        for (uint w = 0u; w < numWaves; w++)
        {
            validRays += s_waveValid[w];
            backHits += s_waveBack[w];
            sumDist += s_waveDist[w];
            sumDistSq += s_waveDistSq[w];
            sumRayLum += s_waveLumSum[w];
            top3 = mergeTop3(top3, s_waveTop3[w]);
        }
        const float maxRayLum = top3.x;
        const float secondMaxRayLum = top3.y;
        const float thirdMaxRayLum = top3.z;

        const bool probeReject = (validRays == 0u || backHits * 10u > rayCount);
        float outlierCap = 0.0;
        if (!probeReject && validRays >= 6u && maxRayLum > 1e-6)
        {
            const float trimmedDenom = float(max(int(validRays) - 2, 1));
            const float trimmedMean = max(sumRayLum - maxRayLum - secondMaxRayLum, 0.0) / trimmedDenom;
            const float af = (globalUniform.antiFireflyEnabled != 0u) ? 1.0 : 0.0;
            const float consensusLum = max(trimmedMean * 2.0, secondMaxRayLum * lerp(1.0, 0.65, af));
            const float baseCap = consensusLum * lerp(4.0, 2.5, af) + trimmedMean * 2.0 + lerp(0.10, 0.04, af);
            const float sunOutlierFloor = (globalUniform.directionalLightExists != 0u)
                ? globalUniform.sunBounce.z
                : 0.0;
            const float cap = max(baseCap, sunOutlierFloor);
            if (maxRayLum > cap)
            {
                outlierCap = cap;
            }
        }

        s_probeValidRays = validRays;
        s_probeBackHits = backHits;
        s_probeMeanDist = (validRays > 0u) ? (sumDist / float(validRays)) : 0.0;
        s_probeMeanDistSq = (validRays > 0u) ? (sumDistSq / float(validRays)) : 0.0;
        s_probeReject = probeReject;
        s_probeOutlierCap = outlierCap;
    }

    GroupMemoryBarrierWithGroupSync();

    if (s_probeOutlierCap > 0.0 && groupIndex < rayCount && s_rayKind[groupIndex] == 1u)
    {
        const float rLum = getLuminance(s_rayRad[groupIndex]);
        if (rLum > s_probeOutlierCap && rLum > 1e-6)
        {
            const float ex = rLum - s_probeOutlierCap;
            const float softL = s_probeOutlierCap + (ex * s_probeOutlierCap * 0.25) / (ex + s_probeOutlierCap * 1.5);
            s_rayRad[groupIndex] *= (softL / rLum);
        }
    }

    GroupMemoryBarrierWithGroupSync();

    const bool writeAtlas =
        (globalUniform.lightVolumeAtlasParams.x > 0u) &&
        (inv.probeIndex < globalUniform.lightVolumeAtlasParams.w);
    const int2 tileOrigin = q2ProbeAtlasOrigin(inv.probeIndex);
    const int2 innerCoord = int2(groupThreadID.xy) + int2(1, 1);
    const float blendAlpha = s_probeBlendAlpha;
    const bool hasHistory = s_probeHasValidHistory;

    if (!s_probeReject)
    {
        const float2 texelUv = (float2(groupThreadID.xy) + 0.5) / float(Q2_LIGHT_VOLUME_OCTA_INNER);
        const float3 texelDir = q2OctaDecode(texelUv);

        float3 radAccum = (float3)0.0;
        float cosSum = 0.0;
        float2 visAccum = (float2)0.0;
        float visWSum = 0.0;

        for (uint r = 0u; r < rayCount; r++)
        {
            if (s_rayKind[r] == 0u)
            {
                continue;
            }

            const float4 rayInfo = s_rayDirDist[r];
            const float cosTheta = max(dot(texelDir, rayInfo.xyz), 0.0);
            if (!(cosTheta > 0.0))
            {
                continue;
            }

            radAccum += s_rayRad[r] * cosTheta;
            cosSum += cosTheta;

            const float cos2 = cosTheta * cosTheta;
            const float visW = cos2 * cos2;
            visAccum += float2(rayInfo.w, rayInfo.w * rayInfo.w) * visW;
            visWSum += visW;
        }

        float3 curIrr = (cosSum > 1e-4) ? (Q2_LIGHT_VOLUME_PI * radAccum / cosSum) : (float3)0.0;
        float2 curVis = (visWSum > 1e-5)
            ? (visAccum / visWSum)
            : float2(s_probeMeanDist, s_probeMeanDistSq);

        if (writeAtlas && hasHistory && blendAlpha < 1.0)
        {
            const float3 prevIrr = decodeE5B9G9R9(q2LightVolumeOctaColor[tileOrigin + innerCoord].x);
            const float2 prevVis = q2LightVolumeOctaVis[tileOrigin + innerCoord].xy;
            if (all(isfinite(prevIrr)))
            {
                const float prevIrLum = getLuminance(prevIrr);
                const float curIrLum = getLuminance(curIrr);
                const float texelAlpha =
                    (blendAlpha > 0.5 && prevIrLum > 0.008 && curIrLum < prevIrLum * 0.25)
                    ? 1.0
                    : blendAlpha;
                curIrr = lerp(prevIrr, curIrr, texelAlpha);
            }
            if (all(isfinite(prevVis)) && prevVis.x > 0.0)
            {
                curVis = lerp(prevVis, curVis, blendAlpha);
            }
        }

        const uint packedColor = encodeE5B9G9R9(max(curIrr, (float3)0.0));
        s_tileColor[groupThreadID.y][groupThreadID.x] = packedColor;
        s_tileVis[groupThreadID.y][groupThreadID.x] = curVis;

        if (writeAtlas)
        {
            q2LightVolumeOctaColor[tileOrigin + innerCoord] = uint4(packedColor, 0u, 0u, 0u);
            q2LightVolumeOctaVis[tileOrigin + innerCoord] = float4(curVis.x, curVis.y, 0.0, 0.0);
        }
    }
    else if (writeAtlas)
    {
        const ShLightVolumeProbe prev = lightVolumeProbes[inv.probeIndex];
        const float rejectDecay = (s_probeValidRays == 0u || s_probeBackHits * 2u >= rayCount)
            ? max(blendAlpha, 0.5)
            : blendAlpha;
        const float decayedValidity = hasHistory ? (saturate(prev.meta.x) * (1.0 - rejectDecay)) : 0.0;

        if (decayedValidity >= 0.2)
        {
            s_tileColor[groupThreadID.y][groupThreadID.x] = q2LightVolumeOctaColor[tileOrigin + innerCoord].x;
            s_tileVis[groupThreadID.y][groupThreadID.x] = q2LightVolumeOctaVis[tileOrigin + innerCoord].xy;
        }
        else
        {
            s_tileColor[groupThreadID.y][groupThreadID.x] = 0u;
            s_tileVis[groupThreadID.y][groupThreadID.x] = float2(0.0, 0.0);
            q2LightVolumeOctaColor[tileOrigin + innerCoord] = uint4(0u, 0u, 0u, 0u);
            q2LightVolumeOctaVis[tileOrigin + innerCoord] = float4(0.0, 0.0, 0.0, 0.0);
        }
    }

    float3 mySh0 = (float3)0.0;
    float3 mySh1 = (float3)0.0;
    float3 mySh2 = (float3)0.0;
    float3 mySh3 = (float3)0.0;
    if (!s_probeReject && groupIndex < rayCount && s_rayKind[groupIndex] != 0u)
    {
        const float3 dir = s_rayDirDist[groupIndex].xyz;
        const float3 rad = s_rayRad[groupIndex];
        mySh0 = rad * 0.282095;
        mySh1 = rad * (0.488603 * dir.x);
        mySh2 = rad * (0.488603 * dir.y);
        mySh3 = rad * (0.488603 * dir.z);
    }

    const float3 wSh0 = WaveActiveSum(mySh0);
    const float3 wSh1 = WaveActiveSum(mySh1);
    const float3 wSh2 = WaveActiveSum(mySh2);
    const float3 wSh3 = WaveActiveSum(mySh3);
    if (WaveIsFirstLane())
    {
        s_waveSh[waveIdx][0] = wSh0;
        s_waveSh[waveIdx][1] = wSh1;
        s_waveSh[waveIdx][2] = wSh2;
        s_waveSh[waveIdx][3] = wSh3;
    }

    GroupMemoryBarrierWithGroupSync();

    if (writeAtlas && groupIndex < 36u)
    {
        const int2 borderCoord = getPerimeterCoord(groupIndex);
        const int2 srcInner = q2MapOctaBorderTexel(borderCoord);
        const uint packed = s_tileColor[srcInner.y - 1][srcInner.x - 1];
        const float2 vis = s_tileVis[srcInner.y - 1][srcInner.x - 1];
        q2LightVolumeOctaColor[tileOrigin + borderCoord] = uint4(packed, 0u, 0u, 0u);
        q2LightVolumeOctaVis[tileOrigin + borderCoord] = float4(vis.x, vis.y, 0.0, 0.0);
    }

    if (groupIndex == 0u)
    {
        float sh[4][3];
        if (!s_probeReject)
        {
            float3 totSh[4] = { (float3)0.0, (float3)0.0, (float3)0.0, (float3)0.0 };
            for (uint w = 0u; w < numWaves; w++)
            {
                totSh[0] += s_waveSh[w][0];
                totSh[1] += s_waveSh[w][1];
                totSh[2] += s_waveSh[w][2];
                totSh[3] += s_waveSh[w][3];
            }
            [unroll]
            for (uint band = 0u; band < 4u; band++)
            {
                sh[band][0] = totSh[band].x;
                sh[band][1] = totSh[band].y;
                sh[band][2] = totSh[band].z;
            }
            q2LightVolumeNormalize(sh, rayCount);
            const float validity = saturate(1.0 - float(s_probeBackHits) / float(max(rayCount, 1u)));
            q2StoreLightVolumeProbeEma(
                inv.probeIndex, inv.probeIndex, sh, validity,
                s_probeMeanDist, s_probeMeanDistSq, inv.cellTag, blendAlpha);
        }
        else
        {
            for (uint band = 0u; band < 4u; band++)
            {
                for (uint ch = 0u; ch < 3u; ch++)
                {
                    sh[band][ch] = 0.0;
                }
            }
            const float rejectDecay = (s_probeValidRays == 0u || s_probeBackHits * 2u >= rayCount)
                ? max(blendAlpha, 0.5)
                : blendAlpha;
            q2StoreLightVolumeProbeEma(
                inv.probeIndex, inv.probeIndex, sh, 0.0, 0.0, 0.0, inv.cellTag, rejectDecay);
        }
    }
}
