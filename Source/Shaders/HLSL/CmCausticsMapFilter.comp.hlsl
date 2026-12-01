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

[[vk::binding(0, DESC_SET_CAUSTICS)]] StructuredBuffer<uint> causticsMapResolved;
[[vk::binding(1, DESC_SET_CAUSTICS)]] StructuredBuffer<uint> causticsMapDepth;
[[vk::binding(2, DESC_SET_CAUSTICS)]] RWStructuredBuffer<uint> causticsMapFiltered;
[[vk::binding(3, DESC_SET_CAUSTICS)]] StructuredBuffer<CausticsMapParams_BT> causticsMapParams;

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
    const uint centerDepth = causticsMapDepth[index];
    if (centerDepth == 0xFFFFFFFFu)
    {
        causticsMapFiltered[index] = 0u;
        return;
    }

    const float center = causticsDecodeOrderedFloat(centerDepth);
    const int2 maxPixel = int2((int)resolution - 1, (int)resolution - 1);
    float sum = 0.0;
    float weightSum = 0.0;

    [unroll]
    for (int y = -2; y <= 2; y++)
    {
        [unroll]
        for (int x = -2; x <= 2; x++)
        {
            const int2 samplePixel = clamp(pixel + int2(x, y), int2(0, 0), maxPixel);
            const uint depth = causticsMapDepth[samplePixel.y * resolution + samplePixel.x];
            if (depth == 0xFFFFFFFFu)
            {
                continue;
            }
            if (abs(causticsDecodeOrderedFloat(depth) - center) > map.lightDir.w)
            {
                continue;
            }
            const float weight = exp(-float(x * x + y * y) / 4.5);
            sum += (float)causticsMapResolved[samplePixel.y * resolution + samplePixel.x] * weight;
            weightSum += weight;
        }
    }

    causticsMapFiltered[index] = weightSum > 0.0
        ? (uint)clamp(sum / weightSum, 0.0, 4294967295.0)
        : 0u;
}
