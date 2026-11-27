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
// Shared probe-hit shading for the volume raygen and the split cache-shading raygen. The
// includer supplies RaygenCommon, Q2Asvgf, Q2LightLists, LightVolumeGpu and RadianceCache.

#ifndef LIGHT_VOLUME_SHADE_HLSLI_
#define LIGHT_VOLUME_SHADE_HLSLI_

bool q2SceneUsesSkyGeometry()
{
    return ((globalUniform.rayCullMaskWorld & INSTANCE_MASK_WORLD_2) != 0u) &&
           ((globalUniform.rayCullMaskWorld_Shadow & INSTANCE_MASK_WORLD_2) == 0u);
}

float3 volumeSkyRadiance(const float3 direction)
{
    const float upGate = smoothstep(-0.1, 0.2, direction.z);
    if (!(upGate > 0.0))
    {
        return (float3)0.0;
    }

    const float3 baseSky = max(globalUniform.skyColorDefault.xyz * max(globalUniform.skyColorMultiplier, 0.0), (float3)0.0);
    return baseSky * max(globalUniform.skyLightMultiplier, 0.0) * upGate;
}

float3 volumeHitLocalLights(const Surface hit, const uint seed, const uint salt)
{
    const int gridCell = q2GetLightGridCell(hit.position);
    const float3 rng = float3(
        rnd24(seed, salt),
        rnd24(seed, salt + 1u),
        rnd24(seed, salt + 2u));

    const float alpha = square(hit.roughness);
    const float phongExp = q2RoughnessSquareToSpecPower(alpha);
    const float phongScale = min(100.0, 1.0 / (M_PI * max(alpha * alpha, 1e-4)));
    const float phongWeight = clamp(
        getLuminance(hit.specularColor) /
            (getLuminance(hit.specularColor) + getLuminance(hit.albedo)),
        0.0, 0.9);

    uint lightIndex = LIGHT_INDEX_NONE;
    uint lightSlot = 0u;
    float lightPdf = 0.0;
    bool sampledFromGrid = false;

    if (gridCell >= 0)
    {
        float lightMass = 0.0;
        q2SampleGridLights(gridCell, hit.position, hit.normal, hit.toViewerDir,
                           phongExp, phongScale, phongWeight, rng,
                           lightIndex, lightSlot, lightPdf, lightMass);
        sampledFromGrid = lightIndex != LIGHT_INDEX_NONE;
    }

    if (!sampledFromGrid)
    {
        q2SampleClusterLights(hit.cluster, hit.position, hit.normal, hit.toViewerDir,
                              phongExp, phongScale, phongWeight, false, rng,
                              lightIndex, lightSlot, lightPdf);
    }

    if (lightIndex == LIGHT_INDEX_NONE || lightPdf <= 0.0)
    {
        return (float3)0.0;
    }

    const float2 pointRnd = rnd16_2(seed, salt + 3u);
    const float2 memberRnd = float2(rnd24(seed, salt + 4u), rnd24(seed, salt + 5u));
    float memberPdf = 1.0;
    LightSample light = sampleLightNee(lightSources[lightIndex], hit.position, pointRnd, memberRnd, memberPdf);

    const uint lightType = lightSources[lightIndex].lightType;
    if (lightType == LIGHT_TYPE_SPHERE || lightType == LIGHT_TYPE_SPOT)
    {
        light.dw = min(light.dw, 0.02);
    }
    else if (lightType == LIGHT_TYPE_TRIANGLE ||
             lightType == LIGHT_TYPE_TEXTURED_AREA ||
             lightType == LIGHT_TYPE_DTAL_GROUP)
    {
        light.dw = min(light.dw, 0.5);
    }

    if (getLuminance(light.color) <= 0.0)
    {
        return (float3)0.0;
    }

    bool lightTraced = false;
    const float3 visibility = traceLightVisibility(hit, light, lightIndex, lightTraced);

    if (lightTraced)
    {
        rayStatsAdd(RAY_STATS_CATEGORY_SHADOW_INDIRECT, 1);
    }

    float3 diffuse;
    shadeDiffuse(hit, light, 1.0 / max(lightPdf * memberPdf, 1e-9), diffuse);
    return min(diffuse * visibility, (float3)20.0);
}

float3 volumeHitDirectRadiance(const Surface hit, const uint seed, const uint salt)
{
    float3 direct = (float3)0.0;

    if (globalUniform.directionalLightExists != 0)
    {
        const DirectionalLight sun =
            decodeAsDirectionalLight(lightSources[LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET]);
        const float2 sunRnd = rnd16_2(seed, salt) * 0.99;
        const LightSample sunLight = sampleDirectionalLight(sun, hit.position, sunRnd);

        if (getLuminance(sunLight.color) > 0.0)
        {
            bool sunTraced = false;
            const float3 sunVis = traceSunVisibility(hit, sunLight, sunTraced);

            if (sunTraced)
            {
                rayStatsAdd(RAY_STATS_CATEGORY_SHADOW_INDIRECT, 1);
            }

            float3 diffuse;
            shadeDiffuse(hit, sunLight, 1.0, diffuse);
            direct += diffuse * sunVis;
        }
    }

    direct += volumeHitLocalLights(hit, seed, salt + 2u);
    direct = clamp(direct, (float3)0.0, (float3)28.0);
    float3 radiance = direct * hit.albedo;

    if ((hit.geometryInstanceFlags & GEOM_INST_FLAG_EMISSION_RAY_ONLY) != 0)
    {
        radiance += min(hit.emission * hit.albedo, (float3)18.0);
    }

    return radiance;
}

float3 volumeHitMultiBounceRadiance(const Surface hit, const float3 directRadiance)
{
    float3 radiance = directRadiance;
    float3 prevVolIrr;
    if (q2EvaluateLightVolumeIrradiance(hit.position, hit.normal, prevVolIrr))
    {
        radiance += min(prevVolIrr * (1.0 / M_PI) * 0.35, (float3)12.0) * hit.albedo;
    }

    return radiance;
}

// World radiance cache: a hit reuses the direct-bounce shaded radiance of a previously seen cell,
// cluster, and surface normal without storing volume-to-volume feedback.
float3 volumeHitCachedRadiance(const Surface hit, const uint seed, const uint salt)
{
    float3 cached;

    if (((seed ^ salt) & 3u) != 0u &&
        q2RadianceCacheGet(hit.position, hit.normalGeom, hit.cluster, cached))
    {
        return volumeHitMultiBounceRadiance(hit, cached);
    }

    const float3 directRadiance = volumeHitDirectRadiance(hit, seed, salt);
    q2RadianceCachePut(hit.position, hit.normalGeom, hit.cluster, directRadiance);
    return volumeHitMultiBounceRadiance(hit, directRadiance);
}

struct ShVolumeProbeAccum
{
    uint  frontHits;
    uint  backHits;
    uint  skyMisses;
    float distSum;
    float distSqSum;
};

void q2VolumeShadeAndAccumulateHit(
    const ShPayload payload,
    const ShLightVolumeInvocation inv,
    const float3 rayOrigin,
    const float3 direction,
    const uint seed,
    const uint salt,
    const uint hitKind,
    inout float sh[4][3],
    inout ShVolumeProbeAccum accum)
{
    if (hitKind == 0u)
    {
        if (q2SceneUsesSkyGeometry())
        {
            accum.backHits += 1u;
            return;
        }

        q2LightVolumeAccumulate(direction, volumeSkyRadiance(direction), sh);
        const float skyDist = inv.cellSize * 1.5;
        accum.skyMisses += 1u;
        accum.distSum += skyDist;
        accum.distSqSum += skyDist * skyDist;
        return;
    }

    if (hitKind == 2u)
    {
        float3 skyPos;
        float3 skyNormalGeom;
        bool skyBackface = false;
        getPayloadWorldPosAndNormalWithFacing(payload, rayOrigin, skyPos, skyNormalGeom, skyBackface);
        if (skyBackface)
        {
            accum.backHits += 1u;
            return;
        }

        q2LightVolumeAccumulate(direction, volumeSkyRadiance(direction), sh);
        const float skyDist = min(max(length(skyPos - inv.probePosition), 1e-3), inv.cellSize * 1.5);
        accum.skyMisses += 1u;
        accum.distSum += skyDist;
        accum.distSqSum += skyDist * skyDist;
        return;
    }

    float3 hitPos;
    float3 hitNormalGeom;
    bool isBackface = false;
    uint hitCluster = 0u;
    getPayloadWorldPosAndNormalWithFacingCluster(
        payload, rayOrigin, hitPos, hitNormalGeom, isBackface, hitCluster);
    if (isBackface)
    {
        accum.backHits += 1u;
        return;
    }

    const float hitDist = min(max(length(hitPos - inv.probePosition), 1e-3), inv.cellSize * 1.5);
    accum.frontHits += 1u;
    accum.distSum += hitDist;
    accum.distSqSum += hitDist * hitDist;

    float3 radiance;
    bool usedCache = false;
    if (((seed ^ salt) & 3u) != 0u)
    {
        usedCache = q2RadianceCacheGet(hitPos, hitNormalGeom, hitCluster, radiance);
    }

    if (!usedCache)
    {
        const Surface hit = hitInfoToSurface_Indirect(
            getHitInfoBounce(payload, rayOrigin, 1.0, 0.0), direction);
        const float3 directRadiance = volumeHitDirectRadiance(hit, seed, salt);
        q2RadianceCachePut(hit.position, hit.normalGeom, hit.cluster, directRadiance);
        radiance = volumeHitMultiBounceRadiance(hit, directRadiance);
    }

    q2LightVolumeAccumulate(direction, radiance, sh);
}

void q2FinalizeAndStoreVolumeProbe(
    const ShLightVolumeInvocation inv,
    const uint rayCount,
    inout float sh[4][3],
    const ShVolumeProbeAccum accum,
    const float blendAlpha)
{
    const uint validRays = accum.frontHits + accum.skyMisses;
    if (validRays == 0u || accum.backHits * 10u > rayCount)
    {
        q2StoreLightVolumeProbeEma(inv.probeIndex, sh, 0.0, 0.0, 0.0, inv.cellTag, blendAlpha);
        return;
    }

    q2LightVolumeNormalize(sh, rayCount);
    const float validity = saturate(1.0 - float(accum.backHits) / float(max(rayCount, 1u)));
    const float meanDist = accum.distSum / float(validRays);
    const float meanDistSq = accum.distSqSum / float(validRays);
    q2StoreLightVolumeProbeEma(inv.probeIndex, sh, validity, meanDist, meanDistSq, inv.cellTag, blendAlpha);
}

#endif
