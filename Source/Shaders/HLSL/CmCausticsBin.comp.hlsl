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

[[vk::binding(0, DESC_SET_CAUSTICS)]] StructuredBuffer<CausticsParams_BT> causticsParams;
[[vk::binding(1, DESC_SET_CAUSTICS)]] StructuredBuffer<CausticsPhoton> causticsPhotons;
[[vk::binding(2, DESC_SET_CAUSTICS)]] RWStructuredBuffer<uint> causticsIndices;

groupshared uint groupBounds[(CAUSTICS_MAX_BIN_LEVEL + 1u) * CAUSTICS_BIN_LEVEL_WORDS];

[numthreads(8, 8, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID, uint groupIndex : SV_GroupIndex)
{
    for (uint word = groupIndex; word < CAUSTICS_INDEX_HEADER_WORDS - 1u; word += 64u)
    {
        groupBounds[word] = word % CAUSTICS_BIN_LEVEL_WORDS < 3u ? 0xFFFFFFFFu : 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    const CausticsParams_BT params = causticsParams[0];
    const uint resolution = params.gridSize.x;
    if (dispatchThreadID.x < resolution && dispatchThreadID.y < resolution)
    {
        const uint index = dispatchThreadID.y * resolution + dispatchThreadID.x;
        const CausticsPhoton photon = causticsPhotons[index];
        if (photon.position.w != 0.0)
        {
            const uint recordCount = resolution * resolution;
            const uint level = min((uint)photon.normal.w, CAUSTICS_MAX_BIN_LEVEL);
            const float cellSize = params.gatherParams.x * float(1u << level);
            const int3 cell = (int3)floor(photon.position.xyz / cellSize);
            uint previous;
            InterlockedExchange(causticsIndices[CAUSTICS_INDEX_HEADER_WORDS +
                causticsHashCell(cell, recordCount, level)], index, previous);
            causticsIndices[CAUSTICS_INDEX_HEADER_WORDS + recordCount + index] = previous;

            const uint local = level * CAUSTICS_BIN_LEVEL_WORDS;
            const uint3 position = uint3(causticsOrderedFloat(photon.position.x),
                causticsOrderedFloat(photon.position.y), causticsOrderedFloat(photon.position.z));
            InterlockedMin(groupBounds[local], position.x);
            InterlockedMin(groupBounds[local + 1u], position.y);
            InterlockedMin(groupBounds[local + 2u], position.z);
            InterlockedMax(groupBounds[local + 3u], position.x);
            InterlockedMax(groupBounds[local + 4u], position.y);
            InterlockedMax(groupBounds[local + 5u], position.z);
            InterlockedMax(groupBounds[local + 6u], asuint(max(photon.footprintX.w, photon.footprintY.w)));
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if (groupIndex <= CAUSTICS_MAX_BIN_LEVEL)
    {
        const uint local = groupIndex * CAUSTICS_BIN_LEVEL_WORDS;
        if (groupBounds[local + 6u] != 0u)
        {
            const uint global = 1u + local;
            InterlockedMin(causticsIndices[global], groupBounds[local]);
            InterlockedMin(causticsIndices[global + 1u], groupBounds[local + 1u]);
            InterlockedMin(causticsIndices[global + 2u], groupBounds[local + 2u]);
            InterlockedMax(causticsIndices[global + 3u], groupBounds[local + 3u]);
            InterlockedMax(causticsIndices[global + 4u], groupBounds[local + 4u]);
            InterlockedMax(causticsIndices[global + 5u], groupBounds[local + 5u]);
            InterlockedMax(causticsIndices[global + 6u], groupBounds[local + 6u]);
            InterlockedOr(causticsIndices[0], 1u << groupIndex);
        }
    }
}
