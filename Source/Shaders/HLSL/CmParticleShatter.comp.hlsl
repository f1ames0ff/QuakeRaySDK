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
#include "GpuParticles.hlsli"

struct ParticleShatterParams_BT
{
    float4 worldUpAndPad;
    uint4  shatterRange;
    float4 cameraPosAndPad;
};

[[vk::binding(0, 0)]] ConstantBuffer<ParticleShatterParams_BT> shatterParams;
[[vk::binding(1, 0)]] StructuredBuffer<ShParticleShatterEvent> shatterEvents;
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> shatterCounters;
[[vk::binding(3, 0)]] RWStructuredBuffer<ShGpuParticle> particlePool;
[[vk::binding(4, 0)]] RWStructuredBuffer<uint> indirectArgsRaw;
[[vk::binding(5, 0)]] RWStructuredBuffer<uint> renderIndices;
[[vk::binding(6, 0)]] RWStructuredBuffer<ShParticleAabb> particleAabbs;

[numthreads(64, 1, 1)]
void main(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint tid = dispatchThreadId.x;
    const uint primaryCapacity = shatterParams.shatterRange.x;
    const uint shatterCapacity = shatterParams.shatterRange.y;
    const uint maxEvents       = shatterParams.shatterRange.z;
    const uint maxParticles    = shatterParams.shatterRange.w;

    if (shatterCapacity == 0u || maxEvents == 0u)
    {
        return;
    }

    const uint eventCount = min(shatterCounters[0], maxEvents);
    if (tid >= eventCount * 2u)
    {
        return;
    }

    const uint eventIdx   = tid >> 1u;
    const uint siblingIdx = 1u + (tid & 1u);
    const ShParticleShatterEvent evt = shatterEvents[eventIdx];

    uint ringTicket = 0u;
    InterlockedAdd(shatterCounters[1], 1u, ringTicket);
    const uint dstSlot = primaryCapacity + (ringTicket % shatterCapacity);
    if (dstSlot >= maxParticles)
    {
        return;
    }

    const float3 worldUp = dot(shatterParams.worldUpAndPad.xyz, shatterParams.worldUpAndPad.xyz) > 1e-4
        ? safeNormalize(shatterParams.worldUpAndPad.xyz)
        : float3(0.0, 0.0, 1.0);

    const bool isBubblePop = (evt.meta.x & GPU_PARTICLE_SHATTER_BUBBLE_POP_BIT) != 0u;
    ShGpuParticle p;
    if (isBubblePop)
    {
        uint rng = evt.meta.w ^ (siblingIdx * 747796405u + 2891336453u);
        (void)gpuRand01(rng);
        const float phi = evt.normalAndPhi.w + float(tid & 1u) * M_PI + (gpuRand01(rng) - 0.5) * 0.40;
        float3 tangentU, tangentV;
        gpuBuildOrthoBasis(worldUp, tangentU, tangentV);
        const float3 outDir = tangentU * cos(phi) + tangentV * sin(phi);
        const float vUp = lerp(1.35, 1.95, gpuRand01(rng));
        const float vOut = lerp(0.32, 0.62, gpuRand01(rng));
        const float childSize = clamp(evt.posAndSize.w * 0.42, 0.008, 0.022);
        const float life = lerp(0.34, 0.50, gpuRand01(rng));
        const float3 spawnPos =
            evt.posAndSize.xyz + worldUp * max(childSize * 0.9, 0.018) + outDir * (childSize * 0.35);

        const uint cleanMetaX = evt.meta.x & ~GPU_PARTICLE_SHATTER_BUBBLE_POP_BIT;
        const uint exitedMedium = evt.meta.y;
        const uint liquidKind = (exitedMedium == GPU_PARTICLE_MEDIUM_SLIME) ? 2u : 3u;

        p.posAndAge      = float4(spawnPos, 0.0);
        p.velAndLife     = float4(worldUp * vUp + outDir * vOut, life);
        p.colorStart     = evt.colorStart;
        p.colorEnd       = evt.colorEnd;
        p.sizeAndStretch = float4(childSize, childSize * 0.70, 0.006, 0.0);
        p.physics        = float4(1.0, 0.6, 0.0, 1.0);
        p.meta           = uint4(cleanMetaX, 0u, evt.meta.z, gpuPcgHash(rng));
        p.spinData       = float4(phi, 0.0, 0.0, 0.0);
        p.mediumResponse = float4(0.0, 1.0, 0.0, 0.0);
        p.stainConfig    = float4(0.0, 0.0, asfloat(liquidKind << 16u), 0.0);
    }
    else
    {
        p = gpuMakeShatterDroplet(
            evt.posAndSize.xyz,
            evt.normalAndPhi.xyz,
            worldUp,
            evt.posAndSize.w,
            evt.normalAndPhi.w,
            siblingIdx,
            evt.colorStart,
            evt.colorEnd,
            evt.meta.x,
            evt.meta.y,
            evt.meta.z,
            evt.meta.w);
    }
    particlePool[dstSlot] = p;
    particleAabbs[dstSlot] = gpuComputeParticleAabb(p, shatterParams.cameraPosAndPad.xyz, worldUp);

    const uint cleanModeAndFlags = isBubblePop ? (evt.meta.x & ~GPU_PARTICLE_SHATTER_BUBBLE_POP_BIT) : evt.meta.x;
    const uint mode  = min(cleanModeAndFlags & 0xFFu, GPU_PARTICLE_MODE_COUNT - 1u);
    const uint flags = cleanModeAndFlags >> 8u;
    const uint bucket = gpuParticleSelectBucket(mode, flags);

    uint outIdx = 0u;
    InterlockedAdd(indirectArgsRaw[bucket * 4u + 1u], 1u, outIdx);
    if (outIdx < maxParticles)
    {
        renderIndices[bucket * maxParticles + outIdx] = dstSlot;
    }
}
