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

#include "Utils.hlsli"

struct RsGpuFluidFieldOutput
{
    [[vk::location(0)]] float4 outField : SV_Target0;
    [[vk::location(1)]] float4 outGeom  : SV_Target1;
    [[vk::location(2)]] float2 outAux   : SV_Target2;
};

RsGpuFluidFieldOutput main(
    [[vk::location(0)]] float4 inColor     : COLOR0,
    [[vk::location(1)]] float2 inUv        : TEXCOORD0,
    [[vk::location(2)]] float3 inNormal    : TEXCOORD1,
    [[vk::location(3)]] float  inViewDepth : TEXCOORD2,
    [[vk::location(4)]] float3 inAuxMeta   : TEXCOORD3)
{
    float2 q = inUv;
    if (inAuxMeta.x < 0.5)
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
    const float w = k * k * k * saturate(inAuxMeta.y);
    if (w <= 1e-4)
    {
        discard;
    }

    RsGpuFluidFieldOutput o;
    o.outField = float4(inColor.rgb * w, w);
    o.outGeom  = float4(safeNormalize(inNormal) * w, inViewDepth * w);
    o.outAux   = float2(saturate(inColor.a) * w, max(inAuxMeta.z, 0.0) * w);
    return o;
}
