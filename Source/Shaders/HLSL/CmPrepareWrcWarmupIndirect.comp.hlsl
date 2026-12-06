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
// Converts the atomic WRC camera-warmup counter queued by CmFinalGather into a clamped
// VkDispatchIndirectCommand (groupsX, 1, 1) plus clamped active item count.

#define Q2_WRC_MAX_WARMUP_CELLS 8192u

[[vk::binding(0, 0)]] RWStructuredBuffer<uint> g_wrcWarmupArgs;

[numthreads(1, 1, 1)]
void main()
{
    const uint activeCount = min(g_wrcWarmupArgs[3], Q2_WRC_MAX_WARMUP_CELLS);
    g_wrcWarmupArgs[0] = (activeCount + 63u) / 64u;
    g_wrcWarmupArgs[1] = 1u;
    g_wrcWarmupArgs[2] = 1u;
    g_wrcWarmupArgs[3] = activeCount;
}
