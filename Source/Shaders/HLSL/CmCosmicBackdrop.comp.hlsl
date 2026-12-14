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

#include "CosmicSkyCommon.hlsli"
#include "ProceduralCelestial.hlsli"

[[vk::binding(0, 0), vk::image_format("rgba16f")]] RWTexture2DArray<float4> cosmicOut;
[[vk::binding(1, 0)]] ConstantBuffer<CosmicSkyParams_BT> cosmicParams;

float cosmicHash13(float3 p)
{
    p = frac(p * 0.1031);
    p += dot(p, p.zyx + 31.32);
    return frac((p.x + p.y) * p.z);
}

float cosmicValueNoise3(float3 p)
{
    float3 i = floor(p);
    float3 f = frac(p);
    f = f * f * (3.0 - 2.0 * f);

    float n000 = cosmicHash13(i);
    float n100 = cosmicHash13(i + float3(1.0, 0.0, 0.0));
    float n010 = cosmicHash13(i + float3(0.0, 1.0, 0.0));
    float n110 = cosmicHash13(i + float3(1.0, 1.0, 0.0));
    float n001 = cosmicHash13(i + float3(0.0, 0.0, 1.0));
    float n101 = cosmicHash13(i + float3(1.0, 0.0, 1.0));
    float n011 = cosmicHash13(i + float3(0.0, 1.0, 1.0));
    float n111 = cosmicHash13(i + float3(1.0, 1.0, 1.0));

    return lerp(
        lerp(lerp(n000, n100, f.x), lerp(n010, n110, f.x), f.y),
        lerp(lerp(n001, n101, f.x), lerp(n011, n111, f.x), f.y),
        f.z);
}

float cosmicFbm3(float3 p, int octaves)
{
    float sum = 0.0;
    float amp = 0.5;
    float norm = 0.0;
    for (int i = 0; i < octaves; i++)
    {
        sum += amp * cosmicValueNoise3(p);
        norm += amp;
        p = p * 2.07 + float3(13.7, 29.3, 19.1);
        amp *= 0.5;
    }
    return sum / max(norm, 1.0e-4);
}

float cosmicRidged3(float3 p, int octaves)
{
    float sum = 0.0;
    float amp = 0.5;
    float norm = 0.0;
    for (int i = 0; i < octaves; i++)
    {
        float v = 1.0 - abs(cosmicValueNoise3(p) * 2.0 - 1.0);
        sum += amp * v * v;
        norm += amp;
        p = p * 2.13 + float3(7.1, 17.9, 31.4);
        amp *= 0.5;
    }
    return sum / max(norm, 1.0e-4);
}

float3 evalMilkyWayBackdrop(float3 dir, float scale, float3 seedOff,
                            float3 primaryCol, float3 secondaryCol)
{
    float3 galNormal = normalize(float3(0.45, -0.35, 0.82));
    float3 galCoreDir = normalize(cross(galNormal, float3(0.0, 0.0, 1.0)));

    float3 sampleP = dir * scale + seedOff;
    float warp = (cosmicFbm3(sampleP * 2.4, 3) - 0.5) * 0.16;
    float lat = dot(dir, galNormal) + warp;
    float band = exp(-pow(abs(lat) * 5.0, 1.65));

    float coreFocus = pow(saturate(dot(dir, galCoreDir) * 0.5 + 0.5), 2.8);
    float cloudFbm = cosmicFbm3(sampleP * 5.2, 4);
    float fineCloud = cosmicFbm3(sampleP * 11.5, 3);
    float dustLane = pow(saturate(cosmicRidged3(sampleP * 6.0 + float3(3.2, 1.7, 5.4), 4)), 1.65);
    float dustMask = 1.0 - saturate(dustLane * exp(-pow(abs(lat) * 10.5, 2.0)) * 0.88);

    float starClouds = band * (0.25 + 0.75 * smoothstep(0.28, 0.78, cloudFbm)) *
                       (0.65 + 0.35 * fineCloud);
    float3 base = lerp(secondaryCol, primaryCol, saturate(coreFocus * 0.78 + 0.15));
    float3 col = base * (starClouds * (0.35 + 1.15 * coreFocus)) * dustMask;

    // Warm emission knots along inner arms
    float knots = pow(saturate(cosmicRidged3(sampleP * 8.4 + 2.1, 3)), 3.2) * band * dustMask;
    col += (primaryCol * 0.6 + float3(0.55, 0.18, 0.35)) * (knots * 0.45);
    col += secondaryCol * (0.014 * (0.4 + 0.6 * cloudFbm));
    return col;
}

float3 evalNebulaRiftBackdrop(float3 dir, float scale, float3 seedOff,
                              float3 primaryCol, float3 secondaryCol)
{
    float3 p = dir * (2.1 * scale) + seedOff;
    float q0 = cosmicFbm3(p, 3);
    float q1 = cosmicFbm3(p * 1.45 + float3(q0, -q0, q0 * 0.7), 3);
    float3 warped = p * 1.8 + float3(q0, q1, q0 - q1) * 1.35;

    float mist = smoothstep(0.26, 0.78, cosmicFbm3(warped, 4));
    float filaments = pow(saturate(cosmicRidged3(warped * 1.4, 4)), 2.2);
    float dustAbsorb = 1.0 - smoothstep(0.50, 0.82, cosmicFbm3(warped * 0.92 + 5.7, 3)) * 0.76;

    float mixW = smoothstep(0.30, 0.72, q1);
    float3 col = lerp(primaryCol, secondaryCol, mixW) * (mist * 0.55 + filaments * 0.85) * dustAbsorb;
    col += lerp(secondaryCol, primaryCol, q0) * (pow(filaments, 2.2) * 0.45 * dustAbsorb);
    return col;
}

float3 evalAlienVoidBackdrop(float3 dir, float scale, float3 seedOff,
                             float3 primaryCol, float3 secondaryCol)
{
    float3 vortexAxis = normalize(float3(0.24, -0.64, 0.73));
    float lat = dot(dir, vortexAxis);
    float twist = exp(-lat * lat * 1.8) * 2.1 * scale;
    float3 swirled = celestialRotateAroundAxis(dir, vortexAxis, twist);
    float3 p = swirled * (2.6 * scale) + seedOff;

    float rift = cosmicRidged3(p * 1.35, 4);
    float tendril = pow(saturate(rift), 2.8);
    float cavity = smoothstep(0.32, 0.72, cosmicFbm3(p * 0.85 + float3(rift, -rift, 0.4), 3));
    float coreBand = exp(-lat * lat * 5.2);

    float3 eldritch = primaryCol * (cavity * 0.48 + coreBand * 0.25) +
                      secondaryCol * (tendril * (0.65 + 0.65 * coreBand));
    return eldritch;
}

float galaxySmoothWindow(float rNorm)
{
    float t = saturate(1.0 - rNorm);
    return t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
}

void evalSingleGalaxy(float3 dir,
                      float3 cDir,
                      float gRadius,
                      float texelRad,
                      float3 h0,
                      float3 h1,
                      float3 h2,
                      float detailLevel,
                      float3 coreCol,
                      float3 armCol,
                      out float3 outRadiance,
                      out float outOpacity)
{
    outRadiance = (float3)0.0;
    outOpacity = 0.0;

    float3 helper = abs(cDir.z) < 0.9 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    float3 tU = normalize(cross(helper, cDir));
    float3 tV = cross(cDir, tU);
    float2 d = float2(dot(dir, tU), dot(dir, tV));
    if (dot(d, d) >= gRadius * gRadius)
    {
        return;
    }

    float ang = h2.x * 6.2831853;
    float ca = cos(ang);
    float sa = sin(ang);
    float2 rot = float2(d.x * ca - d.y * sa, d.x * sa + d.y * ca);

    float resolvedDetail = detailLevel * saturate((gRadius / max(texelRad, 1.0e-5) - 3.0) / 8.0);
    float texelInDisk = texelRad / max(gRadius, 1.0e-4);

    float morphRand = h0.y;
    bool isElliptical = morphRand < 0.20;
    float baseMinTilt = isElliptical ? 0.52 : lerp(0.42, 0.22, resolvedDetail);
    float minTilt = max(baseMinTilt, min(0.82, texelInDisk * 3.0));
    float tilt = lerp(minTilt, 0.96, pow(h2.y, 0.85));

    float2 diskP = float2(rot.x, rot.y / tilt) / gRadius;
    float rDisc = length(diskP);

    float bulgeTilt = isElliptical ? tilt : lerp(tilt, 1.0, 0.55);
    float2 bulgeP = float2(rot.x, rot.y / bulgeTilt) / gRadius;
    float rBulge = length(bulgeP);
    if (rDisc >= 1.0 && rBulge >= 1.0)
    {
        return;
    }

    float tintShift = h0.z;
    float3 gCoreCol = coreCol * lerp(float3(1.08, 0.96, 0.86), float3(0.92, 0.98, 1.10), tintShift);
    float3 gArmCol = lerp(armCol, coreCol * 0.85 + armCol * 0.30, 0.25 * tintShift);
    if (isElliptical)
    {
        gCoreCol = lerp(gCoreCol, coreCol * float3(1.05, 0.92, 0.78), 0.5);
    }
    float3 h2KnotCol = lerp(gCoreCol, float3(1.0, 0.36, 0.58), 0.55);

    float minCoreR = max(0.1336, texelInDisk * 1.40);
    float spiralCoreSharp = min(56.0, 1.0 / (minCoreR * minCoreR));
    float ellipCoreSharp = min(34.0, 1.0 / (minCoreR * minCoreR));
    float aaFluxScale = lerp(1.0, spiralCoreSharp / 56.0, 0.35);

    float bulgeWin = galaxySmoothWindow(rBulge / 0.68);
    float bulgeShape = (isElliptical
        ? (exp(-pow(rBulge * 4.6, 1.15)) * 0.85 + exp(-rBulge * rBulge * ellipCoreSharp) * 0.45)
        : (exp(-rBulge * rBulge * spiralCoreSharp) * 0.95 + exp(-rBulge * 9.0) * 0.32)) * bulgeWin * aaFluxScale;

    float3 discCol = (float3)0.0;
    float dustOcc = 0.0;
    float bulgeDustCut = 1.0;

    if (!isElliptical && rDisc < 1.0)
    {
        float discWin = galaxySmoothWindow(rDisc);
        float3 noiseP = float3(diskP * (3.4 + 2.2 * resolvedDetail), h1.x * 37.0 + h0.z * 19.0);
        float clumpNoise = resolvedDetail > 0.40 ? cosmicFbm3(noiseP, 3) : cosmicValueNoise3(noiseP);
        float fineClump = resolvedDetail > 0.70 ? cosmicFbm3(noiseP * 2.4 + 7.3, 2) : clumpNoise;

        float armCount = morphRand < 0.75 ? 2.0 : (morphRand < 0.90 ? 3.0 : 4.0);
        float windSign = h2.z < 0.5 ? 1.0 : -1.0;
        float tightness = lerp(3.4, 5.4, h1.y);
        float phaseStep = (tightness + armCount) / max(rDisc, 0.08) * (texelInDisk / max(tilt, 0.20));
        float armAa = exp(-0.16 * phaseStep * phaseStep);
        float phi = atan2(diskP.y, diskP.x);
        float phaseWarp = (clumpNoise - 0.5) * (0.45 + 1.00 * armAa);
        float spiralPhase = armCount * phi - windSign * log(max(rDisc, 0.04)) * tightness +
                            h1.x * 6.2831853 + phaseWarp;

        float armSharp = lerp(1.65, 2.55, resolvedDetail);
        float rawPrimary = pow(0.5 + 0.5 * cos(spiralPhase), armSharp);
        float primaryArms = lerp(0.30, rawPrimary, armAa);
        float spurArms = pow(0.5 + 0.5 * cos(spiralPhase * 2.0 + 1.15), 2.4) * (0.28 * armAa);
        float armFadeIn = smoothstep(0.04, 0.20, rDisc);
        float armStructure = (primaryArms + spurArms) * armFadeIn;

        float dustRidge = pow(0.5 + 0.5 * cos(spiralPhase + 1.05 * windSign), 2.2) * armFadeIn * armAa;
        float edgeOnFactor = smoothstep(0.45, 0.22, tilt);
        float equatorBand = exp(-pow((diskP.y + 0.06) / 0.14, 2.0)) * galaxySmoothWindow(abs(diskP.x));
        float dustLane = saturate(dustRidge * 0.72 + equatorBand * edgeOnFactor * 0.90);
        bulgeDustCut = 1.0 - equatorBand * edgeOnFactor * 0.70;

        float radialDisc = exp(-rDisc * 2.85) * discWin;
        float clumpMod = lerp(0.58, 1.32, smoothstep(0.22, 0.80, clumpNoise)) *
                         lerp(0.80, 1.22, fineClump);
        float innerGlow = exp(-rDisc * 5.2) * discWin * (0.12 + 0.10 * clumpNoise);
        float armBrightness = (armStructure * radialDisc * clumpMod * 1.15 + innerGlow) *
                              (1.0 - dustLane * 0.72);

        float h2Mask = resolvedDetail > 0.45
            ? pow(saturate(primaryArms * smoothstep(0.56, 0.88, fineClump)), 2.2) * radialDisc * armFadeIn * armAa
            : 0.0;

        float3 radialArmCol = lerp(gCoreCol * 0.92, gArmCol, smoothstep(0.08, 0.50, rDisc));
        discCol = radialArmCol * armBrightness + h2KnotCol * (h2Mask * 0.85);
        dustOcc = saturate((radialDisc * (0.28 + 0.48 * dustLane) + armBrightness * 0.35) * discWin);
    }

    float lumVar = lerp(0.58, 1.38, pow(h1.z, 1.2));
    outRadiance = (gCoreCol * (bulgeShape * 1.35 * bulgeDustCut) + discCol) * lumVar;
    outOpacity = saturate(bulgeShape * 0.85 + dustOcc * 0.72);
}

void evalDeepGalaxyTier3D(float3 dir,
                          float3 tierAxis,
                          float tierAngle,
                          float3 tierSeed,
                          float3 seedOff,
                          float freq,
                          float occupancy,
                          float radiusMinFrac,
                          float radiusMaxFrac,
                          float detailLevel,
                          float gain,
                          float texelRad,
                          float3 coreCol,
                          float3 armCol,
                          out float3 outRadiance,
                          out float outAlpha)
{
    outRadiance = (float3)0.0;
    float trans = 1.0;

    float3 rDir = celestialRotateAroundAxis(dir, tierAxis, tierAngle);
    float3 p = rDir * freq;
    float3 baseCell = floor(p);
    float maxRadius = radiusMaxFrac / freq;
    float maxSin2 = maxRadius * maxRadius;

    for (int dz = -1; dz <= 1; dz++)
    {
        for (int dy = -1; dy <= 1; dy++)
        {
            for (int dx = -1; dx <= 1; dx++)
            {
                float3 cell = baseCell + float3(float(dx), float(dy), float(dz));
                if (abs(length(cell + 0.5) - freq) > 1.05)
                {
                    continue;
                }

                float3 h0 = celestialHash33(cell + tierSeed + seedOff * 1.37);
                if (h0.x > occupancy)
                {
                    continue;
                }

                float3 h1 = celestialHash33(cell + tierSeed + float3(19.73, 37.31, 53.17) + seedOff * 2.13);
                float3 q = cell + (0.20 + 0.60 * h1);
                float qLen = length(q);
                if (abs(qLen - freq) > 0.50 || qLen < 1.0e-4)
                {
                    continue;
                }

                float3 cDir = q / qLen;
                float mu = dot(rDir, cDir);
                if (mu <= 0.0 || (1.0 - mu * mu) >= maxSin2)
                {
                    continue;
                }

                float3 h2 = celestialHash33(cell + tierSeed + float3(43.19, 13.73, 83.91) + seedOff * 0.89);
                float sizeRand = pow(h0.x / max(occupancy, 1.0e-4), 1.4);
                float gRadius = lerp(radiusMinFrac, radiusMaxFrac, sizeRand) / freq;

                float3 gRad;
                float gAlpha;
                evalSingleGalaxy(rDir, cDir, gRadius, texelRad, h0, h1, h2, detailLevel, coreCol, armCol, gRad, gAlpha);
                outRadiance += gRad * gain;
                trans *= (1.0 - gAlpha);
            }
        }
    }

    outAlpha = saturate(1.0 - trans);
}

float3 evalDeepGalaxiesBackdrop(float3 dir, float scale, float texelRad, float3 seedOff,
                                float3 primaryCol, float3 secondaryCol)
{
    float scaleFreq = pow(clamp(scale, 0.25, 3.0), 0.5);
    float3 webP = dir * (2.1 * scale) + seedOff;
    float3 webWarp = float3(
        cosmicFbm3(webP * 1.15 + float3(4.3, 1.9, 7.1), 3),
        cosmicFbm3(webP * 1.15 + float3(9.7, 5.2, 2.8), 3),
        cosmicFbm3(webP * 1.15 + float3(1.4, 8.6, 6.3), 3)) - 0.5;
    float3 webWarped = webP + webWarp * 1.65;
    float webRidge = pow(saturate(cosmicRidged3(webWarped * 0.95, 3)), 3.4);
    float webCloud = smoothstep(0.28, 0.84, cosmicFbm3(webWarped * 0.72 + float3(3.1, -2.4, 1.7), 3));
    float3 col = secondaryCol * (webRidge * 0.048 + webCloud * 0.022) +
                 primaryCol * (webRidge * webCloud * 0.032);

    float3 t3Rad;
    float t3Alpha;
    evalDeepGalaxyTier3D(dir, normalize(float3(0.54, 0.72, -0.43)), 0.85,
                         float3(17.3, 41.7, 73.1), seedOff,
                         21.5 * scaleFreq, 0.062, 0.22, 0.46, 0.25, 0.52, texelRad,
                         primaryCol * 0.90, secondaryCol * 1.12, t3Rad, t3Alpha);

    float3 t2Rad;
    float t2Alpha;
    evalDeepGalaxyTier3D(dir, normalize(float3(-0.37, 0.61, 0.70)), 1.92,
                         float3(53.9, 11.3, 29.7), seedOff,
                         10.8 * scaleFreq, 0.055, 0.24, 0.52, 0.65, 0.82, texelRad,
                         primaryCol * 0.96, secondaryCol * 1.04, t2Rad, t2Alpha);

    float3 t1Rad;
    float t1Alpha;
    evalDeepGalaxyTier3D(dir, normalize(float3(0.81, -0.29, 0.51)), 2.74,
                         float3(89.1, 67.3, 13.9), seedOff,
                         5.2 * scaleFreq, 0.058, 0.28, 0.58, 1.00, 1.15, texelRad,
                         primaryCol, secondaryCol, t1Rad, t1Alpha);

    col = col * (1.0 - t3Alpha * 0.55) + t3Rad;
    col = col * (1.0 - t2Alpha * 0.78) + t2Rad;
    col = col * (1.0 - t1Alpha * 0.90) + t1Rad;
    return col;
}

[numthreads(16, 16, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    uint sizeX, sizeY, sizeZ;
    cosmicOut.GetDimensions(sizeX, sizeY, sizeZ);
    int2 size = int2(sizeX, sizeY);
    int3 ipos = int3(dispatchThreadID);
    int face = ipos.z;
    if (ipos.x >= size.x || ipos.y >= size.y || face >= 6)
    {
        return;
    }

    int style = int(cosmicParams.cosmicConfig.x + 0.5);
    float intensity = max(cosmicParams.cosmicConfig.y, 0.0);
    if (style <= COSMIC_SKY_STYLE_NONE || intensity <= 0.0)
    {
        cosmicOut[int3(ipos.xy, face)] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    float3 right   = cosmicParams.faceBasis[face * 3 + 0].xyz;
    float3 up      = cosmicParams.faceBasis[face * 3 + 1].xyz;
    float3 forward = cosmicParams.faceBasis[face * 3 + 2].xyz;
    float2 ndc = (float2(ipos.xy) + 0.5) / float2(size) * 2.0 - 1.0;
    float3 dir = normalize(ndc.x * right + (-ndc.y) * up + forward);

    float3 rotAxis = normalize(float3(0.32, -0.58, 0.75));
    float3 rotDir = celestialRotateAroundAxis(dir, rotAxis, -cosmicParams.cirrusMotion.z);

    float scale = max(cosmicParams.cosmicConfig.w, 0.15);
    float seedVal = cosmicParams.cosmicConfig.z;
    float3 seedOff = float3(seedVal * 1.37, seedVal * 2.91 + 4.1, seedVal * 0.73 - 2.3);

    float3 customPrim = max(cosmicParams.cosmicPrimary.rgb, (float3)0.0);
    float3 customSec = max(cosmicParams.cosmicSecondary.rgb, (float3)0.0);
    bool hasPrim = dot(customPrim, customPrim) > 1.0e-5;
    bool hasSec = dot(customSec, customSec) > 1.0e-5;

    float3 col = (float3)0.0;
    if (style == COSMIC_SKY_STYLE_MILKY_WAY)
    {
        float3 pCol = hasPrim ? customPrim : float3(0.85, 0.74, 0.62);
        float3 sCol = hasSec ? customSec : float3(0.38, 0.52, 0.85);
        col = evalMilkyWayBackdrop(rotDir, scale, seedOff, pCol, sCol);
    }
    else if (style == COSMIC_SKY_STYLE_NEBULA_RIFT)
    {
        float3 pCol = hasPrim ? customPrim : float3(0.18, 0.78, 0.95);
        float3 sCol = hasSec ? customSec : float3(0.92, 0.24, 0.58);
        col = evalNebulaRiftBackdrop(rotDir, scale, seedOff, pCol, sCol);
    }
    else if (style == COSMIC_SKY_STYLE_ALIEN_VOID)
    {
        float3 pCol = hasPrim ? customPrim : float3(0.58, 0.20, 0.92);
        float3 sCol = hasSec ? customSec : float3(0.18, 0.85, 0.58);
        col = evalAlienVoidBackdrop(rotDir, scale, seedOff, pCol, sCol);
    }
    else if (style == COSMIC_SKY_STYLE_DEEP_GALAXIES)
    {
        float3 pCol = hasPrim ? customPrim : float3(0.95, 0.76, 0.52);
        float3 sCol = hasSec ? customSec : float3(0.42, 0.62, 0.98);
        float texelRad = 1.5707963 / float(max(size.x, 1));
        col = evalDeepGalaxiesBackdrop(rotDir, scale, texelRad, seedOff, pCol, sCol);
    }

    col = clamp(col * intensity, (float3)0.0, (float3)6.0);
    cosmicOut[int3(ipos.xy, face)] = float4(col, 1.0);
}
