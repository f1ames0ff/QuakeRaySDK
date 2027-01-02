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

[[vk::binding(0, 2)]] Texture2D<float2> objectVelocityTex;
[[vk::binding(1, 2)]] Texture2D<float2> neighborMaxTex;
[[vk::binding(2, 2)]] SamplerState linearSampler;

struct MotionBlurApplyPush_BT
{
    uint sampleCount;
    uint pad0;
    uint pad1;
    uint pad2;
};

[[vk::push_constant]] ConstantBuffer<MotionBlurApplyPush_BT> push;

float interleavedGradientNoise(const float2 p)
{
    const float3 magic = float3(0.06711056, 0.00583715, 52.9829189);
    return frac(magic.z * frac(dot(p, magic.xy)));
}

float softDepthCompare(const float zA, const float zB)
{
    const float softExtent = clamp(0.03 * min(zA, zB), 0.04, 0.25);
    return saturate(1.0 - (zA - zB) / softExtent);
}

bool isFirstPersonWeapon(const int2 renderPix)
{
    const float4 surf = framebufSurfacePosition_Sampled.Load(int3(getCheckerboardPix(renderPix), 0));
    return surf.x != SURFACE_POSITION_INCORRECT &&
           (asuint(surf.w) & INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON) != 0u;
}

float coneWeight(const float distPx, const float speedPx)
{
    if (speedPx < 0.25)
    {
        return 0.0;
    }
    return saturate(1.0 - distPx / speedPx);
}

float cylinderWeight(const float distPx, const float speedPx)
{
    if (speedPx < 0.25)
    {
        return 0.0;
    }
    return 1.0 - smoothstep(0.95 * speedPx, 1.05 * speedPx, distPx);
}

float loadCleanDepth(const int2 renderPix)
{
    const float d = abs(framebufDepthWorld_Sampled.Load(int3(getCheckerboardPix(renderPix), 0)).r);
    if (!isfinite(d) || d <= 0.0)
    {
        return globalUniform.rayLength * 2.0;
    }
    return d;
}

float3 sanitizeColor(const float3 c)
{
    if (!all(isfinite(c)))
    {
        return (float3)0.0;
    }
    return max(c, (float3)0.0);
}

[numthreads(16, 16, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    uint upscaledW = 0u;
    uint upscaledH = 0u;
    framebufUpscaledPong.GetDimensions(upscaledW, upscaledH);

    const int2 pix = int2(dispatchThreadID.xy);
    if (pix.x >= (int)upscaledW || pix.y >= (int)upscaledH)
    {
        return;
    }

    uint renderW = 0u;
    uint renderH = 0u;
    framebufDepthWorld_Sampled.GetDimensions(renderW, renderH);

    uint tileW = 0u;
    uint tileH = 0u;
    neighborMaxTex.GetDimensions(tileW, tileH);

    if (renderW == 0u || renderH == 0u || tileW == 0u || tileH == 0u)
    {
        framebufUpscaledPong[pix] = framebufUpscaledPing_Sampled.Load(int3(pix, 0));
        return;
    }

    const float2 upscaledSizeF = float2(upscaledW, upscaledH);
    const float2 renderSizeF = float2(renderW, renderH);
    const int2 renderMaxPix = int2((int)renderW - 1, (int)renderH - 1);
    const int2 tileMaxPix = int2((int)tileW - 1, (int)tileH - 1);

    const float2 uv = (float2(pix) + 0.5) / upscaledSizeF;
    const int2 renderPix = clamp(int2(floor(uv * renderSizeF)), int2(0, 0), renderMaxPix);
    if (push.pad0 == 0u && isFirstPersonWeapon(renderPix))
    {
        framebufUpscaledPong[pix] = framebufUpscaledPing_Sampled.Load(int3(pix, 0));
        return;
    }

    const float jitter = interleavedGradientNoise(float2(pix) + 0.5);
    const float jitterY = interleavedGradientNoise(float2(pix) + float2(17.5, 31.5));
    const float2 tileJitterPx = (float2(jitter, jitterY) - 0.5) * 16.0;
    const int2 jitteredRenderPix = clamp(int2(floor(uv * renderSizeF + tileJitterPx)), int2(0, 0), renderMaxPix);
    const int2 tileCoord = clamp(jitteredRenderPix / 16, int2(0, 0), tileMaxPix);

    const float2 tileVel = neighborMaxTex.Load(int3(tileCoord, 0));
    const float tileSpeedPx = length(tileVel * upscaledSizeF);
    if (!all(isfinite(tileVel)) || tileSpeedPx < 0.5)
    {
        framebufUpscaledPong[pix] = framebufUpscaledPing_Sampled.Load(int3(pix, 0));
        return;
    }

    const float3 colorX = sanitizeColor(framebufUpscaledPing_Sampled.Load(int3(pix, 0)).rgb);

    float2 velX = objectVelocityTex.Load(int3(renderPix, 0));
    if (!all(isfinite(velX)))
    {
        velX = (float2)0.0;
    }
    const float speedX = length(velX * upscaledSizeF);
    const float velXLen = length(velX);
    const float2 velXDir = (speedX > 0.5 && velXLen > 1e-6) ? (velX / max(velXLen, 1e-6)) : float2(1.0, 0.0);
    const float zX = loadCleanDepth(renderPix);

    const uint taps = clamp(push.sampleCount, 4u, 16u);
    const uint evenCount = (taps + 1u) / 2u;
    const uint oddCount = taps / 2u;
    const float2 halfTexel = 0.5 / upscaledSizeF;
    const bool splitDirections = speedX >= 0.5;

    float weightSum = (float(taps) / 12.0) / max(speedX, 0.5);
    float3 sum = colorX * weightSum;

    for (uint i = 0u; i < taps; i++)
    {
        float t = 0.0;
        float2 dirVel = tileVel;
        if (splitDirections)
        {
            const uint pairIdx = i / 2u;
            if ((i & 1u) == 0u)
            {
                t = ((float(pairIdx) + jitter) / float(evenCount)) * 2.0 - 1.0;
                dirVel = tileVel;
            }
            else
            {
                t = ((float(pairIdx) + (1.0 - jitter)) / float(oddCount)) * 2.0 - 1.0;
                dirVel = velX;
            }
        }
        else
        {
            t = ((float(i) + jitter) / float(taps)) * 2.0 - 1.0;
            dirVel = tileVel;
        }

        const float2 sampleUV = clamp(uv + t * dirVel, halfTexel, 1.0 - halfTexel);
        const int2 sampleRenderPix = clamp(int2(floor(sampleUV * renderSizeF)), int2(0, 0), renderMaxPix);
        if (push.pad0 == 0u && isFirstPersonWeapon(sampleRenderPix))
        {
            continue;
        }

        const float2 sampleDeltaPx = (sampleUV - uv) * upscaledSizeF;
        const float distPx = length(sampleDeltaPx);
        const float dirVelLen = length(dirVel);
        const float2 fallbackDir = dirVelLen > 1e-6 ? (dirVel / max(dirVelLen, 1e-6)) : float2(1.0, 0.0);
        const float2 sampleDir = distPx > 1e-4 ? (sampleDeltaPx / max(distPx, 1e-6)) : fallbackDir;

        const float3 colorY = framebufUpscaledPing_Sampled.SampleLevel(linearSampler, sampleUV, 0).rgb;
        if (!all(isfinite(colorY)))
        {
            continue;
        }

        float2 velY = objectVelocityTex.Load(int3(sampleRenderPix, 0));
        if (!all(isfinite(velY)))
        {
            velY = (float2)0.0;
        }
        const float speedY = length(velY * upscaledSizeF);
        const float zY = loadCleanDepth(sampleRenderPix);

        const float f = softDepthCompare(zX, zY);
        const float b = softDepthCompare(zY, zX);

        const float velYLen = length(velY);
        const float dirAlignX = speedX > 0.5 ? lerp(0.25, 1.0, abs(dot(sampleDir, velXDir))) : 1.0;
        const float dirAlignY = (speedY > 0.5 && velYLen > 1e-6)
            ? lerp(0.25, 1.0, abs(dot(sampleDir, velY / max(velYLen, 1e-6))))
            : 1.0;

        const float alpha = f * coneWeight(distPx, speedX) * dirAlignX +
                            (b * coneWeight(distPx, speedY) +
                             cylinderWeight(distPx, speedY) * cylinderWeight(distPx, speedX) * 2.0) * dirAlignY;

        sum += max(colorY, (float3)0.0) * alpha;
        weightSum += alpha;
    }

    float3 result = sum / max(weightSum, 1e-5);
    if (!all(isfinite(result)))
    {
        result = colorX;
    }

    framebufUpscaledPong[pix] = float4(max(result, (float3)0.0), 1.0);
}
