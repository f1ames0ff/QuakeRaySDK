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
[[vk::binding(1, 0)]] RWStructuredBuffer<ShStainTileMeta> tileMeta;
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> tileHead;
[[vk::binding(3, 0), vk::image_format("rgba8")]] RWTexture2DArray<float4> stainAlbedoMip0;
[[vk::binding(4, 0), vk::image_format("rgba8")]] RWTexture2DArray<float4> stainAlbedoMip1;
[[vk::binding(5, 0), vk::image_format("rgba8")]] RWTexture2DArray<float4> stainAlbedoMip2;
[[vk::binding(6, 0), vk::image_format("rg8")]] RWTexture2DArray<float2> stainSurfaceMip0;
[[vk::binding(7, 0), vk::image_format("rg8")]] RWTexture2DArray<float2> stainSurfaceMip1;
[[vk::binding(8, 0), vk::image_format("rg8")]] RWTexture2DArray<float2> stainSurfaceMip2;

groupshared float4 gsAlbedo[8][8];
groupshared float2 gsSurf[8][8];

float4 downsampleStainAlbedo2x2(const float4 a0, const float4 a1, const float4 a2, const float4 a3)
{
    const float sumA = a0.a + a1.a + a2.a + a3.a;
    const float avgA = sumA * 0.25;
    if (sumA <= 1e-5)
    {
        return (float4)0.0;
    }
    const float3 linSum =
        a0.rgb * a0.rgb * a0.a +
        a1.rgb * a1.rgb * a1.a +
        a2.rgb * a2.rgb * a2.a +
        a3.rgb * a3.rgb * a3.a;
    return float4(sqrt(saturate(linSum / sumA)), saturate(avgA));
}

[numthreads(8, 8, 1)]
void main(
    uint3 dispatchThreadId : SV_DispatchThreadID,
    uint3 groupId : SV_GroupID,
    uint3 groupThreadId : SV_GroupThreadID)
{
    const uint m1x = dispatchThreadId.x;
    const uint m1y = dispatchThreadId.y;
    const uint dirtyIdx = dispatchThreadId.z;
    const uint tileIndex = dirtyTileList[dirtyIdx];
    if (tileIndex >= SURFACE_STAIN_MAX_TILES || m1x >= 32u || m1y >= 32u)
    {
        return;
    }

    const uint m0x = m1x * 2u;
    const uint m0y = m1y * 2u;

    const float4 a00 = stainAlbedoMip0[uint3(m0x + 0u, m0y + 0u, tileIndex)];
    const float4 a10 = stainAlbedoMip0[uint3(m0x + 1u, m0y + 0u, tileIndex)];
    const float4 a01 = stainAlbedoMip0[uint3(m0x + 0u, m0y + 1u, tileIndex)];
    const float4 a11 = stainAlbedoMip0[uint3(m0x + 1u, m0y + 1u, tileIndex)];
    const float4 mip1Albedo = downsampleStainAlbedo2x2(a00, a10, a01, a11);

    const float2 s00 = stainSurfaceMip0[uint3(m0x + 0u, m0y + 0u, tileIndex)];
    const float2 s10 = stainSurfaceMip0[uint3(m0x + 1u, m0y + 0u, tileIndex)];
    const float2 s01 = stainSurfaceMip0[uint3(m0x + 0u, m0y + 1u, tileIndex)];
    const float2 s11 = stainSurfaceMip0[uint3(m0x + 1u, m0y + 1u, tileIndex)];
    const float2 mip1Surf = (s00 + s10 + s01 + s11) * 0.25;

    stainAlbedoMip1[uint3(m1x, m1y, tileIndex)] = mip1Albedo;
    stainSurfaceMip1[uint3(m1x, m1y, tileIndex)] = mip1Surf;

    const uint lx = groupThreadId.x;
    const uint ly = groupThreadId.y;
    gsAlbedo[ly][lx] = mip1Albedo;
    gsSurf[ly][lx] = mip1Surf;
    GroupMemoryBarrierWithGroupSync();

    if (lx < 4u && ly < 4u)
    {
        const uint bx = lx * 2u;
        const uint by = ly * 2u;
        const float4 mip2Albedo = downsampleStainAlbedo2x2(
            gsAlbedo[by + 0u][bx + 0u],
            gsAlbedo[by + 0u][bx + 1u],
            gsAlbedo[by + 1u][bx + 0u],
            gsAlbedo[by + 1u][bx + 1u]);
        const float2 mip2Surf = (
            gsSurf[by + 0u][bx + 0u] +
            gsSurf[by + 0u][bx + 1u] +
            gsSurf[by + 1u][bx + 0u] +
            gsSurf[by + 1u][bx + 1u]) * 0.25;

        const uint m2x = groupId.x * 4u + lx;
        const uint m2y = groupId.y * 4u + ly;
        stainAlbedoMip2[uint3(m2x, m2y, tileIndex)] = mip2Albedo;
        stainSurfaceMip2[uint3(m2x, m2y, tileIndex)] = mip2Surf;
    }

    if (m1x == 0u && m1y == 0u)
    {
        tileHead[tileIndex] = SURFACE_STAIN_INVALID_INDEX;
        tileMeta[tileIndex].flags &= ~SURFACE_STAIN_TILE_FLAG_NEEDS_CLEAR;
    }
}
