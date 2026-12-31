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
// Wave 3 Slice 2 Indirect Specular hierarchy at (1/2)x(1/2) or (1/4)x(1/4) resolution:
//   - Skips sky and water/waterfall/glass split pixels (throughput.a > 0.5).
//   - Rough surfaces (roughness >= 0.72): 0 SSR, 0 RT -> LightVolume octahedral refit.
//   - Matte-to-smooth surfaces (roughness < 0.72):
//       Stage 1: Hierarchical (minZ, maxZ) Hi-Z cone-traced SSR on 6-mip screenRadianceHistory
//       Stage 2: Smoothness-gated (roughness < 0.45) inline RayQuery fallback (Screen -> WRC -> LightVolume)

#define COMPUTE_SHADER_INLINE_RT 1
#define MATERIAL_MAX_ALBEDO_LAYERS 1
#define LIGHT_SAMPLE_METHOD (LIGHT_SAMPLE_METHOD_INDIR)

#define DESC_SET_TLAS 0
#define DESC_SET_IND_SPEC 1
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
#include "IndirectSpecularCommon.hlsli"

[[vk::binding(0,  DESC_SET_IND_SPEC)]] Texture2D<uint4>  g_specNormal;
[[vk::binding(1,  DESC_SET_IND_SPEC)]] Texture2D<uint4>  g_specNormalGeometry;
[[vk::binding(2,  DESC_SET_IND_SPEC)]] Texture2D<float4> g_specMetallicRoughness;
[[vk::binding(3,  DESC_SET_IND_SPEC)]] Texture2D<float4> g_specSurfacePosition;
[[vk::binding(4,  DESC_SET_IND_SPEC)]] Texture2D<float4> g_specViewDirection;
[[vk::binding(5,  DESC_SET_IND_SPEC)]] Texture2D<float4> g_specThroughput;
[[vk::binding(6,  DESC_SET_IND_SPEC)]] Texture2D<float4> g_specAlbedo;
[[vk::binding(7,  DESC_SET_IND_SPEC)]] Texture2D<uint4>  g_specCluster;
[[vk::binding(8,  DESC_SET_IND_SPEC)]] Texture2D<float4> g_specViewDepth;
[[vk::binding(9,  DESC_SET_IND_SPEC)]] Texture2D<float4> g_specViewDepthPrev;
[[vk::binding(10, DESC_SET_IND_SPEC)]] Texture2D<float4> g_specSurfacePositionPrev;
[[vk::binding(11, DESC_SET_IND_SPEC)]] Texture2D<uint4>  g_specNormalGeometryPrev;
[[vk::binding(12, DESC_SET_IND_SPEC)]] Texture2D<uint4>  g_specIsSky;
[[vk::binding(13, DESC_SET_IND_SPEC)]] Texture2D<float4> g_specScreenRadiancePrev;
[[vk::binding(14, DESC_SET_IND_SPEC)]] Texture2D<float2> g_specHiZDepth;
[[vk::binding(15, DESC_SET_IND_SPEC)]] Texture2D<uint4>  g_specGiDiffuse;

[[vk::binding(16, DESC_SET_IND_SPEC), vk::image_format("rgba16f")]] RWTexture2D<float4> g_specOutRaw;
[[vk::binding(17, DESC_SET_IND_SPEC)]] SamplerState g_specScreenSampler;

struct IndSpecPush
{
    uint specFlags;
};
[[vk::push_constant]] ConstantBuffer<IndSpecPush> g_specPush;

float3 specSoftClampRadiance(const float3 rad, const float shoulder)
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

bool specProjectClipRayToUv(const float4 clipOrigin, const float4 clipDir, const float t, out float2 outUv)
{
    const float4 clipPos = clipOrigin + clipDir * t;
    if (clipPos.w <= 1e-4)
    {
        outUv = (float2)0.0;
        return false;
    }
    outUv = (clipPos.xy / clipPos.w) * 0.5 + 0.5;
    return all(outUv > 0.001) && all(outUv < 0.999);
}

float3 specFilterScreenEmissionForRoughness(const float4 histSample, const float surfRoughness)
{
    float3 rgb = max(histSample.rgb, (float3)0.0);
    const float lum = getLuminance(rgb);
    if (histSample.a < 0.0)
    {
        const float emisDamp = smoothstep(0.06, 0.18, surfRoughness);
        const float targetCap = lerp(max(lum, 12.0), 0.28, emisDamp);
        if (lum > targetCap && lum > 1e-6)
        {
            rgb *= (targetCap / lum);
        }
    }
    else if (lum > histSample.a && lum > 1e-6)
    {
        const float shaftDamp = smoothstep(0.08, 0.22, surfRoughness);
        rgb *= (lerp(lum, histSample.a, shaftDamp) / lum);
    }
    return rgb;
}

bool specTryTier1ScreenCache(const float3 hitPos, const float3 hitNormalGeom,
                             const float originRoughness, const float fireflyShoulder,
                             out float3 outRadiance)
{
    outRadiance = (float3)0.0;
    uint histW = 0u;
    uint histH = 0u;
    g_specScreenRadiancePrev.GetDimensions(histW, histH);
    if (histW <= 1u || histH <= 1u)
    {
        return false;
    }

    const float4 clipPrev = mul(globalUniform.projectionPrev, mul(globalUniform.viewPrev, float4(hitPos, 1.0)));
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
    const float depthPrev = g_specViewDepthPrev.Load(int3(cbPrev, 0)).r;
    if (!(depthPrev > 0.0 && depthPrev <= globalUniform.rayLength))
    {
        return false;
    }

    const float4 posPrevEnc = g_specSurfacePositionPrev.Load(int3(cbPrev, 0));
    if ((asuint(posPrevEnc.w) & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u)
    {
        return false;
    }
    const float3 posPrev = posPrevEnc.xyz;
    const float3 nGeomPrev = decodeNormal(g_specNormalGeometryPrev.Load(int3(cbPrev, 0)).r);
    const float camDistPrev = max(length(hitPos - globalUniform.cameraPositionPrev.xyz), 0.25);
    if (length(posPrev - hitPos) > 0.08 * camDistPrev || dot(nGeomPrev, hitNormalGeom) < 0.70)
    {
        return false;
    }

    const float4 rawHist4 = g_specScreenRadiancePrev.Load(int3(regPrev, 0));
    if (!all(isfinite(rawHist4)))
    {
        return false;
    }

    const float3 rawHist = specFilterScreenEmissionForRoughness(rawHist4, originRoughness);
    outRadiance = specSoftClampRadiance(rawHist, fireflyShoulder);
    return true;
}

float3 specResolveRtHit(const ShPayload payload, const float3 origin, const float3 rayDir,
                        const float originRoughness, const uint originCluster)
{
    const float skyLod = saturate(originRoughness) * (SKY_MIP_COUNT - 1.0);
    if (!doesPayloadContainHitInfo(payload))
    {
        if (originCluster > 0u && !q2ClusterSeesSky(originCluster))
        {
            return (float3)0.0;
        }
        return max(getSkyAmbientMultiplied(rayDir, skyLod), (float3)0.0);
    }

    int hitInstId = 0;
    int hitCustomIdx = 0;
    unpackInstanceIdAndCustomIndex(payload.instIdAndIndex, hitInstId, hitCustomIdx);
    if ((hitCustomIdx & INSTANCE_CUSTOM_INDEX_FLAG_SKY) != 0)
    {
        if (originCluster > 0u && !q2ClusterSeesSky(originCluster))
        {
            return (float3)0.0;
        }
        return max(getSkyAmbientMultiplied(rayDir, skyLod), (float3)0.0);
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
        if (originCluster > 0u && !q2ClusterSeesSky(originCluster))
        {
            return (float3)0.0;
        }
        return max(getSkyAmbientMultiplied(rayDir, skyLod), (float3)0.0);
    }

    if (hitIsBackface)
    {
        return (float3)0.0;
    }

    const bool isRayOnlyEmis = (hitGeomFlags & GEOM_INST_FLAG_EMISSION_RAY_ONLY) != 0u;
    const float roughT = smoothstep(0.08, 0.32, originRoughness);
    const float fireflyShoulder = (globalUniform.antiFireflyEnabled != 0u)
        ? lerp(12.0, 1.15, smoothstep(0.02, 0.22, originRoughness))
        : lerp(50.0, 2.2, roughT);
    const bool debugIsolatesLighting = (globalUniform.debugShowFlags &
        (DEBUG_SHOW_FLAG_ONLY_DIRECT_DIFFUSE |
         DEBUG_SHOW_FLAG_ONLY_INDIRECT_DIFFUSE |
         DEBUG_SHOW_FLAG_ONLY_SPECULAR)) != 0u;
    const bool screenStale = debugIsolatesLighting || q2LightVolumeIsScreenHistoryStale(hitPos, 0.25);
    uint dirtyMinFrame = 0u;
    q2LightVolumeGetDirtyMinFrame(hitPos, 0.25, dirtyMinFrame);

    float3 rad = (float3)0.0;
    const bool skipRayOnlyTier1 = isRayOnlyEmis && (roughT > 0.0);
    if (!screenStale && !skipRayOnlyTier1 &&
        specTryTier1ScreenCache(hitPos, hitNormalGeom, originRoughness, fireflyShoulder, rad))
    {
        if (roughT > 0.0)
        {
            const float radLum = getLuminance(rad);
            float3 lvCheck = (float3)0.0;
            if (radLum > 0.08 && q2SampleLightVolumeOctahedral(hitPos, hitNormalGeom, -rayDir, lvCheck))
            {
                const float lvCap = getLuminance(max(lvCheck * (1.0 / M_PI), (float3)0.0)) * lerp(10.0, 3.0, roughT)
                    + lerp(6.0, 0.45, roughT);
                if (radLum > lvCap && radLum > 1e-6)
                {
                    rad *= (lvCap / radLum);
                }
            }
        }
        return rad;
    }
    if (!isRayOnlyEmis && (hitGeomEmission <= 0.0) &&
        q2RadianceCacheGetMinFrame(hitPos, hitNormalGeom, hitCluster, dirtyMinFrame, rad))
    {
        return specSoftClampRadiance(q2NormalizeSdrIndirectRadiance(rad), fireflyShoulder);
    }

    const ShHitInfo hit = getHitInfoBounce(payload, origin, originRoughness, 0.0);
    float3 irr = (float3)0.0;
    q2SampleLightVolumeOctahedral(hit.hitPosition, hit.normal, -rayDir, irr);
    float3 tier3 = q2NormalizeSdrIndirectRadiance(max(irr * (1.0 / M_PI), (float3)0.0) * hit.albedo);
    if (hit.emission > 0.0 && isfinite(hit.emission))
    {
        float3 rawEmis = max(hit.emission * hit.albedo, (float3)0.0);
        if (isRayOnlyEmis)
        {
            const float hitDist = max(length(hit.hitPosition - origin), 0.0);
            const float distFalloff = 1.0 / (1.0 + hitDist * hitDist * lerp(0.0, 0.85, roughT));
            const float emisCap = lerp(9.0, 0.70, smoothstep(0.02, 0.24, originRoughness)) * distFalloff;
            rawEmis *= lerp(1.0, distFalloff, roughT);
            const float emisLum = getLuminance(rawEmis);
            if (emisLum > emisCap && emisLum > 1e-6)
            {
                rawEmis *= (emisCap / emisLum);
            }
        }
        else
        {
            // Keep standard emissive surface radiance invariant along the reflection ray.
            const float emisCap = lerp(9.0, 1.25, smoothstep(0.02, 0.30, originRoughness));
            const float emisLum = getLuminance(rawEmis);
            if (emisLum > emisCap && emisLum > 1e-6)
            {
                rawEmis *= (emisCap / emisLum);
            }
        }
        tier3 += rawEmis;
    }
    return specSoftClampRadiance(tier3, fireflyShoulder);
}

void specTraceHiZSsr(const float3 origin, const float3 rayDir, const float3 camPos,
                     const bool isOriginFirstPerson, const float surfRoughness,
                     const int width, const int height, const uint hiZMipCount,
                     const uint screenMipCount, const float fireflyShoulder,
                     out float3 outRad, out float outHitDist, out float outWeight)
{
    outRad = (float3)0.0;
    outHitDist = 0.0;
    outWeight = 0.0;

    const float maxRange = min(globalUniform.rayLength, 48.0);
    const float originCamDist = length(origin - camPos);
    const float baseStep = max(0.035, originCamDist * 0.015);
    const int maxMip = max(int(hiZMipCount) - 1, 0);

    const float4 clipOrigin = mul(globalUniform.projection, mul(globalUniform.view, float4(origin, 1.0)));
    const float4 clipDir = mul(globalUniform.projection, mul(globalUniform.view, float4(rayDir, 0.0)));
    const float3 relOrigin = origin - camPos;
    const float origDistSq = dot(relOrigin, relOrigin);
    const float origDotDir2 = 2.0 * dot(relOrigin, rayDir);
    const float rayDirLenSq = dot(rayDir, rayDir);

    float tPrev = 0.0;
    int mip = 0;
    bool hitFound = false;
    float2 hitUv = (float2)0.0;
    float hitT = 0.0;

    for (int i = 0; i < 28; i++)
    {
        const float stepAtMip = clamp(max(baseStep, tPrev * 0.12) * float(1u << uint(mip)), baseStep, 1.5);
        const float tTry = tPrev + stepAtMip;
        if (tTry > maxRange)
        {
            break;
        }

        float2 probeUv = (float2)0.0;
        if (!specProjectClipRayToUv(clipOrigin, clipDir, tTry, probeUv))
        {
            if (mip > 0)
            {
                mip--;
                continue;
            }
            break;
        }

        const float rayDist = sqrt(max(origDistSq + (origDotDir2 + rayDirLenSq * tTry) * tTry, 0.0));
        float2 depthInterval;
        if (mip == 0)
        {
            const int2 fullPix = clamp(int2(probeUv * float2(float(width), float(height))),
                                       int2(0, 0), int2(width - 1, height - 1));
            const int2 cbPix = getCheckerboardPix(fullPix);
            const float d0 = g_specViewDepth.Load(int3(cbPix, 0)).r;
            const bool sky0 = g_specIsSky.Load(int3(cbPix, 0)).r != 0u;
            depthInterval = (!sky0 && d0 > 0.0 && d0 <= globalUniform.rayLength)
                ? float2(d0, d0)
                : float2(65000.0, 0.0);
        }
        else
        {
            const uint hizMip = uint(mip - 1);
            const uint2 hiZBase = max(uint2(uint(width) >> 1u, uint(height) >> 1u), uint2(1u, 1u));
            const uint2 mipDim = max(hiZBase >> hizMip, uint2(1u, 1u));
            const int2 mipPix = clamp(int2(probeUv * float2(mipDim)), int2(0, 0), int2(mipDim) - int2(1, 1));
            depthInterval = g_specHiZDepth.Load(int3(mipPix, int(hizMip)));
        }
        const float minDepth = depthInterval.x;
        const float maxDepth = depthInterval.y;
        const float thickMargin = max(0.14, stepAtMip * 2.5 + 0.04 * rayDist);

        if (rayDist < minDepth || rayDist > maxDepth + thickMargin)
        {
            tPrev = tTry;
            mip = min(mip + 1, maxMip);
            continue;
        }

        if (mip > 0)
        {
            mip--;
            continue;
        }

        float lo = tPrev;
        float hi = tTry;
        hitUv = probeUv;
        hitT = tTry;
        [unroll]
        for (int b = 0; b < 3; b++)
        {
            const float mid = 0.5 * (lo + hi);
            float2 midUv = (float2)0.0;
            if (!specProjectClipRayToUv(clipOrigin, clipDir, mid, midUv))
            {
                break;
            }
            const int2 midPix = clamp(int2(midUv * float2(float(width), float(height))),
                                      int2(0, 0), int2(width - 1, height - 1));
            const int2 midCb = getCheckerboardPix(midPix);
            const float midD = g_specViewDepth.Load(int3(midCb, 0)).r;
            const bool midSky = g_specIsSky.Load(int3(midCb, 0)).r != 0u;
            const float midDepth = (!midSky && midD > 0.0 && midD <= globalUniform.rayLength) ? midD : 65000.0;
            const float midRayDist = sqrt(max(origDistSq + (origDotDir2 + rayDirLenSq * mid) * mid, 0.0));
            if (midRayDist >= midDepth && (midRayDist - midDepth) <= thickMargin)
            {
                hi = mid;
                hitUv = midUv;
                hitT = mid;
            }
            else
            {
                lo = mid;
            }
        }
        const int2 candReg = clamp(int2(hitUv * float2(float(width), float(height))),
                                   int2(0, 0), int2(width - 1, height - 1));
        const int2 candCb = getCheckerboardPix(candReg);
        const uint candInstFlags = asuint(g_specSurfacePosition.Load(int3(candCb, 0)).a);
        const bool candFirstPerson = (candInstFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u;
        if (candFirstPerson && (!isOriginFirstPerson || hitT < 0.08))
        {
            tPrev = tTry;
            continue;
        }
        hitFound = true;
        break;
    }

    if (!hitFound)
    {
        return;
    }

    const int2 hitReg = clamp(int2(hitUv * float2(float(width), float(height))), int2(0, 0), int2(width - 1, height - 1));
    const int2 hitCb = getCheckerboardPix(hitReg);
    const uint hitInstFlags = asuint(g_specSurfacePosition.Load(int3(hitCb, 0)).a);
    if ((hitInstFlags & (uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC) |
                         SURFACE_FLAG_MOVABLE |
                         uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON_VIEWER))) != 0u)
    {
        return;
    }
    const float3 hitGeoNormCur = decodeNormal(g_specNormalGeometry.Load(int3(hitCb, 0)).r);
    if (dot(hitGeoNormCur, -rayDir) <= 0.05)
    {
        return;
    }

    const float hitSceneDepth = g_specViewDepth.Load(int3(hitCb, 0)).r;
    if (!(hitSceneDepth > 0.0 && hitSceneDepth <= globalUniform.rayLength))
    {
        return;
    }
    const float3 hitSurfPos = g_specSurfacePosition.Load(int3(hitCb, 0)).xyz;
    const float3 hitRayPos = origin + rayDir * hitT;
    if (length(hitSurfPos - hitRayPos) > max(0.35, 0.12 * length(hitRayPos - camPos)))
    {
        return;
    }
    const bool debugIsolatesLighting = (globalUniform.debugShowFlags &
        (DEBUG_SHOW_FLAG_ONLY_DIRECT_DIFFUSE |
         DEBUG_SHOW_FLAG_ONLY_INDIRECT_DIFFUSE |
         DEBUG_SHOW_FLAG_ONLY_SPECULAR)) != 0u;
    if (debugIsolatesLighting || q2LightVolumeIsScreenHistoryStale(hitSurfPos, 0.25))
    {
        return;
    }

    const float4 clipPrev = mul(globalUniform.projectionPrev, mul(globalUniform.viewPrev, float4(hitSurfPos, 1.0)));
    if (clipPrev.w <= 1e-4)
    {
        return;
    }

    const float2 uvPrev = (clipPrev.xy / clipPrev.w) * 0.5 + 0.5;
    if (any(uvPrev <= 0.002) || any(uvPrev >= 0.998))
    {
        return;
    }

    const int2 regPrev = clamp(int2(uvPrev * float2(float(width), float(height))), int2(0, 0), int2(width - 1, height - 1));
    const int2 cbPrev = getCheckerboardPix(regPrev);
    const float depthPrev = g_specViewDepthPrev.Load(int3(cbPrev, 0)).r;
    if (!(depthPrev > 0.0 && depthPrev <= globalUniform.rayLength))
    {
        return;
    }

    const float4 posPrevEnc = g_specSurfacePositionPrev.Load(int3(cbPrev, 0));
    if (!isOriginFirstPerson && ((asuint(posPrevEnc.w) & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u))
    {
        return;
    }
    const float3 posPrev = posPrevEnc.xyz;
    const float3 nGeomPrev = decodeNormal(g_specNormalGeometryPrev.Load(int3(cbPrev, 0)).r);
    const float camDistPrev = max(length(hitSurfPos - globalUniform.cameraPositionPrev.xyz), 0.25);
    if (length(posPrev - hitSurfPos) > 0.10 * camDistPrev || dot(nGeomPrev, hitGeoNormCur) < 0.65)
    {
        return;
    }

    const float projScaleY = 0.5 * abs(getColumn(globalUniform.projection, 1).y) * float(height);
    const float ggxAlpha = surfRoughness * surfRoughness;
    const float hitCamDist = max(length(hitSurfPos - camPos), 0.1);
    const float coneDiameterPx = (2.0 * hitT * ggxAlpha / hitCamDist) * projScaleY;
    const float coneMip = clamp(log2(max(coneDiameterPx, 1.0)), 0.0, float(max(screenMipCount, 1u) - 1u));

    const float4 rawHist4 = g_specScreenRadiancePrev.SampleLevel(g_specScreenSampler, uvPrev, coneMip);
    if (!all(isfinite(rawHist4)))
    {
        return;
    }

    const float3 rawHist = specFilterScreenEmissionForRoughness(rawHist4, surfRoughness);
    const float edgeCur = min(min(hitUv.x, 1.0 - hitUv.x), min(hitUv.y, 1.0 - hitUv.y));
    const float edgePrev = min(min(uvPrev.x, 1.0 - uvPrev.x), min(uvPrev.y, 1.0 - uvPrev.y));
    outRad = specSoftClampRadiance(rawHist, fireflyShoulder);
    outHitDist = clamp(hitT, 0.0, 64.0);
    outWeight = smoothstep(0.01, 0.08, min(edgeCur, edgePrev));
}

bool specPayloadHitMoved(const ShPayload pl)
{
    if (!doesPayloadContainHitInfo(pl))
    {
        return false;
    }

    int instanceID, instCustomIndex;
    int localGeomIndex, primIndex;
    unpackInstanceIdAndCustomIndex(pl.instIdAndIndex, instanceID, instCustomIndex);
    unpackGeometryAndPrimitiveIndex(pl.geomAndPrimIndex, localGeomIndex, primIndex);

    const int globalGeomIndex = getGeometryIndex(instanceID, instCustomIndex, localGeomIndex);
    const ShGeometryInstance inst = geometryInstances[globalGeomIndex];
    const bool isDynamic = (instCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC) != 0;
    const bool isMovable = (inst.flags & GEOM_INST_FLAG_IS_MOVABLE) != 0;
    const bool isViewer = (instCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON_VIEWER) != 0;
    if (!isDynamic && !isMovable && !isViewer)
    {
        return false;
    }

    const float3 bary = float3(1.0 - pl.baryCoords.x - pl.baryCoords.y, pl.baryCoords.x, pl.baryCoords.y);
    const float3 curPos = mul(getOnlyCurPositions(globalGeomIndex, instCustomIndex, primIndex), bary);
    const float3 prevPos = mul(getOnlyPrevPositions(globalGeomIndex, instCustomIndex, primIndex), bary);
    const float3 delta = prevPos - curPos;
    return dot(delta, delta) > 1e-6;
}

float3 specSafeDominantReflDir(const float3 surfNormal, const float3 surfNormalGeom,
                               const float3 toViewerDir, const float roughness)
{
    const float3 refl = reflect(-toViewerDir, surfNormal);
    const float r2 = roughness * roughness;
    const float domBlend = saturate(r2 * (sqrt(r2) + r2) * 0.35);
    float3 evalR = safeNormalize(lerp(refl, surfNormal, domBlend));
    const float rDotG = dot(evalR, surfNormalGeom);
    if (rDotG < 0.02)
    {
        evalR = safeNormalize(evalR - surfNormalGeom * (rDotG - 0.02));
    }
    return evalR;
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
    const int2 specPix = int2(dispatchThreadID.xy);
    if (specPix.x >= gridDim.x || specPix.y >= gridDim.y)
    {
        return;
    }

    if (globalUniform.finalGatherParams.x == 0u)
    {
        g_specOutRaw[specPix] = (float4)0.0;
        return;
    }

    const int2 regPix = q2FgSampleCoord(specPix, step, globalUniform.frameId, width, height);
    const int2 cbPix = getCheckerboardPix(regPix);

    const float viewDepth = g_specViewDepth.Load(int3(cbPix, 0)).r;
    const bool isSky = (g_specIsSky.Load(int3(cbPix, 0)).r != 0u) ||
                       !(abs(viewDepth) <= globalUniform.rayLength);
    const bool isSplitSurface = (g_specThroughput.Load(int3(cbPix, 0)).a > 0.5);
    if (isSky || isSplitSurface)
    {
        g_specOutRaw[specPix] = (float4)0.0;
        return;
    }

    const float4 surfPosEnc = g_specSurfacePosition.Load(int3(cbPix, 0));
    const uint instCustomIndex = asuint(surfPosEnc.a);
    const float3 primaryRayDir = safeNormalize(getRayDir(getPixelUVWithJitter(regPix)));
    const float3 surfPos = surfPosEnc.xyz;
    const float3 surfNormal = decodeNormal(g_specNormal.Load(int3(cbPix, 0)).r);
    const float3 surfNormalGeom = decodeNormal(g_specNormalGeometry.Load(int3(cbPix, 0)).r);
    const float2 metalRough = g_specMetallicRoughness.Load(int3(cbPix, 0)).xy;
    if (metalRough.x <= 0.002 && metalRough.y >= 0.795)
    {
        g_specOutRaw[specPix] = float4(0.0, 0.0, 0.0, -9999.0);
        return;
    }
    const float surfRoughness = metalRough.y;
    const float3 toViewerDir = (viewDepth > 0.0)
        ? (-primaryRayDir)
        : safeNormalize(-g_specViewDirection.Load(int3(cbPix, 0)).xyz);
    const uint cluster = unpackQ2Cluster(g_specCluster.Load(int3(cbPix, 0)).r);
    const float3 giDiffuse = decodeE5B9G9R9(g_specGiDiffuse.Load(int3(regPix, 0)).r);
    const float3 albedo = g_specAlbedo.Load(int3(regPix, 0)).rgb;
    const float3 specColor = getSpecularColor(albedo, metalRough.x);
    const float ndotv = q2MacroBoundedNdotV(surfNormal, surfNormalGeom, toViewerDir, surfRoughness);

    if (surfRoughness >= Q2_SPEC_SSR_ROUGHNESS_MAX)
    {
        const float3 evalR = specSafeDominantReflDir(surfNormal, surfNormalGeom, toViewerDir, surfRoughness);
        const float3 lvSpec = q2EvalRefitLightVolumeSpecular(
            surfPos, evalR, surfNormal, surfNormalGeom, toViewerDir, giDiffuse, surfRoughness, cluster)
            * q2EvalEnvBrdfDemod(specColor, surfRoughness, ndotv);
        g_specOutRaw[specPix] = float4(all(isfinite(lvSpec)) ? max(lvSpec, (float3)0.0) : (float3)0.0, 4.0);
        return;
    }

    const uint hiZMipCount = max(g_specPush.specFlags & 0xFFu, 1u);
    const bool screenPrevValid = (g_specPush.specFlags & 0x100u) != 0u;
    const uint screenMipCount = max((g_specPush.specFlags >> 16u) & 0xFFu, 1u);
    const bool isOriginFirstPerson = (instCustomIndex & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u;
    const bool isMovableDielectric = ((instCustomIndex & SURFACE_FLAG_MOVABLE) != 0u) && (metalRough.x < 0.5);
    const float fireflyShoulder = (globalUniform.antiFireflyEnabled != 0u)
        ? lerp(12.0, 1.15, smoothstep(0.02, 0.22, surfRoughness))
        : (isMovableDielectric
            ? lerp(18.0, 2.2, smoothstep(0.05, 0.25, surfRoughness))
            : lerp(50.0, 2.2, smoothstep(0.08, 0.32, surfRoughness)));

    // Regime 2 (0.45 <= r < 0.72): zero RT rays and zero VNDF grazing noise; blend pre-filtered
    // 6-mip cone Hi-Z SSR with LightVolume refit along the Lagarde dominant reflection direction.
    if (surfRoughness >= Q2_SPEC_RT_ROUGHNESS_MAX)
    {
        const float3 evalR = specSafeDominantReflDir(surfNormal, surfNormalGeom, toViewerDir, surfRoughness);
        float3 ssrRad = (float3)0.0;
        float ssrHitDist = 0.0;
        float ssrWeight = 0.0;
        if (viewDepth > 0.0 && screenPrevValid)
        {
            const float3 ssrOrigin = surfPos + surfNormalGeom * max(0.03, viewDepth * 0.008);
            specTraceHiZSsr(ssrOrigin, evalR, globalUniform.cameraPosition.xyz,
                            isOriginFirstPerson, surfRoughness,
                            width, height, hiZMipCount, screenMipCount, fireflyShoulder,
                            ssrRad, ssrHitDist, ssrWeight);
        }
        const float3 lvRad = q2EvalRefitLightVolumeSpecular(
            surfPos, evalR, surfNormal, surfNormalGeom, toViewerDir, giDiffuse, surfRoughness, cluster);
        const float lvBlendSsr = smoothstep(0.28, Q2_SPEC_SSR_ROUGHNESS_MAX, surfRoughness);
        const float ssrMix = ssrWeight * (1.0 - lvBlendSsr);
        const float3 effRad = lerp(lvRad, ssrRad, ssrMix);
        const float3 demodSpec = effRad * q2EvalEnvBrdfDemod(specColor, surfRoughness, ndotv);
        const float specHitDist = lerp(4.0, ssrHitDist, ssrMix);
        g_specOutRaw[specPix] = float4(all(isfinite(demodSpec)) ? max(demodSpec, (float3)0.0) : (float3)0.0, specHitDist);
        return;
    }

    const int2 bnCoord = int2(uint2(specPix) & (BLUE_NOISE_TEXTURE_SIZE - 1u));
    const uint bnLayer = (globalUniform.frameId * 2u + 1u) % BLUE_NOISE_TEXTURE_COUNT;
    const float2 uSpec = blueNoiseTextures.Load(int4(bnCoord, int(bnLayer), 0)).xy;

    float oneOverPdfSpec = 1.0;
    const float effRough = max(surfRoughness, 0.02);
    const float mirrorTighten = smoothstep(0.005, 0.03, surfRoughness);
    const float uLobeX = uSpec.x * mirrorTighten;
    const float3 specDir = sampleSmithGGX(surfNormal, toViewerDir, effRough, uLobeX, uSpec.y, oneOverPdfSpec);
    const float nl = dot(surfNormal, specDir);
    const float ngl = dot(surfNormalGeom, specDir);

    if (!(nl > 0.0 && ngl > 0.0))
    {
        const float3 evalR = specSafeDominantReflDir(surfNormal, surfNormalGeom, toViewerDir, surfRoughness);
        const float3 lvSpec = q2EvalRefitLightVolumeSpecular(
            surfPos, evalR, surfNormal, surfNormalGeom, toViewerDir, giDiffuse, surfRoughness, cluster)
            * q2EvalEnvBrdfDemod(specColor, surfRoughness, ndotv);
        g_specOutRaw[specPix] = float4(all(isfinite(lvSpec)) ? max(lvSpec, (float3)0.0) : (float3)0.0, 4.0);
        return;
    }

    float3 ssrRad = (float3)0.0;
    float ssrHitDist = 0.0;
    float ssrWeight = 0.0;
    if (viewDepth > 0.0 && screenPrevValid)
    {
        const float3 ssrOrigin = surfPos + surfNormalGeom * max(0.03, viewDepth * 0.008);
        specTraceHiZSsr(ssrOrigin, specDir, globalUniform.cameraPosition.xyz,
                        isOriginFirstPerson, surfRoughness,
                        width, height, hiZMipCount, screenMipCount, fireflyShoulder,
                        ssrRad, ssrHitDist, ssrWeight);
    }

    float3 fallbackRad = ssrRad;
    float fallbackHitDist = ssrHitDist;
    bool hasLvFallback = false;
    float3 cachedLvRad = (float3)0.0;
    bool rtHitMoved = false;
    bool usedSingleRayRt = false;
    if (ssrWeight < 0.98)
    {
        const bool allowRt = (surfRoughness < Q2_SPEC_RT_ROUGHNESS_MAX);
        const bool doRt = allowRt &&
                          ((surfRoughness < Q2_SPEC_STOCHASTIC_RT_ROUGHNESS) ||
                           (((uint(specPix.x) ^ uint(specPix.y) ^ globalUniform.frameId) & 1u) == 0u));
        if (doRt)
        {
            const float3 viewPush = (dot(toViewerDir, surfNormalGeom) > 0.0) ? toViewerDir : (float3)0.0;
            const float3 rayOrigin = surfPos + (surfNormalGeom + viewPush) * (2.5e-4 * globalUniform.sceneUnitsPerHostUnit);
            const float rayTMin = 2.5e-5 * globalUniform.sceneUnitsPerHostUnit;
            const uint baseCullMask = getIndirectIlluminationCullMask(instCustomIndex);
            const uint cullMask = (surfRoughness >= 0.25) ? q2GetSecondaryNearCullMask(baseCullMask) : baseCullMask;
            const uint rayFlags = getAdditionalRayFlags() | ((surfRoughness > 0.25) ? RAY_FLAG_FORCE_OPAQUE : 0u);
            const bool specIndoorCapped = (cluster > 0u) && !q2ClusterSeesSky(cluster);
            const float specTMax = specIndoorCapped
                ? lerp(min(globalUniform.rayLength, 48.0), min(globalUniform.rayLength, 14.0),
                       smoothstep(0.18, 0.45, surfRoughness))
                : globalUniform.rayLength;

            float hitT = specTMax;
            const ShPayload specPayload = traceInlineRay(
                rayOrigin, specDir, rayFlags, cullMask, rayTMin, specTMax, hitT);
            rayStatsAdd(RAY_STATS_CATEGORY_INDIRECT, 1);
            if (doesPayloadContainHitInfo(specPayload))
            {
                int hitInstId, hitCustomIdx, hitGeomIdx, hitPrimIdx;
                unpackInstanceIdAndCustomIndex(specPayload.instIdAndIndex, hitInstId, hitCustomIdx);
                unpackGeometryAndPrimitiveIndex(specPayload.geomAndPrimIndex, hitGeomIdx, hitPrimIdx);
                rayStatsMarkHitChunk(hitInstId, hitCustomIdx, hitGeomIdx);
            }

            if (!doesPayloadContainHitInfo(specPayload) && specTMax < globalUniform.rayLength)
            {
                cachedLvRad = q2EvalRefitLightVolumeSpecular(
                    surfPos, specDir, surfNormal, surfNormalGeom, toViewerDir, giDiffuse, surfRoughness, cluster);
                hasLvFallback = true;
                fallbackRad = cachedLvRad;
                fallbackHitDist = clamp(specTMax, 0.0, 64.0);
            }
            else
            {
                fallbackRad = specResolveRtHit(specPayload, rayOrigin, specDir, surfRoughness, cluster);
                fallbackHitDist = doesPayloadContainHitInfo(specPayload) ? clamp(hitT, 0.0, 64.0) : 64.0;
                rtHitMoved = specPayloadHitMoved(specPayload);
                usedSingleRayRt = true;
            }
        }
        else
        {
            cachedLvRad = q2EvalRefitLightVolumeSpecular(
                surfPos, specDir, surfNormal, surfNormalGeom, toViewerDir, giDiffuse, surfRoughness, cluster);
            hasLvFallback = true;
            fallbackRad = cachedLvRad;
            fallbackHitDist = 4.0;
        }
    }

    const float3 specWeight = clamp(
        nl * evalBRDFSmithGGX(surfNormal, toViewerDir, specDir, effRough, specColor) * oneOverPdfSpec,
        (float3)0.0, (float3)2.0);
    const float3 envBrdf = q2EvalEnvBrdf(specColor, surfRoughness, ndotv);
    const float ssrSplitT = smoothstep(0.10, 0.35, surfRoughness);
    const float3 ssrContrib = lerp(boostChroma(ssrRad) * specWeight, ssrRad * envBrdf, ssrSplitT);
    const float3 fbContrib = usedSingleRayRt
        ? (boostChroma(fallbackRad) * specWeight)
        : (fallbackRad * envBrdf);
    float3 contrib = lerp(fbContrib, ssrContrib, ssrWeight);
    float specHitDist = lerp(fallbackHitDist, ssrHitDist, ssrWeight);
    const float metalBoost = lerp(1.0, 2.2, metalRough.x * saturate(getLuminance(albedo) * 2.5));
    if (globalUniform.antiFireflyEnabled != 0u)
    {
        const float screenSpecShoulder =
            lerp(4.0, 0.24, smoothstep(0.0, 0.25, surfRoughness)) * metalBoost;
        contrib = specSoftClampRadiance(contrib, screenSpecShoulder);
    }
    else if (isMovableDielectric || surfRoughness > 0.08)
    {
        const float roughShoulder = isMovableDielectric
            ? lerp(6.0, 0.40, smoothstep(0.0, 0.24, surfRoughness))
            : (lerp(12.0, 0.42, smoothstep(0.08, 0.30, surfRoughness)) * metalBoost);
        contrib = specSoftClampRadiance(contrib, roughShoulder);
    }
    const float3 rawDemod = demodulateSpecular(contrib, specColor);
    float3 tracedDemod = (globalUniform.antiFireflyEnabled != 0u || surfRoughness > 0.10)
        ? q2RegularizeDemodulatedSpecular(rawDemod, surfRoughness)
        : min(max(rawDemod, (float3)0.0), (float3)32768.0);
    if (globalUniform.antiFireflyEnabled != 0u)
    {
        tracedDemod = specSoftClampRadiance(tracedDemod, lerp(28.0, 9.0, smoothstep(0.08, 0.30, surfRoughness)));
    }
    else if ((isMovableDielectric || surfRoughness > 0.10) && surfRoughness > 0.10)
    {
        tracedDemod = specSoftClampRadiance(tracedDemod, lerp(40.0, 10.0, smoothstep(0.10, 0.30, surfRoughness)));
    }

    float3 demodSpec = tracedDemod;
    const float lvBlendFallback = smoothstep(0.13, Q2_SPEC_RT_ROUGHNESS_MAX, surfRoughness);
    const float lvBlendSsr = smoothstep(0.28, Q2_SPEC_SSR_ROUGHNESS_MAX, surfRoughness);
    const float lvBlend = lerp(lvBlendFallback, lvBlendSsr, ssrWeight);
    if (lvBlend > 1e-3)
    {
        float3 lvRad = cachedLvRad;
        if (!hasLvFallback)
        {
            const float3 evalR = specSafeDominantReflDir(surfNormal, surfNormalGeom, toViewerDir, surfRoughness);
            lvRad = q2EvalRefitLightVolumeSpecular(
                surfPos, evalR, surfNormal, surfNormalGeom, toViewerDir, giDiffuse, surfRoughness, cluster);
        }
        const float3 lvDemod = lvRad * q2EvalEnvBrdfDemod(specColor, surfRoughness, ndotv);
        demodSpec = lerp(tracedDemod, lvDemod, lvBlend);
        specHitDist = lerp(specHitDist, 4.0, lvBlend);
    }

    const float encodedHitDist = (rtHitMoved && ssrWeight < 0.5) ? -max(specHitDist, 0.05) : specHitDist;
    g_specOutRaw[specPix] = float4(all(isfinite(demodSpec)) ? max(demodSpec, (float3)0.0) : (float3)0.0, encodedHitDist);
}
