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
// Wave 3 idTech 8-style 0-shading diffuse Final Gather compute pass at (1/2)x(1/2)
// or (1/4)x(1/4) regular resolution:
//   - Traces 1 cosine-weighted diffuse ray per sparse pixel.
//   - Evaluates hit radiance using a strict 0-shadow-ray 3-tier hierarchy:
//       Tier 1: Previous frame pre-tonemap screen radiance cache
//       Tier 2: Persistent 16-byte World Radiance Cache (WRC) + bounded camera-warmup queue
//       Tier 3: 6x6 octahedral LightVolume atlas * hit.albedo + emissive fallback
//   - Encodes diffuse radiance into calibrated full RGB 2-band SH (3 x RGBA16F + RG16F meta).

#define COMPUTE_SHADER_INLINE_RT 1
#define MATERIAL_MAX_ALBEDO_LAYERS 1
#define LIGHT_SAMPLE_METHOD (LIGHT_SAMPLE_METHOD_INDIR)

#define DESC_SET_TLAS 0
#define DESC_SET_FINAL_GATHER 1
#define DESC_SET_GLOBAL_UNIFORM 2
#define DESC_SET_VERTEX_DATA 3
#define DESC_SET_TEXTURES 4
#define DESC_SET_RANDOM 5
#define DESC_SET_LIGHT_SOURCES 6
#define QR_RADIANCE_CACHE_ACTIVE_WRITEABLE 1
#define DESC_SET_CUBEMAPS 7
#define DESC_SET_RENDER_CUBEMAP 8
#define DESC_SET_RAY_STATS 11

#include "RaygenCommon.hlsli"
#include "AlphaTestInline.hlsli"
#include "Q2ClusterLights.hlsli"
#include "LightVolumeGpu.hlsli"
#include "RadianceCache.hlsli"
#include "FinalGatherCommon.hlsli"

[[vk::binding(0, DESC_SET_FINAL_GATHER)]] Texture2D<uint4>  g_fgNormal;
[[vk::binding(1, DESC_SET_FINAL_GATHER)]] Texture2D<uint4>  g_fgNormalGeometry;
[[vk::binding(2, DESC_SET_FINAL_GATHER)]] Texture2D<float4> g_fgSurfacePosition;
[[vk::binding(3, DESC_SET_FINAL_GATHER)]] Texture2D<uint4>  g_fgCluster;
[[vk::binding(4, DESC_SET_FINAL_GATHER)]] Texture2D<float4> g_fgViewDepth;
[[vk::binding(5, DESC_SET_FINAL_GATHER)]] Texture2D<float4> g_fgViewDepthPrev;
[[vk::binding(6, DESC_SET_FINAL_GATHER)]] Texture2D<float4> g_fgSurfacePositionPrev;
[[vk::binding(7, DESC_SET_FINAL_GATHER)]] Texture2D<uint4>  g_fgNormalGeometryPrev;
[[vk::binding(8, DESC_SET_FINAL_GATHER)]] Texture2D<uint4>  g_fgIsSky;
[[vk::binding(9, DESC_SET_FINAL_GATHER)]] Texture2D<float4> g_fgScreenRadiancePrev;

[[vk::binding(16, DESC_SET_FINAL_GATHER), vk::image_format("rgba16f")]] RWTexture2D<float4> g_fgOutDiffuseShR;
[[vk::binding(17, DESC_SET_FINAL_GATHER), vk::image_format("rgba16f")]] RWTexture2D<float4> g_fgOutDiffuseShG;
[[vk::binding(18, DESC_SET_FINAL_GATHER), vk::image_format("rgba16f")]] RWTexture2D<float4> g_fgOutDiffuseShB;
[[vk::binding(19, DESC_SET_FINAL_GATHER), vk::image_format("rg16f")]]   RWTexture2D<float4> g_fgOutDiffuseMeta;
[[vk::binding(20, DESC_SET_FINAL_GATHER)]] RWStructuredBuffer<ShWrcWarmupCell> g_fgOutWrcWarmupCells;
[[vk::binding(21, DESC_SET_FINAL_GATHER)]] RWStructuredBuffer<uint> g_fgOutWrcWarmupArgs;

struct FinalGatherPush
{
    uint warmupFlags;
};
[[vk::push_constant]] ConstantBuffer<FinalGatherPush> g_fgPush;

void fgClearOutputs(const int2 fgPix)
{
    g_fgOutDiffuseShR[fgPix] = (float4)0.0;
    g_fgOutDiffuseShG[fgPix] = (float4)0.0;
    g_fgOutDiffuseShB[fgPix] = (float4)0.0;
    g_fgOutDiffuseMeta[fgPix] = (float4)0.0;
}

float3 fgSoftClampRadiance(const float3 rad, const float shoulder)
{
    if (!all(isfinite(rad)))
    {
        return (float3)0.0;
    }
    const float3 pos = max(rad, (float3)0.0);
    const float lum = getLuminance(pos);
    if (lum <= shoulder)
    {
        return pos;
    }
    const float excess = lum - shoulder;
    const float clamped = shoulder + (excess * shoulder) / (excess + shoulder * 2.0);
    return pos * (clamped / max(lum, 1e-6));
}

bool fgTryTier1ScreenCache(const float3 hitPos, const float3 hitNormalGeom,
                           const float fireflyShoulder, out float3 outRadiance)
{
    outRadiance = (float3)0.0;
    uint histW = 0u;
    uint histH = 0u;
    g_fgScreenRadiancePrev.GetDimensions(histW, histH);
    if (histW <= 1u || histH <= 1u)
    {
        return false;
    }

    const float4 viewPrev = mul(globalUniform.viewPrev, float4(hitPos, 1.0));
    const float4 clipPrev = mul(globalUniform.projectionPrev, viewPrev);
    if (clipPrev.w <= 1e-4)
    {
        return false;
    }

    const float2 ndcPrev = clipPrev.xy / clipPrev.w;
    if (abs(ndcPrev.x) > 0.99 || abs(ndcPrev.y) > 0.99)
    {
        return false;
    }

    const float2 uvPrev = ndcPrev * 0.5 + 0.5;
    const int2 regPrev = int2(uvPrev * float2(float(histW), float(histH)));
    if (regPrev.x < 0 || regPrev.y < 0 || regPrev.x >= int(histW) || regPrev.y >= int(histH))
    {
        return false;
    }

    const int2 cbPrev = getCheckerboardPix(regPrev);
    const float depthPrev = g_fgViewDepthPrev.Load(int3(cbPrev, 0)).r;
    if (!(depthPrev > 0.0 && depthPrev <= globalUniform.rayLength))
    {
        return false;
    }

    const float4 posPrevEnc = g_fgSurfacePositionPrev.Load(int3(cbPrev, 0));
    if ((asuint(posPrevEnc.w) & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u)
    {
        return false;
    }
    const float3 posPrev = posPrevEnc.xyz;
    const float3 nGeomPrev = decodeNormal(g_fgNormalGeometryPrev.Load(int3(cbPrev, 0)).r);
    const float camDistPrev = max(length(hitPos - globalUniform.cameraPositionPrev.xyz), 0.25);
    if (length(posPrev - hitPos) > 0.08 * camDistPrev || dot(nGeomPrev, hitNormalGeom) < 0.70)
    {
        return false;
    }

    const float4 rawHist4 = g_fgScreenRadiancePrev.Load(int3(regPrev, 0));
    if (!all(isfinite(rawHist4)) || rawHist4.a < 0.0)
    {
        return false;
    }

    float3 rawHist = max(rawHist4.rgb, (float3)0.0);
    const float rawLum = getLuminance(rawHist);
    if (rawLum > rawHist4.a && rawLum > 1e-6)
    {
        rawHist *= (rawHist4.a / rawLum);
    }

    const float curLum = getLuminance(rawHist);
    if (curLum > 0.04)
    {
        float3 lvIrr = (float3)0.0;
        if (q2SampleLightVolumeOctahedral(hitPos, hitNormalGeom, hitNormalGeom, lvIrr))
        {
            const float sunTier1Cap =
                (globalUniform.directionalLightExists != 0u) ? globalUniform.sunBounce.z : 0.0;
            const float lvCap = max(
                getLuminance(max(lvIrr * (1.0 / M_PI), (float3)0.0)) * 4.0 + 0.04,
                sunTier1Cap);
            if (curLum > lvCap && curLum > 1e-6)
            {
                rawHist *= (lvCap / curLum);
            }
        }
    }

    outRadiance = fgSoftClampRadiance(rawHist, fireflyShoulder);
    return true;
}

float3 fgResolveHitRadiance(const ShPayload payload, const float3 origin, const float3 originNormalGeom,
                            const float3 rayDir, const float hitDistance, const float fgTMax,
                            const uint originCluster, const bool allowWrcWarmup)
{
    const float sunCeiling = globalUniform.sunBounce.z;
    const float skyShoulder = max((globalUniform.antiFireflyEnabled != 0u) ? 8.0 : 16.0, sunCeiling);
    const float fireflyShoulder = max((globalUniform.antiFireflyEnabled != 0u) ? 6.0 : 10.0, sunCeiling);
    if (!doesPayloadContainHitInfo(payload))
    {
        const bool indoorNoSky = (originCluster > 0u && !q2ClusterSeesSky(originCluster));
        if (fgTMax < globalUniform.rayLength && indoorNoSky)
        {
            float3 irr = (float3)0.0;
            if (q2SampleLightVolumeOctahedral(origin, rayDir, -rayDir, irr))
            {
                return fgSoftClampRadiance(max(irr * (1.0 / M_PI), (float3)0.0), fireflyShoulder);
            }
        }
        if (indoorNoSky)
        {
            return (float3)0.0;
        }
        return fgSoftClampRadiance(
            max(getSkyAmbientMultiplied(rayDir, SKY_DIFFUSE_BOUNCE_LOD), (float3)0.0),
            skyShoulder);
    }

    int hitInstId = 0;
    int hitCustomIdx = 0;
    unpackInstanceIdAndCustomIndex(payload.instIdAndIndex, hitInstId, hitCustomIdx);
    if ((hitCustomIdx & INSTANCE_CUSTOM_INDEX_FLAG_SKY) != 0)
    {
        return fgSoftClampRadiance(
            max(getSkyAmbientMultiplied(rayDir, SKY_DIFFUSE_BOUNCE_LOD), (float3)0.0),
            skyShoulder);
    }

    float3 hitPos = (float3)0.0;
    float3 hitNormalGeom = float3(0.0, 0.0, 1.0);
    uint hitCluster = 0u;
    bool hitIsSky = false;
    bool hitIsBackface = false;
    uint hitGeomFlags = 0u;
    float hitGeomEmission = 0.0;
    getCompactHitSurfaceBasicEx(payload.instIdAndIndex, payload.geomAndPrimIndex, payload.baryCoords,
                                origin, hitPos, hitNormalGeom, hitCluster, hitIsSky, hitIsBackface,
                                hitGeomFlags, hitGeomEmission);

    if (hitIsSky)
    {
        return fgSoftClampRadiance(
            max(getSkyAmbientMultiplied(rayDir, SKY_DIFFUSE_BOUNCE_LOD), (float3)0.0),
            skyShoulder);
    }

    if (hitIsBackface)
    {
        return (float3)0.0;
    }

    const bool isRayOnlyEmis = (hitGeomFlags & GEOM_INST_FLAG_EMISSION_RAY_ONLY) != 0u;
    const bool skipTier1Surface = isRayOnlyEmis ||
        (hitGeomEmission > 0.0) ||
        ((hitGeomFlags & (GEOM_INST_FLAG_VERTEX_EMISSION |
                          GEOM_INST_FLAG_REFLECT |
                          GEOM_INST_FLAG_REFRACT |
                          GEOM_INST_FLAG_MEDIA_TYPE_GLASS |
                          GEOM_INST_FLAG_MEDIA_TYPE_WATER)) != 0u);
    const bool debugIsolatesLighting = (globalUniform.debugShowFlags &
        (DEBUG_SHOW_FLAG_ONLY_DIRECT_DIFFUSE |
         DEBUG_SHOW_FLAG_ONLY_INDIRECT_DIFFUSE |
         DEBUG_SHOW_FLAG_ONLY_SPECULAR)) != 0u;
    const bool screenStale = debugIsolatesLighting || q2LightVolumeIsScreenHistoryStale(hitPos, 0.25);
    uint dirtyMinFrame = 0u;
    const bool hitDirty = q2LightVolumeGetDirtyMinFrame(hitPos, 0.25, dirtyMinFrame);

    // Tier 1: previous-frame screen-space radiance cache (disabled on light changes or emissive/specular/glass hits)
    float3 rad = (float3)0.0;
    if (!screenStale && !skipTier1Surface &&
        fgTryTier1ScreenCache(hitPos, hitNormalGeom, fireflyShoulder, rad))
    {
        return rad;
    }

    // Tier 2: persistent 16-byte World Radiance Cache (+ bounded camera-warmup queueing on miss/dirty)
    if (!isRayOnlyEmis && (globalUniform.radianceCacheParams.x > 0.0))
    {
        if ((allowWrcWarmup || hitDirty) && g_fgOutWrcWarmupArgs[3] < Q2_WRC_MAX_WARMUP_CELLS)
        {
            uint claimSlot = 0xFFFFFFFFu;
            uint claimKey = 0u;
            uint claimKey2 = 0u;
            bool hasCachedRad = false;
            const uint minSamplesToRead =
                (hitDirty || g_fgOutWrcWarmupArgs[3] >= (Q2_WRC_MAX_WARMUP_CELLS >> 1u)) ? 1u : 2u;
            const uint lookupStatus = q2RadianceCacheGetOrClaimSlotMinSamples(
                hitPos, hitNormalGeom, hitCluster, true, dirtyMinFrame, minSamplesToRead,
                claimSlot, claimKey, claimKey2, rad, hasCachedRad);
            if (lookupStatus == Q2_WRC_LOOKUP_HIT)
            {
                return fgSoftClampRadiance(rad, fireflyShoulder);
            }
            if (lookupStatus == Q2_WRC_LOOKUP_CLAIMED_NEW && claimSlot < Q2_RADIANCE_CACHE_SIZE)
            {
                const uint laneCount = WaveActiveCountBits(true);
                const uint laneOffset = WavePrefixCountBits(true);
                uint waveBase = 0u;
                if (WaveIsFirstLane())
                {
                    InterlockedAdd(g_fgOutWrcWarmupArgs[3], laneCount, waveBase);
                }
                const uint writeIdx = WaveReadLaneFirst(waveBase) + laneOffset;
                if (writeIdx < Q2_WRC_MAX_WARMUP_CELLS)
                {
                    ShWrcWarmupCell cell;
                    cell.cacheSlot = claimSlot;
                    cell.word0 = payload.instIdAndIndex;
                    cell.word1 = payload.geomAndPrimIndex;
                    cell.packedBary = q2PackWrcWarmupBary(payload.baryCoords);
                    cell.rayOrigin = origin;
                    cell.packedDir = encodeNormal(rayDir);
                    g_fgOutWrcWarmupCells[writeIdx] = cell;
                }
            }
            if (!hitDirty && hasCachedRad)
            {
                return fgSoftClampRadiance(rad, fireflyShoulder);
            }
        }
        else if (q2RadianceCacheGetMinFrame(hitPos, hitNormalGeom, hitCluster, dirtyMinFrame, rad))
        {
            return fgSoftClampRadiance(rad, fireflyShoulder);
        }
    }

    // Tier 3 (misses + RAY_ONLY emitters): WRC/LightVolume reflected base + exact-UV RAY_ONLY emission
    const ShHitInfo hit = getHitInfoBounce(payload, origin, 1.0, 32.0);
    float3 tier3 = (float3)0.0;
    if (isRayOnlyEmis && !hitDirty &&
        q2RadianceCacheGetMinFrame(hitPos, hitNormalGeom, hitCluster, dirtyMinFrame, tier3))
    {
        tier3 = max(tier3, (float3)0.0);
    }
    else
    {
        float3 irr = (float3)0.0;
        q2SampleLightVolumeOctahedral(hit.hitPosition, hit.normalGeom, -rayDir, irr);
        tier3 = max(irr * (1.0 / M_PI), (float3)0.0) * hit.albedo;
    }
    if (isRayOnlyEmis)
    {
        float3 rawEmis = max(hit.emission * hit.albedo, (float3)0.0);
        const float nearDist = max(hitDistance - 0.55, 0.0);
        const float nearFalloff = 1.0 / (1.0 + nearDist * nearDist * 1.8);
        float lvFloor = 0.0;
        float3 originLvIrr = (float3)0.0;
        if (q2SampleLightVolumeOctahedral(origin, originNormalGeom, originNormalGeom, originLvIrr))
        {
            lvFloor = getLuminance(max(originLvIrr * (1.0 / M_PI), (float3)0.0)) * 2.5;
        }
        const float baseEmisCap = (globalUniform.antiFireflyEnabled != 0u) ? 2.4 : 3.4;
        const float emisCap = max(baseEmisCap * nearFalloff, min(baseEmisCap, lvFloor + 0.015));
        const float emisLum = getLuminance(rawEmis);
        if (emisLum > emisCap && emisLum > 1e-6)
        {
            rawEmis *= (emisCap / emisLum);
        }
        tier3 += rawEmis;
    }
    return fgSoftClampRadiance(tier3, fireflyShoulder);
}

void fgSampleGuidedHemisphere(const float3 surfPos, const float3 surfNormal,
                              const float3 surfNormalGeom, const float2 uDiff,
                              const float uChoice, out float3 outDir,
                              out float outMisWeight)
{
    float dummyOneOverPdf = 1.0;
    outDir = sampleLambertian(surfNormal, uDiff.x, uDiff.y, dummyOneOverPdf);
    outMisWeight = 1.0;

    if (!(globalUniform.sunBounce.w > 0.0 && globalUniform.lightVolumeParams.x > 0.0))
    {
        return;
    }

    float dirtyMode = 0.0;
    const float dirtyW = q2LightVolumePointDirtyWeight(surfPos, 1.0, 1.5, dirtyMode);
    if (dirtyW >= 0.98)
    {
        return;
    }

    float probeSh[4][3];
    if (!q2InterpolateLightVolumeShOriented(surfPos, surfNormalGeom, true, probeSh))
    {
        return;
    }

    const float sh0 = 0.2126 * probeSh[0][0] + 0.7152 * probeSh[0][1] + 0.0722 * probeSh[0][2];
    const float3 sh1 = float3(
        0.2126 * probeSh[1][0] + 0.7152 * probeSh[1][1] + 0.0722 * probeSh[1][2],
        0.2126 * probeSh[2][0] + 0.7152 * probeSh[2][1] + 0.0722 * probeSh[2][2],
        0.2126 * probeSh[3][0] + 0.7152 * probeSh[3][1] + 0.0722 * probeSh[3][2]);
    if (!isfinite(sh0) || !(sh0 > 0.0) || !all(isfinite(sh1)))
    {
        return;
    }

    const float fluxLen = length(sh1);
    const float dcMaxFlux = max(sh0 * (0.488603 / 0.282095), 1e-4);
    const float dirAniso = saturate(fluxLen / dcMaxFlux);
    if (!(fluxLen > 1e-5 && dirAniso > 0.15))
    {
        return;
    }

    const float3 gRaw = sh1 / fluxLen;
    const float gDotN = dot(gRaw, surfNormal);
    if (!(gDotN > -0.15))
    {
        return;
    }

    const float3 gAxis = normalize(gRaw + surfNormal * max(0.25 - gDotN, 0.0));
    const float horizonVis = saturate((gDotN + 0.15) / 0.55);
    const float wGuide = clamp(
        globalUniform.sunBounce.w * smoothstep(0.15, 0.75, dirAniso) * horizonVis * saturate(1.0 - dirtyW),
        0.0, 0.55);
    if (!(wGuide > 0.02))
    {
        return;
    }

    if (uChoice < wGuide)
    {
        const float cosTheta = pow(max(1.0 - uDiff.x, 1e-6), 0.25);
        const float sinTheta = sqrt(max(1.0 - cosTheta * cosTheta, 0.0));
        const float phi = 2.0 * M_PI * uDiff.y;
        const float3x3 onbG = getONB(gAxis);
        outDir = getColumn(onbG, 0) * (cos(phi) * sinTheta) +
                 getColumn(onbG, 1) * (sin(phi) * sinTheta) +
                 gAxis * cosTheta;
    }

    if (dot(surfNormal, outDir) > 0.0 && dot(surfNormalGeom, outDir) > 0.0)
    {
        const float pdfCos = dot(surfNormal, outDir) * (1.0 / M_PI);
        const float cosG = max(dot(gAxis, outDir), 0.0);
        const float pdfGuide = (2.0 / M_PI) * (cosG * cosG * cosG);
        const float pdfMix = (1.0 - wGuide) * pdfCos + wGuide * pdfGuide;
        outMisWeight = pdfCos / max(pdfMix, 1e-6);
    }
    else
    {
        outMisWeight = 0.0;
    }
}

[numthreads(8, 8, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const int width = int(globalUniform.renderWidth);
    const int height = int(globalUniform.renderHeight);
    if (width <= 0 || height <= 0)
    {
        return;
    }

    const int step = q2FgGridStep(globalUniform.finalGatherParams.y);
    const int2 gridDim = q2FgGridDim(width, height, step);
    const int2 fgPix = int2(dispatchThreadID.xy);
    if (fgPix.x >= gridDim.x || fgPix.y >= gridDim.y)
    {
        return;
    }

    if (globalUniform.finalGatherParams.x == 0u)
    {
        fgClearOutputs(fgPix);
        return;
    }

    const int2 regPix = q2FgSampleCoord(fgPix, step, globalUniform.frameId, width, height);
    const int2 cbPix = getCheckerboardPix(regPix);

    const float viewDepth = g_fgViewDepth.Load(int3(cbPix, 0)).r;
    const bool isSky = (g_fgIsSky.Load(int3(cbPix, 0)).r != 0u) ||
                       !(abs(viewDepth) <= globalUniform.rayLength);
    if (isSky)
    {
        fgClearOutputs(fgPix);
        return;
    }

    const float4 surfPosEnc = g_fgSurfacePosition.Load(int3(cbPix, 0));
    const float3 surfPos = surfPosEnc.xyz;
    const uint instCustomIndex = asuint(surfPosEnc.a);
    const float3 surfNormal = decodeNormal(g_fgNormal.Load(int3(cbPix, 0)).r);
    const float3 surfNormalGeom = decodeNormal(g_fgNormalGeometry.Load(int3(cbPix, 0)).r);
    const uint cluster = unpackQ2Cluster(g_fgCluster.Load(int3(cbPix, 0)).r);

    const float3 toCam = safeNormalize(globalUniform.cameraPosition.xyz - surfPos);
    const float3 viewPush = (dot(toCam, surfNormalGeom) > 0.0) ? toCam : (float3)0.0;
    const float3 rayOrigin = surfPos + (surfNormalGeom + viewPush) * (2.5e-4 * globalUniform.sceneUnitsPerHostUnit);
    const float rayTMin = 2.5e-5 * globalUniform.sceneUnitsPerHostUnit;
    const uint cullMask = q2GetSecondaryNearCullMask(getIndirectIlluminationCullMask(instCustomIndex));
    const uint rayFlags = getAdditionalRayFlags();

    const int2 bnCoord = int2(uint2(fgPix) & (BLUE_NOISE_TEXTURE_SIZE - 1u));
    const uint bnLayer0 = (globalUniform.frameId * 2u) % BLUE_NOISE_TEXTURE_COUNT;
    const float2 uDiff = blueNoiseTextures.Load(int4(bnCoord, int(bnLayer0), 0)).xy;

    const bool allowWrcWarmup =
        ((g_fgPush.warmupFlags & 1u) != 0u) ||
        (((uint(fgPix.x) ^ uint(fgPix.y) ^ globalUniform.frameId) & 3u) == 0u);

    // Cosine-weighted diffuse Final Gather ray with optional LightVolume dipole MIS guiding
    // (0 indirect shadow rays; specular lives in W3.2 pass)
    const float uChoice = (globalUniform.sunBounce.w > 0.0 && globalUniform.lightVolumeParams.x > 0.0)
        ? blueNoiseTextures.Load(int4(bnCoord, int((bnLayer0 + 1u) % BLUE_NOISE_TEXTURE_COUNT), 0)).z
        : 1.0;
    float3 diffDir = surfNormal;
    float diffMisWeight = 1.0;
    fgSampleGuidedHemisphere(surfPos, surfNormal, surfNormalGeom, uDiff, uChoice, diffDir, diffMisWeight);
    float3 diffContrib = (float3)0.0;
    float diffHitDist = 0.0;

    if (dot(surfNormal, diffDir) > 0.0 && dot(surfNormalGeom, diffDir) > 0.0)
    {
        const bool fgIndoorCapped = (globalUniform.lightVolumeParams.x > 0.0) &&
                                    (cluster > 0u) && !q2ClusterSeesSky(cluster);
        const float indoorCapDist = (globalUniform.sunBounce.z > 0.0) ? 48.0 : 24.0;
        const float fgTMax = fgIndoorCapped
            ? min(globalUniform.rayLength, indoorCapDist)
            : globalUniform.rayLength;
        float hitT = fgTMax;
        const ShPayload diffPayload = traceInlineRayOpaque(
            rayOrigin, diffDir, rayFlags, cullMask, rayTMin, fgTMax, hitT);
        rayStatsAdd(RAY_STATS_CATEGORY_INDIRECT, 1);
        if (doesPayloadContainHitInfo(diffPayload))
        {
            int hitInstId, hitCustomIdx, hitGeomIdx, hitPrimIdx;
            unpackInstanceIdAndCustomIndex(diffPayload.instIdAndIndex, hitInstId, hitCustomIdx);
            unpackGeometryAndPrimitiveIndex(diffPayload.geomAndPrimIndex, hitGeomIdx, hitPrimIdx);
            rayStatsMarkHitChunk(hitInstId, hitCustomIdx, hitGeomIdx);
        }

        const float3 hitRad = fgResolveHitRadiance(
            diffPayload, rayOrigin, surfNormalGeom, diffDir, hitT, fgTMax, cluster, allowWrcWarmup);
        diffContrib = boostChroma(hitRad) * diffMisWeight;
        diffHitDist = doesPayloadContainHitInfo(diffPayload) ? hitT : min(globalUniform.rayLength, 64.0);
    }

    float4 shR = (float4)0.0;
    float4 shG = (float4)0.0;
    float4 shB = (float4)0.0;
    float4 diffMeta = (float4)0.0;
    q2FgEncodeRgbSH(diffContrib, diffDir, diffHitDist, shR, shG, shB, diffMeta);
    g_fgOutDiffuseShR[fgPix] = shR;
    g_fgOutDiffuseShG[fgPix] = shG;
    g_fgOutDiffuseShB[fgPix] = shB;
    g_fgOutDiffuseMeta[fgPix] = diffMeta;
}
