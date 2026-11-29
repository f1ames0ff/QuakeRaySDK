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
// Commits staged irradiance-volume probe updates from the staging tail
// [Q2_LIGHT_VOLUME_STAGE_OFFSET .. Q2_LIGHT_VOLUME_STAGE_OFFSET + totalProbes - 1]
// into their live cascade/local probe slots [0 .. Q2_LIGHT_VOLUME_TOTAL_PROBES - 1]
// so multi-bounce volume reads during shading never race with sibling probe writes.

#define DESC_SET_GLOBAL_UNIFORM 2
#define DESC_SET_LIGHT_SOURCES 6

#include "ShaderCommonHLSL.hlsli"
#include "ShaderCommonHLSLFunc.hlsli"
#include "LightVolumeGpu.hlsli"

[numthreads(64, 1, 1)]
void main(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    if (!(globalUniform.lightVolumeParams.x > 0.0))
    {
        return;
    }

    const uint dispatchIndex = dispatchThreadId.x;
    ShLightVolumeInvocation inv;
    if (!q2LightVolumeResolveInvocation(dispatchIndex, inv))
    {
        return;
    }

    lightVolumeProbes[inv.probeIndex] = lightVolumeProbes[inv.stageIndex];
}
