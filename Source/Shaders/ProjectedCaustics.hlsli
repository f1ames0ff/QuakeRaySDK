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

#ifndef PROJECTED_CAUSTICS_HLSLI_
#define PROJECTED_CAUSTICS_HLSLI_

float2 causticsProjectedHash(const float2 p)
{
    const float2 q = float2(dot(p, float2(127.1, 311.7)),
                            dot(p, float2(269.5, 183.3)));
    return frac(sin(q) * 43758.5453);
}

float causticsProjectedVoronoi(const float2 p)
{
    const float2 warped = p + float2(sin(p.y * 0.73 + 1.3),
                                     sin(p.x * 0.81 - 0.7)) * 0.35;
    const float2 cell = floor(warped);
    const float2 local = frac(warped);
    float first = 8.0;
    float second = 8.0;

    [unroll]
    for (int y = -1; y <= 1; y++)
    {
        [unroll]
        for (int x = -1; x <= 1; x++)
        {
            const float2 offset = float2(x, y);
            const float2 cellPoint = offset + causticsProjectedHash(cell + offset);
            const float2 delta = cellPoint - local;
            const float distanceSquared = dot(delta, delta);
            if (distanceSquared < first)
            {
                second = first;
                first = distanceSquared;
            }
            else if (distanceSquared < second)
            {
                second = distanceSquared;
            }
        }
    }

    const float edge = sqrt(second) - sqrt(first);
    const float profile = 1.0 - smoothstep(0.01, 0.075, edge);
    return profile * profile;
}

float causticsProjectedFloor(const float3 position, const float scale, const float flowTime)
{
    const float2 flow = float2(0.45, 0.27) * flowTime;
    return causticsProjectedVoronoi(position.xy * scale + flow);
}

float causticsProjectedWall(const float3 position, const float3 normal,
                            const float scale, const float flowTime)
{
    const float2 flow = float2(0.45, 0.27) * flowTime;
    const float3 weights = abs(normal);
    const float weightSum = max(weights.x + weights.y + weights.z, 1e-4);
    const float yz = causticsProjectedVoronoi(position.yz * scale + flow + 11.0);
    const float xz = causticsProjectedVoronoi(position.xz * scale - flow + 23.0);
    const float xy = causticsProjectedVoronoi(position.xy * scale + flow.yx + 37.0);
    return (weights.x * yz + weights.y * xz + weights.z * xy) / weightSum;
}

#endif
