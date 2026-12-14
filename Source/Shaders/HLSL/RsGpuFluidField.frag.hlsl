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

#define DESC_SET_GLOBAL_UNIFORM 2
#define DESC_SET_FRAMEBUFFERS   6

#include "ShaderCommonHLSLFunc.hlsli"

struct RsGpuFluidFieldOutput
{
    [[vk::location(0)]] float4 outField  : SV_Target0;
    [[vk::location(1)]] float4 outGeom   : SV_Target1;
    [[vk::location(2)]] float4 outOptics : SV_Target2;
    [[vk::location(3)]] float4 outLight  : SV_Target3;
};

RsGpuFluidFieldOutput main(
    [[vk::location(0)]] float4 inColor       : COLOR0,
    [[vk::location(1)]] float2 inUv          : TEXCOORD0,
    [[vk::location(2)]] float3 inNormal      : TEXCOORD1,
    [[vk::location(3)]] float  inViewDepth   : TEXCOORD2,
    [[vk::location(4)]] float2 inMeta        : TEXCOORD3,
    [[vk::location(5)]] float4 inOptics      : TEXCOORD4,
    [[vk::location(6)]] float4 inDirectLight : TEXCOORD5,
    float4 fragCoord : SV_Position)
{
    if ((globalUniform.glassParticles & 2u) != 0u)
    {
        const int2 cbPixGlass = getCheckerboardPix(int2(fragCoord.xy));
        const float4 glassMask = framebufQ2GlassFilter_Sampled.Load(int3(cbPixGlass, 0));
        if (abs(glassMask.a) >= 4.0 && inViewDepth > glassMask.z + max(2.5e-4, glassMask.z * 1e-4))
        {
            discard;
        }
    }

    float2 q = inUv;
    if (inMeta.x < 0.5)
    {
        const float tailFactor = lerp(0.45, 1.05, saturate(q.x * 0.5 + 0.5));
        q.y /= max(tailFactor, 0.2);
    }

    const float r2 = dot(q, q);
    if (r2 >= 1.0)
    {
        discard;
    }

    const float k = 1.0 - r2;
    const float w = k * k * k * saturate(inMeta.y);
    if (w <= 1e-4)
    {
        discard;
    }

    RsGpuFluidFieldOutput o;
    o.outField  = float4(inColor.rgb * w, w);
    o.outGeom   = float4(safeNormalize(inNormal) * w, inViewDepth * w);
    o.outOptics = float4(inOptics.rgb * w, inOptics.a * w);
    o.outLight  = float4(inDirectLight.rgb * w, inDirectLight.a * w);
    return o;
}
