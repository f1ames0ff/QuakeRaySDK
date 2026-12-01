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

#include "ColorCompositing.hlsli"

[[vk::binding(0, 0)]] Texture2D<float4> lensFlareBlurSource;
[[vk::binding(1, 0)]] SamplerState lensFlareBlurSource_Sampler;
[[vk::binding(0, 1), vk::image_format("rgba16f")]] RWTexture2D<float4> lensFlareBlurDest;

struct LensFlareBlurPush_BT
{
    uint mode;
    float stepScale;
    float param0;
    float param1;
};

[[vk::push_constant]] ConstantBuffer<LensFlareBlurPush_BT> push;

float3 sanitizeBlurColor(float3 color)
{
    if (any(isnan(color)) || any(isinf(color)))
    {
        return (float3)0.0;
    }
    return colorLimitPreserveHue(max(color, (float3)0.0), 60000.0);
}

float3 sampleSourceColor(float2 uv,
                         float2 sourceTexelSize,
                         bool blindingWeighted,
                         float centerExclusion,
                         float aspect)
{
    const float2 halfTexel = sourceTexelSize * 0.5;
    const float2 clampedUv = clamp(uv, halfTexel, 1.0 - halfTexel);
    const float4 sampleVal = lensFlareBlurSource.SampleLevel(
        lensFlareBlurSource_Sampler, clampedUv, 0);
    const float3 clean = sanitizeBlurColor(sampleVal.rgb);
    if (!blindingWeighted)
    {
        return clean;
    }

    const float lensAspect = max(aspect, 1e-4);
    const float safeAspect = max(aspect, 1.0);
    const float2 lens = float2((clampedUv.x - 0.5) * lensAspect, clampedUv.y - 0.5) * 2.0;
    const float rSrc = length(lens);

    float radialMask = 1.0;
    if (centerExclusion > 1e-4 && aspect > 1e-4)
    {
        const float inner = max(centerExclusion * 0.5, 0.0);
        const float outer = max(centerExclusion, inner + 1e-4);
        radialMask *= smoothstep(inner, outer, rSrc);
    }
    if (aspect > 1e-4)
    {
        const float maxR = length(float2(safeAspect, 1.0)) * 0.98;
        radialMask *= 1.0 - smoothstep(maxR * 0.88, maxR, rSrc);
    }

    return clean * (saturate(sampleVal.a) * radialMask);
}

float3 runDownsample13(float2 uv,
                       float2 sourceTexelSize,
                       bool blindingWeighted,
                       float centerExclusion,
                       float aspect)
{
    const float3 a = sampleSourceColor(uv + float2(-2.0, -2.0) * sourceTexelSize, sourceTexelSize, blindingWeighted, centerExclusion, aspect);
    const float3 b = sampleSourceColor(uv + float2( 0.0, -2.0) * sourceTexelSize, sourceTexelSize, blindingWeighted, centerExclusion, aspect);
    const float3 c = sampleSourceColor(uv + float2( 2.0, -2.0) * sourceTexelSize, sourceTexelSize, blindingWeighted, centerExclusion, aspect);

    const float3 d = sampleSourceColor(uv + float2(-1.0, -1.0) * sourceTexelSize, sourceTexelSize, blindingWeighted, centerExclusion, aspect);
    const float3 e = sampleSourceColor(uv + float2( 1.0, -1.0) * sourceTexelSize, sourceTexelSize, blindingWeighted, centerExclusion, aspect);

    const float3 f = sampleSourceColor(uv + float2(-2.0,  0.0) * sourceTexelSize, sourceTexelSize, blindingWeighted, centerExclusion, aspect);
    const float3 g = sampleSourceColor(uv, sourceTexelSize, blindingWeighted, centerExclusion, aspect);
    const float3 h = sampleSourceColor(uv + float2( 2.0,  0.0) * sourceTexelSize, sourceTexelSize, blindingWeighted, centerExclusion, aspect);

    const float3 i = sampleSourceColor(uv + float2(-1.0,  1.0) * sourceTexelSize, sourceTexelSize, blindingWeighted, centerExclusion, aspect);
    const float3 j = sampleSourceColor(uv + float2( 1.0,  1.0) * sourceTexelSize, sourceTexelSize, blindingWeighted, centerExclusion, aspect);

    const float3 k = sampleSourceColor(uv + float2(-2.0,  2.0) * sourceTexelSize, sourceTexelSize, blindingWeighted, centerExclusion, aspect);
    const float3 l = sampleSourceColor(uv + float2( 0.0,  2.0) * sourceTexelSize, sourceTexelSize, blindingWeighted, centerExclusion, aspect);
    const float3 m = sampleSourceColor(uv + float2( 2.0,  2.0) * sourceTexelSize, sourceTexelSize, blindingWeighted, centerExclusion, aspect);

    const float3 center = (d + e + i + j) * 0.25;
    const float3 topLeft = (a + b + f + g) * 0.25;
    const float3 topRight = (b + c + g + h) * 0.25;
    const float3 bottomLeft = (f + g + k + l) * 0.25;
    const float3 bottomRight = (g + h + l + m) * 0.25;

    return center * 0.5 + (topLeft + topRight + bottomLeft + bottomRight) * 0.125;
}

float3 runGaussianBlur(float2 uv, float2 sourceTexelSize, uint axis, float stepScale)
{
    static const float kWeights[5] = { 0.204162, 0.180174, 0.123832, 0.066282, 0.027631 };

    const float2 axisStep =
        (axis == 0u ? float2(sourceTexelSize.x, 0.0) : float2(0.0, sourceTexelSize.y)) *
        max(stepScale, 0.1);

    float3 sum = sampleSourceColor(uv, sourceTexelSize, false, 0.0, 0.0) * kWeights[0];
    [unroll]
    for (int i = 1; i < 5; ++i)
    {
        const float2 delta = axisStep * (float)i;
        const float3 pos = sampleSourceColor(uv + delta, sourceTexelSize, false, 0.0, 0.0);
        const float3 neg = sampleSourceColor(uv - delta, sourceTexelSize, false, 0.0, 0.0);
        sum += (pos + neg) * kWeights[i];
    }
    return sum;
}

float3 sampleStreakTap(float2 uv, float2 sourceTexelSize, bool verticalPrefilter)
{
    if (!verticalPrefilter)
    {
        return sampleSourceColor(uv, sourceTexelSize, false, 0.0, 0.0);
    }

    const float3 top = sampleSourceColor(uv - float2(0.0, sourceTexelSize.y), sourceTexelSize, false, 0.0, 0.0);
    const float3 mid = sampleSourceColor(uv, sourceTexelSize, false, 0.0, 0.0);
    const float3 bot = sampleSourceColor(uv + float2(0.0, sourceTexelSize.y), sourceTexelSize, false, 0.0, 0.0);
    return top * 0.25 + mid * 0.5 + bot * 0.25;
}

float3 runKawaseHorizontalStreak(float2 uv,
                                 float2 sourceTexelSize,
                                 float stepScale,
                                 float attenuation,
                                 float refStride)
{
    const float atten = clamp(attenuation, 0.1, 0.99);
    const float safeStep = max(stepScale, 0.25);
    const float baseRef = refStride > 0.0 ? max(refStride, 1.0) : 1.0;
    const float strideRatio = max(safeStep / baseRef, 1.0);
    const float expScale = sqrt(strideRatio);
    const bool verticalPrefilter = (strideRatio <= 1.5);
    const float stepX = safeStep * sourceTexelSize.x;

    float3 sum = (float3)0.0;
    float weightSum = 0.0;
    [unroll]
    for (int k = -3; k <= 3; ++k)
    {
        const float ak = abs((float)k);
        const float weight = pow(atten, ak * expScale);
        const float2 sampleUv = uv + float2((float)k * stepX, 0.0);
        sum += sampleStreakTap(sampleUv, sourceTexelSize, verticalPrefilter) * weight;
        weightSum += weight;
    }

    return sum / max(weightSum, 1e-4);
}

float3 runOmniSolarStarCorona(float2 uv, float2 sourceTexelSize, float stepScale, float starAngle)
{
    const float s = max(stepScale, 0.5);
    const float maxRadius = 8.5 * s;
    const float alpha = 2.6 * s;
    const float alphaSq = alpha * alpha;

    float3 coronaSum = sampleSourceColor(uv, sourceTexelSize, false, 0.0, 0.0);
    float coronaWeight = 1.0;

    [unroll]
    for (int i = 0; i < 28; ++i)
    {
        const float t = ((float)i + 0.5) / 28.0;
        const float r = maxRadius * sqrt(t);
        const float angle = (float)i * 2.39996323;
        const float2 offset = float2(cos(angle), sin(angle)) * r * sourceTexelSize;
        const float radialWeight = 1.0 / pow(1.0 + (r * r) / alphaSq, 1.35);
        const float bladeWeight = 1.0 + 0.14 * cos(6.0 * angle + starAngle);
        const float weight = radialWeight * bladeWeight;
        coronaSum += sampleSourceColor(uv + offset, sourceTexelSize, false, 0.0, 0.0) * weight;
        coronaWeight += weight;
    }

    return coronaSum / max(coronaWeight, 1e-4);
}

[numthreads(16, 16, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    uint width;
    uint height;
    lensFlareBlurDest.GetDimensions(width, height);

    const int2 pixel = int2(dispatchThreadID.xy);
    if ((uint)pixel.x >= width || (uint)pixel.y >= height)
    {
        return;
    }

    uint sourceWidth;
    uint sourceHeight;
    lensFlareBlurSource.GetDimensions(sourceWidth, sourceHeight);

    const float2 uv = ((float2)pixel + 0.5) / float2(width, height);
    const float2 sourceTexelSize = 1.0 / float2(max(sourceWidth, 1u), max(sourceHeight, 1u));

    float3 result = (float3)0.0;
    if (push.mode == 0u || push.mode == 1u)
    {
        result = runGaussianBlur(uv, sourceTexelSize, push.mode, push.stepScale);
    }
    else if (push.mode == 2u)
    {
        result = runDownsample13(uv, sourceTexelSize, true, push.param0, push.param1);
    }
    else if (push.mode == 3u)
    {
        result = runKawaseHorizontalStreak(uv, sourceTexelSize, push.stepScale, push.param0, push.param1);
    }
    else if (push.mode == 5u)
    {
        result = runOmniSolarStarCorona(uv, sourceTexelSize, push.stepScale, push.param0 + push.param1);
    }
    else
    {
        result = runDownsample13(uv, sourceTexelSize, false, 0.0, 0.0);
    }

    lensFlareBlurDest[pixel] = float4(sanitizeBlurColor(result), 1.0);
}
