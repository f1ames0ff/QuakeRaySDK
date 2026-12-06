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

#define DESC_SET_GLOBAL_UNIFORM 1
#define DESC_SET_LIGHT_SOURCES  2

#include "ShaderCommonHLSLFunc.hlsli"
#include "Q2Asvgf.hlsli"
#include "LiquidOptics.hlsli"

[[vk::binding(0, 0)]] Texture2D<float4> fluidFieldTex;
[[vk::binding(1, 0)]] Texture2D<float4> fluidGeomTex;
[[vk::binding(2, 0)]] Texture2D<float4> pingLfShTex;
[[vk::binding(3, 0)]] Texture2D<float4> pingLfCocgTex;
[[vk::binding(4, 0)]] Texture2D<uint>   pongHfTex;
[[vk::binding(5, 0)]] Texture2D<float4> depthWorldTex;
[[vk::binding(6, 0)]] Texture2D<float4> preFinalTex;
[[vk::binding(7, 0)]] Texture2D<float4> fluidOpticsTex;
[[vk::binding(8, 0)]] Texture2D<float4> fluidLightTex;

static const float kFluidThreshold = 0.26;
static const float kFluidEdgeSoft  = 0.08;

struct RsGpuFluidResolveOutput
{
    [[vk::location(0)]] float4 outColor          : SV_Target0;
    [[vk::location(1)]] float4 outScreenEmission : SV_Target1;
};

float evalLiquidHeight(float density)
{
    return smoothstep(0.0, 1.0, saturate((density - (kFluidThreshold - kFluidEdgeSoft)) / 0.42));
}

float sampleNeighborHeight(int2 pix, int2 maxPix, float refDepth)
{
    const int2 clampedPix = clamp(pix, (int2)0, maxPix);
    const float d = fluidFieldTex.Load(int3(clampedPix, 0)).w;
    if (d <= 1e-4)
    {
        return 0.0;
    }
    const float gDepth = fluidGeomTex.Load(int3(clampedPix, 0)).w / d;
    if (abs(gDepth - refDepth) > max(0.18, refDepth * 0.10))
    {
        return 0.0;
    }
    return evalLiquidHeight(d);
}

float evalWetGgx(float3 N, float3 V, float3 L, float roughness)
{
    const float NdotL = saturate(dot(N, L));
    const float NdotV = max(dot(N, V), 1e-3);
    if (NdotL <= 1e-4)
    {
        return 0.0;
    }

    const float3 H = safeNormalize(V + L);
    const float NdotH = saturate(dot(N, H));
    const float a = max(roughness * roughness, 0.0005);
    const float a2 = a * a;

    const float denom = NdotH * NdotH * (a2 - 1.0) + 1.0;
    const float ndf = a2 / (M_PI * max(denom * denom, 1e-6));

    const float k = (roughness + 1.0) * (roughness + 1.0) * 0.125;
    const float gV = NdotV / (NdotV * (1.0 - k) + k);
    const float gL = NdotL / (NdotL * (1.0 - k) + k);

    const float brdf = (ndf * gV * gL) / max(4.0 * NdotV * NdotL, 1e-3);
    return min(brdf * NdotL, 120.0);
}

bool projectWorldToScreen(float3 worldPos, int2 renderMax, out float2 outUv, out int2 outPix)
{
    const float4 clipPos = mul(globalUniform.projection, mul(globalUniform.view, float4(worldPos, 1.0)));
    if (clipPos.w <= 1e-4)
    {
        outUv = (float2)0.0;
        outPix = (int2)0;
        return false;
    }

    outUv = (clipPos.xy / clipPos.w) * 0.5 + 0.5;
    if (any(outUv < 0.0) || any(outUv >= 1.0))
    {
        outPix = (int2)0;
        return false;
    }

    outPix = clamp(int2(outUv * float2(globalUniform.renderWidth, globalUniform.renderHeight)), (int2)0, renderMax);
    return true;
}

float3 traceLiquidSsr(float3 worldPos, float3 N, float3 V, float3 camPos, float3 camForward,
                      int2 renderMax, const Q2SH lf)
{
    const float3 R = reflect(-V, N);
    float3 reflRgb = q2SHToIrradiance(lf, R) * 0.14;

    if (dot(R, camForward) < -0.55)
    {
        return reflRgb;
    }

    const float3 origin = worldPos + N * 0.025;
    float tPrev = 0.0;
    float2 hitUv = (float2)0.0;
    int2 hitPix = (int2)0;
    bool hitFound = false;

    for (int i = 0; i < 14; i++)
    {
        const float tCur = 0.08 * pow(1.42, float(i));
        const float3 probe = origin + R * tCur;

        float2 probeUv;
        int2 probePix;
        if (!projectWorldToScreen(probe, renderMax, probeUv, probePix))
        {
            break;
        }

        const float probeDist = length(probe - camPos);
        const float sceneDist = abs(depthWorldTex.Load(int3(getCheckerboardPix(probePix), 0)).r);
        const float delta = probeDist - sceneDist;
        const float maxThick = max(0.14, (tCur - tPrev) * 1.40 + 0.03 * probeDist);

        if (delta > 0.015 && delta < maxThick)
        {
            float lo = tPrev;
            float hi = tCur;
            hitUv = probeUv;
            hitPix = probePix;
            for (int b = 0; b < 3; b++)
            {
                const float mid = 0.5 * (lo + hi);
                const float3 midPos = origin + R * mid;
                float2 midUv;
                int2 midPix;
                if (!projectWorldToScreen(midPos, renderMax, midUv, midPix))
                {
                    break;
                }
                const float midScene = abs(depthWorldTex.Load(int3(getCheckerboardPix(midPix), 0)).r);
                if (length(midPos - camPos) > midScene)
                {
                    hi = mid;
                    hitUv = midUv;
                    hitPix = midPix;
                }
                else
                {
                    lo = mid;
                }
            }
            hitFound = true;
            break;
        }

        if (i == 13 && sceneDist > globalUniform.rayLength)
        {
            hitUv = probeUv;
            hitPix = probePix;
            hitFound = true;
        }

        tPrev = tCur;
    }

    if (hitFound)
    {
        const float edge = min(min(hitUv.x, 1.0 - hitUv.x), min(hitUv.y, 1.0 - hitUv.y));
        const float fade = smoothstep(0.0, 0.08, edge);
        const float3 ssrSample = max(preFinalTex.Load(int3(hitPix, 0)).rgb, (float3)0.0);
        reflRgb = lerp(reflRgb, ssrSample, fade);
    }

    return reflRgb;
}

RsGpuFluidResolveOutput main(float4 fragCoord : SV_Position)
{
    const int2 pix = int2(fragCoord.xy);
    const float4 field = fluidFieldTex.Load(int3(pix, 0));
    const float D = field.w;
    if (D <= kFluidThreshold - kFluidEdgeSoft)
    {
        discard;
    }

    const float4 geom = fluidGeomTex.Load(int3(pix, 0));
    const float invD = 1.0 / max(D, 1e-4);
    const float3 rawColor = field.rgb * invD;
    const float3 baseN = safeNormalize(geom.xyz * invD);
    const float refDepth = geom.w * invD;

    const int2 renderMax = max(int2(globalUniform.renderWidth, globalUniform.renderHeight) - 1, (int2)0);
    const float hL1 = sampleNeighborHeight(pix + int2(-1, 0), renderMax, refDepth);
    const float hR1 = sampleNeighborHeight(pix + int2( 1, 0), renderMax, refDepth);
    const float hU1 = sampleNeighborHeight(pix + int2( 0,-1), renderMax, refDepth);
    const float hD1 = sampleNeighborHeight(pix + int2( 0, 1), renderMax, refDepth);

    const float hL2 = sampleNeighborHeight(pix + int2(-2, 0), renderMax, refDepth);
    const float hR2 = sampleNeighborHeight(pix + int2( 2, 0), renderMax, refDepth);
    const float hU2 = sampleNeighborHeight(pix + int2( 0,-2), renderMax, refDepth);
    const float hD2 = sampleNeighborHeight(pix + int2( 0, 2), renderMax, refDepth);

    const float dHx = (hR1 - hL1) * 0.65 + (hR2 - hL2) * 0.35;
    const float dHy = (hD1 - hU1) * 0.65 + (hD2 - hU2) * 0.35;

    const float2 uv = getPixelUVWithJitter(pix);
    const float3 rayCenter   = getRayDir(uv);
    const float3 V           = safeNormalize(-rayCenter);
    const float3 camPos      = globalUniform.cameraPosition.xyz;
    const float3 camForward  = -getColumn(globalUniform.invView, 2).xyz;
    const float3 screenRight = safeNormalize(getRayDirAX(uv) - rayCenter);
    const float3 screenDown  = safeNormalize(getRayDirAY(uv) - rayCenter);

    const float3 tRight   = screenRight - baseN * dot(screenRight, baseN);
    const float3 tDown    = screenDown  - baseN * dot(screenDown,  baseN);
    const float3 dirRight = length(tRight) > 0.05 ? normalize(tRight) : screenRight;
    const float3 dirDown  = length(tDown)  > 0.05 ? normalize(tDown)  : screenDown;

    float3 N = safeNormalize(baseN + (-dHx * dirRight - dHy * dirDown) * 0.85);
    N = safeNormalize(N + V * max(0.0, 0.06 - dot(N, V)));

    const int2 cbPix = getCheckerboardPix(pix);
    const int2 lfMax = max(int2(globalUniform.renderWidth, globalUniform.renderHeight) / Q2_GRAD_DWN - 1, (int2)0);
    const int2 lfPix = clamp(cbPix / Q2_GRAD_DWN, (int2)0, lfMax);

    Q2SH lf;
    lf.shY  = pingLfShTex.Load(int3(lfPix, 0)) / Q2_STORAGE_SCALE_LF;
    lf.CoCg = pingLfCocgTex.Load(int3(lfPix, 0)).xy / Q2_STORAGE_SCALE_LF;

    const float3 directHf = q2UnpackRGBE(pongHfTex.Load(int3(cbPix, 0)).x) / Q2_STORAGE_SCALE_HF;
    const float3 indirect = q2SHToIrradiance(lf, N);

    uint dwW = 0u, dwH = 0u;
    depthWorldTex.GetDimensions(dwW, dwH);
    const bool hasSceneBuffers = dwW > 1u && dwH > 1u;

    const float rayT = refDepth / max(dot(rayCenter, camForward), 1e-4);
    const float3 worldPos = camPos + rayCenter * rayT;
    const float sceneDistHere = hasSceneBuffers ? abs(depthWorldTex.Load(int3(cbPix, 0)).r) : rayT;
    const float airborneFactor = hasSceneBuffers ? smoothstep(0.06, 0.24, sceneDistHere - rayT) : 1.0;
    const bool isAirborne = airborneFactor > 0.5;

    const float invWeight = 1.0 / max(D, 1e-4);
    const float4 light3d = fluidLightTex.Load(int3(pix, 0)) * invWeight;
    const float3 direct3d = max(light3d.rgb, (float3)0.0);
    const float sunVis3d = saturate(light3d.a);
    const float3 effectiveDirect = lerp(directHf, direct3d, airborneFactor);
    const float3 airborneIndirect = max(direct3d * 0.22 + (float3)0.045, indirect * 0.16);
    const float3 effectiveIndirect = lerp(indirect, airborneIndirect, airborneFactor);

    const float4 optics = fluidOpticsTex.Load(int3(pix, 0)) * invWeight;
    uint liquidKind = uint(round(optics.x));
    if (liquidKind == 0u)
    {
        liquidKind = liquidResolveKind(0u, rawColor);
    }
    const float scatterStrength = saturate(optics.y);
    const float f0 = clamp(optics.z, 0.015, 0.080);
    const float emissionGain = saturate(optics.w);
    const float3 sigma = liquidSigmaForKind(liquidKind);

    const float thickness = saturate((D - kFluidThreshold) / 1.15);
    const float opticalDepth = (isAirborne ? 0.55 : 0.22) + thickness * 1.60;
    const float3 transmittance = exp(-sigma * opticalDepth);

    // Screen-space refraction: water bends the already composed scene instead of
    // becoming a white diffuse volume. Blood/acid use a smaller offset.
    const float refractScale = liquidKind == LIQUID_KIND_WATER
        ? 0.0075
        : (liquidKind == LIQUID_KIND_ACID ? 0.0045 : 0.0025);
    const float2 refractDir = float2(dot(N, screenRight), dot(N, screenDown));
    const int2 candidatePix = clamp(
        pix + int2(refractDir * refractScale * (0.35 + thickness) *
                   float2(globalUniform.renderWidth, globalUniform.renderHeight)),
        (int2)0, renderMax);
    int2 refractPix = pix;
    if (hasSceneBuffers)
    {
        const float candSceneDist = abs(depthWorldTex.Load(int3(getCheckerboardPix(candidatePix), 0)).r);
        if (candSceneDist >= rayT - 0.05)
        {
            refractPix = candidatePix;
        }
    }

    const float3 bgColor = hasSceneBuffers
        ? max(preFinalTex.Load(int3(refractPix, 0)).rgb, (float3)0.0)
        : (float3)0.0;
    const float3 tint = lerp((float3)1.0, saturate(rawColor), 0.28);
    const float scatterVisibility = 1.0 - dot(transmittance, float3(0.3333333, 0.3333333, 0.3333333));
    const float3 scatterAlbedo = (liquidKind == LIQUID_KIND_LAVA)
        ? float3(0.055, 0.048, 0.044)
        : rawColor;
    const float3 scatterRgb = scatterAlbedo * max(effectiveDirect + effectiveIndirect, (float3)0.008) *
                              scatterStrength * scatterVisibility;
    const float3 bodyRgb = bgColor * transmittance * tint + scatterRgb;

    const float NdotV = saturate(dot(N, V));
    const float F = f0 + (1.0 - f0) * pow(1.0 - NdotV, 5.0);
    const float specF = max(F, f0);

    const float3 reflRgb = hasSceneBuffers
        ? traceLiquidSsr(worldPos, N, V, camPos, camForward, renderMax, lf)
        : (q2SHToIrradiance(lf, reflect(-V, N)) * 0.14);

    float3 specRgb = (float3)0.0;
    const float shDirLen = length(lf.shY.xyz);
    if (shDirLen > 1e-4)
    {
        const float3 L_sh = lf.shY.xyz / shDirLen;
        const float shDirectness = saturate(shDirLen / max(lf.shY.w * 1.15, 1e-4));
        specRgb += (effectiveDirect * 1.10 + effectiveIndirect * 0.25) * evalWetGgx(N, V, L_sh, 0.042) *
                   (0.35 + 0.65 * shDirectness) * specF;
    }

    const float3 L_top = safeNormalize(baseN + V * 0.15);
    specRgb += effectiveDirect * evalWetGgx(N, V, L_top, 0.038) * 0.65 * specF;

    if (globalUniform.directionalLightExists != 0u)
    {
        const ShLightEncoded sunEnc = lightSources[LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET];
        const float3 toSun = safeNormalize(-sunEnc.data_0.xyz);
        const float sceneSunVis = saturate(dot(directHf, float3(0.2126, 0.7152, 0.0722)) * 2.5);
        const float sunVis = lerp(sceneSunVis, sunVis3d, airborneFactor);
        specRgb += sunEnc.color * evalWetGgx(N, V, toSun, 0.028) * sunVis * specF * 1.10;
    }

    float3 lavaEmisRgb = (float3)0.0;
    if (liquidKind == LIQUID_KIND_LAVA && emissionGain > 0.003)
    {
        // Scale magma pockets to ~0.4-0.6m matching Quake *lava, avoiding thin contour bands.
        const float3 wp = worldPos * 5.2;
        const float magmaVein = 0.5 + 0.5 * (
            0.55 * sin(wp.x * 1.3 + wp.z * 1.8 + sin(wp.y * 2.1)) +
            0.45 * cos(wp.y * 2.5 - wp.x * 1.6 + sin(wp.z * 2.3)));
        const float veinFactor = smoothstep(0.15, 0.85, magmaVein);
        const float coreProfile = saturate(thickness * 0.78 + NdotV * 0.12);
        const float localTemp = saturate(
            emissionGain * lerp(0.45, 1.06, coreProfile * lerp(0.62, 1.10, veinFactor)));
        const float emisScale = max(globalUniform.emissionMaxScreenColor, 0.0) *
                                saturate(globalUniform.emissionBlendStrength);
        const float3 lavaLayer = liquidLavaScreenEmission(localTemp) * emisScale;
        if (globalUniform.emissionBlendMode == 0u)
        {
            lavaEmisRgb = (float3)0.0;
        }
        else if (globalUniform.emissionBlendMode == 2u)
        {
            lavaEmisRgb = lavaLayer;
        }
        else
        {
            const float lavaCov = saturate(max(lavaLayer.r, max(lavaLayer.g, lavaLayer.b)));
            lavaEmisRgb = min(lavaLayer, (float3)1.0) * lavaCov + max(lavaLayer - 1.0, 0.0);
        }
    }

    const float3 finalRgb = bodyRgb * (1.0 - F) + reflRgb * F + specRgb + lavaEmisRgb;
    const float coverage = smoothstep(kFluidThreshold - kFluidEdgeSoft, kFluidThreshold + kFluidEdgeSoft, D);
    const float avgTrans = dot(transmittance, float3(0.3333333, 0.3333333, 0.3333333));

    RsGpuFluidResolveOutput o;
    o.outColor          = float4(min(finalRgb, (float3)32000.0), coverage);
    o.outScreenEmission = float4(0.0, 0.0, 0.0, coverage * saturate(1.0 - avgTrans));
    return o;
}
