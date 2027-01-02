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
// Shared G-buffer write helpers for the tile-classified compute primary shading passes
// (CmPrimaryShadeFast / CmPrimaryShadeComplex), keeping 1-to-1 parity with RtRaygenPrimary.

#ifndef PRIMARY_SHADE_COMMON_HLSLI_
#define PRIMARY_SHADE_COMMON_HLSLI_

#include "Q2Fog.hlsli"
#include "Q2Asvgf.hlsli"
#include "SkyMotion.hlsli"

float2 primaryGetMotionVectorForUpscaler(const float2 motionCurToPrev)
{
    return motionCurToPrev;
}

bool primaryNeedLegacyGi()
{
    return (globalUniform.finalGatherParams.x == 0u) ||
           ((globalUniform.debugShowFlags & (1u << 19)) != 0u);
}

bool primaryNeedGradient()
{
    return (globalUniform.fltEnable.x >= 0.5) && (globalUniform.fltEnable.y < 0.5);
}

bool primaryNeedReflRefr()
{
    return ((globalUniform.sceneFeatureParams.x & SCENE_FEATURE_HAS_REFL_REFR) != 0u) ||
           primaryNeedGradient() || primaryNeedLegacyGi();
}

bool primaryNeedGodRays()
{
    return (globalUniform.sceneFeatureParams.x &
            (SCENE_FEATURE_HAS_GOD_RAYS | SCENE_FEATURE_HAS_WATER_OR_ACID |
             SCENE_FEATURE_HAS_REFL_REFR)) != 0u;
}

uint primaryHitReflRefrClass(const ShHitInfo h)
{
    if (globalUniform.reflectRefractMaxDepth == 0u)
    {
        return 0u;
    }
    if (globalUniform.reflRefrEarlyOut == 0u)
    {
        return 2u;
    }
    const uint primaryFlags = h.geometryInstanceFlags;
    const bool isWaterOrAcid = (primaryFlags & (GEOM_INST_FLAG_MEDIA_TYPE_WATER | GEOM_INST_FLAG_MEDIA_TYPE_ACID)) != 0u;
    const bool isGlass = (primaryFlags & GEOM_INST_FLAG_MEDIA_TYPE_GLASS) != 0u;
    const bool isPortal = isPortalFromFlags(primaryFlags) && h.portalIndex != PORTAL_INDEX_NONE;
    if (isGlass || isPortal)
    {
        return 2u;
    }
    if (isWaterOrAcid)
    {
        if (globalUniform.cameraMediaType != MEDIA_TYPE_VACUUM)
        {
            return 2u;
        }
        const float3 worldUp = safeNormalize(globalUniform.worldUpVector.xyz);
        return (abs(dot(h.normalGeom, worldUp)) >= 0.55) ? 1u : 2u;
    }
    if ((primaryFlags & GEOM_INST_FLAG_REFLECT) != 0u)
    {
        const float quantizedRoughness = floor(saturate(h.roughness) * 255.0 + 0.5) / 255.0;
        return (quantizedRoughness < globalUniform.minRoughness) ? 2u : 0u;
    }
    return 0u;
}

bool primaryHitNeedsReflRefr(const ShHitInfo h)
{
    return primaryHitReflRefrClass(h) != 0u;
}

float2 rtGlassPaneNormalOctCompute(float3 normal)
{
    normal /= max(abs(normal.x) + abs(normal.y) + abs(normal.z), 0.001);
    float2 oct = normal.xy;
    if (normal.z < 0.0)
    {
        oct = (1.0 - abs(oct.yx)) * float2(oct.x >= 0.0 ? 1.0 : -1.0, oct.y >= 0.0 ? 1.0 : -1.0);
    }
    return oct;
}

void storeQ2GBufferCompute(
    const int2 pix,
    const float3 baseColor,
    float transparency,
    const float2 glassParams,
    const float3 glassColor,
    const float4 subsurface,
    float metallic,
    float roughness,
    float depth,
    float halfConeAngle,
    float distToLight,
    const float3 transparentColor,
    float transparentAlpha,
    const float4 fogAccum,
    const uint cluster)
{
    if (globalUniform.coreQ2RTX == 0)
    {
        return;
    }

    const uint sceneFeatures = globalUniform.sceneFeatureParams.x;
    const bool needLegacyGi = primaryNeedLegacyGi();
    const bool needGradient = primaryNeedGradient();
    const bool needReflRefr = primaryNeedReflRefr();
    const bool needSss = (sceneFeatures & SCENE_FEATURE_HAS_SUBSURFACE) != 0u;
    const bool needFogVolumes = (sceneFeatures & (SCENE_FEATURE_HAS_FOG_VOLUMES |
                                                  SCENE_FEATURE_HAS_WATER_OR_ACID)) != 0u;
    const bool needGodRays = primaryNeedGodRays();

    framebufQ2ViewDepth[pix] = (float4)depth;
    if (needReflRefr)
    {
        framebufQ2BaseColor[pix] = float4(baseColor, transparency);
        framebufQ2Metallic[pix] = float4(metallic, roughness, glassColor.g, glassColor.b);
        framebufQ2BounceThroughput[pix] = float4(glassParams, glassColor.r, halfConeAngle);
    }
    if (needSss)
    {
        framebufQ2Subsurface[pix] = subsurface;
    }
    if (needReflRefr)
    {
        framebufQ2Transparent[pix] = float4(transparentColor, transparentAlpha);
    }
    if (needGodRays)
    {
        framebufQ2GodRaysThroughputDist[pix] = float4(1.0, 1.0, 1.0, distToLight);
    }
    if (needGradient)
    {
        framebufQ2RngSeed[pix] = (uint4)getRandomSeed(pix, globalUniform.frameId);
    }
    if (needFogVolumes)
    {
        framebufQ2FogAccum[pix] = fogAccum;
    }
    framebufQ2Cluster[pix] = (uint4)packQ2Cluster(cluster);
}

// Sky / miss write path matching storeSky() for primary rays. Does NOT overwrite g_occluderDepth
// because CmPrimaryVisTrace already wrote exact sky-brush hit distance (or rayLength * 2 on miss).
void storeSkyPrimaryCompute(
    const int2 pix,
    const float3 rayDir,
    bool calculateSkyAndStoreToAlbedo,
    const float3 throughput,
    float firstHitDepthNDC,
    const float4 fogAccum)
{
    const int2 regPix = getRegularPixFromCheckerboardPix(pix);
    framebufIsSky[pix] = (uint4)1;

    const float3 albedo = calculateSkyAndStoreToAlbedo
        ? getSkyPrimary(rayDir)
        : framebufAlbedo[regPix].rgb;
    framebufAlbedo[regPix] = float4(albedo, 0.0);

    storeQ2GBufferCompute(
        pix, albedo, 1.0, (float2)0.0, (float3)1.0, (float4)0.0,
        0.0, 1.0, globalUniform.rayLength * 2.0, 0.0, globalUniform.rayLength * 2.0,
        albedo, 1.0, fogAccum, ~0u);

    float2 m = getMotionForInfinitePoint(rayDir);
    if (globalUniform.skyType == SKY_TYPE_PROCEDURAL && globalUniform.cloudLayerMotion.w > 0.0)
    {
        const float cloudTrans = renderCubemapEnv.SampleLevel(renderCubemapEnv_Sampler, rayDir, 0.0).a;
        const float cloudCover = smoothstep(0.02, 0.30, 1.0 - saturate(cloudTrans));
        const float discShare = renderCubemap.SampleLevel(renderCubemap_Sampler, rayDir, 0.0).a;
        m = lerp(m, getMotionForCloudLayer(rayDir, m), discShare * cloudCover);
    }

    imageStoreNormal(pix, (float3)0.0);
    imageStoreNormalGeometry(pix, (float3)0.0);
    framebufMetallicRoughness[pix] = (float4)0.0;
    framebufMotion[pix] = float4(m, 0.0, 0.0);
    framebufSurfacePosition[pix] = (float4)SURFACE_POSITION_INCORRECT;
    framebufVisibilityBuffer[pix] = uint4(UINT32_MAX, UINT32_MAX, 0u, 0u);
    framebufViewDirection[pix] = float4(rayDir, 0.0);
    imageStoreScreenEmisRT(regPix, (float3)0.0);
    if ((globalUniform.sceneFeatureParams.x &
         (SCENE_FEATURE_HAS_FOG_VOLUMES | SCENE_FEATURE_HAS_WATER_OR_ACID)) != 0u)
    {
        imageStoreAcidFogRT(regPix, (float3)0.0);
    }
    framebufPrimaryToReflRefr[pix] = uint4(0u, packPrimaryPortalAndEmis(PORTAL_INDEX_NONE, 0u), 0u, 0u);
    framebufDepthGrad[pix] = (float4)0.0;
    framebufDepthNdc[regPix] = (float4)clamp(firstHitDepthNDC, 0.0, 1.0);
    framebufMotionDlss[regPix] = float4(primaryGetMotionVectorForUpscaler(m), 0.0, 0.0);
    framebufThroughput[pix] = float4(throughput, 0.0);
}

void storeHitPrimaryCompute(
    const int2 regularPix,
    const int2 pix,
    const ShPayload primaryPayload,
    const ShHitInfo h,
    const float3 cameraRayDir,
    const float3 cameraRayDirAX,
    const float2 motionCurToPrev,
    const float motionDepthLinearCurToPrev,
    const float3 gradDepth,
    const float firstHitDepthNDC,
    const float firstHitDepthLinear,
    const float screenEmission,
    const uint emissionBlendCode,
    const float pomRayDist,
    const float4 q2FogAccum)
{
    const int2 regPix = getRegularPixFromCheckerboardPix(pix);
    const uint currentRayMedia = globalUniform.cameraMediaType;
    const float3 throughput = getMediaTransmittance(currentRayMedia, firstHitDepthLinear);

    framebufIsSky[pix] = (uint4)0;
    framebufAlbedo[regPix] = float4(h.albedo, h.cavityOcclusion);
    imageStoreScreenEmisRT(
        regPix,
        max((globalUniform.debugShowFlags & DEBUG_SHOW_FLAG_LUMA) != 0
                ? ((float3)screenEmission + h.vertexEmission)
                : (h.albedo * screenEmission + h.vertexEmission) * throughput,
            (float3)0.0));
    if ((globalUniform.sceneFeatureParams.x &
         (SCENE_FEATURE_HAS_FOG_VOLUMES | SCENE_FEATURE_HAS_WATER_OR_ACID)) != 0u)
    {
        imageStoreAcidFogRT(
            regPix,
            max(getGlowingMediaFog(currentRayMedia, firstHitDepthLinear), (float3)0.0));
    }
    imageStoreNormal(pix, h.normal);
    imageStoreNormalGeometry(pix, h.normalGeom);
    framebufMetallicRoughness[pix] = float4(h.metallic, h.roughness, 0.0, 0.0);
    const float depthGrad = (globalUniform.q2DepthGradMode != 0u)
        ? (1.0 / max(Q2_DEPTH_GRAD_MIN_STEP, gradDepth.z))
        : length(gradDepth.xy);
    framebufDepthGrad[pix] = (float4)depthGrad;
    framebufMotion[pix] = float4(motionCurToPrev, motionDepthLinearCurToPrev, pomRayDist);
    framebufSurfacePosition[pix] = float4(h.hitPosition, asfloat(h.instCustomIndex));
    framebufViewDirection[pix] = float4(cameraRayDir, 0.0);
    framebufThroughput[pix] = float4(throughput, 0.0);
    framebufPrimaryToReflRefr[pix] = uint4(h.geometryInstanceFlags, packPrimaryPortalAndEmis(h.portalIndex, emissionBlendCode), 0u, 0u);
    framebufDepthNdc[regPix] = (float4)clamp(firstHitDepthNDC, 0.0, 1.0);
    framebufMotionDlss[regPix] = float4(primaryGetMotionVectorForUpscaler(motionCurToPrev), 0.0, 0.0);

#if defined(DESC_SET_OCCLUDER_DEPTH)
    g_occluderDepth[regularPix] = firstHitDepthLinear;
#endif

    storeQ2GBufferCompute(
        pix, h.albedo, h.transparency, h.glassParams, h.glassColor, h.subsurface,
        h.metallic, h.roughness, firstHitDepthLinear, 0.5 * length(cameraRayDir - cameraRayDirAX),
        firstHitDepthLinear, (float3)0.0, 0.0, q2FogAccum, h.cluster);
}

#endif // PRIMARY_SHADE_COMMON_HLSLI_
