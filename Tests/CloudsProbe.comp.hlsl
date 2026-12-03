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

float evalProbeStarPeak(float3 baseDir, float3 axisU, float3 axisV, float3 envRgb, float envAlpha)
{
    float localStarVis = evalProceduralLocalStarVisibility(
        envRgb, envAlpha, globalUniform.skyColorMultiplier, globalUniform.proceduralSkyStarParams.x);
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
            s *= viewTrans * envAlpha * globalUniform.skyColorMultiplier;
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
}
