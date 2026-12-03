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
    const int2 regPix = int2(dispatchThreadID.xy);
    if (regPix.x >= width || regPix.y >= height)
    {
        return;
    }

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
        g_outSsdoRaw[regPix] = float4(surfNorm, 1.0);
        return;
    }

    const float3 camPos = globalUniform.cameraPosition.xyz;
    const float4 surfPosEnc = g_ssdoSurfacePosition.Load(int3(cbPix, 0));
    const float3 rawSurfPos = surfPosEnc.xyz;
    const bool centerIsFp = (asuint(surfPosEnc.w) & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u;
    const float centerPomDist = max(g_ssdoMotion.Load(int3(cbPix, 0)).w, 0.0);
    const float3 surfPos = rawSurfPos - safeNormalize(camPos - rawSurfPos) * centerPomDist;
    const float worldRadius = max(globalUniform.ssdoParams.z, 0.05);

    // Project worldRadius in view space without subscripting matrix elements.
    const float4 viewPos = mul(globalUniform.view, float4(surfPos, 1.0));
    const float4 clipCenter = mul(globalUniform.projection, viewPos);
    const float4 clipOffset = mul(globalUniform.projection, float4(viewPos.x + worldRadius, viewPos.y, viewPos.z, 1.0));
    float radiusPx = 18.0;
    if (abs(clipCenter.w) > 1e-4 && abs(clipOffset.w) > 1e-4)
    {
        const float2 uvDelta = (clipOffset.xy / clipOffset.w - clipCenter.xy / clipCenter.w) * 0.5;
        radiusPx = clamp(length(uvDelta * float2(float(width), float(height))), 4.0, 56.0);
    }

    const float jitterPhi = ssdoIgnNoise(regPix, globalUniform.frameId);
    const float jitterRad = frac(jitterPhi * 1.61803399 + 0.5);

    const float baseAngle = jitterPhi * (2.0 * M_PI);
    const float stepAngle = (2.0 * M_PI) / 6.0;
    const float horizonBias = 0.04;

    float occSum = 0.0;
    float3 bentAccum = (float3)0.0;

    [unroll]
    for (int a = 0; a < 6; a++)
    {
        const float phi = baseAngle + float(a) * stepAngle;
        const float2 dir2D = float2(cos(phi), sin(phi));
        float maxOcc = 0.0;
        float3 blockDirTangent = (float3)0.0;

        [unroll]
        for (int s = 0; s < 4; s++)
        {
            const float rNorm = square((float(s) + 0.30 + 0.65 * jitterRad) / 4.0);
            const float stepPx = max(rNorm * radiusPx, (s == 0) ? 1.35 : 1.0);
            const int2 tapReg = regPix + int2(round(dir2D * stepPx));
            if (tapReg.x < 0 || tapReg.y < 0 || tapReg.x >= width || tapReg.y >= height ||
                all(tapReg == regPix))
            {
                continue;
            }

            const int2 tapCb = getCheckerboardPix(tapReg);
            const float tapDepth = g_ssdoViewDepth.Load(int3(tapCb, 0)).r;
            if (!(tapDepth > 0.0 && tapDepth <= globalUniform.rayLength) ||
                g_ssdoIsSky.Load(int3(tapCb, 0)).r != 0u ||
                g_ssdoThroughput.Load(int3(tapCb, 0)).a > 0.5)
            {
                continue;
            }

            const float4 tapPosEnc = g_ssdoSurfacePosition.Load(int3(tapCb, 0));
            const bool tapIsFp = (asuint(tapPosEnc.w) & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u;
            if (tapIsFp != centerIsFp)
            {
                continue;
            }
            const float3 rawTapPos = tapPosEnc.xyz;
            const float tapPomDist = max(g_ssdoMotion.Load(int3(tapCb, 0)).w, 0.0);
            const float3 tapPos = rawTapPos - safeNormalize(camPos - rawTapPos) * tapPomDist;
            const float3 delta = tapPos - surfPos;
            const float dist2 = dot(delta, delta);
            const float dist = sqrt(max(dist2, 1e-8));
            if (dist <= 0.0015 || dist >= worldRadius)
            {
                continue;
            }

            const float depthDelta = depthCurr - tapDepth;
            if (depthDelta > worldRadius * 1.15)
            {
                continue;
            }

            const float3 deltaDir = delta / dist;
            const float sinH = dot(deltaDir, surfNorm) - horizonBias;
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
                const float3 tang = deltaDir - surfNorm * dot(deltaDir, surfNorm);
                const float tLen = length(tang);
                blockDirTangent = (tLen > 1e-4) ? (tang / tLen) : (float3)0.0;
            }
        }

        occSum += maxOcc;
        bentAccum += surfNorm - blockDirTangent * (maxOcc * 0.60);
    }

    const float vis = saturate(1.0 - (occSum / 6.0));
    float3 bentNormal = safeNormalize(bentAccum);
    if (dot(bentNormal, surfNorm) <= 0.0)
    {
        bentNormal = surfNorm;
    }

    g_outSsdoRaw[regPix] = float4(bentNormal, vis);
}
