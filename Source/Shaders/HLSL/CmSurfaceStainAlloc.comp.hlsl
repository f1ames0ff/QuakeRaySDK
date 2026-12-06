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

struct SurfaceStainUpdateParams_BT
{
    uint  cpuEventCount;
    uint  decayCursor;
    uint  decayTileCount;
    float simTime;
    float wetDecayRate;
    float heatDecayRate;
    float minDecayStepSec;
    float minHeatDecayStepSec;
};

[[vk::binding(0, 0)]] ConstantBuffer<SurfaceStainUpdateParams_BT> updateParams;
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> stainCounters;
[[vk::binding(2, 0)]] RWStructuredBuffer<ShStainHashEntry> hashTableBuffer;
[[vk::binding(3, 0)]] RWStructuredBuffer<ShExpandedTileStamp> expandedStamps;
[[vk::binding(4, 0)]] RWStructuredBuffer<ShStainTileMeta> tileMeta;
[[vk::binding(5, 0)]] RWStructuredBuffer<uint> tileHead;
[[vk::binding(6, 0)]] RWStructuredBuffer<uint> dirtyTileList;
[[vk::binding(7, 0)]] RWStructuredBuffer<uint> pendingFreeList;
[[vk::binding(8, 0)]] RWStructuredBuffer<uint> freeTileStack;
[[vk::binding(9, 0)]] RWStructuredBuffer<uint> dispatchArgs;

void findHashKey(const uint2 key, out uint outTileIndex, out uint outEmptySlot)
{
    outTileIndex = SURFACE_STAIN_INVALID_INDEX;
    outEmptySlot = SURFACE_STAIN_INVALID_INDEX;

    uint slot = surfaceStainHashKey(key);
    [loop]
    for (uint probe = 0u; probe < 128u; probe++)
    {
        const ShStainHashEntry e = hashTableBuffer[slot];
        if (e.keyLo == 0u && e.keyHi == 0u)
        {
            outEmptySlot = slot;
            return;
        }
        if (e.keyLo == key.x && e.keyHi == key.y)
        {
            outTileIndex = e.tileIndex;
            return;
        }
        slot = (slot + 1u) & SURFACE_STAIN_HASH_MASK;
    }
}

void removeHashKeyBackwardShift(const uint2 key)
{
    if (key.x == 0u && key.y == 0u)
    {
        return;
    }

    uint slot = surfaceStainHashKey(key);
    uint found = SURFACE_STAIN_INVALID_INDEX;
    [loop]
    for (uint probe = 0u; probe < 128u; probe++)
    {
        const ShStainHashEntry e = hashTableBuffer[slot];
        if (e.keyLo == 0u && e.keyHi == 0u)
        {
            return;
        }
        if (e.keyLo == key.x && e.keyHi == key.y)
        {
            found = slot;
            break;
        }
        slot = (slot + 1u) & SURFACE_STAIN_HASH_MASK;
    }

    if (found == SURFACE_STAIN_INVALID_INDEX)
    {
        return;
    }

    uint hole = found;
    uint cur = (hole + 1u) & SURFACE_STAIN_HASH_MASK;
    [loop]
    for (uint step = 0u; step < 128u; step++)
    {
        const ShStainHashEntry e = hashTableBuffer[cur];
        if (e.keyLo == 0u && e.keyHi == 0u)
        {
            break;
        }
        const uint home = surfaceStainHashKey(uint2(e.keyLo, e.keyHi));
        const uint distCurFromHome = (cur - home) & SURFACE_STAIN_HASH_MASK;
        const uint distHoleFromHome = (hole - home) & SURFACE_STAIN_HASH_MASK;
        if (distHoleFromHome < distCurFromHome)
        {
            hashTableBuffer[hole] = e;
            hole = cur;
        }
        cur = (cur + 1u) & SURFACE_STAIN_HASH_MASK;
    }

    ShStainHashEntry emptyEntry;
    emptyEntry.keyLo = 0u;
    emptyEntry.keyHi = 0u;
    emptyEntry.tileIndex = SURFACE_STAIN_INVALID_INDEX;
    emptyEntry.pad = 0u;
    hashTableBuffer[hole] = emptyEntry;
}

uint selectLruVictim(const uint frameSeq)
{
    const uint clockHand = stainCounters[SURFACE_STAIN_CNT_LRU_CLOCK] % SURFACE_STAIN_MAX_TILES;
    uint bestTile = SURFACE_STAIN_INVALID_INDEX;
    uint bestSeq  = 0xFFFFFFFFu;

    [loop]
    for (uint w = 0u; w < SURFACE_STAIN_LRU_WINDOW; w++)
    {
        const uint cand = (clockHand + w) % SURFACE_STAIN_MAX_TILES;
        const ShStainTileMeta m = tileMeta[cand];
        if ((m.flags & SURFACE_STAIN_TILE_FLAG_ACTIVE) == 0u || m.dirtyStampMark == frameSeq)
        {
            continue;
        }
        if (bestTile == SURFACE_STAIN_INVALID_INDEX || m.lastUsedSeq < bestSeq)
        {
            bestTile = cand;
            bestSeq = m.lastUsedSeq;
        }
    }

    if (bestTile == SURFACE_STAIN_INVALID_INDEX)
    {
        [loop]
        for (uint cand = 0u; cand < SURFACE_STAIN_MAX_TILES; cand++)
        {
            const ShStainTileMeta m = tileMeta[cand];
            if ((m.flags & SURFACE_STAIN_TILE_FLAG_ACTIVE) != 0u && m.dirtyStampMark != frameSeq)
            {
                bestTile = cand;
                break;
            }
        }
    }

    if (bestTile != SURFACE_STAIN_INVALID_INDEX)
    {
        stainCounters[SURFACE_STAIN_CNT_LRU_CLOCK] = (bestTile + 1u) % SURFACE_STAIN_MAX_TILES;
    }
    return bestTile;
}

[numthreads(1, 1, 1)]
void main(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    if (dispatchThreadId.x != 0u)
    {
        return;
    }

    const uint frameSeq = stainCounters[SURFACE_STAIN_CNT_FRAME_SEQ] + 1u;
    stainCounters[SURFACE_STAIN_CNT_FRAME_SEQ] = frameSeq;

    // Phase 1: reclaim tiles drained completely dry by CmSurfaceStainDecay.
    const uint freeReqCount = min(stainCounters[SURFACE_STAIN_CNT_PENDING_FREE], SURFACE_STAIN_MAX_TILES);
    [loop]
    for (uint f = 0u; f < freeReqCount; f++)
    {
        const uint tileIdx = pendingFreeList[f];
        if (tileIdx >= SURFACE_STAIN_MAX_TILES)
        {
            continue;
        }
        const ShStainTileMeta meta = tileMeta[tileIdx];
        if ((meta.flags & SURFACE_STAIN_TILE_FLAG_PENDING_FREE) == 0u)
        {
            continue;
        }

        removeHashKeyBackwardShift(uint2(meta.keyLo, meta.keyHi));

        ShStainTileMeta cleared;
        cleared.keyLo = 0u;
        cleared.keyHi = 0u;
        cleared.flags = 0u;
        cleared.lastUsedSeq = 0u;
        cleared.lastDecayTime = 0.0;
        cleared.dirtyStampMark = 0u;
        cleared.lastHeatDecayTime = 0.0;
        cleared.pad1 = 0u;
        tileMeta[tileIdx] = cleared;
        tileHead[tileIdx] = SURFACE_STAIN_INVALID_INDEX;

        const uint freeTop = stainCounters[SURFACE_STAIN_CNT_FREE_TOP];
        if (freeTop < SURFACE_STAIN_MAX_TILES)
        {
            freeTileStack[freeTop] = tileIdx;
            stainCounters[SURFACE_STAIN_CNT_FREE_TOP] = freeTop + 1u;
        }
        if (stainCounters[SURFACE_STAIN_CNT_ACTIVE_TILES] > 0u)
        {
            stainCounters[SURFACE_STAIN_CNT_ACTIVE_TILES]--;
        }
    }

    // Phase 2: allocate tiles and build per-tile stamp linked lists.
    const uint stampCount = min(stainCounters[SURFACE_STAIN_CNT_EXPANDED_STAMPS], SURFACE_STAIN_MAX_TILE_STAMPS);
    uint dirtyCount = 0u;

    [loop]
    for (uint i = 0u; i < stampCount; i++)
    {
        const ShExpandedTileStamp st = expandedStamps[i];
        const uint2 key = uint2(st.keyAndLink.x, st.keyAndLink.y);
        if (key.x == 0u && key.y == 0u)
        {
            continue;
        }

        uint tileIdx = SURFACE_STAIN_INVALID_INDEX;
        uint emptySlot = SURFACE_STAIN_INVALID_INDEX;
        findHashKey(key, tileIdx, emptySlot);

        if (tileIdx == SURFACE_STAIN_INVALID_INDEX)
        {
            bool acquired = false;
            const uint freeTop = stainCounters[SURFACE_STAIN_CNT_FREE_TOP];
            if (freeTop > 0u)
            {
                tileIdx = freeTileStack[freeTop - 1u];
                stainCounters[SURFACE_STAIN_CNT_FREE_TOP] = freeTop - 1u;
                stainCounters[SURFACE_STAIN_CNT_ACTIVE_TILES]++;
                acquired = true;
            }
            else if (stainCounters[SURFACE_STAIN_CNT_NEXT_BUMP] < SURFACE_STAIN_MAX_TILES)
            {
                tileIdx = stainCounters[SURFACE_STAIN_CNT_NEXT_BUMP];
                stainCounters[SURFACE_STAIN_CNT_NEXT_BUMP] = tileIdx + 1u;
                stainCounters[SURFACE_STAIN_CNT_ACTIVE_TILES]++;
                acquired = true;
            }
            else
            {
                const uint victim = selectLruVictim(frameSeq);
                if (victim != SURFACE_STAIN_INVALID_INDEX)
                {
                    removeHashKeyBackwardShift(uint2(tileMeta[victim].keyLo, tileMeta[victim].keyHi));
                    uint dummyFound = SURFACE_STAIN_INVALID_INDEX;
                    findHashKey(key, dummyFound, emptySlot);
                    tileIdx = victim;
                    acquired = (emptySlot != SURFACE_STAIN_INVALID_INDEX);
                }
            }

            if (!acquired || emptySlot == SURFACE_STAIN_INVALID_INDEX || tileIdx >= SURFACE_STAIN_MAX_TILES)
            {
                continue;
            }

            ShStainHashEntry newEntry;
            newEntry.keyLo = key.x;
            newEntry.keyHi = key.y;
            newEntry.tileIndex = tileIdx;
            newEntry.pad = 0u;
            hashTableBuffer[emptySlot] = newEntry;

            ShStainTileMeta newMeta;
            newMeta.keyLo = key.x;
            newMeta.keyHi = key.y;
            newMeta.flags = SURFACE_STAIN_TILE_FLAG_ACTIVE | SURFACE_STAIN_TILE_FLAG_NEEDS_CLEAR;
            newMeta.lastUsedSeq = frameSeq;
            newMeta.lastDecayTime = updateParams.simTime;
            newMeta.dirtyStampMark = 0u;
            newMeta.lastHeatDecayTime = updateParams.simTime;
            newMeta.pad1 = 0u;
            tileMeta[tileIdx] = newMeta;
            tileHead[tileIdx] = SURFACE_STAIN_INVALID_INDEX;
        }

        tileMeta[tileIdx].lastUsedSeq = frameSeq;
        if (st.axisAndSurf.z > 0.002)
        {
            if ((tileMeta[tileIdx].flags & SURFACE_STAIN_TILE_FLAG_HAS_WET) == 0u)
            {
                tileMeta[tileIdx].lastDecayTime = updateParams.simTime;
            }
            tileMeta[tileIdx].flags |= SURFACE_STAIN_TILE_FLAG_HAS_WET | SURFACE_STAIN_TILE_FLAG_HAS_DYNAMIC;
        }
        if (st.axisAndSurf.w > 0.002)
        {
            if ((tileMeta[tileIdx].flags & SURFACE_STAIN_TILE_FLAG_HAS_HEAT) == 0u)
            {
                tileMeta[tileIdx].lastHeatDecayTime = updateParams.simTime;
            }
            tileMeta[tileIdx].flags |= SURFACE_STAIN_TILE_FLAG_HAS_HEAT | SURFACE_STAIN_TILE_FLAG_HAS_DYNAMIC;
        }

        expandedStamps[i].keyAndLink.z = tileHead[tileIdx];
        tileHead[tileIdx] = i;

        if (tileMeta[tileIdx].dirtyStampMark != frameSeq)
        {
            tileMeta[tileIdx].dirtyStampMark = frameSeq;
            if (dirtyCount < SURFACE_STAIN_MAX_TILES)
            {
                dirtyTileList[dirtyCount] = tileIdx;
                dirtyCount++;
            }
        }
    }

    stainCounters[SURFACE_STAIN_CNT_DIRTY_TILES] = dirtyCount;
    stainCounters[SURFACE_STAIN_CNT_HAS_ANY_STAINS] = (stainCounters[SURFACE_STAIN_CNT_ACTIVE_TILES] > 0u) ? 1u : 0u;

    // DispatchIndirect(8, 8, dirtyCount) for Stamp at uint offset 0 (bytes 0..15)
    dispatchArgs[0] = 8u;
    dispatchArgs[1] = 8u;
    dispatchArgs[2] = dirtyCount;
    dispatchArgs[3] = 0u;

    // DispatchIndirect(4, 4, dirtyCount) for MipGen at uint offset 4 (bytes 16..31)
    dispatchArgs[4] = 4u;
    dispatchArgs[5] = 4u;
    dispatchArgs[6] = dirtyCount;
    dispatchArgs[7] = 0u;

    stainCounters[SURFACE_STAIN_CNT_GPU_EVENTS] = 0u;
    stainCounters[SURFACE_STAIN_CNT_EXPANDED_STAMPS] = 0u;
    stainCounters[SURFACE_STAIN_CNT_PENDING_FREE] = 0u;
}
