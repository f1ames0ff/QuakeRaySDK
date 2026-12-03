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
#define Q2_RNG_CELL_SELECT 200
#define Q2_RNG_LIGHT_POINT 208
#define Q2_RNG_LIGHT_MEMBER 216
#define Q2_RNG_SUN_DISK 212

#include "RaygenCommon.hlsli"
#include "Q2Asvgf.hlsli"
#include "Q2LightLists.hlsli"
#include "GlobalLightSampling.hlsli"
#include "RestirSampling.hlsli"
#include "SubsurfaceTranslucency.hlsli"

float traceScreenContactShadow(
    const int2 cbPix,
    const uint instCustomIndex,
    const float3 lightDir,
    const float lightDist)
{
    if (globalUniform.ssdoParams.x <= 0.5 ||
        (instCustomIndex & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u)
    {
        return 1.0;
    }

    const float depthCurr = framebufQ2ViewDepth_Sampled.Load(int3(cbPix, 0)).r;
    const float throughputA = framebufThroughput_Sampled.Load(int3(cbPix, 0)).a;
    if (!(depthCurr > 0.0 && depthCurr <= globalUniform.rayLength) || throughputA > 0.5)
    {
        return 1.0;
    }

    const float3 currGeoNorm = texelFetchNormalGeometry(cbPix);
    if (dot(currGeoNorm, lightDir) <= 0.02)
    {
        return 1.0;
    }

    const int2 originRegPix = getRegularPixFromCheckerboardPix(cbPix);
    const float3 camPos = globalUniform.cameraPosition.xyz;
    const float3 primaryRayDir = safeNormalize(getRayDir(getPixelUVWithJitter(originRegPix)));
    const float3 toCam = -primaryRayDir;
    const float3 pomOrigin = camPos + primaryRayDir * depthCurr;

    const float maxContactLen = clamp(globalUniform.ssdoParams.z * 0.30, 0.03, 0.16);
    const float marchLen = min(maxContactLen, lightDist * 0.85);
    if (marchLen <= 0.004)
    {
        return 1.0;
    }

    const float pixelAngle = max(globalUniform.cameraRayConeSpreadAngle, 5e-4);
    const float cosView = max(abs(dot(currGeoNorm, toCam)), 0.12);
    const float maxThickness = max(marchLen * 0.85, 0.035);
    const float occStrength = saturate(globalUniform.ssdoParams.y * 0.75);

    float contactVis = 1.0;
    [unroll]
    for (int step = 0; step < 5; step++)
    {
        const float tNorm = (float(step) + 0.5) / 5.0;
        const float3 samplePos = pomOrigin + lightDir * (marchLen * tNorm);
        const float4 sampleView = mul(globalUniform.view, float4(samplePos, 1.0));
        if (sampleView.z >= -1e-4)
        {
            break;
        }

        const float sampleDepth = length(sampleView.xyz);
        const float4 clip = mul(globalUniform.projection, sampleView);
        if (abs(clip.w) <= 1e-4)
        {
            break;
        }

        const float2 uv = (clip.xy / clip.w) * 0.5 + 0.5;
        if (any(uv <= 0.0) || any(uv >= 1.0))
        {
            break;
        }

        const int2 tapReg = int2(floor(
            uv * float2(float(globalUniform.renderWidth), float(globalUniform.renderHeight)) -
            float2(globalUniform.jitterX, globalUniform.jitterY)));
        if (tapReg.x < 0 || tapReg.y < 0 ||
            tapReg.x >= int(globalUniform.renderWidth) || tapReg.y >= int(globalUniform.renderHeight))
        {
            break;
        }
        if (all(tapReg == originRegPix))
        {
            continue;
        }

        const int2 tapCb = getCheckerboardPix(tapReg);
        const float sceneDepth = framebufQ2ViewDepth_Sampled.Load(int3(tapCb, 0)).r;
        if (!(sceneDepth > 0.0 && sceneDepth <= globalUniform.rayLength) ||
            framebufIsSky_Sampled.Load(int3(tapCb, 0)).r != 0u ||
            framebufThroughput_Sampled.Load(int3(tapCb, 0)).a > 0.5)
        {
            continue;
        }

        const float depthBias = 0.0015 + sampleDepth * pixelAngle * (1.15 / cosView);
        const float depthDiff = sampleDepth - sceneDepth;
        if (depthDiff > depthBias && depthDiff < maxThickness)
        {
            const float stepOcc =
                saturate((depthDiff - depthBias) / max(0.005, depthBias * 0.5)) *
                saturate(1.0 - tNorm * 0.30);
            contactVis = min(contactVis, 1.0 - stepOcc * occStrength);
        }
    }

    return contactVis;
}

[shader("raygeneration")]
void main()
{
    const int2 pix = (int2)DispatchRaysIndex().xy;

    const uint seed = framebufQ2RngSeed_Sampled.Load(int3(pix, 0)).r;

    const bool useRestir = globalUniform.restirParams.x != 0u;

    Surface surf = fetchGbufferSurface(pix);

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

    const bool isGradient = q2GetIsGradient(pix);
    if (isGradient)
    {
        const int2 gradResolution = int2(int(globalUniform.renderWidth), int(globalUniform.renderHeight));
        if (q2InGradBounds(pix, gradResolution.x, gradResolution.y))
        {
            const uint gradWord = framebufQ2GradSmplPos_Sampled.Load(int3(pix / Q2_GRAD_DWN, 0)).r;
            if ((gradWord & (1u << 31)) != 0u)
            {
                const int2 prevCheckerPix = clamp(
                    int2(int((gradWord >> 6u) & 0xFFFu), int((gradWord >> 18u) & 0xFFFu)),
                    int2(0, 0), gradResolution - int2(1, 1));
                surf.normalGeom = texelFetchNormalGeometry_Prev(prevCheckerPix);
            }
        }
    }

    const uint cluster = framebufQ2Cluster_Sampled.Load(int3(pix, 0)).r;
    const int  gridCell = q2GetLightGridCell(surf.position);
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

    const int numNeeSamples = useRestir ? 1 : clamp((int)globalUniform.neeLightSamples, 1, 2);

    for (int s = 0; s < numNeeSamples; s++)
    {
        uint lightIndex = LIGHT_INDEX_NONE;
        uint lightSlot = 0u;
        float lightPdf = 0.0;
        bool sampledFromGrid = false;
        bool gradientStoreEmpty = false;
        ShRestirReservoir chosenReservoir = (ShRestirReservoir)0;
        chosenReservoir.lightIndex = uint(LIGHT_INDEX_NONE);

        if (useRestir)
        {
            float reservoirWeight = 0.0;
            if (isGradient)
            {
                const uint replayStatus = q2ReplayGradientRestir(
                    pix, gridCell, surf, phongExp, phongScale, phongWeight,
                    chosenReservoir, reservoirWeight);

                if (replayStatus == Q2_RESTIR_REPLAY_FALLBACK)
                {
                    const int2 regularPix = getRegularPixFromCheckerboardPix(pix);
                    q2SampleRestirLights(seed, pix, regularPix, surf, cluster, gridCell,
                                         phongExp, phongScale, phongWeight,
                                         chosenReservoir, reservoirWeight);
                    gradientStoreEmpty = true;
                }
                else if ((surf.instCustomIndex & uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC)) != 0u)
                {
                    // Dynamic surface position/normal is restored to frame t in CmQ2GradientImg;
                    // do not store a frame t-1 dynamic reservoir into frame t's slot.
                    gradientStoreEmpty = true;
                }
            }
            else
            {
                const int2 regularPix = getRegularPixFromCheckerboardPix(pix);
                q2SampleRestirLights(seed, pix, regularPix, surf, cluster, gridCell,
                                     phongExp, phongScale, phongWeight,
                                     chosenReservoir, reservoirWeight);
            }

            if (chosenReservoir.lightIndex != uint(LIGHT_INDEX_NONE) && reservoirWeight > 0.0)
            {
                lightIndex = chosenReservoir.lightIndex;
                lightPdf = 1.0 / reservoirWeight;
                sampledFromGrid = true;
            }
        }
        else
        {
            const uint saltBase = (uint)Q2_RNG_CELL_SELECT + (uint)s * 4u;
            const float3 rng = float3(
                rnd24(seed, saltBase),
                rnd24(seed, saltBase + 1u),
                rnd24(seed, saltBase + 2u));

            // Fall back to cluster lists ONLY when outside the grid or the cell is genuinely
            // empty; never fall back when a populated grid cell's stratum yields zero mass.
            const bool useGridCell = q2IsLightGridCellPopulated(gridCell);
            if (useGridCell)
            {
                float lightMass = 0.0;
                q2SampleGridLights(gridCell, surf.position, surf.normal, surf.toViewerDir,
                                   phongExp, phongScale, phongWeight, rng,
                                   lightIndex, lightSlot, lightPdf, lightMass);
                sampledFromGrid = true;
            }
            else
            {
                q2SampleClusterLights(cluster, surf.position, surf.normal, surf.toViewerDir,
                                      phongExp, phongScale, phongWeight, isGradient, rng,
                                      lightIndex, lightSlot, lightPdf);
            }
        }

        if (lightIndex != LIGHT_INDEX_NONE && lightPdf > 0.0)
        {
            float memberPdf = 1.0;
            const float2 pointRnd = rnd16_2(seed, (uint)Q2_RNG_LIGHT_POINT + (uint)s * 2u);
            const float2 memberRnd = float2(
                rnd24(seed, (uint)Q2_RNG_LIGHT_MEMBER + (uint)s * 2u),
                rnd24(seed, (uint)Q2_RNG_LIGHT_MEMBER + (uint)s * 2u + 1u));
            LightSample light = sampleLightNee(lightSources[lightIndex], surf.position, pointRnd, memberRnd, memberPdf);
            q2ApplyDirectLightSolidAngleCap(lightIndex, light);

            if (getLuminance(light.color) > 0.0)
            {
                bool lightTraced = false;
                const float3 vis = traceLightVisibility(surf, light, lightIndex, lightTraced);

                if (lightTraced)
                {
                    rayStatsAdd(RAY_STATS_CATEGORY_SHADOW_DIRECT, 1);
                }

                if (useRestir && (!lightTraced || !(getLuminance(vis) > 0.0)))
                {
                    const uint occludedLight = (lightIndex < 4096u) ? lightIndex : 0xFFFFu;
                    const uint packedReplayW = (occludedLight < 4096u && lightPdf > 1e-6)
                        ? (f32tof16(clamp(1.0 / lightPdf, 0.0, 65000.0)) & 0xFFFFu)
                        : 0u;
                    chosenReservoir.lightIndex = occludedLight | (packedReplayW << 16u);
                    chosenReservoir.weightSum = 0.0;
                    chosenReservoir.selectedTarget = 0.0;
                }

                if (!useRestir && !sampledFromGrid &&
                    (lightSources[lightIndex].lightType == LIGHT_TYPE_TRIANGLE ||
                     lightSources[lightIndex].lightType == LIGHT_TYPE_TEXTURED_AREA ||
                     lightSources[lightIndex].lightType == LIGHT_TYPE_DTAL_GROUP))
                {
                    q2AccumulateLightStats(cluster, lightSlot, surf.normal, getLuminance(vis), (uint)s);
                }

                const float3 toLightVec = light.position - surf.position;
                const float lightDist = length(toLightVec);
                const float contactVis = (getLuminance(vis) > 0.0 && lightDist > 1e-4)
                    ? traceScreenContactShadow(pix, surf.instCustomIndex, toLightVec / lightDist, lightDist)
                    : 1.0;
                float3 d, s;
                const float oneOverPdf = 1.0 / max(lightPdf * memberPdf, 1e-9);
                shade(surf, light, oneOverPdf, d, s);
                const float3 specContrib = s * vis;
                directDiffuse += d * (vis * contactVis);
                directSpecular += specContrib;
                const float specLum = getLuminance(specContrib);
                directSpecHitDistSum += min(length(light.position - surf.position), Q2_MAX_VIEW_DIR_HIT_DIST) * specLum;
                directSpecHitLumSum += specLum;
                if (!lightTraced)
                {
                    directDiffuse += shadeSubsurfaceBackLit(surf, light, oneOverPdf, sssData, lightIndex, false);
                }
            }
            else if (useRestir)
            {
                chosenReservoir.lightIndex = uint(LIGHT_INDEX_NONE);
                chosenReservoir.weightSum = 0.0;
                chosenReservoir.selectedTarget = 0.0;
            }
        }

        if (useRestir)
        {
            if (gradientStoreEmpty)
            {
                q2RestirStoreEmpty(pix);
            }
            else
            {
                if (isGradient)
                {
                    q2RestirClampSamples(chosenReservoir, 16u);
                }
                q2RestirStore(pix, chosenReservoir);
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

        if (getLuminance(sunLight.color) > 0.0)
        {
            bool sunTraced;
            const float3 sunVis = traceSunVisibility(surf, sunLight, sunTraced);

            if (sunTraced)
            {
                rayStatsAdd(RAY_STATS_CATEGORY_SHADOW_DIRECT, 1);
            }

            float3 d, s;
            shade(surf, sunLight, 1.0, d, s);
            const float3 toSunDir = safeNormalize(sunLight.position - surf.position);
            const float sunContactVis = (getLuminance(sunVis) > 0.0)
                ? traceScreenContactShadow(pix, surf.instCustomIndex, toSunDir, globalUniform.rayLength)
                : 1.0;
            const float3 sunSpec = s * sunVis;
            directDiffuse += d * (sunVis * sunContactVis);
            directSpecular += sunSpec;
            const float sunSpecLum = getLuminance(sunSpec);
            directSpecHitDistSum += Q2_MAX_VIEW_DIR_HIT_DIST * sunSpecLum;
            directSpecHitLumSum += sunSpecLum;
            if (!sunTraced)
            {
                directDiffuse += shadeSubsurfaceBackLit(surf, sunLight, 1.0, sssData, LIGHT_INDEX_NONE, true);
            }
        }
    }

    const float3 safeDirectDiffuse = all(isfinite(directDiffuse))
        ? min(max(directDiffuse, (float3)0.0), (float3)32768.0)
        : (float3)0.0;
    imageStoreUnfilteredDirect(pix, safeDirectDiffuse);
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
