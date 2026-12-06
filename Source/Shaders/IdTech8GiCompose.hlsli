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
// Descriptor Set 2 bindings for sampling full-resolution Wave 2 Final Gather
// diffuse/specular GI and SSDO bent-normal + visibility in Compose passes.

#ifndef IDTECH8_GI_COMPOSE_HLSLI_
#define IDTECH8_GI_COMPOSE_HLSLI_

#ifdef DESC_SET_IDTECH8_GI
[[vk::binding(0, DESC_SET_IDTECH8_GI)]] Texture2D<uint4>  g_giUpscaledDiffuse;
[[vk::binding(1, DESC_SET_IDTECH8_GI)]] Texture2D<float4> g_giUpscaledSpecular;
[[vk::binding(2, DESC_SET_IDTECH8_GI)]] Texture2D<float4> g_ssdoBentNormalVis;

float3 q2LoadGiUpscaledDiffuse(const int2 regPix)
{
    return decodeE5B9G9R9(g_giUpscaledDiffuse.Load(int3(regPix, 0)).r);
}
#endif

#endif // IDTECH8_GI_COMPOSE_HLSLI_
