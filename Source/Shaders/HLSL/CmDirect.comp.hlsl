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

#define COMPUTE_SHADER_INLINE_RT 1
#define QR_INLINE_SHADOW_FULL 1
#define MATERIAL_MAX_ALBEDO_LAYERS 0

#define DESC_SET_TLAS 0
#define DESC_SET_FRAMEBUFFERS 1
#define DESC_SET_GLOBAL_UNIFORM 2
#define DESC_SET_VERTEX_DATA 3
#define DESC_SET_TEXTURES 4
#define DESC_SET_RANDOM 5
#define DESC_SET_LIGHT_SOURCES 6
#define DESC_SET_RAY_STATS 11
#define DESC_SET_CLOUD_SHADOW 12
#define LIGHT_SAMPLE_METHOD (LIGHT_SAMPLE_METHOD_DIRECT)
#define Q2_RNG_CELL_SELECT 200

[[vk::constant_id(0)]] const uint directSpecMode = 2u;
[[vk::constant_id(1)]] const uint directSpecAreaLights = 2u;
[[vk::constant_id(2)]] const uint directSpecShadowMode = 2u;
[[vk::constant_id(3)]] const uint directSpecHasSss = 1u;
#define QR_DIRECT_SPEC_MODE        directSpecMode
#define QR_DIRECT_SPEC_AREA_LIGHTS directSpecAreaLights
#define QR_DIRECT_SPEC_SHADOW_MODE directSpecShadowMode
#define QR_DIRECT_SPEC_HAS_SSS     directSpecHasSss

// Direct lighting (Compute + inline RayQuery). Without ReSTIR this is the whole pass
// (grid / cluster NEE plus a separate sun ray). With ReSTIR it is dispatch 2 of 2, after
// CmDirectInitial.comp has written every pixel's initial+temporal reservoir to the
// intermediate slot.

#include "RaygenCommon.hlsli"
#include "Q2Asvgf.hlsli"
#include "Q2LightLists.hlsli"
#include "GlobalLightSampling.hlsli"
#include "RestirSampling.hlsli"
#include "SubsurfaceTranslucency.hlsli"
#include "DirectRestirShading.hlsli"
#include "AreaSpecularLtc.hlsli"
#include "DirectShadeCore.hlsli"

[numthreads(8, 4, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const int2 pix = int2(dispatchThreadID.xy);
    if (pix.x >= int(globalUniform.renderWidth) || pix.y >= int(globalUniform.renderHeight))
    {
        return;
    }
    const uint shadowRayCount = q2DirectShadePixel(pix);
    if (shadowRayCount > 0u)
    {
        rayStatsAddWave(RAY_STATS_CATEGORY_SHADOW_DIRECT, shadowRayCount);
    }
}
