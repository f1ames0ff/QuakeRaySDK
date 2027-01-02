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
#ifdef DESC_SET_CUBEMAPS
    return max(getSkyAmbientMultiplied(direction, SKY_DIFFUSE_BOUNCE_LOD), (float3)0.0);
#else
    const float upGate = smoothstep(-0.1, 0.2, direction.z);
    if (!(upGate > 0.0))
    {
        return (float3)0.0;
    }

    const float3 baseSky = max(globalUniform.skyColorDefault.xyz * max(globalUniform.skyColorMultiplier, 0.0), (float3)0.0);
    return baseSky * max(globalUniform.skyLightMultiplier, 0.0) * upGate;
#endif
}

float3 volumeHitLocalLights(const Surface hit, const uint seed, const uint salt)
{
    const int gridCell = q2GetLightGridCell(hit.position);

    uint lightIndex = LIGHT_INDEX_NONE;
    float lightOneOverPdf = 0.0;

    if (gridCell >= 0 && gridCell < int(Q2_LIGHT_GRID_CELLS))
    {
        q2SampleGridLightsRisDiffuse(
            gridCell, hit.position, hit.normal, seed, salt, lightIndex, lightOneOverPdf);
    }

    if (lightIndex == LIGHT_INDEX_NONE || !(lightOneOverPdf > 0.0))
    {
        return (float3)0.0;
    }

    const float2 pointRnd = rnd16_2(seed, salt + 3u);
    const float2 memberRnd = float2(rnd24(seed, salt + 4u), rnd24(seed, salt + 5u));
    float memberPdf = 1.0;
    LightSample light = sampleLightNeeSecondary(lightSources[lightIndex], hit.position, pointRnd, memberRnd, memberPdf);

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
    shadeDiffuse(hit, light, lightOneOverPdf / max(memberPdf, 1e-9), diffuse);
    return min(diffuse * visibility, (float3)20.0);
}

float3 volumeHitDirectReflectedRadiance(const Surface hit, const uint seed, const uint salt)
{
    float3 direct = (float3)0.0;

    if (globalUniform.directionalLightExists != 0 && globalUniform.sunBounce.y > 0.0)
    {
        const DirectionalLight sun =
            decodeAsDirectionalLight(lightSources[LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET]);
        const float2 sunRnd = rnd16_2(seed, salt) * 0.99;
        const LightSample sunLight = sampleDirectionalLight(sun, hit.position, sunRnd);

        if (getLuminance(sunLight.color) > 0.0)
        {
            bool sunTraced = false;
            const float3 sunVis = traceSunVisibilityBounce(hit, sunLight, sunTraced);

            if (sunTraced)
            {
                rayStatsAdd(RAY_STATS_CATEGORY_SHADOW_INDIRECT, 1);
            }

            float3 diffuse;
            shadeDiffuse(hit, sunLight, 1.0, diffuse);
            direct += diffuse * sunVis * globalUniform.sunBounce.y;
        }
    }

    direct += volumeHitLocalLights(hit, seed, salt + 1u);
    const float sunDirectAllowance = (globalUniform.directionalLightExists != 0u)
        ? (globalUniform.sunBounce.z * M_PI * 1.25)
        : 0.0;
    const float directCeiling = max(28.0, sunDirectAllowance);
    direct = clamp(direct, (float3)0.0, (float3)directCeiling);
    return direct * hit.albedo;
}

float3 volumeHitRayOnlyEmissionScaled(const Surface hit, const float hitDist, const float cellSize)
{
    if ((hit.geometryInstanceFlags & GEOM_INST_FLAG_EMISSION_RAY_ONLY) == 0u)
    {
        return (float3)0.0;
    }

    const float baseCap = (globalUniform.antiFireflyEnabled != 0u) ? 3.2 : 4.8;
    const float refRadius = max(0.5 * cellSize, 0.5);
    const float excessDist = max(hitDist - 0.35, 0.0) / refRadius;
    const float footprintScale = 1.0 / (1.0 + excessDist * excessDist);
    const float emisCap = baseCap * footprintScale;
    return min(max(hit.emission * hit.albedo, (float3)0.0) * footprintScale, (float3)emisCap);
}

float3 volumeHitRayOnlyEmission(const Surface hit)
{
    return volumeHitRayOnlyEmissionScaled(hit, 0.0, 4.0);
}

float3 volumeHitDirectRadiance(const Surface hit, const uint seed, const uint salt)
{
    return volumeHitDirectReflectedRadiance(hit, seed, salt) + volumeHitRayOnlyEmission(hit);
}

float3 volumeHitMultiBounceRadiance(const Surface hit, const float3 directRadiance)
{
    float3 radiance = directRadiance;
    float3 prevVolIrr;
    if (!q2LightVolumeIsScreenHistoryStale(hit.position, 0.25) &&
        q2SampleLightVolumeOctahedral(hit.position, hit.normal, hit.toViewerDir, prevVolIrr))
    {
        const float maxBounceAlbedo = (globalUniform.fixedAlbedo.x > 0.0) ? 0.50 : 0.80;
        const float3 bounceAlbedo = clamp(hit.albedo, (float3)0.0, (float3)maxBounceAlbedo);
        const float sunMultiCap = (globalUniform.directionalLightExists != 0u)
            ? globalUniform.sunBounce.z
            : 0.0;
        const float multiBounceCap = max(12.0, sunMultiCap);
        radiance += min(max(prevVolIrr, (float3)0.0) * (1.0 / M_PI), (float3)multiBounceCap) * bounceAlbedo;
    }

    return radiance;
}

float3 q2ShadeLightVolumeHitDirectAndBounce(
    const ShPayload payload, const float3 rayOrigin, const float3 direction, const uint seed, const uint salt)
{
    const Surface hit = hitInfoToSurface_Indirect(
        getHitInfoBounce(payload, rayOrigin, 1.0, 0.0), direction);
    const float3 directRadiance = volumeHitDirectRadiance(hit, seed, salt);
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

#if defined(QR_RADIANCE_CACHE_WRITEABLE) && defined(QR_RADIANCE_CACHE_ACTIVE_WRITEABLE)
void q2VolumeShadeAndAccumulateHit(
    const ShPayload payload,
    const ShLightVolumeInvocation inv,
    const float3 rayOrigin,
    const float3 direction,
    const uint seed,
    const uint ray,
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
    if (((seed ^ (ray * 0x9e3779b9u)) & 3u) != 0u)
    {
        usedCache = q2RadianceCacheGet(hitPos, hitNormalGeom, hitCluster, radiance);
    }

    if (!usedCache)
    {
        const Surface hit = hitInfoToSurface_Indirect(
            getHitInfoBounce(payload, rayOrigin, 1.0, 0.0), direction);
        const float3 directRadiance = volumeHitDirectRadiance(hit, seed, salt);
        radiance = volumeHitMultiBounceRadiance(hit, directRadiance);
        q2RadianceCachePut(hit.position, hit.normalGeom, hit.cluster, radiance);
    }

    q2LightVolumeAccumulate(direction, radiance, sh);
}
#endif

#if defined(QR_LIGHT_VOLUME_PROBES_WRITEABLE)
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
        const float rejectDecay = (validRays == 0u || accum.backHits * 2u >= rayCount)
            ? max(blendAlpha, 0.5)
            : blendAlpha;
        q2StoreLightVolumeProbeEma(
            inv.probeIndex, inv.stageIndex, sh, 0.0, 0.0, 0.0, inv.cellTag, rejectDecay);
        return;
    }

    q2LightVolumeNormalize(sh, rayCount);
    const float validity = saturate(1.0 - float(accum.backHits) / float(max(rayCount, 1u)));
    const float meanDist = accum.distSum / float(validRays);
    const float meanDistSq = accum.distSqSum / float(validRays);
    q2StoreLightVolumeProbeEma(
        inv.probeIndex, inv.stageIndex, sh, validity, meanDist, meanDistSq, inv.cellTag, blendAlpha);
}
#endif

#endif
