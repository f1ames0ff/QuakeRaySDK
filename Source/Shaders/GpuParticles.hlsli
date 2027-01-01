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

#ifndef GPU_PARTICLES_HLSLI_
#define GPU_PARTICLES_HLSLI_

#define GPU_PARTICLE_MODE_SPARK         0u
#define GPU_PARTICLE_MODE_BILLBOARD     1u
#define GPU_PARTICLE_MODE_RETRO_SQUARE  2u
#define GPU_PARTICLE_MODE_DEBRIS_3D     3u
#define GPU_PARTICLE_MODE_LIQUID        4u
#define GPU_PARTICLE_MODE_NAIL_3D       5u
#define GPU_PARTICLE_MODE_GLOW_ORB      6u
#define GPU_PARTICLE_MODE_BUBBLE        7u
#define GPU_PARTICLE_MODE_COUNT         8u

#define GPU_PARTICLE_TLAS_INSTANCE_ID   2u

#define GPU_PARTICLE_BUCKET_SPARK           0u
#define GPU_PARTICLE_BUCKET_BILLBOARD_ALPHA 1u
#define GPU_PARTICLE_BUCKET_BILLBOARD_ADD   2u
#define GPU_PARTICLE_BUCKET_RETRO_SQUARE    3u
#define GPU_PARTICLE_BUCKET_DEBRIS_3D       4u
#define GPU_PARTICLE_BUCKET_NAIL_3D         5u
#define GPU_PARTICLE_BUCKET_LIQUID          6u
#define GPU_PARTICLE_BUCKET_COUNT           7u

uint gpuParticleBucketToMode(uint bucket)
{
    if (bucket == GPU_PARTICLE_BUCKET_SPARK)
    {
        return GPU_PARTICLE_MODE_SPARK;
    }
    if (bucket <= GPU_PARTICLE_BUCKET_BILLBOARD_ADD)
    {
        return GPU_PARTICLE_MODE_BILLBOARD;
    }
    if (bucket == GPU_PARTICLE_BUCKET_RETRO_SQUARE)
    {
        return GPU_PARTICLE_MODE_RETRO_SQUARE;
    }
    if (bucket == GPU_PARTICLE_BUCKET_NAIL_3D)
    {
        return GPU_PARTICLE_MODE_NAIL_3D;
    }
    if (bucket == GPU_PARTICLE_BUCKET_LIQUID)
    {
        return GPU_PARTICLE_MODE_LIQUID;
    }
    return GPU_PARTICLE_MODE_DEBRIS_3D;
}

bool gpuParticleBucketIsAdditive(uint bucket)
{
    return bucket == GPU_PARTICLE_BUCKET_SPARK || bucket == GPU_PARTICLE_BUCKET_BILLBOARD_ADD;
}

#define GPU_PARTICLE_FLAG_COLLIDE_WORLD            (1u << 0)
#define GPU_PARTICLE_FLAG_REST_ON_FLOOR            (1u << 1)
#define GPU_PARTICLE_FLAG_VECTOR_FIELDS            (1u << 2)
#define GPU_PARTICLE_FLAG_SELF_LIT                 (1u << 3)
#define GPU_PARTICLE_FLAG_ADDITIVE                 (1u << 4)
#define GPU_PARTICLE_FLAG_RESTING                  (1u << 5)
#define GPU_PARTICLE_FLAG_RESTING_MOVABLE          (1u << 6)
#define GPU_PARTICLE_FLAG_RESTING_DYNAMIC          (1u << 7)
#define GPU_PARTICLE_FLAG_SAMPLE_SURFACE_COLOR     (1u << 8)
#define GPU_PARTICLE_FLAG_CLASSIC_DISTANCE_SCALE   (1u << 9)
#define GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA        (1u << 10)
#define GPU_PARTICLE_FLAG_EXTINGUISH_IN_LIQUID     (1u << 11)
#define GPU_PARTICLE_FLAG_POP_ON_LIQUID_EXIT       (1u << 12)
#define GPU_PARTICLE_FLAG_FLOAT_ON_SURFACE         (1u << 13)
#define GPU_PARTICLE_FLAG_NO_FLOOR_REST_IN_LIQUID  (1u << 14)
#define GPU_PARTICLE_FLAG_KILL_ON_COLLISION        (1u << 15)
#define GPU_PARTICLE_FLAG_KILL_ON_LIQUID_ENTRY     (1u << 16)
#define GPU_PARTICLE_FLAG_SHATTER_ON_COLLISION     (1u << 17)
#define GPU_PARTICLE_FLAG_SOFT_DEPTH_FADE          (1u << 18)
#define GPU_PARTICLE_FLAG_LEAVE_STAIN              (1u << 19)
#define GPU_PARTICLE_PUBLIC_FLAGS_MASK             0xFFFFFu
#define GPU_PARTICLE_STAIN_EMITTED_BIT             (1u << 31)
#define GPU_PARTICLE_SHATTER_BUBBLE_POP_BIT        (1u << 31)
#define GPU_PARTICLE_SCREEN_BLOOD_BIT              (1u << 24)
#define GPU_PARTICLE_SCREEN_ACID_BIT               (1u << 25)
#define GPU_PARTICLE_LIQUID_CLOUD_BLOOD            1u
#define GPU_PARTICLE_LIQUID_CLOUD_ACID             2u
#define GPU_PARTICLE_MAX_LIQUID_WATER_EVENTS       16u
#define GPU_PARTICLE_SCREEN_HIT_UINT_COUNT         68u

#define GPU_PARTICLE_SIM_FLAG_ENABLE_COLLISION         (1u << 0)
#define GPU_PARTICLE_SIM_FLAG_INVALIDATE_STATIC_ATTACH (1u << 1)
#define GPU_PARTICLE_SIM_FLAG_LIQUID_WAVES             (1u << 2)

#define GPU_PARTICLE_MEDIUM_SHIFT                  20u
#define GPU_PARTICLE_MEDIUM_MASK                   0xFu
#define GPU_PARTICLE_MEDIUM_AIR                    0u
#define GPU_PARTICLE_MEDIUM_WATER                  1u
#define GPU_PARTICLE_MEDIUM_SLIME                  2u
#define GPU_PARTICLE_MEDIUM_LAVA                   3u
#define GPU_PARTICLE_MEDIUM_CUSTOM                 4u
#define GPU_PARTICLE_MEDIUM_UNINITIALIZED          15u

#define GPU_VECTOR_FIELD_LUT_3D         0u
#define GPU_VECTOR_FIELD_CURL_NOISE     1u
#define GPU_VECTOR_FIELD_VORTEX         2u
#define GPU_VECTOR_FIELD_POINT_FORCE    3u
#define GPU_VECTOR_FIELD_DIRECTIONAL    4u

#define MAX_GPU_VECTOR_FIELD_VOLUMES    16u
#define MAX_GPU_MEDIUM_VOLUMES          256u
#define GPU_MEDIUM_VOL_FLAG_PASS_THROUGH_SURFACE (1u << 8)
#define VECTOR_FIELD_BRICK_RES          32.0
#define VECTOR_FIELD_INTERIOR_RES       30.0
#define VECTOR_FIELD_ATLAS_DEPTH        512.0

struct ShGpuParticle
{
    float4 posAndAge;
    float4 velAndLife;
    float4 colorStart;
    float4 colorEnd;
    float4 sizeAndStretch;
    float4 physics;
    uint4  meta;
    float4 spinData;
    float4 mediumResponse;
    float4 stainConfig;
};

struct ShParticleBurstCmd
{
    uint4  spawnRange;
    float4 originAndJitter;
    float4 dirAndCone;
    float4 speedAndSize;
    float4 lifeAndScale;
    float4 physics;
    float4 colorStart;
    float4 colorEnd;
    float4 emissionSpinClusterSeed;
    float4 mediumResponse;
    float4 spawnBoxAndPad;
    float4 stainConfig;
};

struct ShParticleShatterEvent
{
    float4 posAndSize;
    float4 normalAndPhi;
    float4 colorStart;
    float4 colorEnd;
    uint4  meta;
};

struct ShVectorFieldVolume
{
    float4 worldToLocalRow0;
    float4 worldToLocalRow1;
    float4 worldToLocalRow2;
    float4 localToWorldRotRow0;
    float4 localToWorldRotRow1;
    float4 localToWorldRotRow2;
    float4 params0;
    float4 params1;
    float4 axisAndPad;
};

struct ShMediumVolume
{
    float4 worldToLocalRow0;
    float4 worldToLocalRow1;
    float4 worldToLocalRow2;
    float4 flowAndTurb;
    float4 physParams;
    float4 decayAndMeta;
};

uint gpuParticleGetMedium(uint flags)
{
    return (flags >> GPU_PARTICLE_MEDIUM_SHIFT) & GPU_PARTICLE_MEDIUM_MASK;
}

uint gpuParticleSetMedium(uint flags, uint kind)
{
    return (flags & ~(GPU_PARTICLE_MEDIUM_MASK << GPU_PARTICLE_MEDIUM_SHIFT)) |
           ((kind & GPU_PARTICLE_MEDIUM_MASK) << GPU_PARTICLE_MEDIUM_SHIFT);
}

void gpuUnpackMediumResponse(
    const float4 resp,
    out float buoyancy,
    out float dragScale,
    out float quenchRate,
    out float hazardRate,
    out float entryRetention,
    out float turbScale)
{
    buoyancy = resp.x;
    dragScale = resp.y;
    quenchRate = resp.z;
    const uint packed = asuint(resp.w);
    hazardRate = f16tof32(packed & 0xFFFFu);
    entryRetention = float((packed >> 16u) & 0xFFu) / 255.0;
    turbScale = float((packed >> 24u) & 0xFFu) * (4.0 / 255.0);
}

uint gpuPcgHash(uint v)
{
    const uint state = v * 747796405u + 2891336453u;
    const uint word  = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float gpuRand01(inout uint rng)
{
    rng = gpuPcgHash(rng);
    return (float)(rng & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

void gpuBuildOrthoBasis(const float3 axis, out float3 tangentU, out float3 tangentV)
{
    const float3 n = safeNormalize(axis);
    const float3 refAxis = abs(n.z) < 0.99 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    tangentU = safeNormalize(cross(refAxis, n));
    tangentV = cross(n, tangentU);
}

float3 gpuSampleConeDirection(const float3 axis, float coneHalfAngle, inout uint rng)
{
    const float clampedCone = clamp(coneHalfAngle, 0.0, M_PI);
    const float cosMax      = cos(clampedCone);
    const float cosTheta    = lerp(1.0, cosMax, gpuRand01(rng));
    const float sinTheta    = sqrt(max(0.0, 1.0 - cosTheta * cosTheta));
    const float phi         = 2.0 * M_PI * gpuRand01(rng);

    float3 u, v;
    gpuBuildOrthoBasis(axis, u, v);
    const float3 n = safeNormalize(axis);
    return safeNormalize(n * cosTheta + (u * cos(phi) + v * sin(phi)) * sinTheta);
}

float gpuNoiseHash3(float3 p)
{
    p = frac(p * float3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return frac((p.x + p.y) * p.z);
}

float3 gpuNoiseVec3(float3 p)
{
    const float3 i = floor(p);
    const float3 f = frac(p);
    const float3 u = f * f * (3.0 - 2.0 * f);

    float3 accum = (float3)0.0;
    [unroll]
    for (int z = 0; z <= 1; z++)
    {
        [unroll]
        for (int y = 0; y <= 1; y++)
        {
            [unroll]
            for (int x = 0; x <= 1; x++)
            {
                const float3 corner = float3(float(x), float(y), float(z));
                const float wx = x == 0 ? (1.0 - u.x) : u.x;
                const float wy = y == 0 ? (1.0 - u.y) : u.y;
                const float wz = z == 0 ? (1.0 - u.z) : u.z;
                const float3 cell = i + corner;
                const float3 sampleV = float3(
                    gpuNoiseHash3(cell + float3(11.3, 47.1, 91.7)),
                    gpuNoiseHash3(cell + float3(73.9, 19.7, 37.3)),
                    gpuNoiseHash3(cell + float3(29.1, 83.3, 61.9))) * 2.0 - 1.0;
                accum += sampleV * (wx * wy * wz);
            }
        }
    }
    return accum;
}

float3 gpuParticleCurlNoise(float3 pos, float timeScroll)
{
    const float eps = 0.05;
    const float inv2Eps = 1.0 / (2.0 * eps);
    const float3 p = pos + float3(0.0, 0.0, timeScroll);

    const float3 px1 = gpuNoiseVec3(p + float3(eps, 0.0, 0.0));
    const float3 px0 = gpuNoiseVec3(p - float3(eps, 0.0, 0.0));
    const float3 py1 = gpuNoiseVec3(p + float3(0.0, eps, 0.0));
    const float3 py0 = gpuNoiseVec3(p - float3(0.0, eps, 0.0));
    const float3 pz1 = gpuNoiseVec3(p + float3(0.0, 0.0, eps));
    const float3 pz0 = gpuNoiseVec3(p - float3(0.0, 0.0, eps));

    const float dFz_dy = (py1.z - py0.z) * inv2Eps;
    const float dFy_dz = (pz1.y - pz0.y) * inv2Eps;
    const float dFx_dz = (pz1.x - pz0.x) * inv2Eps;
    const float dFz_dx = (px1.z - px0.z) * inv2Eps;
    const float dFy_dx = (px1.y - px0.y) * inv2Eps;
    const float dFx_dy = (py1.x - py0.x) * inv2Eps;

    return float3(dFz_dy - dFy_dz, dFx_dz - dFz_dx, dFy_dx - dFx_dy);
}

ShGpuParticle gpuMakeShatterDroplet(
    const float3 hitPos,
    const float3 hitNormal,
    const float3 worldUp,
    const float  parentSize,
    const float  basePhi,
    const uint   siblingIdx,
    const float4 colorStart,
    const float4 colorEnd,
    const uint   childModeAndFlags,
    const uint   textureIndex,
    const uint   cluster,
    const uint   seed)
{
    uint rng = seed ^ (siblingIdx * 747796405u + 2891336453u);
    (void)gpuRand01(rng);

    const float phi = basePhi + float(siblingIdx) * 2.0943951 + (gpuRand01(rng) - 0.5) * 0.45;
    const float3 nrm = dot(hitNormal, hitNormal) > 1e-6 ? safeNormalize(hitNormal) : worldUp;
    const float3 upAxis = dot(nrm, worldUp) > 0.2
        ? safeNormalize(lerp(nrm, worldUp, 0.35))
        : nrm;

    float3 tangentU, tangentV;
    gpuBuildOrthoBasis(upAxis, tangentU, tangentV);

    const float3 outDir = tangentU * cos(phi) + tangentV * sin(phi);
    const float vUp  = lerp(0.72, 0.94, gpuRand01(rng));
    const float vOut = lerp(0.34, 0.58, gpuRand01(rng));

    const float childSize = max(parentSize * 0.42, 0.004);
    const float sizeEnd   = childSize * 0.55;
    const float life      = lerp(0.15, 0.21, gpuRand01(rng));
    const float3 spawnPos = hitPos + upAxis * max(childSize * 0.65, 0.015) + outDir * (childSize * 0.35);

    ShGpuParticle p;
    p.posAndAge      = float4(spawnPos, 0.0);
    p.velAndLife     = float4(upAxis * vUp + outDir * vOut, life);
    p.colorStart     = colorStart;
    p.colorEnd       = colorEnd;
    p.sizeAndStretch = float4(childSize, sizeEnd, 0.006, 0.0);
    p.physics        = float4(1.0, 0.6, 0.0, 1.0);
    p.meta           = uint4(childModeAndFlags, textureIndex, cluster, gpuPcgHash(rng));
    p.spinData       = float4(phi, 0.0, 0.0, 0.0);
    p.mediumResponse = float4(0.0, 1.0, 0.0, 0.0);
    p.stainConfig    = (float4)0.0;
    return p;
}

uint gpuParticleSelectBucket(uint mode, uint flags)
{
    if (mode == GPU_PARTICLE_MODE_SPARK)
    {
        return GPU_PARTICLE_BUCKET_SPARK;
    }
    if (mode == GPU_PARTICLE_MODE_BILLBOARD ||
        mode == GPU_PARTICLE_MODE_GLOW_ORB ||
        mode == GPU_PARTICLE_MODE_BUBBLE)
    {
        return (flags & GPU_PARTICLE_FLAG_ADDITIVE) != 0u
            ? GPU_PARTICLE_BUCKET_BILLBOARD_ADD
            : GPU_PARTICLE_BUCKET_BILLBOARD_ALPHA;
    }
    if (mode == GPU_PARTICLE_MODE_RETRO_SQUARE)
    {
        return GPU_PARTICLE_BUCKET_RETRO_SQUARE;
    }
    if (mode == GPU_PARTICLE_MODE_NAIL_3D)
    {
        return GPU_PARTICLE_BUCKET_NAIL_3D;
    }
    if (mode == GPU_PARTICLE_MODE_LIQUID)
    {
        return GPU_PARTICLE_BUCKET_LIQUID;
    }
    return GPU_PARTICLE_BUCKET_DEBRIS_3D;
}

struct ShParticleAabb
{
    float minX;
    float minY;
    float minZ;
    float maxX;
    float maxY;
    float maxZ;
};

ShParticleAabb gpuMakeInactiveParticleAabb()
{
    const float qnan = asfloat(0x7FC00000u);
    ShParticleAabb aabb;
    aabb.minX = qnan;
    aabb.minY = qnan;
    aabb.minZ = qnan;
    aabb.maxX = qnan;
    aabb.maxY = qnan;
    aabb.maxZ = qnan;
    return aabb;
}

ShParticleAabb gpuComputeParticleAabb(const ShGpuParticle p, const float3 camPos, const float3 worldUp)
{
    if (p.velAndLife.w <= 0.0 || p.posAndAge.w >= p.velAndLife.w ||
        !all(isfinite(p.posAndAge.xyz)) || !all(isfinite(p.velAndLife.xyz)))
    {
        return gpuMakeInactiveParticleAabb();
    }

    const uint mode = min(p.meta.x & 0xFFu, GPU_PARTICLE_MODE_COUNT - 1u);
    const uint flags = p.meta.x >> 8u;
    const bool isResting = (flags & GPU_PARTICLE_FLAG_RESTING) != 0u;
    const uint curMedium = gpuParticleGetMedium(flags);
    const bool isInLiquid =
        (curMedium != GPU_PARTICLE_MEDIUM_AIR) && (curMedium != GPU_PARTICLE_MEDIUM_UNINITIALIZED);
    const bool isFloatingInLiquid = ((flags & GPU_PARTICLE_FLAG_FLOAT_ON_SURFACE) != 0u) && isInLiquid;
    const bool stainedOnce = (asuint(p.stainConfig.z) & GPU_PARTICLE_STAIN_EMITTED_BIT) != 0u;
    const bool settledStain =
        mode == GPU_PARTICLE_MODE_RETRO_SQUARE &&
        (flags & GPU_PARTICLE_FLAG_LEAVE_STAIN) != 0u &&
        (isResting || stainedOnce);

    const float lifeFrac = saturate(p.posAndAge.w / max(p.velAndLife.w, 1e-4));
    const float endFade = isFloatingInLiquid
        ? smoothstep(1.0, 0.15, lifeFrac)
        : (settledStain ? smoothstep(1.0, 0.35, lifeFrac) : smoothstep(1.0, 0.78, lifeFrac));
    const float colA = lerp(p.colorStart.a, p.colorEnd.a, lifeFrac) * endFade;
    if (colA <= 1e-4 || !isfinite(colA))
    {
        return gpuMakeInactiveParticleAabb();
    }

    const float sizeFade = settledStain ? lerp(1.0, 0.35, smoothstep(0.45, 1.0, lifeFrac)) : 1.0;
    const float curSize = max(lerp(p.sizeAndStretch.x, p.sizeAndStretch.y, lifeFrac) * sizeFade, 1e-4);
    if (!isfinite(curSize))
    {
        return gpuMakeInactiveParticleAabb();
    }

    float3 center = p.posAndAge.xyz;
    float3 extent = (float3)0.01;
    const float3 upDir = dot(worldUp, worldUp) > 0.25 ? safeNormalize(worldUp) : float3(0.0, 0.0, 1.0);
    const float camDist = all(isfinite(camPos)) ? max(length(center - camPos), 0.1) : 1.0;

    if (mode == GPU_PARTICLE_MODE_SPARK)
    {
        const float3 vel = isResting ? (float3)0.0 : p.velAndLife.xyz;
        const float baseRadius = 0.5 * curSize;
        const float halfThick = max(baseRadius, min(camDist / 720.0, 0.05));
        const float halfLen = max(halfThick, baseRadius + 0.5 * length(vel) * max(p.sizeAndStretch.z, 0.0));
        const float velLen = length(vel);
        const float3 axis = velLen > 1e-3 ? (vel / velLen) : float3(1.0, 0.0, 0.0);
        extent = abs(axis) * halfLen + (float3)(halfThick * 1.25);
    }
    else if (mode == GPU_PARTICLE_MODE_DEBRIS_3D)
    {
        extent = (float3)max(0.88 * curSize, 0.005);
    }
    else if (mode == GPU_PARTICLE_MODE_NAIL_3D)
    {
        extent = (float3)max(0.58 * curSize, 0.005);
    }
    else if (mode == GPU_PARTICLE_MODE_RETRO_SQUARE)
    {
        float renderSize = curSize;
        if ((flags & GPU_PARTICLE_FLAG_CLASSIC_DISTANCE_SCALE) != 0u)
        {
            const float distScale = (camDist < 0.5) ? 1.08 : (1.0 + camDist * 0.16);
            renderSize = curSize * distScale;
            if (isResting && renderSize > curSize)
            {
                center += upDir * (0.5 * (renderSize - curSize));
            }
        }
        extent = (float3)max(0.75 * renderSize, 0.005) + abs(upDir) * 0.025;
    }
    else if (mode == GPU_PARTICLE_MODE_LIQUID)
    {
        const float3 vel = isResting ? (float3)0.0 : p.velAndLife.xyz;
        const float r = max(1.5 * curSize + 0.25 * length(vel) * max(p.sizeAndStretch.z, 0.0), 0.01);
        extent = (float3)r + abs(upDir) * 0.025;
    }
    else
    {
        extent = (float3)max(0.75 * curSize, 0.005);
    }

    const float3 bMin = center - extent;
    const float3 bMax = center + extent;
    if (!all(isfinite(bMin)) || !all(isfinite(bMax)))
    {
        return gpuMakeInactiveParticleAabb();
    }

    ShParticleAabb aabb;
    aabb.minX = bMin.x;
    aabb.minY = bMin.y;
    aabb.minZ = bMin.z;
    aabb.maxX = bMax.x;
    aabb.maxY = bMax.y;
    aabb.maxZ = bMax.z;
    return aabb;
}

#endif
