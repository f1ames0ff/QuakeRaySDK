// Copyright (C) 2019, NVIDIA CORPORATION. All rights reserved.
// Copyright (c) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>
//
// This file is a port of shader/checkerboard_interleave.comp from Quake 2 RTX (https://github.com/NVIDIA/Q2RTX),
// which is distributed under the terms of the GNU General Public License
// version 2.  It has been adapted to the renderer interface of this project.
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
// Ported from Q2RTX (GPL v2) shader/checkerboard_interleave.comp. Resolves the
// checkerboarded ASVGF output (Q2Color) into the regular-layout PreFinal, which
// the rest of the qray post chain (rasterizer, tonemapping) consumes.
//

// HLSL counterpart of CmQ2Interleave.comp.
//
// Spellings that had to change:
//   * gl_GlobalInvocationID -> SV_DispatchThreadID, and the golden's local_size_x/y = 16 become
//     [numthreads(16, 16, 1)] on the entry point
//   * texelFetch(t, p, 0) -> t.Load(int3(p, 0)), imageStore(img, p, v) -> img[p] = v, and
//     mix(a, b, 0.5) -> lerp(a, b, 0.5)
//   * vec4(0) -> (float4)0: the same four-zero vector, and vec4(max(vec3(0.0), rgb), 0) keeps its
//     shape with the renamed types
//   * the golden's two int(globalUniform.renderWidth/Height) conversions keep their spelling as
//     (int)(...), a truncating cast like the GLSL constructor
//
// What did not change: the early out, the checkerboard field/separator helpers, the fourth tap
// whose offset depends on the parity of opos.x, the two edge pixels that are zeroed, the fixed
// 0.25 average of the four taps, and the two components of the mixed color.

#define DESC_SET_FRAMEBUFFERS 0
#define DESC_SET_GLOBAL_UNIFORM 1
#include "ShaderCommonHLSLFunc.hlsli"

float4 safe_load(int2 pos)
{
    if(pos.x < 0 || pos.y < 0 || pos.x >= (int)(globalUniform.renderWidth) || pos.y >= (int)(globalUniform.renderHeight))
        return (float4)0;

    return framebufQ2Color_Sampled.Load(int3( pos, 0 ));
}

float4 resolveQ2Color(int2 opos)
{
    const float4 center = framebufQ2Color_Sampled.Load(int3(opos, 0));

    // Split surfaces (water/glass) store refl/refr on opposite pixel parities -
    // cross-resolve from the 4 direct cardinal linear neighbors.
    if (!wasSplit(framebufThroughput_Sampled.Load(int3(opos, 0)).a))
    {
        return center;
    }

    const int width = (int)globalUniform.renderWidth;
    const int height = (int)globalUniform.renderHeight;
    const int2 offsets[4] = { int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1) };
    float4 accum = (float4)0.0;
    float weightSum = 0.0;
    [unroll]
    for (int k = 0; k < 4; k++)
    {
        const int2 tap = opos + offsets[k];
        if (tap.x >= 0 && tap.x < width && tap.y >= 0 && tap.y < height)
        {
            accum += framebufQ2Color_Sampled.Load(int3(tap, 0));
            weightSum += 1.0;
        }
    }
    const float4 neighbors = (weightSum > 0.0) ? (accum / weightSum) : center;
    return float4(lerp(center.rgb, neighbors.rgb, 0.5), center.a);
}

float4 sampleGlassLayer(int2 pix, bool reflection)
{
    float3 color = framebufQ2Color_Sampled.Load(int3(pix, 0)).rgb;
    const uint flags = framebufPrimaryToReflRefr_Sampled.Load(int3(pix, 0)).r;
    if (wasSplit(framebufThroughput_Sampled.Load(int3(pix, 0)).a) &&
        (flags & (GEOM_INST_FLAG_MEDIA_TYPE_WATER | GEOM_INST_FLAG_MEDIA_TYPE_ACID)) != 0u)
    {
        color *= 0.5;
    }
    if (reflection)
    {
        color += texelFetchScreenEmisRT(pix) *
            globalUniform.emissionMaxScreenColor * saturate(globalUniform.emissionBlendStrength);
        color += framebufGodRaysFiltered_Sampled.Load(int3(pix, 0)).rgb;
    }
    return float4(color, 0.0);
}

#include "GlassLayers.hlsli"

[numthreads(16, 16, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const int2 pix = int2(dispatchThreadID.xy);
    if (pix.x >= (int)globalUniform.renderWidth || pix.y >= (int)globalUniform.renderHeight)
    {
        return;
    }
    float3 color = resolveQ2Color(pix).rgb;
    const float glass = framebufQ2GlassFilter_Sampled.Load(int3(pix, 0)).a;
    if (globalUniform.glassBlur != 0u && abs(glass) >= 1.0)
    {
        color = reconstructGlassLayer(pix, false).rgb;
        const float fresnel = framebufQ2GlassReflection[pix].a;
        framebufQ2GlassReflection[pix] = float4(reconstructGlassLayer(pix, true).rgb, fresnel);
    }
    framebufPreFinal[pix] = float4(max((float3)0.0, color), 0.0);
}
