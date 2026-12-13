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

#ifndef LIQUID_WAVES_HLSLI_
#define LIQUID_WAVES_HLSLI_

#define LIQUID_WAVE_MAX_TILES         128u
#define LIQUID_WAVE_TILE_RES          64u
#define LIQUID_WAVE_TILE_GUTTER       4u
#define LIQUID_WAVE_TILE_INTERIOR     56u
#define LIQUID_WAVE_TEXEL_SIZE        0.125
#define LIQUID_WAVE_TILE_WORLD_SIZE   7.0
#define LIQUID_WAVE_HASH_CAPACITY     1024u
#define LIQUID_WAVE_HASH_MASK         1023u
#define LIQUID_WAVE_INVALID_TILE      0xFFFFFFFFu
#define LIQUID_WAVE_Z_QUANT           0.5
#define LIQUID_WAVE_MIP_COUNT         3u
#define LIQUID_WAVE_MAX_CPU_IMPULSES  128u
#define LIQUID_WAVE_MAX_GPU_IMPULSES  256u
#define LIQUID_WAVE_IMPULSE_RING_BIT  (1u << 0)
#define LIQUID_WAVE_IMPULSE_WAKE_BIT  (1u << 1)
#define LIQUID_WAVE_MEDIUM_ANY        0u
#define LIQUID_WAVE_MEDIUM_WATER      1u
#define LIQUID_WAVE_MEDIUM_SLIME      2u
#define LIQUID_WAVE_MEDIUM_LAVA       3u

struct ShLiquidWaveHashEntry
{
    uint keyLo;
    uint keyHi;
    uint tileIndex;
    uint pad;
};

struct ShLiquidWaveTileMeta
{
    uint  keyLo;
    uint  keyHi;
    uint  allocStep;
    uint  lastActiveStep;
    float planeHeight;
    float waveSpeed;
    float damping;
    float maxAmplitude;
    uint  mediumKind;
    uint  flags;
    uint  pad0;
    uint  pad1;
};

struct ShLiquidWaveImpulse
{
    float4 posAndRadius;
    float4 velAndStrength;
    uint4  mediumFlagsAndPad;
};

struct ShLiquidWaveGeomTransform
{
    float4 localFromWorld0;
    float4 localFromWorld1;
    float4 localFromWorld2;
    float4 modelRow0;
    float4 modelRow1;
    float4 modelRow2;
};

struct ShLiquidWaveRestVertex
{
    float4 worldRestPosAndShore;
    float4 worldRestNormalAndMaxAmp;
    uint   dstBaseSlot0Vertex;
    uint   ringStrideVertices;
    uint   transformIndex;
    uint   packedPoolAndMedium;
};

void buildLiquidWaveBasis(const float3 sceneUp, out float3 outAxisX, out float3 outAxisY)
{
    const float3 up = safeNormalize(sceneUp);
    const bool useZRef = abs(up.z) < 0.9;
    const float3 ref = float3(0.0, useZRef ? 0.0 : 1.0, useZRef ? 1.0 : 0.0);
    outAxisX = safeNormalize(cross(ref, up));
    outAxisY = safeNormalize(cross(up, outAxisX));
}

uint2 packLiquidWaveKey(const int tx, const int ty, const int zBucket)
{
    const uint xBits = uint(clamp(tx, -32767, 32767) + 32768) & 0xFFFFu;
    const uint yBits = uint(clamp(ty, -32767, 32767) + 32768) & 0xFFFFu;
    const uint zBits = uint(clamp(zBucket, -32767, 32767) + 32768) & 0xFFFFu;
    return uint2(xBits | (yBits << 16u), zBits | 0x80000000u);
}

void unpackLiquidWaveKey(const uint keyLo, const uint keyHi, out int tx, out int ty, out int zBucket)
{
    tx = int(keyLo & 0xFFFFu) - 32768;
    ty = int((keyLo >> 16u) & 0xFFFFu) - 32768;
    zBucket = int(keyHi & 0xFFFFu) - 32768;
}

uint hashLiquidWaveKey(const uint2 key)
{
    uint h = key.x * 0x9E3779B9u ^ key.y * 0x85EBCA6Bu;
    h ^= h >> 16u;
    h *= 0x7FEB352Du;
    h ^= h >> 15u;
    return h & LIQUID_WAVE_HASH_MASK;
}

uint unpackRestPoolZBucket(const uint packed)
{
    return packed & 0xFFFFu;
}

int decodeRestZBucket(const uint packed)
{
    return int(packed & 0xFFFFu) - 32768;
}

uint unpackRestMedium(const uint packed)
{
    return (packed >> 16u) & 0xFu;
}

// Gentle analytical background swell matching C++ rest surfaces smoothly across batch seams.
void evalLiquidAmbientWave(
    const float2 worldXY,
    const float simTime,
    const uint mediumKind,
    out float outH,
    out float2 outGradXY)
{
    const float ampScale = (mediumKind == LIQUID_WAVE_MEDIUM_WATER) ? 0.022
                         : (mediumKind == LIQUID_WAVE_MEDIUM_SLIME) ? 0.013
                                                                    : 0.042;
    const float speed = (mediumKind == LIQUID_WAVE_MEDIUM_LAVA) ? 0.82 : 0.95;
    const float p1 = worldXY.x * 1.45 + worldXY.y * 0.95 + simTime * speed * 1.35;
    const float p2 = worldXY.x * -1.10 + worldXY.y * 1.65 - simTime * speed * 1.05;
    const float p3 = worldXY.x * 2.40 + worldXY.y * -2.10 + simTime * speed * 1.75;

    const float s1 = sin(p1);
    const float c1 = cos(p1);
    const float s2 = sin(p2);
    const float c2 = cos(p2);
    const float s3 = sin(p3);
    const float c3 = cos(p3);

    outH = ampScale * (0.50 * s1 + 0.34 * s2 + 0.16 * s3);
    outGradXY = ampScale * (
        0.50 * c1 * float2(1.45, 0.95) +
        0.34 * c2 * float2(-1.10, 1.65) +
        0.16 * c3 * float2(2.40, -2.10));
}

#if defined(DESC_SET_LIQUID_WAVES)

[[vk::binding(0, DESC_SET_LIQUID_WAVES)]] StructuredBuffer<uint> liquidWaveCounters;
[[vk::binding(1, DESC_SET_LIQUID_WAVES)]] StructuredBuffer<ShLiquidWaveHashEntry> liquidWaveHashTable;
[[vk::binding(2, DESC_SET_LIQUID_WAVES)]] StructuredBuffer<ShLiquidWaveTileMeta> liquidWaveTileMeta;
[[vk::binding(3, DESC_SET_LIQUID_WAVES)]] Texture2DArray<float4> liquidWaveAtlas;
[[vk::binding(4, DESC_SET_LIQUID_WAVES)]] SamplerState liquidWaveSampler;

uint lookupLiquidWaveTileExact(const int tx, const int ty, const int zBucket)
{
    const uint2 key = packLiquidWaveKey(tx, ty, zBucket);
    uint slot = hashLiquidWaveKey(key);
    [loop]
    for (uint probe = 0u; probe < 32u; probe++)
    {
        const ShLiquidWaveHashEntry e = liquidWaveHashTable[slot];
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

uint findLiquidWaveTile(const int tx, const int ty, const float worldZ)
{
    const int z0 = int(round(worldZ / LIQUID_WAVE_Z_QUANT));
    const int candidates[3] = { z0, z0 - 1, z0 + 1 };
    [unroll]
    for (int i = 0; i < 3; i++)
    {
        const uint tileIdx = lookupLiquidWaveTileExact(tx, ty, candidates[i]);
        if (tileIdx < LIQUID_WAVE_MAX_TILES)
        {
            const ShLiquidWaveTileMeta meta = liquidWaveTileMeta[tileIdx];
            if ((meta.keyHi & 0x80000000u) != 0u && abs(worldZ - meta.planeHeight) <= 0.45)
            {
                return tileIdx;
            }
        }
    }
    return LIQUID_WAVE_INVALID_TILE;
}

bool sampleLiquidWaveField(
    const float3 worldPos,
    const float3 worldUp,
    const float rayFootprintMeters,
    out float outHeight,
    out float2 outGradXY,
    out float2 outHighPassGradXY,
    out float outFoam,
    out float outCrestEnergy,
    out uint outMediumKind)
{
    outHeight = 0.0;
    outGradXY = (float2)0.0;
    outHighPassGradXY = (float2)0.0;
    outFoam = 0.0;
    outCrestEnergy = 0.0;
    outMediumKind = LIQUID_WAVE_MEDIUM_ANY;

    if (liquidWaveCounters[0] == 0u)
    {
        return false;
    }

    float3 axisX;
    float3 axisY;
    buildLiquidWaveBasis(worldUp, axisX, axisY);

    const float px = dot(worldPos, axisX);
    const float py = dot(worldPos, axisY);
    const float pz = dot(worldPos, safeNormalize(worldUp));

    const float gx = px / LIQUID_WAVE_TEXEL_SIZE;
    const float gy = py / LIQUID_WAVE_TEXEL_SIZE;
    const int tx = int(floor(gx / float(LIQUID_WAVE_TILE_INTERIOR)));
    const int ty = int(floor(gy / float(LIQUID_WAVE_TILE_INTERIOR)));

    const uint tileIdx = findLiquidWaveTile(tx, ty, pz);
    if (tileIdx >= LIQUID_WAVE_MAX_TILES)
    {
        return false;
    }

    const ShLiquidWaveTileMeta meta = liquidWaveTileMeta[tileIdx];
    outMediumKind = meta.mediumKind;

    const float2 uv = float2(
        (gx - float(tx) * float(LIQUID_WAVE_TILE_INTERIOR) + float(LIQUID_WAVE_TILE_GUTTER)) / float(LIQUID_WAVE_TILE_RES),
        (gy - float(ty) * float(LIQUID_WAVE_TILE_INTERIOR) + float(LIQUID_WAVE_TILE_GUTTER)) / float(LIQUID_WAVE_TILE_RES));

    const float lod = clamp(log2(max(rayFootprintMeters, 0.02) / LIQUID_WAVE_TEXEL_SIZE), 0.0, float(LIQUID_WAVE_MIP_COUNT - 1u));
    const float lodCoarse = min(lod + 1.5, float(LIQUID_WAVE_MIP_COUNT - 1u));
    const float4 center = liquidWaveAtlas.SampleLevel(liquidWaveSampler, float3(uv, float(tileIdx)), lod);
    const float4 coarse = liquidWaveAtlas.SampleLevel(liquidWaveSampler, float3(uv, float(tileIdx)), lodCoarse);

    const float energy = abs(center.x) + abs(center.y) * 0.25 + abs(coarse.x) + abs(coarse.y) * 0.25 + center.z + center.w;
    if (energy < 1e-4)
    {
        return false;
    }

    const float uvMin = 0.5 / float(LIQUID_WAVE_TILE_RES);
    const float uvMax = 1.0 - uvMin;
    const float duFine = exp2(lod) / float(LIQUID_WAVE_TILE_RES);
    const float hR = liquidWaveAtlas.SampleLevel(liquidWaveSampler, float3(clamp(uv + float2(duFine, 0.0), uvMin, uvMax), float(tileIdx)), lod).x;
    const float hU = liquidWaveAtlas.SampleLevel(liquidWaveSampler, float3(clamp(uv + float2(0.0, duFine), uvMin, uvMax), float(tileIdx)), lod).x;
    const float stepFine = LIQUID_WAVE_TEXEL_SIZE * exp2(lod);
    const float microFade = smoothstep(1e-4, 2.5e-3, energy);
    outGradXY = (float2(hR - center.x, hU - center.x) / max(stepFine, 1e-4)) * microFade;

    const float duCoarse = exp2(lodCoarse) / float(LIQUID_WAVE_TILE_RES);
    const float cR = liquidWaveAtlas.SampleLevel(liquidWaveSampler, float3(clamp(uv + float2(duCoarse, 0.0), uvMin, uvMax), float(tileIdx)), lodCoarse).x;
    const float cU = liquidWaveAtlas.SampleLevel(liquidWaveSampler, float3(clamp(uv + float2(0.0, duCoarse), uvMin, uvMax), float(tileIdx)), lodCoarse).x;
    const float stepCoarse = LIQUID_WAVE_TEXEL_SIZE * exp2(lodCoarse);
    const float2 gradCoarse = (float2(cR - coarse.x, cU - coarse.x) / max(stepCoarse, 1e-4)) * microFade;

    outHeight = center.x * microFade;
    outHighPassGradXY = outGradXY - gradCoarse;
    outFoam = saturate(center.z) * microFade;
    outCrestEnergy = saturate(center.w) * microFade;
    return true;
}

#endif // DESC_SET_LIQUID_WAVES

#endif // LIQUID_WAVES_HLSLI_
