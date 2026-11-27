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
// One-cascade-per-frame irradiance-volume update. Each invocation owns one probe of cascade
// `frameId % 6`; it traces Q2_LIGHT_VOLUME_RAYS directions, shades the hit with the sun NEE and
// emission, projects the result into SH4 and stores the integrated coefficients in the probe
// buffer. Sky misses contribute the uniform sky fallback colour (no cubemap dependency, so this
// pass needs no sets 7/8).
//
// Hit shading runs the same grid/cluster local-light NEE as the indirect raygen, so torches and
// other local lights reach the world-space field. The per-probe ray count comes from the host
// quality tier (64/32/16 -> lightVolumeParams.z); the loop and the normalization use the actual
// count.

#define MATERIAL_MAX_ALBEDO_LAYERS 0
#define DESC_SET_TLAS 0
#define DESC_SET_FRAMEBUFFERS 1
#define DESC_SET_GLOBAL_UNIFORM 2
#define DESC_SET_VERTEX_DATA 3
#define DESC_SET_TEXTURES 4
#define DESC_SET_RANDOM 5
#define DESC_SET_LIGHT_SOURCES 6
#define DESC_SET_RAY_STATS 11
#define DESC_SET_CLOUD_SHADOW 12
#define LIGHT_SAMPLE_METHOD (LIGHT_SAMPLE_METHOD_INDIR)
#include "RaygenCommon.hlsli"
#include "Q2Asvgf.hlsli"
#include "Q2LightLists.hlsli"
#include "LightVolumeGpu.hlsli"
#include "RadianceCache.hlsli"
#include "LightVolumeShade.hlsli"

#define Q2_LIGHT_VOLUME_MIN_RAYS 16u
#define Q2_LIGHT_VOLUME_MAX_RAYS 64u
#define Q2_RNG_VOLUME_BASE 800u
#define Q2_RNG_VOLUME_STRIDE 8u

// The probe rays start at arbitrary cells (including inside solids) and must see both sides of
// the single-sided Quake geometry: the primary pass's front-face cull makes every probe ray miss
// (measured: 65,536 rays, ~0 hits; with RAY_FLAG_NONE the same rays hit).
ShPayload traceVolumeRay(const float3 origin, const float3 direction)
{
    ShPayload payload;
    resetPayload(payload);

    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = 0.001 * globalUniform.sceneUnitsPerHostUnit;
    ray.TMax = globalUniform.rayLength;

    TraceRay(topLevelAS, RAY_FLAG_NONE, getIndirectIlluminationCullMask(0u),
             0, 0, SBT_INDEX_MISS_DEFAULT, ray, payload);
    return payload;
}

[shader("raygeneration")]
void main()
{
    const uint invocation = DispatchRaysIndex().x;
    ShLightVolumeInvocation inv;
    if (!q2LightVolumeResolveInvocation(invocation, inv))
    {
        return;
    }

    const uint seed = getRandomSeed(int2(int(inv.probeLocalIndex), int(inv.seedSalt)), globalUniform.frameId);

    float sh[4][3];

    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            sh[band][channel] = 0.0;
        }
    }

    ShVolumeProbeAccum accum = (ShVolumeProbeAccum)0;
    const uint rayCount = clamp(uint(globalUniform.lightVolumeParams.z + 0.5),
                                Q2_LIGHT_VOLUME_MIN_RAYS, Q2_LIGHT_VOLUME_MAX_RAYS);

    for (uint ray = 0u; ray < rayCount; ray++)
    {
        const uint salt = Q2_RNG_VOLUME_BASE + ray * Q2_RNG_VOLUME_STRIDE;
        const float2 u = rnd16_2(seed, salt);
        const float3 direction = q2SampleVolumeRayDirection(ray, rayCount, u);
        const float3 rayOrigin = inv.probePosition + direction * (0.01 * globalUniform.sceneUnitsPerHostUnit);

        const ShPayload payload = traceVolumeRay(rayOrigin, direction);
        rayStatsAdd(RAY_STATS_CATEGORY_INDIRECT, 1);
        const bool validHit = doesPayloadContainHitInfo(payload);

        if (globalUniform.radianceSplitParams.x != 0u)
        {
            ShLightVolumeHit record;
            record.payload = payload;
            record.valid = validHit ? 1u : 0u;
            record.pad0 = 0u;
            record.pad1 = 0u;
            record.pad2 = 0u;
            lightVolumeHits[invocation * Q2_LIGHT_VOLUME_MAX_RAYS + ray] = record;
        }
        else
        {
            q2VolumeShadeAndAccumulateHit(
                payload, inv, rayOrigin, direction, seed, salt + 1u, validHit, sh, accum);
        }
    }

    // The split visibility pass only fills the hit records; the shade raygen writes the probes.
    if (globalUniform.radianceSplitParams.x != 0u)
    {
        return;
    }

    q2FinalizeAndStoreVolumeProbe(inv, rayCount, sh, accum, 0.35);
}
