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

#define DESC_SET_DEPTH_BOUNDS 0
#define DESC_SET_GLOBAL_UNIFORM 1
#define DESC_SET_TLAS 2

#include "ShaderCommonHLSLFunc.hlsli"
#include "LightShafts.hlsli"

struct DepthBoundsPush_BT
{
    uint flags;
};

[[vk::push_constant]] ConstantBuffer<DepthBoundsPush_BT> push;

[[vk::binding(0, DESC_SET_DEPTH_BOUNDS)]] Texture2D<float4> depthWorldTex;
[[vk::binding(1, DESC_SET_DEPTH_BOUNDS), vk::image_format("rg32f")]] RWTexture2D<float2> depthBoundsOut;
[[vk::binding(2, DESC_SET_DEPTH_BOUNDS)]] Texture2D<float> occluderDepthTex;
[[vk::binding(3, DESC_SET_DEPTH_BOUNDS)]] Texture2D<uint4> primaryToReflRefrTex;
[[vk::binding(0, DESC_SET_TLAS)]] RaytracingAccelerationStructure topLevelAS;

groupshared float s_minOpaque[64];
groupshared float s_maxOpaque[64];
groupshared uint s_flags[64];
groupshared float s_minLiquid[64];
groupshared uint s_px[5][64];
groupshared int s_score[5][64];
groupshared float s_tracedMin[5];
groupshared float s_tracedMax[5];

float3 depthBoundsRayDirection(float2 uv)
{
    const float2 ndc = uv * 2.0 - 1.0;
    float4 farPoint = mul(globalUniform.volumeViewProjInv, float4(ndc, 1.0, 1.0));
    farPoint.xyz *= abs(farPoint.w) > 1e-6 ? (1.0 / farPoint.w) : 1.0;
    return normalize(farPoint.xyz - globalUniform.cameraPosition.xyz);
}

uint depthBoundsOpaqueMask()
{
    const uint baseShadow = (globalUniform.rayCullMaskWorld_Shadow != 0u)
        ? globalUniform.rayCullMaskWorld_Shadow
        : globalUniform.rayCullMaskWorld;
    const uint skyBits = globalUniform.rayCullMaskWorld & uint(INSTANCE_MASK_WORLD_2);
    return (baseShadow | skyBits) & ~uint(INSTANCE_MASK_GLASS | INSTANCE_MASK_REFRACT);
}

float traceLiquidColumnSolidDist(int2 pix, int2 renderSize, float nearPlane, float farPlane)
{
    const float2 uv = (float2(pix) + 0.5) / float2(renderSize);
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER> query;
    RayDesc rayDesc;
    rayDesc.Origin = globalUniform.cameraPosition.xyz;
    rayDesc.Direction = depthBoundsRayDirection(uv);
    rayDesc.TMin = 0.0025;
    rayDesc.TMax = farPlane;

    query.TraceRayInline(topLevelAS, RAY_FLAG_NONE, depthBoundsOpaqueMask(), rayDesc);
    while (query.Proceed())
    {
    }

    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        return clamp(query.CommittedRayT(), nearPlane, farPlane);
    }
    return farPlane;
}

void updateLiquidRep(inout int bestScore[5], inout uint bestPx[5],
                     int px, int py, int centerX2, int centerY2)
{
    const uint packed = (uint(py) << 16u) | uint(px);
    const int scores[5] = {
        px + py,
        -(px + py),
        px - py,
        py - px,
        abs(2 * px - centerX2) + abs(2 * py - centerY2),
    };
    [unroll]
    for (int s = 0; s < 5; s++)
    {
        if (scores[s] < bestScore[s])
        {
            bestScore[s] = scores[s];
            bestPx[s] = packed;
        }
    }
}

[numthreads(8, 8, 1)]
void main(uint3 groupID : SV_GroupID, uint3 groupThreadID : SV_GroupThreadID, uint groupIndex : SV_GroupIndex)
{
    uint volW = 0;
    uint volH = 0;
    depthBoundsOut.GetDimensions(volW, volH);

    const int2 cell = int2(groupID.xy);
    if (cell.x >= (int)volW || cell.y >= (int)volH)
    {
        return;
    }

    const int2 renderSize = int2(globalUniform.renderWidth, globalUniform.renderHeight);
    const float nearPlane = shaftFroxelNear(globalUniform.volumeCameraNear);
    const float farPlane = shaftFroxelFar(globalUniform.volumeCameraNear, globalUniform.volumeCameraFar);
    if (renderSize.x <= 0 || renderSize.y <= 0 || volW == 0u || volH == 0u)
    {
        if (groupIndex == 0u)
        {
            depthBoundsOut[cell] = float2(farPlane, farPlane);
        }
        return;
    }

    const int px0 = (cell.x * renderSize.x) / (int)volW;
    const int px1 = min(renderSize.x, max(px0 + 1, ((cell.x + 1) * renderSize.x + (int)volW - 1) / (int)volW));
    const int py0 = (cell.y * renderSize.y) / (int)volH;
    const int py1 = min(renderSize.y, max(py0 + 1, ((cell.y + 1) * renderSize.y + (int)volH - 1) / (int)volH));
    const int centerX2 = px0 + px1 - 1;
    const int centerY2 = py0 + py1 - 1;

    uint occW = 0u;
    uint occH = 0u;
    occluderDepthTex.GetDimensions(occW, occH);
    const bool hasOcc = (occW == uint(renderSize.x) && occH == uint(renderSize.y));
    const bool checkLiquids = (push.flags & 1u) != 0u;

    float localMinOpaque = farPlane;
    float localMaxOpaque = 0.0;
    float localMinLiquid = farPlane;
    uint localFlags = 0u;
    int bestScore[5] = { 0x7FFFFFFF, 0x7FFFFFFF, 0x7FFFFFFF, 0x7FFFFFFF, 0x7FFFFFFF };
    uint bestPx[5] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };

    for (int py = py0 + (int)groupThreadID.y; py < py1; py += 8)
    {
        for (int px = px0 + (int)groupThreadID.x; px < px1; px += 8)
        {
            const int2 cbPix = getCheckerboardPix(int2(px, py));
            float d = abs(depthWorldTex.Load(int3(cbPix, 0)).x);
            if ((!(d > 0.0) || d > globalUniform.rayLength) && hasOcc)
            {
                const float occD = occluderDepthTex.Load(int3(px, py, 0));
                if (occD > 0.0 && occD < globalUniform.rayLength)
                {
                    d = occD;
                }
            }
            const bool isSky = !(d > 0.0) || d > globalUniform.rayLength;
            const float clampedD = isSky ? farPlane : clamp(d, nearPlane, farPlane);

            bool isTransparentLiquid = false;
            if (checkLiquids && !isSky)
            {
                const uint geomFlags = primaryToReflRefrTex.Load(int3(cbPix, 0)).x;
                isTransparentLiquid =
                    (geomFlags & (GEOM_INST_FLAG_MEDIA_TYPE_WATER | GEOM_INST_FLAG_MEDIA_TYPE_ACID)) != 0u;
            }

            if (isTransparentLiquid)
            {
                localFlags |= 2u;
                localMinLiquid = min(localMinLiquid, clampedD);
                updateLiquidRep(bestScore, bestPx, px, py, centerX2, centerY2);
            }
            else
            {
                localFlags |= 1u;
                localMinOpaque = min(localMinOpaque, clampedD);
                localMaxOpaque = max(localMaxOpaque, clampedD);
            }
        }
    }

    s_minOpaque[groupIndex] = localMinOpaque;
    s_maxOpaque[groupIndex] = localMaxOpaque;
    s_flags[groupIndex] = localFlags;
    s_minLiquid[groupIndex] = localMinLiquid;
    [unroll]
    for (int s = 0; s < 5; s++)
    {
        s_px[s][groupIndex] = bestPx[s];
        s_score[s][groupIndex] = bestScore[s];
    }
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 32u; stride > 0u; stride >>= 1u)
    {
        if (groupIndex < stride)
        {
            s_minOpaque[groupIndex] = min(s_minOpaque[groupIndex], s_minOpaque[groupIndex + stride]);
            s_maxOpaque[groupIndex] = max(s_maxOpaque[groupIndex], s_maxOpaque[groupIndex + stride]);
            s_flags[groupIndex] |= s_flags[groupIndex + stride];
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if ((s_flags[0] & 2u) == 0u)
    {
        if (groupIndex == 0u)
        {
            depthBoundsOut[cell] = float2(s_minOpaque[0], s_maxOpaque[0] > 0.0 ? s_maxOpaque[0] : farPlane);
        }
        return;
    }

    [unroll]
    for (uint stride2 = 32u; stride2 > 0u; stride2 >>= 1u)
    {
        if (groupIndex < stride2)
        {
            s_minLiquid[groupIndex] = min(s_minLiquid[groupIndex], s_minLiquid[groupIndex + stride2]);
            [unroll]
            for (int s = 0; s < 5; s++)
            {
                if (s_score[s][groupIndex + stride2] < s_score[s][groupIndex])
                {
                    s_score[s][groupIndex] = s_score[s][groupIndex + stride2];
                    s_px[s][groupIndex] = s_px[s][groupIndex + stride2];
                }
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (groupIndex < 5u)
    {
        const uint myPx = s_px[groupIndex][0];
        bool duplicate = (myPx == 0xFFFFFFFFu);
        for (uint prev = 0u; prev < groupIndex; prev++)
        {
            if (s_px[prev][0] == myPx)
            {
                duplicate = true;
            }
        }

        if (!duplicate)
        {
            const int2 repPix = int2(int(myPx & 0xFFFFu), int(myPx >> 16u));
            const float hitD = traceLiquidColumnSolidDist(repPix, renderSize, nearPlane, farPlane);
            s_tracedMin[groupIndex] = hitD;
            s_tracedMax[groupIndex] = hitD;
        }
        else
        {
            s_tracedMin[groupIndex] = farPlane;
            s_tracedMax[groupIndex] = 0.0;
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if (groupIndex == 0u)
    {
        float tracedMin = farPlane;
        float tracedMax = 0.0;
        [unroll]
        for (int i = 0; i < 5; i++)
        {
            tracedMin = min(tracedMin, s_tracedMin[i]);
            tracedMax = max(tracedMax, s_tracedMax[i]);
        }

        const float padMin = (tracedMin < farPlane) ? max(nearPlane, tracedMin - 0.15) : farPlane;
        const float padMax = (tracedMax > 0.0) ? min(farPlane, max(tracedMax * 1.05, tracedMax + 0.25)) : farPlane;
        const bool hasOpaque = (s_flags[0] & 1u) != 0u;
        float finalMin = hasOpaque ? min(s_minOpaque[0], padMin) : padMin;
        float finalMax = hasOpaque ? max(s_maxOpaque[0], padMax) : padMax;
        const bool cameraSubmerged =
            (globalUniform.cameraMediaType == MEDIA_TYPE_WATER ||
             globalUniform.cameraMediaType == MEDIA_TYPE_ACID);
        if (cameraSubmerged)
        {
            finalMin = min(finalMin, s_minLiquid[0]);
        }
        finalMin = min(finalMin, finalMax);
        depthBoundsOut[cell] = float2(finalMin, finalMax > 0.0 ? finalMax : farPlane);
    }
}
