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

float3 evalDeepGalaxyCell(float3 dir, float3 seedOff, float gridN,
                          float3 coreCol, float3 armCol)
{
    float3 absDir = abs(dir);
    float maxAxis = max(absDir.x, max(absDir.y, absDir.z));
    float2 cubeUV;
    float faceId;
    if (absDir.x >= absDir.y && absDir.x >= absDir.z)
    {
        cubeUV = float2(dir.y, dir.z) / max(absDir.x, 1.0e-4);
        faceId = dir.x > 0.0 ? 0.0 : 1.0;
    }
    else if (absDir.y >= absDir.z)
    {
        cubeUV = float2(dir.x, dir.z) / max(absDir.y, 1.0e-4);
        faceId = dir.y > 0.0 ? 2.0 : 3.0;
    }
    else
    {
        cubeUV = float2(dir.x, dir.y) / max(absDir.z, 1.0e-4);
        faceId = dir.z > 0.0 ? 4.0 : 5.0;
    }

    float2 gridPos = ((atan(cubeUV) / 0.78539816) * 0.5 + 0.5) * gridN;
    float2 baseCell = floor(gridPos);
    float3 total = (float3)0.0;

    for (int oy = -1; oy <= 1; oy++)
    {
        for (int ox = -1; ox <= 1; ox++)
        {
            float2 cell = baseCell + float2(float(ox), float(oy));
            if (cell.x < 0.0 || cell.x >= gridN || cell.y < 0.0 || cell.y >= gridN)
            {
                continue;
            }
            float3 h0 = celestialHash33(float3(cell, faceId * 23.0 + gridN) + seedOff * 3.7);
            if (h0.x > 0.42)
            {
                continue;
            }
            float3 h1 = celestialHash33(float3(cell + 11.3, faceId * 17.0 + gridN) + seedOff * 1.9);
            float2 cellW = ((cell + 0.25 + 0.5 * h1.xy) / gridN) * 2.0 - 1.0;
            float2 uv = tan(cellW * 0.78539816);
            float3 centerVec = absDir.x >= absDir.y && absDir.x >= absDir.z
                ? float3(dir.x > 0.0 ? 1.0 : -1.0, uv.x, uv.y)
                : (absDir.y >= absDir.z
                    ? float3(uv.x, dir.y > 0.0 ? 1.0 : -1.0, uv.y)
                    : float3(uv.x, uv.y, dir.z > 0.0 ? 1.0 : -1.0));
            float3 cDir = normalize(centerVec);

            float3 helper = abs(cDir.z) < 0.9 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
            float3 tU = normalize(cross(helper, cDir));
            float3 tV = cross(cDir, tU);
            float ang = h0.y * 6.2831853;
            float2 d = float2(dot(dir - cDir, tU), dot(dir - cDir, tV));
            float2 rot = float2(d.x * cos(ang) - d.y * sin(ang), d.x * sin(ang) + d.y * cos(ang));
            float tilt = lerp(0.32, 0.92, h0.z);
            rot.y /= tilt;

            float gRadius = (0.045 + 0.055 * h1.z) / sqrt(max(gridN * 0.14, 1.0));
            float r = length(rot) / gRadius;
            if (r > 2.4)
            {
                continue;
            }
            float phi = atan2(rot.y, rot.x);
            float spiral = 0.5 + 0.5 * cos(2.0 * phi - log(max(r, 0.05)) * 4.2 + h1.x * 6.28);
            float core = exp(-r * r * 5.2);
            float disc = exp(-r * 1.8) * (0.35 + 0.65 * pow(spiral, 1.4));
            total += coreCol * (core * 1.4) + armCol * (disc * 0.85);
        }
    }
    return total + maxAxis * 0.0;
}

float3 evalDeepGalaxiesBackdrop(float3 dir, float scale, float3 seedOff,
                                float3 primaryCol, float3 secondaryCol)
{
    float3 webP = dir * (2.6 * scale) + seedOff;
    float web = pow(saturate(cosmicRidged3(webP, 3)), 3.2) * 0.22;
    float3 galaxies = evalDeepGalaxyCell(dir, seedOff, 6.0, primaryCol, secondaryCol) +
                      evalDeepGalaxyCell(dir, seedOff + 4.3, 13.0, primaryCol * 0.9, secondaryCol * 1.1) * 0.72;
    return secondaryCol * web + galaxies;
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
        col = evalDeepGalaxiesBackdrop(rotDir, scale, seedOff, pCol, sCol);
    }

    col = clamp(col * intensity, (float3)0.0, (float3)6.0);
    cosmicOut[int3(ipos.xy, face)] = float4(col, 1.0);
}
