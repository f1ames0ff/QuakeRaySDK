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
#include "ShaderCommonHLSLFunc.hlsli"

float3 blendEmissionLayer( const float3 hdr, const float3 layer, const uint mode )
{
    if( mode == 0u )
    {
        return hdr;
    }
    if( mode == 2u )
    {
        return hdr + layer;
    }

    const float3 base     = clamp( hdr, (float3)0.0, (float3)1.0 );
    const float3 emiss    = clamp( layer, (float3)0.0, (float3)1.0 );
    if( mode == 1u )
    {
        return hdr + max( emiss * ( (float3)1.0 - base ), (float3)0.0 ) + max( layer - (float3)1.0, (float3)0.0 );
    }

    const float  coverage = clamp( max( max( layer.x, layer.y ), layer.z ), 0.0, 1.0 );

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

    return hdr + ( blended - base ) * coverage + max( layer - 1.0, 0.0 );
}

uint decodeEmissionBlendMode( const uint code )
{
    if( code < 1u || code > 6u )
    {
        return globalUniform.emissionBlendMode;
    }
    return min( code - 1u, 5u );
}

float4 sampleGlassLayer(int2 pix, bool reflection)
{
    return framebufGodRaysFiltered_Sampled.Load(int3(pix, 0));
}

#include "GlassLayers.hlsli"

float3 sampleGlassBackground( const int2 pix, out bool outHasScreenEmis, out float outPureSceneLum )
{
    const float4 godRays = framebufGodRaysFiltered_Sampled.Load(int3(pix, 0));
    const float shaftTransmittance = saturate(1.0 - godRays.a);
    const float3 pureSceneHdr = max(framebufFinal.Load( pix ).rgb, (float3)0.0);
    float3 hdr = pureSceneHdr * shaftTransmittance;
    const float3 screenEmis = framebufScreenEmission_Sampled.Load(int3( pix, 0 )).rgb;
    outHasScreenEmis = any(screenEmis > (float3)1e-4);
    outPureSceneLum = getLuminance(pureSceneHdr);

    const uint emisBlendMode = decodeEmissionBlendMode(
        framebufPrimaryToReflRefr_Sampled.Load(int3( getCheckerboardPix( pix ), 0 )).a );

    if (globalUniform.coreQ2RTX != 0)
    {
        const float glass = framebufQ2GlassFilter_Sampled.Load(int3(getCheckerboardPix(pix), 0)).a;
        hdr += globalUniform.glassBlur != 0u && abs(glass) >= 1.0 ?
            reconstructGlassLayer(pix, false).rgb : godRays.rgb;
    }
    else
    {
        const float q2SplitFlag = framebufThroughput_Sampled.Load(int3( getCheckerboardPix(pix), 0 )).a;
        if (q2SplitFlag == 0.0)
        {
            hdr += godRays.rgb;
        }
    }

    const float strength = clamp( globalUniform.emissionBlendStrength, 0.0, 1.0 );
    const float3 layer   = screenEmis * globalUniform.emissionMaxScreenColor * strength;
    return blendEmissionLayer( hdr, layer, emisBlendMode );
}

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
    float3 color = sampleGlassBackground( pix, hasScreenEmis, pureSceneLum );
    if( any( isnan( color ) ) || any( isinf( color ) ) )
    {
        color = (float3)0.0;
        pureSceneLum = 0.0;
    }
    framebufBloomInput[pix] = float4( max( color, (float3)0.0 ), hasScreenEmis ? -1.0 : pureSceneLum );
}
