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

#include "Utils.hlsli"
#include "SurfaceStains.hlsli"

struct SurfaceStainUpdateParams_BT
{
    uint  cpuEventCount;
    uint  decayCursor;
    uint  decayTileCount;
    float simTime;
    float wetDecayRate;
    float heatDecayRate;
    float minDecayStepSec;
    float minHeatDecayStepSec;
};

[[vk::binding(0, 0)]] ConstantBuffer<SurfaceStainUpdateParams_BT> updateParams;
[[vk::binding(1, 0)]] StructuredBuffer<ShSurfaceStainEvent> gpuEventBuffer;
[[vk::binding(2, 0)]] StructuredBuffer<ShSurfaceStainEvent> cpuEventBuffer;
[[vk::binding(3, 0)]] RWStructuredBuffer<uint> stainCounters;
[[vk::binding(4, 0)]] RWStructuredBuffer<ShExpandedTileStamp> expandedStamps;

uint expandStainHash(uint v)
{
    uint s = v * 747796405u + 2891336453u;
    uint w = ((s >> ((s >> 28u) + 4u)) ^ s) * 277803737u;
    return (w >> 22u) ^ w;
}

[numthreads(64, 1, 1)]
void main(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint gpuCount = min(stainCounters[SURFACE_STAIN_CNT_GPU_EVENTS], SURFACE_STAIN_MAX_EVENTS);
    const uint cpuCount = min(updateParams.cpuEventCount, SURFACE_STAIN_MAX_CPU_EVENTS);
    const uint totalCount = gpuCount + cpuCount;

    const uint tid = dispatchThreadId.x;
    if (tid >= totalCount)
    {
        return;
    }

    ShSurfaceStainEvent ev;
    if (tid < gpuCount)
    {
        ev = gpuEventBuffer[tid];
    }
    else
    {
        ev = cpuEventBuffer[tid - gpuCount];
    }

    const float opacity = saturate(ev.colorAndOpacity.a);
    const float wetness = saturate(ev.surfaceProps.x);
    const float heat    = saturate(ev.surfaceProps.y);
    if (opacity <= 0.002 && wetness <= 0.002 && heat <= 0.002)
    {
        return;
    }

    const float3 N = safeNormalize(ev.normalAndSeed.xyz);
    const float3 biasedPos = ev.posAndRadius.xyz + N * 0.002;

    uint axis = 0u;
    float3 uvn = (float3)0.0;
    surfaceStainProjectPoint(biasedPos, N, axis, uvn);

    const uint seed       = asuint(ev.normalAndSeed.w) ^ expandStainHash(tid + 1u);
    const uint kindAndObj = asuint(ev.velAndKind.w);
    const uint kind       = kindAndObj & 0xFFu;
    const uint objectId   = (kindAndObj >> SURFACE_STAIN_EVENT_OBJ_SHIFT) & SURFACE_STAIN_OBJECT_ID_MASK;

    const float3 vel = ev.velAndKind.xyz;
    const float3 velTang = vel - N * dot(vel, N);
    const float2 projTang = surfaceStainProjectVec2(velTang, axis);
    const float projLen = length(projTang);
    const float stretchScale = max(ev.surfaceProps.z, 0.0);
    const float oblique = (stretchScale > 0.0 && projLen > 0.35)
        ? smoothstep(0.35, 3.5, projLen)
        : 0.0;

    float2 dirMajor;
    if (oblique > 0.05 && projLen > 1e-4)
    {
        dirMajor = projTang / projLen;
    }
    else
    {
        const float angle = float(seed & 0xFFFFu) * (2.0 * M_PI / 65536.0);
        dirMajor = float2(cos(angle), sin(angle));
    }

    uint brushChannel = SURFACE_STAIN_BRUSH_BLOOD;
    if (ev.surfaceProps.w > 0.5)
    {
        brushChannel = uint(ev.surfaceProps.w - 0.5) & 3u;
    }
    else if (kind == SURFACE_STAIN_KIND_WATER)
    {
        brushChannel = SURFACE_STAIN_BRUSH_WATER;
    }
    else if (kind == SURFACE_STAIN_KIND_LAVA || kind == SURFACE_STAIN_KIND_SCORCH)
    {
        brushChannel = SURFACE_STAIN_BRUSH_SCORCH;
    }
    else if (oblique > 0.75)
    {
        brushChannel = SURFACE_STAIN_BRUSH_STREAK;
    }

    const float radMinor = clamp(ev.posAndRadius.w, 0.015, 0.40);
    const float radMajor = clamp(radMinor * lerp(1.0, min(1.8, 1.0 + 0.22 * projLen * stretchScale), oblique), 0.015, 0.42);

    const float gutterWorld = float(SURFACE_STAIN_TILE_GUTTER) / float(SURFACE_STAIN_TILE_INTERIOR);
    const float uReach = max(radMajor, radMinor) + gutterWorld;

    const float nAbs = abs((axis <= 1u) ? N.x : ((axis <= 3u) ? N.y : N.z));
    const float tanSlope = sqrt(max(1.0 - nAbs * nAbs, 0.0)) / max(nAbs, 0.35);
    const float nReach = uReach * tanSlope + 0.001;

    const int baseCellU = int(floor(uvn.x / SURFACE_STAIN_TILE_WORLD_SIZE));
    const int baseCellV = int(floor(uvn.y / SURFACE_STAIN_TILE_WORLD_SIZE));
    const int baseCellN = int(floor(uvn.z / SURFACE_STAIN_NORMAL_SLICE_SIZE));

    const int minU = max(baseCellU - 1, int(floor((uvn.x - uReach) / SURFACE_STAIN_TILE_WORLD_SIZE)));
    const int maxU = min(baseCellU + 1, int(floor((uvn.x + uReach) / SURFACE_STAIN_TILE_WORLD_SIZE)));
    const int minV = max(baseCellV - 1, int(floor((uvn.y - uReach) / SURFACE_STAIN_TILE_WORLD_SIZE)));
    const int maxV = min(baseCellV + 1, int(floor((uvn.y + uReach) / SURFACE_STAIN_TILE_WORLD_SIZE)));
    const int minN = max(baseCellN - 1, int(floor((uvn.z - nReach) / SURFACE_STAIN_NORMAL_SLICE_SIZE)));
    const int maxN = min(baseCellN + 1, int(floor((uvn.z + nReach) / SURFACE_STAIN_NORMAL_SLICE_SIZE)));

    uint emitted = 0u;
    [loop]
    for (int dnIdx = 0; dnIdx < 3; dnIdx++)
    {
        const int cn = baseCellN + ((dnIdx == 0) ? 0 : ((dnIdx == 1) ? -1 : 1));
        if (cn < minN || cn > maxN)
        {
            continue;
        }
        [loop]
        for (int cv = minV; cv <= maxV; cv++)
        {
            [loop]
            for (int cu = minU; cu <= maxU; cu++)
            {
                if (emitted >= 12u)
                {
                    return;
                }

                uint dstIdx = 0u;
                InterlockedAdd(stainCounters[SURFACE_STAIN_CNT_EXPANDED_STAMPS], 1u, dstIdx);
                if (dstIdx >= SURFACE_STAIN_MAX_TILE_STAMPS)
                {
                    return;
                }

                const uint2 key = surfaceStainMakeKey(cu, cv, cn, axis, objectId);

                ShExpandedTileStamp stamp;
                stamp.keyAndLink = uint4(
                    key.x,
                    key.y,
                    SURFACE_STAIN_INVALID_INDEX,
                    (brushChannel & 3u) | ((seed & 0xFFFFu) << 8u));
                stamp.centerAndInvRad = float4(
                    uvn.x - float(cu) * SURFACE_STAIN_TILE_WORLD_SIZE,
                    uvn.y - float(cv) * SURFACE_STAIN_TILE_WORLD_SIZE,
                    1.0 / max(radMajor, 1e-4),
                    1.0 / max(radMinor, 1e-4));
                stamp.axisAndSurf = float4(dirMajor.x, dirMajor.y, wetness, heat);
                stamp.colorAndOpacity = float4(saturate(ev.colorAndOpacity.rgb), opacity);

                expandedStamps[dstIdx] = stamp;
                emitted++;
            }
        }
    }
}
