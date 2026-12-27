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
// Shared constants and octahedral LightVolume irradiance refit helpers for Wave 3
// Indirect Specular (Hi-Z SSR -> Smoothness-Gated RT -> LightVolume fallback).

#ifndef INDIRECT_SPECULAR_COMMON_HLSLI_
#define INDIRECT_SPECULAR_COMMON_HLSLI_

#define Q2_HIZ_MAX_MIPS 7u
#define Q2_SPEC_SSR_ROUGHNESS_MAX 0.72
#define Q2_SPEC_RT_ROUGHNESS_MAX 0.45
#define Q2_SPEC_STOCHASTIC_RT_ROUGHNESS 0.24

float3 q2NormalizeSdrIndirectRadiance(const float3 rad)
{
    const float3 clean = max(rad, (float3)0.0);
    if (!isSdrLightingMode())
    {
        return clean;
    }
    // LightVolume and WRC store raw SDR-gained bounce radiance (kSdrLightGain = 22x, up to 28.0),
    // while screenRadianceHistory (SSR / Tier-1 cache) is bounded into [0, 1] by
    // sdrBoundSurfaceRadiance(..., 1.0). Match the post-bound SDR radiance domain so probe
    // fallback and off-screen RT hits match SSR without rough-wall white pop.
    const float sdrProbeScale = min(
        globalUniform.sdrLightingParams.z / max(globalUniform.sdrLightingParams.x, 1.0),
        0.40);
    return sdrBoundSurfaceRadiance(clean * sdrProbeScale, 1.0);
}

float3 q2EvalRefitLightVolumeSpecular(
    const float3 surfPos,
    const float3 reflDir,
    const float3 surfNormal,
    const float3 surfGeoNormal,
    const float3 toViewerDir,
    const float3 giDiffuse,
    const float roughness,
    const uint cluster)
{
    float3 lvReflIrr = (float3)0.0;
    float3 lvNormIrr = (float3)0.0;
    q2SampleLightVolumeOctahedralGeo(surfPos, reflDir, surfGeoNormal, toViewerDir, lvReflIrr);
    q2SampleLightVolumeOctahedralGeo(surfPos, surfNormal, surfGeoNormal, toViewerDir, lvNormIrr);

    float3 fallbackRad = max(lvReflIrr * (1.0 / M_PI), (float3)0.0);
    const float giLum = getLuminance(max(giDiffuse, (float3)0.0));
    const float baseLuma = getLuminance(max(lvNormIrr * (1.0 / M_PI), (float3)0.0));
    if (baseLuma > 1e-3)
    {
        const float ratio = giLum / baseLuma;
        const float rawRatio = clamp(ratio, 0.55, 1.35);
        const float darkLeakGate = smoothstep(0.0, 0.16, ratio);
        fallbackRad *= lerp(1.0, rawRatio, 0.50) * darkLeakGate;
    }
    else
    {
        fallbackRad = max(fallbackRad, max(giDiffuse, (float3)0.0) * 0.85);
    }

#ifdef DESC_SET_CUBEMAPS
    if (globalUniform.lightVolumeParams.x <= 0.0 && cluster > 0u && q2ClusterSeesSky(cluster))
    {
        const float skyLod = saturate(roughness) * (SKY_MIP_COUNT - 1.0);
        fallbackRad += max(getSkyAmbientMultiplied(reflDir, skyLod), (float3)0.0);
    }
#endif
    return q2NormalizeSdrIndirectRadiance(fallbackRad);
}

#endif // INDIRECT_SPECULAR_COMMON_HLSLI_
