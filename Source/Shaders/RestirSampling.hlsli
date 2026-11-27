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
// The direct-light ReSTIR pass. It builds a reservoir from the frame's candidates (the world-grid
// cell when the grid is available, the global light array otherwise), then merges the previous
// frame's reservoir at the reprojected pixel and four spatial neighbours from that same history
// slot. Only the history slot is read, so the dispatch has no intra-frame reservoir race; the
// current slot is written once per pixel at the end.
//
// Previous-frame light indices are remapped through lightSources_Index_PrevToCur so spawning or
// despawning dynamic lights never shifts cached light slots by a frame.

#ifndef RESTIR_SAMPLING_HLSLI_
#define RESTIR_SAMPLING_HLSLI_

#include "GlobalLightSampling.hlsli"
#include "Restir.hlsli"

#define Q2_RNG_RESTIR_TEMPORAL 600
#define Q2_RNG_RESTIR_SPATIAL_BASE 608
#define Q2_RESTIR_SPATIAL_TAPS 2u
#define Q2_RESTIR_SPATIAL_STEP 2
#define Q2_DIRECT_MAX_SPHERE_SOLID_ANGLE (2.0 * M_PI)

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

void q2RestirStore(const int2 pix, const ShRestirReservoir reservoir)
{
    const uint2 resolution = uint2(uint(globalUniform.renderWidth), uint(globalUniform.renderHeight));

    if (resolution.x == 0u || resolution.y == 0u)
    {
        return;
    }

    const uint parity = globalUniform.frameId & 1u;
    const uint pixelCount = resolution.x * resolution.y;
    restirReservoirs[parity * pixelCount + q2RestirPixelIndex(pix, resolution)] = reservoir;
}

void q2RestirStoreEmpty(const int2 pix)
{
    ShRestirReservoir empty;
    empty.lightIndex = uint(LIGHT_INDEX_NONE);
    empty.sampleCount = 0u;
    empty.weightSum = 0.0;
    empty.selectedTarget = 0.0;
    q2RestirStore(pix, empty);
}

bool q2RestirSurfaceMatches(const Surface previous, const Surface current, const bool isSplitSurface)
{
    const bool isDynamic =
        ((current.instCustomIndex & uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC)) != 0u) &&
        ((previous.instCustomIndex & uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC)) != 0u);
    const float3 delta = previous.position - current.position;
    const float distanceToCamera = length(current.position - globalUniform.cameraPosition.xyz);
    const float tolerance = isSplitSurface
        ? (0.35 + 0.05 * distanceToCamera)
        : (isDynamic ? (0.08 + 0.005 * distanceToCamera) : (0.05 + 0.002 * distanceToCamera));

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
    const float minGeomDot = (isSplitSurface || isDynamic) ? 0.75 : 0.9;
    if (dot(prevGeomN, curGeomN) <= minGeomDot)
    {
        return false;
    }

    const float planeTolerance = isSplitSurface
        ? (0.06 + 0.01 * distanceToCamera)
        : (isDynamic ? (0.04 + 0.004 * distanceToCamera) : (0.02 + 0.002 * distanceToCamera));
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

    const float minShadDot = (isSplitSurface || isDynamic) ? 0.70 : 0.9;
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

void q2RestirMergeHistory(inout ShRestirReservoir reservoir, const uint historyBase,
                          const uint2 resolution, const int2 historyPacked,
                          const Surface surf, const float phongExp, const float phongScale,
                          const float phongWeight, const uint maxSourceSamples,
                          const uint seed, const uint salt)
{
    const uint historyIndex = historyBase + q2RestirPixelIndex(historyPacked, resolution);
    ShRestirReservoir history = restirReservoirs[historyIndex];

    if (!q2RestirIsUsable(history) || history.lightIndex >= 4096u)
    {
        return;
    }

    const uint remapped = lightSources_Index_PrevToCur[history.lightIndex];

    if (remapped == uint(LIGHT_INDEX_NONE) ||
        remapped < uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) ||
        remapped >= uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) + globalUniform.lightCount)
    {
        return;
    }

    history.lightIndex = remapped;
    q2RestirClampSamples(history, maxSourceSamples);

    const float target = q2RestirTarget(lightSources[remapped], surf.position,
                                        surf.normal, surf.toViewerDir,
                                        phongExp, phongScale, phongWeight);

    q2RestirMerge(reservoir, history, target, rnd16(seed, salt));
}

void q2ReplayGradientRestir(const int2 pix, out ShRestirReservoir outReservoir, out float outWeight)
{
    outReservoir.lightIndex = uint(LIGHT_INDEX_NONE);
    outReservoir.sampleCount = 0u;
    outReservoir.weightSum = 0.0;
    outReservoir.selectedTarget = 0.0;
    outWeight = 0.0;

    const uint2 resolution = uint2(uint(globalUniform.renderWidth), uint(globalUniform.renderHeight));
    if (resolution.x == 0u || resolution.y == 0u ||
        globalUniform.frameId == 0u || globalUniform.restirParams.z != 0u ||
        globalUniform.lightCount == 0u || globalUniform.fltEnable.x < 0.5 ||
        !q2InGradBounds(pix, int(resolution.x), int(resolution.y)))
    {
        return;
    }

    const uint gradWord = framebufQ2GradSmplPos_Sampled.Load(int3(pix / Q2_GRAD_DWN, 0)).r;
    if ((gradWord & (1u << 31)) == 0u)
    {
        return;
    }

    const int2 maxPixel = int2(resolution) - int2(1, 1);
    const int2 prevCheckerPix = clamp(
        int2(int((gradWord >> 6u) & 0xFFFu), int((gradWord >> 18u) & 0xFFFu)),
        int2(0, 0), maxPixel);
    const uint parity = globalUniform.frameId & 1u;
    const uint historyBase = (parity ^ 1u) * (resolution.x * resolution.y);
    const uint historyIndex = historyBase + q2RestirPixelIndex(prevCheckerPix, resolution);
    ShRestirReservoir history = restirReservoirs[historyIndex];

    if (!q2RestirIsUsable(history) || history.lightIndex >= 4096u)
    {
        return;
    }

    const uint remapped = lightSources_Index_PrevToCur[history.lightIndex];
    if (remapped == uint(LIGHT_INDEX_NONE) ||
        remapped < uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) ||
        remapped >= uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) + globalUniform.lightCount)
    {
        return;
    }

    history.lightIndex = remapped;
    outReservoir = history;
    outWeight = min(q2RestirWeight(outReservoir), 64.0);
}

void q2SampleRestirLights(const uint seed, const int2 pix, const int2 regularPix, const Surface surf,
                          const uint cluster, const int gridCell, const float phongExp,
                          const float phongScale, const float phongWeight,
                          out ShRestirReservoir outReservoir, out float outWeight,
                          out uint outCachedLightIndex, out LightSample outCachedLight,
                          out float outCachedMemberPdf, out float3 outCachedVis,
                          out bool outCachedTraced)
{
    outReservoir.lightIndex = uint(LIGHT_INDEX_NONE);
    outReservoir.sampleCount = 0u;
    outReservoir.weightSum = 0.0;
    outReservoir.selectedTarget = 0.0;
    outWeight = 0.0;
    outCachedLightIndex = uint(LIGHT_INDEX_NONE);
    outCachedLight = (LightSample)0;
    outCachedMemberPdf = 1.0;
    outCachedVis = (float3)0.0;
    outCachedTraced = false;

    const uint2 resolution = uint2(uint(globalUniform.renderWidth), uint(globalUniform.renderHeight));

    if (resolution.x == 0u || resolution.y == 0u)
    {
        return;
    }

    const uint pixelCount = resolution.x * resolution.y;
    const uint parity = globalUniform.frameId & 1u;
    const uint historyBase = (parity ^ 1u) * pixelCount;

    const uint count = globalUniform.lightCount;

    if (count == 0u)
    {
        return;
    }

    const uint candidates = min(min(max(globalUniform.restirParams.y, 1u), count),
                                min(Q2_RESTIR_MAX_CANDIDATES, 8u));

    for (uint j = 0u; j < candidates; j++)
    {
        const uint salt = (uint)Q2_RNG_RESTIR_BASE + j * 4u;
        const float2 propRng = float2(rnd24(seed, salt), rnd24(seed, salt + 1u));

        uint  lightIndex = uint(LIGHT_INDEX_NONE);
        float lightPdf = 0.0;

        if (gridCell >= 0)
        {
            q2ProposeGridLightRestir(gridCell, propRng, lightIndex, lightPdf);
        }

        if (lightIndex == uint(LIGHT_INDEX_NONE) || !(lightPdf > 0.0))
        {
            q2ProposeClusterLightRestir(cluster, propRng, lightIndex, lightPdf);
        }

        if (lightIndex == uint(LIGHT_INDEX_NONE) || !(lightPdf > 0.0))
        {
            lightIndex = (uint)LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET +
                min((uint)(rnd16(seed, salt + 2u) * float(count)), count - 1u);
            lightPdf = 1.0 / float(count);
        }

        const float target = q2RestirTarget(lightSources[lightIndex], surf.position,
                                            surf.normal, surf.toViewerDir,
                                            phongExp, phongScale, phongWeight);
        const float weight = (lightPdf > 0.0 && target > 0.0)
            ? min(target / lightPdf, target * 1024.0)
            : 0.0;
        q2RestirAddSample(outReservoir, lightIndex, weight, target,
                          rnd16(seed, salt + 3u));
    }

    if (q2RestirIsUsable(outReservoir))
    {
        const uint initIndex = outReservoir.lightIndex;
        const float2 pointRnd = rnd16_2(seed, uint(Q2_RNG_LIGHT_POINT));
        const float2 memberRnd = float2(
            rnd24(seed, uint(Q2_RNG_LIGHT_MEMBER)),
            rnd24(seed, uint(Q2_RNG_LIGHT_MEMBER) + 1u));
        float initMemberPdf = 1.0;
        LightSample initLight = sampleLightNee(lightSources[initIndex], surf.position, pointRnd, memberRnd, initMemberPdf);
        q2ApplyDirectLightSolidAngleCap(initIndex, initLight);

        outCachedLightIndex = initIndex;
        outCachedLight = initLight;
        outCachedMemberPdf = initMemberPdf;

        if (getLuminance(initLight.color) > 0.0)
        {
            bool initTraced = false;
            const float3 initVis = traceLightVisibility(surf, initLight, initIndex, initTraced);
            if (initTraced)
            {
                rayStatsAdd(RAY_STATS_CATEGORY_SHADOW_DIRECT, 1);
            }
            outCachedVis = initVis;
            outCachedTraced = initTraced;

            if (!initTraced || !(getLuminance(initVis) > 0.0))
            {
                outReservoir.weightSum = 0.0;
                outReservoir.selectedTarget = 0.0;
            }
        }
        else
        {
            outCachedVis = (float3)0.0;
            outCachedTraced = false;
            outReservoir.weightSum = 0.0;
            outReservoir.selectedTarget = 0.0;
        }
    }

    if (globalUniform.frameId > 0u && globalUniform.restirParams.z == 0u)
    {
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
        int2 historyRegular = regularPix;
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
                historyRegular = clamp(int2(floor(previousUV * resolutionF)), int2(0, 0), maxPixel);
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

        if (reprojectionValid)
        {
            const Surface previousSurface = fetchGbufferSurface_NoAlbedoViewDir_Prev(historyPacked);

            if (q2RestirSurfaceMatches(previousSurface, surf, isSplitSurface))
            {
                q2RestirMergeHistory(outReservoir, historyBase, resolution, historyPacked, surf,
                                     phongExp, phongScale, phongWeight, 16u, seed,
                                     Q2_RNG_RESTIR_TEMPORAL);
            }
        }

        if (count > 1u && (!isSplitSurface || halfWidth > 0))
        {
            for (uint tap = 0u; tap < Q2_RESTIR_SPATIAL_TAPS; tap++)
            {
                int2 offset = q2RestirSpatialOffset(tap);
                int2 tapPacked;
                if (isSplitSurface)
                {
                    offset.x >>= 1;
                    tapPacked = clamp(historyPacked + offset,
                                      int2(fieldLeft, 0), int2(fieldRight - 1, maxPixel.y));
                }
                else
                {
                    const int2 tapPixel = clamp(historyRegular + offset, int2(0, 0), maxPixel);
                    tapPacked = getCheckerboardPix(tapPixel);
                }

                const Surface tapSurface = fetchGbufferSurface_NoAlbedoViewDir_Prev(tapPacked);

                if (!q2RestirSurfaceMatches(tapSurface, surf, isSplitSurface))
                {
                    continue;
                }

                q2RestirMergeHistory(outReservoir, historyBase, resolution, tapPacked, surf,
                                     phongExp, phongScale, phongWeight, 4u, seed,
                                     Q2_RNG_RESTIR_SPATIAL_BASE + tap);
            }
        }
    }

    q2RestirClampSamples(outReservoir, 20u);

    if (!q2RestirIsUsable(outReservoir))
    {
        outReservoir.lightIndex = uint(LIGHT_INDEX_NONE);
        outReservoir.sampleCount = 0u;
        outReservoir.weightSum = 0.0;
        outReservoir.selectedTarget = 0.0;
        outWeight = 0.0;
    }
    else
    {
        outWeight = min(q2RestirWeight(outReservoir), 64.0);
    }
}

#endif
