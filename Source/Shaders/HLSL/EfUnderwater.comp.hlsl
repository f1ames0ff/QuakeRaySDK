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

#define DESC_SET_FRAMEBUFFERS 0
#define DESC_SET_GLOBAL_UNIFORM 1
#include "ShaderCommonHLSLFunc.hlsli"

[[vk::constant_id(0)]] const uint isSourcePing = 0;

#define EFFECT_SOURCE_IS_PING (isSourcePing != 0)
#include "EfCommon.hlsli"
#include "UnderwaterAtmosphere.hlsli"

struct EffectUnderwaterUniform_BT
{
    float4 control; // { blurStrength, particleIntensity, particleDensity, mediaKind (0=water, 1=acid) }
    float4 tint;    // { tintR, tintG, tintB, time }
};

[[vk::binding(0, 2)]] ConstantBuffer<EffectUnderwaterUniform_BT> params;

static const float2 kUnderwaterPoisson8[8] = {
    float2(-0.70710678,  0.70710678),
    float2( 0.70710678, -0.70710678),
    float2(-0.35355339, -0.35355339),
    float2( 0.35355339,  0.35355339),
    float2(-0.92387953, -0.38268343),
    float2( 0.92387953,  0.38268343),
    float2(-0.38268343,  0.92387953),
    float2( 0.38268343, -0.92387953),
};

float3 evalUnderwaterBlur(
    int2 pix,
    int2 upscaledSize,
    int2 renderSize,
    float2 uv,
    float3 centerColor,
    float waterDist,
    float sceneDist,
    bool isFirstPerson,
    bool exitedLiquid,
    bool isAcid,
    float blurStrength)
{
    if (isFirstPerson || !(waterDist > 0.5) || !(blurStrength > 1e-4))
    {
        return centerColor;
    }

    const float depthFactor = smoothstep(0.5, isAcid ? 5.5 : 10.0, waterDist);
    const float basePx = isAcid ? 2.0 : 1.3;
    const float resScale = float(upscaledSize.y) / 1080.0;
    const float blurRadiusPx = basePx * clamp(blurStrength, 0.0, 2.0) * depthFactor * resScale;
    if (!(blurRadiusPx > 0.15))
    {
        return centerColor;
    }

    const float2 invUpSize = 1.0 / max(float2(upscaledSize), float2(1.0, 1.0));
    const float2 halfTexel = 0.5 * invUpSize;
    const float rotAngle = underwaterIgn(float2(pix)) * 6.2831853;
    const float ca = cos(rotAngle);
    const float sa = sin(rotAngle);
    const float safeRefDist = max(sceneDist, 0.75);

    float3 accum = centerColor;
    float weightSum = 1.0;

    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        const float2 o = kUnderwaterPoisson8[i];
        const float2 rot = float2(o.x * ca - o.y * sa, o.x * sa + o.y * ca);
        const float2 tapUv = clamp(uv + rot * (blurRadiusPx * invUpSize), halfTexel, 1.0 - halfTexel);
        const int2 tapRenderPix = clamp(int2(tapUv * float2(renderSize)), int2(0, 0), max(renderSize - 1, int2(0, 0)));
        const int2 tapCbPix = getCheckerboardPix(tapRenderPix);

        const float tapQ2D = framebufQ2ViewDepth_Sampled.Load(int3(tapCbPix, 0)).x;
        const float tapDepthW = abs(framebufDepthWorld_Sampled.Load(int3(tapCbPix, 0)).x);
        const bool tapIsSky = !isfinite(tapDepthW) || tapDepthW <= 0.0 || tapDepthW > globalUniform.rayLength;
        bool tapIsFp = false;
        if (tapQ2D >= 0.0 && !tapIsSky)
        {
            const uint tapFlags = asuint(framebufSurfacePosition_Sampled.Load(int3(tapCbPix, 0)).w);
            tapIsFp = (tapFlags & (INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON |
                                   INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON_VIEWER)) != 0u;
        }
        if (tapIsFp)
        {
            continue;
        }

        const float tapDist = tapIsSky ? globalUniform.rayLength : tapDepthW;
        const float nearGuard = exitedLiquid ? 1.0 : smoothstep(0.25, 0.55, tapDist);
        const float relDelta = abs(tapDist - sceneDist) / safeRefDist;
        const float tapWeight = nearGuard / (1.0 + relDelta * relDelta * 1.5);
        if (tapWeight > 1e-4)
        {
            accum += effect_sampleFromSourceBilinear(tapUv) * tapWeight;
            weightSum += tapWeight;
        }
    }

    return accum / max(weightSum, 1e-4);
}

float3 evalUnderwaterParticleLayer(
    float3 camPos,
    float3 rayDir,
    float minDist,
    float maxDist,
    float cellSize,
    int maxSteps,
    float3 driftVel,
    float baseRadius,
    float spawnProb,
    bool isAcid,
    float time,
    float pixelAngularSize,
    uint media,
    float3 ambientBaseColor,
    float3 localShafts,
    float3 particleTint)
{
    if (!(maxDist > minDist + 0.05) || !(spawnProb > 1e-4))
    {
        return (float3)0.0;
    }

    const float invCellSize = 1.0 / cellSize;
    const float3 driftOffset = driftVel * time;
    const float3 driftedCam = camPos - driftOffset;
    const float3 startPos = driftedCam + rayDir * minDist;
    int3 cell = int3(floor(startPos * invCellSize));

    float3 extinction = (float3)0.0;
    if (media == MEDIA_TYPE_WATER)
    {
        extinction = -log(max(globalUniform.waterColorAndDensity.rgb, (float3)1e-6));
    }
    else if (media == MEDIA_TYPE_ACID)
    {
        extinction = -log(max(globalUniform.acidColorAndDensity.rgb, (float3)1e-6));
        extinction *= max(1.0, sqrt(max(globalUniform.acidColorAndDensity.a, 0.0)));
    }
    const float3 litMote =
        particleTint * (ambientBaseColor * (isAcid ? 1.35 : 1.15)) +
        localShafts * lerp((float3)1.0, particleTint * 2.2, 0.35) * (isAcid ? 0.60 : 0.72);
    const float maxPossibleR = max(baseRadius * 1.45 * 2.4, pixelAngularSize * maxDist * 0.65) + 0.08 * cellSize;
    const float maxPossibleRSq = maxPossibleR * maxPossibleR;

    const int3 stepDir = int3(
        rayDir.x >= 0.0 ? 1 : -1,
        rayDir.y >= 0.0 ? 1 : -1,
        rayDir.z >= 0.0 ? 1 : -1);

    const float3 invDir = float3(
        abs(rayDir.x) > 1e-6 ? (1.0 / rayDir.x) : 0.0,
        abs(rayDir.y) > 1e-6 ? (1.0 / rayDir.y) : 0.0,
        abs(rayDir.z) > 1e-6 ? (1.0 / rayDir.z) : 0.0);

    const float3 tDelta = float3(
        abs(rayDir.x) > 1e-6 ? (abs(invDir.x) * cellSize) : 1e9,
        abs(rayDir.y) > 1e-6 ? (abs(invDir.y) * cellSize) : 1e9,
        abs(rayDir.z) > 1e-6 ? (abs(invDir.z) * cellSize) : 1e9);

    const float3 boundaryIdx = float3(cell) + float3(
        rayDir.x >= 0.0 ? 1.0 : 0.0,
        rayDir.y >= 0.0 ? 1.0 : 0.0,
        rayDir.z >= 0.0 ? 1.0 : 0.0);

    float3 tNext = float3(
        abs(rayDir.x) > 1e-6 ? ((boundaryIdx.x * cellSize - driftedCam.x) * invDir.x) : 1e9,
        abs(rayDir.y) > 1e-6 ? ((boundaryIdx.y * cellSize - driftedCam.y) * invDir.y) : 1e9,
        abs(rayDir.z) > 1e-6 ? ((boundaryIdx.z * cellSize - driftedCam.z) * invDir.z) : 1e9);

    float3 layerAccum = (float3)0.0;
    float tCellEnter = minDist;

    [loop]
    for (int stepIdx = 0; stepIdx < maxSteps; ++stepIdx)
    {
        if (tCellEnter >= maxDist)
        {
            break;
        }

        const float3 h = underwaterHash33f(cell);
        if (h.x < spawnProb)
        {
            const float3 jitter = lerp((float3)0.18, (float3)0.82, h);
            const float3 baseWorld = (float3(cell) + jitter) * cellSize + driftOffset;
            const float3 toBase = baseWorld - camPos;
            const float tBase = dot(toBase, rayDir);
            const float dBasePerpSq = max(dot(toBase, toBase) - tBase * tBase, 0.0);

            if (tBase + maxPossibleR > minDist && tBase - maxPossibleR < maxDist &&
                dBasePerpSq < maxPossibleRSq)
            {
                const float phase = h.y * 6.2831853 + time * lerp(0.50, 1.25, h.z);
                const float3 wobble = 0.045 * float3(
                    sin(phase),
                    cos(phase * 1.13 + 1.07),
                    sin(phase * 0.79 + 2.41));
                const float3 cellPos = clamp(jitter + wobble, (float3)0.12, (float3)0.88);
                const float3 particleWorld = (float3(cell) + cellPos) * cellSize + driftOffset;
                const float3 toParticle = particleWorld - camPos;
                const float tHit = dot(toParticle, rayDir);

                if (tHit > minDist && tHit < maxDist)
                {
                    const float dPerpSq = max(dot(toParticle, toParticle) - tHit * tHit, 0.0);
                    const float sizeVar = lerp(0.55, 1.45, frac(h.y * 13.7));
                    const float physRadius = baseRadius * sizeVar;
                    const float nearBokeh = 1.0 + 1.4 * (1.0 - smoothstep(minDist, 1.15, tHit));
                    const float rEffective = max(physRadius * nearBokeh, pixelAngularSize * tHit * 0.65);

                    if (dPerpSq < rEffective * rEffective)
                    {
                        const float dNorm = sqrt(dPerpSq) / max(rEffective, 1e-6);
                        const float softInner = (nearBokeh > 1.15) ? 0.08 : 0.22;
                        float disc = 1.0 - smoothstep(softInner, 1.0, dNorm);
                        if (isAcid && h.z > 0.68)
                        {
                            const float rim = smoothstep(0.45, 0.85, dNorm) * (1.0 - smoothstep(0.85, 1.0, dNorm));
                            disc = lerp(disc, disc * 0.6 + rim * 0.9, 0.55);
                        }

                        const float rRatio = physRadius / max(rEffective, 1e-5);
                        const float areaConserve = min(rRatio * rRatio, 1.0);
                        const float nearFade = smoothstep(minDist, minDist + 0.42, tHit);
                        const float farFade = 1.0 - smoothstep(maxDist * 0.66, maxDist, tHit);
                        const float3 mediaTrans = exp(-tHit * extinction);
                        const float randBright = lerp(0.65, 1.35, frac(h.z * 19.3));

                        layerAccum += litMote * (disc * areaConserve * nearFade * farFade * randBright) * mediaTrans;
                    }
                }
            }
        }

        if (tNext.x < tNext.y && tNext.x < tNext.z)
        {
            tCellEnter = tNext.x;
            tNext.x += tDelta.x;
            cell.x += stepDir.x;
        }
        else if (tNext.y < tNext.z)
        {
            tCellEnter = tNext.y;
            tNext.y += tDelta.y;
            cell.y += stepDir.y;
        }
        else
        {
            tCellEnter = tNext.z;
            tNext.z += tDelta.z;
            cell.z += stepDir.z;
        }
    }

    return layerAccum;
}

groupshared float3 s_uwPart[9][9];
groupshared float s_uwPartDepth[9][9];

float3 evalUnderwaterParticlesAtSample(
    int2 samplePix,
    int2 upscaledSize,
    int2 renderSize,
    float2 invUpSize,
    bool isAcid,
    float particleIntensity,
    float particleDensity,
    out float outSampleWaterDist)
{
    const float2 uv = (float2(samplePix) + 0.5) * invUpSize;
    const int2 renderPix = clamp(int2(uv * float2(renderSize)), int2(0, 0), renderSize - 1);

    float waterDist = 0.0;
    float sceneDist = 0.0;
    bool isFirstPerson = false;
    bool exitedLiquid = false;
    computeUnderwaterDistance(renderPix, waterDist, sceneDist, isFirstPerson, exitedLiquid);

    if (isFirstPerson || !(waterDist > 0.25))
    {
        outSampleWaterDist = 0.0;
        return (float3)0.0;
    }

    outSampleWaterDist = waterDist;
    const float3 camPos = globalUniform.cameraPosition.xyz;
    const float3 rayDir = normalize(getRayDir(uv));
    const float3 rayDirUp = normalize(getRayDir(uv + float2(0.0, invUpSize.y)));
    const float pixelAngularSize = clamp(length(rayDirUp - rayDir), 1e-4, 0.05) * 2.0;
    const float3 worldUp = (dot(globalUniform.worldUpVector.xyz, globalUniform.worldUpVector.xyz) > 1e-4)
        ? normalize(globalUniform.worldUpVector.xyz)
        : float3(0.0, 0.0, 1.0);
    const float time = params.tint.w;

    const float3 mediumTint = underwaterMediumTint(isAcid ? MEDIA_TYPE_ACID : MEDIA_TYPE_WATER);
    const float3 moteTint = lerp(mediumTint * 1.9 + (float3)0.35, float3(0.88, 0.96, 1.0), isAcid ? 0.20 : 0.48) *
                            max(params.tint.rgb, (float3)0.0);

    const float3 sampleColor = effect_sampleFromSourceBilinear(uv);
    const float colorLuma = getLuminance(sampleColor);
    const float ambFactor = saturate(colorLuma * 2.4);
    const float3 ambientBaseColor = max(sampleColor * 0.45 + (float3)(colorLuma * 0.42), (float3)0.0) *
                                    lerp(0.25, 1.0, ambFactor);
    const float3 localShafts = max(framebufGodRaysFiltered_Sampled.Load(int3(renderPix, 0)).rgb, (float3)0.0);

    const uint media = isAcid ? MEDIA_TYPE_ACID : MEDIA_TYPE_WATER;
    const float densClamp = clamp(particleDensity, 0.0, 2.0);

    const float3 nearDrift = isAcid
        ? (float3(0.04, -0.03, 0.0) + worldUp * 0.24)
        : (float3(0.09, 0.05, 0.0) + worldUp * 0.02 * sin(time * 0.45));
    const float3 farDrift = isAcid
        ? (float3(-0.03, 0.05, 0.0) + worldUp * 0.09)
        : float3(-0.05, 0.06, 0.0);

    const float3 nearMotes = evalUnderwaterParticleLayer(
        camPos, rayDir, 0.25, min(waterDist, isAcid ? 6.0 : 7.5),
        0.55, 14, nearDrift, isAcid ? 0.0085 : 0.0055,
        saturate((isAcid ? 0.44 : 0.34) * densClamp),
        isAcid, time, pixelAngularSize, media, ambientBaseColor, localShafts, moteTint);

    const float3 farSnow = evalUnderwaterParticleLayer(
        camPos, rayDir, 1.0, min(waterDist, isAcid ? 11.0 : 18.0),
        1.25, 12, farDrift, isAcid ? 0.0110 : 0.0075,
        saturate((isAcid ? 0.56 : 0.42) * densClamp),
        isAcid, time, pixelAngularSize, media, ambientBaseColor, localShafts, moteTint);

    return (nearMotes + farSnow * 0.85) * clamp(particleIntensity, 0.0, 2.0);
}

[numthreads(COMPUTE_EFFECT_GROUP_SIZE_X, COMPUTE_EFFECT_GROUP_SIZE_Y, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID,
          uint3 groupID : SV_GroupID,
          uint3 groupThreadID : SV_GroupThreadID,
          uint groupIndex : SV_GroupIndex)
{
    const int2 upscaledSize = effect_getFramebufSize();
    if (any(upscaledSize <= int2(0, 0)))
    {
        return;
    }

    const int2 pix = int2(dispatchThreadID.xy);
    const bool inBounds = all(pix >= int2(0, 0)) && all(pix < upscaledSize);
    const float2 invUpSize = 1.0 / max(float2(upscaledSize), float2(1.0, 1.0));
    const int2 renderSize = int2(max((int)globalUniform.renderWidth, 1), max((int)globalUniform.renderHeight, 1));

    const bool isAcid = (params.control.w > 0.5);
    const float blurStrength = params.control.x;
    const float particleIntensity = params.control.y;
    const float particleDensity = params.control.z;
    const bool particlesEnabled =
        isfinite(particleIntensity) && isfinite(particleDensity) &&
        particleIntensity > 1e-4 && particleDensity > 1e-4;

    float waterDist = 0.0;
    float sceneDist = 0.0;
    bool isFirstPerson = false;
    bool exitedLiquid = false;
    float3 centerColor = (float3)0.0;
    float3 result = (float3)0.0;

    if (inBounds)
    {
        const float2 uv = (float2(pix) + 0.5) * invUpSize;
        const int2 renderPix = clamp(int2(uv * float2(renderSize)), int2(0, 0), renderSize - 1);
        computeUnderwaterDistance(renderPix, waterDist, sceneDist, isFirstPerson, exitedLiquid);
        centerColor = effect_sampleFromSourceBilinear(uv);
        result = evalUnderwaterBlur(
            pix, upscaledSize, renderSize, uv, centerColor,
            waterDist, sceneDist, isFirstPerson, exitedLiquid, isAcid, blurStrength);
    }

    if (particlesEnabled)
    {
        if (groupIndex < 81u)
        {
            const uint sx = groupIndex % 9u;
            const uint sy = groupIndex / 9u;
            const int2 samplePix = clamp(
                int2(groupID.xy) * 16 + int2((int)(sx * 2u), (int)(sy * 2u)),
                int2(0, 0), upscaledSize - 1);
            float sampleWaterDist = 0.0;
            const float3 samplePart = evalUnderwaterParticlesAtSample(
                samplePix, upscaledSize, renderSize, invUpSize,
                isAcid, particleIntensity, particleDensity, sampleWaterDist);
            s_uwPart[sy][sx] = samplePart;
            s_uwPartDepth[sy][sx] = sampleWaterDist;
        }
        GroupMemoryBarrierWithGroupSync();

        if (inBounds && !isFirstPerson && waterDist > 0.25)
        {
            const int hx = int(groupThreadID.x >> 1);
            const int hy = int(groupThreadID.y >> 1);
            const float fx = float(groupThreadID.x & 1u) * 0.5;
            const float fy = float(groupThreadID.y & 1u) * 0.5;
            const float invRefDepth = 1.0 / (max(waterDist, 0.5) * 0.25);

            float3 partSum = (float3)0.0;
            float wSum = 0.0;
            [unroll]
            for (int dy = 0; dy <= 1; dy++)
            {
                const float wy = (dy == 0) ? (1.0 - fy) : fy;
                [unroll]
                for (int dx = 0; dx <= 1; dx++)
                {
                    const float tapD = s_uwPartDepth[hy + dy][hx + dx];
                    if (!(tapD > 0.25))
                    {
                        continue;
                    }
                    const float wx = (dx == 0) ? (1.0 - fx) : fx;
                    const float rel = abs(tapD - waterDist) * invRefDepth;
                    const float depthW = 1.0 / (1.0 + rel * rel);
                    const float w = wx * wy * depthW;
                    partSum += s_uwPart[hy + dy][hx + dx] * w;
                    wSum += w;
                }
            }
            if (wSum > 1e-4)
            {
                result += min(partSum / wSum, (float3)1.25);
            }
        }
    }

    if (inBounds)
    {
        if (!all(isfinite(result)))
        {
            result = centerColor;
        }
        effect_storeToTarget(max(result, (float3)0.0), pix);
    }
}
