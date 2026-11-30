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

bool sampleIsSkyRegPix(int2 regPix, uint2 skySize)
{
    if (skySize.x <= 1u && skySize.y <= 1u)
    {
        return lensFlareIsSky.Load(int3(0, 0, 0)).r != 0u;
    }

    const int2 maxReg = int2(max((int)skySize.x - 1, 0), max((int)skySize.y - 1, 0));
    const int2 clamped = clamp(regPix, int2(0, 0), maxReg);
    const int sep = int(skySize.x) / 2;
    const int isOdd = (clamped.x + (clamped.y & 1)) & 1;
    const int2 cbPix = int2(isOdd * sep + clamped.x / 2, clamped.y);
    return lensFlareIsSky.Load(int3(cbPix, 0)).r != 0u;
}

float3 sampleSkyOnlyDownsample13Karis(float2 uv, float2 sourceTexelSize, uint2 sourceSize, uint2 skySize)
{
    const int2 maxSrc = int2(max((int)sourceSize.x - 1, 0), max((int)sourceSize.y - 1, 0));
    const float2 srcScale = float2(max(sourceSize.x, 1u), max(sourceSize.y, 1u));
    const float2 skyScale = float2(max(skySize.x, 1u), max(skySize.y, 1u));
    const float2 halfTexel = sourceTexelSize * 0.5;

    float3 taps[13];
    [unroll]
    for (int i = 0; i < 13; ++i)
    {
        const float2 tapUv = clamp(uv + kPostEffectsDownsample13Offsets[i] * sourceTexelSize,
                                   halfTexel, 1.0 - halfTexel);
        const int2 srcPix = clamp(int2(floor(tapUv * srcScale)), int2(0, 0), maxSrc);
        const int2 skyPix = int2(floor(((float2)srcPix + 0.5) * sourceTexelSize * skyScale));
        if (sampleIsSkyRegPix(skyPix, skySize))
        {
            const float2 exactUv = ((float2)srcPix + 0.5) * sourceTexelSize;
            taps[i] = postEffectsSanitize(
                lensFlareExtractSource.SampleLevel(lensFlareExtractSource_Sampler, exactUv, 0).rgb);
        }
        else
        {
            taps[i] = (float3)0.0;
        }
    }

    return postEffectsCombineKarisQuads(postEffectsBuildDownsampleQuads(taps));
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

    uint skyW = 0u;
    uint skyH = 0u;
    lensFlareIsSky.GetDimensions(skyW, skyH);

    const float2 uv = ((float2)pixel + 0.5) / float2(width, height);
    const float2 sourceTexelSize = 1.0 / float2(max(sourceWidth, 1u), max(sourceHeight, 1u));
    const float3 raw = sampleSkyOnlyDownsample13Karis(
        uv, sourceTexelSize, uint2(sourceWidth, sourceHeight), uint2(skyW, skyH));

    const float flareExposure = computeFlareExposure(
        tonemapping[0].avgLuminance, push.minAvgLum, push.maxAvgLum);
    const float3 exposed = postEffectsSanitize(raw) * flareExposure;
    const float lum = getLuminance(exposed);

    const float threshold = max(push.threshold, 0.0);
    const float knee = saturate(push.knee);
    const float sunThreshold = max(threshold * 1.5, threshold + 2.0);
    const float sunWeight = saturate(postEffectsSoftKneeWeight(lum, sunThreshold, knee));
    const float3 sunRaw = exposed * sunWeight;
    const float sunRolloff = 1.0 / (1.0 + getLuminance(sunRaw) * 0.008);

    const float3 sunColor = postEffectsSanitize((sunRaw * sunRolloff) / flareExposure);
    const float3 blindingColor = postEffectsSanitize(sunColor * 1.25);

    lensFlareLampOut[pixel] = float4(0.0, 0.0, 0.0, 1.0);
    lensFlareSunOut[pixel] = float4(sunColor, 1.0);
    lensFlareBlindingOut[pixel] = float4(blindingColor, 1.0);
}
