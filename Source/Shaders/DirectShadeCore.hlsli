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
// Shared direct-lighting shading core used by RtRaygenDirect.rgen.hlsl.

#ifndef DIRECT_SHADE_CORE_HLSLI_
#define DIRECT_SHADE_CORE_HLSLI_

#ifndef QR_DIRECT_SPEC_MODE
#define QR_DIRECT_SPEC_MODE 2u
#endif

#ifndef QR_DIRECT_SPEC_HAS_SSS
#define QR_DIRECT_SPEC_HAS_SSS 1u
#endif

bool directSssFeatureActive()
{
    return (QR_DIRECT_SPEC_HAS_SSS != 0u) &&
           ((globalUniform.sceneFeatureParams.x & uint(SCENE_FEATURE_HAS_SUBSURFACE)) != 0u);
}

struct DirectAccum
{
    float3 diffuse;
    float3 specular;
    float  specHitDistSum;
    float  specHitLumSum;
    uint   shadowRayCount;
};

struct DirectEvalSample
{
    uint        lightIndex;
    bool        isSun;
    uint        effectiveSeed;
    uint        sampleOrd;
    float       lightPdf;
    LightSample light;
    float3      vis;
    float       contactDist;
    float       oneOverPdf;
    float       hitDist;
    float       areaSpecDw;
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
// their direct specular analytically in shadeMirrorDirectSpecular; non-mirror surfaces evaluate
// analytic Representative-Point GGX / LTC specular (zero extra shadow rays).
void accumulateDirectSample(inout DirectAccum acc, const int2 pix, const Surface surf,
                            const uint lightIndex, const bool isSun, const bool allowBackFace,
                            const uint effectiveSeed, const uint sampleOrd,
                            const float lightPdf, const LightSample light,
                            const float3 vis, const float contactDist,
                            const float oneOverPdf, const float hitDist,
                            const bool isMirrorSurface, const bool skipAnalyticSpec,
                            const float areaSpecSolidAngle)
{
    const bool hasVis = (getLuminance(vis) > 0.0);
    const float contactVis = (hasVis && contactDist > 1e-4)
        ? traceScreenContactShadow(pix, surf.instCustomIndex, surf.normalGeom,
                                   safeNormalize(light.position - surf.position), contactDist)
        : 1.0;
    if (isMirrorSurface || skipAnalyticSpec)
    {
        float3 d = (float3)0.0;
        shadeDiffuse(surf, light, oneOverPdf, d);
        acc.diffuse += d * (vis * contactVis);
        return;
    }

    float3 d = (float3)0.0;
    float3 s = (float3)0.0;
    float specDist = hitDist;
    bool analyticOk = false;
    if (hasVis)
    {
        analyticOk = q2EvalDirectAnalyticSpecular(
            surf, lightIndex, isSun, allowBackFace, effectiveSeed, sampleOrd,
            lightPdf, oneOverPdf, s, specDist);
    }

    if (analyticOk)
    {
        shadeDiffuse(surf, light, oneOverPdf, d);
        float3 dClampRef = d;
        if (QR_DIRECT_SPEC_AREA_LIGHTS != 0u && !isSun &&
            lightIndex < uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) + globalUniform.lightCount)
        {
            const ShLightEncoded enc = lightSources[lightIndex];
            if ((enc.lightType == LIGHT_TYPE_TEXTURED_AREA || enc.lightType == LIGHT_TYPE_DTAL_GROUP) &&
                asuint(enc.data_0.w) != 0u)
            {
                const float proj = (enc.lightType == LIGHT_TYPE_TEXTURED_AREA)
                    ? enc.projector
                    : enc.data_2.w;
                const float meanEm = (enc.lightType == LIGHT_TYPE_TEXTURED_AREA)
                    ? max(enc.data_1.w, 0.0)
                    : max(enc.data_1.x, 0.0);
                if (proj <= 0.5 && meanEm > 1e-5)
                {
                    const float3 emitN = safeNormalize(enc.data_7.xyz);
                    const float cosNL = max(dot(emitN, safeNormalize(surf.position - light.position)), 0.0);
                    float spotRef = (enc.coneCosOuter > 0.0)
                        ? getSpotFactor(cosNL, enc.coneCosInner, enc.coneCosOuter)
                        : sqrt(cosNL);
                    if (enc.lightType == LIGHT_TYPE_DTAL_GROUP && enc.coneCosOuter <= 0.0)
                    {
                        spotRef = max(spotRef, 0.25);
                    }
                    if (spotRef > 0.0)
                    {
                        LightSample meanSample = light;
                        const float sdrGain = isSdrLightingMode() ? globalUniform.sdrLightingParams.x : 1.0;
                        meanSample.color = enc.color * (meanEm * spotRef * sdrGain);
                        float3 dMean = (float3)0.0;
                        shadeDiffuse(surf, meanSample, oneOverPdf, dMean);
                        dClampRef = max(d, dMean);
                    }
                }
            }
        }
        q2SoftClampAreaSpecular(surf, dClampRef, areaSpecSolidAngle, s);
    }
    else
    {
        shadeAreaAware(surf, light, oneOverPdf, areaSpecSolidAngle, d, s);
    }

    if (isSdrLightingMode() && !isSun)
    {
        // Local lights carry kSdrLightGain (22x) so diffuse irradiance hits sdrIrrCeiling (6.0),
        // then diffuse is compressed by sdrBoundIrradiance(..., 6.0). Rescale direct specular to
        // ~1.8x-2.1x over physical HDR matching post-bound SDR diffuse exposure so glossy highlights
        // stay crisp while rough/matte dielectrics never blow out into a flat white coat.
        // Sun lights already use 0.42 in sampleDirectionalLight and must not be rescaled here.
        s *= (1.8 / max(globalUniform.sdrLightingParams.x, 1.0));
    }

    const float3 specContrib = s * vis;
    acc.diffuse += d * (vis * contactVis);
    acc.specular += specContrib;
    const float specLum = getLuminance(specContrib);
    acc.specHitDistSum += clamp(specDist, 0.0, Q2_MAX_VIEW_DIR_HIT_DIST) * specLum;
    acc.specHitLumSum += specLum;
}

void accumulateDirectSunSample(inout DirectAccum acc, const int2 pix, const Surface surf,
                               const LightSample sunLight, const float3 sunVis,
                               const bool isMirrorSurface, const bool skipAnalyticSpec)
{
    const bool hasVis = (getLuminance(sunVis) > 0.0);
    const float contactVis = hasVis
        ? traceScreenContactShadow(pix, surf.instCustomIndex, surf.normalGeom,
                                   safeNormalize(sunLight.position - surf.position),
                                   globalUniform.rayLength)
        : 1.0;
    float3 d = (float3)0.0;
    if (isMirrorSurface || skipAnalyticSpec)
    {
        shadeDiffuse(surf, sunLight, 1.0, d);
        acc.diffuse += d * (sunVis * contactVis);
        return;
    }
    float3 s = (float3)0.0;
    shadeAreaAware(surf, sunLight, 1.0, 0.0, d, s);
    const float3 specContrib = s * sunVis;
    acc.diffuse += d * (sunVis * contactVis);
    acc.specular += specContrib;
    const float specLum = getLuminance(specContrib);
    acc.specHitDistSum += Q2_MAX_VIEW_DIR_HIT_DIST * specLum;
    acc.specHitLumSum += specLum;
}

void addMirrorDirectSpecHit(inout DirectAccum acc, const Surface surf, const uint lightIndex,
                            const float ndotv, const float3 hitPos, const float hitDist,
                            const float3 rawEmitColor, const float hitMask)
{
    if (!(hitMask > 0.0) || !(getLuminance(rawEmitColor) > 0.0))
    {
        return;
    }

    const float3 specVis = traceVisibility(surf, hitPos, lightIndex);
    acc.shadowRayCount++;
    const float3 effectiveColor = isSdrLightingMode()
        ? sdrBoundIrradiance(rawEmitColor * globalUniform.sdrLightingParams.x, 4.0)
        : rawEmitColor;
    const float3 specContrib = getFresnelSchlick(ndotv, surf.specularColor) * boostChroma(effectiveColor) * hitMask * specVis;
    acc.specular += specContrib;
    const float specLum = getLuminance(specContrib);
    acc.specHitDistSum += min(hitDist, Q2_MAX_VIEW_DIR_HIT_DIST) * specLum;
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
        bool foundMirrorHit = false;
        float3 mirrorHitPos = (float3)0.0;
        float mirrorHitDist = 0.0;
        float3 mirrorEmit = (float3)0.0;
        float mirrorHitMask = 0.0;

        if (mLightType == LIGHT_TYPE_SPHERE || mLightType == LIGHT_TYPE_SPOT)
        {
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
            if (hitMask > 0.0)
            {
                const float hitAlong = max(tProj - sqrt(max(spRadius * spRadius - distAxis * distAxis, 0.0)), 0.01);
                foundMirrorHit = true;
                mirrorHitPos = surf.position + mirrorR * hitAlong;
                mirrorHitDist = hitAlong;
                mirrorEmit = spColor;
                mirrorHitMask = hitMask;
            }
        }
        else if (QR_DIRECT_SPEC_AREA_LIGHTS != 0u && mLightType == LIGHT_TYPE_TRIANGLE)
        {
            const TriangleLight tri = decodeAsTriangleLight(encoded);
            if (dot(tri.normal, mirrorR) < -1e-6)
            {
                float hitT = 0.0;
                float3 hitPos = (float3)0.0;
                if (q2IntersectRayTriangle(surf.position, mirrorR,
                                           tri.position[0], tri.position[1], tri.position[2],
                                           0.01, globalUniform.rayLength, hitT, hitPos))
                {
                    const float polySpot = getPolySpotFactor(tri.normal, -mirrorR);
                    foundMirrorHit = true;
                    mirrorHitPos = hitPos;
                    mirrorHitDist = hitT;
                    mirrorEmit = tri.color * polySpot;
                    mirrorHitMask = 1.0;
                }
            }
        }
        else if (QR_DIRECT_SPEC_AREA_LIGHTS != 0u && mLightType == LIGHT_TYPE_TEXTURED_AREA)
        {
            const TexturedAreaLight tal = decodeAsTexturedAreaLight(encoded);
            float hitT = 0.0;
            float3 hitPos = (float3)0.0;
            float2 hitUv = (float2)0.0;
            float negDenom = 0.0;
            if (q2IntersectRayAreaPolygon(surf.position, mirrorR, tal.A, tal.B, tal.C, tal.normal,
                                          tal.uvVerts, tal.numVerts, 0.01, globalUniform.rayLength,
                                          hitT, hitPos, hitUv, negDenom))
            {
                const uint textureIndex = asuint(tal.textureIndex);
                const float emissMask = (textureIndex != 0u)
                    ? getTextureSampleLod(textureIndex, hitUv, 0.0).b
                    : max(tal.meanEmiss, 0.0);
                const float spot = (tal.coneCosOuter > 0.0)
                    ? getSpotFactor(negDenom, tal.coneCosInner, tal.coneCosOuter)
                    : sqrt(negDenom);
                foundMirrorHit = true;
                mirrorHitPos = hitPos;
                mirrorHitDist = hitT;
                mirrorEmit = tal.color * (emissMask * spot);
                mirrorHitMask = 1.0;
            }
        }
        else if (QR_DIRECT_SPEC_AREA_LIGHTS != 0u && mLightType == LIGHT_TYPE_DTAL_GROUP)
        {
            const DtalGroupLight g = decodeAsDtalGroupLight(encoded);
            if (g.memberCount == 0u || !(g.reach > 0.0))
            {
                continue;
            }

            const float maxRange = min(g.reach, globalUniform.rayLength);
            const float3 toCenter = g.center - surf.position;
            const float tProj = dot(toCenter, mirrorR);
            const float boundR = max(g.boundsRadius, 0.0) + 0.05;
            if (tProj < -boundR || tProj > maxRange + boundR)
            {
                continue;
            }
            const float distSqAxis = max(0.0, dot(toCenter, toCenter) - tProj * tProj);
            if (distSqAxis > square(boundR))
            {
                continue;
            }

            float bestT = maxRange + 1.0;
            float3 bestHitPos = (float3)0.0;
            float2 bestUv = (float2)0.0;
            float bestNegDenom = 0.0;
            bool foundHit = false;
            const uint maxMembers = min(g.memberCount, 64u);
            for (uint dmi = 0u; dmi < maxMembers; dmi++)
            {
                const ShDtalMember m = dtalMembers[g.memberBase + dmi];
                float hitT = 0.0;
                float3 hitPos = (float3)0.0;
                float2 hitUv = (float2)0.0;
                float negDenom = 0.0;
                if (q2IntersectRayDtalMember(surf.position, mirrorR, m, 0.01, min(bestT, maxRange),
                                             hitT, hitPos, hitUv, negDenom))
                {
                    bestT = hitT;
                    bestHitPos = hitPos;
                    bestUv = hitUv;
                    bestNegDenom = negDenom;
                    foundHit = true;
                }
            }

            if (foundHit)
            {
                const float reachW = q2EvalReachWindow(bestT, maxRange);
                if (reachW > 0.0)
                {
                    const uint textureIndex = asuint(g.textureIndex);
                    const float emissMask = (textureIndex != 0u)
                        ? getTextureSampleLod(textureIndex, bestUv, 0.0).b
                        : max(g.meanEmiss, 0.0);
                    const float spot = (g.coneCosOuter > 0.0)
                        ? getSpotFactor(bestNegDenom, g.coneCosInner, g.coneCosOuter)
                        : sqrt(bestNegDenom);
                    foundMirrorHit = true;
                    mirrorHitPos = bestHitPos;
                    mirrorHitDist = bestT;
                    mirrorEmit = g.color * (emissMask * spot * reachW);
                    mirrorHitMask = 1.0;
                }
            }
        }

        if (foundMirrorHit)
        {
            addMirrorDirectSpecHit(acc, surf, li, ndotv, mirrorHitPos, mirrorHitDist, mirrorEmit, mirrorHitMask);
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
                acc.shadowRayCount++;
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
void shadeDirectNeeCollect(inout DirectAccum acc, const uint seed, const Surface surf,
                           const int gridCell, const Q2RestirShadeParams params,
                           const float4 sssData,
                           out DirectEvalSample outSamples[2],
                           out uint outSampleCount,
                           out float outInvSamples,
                           out float3 outLocalSssDiffuse)
{
    const int numNeeSamples = clamp((int)globalUniform.neeLightSamples, 1, 2);
    const bool allowBackFace = (getSubsurfaceMask(sssData) > 0.0);
    outSamples[0] = (DirectEvalSample)0;
    outSamples[1] = (DirectEvalSample)0;
    outSampleCount = 0u;
    outInvSamples = 1.0 / (float)numNeeSamples;
    outLocalSssDiffuse = (float3)0.0;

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
            lightSources[lightIndex], surf.position, surf.normal, surf.normalGeom,
            true, allowBackFace, seed, (uint)s, memberPdf);

        if (!(getLuminance(light.color) > 0.0))
        {
            continue;
        }

        bool lightTraced = false;
        const float3 vis = traceLightVisibility(surf, light, lightIndex, lightTraced);
        if (lightTraced)
        {
            acc.shadowRayCount++;
        }

        const float lightDist = length(light.position - surf.position);
        const float oneOverPdf = 1.0 / max(lightPdf * memberPdf, 1e-9);
        const float areaSpecDw = q2DirectAreaSpecularSolidAngle(lightIndex, false, light.dw, memberPdf);
        DirectEvalSample es;
        es.lightIndex = lightIndex;
        es.isSun = false;
        es.effectiveSeed = seed;
        es.sampleOrd = (uint)s;
        es.lightPdf = lightPdf;
        es.light = light;
        es.vis = vis;
        es.contactDist = lightDist;
        es.oneOverPdf = oneOverPdf;
        es.hitDist = min(lightDist, Q2_MAX_VIEW_DIR_HIT_DIST);
        es.areaSpecDw = areaSpecDw;
        outSamples[outSampleCount++] = es;
        if (!lightTraced && directSssFeatureActive())
        {
            outLocalSssDiffuse += shadeSubsurfaceBackLit(surf, light, oneOverPdf, sssData, lightIndex, false);
        }
    }
}

void shadeDirectNeeSun(inout DirectAccum acc, const int2 pix, const uint seed, const Surface surf,
                       const float4 sssData, const bool isMirrorSurface, const bool skipAnalyticSpec)
{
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
                acc.shadowRayCount++;
            }

            accumulateDirectSunSample(acc, pix, surf, sunLight, sunVis, isMirrorSurface, skipAnalyticSpec);
            if (!sunTraced && directSssFeatureActive())
            {
                acc.diffuse += shadeSubsurfaceBackLit(surf, sunLight, 1.0, sssData, LIGHT_INDEX_NONE, true);
            }
        }
    }
}

// The visibility of the reservoir's winner: the canonical shadow test of dispatch 1 when the
// winner is the canonical light (same sample point, same surface), otherwise one ray.
// Note: shadowRayCount batches all direct rays for a single rayStatsAdd in RtRaygenDirect.rgen.hlsl.
float3 restirWinnerVisibility(const Surface surf, const LightSample light, const uint lightIndex,
                              const bool isSun, const uint flags, const uint canonicalLight,
                              const bool isCanonSample, const float3 canonTint,
                              inout uint shadowRayCount)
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
        vis = q2DirectTraceLightNoStats(surf, light, lightIndex);
        shadowRayCount++;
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
void shadeDirectRestirCollect(inout DirectAccum acc, const int2 pix, const uint seed, const Surface surf,
                              const bool isGradient, const int gridCell, const Q2RestirShadeParams params,
                              const float4 sssData,
                              out DirectEvalSample outSamples[2],
                              out uint outSampleCount,
                              out float3 outSssDiffuse)
{
    outSamples[0] = (DirectEvalSample)0;
    outSamples[1] = (DirectEvalSample)0;
    outSampleCount = 0u;
    outSssDiffuse = (float3)0.0;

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
        if (canonWasVisibleInRes && !q2DirectUsesSampleSeed(canonicalLight) &&
            q2RestirLightId(chosen.lightIndex) == canonicalLight)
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
            lightIndex, winnerSeed16, surf, params.allowBackFace, seed, memberPdf);

        if (getLuminance(light.color) > 0.0)
        {
            const bool facing = q2DirectLightFacing(surf, light, isSun);
            const float3 vis = facing
                ? restirWinnerVisibility(surf, light, lightIndex, isSun, flags,
                                         canonicalLight, isCanonSample, canonTint,
                                         acc.shadowRayCount)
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
            const uint effectiveSeed = q2DirectEffectiveSeed(lightIndex, winnerSeed16, seed);
            DirectEvalSample es;
            es.lightIndex = lightIndex;
            es.isSun = isSun;
            es.effectiveSeed = effectiveSeed;
            es.sampleOrd = 0u;
            es.lightPdf = lightPdf;
            es.light = light;
            es.vis = vis;
            es.contactDist = isSun ? globalUniform.rayLength : lightDist;
            es.oneOverPdf = oneOverPdf;
            es.hitDist = isSun ? Q2_MAX_VIEW_DIR_HIT_DIST : min(lightDist, Q2_MAX_VIEW_DIR_HIT_DIST);
            es.areaSpecDw = areaSpecDw;
            outSamples[outSampleCount++] = es;
            if (!facing && !isSun && directSssFeatureActive())
            {
                outSssDiffuse += shadeSubsurfaceBackLit(surf, light, oneOverPdf, sssData, lightIndex, false);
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
    if (directSssFeatureActive() && globalUniform.directionalLightExists != 0 && getSubsurfaceMask(sssData) > 0.0)
    {
        const DirectionalLight sun = decodeAsDirectionalLight(lightSources[LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET]);
        const LightSample sunLight = sampleDirectionalLight(sun, surf.position, rnd16_2(seed, Q2_RNG_SUN_DISK) * 0.99);
        if (getLuminance(sunLight.color) > 0.0 && !q2DirectLightFacing(surf, sunLight, true))
        {
            outSssDiffuse += shadeSubsurfaceBackLit(surf, sunLight, 1.0, sssData, LIGHT_INDEX_NONE, true);
        }
    }
}

uint q2DirectShadePixel(const int2 pix)
{
    const bool useRestir = (QR_DIRECT_SPEC_MODE == 1u)
        ? true
        : ((QR_DIRECT_SPEC_MODE != 0u) && (globalUniform.restirParams.x != 0u));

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
        return 0u;
    }

    const uint seed = (globalUniform.fltEnable.y >= 0.5)
        ? getRandomSeed(pix, globalUniform.frameId)
        : framebufQ2RngSeed_Sampled.Load(int3(pix, 0)).r;

    const float3 gridNormalGeom = surf.normalGeom;
    const bool isGradient = q2DirectApplyGradientSurface(pix, surf);
    const int  gridCell = (QR_DIRECT_SPEC_MODE == 1u)
        ? q2GetLightGridCell(surf.position)
        : q2GetLightGridCellForPixel(surf.position, gridNormalGeom, pix, globalUniform.frameId);
    const float4 sssData = directSssFeatureActive()
        ? framebufQ2Subsurface_Sampled.Load(int3(pix, 0))
        : (float4)0.0;
    const Q2RestirShadeParams params = q2DirectPixelShadeParams(
        surf, surfMetallic, getSubsurfaceMask(sssData) > 0.0);

    DirectAccum acc;
    acc.diffuse = (float3)0.0;
    acc.specular = (float3)0.0;
    acc.specHitDistSum = 0.0;
    acc.specHitLumSum = 0.0;
    acc.shadowRayCount = 0u;

    const bool isMirrorSurface = (surf.roughness <= 0.025);
    const bool skipAnalyticSpec = (globalUniform.finalGatherParams.x != 0u) &&
                                  (surfMetallic <= 0.002) && (surf.roughness >= 0.795);
    const bool useAdaptiveNee = (QR_DIRECT_SPEC_MODE == 2u) && useRestir &&
                                q2RestirShouldUseAdaptiveNee(gridCell, surf.cluster);
    const bool ranRestir = useRestir && !useAdaptiveNee;

    DirectEvalSample evalSamples[2];
    uint evalSampleCount = 0u;
    float evalInvSamples = 1.0;
    float3 evalSssDiffuse = (float3)0.0;

    if (ranRestir)
    {
        shadeDirectRestirCollect(acc, pix, seed, surf, isGradient, gridCell, params, sssData,
                                 evalSamples, evalSampleCount, evalSssDiffuse);
    }
    else
    {
        if (useRestir)
        {
            q2RestirStoreEmpty(pix);
        }
        shadeDirectNeeCollect(acc, seed, surf, gridCell, params, sssData,
                              evalSamples, evalSampleCount, evalInvSamples, evalSssDiffuse);
    }

    // Single shared accumulation site so AreaSpecularLtc is inlined at most once.
    for (uint ei = 0u; ei < evalSampleCount; ei++)
    {
        const DirectEvalSample es = evalSamples[ei];
        accumulateDirectSample(acc, pix, surf, es.lightIndex, es.isSun, params.allowBackFace,
                               es.effectiveSeed, es.sampleOrd, es.lightPdf, es.light, es.vis,
                               es.contactDist, es.oneOverPdf, es.hitDist,
                               isMirrorSurface, skipAnalyticSpec, es.areaSpecDw);
    }

    if (ranRestir)
    {
        acc.diffuse += evalSssDiffuse;
    }
    else
    {
        acc.diffuse = (acc.diffuse + evalSssDiffuse) * evalInvSamples;
        acc.specular *= evalInvSamples;
        acc.specHitDistSum *= evalInvSamples;
        acc.specHitLumSum *= evalInvSamples;
        shadeDirectNeeSun(acc, pix, seed, surf, sssData, isMirrorSurface, skipAnalyticSpec);
    }

    if (isMirrorSurface)
    {
        shadeMirrorDirectSpecular(acc, surf, gridCell);
    }

    const float3 safeDirectDiffuse = all(isfinite(acc.diffuse))
        ? min(max(acc.diffuse, (float3)0.0), (float3)32768.0)
        : (float3)0.0;
    imageStoreUnfilteredDirect(pix, safeDirectDiffuse);
    float directHitDist = -1.0;
    if (skipAnalyticSpec)
    {
        framebufUnfilteredSpecular[pix] = (uint4)0;
    }
    else
    {
        const float3 demodDirectSpec = demodulateSpecular(acc.specular, surf.specularColor);
        const float3 safeDirectSpec = (globalUniform.antiFireflyEnabled != 0u)
            ? q2RegularizeDemodulatedSpecular(demodDirectSpec, surf.roughness)
            : min(max(demodDirectSpec, (float3)0.0), (float3)32768.0);
        imageStoreUnfilteredSpecular(pix, safeDirectSpec);
        directHitDist = acc.specHitLumSum > 1e-6
            ? clamp(acc.specHitDistSum / acc.specHitLumSum, 0.0, Q2_MAX_VIEW_DIR_HIT_DIST)
            : -1.0;
    }
    framebufViewDirection[pix] = float4(-surf.toViewerDir, directHitDist);
    return acc.shadowRayCount;
}

#endif
