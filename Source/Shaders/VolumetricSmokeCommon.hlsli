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

#ifndef VOLUMETRIC_SMOKE_COMMON_HLSLI_
#define VOLUMETRIC_SMOKE_COMMON_HLSLI_

#define MAX_VOLUMETRIC_SMOKE_PUFFS      2048u
#define SMOKE_FROXEL_CLUSTER_MAX_PUFFS  256u
#define SMOKE_NOISE_3D_SIZE             128u
#define SMOKE_TLAS_INSTANCE_ID             1u
#define SMOKE_VOL_PI                       3.1415926535
#define SMOKE_PUFF_FLAG_LIQUID_CLOUD       1u
#define VOL_SMOKE_LIQUID_CLOUD_SCATTER_SCALE 0.38

struct ShVolumetricSmokePuff
{
    float4 centerRadius;       // xyz = world meters, w = puff radius (m)
    float4 ageSeedAlphaDens;   // x = age01, y = seed, z = alpha, w = density
    float4 noiseParams;        // x = shapeScale, y = mediumScale, z = detailScale, w = windSpeed
    float4 lookParams;         // x = displace, y = breakup, z = edgePower, w = edgeGain
    uint   packedColor;        // RGBA8 tint
    uint   cluster;            // 1-shifted PVS cluster
    uint   textureIndex;       // host material albedo texture index
    uint   flags;              // reserved
};

struct ShVolumetricSmokeLit
{
    float4 sunAndSky;              // rgb = direct sun irradiance * shadow, w = upward sky vis
    float4 localDirAndDist[3];     // [0..2]: xyz = unit dir to light, w = effective radius
    float4 localColorAndParam[3];  // [0..2]: rgb = attenuated light * shadow, w = packed toSun.xyz
    float4 ambientIrradiance;      // rgb = indirect lift (Light Volume when froxels are on, else
                                   //       hemisphere ambient + bounce), w = froxel blend weight
                                   //       of the rgb (0 = legacy ambient, 1 = Light Volume)
};

struct VolumetricSmokeParams_BT
{
    uint  puffCount;
    uint  halfWidth;
    uint  halfHeight;
    uint  fullWidth;

    uint  fullHeight;
    uint  tileCountX;
    uint  tileCountY;
    uint  frameIndex;

    float time;
    float windDirX;
    float windDirY;
    float windDirZ;

    float scatterAlbedo;
    float extinctionScale;
    float anisotropyG;
    float multiScatterAtten;

    float cameraPosX;
    float cameraPosY;
    float cameraPosZ;
    float pad0;
};

float3 smokeUnpackColor(const uint packed)
{
    return float3(
        float((packed >> 0u) & 0xFFu),
        float((packed >> 8u) & 0xFFu),
        float((packed >> 16u) & 0xFFu)) * (1.0 / 255.0);
}

float3 smokeCompressSourceRadianceChroma(const float3 srcRad, const float3 smokeTint, const bool preserveChroma)
{
    const float peak = max(srcRad.r, max(srcRad.g, srcRad.b));
    if (peak <= 1e-6)
    {
        return (float3)0.0;
    }

    const float lum = dot(srcRad, float3(0.2126, 0.7152, 0.0722));
    const float satCompress = 1.0 / (1.0 + peak * 0.25);
    const float3 balanced = preserveChroma
        ? srcRad
        : lerp((float3)lum, srcRad, lerp(0.62, 0.88, satCompress));

    const float balancedPeak = max(balanced.r, max(balanced.g, balanced.b));
    if (preserveChroma)
    {
        const float effTintPeak =
            clamp(max(smokeTint.r, max(smokeTint.g, smokeTint.b)), 0.01, 1.0) *
            VOL_SMOKE_LIQUID_CLOUD_SCATTER_SCALE;
        const float cloudKnee = max(effTintPeak * 0.42, 0.006);
        const float cloudCeiling = max(effTintPeak * 0.85, 0.015);
        if (balancedPeak <= cloudKnee)
        {
            return balanced;
        }
        const float cloudExcess = balancedPeak - cloudKnee;
        const float cloudHeadroom = max(cloudCeiling - cloudKnee, 0.003);
        const float cloudCompressedPeak =
            cloudKnee + (cloudExcess * cloudHeadroom) / (cloudExcess + cloudHeadroom);
        return balanced * (cloudCompressedPeak / balancedPeak);
    }

    const float tintPeak = clamp(max(smokeTint.r, max(smokeTint.g, smokeTint.b)), 0.05, 1.0);
    const float knee = lerp(0.32, 0.75, tintPeak);
    const float ceiling = lerp(0.60, 1.42, tintPeak);

    if (balancedPeak <= knee)
    {
        return balanced;
    }

    const float excess = balancedPeak - knee;
    const float headroom = max(ceiling - knee, 0.05);
    const float compressedPeak = knee + (excess * headroom) / (excess + headroom);
    return balanced * (compressedPeak / balancedPeak);
}

float3 smokeCompressSourceRadiance(const float3 srcRad, const float3 smokeTint)
{
    return smokeCompressSourceRadianceChroma(srcRad, smokeTint, false);
}

float smokeHenyeyGreenstein(const float cosTheta, const float g)
{
    const float g2 = g * g;
    const float denom = max(1.0 + g2 - 2.0 * g * cosTheta, 1e-4);
    return (1.0 - g2) / (4.0 * SMOKE_VOL_PI * denom * sqrt(denom));
}

float smokeDualLobePhase(const float cosTheta, const float g)
{
    const float gClamped = clamp(g, -0.85, 0.85);
    return 0.70 * smokeHenyeyGreenstein(cosTheta, gClamped) +
           0.30 * smokeHenyeyGreenstein(cosTheta, -0.25 * gClamped);
}

float3 smokeMultiScatter(
    const float3 lightColor,
    const float  opticalDepth,
    const float  cosTheta,
    const float  g,
    const float  attenParam)
{
    const float a = clamp(attenParam, 0.2, 0.85);
    const float b = 0.55;
    const float c = 0.50;
    const float tau = max(opticalDepth, 0.0);

    float3 sum = (float3)0.0;
    float amp = 1.0;
    float sigmaMult = 1.0;
    float gCurr = g;

    [unroll]
    for (int octave = 0; octave < 3; octave++)
    {
        const float trans = exp(-tau * sigmaMult);
        const float phase = smokeDualLobePhase(cosTheta, gCurr);
        sum += lightColor * (amp * trans * phase);
        amp *= a;
        sigmaMult *= b;
        gCurr *= c;
    }

    const float normScale = 1.0 / (1.0 + 0.55 * a);
    return sum * normScale;
}

bool smokeIntersectSphere(
    const float3 ro,
    const float3 rd,
    const float3 center,
    const float  radius,
    out float    outT0,
    out float    outT1)
{
    outT0 = 0.0;
    outT1 = 0.0;

    if (radius <= 1e-5)
    {
        return false;
    }

    const float3 oc = ro - center;
    const float b = dot(oc, rd);
    const float c = dot(oc, oc) - radius * radius;
    const float disc = b * b - c;
    if (disc <= 0.0)
    {
        return false;
    }

    const float s = sqrt(disc);
    outT0 = -b - s;
    outT1 = -b + s;
    return outT1 > 0.0;
}

float smokeReconstructRayDist(
    const float2   uv,
    const float    depthNdc,
    const float4x4 invProjection,
    const float    maxDist)
{
    if (depthNdc >= 0.999999)
    {
        return maxDist;
    }

    const float2 ndc = uv * 2.0 - 1.0;
    const float4 viewPos = mul(invProjection, float4(ndc.x, ndc.y, depthNdc, 1.0));
    if (abs(viewPos.w) <= 1e-6)
    {
        return maxDist;
    }

    return min(length(viewPos.xyz / viewPos.w), maxDist);
}

float smokeEvalSegmentSphereChord(
    const float3 segStart,
    const float3 segEnd,
    const float3 center,
    const float  radius,
    const float  edgeExp,
    out float3   outMidPoint)
{
    outMidPoint = center;
    if (radius <= 1e-5)
    {
        return 0.0;
    }

    const float3 delta = segEnd - segStart;
    const float segLen = length(delta);
    const float r2 = radius * radius;
    if (segLen <= 1e-5)
    {
        const float3 off = segStart - center;
        const float d2 = dot(off, off);
        outMidPoint = segStart;
        return d2 < r2 ? pow(saturate(1.0 - d2 / r2), edgeExp) : 0.0;
    }

    const float3 dir = delta / segLen;
    const float3 oc = segStart - center;
    const float b = dot(oc, dir);
    const float c = dot(oc, oc) - r2;
    const float disc = b * b - c;
    if (disc <= 0.0)
    {
        return 0.0;
    }

    const float s = sqrt(disc);
    const float a = max(0.0, -b - s);
    const float bT = min(segLen, -b + s);
    const float overlap = bT - a;
    if (overlap <= 1e-5)
    {
        return 0.0;
    }

    const float t0 = a + 0.211324865 * overlap;
    const float t1 = a + 0.788675135 * overlap;
    const float3 p0 = segStart + dir * t0 - center;
    const float3 p1 = segStart + dir * t1 - center;
    const float k0 = pow(saturate(1.0 - dot(p0, p0) / r2), edgeExp);
    const float k1 = pow(saturate(1.0 - dot(p1, p1) / r2), edgeExp);

    outMidPoint = segStart + dir * (0.5 * (a + bT));
    return (0.5 * (k0 + k1)) * (overlap / segLen);
}

struct ShSmokeTurbulence
{
    float  billow;
    float  wisp;
    float3 curl;
};

ShSmokeTurbulence smokeEvalWorldTurbulenceSeeded(
    const float3            worldPos,
    const float3            seedPhase,
    const float4            noiseParams,
    const float4            lookParams,
    const float3            windDir,
    const float             time,
    const Texture3D<float4> noiseTex,
    const SamplerState      noiseSamp)
{
    const float shapeFreq = clamp(noiseParams.x, 0.0, 80.0);
    const float medFreq = clamp(noiseParams.y, 0.0, 120.0);
    const float detailFreq = clamp(noiseParams.z, 0.0, 160.0);
    const float windSpeed = clamp(noiseParams.w, -25.0, 25.0);
    const float dispParam = clamp(lookParams.x, 0.0, 4.0);

    const float3 q = worldPos + seedPhase - windDir * (time * windSpeed);

    float4 macro = float4(0.5, 0.5, 0.5, 0.5);
    float3 curl1 = (float3)0.0;
    const bool hasShape = shapeFreq > 1e-4;
    if (hasShape)
    {
        macro = noiseTex.SampleLevel(noiseSamp, q * (shapeFreq * 0.08), 0.0);
        curl1 = float3(
            (macro.b - 0.5) * 2.0,
            (macro.a - 0.5) * 2.0,
            macro.a - macro.b);
    }

    float4 mid = float4(0.5, 0.5, 0.5, 0.5);
    float3 curl2 = (float3)0.0;
    const bool hasMed = medFreq > 1e-4;
    if (hasMed)
    {
        const float3 midCoord =
            (q + curl1 * (0.28 * dispParam)) * (medFreq * 0.09) + float3(0.37, 0.61, 0.19);
        mid = noiseTex.SampleLevel(noiseSamp, midCoord, 0.0);
        curl2 = float3(
            (mid.a - 0.5) * 2.0,
            (0.5 - mid.b) * 2.0,
            (mid.b + mid.a - 1.0));
    }

    float4 det = float4(0.5, 0.5, 0.5, 0.5);
    const bool hasDet = detailFreq > 1e-4;
    if (hasDet)
    {
        const float3 detCoord =
            (q + curl2 * (0.22 * dispParam)) * (detailFreq * 0.18) + float3(0.17, 0.73, 0.41);
        det = noiseTex.SampleLevel(noiseSamp, detCoord, 0.0);
    }

    const float bWeightSum = (hasShape ? 0.52 : 0.0) + (hasMed ? 0.30 : 0.0) + (hasDet ? 0.18 : 0.0);
    const float wWeightSum = (hasMed ? 0.45 : 0.0) + (hasDet ? 0.55 : 0.0);

    ShSmokeTurbulence res;
    res.billow = bWeightSum > 1e-4
        ? saturate((macro.r * (hasShape ? 0.52 : 0.0) +
                    mid.r * (hasMed ? 0.30 : 0.0) +
                    det.r * (hasDet ? 0.18 : 0.0)) / bWeightSum)
        : 0.5;
    res.wisp = wWeightSum > 1e-4
        ? saturate((mid.g * (hasMed ? 0.45 : 0.0) +
                    det.g * (hasDet ? 0.55 : 0.0)) / wWeightSum)
        : res.billow;
    res.curl = curl1 * 0.65 + curl2 * 0.35;
    return res;
}

ShSmokeTurbulence smokeEvalWorldTurbulence(
    const float3            worldPos,
    const float4            noiseParams,
    const float4            lookParams,
    const float3            windDir,
    const float             time,
    const Texture3D<float4> noiseTex,
    const SamplerState      noiseSamp)
{
    return smokeEvalWorldTurbulenceSeeded(
        worldPos, (float3)0.0, noiseParams, lookParams, windDir, time, noiseTex, noiseSamp);
}

float smokeSculptDensity(
    const float maxEnvW,
    const float envMassSum,
    const float billow,
    const float wisp,
    const float effectiveAge01,
    const float displace,
    const float breakup)
{
    if (envMassSum <= 1e-5)
    {
        return 0.0;
    }

    const float core = saturate(maxEnvW);
    const float disp = clamp(displace, 0.0, 4.0);
    const float brk = clamp(breakup, 0.0, 3.0);
    const float turb = saturate(billow * 0.65 + wisp * 0.35);

    const float dispStrength = saturate(disp * 0.60) * (1.0 - 0.70 * core);
    const float billowShape = smoothstep(0.08, 0.72, turb * lerp(0.82, 1.35, core));
    const float silhouette = lerp(1.0, billowShape, dispStrength);

    float breakupMask = 1.0;
    if (brk > 1e-4)
    {
        const float thresh = saturate(effectiveAge01 * brk * 0.65 * (1.10 - 0.50 * core));
        const float band = max(0.32 - 0.06 * brk, 0.10);
        breakupMask = smoothstep(thresh, min(thresh + band, 1.02), turb);
    }

    const float detailActivity = saturate(disp * 0.65 + brk * 0.45) * (1.0 - 0.45 * core);
    const float internalDetail = lerp(1.0, lerp(0.75, 1.22, wisp), detailActivity);
    const float combinedMass = log(1.0 + 0.65 * envMassSum) * (1.0 / 0.65);
    return silhouette * breakupMask * combinedMass * internalDetail * 0.95;
}

float smokeEvalSelfShadowTau(
    const float3            avgCenter,
    const float             avgRadius,
    const float3            pos,
    const float3            shadowDir,
    const float             chordLen,
    const float             envMassSum,
    const float4            avgNoise,
    const float4            avgLook,
    const float3            windDir,
    const float             time,
    const float             extScale,
    const Texture3D<float4> noiseTex,
    const SamplerState      noiseSamp)
{
    if (chordLen <= 1e-4)
    {
        return 0.0;
    }

    const float rad = max(avgRadius, 0.05);
    const float invR2 = 1.0 / (rad * rad);
    const float edgeExp = clamp(avgLook.z * 0.65, 0.20, 6.0);

    const float shapeFreq = clamp(avgNoise.x, 0.0, 80.0);
    const float medFreq = clamp(avgNoise.y, 0.0, 120.0);
    const float windSpeed = clamp(avgNoise.w, -25.0, 25.0);
    const float3 drift = windDir * (time * windSpeed);

    const float t0 = min(rad * 0.28, chordLen * 0.25);
    const float3 p0 = pos + shadowDir * t0;
    const float3 off0 = p0 - avgCenter;
    const float k0 = pow(saturate(1.0 - dot(off0, off0) * invR2), edgeExp);
    const float s0 = medFreq > 1e-4
        ? lerp(0.35, 0.85, noiseTex.SampleLevel(noiseSamp, (p0 - drift) * (medFreq * 0.09) + float3(0.37, 0.61, 0.19), 0.0).r)
        : 0.65;

    const float t1 = min(rad * 0.72, chordLen * 0.60);
    const float3 p1 = pos + shadowDir * t1;
    const float3 off1 = p1 - avgCenter;
    const float k1 = pow(saturate(1.0 - dot(off1, off1) * invR2), edgeExp);
    const float s1 = shapeFreq > 1e-4
        ? lerp(0.35, 0.85, noiseTex.SampleLevel(noiseSamp, (p1 - drift) * (shapeFreq * 0.08), 0.0).r)
        : 0.65;

    const float t2 = min(rad * 1.18, chordLen * 0.95);
    const float3 p2 = pos + shadowDir * t2;
    const float3 off2 = p2 - avgCenter;
    const float k2 = pow(saturate(1.0 - dot(off2, off2) * invR2), edgeExp);
    const float s2 = shapeFreq > 1e-4
        ? lerp(0.35, 0.85, noiseTex.SampleLevel(noiseSamp, (p2 - drift) * (shapeFreq * 0.08), 0.0).r)
        : 0.65;

    const float rhoShadow = 0.45 * (k0 * s0) + 0.35 * (k1 * s1) + 0.20 * (k2 * s2);
    const float combinedMass = log(1.0 + 0.65 * max(envMassSum, 0.0)) * (1.0 / 0.65);
    const float effectiveChord = lerp(0.85, chordLen, 0.55);

    return rhoShadow * combinedMass * (1.25 * effectiveChord * extScale);
}

float smokeEvalPuffDensity(
    const ShVolumetricSmokePuff puff,
    const float3                worldPos,
    const float3                windDir,
    const float                 time,
    const Texture3D<float4>     noiseTex,
    const SamplerState          noiseSamp,
    out float                   outDetail)
{
    outDetail = 0.0;

    const float radius = puff.centerRadius.w;
    if (radius <= 1e-5)
    {
        return 0.0;
    }

    const float3 offset = worldPos - puff.centerRadius.xyz;
    const float d2 = dot(offset, offset);
    const float r2 = radius * radius;
    if (d2 >= r2)
    {
        return 0.0;
    }

    const float age01 = saturate(puff.ageSeedAlphaDens.x);
    const float rem = 1.0 - age01;
    const float lifeFade = rem * rem;
    if (lifeFade <= 1e-4)
    {
        return 0.0;
    }

    const float edgeExp = clamp(puff.lookParams.z * 0.65, 0.20, 6.0);
    const float kernel = pow(saturate(1.0 - d2 / r2), edgeExp);
    const float alpha = max(puff.ageSeedAlphaDens.z, 0.0);
    const float density = max(puff.ageSeedAlphaDens.w, 0.0);
    const float envW = kernel * lifeFade * saturate(alpha);
    const float massW = kernel * lifeFade * alpha * density * clamp(puff.lookParams.w, 0.0, 8.0);
    if (massW <= 1e-5 || envW <= 1e-5)
    {
        return 0.0;
    }

    const ShSmokeTurbulence turb = smokeEvalWorldTurbulence(
        worldPos, puff.noiseParams, puff.lookParams, windDir, time, noiseTex, noiseSamp);
    outDetail = turb.wisp;
    return smokeSculptDensity(
        envW, massW, turb.billow, turb.wisp, age01, puff.lookParams.x, puff.lookParams.y);
}

float3 smokeShadePuffPoint(
    const ShVolumetricSmokePuff puff,
    const ShVolumetricSmokeLit  lit,
    const float3                toViewer,
    const float3                sunDir,
    const float                 selfShadowTau,
    const float                 detailValue,
    const float                 anisotropyG,
    const float                 multiScatterAtten,
    const float                 scatterAlbedo,
    const float3                extraIndirect = (float3)0.0)
{
    const float3 tint = smokeUnpackColor(puff.packedColor);
    const float3 indirectLift = lit.ambientIrradiance.rgb * lerp(0.55, 1.15, detailValue);
    float3 irradiance = indirectLift + extraIndirect;

    const float sunCos = -dot(sunDir, toViewer);
    irradiance += smokeMultiScatter(lit.sunAndSky.rgb, selfShadowTau, sunCos, anisotropyG, multiScatterAtten);

    [unroll]
    for (int i = 0; i < 3; i++)
    {
        const float3 lColor = lit.localColorAndParam[i].rgb;
        if (max(lColor.r, max(lColor.g, lColor.b)) > 1e-6)
        {
            const float lCos = -dot(lit.localDirAndDist[i].xyz, toViewer);
            const float localTau = selfShadowTau * 0.65;
            irradiance += smokeMultiScatter(lColor, localTau, lCos, anisotropyG, multiScatterAtten);
        }
    }

    const bool preserveChroma = (puff.flags & SMOKE_PUFF_FLAG_LIQUID_CLOUD) != 0u;
    const float liquidScale = preserveChroma ? VOL_SMOKE_LIQUID_CLOUD_SCATTER_SCALE : 1.0;
    return smokeCompressSourceRadianceChroma(
        max(irradiance * tint * (max(scatterAlbedo, 0.05) * liquidScale), (float3)0.0), tint, preserveChroma);
}

#endif // VOLUMETRIC_SMOKE_COMMON_HLSLI_
