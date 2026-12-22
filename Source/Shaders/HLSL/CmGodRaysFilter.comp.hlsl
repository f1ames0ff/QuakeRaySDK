// Copyright (C) 2019, NVIDIA CORPORATION. All rights reserved.
// Copyright (c) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>
//
// This file is a port of shader/god_rays_filter.comp from Quake 2 RTX (https://github.com/NVIDIA/Q2RTX),
// which is distributed under the terms of the GNU General Public License
// version 2.  It has been adapted to the renderer interface of this project.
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
// Bilateral spatial upscale of the half-resolution god rays to full screen
// resolution. Ported 1:1 from Quake 2 RTX (god_rays_filter.comp), GPL v2.
// Q2RTX additionally blends the result onto the color buffer in this shader;
// in qray the compositing happens in CmPrepareHdr. The filtered volumetric
// sunlight is written to RGB and the light-shaft extinction (1 - transmittance)
// to alpha so a zero-cleared buffer decodes as transmittance 1.0.


// HLSL counterpart of CmGodRaysFilter.comp.
//
// Spellings that had to change:
//   * layout(local_size_x = 16, local_size_y = 16, local_size_z = 1) -> [numthreads(16, 16, 1)]
//   * gl_GlobalInvocationID.xy -> SV_DispatchThreadID.xy, guarded by the same comparison
//   * ivec2(gl_GlobalInvocationID.xy) -> int2(dispatchThreadID.xy)
//   * any(greaterThanEqual(a, b)) / any(lessThan(a, b)) -> any(a >= b) / any(a < b): HLSL
//     compares vectors with the operators and hands back a bool vector for any()
//   * ivec2(0) -> (int2)0: the scalar does not broadcast through a constructor in HLSL, the cast
//     replicates it into both components instead
//   * ivec2(x, y) -> int2(x, y) with the same component lists, and the ivec2(globalUniform.
//     renderWidth, globalUniform.renderHeight) of the golden becomes the same int2(...) of the
//     same two floats, as renderWidth and renderHeight are floats on both sides
//   * vec4(0.0) -> (float4)0.0, vec4(result.rgb, 0.0) -> float4(result.rgb, 0.0)
//   * vec2(highResPos - iPosition) -> (float2)(highResPos - iPosition): the conversion of the
//     int2 difference, spelled as a cast. The parentheses are needed because the cast binds
//     tighter than the subtraction
//   * texelFetch(t, p, 0) -> t.Load(int3(p, 0)), imageStore(img, p, v) -> img[p] = v
//   * iPosition >> 1 keeps its spelling: HLSL shifts an int2 by a scalar component-wise
//
// What did not change: the early out against the render size, the two nested 5x5 loops of the
// bilateral filter with their bounds, the checkerboard remap of the high resolution position
// (lowResPos * 2 + int2(lowResPos.y & 1, 1 - (lowResPos.x & 1))), the abs() of both view depths
// (the reflection pass stores a negative view depth), the depth-aware weight
// (clamp(1.0 - 10.0 * abs(viewDepth - referenceViewDepth) / max(abs(referenceViewDepth), 1e-6),
// 0.0, 1.0)) with its max() guard, the spatial weight through the length of the high-res offset,
// the accumulation into result and fallbackResult, the weightSum branch (division by weightSum
// against the fixed / 16.0 of the fallback), and the final store of result.rgb with a zero alpha.

#define DESC_SET_LIGHT_SHAFT_PARAMS 1
#define DESC_SET_FRAMEBUFFERS 2
#define DESC_SET_GLOBAL_UNIFORM 3
#define DESC_SET_LIGHT_SHAFT_SCATTER 4
#include "ShaderCommonHLSLFunc.hlsli"
#include "LightShafts.hlsli"
#include "LightShaftBlur.hlsli"

[[vk::binding(0, DESC_SET_LIGHT_SHAFT_PARAMS)]] StructuredBuffer<LightShaftParams_BT> lightShaftParams;
[[vk::binding(0, DESC_SET_LIGHT_SHAFT_SCATTER)]] Texture2D<float4> lightShaftScatter;
[[vk::binding(1, DESC_SET_LIGHT_SHAFT_SCATTER)]] Texture2D<float> occluderDepthTex;

groupshared float3 s_grColor[12][12];
groupshared float s_grDepth[12][12];
groupshared float4 s_shaftColor[9][9];
groupshared float s_shaftDepth[9][9];

[numthreads(16, 16, 1)]
void main( uint3 dispatchThreadID : SV_DispatchThreadID,
           uint3 groupThreadID : SV_GroupThreadID,
           uint groupIndex : SV_GroupIndex,
           uint3 groupID : SV_GroupID )
{
    const int2 iPosition = int2(dispatchThreadID.xy);
    const int2 renderSize = int2(globalUniform.renderWidth, globalUniform.renderHeight);

    const bool debugGodRays = (globalUniform.debugShowFlags & DEBUG_SHOW_FLAG_GOD_RAYS) != 0u;
    const bool sunGodRaysActive = debugGodRays ||
        (lightShaftParams[0].godRaysEnabled != 0u &&
         lightShaftParams[0].godRaysIntensity > 0.0 &&
         getLuminance(lightShaftParams[0].sunColor.rgb) > 0.0);
    const bool volumeShaftsActive =
        lightShaftParams[0].lightShaftCount > 0u || lightShaftParams[0].volumeActive != 0u;
    const bool halfResShaftsActive =
        volumeShaftsActive &&
        lightShaftParams[0].accumDebugMode == 0u &&
        lightShaftParams[0].accumPad0 != 0u;

    const int2 lowResSize = int2((renderSize.x + 1) / 2, (renderSize.y + 1) / 2);
    if (sunGodRaysActive)
    {
        if (groupIndex < 144u)
        {
            const uint lx = groupIndex % 12u;
            const uint ly = groupIndex / 12u;
            const int2 lowResPos = int2(groupID.xy) * 8 - int2(2, 2) + int2(int(lx), int(ly));
            const int2 highResPos = lowResPos * 2 + int2(lowResPos.y & 1, 1 - (lowResPos.x & 1));
            if (lowResPos.x >= 0 && lowResPos.y >= 0 &&
                lowResPos.x < lowResSize.x && lowResPos.y < lowResSize.y &&
                highResPos.x < renderSize.x && highResPos.y < renderSize.y)
            {
                s_grColor[ly][lx] = texelFetchGodRays(lowResPos);
                s_grDepth[ly][lx] = framebufQ2ViewDepth_Sampled.Load(int3(getCheckerboardPix(highResPos), 0)).r;
            }
            else
            {
                s_grColor[ly][lx] = (float3)0.0;
                s_grDepth[ly][lx] = 0.0;
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (halfResShaftsActive)
    {
        if (groupIndex < 81u)
        {
            const int2 halfSize = (renderSize + 1) >> 1;
            const uint sx = groupIndex % 9u;
            const uint sy = groupIndex / 9u;
            const int2 loPos = min(int2(groupID.xy) * 8 + int2(int(sx), int(sy)), halfSize - 1);
            const int2 hiPos = min(loPos * 2, renderSize - 1);
            s_shaftColor[sy][sx] = lightShaftScatter.Load(int3(loPos, 0));
            s_shaftDepth[sy][sx] = loadShaftBilateralDepth(
                framebufQ2ViewDepth_Sampled, occluderDepthTex, hiPos, renderSize);
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (any(iPosition >= renderSize))
        return;

    float4 result = (float4)0.0;

    if (sunGodRaysActive)
    {
        float3 fallbackResult = (float3)0.0;
        float weightSum = 0.0;
        float4 sameSum = (float4)0.0;
        float sameW = 0.0;
        float4 oppSum = (float4)0.0;
        float oppW = 0.0;

        // Q2RTX uses TEX_PT_VIEW_DEPTH_A (positive primary view depth). The
        // reflection pass stores a negative view depth there, so take abs().
        const float referenceViewDepthSigned =
            framebufQ2ViewDepth_Sampled.Load(int3(getCheckerboardPix(iPosition), 0)).r;
        const float referenceViewDepth = abs(referenceViewDepthSigned);
        const float invRefDepth = 10.0 / max(abs(referenceViewDepth), 1e-6);
        const bool refIsReflRefr = (referenceViewDepthSigned < 0.0);
        const int refParity = iPosition.x & 1;
        const int2 lowResOrigin = iPosition >> 1;
        const int2 localLo = int2(groupThreadID.xy >> 1) + int2(2, 2);

        [unroll]
        for (int dy = -2; dy <= 2; dy++)
        {
            [unroll]
            for (int dx = -2; dx <= 2; dx++)
            {
                const int2 lowResPos = lowResOrigin + int2(dx, dy);
                const int2 highResPos = lowResPos * 2 + int2(lowResPos.y & 1, 1 - (lowResPos.x & 1));
                if (lowResPos.x < 0 || lowResPos.y < 0 || any(highResPos >= renderSize))
                    continue;

                const float4 color = float4(s_grColor[localLo.y + dy][localLo.x + dx], 0.0);
                const float viewDepthSigned = s_grDepth[localLo.y + dy][localLo.x + dx];
                const float viewDepth = abs(viewDepthSigned);

                const float spatialWeight = clamp(5.0 - length((float2)(highResPos - iPosition)), 0.0, 1.0);
                const float depthWeight = clamp(1.0 - abs(viewDepth - referenceViewDepth) * invRefDepth, 0.0, 1.0);

                if (refIsReflRefr)
                {
                    if (viewDepthSigned < 0.0)
                    {
                        if ((highResPos.x & 1) == refParity)
                        {
                            const float w = depthWeight * spatialWeight;
                            sameSum += color * w;
                            sameW += w;
                        }
                        else
                        {
                            oppSum += color * spatialWeight;
                            oppW += spatialWeight;
                        }
                    }
                }
                else
                {
                    const float weight = depthWeight * spatialWeight;
                    result.rgba += color.rgba * weight;
                    weightSum += weight;
                }
                fallbackResult += color.rgb;
            }
        }

        if (refIsReflRefr)
        {
            if (sameW > 0.0 && oppW > 0.0)
            {
                result.rgba = 0.5 * (sameSum / sameW + oppSum / oppW);
            }
            else if (sameW > 0.0)
            {
                result.rgba = sameSum / sameW;
            }
            else if (oppW > 0.0)
            {
                result.rgba = oppSum / oppW;
            }
            else
            {
                result.rgb = fallbackResult / 16.0;
            }
        }
        else if (weightSum > 0.0)
        {
            // some relevant low-res pixels found - bilateral average
            result.rgb = result.rgb / weightSum;
        }
        else
        {
            // none found - plain (non-bilateral) spatial blur, as Q2RTX
            result.rgb = fallbackResult / 16.0;
        }
    }

    float3 lightShafts = (float3)0.0;
    float shaftTransmittance = 1.0;

    if (volumeShaftsActive)
    {
        float4 filteredShaft = float4(0.0, 0.0, 0.0, 1.0);
        if (lightShaftParams[0].accumDebugMode != 0u)
        {
            filteredShaft = lightShaftScatter.Load(int3(iPosition, 0));
        }
        else if (halfResShaftsActive)
        {
            const int2 cbPix = getCheckerboardPix(iPosition);
            const uint surfaceFlags = asuint(framebufSurfacePosition_Sampled.Load(int3(cbPix, 0)).w);
            if ((surfaceFlags & (INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON |
                                 INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON_VIEWER)) == 0u)
            {
                const int2 localS = int2(groupThreadID.xy >> 1);
                const float2 fracLo = float2(iPosition & 1) * 0.5;
                const float refDepth = loadShaftBilateralDepth(
                    framebufQ2ViewDepth_Sampled, occluderDepthTex, iPosition, renderSize);

                float4 sum = (float4)0.0;
                float weightSum = 0.0;
                float4 bestSample = float4(0.0, 0.0, 0.0, 1.0);
                float bestDiff = 1e30;

                [unroll]
                for (int dy = 0; dy <= 1; dy++)
                {
                    [unroll]
                    for (int dx = 0; dx <= 1; dx++)
                    {
                        const float4 tap = s_shaftColor[localS.y + dy][localS.x + dx];
                        const float tapDepth = s_shaftDepth[localS.y + dy][localS.x + dx];
                        const float relDiff = abs(tapDepth - refDepth) / max(refDepth, 1e-4);
                        const float norm = relDiff / 0.06;
                        const float depthW = 1.0 / (1.0 + norm * norm);
                        const float bilinearW =
                            ((dx == 0) ? (1.0 - fracLo.x) : fracLo.x) *
                            ((dy == 0) ? (1.0 - fracLo.y) : fracLo.y);
                        const float w = bilinearW * depthW;

                        sum += tap * w;
                        weightSum += w;
                        if (relDiff < bestDiff)
                        {
                            bestDiff = relDiff;
                            bestSample = tap;
                        }
                    }
                }

                filteredShaft = (weightSum > 1e-4) ? (sum / weightSum) : bestSample;
            }
        }
        else
        {
            const int2 cbPix = getCheckerboardPix(iPosition);
            const uint surfaceFlags = asuint(framebufSurfacePosition_Sampled.Load(int3(cbPix, 0)).w);
            if ((surfaceFlags & (INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON |
                                 INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON_VIEWER)) == 0u)
            {
                float froxelPxY = clamp(
                    (float)renderSize.y / max((float)lightShaftParams[0].accumVolumeSizeY, 1.0), 1.0, 12.0);
                if (lightShaftParams[0].smokePuffCount > 0u)
                {
                    const float centerT = saturate(lightShaftScatter.Load(int3(iPosition, 0)).a);
                    froxelPxY *= lerp(1.0, 0.35, saturate((1.0 - centerT) * 2.5));
                }
                filteredShaft = filterLightShaft1D(
                    lightShaftScatter, framebufQ2ViewDepth_Sampled, occluderDepthTex, iPosition, renderSize,
                    int2(0, 1), froxelPxY);
            }
        }

        lightShafts = filteredShaft.rgb;
        shaftTransmittance = saturate(filteredShaft.a);
    }

    const float shaftExtinction = saturate(1.0 - shaftTransmittance);
    framebufGodRaysFiltered[iPosition] = float4(result.rgb + lightShafts, shaftExtinction);
}
