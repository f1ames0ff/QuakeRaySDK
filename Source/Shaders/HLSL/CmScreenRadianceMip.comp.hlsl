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
// for Wave 3 Indirect Specular cone-traced SSR. Supports single-mip dispatches (including
// odd-edge clamping) and fused 2..4 mip groupshared reductions when every fused step is even.
// Preserves finite non-negative HDR radiance and propagates the .a emission/shaft cap
// conservatively (-1.0 when any tap is emissive, Karis-weighted pure scene luminance otherwise).

#include "Utils.hlsli"

struct RadianceMipPush
{
    uint mipCount;
};
[[vk::push_constant]] ConstantBuffer<RadianceMipPush> g_radPush;

[[vk::binding(0, 0)]] Texture2D<float4> g_inRadianceMip;
[[vk::binding(1, 0), vk::image_format("rgba16f")]] RWTexture2D<float4> g_outRadianceMip0;
[[vk::binding(2, 0), vk::image_format("rgba16f")]] RWTexture2D<float4> g_outRadianceMip1;
[[vk::binding(3, 0), vk::image_format("rgba16f")]] RWTexture2D<float4> g_outRadianceMip2;
[[vk::binding(4, 0), vk::image_format("rgba16f")]] RWTexture2D<float4> g_outRadianceMip3;

groupshared float4 s_rad0[8][8];
groupshared float4 s_rad1[4][4];
groupshared float4 s_rad2[2][2];

void AccumulateKarisTap(const float4 texel,
                        const float tapWeight,
                        inout float3 sumRgb,
                        inout float sumW,
                        inout float sumNonNegA,
                        inout float sumNonNegW,
                        inout bool anyEmissive)
{
    if (!all(isfinite(texel)))
    {
        return;
    }

    const float3 rgb = max(texel.rgb, (float3)0.0);
    const float lum = max(getLuminance(rgb), 0.0);
    const float w = tapWeight / (1.0 + lum);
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

float4 FinalizeKaris(const float3 sumRgb,
                     const float sumW,
                     const float sumNonNegA,
                     const float sumNonNegW,
                     const bool anyEmissive)
{
    if (sumW <= 1e-6)
    {
        return (float4)0.0;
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

    return float4(outRgb, outA);
}

float4 ReduceKaris4(const float4 a, const float4 b, const float4 c, const float4 d)
{
    float3 sumRgb = (float3)0.0;
    float sumW = 0.0;
    float sumNonNegA = 0.0;
    float sumNonNegW = 0.0;
    bool anyEmissive = false;

    AccumulateKarisTap(a, 1.0, sumRgb, sumW, sumNonNegA, sumNonNegW, anyEmissive);
    AccumulateKarisTap(b, 1.0, sumRgb, sumW, sumNonNegA, sumNonNegW, anyEmissive);
    AccumulateKarisTap(c, 1.0, sumRgb, sumW, sumNonNegA, sumNonNegW, anyEmissive);
    AccumulateKarisTap(d, 1.0, sumRgb, sumW, sumNonNegA, sumNonNegW, anyEmissive);

    return FinalizeKaris(sumRgb, sumW, sumNonNegA, sumNonNegW, anyEmissive);
}

float4 ReduceSingleMip(const int2 dstPix, const uint dstW, const uint dstH)
{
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
            AccumulateKarisTap(g_inRadianceMip.Load(int3(s, 0)), wx * wy,
                               sumRgb, sumW, sumNonNegA, sumNonNegW, anyEmissive);
        }
    }

    return FinalizeKaris(sumRgb, sumW, sumNonNegA, sumNonNegW, anyEmissive);
}

float4 ReducePrevMipEven(const int2 dstPix)
{
    const int2 base = dstPix * 2;
    const float4 m00 = g_inRadianceMip.Load(int3(base + int2(0, 0), 0));
    const float4 m10 = g_inRadianceMip.Load(int3(base + int2(1, 0), 0));
    const float4 m01 = g_inRadianceMip.Load(int3(base + int2(0, 1), 0));
    const float4 m11 = g_inRadianceMip.Load(int3(base + int2(1, 1), 0));
    return ReduceKaris4(m00, m10, m01, m11);
}

[numthreads(8, 8, 1)]
void main(uint3 groupID : SV_GroupID,
          uint3 groupThreadID : SV_GroupThreadID,
          uint3 dispatchThreadID : SV_DispatchThreadID)
{
    uint dst0W = 0u;
    uint dst0H = 0u;
    g_outRadianceMip0.GetDimensions(dst0W, dst0H);

    if (g_radPush.mipCount <= 1u)
    {
        const int2 dstPix = int2(dispatchThreadID.xy);
        if (dstPix.x >= int(dst0W) || dstPix.y >= int(dst0H))
        {
            return;
        }
        g_outRadianceMip0[dstPix] = ReduceSingleMip(dstPix, dst0W, dst0H);
        return;
    }

    const uint lx = groupThreadID.x;
    const uint ly = groupThreadID.y;
    const int2 dst0 = int2(groupID.xy * 8u + groupThreadID.xy);
    float4 r0 = (float4)0.0;
    if (dst0.x < int(dst0W) && dst0.y < int(dst0H))
    {
        r0 = ReducePrevMipEven(dst0);
        g_outRadianceMip0[dst0] = r0;
    }
    s_rad0[ly][lx] = r0;
    GroupMemoryBarrierWithGroupSync();

    if (g_radPush.mipCount < 2u)
    {
        return;
    }
    if (lx < 4u && ly < 4u)
    {
        const uint dst1W = max(dst0W >> 1u, 1u);
        const uint dst1H = max(dst0H >> 1u, 1u);
        const int2 dst1 = int2(groupID.xy * 4u + uint2(lx, ly));
        const uint sx = lx * 2u;
        const uint sy = ly * 2u;
        float4 r1 = (float4)0.0;
        if (dst1.x < int(dst1W) && dst1.y < int(dst1H))
        {
            r1 = ReduceKaris4(s_rad0[sy][sx], s_rad0[sy][sx + 1u],
                              s_rad0[sy + 1u][sx], s_rad0[sy + 1u][sx + 1u]);
            g_outRadianceMip1[dst1] = r1;
        }
        s_rad1[ly][lx] = r1;
    }
    GroupMemoryBarrierWithGroupSync();

    if (g_radPush.mipCount < 3u)
    {
        return;
    }
    if (lx < 2u && ly < 2u)
    {
        const uint dst2W = max(dst0W >> 2u, 1u);
        const uint dst2H = max(dst0H >> 2u, 1u);
        const int2 dst2 = int2(groupID.xy * 2u + uint2(lx, ly));
        const uint sx = lx * 2u;
        const uint sy = ly * 2u;
        float4 r2 = (float4)0.0;
        if (dst2.x < int(dst2W) && dst2.y < int(dst2H))
        {
            r2 = ReduceKaris4(s_rad1[sy][sx], s_rad1[sy][sx + 1u],
                              s_rad1[sy + 1u][sx], s_rad1[sy + 1u][sx + 1u]);
            g_outRadianceMip2[dst2] = r2;
        }
        s_rad2[ly][lx] = r2;
    }
    GroupMemoryBarrierWithGroupSync();

    if (g_radPush.mipCount < 4u)
    {
        return;
    }
    if (lx == 0u && ly == 0u)
    {
        const uint dst3W = max(dst0W >> 3u, 1u);
        const uint dst3H = max(dst0H >> 3u, 1u);
        const int2 dst3 = int2(groupID.xy);
        if (dst3.x < int(dst3W) && dst3.y < int(dst3H))
        {
            g_outRadianceMip3[dst3] = ReduceKaris4(s_rad2[0][0], s_rad2[0][1],
                                                   s_rad2[1][0], s_rad2[1][1]);
        }
    }
}
