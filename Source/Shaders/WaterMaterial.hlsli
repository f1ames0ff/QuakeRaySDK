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

float waterHash21(float2 p)
{
    float3 p3 = frac(float3(p.x, p.y, p.x) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return frac((p3.x + p3.y) * p3.z);
}

float waterValueNoise(float2 p)
{
    const float2 i = floor(p);
    const float2 f = frac(p);
    const float2 u = f * f * (3.0 - 2.0 * f);

    const float a = waterHash21(i);
    const float b = waterHash21(i + float2(1.0, 0.0));
    const float c = waterHash21(i + float2(0.0, 1.0));
    const float d = waterHash21(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y);
}

float evalWaterFoamFbm(
    const float2 planeUV,
    const float flowTime,
    const float foamScale,
    const bool isVerticalPlane)
{
    float2 posUV;
    if (isVerticalPlane)
    {
        posUV = float2(planeUV.x * 3.8, planeUV.y * 2.1) * foamScale +
                float2(0.0, -flowTime * 2.2);
    }
    else
    {
        posUV = planeUV * (2.6 * foamScale) + float2(flowTime * 0.25, flowTime * 0.18);
    }

    const float n1 = waterValueNoise(posUV);
    const float n2 = waterValueNoise(posUV * 2.31 + float2(5.2, 1.3));
    const float n3 = waterValueNoise(posUV * 5.17 + float2(-2.7, 3.8));
    return 0.55 * n1 + 0.30 * n2 + 0.15 * n3;
}

float sampleWaterFoamPattern(
    const float3 hitPos,
    const float3 orientedGeomN,
    const float flowTime,
    const float foamScale,
    const float edgeMask,
    const bool isWaterfall)
{
    const float3 worldUp = safeNormalize(globalUniform.worldUpVector.xyz);
    float3 axisX;
    float3 axisY;
    buildWaterTriplanarFrame(worldUp, axisX, axisY);

    const float px = dot(hitPos, axisX);
    const float py = dot(hitPos, axisY);
    const float pz = dot(hitPos, worldUp);

    float3 tw = float3(
        abs(dot(orientedGeomN, axisX)),
        abs(dot(orientedGeomN, axisY)),
        abs(dot(orientedGeomN, worldUp)));
    const float verticality = 1.0 - tw.z;
    tw = tw * tw;
    tw = tw * tw;
    tw /= max(tw.x + tw.y + tw.z, 1e-5);

    const bool sideFlowsDown = isWaterfall || (verticality > 0.35);
    float fbm = 0.0;
    if (tw.x > 0.005)
    {
        fbm += tw.x * evalWaterFoamFbm(float2(py, -pz), flowTime, foamScale, sideFlowsDown);
    }
    if (tw.y > 0.005)
    {
        fbm += tw.y * evalWaterFoamFbm(float2(px, -pz), flowTime, foamScale, sideFlowsDown);
    }
    if (tw.z > 0.005)
    {
        fbm += tw.z * evalWaterFoamFbm(float2(px, py), flowTime, foamScale, false);
    }

    const float lap = isWaterfall ? 0.0 : (sin(flowTime * 1.4 + (px + py) * 1.8) * 0.08 * tw.z);
    const float shoreBand = smoothstep(0.05, 0.92, saturate(edgeMask + lap));
    const float lace = smoothstep(lerp(0.68, 0.14, shoreBand), lerp(0.86, 0.42, shoreBand), fbm);
    const float solidRim = smoothstep(0.76, 0.96, shoreBand) * (0.65 + 0.35 * fbm);
    return saturate(max(lace * shoreBand, solidRim));
}

float computeWaterEdgeProximity(
    const float3 hitPos,
    const float3 orientedGeomN,
    const float3 trueTriN,
    const float3 flowRight,
    const float3 flowDir,
    const bool isWaterfall,
    const float foamWidth,
    const int2 pix)
{
    const float unitScale = max(globalUniform.sceneUnitsPerHostUnit, 1e-3);
    if (length(hitPos - globalUniform.cameraPosition.xyz) > 24.0 * unitScale)
    {
        return 0.0;
    }
    const float maxD = max(foamWidth, 0.02);
    const uint solidMask = globalUniform.rayCullMaskWorld & (~INSTANCE_MASK_REFRACT);
    const float lift = 0.01 * unitScale;
    const float3 probeOrigin = hitPos + trueTriN * lift;

    const float depthMax = isWaterfall ? (maxD * 0.55) : (maxD * 0.85);
    const float dBack = max(traceClearance(probeOrigin, -trueTriN, depthMax + lift, solidMask) - lift, 0.0);
    float normDist = saturate(dBack / max(depthMax, 1e-3));
    if (normDist <= 0.30)
    {
        return pow(1.0 - smoothstep(0.0, 1.0, normDist), 1.35);
    }

    const float sideSign = (((pix.x + pix.y) & 1) == 0) ? 1.0 : -1.0;
    const float flowDownMax = isWaterfall ? (maxD * 1.45) : maxD;
    const float3 probeDirs[2] = {
        isWaterfall ? flowDir : safeNormalize(flowDir * sideSign - orientedGeomN * 0.12),
        isWaterfall ? flowRight : safeNormalize(flowRight * sideSign - orientedGeomN * 0.12),
    };
    const float probeMaxDs[2] = { flowDownMax, maxD };

    [unroll]
    for (int p = 0; p < 2; p++)
    {
        const float dProbe = traceClearance(probeOrigin, probeDirs[p], probeMaxDs[p], solidMask);
        normDist = min(normDist, saturate(dProbe / max(probeMaxDs[p], 1e-3)));
    }

    return pow(1.0 - smoothstep(0.0, 1.0, normDist), 1.35);
}

bool waterSurfaceLightVisible(const float3 surfPos, const float3 direction, const float distance, const uint solidMask)
{
    const float eps = 2.5e-4 * max(globalUniform.sceneUnitsPerHostUnit, 1e-3);
    if (distance <= 2.0 * eps)
    {
        return true;
    }
    return !hasClearanceBlocker(surfPos, direction, eps, distance - eps, solidMask);
}

float3 shadeWaterSurfaceLighting(
    const ShHitInfo surfHit,
    const float3 orientedGeomN,
    const float3 trueTriN,
    const float3 surfAlbedo,
    const int2 pix)
{
    Surface surf = hitInfoToSurface_Indirect(surfHit, (float3)0.0);
    surf.normalGeom = orientedGeomN;
    surf.normal = orientedGeomN;
    surf.position = surfHit.hitPosition;
    surf.albedo = surfAlbedo;
    surf.roughness = 1.0;

    // Froxel replacement of direct + ambient, counted once (TransparencyFroxels.hlsli), like the
    // painted glass (GlassPaint.hlsli). The froxel field is weighted with the same two-sided wrap
    // kernel the direct lights use below (0.75 max(n.l, 0) + 0.25 max(-n.l, 0), Lambert 1 / PI),
    // which for an L1 field is 0.75 E(n) + 0.25 E(-n); an isotropic field keeps its E / PI exactly
    // like glass. Full froxel coverage (>= 0.999) returns early without tracing the direct shadow
    // rays, while invalid probes (sh[0][0] < 0), disabled froxels, or points outside the froxel
    // frustum fall through to the traced lighting.
    bool   hasFroxel = false;
    float3 froxelLight = (float3)0.0;
    float  froxelBlend = 0.0;
    if (globalUniform.transparencyFroxelParams.x != 0u)
    {
        float froxSh[4][3];
        float froxFade;
        if (q2SampleTransparencyFroxelSh(surf.position, froxSh, froxFade))
        {
            if (globalUniform.transparencyFroxelParams.x == 2u)
            {
                return max(surfAlbedo * float3(0.0, 10.0, 0.0), (float3)0.0);
            }

            const float3 froxelWrap = 0.75 * q2TransparencyFroxelIrradiance(froxSh, orientedGeomN) +
                                      0.25 * q2TransparencyFroxelIrradiance(froxSh, -orientedGeomN);
            froxelLight = froxelWrap * (1.0 / M_PI);
            froxelBlend = q2TransparencyFroxelBlendWeight(froxFade);
            hasFroxel = true;
            if (froxelBlend >= 0.999)
            {
                return max(surfAlbedo * froxelLight, (float3)0.0);
            }
        }
    }

    const float unitScale = max(globalUniform.sceneUnitsPerHostUnit, 1e-3);
    const uint solidMask = globalUniform.rayCullMaskWorld & (~INSTANCE_MASK_REFRACT);
    const float3 frontPos = surfHit.hitPosition + trueTriN * (5e-4 * unitScale);
    const float3 backPos = surfHit.hitPosition - trueTriN * (5e-4 * unitScale);

    float3 direct = (float3)0.0;
    if (globalUniform.directionalLightExists != 0 && q2ClusterSeesSky(surf.cluster))
    {
        const DirectionalLight sun = decodeAsDirectionalLight(lightSources[LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET]);
        const LightSample light = sampleDirectionalLight(sun, surf.position, float2(0.5, 0.5));
        const float3 direction = safeNormalize(light.position - surf.position);
        const float nDotL = dot(orientedGeomN, direction);
        const float wrap = nDotL >= 0.0 ? (0.75 * nDotL) : (0.25 * (-nDotL));
        if (wrap > 0.0)
        {
            const float3 startPos = dot(trueTriN, direction) >= 0.0 ? frontPos : backPos;
            const float dist = length(light.position - startPos);
            if (waterSurfaceLightVisible(startPos, direction, dist, solidMask))
            {
                const float3 color = boostChroma(light.color);
                direct += light.dw * wrap * color * evalBRDFLambertian(1.0);
            }
        }
    }

    const int  gridCell = q2GetLightGridCell(surf.position);
    const uint gridCount = q2GetLightGridCount(gridCell);
    const uint candidateCount = min(gridCount, uint(SMOKE_CLUSTER_SCAN));

    for (uint i = 0u; i < candidateCount; i++)
    {
        const uint index = q2GetLightGridLight(gridCell, i);
        if (index == uint(LIGHT_INDEX_NONE) ||
            index < LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET ||
            index >= LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET + globalUniform.lightCount)
        {
            continue;
        }
        float memberPdf = 1.0;
        const LightSample light = sampleLightNee(lightSources[index], surf.position,
                                               float2(0.5, 0.5), float2(0.5, 0.5), memberPdf);
        const float3 direction = safeNormalize(light.position - surf.position);
        const float nDotL = dot(orientedGeomN, direction);
        const float wrap = nDotL >= 0.0 ? (0.75 * nDotL) : (0.25 * (-nDotL));
        if (light.dw > 0.0 && wrap > 0.0)
        {
            const float3 startPos = dot(trueTriN, direction) >= 0.0 ? frontPos : backPos;
            const float dist = length(light.position - startPos);
            if (waterSurfaceLightVisible(startPos, direction, dist, solidMask))
            {
                const float3 color = boostChroma(light.color);
                direct += light.dw * wrap * color * evalBRDFLambertian(1.0) / max(memberPdf, 1e-9);
            }
        }
    }

    float3 ambient = (surf.cluster == 0u || q2ClusterSeesSky(surf.cluster))
        ? getSkyAmbientMultiplied(orientedGeomN, SKY_DIFFUSE_BOUNCE_LOD)
        : (float3)0.0;
    if (globalUniform.lightVolumeParams.x > 0.5)
    {
        float lvSh[4][3];
        if (q2SampleLightVolumeShChebyshev(surf.position, lvSh))
        {
            ambient = max(q2EvalLightVolumeShIrradiance(lvSh, orientedGeomN) * (1.0 / M_PI), (float3)0.0);
        }
    }

    float3 totalLight = direct + ambient;
    if (hasFroxel)
    {
        totalLight = lerp(totalLight, froxelLight, froxelBlend);
    }
    return max(surfAlbedo * totalLight, (float3)0.0);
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
    const bool isWaterfall,
    const float dynamicWaveFoam,
    const bool useEnhancedWater,
    const bool isSlime,
    const int2 pix)
{
    const float effectiveDynFoam = (globalUniform.fixedAlbedo.x == 0.0) ? saturate(dynamicWaveFoam) : 0.0;
    const bool wantTex = useEnhancedWater && wp.textureBlend > 1e-4;
    const bool wantEdgeFoam = useEnhancedWater && wp.foamIntensity > 1e-4;
    if (!wantTex && !wantEdgeFoam && effectiveDynFoam <= 0.01)
    {
        return (float4)0.0;
    }

    float3 flowRight;
    float3 flowDir;
    float verticality;
    buildWaterFlowBasis(orientedGeomN, flowRight, flowDir, verticality);

    float3 texColor = (float3)0.0;
    float texCov = 0.0;
    if (wantTex && wTexId != MATERIAL_NO_TEXTURE)
    {
        const ShTriangle tr = getTriangle(wInstId, wCustomIdx, wGeomIdx, wPrimIdx);
        const float3 weights = float3(1.0 - bary.x - bary.y, bary);
        float2 uv = getSurfaceTexCoord(tr.geometryInstanceFlags, mul(tr.layerTexCoord[0], weights));
        const float3 ripple = waterN - orientedGeomN;
        uv += wp.scrollSpeed * globalUniform.time +
              float2(dot(ripple, flowRight), dot(ripple, flowDir)) * 0.025;
        const DerivativeSet derivs = getTriangleUVDerivativesFromRayCone(tr, trueTriN, rayCone, rayDir);
        const float4 texSample = getTextureSampleDerivSet(wTexId, uv, derivs, 0);

        texColor = clamp(texSample.rgb * tr.materialColors[0].rgb, (float3)0.0, (float3)1.0);
        if (wp.useCustomColor)
        {
            texColor *= lerp((float3)1.0, wp.color, 0.4);
        }
        const float lum = saturate(getLuminance(texColor));
        texCov = saturate(wp.textureBlend * texSample.a * (0.55 + 0.45 * lum));
    }

    float foamCov = 0.0;
    const float edgeMask = wantEdgeFoam
        ? computeWaterEdgeProximity(surfHit.hitPosition, orientedGeomN, trueTriN, flowRight, flowDir, isWaterfall, wp.foamWidth, pix)
        : 0.0;
    const float dynMask = (effectiveDynFoam > 0.04) ? saturate(effectiveDynFoam * 0.70) : 0.0;
    const float foamMask = max(edgeMask, dynMask);
    if (foamMask > 1e-3)
    {
        const float rawWaveSpeed = useEnhancedWater ? (globalUniform.waterWaveSpeed * wp.waveSpeed) : globalUniform.waterWaveSpeed;
        const float flowTime = globalUniform.time * max(rawWaveSpeed, 0.25);
        const float patternScale = (useEnhancedWater && wp.foamScale > 0.0) ? wp.foamScale : 1.8;
        const float foamNoise = sampleWaterFoamPattern(
            surfHit.hitPosition, orientedGeomN, flowTime, patternScale, foamMask, isWaterfall);
        if (edgeMask > 1e-3)
        {
            const float edgeAtten = saturate(edgeMask / foamMask);
            foamCov = saturate(foamNoise * edgeAtten * wp.foamIntensity);
        }
        if (dynMask > 1e-3)
        {
            const float dynAtten = saturate(dynMask / foamMask);
            const float dynCov = saturate(foamNoise * dynAtten * (useEnhancedWater ? 0.65 : 0.52));
            foamCov = saturate(foamCov + dynCov * (1.0 - foamCov));
        }
    }

    const float combinedCov = saturate(foamCov + texCov * (1.0 - foamCov));
    if (combinedCov <= 1e-4)
    {
        return (float4)0.0;
    }

    if (globalUniform.fixedAlbedo.x != 0.0)
    {
        return float4((float3)combinedCov, 1.0);
    }

    const float3 foamColor = useEnhancedWater
        ? wp.foamColor
        : (isSlime ? float3(0.45, 0.78, 0.24) : float3(0.82, 0.88, 0.92));
    const float3 surfAlbedo = (foamColor * foamCov + texColor * texCov * (1.0 - foamCov)) / combinedCov;
    const float3 lit = shadeWaterSurfaceLighting(surfHit, orientedGeomN, trueTriN, surfAlbedo, pix);
    return float4(lit * combinedCov, combinedCov);
}

#endif // Q2_REFL_REFR_SHADER

#endif // WATER_MATERIAL_HLSLI_
