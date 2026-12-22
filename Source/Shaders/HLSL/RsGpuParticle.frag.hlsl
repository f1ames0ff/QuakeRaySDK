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

#define DESC_SET_TEXTURES       0
#define DESC_SET_GLOBAL_UNIFORM 1
#define DESC_SET_FRAMEBUFFERS   3
#define DESC_SET_LIGHT_SOURCES  5
#define DESC_SET_TONEMAPPING    7

#include "ShaderCommonHLSLFunc.hlsli"
#include "Exposure.hlsli"
#include "Q2Asvgf.hlsli"
#include "LiquidOptics.hlsli"
#include "Smoke.hlsli"
#include "LightVolumeGpu.hlsli"
#include "TransparencyFroxels.hlsli"
#include "GpuParticles.hlsli"

[[vk::binding(0, 8)]] Texture2D<uint4>  giDiffuseTex;
[[vk::binding(1, 8)]] Texture2D<float4> ssdoTex;
[[vk::binding(2, 8)]] Texture2D<float4> preFinalTex;

struct GpuParticleDrawPush_BT
{
    float4x4 viewProj;
    uint     mode;
    uint     maxParticles;
    uint2    renderSize;
};

[[vk::push_constant]] ConstantBuffer<GpuParticleDrawPush_BT> drawPush;

struct RsGpuParticleFragOutput
{
    [[vk::location(0)]] float4 outColor          : SV_Target0;
    [[vk::location(1)]] float4 outScreenEmission : SV_Target1;
};

void evalParticleHdrGains(const float emission, const float coreHotness, const float coreWhiteness,
                          const float sceneExposure, out float outAdditiveGain, out float outSurfaceEmisGain)
{
    const float overbright = max(emission - 6.0, 0.0);
    const float haloCurve  = 0.55 + emission * 0.38 + overbright * overbright * 0.045;
    const float coreBoost  = 1.0 + coreHotness * coreWhiteness * (0.55 + overbright * 0.24);
    outAdditiveGain        = haloCurve * coreBoost * sceneExposure;
    outSurfaceEmisGain     = (emission * 0.38 + overbright * overbright * 0.045) * sceneExposure;
}

float3 evalParticleFallbackAmbient(const float3 worldPos, const float3 shNormal,
                                   const float2 fragXY, const float ambientScale)
{
    if (globalUniform.lightVolumeParams.x > 0.5)
    {
        float lvSh[4][3];
        if (q2SampleLightVolumeShChebyshev(worldPos, lvSh))
        {
            return (q2EvalLightVolumeShIrradiance(lvSh, shNormal) / M_PI) * ambientScale;
        }
    }
    else if (globalUniform.finalGatherParams.x == 0u)
    {
        const int2 cbPix = getCheckerboardPix(int2(fragXY));
        const int2 lfMax = max(int2(globalUniform.renderWidth, globalUniform.renderHeight) / Q2_GRAD_DWN - 1, (int2)0);
        const int2 lfPix = clamp(cbPix / Q2_GRAD_DWN, (int2)0, lfMax);

        Q2SH lf;
        lf.shY  = framebufQ2AtrousPingLF_SH_Sampled.Load(int3(lfPix, 0)) / Q2_STORAGE_SCALE_LF;
        lf.CoCg = framebufQ2AtrousPingLF_COCG_Sampled.Load(int3(lfPix, 0)).xy / Q2_STORAGE_SCALE_LF;
        return q2SHToIrradiance(lf, shNormal) * ambientScale;
    }
    return (float3)0.0;
}

void sampleParticleSurfaceIrradiance(const int2 pix, const float3 fallbackAmbient,
                                     const float refDist, const float fadeStart, const float maxDistErr,
                                     out float outSurfW, out float3 outSurfDirect, out float3 outSurfIndirect)
{
    outSurfW = 0.0;
    outSurfDirect = (float3)0.0;
    outSurfIndirect = fallbackAmbient;

    uint dwW = 0u, dwH = 0u;
    framebufDepthWorld_Sampled.GetDimensions(dwW, dwH);
    if (dwW <= 1u || dwH <= 1u)
    {
        return;
    }

    const int2 cbPix = getCheckerboardPix(pix);
    const float sceneDistHere = abs(framebufDepthWorld_Sampled.Load(int3(cbPix, 0)).r);
    const float surfDistErr = abs(sceneDistHere - refDist);
    if (sceneDistHere > globalUniform.rayLength || surfDistErr >= maxDistErr)
    {
        return;
    }

    outSurfW = 1.0 - smoothstep(fadeStart, maxDistErr, surfDistErr);
    outSurfDirect = q2UnpackRGBE(framebufQ2AtrousPongHF_Sampled.Load(int3(cbPix, 0)).x) / Q2_STORAGE_SCALE_HF;

    uint giW = 0u, giH = 0u;
    giDiffuseTex.GetDimensions(giW, giH);
    if (giW > 1u && giH > 1u && globalUniform.finalGatherParams.x != 0u)
    {
        outSurfIndirect = max(decodeE5B9G9R9(giDiffuseTex.Load(int3(pix, 0)).r), (float3)0.0);
    }
    uint ssdoW = 0u, ssdoH = 0u;
    ssdoTex.GetDimensions(ssdoW, ssdoH);
    if (ssdoW > 1u && ssdoH > 1u && globalUniform.ssdoParams.x > 0.5)
    {
        const float effVis = lerp(1.0, saturate(ssdoTex.Load(int3(pix, 0)).w), saturate(globalUniform.ssdoParams.y));
        outSurfIndirect *= effVis;
    }
}

float3 evalLiquidBloodMaterial(
    const float3 baseRgb, const float2 inUv, const float3 inLit, const float3 inNormal,
    const float3 inWorldPos, const float4 inLiquidInfo, const float2 fragXY)
{
    const float2 q = inUv * 2.0 - 1.0;
    const float r2 = saturate(dot(q, q));
    const float domeHeight = saturate(1.0 - 0.40 * r2);
    const float3 V = safeNormalize(globalUniform.cameraPosition.xyz - inWorldPos);
    const float3 camRight = getColumn(globalUniform.invView, 0).xyz;
    const float3 camUp = getColumn(globalUniform.invView, 1).xyz;
    const bool isResting = inLiquidInfo.x > 0.5;
    const float lifeFrac = saturate(inLiquidInfo.y);
    const float anchorCamDist = inLiquidInfo.z;

    float3 N_drop;
    if (isResting)
    {
        const float3 surfN = safeNormalize(inNormal);
        N_drop = safeNormalize(surfN + (camRight * q.x + camUp * q.y) * 0.34);
    }
    else
    {
        const float2 domeXY = clamp(q * 0.72, -0.78, 0.78);
        const float domeZ = sqrt(max(1.0 - dot(domeXY, domeXY), 0.14));
        N_drop = safeNormalize(V * domeZ + camRight * domeXY.x + camUp * domeXY.y);
    }
    N_drop = safeNormalize(N_drop + V * max(0.0, 0.05 - dot(N_drop, V)));

    const float3 fallbackAmbient = max(evalParticleFallbackAmbient(inWorldPos, N_drop, fragXY, 0.35), (float3)0.0);
    const float3 worldUp = dot(globalUniform.worldUpVector.xyz, globalUniform.worldUpVector.xyz) > 0.25
        ? safeNormalize(globalUniform.worldUpVector.xyz)
        : float3(0.0, 0.0, 1.0);
    const float hemiShade = isResting ? 1.0 : lerp(0.60, 1.15, 0.5 + 0.5 * dot(N_drop, worldUp));
    float3 airIrr = max(inLit * hemiShade + fallbackAmbient, (float3)0.0);

    if (globalUniform.transparencyFroxelParams.x != 0u)
    {
        float3 froxelIrr;
        float froxelFade;
        if (q2SampleTransparencyFroxel(inWorldPos, N_drop, froxelIrr, froxelFade))
        {
            if (globalUniform.transparencyFroxelParams.x == 2u)
            {
                airIrr = max(airIrr + float3(0.0, 10.0, 0.0), (float3)0.0);
            }
            else
            {
                const float froxelBlend = saturate(globalUniform.transparencyFroxelBlendParams.x) * froxelFade;
                const float3 froxelLit = max((froxelIrr / M_PI) * 0.45, (float3)0.0);
                airIrr = max(lerp(airIrr, froxelLit, froxelBlend), (float3)0.0);
            }
        }
    }

    const int2 pix = int2(fragXY);
    float3 totalIrr = airIrr;
    if (globalUniform.transparencyFroxelParams.x != 2u)
    {
        float surfW = 0.0;
        float3 surfDirect = (float3)0.0;
        float3 surfIndirect = fallbackAmbient;
        const float refDist = isResting ? anchorCamDist : length(inWorldPos - globalUniform.cameraPosition.xyz);
        sampleParticleSurfaceIrradiance(
            pix, fallbackAmbient, refDist,
            isResting ? 0.18 : 0.06,
            isResting ? 0.45 : 0.16,
            surfW, surfDirect, surfIndirect);
        if (surfW > 0.0)
        {
            const float3 surfIrr = max(surfDirect + surfIndirect, (float3)0.0);
            totalIrr = max(lerp(airIrr, surfIrr, surfW), (float3)0.0);
        }
    }

    float3 bgRgb = (float3)0.0;
    uint pfW = 0u, pfH = 0u;
    preFinalTex.GetDimensions(pfW, pfH);
    if (pfW > 1u && pfH > 1u)
    {
        const int2 pfPix = clamp(pix, (int2)0, int2(int(pfW) - 1, int(pfH) - 1));
        bgRgb = max(preFinalTex.Load(int3(pfPix, 0)).rgb, (float3)0.0);
    }

    const float3 sigma = liquidSigmaForKind(LIQUID_KIND_BLOOD);
    const float opticalDepth = isResting
        ? lerp(0.55, 1.05, domeHeight)
        : lerp(0.45, 0.90, domeHeight);
    const float3 transmittance = exp(-sigma * opticalDepth);
    const float dryDarken = isResting ? lerp(1.0, 0.35, smoothstep(0.15, 0.90, lifeFrac)) : 1.0;
    const float scatterWeight = (isResting ? 0.42 : 0.50) * dryDarken;
    const float3 scatterRgb = baseRgb * totalIrr * (scatterWeight * (1.0 - transmittance.r));
    return bgRgb * transmittance + scatterRgb;
}

float3 evalParticleLightFactor(
    const uint mode, const float3 inLit, const float3 inNormal, const float3 inWorldPos,
    const float4 inLiquidInfo, const uint textureIndex, const float2 fragXY)
{
    const bool  isResting     = inLiquidInfo.x > 0.5;
    const float anchorCamDist = inLiquidInfo.z;
    const float3 shNormal =
        (mode == GPU_PARTICLE_MODE_DEBRIS_3D || mode == GPU_PARTICLE_MODE_NAIL_3D ||
         (mode == GPU_PARTICLE_MODE_RETRO_SQUARE && isResting))
            ? safeNormalize(inNormal)
            : (float3)0.0;
    const float ambientScale =
        (mode == GPU_PARTICLE_MODE_NAIL_3D && textureIndex != MATERIAL_NO_TEXTURE) ? 0.85 :
        (mode == GPU_PARTICLE_MODE_DEBRIS_3D ? 0.85 : 0.75);
    const float3 fallbackAmbient = evalParticleFallbackAmbient(inWorldPos, shNormal, fragXY, ambientScale);
    const float3 sdrFloor = (globalUniform.sdrLightingParams.x > 0.0)
        ? (float3)max(globalUniform.sdrLightingParams.w, 0.0)
        : (float3)0.0;

    const float3 baseLight = max(inLit + fallbackAmbient + sdrFloor, (float3)0.0);
    float3 lightFactor = baseLight;

    if (globalUniform.transparencyFroxelParams.x != 0u)
    {
        float3 froxelIrr;
        float  froxelFade;
        if (q2SampleTransparencyFroxel(inWorldPos, shNormal, froxelIrr, froxelFade))
        {
            if (globalUniform.transparencyFroxelParams.x == 2u)
            {
                lightFactor = max(baseLight + float3(0.0, 10.0, 0.0), (float3)0.0);
            }
            else
            {
                const float froxelBlend = saturate(globalUniform.transparencyFroxelBlendParams.x) * froxelFade;
                const float froxelGain =
                    (mode == GPU_PARTICLE_MODE_DEBRIS_3D || mode == GPU_PARTICLE_MODE_NAIL_3D) ? 0.85 : 0.75;
                const float3 froxelLit = max((froxelIrr / M_PI) * froxelGain + sdrFloor, (float3)0.0);
                lightFactor = max(lerp(baseLight, froxelLit, froxelBlend), (float3)0.0);
            }
        }
    }

    if (globalUniform.transparencyFroxelParams.x != 2u)
    {
        float surfW = 0.0;
        float3 surfDirect = (float3)0.0;
        float3 surfIndirect = fallbackAmbient;
        const float refDist = isResting ? anchorCamDist : length(inWorldPos - globalUniform.cameraPosition.xyz);
        sampleParticleSurfaceIrradiance(
            int2(fragXY), fallbackAmbient, refDist,
            isResting ? 0.18 : 0.06,
            isResting ? 0.45 : 0.16,
            surfW, surfDirect, surfIndirect);
        if (surfW > 0.0)
        {
            const float surfGain =
                (mode == GPU_PARTICLE_MODE_DEBRIS_3D || mode == GPU_PARTICLE_MODE_NAIL_3D) ? 1.0 : 0.95;
            const float3 surfLight = max((surfDirect + surfIndirect) * surfGain + sdrFloor, (float3)0.0);
            lightFactor = lerp(lightFactor, surfLight, surfW);
        }
    }
    return lightFactor;
}

float3 evalBubbleMaterial(
    const float4 inColor, const float2 inUv, const float3 inLit, const float3 inWorldPos,
    const float4 inLiquidInfo, const float2 fragXY, const float bubbleCamDist)
{
    const float2 q = inUv * 2.0 - 1.0;
    const float r2 = saturate(dot(q, q));
    const float r = sqrt(r2);
    const float domeZ = sqrt(max(1.0 - r2, 0.0));

    const float duPx = max(abs(ddx(inUv.x)) + abs(ddy(inUv.x)), 1e-4);
    const float dvPx = max(abs(ddx(inUv.y)) + abs(ddy(inUv.y)), 1e-4);
    const float bubbleRadiusPx = 0.5 / min(duPx, dvPx);
    const float refractMagPx = clamp(bubbleRadiusPx * 0.42, 0.85, 16.0);
    const float2 screenOffset = float2(q.x, -q.y) * ((0.55 + 0.45 * domeZ) * refractMagPx);

    float3 refractedBg = (float3)0.0;
    uint pfW = 0u, pfH = 0u;
    preFinalTex.GetDimensions(pfW, pfH);
    if (pfW > 1u && pfH > 1u)
    {
        const int2 pfMax = int2(int(pfW) - 1, int(pfH) - 1);
        const int2 centerPix = clamp(int2(fragXY), (int2)0, pfMax);
        const float2 srcPixF = clamp(fragXY + screenOffset, float2(0.0, 0.0), float2(pfMax));
        const float3 centerBg = max(preFinalTex.Load(int3(centerPix, 0)).rgb, (float3)0.0);

        uint dwW = 0u, dwH = 0u;
        framebufDepthWorld_Sampled.GetDimensions(dwW, dwH);
        const bool hasDepth = (dwW > 1u && dwH > 1u);

        const int2 p00 = clamp(int2(floor(srcPixF)), (int2)0, pfMax);
        const float2 fracUv = frac(srcPixF);
        float3 taps[4];
        const int2 offs[4] = { int2(0, 0), int2(1, 0), int2(0, 1), int2(1, 1) };
        [unroll]
        for (int i = 0; i < 4; i++)
        {
            const int2 tp = clamp(p00 + offs[i], (int2)0, pfMax);
            bool useTap = true;
            if (hasDepth)
            {
                const float tapDist = abs(framebufDepthWorld_Sampled.Load(int3(getCheckerboardPix(tp), 0)).r);
                useTap = tapDist >= (bubbleCamDist - 0.06);
            }
            taps[i] = useTap ? max(preFinalTex.Load(int3(tp, 0)).rgb, (float3)0.0) : centerBg;
        }
        const float3 top = lerp(taps[0], taps[1], fracUv.x);
        const float3 bot = lerp(taps[2], taps[3], fracUv.x);
        refractedBg = lerp(top, bot, fracUv.y);
    }

    const float3 lightFactor = evalParticleLightFactor(
        GPU_PARTICLE_MODE_BILLBOARD, inLit, float3(0.0, 0.0, 1.0),
        inWorldPos, inLiquidInfo, MATERIAL_NO_TEXTURE, fragXY);
    const float3 envCol = lightFactor / (1.0 + lightFactor * 0.25);

    const float fresnelRim = pow(1.0 - domeZ, 3.2);
    const float innerCaustic = exp(-28.0 * (r - 0.80) * (r - 0.80));
    const float3 camRight = getColumn(globalUniform.invView, 0).xyz;
    const float3 camUp = getColumn(globalUniform.invView, 1).xyz;
    const float3 camForward = -getColumn(globalUniform.invView, 2).xyz;
    const float3 N_world = safeNormalize(-camForward * domeZ + camRight * q.x + camUp * q.y);
    const float3 worldUp = dot(globalUniform.worldUpVector.xyz, globalUniform.worldUpVector.xyz) > 0.25
        ? safeNormalize(globalUniform.worldUpVector.xyz)
        : float3(0.0, 0.0, 1.0);
    const float3 L_glint = safeNormalize(worldUp * 0.80 - camRight * 0.35 - camForward * 0.55);
    const float glint = pow(saturate(dot(N_world, L_glint)), 42.0);

    const float3 bubbleTint = lerp((float3)1.0, clamp(inColor.rgb, (float3)0.55, (float3)1.0), 0.12);
    const float3 rimLight = (envCol + refractedBg * 0.18) * bubbleTint;
    float3 finalRgb = refractedBg * lerp((float3)1.0, bubbleTint, 0.10 * (1.0 - domeZ));
    finalRgb = lerp(finalRgb, finalRgb * 0.86 + rimLight * 0.55, saturate(fresnelRim * 0.85));
    finalRgb += rimLight * (glint * 0.65 + innerCaustic * 0.08);
    return finalRgb;
}

RsGpuParticleFragOutput main(
    [[vk::location(0)]] float4 inColor      : COLOR0,
    [[vk::location(1)]] float2 inUv         : TEXCOORD0,
    [[vk::location(2)]] float3 inLit        : TEXCOORD1,
    [[vk::location(3)]] float3 inNormal     : TEXCOORD2,
    [[vk::location(4)]] float4 inMeta       : TEXCOORD3,
    [[vk::location(5)]] float3 inWorldPos   : TEXCOORD4,
    [[vk::location(6)]] float2 inSoftDepth  : TEXCOORD5,
    [[vk::location(7)]] float4 inLiquidInfo : TEXCOORD6,
    [[vk::location(8)]] float  inViewDepth  : TEXCOORD7,
    float4 fragCoord : SV_Position)
{
    if ((globalUniform.glassParticles & 2u) != 0u)
    {
        const int2 cbPixGlass = getCheckerboardPix(int2(fragCoord.xy));
        const float4 glassMask = framebufQ2GlassFilter_Sampled.Load(int3(cbPixGlass, 0));
        if (abs(glassMask.a) >= 4.0 && inViewDepth > glassMask.z + max(2.5e-4, glassMask.z * 1e-4))
        {
            discard;
        }
    }

    const uint bucket       = drawPush.mode;
    const uint mode         = gpuParticleBucketToMode(bucket);
    const bool isAdditive   = gpuParticleBucketIsAdditive(bucket);
    const uint textureIndex = uint(inMeta.y + 0.5);
    const float emission    = max(inMeta.z, 0.0);
    const bool selfLit      = inLit.z < 0.0;
    const bool isBubble     = inLiquidInfo.w >= 3.5;
    const bool isGlowOrb    = !isBubble && inLiquidInfo.w >= 1.5;
    const float coreWhiteness = saturate(isBubble ? (inLiquidInfo.w - 4.0) : (isGlowOrb ? (inLiquidInfo.w - 2.0) : inLiquidInfo.w));

    const float adaptedLum = (isfinite(tonemapping[0].adaptedLuminance) && tonemapping[0].adaptedLuminance > 0.0)
        ? tonemapping[0].adaptedLuminance
        : tonemapping[0].avgLuminance;
    const float sceneExposure = (isfinite(adaptedLum) && adaptedLum > 0.0)
        ? adaptedLum * exp2(2.0 - tonemapping[0].tmExposureBias)
        : 1.0;

    float4 texSample = float4(1.0, 1.0, 1.0, 1.0);
    float coreHotness = 0.0;
    if (isBubble)
    {
        const float2 q = inUv * 2.0 - 1.0;
        const float r2 = dot(q, q);
        if (r2 >= 1.0)
        {
            discard;
        }
        const float r = sqrt(r2);
        const float aa = max(fwidth(r), 0.025);
        texSample = float4(1.0, 1.0, 1.0, 1.0 - smoothstep(1.0 - aa, 1.0, r));
    }
    else if (textureIndex != MATERIAL_NO_TEXTURE)
    {
        texSample = getTextureSample(textureIndex, inUv);
    }
    else if (mode == GPU_PARTICLE_MODE_SPARK)
    {
        const float2 p = inUv * 2.0 - 1.0;
        const float headBias = lerp(0.30, 1.0, smoothstep(-1.0, 0.45, p.x));
        const float axialFade = smoothstep(1.0, 0.04, abs(p.x));
        const float perpDist = abs(p.y);
        const float perpFade = smoothstep(1.0, 0.08, perpDist);
        const float core = exp(-9.5 * perpDist * perpDist) * axialFade * headBias;
        const float halo = exp(-3.0 * (perpDist * perpDist + 0.35 * p.x * p.x)) * axialFade * perpFade;
        const float falloff = saturate(core * 0.86 + halo * 0.34);
        const float3 incand = lerp(float3(1.0, 1.0, 1.0), float3(1.0, 0.97, 0.88), 0.25 * coreWhiteness);
        texSample = float4(lerp((float3)1.0, incand, saturate(core * 1.2) * coreWhiteness), falloff);
        coreHotness = saturate(core * 1.15);
    }
    else if (mode == GPU_PARTICLE_MODE_BILLBOARD)
    {
        const float r = length(inUv * 2.0 - 1.0);
        if (isGlowOrb)
        {
            const float body = smoothstep(0.72, 0.18, r);
            const float aura = exp(-3.4 * r * r) * smoothstep(1.0, 0.05, r);
            texSample = float4(1.0, 1.0, 1.0, saturate(body * 0.88 + aura * 0.45));
            coreHotness = saturate(body * 0.95);
        }
        else if (isAdditive)
        {
            const float edgeFade = smoothstep(1.0, 0.02, r);
            const float core = exp(-7.5 * r * r) * edgeFade;
            const float halo = pow(edgeFade, 2.2);
            texSample = float4(1.0, 1.0, 1.0, saturate(core * 0.80 + halo * 0.35));
            coreHotness = saturate(core);
        }
        else
        {
            texSample = float4(1.0, 1.0, 1.0, pow(smoothstep(1.0, 0.05, r), 1.6));
        }
    }
    else if (mode == GPU_PARTICLE_MODE_LIQUID)
    {
        const float2 q = inUv * 2.0 - 1.0;
        const float r = length(q);
        const float edge = smoothstep(1.0, 0.42, r);
        const float dome = 0.78 + 0.28 * saturate(1.0 - r * r) - 0.12 * q.y;
        texSample = float4(dome, dome, dome, edge);
    }
    else if (mode == GPU_PARTICLE_MODE_DEBRIS_3D)
    {
        const float grain = smokeHash(float3(floor(inUv * 8.0), inMeta.w));
        const float shade = lerp(0.78, 1.12, grain);
        texSample = float4(shade, shade, shade, 1.0);
    }
    else if (mode == GPU_PARTICLE_MODE_NAIL_3D)
    {
        const float grain = smokeHash(float3(floor(inUv * 6.0), inMeta.w));
        const float shade = lerp(0.88, 1.12, grain);
        texSample = float4(shade, shade, shade, 1.0);
    }

    float alpha = saturate(inColor.a * texSample.a);
    if (inSoftDepth.y > 0.0)
    {
        uint dwW = 0u, dwH = 0u;
        framebufDepthWorld_Sampled.GetDimensions(dwW, dwH);
        if (dwW > 1u && dwH > 1u)
        {
            const int2 cbPixDepth = getCheckerboardPix(int2(fragCoord.xy));
            const float sceneDist = abs(framebufDepthWorld_Sampled.Load(int3(cbPixDepth, 0)).r);
            alpha *= saturate((sceneDist - inSoftDepth.x) / inSoftDepth.y);
        }
    }
    if (alpha <= 1e-4)
    {
        discard;
    }

    const uint liquidKind = uint(inMeta.x + 0.5);
    const bool isLiquidBlood =
        !selfLit && !isAdditive &&
        mode == GPU_PARTICLE_MODE_RETRO_SQUARE &&
        textureIndex == MATERIAL_NO_TEXTURE &&
        liquidKind == LIQUID_KIND_BLOOD;

    const float3 baseRgb = inColor.rgb * texSample.rgb;
    if (isLiquidBlood)
    {
        const float3 finalRgb = evalLiquidBloodMaterial(
            baseRgb, inUv, inLit, inNormal, inWorldPos, inLiquidInfo, fragCoord.xy);
        RsGpuParticleFragOutput o;
        o.outColor          = float4(min(finalRgb, (float3)32000.0), alpha);
        o.outScreenEmission = float4(0.0, 0.0, 0.0, 0.0);
        return o;
    }

    if (isBubble)
    {
        const float3 finalRgb = evalBubbleMaterial(
            inColor, inUv, inLit, inWorldPos, inLiquidInfo, fragCoord.xy, inSoftDepth.x);
        RsGpuParticleFragOutput o;
        o.outColor          = float4(min(finalRgb, (float3)32000.0), alpha);
        o.outScreenEmission = float4(0.0, 0.0, 0.0, 0.0);
        return o;
    }

    float3 particleAlbedo = baseRgb;
    if (!selfLit && !isAdditive && globalUniform.fixedAlbedo.x != 0.0)
    {
        const bool sdrActive = globalUniform.sdrLightingParams.x > 0.0;
        particleAlbedo = sdrActive
            ? (float3)min(globalUniform.fixedAlbedo.x * 0.14, 0.28)
            : (float3)globalUniform.fixedAlbedo.x;
    }

    float3 lightFactor = (float3)1.0;
    if (!selfLit)
    {
        lightFactor = evalParticleLightFactor(
            mode, inLit, inNormal, inWorldPos, inLiquidInfo, textureIndex, fragCoord.xy);
    }

    float additiveGain = 0.0;
    float surfaceEmisGain = 0.0;
    evalParticleHdrGains(emission, coreHotness, coreWhiteness, sceneExposure, additiveGain, surfaceEmisGain);

    RsGpuParticleFragOutput o;
    o.outScreenEmission = float4(0.0, 0.0, 0.0, 0.0);
    if (isAdditive)
    {
        const float3 hotRgb = lerp(baseRgb, lerp(baseRgb, float3(1.0, 0.97, 0.90), 0.50), coreHotness * coreWhiteness);
        o.outColor = float4(min(hotRgb * (additiveGain * alpha), (float3)32000.0), 0.0);
    }
    else
    {
        const float3 litRgb = selfLit
            ? baseRgb * (0.85 * sceneExposure + surfaceEmisGain)
            : (particleAlbedo * lightFactor + baseRgb * surfaceEmisGain);
        o.outColor = float4(min(litRgb, (float3)32000.0), alpha);
    }
    return o;
}
