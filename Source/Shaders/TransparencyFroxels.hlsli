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

// Single-count contract shared by every froxel consumer: the froxel SH already holds the direct
// (sun + top grid lights, shadowed) AND the indirect (Light Volume) radiance at the cell, so a
// consumer replaces its own direct + indirect lighting with it exactly once:
//     lit = lerp(fallbackDirect + fallbackIndirect, froxelLight, q2TransparencyFroxelBlendWeight(fade))
// (GlassPaint.hlsli, RsGpuFluidResolve.frag.hlsl). Adding a froxel term on top of a fallback term
// that was not scaled by (1 - weight) counts the froxel's direct light twice.
float q2TransparencyFroxelBlendWeight(const float edgeFade)
{
    return saturate(globalUniform.transparencyFroxelBlendParams.x) * saturate(edgeFade);
}

// Phase-weighted in-scattered radiance of a participating medium lit by the froxel field.
// The SH coefficients are sh_lm = integral L(w) Y_lm(w) dw with w pointing towards the light
// (q2TransparencyFroxelAccumulate). For a normalized Henyey-Greenstein lobe p_g(dot(w, lobeDir))
// the Funk-Hecke theorem gives the zonal factors g^l, so with L truncated to L1:
//     integral L(w) p_g dw = Y00 * sh0 + g * Y1 * dot(sh1, lobeDir)
//                          = 0.282095 * sh0 + g * 0.488603 * dot(sh1, lobeDir).
// For a Dirac point light this evaluates (E / 4PI) * (1 + 3 g cosTheta), which rings negative
// whenever |g| > 1/3; windowing |g| to 0.25 keeps the L1 lobe strictly positive ([0.25, 1.75])
// while staying energy-conserving. For g = 0 this is 0.282095 * sh0 = (0.886227 * sh0) / PI,
// i.e. exactly the isotropic irradiance q2SampleTransparencyFroxel(pos, normal = 0) divided by PI:
// E(0) / PI is the radiance an isotropic medium scatters (fluence / 4PI), the same /PI glass
// applies to E(n) for Lambert.
float3 q2TransparencyFroxelInScatter(const float sh[4][3], const float3 lobeDir, const float g)
{
    const float lenSq = dot(lobeDir, lobeDir);
    const float3 d = (isfinite(lenSq) && lenSq > 1e-12) ? (lobeDir * rsqrt(lenSq)) : (float3)0.0;
    const float g1 = clamp(g, -0.25, 0.25) * 0.488603;

    float3 outRgb;
    for (uint channel = 0u; channel < 3u; channel++)
    {
        const float value = 0.282095 * sh[0][channel] +
                            g1 * (sh[1][channel] * d.x + sh[2][channel] * d.y + sh[3][channel] * d.z);
        outRgb[channel] = max(value, 0.0);
    }
    return outRgb;
}

// Lambert irradiance of an L1 SH field around a unit normal (zero normal: isotropic L0 only).
float3 q2TransparencyFroxelIrradiance(const float sh[4][3], const float3 normal)
{
    const float lenSq = dot(normal, normal);
    const float3 n = (isfinite(lenSq) && lenSq > 1e-12) ? (normal * rsqrt(lenSq)) : (float3)0.0;

    float3 outRgb;
    for (uint channel = 0u; channel < 3u; channel++)
    {
        const float irradiance = 0.886227 * sh[0][channel] +
                                 1.023328 * (sh[1][channel] * n.x + sh[2][channel] * n.y + sh[3][channel] * n.z);
        outRgb[channel] = max(irradiance, 0.0);
    }
    return outRgb;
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

    const float invValidWeight = 1.0 / max(validWeight, 0.35);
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

// Fast L0-only trilinear froxel lookup for isotropic fog in-scatter (reads 3 floats per corner
// instead of all 12 L0+L1 SH coefficients), preserving the invalid-probe renormalization contract.
bool q2SampleTransparencyFroxelL0FromUvw(const float3 uvw,
                                         out float3 outSh0, out float outEdgeFade)
{
    outSh0 = (float3)0.0;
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

    if (any(!isfinite(uvw)) || any(uvw < 0.0) || any(uvw > 1.0))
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
    const uint strideZ = dim.y * dim.x;
    const uint baseIdx = uint(base.z) * strideZ + uint(base.y) * dim.x + uint(base.x);

    for (uint dz = 0u; dz < 2u; dz++)
    {
        const float wz = dz ? frac.z : (1.0 - frac.z);
        for (uint dy = 0u; dy < 2u; dy++)
        {
            const float wyz = wz * (dy ? frac.y : (1.0 - frac.y));
            const uint rowIdx = baseIdx + dz * strideZ + dy * dim.x;
            for (uint dx = 0u; dx < 2u; dx++)
            {
                const float w = wyz * (dx ? frac.x : (1.0 - frac.x));
                const uint probeIndex = rowIdx + dx;
                const float3 sh0 = float3(transparencyFroxels[probeIndex].sh[0][0],
                                          transparencyFroxels[probeIndex].sh[0][1],
                                          transparencyFroxels[probeIndex].sh[0][2]);

                if (!isfinite(sh0.x) || sh0.x < 0.0)
                {
                    continue;
                }

                validWeight += w;
                outSh0 += sh0 * w;
            }
        }
    }

    if (!(validWeight > 1e-6))
    {
        return false;
    }

    outSh0 *= (1.0 / max(validWeight, 0.35));
    outEdgeFade = q2TransparencyFroxelEdgeFade(uvw);
    return true;
}

bool q2SampleTransparencyFroxelL0(const float3 position,
                                  out float3 outSh0, out float outEdgeFade)
{
    outSh0 = (float3)0.0;
    outEdgeFade = 0.0;

    float3 uvw;
    if (!q2TransparencyFroxelWorldToUvw(position, uvw))
    {
        return false;
    }

    return q2SampleTransparencyFroxelL0FromUvw(uvw, outSh0, outEdgeFade);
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

    outRgb = q2TransparencyFroxelIrradiance(sh, normal);
    return true;
}

bool q2SampleTransparencyFroxel(const float3 position, const float3 normal, out float3 outRgb)
{
    float edgeFade;
    return q2SampleTransparencyFroxel(position, normal, outRgb, edgeFade);
}

#endif
