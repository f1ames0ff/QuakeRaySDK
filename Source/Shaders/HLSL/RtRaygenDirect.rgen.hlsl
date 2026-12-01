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

#include "ProjectedCaustics.hlsli"

#define DESC_SET_TLAS 0
#define DESC_SET_FRAMEBUFFERS 1
#define DESC_SET_GLOBAL_UNIFORM 2
#define DESC_SET_VERTEX_DATA 3
#define DESC_SET_TEXTURES 4
#define DESC_SET_RANDOM 5
#define DESC_SET_LIGHT_SOURCES 6
#define DESC_SET_RAY_STATS 11
#define DESC_SET_CLOUD_SHADOW 12
#define DESC_SET_CAUSTICS 13
#define LIGHT_SAMPLE_METHOD (LIGHT_SAMPLE_METHOD_DIRECT)
#include "RaygenCommon.hlsli"
#include "Caustics.hlsli"
#include "Q2Asvgf.hlsli"
#include "Q2LightLists.hlsli"
#include "GlobalLightSampling.hlsli"
#include "SubsurfaceTranslucency.hlsli"

#define Q2_RNG_CELL_SELECT 200
#define Q2_RNG_LIGHT_POINT 208
#define Q2_RNG_LIGHT_MEMBER 216
#define Q2_RNG_SUN_DISK 212

[[vk::binding(0, DESC_SET_CAUSTICS)]] StructuredBuffer<CausticsParams_BT> causticsParams;
[[vk::binding(1, DESC_SET_CAUSTICS)]] StructuredBuffer<CausticsPhoton> causticsPhotons;
[[vk::binding(2, DESC_SET_CAUSTICS)]] StructuredBuffer<CausticsPhoton> causticsReflPhotons;
[[vk::binding(3, DESC_SET_CAUSTICS)]] StructuredBuffer<uint> causticsIndices;
[[vk::binding(4, DESC_SET_CAUSTICS)]] StructuredBuffer<uint> causticsReflIndices;
[[vk::binding(5, DESC_SET_CAUSTICS)]] StructuredBuffer<uint> causticsMap;
[[vk::binding(6, DESC_SET_CAUSTICS)]] StructuredBuffer<uint> causticsMapDepth;
[[vk::binding(7, DESC_SET_CAUSTICS)]] StructuredBuffer<CausticsMapParams_BT> causticsMapParams;

// The receiver medium of the packed pixel, decoded from the normalized byte the primary G-buffer
// stores in MetallicRoughness.z (media / 3.0, contract of the RGBA8 metadata route).
uint loadReceiverMedia(const int2 pix)
{
    return (uint)round(framebufMetallicRoughness_Sampled.Load(int3(pix, 0)).z * 3.0);
}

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
    const float phongExp = q2RoughnessSquareToSpecPower(alpha);
    const float phongScale = min(100.0, 1.0 / (M_PI * max(alpha * alpha, 1e-4)));
    const float phongWeight = clamp(fresnelLum / max(fresnelLum + diffLum, 1e-4), 0.05, 0.92);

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

                float3 d, s;
                const float oneOverPdf = 1.0 / max(lightPdf * memberPdf, 1e-9);
                shade(surf, light, oneOverPdf, d, s);
                const float3 specContrib = s * vis;
                directDiffuse += d * vis;
                directSpecular += specContrib;
                const float specLum = getLuminance(specContrib);
                directSpecHitDistSum += min(length(light.position - surf.position), Q2_MAX_VIEW_DIR_HIT_DIST) * specLum;
                directSpecHitLumSum += specLum;
                if (!lightTraced)
                {
                    directDiffuse += shadeSubsurfaceBackLit(surf, light, oneOverPdf, sssData, lightIndex, false);
                }
            }
        }
    }
    directDiffuse  *= (1.0 / (float)numNeeSamples);
    directSpecular *= (1.0 / (float)numNeeSamples);
    directSpecHitDistSum *= (1.0 / (float)numNeeSamples);
    directSpecHitLumSum *= (1.0 / (float)numNeeSamples);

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

        float3 d, s;
        shade(surf, sunLight, 1.0, d, s);

        const uint receiverMedia = loadReceiverMedia(pix);
        const bool underwaterReceiver =
            receiverMedia == MEDIA_TYPE_WATER || receiverMedia == MEDIA_TYPE_ACID;

        const CausticsParams_BT caustics = causticsParams[0];
        const bool traceValid = (caustics.gridSize.z & CAUSTICS_FLAG_TRACE_VALID) != 0u &&
                                caustics.gridSize.y == CAUSTICS_DEBUG_OFF;

        const bool projectedCaustics = (caustics.gridSize.z & CAUSTICS_FLAG_PROJECTED) != 0u;
        const float causticsScale = caustics.gatherParams.w > 0.0 ? caustics.gatherParams.w : 0.03;
        const float causticsFlowTime = globalUniform.time * globalUniform.waterWaveSpeed;
        const float causticsRadius = max(caustics.sourceMinAndStep.w, 1.0);
        const bool nearCaustics =
            distance(surf.position, globalUniform.cameraPosition.xyz) <= causticsRadius;

        float3 sunSpec = (float3)0.0;
        if (underwaterReceiver && globalUniform.waterLightPath != 0u)
        {
            const float3 waterFactor = traceSunWaterFactor(surf, sunLight.position, receiverMedia);
            sunSpec = s * sunVis * waterFactor;
            directSpecular += sunSpec;

            if (projectedCaustics)
            {
                const float strength = saturate(caustics.sunDirection.w * 0.25);
                if (surf.normalGeom.z > 0.25)
                {
                    const float pattern = causticsProjectedFloor(surf.position, causticsScale, causticsFlowTime);
                    directDiffuse += d * waterFactor * (1.0 + strength * pattern);
                }
                else if (nearCaustics)
                {
                    const float pattern = causticsProjectedWall(surf.position, surf.normalGeom,
                                                                causticsScale, causticsFlowTime);
                    directDiffuse += d * waterFactor * (1.0 + strength * pattern * 0.35);
                }
                else
                {
                    directDiffuse += d * waterFactor;
                }
            }
            else
            {
                float3 causticIrradiance = (float3)0.0;
                float photonCount = 0.0;
                bool causticsValid = false;
                if (traceValid && receiverMedia == MEDIA_TYPE_WATER)
                {
                    if ((caustics.gridSize.z & CAUSTICS_FLAG_MAP) != 0u)
                    {
                        float mapIrradiance;
                        if (causticsSampleMap(surf.position, surf.normalGeom, causticsMapParams[0],
                                              causticsMap, causticsMapDepth, mapIrradiance))
                        {
                            causticIrradiance = caustics.sunColor.rgb * min(mapIrradiance, 4.0);
                            causticsValid = true;
                        }
                    }
                    else
                    {
                        causticsValid = gatherCausticsPhotons(surf.position, surf.normalGeom, caustics,
                                                              causticsPhotons, causticsIndices,
                                                              causticIrradiance, photonCount);
                    }
                }

                if (causticsValid)
                {
                    directDiffuse += boostChroma(causticIrradiance) * (1.0 / M_PI) * caustics.sunDirection.w;
                }
                else
                {
                    directDiffuse += d * sunVis * waterFactor;
                }
            }
        }
        else
        {
            directDiffuse += d * sunVis;
            sunSpec = s * sunVis;
            directSpecular += sunSpec;

            if (!underwaterReceiver && projectedCaustics && nearCaustics &&
                (caustics.gridSize.z & CAUSTICS_FLAG_REFL_VALID) != 0u)
            {
                const float wallPattern = causticsProjectedWall(surf.position, surf.normalGeom,
                                                                causticsScale, causticsFlowTime);
                directDiffuse += caustics.sunColor.rgb * wallPattern * 0.02 *
                                 saturate(caustics.sunDirection.w);
            }
            else if (!underwaterReceiver && traceValid &&
                     (caustics.gridSize.z & CAUSTICS_FLAG_REFL_VALID) != 0u)
            {
                float3 reflectedIrradiance = (float3)0.0;
                float photonCount = 0.0;
                if (gatherCausticsPhotons(surf.position, surf.normalGeom, caustics,
                                          causticsReflPhotons, causticsReflIndices, reflectedIrradiance, photonCount))
                {
                    directDiffuse += boostChroma(reflectedIrradiance) * (1.0 / M_PI) *
                                     caustics.sunDirection.w;
                }
            }
        }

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
