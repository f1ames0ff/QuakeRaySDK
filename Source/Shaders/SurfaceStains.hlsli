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

#ifndef SURFACE_STAINS_HLSLI_
#define SURFACE_STAINS_HLSLI_

#include "LiquidOptics.hlsli"

#define SURFACE_STAIN_MAX_TILES             1024u
#define SURFACE_STAIN_TILE_RES              64u
#define SURFACE_STAIN_TILE_GUTTER           4u
#define SURFACE_STAIN_TILE_INTERIOR         56u
#define SURFACE_STAIN_MIP_COUNT             3u
#define SURFACE_STAIN_TILE_WORLD_SIZE       1.0
#define SURFACE_STAIN_NORMAL_SLICE_SIZE     0.5
#define SURFACE_STAIN_HASH_CAPACITY         16384u
#define SURFACE_STAIN_HASH_MASK             16383u
#define SURFACE_STAIN_MAX_EVENTS            1024u
#define SURFACE_STAIN_MAX_CPU_EVENTS        128u
#define SURFACE_STAIN_MAX_TILE_STAMPS       4096u
#define SURFACE_STAIN_INVALID_INDEX         0xFFFFFFFFu
#define SURFACE_STAIN_MAX_STAMPS_PER_TILE   128u
#define SURFACE_STAIN_LRU_WINDOW            64u

#define SURFACE_STAIN_KIND_NONE             0u
#define SURFACE_STAIN_KIND_BLOOD            1u
#define SURFACE_STAIN_KIND_ACID             2u
#define SURFACE_STAIN_KIND_WATER            3u
#define SURFACE_STAIN_KIND_LAVA             4u
#define SURFACE_STAIN_KIND_SCORCH           5u
#define SURFACE_STAIN_KIND_CUSTOM           6u

#define SURFACE_STAIN_OBJECT_ID_MASK        0xFFFu
#define SURFACE_STAIN_KEY_OBJ_SHIFT         19u
#define SURFACE_STAIN_EVENT_OBJ_SHIFT       8u
#define SURFACE_STAIN_PORTAL_OBJ_SHIFT      16u

#define SURFACE_STAIN_BRUSH_BLOOD           0u
#define SURFACE_STAIN_BRUSH_WATER           1u
#define SURFACE_STAIN_BRUSH_STREAK          2u
#define SURFACE_STAIN_BRUSH_SCORCH          3u

#define SURFACE_STAIN_TILE_FLAG_ACTIVE       (1u << 0)
#define SURFACE_STAIN_TILE_FLAG_NEEDS_CLEAR  (1u << 1)
#define SURFACE_STAIN_TILE_FLAG_HAS_DYNAMIC  (1u << 2)
#define SURFACE_STAIN_TILE_FLAG_PENDING_FREE (1u << 3)
#define SURFACE_STAIN_TILE_FLAG_HAS_WET      (1u << 4)
#define SURFACE_STAIN_TILE_FLAG_HAS_HEAT     (1u << 5)

// stainCounters[] indices (16 uints = 64 B)
#define SURFACE_STAIN_CNT_GPU_EVENTS         0u
#define SURFACE_STAIN_CNT_EXPANDED_STAMPS    1u
#define SURFACE_STAIN_CNT_DIRTY_TILES        2u
#define SURFACE_STAIN_CNT_LRU_CLOCK          3u
#define SURFACE_STAIN_CNT_ACTIVE_TILES       4u
#define SURFACE_STAIN_CNT_HAS_ANY_STAINS     5u
#define SURFACE_STAIN_CNT_PENDING_FREE       6u
#define SURFACE_STAIN_CNT_FRAME_SEQ          7u
#define SURFACE_STAIN_CNT_NEXT_BUMP          8u
#define SURFACE_STAIN_CNT_FREE_TOP           9u

struct ShStainHashEntry
{
    uint keyLo;
    uint keyHi;
    uint tileIndex;
    uint pad;
};

struct ShSurfaceStainEvent
{
    float4 posAndRadius;   // xyz = world meters, w = radius meters
    float4 normalAndSeed;  // xyz = unit world normal, w = asfloat(seed)
    float4 velAndKind;     // xyz = impact velocity m/s, w = asfloat(kind)
    float4 colorAndOpacity;// rgb = linear pigment color, a = pigment opacity [0..1]
    float4 surfaceProps;   // x = wetness [0..1], y = heat [0..1], z = aspect stretch, w = brush channel + 1 (0 = auto)
};

struct ShExpandedTileStamp
{
    uint4  keyAndLink;      // x = keyLo, y = keyHi, z = nextStampIndex, w = brush | ((seed & 0xFFFFu) << 8u)
    float4 centerAndInvRad; // xy = center relative to tile origin [m], zw = (1/radMajor, 1/radMinor)
    float4 axisAndSurf;     // xy = unit 2D major axis in tile UV plane, z = wetness, w = heat
    float4 colorAndOpacity; // rgb = linear pigment color, a = pigment opacity
};

struct ShStainTileMeta
{
    uint  keyLo;
    uint  keyHi;
    uint  flags;
    uint  lastUsedSeq;
    float lastDecayTime;
    uint  dirtyStampMark;
    float lastHeatDecayTime;
    uint  pad1;
};

struct ShWaterWetVolume
{
    float4 invRow0;
    float4 invRow1;
    float4 invRow2;
    float4 aabbMin; // xyz padded world AABB min, w = asfloat(count) in slot 0 or capillaryHeight in slots 1..N
    float4 aabbMax; // xyz padded world AABB max, w = wetStrength
};

struct ShTracedDecal
{
    float4 invRow0;
    float4 invRow1;
    float4 invRow2;
    float4 aabbMin; // xyz world AABB min, w = asfloat(count) in slot 0 or asfloat(albedoTexIdx) in slots 1..N
    float4 aabbMax; // xyz world AABB max, w = asfloat(packedMeta)
};

uint surfaceStainDominantAxis(const float3 n)
{
    const float3 a = abs(n);
    if (a.x >= a.y && a.x >= a.z)
    {
        return (n.x >= 0.0) ? 0u : 1u;
    }
    if (a.y >= a.x && a.y >= a.z)
    {
        return (n.y >= 0.0) ? 2u : 3u;
    }
    return (n.z >= 0.0) ? 4u : 5u;
}

void surfaceStainProjectPoint(const float3 p, const float3 n, out uint axis, out float3 uvn)
{
    axis = surfaceStainDominantAxis(n);
    if (axis <= 1u)
    {
        uvn = float3(p.y, p.z, p.x);
    }
    else if (axis <= 3u)
    {
        uvn = float3(p.x, p.z, p.y);
    }
    else
    {
        uvn = float3(p.x, p.y, p.z);
    }
}

float2 surfaceStainProjectVec2(const float3 v, uint axis)
{
    if (axis <= 1u)
    {
        return float2(v.y, v.z);
    }
    if (axis <= 3u)
    {
        return float2(v.x, v.z);
    }
    return float2(v.x, v.y);
}

uint2 surfaceStainMakeKey(int cellU, int cellV, int cellN, uint axis, uint objectId)
{
    uint2 key;
    key.x = (uint(cellU + 32768) & 0xFFFFu) | ((uint(cellV + 32768) & 0xFFFFu) << 16u);
    key.y = (uint(cellN + 32768) & 0xFFFFu)
          | ((axis & 7u) << 16u)
          | ((objectId & SURFACE_STAIN_OBJECT_ID_MASK) << SURFACE_STAIN_KEY_OBJ_SHIFT)
          | (1u << 31u);
    return key;
}

uint2 surfaceStainMakeKey(int cellU, int cellV, int cellN, uint axis)
{
    return surfaceStainMakeKey(cellU, cellV, cellN, axis, 0u);
}

uint surfaceStainUnpackObjectId(const uint portalIndexField)
{
    return (portalIndexField >> SURFACE_STAIN_PORTAL_OBJ_SHIFT) & SURFACE_STAIN_OBJECT_ID_MASK;
}

bool surfaceStainWorldToLocal(
    const float4x4 model,
    const float3 worldPos,
    const float3 worldNormal,
    const float3 worldVel,
    out float3 outLocalPos,
    out float3 outLocalNormal,
    out float3 outLocalVel)
{
    const float4x4 mt = transpose(model);
    const float3 c0 = mt[0].xyz;
    const float3 c1 = mt[1].xyz;
    const float3 c2 = mt[2].xyz;
    const float3 t  = mt[3].xyz;
    const float lenSq0 = dot(c0, c0);
    const float lenSq1 = dot(c1, c1);
    const float lenSq2 = dot(c2, c2);
    if (lenSq0 < 1e-10 || lenSq1 < 1e-10 || lenSq2 < 1e-10)
    {
        outLocalPos = worldPos;
        outLocalNormal = worldNormal;
        outLocalVel = worldVel;
        return false;
    }
    const float3 r0 = c0 * rsqrt(lenSq0);
    const float3 r1 = c1 * rsqrt(lenSq1);
    const float3 r2 = c2 * rsqrt(lenSq2);
    const float3 rel = worldPos - t;
    outLocalPos    = float3(dot(rel, r0), dot(rel, r1), dot(rel, r2));
    outLocalNormal = safeNormalize(float3(dot(worldNormal, r0), dot(worldNormal, r1), dot(worldNormal, r2)));
    outLocalVel    = float3(dot(worldVel, r0), dot(worldVel, r1), dot(worldVel, r2));
    return true;
}

uint surfaceStainHashKey(const uint2 key)
{
    uint h = key.x ^ (key.y * 0x9E3779B9u);
    h ^= h >> 16u;
    h *= 0x85EBCA6Bu;
    h ^= h >> 13u;
    h *= 0xC2B2AE35u;
    h ^= h >> 16u;
    return h & SURFACE_STAIN_HASH_MASK;
}

#if defined(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC)
bool surfaceStainCanReceive(uint instCustomIndex, uint geometryInstanceFlags, uint portalIndexField)
{
    const uint rejectMask =
        GEOM_INST_FLAG_MEDIA_TYPE_WATER |
        GEOM_INST_FLAG_MEDIA_TYPE_ACID |
        GEOM_INST_FLAG_MEDIA_TYPE_GLASS |
        GEOM_INST_FLAG_TURB_WARP |
        GEOM_INST_FLAG_PORTAL;
    if ((geometryInstanceFlags & rejectMask) != 0u)
    {
        return false;
    }

    uint dynamicMask = uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC);
#if defined(INSTANCE_CUSTOM_INDEX_FLAG_DIRECT_GEOM)
    dynamicMask |= uint(INSTANCE_CUSTOM_INDEX_FLAG_DIRECT_GEOM);
#endif
    if ((instCustomIndex & dynamicMask) != 0u)
    {
        return ((portalIndexField & uint(PORTAL_FLAG_RECEIVE_DECALS)) != 0u) ||
               ((instCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_DECALS) != 0u);
    }

    if ((geometryInstanceFlags & GEOM_INST_FLAG_IS_MOVABLE) != 0u)
    {
        return surfaceStainUnpackObjectId(portalIndexField) != 0u;
    }

    return true;
}

bool surfaceStainCanReceive(uint instCustomIndex, uint geometryInstanceFlags)
{
    return surfaceStainCanReceive(instCustomIndex, geometryInstanceFlags, 0u);
}
#endif

#if defined(DESC_SET_SURFACE_STAINS)

[[vk::binding(0, DESC_SET_SURFACE_STAINS)]] StructuredBuffer<uint> stainReadCounters;
[[vk::binding(1, DESC_SET_SURFACE_STAINS)]] StructuredBuffer<ShStainHashEntry> stainHashTable;
[[vk::binding(2, DESC_SET_SURFACE_STAINS)]] Texture2DArray<float4> stainAlbedoTex;
[[vk::binding(3, DESC_SET_SURFACE_STAINS)]] Texture2DArray<float2> stainSurfaceTex;
[[vk::binding(4, DESC_SET_SURFACE_STAINS)]] SamplerState stainSampler;
[[vk::binding(5, DESC_SET_SURFACE_STAINS)]] StructuredBuffer<ShWaterWetVolume> waterWetVolumes;
[[vk::binding(6, DESC_SET_SURFACE_STAINS)]] StructuredBuffer<ShTracedDecal> tracedDecals;

uint surfaceStainLookupTile(const uint2 key)
{
    uint slot = surfaceStainHashKey(key);
    [loop]
    for (uint probe = 0u; probe < 32u; probe++)
    {
        const ShStainHashEntry entry = stainHashTable[slot];
        if (entry.keyLo == 0u && entry.keyHi == 0u)
        {
            return SURFACE_STAIN_INVALID_INDEX;
        }
        if (entry.keyLo == key.x && entry.keyHi == key.y)
        {
            return entry.tileIndex;
        }
        slot = (slot + 1u) & SURFACE_STAIN_HASH_MASK;
    }
    return SURFACE_STAIN_INVALID_INDEX;
}

float evalWaterContactWetness(const float3 worldPos, const float3 worldN, const float3 worldUp)
{
    const ShWaterWetVolume hdr = waterWetVolumes[0];
    const uint count = asuint(hdr.aabbMin.w);
    if (count == 0u)
    {
        return 0.0;
    }

    // Offset slightly into the medium adjacent to the hit surface so thin dry back-faces
    // and flat walkway decks above a pool never bleed underwater wetness.
    const float3 probePos = worldPos + worldN * 0.018;
    if (any(probePos < hdr.aabbMin.xyz) || any(probePos > hdr.aabbMax.xyz))
    {
        return 0.0;
    }

    const float nDotUp = dot(worldN, worldUp);
    const bool allowCapillary = (nDotUp > -0.35) && (nDotUp < 0.85);
    const uint clampedCount = min(count, 256u);

    float maxWet = 0.0;
    [loop]
    for (uint i = 1u; i <= clampedCount; i++)
    {
        const ShWaterWetVolume vol = waterWetVolumes[i];
        if (any(probePos < vol.aabbMin.xyz) || any(probePos > vol.aabbMax.xyz))
        {
            continue;
        }

        const float3 p0 = float3(
            dot(vol.invRow0.xyz, probePos) + vol.invRow0.w,
            dot(vol.invRow1.xyz, probePos) + vol.invRow1.w,
            dot(vol.invRow2.xyz, probePos) + vol.invRow2.w);
        if (all(abs(p0) <= (float3)1.0002))
        {
            maxWet = max(maxWet, vol.aabbMax.w);
            if (maxWet >= 0.999)
            {
                return maxWet;
            }
            continue;
        }

        if (!allowCapillary)
        {
            continue;
        }

        const float capH = vol.aabbMin.w;
        if (capH <= 1e-4)
        {
            continue;
        }

        const float3 d = float3(
            dot(vol.invRow0.xyz, -worldUp),
            dot(vol.invRow1.xyz, -worldUp),
            dot(vol.invRow2.xyz, -worldUp));

        float tMin = 0.0;
        float tMax = capH;
        bool hit = true;
        [unroll]
        for (uint axis = 0u; axis < 3u; axis++)
        {
            const float pVal = p0[axis];
            const float dVal = d[axis];
            if (abs(dVal) < 1e-6)
            {
                if (abs(pVal) > 1.002)
                {
                    hit = false;
                }
            }
            else
            {
                const float invD = 1.0 / dVal;
                const float t0 = (-1.002 - pVal) * invD;
                const float t1 = (1.002 - pVal) * invD;
                tMin = max(tMin, min(t0, t1));
                tMax = min(tMax, max(t0, t1));
            }
        }

        if (hit && tMin <= tMax && tMin >= 0.0 && tMin <= capH)
        {
            const float wave = 0.5 + 0.5 * (
                0.60 * sin(worldPos.x * 4.7 + worldPos.y * 5.3 + worldPos.z * 1.9) +
                0.40 * cos(worldPos.x * 11.3 - worldPos.y * 9.7 + sin(worldPos.z * 3.1)));
            const float localCapH = capH * lerp(0.48, 1.0, wave);
            if (tMin < localCapH)
            {
                const float wetAbove = (1.0 - smoothstep(0.0, localCapH, tMin)) * 0.90 * vol.aabbMax.w;
                maxWet = max(maxWet, wetAbove);
            }
        }
    }
    return maxWet;
}

void applySurfaceStainSpace(
    const float3 stainPos,
    const float3 waterWorldPos,
    const float3 stainNormal,
    const float3 worldNormalGeom,
    const uint stainObjectId,
    const float mipLod,
    const bool enableWetReflections,
    inout float3 shadingNormal,
    inout float3 albedo,
    inout float metallic,
    inout float roughness,
    inout float4 subsurface,
    out float3 outStainEmission)
{
    outStainEmission = (float3)0.0;

    const bool hasDynamicStains = (stainReadCounters[SURFACE_STAIN_CNT_HAS_ANY_STAINS] != 0u);
    const bool hasWaterWet = (asuint(waterWetVolumes[0].aabbMin.w) != 0u);
    if (!hasDynamicStains && !hasWaterWet)
    {
        return;
    }

    const float3 worldN = safeNormalize(worldNormalGeom);
#if defined(DESC_SET_GLOBAL_UNIFORM)
    const float3 stainWorldUp = (dot(globalUniform.worldUpVector.xyz, globalUniform.worldUpVector.xyz) > 0.25)
        ? safeNormalize(globalUniform.worldUpVector.xyz)
        : float3(0.0, 0.0, 1.0);
#else
    const float3 stainWorldUp = float3(0.0, 0.0, 1.0);
#endif

    const float waterWet = hasWaterWet ? evalWaterContactWetness(waterWorldPos, worldN, stainWorldUp) : 0.0;

    uint tileIndex = SURFACE_STAIN_INVALID_INDEX;
    float2 tileUV = (float2)0.0;
    if (hasDynamicStains)
    {
        const float3 N = safeNormalize(stainNormal);
        const float3 biasedPos = stainPos + N * 0.002;

        uint axis = 0u;
        float3 uvn = (float3)0.0;
        surfaceStainProjectPoint(biasedPos, N, axis, uvn);

        const int cellU = int(floor(uvn.x / SURFACE_STAIN_TILE_WORLD_SIZE));
        const int cellV = int(floor(uvn.y / SURFACE_STAIN_TILE_WORLD_SIZE));
        const int cellN = int(floor(uvn.z / SURFACE_STAIN_NORMAL_SLICE_SIZE));

        const uint2 key = surfaceStainMakeKey(cellU, cellV, cellN, axis, stainObjectId);
        tileIndex = surfaceStainLookupTile(key);
        if (tileIndex < SURFACE_STAIN_MAX_TILES)
        {
            const float2 localFrac = saturate(uvn.xy / SURFACE_STAIN_TILE_WORLD_SIZE - float2(float(cellU), float(cellV)));
            tileUV =
                (float(SURFACE_STAIN_TILE_GUTTER) + localFrac * float(SURFACE_STAIN_TILE_INTERIOR)) /
                float(SURFACE_STAIN_TILE_RES);
        }
    }

    if (tileIndex >= SURFACE_STAIN_MAX_TILES && waterWet <= 0.002)
    {
        return;
    }

    const float lod = clamp(mipLod, 0.0, float(SURFACE_STAIN_MIP_COUNT - 1u));
    const float4 rawAlbedo = (tileIndex < SURFACE_STAIN_MAX_TILES)
        ? stainAlbedoTex.SampleLevel(stainSampler, float3(tileUV, float(tileIndex)), lod)
        : (float4)0.0;
    const float2 rawSurf = (tileIndex < SURFACE_STAIN_MAX_TILES)
        ? stainSurfaceTex.SampleLevel(stainSampler, float3(tileUV, float(tileIndex)), lod)
        : (float2)0.0;

    const float density = saturate(rawAlbedo.a);
    const float tileWetness = saturate(rawSurf.r);
    const float wetness = max(tileWetness, waterWet);
    const float heat = saturate(rawSurf.g);
    const float3 pigment = saturate(rawAlbedo.rgb * rawAlbedo.rgb);

    // Hard per-pixel standing-liquid boundary: never lerp roughness across a
    // bilinear wetness gradient, because intermediate roughness in (0.04, 0.78)
    // triggers wide-cone GGX + roughSpecFallback + white dielectric F0 and
    // draws a bright 360-degree grey outline around every droplet even in shadow.
    // Level-cached water contact wetness darkens stone porosity without adding
    // fake air-water mirror reflections to submerged walls.
    const float kLiquidWetnessCutoff = 0.36;
    const bool isWetLiquid = (tileWetness >= kLiquidWetnessCutoff) && (heat < 0.02);
    const float drynessColor = 1.0 - smoothstep(0.0, 0.85, wetness);
    const float drynessRough = 1.0 - smoothstep(0.04, kLiquidWetnessCutoff, tileWetness);
    const bool bloodLike = pigment.r > max(pigment.g, pigment.b) * 1.8 && heat < 0.20;
    const bool acidLike = pigment.g > max(pigment.r, pigment.b) * 1.8 && heat < 0.20;

    // Porous stone darkening applies to clear water/wicking without reversing as
    // pigmented stains (blood/acid) evaporate.
    const float porosity = smoothstep(0.06, 0.62, wetness) * (1.0 - saturate(density * 4.0)) * (1.0 - 0.50 * metallic);
    albedo *= lerp(1.0, 0.50, porosity);

    if (density > 0.002)
    {
        // Pure translucent Photoshop Multiply / Beer-Lambert filter: separate neutral
        // attenuation from chromatic absorption so pooled wet blood and acid stay
        // translucent over dark Quake stone while keeping rich pigment saturation.
        const float wallFactor = 1.0 - smoothstep(0.35, 0.70, abs(dot(worldN, stainWorldUp)));

        const float3 pigmentFloor = bloodLike
            ? float3(0.001, 0.00001, 0.00001)
            : float3(0.001, 0.001, 0.001);
        const float3 sigma = -log(max(pigment, pigmentFloor));
        const float sigmaMin = min(sigma.r, min(sigma.g, sigma.b));
        const float poolT = 1.0 - exp(-density * 2.2);
        const float neutralScale = bloodLike
            ? lerp(0.30, 0.245, wallFactor)
            : (acidLike ? 0.30 : 0.45);
        const float chromaScale = bloodLike ? 2.60 : (acidLike ? 1.45 : 1.10);
        const float3 transmittance = exp(
            -sigmaMin * (poolT * neutralScale) -
            (sigma - sigmaMin) * (poolT * chromaScale));

        // Shift heavily covered base hues toward max-channel neutral so Blood stays rich
        // scarlet-crimson on dark bricks and Acid stays visibly dark olive-green even under
        // orange torchlight, while keeping 100% of brick-to-mortar luminance contrast ratio.
        float3 multiplyBase = albedo;
        if (bloodLike || acidLike)
        {
            const float maxC = max(albedo.r, max(albedo.g, albedo.b));
            multiplyBase = lerp(albedo, (float3)maxC, saturate(density * 0.75));
        }

        // Monotonic oxidation/coagulation darkening as moisture evaporates:
        // coagulated blood dries toward almost-black pure dark red; dried acid toward
        // almost-black scorched olive. Purely multiplicative so stone texture survives.
        const float dryStrength = drynessColor * (1.0 - exp(-density * 2.8));
        float3 dryMult = (float3)1.0;
        if (bloodLike)
        {
            dryMult = lerp((float3)1.0, float3(0.14, 0.0, 0.0), dryStrength);
        }
        else if (acidLike)
        {
            dryMult = lerp((float3)1.0, float3(0.16, 0.13, 0.11), dryStrength);
        }
        else
        {
            const float coolFactor = 1.0 - smoothstep(0.0, 0.25, heat);
            dryMult = lerp((float3)1.0, (float3)0.80, dryStrength * coolFactor);
        }

        albedo = multiplyBase * transmittance * dryMult;
        // The liquid/stain is dielectric. Keeping the stone's metallic tint at
        // thin edges made a bright metal-like ring around every droplet.
        metallic = min(metallic, 0.02);
    }

    if (enableWetReflections && isWetLiquid && !bloodLike)
    {
        // Calm, razor-sharp mirror dielectric liquid pool with exact optically flat normal.
        metallic = 0.0;
        const float liquidRoughness = lerp(0.006, 0.009, saturate(density));
        roughness = min(roughness, liquidRoughness);
        shadingNormal = worldN;
    }
    else if (bloodLike && density > 0.002)
    {
        // Blood reflections temporarily disabled (matte dielectric).
        metallic = 0.0;
        roughness = max(roughness, 0.88);
    }
    else if (drynessRough > 0.001 && density > 0.002)
    {
        // Dry crust loses the liquid sheen completely and becomes matte.
        const float dryWeight = drynessRough * saturate(density * 1.5);
        metallic = lerp(metallic, 0.0, dryWeight);
        roughness = lerp(roughness, max(roughness, 0.90), dryWeight);
    }

    // Red blood / green acid transmissive glow when wet; fades out completely on
    // dried stains so coagulated blood/acid stays truly dark and near-black.
    if ((bloodLike || acidLike) && density > 0.01)
    {
        const float sssMask = saturate(density * 0.45 * smoothstep(0.10, 0.70, wetness));
        if (sssMask > 0.001)
        {
            const float3 sssMfp = bloodLike
                ? float3(0.045, 0.0, 0.0) * (0.5 + 0.8 * density)
                : float3(0.004, 0.035, 0.002) * (0.5 + 0.8 * density);
            if (subsurface.a <= 0.0)
            {
                subsurface = float4(sssMfp, sssMask);
            }
            else
            {
                const float combinedMask = max(subsurface.a, sssMask);
                subsurface.rgb = lerp(subsurface.rgb, sssMfp, sssMask / max(combinedMask, 1e-5));
                subsurface.a = combinedMask;
            }
        }
    }

    if (heat > 0.004)
    {
        const float3 wp = stainPos * 10.0;
        const float crustWave = 0.5 + 0.5 * (
            0.55 * sin(wp.x * 1.3 + wp.y * 1.7 + sin(wp.z * 2.1)) +
            0.45 * cos(wp.y * 2.9 - wp.z * 1.9 + sin(wp.x * 2.4)));
        const float effectiveHeat = saturate(heat * lerp(0.88, 1.06, smoothstep(0.15, 0.85, crustWave)));
        outStainEmission = liquidLavaScreenEmission(effectiveHeat);
    }
}

void applySurfaceStain(
    const float3 worldPos,
    const float3 normalGeom,
    const uint instCustomIndex,
    const uint geometryInstanceFlags,
    const float mipLod,
    const bool enableWetReflections,
    inout float3 shadingNormal,
    inout float3 albedo,
    inout float metallic,
    inout float roughness,
    inout float4 subsurface,
    out float3 outStainEmission)
{
    outStainEmission = (float3)0.0;

    const bool hasDynamicStains = (stainReadCounters[SURFACE_STAIN_CNT_HAS_ANY_STAINS] != 0u);
    if (!hasDynamicStains)
    {
        const ShWaterWetVolume wetHdr = waterWetVolumes[0];
        if (asuint(wetHdr.aabbMin.w) == 0u)
        {
            return;
        }
        const float3 probePos = worldPos + normalGeom * 0.018;
        if (any(probePos < wetHdr.aabbMin.xyz) || any(probePos > wetHdr.aabbMax.xyz))
        {
            return;
        }
    }

    if (!surfaceStainCanReceive(instCustomIndex, geometryInstanceFlags, 0u))
    {
        return;
    }

    applySurfaceStainSpace(
        worldPos, worldPos, normalGeom, normalGeom, 0u, mipLod, enableWetReflections,
        shadingNormal, albedo, metallic, roughness, subsurface, outStainEmission);
}

#if defined(DESC_SET_VERTEX_DATA)
void applySurfaceStainForPayload(
    const ShPayload payload,
    const float3 worldPos,
    const float3 normalGeom,
    const uint instCustomIndex,
    const uint geometryInstanceFlags,
    const float mipLod,
    const bool enableWetReflections,
    inout float3 shadingNormal,
    inout float3 albedo,
    inout float metallic,
    inout float roughness,
    inout float4 subsurface,
    out float3 outStainEmission)
{
    outStainEmission = (float3)0.0;

    const bool hasDynamicStains = (stainReadCounters[SURFACE_STAIN_CNT_HAS_ANY_STAINS] != 0u);
    if (!hasDynamicStains)
    {
        const ShWaterWetVolume wetHdr = waterWetVolumes[0];
        if (asuint(wetHdr.aabbMin.w) == 0u)
        {
            return;
        }
        const float3 probePos = worldPos + normalGeom * 0.018;
        if (any(probePos < wetHdr.aabbMin.xyz) || any(probePos > wetHdr.aabbMax.xyz))
        {
            return;
        }
    }

    const bool isDynamic = (instCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC) == INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC;
    const bool isMovable = (geometryInstanceFlags & GEOM_INST_FLAG_IS_MOVABLE) != 0u;
    if (!isDynamic && !isMovable)
    {
        if (!surfaceStainCanReceive(instCustomIndex, geometryInstanceFlags, 0u))
        {
            return;
        }
        applySurfaceStainSpace(
            worldPos, worldPos, normalGeom, normalGeom, 0u, mipLod, enableWetReflections,
            shadingNormal, albedo, metallic, roughness, subsurface, outStainEmission);
        return;
    }

    int instanceId, rawCustomIndex;
    int geomIndex, primIndex;
    unpackInstanceIdAndCustomIndex(payload.instIdAndIndex, instanceId, rawCustomIndex);
    unpackGeometryAndPrimitiveIndex(payload.geomAndPrimIndex, geomIndex, primIndex);
    const int globalGeomIdx = getGeometryIndex(instanceId, rawCustomIndex, geomIndex);
    const ShGeometryInstance inst = geometryInstances[globalGeomIdx];

    if (!surfaceStainCanReceive(instCustomIndex, geometryInstanceFlags, inst.portalIndex))
    {
        return;
    }

    const uint stainObjectId = surfaceStainUnpackObjectId(inst.portalIndex);
    if (stainObjectId == 0u)
    {
        applySurfaceStainSpace(
            worldPos, worldPos, normalGeom, normalGeom, 0u, mipLod, enableWetReflections,
            shadingNormal, albedo, metallic, roughness, subsurface, outStainEmission);
        return;
    }

    float3 localPos;
    float3 localNormal;
    float3 unusedVel;
    if (!surfaceStainWorldToLocal(
            inst.model, worldPos, normalGeom, (float3)0.0, localPos, localNormal, unusedVel))
    {
        return;
    }

    applySurfaceStainSpace(
        localPos, worldPos, localNormal, normalGeom, stainObjectId, mipLod, enableWetReflections,
        shadingNormal, albedo, metallic, roughness, subsurface, outStainEmission);
}
#endif

#if defined(DESC_SET_TEXTURES) && defined(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC)
void applyTracedDecals(
    const float3 worldPos,
    const uint instCustomIdx,
    const uint geometryInstanceFlags,
    const float mipLod,
    inout float3 albedo,
    out float3 outDecalEmission)
{
    outDecalEmission = (float3)0.0;

    if ((instCustomIdx & (INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON | INSTANCE_CUSTOM_INDEX_FLAG_SKY)) != 0u)
    {
        return;
    }

    const uint rejectMask =
        GEOM_INST_FLAG_MEDIA_TYPE_WATER |
        GEOM_INST_FLAG_MEDIA_TYPE_ACID |
        GEOM_INST_FLAG_MEDIA_TYPE_GLASS |
        GEOM_INST_FLAG_TURB_WARP |
        GEOM_INST_FLAG_PORTAL;
    if ((geometryInstanceFlags & rejectMask) != 0u)
    {
        return;
    }

    const ShTracedDecal hdr = tracedDecals[0];
    const uint count = asuint(hdr.aabbMin.w);
    if (count == 0u)
    {
        return;
    }

    if (any(worldPos < hdr.aabbMin.xyz) || any(worldPos > hdr.aabbMax.xyz))
    {
        return;
    }

    const bool isDynamic = (instCustomIdx & INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC) != 0u;
    const bool receivesWorldDecals = (instCustomIdx & INSTANCE_CUSTOM_INDEX_FLAG_DECALS) != 0u;
    const float clampedLod = clamp(mipLod, 0.0, 2.0);
    const uint clampedCount = min(count, 1024u);

    [loop]
    for (uint i = 1u; i <= clampedCount; i++)
    {
        const ShTracedDecal decal = tracedDecals[i];
        if (any(worldPos < decal.aabbMin.xyz) || any(worldPos > decal.aabbMax.xyz))
        {
            continue;
        }

        const uint meta = asuint(decal.aabbMax.w);
        const bool dynamicOnly = (meta & 0x80000000u) != 0u;
        const bool blockedBySurface = dynamicOnly
            ? (!isDynamic || receivesWorldDecals)
            : (isDynamic && !receivesWorldDecals);
        if (blockedBySurface)
        {
            continue;
        }

        const float3 localPos = float3(
            dot(decal.invRow0.xyz, worldPos) + decal.invRow0.w,
            dot(decal.invRow1.xyz, worldPos) + decal.invRow1.w,
            dot(decal.invRow2.xyz, worldPos) + decal.invRow2.w);
        if (any(abs(localPos) > (float3)0.5))
        {
            continue;
        }

        const float2 texCoord = localPos.xy + 0.5;
        const uint packedOpacity = meta & 0xFFFFu;
        const uint packedHeat    = (meta >> 16u) & 0x7FFFu;
        const float opacity      = packedOpacity != 0u ? saturate(float(packedOpacity) / 65535.0) : 1.0;
        const float heat         = saturate(float(packedHeat) / 32767.0);

        const uint texIdx = asuint(decal.aabbMin.w);
        const float4 decalAlbedo = getTextureSampleLod(texIdx, texCoord, clampedLod);
        const float rawAlpha = decalAlbedo.a;
        const float alpha = rawAlpha * opacity;
        if (alpha <= 1e-4)
        {
            continue;
        }

        albedo = lerp(albedo, decalAlbedo.rgb, alpha);

        if (heat > 1e-4)
        {
            const float coreMask  = saturate((rawAlpha - 0.30) / 0.66);
            const float localHeat = heat * pow(coreMask, 0.70) * opacity;
            if (localHeat > 1e-4)
            {
                const float t1 = saturate(localHeat / 0.40);
                const float t2 = saturate((localHeat - 0.40) / 0.35);
                const float t3 = saturate((localHeat - 0.75) / 0.25);

                const float3 cDark   = float3(0.0,  0.0,   0.0);
                const float3 cCherry = float3(0.36, 0.016, 0.001);
                const float3 cMolten = float3(1.15, 0.22,  0.014);
                const float3 cHot    = float3(1.85, 0.68,  0.15);

                float3 emisColor = lerp(cDark, cCherry, t1 * t1);
                emisColor = lerp(emisColor, cMolten, t2);
                emisColor = lerp(emisColor, cHot, t3 * t3);
                outDecalEmission = max(outDecalEmission, emisColor);
            }
        }
    }
}
#endif

#endif // DESC_SET_SURFACE_STAINS

#endif // SURFACE_STAINS_HLSLI_
