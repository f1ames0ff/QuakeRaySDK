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

#define DESC_SET_GLOBAL_UNIFORM 0
#define DESC_SET_SURFACE_STAINS 12

#include "ShaderCommonHLSLFunc.hlsli"
#include "SurfaceStains.hlsli"

#define PROBE_DESC_SET 13

[[vk::binding(0, PROBE_DESC_SET)]] RWStructuredBuffer<ShStainHashEntry> probeHashEntries;
[[vk::binding(1, PROBE_DESC_SET)]] RWStructuredBuffer<ShSurfaceStainEvent> probeEvents;
[[vk::binding(2, PROBE_DESC_SET)]] RWStructuredBuffer<ShExpandedTileStamp> probeStamps;
[[vk::binding(3, PROBE_DESC_SET)]] RWStructuredBuffer<ShStainTileMeta> probeTileMetas;
[[vk::binding(4, PROBE_DESC_SET)]] RWStructuredBuffer<float> probeOutput;

[numthreads(1, 1, 1)]
void main(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const float3 n = float3(0.0, 0.0, 1.0);
    const float3 p = float3(1.25, -0.75, 0.0);
    uint axis = 0u;
    float3 uvn = (float3)0.0;
    surfaceStainProjectPoint(p, n, axis, uvn);
    const float2 pv = surfaceStainProjectVec2(float3(0.5, -0.25, 0.1), axis);
    const uint2 key = surfaceStainMakeKey(1, -1, 0, axis);
    const uint hash = surfaceStainHashKey(key);
    const bool recv = surfaceStainCanReceive(0u, 0u);

    float3 shadingNormal = n;
    float3 albedo = float3(0.5, 0.5, 0.5);
    float metallic = 0.25;
    float roughness = 0.8;
    float3 emis = (float3)0.0;
    float4 subsurface = (float4)0.0;
    applySurfaceStain(p, n, 0u, 0u, 1.0, true, shadingNormal, albedo, metallic, roughness, subsurface, emis);

    ShStainHashEntry he;
    he.keyLo = key.x;
    he.keyHi = key.y;
    he.tileIndex = hash;
    he.pad = 0u;
    probeHashEntries[0] = he;

    ShSurfaceStainEvent ev;
    ev.posAndRadius = float4(p, 0.25);
    ev.normalAndSeed = float4(n, asfloat(123u));
    ev.velAndKind = float4(0.0, 0.0, 0.0, asfloat(SURFACE_STAIN_KIND_BLOOD));
    ev.colorAndOpacity = float4(0.3, 0.01, 0.01, 0.85);
    ev.surfaceProps = float4(0.9, 0.0, 1.0, 0.0);
    probeEvents[0] = ev;

    ShExpandedTileStamp st;
    st.keyAndLink = uint4(key.x, key.y, SURFACE_STAIN_INVALID_INDEX, 0u);
    st.centerAndInvRad = float4(0.25, 0.25, 4.0, 4.0);
    st.axisAndSurf = float4(1.0, 0.0, 0.9, 0.0);
    st.colorAndOpacity = float4(0.3, 0.01, 0.01, 0.85);
    probeStamps[0] = st;

    ShStainTileMeta tm;
    tm.keyLo = key.x;
    tm.keyHi = key.y;
    tm.flags = SURFACE_STAIN_TILE_FLAG_ACTIVE;
    tm.lastUsedSeq = 1u;
    tm.lastDecayTime = 0.0;
    tm.dirtyStampMark = 0u;
    tm.lastHeatDecayTime = 0.0;
    tm.pad1 = 0u;
    probeTileMetas[0] = tm;

    probeOutput[0] = albedo.x + metallic + roughness + emis.x + pv.x + uvn.z + (recv ? 1.0 : 0.0);
}
