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

[[vk::binding(0, 2)]] RWStructuredBuffer<uint> glassBlurDispatchArgs;
[[vk::binding(1, 2), vk::image_format("rgba16f")]] RWTexture2D<float4> outScreenRadianceMip0;

struct PrepareHdrPush
{
    uint captureScreenRadiance;
};

[[vk::push_constant]] ConstantBuffer<PrepareHdrPush> push;

#include "PrepareHdrCommon.hlsli"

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
    float3 color = sampleGlassBackground( pix, hasScreenEmis, pureSceneLum, glassAlpha, pixWasSplit );
    if( any( isnan( color ) ) || any( isinf( color ) ) )
    {
        color = (float3)0.0;
        pureSceneLum = 0.0;
    }
    const float4 outHdr = float4( max( color, (float3)0.0 ), hasScreenEmis ? -1.0 : pureSceneLum );
    framebufBloomInput[pix] = outHdr;
    if( push.captureScreenRadiance != 0u )
    {
        outScreenRadianceMip0[pix] = outHdr;
    }

    const bool needsGlassBlur =
        (globalUniform.coreQ2RTX != 0) &&
        ((globalUniform.glassBlur != 0u)
             ? (abs(glassAlpha) >= 1.0)
             : (abs(glassAlpha) >= 4.02 && abs(glassAlpha) <= 5.01));
    if( needsGlassBlur && glassBlurDispatchArgs[0] == 0u )
    {
        const uint gx =
            (uint(globalUniform.renderWidth) + COMPUTE_COMPOSE_GROUP_SIZE_X - 1u) / COMPUTE_COMPOSE_GROUP_SIZE_X;
        InterlockedMax(glassBlurDispatchArgs[0], gx);
    }
}
