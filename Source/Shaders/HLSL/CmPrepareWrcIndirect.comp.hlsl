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
// Converts the atomic active-cell counter accumulated by CmLightVolumeTrace into a clamped
// VkDispatchIndirectCommand (groupsX, 1, 1) plus clamped active cell count for CmLightVolumeShade.

#define DESC_SET_GLOBAL_UNIFORM 2
#define DESC_SET_LIGHT_SOURCES 6
#define QR_WRC_INDIRECT_ARGS_WRITEABLE 1
#include "ShaderCommonHLSLFunc.hlsli"
#include "RadianceCache.hlsli"

[numthreads(1, 1, 1)]
void main()
{
    const uint activeCount = min(q2WrcIndirectArgs[3], Q2_WRC_MAX_ACTIVE_CELLS);
    q2WrcIndirectArgs[0] = (activeCount + 63u) / 64u;
    q2WrcIndirectArgs[1] = 1u;
    q2WrcIndirectArgs[2] = 1u;
    q2WrcIndirectArgs[3] = activeCount;
}
