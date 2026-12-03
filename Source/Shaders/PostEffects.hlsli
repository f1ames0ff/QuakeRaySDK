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

#ifndef POST_EFFECTS_HLSLI_
#define POST_EFFECTS_HLSLI_

#include "ShaderCommonHLSLFunc.hlsli"
#include "Exposure.hlsli"
#include "ColorCompositing.hlsli"

#define POST_EFFECTS_EPSILON 1e-4
#define POST_EFFECTS_MAX_RADIANCE 60000.0

float postEffectsExtractExposure()
{
    const float rawLum = (isfinite(tonemapping[0].adaptedLuminance) && tonemapping[0].adaptedLuminance > 0.0)
        ? tonemapping[0].adaptedLuminance
        : tonemapping[0].avgLuminance;
    const float safeLum = (isnan(rawLum) || isinf(rawLum)) ? 0.18 : clamp(rawLum, 0.15, 0.30);
    const float safeBias = isfinite(tonemapping[0].tmExposureBias)
        ? clamp(tonemapping[0].tmExposureBias, -16.0, 16.0)
        : 0.0;
    return (0.18 / safeLum) * exp2(safeBias);
}

float3 postEffectsSanitize(float3 color)
{
    return colorLimitPreserveHue(color, POST_EFFECTS_MAX_RADIANCE);
}

float postEffectsSoftKneeWeight(float luminance, float threshold, float knee)
{
    if (knee <= 0.0)
    {
        return max(luminance - threshold, 0.0) / max(luminance, POST_EFFECTS_EPSILON);
    }

    const float k = max(threshold * knee, POST_EFFECTS_EPSILON);
    const float q = clamp(luminance - threshold + k, 0.0, 2.0 * k);
    const float soft = q * q / (4.0 * k + POST_EFFECTS_EPSILON);
    return max(luminance - threshold, soft) / max(luminance, POST_EFFECTS_EPSILON);
}

float3 postEffectsExtract(float3 color, float threshold, float knee)
{
    const float luminance = getLuminance(color);
    const float weight = postEffectsSoftKneeWeight(luminance, threshold, knee);
    return color * weight;
}

float3 bloomPrefilterExtractExposed(float3 color, float threshold, float knee, float exposure)
{
    const float3 c = postEffectsSanitize(color) * exposure;
    const float lum = knee > 0.0
        ? lerp(getLuminance(c), colorPeak(c), 0.25)
        : getLuminance(c);
    const float weight = postEffectsSoftKneeWeight(lum, threshold, knee);
    float3 extracted = c * weight;
    const float excess = max(lum - 64.0, 0.0);
    extracted /= (1.0 + excess / 256.0);
    return postEffectsSanitize(extracted);
}

float3 bloomPrefilterExtract(float3 color, float threshold, float knee)
{
    const float exposure = max(postEffectsExtractExposure(), POST_EFFECTS_EPSILON);
    return postEffectsSanitize(bloomPrefilterExtractExposed(color, threshold, knee, exposure) / exposure);
}

float3 postEffectsExtractWithExposure(float3 color, float threshold, float knee)
{
    const float exposure = postEffectsExtractExposure();
    const float3 bright = postEffectsExtract(postEffectsSanitize(color) * exposure, threshold, knee);
    return postEffectsSanitize(bright / exposure);
}

float3 postEffectsDownsampleBox4(Texture2D<float4> source, SamplerState sourceSampler, float2 uv, float2 destinationTexelSize)
{
    const float2 offset = destinationTexelSize * 0.5;

    float3 sum = source.SampleLevel(sourceSampler, uv + float2(-offset.x, -offset.y), 0).rgb * 0.25;
    sum += source.SampleLevel(sourceSampler, uv + float2(offset.x, -offset.y), 0).rgb * 0.25;
    sum += source.SampleLevel(sourceSampler, uv + float2(-offset.x, offset.y), 0).rgb * 0.25;
    sum += source.SampleLevel(sourceSampler, uv + float2(offset.x, offset.y), 0).rgb * 0.25;

    return postEffectsSanitize(sum);
}

struct PostEffectsDownsampleQuads
{
    float3 center;
    float3 topLeft;
    float3 topRight;
    float3 bottomLeft;
    float3 bottomRight;
};

static const float2 kPostEffectsDownsample13Offsets[13] = {
    float2(-2.0, -2.0),
    float2( 0.0, -2.0),
    float2( 2.0, -2.0),
    float2(-1.0, -1.0),
    float2( 1.0, -1.0),
    float2(-2.0,  0.0),
    float2( 0.0,  0.0),
    float2( 2.0,  0.0),
    float2(-1.0,  1.0),
    float2( 1.0,  1.0),
    float2(-2.0,  2.0),
    float2( 0.0,  2.0),
    float2( 2.0,  2.0),
};

PostEffectsDownsampleQuads postEffectsBuildDownsampleQuads(const float3 taps[13])
{
    PostEffectsDownsampleQuads quads;
    quads.center = (taps[3] + taps[4] + taps[8] + taps[9]) * 0.25;
    quads.topLeft = (taps[0] + taps[1] + taps[5] + taps[6]) * 0.25;
    quads.topRight = (taps[1] + taps[2] + taps[6] + taps[7]) * 0.25;
    quads.bottomLeft = (taps[5] + taps[6] + taps[10] + taps[11]) * 0.25;
    quads.bottomRight = (taps[6] + taps[7] + taps[11] + taps[12]) * 0.25;

    return quads;
}

PostEffectsDownsampleQuads postEffectsSampleDownsampleQuads(Texture2D<float4> source, SamplerState sourceSampler, float2 uv, float2 sourceTexelSize)
{
    float3 taps[13];
    [unroll]
    for (int i = 0; i < 13; ++i)
    {
        taps[i] = postEffectsSanitize(
            source.SampleLevel(sourceSampler, uv + kPostEffectsDownsample13Offsets[i] * sourceTexelSize, 0).rgb);
    }

    return postEffectsBuildDownsampleQuads(taps);
}

float postEffectsKarisWeight(float3 quadAvg)
{
    return 1.0 / (1.0 + max(getLuminance(quadAvg), 0.0) * 0.08);
}

float3 postEffectsCombineKarisQuads(PostEffectsDownsampleQuads quads)
{
    const float wCenter = 0.5 * postEffectsKarisWeight(quads.center);
    const float wTopLeft = 0.125 * postEffectsKarisWeight(quads.topLeft);
    const float wTopRight = 0.125 * postEffectsKarisWeight(quads.topRight);
    const float wBottomLeft = 0.125 * postEffectsKarisWeight(quads.bottomLeft);
    const float wBottomRight = 0.125 * postEffectsKarisWeight(quads.bottomRight);

    const float weightSum = max(wCenter + wTopLeft + wTopRight + wBottomLeft + wBottomRight, POST_EFFECTS_EPSILON);
    const float3 numerator = quads.center * wCenter +
                             quads.topLeft * wTopLeft +
                             quads.topRight * wTopRight +
                             quads.bottomLeft * wBottomLeft +
                             quads.bottomRight * wBottomRight;

    return postEffectsSanitize(numerator / weightSum);
}

float3 postEffectsDownsample13(Texture2D<float4> source, SamplerState sourceSampler, float2 uv, float2 sourceTexelSize)
{
    const PostEffectsDownsampleQuads quads = postEffectsSampleDownsampleQuads(source, sourceSampler, uv, sourceTexelSize);
    const float3 result = quads.center * 0.5 +
        (quads.topLeft + quads.topRight + quads.bottomLeft + quads.bottomRight) * 0.125;

    return postEffectsSanitize(result);
}

float3 postEffectsDownsample13Karis(Texture2D<float4> source, SamplerState sourceSampler, float2 uv, float2 sourceTexelSize)
{
    return postEffectsCombineKarisQuads(
        postEffectsSampleDownsampleQuads(source, sourceSampler, uv, sourceTexelSize));
}

float3 postEffectsTent9(Texture2D<float4> source, SamplerState sourceSampler, float2 uv, float2 sourceTexelSize)
{
    const float2 offset = sourceTexelSize;

    float3 sum = source.SampleLevel(sourceSampler, uv + float2(-offset.x, -offset.y), 0).rgb * 0.0625;
    sum += source.SampleLevel(sourceSampler, uv + float2(offset.x, -offset.y), 0).rgb * 0.0625;
    sum += source.SampleLevel(sourceSampler, uv + float2(-offset.x, offset.y), 0).rgb * 0.0625;
    sum += source.SampleLevel(sourceSampler, uv + float2(offset.x, offset.y), 0).rgb * 0.0625;
    sum += source.SampleLevel(sourceSampler, uv + float2(-offset.x, 0.0), 0).rgb * 0.125;
    sum += source.SampleLevel(sourceSampler, uv + float2(offset.x, 0.0), 0).rgb * 0.125;
    sum += source.SampleLevel(sourceSampler, uv + float2(0.0, -offset.y), 0).rgb * 0.125;
    sum += source.SampleLevel(sourceSampler, uv + float2(0.0, offset.y), 0).rgb * 0.125;
    sum += source.SampleLevel(sourceSampler, uv, 0).rgb * 0.25;

    return postEffectsSanitize(sum);
}

#endif
