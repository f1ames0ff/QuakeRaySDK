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
#include "ShaderCommonHLSLFunc.hlsli"

[[vk::binding(0, 2), vk::image_format("rg16f")]] RWTexture2D<float2> objectVelocityTex;
[[vk::binding(1, 2), vk::image_format("rg16f")]] RWTexture2D<float2> tileMaxTex;

struct MotionBlurVelocityPush_BT
{
    float intensity;
    float cameraMotionScale;
    float maxBlurRadiusPx;
    uint blurFirstPersonWeapon;
};

[[vk::push_constant]] ConstantBuffer<MotionBlurVelocityPush_BT> push;

groupshared float2 s_TileVel[256];
groupshared float s_TileSpeedSq[256];

float2 computeSkyCameraMotion(const int2 pix, const float2 renderSizeF)
{
    const float2 uv = (float2(pix) + 0.5) / renderSizeF;
    const float3 rayDir = getRayDir(uv);
    const float4 cur = mul(globalUniform.projection, mul(globalUniform.view, float4(rayDir, 0.0)));
    const float4 prev = mul(globalUniform.projectionPrev, mul(globalUniform.viewPrev, float4(rayDir, 0.0)));

    if (cur.w <= 1e-4 || prev.w <= 1e-4)
    {
        return (float2)0.0;
    }

    const float2 screenCur = (cur.xy / cur.w) * 0.5 + 0.5;
    const float2 screenPrev = (prev.xy / prev.w) * 0.5 + 0.5;
    if (!all(isfinite(screenCur)) || !all(isfinite(screenPrev)))
    {
        return (float2)0.0;
    }

    return screenPrev - screenCur;
}

bool computeVirtualCameraMotion(const int2 pix, const float2 renderSizeF, const float virtualDepth, out float2 outCamMotion)
{
    const float2 uv = (float2(pix) + 0.5) / renderSizeF;
    const float3 rayDir = getRayDir(uv);
    const float3 virtualPos = globalUniform.cameraPosition.xyz + rayDir * virtualDepth;
    const float4 viewCur = mul(globalUniform.view, float4(virtualPos, 1.0));
    const float4 viewPrev = mul(globalUniform.viewPrev, float4(virtualPos, 1.0));
    const float4 clipCur = mul(globalUniform.projection, viewCur);
    const float4 clipPrev = mul(globalUniform.projectionPrev, viewPrev);

    if (clipCur.w <= 1e-4 || clipPrev.w <= 1e-4)
    {
        outCamMotion = (float2)0.0;
        return false;
    }

    const float2 curUV = (clipCur.xy / clipCur.w) * 0.5 + 0.5;
    const float2 prevUV = (clipPrev.xy / clipPrev.w) * 0.5 + 0.5;
    if (!all(isfinite(curUV)) || !all(isfinite(prevUV)))
    {
        outCamMotion = (float2)0.0;
        return false;
    }

    outCamMotion = prevUV - curUV;
    return true;
}

float2 loadSafeCbMotion(const int2 cbPix)
{
    const float2 m = framebufMotion_Sampled.Load(int3(cbPix, 0)).rg;
    return all(isfinite(m)) ? m : (float2)0.0;
}

float2 computePixelVelocity(const int2 pix, const int2 renderSize, const float2 displaySize)
{
    if (globalUniform.restirParams.z != 0u || push.intensity <= 0.0 || push.maxBlurRadiusPx <= 0.0)
    {
        return (float2)0.0;
    }

    const float2 renderSizeF = float2(renderSize);
    const int2 cbPix = getCheckerboardPix(pix);

    float2 totalMotion = framebufMotionDlss_Sampled.Load(int3(pix, 0)).rg;
    if (!all(isfinite(totalMotion)))
    {
        totalMotion = (float2)0.0;
    }

    const float depth = abs(framebufDepthWorld_Sampled.Load(int3(cbPix, 0)).r);
    const float4 surfacePos = framebufSurfacePosition_Sampled.Load(int3(cbPix, 0));
    const float throughputAlpha = framebufThroughput_Sampled.Load(int3(cbPix, 0)).a;
    const bool validSurfacePos =
        all(isfinite(surfacePos.xyz)) &&
        max(abs(surfacePos.x), max(abs(surfacePos.y), abs(surfacePos.z))) < (SURFACE_POSITION_INCORRECT - 1.0);
    const bool isSky = isSkyPix(cbPix) || !isfinite(depth) || depth <= 0.0 || depth > globalUniform.rayLength || !validSurfacePos;
    const bool isDeltaReflRefr = isfinite(throughputAlpha) && abs(throughputAlpha) > 0.5;

    float2 objMotion = (float2)0.0;
    float2 camMotion = (float2)0.0;

    if (isDeltaReflRefr)
    {
        if (throughputAlpha > 0.5)
        {
            const int2 pairPix = int2(pix.x ^ 1, pix.y);
            if (pairPix.x < renderSize.x)
            {
                const int2 evenPix = (isRegularPixOdd(pix) == 0) ? pix : pairPix;
                const int2 oddPix  = (isRegularPixOdd(pix) != 0) ? pix : pairPix;
                const float2 evenMotion = loadSafeCbMotion(getCheckerboardPix(evenPix));
                const float2 oddMotion  = loadSafeCbMotion(getCheckerboardPix(oddPix));
                const float mvDiffPx = length((evenMotion - oddMotion) * renderSizeF);
                const float layerAgreement = 1.0 - smoothstep(0.5, 3.0, mvDiffPx);
                camMotion = totalMotion * layerAgreement;
            }
            else
            {
                camMotion = totalMotion;
            }
        }
        else if (isSky)
        {
            if (push.cameraMotionScale > 0.0)
            {
                camMotion = computeSkyCameraMotion(pix, renderSizeF);
            }
        }
        else
        {
            const uint instCustomIndex = asuint(surfacePos.w);
            const bool isFirstPerson = (instCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON) != 0u;
            const bool isViewer = (instCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON_VIEWER) != 0u;
            if (isFirstPerson && push.blurFirstPersonWeapon == 0u)
            {
                return (float2)0.0;
            }

            if (isViewer)
            {
                camMotion = totalMotion;
            }
            else
            {
                float2 virtualCamMotion = (float2)0.0;
                if (computeVirtualCameraMotion(pix, renderSizeF, depth, virtualCamMotion))
                {
                    camMotion = virtualCamMotion;
                    objMotion = totalMotion - virtualCamMotion;
                }
                else
                {
                    camMotion = totalMotion;
                }
            }
        }
    }
    else if (isSky)
    {
        if (push.cameraMotionScale > 0.0)
        {
            camMotion = computeSkyCameraMotion(pix, renderSizeF);
        }
    }
    else
    {
        const uint instCustomIndex = asuint(surfacePos.w);
        const bool isFirstPerson = (instCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON) != 0u;
        if (isFirstPerson)
        {
            if (push.blurFirstPersonWeapon == 0u)
            {
                return (float2)0.0;
            }
            objMotion = totalMotion;
        }
        else
        {
            const float4 viewCur = mul(globalUniform.view, float4(surfacePos.xyz, 1.0));
            const float4 viewPrev = mul(globalUniform.viewPrev, float4(surfacePos.xyz, 1.0));
            const float4 clipCur = mul(globalUniform.projection, viewCur);
            const float4 clipPrev = mul(globalUniform.projectionPrev, viewPrev);

            if (clipCur.w <= 1e-4 || clipPrev.w <= 1e-4)
            {
                return (float2)0.0;
            }

            const float2 curUV = (clipCur.xy / clipCur.w) * 0.5 + 0.5;
            const float2 prevUV = (clipPrev.xy / clipPrev.w) * 0.5 + 0.5;
            if (!all(isfinite(curUV)) || !all(isfinite(prevUV)))
            {
                return (float2)0.0;
            }

            camMotion = prevUV - curUV;
            objMotion = totalMotion - camMotion;
        }
    }

    objMotion *= smoothstep(0.25, 0.75, length(objMotion * renderSizeF));

    float2 vel = (objMotion + camMotion * push.cameraMotionScale) * (push.intensity * 0.5);
    if (!all(isfinite(vel)))
    {
        return (float2)0.0;
    }

    if (isDeltaReflRefr)
    {
        const float maxTotalPx = length(totalMotion * displaySize) * max(1.0, push.cameraMotionScale) * (push.intensity * 0.5);
        const float curVelPx = length(vel * displaySize);
        if (curVelPx > maxTotalPx && curVelPx > 1e-6)
        {
            vel *= maxTotalPx / curVelPx;
        }
    }

    const float2 velPx = vel * displaySize;
    const float velLenPx = length(velPx);
    if (velLenPx > push.maxBlurRadiusPx && velLenPx > 1e-6)
    {
        vel = (velPx * (push.maxBlurRadiusPx / velLenPx)) / displaySize;
    }

    return vel;
}

[numthreads(16, 16, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID,
          uint3 groupID : SV_GroupID,
          uint groupIndex : SV_GroupIndex)
{
    uint texW = 0u;
    uint texH = 0u;
    objectVelocityTex.GetDimensions(texW, texH);

    const int2 renderSize = int2((int)texW, (int)texH);
    const int2 pix = int2(dispatchThreadID.xy);
    const bool valid = (pix.x < renderSize.x) && (pix.y < renderSize.y) && (renderSize.x > 0) && (renderSize.y > 0);

    const float2 displaySize =
        (globalUniform.upscaledRenderWidth > 0.0 && globalUniform.upscaledRenderHeight > 0.0)
            ? float2(globalUniform.upscaledRenderWidth, globalUniform.upscaledRenderHeight)
            : float2(max(renderSize.x, 1), max(renderSize.y, 1));

    float2 vel = (float2)0.0;
    if (valid)
    {
        vel = computePixelVelocity(pix, renderSize, displaySize);
        objectVelocityTex[pix] = vel;
    }

    s_TileVel[groupIndex] = vel;
    s_TileSpeedSq[groupIndex] = dot(vel * displaySize, vel * displaySize);
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 128u; stride > 0u; stride >>= 1u)
    {
        if (groupIndex < stride)
        {
            if (s_TileSpeedSq[groupIndex + stride] > s_TileSpeedSq[groupIndex])
            {
                s_TileSpeedSq[groupIndex] = s_TileSpeedSq[groupIndex + stride];
                s_TileVel[groupIndex] = s_TileVel[groupIndex + stride];
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (groupIndex == 0u)
    {
        uint tileW = 0u;
        uint tileH = 0u;
        tileMaxTex.GetDimensions(tileW, tileH);
        if (groupID.x < tileW && groupID.y < tileH)
        {
            tileMaxTex[groupID.xy] = s_TileVel[0];
        }
    }
}
