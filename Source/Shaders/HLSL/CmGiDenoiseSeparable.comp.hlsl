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
// Separable 1D bilateral denoiser (H then V, R = 3) for Final Gather diffuse
// RGB 2-band SH using FP16-packed LDS (< 3 KiB per threadgroup) with hit-distance
// adaptive spatial kernels, explicit hit-distance delta weights, normal/depth weights,
// and dark-room outlier firefly suppression.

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
[[vk::binding(4, DESC_SET_GI_DENOISE)]] Texture2D<uint4>  g_inNormalGeometry;
[[vk::binding(5, DESC_SET_GI_DENOISE)]] Texture2D<float4> g_inViewDepth;
[[vk::binding(6, DESC_SET_GI_DENOISE)]] Texture2D<float4> g_inViewDirection;
[[vk::binding(7, DESC_SET_GI_DENOISE)]] Texture2D<float4> g_inSurfacePosition;

[[vk::binding(16, DESC_SET_GI_DENOISE), vk::image_format("rgba16f")]] RWTexture2D<float4> g_outDiffuseShR;
[[vk::binding(17, DESC_SET_GI_DENOISE), vk::image_format("rgba16f")]] RWTexture2D<float4> g_outDiffuseShG;
[[vk::binding(18, DESC_SET_GI_DENOISE), vk::image_format("rgba16f")]] RWTexture2D<float4> g_outDiffuseShB;
[[vk::binding(19, DESC_SET_GI_DENOISE), vk::image_format("rg16f")]]   RWTexture2D<float4> g_outDiffuseMeta;

#define GI_DENOISE_GROUP_DIM 8
#define GI_DENOISE_GROUP_THREADS 64
#define GI_DENOISE_RADIUS 3
#define GI_DENOISE_MAJOR (GI_DENOISE_GROUP_DIM + 2 * GI_DENOISE_RADIUS)
#define GI_DENOISE_TILE (GI_DENOISE_MAJOR * GI_DENOISE_GROUP_DIM)

// Coalesced 2D tile (14x8 for horizontal, 8x14 for vertical) = 112 texels (< 6 KiB LDS).
groupshared uint2 s_shR[GI_DENOISE_TILE];
groupshared uint2 s_shG[GI_DENOISE_TILE];
groupshared uint2 s_shB[GI_DENOISE_TILE];
groupshared uint  s_meta[GI_DENOISE_TILE];
groupshared uint2 s_geoNorm[GI_DENOISE_TILE];
groupshared float s_depth[GI_DENOISE_TILE];
groupshared float3 s_pos[GI_DENOISE_TILE];

float giDcLuma(const float4 shR, const float4 shG, const float4 shB)
{
    return getLuminance(max(float3(shR.x, shG.x, shB.x), (float3)0.0)) * 0.88622693;
}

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

[numthreads(GI_DENOISE_GROUP_DIM, GI_DENOISE_GROUP_DIM, 1)]
void main(uint3 groupID : SV_GroupID, uint3 groupThreadID : SV_GroupThreadID, uint groupIndex : SV_GroupIndex)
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
    const int tid = int(groupIndex);
    const int tileW = (axis == 0) ? GI_DENOISE_MAJOR : GI_DENOISE_GROUP_DIM;
    const int slotStep = (axis == 0) ? 1 : GI_DENOISE_GROUP_DIM;

    const uint blockIdx = groupID.x / uint(stride);
    const uint lanePhase = groupID.x % uint(stride);
    const int base1D = int(blockIdx * GI_DENOISE_GROUP_DIM) * stride + int(lanePhase);
    const int baseOther = int(groupID.y * GI_DENOISE_GROUP_DIM);

    for (int slot = tid; slot < GI_DENOISE_TILE; slot += GI_DENOISE_GROUP_THREADS)
    {
        const int localY = slot / tileW;
        const int localX = slot - localY * tileW;
        const int2 rawFg = (axis == 0)
            ? int2(base1D + (localX - GI_DENOISE_RADIUS) * stride, baseOther + localY)
            : int2(baseOther + localX, base1D + (localY - GI_DENOISE_RADIUS) * stride);
        const int2 fg = clamp(rawFg, int2(0, 0), max(gridDim - int2(1, 1), int2(0, 0)));
        const bool inGrid = rawFg.x >= 0 && rawFg.y >= 0 && rawFg.x < gridDim.x && rawFg.y < gridDim.y;

        const int2 regPix = q2FgSampleCoord(fg, step, globalUniform.frameId, width, height);
        const int2 cbPix = getCheckerboardPix(regPix);

        const float4 shR = g_inDiffuseShR.Load(int3(fg, 0));
        const float4 shG = g_inDiffuseShG.Load(int3(fg, 0));
        const float4 shB = g_inDiffuseShB.Load(int3(fg, 0));
        float2 meta = g_inDiffuseMeta.Load(int3(fg, 0)).xy;
        const float3 geoNorm = decodeNormal(g_inNormalGeometry.Load(int3(cbPix, 0)).r);
        const float depth = g_inViewDepth.Load(int3(cbPix, 0)).r;
        const float4 surfPosEnc = g_inSurfacePosition.Load(int3(cbPix, 0));
        const uint surfFlags = asuint(surfPosEnc.w);
        const float surfTag = ((surfFlags & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u)
            ? 2.0
            : (((surfFlags & (uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC) | SURFACE_FLAG_MOVABLE)) != 0u) ? 1.0 : 0.0);

        if (!inGrid || !(abs(depth) <= globalUniform.rayLength) || meta.y < 0.5)
        {
            meta.y = 0.0;
        }
        else if (depth < 0.0)
        {
            meta.y = (isRegularPixOdd(regPix) != 0) ? 2.0 : 1.0;
        }
        else
        {
            meta.y = 1.0;
        }

        s_shR[slot] = packHalf4(shR);
        s_shG[slot] = packHalf4(shG);
        s_shB[slot] = packHalf4(shB);
        s_meta[slot] = packHalf2(meta);
        s_geoNorm[slot] = packHalf4(float4(geoNorm, surfTag));
        s_depth[slot] = depth;
        s_pos[slot] = surfPosEnc.xyz;
    }

    GroupMemoryBarrierWithGroupSync();

    const int localOutX = int(groupThreadID.x);
    const int localOutY = int(groupThreadID.y);
    const int2 fgCoord = (axis == 0)
        ? int2(base1D + localOutX * stride, baseOther + localOutY)
        : int2(baseOther + localOutX, base1D + localOutY * stride);
    if (fgCoord.x < 0 || fgCoord.y < 0 || fgCoord.x >= gridDim.x || fgCoord.y >= gridDim.y)
    {
        return;
    }

    const int cSlot = (axis == 0)
        ? (localOutY * GI_DENOISE_MAJOR + localOutX + GI_DENOISE_RADIUS)
        : ((localOutY + GI_DENOISE_RADIUS) * GI_DENOISE_GROUP_DIM + localOutX);
    const float4 cShR = unpackHalf4(s_shR[cSlot]);
    const float4 cShG = unpackHalf4(s_shG[cSlot]);
    const float4 cShB = unpackHalf4(s_shB[cSlot]);
    const float2 cMeta = unpackHalf2(s_meta[cSlot]);
    const float4 cGeoTag = unpackHalf4(s_geoNorm[cSlot]);
    const float3 cGeoNorm = safeNormalize(cGeoTag.xyz);
    const float cSurfTag = cGeoTag.w;
    const float cDepth = s_depth[cSlot];
    const float3 cPos = s_pos[cSlot];

    if (cMeta.y < 0.5 || !(abs(cDepth) <= globalUniform.rayLength))
    {
        g_outDiffuseShR[fgCoord] = (float4)0.0;
        g_outDiffuseShG[fgCoord] = (float4)0.0;
        g_outDiffuseShB[fgCoord] = (float4)0.0;
        g_outDiffuseMeta[fgCoord] = (float4)0.0;
        return;
    }

    const int2 cRegPix = q2FgSampleCoord(fgCoord, step, globalUniform.frameId, width, height);
    const int2 cCbPix = getCheckerboardPix(cRegPix);
    const float3 cViewDir = (cDepth > 0.0)
        ? safeNormalize(getRayDir(getPixelUVWithJitter(cRegPix)))
        : safeNormalize(g_inViewDirection.Load(int3(cCbPix, 0)).xyz);
    const float grazing = smoothstep(0.45, 0.10, abs(dot(cGeoNorm, cViewDir)));
    const float depthRelTol = max(
        abs(cDepth) * lerp((stride > 1) ? 0.08 : 0.06, (stride > 1) ? 0.32 : 0.28, grazing),
        (stride > 1) ? 0.08 : 0.05);
    const float invDepthRelTol = 1.0 / depthRelTol;
    const bool isStaticSurf = (cSurfTag < 0.5);
    const float planeTol = max(
        abs(cDepth) * lerp((stride > 1) ? 0.06 : 0.04, (stride > 1) ? 0.16 : 0.12, grazing),
        (stride > 1) ? 0.05 : 0.035);
    const float invPlaneTol = 1.0 / max(planeTol * 0.5, 1e-3);

    const float diffHitC = cMeta.x;
    const float sigmaDiff = lerp(1.5, 3.0, saturate(diffHitC / 2.5));
    const float negInv2Sigma2 = -0.5 / (sigmaDiff * sigmaDiff);
    const float lumaC = giDcLuma(cShR, cShG, cShB);
    const float activeSunBounce = (globalUniform.directionalLightExists != 0u)
        ? max(globalUniform.sunBounce.z, 0.0)
        : 0.0;
    const float sunAllowance = activeSunBounce * (Q2_FG_SH_C0 * Q2_FG_SH_NORM_FACTOR * 0.88622693 * 0.45);

    float4 neighShR = (float4)0.0;
    float4 neighShG = (float4)0.0;
    float4 neighShB = (float4)0.0;
    float neighHit = 0.0;
    float neighW = 0.0;

    [unroll]
    for (int r = -GI_DENOISE_RADIUS; r <= GI_DENOISE_RADIUS; r++)
    {
        if (r == 0)
        {
            continue;
        }
        const int jSlot = cSlot + r * slotStep;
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
        if (cDepth < 0.0 && abs(jMeta.y - cMeta.y) > 0.25)
        {
            continue;
        }

        const float4 jGeoTag = unpackHalf4(s_geoNorm[jSlot]);
        const float jSurfTag = jGeoTag.w;
        if ((cSurfTag > 1.5) != (jSurfTag > 1.5))
        {
            continue;
        }
        if (cDepth > 0.0 && jDepth > 0.0 &&
            abs(cSurfTag - jSurfTag) > 0.5 &&
            abs(jDepth - cDepth) > 0.04 * max(abs(cDepth), 0.25))
        {
            continue;
        }
        const float3 jGeoNorm = jGeoTag.xyz;
        const float geoDot = saturate(dot(cGeoNorm, jGeoNorm));
        if (geoDot <= 0.45)
        {
            continue;
        }

        float planeArg = 0.0;
        if (isStaticSurf)
        {
            const float3 deltaPos = s_pos[jSlot] - cPos;
            const float planeErr = max(abs(dot(deltaPos, cGeoNorm)), abs(dot(deltaPos, jGeoNorm)));
            if (planeErr > planeTol)
            {
                continue;
            }
            planeArg = square(planeErr * invPlaneTol);
        }

        const float g2 = geoDot * geoDot;
        const float g4 = g2 * g2;
        const float wGeoNorm = g4 * g4;
        const float depthArg = square((jDepth - cDepth) * invDepthRelTol);
        const float fr = float(r);
        const float spatArg = (fr * fr) * (-negInv2Sigma2);
        const float wBaseSpatial = wGeoNorm * exp(-(depthArg + planeArg + spatArg));
        if (wBaseSpatial <= 1e-4)
        {
            continue;
        }

        const float diffHitJ = jMeta.x;
        const float hitDenom = max(min(diffHitC, diffHitJ) * 0.75 + 0.5, 0.5);
        const float wHitDiff = lerp(0.45, 1.0, exp(-square((diffHitJ - diffHitC) / hitDenom)));

        const float4 jShR = unpackHalf4(s_shR[jSlot]);
        const float4 jShG = unpackHalf4(s_shG[jSlot]);
        const float4 jShB = unpackHalf4(s_shB[jSlot]);
        float wDiff = wBaseSpatial * wHitDiff;
        if (globalUniform.antiFireflyEnabled != 0u)
        {
            const float lumaJ = giDcLuma(jShR, jShG, jShB);
            wDiff *= 1.0 / (1.0 + max(0.0, lumaJ - lumaC * 2.8 - 0.04 - sunAllowance) * 2.2);
        }
        else if (cSurfTag >= 0.5)
        {
            const float lumaJ = giDcLuma(jShR, jShG, jShB);
            wDiff *= 1.0 / (1.0 + max(0.0, lumaJ - lumaC * 3.5 - 0.08 - sunAllowance) * 1.5);
        }

        neighShR += jShR * wDiff;
        neighShG += jShG * wDiff;
        neighShB += jShB * wDiff;
        neighHit += diffHitJ * wDiff;
        neighW += wDiff;
    }

    float4 clampedCShR = cShR;
    float4 clampedCShG = cShG;
    float4 clampedCShB = cShB;
    if ((globalUniform.antiFireflyEnabled != 0u || cSurfTag >= 0.5) && neighW >= 0.65)
    {
        const float invNeighW = 1.0 / neighW;
        const float neighMeanLuma = giDcLuma(neighShR * invNeighW, neighShG * invNeighW, neighShB * invNeighW);
        const float tW = saturate((neighW - 0.65) / 2.0);
        const float sunClampBoost = min(sunAllowance, neighMeanLuma * 10.0 + sunAllowance * 0.35);
        const float maxAllowed = (globalUniform.antiFireflyEnabled != 0u)
            ? (neighMeanLuma * lerp(3.8, 2.6, tW) + 0.008 + sunClampBoost)
            : (neighMeanLuma * lerp(4.8, 3.5, tW) + 0.015 + sunClampBoost);
        if (lumaC > maxAllowed)
        {
            const float scale = maxAllowed / max(lumaC, 1e-4);
            clampedCShR *= scale;
            clampedCShG *= scale;
            clampedCShB *= scale;
        }
    }

    const float invDiffW = 1.0 / (1.0 + neighW);
    g_outDiffuseShR[fgCoord] = (clampedCShR + neighShR) * invDiffW;
    g_outDiffuseShG[fgCoord] = (clampedCShG + neighShG) * invDiffW;
    g_outDiffuseShB[fgCoord] = (clampedCShB + neighShB) * invDiffW;
    g_outDiffuseMeta[fgCoord] = float4((diffHitC + neighHit) * invDiffW, 1.0, 0.0, 0.0);
}
