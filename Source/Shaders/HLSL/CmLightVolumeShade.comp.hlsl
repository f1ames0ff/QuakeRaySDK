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
// Stage 3 of the compute LightVolume update (DispatchIndirect): shades deduplicated active
// surface hits with inline RayQuery shadow rays, commits smoothed outgoing radiance to the 16-byte
// WRC, and writes RGB9E5 radiance into ShLightVolumeHit for octahedral integration.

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
#define QR_LIGHT_VOLUME_OCTA_WRITEABLE 1
#define QR_RADIANCE_CACHE_WRITEABLE 1
#define DESC_SET_RAY_STATS 11
#define DESC_SET_CLOUD_SHADOW 12
#define LIGHT_SAMPLE_METHOD (LIGHT_SAMPLE_METHOD_INDIR)
#include "RaygenCommon.hlsli"
#include "AlphaTestInline.hlsli"
#include "Q2Asvgf.hlsli"
#include "Q2LightLists.hlsli"
#include "LightVolumeGpu.hlsli"
#include "RadianceCache.hlsli"
#include "LightVolumeShade.hlsli"

#define Q2_LIGHT_VOLUME_MIN_RAYS 16u
#define Q2_RNG_VOLUME_BASE 800u
#define Q2_RNG_VOLUME_STRIDE 12u

[numthreads(64, 1, 1)]
void main(uint3 globalInvocationID : SV_DispatchThreadID)
{
    const uint activeCount = min(q2WrcIndirectArgs[3], Q2_WRC_MAX_ACTIVE_CELLS);
    const uint activeIdx = globalInvocationID.x;
    if (activeIdx >= activeCount)
    {
        return;
    }

    const ShWrcActiveCell cell = q2WrcActiveCells[activeIdx];
    const ShLightVolumeHit hitRecord = lightVolumeHits[cell.hitIndex];

    const uint rayCount = clamp(uint(globalUniform.lightVolumeParams.z + 0.5),
                                Q2_LIGHT_VOLUME_MIN_RAYS, Q2_LIGHT_VOLUME_MAX_RAYS);
    const uint invocation = cell.hitIndex / rayCount;
    const uint ray = cell.hitIndex % rayCount;

    ShLightVolumeInvocation inv;
    if (!q2LightVolumeResolveInvocation(invocation, inv))
    {
        return;
    }

    const uint seed = getRandomSeed(int2(int(inv.probeLocalIndex), int(inv.seedSalt)), globalUniform.frameId);
    const uint salt = Q2_RNG_VOLUME_BASE + ray * Q2_RNG_VOLUME_STRIDE;
    const float2 u = rnd16_2(seed, salt);
    const float3 direction = q2SampleVolumeRayDirection(ray, rayCount, u);

    const ShPayload payload = makePayloadFromCompactHit(
        hitRecord.word0, hitRecord.word1, q2UnpackLightVolumeHitBary(hitRecord.packedBaryAndFlags));
    const Surface hit = hitInfoToSurface_Indirect(
        getHitInfoBounce(payload, inv.probePosition, 1.0, 0.0), direction);
    const float3 reflectedDirect = volumeHitDirectReflectedRadiance(hit, seed, salt + 1u);
    const float3 reflectedRad = volumeHitMultiBounceRadiance(hit, reflectedDirect);
    const float hitDist = length(hit.position - inv.probePosition);
    const float3 rayOnlyEmis = volumeHitRayOnlyEmissionScaled(hit, hitDist, inv.cellSize);

    const float sunShadeCap = (globalUniform.directionalLightExists != 0u)
        ? globalUniform.sunBounce.z
        : 0.0;
    const float lvRadCap = max(28.0, sunShadeCap);
    float3 storedReflected = clamp(reflectedRad, (float3)0.0, (float3)lvRadCap);
    if (cell.cacheSlot < Q2_RADIANCE_CACHE_SIZE && globalUniform.radianceCacheParams.x > 0.0)
    {
        uint dummyIdx = 0u;
        uint key = 0u;
        uint key2 = 0u;
        q2RadianceCacheLookup(hit.position, hit.normalGeom, hit.cluster, dummyIdx, key, key2);
        q2RadianceCacheCommitClaimedEx(cell.cacheSlot, key, key2, reflectedRad, q2LightVolumeIsPointDirty(hit.position, 0.25));
        storedReflected = decodeE5B9G9R9(radianceCache[cell.cacheSlot].packedRadiance);
    }

    const uint packedRad = encodeE5B9G9R9(clamp(storedReflected + rayOnlyEmis, (float3)0.0, (float3)lvRadCap));

    lightVolumeHits[cell.hitIndex].word0 = packedRad;
    lightVolumeHits[cell.hitIndex].packedBaryAndFlags =
        hitRecord.packedBaryAndFlags | (Q2_LIGHT_VOLUME_HIT_FLAG_SHADED << 28u);
}
