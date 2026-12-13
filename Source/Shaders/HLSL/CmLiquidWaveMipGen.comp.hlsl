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
#include "LiquidWaves.hlsli"

[[vk::binding(0, 0)]] StructuredBuffer<ShLiquidWaveTileMeta> tileMeta;
[[vk::binding(1, 0), vk::image_format("rgba16f")]] RWTexture2DArray<float4> waveMip0;
[[vk::binding(2, 0), vk::image_format("rgba16f")]] RWTexture2DArray<float4> waveMip1;
[[vk::binding(3, 0), vk::image_format("rgba16f")]] RWTexture2DArray<float4> waveMip2;

groupshared float4 gsWave[8][8];

[numthreads(8, 8, 1)]
void main(
    uint3 dispatchThreadId : SV_DispatchThreadID,
    uint3 groupId : SV_GroupID,
    uint3 groupThreadId : SV_GroupThreadID)
{
    const uint m1x = dispatchThreadId.x;
    const uint m1y = dispatchThreadId.y;
    const uint tileIdx = dispatchThreadId.z;
    if (tileIdx >= LIQUID_WAVE_MAX_TILES || m1x >= 32u || m1y >= 32u)
    {
        return;
    }

    const ShLiquidWaveTileMeta meta = tileMeta[tileIdx];
    if ((meta.keyHi & 0x80000000u) == 0u)
    {
        return;
    }

    const uint m0x = m1x * 2u;
    const uint m0y = m1y * 2u;
    const float4 v00 = waveMip0[uint3(m0x + 0u, m0y + 0u, tileIdx)];
    const float4 v10 = waveMip0[uint3(m0x + 1u, m0y + 0u, tileIdx)];
    const float4 v01 = waveMip0[uint3(m0x + 0u, m0y + 1u, tileIdx)];
    const float4 v11 = waveMip0[uint3(m0x + 1u, m0y + 1u, tileIdx)];
    const float4 mip1Val = 0.25 * (v00 + v10 + v01 + v11);

    waveMip1[uint3(m1x, m1y, tileIdx)] = mip1Val;

    const uint lx = groupThreadId.x;
    const uint ly = groupThreadId.y;
    gsWave[ly][lx] = mip1Val;
    GroupMemoryBarrierWithGroupSync();

    if (lx < 4u && ly < 4u)
    {
        const uint bx = lx * 2u;
        const uint by = ly * 2u;
        const float4 mip2Val = 0.25 * (
            gsWave[by + 0u][bx + 0u] +
            gsWave[by + 0u][bx + 1u] +
            gsWave[by + 1u][bx + 0u] +
            gsWave[by + 1u][bx + 1u]);
        waveMip2[uint3(groupId.x * 4u + lx, groupId.y * 4u + ly, tileIdx)] = mip2Val;
    }
}
