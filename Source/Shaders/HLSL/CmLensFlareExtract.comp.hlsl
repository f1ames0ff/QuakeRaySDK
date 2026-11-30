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

#define DESC_SET_TONEMAPPING 1
#include "PostEffects.hlsli"

[[vk::binding(0, 0)]] Texture2D<float4> lensFlareExtractSource;
[[vk::binding(1, 0)]] SamplerState lensFlareExtractSource_Sampler;
[[vk::binding(2, 0)]] Texture2D<uint4> lensFlareIsSky;
[[vk::binding(0, 2), vk::image_format("rgba16f")]] RWTexture2D<float4> lensFlareLampOut;
[[vk::binding(1, 2), vk::image_format("rgba16f")]] RWTexture2D<float4> lensFlareSunOut;
[[vk::binding(2, 2), vk::image_format("rgba16f")]] RWTexture2D<float4> lensFlareBlindingOut;

struct LensFlareExtractPush_BT
{
    float threshold;
    float knee;
    float minAvgLum;
    float maxAvgLum;
};

[[vk::push_constant]] ConstantBuffer<LensFlareExtractPush_BT> push;

float computeFlareExposure(float rawAvgLum, float minAvgLum, float maxAvgLum)
{
    const float minLum = max(minAvgLum, 1e-4);
    const float maxLum = max(maxAvgLum, minLum);
    const float safeLum = (isnan(rawAvgLum) || isinf(rawAvgLum)) ? maxLum : rawAvgLum;
    const float clampedLum = clamp(safeLum, minLum, maxLum);
    return 0.18 / clampedLum;
}

float sampleSkyWeight(float2 uv, uint2 dstSize)
{
    uint skyW = 0u;
    uint skyH = 0u;
    lensFlareIsSky.GetDimensions(skyW, skyH);

    if (skyW <= 1u && skyH <= 1u)
    {
        return lensFlareIsSky.Load(int3(0, 0, 0)).r != 0u ? 1.0 : 0.0;
    }

    const float2 centerPix = uv * float2(skyW, skyH);
    const float2 footprintStep = max(
        float2(skyW, skyH) / float2(max(dstSize.x, 1u), max(dstSize.y, 1u)) * 0.5,
        float2(2.0, 2.0));
    const int2 maxReg = int2(max((int)skyW - 1, 0), max((int)skyH - 1, 0));
    const int sep = int(skyW) / 2;

    float skySum = 0.0;
    float centerSky = 0.0;
    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            const int2 regPix = clamp(
                int2(floor(centerPix + float2((float)dx, (float)dy) * footprintStep)),
                int2(0, 0), maxReg);
            const int isOdd = (regPix.x + (regPix.y & 1)) & 1;
            const int2 cbPix = int2(isOdd * sep + regPix.x / 2, regPix.y);
            const float isSky = lensFlareIsSky.Load(int3(cbPix, 0)).r != 0u ? 1.0 : 0.0;
            skySum += isSky;
            if (dx == 0 && dy == 0)
            {
                centerSky = isSky;
            }
        }
    }

    return max(centerSky, skySum * (1.0 / 9.0));
}

[numthreads(16, 16, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    uint width;
    uint height;
    lensFlareLampOut.GetDimensions(width, height);

    const int2 pixel = int2(dispatchThreadID.xy);
    if ((uint)pixel.x >= width || (uint)pixel.y >= height)
    {
        return;
    }

    uint sourceWidth;
    uint sourceHeight;
    lensFlareExtractSource.GetDimensions(sourceWidth, sourceHeight);

    const float2 uv = ((float2)pixel + 0.5) / float2(width, height);
    const float2 sourceTexelSize = 1.0 / float2(max(sourceWidth, 1u), max(sourceHeight, 1u));
    const float3 raw = postEffectsDownsample13Karis(
        lensFlareExtractSource, lensFlareExtractSource_Sampler, uv, sourceTexelSize);

    const float flareExposure = computeFlareExposure(
        tonemapping[0].avgLuminance, push.minAvgLum, push.maxAvgLum);
    const float3 exposed = postEffectsSanitize(raw) * flareExposure;
    const float lum = getLuminance(exposed);

    const float threshold = max(push.threshold, 0.0);
    const float knee = saturate(push.knee);
    const float tier1Weight = postEffectsSoftKneeWeight(lum, threshold, knee);
    const float3 tier1Color = exposed * tier1Weight;
    const float tier1Lum = getLuminance(tier1Color);
    const float rolloff = 1.0 / (1.0 + tier1Lum * 0.015);
    const float3 extractedColor = postEffectsSanitize((tier1Color * rolloff) / flareExposure);

    const float blindingThreshold = threshold * 2.25;
    const float blindingWeight = saturate(postEffectsSoftKneeWeight(lum, blindingThreshold, knee));
    const float3 blindingRaw = exposed * blindingWeight;
    const float blindingRolloff = 1.0 / (1.0 + getLuminance(blindingRaw) * 0.015);
    const float3 lampBlinding = postEffectsSanitize((blindingRaw * blindingRolloff) / flareExposure);

    const float sunThreshold = max(threshold * 1.5, threshold + 2.0);
    const float sunWeight = saturate(postEffectsSoftKneeWeight(lum, sunThreshold, knee));
    const float3 sunRaw = exposed * sunWeight;
    const float sunRolloff = 1.0 / (1.0 + getLuminance(sunRaw) * 0.008);

    const float skyWeight = sampleSkyWeight(uv, uint2(width, height));
    const float lampWeight = 1.0 - skyWeight;
    const float3 sunColor = postEffectsSanitize((sunRaw * sunRolloff) / flareExposure) * skyWeight;
    const float3 blindingColor = postEffectsSanitize(
        lerp(lampBlinding, sunColor * 1.25, skyWeight));

    lensFlareLampOut[pixel] = float4(extractedColor * lampWeight, 1.0);
    lensFlareSunOut[pixel] = float4(sunColor, 1.0);
    lensFlareBlindingOut[pixel] = float4(blindingColor, 1.0);
}
