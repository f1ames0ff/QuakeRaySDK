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

[[vk::binding(0, 0)]] Texture2D<float4> fluidFieldTex;
[[vk::binding(1, 0)]] Texture2D<float4> fluidGeomTex;
[[vk::binding(2, 0)]] Texture2D<float4> pingLfShTex;
[[vk::binding(3, 0)]] Texture2D<float4> pingLfCocgTex;
[[vk::binding(4, 0)]] Texture2D<uint>   pongHfTex;

static const float kFluidThreshold = 0.26;
static const float kFluidEdgeSoft  = 0.08;

struct RsGpuFluidResolveOutput
{
    [[vk::location(0)]] float4 outColor          : SV_Target0;
    [[vk::location(1)]] float4 outScreenEmission : SV_Target1;
};

float evalLiquidHeight(float density)
{
    return smoothstep(0.0, 1.0, saturate((density - (kFluidThreshold - kFluidEdgeSoft)) / 0.85));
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
    const float a = max(roughness * roughness, 0.002);
    const float a2 = a * a;

    const float denom = NdotH * NdotH * (a2 - 1.0) + 1.0;
    const float ndf = a2 / (M_PI * max(denom * denom, 1e-5));

    const float k = (roughness + 1.0) * (roughness + 1.0) * 0.125;
    const float gV = NdotV / (NdotV * (1.0 - k) + k);
    const float gL = NdotL / (NdotL * (1.0 - k) + k);

    const float brdf = (ndf * gV * gL) / max(4.0 * NdotV * NdotL, 1e-3);
    return min(brdf * NdotL, 28.0);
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
    const float3 screenRight = safeNormalize(getRayDirAX(uv) - rayCenter);
    const float3 screenDown  = safeNormalize(getRayDirAY(uv) - rayCenter);

    const float3 tRight   = screenRight - baseN * dot(screenRight, baseN);
    const float3 tDown    = screenDown  - baseN * dot(screenDown,  baseN);
    const float3 dirRight = length(tRight) > 0.05 ? normalize(tRight) : screenRight;
    const float3 dirDown  = length(tDown)  > 0.05 ? normalize(tDown)  : screenDown;

    float3 N = safeNormalize(baseN + (-dHx * dirRight - dHy * dirDown) * 1.45);
    N = safeNormalize(N + V * max(0.0, 0.08 - dot(N, V)));

    const int2 cbPix = getCheckerboardPix(pix);
    const int2 lfMax = max(int2(globalUniform.renderWidth, globalUniform.renderHeight) / Q2_GRAD_DWN - 1, (int2)0);
    const int2 lfPix = clamp(cbPix / Q2_GRAD_DWN, (int2)0, lfMax);

    Q2SH lf;
    lf.shY  = pingLfShTex.Load(int3(lfPix, 0)) / Q2_STORAGE_SCALE_LF;
    lf.CoCg = pingLfCocgTex.Load(int3(lfPix, 0)).xy / Q2_STORAGE_SCALE_LF;

    const float3 directHf = q2UnpackRGBE(pongHfTex.Load(int3(cbPix, 0)).x) / Q2_STORAGE_SCALE_HF;
    const float3 indirect = q2SHToIrradiance(lf, N);

    const float thickness = saturate((D - kFluidThreshold) / 1.35);
    const float3 albedo   = rawColor * lerp(1.00, 0.36, thickness);

    const float NdotV = saturate(dot(N, V));
    const float F     = 0.045 + 0.955 * pow(1.0 - NdotV, 5.0);

    const float3 diffuseRgb = albedo * max(directHf + indirect, (float3)0.015) * (1.0 - F);
    const float3 envRefl    = q2SHToIrradiance(lf, reflect(-V, N)) * 0.45;

    float3 specRgb = (float3)0.0;
    const float shDirLen = length(lf.shY.xyz);
    if (shDirLen > 1e-4)
    {
        const float3 L_sh = lf.shY.xyz / shDirLen;
        const float shDirectness = saturate(shDirLen / max(lf.shY.w * 1.15, 1e-4));
        specRgb += (directHf * 0.85 + indirect * 0.35) * evalWetGgx(N, V, L_sh, 0.13) * (0.45 + 0.55 * shDirectness) * F;
    }

    const float3 L_top = safeNormalize(baseN + V * 0.25);
    specRgb += directHf * evalWetGgx(N, V, L_top, 0.16) * 0.35 * F;

    if (globalUniform.directionalLightExists != 0u)
    {
        const ShLightEncoded sunEnc = lightSources[LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET];
        const float3 toSun = safeNormalize(-sunEnc.data_0.xyz);
        const float sunVis = saturate(dot(directHf, float3(0.2126, 0.7152, 0.0722)) * 2.5);
        specRgb += sunEnc.color * evalWetGgx(N, V, toSun, 0.09) * sunVis * F * 0.75;
    }

    const float3 finalRgb = diffuseRgb + envRefl * F + specRgb;
    const float coverage  = smoothstep(kFluidThreshold - kFluidEdgeSoft, kFluidThreshold + kFluidEdgeSoft, D);

    RsGpuFluidResolveOutput o;
    o.outColor          = float4(min(finalRgb, (float3)32000.0), coverage * lerp(0.86, 0.985, thickness));
    o.outScreenEmission = float4(0.0, 0.0, 0.0, 0.0);
    return o;
}
