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
// GPU sampling helper for the unified frustum transparency froxel irradiance volume
// (Wronski 2014 / Sousa 2025). Dimensions: 64x36x32 low, 96x54x48 medium, 128x72x64 high,
// matching Source/TransparencyFroxelVolume.h/.cpp and qray_transparency_froxel_tests.

#ifndef TRANSPARENCY_FROXELS_HLSLI_
#define TRANSPARENCY_FROXELS_HLSLI_

#define Q2_TRANSPARENCY_FROXEL_MAX_FAR 64.0

float q2TransparencyFroxelNear()
{
    return max(globalUniform.volumeCameraNear, 0.05);
}

float q2TransparencyFroxelFar()
{
    const float n = q2TransparencyFroxelNear();
    const float f = (isfinite(globalUniform.volumeCameraFar) && globalUniform.volumeCameraFar > n + 0.1)
        ? globalUniform.volumeCameraFar
        : Q2_TRANSPARENCY_FROXEL_MAX_FAR;
    return max(f, n + 0.1);
}

// Active frustum tier dimensions come from transparencyFroxelParams.yzw (64x36x32, 96x54x48,
// or 128x72x64); RhiRtDirectPass lazily allocates the exact active tier buffer.
uint3 q2TransparencyFroxelDim()
{
    return uint3(globalUniform.transparencyFroxelParams.y,
                 globalUniform.transparencyFroxelParams.z,
                 globalUniform.transparencyFroxelParams.w);
}

uint q2TransparencyFroxelCount()
{
    const uint3 dim = q2TransparencyFroxelDim();
    return dim.x * dim.y * dim.z;
}

float q2TransparencyFroxelSliceToDistance(const float slice01)
{
    const float n = q2TransparencyFroxelNear();
    const float f = q2TransparencyFroxelFar();
    return n * pow(f / n, saturate(slice01));
}

float3 q2TransparencyFroxelRayDir(const float2 uv)
{
    const float2 ndc = uv * 2.0 - 1.0;
    float4 farPt = mul(globalUniform.volumeViewProjInv, float4(ndc, 1.0, 1.0));
    farPt.xyz *= abs(farPt.w) > 1e-6 ? (1.0 / farPt.w) : 1.0;
    return safeNormalize(farPt.xyz - globalUniform.cameraPosition.xyz);
}

float3 q2TransparencyFroxelCellWorldPos(const uint3 cell, const uint3 dim)
{
    const float2 uv = (float2(cell.xy) + 0.5) / max(float2(dim.xy), float2(1.0, 1.0));
    const float slice01 = (float(cell.z) + 0.5) / max(float(dim.z), 1.0);
    const float dist = q2TransparencyFroxelSliceToDistance(slice01);
    return globalUniform.cameraPosition.xyz + q2TransparencyFroxelRayDir(uv) * dist;
}

bool q2TransparencyFroxelWorldToUvw(const float3 position, out float3 outUvw)
{
    outUvw = (float3)0.0;
    const float4 clip = mul(globalUniform.volumeViewProj, float4(position, 1.0));
    if (!(clip.w > 1e-5))
    {
        return false;
    }

    const float2 uv = clip.xy * (0.5 / clip.w) + 0.5;
    if (any(uv < 0.0) || any(uv > 1.0))
    {
        return false;
    }

    const float nearD = q2TransparencyFroxelNear();
    const float farD = q2TransparencyFroxelFar();
    const float dist = length(position - globalUniform.cameraPosition.xyz);
    if (!(dist >= nearD && dist <= farD))
    {
        return false;
    }

    const float denom = log(max(farD / nearD, 1.0001));
    const float w = log(dist / nearD) / denom;
    if (!isfinite(w) || w < 0.0 || w > 1.0)
    {
        return false;
    }

    outUvw = float3(uv, w);
    return true;
}

struct ShTransparencyFroxel
{
    float sh[4][3];
};

#if defined(DESC_SET_LIGHT_SOURCES)
[[vk::binding(BINDING_LIGHT_SOURCES_Q2_TRANSPARENCY_FROXELS, DESC_SET_LIGHT_SOURCES)]]
#if defined(TRANSPARENCY_FROXELS_WRITEABLE)
RWStructuredBuffer<ShTransparencyFroxel> transparencyFroxels;
#else
StructuredBuffer<ShTransparencyFroxel> transparencyFroxels;
#endif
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

float q2TransparencyFroxelEdgeFade(const float3 uvw)
{
    const float edgeXY = max(abs(uvw.x * 2.0 - 1.0), abs(uvw.y * 2.0 - 1.0));
    const float edgeZ = smoothstep(1.0, 0.85, uvw.z);
    return smoothstep(1.0, 0.88, edgeXY) * edgeZ;
}

// Trilinear frustum froxel lookup followed by Lambertian SH4 convolution. Corners with sentinel
// sh[0][0] < 0.0 are excluded and remaining valid corners are renormalized so wall interiors or
// disabled volumes never black out fallback ambient. A zero normal evaluates isotropic L0 irradiance.
bool q2SampleTransparencyFroxelSh(const float3 position,
                                  out float outSh[4][3], out float outEdgeFade)
{
    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            outSh[band][channel] = 0.0;
        }
    }
    outEdgeFade = 0.0;

    if (!(globalUniform.lightVolumeParams.x > 0.5))
    {
        return false;
    }

    const uint3 dim = q2TransparencyFroxelDim();
    if (any(dim < uint3(2u, 2u, 2u)))
    {
        return false;
    }

    float3 uvw;
    if (!q2TransparencyFroxelWorldToUvw(position, uvw))
    {
        return false;
    }

    const float3 index = uvw * float3(dim) - float3(0.5, 0.5, 0.5);
    int3 base;
    float3 frac;

    for (uint axis = 0u; axis < 3u; axis++)
    {
        const float value = floor(index[axis]);
        base[axis] = clamp(int(value), 0, int(dim[axis]) - 2);
        frac[axis] = clamp(index[axis] - float(base[axis]), 0.0, 1.0);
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
                        outSh[band][channel] += probe.sh[band][channel] * w;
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
            outSh[band][channel] *= invValidWeight;
        }
    }

    outEdgeFade = q2TransparencyFroxelEdgeFade(uvw);
    return true;
}

bool q2SampleTransparencyFroxel(const float3 position, const float3 normal,
                                out float3 outRgb, out float outEdgeFade)
{
    outRgb = (float3)0.0;
    outEdgeFade = 0.0;

    float sh[4][3];
    if (!q2SampleTransparencyFroxelSh(position, sh, outEdgeFade))
    {
        return false;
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

bool q2SampleTransparencyFroxel(const float3 position, const float3 normal, out float3 outRgb)
{
    float edgeFade;
    return q2SampleTransparencyFroxel(position, normal, outRgb, edgeFade);
}

float3 q2BlendTransparencyFroxelAmbient(const float3 worldPos,
                                        const float3 normal,
                                        const float3 fallbackAmbient,
                                        const float ambientGain)
{
    if (globalUniform.transparencyFroxelParams.x == 0u)
    {
        return fallbackAmbient;
    }

    float3 froxel;
    float  edgeFade;
    if (!q2SampleTransparencyFroxel(worldPos, normal, froxel, edgeFade))
    {
        return fallbackAmbient;
    }

    if (globalUniform.transparencyFroxelParams.x == 2u)
    {
        return fallbackAmbient + float3(0.0, 10.0, 0.0);
    }

    const float froxelBlend = saturate(globalUniform.transparencyFroxelBlendParams.x) * edgeFade;
    return lerp(fallbackAmbient, (froxel / 3.14159265) * (0.5 * ambientGain), froxelBlend);
}

float3 q2BlendTransparencyFroxelAmbient(const float3 worldPos,
                                        const float3 fallbackAmbient,
                                        const float ambientGain)
{
    return q2BlendTransparencyFroxelAmbient(worldPos, (float3)0.0, fallbackAmbient, ambientGain);
}

#endif
