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

// Independent implementation of standard froxel volumetric techniques; no reference
// renderer source is copied.

#define DESC_SET_TLAS 0
#define DESC_SET_LIGHT_SHAFT_PARAMS 1
#define DESC_SET_GLOBAL_UNIFORM 2
#define DESC_SET_LIGHT_SHAFT_VOLUME 3
#define DESC_SET_TEXTURES 4
#define DESC_SET_LIGHT_SOURCES 5
#define DESC_SET_CLOUD_SHADOW 6
#define DESC_SET_LIGHT_SHAFT_SMOKE 7
#define TRANSPARENCY_FROXELS_WRITEABLE 1

#include "ShaderCommonHLSLFunc.hlsli"
#include "LightShafts.hlsli"
#include "UnderwaterAtmosphere.hlsli"
#include "Light.hlsli"
#include "WaterMurkCommon.hlsli"
#include "BRDF.hlsli"
#include "CloudShadowWorld.hlsli"
#include "Q2LightGrid.hlsli"
#include "LightVolumeGpu.hlsli"
#include "TransparencyFroxels.hlsli"
#include "VolumetricSmokeCommon.hlsli"

[[vk::binding(0, DESC_SET_TLAS)]] RaytracingAccelerationStructure topLevelAS;
[[vk::binding(0, DESC_SET_LIGHT_SHAFT_PARAMS)]] ConstantBuffer<LightShaftVolumeParams_BT> params;
[[vk::binding(1, DESC_SET_LIGHT_SHAFT_PARAMS)]] Texture3D<float4> historyVolume;
[[vk::binding(2, DESC_SET_LIGHT_SHAFT_PARAMS)]] StructuredBuffer<uint> lightList;
[[vk::binding(3, DESC_SET_LIGHT_SHAFT_PARAMS)]] RWStructuredBuffer<uint> rayCounter;
[[vk::binding(4, DESC_SET_LIGHT_SHAFT_PARAMS)]] StructuredBuffer<float> sunVisibility;
[[vk::binding(5, DESC_SET_LIGHT_SHAFT_PARAMS)]] SamplerState historySampler;
[[vk::binding(6, DESC_SET_LIGHT_SHAFT_PARAMS)]] Texture2D<float2> depthBounds;
[[vk::binding(7, DESC_SET_LIGHT_SHAFT_PARAMS)]] Texture2D<float2> prevDepthBounds;
[[vk::binding(0, DESC_SET_LIGHT_SHAFT_VOLUME), vk::image_format("rgba16f")]] RWTexture3D<float4> lightShaftVolume;
[[vk::binding(0, DESC_SET_LIGHT_SHAFT_SMOKE)]] StructuredBuffer<ShVolumetricSmokePuff> smokePuffs;
[[vk::binding(1, DESC_SET_LIGHT_SHAFT_SMOKE)]] StructuredBuffer<ShVolumetricSmokeLit> smokeLit;
[[vk::binding(2, DESC_SET_LIGHT_SHAFT_SMOKE)]] StructuredBuffer<uint> smokeList;
[[vk::binding(3, DESC_SET_LIGHT_SHAFT_SMOKE)]] Texture3D<float4> smokeNoise3D;
[[vk::binding(4, DESC_SET_LIGHT_SHAFT_SMOKE)]] SamplerState smokeNoiseSampler;

static const float PI = 3.1415926535;
static const float LOCAL_SHAFT_PHASE_G = 0.2;

uint shaftPcgHash(uint v)
{
    const uint state = v * 747796405u + 2891336453u;
    const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float shaftRand01(inout uint rng)
{
    rng = shaftPcgHash(rng);
    return (float)(rng & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

float shaftPhase(float cosTheta, float asymmetry)
{
    const float k = 1.55 * asymmetry - 0.55 * asymmetry * asymmetry * asymmetry;
    const float denominator = 1.0 + k * cosTheta;
    return (1.0 - k * k) / (4.0 * PI * denominator * denominator);
}

float godRaysPhaseHG(float cosa, float g)
{
    const float gSqr = g * g;
    const float num = 1.0 - abs(g);
    const float denom = sqrt(max(1.0 - 2.0 * g * cosa + gSqr, 1e-6));
    const float fracVal = num / denom;
    const float scale = gSqr + (1.0 - gSqr) / (4.0 * PI);
    return scale * (fracVal * fracVal * fracVal);
}

float shaftDistanceAttenuation(float distance, float reach, float falloff)
{
    if (reach > 0.0 && distance >= reach)
    {
        return 0.0;
    }

    const float rCore = 0.75;
    const float r2 = rCore * rCore;
    const float f = clamp(falloff > 0.0 ? falloff : 1.0, 0.01, 4.0);
    const float radial = pow((1.0 + r2) / (distance * distance + r2), 0.5 * f);

    float window = 1.0;
    if (reach > 0.0)
    {
        const float ratio = distance / reach;
        const float w = saturate(1.0 - ratio * ratio);
        window = w * w;
    }

    return radial * window;
}

float shaftDiskDistanceAttenuation(float distance, float emitterRadius, float reach, float falloff)
{
    if (reach > 0.0 && distance >= reach)
    {
        return 0.0;
    }

    const float rCore = 0.75;
    const float r2 = rCore * rCore;
    const float f = clamp(falloff > 0.0 ? falloff : 1.0, 0.01, 4.0);
    const float d2 = distance * distance + emitterRadius * emitterRadius;
    const float radial = pow((1.0 + r2) / (d2 + r2), 0.5 * f);

    float window = 1.0;
    if (reach > 0.0)
    {
        const float ratio = distance / reach;
        const float w = saturate(1.0 - ratio * ratio);
        window = w * w;
    }

    return radial * window;
}

float shaftWorldMask(float3 p)
{
    const float3 distance = abs((p - params.worldCenter.xyz) * params.worldHalfSizeInv.xyz);
    const float edge = max(distance.x, max(distance.y, distance.z));
    return 1.0 - smoothstep(0.75, 1.5, edge);
}

void shaftMediumSigma(float3 p, out float fogSigma, out float shaftScatterSigma)
{
    const float mask = shaftWorldMask(p);
    const float ambientFogSigma = max(params.mediumSigma, 0.0) * mask;
    float localFogSigma = 0.0;

    for (int i = 0; i < MAX_FOG_VOLUMES; i++)
    {
        if (globalUniform.fogIsActive[i] == 0u)
        {
            continue;
        }

        const float3 mins = globalUniform.fogMins[i].xyz;
        const float3 maxs = globalUniform.fogMaxs[i].xyz;
        if (any(p < mins) || any(p > maxs))
        {
            continue;
        }

        const float density = dot(globalUniform.fogDensity[i].xyz, p) + globalUniform.fogDensity[i].w;
        localFogSigma += max(density, 0.0) * max(params.mediumLocalScale, 0.0);
    }

    fogSigma = max(ambientFogSigma + localFogSigma, 0.0);
    const float localShaftDensity = max(params.mediumEmissive.w, 0.0) * mask;
    shaftScatterSigma = max(localShaftDensity, fogSigma);
}

uint volumeHash(uint v)
{
    v ^= v >> 16u;
    v *= 0x7feb352du;
    v ^= v >> 15u;
    v *= 0x846ca68bu;
    v ^= v >> 16u;
    return v;
}

float3 volumeRayDirection(float2 cellUv)
{
    const float2 ndc = cellUv * 2.0 - 1.0;
    float4 farPoint = mul(globalUniform.volumeViewProjInv, float4(ndc, 1.0, 1.0));
    farPoint.xyz *= abs(farPoint.w) > 1e-6 ? (1.0 / farPoint.w) : 1.0;
    return normalize(farPoint.xyz - globalUniform.cameraPosition.xyz);
}

float3 volumeFroxelJitter(int3 cell, bool submergedMurkActive)
{
    if ((params.lightShaftCount == 0u && params.sunEnabled == 0u && !submergedMurkActive) ||
        params.temporalEnabled == 0u || params.historyValid == 0u)
    {
        return float3(0.5, 0.5, 0.5);
    }

    const uint frameSlot = globalUniform.frameId & 63u;
    const float3 base = frac(float3(0.5, 0.5, 0.5) +
                             (float)frameSlot * float3(0.8191725134, 0.6710436067, 0.5497004779));
    const float3 spatial = float3(
        frac((float)cell.x * 0.3819660113 + (float)cell.y * 0.6180339887 + (float)cell.z * 0.2360679775),
        frac((float)cell.x * 0.7182818285 + (float)cell.y * 0.3141592654 + (float)cell.z * 0.5772156649),
        frac((float)cell.x * 0.5284271247 + (float)cell.y * 0.8660254038 + (float)cell.z * 0.4142135624));
    return lerp(0.08, 0.92, frac(base + spatial));
}

uint volumeClusterIndex(int3 cell)
{
    const uint tilesX = max(params.tilesX, 1u);
    const uint tilesY = max(params.tilesY, 1u);
    const uint zBins = max(params.zBins, 1u);
    const uint tileSizeX = max(1u, (params.volumeSizeX + tilesX - 1) / tilesX);
    const uint tileSizeY = max(1u, (params.volumeSizeY + tilesY - 1) / tilesY);
    const uint sliceSize = max(1u, (params.volumeSizeZ + zBins - 1) / zBins);
    const uint tileX = min((uint)cell.x / tileSizeX, tilesX - 1u);
    const uint tileY = min((uint)cell.y / tileSizeY, tilesY - 1u);
    const uint zBin = min((uint)cell.z / sliceSize, zBins - 1u);
    return (zBin * tilesY + tileY) * tilesX + tileX;
}

float lightShaftVisibility(float3 origin, float3 target)
{
    const float3 delta = target - origin;
    const float distance = length(delta);

    if (distance <= 0.001)
    {
        return 1.0;
    }

    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER> query;

    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = delta / distance;
    ray.TMin = 0.001;
    ray.TMax = distance - 0.001;

    query.TraceRayInline(topLevelAS, RAY_FLAG_NONE,
                         (globalUniform.rayCullMaskWorld_Shadow & ~uint(INSTANCE_MASK_GLASS | INSTANCE_MASK_REFRACT)), ray);

    while (query.Proceed())
    {
    }

    return query.CommittedStatus() == COMMITTED_NOTHING ? 1.0 : 0.0;
}

#define Q2_FROXEL_SHADOW_EPS 0.0025
#define Q2_FROXEL_GRID_SCAN 16u

uint froxelShadowMask()
{
    const uint baseMask = (globalUniform.rayCullMaskWorld_Shadow != 0u)
        ? globalUniform.rayCullMaskWorld_Shadow
        : globalUniform.rayCullMaskWorld;
    return baseMask & ~uint(INSTANCE_MASK_GLASS | INSTANCE_MASK_REFRACT);
}

uint froxelSunSkyMask()
{
    const uint baseMask = (globalUniform.rayCullMaskWorld != 0u)
        ? globalUniform.rayCullMaskWorld
        : froxelShadowMask();
    return baseMask & ~uint(INSTANCE_MASK_GLASS | INSTANCE_MASK_REFRACT);
}

bool q2VolumeSceneUsesSkyGeometry()
{
    return ((globalUniform.rayCullMaskWorld & uint(INSTANCE_MASK_WORLD_2)) != 0u) &&
           ((globalUniform.rayCullMaskWorld_Shadow & uint(INSTANCE_MASK_WORLD_2)) == 0u);
}

float traceOpaqueWallDist(const float3 origin, const float3 dir, const float maxDistance)
{
    if (!(maxDistance > Q2_FROXEL_SHADOW_EPS))
    {
        return maxDistance + 1.0;
    }

    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER> query;

    RayDesc rayDesc;
    rayDesc.Origin = origin;
    rayDesc.Direction = dir;
    rayDesc.TMin = Q2_FROXEL_SHADOW_EPS;
    rayDesc.TMax = maxDistance;

    query.TraceRayInline(topLevelAS, RAY_FLAG_NONE, froxelShadowMask(), rayDesc);

    while (query.Proceed())
    {
    }

    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        return query.CommittedRayT();
    }

    return maxDistance + 1.0;
}

float traceLiquidExitDist(const float3 origin, const float3 dir, const float maxDistance)
{
    if (!(maxDistance > 0.01))
    {
        return maxDistance + 1.0;
    }

    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER> query;

    RayDesc rayDesc;
    rayDesc.Origin = origin;
    rayDesc.Direction = dir;
    rayDesc.TMin = 0.01;
    rayDesc.TMax = maxDistance;

    query.TraceRayInline(topLevelAS, RAY_FLAG_NONE, uint(INSTANCE_MASK_REFRACT), rayDesc);

    while (query.Proceed())
    {
    }

    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        return query.CommittedRayT();
    }

    return maxDistance + 1.0;
}

bool froxelSunVisible(const float3 origin, const float3 toSun, const float maxDistance)
{
    const bool usesSky = q2VolumeSceneUsesSkyGeometry();
    if (!(maxDistance > Q2_FROXEL_SHADOW_EPS * 2.0))
    {
        return !usesSky;
    }

    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER> query;

    RayDesc rayDesc;
    rayDesc.Origin = origin;
    rayDesc.Direction = toSun;
    rayDesc.TMin = Q2_FROXEL_SHADOW_EPS;
    rayDesc.TMax = max(Q2_FROXEL_SHADOW_EPS * 2.0, maxDistance - Q2_FROXEL_SHADOW_EPS);

    query.TraceRayInline(topLevelAS, RAY_FLAG_NONE, froxelSunSkyMask(), rayDesc);

    while (query.Proceed())
    {
    }

    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        return usesSky && ((query.CommittedInstanceID() & uint(INSTANCE_CUSTOM_INDEX_FLAG_SKY)) != 0u);
    }

    return !usesSky;
}

bool sampleVolumeHistory(int3 cell, float3 center, out float4 history, out float edgeFade)
{
    history = (float4)0;
    edgeFade = 0.0;
    if (params.temporalEnabled == 0u || params.historyValid == 0u)
    {
        return false;
    }

    const float4 clip = mul(globalUniform.volumeViewProj_Prev, float4(center, 1.0));
    if (!(clip.w > 0.000001))
    {
        return false;
    }

    const float2 uv = clip.xy * (0.5 / clip.w) + 0.5;
    if (any(uv < 0.0) || any(uv > 1.0))
    {
        return false;
    }

    const float nearPlane = shaftFroxelNear(globalUniform.volumeCameraNear);
    const float farPlane = shaftFroxelFar(globalUniform.volumeCameraNear, globalUniform.volumeCameraFar);
    const float radialDistance = length(center - params.prevCameraPosition.xyz);
    if (radialDistance < nearPlane || radialDistance > farPlane)
    {
        return false;
    }
    const float prevZNorm = shaftFroxelDistanceToSlice(radialDistance, nearPlane, farPlane);

    const uint2 volSizeXY = uint2(max(params.volumeSizeX, 1u), max(params.volumeSizeY, 1u));
    const int2 maxVolXY = int2((int)volSizeXY.x - 1, (int)volSizeXY.y - 1);
    const float2 texelPos = uv * float2(volSizeXY) - 0.5;
    const int2 b0 = int2(floor(texelPos));
    const float2 fracXY = saturate(texelPos - float2(b0));

    float4 histSum = (float4)0;
    float validW = 0.0;
    [unroll]
    for (int by = 0; by <= 1; by++)
    {
        const float wy = (by != 0) ? fracXY.y : (1.0 - fracXY.y);
        [unroll]
        for (int bx = 0; bx <= 1; bx++)
        {
            const float wx = (bx != 0) ? fracXY.x : (1.0 - fracXY.x);
            const float w = wx * wy;
            if (w <= 1e-6)
            {
                continue;
            }

            const int2 c = clamp(b0 + int2(bx, by), int2(0, 0), maxVolXY);
            if (params.depthBoundsEnabled != 0u)
            {
                const float2 pb = prevDepthBounds.Load(int3(c, 0));
                const float prevMinD = pb.x;
                const float prevMaxD = pb.y;
                if ((prevMaxD > 0.0 && radialDistance >= prevMaxD - 0.02) ||
                    (prevMinD > nearPlane &&
                     (prevMaxD - prevMinD) > 0.25 * max(prevMinD, 0.5) &&
                     radialDistance > prevMinD))
                {
                    continue;
                }
            }

            const float3 colUvw = float3((float2(c) + 0.5) / float2(volSizeXY), prevZNorm);
            const float4 tap = historyVolume.SampleLevel(historySampler, colUvw, 0.0);
            if (all(isfinite(tap)))
            {
                histSum += tap * w;
                validW += w;
            }
        }
    }

    if (validW < 0.25)
    {
        return false;
    }

    history = histSum / validW;
    edgeFade = saturate(min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y)) * 32.0);
    return true;
}

bool evaluateRectAreaShaft(const LightShaft_BT shaft, float3 evalPos, float3 toViewer,
                           float reach, float2 areaRnd, bool singleSampleArea,
                           out float3 outRadiance, out float3 outVisTarget)
{
    outRadiance = (float3)0;
    outVisTarget = shaft.positionRadius.xyz;

    const float3 origin = shaft.positionRadius.xyz;
    const float3 N = normalize(shaft.direction.xyz);
    const float3 rel = evalPos - origin;
    const float h = dot(N, rel);
    if (h <= 1e-4 || (reach > 0.0 && h >= reach))
    {
        return false;
    }

    const float3 U = normalize(shaft.tangentU.xyz);
    const float3 V = normalize(shaft.tangentV.xyz);
    const float halfU = shaft.tangentU.w;
    const float halfV = shaft.tangentV.w;

    const float uPerp = dot(rel, U);
    const float vPerp = dot(rel, V);
    const float uClosest = clamp(uPerp, -halfU, halfU);
    const float vClosest = clamp(vPerp, -halfV, halfV);
    const float3 closestPos = origin + U * uClosest + V * vClosest;

    const float du = uPerp - uClosest;
    const float dv = vPerp - vClosest;
    const float dClosest = sqrt(h * h + du * du + dv * dv);
    if (dClosest < 0.001 || (reach > 0.0 && dClosest >= reach))
    {
        return false;
    }

    const float cosClosest = h / dClosest;
    const float spotlight = (shaft.cone.y > 0.0)
        ? getSpotFactor(cosClosest, shaft.cone.x, shaft.cone.y)
        : sqrt(cosClosest);
    if (!(spotlight > 0.0))
    {
        return false;
    }

    const float rectArea = max(4.0 * halfU * halfV, 1e-8);
    const float polyArea = shaft.positionRadius.w > 0.0
        ? (PI * shaft.positionRadius.w * shaft.positionRadius.w)
        : rectArea;
    const float meanEmiss = max(shaft.surface.w, 0.0);
    if (!(polyArea > 0.0) || !(meanEmiss > 0.0))
    {
        return false;
    }

    const float falloff = shaft.emission.z > 0.0 ? shaft.emission.z : 1.0;
    const float atten = shaftDistanceAttenuation(dClosest, reach, falloff);
    const float dw = safeSolidAngle(meanEmiss * polyArea * cosClosest * atten);
    if (!(dw > 0.0))
    {
        return false;
    }

    const float3 lightDir = (evalPos - closestPos) / dClosest;
    const float phase = shaftPhase(dot(-lightDir, toViewer), LOCAL_SHAFT_PHASE_G);
    outRadiance = shaft.color.rgb * (spotlight * dw * phase);
    if (max(outRadiance.r, max(outRadiance.g, outRadiance.b)) <= 1e-7)
    {
        return false;
    }

    float3 visPos = closestPos;
    if (singleSampleArea)
    {
        float uLo = -halfU;
        float uHi = halfU;
        float vLo = -halfV;
        float vHi = halfV;
        if (shaft.cone.y > 0.0)
        {
            const float rCone = h * sqrt(max(1.0 - shaft.cone.y * shaft.cone.y, 0.0)) /
                                max(shaft.cone.y, 0.05);
            uLo = max(uLo, uPerp - rCone);
            uHi = min(uHi, uPerp + rCone);
            vLo = max(vLo, vPerp - rCone);
            vHi = min(vHi, vPerp + rCone);
        }
        if (uLo < uHi && vLo < vHi)
        {
            visPos = origin + U * lerp(uLo, uHi, areaRnd.x) + V * lerp(vLo, vHi, areaRnd.y);
        }
    }

    outVisTarget = visPos + N * 0.002;
    return true;
}

bool evaluateProjectedAreaCandidate(const LightShaft_BT shaft, float3 evalPos, float3 toViewer,
                                    float reach, float2 areaRnd, bool singleSampleArea,
                                    out float3 outRadiance, out float3 outVisTarget)
{
    outRadiance = (float3)0;
    outVisTarget = shaft.positionRadius.xyz;

    TexturedAreaLight tal;
    float powerScale = 1.0;

    if ((uint)shaft.surface.y > 0u)
    {
        const ShDtalMember m = dtalMembers[(uint)shaft.surface.x];
        tal.A = m.A;
        tal.B = m.B;
        tal.C = m.C;
        tal.normal = dot(m.normal, m.normal) > 1e-6 ? m.normal : shaft.direction.xyz;
        tal.area = m.area > 0.0
            ? m.area
            : (shaft.positionRadius.w > 0.0 ? (PI * shaft.positionRadius.w * shaft.positionRadius.w) : 0.0);
        tal.textureIndex = asfloat((uint)shaft.surface.z);
        tal.meanEmiss = shaft.surface.w;
        tal.coneCosInner = shaft.cone.x;
        tal.coneCosOuter = shaft.cone.y;
        tal.projector = 1.0;
        tal.numVerts = clamp((int)m.numVerts, 0, MAX_TEXTURED_AREA_LIGHT_VERTS);
        tal.color = shaft.color.rgb;
        for (int v = 0; v < MAX_TEXTURED_AREA_LIGHT_VERTS; v++)
        {
            tal.uvVerts[v] = m.uv[v];
        }
    }
    else if (shaft.source.x > 0.5)
    {
        const uint lightIndex = (uint)shaft.source.x - 1u;
        const ShLightEncoded encoded = lightSources[lightIndex];
        if (encoded.lightType != LIGHT_TYPE_TEXTURED_AREA)
        {
            return false;
        }
        tal = decodeAsTexturedAreaLight(encoded);
        powerScale = max(shaft.source.y, 0.0);
    }
    else
    {
        return false;
    }

    const float normalLen2 = dot(tal.normal, tal.normal);
    if (!(normalLen2 > 1e-6))
    {
        return false;
    }
    tal.normal = tal.normal * rsqrt(normalLen2);

    const float2 rnd = singleSampleArea ? areaRnd : float2(0.5, 0.5);
    const LightSample ls = sampleProjectedAreaLight(tal, evalPos, rnd);
    if (!(ls.dw > 0.0))
    {
        return false;
    }

    const float3 fromLight = evalPos - ls.position;
    const float distToLight = length(fromLight);
    if (distToLight < 0.001 || (reach > 0.0 && distToLight >= reach))
    {
        return false;
    }

    const float3 lightDir = fromLight / distToLight;
    const float cosNL = max(dot(tal.normal, lightDir), 0.0);
    const float emiss = (asuint(tal.textureIndex) != 0u) ? 1.0 : max(tal.meanEmiss, 0.0);
    const float falloff = shaft.emission.z > 0.0 ? shaft.emission.z : 1.0;
    const float shapedDw = safeSolidAngle(
        emiss * max(tal.area, 0.0) * cosNL * shaftDistanceAttenuation(distToLight, reach, falloff));
    const float phase = shaftPhase(dot(-lightDir, toViewer), LOCAL_SHAFT_PHASE_G);
    outRadiance = ls.color * (shapedDw * powerScale * phase);
    outVisTarget = ls.position + tal.normal * 0.002;
    return max(outRadiance.r, max(outRadiance.g, outRadiance.b)) > 1e-7;
}

bool evaluateSpotDiskShaft(const LightShaft_BT shaft, float3 evalPos, float3 toViewer,
                           float reach, float2 areaRnd, bool singleSampleArea,
                           out float3 outRadiance, out float3 outVisTarget)
{
    outRadiance = (float3)0;
    const float3 origin = shaft.positionRadius.xyz;
    const float radius = max(shaft.positionRadius.w, 0.001);
    const float3 N = normalize(shaft.direction.xyz);
    outVisTarget = origin + N * 0.002;

    const float3 rel = evalPos - origin;
    const float h = dot(rel, N);
    if (h <= 1e-4 && shaft.cone.y >= 0.0)
    {
        return false;
    }

    const float3 tangent = rel - N * h;
    const float rPerp = length(tangent);
    const float dRim = max(rPerp - radius, 0.0);
    const float dClosest = sqrt(h * h + dRim * dRim);
    if (dClosest < 0.001 || (reach > 0.0 && dClosest >= reach))
    {
        return false;
    }

    const float cosClosest = h / dClosest;
    const float spotlight = getSpotFactor(cosClosest, shaft.cone.x, shaft.cone.y);
    if (!(spotlight > 0.0))
    {
        return false;
    }

    const float3 radialDir = rPerp > 1e-6 ? (tangent / rPerp) : (float3)0;
    const float3 closestPos = origin + radialDir * min(rPerp, radius);

    float3 visPos = closestPos;
    if (singleSampleArea && radius > 0.002)
    {
        const float3x3 basis = getONB(N);
        const float3 uAxis = getColumn(basis, 0);
        const float3 vAxis = getColumn(basis, 1);
        if (shaft.cone.y > 0.0 && h > 1e-4)
        {
            const float rCone = h * sqrt(max(1.0 - shaft.cone.y * shaft.cone.y, 0.0)) /
                                max(shaft.cone.y, 0.05);
            const float2 pCenter = float2(dot(closestPos - origin, uAxis),
                                          dot(closestPos - origin, vAxis));
            float2 pt = pCenter + sampleDisk(min(radius, rCone), areaRnd.x, areaRnd.y);
            const float ptLen = length(pt);
            if (ptLen > radius)
            {
                pt *= radius / ptLen;
            }
            visPos = origin + uAxis * pt.x + vAxis * pt.y;
        }
        else
        {
            const float2 disk = sampleDisk(radius, areaRnd.x, areaRnd.y);
            visPos = origin + uAxis * disk.x + vAxis * disk.y;
        }
    }

    const float falloff = shaft.emission.z > 0.0 ? shaft.emission.z : 1.0;
    const float atten = shaftDiskDistanceAttenuation(dClosest, radius, reach, falloff);
    const float3 lightDir = (evalPos - closestPos) / dClosest;
    const float phase = shaftPhase(dot(-lightDir, toViewer), LOCAL_SHAFT_PHASE_G);
    outRadiance = shaft.color.rgb * (spotlight * atten * phase);
    outVisTarget = visPos + N * 0.002;
    return max(outRadiance.r, max(outRadiance.g, outRadiance.b)) > 1e-7;
}

bool evaluateSourceLightCandidate(const LightShaft_BT shaft, float3 evalPos, float3 toViewer,
                                  float reach, uint samples, float2 areaRnd, bool singleSampleArea,
                                  out float3 outRadiance, out float3 outVisTarget)
{
    outRadiance = (float3)0;
    outVisTarget = shaft.positionRadius.xyz;

    const uint lightIndex = (uint)shaft.source.x - 1u;
    const ShLightEncoded encoded = lightSources[lightIndex];
    const float powerScale = max(shaft.source.y, 0.0);
    const float falloff = shaft.emission.z > 0.0 ? shaft.emission.z : 1.0;

    float3 sampleSum = (float3)0;
    float3 visTargetSum = (float3)0;
    float visWeightSum = 0.0;
    const uint sampleCount = singleSampleArea ? 1u : samples;
    const float invSamples = 1.0 / (float)sampleCount;

    for (uint sy = 0; sy < sampleCount; sy++)
    {
        for (uint sx = 0; sx < sampleCount; sx++)
        {
            const float2 rnd = singleSampleArea
                ? areaRnd
                : float2(((float)sx + 0.5) * invSamples, ((float)sy + 0.5) * invSamples);
            const LightSample ls = sampleLight(encoded, evalPos, rnd);
            if (!(ls.dw > 0.0))
            {
                continue;
            }

            const float3 fromLight = evalPos - ls.position;
            const float distToLight = length(fromLight);
            if (distToLight < 0.001 || (reach > 0.0 && distToLight >= reach))
            {
                continue;
            }

            const float shapedDw = safeSolidAngle(
                ls.dw * (distToLight * distToLight) * shaftDistanceAttenuation(distToLight, reach, falloff));
            if (!(shapedDw > 0.0))
            {
                continue;
            }

            const float phase = shaftPhase(dot(-fromLight / distToLight, toViewer), LOCAL_SHAFT_PHASE_G);
            const float3 contrib = ls.color * (shapedDw * powerScale * phase);
            const float lum = max(contrib.r, max(contrib.g, contrib.b));
            if (lum <= 1e-8)
            {
                continue;
            }

            sampleSum += contrib;
            visTargetSum += ls.position * lum;
            visWeightSum += lum;
        }
    }

    if (!(visWeightSum > 0.0))
    {
        return false;
    }

    outRadiance = sampleSum / (float)(sampleCount * sampleCount);
    const float3 dir = shaft.direction.xyz;
    const float3 normalOffset = dot(dir, dir) > 1e-6 ? normalize(dir) * 0.002 : (float3)0;
    outVisTarget = (visTargetSum / visWeightSum) + normalOffset;
    return max(outRadiance.r, max(outRadiance.g, outRadiance.b)) > 1e-7;
}

bool evaluateAnalyticShaftCandidate(const LightShaft_BT shaft, float3 evalPos, float3 toViewer,
                                   float reach, out float3 outRadiance, out float3 outVisTarget)
{
    outRadiance = (float3)0;
    const float3 emitter = shaft.positionRadius.xyz;
    const float3 direction = shaft.direction.xyz;
    const bool hasDir = dot(direction, direction) > 1e-6;
    outVisTarget = emitter + (hasDir ? normalize(direction) * 0.002 : (float3)0);

    const float3 fromLight = evalPos - emitter;
    const float distToLight = length(fromLight);
    if (distToLight <= 0.001 || (reach > 0.0 && distToLight >= reach))
    {
        return false;
    }

    float cone = 1.0;
    if (hasDir)
    {
        const float cosAngle = dot(fromLight / distToLight, normalize(direction));
        cone = smoothstep(shaft.cone.y, max(shaft.cone.x, shaft.cone.y + 1e-4), cosAngle);
    }
    if (!(cone > 0.0))
    {
        return false;
    }

    const float radius = max(shaft.positionRadius.w, 0.001);
    const float falloff = shaft.emission.z > 0.0 ? shaft.emission.z : 1.0;
    const float attenuation = (radius * radius) * shaftDistanceAttenuation(distToLight, reach, falloff);
    const float3 emitted = shaft.color.rgb * (cone * attenuation);
    if (max(emitted.r, max(emitted.g, emitted.b)) <= 1e-7)
    {
        return false;
    }

    const float phase = shaftPhase(dot(-fromLight / distToLight, toViewer), LOCAL_SHAFT_PHASE_G);
    outRadiance = emitted * phase;
    return true;
}

bool evaluateShaftCandidate(const LightShaft_BT shaft, float3 segStart, float3 segEnd,
                            float evalT, float3 toViewer, float2 areaRnd, bool singleSampleArea,
                            out float3 outRadiance, out float3 outEvalPos, out float3 outVisTarget)
{
    outRadiance = (float3)0;
    outEvalPos = lerp(segStart, segEnd, evalT);
    outVisTarget = shaft.positionRadius.xyz;

    float3 pa = segStart;
    float3 pb = segEnd;
    float segWeight = 1.0;

    const float3 dir = shaft.direction.xyz;
    const float dirLen2 = dot(dir, dir);
    if (dirLen2 > 1e-6 && shaft.cone.y >= -1e-4)
    {
        const float3 N = dir * rsqrt(dirLen2);
        const float minH = 0.01;
        const float h0 = dot(N, segStart - shaft.positionRadius.xyz);
        const float h1 = dot(N, segEnd - shaft.positionRadius.xyz);
        if (h0 < minH && h1 < minH)
        {
            return false;
        }

        float s0 = 0.0;
        float s1 = 1.0;
        if (h0 < minH || h1 < minH)
        {
            const float split = clamp((minH - h0) / (h1 - h0), 0.0, 1.0);
            if (h0 < minH)
            {
                s0 = split;
            }
            else
            {
                s1 = split;
            }
        }

        segWeight = saturate(s1 - s0);
        if (segWeight <= 1e-4)
        {
            return false;
        }

        pa = lerp(segStart, segEnd, s0);
        pb = lerp(segStart, segEnd, s1);
    }

    const float3 evalPos = lerp(pa, pb, evalT);
    outEvalPos = evalPos;

    const float reach = shaft.emission.y;
    const float boundsRadius = max(shaft.source.w, shaft.positionRadius.w);
    if (reach > 0.0 && length(evalPos - shaft.positionRadius.xyz) - boundsRadius > reach)
    {
        return false;
    }

    if (!shaftConeAllows(shaft, evalPos, boundsRadius))
    {
        return false;
    }

    const uint samples = max(1u, min(params.lightShaftSamples, 2u));
    float3 radiance = (float3)0;
    float3 visTarget = shaft.positionRadius.xyz;
    bool hasCandidate = false;
    const bool hasRectExtent = shaft.tangentU.w > 0.0 && shaft.tangentV.w > 0.0 &&
                               dot(shaft.tangentU.xyz, shaft.tangentU.xyz) > 1e-6 &&
                               dot(shaft.tangentV.xyz, shaft.tangentV.xyz) > 1e-6;
    const bool hasDirection = dirLen2 > 1e-6;

    if (shaft.emission.x > 0.5 && (shaft.surface.y > 0.5 || shaft.source.x > 0.5))
    {
        hasCandidate = evaluateProjectedAreaCandidate(shaft, evalPos, toViewer, reach,
                                                      areaRnd, singleSampleArea, radiance, visTarget);
    }
    else if (hasRectExtent)
    {
        hasCandidate = evaluateRectAreaShaft(shaft, evalPos, toViewer, reach,
                                             areaRnd, singleSampleArea, radiance, visTarget);
    }
    else if (hasDirection)
    {
        hasCandidate = evaluateSpotDiskShaft(shaft, evalPos, toViewer, reach,
                                             areaRnd, singleSampleArea, radiance, visTarget);
    }
    else if (shaft.source.x > 0.5)
    {
        hasCandidate = evaluateSourceLightCandidate(shaft, evalPos, toViewer, reach, samples,
                                                    areaRnd, singleSampleArea, radiance, visTarget);
    }
    else
    {
        hasCandidate = evaluateAnalyticShaftCandidate(shaft, evalPos, toViewer, reach,
                                                      radiance, visTarget);
    }

    outRadiance = radiance * segWeight;
    outEvalPos = evalPos;
    outVisTarget = visTarget;
    return hasCandidate && max(outRadiance.r, max(outRadiance.g, outRadiance.b)) > 1e-7;
}

bool froxelShadowVisible(const float3 origin, const float3 dir, const float maxDistance)
{
    if (!(maxDistance > Q2_FROXEL_SHADOW_EPS * 2.0))
    {
        return true;
    }

    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH |
             RAY_FLAG_SKIP_CLOSEST_HIT_SHADER> query;

    RayDesc rayDesc;
    rayDesc.Origin = origin;
    rayDesc.Direction = dir;
    rayDesc.TMin = Q2_FROXEL_SHADOW_EPS;
    rayDesc.TMax = max(Q2_FROXEL_SHADOW_EPS, maxDistance - Q2_FROXEL_SHADOW_EPS);

    query.TraceRayInline(topLevelAS,
                         RAY_FLAG_NONE,
                         froxelShadowMask(),
                         rayDesc);

    while (query.Proceed())
    {
    }

    return query.CommittedStatus() == COMMITTED_NOTHING;
}

bool sampleLightVolumeShVisibilityAwareBox(
    const bool isCascade,
    const uint volumeIndex,
    const uint volumeTagId,
    const float3 boxOrigin,
    const float3 halfExtents,
    const float3 position,
    out float outSh[4][3])
{
    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            outSh[band][channel] = 0.0;
        }
    }

    const uint dim = isCascade ? Q2_LIGHT_VOLUME_DIM : Q2_LIGHT_VOLUME_LOCAL_DIM;
    const float3 cellSize3 = (halfExtents * 2.0) / float(dim);
    const float minCellSize = min(cellSize3.x, min(cellSize3.y, cellSize3.z));
    const float3 index = (position - boxOrigin) / cellSize3 + float(dim) * 0.5;

    int3 base;
    float3 frac;
    for (uint axis = 0u; axis < 3u; axis++)
    {
        const float baseValue = floor(index[axis] - 0.5);
        base[axis] = clamp(int(baseValue), 0, int(dim) - 2);
        frac[axis] = clamp(index[axis] - 0.5 - float(base[axis]), 0.0, 1.0);
    }

    const int3 gridBase = isCascade ? q2LightVolumeCascadeBaseCell(volumeIndex) : int3(0, 0, 0);
    const uint localVolumeStart = Q2_LIGHT_VOLUME_CASCADE_PROBE_COUNT +
        volumeIndex * Q2_LIGHT_VOLUME_PROBES_PER_LOCAL;

    const uint maxAtlasProbes = globalUniform.lightVolumeAtlasParams.w;
    const bool atlasReady = (globalUniform.lightVolumeAtlasParams.x > 0u && maxAtlasProbes > 0u);
    float weightSum = 0.0;

    for (uint dz = 0u; dz < 2u; dz++)
    {
        const float wz = dz != 0u ? frac.z : (1.0 - frac.z);
        for (uint dy = 0u; dy < 2u; dy++)
        {
            const float wy = dy != 0u ? frac.y : (1.0 - frac.y);
            for (uint dx = 0u; dx < 2u; dx++)
            {
                const float wx = dx != 0u ? frac.x : (1.0 - frac.x);
                const int3 cellCoord = gridBase + base + int3(int(dx), int(dy), int(dz));
                const uint probeIdx = isCascade
                    ? q2LightVolumeCascadeToroidalIndex(volumeIndex, cellCoord)
                    : (localVolumeStart + uint((cellCoord.z * int(dim) + cellCoord.y) * int(dim) + cellCoord.x));
                if (probeIdx >= Q2_LIGHT_VOLUME_TOTAL_PROBES)
                {
                    continue;
                }

                const ShLightVolumeProbe probe = lightVolumeProbes[probeIdx];
                const uint expectedTag = q2LightVolumePackCellTag(volumeTagId, cellCoord);
                const float validity = probe.meta.x;
                if (asuint(probe.meta.w) != expectedTag || !isfinite(validity) || !(validity > 0.0))
                {
                    continue;
                }

                const float3 probePos = isCascade
                    ? ((float3(cellCoord) + 0.5) * cellSize3.x)
                    : (boxOrigin - halfExtents + (float3(cellCoord) + 0.5) * cellSize3);

                float w = wx * wy * wz * min(validity, 1.0);
                const float3 toProbe = probePos - position;
                const float dist = length(toProbe);

                float dirMeanDist = probe.meta.y;
                float dirMeanDistSq = probe.meta.z;
                if (atlasReady && probeIdx < maxAtlasProbes && dist > 1e-4)
                {
                    const int2 tileOrigin = q2ProbeAtlasOrigin(probeIdx);
                    const float2 visUv = q2OctaEncode(-toProbe / dist);
                    const float2 visMoments = q2SampleOctaVisTile4Tap(tileOrigin, visUv);
                    if (isfinite(visMoments.x) && visMoments.x > 0.0)
                    {
                        dirMeanDist = visMoments.x;
                        dirMeanDistSq = isfinite(visMoments.y) ? visMoments.y : probe.meta.z;
                    }
                }

                if (isfinite(dirMeanDist) && dirMeanDist > 0.0 && dist > dirMeanDist)
                {
                    const float safeMeanSq = isfinite(dirMeanDistSq) ? dirMeanDistSq : (dirMeanDist * dirMeanDist);
                    const float minVar = (minCellSize * 0.05) * (minCellSize * 0.05);
                    const float variance = max(abs(safeMeanSq - dirMeanDist * dirMeanDist), minVar);
                    const float diff = dist - dirMeanDist;
                    const float chebyshev = variance / (variance + diff * diff);
                    w *= chebyshev * chebyshev * chebyshev;
                }

                if (w <= 0.015)
                {
                    continue;
                }

                // Opaque wall visibility guard prevents thin exterior walls from leaking outdoor
                // Light Volume irradiance into indoor fog cells.
                if (dist > Q2_FROXEL_SHADOW_EPS * 2.0 &&
                    !froxelShadowVisible(position, toProbe / dist, dist))
                {
                    continue;
                }

                for (uint band = 0u; band < 4u; band++)
                {
                    for (uint channel = 0u; channel < 3u; channel++)
                    {
                        outSh[band][channel] += probe.sh[band][channel] * w;
                    }
                }
                weightSum += w;
            }
        }
    }

    if (!(weightSum > 1e-4))
    {
        return false;
    }

    // Clamp renormalization floor so a single corner peeking past an occluder or Chebyshev attenuation
    // cannot be boosted back up to 100% intensity as an isolated bright froxel spot.
    const float invWeight = 1.0 / max(weightSum, 0.25);
    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            outSh[band][channel] *= invWeight;
        }
    }

    return true;
}

bool sampleLightVolumeShVisibilityAware(const float3 position, out float outSh[4][3])
{
    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            outSh[band][channel] = 0.0;
        }
    }

    if (!(globalUniform.lightVolumeParams.x > 0.0))
    {
        return false;
    }

    float warmupWeight = 0.0;
    bool hasLocal = false;
    float localSh[4][3];
    const int local = q2LightVolumeFindLocalEx(position, warmupWeight);
    if (local >= 0)
    {
        const uint slot = uint(local);
        const float4 row0 = q2LightVolumeLocal[1u + slot * 2u];
        const float4 row1 = q2LightVolumeLocal[1u + slot * 2u + 1u];
        const uint tagId = q2LightVolumeLocalTagId(slot, row1.w);
        if (sampleLightVolumeShVisibilityAwareBox(false, slot, tagId, row0.xyz, row1.xyz,
                                                  position, localSh))
        {
            if (warmupWeight >= 0.999)
            {
                outSh = localSh;
                return true;
            }
            hasLocal = true;
        }
    }

    const int firstCascade = q2LightVolumeFindCascade(position);
    if (firstCascade >= 0)
    {
        for (uint cascade = uint(firstCascade); cascade < Q2_LIGHT_VOLUME_CASCADES; cascade++)
        {
            const float half = q2LightVolumeBounds(cascade) * 0.5;
            const float3 origin = q2LightVolumeCascadeOrigin(cascade);
            if (sampleLightVolumeShVisibilityAwareBox(true, cascade, cascade, origin, (float3)half,
                                                      position, outSh))
            {
                if (hasLocal)
                {
                    for (uint b = 0u; b < 4u; b++)
                    {
                        for (uint c = 0u; c < 3u; c++)
                        {
                            outSh[b][c] = lerp(outSh[b][c], localSh[b][c], warmupWeight);
                        }
                    }
                }
                return true;
            }
        }
    }

    if (hasLocal)
    {
        outSh = localSh;
        return true;
    }

    return false;
}

void writeInvalidFroxelProbe(const uint probeIndex)
{
    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            transparencyFroxels[probeIndex].sh[band][channel] = 0.0;
        }
    }
    transparencyFroxels[probeIndex].sh[0][0] = -1.0;
}

// The froxel's direct light: the sun (shadowed, cloud transmittance) and the two brightest
// Light Grid candidates (shadowed). Shared by the froxel fill and the fog's fallback when the
// fog volume and the froxel volume have different dimensions, so both see the same light.
// outSunE is the sun's irradiance towards the sun direction (0 when occluded or absent).
void accumulateFroxelSun(const float3 position, inout float sh[4][3], out float3 outSunE)
{
    outSunE = (float3)0.0;
    if (globalUniform.directionalLightExists == 0)
    {
        return;
    }

    const DirectionalLight sun = decodeAsDirectionalLight(lightSources[LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET]);
    const LightSample sunSample = sampleDirectionalLight(sun, position, float2(0.5, 0.5));
    const float3 diff = sunSample.position - position;
    const float dist = length(diff);
    if (dist > 1e-5 && sunSample.dw > 0.0 && (getLuminance(sunSample.color) * sunSample.dw) > 1e-6)
    {
        const float3 toSun = diff / dist;
        if (froxelSunVisible(position, toSun, dist))
        {
            const float cloudTrans = getCloudSunTransmittance(position, toSun, true);
            outSunE = sunSample.color * (sunSample.dw * cloudTrans);
            q2TransparencyFroxelAccumulate(toSun, outSunE, sh);
        }
    }
}

// Top-2 Light Grid candidates by unshadowed luminance. With singleSample the pair is reduced to
// one stochastic pick proportional to luminance (weight sum / picked weight keeps the estimate
// unbiased), which the fog's temporal accumulation integrates, so the fallback costs one ray.
void accumulateFroxelGridLights(const float3 position, const bool singleSample, const uint rngSeed,
                                const bool softenLiquidCones, const float liquidDepthFrac,
                                const float liquidMurkSoftness,
                                inout float sh[4][3])
{
    const int gridCell = q2GetLightGridCell(position);
    const uint gridCount = q2GetLightGridCount(gridCell);
    if (gridCount == 0u)
    {
        return;
    }

    const uint count = min(gridCount, Q2_FROXEL_GRID_SCAN);
    float bestLum[2] = { 0.0, 0.0 };
    float3 bestPos[2] = { (float3)0.0, (float3)0.0 };
    float3 bestRad[2] = { (float3)0.0, (float3)0.0 };

    for (uint i = 0u; i < count; i++)
    {
        const uint li = q2GetLightGridLight(gridCell, i);
        if (li == uint(LIGHT_INDEX_NONE) ||
            li < uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) ||
            li >= uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) + globalUniform.lightCount)
        {
            continue;
        }

        float memberPdf = 1.0;
        LightSample s;
        if (softenLiquidCones)
        {
            s = waterMurkSampleSoftLight(lightSources[li], position, float2(0.5, 0.5), float2(0.5, 0.5),
                                         liquidDepthFrac, liquidMurkSoftness, memberPdf);
        }
        else
        {
            s = sampleLightNee(lightSources[li], position, float2(0.5, 0.5), float2(0.5, 0.5), memberPdf);
        }
        const float3 lDiff = s.position - position;
        const float dist2 = dot(lDiff, lDiff);
        const float softCoreReg = dist2 / (dist2 + 0.25);
        const float dw = (memberPdf > 1e-6 ? (s.dw / memberPdf) : 0.0) * softCoreReg;
        const float lum = getLuminance(s.color) * dw;
        if (!(lum > 1e-6))
        {
            continue;
        }

        if (lum > bestLum[0])
        {
            bestLum[1] = bestLum[0];
            bestPos[1] = bestPos[0];
            bestRad[1] = bestRad[0];
            bestLum[0] = lum;
            bestPos[0] = s.position;
            bestRad[0] = s.color * dw;
        }
        else if (lum > bestLum[1])
        {
            bestLum[1] = lum;
            bestPos[1] = s.position;
            bestRad[1] = s.color * dw;
        }
    }

    uint first = 0u;
    uint last = 1u;
    float scale = 1.0;
    if (singleSample && bestLum[1] > 1e-6)
    {
        const float lumSum = bestLum[0] + bestLum[1];
        uint rng = rngSeed;
        const uint pick = (shaftRand01(rng) * lumSum < bestLum[0]) ? 0u : 1u;
        first = pick;
        last = pick;
        scale = lumSum / bestLum[pick];
    }
    else if (!singleSample && bestLum[1] <= bestLum[0] * 0.05)
    {
        last = 0u;
    }

    for (uint k = first; k <= last; k++)
    {
        if (bestLum[k] > 1e-6)
        {
            const float3 diff = bestPos[k] - position;
            const float dist = length(diff);
            if (dist > 1e-5)
            {
                const float3 toLight = diff / dist;
                if (froxelShadowVisible(position, toLight, dist))
                {
                    float3 rad = bestRad[k] * scale;
                    const float contribLum = getLuminance(rad);
                    if (contribLum > 16.0)
                    {
                        rad *= 16.0 / contribLum;
                    }
                    q2TransparencyFroxelAccumulate(toLight, rad, sh);
                }
            }
        }
    }
}

// Fills this thread's froxel probe and returns its L0 coefficients split into the total and the
// sun's share (outSunSh0 = sunE * Y00), so the fog can drop the sun it already scatters itself.
bool fillTransparencyFroxelSh(const uint3 cell, const uint3 froxelDim,
                              out float3 outSh0, out float3 outSunSh0)
{
    outSh0 = (float3)0.0;
    outSunSh0 = (float3)0.0;
    const uint probeIndex = (cell.z * froxelDim.y + cell.y) * froxelDim.x + cell.x;

    if (!(globalUniform.lightVolumeParams.x > 0.5))
    {
        writeInvalidFroxelProbe(probeIndex);
        return false;
    }

    const float3 position = q2TransparencyFroxelCellWorldPos(cell, froxelDim);
    const float3 fromCam = position - globalUniform.cameraPosition.xyz;
    const float camDist = length(fromCam);
    if (camDist > Q2_FROXEL_SHADOW_EPS * 2.0 &&
        !froxelShadowVisible(globalUniform.cameraPosition.xyz, fromCam / camDist, camDist))
    {
        writeInvalidFroxelProbe(probeIndex);
        return false;
    }

    float sh[4][3];
    const bool hasVolume = sampleLightVolumeShVisibilityAware(position, sh) && isfinite(sh[0][0]);
    if (!hasVolume)
    {
        writeInvalidFroxelProbe(probeIndex);
        return false;
    }

    float3 sunE;
    accumulateFroxelSun(position, sh, sunE);
    accumulateFroxelGridLights(position, false, 0u, false, 0.0, 1.0, sh);

    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            const float value = isfinite(sh[band][channel]) ? sh[band][channel] : 0.0;
            transparencyFroxels[probeIndex].sh[band][channel] =
                (band == 0u) ? max(value, 0.0) : value;
        }
    }

    outSh0 = float3(
        max(isfinite(sh[0][0]) ? sh[0][0] : 0.0, 0.0),
        max(isfinite(sh[0][1]) ? sh[0][1] : 0.0, 0.0),
        max(isfinite(sh[0][2]) ? sh[0][2] : 0.0, 0.0));
    outSunSh0 = min(sunE * 0.282095, outSh0);
    return true;
}

[numthreads(4, 4, 4)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const int3 cell = int3(dispatchThreadID);
    const uint3 cellU = dispatchThreadID;

    const bool froxelPrepopulated = params.prevCameraPosition.w > 0.5;
    const uint3 froxelDim = q2TransparencyFroxelDim();
    const bool froxelActive = !froxelPrepopulated &&
                              globalUniform.transparencyFroxelParams.x != 0u &&
                              froxelDim.x > 0u && froxelDim.y > 0u && froxelDim.z > 0u &&
                              all(cellU < froxelDim);

    uint volTexW = 0u, volTexH = 0u, volTexD = 0u;
    lightShaftVolume.GetDimensions(volTexW, volTexH, volTexD);
    const bool hasMediumTarget =
        (params.volumeSizeX > 0u && params.volumeSizeY > 0u && params.volumeSizeZ > 0u) &&
        (volTexW >= params.volumeSizeX && volTexH >= params.volumeSizeY && volTexD >= params.volumeSizeZ);
    const bool insideMedium = hasMediumTarget &&
                              cell.x < (int)params.volumeSizeX &&
                              cell.y < (int)params.volumeSizeY &&
                              cell.z < (int)params.volumeSizeZ;
    const bool dimsMatch = (froxelDim.x == params.volumeSizeX &&
                            froxelDim.y == params.volumeSizeY &&
                            froxelDim.z == params.volumeSizeZ);

    const float nearPlane = hasMediumTarget
        ? shaftFroxelNear(globalUniform.volumeCameraNear)
        : q2TransparencyFroxelNear();
    const float farPlane = hasMediumTarget
        ? shaftFroxelFar(globalUniform.volumeCameraNear, globalUniform.volumeCameraFar)
        : q2TransparencyFroxelFar();
    float colMinDepth = farPlane;
    float colMaxDepth = farPlane;
    const float invZ = hasMediumTarget ? (1.0 / (float)params.volumeSizeZ) : (1.0 / max((float)froxelDim.z, 1.0));
    const float d0 = shaftFroxelSliceToDistance(saturate((float)cell.z * invZ), nearPlane, farPlane);

    // Evaluate depthBounds early-out BEFORE fillTransparencyFroxelSh so behind-wall froxels
    // perform 0 RayQueries in both active medium mode and dry transparency froxel mode.
    if (params.debugMode == 0u && params.depthBoundsEnabled != 0u)
    {
        if (insideMedium)
        {
            const uint3 volumeSize = uint3(params.volumeSizeX, params.volumeSizeY, params.volumeSizeZ);
            const int maxActiveSlice = computeColumnMaxActiveSlice(
                depthBounds, cell.xy, volumeSize, nearPlane, farPlane);
            const float2 colDepth = depthBounds.Load(int3(cell.xy, 0));
            colMinDepth = colDepth.x;
            colMaxDepth = colDepth.y;
            if (cell.z > maxActiveSlice || (colMaxDepth > 0.0 && d0 >= colMaxDepth))
            {
                lightShaftVolume[cell] = (float4)0;
                if (froxelActive && dimsMatch)
                {
                    const uint probeIndex = (cellU.z * froxelDim.y + cellU.y) * froxelDim.x + cellU.x;
                    writeInvalidFroxelProbe(probeIndex);
                }
                return;
            }
        }
        else if (!hasMediumTarget && froxelActive && dimsMatch)
        {
            const int maxActiveSlice = computeColumnMaxActiveSlice(
                depthBounds, cell.xy, froxelDim, nearPlane, farPlane);
            const float2 colDepth = depthBounds.Load(int3(cell.xy, 0));
            if (cell.z > maxActiveSlice || (colDepth.y > 0.0 && d0 >= colDepth.y))
            {
                const uint probeIndex = (cellU.z * froxelDim.y + cellU.y) * froxelDim.x + cellU.x;
                writeInvalidFroxelProbe(probeIndex);
                return;
            }
        }
    }

    float3 inlineFroxelSh0 = (float3)0.0;
    float3 inlineFroxelSunSh0 = (float3)0.0;
    bool hasInlineFroxel = false;
    if (froxelActive)
    {
        hasInlineFroxel = fillTransparencyFroxelSh(cellU, froxelDim, inlineFroxelSh0, inlineFroxelSunSh0);
    }

    if (!insideMedium)
    {
        return;
    }

    if (params.debugMode == 99u)
    {
        rayCounter[0] = 0u;
        lightShaftVolume[cell] = (float4)sunVisibility[0];
        return;
    }

    const bool cameraSubmerged =
        (globalUniform.cameraMediaType == MEDIA_TYPE_WATER ||
         globalUniform.cameraMediaType == MEDIA_TYPE_ACID);
    const float murkIntensity = isfinite(globalUniform.transparencyFroxelBlendParams.y)
        ? clamp(globalUniform.transparencyFroxelBlendParams.y, 0.0, 2.0)
        : 0.0;
    const float murkDensity = isfinite(globalUniform.transparencyFroxelBlendParams.z)
        ? clamp(globalUniform.transparencyFroxelBlendParams.z, 0.0, 3.0)
        : 0.0;
    const bool murkIgnoreCamera =
        isfinite(globalUniform.transparencyFroxelBlendParams.w) &&
        globalUniform.transparencyFroxelBlendParams.w > 0.5;
    const bool submergedMurkActive =
        cameraSubmerged && !murkIgnoreCamera &&
        (globalUniform.debugShowFlags == 0u) &&
        (murkIntensity > 1e-4) && (murkDensity > 1e-4);

    const uint clusterCount = params.lightListClusterCount;
    const uint clusterIndex = volumeClusterIndex(cell);
    const uint shaftCount = min(params.lightShaftCount, (uint)MAX_LIGHT_SHAFTS);
    const uint listBase = clusterIndex * (1u + params.lightListCapacity);
    const uint loopCount = clusterCount > 0u
        ? min(lightList[listBase], params.lightListCapacity)
        : shaftCount;
    const uint activeShaftLoopCount = (shaftCount > 0u) ? loopCount : 0u;

    const float3 jitter = volumeFroxelJitter(cell, submergedMurkActive);
    const float2 volSize = float2((float)params.volumeSizeX, (float)params.volumeSizeY);
    const float2 centerUv = ((float2)cell.xy + 0.5) / volSize;
    const float2 jitterUv = ((float2)cell.xy + jitter.xy) / volSize;
    const float3 centerDir = volumeRayDirection(centerUv);
    const float3 rayDir = volumeRayDirection(jitterUv);
    const float d1Raw = shaftFroxelSliceToDistance(saturate((float)(cell.z + 1) * invZ), nearPlane, farPlane);
    const float dmRaw = shaftFroxelSliceToDistance(saturate(((float)cell.z + 0.5) * invZ), nearPlane, farPlane);
    const float3 camPos = globalUniform.cameraPosition.xyz;

    const bool maybeNonEmpty =
        (params.debugMode != 0u) || (params.mediumSigma > 1e-6) || (params.mediumLocalScale > 1e-6) ||
        (params.smokePuffCount > 0u) || (activeShaftLoopCount > 0u) || (params.sunEnabled != 0u) ||
        submergedMurkActive;
    const bool inBoundaryBand =
        (params.debugMode == 0u) && maybeNonEmpty &&
        (params.depthBoundsEnabled == 0u || colMinDepth <= 0.0 || d1Raw > colMinDepth - 0.05);

    float rayWallDist = farPlane + 1.0;
    float rayLiquidExitDist = farPlane + 1.0;
    if (inBoundaryBand)
    {
        rayWallDist = traceOpaqueWallDist(camPos, rayDir, d1Raw);
        if (rayWallDist <= d0)
        {
            lightShaftVolume[cell] = (float4)0;
            return;
        }
        if (submergedMurkActive)
        {
            rayLiquidExitDist = traceLiquidExitDist(camPos, rayDir, min(d1Raw, rayWallDist));
        }
    }

    float sliceOcc = 1.0;
    float d1 = d1Raw;
    float dm = dmRaw;
    if (rayWallDist < d1Raw)
    {
        sliceOcc = saturate((rayWallDist - d0) / max(d1Raw - d0, 1e-4));
        const float wallMargin = min(0.05, 0.25 * (rayWallDist - d0));
        d1 = max(d0, rayWallDist - wallMargin);
        dm = min(dmRaw, d1);
    }
    if (params.debugMode == 0u && params.depthBoundsEnabled != 0u && colMaxDepth > 0.0 && d1 > colMaxDepth)
    {
        const float clampedEnd = (colMaxDepth - d0 > 0.04) ? (colMaxDepth - 0.04) : (0.5 * (d0 + colMaxDepth));
        d1 = max(d0, clampedEnd);
        dm = min(dm, d1);
    }

    float murkSliceOcc = 1.0;
    float d1Murk = d1;
    if (submergedMurkActive && rayLiquidExitDist < d1)
    {
        murkSliceOcc = saturate((rayLiquidExitDist - d0) / max(d1Raw - d0, 1e-4));
        const float liqMargin = min(0.05, 0.25 * max(rayLiquidExitDist - d0, 0.0));
        d1Murk = max(d0, rayLiquidExitDist - liqMargin);
    }
    const float murkOcc = submergedMurkActive ? min(sliceOcc, murkSliceOcc) : 0.0;

    const float3 segStart = camPos + rayDir * d0;
    const float3 segEnd = camPos + rayDir * d1;
    const float3 evalPos = lerp(segStart, segEnd, jitter.z);
    const float3 murkSegEnd = camPos + rayDir * d1Murk;
    const float3 murkEvalPos = lerp(segStart, murkSegEnd, jitter.z);
    const float3 center = camPos + centerDir * dm;
    const float3 toViewer = normalize(camPos - center);
    float fogSigma = 0.0;
    float shaftScatterSigma = 0.0;
    shaftMediumSigma(center, fogSigma, shaftScatterSigma);

    float murkSigma = 0.0;
    if (submergedMurkActive && murkOcc > 1e-4)
    {
        const bool isAcid = (globalUniform.cameraMediaType == MEDIA_TYPE_ACID);
        const float clearStart = isAcid ? 0.35 : 0.70;
        const float clearRamp = isAcid ? 0.85 : 1.40;
        const float murkEvalDist = length(murkEvalPos - camPos);
        const float nearFade = smoothstep(clearStart, clearStart + clearRamp, murkEvalDist);
        if (nearFade > 1e-4)
        {
            const float3 worldUp = (dot(globalUniform.worldUpVector.xyz, globalUniform.worldUpVector.xyz) > 1e-4)
                ? normalize(globalUniform.worldUpVector.xyz)
                : float3(0.0, 0.0, 1.0);
            const float3 drift = isAcid
                ? (float3(0.08, -0.06, 0.0) + worldUp * 0.14)
                : float3(0.18, 0.11, 0.02);
            const float noiseFreq = isAcid ? 0.55 : 0.35;
            const float turb = underwaterValueNoise3D(murkEvalPos * noiseFreq - drift * globalUniform.time);
            const float baseSigma = (isAcid ? 0.17 : 0.078) * murkDensity;
            murkSigma = baseSigma * nearFade * lerp(0.86, 1.14, turb) * saturate(murkIntensity);
        }
    }
    const float murkExtinct = murkSigma * murkOcc;

    float macroSmokeDensity = 0.0;
    float3 smokeTintResolved = (float3)1.0;
    float3 smokeColoredScatter = (float3)0.0;
    float smokeShaftVis = 1.0;
    float avgSmokeAge = 0.5;
    float avgSmokeWindSpeed = 0.0;
    bool smokePreserveChroma = false;
    const float3 windDir = float3(globalUniform.smokeWindX, globalUniform.smokeWindY, globalUniform.smokeWindZ);

    if (params.smokePuffCount > 0u)
    {
        const float segMidDist = length(0.5 * (segStart + segEnd) - globalUniform.cameraPosition.xyz);
        const float camFade = smoothstep(0.18, 0.65, segMidDist);
        const uint smokeCap = max(params.smokeClusterCapacity, 1u);
        const uint smokeBase = clusterIndex * (1u + smokeCap);
        const uint sCount = clusterCount > 0u
            ? min(smokeList[smokeBase], smokeCap)
            : min(params.smokePuffCount, MAX_VOLUMETRIC_SMOKE_PUFFS);
        const float smokeG = clamp(params.smokeAnisotropyG, -0.85, 0.85);

        float maxEnvW = 0.0;
        float maxIntact = 0.0;
        float envMassSum = 0.0;
        float sumPeakMass = 0.0;
        float sumAge = 0.0;
        float sumRadius = 0.0;
        float3 sumPuffCenter = (float3)0.0;
        float4 sumNoise = (float4)0.0;
        float4 sumLook = (float4)0.0;
        float3 sumSamplePos = (float3)0.0;
        float3 sumTint = (float3)0.0;
        float3 sumSunLight = (float3)0.0;
        float3 sumSunDir = (float3)0.0;
        float sumSunWeight = 0.0;
        float liquidCloudMass = 0.0;
        float3 sumLocalDir = (float3)0.0;
        float sumLocalWeight = 0.0;
        float3 sumAmbient = (float3)0.0;
        float3 sumLocalDirect = (float3)0.0;

        for (uint si = 0u; si < sCount; si++)
        {
            const uint pIdx = clusterCount > 0u ? smokeList[smokeBase + 1u + si] : si;
            if (pIdx >= params.smokePuffCount)
            {
                continue;
            }

            const ShVolumetricSmokePuff puff = smokePuffs[pIdx];
            const float age01 = saturate(puff.ageSeedAlphaDens.x);
            const float rem = 1.0 - age01;
            const float lifeFade = rem * rem;
            if (lifeFade <= 1e-4)
            {
                continue;
            }

            const float edgeExp = clamp(puff.lookParams.z * 0.65, 0.20, 6.0);
            float3 samplePt = center;
            const float kernel = smokeEvalSegmentSphereChord(
                segStart, segEnd, puff.centerRadius.xyz, puff.centerRadius.w, edgeExp, samplePt);
            if (kernel <= 1e-5)
            {
                continue;
            }

            const float alpha = max(puff.ageSeedAlphaDens.z, 0.0);
            const float density = max(puff.ageSeedAlphaDens.w, 0.0);
            const float puffPeakMass = lifeFade * alpha * density * clamp(puff.lookParams.w, 0.0, 8.0) * camFade;
            const float envW = kernel * lifeFade * saturate(alpha) * camFade;
            const float massW = kernel * puffPeakMass;
            if (envW <= 1e-5 || massW <= 1e-5)
            {
                continue;
            }

            maxEnvW = max(maxEnvW, envW);
            maxIntact = max(maxIntact, rem * saturate(envW * 2.5));
            envMassSum += massW;
            sumPeakMass += puffPeakMass * massW;
            sumAge += age01 * massW;
            sumRadius += puff.centerRadius.w * massW;
            sumPuffCenter += puff.centerRadius.xyz * massW;
            sumNoise += puff.noiseParams * massW;
            sumLook += puff.lookParams * massW;
            sumSamplePos += samplePt * massW;
            sumTint += smokeUnpackColor(puff.packedColor) * massW;
            if ((puff.flags & SMOKE_PUFF_FLAG_LIQUID_CLOUD) != 0u)
            {
                liquidCloudMass += massW;
            }

            const ShVolumetricSmokeLit lit = smokeLit[pIdx];
            sumAmbient += lit.ambientIrradiance.rgb * massW;
            sumSunLight += lit.sunAndSky.rgb * massW;
            const float3 rawSunDir = float3(
                lit.localColorAndParam[0].w,
                lit.localColorAndParam[1].w,
                lit.localColorAndParam[2].w);
            const float sunLum = max(lit.sunAndSky.r, max(lit.sunAndSky.g, lit.sunAndSky.b));
            if (dot(rawSunDir, rawSunDir) > 1e-6)
            {
                const float sw = max(sunLum, 0.05) * massW;
                sumSunDir += normalize(rawSunDir) * sw;
                sumSunWeight += sw;
            }

            [unroll]
            for (int li = 0; li < 3; li++)
            {
                const float3 lc = lit.localColorAndParam[li].rgb;
                const float lLum = max(lc.r, max(lc.g, lc.b));
                if (lLum > 1e-6)
                {
                    const float lCos = -dot(lit.localDirAndDist[li].xyz, toViewer);
                    sumLocalDirect += lc * (smokeDualLobePhase(lCos, smokeG) * massW);
                    if (li == 0 && dot(lit.localDirAndDist[0].xyz, lit.localDirAndDist[0].xyz) > 1e-6)
                    {
                        sumLocalDir += normalize(lit.localDirAndDist[0].xyz) * (lLum * massW);
                        sumLocalWeight += lLum * massW;
                    }
                }
            }
        }

        if (envMassSum > 1e-5 && maxEnvW > 1e-5)
        {
            const float invMass = 1.0 / envMassSum;
            avgSmokeAge = saturate(sumAge * invMass);
            const float effectiveAge = min(avgSmokeAge, 1.0 - maxIntact);
            const float3 avgCenter = sumPuffCenter * invMass;
            const float avgRadius = max(sumRadius * invMass, 0.05);
            const float4 avgNoise = sumNoise * invMass;
            const float4 avgLook = sumLook * invMass;
            avgSmokeWindSpeed = clamp(avgNoise.w, -25.0, 25.0);
            const float3 avgSamplePos = sumSamplePos * invMass;
            smokeTintResolved = sumTint * invMass;
            smokePreserveChroma = (liquidCloudMass > envMassSum * 0.5);

            const ShSmokeTurbulence turb = smokeEvalWorldTurbulence(
                center, avgNoise, avgLook, windDir,
                globalUniform.time, smokeNoise3D, smokeNoiseSampler);
            macroSmokeDensity = smokeSculptDensity(
                maxEnvW, envMassSum, turb.billow, turb.wisp, effectiveAge, avgLook.x, avgLook.y);

            if (macroSmokeDensity > 1e-5)
            {
                const float3 domSunDir = dot(sumSunDir, sumSunDir) > 1e-6
                    ? normalize(sumSunDir)
                    : float3(0.0, 0.0, 1.0);
                const float3 domLocDir = dot(sumLocalDir, sumLocalDir) > 1e-6
                    ? normalize(sumLocalDir)
                    : domSunDir;
                const float3 shadowDir = (sumLocalWeight > sumSunWeight) ? domLocDir : domSunDir;
                const float avgPeakMass = sumPeakMass * invMass;
                const float overlapFactor = clamp(envMassSum / max(maxEnvW * avgPeakMass, 1e-4), 1.0, 2.5);
                const float plumeShadowMass = avgPeakMass * overlapFactor;
                const float selfTau = smokeEvalSelfShadowTau(
                    avgCenter, avgRadius, avgSamplePos, shadowDir, max(avgRadius * 1.35, 0.75), plumeShadowMass,
                    avgNoise, avgLook, windDir, globalUniform.time,
                    params.smokeMacroExtinctionScale, smokeNoise3D, smokeNoiseSampler);
                const float localCoreTau =
                    macroSmokeDensity * max(params.smokeMacroExtinctionScale, 0.0) * min(avgRadius * 0.25, 0.35);
                const float tintPeak = clamp(
                    max(smokeTintResolved.r, max(smokeTintResolved.g, smokeTintResolved.b)),
                    smokePreserveChroma ? 0.01 : 0.05, 1.0);
                const float effAlbedo = saturate(tintPeak * max(params.smokeScatterAlbedo, 0.05));
                const float effAlbedo2 = effAlbedo * effAlbedo;
                const float shadowPenetration = 1.0 - 0.62 * effAlbedo2;
                const float totalSelfTau = (selfTau + localCoreTau * 0.50) * shadowPenetration;

                const float msA = clamp(params.smokeMultiScatterAtten, 0.2, 0.85);
                const float singleSunVis = exp(-totalSelfTau);
                const float singleLocVis = exp(-totalSelfTau * 0.75);
                const float msOrderGain = smokePreserveChroma ? 0.0 : lerp(0.18, 1.15, effAlbedo2);
                const float msFillVis = msA * msOrderGain * exp(-totalSelfTau * 0.35) * (1.0 - exp(-totalSelfTau));
                const float isoPhase = 1.0 / (4.0 * SMOKE_VOL_PI);
                smokeShaftVis = singleSunVis;

                const float sunCos = -dot(domSunDir, toViewer);
                const float sunPhase = smokeDualLobePhase(sunCos, smokeG);
                const float3 avgSun = sumSunLight * invMass;
                const float3 singleDirect = avgSun * (sunPhase * singleSunVis) + (sumLocalDirect * invMass) * singleLocVis;

                const float3 msRaw = avgSun * (isoPhase * msFillVis);
                const float msLum = dot(msRaw, float3(0.2126, 0.7152, 0.0722));
                const float3 multiScatterFill =
                    lerp((float3)msLum, msRaw, smokePreserveChroma ? 1.0 : 0.65) * smokeTintResolved;

                const float3 ambientIrr = (sumAmbient * invMass) * lerp(0.65, 1.12, turb.wisp);

                smokeColoredScatter = (singleDirect + ambientIrr + multiScatterFill) * smokeTintResolved;
            }
        }
    }

    const float macroSmokeScatter = macroSmokeDensity * max(params.smokeMacroScatteringScale, 0.0);
    const float macroSmokeExtinct = macroSmokeDensity * max(params.smokeMacroExtinctionScale, 0.0);
    const float extinctionSigma = fogSigma * sliceOcc + macroSmokeExtinct + murkExtinct;

    if (params.debugMode == 1u)
    {
        const float debugDensity = fogSigma + macroSmokeScatter;
        lightShaftVolume[cell] = float4(debugDensity, debugDensity, debugDensity, 1.0);
        return;
    }

    if (params.debugMode == 0u && fogSigma <= 1e-6 && macroSmokeScatter <= 1e-6 &&
        macroSmokeExtinct <= 1e-6 && murkExtinct <= 1e-6 &&
        activeShaftLoopCount == 0u && params.sunEnabled == 0u)
    {
        lightShaftVolume[cell] = (float4)0;
        return;
    }

    float3 shaftOnlyRadiance = (float3)0;
    float3 sunRadiance = (float3)0;

    if (shaftCount > 0u)
    {
        if (params.temporalEnabled != 0u)
        {
            uint rng = shaftPcgHash((uint)cell.x + 1973u * (uint)cell.y + 9277u * (uint)cell.z +
                                    26699u * globalUniform.frameId);
            float3 selRad = (float3)0;
            float3 selEvalPos = center;
            float3 selVisTarget = center;
            float selWeight = 0.0;
            float weightSum = 0.0;

            for (uint i = 0; i < loopCount; i++)
            {
                const uint shaftIndex = clusterCount > 0u ? lightList[listBase + 1u + i] : i;
                if (shaftIndex >= shaftCount)
                {
                    continue;
                }

                const float2 areaRnd = float2(shaftRand01(rng), shaftRand01(rng));
                float3 candRad;
                float3 candEvalPos;
                float3 candVisTarget;
                if (!evaluateShaftCandidate(params.lightShafts[shaftIndex], segStart, segEnd,
                                            jitter.z, toViewer, areaRnd, true,
                                            candRad, candEvalPos, candVisTarget))
                {
                    continue;
                }

                const float w = max(candRad.r, max(candRad.g, candRad.b));
                weightSum += w;
                if (shaftRand01(rng) * weightSum < w)
                {
                    selRad = candRad;
                    selEvalPos = candEvalPos;
                    selVisTarget = candVisTarget;
                    selWeight = w;
                }
            }

            if (selWeight > 0.0)
            {
                const float vis = lightShaftVisibility(selEvalPos, selVisTarget);
                if (vis > 0.0)
                {
                    shaftOnlyRadiance += selRad * (vis * (weightSum / selWeight));
                }
            }
        }
        else
        {
            for (uint i = 0; i < loopCount; i++)
            {
                const uint shaftIndex = clusterCount > 0u ? lightList[listBase + 1u + i] : i;
                if (shaftIndex >= shaftCount)
                {
                    continue;
                }

                float3 candRad;
                float3 candEvalPos;
                float3 candVisTarget;
                if (evaluateShaftCandidate(params.lightShafts[shaftIndex], segStart, segEnd,
                                           jitter.z, toViewer, float2(0.5, 0.5), false,
                                           candRad, candEvalPos, candVisTarget))
                {
                    const float vis = lightShaftVisibility(candEvalPos, candVisTarget);
                    if (vis > 0.0)
                    {
                        shaftOnlyRadiance += candRad * vis;
                    }
                }
            }
        }
    }

    float3 autoSunInScatter = (float3)0;
    if (params.sunEnabled != 0u && dot(params.sunDirection.xyz, params.sunDirection.xyz) > 0.000001)
    {
        const float3 sunDirection = normalize(params.sunDirection.xyz);
        float visibility = froxelSunVisible(evalPos, sunDirection, MAX_RAY_LENGTH) ? 1.0 : 0.0;
        if (visibility > 0.0)
        {
            visibility *= getCloudSunTransmittance(evalPos, sunDirection, true);
            if (cameraSubmerged)
            {
                const float shimmerTime = globalUniform.time * max(globalUniform.waterWaveSpeed, 0.25);
                visibility *= underwaterSunCausticShimmer(
                    evalPos, sunDirection, globalUniform.worldUpVector.xyz, shimmerTime);
            }
        }

        if (params.sunEnabled == 2u)
        {
            const float ecc = cameraSubmerged
                ? 0.55
                : ((params.sunColor.w > 0.0) ? clamp(params.sunColor.w, -0.95, 0.95) : 0.75);
            const float cosa = -dot(toViewer, sunDirection);
            autoSunInScatter = params.sunColor.rgb *
                               (visibility * shaftWorldMask(evalPos) * godRaysPhaseHG(cosa, ecc));
        }
        else
        {
            sunRadiance += params.sunColor.rgb * visibility * shaftPhase(dot(sunDirection, toViewer), 0.5);
        }
    }

    // Froxel in-scatter of the fog (Light Volume indirect + the two brightest grid lights, plus
    // the sun only when the fog's own sun term above is off, so every source is scattered once).
    // When direct sun in-scatter is evaluated by the fog pass (sunEnabled != 0), never read the
    // coarser transparencyFroxels grid (whose baked sun term cannot be un-mixed cleanly across
    // depth/silhouette boundaries); evaluate visibility-aware Light Volume + Light Grid at evalPos.
    float3 froxelIndirect = (float3)0.0;
    const bool levelFogTintOn = globalUniform.levelFogSkyBlend.y > 0.5;
    if (fogSigma > 1e-6 &&
        (globalUniform.transparencyFroxelParams.x == 1u ||
         (levelFogTintOn && globalUniform.lightVolumeParams.x > 0.5)))
    {
        const bool fogSunActive = params.sunEnabled != 0u &&
                                  dot(params.sunDirection.xyz, params.sunDirection.xyz) > 0.000001;
        const float froxelBlendBase = (globalUniform.transparencyFroxelParams.x == 1u)
            ? saturate(globalUniform.transparencyFroxelBlendParams.x)
            : 1.0;
        if (sliceOcc >= 0.999 &&
            hasInlineFroxel &&
            dimsMatch)
        {
            // Reuse this thread's own inline froxel L0 (stripping out its separated sun share
            // when the fog pass already evaluates sun in-scatter directly) instead of duplicating
            // the 8+2 RayQueries in the fallback branch below. Boundary cells (sliceOcc < 0.999)
            // still re-evaluate at the wall-clamped evalPos to avoid leaking across walls.
            const float3 reusedSh0 = fogSunActive
                ? max(inlineFroxelSh0 - inlineFroxelSunSh0, (float3)0.0)
                : inlineFroxelSh0;
            froxelIndirect = reusedSh0 * 0.282095 * froxelBlendBase;
        }
        else if (!fogSunActive &&
                 globalUniform.transparencyFroxelParams.x == 1u &&
                 froxelPrepopulated)
        {
            float3 uvw;
            bool hasUvw = false;
            if (isfinite(globalUniform.volumeCameraFar) &&
                globalUniform.volumeCameraFar > nearPlane + 0.1)
            {
                const float evalDist = clamp(length(evalPos - camPos), nearPlane, farPlane);
                uvw = float3(((float2)cell.xy + jitter.xy) / volSize,
                             shaftFroxelDistanceToSlice(evalDist, nearPlane, farPlane));
                hasUvw = true;
            }
            else
            {
                hasUvw = q2TransparencyFroxelWorldToUvw(evalPos, uvw);
            }

            float3 fogSh0;
            float unusedEdgeFade;
            if (hasUvw && q2SampleTransparencyFroxelL0FromUvw(uvw, fogSh0, unusedEdgeFade))
            {
                froxelIndirect = max(fogSh0, (float3)0.0) * 0.282095 * froxelBlendBase;
            }
        }
        else if (globalUniform.lightVolumeParams.x > 0.5)
        {
            float lvSh[4][3];
            if (sampleLightVolumeShVisibilityAware(evalPos, lvSh) && isfinite(lvSh[0][0]))
            {
                if (!fogSunActive)
                {
                    float3 sunE;
                    accumulateFroxelSun(evalPos, lvSh, sunE);
                }
                const bool singleSample = params.temporalEnabled != 0u && params.historyValid != 0u;
                const uint rngSeed = shaftPcgHash((uint)cell.x + 7919u * (uint)cell.y +
                                                  104729u * (uint)cell.z + 31337u * globalUniform.frameId);
                accumulateFroxelGridLights(evalPos, singleSample, rngSeed, false, 0.0, 1.0, lvSh);
                const float3 fogSh0 = max(float3(lvSh[0][0], lvSh[0][1], lvSh[0][2]), (float3)0.0);
                froxelIndirect = fogSh0 * 0.282095 * froxelBlendBase;
            }
        }
    }

    const float shaftIntensity = max(params.lightShaftIntensity, 0.0);
    const float3 fogTint = levelFogTintOn
        ? clamp(globalUniform.levelFogColorDensity.rgb, (float3)0.0, (float3)1.0)
        : (float3)1.0;
    const float3 albedo = (float3)max(params.mediumAlbedo, 0.0) * fogTint;
    const float3 ambientFogScatter = (params.mediumEmissive.rgb + froxelIndirect) * (albedo * fogSigma);
    float3 directShaftScatter = (shaftOnlyRadiance + sunRadiance) *
                                (shaftIntensity * albedo * shaftScatterSigma);
    if (cameraSubmerged)
    {
        const float evalDist = length(evalPos - camPos);
        const float3 mediaTrans = underwaterMediaTransmittance(globalUniform.cameraMediaType, evalDist);
        const float underwaterShaftBoost = (globalUniform.cameraMediaType == MEDIA_TYPE_ACID) ? 3.0 : 2.2;
        autoSunInScatter *= mediaTrans * underwaterShaftBoost;
        directShaftScatter *= mediaTrans * underwaterShaftBoost;
    }
    const float smokeAlbedo = max(params.smokeScatterAlbedo, 0.05);
    float3 smokeInScatter = (float3)0.0;
    if (macroSmokeExtinct > 1e-6)
    {
        const float3 shaftCoupled =
            min(shaftOnlyRadiance * (shaftIntensity * 0.10), (float3)0.50) * smokeShaftVis * smokeTintResolved;
        const float scatterRatio = macroSmokeScatter / macroSmokeExtinct;
        const float liquidScale = smokePreserveChroma ? VOL_SMOKE_LIQUID_CLOUD_SCATTER_SCALE : 1.0;
        const float3 rawSourceRad =
            (smokeColoredScatter + shaftCoupled) * (smokeAlbedo * scatterRatio * liquidScale);
        const float3 compressedSourceRad =
            smokeCompressSourceRadianceChroma(rawSourceRad, smokeTintResolved, smokePreserveChroma);
        smokeInScatter = compressedSourceRad * macroSmokeExtinct;
    }

    float3 murkInScatter = (float3)0.0;
    if (murkExtinct > 1e-6)
    {
        float murkSh[4][3];
        for (uint band = 0u; band < 4u; band++)
        {
            for (uint ch = 0u; ch < 3u; ch++)
            {
                murkSh[band][ch] = 0.0;
            }
        }

        if (globalUniform.lightVolumeParams.x > 0.5)
        {
            float lvMurkSh[4][3];
            if (sampleLightVolumeShVisibilityAware(murkEvalPos, lvMurkSh) && isfinite(lvMurkSh[0][0]))
            {
                for (uint band = 0u; band < 4u; band++)
                {
                    for (uint ch = 0u; ch < 3u; ch++)
                    {
                        murkSh[band][ch] = isfinite(lvMurkSh[band][ch]) ? lvMurkSh[band][ch] : 0.0;
                    }
                }
            }
        }

        {
            float3 sunE;
            accumulateFroxelSun(murkEvalPos, murkSh, sunE);
        }

        const bool singleSample = params.temporalEnabled != 0u && params.historyValid != 0u;
        const float murkEvalDist = length(murkEvalPos - camPos);
        const uint murkRngSeed = shaftPcgHash((uint)cell.x + 7919u * (uint)cell.y +
                                              104729u * (uint)cell.z + 31337u * globalUniform.frameId);
        const float liquidSoftness =
            (isfinite(params.worldHalfSizeInv.w) && params.worldHalfSizeInv.w >= 1.0)
                ? clamp(params.worldHalfSizeInv.w - 1.0, 0.0, 2.0)
                : 1.0;
        accumulateFroxelGridLights(murkEvalPos, singleSample, murkRngSeed, true,
                                   saturate(murkEvalDist / 3.0), liquidSoftness, murkSh);

        const bool isAcid = (globalUniform.cameraMediaType == MEDIA_TYPE_ACID);
        float3 murkEnv = q2TransparencyFroxelInScatter(murkSh, -toViewer, 0.22) * (isAcid ? 1.15 : 1.25);
        murkEnv = all(isfinite(murkEnv)) ? max(murkEnv, (float3)0.0) : (float3)0.0;
        if (isSdrLightingMode())
        {
            murkEnv = sdrBoundIrradiance(murkEnv, 2.5);
        }

        const float3 scatterAlbedo = underwaterMurkScatterAlbedo(
            globalUniform.cameraMediaType, globalUniform.waterColorAndDensity.rgb, murkIntensity);
        const float3 mediaTrans = underwaterMediaTransmittance(globalUniform.cameraMediaType, murkEvalDist);
        murkInScatter = scatterAlbedo * murkEnv * mediaTrans * murkExtinct;
    }

    const float3 fogShaftScatter = (ambientFogScatter + directShaftScatter + autoSunInScatter) * sliceOcc;
    float4 current = float4(fogShaftScatter + smokeInScatter + murkInScatter, extinctionSigma);

    if (params.debugMode == 2u)
    {
        lightShaftVolume[cell] = current;
        return;
    }

    if (params.debugMode == 4u)
    {
        float4 history = (float4)0;
        float edgeFade = 0.0;
        sampleVolumeHistory(cell, center, history, edgeFade);
        lightShaftVolume[cell] = history;
        return;
    }

    if (params.temporalEnabled != 0u && params.historyValid != 0u && params.mediumHistoryWeight > 0.0)
    {
        const float smokeFraction = saturate(macroSmokeExtinct / max(extinctionSigma, 1e-5));
        const float3 historyPos = center - windDir * clamp(avgSmokeWindSpeed * 0.014 * smokeFraction, -0.25, 0.25);
        float4 history = (float4)0;
        float edgeFade = 0.0;
        if (sampleVolumeHistory(cell, historyPos, history, edgeFade))
        {
            float fogWeight = saturate(params.mediumHistoryWeight);
            const bool isBoundarySlice = inBoundaryBand || sliceOcc < 0.999 || murkSliceOcc < 0.999;
            if (isBoundarySlice)
            {
                fogWeight = min(fogWeight, 0.35);
            }
            const float smokeWeight = min(fogWeight, 0.15);
            const float weight = lerp(fogWeight, smokeWeight, smokeFraction) * edgeFade;
            float3 histRgb = max(history.rgb, (float3)0.0);
            if (sliceOcc < 0.999 || murkSliceOcc < 0.999)
            {
                const float histLum = getLuminance(histRgb);
                const float maxHistLum = max(getLuminance(current.rgb) * 3.0, 0.02 * extinctionSigma);
                if (histLum > maxHistLum && histLum > 1e-6)
                {
                    histRgb *= maxHistLum / histLum;
                }
            }
            current.rgb = lerp(current.rgb, histRgb, weight);
            current.a = lerp(current.a, max(history.a, 0.0), weight);
        }
    }

    if (params.debugMode == 5u)
    {
        lightShaftVolume[cell] = float4(params.mediumHistoryWeight, params.mediumHistoryWeight,
                                        params.mediumHistoryWeight, 1.0);
        return;
    }

    lightShaftVolume[cell] = current;
}
