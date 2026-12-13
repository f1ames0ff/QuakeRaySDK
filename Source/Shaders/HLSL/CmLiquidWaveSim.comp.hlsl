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

struct LiquidWaveSimParams_BT
{
    float4 worldUpAndDt;
    float4 axisXAndTime;
    float4 axisYAndCpuCount;
    uint4  stepAndLimits;
};

[[vk::binding(0, 0)]] ConstantBuffer<LiquidWaveSimParams_BT> simParams;
[[vk::binding(1, 0)]] StructuredBuffer<ShLiquidWaveHashEntry> hashTableBuffer;
[[vk::binding(2, 0)]] StructuredBuffer<ShLiquidWaveTileMeta> tileMeta;
[[vk::binding(3, 0)]] Texture2DArray<float4> readAtlas;
[[vk::binding(4, 0), vk::image_format("rgba16f")]] RWTexture2DArray<float4> writeAtlas;
[[vk::binding(5, 0)]] StructuredBuffer<ShLiquidWaveImpulse> cpuImpulses;
[[vk::binding(6, 0)]] StructuredBuffer<uint> gpuImpulseCounter;
[[vk::binding(7, 0)]] StructuredBuffer<ShLiquidWaveImpulse> gpuImpulses;

groupshared uint sNeighborTiles[3][3];
groupshared uint sNeighborAllocSteps[3][3];

uint lookupTileForSim(const int tx, const int ty, const int zBucket)
{
    const uint2 key = packLiquidWaveKey(tx, ty, zBucket);
    uint slot = hashLiquidWaveKey(key);
    [loop]
    for (uint probe = 0u; probe < 32u; probe++)
    {
        const ShLiquidWaveHashEntry e = hashTableBuffer[slot];
        if (e.keyLo == 0u && e.keyHi == 0u)
        {
            return LIQUID_WAVE_INVALID_TILE;
        }
        if (e.keyLo == key.x && e.keyHi == key.y)
        {
            return e.tileIndex;
        }
        slot = (slot + 1u) & LIQUID_WAVE_HASH_MASK;
    }
    return LIQUID_WAVE_INVALID_TILE;
}

uint findNeighborTileSim(const int tx, const int ty, const float planeHeight, out uint outAllocStep)
{
    outAllocStep = 0u;
    const int z0 = int(round(planeHeight / LIQUID_WAVE_Z_QUANT));
    const int candidates[3] = { z0, z0 - 1, z0 + 1 };
    [unroll]
    for (int i = 0; i < 3; i++)
    {
        const uint tileIdx = lookupTileForSim(tx, ty, candidates[i]);
        if (tileIdx < LIQUID_WAVE_MAX_TILES)
        {
            const ShLiquidWaveTileMeta meta = tileMeta[tileIdx];
            if ((meta.keyHi & 0x80000000u) != 0u && abs(planeHeight - meta.planeHeight) <= 0.45)
            {
                outAllocStep = meta.allocStep;
                return tileIdx;
            }
        }
    }
    return LIQUID_WAVE_INVALID_TILE;
}

float4 sampleStencilCell(const int lx, const int ly, const int dx, const int dy, const float4 fallbackState, const uint stepSeq)
{
    int sx = lx + dx;
    int sy = ly + dy;
    int ox = 1;
    int oy = 1;

    if (sx < int(LIQUID_WAVE_TILE_GUTTER))
    {
        sx += int(LIQUID_WAVE_TILE_INTERIOR);
        ox = 0;
    }
    else if (sx >= int(LIQUID_WAVE_TILE_GUTTER + LIQUID_WAVE_TILE_INTERIOR))
    {
        sx -= int(LIQUID_WAVE_TILE_INTERIOR);
        ox = 2;
    }

    if (sy < int(LIQUID_WAVE_TILE_GUTTER))
    {
        sy += int(LIQUID_WAVE_TILE_INTERIOR);
        oy = 0;
    }
    else if (sy >= int(LIQUID_WAVE_TILE_GUTTER + LIQUID_WAVE_TILE_INTERIOR))
    {
        sy -= int(LIQUID_WAVE_TILE_INTERIOR);
        oy = 2;
    }

    const uint nbTile = sNeighborTiles[oy][ox];
    if (nbTile >= LIQUID_WAVE_MAX_TILES)
    {
        return fallbackState;
    }
    if (sNeighborAllocSteps[oy][ox] == stepSeq)
    {
        return (float4)0.0;
    }
    return readAtlas.Load(int4(sx, sy, int(nbTile), 0));
}

void accumulateImpulse(
    const ShLiquidWaveImpulse imp,
    const float2 cellXY,
    const float planeHeight,
    const uint tileMedium,
    const float3 worldUp,
    const float3 axisX,
    const float3 axisY,
    inout float ioVelImpulse,
    inout float ioFoamImpulse)
{
    if (imp.velAndStrength.w <= 1e-4)
    {
        return;
    }

    const uint impMedium = imp.mediumFlagsAndPad.x;
    if (impMedium != LIQUID_WAVE_MEDIUM_ANY && impMedium != tileMedium)
    {
        return;
    }

    const float radius = max(imp.posAndRadius.w, 0.15);
    const float impZ = dot(imp.posAndRadius.xyz, worldUp);
    if (abs(impZ - planeHeight) > max(radius + 0.65, 1.1))
    {
        return;
    }

    const float2 impXY = float2(dot(imp.posAndRadius.xyz, axisX), dot(imp.posAndRadius.xyz, axisY));
    const float2 r = cellXY - impXY;
    const float distSq = dot(r, r);
    const float maxR = 2.5 * radius;
    if (distSq >= maxR * maxR)
    {
        return;
    }

    const float invR = 1.0 / radius;
    const float q = distSq * invR * invR;
    const uint impFlags = imp.mediumFlagsAndPad.y;
    const float strength = imp.velAndStrength.w;

    if ((impFlags & LIQUID_WAVE_IMPULSE_RING_BIT) != 0u)
    {
        ioVelImpulse += -strength * 2.2 * (1.0 - 0.85 * q) * exp(-1.1 * q);
        ioFoamImpulse += max(0.0, strength - 0.50) * 0.28 * exp(-2.0 * q);
    }

    if ((impFlags & LIQUID_WAVE_IMPULSE_WAKE_BIT) != 0u)
    {
        const float2 velXY = float2(dot(imp.velAndStrength.xyz, axisX), dot(imp.velAndStrength.xyz, axisY));
        const float speed = length(velXY);
        if (speed > 0.15)
        {
            const float2 fwd = velXY / speed;
            const float2 side = float2(-fwd.y, fwd.x);
            const float along = dot(r, fwd) * invR;
            const float lat = abs(dot(r, side)) * invR;
            const float trailSpread = 0.65 + 0.45 * max(-along, 0.0);
            const float latEnv = exp(-(lat * lat) / (trailSpread * trailSpread));

            // Bow push ahead and trough behind, forming a clean V-shaped Kelvin wake.
            const float bow = exp(-(along - 0.55) * (along - 0.55) * 2.8) * 1.15;
            const float trough = -exp(-(along + 0.45) * (along + 0.45) * 1.9) * 0.95;
            const float ripple = cos(along * 5.2 - simParams.axisXAndTime.w * 2.0) * 0.25 *
                                 exp(-abs(along + 1.0) * 0.9);
            ioVelImpulse += strength * latEnv * (bow + trough + ripple);

            const float wakeFoamEnv = exp(-(along + 0.35) * (along + 0.35) * 1.1) * latEnv;
            ioFoamImpulse += clamp(strength * 0.14, 0.0, 0.22) * wakeFoamEnv;
        }
    }
}

[numthreads(8, 8, 1)]
void main(
    uint3 dispatchThreadId : SV_DispatchThreadID,
    uint  groupIndex       : SV_GroupIndex)
{
    const uint lx = dispatchThreadId.x;
    const uint ly = dispatchThreadId.y;
    const uint tileIdx = dispatchThreadId.z;
    if (lx >= LIQUID_WAVE_TILE_RES || ly >= LIQUID_WAVE_TILE_RES || tileIdx >= LIQUID_WAVE_MAX_TILES)
    {
        return;
    }

    const ShLiquidWaveTileMeta meta = tileMeta[tileIdx];
    const uint stepSeq = simParams.stepAndLimits.x;
    const float simTime = simParams.axisXAndTime.w;
    const float lastActiveTime = asfloat(meta.pad0);
    const float idleTime = (simTime >= lastActiveTime) ? (simTime - lastActiveTime) : 0.0;
    const bool retiredDone = (idleTime > 12.6 && stepSeq > meta.lastActiveStep + 4u) ||
                             (stepSeq > meta.lastActiveStep + 3602u);
    const bool retireClearing = (idleTime > 12.0 && stepSeq > meta.lastActiveStep + 2u) ||
                                (stepSeq > meta.lastActiveStep + 3600u);
    if ((meta.keyHi & 0x80000000u) == 0u || retiredDone)
    {
        return;
    }
    if (retireClearing)
    {
        writeAtlas[int3(lx, ly, tileIdx)] = (float4)0.0;
        return;
    }

    int tx, ty, zBucket;
    unpackLiquidWaveKey(meta.keyLo, meta.keyHi, tx, ty, zBucket);

    if (groupIndex < 9u)
    {
        const int ox = int(groupIndex % 3u) - 1;
        const int oy = int(groupIndex / 3u) - 1;
        if (ox == 0 && oy == 0)
        {
            sNeighborTiles[1][1] = tileIdx;
            sNeighborAllocSteps[1][1] = meta.allocStep;
        }
        else
        {
            uint nbAlloc = 0u;
            sNeighborTiles[oy + 1][ox + 1] = findNeighborTileSim(tx + ox, ty + oy, meta.planeHeight, nbAlloc);
            sNeighborAllocSteps[oy + 1][ox + 1] = nbAlloc;
        }
    }
    GroupMemoryBarrierWithGroupSync();

    const float4 center = (meta.allocStep == stepSeq) ? (float4)0.0 : readAtlas.Load(int4(lx, ly, int(tileIdx), 0));

    const float4 nN = sampleStencilCell(int(lx), int(ly), 0, 1, center, stepSeq);
    const float4 nS = sampleStencilCell(int(lx), int(ly), 0, -1, center, stepSeq);
    const float4 nE = sampleStencilCell(int(lx), int(ly), 1, 0, center, stepSeq);
    const float4 nW = sampleStencilCell(int(lx), int(ly), -1, 0, center, stepSeq);
    const float4 nNE = sampleStencilCell(int(lx), int(ly), 1, 1, center, stepSeq);
    const float4 nNW = sampleStencilCell(int(lx), int(ly), -1, 1, center, stepSeq);
    const float4 nSE = sampleStencilCell(int(lx), int(ly), 1, -1, center, stepSeq);
    const float4 nSW = sampleStencilCell(int(lx), int(ly), -1, -1, center, stepSeq);

    const float invDxSq = 1.0 / (LIQUID_WAVE_TEXEL_SIZE * LIQUID_WAVE_TEXEL_SIZE * 6.0);
    const float laplacian =
        (4.0 * (nN.x + nS.x + nE.x + nW.x) + (nNE.x + nNW.x + nSE.x + nSW.x) - 20.0 * center.x) * invDxSq;

    const float dt = clamp(simParams.worldUpAndDt.w, 0.0, 0.020);
    const float tailFade = smoothstep(3.5, 10.5, idleTime);
    const float effDamp = meta.damping + 3.2 * tailFade;
    const float c = meta.waveSpeed;
    const float restore = -(0.30 * meta.damping + 2.6 * tailFade) * center.x;
    float vel = center.y + (c * c * laplacian + restore) * dt;
    vel *= exp(-effDamp * dt);

    const float3 worldUp = safeNormalize(simParams.worldUpAndDt.xyz);
    const float3 axisX = simParams.axisXAndTime.xyz;
    const float3 axisY = simParams.axisYAndCpuCount.xyz;
    const float2 cellXY = float2(
        (float(tx * int(LIQUID_WAVE_TILE_INTERIOR) + int(lx) - int(LIQUID_WAVE_TILE_GUTTER)) + 0.5) * LIQUID_WAVE_TEXEL_SIZE,
        (float(ty * int(LIQUID_WAVE_TILE_INTERIOR) + int(ly) - int(LIQUID_WAVE_TILE_GUTTER)) + 0.5) * LIQUID_WAVE_TEXEL_SIZE);

    float velImpulse = 0.0;
    float foamImpulse = 0.0;
    const uint cpuCount = min(asuint(simParams.axisYAndCpuCount.w), LIQUID_WAVE_MAX_CPU_IMPULSES);
    const uint gpuCount = min(gpuImpulseCounter[0], min(simParams.stepAndLimits.y, LIQUID_WAVE_MAX_GPU_IMPULSES));

    [loop]
    for (uint i = 0u; i < cpuCount; i++)
    {
        accumulateImpulse(cpuImpulses[i], cellXY, meta.planeHeight, meta.mediumKind,
                          worldUp, axisX, axisY, velImpulse, foamImpulse);
    }
    [loop]
    for (uint j = 0u; j < gpuCount; j++)
    {
        accumulateImpulse(gpuImpulses[j], cellXY, meta.planeHeight, meta.mediumKind,
                          worldUp, axisX, axisY, velImpulse, foamImpulse);
    }

    vel += velImpulse;
    float h = (center.x + vel * dt) * exp(-2.4 * tailFade * dt);
    if (abs(h) > meta.maxAmplitude)
    {
        h = clamp(h, -meta.maxAmplitude, meta.maxAmplitude);
        vel *= 0.5;
    }

    // Softly absorb outgoing ripples at open outer gutter borders when neighbor tile is absent.
    const bool atOuterBorder = (lx < 2u || lx >= LIQUID_WAVE_TILE_RES - 2u || ly < 2u || ly >= LIQUID_WAVE_TILE_RES - 2u);
    if (atOuterBorder)
    {
        h *= 0.90;
        vel *= 0.85;
    }

    const float slope = length(float2(nE.x - nW.x, nN.x - nS.x)) / (2.0 * LIQUID_WAVE_TEXEL_SIZE);
    const float crestBias = (meta.mediumKind == LIQUID_WAVE_MEDIUM_LAVA) ? 0.14 : 0.35;
    const float crestMetric = saturate((abs(h) / max(meta.maxAmplitude, 0.04)) * 0.55 + slope * 0.95 - crestBias);
    const float foam = saturate(max(center.z * exp(-(2.20 + 2.5 * tailFade) * dt), crestMetric * 0.65 * (1.0 - tailFade)) + foamImpulse);
    const float crestEnergy = saturate(max(center.w * exp(-(2.00 + 2.5 * tailFade) * dt), crestMetric * 0.85 * (1.0 - tailFade)) + foamImpulse * 0.15);

    writeAtlas[int3(lx, ly, tileIdx)] = float4(h, vel, foam, crestEnergy);
}
