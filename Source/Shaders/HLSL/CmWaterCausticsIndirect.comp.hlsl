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

#define DESC_SET_CAUSTICS_INDIRECT 0

#include "ShaderCommonHLSLFunc.hlsli"
#include "WaterCaustics.hlsli"

[[vk::binding(0, DESC_SET_CAUSTICS_INDIRECT)]] ConstantBuffer<WaterCausticsParams_BT> causticsParams;
[[vk::binding(1, DESC_SET_CAUSTICS_INDIRECT)]] RWStructuredBuffer<uint>               g_causticsBboxState;
[[vk::binding(2, DESC_SET_CAUSTICS_INDIRECT)]] RWStructuredBuffer<uint>               g_causticsIndirectArgs;

[numthreads(1, 1, 1)]
void main()
{
    const WaterCausticsParams_BT params = causticsParams;
    const uint fullW = params.countsAndSize.y;
    const uint fullH = params.countsAndSize.z;
    const uint sep = params.halfAndSepSize.w;
    const uint oddW = (fullW > sep) ? (fullW - sep) : 0u;
    const uint maxFieldW = max(sep, oddW);

    const uint curMinHx = g_causticsBboxState[6];
    const uint curMinHy = g_causticsBboxState[7];
    const uint curMaxHx = g_causticsBboxState[8];
    const uint curMaxHy = g_causticsBboxState[9];

    // Reset current-frame atomic accumulators for the next dispatch on this slot.
    g_causticsBboxState[6] = 0xFFFFu;
    g_causticsBboxState[7] = 0xFFFFu;
    g_causticsBboxState[8] = 0u;
    g_causticsBboxState[9] = 0u;

    if (maxFieldW == 0u || fullH == 0u)
    {
        g_causticsBboxState[0] = 0u;
        g_causticsBboxState[1] = 0u;
        g_causticsBboxState[2] = 0xFFFFu;
        g_causticsBboxState[3] = 0xFFFFu;
        g_causticsBboxState[4] = 0u;
        g_causticsBboxState[5] = 0u;
        g_causticsIndirectArgs[0] = 0u;
        g_causticsIndirectArgs[1] = 0u;
        g_causticsIndirectArgs[2] = 0u;
        g_causticsIndirectArgs[3] = 0u;
        return;
    }

    const uint maxGxLimit = (maxFieldW - 1u) >> 3u;
    const uint maxGyLimit = (fullH - 1u) >> 3u;

    const uint prevMinGx = g_causticsBboxState[2];
    const uint prevMinGy = g_causticsBboxState[3];
    const uint prevMaxGx = g_causticsBboxState[4];
    const uint prevMaxGy = g_causticsBboxState[5];
    const bool hasPrev = (prevMinGx <= prevMaxGx) && (prevMinGy <= prevMaxGy);

    const bool hasCur = (curMinHx <= curMaxHx) && (curMinHy <= curMaxHy);
    uint curMinGx = 0xFFFFu;
    uint curMinGy = 0xFFFFu;
    uint curMaxGx = 0u;
    uint curMaxGy = 0u;
    if (hasCur)
    {
        // Pad by 16 full-res pixels (8 half-res pixels >= max bilateral radius 6) on every side.
        const uint minPx = (curMinHx * 2u > 16u) ? (curMinHx * 2u - 16u) : 0u;
        const uint maxPx = min(curMaxHx * 2u + 17u, maxFieldW - 1u);
        const uint minPy = (curMinHy * 2u > 16u) ? (curMinHy * 2u - 16u) : 0u;
        const uint maxPy = min(curMaxHy * 2u + 17u, fullH - 1u);
        curMinGx = min(minPx >> 3u, maxGxLimit);
        curMaxGx = min(maxPx >> 3u, maxGxLimit);
        curMinGy = min(minPy >> 3u, maxGyLimit);
        curMaxGy = min(maxPy >> 3u, maxGyLimit);
    }

    g_causticsBboxState[2] = curMinGx;
    g_causticsBboxState[3] = curMinGy;
    g_causticsBboxState[4] = curMaxGx;
    g_causticsBboxState[5] = curMaxGy;

    if (!hasCur && !hasPrev)
    {
        g_causticsBboxState[0] = 0u;
        g_causticsBboxState[1] = 0u;
        g_causticsIndirectArgs[0] = 0u;
        g_causticsIndirectArgs[1] = 0u;
        g_causticsIndirectArgs[2] = 0u;
        g_causticsIndirectArgs[3] = 0u;
        return;
    }

    const uint uMinGx = min(hasCur ? curMinGx : 0xFFFFu, hasPrev ? prevMinGx : 0xFFFFu);
    const uint uMinGy = min(hasCur ? curMinGy : 0xFFFFu, hasPrev ? prevMinGy : 0xFFFFu);
    const uint uMaxGx = min(max(hasCur ? curMaxGx : 0u, hasPrev ? prevMaxGx : 0u), maxGxLimit);
    const uint uMaxGy = min(max(hasCur ? curMaxGy : 0u, hasPrev ? prevMaxGy : 0u), maxGyLimit);

    g_causticsBboxState[0] = uMinGx;
    g_causticsBboxState[1] = uMinGy;
    g_causticsIndirectArgs[0] = (uMaxGx >= uMinGx) ? (uMaxGx - uMinGx + 1u) : 0u;
    g_causticsIndirectArgs[1] = (uMaxGy >= uMinGy) ? (uMaxGy - uMinGy + 1u) : 0u;
    g_causticsIndirectArgs[2] = 2u;
    g_causticsIndirectArgs[3] = 0u;
}
