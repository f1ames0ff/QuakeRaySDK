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

#define DESC_SET_SURFACE_STAINS 0

#include "ShaderCommonHLSL.hlsli"
#include "Utils.hlsli"
#include "SurfaceStains.hlsli"

struct StainProbeParams
{
    float4   posAndLod;
    float4   normalAndCustomIdx;
    float4   albedoAndMetallic;
    float4   roughnessAndGeomFlags;
    float4   shadingNormalAndPad;
    float4x4 model;
};

[[vk::binding(0, 1)]] ConstantBuffer<StainProbeParams> probeParams;
[[vk::binding(1, 1)]] RWStructuredBuffer<float4> probeOut;

[numthreads(1, 1, 1)]
void main(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    if (dispatchThreadId.x != 0u)
    {
        return;
    }

    float3 shadingNormal = (dot(probeParams.shadingNormalAndPad.xyz, probeParams.shadingNormalAndPad.xyz) > 1e-6)
        ? probeParams.shadingNormalAndPad.xyz
        : probeParams.normalAndCustomIdx.xyz;
    float3 albedo = probeParams.albedoAndMetallic.rgb;
    float metallic = probeParams.albedoAndMetallic.a;
    float roughness = probeParams.roughnessAndGeomFlags.x;
    const uint instCustomIdx = asuint(probeParams.normalAndCustomIdx.w);
    const uint geomFlags = asuint(probeParams.roughnessAndGeomFlags.y);
    const uint portalIndexField = asuint(probeParams.roughnessAndGeomFlags.z);
    float3 emis = (float3)0.0;
    float4 subsurface = (float4)0.0;

    const bool enableWetReflections = (probeParams.shadingNormalAndPad.w > 0.5);

    if ((stainReadCounters[SURFACE_STAIN_CNT_HAS_ANY_STAINS] != 0u ||
         asuint(waterWetVolumes[0].aabbMin.w) != 0u) &&
        surfaceStainCanReceive(instCustomIdx, geomFlags, portalIndexField))
    {
        const uint stainObjectId = surfaceStainUnpackObjectId(portalIndexField);
        if (stainObjectId != 0u)
        {
            float3 localPos;
            float3 localNormal;
            float3 unusedVel;
            if (surfaceStainWorldToLocal(
                    probeParams.model,
                    probeParams.posAndLod.xyz,
                    probeParams.normalAndCustomIdx.xyz,
                    (float3)0.0,
                    localPos,
                    localNormal,
                    unusedVel))
            {
                applySurfaceStainSpace(
                    localPos,
                    probeParams.posAndLod.xyz,
                    localNormal,
                    probeParams.normalAndCustomIdx.xyz,
                    stainObjectId,
                    probeParams.posAndLod.w,
                    enableWetReflections,
                    shadingNormal,
                    albedo,
                    metallic,
                    roughness,
                    subsurface,
                    emis);
            }
        }
        else
        {
            applySurfaceStainSpace(
                probeParams.posAndLod.xyz,
                probeParams.posAndLod.xyz,
                probeParams.normalAndCustomIdx.xyz,
                probeParams.normalAndCustomIdx.xyz,
                0u,
                probeParams.posAndLod.w,
                enableWetReflections,
                shadingNormal,
                albedo,
                metallic,
                roughness,
                subsurface,
                emis);
        }
    }

    probeOut[0] = float4(albedo, metallic);
    probeOut[1] = float4(roughness, emis);
    probeOut[2] = float4(shadingNormal, 0.0);
    probeOut[3] = subsurface;
}
