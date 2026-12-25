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



#define DESC_SET_GLOBAL_UNIFORM 0
#define DESC_SET_DECALS 3
#include "ShaderCommonHLSLFunc.hlsli"

float4 getPosition(uint vertexIndex)
{
    const uint b = 1u << (vertexIndex % 14);

    return float4(
        float((0x287A & b) != 0) - 0.5,
        float((0x02AF & b) != 0) - 0.5,
        float((0x31E3 & b) != 0) - 0.5,
        1.0
    );
}

void main(
    uint vertexIndex : SV_VertexID,
    uint instanceIndex : SV_InstanceID,
    [[vk::location(0)]] nointerpolation out uint outInstanceIndex : TEXCOORD0,
    [[vk::location(1)]] nointerpolation out float4 outWorldToLocalC0 : TEXCOORD1,
    [[vk::location(2)]] nointerpolation out float4 outWorldToLocalC1 : TEXCOORD2,
    [[vk::location(3)]] nointerpolation out float4 outWorldToLocalC2 : TEXCOORD3,
    [[vk::location(4)]] nointerpolation out float4 outWorldToLocalC3 : TEXCOORD4,
    out float4 outPosition : SV_Position)
{
    const ShDecalInstance decal = decalInstances[instanceIndex];

    outInstanceIndex = instanceIndex;
    outWorldToLocalC0 = float4(decal.invRow0.x, decal.invRow1.x, decal.invRow2.x, 0.0);
    outWorldToLocalC1 = float4(decal.invRow0.y, decal.invRow1.y, decal.invRow2.y, 0.0);
    outWorldToLocalC2 = float4(decal.invRow0.z, decal.invRow1.z, decal.invRow2.z, 0.0);
    outWorldToLocalC3 = float4(decal.invRow0.w, decal.invRow1.w, decal.invRow2.w, 1.0);
    outPosition = mul(mul(mul(globalUniform.projection, globalUniform.view), decal.transform), getPosition(vertexIndex));
}
