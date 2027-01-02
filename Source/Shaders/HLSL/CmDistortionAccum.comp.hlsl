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
[[vk::binding(3, DESC_SET_DISTORTION_PASS)]] Texture2D<float> occluderDepthTex;

float distAccumReadMaxNonWeaponDepth(const int2 fieldPix, const int2 renderSize)
{
    const int2 basePix = fieldPix * 2;
    float maxNonWeapon = -1.0;
    float maxWeapon = -1.0;

    uint occW = 0u;
    uint occH = 0u;
    occluderDepthTex.GetDimensions(occW, occH);
    const bool hasOcc = (occW == uint(renderSize.x) && occH == uint(renderSize.y));

    [unroll]
    for (int dy = 0; dy < 2; ++dy)
    {
        [unroll]
        for (int dx = 0; dx < 2; ++dx)
        {
            const int2 p = clamp(basePix + int2(dx, dy), int2(0, 0), renderSize - 1);
            const int2 cbPix = getCheckerboardPix(p);
            const float rawDepth = abs(framebufDepthWorld_Sampled.Load(int3(cbPix, 0)).r);
            float d = (isfinite(rawDepth) && rawDepth > 0.0) ? rawDepth : (globalUniform.rayLength * 2.0);
            const bool isSky = d > globalUniform.rayLength;
            if (isSky && hasOcc)
            {
                const float occDist = occluderDepthTex.Load(int3(p, 0));
                if (occDist > 0.0 && occDist < globalUniform.rayLength)
                {
                    d = occDist;
                }
            }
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

bool distPrimitiveMayHitRay(const ShDistortionPrimitive p, const float3 rayOrigin, const float3 rayDir)
{
    const uint pType = uint(p.params1.x + 0.5);
    if (pType == DISTORTION_TYPE_HEAT_HAZE)
    {
        const float3 worldUp = distSafeNormalize(globalUniform.worldUpVector.xyz, float3(0.0, 0.0, 1.0));
        const float3 upAxis = distSafeNormalize(p.axisHeight.xyz, worldUp);
        const float radius = max(p.posRadius.w, 1e-3);
        const float halfHeight = 0.5 * max(p.axisHeight.w, 0.0);
        const float3 center = p.posRadius.xyz + upAxis * halfHeight;
        const float boundR = radius + halfHeight;
        const float3 oc = rayOrigin - center;
        const float b = dot(oc, rayDir);
        const float c = dot(oc, oc) - boundR * boundR;
        const float disc = b * b - c;
        return (disc > 0.0) && ((-b + sqrt(disc)) > 0.02);
    }
    if (pType == DISTORTION_TYPE_HEAT_BOX)
    {
        const float3 boxCenter = p.posRadius.xyz;
        const float3 halfExtents = max(p.axisHeight.xyz, (float3)1e-3);
        const float3 invDir = float3(
            abs(rayDir.x) > 1e-6 ? (1.0 / rayDir.x) : 1e6,
            abs(rayDir.y) > 1e-6 ? (1.0 / rayDir.y) : 1e6,
            abs(rayDir.z) > 1e-6 ? (1.0 / rayDir.z) : 1e6);
        const float3 t0 = ((boxCenter - halfExtents) - rayOrigin) * invDir;
        const float3 t1 = ((boxCenter + halfExtents) - rayOrigin) * invDir;
        const float3 tMin = min(t0, t1);
        const float3 tMax = max(t0, t1);
        const float tBoxEnter = max(max(tMin.x, tMin.y), tMin.z);
        const float tBoxExit = min(min(tMax.x, tMax.y), tMax.z);
        return tBoxExit > max(tBoxEnter, 0.02);
    }
    if (pType == DISTORTION_TYPE_SHOCKWAVE)
    {
        const float radius = max(p.posRadius.w, 1e-3);
        const float thickness = p.axisHeight.w > 1e-4 ? p.axisHeight.w : max(radius * 0.25, 0.15);
        const float rOuter = radius + 0.5 * thickness;
        const float3 oc = rayOrigin - p.posRadius.xyz;
        const float ocSq = dot(oc, oc);
        const float rInside = rOuter * 1.15;
        if (ocSq < rInside * rInside)
        {
            return true;
        }
        const float b = dot(oc, rayDir);
        const float disc = b * b - (ocSq - rOuter * rOuter);
        return (disc > 0.0) && ((-b + sqrt(disc)) > 0.0);
    }
    if (pType == DISTORTION_TYPE_VORTEX)
    {
        const float radius = max(p.posRadius.w, 1e-3);
        const float height = max(p.axisHeight.w, 0.0);
        const float halfH = height > 1e-4 ? 0.5 * height : radius;
        const float boundR = height > 1e-4 ? length(float2(radius, halfH)) : radius;
        const float3 oc = rayOrigin - p.posRadius.xyz;
        const float b = dot(oc, rayDir);
        const float disc = b * b - (dot(oc, oc) - boundR * boundR);
        return (disc > 0.0) && ((-b + sqrt(disc)) > 0.0);
    }
    return true;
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
    const float3 rayOrigin = globalUniform.cameraPosition.xyz;
    const float3 rayDir = distSafeNormalize(getRayDir(uv), float3(0.0, 0.0, -1.0));
    const uint count = min(distortionParams.counts.x, DISTORTION_MAX_PRIMITIVES);
    const uint quality = distortionParams.counts.y;

    bool anyHit = (distortionParams.waves0.x * distortionParams.waves0.w > 0.0);
    if (!anyHit)
    {
        for (uint i = 0u; i < count; ++i)
        {
            if (distPrimitiveMayHitRay(distortionPrimitives[i], rayOrigin, rayDir))
            {
                anyHit = true;
                break;
            }
        }
    }

    if (!anyHit)
    {
        distortionFieldOut[fieldPix] = (float4)0.0;
        return;
    }

    const float sceneDepth = distAccumReadMaxNonWeaponDepth(fieldPix, renderSize);

    const float3 camRight = distSafeNormalize(getColumn(globalUniform.invView, 0).xyz, float3(1.0, 0.0, 0.0));
    const float3 camUp = distSafeNormalize(getColumn(globalUniform.invView, 1).xyz, float3(0.0, 1.0, 0.0));
    const float aspect = float(renderSize.x) / float(max(renderSize.y, 1));

    float2 uvOffset = (float2)0.0;
    float dispersion = 0.0;
    float rimHighlight = 0.0;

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
