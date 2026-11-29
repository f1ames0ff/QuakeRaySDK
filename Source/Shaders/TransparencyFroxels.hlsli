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
// GPU sampling helper for the transparency froxel irradiance volume. The layout and the SH math
// match Source/TransparencyFroxelVolume.h/.cpp and qray_transparency_froxel_tests. The buffer is
// bound at set 6 binding 20; the light-scattering fill pass populates it per frame.

#ifndef TRANSPARENCY_FROXELS_HLSLI_
#define TRANSPARENCY_FROXELS_HLSLI_

// The renderer scene is metric, so the froxel volume is a camera-centered 32.0 m cube shared by
// the fill compute pass and both transparency consumers (glass and particles).
#define Q2_TRANSPARENCY_FROXEL_BOX_SIZE 32.0

float3 q2TransparencyFroxelBoxSize()
{
    return (float3)Q2_TRANSPARENCY_FROXEL_BOX_SIZE;
}

// Active Z-up tier dimensions come from transparencyFroxelParams.yzw (32x32x16, 64x64x32,
// or 128x128x64); RhiRtDirectPass lazily allocates the exact active tier buffer.
uint3 q2TransparencyFroxelDim()
{
    return uint3(globalUniform.transparencyFroxelParams.y,
                 globalUniform.transparencyFroxelParams.z,
                 globalUniform.transparencyFroxelParams.w);
}

float3 q2TransparencyFroxelBoxOrigin()
{
    const float3 size = q2TransparencyFroxelBoxSize();
    const float3 cell = size / max(float3(q2TransparencyFroxelDim()), float3(1.0, 1.0, 1.0));
    const float3 snappedCam = floor(globalUniform.cameraPosition.xyz / cell + 0.5) * cell;
    return snappedCam - 0.5 * size;
}

uint q2TransparencyFroxelCount()
{
    const uint3 dim = q2TransparencyFroxelDim();
    return dim.x * dim.y * dim.z;
}

struct ShTransparencyFroxel
{
    float sh[4][3];
};

#if defined(DESC_SET_LIGHT_SOURCES)
[[vk::binding(BINDING_LIGHT_SOURCES_Q2_TRANSPARENCY_FROXELS, DESC_SET_LIGHT_SOURCES)]]
RWStructuredBuffer<ShTransparencyFroxel> transparencyFroxels;
#endif

void q2TransparencyFroxelAccumulate(const float3 direction, const float3 radiance,
                                    inout float sh[4][3])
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

void q2TransparencyFroxelNormalize(inout float sh[4][3], const uint sampleCount)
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

    const float scale = 4.0 * 3.14159265358979323846 / float(sampleCount);

    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            sh[band][channel] *= scale;
        }
    }
}

float q2TransparencyFroxelEdgeFade(const float3 position,
                                   const float3 volumeOrigin,
                                   const float3 volumeSize)
{
    const float3 halfSize = max(volumeSize * 0.5, (float3)1e-4);
    const float3 center = volumeOrigin + halfSize;
    const float3 normDist = abs(position - center) / halfSize;
    const float maxAxis = max(normDist.x, max(normDist.y, normDist.z));
    return smoothstep(1.0, 0.85, maxAxis);
}

// Trilinear froxel lookup followed by the Lambertian SH convolution, the shader twin of
// TransparencyFroxelVolume::SampleIrradiance. Corners with sentinel sh[0][0] < 0.0 are excluded
// and remaining valid corners are renormalized so wall interiors or disabled volumes never black
// out fallback ambient. A zero normal evaluates isotropic L0 irradiance.
bool q2SampleTransparencyFroxel(const float3 position, const float3 normal,
                                const float3 volumeOrigin, const float3 volumeSize,
                                out float3 outRgb)
{
    outRgb = (float3)0.0;

    if (!(globalUniform.lightVolumeParams.x > 0.5))
    {
        return false;
    }

    const uint3 dim = q2TransparencyFroxelDim();
    if (any(dim < uint3(2u, 2u, 2u)))
    {
        return false;
    }

    const float3 cell = volumeSize / float3(dim);
    const float3 index = (position - volumeOrigin) / cell - float3(0.5, 0.5, 0.5);

    if (any(index < float3(-0.5, -0.5, -0.5)) ||
        any(index > float3(dim) - float3(0.5, 0.5, 0.5)))
    {
        return false;
    }

    int3 base;
    float3 frac;

    for (uint axis = 0u; axis < 3u; axis++)
    {
        const float value = floor(index[axis]);
        base[axis] = clamp(int(value), 0, int(dim[axis]) - 2);
        frac[axis] = clamp(index[axis] - float(base[axis]), 0.0, 1.0);
    }

    float sh[4][3];

    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            sh[band][channel] = 0.0;
        }
    }

    float validWeight = 0.0;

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
                const uint probeIndex =
                    uint((base.z + int(dz)) * int(dim.y) + (base.y + int(dy))) * dim.x +
                    uint(base.x + int(dx));
                const ShTransparencyFroxel probe = transparencyFroxels[probeIndex];

                if (!isfinite(probe.sh[0][0]) || probe.sh[0][0] < 0.0)
                {
                    continue;
                }

                validWeight += w;
                for (uint band = 0u; band < 4u; band++)
                {
                    for (uint channel = 0u; channel < 3u; channel++)
                    {
                        sh[band][channel] += probe.sh[band][channel] * w;
                    }
                }
            }
        }
    }

    if (!(validWeight > 1e-6))
    {
        return false;
    }

    const float invValidWeight = 1.0 / validWeight;
    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            sh[band][channel] *= invValidWeight;
        }
    }

    const float lenSq = dot(normal, normal);
    const float3 n = (isfinite(lenSq) && lenSq > 1e-12) ? (normal * rsqrt(lenSq)) : (float3)0.0;

    for (uint channel = 0u; channel < 3u; channel++)
    {
        const float irradiance = 0.886227 * sh[0][channel] +
                                 1.023328 * (sh[1][channel] * n.x + sh[2][channel] * n.y + sh[3][channel] * n.z);
        outRgb[channel] = max(irradiance, 0.0);
    }

    return true;
}

float3 q2BlendTransparencyFroxelAmbient(const float3 worldPos,
                                        const float3 fallbackAmbient,
                                        const float ambientGain)
{
    if (globalUniform.transparencyFroxelParams.x == 0u)
    {
        return fallbackAmbient;
    }

    float3 froxel;
    const float3 origin = q2TransparencyFroxelBoxOrigin();
    const float3 size = q2TransparencyFroxelBoxSize();

    if (!q2SampleTransparencyFroxel(worldPos, (float3)0.0, origin, size, froxel))
    {
        return fallbackAmbient;
    }

    if (globalUniform.transparencyFroxelParams.x == 2u)
    {
        return fallbackAmbient + float3(0.0, 10.0, 0.0);
    }

    const float edgeFade = q2TransparencyFroxelEdgeFade(worldPos, origin, size);
    const float froxelBlend = saturate(globalUniform.transparencyFroxelBlendParams.x) * edgeFade;
    return lerp(fallbackAmbient, (froxel / 3.14159265) * ambientGain, froxelBlend);
}

#endif
