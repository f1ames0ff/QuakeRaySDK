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

#define MAX_SCREEN_LIQUID_DROPS 64u

struct EffectLiquidLayerUniform_BT
{
    float4 pack0; // { activeFlag, elapsed, intensity, density }
    float4 pack1; // { flowSpeed, tintR, tintG, tintB }
};

struct EffectScreenDropUniform_BT
{
    float4 posAndRadius; // { x, y, radius, trailLength }
    float4 params;       // { seed, surge, kindFloat, wiggleAmp }
};

struct EffectWaterDropsUniform_BT
{
    EffectLiquidLayerUniform_BT water;
    EffectLiquidLayerUniform_BT acidEmerge;
    float4                      bloodMeta;      // { intensity, tintR, tintG, tintB }
    float4                      acidSplashMeta; // { intensity, tintR, tintG, tintB }
    uint4                       counts;         // { dropCount, 0, 0, 0 }
    float4                      gravityMeta;    // { dirX, dirY, 0, 0 }
    EffectScreenDropUniform_BT  drops[MAX_SCREEN_LIQUID_DROPS];
};

[[vk::binding(0, 2)]] ConstantBuffer<EffectWaterDropsUniform_BT> params;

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

    const float jogStart = lerp(0.55, 0.80, wdHash12(float2(seg, dropSeed * 0.71 + 4.3)));
    const float jogWidth = lerp(0.14, 0.24, wdHash12(float2(seg, dropSeed * 0.91 + 9.7)));
    const float jogEnd = min(jogStart + jogWidth, 0.99);
    const float t = smoothstep(jogStart, jogEnd, f);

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
    const float slip = smoothstep(0.48, 0.94, f);
    outPos = k + f * 0.16 + slip * 0.84;
    const float u = saturate((f - 0.48) / (0.94 - 0.48));
    const float dSlip = 6.0 * u * (1.0 - u);
    outVel = saturate(0.10 + 0.90 * dSlip / 1.5);
}

struct DropletLayerResult
{
    float2 normal;
    float  mask;
    float  wipe;
};

struct EvaluatedLiquidSurface
{
    float2 normal;
    float  dropMask;
    float  combinedWipe;
    float  sheetWet;
};

void evalDropletWithWake(float2 p,
                         float2 flowDir,
                         float baseX,
                         float dropScreenY,
                         float baseRadius,
                         float trailLength,
                         float wipeLength,
                         float dropSeed,
                         float surgeFactor,
                         float wiggleAmp,
                         float streakWeight,
                         float beadFreq,
                         float colKey,
                         float seedSalt,
                         inout DropletLayerResult ioRes)
{
    const float2 downAxis = flowDir;
    const float2 rightAxis = float2(downAxis.y, -downAxis.x);
    const float2 dropPos = float2(baseX, dropScreenY);
    const float2 rel = p - dropPos;
    const float localX = dot(rel, rightAxis);
    const float localY = dot(rel, downAxis);

    const float maxBack = max(trailLength, wipeLength);
    const float maxReachX = baseRadius * 1.60 + wiggleAmp * 0.30 + 1e-4;
    if (abs(localX) > maxReachX || localY > baseRadius * 1.35 ||
        localY < -maxBack - baseRadius * 1.35)
    {
        return;
    }

    const float headPathCoord = dot(dropPos, downAxis);
    const float pxPathCoord = dot(p, downAxis);
    const float wiggle = wdTrackOffset(headPathCoord, dropSeed) * wiggleAmp;
    const float2 delta = float2(localX - wiggle, localY);

    // Asymmetric pear/teardrop head: heavy bottom (+downAxis), graceful elongated neck (-downAxis) when surging.
    const float tailStretch = (delta.y < 0.0) ? (1.45 + 1.15 * surgeFactor) : 0.92;
    const float2 tearDelta = float2(delta.x / max(1.0 - saturate(-delta.y / max(baseRadius * 3.0, 1e-4)) * 0.24, 0.55),
                                    delta.y / tailStretch);
    const float tearDist = length(tearDelta);
    ioRes.wipe = max(ioRes.wipe, smoothstep(1.05, 0.35, tearDist / max(baseRadius, 1e-5)));

    float headBody = 0.0;
    if (tearDist < baseRadius)
    {
        const float rNorm = tearDist / max(baseRadius, 1e-5);
        headBody = smoothstep(1.0, 0.15, rNorm);
        const float domeZ = sqrt(max(1.0 - rNorm * rNorm, 0.05));
        const float2 gradLocal = tearDelta / max(baseRadius * domeZ, 1e-4);
        ioRes.normal += (rightAxis * gradLocal.x + downAxis * gradLocal.y) * (headBody * 1.15);
        ioRes.mask = max(ioRes.mask, headBody);
    }

    const float distBehind = -localY;
    if (wipeLength > 1e-4 && distBehind > 0.0 && distBehind < wipeLength)
    {
        const float localTrackX = wdTrackOffset(pxPathCoord, dropSeed) * wiggleAmp;
        const float trackDx = localX - localTrackX;
        const float pathFrac = saturate(1.0 - distBehind / max(wipeLength, 1e-4));
        const float wipeR = baseRadius * lerp(0.72, 1.18, pathFrac);
        const float wipeStrength = lerp(0.84, 1.0, pathFrac);
        const float wipe = smoothstep(wipeR * 1.24, wipeR * 0.42, abs(trackDx)) * wipeStrength;
        ioRes.wipe = max(ioRes.wipe, wipe);
    }

    if (trailLength > 1e-4 && distBehind > 0.0 && distBehind < trailLength)
    {
        const float trailT = saturate(distBehind / max(trailLength, 1e-4));
        const float headJoin = smoothstep(0.0, baseRadius * 0.80, distBehind);
        const float trailFade = pow(1.0 - trailT, 0.82) * headJoin;
        const float localTrackX = wdTrackOffset(pxPathCoord, dropSeed) * wiggleAmp;
        const float trackDx = localX - localTrackX;

        const float streakR = baseRadius * lerp(0.46, 0.16, trailT) * streakWeight;
        if (abs(trackDx) < streakR)
        {
            const float sNorm = abs(trackDx) / max(streakR, 1e-5);
            const float sMask = smoothstep(1.0, 0.15, sNorm) * trailFade;
            const float normalBlend = saturate(1.0 - headBody * 0.72);
            const float2 streakNormLocal = float2(trackDx / max(streakR, 1e-4), -0.08 * (1.0 - sNorm));
            ioRes.normal += (rightAxis * streakNormLocal.x + downAxis * streakNormLocal.y) * (sMask * 0.42 * normalBlend);
            ioRes.mask = max(ioRes.mask, min(sMask * 0.56 * streakWeight, 0.85));
        }

        // Trailing micro-beads anchored cleanly to glass coordinates.
        const float beadCoordY = pxPathCoord * beadFreq + seedSalt * 23.0;
        const float beadRow = floor(beadCoordY);
        const float2 beadRnd = wdHash22(float2(colKey * 7.3, beadRow + seedSalt * 41.0));
        if (beadRnd.x > 0.44)
        {
            const float beadCenterPath = ((beadRow + 0.25 + 0.5 * beadRnd.y) - seedSalt * 23.0) / beadFreq;
            const float beadDistBehind = headPathCoord - beadCenterPath;
            if (beadDistBehind > baseRadius * 0.85 && beadDistBehind < trailLength)
            {
                const float bt = saturate(beadDistBehind / max(trailLength, 1e-4));
                const float bFade = pow(1.0 - bt, 0.82);
                const float beadTrackX = wdTrackOffset(beadCenterPath, dropSeed) * wiggleAmp;
                const float2 beadDelta = float2(localX - beadTrackX, pxPathCoord - beadCenterPath);
                const float beadDist = length(beadDelta);
                const float beadRad = baseRadius * lerp(0.18, 0.32, beadRnd.y) * lerp(1.0, 0.45, bt);
                if (beadDist < beadRad)
                {
                    const float bNorm = beadDist / max(beadRad, 1e-5);
                    const float bMask = smoothstep(1.0, 0.20, bNorm) * bFade;
                    const float2 bGradLocal = beadDelta / max(beadRad, 1e-4);
                    ioRes.normal += (rightAxis * bGradLocal.x + downAxis * bGradLocal.y) * (bMask * 0.75);
                    ioRes.mask = max(ioRes.mask, bMask * 0.72);
                }
            }
        }
    }
}

DropletLayerResult evalDrainingGridLayer(float2 p,
                                         float2 grid,
                                         float flowTime,
                                         float dropScale,
                                         float seedOffset,
                                         float presenceThresh,
                                         float streakWeight,
                                         float maxExtent,
                                         bool enableCondensation)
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
        const float colSpeed = lerp(0.54, 0.78, colRnd.x); // screen-heights / sec

        if (!enableCondensation)
        {
            const float approxScrolledY = (p.y + seedOffset * 0.19 - flowTime * colSpeed) * grid.y;
            const float baseRow = floor(approxScrolledY);

            [unroll]
            for (int dy = -2; dy <= 2; ++dy)
            {
                const float rowId = baseRow + float(dy);
                const float dropStartY = (rowId + 0.5) * cellSize.y - seedOffset * 0.19;
                // Strictly finite initial droplet set at t=0: zero new drops spawn from above.
                if (dropStartY < -maxExtent || dropStartY > maxExtent)
                {
                    continue;
                }

                const float2 cellRnd = wdHash22(float2(colId + 3.7, rowId + 9.1) + seedOffset * 13.0);
                if (cellRnd.x < presenceThresh)
                {
                    continue;
                }

                const float dropSeed = colId * 19.7 + rowId * 7.3 + seedOffset * 11.1;
                const float surgeRate = lerp(0.65, 1.05, wdHash12(float2(dropSeed, 17.1)));
                const float basePhase = cellRnd.x * 13.7;
                float slipStart = 0.0;
                float velStart = 0.0;
                wdStickSlip(basePhase, slipStart, velStart);
                float slipNow = 0.0;
                float surgeFactor = 0.0;
                wdStickSlip(basePhase + flowTime * surgeRate, slipNow, surgeFactor);

                const float travelled = max((slipNow - slipStart) * (colSpeed / max(surgeRate, 1e-4)), 0.0);
                const float dropScreenY = dropStartY + travelled;

                const float jitterX = (cellRnd.y - 0.5) * 0.34;
                const float baseX = (colId + 0.5 + jitterX - seedOffset * 1.37) * cellSize.x;
                const float baseRadius = lerp(0.085, 0.155, cellRnd.x) * cellSize.x * dropScale;
                const float maxTrail = min(cellSize.y * lerp(0.80, 1.25, cellRnd.y), 0.55);
                const float actualTrail = min(travelled * 0.95, maxTrail);

                // Exit off bottom edge completely: once head + wake clear +(maxExtent - 0.02), zero contribution.
                if (dropScreenY - actualTrail > maxExtent - 0.02)
                {
                    continue;
                }

                evalDropletWithWake(p, float2(0.0, 1.0), baseX, dropScreenY, baseRadius, actualTrail, actualTrail,
                                    dropSeed, surgeFactor, cellSize.x, streakWeight, grid.y * 9.0, colId, seedOffset, outRes);
            }
            continue;
        }

        const float topRow = min(floor((p.y + 0.08 + seedOffset * 0.19) * grid.y),
                                 ceil((maxExtent + seedOffset * 0.19) * grid.y));
        [loop]
        for (int step = 0; step < 8; ++step)
        {
            const float rowId = topRow - float(step);
            const float dropStartY = (rowId + 0.5) * cellSize.y - seedOffset * 0.19;
            if (dropStartY < -maxExtent)
            {
                break;
            }
            if (dropStartY > maxExtent)
            {
                continue;
            }

            const float2 cellRnd = wdHash22(float2(colId + 3.7, rowId + 9.1) + seedOffset * 13.0);
            if (cellRnd.x < presenceThresh)
            {
                continue;
            }

            const float dropSeed = colId * 19.7 + rowId * 7.3 + seedOffset * 11.1;
            const float surgeRate = lerp(0.65, 1.05, wdHash12(float2(dropSeed, 17.1)));
            const float basePhase = cellRnd.x * 13.7;
            float slipStart = 0.0;
            float velStart = 0.0;
            wdStickSlip(basePhase, slipStart, velStart);

            const float clingDelay = lerp(0.06, 0.68, cellRnd.y);
            const float slideTime = max(flowTime - clingDelay, 0.0);
            const float accGrow = lerp(0.58, 1.0, saturate(flowTime / max(clingDelay, 0.05)));
            float slipNow = 0.0;
            float surgeFactor = 0.0;
            wdStickSlip(basePhase + slideTime * surgeRate, slipNow, surgeFactor);

            const float travelled = max((slipNow - slipStart) * (colSpeed / max(surgeRate, 1e-4)), 0.0)
                                  + 0.12 * colSpeed * slideTime * slideTime;
            const float sweepGrow = 1.0 + 0.55 * saturate(travelled / 0.80);
            const float jitterX = (cellRnd.y - 0.5) * 0.34;
            const float baseX = (colId + 0.5 + jitterX - seedOffset * 1.37) * cellSize.x;
            const float baseRadius = lerp(0.085, 0.155, cellRnd.x) * cellSize.x * dropScale;
            const float curRadius = baseRadius * accGrow * sweepGrow;
            const float dropScreenY = dropStartY + travelled;
            const float maxTrail = min(cellSize.y * lerp(0.80, 1.25, cellRnd.y), 0.55);
            const float actualTrail = min(travelled * 0.92, maxTrail);

            if (dropScreenY - actualTrail > maxExtent + 0.04)
            {
                if (p.y >= dropStartY)
                {
                    const float localTrackX = wdTrackOffset(p.y, dropSeed) * cellSize.x;
                    const float trackDx = (p.x - baseX) - localTrackX;
                    const float wipeR = curRadius * 0.95;
                    outRes.wipe = max(outRes.wipe, smoothstep(wipeR * 1.24, wipeR * 0.42, abs(trackDx)) * 0.85);
                }
                continue;
            }

            evalDropletWithWake(p, float2(0.0, 1.0), baseX, dropScreenY, curRadius, actualTrail, travelled,
                                dropSeed, surgeFactor, cellSize.x, streakWeight, grid.y * 9.0, colId, seedOffset, outRes);
        }
    }

    return outRes;
}

DropletLayerResult evalDrainingMicroCondensation(float2 p, float gridScale, float flowTime, float wipeMask, float filmMask, float maxExtent)
{
    DropletLayerResult outRes;
    outRes.normal = (float2)0.0;
    outRes.mask = 0.0;
    outRes.wipe = 0.0;

    const float mistMask = filmMask * saturate(1.0 - wipeMask * 0.92);
    if (mistMask <= 1e-4)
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
        // Downward drainage sweeps top-to-bottom shrinking individual micro-bead radius to 0 (no opacity fade).
        const float drainProgress = saturate((flowTime * 0.58 - (p.y + maxExtent + 0.02) * 0.65 - rnd.y * 0.35) / 0.25);
        const float r = lerp(0.10, 0.22, rnd.y) * (1.0 - drainProgress);
        const float dist = length(d);
        if (r > 1e-4 && dist < r)
        {
            const float rn = dist / max(r, 1e-5);
            const float m = smoothstep(1.0, 0.22, rn) * mistMask;
            outRes.normal = (d / max(r, 1e-4)) * (m * 0.40);
            outRes.mask = m * 0.45;
        }
    }

    return outRes;
}

float wdSmoothNoise(float2 p)
{
    const float2 i = floor(p);
    const float2 f = frac(p);
    const float2 u = f * f * (3.0 - 2.0 * f);
    const float a = wdHash12(i + float2(0.0, 0.0));
    const float b = wdHash12(i + float2(1.0, 0.0));
    const float c = wdHash12(i + float2(0.0, 1.0));
    const float d = wdHash12(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y);
}

void evalOrganicMicroDropLayer(float2 p,
                               float gridFreq,
                               float angleRad,
                               float baseThresh,
                               float minR,
                               float maxR,
                               float flowTime,
                               float maxExtent,
                               float seed,
                               float mistMask,
                               float normalScale,
                               float maskScale,
                               inout DropletLayerResult ioRes)
{
    const float clump = wdSmoothNoise(p * 4.2 + float2(seed * 1.7, seed * 2.9));
    const float localThresh = clamp(baseThresh + (0.5 - clump) * 0.46, 0.25, 0.92);

    const float2 warp = float2(
        wdSmoothNoise(p * 6.5 + float2(seed, 3.1)) - 0.5,
        wdSmoothNoise(p * 6.5 + float2(8.7, seed)) - 0.5) * (0.38 / max(gridFreq, 1.0));
    const float2 pw = p + warp;
    const float ca = cos(angleRad);
    const float sa = sin(angleRad);
    const float2 pRot = float2(ca * pw.x - sa * pw.y, sa * pw.x + ca * pw.y);
    const float2 st = pRot * gridFreq;
    const float2 baseId = floor(st);
    const float2 fracSt = frac(st);

    float sumField = 0.0;
    float2 sumNormalRot = (float2)0.0;

    [unroll]
    for (int oy = -1; oy <= 1; ++oy)
    {
        [unroll]
        for (int ox = -1; ox <= 1; ++ox)
        {
            const float2 cellOffset = float2(float(ox), float(oy));
            const float2 cellId = baseId + cellOffset;
            const float2 meta = wdHash22(cellId + float2(seed * 13.7 + 19.3, seed * 7.1 + 47.7));
            if (meta.x < localThresh)
            {
                continue;
            }

            const float2 posRnd = wdHash22(cellId * 1.73 + float2(seed * 5.3 + 91.1, seed * 11.9 + 29.4));
            const float2 centerInCell = lerp((float2)0.08, (float2)0.92, posRnd);
            const float2 dRot = (fracSt - cellOffset) - centerInCell;

            const float sizeSeed = wdHash12(cellId * 2.17 + float2(seed * 3.9, 61.3));
            const float swell = lerp(0.38, 1.0, smoothstep(0.0, 0.55, flowTime + meta.y * 0.30));
            const float drain = saturate((flowTime * 0.60 - (p.y + maxExtent + 0.04) * 0.68 - meta.y * 0.36) / 0.28);
            const float plumpBoost = 1.0 + 0.35 * clump;
            const float r = lerp(minR, maxR, pow(sizeSeed, 1.85)) * plumpBoost * swell * (1.0 - drain);
            if (r <= 1e-4)
            {
                continue;
            }

            const float sag = lerp(0.92, 1.18, meta.y);
            const float2 dEllip = float2(dRot.x * sag, dRot.y / sag);
            const float dist = length(dEllip);
            if (dist < r * 1.15)
            {
                const float rn = dist / max(r, 1e-5);
                const float contrib = pow(saturate(1.0 - rn / 1.15), 1.65);
                sumField += contrib;
                sumNormalRot += (dEllip / max(r, 1e-4)) * contrib;
            }
        }
    }

    if (sumField > 0.12)
    {
        const float mergedMask = smoothstep(0.12, 0.68, sumField) * mistMask;
        const float2 normRot = sumNormalRot / max(sumField, 0.35);
        const float2 normUnrot = float2(ca * normRot.x + sa * normRot.y, -sa * normRot.x + ca * normRot.y);
        ioRes.normal += normUnrot * (mergedMask * normalScale);
        ioRes.mask = max(ioRes.mask, mergedMask * maskScale);
    }
}

DropletLayerResult evalWindowCondensationMicroDrops(float2 p, float gridScale, float flowTime, float wipeMask, float filmMask, float maxExtent, float seedOffset)
{
    DropletLayerResult outRes;
    outRes.normal = (float2)0.0;
    outRes.mask = 0.0;
    outRes.wipe = 0.0;

    const float mistMask = filmMask * saturate(1.0 - smoothstep(0.15, 0.68, wipeMask));
    if (mistMask <= 1e-4)
    {
        return outRes;
    }

    evalOrganicMicroDropLayer(p, 26.0 * gridScale, 0.47, 0.56, 0.14, 0.36, flowTime, maxExtent, seedOffset + 1.3, mistMask, 0.56, 0.50, outRes);
    evalOrganicMicroDropLayer(p, 13.5 * gridScale, -0.68, 0.68, 0.14, 0.38, flowTime, maxExtent, seedOffset + 9.7, mistMask, 0.72, 0.64, outRes);

    return outRes;
}

struct SanitizedLiquidLayer
{
    bool   active;
    float  elapsed;
    float  intensity;
    float  density;
    float  flowSpeed;
    float3 tint;
};

SanitizedLiquidLayer sanitizeLiquidLayer(EffectLiquidLayerUniform_BT raw)
{
    SanitizedLiquidLayer s;
    const float activeFlag = isfinite(raw.pack0.x) ? raw.pack0.x : 0.0;
    s.intensity = isfinite(raw.pack0.z) ? clamp(raw.pack0.z, 0.0, 2.0) : 0.0;
    s.active = (activeFlag > 0.5 && s.intensity > 1e-4);
    s.elapsed = isfinite(raw.pack0.y) ? max(raw.pack0.y, 0.0) : 0.0;
    s.density = isfinite(raw.pack0.w) ? clamp(raw.pack0.w, 0.25, 2.0) : 1.0;
    s.flowSpeed = isfinite(raw.pack1.x) ? clamp(raw.pack1.x, 0.1, 3.0) : 1.0;
    const float3 rawTint = float3(raw.pack1.y, raw.pack1.z, raw.pack1.w);
    s.tint = all(isfinite(rawTint)) ? clamp(rawTint, (float3)0.0, (float3)2.0) : float3(1.0, 1.0, 1.0);
    return s;
}

EvaluatedLiquidSurface evalDrainingLiquidSurface(SanitizedLiquidLayer layer,
                                                 float2 p,
                                                 float gravScale,
                                                 float dropScale,
                                                 float filmMask,
                                                 float seedA,
                                                 float seedB,
                                                 float streakWeight,
                                                 float maxExtent,
                                                 bool enableCondensation)
{
    EvaluatedLiquidSurface outSurf;
    outSurf.normal = (float2)0.0;
    outSurf.dropMask = 0.0;
    outSurf.combinedWipe = 0.0;
    outSurf.sheetWet = 0.0;
    if (!layer.active)
    {
        return outSurf;
    }

    const float flowTime = layer.elapsed * layer.flowSpeed * gravScale;
    const DropletLayerResult layerA =
        evalDrainingGridLayer(p, float2(4.2, 1.55) * layer.density, flowTime, dropScale, seedA, 0.48, streakWeight, maxExtent, enableCondensation);
    const DropletLayerResult layerB =
        evalDrainingGridLayer(p + float2(0.13, -0.07), float2(7.2, 2.35) * layer.density, flowTime * 0.88, dropScale * 0.92, seedB, 0.62, streakWeight, maxExtent, enableCondensation);

    outSurf.combinedWipe = max(layerA.wipe, layerB.wipe);
    DropletLayerResult layerC;
    const float2 microP = p + float2(seedA * 0.07, seedB * 0.05);
    if (enableCondensation)
    {
        layerC = evalWindowCondensationMicroDrops(microP, layer.density, flowTime, outSurf.combinedWipe, filmMask, maxExtent, seedA);
    }
    else
    {
        layerC = evalDrainingMicroCondensation(microP, layer.density, flowTime, outSurf.combinedWipe, filmMask, maxExtent);
    }

    outSurf.normal = layerA.normal + layerB.normal * 0.82 + layerC.normal * (enableCondensation ? 0.85 : 0.65);
    outSurf.dropMask = max(max(layerA.mask, layerB.mask), layerC.mask);

    if (enableCondensation)
    {
        const float filmDrainY = -(maxExtent + 0.08) + flowTime * 0.62;
        const float fogRamp = lerp(0.68, 1.0, smoothstep(0.0, 0.30, flowTime));
        outSurf.sheetWet = smoothstep(filmDrainY - 0.14, filmDrainY + 0.14, p.y) * filmMask * fogRamp
                         * saturate(1.0 - smoothstep(0.12, 0.65, outSurf.combinedWipe));
    }
    else
    {
        // Film drains physically from top edge (-(maxExtent + 0.04)) downward off bottom edge.
        const float filmDrainY = -(maxExtent + 0.04) + flowTime * 0.62;
        outSurf.sheetWet = smoothstep(filmDrainY - 0.10, filmDrainY + 0.10, p.y) * filmMask * saturate(1.0 - outSurf.combinedWipe * 0.95);
    }
    return outSurf;
}

void evalDiscreteDrops(float2 p,
                       float aspect,
                       float2 discreteFlowDir,
                       float maxExtent,
                       uint dropCount,
                       float bloodIntensity,
                       float acidIntensity,
                       out EvaluatedLiquidSurface outBlood,
                       out EvaluatedLiquidSurface outAcidSplash)
{
    outBlood.normal = (float2)0.0;
    outBlood.dropMask = 0.0;
    outBlood.combinedWipe = 0.0;
    outBlood.sheetWet = 0.0;

    outAcidSplash.normal = (float2)0.0;
    outAcidSplash.dropMask = 0.0;
    outAcidSplash.combinedWipe = 0.0;
    outAcidSplash.sheetWet = 0.0;

    DropletLayerResult bloodRes;
    bloodRes.normal = (float2)0.0;
    bloodRes.mask = 0.0;
    bloodRes.wipe = 0.0;

    DropletLayerResult acidRes;
    acidRes.normal = (float2)0.0;
    acidRes.mask = 0.0;
    acidRes.wipe = 0.0;

    const uint count = min(dropCount, MAX_SCREEN_LIQUID_DROPS);
    [loop]
    for (uint i = 0u; i < count; ++i)
    {
        const float4 pr = params.drops[i].posAndRadius;
        const float4 pm = params.drops[i].params;
        if (!all(isfinite(pr)) || !all(isfinite(pm)))
        {
            continue;
        }
        const bool isAcid = (pm.z > 0.5);
        if ((isAcid && acidIntensity <= 1e-4) || (!isAcid && bloodIntensity <= 1e-4))
        {
            continue;
        }
        const float baseX = pr.x * aspect;
        const float dropY = pr.y;
        const float radius = clamp(pr.z, 0.0, 0.25);
        const float trailLen = max(pr.w, 0.0);
        if (radius <= 1e-4 || dot(float2(baseX, dropY) - discreteFlowDir * trailLen, discreteFlowDir) > maxExtent + 0.04)
        {
            continue;
        }
        const float seed = pm.x;
        const float surge = saturate(pm.y);
        const float wiggleAmp = clamp(pm.w, 0.0, 2.5);
        const float colKey = floor(seed * 0.37) + float(i);

        if (isAcid)
        {
            evalDropletWithWake(p, discreteFlowDir, baseX, dropY, radius, trailLen, trailLen, seed, surge, wiggleAmp, 1.12, 18.0, colKey, frac(seed * 0.17), acidRes);
        }
        else
        {
            evalDropletWithWake(p, discreteFlowDir, baseX, dropY, radius, trailLen, trailLen, seed, surge, wiggleAmp, 1.12, 18.0, colKey, frac(seed * 0.13), bloodRes);
        }
    }

    const float bloodNormLen = length(bloodRes.normal);
    if (bloodNormLen > 2.2)
    {
        bloodRes.normal *= 2.2 / bloodNormLen;
    }
    const float acidNormLen = length(acidRes.normal);
    if (acidNormLen > 2.2)
    {
        acidRes.normal *= 2.2 / acidNormLen;
    }

    outBlood.normal = bloodRes.normal;
    outBlood.dropMask = bloodRes.mask;
    outBlood.combinedWipe = bloodRes.wipe;

    outAcidSplash.normal = acidRes.normal;
    outAcidSplash.dropMask = acidRes.mask;
    outAcidSplash.combinedWipe = acidRes.wipe;
}

float3 sanitizeTint(float3 rawTint, float3 fallback)
{
    return all(isfinite(rawTint)) ? clamp(rawTint, (float3)0.0, (float3)2.0) : fallback;
}

[numthreads(COMPUTE_EFFECT_GROUP_SIZE_X, COMPUTE_EFFECT_GROUP_SIZE_Y, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const int2 pix = int2(dispatchThreadID.x, dispatchThreadID.y);
    if (!effect_isPixValid(pix))
    {
        return;
    }

    const SanitizedLiquidLayer water = sanitizeLiquidLayer(params.water);
    const SanitizedLiquidLayer acidEmerge = sanitizeLiquidLayer(params.acidEmerge);

    const float bloodIntensity = isfinite(params.bloodMeta.x) ? clamp(params.bloodMeta.x, 0.0, 2.0) : 0.0;
    const float acidSplashIntensity = isfinite(params.acidSplashMeta.x) ? clamp(params.acidSplashMeta.x, 0.0, 2.0) : 0.0;
    const float3 bloodTint = sanitizeTint(params.bloodMeta.yzw, float3(0.85, 0.032, 0.018));
    const float3 acidSplashTint = sanitizeTint(params.acidSplashMeta.yzw, float3(0.1946, 0.2747, 0.0075));
    const uint dropCount = min(params.counts.x, MAX_SCREEN_LIQUID_DROPS);

    if (!water.active && !acidEmerge.active && dropCount == 0u)
    {
        effect_storeToTarget(effect_sampleFromSourceBilinear(effect_getFramebufUV(pix)), pix);
        return;
    }

    const int2 size = effect_getFramebufSize();
    const float2 invSize = 1.0 / max(float2(size), (float2)1.0);
    const float aspect = float(size.x) / max(float(size.y), 1.0);
    const float2 uv = (float2(pix) + 0.5) * invSize;
    const float2 p = float2((uv.x - 0.5) * aspect, uv.y - 0.5);

    const float3 rawCamRight = getColumn(globalUniform.invView, 0).xyz;
    const float3 rawCamUp = getColumn(globalUniform.invView, 1).xyz;
    const float3 rawWorldUp = globalUniform.worldUpVector.xyz;
    const bool validTilt = dot(rawCamRight, rawCamRight) > 1e-6 &&
                           dot(rawCamUp, rawCamUp) > 1e-6 &&
                           dot(rawWorldUp, rawWorldUp) > 1e-6;
    float2 invViewGravDir = float2(0.0, 1.0);
    float gravScale = 1.0;
    if (validTilt)
    {
        const float3 camRight = normalize(rawCamRight);
        const float3 camUp = normalize(rawCamUp);
        const float3 worldUp = normalize(rawWorldUp);
        const float2 rawG = float2(-dot(worldUp, camRight), dot(worldUp, camUp));
        const float gLen = length(rawG);
        if (gLen > 1e-3)
        {
            invViewGravDir = rawG / gLen;
            gravScale = lerp(0.55, 1.0, saturate(gLen));
        }
        else
        {
            gravScale = 0.55;
        }
    }
    const float2 invViewRight = float2(invViewGravDir.y, -invViewGravDir.x);
    const float2 pGrav = float2(dot(p, invViewRight), dot(p, invViewGravDir));
    const float maxInvViewExtent = 0.5 * (abs(invViewGravDir.x) * aspect + abs(invViewGravDir.y)) + 0.06;

    const float2 discreteFlowDir =
        (all(isfinite(params.gravityMeta.xy)) && length(params.gravityMeta.xy) > 0.5)
            ? normalize(params.gravityMeta.xy)
            : invViewGravDir;
    const float maxDiscreteExtent = 0.5 * (abs(discreteFlowDir.x) * aspect + abs(discreteFlowDir.y)) + 0.06;

    const float centerDist = length(float2(p.x * 0.72, p.y));
    const float waterCondensationMask = lerp(0.32, 1.0, smoothstep(0.04, 0.52, centerDist));
    const float acidCondensationMask = lerp(0.26, 1.0, smoothstep(0.05, 0.52, centerDist));
    const float dropScale = lerp(0.58, 1.15, smoothstep(0.05, 0.42, centerDist));

    EvaluatedLiquidSurface waterSurf = evalDrainingLiquidSurface(water, pGrav, gravScale, dropScale, waterCondensationMask, 0.0, 3.7, 1.0, maxInvViewExtent, true);
    EvaluatedLiquidSurface acidEmergeSurf = evalDrainingLiquidSurface(acidEmerge, pGrav + float2(0.07, -0.11), gravScale, dropScale * 1.04, acidCondensationMask, 31.9, 37.1, 1.15, maxInvViewExtent, true);
    waterSurf.normal = invViewRight * waterSurf.normal.x + invViewGravDir * waterSurf.normal.y;
    acidEmergeSurf.normal = invViewRight * acidEmergeSurf.normal.x + invViewGravDir * acidEmergeSurf.normal.y;

    EvaluatedLiquidSurface bloodSurf;
    EvaluatedLiquidSurface acidSplashSurf;
    evalDiscreteDrops(p, aspect, discreteFlowDir, maxDiscreteExtent, dropCount, bloodIntensity, acidSplashIntensity, bloodSurf, acidSplashSurf);

    const bool hasBlood = (bloodSurf.dropMask > 1e-4 && bloodIntensity > 1e-4);
    const bool hasAcidEmerge = acidEmerge.active;
    const bool hasAcidSplash = (acidSplashSurf.dropMask > 1e-4 && acidSplashIntensity > 1e-4);

    const float2 totalNormal = waterSurf.normal * (water.active ? water.intensity : 0.0)
                             + acidEmergeSurf.normal * (hasAcidEmerge ? acidEmerge.intensity * 0.95 : 0.0)
                             + acidSplashSurf.normal * (hasAcidSplash ? acidSplashIntensity * 0.95 : 0.0)
                             + bloodSurf.normal * (hasBlood ? bloodIntensity * 0.90 : 0.0);
    const float totalDropMask = max(max(waterSurf.dropMask, bloodSurf.dropMask), max(acidEmergeSurf.dropMask, acidSplashSurf.dropMask));

    // Inverted convex-lens refraction proportional to optical intensity & droplet thickness.
    const float2 uvDelta = float2(-totalNormal.x / max(aspect, 1e-4), -totalNormal.y) * 0.026;
    const float2 halfTexel = 0.5 * invSize;
    const float2 refractUv = clamp(uv + uvDelta, halfTexel, 1.0 - halfTexel);

    float3 refracted;
    if (totalDropMask > 1e-3 && dot(uvDelta, uvDelta) > 1e-9)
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

    const float trailSoften = max(
        hasBlood ? bloodSurf.dropMask * (1.0 - smoothstep(0.45, 0.85, bloodSurf.dropMask)) * bloodIntensity * 0.55 : 0.0,
        hasAcidSplash ? acidSplashSurf.dropMask * (1.0 - smoothstep(0.45, 0.85, acidSplashSurf.dropMask)) * acidSplashIntensity * 0.55 : 0.0);
    const float maxSheetWet = max(max(waterSurf.sheetWet * (water.active ? water.intensity : 0.0),
                                      acidEmergeSurf.sheetWet * (hasAcidEmerge ? acidEmerge.intensity : 0.0)),
                                  trailSoften);
    const float sheetBlurFactor = saturate(maxSheetWet);
    if (sheetBlurFactor > 1e-3 && totalDropMask < 0.95)
    {
        const bool hasCondensationFog = (water.active && waterSurf.sheetWet > 1e-3) ||
                                        (hasAcidEmerge && acidEmergeSurf.sheetWet > 1e-3);
        if (hasCondensationFog)
        {
            const float fogInt = max(water.active ? water.intensity : 0.0,
                                     hasAcidEmerge ? acidEmerge.intensity : 0.0);
            const float fogR = max(0.0080 * fogInt, 2.2 * invSize.y);
            const float2 stepUv = float2(fogR / max(aspect, 1e-4), fogR);
            const float2 diagUv = stepUv * 0.70710678;
            const float3 blurSample = (
                refracted +
                effect_sampleFromSourceBilinear(clamp(refractUv + float2( stepUv.x, 0.0), halfTexel, 1.0 - halfTexel)) +
                effect_sampleFromSourceBilinear(clamp(refractUv + float2(-stepUv.x, 0.0), halfTexel, 1.0 - halfTexel)) +
                effect_sampleFromSourceBilinear(clamp(refractUv + float2(0.0,  stepUv.y), halfTexel, 1.0 - halfTexel)) +
                effect_sampleFromSourceBilinear(clamp(refractUv + float2(0.0, -stepUv.y), halfTexel, 1.0 - halfTexel)) +
                effect_sampleFromSourceBilinear(clamp(refractUv + float2( diagUv.x,  diagUv.y), halfTexel, 1.0 - halfTexel)) +
                effect_sampleFromSourceBilinear(clamp(refractUv + float2(-diagUv.x,  diagUv.y), halfTexel, 1.0 - halfTexel)) +
                effect_sampleFromSourceBilinear(clamp(refractUv + float2( diagUv.x, -diagUv.y), halfTexel, 1.0 - halfTexel)) +
                effect_sampleFromSourceBilinear(clamp(refractUv + float2(-diagUv.x, -diagUv.y), halfTexel, 1.0 - halfTexel))
            ) * (1.0 / 9.0);
            refracted = lerp(refracted, blurSample, saturate(sheetBlurFactor * 0.78) * (1.0 - totalDropMask));
        }
        else
        {
            const float blurSpan = max(max(water.active ? water.intensity : 0.0,
                                           hasAcidEmerge ? acidEmerge.intensity : 0.0),
                                       max(hasBlood ? bloodIntensity * 0.55 : 0.0,
                                           hasAcidSplash ? acidSplashIntensity * 0.55 : 0.0));
            const float2 blurStep = invSize * (3.5 * blurSpan);
            const float3 blurSample =
                (effect_sampleFromSourceBilinear(refractUv + float2( blurStep.x,  blurStep.y)) +
                 effect_sampleFromSourceBilinear(refractUv + float2(-blurStep.x,  blurStep.y)) +
                 effect_sampleFromSourceBilinear(refractUv + float2( blurStep.x, -blurStep.y)) +
                 effect_sampleFromSourceBilinear(refractUv + float2(-blurStep.x, -blurStep.y)) +
                 refracted) * 0.2;
            refracted = lerp(refracted, blurSample, sheetBlurFactor * 0.62 * (1.0 - totalDropMask));
        }
    }

    float3 result = refracted;

    if (water.active)
    {
        const float upperShade = 1.0 - 0.14 * saturate(-dot(waterSurf.normal, invViewGravDir)) * waterSurf.dropMask;
        const float rimFactor = pow(saturate(length(waterSurf.normal) * 0.55), 2.0) * waterSurf.dropMask * water.intensity;
        const float fogSheen = 1.0 + 0.05 * waterSurf.sheetWet * water.intensity;
        const float3 tintedOptics = lerp((float3)1.0, water.tint, saturate(waterSurf.dropMask * 0.65 + waterSurf.sheetWet * 0.45));
        result *= upperShade * tintedOptics * fogSheen * (1.0 + rimFactor * 0.28);
    }

    if (hasAcidEmerge || hasAcidSplash)
    {
        const float effAcidInt = max(hasAcidEmerge ? acidEmerge.intensity : 0.0,
                                     hasAcidSplash ? acidSplashIntensity : 0.0);
        const float3 activeAcidTint = hasAcidEmerge ? acidEmerge.tint : acidSplashTint;
        const float acidPeak = max(max(activeAcidTint.r, activeAcidTint.g), max(activeAcidTint.b, 1e-4));
        const float3 acidNorm = activeAcidTint / acidPeak;
        const float acidDrop = max(acidEmergeSurf.dropMask, acidSplashSurf.dropMask);
        const float2 acidNormal = acidEmergeSurf.normal + acidSplashSurf.normal;
        const float acidUpAlign = max(dot(-acidEmergeSurf.normal, invViewGravDir), dot(-acidSplashSurf.normal, discreteFlowDir));
        const float acidBody = saturate(acidDrop * 0.90 + acidEmergeSurf.sheetWet * 0.44);
        const float acidGlowBody = saturate(acidDrop * 0.90 + acidEmergeSurf.sheetWet * 0.16);
        const float acidUpperShade = 1.0 - 0.18 * saturate(acidUpAlign) * acidDrop;
        const float acidRim = pow(saturate(length(acidNormal) * 0.55), 1.8) * acidDrop * effAcidInt;
        const float acidFogSheen = 1.0 + 0.04 * acidEmergeSurf.sheetWet * effAcidInt;
        const float3 acidSigma = max((float3)1.0 - acidNorm, (float3)0.0) * 2.20 + float3(0.16, 0.03, 1.10);
        const float3 acidAbsorb = exp(-saturate(acidBody * 0.85 * effAcidInt) * acidSigma);
        result = result * acidUpperShade * acidAbsorb * acidFogSheen * (1.0 + acidRim * 0.28)
               + activeAcidTint * (0.045 * acidGlowBody * effAcidInt + 0.18 * acidRim);
    }

    if (hasBlood)
    {
        const float bloodBody = saturate(bloodSurf.dropMask * 0.90);
        const float bloodUpperShade = 1.0 - 0.24 * saturate(-dot(bloodSurf.normal, discreteFlowDir)) * bloodSurf.dropMask;
        const float bloodRim = pow(saturate(length(bloodSurf.normal) * 0.52), 1.8) * bloodSurf.dropMask * bloodIntensity;
        const float3 bloodSigma = float3(0.85, 8.2, 10.0);
        const float3 bloodAbsorb = exp(-saturate(bloodBody * 0.92 * bloodIntensity) * bloodSigma);
        result = result * bloodUpperShade * bloodAbsorb * (1.0 + bloodRim * 0.22)
               + bloodTint * (0.032 * bloodBody * bloodIntensity + 0.11 * bloodRim);
    }

    if (!all(isfinite(result)))
    {
        result = effect_sampleFromSourceBilinear(uv);
    }
    effect_storeToTarget(max(result, (float3)0.0), pix);
}
