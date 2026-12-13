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



struct DepthCopyingFrag_BT
{
    uint renderWidth;
    uint renderHeight;
};

[[vk::push_constant]] ConstantBuffer<DepthCopyingFrag_BT> depthCopyingPush;

#define DESC_SET_FRAMEBUFFERS 0
#define DESC_SET_GLOBAL_UNIFORM 1
#define DESC_SET_OCCLUDER_DEPTH 2
#include "ShaderCommonHLSLFunc.hlsli"

[[vk::binding(0, DESC_SET_OCCLUDER_DEPTH)]] Texture2D<float> occluderDepthTex;

void main(
    float4 fragCoord : SV_Position,
    out float depth : SV_Depth)
{
    const int2 pix = int2(fragCoord.xy);
    const float ndc = framebufDepthNdc_Sampled.Load(int3(pix, 0)).r;
    if (ndc < 0.999999)
    {
        depth = ndc;
        return;
    }

    uint occW = 0u;
    uint occH = 0u;
    occluderDepthTex.GetDimensions(occW, occH);
    if (occW == uint(globalUniform.renderWidth) && occH == uint(globalUniform.renderHeight))
    {
        const float occDist = occluderDepthTex.Load(int3(pix, 0));
        if (occDist > 0.0 && occDist < globalUniform.rayLength)
        {
            const float3 rayDir = getRayDir(getPixelUVWithJitter(pix));
            const float3 worldPos = globalUniform.cameraPosition.xyz + rayDir * occDist;
            const float4 viewPos = mul(globalUniform.view, float4(worldPos, 1.0));
            const float4 clipPos = mul(globalUniform.projection, viewPos);
            if (clipPos.w > 1e-6)
            {
                depth = clamp(clipPos.z / clipPos.w, 0.0, 1.0);
                return;
            }
        }
    }

    depth = 1.0;
}
