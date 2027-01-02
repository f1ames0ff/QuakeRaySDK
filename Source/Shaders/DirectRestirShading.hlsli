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
// What the two direct-light raygens (RtRaygenDirectInitial.rgen and RtRaygenDirect.rgen) must
// compute identically: the gradient-pixel surface fix-up, the light sample a pixel shades for a
// given light index (same random numbers in both dispatches, so the canonical shadow test of the
// first is valid for the final shading of the second), the facing test that decides whether a
// shadow ray is needed at all, and the screen-space contact march.
//
// Needs RaygenCommon.hlsli, Q2LightLists.hlsli and RestirSampling.hlsli included before it.

#ifndef DIRECT_RESTIR_SHADING_HLSLI_
#define DIRECT_RESTIR_SHADING_HLSLI_

#define Q2_RNG_LIGHT_POINT 208
#define Q2_RNG_SUN_DISK 212
#define Q2_RNG_LIGHT_MEMBER 216

// A gradient pixel shades frame t-1's sample position, so it takes that position's geometric
// normal as well; returns whether the pixel is a gradient sample.
bool q2DirectApplyGradientSurface(const int2 pix, inout Surface surf)
{
    const bool isGradient = q2GetIsGradient(pix);
    if (!isGradient)
    {
        return false;
    }

    const int2 gradResolution = int2(int(globalUniform.renderWidth), int(globalUniform.renderHeight));
    if (q2InGradBounds(pix, gradResolution.x, gradResolution.y))
    {
        const uint gradWord = framebufQ2GradSmplPos_Sampled.Load(int3(pix / Q2_GRAD_DWN, 0)).r;
        if ((gradWord & (1u << 31)) != 0u)
        {
            const int2 prevCheckerPix = clamp(
                int2(int((gradWord >> 6u) & 0xFFFu), int((gradWord >> 18u) & 0xFFFu)),
                int2(0, 0), gradResolution - int2(1, 1));
            surf.normalGeom = texelFetchNormalGeometry_Prev(prevCheckerPix);
        }
    }
    return true;
}

// Lightweight current-frame surface load for Pass 1 (initial + canonical visibility + temporal):
// omits albedo, emission and specularColor, which Pass 1 never reads.
Surface q2DirectFetchMinimalSurface(const int2 pix, out float outMetallic)
{
    Surface s = (Surface)0;
    outMetallic = 0.0;
    s.isSky = isSkyPix(pix);
    if (s.isSky)
    {
        return s;
    }

    const float4 posEnc = framebufSurfacePosition_Sampled.Load(int3(pix, 0));
    s.position = posEnc.xyz;
    s.instCustomIndex = asuint(posEnc.a);
    const float2 mr = framebufMetallicRoughness_Sampled.Load(int3(pix, 0)).xy;
    outMetallic = mr.x;
    s.roughness = mr.y;
    s.normalGeom = texelFetchNormalGeometry(pix);
    s.normal = texelFetchNormal(pix);
    s.toViewerDir = -framebufViewDirection.Load(pix).xyz;
    s.cluster = unpackQ2Cluster(framebufQ2Cluster_Sampled.Load(int3(pix, 0)).r);
    const float pomRayDist = framebufMotion_Sampled.Load(int3(pix, 0)).w;
    s.position = applyPomTangentPositionOffset(s.position, s.normalGeom, s.toViewerDir, pomRayDist);
    return s;
}

Q2RestirShadeParams q2DirectPixelShadeParams(const Surface surf, const float metallic,
                                            const bool allowBackFace)
{
    return q2MakeRestirShadeParamsFull(surf, metallic, surf.toViewerDir, surf.cluster,
                                       allowBackFace);
}

bool q2DirectUsesSampleSeed(const uint lightIndex)
{
    if (QR_DIRECT_SPEC_AREA_LIGHTS == 0u || q2RestirIsSun(lightIndex))
    {
        return false;
    }

    const uint lightType = lightSources[lightIndex].lightType;
    return lightType == LIGHT_TYPE_TEXTURED_AREA || lightType == LIGHT_TYPE_DTAL_GROUP;
}

uint q2DirectEffectiveSeed(const uint lightIndex, const uint sampleSeed16, const uint pixelSeed)
{
    if (q2DirectUsesSampleSeed(lightIndex))
    {
        return q2RestirExpandSeed16(sampleSeed16);
    }
    return pixelSeed;
}

// The light sample this pixel shades for 'lightIndex' (the sun's disk point for the directional
// slot). Deterministic per pixel and frame: both dispatches draw the same point.
LightSample q2DirectLightSample(const uint lightIndex, const uint sampleSeed16, const Surface surf,
                                const bool allowBackFace, const uint pixelSeed, out float memberPdf)
{
    memberPdf = 1.0;

    if (q2RestirIsSun(lightIndex))
    {
        const DirectionalLight sun = decodeAsDirectionalLight(lightSources[LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET]);
        const float2 sunRnd = rnd16_2(pixelSeed, Q2_RNG_SUN_DISK) * 0.99;
        return sampleDirectionalLight(sun, surf.position, sunRnd);
    }

    const ShLightEncoded encoded = lightSources[lightIndex];
    const uint effectiveSeed = q2DirectEffectiveSeed(lightIndex, sampleSeed16, pixelSeed);
    return sampleLightDirectRis(encoded, surf.position, surf.normal, surf.normalGeom,
                                true, allowBackFace, effectiveSeed, 0u, memberPdf);
}

// Whether a shadow ray toward the sample is needed at all: the same front-face test
// traceLightVisibility/traceSunVisibility apply, plus the cluster sky visibility for the sun.
bool q2DirectLightFacing(const Surface surf, const LightSample light, const bool isSun)
{
    const float3 l = safeNormalize(light.position - surf.position);
    if (!(dot(surf.normal, l) > 0.0 && dot(surf.normalGeom, l) > 0.0))
    {
        return false;
    }

    return !isSun || q2ClusterSeesSky(surf.cluster);
}

// The shadow ray of a facing sample without atomic ray-stats update (for wave-batched compute paths).
float3 q2DirectTraceLightNoStats(const Surface surf, const LightSample light, const uint lightIndex)
{
    return traceVisibility(surf, light.position, lightIndex);
}

// The shadow ray of a facing sample (without the cloud term, which is not a ray).
float3 q2DirectTraceLight(const Surface surf, const LightSample light, const uint lightIndex)
{
    rayStatsAdd(RAY_STATS_CATEGORY_SHADOW_DIRECT, 1);
    return traceVisibility(surf, light.position, lightIndex);
}

float traceScreenContactShadow(
    const int2 cbPix,
    const uint instCustomIndex,
    const float3 currGeoNorm,
    const float3 lightDir,
    const float lightDist)
{
    if (globalUniform.ssdoParams.x <= 0.5 ||
        (instCustomIndex & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u ||
        dot(currGeoNorm, lightDir) <= 0.02)
    {
        return 1.0;
    }

    const float maxContactLen = clamp(globalUniform.ssdoParams.z * 0.30, 0.03, 0.16);
    const float marchLen = min(maxContactLen, lightDist * 0.85);
    if (marchLen <= 0.004)
    {
        return 1.0;
    }

    const float depthCurr = framebufQ2ViewDepth_Sampled.Load(int3(cbPix, 0)).r;
    const uint perfTier = q2GetPerfTier();
    if (perfTier >= 1u && depthCurr > ((perfTier >= 2u) ? 10.0 : 18.0))
    {
        return 1.0;
    }
    const float throughputA = framebufThroughput_Sampled.Load(int3(cbPix, 0)).a;
    if (!(depthCurr > 0.0 && depthCurr <= globalUniform.rayLength) || throughputA > 0.5)
    {
        return 1.0;
    }

    const float pixelAngle = max(globalUniform.cameraRayConeSpreadAngle, 5e-4);
    if (marchLen < depthCurr * pixelAngle * 1.25)
    {
        return 1.0;
    }

    const int2 originRegPix = getRegularPixFromCheckerboardPix(cbPix);
    const float3 camPos = globalUniform.cameraPosition.xyz;
    const float3 primaryRayDir = safeNormalize(getRayDir(getPixelUVWithJitter(originRegPix)));
    const float3 toCam = -primaryRayDir;
    const float3 pomOrigin = camPos + primaryRayDir * depthCurr;

    const float cosView = max(abs(dot(currGeoNorm, toCam)), 0.12);
    const float maxThickness = max(marchLen * 0.85, 0.035);
    const float occStrength = saturate(globalUniform.ssdoParams.y * 0.75);
    const float minContactVis = 1.0 - occStrength + 1e-3;
    const float2 renderSize = float2(float(globalUniform.renderWidth), float(globalUniform.renderHeight));
    const float2 jitter = float2(globalUniform.jitterX, globalUniform.jitterY);

    const int numSteps = (perfTier >= 2u) ? 2 : ((perfTier == 1u) ? 3 : 5);
    const float invSteps = 1.0 / float(numSteps);

    // View and projection are linear over the contact ray: hoist all matrix multiplies out of the
    // contact march and step linearly in view/clip space.
    const float4 viewOrigin = mul(globalUniform.view, float4(pomOrigin, 1.0));
    const float4 viewStep = mul(globalUniform.view, float4(lightDir * (marchLen * invSteps), 0.0));
    const float4 clipOrigin = mul(globalUniform.projection, viewOrigin);
    const float4 clipStep = mul(globalUniform.projection, viewStep);
    float4 sampleView = viewOrigin + viewStep * 0.5;
    float4 clip = clipOrigin + clipStep * 0.5;

    float contactVis = 1.0;
    for (int step = 0; step < numSteps; step++)
    {
        if (sampleView.z >= -1e-4 || abs(clip.w) <= 1e-4)
        {
            break;
        }

        const float2 uv = (clip.xy / clip.w) * 0.5 + 0.5;
        if (any(uv <= 0.0) || any(uv >= 1.0))
        {
            break;
        }

        const int2 tapReg = int2(floor(uv * renderSize - jitter));
        if (tapReg.x < 0 || tapReg.y < 0 ||
            tapReg.x >= int(globalUniform.renderWidth) || tapReg.y >= int(globalUniform.renderHeight))
        {
            break;
        }

        if (!all(tapReg == originRegPix))
        {
            const int2 tapCb = getCheckerboardPix(tapReg);
            const float sceneDepth = framebufQ2ViewDepth_Sampled.Load(int3(tapCb, 0)).r;
            if (sceneDepth > 0.0 && sceneDepth <= globalUniform.rayLength)
            {
                const float sampleDepth = length(sampleView.xyz);
                const float depthBias = 0.0015 + sampleDepth * pixelAngle * (1.15 / cosView);
                const float depthDiff = sampleDepth - sceneDepth;
                if (depthDiff > depthBias && depthDiff < maxThickness)
                {
                    const float tNorm = (float(step) + 0.5) * invSteps;
                    const float stepOcc =
                        saturate((depthDiff - depthBias) / max(0.005, depthBias * 0.5)) *
                        saturate(1.0 - tNorm * 0.30);
                    contactVis = min(contactVis, 1.0 - stepOcc * occStrength);
                    if (contactVis <= minContactVis)
                    {
                        break;
                    }
                }
            }
        }

        sampleView += viewStep;
        clip += clipStep;
    }

    return contactVis;
}

#endif
