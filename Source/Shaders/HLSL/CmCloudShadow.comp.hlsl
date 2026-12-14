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

struct CmCloudShadowParams_BT
{
    float4 sunDirection;
    float4 cloudLayer;
    float4 cloudMarch;
    float4 mapProjection;
    float4 cloudShape;
};

[[vk::binding(0, 0), vk::image_format("r16f")]] RWTexture3D<float> cloudShadowOut;
[[vk::binding(1, 0)]] ConstantBuffer<CmCloudShadowParams_BT> params;
[[vk::binding(2, 0)]] Texture3D<float4> cloudShapeNoiseTex;
[[vk::binding(3, 0)]] Texture3D<float4> cloudDetailNoiseTex;
[[vk::binding(4, 0)]] SamplerState cloudNoiseSampler;
[[vk::binding(5, 0)]] Texture2D<float4> cloudWeatherTex;

#include "CloudLayer.hlsli"
#include "CloudShadowMap.hlsli"

[numthreads(16, 16, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    int2 ipos = (int2)dispatchThreadID.xy;
    int size = (int)(params.mapProjection.w + 0.5);

    if (ipos.x >= size || ipos.y >= size)
    {
        return;
    }

    uint sizeX, sizeY, slices;
    cloudShadowOut.GetDimensions(sizeX, sizeY, slices);

    CloudLayer layer;
    layer.altitude  = params.sunDirection.w;
    layer.thickness = max(params.cloudLayer.x, 0.025);
    layer.coverage  = clamp(params.cloudLayer.y, 0.0, 1.0);
    layer.density   = max(params.cloudLayer.z, 0.0);
    layer.detail    = clamp(params.cloudLayer.w, 0.0, 1.0);
    layer.time      = params.cloudMarch.x;
    layer.speed     = params.cloudMarch.y;
    cloudApplyShapeParams(layer, params.cloudShape);
    cloudPrepareLayer(layer);

    float3 rawSunDir = normalize(params.sunDirection.xyz);
    if (layer.coverage <= 1.0e-3 || layer.density <= 0.0 || rawSunDir.z <= CLOUD_SHADOW_HORIZON_CUTOFF)
    {
        for (int k = 0; k < (int)slices; k++)
        {
            cloudShadowOut[int3(ipos, k)] = 0.0;
        }
        return;
    }

    int steps = CLOUD_SHADOW_STEPS;

    float extent = max(params.mapProjection.z, 0.025);
    float2 flatPos = params.mapProjection.xy + ((float2)ipos + 0.5) / (float)size * extent;

    float3 sunDir = cloudShadowEffectiveSunDir(rawSunDir);
    float3 origin = float3(flatPos.x, flatPos.y, layer.altitude);
    origin.xy += sunDir.xy * (params.cloudMarch.w / sunDir.z);

    float dt = layer.thickness / sunDir.z / (float)steps;
    float3 tangent;
    float3 bitangent;
    float sampleStep;
    cloudSunSampleBasis(sunDir, dt, tangent, bitangent, sampleStep);

    int k = (int)slices - 1;
    const float invSliceSpan = 1.0 / (float)max((int)slices - 1, 1);

    while (k >= 0)
    {
        const float partial = ((float)k * invSliceSpan) * (float)steps;
        const int first = min((int)floor(partial), steps);
        if (first < steps)
        {
            break;
        }
        cloudShadowOut[int3(ipos, k)] = 0.0;
        k--;
    }

    // Stream top-down with one scalar accumulator to avoid holding 65 prefix/suffix floats in VGPRs.
    float suffix = 0.0;
    for (int i = steps - 1; i >= 0; i--)
    {
        const float at = ((float)i + 0.5) * dt;
        const float3 samplePos = cloudSunSample(origin, sunDir, at, tangent, bitangent, sampleStep, i);
        const float h = (samplePos.z - layer.altitude) / layer.thickness;
        const float col = cloudDensity3D(
            layer, samplePos, h, false,
            cloudShapeNoiseTex, cloudDetailNoiseTex, cloudWeatherTex, cloudNoiseSampler) * dt;

        while (k >= 0)
        {
            const float partial = ((float)k * invSliceSpan) * (float)steps;
            const int first = min((int)floor(partial), steps);
            if (first != i)
            {
                break;
            }
            const float above = suffix + col * ((float)(i + 1) - partial);
            cloudShadowOut[int3(ipos, k)] = cloudOpticalDepth(layer, above);
            k--;
        }

        suffix += col;
    }
}
