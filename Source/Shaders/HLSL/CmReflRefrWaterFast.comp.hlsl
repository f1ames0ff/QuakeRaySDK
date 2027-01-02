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
// Lightweight single-bounce compute shader for horizontal water/acid tiles (Queue 0)
// with Wave32 even/odd parity separation (Wave 0 = reflect, Wave 1 = refract),
// opaque fast-path, fast cubemap sky miss, and Relief POM disabled.
// SurfaceStains and traced decals remain active through water walls and reflections.

[[vk::constant_id(0)]] const uint maxAlbedoLayerCount = 0;
#define MATERIAL_MAX_ALBEDO_LAYERS maxAlbedoLayerCount

#define COMPUTE_SHADER_INLINE_RT 1
#define Q2_REFL_REFR_SHADER
#define HITINFO_REFL_WATER_FAST 1

#define DESC_SET_TLAS 0
#define DESC_SET_FRAMEBUFFERS 1
#define DESC_SET_GLOBAL_UNIFORM 2
#define DESC_SET_VERTEX_DATA 3
#define DESC_SET_TEXTURES 4
#define DESC_SET_RANDOM 5
#define DESC_SET_LIGHT_SOURCES 6
#define DESC_SET_CUBEMAPS 7
#define DESC_SET_RENDER_CUBEMAP 8
#define DESC_SET_RAY_STATS 11
#define DESC_SET_SURFACE_STAINS 12
#define DESC_SET_LIQUID_WAVES 13
#define DESC_SET_OCCLUDER_DEPTH 14
#define LIGHT_SAMPLE_METHOD (LIGHT_SAMPLE_METHOD_NONE)

#include "ShaderCommonHLSLFunc.hlsli"
#include "RaygenCommon.hlsli"
#include "Q2Fog.hlsli"
#include "Q2Asvgf.hlsli"
#include "SkyMotion.hlsli"
#include "Q2ClusterLights.hlsli"
#include "SurfaceStains.hlsli"
#include "LiquidWaves.hlsli"
#include "WaterMaterial.hlsli"

[[vk::binding(0, DESC_SET_OCCLUDER_DEPTH), vk::image_format("r32f")]] RWTexture2D<float> g_occluderDepth;
[[vk::binding(1, DESC_SET_OCCLUDER_DEPTH)]] RWStructuredBuffer<uint> g_reflRefrActiveTiles;
[[vk::binding(2, DESC_SET_OCCLUDER_DEPTH)]] RWStructuredBuffer<uint> g_reflRefrIndirectArgs;

float wfComputePayloadHitDistance(const ShPayload pl, const float3 rayOrigin)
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

bool wfNeedLegacyGi()
{
    return (globalUniform.finalGatherParams.x == 0u) ||
           ((globalUniform.debugShowFlags & (1u << 19)) != 0u);
}

bool wfNeedGradient()
{
    return (globalUniform.fltEnable.x >= 0.5) && (globalUniform.fltEnable.y < 0.5);
}

bool wfNeedReflRefr()
{
    return ((globalUniform.sceneFeatureParams.x & SCENE_FEATURE_HAS_REFL_REFR) != 0u) ||
           wfNeedGradient() || wfNeedLegacyGi();
}

bool wfNeedGodRays()
{
    return (globalUniform.sceneFeatureParams.x &
            (SCENE_FEATURE_HAS_GOD_RAYS | SCENE_FEATURE_HAS_WATER_OR_ACID |
             SCENE_FEATURE_HAS_REFL_REFR)) != 0u;
}

void wfStoreQ2GBuffer(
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
    const bool needReflRefr = wfNeedReflRefr();
    const bool needSss = (sceneFeatures & SCENE_FEATURE_HAS_SUBSURFACE) != 0u;
    const bool needFogVolumes = (sceneFeatures & (SCENE_FEATURE_HAS_FOG_VOLUMES |
                                                  SCENE_FEATURE_HAS_WATER_OR_ACID)) != 0u;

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
    if (wfNeedGodRays())
    {
        framebufQ2GodRaysThroughputDist[pix] = float4(1.0, 1.0, 1.0, distToLight);
    }
    if (wfNeedGradient())
    {
        framebufQ2RngSeed[pix] = (uint4)getRandomSeed(pix, globalUniform.frameId);
    }
    if (needFogVolumes)
    {
        framebufQ2FogAccum[pix] = fogAccum;
    }
    framebufQ2Cluster[pix] = (uint4)packQ2Cluster(cluster);
}

void wfStoreSky(
    const int2 pix, const float3 rayDir, const float3 throughput,
    const float3 motionRayDir, const uint segmentMedia, const bool wasSplit)
{
    const int2 regPix = getRegularPixFromCheckerboardPix(pix);
    framebufIsSky[pix] = (uint4)1;
    const float3 albedo = getSkyVisibleFast(rayDir, 0.0);
    framebufAlbedo[regPix] = float4(albedo, 0.0);

    const float2 m = getMotionForInfinitePoint(motionRayDir);
    imageStoreNormal(pix, (float3)0.0);
    imageStoreNormalGeometry(pix, (float3)0.0);
    framebufMetallicRoughness[pix] = (float4)0.0;
    framebufMotion[pix] = float4(m, 0.0, 0.0);
    framebufSurfacePosition[pix] = (float4)SURFACE_POSITION_INCORRECT;
    framebufVisibilityBuffer[pix] = uint4(UINT32_MAX, UINT32_MAX, 0u, 0u);
    framebufViewDirection[pix] = float4(rayDir, 0.0);
    imageStoreScreenEmisRT(regPix, (float3)0.0);
    if ((globalUniform.sceneFeatureParams.x & (SCENE_FEATURE_HAS_FOG_VOLUMES | SCENE_FEATURE_HAS_WATER_OR_ACID)) != 0u)
    {
        imageStoreAcidFogRT(regPix, (float3)0.0);
    }
    framebufMotionDlss[regPix] = float4(m, 0.0, 0.0);
    framebufThroughput[pix] = float4(throughput, (wasSplit ? 1.0 : -1.0) * (1.0 + float(segmentMedia)));
}

float3 wfGetWaterNormalLegacy(
    const RayCone rayCone, const float3 rayDir, const float3 normalGeom, const float3 position)
{
    const float3 worldUp = safeNormalize(globalUniform.worldUpVector.xyz);
    const float3x3 basis = getONB(normalGeom);
    const float verticality = 1.0 - abs(dot(normalGeom, worldUp));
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

    const float2 flowSpeedVertical = 10.0 * float2(dot(getColumn(basis, 0), worldUp),
                                                   dot(getColumn(basis, 1), worldUp));
    const float uvScale = 0.05 / globalUniform.waterTextureAreaScale;
    const float2 speed0 = uvScale * lerp((float2)1.0, flowSpeedVertical, verticality) * globalUniform.waterWaveSpeed;
    const float2 speed1 = -0.9 * speed0 * lerp(1.0, -0.1, verticality);
    const float derivU = globalUniform.waterTextureDerivativesMultiplier * 0.5 * uvScale *
                         getWaterDerivU(rayCone, rayDir, normalGeom);

    float3 n0 = getTextureSampleDerivU(globalUniform.waterNormalTextureIndex, uvScale * baseUV + globalUniform.time * speed0, derivU).xyz;
    n0.xy = n0.xy * 2.0 - (float2)1.0;
    float3 n1 = getTextureSampleDerivU(globalUniform.waterNormalTextureIndex, 0.8 * uvScale * baseUV + globalUniform.time * speed1, derivU).xyz;
    n1.xy = n1.xy * 2.0 - (float2)1.0;
    float3 n2 = getTextureSampleDerivU(globalUniform.waterNormalTextureIndex, 0.1 * (uvScale * baseUV + speed0 * sin(globalUniform.time * 0.5)), derivU).xyz;
    n2.xy = n2.xy * 2.0 - (float2)1.0;

    const float3 n = normalize(float3(0.0, 0.0, 1.0) + globalUniform.waterWaveStrength * (0.25 * n0 + 0.2 * n1 + 0.1 * n2));
    return mul(basis, n);
}

float3x3 wfMakeHouseholderReflection(const float3 n)
{
    return float3x3(
        1.0 - 2.0 * n.x * n.x, -2.0 * n.x * n.y,       -2.0 * n.x * n.z,
        -2.0 * n.y * n.x,       1.0 - 2.0 * n.y * n.y, -2.0 * n.y * n.z,
        -2.0 * n.z * n.x,      -2.0 * n.z * n.y,        1.0 - 2.0 * n.z * n.z);
}

[numthreads(8, 8, 1)]
void main(uint3 groupID : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    if (globalUniform.reflectRefractMaxDepth == 0u)
    {
        return;
    }

    const uint packedTile = g_reflRefrActiveTiles[groupID.x];
    const uint tileX = packedTile & 0x7FFFu;
    const uint tileY = (packedTile >> 15u) & 0x7FFFu;
    // Remap lanes so Wave 0 handles all 32 even (reflect) pixels and Wave 1 handles all 32 odd (refract) pixels.
    const uint parity = groupIndex >> 5u;
    const uint lane = groupIndex & 31u;
    const uint localY = lane >> 2u;
    const uint localX = ((lane & 3u) << 1u) | ((localY & 1u) ^ parity);
    const int2 pix = int2(int(tileX) * 8 + int(localX),
                          int(tileY) * 8 + int(localY));
    if (pix.x < 0 || pix.y < 0 ||
        pix.x >= int(globalUniform.renderWidth) ||
        pix.y >= int(globalUniform.renderHeight))
    {
        return;
    }

    if (framebufIsSky.Load(pix).r != 0u)
    {
        return;
    }

    const uint2 primaryToReflRefrRaw = framebufPrimaryToReflRefr.Load(pix).xy;
    const uint primaryFlags = primaryToReflRefrRaw.x;
    const uint primaryPortalIndex = unpackPrimaryPortalIndex(primaryToReflRefrRaw.y);
    const bool primaryIsWater = (primaryFlags & GEOM_INST_FLAG_MEDIA_TYPE_WATER) != 0u;
    const bool primaryIsSlime = (primaryFlags & GEOM_INST_FLAG_MEDIA_TYPE_ACID) != 0u;
    if (!primaryIsWater && !primaryIsSlime)
    {
        return;
    }

    const int2 regPix = getRegularPixFromCheckerboardPix(pix);

    const float2 inUV = getPixelUVWithJitter(pix);
    const float3 cameraRayDir = getRayDir(inUV);

    ShHitInfo h;
    const float4 primAlbedoEnc = framebufAlbedo.Load(regPix);
    h.albedo = primAlbedoEnc.rgb;
    h.cavityOcclusion = primAlbedoEnc.a;
    h.hitPosition = framebufSurfacePosition.Load(pix).xyz;
    h.geometryInstanceFlags = primaryFlags;
    h.portalIndex = primaryPortalIndex;
    h.normalGeom = decodeNormal(framebufNormalGeometry.Load(pix).r);
    h.normal = decodeNormal(framebufNormal.Load(pix).r);
    h.metallic = framebufMetallicRoughness.Load(pix).r;
    h.roughness = framebufMetallicRoughness.Load(pix).g;
    const float3 motionBuf = framebufMotion.Load(pix).rgb;
    float2 motionCurToPrev = motionBuf.rg;
    float motionDepthLinearCurToPrev = motionBuf.b;
    const float firstHitDepthLinear = abs(framebufQ2ViewDepth.Load(pix).r);
    float3 screenEmission = decodeE5B9G9R9(framebufScreenEmisRT.Load(regPix).r);
    uint pathEmisBlendCode = unpackPrimaryEmisBlendCode(primaryToReflRefrRaw.y);
    float pathEmisBestLum = getLuminance(screenEmission);
    float3 acidFog = decodeE5B9G9R9(framebufAcidFogRT.Load(regPix).r);
    float3 throughput = framebufThroughput.Load(pix).rgb;
    ShPayload currentPayload;
    currentPayload.instIdAndIndex = framebufVisibilityBuffer.Load(pix).r;

    const float4 q2BounceThroughput = framebufQ2BounceThroughput.Load(pix);
    const float q2HalfConeAngle = q2BounceThroughput.w;
    float4 q2Transparent = framebufQ2Transparent.Load(pix);
    const uint fogMask = SCENE_FEATURE_HAS_FOG_VOLUMES | SCENE_FEATURE_HAS_WATER_OR_ACID;
    float4 q2FogAccum = ((globalUniform.sceneFeatureParams.x & fogMask) != 0u)
        ? framebufQ2FogAccum.Load(pix)
        : (float4)0.0;

    RayCone rayCone;
    rayCone.width = 0.0;
    rayCone.spreadAngle = globalUniform.cameraRayConeSpreadAngle;
    propagateRayCone(rayCone, firstHitDepthLinear);

    h.cluster = unpackQ2Cluster(framebufQ2Cluster[pix].r);
    const uint rawCustomIdx = unpackInstanceIdAndCustomIndex(currentPayload.instIdAndIndex).y;
    const uint directDynamicFlag =
        ((rawCustomIdx & uint(INSTANCE_CUSTOM_INDEX_FLAG_DIRECT_GEOM)) != 0u) ? uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC) : 0u;
    const uint movableCustomFlag =
        ((h.geometryInstanceFlags & GEOM_INST_FLAG_IS_MOVABLE) != 0u) ? SURFACE_FLAG_MOVABLE : 0u;
    h.instCustomIndex = (rawCustomIdx & uint(INSTANCE_CUSTOM_INDEX_FLAGS_MASK)) | directDynamicFlag | movableCustomFlag;
    h.emission = 0.0;

    const bool isPixOdd = (parity != 0u);
    const float3 inDir = cameraRayDir;
    const float3 orientedGeomN = (dot(h.normalGeom, -inDir) < 0.0) ? -h.normalGeom : h.normalGeom;
    const float3 loopWorldUp = safeNormalize(globalUniform.worldUpVector.xyz);

    int wInstId = 0, wCustomIdx = 0, wGeomIdx = 0, wPrimIdx = 0;
    float2 wBary = (float2)0.0;
    unpackVisibilityBufferRay(framebufVisibilityBuffer.Load(pix),
                              globalUniform.cameraPosition.xyz, cameraRayDir,
                              wInstId, wCustomIdx, wGeomIdx, wPrimIdx, wBary);
    const int wGlobalIdx = getGeometryIndex(wInstId, wCustomIdx, wGeomIdx);
    const ShGeometryInstance wInst = geometryInstances[wGlobalIdx];
    const uint wTexId = wInst.materials0A;
    const float3x3 wPositions = getOnlyCurPositions(wGlobalIdx, wCustomIdx, wPrimIdx);
    float3 trueTriN = orientedGeomN;
    const float3 rawTriN = cross(
        getColumn(wPositions, 1) - getColumn(wPositions, 0),
        getColumn(wPositions, 2) - getColumn(wPositions, 0));
    if (dot(rawTriN, rawTriN) > 0.0)
    {
        trueTriN = safeNormalize(rawTriN);
        if (dot(trueTriN, inDir) > 0.0)
        {
            trueTriN = -trueTriN;
        }
    }

    float3 orientedSmoothN = dot(h.normalGeom, trueTriN) >= 0.0 ? h.normalGeom : -h.normalGeom;
    const float smoothIn = dot(inDir, orientedSmoothN);
    if (smoothIn > -0.02)
    {
        orientedSmoothN = safeNormalize(orientedSmoothN - inDir * (smoothIn + 0.02));
    }
    const float upDotSmooth = dot(orientedSmoothN, loopWorldUp);
    const float3 macroLiquidUp = (upDotSmooth >= 0.0) ? loopWorldUp : -loopWorldUp;

    bool hasDynamicWave = false;
    float3 wavePerturb = (float3)0.0;
    if (abs(upDotSmooth) >= 0.55)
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
        }
    }

    ShWaterParams wp;
    wp.valid = false;
    float3 waterN = orientedSmoothN;
    if (primaryIsWater)
    {
        wp = unpackWaterParamsFromInstance(wInst);
        if (wp.valid)
        {
            waterN = getWaterNormalEnhanced(
                rayCone, inDir, orientedSmoothN, h.hitPosition, false, wp, false);
        }
        else
        {
            waterN = wfGetWaterNormalLegacy(rayCone, inDir, orientedSmoothN, h.hitPosition);
        }
    }
    else
    {
        waterN = wfGetWaterNormalLegacy(rayCone, inDir, orientedSmoothN, h.hitPosition);
    }

    if (hasDynamicWave)
    {
        const float3 candidateWaterN = safeNormalize(waterN + wavePerturb);
        if (dot(candidateWaterN, orientedSmoothN) > 0.1)
        {
            waterN = candidateWaterN;
        }
    }

    float4 surfaceOverlay = (float4)0.0;
    if (primaryIsWater && wp.valid && wp.textureBlend > 1e-4)
    {
        surfaceOverlay = shadeWaterSurfaceLayer(
            h, wInstId, wCustomIdx, wGeomIdx, wPrimIdx, wTexId, wBary, wp, rayCone, inDir,
            orientedSmoothN, trueTriN, waterN, true) * float4(throughput, 1.0);
    }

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
    const float reflDotMacro = dot(reflected, macroLiquidUp);
    if (reflDotMacro < 0.03)
    {
        reflected = safeNormalize(reflected + macroLiquidUp * (0.03 - reflDotMacro));
    }

    const float nDotV = abs(dot(inDir, waterN));
    uint currentRayMedia = MEDIA_TYPE_VACUUM;
    float3 activeWaterColor = globalUniform.waterColorAndDensity.rgb;
    float activeWaterDensity = 1.0;
    float3 rayDir = reflected;
    bool doRefraction = false;
    bool wasSplit = true;
    uint correctMotionVector = 1u;

    if (primaryIsWater && wp.valid)
    {
        const float ior = clamp(wp.ior, 1.0, 2.5);
        const float f0 = square((ior - 1.0) / (ior + 1.0));
        const float F = clamp((f0 + (1.0 - f0) * pow(1.0 - saturate(nDotV), 5.0)) * wp.reflection, 0.0, 1.0);
        const bool canRefract = isRefractFromFlags(h.geometryInstanceFlags);
        wasSplit = canRefract;
        doRefraction = canRefract && isPixOdd;
        if (doRefraction)
        {
            float3 refracted = refract(inDir, waterN, 1.0 / ior);
            if (dot(refracted, refracted) == 0.0 || dot(refracted, trueTriN) > -0.05)
            {
                refracted = refract(inDir, trueTriN, 1.0 / ior);
            }
            rayDir = refracted;
            throughput *= (1.0 - F);
            currentRayMedia = getMediaTypeFromFlags(h.geometryInstanceFlags);
            activeWaterColor = wp.color;
            activeWaterDensity = 1.0 + 3.0 * (1.0 - wp.transparency);
            correctMotionVector = 2u;
        }
        else
        {
            throughput *= F;
        }
        if (canRefract)
        {
            throughput *= 2.0;
        }
    }
    else
    {
        const float ior = getIndexOfRefraction(primaryIsWater ? MEDIA_TYPE_WATER : MEDIA_TYPE_ACID);
        const float F = 0.1 + 0.9 * pow(1.0 - nDotV, 5.0);
        doRefraction = isPixOdd;
        if (doRefraction)
        {
            float3 refracted = refract(inDir, waterN, 1.0 / ior);
            if (dot(refracted, refracted) == 0.0 || dot(refracted, trueTriN) > -0.05)
            {
                refracted = refract(inDir, trueTriN, 1.0 / ior);
            }
            rayDir = refracted;
            throughput *= (1.0 - F);
            currentRayMedia = getMediaTypeFromFlags(h.geometryInstanceFlags);
            correctMotionVector = 2u;
        }
        else
        {
            throughput *= F;
        }
        throughput *= 2.0;
    }

    const uint instIndex = rawCustomIdx & uint(INSTANCE_CUSTOM_INDEX_FLAGS_MASK);
    uint launchMask = getReflectionRefractionCullMask(instIndex, h.geometryInstanceFlags, doRefraction);
    if (doRefraction && (currentRayMedia == MEDIA_TYPE_WATER || currentRayMedia == MEDIA_TYPE_ACID))
    {
        launchMask &= (~INSTANCE_MASK_REFRACT);
    }

    const float unitScale = globalUniform.sceneUnitsPerHostUnit;
    const float baseTMin = 2.5e-5 * unitScale;
    const float pullback = min(2.5e-4 * unitScale, firstHitDepthLinear * 0.25);
    float3 rayOrigin = h.hitPosition - inDir * pullback;
    float launchTMin = baseTMin;
    if (doRefraction)
    {
        if ((launchMask & INSTANCE_MASK_REFRACT) == 0u)
        {
            launchTMin = 0.0;
        }
        else if (abs(dot(inDir, trueTriN)) > 0.12)
        {
            const float hAbove = max(dot(rayOrigin - h.hitPosition, trueTriN), 0.0);
            const float cosExit = max(-dot(rayDir, trueTriN), 0.05);
            rayOrigin += rayDir * ((hAbove + baseTMin) / cosExit);
        }
    }

    ShPayload currentPayloadHit = traceReflectionRefractionRayWithMaskEx(
        rayOrigin, rayDir, launchMask, launchTMin, (float4)0.0, (float3)0.0, 0.0);
    rayStatsMark(RAY_STATS_CATEGORY_REFLECTION_REFRACTION);

    const bool segHitSurface = doesPayloadContainHitInfo(currentPayloadHit);
    bool hitSkyBrush = false;
    float skySegDist = globalUniform.rayLength * 2.0;
    float segDist = 0.0;
    float rayLen = 0.0;
    float emis = 0.0;
    uint emisBlendCode = 0u;

    if (!segHitSurface)
    {
        hitSkyBrush = (q2ClassifyPayloadHit(currentPayloadHit) == 2u);
        skySegDist = hitSkyBrush
            ? wfComputePayloadHitDistance(currentPayloadHit, rayOrigin)
            : (globalUniform.rayLength * 2.0);
        segDist = skySegDist;
    }
    else
    {
        int hitInstId, hitCustomIdx, hitGeomIdx, hitPrimIdx;
        unpackInstanceIdAndCustomIndex(currentPayloadHit.instIdAndIndex, hitInstId, hitCustomIdx);
        unpackGeometryAndPrimitiveIndex(currentPayloadHit.geomAndPrimIndex, hitGeomIdx, hitPrimIdx);
        rayStatsMarkHitChunk(hitInstId, hitCustomIdx, hitGeomIdx);

        float3x3 virtualMotionBasis = float3x3(1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0);
        if (correctMotionVector == 1u)
        {
            const float3 diffDir = inDir - rayDir;
            const float3 reflectN = (dot(diffDir, diffDir) > 1e-6) ? normalize(diffDir) : orientedGeomN;
            virtualMotionBasis = wfMakeHouseholderReflection(reflectN);
        }

        float3 hitDeltaCurToPrev = (float3)0.0;
        h = getHitInfoWithRayCone_ReflectionRefraction(
            currentPayloadHit, rayCone,
            rayOrigin, rayDir, cameraRayDir,
            virtualMotionBasis,
            (float3)0.0,
            h.hitPosition,
            hitDeltaCurToPrev,
            rayLen,
            motionCurToPrev, motionDepthLinearCurToPrev,
            emis,
            emisBlendCode,
            0.0,
            false);

        const float stainLod = clamp(
            log2(max(rayCone.width + rayCone.spreadAngle * rayLen, 1e-4) * float(SURFACE_STAIN_TILE_INTERIOR)),
            0.0, 2.0);
        float3 stainEmis;
        applySurfaceStainForPayload(
            currentPayloadHit, h.hitPosition, h.normalGeom, h.instCustomIndex, h.geometryInstanceFlags,
            stainLod, (globalUniform.surfaceStainWetReflections != 0u),
            h.normal, h.albedo, h.metallic, h.roughness, h.subsurface, stainEmis);
        h.vertexEmission += stainEmis;
        float3 decalEmis;
        applyTracedDecals(h.hitPosition, h.instCustomIndex, h.geometryInstanceFlags, stainLod * 0.5, h.albedo, decalEmis);
        h.vertexEmission = max(h.vertexEmission, decalEmis);
        segDist = rayLen;
    }

    if (!segHitSurface)
    {
        const float skyLod = h.roughness * (SKY_MIP_COUNT - 1.0);
        const float3 env = getSkyVisibleFast(rayDir, skyLod);
        q2Transparent = q2AlphaBlendPremultiplied(q2Transparent, float4(env * throughput, 1.0));

        uint4 q2SegFog1, q2SegFog2;
        q2FindFogVolumes(rayOrigin, rayDir, 0.0, 25000.0, q2SegFog1, q2SegFog2);
        q2FogAccum = q2AlphaBlendPremultiplied(q2FogAccum, q2SegmentFog(q2SegFog1, q2SegFog2, 25000.0));

        if (correctMotionVector == 2u && isPixOdd)
        {
            const int2 pairPix = int2(regPix.x + ((regPix.x & 1) == 0 ? 1 : -1), regPix.y);
            framebufDepthNdc[regPix] = (float4)1.0;
            framebufDepthNdc[pairPix] = (float4)1.0;
            const float occDist = hitSkyBrush
                ? (firstHitDepthLinear + skySegDist)
                : (globalUniform.rayLength * 2.0);
            g_occluderDepth[regPix] = occDist;
            g_occluderDepth[pairPix] = occDist;
        }

        wfStoreSky(pix, rayDir, throughput, cameraRayDir, currentRayMedia, wasSplit);
        wfStoreQ2GBuffer(pix, (float3)0.0, 1.0, (float2)0.0, (float3)1.0, (float4)0.0,
                         0.0, 1.0, -globalUniform.rayLength * 2.0, q2HalfConeAngle, globalUniform.rayLength * 2.0,
                         q2Transparent.rgb, q2Transparent.a, q2FogAccum, ~0u);
        if (wfNeedGodRays())
        {
            framebufQ2GodRaysThroughputDist[pix] = float4(rayOrigin, globalUniform.rayLength * 2.0);
        }
        if (surfaceOverlay.a > 0.0)
        {
            framebufQ2ParticleLayer[regPix] = surfaceOverlay;
        }
        return;
    }

    uint4 q2SegFog1, q2SegFog2;
    q2FindFogVolumes(rayOrigin, rayDir, 0.0, rayLen, q2SegFog1, q2SegFog2);
    q2FogAccum = q2AlphaBlendPremultiplied(q2FogAccum, q2SegmentFog(q2SegFog1, q2SegFog2, rayLen));

    const float3 lastSegmentEntryThroughput = throughput;
    if (currentRayMedia == MEDIA_TYPE_WATER)
    {
        const float3 ext = -log(max(activeWaterColor, (float3)MEDIA_EXTINCTION_MIN_COLOR));
        throughput *= exp(-rayLen * ext * activeWaterDensity);
    }
    else
    {
        throughput *= getMediaTransmittance(currentRayMedia, rayLen);
    }

    const float fullPathLength = firstHitDepthLinear + rayLen;
    const float3 segEmission = (h.albedo * emis + h.vertexEmission) * throughput;
    screenEmission += segEmission;
    const float segEmisLum = getLuminance(segEmission);
    if (emisBlendCode != 0u && (pathEmisBlendCode == 0u || segEmisLum >= pathEmisBestLum))
    {
        pathEmisBlendCode = emisBlendCode;
        pathEmisBestLum = max(pathEmisBestLum, segEmisLum);
    }
    acidFog += getGlowingMediaFog(currentRayMedia, rayLen) * 2.0;

    if (surfaceOverlay.a > 0.0)
    {
        framebufQ2ParticleLayer[regPix] = surfaceOverlay;
    }

    framebufIsSky[pix] = (uint4)0;
    framebufAlbedo[regPix] = float4(h.albedo, h.cavityOcclusion);
    imageStoreScreenEmisRT(regPix, max(screenEmission + acidFog * 0.05, (float3)0.0));
    if ((globalUniform.sceneFeatureParams.x & fogMask) != 0u)
    {
        imageStoreAcidFogRT(regPix, max(acidFog, (float3)0.0));
    }
    imageStoreNormal(pix, h.normal);
    imageStoreNormalGeometry(pix, h.normalGeom);
    framebufMetallicRoughness[pix] = float4(h.metallic, h.roughness, 0.0, 0.0);

    if (correctMotionVector == 2u && isPixOdd)
    {
        const float4 refrClipPos = mul(mul(globalUniform.projection, globalUniform.view), float4(h.hitPosition, 1.0));
        const float refrDepthNdc = clamp(refrClipPos.z / refrClipPos.w + 1e-5, 0.0, 1.0);
        const int2 pairPix = int2(regPix.x + ((regPix.x & 1) == 0 ? 1 : -1), regPix.y);
        framebufDepthNdc[regPix] = (float4)refrDepthNdc;
        framebufDepthNdc[pairPix] = (float4)refrDepthNdc;
        g_occluderDepth[regPix] = fullPathLength;
        g_occluderDepth[pairPix] = fullPathLength;
    }

    framebufMotion[pix] = float4(motionCurToPrev, motionDepthLinearCurToPrev, 0.0);
    framebufMotionDlss[regPix] = float4(motionCurToPrev, 0.0, 0.0);
    framebufSurfacePosition[pix] = float4(h.hitPosition, asfloat(h.instCustomIndex));
    framebufVisibilityBuffer[pix] = packVisibilityBuffer(currentPayloadHit);
    framebufViewDirection[pix] = float4(rayDir, 0.0);
    framebufPrimaryToReflRefr[pix] = uint4(primaryFlags, packPrimaryPortalAndEmis(primaryPortalIndex, pathEmisBlendCode), 0u, 0u);
    framebufThroughput[pix] = float4(throughput, (wasSplit ? 1.0 : -1.0) * (1.0 + float(currentRayMedia)));

    wfStoreQ2GBuffer(pix, h.albedo, h.transparency, h.glassParams, h.glassColor, h.subsurface,
                     h.metallic, h.roughness, -fullPathLength, q2HalfConeAngle, rayLen,
                     q2Transparent.rgb, q2Transparent.a, q2FogAccum, h.cluster);
    if (wfNeedGodRays())
    {
        framebufQ2GodRaysThroughputDist[pix] = float4(lastSegmentEntryThroughput, rayLen);
    }
}
