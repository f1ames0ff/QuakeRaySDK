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

[[vk::binding(504, DESC_SET_FRAMEBUFFERS), vk::image_format("r8")]] RWTexture2D<float> checkerboardReactiveMask;

struct CheckerboardPush_BT
{
    uint fusedInterleave;
};

[[vk::push_constant]] ConstantBuffer<CheckerboardPush_BT> push;

float checkerboardLum(float3 c)
{
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

bool isLeftOutOfBounds(int x)
{
    return x == 0;
}

bool isRightOutOfBounds(int x)
{
    return x == (int)globalUniform.renderWidth - 1;
}

float3 resolveFusedQ2Color(const int2 pix)
{
    const float3 center = framebufQ2Color_Sampled.Load(int3(pix, 0)).rgb;
    if (!wasSplit(framebufThroughput_Sampled.Load(int3(pix, 0)).a))
    {
        return max((float3)0.0, center);
    }

    const int width = (int)globalUniform.renderWidth;
    const int height = (int)globalUniform.renderHeight;
    const int2 offsets[4] = { int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1) };
    float3 accum = (float3)0.0;
    float weightSum = 0.0;
    [unroll]
    for (int k = 0; k < 4; k++)
    {
        const int2 tap = pix + offsets[k];
        if (tap.x >= 0 && tap.x < width && tap.y >= 0 && tap.y < height)
        {
            accum += framebufQ2Color_Sampled.Load(int3(tap, 0)).rgb;
            weightSum += 1.0;
        }
    }
    const float3 neighbors = (weightSum > 0.0) ? (accum / weightSum) : center;
    return max((float3)0.0, lerp(center, neighbors, 0.5));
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

        const float tapGlass = framebufQ2GlassFilter_Sampled.Load(int3(tapPix, 0)).a;
        if (abs(tapGlass) >= 4.0 && needResolveCheckerboard(tapPix))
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
    const int2 checkerboardPix = pix;

    if( (uint)pix.x >= (uint)globalUniform.renderWidth || (uint)pix.y >= (uint)globalUniform.renderHeight )
    {
        return;
    }

    const bool hasFogVolumes =
        (globalUniform.sceneFeatureParams.x & (SCENE_FEATURE_HAS_FOG_VOLUMES | SCENE_FEATURE_HAS_WATER_OR_ACID)) != 0u;
    float3 hdr  = (push.fusedInterleave != 0u)
        ? resolveFusedQ2Color(pix)
        : framebufPreFinal_Sampled.Load(int3( pix, 0 )).rgb;
    float3 emis = texelFetchScreenEmisRT(pix);
    float3 fog  = hasFogVolumes ? texelFetchAcidFogRT(pix) : (float3)0.0;
    float reactive = 0.0;

    const float glass = framebufQ2GlassFilter_Sampled.Load(int3(checkerboardPix, 0)).a;
    /* The traced particle stand-ins' layer, composited here on purpose: this pass runs right after
       the pane's half-field reconstruction and writes FINAL, so the layer never passes the
       checkerboard resolve (which mixed a one-field contribution at half weight) and lands before
       the raster overlay draws the raster particles - the same temporal treatment they get. The
       layer is written by the reflect/refract raygen at plain pixels and only for the panes it
       covered, so the mask gates the read. */
    const bool hasReflRefr = (globalUniform.sceneFeatureParams.x & SCENE_FEATURE_HAS_REFL_REFR) != 0u;
    if (hasReflRefr && abs(glass) >= 4.0)
    {
        float4 particleLayer = framebufQ2ParticleLayer_Sampled.Load(int3(pix, 0));
        if (globalUniform.glassBlur == 0u && needResolveCheckerboard(checkerboardPix))
        {
            particleLayer = resolveParticleLayer(pix, particleLayer);
        }
        const float layerAlpha = saturate(particleLayer.a);
        const float scalarTrans = 1.0 - layerAlpha;
        float3 transRgb = (float3)scalarTrans;
        if (layerAlpha > 0.01 && layerAlpha < 0.99)
        {
            const float peak = max(particleLayer.r, max(particleLayer.g, particleLayer.b));
            if (peak > 1e-5)
            {
                const float3 normRgb = max(particleLayer.rgb, (float3)0.0) / peak;
                const float minNorm = min(normRgb.r, min(normRgb.g, normRgb.b));
                const float purity = smoothstep(0.65, 0.96, 1.0 - minNorm);
                if (purity > 1e-4)
                {
                    const float safeT = max(scalarTrans, 1e-4);
                    transRgb = pow((float3)safeT, (float3)1.0 + ((float3)1.0 - normRgb) * (2.2 * purity));
                }
            }
        }
        hdr = particleLayer.rgb + hdr * transRgb;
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
    else if (needResolveCheckerboard(checkerboardPix))
    {
        emis = resolveCheckerboard(framebufScreenEmisRT_Sampled, pix, checkerboardPix, emis);
        if (hasFogVolumes)
        {
            fog = resolveCheckerboard(framebufAcidFogRT_Sampled, pix, checkerboardPix, fog);
        }
    }

    if (needResolveCheckerboard(checkerboardPix))
    {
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
                const float evenW = checkerboardLum(evenTp);
                const float oddW  = checkerboardLum(oddTp);

                const float3 evenCol = max(framebufQ2Color_Sampled.Load(int3(evenCb, 0)).rgb, (float3)0.0);
                const float3 oddCol  = max(framebufQ2Color_Sampled.Load(int3(oddCb, 0)).rgb, (float3)0.0);
                const float emisScale = globalUniform.emissionMaxScreenColor * saturate(globalUniform.emissionBlendStrength);
                const float evenLum = checkerboardLum(evenCol + max(texelFetchScreenEmisRT(evenPix), (float3)0.0) * emisScale);
                const float oddLum  = checkerboardLum(oddCol  + max(texelFetchScreenEmisRT(oddPix),  (float3)0.0) * emisScale);

                const float2 rawEvenMotion = framebufMotion_Sampled.Load(int3(evenCb, 0)).rg;
                const float2 rawOddMotion  = framebufMotion_Sampled.Load(int3(oddCb, 0)).rg;
                const float2 evenMotion = all(isfinite(rawEvenMotion)) ? rawEvenMotion : (float2)0.0;
                const float2 oddMotion  = all(isfinite(rawOddMotion))  ? rawOddMotion  : (float2)0.0;

                const float2 renderSizeF = float2(globalUniform.renderWidth, globalUniform.renderHeight);
                const float mvDiffPx = (all(isfinite(rawEvenMotion)) && all(isfinite(rawOddMotion)))
                    ? length((evenMotion - oddMotion) * renderSizeF)
                    : 0.0;

                const uint evenFlags = asuint(framebufSurfacePosition_Sampled.Load(int3(evenCb, 0)).w);
                const uint oddFlags  = asuint(framebufSurfacePosition_Sampled.Load(int3(oddCb, 0)).w);
                const uint movingMask = uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC) |
                                        uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON_VIEWER) |
                                        uint(SURFACE_FLAG_MOVABLE);
                const bool evenMoving = (evenFlags & movingMask) != 0u;
                const bool oddMoving  = (oddFlags  & movingMask) != 0u;

                bool preferEven = false;
                if (evenLum + oddLum > 1e-4)
                {
                    preferEven = (evenMoving && !oddMoving) ? (evenLum > oddLum * 0.35) : (evenLum > oddLum * 1.05);
                }
                else
                {
                    preferEven = (evenW > oddW * 1.15);
                }
                const float2 resolvedMotion = preferEven ? evenMotion : oddMotion;
                framebufMotionDlss[pix] = float4(resolvedMotion, 0.0, 0.0);

                const float motionConflict = smoothstep(0.35, 2.5, mvDiffPx);
                const float totalLum = evenLum + oddLum;
                const float minorShare = (totalLum > 1e-4) ? (min(evenLum, oddLum) / totalLum) : 0.0;
                const float layerMix = smoothstep(0.015, 0.12, minorShare);
                reactive = motionConflict * layerMix * 0.90;
                if (evenMoving || oddMoving)
                {
                    reactive = max(reactive, smoothstep(0.25, 1.5, mvDiffPx) * 0.95);
                }
            }
        }
    }

    framebufFinal[pix] = float4( hdr, 0 );
    framebufScreenEmission[pix] = float4( emis, 0 );
    if (hasFogVolumes)
    {
        imageStoreAcidFog(pix, max(fog, (float3)0.0));
    }
    checkerboardReactiveMask[pix] = reactive;
}
