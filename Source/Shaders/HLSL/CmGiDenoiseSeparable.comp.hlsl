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
// Separable 1D bilateral denoiser (H then V, R = 3) for Final Gather RGB 2-band SH
// & specular using FP16-packed LDS (< 4 KiB per threadgroup) with hit-distance-adaptive
// spatial kernels, explicit hit-distance delta weights, and normal/depth/roughness weights.

#define DESC_SET_GI_DENOISE 0
#define DESC_SET_GLOBAL_UNIFORM 1
#include "ShaderCommonHLSLFunc.hlsli"
#include "FinalGatherCommon.hlsli"

struct GiDenoisePush
{
    uint passAxis;
};
[[vk::push_constant]] ConstantBuffer<GiDenoisePush> g_giDenoisePush;

[[vk::binding(0, DESC_SET_GI_DENOISE)]] Texture2D<float4> g_inDiffuseShR;
[[vk::binding(1, DESC_SET_GI_DENOISE)]] Texture2D<float4> g_inDiffuseShG;
[[vk::binding(2, DESC_SET_GI_DENOISE)]] Texture2D<float4> g_inDiffuseShB;
[[vk::binding(3, DESC_SET_GI_DENOISE)]] Texture2D<float4> g_inDiffuseMeta;
[[vk::binding(4, DESC_SET_GI_DENOISE)]] Texture2D<float4> g_inSpecular;
[[vk::binding(5, DESC_SET_GI_DENOISE)]] Texture2D<uint4>  g_inNormal;
[[vk::binding(6, DESC_SET_GI_DENOISE)]] Texture2D<uint4>  g_inNormalGeometry;
[[vk::binding(7, DESC_SET_GI_DENOISE)]] Texture2D<float4> g_inMetallicRoughness;
[[vk::binding(8, DESC_SET_GI_DENOISE)]] Texture2D<float4> g_inViewDepth;
[[vk::binding(9, DESC_SET_GI_DENOISE)]] Texture2D<float4> g_inViewDirection;

[[vk::binding(16, DESC_SET_GI_DENOISE), vk::image_format("rgba16f")]] RWTexture2D<float4> g_outDiffuseShR;
[[vk::binding(17, DESC_SET_GI_DENOISE), vk::image_format("rgba16f")]] RWTexture2D<float4> g_outDiffuseShG;
[[vk::binding(18, DESC_SET_GI_DENOISE), vk::image_format("rgba16f")]] RWTexture2D<float4> g_outDiffuseShB;
[[vk::binding(19, DESC_SET_GI_DENOISE), vk::image_format("rg16f")]]   RWTexture2D<float4> g_outDiffuseMeta;
[[vk::binding(20, DESC_SET_GI_DENOISE), vk::image_format("rgba16f")]] RWTexture2D<float4> g_outSpecular;

#define GI_DENOISE_GROUP_THREADS 64
#define GI_DENOISE_RADIUS 3
#define GI_DENOISE_TILE (GI_DENOISE_GROUP_THREADS + 2 * GI_DENOISE_RADIUS)

// Total LDS per group: 70 * (6 * 8B + 2 * 4B) = 3920 bytes (< 4 KiB).
groupshared uint2 s_shR[GI_DENOISE_TILE];
groupshared uint2 s_shG[GI_DENOISE_TILE];
groupshared uint2 s_shB[GI_DENOISE_TILE];
groupshared uint  s_meta[GI_DENOISE_TILE];
groupshared uint2 s_spec[GI_DENOISE_TILE];
groupshared uint2 s_normRough[GI_DENOISE_TILE];
groupshared uint2 s_geoNorm[GI_DENOISE_TILE];
groupshared float s_depth[GI_DENOISE_TILE];

uint packHalf2(const float2 v)
{
    const float2 clamped = clamp(v, (float2)-65500.0, (float2)65500.0);
    return f32tof16(clamped.x) | (f32tof16(clamped.y) << 16u);
}

float2 unpackHalf2(const uint p)
{
    return float2(f16tof32(p & 0xFFFFu), f16tof32(p >> 16u));
}

uint2 packHalf4(const float4 v)
{
    const float4 clamped = clamp(v, (float4)-65500.0, (float4)65500.0);
    return uint2(
        f32tof16(clamped.x) | (f32tof16(clamped.y) << 16u),
        f32tof16(clamped.z) | (f32tof16(clamped.w) << 16u));
}

float4 unpackHalf4(const uint2 p)
{
    return float4(
        f16tof32(p.x & 0xFFFFu),
        f16tof32(p.x >> 16u),
        f16tof32(p.y & 0xFFFFu),
        f16tof32(p.y >> 16u));
}

[numthreads(GI_DENOISE_GROUP_THREADS, 1, 1)]
void main(uint3 groupID : SV_GroupID, uint3 groupThreadID : SV_GroupThreadID)
{
    const int width = int(globalUniform.renderWidth);
    const int height = int(globalUniform.renderHeight);
    if (width <= 0 || height <= 0)
    {
        return;
    }

    const int step = q2FgGridStep(globalUniform.finalGatherParams.y);
    const int2 gridDim = q2FgGridDim(width, height, step);
    const int axis = (g_giDenoisePush.passAxis & 1u) != 0u ? 1 : 0;
    const int stride = max(int(g_giDenoisePush.passAxis >> 1u), 1);
    const int tid = int(groupThreadID.x);

    const uint blockIdx = groupID.x / uint(stride);
    const uint lanePhase = groupID.x % uint(stride);
    const int base1D = int(blockIdx * GI_DENOISE_GROUP_THREADS) * stride + int(lanePhase);

    for (int slot = tid; slot < GI_DENOISE_TILE; slot += GI_DENOISE_GROUP_THREADS)
    {
        const int coord1D = base1D + (slot - GI_DENOISE_RADIUS) * stride;
        const int2 rawFg = (axis == 0)
            ? int2(coord1D, int(groupID.y))
            : int2(int(groupID.y), coord1D);
        const int2 fg = clamp(rawFg, int2(0, 0), max(gridDim - int2(1, 1), int2(0, 0)));
        const bool inGrid = rawFg.x >= 0 && rawFg.y >= 0 && rawFg.x < gridDim.x && rawFg.y < gridDim.y;

        const int2 regPix = q2FgSampleCoord(fg, step, globalUniform.frameId, width, height);
        const int2 cbPix = getCheckerboardPix(regPix);

        const float4 shR = g_inDiffuseShR.Load(int3(fg, 0));
        const float4 shG = g_inDiffuseShG.Load(int3(fg, 0));
        const float4 shB = g_inDiffuseShB.Load(int3(fg, 0));
        float2 meta = g_inDiffuseMeta.Load(int3(fg, 0)).xy;
        const float4 spec = g_inSpecular.Load(int3(fg, 0));
        const float3 normal = decodeNormal(g_inNormal.Load(int3(cbPix, 0)).r);
        const float3 geoNorm = decodeNormal(g_inNormalGeometry.Load(int3(cbPix, 0)).r);
        const float rough = g_inMetallicRoughness.Load(int3(cbPix, 0)).y;
        const float depth = g_inViewDepth.Load(int3(cbPix, 0)).r;

        if (!inGrid || !(abs(depth) <= globalUniform.rayLength))
        {
            meta.y = 0.0;
        }

        s_shR[slot] = packHalf4(shR);
        s_shG[slot] = packHalf4(shG);
        s_shB[slot] = packHalf4(shB);
        s_meta[slot] = packHalf2(meta);
        s_spec[slot] = packHalf4(spec);
        s_normRough[slot] = packHalf4(float4(normal, rough));
        s_geoNorm[slot] = packHalf4(float4(geoNorm, 0.0));
        s_depth[slot] = depth;
    }

    GroupMemoryBarrierWithGroupSync();

    const int out1D = base1D + tid * stride;
    const int2 fgCoord = (axis == 0)
        ? int2(out1D, int(groupID.y))
        : int2(int(groupID.y), out1D);
    if (fgCoord.x < 0 || fgCoord.y < 0 || fgCoord.x >= gridDim.x || fgCoord.y >= gridDim.y)
    {
        return;
    }

    const int cSlot = tid + GI_DENOISE_RADIUS;
    const float4 cShR = unpackHalf4(s_shR[cSlot]);
    const float4 cShG = unpackHalf4(s_shG[cSlot]);
    const float4 cShB = unpackHalf4(s_shB[cSlot]);
    const float2 cMeta = unpackHalf2(s_meta[cSlot]);
    const float4 cSpec = unpackHalf4(s_spec[cSlot]);
    const float4 cNormRough = unpackHalf4(s_normRough[cSlot]);
    const float3 cNorm = safeNormalize(cNormRough.xyz);
    const float3 cGeoNorm = safeNormalize(unpackHalf4(s_geoNorm[cSlot]).xyz);
    const float cRough = cNormRough.w;
    const float cDepth = s_depth[cSlot];

    if (cMeta.y < 0.5 || !(abs(cDepth) <= globalUniform.rayLength))
    {
        g_outDiffuseShR[fgCoord] = (float4)0.0;
        g_outDiffuseShG[fgCoord] = (float4)0.0;
        g_outDiffuseShB[fgCoord] = (float4)0.0;
        g_outDiffuseMeta[fgCoord] = (float4)0.0;
        g_outSpecular[fgCoord] = (float4)0.0;
        return;
    }

    const int2 cRegPix = q2FgSampleCoord(fgCoord, step, globalUniform.frameId, width, height);
    const int2 cCbPix = getCheckerboardPix(cRegPix);
    const float3 cViewDir = safeNormalize(g_inViewDirection.Load(int3(cCbPix, 0)).xyz);
    const float grazing = smoothstep(0.45, 0.10, abs(dot(cGeoNorm, cViewDir)));
    const float depthRelTol = max(
        abs(cDepth) * lerp((stride > 1) ? 0.08 : 0.06, (stride > 1) ? 0.32 : 0.28, grazing),
        (stride > 1) ? 0.08 : 0.05);

    const float diffHitC = cMeta.x;
    const float specHitC = cSpec.w;
    const float sigmaDiff = lerp(1.5, 3.0, saturate(diffHitC / 2.5));
    const float sigmaSpec = lerp(0.6, 2.8, saturate(cRough * 1.5)) *
                            lerp(0.65, 1.4, saturate(specHitC * 0.25));

    float4 sumShR = cShR;
    float4 sumShG = cShG;
    float4 sumShB = cShB;
    float sumDiffHit = diffHitC;
    float sumDiffW = 1.0;

    const bool filterSpec = cRough < Q2_FG_SPEC_ROUGHNESS_CUTOFF;
    float4 sumSpec = filterSpec ? cSpec : (float4)0.0;
    float sumSpecW = filterSpec ? 1.0 : 0.0;

    [unroll]
    for (int r = -GI_DENOISE_RADIUS; r <= GI_DENOISE_RADIUS; r++)
    {
        if (r == 0)
        {
            continue;
        }
        const int jSlot = cSlot + r;
        const float2 jMeta = unpackHalf2(s_meta[jSlot]);
        if (jMeta.y < 0.5)
        {
            continue;
        }

        const float jDepth = s_depth[jSlot];
        if (!(abs(jDepth) <= globalUniform.rayLength) || (cDepth * jDepth) <= 0.0)
        {
            continue;
        }

        const float3 jGeoNorm = safeNormalize(unpackHalf4(s_geoNorm[jSlot]).xyz);
        const float geoDot = saturate(dot(cGeoNorm, jGeoNorm));
        if (geoDot <= 0.45)
        {
            continue;
        }

        const float wGeoNorm = pow(geoDot, 8.0);
        const float wDepth = exp(-square((jDepth - cDepth) / depthRelTol));
        const float wBaseDiffuse = wGeoNorm * wDepth;
        if (wBaseDiffuse <= 1e-4)
        {
            continue;
        }

        const float diffHitJ = jMeta.x;
        const float hitDenom = max(min(diffHitC, diffHitJ) * 0.75 + 0.5, 0.5);
        const float wHitDiff = lerp(0.25, 1.0, exp(-square((diffHitJ - diffHitC) / hitDenom)));

        const float fr = float(r);
        const float wSpatDiff = exp(-0.5 * (fr * fr) / (sigmaDiff * sigmaDiff));
        const float wDiff = wBaseDiffuse * wSpatDiff * wHitDiff;

        sumShR += unpackHalf4(s_shR[jSlot]) * wDiff;
        sumShG += unpackHalf4(s_shG[jSlot]) * wDiff;
        sumShB += unpackHalf4(s_shB[jSlot]) * wDiff;
        sumDiffHit += diffHitJ * wDiff;
        sumDiffW += wDiff;

        const float4 jNormRough = unpackHalf4(s_normRough[jSlot]);
        if (filterSpec && jNormRough.w < Q2_FG_SPEC_ROUGHNESS_CUTOFF)
        {
            const float3 jNorm = safeNormalize(jNormRough.xyz);
            const float nDot = saturate(dot(cNorm, jNorm));
            if (nDot > 0.20)
            {
                const float4 jSpec = unpackHalf4(s_spec[jSlot]);
                const float wSpecNorm = pow(nDot, lerp(32.0, 4.0, saturate(cRough * 1.5)));
                const float wRough = exp(-square((jNormRough.w - cRough) / max(0.08, 0.25 * cRough)));
                const float rawWHitSpec = exp(-square((jSpec.w - specHitC) / max(min(jSpec.w, specHitC) * 0.5 + 0.5, 0.5)));
                const float wHitSpec = lerp(rawWHitSpec, 1.0, smoothstep(0.05, 0.20, cRough));
                const float wSpatSpec = exp(-0.5 * (fr * fr) / (sigmaSpec * sigmaSpec));
                const float wSpec = wSpecNorm * wDepth * wRough * wHitSpec * wSpatSpec;
                sumSpec += jSpec * wSpec;
                sumSpecW += wSpec;
            }
        }
    }

    const float invDiffW = 1.0 / max(sumDiffW, 1e-5);
    g_outDiffuseShR[fgCoord] = sumShR * invDiffW;
    g_outDiffuseShG[fgCoord] = sumShG * invDiffW;
    g_outDiffuseShB[fgCoord] = sumShB * invDiffW;
    g_outDiffuseMeta[fgCoord] = float4(sumDiffHit * invDiffW, 1.0, 0.0, 0.0);
    g_outSpecular[fgCoord] = filterSpec ? (sumSpec / max(sumSpecW, 1e-5)) : (float4)0.0;
}
