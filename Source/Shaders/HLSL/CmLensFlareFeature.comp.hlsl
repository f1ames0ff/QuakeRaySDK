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

#include "ColorCompositing.hlsli"
#include "Utils.hlsli"

[[vk::binding(0, 0)]] Texture2D<float4> lensFlareBright;
[[vk::binding(1, 0)]] Texture2D<float4> lensFlareStreak;
[[vk::binding(2, 0)]] Texture2D<float4> lensFlareSoft;
[[vk::binding(3, 0)]] Texture2D<float4> lensFlareHalo;
[[vk::binding(4, 0)]] Texture2D<float4> lensFlareSunCorona;
[[vk::binding(5, 0)]] SamplerState lensFlareSampler;
[[vk::binding(0, 1), vk::image_format("rgba16f")]] RWTexture2D<float4> lensFlareDest;

struct LensFlareFeaturePush_BT
{
    float threshold;
    float knee;
    float intensity;
    float centerExclusion;
    float edgeFade;
    uint ghostCount;
    float ghostDispersal;
    float arcIntensity;
    float arcRadius;
    float arcWidth;
    float veilingIntensity;
    float chromaticDispersion;
    float anamorphicIntensity;
    float cameraAngle;
    float aspect;
    float padding;
};

[[vk::push_constant]] ConstantBuffer<LensFlareFeaturePush_BT> push;

float2 uvToLens(float2 uv, float aspect)
{
    return float2((uv.x - 0.5) * aspect, uv.y - 0.5) * 2.0;
}

float2 lensToUv(float2 lens, float aspect)
{
    return float2(lens.x / max(aspect, 1e-4), lens.y) * 0.5 + 0.5;
}

float centerExclusionMask(float radius, float centerExclusion)
{
    const float inner = max(centerExclusion * 0.5, 0.0);
    const float outer = max(centerExclusion, inner + 1e-4);
    return smoothstep(inner, outer, radius);
}

float uvEdgeMask(float2 uv)
{
    const float2 border = min(uv, 1.0 - uv);
    return smoothstep(0.0, 0.06, min(border.x, border.y));
}

float radialFadeMask(float radius, float edgeFade, float aspect)
{
    const float maxExtent = max(length(float2(max(aspect, 1.0), 1.0)), 1.45);
    const float fadeLimit = max(edgeFade, 0.2) * maxExtent;
    return 1.0 - smoothstep(fadeLimit * 0.70, fadeLimit, radius);
}

float3 sampleStreak(float2 uv, float2 streakTexelSize)
{
    if (push.anamorphicIntensity <= 1e-4)
    {
        return (float3)0.0;
    }

    const float2 halfTexel = streakTexelSize * 0.5;
    const float3 streak = lensFlareStreak.SampleLevel(
        lensFlareSampler, clamp(uv, halfTexel, 1.0 - halfTexel), 0).rgb;
    return max(streak, (float3)0.0) * (push.anamorphicIntensity * 1.4);
}

float3 sampleSunCorona(float2 uv, float2 sunCoronaTexelSize)
{
    const float2 halfTexel = sunCoronaTexelSize * 0.5;
    const float alpha = 2.1;
    const float beta = 1.6;
    const float alphaSq = alpha * alpha;

    float3 sum = max(
        lensFlareSunCorona.SampleLevel(lensFlareSampler, clamp(uv, halfTexel, 1.0 - halfTexel), 0).rgb,
        (float3)0.0);
    float weightSum = 1.0;

    [unroll]
    for (int i = 0; i < 12; ++i)
    {
        const float t = ((float)i + 0.5) / 12.0;
        const float r = 3.6 * sqrt(t);
        const float angle = (float)i * 2.39996323;
        const float2 tapUv = clamp(
            uv + float2(cos(angle), sin(angle)) * r * sunCoronaTexelSize,
            halfTexel,
            1.0 - halfTexel);
        const float w = 1.0 / pow(1.0 + (r * r) / alphaSq, beta);
        sum += max(lensFlareSunCorona.SampleLevel(lensFlareSampler, tapUv, 0).rgb, (float3)0.0) * w;
        weightSum += w;
    }

    return (sum / max(weightSum, 1e-4)) * 1.65;
}

float3 sampleLocalGlare(float2 uv, float2 brightTexelSize, float2 softTexelSize)
{
    if (push.veilingIntensity <= 1e-4)
    {
        return (float3)0.0;
    }

    const float2 brightHalf = brightTexelSize * 0.5;
    const float2 innerRadius = brightTexelSize * 1.25;
    const float2 outerRadius = brightTexelSize * 2.35;

    float3 innerSum = (float3)0.0;
    [unroll]
    for (int j = 0; j < 4; ++j)
    {
        const float a = 0.78539816 + (float)j * 1.57079633;
        const float2 tapUv = clamp(uv + float2(cos(a), sin(a)) * innerRadius, brightHalf, 1.0 - brightHalf);
        innerSum += max(lensFlareBright.SampleLevel(lensFlareSampler, tapUv, 0).rgb, (float3)0.0);
    }

    float3 outerSum = (float3)0.0;
    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        const float a = (float)i * 0.78539816;
        const float2 tapUv = clamp(uv + float2(cos(a), sin(a)) * outerRadius, brightHalf, 1.0 - brightHalf);
        outerSum += max(lensFlareBright.SampleLevel(lensFlareSampler, tapUv, 0).rgb, (float3)0.0);
    }

    const float3 centerSample = max(
        lensFlareBright.SampleLevel(lensFlareSampler, clamp(uv, brightHalf, 1.0 - brightHalf), 0).rgb,
        (float3)0.0);
    const float3 coreLobe = centerSample * 0.34 + innerSum * 0.085 + outerSum * 0.04;

    const float2 softHalf = softTexelSize * 0.5;
    const float2 softStep = softTexelSize * 1.25;
    float3 aureoleSum = max(
        lensFlareSoft.SampleLevel(lensFlareSampler, clamp(uv, softHalf, 1.0 - softHalf), 0).rgb,
        (float3)0.0) * 0.40;
    [unroll]
    for (int s = 0; s < 4; ++s)
    {
        const float a = (float)s * 1.57079633;
        const float2 tapUv = clamp(uv + float2(cos(a), sin(a)) * softStep, softHalf, 1.0 - softHalf);
        aureoleSum += max(lensFlareSoft.SampleLevel(lensFlareSampler, tapUv, 0).rgb, (float3)0.0) * 0.15;
    }

    const float3 glare = coreLobe * 0.85 + aureoleSum * 0.25;
    return glare * (push.veilingIntensity * 0.55);
}

float3 sampleDispersedFlareTex(Texture2D<float4> tex,
                               float2 srcLens,
                               float2 dir,
                               float disp,
                               float2 halfTexel,
                               float blend)
{
    const float2 uvG = lensToUv(srcLens, push.aspect);
    const float2 uvR = lensToUv(srcLens + dir * disp, push.aspect);
    const float2 uvB = lensToUv(srcLens - dir * disp, push.aspect);

    const float3 centerTap = max(
        tex.SampleLevel(lensFlareSampler, clamp(uvG, halfTexel, 1.0 - halfTexel), 0).rgb,
        (float3)0.0);
    float3 dispersedTap;
    dispersedTap.r = tex.SampleLevel(lensFlareSampler, clamp(uvR, halfTexel, 1.0 - halfTexel), 0).r;
    dispersedTap.g = centerTap.g;
    dispersedTap.b = tex.SampleLevel(lensFlareSampler, clamp(uvB, halfTexel, 1.0 - halfTexel), 0).b;
    return lerp(centerTap, max(dispersedTap, (float3)0.0), blend);
}

float3 sampleRimArc(float2 lens, float rDst, float2 haloTexelSize)
{
    if (push.arcIntensity <= 1e-4)
    {
        return (float3)0.0;
    }

    const float arcWidth = max(push.arcWidth, 0.02);
    const float ringDist = abs(rDst - push.arcRadius);
    if (ringDist > arcWidth * 3.5)
    {
        return (float3)0.0;
    }

    const float2 dir = lens / max(rDst, 1e-4);
    const float rayAngle = atan2(lens.y, lens.x);
    const float disp = clamp(push.chromaticDispersion, 0.0, 4.0) * 0.0035;
    const float srcStart = max(push.centerExclusion * 0.9, 0.25);
    const float maxProbeR = length(float2(max(push.aspect, 1.0), 1.0)) * 0.98;
    const float2 haloHalf = haloTexelSize * 0.5;

    float3 probeSum = (float3)0.0;
    [unroll]
    for (int k = 0; k < 10; ++k)
    {
        const float rProbe = lerp(srcStart, maxProbeR, ((float)k + 0.5) / 10.0);
        const float srcCenterMask = centerExclusionMask(rProbe, push.centerExclusion);
        const float2 baseSrcLens = -dir * rProbe;
        const float edge = uvEdgeMask(lensToUv(baseSrcLens, push.aspect));
        if (edge <= 1e-4 || srcCenterMask <= 1e-4)
        {
            continue;
        }

        const float3 tap = sampleDispersedFlareTex(
            lensFlareHalo, baseSrcLens, dir, disp, haloHalf, 0.25);
        const float barrelFresnel = lerp(0.55, 1.25, smoothstep(srcStart, maxProbeR * 0.85, rProbe));
        probeSum += tap * (edge * srcCenterMask * barrelFresnel);
    }

    const float shimmer = 1.0 +
                          0.08 * sin(2.0 * rayAngle + push.cameraAngle * 1.7) +
                          0.05 * cos(3.0 * rayAngle - push.cameraAngle * 1.1);

    const float ringProfile = exp(-((ringDist / arcWidth) * (ringDist / arcWidth)));
    const float outerMask = radialFadeMask(rDst, push.edgeFade, push.aspect);
    return (probeSum / 3.8) * (ringProfile * shimmer * push.arcIntensity * outerMask);
}

float3 sampleGhosts(float2 lens, float rDst, float2 softTexelSize)
{
    const uint count = min(push.ghostCount, 8u);
    if (count == 0u)
    {
        return (float3)0.0;
    }

    const float dispersal = max(push.ghostDispersal, 0.05);
    const float maxR = length(float2(max(push.aspect, 1.0), 1.0));
    const float chroma = clamp(push.chromaticDispersion, 0.0, 4.0) * 0.0028;
    const float2 dir = lens / max(rDst, 1e-4);
    const float2 softHalf = softTexelSize * 0.5;

    float3 sum = (float3)0.0;
    for (uint i = 0u; i < count; ++i)
    {
        const float ghostScale = 0.45 + (float)i * dispersal;
        const float2 srcLens = -lens * ghostScale;
        const float edgeMask = uvEdgeMask(lensToUv(srcLens, push.aspect));
        if (edgeMask <= 1e-4)
        {
            continue;
        }

        const float srcR = length(srcLens);
        const float srcCenterMask = smoothstep(
            push.centerExclusion * 0.65,
            max(push.centerExclusion * 1.15, push.centerExclusion * 0.65 + 1e-4),
            srcR);
        if (srcCenterMask <= 1e-4)
        {
            continue;
        }

        const float dispShift = chroma * (1.0 + 0.5 * srcR);
        const float3 discCenter = sampleDispersedFlareTex(
            lensFlareSoft, srcLens, dir, dispShift, softHalf, 0.30);

        const float irisRadius = 0.045 + 0.012 * (float)i;
        const float ringPhase = push.cameraAngle * 0.25 + (float)i * 0.35;
        float3 ringSum = (float3)0.0;
        [unroll]
        for (int k = 0; k < 6; ++k)
        {
            const float a = ringPhase + (float)k * 1.04719755;
            const float2 ringUv = clamp(
                lensToUv(srcLens + float2(cos(a), sin(a)) * irisRadius, push.aspect),
                softHalf,
                1.0 - softHalf);
            ringSum += max(lensFlareSoft.SampleLevel(lensFlareSampler, ringUv, 0).rgb, (float3)0.0);
        }
        const float3 ringAvg = ringSum * (1.0 / 6.0);
        const float centerLum = getLuminance(discCenter);
        const float ringLum = getLuminance(ringAvg);
        const float irisRim = saturate((ringLum - centerLum * 0.65) / max(ringLum + centerLum, 1e-4));
        const float3 ghostTap = (discCenter * 0.72 + ringAvg * 0.28) * (1.0 + 0.35 * irisRim);

        const float falloff =
            (1.0 - smoothstep(maxR * 0.55, maxR * 0.98, srcR)) * (0.24 / (float)count) * srcCenterMask;
        sum += ghostTap * (edgeMask * falloff);
    }

    return sum * radialFadeMask(rDst, push.edgeFade, push.aspect);
}

[numthreads(16, 16, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    uint width;
    uint height;
    lensFlareDest.GetDimensions(width, height);

    const int2 pixel = int2(dispatchThreadID.xy);
    if ((uint)pixel.x >= width || (uint)pixel.y >= height)
    {
        return;
    }

    uint brightWidth;
    uint brightHeight;
    lensFlareBright.GetDimensions(brightWidth, brightHeight);

    uint streakWidth;
    uint streakHeight;
    lensFlareStreak.GetDimensions(streakWidth, streakHeight);

    uint softWidth;
    uint softHeight;
    lensFlareSoft.GetDimensions(softWidth, softHeight);

    uint haloWidth;
    uint haloHeight;
    lensFlareHalo.GetDimensions(haloWidth, haloHeight);

    uint sunCoronaWidth;
    uint sunCoronaHeight;
    lensFlareSunCorona.GetDimensions(sunCoronaWidth, sunCoronaHeight);

    const float2 uv = ((float2)pixel + 0.5) / float2(width, height);
    const float2 brightTexelSize = 1.0 / float2(max(brightWidth, 1u), max(brightHeight, 1u));
    const float2 streakTexelSize = 1.0 / float2(max(streakWidth, 1u), max(streakHeight, 1u));
    const float2 softTexelSize = 1.0 / float2(max(softWidth, 1u), max(softHeight, 1u));
    const float2 haloTexelSize = 1.0 / float2(max(haloWidth, 1u), max(haloHeight, 1u));
    const float2 sunCoronaTexelSize = 1.0 / float2(max(sunCoronaWidth, 1u), max(sunCoronaHeight, 1u));
    const float aspect = max(push.aspect, 0.1);
    const float2 lens = uvToLens(uv, aspect);
    const float rDst = length(lens);
    const float dstCenterMask = centerExclusionMask(rDst, push.centerExclusion);

    const float3 streak = sampleStreak(uv, streakTexelSize);
    const float3 localGlare = sampleLocalGlare(uv, brightTexelSize, softTexelSize);
    const float3 sunGlow = sampleSunCorona(uv, sunCoronaTexelSize);
    const float3 halo = sampleRimArc(lens, rDst, haloTexelSize);
    const float3 ghosts = sampleGhosts(lens, rDst, softTexelSize);

    const float3 combined =
        (streak + localGlare + sunGlow + (halo + ghosts) * dstCenterMask) * max(push.intensity, 0.0);
    const float3 safe = (any(isnan(combined)) || any(isinf(combined)))
        ? (float3)0.0
        : colorLimitPreserveHue(max(combined, (float3)0.0), 60000.0);

    lensFlareDest[pixel] = float4(safe, 1.0);
}
