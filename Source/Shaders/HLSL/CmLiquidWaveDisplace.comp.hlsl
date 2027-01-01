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

#include "ShaderCommonHLSL.hlsli"
#include "Utils.hlsli"
#include "VertexData.hlsli"
#include "LiquidWaves.hlsli"

struct LiquidWaveDisplaceParams_BT
{
    float4 worldUpAndRing;
    float4 axisXAndRestCount;
    float4 axisYAndTime;
};

[[vk::binding(0, 0)]] ConstantBuffer<LiquidWaveDisplaceParams_BT> dispParams;
[[vk::binding(1, 0)]] StructuredBuffer<ShLiquidWaveHashEntry> hashTableBuffer;
[[vk::binding(2, 0)]] StructuredBuffer<ShLiquidWaveTileMeta> tileMeta;
[[vk::binding(3, 0)]] Texture2DArray<float4> waveAtlas;
[[vk::binding(4, 0)]] SamplerState waveSampler;
[[vk::binding(5, 0)]] StructuredBuffer<ShLiquidWaveRestVertex> restVertices;
[[vk::binding(6, 0)]] StructuredBuffer<ShLiquidWaveGeomTransform> transforms;
[[vk::binding(7, 0)]] RWStructuredBuffer<ShVertex> g_staticVertices;

uint lookupTileForDisplace(const int tx, const int ty, const int zBucket)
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

uint findWaveTileDisplace(const int tx, const int ty, const int baseZBucket, const float planeZ)
{
    const int candidates[3] = { baseZBucket, baseZBucket - 1, baseZBucket + 1 };
    [unroll]
    for (int i = 0; i < 3; i++)
    {
        const uint tileIdx = lookupTileForDisplace(tx, ty, candidates[i]);
        if (tileIdx < LIQUID_WAVE_MAX_TILES)
        {
            const ShLiquidWaveTileMeta meta = tileMeta[tileIdx];
            if ((meta.keyHi & 0x80000000u) != 0u && abs(planeZ - meta.planeHeight) <= 0.45)
            {
                return tileIdx;
            }
        }
    }
    return LIQUID_WAVE_INVALID_TILE;
}

[numthreads(64, 1, 1)]
void main(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint idx = dispatchThreadId.x;
    const uint restCount = asuint(dispParams.axisXAndRestCount.w);
    if (idx >= restCount)
    {
        return;
    }

    const ShLiquidWaveRestVertex rv = restVertices[idx];
    if (rv.ringStrideVertices == 0u)
    {
        return;
    }

    const uint activeRing = asuint(dispParams.worldUpAndRing.w);
    const uint dstVertexIndex = rv.dstBaseSlot0Vertex + activeRing * rv.ringStrideVertices;

    const float3 worldUp = safeNormalize(dispParams.worldUpAndRing.xyz);
    const float3 axisX = dispParams.axisXAndRestCount.xyz;
    const float3 axisY = dispParams.axisYAndTime.xyz;
    const float simTime = dispParams.axisYAndTime.w;

    const float3 worldRestPos = rv.worldRestPosAndShore.xyz;
    const float shoreWeight = rv.worldRestPosAndShore.w;
    const float3 worldRestNormal = rv.worldRestNormalAndMaxAmp.xyz;
    const float maxAmp = rv.worldRestNormalAndMaxAmp.w;

    const float px = dot(worldRestPos, axisX);
    const float py = dot(worldRestPos, axisY);
    const float pz = dot(worldRestPos, worldUp);

    float totalH = 0.0;
    float2 totalGrad = (float2)0.0;
    evalLiquidAmbientWave(float2(px, py), simTime, unpackRestMedium(rv.packedPoolAndMedium), totalH, totalGrad);

    const float gx = px / LIQUID_WAVE_TEXEL_SIZE;
    const float gy = py / LIQUID_WAVE_TEXEL_SIZE;
    const int tx = int(floor(gx / float(LIQUID_WAVE_TILE_INTERIOR)));
    const int ty = int(floor(gy / float(LIQUID_WAVE_TILE_INTERIOR)));
    const uint tileIdx = findWaveTileDisplace(tx, ty, decodeRestZBucket(rv.packedPoolAndMedium), pz);

    if (tileIdx < LIQUID_WAVE_MAX_TILES)
    {
        const float2 uv = float2(
            (gx - float(tx) * float(LIQUID_WAVE_TILE_INTERIOR) + float(LIQUID_WAVE_TILE_GUTTER)) / float(LIQUID_WAVE_TILE_RES),
            (gy - float(ty) * float(LIQUID_WAVE_TILE_INTERIOR) + float(LIQUID_WAVE_TILE_GUTTER)) / float(LIQUID_WAVE_TILE_RES));
        const float du = 1.0 / float(LIQUID_WAVE_TILE_RES);
        const float uvMin = 0.5 * du;
        const float uvMax = 1.0 - uvMin;

        const float hC = waveAtlas.SampleLevel(waveSampler, float3(clamp(uv, uvMin, uvMax), float(tileIdx)), 0.0).x;
        const float hR = waveAtlas.SampleLevel(waveSampler, float3(clamp(uv + float2(du, 0.0), uvMin, uvMax), float(tileIdx)), 0.0).x;
        const float hL = waveAtlas.SampleLevel(waveSampler, float3(clamp(uv - float2(du, 0.0), uvMin, uvMax), float(tileIdx)), 0.0).x;
        const float hU = waveAtlas.SampleLevel(waveSampler, float3(clamp(uv + float2(0.0, du), uvMin, uvMax), float(tileIdx)), 0.0).x;
        const float hD = waveAtlas.SampleLevel(waveSampler, float3(clamp(uv - float2(0.0, du), uvMin, uvMax), float(tileIdx)), 0.0).x;

        totalH += hC;
        totalGrad += float2(hR - hL, hU - hD) / (2.0 * LIQUID_WAVE_TEXEL_SIZE);
    }

    const float dispH = clamp(totalH * shoreWeight, -maxAmp, maxAmp);
    const float3 worldPos = worldRestPos + worldUp * dispH;
    const float upSign = (dot(worldRestNormal, worldUp) >= 0.0) ? 1.0 : -1.0;
    const float3 worldN = safeNormalize(worldRestNormal - upSign * (axisX * totalGrad.x + axisY * totalGrad.y) * shoreWeight);

    const ShLiquidWaveGeomTransform tr = transforms[rv.transformIndex];
    const float3 localPos = float3(
        dot(tr.localFromWorld0, float4(worldPos, 1.0)),
        dot(tr.localFromWorld1, float4(worldPos, 1.0)),
        dot(tr.localFromWorld2, float4(worldPos, 1.0)));
    const float3 localN = safeNormalize(
        tr.modelRow0.xyz * worldN.x +
        tr.modelRow1.xyz * worldN.y +
        tr.modelRow2.xyz * worldN.z);

    g_staticVertices[dstVertexIndex].posX = localPos.x;
    g_staticVertices[dstVertexIndex].posY = localPos.y;
    g_staticVertices[dstVertexIndex].posZ = localPos.z;
    g_staticVertices[dstVertexIndex].packedNormal = packOctNormalSnorm16(localN);
}
