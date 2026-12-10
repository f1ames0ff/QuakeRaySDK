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
// sampleCount: the canonical light index (15 bits, LIGHT_INDEX_NONE fits), whether pass 1 traced
// it fully visible or fully occluded, and the gradient-replay routing. Readers mask the count.
#define Q2_RESTIR_COUNT_MASK          0xFFu
#define Q2_RESTIR_FLAG_CANON_VISIBLE  (1u << 8)
#define Q2_RESTIR_FLAG_CANON_OCCLUDED (1u << 9)
#define Q2_RESTIR_FLAG_NO_SPATIAL     (1u << 10)
#define Q2_RESTIR_FLAG_STORE_EMPTY    (1u << 11)
#define Q2_RESTIR_FLAG_MASK           0xFF00u
#define Q2_RESTIR_CANON_SHIFT         16u
#define Q2_RESTIR_CANON_MASK          0x7FFFu

// Distance of the stand-in sphere the sun's selection weight is evaluated against: far enough
// that the direction is constant over a surface, near enough to stay well inside float range.
#define Q2_RESTIR_SUN_PROXY_DISTANCE 1024.0

struct Q2RestirShadeParams
{
    float3 position;
    float3 normal;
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
        const float dwCap = 0.5 * lerp(1.0, M_PI, saturate(lightArea * 2.0));
        if (light.dw > dwCap)
        {
            const float excess = light.dw - dwCap;
            light.dw = dwCap + excess / (1.0 + excess / dwCap);
        }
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

int2 q2RestirSpatialOffset(const uint tap)
{
    const uint rotatedTap = (tap + ((globalUniform.frameId & 1u) * 2u)) & 3u;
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

void q2RestirStore(const int2 pix, const ShRestirReservoir reservoir)
{
    q2RestirStoreSlot(Q2_RESTIR_SLOT_FINAL, pix, reservoir);
}

void q2RestirStoreEmpty(const int2 pix)
{
    q2RestirStoreSlot(Q2_RESTIR_SLOT_FINAL, pix, q2RestirMakeEmpty());
}

void q2RestirStoreIntermediate(const int2 pix, ShRestirReservoir reservoir, const uint flags,
                               const uint canonicalLight)
{
    q2RestirClampSamples(reservoir, Q2_RESTIR_COUNT_MASK);
    reservoir.sampleCount = (reservoir.sampleCount & Q2_RESTIR_COUNT_MASK) |
                            (flags & Q2_RESTIR_FLAG_MASK) |
                            (min(canonicalLight, Q2_RESTIR_CANON_MASK) << Q2_RESTIR_CANON_SHIFT);
    q2RestirStoreSlot(Q2_RESTIR_SLOT_INTERMEDIATE, pix, reservoir);
}

ShRestirReservoir q2RestirLoadIntermediate(const int2 pix, out uint flags, out uint canonicalLight)
{
    const uint2 resolution = q2RestirResolution();
    ShRestirReservoir reservoir = restirReservoirs[q2RestirSlotIndex(Q2_RESTIR_SLOT_INTERMEDIATE, pix, resolution)];
    flags = reservoir.sampleCount & Q2_RESTIR_FLAG_MASK;
    canonicalLight = (reservoir.sampleCount >> Q2_RESTIR_CANON_SHIFT) & Q2_RESTIR_CANON_MASK;
    reservoir.sampleCount &= Q2_RESTIR_COUNT_MASK;
    return reservoir;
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

float q2RestirTargetPrecomp(const ShLightEncoded encoded, const Q2RestirShadeParams params)
{
    if (encoded.lightType == LIGHT_TYPE_DIRECTIONAL)
    {
        return 0.0;
    }

    const float mass = min(q2LightSelectionMassPrecomp(
        encoded, params.position, params.normal, params.toViewerDir,
        params.reflectDir, params.baseAlpha,
        params.phongExp, params.phongScale, params.phongWeight), 2.0 * M_PI);
    if (!(mass > 0.0))
    {
        return 0.0;
    }

    return mass * max(getLuminance(encoded.color), 0.0);
}

// The selection-lobe parameters of a surface, from the same formulas for the current pixel, a
// reprojected previous-frame surface and a current-frame spatial neighbour.
Q2RestirShadeParams q2MakeRestirShadeParams(const Surface surf, const float metallic,
                                            const float3 toViewerDir, const uint cluster)
{
    Q2RestirShadeParams params;
    params.position = surf.position;
    params.normal = surf.normal;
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

    const bool sameLight = q2RestirIsUsable(source) && q2RestirIsUsable(reservoir) &&
                           (reservoir.lightIndex == source.lightIndex);
    float targetAtCur = 0.0;
    if (q2RestirIsUsable(source))
    {
        targetAtCur = sameLight
            ? reservoir.selectedTarget
            : q2RestirTargetForIndex(source.lightIndex, curParams);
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
               : q2RestirTargetForIndex(reservoir.lightIndex, srcParams))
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

// Pass 1: reproject and load the previous frame's final reservoir once, so its sun/local status
// can guide the unbiased canonical sun mixture probability before temporal merge.
bool q2RestirFetchTemporalHistory(const int2 pix, const int2 regularPix, const Surface surf,
                                  const Q2RestirShadeParams curParams,
                                  out ShRestirReservoir outHistory,
                                  out Q2RestirShadeParams outPrevParams,
                                  out uint outSunHint)
{
    outHistory = q2RestirMakeEmpty();
    outPrevParams = curParams;
    outSunHint = Q2_RESTIR_SUN_HINT_NONE;

    const uint2 resolution = q2RestirResolution();
    if (resolution.x == 0u || resolution.y == 0u ||
        globalUniform.frameId == 0u || globalUniform.restirParams.z != 0u)
    {
        return false;
    }

    const float2 resolutionF = float2(resolution);
    const float2 motion = framebufMotionDlss_Sampled.Load(int3(regularPix, 0)).rg;
    const float2 jitterDelta = float2(
        globalUniform.jitterX - globalUniform.jitterPrevX,
        globalUniform.jitterY - globalUniform.jitterPrevY);
    const bool isSplitSurface = framebufThroughput_Sampled.Load(int3(pix, 0)).a > 0.5;
    const int2 maxPixel = int2(resolution) - int2(1, 1);

    const int halfWidth = int(resolution.x) / 2;
    const int fieldLeft = (pix.x >= halfWidth) ? halfWidth : 0;
    const int fieldRight = (pix.x >= halfWidth) ? int(resolution.x) : halfWidth;

    bool reprojectionValid = false;
    int2 historyPacked = pix;

    if (!isSplitSurface)
    {
        const float2 currentUV = (float2(regularPix) + 0.5 + jitterDelta) / resolutionF;
        float2 previousUV = currentUV + motion;

        if (!all(isfinite(previousUV)))
        {
            previousUV = currentUV;
        }

        reprojectionValid =
            all(previousUV >= (float2)0.0) && all(previousUV < (float2)1.0);
        if (reprojectionValid)
        {
            const int2 historyRegular = clamp(int2(floor(previousUV * resolutionF)), int2(0, 0), maxPixel);
            historyPacked = getCheckerboardPix(historyRegular);
        }
    }
    else if (halfWidth > 0)
    {
        const float2 safeMotion = all(isfinite(motion)) ? motion : (float2)0.0;
        const float2 prevChecker =
            float2(pix) + 0.5 + float2(0.5 * jitterDelta.x, jitterDelta.y) +
            safeMotion * float2(float(halfWidth), resolutionF.y);

        reprojectionValid =
            prevChecker.x >= float(fieldLeft) && prevChecker.x < float(fieldRight) &&
            prevChecker.y >= 0.0 && prevChecker.y < resolutionF.y;
        if (reprojectionValid)
        {
            historyPacked = clamp(int2(floor(prevChecker)),
                                  int2(fieldLeft, 0), int2(fieldRight - 1, maxPixel.y));
        }
    }

    if (!reprojectionValid)
    {
        return false;
    }

    ShRestirReservoir history = restirReservoirs[q2RestirSlotIndex(Q2_RESTIR_SLOT_FINAL, historyPacked, resolution)];
    if (!q2RestirHasValidHistory(history))
    {
        return false;
    }

    if (q2RestirIsUsable(history))
    {
        history.lightIndex = q2RestirRemapPrevLight(history.lightIndex);
        if (history.lightIndex == uint(LIGHT_INDEX_NONE))
        {
            return false;
        }
        outSunHint = q2RestirIsSun(history.lightIndex)
            ? Q2_RESTIR_SUN_HINT_VISIBLE
            : Q2_RESTIR_SUN_HINT_OTHER;
    }
    else
    {
        outSunHint = Q2_RESTIR_SUN_HINT_OTHER;
    }

    float prevMetallic = 0.0;
    const Surface previousSurface = q2RestirFetchPrevSurface(historyPacked, prevMetallic);
    if ((surf.instCustomIndex & SURFACE_FLAG_MOVABLE) != (previousSurface.instCustomIndex & SURFACE_FLAG_MOVABLE))
    {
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
    if (!q2RestirSurfaceMatches(previousSurface, matchSurf, isSplitSurface))
    {
        return false;
    }

    const float3 prevViewDir = isSplitSurface
        ? surf.toViewerDir
        : safeNormalize(globalUniform.cameraPositionPrev.xyz - previousSurface.position);
    outPrevParams = q2MakeRestirShadeParams(previousSurface, prevMetallic, prevViewDir, curParams.cluster);
    outHistory = history;
    return true;
}

// Pass 1: the canonical reservoir of this pixel from the frame's own candidates, plus the
// unoccluded mean partition weight for temporal partition-drop clamping.
ShRestirReservoir q2RestirSampleCanonical(const uint seed, const uint cluster, const int gridCell,
                                          const Q2RestirShadeParams params, const uint sunHint,
                                          out float outUnoccludedMeanW)
{
    ShRestirReservoir reservoir = q2RestirMakeEmpty();
    outUnoccludedMeanW = 0.0;

    const uint count = globalUniform.lightCount;
    const uint candidates = (count > 0u)
        ? min(min(max(globalUniform.restirParams.y, 1u), count), Q2_RESTIR_MAX_CANDIDATES)
        : 0u;

    const Q2GridRestirCellInfo gridInfo = q2PrepareGridLightRestir(gridCell);

    for (uint j = 0u; j < candidates; j++)
    {
        const uint salt = (uint)Q2_RNG_RESTIR_BASE + j * 4u;
        const float2 propRng = float2(rnd24(seed, salt), rnd24(seed, salt + 1u));

        uint  lightIndex = uint(LIGHT_INDEX_NONE);
        float lightPdf = 0.0;

        if (gridCell >= 0)
        {
            q2ProposeGridLightRestirPrepared(gridInfo, propRng, lightIndex, lightPdf);
        }

        if (lightIndex == uint(LIGHT_INDEX_NONE) || !(lightPdf > 0.0))
        {
            lightIndex = (uint)LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET +
                min((uint)(rnd16(seed, salt + 2u) * float(count)), count - 1u);
            lightPdf = 1.0 / float(count);
        }

        const float target = (q2RestirIsUsable(reservoir) && lightIndex == reservoir.lightIndex)
            ? reservoir.selectedTarget
            : q2RestirTargetPrecomp(lightSources[lightIndex], params);
        const float weight = (lightPdf > 0.0 && target > 0.0)
            ? min(target / lightPdf, target * 1024.0)
            : 0.0;
        q2RestirAddSample(reservoir, lightIndex, weight, target, rnd16(seed, salt + 3u));
    }

    const float localMeanW = (candidates > 0u) ? (reservoir.weightSum / float(candidates)) : 0.0;
    const float sunTarget = q2RestirSunAvailable() ? q2RestirSunTarget(params) : 0.0;
    outUnoccludedMeanW = localMeanW + sunTarget;

    // Fold the sun into the canonical reservoir with a history-guided defensive probability
    // independent of frame t's RNG: strictly unbiased while avoiding sun-shadow starvation of
    // local torches and keeping sunlit pixels locked to the canonical ray.
    if (q2RestirSunAvailable())
    {
        float sunProb = (sunTarget > 0.0 && localMeanW > 0.0)
            ? (sunTarget / (sunTarget + localMeanW))
            : ((sunTarget > 0.0) ? 1.0 : 0.0);
        if (sunTarget > 0.0 && localMeanW > 0.0)
        {
            if (sunHint == Q2_RESTIR_SUN_HINT_VISIBLE)
            {
                sunProb = clamp(max(sunProb, 0.50), 0.50, 0.90);
            }
            else if (sunHint == Q2_RESTIR_SUN_HINT_OTHER)
            {
                sunProb = min(sunProb, 0.12);
            }
            else
            {
                sunProb = clamp(sunProb, 0.10, 0.85);
            }
        }
        q2RestirMixSunCandidate(reservoir, uint(LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET),
                                sunTarget, sunProb, rnd16(seed, Q2_RNG_RESTIR_SUN));
    }

    return reservoir;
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
    s.cluster = framebufQ2Cluster_Sampled.Load(int3(pix, 0)).r;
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
    const int halfWidth = int(resolution.x) / 2;
    if (isSplitSurface && halfWidth <= 0)
    {
        return;
    }
    const int fieldLeft = (pix.x >= halfWidth) ? halfWidth : 0;
    const int fieldRight = (pix.x >= halfWidth) ? int(resolution.x) : halfWidth;

    for (uint tap = 0u; tap < Q2_RESTIR_SPATIAL_TAPS; tap++)
    {
        int2 offset = q2RestirSpatialOffset(tap);
        int2 tapPacked;
        if (isSplitSurface)
        {
            offset.x >>= 1;
            tapPacked = clamp(pix + offset, int2(fieldLeft, 0), int2(fieldRight - 1, maxPixel.y));
        }
        else
        {
            tapPacked = getCheckerboardPix(clamp(regularPix + offset, int2(0, 0), maxPixel));
        }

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
            q2MakeRestirShadeParams(tapSurface, tapMetallic, tapViewDir, tapSurface.cluster);

        q2RestirMergeSource(reservoir, source, curParams, tapParams, 4u, false, 0.0,
                            rnd16(seed, Q2_RNG_RESTIR_SPATIAL_BASE + tap));
    }
}

uint q2ReplayGradientRestir(const int2 pix, const int gridCell, const Q2RestirShadeParams params,
                            out ShRestirReservoir outReservoir)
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
    ShRestirReservoir history = restirReservoirs[q2RestirSlotIndex(Q2_RESTIR_SLOT_FINAL, prevCheckerPix, resolution)];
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
                    outReservoir.lightIndex = remappedOcc;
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

    const uint remapped = q2RestirRemapPrevLight(history.lightIndex);
    if (remapped == uint(LIGHT_INDEX_NONE))
    {
        return Q2_RESTIR_REPLAY_FALLBACK;
    }

    const float replayWeight = min(q2RestirWeight(history), maxWeight);
    const float curTarget = q2RestirTargetForIndex(remapped, params);

    history.lightIndex = remapped;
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
