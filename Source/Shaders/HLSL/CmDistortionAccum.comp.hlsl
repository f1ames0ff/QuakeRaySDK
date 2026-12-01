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

#define DESC_SET_FRAMEBUFFERS 0
#define DESC_SET_GLOBAL_UNIFORM 1
#define DESC_SET_DISTORTION_PASS 2

#include "ShaderCommonHLSLFunc.hlsli"
#include "DistortionCommon.hlsli"

[[vk::binding(0, DESC_SET_DISTORTION_PASS)]] ConstantBuffer<DistortionParams_BT> distortionParams;
[[vk::binding(1, DESC_SET_DISTORTION_PASS)]] StructuredBuffer<ShDistortionPrimitive> distortionPrimitives;
[[vk::binding(2, DESC_SET_DISTORTION_PASS), vk::image_format("rgba16f")]] RWTexture2D<float4> distortionFieldOut;

float distAccumReadMaxNonWeaponDepth(const int2 fieldPix, const int2 renderSize)
{
    const int2 basePix = fieldPix * 2;
    float maxNonWeapon = -1.0;
    float maxWeapon = -1.0;

    [unroll]
    for (int dy = 0; dy < 2; ++dy)
    {
        [unroll]
        for (int dx = 0; dx < 2; ++dx)
        {
            const int2 p = clamp(basePix + int2(dx, dy), int2(0, 0), renderSize - 1);
            const int2 cbPix = getCheckerboardPix(p);
            const float rawDepth = framebufDepthWorld_Sampled.Load(int3(cbPix, 0)).r;
            const float d = (isfinite(rawDepth) && rawDepth > 0.0) ? rawDepth : (globalUniform.rayLength * 2.0);
            const bool isSky = d > globalUniform.rayLength;
            const uint flags = asuint(framebufSurfacePosition_Sampled.Load(int3(cbPix, 0)).w);
            const bool isWeapon = !isSky && ((flags & INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON) != 0u);
            if (isWeapon)
            {
                maxWeapon = max(maxWeapon, d);
            }
            else
            {
                maxNonWeapon = max(maxNonWeapon, d);
            }
        }
    }

    if (maxNonWeapon >= 0.0)
    {
        return maxNonWeapon;
    }
    return maxWeapon >= 0.0 ? maxWeapon : (globalUniform.rayLength * 2.0);
}

[numthreads(16, 16, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    uint fieldWidth = 0;
    uint fieldHeight = 0;
    distortionFieldOut.GetDimensions(fieldWidth, fieldHeight);

    const int2 fieldPix = int2(dispatchThreadID.xy);
    if ((uint)fieldPix.x >= fieldWidth || (uint)fieldPix.y >= fieldHeight)
    {
        return;
    }

    const int2 renderSize = int2(
        max((int)distortionParams.screenInfo.x, max((int)globalUniform.renderWidth, 1)),
        max((int)distortionParams.screenInfo.y, max((int)globalUniform.renderHeight, 1)));
    const float2 uv = (float2(fieldPix) + 0.5) / float2(fieldWidth, fieldHeight);
    const float sceneDepth = distAccumReadMaxNonWeaponDepth(fieldPix, renderSize);

    const float3 rayOrigin = globalUniform.cameraPosition.xyz;
    const float3 rayDir = distSafeNormalize(getRayDir(uv), float3(0.0, 0.0, -1.0));
    const float3 camRight = distSafeNormalize(getColumn(globalUniform.invView, 0).xyz, float3(1.0, 0.0, 0.0));
    const float3 camUp = distSafeNormalize(getColumn(globalUniform.invView, 1).xyz, float3(0.0, 1.0, 0.0));
    const float aspect = float(renderSize.x) / float(max(renderSize.y, 1));

    float2 uvOffset = (float2)0.0;
    float dispersion = 0.0;
    float rimHighlight = 0.0;

    const uint count = min(distortionParams.counts.x, DISTORTION_MAX_PRIMITIVES);
    const uint quality = distortionParams.counts.y;

    for (uint i = 0u; i < count; ++i)
    {
        const ShDistortionPrimitive p = distortionPrimitives[i];
        const uint pType = uint(p.params1.x + 0.5);

        if (pType == DISTORTION_TYPE_HEAT_HAZE)
        {
            distEvalHeatHaze(p, rayOrigin, rayDir, sceneDepth, aspect, quality,
                             uvOffset, dispersion, rimHighlight);
        }
        else if (pType == DISTORTION_TYPE_SHOCKWAVE)
        {
            distEvalShockwave(p, uv, rayOrigin, rayDir, sceneDepth, camRight, camUp, aspect,
                              uvOffset, dispersion, rimHighlight);
        }
        else if (pType == DISTORTION_TYPE_VORTEX)
        {
            distEvalVortex(p, uv, rayOrigin, rayDir, sceneDepth, camRight, camUp, aspect,
                           uvOffset, dispersion, rimHighlight);
        }
        else if (pType == DISTORTION_TYPE_HEAT_BOX)
        {
            distEvalHeatBox(p, rayOrigin, rayDir, sceneDepth, aspect, quality,
                            uvOffset, dispersion, rimHighlight);
        }
    }

    if (distortionParams.waves0.x * distortionParams.waves0.w > 0.0)
    {
        distEvalUnderwaterWaves(uv,
                                aspect,
                                distortionParams.waves0.x,
                                distortionParams.waves0.y,
                                distortionParams.waves0.z,
                                distortionParams.waves0.w,
                                distortionParams.control0.y,
                                uvOffset,
                                dispersion);
    }

    const float2 clampedOffset = distSoftTanhClampOffset(
        uvOffset, float2(renderSize), distortionParams.control0.x);
    const float safeDispersion = isfinite(dispersion) ? clamp(dispersion, 0.0, 4.0) : 0.0;
    const float safeRim = isfinite(rimHighlight) ? clamp(rimHighlight, 0.0, 4.0) : 0.0;

    distortionFieldOut[fieldPix] = float4(clampedOffset, safeDispersion, safeRim);
}
