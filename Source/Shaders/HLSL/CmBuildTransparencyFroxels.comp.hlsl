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
// Transparency froxel light-scattering fill. One thread owns one SH4 probe: initializes from the
// world Light Volume SH (or sky fallback), accumulates top local grid lights across all light
// types, and blends with temporal EMA. Visibility is not traced in this approximation.

#define DESC_SET_GLOBAL_UNIFORM 2
#define DESC_SET_LIGHT_SOURCES 6

#include "ShaderCommonHLSL.hlsli"
#include "ShaderCommonHLSLFunc.hlsli"
#include "Q2LightGrid.hlsli"
#include "LightVolumeGpu.hlsli"
#include "TransparencyFroxels.hlsli"

#define Q2_FROXEL_BOX_ORIGIN q2TransparencyFroxelBoxOrigin()
#define Q2_FROXEL_BOX_SIZE q2TransparencyFroxelBoxSize()
#define Q2_FROXEL_MAX_LIGHTS 8u
#define Q2_FROXEL_PI 3.14159265358979323846

bool q2FinishFroxelLight(inout float3 outRadiance)
{
    outRadiance = min(outRadiance, (float3)16.0);
    return max(outRadiance.r, max(outRadiance.g, outRadiance.b)) > 1e-6;
}

bool q2EvaluateFroxelLight(const ShLightEncoded encoded, const float3 froxelPos,
                           out float3 outDir, out float3 outRadiance)
{
    outDir = float3(0.0, 0.0, 1.0);
    outRadiance = (float3)0.0;

    if (encoded.lightType == uint(LIGHT_TYPE_SPHERE) || encoded.lightType == uint(LIGHT_TYPE_SPOT))
    {
        const float3 delta = encoded.data_0.xyz - froxelPos;
        const float dist2 = dot(delta, delta);
        const float dist = sqrt(max(dist2, 1e-6));
        const float radius = max(encoded.data_0.w, 0.05);
        float atten = (radius * radius) / (dist2 + radius * radius + 6.25e-4);
        outDir = delta / dist;

        if (encoded.lightType == uint(LIGHT_TYPE_SPOT))
        {
            const float cosOuter = encoded.data_2.y;
            const float cosInner = max(encoded.data_2.x, cosOuter + 1e-4);
            const float dirLenSq = dot(encoded.data_1.xyz, encoded.data_1.xyz);
            const float3 spotDir = dirLenSq > 1e-8 ? (encoded.data_1.xyz * rsqrt(dirLenSq)) : float3(0.0, 0.0, 1.0);
            const float t = smoothstep(cosOuter, cosInner, dot(spotDir, -outDir));
            atten *= (t * t);
        }

        outRadiance = encoded.color * (atten * 1.5);
        return q2FinishFroxelLight(outRadiance);
    }

    if (encoded.lightType == uint(LIGHT_TYPE_TRIANGLE))
    {
        const float3 center = (encoded.data_0.xyz + encoded.data_1.xyz + encoded.data_2.xyz) * (1.0 / 3.0);
        const float3 nRaw = float3(encoded.data_0.w, encoded.data_1.w, encoded.data_2.w);
        const float nLen = length(nRaw);
        const float area = max(nLen * 0.5, 1e-4);
        const float3 normal = nLen > 1e-6 ? (nRaw / nLen) : float3(0.0, 0.0, 1.0);
        const float3 delta = center - froxelPos;
        const float dist2 = dot(delta, delta);
        const float dist = sqrt(max(dist2, 1e-6));
        outDir = delta / dist;

        const float cosNL = abs(dot(normal, -outDir));
        const float solidAngle = clamp(area * cosNL / (dist2 + max(area * 0.159155, 6.25e-4)), 0.0, 2.0 * Q2_FROXEL_PI);
        outRadiance = encoded.color * solidAngle;
        return q2FinishFroxelLight(outRadiance);
    }

    if (encoded.lightType == uint(LIGHT_TYPE_TEXTURED_AREA))
    {
        const int numVerts = clamp(int(encoded.data_2.w), 1, 8);
        const float2 uvs[8] =
        {
            encoded.data_3.xy, encoded.data_3.zw,
            encoded.data_4.xy, encoded.data_4.zw,
            encoded.data_5.xy, encoded.data_5.zw,
            encoded.data_6.xy, encoded.data_6.zw,
        };
        float2 uvCenter = float2(0.0, 0.0);
        for (int v = 0; v < numVerts; v++)
        {
            uvCenter += uvs[v];
        }
        uvCenter /= float(numVerts);

        const float3 center = encoded.data_2.xyz + encoded.data_0.xyz * uvCenter.x + encoded.data_1.xyz * uvCenter.y;
        const float3 nRaw = encoded.data_7.xyz;
        const float nLenSq = dot(nRaw, nRaw);
        const float3 normal = nLenSq > 1e-8 ? (nRaw * rsqrt(nLenSq)) : float3(0.0, 0.0, 1.0);
        const float area = max(encoded.data_7.w, 1e-4);
        const float meanEmiss = max(encoded.data_1.w, 0.05);
        const float3 delta = center - froxelPos;
        const float dist2 = dot(delta, delta);
        const float dist = sqrt(max(dist2, 1e-6));
        outDir = delta / dist;

        float cosNL = max(dot(normal, -outDir), 0.0);
        if (encoded.coneCosOuter > 0.0)
        {
            const float t = smoothstep(encoded.coneCosOuter, max(encoded.coneCosInner, encoded.coneCosOuter + 1e-4), cosNL);
            cosNL *= (t * t);
        }

        const float solidAngle = clamp(area * meanEmiss * cosNL / (dist2 + max(area * 0.159155, 6.25e-4)),
                                       0.0, 2.0 * Q2_FROXEL_PI);
        outRadiance = encoded.color * solidAngle;
        return q2FinishFroxelLight(outRadiance);
    }

    if (encoded.lightType == uint(LIGHT_TYPE_DTAL_GROUP))
    {
        const float reach = encoded.data_0.z;
        const float meanEmiss = max(encoded.data_1.x, 0.05);
        const float area = max(encoded.data_1.y, 1e-4);
        const float3 center = encoded.data_2.xyz;
        const float3 delta = center - froxelPos;
        const float dist2 = dot(delta, delta);
        const float dist = sqrt(max(dist2, 1e-6));
        if (reach > 0.0 && dist > reach)
        {
            return false;
        }

        outDir = delta / dist;
        const float3 nRaw = encoded.data_7.xyz;
        const float nLenSq = dot(nRaw, nRaw);
        const float3 normal = nLenSq > 1e-8 ? (nRaw * rsqrt(nLenSq)) : float3(0.0, 0.0, 1.0);
        float cosNL = max(dot(normal, -outDir), 0.0);
        if (encoded.coneCosOuter > 0.0)
        {
            const float t = smoothstep(encoded.coneCosOuter, max(encoded.coneCosInner, encoded.coneCosOuter + 1e-4), cosNL);
            cosNL *= (t * t);
        }

        const float solidAngle = clamp(area * meanEmiss * cosNL / (dist2 + max(area * 0.159155, 6.25e-4)),
                                       0.0, 2.0 * Q2_FROXEL_PI);
        outRadiance = encoded.color * solidAngle;
        return q2FinishFroxelLight(outRadiance);
    }

    return false;
}

[numthreads(64, 1, 1)]
void main(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint probeIndex = dispatchThreadId.x;

    if (globalUniform.transparencyFroxelParams.x == 0u || probeIndex >= q2TransparencyFroxelCount())
    {
        return;
    }

    const uint3 dimU = q2TransparencyFroxelDim();
    const uint x = probeIndex % dimU.x;
    const uint y = (probeIndex / dimU.x) % dimU.y;
    const uint z = probeIndex / (dimU.x * dimU.y);
    const float3 dim = float3(dimU);
    const float3 cell = Q2_FROXEL_BOX_SIZE / dim;
    const float3 position = Q2_FROXEL_BOX_ORIGIN + (float3(x, y, z) + 0.5) * cell;

    float sh[4][3];
    const bool hasVolume = q2InterpolateLightVolumeSh(position, sh);

    if (!hasVolume)
    {
        for (uint band = 0u; band < 4u; band++)
        {
            for (uint channel = 0u; channel < 3u; channel++)
            {
                sh[band][channel] = 0.0;
            }
        }

        const float3 skyFallback = globalUniform.skyColorDefault.xyz * max(globalUniform.skyColorMultiplier, 0.0) * 0.15;
        sh[0][0] = 3.5449077 * skyFallback.x;
        sh[0][1] = 3.5449077 * skyFallback.y;
        sh[0][2] = 3.5449077 * skyFallback.z;
    }

    const int gridCell = q2GetLightGridCell(position);
    const uint count = min(q2GetLightGridCount(gridCell), Q2_FROXEL_MAX_LIGHTS);
    const uint regStart = uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET);
    const uint regEnd = regStart + globalUniform.lightCount;

    for (uint i = 0u; i < count; i++)
    {
        const uint lightIndex = q2GetLightGridLight(gridCell, i);
        if (lightIndex < regStart || lightIndex >= regEnd)
        {
            continue;
        }

        float3 lightDir;
        float3 lightRad;
        if (q2EvaluateFroxelLight(lightSources[lightIndex], position, lightDir, lightRad))
        {
            q2TransparencyFroxelAccumulate(lightDir, lightRad, sh);
        }
    }

    const ShTransparencyFroxel prev = transparencyFroxels[probeIndex];
    const float prevSum = prev.sh[0][0] + prev.sh[0][1] + prev.sh[0][2];
    const float prevMag = abs(prev.sh[0][0]) + abs(prev.sh[0][1]) + abs(prev.sh[0][2]);
    const float emaAlpha = (globalUniform.frameId == 0u || globalUniform.restirParams.z != 0u ||
                            !isfinite(prevSum) || !(prevMag > 1e-6))
        ? 1.0
        : 0.25;

    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            const float prevVal = isfinite(prev.sh[band][channel]) ? prev.sh[band][channel] : sh[band][channel];
            transparencyFroxels[probeIndex].sh[band][channel] = lerp(prevVal, sh[band][channel], emaAlpha);
        }
    }
}
