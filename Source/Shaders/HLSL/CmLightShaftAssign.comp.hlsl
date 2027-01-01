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

#define DESC_SET_LIGHT_SHAFT_PARAMS 0
#define DESC_SET_LIGHT_SHAFT_LISTS 1
#define DESC_SET_GLOBAL_UNIFORM 2
#define DESC_SET_TLAS 3
#define DESC_SET_LIGHT_SHAFT_SMOKE 4

#include "ShaderCommonHLSLFunc.hlsli"
#include "LightShafts.hlsli"
#include "VolumetricSmokeCommon.hlsli"

[[vk::binding(0, DESC_SET_LIGHT_SHAFT_PARAMS)]] ConstantBuffer<LightShaftVolumeParams_BT> params;
[[vk::binding(3, DESC_SET_LIGHT_SHAFT_PARAMS)]] RWStructuredBuffer<uint> rayCounter;
[[vk::binding(0, DESC_SET_LIGHT_SHAFT_LISTS)]] RWStructuredBuffer<uint> lightLists;
[[vk::binding(1, DESC_SET_LIGHT_SHAFT_LISTS)]] RWStructuredBuffer<float> sunVisibility;
[[vk::binding(0, DESC_SET_TLAS)]] RaytracingAccelerationStructure topLevelAS;
[[vk::binding(0, DESC_SET_LIGHT_SHAFT_SMOKE)]] StructuredBuffer<ShVolumetricSmokePuff> smokePuffs;
[[vk::binding(1, DESC_SET_LIGHT_SHAFT_SMOKE)]] RWStructuredBuffer<uint> smokeLists;

float3 lightShaftVolumeRayDir(float2 cellUv)
{
    const float2 ndc = cellUv * 2.0 - 1.0;
    float4 farPoint = mul(globalUniform.volumeViewProjInv, float4(ndc, 1.0, 1.0));
    farPoint.xyz *= abs(farPoint.w) > 1e-6 ? (1.0 / farPoint.w) : 1.0;
    return normalize(farPoint.xyz - globalUniform.cameraPosition.xyz);
}

float3 lightShaftFrustumNormal(float3 a, float3 b, float3 centerDir)
{
    const float3 c = cross(a, b);
    const float len2 = dot(c, c);
    if (len2 <= 1e-12)
    {
        return centerDir;
    }
    const float3 n = c * rsqrt(len2);
    return dot(n, centerDir) < 0.0 ? -n : n;
}

float3 lightShaftVolumePoint(float2 cellUv, float zNorm)
{
    const float3 direction = lightShaftVolumeRayDir(cellUv);
    const float nearPlane = shaftFroxelNear(globalUniform.volumeCameraNear);
    const float farPlane = shaftFroxelFar(globalUniform.volumeCameraNear, globalUniform.volumeCameraFar);
    const float distance = shaftFroxelSliceToDistance(zNorm, nearPlane, farPlane);
    return globalUniform.cameraPosition.xyz + direction * distance;
}

bool lightShaftTraceVisible(float3 origin, float3 target)
{
    const float3 delta = target - origin;
    const float distance = length(delta);

    if (distance <= 0.001)
    {
        return true;
    }

    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH |
             RAY_FLAG_SKIP_CLOSEST_HIT_SHADER | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;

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

    return query.CommittedStatus() == COMMITTED_NOTHING;
}

[numthreads(64, 1, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const uint clusterIndex = dispatchThreadID.x;
    if (clusterIndex >= params.lightListClusterCount)
    {
        return;
    }

    const uint tilesX = max(params.tilesX, 1u);
    const uint tilesY = max(params.tilesY, 1u);
    const uint zBins = max(params.zBins, 1u);
    const uint tileX = clusterIndex % tilesX;
    const uint tileY = (clusterIndex / tilesX) % tilesY;
    const uint zBin = clusterIndex / (tilesX * tilesY);

    const uint tileSizeX = max(1u, (params.volumeSizeX + tilesX - 1) / tilesX);
    const uint tileSizeY = max(1u, (params.volumeSizeY + tilesY - 1) / tilesY);
    const uint sliceSize = max(1u, (params.volumeSizeZ + zBins - 1) / zBins);

    const uint x0 = min(tileX * tileSizeX, params.volumeSizeX - 1u);
    const uint y0 = min(tileY * tileSizeY, params.volumeSizeY - 1u);
    const uint z0 = min(zBin * sliceSize, params.volumeSizeZ - 1u);
    const uint x1 = min(x0 + tileSizeX, params.volumeSizeX);
    const uint y1 = min(y0 + tileSizeY, params.volumeSizeY);
    const uint z1 = min(z0 + sliceSize, params.volumeSizeZ);

    const float2 uv0 = float2(x0, y0) / float2(params.volumeSizeX, params.volumeSizeY);
    const float2 uv1 = float2(x1, y1) / float2(params.volumeSizeX, params.volumeSizeY);
    const float t0 = (float)z0 / (float)params.volumeSizeZ;
    const float t1 = (float)z1 / (float)params.volumeSizeZ;

    const float3 p000 = lightShaftVolumePoint(uv0, t0);
    const float3 p100 = lightShaftVolumePoint(float2(uv1.x, uv0.y), t0);
    const float3 p010 = lightShaftVolumePoint(float2(uv0.x, uv1.y), t0);
    const float3 p110 = lightShaftVolumePoint(uv1, t0);
    const float3 p001 = lightShaftVolumePoint(uv0, t1);
    const float3 p101 = lightShaftVolumePoint(float2(uv1.x, uv0.y), t1);
    const float3 p011 = lightShaftVolumePoint(float2(uv0.x, uv1.y), t1);
    const float3 p111 = lightShaftVolumePoint(uv1, t1);

    const float3 clusterMin = min(min(min(p000, p100), min(p010, p110)),
                                  min(min(p001, p101), min(p011, p111)));
    const float3 clusterMax = max(max(max(p000, p100), max(p010, p110)),
                                  max(max(p001, p101), max(p011, p111)));
    const float3 clusterCenter = (clusterMin + clusterMax) * 0.5;
    const float clusterRadius = length((clusterMax - clusterMin) * 0.5);

    const uint listBase = clusterIndex * (1u + params.lightListCapacity);
    uint count = 0;
    const uint shaftCount = min(params.lightShaftCount, (uint)MAX_LIGHT_SHAFTS);

    for (uint i = 0; i < shaftCount; i++)
    {
        const LightShaft_BT shaft = params.lightShafts[i];
        const float3 dir = shaft.direction.xyz;
        const float dirLen2 = dot(dir, dir);
        if (dirLen2 > 0.000001 && shaft.cone.y >= -0.0001)
        {
            const float3 normal = dir * rsqrt(dirLen2);
            const float3 supportMax = float3(
                normal.x >= 0.0 ? clusterMax.x : clusterMin.x,
                normal.y >= 0.0 ? clusterMax.y : clusterMin.y,
                normal.z >= 0.0 ? clusterMax.z : clusterMin.z);
            if (dot(normal, supportMax - shaft.positionRadius.xyz) <= 0.0001)
            {
                continue;
            }
        }

        const bool isRectArea = shaft.tangentU.w > 0.0 && shaft.tangentV.w > 0.0 &&
                                dot(shaft.tangentU.xyz, shaft.tangentU.xyz) > 0.000001 &&
                                dot(shaft.tangentV.xyz, shaft.tangentV.xyz) > 0.000001;
        if (isRectArea)
        {
            const float3 rel = clusterCenter - shaft.positionRadius.xyz;
            const float3 uAxis = normalize(shaft.tangentU.xyz);
            const float3 vAxis = normalize(shaft.tangentV.xyz);
            const float projU = clamp(dot(rel, uAxis), -shaft.tangentU.w, shaft.tangentU.w);
            const float projV = clamp(dot(rel, vAxis), -shaft.tangentV.w, shaft.tangentV.w);
            const float3 closestPt = shaft.positionRadius.xyz + uAxis * projU + vAxis * projV;

            const float reach = shaft.emission.y;
            if (reach > 0.0 && distance(clusterCenter, closestPt) > clusterRadius + reach)
            {
                continue;
            }

            if (!shaftDirectionConeAllows(closestPt, dir, shaft.cone.y, clusterCenter, clusterRadius))
            {
                continue;
            }
        }
        else
        {
            const float influenceRadius = shaft.source.z;
            if (influenceRadius > 0.0 &&
                distance(clusterCenter, shaft.positionRadius.xyz) > clusterRadius + influenceRadius)
            {
                continue;
            }

            const float boundsRadius = max(shaft.source.w, shaft.positionRadius.w);
            if (!shaftConeAllows(shaft, clusterCenter, clusterRadius + boundsRadius))
            {
                continue;
            }
        }

        if (count < params.lightListCapacity)
        {
            lightLists[listBase + 1u + count] = i;
            count++;
        }
    }

    lightLists[listBase] = count;

    float sun = 0.0;
    if (params.sunEnabled == 1u && dot(params.sunDirection.xyz, params.sunDirection.xyz) > 0.000001)
    {
        uint slot;
        InterlockedAdd(rayCounter[0], 1u, slot);
        bool visible = false;
        if (params.rayBudget == 0u || slot < params.rayBudget)
        {
            const float3 direction = normalize(params.sunDirection.xyz);
            const float sunDist = max(globalUniform.rayLength, 16.0);
            visible = lightShaftTraceVisible(clusterCenter, clusterCenter + direction * sunDist);
        }
        sun = visible ? 1.0 : 0.0;
    }

    sunVisibility[clusterIndex] = sun;

    const float3 camPos = globalUniform.cameraPosition.xyz;
    const float nearPlane = shaftFroxelNear(globalUniform.volumeCameraNear);
    const float farPlane = shaftFroxelFar(globalUniform.volumeCameraNear, globalUniform.volumeCameraFar);
    const float radialMin = shaftFroxelSliceToDistance(t0, nearPlane, farPlane);
    const float radialMax = shaftFroxelSliceToDistance(t1, nearPlane, farPlane);
    const float3 dir00 = lightShaftVolumeRayDir(uv0);
    const float3 dir10 = lightShaftVolumeRayDir(float2(uv1.x, uv0.y));
    const float3 dir11 = lightShaftVolumeRayDir(uv1);
    const float3 dir01 = lightShaftVolumeRayDir(float2(uv0.x, uv1.y));
    const float3 dirCenter = normalize(dir00 + dir10 + dir11 + dir01);
    const float minCos = min(min(dot(dir00, dirCenter), dot(dir10, dirCenter)),
                             min(dot(dir11, dirCenter), dot(dir01, dirCenter)));
    const float3 norm0 = lightShaftFrustumNormal(dir10, dir00, dirCenter);
    const float3 norm1 = lightShaftFrustumNormal(dir11, dir10, dirCenter);
    const float3 norm2 = lightShaftFrustumNormal(dir01, dir11, dirCenter);
    const float3 norm3 = lightShaftFrustumNormal(dir00, dir01, dirCenter);

    const uint smokeCap = max(params.smokeClusterCapacity, 1u);
    const uint smokeBase = clusterIndex * (1u + smokeCap);
    uint smokeCount = 0u;
    const uint totalPuffs = min(params.smokePuffCount, MAX_VOLUMETRIC_SMOKE_PUFFS);

    for (uint si = 0u; si < totalPuffs; si++)
    {
        const uint pIdx = totalPuffs - 1u - si;
        const float4 cr = smokePuffs[pIdx].centerRadius;
        const float r = cr.w;
        if (r > 1e-5)
        {
            const float3 rel = cr.xyz - camPos;
            const float vLen = length(rel);
            const bool radialHit = (vLen + r >= radialMin) && (vLen - r <= radialMax);
            const bool frustumHit =
                dot(rel, dirCenter) + r >= radialMin * minCos &&
                dot(norm0, rel) >= -r &&
                dot(norm1, rel) >= -r &&
                dot(norm2, rel) >= -r &&
                dot(norm3, rel) >= -r;
            const float3 closest = clamp(cr.xyz, clusterMin, clusterMax);
            const float3 diff = cr.xyz - closest;
            if (radialHit && frustumHit && dot(diff, diff) <= r * r)
            {
                if (smokeCount < smokeCap)
                {
                    smokeLists[smokeBase + 1u + smokeCount] = pIdx;
                    smokeCount++;
                }
            }
        }
    }

    smokeLists[smokeBase] = smokeCount;
}
