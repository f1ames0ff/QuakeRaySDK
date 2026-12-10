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
    const float energy = q2RadianceCacheEnergy(pos);
    if (energy <= shoulder)
    {
        return pos;
    }
    const float excess = energy - shoulder;
    const float clamped = shoulder + (excess * shoulder) / (excess + shoulder * 2.0);
    return pos * (clamped / max(energy, 1e-6));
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

    const float3 rawHist = g_fgScreenRadiancePrev.Load(int3(regPrev, 0)).rgb;
    if (!all(isfinite(rawHist)))
    {
        return false;
    }

    outRadiance = fgSoftClampRadiance(rawHist, fireflyShoulder);
    return true;
}

float3 fgEvalTier3Fallback(const ShPayload payload, const float3 origin, const float3 rayDir,
                           const float hitDistance, const float cosTheta)
{
    const ShHitInfo hit = getHitInfoBounce(payload, origin, 1.0, 32.0);
    float3 irr = (float3)0.0;
    q2SampleLightVolumeOctahedral(hit.hitPosition, hit.normal, -rayDir, irr);
    float3 tier3 = max(irr * (1.0 / M_PI), (float3)0.0) * hit.albedo;
    if ((hit.geometryInstanceFlags & GEOM_INST_FLAG_EMISSION_RAY_ONLY) != 0u)
    {
        const float3 rawEmis = min(hit.emission * hit.albedo, (float3)18.0);
        const float distReg = lerp(2.1, 0.85, smoothstep(0.6, 4.0, hitDistance));
        const float grazReg = lerp(0.55, 1.0, smoothstep(0.03, 0.35, cosTheta));
        const float emisShoulder = (globalUniform.antiFireflyEnabled != 0u)
            ? (distReg * grazReg)
            : 18.0;
        tier3 += fgSoftClampRadiance(rawEmis, emisShoulder);
    }
    return tier3;
}

float3 fgResolveHitRadiance(const ShPayload payload, const float3 origin, const float3 rayDir,
                            const float hitDistance, const float cosTheta,
                            const uint originCluster, const uint warmupMask)
{
    const float skyShoulder = (globalUniform.antiFireflyEnabled != 0u) ? 8.0 : 16.0;
    if (!doesPayloadContainHitInfo(payload))
    {
        if (originCluster > 0u && !q2ClusterSeesSky(originCluster))
        {
            return (float3)0.0;
        }
        return fgSoftClampRadiance(
            max(getSkyAmbientMultiplied(rayDir, SKY_DIFFUSE_BOUNCE_LOD), (float3)0.0),
            skyShoulder);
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
        return fgSoftClampRadiance(
            max(getSkyAmbientMultiplied(rayDir, SKY_DIFFUSE_BOUNCE_LOD), (float3)0.0),
            skyShoulder);
    }

    if (hitIsBackface)
    {
        return (float3)0.0;
    }

    const float grazingScale = lerp(0.55, 1.0, smoothstep(0.03, 0.35, cosTheta));
    const float fireflyShoulder = (globalUniform.antiFireflyEnabled != 0u)
        ? (lerp(1.85, 1.15, smoothstep(0.6, 4.0, hitDistance)) * grazingScale)
        : 16.0;
    const bool screenStale = q2LightVolumeIsScreenHistoryStale(hitPos, 0.25);
    uint dirtyMinFrame = 0u;
    const bool hitDirty = q2LightVolumeGetDirtyMinFrame(hitPos, 0.25, dirtyMinFrame);

    // Tier 1: previous-frame screen-space radiance cache (disabled when light state changed nearby
    // or when display overrides replace physical surface radiance with clay/debug buffers).
    const bool screenCachePhysical =
        (globalUniform.fixedAlbedo.x == 0.0) &&
        ((globalUniform.debugShowFlags &
          (DEBUG_SHOW_FLAG_ONLY_DIRECT_DIFFUSE |
           DEBUG_SHOW_FLAG_ONLY_SPECULAR |
           DEBUG_SHOW_FLAG_ONLY_INDIRECT_DIFFUSE |
           DEBUG_SHOW_FLAG_ALBEDO_WHITE)) == 0u);
    float3 rad = (float3)0.0;
    if (screenCachePhysical && !screenStale && fgTryTier1ScreenCache(hitPos, hitNormalGeom, fireflyShoulder, rad))
    {
        return rad;
    }

    // Tier 2: persistent 16-byte World Radiance Cache (+ bounded camera-warmup & progressive refresh queue)
    const bool wantWarmup = ((warmupMask & 1u) != 0u) || (hitDirty && ((warmupMask & 2u) != 0u));
    const bool allowQueueWarmup = wantWarmup && (g_fgOutWrcWarmupArgs[3] < Q2_WRC_MAX_WARMUP_CELLS);
    if (globalUniform.radianceCacheParams.x > 0.0)
    {
        uint claimSlot = 0xFFFFFFFFu;
        uint claimKey = 0u;
        uint claimKey2 = 0u;
        uint hitSamples = 0u;
        const uint lookupStatus = q2RadianceCacheGetOrClaimSlotFg(
            hitPos, hitNormalGeom, hitCluster, allowQueueWarmup, dirtyMinFrame,
            claimSlot, claimKey, claimKey2, rad, hitSamples);
        if ((lookupStatus == Q2_WRC_LOOKUP_CLAIMED_NEW ||
             lookupStatus == Q2_WRC_LOOKUP_HIT_CLAIM_REFRESH ||
             lookupStatus == Q2_WRC_LOOKUP_STALE_CLAIM_REFRESH) &&
            allowQueueWarmup && claimSlot < Q2_RADIANCE_CACHE_SIZE)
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
        if (lookupStatus == Q2_WRC_LOOKUP_HIT || lookupStatus == Q2_WRC_LOOKUP_HIT_CLAIM_REFRESH)
        {
            if (hitSamples < 4u && globalUniform.antiFireflyEnabled != 0u)
            {
                const float3 tier3 = fgEvalTier3Fallback(payload, origin, rayDir, hitDistance, cosTheta);
                const float maturity = saturate(float(max(hitSamples, 1u)) * 0.25);
                rad = lerp(tier3, rad, maturity);
            }
            return fgSoftClampRadiance(rad, fireflyShoulder);
        }
        if (lookupStatus == Q2_WRC_LOOKUP_STALE_HIT || lookupStatus == Q2_WRC_LOOKUP_STALE_CLAIM_REFRESH)
        {
            const float3 tier3 = fgEvalTier3Fallback(payload, origin, rayDir, hitDistance, cosTheta);
            const float t3Energy = q2RadianceCacheEnergy(tier3);
            const float radEnergy = q2RadianceCacheEnergy(rad);
            const float staleCap = t3Energy * (screenStale ? 1.35 : 1.85) + (screenStale ? 0.03 : 0.08);
            if (radEnergy > staleCap && radEnergy > 1e-6)
            {
                rad *= (staleCap / radEnergy);
            }
            return fgSoftClampRadiance(rad, fireflyShoulder);
        }
    }

    return fgSoftClampRadiance(fgEvalTier3Fallback(payload, origin, rayDir, hitDistance, cosTheta), fireflyShoulder);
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
    const float3 primaryRayDir = safeNormalize(getRayDir(getPixelUVWithJitter(regPix)));
    const float3 surfPos = (viewDepth > 0.0)
        ? (globalUniform.cameraPosition.xyz + primaryRayDir * viewDepth)
        : surfPosEnc.xyz;
    const uint instCustomIndex = asuint(surfPosEnc.a);
    const float3 surfNormal = decodeNormal(g_fgNormal.Load(int3(cbPix, 0)).r);
    const float3 surfNormalGeom = decodeNormal(g_fgNormalGeometry.Load(int3(cbPix, 0)).r);
    const uint cluster = g_fgCluster.Load(int3(cbPix, 0)).r;

    const float3 rayOrigin = surfPos + surfNormalGeom * (2.5e-4 * globalUniform.sceneUnitsPerHostUnit);
    const float rayTMin = 2.5e-5 * globalUniform.sceneUnitsPerHostUnit;
    const uint cullMask = getIndirectIlluminationCullMask(instCustomIndex);
    const uint rayFlags = getAdditionalRayFlags();

    // Spatial 2D blue noise + Martin Roberts R2 quasirandom temporal offset (O(1/N) vs O(1/sqrt(N))
    // temporal convergence across frames without clumping on grazing emissive surfaces).
    const int2 bnCoord = int2(uint2(fgPix) & (BLUE_NOISE_TEXTURE_SIZE - 1u));
    const float2 uBase = blueNoiseTextures.Load(int4(bnCoord, 0, 0)).xy;
    const float2 r2Step = float2(0.7548776662466927, 0.5698402909980532);
    const float2 uDiff = frac(uBase + frac(float(globalUniform.frameId & 1023u) * r2Step));

    const bool forceWarmup = ((g_fgPush.warmupFlags & 1u) != 0u);
    const uint warmupMask =
        ((forceWarmup || (((uint(fgPix.x) ^ uint(fgPix.y) ^ globalUniform.frameId) & 3u) == 0u)) ? 1u : 0u) |
        ((forceWarmup || (((uint(fgPix.x) + uint(fgPix.y) + globalUniform.frameId) & 1u) == 0u)) ? 2u : 0u);

    // Cosine-weighted diffuse Final Gather ray (0 indirect shadow rays; specular lives in W3.2 pass)
    float oneOverPdfDiff = 1.0;
    const float3 diffDir = sampleLambertian(surfNormal, uDiff.x, uDiff.y, oneOverPdfDiff);
    float3 diffContrib = (float3)0.0;
    float diffHitDist = 0.0;

    const float ndotl = dot(surfNormal, diffDir);
    const float ngdotl = dot(surfNormalGeom, diffDir);
    if (ndotl > 0.0 && ngdotl > 0.0)
    {
        float hitT = globalUniform.rayLength;
        const ShPayload diffPayload = traceInlineRay(
            rayOrigin, diffDir, rayFlags, cullMask, rayTMin, globalUniform.rayLength, hitT);
        rayStatsAdd(RAY_STATS_CATEGORY_INDIRECT, 1);

        const float cosTheta = saturate(min(ndotl, ngdotl));
        const float3 hitRad = fgResolveHitRadiance(
            diffPayload, rayOrigin, diffDir, hitT, cosTheta, cluster, warmupMask);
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
}
