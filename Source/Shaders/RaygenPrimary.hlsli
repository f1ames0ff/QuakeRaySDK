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

#ifndef RAYGEN_PRIMARY_HLSLI_
#define RAYGEN_PRIMARY_HLSLI_




#if defined(RAYGEN_PRIMARY_SHADER) && defined(RAYGEN_REFL_REFR_SHADER)
    #error Only one of RAYGEN_PRIMARY_SHADER and RAYGEN_REFL_REFR_SHADER must be defined
#endif
#if !defined(RAYGEN_PRIMARY_SHADER) && !defined(RAYGEN_REFL_REFR_SHADER) && !defined(Q2_REFL_REFR_SHADER)
    #error RAYGEN_PRIMARY_SHADER, RAYGEN_REFL_REFR_SHADER or Q2_REFL_REFR_SHADER must be defined
#endif
#ifndef MATERIAL_MAX_ALBEDO_LAYERS
    #error MATERIAL_MAX_ALBEDO_LAYERS is not defined
#endif



#define DESC_SET_TLAS 0
#define DESC_SET_FRAMEBUFFERS 1
#define DESC_SET_GLOBAL_UNIFORM 2
#define DESC_SET_VERTEX_DATA 3
#define DESC_SET_TEXTURES 4
#define DESC_SET_RANDOM 5
#define DESC_SET_LIGHT_SOURCES 6
#define DESC_SET_CUBEMAPS 7
#define DESC_SET_RENDER_CUBEMAP 8
#define DESC_SET_PORTALS 9
#define DESC_SET_RAY_STATS 11
#define DESC_SET_SURFACE_STAINS 12
#define LIGHT_SAMPLE_METHOD (LIGHT_SAMPLE_METHOD_NONE)

#ifndef RAYGEN_PRIMARY_ENTRY_ATTR
    #define RAYGEN_PRIMARY_ENTRY_ATTR [shader("raygeneration")]
    #define DESC_SET_LIQUID_WAVES 13
    #define DESC_SET_OCCLUDER_DEPTH 14
#endif

#include "ShaderCommonHLSLFunc.hlsli"
#include "RaygenCommon.hlsli"
#include "Q2Fog.hlsli"
#include "Q2Asvgf.hlsli"
#define SMOKE_RAY_STATS_SET DESC_SET_RAY_STATS
#include "ParticleProxies.hlsli"
#include "GlassPaint.hlsli"
#include "SurfaceStains.hlsli"
#include "LiquidWaves.hlsli"

#if defined(DESC_SET_OCCLUDER_DEPTH)
[[vk::binding(0, DESC_SET_OCCLUDER_DEPTH), vk::image_format("r32f")]] RWTexture2D<float> g_occluderDepth;
#endif

float q2ComputePayloadHitDistance(const ShPayload pl, const float3 rayOrigin)
{
    int instanceId, instCustomIndex;
    int geomIndex, primIndex;
    unpackInstanceIdAndCustomIndex(pl.instIdAndIndex, instanceId, instCustomIndex);
    unpackGeometryAndPrimitiveIndex(pl.geomAndPrimIndex, geomIndex, primIndex);

    const int globalGeometryIndex = getGeometryIndex(instanceId, instCustomIndex, geomIndex);
    const float3x3 positions = getOnlyCurPositions(globalGeometryIndex, instCustomIndex, primIndex);
    const float3 baryCoords = float3(1.0f - pl.baryCoords.x - pl.baryCoords.y, pl.baryCoords.x, pl.baryCoords.y);
    const float3 hitPos = mul(positions, baryCoords);
    return length(hitPos - rayOrigin);
}

#if defined(DESC_SET_LIQUID_WAVES)
void applyLavaLiquidWaves(inout ShHitInfo h, const float footprint)
{
    const uint mediaMask = GEOM_INST_FLAG_MEDIA_TYPE_WATER |
                           GEOM_INST_FLAG_MEDIA_TYPE_ACID |
                           GEOM_INST_FLAG_MEDIA_TYPE_GLASS |
                           GEOM_INST_FLAG_PORTAL;
    if ((h.geometryInstanceFlags & GEOM_INST_FLAG_TURB_WARP) == 0u ||
        (h.geometryInstanceFlags & mediaMask) != 0u)
    {
        return;
    }

    const float3 toCam = safeNormalize(globalUniform.cameraPosition.xyz - h.hitPosition);
    if (dot(h.normalGeom, toCam) < -0.15)
    {
        h.normalGeom = -h.normalGeom;
        h.normal = -h.normal;
    }

    const float3 lwUp = safeNormalize(globalUniform.worldUpVector.xyz);
    const float upDot = dot(h.normalGeom, lwUp);
    if (abs(upDot) < 0.55)
    {
        return;
    }

    float lwH;
    float2 lwGrad;
    float2 lwHighGrad;
    float lwFoam;
    float lwCrest;
    uint lwMed;
    if (!sampleLiquidWaveField(h.hitPosition, lwUp, max(footprint, 0.02),
                               lwH, lwGrad, lwHighGrad, lwFoam, lwCrest, lwMed))
    {
        return;
    }

    float3 lwAx;
    float3 lwAy;
    buildLiquidWaveBasis(lwUp, lwAx, lwAy);
    const float upSign = (upDot >= 0.0) ? 1.0 : -1.0;
    const float2 clampedHi = clamp(lwHighGrad, (float2)(-1.8), (float2)(1.8));
    const float2 clampedMacro = clamp(lwGrad, (float2)(-1.8), (float2)(1.8));
    const float2 combinedGrad = clampedHi * 0.95 + clampedMacro * 0.45;
    const float3 perturbed = safeNormalize(h.normal - upSign * (lwAx * combinedGrad.x + lwAy * combinedGrad.y));
    if (dot(perturbed, h.normalGeom) > 0.1)
    {
        h.normal = perturbed;
    }

    const float nDotV = dot(h.normal, toCam);
    if (nDotV < 0.05)
    {
        h.normal = safeNormalize(h.normal + toCam * (0.05 - nDotV));
    }

    if (globalUniform.fixedAlbedo.x == 0.0)
    {
        const float2 camHoriz = float2(dot(toCam, lwAx), dot(toCam, lwAy));
        const float camHorizLen = length(camHoriz);
        const float2 camDir2 = (camHorizLen > 1e-4) ? (camHoriz / camHorizLen) : float2(0.0, 0.0);
        const float slopeDir = dot(clampedMacro, camDir2);
        const float heightNorm = clamp(lwH / 0.14, -1.5, 1.5);
        const float waveSignal = slopeDir * 0.90 + heightNorm * 0.85;
        const float waveShade = (waveSignal < 0.0)
            ? max(exp(waveSignal * 1.45), 0.22)
            : min(1.0 + waveSignal * 0.22, 1.22);
        h.albedo *= waveShade;
        const float waveActivity = saturate(abs(lwH) / 0.08 + length(clampedMacro) * 0.85);
        h.roughness = lerp(h.roughness, min(h.roughness, 0.22), waveActivity * 0.85);
        const float ridge = smoothstep(0.28, 0.92, lwCrest);
        h.vertexEmission += float3(0.42, 0.085, 0.008) * (ridge * ridge);
    }
}
#endif

#if defined(Q2_REFL_REFR_SHADER)

/* Defined in RayClearance.hlsli, which only the Q2 reflect/refract raygen
   includes: its ray query must not reach the modules that do not use it. */
float traceClearance(float3 origin, float3 direction, float maxDistance, uint cullMask);
bool hasClearanceBlocker(float3 origin, float3 direction, float tMin, float maxDistance, uint cullMask);

#include "WaterMaterial.hlsli"

#define GLASS_ROUGHNESS_MAX_ANGLE 0.35

/* One GGX micro-normal of a pane for the view direction v, in world space: */
/* roughness is the microfacet distribution the ray leaves along. */
float3 sampleRoughNormal(float3 n, float3 v, float alpha, float2 u)
{
    const float3x3 basis = getONB(n);
    float oneOverPdf;
    const float3 m = sampleGGXVNDF(mul(transpose(basis), v), alpha, u.x, u.y, oneOverPdf);

    return normalize(mul(basis, m));
}

void prepareSeamSafeReflRefrLaunch(
    const float3 hitPosition,
    const float3 geomN,
    const float3 inDir,
    const float3 outDir,
    const float prevSegmentLen,
    const bool isRefraction,
    const bool crossInterface,
    const uint fullMask,
    out float3 launchOrigin,
    out uint launchMask,
    out float launchTMin)
{
    const float unitScale = globalUniform.sceneUnitsPerHostUnit;
    const float baseTMin = 2.5e-5 * unitScale;
    const float pullback = min(2.5e-4 * unitScale, prevSegmentLen * 0.25);
    const float3 safeOrigin = hitPosition - inDir * pullback;
    const uint opaqueMask = fullMask & (~INSTANCE_MASK_REFRACT);

    launchMask = fullMask;
    launchTMin = baseTMin;

    if (isRefraction && crossInterface)
    {
        const float hAbove = max(dot(safeOrigin - hitPosition, geomN), 0.0);
        const float cosExit = max(-dot(outDir, geomN), 0.05);
        const float tCross = (hAbove + baseTMin) / cosExit;

        if (hasClearanceBlocker(safeOrigin, outDir, 0.0, tCross + 2.0 * baseTMin, opaqueMask))
        {
            launchOrigin = safeOrigin;
            launchMask = opaqueMask;
            launchTMin = 0.0;
        }
        else
        {
            launchOrigin = safeOrigin + outDir * tCross;
        }
    }
    else
    {
        launchOrigin = safeOrigin;
        if (hasClearanceBlocker(safeOrigin, outDir, 0.0, 2.0 * baseTMin, opaqueMask))
        {
            launchMask = opaqueMask;
            launchTMin = 0.0;
        }
    }
}

#endif

float2 getMotionVectorForUpscaler(const float2 motionCurToPrev)
{
    return motionCurToPrev;
}

#include "SkyMotion.hlsli"

bool q2NeedLegacyGi()
{
    return (globalUniform.finalGatherParams.x == 0u) ||
           ((globalUniform.debugShowFlags & (1u << 19)) != 0u);
}

bool q2NeedGradient()
{
    return (globalUniform.fltEnable.x >= 0.5) && (globalUniform.fltEnable.y < 0.5);
}

bool q2NeedReflRefr()
{
    return ((globalUniform.sceneFeatureParams.x & SCENE_FEATURE_HAS_REFL_REFR) != 0u) ||
           q2NeedGradient() || q2NeedLegacyGi();
}

bool q2NeedGodRays()
{
    return (globalUniform.sceneFeatureParams.x &
            (SCENE_FEATURE_HAS_GOD_RAYS | SCENE_FEATURE_HAS_WATER_OR_ACID |
             SCENE_FEATURE_HAS_REFL_REFR)) != 0u;
}

void storeQ2GBuffer(
    const int2 pix,
    const float3 baseColor, float transparency, const float2 glassParams, const float3 glassColor,
    const float4 subsurface,
    float metallic, float roughness,
    float depth,
    float halfConeAngle, float distToLight,
    const float3 transparentColor, float transparentAlpha,
    const float4 fogAccum,
    const uint cluster)
{
    if (globalUniform.coreQ2RTX == 0)
    {
        return;
    }

    const uint sceneFeatures = globalUniform.sceneFeatureParams.x;
    const bool needLegacyGi = q2NeedLegacyGi();
    const bool needGradient = q2NeedGradient();
    const bool needReflRefr = q2NeedReflRefr();
    const bool needSss = (sceneFeatures & SCENE_FEATURE_HAS_SUBSURFACE) != 0u;
    const bool needFogVolumes = (sceneFeatures & (SCENE_FEATURE_HAS_FOG_VOLUMES |
                                                  SCENE_FEATURE_HAS_WATER_OR_ACID)) != 0u;
    const bool needGodRays = q2NeedGodRays();

    framebufQ2ViewDepth[pix]                = (float4)depth;
    if (needReflRefr)
    {
        framebufQ2BaseColor[pix]            = float4(baseColor, transparency);
        /* The metallic buffer's free tail and the bounce throughput's third channel carry the
           pane's glass colour to the reflect/refract pass, which reads it back for the tint. */
        framebufQ2Metallic[pix]             = float4(metallic, roughness, glassColor.g, glassColor.b);
        framebufQ2BounceThroughput[pix]     = float4(glassParams, glassColor.r, halfConeAngle);
    }
    if (needSss)
    {
        framebufQ2Subsurface[pix]           = subsurface;
    }
    framebufQ2Transparent[pix]              = float4(transparentColor, transparentAlpha);
    if (needGodRays)
    {
        framebufQ2GodRaysThroughputDist[pix] = float4(1.0, 1.0, 1.0, distToLight);
    }
    if (needGradient)
    {
        framebufQ2RngSeed[pix]              = (uint4)getRandomSeed(pix, globalUniform.frameId);
    }
    if (needFogVolumes)
    {
        framebufQ2FogAccum[pix]             = fogAccum;
    }
    framebufQ2Cluster[pix]                  = (uint4)cluster;
}

#if !defined(RAYGEN_PRIMARY_SHADER)
float3x3 makeHouseholderReflection(const float3 n)
{
    return float3x3(
        1.0 - 2.0 * n.x * n.x, -2.0 * n.x * n.y,       -2.0 * n.x * n.z,
        -2.0 * n.y * n.x,       1.0 - 2.0 * n.y * n.y, -2.0 * n.y * n.z,
        -2.0 * n.z * n.x,      -2.0 * n.z * n.y,        1.0 - 2.0 * n.z * n.z);
}

float3 getPrimaryHitDeltaCurToPrev(const int2 pix, const float3 hitPosition,
                                   const uint instCustomIndex, const float3 cameraRayDir)
{
    if ((instCustomIndex & (uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC) | SURFACE_FLAG_MOVABLE)) == 0u)
    {
        return (float3)0.0;
    }
    int vInstId, vCustomIdx, vGeomIdx, vPrimIdx;
    float2 vBary;
    unpackVisibilityBufferRay(framebufVisibilityBuffer.Load(pix),
                              globalUniform.cameraPosition.xyz, cameraRayDir,
                              vInstId, vCustomIdx, vGeomIdx, vPrimIdx, vBary);
    const int vGlobalGeomIdx = getGeometryIndex(vInstId, vCustomIdx, vGeomIdx);
    const float3x3 vPrevPos = getOnlyPrevPositions(vGlobalGeomIdx, vCustomIdx, vPrimIdx);
    const float3 vBary3 = float3(1.0 - vBary.x - vBary.y, vBary.x, vBary.y);
    return mul(vPrevPos, vBary3) - hitPosition;
}
#endif

void storeSky(
    const int2 pix, const float3 rayDir, bool calculateSkyAndStoreToAlbedo, const float3 throughput,
#if defined(RAYGEN_PRIMARY_SHADER)
    float firstHitDepthNDC,
#else
    bool wasSplit,
    const float3 motionRayDir,
#endif
    const float4 fogAccum,
    const bool writeQ2GBuffer = true,
    const uint segmentMedia = MEDIA_TYPE_VACUUM )
{
    framebufIsSky[pix] = (uint4)1;

    {
        float3 albedo;

        if (calculateSkyAndStoreToAlbedo)
        {
            albedo = getSkyPrimary(rayDir);
        }
        else
        {
            albedo = framebufAlbedo[getRegularPixFromCheckerboardPix(pix)].rgb;
        }

        framebufAlbedo[getRegularPixFromCheckerboardPix(pix)] = float4(albedo, 0.0);

        if (writeQ2GBuffer)
        {
            storeQ2GBuffer(pix, albedo, 1.0, (float2)0.0, (float3)1.0, (float4)0.0, 0.0, 1.0, globalUniform.rayLength * 2.0, 0.0, globalUniform.rayLength * 2.0, albedo, 1.0, fogAccum, ~0u);
        }
    }

#if defined(RAYGEN_PRIMARY_SHADER)
    float2 m = getMotionForInfinitePoint(rayDir);
    if (globalUniform.skyType == SKY_TYPE_PROCEDURAL && globalUniform.cloudLayerMotion.w > 0.0)
    {
        float cloudTrans = renderCubemapEnv.SampleLevel(renderCubemapEnv_Sampler, rayDir, 0.0).a;
        float cloudCover = smoothstep(0.02, 0.30, 1.0 - saturate(cloudTrans));
        float discShare = renderCubemap.SampleLevel(renderCubemap_Sampler, rayDir, 0.0).a;
        m = lerp(m, getMotionForCloudLayer(rayDir, m), discShare * cloudCover);
    }
#else
    float2 m = getMotionForInfinitePoint(motionRayDir);
#endif

    imageStoreNormal(                       pix, (float3)0.0);
    imageStoreNormalGeometry(               pix, (float3)0.0);
    framebufMetallicRoughness[pix]          = (float4)0.0;
    framebufDepthWorld[pix]                 = (float4)(globalUniform.rayLength * 2.0);
    framebufMotion[pix]                     = float4(m, 0.0, 0.0);
    framebufSurfacePosition[pix]            = (float4)SURFACE_POSITION_INCORRECT;
    framebufVisibilityBuffer[pix]           = uint4(UINT32_MAX, UINT32_MAX, 0u, 0u);
    framebufViewDirection[pix]              = float4(rayDir, 0.0);
    imageStoreScreenEmisRT(getRegularPixFromCheckerboardPix(pix), (float3)0.0);
    imageStoreAcidFogRT(getRegularPixFromCheckerboardPix(pix), (float3)0.0);
#if defined(RAYGEN_PRIMARY_SHADER)
    framebufPrimaryToReflRefr[pix]          = uint4(0, 0, PORTAL_INDEX_NONE, 0);
    framebufDepthGrad[pix]                  = (float4)0.0;
    framebufDepthNdc[getRegularPixFromCheckerboardPix(pix)] = (float4)clamp(firstHitDepthNDC, 0.0, 1.0);
    framebufMotionDlss[getRegularPixFromCheckerboardPix(pix)] = float4(getMotionVectorForUpscaler(m), 0.0, 0.0);
    framebufThroughput[pix]                 = float4(throughput, 0.0);
#else
#if defined(Q2_REFL_REFR_SHADER)
    framebufMotionDlss[getRegularPixFromCheckerboardPix(pix)] = float4(getMotionVectorForUpscaler(m), 0.0, 0.0);
#endif
    framebufThroughput[pix]                 = float4(throughput, (wasSplit ? 1.0 : -1.0) * (1.0 + float(segmentMedia)));
#endif
}

uint getNewRayMedia(int i, uint prevMedia, uint geometryInstanceFlags)
{
    if (i == 0 && globalUniform.cameraMediaType != MEDIA_TYPE_VACUUM)
    {
       return MEDIA_TYPE_VACUUM;
    }

    return getMediaTypeFromFlags(geometryInstanceFlags);
}

float3 getWaterNormal(const RayCone rayCone, const float3 rayDir, const float3 normalGeom, const float3 position, bool wasPortal)
{
    const float3 worldUp = safeNormalize(globalUniform.worldUpVector.xyz);
    const float3x3 basis = getONB(normalGeom);
    float verticality = 1.0 - abs(dot(normalGeom, worldUp));
    float2 baseUV;
    if (verticality < 0.35)
    {
        const float3x3 horizBasis = getONB(worldUp);
        baseUV = float2(dot(position, getColumn(horizBasis, 0)), dot(position, getColumn(horizBasis, 1)));
    }
    else
    {
        baseUV = float2(dot(position, getColumn(basis, 0)), dot(position, getColumn(basis, 1)));
    }

    float2 flowSpeedVertical = 10 * float2(dot(getColumn(basis, 0), worldUp),
                                           dot(getColumn(basis, 1), worldUp));

    float2 flowSpeedHorizontal = (float2)1.0;


    const float uvScale = 0.05 / globalUniform.waterTextureAreaScale;
    float2 speed0 = uvScale * lerp(flowSpeedHorizontal, flowSpeedVertical, verticality) * globalUniform.waterWaveSpeed;
    float2 speed1 = -0.9 * speed0 * lerp(1.0, -0.1, verticality);


    float derivU = globalUniform.waterTextureDerivativesMultiplier * 0.5 * uvScale * getWaterDerivU(rayCone, rayDir, normalGeom);

    if (wasPortal)
    {
        derivU *= 0.1;
    }


    float2 uv0 = uvScale * baseUV + globalUniform.time * speed0;
    float3 n0 = getTextureSampleDerivU(globalUniform.waterNormalTextureIndex, uv0, derivU).xyz;
    n0.xy = n0.xy * 2.0 - (float2)1.0;


    float2 uv1 = 0.8 * uvScale * baseUV + globalUniform.time * speed1;
    float3 n1 = getTextureSampleDerivU(globalUniform.waterNormalTextureIndex, uv1, derivU).xyz;
    n1.xy = n1.xy * 2.0 - (float2)1.0;


    float2 uv2 = 0.1 * (uvScale * baseUV + speed0 * sin(globalUniform.time * 0.5));
    float3 n2 = getTextureSampleDerivU(globalUniform.waterNormalTextureIndex, uv2, derivU).xyz;
    n2.xy = n2.xy * 2.0 - (float2)1.0;


    const float strength = globalUniform.waterWaveStrength;

    const float3 n = normalize(float3(0, 0, 1) + strength * (0.25 * n0 + 0.2 * n1 + 0.1 * n2));
    return mul(basis, n);
}

float3x3 lookAt(const float3 forward, const float3 worldUp)
{
    float3 right = cross(forward, worldUp);
    float3 up = cross(right, forward);

    return transpose(float3x3(right, up, forward));
}

float raygenPrimaryMod(float x, float y)
{
    return x - y * floor(x / y);
}

float3 getPortalNormal(const float3 baseNormal, const float3 inWorldOffset)
{
    if (globalUniform.twirlPortalNormal == 0)
    {
        return -baseNormal;
    }

    float phaseScale = 3;
    float timeScale = 3;
    float waveScale = 0.01;
    float tm = raygenPrimaryMod(timeScale * globalUniform.time, M_PI * 2);

    const float3x3 inLookAt_Plain = lookAt(-baseNormal, globalUniform.worldUpVector.xyz);
    const float2 localOffset_Plain = float2(dot(inWorldOffset, getColumn(inLookAt_Plain, 0)),
                                            dot(inWorldOffset, getColumn(inLookAt_Plain, 1)));

    float distance = length(localOffset_Plain);
    float angle = atan2(localOffset_Plain.y, localOffset_Plain.x);

    float phase = sin(phaseScale * sqrt(distance) + angle + tm) + 1.0;
    phase *= waveScale;
    phase *= clamp(distance / 0.5, 0, 1);

    float3 localN = { phase, phase, 1.0 };

    return mul(inLookAt_Plain, normalize(localN));
}

bool isBackface(const float3 normalGeom, const float3 rayDir)
{
    return dot(normalGeom, -rayDir) < 0.0;
}

float3 getNormal(const float3 position, const float3 normalFromMap, const float3 normalGeom, const RayCone rayCone, const float3 rayDir, bool isWater, bool wasPortal)
{
    if (isWater)
    {
        float3 n = normalGeom;

        if (isBackface(normalGeom, rayDir))
        {
            n *= -1;
        }

        return getWaterNormal(rayCone, rayDir, n, position, wasPortal);
    }
    else
    {
        float3 n = normalFromMap;

        if (isBackface(normalGeom, rayDir))
        {
           n *= -1;
        }

        return normalize(n);
    }
}

#if defined(RAYGEN_PRIMARY_SHADER)
float2 rtGlassPaneNormalOct(float3 normal)
{
    normal /= max(abs(normal.x) + abs(normal.y) + abs(normal.z), 0.001);
    float2 oct = normal.xy;
    if (normal.z < 0.0)
    {
        oct = (1.0 - abs(oct.yx)) * float2(oct.x >= 0.0 ? 1.0 : -1.0, oct.y >= 0.0 ? 1.0 : -1.0);
    }
    return oct;
}

RAYGEN_PRIMARY_ENTRY_ATTR
void main()
{
    const int2 regularPix = (int2)DispatchRaysIndex().xy;
    const int2 pix = getCheckerboardPix(regularPix);
    const float2 inUV = getPixelUVWithJitter(regularPix);

    const float3 cameraOrigin = globalUniform.cameraPosition.xyz;
    const float3 cameraRayDir = getRayDir(inUV);
    const float3 cameraRayDirAX = getRayDirAX(inUV);
    const float3 cameraRayDirAY = getRayDirAY(inUV);

    const uint randomSeed = getRandomSeed(pix, globalUniform.frameId);


    const ShPayload primaryPayload = tracePrimaryRay(cameraOrigin, cameraRayDir);
    rayStatsAdd(RAY_STATS_CATEGORY_PRIMARY, 1);
    framebufQ2GlassFilter[pix] = (float4)0.0;
    if (globalUniform.glassBlur != 0u || globalUniform.glassDenoise != 0u)
    {
        framebufQ2GlassReflection[regularPix] = (float4)0.0;
    }


    const uint currentRayMedia = globalUniform.cameraMediaType;


    if (!doesPayloadContainHitInfo(primaryPayload))
    {
        float3 throughput = (float3)1.0;

        float4 q2FogAccum = (float4)0;
        if (globalUniform.coreQ2RTX != 0)
        {
            uint4 q2SkyFog1, q2SkyFog2;
            q2FindFogVolumes(cameraOrigin, cameraRayDir, 0.0, 25000.0, q2SkyFog1, q2SkyFog2);
            q2FogAccum = q2SegmentFog(q2SkyFog1, q2SkyFog2, 25000.0);
        }

        storeSky(pix, cameraRayDir, globalUniform.skyType != SKY_TYPE_RASTERIZED_GEOMETRY, throughput, globalUniform.rayLength * 2.0, q2FogAccum);
#if defined(DESC_SET_OCCLUDER_DEPTH)
        const float occDist = (q2ClassifyPayloadHit(primaryPayload) == 2u)
            ? q2ComputePayloadHitDistance(primaryPayload, cameraOrigin)
            : (globalUniform.rayLength * 2.0);
        g_occluderDepth[regularPix] = occDist;
#endif
        if (primaryPayload.glassFilter.z != 0.0)
        {
            framebufQ2GlassFilter[pix] = float4(primaryPayload.glassTint, 1.0 + primaryPayload.glassFilter.x);
            if (globalUniform.glassBlur != 0u || globalUniform.glassDenoise != 0u)
            {
                framebufQ2GlassReflection[regularPix] = float4(0.0, 0.0, 0.0, primaryPayload.glassFilter.w);
            }
        }
        return;
    }


    float2 motionCurToPrev;
    float motionDepthLinearCurToPrev;
    float3 gradDepth;
    float firstHitDepthNDC;
    float firstHitDepthLinear;
    float screenEmission;
    uint emissionBlendCode;
    float pomRayDist = 0.0;
    ShHitInfo h = getHitInfoPrimaryRay(primaryPayload, cameraOrigin, cameraRayDirAX, cameraRayDirAY, motionCurToPrev, motionDepthLinearCurToPrev, gradDepth, firstHitDepthNDC, firstHitDepthLinear, screenEmission, emissionBlendCode, pomRayDist);
    {
        int primInstId, primCustomIdx, primGeomIdx, primPrimIdx;
        unpackInstanceIdAndCustomIndex(primaryPayload.instIdAndIndex, primInstId, primCustomIdx);
        unpackGeometryAndPrimitiveIndex(primaryPayload.geomAndPrimIndex, primGeomIdx, primPrimIdx);
        rayStatsMarkHitChunk(primInstId, primCustomIdx, primGeomIdx);
    }
#if defined(DESC_SET_OCCLUDER_DEPTH)
    g_occluderDepth[regularPix] = firstHitDepthLinear;
#endif
    {
        const float stainLod = clamp(log2(max(firstHitDepthLinear * globalUniform.cameraRayConeSpreadAngle, 1e-4) * float(SURFACE_STAIN_TILE_INTERIOR)), 0.0, 2.0);
        float3 stainEmis;
        applySurfaceStainForPayload(primaryPayload, h.hitPosition, h.normalGeom, h.instCustomIndex, h.geometryInstanceFlags, stainLod, (globalUniform.surfaceStainWetReflections != 0u), h.normal, h.albedo, h.metallic, h.roughness, h.subsurface, stainEmis);
        h.vertexEmission += stainEmis;
    }
#if defined(DESC_SET_LIQUID_WAVES)
    applyLavaLiquidWaves(h, max(firstHitDepthLinear * globalUniform.cameraRayConeSpreadAngle, 0.02));
#endif
    if (globalUniform.glassBlur == 0u && 
        globalUniform.reflectRefractMaxDepth > 0u &&
        (h.geometryInstanceFlags & (GEOM_INST_FLAG_MEDIA_TYPE_GLASS | GEOM_INST_FLAG_MEDIA_TYPE_WATER)) != 0u &&
        (h.geometryInstanceFlags & GEOM_INST_FLAG_IGNORE_REFRACT_AFTER) == 0u)
    {
        const float field = isRegularPixOdd(regularPix) == 0 ? -1.0 : 1.0;
        /* The mask's blue channel carries the surface's own view-space depth (the axis depth the
           raster particles' SV_Position.w interpolates to), which is what lets a raster sprite
           tell whether it stands behind this surface: RsParticle.frag discards the ones that do,
           because the reflect/refract raygen already traced their stand-in. The thickness the
           channel held before moved nowhere else; the (off-by-default) glass denoiser compares
           it only as a surface identity. */
        const float paneViewDepth = -mul(globalUniform.view, float4(h.hitPosition, 1.0)).z;
        framebufQ2GlassFilter[pix] = float4(rtGlassPaneNormalOct(h.normalGeom), paneViewDepth,
                                          field * (4.0 + h.roughness));
        if (globalUniform.glassDenoise != 0u)
        {
            framebufQ2GlassReflection[regularPix] = float4(motionCurToPrev, firstHitDepthLinear, motionDepthLinearCurToPrev);
        }
    }
    if (primaryPayload.glassFilter.z != 0.0 && (primaryPayload.glassDistance < length(h.hitPosition - cameraOrigin) ||
        (h.geometryInstanceFlags & GEOM_INST_FLAG_MEDIA_TYPE_GLASS) != 0u))
    {
        const float field = globalUniform.reflectRefractMaxDepth > 0u && isRegularPixOdd(regularPix) == 0 ? -1.0 : 1.0;
        framebufQ2GlassFilter[pix] = float4(primaryPayload.glassTint, field * (1.0 + primaryPayload.glassFilter.x));
        if (globalUniform.glassBlur != 0u || globalUniform.glassDenoise != 0u)
        {
            framebufQ2GlassReflection[regularPix] = float4(0.0, 0.0, 0.0, primaryPayload.glassFilter.w);
        }
    }


    float3 throughput = (float3)1.0;
    throughput *= getMediaTransmittance(currentRayMedia, firstHitDepthLinear);


    framebufIsSky[pix]                      = (uint4)0;
    framebufAlbedo[getRegularPixFromCheckerboardPix(pix)] = float4(h.albedo, h.cavityOcclusion);
    imageStoreScreenEmisRT(
        getRegularPixFromCheckerboardPix(pix),
        max((globalUniform.debugShowFlags & DEBUG_SHOW_FLAG_LUMA) != 0
                ? ((float3)screenEmission + h.vertexEmission)
                : (h.albedo * screenEmission + h.vertexEmission) * throughput,
            (float3)0.0));
    imageStoreAcidFogRT(
        getRegularPixFromCheckerboardPix(pix),
        max(getGlowingMediaFog(currentRayMedia, firstHitDepthLinear), (float3)0.0));
    imageStoreNormal(                       pix, h.normal);
    imageStoreNormalGeometry(               pix, h.normalGeom);
    framebufMetallicRoughness[pix]          = float4(h.metallic, h.roughness, 0, 0);
    framebufDepthWorld[pix]                 = (float4)firstHitDepthLinear;
    float depthGrad = length(gradDepth.xy);
    if (globalUniform.q2DepthGradMode != 0u)
    {
        depthGrad = 1.0 / max(Q2_DEPTH_GRAD_MIN_STEP, gradDepth.z);
    }
    framebufDepthGrad[pix]                  = (float4)depthGrad;
    framebufMotion[pix]                     = float4(motionCurToPrev, motionDepthLinearCurToPrev, pomRayDist);
    framebufSurfacePosition[pix]            = float4(h.hitPosition, asfloat(h.instCustomIndex));
    framebufVisibilityBuffer[pix]           = packVisibilityBuffer(primaryPayload);
    framebufViewDirection[pix]              = float4(cameraRayDir, 0.0);
    framebufThroughput[pix]                 = float4(throughput, 0.0);

    framebufPrimaryToReflRefr[pix]          = uint4(h.geometryInstanceFlags, primaryPayload.instIdAndIndex, h.portalIndex, emissionBlendCode);

    framebufDepthNdc[getRegularPixFromCheckerboardPix(pix)] = (float4)clamp(firstHitDepthNDC, 0.0, 1.0);
    framebufMotionDlss[getRegularPixFromCheckerboardPix(pix)] = float4(getMotionVectorForUpscaler(motionCurToPrev), 0.0, 0.0);

    uint4 q2Fog1, q2Fog2;
    q2FindFogVolumes(cameraOrigin, cameraRayDir, 0.0, firstHitDepthLinear, q2Fog1, q2Fog2);
    const float4 q2FogAccum = q2SegmentFog(q2Fog1, q2Fog2, firstHitDepthLinear);
    storeQ2GBuffer(pix, h.albedo, h.transparency, h.glassParams, h.glassColor, h.subsurface, h.metallic, h.roughness,
                   firstHitDepthLinear, 0.5 * length(cameraRayDir - cameraRayDirAX), firstHitDepthLinear,
                   (float3)0.0, 0.0, q2FogAccum, h.cluster);
}
#endif


#if defined(RAYGEN_REFL_REFR_SHADER)
RAYGEN_PRIMARY_ENTRY_ATTR
void main()
{
    if (globalUniform.reflectRefractMaxDepth == 0)
    {
        return;
    }


    const int2 regularPix = (int2)DispatchRaysIndex().xy;
    const int2 pix = getCheckerboardPix(regularPix);
    const float2 inUV = getPixelUVWithJitter(regularPix);

    const float3 cameraRayDir = getRayDir(inUV);

    if (isSkyPix(pix))
    {
        return;
    }



    const uint4 primaryToReflRefrRaw        = framebufPrimaryToReflRefr.Load(pix);
    const uint3 primaryToReflRefrBuf        = primaryToReflRefrRaw.rgb;
    ShHitInfo h;
    const float4 primAlbedoEnc              = framebufAlbedo_Sampled.Load(int3(getRegularPixFromCheckerboardPix(pix), 0));
    h.albedo                                = primAlbedoEnc.rgb;
    h.cavityOcclusion                       = primAlbedoEnc.a;
    h.hitPosition                           = framebufSurfacePosition_Sampled.Load(int3(pix, 0)).xyz;
    h.geometryInstanceFlags                 = primaryToReflRefrBuf.r;
    h.portalIndex                           = primaryToReflRefrBuf.b;
    h.normalGeom                            = texelFetchNormalGeometry(pix);
    h.normal                                = texelFetchNormal(pix);
    h.roughness                             = framebufMetallicRoughness_Sampled.Load(int3(pix, 0)).g;
    const float3  motionBuf                 = framebufMotion_Sampled.Load(int3(pix, 0)).rgb;
    float2        motionCurToPrev           = motionBuf.rg;
    float         motionDepthLinearCurToPrev = motionBuf.b;
    float         firstHitDepthLinear        = framebufDepthWorld_Sampled.Load(int3(pix, 0)).r;
    float3        screenEmission            = texelFetchScreenEmisRT(getRegularPixFromCheckerboardPix(pix));
    uint          pathEmisBlendCode         = primaryToReflRefrRaw.a;
    float         pathEmisBestLum           = getLuminance(screenEmission);
    float3        acidFog                   = texelFetchAcidFogRT(getRegularPixFromCheckerboardPix(pix));
    float3        throughput                = framebufThroughput_Sampled.Load(int3(pix, 0)).rgb;
    ShPayload currentPayload;
    currentPayload.instIdAndIndex           = primaryToReflRefrBuf.g;

    const uint fogMask = SCENE_FEATURE_HAS_FOG_VOLUMES | SCENE_FEATURE_HAS_WATER_OR_ACID;
    float4 q2FogAccum = ((globalUniform.sceneFeatureParams.x & fogMask) != 0u)
        ? framebufQ2FogAccum_Sampled.Load(int3(pix, 0))
        : (float4)0.0;



    RayCone rayCone;
    rayCone.width = 0;
    rayCone.spreadAngle = globalUniform.cameraRayConeSpreadAngle;

    float fullPathLength = firstHitDepthLinear;
    float q2LastSegmentLen = 0.0;
    float3 prevHitPosition = h.hitPosition;
    float3 lastSegmentEntryThroughput = throughput;
    bool wasSplit = false;
    bool wasPortal = false;
    float3 virtualPos = h.hitPosition;
    float3x3 virtualMotionBasis = float3x3(1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0);
    float3 virtualPosOffsetCurToPrev = (float3)0.0;
    float3 surfDeltaCurToPrev = (float3)0.0;
    float3 rayDir = cameraRayDir;
    uint currentRayMedia = globalUniform.cameraMediaType;
    bool hitInfoWasOverwritten = false;

    const uint rawCustomIdx = unpackInstanceIdAndCustomIndex(currentPayload.instIdAndIndex).y;
    const uint directDynamicFlag =
        ((rawCustomIdx & uint(INSTANCE_CUSTOM_INDEX_FLAG_DIRECT_GEOM)) != 0u) ? uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC) : 0u;
    const uint movableCustomFlag =
        ((h.geometryInstanceFlags & GEOM_INST_FLAG_IS_MOVABLE) != 0u) ? SURFACE_FLAG_MOVABLE : 0u;
    h.instCustomIndex = (rawCustomIdx & uint(INSTANCE_CUSTOM_INDEX_FLAGS_MASK)) | directDynamicFlag | movableCustomFlag;

    propagateRayCone(rayCone, firstHitDepthLinear);



    for (int i = 0; i < globalUniform.reflectRefractMaxDepth; i++)
    {
        const uint instIndex = unpackInstanceIdAndCustomIndex(currentPayload.instIdAndIndex).y & uint(INSTANCE_CUSTOM_INDEX_FLAGS_MASK);


        bool isPixOdd = ((regularPix.x + regularPix.y) & 1) != 0;


        uint newRayMedia = getNewRayMedia(i, currentRayMedia, h.geometryInstanceFlags);

        bool isPortal = isPortalFromFlags(h.geometryInstanceFlags) && h.portalIndex != PORTAL_INDEX_NONE;
        bool toRefract = isRefractFromFlags(h.geometryInstanceFlags);
        bool toReflect = isReflectFromFlags( h.geometryInstanceFlags ) &&
                         h.roughness < globalUniform.minRoughness;


        if (!toReflect && !toRefract && !isPortal)
        {
            break;
        }


        const float curIndexOfRefraction = getIndexOfRefraction(currentRayMedia);
        const float newIndexOfRefraction = getIndexOfRefraction(newRayMedia);

        const float3 normal = getNormal(
            h.hitPosition,
            h.normal,
            h.normalGeom,
            rayCone,
            rayDir,
            !isPortal && ( newRayMedia == MEDIA_TYPE_WATER || currentRayMedia == MEDIA_TYPE_WATER ||
                           newRayMedia == MEDIA_TYPE_ACID || currentRayMedia == MEDIA_TYPE_ACID ),
            wasPortal );


        bool delaySplitOnNextTime = false;

        if ((h.geometryInstanceFlags & GEOM_INST_FLAG_NO_MEDIA_CHANGE) != 0)
        {
            throughput *= getMediaTransmittance(newRayMedia, 1.0);
            newRayMedia = currentRayMedia;

            delaySplitOnNextTime = (globalUniform.noBackfaceReflForNoMediaChange != 0) && isBackface(h.normalGeom, rayDir);
        }



        const float3 inDir = rayDir;
        const float3 orientedGeomN = isBackface(h.normalGeom, inDir) ? -h.normalGeom : h.normalGeom;
        float3 rayOrigin = h.hitPosition;
        bool doSplit = !wasSplit;
        bool doRefraction;
        float3 refractionDir;
        float F;
        float3x3 portalInLookAt = float3x3(1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0);
        float3x3 portalOutLookAt = portalInLookAt;

        if (delaySplitOnNextTime)
        {
            doSplit = false;
            toRefract = true;
            isPixOdd = true;
        }

        if (toRefract && calcRefractionDirection(curIndexOfRefraction, newIndexOfRefraction, rayDir, normal, refractionDir))
        {
            doRefraction = isPixOdd;
            F = getFresnelSchlick(curIndexOfRefraction, newIndexOfRefraction, -rayDir, normal);
        }
        else
        {
            doRefraction = false;
            doSplit = false;
            F = 1.0;
        }

        if (doRefraction)
        {
            rayDir = refractionDir;
            throughput *= (1 - F);

            currentRayMedia = newRayMedia;
        }
        else if (isPortal)
        {
            const ShPortalInstance portal = portalInstances.g_portals[h.portalIndex];

            const float3 inCenter = portal.inPosition.xyz;
            const float3 inWorldOffset = h.hitPosition - inCenter;

            float3x3 inLookAt = lookAt(getPortalNormal(normal, inWorldOffset), globalUniform.worldUpVector.xyz);

            const float3 outCenter = portal.outPosition.xyz;
            const float3x3 outLookAt = lookAt(portal.outDirection.xyz,
                                              portal.outUp.xyz);

            portalInLookAt = inLookAt;
            portalOutLookAt = outLookAt;

            rayDir = mul(outLookAt, mul(transpose(inLookAt), rayDir));

            const float2 localOffset = float2(dot(inWorldOffset, getColumn(inLookAt, 0)),
                                              dot(inWorldOffset, getColumn(inLookAt, 1)));

            rayOrigin = outCenter + localOffset.x * getColumn(outLookAt, 0) + localOffset.y * getColumn(outLookAt, 1);

            wasPortal = true;
        }
        else
        {
            rayDir = reflect(rayDir, normal);
            throughput *= F;
        }

        if (!doRefraction && !isPortal)
        {
            if (i == 0)
            {
                surfDeltaCurToPrev = getPrimaryHitDeltaCurToPrev(pix, h.hitPosition, h.instCustomIndex, cameraRayDir);
            }
            if (dot(surfDeltaCurToPrev, surfDeltaCurToPrev) > 0.0)
            {
                const float3 planeShift = (2.0 * dot(surfDeltaCurToPrev, orientedGeomN)) * orientedGeomN;
                virtualPosOffsetCurToPrev += mul(virtualMotionBasis, planeShift);
            }
            const float3 diffDir = inDir - rayDir;
            const float3 reflectN = (dot(diffDir, diffDir) > 1e-6) ? normalize(diffDir) : orientedGeomN;
            virtualMotionBasis = mul(virtualMotionBasis, makeHouseholderReflection(reflectN));
        }
        else if (isPortal)
        {
            virtualMotionBasis = mul(virtualMotionBasis, mul(portalInLookAt, transpose(portalOutLookAt)));
        }

        if (doSplit)
        {
            throughput *= 2;
            wasSplit = true;
        }


        if ((h.geometryInstanceFlags & GEOM_INST_FLAG_REFL_REFR_ALBEDO_MULT) != 0)
        {
            throughput *= h.albedo;
        }
        else if ((h.geometryInstanceFlags & GEOM_INST_FLAG_REFL_REFR_ALBEDO_ADD) != 0)
        {
            throughput += h.albedo;
        }


        currentPayload = traceReflectionRefractionRay(rayOrigin, rayDir, instIndex, h.geometryInstanceFlags, doRefraction);
        rayStatsMark(RAY_STATS_CATEGORY_REFLECTION_REFRACTION);


        if (!doesPayloadContainHitInfo(currentPayload))
        {
            throughput *= getMediaTransmittance(currentRayMedia, pow(abs(dot(rayDir, globalUniform.worldUpVector.xyz)), -3));

            uint4 q2SegFog1, q2SegFog2;
            q2FindFogVolumes(rayOrigin, rayDir, 0.0, 25000.0, q2SegFog1, q2SegFog2);
            q2FogAccum = q2AlphaBlendPremultiplied(q2FogAccum, q2SegmentFog(q2SegFog1, q2SegFog2, 25000.0));

            storeSky(pix, rayDir, true, throughput, wasSplit, cameraRayDir, q2FogAccum, true, currentRayMedia);
            return;
        }

        float rayLen;
        float emis;
        uint emisBlendCode;
        float3 hitDeltaCurToPrev = (float3)0.0;

        h = getHitInfoWithRayCone_ReflectionRefraction(
            currentPayload, rayCone,
            rayOrigin, rayDir, cameraRayDir,
            virtualMotionBasis,
            virtualPosOffsetCurToPrev,
            virtualPos,
            hitDeltaCurToPrev,
            rayLen,
            motionCurToPrev, motionDepthLinearCurToPrev,
            emis,
            emisBlendCode,
            0.0f
        );
        surfDeltaCurToPrev = hitDeltaCurToPrev;
        {
            const float stainLod = clamp(log2(max(rayCone.width + rayCone.spreadAngle * rayLen, 1e-4) * float(SURFACE_STAIN_TILE_INTERIOR)), 0.0, 2.0);
            float3 stainEmis;
            applySurfaceStainForPayload(currentPayload, h.hitPosition, h.normalGeom, h.instCustomIndex, h.geometryInstanceFlags, stainLod, (globalUniform.surfaceStainWetReflections != 0u), h.normal, h.albedo, h.metallic, h.roughness, h.subsurface, stainEmis);
            h.vertexEmission += stainEmis;
            float3 decalEmis;
            applyTracedDecals(h.hitPosition, h.instCustomIndex, h.geometryInstanceFlags, stainLod * 0.5, h.albedo, decalEmis);
            h.vertexEmission = max(h.vertexEmission, decalEmis);
        }

        uint4 q2SegFog1, q2SegFog2;
        q2FindFogVolumes(rayOrigin, rayDir, 0.0, rayLen, q2SegFog1, q2SegFog2);
        q2FogAccum = q2AlphaBlendPremultiplied(q2FogAccum, q2SegmentFog(q2SegFog1, q2SegFog2, rayLen));

        hitInfoWasOverwritten = true;
        lastSegmentEntryThroughput = throughput;
        throughput *= getMediaTransmittance(currentRayMedia, rayLen);
        propagateRayCone(rayCone, rayLen);
        fullPathLength += rayLen;
        q2LastSegmentLen = rayLen;
        prevHitPosition = h.hitPosition;
        const float3 segEmission = (h.albedo * emis + h.vertexEmission) * throughput;
        screenEmission += segEmission;
        const float segEmisLum = getLuminance(segEmission);
        if (emisBlendCode != 0u && (pathEmisBlendCode == 0u || segEmisLum >= pathEmisBestLum))
        {
            pathEmisBlendCode = emisBlendCode;
            pathEmisBestLum = max(pathEmisBestLum, segEmisLum);
        }
        acidFog += getGlowingMediaFog(currentRayMedia, rayLen) * (doSplit ? 2.0 : 1.0);
    }


    if (!hitInfoWasOverwritten)
    {
        return;
    }


    framebufIsSky[pix]                      = (uint4)0;
    framebufAlbedo[getRegularPixFromCheckerboardPix(pix)] = float4(h.albedo, h.cavityOcclusion);
    imageStoreScreenEmisRT(
        getRegularPixFromCheckerboardPix(pix),
        max(screenEmission + (globalUniform.cameraMediaType != MEDIA_TYPE_ACID ? acidFog * 0.05 : (float3)0.0), (float3)0.0));
    imageStoreAcidFogRT(getRegularPixFromCheckerboardPix(pix), max(acidFog, (float3)0.0));
    imageStoreNormal(                       pix, h.normal);
    imageStoreNormalGeometry(               pix, h.normalGeom);
    framebufMetallicRoughness[pix]          = float4(h.metallic, h.roughness, 0, 0);
    framebufDepthWorld[pix]                 = (float4)fullPathLength;
    framebufMotion[pix]                     = float4(motionCurToPrev, motionDepthLinearCurToPrev, 0.0);
    framebufSurfacePosition[pix]            = float4(h.hitPosition, asfloat(h.instCustomIndex));
    framebufVisibilityBuffer[pix]           = packVisibilityBuffer(currentPayload);
    framebufViewDirection[pix]              = float4(rayDir, 0.0);
    framebufPrimaryToReflRefr[pix]          = uint4(primaryToReflRefrBuf, pathEmisBlendCode);
    framebufThroughput[pix]                 = float4(throughput, (wasSplit ? 1.0 : -1.0) * (1.0 + float(currentRayMedia)));

    const float q2HalfConeAngle = framebufQ2BounceThroughput_Sampled.Load(int3(pix, 0)).w;
    storeQ2GBuffer(pix, h.albedo, 1.0, (float2)0.0, (float3)1.0, h.subsurface, h.metallic, h.roughness,
                   -fullPathLength, q2HalfConeAngle, q2LastSegmentLen,
                   (float3)0.0, 0.0, q2FogAccum, h.cluster);
    if (q2NeedGodRays())
    {
        framebufQ2GodRaysThroughputDist[pix] = float4(lastSegmentEntryThroughput, q2LastSegmentLen);
    }
}
#endif


#if defined(Q2_REFL_REFR_SHADER)
[[vk::constant_id(1)]] const uint reflRefrEnableParticlesAndSmoke = 1u;

void q2FlushParticleLayerAndPaint(const int2   cbPix,
                                  const bool   routeToParticleLayer,
                                  const float4 particleLayerAccum,
                                  const float  splitBranchAlphaWeight,
                                  const float4 surfaceOverlay)
{
    if (q2NeedReflRefr() && routeToParticleLayer &&
        (particleLayerAccum.a > 0.0 ||
         max(particleLayerAccum.r, max(particleLayerAccum.g, particleLayerAccum.b)) > 0.0))
    {
        const int2 regularPix = getRegularPixFromCheckerboardPix(cbPix);
        framebufQ2ParticleLayer[regularPix] = float4(
            particleLayerAccum.rgb, particleLayerAccum.a * splitBranchAlphaWeight);
    }
    compositeGlassPaint(cbPix, surfaceOverlay);
}

RAYGEN_PRIMARY_ENTRY_ATTR
void main()
{
    if (globalUniform.reflectRefractMaxDepth == 0)
    {
        return;
    }

    const int2 pix = (int2)DispatchRaysIndex().xy;
    const int2 regularPix = getRegularPixFromCheckerboardPix(pix);
    if (regularPix.x < 0 || regularPix.y < 0 ||
        regularPix.x >= int(globalUniform.renderWidth) ||
        regularPix.y >= int(globalUniform.renderHeight))
    {
        return;
    }
    const float2 inUV = getPixelUVWithJitter(regularPix);
    const float3 cameraRayDir = getRayDir(inUV);

    if (framebufIsSky.Load(pix).r != 0)
    {
        return;
    }

    const uint4 primaryToReflRefrRaw = framebufPrimaryToReflRefr.Load(pix);
    const uint3 primaryToReflRefrBuf = primaryToReflRefrRaw.rgb;


    if (globalUniform.reflRefrEarlyOut != 0u)
    {
        const uint primaryFlags = primaryToReflRefrBuf.r;
        bool primaryNeedsReflRefr =
            (primaryFlags & (GEOM_INST_FLAG_MEDIA_TYPE_WATER | GEOM_INST_FLAG_MEDIA_TYPE_ACID |
                             GEOM_INST_FLAG_MEDIA_TYPE_GLASS)) != 0 ||
            (isPortalFromFlags(primaryFlags) && primaryToReflRefrBuf.b != PORTAL_INDEX_NONE);
        if (!primaryNeedsReflRefr && (primaryFlags & GEOM_INST_FLAG_REFLECT) != 0)
        {
            primaryNeedsReflRefr = framebufMetallicRoughness.Load(pix).g < globalUniform.minRoughness;
        }
        if (!primaryNeedsReflRefr)
        {
            return;
        }
    }

    /* This pass owns the traced particle stand-ins' layer, and this zero is its per-frame clear:
       it runs after the sky/non-refl-refr early-outs (CmCheckerboard only reads it where abs(glass)
       >= 4.0, which passes primaryNeedsReflRefr above), so every pixel the composite can read is
       reset, and the writes of q2BlendParticleProxies below accumulate on top. */
    if (q2NeedReflRefr())
    {
        framebufQ2ParticleLayer[getRegularPixFromCheckerboardPix(pix)] = (float4)0.0;
    }

    ShHitInfo h;
    const float4 primAlbedoEnc          = framebufAlbedo.Load(getRegularPixFromCheckerboardPix(pix));
    h.albedo                            = primAlbedoEnc.rgb;
    h.cavityOcclusion                   = primAlbedoEnc.a;
    h.hitPosition                       = framebufSurfacePosition.Load(pix).xyz;
    h.geometryInstanceFlags             = primaryToReflRefrBuf.r;
    h.portalIndex                       = primaryToReflRefrBuf.b;
    h.normalGeom                        = decodeNormal(framebufNormalGeometry.Load(pix).r);
    h.normal                            = decodeNormal(framebufNormal.Load(pix).r);
    h.metallic                          = framebufMetallicRoughness.Load(pix).r;
    h.roughness                         = framebufMetallicRoughness.Load(pix).g;
    const float3  motionBuf             = framebufMotion.Load(pix).rgb;
    float2        motionCurToPrev         = motionBuf.rg;
    float         motionDepthLinearCurToPrev = motionBuf.b;
    const float   firstHitDepthLinear     = framebufDepthWorld.Load(pix).r;
    float3        screenEmission          = decodeE5B9G9R9(framebufScreenEmisRT.Load(getRegularPixFromCheckerboardPix(pix)).r);
    uint          pathEmisBlendCode       = primaryToReflRefrRaw.a;
    float         pathEmisBestLum         = getLuminance(screenEmission);
    float3        acidFog                 = decodeE5B9G9R9(framebufAcidFogRT.Load(getRegularPixFromCheckerboardPix(pix)).r);
    float3        throughput              = framebufThroughput.Load(pix).rgb;
    ShPayload currentPayload;
    currentPayload.instIdAndIndex       = primaryToReflRefrBuf.g;

    const float4 q2BaseColor              = framebufQ2BaseColor.Load(pix);
    /* The channel carries the primary surface's glass transparency (written by
       the primary pass), which the glass branch below absorbs the rays with. */
    h.transparency = clamp(q2BaseColor.a, 0.0, 1.0);
    const float4 q2BounceThroughput       = framebufQ2BounceThroughput.Load(pix);
    h.glassParams = q2BounceThroughput.xy;
    /* The primary pass stored the pane's glass colour beside its ior and thickness: one channel
       in the bounce throughput and the free tail of the metallic buffer. */
    const float3 paneGlassColor = float3(q2BounceThroughput.z, framebufQ2Metallic.Load(pix).zw);
    const float q2HalfConeAngle           = q2BounceThroughput.w;
    float4 q2Transparent                  = framebufQ2Transparent.Load(pix);

    const uint fogMask = SCENE_FEATURE_HAS_FOG_VOLUMES | SCENE_FEATURE_HAS_WATER_OR_ACID;
    float4 q2FogAccum = ((globalUniform.sceneFeatureParams.x & fogMask) != 0u)
        ? framebufQ2FogAccum.Load(pix)
        : (float4)0.0;

    RayCone rayCone;
    rayCone.width = 0;
    rayCone.spreadAngle = globalUniform.cameraRayConeSpreadAngle;

    float fullPathLength = firstHitDepthLinear;
    float q2LastSegmentLen = 0.0;
    float3 prevHitPosition = h.hitPosition;
    float3 lastSegmentEntryThroughput = throughput;
    bool wasSplit = false;
    bool wasPortal = false;
    float3 virtualPos = h.hitPosition;
    float3x3 virtualMotionBasis = float3x3(1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0);
    float3 virtualPosOffsetCurToPrev = (float3)0.0;
    float3 surfDeltaCurToPrev = (float3)0.0;
    float3 rayDir = cameraRayDir;
    uint currentRayMedia = globalUniform.cameraMediaType;
    bool hitInfoWasOverwritten = false;
    bool pathReachedRefraction = false;
    const bool shaderGlassReflection = globalUniform.glassBlur != 0u &&
        (h.geometryInstanceFlags & GEOM_INST_FLAG_MEDIA_TYPE_GLASS) != 0u;
    float3 refrHitPosition = h.hitPosition;

    propagateRayCone(rayCone, firstHitDepthLinear);
    h.cluster = framebufQ2Cluster[pix].r;
    const uint rawCustomIdx = unpackInstanceIdAndCustomIndex(currentPayload.instIdAndIndex).y;
    const uint directDynamicFlag =
        ((rawCustomIdx & uint(INSTANCE_CUSTOM_INDEX_FLAG_DIRECT_GEOM)) != 0u) ? uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC) : 0u;
    const uint movableCustomFlag =
        ((h.geometryInstanceFlags & GEOM_INST_FLAG_IS_MOVABLE) != 0u) ? SURFACE_FLAG_MOVABLE : 0u;
    h.instCustomIndex = (rawCustomIdx & uint(INSTANCE_CUSTOM_INDEX_FLAGS_MASK)) | directDynamicFlag | movableCustomFlag;
    h.emission = 0.0;
    const float4 panePaint = shadeGlassPaint(h, rayCone, rayDir, pix) * float4(throughput, 1.0);
    float4 surfaceOverlay = panePaint;
    float3 activeWaterColor = globalUniform.waterColorAndDensity.rgb;
    float activeWaterDensity = 1.0;
    uint liquidBounceCount = 0u;
    const bool primaryRouteToParticleLayer =
        globalUniform.glassBlur == 0u &&
        (h.geometryInstanceFlags & (GEOM_INST_FLAG_MEDIA_TYPE_GLASS | GEOM_INST_FLAG_MEDIA_TYPE_WATER)) != 0u &&
        (h.geometryInstanceFlags & GEOM_INST_FLAG_IGNORE_REFRACT_AFTER) == 0u;
    float4 particleLayerAccum = (float4)0.0;
    float splitBranchAlphaWeight = 1.0;

    uint prevGlassMat0A = MATERIAL_NO_TEXTURE;
    float3 prevGlassColor = paneGlassColor;
    float3 prevGlassGeomN = h.normalGeom;
    float prevGlassThickness = max(h.glassParams.y, 0.0);
    bool hasPrevGlassMeta = false;
    if ((h.geometryInstanceFlags & GEOM_INST_FLAG_MEDIA_TYPE_GLASS) != 0u)
    {
        int visInstId, visCustomIdx, visGeomIdx, visPrimIdx;
        float2 visBary;
        unpackVisibilityBufferRay(framebufVisibilityBuffer.Load(pix),
                                  globalUniform.cameraPosition.xyz, cameraRayDir,
                                  visInstId, visCustomIdx, visGeomIdx, visPrimIdx, visBary);
        const ShGeometryInstance visInst =
            geometryInstances[getGeometryIndex(visInstId, visCustomIdx, visGeomIdx)];
        rayStatsMarkStaticChunkFromGeom(visInst.clusterOverride);
        prevGlassMat0A = visInst.materials0A;
        prevGlassColor = visInst.materialColors[1].xyz;
        prevGlassGeomN = isBackface(h.normalGeom, rayDir) ? -h.normalGeom : h.normalGeom;
        hasPrevGlassMeta = true;
    }

    int maxIters = globalUniform.reflectRefractMaxDepth;
    if (maxIters > 0 && globalUniform.glassBlur == 0u &&
        (h.geometryInstanceFlags & GEOM_INST_FLAG_MEDIA_TYPE_GLASS) != 0u &&
        ((regularPix.x + regularPix.y) & 1) != 0)
    {
        maxIters = max(maxIters, 8);
    }

    [loop]
    for (int i = 0; i < maxIters; i++)
    {
        const uint instIndex = unpackInstanceIdAndCustomIndex(currentPayload.instIdAndIndex).y & uint(INSTANCE_CUSTOM_INDEX_FLAGS_MASK);
        const bool isPixOdd = ((regularPix.x + regularPix.y) & 1) != 0;

        uint newRayMedia = getNewRayMedia(i, currentRayMedia, h.geometryInstanceFlags);
        bool isPortal = isPortalFromFlags(h.geometryInstanceFlags) && h.portalIndex != PORTAL_INDEX_NONE;

        const bool primaryIsWater  = (h.geometryInstanceFlags & GEOM_INST_FLAG_MEDIA_TYPE_WATER) != 0;
        const bool primaryIsSlime  = (h.geometryInstanceFlags & GEOM_INST_FLAG_MEDIA_TYPE_ACID) != 0;
        const bool primaryIsGlass  = (h.geometryInstanceFlags & GEOM_INST_FLAG_MEDIA_TYPE_GLASS) != 0;
        float traversalBlur = 0.0f;
        if (i >= globalUniform.reflectRefractMaxDepth &&
            (!primaryIsGlass || globalUniform.reflectRefractMaxDepth < 2))
        {
            break;
        }
        const bool primaryIsChrome = (h.geometryInstanceFlags & GEOM_INST_FLAG_REFLECT) != 0 &&
                                     h.roughness < globalUniform.minRoughness;

        if (!primaryIsWater && !primaryIsSlime && !primaryIsGlass && !primaryIsChrome && !isPortal)
        {
            break;
        }

        const float3 inDir = rayDir;
        const float prevSegmentLen = (i == 0) ? firstHitDepthLinear : q2LastSegmentLen;
        const float3 orientedGeomN = isBackface(h.normalGeom, inDir) ? -h.normalGeom : h.normalGeom;

        ShWaterParams wp;
        wp.valid = false;
        bool wpWaterfall = false;
        float3 trueTriN = orientedGeomN;
        float3 orientedSmoothN = orientedGeomN;
        float3 waterSurfaceN = orientedGeomN;
        bool hasDynamicWave = false;
        float3 wavePerturb = (float3)0.0;
        float dynamicWaveFoam = 0.0;
        const float3 loopWorldUp = safeNormalize(globalUniform.worldUpVector.xyz);
        float3 macroLiquidUp = loopWorldUp;
        bool isHorizontalLiquid = false;
        ShTriangle trWater = (ShTriangle)0;
        float2 wBary = (float2)0.0;
        if ((primaryIsWater || primaryIsSlime) && !isPortal)
        {
            int wInstId, wCustomIdx, wGeomIdx, wPrimIdx;
            if (i == 0)
            {
                unpackVisibilityBufferRay(framebufVisibilityBuffer.Load(pix),
                                          globalUniform.cameraPosition.xyz, cameraRayDir,
                                          wInstId, wCustomIdx, wGeomIdx, wPrimIdx, wBary);
            }
            else
            {
                unpackInstanceIdAndCustomIndex(currentPayload.instIdAndIndex, wInstId, wCustomIdx);
                unpackGeometryAndPrimitiveIndex(currentPayload.geomAndPrimIndex, wGeomIdx, wPrimIdx);
                wBary = currentPayload.baryCoords;
            }
            trWater = getTriangle(wInstId, wCustomIdx, wGeomIdx, wPrimIdx);
            const float3 rawTriN = cross(
                getColumn(trWater.positions, 1) - getColumn(trWater.positions, 0),
                getColumn(trWater.positions, 2) - getColumn(trWater.positions, 0));
            if (dot(rawTriN, rawTriN) > 0.0)
            {
                trueTriN = safeNormalize(rawTriN);
                if (dot(trueTriN, inDir) > 0.0)
                {
                    trueTriN = -trueTriN;
                }
            }
            orientedSmoothN = dot(h.normalGeom, trueTriN) >= 0.0 ? h.normalGeom : -h.normalGeom;
            const float smoothIn = dot(inDir, orientedSmoothN);
            if (smoothIn > -0.02)
            {
                orientedSmoothN = safeNormalize(orientedSmoothN - inDir * (smoothIn + 0.02));
            }
            const float upDotSmooth = dot(orientedSmoothN, loopWorldUp);
            macroLiquidUp = (upDotSmooth >= 0.0) ? loopWorldUp : -loopWorldUp;
#if defined(DESC_SET_LIQUID_WAVES)
            if (i == 0 && abs(upDotSmooth) >= 0.55)
            {
                float lwH;
                float2 lwGrad;
                float2 lwHighGrad;
                float lwFoam;
                float lwCrest;
                uint lwMed;
                hasDynamicWave = sampleLiquidWaveField(
                    h.hitPosition, loopWorldUp, max(rayCone.width, 0.02),
                    lwH, lwGrad, lwHighGrad, lwFoam, lwCrest, lwMed);
                if (hasDynamicWave)
                {
                    float3 lwAx;
                    float3 lwAy;
                    buildLiquidWaveBasis(loopWorldUp, lwAx, lwAy);
                    const float upSign = (upDotSmooth >= 0.0) ? 1.0 : -1.0;
                    const float2 clampedHi = clamp(lwHighGrad, (float2)(-1.5), (float2)(1.5));
                    wavePerturb = -upSign * (lwAx * clampedHi.x + lwAy * clampedHi.y) *
                                  (primaryIsSlime ? 0.50 : 0.70);
                    dynamicWaveFoam = saturate(lwFoam);
                }
            }
#endif
            if (primaryIsWater)
            {
                wp = unpackWaterParams(trWater);
                if (wp.valid)
                {
                    const float verticality = 1.0 - abs(upDotSmooth);
                    wpWaterfall = isWaterThinSheet(wp, verticality);
                    waterSurfaceN = getWaterNormalEnhanced(
                        rayCone, inDir, orientedSmoothN, h.hitPosition, wasPortal, wp, wpWaterfall);
                    if (hasDynamicWave)
                    {
                        const float3 candidateWaterN = safeNormalize(waterSurfaceN + wavePerturb);
                        if (dot(candidateWaterN, orientedSmoothN) > 0.1)
                        {
                            waterSurfaceN = candidateWaterN;
                        }
                    }
                }
            }
            isHorizontalLiquid = !wpWaterfall && (abs(upDotSmooth) >= 0.55);
        }

        const bool useLegacyWaterNormal =
            !isPortal &&
            ((primaryIsWater && !wp.valid) ||
             (!primaryIsWater && (newRayMedia == MEDIA_TYPE_WATER || currentRayMedia == MEDIA_TYPE_WATER ||
                                  newRayMedia == MEDIA_TYPE_ACID || currentRayMedia == MEDIA_TYPE_ACID)));
        float3 normal = (primaryIsWater && wp.valid)
            ? waterSurfaceN
            : getNormal(h.hitPosition, h.normal,
                        (primaryIsWater || primaryIsSlime) ? orientedSmoothN : h.normalGeom,
                        rayCone, inDir, useLegacyWaterNormal, wasPortal);
        if ((primaryIsWater || primaryIsSlime) && !isPortal && !(primaryIsWater && wp.valid) && hasDynamicWave)
        {
            const float3 candidateN = safeNormalize(normal + wavePerturb);
            if (dot(candidateN, orientedSmoothN) > 0.1)
            {
                normal = candidateN;
            }
        }
        {
            const bool useEnhancedWater = (primaryIsWater && wp.valid);
            const bool wantWaterOverlay =
                i == 0 && !isPortal &&
                ((useEnhancedWater && (wp.textureBlend > 1e-4 || wp.foamIntensity > 1e-4 || dynamicWaveFoam > 0.04)) ||
                 ((primaryIsWater || primaryIsSlime) && !useEnhancedWater && dynamicWaveFoam > 0.04));
            if (wantWaterOverlay)
            {
                const float4 layerOverlay = shadeWaterSurfaceLayer(
                    h, trWater, wBary, wp, rayCone, inDir, orientedSmoothN, trueTriN,
                    useEnhancedWater ? waterSurfaceN : normal, wpWaterfall, dynamicWaveFoam,
                    useEnhancedWater, primaryIsSlime, pix) * float4(throughput, 1.0);
                surfaceOverlay = float4(
                    layerOverlay.rgb + surfaceOverlay.rgb * (1.0 - layerOverlay.a),
                    saturate(layerOverlay.a + surfaceOverlay.a * (1.0 - layerOverlay.a)));
            }
        }

        float3 rayOrigin = h.hitPosition;
        bool doSplit = !wasSplit && !shaderGlassReflection;
        bool doRefraction = false;
        bool skipSeamSafeLaunch = false;
        int correctMotionVector = 0;
        float3x3 portalInLookAt = float3x3(1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0);
        float3x3 portalOutLookAt = portalInLookAt;

        if (isPortal)
        {
            const ShPortalInstance portal = portalInstances.g_portals[h.portalIndex];

            const float3 inCenter = portal.inPosition.xyz;
            const float3 inWorldOffset = h.hitPosition - inCenter;

            float3x3 inLookAt = lookAt(getPortalNormal(normal, inWorldOffset), globalUniform.worldUpVector.xyz);

            const float3 outCenter = portal.outPosition.xyz;
            const float3x3 outLookAt = lookAt(portal.outDirection.xyz,
                                              portal.outUp.xyz);

            portalInLookAt = inLookAt;
            portalOutLookAt = outLookAt;

            rayDir = mul(outLookAt, mul(transpose(inLookAt), rayDir));

            const float2 localOffset = float2(dot(inWorldOffset, getColumn(inLookAt, 0)),
                                              dot(inWorldOffset, getColumn(inLookAt, 1)));

            rayOrigin = outCenter + localOffset.x * getColumn(outLookAt, 0) + localOffset.y * getColumn(outLookAt, 1);

            wasPortal = true;
            doSplit = false;
        }
        else if (primaryIsWater && wp.valid)
        {
            const float ior = clamp(wp.ior, 1.0, 2.5);
            float3 waterN = waterSurfaceN;
            if (dot(inDir, waterN) >= -0.001)
            {
                waterN = orientedSmoothN;
            }
            float3 reflected = reflect(inDir, waterN);
            const float reflDotTri = dot(reflected, trueTriN);
            if (reflDotTri < 0.015)
            {
                reflected = safeNormalize(reflected + trueTriN * (0.015 - reflDotTri));
            }
            if (isHorizontalLiquid)
            {
                const float reflDotMacro = dot(reflected, macroLiquidUp);
                if (reflDotMacro < 0.03)
                {
                    reflected = safeNormalize(reflected + macroLiquidUp * (0.03 - reflDotMacro));
                }
            }
            const float nDotV = abs(dot(inDir, waterN));
            const float f0 = square((ior - 1.0) / (ior + 1.0));
            const float F = clamp((f0 + (1.0 - f0) * pow(1.0 - saturate(nDotV), 5.0)) * wp.reflection, 0.0, 1.0);
            const bool canRefract = isRefractFromFlags(h.geometryInstanceFlags);

            if (wpWaterfall)
            {
                doSplit = canRefract && !wasSplit;
                doRefraction = canRefract && (doSplit ? isPixOdd : true);
                if (doRefraction)
                {
                    const float3 refr1 = refract(inDir, waterN, 1.0 / ior);
                    float3 exitDir = inDir;
                    if (dot(refr1, refr1) > 0.0)
                    {
                        const float3 exitN = safeNormalize(lerp(orientedSmoothN, waterN, 0.35));
                        const float3 refr2 = refract(refr1, exitN, ior);
                        exitDir = dot(refr2, refr2) > 0.0 ? refr2 : refr1;
                    }
                    const float exitDotTri = dot(exitDir, trueTriN);
                    if (exitDotTri > -0.015)
                    {
                        exitDir = safeNormalize(exitDir - trueTriN * (exitDotTri + 0.015));
                    }
                    rayDir = safeNormalize(exitDir);

                    if (wp.thickness > 0.0 && dot(refr1, refr1) > 0.0 && dot(refr1, trueTriN) < -0.05)
                    {
                        const float unitScale = max(globalUniform.sceneUnitsPerHostUnit, 1e-3);
                        const float baseTMin = 2.5e-5 * unitScale;
                        const float pullback = min(2.5e-4 * unitScale, prevSegmentLen * 0.25);
                        const float3 safeOrigin = h.hitPosition - inDir * pullback;
                        const uint solidMask = getReflectionRefractionCullMask(instIndex, h.geometryInstanceFlags, true) &
                                               (~INSTANCE_MASK_REFRACT);
                        const float hAbove = max(dot(safeOrigin - h.hitPosition, trueTriN), 0.0);
                        const float cosIn = max(-dot(refr1, trueTriN), 0.05);
                        const float minCross = (hAbove + baseTMin) / cosIn;
                        const float maxShift = max(wp.thickness / max(cosIn, 0.15), minCross);

                        if (!hasClearanceBlocker(safeOrigin, refr1, 0.0,
                                                 minCross + 2.5e-4 * unitScale + 2.0 * baseTMin, solidMask))
                        {
                            const float shift = traceClearance(safeOrigin, refr1, maxShift, solidMask);
                            rayOrigin = safeOrigin + refr1 * max(shift, minCross);
                            skipSeamSafeLaunch = true;
                        }
                    }

                    const float3 slabExt = -log(max(wp.color, (float3)MEDIA_EXTINCTION_MIN_COLOR));
                    const float slabPath = max(wp.thickness, 0.02) / max(nDotV, 0.25);
                    const float3 slabTrans = exp(-slabPath * slabExt * (1.0 + 3.0 * (1.0 - wp.transparency)));
                    const float3 clarityTint = lerp(wp.color * 0.85, (float3)1.0, wp.transparency);
                    throughput *= (1.0 - F) * slabTrans * clarityTint;
                    correctMotionVector = 2;
                }
                else
                {
                    rayDir = reflected;
                    throughput *= F;
                    correctMotionVector = 1;
                }
                if (doSplit)
                {
                    throughput *= 2.0;
                    splitBranchAlphaWeight = doRefraction ? (2.0 * (1.0 - F)) : (2.0 * F);
                }
            }
            else if (currentRayMedia == MEDIA_TYPE_WATER || currentRayMedia == MEDIA_TYPE_ACID)
            {
                float3 refracted = refract(inDir, waterN, ior);
                if (dot(refracted, refracted) > 0.0 && dot(refracted, trueTriN) > -0.05)
                {
                    refracted = refract(inDir, trueTriN, ior);
                }
                if (!canRefract || dot(refracted, refracted) == 0.0 || dot(refracted, trueTriN) > -0.05)
                {
                    rayDir = reflected;
                    correctMotionVector = 1;
                }
                else
                {
                    const float nDotT = saturate(abs(dot(refracted, waterN)));
                    const float f = clamp((f0 + (1.0 - f0) * pow(1.0 - nDotT, 5.0)) * wp.reflection, 0.0, 1.0);
                    doSplit = !wasSplit;
                    doRefraction = doSplit ? isPixOdd : true;
                    if (doRefraction)
                    {
                        rayDir = refracted;
                        if (isHorizontalLiquid)
                        {
                            const float exitDotMacro = dot(rayDir, -macroLiquidUp);
                            if (exitDotMacro < 0.03)
                            {
                                rayDir = safeNormalize(rayDir + (-macroLiquidUp) * (0.03 - exitDotMacro));
                            }
                        }
                        throughput *= (1.0 - f);
                        currentRayMedia = MEDIA_TYPE_VACUUM;
                        correctMotionVector = 2;
                    }
                    else
                    {
                        rayDir = reflected;
                        throughput *= f;
                        correctMotionVector = 1;
                    }
                    if (doSplit)
                    {
                        throughput *= 2.0;
                        splitBranchAlphaWeight = doRefraction ? (2.0 * (1.0 - f)) : (2.0 * f);
                    }
                }
            }
            else
            {
                float3 refracted = refract(inDir, waterN, 1.0 / ior);
                if (dot(refracted, refracted) == 0.0 || dot(refracted, trueTriN) > -0.05)
                {
                    refracted = refract(inDir, trueTriN, 1.0 / ior);
                }
                doSplit = canRefract && !wasSplit;
                doRefraction = canRefract && (doSplit ? isPixOdd : true);
                if (doRefraction)
                {
                    rayDir = refracted;
                    throughput *= (1.0 - F);
                    currentRayMedia = newRayMedia;
                    activeWaterColor = wp.color;
                    activeWaterDensity = 1.0 + 3.0 * (1.0 - wp.transparency);
                    correctMotionVector = 2;
                }
                else
                {
                    rayDir = reflected;
                    throughput *= F;
                    correctMotionVector = 1;
                }
                if (doSplit)
                {
                    throughput *= 2.0;
                    splitBranchAlphaWeight = doRefraction ? (2.0 * (1.0 - F)) : (2.0 * F);
                }
            }
        }
        else if (primaryIsWater || primaryIsSlime)
        {
            const float ior = getIndexOfRefraction(primaryIsWater ? MEDIA_TYPE_WATER : MEDIA_TYPE_ACID);
            float3 waterN = normal;
            if (dot(inDir, waterN) >= -0.001)
            {
                waterN = orientedSmoothN;
            }
            float3 reflected = reflect(inDir, waterN);
            const float reflDotTri = dot(reflected, trueTriN);
            if (reflDotTri < 0.015)
            {
                reflected = safeNormalize(reflected + trueTriN * (0.015 - reflDotTri));
            }
            if (isHorizontalLiquid)
            {
                const float reflDotMacro = dot(reflected, macroLiquidUp);
                if (reflDotMacro < 0.03)
                {
                    reflected = safeNormalize(reflected + macroLiquidUp * (0.03 - reflDotMacro));
                }
            }
            const float nDotV = abs(dot(inDir, waterN));

            if (currentRayMedia == MEDIA_TYPE_WATER || currentRayMedia == MEDIA_TYPE_ACID)
            {
                float3 refracted = refract(inDir, waterN, ior);
                if (dot(refracted, refracted) > 0.0 && dot(refracted, trueTriN) > -0.05)
                {
                    refracted = refract(inDir, trueTriN, ior);
                }
                float ndv = 1.0 - (1.0 - nDotV) * 3.0;
                if (ndv <= 0.0 || dot(refracted, refracted) == 0.0 || dot(refracted, trueTriN) > -0.05)
                {
                    rayDir = reflected;
                    correctMotionVector = 1;
                }
                else
                {
                    const float f = pow(1.0 - ndv, 5.0);
                    doRefraction = (i == 0) ? isPixOdd : isPixOdd;
                    if (doRefraction)
                    {
                        rayDir = refracted;
                        if (isHorizontalLiquid)
                        {
                            const float exitDotMacro = dot(rayDir, -macroLiquidUp);
                            if (exitDotMacro < 0.03)
                            {
                                rayDir = safeNormalize(rayDir + (-macroLiquidUp) * (0.03 - exitDotMacro));
                            }
                        }
                        throughput *= (1.0 - f);
                        currentRayMedia = MEDIA_TYPE_VACUUM;
                        correctMotionVector = 2;
                    }
                    else
                    {
                        rayDir = reflected;
                        throughput *= f;
                        correctMotionVector = 1;
                    }
                    if (doSplit)
                    {
                        throughput *= 2.0;
                        splitBranchAlphaWeight = doRefraction ? (2.0 * (1.0 - f)) : (2.0 * f);
                    }
                }
            }
            else
            {
                float3 refracted = refract(inDir, waterN, 1.0 / ior);
                if (dot(refracted, refracted) == 0.0 || dot(refracted, trueTriN) > -0.05)
                {
                    refracted = refract(inDir, trueTriN, 1.0 / ior);
                }
                const float F = 0.1 + 0.9 * pow(1.0 - nDotV, 5.0);
                doSplit = (i == 0);
                doRefraction = isPixOdd;
                if (doRefraction)
                {
                    rayDir = refracted;
                    throughput *= (1.0 - F);
                    currentRayMedia = newRayMedia;
                    correctMotionVector = 2;
                }
                else
                {
                    rayDir = reflected;
                    throughput *= F;
                    correctMotionVector = 1;
                }
                if (doSplit)
                {
                    throughput *= 2.0;
                    splitBranchAlphaWeight = doRefraction ? (2.0 * (1.0 - F)) : (2.0 * F);
                }
            }
        }
        else if (primaryIsGlass)
        {
            // per-material refraction: a material may carry its own index, and a
            // slab thickness that moves where the ray leaves the pane
            const float ior = (h.glassParams.x > 0.0f) ? clamp(h.glassParams.x, 1.0f, 5.0f)
                                                       : getIndexOfRefraction(MEDIA_TYPE_GLASS);
            const float thickness = max(h.glassParams.y, 0.0f);
            float3 glassGeomN = h.normalGeom;
            float3 glassN = normal;

            float gnDotV = dot(rayDir, glassGeomN);
            if (gnDotV > 0)
            {
                glassGeomN = -glassGeomN;
                glassN = -glassN;
                gnDotV = -gnDotV;
            }

            float3 entryN = globalUniform.glassBlur != 0u ? glassGeomN : glassN;

            float3 reflected = reflect(rayDir, entryN);
            if (globalUniform.glassBlur == 0u && !isPixOdd && !wasSplit && dot(reflected, glassGeomN) < 0.01)
            {
                entryN = glassGeomN;
                reflected = reflect(rayDir, entryN);
            }
            const float nDotV = dot(rayDir, -entryN);
            const float F0 = pow((1.0 - ior) / (1.0 + ior), 2.0);
            float F = F0 + (1.0 - F0) * pow(1.0 - abs(nDotV), 5.0);
            if (dot(reflected, glassGeomN) < 0.01)
            {
                F = 0.0;
            }

            /* The checkerboard split carries the pane's two images: one field refracts (the
               transmission) and the other reflects, both Fresnel-weighted, and CmQ2Interleave
               reconstructs the pair. The traced copy writes its own hit's motion into the
               upscaler's motion buffer further down, so the FSR/TAAU history follows the surface
               the pixel shows instead of the pane that happens to cover it. */
            doSplit = globalUniform.glassBlur == 0u && !wasSplit;
            doRefraction = globalUniform.glassBlur == 0u && h.transparency > 0.0f && (doSplit ? isPixOdd : true);
            if (doRefraction)
            {
                const float3 refr1 = refract(rayDir, entryN, 1.0 / ior);

                if (dot(refr1, refr1) == 0.0)
                {
                    /* the sampled facet passes nothing: the ray reflects off it */
                    rayDir = reflected;
                    throughput *= F;
                    correctMotionVector = 1;
                }
                else
                {
                    const float3 refr2 = refract(refr1, glassGeomN, ior);

                    if (dot(refr2, refr2) > 0.0)
                    {
                        rayDir = refr2;
                        if (thickness > 0.0 && abs(ior - 1.0) >= 1e-3)
                        {
                            /* the pane has depth: the ray leaves it at the virtual far
                               face, pulled back in front of whatever the pane covers --
                               a wall at the junction closer than the thickness would
                               leave the next ray starting inside it, and the culled
                               back face would read as a hole */
                            const float cosT = max(-dot(refr1, entryN), 0.1);
                            const uint clearanceMask = getReflectionRefractionCullMask(instIndex, h.geometryInstanceFlags, true);

                            rayOrigin += refr1 * traceClearance(rayOrigin, refr1, thickness / cosT, clearanceMask);
                        }
                        /* The pane's transmission: transparency is how much light passes (0
                           blocks it outright) and the diffuse texture times the glass colour
                           is the tint it is filtered into. */
                        throughput *= (1.0 - F);
                        const float3 activeGlassColor = (i == 0) ? paneGlassColor : h.glassColor;
                        throughput *= glassTransmissionFilter(h.albedo, activeGlassColor, h.transparency);
                        correctMotionVector = 2;
                    }
                    else
                    {
                        /* total internal reflection at the far face */
                        rayDir = reflect(rayDir, entryN);
                        throughput *= F;
                        correctMotionVector = 1;
                    }
                }
            }
            else
            {
                rayDir = reflected;
                throughput *= F;
                correctMotionVector = 1;
            }

            traversalBlur = 0.0;

            if (doSplit)
            {
                throughput *= 2.0;
                splitBranchAlphaWeight = (correctMotionVector == 2) ? (2.0 * (1.0 - F)) : (2.0 * F);
            }
        }
        else
        {
            throughput *= h.albedo;
            rayDir = reflect(inDir, normal);
            if (dot(rayDir, orientedGeomN) < 0.01)
            {
                rayDir = reflect(inDir, orientedGeomN);
            }
            correctMotionVector = 1;
        }

        if (correctMotionVector == 1)
        {
            if (i == 0)
            {
                surfDeltaCurToPrev = getPrimaryHitDeltaCurToPrev(pix, h.hitPosition, h.instCustomIndex, cameraRayDir);
            }
            if (dot(surfDeltaCurToPrev, surfDeltaCurToPrev) > 0.0)
            {
                const float3 planeShift = (2.0 * dot(surfDeltaCurToPrev, orientedGeomN)) * orientedGeomN;
                virtualPosOffsetCurToPrev += mul(virtualMotionBasis, planeShift);
            }
            const float3 diffDir = inDir - rayDir;
            const float3 reflectN = (dot(diffDir, diffDir) > 1e-6) ? normalize(diffDir) : orientedGeomN;
            virtualMotionBasis = mul(virtualMotionBasis, makeHouseholderReflection(reflectN));
        }
        else if (isPortal)
        {
            virtualMotionBasis = mul(virtualMotionBasis, mul(portalInLookAt, transpose(portalOutLookAt)));
        }

        if (doSplit)
        {
            wasSplit = true;
        }

        uint launchMask = getReflectionRefractionCullMask(instIndex, h.geometryInstanceFlags, doRefraction);
        if (isHorizontalLiquid)
        {
            const bool enteringLiquid = doRefraction &&
                (currentRayMedia == MEDIA_TYPE_WATER || currentRayMedia == MEDIA_TYPE_ACID);
            if (enteringLiquid || liquidBounceCount >= 1u)
            {
                launchMask &= (~INSTANCE_MASK_REFRACT);
            }
            liquidBounceCount++;
        }
        float launchTMin = 2.5e-5 * globalUniform.sceneUnitsPerHostUnit;

        if (!isPortal && !skipSeamSafeLaunch && !doRefraction && primaryIsGlass)
        {
            const float pullback = min(2.5e-4 * globalUniform.sceneUnitsPerHostUnit, prevSegmentLen * 0.25);
            rayOrigin = h.hitPosition - inDir * pullback;
        }
        else if (!isPortal && !skipSeamSafeLaunch &&
                 (primaryIsWater || primaryIsSlime || (!doRefraction && primaryIsChrome)))
        {
            prepareSeamSafeReflRefrLaunch(
                h.hitPosition,
                (primaryIsWater || primaryIsSlime) ? trueTriN : orientedGeomN,
                inDir,
                rayDir,
                prevSegmentLen,
                doRefraction,
                primaryIsWater || primaryIsSlime,
                launchMask,
                rayOrigin,
                launchMask,
                launchTMin);
        }

        float4 glassSkipFilter = (float4)0.0;
        float3 glassSkipTint = (float3)0.0;
        float glassSkipMaxT = 0.0;
        if (wasSplit && doRefraction && primaryIsGlass && globalUniform.glassBlur == 0u && hasPrevGlassMeta)
        {
            const float unitScale = globalUniform.sceneUnitsPerHostUnit;
            const float expectedBrushPath =
                prevGlassThickness / max(abs(dot(rayDir, prevGlassGeomN)), 0.1);
            glassSkipFilter = float4(asfloat(prevGlassMat0A), 2.0, 0.0, 0.0);
            glassSkipTint = prevGlassColor;
            glassSkipMaxT = (prevGlassThickness > 0.0)
                ? (expectedBrushPath * 1.35 + 0.005 * unitScale)
                : (0.005 * unitScale);
        }

        currentPayload = traceReflectionRefractionRayWithMaskEx(
            rayOrigin, rayDir, launchMask, launchTMin,
            glassSkipFilter, glassSkipTint, glassSkipMaxT);
        rayStatsMark(RAY_STATS_CATEGORY_REFLECTION_REFRACTION);

        const bool segHitSurface = doesPayloadContainHitInfo(currentPayload);
        bool hitSkyBrush = false;
        float skySegDist = globalUniform.rayLength * 2.0;
        float segDist = 0.0;
        float rayLen = 0.0;
        float emis = 0.0;
        uint emisBlendCode = 0u;
        bool handledLightGlass = false;

        if (!segHitSurface)
        {
            hitSkyBrush = (q2ClassifyPayloadHit(currentPayload) == 2u);
            skySegDist = hitSkyBrush
                ? q2ComputePayloadHitDistance(currentPayload, rayOrigin)
                : (globalUniform.rayLength * 2.0);
            segDist = skySegDist;
        }
        else if (wasSplit && doRefraction && globalUniform.glassBlur == 0u && (i + 1 < maxIters))
        {
            int hitInstId, hitCustomIdx;
            int hitGeomIdx, hitPrimIdx;
            unpackInstanceIdAndCustomIndex(currentPayload.instIdAndIndex, hitInstId, hitCustomIdx);
            unpackGeometryAndPrimitiveIndex(currentPayload.geomAndPrimIndex, hitGeomIdx, hitPrimIdx);

            const uint hitFlags = getGeometryInstanceFlagsOnly(hitInstId, hitCustomIdx, hitGeomIdx);
            if ((hitFlags & GEOM_INST_FLAG_MEDIA_TYPE_GLASS) != 0u &&
                (hitFlags & (GEOM_INST_FLAG_IGNORE_REFRACT_AFTER | GEOM_INST_FLAG_PORTAL)) == 0u)
            {
                const int globalIdx = getGeometryIndex(hitInstId, hitCustomIdx, hitGeomIdx);
                const ShGeometryInstance inst = geometryInstances[globalIdx];
                rayStatsMarkStaticChunkFromGeom(inst.clusterOverride);
                if (inst.materials1A == MATERIAL_NO_TEXTURE)
                {
                    const float3 hitBary = float3(
                        1.0 - currentPayload.baryCoords.x - currentPayload.baryCoords.y,
                        currentPayload.baryCoords.x,
                        currentPayload.baryCoords.y);
                    const float3x3 positions = getOnlyCurPositions(globalIdx, hitCustomIdx, hitPrimIdx);
                    const float3 hitPos = mul(positions, hitBary);
                    float3 rawFaceN = safeNormalize(cross(
                        getColumn(positions, 1) - getColumn(positions, 0),
                        getColumn(positions, 2) - getColumn(positions, 0)));
                    if ((inst.flags & GEOM_INST_FLAG_INVERTED_NORMALS) != 0u)
                    {
                        rawFaceN *= -1.0;
                    }

                    const float segLen = length(hitPos - rayOrigin);
                    const float3 hitGeomN = (dot(rawFaceN, rayDir) > 0.0) ? -rawFaceN : rawFaceN;
                    const float unitScale = globalUniform.sceneUnitsPerHostUnit;
                    const bool sameGlassMat = hasPrevGlassMeta &&
                        (inst.materials0A == prevGlassMat0A) &&
                        all(abs(inst.materialColors[1].xyz - prevGlassColor) < (float3)0.01);

                    if (sameGlassMat && dot(rawFaceN, rayDir) > 0.0 && segLen <= 0.25 * unitScale)
                    {
                        h.hitPosition = hitPos;
                        h.normalGeom = rawFaceN;
                        h.normal = rawFaceN;
                        h.geometryInstanceFlags = inst.flags;
                        h.instCustomIndex = uint(hitCustomIdx);
                        h.portalIndex = PORTAL_INDEX_NONE;
                        h.albedo = (float3)1.0;
                        h.transparency = 1.0;
                        h.glassColor = (float3)1.0;
                        h.glassParams = float2(1.0, 0.0);
                        h.vertexEmission = (float3)0.0;
                        rayLen = segLen;
                        segDist = segLen;
                        virtualPos += cameraRayDir * segLen;
                        hasPrevGlassMeta = false;
                        handledLightGlass = true;
                    }
                    else if (globalUniform.reflectRefractMaxDepth >= 2)
                    {
                        float2 paneUv = (float2)0.0;
                        if (inst.materials0A != MATERIAL_NO_TEXTURE || inst.materials0B != MATERIAL_NO_TEXTURE)
                        {
                            paneUv = getSurfaceTexCoord(inst.flags,
                                getTriangleLayer0TexCoord(inst, hitCustomIdx, hitPrimIdx, hitBary));
                        }
                        const float mipLod = clamp(log2(max(rayCone.width, 1e-4) * 64.0), 0.0, 6.0);
                        float3 paneAlbedo = inst.materialColors[0].rgb;
                        if (inst.materials0A != MATERIAL_NO_TEXTURE)
                        {
                            paneAlbedo = clamp(paneAlbedo * getTextureSampleLod(inst.materials0A, paneUv, mipLod).rgb,
                                               (float3)0.0, (float3)1.0);
                        }
                        else
                        {
                            paneAlbedo = clamp(paneAlbedo, (float3)0.0, (float3)1.0);
                        }
                        const float paneTrans = (inst.materials0B != MATERIAL_NO_TEXTURE)
                            ? clamp(getTextureSampleLod(inst.materials0B, paneUv, mipLod).a, 0.0, 1.0)
                            : 1.0;

                        if (paneTrans > 0.0)
                        {
                            h.hitPosition = hitPos;
                            h.normalGeom = rawFaceN;
                            h.normal = rawFaceN;
                            h.geometryInstanceFlags = inst.flags;
                            h.instCustomIndex = uint(hitCustomIdx);
                            h.portalIndex = PORTAL_INDEX_NONE;
                            h.albedo = paneAlbedo;
                            h.transparency = paneTrans;
                            h.glassColor = inst.materialColors[1].xyz;
                            h.glassParams = inst.materialColors[2].xy;
                            h.vertexEmission = (float3)0.0;
                            rayLen = segLen;
                            segDist = segLen;
                            virtualPos += cameraRayDir * segLen;

                            prevGlassMat0A = inst.materials0A;
                            prevGlassColor = inst.materialColors[1].xyz;
                            prevGlassGeomN = hitGeomN;
                            prevGlassThickness = max(inst.materialColors[2].y, 0.0);
                            hasPrevGlassMeta = true;
                            handledLightGlass = true;
                        }
                    }
                }
            }
        }

        if (segHitSurface && !handledLightGlass)
        {
            int hitInstId, hitCustomIdx, hitGeomIdx, hitPrimIdx;
            unpackInstanceIdAndCustomIndex(currentPayload.instIdAndIndex, hitInstId, hitCustomIdx);
            unpackGeometryAndPrimitiveIndex(currentPayload.geomAndPrimIndex, hitGeomIdx, hitPrimIdx);
            rayStatsMarkHitChunk(hitInstId, hitCustomIdx, hitGeomIdx);

            float3 hitDeltaCurToPrev = (float3)0.0;
            h = getHitInfoWithRayCone_ReflectionRefraction(
                currentPayload, rayCone,
                rayOrigin, rayDir, cameraRayDir,
                virtualMotionBasis,
                virtualPosOffsetCurToPrev,
                virtualPos,
                hitDeltaCurToPrev,
                rayLen,
                motionCurToPrev, motionDepthLinearCurToPrev,
                emis,
                emisBlendCode,
                traversalBlur
            );
            surfDeltaCurToPrev = hitDeltaCurToPrev;
            {
                const float stainLod = clamp(log2(max(rayCone.width + rayCone.spreadAngle * rayLen, 1e-4) * float(SURFACE_STAIN_TILE_INTERIOR)), 0.0, 2.0);
                float3 stainEmis;
                applySurfaceStainForPayload(currentPayload, h.hitPosition, h.normalGeom, h.instCustomIndex, h.geometryInstanceFlags, stainLod, (globalUniform.surfaceStainWetReflections != 0u), h.normal, h.albedo, h.metallic, h.roughness, h.subsurface, stainEmis);
                h.vertexEmission += stainEmis;
                float3 decalEmis;
                applyTracedDecals(h.hitPosition, h.instCustomIndex, h.geometryInstanceFlags, stainLod * 0.5, h.albedo, decalEmis);
                h.vertexEmission = max(h.vertexEmission, decalEmis);
            }
            segDist = rayLen;
        }

        if (reflRefrEnableParticlesAndSmoke != 0u)
        {
            /* The particle stand-ins between the pane and the segment end: blended front-to-back
               across CPU proxies, GPU particles, and volumetric smoke along [rayOrigin, rayOrigin + dir * segDist]. */
            const float4 segLayer = q2TraceSegmentParticlesAndSmoke(
                rayOrigin, rayDir, segDist, currentRayMedia, activeWaterColor, activeWaterDensity, pix);
            q2FoldSegmentParticleSmokeLayer(segLayer, throughput, primaryRouteToParticleLayer,
                                            particleLayerAccum, q2Transparent);
        }

        if (!segHitSurface)
        {
            const float skyLod = primaryIsGlass && globalUniform.glassBlur == 0u ? 0.0 : h.roughness * (SKY_MIP_COUNT - 1.0);
            const float3 env = getSkyVisibleFiltered(rayDir, skyLod);
            q2Transparent = q2AlphaBlendPremultiplied(q2Transparent, float4(env * throughput, 1.0));

            uint4 q2SegFog1, q2SegFog2;
            q2FindFogVolumes(rayOrigin, rayDir, 0.0, 25000.0, q2SegFog1, q2SegFog2);
            q2FogAccum = q2AlphaBlendPremultiplied(q2FogAccum, q2SegmentFog(q2SegFog1, q2SegFog2, 25000.0));

            if (correctMotionVector == 2 && isPixOdd)
            {
                const int2 refrPix = getRegularPixFromCheckerboardPix(pix);
                const int2 pairPix = int2(refrPix.x + (refrPix.x % 2 == 0 ? 1 : -1), refrPix.y);
                framebufDepthNdc[refrPix] = (float4)1.0;
                framebufDepthNdc[pairPix] = (float4)1.0;
#if defined(DESC_SET_OCCLUDER_DEPTH)
                const float occDist = hitSkyBrush
                    ? (fullPathLength + skySegDist)
                    : (globalUniform.rayLength * 2.0);
                g_occluderDepth[refrPix] = occDist;
                g_occluderDepth[pairPix] = occDist;
#endif
            }

            storeSky(pix, rayDir, true, throughput, wasSplit, cameraRayDir, q2FogAccum, false, currentRayMedia);
            storeQ2GBuffer(pix, (float3)0.0, 1.0, (float2)0.0, (float3)1.0, (float4)0.0, 0.0, 1.0, -globalUniform.rayLength * 2.0, q2HalfConeAngle, globalUniform.rayLength * 2.0,
                           q2Transparent.rgb, q2Transparent.a, q2FogAccum, ~0u);

            /* The transport's spare RGB carries the segment's own origin to the
               god-rays reflection pass, whose sky continuation would otherwise
               march from the camera and count the primary segment twice. */
            if (q2NeedGodRays())
            {
                framebufQ2GodRaysThroughputDist[pix] = float4(rayOrigin, globalUniform.rayLength * 2.0);
            }
            q2FlushParticleLayerAndPaint(
                pix, primaryRouteToParticleLayer, particleLayerAccum, splitBranchAlphaWeight, surfaceOverlay);
            return;
        }

        uint4 q2SegFog1, q2SegFog2;
        q2FindFogVolumes(rayOrigin, rayDir, 0.0, rayLen, q2SegFog1, q2SegFog2);
        q2FogAccum = q2AlphaBlendPremultiplied(q2FogAccum, q2SegmentFog(q2SegFog1, q2SegFog2, rayLen));

        hitInfoWasOverwritten = true;
        if (correctMotionVector == 2 && isPixOdd)
        {
            pathReachedRefraction = true;
            refrHitPosition = h.hitPosition;
        }
        lastSegmentEntryThroughput = throughput;
        if (currentRayMedia == MEDIA_TYPE_WATER)
        {
            const float3 ext = -log(max(activeWaterColor, (float3)MEDIA_EXTINCTION_MIN_COLOR));
            throughput *= exp(-rayLen * ext * activeWaterDensity);
        }
        else
        {
            throughput *= getMediaTransmittance(currentRayMedia, rayLen);
        }
        propagateRayCone(rayCone, rayLen);
        fullPathLength += rayLen;
        q2LastSegmentLen = rayLen;
        prevHitPosition = h.hitPosition;
        const float3 segEmission = (h.albedo * emis + h.vertexEmission) * throughput;
        screenEmission += segEmission;
        const float segEmisLum = getLuminance(segEmission);
        if (emisBlendCode != 0u && (pathEmisBlendCode == 0u || segEmisLum >= pathEmisBestLum))
        {
            pathEmisBlendCode = emisBlendCode;
            pathEmisBestLum = max(pathEmisBestLum, segEmisLum);
        }
        acidFog += getGlowingMediaFog(currentRayMedia, rayLen) * (doSplit ? 2.0 : 1.0);
    }


    q2FlushParticleLayerAndPaint(
        pix, primaryRouteToParticleLayer, particleLayerAccum, splitBranchAlphaWeight, surfaceOverlay);
    if (!hitInfoWasOverwritten)
    {
        return;
    }

    framebufIsSky[pix]                      = (uint4)0;
    framebufAlbedo[getRegularPixFromCheckerboardPix(pix)] = float4(h.albedo, h.cavityOcclusion);
    imageStoreScreenEmisRT(
        getRegularPixFromCheckerboardPix(pix),
        max(screenEmission + (globalUniform.cameraMediaType != MEDIA_TYPE_ACID ? acidFog * 0.05 : (float3)0.0), (float3)0.0));
    imageStoreAcidFogRT(getRegularPixFromCheckerboardPix(pix), max(acidFog, (float3)0.0));
    imageStoreNormal(                       pix, h.normal);
    imageStoreNormalGeometry(               pix, h.normalGeom);
    framebufMetallicRoughness[pix]          = float4(h.metallic, h.roughness, 0, 0);
    framebufDepthWorld[pix]                 = (float4)fullPathLength;
    if (pathReachedRefraction)
    {
        const float4 refrClipPos = mul(mul(globalUniform.projection, globalUniform.view), float4(refrHitPosition, 1.0));
        const float refrDepthNdc = clamp(refrClipPos.z / refrClipPos.w + 1e-5, 0.0, 1.0);
        const int2 refrPix = getRegularPixFromCheckerboardPix(pix);
        const int2 pairPix = int2(refrPix.x + (refrPix.x % 2 == 0 ? 1 : -1), refrPix.y);
        framebufDepthNdc[refrPix] = (float4)refrDepthNdc;
        framebufDepthNdc[pairPix] = (float4)refrDepthNdc;
#if defined(DESC_SET_OCCLUDER_DEPTH)
        g_occluderDepth[refrPix] = fullPathLength;
        g_occluderDepth[pairPix] = fullPathLength;
#endif
    }
    framebufMotion[pix]                     = float4(motionCurToPrev, motionDepthLinearCurToPrev, 0.0);
    /* The upscaler reprojects what the pixel shows, and for a pane that is the refracted hit,
       not the pane surface the primary pass wrote its own motion vector for. Without this the
       FSR/TAAU history follows the pane and smears the transmitted image. */
    framebufMotionDlss[getRegularPixFromCheckerboardPix(pix)] = float4(getMotionVectorForUpscaler(motionCurToPrev), 0.0, 0.0);
    framebufSurfacePosition[pix]            = float4(h.hitPosition, asfloat(h.instCustomIndex));
    framebufVisibilityBuffer[pix]           = packVisibilityBuffer(currentPayload);
    framebufViewDirection[pix]              = float4(rayDir, 0.0);
    framebufPrimaryToReflRefr[pix]          = uint4(primaryToReflRefrBuf, pathEmisBlendCode);
    framebufThroughput[pix]                 = float4(throughput, (wasSplit ? 1.0 : -1.0) * (1.0 + float(currentRayMedia)));

    storeQ2GBuffer(pix, h.albedo, h.transparency, h.glassParams, h.glassColor, h.subsurface, h.metallic, h.roughness,
                   -fullPathLength, q2HalfConeAngle, q2LastSegmentLen,
                   q2Transparent.rgb, q2Transparent.a, q2FogAccum, h.cluster);
    if (q2NeedGodRays())
    {
        framebufQ2GodRaysThroughputDist[pix] = float4(lastSegmentEntryThroughput, q2LastSegmentLen);
    }
}
#endif

#endif
