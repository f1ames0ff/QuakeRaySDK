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
// Regular-resolution Hierarchical Z (min/max Euclidean view distance) pyramid builder
// for Wave 3 Indirect Specular SSR. Supports single-mip dispatches (including odd-edge
// 3-tap clamping) and fused 2..4 mip groupshared reductions when every fused step is even.

#define DESC_SET_HIZ_BUILD 0
#define DESC_SET_GLOBAL_UNIFORM 1
#include "ShaderCommonHLSLFunc.hlsli"

struct HiZPush
{
    uint baseMip;
    uint mipCount;
};
[[vk::push_constant]] ConstantBuffer<HiZPush> g_hiZPush;

[[vk::binding(0, DESC_SET_HIZ_BUILD)]] Texture2D<float4> g_inViewDepth;
[[vk::binding(1, DESC_SET_HIZ_BUILD)]] Texture2D<uint4>  g_inIsSky;
[[vk::binding(2, DESC_SET_HIZ_BUILD)]] Texture2D<float2> g_inPrevHiZMip;

[[vk::binding(16, DESC_SET_HIZ_BUILD), vk::image_format("rg16f")]] RWTexture2D<float2> g_outHiZMip0;
[[vk::binding(17, DESC_SET_HIZ_BUILD), vk::image_format("rg16f")]] RWTexture2D<float2> g_outHiZMip1;
[[vk::binding(18, DESC_SET_HIZ_BUILD), vk::image_format("rg16f")]] RWTexture2D<float2> g_outHiZMip2;
[[vk::binding(19, DESC_SET_HIZ_BUILD), vk::image_format("rg16f")]] RWTexture2D<float2> g_outHiZMip3;

groupshared float2 s_mm0[8][8];
groupshared float2 s_mm1[4][4];
groupshared float2 s_mm2[2][2];

static const float kHiZFarSentinel = 65000.0;

float2 ReduceMinMax(const float2 a, const float2 b, const float2 c, const float2 d)
{
    const float minD = min(min(a.x, b.x), min(c.x, d.x));
    const float maxD = max(max(a.y, b.y), max(c.y, d.y));
    return float2(minD, maxD);
}

float2 LoadFullResMinMax(const int2 srcPix)
{
    const float d = g_inViewDepth.Load(int3(srcPix, 0)).r;
    const bool isSky = g_inIsSky.Load(int3(srcPix, 0)).r != 0u;
    const bool validOpaque = !isSky && (d > 0.0) && (d <= globalUniform.rayLength);
    const float clampedD = min(d, 64000.0);
    return validOpaque ? float2(clampedD, clampedD) : float2(kHiZFarSentinel, 0.0);
}

// Half-resolution mip 0 reduces each 2x2 block of full-res ViewDepth/IsSky directly (odd-edge safe).
float2 LoadMip0MinMax(const int2 dstPix)
{
    uint srcW = 0u;
    uint srcH = 0u;
    g_inViewDepth.GetDimensions(srcW, srcH);
    const int2 maxSrc = int2(max(int(srcW) - 1, 0), max(int(srcH) - 1, 0));
    const int2 base = dstPix * 2;
    const float2 m00 = LoadFullResMinMax(min(base + int2(0, 0), maxSrc));
    const float2 m10 = LoadFullResMinMax(min(base + int2(1, 0), maxSrc));
    const float2 m01 = LoadFullResMinMax(min(base + int2(0, 1), maxSrc));
    const float2 m11 = LoadFullResMinMax(min(base + int2(1, 1), maxSrc));
    float2 mm = ReduceMinMax(m00, m10, m01, m11);
    const bool oddX = (srcW & 1u) != 0u && base.x + 2 == int(srcW) - 1;
    const bool oddY = (srcH & 1u) != 0u && base.y + 2 == int(srcH) - 1;
    if (oddX)
    {
        mm = ReduceMinMax(mm, LoadFullResMinMax(min(base + int2(2, 0), maxSrc)),
                          LoadFullResMinMax(min(base + int2(2, 1), maxSrc)), mm);
    }
    if (oddY)
    {
        mm = ReduceMinMax(mm, LoadFullResMinMax(min(base + int2(0, 2), maxSrc)),
                          LoadFullResMinMax(min(base + int2(1, 2), maxSrc)), mm);
    }
    if (oddX && oddY)
    {
        mm = ReduceMinMax(mm, LoadFullResMinMax(min(base + int2(2, 2), maxSrc)), mm, mm);
    }
    return mm;
}

float2 ReducePrevMipSingle(const int2 dstPix, const uint dstW, const uint dstH)
{
    uint srcW = 0u;
    uint srcH = 0u;
    g_inPrevHiZMip.GetDimensions(srcW, srcH);

    const int2 base = dstPix * 2;
    const int maxX = ((srcW & 1u) != 0u && dstPix.x == int(dstW) - 1) ? 2 : 1;
    const int maxY = ((srcH & 1u) != 0u && dstPix.y == int(dstH) - 1) ? 2 : 1;

    float minD = kHiZFarSentinel;
    float maxD = 0.0;
    for (int dy = 0; dy <= maxY; dy++)
    {
        for (int dx = 0; dx <= maxX; dx++)
        {
            const int2 s = min(base + int2(dx, dy), int2(int(srcW) - 1, int(srcH) - 1));
            const float2 mm = g_inPrevHiZMip.Load(int3(s, 0));
            minD = min(minD, mm.x);
            maxD = max(maxD, mm.y);
        }
    }
    return float2(minD, maxD);
}

float2 ReducePrevMipEven(const int2 dstPix)
{
    const int2 base = dstPix * 2;
    const float2 m00 = g_inPrevHiZMip.Load(int3(base + int2(0, 0), 0));
    const float2 m10 = g_inPrevHiZMip.Load(int3(base + int2(1, 0), 0));
    const float2 m01 = g_inPrevHiZMip.Load(int3(base + int2(0, 1), 0));
    const float2 m11 = g_inPrevHiZMip.Load(int3(base + int2(1, 1), 0));
    return ReduceMinMax(m00, m10, m01, m11);
}

[numthreads(8, 8, 1)]
void main(uint3 groupID : SV_GroupID,
          uint3 groupThreadID : SV_GroupThreadID,
          uint3 dispatchThreadID : SV_DispatchThreadID)
{
    uint dst0W = 0u;
    uint dst0H = 0u;
    g_outHiZMip0.GetDimensions(dst0W, dst0H);

    if (g_hiZPush.mipCount <= 1u)
    {
        const int2 dstPix = int2(dispatchThreadID.xy);
        if (dstPix.x >= int(dst0W) || dstPix.y >= int(dst0H))
        {
            return;
        }
        g_outHiZMip0[dstPix] = (g_hiZPush.baseMip == 0u)
            ? LoadMip0MinMax(dstPix)
            : ReducePrevMipSingle(dstPix, dst0W, dst0H);
        return;
    }

    const uint lx = groupThreadID.x;
    const uint ly = groupThreadID.y;
    const int2 dst0 = int2(groupID.xy * 8u + groupThreadID.xy);
    float2 mm0 = float2(kHiZFarSentinel, 0.0);
    if (dst0.x < int(dst0W) && dst0.y < int(dst0H))
    {
        mm0 = (g_hiZPush.baseMip == 0u) ? LoadMip0MinMax(dst0) : ReducePrevMipEven(dst0);
        g_outHiZMip0[dst0] = mm0;
    }
    s_mm0[ly][lx] = mm0;
    GroupMemoryBarrierWithGroupSync();

    if (lx < 4u && ly < 4u)
    {
        const float2 mm1 = ReduceMinMax(
            s_mm0[ly * 2u + 0u][lx * 2u + 0u],
            s_mm0[ly * 2u + 0u][lx * 2u + 1u],
            s_mm0[ly * 2u + 1u][lx * 2u + 0u],
            s_mm0[ly * 2u + 1u][lx * 2u + 1u]);
        s_mm1[ly][lx] = mm1;
        uint dst1W = 0u;
        uint dst1H = 0u;
        g_outHiZMip1.GetDimensions(dst1W, dst1H);
        const int2 dst1 = int2(groupID.xy * 4u + groupThreadID.xy);
        if (dst1.x < int(dst1W) && dst1.y < int(dst1H))
        {
            g_outHiZMip1[dst1] = mm1;
        }
    }
    if (g_hiZPush.mipCount < 3u)
    {
        return;
    }
    GroupMemoryBarrierWithGroupSync();

    if (lx < 2u && ly < 2u)
    {
        const float2 mm2 = ReduceMinMax(
            s_mm1[ly * 2u + 0u][lx * 2u + 0u],
            s_mm1[ly * 2u + 0u][lx * 2u + 1u],
            s_mm1[ly * 2u + 1u][lx * 2u + 0u],
            s_mm1[ly * 2u + 1u][lx * 2u + 1u]);
        s_mm2[ly][lx] = mm2;
        uint dst2W = 0u;
        uint dst2H = 0u;
        g_outHiZMip2.GetDimensions(dst2W, dst2H);
        const int2 dst2 = int2(groupID.xy * 2u + groupThreadID.xy);
        if (dst2.x < int(dst2W) && dst2.y < int(dst2H))
        {
            g_outHiZMip2[dst2] = mm2;
        }
    }
    if (g_hiZPush.mipCount < 4u)
    {
        return;
    }
    GroupMemoryBarrierWithGroupSync();

    if (lx == 0u && ly == 0u)
    {
        const float2 mm3 = ReduceMinMax(s_mm2[0][0], s_mm2[0][1], s_mm2[1][0], s_mm2[1][1]);
        uint dst3W = 0u;
        uint dst3H = 0u;
        g_outHiZMip3.GetDimensions(dst3W, dst3H);
        const int2 dst3 = int2(groupID.xy);
        if (dst3.x < int(dst3W) && dst3.y < int(dst3H))
        {
            g_outHiZMip3[dst3] = mm3;
        }
    }
}
