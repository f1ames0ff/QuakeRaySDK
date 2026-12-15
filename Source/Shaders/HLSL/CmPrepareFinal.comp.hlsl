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
#include "UnderwaterAtmosphere.hlsli"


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

float3 uncharted2TonemapOp(const float3 x)
{
    const float A = 0.15;
    const float B = 0.50;
    const float C = 0.10;
    const float D = 0.20;
    const float E = 0.02;
    const float F = 0.30;

    const float3 num = x * (A * x + C * B) + D * E;
    const float3 denom = max(x * (A * x + B) + D * F, (float3)1e-5);
    return (num / denom) - (E / F);
}

float3 uncharted2Tonemap(const float3 color, float whitePoint)
{
    const float3 whiteDenom = max(uncharted2TonemapOp((float3)max(whitePoint, 1e-4)), (float3)1e-5);
    return uncharted2TonemapOp(2.0 * max(color, (float3)0.0)) / whiteDenom;
}


float3 reinhard(const float3 c)
{
    const float3 c1 = clamp(c, exp2(globalUniform.minLogLuminance), exp2(globalUniform.maxLogLuminance));
    const float w2 = max(globalUniform.luminanceWhitePoint * globalUniform.luminanceWhitePoint, 1e-4);
    return c * (1.0 + c1 / w2) / max(1.0 + c1, (float3)1e-5);
}


float3 agxDefaultContrastApprox( const float3 x )
{
    const float3 x2 = x * x;
    const float3 x4 = x2 * x2;

    return + 15.5 * x4 * x2
           - 40.14 * x4 * x
           + 31.96 * x4
           - 6.868 * x2 * x
           + 0.4298 * x2
           + 0.1191 * x
           - 0.00232;
}


float3 acesFilmic( const float3 color )
{
    const float3x3 acesIn = float3x3(
        0.59719, 0.35458, 0.04823,
        0.07600, 0.90834, 0.01566,
        0.02840, 0.13383, 0.83777);
    const float3x3 acesOut = float3x3(
         1.60475, -0.53108, -0.07367,
        -0.10208,  1.10813, -0.00605,
        -0.00327, -0.07276,  1.07602);

    const float3 clamped = min( max( color, (float3)0.0 ), (float3)1e12 );
    const float3 v = mul( acesIn, clamped / 0.6 );
    const float3 a = v * ( v + 0.0245786 ) - 0.000090537;
    const float3 b = max( v * ( 0.983729 * v + 0.4329510 ) + 0.238081, (float3)1e-5 );

    return saturate( mul( acesOut, a / b ) );
}


float3 agxFilmic( const float3 color )
{
    const float3x3 agxInFromSrgb = float3x3(
        0.544812080052427, 0.373797443602626, 0.081380964220894,
        0.140419345364893, 0.754107783354027, 0.105396747082020,
        0.088817137503358, 0.178859755365441, 0.732315427189341);
    const float3x3 agxOut = float3x3(
         1.1271005818144368,  -0.11060664309660323,  -0.016493938717834573,
        -0.1413297634984383,   1.157823702216272,    -0.016493938717834257,
        -0.14132976349843826, -0.11060664309660294,   1.2519364065950405);
    const float3x3 srgbFromRec2020 = float3x3(
         1.6605, -0.5876, -0.0728,
        -0.1246,  1.1329, -0.0083,
        -0.0182, -0.1006,  1.1187);

    float3 v = mul( agxInFromSrgb, color );
    v = max( v, 1e-10 );
    v = log2( v );
    v = ( v + 12.47393 ) / 16.5;
    v = clamp( v, 0.0, 1.0 );
    v = agxDefaultContrastApprox( v );
    v = mul( agxOut, v );
    v = pow( max( v, 0.0 ), 2.2 );
    v = mul( srgbFromRec2020, v );

    return saturate( v );
}


float computeExposureScale()
{
    const float safeAdapted = isfinite( tonemapping[0].adaptedLuminance )
        ? max( tonemapping[0].adaptedLuminance, 1e-4 )
        : 1e-4;
    const float safeBias = isfinite( tonemapping[0].tmExposureBias )
        ? clamp( tonemapping[0].tmExposureBias, -16.0, 16.0 )
        : 0.0;
    return exp2( safeBias - 2.0 ) / safeAdapted;
}

bool isSkyPix( const int2 pix, const float virtualdepth )
{
    const float3 surfPos = framebufSurfacePosition_Sampled.Load( int3( getCheckerboardPix( pix ), 0 ) ).xyz;
    const bool invalidSurf = !all( isfinite( surfPos ) ) ||
                             max( abs( surfPos.x ), max( abs( surfPos.y ), abs( surfPos.z ) ) ) >=
                             ( SURFACE_POSITION_INCORRECT - 1.0 );
    const bool invalidDepth = !isfinite( virtualdepth ) || virtualdepth <= 0.0 ||
                              virtualdepth >= globalUniform.rayLength * 1.5;
    return invalidSurf || invalidDepth;
}

float3 hdrExtendDisplayHeadroom( const float3 mappedSdr, const float3 exposedHdr, const float displayPeak )
{
    const float safePeak = max( displayPeak, 1.0 );
    const float3 cleanSdr = max( mappedSdr, (float3)0.0 );
    if( safePeak <= 1.001 )
    {
        return cleanSdr;
    }

    const float3 cleanHdr = max( exposedHdr, (float3)0.0 );
    const float hdrPeak = colorPeak( cleanHdr );
    if( hdrPeak <= 1.0 )
    {
        return cleanSdr;
    }

    const float headroom = safePeak - 1.0;
    const float excess = hdrPeak - 1.0;
    const float targetPeak = 1.0 + ( excess * headroom ) / max( excess + headroom, 1e-4 );
    const float sdrPeak = max( colorPeak( cleanSdr ), 1e-4 );
    const float3 rawDir = lerp( cleanSdr / sdrPeak, cleanHdr / hdrPeak, smoothstep( 1.0, 2.0, hdrPeak ) );
    const float3 hdrExtended = ( rawDir / max( colorPeak( rawDir ), 1e-5 ) ) * targetPeak;
    return lerp( cleanSdr, hdrExtended, smoothstep( 1.0, 1.5, hdrPeak ) );
}

float3 finalizeColor( const float3 input_color, const bool isSky, const float exposure_scale, const float display_peak )
{
    const float safe_display_peak = isfinite( display_peak ) ? max( display_peak, 1.0 ) : 1.0;
    const float3 clean_input = ( any( isnan( input_color ) ) || any( isinf( input_color ) ) )
        ? (float3)0.0
        : max( input_color, (float3)0.0 );
    const float3 exposed_color = min( clean_input * exposure_scale, (float3)1e12 );
    const uint tonemap_type    = tonemapping[0].tonemapType;
    const float tonemap_power  = isfinite( tonemapping[0].tonemapPower )
        ? saturate( tonemapping[0].tonemapPower )
        : 1.0;

    if( tonemap_type == 5u )
    {
        // Native SDR mode: direct 1:1 linear output in [0, 1] without any tonemap curve.
        return colorCompressGamutToWhite( exposed_color, 1.0 );
    }

    const float3 off_color = colorCompressGamutToWhite( exposed_color, safe_display_peak );
    if( tonemap_type == 0u || tonemap_power <= 0.0 )
    {
        return off_color;
    }

    const float mode_display_peak = safe_display_peak;

    const float white_point = isfinite( tonemapping[0].tmWhitePoint )
        ? max( tonemapping[0].tmWhitePoint, 0.0 )
        : 20.0;
    const float white_point_squared = max( white_point * white_point, 1e-4 );

    float3 mapped_color;
    if( tonemap_type == 2u )
    {
        mapped_color = exposed_color * ( 1.0 + exposed_color / white_point_squared ) / ( 1.0 + exposed_color );
    }
    else if( tonemap_type == 3u )
    {
        mapped_color = acesFilmic( exposed_color );
    }
    else if( tonemap_type == 4u )
    {
        mapped_color = agxFilmic( exposed_color );
    }
    else
    {
        const float lum = max( getLuminance( clean_input ), exp2( min_log_luminance ) );
        const float biased_log_luminance = log2( lum ) * log_luminance_scale + log_luminance_bias;
        const float histogram_bin = clamp( biased_log_luminance * HISTOGRAM_BINS, 0.0, (float)( HISTOGRAM_BINS - 1 ) );
        const uint  left_bin       = (uint)histogram_bin;
        const uint  right_bin      = min( left_bin + 1, (uint)( HISTOGRAM_BINS - 1 ) );
        const float right_weight_F = frac( histogram_bin );
        const float left_weight_F  = 1.0 - right_weight_F;

        const float raw_out_log = left_weight_F * tonemapping[0].curve[left_bin] +
                                  right_weight_F * tonemapping[0].curve[right_bin];
        const float safe_out_log = isfinite( raw_out_log ) ? clamp( raw_out_log, -32.0, 32.0 ) : 0.0;
        const float safe_bias = isfinite( tonemapping[0].tmExposureBias )
            ? clamp( tonemapping[0].tmExposureBias, -16.0, 16.0 )
            : 0.0;
        const float out_luminance = exp2( safe_out_log + safe_bias );

        float3 curve_color = clean_input * out_luminance / lum;
        if( tonemapping[0].kneeW > 0.0 )
        {
            curve_color = colorHighlightShoulder( curve_color, tonemapping[0].tmKneeStart,
                                                  tonemapping[0].kneeW, tonemapping[0].kneeA, tonemapping[0].kneeB );
        }

        const float scaled_luminance = max( getLuminance( exposed_color ), 1e-6 );
        const float mapped_luminance = ( scaled_luminance * ( 1.0 + scaled_luminance / white_point_squared ) ) /
                                       ( 1.0 + scaled_luminance );
        const float3 q2_reinhard = exposed_color * ( mapped_luminance / scaled_luminance );
        mapped_color = lerp( curve_color, q2_reinhard, 0.5 );
    }

    const float exposed_peak = colorPeak( exposed_color );
    if( tonemapping[0].chromaPreservation > 0.0 )
    {
        const float chroma_highlight_fade = 1.0 - smoothstep( 0.8 * mode_display_peak,
                                                              3.5 * mode_display_peak,
                                                              exposed_peak );
        const float chroma_amount = saturate( tonemapping[0].chromaPreservation ) * chroma_highlight_fade;
        const float3 input_positive = clean_input;
        const float input_peak = colorPeak( input_positive );
        const float mapped_peak = colorPeak( max( mapped_color, (float3)0.0 ) );
        if( chroma_amount > 0.0 && input_peak > 1e-6 && mapped_peak > 0.0 )
        {
            const float3 input_chroma = input_positive / input_peak;
            mapped_color = lerp( mapped_color, input_chroma * mapped_peak, chroma_amount );
        }
    }

    if( mode_display_peak > 1.001 )
    {
        mapped_color = hdrExtendDisplayHeadroom( mapped_color, exposed_color, mode_display_peak );
    }

    const float desat_start = mode_display_peak * 1.2;
    const float desat_end = max( white_point * 0.5, mode_display_peak * 4.0 );
    const float highlight_ramp = smoothstep( desat_start, max( desat_end, desat_start + 0.5 ), exposed_peak );
    const float highlight_amount = !isSky && ( tonemap_type == 1u || tonemap_type == 2u )
        ? highlight_ramp * saturate( tonemapping[0].highlightDesaturation )
        : 0.0;
    mapped_color = colorDesaturateHighlights( mapped_color, highlight_amount );

    const float3 tonemapped_color = colorCompressGamutToWhite( mapped_color, mode_display_peak );
    return ( tonemap_power < 1.0 ) ? lerp( off_color, tonemapped_color, tonemap_power ) : tonemapped_color;
}


float3 applyVolumetrics( const int2 pix, const float3 color, const float invExposure,
                         const float virtualdepth, const bool isSky )
{
    uint seed = getRandomSeed( pix, globalUniform.frameId );
    float3 rnd  = rnd8_4( seed, 0 ).xyz;

    const float2 inUV         = getPixelUVWithJitter( pix );
    const float3 cameraRayDir = getRayDir( inUV );

    if( globalUniform.volumeEnableType == VOLUME_ENABLE_VOLUMETRIC )
    {
        const float safeDepth = isSky ? globalUniform.rayLength : max( virtualdepth, 0.0 );
        const float3 position = globalUniform.cameraPosition.xyz + cameraRayDir * safeDepth;

#ifdef DEBUG_VOLUME_ILLUMINATION
        float3 sp = volume_toSamplePosition_T(
            position.xyz, globalUniform.volumeViewProj, globalUniform.cameraPosition.xyz );
        float3 illum = g_illuminationVolume_Sampled.SampleLevel( g_illuminationVolume_Sampler, sp, 0.0 ).rgb;
        return color * illum;
#endif

        float4 v = volume_sampleDithered( position, rnd, 2.0 );
        if( any( isnan( v ) ) || any( isinf( v ) ) )
        {
            v = float4( 0.0, 0.0, 0.0, 1.0 );
        }
        return color * saturate( v.a ) + max( v.rgb, (float3)0.0 ) * invExposure;
    }
    else
    {
        const float density = max( globalUniform.volumeScattering, 0.0 ) * 0.001;

        if( !isSky )
        {
            const float f = exp( -max( virtualdepth, 0.0 ) * density );
            const float3 volumeAmbientHdr = max( globalUniform.volumeAmbient.rgb, (float3)0.0 ) * invExposure;
            return lerp( volumeAmbientHdr, color, f );
        }
        else
        {
            return color;
        }
    }
}


float getViewAxisFactor( const int2 pix )
{
    const float2 inUV = getPixelUVWithJitter( pix ) * 2.0 - 1.0;

    const float4 target   = mul( globalUniform.invProjection, float4( inUV.x, inUV.y, 1.0, 1.0 ) );
    const float3 localDir = abs( target.w ) < 0.001 ? target.xyz : target.xyz / target.w;

    return clamp( -normalize( localDir ).z, 0.0, 1.0 );
}


float3 applyLevelFog( const int2 pix, const float3 color, const float invExposure,
                      const float depth, const bool isSky )
{
    const float density  = globalUniform.levelFogColorDensity.w;
    const float skyBlend = saturate( globalUniform.levelFogSkyBlend.x );

    float fog;
    if( isSky )
    {
        fog = 1.0 - skyBlend;
    }
    else
    {
        const float d = density * max( depth, 0.0 ) * getViewAxisFactor( pix );
        fog = exp( -d * d );
    }

    const float3 fogColorHdr = max( globalUniform.levelFogColorDensity.rgb, (float3)0.0 ) * invExposure;
    return lerp( fogColorHdr, color, fog );
}


float sampleWeaponDofRadius( const int2 pix )
{
    if( postEffectsControl.suitControl.y <= 0.0 ||
        !nearDofIsWeapon( framebufSurfacePosition_Sampled, pix, int( globalUniform.renderWidth ) ) )
    {
        return 0.0;
    }
    const float resScale = ( globalUniform.renderHeight >= 256.0 ) ? ( globalUniform.renderHeight / 1080.0 ) : 1.0;
    const float depth = framebufDepthWorld_Sampled.Load( int3( getCheckerboardPix( pix ), 0 ) ).r;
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


#define OUTPUT_DITHER_CODES 1.0

float3 outputCodeStepLinear( const float3 linearColor )
{
    float3 l = clamp( linearColor, (float3)1e-5, (float3)1.0 );

    float3 slope = lerp( (float3)12.92,
                         ( 1.055 / 2.4 ) * pow( l, (float3)( 1.0 / 2.4 - 1.0 ) ),
                         l > (float3)0.0031308 );

    return (float3)( 1.0 / 255.0 ) / slope;
}

float interleavedGradientNoise( const float2 p )
{
    const float3 magic = float3( 0.06711056, 0.00583715, 52.9829189 );
    return frac( magic.z * frac( dot( p, magic.xy ) ) );
}

float outputDither( const int2 pix, const uint channel )
{
    const float structured = interleavedGradientNoise( (float2)pix + 0.5 + (float)channel * 31.7 );
    const float white = (float)( murmurHash33( uint3( (uint)pix.x, (uint)pix.y, channel ) ).x & 0xFFFFu ) / (float)UINT16_MAX;

    return structured + white - 1.0;
}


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
        virtualdepth = framebufDepthWorld_Sampled.Load( int3( getCheckerboardPix( pix ), 0 ) ).r;
        isSky = isSkyPix( pix, virtualdepth );
    }

    if( needVol )
    {
        hdr = applyVolumetrics( pix, hdr, invExposure, virtualdepth, isSky );
    }
#if SHIPPING_HACK
    float3 acidFog = texelFetchAcidFog(pix);
    if( any( isnan( acidFog ) ) || any( isinf( acidFog ) ) )
    {
        acidFog = (float3)0.0;
    }
    hdr += max( acidFog, (float3)0.0 ) * invExposure;
#endif
    if( needFog )
    {
        hdr = applyLevelFog( pix, hdr, invExposure, virtualdepth, isSky );
    }

    if( ( globalUniform.cameraMediaType == MEDIA_TYPE_WATER ||
          globalUniform.cameraMediaType == MEDIA_TYPE_ACID ) &&
        isfinite( postEffectsControl.opticalCaControl.z ) &&
        postEffectsControl.opticalCaControl.z > 1e-4 &&
        globalUniform.debugShowFlags == 0u )
    {
        float waterDist = 0.0;
        float sceneDist = 0.0;
        bool isFirstPerson = false;
        bool exitedLiquid = false;
        computeUnderwaterDistance( pix, waterDist, sceneDist, isFirstPerson, exitedLiquid );

        if( !isFirstPerson && waterDist > 0.35 )
        {
            const bool isAcid = ( globalUniform.cameraMediaType == MEDIA_TYPE_ACID );
            const float effDist = max( waterDist - 0.45, 0.0 );
            const float3 rayDir = normalize( getRayDir( screenUV ) );
            const float3 worldUp = ( dot( globalUniform.worldUpVector.xyz, globalUniform.worldUpVector.xyz ) > 1e-4 )
                ? normalize( globalUniform.worldUpVector.xyz )
                : float3( 0.0, 0.0, 1.0 );

            const float3 midPos = globalUniform.cameraPosition.xyz + rayDir * min( waterDist * 0.5, 7.0 );
            const float3 drift = isAcid
                ? ( float3( 0.08, -0.06, 0.0 ) + worldUp * 0.14 )
                : float3( 0.18, 0.11, 0.02 );
            const float noiseFreq = isAcid ? 0.85 : 0.48;
            const float turbFbm = underwaterFbm2( midPos * noiseFreq - drift * globalUniform.time );
            const float turbVar = lerp( 0.78, 1.22, turbFbm );

            const float murkIntensity = clamp( postEffectsControl.opticalCaControl.z, 0.0, 2.0 );
            const float murkDensity = isfinite( postEffectsControl.opticalCaControl.w )
                ? max( postEffectsControl.opticalCaControl.w, 0.0 )
                : 1.0;

            const float rawExt = 1.0 - exp( -effDist * ( isAcid ? 0.24 : 0.085 ) * murkDensity * turbVar );
            const float murkAlpha = min( rawExt, isAcid ? 0.86 : 0.78 ) * saturate( murkIntensity * ( isAcid ? 0.90 : 0.85 ) );

            const float safeAdapt = isfinite( tonemapping[0].adaptedLuminance )
                ? max( tonemapping[0].adaptedLuminance, 1e-4 )
                : 0.1;
            const float darkCaveGate = safeAdapt / ( safeAdapt + 0.025 );
            const float murkDisplayBase = ( isAcid ? 0.38 : 0.24 ) * darkCaveGate;
            const float upGrad = lerp( 0.70, 1.25, saturate( dot( rayDir, worldUp ) * 0.5 + 0.5 ) );
            const float3 localShafts = max( framebufGodRaysFiltered_Sampled.Load( int3( pix, 0 ) ).rgb, (float3)0.0 );
            const float3 murkTint = underwaterMediumTint( globalUniform.cameraMediaType );
            const float3 murkColor =
                murkTint * ( murkDisplayBase * upGrad * invExposure ) +
                localShafts * lerp( (float3)1.0, murkTint * 2.4, 0.45 ) * ( isAcid ? 0.40 : 0.32 );

            hdr = lerp( hdr, murkColor, saturate( murkAlpha ) );
        }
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
    const float depth_n = framebufDepthWorld_Sampled.Load(int3(nCbPix, 0)).r;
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

    const float depth_c = framebufDepthWorld_Sampled.Load(int3(cbPix, 0)).r;
    if (depth_c > globalUniform.rayLength)
    {
        return (float3)0.0;
    }

    const int width = (int)globalUniform.renderWidth;
    const int height = (int)globalUniform.renderHeight;
    const int halfWidth = width / 2;
    const int fieldLeft = (cbPix.x >= halfWidth) ? halfWidth : 0;
    const int fieldRight = (cbPix.x >= halfWidth) ? width : halfWidth;
    const bool canCrossFields = framebufThroughput_Sampled.Load(int3(cbPix, 0)).a <= 0.5;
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
            const int2 nCb = q2FlatToChecker(int2(pix.x, fy), width);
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
            if (nCb.x < fieldLeft || nCb.x >= fieldRight || nCb.y < 0 || nCb.y >= height)
            {
                continue;
            }
            if (abs(q2CheckerToFlat(nCb, width).x - pix.x) > 1)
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

    const float depth_c = framebufDepthWorld_Sampled.Load(int3(cbPix, 0)).r;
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
    const int halfWidth = width / 2;
    const int fieldLeft = (cbPix.x >= halfWidth) ? halfWidth : 0;
    const int fieldRight = (cbPix.x >= halfWidth) ? width : halfWidth;
    const bool canCrossFields = framebufThroughput_Sampled.Load(int3(cbPix, 0)).a <= 0.5;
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
            const int2 nCb = q2FlatToChecker(int2(pix.x, fy), width);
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
            if (nCb.x < fieldLeft || nCb.x >= fieldRight || nCb.y < 0 || nCb.y >= height)
            {
                continue;
            }
            if (abs(q2CheckerToFlat(nCb, width).x - pix.x) > 1)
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
