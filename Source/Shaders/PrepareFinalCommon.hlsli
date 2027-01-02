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
