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
#include "Q2LightGrid.hlsli"
#include "LightVolumeGpu.hlsli"
#include "TransparencyFroxels.hlsli"

[[vk::binding(0, 0)]] Texture2D<float4> fluidFieldTex;
[[vk::binding(1, 0)]] Texture2D<float4> fluidGeomTex;
[[vk::binding(2, 0)]] Texture2D<float4> pingLfShTex;
[[vk::binding(3, 0)]] Texture2D<float4> pingLfCocgTex;
[[vk::binding(4, 0)]] Texture2D<uint>   pongHfTex;
[[vk::binding(5, 0)]] Texture2D<float4> depthWorldTex;
[[vk::binding(6, 0)]] Texture2D<float4> preFinalTex;
[[vk::binding(7, 0)]] Texture2D<uint4>  giDiffuseTex;
[[vk::binding(8, 0)]] Texture2D<float4> ssdoTex;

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

float evalWetGgx(float3 N, float3 V, float3 L, float roughness, float lightAngRadius)
{
    const float NdotL = saturate(dot(N, L));
    const float NdotV = max(dot(N, V), 1e-3);
    if (NdotL <= 1e-4)
    {
        return 0.0;
    }

    const float3 H = safeNormalize(V + L);
    const float NdotH = saturate(dot(N, H));
    const float3 NxH = cross(N, H);
    const float sin2H = dot(NxH, NxH);
    const float aSurf = max(roughness * roughness, 0.0001);
    const float a = clamp(aSurf + max(lightAngRadius, 0.0), 0.0001, 0.25);
    const float a2 = a * a;

    const float denom = max(NdotH * NdotH * a2 + sin2H, 1e-10);
    const float ndfSqrt = a / denom;
    const float ndf = (ndfSqrt * ndfSqrt) * (1.0 / M_PI);

    const float k = (roughness + 1.0) * (roughness + 1.0) * 0.125;
    const float gV = NdotV / (NdotV * (1.0 - k) + k);
    const float gL = NdotL / (NdotL * (1.0 - k) + k);

    const float brdf = (ndf * gV * gL) / max(4.0 * NdotV * NdotL, 1e-3);
    return min(brdf * NdotL, 350.0);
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

float3 fluidLightCenter(const ShLightEncoded e, out float outRadius)
{
    outRadius = 0.025;
    if (e.lightType == LIGHT_TYPE_SPHERE || e.lightType == LIGHT_TYPE_SPOT)
    {
        outRadius = max(abs(e.data_0.w), 0.025);
        return e.data_0.xyz;
    }
    if (e.lightType == LIGHT_TYPE_TRIANGLE)
    {
        const float3 center = (e.data_0.xyz + e.data_1.xyz + e.data_2.xyz) / 3.0;
        outRadius = max(max(length(e.data_0.xyz - center), length(e.data_1.xyz - center)),
                        max(length(e.data_2.xyz - center), 0.025));
        return center;
    }
    if (e.lightType == LIGHT_TYPE_TEXTURED_AREA)
    {
        const int numVerts = clamp(int(e.data_2.w), 0, 8);
        float2 uvs[8];
        uvs[0] = e.data_3.xy; uvs[1] = e.data_3.zw;
        uvs[2] = e.data_4.xy; uvs[3] = e.data_4.zw;
        uvs[4] = e.data_5.xy; uvs[5] = e.data_5.zw;
        uvs[6] = e.data_6.xy; uvs[7] = e.data_6.zw;
        float2 uvCenter = (float2)0.0;
        for (int i = 0; i < numVerts; i++)
        {
            uvCenter += uvs[i];
        }
        uvCenter /= max(float(numVerts), 1.0);
        outRadius = max(0.025, 0.5 * (length(e.data_0.xyz) + length(e.data_1.xyz)));
        return e.data_2.xyz + e.data_0.xyz * uvCenter.x + e.data_1.xyz * uvCenter.y;
    }
    if (e.lightType == LIGHT_TYPE_DTAL_GROUP)
    {
        outRadius = max(e.data_1.w, 0.025);
        return e.data_2.xyz;
    }
    return e.data_0.xyz;
}

bool findStrongestGridLight(const float3 worldPos, const float3 N,
                            out float3 outDir, out float3 outColor, out float outScore,
                            out float outAngRadius)
{
    outDir = float3(0.0, 0.0, 1.0);
    outColor = (float3)0.0;
    outScore = 0.0;
    outAngRadius = 0.0;

    const int gridCell = q2GetLightGridCell(worldPos);
    const uint gridCount = q2GetLightGridCount(gridCell);
    if (gridCount == 0u)
    {
        return false;
    }

    const uint count = min(gridCount, 16u);
    for (uint i = 0u; i < count; i++)
    {
        const uint li = q2GetLightGridLight(gridCell, i);
        if (li == uint(LIGHT_INDEX_NONE) ||
            li < uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) ||
            li >= uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) + globalUniform.lightCount)
        {
            continue;
        }

        const ShLightEncoded e = lightSources[li];
        if (e.lightType == LIGHT_TYPE_DIRECTIONAL || e.lightType == LIGHT_TYPE_NONE)
        {
            continue;
        }

        float r;
        const float3 center = fluidLightCenter(e, r);
        const float3 diff = center - worldPos;
        const float dist2 = dot(diff, diff);
        const float lum = dot(max(e.color, (float3)0.0), float3(0.2126, 0.7152, 0.0722));
        const float score = lum * (r * r) / (dist2 + r * r + 0.01);
        if (score > outScore && dist2 > 1e-8)
        {
            outScore = score;
            outDir = diff * rsqrt(dist2);
            outAngRadius = clamp(r / max(4.0 * sqrt(dist2), 0.20), 0.002, 0.014);
            const float nDotL = saturate(dot(N, outDir)) * 0.8 + 0.2;
            outColor = max(e.color, (float3)0.0) * (r * r / (dist2 + r * r + 0.04)) * nDotL;
        }
    }

    return outScore > 1e-6;
}

float3 evalFluidBaseReflection(const float3 worldPos, const float3 R, const float3 V, const Q2SH lf)
{
    if (globalUniform.finalGatherParams.x != 0u || globalUniform.lightVolumeParams.x > 0.5)
    {
        float3 lvReflIrr = (float3)0.0;
        if (q2SampleLightVolumeOctahedral(worldPos, R, V, lvReflIrr))
        {
            return max(lvReflIrr * (1.0 / M_PI), (float3)0.0) * 0.45;
        }
        float lvSh[4][3];
        if (q2SampleLightVolumeShChebyshev(worldPos, lvSh))
        {
            return max(q2EvalLightVolumeShIrradiance(lvSh, R) * (1.0 / M_PI), (float3)0.0) * 0.45;
        }
        return (float3)0.0;
    }
    return q2SHToIrradiance(lf, R) * 0.14;
}

float3 traceLiquidSsr(float3 worldPos, float3 N, float3 V, float3 camPos, float3 camForward,
                      int2 renderMax, const Q2SH lf, float fallbackScale)
{
    const float3 R = reflect(-V, N);
    float3 reflRgb = evalFluidBaseReflection(worldPos, R, V, lf) * fallbackScale;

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

    const int2 cbPix = getCheckerboardPix(pix);
    const int2 lfMax = max(int2(globalUniform.renderWidth, globalUniform.renderHeight) / Q2_GRAD_DWN - 1, (int2)0);
    const int2 lfPix = clamp(cbPix / Q2_GRAD_DWN, (int2)0, lfMax);

    uint dwW = 0u, dwH = 0u;
    depthWorldTex.GetDimensions(dwW, dwH);
    const bool hasSceneBuffers = dwW > 1u && dwH > 1u;

    const float rayT = refDepth / max(dot(rayCenter, camForward), 1e-4);
    const float3 worldPos = camPos + rayCenter * rayT;
    const float sceneDistHere = hasSceneBuffers ? abs(depthWorldTex.Load(int3(cbPix, 0)).r) : rayT;
    const bool isAirborne = !hasSceneBuffers || ((sceneDistHere - rayT) > 0.18);

    const float hCenter = evalLiquidHeight(D);
    const float normalBump = isAirborne ? 0.85 : lerp(0.95, 0.30, smoothstep(0.50, 0.92, hCenter));
    float3 N = safeNormalize(baseN + (-dHx * dirRight - dHy * dirDown) * normalBump);
    N = safeNormalize(N + V * max(0.0, 0.06 - dot(N, V)));

    Q2SH lf = (Q2SH)0;
    if (globalUniform.finalGatherParams.x == 0u)
    {
        lf.shY  = pingLfShTex.Load(int3(lfPix, 0)) / Q2_STORAGE_SCALE_LF;
        lf.CoCg = pingLfCocgTex.Load(int3(lfPix, 0)).xy / Q2_STORAGE_SCALE_LF;
    }

    float lvSh[4][3];
    const bool hasLvSh = (globalUniform.lightVolumeParams.x > 0.5) &&
                         q2SampleLightVolumeShChebyshev(worldPos, lvSh);

    float3 gridDir = float3(0.0, 0.0, 1.0);
    float3 gridCol = (float3)0.0;
    float gridScore = 0.0;
    float gridAngRadius = 0.0;
    const bool hasGridLight = findStrongestGridLight(worldPos, N, gridDir, gridCol, gridScore, gridAngRadius);

    float3 directLit = (float3)0.0;
    float3 indirect = (float3)0.0;
    float dominantSh[4][3];
    bool hasDominantSh = false;

    if (isAirborne)
    {
        float3 airFallback = (float3)0.0;
        if (hasLvSh)
        {
            airFallback = max(q2EvalLightVolumeShIrradiance(lvSh, N) * (1.0 / M_PI), (float3)0.0);
            for (uint b = 0u; b < 4u; b++)
            {
                for (uint c = 0u; c < 3u; c++)
                {
                    dominantSh[b][c] = lvSh[b][c];
                }
            }
            hasDominantSh = true;
        }
        else if (globalUniform.finalGatherParams.x == 0u)
        {
            airFallback = q2SHToIrradiance(lf, N);
        }

        const float3 fallbackTotal = airFallback + gridCol * 0.45;
        indirect = airFallback;
        directLit = gridCol * 0.45;

        if (globalUniform.transparencyFroxelParams.x != 0u)
        {
            float froxSh[4][3];
            float froxFade = 0.0;
            if (q2SampleTransparencyFroxelSh(worldPos, froxSh, froxFade))
            {
                if (globalUniform.transparencyFroxelParams.x == 2u)
                {
                    indirect += float3(0.0, 10.0, 0.0);
                }
                else
                {
                    const float froxBlend = saturate(globalUniform.transparencyFroxelBlendParams.x) * froxFade;
                    const float3 froxIrr = q2EvalLightVolumeShIrradiance(froxSh, N) * (1.0 / M_PI);
                    const float3 blended = lerp(fallbackTotal, froxIrr, froxBlend);
                    indirect = blended;
                    directLit = (float3)0.0;
                    for (uint b = 0u; b < 4u; b++)
                    {
                        for (uint c = 0u; c < 3u; c++)
                        {
                            dominantSh[b][c] = froxSh[b][c];
                        }
                    }
                    hasDominantSh = true;
                }
            }
        }
    }
    else
    {
        directLit = q2UnpackRGBE(pongHfTex.Load(int3(cbPix, 0)).x) / Q2_STORAGE_SCALE_HF;
        uint giW = 0u, giH = 0u;
        giDiffuseTex.GetDimensions(giW, giH);
        if (giW > 1u && giH > 1u && globalUniform.finalGatherParams.x != 0u)
        {
            indirect = max(decodeE5B9G9R9(giDiffuseTex.Load(int3(pix, 0)).r), (float3)0.0);
        }
        else if (hasLvSh)
        {
            indirect = max(q2EvalLightVolumeShIrradiance(lvSh, N) * (1.0 / M_PI), (float3)0.0);
        }
        else if (globalUniform.finalGatherParams.x == 0u)
        {
            indirect = q2SHToIrradiance(lf, N);
        }

        if (hasLvSh)
        {
            for (uint b = 0u; b < 4u; b++)
            {
                for (uint c = 0u; c < 3u; c++)
                {
                    dominantSh[b][c] = lvSh[b][c];
                }
            }
            hasDominantSh = true;
        }
    }

    float surfaceAo = 1.0;
    if (!isAirborne)
    {
        uint ssdoW = 0u, ssdoH = 0u;
        ssdoTex.GetDimensions(ssdoW, ssdoH);
        if (ssdoW > 1u && ssdoH > 1u && globalUniform.ssdoParams.x > 0.5)
        {
            surfaceAo = lerp(1.0, saturate(ssdoTex.Load(int3(pix, 0)).w), saturate(globalUniform.ssdoParams.y));
        }
        indirect *= surfaceAo;
    }

    const float thickness = saturate((D - kFluidThreshold) / 1.15);
    const float opticalDepth = (isAirborne ? 1.15 : 0.40) + thickness * 2.60;
    const float3 transmittance = exp(-float3(1.6, 26.0, 40.0) * opticalDepth);

    const float3 bgColor = hasSceneBuffers ? max(preFinalTex.Load(int3(pix, 0)).rgb, (float3)0.0) : (float3)0.0;
    const float3 albedo = rawColor * lerp(1.00, 0.35, thickness);
    const float3 scatterRgb = albedo * max(directLit + indirect, (float3)0.008) * (1.0 - transmittance.r);
    const float3 bodyRgb = bgColor * transmittance + scatterRgb;

    const float NdotV = saturate(dot(N, V));
    const float F = 0.025 + 0.975 * pow(1.0 - NdotV, 5.0);

    float fallbackReflScale = 1.0;
    if (!isAirborne && hasLvSh)
    {
        const float lvFloorLum = max(getLuminance(q2EvalLightVolumeShIrradiance(lvSh, baseN) * (1.0 / M_PI)), 1e-4);
        const float floorGiLum = getLuminance(indirect);
        fallbackReflScale = clamp(floorGiLum / lvFloorLum, 0.06, 1.25);
    }

    float3 reflRgb = hasSceneBuffers
        ? traceLiquidSsr(worldPos, N, V, camPos, camForward, renderMax, lf, fallbackReflScale)
        : evalFluidBaseReflection(worldPos, reflect(-V, N), V, lf) * fallbackReflScale;
    if (!isAirborne)
    {
        reflRgb *= lerp(0.45, 1.0, surfaceAo);
    }

    const float directLum = getLuminance(directLit);
    float gridSpecVis = 1.0;
    if (!isAirborne && hasSceneBuffers)
    {
        const float expectedGridLum = max(getLuminance(gridCol), 1e-4);
        gridSpecVis = saturate(directLum / max(expectedGridLum * 0.35, 0.015));
    }

    float3 specRgb = (float3)0.0;
    if (hasDominantSh)
    {
        const float3 lumaW = float3(0.2126, 0.7152, 0.0722);
        const float3 shVec = float3(
            dot(float3(dominantSh[1][0], dominantSh[1][1], dominantSh[1][2]), lumaW),
            dot(float3(dominantSh[2][0], dominantSh[2][1], dominantSh[2][2]), lumaW),
            dot(float3(dominantSh[3][0], dominantSh[3][1], dominantSh[3][2]), lumaW));
        const float shDirLen = length(shVec);
        const float shL0Lum = max(dot(float3(dominantSh[0][0], dominantSh[0][1], dominantSh[0][2]), lumaW), 1e-4);
        if (shDirLen > 1e-4)
        {
            const float3 L_sh = shVec / shDirLen;
            const float shDirectness = saturate(shDirLen / (shL0Lum * 1.15));
            specRgb += (directLit * 1.10 + indirect * 0.45) * evalWetGgx(N, V, L_sh, 0.018, 0.006) *
                       (0.35 + 0.65 * shDirectness) * max(F, 0.04);
        }
    }
    else if (globalUniform.finalGatherParams.x == 0u)
    {
        const float shDirLen = length(lf.shY.xyz);
        if (shDirLen > 1e-4)
        {
            const float3 L_sh = lf.shY.xyz / shDirLen;
            const float shDirectness = saturate(shDirLen / max(lf.shY.w * 1.15, 1e-4));
            specRgb += (directLit * 1.10 + indirect * 0.25) * evalWetGgx(N, V, L_sh, 0.018, 0.006) *
                       (0.35 + 0.65 * shDirectness) * max(F, 0.04);
        }
    }

    if (hasGridLight)
    {
        specRgb += gridCol * evalWetGgx(N, V, gridDir, 0.015, gridAngRadius) * gridSpecVis * max(F, 0.04) * 0.85;
    }

    if (!isAirborne)
    {
        const float3 L_top = safeNormalize(baseN + V * 0.15);
        specRgb += directLit * evalWetGgx(N, V, L_top, 0.016, 0.004) * 0.65 * max(F, 0.04);
    }

    if (globalUniform.directionalLightExists != 0u)
    {
        const ShLightEncoded sunEnc = lightSources[LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET];
        const float3 toSun = safeNormalize(-sunEnc.data_0.xyz);
        const float sunVis = isAirborne
            ? saturate(dot(indirect, float3(0.2126, 0.7152, 0.0722)) * 2.5)
            : saturate(dot(directLit, float3(0.2126, 0.7152, 0.0722)) * 2.5);
        specRgb += sunEnc.color * evalWetGgx(N, V, toSun, 0.012, 0.0045) * sunVis * max(F, 0.04) * 1.10;
    }

    const float3 finalRgb = bodyRgb * (1.0 - F) + reflRgb * F + specRgb;
    const float coverage = smoothstep(kFluidThreshold - kFluidEdgeSoft, kFluidThreshold + kFluidEdgeSoft, D);

    RsGpuFluidResolveOutput o;
    o.outColor          = float4(min(finalRgb, (float3)32000.0), coverage);
    o.outScreenEmission = float4(0.0, 0.0, 0.0, 0.0);
    return o;
}
