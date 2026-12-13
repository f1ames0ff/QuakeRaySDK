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

struct LiquidWaveAllocParams_BT
{
    float4 worldUpAndMargin;
    float4 axisXAndTime;
    float4 axisYAndCpuCount;
    uint4  stepAndLimits;
};

[[vk::binding(0, 0)]] ConstantBuffer<LiquidWaveAllocParams_BT> allocParams;
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> waveCounters;
[[vk::binding(2, 0)]] RWStructuredBuffer<ShLiquidWaveHashEntry> hashTableBuffer;
[[vk::binding(3, 0)]] RWStructuredBuffer<ShLiquidWaveTileMeta> tileMeta;
[[vk::binding(4, 0)]] StructuredBuffer<ShLiquidWaveImpulse> cpuImpulses;
[[vk::binding(5, 0)]] StructuredBuffer<uint> gpuImpulseCounter;
[[vk::binding(6, 0)]] StructuredBuffer<ShLiquidWaveImpulse> gpuImpulses;

void findHashKey(const uint2 key, out uint outTileIndex, out uint outEmptySlot)
{
    outTileIndex = LIQUID_WAVE_INVALID_TILE;
    outEmptySlot = LIQUID_WAVE_INVALID_TILE;

    uint slot = hashLiquidWaveKey(key);
    [loop]
    for (uint probe = 0u; probe < 128u; probe++)
    {
        const ShLiquidWaveHashEntry e = hashTableBuffer[slot];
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
        slot = (slot + 1u) & LIQUID_WAVE_HASH_MASK;
    }
}

void removeHashKeyBackwardShift(const uint2 key)
{
    if (key.x == 0u && key.y == 0u)
    {
        return;
    }

    uint slot = hashLiquidWaveKey(key);
    uint found = LIQUID_WAVE_INVALID_TILE;
    [loop]
    for (uint probe = 0u; probe < 128u; probe++)
    {
        const ShLiquidWaveHashEntry e = hashTableBuffer[slot];
        if (e.keyLo == 0u && e.keyHi == 0u)
        {
            return;
        }
        if (e.keyLo == key.x && e.keyHi == key.y)
        {
            found = slot;
            break;
        }
        slot = (slot + 1u) & LIQUID_WAVE_HASH_MASK;
    }

    if (found == LIQUID_WAVE_INVALID_TILE)
    {
        return;
    }

    uint hole = found;
    uint cur = (hole + 1u) & LIQUID_WAVE_HASH_MASK;
    [loop]
    for (uint step = 0u; step < 128u; step++)
    {
        const ShLiquidWaveHashEntry e = hashTableBuffer[cur];
        if (e.keyLo == 0u && e.keyHi == 0u)
        {
            break;
        }
        const uint home = hashLiquidWaveKey(uint2(e.keyLo, e.keyHi));
        const uint distCurFromHome = (cur - home) & LIQUID_WAVE_HASH_MASK;
        const uint distHoleFromHome = (hole - home) & LIQUID_WAVE_HASH_MASK;
        if (distHoleFromHome < distCurFromHome)
        {
            hashTableBuffer[hole] = e;
            hole = cur;
        }
        cur = (cur + 1u) & LIQUID_WAVE_HASH_MASK;
    }

    ShLiquidWaveHashEntry emptyEntry;
    emptyEntry.keyLo = 0u;
    emptyEntry.keyHi = 0u;
    emptyEntry.tileIndex = LIQUID_WAVE_INVALID_TILE;
    emptyEntry.pad = 0u;
    hashTableBuffer[hole] = emptyEntry;
}

uint selectLruVictim(const uint stepSeq)
{
    const uint clockHand = waveCounters[1] % LIQUID_WAVE_MAX_TILES;
    uint bestTile = LIQUID_WAVE_INVALID_TILE;
    uint bestStep = 0xFFFFFFFFu;

    [loop]
    for (uint w = 0u; w < 64u; w++)
    {
        const uint idx = (clockHand + w) % LIQUID_WAVE_MAX_TILES;
        const ShLiquidWaveTileMeta meta = tileMeta[idx];
        if ((meta.keyHi & 0x80000000u) == 0u)
        {
            continue;
        }
        if (meta.lastActiveStep < bestStep)
        {
            bestStep = meta.lastActiveStep;
            bestTile = idx;
        }
    }

    waveCounters[1] = (clockHand + 64u) % LIQUID_WAVE_MAX_TILES;
    if (bestStep >= stepSeq)
    {
        return clockHand;
    }
    return bestTile;
}

void getMediumPhysics(const uint mediumKind, out float outSpeed, out float outDamp, out float outMaxAmp)
{
    if (mediumKind == LIQUID_WAVE_MEDIUM_SLIME)
    {
        outSpeed = 1.9;
        outDamp = 1.30;
        outMaxAmp = 0.16;
        return;
    }
    if (mediumKind == LIQUID_WAVE_MEDIUM_LAVA)
    {
        outSpeed = 2.15;
        outDamp = 0.72;
        outMaxAmp = 0.28;
        return;
    }
    outSpeed = 2.6;
    outDamp = 1.15;
    outMaxAmp = 0.20;
}

void touchOrAllocTile(
    const int tx,
    const int ty,
    const int zBucket,
    const float planeHeight,
    const uint mediumKind,
    const uint stepSeq,
    const float simTime)
{
    const uint2 key = packLiquidWaveKey(tx, ty, zBucket);
    uint tileIdx = LIQUID_WAVE_INVALID_TILE;
    uint emptySlot = LIQUID_WAVE_INVALID_TILE;
    findHashKey(key, tileIdx, emptySlot);

    if (tileIdx < LIQUID_WAVE_MAX_TILES)
    {
        tileMeta[tileIdx].lastActiveStep = stepSeq;
        tileMeta[tileIdx].pad0 = asuint(simTime);
        if (mediumKind != LIQUID_WAVE_MEDIUM_ANY)
        {
            float spd, damp, amp;
            getMediumPhysics(mediumKind, spd, damp, amp);
            tileMeta[tileIdx].mediumKind = mediumKind;
            tileMeta[tileIdx].waveSpeed = spd;
            tileMeta[tileIdx].damping = damp;
            tileMeta[tileIdx].maxAmplitude = amp;
        }
        return;
    }

    if (emptySlot == LIQUID_WAVE_INVALID_TILE)
    {
        return;
    }

    bool acquired = false;
    if (waveCounters[0] < LIQUID_WAVE_MAX_TILES)
    {
        tileIdx = waveCounters[0];
        waveCounters[0] = tileIdx + 1u;
        acquired = true;
    }
    else
    {
        const uint victim = selectLruVictim(stepSeq);
        if (victim < LIQUID_WAVE_MAX_TILES)
        {
            removeHashKeyBackwardShift(uint2(tileMeta[victim].keyLo, tileMeta[victim].keyHi));
            uint dummyFound = LIQUID_WAVE_INVALID_TILE;
            findHashKey(key, dummyFound, emptySlot);
            tileIdx = victim;
            acquired = (emptySlot != LIQUID_WAVE_INVALID_TILE);
        }
    }

    if (!acquired || emptySlot == LIQUID_WAVE_INVALID_TILE || tileIdx >= LIQUID_WAVE_MAX_TILES)
    {
        return;
    }

    ShLiquidWaveHashEntry newEntry;
    newEntry.keyLo = key.x;
    newEntry.keyHi = key.y;
    newEntry.tileIndex = tileIdx;
    newEntry.pad = 0u;
    hashTableBuffer[emptySlot] = newEntry;

    const uint effectiveMedium = (mediumKind != LIQUID_WAVE_MEDIUM_ANY) ? mediumKind : LIQUID_WAVE_MEDIUM_WATER;
    float spd, damp, amp;
    getMediumPhysics(effectiveMedium, spd, damp, amp);

    ShLiquidWaveTileMeta newMeta;
    newMeta.keyLo = key.x;
    newMeta.keyHi = key.y;
    newMeta.allocStep = stepSeq;
    newMeta.lastActiveStep = stepSeq;
    newMeta.planeHeight = planeHeight;
    newMeta.waveSpeed = spd;
    newMeta.damping = damp;
    newMeta.maxAmplitude = amp;
    newMeta.mediumKind = effectiveMedium;
    newMeta.flags = 0u;
    newMeta.pad0 = asuint(simTime);
    newMeta.pad1 = 0u;
    tileMeta[tileIdx] = newMeta;
}

void processImpulse(
    const ShLiquidWaveImpulse imp,
    const float3 worldUp,
    const float3 axisX,
    const float3 axisY,
    const uint stepSeq,
    const float simTime)
{
    if (imp.velAndStrength.w <= 1e-4)
    {
        return;
    }

    const float px = dot(imp.posAndRadius.xyz, axisX);
    const float py = dot(imp.posAndRadius.xyz, axisY);
    const float pz = dot(imp.posAndRadius.xyz, worldUp);
    const float radius = max(imp.posAndRadius.w, 0.15);
    const float margin = clamp(radius * 2.5, 2.5, 6.5);

    const int txCenter = int(floor(px / LIQUID_WAVE_TILE_WORLD_SIZE));
    const int tyCenter = int(floor(py / LIQUID_WAVE_TILE_WORLD_SIZE));
    const int minTx = max(txCenter - 1, int(floor((px - margin) / LIQUID_WAVE_TILE_WORLD_SIZE)));
    const int maxTx = min(txCenter + 1, int(floor((px + margin) / LIQUID_WAVE_TILE_WORLD_SIZE)));
    const int minTy = max(tyCenter - 1, int(floor((py - margin) / LIQUID_WAVE_TILE_WORLD_SIZE)));
    const int maxTy = min(tyCenter + 1, int(floor((py + margin) / LIQUID_WAVE_TILE_WORLD_SIZE)));
    const int zBucket = int(round(pz / LIQUID_WAVE_Z_QUANT));
    const uint medium = imp.mediumFlagsAndPad.x;

    [loop]
    for (int ty = minTy; ty <= maxTy; ty++)
    {
        [loop]
        for (int tx = minTx; tx <= maxTx; tx++)
        {
            touchOrAllocTile(tx, ty, zBucket, pz, medium, stepSeq, simTime);
        }
    }
}

[numthreads(1, 1, 1)]
void main(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    if (dispatchThreadId.x != 0u || dispatchThreadId.y != 0u || dispatchThreadId.z != 0u)
    {
        return;
    }

    const float3 worldUp = safeNormalize(allocParams.worldUpAndMargin.xyz);
    const float3 axisX = allocParams.axisXAndTime.xyz;
    const float simTime = allocParams.axisXAndTime.w;
    const float3 axisY = allocParams.axisYAndCpuCount.xyz;
    const uint cpuCount = min(asuint(allocParams.axisYAndCpuCount.w), LIQUID_WAVE_MAX_CPU_IMPULSES);
    const uint gpuCount = min(gpuImpulseCounter[0], min(allocParams.stepAndLimits.y, LIQUID_WAVE_MAX_GPU_IMPULSES));
    const uint stepSeq = allocParams.stepAndLimits.x;

    [loop]
    for (uint i = 0u; i < cpuCount; i++)
    {
        processImpulse(cpuImpulses[i], worldUp, axisX, axisY, stepSeq, simTime);
    }

    [loop]
    for (uint j = 0u; j < gpuCount; j++)
    {
        processImpulse(gpuImpulses[j], worldUp, axisX, axisY, stepSeq, simTime);
    }
}
