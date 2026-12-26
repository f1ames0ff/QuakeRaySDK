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

#define DESC_SET_WATER_MURK_INDIRECT 0

#include "ShaderCommonHLSLFunc.hlsli"

struct WaterMurkParams_BT
{
    uint4 dims; // x = halfOddW, y = halfH, z = oddW, w = fullH
    uint4 meta; // x = sep, y = historyValid (0/1), z = frameCounter, w = flags
};

[[vk::binding(0, DESC_SET_WATER_MURK_INDIRECT)]] ConstantBuffer<WaterMurkParams_BT> murkParams;
[[vk::binding(1, DESC_SET_WATER_MURK_INDIRECT)]] RWStructuredBuffer<uint>           g_murkBboxState;
[[vk::binding(2, DESC_SET_WATER_MURK_INDIRECT)]] RWStructuredBuffer<uint>           g_murkIndirectArgs;

[numthreads(1, 1, 1)]
void main()
{
    const uint oddW = murkParams.dims.z;
    const uint fullH = murkParams.dims.w;

    const uint curMinHx = g_murkBboxState[6];
    const uint curMinHy = g_murkBboxState[7];
    const uint curMaxHx = g_murkBboxState[8];
    const uint curMaxHy = g_murkBboxState[9];

    // Reset current-frame atomic accumulators for the next dispatch on this slot.
    g_murkBboxState[6] = 0xFFFFu;
    g_murkBboxState[7] = 0xFFFFu;
    g_murkBboxState[8] = 0u;
    g_murkBboxState[9] = 0u;

    const bool hasCur = (oddW > 0u) && (fullH > 0u) && (curMinHx <= curMaxHx) && (curMinHy <= curMaxHy);
    if (!hasCur)
    {
        g_murkBboxState[0] = 0u;
        g_murkBboxState[1] = 0u;
        g_murkIndirectArgs[0] = 0u;
        g_murkIndirectArgs[1] = 0u;
        g_murkIndirectArgs[2] = 0u;
        g_murkIndirectArgs[3] = 0u;
        return;
    }

    const uint maxGxLimit = (oddW - 1u) >> 3u;
    const uint maxGyLimit = (fullH - 1u) >> 3u;

    // Pad by +-8 odd-field pixels (+-16 full-res pixels) for the bilateral upsample halo.
    const uint minPx = (curMinHx * 2u > 8u) ? (curMinHx * 2u - 8u) : 0u;
    const uint maxPx = min(curMaxHx * 2u + 9u, oddW - 1u);
    const uint minPy = (curMinHy * 2u > 8u) ? (curMinHy * 2u - 8u) : 0u;
    const uint maxPy = min(curMaxHy * 2u + 9u, fullH - 1u);

    const uint minGx = min(minPx >> 3u, maxGxLimit);
    const uint maxGx = min(maxPx >> 3u, maxGxLimit);
    const uint minGy = min(minPy >> 3u, maxGyLimit);
    const uint maxGy = min(maxPy >> 3u, maxGyLimit);

    g_murkBboxState[0] = minGx;
    g_murkBboxState[1] = minGy;
    g_murkIndirectArgs[0] = (maxGx >= minGx) ? (maxGx - minGx + 1u) : 0u;
    g_murkIndirectArgs[1] = (maxGy >= minGy) ? (maxGy - minGy + 1u) : 0u;
    g_murkIndirectArgs[2] = 1u;
    g_murkIndirectArgs[3] = 0u;
}
