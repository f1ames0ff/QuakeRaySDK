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

#define DESC_SET_FRAMEBUFFERS 0
#define DESC_SET_GLOBAL_UNIFORM 1
#include "ShaderCommonHLSLFunc.hlsli"

[[vk::binding(504, DESC_SET_FRAMEBUFFERS), vk::image_format("r8")]] RWTexture2D<float> checkerboardReactiveMask;
[[vk::binding(0, 2)]] StructuredBuffer<uint> g_reflRefrActiveTiles;

struct CheckerboardPush_BT
{
    uint fusedInterleave;
};

[[vk::push_constant]] ConstantBuffer<CheckerboardPush_BT> push;

#include "CheckerboardResolve.hlsli"

[numthreads(8, 8, 1)]
void main(uint3 groupID : SV_GroupID, uint3 groupThreadID : SV_GroupThreadID)
{
    const uint tilesX = (uint(globalUniform.renderWidth) + 7u) >> 3u;
    const uint tilesY = (uint(globalUniform.renderHeight) + 7u) >> 3u;
    const uint queueBase = ((push.fusedInterleave & 2u) != 0u) ? (tilesX * tilesY) : 0u;
    const uint packedTile = g_reflRefrActiveTiles[queueBase + groupID.x];
    const int2 tileBase = int2(int(packedTile & 0x7FFFu), int((packedTile >> 15u) & 0x7FFFu)) * 8;
    runCheckerboardPixel(tileBase + int2(groupThreadID.xy));
}
