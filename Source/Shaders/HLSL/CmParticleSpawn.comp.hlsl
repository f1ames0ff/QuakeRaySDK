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

#define DESC_SET_GLOBAL_UNIFORM 1
#define DESC_SET_TLAS           2
#define DESC_SET_VERTEX_DATA    3
#define DESC_SET_TEXTURES       4

#include "ShaderCommonHLSLFunc.hlsli"
#include "TurbWarp.hlsli"
#include "GpuParticles.hlsli"

struct ParticleSpawnParams_BT
{
    uint4 spawnInfo;
};

[[vk::binding(0, 0)]] ConstantBuffer<ParticleSpawnParams_BT> spawnParams;
[[vk::binding(1, 0)]] StructuredBuffer<ShParticleBurstCmd> spawnCmds;
[[vk::binding(2, 0)]] RWStructuredBuffer<ShGpuParticle> particlePool;
[[vk::binding(0, DESC_SET_TLAS)]] RaytracingAccelerationStructure topLevelAS;

bool trySampleImpactSurfaceColor(const float3 probeOrigin, const float3 probeDir, float tMax, out float3 outAlbedo)
{
    outAlbedo = (float3)0.0;

    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
    RayDesc rayDesc;
    rayDesc.Origin    = probeOrigin;
    rayDesc.Direction = probeDir;
    rayDesc.TMin      = 0.0;
    rayDesc.TMax      = tMax;

    query.TraceRayInline(topLevelAS, RAY_FLAG_NONE, q2GetSecondaryNearCullMask(globalUniform.rayCullMaskWorld), rayDesc);
    while (query.Proceed())
    {
    }

    if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
    {
        return false;
    }

    if ((query.CommittedInstanceID() & uint(INSTANCE_CUSTOM_INDEX_FLAG_SKY)) != 0u)
    {
        return false;
    }

    const ShTriangle tr = getTriangle(
        (int)query.CommittedInstanceIndex(),
        (int)query.CommittedInstanceID(),
        (int)query.CommittedGeometryIndex(),
        (int)query.CommittedPrimitiveIndex());

    float3 albedo = tr.materialColors[0].rgb;
    const uint texIdx = tr.materials[0][MATERIAL_ALBEDO_ALPHA_INDEX];
    if (texIdx != MATERIAL_NO_TEXTURE)
    {
        const float2 bary = query.CommittedTriangleBarycentrics();
        const float3 weights = float3(1.0 - bary.x - bary.y, bary.x, bary.y);
        const float2 uv = getSurfaceTexCoord(tr.geometryInstanceFlags, mul(tr.layerTexCoord[0], weights));
        albedo *= getTextureSampleLod(texIdx, uv, 0.75).rgb;
    }

    outAlbedo = albedo;
    return true;
}

float3 sampleImpactSurfaceColor(const float3 centerOrigin, const float3 surfNormal, float jitterRadius, inout uint rng)
{
    const float3 surfN = safeNormalize(surfNormal);
    float3 tU, tV;
    gpuBuildOrthoBasis(surfN, tU, tV);

    const float maxSpread = min(max(jitterRadius, 0.0) * 0.8, 0.06);
    const float rad = maxSpread * sqrt(gpuRand01(rng));
    const float ang = 2.0 * M_PI * gpuRand01(rng);
    const float3 tangentOff = (tU * cos(ang) + tV * sin(ang)) * rad;

    float3 sampledAlbedo = (float3)0.0;
    if (trySampleImpactSurfaceColor(centerOrigin + tangentOff, -surfN, 0.45, sampledAlbedo))
    {
        return sampledAlbedo;
    }

    if (rad > 1e-5 && trySampleImpactSurfaceColor(centerOrigin, -surfN, 0.45, sampledAlbedo))
    {
        return sampledAlbedo;
    }

    const float3 toPoint = centerOrigin - globalUniform.cameraPosition.xyz;
    const float toLen = length(toPoint);
    if (toLen > 0.05)
    {
        const float3 viewDir = toPoint / toLen;
        if (trySampleImpactSurfaceColor(centerOrigin - viewDir * 0.15, viewDir, 0.50, sampledAlbedo))
        {
            return sampledAlbedo;
        }
    }

    return float3(-1.0, -1.0, -1.0);
}

uint findSpawnCommandIndex(uint tid, uint cmdCount)
{
    uint lo = 0u;
    uint hi = cmdCount;
    while (lo + 1u < hi)
    {
        const uint mid = (lo + hi) >> 1u;
        if (tid < spawnCmds[mid].spawnRange.x)
        {
            hi = mid;
        }
        else
        {
            lo = mid;
        }
    }
    return lo;
}

[numthreads(64, 1, 1)]
void main(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint tid = dispatchThreadId.x;
    const uint totalSpawn = spawnParams.spawnInfo.x;
    const uint cmdCount   = spawnParams.spawnInfo.y;
    const uint ringBase   = spawnParams.spawnInfo.z;
    const uint maxSlots   = spawnParams.spawnInfo.w;

    if (tid >= totalSpawn || cmdCount == 0u || maxSlots == 0u)
    {
        return;
    }

    const uint cmdIdx = findSpawnCommandIndex(tid, cmdCount);
    const ShParticleBurstCmd cmd = spawnCmds[cmdIdx];

    uint rng = tid * 747796405u ^ asuint(cmd.emissionSpinClusterSeed.w) ^ (cmdIdx * 2654435761u) ^ 17u;
    (void)gpuRand01(rng);

    const uint mode     = cmd.spawnRange.z & 0xFFu;
    const uint rawFlags = cmd.spawnRange.z >> 8u;
    const uint simFlags = (rawFlags & GPU_PARTICLE_PUBLIC_FLAGS_MASK) & ~((7u << 5u) | GPU_PARTICLE_FLAG_SAMPLE_SURFACE_COLOR);
    const uint spawnFlags = gpuParticleSetMedium(simFlags, GPU_PARTICLE_MEDIUM_UNINITIALIZED);

    const float3 dir = gpuSampleConeDirection(cmd.dirAndCone.xyz, cmd.dirAndCone.w, rng);
    const float speed = lerp(cmd.speedAndSize.x, cmd.speedAndSize.y, gpuRand01(rng));
    const float sizeStart = lerp(cmd.speedAndSize.z, cmd.speedAndSize.w, gpuRand01(rng));
    const float sizeEnd = sizeStart * max(cmd.lifeAndScale.z, 0.0);
    const float life = max(lerp(cmd.lifeAndScale.x, cmd.lifeAndScale.y, gpuRand01(rng)), 0.01);

    float3 jitterOffset = (float3)0.0;
    if (any(cmd.spawnBoxAndPad.xyz > 0.0))
    {
        jitterOffset += float3(
            gpuRand01(rng) * 2.0 - 1.0,
            gpuRand01(rng) * 2.0 - 1.0,
            gpuRand01(rng) * 2.0 - 1.0) * max(cmd.spawnBoxAndPad.xyz, (float3)0.0);
    }
    if (cmd.originAndJitter.w > 0.0)
    {
        const float3 randDir = gpuSampleConeDirection(float3(0.0, 0.0, 1.0), M_PI, rng);
        const float rad = cmd.originAndJitter.w * pow(gpuRand01(rng), 1.0 / 3.0);
        jitterOffset += randDir * rad;
    }

    float4 colStart = cmd.colorStart;
    float4 colEnd   = cmd.colorEnd;
    if ((rawFlags & GPU_PARTICLE_FLAG_SAMPLE_SURFACE_COLOR) != 0u)
    {
        const float3 sampledAlbedo = sampleImpactSurfaceColor(
            cmd.originAndJitter.xyz, cmd.dirAndCone.xyz, cmd.originAndJitter.w, rng);
        if (sampledAlbedo.x >= 0.0)
        {
            const float3 baseAlbedo = clamp(sampledAlbedo, (float3)0.005, (float3)0.95);
            const float tone = lerp(0.85, 1.10, gpuRand01(rng));
            const float startLum = max(getLuminance(cmd.colorStart.rgb), 1e-3);
            const float endRatio = clamp(getLuminance(cmd.colorEnd.rgb) / startLum, 0.15, 1.2);
            colStart = float4(baseAlbedo * tone, cmd.colorStart.a);
            colEnd   = float4(baseAlbedo * (tone * endRatio), cmd.colorEnd.a);
        }
    }

    ShGpuParticle p;
    p.posAndAge      = float4(cmd.originAndJitter.xyz + jitterOffset, 0.0);
    p.velAndLife     = float4(dir * speed, life);
    p.colorStart     = colStart;
    p.colorEnd       = colEnd;
    p.sizeAndStretch = float4(sizeStart, sizeEnd, cmd.lifeAndScale.w, cmd.emissionSpinClusterSeed.x);
    p.physics        = cmd.physics;
    p.meta           = uint4(mode | (spawnFlags << 8u), cmd.spawnRange.w, asuint(cmd.emissionSpinClusterSeed.z), gpuPcgHash(rng));
    p.spinData       = float4(2.0 * M_PI * gpuRand01(rng),
                              cmd.emissionSpinClusterSeed.y * (gpuRand01(rng) * 2.0 - 1.0),
                              0.0, 0.0);
    p.mediumResponse = cmd.mediumResponse;
    p.stainConfig    = cmd.stainConfig;

    const uint slot = (ringBase + tid) % maxSlots;
    particlePool[slot] = p;
}
