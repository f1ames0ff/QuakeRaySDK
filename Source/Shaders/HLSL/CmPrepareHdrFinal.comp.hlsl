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

#define DESC_SET_FRAMEBUFFERS 0
#define DESC_SET_GLOBAL_UNIFORM 1
#define DESC_SET_TONEMAPPING 2
#define DESC_SET_VOLUMETRIC 4
#define FUSED_PREPARE_HDR_NO_GLASS_BLUR 1
#include "ShaderCommonHLSLFunc.hlsli"
#include "Volumetric.hlsli"
#include "Random.hlsli"
#include "Exposure.hlsli"
#include "TonemappingUtils.hlsli"
#include "ColorCompositing.hlsli"
#include "Q2Asvgf.hlsli"

[[vk::binding(0, 3), vk::image_format("rgba16f")]] RWTexture2D<float4> outScreenRadianceMip0;

struct PrepareHdrFinalPush_BT
{
    float displayPeak;
    uint flags;
    uint pad0;
    uint pad1;
};

[[vk::push_constant]] ConstantBuffer<PrepareHdrFinalPush_BT> push;

#include "PrepareHdrCommon.hlsli"
#include "PrepareFinalCommon.hlsli"

[numthreads(COMPUTE_COMPOSE_GROUP_SIZE_X, COMPUTE_COMPOSE_GROUP_SIZE_Y, 1)]
void main( uint3 dispatchThreadID : SV_DispatchThreadID )
{
    const int2 pix = int2( dispatchThreadID.xy );
    if( (uint)pix.x >= (uint)globalUniform.renderWidth || (uint)pix.y >= (uint)globalUniform.renderHeight )
    {
        return;
    }

    bool hasScreenEmis = false;
    float pureSceneLum = 0.0;
    float glassAlpha = 0.0;
    bool pixWasSplit = false;
    float3 scene = sampleGlassBackground( pix, hasScreenEmis, pureSceneLum, glassAlpha, pixWasSplit );
    if( any( isnan( scene ) ) || any( isinf( scene ) ) )
    {
        scene = (float3)0.0;
        pureSceneLum = 0.0;
    }
    scene = max( scene, (float3)0.0 );

    if( ( push.flags & 1u ) != 0u )
    {
        outScreenRadianceMip0[pix] = float4( scene, hasScreenEmis ? -1.0 : pureSceneLum );
    }

    float3 hdr = scene;
    const float exposureScale = computeExposureScale();
    const float invExposure = 1.0 / max( exposureScale, 1e-4 );
    const bool needVol = ( globalUniform.volumeEnableType != VOLUME_ENABLE_NONE ) && ( globalUniform.coreQ2RTX == 0 );
    const bool needFog = isfinite( globalUniform.levelFogColorDensity.w ) && ( globalUniform.levelFogColorDensity.w > 0.0 );
    const uint tmType = tonemapping[0].tonemapType;
    const bool needSkyForTonemap = ( tmType == 1u || tmType == 2u ) && ( tonemapping[0].highlightDesaturation > 0.0 );

    float virtualdepth = 0.0;
    bool isSky = false;
    if( needVol || needFog || needSkyForTonemap )
    {
        virtualdepth = abs(framebufDepthWorld_Sampled.Load( int3( getCheckerboardPix( pix ), 0 ) ).r);
        isSky = isSkyPix( pix, virtualdepth );
    }

    if( needVol )
    {
        hdr = applyVolumetrics( pix, hdr, invExposure, virtualdepth, isSky );
    }
#if SHIPPING_HACK
    const bool hasFogVolumes =
        (globalUniform.sceneFeatureParams.x & (SCENE_FEATURE_HAS_FOG_VOLUMES | SCENE_FEATURE_HAS_WATER_OR_ACID)) != 0u;
    if (hasFogVolumes)
    {
        const bool directAcidFogRt = ( push.flags & 2u ) != 0u;
        float3 acidFog = ( !directAcidFogRt || pixWasSplit )
            ? texelFetchAcidFog(pix)
            : texelFetchAcidFogRT(pix);
        if( any( isnan( acidFog ) ) || any( isinf( acidFog ) ) )
        {
            acidFog = (float3)0.0;
        }
        hdr += max( acidFog, (float3)0.0 ) * invExposure;
    }
#endif
    if( needFog )
    {
        hdr = applyLevelFog( pix, hdr, invExposure, virtualdepth, isSky );
    }

    const float displayPeak = isfinite( push.displayPeak )
        ? max( push.displayPeak, 1.0 )
        : 1.0;

    float3 color = finalizeColor( hdr, isSky, exposureScale, displayPeak );
    color = colorCompressGamutToWhite( color, displayPeak );
    if( globalUniform.restirParams.w != 0u && displayPeak <= 1.001 )
    {
        const float3 dither = float3(
            outputDither( pix, 0u ),
            outputDither( pix, 1u ),
            outputDither( pix, 2u ) );
        color = clamp( color + dither * OUTPUT_DITHER_CODES * outputCodeStepLinear( color ), (float3)0.0, displayPeak );
    }
    else
    {
        color = clamp( color, (float3)0.0, (float3)displayPeak );
    }

    framebufFinal[pix] = float4( color, 0 );
}
