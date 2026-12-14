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

struct CmSkyCloudsParams_BT
{
    float4 faceBasis[18];
    float4 sunDirection;
    float4 skyColor;
    float4 skyParams;
    float4 cloudColor;
    float4 cloudParams;
    float4 sunDiscColor;
    float4 sunTint;
    float4 moonDirection;
    float4 moonParams;
    float4 atmosphereParams;
    float4 starParams;
    float4 cloudLayer;
    float4 cloudAnchor;
    float4 cloudShape;
    float4 cloudMarch;
    float4 cloudShadowPlacement;
};

[[vk::binding(3, 0), vk::image_format("rgba16f")]] RWTexture2DArray<float4> cloudCubemapOut;
[[vk::binding(5, 0)]] Texture3D<float> cloudShadowMap;
[[vk::binding(6, 0)]] SamplerState cloudShadowMap_Sampler;
[[vk::binding(7, 0)]] Texture3D<float4> cloudShapeNoiseTex;
[[vk::binding(8, 0)]] Texture3D<float4> cloudDetailNoiseTex;
[[vk::binding(9, 0)]] SamplerState cloudNoiseSampler;
[[vk::binding(10, 0)]] Texture2D<float4> cloudWeatherTex;
[[vk::binding(1, 0)]] ConstantBuffer<CmSkyCloudsParams_BT> params;

#include "CloudLayer.hlsli"
#include "CloudShadowMap.hlsli"
#include "AtmosphereCommon.hlsli"

static const float CLOUD_STEP_GROWTH = 1.022;

float henyeyGreenstein(float mu, float g)
{
    float g2 = g * g;
    float d = max(1.0 + g2 - 2.0 * g * mu, 1.0e-4);
    return (1.0 - g2) / (d * sqrt(d));
}

float evalCloudDirectScattering(float lightTau, float mu, float phaseG, float silverLining, float localDensity, float h)
{
    float silverG = min(phaseG + 0.16, 0.90);
    float phase0 = 0.48 * henyeyGreenstein(mu, phaseG * 0.55) +
                   0.32 * henyeyGreenstein(mu, -phaseG * 0.35) +
                   0.20 * silverLining * henyeyGreenstein(mu, silverG);

    float powder = 1.0 - exp(-lightTau * 2.4);
    float densityCrease = 1.0 - exp(-localDensity * 3.8);
    float powderWeight = smoothstep(0.55, -0.50, mu);
    float powderTerm = lerp(1.0, 0.24 + 0.76 * max(powder, densityCrease * 0.48), powderWeight);

    float corona = pow(saturate(mu), 10.0) * exp(-lightTau * 0.65) * (1.0 - exp(-lightTau * 4.0)) *
                   (0.95 * silverLining);

    float heightScat = lerp(0.48, 1.08, smoothstep(0.0, 0.55, h));
    float sum = exp(-lightTau) * phase0 * powderTerm + corona;

    float a = 0.44 * heightScat;
    float b = 0.48;
    float c = 0.50;
    for (int order = 1; order <= 3; order++)
    {
        float gOrd = phaseG * c;
        float pOrd = lerp(henyeyGreenstein(mu, gOrd), henyeyGreenstein(mu, -gOrd * 0.35), 0.5);
        sum += a * pOrd * exp(-lightTau * b) * lerp(1.0, 0.55 + 0.45 * powder, powderWeight * 0.65);
        a *= 0.44;
        b *= 0.48;
        c *= 0.50;
    }

    return sum;
}

float cloudDetailShadowBump(CloudLayer layer, float3 pLocal, float3 lightDir, float localDist)
{
    float3 qLocal = pLocal + lightDir * localDist;
    float qH, qAlt;
    cloudShellHeightAndAlt(layer, qLocal, qH, qAlt);
    if (qH <= 0.0 || qH >= 1.0)
    {
        return 0.0;
    }
    float3 qSample = float3(qLocal.x + params.cloudAnchor.x, qLocal.y + params.cloudAnchor.y, qAlt);
    float qD = cloudDensity3D(layer, qSample, qH, true,
                              cloudShapeNoiseTex, cloudDetailNoiseTex, cloudWeatherTex, cloudNoiseSampler);
    return cloudOpticalDepth(layer, qD * localDist);
}

float cloudSunTauFromMap(CloudLayer layer, float3 pWorld, float h, float3 sunDir, out float blend)
{
    const float4 placement = params.cloudShadowPlacement;
    const float3 worldPos = float3(pWorld.xy, params.cloudAnchor.z + pWorld.z);
    const float height = clamp(h, 0.0, 1.0);

    return cloudShadowTau(cloudShadowMap, cloudShadowMap_Sampler, worldPos, sunDir, placement, height, blend);
}

float cloudLightTauExp(CloudLayer layer, float3 pLocal, float3 lightDir)
{
    if (lightDir.z <= -0.04)
    {
        return 0.0;
    }

    static const float OFFSETS[6] = { 0.03, 0.08, 0.16, 0.29, 0.49, 0.80 };
    static const float WEIGHTS[6] = { 0.05, 0.09, 0.14, 0.19, 0.24, 0.29 };

    float startH, startAlt;
    cloudShellHeightAndAlt(layer, pLocal, startH, startAlt);
    float maxDist = lightDir.z > 0.03
        ? min((layer.altitude + layer.thickness - startAlt) / lightDir.z, layer.thickness * 2.5)
        : layer.thickness * 2.5;
    maxDist = max(maxDist, 0.0);

    float col = 0.0;
    [unroll]
    for (int i = 0; i < 6; i++)
    {
        float3 qLocal = pLocal + lightDir * (OFFSETS[i] * maxDist);
        float qH, qAlt;
        cloudShellHeightAndAlt(layer, qLocal, qH, qAlt);
        if (qH <= 0.0 || qH >= 1.0)
        {
            continue;
        }
        float3 qSample = float3(qLocal.x + params.cloudAnchor.x, qLocal.y + params.cloudAnchor.y, qAlt);
        float d = cloudDensity3D(layer, qSample, qH, false,
                                 cloudShapeNoiseTex, cloudDetailNoiseTex, cloudWeatherTex, cloudNoiseSampler);
        col += d * (WEIGHTS[i] * maxDist);
    }

    return cloudOpticalDepth(layer, col);
}

groupshared float3 gs_zenithAmbient;
groupshared float3 gs_horizSunward;
groupshared float3 gs_horizAway;
groupshared float3 gs_sunTransBot;
groupshared float3 gs_sunTransMid;
groupshared float3 gs_sunTransTop;
groupshared float3 gs_moonTransMid;

[numthreads(16, 16, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID, uint groupIndex : SV_GroupIndex)
{
    const int3 ipos = (int3)dispatchThreadID;

    uint sizeX, sizeY, elements;
    cloudCubemapOut.GetDimensions(sizeX, sizeY, elements);
    const int2 size = int2(sizeX, sizeY);

    float opacity  = clamp(params.skyParams.y, 0.0, 1.0);
    bool  aaaMode  = params.skyColor.w > 0.5;
    float sunLight = params.sunDirection.w;

    CloudLayer layer;
    layer.altitude  = max(params.cloudLayer.x, 0.025);
    layer.thickness = max(params.cloudLayer.y, 0.025);
    layer.coverage  = clamp(params.cloudParams.x, 0.0, 1.0);
    layer.density   = max(params.cloudParams.y, 0.0);
    layer.detail    = clamp(params.cloudMarch.z, 0.0, 1.0);
    layer.speed     = params.cloudParams.z;
    layer.time      = params.cloudColor.w;
    cloudApplyShapeParams(layer, params.cloudShape);
    cloudPrepareLayer(layer);

    float3 sunDir = dot(params.sunDirection.xyz, params.sunDirection.xyz) > 1.0e-8
        ? normalize(params.sunDirection.xyz)
        : float3(0.0, 0.0, 1.0);
    float3 moonDir = dot(params.moonDirection.xyz, params.moonDirection.xyz) > 1.0e-8
        ? normalize(params.moonDirection.xyz)
        : -sunDir;

    AtmosphereConfig atmo = makeAtmosphereConfig(params.skyColor.rgb, params.atmosphereParams.xyz);
    float moonPhaseScale = params.moonParams.w >= 0.0
        ? lerp(0.18, 1.0, clamp(params.moonParams.w, 0.0, 1.0))
        : lerp(0.18, 1.0, clamp(0.5 + 0.5 * dot(-sunDir, moonDir), 0.0, 1.0));
    float3 moonBase = max(params.moonParams.xyz, (float3)0.0) * moonPhaseScale;
    bool moonActive = aaaMode && params.moonDirection.w > 0.0 &&
                      atmoHorizonMask(layer.altitude + layer.thickness, moonDir) > 0.0 &&
                      max(moonBase.r, max(moonBase.g, moonBase.b)) > 1.0e-5;
    bool sunActive = sunLight > 0.5 &&
                     (!aaaMode || atmoHorizonMask(layer.altitude + layer.thickness, sunDir) > 0.0);

    // Compute per-workgroup ambient & 3-altitude light transmittance before the bounds early-out
    // so every lane in partial edge groups reaches GroupMemoryBarrierWithGroupSync cleanly.
    if (groupIndex == 0u)
    {
        if (aaaMode)
        {
            float3 sunTintRaw = max(params.sunTint.xyz, (float3)0.0) * max(params.sunTint.w, 0.0);
            evalCloudSkyAmbient(sunDir, sunActive ? 1.0 : 0.0, sunTintRaw,
                                moonDir, moonActive ? 1.0 : 0.0, moonBase,
                                atmo, gs_zenithAmbient, gs_horizSunward, gs_horizAway);
            float skyScale = max(params.cloudLayer.w, 0.0);
            gs_zenithAmbient *= skyScale;
            gs_horizSunward *= skyScale;
            gs_horizAway *= skyScale;

            gs_sunTransBot = sunActive ? evalSunTransmittanceAtAltitude(layer.altitude, sunDir, atmo) : (float3)0.0;
            gs_sunTransMid = sunActive ? evalSunTransmittanceAtAltitude(layer.altitude + 0.5 * layer.thickness, sunDir, atmo) : (float3)0.0;
            gs_sunTransTop = sunActive ? evalSunTransmittanceAtAltitude(layer.altitude + layer.thickness, sunDir, atmo) : (float3)0.0;
            gs_moonTransMid = moonActive ? evalSunTransmittanceAtAltitude(layer.altitude + 0.5 * layer.thickness, moonDir, atmo) : (float3)0.0;
        }
        else
        {
            gs_zenithAmbient = (float3)0.0;
            gs_horizSunward = (float3)0.0;
            gs_horizAway = (float3)0.0;
            gs_sunTransBot = (float3)1.0;
            gs_sunTransMid = (float3)1.0;
            gs_sunTransTop = (float3)1.0;
            gs_moonTransMid = (float3)1.0;
        }
    }
    GroupMemoryBarrierWithGroupSync();

    const int face = ipos.z + (int)(params.cloudMarch.y + 0.5);
    if (ipos.x >= size.x || ipos.y >= size.y || face >= 6)
    {
        return;
    }

    float3 right   = params.faceBasis[face * 3 + 0].xyz;
    float3 up      = params.faceBasis[face * 3 + 1].xyz;
    float3 forward = params.faceBasis[face * 3 + 2].xyz;

    float2 ndc = ((float2)ipos.xy + 0.5) / (float2)size * 2.0 - 1.0;
    float3 dir = normalize(ndc.x * right + (-ndc.y) * up + forward);

    int viewSteps = clamp((int)(params.cloudMarch.x + 0.5), 8, 256);
    float phaseG  = clamp(params.cloudMarch.w, 0.0, 0.95);

    float3 albedo = max(params.cloudColor.xyz, float3(0.0, 0.0, 0.0));

    float3 zenithAmbient = gs_zenithAmbient;
    float3 horizSunward = gs_horizSunward;
    float3 horizAway = gs_horizAway;

    float3 legacySunColor = params.sunDiscColor.xyz * max(params.cloudLayer.z, 0.0) * (sunLight > 0.5 ? sunLight : 0.0);
    float3 legacySkyLight = max(params.skyColor.xyz, float3(0.0, 0.0, 0.0)) * max(params.cloudLayer.w, 0.0);
    float dawnDirectFade = smoothstep(-0.062, 0.055, sunDir.z);
    float3 aaaSunBase = max(params.sunTint.xyz, (float3)0.0) * max(params.sunTint.w, 0.0) * max(params.cloudLayer.z, 0.0) * (2.6 * dawnDirectFade);

    float3 inscatter = float3(0.0, 0.0, 0.0);
    float transmittance = 1.0;

    bool lit = aaaMode
        ? (sunActive || moonActive || atmo.scatterGain > 0.0)
        : (legacySunColor.r + legacySunColor.g + legacySunColor.b > 0.0 ||
           legacySkyLight.r + legacySkyLight.g + legacySkyLight.b > 0.0);

    const float horizonFade = smoothstep(1.5e-3, 0.035, dir.z);
    const float effectiveOpacity = opacity * horizonFade;

    if (dir.z > 1.5e-3 && effectiveOpacity > 0.0 && params.cloudParams.w > 0.5 &&
        layer.coverage > 1.0e-3 && layer.density > 0.0)
    {
        float tIn;
        float tOut;
        cloudShellInterval(layer, dir, tIn, tOut);

        int fineSteps = clamp(viewSteps * 2, 32, 160);
        float span = (pow(CLOUD_STEP_GROWTH, (float)fineSteps) - 1.0) / (CLOUD_STEP_GROWTH - 1.0);
        float dt = (tOut - tIn) / span;

        float rayOffset = cloudBayer2x2(ipos.xy);
        float t = tIn;
        float step = dt;

        float muSun = dot(dir, sunDir);
        float muMoon = dot(dir, moonDir);

        float tWeighted = 0.0;
        float weightSum = 0.0;
        bool coarseMode = true;
        float prevStep = 0.0;
        int emptyStreak = 0;

        for (int i = 0, iterGuard = 0; i < fineSteps && t < tOut && iterGuard < fineSteps + 24; ++iterGuard)
        {
            float nextStep = step * CLOUD_STEP_GROWTH;
            float marchStep = coarseMode ? (step + nextStep) : step;
            int stepInc = coarseMode ? 2 : 1;
            float nextAfter = coarseMode ? (nextStep * CLOUD_STEP_GROWTH) : nextStep;

            float ts = min(t + marchStep * rayOffset, tOut);
            float3 pLocal = dir * ts;
            float h;
            float sampleAlt;
            cloudShellHeightAndAlt(layer, pLocal, h, sampleAlt);
            float3 pSample = float3(pLocal.x + params.cloudAnchor.x,
                                    pLocal.y + params.cloudAnchor.y,
                                    sampleAlt);

            float localCov = 0.0;
            float localType = layer.cloudType;
            float2 curl = (float2)0.0;
            if (h > 0.0 && h < 1.0)
            {
                cloudSampleWeather(layer, pSample.xy, cloudWeatherTex, cloudNoiseSampler,
                                   localCov, localType, curl);
            }

            if (localCov <= 1.0e-4)
            {
                ++emptyStreak;
                if (!coarseMode && emptyStreak >= 4)
                {
                    coarseMode = true;
                }
                prevStep = marchStep;
                t += marchStep;
                step = nextAfter;
                i += stepInc;
                continue;
            }

            float baseD = 0.0;
            cloudDensityCoarseParts3D(layer, pSample, h, cloudShapeNoiseTex, cloudWeatherTex, cloudNoiseSampler,
                                      baseD, localType, curl);
            if (baseD <= 1.0e-3)
            {
                ++emptyStreak;
                if (!coarseMode && emptyStreak >= 4)
                {
                    coarseMode = true;
                }
                prevStep = marchStep;
                t += marchStep;
                step = nextAfter;
                i += stepInc;
                continue;
            }

            if (coarseMode)
            {
                coarseMode = false;
                emptyStreak = 0;
                if (prevStep > 0.0)
                {
                    float backStep = max(dt, step / CLOUD_STEP_GROWTH);
                    t = max(tIn, t - backStep);
                    step = backStep;
                    i = max(0, i - 1);
                    prevStep = 0.0;
                }
                continue;
            }

            CloudLayer sampleLayer = layer;
            sampleLayer.detail = layer.detail * lerp(0.18, 1.0, exp(-ts / (layer.refScale * 10.0)));
            float density = cloudApplyDetail3D(sampleLayer, pSample, h, baseD, curl, cloudDetailNoiseTex, cloudNoiseSampler);
            if (density <= 1.0e-3)
            {
                ++emptyStreak;
                if (emptyStreak >= 4)
                {
                    coarseMode = true;
                }
            }
            else
            {
                emptyStreak = 0;
                float sigma = cloudViewOpticalDepth(layer, density);
                float3 light = (float3)0.0;

                if (lit)
                {
                    if (sunActive)
                    {
                        float blend = 0.0;
                        float3 pWorld = float3(pSample.xy, pLocal.z);
                        float mapTau = (params.cloudShadowPlacement.x > 0.5 && sunDir.z > 0.01)
                            ? cloudSunTauFromMap(layer, pWorld, h, sunDir, blend)
                            : -1.0;
                        float marchTau = -1.0;
                        if (blend < 1.0)
                        {
                            marchTau = cloudLightTauExp(layer, pLocal, sunDir);
                        }
                        float sunTau = (marchTau >= 0.0 && blend > 0.0 && mapTau >= 0.0)
                            ? lerp(marchTau, mapTau, blend)
                            : (blend >= 1.0 && mapTau >= 0.0 ? mapTau : marchTau);

                        if (layer.detail > 0.02 && density > 0.02 && transmittance > 0.05)
                        {
                            float localDist = min(layer.thickness * 0.04, layer.refScale * 0.04);
                            float localTau = cloudDetailShadowBump(sampleLayer, pLocal, sunDir, localDist);
                            sunTau += localTau * (0.45 * saturate(layer.detail * 1.6));
                        }

                        float hClamped = clamp(h, 0.0, 1.0);
                        float3 sunTransAtH = hClamped < 0.5
                            ? lerp(gs_sunTransBot, gs_sunTransMid, hClamped * 2.0)
                            : lerp(gs_sunTransMid, gs_sunTransTop, (hClamped - 0.5) * 2.0);
                        float3 sunColorHere = aaaMode ? aaaSunBase * sunTransAtH : legacySunColor;

                        light += sunColorHere * evalCloudDirectScattering(sunTau, muSun, phaseG, layer.silverLining, density, h);
                    }

                    float moonFade = sunActive ? smoothstep(0.04, -0.06, sunDir.z) : 1.0;
                    if (aaaMode && moonActive && moonFade > 1.0e-4)
                    {
                        float moonTau = cloudLightTauExp(layer, pLocal, moonDir);
                        if (layer.detail > 0.02 && density > 0.02 && transmittance > 0.05)
                        {
                            float localDist = min(layer.thickness * 0.04, layer.refScale * 0.04);
                            float localMoonTau = cloudDetailShadowBump(sampleLayer, pLocal, moonDir, localDist);
                            moonTau += localMoonTau * (0.45 * saturate(layer.detail * 1.6));
                        }
                        float3 moonColorHere = moonBase * gs_moonTransMid * (0.032 * moonFade);
                        light += moonColorHere * evalCloudDirectScattering(moonTau, muMoon, phaseG, layer.silverLining, density, h);
                    }

                    float topVis = lerp(0.14, 0.90, smoothstep(0.0, 0.85, h)) *
                                   exp(-baseD * layer.density * 1.15 * (1.0 - h));
                    float botBounce = lerp(0.26, 0.03, smoothstep(0.0, 0.65, h)) *
                                      exp(-baseD * layer.density * 0.55 * h);

                    if (aaaMode)
                    {
                        float align = sunActive ? muSun : muMoon;
                        float3 localHoriz = lerp(horizAway, horizSunward, smoothstep(-0.65, 0.70, align));
                        float3 skyFill = lerp(localHoriz * 0.36 + zenithAmbient * 0.64,
                                              zenithAmbient, smoothstep(0.15, 0.85, h)) * 0.86;
                        light += skyFill * topVis + localHoriz * (0.24 * botBounce);
                    }
                    else
                    {
                        light += legacySkyLight * (topVis + 0.18 * botBounce);
                    }
                }

                float stepTransmittance = exp(-sigma * step);
                float stepWeight = transmittance * (1.0 - stepTransmittance);
                inscatter += light * stepWeight;
                tWeighted += ts * stepWeight;
                weightSum += stepWeight;
                transmittance *= stepTransmittance;

                if (transmittance < CLOUD_TRANSMITTANCE_CUTOFF)
                {
                    transmittance = 0.0;
                    break;
                }
            }

            prevStep = step;
            t += step;
            step = nextStep;
            ++i;
        }

        transmittance = cloudFinalizeTransmittance(transmittance);

        if (lit && aaaMode && weightSum > 1.0e-4 && atmo.density > 1.0e-4)
        {
            float tAvg = tWeighted / weightSum;
            float aerialDist = layer.refScale * 18.0 / max(atmo.density, 0.20);
            float aerialFactor = saturate((1.0 - exp(-tAvg / aerialDist)) * 0.68 *
                                          (1.0 - smoothstep(0.04, 0.50, dir.z)));
            float align = sunActive ? muSun : muMoon;
            float3 hazeColor = lerp(horizAway, horizSunward, smoothstep(-0.65, 0.70, align));
            inscatter = lerp(inscatter, hazeColor * (1.0 - transmittance), aerialFactor);
        }
    }

    cloudCubemapOut[int3(ipos.xy, face)] = float4(inscatter * albedo * effectiveOpacity, lerp(1.0, transmittance, effectiveOpacity));
}
