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
// Stage 2b of the visibility-buffer primary pass: full primary shading (POM + cavity AO,
// multi-layer albedo, surface stains, liquid waves, fog volumes, glass filter, SSS) for
// complex 8x8 tiles, matching RtRaygenPrimary.rgen.hlsl 1-to-1 when glassBlur == 0.

[[vk::constant_id(0)]] const uint maxAlbedoLayerCount = 0;
#define MATERIAL_MAX_ALBEDO_LAYERS maxAlbedoLayerCount

#define COMPUTE_SHADER_INLINE_RT 1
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
#define DESC_SET_SURFACE_STAINS 12
#define DESC_SET_LIQUID_WAVES 13
#define DESC_SET_OCCLUDER_DEPTH 14

#include "ShaderCommonHLSLFunc.hlsli"
#include "RaygenCommon.hlsli"
#include "SurfaceStains.hlsli"
#include "LiquidWaves.hlsli"

[[vk::binding(0, DESC_SET_PRIMARY_TILES)]] RWStructuredBuffer<uint> g_tileCoords;
[[vk::binding(0, DESC_SET_OCCLUDER_DEPTH), vk::image_format("r32f")]] RWTexture2D<float> g_occluderDepth;
[[vk::binding(1, DESC_SET_OCCLUDER_DEPTH)]] RWStructuredBuffer<uint> g_reflRefrActiveTiles;
[[vk::binding(2, DESC_SET_OCCLUDER_DEPTH)]] RWStructuredBuffer<uint> g_reflRefrIndirectArgs;

groupshared uint g_primaryTileReflRefrMask;

#include "PrimaryShadeCommon.hlsli"

void applyLavaLiquidWavesCompute(inout ShHitInfo h, const float footprint)
{
    const uint mediaMask = GEOM_INST_FLAG_MEDIA_TYPE_WATER |
                           GEOM_INST_FLAG_MEDIA_TYPE_ACID |
                           GEOM_INST_FLAG_MEDIA_TYPE_GLASS |
                           GEOM_INST_FLAG_PORTAL;
    if ((h.geometryInstanceFlags & GEOM_INST_FLAG_TURB_WARP) == 0u ||
        (h.geometryInstanceFlags & mediaMask) != 0u)
    {
        return;
    }

    const float3 toCam = safeNormalize(globalUniform.cameraPosition.xyz - h.hitPosition);
    if (dot(h.normalGeom, toCam) < -0.15)
    {
        h.normalGeom = -h.normalGeom;
        h.normal = -h.normal;
    }

    const float3 lwUp = safeNormalize(globalUniform.worldUpVector.xyz);
    const float upDot = dot(h.normalGeom, lwUp);
    if (abs(upDot) < 0.55)
    {
        return;
    }

    float lwH, lwFoam, lwCrest;
    float2 lwGrad, lwHighGrad;
    uint lwMed;
    if (!sampleLiquidWaveField(h.hitPosition, lwUp, max(footprint, 0.02),
                               lwH, lwGrad, lwHighGrad, lwFoam, lwCrest, lwMed))
    {
        return;
    }

    float3 lwAx, lwAy;
    buildLiquidWaveBasis(lwUp, lwAx, lwAy);
    const float upSign = (upDot >= 0.0) ? 1.0 : -1.0;
    const float2 clampedHi = clamp(lwHighGrad, (float2)(-1.8), (float2)(1.8));
    const float2 clampedMacro = clamp(lwGrad, (float2)(-1.8), (float2)(1.8));
    const float2 combinedGrad = clampedHi * 0.95 + clampedMacro * 0.45;
    const float3 perturbed = safeNormalize(h.normal - upSign * (lwAx * combinedGrad.x + lwAy * combinedGrad.y));
    if (dot(perturbed, h.normalGeom) > 0.1)
    {
        h.normal = perturbed;
    }

    const float nDotV = dot(h.normal, toCam);
    if (nDotV < 0.05)
    {
        h.normal = safeNormalize(h.normal + toCam * (0.05 - nDotV));
    }

    if (globalUniform.fixedAlbedo.x == 0.0)
    {
        const float2 camHoriz = float2(dot(toCam, lwAx), dot(toCam, lwAy));
        const float camHorizLen = length(camHoriz);
        const float2 camDir2 = (camHorizLen > 1e-4) ? (camHoriz / camHorizLen) : float2(0.0, 0.0);
        const float slopeDir = dot(clampedMacro, camDir2);
        const float heightNorm = clamp(lwH / 0.14, -1.5, 1.5);
        const float waveSignal = slopeDir * 0.90 + heightNorm * 0.85;
        const float waveShade = (waveSignal < 0.0)
            ? max(exp(waveSignal * 1.45), 0.22)
            : min(1.0 + waveSignal * 0.22, 1.22);
        h.albedo *= waveShade;
        const float waveActivity = saturate(abs(lwH) / 0.08 + length(clampedMacro) * 0.85);
        h.roughness = lerp(h.roughness, min(h.roughness, 0.22), waveActivity * 0.85);
        const float ridge = smoothstep(0.28, 0.92, lwCrest);
        h.vertexEmission += float3(0.42, 0.085, 0.008) * (ridge * ridge);
    }
}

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

    const uint packedTile = g_tileCoords[maxTiles + groupID.x];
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
            float4 q2FogAccum = (float4)0.0;
            if (globalUniform.coreQ2RTX != 0)
            {
                uint4 q2SkyFog1, q2SkyFog2;
                q2FindFogVolumes(cameraOrigin, cameraRayDir, 0.0, 25000.0, q2SkyFog1, q2SkyFog2);
                q2FogAccum = q2SegmentFog(q2SkyFog1, q2SkyFog2, 25000.0);
            }
            storeSkyPrimaryCompute(
                pix, cameraRayDir,
                globalUniform.skyType != SKY_TYPE_RASTERIZED_GEOMETRY,
                (float3)1.0, globalUniform.rayLength * 2.0, q2FogAccum);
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
            ShHitInfo h = getHitInfoPrimaryRay(
                primaryPayload, cameraOrigin, cameraRayDirAX, cameraRayDirAY,
                motionCurToPrev, motionDepthLinearCurToPrev, gradDepth,
                firstHitDepthNDC, firstHitDepthLinear, screenEmission,
                emissionBlendCode, pomRayDist);

            if ((globalUniform.sceneFeatureParams.x & SCENE_FEATURE_HAS_SURFACE_STAINS) != 0u)
            {
                const float stainLod = clamp(
                    log2(max(firstHitDepthLinear * globalUniform.cameraRayConeSpreadAngle, 1e-4) *
                         float(SURFACE_STAIN_TILE_INTERIOR)),
                    0.0, 2.0);
                float3 stainEmis;
                applySurfaceStainForPayload(
                    primaryPayload, h.hitPosition, h.normalGeom, h.instCustomIndex,
                    h.geometryInstanceFlags, stainLod, (globalUniform.surfaceStainWetReflections != 0u),
                    h.normal, h.albedo, h.metallic, h.roughness, h.subsurface, stainEmis);
                h.vertexEmission += stainEmis;
            }

            if ((globalUniform.sceneFeatureParams.x & SCENE_FEATURE_HAS_LIQUID_WAVES) != 0u)
            {
                applyLavaLiquidWavesCompute(
                    h, max(firstHitDepthLinear * globalUniform.cameraRayConeSpreadAngle, 0.02));
            }

            if (globalUniform.glassBlur == 0u &&
                globalUniform.reflectRefractMaxDepth > 0u &&
                (h.geometryInstanceFlags & (GEOM_INST_FLAG_MEDIA_TYPE_GLASS |
                                            GEOM_INST_FLAG_MEDIA_TYPE_WATER |
                                            GEOM_INST_FLAG_MEDIA_TYPE_ACID)) != 0u &&
                (h.geometryInstanceFlags & GEOM_INST_FLAG_IGNORE_REFRACT_AFTER) == 0u)
            {
                const float field = isRegularPixOdd(regularPix) == 0 ? -1.0 : 1.0;
                const float paneViewDepth = -mul(globalUniform.view, float4(h.hitPosition, 1.0)).z;
                framebufQ2GlassFilter[pix] = float4(
                    rtGlassPaneNormalOctCompute(h.normalGeom), paneViewDepth, field * (4.0 + h.roughness));
                if (globalUniform.glassDenoise != 0u)
                {
                    framebufQ2GlassReflection[regularPix] = float4(
                        motionCurToPrev, firstHitDepthLinear, motionDepthLinearCurToPrev);
                }
            }

            uint4 q2Fog1, q2Fog2;
            q2FindFogVolumes(cameraOrigin, cameraRayDir, 0.0, firstHitDepthLinear, q2Fog1, q2Fog2);
            const float4 q2FogAccum = q2SegmentFog(q2Fog1, q2Fog2, firstHitDepthLinear);

            storeHitPrimaryCompute(
                regularPix, pix, primaryPayload, h, cameraRayDir, cameraRayDirAX,
                motionCurToPrev, motionDepthLinearCurToPrev, gradDepth,
                firstHitDepthNDC, firstHitDepthLinear, screenEmission,
                emissionBlendCode, pomRayDist, q2FogAccum);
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
