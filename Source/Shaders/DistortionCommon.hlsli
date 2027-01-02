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

#ifndef DISTORTION_COMMON_HLSLI_
#define DISTORTION_COMMON_HLSLI_

#define DISTORTION_TYPE_HEAT_HAZE 0u
#define DISTORTION_TYPE_SHOCKWAVE 1u
#define DISTORTION_TYPE_VORTEX    2u
#define DISTORTION_TYPE_HEAT_BOX  3u
#define DISTORTION_MAX_PRIMITIVES 64u

struct ShDistortionPrimitive
{
    float4 posRadius;   // xyz = world position (m), w = radius (m)
    float4 axisHeight;  // xyz = normalized axis (or 0 -> worldUpVector), w = height (m)
    float4 params0;     // x = strength * typeScale, y = frequency, z = speed, w = dispersion * chromaticScale
    float4 params1;     // x = type (0/1/2), y = rimHighlight, z = fade, w = seed
};

struct DistortionParams_BT
{
    float4 screenInfo;  // x = renderWidth, y = renderHeight, z = halfWidth, w = halfHeight
    float4 control0;    // x = maxPixelOffset, y = chromaticScale, z = reserved, w = reserved
    float4 waves0;      // x = amplitude, y = speed, z = xMultiplier, w = progress
    uint4  counts;      // x = primitiveCount, y = quality, z = reserved, w = reserved
};

float3 distSafeNormalize(const float3 v, const float3 fallback)
{
    const float maxComp = max(abs(v.x), max(abs(v.y), abs(v.z)));
    if (!all(isfinite(v)) || !(maxComp > 1.0e-12))
    {
        return fallback;
    }

    const float3 scaled = v / maxComp;
    return scaled * rsqrt(dot(scaled, scaled));
}

float3 distHashGrad3(const int3 cell)
{
    uint3 h = uint3(cell) * uint3(1597334677u, 3812015801u, 2798796415u);
    uint mixed = h.x ^ h.y ^ h.z;
    mixed = (mixed ^ (mixed >> 16u)) * 0x7feb352du;
    mixed = (mixed ^ (mixed >> 15u)) * 0x846ca68bu;
    mixed ^= mixed >> 16u;

    const float3 g = float3(
        float(mixed & 0x3FFu),
        float((mixed >> 10u) & 0x3FFu),
        float((mixed >> 20u) & 0x3FFu)) * (2.0 / 1023.0) - 1.0;
    return distSafeNormalize(g, float3(0.0, 1.0, 0.0));
}

float distGradNoise3D(const float3 p)
{
    const float3 fl = floor(p);
    const int3 i = int3(fl);
    const float3 f = p - fl;
    const float3 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);

    const float n000 = dot(distHashGrad3(i + int3(0, 0, 0)), f - float3(0.0, 0.0, 0.0));
    const float n100 = dot(distHashGrad3(i + int3(1, 0, 0)), f - float3(1.0, 0.0, 0.0));
    const float n010 = dot(distHashGrad3(i + int3(0, 1, 0)), f - float3(0.0, 1.0, 0.0));
    const float n110 = dot(distHashGrad3(i + int3(1, 1, 0)), f - float3(1.0, 1.0, 0.0));
    const float n001 = dot(distHashGrad3(i + int3(0, 0, 1)), f - float3(0.0, 0.0, 1.0));
    const float n101 = dot(distHashGrad3(i + int3(1, 0, 1)), f - float3(1.0, 0.0, 1.0));
    const float n011 = dot(distHashGrad3(i + int3(0, 1, 1)), f - float3(0.0, 1.0, 1.0));
    const float n111 = dot(distHashGrad3(i + int3(1, 1, 1)), f - float3(1.0, 1.0, 1.0));

    const float nx00 = lerp(n000, n100, u.x);
    const float nx10 = lerp(n010, n110, u.x);
    const float nx01 = lerp(n001, n101, u.x);
    const float nx11 = lerp(n011, n111, u.x);

    const float nxy0 = lerp(nx00, nx10, u.y);
    const float nxy1 = lerp(nx01, nx11, u.y);

    return lerp(nxy0, nxy1, u.z) * 1.15;
}

float2 distDirectionToScreen(const float3 worldDir, const float3 camRight, const float3 camUp)
{
    return float2(dot(worldDir, camRight), -dot(worldDir, camUp));
}

float2 distSoftTanhClampOffset(const float2 uvOffset, const float2 renderSize, const float maxPixelOffset)
{
    if (!(maxPixelOffset > 1e-5) || !all(isfinite(uvOffset)))
    {
        return (float2)0.0;
    }

    const float2 safeRenderSize = max(renderSize, (float2)1.0);
    const float2 pixelOffset = uvOffset * safeRenderSize;
    const float pixelLen = length(pixelOffset);
    if (!(pixelLen > 1e-6))
    {
        return (float2)0.0;
    }

    const float x = pixelLen / maxPixelOffset;
    const float eNeg2x = exp(-2.0 * min(x, 20.0));
    const float tanhX = (1.0 - eNeg2x) / (1.0 + eNeg2x);
    const float clampedLen = maxPixelOffset * tanhX;
    return (pixelOffset * (clampedLen / pixelLen)) / safeRenderSize;
}

float3 distSanitizeHdr(const float3 c)
{
    if (!all(isfinite(c)))
    {
        return (float3)0.0;
    }

    return clamp(c, (float3)0.0, (float3)60000.0);
}

#ifdef DESC_SET_GLOBAL_UNIFORM
bool distProjectWorldToUv(const float3 worldPos, out float2 outUv, out float outClipW)
{
    const float4 viewPos = mul(globalUniform.view, float4(worldPos, 1.0));
    const float4 clipPos = mul(globalUniform.projection, viewPos);
    outClipW = clipPos.w;
    if (!(clipPos.w > 1e-4))
    {
        outUv = (float2)0.5;
        return false;
    }

    outUv = (clipPos.xy / clipPos.w) * 0.5 + 0.5;
    return all(isfinite(outUv));
}

bool distIntersectFiniteCylinder(const float3 rayOrigin,
                                 const float3 rayDir,
                                 const float3 basePos,
                                 const float3 axisDir,
                                 const float radius,
                                 const float height,
                                 out float outEnter,
                                 out float outExit)
{
    const float3 oc = rayOrigin - basePos;
    const float ocAxial = dot(oc, axisDir);
    const float dAxial = dot(rayDir, axisDir);
    const float3 ocPerp = oc - axisDir * ocAxial;
    const float3 dPerp = rayDir - axisDir * dAxial;

    const float qa = dot(dPerp, dPerp);
    const float qb = dot(ocPerp, dPerp);
    const float qc = dot(ocPerp, ocPerp) - radius * radius;

    float tSide0 = -1e20;
    float tSide1 = 1e20;
    if (qa > 1e-8)
    {
        const float disc = qb * qb - qa * qc;
        if (disc <= 0.0)
        {
            outEnter = 0.0;
            outExit = 0.0;
            return false;
        }
        const float root = sqrt(disc);
        tSide0 = (-qb - root) / qa;
        tSide1 = (-qb + root) / qa;
    }
    else if (qc >= 0.0)
    {
        outEnter = 0.0;
        outExit = 0.0;
        return false;
    }

    float tCap0 = -1e20;
    float tCap1 = 1e20;
    if (abs(dAxial) > 1e-8)
    {
        const float t0 = -ocAxial / dAxial;
        const float t1 = (height - ocAxial) / dAxial;
        tCap0 = min(t0, t1);
        tCap1 = max(t0, t1);
    }
    else if (ocAxial < 0.0 || ocAxial > height)
    {
        outEnter = 0.0;
        outExit = 0.0;
        return false;
    }

    outEnter = max(tSide0, tCap0);
    outExit = min(tSide1, tCap1);
    return outExit > max(outEnter, 0.02);
}

void distEvalHeatHaze(const ShDistortionPrimitive p,
                      const float3 rayOrigin,
                      const float3 rayDir,
                      const float sceneDepth,
                      const float aspect,
                      const uint quality,
                      inout float2 outUvOffset,
                      inout float outDispersion,
                      inout float outRim)
{
    const float3 worldUp = distSafeNormalize(globalUniform.worldUpVector.xyz, float3(0.0, 0.0, 1.0));
    const float3 upAxis = distSafeNormalize(p.axisHeight.xyz, worldUp);
    const float radius = max(p.posRadius.w, 1e-3);
    const float height = max(p.axisHeight.w, 0.0);
    const float3 A = p.posRadius.xyz;

    float tCylEnter = 0.0;
    float tCylExit = 0.0;
    if (height > 1e-3)
    {
        if (!distIntersectFiniteCylinder(rayOrigin, rayDir, A, upAxis, radius, height,
                                         tCylEnter, tCylExit))
        {
            return;
        }
    }
    else
    {
        const float3 oc = rayOrigin - A;
        const float b = dot(oc, rayDir);
        const float c = dot(oc, oc) - radius * radius;
        const float disc = b * b - c;
        if (disc <= 0.0)
        {
            return;
        }
        const float root = sqrt(disc);
        tCylEnter = -b - root;
        tCylExit = -b + root;
        if (tCylExit <= 0.02)
        {
            return;
        }
    }

    const float tEnter = max(tCylEnter, 0.0);
    const float tExit = min(tCylExit, sceneDepth);
    if (tExit <= tEnter + 1e-4)
    {
        return;
    }

    const float3 camRight = distSafeNormalize(getColumn(globalUniform.invView, 0).xyz, float3(1.0, 0.0, 0.0));
    const float3 camUp = distSafeNormalize(getColumn(globalUniform.invView, 1).xyz, float3(0.0, 1.0, 0.0));
    const uint stepCount = (quality >= 2u) ? 4u : 3u;
    const float freq = max(p.params0.y, 0.1) * 1.45;
    const float speed = p.params0.z;
    const float3 seedOffset = float3(p.params1.w * 13.7, p.params1.w * 7.3, p.params1.w * 5.1);
    const float eps = 0.25;
    const float3 stepRight = (camRight - upAxis * (0.28 * dot(camRight, upAxis))) * eps;
    const float3 stepUp = (camUp - upAxis * (0.28 * dot(camUp, upAxis))) * eps;

    float2 curlSum = (float2)0.0;
    float envSum = 0.0;
    float dispEnvSum = 0.0;

    for (uint k = 0u; k < stepCount; ++k)
    {
        const float fracStep = (float(k) + 0.5) / float(stepCount);
        const float tStep = lerp(tEnter, tExit, fracStep);
        const float3 samplePos = rayOrigin + rayDir * tStep;
        const float3 rel = samplePos - A;
        const float axialPos = dot(rel, upAxis);
        const float sStep = height > 1e-3 ? saturate(axialPos / height) : 0.0;
        const float rStep = height > 1e-3 ? length(rel - upAxis * axialPos) : length(rel);
        const float rNorm = saturate(rStep / radius);
        const float radialEnv = pow(saturate(1.0 - rNorm * rNorm), 1.75);
        const float vertEnv = height > 1e-3 ? (smoothstep(0.0, 0.12, sStep) * (1.0 - smoothstep(0.48, 1.0, sStep))) : 1.0;
        const float depthFade = saturate((sceneDepth - tStep) / max(radius * 0.25, 0.05));
        const float nearCamFade = saturate(tStep / max(min(radius * 0.5, 0.35), 0.08));
        const float env = radialEnv * vertEnv * depthFade * nearCamFade;
        if (env <= 1e-4)
        {
            continue;
        }

        const float3 advected = samplePos - upAxis * (globalUniform.time * speed);
        const float3 alongUp = upAxis * dot(advected, upAxis);
        const float3 perpUp = advected - alongUp;
        const float3 pNoise = (perpUp + alongUp * 0.72) * freq + seedOffset;
        float phi0 = distGradNoise3D(pNoise);
        float phiX = distGradNoise3D(pNoise + stepRight);
        float phiY = distGradNoise3D(pNoise + stepUp);
        if (quality > 0u)
        {
            const float3 pHi = pNoise * 1.90 + float3(11.3, 5.7, 19.1);
            phi0 = 0.76 * phi0 + 0.24 * distGradNoise3D(pHi);
            phiX = 0.76 * phiX + 0.24 * distGradNoise3D(pHi + stepRight * 1.90);
            phiY = 0.76 * phiY + 0.24 * distGradNoise3D(pHi + stepUp * 1.90);
        }

        const float dPhiDx = (phiX - phi0) / eps;
        const float dPhiDy = (phiY - phi0) / eps;
        const float2 curl = float2(-dPhiDy, dPhiDx);
        const float nearSoften = lerp(0.52, 1.0, smoothstep(0.25, 1.40, tStep));
        const float distAtten = nearSoften / (1.0 + 0.12 * tStep);
        const float w = env * distAtten;
        curlSum += curl * w;
        envSum += w;
        dispEnvSum += w * saturate(length(curl) * 0.45);
    }

    if (envSum <= 1e-5)
    {
        return;
    }

    const float chordThickness = saturate((tExit - tEnter) / max(radius * 1.25, 0.04));
    const float invSteps = 1.0 / float(stepCount);
    const float fade = p.params1.z;
    const float effStrength = p.params0.x * fade;
    const float safeAspect = max(aspect, 0.25);
    const float2 avgCurl = curlSum * invSteps;
    const float avgEnv = envSum * invSteps;

    outUvOffset += float2(avgCurl.x * 0.72 / safeAspect, avgCurl.y * 0.92) * (effStrength * chordThickness * 0.012);
    outDispersion += avgEnv * chordThickness * p.params0.w * fade;
    outRim += (dispEnvSum * invSteps) * chordThickness * p.params1.y * fade * 0.22;
}

void distEvalHeatBox(const ShDistortionPrimitive p,
                     const float3 rayOrigin,
                     const float3 rayDir,
                     const float sceneDepth,
                     const float aspect,
                     const uint quality,
                     inout float2 outUvOffset,
                     inout float outDispersion,
                     inout float outRim)
{
    const float3 boxCenter = p.posRadius.xyz;
    const float3 halfExtents = max(p.axisHeight.xyz, (float3)1e-3);
    const float3 boxMin = boxCenter - halfExtents;
    const float3 boxMax = boxCenter + halfExtents;

    const float3 invDir = float3(
        abs(rayDir.x) > 1e-6 ? (1.0 / rayDir.x) : 1e6,
        abs(rayDir.y) > 1e-6 ? (1.0 / rayDir.y) : 1e6,
        abs(rayDir.z) > 1e-6 ? (1.0 / rayDir.z) : 1e6);
    const float3 t0 = (boxMin - rayOrigin) * invDir;
    const float3 t1 = (boxMax - rayOrigin) * invDir;
    const float3 tMin = min(t0, t1);
    const float3 tMax = max(t0, t1);
    const float tBoxEnter = max(max(tMin.x, tMin.y), tMin.z);
    const float tBoxExit = min(min(tMax.x, tMax.y), tMax.z);
    if (tBoxExit <= max(tBoxEnter, 0.02))
    {
        return;
    }

    const float tEnter = max(tBoxEnter, 0.0);
    const float tExit = min(tBoxExit, sceneDepth);
    if (tExit <= tEnter + 1e-4)
    {
        return;
    }

    const float3 upAxis = distSafeNormalize(globalUniform.worldUpVector.xyz, float3(0.0, 0.0, 1.0));
    const float3 absUp = abs(upAxis);
    const float3 horizMask = saturate(1.0 - absUp);
    const float halfUp = max(dot(halfExtents, absUp), 1e-3);

    const float minHorizHalf = min(
        horizMask.x > 0.5 ? halfExtents.x : 1e6,
        min(horizMask.y > 0.5 ? halfExtents.y : 1e6, horizMask.z > 0.5 ? halfExtents.z : 1e6));
    const float feather = (p.posRadius.w > 1e-3)
        ? min(p.posRadius.w, max(minHorizHalf, 0.05))
        : clamp(minHorizHalf * 0.22, 0.10, 0.75);

    const float3 camRight = distSafeNormalize(getColumn(globalUniform.invView, 0).xyz, float3(1.0, 0.0, 0.0));
    const float3 camUp = distSafeNormalize(getColumn(globalUniform.invView, 1).xyz, float3(0.0, 1.0, 0.0));
    const uint stepCount = (quality >= 2u) ? 4u : 3u;
    const float maxMarchSpan = max(4.0, 2.5 * halfUp);
    const float tMarchEnd = min(tExit, tEnter + maxMarchSpan);

    const float freq = max(p.params0.y, 0.1) * 1.45;
    const float speed = p.params0.z;
    const float3 seedOffset = float3(p.params1.w * 13.7, p.params1.w * 7.3, p.params1.w * 5.1);
    const float eps = 0.28;
    const float3 stepRight = (camRight - upAxis * (0.35 * dot(camRight, upAxis))) * eps;
    const float3 stepUp = (camUp - upAxis * (0.35 * dot(camUp, upAxis))) * eps;

    float2 curlSum = (float2)0.0;
    float envSum = 0.0;
    float dispEnvSum = 0.0;

    for (uint k = 0u; k < stepCount; ++k)
    {
        const float fracStep = (float(k) + 0.5) / float(stepCount);
        const float tStep = lerp(tEnter, tMarchEnd, fracStep);
        const float3 samplePos = rayOrigin + rayDir * tStep;
        const float3 rel = samplePos - boxCenter;
        const float sUp = saturate((dot(rel, upAxis) + halfUp) / max(2.0 * halfUp, 1e-3));
        const float vertEnv = smoothstep(0.0, 0.12, sUp) * (1.0 - smoothstep(0.35, 1.0, sUp));
        const float3 distToFace = max(halfExtents - abs(rel), (float3)0.0);
        const float3 axisFade = lerp((float3)1.0, smoothstep(0.0, max(feather, 1e-3), distToFace), horizMask);
        const float edgeEnv = axisFade.x * axisFade.y * axisFade.z;
        const float depthFade = saturate((sceneDepth - tStep) / max(min(halfUp, 0.60) * 0.45, 0.08));
        const float nearCamFade = saturate(tStep / 0.25);
        const float env = vertEnv * edgeEnv * depthFade * nearCamFade;
        if (env <= 1e-4)
        {
            continue;
        }

        const float3 advected = samplePos - upAxis * (globalUniform.time * speed);
        const float3 alongUp = upAxis * dot(advected, upAxis);
        const float3 perpUp = advected - alongUp;
        const float3 pNoise = (perpUp + alongUp * 0.65) * freq + seedOffset;
        float phi0 = distGradNoise3D(pNoise);
        float phiX = distGradNoise3D(pNoise + stepRight);
        float phiY = distGradNoise3D(pNoise + stepUp);
        if (quality > 0u)
        {
            const float3 pHi = pNoise * 1.85 + float3(11.3, 5.7, 19.1);
            phi0 = 0.80 * phi0 + 0.20 * distGradNoise3D(pHi);
            phiX = 0.80 * phiX + 0.20 * distGradNoise3D(pHi + stepRight * 1.85);
            phiY = 0.80 * phiY + 0.20 * distGradNoise3D(pHi + stepUp * 1.85);
        }

        const float dPhiDx = (phiX - phi0) / eps;
        const float dPhiDy = (phiY - phi0) / eps;
        const float2 curl = float2(-dPhiDy, dPhiDx);
        const float nearSoften = lerp(0.55, 1.0, smoothstep(0.30, 1.60, tStep));
        const float distAtten = nearSoften / (1.0 + 0.08 * tStep);
        const float w = env * distAtten;
        curlSum += curl * w;
        envSum += w;
        dispEnvSum += w * saturate(length(curl) * 0.45);
    }

    if (envSum <= 1e-5)
    {
        return;
    }

    const float chordThickness = saturate((tExit - tEnter) / max(min(2.0 * halfUp, 2.2), 0.35));
    const float invSteps = 1.0 / float(stepCount);
    const float fade = p.params1.z;
    const float effStrength = p.params0.x * fade;
    const float safeAspect = max(aspect, 0.25);
    const float2 avgCurl = curlSum * invSteps;
    const float avgEnv = envSum * invSteps;

    outUvOffset += float2(avgCurl.x * 0.72 / safeAspect, avgCurl.y * 0.92) * (effStrength * chordThickness * 0.012);
    outDispersion += avgEnv * chordThickness * p.params0.w * fade;
    outRim += (dispEnvSum * invSteps) * chordThickness * p.params1.y * fade * 0.22;
}

void distEvalShockwave(const ShDistortionPrimitive p,
                       const float2 uv,
                       const float3 rayOrigin,
                       const float3 rayDir,
                       const float sceneDepth,
                       const float3 camRight,
                       const float3 camUp,
                       const float aspect,
                       inout float2 outUvOffset,
                       inout float outDispersion,
                       inout float outRim)
{
    const float3 center = p.posRadius.xyz;
    const float radius = max(p.posRadius.w, 1e-3);
    const float thickness = p.axisHeight.w > 1e-4 ? p.axisHeight.w : max(radius * 0.25, 0.15);
    const float rOuter = radius + 0.5 * thickness;
    const float rInner = max(radius - 0.75 * thickness, 0.0);
    const float3 oc = rayOrigin - center;
    const float camDist = length(oc);
    const float fade = p.params1.z;
    const float effStrength = p.params0.x * fade;
    const float safeAspect = max(aspect, 0.25);
    const float outsideBlend = smoothstep(rInner, rOuter * 1.15, camDist);

    if (outsideBlend < 0.999)
    {
        const float insideWeight = 1.0 - outsideBlend;
        const float2 centered = float2((uv.x - 0.5) * 2.0 * safeAspect, (uv.y - 0.5) * 2.0);
        const float radLen = length(centered);
        const float2 radialDirIn = radLen > 1e-4 ? (centered / radLen) : (float2)0.0;
        const float periphMask = smoothstep(0.18, 0.95, radLen);
        const float denom = max(0.45 * thickness, 0.2);
        const float shellWave = exp(-((camDist - radius) * (camDist - radius)) / (denom * denom));
        const float pulse = max(shellWave, 0.25 * saturate(1.0 - camDist / max(rOuter, 1e-3)));
        const float depthGate = saturate(sceneDepth / 0.35);
        const float amp = effStrength * pulse * periphMask * depthGate * insideWeight;

        outUvOffset += float2(radialDirIn.x / safeAspect, radialDirIn.y) * (amp * 0.030);
        outDispersion += amp * p.params0.w * 0.85;
        outRim += shellWave * periphMask * depthGate * p.params1.y * fade * insideWeight * 0.42;
    }

    if (outsideBlend <= 1e-4)
    {
        return;
    }

    const float b = dot(oc, rayDir);
    const float cOuter = dot(oc, oc) - rOuter * rOuter;
    const float discOuter = b * b - cOuter;
    if (discOuter <= 0.0)
    {
        return;
    }

    const float sqrtOuter = sqrt(discOuter);
    const float tOuterNear = -b - sqrtOuter;
    const float tOuterFar = -b + sqrtOuter;
    if (tOuterFar <= 0.0)
    {
        return;
    }

    const float tFront = max(tOuterNear, 0.0);
    if (sceneDepth <= tFront)
    {
        return;
    }

    const float depthFade = saturate((sceneDepth - tFront) / max(0.35 * thickness, 0.12));
    const float tClosest = clamp(-b, tFront, min(tOuterFar, sceneDepth));
    const float3 closestVec = oc + rayDir * tClosest;
    const float dClosest = length(closestVec);

    const float shellSpan = max(rOuter - rInner, 1e-3);
    const float u = clamp((rOuter - dClosest) / shellSpan, 0.0, 1.0);
    const float frontRise = smoothstep(0.0, 0.14, u);
    const float innerTaper = 1.0 - smoothstep(0.72, 1.0, u);
    const float friedlander = 2.1 * frontRise * (1.0 - u / 0.38) * exp(-2.2 * u) * innerTaper;
    const float compressionFront = saturate(friedlander);

    const float rimSin = clamp(dClosest / max(radius, 1e-4), 0.0, 1.0);
    const float ndotv = sqrt(max(0.0, 1.0 - rimSin * rimSin));
    const float fresnel = pow(1.0 - ndotv, 3.0);
    const float grazingFactor = lerp(0.55, 1.0, fresnel);

    const float wakeEnv = dClosest < radius
        ? (1.0 - smoothstep(0.65 * radius, radius, dClosest))
        : 0.0;
    if (abs(friedlander) <= 1e-4 && wakeEnv <= 1e-4)
    {
        return;
    }

    const float distAtten = 1.0 / (1.0 + 0.08 * tClosest);
    if (abs(friedlander) > 1e-4)
    {
        float2 centerUv;
        float centerClipW;
        const float2 radialAspect = distProjectWorldToUv(center, centerUv, centerClipW)
            ? float2((uv.x - centerUv.x) * safeAspect, uv.y - centerUv.y)
            : distDirectionToScreen(closestVec, camRight, camUp);
        const float rLen = length(radialAspect);
        const float2 radialDir = rLen > 1e-5 ? (radialAspect / rLen) : (float2)0.0;

        const float shellCoord = (dClosest - radius) / max(0.32 * thickness, 1e-3);
        const float rippleMod = p.params0.y > 1e-3
            ? (0.85 + 0.15 * sin(shellCoord * (3.14159 * p.params0.y) - globalUniform.time * p.params0.z * 4.0 + p.params1.w))
            : 1.0;
        const float waveAmp = friedlander * grazingFactor * depthFade * distAtten * rippleMod * outsideBlend;

        outUvOffset += float2(radialDir.x / safeAspect, radialDir.y) * (waveAmp * effStrength * 0.064);
        outDispersion += abs(waveAmp) * 1.15 * p.params0.w * fade * min(effStrength, 1.0);

        const float causticHighlight = compressionFront * (0.30 + 0.70 * fresnel);
        outRim += causticHighlight * depthFade * distAtten * p.params1.y * fade * outsideBlend * 0.50;
    }

    if (wakeEnv > 1e-4)
    {
        const float3 worldUp = distSafeNormalize(globalUniform.worldUpVector.xyz, float3(0.0, 0.0, 1.0));
        const float3 wakeCoord = closestVec * 2.2 - worldUp * (globalUniform.time * p.params0.z * 2.0) +
                                 p.params1.w * 7.3;
        const float wakeNx = distGradNoise3D(wakeCoord);
        const float wakeNy = distGradNoise3D(wakeCoord + float3(29.3, 13.7, 41.1));
        outUvOffset += float2(wakeNx / safeAspect, wakeNy) *
                       (effStrength * wakeEnv * depthFade * distAtten * outsideBlend * 0.018);
    }
}

void distEvalVortex(const ShDistortionPrimitive p,
                    const float2 uv,
                    const float3 rayOrigin,
                    const float3 rayDir,
                    const float sceneDepth,
                    const float3 camRight,
                    const float3 camUp,
                    const float aspect,
                    inout float2 outUvOffset,
                    inout float outDispersion,
                    inout float outRim)
{
    const float3 center = p.posRadius.xyz;
    const float radius = max(p.posRadius.w, 1e-3);
    const float height = max(p.axisHeight.w, 0.0);
    const float halfH = height > 1e-4 ? 0.5 * height : radius;
    const float boundR = height > 1e-4 ? length(float2(radius, halfH)) : radius;

    const float3 oc = rayOrigin - center;
    const float b = dot(oc, rayDir);
    const float c = dot(oc, oc) - boundR * boundR;
    const float disc = b * b - c;
    if (disc <= 0.0)
    {
        return;
    }

    const float sqrtDisc = sqrt(disc);
    const float tEnter = max(-b - sqrtDisc, 0.0);
    const float tExit = -b + sqrtDisc;
    if (tExit <= 0.0 || sceneDepth <= tEnter)
    {
        return;
    }

    const float depthFade = saturate((sceneDepth - tEnter) / max(boundR * 0.35, 0.12));
    const float tSample = clamp(-b, tEnter, min(tExit, sceneDepth));
    const float3 localPos = (rayOrigin + rayDir * tSample) - center;

    const float3 worldUp = distSafeNormalize(globalUniform.worldUpVector.xyz, float3(0.0, 0.0, 1.0));
    const float3 axis = distSafeNormalize(p.axisHeight.xyz, worldUp);
    const float axial = dot(localPos, axis);
    const float3 radialVec3 = localPos - axis * axial;
    const float radialDist = length(radialVec3);

    const float rNorm = height > 1e-4 ? (radialDist / radius) : (length(localPos) / radius);
    const float hNorm = height > 1e-4 ? (abs(axial) / halfH) : 0.0;
    const float axialEnv = height > 1e-4 ? pow(saturate(1.0 - hNorm * hNorm), 1.5) : 1.0;
    const float env = pow(saturate(1.0 - rNorm * rNorm), 2.0) * axialEnv;
    if (env <= 1e-4)
    {
        return;
    }

    const float safeAspect = max(aspect, 0.25);
    const float3 radialDir3 = radialDist > 1e-4 ? (radialVec3 / radialDist) : (float3)0.0;
    const float3 tangDir3 = radialDist > 1e-4 ? distSafeNormalize(cross(axis, radialDir3), (float3)0.0) : (float3)0.0;

    float2 centerUv;
    float centerClipW;
    const bool centerInFront = distProjectWorldToUv(center, centerUv, centerClipW);
    float2 swirlDir;
    float insideMask = 1.0;
    if (centerInFront)
    {
        const float2 screenRadial = float2((uv.x - centerUv.x) * safeAspect, uv.y - centerUv.y);
        const float srLen = length(screenRadial);
        const float2 srDir = srLen > 1e-5 ? (screenRadial / srLen) : (float2)0.0;
        const float2 stDir = float2(-srDir.y, srDir.x);

        const float2 swirlFrom3D = distDirectionToScreen(tangDir3, camRight, camUp) * 0.85
                                 - distDirectionToScreen(radialDir3, camRight, camUp) * 0.35;
        const float2 swirlScreen = stDir * 0.85 - srDir * 0.35;
        const float axisAlign = abs(dot(axis, rayDir));
        swirlDir = lerp(swirlFrom3D, swirlScreen, 0.35 + 0.65 * axisAlign);
    }
    else
    {
        const float2 centered = float2((uv.x - 0.5) * 2.0 * safeAspect, (uv.y - 0.5) * 2.0);
        const float cLen = length(centered);
        const float2 srDir = cLen > 1e-4 ? (centered / cLen) : (float2)0.0;
        const float2 stDir = float2(-srDir.y, srDir.x);
        swirlDir = stDir * 0.85 - srDir * 0.35;
        insideMask = smoothstep(0.12, 0.85, cLen) * saturate(sceneDepth / 0.35);
    }

    const float spiralPhase = (1.0 - rNorm) * (2.5 + p.params0.y * 4.0)
                            - globalUniform.time * p.params0.z * 3.0 + p.params1.w * 6.2831853;
    const float swirlWave = 0.72 + 0.28 * sin(spiralPhase);
    const float distAtten = 1.0 / (1.0 + 0.1 * tSample);
    const float fade = p.params1.z;
    const float amp = p.params0.x * fade * env * depthFade * distAtten * swirlWave * insideMask;

    outUvOffset += float2(swirlDir.x / safeAspect, swirlDir.y) * (amp * 0.012);
    outDispersion += abs(amp) * p.params0.w;

    const float vortexRim = exp(-(rNorm - 0.68) * (rNorm - 0.68) * 6.0) * env;
    outRim += vortexRim * depthFade * distAtten * p.params1.y * fade * insideMask * 0.4;
}

void distEvalUnderwaterWaves(const float2 uv,
                             const float aspect,
                             const float amplitude,
                             const float speed,
                             const float xMultiplier,
                             const float progress,
                             const float chromaticScale,
                             inout float2 outUvOffset,
                             inout float outDispersion)
{
    const float waveWeight = max(amplitude, 0.0) * saturate(progress);
    if (!(waveWeight > 0.0))
    {
        return;
    }

    const float safeAspect = max(aspect, 0.25);
    const float xMult = max(xMultiplier, 0.01);
    const float t = globalUniform.time * max(speed, 0.0) * 2.2;
    const float2 waveUv = float2((uv.x - 0.5) * safeAspect + 0.5, uv.y);

    const float p1 = waveUv.x * (9.0 * xMult) + waveUv.y * 6.5 + t * 1.1;
    const float p2 = waveUv.x * (-6.0 * xMult) + waveUv.y * 11.5 - t * 0.85;
    const float p3 = waveUv.x * (17.0 * xMult) - waveUv.y * 14.0 + t * 1.6 + 0.6 * sin(waveUv.y * 8.0 + t);

    const float dx = 0.50 * sin(p1) + 0.32 * cos(p2) + 0.18 * sin(p3);
    const float dy = 0.50 * cos(p1 * 0.93 + 0.7) + 0.32 * sin(p2 * 1.08 - 0.4) + 0.18 * cos(p3 * 1.15);

    const float2 edgeDist = min(uv, 1.0 - uv);
    const float edgeFade = smoothstep(0.0, 0.08, edgeDist.x) * smoothstep(0.0, 0.08, edgeDist.y);
    const float2 waveOffset = float2(dx * xMult / safeAspect, dy) * (waveWeight * edgeFade);

    outUvOffset += waveOffset;
    outDispersion += min(length(waveOffset) * 20.0, 0.25) * max(chromaticScale, 0.0);
}
#endif

#endif // DISTORTION_COMMON_HLSLI_
