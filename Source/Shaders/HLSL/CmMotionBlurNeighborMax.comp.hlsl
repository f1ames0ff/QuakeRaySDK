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

[[vk::binding(0, 0)]] Texture2D<float2> tileMaxTex;
[[vk::binding(1, 0), vk::image_format("rg16f")]] RWTexture2D<float2> neighborMaxTex;

struct MotionBlurNeighborPush_BT
{
    float displayWidth;
    float displayHeight;
    float pad0;
    float pad1;
};

[[vk::push_constant]] ConstantBuffer<MotionBlurNeighborPush_BT> push;

[numthreads(8, 8, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    uint tileW = 0u;
    uint tileH = 0u;
    neighborMaxTex.GetDimensions(tileW, tileH);

    const int2 tile = int2(dispatchThreadID.xy);
    if (tile.x >= (int)tileW || tile.y >= (int)tileH)
    {
        return;
    }

    const float2 displaySize = float2(max(push.displayWidth, 1.0), max(push.displayHeight, 1.0));
    const float tileSizeDisplay = (push.pad1 > 0.0) ? (16.0 * displaySize.y / max(push.pad1, 1.0)) : 16.0;
    const int maxTiles = (push.pad0 > 0.0) ? clamp((int)ceil(push.pad0 / max(tileSizeDisplay, 1.0)), 1, 3) : 1;

    float2 maxVel = (float2)0.0;
    float maxSpeedSq = 0.0;

    for (int dy = -maxTiles; dy <= maxTiles; dy++)
    {
        for (int dx = -maxTiles; dx <= maxTiles; dx++)
        {
            const int2 nTile = clamp(tile + int2(dx, dy), int2(0, 0), int2((int)tileW - 1, (int)tileH - 1));
            const float2 v = tileMaxTex.Load(int3(nTile, 0));
            if (all(isfinite(v)))
            {
                const float speedSq = dot(v * displaySize, v * displaySize);
                const int cheb = max(abs(dx), abs(dy));
                const float minReachDisplay = float(max(cheb - 1, 0)) * tileSizeDisplay;
                if (speedSq > maxSpeedSq && speedSq >= minReachDisplay * minReachDisplay)
                {
                    maxSpeedSq = speedSq;
                    maxVel = v;
                }
            }
        }
    }

    neighborMaxTex[tile] = maxVel;
}
