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
// GPU-side probe record, SH helpers and cascade/local lookup. The constants and lookup math
// match Source/LightVolume.h/.cpp; the CPU oracle stays the reference for the tests. The volume
// update pass refreshes one of the six cascades (plus one active local volume when present) per
// frame, and both indirect final-gather and second-bounce volume queries sample local-first.

#ifndef LIGHT_VOLUME_GPU_HLSLI_
#define LIGHT_VOLUME_GPU_HLSLI_

#include "SphericalHarmonics.hlsli"

#define Q2_LIGHT_VOLUME_CASCADES 6u
#define Q2_LIGHT_VOLUME_DIM 16u
#define Q2_LIGHT_VOLUME_PROBES_PER_CASCADE (Q2_LIGHT_VOLUME_DIM * Q2_LIGHT_VOLUME_DIM * Q2_LIGHT_VOLUME_DIM)
#define Q2_LIGHT_VOLUME_LOCAL_DIM 10u
#define Q2_LIGHT_VOLUME_PROBES_PER_LOCAL (Q2_LIGHT_VOLUME_LOCAL_DIM * Q2_LIGHT_VOLUME_LOCAL_DIM * Q2_LIGHT_VOLUME_LOCAL_DIM)
#define Q2_LIGHT_VOLUME_CASCADE_PROBE_COUNT (Q2_LIGHT_VOLUME_CASCADES * Q2_LIGHT_VOLUME_PROBES_PER_CASCADE)
#define Q2_LIGHT_VOLUME_MAX_LOCAL 8u
// The renderer scene is metric (the camera uniform is in meters, e.g. camera.x 12 for
// Quake x 480). The report's 1280 u / 640 u snap are Quake units: 1280 * 0.025 and
// 640 * 0.025. Keeping the Quake values made the probe cube 1280 m wide, so every
// cascade probe sat outside the ~50 m map and the volume saw only sky.
#define Q2_LIGHT_VOLUME_BASE_BOUNDS 32.0
#define Q2_LIGHT_VOLUME_SNAP 16.0
#define Q2_LIGHT_VOLUME_PI 3.14159265358979323846

struct ShLightVolumeProbe
{
    float sh[4][3];
};

#define Q2_LIGHT_VOLUME_MAX_RAYS 64u

// One packed visibility record per probe ray for the split update: the raygen writes it, the
// cache-shading raygen reconstructs the hit from it.
struct ShLightVolumeHit
{
    ShPayload payload;
    uint     valid;
    uint     pad0;
    uint     pad1;
    uint     pad2;
};

#if defined(DESC_SET_LIGHT_SOURCES)
[[vk::binding(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_PROBES, DESC_SET_LIGHT_SOURCES)]]
RWStructuredBuffer<ShLightVolumeProbe> lightVolumeProbes;

[[vk::binding(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_HITS, DESC_SET_LIGHT_SOURCES)]]
RWStructuredBuffer<ShLightVolumeHit> lightVolumeHits;
#endif

float3 q2LightVolumeOrigin()
{
    return floor(globalUniform.cameraPosition.xyz / Q2_LIGHT_VOLUME_SNAP + 0.5) * Q2_LIGHT_VOLUME_SNAP;
}

float q2LightVolumeBounds(const uint cascade)
{
    return Q2_LIGHT_VOLUME_BASE_BOUNDS * exp2(float(cascade));
}

// Finest cascade containing the point, or -1 outside all of them.
int q2LightVolumeFindCascade(const float3 position)
{
    const float3 origin = q2LightVolumeOrigin();

    for (uint cascade = 0u; cascade < Q2_LIGHT_VOLUME_CASCADES; cascade++)
    {
        const float half = q2LightVolumeBounds(cascade) * 0.5;
        const float3 delta = abs(position - origin);

        if (delta.x <= half && delta.y <= half && delta.z <= half)
        {
            return int(cascade);
        }
    }

    return -1;
}

void q2LightVolumeAccumulate(const float3 direction, const float3 radiance, inout float sh[4][3])
{
    const float basis[4] =
    {
        0.282095,
        0.488603 * direction.x,
        0.488603 * direction.y,
        0.488603 * direction.z,
    };

    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            sh[band][channel] += radiance[channel] * basis[band];
        }
    }
}

void q2LightVolumeNormalize(inout float sh[4][3], const uint sampleCount)
{
    if (sampleCount == 0u)
    {
        for (uint band = 0u; band < 4u; band++)
        {
            for (uint channel = 0u; channel < 3u; channel++)
            {
                sh[band][channel] = 0.0;
            }
        }

        return;
    }

    const float scale = 4.0 * Q2_LIGHT_VOLUME_PI / float(sampleCount);

    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            sh[band][channel] *= scale;
        }
    }
}

// Number of hand-placed local volumes uploaded this frame (lightVolumeParams.w).
uint q2LightVolumeLocalCount()
{
    return min(uint(globalUniform.lightVolumeParams.w + 0.5), Q2_LIGHT_VOLUME_MAX_LOCAL);
}

// Smallest containing local volume, or -1. Local volumes take precedence over the cascades,
// matching LightVolume::FindLocalVolume on the CPU.
int q2LightVolumeFindLocal(const float3 position)
{
    int best = -1;
    float bestBounds = 1e30;
    const uint count = q2LightVolumeLocalCount();

    for (uint i = 0u; i < count; i++)
    {
        const float4 volume = globalUniform.lightVolumeLocalParams[i];

        if (!(volume.w > 0.0))
        {
            continue;
        }

        const float half = volume.w * 0.5;
        const float3 delta = abs(position - volume.xyz);

        if (delta.x <= half && delta.y <= half && delta.z <= half && volume.w < bestBounds)
        {
            best = int(i);
            bestBounds = volume.w;
        }
    }

    return best;
}

bool q2InterpolateLightVolumeSh(const float3 position, out float outIntegrated[4][3])
{
    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            outIntegrated[band][channel] = 0.0;
        }
    }

    if (!(globalUniform.lightVolumeParams.x > 0.0))
    {
        return false;
    }

    uint dim;
    float bounds;
    float3 origin;
    uint baseProbe;

    const int local = q2LightVolumeFindLocal(position);

    if (local >= 0)
    {
        const float4 volume = globalUniform.lightVolumeLocalParams[uint(local)];
        dim = Q2_LIGHT_VOLUME_LOCAL_DIM;
        bounds = volume.w;
        origin = volume.xyz;
        baseProbe = Q2_LIGHT_VOLUME_CASCADE_PROBE_COUNT +
            uint(local) * Q2_LIGHT_VOLUME_PROBES_PER_LOCAL;
    }
    else
    {
        const int cascade = q2LightVolumeFindCascade(position);

        if (cascade < 0)
        {
            return false;
        }

        dim = Q2_LIGHT_VOLUME_DIM;
        bounds = q2LightVolumeBounds(uint(cascade));
        origin = q2LightVolumeOrigin();
        baseProbe = uint(cascade) * Q2_LIGHT_VOLUME_PROBES_PER_CASCADE;
    }

    const float cell = bounds / float(dim);
    const float3 index = (position - origin) / cell + float(dim) * 0.5;

    int3 base;
    float3 frac;

    for (uint axis = 0u; axis < 3u; axis++)
    {
        const float baseValue = floor(index[axis] - 0.5);
        base[axis] = clamp(int(baseValue), 0, int(dim) - 2);
        frac[axis] = clamp(index[axis] - 0.5 - float(base[axis]), 0.0, 1.0);
    }

    baseProbe += uint((base.z * int(dim) + base.y) * int(dim) + base.x);

    for (uint dz = 0u; dz < 2u; dz++)
    {
        for (uint dy = 0u; dy < 2u; dy++)
        {
            for (uint dx = 0u; dx < 2u; dx++)
            {
                const float wx = dx ? frac.x : (1.0 - frac.x);
                const float wy = dy ? frac.y : (1.0 - frac.y);
                const float wz = dz ? frac.z : (1.0 - frac.z);
                const float w = wx * wy * wz;
                const uint probeIndex = baseProbe + dx + dim * dy + dim * dim * dz;
                const ShLightVolumeProbe probe = lightVolumeProbes[probeIndex];

                for (uint band = 0u; band < 4u; band++)
                {
                    for (uint channel = 0u; channel < 3u; channel++)
                    {
                        outIntegrated[band][channel] += probe.sh[band][channel] * w;
                    }
                }
            }
        }
    }

    return true;
}

// Samples the integrated radiance SH and converts it to the screen-space SH layout used by
// SphericalHarmonics.hlsli: (L0, Ly, Lz, Lx), radiance coefficients (the volume's integral is
// divided by 4*pi). The weight comes from lightVolumeParams.y.
bool q2SampleLightVolumeSH(const float3 position, const float weight, out SH outSh)
{
    outSh = newSH();

    if (!(weight > 0.0))
    {
        return false;
    }

    float integrated[4][3];
    if (!q2InterpolateLightVolumeSh(position, integrated))
    {
        return false;
    }

    const float scale = weight / (4.0 * Q2_LIGHT_VOLUME_PI);

    // The stored order is (L0, Lx, Ly, Lz); the screen SH order is (L0, Ly, Lz, Lx).
    outSh.r = float4(integrated[0][0], integrated[2][0], integrated[3][0], integrated[1][0]) * scale;
    outSh.g = float4(integrated[0][1], integrated[2][1], integrated[3][1], integrated[1][1]) * scale;
    outSh.b = float4(integrated[0][2], integrated[2][2], integrated[3][2], integrated[1][2]) * scale;
    return true;
}

// Evaluates Ramamoorthi-Hanrahan irradiance matching LightVolume::EvaluateIrradiance on the CPU.
bool q2EvaluateLightVolumeIrradiance(const float3 position, const float3 normal, out float3 outIrradiance)
{
    outIrradiance = (float3)0.0;

    const float lenSq = dot(normal, normal);
    const float3 n = (isfinite(lenSq) && lenSq > 1e-12) ? (normal * rsqrt(lenSq)) : float3(0.0, 0.0, 1.0);

    float integrated[4][3];
    if (!q2InterpolateLightVolumeSh(position + n * 0.35, integrated))
    {
        return false;
    }

    const float basis[4] =
    {
        0.886227,
        1.023328 * n.x,
        1.023328 * n.y,
        1.023328 * n.z,
    };

    for (uint channel = 0u; channel < 3u; channel++)
    {
        float irradiance = 0.0;
        for (uint band = 0u; band < 4u; band++)
        {
            irradiance += integrated[band][channel] * basis[band];
        }
        outIrradiance[channel] = max(irradiance, 0.0);
    }

    return true;
}

float3 q2SampleVolumeRayDirection(const uint rayIndex, const uint rayCount, const float2 u)
{
    const float denom = float(max(rayCount, 1u));
    const float z = clamp(1.0 - 2.0 * (float(rayIndex) + clamp(u.x, 0.0, 0.9999)) / denom, -1.0, 1.0);
    const float r = sqrt(max(1.0 - z * z, 0.0));
    const float phi = 2.39996323 * float(rayIndex) + 6.28318530 * u.y;
    return float3(r * cos(phi), r * sin(phi), z);
}

void q2StoreLightVolumeProbeEma(const uint probeIndex, const float sh[4][3], const float blendAlpha)
{
    const ShLightVolumeProbe prev = lightVolumeProbes[probeIndex];
    const float prevSum = prev.sh[0][0] + prev.sh[0][1] + prev.sh[0][2];
    const float prevMag = abs(prev.sh[0][0]) + abs(prev.sh[0][1]) + abs(prev.sh[0][2]);
    const float alpha = (globalUniform.frameId < Q2_LIGHT_VOLUME_CASCADES ||
                         globalUniform.restirParams.z != 0u ||
                         !isfinite(prevSum) || !(prevMag > 1e-6))
        ? 1.0
        : saturate(blendAlpha);

    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            const float curVal = sh[band][channel];
            const float prevVal = isfinite(prev.sh[band][channel]) ? prev.sh[band][channel] : curVal;
            lightVolumeProbes[probeIndex].sh[band][channel] = lerp(prevVal, curVal, alpha);
        }
    }
}

#endif
