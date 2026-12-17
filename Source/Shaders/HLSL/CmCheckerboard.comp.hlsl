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

bool isLeftOutOfBounds(int checkerboardPix_X)
{
    return
        checkerboardPix_X == 0 ||
        checkerboardPix_X == getCheckerboardSeparatorX();
}

bool isRightOutOfBounds(int checkerboardPix_X)
{
    return
        checkerboardPix_X == getCheckerboardSeparatorX() - 1 ||
        checkerboardPix_X == (int)globalUniform.renderWidth - 1;
}

float3 resolveCheckerboard( Texture2D<uint4> src, const int2 regularPix, const int2 checkerboardPix, const float3 center )
{
    const int height = (int)globalUniform.renderHeight;
    float3 accum = (float3)0.0;
    float weightSum = 0.0;

    if (!isLeftOutOfBounds(checkerboardPix.x))
    {
        accum += decodeE5B9G9R9(src.Load(int3(regularPix + int2(-1, 0), 0)).r);
        weightSum += 1.0;
    }
    if (!isRightOutOfBounds(checkerboardPix.x))
    {
        accum += decodeE5B9G9R9(src.Load(int3(regularPix + int2(1, 0), 0)).r);
        weightSum += 1.0;
    }
    if (regularPix.y + 1 < height)
    {
        accum += decodeE5B9G9R9(src.Load(int3(regularPix + int2(0, 1), 0)).r);
        weightSum += 1.0;
    }
    if (regularPix.y - 1 >= 0)
    {
        accum += decodeE5B9G9R9(src.Load(int3(regularPix + int2(0, -1), 0)).r);
        weightSum += 1.0;
    }

    const float3 crossColor = weightSum > 0.0 ? (accum / weightSum) : center;
    return lerp( center, crossColor, 0.5 );
}

float4 resolveParticleLayer(const int2 regularPix, const float4 center)
{
    const int width = (int)globalUniform.renderWidth;
    const int height = (int)globalUniform.renderHeight;
    const int2 offsets[4] = { int2(-1, 0), int2(1, 0), int2(0, 1), int2(0, -1) };
    float4 accum = (float4)0.0;
    float weightSum = 0.0;

    [unroll]
    for (int k = 0; k < 4; k++)
    {
        const int2 tapPix = regularPix + offsets[k];
        if (tapPix.x < 0 || tapPix.x >= width || tapPix.y < 0 || tapPix.y >= height)
        {
            continue;
        }

        const int2 tapCbPix = getCheckerboardPix(tapPix);
        const float tapGlass = framebufQ2GlassFilter_Sampled.Load(int3(tapCbPix, 0)).a;
        if (abs(tapGlass) >= 4.0 && needResolveCheckerboard(tapCbPix))
        {
            accum += framebufQ2ParticleLayer_Sampled.Load(int3(tapPix, 0));
            weightSum += 1.0;
        }
    }

    const float4 crossLayer = weightSum > 0.0 ? (accum / weightSum) : center;
    return lerp(center, crossLayer, 0.5);
}

float4 sampleGlassLayer(int2 pix, bool reflection)
{
    return float4(texelFetchScreenEmisRT(pix), framebufDepthNdc.Load(pix).r);
}

#include "GlassLayers.hlsli"

[numthreads(COMPUTE_COMPOSE_GROUP_SIZE_X, COMPUTE_COMPOSE_GROUP_SIZE_Y, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const int2 pix             = int2( dispatchThreadID.x, dispatchThreadID.y );
    const int2 checkerboardPix = getCheckerboardPix( pix );

    if( (uint)pix.x >= (uint)globalUniform.renderWidth || (uint)pix.y >= (uint)globalUniform.renderHeight )
    {
        return;
    }

    float3 hdr  = framebufPreFinal_Sampled.Load(int3( pix, 0 )).rgb;
    float3 emis = texelFetchScreenEmisRT(pix);
    float3 fog  = texelFetchAcidFogRT(pix);

    const float glass = framebufQ2GlassFilter_Sampled.Load(int3(checkerboardPix, 0)).a;
    /* The traced particle stand-ins' layer, composited here on purpose: this pass runs right after
       the pane's half-field reconstruction and writes FINAL, so the layer never passes the
       checkerboard resolve (which mixed a one-field contribution at half weight) and lands before
       the raster overlay draws the raster particles - the same temporal treatment they get. The
       layer is written by the reflect/refract raygen at plain pixels and only for the panes it
       covered, so the mask gates the read. */
    if (abs(glass) >= 4.0)
    {
        float4 particleLayer = framebufQ2ParticleLayer_Sampled.Load(int3(pix, 0));
        if (globalUniform.glassBlur == 0u && needResolveCheckerboard(checkerboardPix))
        {
            particleLayer = resolveParticleLayer(pix, particleLayer);
        }
        hdr = particleLayer.rgb + hdr * (1.0 - saturate(particleLayer.a));
    }
    if (globalUniform.glassBlur != 0u && abs(glass) >= 1.0)
    {
        const float4 background = reconstructGlassLayer(pix, false);
        emis = background.rgb;
        if (glass <= -1.0)
        {
            framebufDepthNdc[pix] = (float4)(background.a > 0.0 ? background.a : 1.0);
        }
    }
    else if( needResolveCheckerboard( checkerboardPix ) )
    {
        emis = resolveCheckerboard( framebufScreenEmisRT_Sampled, pix, checkerboardPix, emis );
        fog  = resolveCheckerboard( framebufAcidFogRT_Sampled, pix, checkerboardPix, fog );

        const int2 pairPix = int2(pix.x ^ 1, pix.y);
        if (pairPix.x < (int)globalUniform.renderWidth)
        {
            const int2 evenPix = (isRegularPixOdd(pix) == 0) ? pix : pairPix;
            const int2 oddPix  = (isRegularPixOdd(pix) != 0) ? pix : pairPix;
            const int2 evenCb = getCheckerboardPix(evenPix);
            const int2 oddCb  = getCheckerboardPix(oddPix);
            if (needResolveCheckerboard(evenCb) && needResolveCheckerboard(oddCb))
            {
                const float3 evenTp = framebufThroughput_Sampled.Load(int3(evenCb, 0)).rgb;
                const float3 oddTp  = framebufThroughput_Sampled.Load(int3(oddCb, 0)).rgb;
                const float evenW = dot(evenTp, float3(0.2126, 0.7152, 0.0722));
                const float oddW  = dot(oddTp,  float3(0.2126, 0.7152, 0.0722));
                const int2 chosenCb = (evenW > oddW * 1.15) ? evenCb : oddCb;
                const float2 resolvedMotion = framebufMotion_Sampled.Load(int3(chosenCb, 0)).rg;
                framebufMotionDlss[pix] = float4(resolvedMotion, 0.0, 0.0);
            }
        }
    }

    framebufFinal[pix] = float4( hdr, 0 );
    framebufScreenEmission[pix] = float4( emis, 0 );
    imageStoreAcidFog(pix, max(fog, (float3)0.0));
}
