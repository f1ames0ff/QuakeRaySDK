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
#include "RaygenCommon.hlsli"
#include "Q2Asvgf.hlsli"
#include "Q2LightLists.hlsli"
#include "GlobalLightSampling.hlsli"
#include "SubsurfaceTranslucency.hlsli"

#define Q2_RNG_CELL_SELECT 200
#define Q2_RNG_LIGHT_POINT 208
#define Q2_RNG_LIGHT_MEMBER 216
#define Q2_RNG_SUN_DISK 212

#define Q2_DIRECT_MAX_SPHERE_SOLID_ANGLE (2.0 * M_PI)

[shader("raygeneration")]
void main()
{
    const int2 pix = (int2)DispatchRaysIndex().xy;

    const uint seed = framebufQ2RngSeed_Sampled.Load(int3(pix, 0)).r;

    const Surface surf = fetchGbufferSurface(pix);

    if (surf.isSky)
    {
        framebufUnfilteredDirect[pix] = (uint4)0;
        framebufUnfilteredSpecular[pix] = (uint4)0;
        framebufViewDirection[pix] = float4(-surf.toViewerDir, -1.0);
        return;
    }

    const bool useGlobalRestir = globalUniform.restirParams.x != 0u;
    const bool isGradient = useGlobalRestir ? false : q2GetIsGradient(pix);
    const uint cluster = framebufQ2Cluster_Sampled.Load(int3(pix, 0)).r;

    const float metallic = framebufMetallicRoughness_Sampled.Load(int3(pix, 0)).x;
    const float ndotv = max(dot(surf.normal, surf.toViewerDir), 0.0);
    const float f0Lum = lerp(BRDF_MIN_SPECULAR_COLOR, 0.85, metallic);
    const float fresnelLum = f0Lum + (1.0 - f0Lum) * pow(1.0 - ndotv, 5.0);
    const float diffLum = (1.0 - metallic) * 0.5;
    const float alpha = square(surf.roughness);
    const float phongExp = min(q2RoughnessSquareToSpecPower(alpha), 256.0);
    const float phongScale = min(100.0, 1.0 / (M_PI * max(alpha * alpha, 1e-4)));
    const float phongWeight = clamp(fresnelLum / max(fresnelLum + diffLum, 1e-4), 0.05, 0.92);
    const bool isMirrorSurface = (surf.roughness <= 0.025);
    const float3 mirrorR = reflect(-surf.toViewerDir, surf.normal);
    const float mirrorAlpha = max(alpha, MIN_GGX_ALPHA);

    float3 directDiffuse = (float3)0.0;
    float3 directSpecular = (float3)0.0;
    float directSpecHitDistSum = 0.0;
    float directSpecHitLumSum = 0.0;
    const float4 sssData = framebufQ2Subsurface_Sampled.Load(int3(pix, 0));

    const int numNeeSamples = clamp((int)globalUniform.neeLightSamples, 1, 2);

    for (int s = 0; s < numNeeSamples; s++)
    {
        uint lightIndex = LIGHT_INDEX_NONE;
        uint lightSlot = 0u;
        float lightPdf = 0.0;

        if (useGlobalRestir)
        {
            q2SampleGlobalLightsRIS(seed, (uint)s, surf.position, surf.normal, surf.toViewerDir,
                                    phongExp, phongScale, phongWeight, lightIndex, lightPdf);
        }
        else
        {
            const uint saltBase = (uint)Q2_RNG_CELL_SELECT + (uint)s * 4u;
            const float3 rng = float3(
                rnd24(seed, saltBase),
                rnd24(seed, saltBase + 1u),
                rnd24(seed, saltBase + 2u));

            q2SampleClusterLights(cluster, surf.position, surf.normal, surf.toViewerDir,
                                  phongExp, phongScale, phongWeight, isGradient, rng,
                                  lightIndex, lightSlot, lightPdf);
        }

        if (lightIndex != LIGHT_INDEX_NONE && lightPdf > 0.0)
        {
            const float2 pointRnd = rnd16_2(seed, (uint)Q2_RNG_LIGHT_POINT + (uint)s * 2u);
            const float2 memberRnd = float2(
                rnd24(seed, (uint)Q2_RNG_LIGHT_MEMBER + (uint)s * 2u),
                rnd24(seed, (uint)Q2_RNG_LIGHT_MEMBER + (uint)s * 2u + 1u));
            float memberPdf = 1.0;
            LightSample light = sampleLightNee(lightSources[lightIndex], surf.position, pointRnd, memberRnd, memberPdf);

            const uint lightType = lightSources[lightIndex].lightType;
            if (lightType == LIGHT_TYPE_SPHERE ||
                lightType == LIGHT_TYPE_SPOT)
            {
                light.dw = min(light.dw, Q2_DIRECT_MAX_SPHERE_SOLID_ANGLE);
            }
            else if (lightType == LIGHT_TYPE_TRIANGLE ||
                     lightType == LIGHT_TYPE_TEXTURED_AREA ||
                     lightType == LIGHT_TYPE_DTAL_GROUP)
            {
                float lightArea = 1.0;
                if (lightType == LIGHT_TYPE_TEXTURED_AREA)
                {
                    lightArea = lightSources[lightIndex].data_7.w;
                }
                else if (lightType == LIGHT_TYPE_DTAL_GROUP)
                {
                    lightArea = lightSources[lightIndex].data_1.y;
                }
                else
                {
                    lightArea = length(float3(lightSources[lightIndex].data_0.w,
                                              lightSources[lightIndex].data_1.w,
                                              lightSources[lightIndex].data_2.w)) * 0.5;
                }
                const float dwCap = 0.5 * lerp(1.0, M_PI, saturate(lightArea * 2.0));
                if (light.dw > dwCap)
                {
                    const float excess = light.dw - dwCap;
                    light.dw = dwCap + excess / (1.0 + excess / dwCap);
                }
            }

            if (getLuminance(light.color) > 0.0)
            {
                bool lightTraced;
                const float3 vis = traceLightVisibility(surf, light, lightIndex, lightTraced);

                if (lightTraced)
                {
                    rayStatsAdd(RAY_STATS_CATEGORY_SHADOW_DIRECT, 1);
                }

                if (!useGlobalRestir &&
                    (lightSources[lightIndex].lightType == LIGHT_TYPE_TRIANGLE ||
                     lightSources[lightIndex].lightType == LIGHT_TYPE_TEXTURED_AREA ||
                     lightSources[lightIndex].lightType == LIGHT_TYPE_DTAL_GROUP))
                {
                    q2AccumulateLightStats(cluster, lightSlot, surf.normal, getLuminance(vis), (uint)s);
                }

                const float oneOverPdf = 1.0 / max(lightPdf * memberPdf, 1e-9);
                float3 d = (float3)0.0;

                if (isMirrorSurface)
                {
                    shadeDiffuse(surf, light, oneOverPdf, d);
                    directDiffuse += d * vis;
                }
                else
                {
                    float3 s;
                    shade(surf, light, oneOverPdf, d, s);
                    const float3 specContrib = s * vis;
                    directDiffuse += d * vis;
                    directSpecular += specContrib;
                    const float specLum = getLuminance(specContrib);
                    directSpecHitDistSum += min(length(light.position - surf.position), Q2_MAX_VIEW_DIR_HIT_DIST) * specLum;
                    directSpecHitLumSum += specLum;
                }
                if (!lightTraced)
                {
                    directDiffuse += shadeSubsurfaceBackLit(surf, light, oneOverPdf, sssData, lightIndex, false);
                }
            }
        }
    }
    directDiffuse *= (1.0 / (float)numNeeSamples);
    if (!isMirrorSurface)
    {
        directSpecular *= (1.0 / (float)numNeeSamples);
        directSpecHitDistSum *= (1.0 / (float)numNeeSamples);
        directSpecHitLumSum *= (1.0 / (float)numNeeSamples);
    }
    else if (dot(surf.normal, mirrorR) > 0.0 && dot(surf.normalGeom, mirrorR) > 0.0)
    {
        uint mirrorLightTotal = 0u;
        if (useGlobalRestir)
        {
            mirrorLightTotal = min(globalUniform.lightCount, 64u);
        }
        else if (cluster < uint(Q2_MAX_CLUSTERS))
        {
            mirrorLightTotal = min(q2GetClusterLightCount(cluster), 64u);
        }

        for (uint mi = 0u; mi < mirrorLightTotal; mi++)
        {
            const uint li = useGlobalRestir
                ? (uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) + mi)
                : q2GetClusterLight(cluster, mi);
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
                const float3 specContrib = getFresnelSchlick(ndotv, surf.specularColor) * boostChroma(spColor) * hitMask * specVis;
                directSpecular += specContrib;
                const float specLum = getLuminance(specContrib);
                directSpecHitDistSum += min(hitAlong, Q2_MAX_VIEW_DIR_HIT_DIST) * specLum;
                directSpecHitLumSum += specLum;
            }
        }
    }

    if (globalUniform.directionalLightExists != 0)
    {
        const DirectionalLight sun = decodeAsDirectionalLight(lightSources[LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET]);
        const float2 sunRnd = rnd16_2(seed, Q2_RNG_SUN_DISK) * 0.99;
        const LightSample sunLight = sampleDirectionalLight(sun, surf.position, sunRnd);

        bool sunTraced;
        const float3 sunVis = traceSunVisibility(surf, sunLight, sunTraced);

        if (sunTraced)
        {
            rayStatsAdd(RAY_STATS_CATEGORY_SHADOW_DIRECT, 1);
        }

        float3 d = (float3)0.0;
        float3 sunSpec = (float3)0.0;
        if (isMirrorSurface)
        {
            shadeDiffuse(surf, sunLight, 1.0, d);
            const float3 toSun = -sun.direction;
            const float cosAngle = dot(toSun, mirrorR);
            const float sunAngRad = max(0.01, sun.angularRadius);
            const float sinSunRad = sin(sunAngRad);
            const float sinAngle = sqrt(max(0.0, 1.0 - cosAngle * cosAngle));
            const float sunFeather = max(sinSunRad * 0.08, 2.5 * mirrorAlpha);
            const float sunMask = (cosAngle > 0.0 && dot(surf.normal, mirrorR) > 0.0 && dot(surf.normalGeom, mirrorR) > 0.0)
                ? (1.0 - smoothstep(max(sinSunRad - sunFeather, 0.0), sinSunRad + sunFeather, sinAngle))
                : 0.0;
            if (sunMask > 0.0)
            {
                LightSample mirrorSunLight = sunLight;
                mirrorSunLight.position = surf.position + mirrorR * MAX_RAY_LENGTH;
                bool mirrorSunTraced = false;
                const float3 mirrorSunVis = traceSunVisibility(surf, mirrorSunLight, mirrorSunTraced);
                if (mirrorSunTraced)
                {
                    rayStatsAdd(RAY_STATS_CATEGORY_SHADOW_DIRECT, 1);
                }
                const float3 sunRadiance = sun.color / (M_PI * sunAngRad * sunAngRad);
                sunSpec = getFresnelSchlick(ndotv, surf.specularColor) * boostChroma(sunRadiance) * sunMask * mirrorSunVis;
            }
        }
        else
        {
            float3 s;
            shade(surf, sunLight, 1.0, d, s);
            sunSpec = s * sunVis;
        }

        directDiffuse += d * sunVis;
        directSpecular += sunSpec;
        const float sunSpecLum = getLuminance(sunSpec);
        directSpecHitDistSum += Q2_MAX_VIEW_DIR_HIT_DIST * sunSpecLum;
        directSpecHitLumSum += sunSpecLum;
        if (!sunTraced && getLuminance(sunLight.color) > 0.0)
        {
            directDiffuse += shadeSubsurfaceBackLit(surf, sunLight, 1.0, sssData, LIGHT_INDEX_NONE, true);
        }
    }

    imageStoreUnfilteredDirect(pix, directDiffuse);
    const float3 demodDirectSpec = demodulateSpecular(directSpecular, surf.specularColor);
    const float3 safeDirectSpec = (globalUniform.antiFireflyEnabled != 0u)
        ? q2RegularizeDemodulatedSpecular(demodDirectSpec, surf.roughness)
        : min(max(demodDirectSpec, (float3)0.0), (float3)32768.0);
    imageStoreUnfilteredSpecular(pix, safeDirectSpec);
    const float directHitDist = directSpecHitLumSum > 1e-6
        ? clamp(directSpecHitDistSum / directSpecHitLumSum, 0.0, Q2_MAX_VIEW_DIR_HIT_DIST)
        : -1.0;
    framebufViewDirection[pix] = float4(-surf.toViewerDir, directHitDist);
}
