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

#ifndef NEAR_DOF_HLSLI_
#define NEAR_DOF_HLSLI_

#include "../Generated/ShaderCommonHLSL.hlsli"

int2 nearDofCheckerboardPix(int2 pix, int width)
{
    return int2(((pix.x + pix.y % 2) % 2) * (width / 2) + pix.x / 2, pix.y);
}

bool nearDofIsWeapon(Texture2D<float4> surface, int2 pix, int width)
{
    const uint flags = asuint(surface.Load(int3(nearDofCheckerboardPix(pix, width), 0)).w);
    return (flags & INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON) != 0u;
}

float nearDofRadius(float depth, float strength, float focusDistance, float maxRadius)
{
    if (!isfinite(depth) || depth <= 0.0 || focusDistance <= 0.0)
    {
        return 0.0;
    }

    return saturate(strength) * max(maxRadius, 0.0) * saturate(1.0 - depth / focusDistance);
}

float nearDofIgn(const int2 pix)
{
    const float3 magic = float3(0.06711056, 0.00583715, 52.9829189);
    return frac(magic.z * frac(dot(float2(pix) + 0.5, magic.xy)));
}

float3 nearDofFilter(Texture2D<float4> source, Texture2D<float4> depthTexture,
                     Texture2D<float4> surface, int2 pix, float axisFactor,
                     float strength, float focusDistance, float maxRadius)
{
    uint width;
    uint height;
    source.GetDimensions(width, height);
    pix = clamp(pix, int2(0, 0), int2(width - 1, height - 1));
    const float3 rawCenter = source.Load(int3(pix, 0)).rgb;
    const bool centerValid = all(isfinite(rawCenter));
    const float3 center = centerValid ? max(rawCenter, (float3)0.0) : (float3)0.0;
    if (strength <= 0.0 || !nearDofIsWeapon(surface, pix, int(width)))
    {
        return center;
    }

    const float resScale = (height >= 256u) ? (float(height) / 1080.0) : 1.0;
    const float depth = depthTexture.Load(int3(nearDofCheckerboardPix(pix, int(width)), 0)).r;
    const float radius = nearDofRadius(depth * axisFactor, strength, focusDistance, maxRadius * resScale);
    if (radius <= 1e-4)
    {
        return center;
    }

    static const float GOLDEN_ANGLE = 2.39996323;
    static const float TWO_PI = 6.28318530718;
    const uint tapCount = (uint)clamp(radius * 2.0 + 8.0, 16.0, 48.0);
    const float ign = nearDofIgn(pix);
    float3 sum = center;
    float weightSum = centerValid ? 1.0 : 0.0;
    for (uint i = 0; i < tapCount; i++)
    {
        const float radial = sqrt(((float)i + 0.5) / (float)tapCount);
        const float radialWeight = exp(-2.0 * radial * radial);
        const float theta = float(i) * GOLDEN_ANGLE + ign * TWO_PI;
        const float2 samplePosition = float2(pix) + float2(cos(theta), sin(theta)) * radial * radius;
        const int2 basePix = int2(floor(samplePosition));
        const float2 fraction = frac(samplePosition);
        for (int y = 0; y < 2; y++)
        {
            const float wy = (y == 0) ? (1.0 - fraction.y) : fraction.y;
            if (wy <= 0.0)
            {
                continue;
            }
            for (int x = 0; x < 2; x++)
            {
                const float wx = (x == 0) ? (1.0 - fraction.x) : fraction.x;
                if (wx <= 0.0)
                {
                    continue;
                }
                const int2 samplePix = basePix + int2(x, y);
                if (any(samplePix < 0) || any(samplePix >= int2(width, height)))
                {
                    continue;
                }

                const int2 cbPix = nearDofCheckerboardPix(samplePix, int(width));
                if ((asuint(surface.Load(int3(cbPix, 0)).w) & INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON) == 0u)
                {
                    continue;
                }

                const float sampleDepth = depthTexture.Load(int3(cbPix, 0)).r;
                if (!isfinite(sampleDepth) || sampleDepth <= 0.0 || sampleDepth * axisFactor >= focusDistance)
                {
                    continue;
                }

                const float3 tap = source.Load(int3(samplePix, 0)).rgb;
                if (!all(isfinite(tap)))
                {
                    continue;
                }

                const float weight = radialWeight * wx * wy;
                sum += max(tap, (float3)0.0) * weight;
                weightSum += weight;
            }
        }
    }

    return weightSum > 0.0 ? (sum / weightSum) : center;
}

#endif
