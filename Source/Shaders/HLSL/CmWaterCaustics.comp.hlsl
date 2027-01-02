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

#define MATERIAL_MAX_ALBEDO_LAYERS 1

#define DESC_SET_TLAS           0
#define DESC_SET_CAUSTICS       1
#define DESC_SET_GLOBAL_UNIFORM 2
#define DESC_SET_VERTEX_DATA    3
#define DESC_SET_TEXTURES       4
#define DESC_SET_LIGHT_SOURCES  5
#define DESC_SET_LIQUID_WAVES   6
#define DESC_SET_RAY_STATS      7

#include "ShaderCommonHLSLFunc.hlsli"
#include "BRDF.hlsli"
#include "Media.hlsli"
#include "TurbWarp.hlsli"
#include "Light.hlsli"
#include "RayCone.hlsli"
#include "WaterMaterial.hlsli"
#include "Q2LightGrid.hlsli"
#include "Q2ClusterLights.hlsli"
#include "LightVolumeGpu.hlsli"
#include "LiquidWaves.hlsli"
#include "WaterCaustics.hlsli"

[[vk::binding(BINDING_ACCELERATION_STRUCTURE_MAIN, DESC_SET_TLAS)]]
RaytracingAccelerationStructure topLevelAS;

[[vk::binding(0, DESC_SET_CAUSTICS)]] ConstantBuffer<WaterCausticsParams_BT> causticsParams;
[[vk::binding(1, DESC_SET_CAUSTICS)]] StructuredBuffer<ShWaterCausticsPool>  causticsPools;
[[vk::binding(2, DESC_SET_CAUSTICS)]] Texture2D<float4>                      g_causticsSurfacePosition;
[[vk::binding(3, DESC_SET_CAUSTICS)]] Texture2D<uint4>                       g_causticsNormal;
[[vk::binding(4, DESC_SET_CAUSTICS)]] Texture2D<uint4>                       g_causticsNormalGeometry;
[[vk::binding(5, DESC_SET_CAUSTICS)]] Texture2D<uint4>                       g_causticsIsSky;
[[vk::binding(6, DESC_SET_CAUSTICS), vk::image_format("rgba16f")]]
RWTexture2D<float4> g_outWaterCaustics;
[[vk::binding(7, DESC_SET_CAUSTICS), vk::image_format("r8ui")]]
RWTexture2D<uint> g_outCausticsTileMask;
[[vk::binding(8, DESC_SET_CAUSTICS)]]
StructuredBuffer<uint> g_causticsActiveTiles;
[[vk::binding(9, DESC_SET_CAUSTICS)]] Texture2D<float4> g_causticsThroughput;
[[vk::binding(10, DESC_SET_CAUSTICS)]] Texture2D<uint> g_causticsTileMaskPrev;
[[vk::binding(11, DESC_SET_CAUSTICS)]] RWStructuredBuffer<uint> g_causticsUpsampleTiles;
[[vk::binding(12, DESC_SET_CAUSTICS)]] RWStructuredBuffer<uint> g_causticsUpsampleArgs;
[[vk::binding(13, DESC_SET_CAUSTICS)]] RWStructuredBuffer<uint> g_causticsUpsampleSeen;

static RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> g_causticsRayQuery;
static bool g_causticsIsUnderwaterRefr;

#define WATER_RAY_STATS_CATEGORY 9u
struct WaterCausticsRayStats
{
    uint counts[RAY_STATS_CATEGORY_COUNT];
    uint chunkVisPad[32 - RAY_STATS_CATEGORY_COUNT];
    uint chunkVisMask[CHUNK_VIS_MASK_WORDS];
};
[[vk::binding(0, DESC_SET_RAY_STATS)]] RWStructuredBuffer<WaterCausticsRayStats> g_waterRayStats;
static uint g_causticsRayCount;

void causticsFlushRayStats()
{
    if ((globalUniform.debugShowFlags & DEBUG_SHOW_FLAG_RAY_STATS) != 0u)
    {
        const uint total = WaveActiveSum(g_causticsRayCount);
        if (WaveIsFirstLane() && total > 0u)
        {
            InterlockedAdd(g_waterRayStats[0].counts[WATER_RAY_STATS_CATEGORY], total);
        }
    }
}

groupshared uint s_tileNonZero;
groupshared uint s_tilePrevNonZero;
groupshared uint s_tilePoolMaskLo;
groupshared uint s_tilePoolMaskHi;
groupshared uint s_tileHasUnder;
groupshared uint s_tileLightCount;
groupshared uint s_tileLights[48];
groupshared float s_tileMinZw;
groupshared float s_tileMaxZw;
groupshared float2 s_tilePoolMinXY;
groupshared float2 s_tilePoolMaxXY;
groupshared float s_tileMaxSideDist;
groupshared uint s_tileActiveCount;
groupshared uint s_tileCommonPoolMaskLo;
groupshared uint s_tileBlockedPoolsMask;
groupshared uint s_tileCanCoopCull;
groupshared uint s_tileMinPosU[3];
groupshared uint s_tileMaxPosU[3];
groupshared uint s_tileMinNormU[3];
groupshared uint s_tileMaxNormU[3];
groupshared uint s_tileMinFieldHx;
groupshared uint s_tileMaxFieldHx;
groupshared uint s_tileMinHy;
groupshared uint s_tileMaxHy;

void causticsEnqueueUpsampleTilesForHalfTile(const uint tileX,
                                             const uint tileY,
                                             const uint halfSep,
                                             const uint fullW,
                                             const uint fullH,
                                             const uint halfH,
                                             const uint frameTag)
{
    if (fullW == 0u || fullH == 0u || halfSep == 0u)
    {
        return;
    }

    const uint tileStartHx = tileX * 8u;
    const uint tileEndHx = min(tileStartHx + 7u, max(halfSep * 2u, 1u) - 1u);
    const int tapStep = clamp(int(round(float(halfH) / 300.0)), 1, 3);
    const uint haloX = uint(tapStep) * 4u + 4u;
    const uint haloY = uint(tapStep) * 2u + 2u;

    const uint fullTilesX = (fullW + 7u) >> 3u;
    const uint fullTilesY = (fullH + 7u) >> 3u;

    const uint py0 = tileY * 16u;
    const uint py1 = min(py0 + 15u, fullH - 1u);
    const uint minPy = (py0 > haloY) ? (py0 - haloY) : 0u;
    const uint maxPy = min(py1 + haloY, fullH - 1u);
    const uint fy0 = minPy >> 3u;
    const uint fy1 = min(maxPy >> 3u, fullTilesY - 1u);

    for (uint pass = 0u; pass < 2u; pass++)
    {
        const uint fieldStart = (pass == 0u) ? 0u : halfSep;
        const uint fieldEnd = (pass == 0u) ? halfSep : (halfSep * 2u);
        const uint ov0 = max(tileStartHx, fieldStart);
        const uint ov1 = min(tileEndHx, fieldEnd - 1u);
        if (ov0 > ov1)
        {
            continue;
        }
        const uint fhx0 = ov0 - fieldStart;
        const uint fhx1 = ov1 - fieldStart;
        const uint px0 = fhx0 * 4u;
        const uint px1 = min(fhx1 * 4u + 3u, fullW - 1u);
        const uint minPx = (px0 > haloX) ? (px0 - haloX) : 0u;
        const uint maxPx = min(px1 + haloX, fullW - 1u);
        const uint fx0 = minPx >> 3u;
        const uint fx1 = min(maxPx >> 3u, fullTilesX - 1u);

        for (uint fy = fy0; fy <= fy1; fy++)
        {
            for (uint fx = fx0; fx <= fx1; fx++)
            {
                const uint idx = fy * fullTilesX + fx;
                uint prevTag = 0u;
                InterlockedExchange(g_causticsUpsampleSeen[idx], frameTag, prevTag);
                if (prevTag != frameTag)
                {
                    uint dst = 0u;
                    InterlockedAdd(g_causticsUpsampleArgs[0], 1u, dst);
                    g_causticsUpsampleTiles[dst] = (fx & 0xFFFFu) | ((fy & 0xFFFFu) << 16u);
                }
            }
        }
    }
}

bool causticsTryAnalyticWaterPlaneHit(const ShWaterCausticsPool pool,
                                      const float3 surfPos,
                                      const float3 wPlane,
                                      const bool isReflected,
                                      out float3 outHitPos,
                                      out bool outIsAcid,
                                      out uint outWaterCluster,
                                      out ShWaterParams outWp)
{
    outHitPos = wPlane;
    outIsAcid = ((uint)round(pool.planeAndMeta.y) == WATER_CAUSTICS_MEDIUM_ACID);
    outWaterCluster = 0u;
    outWp.valid = false;
    outWp.mode = WATER_MODE_AUTO;
    outWp.useCustomColor = false;
    outWp.color = globalUniform.waterColorAndDensity.rgb;
    outWp.transparency = 1.0;
    outWp.ior = getIndexOfRefraction(outIsAcid ? MEDIA_TYPE_ACID : MEDIA_TYPE_WATER);
    outWp.thickness = 0.0;
    outWp.reflection = 1.0;
    outWp.waveSpeed = 1.0;
    outWp.waveStrength = 1.0;
    outWp.waveScale = 1.0;
    outWp.flowStretch = 3.0;
    outWp.textureBlend = 0.0;
    outWp.scrollSpeed = (float2)0.0;
    outWp.foamIntensity = 0.0;
    outWp.foamWidth = 0.45;
    outWp.foamScale = 1.0;
    outWp.foamColor = float3(0.92, 0.96, 1.0);

    if (isReflected || !g_causticsIsUnderwaterRefr)
    {
        return false;
    }

    const float3 worldUp = causticsParams.worldUpAndTime.xyz;
    const float3 axisX = causticsParams.axisXAndIntensity.xyz;
    const float3 axisY = causticsParams.axisYAndReflected.xyz;
    const float pZ = dot(surfPos, worldUp);
    if (pZ >= pool.planeAndMeta.x)
    {
        return false;
    }
    const float2 pXY = float2(dot(surfPos, axisX), dot(surfPos, axisY));
    const float2 wXY = float2(dot(wPlane, axisX), dot(wPlane, axisY));
    return all(pXY >= pool.minMaxXY.xy) && all(pXY <= pool.minMaxXY.zw) &&
           all(wXY >= pool.minMaxXY.xy) && all(wXY <= pool.minMaxXY.zw);
}

uint causticsFloatToSortableUint(const float f)
{
    const uint u = asuint(f);
    return ((u & 0x80000000u) != 0u) ? (~u) : (u | 0x80000000u);
}

float causticsSortableUintToFloat(const uint u)
{
    return asfloat(((u & 0x80000000u) != 0u) ? (u & 0x7FFFFFFFu) : (~u));
}

bool causticsProbePoolOpaqueBlocked(const float3 originP,
                                    const float3 normalGeom,
                                    const float3 worldUp,
                                    const float3 axisX,
                                    const float3 axisY,
                                    const ShWaterCausticsPool pool,
                                    const float2 pXY,
                                    const float poolMargin,
                                    const float maxSideDist,
                                    const float unitScale,
                                    const uint probeIdx)
{
    const float minX = pool.minMaxXY.x - poolMargin;
    const float maxX = pool.minMaxXY.z + poolMargin;
    const float minY = pool.minMaxXY.y - poolMargin;
    const float maxY = pool.minMaxXY.w + poolMargin;
    const float midX = 0.5 * (minX + maxX);
    const float midY = 0.5 * (minY + maxY);
    const float2 nearXY = clamp(pXY, float2(minX, minY), float2(maxX, maxY));

    float2 targetXY = nearXY;
    if (probeIdx == 0u)      { targetXY = float2(minX, minY); }
    else if (probeIdx == 1u) { targetXY = float2(maxX, minY); }
    else if (probeIdx == 2u) { targetXY = float2(minX, maxY); }
    else if (probeIdx == 3u) { targetXY = float2(maxX, maxY); }
    else if (probeIdx == 4u) { targetXY = float2(midX, minY); }
    else if (probeIdx == 5u) { targetXY = float2(midX, maxY); }
    else if (probeIdx == 6u) { targetXY = float2(minX, midY); }

    float3 targetW = axisX * targetXY.x + axisY * targetXY.y + worldUp * pool.planeAndMeta.x;
    float3 delta = targetW - originP;
    float dist = length(delta);
    if (!(dist > 0.08 * unitScale))
    {
        return false;
    }

    float3 dir = delta / dist;
    float traceClamp = maxSideDist * 1.25;
    if (dot(normalGeom, dir) <= -0.35)
    {
        targetW = axisX * nearXY.x + axisY * nearXY.y + worldUp * pool.planeAndMeta.x;
        delta = targetW - originP;
        dist = length(delta);
        if (!(dist > 0.08 * unitScale))
        {
            return false;
        }
        dir = delta / dist;
        traceClamp = maxSideDist;
    }

    if (dot(normalGeom, dir) <= 0.02)
    {
        return false;
    }

    RayDesc ray;
    ray.Origin = originP;
    ray.Direction = dir;
    ray.TMin = 0.02 * unitScale;
    ray.TMax = max(0.025 * unitScale, min(dist, traceClamp) - 0.04 * unitScale);
    const uint cullMask = globalUniform.rayCullMaskWorld_Shadow & ~uint(INSTANCE_MASK_GLASS | INSTANCE_MASK_REFRACT);
    g_causticsRayQuery.TraceRayInline(
        topLevelAS, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH, cullMask, ray);
    g_causticsRayCount++;
    g_causticsRayQuery.Proceed();
    return g_causticsRayQuery.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
}

bool causticsIsPoolOccluded(const uint occKeys[4], const uint occCounts[4], const uint poolSideKey)
{
    [unroll]
    for (uint os = 0u; os < 4u; os++)
    {
        if (occKeys[os] == poolSideKey)
        {
            return occCounts[os] >= 1u;
        }
    }
    return false;
}

void causticsRecordOpaqueMiss(inout uint occKeys[4], inout uint occCounts[4], const uint poolSideKey)
{
    uint freeSlot = 4u;
    [unroll]
    for (uint os = 0u; os < 4u; os++)
    {
        if (occKeys[os] == poolSideKey)
        {
            occCounts[os]++;
            return;
        }
        if (freeSlot == 4u && occKeys[os] == 0xFFFFFFFFu)
        {
            freeSlot = os;
        }
    }
    if (freeSlot < 4u)
    {
        occKeys[freeSlot] = poolSideKey;
        occCounts[freeSlot] = 1u;
    }
}

struct CausticsPreCandList
{
    uint  count;
    uint  packedKeys[WATER_CAUSTICS_PRE_CAND_COUNT];
    float scores[WATER_CAUSTICS_PRE_CAND_COUNT];
};

struct CausticsPoolHitInput
{
    uint2         halfPix;
    float3        surfPos;
    float3        normalGeom;
    float3        normalShading;
    float3        opticalWaterPos;
    float3        shadowWaterBasePos;
    float3        lightTarget;
    bool          traceLightShadow;
    float         lightRadius;
    float3        toLight;
    float3        lightColor;
    float         lightDw;
    float         distPW;
    float         distWL;
    float         lightSinAngle;
    bool          isReflected;
    bool          isSun;
    bool          isAcid;
    ShWaterParams wp;
    float         waterVis;
    float         powerWeight;
    float         maxDist;
    float         unitScale;
};

float causticsSmoothStep01(const float x)
{
    const float t = saturate(x);
    return t * t * (3.0 - 2.0 * t);
}

float causticsEvalWaveConeCosine(const float3 normalGeom,
                                 const float3 normalShading,
                                 const float3 dirPW,
                                 const bool isReflected)
{
    const float muG = dot(normalGeom, dirPW);
    const float muS = dot(normalShading, dirPW);
    if (!isReflected)
    {
        if (muG <= 0.005 || muS <= 0.005)
        {
            return 0.0;
        }
        return saturate(muS) * causticsSmoothStep01(muG / 0.18);
    }

    if (muG <= -0.35 || muS <= -0.35)
    {
        return 0.0;
    }

    const float wrapG = causticsSmoothStep01((muG + 0.35) / 0.95);
    const float wrapS = causticsSmoothStep01((muS + 0.35) / 0.95);
    return sqrt(wrapG * wrapS) * lerp(0.35, 1.0, wrapG);
}

float3 causticsResolveVisTarget(const float3 wPlane,
                                const float3 originP,
                                const float3 normalGeom,
                                const float3 worldUp,
                                const float unitScale,
                                const bool isReflected)
{
    if (!isReflected)
    {
        return wPlane;
    }

    const float rawDist = length(wPlane - originP);
    const float alongN = dot(normalGeom, wPlane - originP);
    if (alongN >= 0.14 * rawDist)
    {
        return wPlane;
    }

    const float3 nHorizVec = normalGeom - worldUp * dot(normalGeom, worldUp);
    const float nHorizLen = length(nHorizVec);
    const float3 pushDir = (nHorizLen > 0.05) ? (nHorizVec / nHorizLen) : normalGeom;
    const float denomPush = dot(normalGeom, pushDir);
    if (denomPush <= 0.05)
    {
        return wPlane;
    }

    const float needed = (0.14 * rawDist - alongN) / denomPush;
    return wPlane + pushDir * min(needed, 1.35 * unitScale);
}

bool causticsCutoutBlocks(const ShTriangle tr, const float2 texCoord)
{
    if (tr.materials[0][MATERIAL_ALBEDO_ALPHA_INDEX] == MATERIAL_NO_TEXTURE)
    {
        return true;
    }
    const float4 color =
        getTextureSampleLod(tr.materials[0][MATERIAL_ALBEDO_ALPHA_INDEX], texCoord, 0.0) *
        tr.materialColors[0];
    if ((tr.geometryInstanceFlags & GEOM_INST_FLAG_ALPHA_TRANSMISSION) != 0u)
    {
        return color.a >= 0.5;
    }
    return ((color.r + color.g + color.b) / 3.0 * color.a + color.a) >= 0.5;
}

float causticsTraceToWater(const float3 origin,
                           const float3 dir,
                           const float expectedDist,
                           const float maxDist,
                           const float unitScale,
                           out float3 outHitPos,
                           out bool outIsAcid,
                           out uint outWaterCluster,
                           out ShWaterParams outWp,
                           out bool outHitOpaqueEarly)
{
    outHitPos = (float3)0.0;
    outIsAcid = false;
    outWaterCluster = 0u;
    outHitOpaqueEarly = false;
    outWp = (ShWaterParams)0;
    outWp.color = globalUniform.waterColorAndDensity.rgb;
    outWp.transparency = 1.0;
    outWp.ior = getIndexOfRefraction(MEDIA_TYPE_WATER);
    outWp.reflection = 1.0;
    outWp.waveSpeed = 1.0;
    outWp.waveStrength = 1.0;
    outWp.waveScale = 1.0;
    outWp.flowStretch = 3.0;
    outWp.foamWidth = 0.45;
    outWp.foamScale = 1.0;
    outWp.foamColor = float3(0.92, 0.96, 1.0);

    const float tMin = 2.5e-5 * unitScale;
    const float tMax = min(expectedDist + 0.65 * unitScale, maxDist + 0.65 * unitScale);
    if (tMax <= tMin)
    {
        return 0.0;
    }

    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = dir;
    ray.TMin = tMin;
    ray.TMax = tMax;

    const uint cullMask =
        (globalUniform.rayCullMaskWorld_Shadow & ~(uint)INSTANCE_MASK_GLASS) | INSTANCE_MASK_REFRACT;

    g_causticsRayQuery.TraceRayInline(topLevelAS, RAY_FLAG_NONE, cullMask, ray);
    g_causticsRayCount++;
    g_causticsRayQuery.Proceed();

    if (g_causticsRayQuery.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
    {
        return 0.0;
    }

    const uint commFlags = getGeometryInstanceFlagsOnly(
        (int)g_causticsRayQuery.CommittedInstanceIndex(),
        (int)g_causticsRayQuery.CommittedInstanceID(),
        (int)g_causticsRayQuery.CommittedGeometryIndex());
    const bool isWater = (commFlags & GEOM_INST_FLAG_MEDIA_TYPE_WATER) != 0u;
    const bool isAcid = (commFlags & GEOM_INST_FLAG_MEDIA_TYPE_ACID) != 0u;
    const float hitDist = g_causticsRayQuery.CommittedRayT();
    if (!isWater && !isAcid)
    {
        if (hitDist < expectedDist * 0.70)
        {
            outHitOpaqueEarly = true;
        }
        return 0.0;
    }

    const float tol = max(0.85 * unitScale, expectedDist * 0.35);
    const float err = abs(hitDist - expectedDist);
    if (err > tol * 1.15)
    {
        return 0.0;
    }

    const ShTriangle committed = getTriangle(
        (int)g_causticsRayQuery.CommittedInstanceIndex(),
        (int)g_causticsRayQuery.CommittedInstanceID(),
        (int)g_causticsRayQuery.CommittedGeometryIndex(),
        (int)g_causticsRayQuery.CommittedPrimitiveIndex());
    outHitPos = origin + dir * hitDist;
    outIsAcid = isAcid;
    outWaterCluster = committed.cluster;
    outWp = unpackWaterParams(committed);
    return 1.0 - causticsSmoothStep01((err - tol * 0.70) / max(tol * 0.45, 1e-4));
}

bool causticsTraceLightVisible(const float3 waterHitPos,
                               const float3 worldUp,
                               const float3 targetPos,
                               const bool isSun,
                               const float lightRadius,
                               const float unitScale)
{
    const float3 origin = waterHitPos + worldUp * (0.04 * unitScale);
    const float3 delta = targetPos - origin;
    const float dist = length(delta);
    if (dist <= 1e-4)
    {
        return true;
    }

    float tMax;
    if (isSun)
    {
        tMax = max(globalUniform.rayLength, 1.0);
    }
    else
    {
        const float margin = max(lightRadius + 0.08 * unitScale, 0.14 * unitScale);
        if (dist <= margin)
        {
            return true;
        }
        tMax = dist - margin;
    }

    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = delta / dist;
    ray.TMin = 2.5e-5 * unitScale;
    ray.TMax = tMax;

    const uint cullMask = globalUniform.rayCullMaskWorld_Shadow & ~(uint)INSTANCE_MASK_GLASS;
    g_causticsRayQuery.TraceRayInline(
        topLevelAS, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH, cullMask, ray);
    g_causticsRayCount++;
    g_causticsRayQuery.Proceed();

    return g_causticsRayQuery.CommittedStatus() != COMMITTED_TRIANGLE_HIT;
}

float causticsEvalLightVisibility(const CausticsPoolHitInput hit,
                                  const float3 worldUp,
                                  const float3 lwAx,
                                  const float3 lwAy,
                                  const float2 landedXY,
                                  const float filterEps,
                                  const uint tapCount)
{
    const float2 hitXY = float2(dot(hit.shadowWaterBasePos, lwAx), dot(hit.shadowWaterBasePos, lwAy));
    float2 shift = landedXY - hitXY;
    const float shiftLen = length(shift);
    const float maxShadowShift = min(0.24 * hit.unitScale, max(filterEps * 1.25, 0.06 * hit.unitScale));
    if (shiftLen > maxShadowShift)
    {
        shift *= (maxShadowShift / shiftLen);
    }
    const float3 shiftedBase = hit.shadowWaterBasePos + lwAx * shift.x + lwAy * shift.y;

    const float3 upRef = (abs(dot(hit.toLight, worldUp)) < 0.92) ? worldUp : lwAx;
    const float3 tX = safeNormalize(cross(upRef, hit.toLight));
    const float3 tY = cross(hit.toLight, tX);

    const float waterSpread = clamp(
        0.14 * hit.distPW + 0.05 * min(hit.distWL, 5.0 * hit.unitScale),
        0.10 * hit.unitScale, 0.58 * hit.unitScale);
    const float targetSpread = hit.isSun
        ? 0.0
        : clamp(max(hit.lightRadius, 0.11 * hit.unitScale) + 0.03 * min(hit.distWL, 6.0 * hit.unitScale),
                0.11 * hit.unitScale, 0.36 * hit.unitScale);

    const float ign = frac(52.9829189 * frac(0.06711056 * float(hit.halfPix.x) +
                                              0.00583715 * float(hit.halfPix.y)));
    const float phi = 6.2831853 * ign;

    const uint count = (tapCount <= 1u) ? 1u : 2u;
    const float invCount = (count == 1u) ? 1.0 : 0.5;
    float visSum = 0.0;
    [loop]
    for (uint k = 0u; k < count; k++)
    {
        const float radius = (count == 1u) ? 0.65 : ((k == 0u) ? 0.55 : 0.90);
        const float angle = phi + float(k) * 3.14159265;
        const float2 disk = float2(cos(angle), sin(angle)) * radius;
        const float3 tapWater = shiftedBase + (lwAx * disk.x + lwAy * disk.y) * waterSpread;
        const float3 tapTarget = hit.isSun
            ? (tapWater + hit.toLight * max(globalUniform.rayLength, 100.0))
            : (hit.lightTarget + (tX * disk.x + tY * disk.y) * targetSpread);
        if (causticsTraceLightVisible(tapWater, worldUp, tapTarget, hit.isSun, hit.lightRadius, hit.unitScale))
        {
            visSum += invCount;
        }
    }
    return visSum;
}

void causticsAccumulatePoolHit(const CausticsPoolHitInput hit,
                               inout float3 accumAdd,
                               inout float accumUnderMod)
{
    const float3 worldUp = causticsParams.worldUpAndTime.xyz;
    const float3 lwAx = causticsParams.axisXAndIntensity.xyz;
    const float3 lwAy = causticsParams.axisYAndReflected.xyz;
    const float intensity = causticsParams.axisXAndIntensity.w;
    const float reflectedIntensity = causticsParams.axisYAndReflected.w;
    const float scaleMul = causticsParams.tuning.x;
    const float dispersion = causticsParams.tuning.y;

    const float3 dirPW = safeNormalize(hit.opticalWaterPos - hit.surfPos);
    const float coneCos = causticsEvalWaveConeCosine(hit.normalGeom, hit.normalShading, dirPW, hit.isReflected);
    if (coneCos <= 1e-4)
    {
        return;
    }

    const float uPW = saturate(hit.distPW / max(hit.maxDist, 1e-3));
    const float winPW = saturate(1.0 - uPW * uPW);
    const float distFade = winPW * winPW;
    const float nearFade = smoothstep(0.015 * hit.unitScale, 0.14 * hit.unitScale, hit.distPW);
    const float geomWeight = distFade * nearFade * saturate(hit.waterVis) * hit.powerWeight;
    if (geomWeight <= 1e-6)
    {
        return;
    }

    const float ior = hit.wp.valid
        ? max(hit.wp.ior, 1.02)
        : max(getIndexOfRefraction(hit.isAcid ? MEDIA_TYPE_ACID : MEDIA_TYPE_WATER), 1.02);

    const float halfGridH = float(max(causticsParams.halfAndSepSize.y, 120u));
    const CausticsOpticalResult opt = causticsSolveOpticalJacobian(
        hit.surfPos, hit.normalGeom, hit.opticalWaterPos, worldUp, lwAx, lwAy, hit.toLight,
        hit.distPW, hit.distWL, hit.lightSinAngle, ior, hit.isReflected, hit.isSun, hit.isAcid,
        hit.wp, scaleMul, dispersion, halfGridH, hit.unitScale);

    float visFactor = 1.0;
    if (hit.traceLightShadow)
    {
        visFactor = causticsEvalLightVisibility(hit, worldUp, lwAx, lwAy, opt.landedXY, opt.filterEps, 1u);
        if (visFactor <= 1e-4)
        {
            return;
        }
    }

    const float3 waterTint = causticsComputeWaterTint(
        hit.isAcid, hit.isReflected, hit.distPW,
        hit.wp.valid && hit.wp.useCustomColor, hit.wp.color);
    const float cosInc = saturate(dot(hit.toLight, worldUp));
    const float3 baseIrr = max(hit.lightColor, (float3)0.0) * (hit.lightDw * (1.0 / M_PI));

    if (hit.isReflected)
    {
        const float fresnel = causticsWaterFresnel(cosInc, !hit.isSun);
        const float3 ex = max(opt.focusRGB - (float3)0.62, (float3)0.0);
        const float3 crestFocus = ((ex * ex) / ((float3)0.26 + ex)) * (1.95 * opt.waterlineRamp);
        const float reflBoost = (hit.isSun ? 2.25 : 3.20) * (1.0 + 0.35 * opt.dynCrest);
        const float reflScale =
            reflBoost * fresnel * reflectedIntensity * intensity * coneCos * geomWeight * visFactor;
        accumAdd += baseIrr * crestFocus * waterTint * reflScale;
    }
    else
    {
        const float transFresnel = 1.0 - causticsWaterFresnel(cosInc, false);
        const float transWeight = transFresnel * max(cosInc, 0.20) * coneCos * geomWeight * visFactor;
        const float3 transIrr = baseIrr * transWeight;
        const float irrLum = getLuminance(transIrr);
        const float modStrength = (hit.isAcid ? 0.18 : 0.42) *
                                  saturate(irrLum / (irrLum + 0.08)) * saturate(intensity);
        accumUnderMod += clamp((opt.focusMean - 1.0) * modStrength, -0.28, 0.62);

        const float crestBoost = 1.0 + 0.50 * opt.dynCrest;
        const float3 crestRGB = max(opt.focusRGB - (float3)0.82, (float3)0.0) * ((hit.isAcid ? 0.52 : 0.30) * crestBoost);
        const float3 dispDelta = (opt.focusRGB - (float3)opt.focusMean) * 0.55;
        accumAdd += max(transIrr * waterTint * (crestRGB + dispDelta) * intensity, (float3)0.0);
    }
}

void causticsEvalPoolSun(const uint poolIdx,
                         const ShWaterCausticsPool pool,
                         const bool isReflected,
                         const uint2 halfPix,
                         const float3 surfPos,
                         const float3 normalGeom,
                         const float3 normalShading,
                         const float3 toSun,
                         const float3 sunColor,
                         const float maxDist,
                         const float unitScale,
                         inout uint occKeys[4],
                         inout uint occCounts[4],
                         inout float3 accumAdd,
                         inout float accumUnderMod)
{
    const float3 worldUp = causticsParams.worldUpAndTime.xyz;
    const float pZ = dot(surfPos, worldUp);
    const float zW = pool.planeAndMeta.x;
    const bool isAcid = (uint)round(pool.planeAndMeta.y) == WATER_CAUSTICS_MEDIUM_ACID;
    const float ior = max(getIndexOfRefraction(isAcid ? MEDIA_TYPE_ACID : MEDIA_TYPE_WATER), 1.02);

    float3 dirPW;
    if (isReflected)
    {
        const float3 reflUp = reflect(-toSun, worldUp);
        dirPW = -reflUp;
        if (dot(dirPW, worldUp) >= -0.05)
        {
            return;
        }
    }
    else
    {
        const float3 refrDown = refract(-toSun, worldUp, 1.0 / ior);
        dirPW = -refrDown;
        if (dot(dirPW, worldUp) <= 0.05)
        {
            return;
        }
    }

    const float denom = dot(dirPW, worldUp);
    const float distPlane = (zW - pZ) / denom;
    if (distPlane <= 0.02 * unitScale || distPlane > maxDist)
    {
        return;
    }
    if (causticsEvalWaveConeCosine(normalGeom, normalShading, dirPW, isReflected) <= 1e-4)
    {
        return;
    }

    const float3 wPlane = surfPos + dirPW * distPlane;
    const float3 originP = surfPos + normalGeom * (0.015 * unitScale);
    const float3 visTarget = causticsResolveVisTarget(wPlane, originP, normalGeom, worldUp, unitScale, isReflected);
    const float3 rayVec = visTarget - originP;
    const float expectedDist = length(rayVec);
    if (expectedDist <= 0.02 * unitScale)
    {
        return;
    }

    float3 waterHitPos;
    bool hitAcid;
    uint waterCluster;
    ShWaterParams wp;
    bool hitOpaqueEarly = false;
    float waterVis = 1.0;
    if (!causticsTryAnalyticWaterPlaneHit(
            pool, surfPos, wPlane, isReflected, waterHitPos, hitAcid, waterCluster, wp))
    {
        waterVis = causticsTraceToWater(
            originP, rayVec / expectedDist, expectedDist, maxDist,
            unitScale, waterHitPos, hitAcid, waterCluster, wp, hitOpaqueEarly);
    }
    if (waterVis <= 1e-4)
    {
        if (hitOpaqueEarly)
        {
            causticsRecordOpaqueMiss(occKeys, occCounts, (poolIdx << 1u) | (isReflected ? 1u : 0u));
        }
        return;
    }

    if (waterCluster > 0u && !q2ClusterSeesSky(waterCluster))
    {
        return;
    }

    const float3 opticalWaterPos = isReflected
        ? (wPlane + worldUp * dot(waterHitPos - wPlane, worldUp))
        : waterHitPos;

    CausticsPoolHitInput hit;
    hit.halfPix = halfPix;
    hit.surfPos = surfPos;
    hit.normalGeom = normalGeom;
    hit.normalShading = normalShading;
    hit.opticalWaterPos = opticalWaterPos;
    hit.shadowWaterBasePos = waterHitPos;
    hit.lightTarget = (float3)0.0;
    hit.traceLightShadow = true;
    hit.lightRadius = 0.0;
    hit.toLight = toSun;
    hit.lightColor = sunColor;
    hit.lightDw = 1.0;
    hit.distPW = length(opticalWaterPos - surfPos);
    hit.distWL = maxDist;
    hit.lightSinAngle = 0.010;
    hit.isReflected = isReflected;
    hit.isSun = true;
    hit.isAcid = hitAcid;
    hit.wp = wp;
    hit.waterVis = waterVis;
    hit.powerWeight = 1.0;
    hit.maxDist = maxDist;
    hit.unitScale = unitScale;
    causticsAccumulatePoolHit(hit, accumAdd, accumUnderMod);
}

bool causticsEvalLocalLightGeom(const uint lightIndex,
                                const ShWaterCausticsPool pool,
                                const bool isReflected,
                                const float3 surfPos,
                                const float2 pXY,
                                const float pZ,
                                const float3 normalGeom,
                                const float3 normalShading,
                                const float maxDist,
                                const float unitScale,
                                out float3 outWPlane,
                                out float outDistPW,
                                out float outDistWL,
                                out CausticsLocalLightInfo outLightInfo,
                                out float outEnvelopeWeight,
                                out float outCandScore)
{
    outWPlane = (float3)0.0;
    outDistPW = 0.0;
    outDistWL = 0.0;
    outLightInfo = (CausticsLocalLightInfo)0;
    outEnvelopeWeight = 0.0;
    outCandScore = 0.0;

    const float3 worldUp = causticsParams.worldUpAndTime.xyz;
    const float3 axisX = causticsParams.axisXAndIntensity.xyz;
    const float3 axisY = causticsParams.axisYAndReflected.xyz;
    const float zW = pool.planeAndMeta.x;
    const ShLightEncoded encoded = lightSources[lightIndex];

    float3 lCenter;
    float lRadius;
    if (!extractCausticsLightCenterAndRadius(encoded, lCenter, lRadius))
    {
        return false;
    }

    const float lZ = dot(lCenter, worldUp);
    if (lZ <= zW + 0.03 * unitScale)
    {
        return false;
    }

    const float2 lXY = float2(dot(lCenter, axisX), dot(lCenter, axisY));
    const float dL = lZ - zW;
    const float dP = abs(pZ - zW);
    const bool isAcid = (uint)round(pool.planeAndMeta.y) == WATER_CAUSTICS_MEDIUM_ACID;
    const float ior = max(getIndexOfRefraction(isAcid ? MEDIA_TYPE_ACID : MEDIA_TYPE_WATER), 1.02);

    float2 wXY;
    if (isReflected)
    {
        const float t = dP / max(dP + dL, 1e-4);
        wXY = lerp(pXY, lXY, t);
    }
    else
    {
        const float t0 = dP / max(dP + ior * dL, 1e-4);
        const float2 w0 = lerp(pXY, lXY, t0);
        const float rP = sqrt(dot(w0 - pXY, w0 - pXY) + dP * dP);
        const float rL = sqrt(dot(lXY - w0, lXY - w0) + dL * dL);
        const float t1 = rP / max(rP + ior * rL, 1e-4);
        wXY = lerp(pXY, lXY, t1);
    }

    const float2 poolPad = max(max(pool.minMaxXY.xy - wXY, wXY - pool.minMaxXY.zw), (float2)0.0);
    const float poolEdgeDist = length(poolPad);
    const float poolMargin = 1.65 * unitScale;
    if (poolEdgeDist >= poolMargin)
    {
        return false;
    }
    const float poolBoundsFade = causticsSmoothCube01(1.0 - poolEdgeDist / poolMargin);

    const float3 wPlane = axisX * wXY.x + axisY * wXY.y + worldUp * zW;
    const float3 diffPW = wPlane - surfPos;
    const float distPW = length(diffPW);
    if (distPW <= 0.02 * unitScale || distPW >= maxDist)
    {
        return false;
    }
    const float3 dirPW = diffPW / distPW;
    const float coneCos = causticsEvalWaveConeCosine(normalGeom, normalShading, dirPW, isReflected);
    if (coneCos <= 1e-4)
    {
        return false;
    }

    const float distWL = length(lCenter - wPlane);
    const float distTotal = distPW + distWL;
    const CausticsLocalLightInfo lInfo = extractCausticsLocalLight(encoded, wPlane, surfPos, distTotal);
    if (!lInfo.valid)
    {
        return false;
    }

    const float rawIrr = getLuminance(lInfo.color) * lInfo.dw;
    const float powerEnv = causticsEvalLocalPowerEnvelope(rawIrr);
    if (powerEnv <= 1e-6)
    {
        return false;
    }

    const float uPW = saturate(distPW / max(maxDist, 1e-3));
    const float effDistWL = max(distWL, 0.12 * unitScale);
    const float winPW = saturate(1.0 - uPW * uPW);
    const float distEnv = winPW * winPW;
    const float candScore = rawIrr * powerEnv * poolBoundsFade * coneCos * distEnv;
    if (candScore <= 1e-8)
    {
        return false;
    }

    outWPlane = wPlane;
    outDistPW = distPW;
    outDistWL = effDistWL;
    outLightInfo = lInfo;
    outEnvelopeWeight = powerEnv * poolBoundsFade;
    outCandScore = candScore;
    return true;
}

void causticsConsiderLocalLight(const uint lightIndex,
                                const uint poolIdx,
                                const ShWaterCausticsPool pool,
                                const bool isReflected,
                                const float3 surfPos,
                                const float2 pXY,
                                const float pZ,
                                const float3 normalGeom,
                                const float3 normalShading,
                                const float maxDist,
                                const float unitScale,
                                inout CausticsPreCandList preList)
{
    float3 wPlane;
    float distPW;
    float distWL;
    CausticsLocalLightInfo lInfo;
    float envelopeWeight;
    float candScore;
    if (!causticsEvalLocalLightGeom(
            lightIndex, pool, isReflected,
            surfPos, pXY, pZ, normalGeom, normalShading, maxDist, unitScale,
            wPlane, distPW, distWL, lInfo, envelopeWeight, candScore))
    {
        return;
    }

    const uint key = (lightIndex & 0xFFFFu) | ((poolIdx & 0xFFu) << 16u) | (isReflected ? (1u << 24u) : 0u);
    const uint lightTag = key & 0x0100FFFFu;
    const uint curCount = min(preList.count, WATER_CAUSTICS_PRE_CAND_COUNT);

    uint dstSlot = curCount;
    for (uint s = 0u; s < curCount; s++)
    {
        if ((preList.packedKeys[s] & 0x0100FFFFu) == lightTag)
        {
            if (candScore <= preList.scores[s])
            {
                return;
            }
            dstSlot = s;
            break;
        }
    }

    if (dstSlot == curCount)
    {
        if (dstSlot >= WATER_CAUSTICS_PRE_CAND_COUNT)
        {
            if (candScore <= preList.scores[WATER_CAUSTICS_PRE_CAND_COUNT - 1u])
            {
                return;
            }
            dstSlot = WATER_CAUSTICS_PRE_CAND_COUNT - 1u;
        }
        else
        {
            preList.count = dstSlot + 1u;
        }
    }

    preList.packedKeys[dstSlot] = key;
    preList.scores[dstSlot] = candScore;
    for (uint k = dstSlot; k > 0u; k--)
    {
        if (preList.scores[k] > preList.scores[k - 1u])
        {
            const float tmpScore = preList.scores[k - 1u];
            const uint tmpKey = preList.packedKeys[k - 1u];
            preList.scores[k - 1u] = preList.scores[k];
            preList.packedKeys[k - 1u] = preList.packedKeys[k];
            preList.scores[k] = tmpScore;
            preList.packedKeys[k] = tmpKey;
        }
        else
        {
            break;
        }
    }
}

void causticsResolveLocalCandidates(const CausticsPreCandList preList,
                                    const uint2 halfPix,
                                    const float3 surfPos,
                                    const float2 pXY,
                                    const float pZ,
                                    const float3 normalGeom,
                                    const float3 normalShading,
                                    const float maxDist,
                                    const float unitScale,
                                    inout uint occKeys[4],
                                    inout uint occCounts[4],
                                    inout float3 accumAdd,
                                    inout float accumUnderMod)
{
    if (preList.count == 0u)
    {
        return;
    }

    const float3 worldUp = causticsParams.worldUpAndTime.xyz;
    const float3 lwAx = causticsParams.axisXAndIntensity.xyz;
    const float3 lwAy = causticsParams.axisYAndReflected.xyz;
    const float3 originP = surfPos + normalGeom * (0.015 * unitScale);

    CausticsPoolHitInput visHits[WATER_CAUSTICS_MAX_LOCAL_LIGHTS];
    float visScores[WATER_CAUSTICS_MAX_LOCAL_LIGHTS];
    [unroll]
    for (uint i = 0u; i < WATER_CAUSTICS_MAX_LOCAL_LIGHTS; i++)
    {
        visHits[i] = (CausticsPoolHitInput)0;
        visScores[i] = 0.0;
    }
    uint visCount = 0u;
    float cutoffScore = 0.0;
    const float reflMaxDist = min(maxDist, 7.5 * unitScale);

    const uint preCount = min(preList.count, WATER_CAUSTICS_PRE_CAND_COUNT);
    for (uint slot = 0u; slot < preCount; slot++)
    {
        const float preScore = preList.scores[slot];
        const float breakScore = (WATER_CAUSTICS_MAX_LOCAL_LIGHTS == 1u) ? visScores[0] : cutoffScore;
        if (preScore <= 0.0 || (visCount >= WATER_CAUSTICS_MAX_LOCAL_LIGHTS && preScore <= breakScore))
        {
            break;
        }

        const uint key = preList.packedKeys[slot];
        const uint lightIndex = key & 0xFFFFu;
        const uint poolIdx = (key >> 16u) & 0xFFu;
        const bool isReflected = ((key >> 24u) & 1u) != 0u;
        const uint poolSideKey = (poolIdx << 1u) | (isReflected ? 1u : 0u);
        if (causticsIsPoolOccluded(occKeys, occCounts, poolSideKey))
        {
            continue;
        }

        const float candMaxDist = isReflected ? reflMaxDist : maxDist;
        float3 wPlane;
        float distPW;
        float distWL;
        CausticsLocalLightInfo lInfo;
        float envelopeWeight;
        float candScore;
        if (!causticsEvalLocalLightGeom(
                lightIndex, causticsPools[poolIdx], isReflected,
                surfPos, pXY, pZ, normalGeom, normalShading, candMaxDist, unitScale,
                wPlane, distPW, distWL, lInfo, envelopeWeight, candScore))
        {
            continue;
        }

        const float3 visTarget = causticsResolveVisTarget(
            wPlane, originP, normalGeom, worldUp, unitScale, isReflected);
        const float3 rayVec = visTarget - originP;
        const float expectedDist = length(rayVec);
        if (expectedDist <= 0.02 * unitScale)
        {
            continue;
        }

        float3 waterHitPos;
        bool hitAcid;
        uint waterCluster;
        ShWaterParams wp;
        bool hitOpaqueEarly = false;
        float waterVis = 1.0;
        if (!causticsTryAnalyticWaterPlaneHit(
                causticsPools[poolIdx], surfPos, wPlane, isReflected,
                waterHitPos, hitAcid, waterCluster, wp))
        {
            waterVis = causticsTraceToWater(
                originP, rayVec / expectedDist, expectedDist, candMaxDist,
                unitScale, waterHitPos, hitAcid, waterCluster, wp, hitOpaqueEarly);
        }
        if (waterVis <= 1e-4)
        {
            if (hitOpaqueEarly)
            {
                causticsRecordOpaqueMiss(occKeys, occCounts, poolSideKey);
            }
            continue;
        }

        const float3 opticalWaterPos = isReflected
            ? (wPlane + worldUp * dot(waterHitPos - wPlane, worldUp))
            : waterHitPos;
        const float3 toLight = safeNormalize(lInfo.center - opticalWaterPos);
        const float opticalRadius = max(lInfo.radius, 0.04 * unitScale);
        const float sinAngle = clamp(opticalRadius / distWL, 0.008, 0.30);

        CausticsPoolHitInput hit;
        hit.halfPix = halfPix;
        hit.surfPos = surfPos;
        hit.normalGeom = normalGeom;
        hit.normalShading = normalShading;
        hit.opticalWaterPos = opticalWaterPos;
        hit.shadowWaterBasePos = waterHitPos;
        hit.lightTarget = lInfo.center;
        hit.traceLightShadow = false;
        hit.lightRadius = lInfo.radius;
        hit.toLight = toLight;
        hit.lightColor = lInfo.color;
        hit.lightDw = lInfo.dw;
        hit.distPW = distPW;
        hit.distWL = distWL;
        hit.lightSinAngle = sinAngle;
        hit.isReflected = isReflected;
        hit.isSun = false;
        hit.isAcid = hitAcid;
        hit.wp = wp;
        hit.waterVis = waterVis;
        hit.powerWeight = 1.0;
        hit.maxDist = candMaxDist;
        hit.unitScale = unitScale;

        const float2 waterXY = float2(dot(waterHitPos, lwAx), dot(waterHitPos, lwAy));
        const float visFactor = causticsEvalLightVisibility(
            hit, worldUp, lwAx, lwAy, waterXY, 0.08 * unitScale, 1u);
        if (visFactor <= 1e-4)
        {
            continue;
        }

        const float effScore = preScore * saturate(waterVis) * visFactor;
        hit.powerWeight = envelopeWeight * visFactor;

        if (visCount >= WATER_CAUSTICS_MAX_LOCAL_LIGHTS &&
            effScore <= visScores[WATER_CAUSTICS_MAX_LOCAL_LIGHTS - 1u])
        {
            cutoffScore = max(cutoffScore, effScore);
            continue;
        }

        uint ins = visCount;
        if (ins >= WATER_CAUSTICS_MAX_LOCAL_LIGHTS)
        {
            cutoffScore = max(cutoffScore, visScores[WATER_CAUSTICS_MAX_LOCAL_LIGHTS - 1u]);
            ins = WATER_CAUSTICS_MAX_LOCAL_LIGHTS - 1u;
        }
        else
        {
            visCount = ins + 1u;
        }

        visHits[ins] = hit;
        visScores[ins] = effScore;
        for (uint k = ins; k > 0u; k--)
        {
            if (visScores[k] > visScores[k - 1u])
            {
                const float tmpS = visScores[k - 1u];
                const CausticsPoolHitInput tmpH = visHits[k - 1u];
                visScores[k - 1u] = visScores[k];
                visHits[k - 1u] = visHits[k];
                visScores[k] = tmpS;
                visHits[k] = tmpH;
            }
            else
            {
                break;
            }
        }
    }

    const uint resolveCount = min(visCount, WATER_CAUSTICS_MAX_LOCAL_LIGHTS);
    for (uint m = 0u; m < resolveCount; m++)
    {
        if (WATER_CAUSTICS_MAX_LOCAL_LIGHTS > 1u && cutoffScore > 0.0)
        {
            const float diff = max(visScores[m] - cutoffScore, 0.0);
            const float softBand = 0.45 * cutoffScore;
            const float rankWeight = (diff * diff) / max(diff * diff + softBand * softBand, 1e-12);
            visHits[m].powerWeight *= rankWeight;
        }
        if (visHits[m].powerWeight > 1e-6)
        {
            causticsAccumulatePoolHit(visHits[m], accumAdd, accumUnderMod);
        }
    }
}

void causticsEvalCachedWaterField(const uint poolIdx,
                                  const ShWaterCausticsPool pool,
                                  const bool isReflected,
                                  const uint2 halfPix,
                                  const float3 surfPos,
                                  const float2 pXY,
                                  const float pZ,
                                  const float3 normalGeom,
                                  const float3 normalShading,
                                  const float maxDist,
                                  const float unitScale,
                                  inout uint occKeys[4],
                                  inout uint occCounts[4],
                                  inout float3 accumAdd,
                                  inout float accumUnderMod)
{
    const float directComplement = 1.0 / (1.0 + 5.5 * (getLuminance(accumAdd) + abs(accumUnderMod) * 0.55));
    if (directComplement <= 0.15)
    {
        return;
    }

    const float3 worldUp = causticsParams.worldUpAndTime.xyz;
    const float3 axisX = causticsParams.axisXAndIntensity.xyz;
    const float3 axisY = causticsParams.axisYAndReflected.xyz;
    const float zW = pool.planeAndMeta.x;
    const bool isAcid = (uint)round(pool.planeAndMeta.y) == WATER_CAUSTICS_MEDIUM_ACID;
    const float ior = max(getIndexOfRefraction(isAcid ? MEDIA_TYPE_ACID : MEDIA_TYPE_WATER), 1.02);

    // Sample trilinearly-interpolated LightVolume L1 SH smoothly in water space (avoiding
    // discontinuous polygon normals and nearest-neighbor WRC hash boxes) to extract the
    // dominant incoming direction before projecting to the liquid plane.
    const float3 anchorShPos = axisX * pXY.x + axisY * pXY.y + worldUp * (zW + 0.25 * unitScale);
    float shAnchor[4][3];
    if (!q2SampleLightVolumeShChebyshevOriented(anchorShPos, worldUp, true, shAnchor))
    {
        return;
    }

    const float lum0 = max(getLuminance(float3(shAnchor[0][0], shAnchor[0][1], shAnchor[0][2])) * 0.886227, 1e-4);
    const float3 dirVec = float3(
        getLuminance(float3(shAnchor[1][0], shAnchor[1][1], shAnchor[1][2])),
        getLuminance(float3(shAnchor[2][0], shAnchor[2][1], shAnchor[2][2])),
        getLuminance(float3(shAnchor[3][0], shAnchor[3][1], shAnchor[3][2]))) * 1.023328;
    const float dirLen = length(dirVec);
    const float kappa = saturate(dirLen / lum0);
    if (kappa <= 0.14 || dirLen <= 1e-4)
    {
        return;
    }

    float3 toLightSh = dirVec / dirLen;
    if (dot(toLightSh, worldUp) < 0.28)
    {
        const float3 hDir = toLightSh - worldUp * dot(toLightSh, worldUp);
        toLightSh = safeNormalize(hDir + worldUp * 0.38);
    }

    float3 probeDir;
    if (isReflected)
    {
        probeDir = -reflect(-toLightSh, worldUp);
        if (dot(probeDir, worldUp) >= -0.08)
        {
            return;
        }
    }
    else
    {
        probeDir = -refract(-toLightSh, worldUp, 1.0 / ior);
        if (dot(probeDir, worldUp) <= 0.08)
        {
            return;
        }
    }

    if (causticsEvalWaveConeCosine(normalGeom, normalShading, probeDir, isReflected) <= 1e-4)
    {
        return;
    }

    const float distPlane = (zW - pZ) / dot(probeDir, worldUp);
    const float cacheMaxDist = min(maxDist, 7.0 * unitScale);
    if (distPlane <= 0.03 * unitScale || distPlane > cacheMaxDist)
    {
        return;
    }

    const float3 originP = surfPos + normalGeom * (0.015 * unitScale);
    const float3 wTarget = surfPos + probeDir * distPlane;
    const float3 visTarget = causticsResolveVisTarget(wTarget, originP, normalGeom, worldUp, unitScale, isReflected);
    const float3 rayVec = visTarget - originP;
    const float expectedDist = length(rayVec);
    if (expectedDist <= 0.02 * unitScale)
    {
        return;
    }

    float3 waterHitPos;
    bool hitAcid;
    uint waterCluster;
    ShWaterParams wp;
    bool hitOpaqueEarly = false;
    float waterVis = 1.0;
    if (!causticsTryAnalyticWaterPlaneHit(
            pool, surfPos, wTarget, isReflected, waterHitPos, hitAcid, waterCluster, wp))
    {
        waterVis = causticsTraceToWater(
            originP, rayVec / expectedDist, expectedDist, cacheMaxDist,
            unitScale, waterHitPos, hitAcid, waterCluster, wp, hitOpaqueEarly);
    }
    if (waterVis <= 1e-4)
    {
        if (hitOpaqueEarly)
        {
            causticsRecordOpaqueMiss(occKeys, occCounts, (poolIdx << 1u) | (isReflected ? 1u : 0u));
        }
        return;
    }

    const float3 opticalWaterPos = isReflected
        ? (wTarget + worldUp * dot(waterHitPos - wTarget, worldUp))
        : waterHitPos;

    float shHit[4][3];
    if (!q2SampleLightVolumeShChebyshevOriented(waterHitPos + worldUp * (0.22 * unitScale), worldUp, true, shHit))
    {
        return;
    }
    const float3 waterIrr = max(q2EvalLightVolumeShIrradiance(shHit, worldUp), (float3)0.0);
    const float shPowerEnv = causticsEvalLocalPowerEnvelope(getLuminance(waterIrr) * 1.6);
    if (shPowerEnv <= 1e-5)
    {
        return;
    }

    // Verify local overhead visibility along toLightSh so probe cells straddling low bridges,
    // docks, or culverts never leak ambient caustics onto shadowed undersides.
    const float3 shShadowTarget = waterHitPos + toLightSh * (3.5 * unitScale);
    const float dirWeight = smoothstep(0.14, 0.55, kappa);
    const float sinAngle = lerp(0.24, 0.075, kappa);

    CausticsPoolHitInput hit;
    hit.halfPix = halfPix;
    hit.surfPos = surfPos;
    hit.normalGeom = normalGeom;
    hit.normalShading = normalShading;
    hit.opticalWaterPos = opticalWaterPos;
    hit.shadowWaterBasePos = waterHitPos;
    hit.lightTarget = shShadowTarget;
    hit.traceLightShadow = true;
    hit.lightRadius = 0.08 * unitScale;
    hit.toLight = toLightSh;
    hit.lightColor = waterIrr * (directComplement * dirWeight * 0.65);
    hit.lightDw = 1.0;
    hit.distPW = length(opticalWaterPos - surfPos);
    hit.distWL = 2.5 * unitScale;
    hit.lightSinAngle = sinAngle;
    hit.isReflected = isReflected;
    hit.isSun = false;
    hit.isAcid = hitAcid;
    hit.wp = wp;
    hit.waterVis = waterVis;
    hit.powerWeight = shPowerEnv;
    hit.maxDist = cacheMaxDist;
    hit.unitScale = unitScale;
    causticsAccumulatePoolHit(hit, accumAdd, accumUnderMod);
}

void causticsGatherWaterGridCells(const float3 waterAnchor,
                                  const float3 outDirHoriz,
                                  const float3 axisX,
                                  const float3 axisY,
                                  const float3 worldUp,
                                  const float unitScale,
                                  out int outCells[5],
                                  out uint outCellCount)
{
    [unroll]
    for (uint initIdx = 0u; initIdx < 5u; initIdx++)
    {
        outCells[initIdx] = -1;
    }
    outCellCount = 0u;

    if (q2LightGridOffsets[0] == 0u)
    {
        return;
    }

    const float stepXY = 1.05 * unitScale;
    const float3 basePos = waterAnchor + worldUp * (0.12 * unitScale);
    const float3 probes[5] = {
        basePos + axisX * (-stepXY) + axisY * (-stepXY),
        basePos + axisX * ( stepXY) + axisY * (-stepXY),
        basePos + axisX * (-stepXY) + axisY * ( stepXY),
        basePos + axisX * ( stepXY) + axisY * ( stepXY),
        basePos + outDirHoriz * (2.80 * unitScale),
    };

    [unroll]
    for (uint c = 0u; c < 5u; c++)
    {
        const int cell = q2GetLightGridCell(probes[c]);
        if (cell < 0)
        {
            continue;
        }
        bool dup = false;
        [unroll]
        for (uint k = 0u; k < 5u; k++)
        {
            if (k < outCellCount && outCells[k] == cell)
            {
                dup = true;
            }
        }
        if (!dup && outCellCount < 5u)
        {
            outCells[outCellCount++] = cell;
        }
    }
}

bool causticsLightMayAffectTile(const uint lightIndex,
                                const float3 worldUp,
                                const float3 axisX,
                                const float3 axisY,
                                const float unitScale,
                                const float minZw,
                                const float maxZw,
                                const float2 poolMinXY,
                                const float2 poolMaxXY,
                                const float maxSideDist)
{
    const ShLightEncoded encoded = lightSources[lightIndex];
    float3 lCenter;
    float lRadius;
    if (!extractCausticsLightCenterAndRadius(encoded, lCenter, lRadius))
    {
        return false;
    }

    const float lZ = dot(lCenter, worldUp);
    if (lZ <= minZw + 0.03 * unitScale)
    {
        return false;
    }

    const float2 lXY = float2(dot(lCenter, axisX), dot(lCenter, axisY));
    const float2 dPoolXY = max(max(poolMinXY - lXY, lXY - poolMaxXY), (float2)0.0);
    const float dzAbove = max(lZ - maxZw, 0.0);
    const float distToPoolBox = sqrt(dot(dPoolXY, dPoolXY) + dzAbove * dzAbove);
    const float minEffDist = max(distToPoolBox, 0.30);
    const float sdrScale = isSdrLightingMode() ? globalUniform.sdrLightingParams.x : 1.0;

    float3 maxColor = (float3)0.0;
    float maxDw = 0.0;
    if (encoded.lightType == LIGHT_TYPE_SPHERE)
    {
        const SphereLight sp = decodeAsSphereLight(encoded);
        const float physRadius = max(sp.radius, 2.5e-6);
        maxColor = max(sp.color, (float3)0.0) * sdrScale;
        maxDw = min(causticsCalcSphereSolidAngle(physRadius, max(minEffDist, physRadius)), 1.25 * M_PI);
    }
    else if (encoded.lightType == LIGHT_TYPE_SPOT)
    {
        const SpotLight sp = decodeAsSpotLight(encoded);
        const float physRadius = max(sp.radius, 2.5e-6);
        maxColor = max(sp.color, (float3)0.0) * sdrScale;
        maxDw = min(causticsCalcSphereSolidAngle(physRadius, max(minEffDist, physRadius)), 1.25 * M_PI);
    }
    else if (encoded.lightType == LIGHT_TYPE_TRIANGLE)
    {
        const TriangleLight tri = decodeAsTriangleLight(encoded);
        maxColor = max(tri.color, (float3)0.0) * sdrScale;
        const float d = max(minEffDist, DTAL_MIN_DISTANCE);
        const float areaReg = max(tri.area * (0.5 / M_PI), square(DTAL_MIN_DISTANCE));
        const float distSq = isSdrLightingMode() ? sdrEffectiveDistanceSq(d) : square(d);
        maxDw = safeSolidAngle(tri.area * safePositiveRcp(distSq + areaReg));
    }
    else if (encoded.lightType == LIGHT_TYPE_TEXTURED_AREA)
    {
        const TexturedAreaLight tal = decodeAsTexturedAreaLight(encoded);
        const float emiss = asuint(tal.textureIndex) != 0u ? max(tal.meanEmiss, 0.35) : tal.meanEmiss;
        maxColor = max(tal.color, (float3)0.0) * (max(emiss, 0.0) * sdrScale);
        const float d = max(minEffDist, DTAL_MIN_DISTANCE);
        const float areaReg = max(tal.area * (0.5 / M_PI), square(DTAL_MIN_DISTANCE));
        const float distSq = isSdrLightingMode() ? sdrEffectiveDistanceSq(d) : square(d);
        maxDw = safeSolidAngle(tal.area * safePositiveRcp(distSq + areaReg));
    }
    else if (encoded.lightType == LIGHT_TYPE_DTAL_GROUP)
    {
        const DtalGroupLight g = decodeAsDtalGroupLight(encoded);
        if (!(g.reach > 0.0) || distToPoolBox >= g.reach * 1.50 + maxSideDist)
        {
            return false;
        }
        const float emiss = asuint(g.textureIndex) != 0u ? max(g.meanEmiss, 0.35) : g.meanEmiss;
        maxColor = max(g.color, (float3)0.0) * (max(emiss, 0.0) * sdrScale);
        const bool hasNormal = dot(g.normal, g.normal) > 0.25;
        if (hasNormal)
        {
            const float d = max(minEffDist, DTAL_MIN_DISTANCE);
            const float areaReg = max(g.area * (0.5 / M_PI), square(DTAL_MIN_DISTANCE));
            const float distSq = isSdrLightingMode() ? sdrEffectiveDistanceSq(d) : square(d);
            maxDw = safeSolidAngle(g.area * safePositiveRcp(distSq + areaReg));
        }
        else
        {
            maxDw = min(causticsCalcSphereSolidAngle(max(g.boundsRadius, 0.06), minEffDist), 1.25 * M_PI);
        }
    }
    else
    {
        return false;
    }

    return (getLuminance(maxColor) * maxDw) > 1.8e-4;
}

void causticsConsiderPoolLocalLights(const uint poolIdx,
                                     const ShWaterCausticsPool pool,
                                     const bool isReflected,
                                     const float3 surfPos,
                                     const float2 pXY,
                                     const float pZ,
                                     const float3 normalGeom,
                                     const float3 normalShading,
                                     const float maxDist,
                                     const float unitScale,
                                     const bool useTileLightList,
                                     const uint tileLightCount,
                                     inout CausticsPreCandList preList)
{
    if (useTileLightList)
    {
        for (uint i = 0u; i < tileLightCount; i++)
        {
            const uint li = s_tileLights[i];
            causticsConsiderLocalLight(
                li, poolIdx, pool, isReflected,
                surfPos, pXY, pZ, normalGeom, normalShading, maxDist, unitScale, preList);
        }
        return;
    }

    // On maps with <= 192 analytical lights (including classic Quake levels), evaluate all lights
    // directly in ALU (0 rays!) so light selection has zero spatial grid boundaries anywhere.
    if (globalUniform.lightCount <= 192u)
    {
        for (uint i = 0u; i < globalUniform.lightCount; i++)
        {
            const uint li = uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) + i;
            causticsConsiderLocalLight(
                li, poolIdx, pool, isReflected,
                surfPos, pXY, pZ, normalGeom, normalShading, maxDist, unitScale, preList);
        }
        return;
    }

    const float3 worldUp = causticsParams.worldUpAndTime.xyz;
    const float3 axisX = causticsParams.axisXAndIntensity.xyz;
    const float3 axisY = causticsParams.axisYAndReflected.xyz;
    const float zW = pool.planeAndMeta.x;

    const float2 nHoriz = float2(dot(normalGeom, axisX), dot(normalGeom, axisY));
    const float nHorizLen = length(nHoriz);
    const float3 outDirHoriz = (nHorizLen > 1e-3)
        ? ((axisX * nHoriz.x + axisY * nHoriz.y) / nHorizLen)
        : (float3)0.0;
    const float2 anchorXY = pXY + nHoriz * min(abs(pZ - zW), 0.90 * unitScale);
    const float3 waterAnchor = axisX * anchorXY.x + axisY * anchorXY.y + worldUp * zW;

    int waterCells[5];
    uint waterCellCount = 0u;
    causticsGatherWaterGridCells(waterAnchor, outDirHoriz, axisX, axisY, worldUp, unitScale,
                                 waterCells, waterCellCount);

    if (waterCellCount > 0u)
    {
        for (uint ci = 0u; ci < waterCellCount; ci++)
        {
            const int cell = waterCells[ci];
            const uint cnt = min(q2GetLightGridCount(cell), 16u);
            for (uint s = 0u; s < cnt; s++)
            {
                const uint li = q2GetLightGridLight(cell, s);
                if (li == uint(LIGHT_INDEX_NONE) ||
                    li < uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) ||
                    li >= uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) + globalUniform.lightCount)
                {
                    continue;
                }
                causticsConsiderLocalLight(
                    li, poolIdx, pool, isReflected,
                    surfPos, pXY, pZ, normalGeom, normalShading, maxDist, unitScale, preList);
            }
        }
        return;
    }

    const uint fallbackCount = min(globalUniform.lightCount, 64u);
    for (uint i = 0u; i < fallbackCount; i++)
    {
        const uint li = uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) + i;
        causticsConsiderLocalLight(
            li, poolIdx, pool, isReflected,
            surfPos, pXY, pZ, normalGeom, normalShading, maxDist, unitScale, preList);
    }
}

[numthreads(8, 8, 1)]
void main(uint3 groupThreadID : SV_GroupThreadID,
          uint3 groupID : SV_GroupID,
          uint groupIndex : SV_GroupIndex)
{
    const uint packedTile = g_causticsActiveTiles[groupID.x];
    const uint tileX = packedTile & 0xFFFFu;
    const uint tileY = packedTile >> 16u;
    const uint2 tileCoord = uint2(tileX, tileY);
    const uint2 halfPix = uint2(tileX * 8u + groupThreadID.x, tileY * 8u + groupThreadID.y);

    g_causticsRayCount = 0u;
    g_causticsIsUnderwaterRefr = false;
    if (groupIndex == 0u)
    {
        s_tileNonZero = 0u;
        s_tilePrevNonZero = (g_causticsTileMaskPrev.Load(int3(int2(tileCoord), 0)) != 0u) ? 1u : 0u;
        s_tilePoolMaskLo = 0u;
        s_tilePoolMaskHi = 0u;
        s_tileCommonPoolMaskLo = 0xFFFFFFFFu;
        s_tileHasUnder = 0u;
        s_tileLightCount = 0u;
        s_tileActiveCount = 0u;
        s_tileBlockedPoolsMask = 0xFFFFFFFFu;
        s_tileCanCoopCull = 0u;
        s_tileMinPosU[0] = 0xFFFFFFFFu;
        s_tileMinPosU[1] = 0xFFFFFFFFu;
        s_tileMinPosU[2] = 0xFFFFFFFFu;
        s_tileMaxPosU[0] = 0u;
        s_tileMaxPosU[1] = 0u;
        s_tileMaxPosU[2] = 0u;
        s_tileMinNormU[0] = 0xFFFFFFFFu;
        s_tileMinNormU[1] = 0xFFFFFFFFu;
        s_tileMinNormU[2] = 0xFFFFFFFFu;
        s_tileMaxNormU[0] = 0u;
        s_tileMaxNormU[1] = 0u;
        s_tileMaxNormU[2] = 0u;
        s_tileMinFieldHx = 0xFFFFu;
        s_tileMaxFieldHx = 0u;
        s_tileMinHy = 0xFFFFu;
        s_tileMaxHy = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    const WaterCausticsParams_BT params = causticsParams;
    const bool inBounds = (halfPix.x < params.halfAndSepSize.x) && (halfPix.y < params.halfAndSepSize.y);

    const float3 worldUp = params.worldUpAndTime.xyz;
    const float3 axisX = params.axisXAndIntensity.xyz;
    const float3 axisY = params.axisYAndReflected.xyz;
    const float maxDist = max(params.tuning.z, 0.5);
    const float unitScale = max(params.tuning.w, 1e-3);
    const float reflMaxDist = min(maxDist, 7.5 * unitScale);
    const float poolMargin = 1.65 * unitScale;
    const bool evalReflected = params.axisYAndReflected.w > 1e-4;
    const uint poolCount = min(params.countsAndSize.x, WATER_CAUSTICS_MAX_POOLS);

    int2 ipos = int2(0, 0);
    uint myFieldHx = 0u;
    float3 surfPos = (float3)0.0;
    float3 normalGeom = (float3)0.0;
    float2 pXY = (float2)0.0;
    float pZ = 0.0;
    uint underPool0 = 0xFFFFFFFFu;
    uint abovePool0 = 0xFFFFFFFFu;
    bool pixelActive = false;

    if (inBounds && poolCount != 0u && params.axisXAndIntensity.w > 1e-4)
    {
        const uint halfSep = params.halfAndSepSize.z;
        const uint fullW = params.countsAndSize.y;
        const uint fullH = params.countsAndSize.z;

        const bool isOddField = (halfPix.x >= halfSep);
        g_causticsIsUnderwaterRefr = isOddField;
        const uint fieldHx = isOddField ? (halfPix.x - halfSep) : halfPix.x;
        const uint xOffset = isOddField ? 1u : 0u;
        myFieldHx = fieldHx;
        if (fullW > 0u && fullH > 0u && halfSep > 0u)
        {
            const uint lastParityX = (fullW > xOffset) ? (fullW - 1u - (((fullW - 1u) ^ xOffset) & 1u)) : 0u;
            const uint lastEvenY = (fullH - 1u) & ~1u;
            ipos = int2(
                int(min(fieldHx * 4u + xOffset, lastParityX)),
                int(min(halfPix.y * 2u, lastEvenY)));
            if (g_causticsIsSky.Load(int3(ipos, 0)).r == 0u &&
                (!isOddField || (g_causticsThroughput.Load(int3(ipos, 0)).a > 0.5)))
            {
                const float4 surfPosEnc = g_causticsSurfacePosition.Load(int3(ipos, 0));
                surfPos = surfPosEnc.xyz;
                if (all(isfinite(surfPos)) &&
                    max(abs(surfPos.x), max(abs(surfPos.y), abs(surfPos.z))) < (SURFACE_POSITION_INCORRECT - 1.0))
                {
                    const float cullReachSq = (maxDist * 1.15) * (maxDist * 1.15);
                    const float reflCullReachSq = (reflMaxDist * 1.15) * (reflMaxDist * 1.15);
                    pXY = float2(dot(surfPos, axisX), dot(surfPos, axisY));
                    pZ = dot(surfPos, worldUp);
                    bool normalLoaded = false;
                    float2 nXY = (float2)0.0;
                    float nZ = 0.0;

                    float underScore0 = 1e30;
                    float aboveScore0 = 1e30;

                    for (uint pi = 0u; pi < poolCount; pi++)
                    {
                        const ShWaterCausticsPool pool = causticsPools[pi];
                        const float dz = pZ - pool.planeAndMeta.x;
                        const float absDz = abs(dz);
                        const float sideMaxDist = (dz > 0.0) ? reflMaxDist : maxDist;
                        if ((dz > 0.0 && !evalReflected) || absDz > sideMaxDist || absDz < 0.02 * unitScale)
                        {
                            continue;
                        }
                        const float2 dEdge = max(max(pool.minMaxXY.xy - pXY, pXY - pool.minMaxXY.zw), (float2)0.0);
                        const float horizDist2 = dot(dEdge, dEdge);
                        const float sideCullReachSq = (dz > 0.0) ? reflCullReachSq : cullReachSq;
                        if (horizDist2 > sideCullReachSq)
                        {
                            continue;
                        }

                        if (!normalLoaded)
                        {
                            normalGeom = safeNormalize(decodeNormal(g_causticsNormalGeometry.Load(int3(ipos, 0)).r));
                            nXY = float2(dot(normalGeom, axisX), dot(normalGeom, axisY));
                            nZ = dot(normalGeom, worldUp);
                            normalLoaded = true;
                        }

                        const float minX = pool.minMaxXY.x - poolMargin;
                        const float maxX = pool.minMaxXY.z + poolMargin;
                        const float minY = pool.minMaxXY.y - poolMargin;
                        const float maxY = pool.minMaxXY.w + poolMargin;
                        const float maxDot =
                            max(nXY.x * (minX - pXY.x), nXY.x * (maxX - pXY.x)) +
                            max(nXY.y * (minY - pXY.y), nXY.y * (maxY - pXY.y)) +
                            nZ * (pool.planeAndMeta.x - pZ);
                        if (dz < 0.0)
                        {
                            const float2 dEdgePad = max(max(float2(minX, minY) - pXY, pXY - float2(maxX, maxY)), (float2)0.0);
                            const float minDistPad = sqrt(dot(dEdgePad, dEdgePad) + absDz * absDz);
                            if (maxDot <= 0.005 * minDistPad)
                            {
                                continue;
                            }
                        }
                        else
                        {
                            const float maxDx = max(abs(minX - pXY.x), abs(maxX - pXY.x));
                            const float maxDy = max(abs(minY - pXY.y), abs(maxY - pXY.y));
                            const float maxDistToPool = min(sqrt(maxDx * maxDx + maxDy * maxDy + absDz * absDz), sideMaxDist);
                            if (maxDot <= -0.35 * maxDistToPool)
                            {
                                continue;
                            }
                        }

                        const float score = absDz + sqrt(horizDist2);
                        if (dz < 0.0)
                        {
                            if (score < underScore0)
                            {
                                underScore0 = score;
                                underPool0 = pi;
                            }
                        }
                        else
                        {
                            if (score < aboveScore0)
                            {
                                aboveScore0 = score;
                                abovePool0 = pi;
                            }
                        }
                    }

                    pixelActive = (underPool0 != 0xFFFFFFFFu || abovePool0 != 0xFFFFFFFFu);
                    if (pixelActive)
                    {
                        uint maskLo = 0u;
                        uint maskHi = 0u;
                        if (underPool0 != 0xFFFFFFFFu)
                        {
                            s_tileHasUnder = 1u;
                            if (underPool0 < 32u) { maskLo |= (1u << underPool0); } else { maskHi |= (1u << (underPool0 - 32u)); }
                        }
                        if (abovePool0 != 0xFFFFFFFFu)
                        {
                            if (abovePool0 < 32u) { maskLo |= (1u << abovePool0); } else { maskHi |= (1u << (abovePool0 - 32u)); }
                        }
                        if (maskLo != 0u) { InterlockedOr(s_tilePoolMaskLo, maskLo); }
                        if (maskHi != 0u) { InterlockedOr(s_tilePoolMaskHi, maskHi); }
                        InterlockedAnd(s_tileCommonPoolMaskLo, maskLo);
                        InterlockedAdd(s_tileActiveCount, 1u);
                        const uint3 posU = uint3(
                            causticsFloatToSortableUint(surfPos.x),
                            causticsFloatToSortableUint(surfPos.y),
                            causticsFloatToSortableUint(surfPos.z));
                        const uint3 normU = uint3(
                            causticsFloatToSortableUint(normalGeom.x),
                            causticsFloatToSortableUint(normalGeom.y),
                            causticsFloatToSortableUint(normalGeom.z));
                        InterlockedMin(s_tileMinPosU[0], posU.x);
                        InterlockedMin(s_tileMinPosU[1], posU.y);
                        InterlockedMin(s_tileMinPosU[2], posU.z);
                        InterlockedMax(s_tileMaxPosU[0], posU.x);
                        InterlockedMax(s_tileMaxPosU[1], posU.y);
                        InterlockedMax(s_tileMaxPosU[2], posU.z);
                        InterlockedMin(s_tileMinNormU[0], normU.x);
                        InterlockedMin(s_tileMinNormU[1], normU.y);
                        InterlockedMin(s_tileMinNormU[2], normU.z);
                        InterlockedMax(s_tileMaxNormU[0], normU.x);
                        InterlockedMax(s_tileMaxNormU[1], normU.y);
                        InterlockedMax(s_tileMaxNormU[2], normU.z);
                    }
                }
            }
        }
    }

    GroupMemoryBarrierWithGroupSync();

    if (groupIndex == 0u && s_tileActiveCount == 64u && s_tilePoolMaskHi == 0u &&
        s_tilePoolMaskLo != 0u && s_tileCommonPoolMaskLo == s_tilePoolMaskLo)
    {
        const float3 minP = float3(
            causticsSortableUintToFloat(s_tileMinPosU[0]),
            causticsSortableUintToFloat(s_tileMinPosU[1]),
            causticsSortableUintToFloat(s_tileMinPosU[2]));
        const float3 maxP = float3(
            causticsSortableUintToFloat(s_tileMaxPosU[0]),
            causticsSortableUintToFloat(s_tileMaxPosU[1]),
            causticsSortableUintToFloat(s_tileMaxPosU[2]));
        const float3 minN = float3(
            causticsSortableUintToFloat(s_tileMinNormU[0]),
            causticsSortableUintToFloat(s_tileMinNormU[1]),
            causticsSortableUintToFloat(s_tileMinNormU[2]));
        const float3 maxN = float3(
            causticsSortableUintToFloat(s_tileMaxNormU[0]),
            causticsSortableUintToFloat(s_tileMaxNormU[1]),
            causticsSortableUintToFloat(s_tileMaxNormU[2]));
        const float3 dp = maxP - minP;
        const float3 dn = maxN - minN;
        const float maxPosSpan = 0.85 * unitScale;
        if (dot(dp, dp) <= (maxPosSpan * maxPosSpan) && dot(dn, dn) <= 0.0625)
        {
            s_tileCanCoopCull = 1u;
        }
    }

    const bool tileHasPools = ((s_tilePoolMaskLo | s_tilePoolMaskHi) != 0u);
    const bool runTileLightCull = tileHasPools && (globalUniform.lightCount > 0u) && (globalUniform.lightCount <= 192u);
    if (runTileLightCull)
    {
        if (groupIndex == 0u)
        {
            float minZw = 1e30;
            float maxZw = -1e30;
            float2 minXY = float2(1e30, 1e30);
            float2 maxXY = float2(-1e30, -1e30);
            const uint mLo = s_tilePoolMaskLo;
            const uint mHi = s_tilePoolMaskHi;
            for (uint pi = 0u; pi < poolCount; pi++)
            {
                const bool bitSet = (pi < 32u) ? ((mLo & (1u << pi)) != 0u) : ((mHi & (1u << (pi - 32u))) != 0u);
                if (!bitSet)
                {
                    continue;
                }
                const ShWaterCausticsPool pool = causticsPools[pi];
                minZw = min(minZw, pool.planeAndMeta.x);
                maxZw = max(maxZw, pool.planeAndMeta.x);
                minXY = min(minXY, pool.minMaxXY.xy - (float2)poolMargin);
                maxXY = max(maxXY, pool.minMaxXY.zw + (float2)poolMargin);
            }
            s_tileMinZw = minZw;
            s_tileMaxZw = maxZw;
            s_tilePoolMinXY = minXY;
            s_tilePoolMaxXY = maxXY;
            s_tileMaxSideDist = (s_tileHasUnder != 0u) ? maxDist : reflMaxDist;
        }
    }

    GroupMemoryBarrierWithGroupSync();

    if (runTileLightCull)
    {
        const float minZw = s_tileMinZw;
        const float maxZw = s_tileMaxZw;
        const float2 poolMinXY = s_tilePoolMinXY;
        const float2 poolMaxXY = s_tilePoolMaxXY;
        const float maxSideDist = s_tileMaxSideDist;
        for (uint i = groupIndex; i < globalUniform.lightCount; i += 64u)
        {
            const uint li = uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) + i;
            if (causticsLightMayAffectTile(
                    li, worldUp, axisX, axisY, unitScale, minZw, maxZw, poolMinXY, poolMaxXY, maxSideDist))
            {
                uint dst = 0u;
                InterlockedAdd(s_tileLightCount, 1u, dst);
                if (dst < 48u)
                {
                    s_tileLights[dst] = li;
                }
            }
        }
    }

    GroupMemoryBarrierWithGroupSync();

    const uint tileLightCount = s_tileLightCount;
    const bool useTileLightList = runTileLightCull && (tileLightCount <= 48u);
    const bool canCoopCull = (s_tileCanCoopCull != 0u);
    const uint probeRow = groupIndex >> 3u;
    const bool isProbe = ((groupIndex & 7u) == ((probeRow * 3u) & 7u));

    if (canCoopCull && isProbe && inBounds && pixelActive)
    {
        const float3 originP = surfPos + normalGeom * (0.02 * unitScale);
        uint myBlockedMask = 0xFFFFFFFFu;
        uint poolsToCheck = s_tilePoolMaskLo;
        while (poolsToCheck != 0u)
        {
            const uint pi = firstbitlow(poolsToCheck);
            poolsToCheck &= (poolsToCheck - 1u);
            const ShWaterCausticsPool pool = causticsPools[pi];
            const float sideMax = (pZ > pool.planeAndMeta.x) ? reflMaxDist : maxDist;
            if (!causticsProbePoolOpaqueBlocked(
                    originP, normalGeom, worldUp, axisX, axisY, pool, pXY,
                    poolMargin, sideMax, unitScale, probeRow))
            {
                myBlockedMask &= ~(1u << pi);
            }
        }
        InterlockedAnd(s_tileBlockedPoolsMask, myBlockedMask);
    }
    GroupMemoryBarrierWithGroupSync();

    const bool tileAllPoolsWallBlocked =
        canCoopCull && ((s_tilePoolMaskLo & ~s_tileBlockedPoolsMask) == 0u);

    float4 outVal = (float4)0.0;
    if (inBounds && pixelActive && !tileAllPoolsWallBlocked)
    {
        const float3 normalShading = safeNormalize(decodeNormal(g_causticsNormal.Load(int3(ipos, 0)).r));
        float3 accumAdd = (float3)0.0;
        float accumUnderMod = 0.0;
        uint occKeys[4] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
        uint occCounts[4] = { 0u, 0u, 0u, 0u };

        if (globalUniform.directionalLightExists != 0u)
        {
            const DirectionalLight sun = decodeAsDirectionalLight(lightSources[LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET]);
            const float3 toSun = safeNormalize(-sun.direction);
            const float sunUp = dot(toSun, worldUp);
            const float3 sunColor = isSdrLightingMode() ? (sun.color * 0.42) : sun.color;
            if (sunUp > 0.03 && getLuminance(sunColor) > 1e-5)
            {
                [loop]
                for (uint side = 0u; side < 2u; side++)
                {
                    const bool isRefl = (side != 0u);
                    const uint poolIdx = isRefl ? abovePool0 : underPool0;
                    if (poolIdx == 0xFFFFFFFFu || (isRefl && !evalReflected))
                    {
                        continue;
                    }
                    const float sideMax = isRefl ? reflMaxDist : maxDist;
                    causticsEvalPoolSun(poolIdx, causticsPools[poolIdx], isRefl, halfPix,
                                        surfPos, normalGeom, normalShading, toSun, sunColor,
                                        sideMax, unitScale, occKeys, occCounts, accumAdd, accumUnderMod);
                }
            }
        }

        CausticsPreCandList preList = (CausticsPreCandList)0;
        [loop]
        for (uint side = 0u; side < 2u; side++)
        {
            const bool isRefl = (side != 0u);
            const uint poolIdx = isRefl ? abovePool0 : underPool0;
            if (poolIdx == 0xFFFFFFFFu || (isRefl && !evalReflected))
            {
                continue;
            }
            const float sideMax = isRefl ? reflMaxDist : maxDist;
            causticsConsiderPoolLocalLights(
                poolIdx, causticsPools[poolIdx], isRefl,
                surfPos, pXY, pZ, normalGeom, normalShading, sideMax, unitScale,
                useTileLightList, tileLightCount, preList);
        }

        causticsResolveLocalCandidates(
            preList, halfPix, surfPos, pXY, pZ, normalGeom, normalShading,
            maxDist, unitScale, occKeys, occCounts, accumAdd, accumUnderMod);

        if (all(accumAdd <= 1e-4) && abs(accumUnderMod) <= 1e-4)
        {
            [loop]
            for (uint side = 0u; side < 2u; side++)
            {
                const bool isRefl = (side != 0u);
                const uint poolIdx = isRefl ? abovePool0 : underPool0;
                const uint occKey = (poolIdx << 1u) | (isRefl ? 1u : 0u);
                if (poolIdx == 0xFFFFFFFFu || (isRefl && !evalReflected) ||
                    causticsIsPoolOccluded(occKeys, occCounts, occKey))
                {
                    continue;
                }
                const float sideMax = isRefl ? reflMaxDist : maxDist;
                causticsEvalCachedWaterField(
                    poolIdx, causticsPools[poolIdx], isRefl, halfPix, surfPos, pXY, pZ, normalGeom, normalShading,
                    sideMax, unitScale, occKeys, occCounts, accumAdd, accumUnderMod);
            }
        }

        const float3 cleanAdd = all(isfinite(accumAdd)) ? max(accumAdd, (float3)0.0) : (float3)0.0;
        const float peak = max(cleanAdd.r, max(cleanAdd.g, cleanAdd.b));
        const float knee = 4.5;
        const float3 outAdd = (peak > knee)
            ? (cleanAdd * ((knee + ((peak - knee) * knee) / (peak + knee)) / peak))
            : cleanAdd;
        const float outMod = isfinite(accumUnderMod) ? clamp(accumUnderMod, -0.40, 1.45) : 0.0;
        outVal = float4(outAdd, outMod);
    }

    if (inBounds && (any(outVal.rgb > 1e-5) || abs(outVal.a) > 1e-5))
    {
        InterlockedOr(s_tileNonZero, 1u);
        InterlockedMin(s_tileMinFieldHx, myFieldHx);
        InterlockedMax(s_tileMaxFieldHx, myFieldHx);
        InterlockedMin(s_tileMinHy, halfPix.y);
        InterlockedMax(s_tileMaxHy, halfPix.y);
    }

    causticsFlushRayStats();
    GroupMemoryBarrierWithGroupSync();
    if (inBounds && (s_tileNonZero != 0u || s_tilePrevNonZero != 0u))
    {
        g_outWaterCaustics[int2(halfPix)] = outVal;
    }
    if (groupIndex == 0u)
    {
        g_outCausticsTileMask[int2(tileCoord)] = s_tileNonZero;
        if (s_tileNonZero != 0u || s_tilePrevNonZero != 0u)
        {
            causticsEnqueueUpsampleTilesForHalfTile(
                tileX, tileY, params.halfAndSepSize.z,
                params.countsAndSize.y, params.countsAndSize.z,
                params.halfAndSepSize.y, params.countsAndSize.w);
        }
    }
}
