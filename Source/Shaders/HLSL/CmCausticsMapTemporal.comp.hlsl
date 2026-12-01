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

#define DESC_SET_CAUSTICS 0

#include "Caustics.hlsli"

[[vk::binding(0, DESC_SET_CAUSTICS)]] StructuredBuffer<uint> causticsMapCurrent;
[[vk::binding(1, DESC_SET_CAUSTICS)]] StructuredBuffer<uint> causticsMapHistory;
[[vk::binding(2, DESC_SET_CAUSTICS)]] StructuredBuffer<uint> causticsMapDepth;
[[vk::binding(3, DESC_SET_CAUSTICS)]] RWStructuredBuffer<uint> causticsMapResolved;
[[vk::binding(4, DESC_SET_CAUSTICS)]] StructuredBuffer<CausticsMapParams_BT> causticsMapParams;

[numthreads(8, 8, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const CausticsMapParams_BT map = causticsMapParams[0];
    const uint resolution = map.mapSize.x;
    if (resolution == 0u || dispatchThreadID.x >= resolution || dispatchThreadID.y >= resolution)
    {
        return;
    }

    const int2 pixel = int2(dispatchThreadID.xy);
    const uint index = dispatchThreadID.y * resolution + dispatchThreadID.x;
    if (causticsMapDepth[index] == 0xFFFFFFFFu)
    {
        causticsMapResolved[index] = 0u;
        return;
    }

    const uint current = causticsMapCurrent[index];
    uint history = causticsMapHistory[index];
    uint localMin = 0xFFFFFFFFu;
    uint localMax = 0u;
    const int2 maxPixel = int2((int)resolution - 1, (int)resolution - 1);

    [unroll]
    for (int y = -1; y <= 1; y++)
    {
        [unroll]
        for (int x = -1; x <= 1; x++)
        {
            const int2 samplePixel = clamp(pixel + int2(x, y), int2(0, 0), maxPixel);
            const uint value = causticsMapCurrent[samplePixel.y * resolution + samplePixel.x];
            localMin = min(localMin, value);
            localMax = max(localMax, value);
        }
    }

    if (localMax != 0u)
    {
        history = clamp(history, localMin / 2u, localMax * 2u);
    }

    const float blended = lerp((float)current, (float)history, saturate(map.lightUp.w));
    causticsMapResolved[index] = (uint)clamp(blended, 0.0, 4294967295.0);
}
