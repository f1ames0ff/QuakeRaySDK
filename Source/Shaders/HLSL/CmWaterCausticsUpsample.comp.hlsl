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

#define DESC_SET_CAUSTICS_UPSAMPLE 0
#define DESC_SET_GLOBAL_UNIFORM    1

#include "ShaderCommonHLSLFunc.hlsli"
#include "WaterCaustics.hlsli"

[[vk::binding(0, DESC_SET_CAUSTICS_UPSAMPLE)]] ConstantBuffer<WaterCausticsParams_BT> causticsParams;
[[vk::binding(1, DESC_SET_CAUSTICS_UPSAMPLE)]] Texture2D<float4>                      g_halfWaterCaustics;
[[vk::binding(2, DESC_SET_CAUSTICS_UPSAMPLE)]] Texture2D<float4>                      g_causticsSurfacePosition;
[[vk::binding(3, DESC_SET_CAUSTICS_UPSAMPLE)]] Texture2D<uint4>                       g_causticsNormalGeometry;
[[vk::binding(4, DESC_SET_CAUSTICS_UPSAMPLE)]] Texture2D<uint4>                       g_causticsIsSky;
[[vk::binding(5, DESC_SET_CAUSTICS_UPSAMPLE), vk::image_format("rgba16f")]]
RWTexture2D<float4> g_outWaterCaustics;
[[vk::binding(6, DESC_SET_CAUSTICS_UPSAMPLE)]] Texture2D<uint> g_causticsTileMask;

groupshared uint s_tileActive;

void causticsAccumBilateralTap(const int hx,
                               const int hy,
                               const float spatialWeight,
                               const uint halfFieldOrigin,
                               const uint fieldStart,
                               const uint fieldEnd,
                               const uint fullH,
                               const float3 centerPos,
                               const float3 centerNormal,
                               const float invSigmaPlane,
                               inout float4 accumVal,
                               inout float accumW)
{
    if (spatialWeight <= 1e-6)
    {
        return;
    }

    const int2 tapFull = int2(
        int(min(fieldStart + uint(hx) * 2u, fieldEnd - 1u)),
        int(min(uint(hy) * 2u, fullH - 1u)));

    if (g_causticsIsSky.Load(int3(tapFull, 0)).r != 0u)
    {
        return;
    }

    const float3 tapPos = g_causticsSurfacePosition.Load(int3(tapFull, 0)).xyz;
    if (!all(isfinite(tapPos)) ||
        max(abs(tapPos.x), max(abs(tapPos.y), abs(tapPos.z))) >= (SURFACE_POSITION_INCORRECT - 1.0))
    {
        return;
    }

    const float3 tapNormal = safeNormalize(decodeNormal(g_causticsNormalGeometry.Load(int3(tapFull, 0)).r));
    const float nDot = saturate(dot(centerNormal, tapNormal));
    if (nDot <= 0.05)
    {
        return;
    }

    const float planeDist = abs(dot(centerNormal, tapPos - centerPos));
    const float geomW = exp(-planeDist * invSigmaPlane) * (nDot * nDot);
    const float w = spatialWeight * geomW;
    if (w <= 1e-6)
    {
        return;
    }

    const int2 halfCoord = int2(int(halfFieldOrigin) + hx, hy);
    const float4 val = g_halfWaterCaustics.Load(int3(halfCoord, 0));
    if (!all(isfinite(val)))
    {
        return;
    }

    accumVal += val * w;
    accumW += w;
}

[numthreads(8, 8, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID,
          uint3 groupID : SV_GroupID,
          uint groupIndex : SV_GroupIndex)
{
    const uint2 fullPix = dispatchThreadID.xy;
    const WaterCausticsParams_BT params = causticsParams;
    const uint fullW = params.countsAndSize.y;
    const uint fullH = params.countsAndSize.z;
    const uint halfH = params.halfAndSepSize.y;
    const uint halfSep = params.halfAndSepSize.z;
    const uint sep = params.halfAndSepSize.w;

    const bool activeConfig = (params.countsAndSize.x != 0u && params.axisXAndIntensity.w > 1e-4 &&
                               halfSep != 0u && halfH != 0u && fullW != 0u && fullH != 0u);

    if (groupIndex == 0u)
    {
        uint tileActive = 0u;
        const uint gx0 = groupID.x * 8u;
        const uint gy0 = groupID.y * 8u;
        if (activeConfig && gx0 < fullW && gy0 < fullH)
        {
            const uint gx1 = min(gx0 + 7u, fullW - 1u);
            const uint gy1 = min(gy0 + 7u, fullH - 1u);
            const int maxHy = int(halfH) - 1;
            const int tapStep = clamp(int(round(float(halfH) / 300.0)), 1, 3);
            const int radius = 2 * tapStep;
            const int tileMaxX = int((params.halfAndSepSize.x + 7u) >> 3u) - 1;
            const int tileMaxY = int((halfH + 7u) >> 3u) - 1;
            const int cy0 = clamp(int(round(float(gy0) * 0.5)), 0, maxHy);
            const int cy1 = clamp(int(round(float(gy1) * 0.5)), 0, maxHy);
            const int ty0 = clamp(max(0, cy0 - radius) >> 3, 0, tileMaxY);
            const int ty1 = clamp(min(maxHy, cy1 + radius) >> 3, 0, tileMaxY);

            if (gx0 < sep)
            {
                const uint evenHalfCount = (sep + 1u) / 2u;
                if (evenHalfCount > 0u)
                {
                    const int maxHx = int(min(evenHalfCount, halfSep)) - 1;
                    const int cx0 = clamp(int(round(float(gx0) * 0.5)), 0, maxHx);
                    const int cx1 = clamp(int(round(float(min(gx1, sep - 1u)) * 0.5)), 0, maxHx);
                    const int tx0 = clamp(max(0, cx0 - radius) >> 3, 0, tileMaxX);
                    const int tx1 = clamp(min(maxHx, cx1 + radius) >> 3, 0, tileMaxX);
                    for (int ty = ty0; ty <= ty1; ty++)
                    {
                        for (int tx = tx0; tx <= tx1; tx++)
                        {
                            tileActive |= g_causticsTileMask.Load(int3(tx, ty, 0));
                        }
                    }
                }
            }

            if (gx1 >= sep && fullW > sep)
            {
                const uint oddHalfCount = (fullW - sep + 1u) / 2u;
                if (oddHalfCount > 0u)
                {
                    const int maxHx = int(min(oddHalfCount, halfSep)) - 1;
                    const uint ox0 = max(gx0, sep) - sep;
                    const uint ox1 = gx1 - sep;
                    const int cx0 = clamp(int(round(float(ox0) * 0.5)), 0, maxHx);
                    const int cx1 = clamp(int(round(float(ox1) * 0.5)), 0, maxHx);
                    const int tx0 = clamp((int(halfSep) + max(0, cx0 - radius)) >> 3, 0, tileMaxX);
                    const int tx1 = clamp((int(halfSep) + min(maxHx, cx1 + radius)) >> 3, 0, tileMaxX);
                    for (int ty = ty0; ty <= ty1; ty++)
                    {
                        for (int tx = tx0; tx <= tx1; tx++)
                        {
                            tileActive |= g_causticsTileMask.Load(int3(tx, ty, 0));
                        }
                    }
                }
            }
        }
        s_tileActive = tileActive;
    }
    GroupMemoryBarrierWithGroupSync();

    if (fullPix.x >= fullW || fullPix.y >= fullH)
    {
        return;
    }

    const int2 ipos = int2(fullPix);
    if (!activeConfig || s_tileActive == 0u || g_causticsIsSky.Load(int3(ipos, 0)).r != 0u)
    {
        g_outWaterCaustics[ipos] = (float4)0.0;
        return;
    }

    const bool isOddField = (fullPix.x >= sep);
    const uint fieldStart = isOddField ? sep : 0u;
    const uint fieldEnd = isOddField ? fullW : sep;
    const uint fieldHalfCount = (fieldEnd > fieldStart) ? ((fieldEnd - fieldStart + 1u) / 2u) : 0u;
    if (fieldHalfCount == 0u)
    {
        g_outWaterCaustics[ipos] = (float4)0.0;
        return;
    }

    const uint fieldFx = fullPix.x - fieldStart;
    const uint halfFieldOrigin = isOddField ? halfSep : 0u;
    const int maxHx = int(min(fieldHalfCount, halfSep)) - 1;
    const int maxHy = int(halfH) - 1;

    const float u = float(fieldFx) * 0.5;
    const float v = float(fullPix.y) * 0.5;
    const int cx = clamp(int(round(u)), 0, maxHx);
    const int cy = clamp(int(round(v)), 0, maxHy);
    const int tapStep = clamp(int(round(float(halfH) / 300.0)), 1, 3);

    const float3 centerPos = g_causticsSurfacePosition.Load(int3(ipos, 0)).xyz;
    if (!all(isfinite(centerPos)) ||
        max(abs(centerPos.x), max(abs(centerPos.y), abs(centerPos.z))) >= (SURFACE_POSITION_INCORRECT - 1.0))
    {
        g_outWaterCaustics[ipos] = (float4)0.0;
        return;
    }

    const float3 centerNormal = safeNormalize(decodeNormal(g_causticsNormalGeometry.Load(int3(ipos, 0)).r));
    const float unitScale = max(params.tuning.w, 1e-3);
    const float eyeDist = length(centerPos - globalUniform.cameraPosition.xyz);
    const float sigmaPlane = max(0.08 * unitScale, 0.032 * eyeDist);
    const float invSigmaPlane = 1.0 / max(sigmaPlane, 1e-4);
    const float invStep = 1.0 / float(tapStep);

    float4 accumVal = (float4)0.0;
    float accumW = 0.0;

    [unroll]
    for (int dy = -2; dy <= 2; dy++)
    {
        const int thy = cy + dy * tapStep;
        if (thy < 0 || thy > maxHy)
        {
            continue;
        }
        [unroll]
        for (int dx = -2; dx <= 2; dx++)
        {
            const int thx = cx + dx * tapStep;
            if (thx < 0 || thx > maxHx)
            {
                continue;
            }
            const float2 normDiff = float2(float(thx) - u, float(thy) - v) * invStep;
            const float spatialW = exp(-0.62 * dot(normDiff, normDiff));
            causticsAccumBilateralTap(thx, thy, spatialW, halfFieldOrigin, fieldStart, fieldEnd, fullH,
                                      centerPos, centerNormal, invSigmaPlane, accumVal, accumW);
        }
    }

    if (accumW <= 1e-6)
    {
        g_outWaterCaustics[ipos] = (float4)0.0;
        return;
    }

    const float4 resolved = accumVal / accumW;
    g_outWaterCaustics[ipos] = float4(
        max(resolved.rgb, (float3)0.0),
        clamp(resolved.a, -0.45, 2.0));
}
