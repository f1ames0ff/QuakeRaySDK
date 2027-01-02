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
#include "ShaderCommonHLSLFunc.hlsli"
#include "GpuParticles.hlsli"
#include "SurfaceStains.hlsli"
#include "LiquidWaves.hlsli"

struct ParticleSimParams_BT
{
    float4              worldUpAndDt;
    uint4               counts;
    float4              timeAndGravity;
    uint4               shatterInfo;
    ShVectorFieldVolume volumes[MAX_GPU_VECTOR_FIELD_VOLUMES];
};

[[vk::binding(0, 0)]] ConstantBuffer<ParticleSimParams_BT> simParams;
[[vk::binding(1, 0)]] RWStructuredBuffer<ShGpuParticle> particlePool;
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> indirectArgsRaw;
[[vk::binding(3, 0)]] RWStructuredBuffer<uint> renderIndices;
[[vk::binding(4, 0)]] Texture3D<float4> vectorFieldAtlas;
[[vk::binding(5, 0)]] SamplerState vectorFieldSampler;
[[vk::binding(6, 0)]] StructuredBuffer<ShMediumVolume> mediumVolumes;
[[vk::binding(7, 0)]] RWStructuredBuffer<ShParticleShatterEvent> shatterEvents;
[[vk::binding(8, 0)]] RWStructuredBuffer<uint> shatterCounters;
[[vk::binding(9, 0)]] RWStructuredBuffer<uint> stainEventCounter;
[[vk::binding(10, 0)]] RWStructuredBuffer<ShSurfaceStainEvent> stainEventBuffer;
[[vk::binding(11, 0)]] RWStructuredBuffer<uint> screenHitCounters;
[[vk::binding(12, 0)]] RWStructuredBuffer<uint> liquidWaveImpulseCounter;
[[vk::binding(13, 0)]] RWStructuredBuffer<ShLiquidWaveImpulse> liquidWaveImpulseBuffer;
[[vk::binding(14, 0)]] RWStructuredBuffer<ShParticleAabb> particleAabbs;

[[vk::binding(0, DESC_SET_TLAS)]] RaytracingAccelerationStructure topLevelAS;

struct MediumSample
{
    uint   kind;
    float  density;
    float  viscosity;
    float  gravityMul;
    float  quench;
    float  hazard;
    float3 flow;
    float  turbStr;
    float  turbFreq;
    bool   passThrough;
};

MediumSample makeAirMedium()
{
    MediumSample m;
    m.kind = GPU_PARTICLE_MEDIUM_AIR;
    m.density = 0.0;
    m.viscosity = 0.0;
    m.gravityMul = 1.0;
    m.quench = 0.0;
    m.hazard = 0.0;
    m.flow = (float3)0.0;
    m.turbStr = 0.0;
    m.turbFreq = 0.0;
    m.passThrough = false;
    return m;
}

MediumSample sampleMediumAt(const float3 worldPos, uint mediumCount)
{
    MediumSample best = makeAirMedium();
    if (mediumCount == 0u)
    {
        return best;
    }

    const float4 wp = float4(worldPos, 1.0);
    bool found = false;
    int bestPriority = -2147483647;

    for (uint i = 0u; i < mediumCount; i++)
    {
        const ShMediumVolume vol = mediumVolumes[i];
        const float3 localPos = float3(
            dot(vol.worldToLocalRow0, wp),
            dot(vol.worldToLocalRow1, wp),
            dot(vol.worldToLocalRow2, wp));
        if (any(abs(localPos) > 1.0))
        {
            continue;
        }

        const int prio = asint(vol.decayAndMeta.z);
        if (!found || prio > bestPriority)
        {
            found = true;
            bestPriority = prio;
            const uint packed = asuint(vol.decayAndMeta.w);
            best.kind = packed & 0xFu;
            best.density = vol.physParams.x;
            best.viscosity = vol.physParams.y;
            best.gravityMul = vol.physParams.z;
            best.turbFreq = vol.physParams.w;
            best.flow = vol.flowAndTurb.xyz;
            best.turbStr = vol.flowAndTurb.w;
            best.quench = vol.decayAndMeta.x;
            best.hazard = vol.decayAndMeta.y;
            best.passThrough = (packed & GPU_MEDIUM_VOL_FLAG_PASS_THROUGH_SURFACE) != 0u;
        }
    }
    return best;
}

void applyLiquidEntry(
    inout float3 vel,
    inout float age,
    const float life,
    inout float emission,
    const uint flags,
    const float entryRetention,
    const float quenchStrength)
{
    vel *= entryRetention;
    if ((flags & GPU_PARTICLE_FLAG_EXTINGUISH_IN_LIQUID) != 0u && quenchStrength > 0.0)
    {
        emission *= 0.15;
        age = max(age, life - 0.08);
    }
}

void clampFloatToSurface(
    const float3 prevPos,
    inout float3 pos,
    inout float3 vel,
    const float3 worldUp,
    const uint mediumCount)
{
    float3 lo = prevPos;
    float3 hi = pos;
    [unroll]
    for (uint i = 0u; i < 4u; i++)
    {
        const float3 mid = 0.5 * (lo + hi);
        if (sampleMediumAt(mid, mediumCount).kind != GPU_PARTICLE_MEDIUM_AIR)
        {
            lo = mid;
        }
        else
        {
            hi = mid;
        }
    }
    pos = lo;
    const float vUp = dot(vel, worldUp);
    if (vUp > 0.0)
    {
        vel -= worldUp * vUp;
    }
}

float3 evalVolumeFieldVector(const ShVectorFieldVolume vol, const float3 worldPos, const float3 localPos, float simTime)
{
    const uint kind = uint(vol.params1.z + 0.5);
    const float3 worldCenter = float3(vol.localToWorldRotRow0.w, vol.localToWorldRotRow1.w, vol.localToWorldRotRow2.w);
    const float3 axis = safeNormalize(vol.axisAndPad.xyz);

    if (kind == GPU_VECTOR_FIELD_LUT_3D)
    {
        const float3 uvw01 = saturate(localPos * 0.5 + 0.5);
        const float brick = floor(vol.params1.w + 0.5);
        const float3 atlasUvw = float3(
            (uvw01.xy * VECTOR_FIELD_INTERIOR_RES + 1.0) / VECTOR_FIELD_BRICK_RES,
            (uvw01.z * VECTOR_FIELD_INTERIOR_RES + 1.0 + brick * VECTOR_FIELD_BRICK_RES) / VECTOR_FIELD_ATLAS_DEPTH);
        const float3 localVec = vectorFieldAtlas.SampleLevel(vectorFieldSampler, atlasUvw, 0.0).xyz;
        return float3(
            dot(vol.localToWorldRotRow0.xyz, localVec),
            dot(vol.localToWorldRotRow1.xyz, localVec),
            dot(vol.localToWorldRotRow2.xyz, localVec));
    }

    if (kind == GPU_VECTOR_FIELD_CURL_NOISE)
    {
        return gpuParticleCurlNoise(worldPos * max(vol.params1.x, 0.01), simTime * vol.params1.y);
    }

    if (kind == GPU_VECTOR_FIELD_VORTEX)
    {
        const float3 rel = worldPos - worldCenter;
        const float3 radial = rel - axis * dot(rel, axis);
        const float radLen = length(radial);
        const float3 tangent = radLen > 1e-4 ? safeNormalize(cross(axis, radial)) : (float3)0.0;
        const float3 swirl = tangent * saturate(radLen * 1.5 + 0.25) - radial * 0.2 + axis * 0.45;
        return swirl + gpuParticleCurlNoise(worldPos * max(vol.params1.x, 0.5), simTime * vol.params1.y) * 0.35;
    }

    if (kind == GPU_VECTOR_FIELD_POINT_FORCE)
    {
        const float3 delta = worldPos - worldCenter;
        const float dist = max(length(delta), 0.15);
        return (delta / dist) / (1.0 + dist * dist * 0.25);
    }

    const float3 turb = vol.params1.x > 0.0
        ? gpuParticleCurlNoise(worldPos * vol.params1.x, simTime * vol.params1.y) * 0.25
        : (float3)0.0;
    return axis + turb;
}

void applyVectorFields(const float3 worldPos, inout float3 vel, inout uint flags, float dt)
{
    const uint volumeCount = min(simParams.counts.z & 0xFFFFu, MAX_GPU_VECTOR_FIELD_VOLUMES);
    const float simTime = simParams.timeAndGravity.x;
    float3 workVel = (flags & GPU_PARTICLE_FLAG_RESTING) != 0u ? (float3)0.0 : vel;

    for (uint i = 0u; i < volumeCount; i++)
    {
        const ShVectorFieldVolume vol = simParams.volumes[i];
        const float4 wp = float4(worldPos, 1.0);
        const float3 localPos = float3(
            dot(vol.worldToLocalRow0, wp),
            dot(vol.worldToLocalRow1, wp),
            dot(vol.worldToLocalRow2, wp));

        if (any(abs(localPos) > 1.0))
        {
            continue;
        }

        const float edgeDist = 1.0 - max(abs(localPos.x), max(abs(localPos.y), abs(localPos.z)));
        const float falloff = vol.params0.w;
        const float weight = falloff > 1e-4 ? smoothstep(0.0, falloff, edgeDist) : 1.0;

        const float3 fieldVec = evalVolumeFieldVector(vol, worldPos, localPos, simTime);
        const float intensity = vol.params0.x;
        const float maxSpeed = max(vol.params0.y, 0.0);
        const float tightness = saturate(vol.params0.z);

        workVel += fieldVec * (intensity * (1.0 - tightness) * weight * dt);
        if (tightness > 0.0)
        {
            const float3 targetVel = maxSpeed > 0.0 ? fieldVec * maxSpeed : fieldVec * intensity;
            const float blend = saturate(tightness * weight * (1.0 - exp(-8.0 * dt)));
            workVel = lerp(workVel, targetVel, blend);
        }
    }

    if ((flags & GPU_PARTICLE_FLAG_RESTING) != 0u)
    {
        if (length(workVel) > simParams.timeAndGravity.z * 1.5)
        {
            vel = workVel;
            flags &= ~(GPU_PARTICLE_FLAG_RESTING | GPU_PARTICLE_FLAG_RESTING_MOVABLE | GPU_PARTICLE_FLAG_RESTING_DYNAMIC);
        }
    }
    else
    {
        vel = workVel;
    }
}

float computeParticleClearance(float curSize, uint mode)
{
    if (mode == GPU_PARTICLE_MODE_LIQUID)
    {
        return 0.005;
    }
    if (mode == GPU_PARTICLE_MODE_NAIL_3D)
    {
        return max(0.095 * curSize, 0.010);
    }
    return (mode == GPU_PARTICLE_MODE_RETRO_SQUARE || mode == GPU_PARTICLE_MODE_BILLBOARD)
        ? max(0.5 * curSize, 0.008)
        : max(0.45 * curSize, 0.008);
}

bool isDynamicInstance(int instCustomIdx)
{
    return (instCustomIdx & (INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC | INSTANCE_CUSTOM_INDEX_FLAG_DIRECT_GEOM)) != 0;
}

bool isStaticMovableGeom(int instIdx, int instCustomIdx, int geomIdx, out uint outGlobalGeomIdx)
{
    const int globalIdx = getGeometryIndex(instIdx, instCustomIdx, geomIdx);
    outGlobalGeomIdx = uint(max(globalIdx, 0));
    if (isDynamicInstance(instCustomIdx) || (instCustomIdx & INSTANCE_CUSTOM_INDEX_FLAG_DIRECT_GEOM) != 0 || globalIdx < 0)
    {
        return false;
    }
    return (geometryInstances[globalIdx].flags & GEOM_INST_FLAG_IS_MOVABLE) != 0;
}

void wakeRestingParticle(inout float3 vel, inout uint flags)
{
    vel = (float3)0.0;
    flags &= ~(GPU_PARTICLE_FLAG_RESTING | GPU_PARTICLE_FLAG_RESTING_MOVABLE | GPU_PARTICLE_FLAG_RESTING_DYNAMIC);
}

void updateRestingOnStaticMovable(
    inout float3 pos,
    inout float3 vel,
    inout uint cluster,
    inout uint flags,
    const uint2 attachMeta,
    const float curSize,
    const uint mode)
{
    if ((simParams.counts.w & GPU_PARTICLE_SIM_FLAG_ENABLE_COLLISION) == 0u ||
        (flags & GPU_PARTICLE_FLAG_COLLIDE_WORLD) == 0u)
    {
        wakeRestingParticle(vel, flags);
        return;
    }

    const ShGeometryInstance inst = geometryInstances[attachMeta.x];
    if ((inst.flags & GEOM_INST_FLAG_IS_MOVABLE) == 0)
    {
        wakeRestingParticle(vel, flags);
        return;
    }

    const uint3 vi = getVertIndicesStatic(inst.baseVertexIndex, inst.baseIndexIndex, attachMeta.y);
    const float3 p0 = mul(inst.model, float4(getStaticVerticesPositions(vi.x), 1.0)).xyz;
    const float3 p1 = mul(inst.model, float4(getStaticVerticesPositions(vi.y), 1.0)).xyz;
    const float3 p2 = mul(inst.model, float4(getStaticVerticesPositions(vi.z), 1.0)).xyz;

    const float3 rawCross = cross(p1 - p0, p2 - p0);
    const float crossLen = length(rawCross);
    if (crossLen <= 1e-8)
    {
        wakeRestingParticle(vel, flags);
        return;
    }

    const float3 worldUp = safeNormalize(simParams.worldUpAndDt.xyz);
    const float3 N = (rawCross / crossLen) * (vel.z < 0.0 ? -1.0 : 1.0);
    if (dot(N, worldUp) <= 0.55)
    {
        wakeRestingParticle(vel, flags);
        return;
    }

    const float w0 = 1.0 - vel.x - vel.y;
    const float3 surfPos = p0 * w0 + p1 * vel.x + p2 * vel.y;
    const float rClear = computeParticleClearance(curSize, mode);
    const float3 newPos = surfPos + N * (rClear + 5e-4);

    const float3 moveVec = newPos - pos;
    const float dz = dot(moveVec, worldUp);
    const float3 sweepStart = pos + worldUp * max(dz, 0.0);
    const float3 sweepVec = newPos - sweepStart;
    const float sweepLen = length(sweepVec);
    if (sweepLen > 1e-4)
    {
        RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
        RayDesc rayDesc;
        rayDesc.Origin    = sweepStart;
        rayDesc.Direction = sweepVec / sweepLen;
        rayDesc.TMin      = 0.0;
        rayDesc.TMax      = sweepLen + rClear;

        query.TraceRayInline(topLevelAS, RAY_FLAG_NONE, q2GetSecondaryNearCullMask(globalUniform.rayCullMaskWorld), rayDesc);
        while (query.Proceed())
        {
        }

        if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
        {
            uint hitMovIdx = 0u;
            const int hitInstIdx = (int)query.CommittedInstanceIndex();
            const int hitCustomIdx = (int)query.CommittedInstanceID();
            const int hitGeomIdx = (int)query.CommittedGeometryIndex();
            if (!isDynamicInstance(hitCustomIdx) && !isStaticMovableGeom(hitInstIdx, hitCustomIdx, hitGeomIdx, hitMovIdx))
            {
                const float safeTravel = max(query.CommittedRayT() - rClear, 0.0);
                pos = sweepStart + (sweepVec / sweepLen) * safeTravel;
                wakeRestingParticle(vel, flags);
                return;
            }
        }
    }

    pos = newPos;
    const uint clusterOverride = inst.clusterOverride & 0xFFFFu;
    const uint nextCluster = clusterOverride != 0u ? clusterOverride : (g_staticVertices[vi.x].cluster & 0xFFFFu);
    if (nextCluster != 0u)
    {
        cluster = nextCluster;
    }
}

void updateRestingOnDynamic(
    inout float3 pos,
    inout float3 vel,
    inout uint cluster,
    inout uint flags,
    inout uint2 attachMeta,
    const float curSize,
    const uint mode,
    const float dt)
{
    if ((simParams.counts.w & GPU_PARTICLE_SIM_FLAG_ENABLE_COLLISION) == 0u ||
        (flags & GPU_PARTICLE_FLAG_COLLIDE_WORLD) == 0u)
    {
        wakeRestingParticle(vel, flags);
        return;
    }

    const float3 worldUp = safeNormalize(simParams.worldUpAndDt.xyz);
    const float rClear = computeParticleClearance(curSize, mode);
    const float probeUp = clamp(dt * 6.0, 0.06, 0.25);
    const float probeDown = clamp(dt * 6.0, 0.06, 0.25);
    const float3 probeOrigin = pos + worldUp * probeUp;

    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
    RayDesc rayDesc;
    rayDesc.Origin    = probeOrigin;
    rayDesc.Direction = -worldUp;
    rayDesc.TMin      = 0.0;
    rayDesc.TMax      = probeUp + rClear + probeDown;

    query.TraceRayInline(topLevelAS, RAY_FLAG_NONE, q2GetSecondaryNearCullMask(globalUniform.rayCullMaskWorld), rayDesc);
    while (query.Proceed())
    {
    }

    if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
    {
        wakeRestingParticle(vel, flags);
        return;
    }

    const int instIdx       = (int)query.CommittedInstanceIndex();
    const int instCustomIdx = (int)query.CommittedInstanceID();
    const int geomIdx       = (int)query.CommittedGeometryIndex();
    const int primIdx       = (int)query.CommittedPrimitiveIndex();
    const ShTriangle tr     = getTriangle(instIdx, instCustomIdx, geomIdx, primIdx);

    const float3 p0 = getColumn(tr.positions, 0);
    const float3 p1 = getColumn(tr.positions, 1);
    const float3 p2 = getColumn(tr.positions, 2);
    const float3 rawCross = cross(p1 - p0, p2 - p0);
    float3 N = safeNormalize(rawCross);
    if (dot(N, worldUp) < 0.0)
    {
        N = -N;
    }

    if (dot(N, worldUp) <= 0.55)
    {
        wakeRestingParticle(vel, flags);
        return;
    }

    const float3 hitPos = probeOrigin - worldUp * query.CommittedRayT();
    const float heightError = dot(hitPos - pos, worldUp) + rClear;
    const float2 bary = query.CommittedTriangleBarycentrics();
    uint hitMovIdx = 0u;

    if (isDynamicInstance(instCustomIdx))
    {
        const float w0 = 1.0 - bary.x - bary.y;
        const float3 curHit  = p0 * w0 + p1 * bary.x + p2 * bary.y;
        const float3 pp0     = getColumn(tr.prevPositions, 0);
        const float3 pp1     = getColumn(tr.prevPositions, 1);
        const float3 pp2     = getColumn(tr.prevPositions, 2);
        const float3 prevHit = pp0 * w0 + pp1 * bary.x + pp2 * bary.y;
        const float3 surfDelta = curHit - prevHit;
        float3 surfDeltaHoriz = surfDelta - worldUp * dot(surfDelta, worldUp);
        if (length(surfDeltaHoriz) > 0.5)
        {
            surfDeltaHoriz = (float3)0.0;
        }

        pos = hitPos + N * (rClear + 5e-4) + surfDeltaHoriz;
        if (mode == GPU_PARTICLE_MODE_NAIL_3D)
        {
            vel = N;
        }
        if (tr.cluster != 0u)
        {
            cluster = tr.cluster;
        }
        return;
    }

    if (isStaticMovableGeom(instIdx, instCustomIdx, geomIdx, hitMovIdx))
    {
        const float normalSign = dot(rawCross, N) >= 0.0 ? 1.0 : -1.0;
        vel = float3(bary.x, bary.y, normalSign);
        attachMeta = uint2(hitMovIdx, uint(max(primIdx, 0)));
        flags = (flags & ~GPU_PARTICLE_FLAG_RESTING_DYNAMIC) | GPU_PARTICLE_FLAG_RESTING_MOVABLE;
        pos = hitPos + N * (rClear + 5e-4);
        if (tr.cluster != 0u)
        {
            cluster = tr.cluster;
        }
        return;
    }

    if (abs(heightError) <= 0.025)
    {
        flags &= ~GPU_PARTICLE_FLAG_RESTING_DYNAMIC;
        if (mode == GPU_PARTICLE_MODE_LIQUID || mode == GPU_PARTICLE_MODE_NAIL_3D)
        {
            vel = N;
        }
        if (tr.cluster != 0u)
        {
            cluster = tr.cluster;
        }
    }
    else
    {
        wakeRestingParticle(vel, flags);
    }
}

void emitSurfaceStainFromHit(
    const float3 hitSurfacePos,
    const float3 hitNormal,
    const float3 impactVel,
    const uint stainObjectId,
    const float curSize,
    const uint seed,
    const float4 stainConfig,
    const float3 colorStartRgb)
{
    uint evtIdx = 0u;
    InterlockedAdd(stainEventCounter[SURFACE_STAIN_CNT_GPU_EVENTS], 1u, evtIdx);
    if (evtIdx >= SURFACE_STAIN_MAX_EVENTS)
    {
        return;
    }

    const uint c1 = asuint(stainConfig.y);
    const uint c2 = asuint(stainConfig.z);
    const uint c3 = asuint(stainConfig.w);

    const float radius  = (stainConfig.x > 0.0) ? stainConfig.x : clamp(curSize * 2.2, 0.04, 0.30);
    const float opacity = float(c1 & 0xFFFFu) / 65535.0;
    const float wetness = float((c1 >> 16u) & 0xFFFFu) / 65535.0;
    const float heat    = float(c2 & 0xFFFFu) / 65535.0;
    const uint  kind    = (c2 >> 16u) & 0xFFu;
    const uint  packedKindAndObj =
        (kind & 0xFFu) | ((stainObjectId & SURFACE_STAIN_OBJECT_ID_MASK) << SURFACE_STAIN_EVENT_OBJ_SHIFT);

    float3 stainColor = colorStartRgb;
    if ((c3 >> 24u) != 0u)
    {
        const float3 sqrtCol = float3(
            float(c3 & 0xFFu),
            float((c3 >> 8u) & 0xFFu),
            float((c3 >> 16u) & 0xFFu)) / 255.0;
        stainColor = sqrtCol * sqrtCol;
    }

    ShSurfaceStainEvent ev;
    ev.posAndRadius    = float4(hitSurfacePos, radius);
    ev.normalAndSeed   = float4(hitNormal, asfloat(seed));
    ev.velAndKind      = float4(impactVel, asfloat(packedKindAndObj));
    ev.colorAndOpacity = float4(stainColor, opacity);
    ev.surfaceProps    = float4(wetness, heat, 1.0, 0.0);
    stainEventBuffer[evtIdx] = ev;
}

void appendParticleToBucket(uint slot, uint mode, uint flags, uint maxParticles)
{
    const uint bucket = gpuParticleSelectBucket(mode, flags);
    uint dstIdx = 0u;
    InterlockedAdd(indirectArgsRaw[bucket * 4u + 1u], 1u, dstIdx);
    if (dstIdx < maxParticles)
    {
        renderIndices[bucket * maxParticles + dstIdx] = slot;
    }
}

void killParticleSlot(const uint slot)
{
    particlePool[slot] = (ShGpuParticle)0;
    particleAabbs[slot] = gpuMakeInactiveParticleAabb();
}

void emitShatterAndReplaceWithChild0(
    uint slot,
    const float3 hitPos,
    const float3 hitNormal,
    const float3 worldUp,
    const float  parentSize,
    const ShGpuParticle parentP,
    const uint   mode,
    const uint   parentFlags)
{
    const uint childFlags =
        (parentFlags & ~(GPU_PARTICLE_FLAG_SHATTER_ON_COLLISION |
                         GPU_PARTICLE_FLAG_KILL_ON_LIQUID_ENTRY |
                         GPU_PARTICLE_FLAG_REST_ON_FLOOR |
                         GPU_PARTICLE_FLAG_RESTING |
                         GPU_PARTICLE_FLAG_RESTING_MOVABLE |
                         GPU_PARTICLE_FLAG_RESTING_DYNAMIC |
                         GPU_PARTICLE_FLAG_LEAVE_STAIN)) |
        GPU_PARTICLE_FLAG_COLLIDE_WORLD |
        GPU_PARTICLE_FLAG_KILL_ON_COLLISION |
        GPU_PARTICLE_FLAG_KILL_ON_LIQUID_ENTRY;
    const uint cleanChildFlags = gpuParticleSetMedium(childFlags, GPU_PARTICLE_MEDIUM_AIR);
    const uint childModeAndFlags = mode | (cleanChildFlags << 8u);

    uint rng = parentP.meta.w ^ (slot * 2654435761u) ^ asuint(simParams.timeAndGravity.x);
    const float basePhi = 2.0 * M_PI * gpuRand01(rng);
    const uint evtSeed = gpuPcgHash(rng);

    const uint maxEvents = simParams.shatterInfo.z;
    if (maxEvents > 0u)
    {
        uint evtIdx = 0u;
        InterlockedAdd(shatterCounters[0], 1u, evtIdx);
        if (evtIdx < maxEvents)
        {
            ShParticleShatterEvent evt;
            evt.posAndSize   = float4(hitPos, parentSize);
            evt.normalAndPhi = float4(hitNormal, basePhi);
            evt.colorStart   = parentP.colorStart;
            evt.colorEnd     = parentP.colorEnd;
            evt.meta         = uint4(childModeAndFlags, parentP.meta.y, parentP.meta.z, evtSeed);
            shatterEvents[evtIdx] = evt;
        }
    }

    const ShGpuParticle child0 = gpuMakeShatterDroplet(
        hitPos, hitNormal, worldUp, parentSize, basePhi, 0u,
        parentP.colorStart, parentP.colorEnd, childModeAndFlags,
        parentP.meta.y, parentP.meta.z, evtSeed);
    particlePool[slot] = child0;
    particleAabbs[slot] = gpuComputeParticleAabb(child0, globalUniform.cameraPosition.xyz, worldUp);
    appendParticleToBucket(slot, mode, cleanChildFlags, simParams.counts.x);
}

void emitBubblePopAndKill(
    uint slot,
    const float3 hitPos,
    const float3 worldUp,
    const float  parentSize,
    const ShGpuParticle parentP,
    const uint   exitedMediumKind)
{
    const uint childFlags =
        GPU_PARTICLE_FLAG_COLLIDE_WORLD |
        GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA |
        GPU_PARTICLE_FLAG_KILL_ON_COLLISION |
        GPU_PARTICLE_FLAG_KILL_ON_LIQUID_ENTRY;
    const uint cleanChildFlags = gpuParticleSetMedium(childFlags, GPU_PARTICLE_MEDIUM_AIR);

    uint rng = parentP.meta.w ^ (slot * 2654435761u) ^ asuint(simParams.timeAndGravity.x);
    const float basePhi = 2.0 * M_PI * gpuRand01(rng);
    const uint evtSeed = gpuPcgHash(rng);

    const uint maxEvents = simParams.shatterInfo.z;
    if (maxEvents > 0u)
    {
        uint evtIdx = 0u;
        InterlockedAdd(shatterCounters[0], 1u, evtIdx);
        if (evtIdx < maxEvents)
        {
            ShParticleShatterEvent evt;
            evt.posAndSize   = float4(hitPos, parentSize);
            evt.normalAndPhi = float4(worldUp, basePhi);
            if (exitedMediumKind == GPU_PARTICLE_MEDIUM_SLIME)
            {
                evt.colorStart = float4(0.18, 0.34, 0.012, 0.65);
                evt.colorEnd   = float4(0.15, 0.28, 0.010, 0.55);
            }
            else
            {
                evt.colorStart = float4(0.65, 0.78, 0.88, 0.30);
                evt.colorEnd   = float4(0.65, 0.78, 0.88, 0.20);
            }
            evt.meta = uint4(
                GPU_PARTICLE_MODE_LIQUID |
                (cleanChildFlags << 8u) |
                GPU_PARTICLE_SHATTER_BUBBLE_POP_BIT,
                exitedMediumKind,
                parentP.meta.z,
                evtSeed);
            shatterEvents[evtIdx] = evt;
        }
    }

    if ((simParams.counts.w & GPU_PARTICLE_SIM_FLAG_LIQUID_WAVES) != 0u)
    {
        uint waveIdx = 0u;
        InterlockedAdd(liquidWaveImpulseCounter[0], 1u, waveIdx);
        if (waveIdx < LIQUID_WAVE_MAX_GPU_IMPULSES)
        {
            ShLiquidWaveImpulse imp;
            imp.posAndRadius = float4(hitPos, clamp(parentSize * 3.5, 0.10, 0.24));
            imp.velAndStrength = float4(worldUp * 0.25, 0.06);
            imp.mediumFlagsAndPad = uint4(exitedMediumKind, LIQUID_WAVE_IMPULSE_RING_BIT, 0u, 0u);
            liquidWaveImpulseBuffer[waveIdx] = imp;
        }
    }

    killParticleSlot(slot);
}

uint detectLiquidCloudKind(const float4 stainConfig)
{
    const uint sc2 = asuint(stainConfig.z);
    const uint stainKind = (sc2 >> 16u) & 0xFFu;
    if (stainKind == SURFACE_STAIN_KIND_BLOOD || (sc2 & GPU_PARTICLE_SCREEN_BLOOD_BIT) != 0u)
    {
        return GPU_PARTICLE_LIQUID_CLOUD_BLOOD;
    }
    if (stainKind == SURFACE_STAIN_KIND_ACID || (sc2 & GPU_PARTICLE_SCREEN_ACID_BIT) != 0u)
    {
        return GPU_PARTICLE_LIQUID_CLOUD_ACID;
    }
    return 0u;
}

void emitLiquidWaterCloudEvent(
    const float3 worldPos,
    const float  curSize,
    const uint   cloudKind,
    const float3 colorRgb)
{
    uint evIdx = 0u;
    InterlockedAdd(screenHitCounters[2], 1u, evIdx);
    if (evIdx < GPU_PARTICLE_MAX_LIQUID_WATER_EVENTS)
    {
        const uint base = 4u + evIdx * 4u;
        const uint kindBits = cloudKind & 0x3u;
        const uint r6 = uint(clamp(colorRgb.r, 0.0, 1.0) * 63.0 + 0.5) & 0x3Fu;
        const uint g6 = uint(clamp(colorRgb.g, 0.0, 1.0) * 63.0 + 0.5) & 0x3Fu;
        const uint sizeBits = f32tof16(clamp(curSize, 0.004, 1.0));
        screenHitCounters[base + 0u] = asuint(worldPos.x);
        screenHitCounters[base + 1u] = asuint(worldPos.y);
        screenHitCounters[base + 2u] = asuint(worldPos.z);
        screenHitCounters[base + 3u] = kindBits | (r6 << 4u) | (g6 << 10u) | (sizeBits << 16u);
    }
}

void dissolveParticleInWater(inout float4 posAndAge, inout float4 velAndLife)
{
    const float maxRemLife = 0.30;
    velAndLife.w = min(velAndLife.w, posAndAge.w + maxRemLife);
}

float3 bisectMediumExitPos(const float3 insidePos, const float3 outsidePos, uint mediumCount)
{
    float3 inPt = insidePos;
    float3 outPt = outsidePos;
    [unroll]
    for (uint b = 0u; b < 4u; b++)
    {
        const float3 mid = 0.5 * (inPt + outPt);
        if (sampleMediumAt(mid, mediumCount).kind != GPU_PARTICLE_MEDIUM_AIR)
        {
            inPt = mid;
        }
        else
        {
            outPt = mid;
        }
    }
    return 0.5 * (inPt + outPt);
}

void advanceWithWorldCollision(
    inout float3 pos,
    inout float3 vel,
    inout float spinSpeed,
    inout uint cluster,
    inout uint flags,
    inout uint2 attachMeta,
    inout float4 stainConfig,
    const float4 physics,
    const float curSize,
    const uint mode,
    const float dt,
    const uint particleSeed,
    const float3 colorStartRgb,
    const bool curPassThrough,
    const uint mediumCount,
    const float effectiveRestitution,
    const bool allowFloorRest,
    out bool outKilled,
    out bool outShattered,
    out float3 outHitPos,
    out float3 outHitNormal)
{
    outKilled = false;
    outShattered = false;
    outHitPos = pos;
    outHitNormal = safeNormalize(simParams.worldUpAndDt.xyz);

    if ((simParams.counts.w & GPU_PARTICLE_SIM_FLAG_ENABLE_COLLISION) == 0u ||
        (flags & GPU_PARTICLE_FLAG_COLLIDE_WORLD) == 0u)
    {
        pos += vel * dt;
        return;
    }

    const float3 worldUp = safeNormalize(simParams.worldUpAndDt.xyz);
    const float rClear = computeParticleClearance(curSize, mode);
    bool inPassThrough = curPassThrough;

    float remDt = dt;
    [loop]
    for (uint sub = 0u; sub < 3u; sub++)
    {
        const float3 stepVec = vel * remDt;
        const float stepLen = length(stepVec);
        if (stepLen <= 1e-5)
        {
            break;
        }

        const float3 stepDir = stepVec / stepLen;

        RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
        RayDesc rayDesc;
        rayDesc.Origin    = pos;
        rayDesc.Direction = stepDir;
        rayDesc.TMin      = 0.0;
        rayDesc.TMax      = stepLen + rClear;

        query.TraceRayInline(topLevelAS, RAY_FLAG_NONE, q2GetSecondaryNearCullMask(globalUniform.rayCullMaskWorld), rayDesc);
        while (query.Proceed())
        {
        }

        if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
        {
            pos += stepVec;
            break;
        }

        const int instIdx       = (int)query.CommittedInstanceIndex();
        const int instCustomIdx = (int)query.CommittedInstanceID();
        const int geomIdx       = (int)query.CommittedGeometryIndex();
        const int primIdx       = (int)query.CommittedPrimitiveIndex();
        const float2 bary       = query.CommittedTriangleBarycentrics();
        const ShTriangle tr     = getTriangle(instIdx, instCustomIdx, geomIdx, primIdx);

        const float3 p0 = getColumn(tr.positions, 0);
        const float3 p1 = getColumn(tr.positions, 1);
        const float3 p2 = getColumn(tr.positions, 2);
        const float3 rawCross = cross(p1 - p0, p2 - p0);
        float3 N = safeNormalize(rawCross);
        if (dot(N, stepDir) > 0.0)
        {
            N = -N;
        }

        const float hitDist = query.CommittedRayT();
        const float3 hitPos = pos + stepDir * hitDist;

        const uint nonLavaFlags = GEOM_INST_FLAG_MEDIA_TYPE_WATER |
                                  GEOM_INST_FLAG_MEDIA_TYPE_ACID |
                                  GEOM_INST_FLAG_MEDIA_TYPE_GLASS |
                                  GEOM_INST_FLAG_PORTAL;
        const bool hitOpaqueLava =
            ((tr.geometryInstanceFlags & GEOM_INST_FLAG_TURB_WARP) != 0u) &&
            ((tr.geometryInstanceFlags & nonLavaFlags) == 0u) &&
            (abs(dot(N, worldUp)) >= 0.65);
        if (hitOpaqueLava)
        {
            if (dot(vel, worldUp) < -0.15)
            {
                if ((simParams.counts.w & GPU_PARTICLE_SIM_FLAG_LIQUID_WAVES) != 0u)
                {
                    const float hitSpeed = length(vel);
                    if (hitSpeed > 0.35)
                    {
                        uint waveIdx = 0u;
                        InterlockedAdd(liquidWaveImpulseCounter[0], 1u, waveIdx);
                        if (waveIdx < LIQUID_WAVE_MAX_GPU_IMPULSES)
                        {
                            ShLiquidWaveImpulse imp;
                            imp.posAndRadius = float4(hitPos, clamp(curSize * 9.0, 0.42, 0.85));
                            imp.velAndStrength = float4(
                                vel,
                                clamp(hitSpeed * 0.58 * max(curSize / 0.03, 0.75), 0.75, 2.30));
                            imp.mediumFlagsAndPad = uint4(LIQUID_WAVE_MEDIUM_LAVA, LIQUID_WAVE_IMPULSE_RING_BIT, 0u, 0u);
                            liquidWaveImpulseBuffer[waveIdx] = imp;
                        }
                    }
                }
                outKilled = true;
                pos = hitPos;
                break;
            }

            pos = hitPos + stepDir * 0.004;
            remDt *= saturate(1.0 - hitDist / max(stepLen, 1e-5));
            if (remDt <= 1e-5)
            {
                break;
            }
            continue;
        }

        const bool isExplicitLiquidSurface =
            (tr.geometryInstanceFlags & (GEOM_INST_FLAG_MEDIA_TYPE_WATER |
                                         GEOM_INST_FLAG_MEDIA_TYPE_ACID |
                                         GEOM_INST_FLAG_TURB_WARP)) != 0u;
        const bool isLiquidOrNonDecalSurface =
            isExplicitLiquidSurface || (tr.portalIndex & uint(PORTAL_FLAG_RECEIVE_DECALS)) == 0u;
        if ((flags & GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA) != 0u && mediumCount > 0u)
        {
            const bool exitingToAir =
                inPassThrough && isExplicitLiquidSurface &&
                sampleMediumAt(hitPos + stepDir * 0.06, mediumCount).kind == GPU_PARTICLE_MEDIUM_AIR;
            const MediumSample behindMed = sampleMediumAt(hitPos - N * 0.08, mediumCount);
            if (exitingToAir || (!inPassThrough && isLiquidOrNonDecalSurface && behindMed.passThrough))
            {
                pos = hitPos + stepDir * 0.004 - (exitingToAir ? (float3)0.0 : N * 0.004);
                inPassThrough = !exitingToAir;
                remDt *= saturate(1.0 - hitDist / max(stepLen, 1e-5));
                if (remDt <= 1e-5)
                {
                    break;
                }
                continue;
            }
        }

        if (tr.cluster != 0u)
        {
            cluster = tr.cluster;
        }

        const float3 impactVel = vel;
        const bool hitSubmerged =
            mediumCount > 0u &&
            sampleMediumAt(hitPos + N * 0.04, mediumCount).kind != GPU_PARTICLE_MEDIUM_AIR;
        if (simParams.timeAndGravity.w > 0.5 &&
            (flags & GPU_PARTICLE_FLAG_LEAVE_STAIN) != 0u &&
            (asuint(stainConfig.z) & GPU_PARTICLE_STAIN_EMITTED_BIT) == 0u &&
            !hitSubmerged &&
            surfaceStainCanReceive(uint(instCustomIdx), tr.geometryInstanceFlags, tr.portalIndex))
        {
            const uint stainObjectId = surfaceStainUnpackObjectId(tr.portalIndex);
            float3 stainPos = hitPos;
            float3 stainN = N;
            float3 stainVel = impactVel;
            bool canStamp = true;
            if (stainObjectId != 0u)
            {
                const int globalGeomIdx = getGeometryIndex(instIdx, instCustomIdx, geomIdx);
                const ShGeometryInstance inst = geometryInstances[globalGeomIdx];
                canStamp = surfaceStainWorldToLocal(inst.model, hitPos, N, impactVel, stainPos, stainN, stainVel);
            }
            if (canStamp)
            {
                emitSurfaceStainFromHit(stainPos, stainN, stainVel, stainObjectId, curSize, particleSeed, stainConfig, colorStartRgb);
                stainConfig.z = asfloat(asuint(stainConfig.z) | GPU_PARTICLE_STAIN_EMITTED_BIT);
            }
        }

        if ((flags & GPU_PARTICLE_FLAG_SHATTER_ON_COLLISION) != 0u)
        {
            outShattered = true;
            outHitPos = hitPos;
            outHitNormal = N;
            break;
        }
        if ((flags & GPU_PARTICLE_FLAG_KILL_ON_COLLISION) != 0u)
        {
            outKilled = true;
            pos = hitPos;
            break;
        }

        const float safeTravel = max(hitDist - rClear, 0.0);
        pos += stepDir * safeTravel;
        if (hitDist < rClear)
        {
            pos += N * (rClear - hitDist + 5e-4);
        }
        else
        {
            pos += N * 5e-4;
        }

        const float vDotN = dot(vel, N);
        if (vDotN < 0.0)
        {
            const float3 vN = vDotN * N;
            const float3 vT = vel - vN;
            vel = -vN * clamp(effectiveRestitution, 0.0, 1.0) + vT * saturate(1.0 - physics.w);
        }

        spinSpeed *= saturate(1.0 - 0.5 * physics.w);

        if (allowFloorRest &&
            dot(N, worldUp) > 0.55 &&
            length(vel) < simParams.timeAndGravity.z)
        {
            uint hitMovIdx = 0u;
            if (isStaticMovableGeom(instIdx, instCustomIdx, geomIdx, hitMovIdx))
            {
                const float normalSign = dot(rawCross, N) >= 0.0 ? 1.0 : -1.0;
                vel = float3(bary.x, bary.y, normalSign);
                attachMeta = uint2(hitMovIdx, uint(max(primIdx, 0)));
                spinSpeed = 0.0;
                flags = (flags & ~GPU_PARTICLE_FLAG_RESTING_DYNAMIC) |
                        GPU_PARTICLE_FLAG_RESTING |
                        GPU_PARTICLE_FLAG_RESTING_MOVABLE;
            }
            else if (isDynamicInstance(instCustomIdx))
            {
                vel = (mode == GPU_PARTICLE_MODE_NAIL_3D) ? N : (float3)0.0;
                spinSpeed = 0.0;
                flags = (flags & ~GPU_PARTICLE_FLAG_RESTING_MOVABLE) |
                        GPU_PARTICLE_FLAG_RESTING |
                        GPU_PARTICLE_FLAG_RESTING_DYNAMIC;
            }
            else
            {
                vel = (mode == GPU_PARTICLE_MODE_LIQUID || mode == GPU_PARTICLE_MODE_NAIL_3D) ? N : (float3)0.0;
                spinSpeed = 0.0;
                flags = (flags & ~(GPU_PARTICLE_FLAG_RESTING_MOVABLE | GPU_PARTICLE_FLAG_RESTING_DYNAMIC)) |
                        GPU_PARTICLE_FLAG_RESTING;
            }
            if ((flags & GPU_PARTICLE_FLAG_LEAVE_STAIN) != 0u)
            {
                stainConfig.z = asfloat(asuint(stainConfig.z) | GPU_PARTICLE_STAIN_EMITTED_BIT);
            }
            break;
        }

        remDt *= saturate(1.0 - safeTravel / max(stepLen, 1e-5));
        if (remDt <= 1e-5)
        {
            break;
        }
    }
}

bool isUnderwaterSmokeBillboardCandidate(uint mode, uint flags, const ShGpuParticle p, float4 stainConfig)
{
    return mode == GPU_PARTICLE_MODE_BILLBOARD &&
           (flags & GPU_PARTICLE_FLAG_ADDITIVE) == 0u &&
           p.sizeAndStretch.w <= 0.05 &&
           detectLiquidCloudKind(stainConfig) == 0u;
}

void convertSmokeBillboardToBubble(
    uint mediumKind,
    inout uint mode,
    inout uint flags,
    inout float3 vel,
    inout ShGpuParticle p,
    inout float buoyancy,
    inout float dragScale,
    inout float quenchRate,
    inout float hazardRate,
    inout float entryRetention,
    inout float turbScale)
{
    mode = GPU_PARTICLE_MODE_BUBBLE;
    p.meta.y = 0u;
    flags &= ~(GPU_PARTICLE_FLAG_ADDITIVE |
               GPU_PARTICLE_FLAG_EXTINGUISH_IN_LIQUID |
               GPU_PARTICLE_FLAG_KILL_ON_LIQUID_ENTRY |
               GPU_PARTICLE_FLAG_FLOAT_ON_SURFACE |
               GPU_PARTICLE_FLAG_REST_ON_FLOOR |
               GPU_PARTICLE_FLAG_LEAVE_STAIN);
    flags |= GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA | GPU_PARTICLE_FLAG_POP_ON_LIQUID_EXIT;
    flags = gpuParticleSetMedium(flags, mediumKind);

    const float baseSize = clamp(max(p.sizeAndStretch.x, p.sizeAndStretch.y) * 0.24, 0.018, 0.055);
    p.sizeAndStretch.x = baseSize;
    p.sizeAndStretch.y = baseSize * 1.15;
    p.sizeAndStretch.w = 0.0;
    p.physics.x = -0.18;
    p.physics.y = max(p.physics.y, 1.4);

    const bool isSlime = (mediumKind == GPU_PARTICLE_MEDIUM_SLIME);
    p.colorStart = isSlime ? float4(0.76, 0.96, 0.72, 0.86) : float4(0.85, 0.94, 1.00, 0.86);
    p.colorEnd   = isSlime ? float4(0.72, 0.92, 0.68, 0.50) : float4(0.85, 0.94, 1.00, 0.50);

    buoyancy = isSlime ? 0.42 : 0.55;
    dragScale = 1.0;
    quenchRate = 0.0;
    hazardRate = 0.0;
    entryRetention = 0.45;
    turbScale = 0.85;
    const uint packedRet = uint(round(saturate(entryRetention) * 255.0));
    const uint packedTurb = uint(round(saturate(turbScale * 0.25) * 255.0));
    p.mediumResponse = float4(buoyancy, dragScale, 0.0, asfloat((packedTurb << 24u) | (packedRet << 16u)));
    vel *= 0.45;
}

[numthreads(64, 1, 1)]
void main(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint tid          = dispatchThreadId.x;
    const uint maxParticles = simParams.counts.x;
    const uint primaryLimit = min(simParams.counts.y, simParams.shatterInfo.x);
    const uint totalThreads = simParams.shatterInfo.w;

    if (tid >= totalThreads)
    {
        return;
    }

    const uint slot = tid < primaryLimit
        ? tid
        : (simParams.shatterInfo.x + (tid - primaryLimit));
    if (slot >= maxParticles)
    {
        return;
    }

    ShGpuParticle p = particlePool[slot];
    if (p.velAndLife.w <= 0.0 || p.posAndAge.w >= p.velAndLife.w)
    {
        particleAabbs[slot] = gpuMakeInactiveParticleAabb();
        return;
    }

    const float dt = clamp(simParams.worldUpAndDt.w, 0.0, 0.1);
    p.posAndAge.w += dt;
    if (p.posAndAge.w >= p.velAndLife.w)
    {
        killParticleSlot(slot);
        return;
    }

    uint mode = min(p.meta.x & 0xFFu, GPU_PARTICLE_MODE_COUNT - 1u);
    uint flags = p.meta.x >> 8u;
    const float lifeFrac = saturate(p.posAndAge.w / p.velAndLife.w);
    float curSize = lerp(p.sizeAndStretch.x, p.sizeAndStretch.y, lifeFrac);

    float3 pos = p.posAndAge.xyz;
    float3 vel = p.velAndLife.xyz;
    float spinSpeed = p.spinData.y;
    uint2 attachMeta = uint2(asuint(p.spinData.z), asuint(p.spinData.w));
    uint cluster = p.meta.z;
    float4 stainConfig = p.stainConfig;

    if ((simParams.counts.w & GPU_PARTICLE_SIM_FLAG_INVALIDATE_STATIC_ATTACH) != 0u &&
        (flags & GPU_PARTICLE_FLAG_RESTING) != 0u)
    {
        if ((flags & GPU_PARTICLE_FLAG_RESTING_MOVABLE) != 0u)
        {
            flags = (flags & ~GPU_PARTICLE_FLAG_RESTING_MOVABLE) | GPU_PARTICLE_FLAG_RESTING_DYNAMIC;
            vel = (float3)0.0;
            attachMeta = uint2(0u, 0u);
        }
        else if ((flags & GPU_PARTICLE_FLAG_RESTING_DYNAMIC) == 0u)
        {
            flags |= GPU_PARTICLE_FLAG_RESTING_DYNAMIC;
        }
    }

    if (dt > 0.0)
    {
        const uint vectorFieldCount = simParams.counts.z & 0xFFFFu;
        const uint mediumCount = min(simParams.counts.z >> 16u, MAX_GPU_MEDIUM_VOLUMES);
        bool mediaEnabled = (flags & GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA) != 0u && mediumCount > 0u;

        if ((flags & GPU_PARTICLE_FLAG_VECTOR_FIELDS) != 0u && vectorFieldCount > 0u)
        {
            applyVectorFields(pos, vel, flags, dt);
        }

        MediumSample curMed = makeAirMedium();
        float buoyancy = 0.0;
        float dragScale = 1.0;
        float quenchRate = 0.0;
        float hazardRate = 0.0;
        float entryRetention = 0.35;
        float turbScale = 0.0;
        uint liquidCloudKind = 0u;
        bool morphedToBubble = false;

        if (!mediaEnabled && mediumCount > 0u &&
            isUnderwaterSmokeBillboardCandidate(mode, flags, p, stainConfig))
        {
            curMed = sampleMediumAt(pos, mediumCount);
            if (curMed.kind == GPU_PARTICLE_MEDIUM_WATER || curMed.kind == GPU_PARTICLE_MEDIUM_SLIME)
            {
                convertSmokeBillboardToBubble(curMed.kind, mode, flags, vel, p,
                                              buoyancy, dragScale, quenchRate, hazardRate,
                                              entryRetention, turbScale);
                mediaEnabled = true;
                morphedToBubble = true;
                curSize = lerp(p.sizeAndStretch.x, p.sizeAndStretch.y, lifeFrac);
            }
        }

        if (mediaEnabled)
        {
            const uint prevKind = gpuParticleGetMedium(flags);
            if (!morphedToBubble)
            {
                gpuUnpackMediumResponse(p.mediumResponse, buoyancy, dragScale, quenchRate,
                                        hazardRate, entryRetention, turbScale);
                curMed = sampleMediumAt(pos, mediumCount);
                if ((curMed.kind == GPU_PARTICLE_MEDIUM_WATER || curMed.kind == GPU_PARTICLE_MEDIUM_SLIME) &&
                    isUnderwaterSmokeBillboardCandidate(mode, flags, p, stainConfig))
                {
                    convertSmokeBillboardToBubble(curMed.kind, mode, flags, vel, p,
                                                  buoyancy, dragScale, quenchRate, hazardRate,
                                                  entryRetention, turbScale);
                    morphedToBubble = true;
                    curSize = lerp(p.sizeAndStretch.x, p.sizeAndStretch.y, lifeFrac);
                }
            }
            liquidCloudKind =
                (!morphedToBubble && curMed.kind == GPU_PARTICLE_MEDIUM_WATER)
                    ? detectLiquidCloudKind(stainConfig)
                    : 0u;

            if (!morphedToBubble && prevKind == GPU_PARTICLE_MEDIUM_AIR && curMed.kind != GPU_PARTICLE_MEDIUM_AIR)
            {
                if ((simParams.counts.w & GPU_PARTICLE_SIM_FLAG_LIQUID_WAVES) != 0u &&
                    (curMed.kind == GPU_PARTICLE_MEDIUM_WATER ||
                     curMed.kind == GPU_PARTICLE_MEDIUM_SLIME ||
                     curMed.kind == GPU_PARTICLE_MEDIUM_LAVA))
                {
                    const float entrySpeed = length(vel);
                    if (entrySpeed > 0.6)
                    {
                        uint waveIdx = 0u;
                        InterlockedAdd(liquidWaveImpulseCounter[0], 1u, waveIdx);
                        if (waveIdx < LIQUID_WAVE_MAX_GPU_IMPULSES)
                        {
                            const bool isLavaMed = (curMed.kind == GPU_PARTICLE_MEDIUM_LAVA);
                            ShLiquidWaveImpulse imp;
                            imp.posAndRadius = float4(
                                pos,
                                isLavaMed ? clamp(curSize * 9.0, 0.42, 0.85) : clamp(curSize * 5.0, 0.22, 0.50));
                            imp.velAndStrength = float4(
                                vel,
                                isLavaMed
                                    ? clamp(entrySpeed * 0.58 * max(curSize / 0.03, 0.75), 0.75, 2.30)
                                    : clamp(entrySpeed * 0.16 * max(curSize / 0.03, 0.4), 0.12, 0.85));
                            imp.mediumFlagsAndPad = uint4(curMed.kind, LIQUID_WAVE_IMPULSE_RING_BIT, 0u, 0u);
                            liquidWaveImpulseBuffer[waveIdx] = imp;
                        }
                    }
                }
                if (liquidCloudKind != 0u)
                {
                    emitLiquidWaterCloudEvent(pos, curSize, liquidCloudKind, p.colorStart.rgb);
                    dissolveParticleInWater(p.posAndAge, p.velAndLife);
                }
                if (liquidCloudKind == 0u && (flags & GPU_PARTICLE_FLAG_SHATTER_ON_COLLISION) != 0u)
                {
                    const float3 worldUpInit = safeNormalize(simParams.worldUpAndDt.xyz);
                    emitShatterAndReplaceWithChild0(slot, pos, worldUpInit, worldUpInit, curSize, p, mode, flags);
                    return;
                }
                if ((flags & GPU_PARTICLE_FLAG_KILL_ON_LIQUID_ENTRY) != 0u)
                {
                    killParticleSlot(slot);
                    return;
                }
                applyLiquidEntry(vel, p.posAndAge.w, p.velAndLife.w, p.sizeAndStretch.w,
                                 flags, entryRetention, curMed.quench);
            }
            else if (prevKind != GPU_PARTICLE_MEDIUM_UNINITIALIZED &&
                     prevKind != GPU_PARTICLE_MEDIUM_AIR &&
                     curMed.kind == GPU_PARTICLE_MEDIUM_AIR &&
                     (flags & GPU_PARTICLE_FLAG_POP_ON_LIQUID_EXIT) != 0u)
            {
                if (mode == GPU_PARTICLE_MODE_BUBBLE)
                {
                    const float3 worldUpExit = safeNormalize(simParams.worldUpAndDt.xyz);
                    emitBubblePopAndKill(slot, pos, worldUpExit, curSize, p, prevKind);
                }
                else
                {
                    killParticleSlot(slot);
                }
                return;
            }
            else if (liquidCloudKind != 0u)
            {
                dissolveParticleInWater(p.posAndAge, p.velAndLife);
            }

            if ((flags & GPU_PARTICLE_FLAG_RESTING) != 0u &&
                curMed.kind != GPU_PARTICLE_MEDIUM_AIR &&
                (flags & GPU_PARTICLE_FLAG_NO_FLOOR_REST_IN_LIQUID) != 0u)
            {
                wakeRestingParticle(vel, flags);
            }

            const float quenchStep = quenchRate * curMed.quench * dt;
            const float hazardStep = hazardRate * curMed.hazard * dt;
            p.posAndAge.w += quenchStep + hazardStep;
            if (quenchStep > 0.0)
            {
                p.sizeAndStretch.w *= exp(-quenchStep * 1.5);
            }
            if (p.posAndAge.w >= p.velAndLife.w)
            {
                killParticleSlot(slot);
                return;
            }
        }

        if ((flags & GPU_PARTICLE_FLAG_RESTING_MOVABLE) != 0u)
        {
            updateRestingOnStaticMovable(pos, vel, cluster, flags, attachMeta, curSize, mode);
        }
        else if ((flags & GPU_PARTICLE_FLAG_RESTING_DYNAMIC) != 0u)
        {
            updateRestingOnDynamic(pos, vel, cluster, flags, attachMeta, curSize, mode, dt);
        }

        if ((flags & GPU_PARTICLE_FLAG_RESTING) == 0u)
        {
            const float3 worldUp = safeNormalize(simParams.worldUpAndDt.xyz);
            const float3 prevPos = pos;

            if (mediaEnabled)
            {
                const float effBuoyancy = (liquidCloudKind != 0u) ? min(buoyancy, 0.12) : buoyancy;
                const float effDragScale = (liquidCloudKind != 0u) ? max(dragScale, 3.2) : dragScale;
                const float effGravity = p.physics.x * curMed.gravityMul - effBuoyancy * curMed.density;
                vel -= worldUp * (simParams.timeAndGravity.y * effGravity * dt);
                const float effDrag = max(p.physics.y, 0.0) + curMed.viscosity * effDragScale;
                vel = curMed.flow + (vel - curMed.flow) * exp(-effDrag * dt);
                if (mode == GPU_PARTICLE_MODE_BUBBLE && curMed.kind != GPU_PARTICLE_MEDIUM_AIR)
                {
                    float3 tangentU, tangentV;
                    gpuBuildOrthoBasis(worldUp, tangentU, tangentV);
                    const float wobblePhase = float(slot) * 1.73 + simParams.timeAndGravity.x * 5.2;
                    const float3 wobble = (tangentU * cos(wobblePhase) + tangentV * sin(wobblePhase * 0.87)) * 0.38;
                    vel += wobble * dt;
                }
                if (curMed.turbStr > 0.0 && turbScale > 0.0)
                {
                    vel += gpuParticleCurlNoise(pos * max(curMed.turbFreq, 0.05),
                                                simParams.timeAndGravity.x * 0.6) *
                           (curMed.turbStr * turbScale * dt);
                }
                if (curMed.viscosity > 0.0)
                {
                    spinSpeed *= exp(-0.5 * curMed.viscosity * dt);
                }
            }
            else
            {
                vel -= worldUp * (simParams.timeAndGravity.y * p.physics.x * dt);
                vel *= exp(-max(p.physics.y, 0.0) * dt);
            }

            const float effRestitution = mediaEnabled
                ? clamp(p.physics.z, 0.0, 1.0) / (1.0 + 0.5 * max(curMed.viscosity, 0.0))
                : p.physics.z;
            const bool allowFloorRest = (flags & GPU_PARTICLE_FLAG_REST_ON_FLOOR) != 0u &&
                !(mediaEnabled && curMed.kind != GPU_PARTICLE_MEDIUM_AIR &&
                  (flags & GPU_PARTICLE_FLAG_NO_FLOOR_REST_IN_LIQUID) != 0u);

            bool hitKilled = false;
            bool hitShattered = false;
            float3 shatterHitPos = pos;
            float3 shatterHitNormal = worldUp;
            advanceWithWorldCollision(pos, vel, spinSpeed, cluster, flags, attachMeta,
                                      stainConfig, p.physics, curSize, mode, dt,
                                      p.meta.w, p.colorStart.rgb,
                                      curMed.passThrough, mediumCount, effRestitution, allowFloorRest,
                                      hitKilled, hitShattered, shatterHitPos, shatterHitNormal);
            const uint screenHitBits = asuint(stainConfig.z) & (GPU_PARTICLE_SCREEN_BLOOD_BIT | GPU_PARTICLE_SCREEN_ACID_BIT);
            if (screenHitBits != 0u)
            {
                const float3 camPos = globalUniform.cameraPosition.xyz;
                if (all(isfinite(camPos)))
                {
                    const float3 endPos = hitShattered ? shatterHitPos : pos;
                    const float3 seg = endPos - prevPos;
                    const float segLenSq = dot(seg, seg);
                    const float t = (segLenSq > 1e-10) ? saturate(dot(camPos - prevPos, seg) / segLenSq) : 0.0;
                    const float3 closest = prevPos + seg * t;
                    const float hitRadius = clamp(0.45 + curSize * 7.5, 0.45, 9.5);
                    const float3 delta = closest - camPos;
                    if (dot(delta, delta) <= hitRadius * hitRadius)
                    {
                        if ((screenHitBits & GPU_PARTICLE_SCREEN_BLOOD_BIT) != 0u)
                        {
                            InterlockedAdd(screenHitCounters[0], 1u);
                        }
                        if ((screenHitBits & GPU_PARTICLE_SCREEN_ACID_BIT) != 0u)
                        {
                            InterlockedAdd(screenHitCounters[1], 1u);
                        }
                        killParticleSlot(slot);
                        return;
                    }
                }
            }
            if (hitShattered)
            {
                emitShatterAndReplaceWithChild0(slot, shatterHitPos, shatterHitNormal, worldUp,
                                                curSize, p, mode, flags);
                return;
            }
            if (hitKilled)
            {
                killParticleSlot(slot);
                return;
            }
            p.spinData.x += spinSpeed * dt;

            if (mediaEnabled)
            {
                MediumSample postMed = sampleMediumAt(pos, mediumCount);
                if (curMed.kind == GPU_PARTICLE_MEDIUM_AIR && postMed.kind != GPU_PARTICLE_MEDIUM_AIR)
                {
                    if ((postMed.kind == GPU_PARTICLE_MEDIUM_WATER || postMed.kind == GPU_PARTICLE_MEDIUM_SLIME) &&
                        isUnderwaterSmokeBillboardCandidate(mode, flags, p, stainConfig))
                    {
                        convertSmokeBillboardToBubble(postMed.kind, mode, flags, vel, p,
                                                      buoyancy, dragScale, quenchRate, hazardRate,
                                                      entryRetention, turbScale);
                    }
                    else
                    {
                        const uint postCloudKind = (postMed.kind == GPU_PARTICLE_MEDIUM_WATER)
                            ? detectLiquidCloudKind(stainConfig)
                            : 0u;
                        if (postCloudKind != 0u)
                        {
                            emitLiquidWaterCloudEvent(pos, curSize, postCloudKind, p.colorStart.rgb);
                            dissolveParticleInWater(p.posAndAge, p.velAndLife);
                            liquidCloudKind = postCloudKind;
                        }
                        if (postCloudKind == 0u && (flags & GPU_PARTICLE_FLAG_SHATTER_ON_COLLISION) != 0u)
                        {
                            float3 lo = prevPos;
                            float3 hi = pos;
                            [unroll]
                            for (uint b = 0u; b < 4u; b++)
                            {
                                const float3 mid = 0.5 * (lo + hi);
                                if (sampleMediumAt(mid, mediumCount).kind == GPU_PARTICLE_MEDIUM_AIR)
                                {
                                    lo = mid;
                                }
                                else
                                {
                                    hi = mid;
                                }
                            }
                            emitShatterAndReplaceWithChild0(slot, lo, worldUp, worldUp, curSize, p, mode, flags);
                            return;
                        }
                        if ((flags & GPU_PARTICLE_FLAG_KILL_ON_LIQUID_ENTRY) != 0u)
                        {
                            killParticleSlot(slot);
                            return;
                        }
                        applyLiquidEntry(vel, p.posAndAge.w, p.velAndLife.w, p.sizeAndStretch.w,
                                         flags, entryRetention, postMed.quench);
                        if (p.posAndAge.w >= p.velAndLife.w)
                        {
                            killParticleSlot(slot);
                            return;
                        }
                        if (postCloudKind == 0u && (flags & GPU_PARTICLE_FLAG_FLOAT_ON_SURFACE) != 0u)
                        {
                            const float vUp = dot(vel, worldUp);
                            if (vUp < 0.0)
                            {
                                float3 airPt = prevPos;
                                float3 liqPt = pos;
                                [unroll]
                                for (uint b = 0u; b < 4u; b++)
                                {
                                    const float3 mid = 0.5 * (airPt + liqPt);
                                    if (sampleMediumAt(mid, mediumCount).kind == GPU_PARTICLE_MEDIUM_AIR)
                                    {
                                        airPt = mid;
                                    }
                                    else
                                    {
                                        liqPt = mid;
                                    }
                                }
                                pos = liqPt;
                                vel -= worldUp * (vUp * 0.90);
                                postMed = sampleMediumAt(pos, mediumCount);
                            }
                        }
                    }
                }
                else if (curMed.kind != GPU_PARTICLE_MEDIUM_AIR && postMed.kind == GPU_PARTICLE_MEDIUM_AIR)
                {
                    if ((flags & GPU_PARTICLE_FLAG_POP_ON_LIQUID_EXIT) != 0u)
                    {
                        if (mode == GPU_PARTICLE_MODE_BUBBLE)
                        {
                            const float3 popPos = bisectMediumExitPos(prevPos, pos, mediumCount);
                            emitBubblePopAndKill(slot, popPos, worldUp, curSize, p, curMed.kind);
                        }
                        else
                        {
                            killParticleSlot(slot);
                        }
                        return;
                    }
                    if (liquidCloudKind == 0u && (flags & GPU_PARTICLE_FLAG_FLOAT_ON_SURFACE) != 0u)
                    {
                        clampFloatToSurface(prevPos, pos, vel, worldUp, mediumCount);
                        postMed = sampleMediumAt(pos, mediumCount);
                    }
                }
                flags = gpuParticleSetMedium(flags, postMed.kind);
            }
            else if (mediumCount > 0u && isUnderwaterSmokeBillboardCandidate(mode, flags, p, stainConfig))
            {
                const MediumSample postMed = sampleMediumAt(pos, mediumCount);
                if (postMed.kind == GPU_PARTICLE_MEDIUM_WATER || postMed.kind == GPU_PARTICLE_MEDIUM_SLIME)
                {
                    float b = 0.0, d = 1.0, q = 0.0, h = 0.0, r = 0.45, ts = 0.85;
                    convertSmokeBillboardToBubble(postMed.kind, mode, flags, vel, p, b, d, q, h, r, ts);
                }
            }
        }
        else if (mediaEnabled)
        {
            flags = gpuParticleSetMedium(flags, curMed.kind);
        }
    }

    p.posAndAge.xyz = pos;
    p.velAndLife.xyz = vel;
    p.meta.x = mode | (flags << 8u);
    p.meta.z = cluster;
    p.spinData.y = spinSpeed;
    p.spinData.z = asfloat(attachMeta.x);
    p.spinData.w = asfloat(attachMeta.y);
    p.stainConfig = stainConfig;
    particlePool[slot] = p;
    particleAabbs[slot] = gpuComputeParticleAabb(
        p, globalUniform.cameraPosition.xyz, safeNormalize(simParams.worldUpAndDt.xyz));

    appendParticleToBucket(slot, mode, flags, maxParticles);
}
