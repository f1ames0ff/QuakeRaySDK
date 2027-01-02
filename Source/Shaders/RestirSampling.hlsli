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
// The direct-light ReSTIR reservoir math, split over the two dispatches of the direct pass:
//
//   1. RtRaygenDirectInitial.rgen: streams the frame's candidates (the world-grid cell when the
//      grid is available, the cluster lists / global light array otherwise, plus the sun as one
//      deterministic candidate), shadow-tests the canonical winner BEFORE any reuse (an occluded
//      canonical keeps its confidence but loses its weight), merges the previous frame's final
//      reservoir at the reprojected pixel and writes the result to the intermediate slot.
//   2. RtRaygenDirect.rgen: merges two frame-rotated spatial neighbours from the CURRENT frame's
//      intermediate slot, traces the winner (reusing the canonical test when the winner is the
//      canonical light, so the common case costs one ray per pixel), shades it and writes the
//      final slot that the next frame reuses temporally.
//
// Every merge is Wyman 2023 confidence-weighted Pairwise MIS. The two slots are fixed, so neither
// dispatch reads a slot it writes: pass 1 reads slot 0 (the previous frame) and writes slot 1,
// pass 2 reads slot 1 and writes slot 0 after a UAV barrier.
//
// Previous-frame light indices are remapped through lightSources_Index_PrevToCur so spawning or
// despawning dynamic lights never shifts cached light slots by a frame; the sun keeps its fixed
// slot LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET.

#ifndef RESTIR_SAMPLING_HLSLI_
#define RESTIR_SAMPLING_HLSLI_

#include "GlobalLightSampling.hlsli"
#include "Restir.hlsli"

#define Q2_RNG_RESTIR_TEMPORAL 600
#define Q2_RNG_RESTIR_SPATIAL_BASE 608
#define Q2_RNG_RESTIR_SUN 616
#define Q2_RESTIR_SPATIAL_TAPS 2u
#define Q2_RESTIR_SPATIAL_STEP 2
#define Q2_DIRECT_MAX_SPHERE_SOLID_ANGLE (2.0 * M_PI)
#define Q2_RESTIR_REPLAY_FALLBACK 0u
#define Q2_RESTIR_REPLAY_OK       1u
#define Q2_RESTIR_REPLAY_OCCLUDED 2u

// The two fixed reservoir slots.
#define Q2_RESTIR_SLOT_FINAL        0u
#define Q2_RESTIR_SLOT_INTERMEDIATE 1u

// The intermediate slot packs what pass 2 needs about its own pixel into the upper bits of
// sampleCount: an auxiliary light index (15 bits: either the canonical light or a ray-proven
// occluded light when Q2_RESTIR_FLAG_AUX_IS_OCCLUDED is set), whether pass 1 traced it fully
// visible or fully occluded, whether the canonical light still sits in reservoir.lightIndex, and
// the gradient-replay routing. The final slot uses bit 31 + bits 16..30 to persist a ray-proven
// occluded light index across frames without growing the 16-byte reservoir. Readers mask count.
#define Q2_RESTIR_COUNT_MASK          0xFFu
#define Q2_RESTIR_FLAG_CANON_VISIBLE  (1u << 8)
#define Q2_RESTIR_FLAG_CANON_OCCLUDED (1u << 9)
#define Q2_RESTIR_FLAG_NO_SPATIAL     (1u << 10)
#define Q2_RESTIR_FLAG_STORE_EMPTY    (1u << 11)
#define Q2_RESTIR_FLAG_CANON_IN_RES   (1u << 12)
#define Q2_RESTIR_FLAG_AUX_IS_OCCLUDED (1u << 13)
#define Q2_RESTIR_FLAG_CANON_TINTED   (1u << 14)
#define Q2_RESTIR_FLAG_MASK           0xFF00u
#define Q2_RESTIR_CANON_SHIFT         16u
#define Q2_RESTIR_CANON_MASK          0x7FFFu
#define Q2_RESTIR_FINAL_HAS_OCC_BIT   (1u << 31)

#define Q2_RESTIR_MAX_OCC_HINTS         5u
#define Q2_RESTIR_MAX_VIS_HINTS         5u
#define Q2_RESTIR_VIS_UMBRA_WEIGHT      0.002
#define Q2_RESTIR_VIS_PENUMBRA_WEIGHT   0.30
#define Q2_RESTIR_VIS_SCREEN_OCC_WEIGHT 0.05
#define Q2_RESTIR_OCC_PREFIX_PROB       0.03
#define Q2_RESTIR_TOP_SLOTS             8u
#define Q2_RESTIR_TOP_SCAN_LIMIT        16u

// Distance of the stand-in sphere the sun's selection weight is evaluated against: far enough
// that the direction is constant over a surface, near enough to stay well inside float range.
#define Q2_RESTIR_SUN_PROXY_DISTANCE 1024.0

struct Q2RestirShadeParams
{
    float3 position;
    float3 normal;
    float3 normalGeom;
    bool   allowBackFace;
    float3 toViewerDir;
    float3 reflectDir;
    float  baseAlpha;
    float  phongExp;
    float  phongScale;
    float  phongWeight;
    uint   cluster;
};

void q2ApplyDirectLightSolidAngleCap(const uint lightIndex, inout LightSample light)
{
    const uint lightType = lightSources[lightIndex].lightType;
    if (lightType == LIGHT_TYPE_SPHERE || lightType == LIGHT_TYPE_SPOT)
    {
        light.dw = min(light.dw, Q2_DIRECT_MAX_SPHERE_SOLID_ANGLE);
    }
    else if (lightType == LIGHT_TYPE_TRIANGLE ||
             lightType == LIGHT_TYPE_TEXTURED_AREA ||
             lightType == LIGHT_TYPE_DTAL_GROUP)
    {
        float lightArea = 1.0;
        if (lightType == LIGHT_TYPE_TEXTURED_AREA)
        {
            lightArea = lightSources[lightIndex].data_7.w;
        }
        else if (lightType == LIGHT_TYPE_DTAL_GROUP)
        {
            lightArea = lightSources[lightIndex].data_1.y;
        }
        else
        {
            lightArea = length(float3(lightSources[lightIndex].data_0.w,
                                      lightSources[lightIndex].data_1.w,
                                      lightSources[lightIndex].data_2.w)) * 0.5;
        }
        light.dw = q2CapAreaLightSolidAngle(lightArea, light.dw);
    }
}

uint q2RestirPixelIndex(const int2 pix, const uint2 resolution)
{
    const uint x = min(uint(max(pix.x, 0)), resolution.x - 1u);
    const uint y = min(uint(max(pix.y, 0)), resolution.y - 1u);
    return y * resolution.x + x;
}

uint2 q2RestirResolution()
{
    return uint2(uint(globalUniform.renderWidth), uint(globalUniform.renderHeight));
}

uint q2RestirSlotIndex(const uint slot, const int2 pix, const uint2 resolution)
{
    return slot * (resolution.x * resolution.y) + q2RestirPixelIndex(pix, resolution);
}

int2 q2RestirSpatialOffset(const uint tap, const bool singleTap)
{
    const uint rotatedTap = singleTap
        ? (globalUniform.frameId & 3u)
        : ((tap + ((globalUniform.frameId & 1u) * 2u)) & 3u);
    if (rotatedTap == 0u)
    {
        return int2(Q2_RESTIR_SPATIAL_STEP, 0);
    }
    if (rotatedTap == 1u)
    {
        return int2(-Q2_RESTIR_SPATIAL_STEP, 0);
    }
    if (rotatedTap == 2u)
    {
        return int2(0, Q2_RESTIR_SPATIAL_STEP);
    }

    return int2(0, -Q2_RESTIR_SPATIAL_STEP);
}

ShRestirReservoir q2RestirMakeEmpty()
{
    ShRestirReservoir empty;
    empty.lightIndex = uint(LIGHT_INDEX_NONE);
    empty.sampleCount = 0u;
    empty.weightSum = 0.0;
    empty.selectedTarget = 0.0;
    return empty;
}

void q2RestirStoreSlot(const uint slot, const int2 pix, const ShRestirReservoir reservoir)
{
    const uint2 resolution = q2RestirResolution();

    if (resolution.x == 0u || resolution.y == 0u)
    {
        return;
    }

    restirReservoirs[q2RestirSlotIndex(slot, pix, resolution)] = reservoir;
}

void q2RestirStoreFinal(const int2 pix, ShRestirReservoir reservoir, const uint occludedLight)
{
    const uint2 resolution = q2RestirResolution();
    if (resolution.x == 0u || resolution.y == 0u)
    {
        return;
    }

    q2RestirClampSamples(reservoir, Q2_RESTIR_COUNT_MASK);
    const bool validOcc = (occludedLight < 4096u) &&
        (!q2RestirIsUsable(reservoir) || q2RestirLightId(reservoir.lightIndex) != occludedLight);
    reservoir.sampleCount = (reservoir.sampleCount & Q2_RESTIR_COUNT_MASK) |
        (validOcc ? (Q2_RESTIR_FINAL_HAS_OCC_BIT |
                     ((occludedLight & Q2_RESTIR_CANON_MASK) << Q2_RESTIR_CANON_SHIFT))
                  : 0u);
    q2RestirStoreSlot(Q2_RESTIR_SLOT_FINAL, pix, reservoir);
}

ShRestirReservoir q2RestirLoadFinal(const int2 pix, const uint2 resolution, out uint outOccludedLight)
{
    ShRestirReservoir reservoir = restirReservoirs[q2RestirSlotIndex(Q2_RESTIR_SLOT_FINAL, pix, resolution)];
    const bool hasOcc = (reservoir.sampleCount & Q2_RESTIR_FINAL_HAS_OCC_BIT) != 0u;
    outOccludedLight = hasOcc
        ? ((reservoir.sampleCount >> Q2_RESTIR_CANON_SHIFT) & Q2_RESTIR_CANON_MASK)
        : uint(LIGHT_INDEX_NONE);
    reservoir.sampleCount &= Q2_RESTIR_COUNT_MASK;
    return reservoir;
}

void q2RestirStore(const int2 pix, const ShRestirReservoir reservoir)
{
    q2RestirStoreFinal(pix, reservoir, uint(LIGHT_INDEX_NONE));
}

void q2RestirStoreEmpty(const int2 pix)
{
    q2RestirStoreSlot(Q2_RESTIR_SLOT_FINAL, pix, q2RestirMakeEmpty());
}

uint q2RestirPackCanonTint16(const float3 tint)
{
    const float3 c = saturate(tint);
    const uint r5 = min(uint(round(c.r * 31.0)), 31u);
    const uint g6 = min(uint(round(c.g * 63.0)), 63u);
    const uint b5 = min(uint(round(c.b * 31.0)), 31u);
    return (r5 << 11u) | (g6 << 5u) | b5;
}

float3 q2RestirUnpackCanonTint16(const uint packed16)
{
    return float3(
        float((packed16 >> 11u) & 0x1Fu) / 31.0,
        float((packed16 >> 5u) & 0x3Fu) / 63.0,
        float(packed16 & 0x1Fu) / 31.0);
}

void q2RestirStoreIntermediateEx(const int2 pix, ShRestirReservoir reservoir, uint flags,
                                 const uint canonicalLight, const uint occludedLight,
                                 const float3 canonTint)
{
    q2RestirClampSamples(reservoir, Q2_RESTIR_COUNT_MASK);
    uint auxLight = canonicalLight;
    if ((flags & Q2_RESTIR_FLAG_CANON_OCCLUDED) != 0u)
    {
        if (occludedLight < 4096u)
        {
            auxLight = occludedLight;
            flags |= Q2_RESTIR_FLAG_AUX_IS_OCCLUDED;
        }
        else
        {
            auxLight = canonicalLight;
        }
    }
    else if (occludedLight < 4096u)
    {
        auxLight = occludedLight;
        flags |= Q2_RESTIR_FLAG_AUX_IS_OCCLUDED;
    }

    reservoir.sampleCount = (reservoir.sampleCount & Q2_RESTIR_COUNT_MASK) |
                            (flags & Q2_RESTIR_FLAG_MASK) |
                            (min(auxLight, Q2_RESTIR_CANON_MASK) << Q2_RESTIR_CANON_SHIFT);
    if ((flags & Q2_RESTIR_FLAG_CANON_TINTED) != 0u)
    {
        const uint safeLight = q2RestirLightId(reservoir.lightIndex);
        reservoir.lightIndex = (q2RestirPackCanonTint16(canonTint) << 16u) | safeLight;
    }
    q2RestirStoreSlot(Q2_RESTIR_SLOT_INTERMEDIATE, pix, reservoir);
}

void q2RestirStoreIntermediateEx(const int2 pix, ShRestirReservoir reservoir, uint flags,
                                 const uint canonicalLight, const uint occludedLight)
{
    q2RestirStoreIntermediateEx(pix, reservoir, flags, canonicalLight, occludedLight, (float3)0.0);
}

void q2RestirStoreIntermediate(const int2 pix, ShRestirReservoir reservoir, const uint flags,
                               const uint canonicalLight)
{
    q2RestirStoreIntermediateEx(pix, reservoir, flags, canonicalLight, uint(LIGHT_INDEX_NONE),
                                (float3)0.0);
}

ShRestirReservoir q2RestirLoadIntermediateEx(const int2 pix, out uint flags, out uint canonicalLight,
                                             out uint occludedLight, out float3 canonTint)
{
    const uint2 resolution = q2RestirResolution();
    ShRestirReservoir reservoir = restirReservoirs[q2RestirSlotIndex(Q2_RESTIR_SLOT_INTERMEDIATE, pix, resolution)];
    flags = reservoir.sampleCount & Q2_RESTIR_FLAG_MASK;
    const uint auxLight = (reservoir.sampleCount >> Q2_RESTIR_CANON_SHIFT) & Q2_RESTIR_CANON_MASK;
    reservoir.sampleCount &= Q2_RESTIR_COUNT_MASK;

    occludedLight = ((flags & Q2_RESTIR_FLAG_AUX_IS_OCCLUDED) != 0u && auxLight < 4096u)
        ? auxLight
        : uint(LIGHT_INDEX_NONE);

    if ((flags & Q2_RESTIR_FLAG_CANON_IN_RES) != 0u)
    {
        canonicalLight = q2RestirLightId(reservoir.lightIndex);
    }
    else if ((flags & Q2_RESTIR_FLAG_CANON_OCCLUDED) != 0u ||
             (flags & Q2_RESTIR_FLAG_AUX_IS_OCCLUDED) == 0u)
    {
        canonicalLight = auxLight;
    }
    else
    {
        canonicalLight = uint(LIGHT_INDEX_NONE);
    }

    if ((flags & Q2_RESTIR_FLAG_CANON_TINTED) != 0u)
    {
        canonTint = q2RestirUnpackCanonTint16(reservoir.lightIndex >> 16u);
        reservoir.lightIndex = q2RestirLightId(reservoir.lightIndex);
    }
    else
    {
        canonTint = (float3)0.0;
    }
    return reservoir;
}

ShRestirReservoir q2RestirLoadIntermediateEx(const int2 pix, out uint flags, out uint canonicalLight,
                                             out uint occludedLight)
{
    float3 unusedTint;
    return q2RestirLoadIntermediateEx(pix, flags, canonicalLight, occludedLight, unusedTint);
}

ShRestirReservoir q2RestirLoadIntermediate(const int2 pix, out uint flags, out uint canonicalLight)
{
    uint unusedOccluded;
    float3 unusedTint;
    return q2RestirLoadIntermediateEx(pix, flags, canonicalLight, unusedOccluded, unusedTint);
}

bool q2RestirSurfaceMatches(const Surface previous, const Surface current, const bool isSplitSurface)
{
    const uint curFirstPerson = current.instCustomIndex & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON);
    const uint prevFirstPerson = previous.instCustomIndex & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON);
    if (curFirstPerson != prevFirstPerson)
    {
        return false;
    }

    const bool isDynamic =
        ((current.instCustomIndex & uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC)) != 0u) &&
        ((previous.instCustomIndex & uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC)) != 0u);
    const bool isMovable =
        ((current.instCustomIndex & SURFACE_FLAG_MOVABLE) != 0u) &&
        ((previous.instCustomIndex & SURFACE_FLAG_MOVABLE) != 0u);
    const bool isMoving = isDynamic || isMovable;
    const float3 delta = previous.position - current.position;
    const float distanceToCamera = length(current.position - globalUniform.cameraPosition.xyz);
    const float tolerance = isSplitSurface
        ? (0.35 + 0.05 * distanceToCamera)
        : (isMoving ? (0.08 + 0.005 * distanceToCamera) : (0.05 + 0.002 * distanceToCamera));

    if (!q2RestirIsFinite(tolerance) || dot(delta, delta) > tolerance * tolerance)
    {
        return false;
    }

    const float previousLengthSq = dot(previous.normalGeom, previous.normalGeom);
    const float currentLengthSq = dot(current.normalGeom, current.normalGeom);

    if (!(previousLengthSq > 1e-8) || !(currentLengthSq > 1e-8))
    {
        return false;
    }

    const float3 prevGeomN = previous.normalGeom * rsqrt(previousLengthSq);
    const float3 curGeomN = current.normalGeom * rsqrt(currentLengthSq);
    const float minGeomDot = (isSplitSurface || isMoving) ? 0.75 : 0.9;
    if (dot(prevGeomN, curGeomN) <= minGeomDot)
    {
        return false;
    }

    const float planeTolerance = isSplitSurface
        ? (0.06 + 0.01 * distanceToCamera)
        : (isMoving ? (0.04 + 0.004 * distanceToCamera) : (0.02 + 0.002 * distanceToCamera));
    if (abs(dot(delta, curGeomN)) > planeTolerance)
    {
        return false;
    }

    const float prevShadLenSq = dot(previous.normal, previous.normal);
    const float curShadLenSq = dot(current.normal, current.normal);
    if (!(prevShadLenSq > 1e-8) || !(curShadLenSq > 1e-8))
    {
        return false;
    }

    const float minShadDot = (isSplitSurface || isMoving) ? 0.70 : 0.9;
    return dot(previous.normal * rsqrt(prevShadLenSq),
               current.normal * rsqrt(curShadLenSq)) > minShadDot;
}

float q2RestirTarget(const ShLightEncoded encoded, const float3 p, const float3 n,
                     const float3 V, const float phongExp, const float phongScale,
                     const float phongWeight)
{
    if (encoded.lightType == LIGHT_TYPE_DIRECTIONAL)
    {
        return 0.0;
    }

    const float mass = min(q2LightSelectionMass(encoded, p, n, V, phongExp, phongScale, phongWeight),
                           2.0 * M_PI);
    if (!(mass > 0.0))
    {
        return 0.0;
    }

    return mass * max(getLuminance(encoded.color), 0.0);
}

float q2EvalProjectedAreaMaskGate(const TexturedAreaLight l, const float reach,
                                  const Q2RestirShadeParams params)
{
    const float3 center = getTexturedAreaLightCenter(l);
    const float3 centerToSurf = params.position - center;
    const float h = dot(l.normal, centerToSurf);
    if (!(h > 1e-4))
    {
        return 0.0;
    }

    const int verts = clamp(l.numVerts, 1, MAX_TEXTURED_AREA_LIGHT_VERTS);
    if (verts < 3)
    {
        return 0.0;
    }

    float3 uAxis = l.A - l.normal * dot(l.A, l.normal);
    const float uLen2 = dot(uAxis, uAxis);
    if (uLen2 > 1e-10)
    {
        uAxis *= rsqrt(uLen2);
    }
    else
    {
        uAxis = getColumn(getONB(l.normal), 0);
    }
    const float3 vAxis = normalize(cross(l.normal, uAxis));

    float2 poly2D[MAX_TEXTURED_AREA_LIGHT_VERTS];
    float maxRadiusSq = 0.0;
    for (int i = 0; i < MAX_TEXTURED_AREA_LIGHT_VERTS; i++)
    {
        if (i >= verts)
        {
            break;
        }
        const float3 cornerOffset = texturedAreaLightWorldPos(l, l.uvVerts[i]) - center;
        const float2 p2 = float2(dot(cornerOffset, uAxis), dot(cornerOffset, vAxis));
        poly2D[i] = p2;
        maxRadiusSq = max(maxRadiusSq, dot(p2, p2));
    }

    const float maskRadius = sqrt(maxRadiusSq);
    if (!(maskRadius > 2.5e-6))
    {
        return 0.0;
    }

    const float angleOuter = max(acos(clamp(l.coneCosOuter, 0.001, 1.0)), 1e-3);
    const float angleInner = max(acos(clamp(l.coneCosInner, 0.001, 1.0)), 1e-3);
    const float softRatio = clamp((angleOuter - angleInner) / angleOuter, 0.0, 1.0);
    const float maskLod = softRatio * 8.0;
    const float focal = maskRadius / tan(angleOuter);
    const float hApex = h + focal;
    const float3 tangentOffset = centerToSurf - l.normal * h;
    const float2 proj2D = float2(dot(tangentOffset, uAxis), dot(tangentOffset, vAxis)) * (focal / hApex);
    if (dot(proj2D, proj2D) > maxRadiusSq)
    {
        return 0.0;
    }

    const float spotlight = evalProjectedPolygonSpotFactor(poly2D, verts, proj2D, softRatio);
    if (!(spotlight > 0.0))
    {
        return 0.0;
    }

    const float3 pos = center + tangentOffset * (focal / hApex);
    if (!params.allowBackFace && dot(params.normalGeom, pos - params.position) <= 1e-4)
    {
        return 0.0;
    }

    const DirectionAndLength lightToSurf = calcDirectionAndLength(pos, params.position);
    if (!(dot(params.normal, -lightToSurf.dir) > 1e-4) ||
        !(q2EvalReachWindow(lightToSurf.len, reach) > 0.0))
    {
        return 0.0;
    }

    const float3 rel = pos - l.C;
    const float a11 = dot(l.A, l.A);
    const float a12 = dot(l.A, l.B);
    const float a22 = dot(l.B, l.B);
    const float b1 = dot(l.A, rel);
    const float b2 = dot(l.B, rel);
    const float det = a11 * a22 - a12 * a12;
    if (!(abs(det) > 1e-12))
    {
        return 0.0;
    }

    const float2 uv = float2(b1 * a22 - b2 * a12, b2 * a11 - b1 * a12) / det;
    const uint textureIndex = asuint(l.textureIndex);
    if (textureIndex == 0u)
    {
        return (l.meanEmiss > 1e-6) ? spotlight : 0.0;
    }

    const float mask = getTextureSampleLod(textureIndex, uv, maskLod).b;
    if (!(mask > 1e-4))
    {
        return 0.0;
    }
    return saturate(mask / max(l.meanEmiss, 0.05)) * spotlight;
}

float q2RestirDtalGroupMemberMass(const ShLightEncoded encoded, const Q2RestirShadeParams params)
{
    const DtalGroupLight g = decodeAsDtalGroupLight(encoded);
    if (g.memberCount == 0u || !(g.reach > 0.0))
    {
        return 0.0;
    }

    const float radius = max(g.boundsRadius, 0.05);
    const float groupDist = length(params.position - g.center);
    if (groupDist > g.reach + radius)
    {
        return 0.0;
    }

    const float normalSpread = saturate(encoded.data_7.w);
    const float gnLenSq = dot(g.normal, g.normal);
    const bool hasGroupDir = (normalSpread < 0.999 && gnLenSq > 1e-6);
    const float3 groupUnitN = hasGroupDir ? (g.normal * rsqrt(gnLenSq)) : float3(0.0, 0.0, 1.0);
    const float geomSin = hasGroupDir
        ? saturate(sqrt(max(1.0 - square(dot(params.normalGeom, groupUnitN)), 0.0)) + normalSpread)
        : 1.0;
    if (!params.allowBackFace && dot(params.normalGeom, g.center - params.position) + radius * geomSin <= 1e-4)
    {
        return 0.0;
    }

    const bool isStrided = (g.memberCount > 16u);
    const uint stepCount = isStrided ? 16u : g.memberCount;
    const bool isProjector = (g.projector > 0.5);
    float massSum = 0.0;
    float subAreaSum = 0.0;

    for (uint k = 0u; k < 16u; k++)
    {
        if (k >= stepCount)
        {
            break;
        }
        const uint mi = isStrided ? ((k * g.memberCount) / 16u) : k;
        const ShDtalMember m = dtalMembers[g.memberBase + mi];
        if (isStrided)
        {
            subAreaSum += max(m.area, 0.0);
        }
        const float nLenSq = dot(m.normal, m.normal);
        if (!(m.area > 1e-8) || !(nLenSq > 1e-12))
        {
            continue;
        }

        float projGate = 1.0;
        if (isProjector)
        {
            TexturedAreaLight tal;
            tal.A = m.A;
            tal.B = m.B;
            tal.C = m.C;
            tal.normal = m.normal;
            tal.area = m.area;
            tal.textureIndex = g.textureIndex;
            tal.meanEmiss = g.meanEmiss;
            tal.coneCosInner = g.coneCosInner;
            tal.coneCosOuter = g.coneCosOuter;
            tal.projector = g.projector;
            tal.numVerts = clamp((int)m.numVerts, 0, MAX_TEXTURED_AREA_LIGHT_VERTS);
            tal.color = g.color;
            for (int vi = 0; vi < MAX_TEXTURED_AREA_LIGHT_VERTS; vi++)
            {
                tal.uvVerts[vi] = m.uv[vi];
            }
            projGate = q2EvalProjectedAreaMaskGate(tal, g.reach, params);
            if (!(projGate > 0.0))
            {
                continue;
            }
        }

        const float3 unitN = m.normal * rsqrt(nLenSq);
        const float3 mCenter = q2EvalDtalMemberCenter(m);
        const float mRadius = max(sqrt(m.area * (1.0 / M_PI)), 0.03);
        const float3 rel = params.position - mCenter;
        const float h = dot(rel, unitN);
        if (!(h > 1e-5))
        {
            continue;
        }
        if (!params.allowBackFace && dot(params.normalGeom, -rel) + mRadius <= 1e-4)
        {
            continue;
        }

        const float distSq = dot(rel, rel);
        const float dEff = sqrt(max(distSq, square(DTAL_MIN_DISTANCE)));
        const float reachW = q2EvalReachWindow(dEff, g.reach);
        if (!(reachW > 0.0))
        {
            continue;
        }

        const float cosEff = saturate(h / dEff);
        const float spotW = ((g.coneCosOuter > 0.0)
            ? getSpotFactor(cosEff, g.coneCosInner, g.coneCosOuter)
            : sqrt(cosEff)) * projGate;
        if (!(spotW > 0.0))
        {
            continue;
        }

        const float brdfW = q2EvalBrdfSelectionWeightPrecomp(
            params.position, params.normal, params.toViewerDir, params.reflectDir, params.baseAlpha,
            mCenter, mRadius, params.phongExp, params.phongScale, params.phongWeight);
        if (!(brdfW > 0.0))
        {
            continue;
        }

        const float areaReg = max(m.area * (0.5 / M_PI), square(DTAL_MIN_DISTANCE));
        const float effDistSq =
            (isSdrLightingMode() ? sdrEffectiveDistanceSq(dEff) : (dEff * dEff)) + areaReg;
        const float dw = q2CapAreaLightSolidAngle(
            m.area, safeSolidAngle(m.area * cosEff * safePositiveRcp(effDistSq)));
        massSum += dw * spotW * brdfW * reachW;
    }

    if (isStrided)
    {
        if (!(subAreaSum > 1e-6))
        {
            return 0.0;
        }
        massSum *= g.area / subAreaSum;
    }
    return massSum * max(g.meanEmiss, 1e-4);
}

float q2RestirTargetPrecomp(const ShLightEncoded encoded, const Q2RestirShadeParams params)
{
    if (encoded.lightType == LIGHT_TYPE_DIRECTIONAL)
    {
        return 0.0;
    }

    float rawMass = (QR_DIRECT_SPEC_AREA_LIGHTS != 0u && encoded.lightType == LIGHT_TYPE_DTAL_GROUP)
        ? q2RestirDtalGroupMemberMass(encoded, params)
        : q2LightSelectionMassGeomPrecomp(
              encoded, params.position, params.normal, params.normalGeom, params.allowBackFace,
              params.toViewerDir, params.reflectDir, params.baseAlpha,
              params.phongExp, params.phongScale, params.phongWeight);
    if (!(rawMass > 0.0))
    {
        return 0.0;
    }
    if (QR_DIRECT_SPEC_AREA_LIGHTS >= 2u && encoded.lightType == LIGHT_TYPE_TEXTURED_AREA && encoded.projector > 0.5)
    {
        rawMass *= q2EvalProjectedAreaMaskGate(
            decodeAsTexturedAreaLight(encoded), q2DecodeLightReach(encoded), params);
    }
    const float mass = min(rawMass, 2.0 * M_PI);
    if (!(mass > 0.0))
    {
        return 0.0;
    }

    return mass * max(getLuminance(encoded.color), 0.0);
}

// The selection-lobe parameters of a surface, from the same formulas for the current pixel, a
// reprojected previous-frame surface and a current-frame spatial neighbour.
Q2RestirShadeParams q2MakeRestirShadeParamsFull(const Surface surf, const float metallic,
                                                const float3 toViewerDir, const uint cluster,
                                                const bool allowBackFace)
{
    Q2RestirShadeParams params;
    params.position = surf.position;
    params.normal = surf.normal;
    params.normalGeom = surf.normalGeom;
    params.allowBackFace = allowBackFace;
    params.toViewerDir = toViewerDir;
    params.reflectDir = reflect(-toViewerDir, surf.normal);
    params.cluster = cluster;

    const float ndotv = max(dot(params.normal, params.toViewerDir), 0.0);
    const float f0Lum = lerp(BRDF_MIN_SPECULAR_COLOR, 0.85, metallic);
    const float om = 1.0 - ndotv;
    const float om2 = om * om;
    const float fresnelLum = f0Lum + (1.0 - f0Lum) * (om2 * om2 * om);
    const float diffLum = (1.0 - metallic) * 0.5;
    const float alpha = square(surf.roughness);
    params.phongExp = min(q2RoughnessSquareToSpecPower(alpha), 256.0);
    params.baseAlpha = sqrt(2.0 / (max(params.phongExp, 0.0) + 2.0));
    params.phongScale = min(100.0, 1.0 / (M_PI * max(alpha * alpha, 1e-4)));
    params.phongWeight = clamp(fresnelLum / max(fresnelLum + diffLum, 1e-4), 0.05, 0.92);
    return params;
}

Q2RestirShadeParams q2MakeRestirShadeParams(const Surface surf, const float metallic,
                                            const float3 toViewerDir, const uint cluster)
{
    return q2MakeRestirShadeParamsFull(surf, metallic, toViewerDir, cluster, false);
}

#define Q2_RESTIR_ADAPTIVE_MAX_CELL_LIGHTS_MULTI_NEE  4u
#define Q2_RESTIR_ADAPTIVE_MAX_CELL_LIGHTS_SINGLE_NEE 1u

bool q2RestirShouldUseAdaptiveNee(const int gridCell, const uint surfCluster)
{
    if (globalUniform.restirParams.x < 2u ||
        q2LightGridOffsets[0] == 0u ||
        gridCell < 0 || gridCell >= int(Q2_LIGHT_GRID_CELLS))
    {
        return false;
    }
    if (q2HasLightGridTail(uint(gridCell)))
    {
        return false;
    }

    const uint fastCount = q2GetLightGridCount(gridCell);
    const uint maxAdaptiveLights = (globalUniform.neeLightSamples >= 2u)
        ? Q2_RESTIR_ADAPTIVE_MAX_CELL_LIGHTS_MULTI_NEE
        : Q2_RESTIR_ADAPTIVE_MAX_CELL_LIGHTS_SINGLE_NEE;
    if (fastCount <= maxAdaptiveLights)
    {
        return true;
    }
    if (fastCount <= 4u)
    {
        const uint perfTier = q2GetPerfTier();
        if (perfTier == 1u && fastCount <= 2u)
        {
            return true;
        }
        if (perfTier >= 2u && fastCount <= 3u)
        {
            return true;
        }
        const uint base = q2LightGridOffsets[uint(Q2_LIGHT_GRID_HEADER_WORDS) + uint(gridCell)];
        const uint cdf0 = (q2LightGridIds[base] >> 16u) & 0x3FFFu;
        const uint totalCdf = (q2LightGridIds[base + fastCount - 1u] >> 16u) & 0x3FFFu;
        const float rawFrac0 = float(cdf0) / float(max(totalCdf, 1u));
        const float scoreFrac0 = (rawFrac0 - 0.25 / float(fastCount)) * (1.0 / 0.75);
        const float minDominance = (perfTier >= 2u) ? 0.80 : ((perfTier == 1u) ? 0.88 : 0.96);
        return scoreFrac0 >= minDominance;
    }
    return false;
}

bool q2RestirShouldUseAdaptiveNee(const int gridCell)
{
    return q2RestirShouldUseAdaptiveNee(gridCell, ~0u);
}

bool q2RestirSunAvailable()
{
    return globalUniform.directionalLightExists != 0u;
}

bool q2RestirIsSun(const uint lightIndex)
{
    return lightIndex == uint(LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET);
}

bool q2RestirIsRegularLight(const uint lightIndex)
{
    return lightIndex >= uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) &&
           lightIndex < uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) + globalUniform.lightCount;
}

// The sun's resampling target: the same BRDF selection lobe the local lights use, evaluated
// against a sphere that subtends the sun disk, times the sun's luminance (its LightSample has
// dw = 1, so the colour is already the irradiance shade() multiplies). A cluster that cannot see
// the sky gets 0, exactly where the sun's shading visibility is 0 without a ray, so sun-lit maps
// do not waste indoor candidates on it. The cluster is a pixel property; for the reprojected
// previous surface the current pixel's cluster stands in (the surfaces matched within a few cm).
float q2RestirSunTarget(const Q2RestirShadeParams params)
{
    if (!q2RestirSunAvailable() || !q2ClusterSeesSky(params.cluster))
    {
        return 0.0;
    }

    const DirectionalLight sun = decodeAsDirectionalLight(lightSources[LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET]);
    const float lum = max(getLuminance(sun.color), 0.0);
    if (!(lum > 0.0))
    {
        return 0.0;
    }

    const float3 toSun = safeNormalize(-sun.direction);
    const float proxyRadius = Q2_RESTIR_SUN_PROXY_DISTANCE * sin(max(0.01, sun.angularRadius));
    const float brdfW = q2EvalBrdfSelectionWeightPrecomp(
        params.position, params.normal, params.toViewerDir, params.reflectDir, params.baseAlpha,
        params.position + toSun * Q2_RESTIR_SUN_PROXY_DISTANCE, proxyRadius,
        params.phongExp, params.phongScale, params.phongWeight);
    return (brdfW > 0.0) ? brdfW * lum : 0.0;
}

float q2RestirTargetForIndex(const uint lightIndex, const Q2RestirShadeParams params)
{
    if (q2RestirIsSun(lightIndex))
    {
        return q2RestirSunTarget(params);
    }

    if (!q2RestirIsRegularLight(lightIndex))
    {
        return 0.0;
    }

    return q2RestirTargetPrecomp(lightSources[lightIndex], params);
}

// Previous-frame light index -> current-frame index, or LIGHT_INDEX_NONE when the light is gone.
uint q2RestirRemapPrevLight(const uint prevIndex)
{
    if (q2RestirIsSun(prevIndex))
    {
        return q2RestirSunAvailable() ? prevIndex : uint(LIGHT_INDEX_NONE);
    }

    if (prevIndex >= 4096u)
    {
        return uint(LIGHT_INDEX_NONE);
    }

    const uint remapped = lightSources_Index_PrevToCur[prevIndex];
    return (remapped != uint(LIGHT_INDEX_NONE) && q2RestirIsRegularLight(remapped))
        ? remapped
        : uint(LIGHT_INDEX_NONE);
}

float q2RestirMaxWeight(const int gridCell, const uint totalLightCount)
{
    // With the sun in the candidate stream a single-light cell no longer implies W == 1: the
    // contribution weight of whichever of the two wins is (target(local) + target(sun)) / target.
    if (q2RestirSunAvailable())
    {
        return 1024.0;
    }

    if (totalLightCount <= 1u)
    {
        return 1.0;
    }

    if (gridCell >= 0)
    {
        const uint fastCount = q2GetLightGridCount(gridCell);
        if (q2HasLightGridTail(uint(gridCell)))
        {
            return 1024.0;
        }
        if (fastCount == 1u)
        {
            return 1.0;
        }
        return clamp(max(float(fastCount) * 2.0, 256.0), 256.0, 1024.0);
    }

    return clamp(max(float(totalLightCount), 256.0), 256.0, 1024.0);
}

float q2RestirFinalWeight(const ShRestirReservoir reservoir, const int gridCell)
{
    if (!q2RestirIsUsable(reservoir))
    {
        return 0.0;
    }

    return min(q2RestirWeight(reservoir), q2RestirMaxWeight(gridCell, globalUniform.lightCount));
}

// Merges a reuse source whose light index is already in current-frame indexing.
// `clampPartitionDrop` is true only for cross-frame temporal history (using `unoccludedMeanW`
// computed before canonical visibility testing so occluded canonical samples do not falsely clamp
// multi-light history, while despawned flashes are clamped immediately). Current-frame spatial
// neighbors share frame t's exact light set and skip the temporal partition-drop clamp.
void q2RestirMergeSource(inout ShRestirReservoir reservoir, ShRestirReservoir source,
                         const Q2RestirShadeParams curParams, const Q2RestirShadeParams srcParams,
                         const uint maxSourceSamples, const bool clampPartitionDrop,
                         const float unoccludedMeanW, const float u)
{
    if (!q2RestirHasValidHistory(source))
    {
        return;
    }

    const uint resLightId = q2RestirLightId(reservoir.lightIndex);
    const uint srcLightId = q2RestirLightId(source.lightIndex);
    const bool sameLight = q2RestirIsUsable(source) && q2RestirIsUsable(reservoir) &&
                           (resLightId == srcLightId);
    float targetAtCur = 0.0;
    if (q2RestirIsUsable(source))
    {
        targetAtCur = sameLight
            ? reservoir.selectedTarget
            : q2RestirTargetForIndex(srcLightId, curParams);
        if (clampPartitionDrop && reservoir.sampleCount > 0u && targetAtCur > 0.0)
        {
            const float safeMeanW = (q2RestirIsFinite(unoccludedMeanW) && unoccludedMeanW > 0.0)
                ? unoccludedMeanW
                : 0.0;
            const float maxMeanW = max(safeMeanW, targetAtCur) * (sameLight ? 2.5 : 6.0);
            source.weightSum = min(source.weightSum, maxMeanW * float(source.sampleCount));
        }
    }

    const uint effMaxSamples = q2RestirIsValidZero(source)
        ? min(maxSourceSamples, 4u)
        : maxSourceSamples;
    q2RestirClampSamples(source, effMaxSamples);

    const float canonicalTargetAtSource = q2RestirIsUsable(reservoir)
        ? ((!clampPartitionDrop && sameLight)
               ? source.selectedTarget
               : q2RestirTargetForIndex(resLightId, srcParams))
        : 0.0;

    q2RestirMerge(reservoir, source, targetAtCur, canonicalTargetAtSource, u);
}

#define Q2_RESTIR_SUN_HINT_NONE    0u
#define Q2_RESTIR_SUN_HINT_VISIBLE 1u
#define Q2_RESTIR_SUN_HINT_OTHER   2u

Surface q2RestirFetchPrevSurface(const int2 pix, out float outMetallic)
{
    Surface s = (Surface)0;
    const float4 posEnc = framebufSurfacePosition_Prev_Sampled.Load(int3(pix, 0));
    s.position = posEnc.xyz;
    s.instCustomIndex = asuint(posEnc.a);
    const float2 mr = framebufMetallicRoughness_Prev_Sampled.Load(int3(pix, 0)).xy;
    outMetallic = mr.x;
    s.roughness = mr.y;
    s.normalGeom = texelFetchNormalGeometry_Prev(pix);
    s.normal = texelFetchNormal_Prev(pix);
    return s;
}

struct Q2RestirCandidateVisContext
{
    uint   occLights[Q2_RESTIR_MAX_OCC_HINTS];
    uint   occCount;
    uint   visLights[Q2_RESTIR_MAX_VIS_HINTS];
    uint   visCount;
    bool   screenMarchValid;
    int2   originRegPix;
    float  marchPhase;
    float  pixelAngleOverCos;
    float4 viewOrigin;
    float4 clipOrigin;
};

void q2RestirPushOccHint(inout Q2RestirCandidateVisContext ctx, const uint lightIndex)
{
    if (!q2RestirIsRegularLight(lightIndex))
    {
        return;
    }

    [unroll]
    for (uint i = 0u; i < Q2_RESTIR_MAX_OCC_HINTS; i++)
    {
        if (i < ctx.occCount && ctx.occLights[i] == lightIndex)
        {
            return;
        }
    }

    if (ctx.occCount >= Q2_RESTIR_MAX_OCC_HINTS)
    {
        if (lightIndex >= ctx.occLights[Q2_RESTIR_MAX_OCC_HINTS - 1u])
        {
            return;
        }
    }
    else
    {
        ctx.occCount++;
    }

    uint insertIdx = ctx.occCount - 1u;
    for (uint k = ctx.occCount - 1u; k > 0u; k--)
    {
        if (ctx.occLights[k - 1u] <= lightIndex)
        {
            insertIdx = k;
            break;
        }
        ctx.occLights[k] = ctx.occLights[k - 1u];
        insertIdx = k - 1u;
    }
    ctx.occLights[insertIdx] = lightIndex;
}

void q2RestirPushVisHint(inout Q2RestirCandidateVisContext ctx, const uint lightIndex)
{
    if (!q2RestirIsRegularLight(lightIndex))
    {
        return;
    }

    [unroll]
    for (uint i = 0u; i < Q2_RESTIR_MAX_VIS_HINTS; i++)
    {
        if (i < ctx.visCount && ctx.visLights[i] == lightIndex)
        {
            return;
        }
    }

    if (ctx.visCount < Q2_RESTIR_MAX_VIS_HINTS)
    {
        ctx.visLights[ctx.visCount++] = lightIndex;
    }
}

bool q2RestirHintListContainsOcc(const Q2RestirCandidateVisContext ctx, const uint lightIndex)
{
    [unroll]
    for (uint i = 0u; i < Q2_RESTIR_MAX_OCC_HINTS; i++)
    {
        if (i < ctx.occCount && ctx.occLights[i] == lightIndex)
        {
            return true;
        }
    }
    return false;
}

bool q2RestirHintListContainsVis(const Q2RestirCandidateVisContext ctx, const uint lightIndex)
{
    [unroll]
    for (uint i = 0u; i < Q2_RESTIR_MAX_VIS_HINTS; i++)
    {
        if (i < ctx.visCount && ctx.visLights[i] == lightIndex)
        {
            return true;
        }
    }
    return false;
}

// Fast O(1) register-only visibility scale (zero texture or buffer reads).
float q2RestirLookupHintVis(const uint lightIndex, const Q2RestirCandidateVisContext ctx)
{
    if (!q2RestirHintListContainsOcc(ctx, lightIndex))
    {
        return 1.0;
    }
    return q2RestirHintListContainsVis(ctx, lightIndex)
        ? Q2_RESTIR_VIS_PENUMBRA_WEIGHT
        : Q2_RESTIR_VIS_UMBRA_WEIGHT;
}

void q2RestirRecordPrevReservoirHints(const ShRestirReservoir nRes, const uint nOccPrev,
                                      inout Q2RestirCandidateVisContext ctx)
{
    if (q2RestirIsUsable(nRes))
    {
        q2RestirPushVisHint(ctx, q2RestirRemapPrevLight(q2RestirLightId(nRes.lightIndex)));
    }
    if (nOccPrev < 4096u)
    {
        q2RestirPushOccHint(ctx, q2RestirRemapPrevLight(nOccPrev));
    }
    if (q2RestirIsValidZero(nRes))
    {
        const uint zeroOccPrev = nRes.lightIndex & 0xFFFFu;
        if (zeroOccPrev < 4096u)
        {
            q2RestirPushOccHint(ctx, q2RestirRemapPrevLight(zeroOccPrev));
        }
    }
}

void q2RestirInitScreenVisContext(const int2 pix, const int2 regularPix, const Surface surf,
                                  out Q2RestirCandidateVisContext ctx)
{
    ctx = (Q2RestirCandidateVisContext)0;
    [unroll]
    for (uint oi = 0u; oi < Q2_RESTIR_MAX_OCC_HINTS; oi++)
    {
        ctx.occLights[oi] = uint(LIGHT_INDEX_NONE);
    }
    [unroll]
    for (uint vi = 0u; vi < Q2_RESTIR_MAX_VIS_HINTS; vi++)
    {
        ctx.visLights[vi] = uint(LIGHT_INDEX_NONE);
    }
    ctx.originRegPix = regularPix;
}

void q2RestirEnableScreenMarch(const int2 pix, const int2 regularPix, const Surface surf,
                               const bool isSplitSurface, inout Q2RestirCandidateVisContext ctx)
{
    const bool isFirstPerson = (surf.instCustomIndex & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u;
    const float depthCurr = framebufQ2ViewDepth_Sampled.Load(int3(pix, 0)).r;
    if (isSplitSurface || isFirstPerson || !(depthCurr > 1e-4 && depthCurr <= globalUniform.rayLength))
    {
        return;
    }

    const uint phaseHash = uint(max(regularPix.x, 0)) * 1973u +
                           uint(max(regularPix.y, 0)) * 9277u +
                           globalUniform.frameId * 26699u;
    ctx.marchPhase = float(phaseHash & 1023u) * (1.0 / 1024.0);

    const float cosView = max(abs(dot(surf.normalGeom, surf.toViewerDir)), 0.15);
    const float3 biasedOrigin = surf.position + surf.normalGeom * clamp(0.008 * depthCurr, 0.01, 0.06);
    ctx.viewOrigin = mul(globalUniform.view, float4(biasedOrigin, 1.0));
    ctx.clipOrigin = mul(globalUniform.projection, ctx.viewOrigin);
    if (ctx.viewOrigin.z < -1e-4 && abs(ctx.clipOrigin.w) > 1e-4)
    {
        ctx.pixelAngleOverCos = max(globalUniform.cameraRayConeSpreadAngle, 5e-4) * (1.25 / cosView);
        ctx.screenMarchValid = true;
    }
}

// Reads only the 4 cardinal neighbors around historyPacked; center (0,0) is loaded once by
// q2RestirFetchTemporalHistoryEx, forming a 5-pixel '+' cross covering all 5 Lee-metric slots
// (x + 2*y) % 5 with 55% fewer neighbor reads than a 3x3 block.
void q2RestirGatherCardinalVisHints(const int2 historyPacked, const int2 fieldBoundsX,
                                    const bool isSplitSurface, const Surface matchSurf,
                                    inout Q2RestirCandidateVisContext ctx,
                                    out ShRestirReservoir outFallbackRes,
                                    out int2 outFallbackPix,
                                    out bool outHasFallback)
{
    outFallbackRes = q2RestirMakeEmpty();
    outFallbackPix = historyPacked;
    outHasFallback = false;

    const uint2 resolution = q2RestirResolution();
    if (resolution.x == 0u || resolution.y == 0u)
    {
        return;
    }

    const float curGeomLenSq = dot(matchSurf.normalGeom, matchSurf.normalGeom);
    if (!(curGeomLenSq > 1e-8))
    {
        return;
    }
    const float3 curGeomN = matchSurf.normalGeom * rsqrt(curGeomLenSq);

    const int2 maxPixel = int2(resolution) - int2(1, 1);
    const int2 baseReg = isSplitSurface ? historyPacked : getRegularPixFromCheckerboardPix(historyPacked);
    const float camDist = length(matchSurf.position - globalUniform.cameraPosition.xyz);
    const float planeTol = 0.06 + 0.01 * camDist;
    const float radiusTolSq = square(0.35 + 0.04 * camDist);
    const uint surfFlagMask = uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON) | SURFACE_FLAG_MOVABLE;
    const uint curMask = matchSurf.instCustomIndex & surfFlagMask;

    const uint parity = globalUniform.frameId & 1u;
    const int2 kCardinalOffsets[2] =
    {
        (parity == 0u) ? int2(-1, 0) : int2(1, 0),
        (parity == 0u) ? int2(0, -1) : int2(0, 1)
    };
    static const int2 kDiagonalOffsets[4] =
    {
        int2(-1, -1), int2(1, -1), int2(-1, 1), int2(1, 1)
    };

    [unroll]
    for (uint ni = 0u; ni < 2u; ni++)
    {
        const int2 off = isSplitSurface ? kDiagonalOffsets[ni] : kCardinalOffsets[ni];
        const int2 nPix = clamp(baseReg + off, int2(0, 0), maxPixel);
        if (all(nPix == historyPacked))
        {
            continue;
        }

        const float4 nPosEnc = framebufSurfacePosition_Prev_Sampled.Load(int3(nPix, 0));
        if ((asuint(nPosEnc.a) & surfFlagMask) != curMask)
        {
            continue;
        }

        const float3 delta = nPosEnc.xyz - matchSurf.position;
        if (dot(delta, delta) > radiusTolSq || abs(dot(delta, curGeomN)) > planeTol)
        {
            continue;
        }

        const float3 prevNorm = texelFetchNormalGeometry_Prev(nPix);
        const float prevLenSq = dot(prevNorm, prevNorm);
        if (!(prevLenSq > 1e-8) || dot(prevNorm * rsqrt(prevLenSq), curGeomN) < 0.85)
        {
            continue;
        }

        uint nOccPrev = uint(LIGHT_INDEX_NONE);
        const ShRestirReservoir nRes = q2RestirLoadFinal(nPix, resolution, nOccPrev);
        q2RestirRecordPrevReservoirHints(nRes, nOccPrev, ctx);
        if (!outHasFallback && q2RestirHasValidHistory(nRes) && q2RestirIsUsable(nRes))
        {
            const uint nPrevId = q2RestirLightId(nRes.lightIndex);
            const uint nRemappedId = q2RestirRemapPrevLight(nPrevId);
            if (nRemappedId != uint(LIGHT_INDEX_NONE))
            {
                ShRestirReservoir salvaged = nRes;
                salvaged.lightIndex = q2RestirPackLightSample(nRemappedId, q2RestirSampleSeed16(nRes.lightIndex));
                q2RestirClampSamples(salvaged, 4u);
                outFallbackRes = salvaged;
                outFallbackPix = nPix;
                outHasFallback = true;
            }
        }
    }
}

float q2RestirScreenMarchSphereVis(const float3 lightCenter, const float lightRadius,
                                     const Q2RestirCandidateVisContext ctx)
{
    if (!ctx.screenMarchValid)
    {
        return 1.0;
    }

    const float4 lightView = mul(globalUniform.view, float4(lightCenter, 1.0));
    const float4 deltaView = lightView - ctx.viewOrigin;
    const float  lightDist = length(deltaView.xyz);
    if (!isfinite(lightDist) || lightDist <= max(lightRadius * 1.25, 0.18))
    {
        return 1.0;
    }

    const float4 deltaClip = mul(globalUniform.projection, lightView) - ctx.clipOrigin;
    const float  tEnd = clamp(1.0 - lightRadius / lightDist, 0.35, 0.90);
    const float  maxThickness = clamp(0.65 * lightDist, 0.25, 3.80);
    const float2 renderSize = float2(float(globalUniform.renderWidth), float(globalUniform.renderHeight));
    const float2 jitter = float2(globalUniform.jitterX, globalUniform.jitterY);

    [unroll]
    for (int step = 0; step < 6; step++)
    {
        const float  t = (0.08 + 0.86 * ((float(step) + ctx.marchPhase) * (1.0 / 6.0))) * tEnd;
        const float4 sampleView = ctx.viewOrigin + deltaView * t;
        const float4 clip = ctx.clipOrigin + deltaClip * t;
        if (sampleView.z >= -1e-4 || abs(clip.w) <= 1e-4)
        {
            break;
        }

        const float2 uv = (clip.xy / clip.w) * 0.5 + 0.5;
        if (any(uv <= 0.0) || any(uv >= 1.0))
        {
            break;
        }

        int2 tapReg = int2(floor(uv * renderSize - jitter));
        if (tapReg.x < 0 || tapReg.y < 0 ||
            tapReg.x >= int(globalUniform.renderWidth) || tapReg.y >= int(globalUniform.renderHeight))
        {
            break;
        }

        if (!all(tapReg == ctx.originRegPix))
        {
            tapReg.x &= ~1;
            const int2  tapCb = getCheckerboardPix(tapReg);
            const float sceneDepth = framebufQ2ViewDepth_Sampled.Load(int3(tapCb, 0)).r;
            if (sceneDepth > 0.0 && sceneDepth <= globalUniform.rayLength)
            {
                const float sampleDepth = length(sampleView.xyz);
                const float depthBias = 0.02 + sampleDepth * ctx.pixelAngleOverCos;
                const float depthDiff = sampleDepth - sceneDepth;
                if (depthDiff > depthBias && depthDiff < maxThickness)
                {
                    return Q2_RESTIR_VIS_SCREEN_OCC_WEIGHT;
                }
            }
        }
    }

    return 1.0;
}

float q2RestirScreenMarchVis(const uint lightIndex, const Q2RestirCandidateVisContext ctx)
{
    if (!ctx.screenMarchValid || !q2RestirIsRegularLight(lightIndex))
    {
        return 1.0;
    }

    float3 lightCenter;
    float  lightRadius;
    q2DecodeLightRepresentativeSphere(lightSources[lightIndex], lightCenter, lightRadius);
    return q2RestirScreenMarchSphereVis(lightCenter, lightRadius, ctx);
}

Q2RestirShadeParams q2RestirFetchPrevShadeParams(const int2 historyPacked, const bool isSplitSurface,
                                                 const float3 curToViewerDir,
                                                 const Q2RestirShadeParams curParams)
{
    float prevMetallic = 0.0;
    const Surface previousSurface = q2RestirFetchPrevSurface(historyPacked, prevMetallic);
    const float3 prevViewDir = isSplitSurface
        ? curToViewerDir
        : safeNormalize(globalUniform.cameraPositionPrev.xyz - previousSurface.position);
    return q2MakeRestirShadeParamsFull(
        previousSurface, prevMetallic, prevViewDir, curParams.cluster, curParams.allowBackFace);
}

// Pass 1: reproject and load the previous frame's final reservoir once, gathering cardinal
// neighbor visibility/occlusion hints only on disocclusion / penumbra / M > 8 and reusing the
// center load without duplicate fetches.
bool q2RestirFetchTemporalHistoryEx(const int2 pix, const int2 regularPix, const Surface surf,
                                    const Q2RestirShadeParams curParams,
                                    out ShRestirReservoir outHistory,
                                    out Q2RestirShadeParams outPrevParams,
                                    out int2 outHistoryPacked,
                                    out bool outIsSplitSurface,
                                    out uint outSunHint,
                                    inout Q2RestirCandidateVisContext inoutVisCtx)
{
    outHistory = q2RestirMakeEmpty();
    outPrevParams = curParams;
    outHistoryPacked = pix;
    outIsSplitSurface = false;
    outSunHint = Q2_RESTIR_SUN_HINT_NONE;

    const uint2 resolution = q2RestirResolution();
    if (resolution.x == 0u || resolution.y == 0u ||
        globalUniform.frameId == 0u || globalUniform.restirParams.z != 0u)
    {
        const bool isSplitSurface = framebufThroughput_Sampled.Load(int3(pix, 0)).a > 0.5;
        if (globalUniform.lightCount > 1u)
        {
            q2RestirEnableScreenMarch(pix, regularPix, surf, isSplitSurface, inoutVisCtx);
        }
        return false;
    }

    const float2 resolutionF = float2(resolution);
    const float2 motion = framebufMotionDlss_Sampled.Load(int3(regularPix, 0)).rg;
    const float2 jitterDelta = float2(
        globalUniform.jitterX - globalUniform.jitterPrevX,
        globalUniform.jitterY - globalUniform.jitterPrevY);
    const bool isSplitSurface = framebufThroughput_Sampled.Load(int3(pix, 0)).a > 0.5;
    outIsSplitSurface = isSplitSurface;
    const int2 maxPixel = int2(resolution) - int2(1, 1);

    const float2 safeMotion = all(isfinite(motion)) ? motion : (float2)0.0;
    const float2 currentUV = (float2(regularPix) + 0.5 + jitterDelta) / resolutionF;
    float2 previousUV = currentUV + safeMotion;
    if (!all(isfinite(previousUV)))
    {
        previousUV = currentUV;
    }

    const int2 fieldBoundsX = int2(0, int(resolution.x));
    bool reprojectionValid = all(previousUV >= (float2)0.0) && all(previousUV < (float2)1.0);
    int2 historyPacked = pix;
    if (reprojectionValid)
    {
        const float2 prevCoord = previousUV * resolutionF;
        historyPacked = clamp(int2(floor(prevCoord)), int2(0, 0), maxPixel);
        if (isSplitSurface && (((historyPacked.x + historyPacked.y) & 1) != ((pix.x + pix.y) & 1)))
        {
            const int dx = (frac(prevCoord.x) >= 0.5) ? 1 : -1;
            if (historyPacked.x + dx >= 0 && historyPacked.x + dx <= maxPixel.x)
            {
                historyPacked.x += dx;
            }
            else if (historyPacked.x - dx >= 0 && historyPacked.x - dx <= maxPixel.x)
            {
                historyPacked.x -= dx;
            }
            else
            {
                reprojectionValid = false;
            }
        }
    }

    if (!reprojectionValid)
    {
        if (globalUniform.lightCount > 1u)
        {
            q2RestirEnableScreenMarch(pix, regularPix, surf, isSplitSurface, inoutVisCtx);
        }
        return false;
    }

    Surface matchSurf = surf;
    if (!isSplitSurface &&
        (surf.instCustomIndex & (uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC) | SURFACE_FLAG_MOVABLE)) != 0u)
    {
        const float depthCurr = framebufQ2ViewDepth_Sampled.Load(int3(pix, 0)).r;
        const float3 motion3 = framebufMotion_Sampled.Load(int3(pix, 0)).xyz;
        if (all(isfinite(motion3)) && depthCurr > 1e-4 && (depthCurr + motion3.z) > 1e-4)
        {
            matchSurf.position = getPrevWorldPosFromMotion(
                getPixelUVWithJitter(regularPix) + motion3.xy, depthCurr + motion3.z);
        }
    }

    uint centerOccPrev = uint(LIGHT_INDEX_NONE);
    ShRestirReservoir history = q2RestirLoadFinal(historyPacked, resolution, centerOccPrev);

    float prevMetallic = 0.0;
    const Surface previousSurface = q2RestirFetchPrevSurface(historyPacked, prevMetallic);
    const bool centerSurfaceOk =
        ((surf.instCustomIndex & SURFACE_FLAG_MOVABLE) == (previousSurface.instCustomIndex & SURFACE_FLAG_MOVABLE)) &&
        q2RestirSurfaceMatches(previousSurface, matchSurf, isSplitSurface);

    ShRestirReservoir fallbackRes = q2RestirMakeEmpty();
    int2 fallbackPix = historyPacked;
    bool hasFallback = false;
    const bool centerRemapValid =
        centerSurfaceOk && q2RestirIsUsable(history) &&
        (q2RestirRemapPrevLight(q2RestirLightId(history.lightIndex)) != uint(LIGHT_INDEX_NONE));
    const bool skipExtraVisHints =
        (globalUniform.lightCount <= 1u) ||
        (q2GetPerfTier() >= 1u && centerRemapValid &&
         centerOccPrev == uint(LIGHT_INDEX_NONE) && history.sampleCount >= 4u);
    if (!skipExtraVisHints)
    {
        q2RestirEnableScreenMarch(pix, regularPix, surf, isSplitSurface, inoutVisCtx);
        q2RestirGatherCardinalVisHints(
            historyPacked, fieldBoundsX, isSplitSurface, matchSurf, inoutVisCtx,
            fallbackRes, fallbackPix, hasFallback);
    }

    if (centerSurfaceOk)
    {
        q2RestirRecordPrevReservoirHints(history, centerOccPrev, inoutVisCtx);
    }

    if (!centerSurfaceOk || !q2RestirHasValidHistory(history))
    {
        return false;
    }

    if (q2RestirIsUsable(history))
    {
        const uint prevLightId = q2RestirLightId(history.lightIndex);
        const uint prevSeed16 = q2RestirSampleSeed16(history.lightIndex);
        const uint remappedId = q2RestirRemapPrevLight(prevLightId);
        if (remappedId == uint(LIGHT_INDEX_NONE))
        {
            if (!hasFallback)
            {
                return false;
            }
            history = fallbackRes;
            historyPacked = fallbackPix;
            const uint fbId = q2RestirLightId(history.lightIndex);
            outSunHint = q2RestirIsSun(fbId)
                ? Q2_RESTIR_SUN_HINT_VISIBLE
                : Q2_RESTIR_SUN_HINT_OTHER;
        }
        else
        {
            history.lightIndex = q2RestirPackLightSample(remappedId, prevSeed16);
            outSunHint = q2RestirIsSun(remappedId)
                ? Q2_RESTIR_SUN_HINT_VISIBLE
                : Q2_RESTIR_SUN_HINT_OTHER;
        }
    }
    else
    {
        outSunHint = Q2_RESTIR_SUN_HINT_OTHER;
    }

    const float3 prevViewDir = isSplitSurface
        ? surf.toViewerDir
        : safeNormalize(globalUniform.cameraPositionPrev.xyz - previousSurface.position);
    outPrevParams = q2MakeRestirShadeParamsFull(
        previousSurface, prevMetallic, prevViewDir, curParams.cluster, curParams.allowBackFace);
    outHistoryPacked = historyPacked;
    outHistory = history;
    return true;
}

bool q2RestirFetchTemporalHistory(const int2 pix, const int2 regularPix, const Surface surf,
                                  const Q2RestirShadeParams curParams,
                                  out ShRestirReservoir outHistory,
                                  out Q2RestirShadeParams outPrevParams,
                                  out uint outSunHint)
{
    Q2RestirCandidateVisContext unusedVisCtx;
    q2RestirInitScreenVisContext(pix, regularPix, surf, unusedVisCtx);
    int2 historyPacked = pix;
    bool isSplitSurface = false;
    return q2RestirFetchTemporalHistoryEx(
        pix, regularPix, surf, curParams, outHistory, outPrevParams, historyPacked, isSplitSurface,
        outSunHint, unusedVisCtx);
}

uint q2SelectUint8(const uint4 lo, const uint4 hi, const uint idx)
{
    const uint4 v = (idx < 4u) ? lo : hi;
    const uint  lane = idx & 3u;
    return (lane < 2u) ? ((lane == 0u) ? v.x : v.y) : ((lane == 2u) ? v.z : v.w);
}

float q2SelectFloat8(const float4 lo, const float4 hi, const uint idx)
{
    const float4 v = (idx < 4u) ? lo : hi;
    const uint   lane = idx & 3u;
    return (lane < 2u) ? ((lane == 0u) ? v.x : v.y) : ((lane == 2u) ? v.z : v.w);
}

struct Q2RestirCanonicalPrep
{
    uint count;
    uint candidates;
    int  gridCell;
    Q2GridRestirCellInfo gridInfo;
    uint topCount;
    uint suffixStart;
    uint topEndCdf;
    uint suffixCount;
    uint suffixCdf;
    uint unoccTopCount;
    uint4  topIdsLo;
    uint4  topIdsHi;
    float4 topUnoccLo;
    float4 topUnoccHi;
    float4 topCdfLo;
    float4 topCdfHi;
    float topVisSum;
    float topPosUnoccSum;
    float tailTargetEst;
    float sunTarget;
    uint  sunHint;
};

Q2RestirCanonicalPrep q2RestirPrepareCanonical(const int gridCell, const Q2RestirShadeParams params,
                                              const uint sunHint,
                                              const Q2RestirCandidateVisContext visCtx,
                                              out uint outScreenOccHintLight)
{
    outScreenOccHintLight = uint(LIGHT_INDEX_NONE);
    Q2RestirCanonicalPrep prep;
    prep.count = globalUniform.lightCount;
    prep.candidates = (prep.count > 0u)
        ? min(min(max(globalUniform.restirParams.y, 1u), prep.count), Q2_RESTIR_MAX_CANDIDATES)
        : 0u;
    prep.gridCell = gridCell;
    prep.gridInfo = q2PrepareGridLightRestir(gridCell);
    prep.topCount = 0u;
    prep.suffixStart = 0u;
    prep.topEndCdf = 0u;
    prep.suffixCount = 0u;
    prep.suffixCdf = 0u;
    prep.unoccTopCount = 0u;
    prep.topIdsLo = (uint4)uint(LIGHT_INDEX_NONE);
    prep.topIdsHi = (uint4)uint(LIGHT_INDEX_NONE);
    prep.topUnoccLo = (float4)0.0;
    prep.topUnoccHi = (float4)0.0;
    prep.topCdfLo = (float4)1.0;
    prep.topCdfHi = (float4)1.0;
    prep.topVisSum = 0.0;
    prep.topPosUnoccSum = 0.0;
    prep.tailTargetEst = 0.0;

    if (gridCell >= 0 && prep.gridInfo.totalCdf > 0u && prep.gridInfo.fastCount > 0u)
    {
        uint   ids[Q2_RESTIR_TOP_SLOTS];
        float  unocc[Q2_RESTIR_TOP_SLOTS];
        float  vis[Q2_RESTIR_TOP_SLOTS];
        [unroll]
        for (uint initB = 0u; initB < Q2_RESTIR_TOP_SLOTS; initB++)
        {
            ids[initB] = uint(LIGHT_INDEX_NONE);
            unocc[initB] = 0.0;
            vis[initB] = 0.0;
        }

        uint  needsScreenCheckMask = 0u;
        float bestKnownVisTarget = 0.0;
        float maxTopUnocc = 0.0;
        float topAllUnoccSum = 0.0;
        float topScoreFracSum = 0.0;
        float peakSlotScoreFrac = 0.0;
        const float totalCdfInv = 1.0 / float(max(prep.gridInfo.totalCdf, 1u));
        const float slotUnifPad = 0.25 / float(max(prep.gridInfo.fastCount, 1u));
        const uint scanLimit = min(prep.gridInfo.fastCount, Q2_RESTIR_TOP_SCAN_LIMIT);
        uint  topFilled = 0u;
        uint  scanSlot = 0u;
        uint  prevScanCdf = 0u;

        // Compact up to Q2_RESTIR_TOP_SLOTS front-facing lights from the top sorted cell slots so
        // back-facing zero-weight wall/ceiling lamps do not waste Top-8 vector capacity.
        for (; scanSlot < scanLimit && topFilled < Q2_RESTIR_TOP_SLOTS; scanSlot++)
        {
            const uint packedEntry = q2LightGridIds[prep.gridInfo.base + scanSlot];
            const uint curScanCdf = (packedEntry >> 16u) & 0x3FFFu;
            const uint slotBinWidth = (curScanCdf > prevScanCdf) ? (curScanCdf - prevScanCdf) : 1u;
            prevScanCdf = curScanCdf;

            if (((packedEntry >> Q2_LIGHT_GRID_ID_TYPE_SHIFT) & Q2_LIGHT_GRID_ID_TYPE_MASK) !=
                uint(Q2_LIGHT_GRID_ID_TYPE_LIGHT))
            {
                continue;
            }

            const uint domLi = packedEntry & Q2_LIGHT_GRID_ID_INDEX_MASK;
            if (!q2RestirIsRegularLight(domLi))
            {
                continue;
            }

            const ShLightEncoded domEncoded = lightSources[domLi];
            const float domTarget = q2RestirTargetPrecomp(domEncoded, params);
            if (!(domTarget > 0.0))
            {
                continue;
            }

            const float slotRawFrac = float(slotBinWidth) * totalCdfInv;
            const float slotScoreFrac =
                max((slotRawFrac - slotUnifPad) * (1.0 / 0.75), slotRawFrac * 0.02);

            ids[topFilled] = domLi;
            unocc[topFilled] = domTarget;
            topAllUnoccSum += domTarget;
            topScoreFracSum += slotScoreFrac;
            if (domTarget > maxTopUnocc)
            {
                maxTopUnocc = domTarget;
                peakSlotScoreFrac = slotScoreFrac;
            }
            const bool inOcc = q2RestirHintListContainsOcc(visCtx, domLi);
            const bool inVis = q2RestirHintListContainsVis(visCtx, domLi);
            if (inOcc)
            {
                vis[topFilled] = domTarget * (inVis ? Q2_RESTIR_VIS_PENUMBRA_WEIGHT
                                                    : Q2_RESTIR_VIS_UMBRA_WEIGHT);
            }
            else if (inVis)
            {
                vis[topFilled] = domTarget;
                bestKnownVisTarget = max(bestKnownVisTarget, domTarget);
            }
            else
            {
                vis[topFilled] = domTarget;
                needsScreenCheckMask |= (1u << topFilled);
            }
            topFilled++;
        }

        prep.topCount = topFilled;
        prep.suffixStart = scanSlot;
        prep.topEndCdf = prevScanCdf;

        const uint perfTier = q2GetPerfTier();
        const uint maxMarches = (perfTier >= 2u) ? 0u : ((perfTier == 1u) ? 1u : 4u);
        const bool skipScreenMarches =
            (maxMarches == 0u) ||
            (prep.topCount <= 1u && prep.gridInfo.fastCount <= prep.suffixStart && !prep.gridInfo.hasTail);
        uint marchesUsed = 0u;
        uint lastPosSlot = 0u;
        [unroll]
        for (uint b2 = 0u; b2 < Q2_RESTIR_TOP_SLOTS; b2++)
        {
            if (b2 < prep.topCount && unocc[b2] > 0.0)
            {
                if (!skipScreenMarches &&
                    (needsScreenCheckMask & (1u << b2)) != 0u &&
                    visCtx.screenMarchValid &&
                    marchesUsed < maxMarches &&
                    unocc[b2] > bestKnownVisTarget * 0.35)
                {
                    float3 repCenter;
                    float  repRadius;
                    q2DecodeLightRepresentativeSphere(lightSources[ids[b2]], repCenter, repRadius);
                    const float marchVis = q2RestirScreenMarchSphereVis(
                        repCenter, repRadius, visCtx);
                    vis[b2] = unocc[b2] * marchVis;
                    if (marchVis > 0.5)
                    {
                        bestKnownVisTarget = max(bestKnownVisTarget, vis[b2]);
                    }
                    else if (outScreenOccHintLight == uint(LIGHT_INDEX_NONE) && ids[b2] < 4096u)
                    {
                        outScreenOccHintLight = ids[b2];
                    }
                    marchesUsed++;
                }
                prep.topVisSum += vis[b2];
                if (vis[b2] > 0.0)
                {
                    prep.topPosUnoccSum += unocc[b2];
                }
                lastPosSlot = b2;
                if (vis[b2] >= unocc[b2] * 0.10)
                {
                    prep.unoccTopCount++;
                }
            }
        }

        prep.topIdsLo = uint4(ids[0], ids[1], ids[2], ids[3]);
        prep.topIdsHi = uint4(ids[4], ids[5], ids[6], ids[7]);
        prep.topUnoccLo = float4(unocc[0], unocc[1], unocc[2], unocc[3]);
        prep.topUnoccHi = float4(unocc[4], unocc[5], unocc[6], unocc[7]);

        if (prep.topVisSum > 0.0)
        {
            const float invVisSum = 1.0 / prep.topVisSum;
            float cdf[Q2_RESTIR_TOP_SLOTS];
            float runVis = 0.0;
            [unroll]
            for (uint c = 0u; c < Q2_RESTIR_TOP_SLOTS; c++)
            {
                runVis += vis[c];
                cdf[c] = (c >= lastPosSlot) ? 1.0 : saturate(runVis * invVisSum);
            }
            prep.topCdfLo = float4(cdf[0], cdf[1], cdf[2], cdf[3]);
            prep.topCdfHi = float4(cdf[4], cdf[5], cdf[6], 1.0);
        }

        if (prep.gridInfo.fastCount > prep.suffixStart)
        {
            const uint maxSuffixCdf =
                (q2LightGridIds[prep.gridInfo.base + prep.gridInfo.fastCount - 1u] >> 16u) & 0x3FFFu;
            prep.suffixCount = prep.gridInfo.fastCount - prep.suffixStart;
            prep.suffixCdf = (maxSuffixCdf > prep.topEndCdf) ? (maxSuffixCdf - prep.topEndCdf) : 0u;

            const float rawSuffixFrac = float(prep.suffixCdf) * totalCdfInv;
            const float unifSuffixFrac = float(prep.suffixCount) * (slotUnifPad * 4.0);
            const float suffixScoreFrac =
                max(saturate((rawSuffixFrac - 0.25 * unifSuffixFrac) * (1.0 / 0.75)),
                    rawSuffixFrac * 0.02);
            const float fullRate = topAllUnoccSum / max(topScoreFracSum, 1e-3);
            float calRate = fullRate;
            if (prep.topCount >= 3u && topScoreFracSum > peakSlotScoreFrac + 1e-4)
            {
                const float nonPeakRate =
                    max(topAllUnoccSum - maxTopUnocc, 0.0) / (topScoreFracSum - peakSlotScoreFrac);
                calRate = clamp(nonPeakRate, 0.05 * fullRate, fullRate);
            }
            const float suffixMassEst = calRate * suffixScoreFrac;
            prep.tailTargetEst = suffixMassEst / float(max(prep.suffixCount, 1u));
        }
    }

    prep.sunTarget = q2RestirSunAvailable() ? q2RestirSunTarget(params) : 0.0;
    prep.sunHint = sunHint;
    return prep;
}

// Draws exact Binomial(n, q256 / 256) in O(1) for n <= 64 via 8 dyadic bit steps and countbits.
uint q2SampleBinomial64Dyadic8(const uint n, const uint q256, const uint seed, const uint saltBase)
{
    if (n == 0u || q256 == 0u)
    {
        return 0u;
    }
    if (q256 >= 256u)
    {
        return n;
    }
    if (n <= 8u)
    {
        const uint w0 = wellonsLowBias32(seed + saltBase);
        const uint w1 = (n > 4u) ? wellonsLowBias32(seed + saltBase + 1u) : 0u;
        uint hits = 0u;
        [unroll]
        for (uint i = 0u; i < 4u; i++)
        {
            if (i < n && ((w0 >> (i * 8u)) & 0xFFu) < q256)
            {
                hits++;
            }
        }
        if (n > 4u)
        {
            [unroll]
            for (uint j = 0u; j < 4u; j++)
            {
                if ((j + 4u) < n && ((w1 >> (j * 8u)) & 0xFFu) < q256)
                {
                    hits++;
                }
            }
        }
        return hits;
    }

    uint2 acc = uint2(0u, 0u);
    [unroll]
    for (uint b = 0u; b < 8u; b++)
    {
        const uint2 rndWord = uint2(
            wellonsLowBias32(seed + saltBase + b * 2u),
            wellonsLowBias32(seed + saltBase + b * 2u + 1u));
        if (((q256 >> b) & 1u) != 0u)
        {
            acc |= rndWord;
        }
        else
        {
            acc &= rndWord;
        }
    }

    const uint loMask = (n >= 32u) ? 0xFFFFFFFFu : ((1u << n) - 1u);
    const uint hiMask = (n > 32u) ? ((n >= 64u) ? 0xFFFFFFFFu : ((1u << (n - 32u)) - 1u)) : 0u;
    return countbits(acc.x & loMask) + countbits(acc.y & hiMask);
}

// Stage-1 lightweight remainder proposer: O(1) 2-tier direct indexing over cell suffix slots +
// tail pool + visCtx hint lookup, with zero lightSources reads and zero suffix binary searches.
void q2ProposeRemainderStage1(const Q2RestirCanonicalPrep prep,
                              const Q2RestirCandidateVisContext visCtx,
                              const float2 rng,
                              const float pTailGivenRem,
                              const bool hasSuffix,
                              const bool isUniformFallback,
                              const bool useCdfSearch,
                              out uint outLightIndex,
                              out float outP1Proxy,
                              out float outW1,
                              out float outHintVis)
{
    outLightIndex = uint(LIGHT_INDEX_NONE);
    outP1Proxy = 0.0;
    outW1 = 0.0;
    outHintVis = 1.0;

    if (isUniformFallback)
    {
        if (prep.count == 0u)
        {
            return;
        }
        const uint li = (uint)LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET +
            min((uint)(rng.y * float(prep.count)), prep.count - 1u);
        const float hintVis = q2RestirLookupHintVis(li, visCtx);
        outLightIndex = li;
        outHintVis = hintVis;
        outP1Proxy = (1.0 / float(prep.count)) * hintVis;
        outW1 = hintVis;
        return;
    }

    const Q2GridRestirCellInfo info = prep.gridInfo;
    if (info.hasTail && (!hasSuffix || rng.x < pTailGivenRem))
    {
        uint chosenTailLight = info.tailLight;
        float chosenTailInvProb = info.tailInvProb;
        if (info.isTailPool &&
            !q2ReadLightGridTailPoolWithU(info.cell, info.tailPoolEncoded, rng.y, chosenTailLight, chosenTailInvProb))
        {
            return;
        }

        if (q2RestirIsRegularLight(chosenTailLight) && chosenTailInvProb > 0.0)
        {
            const float hintVis = q2RestirLookupHintVis(chosenTailLight, visCtx);
            const float effPTail = hasSuffix ? max(pTailGivenRem, 1e-6) : 1.0;
            outLightIndex = chosenTailLight;
            outHintVis = hintVis;
            outP1Proxy = (effPTail / chosenTailInvProb) * hintVis;
            outW1 = hintVis;
        }
        return;
    }

    if (!hasSuffix)
    {
        return;
    }

    const float uSuf = clamp(rng.y, 0.0, 0.999999);
    uint slot = prep.suffixStart;
    float qTier = 1.0;
    if (useCdfSearch)
    {
        if (prep.suffixCdf > 0u)
        {
            const uint targetCdf =
                prep.topEndCdf + min(uint(uSuf * float(prep.suffixCdf)) + 1u, prep.suffixCdf);
            uint lo = prep.suffixStart;
            uint hi = info.fastCount - 1u;

            for (uint step = 0u; step < 7u; step++)
            {
                if (lo >= hi)
                {
                    break;
                }
                const uint mid = (lo + hi) >> 1u;
                const uint midCdf = (q2LightGridIds[info.base + mid] >> 16u) & 0x3FFFu;
                if (midCdf < targetCdf)
                {
                    lo = mid + 1u;
                }
                else
                {
                    hi = mid;
                }
            }
            slot = lo;
        }
        else
        {
            slot = prep.suffixStart + min(uint(uSuf * float(prep.suffixCount)), prep.suffixCount - 1u);
        }
    }
    else
    {
        const uint nearCount = min(prep.suffixCount, 16u);
        const uint farCount = prep.suffixCount - nearCount;
        const float pNear = (farCount > 0u) ? 0.65 : 1.0;
        if (uSuf < pNear)
        {
            const float uLocal = clamp(uSuf / pNear, 0.0, 0.999999);
            slot = prep.suffixStart + min(uint(uLocal * float(nearCount)), nearCount - 1u);
            qTier = pNear / float(nearCount);
        }
        else
        {
            const float uLocal = clamp((uSuf - pNear) / max(1.0 - pNear, 1e-6), 0.0, 0.999999);
            slot = prep.suffixStart + nearCount + min(uint(uLocal * float(farCount)), farCount - 1u);
            qTier = (1.0 - pNear) / float(farCount);
        }
    }

    const uint packedCur = q2LightGridIds[info.base + slot];
    if (((packedCur >> Q2_LIGHT_GRID_ID_TYPE_SHIFT) & Q2_LIGHT_GRID_ID_TYPE_MASK) !=
        uint(Q2_LIGHT_GRID_ID_TYPE_LIGHT))
    {
        return;
    }

    const uint li = packedCur & Q2_LIGHT_GRID_ID_INDEX_MASK;
    if (!q2RestirIsRegularLight(li))
    {
        return;
    }

    float binProb = 1.0 / float(prep.suffixCount);
    if (prep.suffixCdf > 0u)
    {
        const uint curCdf = (packedCur >> 16u) & 0x3FFFu;
        const uint prevCdf = (slot > prep.suffixStart)
            ? ((q2LightGridIds[info.base + slot - 1u] >> 16u) & 0x3FFFu)
            : prep.topEndCdf;
        const uint effPrev = max(prevCdf, prep.topEndCdf);
        const uint binWidth = (curCdf > effPrev) ? (curCdf - effPrev) : 1u;
        binProb = float(binWidth) / float(prep.suffixCdf);
    }

    const float pSufGivenRem = info.hasTail ? max(1.0 - pTailGivenRem, 1e-6) : 1.0;
    const float hintVis = q2RestirLookupHintVis(li, visCtx);
    outLightIndex = li;
    outHintVis = hintVis;
    outP1Proxy = pSufGivenRem * binProb * hintVis;
    outW1 = useCdfSearch ? hintVis : ((binProb / max(qTier, 1e-12)) * hintVis);
}

// Samples this pixel's canonical candidates via O(1) analytical Top-8 folding + O(log2 M)
// two-stage hierarchical Chained RIS on the remainder (zero texture/depth loads inside any
// M-loop and at most floor(log2(M)) lightSources/BRDF evaluations per pixel).
ShRestirReservoir q2RestirSampleCanonicalFilteredEx(const uint seed, const uint canonSeed16,
                                                    const int gridCell,
                                                    const Q2RestirShadeParams params,
                                                    const uint sunHint,
                                                    const Q2RestirCandidateVisContext visCtx,
                                                    out float outUnoccludedMeanW,
                                                    out uint outScreenOccHintLight)
{
    ShRestirReservoir reservoir = q2RestirMakeEmpty();
    outUnoccludedMeanW = 0.0;

    const Q2RestirCanonicalPrep prep = q2RestirPrepareCanonical(
        gridCell, params, sunHint, visCtx, outScreenOccHintLight);
    float totalUnoccW = 0.0;
    float chosenUnoccTarget = 0.0;

    const bool isEmptyValidCell =
        (prep.gridCell >= 0) && (prep.gridInfo.fastCount == 0u) && !prep.gridInfo.hasTail;
    if (prep.candidates > 0u && !isEmptyValidCell)
    {
        const Q2GridRestirCellInfo info = prep.gridInfo;
        const bool validGridFast = (prep.gridCell >= 0 && info.totalCdf > 0u && info.fastCount > 0u);
        const bool hasTop = validGridFast && (prep.topVisSum > 0.0) && (prep.topCount > 0u);
        const bool hasSuffix = validGridFast && (prep.suffixCount > 0u);
        const bool hasTail = (prep.gridCell >= 0) && info.hasTail;
        const bool isUniformFallback = (prep.gridCell < 0) || (!validGridFast && !hasTail);

        const float effectiveBeta = hasTail
            ? ((info.fastCount == 0u || !validGridFast)
                   ? 1.0
                   : ((prep.unoccTopCount == 0u && prep.topVisSum > 0.0)
                          ? max(info.tailBeta, 0.25)
                          : info.tailBeta))
            : 0.0;

        float pTopInsideFast = 0.0;
        if (hasTop)
        {
            if (!hasSuffix)
            {
                pTopInsideFast = 1.0;
            }
            else if (prep.unoccTopCount == 0u)
            {
                pTopInsideFast = Q2_RESTIR_OCC_PREFIX_PROB;
            }
            else
            {
                pTopInsideFast = clamp(
                    prep.topVisSum / max(prep.topVisSum + float(prep.suffixCount) * prep.tailTargetEst, 1e-12),
                    0.68, 0.995);
            }
        }

        const float pTopIdeal = hasTop ? ((1.0 - effectiveBeta) * pTopInsideFast) : 0.0;
        const float pRemIdeal = clamp(1.0 - pTopIdeal, 0.0, 1.0);
        const bool hasRem = hasSuffix || hasTail || isUniformFallback;

        if (!hasTop && !hasRem)
        {
            reservoir.sampleCount = prep.candidates;
        }
        else
        {
        uint qRem256 = 0u;
        if (!hasTop || pTopIdeal <= 0.0)
        {
            qRem256 = 256u;
        }
        else if (hasRem && pRemIdeal > 0.0)
        {
            qRem256 = clamp(uint(round(pRemIdeal * 256.0)), 1u, 255u);
        }

        const float pRemActual = float(qRem256) * (1.0 / 256.0);
        const float pTopActual = float(256u - qRem256) * (1.0 / 256.0);
        const float pTailGivenRem = (hasTail && hasSuffix)
            ? clamp(effectiveBeta / max(pRemActual, 1e-6), 0.05, 0.95)
            : (hasTail ? 1.0 : 0.0);

        const uint mRem = q2SampleBinomial64Dyadic8(prep.candidates, qRem256, seed, 304u);
        const uint mTop = prep.candidates - mRem;

        uint  topChosenId = uint(LIGHT_INDEX_NONE);
        float topChosenUnocc = 0.0;
        if (mTop > 0u && hasTop && pTopActual > 0.0)
        {
            const float uTop = clamp(rnd24(seed, Q2_RNG_RESTIR_BASE), 0.0, 0.999999);
            const uint4 geLo = select((uTop >= prep.topCdfLo), uint4(1u, 1u, 1u, 1u), uint4(0u, 0u, 0u, 0u));
            const uint4 geHi = select((uTop >= prep.topCdfHi), uint4(1u, 1u, 1u, 1u), uint4(0u, 0u, 0u, 0u));
            const uint chosenB = min(geLo.x + geLo.y + geLo.z + geLo.w + geHi.x + geHi.y + geHi.z,
                                     prep.topCount - 1u);

            const uint li = q2SelectUint8(prep.topIdsLo, prep.topIdsHi, chosenB);
            const float curCdfNorm = q2SelectFloat8(prep.topCdfLo, prep.topCdfHi, chosenB);
            const float prevCdfNorm = (chosenB > 0u)
                ? q2SelectFloat8(prep.topCdfLo, prep.topCdfHi, chosenB - 1u)
                : 0.0;
            const float candProb = max(curCdfNorm - prevCdfNorm, 0.0);
            const float unoccTarget = q2SelectFloat8(prep.topUnoccLo, prep.topUnoccHi, chosenB);
            const float visTarget = candProb * prep.topVisSum;
            const float singleVisW = (visTarget > 0.0)
                ? min(prep.topVisSum / pTopActual, visTarget * 1024.0)
                : 0.0;

            reservoir.sampleCount = mTop;
            if (q2RestirIsRegularLight(li) && unoccTarget > 0.0 && visTarget > 0.0 && singleVisW > 0.0)
            {
                topChosenId = li;
                topChosenUnocc = unoccTarget;
                chosenUnoccTarget = unoccTarget;
                reservoir.lightIndex = q2RestirPackLightSample(li, canonSeed16);
                reservoir.selectedTarget = visTarget;
                reservoir.weightSum = singleVisW * float(mTop);
            }
            totalUnoccW += float(mTop) * (prep.topPosUnoccSum / pTopActual);
        }

        if (mRem > 0u && pRemActual > 0.0)
        {
            if (mRem <= 2u)
            {
                for (uint s = 0u; s < mRem; s++)
                {
                    const uint salt = 320u + s * 4u;
                    const float2 propRng = float2(rnd24(seed, salt), rnd24(seed, salt + 1u));

                    uint  candLi = uint(LIGHT_INDEX_NONE);
                    float candP1 = 0.0;
                    float candW1 = 0.0;
                    float candHintVis = 1.0;
                    q2ProposeRemainderStage1(prep, visCtx, propRng, pTailGivenRem, hasSuffix,
                                             isUniformFallback, true, candLi, candP1, candW1, candHintVis);

                    float stratumVisW = 0.0;
                    float subUnoccTarget = 0.0;
                    float subVisTarget = 0.0;
                    if (candW1 > 0.0 && candP1 > 0.0 && q2RestirIsRegularLight(candLi))
                    {
                        if (candLi == topChosenId && topChosenUnocc > 0.0)
                        {
                            subUnoccTarget = topChosenUnocc;
                        }
                        else if (q2RestirIsUsable(reservoir) && candLi == q2RestirLightId(reservoir.lightIndex))
                        {
                            subUnoccTarget = chosenUnoccTarget;
                        }
                        else
                        {
                            subUnoccTarget = q2RestirTargetPrecomp(lightSources[candLi], params);
                        }

                        subVisTarget = subUnoccTarget * candHintVis;
                        const float stratumInvPdfSum = min(candW1 / (pRemActual * candP1), 1024.0);
                        totalUnoccW += subUnoccTarget * stratumInvPdfSum;
                        stratumVisW = subVisTarget * stratumInvPdfSum;
                    }

                    reservoir.sampleCount += 1u;
                    reservoir.weightSum += stratumVisW;
                    if (stratumVisW > 0.0 && subVisTarget > 0.0 &&
                        rnd16(seed, 576u + s) * reservoir.weightSum < stratumVisW)
                    {
                        reservoir.lightIndex = q2RestirPackLightSample(candLi, canonSeed16);
                        reservoir.selectedTarget = subVisTarget;
                        chosenUnoccTarget = subUnoccTarget;
                    }
                }
            }
            else
            {
                const uint maxStrata = min(max(1u, firstbithigh(max(prep.candidates, 1u))), 3u);
                const uint numStrata = min(mRem, maxStrata);
                const uint baseSize = mRem / numStrata;
                const uint extra = mRem - baseSize * numStrata;
                uint remOrd = 0u;

                for (uint s = 0u; s < numStrata; s++)
                {
                    const uint ms = baseSize + ((s < extra) ? 1u : 0u);
                    uint  subLi = uint(LIGHT_INDEX_NONE);
                    float subW1Sum = 0.0;
                    float subP1Sel = 0.0;
                    float subHintVis = 1.0;

                    for (uint r = 0u; r < ms; r++)
                    {
                        const uint rngWord = wellonsLowBias32(seed + 320u + remOrd);
                        remOrd++;
                        const float2 propRng = float2(
                            float(rngWord & 0x7FFu) * (1.0 / 2048.0),
                            float((rngWord >> 11u) & 0x7FFu) * (1.0 / 2048.0));

                        uint  candLi = uint(LIGHT_INDEX_NONE);
                        float candP1 = 0.0;
                        float candW1 = 0.0;
                        float candHintVis = 1.0;
                        q2ProposeRemainderStage1(prep, visCtx, propRng, pTailGivenRem, hasSuffix,
                                                 isUniformFallback, false, candLi, candP1, candW1, candHintVis);
                        if (candW1 > 0.0 && candP1 > 0.0 && q2RestirIsRegularLight(candLi))
                        {
                            subW1Sum += candW1;
                            const float uReservoir = float((rngWord >> 22u) & 0x3FFu) * (1.0 / 1024.0);
                            if (uReservoir * subW1Sum < candW1)
                            {
                                subLi = candLi;
                                subP1Sel = candP1;
                                subHintVis = candHintVis;
                            }
                        }
                    }

                    float stratumVisW = 0.0;
                    float subUnoccTarget = 0.0;
                    float subVisTarget = 0.0;
                    if (q2RestirIsRegularLight(subLi) && subP1Sel > 0.0 && subW1Sum > 0.0)
                    {
                        if (subLi == topChosenId && topChosenUnocc > 0.0)
                        {
                            subUnoccTarget = topChosenUnocc;
                        }
                        else if (q2RestirIsUsable(reservoir) && subLi == q2RestirLightId(reservoir.lightIndex))
                        {
                            subUnoccTarget = chosenUnoccTarget;
                        }
                        else
                        {
                            const ShLightEncoded candEncoded = lightSources[subLi];
                            if (prep.gridCell >= 0 || candEncoded.lightType != LIGHT_TYPE_DTAL_GROUP ||
                                length(params.position - candEncoded.data_2.xyz) <= candEncoded.data_0.z + candEncoded.data_1.w)
                            {
                                subUnoccTarget = q2RestirTargetPrecomp(candEncoded, params);
                            }
                        }

                        subVisTarget = subUnoccTarget * subHintVis;
                        const float stratumInvPdfSum = min(subW1Sum / (pRemActual * subP1Sel), float(ms) * 1024.0);
                        totalUnoccW += subUnoccTarget * stratumInvPdfSum;
                        stratumVisW = subVisTarget * stratumInvPdfSum;
                    }

                    reservoir.sampleCount += ms;
                    reservoir.weightSum += stratumVisW;
                    if (stratumVisW > 0.0 && subVisTarget > 0.0 &&
                        rnd16(seed, 576u + s) * reservoir.weightSum < stratumVisW)
                    {
                        reservoir.lightIndex = q2RestirPackLightSample(subLi, canonSeed16);
                        reservoir.selectedTarget = subVisTarget;
                        chosenUnoccTarget = subUnoccTarget;
                    }
                }
            }
        }
        }
    }

    if (q2RestirIsUsable(reservoir) && chosenUnoccTarget > 0.0)
    {
        const float unbiasedW = q2RestirWeight(reservoir);
        reservoir.selectedTarget = chosenUnoccTarget;
        reservoir.weightSum = unbiasedW * float(reservoir.sampleCount) * chosenUnoccTarget;
    }

    const float localMeanW = (prep.candidates > 0u) ? (totalUnoccW / float(prep.candidates)) : 0.0;
    outUnoccludedMeanW = localMeanW + prep.sunTarget;

    if (q2RestirSunAvailable())
    {
        float sunProb = (prep.sunTarget > 0.0 && localMeanW > 0.0)
            ? (prep.sunTarget / (prep.sunTarget + localMeanW))
            : ((prep.sunTarget > 0.0) ? 1.0 : 0.0);
        if (prep.sunTarget > 0.0 && localMeanW > 0.0)
        {
            if (prep.sunHint == Q2_RESTIR_SUN_HINT_VISIBLE)
            {
                sunProb = clamp(max(sunProb, 0.50), 0.50, 0.90);
            }
            else if (prep.sunHint == Q2_RESTIR_SUN_HINT_OTHER)
            {
                sunProb = min(sunProb, 0.12);
            }
            else
            {
                sunProb = clamp(sunProb, 0.10, 0.85);
            }
        }
        q2RestirMixSunCandidate(
            reservoir,
            q2RestirPackLightSample(uint(LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET), canonSeed16),
            prep.sunTarget, sunProb, rnd16(seed, Q2_RNG_RESTIR_SUN));
    }

    // Decouple Pairwise MIS confidence from the initial RIS candidate count M: regardless of
    // whether M=1 or M=64 unoccluded candidates were streamed, this pixel traces one canonical
    // visibility ray. Normalizing confidence before visibility keeps W and Pairwise MIS strictly
    // unbiased while preventing high M from crushing temporal (<=16) and spatial (<=4+4) history.
    q2RestirSetConfidence(reservoir, Q2_RESTIR_CANONICAL_CONFIDENCE);

    return reservoir;
}

ShRestirReservoir q2RestirSampleCanonicalFiltered(const uint seed, const uint canonSeed16,
                                                  const int gridCell,
                                                  const Q2RestirShadeParams params,
                                                  const uint sunHint,
                                                  const Q2RestirCandidateVisContext visCtx,
                                                  out float outUnoccludedMeanW)
{
    uint unusedScreenOccHintLight = uint(LIGHT_INDEX_NONE);
    return q2RestirSampleCanonicalFilteredEx(
        seed, canonSeed16, gridCell, params, sunHint, visCtx, outUnoccludedMeanW, unusedScreenOccHintLight);
}

ShRestirReservoir q2RestirSampleCanonical(const uint seed, const uint canonSeed16, const uint cluster,
                                          const int gridCell, const Q2RestirShadeParams params,
                                          const uint sunHint, out float outUnoccludedMeanW)
{
    Q2RestirCandidateVisContext emptyVisCtx = (Q2RestirCandidateVisContext)0;
    return q2RestirSampleCanonicalFiltered(
        seed, canonSeed16, gridCell, params, sunHint, emptyVisCtx, outUnoccludedMeanW);
}

// The current-frame surface terms a spatial tap needs; the rest of fetchGbufferSurface (albedo,
// emission, view direction) is not read by the reuse.
Surface q2RestirFetchTapSurface(const int2 pix, out float outMetallic)
{
    Surface s = (Surface)0;
    const float4 posEnc = framebufSurfacePosition_Sampled.Load(int3(pix, 0));
    s.position = posEnc.xyz;
    s.instCustomIndex = asuint(posEnc.a);
    const float2 mr = framebufMetallicRoughness_Sampled.Load(int3(pix, 0)).xy;
    outMetallic = mr.x;
    s.roughness = mr.y;
    s.normalGeom = texelFetchNormalGeometry(pix);
    s.normal = texelFetchNormal(pix);
    s.cluster = unpackQ2Cluster(framebufQ2Cluster_Sampled.Load(int3(pix, 0)).r);
    return s;
}

// Pass 2: merge two frame-rotated neighbours' initial+temporal reservoirs of THIS frame.
void q2RestirSpatialReuse(inout ShRestirReservoir reservoir, const uint seed, const int2 pix,
                          const int2 regularPix, const Surface surf,
                          const Q2RestirShadeParams curParams)
{
    const uint2 resolution = q2RestirResolution();
    const uint lightTotal = globalUniform.lightCount + (q2RestirSunAvailable() ? 1u : 0u);
    if (resolution.x == 0u || resolution.y == 0u || lightTotal <= 1u)
    {
        return;
    }

    const bool isSplitSurface = framebufThroughput_Sampled.Load(int3(pix, 0)).a > 0.5;
    const int2 maxPixel = int2(resolution) - int2(1, 1);

    const bool singleTap = (q2GetPerfTier() >= 1u);
    const uint numTaps = singleTap ? 1u : Q2_RESTIR_SPATIAL_TAPS;
    for (uint tap = 0u; tap < numTaps; tap++)
    {
        const int2 offset = q2RestirSpatialOffset(tap, singleTap);
        const int2 tapPacked = clamp(regularPix + offset, int2(0, 0), maxPixel);

        if (all(tapPacked == pix) || isSkyPix(tapPacked))
        {
            continue;
        }

        const bool tapSplit = framebufThroughput_Sampled.Load(int3(tapPacked, 0)).a > 0.5;
        if (tapSplit != isSplitSurface)
        {
            continue;
        }

        uint tapFlags;
        uint tapCanonical;
        const ShRestirReservoir source = q2RestirLoadIntermediate(tapPacked, tapFlags, tapCanonical);
        if ((tapFlags & Q2_RESTIR_FLAG_NO_SPATIAL) != 0u || !q2RestirHasValidHistory(source))
        {
            continue;
        }

        float tapMetallic = 0.0;
        const Surface tapSurface = q2RestirFetchTapSurface(tapPacked, tapMetallic);
        if (!q2RestirSurfaceMatches(tapSurface, surf, isSplitSurface))
        {
            continue;
        }

        const float3 tapViewDir = isSplitSurface
            ? surf.toViewerDir
            : safeNormalize(globalUniform.cameraPosition.xyz - tapSurface.position);
        const Q2RestirShadeParams tapParams =
            q2MakeRestirShadeParamsFull(tapSurface, tapMetallic, tapViewDir, tapSurface.cluster, curParams.allowBackFace);

        q2RestirMergeSource(reservoir, source, curParams, tapParams, 4u, false, 0.0,
                            rnd16(seed, Q2_RNG_RESTIR_SPATIAL_BASE + tap));
    }
}

uint q2ReplayGradientRestir(const int2 pix, const uint canonSeed16, const int gridCell,
                            const Q2RestirShadeParams params, out ShRestirReservoir outReservoir)
{
    outReservoir = q2RestirMakeEmpty();

    const uint2 resolution = q2RestirResolution();
    if (resolution.x == 0u || resolution.y == 0u ||
        globalUniform.frameId == 0u || globalUniform.restirParams.z != 0u ||
        (globalUniform.lightCount == 0u && !q2RestirSunAvailable()) ||
        globalUniform.fltEnable.x < 0.5 || globalUniform.fltEnable.y >= 0.5 ||
        !q2InGradBounds(pix, int(resolution.x), int(resolution.y)))
    {
        return Q2_RESTIR_REPLAY_FALLBACK;
    }

    const uint gradWord = framebufQ2GradSmplPos_Sampled.Load(int3(pix / Q2_GRAD_DWN, 0)).r;
    if ((gradWord & (1u << 31)) == 0u)
    {
        return Q2_RESTIR_REPLAY_FALLBACK;
    }

    const int2 maxPixel = int2(resolution) - int2(1, 1);
    const int2 prevCheckerPix = clamp(
        int2(int((gradWord >> 6u) & 0xFFFu), int((gradWord >> 18u) & 0xFFFu)),
        int2(0, 0), maxPixel);
    uint unusedPrevOcc;
    ShRestirReservoir history = q2RestirLoadFinal(prevCheckerPix, resolution, unusedPrevOcc);
    const float maxWeight = q2RestirMaxWeight(gridCell, globalUniform.lightCount);

    if (q2RestirIsValidZero(history))
    {
        const uint occludedLight = history.lightIndex & 0xFFFFu;
        const float packedReplayW = f16tof32((history.lightIndex >> 16u) & 0xFFFFu);
        if (occludedLight < 4096u && isfinite(packedReplayW) && packedReplayW > 0.0)
        {
            const uint remappedOcc = q2RestirRemapPrevLight(occludedLight);
            if (remappedOcc != uint(LIGHT_INDEX_NONE))
            {
                const float curTargetOcc = q2RestirIsSun(remappedOcc)
                    ? (q2RestirSunAvailable() ? q2RestirSunTarget(params) : 0.0)
                    : q2RestirTargetForIndex(remappedOcc, params);
                if (curTargetOcc > 0.0)
                {
                    const float replayW = min(packedReplayW, maxWeight);
                    outReservoir.lightIndex = q2RestirPackLightSample(remappedOcc, canonSeed16);
                    outReservoir.sampleCount = min(history.sampleCount, 16u);
                    outReservoir.selectedTarget = curTargetOcc;
                    outReservoir.weightSum = curTargetOcc * float(outReservoir.sampleCount) * replayW;
                    return Q2_RESTIR_REPLAY_OK;
                }
            }
        }

        if (globalUniform.finalGatherParams.z > 0u)
        {
            return Q2_RESTIR_REPLAY_FALLBACK;
        }

        outReservoir.sampleCount = min(history.sampleCount, 16u);
        return Q2_RESTIR_REPLAY_OCCLUDED;
    }

    if (!q2RestirIsUsable(history))
    {
        return Q2_RESTIR_REPLAY_FALLBACK;
    }

    const uint prevSeed16 = q2RestirSampleSeed16(history.lightIndex);
    const uint remapped = q2RestirRemapPrevLight(q2RestirLightId(history.lightIndex));
    if (remapped == uint(LIGHT_INDEX_NONE))
    {
        return Q2_RESTIR_REPLAY_FALLBACK;
    }

    const float replayWeight = min(q2RestirWeight(history), maxWeight);
    const float curTarget = q2RestirTargetForIndex(remapped, params);

    history.lightIndex = q2RestirPackLightSample(remapped, prevSeed16);
    q2RestirClampSamples(history, 16u);
    if (curTarget > 0.0)
    {
        history.selectedTarget = curTarget;
        history.weightSum = curTarget * float(history.sampleCount) * replayWeight;
    }
    else
    {
        history.lightIndex = uint(LIGHT_INDEX_NONE);
        history.weightSum = 0.0;
        history.selectedTarget = 0.0;
    }

    outReservoir = history;
    return Q2_RESTIR_REPLAY_OK;
}

#endif
