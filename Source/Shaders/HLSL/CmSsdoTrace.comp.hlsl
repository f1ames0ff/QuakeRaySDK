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
// Full-resolution micro-scale Screen-Space Directional Occlusion (SSDO) trace:
// 6 azimuths x 4 adaptive radial steps in regular pixel coordinates with
// Relief POM surface reconstruction, thickness rejection, and bent normals.
// Strictly bypasses sky, split/transmissive water/glass, and emissive pixels.

#define DESC_SET_SSDO_TRACE 0
#define DESC_SET_GLOBAL_UNIFORM 1
#include "ShaderCommonHLSLFunc.hlsli"

[[vk::binding(0, DESC_SET_SSDO_TRACE)]] Texture2D<uint4>  g_ssdoNormal;
[[vk::binding(1, DESC_SET_SSDO_TRACE)]] Texture2D<float4> g_ssdoSurfacePosition;
[[vk::binding(2, DESC_SET_SSDO_TRACE)]] Texture2D<float4> g_ssdoThroughput;
[[vk::binding(3, DESC_SET_SSDO_TRACE)]] Texture2D<float4> g_ssdoViewDepth;
[[vk::binding(4, DESC_SET_SSDO_TRACE)]] Texture2D<float4> g_ssdoMotion;
[[vk::binding(5, DESC_SET_SSDO_TRACE)]] Texture2D<uint4>  g_ssdoIsSky;
[[vk::binding(6, DESC_SET_SSDO_TRACE)]] Texture2D<uint4>  g_ssdoScreenEmisRT;

[[vk::binding(16, DESC_SET_SSDO_TRACE), vk::image_format("rgba16f")]] RWTexture2D<float4> g_outSsdoRaw;

float ssdoIgnNoise(const int2 pix, const uint frameId)
{
    const float ign = frac(52.9829189 * frac(dot(float2(pix), float2(0.06711056, 0.00583715))));
    return frac(ign + float(frameId & 63u) * 0.7548776662);
}

[numthreads(8, 8, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const int width = int(globalUniform.renderWidth);
    const int height = int(globalUniform.renderHeight);
    const int activeField = int(globalUniform.frameId & 1u);
    const int traceX = int(dispatchThreadID.x);
    const int y = int(dispatchThreadID.y);
    const int regX = traceX * 2 + ((activeField + y) & 1);
    const int2 regPix = int2(regX, y);
    if (regPix.x >= width || regPix.y >= height)
    {
        return;
    }
    const int2 outPix = int2(traceX, y);

    const int2 cbPix = getCheckerboardPix(regPix);
    const float3 surfNorm = decodeNormal(g_ssdoNormal.Load(int3(cbPix, 0)).r);
    const float depthCurr = g_ssdoViewDepth.Load(int3(cbPix, 0)).r;
    const bool invalidOrReflRefr =
        (g_ssdoIsSky.Load(int3(cbPix, 0)).r != 0u) ||
        !(depthCurr > 0.0 && depthCurr <= globalUniform.rayLength) ||
        (g_ssdoThroughput.Load(int3(cbPix, 0)).a > 0.5);
    const bool isEmissive = getLuminance(decodeE5B9G9R9(g_ssdoScreenEmisRT.Load(int3(regPix, 0)).r)) > 0.05;

    if (globalUniform.ssdoParams.x <= 0.5 || invalidOrReflRefr || isEmissive)
    {
        g_outSsdoRaw[outPix] = float4(surfNorm, 1.0);
        return;
    }

    const float4 surfPosEnc = g_ssdoSurfacePosition.Load(int3(cbPix, 0));
    const bool centerIsFp = (asuint(surfPosEnc.w) & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u;

    const float4 ip0 = getColumn(globalUniform.invProjection, 0);
    const float4 ip1 = getColumn(globalUniform.invProjection, 1);
    const float4 ip2 = getColumn(globalUniform.invProjection, 2);
    const float4 ip3 = getColumn(globalUniform.invProjection, 3);
    const float2 invRes = float2(1.0 / float(width), 1.0 / float(height));
    const float2 ndcOrigin = ((float2(0.5, 0.5) + float2(globalUniform.jitterX, globalUniform.jitterY)) * invRes) * 2.0 - 1.0;
    const float4 t0 = ip0 * ndcOrigin.x + ip1 * ndcOrigin.y + ip2 + ip3;
    const float4 tDx = ip0 * (2.0 * invRes.x);
    const float4 tDy = ip1 * (2.0 * invRes.y);
    const float invW = (abs(t0.w) < 0.001) ? 1.0 : (1.0 / t0.w);
    const float3 rayBaseV = t0.xyz * invW;
    const float3 rayStepXV = tDx.xyz * invW;
    const float3 rayStepYV = tDy.xyz * invW;

    const float3 surfPosV = safeNormalize(rayBaseV + float(regPix.x) * rayStepXV + float(regPix.y) * rayStepYV) * depthCurr;
    const float3 surfNormV = safeNormalize(mul(globalUniform.view, float4(surfNorm, 0.0)).xyz);
    const float worldRadius = max(globalUniform.ssdoParams.z, 0.05);

    const float4 clipCenter = mul(globalUniform.projection, float4(surfPosV, 1.0));
    const float4 clipOffset = clipCenter + getColumn(globalUniform.projection, 0) * worldRadius;
    float radiusPx = 18.0;
    if (abs(clipCenter.w) > 1e-4 && abs(clipOffset.w) > 1e-4)
    {
        const float2 uvDelta = (clipOffset.xy / clipOffset.w - clipCenter.xy / clipCenter.w) * 0.5;
        radiusPx = clamp(length(uvDelta * float2(float(width), float(height))), 4.0, 32.0);
    }

    const float jitterPhi = ssdoIgnNoise(regPix, globalUniform.frameId);
    const float jitterRad = frac(jitterPhi * 1.61803399 + 0.5);

    const float baseAngle = jitterPhi * (2.0 * M_PI);
    float s0, c0;
    sincos(baseAngle, s0, c0);
    const float2 dirs[4] = {
        float2(c0, s0),
        float2(-s0, c0),
        float2(-c0, -s0),
        float2(s0, -c0)
    };
    const float horizonBias = 0.04;

    float occSum = 0.0;
    float3 bentAccumV = (float3)0.0;

    [unroll]
    for (int a = 0; a < 4; a++)
    {
        const float2 dir2D = dirs[a];
        float maxOcc = 0.0;
        float3 blockDirTangentV = (float3)0.0;

        [unroll]
        for (int s = 0; s < 3; s++)
        {
            const float t = (float(s) + jitterRad) / 3.0;
            const float stepPx = max(1.0, radiusPx * (0.15 * t + 0.85 * t * t));
            int2 tapReg = regPix + int2(round(dir2D * stepPx));
            if (tapReg.x < 0 || tapReg.y < 0 || tapReg.x >= width || tapReg.y >= height)
            {
                continue;
            }
            if (isRegularPixOdd(tapReg) != activeField)
            {
                const int nudge = (dir2D.x >= 0.0) ? 1 : -1;
                const int altX = tapReg.x + nudge;
                tapReg.x = (altX >= 0 && altX < width) ? altX : (tapReg.x - nudge);
            }
            if (tapReg.x < 0 || tapReg.x >= width || all(tapReg == regPix))
            {
                continue;
            }

            const int2 tapCb = getCheckerboardPix(tapReg);
            const float tapDepth = g_ssdoViewDepth.Load(int3(tapCb, 0)).r;
            if (!(tapDepth > 0.0 && tapDepth <= globalUniform.rayLength))
            {
                continue;
            }

            const float depthDelta = depthCurr - tapDepth;
            if (abs(depthDelta) > worldRadius * 1.15)
            {
                continue;
            }

            if (centerIsFp || tapDepth < 1.5)
            {
                const float4 tapPosEnc = g_ssdoSurfacePosition.Load(int3(tapCb, 0));
                const bool tapIsFp = (asuint(tapPosEnc.w) & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u;
                if (tapIsFp != centerIsFp)
                {
                    continue;
                }
            }

            const float3 tapPosV = safeNormalize(rayBaseV + float(tapReg.x) * rayStepXV + float(tapReg.y) * rayStepYV) * tapDepth;
            const float3 deltaV = tapPosV - surfPosV;
            const float dist2 = dot(deltaV, deltaV);
            const float dist = sqrt(max(dist2, 1e-8));
            if (dist <= 0.0015 || dist >= worldRadius)
            {
                continue;
            }

            const float3 deltaDirV = deltaV / dist;
            const float sinH = dot(deltaDirV, surfNormV) - horizonBias;
            if (sinH <= 0.0)
            {
                continue;
            }

            const float thicknessFade = saturate(1.25 - max(depthDelta, 0.0) / worldRadius);
            const float falloff = saturate(1.0 - square(dist / worldRadius));
            const float occ = saturate(sinH) * falloff * thicknessFade;
            if (occ > maxOcc)
            {
                maxOcc = occ;
                const float3 tangV = deltaDirV - surfNormV * dot(deltaDirV, surfNormV);
                const float tLen2 = dot(tangV, tangV);
                blockDirTangentV = (tLen2 > 1e-8) ? (tangV * rsqrt(tLen2)) : (float3)0.0;
                if (maxOcc >= 0.99)
                {
                    break;
                }
            }
        }

        occSum += maxOcc;
        bentAccumV += surfNormV - blockDirTangentV * (maxOcc * 0.60);
    }

    const float vis = saturate(1.0 - (occSum / 4.0));
    const float3 bentAccum = mul(globalUniform.invView, float4(bentAccumV, 0.0)).xyz;
    float3 bentNormal = safeNormalize(bentAccum);
    if (dot(bentNormal, surfNorm) <= 0.0)
    {
        bentNormal = surfNorm;
    }

    g_outSsdoRaw[outPix] = float4(bentNormal, vis);
}
