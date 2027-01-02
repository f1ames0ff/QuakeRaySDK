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

bool hasGodRaysFeature()
{
    return (globalUniform.sceneFeatureParams.x &
            (SCENE_FEATURE_HAS_GOD_RAYS | SCENE_FEATURE_HAS_WATER_OR_ACID |
             SCENE_FEATURE_HAS_REFL_REFR)) != 0u;
}

float3 blendEmissionDelta( const float3 baseColor, const float3 layer, const float3 scale, const uint mode )
{
    if( mode == 0u )
    {
        return (float3)0.0;
    }
    if( mode == 2u )
    {
        return layer;
    }

    const float3 invScale = 1.0 / max( scale, (float3)1e-5 );
    const float3 bSurf    = baseColor * invScale;
    const float3 eSurf    = layer * invScale;

    const float3 base     = clamp( bSurf, (float3)0.0, (float3)1.0 );
    const float3 emiss    = clamp( eSurf, (float3)0.0, (float3)1.0 );
    const float3 validMask = float3(
        scale.x > 1e-5 ? 1.0 : 0.0,
        scale.y > 1e-5 ? 1.0 : 0.0,
        scale.z > 1e-5 ? 1.0 : 0.0 );
    if( mode == 1u )
    {
        return validMask * ( scale * max( emiss * ( (float3)1.0 - base ), (float3)0.0 ) + max( layer - scale, (float3)0.0 ) );
    }

    const float  coverage = clamp( max( max( eSurf.x, eSurf.y ), eSurf.z ), 0.0, 1.0 );

    float3 blended = emiss;
    if( mode == 3u )
    {
        blended = lerp( 2.0 * base * emiss, 1.0 - 2.0 * ( 1.0 - base ) * ( 1.0 - emiss ), step( (float3)0.5, base ) );
    }
    else if( mode == 4u )
    {
        blended = lerp( 2.0 * base * emiss, 1.0 - 2.0 * ( 1.0 - base ) * ( 1.0 - emiss ), step( (float3)0.5, emiss ) );
    }
    else if( mode == 5u )
    {
        blended = clamp( base / max( (float3)1.0 - emiss, (float3)1e-3 ), (float3)0.0, (float3)1.0 );
    }
    blended = max( blended, base );

    return validMask * ( scale * ( blended - base ) * coverage + max( layer - scale, (float3)0.0 ) );
}

float3 blendEmissionLayer( const float3 hdr, const float3 layer, const uint mode )
{
    return hdr + blendEmissionDelta( max( hdr, (float3)0.0 ), max( layer, (float3)0.0 ), (float3)1.0, mode );
}

uint decodeEmissionBlendMode( const uint code )
{
    if( code < 1u || code > 6u )
    {
        return globalUniform.emissionBlendMode;
    }
    return min( code - 1u, 5u );
}

bool isLeftOutOfBounds( int x )
{
    return x == 0;
}

bool isRightOutOfBounds( int x )
{
    return x == (int)globalUniform.renderWidth - 1;
}

float3 evalBounceSampleEmissionDelta( const int2 regSamplePix, const int2 cbSamplePix, const float emisScale, out float3 outRawEmis )
{
    outRawEmis = texelFetchScreenEmisRT( regSamplePix );
    if( all( outRawEmis <= (float3)0.0 ) )
    {
        return (float3)0.0;
    }

    const uint mode = decodeEmissionBlendMode(
        unpackPrimaryEmisBlendCode( framebufPrimaryToReflRefr_Sampled.Load( int3( cbSamplePix, 0 ) ).g ) );
    if( mode == 0u )
    {
        return (float3)0.0;
    }

    const float3 layer = outRawEmis * emisScale;
    if( mode == 2u )
    {
        return layer;
    }

    const float3 tp = max( framebufThroughput_Sampled.Load( int3( cbSamplePix, 0 ) ).rgb, (float3)0.0 );
    const float3 q2Col = globalUniform.coreQ2RTX != 0u
        ? max( framebufQ2Color_Sampled.Load( int3( cbSamplePix, 0 ) ).rgb, (float3)0.0 )
        : max( framebufFinal.Load( regSamplePix ).rgb, (float3)0.0 );

    return blendEmissionDelta( q2Col, layer, tp, mode );
}

#ifndef FUSED_PREPARE_HDR_NO_GLASS_BLUR
float4 sampleGlassLayer(int2 pix, bool reflection)
{
    return hasGodRaysFeature()
        ? framebufGodRaysFiltered_Sampled.Load(int3(pix, 0))
        : (float4)0.0;
}

#include "GlassLayers.hlsli"
#endif

float3 sampleGlassBackground( const int2 pix,
                              out bool outHasScreenEmis,
                              out float outPureSceneLum,
                              out float outGlassAlpha,
                              out bool outWasSplit )
{
    const int2   cbPix              = getCheckerboardPix( pix );
    const bool   hasGodRays         = hasGodRaysFeature();
    const bool   hasReflRefr        = (globalUniform.sceneFeatureParams.x & SCENE_FEATURE_HAS_REFL_REFR) != 0u;
    const bool   checkReflRefr      = hasReflRefr || (globalUniform.coreQ2RTX == 0u);
    const float4 godRays            = hasGodRays
        ? framebufGodRaysFiltered_Sampled.Load( int3( pix, 0 ) )
        : (float4)0.0;
    const float  shaftTransmittance = saturate( 1.0 - godRays.a );
    float3       transRgb           = (float3)shaftTransmittance;
    if (godRays.a > 1e-4)
    {
        const float peak = max(godRays.r, max(godRays.g, godRays.b));
        if (peak > 1e-5)
        {
            const float3 normRgb = max(godRays.rgb, (float3)0.0) / peak;
            const float minNorm = min(normRgb.r, min(normRgb.g, normRgb.b));
            const float purity = smoothstep(0.65, 0.96, 1.0 - minNorm);
            if (purity > 1e-4)
            {
                const float safeT = max(shaftTransmittance, 1e-4);
                transRgb = pow((float3)safeT, (float3)1.0 + ((float3)1.0 - normRgb) * (2.2 * purity));
            }
        }
    }
    const float3 pureSceneHdr = max( framebufFinal.Load( pix ).rgb, (float3)0.0 );
    float3       hdr          = pureSceneHdr * transRgb;
    const float3 screenEmis   = framebufScreenEmission_Sampled.Load( int3( pix, 0 ) ).rgb;
    const bool   anyScreenEmis = any( screenEmis > (float3)0.0 );
    outHasScreenEmis          = any( screenEmis > (float3)1e-4 );
    outPureSceneLum           = getLuminance( pureSceneHdr );

    const float4 tpCenter = checkReflRefr
        ? framebufThroughput_Sampled.Load( int3( cbPix, 0 ) )
        : float4( 1.0, 1.0, 1.0, 0.0 );
    outWasSplit = checkReflRefr && wasSplit( tpCenter.a );
    const bool needOwnCode = anyScreenEmis || ( checkReflRefr && tpCenter.a != 0.0 );
    const uint ownCode = needOwnCode
        ? unpackPrimaryEmisBlendCode( framebufPrimaryToReflRefr_Sampled.Load( int3( cbPix, 0 ) ).g )
        : 0u;
    const uint emisBlendMode = decodeEmissionBlendMode( ownCode );
#ifndef FUSED_PREPARE_HDR_NO_GLASS_BLUR
    const bool  checkGlass = (globalUniform.coreQ2RTX != 0) && ((globalUniform.glassBlur != 0u) || hasReflRefr);
    const float glass      = checkGlass ? framebufQ2GlassFilter_Sampled.Load( int3( cbPix, 0 ) ).a : 0.0;
#else
    const float glass      = 0.0;
#endif
    outGlassAlpha          = glass;

    if( globalUniform.coreQ2RTX != 0 )
    {
#ifndef FUSED_PREPARE_HDR_NO_GLASS_BLUR
        hdr += (hasGodRays && globalUniform.glassBlur != 0u && abs( glass ) >= 1.0) ?
            reconstructGlassLayer( pix, false ).rgb : godRays.rgb;
#else
        hdr += godRays.rgb;
#endif
    }
    else if( tpCenter.a == 0.0 )
    {
        hdr += godRays.rgb;
    }

    const float strength  = clamp( globalUniform.emissionBlendStrength, 0.0, 1.0 );
    const float emisScale = globalUniform.emissionMaxScreenColor * strength;
    if( strength <= 0.0 )
    {
        return hdr;
    }

    if( tpCenter.a == 0.0 || ( globalUniform.glassBlur != 0u && abs( glass ) >= 1.0 ) )
    {
        if( !anyScreenEmis )
        {
            return hdr;
        }
        return blendEmissionLayer( hdr, screenEmis * emisScale, emisBlendMode );
    }

    float3 resolvedRtEmis = (float3)0.0;
    float3 rtDelta        = evalBounceSampleEmissionDelta( pix, cbPix, emisScale, resolvedRtEmis );
    if( wasSplit( tpCenter.a ) )
    {
        const int height    = (int)globalUniform.renderHeight;
        float3    crossDelta = (float3)0.0;
        float3    crossEmis  = (float3)0.0;
        float     weightSum  = 0.0;

        if( !isLeftOutOfBounds( cbPix.x ) )
        {
            const int2 nPix = pix + int2( -1, 0 );
            float3     nEmis;
            crossDelta += evalBounceSampleEmissionDelta( nPix, getCheckerboardPix( nPix ), emisScale, nEmis );
            crossEmis  += nEmis;
            weightSum  += 1.0;
        }
        if( !isRightOutOfBounds( cbPix.x ) )
        {
            const int2 nPix = pix + int2( 1, 0 );
            float3     nEmis;
            crossDelta += evalBounceSampleEmissionDelta( nPix, getCheckerboardPix( nPix ), emisScale, nEmis );
            crossEmis  += nEmis;
            weightSum  += 1.0;
        }
        if( pix.y + 1 < height )
        {
            const int2 nPix = pix + int2( 0, 1 );
            float3     nEmis;
            crossDelta += evalBounceSampleEmissionDelta( nPix, getCheckerboardPix( nPix ), emisScale, nEmis );
            crossEmis  += nEmis;
            weightSum  += 1.0;
        }
        if( pix.y - 1 >= 0 )
        {
            const int2 nPix = pix + int2( 0, -1 );
            float3     nEmis;
            crossDelta += evalBounceSampleEmissionDelta( nPix, getCheckerboardPix( nPix ), emisScale, nEmis );
            crossEmis  += nEmis;
            weightSum  += 1.0;
        }

        const float3 avgDelta = weightSum > 0.0 ? ( crossDelta / weightSum ) : rtDelta;
        const float3 avgEmis  = weightSum > 0.0 ? ( crossEmis / weightSum ) : resolvedRtEmis;
        rtDelta        = lerp( rtDelta, avgDelta, 0.5 );
        resolvedRtEmis = lerp( resolvedRtEmis, avgEmis, 0.5 );
    }

    hdr += rtDelta * shaftTransmittance;

    const float3 overlayEmis  = screenEmis - resolvedRtEmis;
    const float  resolvedPeak = max( resolvedRtEmis.x, max( resolvedRtEmis.y, resolvedRtEmis.z ) );
    const float  overlayEps   = 4e-3 * max( resolvedPeak, 1.0 );
    if( any( overlayEmis > overlayEps ) )
    {
        hdr = blendEmissionLayer( hdr, max( overlayEmis, (float3)0.0 ) * emisScale, emisBlendMode );
    }

    return hdr;
}
