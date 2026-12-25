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
// Stage 1 of the compute LightVolume update: traces probe rays inline with RayQuery,
// flags sky misses/hits without sampling sky cubemaps (allowing Async Compute #1a overlap
// with Clouds + Sky), reads/claims 16-byte WRC cells, and compacts unique misses/refreshes
// into q2WrcActiveCells for DispatchIndirect shading.

#define COMPUTE_SHADER_INLINE_RT 1
#define MATERIAL_MAX_ALBEDO_LAYERS 1
#define DESC_SET_TLAS 0
#define DESC_SET_FRAMEBUFFERS 1
#define DESC_SET_GLOBAL_UNIFORM 2
#define DESC_SET_VERTEX_DATA 3
#define DESC_SET_TEXTURES 4
#define DESC_SET_RANDOM 5
#define DESC_SET_LIGHT_SOURCES 6
#define QR_LIGHT_VOLUME_HITS_WRITEABLE 1
#define QR_RADIANCE_CACHE_ACTIVE_WRITEABLE 1
#define QR_WRC_ACTIVE_CELLS_WRITEABLE 1
#define QR_WRC_INDIRECT_ARGS_WRITEABLE 1
#define DESC_SET_RAY_STATS 11
#define LIGHT_SAMPLE_METHOD (LIGHT_SAMPLE_METHOD_INDIR)
#include "RaygenCommon.hlsli"
#include "AlphaTestInline.hlsli"
#include "Q2Asvgf.hlsli"
#include "Q2LightLists.hlsli"
#include "LightVolumeGpu.hlsli"
#include "RadianceCache.hlsli"

#define Q2_LIGHT_VOLUME_MIN_RAYS 16u
#define Q2_RNG_VOLUME_BASE 800u
#define Q2_RNG_VOLUME_STRIDE 12u

bool q2SceneUsesSkyGeometry()
{
    return ((globalUniform.rayCullMaskWorld & INSTANCE_MASK_WORLD_2) != 0u) &&
           ((globalUniform.rayCullMaskWorld_Shadow & INSTANCE_MASK_WORLD_2) == 0u);
}

void queueWrcActiveCell(const uint cacheSlot, const uint hitIndex, const uint instIdAndIndex,
                        const uint geomAndPrimIndex, const float2 baryCoords, const float clampedDist,
                        const float3 hitPos, const float3 hitNormalGeom, const uint hitCluster)
{
    const uint laneCount = WaveActiveCountBits(true);
    const uint laneOffset = WavePrefixCountBits(true);
    uint waveBase = 0u;
    if (WaveIsFirstLane())
    {
        InterlockedAdd(q2WrcIndirectArgs[3], laneCount, waveBase);
    }
    const uint activeIdx = WaveReadLaneFirst(waveBase) + laneOffset;

    ShLightVolumeHit record;
    record.hitDistanceBits = asuint(clampedDist);

    if (activeIdx < Q2_WRC_MAX_ACTIVE_CELLS)
    {
        ShWrcActiveCell cell;
        cell.cacheSlot = cacheSlot;
        cell.hitIndex = hitIndex;
        q2WrcActiveCells[activeIdx] = cell;

        record.word0 = instIdAndIndex;
        record.word1 = geomAndPrimIndex;
        record.packedBaryAndFlags = q2PackLightVolumeHitBaryAndFlags(
            baryCoords, Q2_LIGHT_VOLUME_HIT_FLAG_VALID);
    }
    else
    {
        float3 staleRad = (float3)0.0;
        if (cacheSlot != 0xFFFFFFFFu)
        {
            q2RadianceCacheGet(hitPos, hitNormalGeom, hitCluster, staleRad);
        }
        record.word0 = encodeE5B9G9R9(staleRad);
        record.word1 = 0u;
        record.packedBaryAndFlags = q2PackLightVolumeHitBaryAndFlags(
            baryCoords, Q2_LIGHT_VOLUME_HIT_FLAG_VALID | Q2_LIGHT_VOLUME_HIT_FLAG_SHADED);
    }

    lightVolumeHits[hitIndex] = record;
}

[numthreads(64, 1, 1)]
void main(uint3 globalInvocationID : SV_DispatchThreadID)
{
    const uint rayCount = clamp(uint(globalUniform.lightVolumeParams.z + 0.5),
                                Q2_LIGHT_VOLUME_MIN_RAYS, Q2_LIGHT_VOLUME_MAX_RAYS);
    const uint flatIndex = globalInvocationID.x;
    const uint invocation = flatIndex / rayCount;
    const uint ray = flatIndex % rayCount;

    ShLightVolumeInvocation inv;
    if (!q2LightVolumeResolveInvocation(invocation, inv))
    {
        return;
    }

    const uint hitIndex = invocation * rayCount + ray;
    const uint seed = getRandomSeed(int2(int(inv.probeLocalIndex), int(inv.seedSalt)), globalUniform.frameId);
    const uint salt = Q2_RNG_VOLUME_BASE + ray * Q2_RNG_VOLUME_STRIDE;
    const float2 u = rnd16_2(seed, salt);
    const float3 direction = q2SampleVolumeRayDirection(ray, rayCount, u);
    const float tMin = 0.0005 * globalUniform.sceneUnitsPerHostUnit;

    const float lvTMax = q2SceneUsesSkyGeometry()
        ? min(globalUniform.rayLength, max(inv.cellSize * 32.0, 48.0))
        : min(globalUniform.rayLength, max(inv.cellSize * 24.0, 32.0));
    float hitT = lvTMax;
    const ShPayload payload = traceInlineRay(
        inv.probePosition, direction, RAY_FLAG_FORCE_OPAQUE, getIndirectIlluminationCullMask(0u),
        tMin, lvTMax, hitT);
    rayStatsAdd(RAY_STATS_CATEGORY_INDIRECT, 1);

    ShLightVolumeHit record;
    record.word0 = 0u;
    record.word1 = 0u;
    record.packedBaryAndFlags = 0u;
    record.hitDistanceBits = 0u;

    if (payload.instIdAndIndex == UINT32_MAX || payload.geomAndPrimIndex == UINT32_MAX)
    {
        if (!q2SceneUsesSkyGeometry())
        {
            record.word0 = 0u;
            record.packedBaryAndFlags = q2PackLightVolumeHitBaryAndFlags(
                (float2)0.0, Q2_LIGHT_VOLUME_HIT_FLAG_SKY);
            record.hitDistanceBits = asuint(inv.cellSize * 1.5);
        }
        lightVolumeHits[hitIndex] = record;
        return;
    }

    float3 hitPos;
    float3 hitNormalGeom;
    uint hitCluster = 0u;
    bool isSky = false;
    bool isBackface = false;
    uint hitGeomFlags = 0u;
    float hitGeomEmission = 0.0;
    getCompactHitSurfaceBasicEx(
        payload.instIdAndIndex, payload.geomAndPrimIndex, payload.baryCoords, inv.probePosition,
        hitPos, hitNormalGeom, hitCluster, isSky, isBackface, hitGeomFlags, hitGeomEmission);

    if (isBackface)
    {
        lightVolumeHits[hitIndex] = record;
        return;
    }

    const float clampedDist = min(max(hitT, 1e-3), inv.cellSize * 1.5);
    if (isSky)
    {
        record.word0 = 0u;
        record.packedBaryAndFlags = q2PackLightVolumeHitBaryAndFlags(
            (float2)0.0, Q2_LIGHT_VOLUME_HIT_FLAG_SKY);
        record.hitDistanceBits = asuint(clampedDist);
        lightVolumeHits[hitIndex] = record;
        return;
    }

    {
        int hitInstId, hitCustomIdx, hitGeomIdx, hitPrimIdx;
        unpackInstanceIdAndCustomIndex(payload.instIdAndIndex, hitInstId, hitCustomIdx);
        unpackGeometryAndPrimitiveIndex(payload.geomAndPrimIndex, hitGeomIdx, hitPrimIdx);
        rayStatsMarkHitChunk(hitInstId, hitCustomIdx, hitGeomIdx);
    }

    if (!(globalUniform.radianceCacheParams.x > 0.0) ||
        (hitGeomFlags & GEOM_INST_FLAG_EMISSION_RAY_ONLY) != 0u)
    {
        queueWrcActiveCell(
            0xFFFFFFFFu, hitIndex, payload.instIdAndIndex, payload.geomAndPrimIndex,
            payload.baryCoords, clampedDist, hitPos, hitNormalGeom, hitCluster);
        return;
    }

    uint dirtyMinFrame = 0u;
    const bool hitDirty = q2LightVolumeGetDirtyMinFrame(hitPos, inv.cellSize, dirtyMinFrame);
    const bool probeDirty = q2LightVolumeIsPointDirty(inv.probePosition, inv.cellSize);
    const bool allowRead = !hitDirty && !probeDirty && (((seed ^ (ray * 0x9e3779b9u)) & 15u) != 0u);

    uint wrcSlot = 0xFFFFFFFFu;
    uint wrcKey = 0u;
    uint wrcKey2 = 0u;
    float3 cachedRad = (float3)0.0;
    const uint status = q2RadianceCacheGetOrClaimSlot(
        hitPos, hitNormalGeom, hitCluster, allowRead, dirtyMinFrame, wrcSlot, wrcKey, wrcKey2, cachedRad);

    if (status == Q2_WRC_LOOKUP_HIT)
    {
        record.word0 = encodeE5B9G9R9(cachedRad);
        record.packedBaryAndFlags = q2PackLightVolumeHitBaryAndFlags(
            payload.baryCoords, Q2_LIGHT_VOLUME_HIT_FLAG_VALID | Q2_LIGHT_VOLUME_HIT_FLAG_SHADED);
        record.hitDistanceBits = asuint(clampedDist);
        lightVolumeHits[hitIndex] = record;
        return;
    }

    if (status == Q2_WRC_LOOKUP_DUP_CLAIMED && wrcSlot < Q2_RADIANCE_CACHE_SIZE)
    {
        record.word0 = wrcSlot;
        record.packedBaryAndFlags = q2PackLightVolumeHitBaryAndFlags(
            payload.baryCoords, Q2_LIGHT_VOLUME_HIT_FLAG_VALID | Q2_LIGHT_VOLUME_HIT_FLAG_READ_WRC_SLOT);
        record.hitDistanceBits = asuint(clampedDist);
        lightVolumeHits[hitIndex] = record;
        return;
    }

    const uint targetSlot = (status == Q2_WRC_LOOKUP_CLAIMED_NEW) ? wrcSlot : 0xFFFFFFFFu;
    queueWrcActiveCell(
        targetSlot, hitIndex, payload.instIdAndIndex, payload.geomAndPrimIndex,
        payload.baryCoords, clampedDist, hitPos, hitNormalGeom, hitCluster);
}
