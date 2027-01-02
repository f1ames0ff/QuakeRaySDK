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
// GPU baker for optional VK_EXT_opacity_micromap (OC1_4_State) micro-triangles
// using the renderer's exact alpha-test threshold: (r+g+b)/3 * a + a < 0.5.

struct OmmBakePush
{
    uint triangleCount;
    uint subdivisionLevel;
    uint textureWidth;
    uint textureHeight;
};

[[vk::push_constant]] OmmBakePush g_ommPush;

struct OmmTriangleUv
{
    float2 uv0;
    float2 uv1;
    float2 uv2;
    uint dataWordOffset;
    uint pad;
};

[[vk::binding(0, 0)]] Texture2D<float4> g_cutoutTex;
[[vk::binding(1, 0)]] SamplerState g_cutoutSampler;
[[vk::binding(2, 0)]] StructuredBuffer<OmmTriangleUv> g_triUvs;
[[vk::binding(3, 0)]] RWStructuredBuffer<uint> g_outStates;
[[vk::binding(4, 0)]] RWStructuredBuffer<int> g_outIndices;

float EvalCutoutMetric(const float4 rgba)
{
    const float avgRgb = (rgba.r + rgba.g + rgba.b) * (1.0 / 3.0);
    return avgRgb * rgba.a + rgba.a;
}

uint ClassifyMicroTriangle(const float2 uvA, const float2 uvB, const float2 uvC)
{
    const float2 uvCentroid = (uvA + uvB + uvC) * (1.0 / 3.0);
    const float m0 = EvalCutoutMetric(g_cutoutTex.SampleLevel(g_cutoutSampler, uvA, 0.0));
    const float m1 = EvalCutoutMetric(g_cutoutTex.SampleLevel(g_cutoutSampler, uvB, 0.0));
    const float m2 = EvalCutoutMetric(g_cutoutTex.SampleLevel(g_cutoutSampler, uvC, 0.0));
    const float mc = EvalCutoutMetric(g_cutoutTex.SampleLevel(g_cutoutSampler, uvCentroid, 0.0));
    const float minM = min(min(m0, m1), min(m2, mc));
    const float maxM = max(max(m0, m1), max(m2, mc));
    if (maxM < 0.5)
    {
        return 0u; // transparent
    }
    if (minM >= 0.5)
    {
        return 1u; // opaque
    }
    return ((0.5 * (minM + maxM)) < 0.5) ? 2u : 3u;
}

[numthreads(64, 1, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    const uint triIdx = dtid.x;
    if (triIdx >= g_ommPush.triangleCount)
    {
        return;
    }

    const OmmTriangleUv tri = g_triUvs[triIdx];
    const uint level = min(g_ommPush.subdivisionLevel, 5u);
    const uint gridN = 1u << level;
    const uint microCount = gridN * gridN;
    const float invN = 1.0 / float(gridN);

    uint firstState = 0u;
    bool isUniform = true;
    uint word = 0u;
    uint outIdx = 0u;
    for (uint m = 0u; m < microCount; m++)
    {
        // Conservative uniform row-major barycentric grid sampling; real hardware
        // curve order is selected when the device supports VK_EXT_opacity_micromap.
        const uint row = uint(sqrt(float(m)));
        const uint col = m - row * row;
        const float u0 = float(col >> 1u) * invN;
        const float v0 = float(gridN - 1u - row) * invN;
        const bool upper = (col & 1u) != 0u;
        const float2 b0 = upper ? float2(u0 + invN, v0) : float2(u0, v0);
        const float2 b1 = upper ? float2(u0 + invN, v0 + invN) : float2(u0 + invN, v0);
        const float2 b2 = upper ? float2(u0, v0 + invN) : float2(u0, v0 + invN);

        const float2 uvA = tri.uv0 + (tri.uv1 - tri.uv0) * b0.x + (tri.uv2 - tri.uv0) * b0.y;
        const float2 uvB = tri.uv0 + (tri.uv1 - tri.uv0) * b1.x + (tri.uv2 - tri.uv0) * b1.y;
        const float2 uvC = tri.uv0 + (tri.uv1 - tri.uv0) * b2.x + (tri.uv2 - tri.uv0) * b2.y;
        const uint state = ClassifyMicroTriangle(uvA, uvB, uvC);

        if (m == 0u)
        {
            firstState = state;
        }
        else if (state != firstState)
        {
            isUniform = false;
        }

        const uint bitShift = (m & 15u) << 1u;
        word |= (state & 3u) << bitShift;
        if ((m & 15u) == 15u || (m + 1u) == microCount)
        {
            g_outStates[tri.dataWordOffset + outIdx] = word;
            outIdx++;
            word = 0u;
        }
    }

    if (isUniform)
    {
        g_outIndices[triIdx] = -1 - int(firstState);
    }
    else
    {
        g_outIndices[triIdx] = int(triIdx);
    }
}
