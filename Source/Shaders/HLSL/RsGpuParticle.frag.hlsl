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
#include "Smoke.hlsli"
#include "LightVolumeGpu.hlsli"
#include "TransparencyFroxels.hlsli"
#include "GpuParticles.hlsli"

[[vk::binding(0, 8)]] Texture2D<uint4>  giDiffuseTex;
[[vk::binding(1, 8)]] Texture2D<float4> ssdoTex;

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

void evalParticleHdrGains(const float emission, const float coreHotness, const float sceneExposure,
                          out float outAdditiveGain, out float outSurfaceEmisGain)
{
    const float overbright = max(emission - 6.0, 0.0);
    const float haloCurve  = 0.55 + emission * 0.38 + overbright * overbright * 0.045;
    const float coreBoost  = 1.0 + coreHotness * (0.55 + overbright * 0.24);
    outAdditiveGain        = haloCurve * coreBoost * sceneExposure;
    outSurfaceEmisGain     = (emission * 0.38 + overbright * overbright * 0.045) * sceneExposure;
}

RsGpuParticleFragOutput main(
    [[vk::location(0)]] float4 inColor     : COLOR0,
    [[vk::location(1)]] float2 inUv        : TEXCOORD0,
    [[vk::location(2)]] float3 inLit       : TEXCOORD1,
    [[vk::location(3)]] float3 inNormal    : TEXCOORD2,
    [[vk::location(4)]] float4 inMeta      : TEXCOORD3,
    [[vk::location(5)]] float3 inWorldPos  : TEXCOORD4,
    [[vk::location(6)]] float2 inSoftDepth : TEXCOORD5,
    float4 fragCoord : SV_Position)
{
    const uint bucket       = drawPush.mode;
    const uint mode         = gpuParticleBucketToMode(bucket);
    const bool isAdditive   = gpuParticleBucketIsAdditive(bucket);
    const uint textureIndex = uint(inMeta.y + 0.5);
    const float emission    = max(inMeta.z, 0.0);
    const bool selfLit      = inLit.z < 0.0;

    const float adaptedLum = (isfinite(tonemapping[0].adaptedLuminance) && tonemapping[0].adaptedLuminance > 0.0)
        ? tonemapping[0].adaptedLuminance
        : tonemapping[0].avgLuminance;
    const float sceneExposure = (isfinite(adaptedLum) && adaptedLum > 0.0)
        ? adaptedLum * exp2(2.0 - tonemapping[0].tmExposureBias)
        : 1.0;

    float4 texSample = float4(1.0, 1.0, 1.0, 1.0);
    float coreHotness = 0.0;
    if (textureIndex != MATERIAL_NO_TEXTURE)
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
        const float3 incand = lerp(float3(1.0, 1.0, 1.0), float3(1.0, 0.97, 0.88), 0.25);
        texSample = float4(lerp((float3)1.0, incand, saturate(core * 1.2)), falloff);
        coreHotness = saturate(core * 1.15);
    }
    else if (mode == GPU_PARTICLE_MODE_BILLBOARD)
    {
        const float r = length(inUv * 2.0 - 1.0);
        if (isAdditive)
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

    float3 lightFactor = (float3)1.0;
    if (!selfLit)
    {
        const float3 shNormal =
            (mode == GPU_PARTICLE_MODE_DEBRIS_3D || mode == GPU_PARTICLE_MODE_NAIL_3D)
                ? safeNormalize(inNormal)
                : (float3)0.0;
        const float ambientScale =
            (mode == GPU_PARTICLE_MODE_NAIL_3D && textureIndex != MATERIAL_NO_TEXTURE)
                ? 0.85
                : 0.25;
        float3 fallbackAmbient = (float3)0.0;
        if (globalUniform.lightVolumeParams.x > 0.5)
        {
            float lvSh[4][3];
            if (q2SampleLightVolumeShChebyshev(inWorldPos, lvSh))
            {
                fallbackAmbient = (q2EvalLightVolumeShIrradiance(lvSh, shNormal) / M_PI) * ambientScale;
            }
        }
        else if (globalUniform.finalGatherParams.x == 0u)
        {
            const int2 cbPix = getCheckerboardPix(int2(fragCoord.xy));
            const int2 lfMax = max(int2(globalUniform.renderWidth, globalUniform.renderHeight) / Q2_GRAD_DWN - 1, (int2)0);
            const int2 lfPix = clamp(cbPix / Q2_GRAD_DWN, (int2)0, lfMax);

            Q2SH lf;
            lf.shY  = framebufQ2AtrousPingLF_SH_Sampled.Load(int3(lfPix, 0)) / Q2_STORAGE_SCALE_LF;
            lf.CoCg = framebufQ2AtrousPingLF_COCG_Sampled.Load(int3(lfPix, 0)).xy / Q2_STORAGE_SCALE_LF;
            fallbackAmbient = q2SHToIrradiance(lf, shNormal) * ambientScale;
        }

        const float3 baseLight = inLit + fallbackAmbient;
        lightFactor = max(baseLight, (float3)0.015);

        if (globalUniform.transparencyFroxelParams.x != 0u)
        {
            float3 froxelIrr;
            float  froxelFade;
            if (q2SampleTransparencyFroxel(inWorldPos, shNormal, froxelIrr, froxelFade))
            {
                if (globalUniform.transparencyFroxelParams.x == 2u)
                {
                    lightFactor = max(baseLight + float3(0.0, 10.0, 0.0), (float3)0.015);
                }
                else
                {
                    const float froxelBlend = saturate(globalUniform.transparencyFroxelBlendParams.x) * froxelFade;
                    const float froxelGain = (mode == GPU_PARTICLE_MODE_DEBRIS_3D) ? 0.45 : (mode == GPU_PARTICLE_MODE_NAIL_3D ? 0.65 : 0.35);
                    const float3 froxelLit = (froxelIrr / M_PI) * froxelGain;
                    lightFactor = max(lerp(baseLight, froxelLit, froxelBlend), (float3)0.015);
                }
            }
        }

        if (globalUniform.transparencyFroxelParams.x != 2u)
        {
            uint dwW = 0u, dwH = 0u;
            framebufDepthWorld_Sampled.GetDimensions(dwW, dwH);
            if (dwW > 1u && dwH > 1u)
            {
                const int2 pix = int2(fragCoord.xy);
                const int2 cbPix = getCheckerboardPix(pix);
                const float sceneDistHere = abs(framebufDepthWorld_Sampled.Load(int3(cbPix, 0)).r);
                const float partDist = length(inWorldPos - globalUniform.cameraPosition.xyz);
                const float surfDistErr = abs(sceneDistHere - partDist);
                if (sceneDistHere <= globalUniform.rayLength && surfDistErr < 0.16)
                {
                    const float surfW = 1.0 - smoothstep(0.06, 0.16, surfDistErr);
                    const float3 surfDirect =
                        q2UnpackRGBE(framebufQ2AtrousPongHF_Sampled.Load(int3(cbPix, 0)).x) / Q2_STORAGE_SCALE_HF;
                    float3 surfIndirect = fallbackAmbient;
                    uint giW = 0u, giH = 0u;
                    giDiffuseTex.GetDimensions(giW, giH);
                    if (giW > 1u && giH > 1u && globalUniform.finalGatherParams.x != 0u)
                    {
                        surfIndirect = max(decodeE5B9G9R9(giDiffuseTex.Load(int3(pix, 0)).r), (float3)0.0);
                    }
                    uint ssdoW = 0u, ssdoH = 0u;
                    ssdoTex.GetDimensions(ssdoW, ssdoH);
                    if (ssdoW > 1u && ssdoH > 1u && globalUniform.ssdoParams.x > 0.5)
                    {
                        const float effVis = lerp(1.0, saturate(ssdoTex.Load(int3(pix, 0)).w), saturate(globalUniform.ssdoParams.y));
                        surfIndirect *= effVis;
                    }
                    const float surfGain = (mode == GPU_PARTICLE_MODE_DEBRIS_3D) ? 0.55 : 0.45;
                    const float3 surfLight = max((surfDirect + surfIndirect) * surfGain, (float3)0.015);
                    lightFactor = lerp(lightFactor, surfLight, surfW);
                }
            }
        }
    }

    const float3 baseRgb = inColor.rgb * texSample.rgb;
    float additiveGain = 0.0;
    float surfaceEmisGain = 0.0;
    evalParticleHdrGains(emission, coreHotness, sceneExposure, additiveGain, surfaceEmisGain);

    RsGpuParticleFragOutput o;
    o.outScreenEmission = float4(0.0, 0.0, 0.0, 0.0);
    if (isAdditive)
    {
        const float3 hotRgb = lerp(baseRgb, lerp(baseRgb, float3(1.0, 0.97, 0.90), 0.50), coreHotness);
        o.outColor = float4(min(hotRgb * (additiveGain * alpha), (float3)32000.0), 0.0);
    }
    else
    {
        const float3 litRgb = selfLit
            ? baseRgb * (0.85 * sceneExposure + surfaceEmisGain)
            : (baseRgb * lightFactor + baseRgb * surfaceEmisGain);
        o.outColor = float4(min(litRgb, (float3)32000.0), alpha);
    }
    return o;
}
