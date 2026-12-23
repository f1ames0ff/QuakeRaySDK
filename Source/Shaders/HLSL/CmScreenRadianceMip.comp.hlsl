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
// Karis-weighted 2x2 (3-wide on odd source edges) HDR screen-radiance pyramid downsample
// for Wave 3 Indirect Specular cone-traced SSR. Preserves finite non-negative HDR radiance
// and propagates the .a emission/shaft cap conservatively (-1.0 when any tap is emissive,
// Karis-weighted pure scene luminance otherwise) so bright emissive fireflies cannot
// explode rough reflection lobes.

#include "Utils.hlsli"

[[vk::binding(0, 0)]] Texture2D<float4> g_inRadianceMip;
[[vk::binding(1, 0), vk::image_format("rgba16f")]] RWTexture2D<float4> g_outRadianceMip;

[numthreads(8, 8, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    uint dstW = 0u;
    uint dstH = 0u;
    g_outRadianceMip.GetDimensions(dstW, dstH);

    const int2 dstPix = int2(dispatchThreadID.xy);
    if (dstPix.x >= int(dstW) || dstPix.y >= int(dstH))
    {
        return;
    }

    uint srcW = 0u;
    uint srcH = 0u;
    g_inRadianceMip.GetDimensions(srcW, srcH);

    const int2 base = dstPix * 2;
    const bool oddX = (srcW > 1u) && ((srcW & 1u) != 0u) && (dstPix.x == int(dstW) - 1);
    const bool oddY = (srcH > 1u) && ((srcH & 1u) != 0u) && (dstPix.y == int(dstH) - 1);
    const int maxX = (srcW == 1u) ? 0 : (oddX ? 2 : 1);
    const int maxY = (srcH == 1u) ? 0 : (oddY ? 2 : 1);
    const int2 maxSrc = max(int2(int(srcW) - 1, int(srcH) - 1), int2(0, 0));

    float3 sumRgb = (float3)0.0;
    float sumW = 0.0;
    float sumNonNegA = 0.0;
    float sumNonNegW = 0.0;
    bool anyEmissive = false;

    for (int dy = 0; dy <= maxY; dy++)
    {
        const float wy = (oddY && dy == 2) ? 0.5 : 1.0;
        for (int dx = 0; dx <= maxX; dx++)
        {
            const float wx = (oddX && dx == 2) ? 0.5 : 1.0;
            const int2 s = clamp(base + int2(dx, dy), int2(0, 0), maxSrc);
            const float4 texel = g_inRadianceMip.Load(int3(s, 0));
            if (!all(isfinite(texel)))
            {
                continue;
            }

            const float3 rgb = max(texel.rgb, (float3)0.0);
            const float lum = max(getLuminance(rgb), 0.0);
            const float w = (wx * wy) / (1.0 + lum);
            sumRgb += rgb * w;
            sumW += w;

            if (texel.a < 0.0)
            {
                anyEmissive = true;
            }
            else
            {
                sumNonNegA += max(texel.a, 0.0) * w;
                sumNonNegW += w;
            }
        }
    }

    if (sumW <= 1e-6)
    {
        g_outRadianceMip[dstPix] = (float4)0.0;
        return;
    }

    float3 outRgb = clamp(sumRgb / sumW, (float3)0.0, (float3)65504.0);
    if (!all(isfinite(outRgb)))
    {
        outRgb = (float3)0.0;
    }

    float outA = -1.0;
    if (!anyEmissive)
    {
        outA = (sumNonNegW > 1e-6) ? clamp(sumNonNegA / sumNonNegW, 0.0, 65504.0) : 0.0;
        if (!isfinite(outA))
        {
            outA = 0.0;
        }
    }

    g_outRadianceMip[dstPix] = float4(outRgb, outA);
}
