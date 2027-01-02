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
#define DESC_SET_LPM_PARAMS 3
#define DESC_SET_VOLUMETRIC 4
#include "ShaderCommonHLSLFunc.hlsli"
#include "Volumetric.hlsli"
#include "Random.hlsli"
#include "Exposure.hlsli"
#include "TonemappingUtils.hlsli"
#include "LocalExposure.hlsli"
#include "ColorCompositing.hlsli"
#include "NearDof.hlsli"
#include "Q2Asvgf.hlsli"


struct PostEffectsControl_BT
{
    float4 opticalControl;
    float4 gameplayFeedback;
    float4 suitControl;
    float4 opticalCaControl;
};

[[vk::push_constant]] ConstantBuffer<PostEffectsControl_BT> postEffectsControl;

[[vk::binding(500, DESC_SET_FRAMEBUFFERS)]] Texture2D<float4> bloomResultTexture;
[[vk::binding(502, DESC_SET_FRAMEBUFFERS)]] SamplerState opticalResultSampler;


#define DEBUG_LPM 0

#define A_GPU 1
#define A_HLSL 1
#include "LPM/ffx_a.h"

struct LpmParams_BT
{
    AU4 g_lpmParams[24];
};

[[vk::binding(BINDING_LPM_PARAMS, DESC_SET_LPM_PARAMS)]] ConstantBuffer<LpmParams_BT> lpmParams;

#if DEBUG_LPM
    AU4 debug_lpmParams[24];
    void LpmSetupOut(AU1 i, inAU4 v) { debug_lpmParams[i] = v; }
    AU4  LpmFilterCtl(AU1 i)         { return debug_lpmParams[i]; }
#else
    #define LPM_NO_SETUP 1
    AU4  LpmFilterCtl(AU1 i)         { return lpmParams.g_lpmParams[i]; }
#endif

#include "PrepareFinalCommon.hlsli"


float sampleWeaponDofRadius( const int2 pix )
{
    if( postEffectsControl.suitControl.y <= 0.0 ||
        !nearDofIsWeapon( framebufSurfacePosition_Sampled, pix, int( globalUniform.renderWidth ) ) )
    {
        return 0.0;
    }
    const float resScale = ( globalUniform.renderHeight >= 256.0 ) ? ( globalUniform.renderHeight / 1080.0 ) : 1.0;
    const float depth = abs(framebufDepthWorld_Sampled.Load( int3( getCheckerboardPix( pix ), 0 ) ).r);
    return nearDofRadius( depth * getViewAxisFactor( pix ),
                          postEffectsControl.suitControl.y,
                          postEffectsControl.suitControl.z,
                          postEffectsControl.suitControl.w * resScale );
}

float3 applyChromaticAberration( const int2 pix, out float3 outRawCenter )
{
    const float3 rawCenter = framebufBloomInput_Sampled.Load( int3( pix, 0 ) ).rgb;
    outRawCenter = rawCenter;
    const float3 centerScene = ( postEffectsControl.suitControl.y <= 0.0 )
        ? rawCenter
        : nearDofFilter( framebufBloomInput_Sampled, framebufDepthWorld_Sampled,
                         framebufSurfacePosition_Sampled, pix, getViewAxisFactor( pix ),
                         postEffectsControl.suitControl.y, postEffectsControl.suitControl.z,
                         postEffectsControl.suitControl.w );
    const float damage     = postEffectsControl.gameplayFeedback.x;
    const float liquid     = postEffectsControl.gameplayFeedback.y;
    const float aberration = postEffectsControl.gameplayFeedback.z;
    const float suit       = postEffectsControl.suitControl.x;
    const float opticalCa  = max( postEffectsControl.opticalCaControl.x, 0.0 );

    if( damage <= 0.0 && liquid <= 0.0 && suit <= 0.0 && opticalCa <= 0.0 )
    {
        return centerScene;
    }

    const float2 invRenderSize = 1.0 / max( float2( globalUniform.renderWidth, globalUniform.renderHeight ), (float2)1.0 );
    const float2 uv = ( float2( pix ) + 0.5 ) * invRenderSize;
    const float aspect = float( globalUniform.renderWidth ) / max( float( globalUniform.renderHeight ), 1.0 );
    const float2 centered = float2( ( uv.x - 0.5 ) * aspect, uv.y - 0.5 ) * 2.0;
    const float2 radialNorm = centered / max( aspect, 1.0 );
    const float r2 = dot( radialNorm, radialNorm );

    const float2 outside = saturate( ( abs( uv - 0.5 ) - 0.15 ) / 0.35 );
    const float edgeMask = smoothstep( 0.0, 1.0, length( outside ) );
    const float damageRadius = length( centered ) / max( length( float2( aspect, 1.0 ) ), 1e-4 );
    const float damageMask = smoothstep( 0.55, 0.95, damageRadius );

    float displayHeight = globalUniform.upscaledRenderHeight;
    if( displayHeight <= 0.0 )
    {
        displayHeight = globalUniform.renderHeight;
    }

    const float heightScale = displayHeight / 1080.0;
    const float damageAmount = 24.0 * damage * damageMask;
    const float liquidAmount = ( 18.0 * liquid + 4.0 * suit ) * edgeMask;
    const float gameplaySplit = ( damageAmount + liquidAmount ) * ( max( aberration, 0.0 ) / 0.3 );

    const float opticalSplit = 14.0 * opticalCa * r2;
    const float splitPixels = min( gameplaySplit + opticalSplit, 24.0 ) * heightScale;

    float3 color = centerScene;
    if( splitPixels > 1e-3 )
    {
        const float dirLenSq = dot( centered, centered );
        const float2 dirScreen = dirLenSq > 1e-8 ? centered * rsqrt( dirLenSq ) : (float2)0.0;
        const float2 offset = float2( dirScreen.x / max( aspect, 1e-4 ), dirScreen.y ) *
                              ( splitPixels / max( displayHeight, 1.0 ) );
        const float2 halfTexel = min( 0.5 * invRenderSize, (float2)0.5 );

        const int tapCount = 7;
        float3 accum = (float3)0.0;
        float3 weight = (float3)0.0;

        for( int i = 0; i < tapCount; i++ )
        {
            const float t = ( i + 0.5 ) / (float)tapCount;
            const float3 w = float3( t, 1.0 - abs( 2.0 * t - 1.0 ), 1.0 - t );
            const float2 sampleUV = clamp( uv + offset * ( t - 0.5 ), halfTexel, (float2)1.0 - halfTexel );

            // Evaluate near-DOF at center tap once; read pre-tonemap HDR directly for off-center chromatic offsets.
            const float3 tapColor = ( i == 3 )
                ? centerScene
                : framebufBloomInput_Sampled.SampleLevel( opticalResultSampler, sampleUV, 0.0 ).rgb;
            accum  += max( tapColor, (float3)0.0 ) * w;
            weight += w;
        }

        const float3 caColor = accum / max( weight, (float3)1e-6 );
        const float dofRadius = sampleWeaponDofRadius( pix );
        color = lerp( caColor, centerScene, saturate( dofRadius * 0.5 ) );
    }

    return color;
}


float3 processDebug( const int2 pix, const float3 fallback );


[numthreads(COMPUTE_COMPOSE_GROUP_SIZE_X, COMPUTE_COMPOSE_GROUP_SIZE_Y, 1)]
void main( uint3 dispatchThreadID : SV_DispatchThreadID )
{
    const int2 pix = int2( dispatchThreadID.x, dispatchThreadID.y );
    if( (uint)pix.x >= (uint)globalUniform.renderWidth || (uint)pix.y >= (uint)globalUniform.renderHeight )
    {
        return;
    }

    float3 rawCenter = (float3)0.0;
    float3 scene = applyChromaticAberration( pix, rawCenter );
    if( any( isnan( scene ) ) || any( isinf( scene ) ) )
    {
        scene = (float3)0.0;
    }
    scene = max( scene, (float3)0.0 );
    float3 hdr = scene;

    const float2 inverseSize = 1.0 / max( float2( globalUniform.renderWidth, globalUniform.renderHeight ), (float2)1.0 );
    const float2 screenUV = ( float2( pix ) + 0.5 ) * inverseSize;

    // Apply local exposure to the base scene before volumetrics and fog so shadow lifting preserves depth attenuation.
    if( postEffectsControl.gameplayFeedback.w > 0.0 )
    {
        const float correction = localExposureCorrectionWithCenter(
            framebufBloomInput_Sampled, opticalResultSampler,
            screenUV, inverseSize, tonemapping[0].adaptedLuminance, rawCenter );
        const float localWeight = isfinite( postEffectsControl.gameplayFeedback.w )
            ? max( postEffectsControl.gameplayFeedback.w, 0.0 )
            : 0.0;
        hdr *= exp2( correction * localWeight );
    }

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
        float3 acidFog = texelFetchAcidFog(pix);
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

    if( postEffectsControl.opticalControl.z != 0.0 )
    {
        float3 bloom = bloomResultTexture.SampleLevel( opticalResultSampler, screenUV, 0.0 ).rgb;
        if( any( isnan( bloom ) ) || any( isinf( bloom ) ) )
        {
            bloom = (float3)0.0;
        }
        bloom = max( bloom, (float3)0.0 );
        const float3 bloomHdr = ( postEffectsControl.opticalControl.w > 0.0 )
            ? bloom
            : max( bloom - scene, (float3)0.0 );
        const float bloomStrength = isfinite( postEffectsControl.opticalControl.x )
            ? max( postEffectsControl.opticalControl.x, 0.0 )
            : 0.0;
        hdr += bloomHdr * bloomStrength * 0.65;
    }

    const float displayPeak = isfinite( postEffectsControl.opticalCaControl.y )
        ? max( postEffectsControl.opticalCaControl.y, 1.0 )
        : 1.0;

    float3 color = finalizeColor( hdr, isSky, exposureScale, displayPeak );

    if( globalUniform.debugShowFlags != 0 )
    {
        color = processDebug( pix, color );
    }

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


bool q2PrepareIsCurrGradientSample(const int2 p, const int width, const int height)
{
    if (globalUniform.fltEnable.x < 0.5 || globalUniform.fltEnable.y >= 0.5 || !q2InGradBounds(p, width, height))
    {
        return false;
    }

    const int2 pos_grad = p / Q2_GRAD_DWN;
    const uint u = framebufQ2GradSmplPos_Sampled.Load(int3(pos_grad, 0)).r;
    if ((u & (1u << 31)) == 0u)
    {
        return false;
    }

    const int2 stratum = int2(
        (u >> (Q2_STRATUM_OFFSET_SHIFT * 0)) & Q2_STRATUM_OFFSET_MASK,
        (u >> (Q2_STRATUM_OFFSET_SHIFT * 1)) & Q2_STRATUM_OFFSET_MASK);
    return all(pos_grad * Q2_GRAD_DWN + stratum == p);
}

bool q2PrepareEvalNeighborWeight(const int2 nCbPix, const float depth_c, const float3 normal_c,
                                 const int width, const int height,
                                 out float outWDepth, out float outWBi)
{
    outWDepth = 0.0;
    outWBi = 0.0;
    const float depth_n = abs(framebufDepthWorld_Sampled.Load(int3(nCbPix, 0)).r);
    if (depth_n > globalUniform.rayLength || q2PrepareIsCurrGradientSample(nCbPix, width, height))
    {
        return false;
    }

    const float3 normal_n = texelFetchNormal(nCbPix);
    outWDepth = exp(-abs(depth_n - depth_c) / max(0.05 * abs(depth_c), 1e-4));
    const float wNormal = pow(saturate(dot(normal_n, normal_c)), 8.0);
    outWBi = max(outWDepth * wNormal, 1e-3 * outWDepth);
    return true;
}

float3 q2PrepareUnfilteredIndirectSpec(const int2 pix, const int2 cbPix)
{
    const float4 raw = framebufUnfilteredIndirectSpecular_Sampled.Load(int3(cbPix, 0));
    const bool halfRes = globalUniform.giBounceRays.x < 0.75;
    const float expectedTag = float(globalUniform.frameId & 1u) + 1.0;
    if (globalUniform.giBounceRays.x < 0.25)
    {
        return (float3)0.0;
    }
    if (!halfRes || abs(raw.a - expectedTag) <= 0.25)
    {
        return raw.rgb;
    }

    const float depth_c = abs(framebufDepthWorld_Sampled.Load(int3(cbPix, 0)).r);
    if (depth_c > globalUniform.rayLength)
    {
        return (float3)0.0;
    }

    const int width = (int)globalUniform.renderWidth;
    const int height = (int)globalUniform.renderHeight;
    const bool canCrossFields = framebufThroughput_Sampled.Load(int3(cbPix, 0)).a <= 0.5;
    const int centerParity = (cbPix.x + cbPix.y) & 1;
    const float3 normal_c = texelFetchNormal(cbPix);

    float3 sumSpec = (float3)0.0;
    float sumW = 0.0;
    float3 sumSideSpec = (float3)0.0;
    float sumSideW = 0.0;
    float3 sumFallback = (float3)0.0;
    float sumFallbackW = 0.0;

    if (canCrossFields)
    {
        [unroll]
        for (int yy = -1; yy <= 1; yy += 2)
        {
            const int fy = pix.y + yy;
            if (fy < 0 || fy >= height)
            {
                continue;
            }
            const int2 nCb = int2(pix.x, fy);
            const float4 s = framebufUnfilteredIndirectSpecular_Sampled.Load(int3(nCb, 0));
            float wDepth, wBi;
            if (abs(s.a - expectedTag) <= 0.25
                && q2PrepareEvalNeighborWeight(nCb, depth_c, normal_c, width, height, wDepth, wBi))
            {
                sumSpec += s.rgb * wBi;
                sumW += wBi;
                if (wDepth > 0.1)
                {
                    sumFallback += s.rgb * wDepth;
                    sumFallbackW += wDepth;
                }
            }
        }
    }

    [unroll]
    for (int yy = -1; yy <= 1; yy += 2)
    {
        [unroll]
        for (int xx = -1; xx <= 1; xx++)
        {
            const int2 nCb = cbPix + int2(xx, yy);
            if (nCb.x < 0 || nCb.x >= width || nCb.y < 0 || nCb.y >= height)
            {
                continue;
            }
            if (!canCrossFields && (((nCb.x + nCb.y) & 1) != centerParity))
            {
                continue;
            }
            const float4 s = framebufUnfilteredIndirectSpecular_Sampled.Load(int3(nCb, 0));
            float wDepth, wBi;
            if (abs(s.a - expectedTag) <= 0.25
                && q2PrepareEvalNeighborWeight(nCb, depth_c, normal_c, width, height, wDepth, wBi))
            {
                const float wSpatial = 0.5;
                sumSideSpec += s.rgb * (wSpatial * wBi);
                sumSideW += wSpatial * wBi;
                if (wDepth > 0.1)
                {
                    sumFallback += s.rgb * (wSpatial * wDepth);
                    sumFallbackW += wSpatial * wDepth;
                }
            }
        }
    }

    if (sumW > 1e-6)
    {
        return sumSpec / sumW;
    }
    if (sumSideW > 1e-6)
    {
        return sumSideSpec / sumSideW;
    }
    if (!q2PrepareIsCurrGradientSample(cbPix, width, height) && sumFallbackW > 1e-6)
    {
        return sumFallback / sumFallbackW;
    }
    return (float3)0.0;
}

SH q2PrepareUnfilteredIndirectSH(const int2 pix, const int2 cbPix)
{
    if (globalUniform.giBounceRays.x < 0.25)
    {
        return newSH();
    }

    const float depth_c = abs(framebufDepthWorld_Sampled.Load(int3(cbPix, 0)).r);
    if (depth_c > globalUniform.rayLength)
    {
        return newSH();
    }

    const bool halfRes = globalUniform.giBounceRays.x < 0.75;
    const int currParity = (int)(globalUniform.frameId & 1u);
    if (!halfRes || ((cbPix.y & 1) == currParity))
    {
        return imageLoadUnfilteredIndirectSH(cbPix);
    }

    const int width = (int)globalUniform.renderWidth;
    const int height = (int)globalUniform.renderHeight;
    const bool canCrossFields = framebufThroughput_Sampled.Load(int3(cbPix, 0)).a <= 0.5;
    const int centerParity = (cbPix.x + cbPix.y) & 1;
    const float3 normal_c = texelFetchNormal(cbPix);

    SH sumSh = newSH();
    float sumW = 0.0;
    SH sumSideSh = newSH();
    float sumSideW = 0.0;
    SH sumFallback = newSH();
    float sumFallbackW = 0.0;

    if (canCrossFields)
    {
        [unroll]
        for (int yy = -1; yy <= 1; yy += 2)
        {
            const int fy = pix.y + yy;
            if (fy < 0 || fy >= height)
            {
                continue;
            }
            const int2 nCb = int2(pix.x, fy);
            float wDepth, wBi;
            if (q2PrepareEvalNeighborWeight(nCb, depth_c, normal_c, width, height, wDepth, wBi))
            {
                const SH nSh = imageLoadUnfilteredIndirectSH(nCb);
                accumulateSH(sumSh, nSh, wBi);
                sumW += wBi;
                if (wDepth > 0.1)
                {
                    accumulateSH(sumFallback, nSh, wDepth);
                    sumFallbackW += wDepth;
                }
            }
        }
    }

    [unroll]
    for (int yy = -1; yy <= 1; yy += 2)
    {
        [unroll]
        for (int xx = -1; xx <= 1; xx++)
        {
            const int2 nCb = cbPix + int2(xx, yy);
            if (nCb.x < 0 || nCb.x >= width || nCb.y < 0 || nCb.y >= height)
            {
                continue;
            }
            if (!canCrossFields && (((nCb.x + nCb.y) & 1) != centerParity))
            {
                continue;
            }
            float wDepth, wBi;
            if (((nCb.y & 1) == currParity)
                && q2PrepareEvalNeighborWeight(nCb, depth_c, normal_c, width, height, wDepth, wBi))
            {
                const SH nSh = imageLoadUnfilteredIndirectSH(nCb);
                const float wSpatial = 0.5;
                accumulateSH(sumSideSh, nSh, wSpatial * wBi);
                sumSideW += wSpatial * wBi;
                if (wDepth > 0.1)
                {
                    accumulateSH(sumFallback, nSh, wSpatial * wDepth);
                    sumFallbackW += wSpatial * wDepth;
                }
            }
        }
    }

    if (sumW > 1e-6)
    {
        multiplySH(sumSh, 1.0 / sumW);
        return sumSh;
    }
    if (sumSideW > 1e-6)
    {
        multiplySH(sumSideSh, 1.0 / sumSideW);
        return sumSideSh;
    }
    if (!q2PrepareIsCurrGradientSample(cbPix, width, height) && sumFallbackW > 1e-6)
    {
        multiplySH(sumFallback, 1.0 / sumFallbackW);
        return sumFallback;
    }
    return newSH();
}

float3 processDebug(const int2 pix, const float3 fallback)
{
    if ((globalUniform.debugShowFlags & DEBUG_SHOW_FLAG_GOD_RAYS) != 0)
    {
        return framebufGodRaysFiltered_Sampled.Load(int3(pix, 0)).rgb * 4.0;
    }
    else if ((globalUniform.debugShowFlags & DEBUG_SHOW_FLAG_MOTION_VECTORS) != 0)
    {
        const float2 m = framebufMotion_Sampled.Load(int3(getCheckerboardPix(pix), 0)).rg;
        return float3(abs(m.r), abs(m.g), 0);
    }
    else if ((globalUniform.debugShowFlags & DEBUG_SHOW_FLAG_UNFILTERED_DIFFUSE) != 0)
    {
        return texelFetchUnfilteredDirect(getCheckerboardPix(pix));
    }
    else if ((globalUniform.debugShowFlags & DEBUG_SHOW_FLAG_UNFILTERED_SPECULAR) != 0)
    {
        const int2 cbPix = getCheckerboardPix(pix);
        float3 unfiltSpec = texelFetchUnfilteredSpecular(cbPix);
        if (globalUniform.giBounceRays.x >= 0.25)
        {
            unfiltSpec += q2PrepareUnfilteredIndirectSpec(pix, cbPix);
        }
        return unfiltSpec;
    }
    else if ((globalUniform.debugShowFlags & DEBUG_SHOW_FLAG_UNFILTERED_INDIRECT) != 0)
    {
        const int2 cbPix = getCheckerboardPix(pix);
        const SH sh = q2PrepareUnfilteredIndirectSH(pix, cbPix);
        const float3 normal = texelFetchNormal(cbPix);
        return SHToIrradiance(sh, normal);
    }
    else if ((globalUniform.debugShowFlags & (1u << 20)) != 0u)
    {
        if (globalUniform.fltEnable.x < 0.5)
        {
            return (float3)0.0;
        }
        const float histLenSpec = framebufQ2FilteredSpec_Sampled.Load(int3(getCheckerboardPix(pix), 0)).a;
        return (float3)saturate(histLenSpec / 64.0);
    }
    else if ((globalUniform.debugShowFlags & (1u << 21)) != 0u)
    {
        if (globalUniform.fltEnable.x < 0.5)
        {
            return (float3)0.0;
        }
        const int2 cbPix = getCheckerboardPix(pix);
        const int2 gp = q2ClampGradPos(cbPix, (int)globalUniform.renderWidth, (int)globalUniform.renderHeight);
        const float gradSpecDbg = framebufQ2GradHFSpecPong_Sampled.Load(int3(gp, 0)).y;
        return (float3)saturate(gradSpecDbg);
    }
    else if ((globalUniform.debugShowFlags & DEBUG_SHOW_FLAG_ALBEDO_WHITE) != 0)
    {
        return framebufAlbedo_Sampled.Load(int3(pix, 0)).rgb;
    }
#if GRADIENT_ESTIMATION_ENABLED
    else if ((globalUniform.debugShowFlags & DEBUG_SHOW_FLAG_GRADIENTS) != 0)
    {
        return framebufDISPingGradient_Sampled.Load(int3(getCheckerboardPix(pix) / COMPUTE_ASVGF_STRATA_SIZE, 0)).xyz;
    }
#endif
#ifdef DEBUG_SHOW_SH
    const int2 checkSHRange = int2(800, 400);

    if (pix.x < checkSHRange.x && pix.y < checkSHRange.y)
    {
        float2 uv = float2(pix.x / (float)checkSHRange.x, pix.y / (float)checkSHRange.y);

        float theta = uv.x * 2.0 * M_PI;
        float phi = uv.y * M_PI;
        float3 normal = float3(cos(theta) * sin(phi), sin(theta) * sin(phi), cos(phi));

        int2 centerPix = int2(globalUniform.renderWidth * 0.5, globalUniform.renderHeight * 0.5);
        SH indirSH = texelFetchSH(
            framebufIndirPongSH_R_Sampled, framebufIndirPongSH_G_Sampled, framebufIndirPongSH_B_Sampled,
            getCheckerboardPix(centerPix));

        return SHToIrradiance(indirSH, normal);
    }
#endif

    if ((globalUniform.debugShowFlags & DEBUG_SHOW_FLAG_LUMA) != 0)
    {
        const float3 luma = framebufScreenEmission_Sampled.Load(int3(pix, 0)).rgb;
        const float3 albedo = framebufAlbedo_Sampled.Load(int3(pix, 0)).rgb;
        return luma * 8.0 + albedo * 0.15;
    }

    return fallback;
}
