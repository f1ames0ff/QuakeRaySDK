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
// Direct ReSTIR, dispatch 1 of 2 (only when ReSTIR is on): initial candidates (grid / cluster /
// global lights plus the sun), the canonical shadow test BEFORE reuse, and the temporal merge of
// the previous frame's final reservoir. Writes the intermediate slot only; CmDirect.comp
// then does the current-frame spatial reuse, the final visibility and the shading.

#define COMPUTE_SHADER_INLINE_RT 1
#define QR_INLINE_SHADOW_FULL 1
#define MATERIAL_MAX_ALBEDO_LAYERS 0

#define DESC_SET_TLAS 0
#define DESC_SET_FRAMEBUFFERS 1
#define DESC_SET_GLOBAL_UNIFORM 2
#define DESC_SET_VERTEX_DATA 3
#define DESC_SET_TEXTURES 4
#define DESC_SET_RANDOM 5
#define DESC_SET_LIGHT_SOURCES 6
#define DESC_SET_RAY_STATS 11
#define DESC_SET_CLOUD_SHADOW 12
#define LIGHT_SAMPLE_METHOD (LIGHT_SAMPLE_METHOD_DIRECT)

[[vk::constant_id(0)]] const uint directSpecAreaLights = 2u;
[[vk::constant_id(1)]] const uint directSpecShadowMode = 2u;
[[vk::constant_id(2)]] const uint directSpecHasSss = 1u;
#define QR_DIRECT_SPEC_AREA_LIGHTS directSpecAreaLights
#define QR_DIRECT_SPEC_SHADOW_MODE directSpecShadowMode
#define QR_DIRECT_SPEC_HAS_SSS     directSpecHasSss

#include "RaygenCommon.hlsli"
#include "Q2Asvgf.hlsli"
#include "Q2LightLists.hlsli"
#include "GlobalLightSampling.hlsli"
#include "RestirSampling.hlsli"
#include "Subsurface.hlsli"
#include "DirectRestirShading.hlsli"

[numthreads(8, 4, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const int2 pix = int2(dispatchThreadID.xy);
    if (pix.x >= int(globalUniform.renderWidth) || pix.y >= int(globalUniform.renderHeight))
    {
        return;
    }

    float metallic = 0.0;
    Surface surf = q2DirectFetchMinimalSurface(pix, metallic);

    if (surf.isSky || globalUniform.restirParams.x == 0u)
    {
        q2RestirStoreIntermediate(pix, q2RestirMakeEmpty(), 0u, uint(LIGHT_INDEX_NONE));
        return;
    }

    const int gridCell =
        q2GetLightGridCellForPixel(surf.position, surf.normalGeom, pix, globalUniform.frameId);
    if (q2RestirShouldUseAdaptiveNee(gridCell, surf.cluster))
    {
        q2RestirStoreIntermediate(
            pix, q2RestirMakeEmpty(),
            Q2_RESTIR_FLAG_NO_SPATIAL | Q2_RESTIR_FLAG_STORE_EMPTY,
            uint(LIGHT_INDEX_NONE));
        return;
    }

    const uint seed = (globalUniform.fltEnable.y >= 0.5)
        ? getRandomSeed(pix, globalUniform.frameId)
        : framebufQ2RngSeed_Sampled.Load(int3(pix, 0)).r;
    const uint canonSeed16 = q2RestirDeriveSeed16(seed);
    const bool isGradient = q2DirectApplyGradientSurface(pix, surf);
    const float sssMask = (QR_DIRECT_SPEC_HAS_SSS != 0u &&
                           (globalUniform.sceneFeatureParams.x & uint(SCENE_FEATURE_HAS_SUBSURFACE)) != 0u)
        ? getSubsurfaceMask(framebufQ2Subsurface_Sampled.Load(int3(pix, 0)))
        : 0.0;
    const Q2RestirShadeParams params = q2MakeRestirShadeParamsFull(
        surf, metallic, surf.toViewerDir, surf.cluster, sssMask > 0.0);

    uint flags = 0u;

    if (isGradient)
    {
        ShRestirReservoir replayed;
        const uint replayStatus = q2ReplayGradientRestir(pix, canonSeed16, gridCell, params, replayed);
        if (replayStatus != Q2_RESTIR_REPLAY_FALLBACK)
        {
            // A replayed gradient sample is shaded as it was: no spatial reuse on top. A dynamic
            // surface was restored to frame t by CmQ2GradientImg, so its frame t-1 reservoir must
            // not land in frame t's final slot.
            flags = Q2_RESTIR_FLAG_NO_SPATIAL;
            if ((surf.instCustomIndex & uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC)) != 0u)
            {
                flags |= Q2_RESTIR_FLAG_STORE_EMPTY;
            }
            q2RestirStoreIntermediate(pix, replayed, flags, uint(LIGHT_INDEX_NONE));
            return;
        }

        flags = Q2_RESTIR_FLAG_STORE_EMPTY;
    }

    const int2 regularPix = getRegularPixFromCheckerboardPix(pix);

    Q2RestirCandidateVisContext visCtx;
    q2RestirInitScreenVisContext(pix, regularPix, surf, visCtx);

    ShRestirReservoir history;
    int2 historyPacked = pix;
    bool historyIsSplit = false;
    uint sunHint;
    Q2RestirShadeParams prevParams;
    const bool hasHistory = q2RestirFetchTemporalHistoryEx(
        pix, regularPix, surf, params, history, prevParams, historyPacked, historyIsSplit, sunHint, visCtx);

    float unoccludedMeanW = 0.0;
    uint screenOccHintLight = uint(LIGHT_INDEX_NONE);
    ShRestirReservoir reservoir = q2RestirSampleCanonicalFilteredEx(
        seed, canonSeed16, gridCell, params, sunHint, visCtx, unoccludedMeanW, screenOccHintLight);

    const uint tileSlot = (uint(max(regularPix.x, 0)) + uint(max(regularPix.y, 0)) * 2u) % 5u;
    uint occHintLight = (visCtx.occCount > 0u)
        ? visCtx.occLights[tileSlot % visCtx.occCount]
        : uint(LIGHT_INDEX_NONE);
    const uint altOccHintLight = (visCtx.occCount > 1u)
        ? visCtx.occLights[(tileSlot + 1u) % visCtx.occCount]
        : uint(LIGHT_INDEX_NONE);
    if (screenOccHintLight != uint(LIGHT_INDEX_NONE) &&
        (occHintLight == uint(LIGHT_INDEX_NONE) || tileSlot == 0u))
    {
        occHintLight = screenOccHintLight;
    }

    uint canonicalLight = uint(LIGHT_INDEX_NONE);
    float3 canonTint = (float3)0.0;
    bool canonWasTinted = false;
    uint shadowRayCount = 0u;
    if (q2RestirIsUsable(reservoir))
    {
        canonicalLight = q2RestirLightId(reservoir.lightIndex);
        const bool isSun = q2RestirIsSun(canonicalLight);
        float memberPdf;
        const LightSample light = q2DirectLightSample(
            canonicalLight, canonSeed16, surf, params.allowBackFace, seed, memberPdf);

        if (getLuminance(light.color) > 0.0 && q2DirectLightFacing(surf, light, isSun))
        {
            const float3 vis = q2DirectTraceLightNoStats(surf, light, canonicalLight);
            shadowRayCount = 1u;
            if (!(getLuminance(vis) > 0.0))
            {
                flags |= Q2_RESTIR_FLAG_CANON_OCCLUDED;
                if (q2RestirIsRegularLight(canonicalLight))
                {
                    occHintLight = canonicalLight;
                }
                reservoir.lightIndex = uint(LIGHT_INDEX_NONE);
                reservoir.weightSum = 0.0;
                reservoir.selectedTarget = 0.0;
            }
            else
            {
                if (occHintLight == canonicalLight)
                {
                    occHintLight = (altOccHintLight != canonicalLight)
                        ? altOccHintLight
                        : uint(LIGHT_INDEX_NONE);
                }
                if (all(vis >= (float3)1.0))
                {
                    flags |= Q2_RESTIR_FLAG_CANON_VISIBLE;
                }
                else
                {
                    canonWasTinted = true;
                    canonTint = saturate(vis);
                }
            }
        }
        else if (!(getLuminance(light.color) > 0.0) || isSun || sssMask <= 0.0)
        {
            reservoir.lightIndex = uint(LIGHT_INDEX_NONE);
            reservoir.weightSum = 0.0;
            reservoir.selectedTarget = 0.0;
        }
        else if (occHintLight == canonicalLight)
        {
            occHintLight = (altOccHintLight != canonicalLight)
                ? altOccHintLight
                : uint(LIGHT_INDEX_NONE);
        }
    }

    const bool canonWasVisibleInRes =
        (flags & Q2_RESTIR_FLAG_CANON_VISIBLE) != 0u &&
        canonicalLight != uint(LIGHT_INDEX_NONE) &&
        q2RestirIsUsable(reservoir) &&
        q2RestirLightId(reservoir.lightIndex) == canonicalLight;

    if (hasHistory)
    {
        q2RestirMergeSource(reservoir, history, params, prevParams, 16u, true, unoccludedMeanW,
                            rnd16(seed, Q2_RNG_RESTIR_TEMPORAL));
    }

    if (canonWasVisibleInRes &&
        !q2DirectUsesSampleSeed(canonicalLight) &&
        q2RestirIsUsable(reservoir) &&
        q2RestirLightId(reservoir.lightIndex) == canonicalLight)
    {
        reservoir.lightIndex = q2RestirPackLightSample(canonicalLight, canonSeed16);
    }

    if ((flags & Q2_RESTIR_FLAG_CANON_OCCLUDED) == 0u &&
        canonicalLight != uint(LIGHT_INDEX_NONE) &&
        q2RestirIsUsable(reservoir) &&
        q2RestirLightId(reservoir.lightIndex) == canonicalLight &&
        (!q2DirectUsesSampleSeed(canonicalLight) || q2RestirSampleSeed16(reservoir.lightIndex) == canonSeed16))
    {
        flags |= Q2_RESTIR_FLAG_CANON_IN_RES;
        if (canonWasTinted && !q2DirectUsesSampleSeed(canonicalLight))
        {
            flags |= Q2_RESTIR_FLAG_CANON_TINTED;
        }
    }

    if (shadowRayCount > 0u)
    {
        rayStatsAddWave(RAY_STATS_CATEGORY_SHADOW_DIRECT, shadowRayCount);
    }
    q2RestirStoreIntermediateEx(pix, reservoir, flags, canonicalLight, occHintLight, canonTint);
}
