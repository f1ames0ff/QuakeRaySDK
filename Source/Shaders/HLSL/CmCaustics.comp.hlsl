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

#define DESC_SET_TLAS 0
#define DESC_SET_GLOBAL_UNIFORM 1
#define DESC_SET_VERTEX_DATA 2
#define DESC_SET_TEXTURES 3
#define DESC_SET_CAUSTICS 4
#define MATERIAL_MAX_ALBEDO_LAYERS 1

#include "ShaderCommonHLSLFunc.hlsli"
#include "BRDF.hlsli"
#include "Random.hlsli"
#include "VertexData.hlsli"
#include "RayCone.hlsli"
#include "Media.hlsli"
#include "Water.hlsli"
#include "TurbWarp.hlsli"
#include "Caustics.hlsli"

[[vk::binding(0, DESC_SET_CAUSTICS)]] StructuredBuffer<CausticsParams_BT> causticsParams;
[[vk::binding(1, DESC_SET_CAUSTICS)]] RWStructuredBuffer<CausticsPhoton> causticsPhotons;
[[vk::binding(2, DESC_SET_CAUSTICS)]] RWStructuredBuffer<CausticsPhoton> causticsReflPhotons;
[[vk::binding(3, DESC_SET_CAUSTICS)]] StructuredBuffer<CausticsMapParams_BT> causticsMapParams;
[[vk::binding(4, DESC_SET_CAUSTICS)]] RWStructuredBuffer<uint> causticsMapEnergy;
[[vk::binding(5, DESC_SET_CAUSTICS)]] RWStructuredBuffer<uint> causticsMapDepth;
[[vk::binding(BINDING_ACCELERATION_STRUCTURE_MAIN, DESC_SET_TLAS)]] RaytracingAccelerationStructure topLevelAS;

#define CAUSTICS_RAY_EPS 0.01
#define CAUSTICS_WAVE_FOOTPRINT 0.5

struct CausticsHit
{
    ShTriangle shTriangle;
    float3 position;
    float3 normal;
    uint instanceCustomIndex;
    float rayT;
};

bool causticsTrace(const float3 origin, const float3 direction, const uint cullMask,
                  const float tMin, const float tMax, out CausticsHit hit)
{
    RayQuery<RAY_FLAG_SKIP_CLOSEST_HIT_SHADER> query;
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = tMin;
    ray.TMax = tMax;
    query.TraceRayInline(topLevelAS, RAY_FLAG_NONE, cullMask, ray);

    while (query.Proceed())
    {
        if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE)
        {
            const ShTriangle candidate = getTriangle((int)query.CandidateInstanceIndex(),
                (int)query.CandidateInstanceID(), (int)query.CandidateGeometryIndex(),
                (int)query.CandidatePrimitiveIndex());
            const float2 bary = query.CandidateTriangleBarycentrics();
            const float3 weights = float3(1.0 - bary.x - bary.y, bary.x, bary.y);
            const float2 uv = getSurfaceTexCoord(candidate.geometryInstanceFlags,
                                                  mul(candidate.layerTexCoord[0], weights));
            const float4 color = getTextureSampleLod(candidate.materials[0][MATERIAL_ALBEDO_ALPHA_INDEX], uv, 0.0) *
                                 candidate.materialColors[0];
            bool accepted;
            if ((candidate.geometryInstanceFlags & GEOM_INST_FLAG_ALPHA_TRANSMISSION) != 0u)
            {
                uint seed = query.CandidateInstanceID() * 73856093u ^ query.CandidatePrimitiveIndex() * 19349663u ^
                            globalUniform.frameId * 83492791u;
                seed ^= seed >> 13;
                seed *= 1274126177u;
                seed ^= seed >> 16;
                accepted = float(seed) * (1.0 / 4294967296.0) >= 1.0 - color.a;
            }
            else
            {
                accepted = (color.r + color.g + color.b) / 3.0 * color.a + color.a >= 0.5;
            }
            if (accepted)
            {
                query.CommitNonOpaqueTriangleHit();
            }
        }
    }

    if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
    {
        return false;
    }
    hit.instanceCustomIndex = query.CommittedInstanceID();
    hit.rayT = query.CommittedRayT();
    hit.shTriangle = getTriangle((int)query.CommittedInstanceIndex(), (int)query.CommittedInstanceID(),
                                 (int)query.CommittedGeometryIndex(), (int)query.CommittedPrimitiveIndex());
    const float2 bary = query.CommittedTriangleBarycentrics();
    const float3 weights = float3(1.0 - bary.x - bary.y, bary.x, bary.y);
    hit.position = mul(hit.shTriangle.positions, weights);
    if ((hit.shTriangle.geometryInstanceFlags & GEOM_INST_FLAG_EXACT_NORMALS) != 0u)
    {
        hit.normal = safeNormalize(cross(getColumn(hit.shTriangle.positions, 1) - getColumn(hit.shTriangle.positions, 0),
                                        getColumn(hit.shTriangle.positions, 2) - getColumn(hit.shTriangle.positions, 0)));
        if (dot(hit.normal, direction) > 0.0)
        {
            hit.normal = -hit.normal;
        }
    }
    else
    {
        hit.normal = safeNormalize(mul(hit.shTriangle.normals, weights));
    }
    return all(isfinite(hit.position)) &&
           ((hit.instanceCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_SKY) != 0u || dot(hit.normal, hit.normal) > 0.5);
}

bool causticsDifferentialRay(const float3 sourceOffset, const CausticsHit waterHit,
                            const float3 waterNormal, const float3 incidentDirection,
                            const bool reflection, out float3 waterOffset, out float3 direction)
{
    waterOffset = (float3)0.0;
    direction = (float3)0.0;
    const float waterDenominator = dot(waterNormal, incidentDirection);
    if (abs(waterDenominator) < 1e-3)
    {
        return false;
    }
    waterOffset = sourceOffset -
        incidentDirection * (dot(waterNormal, sourceOffset) / waterDenominator);
    const float3 normal = getWaterNormalForFootprint(incidentDirection, waterNormal, waterHit.position + waterOffset,
                                                     CAUSTICS_WAVE_FOOTPRINT);
    direction = reflection ? reflect(incidentDirection, normal) :
        refract(incidentDirection, normal, 1.0 / getIndexOfRefraction(MEDIA_TYPE_WATER));
    return all(isfinite(waterOffset)) && all(isfinite(direction)) && dot(direction, direction) > 0.5;
}

CausticsPhoton causticsMakePhoton(const CausticsHit hit, const float3 power,
                                 const CausticsHit waterHit, const float3 waterNormal,
                                 const float3 incidentDirection, const float3 outgoingDirection, const bool reflection,
                                 const CausticsParams_BT params)
{
    CausticsPhoton photon;
    photon.position = float4(hit.position, 1.0);
    photon.normal = float4(hit.normal, 0.0);
    photon.power = float4(power, 0.0);

    const float3x3 basis = getONB(hit.normal);
    const float3 tangentX = getColumn(basis, 0);
    const float3 tangentY = getColumn(basis, 1);
    float3 footprintX = tangentX * params.gatherParams.x;
    float3 footprintY = tangentY * params.gatherParams.x;
    const float delta = max(0.05, params.sourceMinAndStep.z * 0.25);
    float3 px, mx, py, my, dx, rx, dy, ry;
    if ((params.gridSize.z & CAUSTICS_FLAG_MAP) == 0u &&
        causticsDifferentialRay(float3(delta, 0, 0), waterHit, waterNormal,
                                incidentDirection, reflection, px, dx) &&
        causticsDifferentialRay(float3(-delta, 0, 0), waterHit, waterNormal,
                                incidentDirection, reflection, mx, rx) &&
        causticsDifferentialRay(float3(0, delta, 0), waterHit, waterNormal,
                                incidentDirection, reflection, py, dy) &&
        causticsDifferentialRay(float3(0, -delta, 0), waterHit, waterNormal,
                                incidentDirection, reflection, my, ry))
    {
        const float pathLength = length(hit.position - waterHit.position);
        const float denominator = -max(1e-4, -dot(hit.normal, outgoingDirection));
        const float3 derivativeX = ((px - mx) + pathLength * (dx - rx)) / (2.0 * delta);
        const float3 derivativeY = ((py - my) + pathLength * (dy - ry)) / (2.0 * delta);
        footprintX = (derivativeX - outgoingDirection * (dot(hit.normal, derivativeX) / denominator)) *
                     (2.0 * params.sourceMinAndStep.z);
        footprintY = (derivativeY - outgoingDirection * (dot(hit.normal, derivativeY) / denominator)) *
                     (2.0 * params.sourceMinAndStep.z);
    }

    const float2 x = float2(dot(footprintX, tangentX), dot(footprintX, tangentY));
    const float2 y = float2(dot(footprintY, tangentX), dot(footprintY, tangentY));
    const float c00 = x.x * x.x + y.x * y.x;
    const float c01 = x.x * x.y + y.x * y.y;
    const float c11 = x.y * x.y + y.y * y.y;
    const float mean = 0.5 * (c00 + c11);
    const float halfDifference = 0.5 * (c00 - c11);
    const float eigenDifference = sqrt(halfDifference * halfDifference + c01 * c01);
    float angle = abs(c00 - c11) + abs(c01) > 1e-8 ? 0.5 * atan2(2.0 * c01, c00 - c11) : 0.0;
    const float minimumRadiusSquared = params.gatherParams.z * params.gatherParams.z;
    float a = sqrt(max(minimumRadiusSquared, mean + eigenDifference));
    float b = sqrt(max(minimumRadiusSquared, mean - eigenDifference));
    if (!isfinite(a) || !isfinite(b))
    {
        a = b = params.gatherParams.x;
        angle = 0.0;
    }
    const float3 axisX = tangentX * cos(angle) + tangentY * sin(angle);
    const float3 axisY = cross(hit.normal, axisX);
    uint level = 0u;
    float cellSize = params.gatherParams.x;
    while (max(a, b) > cellSize && level < CAUSTICS_MAX_BIN_LEVEL)
    {
        cellSize *= 2.0;
        level++;
    }
    if (max(a, b) > cellSize)
    {
        a = b = params.gatherParams.x;
        level = 0u;
    }
    photon.normal.w = (float)level;
    photon.footprintX = float4(axisX, a);
    photon.footprintY = float4(axisY, b);
    return photon;
}

[numthreads(8, 8, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const CausticsParams_BT params = causticsParams[0];
    const uint resolution = params.gridSize.x;
    const uint2 cell = dispatchThreadID.xy;
    if (cell.x >= resolution || cell.y >= resolution)
    {
        return;
    }
    const uint index = cell.y * resolution + cell.x;
    const CausticsPhoton empty = (CausticsPhoton)0;
    causticsPhotons[index] = empty;
    causticsReflPhotons[index] = empty;

    const uint seed = 747796405u + cell.x * 2891336453u + cell.y * 277803737u;
    const float2 jitter = float2(rnd16(seed, 0x51u), rnd16(seed, 0x52u));
    const float2 worldXY = params.sourceMinAndStep.xy + (float2(cell) + jitter) * params.sourceMinAndStep.z;
    const float3 origin = float3(worldXY, params.gridMinAndTexel.w);
    const float3 direction = -params.sunDirection.xyz;

    uint worldMask = globalUniform.rayCullMaskWorld;
    if (globalUniform.lightIndexIgnoreFPVShadows != LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET)
    {
        worldMask |= INSTANCE_MASK_FIRST_PERSON_VIEWER;
    }

    CausticsHit waterHit;
    bool foundWater = false;
    float tMin = 0.0;
    for (uint skip = 0u; skip < 8u; skip++)
    {
        if (!causticsTrace(origin, direction, worldMask | INSTANCE_MASK_REFRACT, tMin,
                           params.sourceMinAndStep.w, waterHit))
        {
            break;
        }
        if ((waterHit.instanceCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_SKY) != 0u)
        {
            tMin = waterHit.rayT + CAUSTICS_RAY_EPS;
            continue;
        }
        foundWater = (waterHit.shTriangle.geometryInstanceFlags & GEOM_INST_FLAG_MEDIA_TYPE_WATER) != 0u;
        break;
    }
    if (!foundWater)
    {
        return;
    }

    float3 waterNormal = waterHit.normal;
    if (dot(waterNormal, direction) > 0.0)
    {
        waterNormal = -waterNormal;
    }
    const float3 waveNormal = getWaterNormalForFootprint(direction, waterNormal, waterHit.position,
                                                        CAUSTICS_WAVE_FOOTPRINT);
    if (!all(isfinite(waveNormal)) || dot(waveNormal, waveNormal) < 0.5)
    {
        return;
    }
    const float fresnel = getFresnelSchlick(1.0, getIndexOfRefraction(MEDIA_TYPE_WATER), direction, waveNormal);
    const float area = params.sourceMinAndStep.z * params.sourceMinAndStep.z;
    const float3 incidentPower = params.sunColor.rgb * max(0.0, -direction.z) * area;

    if ((params.gridSize.z & CAUSTICS_FLAG_REFL_VALID) != 0u)
    {
        const float3 reflected = reflect(direction, waveNormal);
        CausticsHit hit;
        if (dot(reflected, waterNormal) > 0.0 &&
            causticsTrace(waterHit.position + reflected * CAUSTICS_RAY_EPS, reflected,
                           worldMask, CAUSTICS_RAY_EPS, params.sourceMinAndStep.w, hit) &&
            (hit.instanceCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_SKY) == 0u &&
            dot(hit.normal, -reflected) > 0.0)
        {
            causticsReflPhotons[index] = causticsMakePhoton(hit, incidentPower * fresnel,
                waterHit, waterNormal, direction, reflected, true, params);
        }
    }

    const float3 refracted = refract(direction, waveNormal, 1.0 / getIndexOfRefraction(MEDIA_TYPE_WATER));
    CausticsHit hit;
    if (all(isfinite(refracted)) && dot(refracted, refracted) > 0.0 &&
        causticsTrace(waterHit.position + refracted * CAUSTICS_RAY_EPS, refracted,
                       worldMask, CAUSTICS_RAY_EPS, params.sourceMinAndStep.w, hit) &&
        (hit.instanceCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_SKY) == 0u &&
        dot(hit.normal, -refracted) > 0.0)
    {
        const float pathLength = length(hit.position - waterHit.position);
        const float3 power = incidentPower * (1.0 - fresnel) * getMediaTransmittance(MEDIA_TYPE_WATER, pathLength);
        const CausticsPhoton photon = causticsMakePhoton(hit, power, waterHit, waterNormal,
                                                        direction, refracted, false, params);
        causticsPhotons[index] = photon;
        if ((params.gridSize.z & CAUSTICS_FLAG_MAP) != 0u)
        {
            causticsMapAccumulate(photon.position.xyz, photon.power.rgb,
                                  causticsMapParams[0], causticsMapEnergy, causticsMapDepth);
        }
    }
}
