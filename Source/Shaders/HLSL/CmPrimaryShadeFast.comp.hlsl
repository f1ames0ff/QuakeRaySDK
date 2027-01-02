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
// Stage 2a of the visibility-buffer primary pass: shades 8x8 tiles containing only single-layer
// opaque non-POM geometry (no stains, lava waves, fog volumes, glass, water, or SSS) with low
// VGPR pressure via HITINFO_PRIM_SIMPLE.

#define COMPUTE_SHADER_INLINE_RT 1
#define HITINFO_PRIM_SIMPLE 1
#define MATERIAL_MAX_ALBEDO_LAYERS 1
#define LIGHT_SAMPLE_METHOD (LIGHT_SAMPLE_METHOD_NONE)

#define DESC_SET_TLAS 0
#define DESC_SET_FRAMEBUFFERS 1
#define DESC_SET_GLOBAL_UNIFORM 2
#define DESC_SET_VERTEX_DATA 3
#define DESC_SET_TEXTURES 4
#define DESC_SET_RANDOM 5
#define DESC_SET_LIGHT_SOURCES 6
#define DESC_SET_CUBEMAPS 7
#define DESC_SET_RENDER_CUBEMAP 8
#define DESC_SET_PRIMARY_TILES 9
#define DESC_SET_RAY_STATS 11
#define DESC_SET_OCCLUDER_DEPTH 14

#include "ShaderCommonHLSLFunc.hlsli"
#include "RaygenCommon.hlsli"

[[vk::binding(0, DESC_SET_PRIMARY_TILES)]] RWStructuredBuffer<uint> g_tileCoords;
[[vk::binding(0, DESC_SET_OCCLUDER_DEPTH), vk::image_format("r32f")]] RWTexture2D<float> g_occluderDepth;
[[vk::binding(1, DESC_SET_OCCLUDER_DEPTH)]] RWStructuredBuffer<uint> g_reflRefrActiveTiles;
[[vk::binding(2, DESC_SET_OCCLUDER_DEPTH)]] RWStructuredBuffer<uint> g_reflRefrIndirectArgs;

groupshared uint g_primaryTileReflRefrMask;

#include "PrimaryShadeCommon.hlsli"

[numthreads(8, 8, 1)]
void main(uint3 groupID : SV_GroupID, uint3 groupThreadID : SV_GroupThreadID, uint groupIndex : SV_GroupIndex)
{
    if (groupIndex == 0u)
    {
        g_primaryTileReflRefrMask = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    const uint width = uint(globalUniform.renderWidth);
    const uint height = uint(globalUniform.renderHeight);
    const uint tilesX = (width + 7u) / 8u;
    const uint tilesY = (height + 7u) / 8u;
    const uint maxTiles = tilesX * tilesY;
    const uint packedTile = g_tileCoords[groupID.x];
    const uint tileX = packedTile & 0xFFFFu;
    const uint tileY = packedTile >> 16u;
    const int2 regularPix = int2(
        int(tileX * 8u + groupThreadID.x),
        int(tileY * 8u + groupThreadID.y));

    uint reflRefrClass = 0u;
    if (uint(regularPix.x) < width && uint(regularPix.y) < height)
    {
        const int2 pix = getCheckerboardPix(regularPix);
        const float2 inUV = getPixelUVWithJitter(regularPix);
        const float3 cameraOrigin = globalUniform.cameraPosition.xyz;
        const float3 cameraRayDir = getRayDir(inUV);

        if (primaryNeedReflRefr())
        {
            framebufQ2ParticleLayer[regularPix] = (float4)0.0;
        }
        framebufQ2GlassFilter[pix] = (float4)0.0;
        if (globalUniform.glassBlur != 0u || globalUniform.glassDenoise != 0u)
        {
            framebufQ2GlassReflection[regularPix] = (float4)0.0;
        }

        const uint2 vis = framebufVisibilityBuffer.Load(pix).xy;
        bool isSkyOrMiss = (vis.x == UINT32_MAX || vis.y == UINT32_MAX);
        int instId = 0, instCustom = 0, geomIdx = 0, primIdx = 0;
        float2 bary = (float2)0.0;
        if (!isSkyOrMiss)
        {
            unpackVisibilityBufferRay(
                uint4(vis, 0u, 0u), cameraOrigin, cameraRayDir,
                instId, instCustom, geomIdx, primIdx, bary);
            isSkyOrMiss = ((instCustom & INSTANCE_CUSTOM_INDEX_FLAG_SKY) != 0);
        }

        if (isSkyOrMiss)
        {
            storeSkyPrimaryCompute(
                pix, cameraRayDir,
                globalUniform.skyType != SKY_TYPE_RASTERIZED_GEOMETRY,
                (float3)1.0, globalUniform.rayLength * 2.0, (float4)0.0);
        }
        else
        {
            ShPayload primaryPayload;
            primaryPayload.baryCoords = bary;
            primaryPayload.instIdAndIndex = vis.x;
            primaryPayload.geomAndPrimIndex = vis.y;
            primaryPayload.glassTint = (float3)1.0;
            primaryPayload.glassDistance = globalUniform.rayLength * 2.0;
            primaryPayload.glassFilter = (float4)0.0;

            const float3 cameraRayDirAX = getRayDirAX(inUV);
            const float3 cameraRayDirAY = getRayDirAY(inUV);

            float2 motionCurToPrev;
            float motionDepthLinearCurToPrev;
            float3 gradDepth;
            float firstHitDepthNDC;
            float firstHitDepthLinear;
            float screenEmission;
            uint emissionBlendCode;
            float pomRayDist = 0.0;
            const ShHitInfo h = getHitInfoPrimaryRay(
                primaryPayload, cameraOrigin, cameraRayDirAX, cameraRayDirAY,
                motionCurToPrev, motionDepthLinearCurToPrev, gradDepth,
                firstHitDepthNDC, firstHitDepthLinear, screenEmission,
                emissionBlendCode, pomRayDist);

            storeHitPrimaryCompute(
                regularPix, pix, primaryPayload, h, cameraRayDir, cameraRayDirAX,
                motionCurToPrev, motionDepthLinearCurToPrev, gradDepth,
                firstHitDepthNDC, firstHitDepthLinear, screenEmission,
                emissionBlendCode, pomRayDist, (float4)0.0);
            reflRefrClass = primaryHitReflRefrClass(h);
        }
    }

    if (reflRefrClass != 0u)
    {
        InterlockedOr(g_primaryTileReflRefrMask, reflRefrClass);
    }
    GroupMemoryBarrierWithGroupSync();
    if (groupIndex == 0u && g_primaryTileReflRefrMask != 0u)
    {
        const uint packedOut = (tileX & 0x7FFFu) | ((tileY & 0x7FFFu) << 15u);
        uint slot = 0u;
        if ((g_primaryTileReflRefrMask & 2u) != 0u)
        {
            InterlockedAdd(g_reflRefrIndirectArgs[4], 1u, slot);
            g_reflRefrActiveTiles[maxTiles + slot] = packedOut;
        }
        else
        {
            InterlockedAdd(g_reflRefrIndirectArgs[0], 1u, slot);
            g_reflRefrActiveTiles[slot] = packedOut;
        }
    }
}
