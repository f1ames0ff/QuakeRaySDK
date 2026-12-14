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

#define DESC_SET_GLOBAL_UNIFORM 2
#ifndef DESC_SET_CLOUD_SHADOW
#define DESC_SET_CLOUD_SHADOW 12
#endif

#include "ShaderCommonHLSL.hlsli"
#include "CloudShadowWorld.hlsli"
#include "CloudLayer.hlsli"
#include "SkyMotion.hlsli"
#include "ProceduralCelestial.hlsli"

[[vk::binding(0, 0)]] RWStructuredBuffer<float4> probeOutput;
[[vk::binding(0, 8)]] TextureCube<float4> skyCube;
[[vk::binding(1, 8)]] TextureCube<float4> skyEnvCube;
[[vk::binding(2, 8)]] SamplerState skySampler;

float evalProbeStarPeak(float3 baseDir, float3 axisU, float3 axisV,
                        float3 envRgb, float envAlpha, float atmoStarSuppress = 1.0)
{
    float starCloudTrans = evalProceduralStarCloudTransmittance(envAlpha);
    if (starCloudTrans <= 0.001)
    {
        return 0.0;
    }
    float localStarVis = evalProceduralLocalStarVisibility(
        envRgb, envAlpha, globalUniform.skyColorMultiplier,
        globalUniform.proceduralSkyStarParams.x, atmoStarSuppress);
    if (localStarVis <= 0.002)
    {
        return 0.0;
    }
    float effZ = 0.5 * (baseDir.z + sqrt(baseDir.z * baseDir.z + 0.0049));
    float airmass = sqrt(632025.0 * effZ * effZ + 1591.0) - 795.0 * effZ;
    float3 viewTrans = exp(-globalUniform.proceduralSkyAtmoExtinction.xyz * airmass);
    float peak = 0.0;
    for (int y = -18; y <= 18; ++y)
    {
        for (int x = -18; x <= 18; ++x)
        {
            float3 d = normalize(baseDir + axisU * (float(x) * 0.00085) + axisV * (float(y) * 0.00085));
            float3 s = evalProceduralStarfield(d, localStarVis, globalUniform.proceduralSkyStarParams.y,
                                               globalUniform.proceduralSkyStarParams.z,
                                               globalUniform.proceduralSkyStarParams.w, 0.00075);
            s *= viewTrans * starCloudTrans * globalUniform.skyColorMultiplier;
            peak = max(peak, max(s.r, max(s.g, s.b)));
        }
    }
    return peak;
}

#ifdef WITH_PUSH_CONSTANTS
struct ProbePush
{
    uint index;
};
[[vk::push_constant]] ConstantBuffer<ProbePush> push;
#endif

[numthreads(1, 1, 1)]
void main()
{
    const float3 sunDir = normalize(float3(0.3, 0.4, sqrt(0.75)));
    const float3 rayDir = normalize(globalUniform.worldUpVector.xyz);
    float2 infinite = getMotionForInfinitePoint(rayDir);
    probeOutput[0] = float4(infinite, getMotionForCloudLayer(rayDir, infinite));

    float3 base = globalUniform.cameraPosition.xyz + float3(0.0, 0.0, globalUniform.cloudLayerMotion.y);
    float3 middle = base + sunDir * (0.5 * globalUniform.cloudLayerMotion.z / sunDir.z);
    float3 above = base + sunDir * (1.1 * globalUniform.cloudLayerMotion.z / sunDir.z);
    float3 outside = base + float3(globalUniform.cloudShadowPlacement.w * 10.0, 0.0, 0.0);
    probeOutput[1] = float4(getCloudSunTransmittance(base, sunDir, false),
        getCloudSunTransmittance(middle, sunDir, false),
        getCloudSunTransmittance(above, sunDir, true),
        getCloudSunTransmittance(outside, sunDir, false));
    probeOutput[2] = skyCube.SampleLevel(skySampler, rayDir, 0.0);
    probeOutput[3] = skyCube.SampleLevel(skySampler, -rayDir, 0.0);
#ifdef WITH_PUSH_CONSTANTS
    probeOutput[3].w = float(push.index);
#endif

    float seedDiffX = 0.0;
    float seedDiffY = 0.0;
    int seedPairs = 0;
    for (int y = 4; y < 36; ++y)
    {
        for (int x = 4; x < 36; ++x)
        {
            const float seed = cloudMarchSeed(int2(x, y), 0);
            seedDiffX += abs(seed - cloudMarchSeed(int2(x + 1, y), 0));
            seedDiffY += abs(seed - cloudMarchSeed(int2(x, y + 1), 0));
            ++seedPairs;
        }
    }
    probeOutput[4] = float4(seedDiffX / seedPairs, seedDiffY / seedPairs, float(seedPairs), 0.0);

    const float3 zenithDir = float3(0.0, 0.0, 1.0);
    const float4 zenithEnv = skyEnvCube.SampleLevel(skySampler, zenithDir, 0.0);
    const float3 sunsetDir = normalize(float3(1.0, 0.0, 0.05));
    const float4 sunsetEnv = skyEnvCube.SampleLevel(skySampler, sunsetDir, 0.0);
    probeOutput[5] = float4(
        evalProbeStarPeak(zenithDir, float3(1.0, 0.0, 0.0), float3(0.0, 1.0, 0.0), zenithEnv.rgb, zenithEnv.a),
        evalProbeStarPeak(sunsetDir, float3(0.0, 1.0, 0.0), float3(-0.05, 0.0, 1.0), sunsetEnv.rgb, sunsetEnv.a),
        evalProbeStarPeak(sunsetDir, float3(0.0, 1.0, 0.0), float3(-0.05, 0.0, 1.0), sunsetEnv.rgb * 0.30, 0.30),
        sunsetEnv.r + sunsetEnv.g + sunsetEnv.b);

    PlanetBodyDesc gasBody;
    gasBody.direction = float3(0.0, 0.0, 1.0);
    gasBody.angularRadius = 0.2;
    gasBody.albedoTint = float3(0.9, 0.75, 0.5);
    gasBody.seed = 2.0;
    gasBody.atmosphereColor = float3(0.45, 0.72, 1.0);
    gasBody.atmosphereDensity = 1.0;
    gasBody.ringNormal = normalize(float3(0.0, 0.85, 0.52));
    gasBody.ringInnerMul = 1.35;
    gasBody.ringColor = float3(0.9, 0.85, 0.75);
    gasBody.ringOuterMul = 2.35;
    gasBody.surfaceType = 1;
    gasBody.ringsEnabled = true;

    float3 litPlanetRgb;
    float litPlanetAlpha;
    // Observer sits at origin looking +Z toward planet center (0,0,1), so the front surface
    // normal points -Z; a full-phase sun illuminating the front hemisphere lies at (0,0,-1).
    evalProceduralSinglePlanet(float3(0.0, 0.0, 1.0), float3(0.0, 0.0, -1.0),
                               gasBody, 0.00075, litPlanetRgb, litPlanetAlpha);

    PlanetBodyDesc volcBody = gasBody;
    volcBody.surfaceType = 2;
    volcBody.ringsEnabled = false;
    volcBody.atmosphereDensity = 0.0;
    float volcNightPeakRed = 0.0;
    for (int py = -4; py <= 4; ++py)
    {
        for (int px = -4; px <= 4; ++px)
        {
            float3 vDir = normalize(float3(float(px) * 0.025, float(py) * 0.025, 1.0));
            float3 vRgb;
            float vAlpha;
            evalProceduralSinglePlanet(vDir, float3(0.0, 0.0, 1.0),
                                       volcBody, 0.00075, vRgb, vAlpha);
            volcNightPeakRed = max(volcNightPeakRed, vRgb.r);
        }
    }
    probeOutput[6] = float4(
        dot(litPlanetRgb, float3(0.2126, 0.7152, 0.0722)),
        litPlanetAlpha,
        volcNightPeakRed,
        evalProceduralLocalStarVisibility(float3(0.5, 0.5, 0.5), 1.0, 1.0, 1.0, 0.0));

    PlanetBodyDesc ringBody = gasBody;
    ringBody.ringNormal = float3(0.0, 0.0, 1.0);
    float3 ringDir = normalize(float3(1.62 * sin(0.2), 0.0, 1.0));
    float3 ringLitRgb;
    float ringLitAlpha;
    evalProceduralSinglePlanet(ringDir, normalize(float3(0.6, 0.0, 0.8)),
                               ringBody, 0.00075, ringLitRgb, ringLitAlpha);
    float3 ringShadRgb;
    float ringShadAlpha;
    evalProceduralSinglePlanet(ringDir, normalize(float3(-1.0, 0.0, 0.0)),
                               ringBody, 0.00075, ringShadRgb, ringShadAlpha);
    probeOutput[7] = float4(
        ringLitRgb.r,
        ringShadRgb.r,
        evalPlanetRingPattern(1.60, 1.35, 2.35, 0.005),
        evalPlanetRingPattern(1.93, 1.35, 2.35, 0.005));

    const float3 cosmicEnvRgb = float3(0.6, 0.25, 0.5);
    const float3 zenithAxisU = float3(1.0, 0.0, 0.0);
    const float3 zenithAxisV = float3(0.0, 1.0, 0.0);
    probeOutput[8] = float4(
        evalProbeStarPeak(zenithDir, zenithAxisU, zenithAxisV, cosmicEnvRgb, 1.0, 0.0),
        evalProbeStarPeak(zenithDir, zenithAxisU, zenithAxisV, cosmicEnvRgb, 0.10, 0.0),
        evalProbeStarPeak(zenithDir, zenithAxisU, zenithAxisV, cosmicEnvRgb, 0.015, 0.0),
        evalProbeStarPeak(zenithDir, zenithAxisU, zenithAxisV, cosmicEnvRgb, 0.50, 0.0));

    const float3 customDir = dot(globalUniform.skyColorDefault.xyz, globalUniform.skyColorDefault.xyz) > 0.01
        ? normalize(globalUniform.skyColorDefault.xyz)
        : sunDir;
    const float3 camWorldPos = globalUniform.cameraPosition.xyz;
    const float3 shaftBot = camWorldPos + float3(0.0, 0.0, globalUniform.cloudLayerMotion.y);
    const float3 shaftMid = shaftBot + float3(0.0, 0.0, 0.5 * globalUniform.cloudLayerMotion.z);
    const float3 shaftAbove = shaftBot + float3(0.0, 0.0, 1.1 * globalUniform.cloudLayerMotion.z);
    probeOutput[9] = float4(
        getCloudSunTransmittance(camWorldPos, customDir, false),
        getCloudSunTransmittance(camWorldPos, customDir, true),
        getCloudSunTransmittance(shaftAbove, customDir, true),
        getCloudSunTransmittance(shaftMid, customDir, true));
    probeOutput[10] = float4(
        evalProceduralSunCloudTransmittance(1.0),
        evalProceduralSunCloudTransmittance(0.5),
        evalProceduralSunCloudTransmittance(0.3),
        evalProceduralSunCloudTransmittance(0.08));
}
