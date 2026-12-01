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
#include "ColorCompositing.hlsli"

struct EffectWaterDropsPush_BT
{
    float wetness;
    float elapsed;
    float intensity;
    float density;
    float flowSpeed;
    float tintR;
    float tintG;
    float tintB;
};

[[vk::push_constant]] ConstantBuffer<EffectWaterDropsPush_BT> push;

float wdHash12(float2 p)
{
    float3 p3 = frac(float3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return frac((p3.x + p3.y) * p3.z);
}

float2 wdHash22(float2 p)
{
    float3 p3 = frac(float3(p.xyx) * float3(0.1031, 0.1030, 0.0973));
    p3 += dot(p3, p3.yzx + 33.33);
    return frac((p3.xx + p3.yz) * p3.zy);
}

float wdTrackAnchor(float segIdx, float dropSeed)
{
    // Bounded persistence over ~2 segments plus irregular per-segment deflection.
    const float coarse = wdHash12(float2(floor(segIdx * 0.5), dropSeed * 0.31 + 1.9)) - 0.5;
    const float fine = wdHash12(float2(segIdx, dropSeed * 0.53 + 7.3)) - 0.5;
    return coarse * 0.14 + fine * 0.10;
}

float wdTrackOffset(float y, float dropSeed)
{
    const float segFreq = lerp(3.2, 5.4, wdHash12(float2(dropSeed, 1.7)));
    const float sy = y * segFreq + wdHash12(float2(dropSeed, 3.1)) * 17.0;
    const float seg = floor(sy);
    const float f = frac(sy);

    const float a0 = wdTrackAnchor(seg, dropSeed);
    const float a1 = wdTrackAnchor(seg + 1.0, dropSeed);

    // Mostly straight vertical run followed by a short smooth random lateral jog.
    const float jogStart = lerp(0.55, 0.80, wdHash12(float2(seg, dropSeed * 0.71 + 4.3)));
    const float jogWidth = lerp(0.14, 0.24, wdHash12(float2(seg, dropSeed * 0.91 + 9.7)));
    const float jogEnd = min(jogStart + jogWidth, 0.99);
    const float t = smoothstep(jogStart, jogEnd, f);

    // Subtle aperiodic glass-roughness micro-deviation.
    const float microSy = y * 14.0 + dropSeed * 5.7;
    const float microSeg = floor(microSy);
    const float microF = frac(microSy);
    const float microT = microF * microF * (3.0 - 2.0 * microF);
    const float m0 = wdHash12(float2(microSeg, dropSeed + 19.3)) - 0.5;
    const float m1 = wdHash12(float2(microSeg + 1.0, dropSeed + 19.3)) - 0.5;
    const float micro = lerp(m0, m1, microT) * 0.022;

    return lerp(a0, a1, t) + micro;
}

void wdStickSlip(float phase, out float outPos, out float outVel)
{
    const float k = floor(phase);
    const float f = frac(phase);
    // Slow cling/creep [0, 0.48], brisk gravity surge [0.48, 0.94], settle [0.94, 1.0].
    const float slip = smoothstep(0.48, 0.94, f);
    outPos = k + f * 0.16 + slip * 0.84;
    const float u = saturate((f - 0.48) / (0.94 - 0.48));
    const float dSlip = 6.0 * u * (1.0 - u);
    outVel = saturate(0.10 + 0.90 * dSlip / 1.5);
}

struct DropletLayerResult
{
    float2 normal;
    float mask;
    float wipe;
};

DropletLayerResult evalTricklingLayer(float2 p,
                                      float2 grid,
                                      float flowTime,
                                      float wetness,
                                      float dropScale,
                                      float seedOffset,
                                      float presenceThresh)
{
    DropletLayerResult outRes;
    outRes.normal = (float2)0.0;
    outRes.mask = 0.0;
    outRes.wipe = 0.0;

    const float2 cellSize = 1.0 / grid;
    const float colCoord = p.x * grid.x + seedOffset * 1.37;
    const float baseCol = floor(colCoord);

    [unroll]
    for (int dx = -1; dx <= 1; ++dx)
    {
        const float colId = baseCol + float(dx);
        const float2 colRnd = wdHash22(float2(colId, seedOffset * 17.3 + 5.1));
        const float colSpeed = lerp(0.75, 1.32, colRnd.x);

        const float scrolledY = (p.y + seedOffset * 0.19) * grid.y - flowTime * colSpeed;
        const float baseRow = floor(scrolledY);

        [unroll]
        for (int dy = -1; dy <= 3; ++dy)
        {
            const float rowId = baseRow + float(dy);
            const float2 cellRnd = wdHash22(float2(colId + 3.7, rowId + 9.1) + seedOffset * 13.0);

            const float presence = step(presenceThresh, cellRnd.x);
            const float lifeThresh = 0.06 + 0.58 * cellRnd.y;
            const float dryFade = smoothstep(lifeThresh, min(lifeThresh + 0.24, 1.0), wetness);
            const float active = presence * dryFade;
            if (active <= 1e-4)
            {
                continue;
            }

            const float dropSeed = colId * 19.7 + rowId * 7.3 + seedOffset * 11.1;

            // Asymmetric C1 stick-slip motion inside the falling frame (strictly monotonic downward, no wrap pops).
            const float surgeRate = lerp(0.55, 0.95, wdHash12(float2(dropSeed, 17.1)));
            const float surgePhase = cellRnd.x * 13.7 + flowTime * colSpeed * surgeRate;
            float slipPos = 0.0;
            float surgeFactor = 0.0;
            wdStickSlip(surgePhase, slipPos, surgeFactor);
            const float stickSlipOffset = (slipPos - surgePhase) * 0.95;

            const float dropCenterYScroll = rowId + 0.5 + stickSlipOffset;
            const float dropScreenY = (dropCenterYScroll + flowTime * colSpeed) * cellSize.y - seedOffset * 0.19;

            const float wiggle = wdTrackOffset(dropScreenY, dropSeed);
            const float jitterX = (cellRnd.y - 0.5) * 0.34;
            const float dropCenterX = (colId + 0.5 + jitterX + wiggle - seedOffset * 1.37) * cellSize.x;

            const float2 delta = p - float2(dropCenterX, dropScreenY);
            const float baseRadius = lerp(0.085, 0.155, cellRnd.x) * cellSize.x * dropScale * (0.45 + 0.55 * dryFade);

            // Asymmetric pear/teardrop stretch: heavy bottom (+y), tapered tail (-y) when surging.
            const float tailStretch = (delta.y < 0.0) ? (1.35 + 1.15 * surgeFactor) : 0.92;
            const float2 tearDelta = float2(delta.x / max(1.0 - saturate(-delta.y / max(baseRadius * 3.0, 1e-4)) * 0.24, 0.55),
                                            delta.y / tailStretch);
            const float tearDist = length(tearDelta);
            if (tearDist < baseRadius)
            {
                const float rNorm = tearDist / max(baseRadius, 1e-5);
                const float body = smoothstep(1.0, 0.15, rNorm);
                const float domeZ = sqrt(max(1.0 - rNorm * rNorm, 0.05));
                const float2 grad = tearDelta / max(baseRadius * domeZ, 1e-4);
                outRes.normal += grad * (body * active * 1.15);
                outRes.mask = max(outRes.mask, body * active);
            }

            // Wiping channel + static trailing micro-beads anchored to screenY (do not scroll with grid).
            const float localWiggle = wdTrackOffset(p.y, dropSeed);
            const float localTrackX = (colId + 0.5 + jitterX + localWiggle - seedOffset * 1.37) * cellSize.x;
            const float trackDx = p.x - localTrackX;
            const float distBehind = dropScreenY - p.y;
            const float trailLength = cellSize.y * lerp(1.35, 2.05, cellRnd.y);

            if (distBehind > 0.0 && distBehind < trailLength)
            {
                const float trailT = saturate(distBehind / max(trailLength, 1e-4));
                const float trailFade = pow(1.0 - trailT, 0.72) * smoothstep(0.0, baseRadius * 0.75, distBehind);
                const float wipeR = baseRadius * lerp(1.15, 0.60, trailT);
                const float wipe = smoothstep(wipeR * 1.35, wipeR * 0.15, abs(trackDx)) * trailFade * active;
                outRes.wipe = max(outRes.wipe, wipe);

                // Translucent wet-streak meniscus ribbon left in the droplet's wake.
                const float streakR = baseRadius * lerp(0.42, 0.16, trailT);
                if (abs(trackDx) < streakR)
                {
                    const float sNorm = abs(trackDx) / max(streakR, 1e-5);
                    const float sMask = smoothstep(1.0, 0.15, sNorm) * trailFade * active;
                    outRes.normal += float2(trackDx / max(streakR, 1e-4), -0.08 * (1.0 - sNorm)) * (sMask * 0.42);
                    outRes.mask = max(outRes.mask, sMask * 0.55);
                }

                // Trailing micro-beads anchored cleanly to glass coordinates.
                const float beadFreq = grid.y * 9.0;
                const float beadCoordY = p.y * beadFreq + seedOffset * 23.0;
                const float beadRow = floor(beadCoordY);
                const float2 beadRnd = wdHash22(float2(colId * 7.3, beadRow + seedOffset * 41.0));
                if (beadRnd.x > 0.40)
                {
                    const float beadCenterY = ((beadRow + 0.25 + 0.5 * beadRnd.y) - seedOffset * 23.0) / beadFreq;
                    const float beadTrackX =
                        (colId + 0.5 + jitterX + wdTrackOffset(beadCenterY, dropSeed) - seedOffset * 1.37) * cellSize.x;
                    const float beadDist = length(p - float2(beadTrackX, beadCenterY));
                    const float beadRad = baseRadius * lerp(0.18, 0.34, beadRnd.y) * lerp(1.0, 0.45, trailT);
                    if (beadDist < beadRad)
                    {
                        const float bNorm = beadDist / max(beadRad, 1e-5);
                        const float bMask = smoothstep(1.0, 0.2, bNorm) * trailFade * active;
                        const float2 bGrad = (p - float2(beadTrackX, beadCenterY)) / max(beadRad, 1e-4);
                        outRes.normal += bGrad * (bMask * 0.75);
                        outRes.mask = max(outRes.mask, bMask * 0.78);
                    }
                }
            }
        }
    }

    return outRes;
}

DropletLayerResult evalMicroCondensation(float2 p, float gridScale, float wetness, float wipeMask, float filmMask)
{
    DropletLayerResult outRes;
    outRes.normal = (float2)0.0;
    outRes.mask = 0.0;
    outRes.wipe = 0.0;

    const float mistWet = smoothstep(0.16, 0.86, wetness) * filmMask * saturate(1.0 - wipeMask * 0.92);
    if (mistWet <= 1e-4)
    {
        return outRes;
    }

    const float2 grid = float2(18.0, 18.0) * gridScale;
    const float2 st = p * grid;
    const float2 id = floor(st);
    const float2 gv = frac(st) - 0.5;
    const float2 rnd = wdHash22(id + float2(19.3, 47.7));

    if (rnd.x > 0.78)
    {
        const float2 offset = (rnd - 0.5) * 0.45;
        const float2 d = gv - offset;
        const float dryFade = smoothstep(0.15 + 0.45 * rnd.y, min(0.35 + 0.45 * rnd.y, 1.0), wetness);
        const float r = lerp(0.10, 0.22, rnd.y) * (0.4 + 0.6 * dryFade);
        const float dist = length(d);
        if (dist < r)
        {
            const float rn = dist / max(r, 1e-5);
            const float m = smoothstep(1.0, 0.25, rn) * mistWet * dryFade;
            outRes.normal = (d / max(r, 1e-4)) * (m * 0.40);
            outRes.mask = m * 0.45;
        }
    }

    return outRes;
}

[numthreads(COMPUTE_EFFECT_GROUP_SIZE_X, COMPUTE_EFFECT_GROUP_SIZE_Y, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const int2 pix = int2(dispatchThreadID.x, dispatchThreadID.y);
    if (!effect_isPixValid(pix))
    {
        return;
    }

    const float wetness = saturate(isfinite(push.wetness) ? push.wetness : 0.0);
    const float intensity = isfinite(push.intensity) ? clamp(push.intensity, 0.0, 2.0) : 0.0;
    if (wetness <= 1e-4 || intensity <= 1e-4)
    {
        effect_storeToTarget(effect_sampleFromSourceBilinear(effect_getFramebufUV(pix)), pix);
        return;
    }

    const float elapsed = isfinite(push.elapsed) ? max(push.elapsed, 0.0) : 0.0;
    const float density = isfinite(push.density) ? clamp(push.density, 0.25, 2.0) : 1.0;
    const float flowSpeed = isfinite(push.flowSpeed) ? clamp(push.flowSpeed, 0.1, 3.0) : 1.0;
    const float3 safeTint = all(isfinite(float3(push.tintR, push.tintG, push.tintB)))
        ? clamp(float3(push.tintR, push.tintG, push.tintB), (float3)0.0, (float3)2.0)
        : float3(1.0, 1.0, 1.0);

    const int2 size = effect_getFramebufSize();
    const float2 invSize = 1.0 / max(float2(size), (float2)1.0);
    const float aspect = float(size.x) / max(float(size.y), 1.0);
    const float2 uv = (float2(pix) + 0.5) * invSize;
    const float2 p = float2((uv.x - 0.5) * aspect, uv.y - 0.5);

    const float3 rawCamUp = getColumn(globalUniform.invView, 1).xyz;
    const float3 rawWorldUp = globalUniform.worldUpVector.xyz;
    const bool validTilt = dot(rawCamUp, rawCamUp) > 1e-6 && dot(rawWorldUp, rawWorldUp) > 1e-6;
    const float3 camUp = validTilt ? normalize(rawCamUp) : float3(0.0, 0.0, 1.0);
    const float3 worldUp = validTilt ? normalize(rawWorldUp) : float3(0.0, 0.0, 1.0);
    const float gravScale = lerp(0.32, 1.0, saturate(abs(dot(camUp, worldUp))));

    const float centerDist = length(float2(p.x * 0.72, p.y));
    const float filmMask = smoothstep(0.08, 0.48, centerDist);
    const float dropScale = lerp(0.58, 1.15, smoothstep(0.05, 0.42, centerDist));
    const float flowTime = elapsed * flowSpeed * gravScale;

    const DropletLayerResult layerA =
        evalTricklingLayer(p, float2(4.2, 1.55) * density, flowTime * 0.78, wetness, dropScale, 0.0, 0.48);
    const DropletLayerResult layerB =
        evalTricklingLayer(p + float2(0.13, -0.07), float2(7.2, 2.35) * density, flowTime * 0.52, wetness, dropScale * 0.92, 3.7, 0.62);

    const float combinedWipe = max(layerA.wipe, layerB.wipe);
    const DropletLayerResult layerC =
        evalMicroCondensation(p, density, wetness, combinedWipe, filmMask);

    const float2 dropNormal = layerA.normal + layerB.normal * 0.82 + layerC.normal * 0.65;
    const float dropMask = max(max(layerA.mask, layerB.mask), layerC.mask);

    // Inverted convex-lens refraction proportional to optical intensity & droplet thickness.
    const float2 uvDelta = float2(-dropNormal.x / max(aspect, 1e-4), -dropNormal.y) * (0.026 * intensity);
    const float2 halfTexel = 0.5 * invSize;
    const float2 refractUv = clamp(uv + uvDelta, halfTexel, 1.0 - halfTexel);

    float3 refracted;
    if (dropMask > 1e-3 && dot(uvDelta, uvDelta) > 1e-9)
    {
        const float2 uvR = clamp(uv + uvDelta * 1.06, halfTexel, 1.0 - halfTexel);
        const float2 uvB = clamp(uv + uvDelta * 0.94, halfTexel, 1.0 - halfTexel);
        refracted.r = effect_sampleFromSourceBilinear(uvR).r;
        refracted.g = effect_sampleFromSourceBilinear(refractUv).g;
        refracted.b = effect_sampleFromSourceBilinear(uvB).b;
    }
    else
    {
        refracted = effect_sampleFromSourceBilinear(uv);
    }

    // Initial surface water sheet softly blurs lens periphery until wiped clean or dried.
    const float sheetWet = smoothstep(0.38, 0.95, wetness) * filmMask * saturate(1.0 - combinedWipe * 0.95);
    if (sheetWet > 1e-3 && dropMask < 0.95)
    {
        const float2 blurStep = invSize * (3.5 * intensity);
        const float3 blurSample =
            (effect_sampleFromSourceBilinear(refractUv + float2( blurStep.x,  blurStep.y)) +
             effect_sampleFromSourceBilinear(refractUv + float2(-blurStep.x,  blurStep.y)) +
             effect_sampleFromSourceBilinear(refractUv + float2( blurStep.x, -blurStep.y)) +
             effect_sampleFromSourceBilinear(refractUv + float2(-blurStep.x, -blurStep.y)) +
             refracted) * 0.2;
        refracted = lerp(refracted, blurSample, sheetWet * 0.62 * (1.0 - dropMask));
    }

    // Physically grounded upper meniscus shade & lower caustic Fresnel rim (black remains zero).
    const float upperShade = 1.0 - 0.14 * saturate(-dropNormal.y) * dropMask;
    const float rimFactor = pow(saturate(length(dropNormal) * 0.55), 2.0) * dropMask * intensity;
    const float3 tintedOptics = lerp((float3)1.0, safeTint, saturate(dropMask * 0.65 + sheetWet * 0.45));
    float3 result = refracted * upperShade * tintedOptics * (1.0 + rimFactor * 0.28);

    if (!all(isfinite(result)))
    {
        result = effect_sampleFromSourceBilinear(uv);
    }
    effect_storeToTarget(max(result, (float3)0.0), pix);
}
