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

#ifndef WATER_MATERIAL_HLSLI_
#define WATER_MATERIAL_HLSLI_

#define WATER_MODE_AUTO      0u
#define WATER_MODE_VOLUME    1u
#define WATER_MODE_WATERFALL 2u

#define WATER_PACKED_VALID_BIT 0x80000000u

#if defined(Q2_REFL_REFR_SHADER)
#include "LightVolumeGpu.hlsli"
#include "TransparencyFroxels.hlsli"
#endif

struct ShWaterParams
{
    bool   valid;
    uint   mode;
    bool   useCustomColor;
    float3 color;
    float  transparency;
    float  ior;
    float  thickness;
    float  reflection;
    float  waveSpeed;
    float  waveStrength;
    float  waveScale;
    float  flowStretch;
    float  textureBlend;
    float2 scrollSpeed;
    float  foamIntensity;
    float  foamWidth;
    float  foamScale;
    float3 foamColor;
};

ShWaterParams unpackWaterParamsRaw(
    const uint subsurfacePacked,
    const float4 mc0,
    const float4 mc1,
    const float4 mc2)
{
    ShWaterParams wp;
    wp.valid          = (subsurfacePacked & WATER_PACKED_VALID_BIT) != 0u;
    wp.mode           = WATER_MODE_AUTO;
    wp.useCustomColor = false;
    wp.color          = globalUniform.waterColorAndDensity.rgb;
    wp.transparency   = 1.0;
    wp.ior            = getIndexOfRefraction(MEDIA_TYPE_WATER);
    wp.thickness      = 0.0;
    wp.reflection     = 1.0;
    wp.waveSpeed      = 1.0;
    wp.waveStrength   = 1.0;
    wp.waveScale      = 1.0;
    wp.flowStretch    = 3.0;
    wp.textureBlend   = 0.0;
    wp.scrollSpeed    = (float2)0.0;
    wp.foamIntensity  = 0.0;
    wp.foamWidth      = 0.45;
    wp.foamScale      = 1.0;
    wp.foamColor      = float3(0.92, 0.96, 1.0);

    if (!wp.valid)
    {
        return wp;
    }

    wp.useCustomColor = (mc1.x >= 0.0);
    if (wp.useCustomColor)
    {
        wp.color = clamp(mc1.xyz, (float3)0.0, (float3)1.0);
    }
    wp.transparency = clamp(mc1.w, 0.0, 1.0);
    wp.scrollSpeed  = mc2.xy;

    const uint packedOptics = uint(max(mc2.z, 0.0));
    wp.mode = min(packedOptics & 3u, 2u);
    const uint iorCode = (packedOptics >> 2u) & 63u;
    if (iorCode != 0u)
    {
        wp.ior = 1.0 + (float(iorCode - 1u) / 62.0) * 1.5;
    }
    const float thickSqrt = float((packedOptics >> 8u) & 255u) / 255.0;
    wp.thickness  = thickSqrt * thickSqrt * 4.0;
    wp.reflection = (float((packedOptics >> 16u) & 255u) / 255.0) * 2.0;

    const uint packedWaves = uint(max(mc2.w, 0.0));
    wp.waveSpeed    = (float(packedWaves & 63u) / 63.0) * 4.0;
    wp.waveStrength = (float((packedWaves >> 6u) & 63u) / 63.0) * 4.0;
    wp.waveScale    = 0.1 + (float((packedWaves >> 12u) & 63u) / 63.0) * 3.9;
    wp.flowStretch  = 1.0 + (float((packedWaves >> 18u) & 63u) / 63.0) * 7.0;

    const uint packedFoam = uint(max(mc0.w, 0.0));
    const float fr = float(packedFoam & 63u) / 63.0;
    const float fg = float((packedFoam >> 6u) & 63u) / 63.0;
    const float fb = float((packedFoam >> 12u) & 63u) / 63.0;
    wp.foamColor = float3(fr * fr, fg * fg, fb * fb);
    wp.foamScale = 0.25 + (float((packedFoam >> 18u) & 63u) / 63.0) * 3.75;

    const uint pw = subsurfacePacked;
    wp.textureBlend  = float(pw & 255u) / 255.0;
    wp.foamIntensity = (float((pw >> 8u) & 255u) / 255.0) * 2.0;
    wp.foamWidth     = 0.05 + (float((pw >> 16u) & 255u) / 255.0) * 1.95;

    return wp;
}

ShWaterParams unpackWaterParams(const ShTriangle tr)
{
    return unpackWaterParamsRaw(
        tr.subsurfacePacked, tr.materialColors[0], tr.materialColors[1], tr.materialColors[2]);
}

ShWaterParams unpackWaterParamsFromInstance(const ShGeometryInstance inst)
{
    return unpackWaterParamsRaw(
        inst.subsurfacePacked, inst.materialColors[0], inst.materialColors[1], inst.materialColors[2]);
}

void buildWaterFlowBasis(
    const float3 orientedGeomN,
    out float3 flowRight,
    out float3 flowDir,
    out float verticality)
{
    const float3 worldUp = safeNormalize(globalUniform.worldUpVector.xyz);
    verticality = 1.0 - abs(dot(orientedGeomN, worldUp));

    if (verticality > 0.05)
    {
        flowDir = safeNormalize(-worldUp - orientedGeomN * dot(-worldUp, orientedGeomN));
        flowRight = safeNormalize(cross(flowDir, orientedGeomN));
    }
    else
    {
        const float3x3 onb = getONB(orientedGeomN);
        flowRight = getColumn(onb, 0);
        flowDir = getColumn(onb, 1);
    }
}

bool isWaterThinSheet(const ShWaterParams wp, const float verticality)
{
    if (wp.mode == WATER_MODE_WATERFALL)
    {
        return true;
    }
    if (wp.mode == WATER_MODE_VOLUME)
    {
        return false;
    }
    return verticality >= 0.5;
}

void buildWaterTriplanarFrame(
    const float3 worldUp,
    out float3 axisX,
    out float3 axisY)
{
    const float3x3 upBasis = getONB(worldUp);
    axisX = getColumn(upBasis, 0);
    axisY = getColumn(upBasis, 1);
}

float2 sampleWaterWavePlane(
    const float2 planeUV,
    const float uvScale,
    const float baseSpeed,
    const float stretch,
    const float derivU,
    const bool isVerticalPlane)
{
    const float sqrtS = isVerticalPlane ? sqrt(max(stretch, 1.0)) : 1.0;
    const float2 scaledUV = float2(planeUV.x * sqrtS, planeUV.y / sqrtS) * uvScale;

    float2 uv0;
    float2 uv1;
    float2 uv2;
    if (isVerticalPlane)
    {
        const float fallSpeed = uvScale * 4.5 * baseSpeed;
        uv0 = scaledUV + float2(0.0, -globalUniform.time * fallSpeed);
        uv1 = float2(1.45, 1.25) * scaledUV +
              float2(0.17, -globalUniform.time * fallSpeed * 1.65);
        uv2 = 0.35 * scaledUV +
              float2(sin(globalUniform.time * 0.7) * 0.08, -globalUniform.time * fallSpeed * 0.72);
    }
    else
    {
        const float horizSpeed = uvScale * baseSpeed;
        uv0 = scaledUV + globalUniform.time * horizSpeed * (float2)1.0;
        uv1 = 0.8 * scaledUV - globalUniform.time * horizSpeed * 0.9 * (float2)1.0;
        uv2 = 0.1 * (scaledUV + horizSpeed * sin(globalUniform.time * 0.5));
    }

    const float2 n0 = getTextureSampleDerivU(globalUniform.waterNormalTextureIndex, uv0, derivU).xy * 2.0 - 1.0;
    const float2 n1 = getTextureSampleDerivU(globalUniform.waterNormalTextureIndex, uv1, derivU).xy * 2.0 - 1.0;
    const float2 n2 = getTextureSampleDerivU(globalUniform.waterNormalTextureIndex, uv2, derivU).xy * 2.0 - 1.0;
    const float2 comb = 0.28 * n0 + 0.22 * n1 + 0.12 * n2;
    return isVerticalPlane ? (comb * 0.55) : comb;
}

float3 getWaterNormalEnhanced(
    const RayCone rayCone,
    const float3 rayDir,
    const float3 orientedGeomN,
    const float3 position,
    const bool wasPortal,
    const ShWaterParams wp,
    const bool isWaterfall)
{
    if (wp.waveStrength <= 1e-4 || globalUniform.waterWaveStrength <= 1e-4)
    {
        return orientedGeomN;
    }

    const float3 worldUp = safeNormalize(globalUniform.worldUpVector.xyz);
    float3 axisX;
    float3 axisY;
    buildWaterTriplanarFrame(worldUp, axisX, axisY);

    const float px = dot(position, axisX);
    const float py = dot(position, axisY);
    const float pz = dot(position, worldUp);

    const float nx = abs(dot(orientedGeomN, axisX));
    const float ny = abs(dot(orientedGeomN, axisY));
    const float nz = abs(dot(orientedGeomN, worldUp));
    const float verticality = 1.0 - nz;

    float3 tw = float3(nx, ny, nz);
    tw = tw * tw;
    tw = tw * tw;
    tw /= max(tw.x + tw.y + tw.z, 1e-5);

    const float areaScale = max(globalUniform.waterTextureAreaScale * wp.waveScale, 1e-3);
    const float uvScale = 0.05 / areaScale;
    const float baseSpeed = globalUniform.waterWaveSpeed * wp.waveSpeed;

    float stretch = wp.flowStretch;
    if (wp.mode == WATER_MODE_AUTO)
    {
        stretch = lerp(1.0, wp.flowStretch, smoothstep(0.25, 0.75, verticality));
    }
    else if (wp.mode == WATER_MODE_VOLUME)
    {
        stretch = lerp(1.0, wp.flowStretch, verticality * 0.5);
    }

    float derivU = globalUniform.waterTextureDerivativesMultiplier * 0.5 * uvScale *
                   getWaterDerivU(rayCone, rayDir, orientedGeomN);
    if (wasPortal)
    {
        derivU *= 0.1;
    }

    const bool sideFlowsDown = isWaterfall || (verticality > 0.35);
    const float3 activeW = float3(
        tw.x > 0.02 ? tw.x : 0.0,
        tw.y > 0.02 ? tw.y : 0.0,
        tw.z > 0.02 ? tw.z : 0.0);
    const float activeSum = activeW.x + activeW.y + activeW.z;
    const float3 nw = (activeSum > 1e-5) ? (activeW / activeSum) : tw;
    float3 worldPerturb = (float3)0.0;
    if (nw.x > 0.0)
    {
        const float2 pX = sampleWaterWavePlane(float2(py, -pz), uvScale, baseSpeed, stretch, derivU, sideFlowsDown);
        worldPerturb += nw.x * (axisY * pX.x - worldUp * pX.y);
    }
    if (nw.y > 0.0)
    {
        const float2 pY = sampleWaterWavePlane(float2(px, -pz), uvScale, baseSpeed, stretch, derivU, sideFlowsDown);
        worldPerturb += nw.y * (axisX * pY.x - worldUp * pY.y);
    }
    if (nw.z > 0.0)
    {
        const float2 pZ = sampleWaterWavePlane(float2(px, py), uvScale, baseSpeed, 1.0, derivU, false);
        worldPerturb += nw.z * (axisX * pZ.x + axisY * pZ.y);
    }

    worldPerturb -= orientedGeomN * dot(worldPerturb, orientedGeomN);
    const float strength = globalUniform.waterWaveStrength * wp.waveStrength;
    return safeNormalize(orientedGeomN + strength * worldPerturb);
}

#if defined(Q2_REFL_REFR_SHADER)

float3 shadeWaterSurfaceLighting(
    const ShHitInfo surfHit,
    const float3 orientedGeomN,
    const float3 surfAlbedo)
{
    // Optional animated water texture overlay lit strictly with 0 BVH rays via
    // TransparencyFroxels / LightVolume SH / sky ambient (shoreline foam removed).
    if (globalUniform.transparencyFroxelParams.x != 0u)
    {
        float froxSh[4][3];
        float froxFade;
        if (q2SampleTransparencyFroxelSh(surfHit.hitPosition, froxSh, froxFade))
        {
            if (globalUniform.transparencyFroxelParams.x == 2u)
            {
                return max(surfAlbedo * float3(0.0, 10.0, 0.0), (float3)0.0);
            }

            const float3 froxelWrap = 0.75 * q2TransparencyFroxelIrradiance(froxSh, orientedGeomN) +
                                      0.25 * q2TransparencyFroxelIrradiance(froxSh, -orientedGeomN);
            const float froxelBlend = q2TransparencyFroxelBlendWeight(froxFade);
            if (froxelBlend >= 0.999)
            {
                return max(surfAlbedo * (froxelWrap * (1.0 / M_PI)), (float3)0.0);
            }

            float3 ambient = (surfHit.cluster == 0u || q2ClusterSeesSky(surfHit.cluster))
                ? getSkyAmbientMultiplied(orientedGeomN, SKY_DIFFUSE_BOUNCE_LOD)
                : (float3)0.0;
            if (globalUniform.lightVolumeParams.x > 0.5)
            {
                float lvSh[4][3];
                if (q2SampleLightVolumeShChebyshev(surfHit.hitPosition, lvSh))
                {
                    ambient = max(q2EvalLightVolumeShIrradiance(lvSh, orientedGeomN) * (1.0 / M_PI), (float3)0.0);
                }
            }
            return max(surfAlbedo * lerp(ambient, froxelWrap * (1.0 / M_PI), froxelBlend), (float3)0.0);
        }
    }

    float3 ambient = (surfHit.cluster == 0u || q2ClusterSeesSky(surfHit.cluster))
        ? getSkyAmbientMultiplied(orientedGeomN, SKY_DIFFUSE_BOUNCE_LOD)
        : (float3)0.0;
    if (globalUniform.lightVolumeParams.x > 0.5)
    {
        float lvSh[4][3];
        if (q2SampleLightVolumeShChebyshev(surfHit.hitPosition, lvSh))
        {
            ambient = max(q2EvalLightVolumeShIrradiance(lvSh, orientedGeomN) * (1.0 / M_PI), (float3)0.0);
        }
    }
    return max(surfAlbedo * ambient, (float3)0.0);
}

float4 shadeWaterSurfaceLayer(
    const ShHitInfo surfHit,
    const int wInstId,
    const int wCustomIdx,
    const int wGeomIdx,
    const int wPrimIdx,
    const uint wTexId,
    const float2 bary,
    const ShWaterParams wp,
    const RayCone rayCone,
    const float3 rayDir,
    const float3 orientedGeomN,
    const float3 trueTriN,
    const float3 waterN,
    const bool useEnhancedWater)
{
    if (!useEnhancedWater || wp.textureBlend <= 1e-4 || wTexId == MATERIAL_NO_TEXTURE)
    {
        return (float4)0.0;
    }

    float3 flowRight;
    float3 flowDir;
    float verticality;
    buildWaterFlowBasis(orientedGeomN, flowRight, flowDir, verticality);

    const ShTriangle tr = getTriangle(wInstId, wCustomIdx, wGeomIdx, wPrimIdx);
    const float3 weights = float3(1.0 - bary.x - bary.y, bary);
    float2 uv = getSurfaceTexCoord(tr.geometryInstanceFlags, mul(tr.layerTexCoord[0], weights));
    const float3 ripple = waterN - orientedGeomN;
    uv += wp.scrollSpeed * globalUniform.time +
          float2(dot(ripple, flowRight), dot(ripple, flowDir)) * 0.025;
    const DerivativeSet derivs = getTriangleUVDerivativesFromRayCone(tr, trueTriN, rayCone, rayDir);
    const float4 texSample = getTextureSampleDerivSet(wTexId, uv, derivs, 0);

    float3 texColor = clamp(texSample.rgb * tr.materialColors[0].rgb, (float3)0.0, (float3)1.0);
    if (wp.useCustomColor)
    {
        texColor *= lerp((float3)1.0, wp.color, 0.4);
    }
    const float lum = saturate(getLuminance(texColor));
    const float texCov = saturate(wp.textureBlend * texSample.a * (0.55 + 0.45 * lum));
    if (texCov <= 1e-4)
    {
        return (float4)0.0;
    }

    if (globalUniform.fixedAlbedo.x != 0.0)
    {
        return float4((float3)texCov, 1.0);
    }

    const float3 lit = shadeWaterSurfaceLighting(surfHit, orientedGeomN, texColor);
    return float4(lit * texCov, texCov);
}

#endif // Q2_REFL_REFR_SHADER

#endif // WATER_MATERIAL_HLSLI_
