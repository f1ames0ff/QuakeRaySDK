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
// Inline RayQuery regression probe: exercises the production AlphaTestInline.hlsli
// helpers against a minimal synthetic TLAS built by Tests/RayQueryRegressionGpu.cpp.

#define COMPUTE_SHADER_INLINE_RT 1
#define DESC_SET_TLAS 0
#define DESC_SET_GLOBAL_UNIFORM 2
#define DESC_SET_VERTEX_DATA 3
#define DESC_SET_TEXTURES 4
#define MATERIAL_MAX_ALBEDO_LAYERS 0

#include "ShaderCommonHLSLFunc.hlsli"
#include "Structs.hlsli"
#include "VertexData.hlsli"
#include "Media.hlsli"
#include "TurbWarp.hlsli"

[[vk::binding(BINDING_ACCELERATION_STRUCTURE_MAIN, DESC_SET_TLAS)]] RaytracingAccelerationStructure topLevelAS;
[[vk::binding(1, DESC_SET_TLAS)]] RWStructuredBuffer<float4> probeOut;

struct ProbeParams
{
    uint testId;
    uint pad0;
    uint pad1;
    uint pad2;
    float4 rayOriginOrStart;
    float4 rayDirOrEnd;
};

[[vk::binding(0, 1)]] ConstantBuffer<ProbeParams> probeParams;

uint getAdditionalRayFlags()
{
    return globalUniform.rayCullBackFaces != 0 ? RAY_FLAG_CULL_FRONT_FACING_TRIANGLES : 0;
}

uint getPrimaryVisibilityCullMask()
{
    return globalUniform.rayCullMaskWorld | INSTANCE_MASK_REFRACT | INSTANCE_MASK_FIRST_PERSON;
}

uint getShadowCullMask(uint surfInstCustomIndex)
{
    const uint world = globalUniform.rayCullMaskWorld_Shadow;
    if ((surfInstCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON) != 0)
    {
        return world | INSTANCE_MASK_FIRST_PERSON;
    }
    return world | INSTANCE_MASK_FIRST_PERSON_VIEWER;
}

void resetPayload(inout ShPayload g_payload)
{
    g_payload.baryCoords = (float2)0.0;
    g_payload.instIdAndIndex = UINT32_MAX;
    g_payload.geomAndPrimIndex = UINT32_MAX;
    g_payload.glassTint = (float3)1.0;
    g_payload.glassDistance = globalUniform.rayLength * 2.0;
    g_payload.glassFilter = (float4)0.0;
}

#include "AlphaTestInline.hlsli"

float hitIdFor(const ShPayload p)
{
    if (p.instIdAndIndex == UINT32_MAX)
    {
        return -1.0;
    }
    const int2 ids = unpackInstanceIdAndCustomIndex(p.instIdAndIndex);
    return float(ids.y);
}

[numthreads(1, 1, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    if (dispatchThreadID.x != 0u)
    {
        return;
    }

    const float3 origin = probeParams.rayOriginOrStart.xyz;

    if (probeParams.testId == 0u)
    {
        const float3 dir = normalize(probeParams.rayDirOrEnd.xyz);
        const ShPayload evenPayload = tracePrimaryRayInline(origin, dir, int2(0, 0));
        const ShPayload oddPayload = tracePrimaryRayInline(origin, dir, int2(1, 0));
        float ignoredHitT = 0.0;
        const ShPayload secondaryPayload = traceSecondaryRayInlineFull(
            origin, dir, getAdditionalRayFlags(), getPrimaryVisibilityCullMask(),
            2.5e-5 * globalUniform.sceneUnitsPerHostUnit, globalUniform.rayLength, ignoredHitT);
        probeOut[0] = float4(hitIdFor(evenPayload), evenPayload.glassFilter.z,
                             evenPayload.glassDistance, ignoredHitT);
        probeOut[1] = float4(hitIdFor(oddPayload), oddPayload.glassFilter.z,
                             oddPayload.glassDistance, 0.0);
        probeOut[2] = float4(hitIdFor(secondaryPayload), 0.0, 0.0, 0.0);
        probeOut[3] = float4(0.0, 0.0, 0.0, 0.0);
    }
    else if (probeParams.testId == 1u)
    {
        const float3 dir = normalize(probeParams.rayDirOrEnd.xyz);
        const ShPayload payload = tracePrimaryRayInline(origin, dir, int2(0, 0));
        probeOut[0] = float4(hitIdFor(payload), payload.glassFilter.z, payload.glassDistance, 0.0);
    }
    else if (probeParams.testId == 2u)
    {
        const float3 end = probeParams.rayDirOrEnd.xyz;
        const float3 vis = traceInlineShadowRayFull(0u, origin, end, false);
        probeOut[0] = float4(vis, 1.0);
    }
    else if (probeParams.testId == 3u)
    {
        probeOut[0] = getTextureSampleLod(1u, float2(0.5, 0.5), 0.0);
        probeOut[1] = getTextureSampleLod(0u, float2(0.5, 0.5), 0.0);
    }
    else if (probeParams.testId == 4u)
    {
        const float3 end = probeParams.rayDirOrEnd.xyz;
        const float3 vis = traceInlineShadowRay(0u, origin, end, false);
        probeOut[0] = float4(vis, 1.0);
    }
}
