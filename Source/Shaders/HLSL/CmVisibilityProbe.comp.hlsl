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
#include "ShaderCommonHLSL.hlsli"

struct ProbeRayStats
{
    uint counts[RAY_STATS_CATEGORY_COUNT];
    uint chunkVisPad[32 - RAY_STATS_CATEGORY_COUNT];
    uint chunkVisMask[CHUNK_VIS_MASK_WORDS];
};

struct VisibilityProbePush
{
    uint chunkCount;
    uint frameSeed;
    float rayLength;
    uint pad;
};

[[vk::binding(BINDING_ACCELERATION_STRUCTURE_MAIN, 0)]] RaytracingAccelerationStructure g_probeTlas : register(t0, space0);
[[vk::binding(BINDING_GEOMETRY_INSTANCES, 2)]] StructuredBuffer<ShGeometryInstance> g_probeGeomInstances;
[[vk::binding(0, 3)]] StructuredBuffer<ShVisibilityChunkAabb> g_chunkAabbs;
[[vk::binding(0, 4)]] RWStructuredBuffer<ProbeRayStats> g_probeRayStats;
[[vk::push_constant]] ConstantBuffer<VisibilityProbePush> g_probePush;

static const uint kProbeRayCount = 512u;
static const float kProbeTMin = 0.0001;
static const float kProbeHitBackoff = 0.05;
static const float kPi = 3.14159265359;
static const float kGoldenAngle = 2.39996322973;

uint probeHash(uint v)
{
    v ^= v >> 16u;
    v *= 0x7FEB352Du;
    v ^= v >> 15u;
    v *= 0x846CA68Bu;
    v ^= v >> 16u;
    return v;
}

float probeRand01(uint seed)
{
    return float(probeHash(seed) & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

void buildOrthonormalBasis(float3 n, out float3 t, out float3 b)
{
    const float3 up = abs(n.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    t = normalize(cross(up, n));
    b = cross(n, t);
}

float3 generateProbeDirection(uint tid, uint frameSeed)
{
    const float z = 1.0 - 2.0 * (float(tid) + 0.5) / float(kProbeRayCount);
    const float r = sqrt(max(1.0 - z * z, 0.0));
    const float phi = kGoldenAngle * float(tid);
    const float3 localDir = float3(r * cos(phi), r * sin(phi), z);

    // Seeded random frame rotation removes fixed-pole bias across frames.
    const float uz = probeRand01(frameSeed * 747796405u + 2891336453u) * 2.0 - 1.0;
    const float uPhi = probeRand01(frameSeed * 277803737u + 1442695041u) * (2.0 * kPi);
    const float ur = sqrt(max(1.0 - uz * uz, 0.0));
    const float3 axis = float3(ur * cos(uPhi), ur * sin(uPhi), uz);
    const float angle = probeRand01(frameSeed * 1664525u + 1013904223u) * (2.0 * kPi);
    const float sinA = sin(angle);
    const float cosA = cos(angle);
    return normalize(localDir * cosA + cross(axis, localDir) * sinA + axis * (dot(axis, localDir) * (1.0 - cosA)));
}

float3 sampleBounceCone(float3 centerDir, uint tid, uint frameSeed)
{
    const float u0 = probeRand01(tid * 1973u ^ frameSeed * 9277u ^ 0x9E3779B9u);
    const float u1 = probeRand01(tid * 26699u ^ frameSeed * 31991u ^ 0x85EBCA6Bu);
    // Cosine-weighted 45-degree cone (cosTheta in [sqrt(0.5), 1.0]) around -dir0 avoids vertex fetches.
    const float cosTheta = sqrt(lerp(0.5, 1.0, u0));
    const float sinTheta = sqrt(max(1.0 - cosTheta * cosTheta, 0.0));
    const float phi = 2.0 * kPi * u1;

    float3 t;
    float3 b;
    buildOrthonormalBasis(centerDir, t, b);
    return normalize(t * (sinTheta * cos(phi)) + b * (sinTheta * sin(phi)) + centerDir * cosTheta);
}

void markChunkBit(uint chunkId)
{
    if (chunkId >= VISIBILITY_CHUNK_MAX_COUNT || chunkId >= g_probePush.chunkCount)
    {
        return;
    }
    const uint wordIdx = chunkId >> 5u;
    const uint bit = 1u << (chunkId & 31u);
    if ((g_probeRayStats[0].chunkVisMask[wordIdx] & bit) == 0u)
    {
        uint oldVal = 0u;
        InterlockedOr(g_probeRayStats[0].chunkVisMask[wordIdx], bit, oldVal);
    }
}

void markHitChunk(uint instCustomIndex, uint localGeomIndex)
{
    if ((instCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_STATIC_CHUNK) == 0u)
    {
        return;
    }
    const uint globalGeomBase =
        (instCustomIndex >> INSTANCE_CUSTOM_INDEX_STATIC_CHUNK_SHIFT) &
        INSTANCE_CUSTOM_INDEX_STATIC_CHUNK_MASK;
    const uint chunkPlus1 = g_probeGeomInstances[globalGeomBase + localGeomIndex].clusterOverride >> 16u;
    if (chunkPlus1 > 0u)
    {
        markChunkBit(chunkPlus1 - 1u);
    }
}

bool slabAxisTest(float o, float d, float mn, float mx, inout float t0, inout float t1)
{
    if (abs(d) <= 1.0e-7)
    {
        return o >= mn && o <= mx;
    }
    const float invD = 1.0 / d;
    float tNear = (mn - o) * invD;
    float tFar = (mx - o) * invD;
    if (tNear > tFar)
    {
        const float tmp = tNear;
        tNear = tFar;
        tFar = tmp;
    }
    t0 = max(t0, tNear);
    t1 = min(t1, tFar);
    return t0 <= t1;
}

bool rayIntersectsAabb(float3 origin, float3 dir, float tMax, float3 bmin, float3 bmax)
{
    float t0 = 0.0;
    float t1 = tMax;
    if (!slabAxisTest(origin.x, dir.x, bmin.x, bmax.x, t0, t1))
    {
        return false;
    }
    if (!slabAxisTest(origin.y, dir.y, bmin.y, bmax.y, t0, t1))
    {
        return false;
    }
    return slabAxisTest(origin.z, dir.z, bmin.z, bmax.z, t0, t1);
}

void markVisibleAabbsAlongRay(float3 origin, float3 dir, float tMaxSlab, uint chunkCount)
{
    for (uint c = 0u; c < chunkCount; ++c)
    {
        const ShVisibilityChunkAabb box = g_chunkAabbs[c];
        if (rayIntersectsAabb(origin, dir, tMaxSlab, box.aabbMinPad.xyz, box.aabbMaxPad.xyz))
        {
            markChunkBit(c);
        }
    }
}

bool traceProbeRay(float3 origin, float3 dir, float tMax, out float outHitT, out uint outInstCustom, out uint outLocalGeom)
{
    const uint rayMask =
        INSTANCE_MASK_WORLD_0 | INSTANCE_MASK_WORLD_1 | INSTANCE_MASK_WORLD_2 |
        INSTANCE_MASK_GLASS | INSTANCE_MASK_REFRACT;

    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = dir;
    ray.TMin = kProbeTMin;
    ray.TMax = tMax;

    RayQuery<RAY_FLAG_FORCE_OPAQUE> query;
    query.TraceRayInline(g_probeTlas, RAY_FLAG_FORCE_OPAQUE, rayMask, ray);
    while (query.Proceed())
    {
    }

    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        outHitT = query.CommittedRayT();
        outInstCustom = query.CommittedInstanceID();
        outLocalGeom = query.CommittedGeometryIndex();
        return true;
    }

    outHitT = tMax;
    outInstCustom = 0u;
    outLocalGeom = 0u;
    return false;
}

[numthreads(64, 1, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    const uint tid = dtid.x;
    const uint chunkCount = min(g_probePush.chunkCount, VISIBILITY_CHUNK_MAX_COUNT);
    if (tid >= kProbeRayCount || chunkCount == 0u)
    {
        return;
    }

    const float baseRayLen = g_probePush.rayLength > 0.0 ? g_probePush.rayLength : globalUniform.rayLength;
    const float tMax0 = max(baseRayLen, 1.0);
    const float3 origin0 = globalUniform.cameraPosition.xyz;
    const float3 dir0 = generateProbeDirection(tid, g_probePush.frameSeed);

    float tHit0 = tMax0;
    uint instCustom0 = 0u;
    uint localGeom0 = 0u;
    const bool hit0 = traceProbeRay(origin0, dir0, tMax0, tHit0, instCustom0, localGeom0);
    const float tMaxSlab0 = hit0 ? max(tHit0 - kProbeHitBackoff, 0.0) : tMax0;
    if (hit0)
    {
        markHitChunk(instCustom0, localGeom0);
    }
    markVisibleAabbsAlongRay(origin0, dir0, tMaxSlab0, chunkCount);

    if (!hit0 || tHit0 <= kProbeHitBackoff || (instCustom0 & INSTANCE_CUSTOM_INDEX_FLAG_SKY) != 0u)
    {
        return;
    }

    const float3 origin1 = origin0 + dir0 * max(tHit0 - kProbeHitBackoff, 0.0);
    const float3 dir1 = sampleBounceCone(-dir0, tid, g_probePush.frameSeed);
    const float tMax1 = max(tMax0 * 0.5, 1.0);

    float tHit1 = tMax1;
    uint instCustom1 = 0u;
    uint localGeom1 = 0u;
    const bool hit1 = traceProbeRay(origin1, dir1, tMax1, tHit1, instCustom1, localGeom1);
    const float tMaxSlab1 = hit1 ? max(tHit1 - kProbeHitBackoff, 0.0) : tMax1;
    if (hit1)
    {
        markHitChunk(instCustom1, localGeom1);
    }
    markVisibleAabbsAlongRay(origin1, dir1, tMaxSlab1, chunkCount);
}
