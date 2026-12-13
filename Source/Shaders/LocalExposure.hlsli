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

#ifndef LOCAL_EXPOSURE_HLSLI_
#define LOCAL_EXPOSURE_HLSLI_

float localExposureLogLuminance(float3 color)
{
    if (any(isnan(color)) || any(isinf(color)))
    {
        return log2(1e-4);
    }
    return log2(max(dot(max(color, 0.0), float3(0.2126, 0.7152, 0.0722)), 1e-4));
}

// Isotropic 8-octant ring weights (inner cardinal at 0.38*R, outer diagonal at 1.0*R),
// preserving exact 1 : 5.9933 : 1.0827 center:inner:outer energy ratios with precomputed
// Gaussian spatial weights (spatialSigma = 0.5) and exp2 range weights (rangeSigma = 1.25).
static const float kLocalExposureInnerWeight = 1.49832405; // 2 * exp(-0.5 * 0.38^2 / 0.25)
static const float kLocalExposureOuterWeight = 0.27067057; // 2 * exp(-0.5 * 1.0^2  / 0.25)
static const float kLocalExposureRangeExp2Scale = -0.46166241; // (-0.5 / 1.25^2) * log2(e)

static const float2 kLocalExposureInnerRingDirs[4] = {
    float2( 1.0,  0.0),
    float2( 0.0,  1.0),
    float2(-1.0,  0.0),
    float2( 0.0, -1.0)
};

static const float2 kLocalExposureOuterRingDirs[4] = {
    float2( 0.70710678,  0.70710678),
    float2(-0.70710678,  0.70710678),
    float2(-0.70710678, -0.70710678),
    float2( 0.70710678, -0.70710678)
};

void localExposureAccumulateTap(Texture2D<float4> source, SamplerState sourceSampler,
                                float2 uv, float2 inverseSize, float2 offsetPx,
                                float spatialWeight, float centerLogLuminance,
                                inout float sum, inout float totalWeight)
{
    const float2 halfTexel = min(0.5 * inverseSize, (float2)0.5);
    const float2 sampleUv = clamp(uv + offsetPx * inverseSize, halfTexel, (float2)1.0 - halfTexel);
    const float value = localExposureLogLuminance(source.SampleLevel(sourceSampler, sampleUv, 0.0).rgb);
    const float difference = value - centerLogLuminance;
    const float range = exp2((difference * difference) * kLocalExposureRangeExp2Scale);
    const float weight = spatialWeight * range;
    sum += value * weight;
    totalWeight += weight;
}

float localExposureCorrectionWithCenter(Texture2D<float4> source, SamplerState sourceSampler,
                                        float2 uv, float2 inverseSize, float adaptedLuminance,
                                        float3 centerColor)
{
    const float center = localExposureLogLuminance(centerColor);
    const float radiusPx = clamp(0.016 / max(inverseSize.y, 1e-6), 2.5, 128.0);
    const float innerScale = 0.38;
    float sum = center;
    float totalWeight = 1.0;

    [unroll]
    for (int i = 0; i < 4; i++)
    {
        localExposureAccumulateTap(source, sourceSampler, uv, inverseSize,
                                   kLocalExposureInnerRingDirs[i] * (radiusPx * innerScale),
                                   kLocalExposureInnerWeight, center, sum, totalWeight);
    }

    [unroll]
    for (int j = 0; j < 4; j++)
    {
        localExposureAccumulateTap(source, sourceSampler, uv, inverseSize,
                                   kLocalExposureOuterRingDirs[j] * radiusPx,
                                   kLocalExposureOuterWeight, center, sum, totalWeight);
    }

    const float localLuminance = sum / max(totalWeight, 1e-4);
    const float safeAdapted = isfinite(adaptedLuminance) ? max(adaptedLuminance, 1e-4) : 1e-4;
    const float target = log2(safeAdapted);
    return clamp(target - localLuminance, -1.0, 1.0);
}

float localExposureCorrection(Texture2D<float4> source, SamplerState sourceSampler,
                              float2 uv, float2 inverseSize, float adaptedLuminance)
{
    const float2 halfTexel = min(0.5 * inverseSize, (float2)0.5);
    const float2 centerUv = clamp(uv, halfTexel, (float2)1.0 - halfTexel);
    const float3 centerColor = source.SampleLevel(sourceSampler, centerUv, 0.0).rgb;
    return localExposureCorrectionWithCenter(source, sourceSampler, uv, inverseSize, adaptedLuminance, centerColor);
}

#endif
