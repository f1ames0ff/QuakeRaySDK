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

#define DESC_SET_LIGHT_SHAFT_VOLUME 0
#define DESC_SET_LIGHT_SHAFT_HISTORY 1
#define DESC_SET_FRAMEBUFFERS 2
#define DESC_SET_GLOBAL_UNIFORM 3
#define DESC_SET_RANDOM 4
#define DESC_SET_LIGHT_SHAFT_PARAMS 5

#include "ShaderCommonHLSLFunc.hlsli"
#include "Random.hlsli"
#include "LightShafts.hlsli"
#include "Medium.hlsli"

[[vk::binding(0, DESC_SET_LIGHT_SHAFT_VOLUME)]] Texture3D<float4> lightShaftVolume;
[[vk::binding(1, DESC_SET_LIGHT_SHAFT_VOLUME)]] SamplerState lightShaftVolumeSampler;
[[vk::binding(2, DESC_SET_LIGHT_SHAFT_VOLUME)]] Texture3D<float4> lightShaftInjection;
[[vk::binding(3, DESC_SET_LIGHT_SHAFT_VOLUME)]] Texture3D<float4> smokeNoise3D;
[[vk::binding(4, DESC_SET_LIGHT_SHAFT_VOLUME)]] SamplerState smokeNoiseSampler;
[[vk::binding(5, DESC_SET_LIGHT_SHAFT_VOLUME)]] Texture2D<float> occluderDepthTex;
[[vk::binding(6, DESC_SET_LIGHT_SHAFT_VOLUME)]] Texture2D<float2> lightShaftDepthBounds;
[[vk::binding(0, DESC_SET_LIGHT_SHAFT_HISTORY)]] Texture2D<float4> lightShaftHistoryPrev;
[[vk::binding(1, DESC_SET_LIGHT_SHAFT_HISTORY), vk::image_format("rgba16f")]] RWTexture2D<float4> lightShaftHistory;
[[vk::binding(2, DESC_SET_LIGHT_SHAFT_HISTORY)]] SamplerState lightShaftHistorySampler;
[[vk::binding(0, DESC_SET_LIGHT_SHAFT_PARAMS)]] StructuredBuffer<LightShaftParams_BT> lightShaftParams;

float3 accumVolumeRayDir(float2 uv)
{
    const float2 ndc = uv * 2.0 - 1.0;
    float4 farPoint = mul(globalUniform.volumeViewProjInv, float4(ndc, 1.0, 1.0));
    farPoint.xyz *= abs(farPoint.w) > 1e-6 ? (1.0 / farPoint.w) : 1.0;
    return normalize(farPoint.xyz - globalUniform.cameraPosition.xyz);
}

float4 sampleIntegratedVolumeColumn(float2 uv, float zNorm, float sliceCount)
{
    const float sliceCoord = saturate(zNorm) * sliceCount;
    if (sliceCoord < 1.0)
    {
        const float4 firstSlice = lightShaftVolume.SampleLevel(
            lightShaftVolumeSampler,
            float3(uv, 0.5 / sliceCount), 0.0);
        return lerp(float4(0.0, 0.0, 0.0, 1.0), firstSlice, saturate(sliceCoord));
    }

    const float sampleW = saturate((sliceCoord - 0.5) / sliceCount);
    return lightShaftVolume.SampleLevel(
        lightShaftVolumeSampler, float3(uv, sampleW), 0.0);
}

// RDR2 / Frostbite depth-aware 4-tap bilateral froxel lookup: prevents bright sunlit openings
// (archways, columns, corners) from bleeding trilinearly across depth silhouettes onto foreground
// dark walls. Falls back to standard trilinear column sampling when 1x1 fallback bounds are bound.
float4 sampleIntegratedVolumeBilateral(float2 uv, float zNorm, float sliceCount,
                                       int2 volSizeXY, float radialDist, bool isSky, float farPlane)
{
    uint dbW = 0u;
    uint dbH = 0u;
    lightShaftDepthBounds.GetDimensions(dbW, dbH);
    if (dbW != (uint)volSizeXY.x || dbH != (uint)volSizeXY.y)
    {
        return sampleIntegratedVolumeColumn(uv, zNorm, sliceCount);
    }

    const int2 maxVolXY = max(volSizeXY - 1, (int2)0);
    const float2 texPos = uv * float2(volSizeXY) - 0.5;
    const int2 b0 = int2(floor(texPos));
    const float2 fracXY = saturate(texPos - float2(b0));

    float4 sum = (float4)0.0;
    float weightSum = 0.0;
    float4 bestSample = float4(0.0, 0.0, 0.0, 1.0);
    float bestErr = 1e30;

    [unroll]
    for (int dy = 0; dy <= 1; dy++)
    {
        const float wy = (dy == 0) ? (1.0 - fracXY.y) : fracXY.y;
        [unroll]
        for (int dx = 0; dx <= 1; dx++)
        {
            const float wx = (dx == 0) ? (1.0 - fracXY.x) : fracXY.x;
            const float bilinearW = wx * wy;
            const int2 c = clamp(b0 + int2(dx, dy), (int2)0, maxVolXY);
            const float2 bounds = lightShaftDepthBounds.Load(int3(c, 0));
            const float minD = bounds.x;
            const float maxD = bounds.y;

            float wDepth = 1.0;
            float distErr = 0.0;
            if (isSky)
            {
                wDepth = (maxD >= farPlane * 0.90) ? 1.0 : 0.0;
                distErr = max(0.0, farPlane - maxD);
            }
            else
            {
                distErr = (radialDist < minD) ? (minD - radialDist) : max(0.0, radialDist - maxD);
                if ((maxD > 0.0 && maxD < radialDist * 0.85) || (minD > radialDist * 1.25))
                {
                    wDepth = 0.0;
                }
                else
                {
                    const float norm = (distErr / max(radialDist, 0.25)) / 0.10;
                    wDepth = 1.0 / (1.0 + norm * norm);
                }
            }

            const float2 colUv = (float2(c) + 0.5) / float2(volSizeXY);
            const float4 tap = sampleIntegratedVolumeColumn(colUv, zNorm, sliceCount);
            const float w = bilinearW * wDepth;
            sum += tap * w;
            weightSum += w;
            if (distErr < bestErr)
            {
                bestErr = distErr;
                bestSample = tap;
            }
        }
    }

    return (weightSum > 1e-4) ? (sum / weightSum) : bestSample;
}

[numthreads(16, 16, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const int2 pixelPos = int2(dispatchThreadID.xy);
    const int2 renderSize = int2(globalUniform.renderWidth, globalUniform.renderHeight);
    const bool halfRes = (lightShaftParams[0].accumPad0 != 0u);
    const int2 targetSize = halfRes ? ((renderSize + 1) >> 1) : renderSize;

    if (any(pixelPos >= targetSize))
    {
        return;
    }

    const uint shaftCount = min(lightShaftParams[0].lightShaftCount, (uint)MAX_LIGHT_SHAFTS);
    if (shaftCount == 0u && lightShaftParams[0].volumeActive == 0u)
    {
        lightShaftHistory[pixelPos] = float4(0.0, 0.0, 0.0, 1.0);
        return;
    }

    const int2 fullPos = halfRes ? min(pixelPos * 2, renderSize - 1) : pixelPos;
    const int2 cbPix = getCheckerboardPix(fullPos);
    const float rayDistance = abs(framebufDepthWorld_Sampled.Load(int3(cbPix, 0)).x);
    const float q2ViewDepth = framebufQ2ViewDepth_Sampled.Load(int3(cbPix, 0)).x;
    bool sky = rayDistance <= 0.0 || rayDistance > globalUniform.rayLength;
    float3 uvw = float3((float2(fullPos) + 0.5) / float2(renderSize), 1.0);
    const float nearPlane = shaftFroxelNear(globalUniform.volumeCameraNear);
    const float farPlane = shaftFroxelFar(globalUniform.volumeCameraNear, globalUniform.volumeCameraFar);
    float maxDepthDist = farPlane;

    uint occW = 0u;
    uint occH = 0u;
    occluderDepthTex.GetDimensions(occW, occH);
    const bool hasOcc = (occW == uint(renderSize.x) && occH == uint(renderSize.y));

    if (q2ViewDepth < 0.0 && hasOcc)
    {
        const float occDist = occluderDepthTex.Load(int3(fullPos, 0));
        if (occDist > 0.0 && occDist < globalUniform.rayLength)
        {
            maxDepthDist = occDist;
            uvw.z = shaftFroxelDistanceToSlice(occDist, nearPlane, farPlane);
            sky = false;
        }
        else
        {
            maxDepthDist = farPlane;
            uvw.z = 1.0;
            sky = true;
        }
    }
    else if (!sky)
    {
        const float4 surface = framebufSurfacePosition_Sampled.Load(int3(cbPix, 0));
        const float3 surfacePos = surface.xyz;
        const uint surfaceInstanceFlags = asuint(surface.w);

        if ((surfaceInstanceFlags & (INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON |
                                     INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON_VIEWER)) != 0)
        {
            lightShaftHistory[pixelPos] = float4(0.0, 0.0, 0.0, 1.0);
            return;
        }

        const float radialDistance = length(surfacePos - globalUniform.cameraPosition.xyz);
        maxDepthDist = radialDistance;
        uvw.z = shaftFroxelDistanceToSlice(radialDistance, nearPlane, farPlane);
    }
    else if (hasOcc)
    {
        const float occDist = occluderDepthTex.Load(int3(fullPos, 0));
        if (occDist > 0.0 && occDist < globalUniform.rayLength)
        {
            maxDepthDist = occDist;
            uvw.z = shaftFroxelDistanceToSlice(occDist, nearPlane, farPlane);
            sky = false;
        }
    }

    const float3 clampedUvw = saturate(uvw);
    const int3 volumeSize = int3((int)lightShaftParams[0].accumVolumeSizeX,
                                 (int)lightShaftParams[0].accumVolumeSizeY,
                                 (int)lightShaftParams[0].accumVolumeSizeZ);

    const float sliceCount = (float)max(volumeSize.z, 1);
    float4 sample = sampleIntegratedVolumeBilateral(
        clampedUvw.xy, clampedUvw.z, sliceCount, volumeSize.xy, maxDepthDist, sky, farPlane);

    if (lightShaftParams[0].smokePuffCount > 0u &&
        lightShaftParams[0].accumDebugMode == 0u &&
        lightShaftParams[0].smokeCurlStrength > 1e-4 &&
        lightShaftParams[0].smokeDetailScale > 1e-4)
    {
        const float baseExt = saturate(1.0 - sample.a);
        if (baseExt > 0.004)
        {
            const float targetT = lerp(1.0, sample.a, 0.50);
            float wLo = 0.0;
            float wHi = clampedUvw.z;
            [unroll]
            for (int step = 0; step < 4; step++)
            {
                const float wMid = 0.5 * (wLo + wHi);
                const float midT = sampleIntegratedVolumeBilateral(
                    clampedUvw.xy, wMid, sliceCount, volumeSize.xy, maxDepthDist, sky, farPlane).a;
                if (midT > targetT)
                {
                    wLo = wMid;
                }
                else
                {
                    wHi = wMid;
                }
            }
            const float wSmoke = 0.5 * (wLo + wHi);
            const float smokeDist = shaftFroxelSliceToDistance(wSmoke, nearPlane, farPlane);
            const float wallMargin = sky ? 1.0 : saturate((maxDepthDist - smokeDist) * 2.0);
            const float3 smokeWorldPos =
                globalUniform.cameraPosition.xyz + accumVolumeRayDir(clampedUvw.xy) * smokeDist;
            const float3 windDir = float3(
                globalUniform.smokeWindX, globalUniform.smokeWindY, globalUniform.smokeWindZ);
            const float windSpeed = clamp(lightShaftParams[0].smokeWindSpeed, -25.0, 25.0);
            const float detFreq = clamp(lightShaftParams[0].smokeDetailScale, 0.0, 160.0);
            const float3 q = smokeWorldPos - windDir * (globalUniform.time * windSpeed);
            const float4 n0 = smokeNoise3D.SampleLevel(smokeNoiseSampler, q * (detFreq * 0.07), 0.0);
            const float4 n1 = smokeNoise3D.SampleLevel(
                smokeNoiseSampler, q * (detFreq * 0.17) + float3(0.31, 0.57, 0.19), 0.0);
            const float3 curl =
                float3((n0.b - 0.5) * 2.0, (n0.a - 0.5) * 2.0, (n1.g - 0.5) * 2.0) * 0.65 +
                float3((n1.a - 0.5) * 2.0, (0.5 - n1.b) * 2.0, (n0.g - 0.5) * 2.0) * 0.35;

            const float edgeMask =
                saturate(baseExt * 3.0) * (1.0 - 0.50 * saturate((baseExt - 0.55) * 2.2)) *
                lightShaftParams[0].smokeCurlStrength * wallMargin;
            const float2 invVolXY = 1.0 / max(float2(volumeSize.xy), float2(1.0, 1.0));
            const float2 pertUv = saturate(clampedUvw.xy + curl.xy * (0.22 * invVolXY * edgeMask));
            const float pertZ = clamp(
                clampedUvw.z + curl.z * (0.18 / sliceCount) * edgeMask,
                0.0, clampedUvw.z);
            sample = sampleIntegratedVolumeBilateral(
                pertUv, pertZ, sliceCount, volumeSize.xy, maxDepthDist, sky, farPlane);
        }
    }

    float3 shaft = sample.rgb;
    float transmittance = saturate(sample.a);

    const uint debugMode = lightShaftParams[0].accumDebugMode;
    if (debugMode != 0u)
    {
        float3 debugColor = shaft;
        if (debugMode == 3u)
        {
            debugColor = transmittance * (float3)1.0;
        }
        lightShaftHistory[pixelPos] = float4(debugColor, 1.0);
        return;
    }

    lightShaftHistory[pixelPos] = float4(shaft, transmittance);
}
