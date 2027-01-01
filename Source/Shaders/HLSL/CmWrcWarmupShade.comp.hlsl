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
// Same-frame DispatchIndirect shading pass for camera-visible World Radiance Cache
// misses queued by CmFinalGather.

#define COMPUTE_SHADER_INLINE_RT 1
#define MATERIAL_MAX_ALBEDO_LAYERS 1
#define DESC_SET_TLAS 0
#define DESC_SET_FRAMEBUFFERS 1
#define DESC_SET_GLOBAL_UNIFORM 2
#define DESC_SET_VERTEX_DATA 3
#define DESC_SET_TEXTURES 4
#define DESC_SET_RANDOM 5
#define DESC_SET_LIGHT_SOURCES 6
#define QR_RADIANCE_CACHE_WRITEABLE 1
#define DESC_SET_WRC_WARMUP 9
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

[[vk::binding(0, DESC_SET_WRC_WARMUP)]] StructuredBuffer<ShWrcWarmupCell> g_wrcWarmupCells;
[[vk::binding(1, DESC_SET_WRC_WARMUP)]] StructuredBuffer<uint> g_wrcWarmupArgs;

[numthreads(64, 1, 1)]
void main(uint3 globalInvocationID : SV_DispatchThreadID)
{
    const uint activeCount = min(g_wrcWarmupArgs[3], Q2_WRC_MAX_WARMUP_CELLS);
    const uint activeIdx = globalInvocationID.x;
    if (activeIdx >= activeCount || !(globalUniform.radianceCacheParams.x > 0.0))
    {
        return;
    }

    const ShWrcWarmupCell cell = g_wrcWarmupCells[activeIdx];
    if (cell.cacheSlot >= Q2_RADIANCE_CACHE_SIZE)
    {
        return;
    }

    const ShPayload payload = makePayloadFromCompactHit(
        cell.word0, cell.word1, q2UnpackWrcWarmupBary(cell.packedBary));
    const float3 rayDir = safeNormalize(decodeNormal(cell.packedDir));
    const Surface hit = hitInfoToSurface_Indirect(
        getHitInfoBounce(payload, cell.rayOrigin, 1.0, 0.0), rayDir);

    const uint seed = getRandomSeed(
        int2(int(cell.cacheSlot & 0xFFFFu), int(cell.cacheSlot >> 16u)), globalUniform.frameId);
    const float3 directRadiance = 0.5 * (
        volumeHitDirectReflectedRadiance(hit, seed, 900u) +
        volumeHitDirectReflectedRadiance(hit, seed, 917u));
    const float3 radiance = volumeHitMultiBounceRadiance(hit, directRadiance);
    const float3 cleanRad = max(radiance, (float3)0.0);
    const float baseWrcCap = (globalUniform.antiFireflyEnabled != 0u) ? 12.0 : 24.0;
    const float wrcCap = max(baseWrcCap, globalUniform.sunBounce.z);
    const float cleanLum = getLuminance(cleanRad);
    float3 clampedRad = cleanRad;
    if (cleanLum > wrcCap && cleanLum > 1e-6)
    {
        const float excess = cleanLum - wrcCap;
        const float softLum = wrcCap + (excess * wrcCap) / (excess + wrcCap * 2.0);
        clampedRad *= (softLum / cleanLum);
    }

    uint dummyIdx = 0u;
    uint key = 0u;
    uint key2 = 0u;
    q2RadianceCacheLookup(hit.position, hit.normalGeom, hit.cluster, dummyIdx, key, key2);
    q2RadianceCacheCommitClaimedEx(cell.cacheSlot, key, key2, clampedRad, q2LightVolumeIsPointDirty(hit.position, 0.25));
}
