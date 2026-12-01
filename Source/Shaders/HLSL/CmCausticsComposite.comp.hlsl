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

#define DESC_SET_FRAMEBUFFERS 0
#define DESC_SET_GLOBAL_UNIFORM 1
#define DESC_SET_CAUSTICS 2

#include "ShaderCommonHLSLFunc.hlsli"
#include "Caustics.hlsli"

[[vk::binding(0, DESC_SET_CAUSTICS)]] StructuredBuffer<CausticsParams_BT> causticsParams;
[[vk::binding(1, DESC_SET_CAUSTICS)]] StructuredBuffer<CausticsPhoton> causticsPhotons;
[[vk::binding(2, DESC_SET_CAUSTICS)]] StructuredBuffer<uint> causticsIndices;
[[vk::binding(3, DESC_SET_CAUSTICS)]] StructuredBuffer<CausticsPhoton> causticsReflPhotons;
[[vk::binding(4, DESC_SET_CAUSTICS)]] StructuredBuffer<uint> causticsReflIndices;

[numthreads(8, 8, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    if (dispatchThreadID.x >= globalUniform.renderWidth || dispatchThreadID.y >= globalUniform.renderHeight)
    {
        return;
    }
    const int2 pix = int2(dispatchThreadID.xy);
    const int2 ownPix = getCheckerboardPix(pix);
    const CausticsParams_BT params = causticsParams[0];
    const uint debugMode = params.gridSize.y;
    if (debugMode == CAUSTICS_DEBUG_OFF)
    {
        return;
    }

    int2 mediaPix = ownPix;
    if (debugMode == CAUSTICS_DEBUG_MEDIA_REFR && mediaPix.x < getCheckerboardSeparatorX())
    {
        mediaPix.x += getCheckerboardSeparatorX();
    }
    const uint media = (uint)round(framebufMetallicRoughness_Sampled.Load(int3(mediaPix, 0)).z * 3.0);
    if (debugMode == CAUSTICS_DEBUG_MEDIA_REFR || debugMode == CAUSTICS_DEBUG_MEDIA_OWN)
    {
        float3 color = float3(0.05, 0.05, 0.05);
        if (media == MEDIA_TYPE_WATER) color = float3(0, 0, 1);
        else if (media == MEDIA_TYPE_GLASS) color = float3(0, 1, 0);
        else if (media == MEDIA_TYPE_ACID) color = float3(1, 0, 1);
        framebufFinal[pix] = float4(color, 1.0);
        return;
    }

    const float3 position = framebufSurfacePosition_Sampled.Load(int3(ownPix, 0)).xyz;
    const float3 normal = texelFetchNormalGeometry(ownPix);
    float3 irradiance = (float3)0.0;
    float photonCount = 0.0;
    bool inDomain = false;
    const bool presenceOnly = debugMode == CAUSTICS_DEBUG_PHOTONS || debugMode == CAUSTICS_DEBUG_GRID;
    if (media == MEDIA_TYPE_WATER)
    {
        inDomain = queryCausticsPhotons(position, normal, params, causticsPhotons, causticsIndices,
                                        irradiance, photonCount, presenceOnly);
    }
    else if (media == MEDIA_TYPE_VACUUM && (params.gridSize.z & CAUSTICS_FLAG_REFL_VALID) != 0u)
    {
        inDomain = queryCausticsPhotons(position, normal, params, causticsReflPhotons, causticsReflIndices,
                                        irradiance, photonCount, presenceOnly);
    }

    float3 color = (float3)0.0;
    if (debugMode == CAUSTICS_DEBUG_PHOTONS)
    {
        color = (float3)(photonCount > 0.0 ? 0.5 : 0.0);
    }
    else if (debugMode == CAUSTICS_DEBUG_GRID)
    {
        color = float3(inDomain ? 0.5 : 0.0, photonCount > 0.0 ? 0.5 : 0.0, 0.0);
    }
    else if (debugMode == CAUSTICS_DEBUG_PREVIEW)
    {
        const float3 value = irradiance * params.sunDirection.w / 3.141592653589793;
        color = value / ((float3)1.0 + value);
    }
    framebufFinal[pix] = float4(color, 1.0);
}
