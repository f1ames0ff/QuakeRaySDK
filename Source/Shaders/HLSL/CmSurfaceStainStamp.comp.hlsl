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

#include "Utils.hlsli"
#include "SurfaceStains.hlsli"

[[vk::binding(0, 0)]] StructuredBuffer<uint> dirtyTileList;
[[vk::binding(1, 0)]] StructuredBuffer<uint> tileHead;
[[vk::binding(2, 0)]] StructuredBuffer<ShStainTileMeta> tileMeta;
[[vk::binding(3, 0)]] StructuredBuffer<ShExpandedTileStamp> expandedStamps;
[[vk::binding(4, 0)]] Texture2D<float4> stainBrushAtlas;
[[vk::binding(5, 0)]] SamplerState stainBrushSampler;
[[vk::binding(6, 0), vk::image_format("rgba8")]] RWTexture2DArray<float4> stainAlbedoMip0;
[[vk::binding(7, 0), vk::image_format("rg8")]] RWTexture2DArray<float2> stainSurfaceMip0;

[numthreads(8, 8, 1)]
void main(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint tx = dispatchThreadId.x;
    const uint ty = dispatchThreadId.y;
    const uint dirtyIdx = dispatchThreadId.z;
    if (tx >= SURFACE_STAIN_TILE_RES || ty >= SURFACE_STAIN_TILE_RES)
    {
        return;
    }

    const uint tileIndex = dirtyTileList[dirtyIdx];
    if (tileIndex >= SURFACE_STAIN_MAX_TILES)
    {
        return;
    }

    const ShStainTileMeta meta = tileMeta[tileIndex];
    const bool needsClear = (meta.flags & SURFACE_STAIN_TILE_FLAG_NEEDS_CLEAR) != 0u;

    float4 dstAlbedo = needsClear ? (float4)0.0 : stainAlbedoMip0[uint3(tx, ty, tileIndex)];
    float2 dstSurf   = needsClear ? (float2)0.0 : stainSurfaceMip0[uint3(tx, ty, tileIndex)];

    const float2 texelLocal =
        (float2(float(tx), float(ty)) + 0.5 - float(SURFACE_STAIN_TILE_GUTTER)) /
        float(SURFACE_STAIN_TILE_INTERIOR);

    uint stampIdx = tileHead[tileIndex];
    [loop]
    for (uint iter = 0u; iter < SURFACE_STAIN_MAX_STAMPS_PER_TILE && stampIdx != SURFACE_STAIN_INVALID_INDEX; iter++)
    {
        const ShExpandedTileStamp st = expandedStamps[stampIdx];
        stampIdx = st.keyAndLink.z;

        const float2 d = texelLocal - st.centerAndInvRad.xy;
        const float2 ax = st.axisAndSurf.xy;
        const float2 ay = float2(-ax.y, ax.x);

        const float2 localEllip = float2(
            dot(d, ax) * st.centerAndInvRad.z,
            dot(d, ay) * st.centerAndInvRad.w);
        const float rSq = dot(localEllip, localEllip);
        if (rSq >= 1.0)
        {
            continue;
        }

        const uint brushChannel = st.keyAndLink.w & 3u;
        const uint seed16 = (st.keyAndLink.w >> 8u) & 0xFFFFu;
        const float brushRotation = float((seed16 >> 2u) & 63u) * (2.0 * M_PI / 64.0);
        const float brushCos = cos(brushRotation);
        const float brushSin = sin(brushRotation);
        const float2 brushLocal = float2(
            localEllip.x * brushCos - localEllip.y * brushSin,
            localEllip.x * brushSin + localEllip.y * brushCos);
        float2 brushUv = brushLocal * 0.5 + 0.5;
        if ((seed16 & 1u) != 0u)
        {
            brushUv.x = 1.0 - brushUv.x;
        }
        if ((seed16 & 2u) != 0u)
        {
            brushUv.y = 1.0 - brushUv.y;
        }

        // Per-stamp organic silhouette variation so dense bursts do not look stamped from one cookie-cutter.
        float seedRadiusScale = 1.0;
        if (brushChannel != SURFACE_STAIN_BRUSH_STREAK)
        {
            const float ang = atan2(localEllip.y, localEllip.x);
            const float ph0 = float((seed16 >> 2u) & 63u) * (2.0 * M_PI / 64.0);
            const float ph1 = float((seed16 >> 8u) & 63u) * (2.0 * M_PI / 64.0);
            const float wobble =
                0.09 * sin(ang * 2.0 + ph0) +
                0.06 * cos(ang * 3.0 + ph1) +
                0.04 * sin(ang * 5.0 - ph0 * 0.7);
            const float2 radialDir = (rSq > 1e-5) ? (localEllip * rsqrt(rSq)) : (float2)0.0;
            brushUv += radialDir * (wobble * 0.16);
            seedRadiusScale = clamp(1.0 + wobble, 0.84, 1.16);
        }

        const float4 atlasSample = stainBrushAtlas.SampleLevel(stainBrushSampler, brushUv, 0.0);
        float mask = atlasSample.r;
        if (brushChannel == SURFACE_STAIN_BRUSH_WATER)
        {
            mask = atlasSample.g;
        }
        else if (brushChannel == SURFACE_STAIN_BRUSH_STREAK)
        {
            mask = atlasSample.b;
        }
        else if (brushChannel == SURFACE_STAIN_BRUSH_SCORCH)
        {
            mask = atlasSample.a;
        }
        mask *= smoothstep(1.0, 0.80, sqrt(rSq) / seedRadiusScale);
        if (mask <= 0.002)
        {
            continue;
        }

        const float pigmentMask = smoothstep(0.14, 0.68, mask);
        const float wetMask = smoothstep(0.06, 0.68, mask);

        // Commutative alpha-over pooling: overlapping droplets coalesce into a
        // cohesive, deeper liquid puddle while remaining order-independent across
        // adjacent 1m tile gutters; single edge droplets stay crisp and translucent.
        const float srcDensity = saturate(st.colorAndOpacity.a * pigmentMask);
        if (srcDensity > 0.001)
        {
            const float dstDensity = dstAlbedo.a;
            const float outDensity = saturate(dstDensity + srcDensity * (1.0 - dstDensity));
            const float3 dstLin = dstAlbedo.rgb * dstAlbedo.rgb;
            const float3 srcLin = saturate(st.colorAndOpacity.rgb);
            const float3 outLin = (srcLin * srcDensity + dstLin * dstDensity) /
                                  max(dstDensity + srcDensity, 1e-5);
            dstAlbedo = float4(sqrt(saturate(outLin)), outDensity);
        }

        const float srcWet = saturate(st.axisAndSurf.z * wetMask);
        const float srcHeat = saturate(st.axisAndSurf.w * mask);
        if (st.axisAndSurf.z <= 0.002 && srcHeat > 0.05)
        {
            dstSurf.r *= (1.0 - saturate(srcHeat * 1.4));
        }
        else
        {
            dstSurf.r = saturate(dstSurf.r + srcWet * (1.0 - dstSurf.r));
        }

        dstSurf.g = max(dstSurf.g, srcHeat);
    }

    stainAlbedoMip0[uint3(tx, ty, tileIndex)] = dstAlbedo;
    stainSurfaceMip0[uint3(tx, ty, tileIndex)] = dstSurf;
}
