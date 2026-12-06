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
// for Wave 3 Indirect Specular SSR. Mip 0 de-checkerboards Q2ViewDepth and masks out
// sky and split water/glass pixels as empty (1e30, 0); mips 1..N handle odd sizes cleanly.

#define DESC_SET_HIZ_BUILD 0
#define DESC_SET_GLOBAL_UNIFORM 1
#include "ShaderCommonHLSLFunc.hlsli"

struct HiZPush
{
    uint mipLevel;
};
[[vk::push_constant]] ConstantBuffer<HiZPush> g_hiZPush;

[[vk::binding(0, DESC_SET_HIZ_BUILD)]] Texture2D<float4> g_inViewDepth;
[[vk::binding(1, DESC_SET_HIZ_BUILD)]] Texture2D<uint4>  g_inIsSky;
[[vk::binding(2, DESC_SET_HIZ_BUILD)]] Texture2D<float2> g_inPrevHiZMip;

[[vk::binding(16, DESC_SET_HIZ_BUILD), vk::image_format("rg32f")]] RWTexture2D<float2> g_outHiZMip;

[numthreads(8, 8, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    uint dstW = 0u;
    uint dstH = 0u;
    g_outHiZMip.GetDimensions(dstW, dstH);

    const int2 dstPix = int2(dispatchThreadID.xy);
    if (dstPix.x >= int(dstW) || dstPix.y >= int(dstH))
    {
        return;
    }

    if (g_hiZPush.mipLevel == 0u)
    {
        const int2 cbPix = getCheckerboardPix(dstPix);
        const float d = g_inViewDepth.Load(int3(cbPix, 0)).r;
        const bool isSky = g_inIsSky.Load(int3(cbPix, 0)).r != 0u;
        const bool validOpaque = !isSky && (d > 0.0) && (d <= globalUniform.rayLength);
        g_outHiZMip[dstPix] = validOpaque ? float2(d, d) : float2(1e30, 0.0);
        return;
    }

    uint srcW = 0u;
    uint srcH = 0u;
    g_inPrevHiZMip.GetDimensions(srcW, srcH);

    const int2 base = dstPix * 2;
    const int maxX = ((srcW & 1u) != 0u && dstPix.x == int(dstW) - 1) ? 2 : 1;
    const int maxY = ((srcH & 1u) != 0u && dstPix.y == int(dstH) - 1) ? 2 : 1;

    float minD = 1e30;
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

    g_outHiZMip[dstPix] = float2(minD, maxD);
}
