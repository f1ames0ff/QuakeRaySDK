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

#define DESC_SET_SMOKE_LIGHT    0
#define DESC_SET_GLOBAL_UNIFORM 1
#define DESC_SET_TLAS           2
#define DESC_SET_LIGHT_SOURCES  3
#define DESC_SET_TEXTURES       4

#include "ShaderCommonHLSLFunc.hlsli"
#include "Random.hlsli"
#include "Light.hlsli"
#include "Q2ClusterLights.hlsli"
#include "Q2LightGrid.hlsli"
#include "LightVolumeGpu.hlsli"
#include "TransparencyFroxels.hlsli"
#include "VolumetricSmokeCommon.hlsli"

[[vk::binding(0, DESC_SET_SMOKE_LIGHT)]] ConstantBuffer<VolumetricSmokeParams_BT> smokeParams;
[[vk::binding(1, DESC_SET_SMOKE_LIGHT)]] StructuredBuffer<ShVolumetricSmokePuff> smokePuffs;
[[vk::binding(2, DESC_SET_SMOKE_LIGHT)]] RWStructuredBuffer<ShVolumetricSmokeLit> smokeLit;
[[vk::binding(3, DESC_SET_SMOKE_LIGHT)]] TextureCube<float4> smokeEnvCubemap;
[[vk::binding(4, DESC_SET_SMOKE_LIGHT)]] SamplerState smokeEnvSampler;
[[vk::binding(0, DESC_SET_TLAS)]] RaytracingAccelerationStructure topLevelAS;

#define VOL_SMOKE_SHADOW_EPS      2.5e-4
#define VOL_SMOKE_DIRECT_STRENGTH 1.55
#define VOL_SMOKE_AMBIENT_GAIN    0.28
#define VOL_SMOKE_MIN_LIGHT       0.012
#define VOL_SMOKE_CLUSTER_SCAN    24u

float smokeVolHash(const float3 p)
{
    const float3 q = frac(p * 0.1031);
    const float d = dot(q, q.yzx + 33.33);
    return frac((q.x + q.y + d) * q.z);
}

bool smokeVolVisible(const float3 start, const float3 dir, const float maxDistance, const uint traceMask)
{
    if (maxDistance <= VOL_SMOKE_SHADOW_EPS * 2.0)
    {
        return true;
    }

    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;

    const float maxRange = max(globalUniform.rayLength, 16.0);

    RayDesc rayDesc;
    rayDesc.Origin = start;
    rayDesc.Direction = dir;
    rayDesc.TMin = VOL_SMOKE_SHADOW_EPS;
    rayDesc.TMax = min(max(0.0, maxDistance - VOL_SMOKE_SHADOW_EPS), maxRange);

    query.TraceRayInline(topLevelAS,
                         RAY_FLAG_NONE,
                         traceMask,
                         rayDesc);

    while (query.Proceed())
    {
    }

    return query.CommittedStatus() == COMMITTED_NOTHING;
}

bool smokeSkyRayVisible(const float3 start, const float3 dir, const float maxDistance, const uint traceMask)
{
    if (maxDistance <= VOL_SMOKE_SHADOW_EPS)
    {
        return false;
    }

    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;

    const float maxRange = max(globalUniform.rayLength, 16.0);

    RayDesc rayDesc;
    rayDesc.Origin = start;
    rayDesc.Direction = dir;
    rayDesc.TMin = VOL_SMOKE_SHADOW_EPS;
    rayDesc.TMax = min(max(VOL_SMOKE_SHADOW_EPS * 2.0, maxDistance), maxRange);

    query.TraceRayInline(topLevelAS,
                         RAY_FLAG_NONE,
                         traceMask,
                         rayDesc);

    while (query.Proceed())
    {
    }

    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        return (query.CommittedInstanceID() & uint(INSTANCE_CUSTOM_INDEX_FLAG_SKY)) != 0u;
    }

    return (globalUniform.rayCullMaskWorld & uint(INSTANCE_MASK_WORLD_2)) == 0u;
}

float3 smokeSafeTapOrigin(const float3 center, const float3 offset, const uint traceMask)
{
    const float offLen = length(offset);
    if (offLen <= VOL_SMOKE_SHADOW_EPS * 2.0)
    {
        return center;
    }

    return smokeVolVisible(center, offset / offLen, offLen + VOL_SMOKE_SHADOW_EPS * 2.0, traceMask)
        ? (center + offset)
        : center;
}

bool smokeSampleLightVolumeShVisibilityAwareBox(
    const bool isCascade,
    const uint volumeIndex,
    const uint volumeTagId,
    const float3 boxOrigin,
    const float3 halfExtents,
    const float3 position,
    const uint traceMask,
    out float outSh[4][3])
{
    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            outSh[band][channel] = 0.0;
        }
    }

    const uint dim = isCascade ? Q2_LIGHT_VOLUME_DIM : Q2_LIGHT_VOLUME_LOCAL_DIM;
    const float3 cellSize3 = (halfExtents * 2.0) / float(dim);
    const float minCellSize = min(cellSize3.x, min(cellSize3.y, cellSize3.z));
    const float3 index = (position - boxOrigin) / cellSize3 + float(dim) * 0.5;

    int3 base;
    float3 frac;
    for (uint axis = 0u; axis < 3u; axis++)
    {
        const float baseValue = floor(index[axis] - 0.5);
        base[axis] = clamp(int(baseValue), 0, int(dim) - 2);
        frac[axis] = clamp(index[axis] - 0.5 - float(base[axis]), 0.0, 1.0);
    }

    const int3 gridBase = isCascade ? q2LightVolumeCascadeBaseCell(volumeIndex) : int3(0, 0, 0);
    const uint localVolumeStart = Q2_LIGHT_VOLUME_CASCADE_PROBE_COUNT +
        volumeIndex * Q2_LIGHT_VOLUME_PROBES_PER_LOCAL;

    const uint maxAtlasProbes = globalUniform.lightVolumeAtlasParams.w;
    const bool atlasReady = (globalUniform.lightVolumeAtlasParams.x > 0u && maxAtlasProbes > 0u);
    float weightSum = 0.0;

    for (uint dz = 0u; dz < 2u; dz++)
    {
        const float wz = dz != 0u ? frac.z : (1.0 - frac.z);
        for (uint dy = 0u; dy < 2u; dy++)
        {
            const float wy = dy != 0u ? frac.y : (1.0 - frac.y);
            for (uint dx = 0u; dx < 2u; dx++)
            {
                const float wx = dx != 0u ? frac.x : (1.0 - frac.x);
                const int3 cellCoord = gridBase + base + int3(int(dx), int(dy), int(dz));
                const uint probeIdx = isCascade
                    ? q2LightVolumeCascadeToroidalIndex(volumeIndex, cellCoord)
                    : (localVolumeStart + uint((cellCoord.z * int(dim) + cellCoord.y) * int(dim) + cellCoord.x));
                if (probeIdx >= Q2_LIGHT_VOLUME_TOTAL_PROBES)
                {
                    continue;
                }

                const ShLightVolumeProbe probe = lightVolumeProbes[probeIdx];
                const uint expectedTag = q2LightVolumePackCellTag(volumeTagId, cellCoord);
                const float validity = probe.meta.x;
                if (asuint(probe.meta.w) != expectedTag || !isfinite(validity) || !(validity > 0.0))
                {
                    continue;
                }

                const float3 probePos = isCascade
                    ? ((float3(cellCoord) + 0.5) * cellSize3.x)
                    : (boxOrigin - halfExtents + (float3(cellCoord) + 0.5) * cellSize3);

                float w = wx * wy * wz * min(validity, 1.0);
                const float3 toProbe = probePos - position;
                const float dist = length(toProbe);

                float dirMeanDist = probe.meta.y;
                float dirMeanDistSq = probe.meta.z;
                if (atlasReady && probeIdx < maxAtlasProbes && dist > 1e-4)
                {
                    const int2 tileOrigin = q2ProbeAtlasOrigin(probeIdx);
                    const float2 visUv = q2OctaEncode(-toProbe / dist);
                    const float2 visMoments = q2SampleOctaVisTile4Tap(tileOrigin, visUv);
                    if (isfinite(visMoments.x) && visMoments.x > 0.0)
                    {
                        dirMeanDist = visMoments.x;
                        dirMeanDistSq = isfinite(visMoments.y) ? visMoments.y : probe.meta.z;
                    }
                }

                if (isfinite(dirMeanDist) && dirMeanDist > 0.0 && dist > dirMeanDist)
                {
                    const float safeMeanSq = isfinite(dirMeanDistSq) ? dirMeanDistSq : (dirMeanDist * dirMeanDist);
                    const float minVar = (minCellSize * 0.05) * (minCellSize * 0.05);
                    const float variance = max(abs(safeMeanSq - dirMeanDist * dirMeanDist), minVar);
                    const float diff = dist - dirMeanDist;
                    const float chebyshev = variance / (variance + diff * diff);
                    w *= chebyshev * chebyshev * chebyshev;
                }

                if (w <= 0.015)
                {
                    continue;
                }

                if (dist > VOL_SMOKE_SHADOW_EPS * 2.0 &&
                    !smokeVolVisible(position, toProbe / dist, dist, traceMask))
                {
                    continue;
                }

                for (uint band = 0u; band < 4u; band++)
                {
                    for (uint channel = 0u; channel < 3u; channel++)
                    {
                        outSh[band][channel] += probe.sh[band][channel] * w;
                    }
                }
                weightSum += w;
            }
        }
    }

    if (!(weightSum > 1e-4))
    {
        return false;
    }

    const float invWeight = 1.0 / max(weightSum, 0.25);
    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            outSh[band][channel] *= invWeight;
        }
    }

    return true;
}

bool smokeSampleLightVolumeShVisibilityAware(const float3 position, const uint traceMask, out float outSh[4][3])
{
    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            outSh[band][channel] = 0.0;
        }
    }

    if (!(globalUniform.lightVolumeParams.x > 0.0))
    {
        return false;
    }

    float warmupWeight = 0.0;
    bool hasLocal = false;
    float localSh[4][3];
    const int local = q2LightVolumeFindLocalEx(position, warmupWeight);
    if (local >= 0)
    {
        const uint slot = uint(local);
        const float4 row0 = q2LightVolumeLocal[1u + slot * 2u];
        const float4 row1 = q2LightVolumeLocal[1u + slot * 2u + 1u];
        const uint tagId = q2LightVolumeLocalTagId(slot, row1.w);
        if (smokeSampleLightVolumeShVisibilityAwareBox(false, slot, tagId, row0.xyz, row1.xyz,
                                                        position, traceMask, localSh))
        {
            if (warmupWeight >= 0.999)
            {
                outSh = localSh;
                return true;
            }
            hasLocal = true;
        }
    }

    const int firstCascade = q2LightVolumeFindCascade(position);
    if (firstCascade >= 0)
    {
        for (uint cascade = uint(firstCascade); cascade < Q2_LIGHT_VOLUME_CASCADES; cascade++)
        {
            const float half = q2LightVolumeBounds(cascade) * 0.5;
            const float3 origin = q2LightVolumeCascadeOrigin(cascade);
            if (smokeSampleLightVolumeShVisibilityAwareBox(true, cascade, cascade, origin, (float3)half,
                                                            position, traceMask, outSh))
            {
                if (hasLocal)
                {
                    for (uint b = 0u; b < 4u; b++)
                    {
                        for (uint c = 0u; c < 3u; c++)
                        {
                            outSh[b][c] = lerp(outSh[b][c], localSh[b][c], warmupWeight);
                        }
                    }
                }
                return true;
            }
        }
    }

    if (hasLocal)
    {
        outSh = localSh;
        return true;
    }

    return false;
}

float3 smokeVolLightCenter(const ShLightEncoded e, out float outRadius)
{
    outRadius = 0.025;

    if (e.lightType == LIGHT_TYPE_SPHERE || e.lightType == LIGHT_TYPE_SPOT)
    {
        outRadius = max(e.data_0.w, 0.025);
        return e.data_0.xyz;
    }

    if (e.lightType == LIGHT_TYPE_TRIANGLE)
    {
        const float3 center = (e.data_0.xyz + e.data_1.xyz + e.data_2.xyz) / 3.0;
        outRadius = max(max(length(e.data_0.xyz - center), length(e.data_1.xyz - center)),
                        length(e.data_2.xyz - center));
        return center;
    }

    if (e.lightType == LIGHT_TYPE_TEXTURED_AREA)
    {
        const int numVerts = clamp(int(e.data_2.w), 0, 8);
        float2 uvs[8];
        uvs[0] = e.data_3.xy; uvs[1] = e.data_3.zw;
        uvs[2] = e.data_4.xy; uvs[3] = e.data_4.zw;
        uvs[4] = e.data_5.xy; uvs[5] = e.data_5.zw;
        uvs[6] = e.data_6.xy; uvs[7] = e.data_6.zw;

        float2 uvCenter = (float2)0.0;
        for (int i = 0; i < numVerts; i++)
        {
            uvCenter += uvs[i];
        }
        uvCenter /= max(float(numVerts), 1.0);

        outRadius = max(0.025, 0.5 * (length(e.data_0.xyz) + length(e.data_1.xyz)));
        return e.data_2.xyz + e.data_0.xyz * uvCenter.x + e.data_1.xyz * uvCenter.y;
    }

    if (e.lightType == LIGHT_TYPE_DTAL_GROUP)
    {
        outRadius = max(e.data_1.w, 0.025);
        return e.data_2.xyz;
    }

    return e.data_0.xyz;
}

float smokeVolLightWeight(const ShLightEncoded e, const float3 p)
{
    if (e.lightType == LIGHT_TYPE_DIRECTIONAL || e.lightType == LIGHT_TYPE_NONE)
    {
        return 0.0;
    }

    float radius;
    const float3 center = smokeVolLightCenter(e, radius);

    const float dist2 = dot(center - p, center - p);
    const float radius2 = radius * radius;

    float intensity = getLuminance(e.color);
    if (e.lightType == LIGHT_TYPE_TEXTURED_AREA)
    {
        intensity *= max(e.data_1.w, 0.0);
    }
    else if (e.lightType == LIGHT_TYPE_DTAL_GROUP)
    {
        intensity *= max(e.data_1.x, 0.05);
    }

    return intensity * radius2 / (dist2 + radius2 + 6.25e-4);
}

float smokeVolSoftShadow(const float3 center, const float radius, const float3 toLight,
                           const float distance, const uint tapCount, const uint traceMask)
{
    if (distance <= 1e-4)
    {
        return 1.0;
    }

    const float tapExtent = min(radius * 0.35, 0.35);
    const float3x3 onb = getONB(toLight);
    const float3 t0 = getColumn(onb, 0) * tapExtent;
    const float3 t1 = getColumn(onb, 1) * tapExtent;

    float vis = smokeVolVisible(center, toLight, distance, traceMask) ? 1.0 : 0.0;
    if (tapCount >= 2u)
    {
        const float3 o1 = smokeSafeTapOrigin(center, t0, traceMask);
        vis += smokeVolVisible(o1, toLight, distance, traceMask) ? 1.0 : 0.0;
    }
    if (tapCount >= 3u)
    {
        const float3 o2 = smokeSafeTapOrigin(center, -t0 * 0.5 + t1 * 0.866, traceMask);
        vis += smokeVolVisible(o2, toLight, distance, traceMask) ? 1.0 : 0.0;
    }

    return vis / float(max(tapCount, 1u));
}

float smokeSunSoftShadow(const float3 center, const float radius, const float3 toSun,
                           const float maxDistance, const uint skyTraceMask, const uint shadowTraceMask)
{
    const float tapExtent = min(radius * 0.35, 0.35);
    const float3x3 onb = getONB(toSun);
    const float3 t0 = getColumn(onb, 0) * tapExtent;
    const float3 t1 = getColumn(onb, 1) * tapExtent;

    const float3 o1 = smokeSafeTapOrigin(center, t0, shadowTraceMask);
    const float3 o2 = smokeSafeTapOrigin(center, -t0 * 0.5 + t1 * 0.866, shadowTraceMask);

    float vis = smokeSkyRayVisible(center, toSun, maxDistance, skyTraceMask) ? 1.0 : 0.0;
    vis += smokeSkyRayVisible(o1, toSun, maxDistance, skyTraceMask) ? 1.0 : 0.0;
    vis += smokeSkyRayVisible(o2, toSun, maxDistance, skyTraceMask) ? 1.0 : 0.0;
    return vis * (1.0 / 3.0);
}

static const float3 kSkyProbeOffsets[8] =
{
    float3( 0.67,  0.00, 0.74),
    float3(-0.67,  0.00, 0.74),
    float3( 0.00,  0.67, 0.74),
    float3( 0.00, -0.67, 0.74),
    float3( 0.62,  0.62, 0.48),
    float3(-0.62,  0.62, 0.48),
    float3( 0.62, -0.62, 0.48),
    float3(-0.62, -0.62, 0.48)
};

static const float kSkyProbeWeights[8] =
{
    0.12, 0.12, 0.12, 0.12,
    0.08, 0.08, 0.08, 0.08
};

[numthreads(64, 1, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const uint idx = dispatchThreadID.x;
    if (idx >= smokeParams.puffCount)
    {
        return;
    }

    const ShVolumetricSmokePuff puff = smokePuffs[idx];
    const float3 center = puff.centerRadius.xyz;
    const float radius = max(puff.centerRadius.w, 0.05);
    const float seed = puff.ageSeedAlphaDens.y;
    const bool isLiquidCloud = (puff.flags & SMOKE_PUFF_FLAG_LIQUID_CLOUD) != 0u;
    const uint traceMask = isLiquidCloud
        ? (globalUniform.rayCullMaskWorld & ~uint(INSTANCE_MASK_REFRACT))
        : (globalUniform.rayCullMaskWorld | INSTANCE_MASK_REFRACT);
    const uint shadowTraceMask = isLiquidCloud
        ? (globalUniform.rayCullMaskWorld_Shadow & ~uint(INSTANCE_MASK_REFRACT))
        : (globalUniform.rayCullMaskWorld_Shadow | INSTANCE_MASK_REFRACT);
    const float directStrength = isLiquidCloud ? 1.0 : VOL_SMOKE_DIRECT_STRENGTH;

    const float2 rnd = float2(
        smokeVolHash(float3(seed, 1.7, 3.1)),
        smokeVolHash(float3(seed, 5.3, 7.9)));

    ShVolumetricSmokeLit result;
    result.sunAndSky = (float4)0.0;
    result.ambientIrradiance = (float4)0.0;
    float3 packedSunDir = float3(0.0, 0.0, 1.0);
    [unroll]
    for (int k = 0; k < 3; k++)
    {
        result.localDirAndDist[k] = float4(0.0, 1.0, 0.0, 1.0);
        result.localColorAndParam[k] = (float4)0.0;
    }

    const bool clusterAllowsSky = (puff.cluster != 0u) && q2ClusterSeesSky(puff.cluster);
    if (globalUniform.directionalLightExists != 0u && clusterAllowsSky)
    {
        const DirectionalLight sun = decodeAsDirectionalLight(lightSources[LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET]);
        const LightSample sunSample = sampleDirectionalLight(sun, center, rnd);
        const float3 diff = sunSample.position - center;
        const float distance = length(diff);
        if (distance > 1e-6)
        {
            const float3 toSun = diff / distance;
            packedSunDir = toSun;
            const float skyRange = min(distance, max(globalUniform.rayLength, 16.0));
            const float shadow = smokeSunSoftShadow(center, radius, toSun, skyRange, traceMask, shadowTraceMask);
            result.sunAndSky.rgb = sunSample.color * (sunSample.dw * shadow * directStrength);
        }
    }

    result.localColorAndParam[0].w = packedSunDir.x;
    result.localColorAndParam[1].w = packedSunDir.y;
    result.localColorAndParam[2].w = packedSunDir.z;

    if (globalUniform.lightCount > 0u)
    {
        uint topIndices[3] = { uint(LIGHT_INDEX_NONE), uint(LIGHT_INDEX_NONE), uint(LIGHT_INDEX_NONE) };
        float topWeights[3] = { 0.0, 0.0, 0.0 };
        float3 roomBounce = (float3)0.0;

        const int gridCell = q2GetLightGridCell(center);
        const uint gridCount = q2GetLightGridCount(gridCell);
        const bool useGrid = gridCount > 0u;
        const uint count = useGrid
            ? min(gridCount, VOL_SMOKE_CLUSTER_SCAN)
            : min(globalUniform.lightCount, VOL_SMOKE_CLUSTER_SCAN);

        for (uint i = 0u; i < count; i++)
        {
            const uint li = useGrid
                ? q2GetLightGridLight(gridCell, i)
                : (uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) + i);

            if (li == uint(LIGHT_INDEX_NONE) ||
                li < uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) ||
                li >= uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) + globalUniform.lightCount)
            {
                continue;
            }

            const ShLightEncoded encoded = lightSources[li];
            const float w = smokeVolLightWeight(encoded, center);
            if (w <= 1e-7)
            {
                continue;
            }

            if (w > topWeights[0])
            {
                topWeights[2] = topWeights[1];
                topIndices[2] = topIndices[1];
                topWeights[1] = topWeights[0];
                topIndices[1] = topIndices[0];
                topWeights[0] = w;
                topIndices[0] = li;
            }
            else if (w > topWeights[1])
            {
                topWeights[2] = topWeights[1];
                topIndices[2] = topIndices[1];
                topWeights[1] = w;
                topIndices[1] = li;
            }
            else if (w > topWeights[2])
            {
                topWeights[2] = w;
                topIndices[2] = li;
            }
        }

        [unroll]
        for (int rank = 0; rank < 3; rank++)
        {
            const uint li = topIndices[rank];
            if (li == uint(LIGHT_INDEX_NONE))
            {
                continue;
            }

            const float2 memberRnd = float2(
                smokeVolHash(float3(seed, 11.3 + float(rank) * 3.1, 13.7)),
                smokeVolHash(float3(seed, 17.9 + float(rank) * 5.7, 23.1)));
            float memberPdf = 1.0;
            const LightSample lightSample = sampleLightNee(lightSources[li], center, rnd, memberRnd, memberPdf);
            const float rawDw = memberPdf > 1e-6 ? (lightSample.dw / memberPdf) : 0.0;
            const float dw = (rawDw > 0.0 && !isnan(rawDw) && !isinf(rawDw))
                ? clamp(rawDw, 0.0, 4.0 * SMOKE_VOL_PI)
                : 0.0;
            if (dw > 0.0)
            {
                const float3 diff = lightSample.position - center;
                const float distance = length(diff);
                if (distance > 1e-6)
                {
                    const float3 toLight = diff / distance;
                    const uint taps = rank == 0 ? 2u : 1u;
                    const float vis = smokeVolSoftShadow(center, radius, toLight, distance, taps, shadowTraceMask);
                    const float dist2 = dot(diff, diff);
                    const float puffReg = dist2 / max(dist2 + (0.65 * radius) * (0.65 * radius), 1e-4);
                    const float effDw = min(dw * puffReg, 1.25);
                    result.localDirAndDist[rank] = float4(toLight, distance);
                    result.localColorAndParam[rank].rgb =
                        lightSample.color * (effDw * vis * directStrength);
                    roomBounce += max(lightSample.color, (float3)0.0) * (effDw * vis * 0.045);
                }
            }
        }

        result.ambientIrradiance.rgb += min(roomBounce, (float3)0.45);
    }

    // Froxel-consistent indirect term. A froxel cell holds the Light Volume indirect SH plus the
    // shadowed sun and top grid lights (CmLightShaftVolume fillTransparencyFroxelSh). The sun and
    // the grid lights are already evaluated above, per puff, with soft shadows and the smoke
    // phase, so the froxel's remaining share - the Light Volume indirect - replaces the legacy
    // ambient (room bounce + 9-ray sky probes) with the froxel blend weight: every source is
    // counted once, and full froxel coverage (>= 0.999) skips the 9 sky probe rays. The froxel
    // buffer itself is not read because it is filled later in the frame (in the dispatch that
    // consumes this buffer) and would be one frame stale or zeroed on tier switch. Sampling the
    // Light Volume directly at the puff is current-frame, view-independent (works in mirrors),
    // and uses the exact validity predicate (lightVolumeParams.x > 0.5 && lvSh[0][0] >= 0) under
    // which fillTransparencyFroxelSh writes a valid froxel vs sh[0][0] = -1.
    // Normalization: q2TransparencyFroxelInScatter(lvSh, 0, 0) = Y00 * sh0 = E(0) / PI, the exact
    // isotropic in-scattered radiance (fluence / 4PI) on the same scale as singleDirect and glass.
    float froxelWeight = 0.0;
    bool  froxelDebug = false;
    float3 froxelIndirect = (float3)0.0;
    if (globalUniform.transparencyFroxelParams.x != 0u && globalUniform.lightVolumeParams.x > 0.5)
    {
        float lvSh[4][3];
        if (smokeSampleLightVolumeShVisibilityAware(center, shadowTraceMask, lvSh) && isfinite(lvSh[0][0]) && lvSh[0][0] >= 0.0)
        {
            if (globalUniform.transparencyFroxelParams.x == 2u)
            {
                froxelDebug = true;
            }
            else
            {
                froxelIndirect = q2TransparencyFroxelInScatter(lvSh, (float3)0.0, 0.0);
                froxelWeight = q2TransparencyFroxelBlendWeight(1.0);
            }
        }
    }

    float upwardSkyVis = 0.0;
    float3 skyAmbient = (float3)0.0;
    const float skyColorMult = (globalUniform.skyType == SKY_TYPE_PROCEDURAL)
        ? 1.0
        : max(globalUniform.skyColorMultiplier, 0.0);
    const float skyScale = skyColorMult * max(globalUniform.skyLightMultiplier, 0.0);

    if (froxelWeight < 0.999 && clusterAllowsSky && skyScale > 0.0)
    {
        const float3 upVec = length(globalUniform.worldUpVector.xyz) > 1e-4
            ? normalize(globalUniform.worldUpVector.xyz)
            : float3(0.0, 0.0, 1.0);
        const float3x3 upOnb = getONB(upVec);
        const float3 upT0 = getColumn(upOnb, 0);
        const float3 upT1 = getColumn(upOnb, 1);
        const float probeDist = max(globalUniform.rayLength, 1.0);

        float3 skyRadSum = (float3)0.0;
        if (smokeSkyRayVisible(center, upVec, probeDist, traceMask))
        {
            upwardSkyVis += 0.20;
            float3 tap = max(smokeEnvCubemap.SampleLevel(smokeEnvSampler, upVec, 4.0).rgb, (float3)0.0);
            tap *= 1.0 / (1.0 + getLuminance(tap) * 0.20);
            skyRadSum += tap * 0.20;
        }

        [unroll]
        for (int p = 0; p < 8; p++)
        {
            const float3 off = kSkyProbeOffsets[p];
            const float3 probeDir = normalize(upT0 * off.x + upT1 * off.y + upVec * off.z);
            if (smokeSkyRayVisible(center, probeDir, probeDist, traceMask))
            {
                const float w = kSkyProbeWeights[p];
                upwardSkyVis += w;
                float3 tap = max(smokeEnvCubemap.SampleLevel(smokeEnvSampler, probeDir, 4.0).rgb, (float3)0.0);
                tap *= 1.0 / (1.0 + getLuminance(tap) * 0.20);
                skyRadSum += tap * w;
            }
        }

        if (upwardSkyVis > 0.0)
        {
            const bool hasCubemap = dot(skyRadSum, (float3)1.0) > 1e-6;
            skyAmbient = hasCubemap
                ? (skyRadSum * (0.12 * skyScale))
                : (globalUniform.skyColorDefault.rgb * (0.12 * skyScale * upwardSkyVis));
        }
    }

    result.sunAndSky.w = upwardSkyVis;

    const float3 legacyAmbient = result.ambientIrradiance.rgb + skyAmbient * VOL_SMOKE_AMBIENT_GAIN;
    float3 finalAmbient = lerp(legacyAmbient, froxelIndirect, froxelWeight);
    if (froxelDebug)
    {
        finalAmbient += float3(0.0, 10.0, 0.0);
    }
    const float minAmbientLight = isLiquidCloud ? 0.0 : VOL_SMOKE_MIN_LIGHT;
    result.ambientIrradiance.rgb = max(finalAmbient, (float3)minAmbientLight);
    result.ambientIrradiance.w = froxelWeight;

    smokeLit[idx] = result;
}
