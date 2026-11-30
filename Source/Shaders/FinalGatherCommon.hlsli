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
// Shared grid mapping, YCoCg L1 spherical harmonics, and roughness cutoff helpers
// for the Wave 2 idTech 8-style Final Gather + separable denoiser + upscale pipeline.

#ifndef FINAL_GATHER_COMMON_HLSLI_
#define FINAL_GATHER_COMMON_HLSLI_

#define Q2_FG_SH_NORM_FACTOR (12.0 / 7.0)
#define Q2_FG_SH_C0 0.28209479
#define Q2_FG_SH_C1 0.48860251
#define Q2_FG_SPEC_ROUGHNESS_CUTOFF 0.65
#define Q2_FG_SPEC_FADE_LOW 0.55
#define Q2_FG_SPEC_FADE_HIGH 0.65

int q2FgGridStep(uint quality)
{
    return (quality != 0u) ? 4 : 2;
}

int2 q2FgGridDim(int width, int height, int step)
{
    return int2((width + step - 1) / step, (height + step - 1) / step);
}

// Deterministic per-frame jittered primary pixel inside each step x step block.
// Shared identically between trace, separable denoise, and full-res upscale so
// bilateral taps read the exact primary G-buffer texel that originated each sample.
int2 q2FgSampleCoord(int2 fgPix, int step, uint frameId, int width, int height)
{
    const uint phase = (frameId + uint(fgPix.x * 3 + fgPix.y * 5)) & ((step == 2) ? 3u : 15u);
    int2 offset;
    if (step == 2)
    {
        static const int2 kOffsets2[4] =
        {
            int2(0, 0),
            int2(1, 1),
            int2(1, 0),
            int2(0, 1)
        };
        offset = kOffsets2[phase];
    }
    else
    {
        static const int2 kOffsets4[16] =
        {
            int2(0, 0), int2(2, 2), int2(2, 0), int2(0, 2),
            int2(1, 1), int2(3, 3), int2(3, 1), int2(1, 3),
            int2(1, 0), int2(3, 2), int2(3, 0), int2(1, 2),
            int2(0, 1), int2(2, 3), int2(2, 1), int2(0, 3)
        };
        offset = kOffsets4[phase];
    }
    return clamp(fgPix * step + offset, int2(0, 0), int2(max(width - 1, 0), max(height - 1, 0)));
}

void q2FgEncodeYCoCgSH(const float3 radiance, const float3 dir, const float hitDistance,
                       out float4 outShY, out float4 outCoCgHit)
{
    const float3 clean = all(isfinite(radiance)) ? max(radiance, (float3)0.0) : (float3)0.0;
    const float y = 0.25 * clean.r + 0.5 * clean.g + 0.25 * clean.b;
    const float co = clean.r - clean.b;
    const float cg = clean.g - 0.5 * (clean.r + clean.b);

    const float4 basis = float4(
        Q2_FG_SH_C0,
        Q2_FG_SH_C1 * dir.y,
        Q2_FG_SH_C1 * dir.z,
        Q2_FG_SH_C1 * dir.x) * Q2_FG_SH_NORM_FACTOR;

    outShY = y * basis;
    outCoCgHit = float4(co, cg, clamp(hitDistance, 0.0, 64.0), 1.0);
}

float3 q2FgEvalYCoCgSH(const float4 shY, const float4 coCgHit, const float3 evalN)
{
    const float4 evalVec = float4(
        0.88622693,
        1.0233267 * evalN.y,
        1.0233267 * evalN.z,
        1.0233267 * evalN.x);

    const float evalY = max(0.0, dot(shY, evalVec));
    const float yDc = max(shY.x / (Q2_FG_SH_C0 * Q2_FG_SH_NORM_FACTOR), 1e-4);
    const float ratio = clamp(evalY / yDc, 0.0, 4.0);
    const float co = coCgHit.x * ratio;
    const float cg = coCgHit.y * ratio;

    const float3 rgb = float3(
        evalY + 0.5 * co - 0.5 * cg,
        evalY + 0.5 * cg,
        evalY - 0.5 * co - 0.5 * cg);
    return max(rgb, (float3)0.0);
}

float q2FgRoughSpecToDiffBlend(const float roughness)
{
    return smoothstep(Q2_FG_SPEC_FADE_LOW, Q2_FG_SPEC_FADE_HIGH, roughness);
}

#endif // FINAL_GATHER_COMMON_HLSLI_
