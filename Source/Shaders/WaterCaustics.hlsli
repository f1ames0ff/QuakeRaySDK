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

#ifndef WATER_CAUSTICS_HLSLI_
#define WATER_CAUSTICS_HLSLI_

#define WATER_CAUSTICS_MAX_POOLS        64u
#define WATER_CAUSTICS_MEDIUM_WATER     1u
#define WATER_CAUSTICS_MEDIUM_ACID      2u
#define WATER_CAUSTICS_MAX_LOCAL_LIGHTS 2u
#define WATER_CAUSTICS_PRE_CAND_COUNT   4u

struct WaterCausticsParams_BT
{
    float4 worldUpAndTime;
    float4 axisXAndIntensity;
    float4 axisYAndReflected;
    float4 tuning;
    uint4  countsAndSize;
    uint4  halfAndSepSize;
};

struct ShWaterCausticsPool
{
    float4 minMaxXY;
    float4 planeAndMeta;
};

struct CausticsLocalLightInfo
{
    bool   valid;
    float3 center;
    float  radius;
    float3 color;
    float  dw;
};

struct CausticsOpticalResult
{
    float3 focusRGB;
    float  focusMean;
    float  dynCrest;
    float  waterlineRamp;
    float  filterEps;
    float2 landedXY;
};

float causticsSmoothCube01(const float x)
{
    const float t = saturate(x);
    return t * t * t;
}

float causticsEvalLocalPowerEnvelope(const float rawIrr)
{
    const float eFloor = 1.8e-4;
    if (rawIrr <= eFloor)
    {
        return 0.0;
    }
    const float ex = rawIrr - eFloor;
    return (ex * ex) / (rawIrr * rawIrr + 0.028 * rawIrr + 2.8e-4);
}

float causticsWaterFresnel(const float cosInc, const bool isTorchLike)
{
    const float oneMinus = saturate(1.0 - saturate(cosInc));
    if (isTorchLike)
    {
        const float f0Torch = 0.105;
        const float curve = oneMinus * oneMinus * sqrt(max(oneMinus, 1e-4));
        const float rawFresnel = min(f0Torch + (0.42 - f0Torch) * curve, 0.38);
        const float waveGrazingMask = smoothstep(0.02, 0.20, saturate(cosInc));
        return rawFresnel * lerp(0.42, 1.0, waveGrazingMask);
    }
    const float f0Sun = 0.025;
    const float pow2 = oneMinus * oneMinus;
    const float pow5 = pow2 * pow2 * oneMinus;
    return min(f0Sun + (1.0 - f0Sun) * pow5, 0.42);
}

float causticsCompressFocus(const float rawC)
{
    if (rawC <= 1.0)
    {
        return max(rawC * rawC, 0.18);
    }
    const float excess = rawC - 1.0;
    return 1.0 + (4.6 * excess) / (1.0 + 0.72 * excess);
}

#if defined(WATER_MATERIAL_HLSLI_) && defined(DESC_SET_LIQUID_WAVES)

float3 causticsSampleRealWaterNormal(const float3 waterPos,
                                     const float3 worldUp,
                                     const float3 triX,
                                     const float3 triY,
                                     const ShWaterParams wp,
                                     const float scaleMul,
                                     const float derivU,
                                     const bool isAcid,
                                     const float3 dynWavePerturb)
{
    const float waveStrength = globalUniform.waterWaveStrength * (wp.valid ? wp.waveStrength : 1.0);
    const float areaScale = max(globalUniform.waterTextureAreaScale * (wp.valid ? wp.waveScale : 1.0), 1e-3);
    const float uvScale = 0.05 / areaScale;
    const float baseSpeed = globalUniform.waterWaveSpeed * (wp.valid ? wp.waveSpeed : 1.0) * (isAcid ? 0.62 : 1.0);

    float3 worldPerturb = (float3)0.0;
    if (waveStrength > 1e-4)
    {
        const float2 triXY = float2(dot(waterPos, triX), dot(waterPos, triY)) / max(scaleMul, 0.1);
        float2 pZ = sampleWaterWavePlane(triXY, uvScale, baseSpeed, 1.0, derivU, false);

        // Fallback when the host omits pWaterNormalTexturePath (1x1 flat 0x7F7FFFFF texture).
        const float2 flatDefault = float2(-0.00243137, -0.00243137);
        const float2 deltaFlat = pZ - flatDefault;
        if (dot(deltaFlat, deltaFlat) < 1e-7)
        {
            const float2 wuv = triXY * (uvScale * 28.0);
            const float ft = globalUniform.time * (baseSpeed * 1.35);
            const float2 s0 = float2(sin(wuv.x * 1.35 + ft * 1.15 + sin(wuv.y * 0.9)),
                                     cos(wuv.y * 1.28 + ft * 1.05 - cos(wuv.x * 0.85)));
            const float2 s1 = float2(cos((wuv.x * 0.78 - wuv.y * 0.62) * 1.85 - ft * 1.3),
                                     sin((wuv.x * 0.62 + wuv.y * 0.78) * 1.75 - ft * 1.1));
            pZ = 0.12 * s0 + 0.09 * s1;
        }

        worldPerturb += waveStrength * (triX * pZ.x + triY * pZ.y);
    }

    worldPerturb += dynWavePerturb;

    return safeNormalize(worldUp + worldPerturb);
}

float2 causticsEvalDeflectionAt(const float2 wXY,
                                const float zW,
                                const float3 worldUp,
                                const float3 lwAx,
                                const float3 lwAy,
                                const float3 triX,
                                const float3 triY,
                                const float3 toLight,
                                const float3 flatOutDir,
                                const float dEff,
                                const float etaInv,
                                const bool isReflected,
                                const bool isAcid,
                                const ShWaterParams wp,
                                const float scaleMul,
                                const float derivU,
                                const float3 dynWavePerturb,
                                out float3 outWaveN)
{
    const float3 pos = lwAx * wXY.x + lwAy * wXY.y + worldUp * zW;
    outWaveN = causticsSampleRealWaterNormal(
        pos, worldUp, triX, triY, wp, scaleMul, derivU, isAcid, dynWavePerturb);

    float3 outDir;
    if (isReflected)
    {
        outDir = reflect(-toLight, outWaveN);
    }
    else
    {
        outDir = refract(-toLight, outWaveN, etaInv);
        if (dot(outDir, outDir) < 1e-6)
        {
            outDir = flatOutDir;
        }
    }

    const float denomZ = max(abs(dot(outDir, worldUp)), 0.28);
    const float3 dDir = outDir - flatOutDir;
    return (dEff / denomZ) * float2(dot(dDir, lwAx), dot(dDir, lwAy));
}

float causticsConcentrationFromGrad(const float2 dWx,
                                    const float2 dWy,
                                    const bool isReflected,
                                    const bool isAcid)
{
    const float detJ = (1.0 + dWx.x) * (1.0 + dWy.y) - dWx.y * dWy.x;
    const float effDet = (isReflected && detJ < 0.0) ? (detJ * 0.22) : detJ;
    const float minDet = isReflected ? 0.22 : (isAcid ? 0.18 : 0.145);
    return causticsCompressFocus(rsqrt(effDet * effDet + minDet * minDet));
}

float causticsEvalJacobianConcentration(const float2 centerXY,
                                        const float eps,
                                        const float zW,
                                        const float3 worldUp,
                                        const float3 lwAx,
                                        const float3 lwAy,
                                        const float3 triX,
                                        const float3 triY,
                                        const float3 toLight,
                                        const float3 flatOutDir,
                                        const float dEff,
                                        const float etaInv,
                                        const bool isReflected,
                                        const bool isAcid,
                                        const ShWaterParams wp,
                                        const float scaleMul,
                                        const float derivU,
                                        const float3 dynWavePerturb)
{
    float3 dummyN;
    const float2 defXp = causticsEvalDeflectionAt(
        centerXY + float2(eps, 0.0), zW, worldUp, lwAx, lwAy, triX, triY,
        toLight, flatOutDir, dEff, etaInv, isReflected, isAcid, wp, scaleMul, derivU, dynWavePerturb, dummyN);
    const float2 defXm = causticsEvalDeflectionAt(
        centerXY - float2(eps, 0.0), zW, worldUp, lwAx, lwAy, triX, triY,
        toLight, flatOutDir, dEff, etaInv, isReflected, isAcid, wp, scaleMul, derivU, dynWavePerturb, dummyN);
    const float2 defYp = causticsEvalDeflectionAt(
        centerXY + float2(0.0, eps), zW, worldUp, lwAx, lwAy, triX, triY,
        toLight, flatOutDir, dEff, etaInv, isReflected, isAcid, wp, scaleMul, derivU, dynWavePerturb, dummyN);
    const float2 defYm = causticsEvalDeflectionAt(
        centerXY - float2(0.0, eps), zW, worldUp, lwAx, lwAy, triX, triY,
        toLight, flatOutDir, dEff, etaInv, isReflected, isAcid, wp, scaleMul, derivU, dynWavePerturb, dummyN);

    const float inv2Eps = 0.5 / max(eps, 1e-4);
    const float2 dWx = (defXp - defXm) * inv2Eps;
    const float2 dWy = (defYp - defYm) * inv2Eps;
    return causticsConcentrationFromGrad(dWx, dWy, isReflected, isAcid);
}

float causticsEvalJacobianConcentrationForward(const float2 centerXY,
                                               const float eps,
                                               const float zW,
                                               const float3 worldUp,
                                               const float3 lwAx,
                                               const float3 lwAy,
                                               const float3 triX,
                                               const float3 triY,
                                               const float3 toLight,
                                               const float3 flatOutDir,
                                               const float dEff,
                                               const float etaInv,
                                               const bool isAcid,
                                               const ShWaterParams wp,
                                               const float scaleMul,
                                               const float derivU,
                                               const float3 dynWavePerturb)
{
    float3 dummyN;
    const float2 defC = causticsEvalDeflectionAt(
        centerXY, zW, worldUp, lwAx, lwAy, triX, triY,
        toLight, flatOutDir, dEff, etaInv, false, isAcid, wp, scaleMul, derivU, dynWavePerturb, dummyN);
    const float2 defXp = causticsEvalDeflectionAt(
        centerXY + float2(eps, 0.0), zW, worldUp, lwAx, lwAy, triX, triY,
        toLight, flatOutDir, dEff, etaInv, false, isAcid, wp, scaleMul, derivU, dynWavePerturb, dummyN);
    const float2 defYp = causticsEvalDeflectionAt(
        centerXY + float2(0.0, eps), zW, worldUp, lwAx, lwAy, triX, triY,
        toLight, flatOutDir, dEff, etaInv, false, isAcid, wp, scaleMul, derivU, dynWavePerturb, dummyN);

    const float invEps = 1.0 / max(eps, 1e-4);
    const float2 dWx = (defXp - defC) * invEps;
    const float2 dWy = (defYp - defC) * invEps;
    return causticsConcentrationFromGrad(dWx, dWy, false, isAcid);
}

CausticsOpticalResult causticsSolveOpticalJacobian(const float3 surfPos,
                                                   const float3 normalGeom,
                                                   const float3 waterHitPos,
                                                   const float3 worldUp,
                                                   const float3 lwAx,
                                                   const float3 lwAy,
                                                   const float3 toLight,
                                                   const float distPW,
                                                   const float distWL,
                                                   const float lightSinAngle,
                                                   const float ior,
                                                   const bool isReflected,
                                                   const bool isSun,
                                                   const bool isAcid,
                                                   const ShWaterParams wp,
                                                   const float scaleMul,
                                                   const float dispersion,
                                                   const float halfGridHeight,
                                                   const float unitScale)
{
    const float2 w0 = float2(dot(waterHitPos, lwAx), dot(waterHitPos, lwAy));

    CausticsOpticalResult res;
    res.focusRGB = (float3)1.0;
    res.focusMean = 1.0;
    res.dynCrest = 0.0;
    res.waterlineRamp = 0.0;
    res.filterEps = 0.05 * unitScale;
    res.landedXY = w0;

    const float zW = dot(waterHitPos, worldUp);
    const float vertClearance = abs(dot(surfPos, worldUp) - zW);
    const float waterlineRamp =
        smoothstep(0.03 * unitScale, 0.52 * unitScale, vertClearance) *
        smoothstep(0.04 * unitScale, 0.42 * unitScale, distPW);
    res.waterlineRamp = waterlineRamp;
    if (waterlineRamp <= 1e-3)
    {
        return res;
    }

    const float dGeom = isSun
        ? distPW
        : ((distPW * max(distWL, 0.15 * unitScale)) / max(distPW + distWL, 0.15 * unitScale));
    const float focalGain = isReflected ? 1.45 : 2.50;
    const float focalKnee = (isReflected ? 1.30 : 1.32) * unitScale;
    const float dEff = waterlineRamp * ((focalGain * dGeom) / (1.0 + dGeom / max(focalKnee, 1e-3)));
    if (dEff <= 1e-4)
    {
        return res;
    }

    float3 triX;
    float3 triY;
    buildWaterTriplanarFrame(worldUp, triX, triY);

    const float3 dirPW = safeNormalize(waterHitPos - surfPos);
    const float cosGrazing = max(abs(dot(dirPW, worldUp)), 0.16);
    const float grazingStretch = clamp(0.65 / cosGrazing, 1.0, 3.6);
    const float nDotGeom = dot(normalGeom, dirPW);
    const float wallAcuteStretch = isReflected
        ? clamp(0.65 / max(nDotGeom, 0.10), 1.0, 5.0)
        : 1.0;
    const float3 camVec = surfPos - globalUniform.cameraPosition.xyz;
    const float eyeDist = length(camVec);
    const float3 viewDir = camVec / max(eyeDist, 1e-4);
    const float cosView = max(abs(dot(viewDir, normalGeom)), 0.09);
    const float waterFootprintRatio = isSun
        ? 1.0
        : clamp(max(distWL, 0.25 * unitScale) / max(distPW + distWL, 0.25 * unitScale), 0.35, 1.0);
    const float nyquistM = ((1.20 * eyeDist) / (max(halfGridHeight, 120.0) * cosView)) * waterFootprintRatio;

    const float areaScale = max(globalUniform.waterTextureAreaScale * (wp.valid ? wp.waveScale : 1.0), 1e-3);
    const float uvScale = 0.05 / areaScale;
    const float penumbraM = dGeom * clamp(lightSinAngle, 0.004, 0.30) * 0.24;
    const float baseEps = (isReflected ? 0.064 : 0.058) * unitScale;
    const float eps = clamp(
        max((baseEps + penumbraM) * sqrt(grazingStretch * wallAcuteStretch), nyquistM * 0.95),
        (isReflected ? 0.058 : 0.045) * unitScale,
        0.50 * unitScale);
    res.filterEps = eps;
    const float baseDeriv = isReflected ? 0.0021 : 0.0013;
    const float rawDerivU =
        (baseDeriv + 0.00028 * eyeDist / max(unitScale, 1e-3)) * sqrt(grazingStretch) * wallAcuteStretch +
        penumbraM * uvScale * 0.42;
    const float derivU = clamp(
        max(rawDerivU, nyquistM * uvScale * 1.05),
        isReflected ? 0.0019 : 0.0011,
        0.0280);

    const float etaInv = 1.0 / max(ior, 1.02);
    const float3 flatOutDir = isReflected
        ? reflect(-toLight, worldUp)
        : refract(-toLight, worldUp, etaInv);

    float3 dynWavePerturb = (float3)0.0;
    float dynCrestVal = 0.0;
    {
        float dynH = 0.0;
        float2 dynGrad = (float2)0.0;
        float2 dynHiGrad = (float2)0.0;
        float dynFoam = 0.0;
        float dynCrest = 0.0;
        uint dynMed = 0u;
        const float footprintM = clamp(derivU * areaScale * 10.0, 0.035, 0.35);
        if (sampleLiquidWaveField(waterHitPos, worldUp, footprintM,
                                  dynH, dynGrad, dynHiGrad, dynFoam, dynCrest, dynMed))
        {
            const float2 combGrad = clamp(dynHiGrad * 0.95 + dynGrad * 0.50, (float2)(-1.8), (float2)(1.8));
            dynWavePerturb = -(lwAx * combGrad.x + lwAy * combGrad.y) * (isAcid ? 0.70 : 1.05);
            dynCrestVal = saturate(dynCrest);
        }
    }

    float3 n0;
    const float2 def0 = causticsEvalDeflectionAt(
        w0, zW, worldUp, lwAx, lwAy, triX, triY,
        toLight, flatOutDir, dEff, etaInv, isReflected, isAcid, wp, scaleMul, derivU, dynWavePerturb, n0);

    float3 n1;
    const float2 w1 = w0 - 0.60 * def0;
    const float2 def1 = causticsEvalDeflectionAt(
        w1, zW, worldUp, lwAx, lwAy, triX, triY,
        toLight, flatOutDir, dEff, etaInv, isReflected, isAcid, wp, scaleMul, derivU, dynWavePerturb, n1);

    const float2 w2 = w0 - 0.95 * def1;
    res.landedXY = w2;

    float3 dummyN;
    const float2 defXp = causticsEvalDeflectionAt(
        w2 + float2(eps, 0.0), zW, worldUp, lwAx, lwAy, triX, triY,
        toLight, flatOutDir, dEff, etaInv, isReflected, isAcid, wp, scaleMul, derivU, dynWavePerturb, dummyN);
    const float2 defXm = causticsEvalDeflectionAt(
        w2 - float2(eps, 0.0), zW, worldUp, lwAx, lwAy, triX, triY,
        toLight, flatOutDir, dEff, etaInv, isReflected, isAcid, wp, scaleMul, derivU, dynWavePerturb, dummyN);
    const float2 defYp = causticsEvalDeflectionAt(
        w2 + float2(0.0, eps), zW, worldUp, lwAx, lwAy, triX, triY,
        toLight, flatOutDir, dEff, etaInv, isReflected, isAcid, wp, scaleMul, derivU, dynWavePerturb, dummyN);
    const float2 defYm = causticsEvalDeflectionAt(
        w2 - float2(0.0, eps), zW, worldUp, lwAx, lwAy, triX, triY,
        toLight, flatOutDir, dEff, etaInv, isReflected, isAcid, wp, scaleMul, derivU, dynWavePerturb, dummyN);
    const float invEps = 1.0 / max(eps, 1e-4);
    const float inv2Eps = 0.5 * invEps;
    const float2 dWx = (defXp - defXm) * inv2Eps;
    const float2 dWy = (defYp - defYm) * inv2Eps;
    const float cG = causticsConcentrationFromGrad(dWx, dWy, isReflected, isAcid);

    res.dynCrest = dynCrestVal;
    res.focusMean = cG;

    // Front-surface reflection obeys theta_r = theta_i with zero chromatic dispersion;
    // Cauchy dispersion applies strictly to underwater refracted caustics.
    if (isReflected || dispersion <= 0.02)
    {
        res.focusRGB = (float3)cG;
        return res;
    }

    const float deltaIor = clamp(0.016 * dispersion, 0.0, 0.040);
    const float3 refrR = refract(-toLight, n1, 1.0 / max(ior - deltaIor, 1.015));
    const float3 refrB = refract(-toLight, n1, 1.0 / (ior + deltaIor));
    const float denomDisp = max(abs(dot(flatOutDir, worldUp)), 0.30);
    float2 dispShift = (dEff * 0.65 / denomDisp) *
                       float2(dot(refrR - refrB, lwAx), dot(refrR - refrB, lwAy));
    const float maxShift = 0.14 * unitScale;
    const float shiftLen = length(dispShift);
    if (shiftLen > maxShift)
    {
        dispShift *= (maxShift / shiftLen);
    }

    if (shiftLen <= 1e-4 * unitScale)
    {
        res.focusRGB = (float3)cG;
        return res;
    }

    // Reuse the 4 finite-difference deflections with 1 center tap to approximate chromatic Jacobian shift.
    const float2 defC = causticsEvalDeflectionAt(
        w2, zW, worldUp, lwAx, lwAy, triX, triY,
        toLight, flatOutDir, dEff, etaInv, false, isAcid, wp, scaleMul, derivU, dynWavePerturb, dummyN);
    const float2 dWx_p = (defXp - defC) * invEps;
    const float2 dWx_m = (defC - defXm) * invEps;
    const float2 dWy_p = (defYp - defC) * invEps;
    const float2 dWy_m = (defC - defYm) * invEps;
    const float cXp = causticsConcentrationFromGrad(dWx_p, dWy, false, isAcid);
    const float cXm = causticsConcentrationFromGrad(dWx_m, dWy, false, isAcid);
    const float cYp = causticsConcentrationFromGrad(dWx, dWy_p, false, isAcid);
    const float cYm = causticsConcentrationFromGrad(dWx, dWy_m, false, isAcid);
    float2 s = dispShift * invEps;
    const float sLen = length(s);
    if (sLen > 1.2)
    {
        s *= (1.2 / sLen);
    }
    const float dC = (cXp - cXm) * s.x + (cYp - cYm) * s.y;
    const float cR = max(cG + dC, 0.18);
    const float cB = max(cG - dC, 0.18);

    res.focusRGB = float3(cR, cG, cB);
    res.focusMean = (cR + cG + cB) * (1.0 / 3.0);
    return res;
}

float3 causticsComputeWaterTint(const bool isAcid,
                                const bool isReflected,
                                const float pathInWater,
                                const bool hasCustomColor,
                                const float3 customColor)
{
    if (isAcid)
    {
        const float3 acidRaw = max(globalUniform.acidColorAndDensity.rgb, (float3)0.0);
        const float acidPeak = max(max(acidRaw.r, acidRaw.g), max(acidRaw.b, 1e-4));
        const float3 acidHue = (acidPeak > 1e-3) ? saturate(acidRaw / acidPeak) : float3(0.35, 0.95, 0.20);
        const float3 acidTint = lerp(float3(0.35, 1.0, 0.18), acidHue, 0.75);
        if (isReflected)
        {
            return lerp((float3)1.0, acidTint, 0.72);
        }
        return acidTint * getMediaTransmittance(MEDIA_TYPE_ACID, min(pathInWater, 3.0));
    }

    const float3 baseTrans = clamp(
        hasCustomColor ? customColor : globalUniform.waterColorAndDensity.rgb,
        (float3)0.05, (float3)1.0);
    if (isReflected)
    {
        return lerp((float3)1.0, baseTrans, 0.22);
    }
    const float3 pathTrans = pow(baseTrans, max(pathInWater, 0.15));
    return lerp(pathTrans, pathTrans * float3(0.80, 0.98, 1.10), 0.40);
}

#endif // WATER_MATERIAL_HLSLI_ && DESC_SET_LIQUID_WAVES

#if defined(DESC_SET_LIGHT_SOURCES) && defined(LIGHT_HLSLI_)

bool extractCausticsLightCenterAndRadius(const ShLightEncoded encoded,
                                         out float3 outCenter,
                                         out float outRadius)
{
    outCenter = (float3)0.0;
    outRadius = 0.05;

    if (encoded.lightType == LIGHT_TYPE_SPHERE || encoded.lightType == LIGHT_TYPE_SPOT)
    {
        outCenter = encoded.data_0.xyz;
        outRadius = max(abs(encoded.data_0.w), 2.5e-6);
        return true;
    }

    if (encoded.lightType == LIGHT_TYPE_TRIANGLE)
    {
        outCenter = (encoded.data_0.xyz + encoded.data_1.xyz + encoded.data_2.xyz) / 3.0;
        outRadius = 0.06;
        return true;
    }

    if (encoded.lightType == LIGHT_TYPE_TEXTURED_AREA)
    {
        const TexturedAreaLight tal = decodeAsTexturedAreaLight(encoded);
        outCenter = getTexturedAreaLightCenter(tal);
        outRadius = max(sqrt(max(tal.area, 0.0)) * 0.45, 0.06);
        return true;
    }

    if (encoded.lightType == LIGHT_TYPE_DTAL_GROUP)
    {
        outCenter = encoded.data_2.xyz;
        outRadius = max(encoded.data_1.w, 0.06);
        return true;
    }

    return false;
}

float causticsCalcSphereSolidAngle(const float sphereRadius, const float distanceToSphereCenter)
{
    const float effDist = isSdrLightingMode()
        ? sdrEffectiveDistance(distanceToSphereCenter)
        : distanceToSphereCenter;
    const float sinTheta = sphereRadius / max(sphereRadius, effDist);
    const float sinTheta2 = sinTheta * sinTheta;
    const float cosTheta = sqrt(max(1.0 - sinTheta2, 0.0));
    const float oneMinusCos = (sinTheta2 < 0.1)
        ? (sinTheta2 / (1.0 + cosTheta))
        : (1.0 - cosTheta);
    return safeSolidAngle(2.0 * M_PI * oneMinusCos);
}

CausticsLocalLightInfo extractCausticsLocalLight(const ShLightEncoded encoded,
                                                 const float3 waterPos,
                                                 const float3 surfPos,
                                                 const float distTotal)
{
    CausticsLocalLightInfo info;
    info.valid = false;
    info.center = (float3)0.0;
    info.radius = 0.05;
    info.color = (float3)0.0;
    info.dw = 0.0;

    const float sdrScale = isSdrLightingMode() ? globalUniform.sdrLightingParams.x : 1.0;
    const float effDist = max(distTotal, 0.30);

    if (encoded.lightType == LIGHT_TYPE_SPHERE)
    {
        const SphereLight sp = decodeAsSphereLight(encoded);
        const float physRadius = max(sp.radius, 2.5e-6);
        info.center = sp.center;
        info.radius = physRadius;
        info.color = max(sp.color, (float3)0.0) * sdrScale;
        info.dw = min(causticsCalcSphereSolidAngle(physRadius, max(effDist, physRadius)), 1.25 * M_PI);
        info.valid = dot(info.color, info.color) > 1e-8 && info.dw > 0.0;
        return info;
    }

    if (encoded.lightType == LIGHT_TYPE_SPOT)
    {
        const SpotLight sp = decodeAsSpotLight(encoded);
        const float physRadius = max(sp.radius, 2.5e-6);
        info.center = sp.center;
        info.radius = physRadius;
        const float spot = getDiskSpotFactor(
            sp.center, sp.direction, physRadius, sp.cosAngleInner, sp.cosAngleOuter, waterPos);
        info.color = max(sp.color, (float3)0.0) * spot * sdrScale;
        info.dw = min(causticsCalcSphereSolidAngle(physRadius, max(effDist, physRadius)), 1.25 * M_PI);
        info.valid = dot(info.color, info.color) > 1e-8 && info.dw > 0.0;
        return info;
    }

    if (encoded.lightType == LIGHT_TYPE_TRIANGLE)
    {
        const TriangleLight tri = decodeAsTriangleLight(encoded);
        info.center = (tri.position[0] + tri.position[1] + tri.position[2]) / 3.0;
        info.radius = max(sqrt(max(tri.area, 0.0)) * 0.5, 0.05);
        const float3 dirLW = safeNormalize(waterPos - info.center);
        const float spot = getPolySpotFactor(tri.normal, dirLW);
        info.color = max(tri.color, (float3)0.0) * spot * sdrScale;
        info.dw = getTexturedAreaLightDw(tri.area, tri.normal, dirLW, effDist);
        info.valid = dot(info.color, info.color) > 1e-8 && info.dw > 0.0;
        return info;
    }

    if (encoded.lightType == LIGHT_TYPE_TEXTURED_AREA)
    {
        const TexturedAreaLight tal = decodeAsTexturedAreaLight(encoded);
        info.center = getTexturedAreaLightCenter(tal);
        info.radius = max(sqrt(max(tal.area, 0.0)) * 0.45, 0.05);
        const float3 dirLW = safeNormalize(waterPos - info.center);
        const float cosNL = max(dot(tal.normal, dirLW), 0.0);
        const float spot = (tal.coneCosOuter > 0.0)
            ? getSpotFactor(cosNL, tal.coneCosInner, tal.coneCosOuter)
            : sqrt(cosNL);
        const float emiss = asuint(tal.textureIndex) != 0u ? max(tal.meanEmiss, 0.35) : tal.meanEmiss;
        info.color = max(tal.color, (float3)0.0) * max(emiss, 0.0) * spot * sdrScale;
        info.dw = getTexturedAreaLightDw(tal.area, tal.normal, dirLW, effDist);
        info.valid = dot(info.color, info.color) > 1e-8 && info.dw > 0.0;
        return info;
    }

    if (encoded.lightType == LIGHT_TYPE_DTAL_GROUP)
    {
        const DtalGroupLight g = decodeAsDtalGroupLight(encoded);
        const float reachMax = g.reach * 1.50;
        const float distGroup = length(surfPos - g.center);
        if (!(g.reach > 0.0) || distGroup >= reachMax)
        {
            return info;
        }
        const float uReach = distGroup / max(reachMax, 1e-4);
        const float winReach = saturate(1.0 - uReach * uReach);
        const float reachFade = winReach * winReach;
        info.center = g.center;
        info.radius = max(g.boundsRadius, 0.06);
        const float3 dirLW = safeNormalize(waterPos - info.center);
        const bool hasNormal = dot(g.normal, g.normal) > 0.25;
        const float cosNL = hasNormal ? max(dot(g.normal, dirLW), 0.0) : 1.0;
        const float spot = (g.coneCosOuter > 0.0)
            ? getSpotFactor(cosNL, g.coneCosInner, g.coneCosOuter)
            : sqrt(cosNL);
        const float emiss = asuint(g.textureIndex) != 0u ? max(g.meanEmiss, 0.35) : g.meanEmiss;
        info.color = max(g.color, (float3)0.0) * (max(emiss, 0.0) * spot * reachFade * sdrScale);
        info.dw = hasNormal
            ? getTexturedAreaLightDw(g.area, g.normal, dirLW, effDist)
            : min(causticsCalcSphereSolidAngle(info.radius, effDist), 1.25 * M_PI);
        info.valid = dot(info.color, info.color) > 1e-8 && info.dw > 0.0;
        return info;
    }

    return info;
}

#endif

#endif // WATER_CAUSTICS_HLSLI_
