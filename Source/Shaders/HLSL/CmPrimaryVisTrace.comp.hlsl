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
// Stage 1 of the visibility-buffer primary pass: traces primary rays inline with RayQuery,
// writes compact RG32UI visibility IDs + linear occluder depth (preserving sky-brush hits),
// and classifies 8x8 tiles into fast (single-layer opaque non-POM) vs complex indirect lists.

#define COMPUTE_SHADER_INLINE_RT 1
#define MATERIAL_MAX_ALBEDO_LAYERS 0
#define LIGHT_SAMPLE_METHOD (LIGHT_SAMPLE_METHOD_NONE)

#define DESC_SET_TLAS 0
#define DESC_SET_FRAMEBUFFERS 1
#define DESC_SET_GLOBAL_UNIFORM 2
#define DESC_SET_VERTEX_DATA 3
#define DESC_SET_TEXTURES 4
#define DESC_SET_RANDOM 5
#define DESC_SET_LIGHT_SOURCES 6
#define DESC_SET_PRIMARY_TILES 9
#define DESC_SET_RAY_STATS 11
#define DESC_SET_OCCLUDER_DEPTH 14

#include "ShaderCommonHLSLFunc.hlsli"
#include "RaygenCommon.hlsli"
#include "AlphaTestInline.hlsli"

[[vk::binding(0, DESC_SET_PRIMARY_TILES)]] RWStructuredBuffer<uint> g_tileCoords;
[[vk::binding(1, DESC_SET_PRIMARY_TILES)]] RWStructuredBuffer<uint> g_tileDispatchArgs;
[[vk::binding(0, DESC_SET_OCCLUDER_DEPTH), vk::image_format("r32f")]] RWTexture2D<float> g_occluderDepth;

groupshared uint s_tileComplex;

ShPayload tracePrimaryInlineOpaque(const float3 origin, const float3 direction, out float outHitT)
{
    ShPayload payload;
    resetPayload(payload);
    outHitT = globalUniform.rayLength * 2.0;

    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = globalUniform.primaryRayMinDist;
    ray.TMax = globalUniform.rayLength;

    RayQuery<RAY_FLAG_FORCE_OPAQUE> query;
    query.TraceRayInline(topLevelAS, getAdditionalRayFlags(), getPrimaryVisibilityCullMask(), ray);
    query.Proceed();

    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        payload.baryCoords = query.CommittedTriangleBarycentrics();
        payload.instIdAndIndex = packInstanceIdAndCustomIndex(
            int(query.CommittedInstanceIndex()), int(query.CommittedInstanceID()));
        payload.geomAndPrimIndex = packGeometryAndPrimitiveIndex(
            int(query.CommittedGeometryIndex()), int(query.CommittedPrimitiveIndex()));
        outHitT = query.CommittedRayT();
    }

    return payload;
}

bool isComplexPrimaryInstance(const ShGeometryInstance inst)
{
    const bool isPom =
        ((inst.flags & (GEOM_INST_FLAG_MEDIA_TYPE_GLASS |
                        GEOM_INST_FLAG_MEDIA_TYPE_WATER |
                        GEOM_INST_FLAG_SUBSURFACE)) == 0u) &&
        (inst.materials2A == MATERIAL_NO_TEXTURE) &&
        (inst.materials0C != MATERIAL_NO_TEXTURE) &&
        (inst.materialColors[2].z > 1e-4);

    const bool isMultiLayer =
        (inst.materials1A != MATERIAL_NO_TEXTURE) ||
        (inst.materials2A != MATERIAL_NO_TEXTURE);

    const bool isSpecialFlags =
        (inst.flags & (GEOM_INST_FLAG_MEDIA_TYPE_GLASS |
                       GEOM_INST_FLAG_MEDIA_TYPE_WATER |
                       GEOM_INST_FLAG_MEDIA_TYPE_ACID |
                       GEOM_INST_FLAG_SUBSURFACE |
                       GEOM_INST_FLAG_TURB_WARP |
                       GEOM_INST_FLAG_PORTAL)) != 0u;

    return isPom || isMultiLayer || isSpecialFlags;
}

[numthreads(8, 8, 1)]
void main(
    uint3 globalInvocationID : SV_DispatchThreadID,
    uint3 groupID : SV_GroupID,
    uint groupIndex : SV_GroupIndex)
{
    const uint width = uint(globalUniform.renderWidth);
    const uint height = uint(globalUniform.renderHeight);
    const uint tilesX = (width + 7u) / 8u;
    const uint tilesY = (height + 7u) / 8u;
    const uint maxTiles = tilesX * tilesY;

    const bool sceneAlwaysComplex =
        ((globalUniform.sceneFeatureParams.x &
          (SCENE_FEATURE_HAS_FOG_VOLUMES |
           SCENE_FEATURE_HAS_SURFACE_STAINS |
           SCENE_FEATURE_HAS_LIQUID_WAVES)) != 0u) ||
        (globalUniform.cameraMediaType != MEDIA_TYPE_VACUUM);

    if (groupIndex == 0u)
    {
        s_tileComplex = sceneAlwaysComplex ? 1u : 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    const int2 regularPix = int2(globalInvocationID.xy);
    const bool inBounds = (uint(regularPix.x) < width) && (uint(regularPix.y) < height);
    bool pixelComplex = false;

    if (inBounds)
    {
        const int2 pix = getCheckerboardPix(regularPix);
        const float2 inUV = getPixelUVWithJitter(regularPix);
        const float3 cameraOrigin = globalUniform.cameraPosition.xyz;
        const float3 cameraRayDir = getRayDir(inUV);

        const bool hasNonOpaque =
            (globalUniform.sceneFeatureParams.x &
             (SCENE_FEATURE_HAS_ALPHA_TESTED | SCENE_FEATURE_HAS_GLASS)) != 0u;

        float hitT = globalUniform.rayLength * 2.0;
        ShPayload payload;
        if (hasNonOpaque)
        {
            payload = traceInlineRay(
                cameraOrigin, cameraRayDir, getAdditionalRayFlags(),
                getPrimaryVisibilityCullMask(),
                globalUniform.primaryRayMinDist, globalUniform.rayLength, hitT);
        }
        else
        {
            payload = tracePrimaryInlineOpaque(cameraOrigin, cameraRayDir, hitT);
        }

        const uint hitClass = q2ClassifyPayloadHit(payload);
        if (hitClass != 0u)
        {
            framebufVisibilityBuffer[pix] = packVisibilityBuffer(payload);
            g_occluderDepth[regularPix] = hitT;

            if (hitClass == 1u)
            {
                int instId, instCustom, geomIdx, primIdx;
                unpackInstanceIdAndCustomIndex(payload.instIdAndIndex, instId, instCustom);
                unpackGeometryAndPrimitiveIndex(payload.geomAndPrimIndex, geomIdx, primIdx);
                rayStatsMarkHitChunk(instId, instCustom, geomIdx);

                if (!sceneAlwaysComplex)
                {
                    const ShGeometryInstance inst =
                        geometryInstances[getGeometryIndex(instId, instCustom, geomIdx)];
                    pixelComplex = isComplexPrimaryInstance(inst);
                }
            }
        }
        else
        {
            framebufVisibilityBuffer[pix] = uint4(UINT32_MAX, UINT32_MAX, 0u, 0u);
            g_occluderDepth[regularPix] = globalUniform.rayLength * 2.0;
        }
    }

    rayStatsAddWave(RAY_STATS_CATEGORY_PRIMARY, inBounds ? 1u : 0u);

    if (WaveActiveAnyTrue(pixelComplex) && WaveIsFirstLane())
    {
        InterlockedOr(s_tileComplex, 1u);
    }
    GroupMemoryBarrierWithGroupSync();

    if (groupIndex == 0u)
    {
        uint slot = 0u;
        const uint packedTile = groupID.x | (groupID.y << 16u);
        if (s_tileComplex != 0u)
        {
            InterlockedAdd(g_tileDispatchArgs[4], 1u, slot);
            g_tileCoords[maxTiles + slot] = packedTile;
        }
        else
        {
            InterlockedAdd(g_tileDispatchArgs[0], 1u, slot);
            g_tileCoords[slot] = packedTile;
        }
    }
}
