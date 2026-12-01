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
// Wave 3 idTech 8-style 0-shading Final Gather compute pass at (1/2)x(1/2) or
// (1/4)x(1/4) regular resolution:
//   - Traces 1 cosine-weighted diffuse ray (+ legacy GGX ray retained until W3.2).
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
#define DESC_SET_CUBEMAPS 7
#define DESC_SET_RENDER_CUBEMAP 8
#define DESC_SET_RAY_STATS 11

#include "RaygenCommon.hlsli"
#include "AlphaTestInline.hlsli"
#include "Q2ClusterLights.hlsli"
#include "LightVolumeGpu.hlsli"
#include "RadianceCache.hlsli"
#include "FinalGatherCommon.hlsli"

[[vk::binding(0, DESC_SET_FINAL_GATHER)]] Texture2D<uint4>   g_fgNormal;
[[vk::binding(1, DESC_SET_FINAL_GATHER)]] Texture2D<uint4>   g_fgNormalGeometry;
[[vk::binding(2, DESC_SET_FINAL_GATHER)]] Texture2D<float4>  g_fgMetallicRoughness;
[[vk::binding(3, DESC_SET_FINAL_GATHER)]] Texture2D<float4>  g_fgSurfacePosition;
[[vk::binding(4, DESC_SET_FINAL_GATHER)]] Texture2D<float4>  g_fgViewDirection;
[[vk::binding(5, DESC_SET_FINAL_GATHER)]] Texture2D<float4>  g_fgThroughput;
[[vk::binding(6, DESC_SET_FINAL_GATHER)]] Texture2D<float4>  g_fgAlbedo;
[[vk::binding(7, DESC_SET_FINAL_GATHER)]] Texture2D<uint4>   g_fgCluster;
[[vk::binding(8, DESC_SET_FINAL_GATHER)]] Texture2D<float4>  g_fgMotion;
[[vk::binding(9, DESC_SET_FINAL_GATHER)]] Texture2D<float4>  g_fgViewDepth;
[[vk::binding(10, DESC_SET_FINAL_GATHER)]] Texture2D<float4> g_fgViewDepthPrev;
[[vk::binding(11, DESC_SET_FINAL_GATHER)]] Texture2D<float4> g_fgSurfacePositionPrev;
[[vk::binding(12, DESC_SET_FINAL_GATHER)]] Texture2D<uint4>  g_fgNormalGeometryPrev;
[[vk::binding(13, DESC_SET_FINAL_GATHER)]] Texture2D<uint4>  g_fgIsSky;
[[vk::binding(14, DESC_SET_FINAL_GATHER)]] Texture2D<float4> g_fgScreenEmisRT;
[[vk::binding(15, DESC_SET_FINAL_GATHER)]] Texture2D<float4> g_fgScreenRadiancePrev;

[[vk::binding(16, DESC_SET_FINAL_GATHER), vk::image_format("rgba16f")]] RWTexture2D<float4> g_fgOutDiffuseShR;
[[vk::binding(17, DESC_SET_FINAL_GATHER), vk::image_format("rgba16f")]] RWTexture2D<float4> g_fgOutDiffuseShG;
[[vk::binding(18, DESC_SET_FINAL_GATHER), vk::image_format("rgba16f")]] RWTexture2D<float4> g_fgOutDiffuseShB;
[[vk::binding(19, DESC_SET_FINAL_GATHER), vk::image_format("rg16f")]]   RWTexture2D<float4> g_fgOutDiffuseMeta;
[[vk::binding(20, DESC_SET_FINAL_GATHER), vk::image_format("rgba16f")]] RWTexture2D<float4> g_fgOutSpecular;
[[vk::binding(21, DESC_SET_FINAL_GATHER)]] RWStructuredBuffer<ShWrcWarmupCell> g_fgOutWrcWarmupCells;
[[vk::binding(22, DESC_SET_FINAL_GATHER)]] RWStructuredBuffer<uint> g_fgOutWrcWarmupArgs;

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
    g_fgOutSpecular[fgPix] = (float4)0.0;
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

    const float3 posPrev = g_fgSurfacePositionPrev.Load(int3(cbPrev, 0)).xyz;
    const float3 nGeomPrev = decodeNormal(g_fgNormalGeometryPrev.Load(int3(cbPrev, 0)).r);
    const float camDistPrev = max(length(hitPos - globalUniform.cameraPositionPrev.xyz), 0.25);
    if (length(posPrev - hitPos) > 0.08 * camDistPrev || dot(nGeomPrev, hitNormalGeom) < 0.70)
    {
        return false;
    }

    const float3 rawHist = g_fgScreenRadiancePrev.Load(int3(regPrev, 0)).rgb;
    if (!all(isfinite(rawHist)))
    {
        return false;
    }

    outRadiance = fgSoftClampRadiance(rawHist, fireflyShoulder);
    return true;
}

float3 fgResolveHitRadiance(const ShPayload payload, const float3 origin, const float3 rayDir,
                            const float originRoughness, const uint originCluster,
                            const bool isSpecularRay, const bool allowWrcWarmup)
{
    if (!doesPayloadContainHitInfo(payload))
    {
        if (originCluster > 0u && !q2ClusterSeesSky(originCluster))
        {
            return (float3)0.0;
        }
        const float skyLod = isSpecularRay ? (originRoughness * (SKY_MIP_COUNT - 1.0)) : SKY_DIFFUSE_BOUNCE_LOD;
        return max(getSkyAmbientMultiplied(rayDir, skyLod), (float3)0.0);
    }

    float3 hitPos = (float3)0.0;
    float3 hitNormalGeom = float3(0.0, 0.0, 1.0);
    uint hitCluster = 0u;
    bool hitIsSky = false;
    bool hitIsBackface = false;
    getCompactHitSurfaceBasic(payload.instIdAndIndex, payload.geomAndPrimIndex, payload.baryCoords,
                              origin, hitPos, hitNormalGeom, hitCluster, hitIsSky, hitIsBackface);

    if (hitIsSky)
    {
        if (originCluster > 0u && !q2ClusterSeesSky(originCluster))
        {
            return (float3)0.0;
        }
        const float skyLod = isSpecularRay ? (originRoughness * (SKY_MIP_COUNT - 1.0)) : SKY_DIFFUSE_BOUNCE_LOD;
        return max(getSkyAmbientMultiplied(rayDir, skyLod), (float3)0.0);
    }

    if (hitIsBackface)
    {
        return (float3)0.0;
    }

    const float fireflyShoulder = isSpecularRay
        ? ((globalUniform.antiFireflyEnabled != 0u) ? lerp(36.0, 8.0, smoothstep(0.05, 0.40, originRoughness)) : 50.0)
        : 16.0;

    // Tier 1: previous-frame screen-space radiance cache
    float3 rad = (float3)0.0;
    if (fgTryTier1ScreenCache(hitPos, hitNormalGeom, fireflyShoulder, rad))
    {
        return rad;
    }

    // Tier 2: persistent 16-byte World Radiance Cache (+ bounded camera-warmup queueing on miss)
    if (allowWrcWarmup &&
        globalUniform.radianceCacheParams.x > 0.0 &&
        g_fgOutWrcWarmupArgs[3] < Q2_WRC_MAX_WARMUP_CELLS)
    {
        uint claimSlot = 0xFFFFFFFFu;
        uint claimKey = 0u;
        uint claimKey2 = 0u;
        const uint lookupStatus = q2RadianceCacheGetOrClaimSlot(
            hitPos, hitNormalGeom, hitCluster, true, claimSlot, claimKey, claimKey2, rad);
        if (lookupStatus == Q2_WRC_LOOKUP_HIT)
        {
            return fgSoftClampRadiance(rad, fireflyShoulder);
        }
        if (lookupStatus == Q2_WRC_LOOKUP_CLAIMED_NEW && claimSlot < Q2_RADIANCE_CACHE_SIZE)
        {
            uint writeIdx = 0u;
            InterlockedAdd(g_fgOutWrcWarmupArgs[3], 1u, writeIdx);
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
    }
    else if (q2RadianceCacheGet(hitPos, hitNormalGeom, hitCluster, rad))
    {
        return fgSoftClampRadiance(rad, fireflyShoulder);
    }

    // Tier 3 (misses only): octahedral LightVolume atlas * hit.albedo + emissive surface fallback
    const ShHitInfo hit = getHitInfoBounce(payload, origin, originRoughness, isSpecularRay ? 0.0 : 32.0);
    float3 irr = (float3)0.0;
    q2SampleLightVolumeOctahedral(hit.hitPosition, hit.normal, -rayDir, irr);
    float3 tier3 = max(irr * (1.0 / M_PI), (float3)0.0) * hit.albedo;
    if ((hit.geometryInstanceFlags & GEOM_INST_FLAG_EMISSION_RAY_ONLY) != 0u)
    {
        tier3 += min(hit.emission * hit.albedo, (float3)18.0);
    }
    return fgSoftClampRadiance(tier3, fireflyShoulder);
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
    const float2 metalRough = g_fgMetallicRoughness.Load(int3(cbPix, 0)).xy;
    const float surfRoughness = metalRough.y;
    const float4 viewDirAndDist = g_fgViewDirection.Load(int3(cbPix, 0));
    const float3 toViewerDir = safeNormalize(-viewDirAndDist.xyz);
    const float3 albedo = g_fgAlbedo.Load(int3(regPix, 0)).rgb;
    const float3 specColor = getSpecularColor(albedo, metalRough.x);
    const uint cluster = g_fgCluster.Load(int3(cbPix, 0)).r;
    const bool isSplitSurface = (g_fgThroughput.Load(int3(cbPix, 0)).a > 0.5);

    const float3 rayOrigin = surfPos + surfNormalGeom * (2.5e-4 * globalUniform.sceneUnitsPerHostUnit);
    const float rayTMin = 2.5e-5 * globalUniform.sceneUnitsPerHostUnit;
    const uint cullMask = getIndirectIlluminationCullMask(instCustomIndex);
    const uint rayFlags = getAdditionalRayFlags();

    const int2 bnCoord = int2(uint2(fgPix) & (BLUE_NOISE_TEXTURE_SIZE - 1u));
    const uint bnLayer0 = (globalUniform.frameId * 2u) % BLUE_NOISE_TEXTURE_COUNT;
    const uint bnLayer1 = (globalUniform.frameId * 2u + 1u) % BLUE_NOISE_TEXTURE_COUNT;
    const float2 uDiff = blueNoiseTextures.Load(int4(bnCoord, int(bnLayer0), 0)).xy;
    const float2 uSpec = blueNoiseTextures.Load(int4(bnCoord, int(bnLayer1), 0)).xy;

    const bool allowWrcWarmup =
        ((g_fgPush.warmupFlags & 1u) != 0u) ||
        (((uint(fgPix.x) ^ uint(fgPix.y) ^ globalUniform.frameId) & 3u) == 0u);

    // 1) Cosine-weighted diffuse Final Gather ray (0 indirect shadow rays)
    float oneOverPdfDiff = 1.0;
    const float3 diffDir = sampleLambertian(surfNormal, uDiff.x, uDiff.y, oneOverPdfDiff);
    float3 diffContrib = (float3)0.0;
    float diffHitDist = 0.0;

    if (dot(surfNormal, diffDir) > 0.0 && dot(surfNormalGeom, diffDir) > 0.0)
    {
        float hitT = globalUniform.rayLength;
        const ShPayload diffPayload = traceInlineRay(
            rayOrigin, diffDir, rayFlags, cullMask, rayTMin, globalUniform.rayLength, hitT);
        rayStatsAdd(RAY_STATS_CATEGORY_INDIRECT, 1);

        const float3 hitRad = fgResolveHitRadiance(
            diffPayload, rayOrigin, diffDir, surfRoughness, cluster, false, allowWrcWarmup);
        diffContrib = boostChroma(hitRad);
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

    // 2) Roughness-thresholded GGX specular ray (retained during W3.1 until W3.2 replacement)
    float3 demodSpec = (float3)0.0;
    float specHitDist = 0.0;
    if (!isSplitSurface && surfRoughness < Q2_FG_SPEC_ROUGHNESS_CUTOFF)
    {
        float oneOverPdfSpec = 1.0;
        const float3 specDir = sampleSmithGGX(surfNormal, toViewerDir, surfRoughness, uSpec.x, uSpec.y, oneOverPdfSpec);
        const float nl = dot(surfNormal, specDir);
        const float ngl = dot(surfNormalGeom, specDir);
        if (nl > 0.0 && ngl > 0.0)
        {
            float hitT = globalUniform.rayLength;
            const ShPayload specPayload = traceInlineRay(
                rayOrigin, specDir, rayFlags, cullMask, rayTMin, globalUniform.rayLength, hitT);
            rayStatsAdd(RAY_STATS_CATEGORY_INDIRECT, 1);

            const float3 hitRad = boostChroma(
                fgResolveHitRadiance(specPayload, rayOrigin, specDir, surfRoughness, cluster, true, false));
            const float3 specWeight = clamp(
                nl * evalBRDFSmithGGX(surfNormal, toViewerDir, specDir, surfRoughness, specColor) * oneOverPdfSpec,
                (float3)0.0, (float3)2.0);
            const float3 rawDemod = demodulateSpecular(hitRad * specWeight, specColor);
            demodSpec = (globalUniform.antiFireflyEnabled != 0u)
                ? q2RegularizeDemodulatedSpecular(rawDemod, surfRoughness)
                : min(max(rawDemod, (float3)0.0), (float3)32768.0);
            specHitDist = doesPayloadContainHitInfo(specPayload) ? clamp(hitT, 0.0, 64.0) : 64.0;
        }
    }

    g_fgOutSpecular[fgPix] = float4(all(isfinite(demodSpec)) ? max(demodSpec, (float3)0.0) : (float3)0.0, specHitDist);
}
