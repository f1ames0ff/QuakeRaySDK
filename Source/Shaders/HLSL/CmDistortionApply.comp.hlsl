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

#define DESC_SET_FRAMEBUFFERS 0
#define DESC_SET_GLOBAL_UNIFORM 1
#define DESC_SET_DISTORTION_PASS 2

#include "ShaderCommonHLSLFunc.hlsli"
#include "DistortionCommon.hlsli"

[[vk::binding(0, DESC_SET_DISTORTION_PASS)]] ConstantBuffer<DistortionParams_BT> distortionParams;
[[vk::binding(1, DESC_SET_DISTORTION_PASS)]] Texture2D<float4> hdrSource;
[[vk::binding(2, DESC_SET_DISTORTION_PASS)]] Texture2D<float4> distortionField;
[[vk::binding(3, DESC_SET_DISTORTION_PASS)]] SamplerState linearSampler;
[[vk::binding(4, DESC_SET_DISTORTION_PASS), vk::image_format("rgba16f")]] RWTexture2D<float4> distortedHdrOut;
[[vk::binding(5, DESC_SET_DISTORTION_PASS), vk::image_format("r8")]] RWTexture2D<float> reactiveMaskOut;
[[vk::binding(6, DESC_SET_DISTORTION_PASS)]] Texture2D<float> occluderDepthTex;
[[vk::binding(7, DESC_SET_DISTORTION_PASS)]] Texture2D<float> baseReactiveMask;

float distReadBaseReactive(const int2 pix, const int2 renderSize)
{
    uint bw = 0u;
    uint bh = 0u;
    baseReactiveMask.GetDimensions(bw, bh);
    if (bw != uint(renderSize.x) || bh != uint(renderSize.y))
    {
        return 0.0;
    }
    return saturate(baseReactiveMask.Load(int3(pix, 0)));
}

bool distReadDepthAndWeapon(const int2 pix, const int2 renderSize, out float outDepth, out bool outIsWeapon)
{
    const int2 safePix = clamp(pix, int2(0, 0), renderSize - 1);
    const int2 cbPix = getCheckerboardPix(safePix);
    const float rawDepth = abs(framebufDepthWorld_Sampled.Load(int3(cbPix, 0)).r);
    outDepth = (isfinite(rawDepth) && rawDepth > 0.0) ? rawDepth : (globalUniform.rayLength * 2.0);
    const bool isSky = outDepth > globalUniform.rayLength;
    if (isSky)
    {
        uint occW = 0u;
        uint occH = 0u;
        occluderDepthTex.GetDimensions(occW, occH);
        if (occW == uint(renderSize.x) && occH == uint(renderSize.y))
        {
            const float occDist = occluderDepthTex.Load(int3(safePix, 0));
            if (occDist > 0.0 && occDist < globalUniform.rayLength)
            {
                outDepth = occDist;
            }
        }
    }
    const float4 surf = framebufSurfacePosition_Sampled.Load(int3(cbPix, 0));
    outIsWeapon = !isSky && ((asuint(surf.w) & INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON) != 0u);
    return !isSky;
}

float distReadFieldTileDepth(const int2 fieldPix, const int2 depthSize)
{
    const int2 basePix = fieldPix * 2;
    float maxNonWeapon = -1.0;
    float maxWeapon = -1.0;

    [unroll]
    for (int dy = 0; dy < 2; ++dy)
    {
        [unroll]
        for (int dx = 0; dx < 2; ++dx)
        {
            float d = 0.0;
            bool isWeapon = false;
            distReadDepthAndWeapon(basePix + int2(dx, dy), depthSize, d, isWeapon);
            if (isWeapon)
            {
                maxWeapon = max(maxWeapon, d);
            }
            else
            {
                maxNonWeapon = max(maxNonWeapon, d);
            }
        }
    }

    if (maxNonWeapon >= 0.0)
    {
        return maxNonWeapon;
    }
    return maxWeapon >= 0.0 ? maxWeapon : (globalUniform.rayLength * 2.0);
}

float4 distSampleFieldBilateral(const float4 taps[4],
                                const int2 fBase,
                                const float2 fFrac,
                                const int2 fieldSize,
                                const int2 depthSize,
                                const float centerDepth)
{
    float4 accum = (float4)0.0;
    float4 bilinearAccum = (float4)0.0;
    float wSum = 0.0;

    [unroll]
    for (int dy = 0; dy < 2; ++dy)
    {
        const float wy = (dy == 0) ? (1.0 - fFrac.y) : fFrac.y;
        [unroll]
        for (int dx = 0; dx < 2; ++dx)
        {
            const float wx = (dx == 0) ? (1.0 - fFrac.x) : fFrac.x;
            const float wb = wx * wy;
            const int2 fPix = clamp(fBase + int2(dx, dy), int2(0, 0), fieldSize - 1);
            const float4 tap = taps[dy * 2 + dx];
            bilinearAccum += tap * wb;

            const float tileDepth = distReadFieldTileDepth(fPix, depthSize);
            const float sigma = max(0.05, 0.08 * min(centerDepth, tileDepth));
            const float wd = exp(-abs(tileDepth - centerDepth) / sigma);
            const float w = wb * wd;
            accum += tap * w;
            wSum += w;
        }
    }

    if (wSum > 1e-4)
    {
        return accum / wSum;
    }
    return (distortionParams.counts.x == 0u) ? bilinearAccum : (float4)0.0;
}

bool distIsSampleFootprintBlocked(const float2 testUV, const int2 depthSize, const float centerDepth)
{
    const float2 coord = testUV * float2(depthSize) - 0.5;
    const int2 basePix = int2(floor(coord));
    const float2 f = frac(coord);
    const float threshold = max(0.08, 0.05 * centerDepth);

    [unroll]
    for (int dy = 0; dy < 2; ++dy)
    {
        const float wy = (dy == 0) ? (1.0 - f.y) : f.y;
        if (wy <= 1e-3)
        {
            continue;
        }
        [unroll]
        for (int dx = 0; dx < 2; ++dx)
        {
            const float wx = (dx == 0) ? (1.0 - f.x) : f.x;
            if (wx <= 1e-3)
            {
                continue;
            }
            float sampleDepth = 0.0;
            bool sampleIsWeapon = false;
            distReadDepthAndWeapon(basePix + int2(dx, dy), depthSize, sampleDepth, sampleIsWeapon);
            if (sampleIsWeapon || sampleDepth + threshold < centerDepth)
            {
                return true;
            }
        }
    }

    return false;
}

bool distIsScaleValid(const float2 uv,
                      const float2 offset,
                      const float spread,
                      const float scale,
                      const float2 margin,
                      const int2 depthSize,
                      const float centerDepth)
{
    const float2 uvMid = clamp(uv + offset * scale, margin, 1.0 - margin);
    if (distIsSampleFootprintBlocked(uvMid, depthSize, centerDepth))
    {
        return false;
    }

    if (spread > 1e-4)
    {
        const float2 uvHi = clamp(uv + offset * (scale * (1.0 + 0.72 * spread)), margin, 1.0 - margin);
        const float2 uvLo = clamp(uv + offset * (scale * (1.0 - 1.00 * spread)), margin, 1.0 - margin);
        if (distIsSampleFootprintBlocked(uvHi, depthSize, centerDepth) ||
            distIsSampleFootprintBlocked(uvLo, depthSize, centerDepth))
        {
            return false;
        }
    }

    return true;
}

[numthreads(16, 16, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    uint width = 0;
    uint height = 0;
    distortedHdrOut.GetDimensions(width, height);

    const int2 pix = int2(dispatchThreadID.xy);
    if ((uint)pix.x >= width || (uint)pix.y >= height)
    {
        return;
    }

    const int2 renderSize = int2(max((int)width, 1), max((int)height, 1));
    const float2 texelSize = 1.0 / float2(renderSize);
    const float2 uv = (float2(pix) + 0.5) * texelSize;

    uint fw = 0u;
    uint fh = 0u;
    distortionField.GetDimensions(fw, fh);
    const int2 fieldSize = int2(max((int)fw, 1), max((int)fh, 1));
    const float2 fieldCoord = uv * float2(fieldSize) - 0.5;
    const int2 fBase = int2(floor(fieldCoord));
    const float2 fFrac = frac(fieldCoord);

    float4 taps[4];
    bool allFinite = true;
    float4 maxAbsTap = (float4)0.0;
    [unroll]
    for (int dy = 0; dy < 2; ++dy)
    {
        [unroll]
        for (int dx = 0; dx < 2; ++dx)
        {
            const int2 fPix = clamp(fBase + int2(dx, dy), int2(0, 0), fieldSize - 1);
            const float4 tap = distortionField.Load(int3(fPix, 0));
            taps[dy * 2 + dx] = tap;
            allFinite = allFinite && all(isfinite(tap));
            maxAbsTap = max(maxAbsTap, float4(abs(tap.xy), max(tap.z, 0.0), max(tap.w, 0.0)));
        }
    }

    if (allFinite && dot(maxAbsTap.xy, maxAbsTap.xy) <= 1e-12 &&
        maxAbsTap.z <= 1e-4 && maxAbsTap.w <= 1e-4)
    {
        distortedHdrOut[pix] = float4(distSanitizeHdr(hdrSource.Load(int3(pix, 0)).rgb), 0.0);
        reactiveMaskOut[pix] = distReadBaseReactive(pix, renderSize);
        return;
    }

    const int2 depthSize = int2(
        max((int)distortionParams.screenInfo.x, max((int)globalUniform.renderWidth, renderSize.x)),
        max((int)distortionParams.screenInfo.y, max((int)globalUniform.renderHeight, renderSize.y)));

    float sceneDepth = 0.0;
    bool centerIsWeapon = false;
    distReadDepthAndWeapon(pix, depthSize, sceneDepth, centerIsWeapon);

    if (centerIsWeapon)
    {
        distortedHdrOut[pix] = float4(distSanitizeHdr(hdrSource.Load(int3(pix, 0)).rgb), 0.0);
        reactiveMaskOut[pix] = distReadBaseReactive(pix, renderSize);
        return;
    }

    const float2 margin = 0.5 * texelSize;
    const float4 field = distSampleFieldBilateral(taps, fBase, fFrac, fieldSize, depthSize, sceneDepth);
    float2 offset = all(isfinite(field.xy)) ? field.xy : (float2)0.0;
    float dispersion = (isfinite(field.z) && field.z > 0.0) ? field.z : 0.0;
    const float rimHighlight = (isfinite(field.w) && field.w > 0.0) ? clamp(field.w, 0.0, 4.0) : 0.0;

    if (dot(offset, offset) <= 1e-12 && dispersion <= 1e-4 && rimHighlight <= 1e-4)
    {
        distortedHdrOut[pix] = float4(distSanitizeHdr(hdrSource.Load(int3(pix, 0)).rgb), 0.0);
        reactiveMaskOut[pix] = distReadBaseReactive(pix, renderSize);
        return;
    }

    const float preSpread = (dispersion > 1e-4 && dot(offset, offset) > 1e-12)
        ? clamp(dispersion * 0.45, 0.0, 0.65)
        : 0.0;

    float bleedScale = 1.0;
    if (!distIsScaleValid(uv, offset, preSpread, 1.0, margin, depthSize, sceneDepth))
    {
        float lo = 0.0;
        float hi = 1.0;
        [unroll]
        for (int step = 0; step < 4; ++step)
        {
            const float mid = 0.5 * (lo + hi);
            if (distIsScaleValid(uv, offset, preSpread, mid, margin, depthSize, sceneDepth))
            {
                lo = mid;
            }
            else
            {
                hi = mid;
            }
        }
        bleedScale = lo;
    }

    offset *= bleedScale;
    dispersion *= bleedScale;

    float3 hdrColor;
    if (bleedScale <= 1e-4 || dot(offset, offset) <= 1e-12)
    {
        hdrColor = distSanitizeHdr(hdrSource.Load(int3(pix, 0)).rgb);
    }
    else if (dispersion <= 1e-4)
    {
        const float2 sampleUV = clamp(uv + offset, margin, 1.0 - margin);
        hdrColor = distSanitizeHdr(hdrSource.SampleLevel(linearSampler, sampleUV, 0.0).rgb);
    }
    else
    {
        static const float kCauchyOffsets[5] = { 0.72, 0.34, 0.0, -0.44, -1.00 };
        static const float3 kSpectralWeights[5] = {
            float3(0.6666667, 0.0,       0.0),
            float3(0.3333333, 0.25,      0.0),
            float3(0.0,       0.50,      0.0),
            float3(0.0,       0.25,      0.3333333),
            float3(0.0,       0.0,       0.6666667),
        };

        const float activeSpread = clamp(dispersion * 0.45, 0.0, 0.65);
        float3 rgbAccum = (float3)0.0;
        [unroll]
        for (int tIdx = 0; tIdx < 5; ++tIdx)
        {
            const float2 tapUV = clamp(uv + offset * (1.0 + activeSpread * kCauchyOffsets[tIdx]), margin, 1.0 - margin);
            const float3 tapColor = distSanitizeHdr(hdrSource.SampleLevel(linearSampler, tapUV, 0.0).rgb);
            rgbAccum += tapColor * kSpectralWeights[tIdx];
        }
        hdrColor = distSanitizeHdr(rgbAccum);
    }

    if (rimHighlight > 0.0)
    {
        hdrColor = distSanitizeHdr(hdrColor * (1.0 + float3(0.90, 0.96, 1.05) * (rimHighlight * 0.38)));
    }

    const float offsetPixels = length(offset * float2(renderSize));
    const float reactive = (distortionParams.counts.x == 0u)
        ? min(saturate(offsetPixels * 0.015 + dispersion * 0.08), 0.05)
        : saturate(offsetPixels * 0.4 + dispersion * 0.6 + rimHighlight * 0.5);

    distortedHdrOut[pix] = float4(hdrColor, 0.0);
    reactiveMaskOut[pix] = max(reactive, distReadBaseReactive(pix, renderSize));
}
