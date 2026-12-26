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

#define DESC_SET_TLAS 0
#define DESC_SET_GLOBAL_UNIFORM 2
#define DESC_SET_TEXTURES 4
#define DESC_SET_LIGHT_SOURCES 5
#define DESC_SET_CLOUD_SHADOW 6
#define TRANSPARENCY_FROXELS_WRITEABLE 1

#include "ShaderCommonHLSLFunc.hlsli"
#include "Light.hlsli"
#include "CloudShadowWorld.hlsli"
#include "Q2LightGrid.hlsli"
#include "LightVolumeGpu.hlsli"
#include "TransparencyFroxels.hlsli"

[[vk::binding(0, DESC_SET_TLAS)]] RaytracingAccelerationStructure topLevelAS;

#include "TransparencyFroxelFill.hlsli"

[numthreads(4, 4, 4)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const uint3 froxelDim = q2TransparencyFroxelDim();
    if (globalUniform.transparencyFroxelParams.x == 0u ||
        froxelDim.x == 0u || froxelDim.y == 0u || froxelDim.z == 0u ||
        !all(dispatchThreadID < froxelDim))
    {
        return;
    }

    float3 unusedSh0;
    float3 unusedSunSh0;
    fillTransparencyFroxelSh(dispatchThreadID, froxelDim, unusedSh0, unusedSunSh0);
}
