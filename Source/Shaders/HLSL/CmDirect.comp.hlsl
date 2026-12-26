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

#define COMPUTE_SHADER_INLINE_RT 1
#define QR_INLINE_SHADOW_FULL 1
#define MATERIAL_MAX_ALBEDO_LAYERS 0

#define DESC_SET_TLAS 0
#define DESC_SET_FRAMEBUFFERS 1
#define DESC_SET_GLOBAL_UNIFORM 2
#define DESC_SET_VERTEX_DATA 3
#define DESC_SET_TEXTURES 4
#define DESC_SET_RANDOM 5
#define DESC_SET_LIGHT_SOURCES 6
#define DESC_SET_RAY_STATS 11
#define DESC_SET_CLOUD_SHADOW 12
#define LIGHT_SAMPLE_METHOD (LIGHT_SAMPLE_METHOD_DIRECT)
#define Q2_RNG_CELL_SELECT 200

// Direct lighting. Without ReSTIR this is the whole pass (grid / cluster NEE plus a separate sun
// ray). With ReSTIR it is dispatch 2 of 2, after CmDirectInitial.comp has written every
// pixel's initial+temporal reservoir (canonical sample already shadow-tested) to the intermediate
// slot: it merges two current-frame spatial neighbours, traces the winner (or reuses the
// canonical test when the winner is the canonical light), shades it and writes the final slot.
// The sun is one of the reservoir's candidates there, so it shares the single shadow ray and the
// single contact march instead of adding its own.

#include "RaygenCommon.hlsli"
#include "Q2Asvgf.hlsli"
#include "Q2LightLists.hlsli"
#include "GlobalLightSampling.hlsli"
#include "RestirSampling.hlsli"
#include "SubsurfaceTranslucency.hlsli"
#include "DirectRestirShading.hlsli"

struct DirectAccum
{
    float3 diffuse;
    float3 specular;
    float  specHitDistSum;
    float  specHitLumSum;
};

float q2DirectAreaSpecularSolidAngle(const uint lightIndex, const bool isSun,
                                     const float lightDw, const float memberPdf)
{
    if (isSun || lightIndex >= uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) + globalUniform.lightCount)
    {
        return 0.0;
    }
    const uint lt = lightSources[lightIndex].lightType;
    if (lt == LIGHT_TYPE_TRIANGLE || lt == LIGHT_TYPE_TEXTURED_AREA || lt == LIGHT_TYPE_DTAL_GROUP)
    {
        return max(lightDw, 0.0) * clamp(1.0 / max(memberPdf, 1e-3), 1.0, 16.0);
    }
    return 0.0;
}

// One shaded light sample: diffuse takes the shadow-ray visibility and the screen contact march,
// specular only the visibility (the march is a diffuse micro-occlusion term). Mirror surfaces take
// their direct specular analytically in shadeMirrorDirectSpecular.
void accumulateDirectSample(inout DirectAccum acc, const int2 pix, const Surface surf,
                            const LightSample light, const float3 vis, const float contactDist,
                            const float oneOverPdf, const float hitDist,
                            const bool isMirrorSurface, const float areaSpecSolidAngle)
{
    const float contactVis = (getLuminance(vis) > 0.0 && contactDist > 1e-4)
        ? traceScreenContactShadow(pix, surf.instCustomIndex, surf.normalGeom,
                                   safeNormalize(light.position - surf.position), contactDist)
        : 1.0;
    if (isMirrorSurface)
    {
        float3 d = (float3)0.0;
        shadeDiffuse(surf, light, oneOverPdf, d);
        acc.diffuse += d * (vis * contactVis);
        return;
    }

    float3 d, s;
    shadeAreaAware(surf, light, oneOverPdf, areaSpecSolidAngle, d, s);
    const float3 specContrib = s * vis;
    acc.diffuse += d * (vis * contactVis);
    acc.specular += specContrib;
    const float specLum = getLuminance(specContrib);
    acc.specHitDistSum += hitDist * specLum;
    acc.specHitLumSum += specLum;
}

void shadeMirrorDirectSpecular(inout DirectAccum acc, const Surface surf, const int gridCell)
{
    const float3 mirrorR = reflect(-surf.toViewerDir, surf.normal);
    if (!(dot(surf.normal, mirrorR) > 0.0 && dot(surf.normalGeom, mirrorR) > 0.0))
    {
        return;
    }

    const float ndotv = max(dot(surf.normal, surf.toViewerDir), 0.0);
    const float mirrorAlpha = max(square(surf.roughness), MIN_GGX_ALPHA);

    const uint mirrorLightTotal = q2IsLightGridCellPopulated(gridCell)
        ? min(q2GetLightGridCount(gridCell), 64u)
        : 0u;

    for (uint mi = 0u; mi < mirrorLightTotal; mi++)
    {
        const uint li = q2GetLightGridLight(gridCell, mi);
        if (li < uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) ||
            li >= uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) + globalUniform.lightCount)
        {
            continue;
        }

        const ShLightEncoded encoded = lightSources[li];
        const uint mLightType = encoded.lightType;
        if (mLightType != LIGHT_TYPE_SPHERE && mLightType != LIGHT_TYPE_SPOT)
        {
            continue;
        }

        float3 spCenter;
        float spRadius;
        float3 spColor;
        float3 spotDir = (float3)0.0;
        float spotCosInner = 1.0;
        float spotCosOuter = 0.0;
        if (mLightType == LIGHT_TYPE_SPHERE)
        {
            const SphereLight sp = decodeAsSphereLight(encoded);
            spCenter = sp.center;
            spRadius = max(sp.radius, 1e-4);
            spColor = sp.color;
        }
        else
        {
            const SpotLight sp = decodeAsSpotLight(encoded);
            spCenter = sp.center;
            spRadius = max(sp.radius, 1e-4);
            spColor = sp.color;
            spotDir = sp.direction;
            spotCosInner = sp.cosAngleInner;
            spotCosOuter = sp.cosAngleOuter;
        }

        const float3 toCenter = spCenter - surf.position;
        const float tProj = dot(toCenter, mirrorR);
        const float distAxis = sqrt(max(0.0, dot(toCenter, toCenter) - tProj * tProj));
        const float edgeFeather = max(spRadius * 0.04, max(tProj, 0.0) * 2.5 * mirrorAlpha);
        float hitMask = (tProj > 0.0)
            ? (1.0 - smoothstep(max(spRadius - edgeFeather, 0.0), spRadius + edgeFeather, distAxis))
            : 0.0;
        if (mLightType == LIGHT_TYPE_SPOT && hitMask > 0.0)
        {
            hitMask *= getSpotFactor(dot(-mirrorR, spotDir), spotCosInner, spotCosOuter);
        }
        if (hitMask > 0.0 && getLuminance(spColor) > 0.0)
        {
            const float hitAlong = max(tProj - sqrt(max(spRadius * spRadius - distAxis * distAxis, 0.0)), 0.01);
            const float3 P_hit = surf.position + mirrorR * hitAlong;
            const float3 specVis = traceVisibility(surf, P_hit, li);
            rayStatsAdd(RAY_STATS_CATEGORY_SHADOW_DIRECT, 1);
            const float3 effectiveSpColor = isSdrLightingMode()
                ? sdrBoundIrradiance(spColor * globalUniform.sdrLightingParams.x, 4.0)
                : spColor;
            const float3 specContrib = getFresnelSchlick(ndotv, surf.specularColor) * boostChroma(effectiveSpColor) * hitMask * specVis;
            acc.specular += specContrib;
            const float specLum = getLuminance(specContrib);
            acc.specHitDistSum += min(hitAlong, Q2_MAX_VIEW_DIR_HIT_DIST) * specLum;
            acc.specHitLumSum += specLum;
        }
    }

    if (globalUniform.directionalLightExists != 0 && q2ClusterSeesSky(surf.cluster))
    {
        const DirectionalLight sun = decodeAsDirectionalLight(lightSources[LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET]);
        const float3 toSun = -sun.direction;
        const float cosAngle = dot(toSun, mirrorR);
        const float sunAngRad = max(0.01, sun.angularRadius);
        const float sinSunRad = sin(sunAngRad);
        const float sinAngle = sqrt(max(0.0, 1.0 - cosAngle * cosAngle));
        const float sunFeather = max(sinSunRad * 0.08, 2.5 * mirrorAlpha);
        const float sunMask = (cosAngle > 0.0)
            ? (1.0 - smoothstep(max(sinSunRad - sunFeather, 0.0), sinSunRad + sunFeather, sinAngle))
            : 0.0;
        if (sunMask > 0.0)
        {
            LightSample mirrorSunLight;
            mirrorSunLight.position = surf.position + mirrorR * MAX_RAY_LENGTH;
            mirrorSunLight.color = sun.color;
            mirrorSunLight.dw = 1.0;
            bool mirrorSunTraced = false;
            const float3 mirrorSunVis = traceSunVisibility(surf, mirrorSunLight, mirrorSunTraced);
            if (mirrorSunTraced)
            {
                rayStatsAdd(RAY_STATS_CATEGORY_SHADOW_DIRECT, 1);
            }
            const float3 rawSunRadiance = sun.color / (M_PI * sunAngRad * sunAngRad);
            const float3 sunRadiance = isSdrLightingMode() ? (rawSunRadiance * 0.42) : rawSunRadiance;
            const float3 sunSpec = getFresnelSchlick(ndotv, surf.specularColor) * boostChroma(sunRadiance) * sunMask * mirrorSunVis;
            acc.specular += sunSpec;
            const float sunSpecLum = getLuminance(sunSpec);
            acc.specHitDistSum += Q2_MAX_VIEW_DIR_HIT_DIST * sunSpecLum;
            acc.specHitLumSum += sunSpecLum;
        }
    }
}

// ReSTIR off: neeLightSamples light-grid samples, each with its own shadow ray.
void shadeDirectNee(inout DirectAccum acc, const int2 pix, const uint seed, const Surface surf,
                    const int gridCell, const Q2RestirShadeParams params,
                    const float4 sssData, const bool isMirrorSurface)
{
    const int numNeeSamples = clamp((int)globalUniform.neeLightSamples, 1, 2);
    const bool allowBackFace = (getSubsurfaceMask(sssData) > 0.0);

    uint lightIndices[2] = { LIGHT_INDEX_NONE, LIGHT_INDEX_NONE };
    float lightPdfs[2] = { 0.0, 0.0 };
    const float3 rng0 = float3(
        rnd24(seed, (uint)Q2_RNG_CELL_SELECT),
        rnd24(seed, (uint)Q2_RNG_CELL_SELECT + 1u),
        rnd24(seed, (uint)Q2_RNG_CELL_SELECT + 2u));
    if (numNeeSamples == 2)
    {
        const float3 rng1 = float3(
            rnd24(seed, (uint)Q2_RNG_CELL_SELECT + 4u),
            rnd24(seed, (uint)Q2_RNG_CELL_SELECT + 5u),
            rnd24(seed, (uint)Q2_RNG_CELL_SELECT + 6u));
        q2SampleGridLightsGeom2(gridCell, surf.position, surf.normal, surf.normalGeom, allowBackFace,
                                surf.toViewerDir, params.phongExp, params.phongScale, params.phongWeight,
                                rng0, rng1,
                                lightIndices[0], lightPdfs[0], lightIndices[1], lightPdfs[1]);
    }
    else
    {
        uint lightSlot = 0u;
        float lightMass = 0.0;
        q2SampleGridLightsGeom(gridCell, surf.position, surf.normal, surf.normalGeom, allowBackFace,
                               surf.toViewerDir, params.phongExp, params.phongScale, params.phongWeight, rng0,
                               lightIndices[0], lightSlot, lightPdfs[0], lightMass);
    }

    for (int s = 0; s < numNeeSamples; s++)
    {
        const uint lightIndex = lightIndices[s];
        const float lightPdf = lightPdfs[s];

        if (lightIndex == LIGHT_INDEX_NONE || !(lightPdf > 0.0))
        {
            continue;
        }

        float memberPdf = 1.0;
        LightSample light = sampleLightDirectRis(
            lightSources[lightIndex], surf.position, seed, (uint)s, memberPdf);

        if (!(getLuminance(light.color) > 0.0))
        {
            continue;
        }

        bool lightTraced = false;
        const float3 vis = traceLightVisibility(surf, light, lightIndex, lightTraced);
        if (lightTraced)
        {
            rayStatsAdd(RAY_STATS_CATEGORY_SHADOW_DIRECT, 1);
        }

        const float lightDist = length(light.position - surf.position);
        const float oneOverPdf = 1.0 / max(lightPdf * memberPdf, 1e-9);
        const float areaSpecDw = q2DirectAreaSpecularSolidAngle(lightIndex, false, light.dw, memberPdf);
        accumulateDirectSample(acc, pix, surf, light, vis, lightDist, oneOverPdf,
                               min(lightDist, Q2_MAX_VIEW_DIR_HIT_DIST), isMirrorSurface, areaSpecDw);
        if (!lightTraced)
        {
            acc.diffuse += shadeSubsurfaceBackLit(surf, light, oneOverPdf, sssData, lightIndex, false);
        }
    }

    const float invSamples = 1.0 / (float)numNeeSamples;
    acc.diffuse *= invSamples;
    acc.specular *= invSamples;
    acc.specHitDistSum *= invSamples;
    acc.specHitLumSum *= invSamples;

    // The sun keeps its own deterministic sample and ray on this path.
    if (globalUniform.directionalLightExists != 0)
    {
        const DirectionalLight sun = decodeAsDirectionalLight(lightSources[LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET]);
        const float2 sunRnd = rnd16_2(seed, Q2_RNG_SUN_DISK) * 0.99;
        const LightSample sunLight = sampleDirectionalLight(sun, surf.position, sunRnd);

        if (getLuminance(sunLight.color) > 0.0)
        {
            bool sunTraced;
            const float3 sunVis = traceSunVisibility(surf, sunLight, sunTraced);
            if (sunTraced)
            {
                rayStatsAdd(RAY_STATS_CATEGORY_SHADOW_DIRECT, 1);
            }

            accumulateDirectSample(acc, pix, surf, sunLight, sunVis, globalUniform.rayLength, 1.0,
                                   Q2_MAX_VIEW_DIR_HIT_DIST, isMirrorSurface, 0.0);
            if (!sunTraced)
            {
                acc.diffuse += shadeSubsurfaceBackLit(surf, sunLight, 1.0, sssData, LIGHT_INDEX_NONE, true);
            }
        }
    }
}

// The visibility of the reservoir's winner: the canonical shadow test of dispatch 1 when the
// winner is the canonical light (same sample point, same surface), otherwise one ray.
float3 restirWinnerVisibility(const Surface surf, const LightSample light, const uint lightIndex,
                              const bool isSun, const uint flags, const uint canonicalLight,
                              const bool isCanonSample, const float3 canonTint)
{
    float3 vis;
    if (isCanonSample && (flags & Q2_RESTIR_FLAG_CANON_VISIBLE) != 0u)
    {
        vis = (float3)1.0;
    }
    else if (isCanonSample && (flags & Q2_RESTIR_FLAG_CANON_OCCLUDED) != 0u)
    {
        vis = (float3)0.0;
    }
    else if (isCanonSample && (flags & Q2_RESTIR_FLAG_CANON_TINTED) != 0u)
    {
        vis = canonTint;
    }
    else
    {
        vis = q2DirectTraceLight(surf, light, lightIndex);
    }

#ifdef DESC_SET_CLOUD_SHADOW
    if (isSun && getLuminance(vis) > 0.0)
    {
        vis *= getCloudSunTransmittance(surf.position, safeNormalize(light.position - surf.position), false);
    }
#endif
    return vis;
}

// ReSTIR on: spatial reuse over this frame's intermediate reservoirs, one shaded winner (a local
// light or the sun), and the final reservoir for the next frame.
void shadeDirectRestir(inout DirectAccum acc, const int2 pix, const uint seed, const Surface surf,
                       const bool isGradient, const int gridCell, const Q2RestirShadeParams params,
                       const float4 sssData, const bool isMirrorSurface)
{
    uint flags;
    uint canonicalLight;
    uint occHintLight;
    float3 canonTint;
    ShRestirReservoir chosen = q2RestirLoadIntermediateEx(pix, flags, canonicalLight, occHintLight, canonTint);

    const bool canonWasVisibleInRes =
        (flags & Q2_RESTIR_FLAG_CANON_VISIBLE) != 0u &&
        (flags & Q2_RESTIR_FLAG_CANON_IN_RES) != 0u &&
        canonicalLight != uint(LIGHT_INDEX_NONE) &&
        q2RestirIsUsable(chosen) &&
        q2RestirLightId(chosen.lightIndex) == canonicalLight;

    if ((flags & Q2_RESTIR_FLAG_NO_SPATIAL) == 0u)
    {
        q2RestirSpatialReuse(chosen, seed, pix, getRegularPixFromCheckerboardPix(pix), surf, params);
    }
    q2RestirClampSamples(chosen, 20u);

    const float reservoirWeight = q2RestirFinalWeight(chosen, gridCell);
    if (reservoirWeight > 0.0)
    {
        const uint canonSeed16 = q2RestirDeriveSeed16(seed);
        if (canonWasVisibleInRes && q2RestirLightId(chosen.lightIndex) == canonicalLight)
        {
            chosen.lightIndex = q2RestirPackLightSample(canonicalLight, canonSeed16);
        }
        const uint lightIndex = q2RestirLightId(chosen.lightIndex);
        const uint winnerSeed16 = q2RestirSampleSeed16(chosen.lightIndex);
        const bool isCanonSample = (lightIndex == canonicalLight) &&
            (!q2DirectUsesSampleSeed(lightIndex) || winnerSeed16 == canonSeed16);
        const bool isSun = q2RestirIsSun(lightIndex);
        float memberPdf;
        const LightSample light = q2DirectLightSample(
            lightIndex, winnerSeed16, surf, seed, memberPdf);

        if (getLuminance(light.color) > 0.0)
        {
            const bool facing = q2DirectLightFacing(surf, light, isSun);
            const float3 vis = facing
                ? restirWinnerVisibility(surf, light, lightIndex, isSun, flags,
                                         canonicalLight, isCanonSample, canonTint)
                : (float3)0.0;

            if (!facing || !(getLuminance(vis) > 0.0))
            {
                if (!isSun && lightIndex < 4096u && facing)
                {
                    const uint pass2Slot = (uint(max(pix.x, 0)) + uint(max(pix.y, 0)) * 3u + globalUniform.frameId) & 3u;
                    if (occHintLight == uint(LIGHT_INDEX_NONE) || pass2Slot == 0u)
                    {
                        occHintLight = lightIndex;
                    }
                }
                // Keep the confidence, drop the weight, and remember the occluded light and its
                // contribution weight for the gradient replay.
                const uint occludedLight = (lightIndex < 4096u) ? lightIndex : 0xFFFFu;
                const uint packedReplayW = (occludedLight < 4096u)
                    ? (f32tof16(clamp(reservoirWeight, 0.0, 65000.0)) & 0xFFFFu)
                    : 0u;
                chosen.lightIndex = occludedLight | (packedReplayW << 16u);
                chosen.weightSum = 0.0;
                chosen.selectedTarget = 0.0;
            }
            else if (occHintLight == lightIndex)
            {
                occHintLight = uint(LIGHT_INDEX_NONE);
            }

            const float lightPdf = 1.0 / reservoirWeight;
            const float oneOverPdf = 1.0 / max(lightPdf * memberPdf, 1e-9);
            const float lightDist = length(light.position - surf.position);
            const float areaSpecDw = q2DirectAreaSpecularSolidAngle(lightIndex, isSun, light.dw, memberPdf);
            accumulateDirectSample(acc, pix, surf, light, vis,
                                   isSun ? globalUniform.rayLength : lightDist, oneOverPdf,
                                   isSun ? Q2_MAX_VIEW_DIR_HIT_DIST : min(lightDist, Q2_MAX_VIEW_DIR_HIT_DIST),
                                   isMirrorSurface, areaSpecDw);
            if (!facing && !isSun)
            {
                acc.diffuse += shadeSubsurfaceBackLit(surf, light, oneOverPdf, sssData, lightIndex, false);
            }
        }
        else
        {
            chosen.lightIndex = uint(LIGHT_INDEX_NONE);
            chosen.weightSum = 0.0;
            chosen.selectedTarget = 0.0;
        }
    }

    if ((flags & Q2_RESTIR_FLAG_STORE_EMPTY) != 0u)
    {
        q2RestirStoreEmpty(pix);
    }
    else
    {
        if (isGradient)
        {
            q2RestirClampSamples(chosen, 16u);
        }
        q2RestirStoreFinal(pix, chosen, occHintLight);
    }

    // The sun's back-lit subsurface term runs only on translucent SSS surfaces (no ray on opaque).
    if (globalUniform.directionalLightExists != 0 && getSubsurfaceMask(sssData) > 0.0)
    {
        const DirectionalLight sun = decodeAsDirectionalLight(lightSources[LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET]);
        const LightSample sunLight = sampleDirectionalLight(sun, surf.position, rnd16_2(seed, Q2_RNG_SUN_DISK) * 0.99);
        if (getLuminance(sunLight.color) > 0.0 && !q2DirectLightFacing(surf, sunLight, true))
        {
            acc.diffuse += shadeSubsurfaceBackLit(surf, sunLight, 1.0, sssData, LIGHT_INDEX_NONE, true);
        }
    }
}

[numthreads(8, 4, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const int2 pix = int2(dispatchThreadID.xy);
    if (pix.x >= int(globalUniform.renderWidth) || pix.y >= int(globalUniform.renderHeight))
    {
        return;
    }

    const uint seed = framebufQ2RngSeed_Sampled.Load(int3(pix, 0)).r;

    const bool useRestir = globalUniform.restirParams.x != 0u;

    float surfMetallic = 0.0;
    Surface surf = fetchGbufferSurfaceWithMetallic(pix, surfMetallic);

    if (surf.isSky)
    {
        if (useRestir)
        {
            q2RestirStoreEmpty(pix);
        }

        framebufUnfilteredDirect[pix] = (uint4)0;
        framebufUnfilteredSpecular[pix] = (uint4)0;
        framebufViewDirection[pix] = float4(-surf.toViewerDir, -1.0);
        return;
    }

    const bool isGradient = q2DirectApplyGradientSurface(pix, surf);
    const int  gridCell = q2GetLightGridCell(surf.position);
    const float4 sssData = framebufQ2Subsurface_Sampled.Load(int3(pix, 0));
    const Q2RestirShadeParams params = q2DirectPixelShadeParams(
        surf, surfMetallic, getSubsurfaceMask(sssData) > 0.0);

    DirectAccum acc;
    acc.diffuse = (float3)0.0;
    acc.specular = (float3)0.0;
    acc.specHitDistSum = 0.0;
    acc.specHitLumSum = 0.0;

    const bool isMirrorSurface = (surf.roughness <= 0.025);
    const bool useAdaptiveNee = useRestir && q2RestirShouldUseAdaptiveNee(gridCell);

    if (useRestir && !useAdaptiveNee)
    {
        shadeDirectRestir(acc, pix, seed, surf, isGradient, gridCell, params, sssData, isMirrorSurface);
    }
    else
    {
        if (useRestir)
        {
            q2RestirStoreEmpty(pix);
        }
        shadeDirectNee(acc, pix, seed, surf, gridCell, params, sssData, isMirrorSurface);
    }

    if (isMirrorSurface)
    {
        shadeMirrorDirectSpecular(acc, surf, gridCell);
    }

    const float3 safeDirectDiffuse = all(isfinite(acc.diffuse))
        ? min(max(acc.diffuse, (float3)0.0), (float3)32768.0)
        : (float3)0.0;
    imageStoreUnfilteredDirect(pix, safeDirectDiffuse);
    const float3 demodDirectSpec = demodulateSpecular(acc.specular, surf.specularColor);
    const float3 safeDirectSpec = (globalUniform.antiFireflyEnabled != 0u)
        ? q2RegularizeDemodulatedSpecular(demodDirectSpec, surf.roughness)
        : min(max(demodDirectSpec, (float3)0.0), (float3)32768.0);
    imageStoreUnfilteredSpecular(pix, safeDirectSpec);
    const float directHitDist = acc.specHitLumSum > 1e-6
        ? clamp(acc.specHitDistSum / acc.specHitLumSum, 0.0, Q2_MAX_VIEW_DIR_HIT_DIST)
        : -1.0;
    framebufViewDirection[pix] = float4(-surf.toViewerDir, directHitDist);
}
