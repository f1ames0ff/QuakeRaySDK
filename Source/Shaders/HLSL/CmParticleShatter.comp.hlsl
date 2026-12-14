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

    const ShGpuParticle p = gpuMakeShatterDroplet(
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
    particlePool[dstSlot] = p;
    particleAabbs[dstSlot] = gpuComputeParticleAabb(p, shatterParams.cameraPosAndPad.xyz, worldUp);

    const uint mode  = min(evt.meta.x & 0xFFu, GPU_PARTICLE_MODE_COUNT - 1u);
    const uint flags = evt.meta.x >> 8u;
    const uint bucket = gpuParticleSelectBucket(mode, flags);

    uint outIdx = 0u;
    InterlockedAdd(indirectArgsRaw[bucket * 4u + 1u], 1u, outIdx);
    if (outIdx < maxParticles)
    {
        renderIndices[bucket * maxParticles + outIdx] = dstSlot;
    }
}
