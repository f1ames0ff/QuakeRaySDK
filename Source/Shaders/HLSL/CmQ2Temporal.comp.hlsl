// Copyright (C) 2018 Christoph Schied
// Copyright (C) 2019, NVIDIA CORPORATION. All rights reserved.
// Copyright (c) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>
//
// This file is a port of shader/asvgf_temporal.comp from Quake 2 RTX (https://github.com/NVIDIA/Q2RTX),
// which is distributed under the terms of the GNU General Public License
// version 2.  It has been adapted to the renderer interface of this project.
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
// Ported from Q2RTX (GPL v2) shader/asvgf_temporal.comp. Adapted to the qray
// framework: gradients come from the Q2RTX-style gradient pipeline
// (CmQ2GradientReproject + CmQ2GradientImg + CmQ2GradientAtrous),
// depth derivative from DepthGrad, split surfaces via Throughput.a.
//


// HLSL counterpart of CmQ2Temporal.comp.
//
// Spellings that had to change:
//   * layout(local_size_x = GROUP_SIZE, local_size_y = GROUP_SIZE, local_size_z = 1) ->
//     [numthreads(GROUP_SIZE, GROUP_SIZE, 1)]
//   * gl_GlobalInvocationID -> SV_DispatchThreadID, gl_LocalInvocationID -> SV_GroupThreadID,
//     gl_LocalInvocationIndex -> SV_GroupIndex, gl_WorkGroupID -> SV_GroupID. The four are entry
//     point semantics in HLSL, so preload and get_shared_data receive the ones they used to read
//     globally as parameters (groupID and linearIdx, groupThreadID); the arithmetic that reads
//     them is unchanged, ivec2(gl_WorkGroupID) is spelled int2(groupID.xy) and ivec2(gl_
//     LocalInvocationID) is spelled int2(groupThreadID.xy)
//   * shared -> groupshared, barrier() -> GroupMemoryBarrierWithGroupSync()
//   * the two texture2D parameters of q2LoadSH become Texture2D<float4>: the golden's q2LoadSH is
//     this file's own helper (the header recommends it), and neither half of the LF pair needs a
//     format tag to be loaded
//   * texelFetch(t, p, 0) -> t.Load(int3(p, 0)), imageStore(img, p, v) -> img[p] = v
//   * mix(a, b, s) -> lerp(a, b, s) at every one of the eleven sites, the same definition under
//     the HLSL name, as in BRDF.hlsli
//   * fract(x) -> frac(x): the x - floor(x) intrinsic under its HLSL name, as in
//     CmLuminanceHistogram.comp
//   * vecN(scalar) -> (floatN)scalar and uvec2(scalar) -> (uint2)scalar, because a scalar does
//     not broadcast through a constructor in HLSL: vec2(0.5), vec2(0.0) and vec3(0.0) and
//     vec4(0.0) of the golden become (float2)0.5, (float2)0.0, (float3)0.0 and (float4)0.0,
//     ivec2(0) becomes (int2)0, ivec2(FILTER_RADIUS) becomes (int2)FILTER_RADIUS, and
//     uvec2(1) becomes (uint2)1. The vecN(...) calls that collect several components keep their
//     argument lists and only change the type name (vec4(spatial_moments_hf, 1, 1) becomes
//     float4(spatial_moments_hf, 1, 1), and the two int literals still convert to floats)
//   * packHalf2x16(v) and unpackHalf2x16(u) have no single intrinsic in HLSL: f32tof16 converts
//     one float at a time and f16tof32 reads one half at a time, so the two helpers below
//     assemble the pair with the shift and the mask of the golden's layout (the low half first,
//     the high half second). dxc lowers the scalar f32tof16 to PackHalf2x16 of (x, 0) and the
//     scalar f16tof32 to UnpackHalf2x16(u).x, so the pair of them is exactly the instruction the
//     GLSL builtin emits. Neither compiler folds those two instructions, so the site is proven
//     at operand level and not on a folded number. The surrounding vec2/int2 constructors keep
//     their component lists: the s_normal_lum pair is
//     uint2(packHalf2x16(normal.xy), packHalf2x16(float2(normal.z, getLuminance(color_hf)))) and
//     the three unpack sites are float3(unpackHalf2x16(...), unpackHalf2x16(...).x) and
//     unpackHalf2x16(...).y
//   * uint(...) / int(...) / float(...) constructors -> C style casts with the same truncation:
//     int(floor(...)), int(globalUniform.renderWidth), float(linear_idx), float(SHARED_SIZE)
//     and uint(linear_idx) are the ones of this file
//   * uvec4(q2PackRGBE(...)) -> (uint4)q2PackRGBE(...): the one argument constructor of the
//     golden is the broadcast that a scalar cast performs in HLSL. uvec2(...) and uint2(...)
//     constructors of several components keep their argument lists
//   * Q2_STORE_SH and the Q2_* macros are used as they are; the macro body lives in Q2Asvgf.hlsli
//
// What did not change: the four shared buffers with their sizes and types, the GROUP_SIZE /
// FILTER_RADIUS / SHARED_SIZE values, every operand order and every clamp, max, min, pow, abs,
// dot, floor, square and length of the golden, the reprojection of both checkerboard modes with
// its q2CheckerToFlat / q2FlatToChecker conversions and the two integer divisions width / 2 and
// width / 2, the 2x2 bilinear tap loop with its four weights and the off[] table, the history
// validation (relative depth difference, both dot products, the 0.25 of the secondary surfaces),
// the two accumulation branches and their 1e-6 guards, the spatial 3x3 moment window, the
// antilag alphas and the history lengths with their pow(..., 10) and 256.0 clamp, the three
// alpha blends, the two fallback branches, the six stores, the 1/3 resolution downsample with
// the bilateral 3x3 window, and the final Q2_STORE_SH of the LF channel.
//
// Known caveat of the pair, the same one the fleet recorded for EfCommon.hlsli's divisions:
// t = ((float)linear_idx + 0.5) / (float)SHARED_SIZE keeps OpFDiv in the golden blob, which
// GenerateShaders.py builds with plain glslc, while dxc optimizes by default and rewrites the
// division into OpFMul by 0.0588235296 (measured: plain glslc on the golden keeps
// OpFDiv %float_17, the port has OpFMul %float_0_0588235296; with -O on both sides, as the
// property checker runs them, the golden rewrites it too and the two agree). The constant is the
// correctly rounded fl(1/17), but x * fl(1/17) and x / 17 differ by one ulp for many inputs
// (e.g. 44.538719177246094 / 17 = 2.619924545288086 against * = 2.619924783706665), so the two
// blobs can disagree by one ulp on t, which is enough to move a shared memory preload tap to a
// neighbouring texel. The port keeps the golden's spelling; the deviation is bounded by that
// one tap and cannot be removed without writing a hand-made reciprocal into the port.

#define DESC_SET_FRAMEBUFFERS 0
#define DESC_SET_GLOBAL_UNIFORM 1
#include "ShaderCommonHLSLFunc.hlsli"
#include "Q2Asvgf.hlsli"

struct TemporalPush_BT
{
    uint fuseAdapter;
};
[[vk::push_constant]] ConstantBuffer<TemporalPush_BT> push;

#define Q2_TEMPORAL_FIREFLY_FACTOR 8.0
#define Q2_TEMPORAL_FIREFLY_MIN_LUM 1.0

#define GROUP_SIZE_X 24
#define GROUP_SIZE_Y 12
// spatially compute variance in a 3x3 (radius = 1) or a 5x5 (radius = 2) window
#define FILTER_RADIUS 1
#define PRELOAD_RADIUS 2
// size of the shared memory copies of color, depth, and normals
#define SHARED_SIZE_X (GROUP_SIZE_X + PRELOAD_RADIUS * 2)
#define SHARED_SIZE_Y (GROUP_SIZE_Y + PRELOAD_RADIUS * 2)
#define DIR_SHARED_SIZE_X (SHARED_SIZE_X + 2)
#define DIR_SHARED_SIZE_Y (SHARED_SIZE_Y + 2)
#define LOWRES_SIZE_X (GROUP_SIZE_X / Q2_GRAD_DWN)
#define LOWRES_SIZE_Y (GROUP_SIZE_Y / Q2_GRAD_DWN)

// Phase 1 tile arrays dead after Wave 1 LF downsampling begins (7168 B) alias
// Wave 1 LF scratch (s_lf_shy: 4608 B + s_lf_cocg: 2304 B = 6912 B).
// s_depth and s_spec_rough stay live through the LF downsample tail.
#define SHARED_TILE_COUNT (SHARED_SIZE_X * SHARED_SIZE_Y)
#define GROUP_PIXEL_COUNT (GROUP_SIZE_X * GROUP_SIZE_Y)
#define LDS_OFF_NORMAL_LUM 0u
#define LDS_OFF_GEO_NORMAL (SHARED_TILE_COUNT * 2u)
#define LDS_OFF_SPEC_LUM   (SHARED_TILE_COUNT * 3u)
#define LDS_POOL_UINTS     (SHARED_TILE_COUNT * 4u)
#define LDS_OFF_LF_SHY     0u
#define LDS_OFF_LF_COCG    (GROUP_PIXEL_COUNT * 4u)

groupshared uint  s_lds_pool[LDS_POOL_UINTS];
groupshared uint  s_unfilteredDir[DIR_SHARED_SIZE_Y][DIR_SHARED_SIZE_X];
groupshared float s_depth[SHARED_SIZE_Y][SHARED_SIZE_X];
groupshared float s_spec_rough[SHARED_SIZE_Y][SHARED_SIZE_X];
groupshared float s_depth_width[LOWRES_SIZE_Y][LOWRES_SIZE_X];
groupshared float s_hf_hist[GROUP_SIZE_Y][GROUP_SIZE_X];

void ldsStoreNormalLum(const int yy, const int xx, const uint2 val)
{
    const uint base = LDS_OFF_NORMAL_LUM + (uint(yy * SHARED_SIZE_X + xx) << 1u);
    s_lds_pool[base] = val.x;
    s_lds_pool[base + 1u] = val.y;
}

uint2 ldsLoadNormalLum(const int yy, const int xx)
{
    const uint base = LDS_OFF_NORMAL_LUM + (uint(yy * SHARED_SIZE_X + xx) << 1u);
    return uint2(s_lds_pool[base], s_lds_pool[base + 1u]);
}

void ldsStoreGeoNormal(const int yy, const int xx, const uint val)
{
    s_lds_pool[LDS_OFF_GEO_NORMAL + uint(yy * SHARED_SIZE_X + xx)] = val;
}

uint ldsLoadGeoNormal(const int yy, const int xx)
{
    return s_lds_pool[LDS_OFF_GEO_NORMAL + uint(yy * SHARED_SIZE_X + xx)];
}

void ldsStoreSpecLum(const int yy, const int xx, const float val)
{
    s_lds_pool[LDS_OFF_SPEC_LUM + uint(yy * SHARED_SIZE_X + xx)] = asuint(val);
}

float ldsLoadSpecLum(const int yy, const int xx)
{
    return asfloat(s_lds_pool[LDS_OFF_SPEC_LUM + uint(yy * SHARED_SIZE_X + xx)]);
}

void ldsStoreLfShY(const uint yy, const uint xx, const float4 val)
{
    const uint base = LDS_OFF_LF_SHY + ((yy * GROUP_SIZE_X + xx) << 2u);
    s_lds_pool[base + 0u] = asuint(val.x);
    s_lds_pool[base + 1u] = asuint(val.y);
    s_lds_pool[base + 2u] = asuint(val.z);
    s_lds_pool[base + 3u] = asuint(val.w);
}

float4 ldsLoadLfShY(const uint yy, const uint xx)
{
    const uint base = LDS_OFF_LF_SHY + ((yy * GROUP_SIZE_X + xx) << 2u);
    return float4(
        asfloat(s_lds_pool[base + 0u]),
        asfloat(s_lds_pool[base + 1u]),
        asfloat(s_lds_pool[base + 2u]),
        asfloat(s_lds_pool[base + 3u]));
}

void ldsStoreLfCoCg(const uint yy, const uint xx, const float2 val)
{
    const uint base = LDS_OFF_LF_COCG + ((yy * GROUP_SIZE_X + xx) << 1u);
    s_lds_pool[base + 0u] = asuint(val.x);
    s_lds_pool[base + 1u] = asuint(val.y);
}

float2 ldsLoadLfCoCg(const uint yy, const uint xx)
{
    const uint base = LDS_OFF_LF_COCG + ((yy * GROUP_SIZE_X + xx) << 1u);
    return float2(
        asfloat(s_lds_pool[base + 0u]),
        asfloat(s_lds_pool[base + 1u]));
}

// The pair packing of the golden, assembled from the two scalar conversions because HLSL has no
// intrinsic that packs two halves into one uint. The layout is the GLSL one: the first component
// in the low 16 bits, the second in the high 16 bits.
uint packHalf2x16(const float2 v)
{
    return f32tof16(v.x) | (f32tof16(v.y) << 16);
}

float2 unpackHalf2x16(const uint u)
{
    return float2(f16tof32(u & 0xFFFF), f16tof32(u >> 16));
}

Q2SH q2LoadSH(Texture2D<float4> img_shY, Texture2D<float4> img_CoCg, int2 p)
{
    Q2SH r;
    r.shY = img_shY.Load(int3(p, 0));
    r.CoCg = img_CoCg.Load(int3(p, 0)).xy;
    return r;
}

bool q2IsCurrGradientSample(const int2 p, const int width, const int height)
{
    if (globalUniform.fltEnable.x < 0.5 || globalUniform.fltEnable.y >= 0.5 || !q2InGradBounds(p, width, height))
    {
        return false;
    }

    const int2 pos_grad = p / Q2_GRAD_DWN;
    const uint u = framebufQ2GradSmplPos_Sampled.Load(int3(pos_grad, 0)).r;
    if ((u & (1u << 31)) == 0u)
    {
        return false;
    }

    const int2 stratum = int2(
        (u >> (Q2_STRATUM_OFFSET_SHIFT * 0)) & Q2_STRATUM_OFFSET_MASK,
        (u >> (Q2_STRATUM_OFFSET_SHIFT * 1)) & Q2_STRATUM_OFFSET_MASK);
    return all(pos_grad * Q2_GRAD_DWN + stratum == p);
}

float3 q2TemporalAntiFireflyFromLds(const int2 pix, const int2 centerLds, const int width, const int height)
{
    const float3 center = decodeE5B9G9R9(s_unfilteredDir[centerLds.y][centerLds.x]);
    const float centerLum = getLuminance(center);
    if (!isfinite(centerLum))
    {
        return (float3)0.0;
    }
    if (centerLum < Q2_TEMPORAL_FIREFLY_MIN_LUM)
    {
        return center;
    }

    const bool centerSplit = wasSplit(framebufThroughput_Sampled.Load(int3(pix, 0)).a);
    const int centerParity = (pix.x + pix.y) & 1;

    float max1 = 1.0f;
    float max2 = 1.0f;
    for (int yy = -1; yy <= 1; yy++)
    {
        for (int xx = -1; xx <= 1; xx++)
        {
            if (xx == 0 && yy == 0)
            {
                continue;
            }

            const int2 p = pix + int2(xx, yy);
            if (p.x < 0 || p.x >= width || p.y < 0 || p.y >= height)
            {
                continue;
            }
            if (centerSplit && (((p.x + p.y) & 1) != centerParity))
            {
                continue;
            }

            const float3 c = decodeE5B9G9R9(s_unfilteredDir[centerLds.y + yy][centerLds.x + xx]);
            const float lum = getLuminance(c);
            if (!isfinite(lum))
            {
                continue;
            }
            if (lum > max1)
            {
                max2 = max1;
                max1 = lum;
            }
            else if (lum > max2)
            {
                max2 = lum;
            }
        }
    }

    const float limit = max2 * Q2_TEMPORAL_FIREFLY_FACTOR;
    if (centerLum > limit)
    {
        return center * (limit / centerLum);
    }

    return center;
}

float3 q2TemporalLoadFusedSpec(const int2 p)
{
    const float3 raw = texelFetchUnfilteredSpecular(p);
    const float3 clean = isfinite(getLuminance(raw)) ? max(raw, (float3)0.0) : (float3)0.0;
    return q2UnpackRGBE(q2PackRGBE(clean * Q2_STORAGE_SCALE_SPEC));
}

// Preload the color data into shared memory
void
preload(const uint3 groupID, const uint linearIdx)
{
    const int2 groupBase = int2(groupID.xy) * int2(GROUP_SIZE_X, GROUP_SIZE_Y) - PRELOAD_RADIUS;
    const int width = (int)globalUniform.renderWidth;
    const int height = (int)globalUniform.renderHeight;
    const int2 maxCoord = int2(max(width - 1, 0), max(height - 1, 0));

    if (push.fuseAdapter != 0u)
    {
        const int2 dirBase = groupBase - int2(1, 1);
        for (uint di = linearIdx; di < DIR_SHARED_SIZE_X * DIR_SHARED_SIZE_Y; di += GROUP_SIZE_X * GROUP_SIZE_Y)
        {
            const int dx = (int)(di % DIR_SHARED_SIZE_X);
            const int dy = (int)(di / DIR_SHARED_SIZE_X);
            const int2 loadPix = clamp(dirBase + int2(dx, dy), int2(0, 0), maxCoord);
            s_unfilteredDir[dy][dx] = framebufUnfilteredDirect_Sampled.Load(int3(loadPix, 0)).r;
        }
        GroupMemoryBarrierWithGroupSync();
    }

    // The size of these shared memory buffers is larger than the group size because we
    // use them for some spatial filtering. So a single load per thread is not enough.
    for(uint linear_idx = linearIdx; linear_idx < SHARED_SIZE_X * SHARED_SIZE_Y; linear_idx += GROUP_SIZE_X * GROUP_SIZE_Y)
    {
        int xx = (int)(linear_idx % SHARED_SIZE_X);
        int yy = (int)(linear_idx / SHARED_SIZE_X);

        int2 ipos = clamp(groupBase + int2(xx, yy), int2(0, 0), maxCoord);
        float depth = framebufQ2ViewDepth_Sampled.Load(int3(ipos, 0)).r;
        float3 normal = texelFetchNormal(ipos);
        float3 color_hf = (push.fuseAdapter != 0u)
            ? q2UnpackRGBE(q2PackRGBE(
                  q2TemporalAntiFireflyFromLds(ipos, int2(xx + 1, yy + 1), width, height) * Q2_STORAGE_SCALE_HF))
            : q2UnpackRGBE(framebufQ2ColorHF_Sampled.Load(int3(ipos, 0)).r);
        const float2 mr = saturate(framebufMetallicRoughness_Sampled.Load(int3(ipos, 0)).xy);
        const float rough = mr.y;
        const bool matteZeroSpec = (globalUniform.finalGatherParams.x != 0u) && (mr.x <= 0.002 && rough >= 0.795);
        const float lumSpec = matteZeroSpec
            ? 0.0
            : getLuminance((push.fuseAdapter != 0u)
                  ? q2TemporalLoadFusedSpec(ipos)
                  : q2UnpackRGBE(framebufQ2ColorSpec_Sampled.Load(int3(ipos, 0)).r));
        const float4 surfPosLoad = framebufSurfacePosition_Sampled.Load(int3(ipos, 0));
        const uint encGeoNorm = texelFetchEncNormalGeometry(ipos);

        const bool isGrad = (ipos.x >= 0 && ipos.y >= 0 && ipos.x < width && ipos.y < height)
                          && q2IsCurrGradientSample(ipos, width, height);
        const bool isFp = (asuint(surfPosLoad.w) &
                           uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u;

        s_depth[yy][xx] = depth;
        ldsStoreNormalLum(yy, xx, uint2(packHalf2x16(normal.xy), packHalf2x16(float2(normal.z, min(getLuminance(color_hf), 65000.0)))));
        ldsStoreSpecLum(yy, xx, lumSpec);
        s_spec_rough[yy][xx] = rough + (isGrad ? 2.0 : 0.0) + (isFp ? 4.0 : 0.0);
        ldsStoreGeoNormal(yy, xx, encGeoNorm);
    }
}

// Load the color and normal data from shared memory
void
get_shared_data(const uint3 groupThreadID, int2 offset, out float depth, out float3 normal, out float lum_hf)
{
    int2 addr = int2(groupThreadID.xy) + (int2)PRELOAD_RADIUS + offset;

    uint2 normal_lum = ldsLoadNormalLum(addr.y, addr.x);
    depth = s_depth[addr.y][addr.x];

    normal = float3(unpackHalf2x16(normal_lum.x), unpackHalf2x16(normal_lum.y).x);
    lum_hf = unpackHalf2x16(normal_lum.y).y;
}

float3
get_shared_geo_normal(const uint3 groupThreadID, int2 offset)
{
    int2 addr = int2(groupThreadID.xy) + (int2)PRELOAD_RADIUS + offset;
    return decodeNormal(ldsLoadGeoNormal(addr.y, addr.x));
}

void
get_shared_spec_data(const uint3 groupThreadID, int2 offset, out float lum_spec, out float rough, out bool is_grad, out bool is_fp)
{
    int2 addr = int2(groupThreadID.xy) + (int2)PRELOAD_RADIUS + offset;
    lum_spec = ldsLoadSpecLum(addr.y, addr.x);
    const float packed_rough = s_spec_rough[addr.y][addr.x];
    is_fp = (packed_rough >= 3.5);
    const float rem = is_fp ? (packed_rough - 4.0) : packed_rough;
    is_grad = (rem >= 1.5);
    rough = is_grad ? (rem - 2.0) : rem;
}

bool
q2ProjectStaticMotion(const float3 worldPos, out float2 outMotion)
{
    const float4 viewCur  = mul(globalUniform.view, float4(worldPos, 1.0));
    const float4 viewPrev = mul(globalUniform.viewPrev, float4(worldPos, 1.0));
    const float4 clipCur  = mul(globalUniform.projection, viewCur);
    const float4 clipPrev = mul(globalUniform.projectionPrev, viewPrev);

    if (clipCur.w <= 1e-4 || clipPrev.w <= 1e-4)
    {
        outMotion = (float2)0.0;
        return false;
    }

    const float2 screenCur  = (clipCur.xy / clipCur.w) * 0.5 + 0.5;
    const float2 screenPrev = (clipPrev.xy / clipPrev.w) * 0.5 + 0.5;
    outMotion = screenPrev - screenCur;
    return true;
}

[numthreads(GROUP_SIZE_X, GROUP_SIZE_Y, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID, uint3 groupThreadID : SV_GroupThreadID,
          uint groupIndex : SV_GroupIndex, uint3 groupID : SV_GroupID)
{
    preload(groupID, groupIndex);
    GroupMemoryBarrierWithGroupSync();

    const int width = (int)globalUniform.renderWidth;
    const int height = (int)globalUniform.renderHeight;
    if (width <= 0 || height <= 0)
        return;
    const int2 rawIpos = int2(dispatchThreadID.xy);
    const bool inBounds = rawIpos.x < width && rawIpos.y < height;
    const int2 ipos = clamp(rawIpos, int2(0, 0), int2(width - 1, height - 1));
    const float inv_width = 1.0 / globalUniform.renderWidth;
    const float inv_height = 1.0 / globalUniform.renderHeight;

    float gradDepth = 0.0;
    Q2SH out_color_lf = q2InitSH();
    float3 out_color_hf = (float3)0.0;
    float4 out_color_histlen_spec = (float4)0.0;
    float4 out_moments_histlen_hf = (float4)0.0;
    float out_hf_var = 0.0;

    {
        float4 motion = framebufMotion_Sampled.Load(int3(ipos, 0));
        gradDepth = framebufDepthGrad_Sampled.Load(int3(ipos, 0)).r;

        // Find out if this pixel belongs to a parity-split surface (water/glass)
        const float wasSplit = framebufThroughput_Sampled.Load(int3(ipos, 0)).a;
        const bool is_checkerboarded_surface = wasSplit > 0.5;
        const int center_parity = (ipos.x + ipos.y) & 1;

        const float2 jitter_delta = float2(
            globalUniform.jitterX - globalUniform.jitterPrevX,
            globalUniform.jitterY - globalUniform.jitterPrevY);

        // Linear screen-space reprojection for both opaque and split surfaces
        const float2 pos_prev = (float2(ipos) + (float2)0.5 + jitter_delta) + motion.xy * float2(width, height);

        float motion_length = length(motion.xy * float2(width, height));

        // Load the parameters of the target pixel
        float depth_curr;
        float3 normal_curr;
        float lum_curr_hf;
        get_shared_data(groupThreadID, (int2)0, depth_curr, normal_curr, lum_curr_hf);

        float2 metal_rough = framebufMetallicRoughness_Sampled.Load(int3(ipos, 0)).xy;
        float3 geo_normal_curr = texelFetchNormalGeometry(ipos);

        const float bump_tilt = 1.0 - saturate(dot(normal_curr, geo_normal_curr));
        const bool has_jitter = any(abs(float2(globalUniform.jitterX, globalUniform.jitterY)) > 1e-4);
        const float base_shininess = clamp(2.0 / max(square(square(metal_rough.y)), 1e-4) - 2.0, 2.0, 24.0);
        const float reproj_shininess = lerp(
            base_shininess, min(base_shininess, 4.0),
            max(smoothstep(0.002, 0.03, bump_tilt), has_jitter ? 0.5 : 0.0));

        // Try to get the history sample for all channels, including HF and SPEC moments
        bool temporal_sample_valid_diff = false;
        bool temporal_sample_valid_spec = false;
        Q2SH temporal_color_lf = q2InitSH();
        float3 temporal_color_hf = (float3)0.0;
        float4 temporal_color_histlen_spec = (float4)0.0;
        float4 temporal_moments_histlen_hf = (float4)0.0;
        float2 temporal_moments_spec = (float2)0.0;

        // Virtual-point parallax reprojection for SPEC: reflect hit distance into virtual
        // reflected world point, blending back to surface motion for rough, curved, or
        // dynamically moving reflectors (disabled on sky and secondary refl/refr surfaces).
        const bool validAnySurface = (abs(depth_curr) > 1e-4) && (abs(depth_curr) <= globalUniform.rayLength) && (dot(geo_normal_curr, geo_normal_curr) > 0.5);
        const bool validPrimarySurface = validAnySurface && (depth_curr > 1e-4);
        const float4 surfPosEnc = framebufSurfacePosition_Sampled.Load(int3(ipos, 0));
        const float3 surfPos = surfPosEnc.xyz;
        const uint instCustomIndexCurr = asuint(surfPosEnc.w);
        const bool isDynamicSurf = validAnySurface && ((instCustomIndexCurr & uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC)) != 0u);
        const bool isMovableSurf = validAnySurface && ((instCustomIndexCurr & SURFACE_FLAG_MOVABLE) != 0u);
        const bool isViewerSurf = validAnySurface && ((instCustomIndexCurr & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON_VIEWER)) != 0u);
        const bool isMovingSurf = isDynamicSurf || isMovableSurf;
        const bool isDynamicPrimary = validPrimarySurface && isDynamicSurf;
        const bool isMovablePrimary = validPrimarySurface && isMovableSurf;
        const bool isMovingPrimary = isDynamicPrimary || isMovablePrimary;
        const bool isFirstPersonPrimary = validPrimarySurface && ((instCustomIndexCurr & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u);
        const float4 viewDirAndDist = framebufViewDirection_Sampled.Load(int3(ipos, 0));

        const float roughBlend = smoothstep(0.06, 0.38, metal_rough.y);
        float curvatureBlend = 1.0;
        if (validPrimarySurface && roughBlend < 0.999)
        {
            float normalVar = 0.0;
            const int2 cardOffsets[4] = { int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1) };
            [unroll]
            for (int ci = 0; ci < 4; ci++)
            {
                const int2 cp = ipos + cardOffsets[ci];
                if (cp.x < 0 || cp.x >= width || cp.y < 0 || cp.y >= height)
                {
                    continue;
                }
                float dCard;
                float3 nCard;
                float lumCard;
                get_shared_data(groupThreadID, cardOffsets[ci], dCard, nCard, lumCard);
                if (abs(dCard) <= globalUniform.rayLength && (depth_curr * dCard) > 0.0
                    && abs(depth_curr - dCard) / max(abs(depth_curr), 1e-3) < 0.05)
                {
                    normalVar = max(normalVar, 1.0 - dot(normal_curr, nCard));
                }
            }
            const float curvMetric = normalVar * square(max(globalUniform.renderHeight / 1080.0, 0.25));
            curvatureBlend = smoothstep(0.0008, 0.015, curvMetric);
        }

        float dynamicObjBlend = 1.0;
        if (validPrimarySurface && roughBlend < 0.999 && curvatureBlend < 0.999)
        {
            float2 staticSurfMotion;
            if (q2ProjectStaticMotion(surfPos, staticSurfMotion))
            {
                const float objMotionPx = length((motion.xy - staticSurfMotion) * float2(width, height));
                dynamicObjBlend = saturate((objMotionPx - 0.5) / 2.0);
            }
        }

        const float surface_blend_pre = max(roughBlend, max(curvatureBlend, dynamicObjBlend));
        float surface_blend = 1.0;
        float spec_virtual_weight = 0.0;
        float2 motion_spec_xy = motion.xy;
        if (validPrimarySurface && surface_blend_pre < 0.999)
        {
            float hitDist = (viewDirAndDist.w >= 0.0) ? min(viewDirAndDist.w, Q2_MAX_VIEW_DIR_HIT_DIST) : -1.0;
            float3 viewDirCurr = safeNormalize(viewDirAndDist.xyz);
            if (hitDist < 0.0)
            {
                float minValidDist = Q2_MAX_VIEW_DIR_HIT_DIST + 1.0;
                [unroll]
                for (int dy = -1; dy <= 1; dy += 2)
                {
                    const int ny = ipos.y + dy;
                    if (ny >= 0 && ny < height)
                    {
                        const int2 np = int2(ipos.x, ny);
                        const float nDepth = framebufQ2ViewDepth_Sampled.Load(int3(np, 0)).r;
                        if (abs(nDepth) <= globalUniform.rayLength && (depth_curr * nDepth) > 0.0
                            && abs(depth_curr - nDepth) / max(abs(depth_curr), 1e-3) < 0.05
                            && dot(normal_curr, texelFetchNormal(np)) > 0.95)
                        {
                            const float4 nView = framebufViewDirection_Sampled.Load(int3(np, 0));
                            if (nView.w >= 0.0)
                            {
                                minValidDist = min(minValidDist, min(nView.w, Q2_MAX_VIEW_DIR_HIT_DIST));
                                if (dot(viewDirAndDist.xyz, viewDirAndDist.xyz) < 1e-6)
                                {
                                    viewDirCurr = safeNormalize(nView.xyz);
                                }
                            }
                        }
                    }
                }
                hitDist = (minValidDist <= Q2_MAX_VIEW_DIR_HIT_DIST) ? minValidDist : -1.0;
            }

            if (metal_rough.y > 0.06)
            {
                float sumHD = (hitDist >= 0.0) ? hitDist : 0.0;
                float sumHDW = (hitDist >= 0.0) ? 1.0 : 0.0;
                [unroll]
                for (int yyH = -1; yyH <= 1; yyH++)
                {
                    [unroll]
                    for (int xxH = -1; xxH <= 1; xxH++)
                    {
                        if (xxH == 0 && yyH == 0)
                            continue;
                        const int2 hp = ipos + int2(xxH, yyH);
                        if (hp.x < 0 || hp.x >= width || hp.y < 0 || hp.y >= height)
                            continue;
                        const float d_n = framebufQ2ViewDepth_Sampled.Load(int3(hp, 0)).r;
                        if (abs(d_n) > globalUniform.rayLength || (depth_curr * d_n) <= 0.0
                            || abs(depth_curr - d_n) / max(abs(depth_curr), 1e-3) >= 0.05)
                            continue;
                        if (dot(geo_normal_curr, get_shared_geo_normal(groupThreadID, int2(xxH, yyH))) <= 0.90)
                            continue;
                        const float rough_n = framebufMetallicRoughness_Sampled.Load(int3(hp, 0)).y;
                        if (abs(rough_n - metal_rough.y) > 0.15)
                            continue;
                        const float4 nViewH = framebufViewDirection_Sampled.Load(int3(hp, 0));
                        if (nViewH.w >= 0.0)
                        {
                            sumHD += min(nViewH.w, Q2_MAX_VIEW_DIR_HIT_DIST);
                            sumHDW += 1.0;
                        }
                    }
                }
                if (sumHDW > 0.0)
                {
                    const float avgHD = sumHD / sumHDW;
                    const float hdBlend = smoothstep(0.06, 0.22, metal_rough.y);
                    hitDist = (hitDist >= 0.0) ? lerp(hitDist, avgHD, hdBlend) : avgHD;
                }
            }

            float2 virtualMotion;
            if (hitDist > 0.0
                && q2ProjectStaticMotion(surfPos + viewDirCurr * hitDist, virtualMotion))
            {
                surface_blend = surface_blend_pre;
                spec_virtual_weight = 1.0 - surface_blend;
                motion_spec_xy = lerp(virtualMotion, motion.xy, surface_blend);
            }
        }

        const float2 pos_prev_spec = (float2(ipos) + (float2)0.5 + jitter_delta) + motion_spec_xy * float2(width, height);

        const float motion_z = (depth_curr < 0.0) ? -motion.z : motion.z;
        const float3 expectedPosPrev =
            (isMovingPrimary && !is_checkerboarded_surface && depth_curr > 1e-4 && (depth_curr + motion_z) > 1e-4)
                ? getPrevWorldPosFromMotion(getPixelUVWithJitter(ipos) + motion.xy, depth_curr + motion_z)
                : surfPos;
        const float3 surf_view_dir = safeNormalize(viewDirAndDist.xyz);
        const float ndotv_geo = validPrimarySurface ? abs(dot(geo_normal_curr, surf_view_dir)) : 1.0;
        const float grazing_factor = validPrimarySurface ? smoothstep(0.45, 0.10, ndotv_geo) : 0.0;
        // Cap grazing depth tolerance strictly below 0.50 so genuine coplanar depth discontinuities (e.g. 2.4x step) stay rejected.
        const float grazing_depth_tol = lerp(0.10, 0.35, grazing_factor);
        const bool specDiscarded = (globalUniform.finalGatherParams.x != 0u)
            && (metal_rough.x <= 0.002 && metal_rough.y >= 0.795);

        if (globalUniform.restirParams.z == 0u && abs(depth_curr) <= globalUniform.rayLength)
        {
            float temporal_sum_w_diff = 0.0;
            float temporal_sum_w_spec = 0.0;

            float2 pos_ld = floor(pos_prev - (float2)0.5);
            float2 subpix = frac(pos_prev - (float2)0.5 - pos_ld);

            // Bilinear/bilateral filter (opaque: plain linear 2x2; split water/glass: 3x3 same-parity search)
            const bool fusedSpecReproj = (spec_virtual_weight <= 0.0);
            const int2 off[4] = { { 0, 0 }, { 1, 0 }, { 0, 1 }, { 1, 1 } };
            float w[4] = {
                (1.0 - subpix.x) * (1.0 - subpix.y),
                (subpix.x      ) * (1.0 - subpix.y),
                (1.0 - subpix.x) * (subpix.y      ),
                (subpix.x      ) * (subpix.y      )
            };
            const int2 base_prev = is_checkerboarded_surface ? (int2(floor(pos_prev)) - int2(1, 1)) : int2(pos_ld);
            const int tap_side = is_checkerboarded_surface ? 3 : 2;
            const int tap_count = tap_side * tap_side;
            for (int i = 0; i < tap_count; i++)
            {
                const int2 p = base_prev + int2(i % tap_side, i / tap_side);

                if (p.x < 0 || p.x >= width || p.y >= height || p.y < 0)
                    continue;
                if (is_checkerboarded_surface && (((p.x + p.y) & 1) != center_parity))
                    continue;

                float tap_w;
                if (is_checkerboarded_surface)
                {
                    const float2 d = (float2(p) + (float2)0.5) - pos_prev;
                    tap_w = max(0.0, 1.0 - 0.5 * abs(d.x)) * max(0.0, 1.0 - 0.5 * abs(d.y));
                }
                else
                {
                    tap_w = w[i];
                }
                if (tap_w <= 1e-4)
                    continue;

                // Issue the 3 validation G-buffer loads in a single flat VMEM clause.
                const float depth_prev = framebufQ2ViewDepth_Prev_Sampled.Load(int3(p, 0)).r;
                const float4 surf_pos_prev_enc = framebufSurfacePosition_Prev_Sampled.Load(int3(p, 0));
                const float3 geo_normal_prev = texelFetchNormalGeometry_Prev(p);

                const uint prev_flags = asuint(surf_pos_prev_enc.w);
                const bool is_first_person_prev = (prev_flags & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u;
                const bool is_viewer_prev = (prev_flags & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON_VIEWER)) != 0u;
                const bool is_dynamic_prev = (prev_flags & uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC)) != 0u;
                const bool is_movable_prev = (prev_flags & SURFACE_FLAG_MOVABLE) != 0u;
                const bool prevValid =
                    (abs(depth_prev) <= globalUniform.rayLength) &&
                    ((depth_curr * depth_prev) > 0.0) &&
                    (!validAnySurface || (is_dynamic_prev == isDynamicSurf &&
                                          is_movable_prev == isMovableSurf &&
                                          is_viewer_prev == isViewerSurf)) &&
                    (!validPrimarySurface || (is_first_person_prev == isFirstPersonPrimary));
                if (!prevValid)
                    continue;

                // Q2ViewDepth is negative for reflection/refraction surfaces, and the
                // stored motion depth delta (motion.z) is in the positive primary
                // space - flip its sign so the motion-compensated match stays exact.
                float dist_depth = abs(depth_curr - depth_prev + motion_z) / max(abs(depth_curr), 1e-4);
                if (depth_curr < 0.0 && !isMovingSurf)
                {
                    // Reduce the filter sensitivity to depth for secondary static surfaces,
                    // because reflection/refraction motion vectors on curved/checkerboard surfaces can have small parallax error.
                    dist_depth *= 0.25;
                }

                const float3 surf_pos_prev = surf_pos_prev_enc.xyz;
                const float dot_geo_normals = dot(geo_normal_curr, geo_normal_prev);

                const float diff_plane_dist = validPrimarySurface
                    ? (abs(dot(expectedPosPrev - surf_pos_prev, geo_normal_curr)) / max(abs(depth_curr), 0.25))
                    : 1.0;
                const bool plane_ok = !validPrimarySurface || diff_plane_dist < (isMovingPrimary ? 0.08 : 0.035);
                const bool depth_ok_diff = plane_ok && ((dist_depth < 0.1) ||
                    (validPrimarySurface && grazing_factor > 0.0 && dist_depth < grazing_depth_tol));
                const bool acceptDiff = depth_ok_diff && (dot_geo_normals > (isMovingSurf ? 0.55 : 0.80));

                bool acceptSpec = false;
                float rough_prev_fused = 0.0;
                if (fusedSpecReproj && !specDiscarded && dot_geo_normals > 0.75)
                {
                    float surfDepthDist = abs(depth_curr - depth_prev + motion_z) / max(abs(depth_curr), 1e-3);
                    if (depth_curr < 0.0 && !isMovingSurf)
                    {
                        surfDepthDist *= 0.25;
                    }
                    const float spec_grazing_dist = abs(dot(surf_pos_prev - expectedPosPrev, geo_normal_curr)) / max(abs(depth_curr), 0.25);
                    const bool spec_grazing_ok = (validPrimarySurface && grazing_factor > 0.0 && spec_grazing_dist < 0.025);
                    const float spec_depth_limit = max(0.08, spec_grazing_ok ? grazing_depth_tol : 0.0);
                    if ((surfDepthDist < 0.08 || (spec_grazing_ok && surfDepthDist < grazing_depth_tol))
                        && surfDepthDist < spec_depth_limit)
                    {
                        rough_prev_fused = framebufMetallicRoughness_Prev_Sampled.Load(int3(p, 0)).y;
                        acceptSpec = (abs(rough_prev_fused - metal_rough.y) <= 0.25);
                    }
                }

                if (acceptDiff || acceptSpec)
                {
                    float3 normal_prev = texelFetchNormal_Prev(p);
                    float dot_normals = dot(normal_curr, normal_prev);

                    if (acceptDiff)
                    {
                        float w_diff = tap_w * max(dot_normals, 0);

                        if (globalUniform.finalGatherParams.x == 0u)
                        {
                            Q2SH hist_color_lf = q2LoadSH(framebufQ2HistColorLF_SH_Prev_Sampled, framebufQ2HistColorLF_COCG_Prev_Sampled, p);
                            q2AccumulateSH(temporal_color_lf, hist_color_lf, w_diff);
                        }

                        temporal_color_hf           += q2UnpackRGBE(framebufQ2HistColorHF_Prev_Sampled.Load(int3(p, 0)).r) * w_diff;
                        const float4 prevMomHf = framebufQ2HistMomentsHF_Prev_Sampled.Load(int3(p, 0));
                        temporal_moments_histlen_hf += float4(
                            prevMomHf.x,
                            prevMomHf.x * prevMomHf.x + prevMomHf.y * prevMomHf.y,
                            prevMomHf.z,
                            prevMomHf.w) * w_diff;
                        temporal_sum_w_diff         += w_diff;
                    }

                    if (acceptSpec)
                    {
                        const float w_rough = exp(-abs(rough_prev_fused - metal_rough.y) * 10.0);
                        const float w_n_reproj = max(
                            q2SafePow(max(dot_normals, 0.0), reproj_shininess),
                            0.15 * max(dot_geo_normals, 0.0));
                        const float w_spec = tap_w * w_n_reproj * w_rough;

                        temporal_color_histlen_spec += framebufQ2FilteredSpec_Prev_Sampled.Load(int3(p, 0)) * w_spec;
                        temporal_moments_spec       += framebufQ2HistMomentsSpec_Prev_Sampled.Load(int3(p, 0)).xy * w_spec;
                        temporal_sum_w_spec         += w_spec;
                    }
                }
            }

            if (!fusedSpecReproj && !specDiscarded)
            {
                // Dedicated specular 2x2 bilinear history fetch at virtual-parallax reprojection coords
                const float2 pos_ld_spec = floor(pos_prev_spec - (float2)0.5);
                const float2 subpix_spec = frac(pos_prev_spec - (float2)0.5 - pos_ld_spec);
                const float w_s[4] = {
                    (1.0 - subpix_spec.x) * (1.0 - subpix_spec.y),
                    (subpix_spec.x      ) * (1.0 - subpix_spec.y),
                    (1.0 - subpix_spec.x) * (subpix_spec.y      ),
                    (subpix_spec.x      ) * (subpix_spec.y      )
                };
                for(int j = 0; j < 4; j++)
                {
                    const int2 p_s = int2(pos_ld_spec) + off[j];
                    if(p_s.x < 0 || p_s.x >= width || p_s.y >= height || p_s.y < 0)
                        continue;
                    if (is_checkerboarded_surface && (((p_s.x + p_s.y) & 1) != center_parity))
                        continue;

                    const float depth_prev_s = framebufQ2ViewDepth_Prev_Sampled.Load(int3(p_s, 0)).r;
                    if (abs(depth_prev_s) > globalUniform.rayLength || (depth_curr * depth_prev_s) <= 0.0)
                        continue;

                    const float4 surfPosPrevEnc = framebufSurfacePosition_Prev_Sampled.Load(int3(p_s, 0));
                    const uint prevFlagsS = asuint(surfPosPrevEnc.w);
                    const bool isFirstPersonPrevS = (prevFlagsS & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u;
                    const bool isViewerPrevS = (prevFlagsS & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON_VIEWER)) != 0u;
                    const bool isDynamicPrevS = (prevFlagsS & uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC)) != 0u;
                    const bool isMovablePrevS = (prevFlagsS & SURFACE_FLAG_MOVABLE) != 0u;
                    if ((validAnySurface && (isDynamicPrevS != isDynamicSurf ||
                                             isMovablePrevS != isMovableSurf ||
                                             isViewerPrevS != isViewerSurf)) ||
                        (validPrimarySurface && isFirstPersonPrevS != isFirstPersonPrimary))
                        continue;
                    const float3 surfPosPrev = surfPosPrevEnc.xyz;
                    const float3 geo_normal_prev_s = texelFetchNormalGeometry_Prev(p_s);
                    const float rough_prev = framebufMetallicRoughness_Prev_Sampled.Load(int3(p_s, 0)).y;

                    const float planeDist = abs(dot(surfPosPrev - expectedPosPrev, geo_normal_curr)) / max(abs(depth_curr), 1e-3);
                    float surfDepthDist = abs(depth_curr - depth_prev_s + motion_z) / max(abs(depth_curr), 1e-3);
                    if (depth_curr < 0.0 && !isMovingSurf)
                    {
                        surfDepthDist *= 0.25;
                    }
                    const float geomDist = lerp(planeDist, surfDepthDist, surface_blend);
                    const float parallaxUv = length(motion_spec_xy - motion.xy);
                    const float planeTol = lerp(0.015, 0.08, surface_blend);
                    const float spec_grazing_dist = abs(dot(surfPosPrev - expectedPosPrev, geo_normal_curr)) / max(abs(depth_curr), 0.25);
                    const bool spec_grazing_ok = (validPrimarySurface && grazing_factor > 0.0 && spec_grazing_dist < 0.025);
                    const float spec_depth_limit = max(0.08 + 4.0 * parallaxUv, spec_grazing_ok ? grazing_depth_tol : 0.0);

                    if(dot(geo_normal_curr, geo_normal_prev_s) > 0.75
                        && (geomDist < planeTol || (spec_grazing_ok && surfDepthDist < grazing_depth_tol))
                        && surfDepthDist < spec_depth_limit
                        && abs(rough_prev - metal_rough.y) <= 0.25)
                    {
                        const float3 normal_prev_s = texelFetchNormal_Prev(p_s);
                        const float w_rough = exp(-abs(rough_prev - metal_rough.y) * 10.0);
                        const float w_n_reproj = max(
                            q2SafePow(max(dot(normal_curr, normal_prev_s), 0.0), reproj_shininess),
                            0.15 * max(dot(geo_normal_curr, geo_normal_prev_s), 0.0));
                        const float w_spec = w_s[j] * w_n_reproj * w_rough;

                        temporal_color_histlen_spec += framebufQ2FilteredSpec_Prev_Sampled.Load(int3(p_s, 0)) * w_spec;
                        temporal_moments_spec       += framebufQ2HistMomentsSpec_Prev_Sampled.Load(int3(p_s, 0)).xy * w_spec;
                        temporal_sum_w_spec         += w_spec;
                    }
                }
            }

            if(temporal_sum_w_diff > 1e-6)
            {
                float inv_w_diff = 1.0 / temporal_sum_w_diff;
                temporal_color_lf.shY  *= inv_w_diff;
                temporal_color_lf.CoCg *= inv_w_diff;
                temporal_color_hf      *= inv_w_diff;
                temporal_moments_histlen_hf *= inv_w_diff;
                temporal_sample_valid_diff = true;
            }

            if(temporal_sum_w_spec > 1e-6)
            {
                float inv_w_spec = 1.0 / temporal_sum_w_spec;
                temporal_color_histlen_spec *= inv_w_spec;
                temporal_moments_spec       *= inv_w_spec;
                temporal_sample_valid_spec = true;
            }
        }

        s_hf_hist[groupThreadID.y][groupThreadID.x] =
            (inBounds && temporal_sample_valid_diff && temporal_moments_histlen_hf.b > 2.0)
                ? min(getLuminance(temporal_color_hf.rgb), 65000.0)
                : -1.0;
        GroupMemoryBarrierWithGroupSync();

        // Compute spatial moments of HF in a 3x3 window
        float lum_curr_spec;
        float rough_curr_shared;
        bool is_grad_curr = false;
        bool is_fp_curr_shared = false;
        get_shared_spec_data(groupThreadID, (int2)0, lum_curr_spec, rough_curr_shared, is_grad_curr, is_fp_curr_shared);
        float2 spatial_moments_hf = float2(lum_curr_hf, lum_curr_hf * lum_curr_hf);

        if (abs(depth_curr) <= globalUniform.rayLength)
        {
            float spatial_sum_w_hf = 1.0;
            for(int yy = -FILTER_RADIUS; yy <= FILTER_RADIUS; yy++)
            {
                for(int xx = -FILTER_RADIUS; xx <= FILTER_RADIUS; xx++)
                {
                    if(xx == 0 && yy == 0)
                        continue;

                    const int2 mp = ipos + int2(xx, yy);
                    if (mp.x < 0 || mp.x >= width || mp.y < 0 || mp.y >= height)
                        continue;
                    if (is_checkerboarded_surface && (((mp.x + mp.y) & 1) != center_parity))
                        continue;

                    float lum_p_sp = 0.0;
                    float rough_p_sp = 0.0;
                    bool is_grad_p = false;
                    bool is_fp_p = false;
                    get_shared_spec_data(groupThreadID, int2(xx, yy), lum_p_sp, rough_p_sp, is_grad_p, is_fp_p);
                    if (is_fp_p != is_fp_curr_shared)
                        continue;

                    float depth;
                    float3 normal;
                    float lum_p_hf;
                    get_shared_data(groupThreadID, int2(xx, yy), depth, normal, lum_p_hf);

                    if (abs(depth) > globalUniform.rayLength || (depth_curr * depth) <= 0.0)
                        continue;

                    float dist_z = abs(depth_curr - depth) * gradDepth;
                    const float spatial_depth_tol = lerp(2.0, 3.5, grazing_factor);
                    const bool geoOk = !validAnySurface ||
                        (dot(geo_normal_curr, get_shared_geo_normal(groupThreadID, int2(xx, yy))) > 0.85);
                    if(dist_z < spatial_depth_tol && geoOk)
                    {
                        const float nh1 = max(0.0, dot(normal, normal_curr));
                        const float nh2 = nh1 * nh1;
                        const float nh4 = nh2 * nh2;
                        const float nh8 = nh4 * nh4;
                        float w_hf = nh8 * nh8;

                        spatial_moments_hf += float2(lum_p_hf * w_hf, lum_p_hf * lum_p_hf * w_hf);
                        spatial_sum_w_hf  += w_hf;
                    }
                }
            }

            spatial_moments_hf /= spatial_sum_w_hf;
        }

        // Load the target pixel colors for all channels
        Q2SH color_curr_lf = q2InitSH();
        if (globalUniform.finalGatherParams.x == 0u)
        {
            color_curr_lf = q2LoadSH(framebufQ2ColorLF_SH_Sampled, framebufQ2ColorLF_COCG_Sampled, ipos);
        }
        float3 color_curr_hf = (push.fuseAdapter != 0u)
            ? q2UnpackRGBE(q2PackRGBE(
                  q2TemporalAntiFireflyFromLds(
                      ipos, int2(groupThreadID.xy) + int2(PRELOAD_RADIUS + 1, PRELOAD_RADIUS + 1), width, height) *
                  Q2_STORAGE_SCALE_HF))
            : q2UnpackRGBE(framebufQ2ColorHF_Sampled.Load(int3(ipos, 0)).r);
        float3 color_curr_spec = specDiscarded
            ? (float3)0.0
            : ((push.fuseAdapter != 0u)
                  ? q2TemporalLoadFusedSpec(ipos)
                  : q2UnpackRGBE(framebufQ2ColorSpec_Sampled.Load(int3(ipos, 0)).r));
        if (specDiscarded)
        {
            lum_curr_spec = 0.0;
        }

        // Unified post-gradient 3x3 same-surface neighborhood pass for SPEC:
        // rank-2 neighbor ceiling, gradient infill, RCRS firefly clamp, and NRD-ReBLUR spatial pre-filter.
        float2 spatial_moments_spec = float2(lum_curr_spec, lum_curr_spec * lum_curr_spec);
        if (!specDiscarded)
        {
            const float spatial_depth_tol_s = lerp(2.0, 3.5, grazing_factor);
            const float roughT = smoothstep(0.04, 0.35, metal_rough.y);
            const float prefilt_n_exp = lerp(16.0, 2.0, roughT);

            const bool afEnabled = (globalUniform.antiFireflyEnabled != 0u);
            const float minSeedMax2 = (afEnabled ? 1.5 : 2.5) * Q2_STORAGE_SCALE_SPEC;
            float surfMax1 = minSeedMax2;
            float surfMax2 = minSeedMax2;
            int surfCount = 0;

            for (int yyS = -FILTER_RADIUS; yyS <= FILTER_RADIUS && abs(depth_curr) <= globalUniform.rayLength; yyS++)
            {
                for (int xxS = -FILTER_RADIUS; xxS <= FILTER_RADIUS; xxS++)
                {
                    if (xxS == 0 && yyS == 0)
                        continue;
                    const int2 np = ipos + int2(xxS, yyS);
                    if (np.x < 0 || np.x >= width || np.y < 0 || np.y >= height)
                        continue;
                    if (is_checkerboarded_surface && (((np.x + np.y) & 1) != center_parity))
                        continue;

                    float d_n;
                    float3 n_n;
                    float lum_hf_n;
                    get_shared_data(groupThreadID, int2(xxS, yyS), d_n, n_n, lum_hf_n);
                    if (abs(d_n) > globalUniform.rayLength || (depth_curr * d_n) <= 0.0)
                        continue;
                    if (abs(depth_curr - d_n) * gradDepth >= spatial_depth_tol_s)
                        continue;

                    float lum_spec_n;
                    float rough_n;
                    bool is_grad_n = false;
                    bool is_fp_n = false;
                    get_shared_spec_data(groupThreadID, int2(xxS, yyS), lum_spec_n, rough_n, is_grad_n, is_fp_n);
                    if ((validPrimarySurface && (is_fp_n != isFirstPersonPrimary)) || is_grad_n || abs(rough_n - metal_rough.y) > 0.20)
                        continue;

                    if (validPrimarySurface && dot(geo_normal_curr, get_shared_geo_normal(groupThreadID, int2(xxS, yyS))) <= 0.85)
                        continue;

                    surfCount++;
                    if (lum_spec_n > surfMax1)
                    {
                        surfMax2 = surfMax1;
                        surfMax1 = lum_spec_n;
                    }
                    else if (lum_spec_n > surfMax2)
                    {
                        surfMax2 = lum_spec_n;
                    }
                }
            }

            const float floorLumS = (afEnabled ? lerp(3.0, 2.0, roughT) : 3.0) * Q2_STORAGE_SCALE_SPEC;
            const float rankFactor = afEnabled
                ? lerp(8.0, 4.0, roughT)
                : lerp(12.0, 6.0, roughT);
            const float nbClampMax = (surfCount >= 2)
                ? max(floorLumS * rankFactor * 0.5, surfMax2 * rankFactor)
                : 1e20;

            float3 prefilt_sum = (float3)0.0;
            float prefilt_w = 0.0;
            const float centerLumMom = (surfCount >= 2 && lum_curr_spec > nbClampMax && lum_curr_spec > floorLumS)
                ? nbClampMax
                : lum_curr_spec;
            float sp_m1 = is_grad_curr ? 0.0 : centerLumMom;
            float sp_m2 = is_grad_curr ? 0.0 : (centerLumMom * centerLumMom);
            float sp_w = is_grad_curr ? 0.0 : 1.0;

            const bool needSpecNbColors = is_grad_curr || (!specDiscarded && metal_rough.y > 0.045);
            for (int yyP = -FILTER_RADIUS; yyP <= FILTER_RADIUS && abs(depth_curr) <= globalUniform.rayLength; yyP++)
            {
                for (int xxP = -FILTER_RADIUS; xxP <= FILTER_RADIUS; xxP++)
                {
                    if (xxP == 0 && yyP == 0)
                        continue;
                    const int2 np = ipos + int2(xxP, yyP);
                    if (np.x < 0 || np.x >= width || np.y < 0 || np.y >= height)
                        continue;
                    if (is_checkerboarded_surface && (((np.x + np.y) & 1) != center_parity))
                        continue;

                    float d_n;
                    float3 n_n;
                    float lum_hf_n;
                    get_shared_data(groupThreadID, int2(xxP, yyP), d_n, n_n, lum_hf_n);
                    if (abs(d_n) > globalUniform.rayLength || (depth_curr * d_n) <= 0.0)
                        continue;
                    if (abs(depth_curr - d_n) * gradDepth >= spatial_depth_tol_s)
                        continue;

                    float lum_spec_n;
                    float rough_n;
                    bool is_grad_n = false;
                    bool is_fp_n = false;
                    get_shared_spec_data(groupThreadID, int2(xxP, yyP), lum_spec_n, rough_n, is_grad_n, is_fp_n);
                    if ((validPrimarySurface && (is_fp_n != isFirstPersonPrimary)) || is_grad_n || abs(rough_n - metal_rough.y) > 0.20)
                        continue;

                    if (validPrimarySurface && dot(geo_normal_curr, get_shared_geo_normal(groupThreadID, int2(xxP, yyP))) <= 0.85)
                        continue;

                    const float lumUse = (surfCount >= 2 && lum_spec_n > nbClampMax && lum_spec_n > floorLumS)
                        ? nbClampMax
                        : lum_spec_n;
                    const float w_s_mom = q2SafePow(max(0.0, dot(n_n, normal_curr)), prefilt_n_exp)
                                        * exp(-abs(rough_n - metal_rough.y) * 24.0);
                    sp_m1 += lumUse * w_s_mom;
                    sp_m2 += lumUse * lumUse * w_s_mom;
                    sp_w  += w_s_mom;

                    if (needSpecNbColors)
                    {
                        const float kern = (xxP == 0 || yyP == 0) ? 1.0 : 0.5;
                        const float w_c = kern * w_s_mom;
                        float3 c_n = (push.fuseAdapter != 0u)
                            ? q2TemporalLoadFusedSpec(np)
                            : q2UnpackRGBE(framebufQ2ColorSpec_Sampled.Load(int3(np, 0)).r);
                        if (lum_spec_n > lumUse && lum_spec_n > 1e-6)
                        {
                            c_n *= (lumUse / lum_spec_n);
                        }
                        prefilt_sum += c_n * w_c;
                        prefilt_w   += w_c;
                    }
                }
            }

            if (is_grad_curr && prefilt_w > 1e-5)
            {
                color_curr_spec = prefilt_sum / prefilt_w;
                lum_curr_spec = getLuminance(color_curr_spec);
            }

            const float spMean = (sp_w > 1e-6) ? (sp_m1 / sp_w) : lum_curr_spec;
            const float spVar = (sp_w > 1e-6) ? max(0.0, sp_m2 / sp_w - spMean * spMean) : 0.0;
            spatial_moments_spec = float2(spMean, max(sp_m2 / max(sp_w, 1e-6), spMean * spMean));

            if (surfCount >= 2)
            {
                float specCap = nbClampMax;
                if (afEnabled && roughT > 0.0)
                {
                    const float spStd = sqrt(spVar);
                    const float kStd = lerp(6.0, 3.5, roughT);
                    const float momLimit = max(floorLumS * rankFactor * 0.5, spMean + kStd * max(spStd, 0.25 * spMean + 0.5 * Q2_STORAGE_SCALE_SPEC));
                    specCap = min(nbClampMax, momLimit);
                }
                if (lum_curr_spec > specCap && lum_curr_spec > floorLumS)
                {
                    color_curr_spec *= (specCap / lum_curr_spec);
                    lum_curr_spec = specCap;
                }
            }

            if (metal_rough.y > 0.045 && prefilt_w > 1e-5)
            {
                const float3 prefilt_color = (color_curr_spec + prefilt_sum) / (1.0 + prefilt_w);
                const float sp_rel_var = spVar / max(spMean * spMean, 1e-4);
                const float hist_prev_spec = temporal_sample_valid_spec ? temporal_color_histlen_spec.a : 1.0;
                const float short_hist_t = saturate((8.0 - hist_prev_spec) / 7.0);
                const float noise_prefilt_t = smoothstep(0.06, 0.50, sp_rel_var);
                const float roughSteadyPrefilt = 0.55 * smoothstep(0.20, 0.50, metal_rough.y);
                const float prefilt_blend = smoothstep(0.045, 0.20, metal_rough.y)
                                          * lerp(0.30, 0.82, max(max(short_hist_t, noise_prefilt_t), roughSteadyPrefilt));
                color_curr_spec = lerp(color_curr_spec, prefilt_color, prefilt_blend);
                lum_curr_spec = getLuminance(color_curr_spec);
                spatial_moments_spec = lerp(
                    spatial_moments_spec,
                    float2(lum_curr_spec, lum_curr_spec * lum_curr_spec + 0.25 * spVar),
                    prefilt_blend * 0.5);
            }
        }


        const bool useVarianceAntilag = (globalUniform.fltEnable.y >= 0.5);
        float grad_lf = 0.0;
        float2 grad_hf_spec = (float2)0.0;
        if (!useVarianceAntilag)
        {
            const int2 grad_ipos = q2ClampGradPos(ipos, width, height);
            grad_lf = clamp(framebufQ2GradLFPong_Sampled.Load(int3(grad_ipos, 0)).x, 0.0, 1.0);
            grad_hf_spec = clamp(framebufQ2GradHFSpecPong_Sampled.Load(int3(grad_ipos, 0)).xy, (float2)0.0, (float2)1.0);
        }
        else
        {
            const float patch_depth_tol = lerp(2.5, 4.0, grazing_factor);
            float hf5_m1 = lum_curr_hf;
            float hf5_m2 = lum_curr_hf * lum_curr_hf;
            float hf5_w  = 1.0;
            float hf5_n  = 1.0;

            float sp5_m1 = is_grad_curr ? 0.0 : lum_curr_spec;
            float sp5_m2 = is_grad_curr ? 0.0 : (lum_curr_spec * lum_curr_spec);
            float sp5_w  = is_grad_curr ? 0.0 : 1.0;
            float sp5_n  = is_grad_curr ? 0.0 : 1.0;

            float obj_hf_max = lum_curr_hf;
            float obj_sp_max = is_grad_curr ? 0.0 : lum_curr_spec;
            float obj_n = 1.0;

            if (abs(depth_curr) <= globalUniform.rayLength &&
                (temporal_sample_valid_diff || temporal_sample_valid_spec))
            {
                for (int yyA = -PRELOAD_RADIUS; yyA <= PRELOAD_RADIUS; yyA++)
                {
                    for (int xxA = -PRELOAD_RADIUS; xxA <= PRELOAD_RADIUS; xxA++)
                    {
                        if (xxA == 0 && yyA == 0)
                            continue;
                        const int2 ap = ipos + int2(xxA, yyA);
                        if (ap.x < 0 || ap.x >= width || ap.y < 0 || ap.y >= height)
                            continue;
                        if (is_checkerboarded_surface && (((ap.x + ap.y) & 1) != center_parity))
                            continue;

                        float d_a;
                        float3 n_a;
                        float lum_hf_a;
                        get_shared_data(groupThreadID, int2(xxA, yyA), d_a, n_a, lum_hf_a);
                        if (abs(d_a) > globalUniform.rayLength || (depth_curr * d_a) <= 0.0)
                            continue;

                        float lum_sp_a;
                        float rough_a;
                        bool is_grad_a = false;
                        bool is_fp_a = false;
                        get_shared_spec_data(groupThreadID, int2(xxA, yyA), lum_sp_a, rough_a, is_grad_a, is_fp_a);
                        if (validPrimarySurface && (is_fp_a != isFirstPersonPrimary))
                            continue;

                        const float rel_depth_a = abs(depth_curr - d_a) / max(min(abs(depth_curr), abs(d_a)), 0.10);
                        if (rel_depth_a < 0.12)
                        {
                            obj_hf_max = max(obj_hf_max, lum_hf_a);
                            if (temporal_sample_valid_spec && !is_grad_a)
                            {
                                obj_sp_max = max(obj_sp_max, lum_sp_a);
                            }
                            obj_n += 1.0;
                        }

                        if (abs(depth_curr - d_a) * gradDepth >= patch_depth_tol)
                            continue;

                        const float nd_a = dot(n_a, normal_curr);
                        if (nd_a > 0.35)
                        {
                            const float w_a = saturate((nd_a - 0.35) / 0.65);
                            hf5_m1 += lum_hf_a * w_a;
                            hf5_m2 += lum_hf_a * lum_hf_a * w_a;
                            hf5_w  += w_a;
                            hf5_n  += (w_a > 0.25) ? 1.0 : 0.0;
                        }

                        if (temporal_sample_valid_spec && nd_a > 0.55 && !is_grad_a && abs(rough_a - metal_rough.y) <= 0.20)
                        {
                            const float w_sa = saturate((nd_a - 0.55) / 0.45);
                            sp5_m1 += lum_sp_a * w_sa;
                            sp5_m2 += lum_sp_a * lum_sp_a * w_sa;
                            sp5_w  += w_sa;
                            sp5_n  += (w_sa > 0.25) ? 1.0 : 0.0;
                        }
                    }
                }
            }

            const bool restirActive = (globalUniform.restirParams.x != 0u);

            if (temporal_sample_valid_diff && temporal_moments_histlen_hf.b > 2.0)
            {
                const float lum_hist_hf = getLuminance(temporal_color_hf.rgb);
                if (hf5_n >= 4.0)
                {
                    const float kHfFloor = 0.0003 * Q2_STORAGE_SCALE_HF;
                    const float mu_hf5 = hf5_m1 / max(hf5_w, 1e-6);
                    const float var_hf5 = max(0.0, hf5_m2 / max(hf5_w, 1e-6) - mu_hf5 * mu_hf5);
                    const float var_temp_hf = max(0.0, temporal_moments_histlen_hf.y -
                                                  temporal_moments_histlen_hf.x * temporal_moments_histlen_hf.x);
                    const float k_hf = lerp(3.25, 2.50, saturate(globalUniform.gradientMultDiffuse));

                    // Paired same-plane 24x12 LDS tile difference (32 strided taps, 0 extra global reads):
                    // cancels static shadow edges (H_q - C_q == 0), detects wide/dim flash decay cleanly
                    // even on dark ceilings, and distinguishes real drops from sparse 5x5 ReSTIR zero-holes.
                    float tile_sum_h = 0.0;
                    float tile_sum_c = 0.0;
                    float tile_sum_d = 0.0;
                    float tile_sum_d2 = 0.0;
                    float tile_n = 0.0;
                    if (abs(depth_curr) <= globalUniform.rayLength)
                    {
                        const int2 tileOrigin = int2(groupID.xy) * int2(GROUP_SIZE_X, GROUP_SIZE_Y);
                        const float depthDenT = max(abs(depth_curr), 0.10);
                        for (int ty = 1; ty < GROUP_SIZE_Y; ty += 3)
                        {
                            for (int tx = 1; tx < GROUP_SIZE_X; tx += 3)
                            {
                                const int2 tp = tileOrigin + int2(tx, ty);
                                if (tp.x >= width || tp.y >= height)
                                    continue;
                                if (is_checkerboarded_surface && (((tp.x + tp.y) & 1) != center_parity))
                                    continue;
                                const float h_t = s_hf_hist[ty][tx];
                                if (h_t < 0.0)
                                    continue;
                                const int2 addrT = int2(tx + PRELOAD_RADIUS, ty + PRELOAD_RADIUS);
                                const float d_t = s_depth[addrT.y][addrT.x];
                                if (abs(d_t) > globalUniform.rayLength || (depth_curr * d_t) <= 0.0)
                                    continue;
                                if (abs(depth_curr - d_t) / depthDenT >= 0.12)
                                    continue;
                                const bool fp_t = (s_spec_rough[addrT.y][addrT.x] >= 3.5);
                                if (validPrimarySurface && (fp_t != isFirstPersonPrimary))
                                    continue;
                                const float3 gn_t = decodeNormal(ldsLoadGeoNormal(addrT.y, addrT.x));
                                if (validAnySurface && dot(geo_normal_curr, gn_t) <= 0.85)
                                    continue;
                                const float c_t = unpackHalf2x16(ldsLoadNormalLum(addrT.y, addrT.x).y).y;
                                const float d_q = h_t - c_t;
                                tile_sum_h += h_t;
                                tile_sum_c += c_t;
                                tile_sum_d += d_q;
                                tile_sum_d2 += d_q * d_q;
                                tile_n += 1.0;
                            }
                        }
                    }

                    float grad_tile = 0.0;
                    bool tile_valid = (tile_n >= 6.0);
                    bool tile_has_light = (mu_hf5 > kHfFloor);
                    bool tile_confirms_drop = false;
                    if (tile_valid)
                    {
                        const float mu_h_t = tile_sum_h / tile_n;
                        const float mu_c_t = tile_sum_c / tile_n;
                        const float mu_d_t = tile_sum_d / tile_n;
                        const float var_d_t = max(0.0, tile_sum_d2 / tile_n - mu_d_t * mu_d_t);
                        const float max_t = max(mu_h_t, mu_c_t);
                        tile_has_light = (mu_c_t > kHfFloor);
                        const bool tile_noisy = (var_d_t > 0.20 * max_t * max_t);
                        const float eff_tile_n = (restirActive && tile_noisy)
                            ? (tile_n / (1.0 + 0.10 * max(tile_n - 1.0, 0.0)))
                            : tile_n;
                        // Guard against single-frame all-zero sparse tiles collapsing var_d_t to 0
                        const float zero_tile_var_floor =
                            (restirActive && !tile_has_light && var_temp_hf > 0.25 * temporal_moments_histlen_hf.x * temporal_moments_histlen_hf.x)
                                ? (0.35 * mu_h_t * mu_h_t)
                                : 0.0;
                        const float se_tile = sqrt(max(var_d_t, zero_tile_var_floor)) / sqrt(eff_tile_n);
                        const float tol_tile = max(k_hf * se_tile, 0.12 * max_t) + kHfFloor;
                        const float excess_tile = max(0.0, abs(mu_d_t) - tol_tile);
                        const float raw_grad_tile = saturate(excess_tile / max(0.55 * max_t, 1e-4));
                        const float pix_d = lum_hist_hf - mu_hf5;
                        const bool same_dir = (mu_d_t * pix_d) > 0.0;
                        if (same_dir)
                        {
                            grad_tile = raw_grad_tile;
                        }
                        tile_confirms_drop = (mu_d_t > tol_tile * 0.5);
                    }

                    const bool is_clear_drop_hf = (lum_hist_hf > mu_hf5 * 1.35 + kHfFloor);
                    const float var_eff_hf = is_clear_drop_hf
                        ? max(var_hf5, min(var_temp_hf * 0.25, max(var_hf5, mu_hf5 * mu_hf5 * 0.25 + 1e-6 * square(Q2_STORAGE_SCALE_HF))))
                        : max(var_temp_hf, var_hf5);
                    const bool spatial_noisy_hf = (var_hf5 > 0.20 * mu_hf5 * mu_hf5);
                    const float eff_hf5_n = (restirActive && spatial_noisy_hf)
                        ? (hf5_n / (1.0 + 0.18 * max(hf5_n - 1.0, 0.0)))
                        : hf5_n;
                    const float se_hf5 = sqrt(var_eff_hf) / sqrt(eff_hf5_n);
                    const float max_lum_hf = max(lum_hist_hf, mu_hf5);
                    const float tol_hf = max(k_hf * se_hf5, 0.12 * max_lum_hf) + kHfFloor;
                    const float excess_hf = max(0.0, abs(lum_hist_hf - mu_hf5) - tol_hf);
                    float grad_5x5 = saturate(excess_hf / max(0.65 * max_lum_hf, 1e-4));

                    // Suppress false 5x5 downward triggers on sparse ReSTIR zero-holes when the
                    // same-plane tile still receives light and shows no real drop; preserve crisp
                    // clean non-noisy drops (e.g. sharp moving occluder edges).
                    const bool is_sparse_zero_hole =
                        restirActive && tile_valid && tile_has_light && !tile_confirms_drop &&
                        (mu_hf5 < lum_hist_hf) && (spatial_noisy_hf || mu_hf5 <= kHfFloor);
                    if (is_sparse_zero_hole)
                    {
                        grad_5x5 = 0.0;
                    }

                    grad_hf_spec.x = max(grad_5x5, grad_tile);
                }

                if ((hf5_n < 4.0 || (isDynamicSurf && hf5_n < 8.0)) &&
                    lum_hist_hf > max(lum_curr_hf, obj_hf_max) * 2.5 + 0.006 * Q2_STORAGE_SCALE_HF)
                {
                    const float thinDropHf = (obj_n >= 2.0)
                        ? smoothstep(0.20, 0.65, saturate((lum_hist_hf - obj_hf_max * 1.5 - 0.004 * Q2_STORAGE_SCALE_HF) /
                                                          max(lum_hist_hf, 0.02 * Q2_STORAGE_SCALE_HF)))
                        : 0.45;
                    grad_hf_spec.x = max(grad_hf_spec.x, thinDropHf);
                }
            }

            if (temporal_sample_valid_spec && temporal_color_histlen_spec.a > 2.0)
            {
                const float lum_hist_spec = getLuminance(temporal_color_histlen_spec.rgb);
                if (sp5_n >= 6.0)
                {
                    const float mu_sp5 = sp5_m1 / max(sp5_w, 1e-6);
                    const float var_sp5 = max(0.0, sp5_m2 / max(sp5_w, 1e-6) - mu_sp5 * mu_sp5);
                    const float var_temp_sp = max(0.0, temporal_moments_spec.y -
                                                  temporal_moments_spec.x * temporal_moments_spec.x);
                    const bool is_clear_drop_sp = (lum_hist_spec > mu_sp5 * 1.35 + 0.01 * Q2_STORAGE_SCALE_SPEC);
                    const float var_eff_sp = is_clear_drop_sp
                        ? max(var_sp5, min(var_temp_sp * 0.5, max(var_sp5 * 2.0, mu_sp5 * mu_sp5 * 0.5 + 2e-5 * square(Q2_STORAGE_SCALE_SPEC))))
                        : max(var_temp_sp, var_sp5);
                    const float eff_sp5_n = (restirActive && var_sp5 > 0.20 * mu_sp5 * mu_sp5)
                        ? (sp5_n / (1.0 + 0.18 * max(sp5_n - 1.0, 0.0)))
                        : sp5_n;
                    const float se_sp5 = sqrt(var_eff_sp) / sqrt(eff_sp5_n);
                    const float max_lum_sp = max(lum_hist_spec, mu_sp5);
                    const float midRoughSteady = smoothstep(0.18, 0.45, metal_rough.y) * (1.0 - smoothstep(0.58, 0.75, metal_rough.y));
                    const float k_sp = lerp(4.25, 3.25, saturate(globalUniform.gradientMultSpecular))
                                     + (is_clear_drop_sp ? 0.0 : 1.15 * midRoughSteady);
                    const float tol_spec = max(k_sp * se_sp5, 0.25 * max_lum_sp) + 0.01 * Q2_STORAGE_SCALE_SPEC;
                    const float excess_spec = max(0.0, abs(lum_hist_spec - mu_sp5) - tol_spec);
                    grad_hf_spec.y = saturate(excess_spec / max(0.75 * max_lum_sp, 1e-4));
                }

                if ((sp5_n < 6.0 || (isDynamicSurf && sp5_n < 8.0)) &&
                    lum_hist_spec > max(lum_curr_spec, obj_sp_max) * 2.5 + 0.012 * Q2_STORAGE_SCALE_SPEC)
                {
                    const float thinDropSp = (obj_n >= 2.0)
                        ? smoothstep(0.20, 0.65, saturate((lum_hist_spec - obj_sp_max * 1.5 - 0.008 * Q2_STORAGE_SCALE_SPEC) /
                                                          max(lum_hist_spec, 0.02 * Q2_STORAGE_SCALE_SPEC)))
                        : 0.45;
                    grad_hf_spec.y = max(grad_hf_spec.y, thinDropSp);
                }
            }

            if (globalUniform.finalGatherParams.x == 0u)
            {
                const float lum_curr_lf = max(0.0, color_curr_lf.shY.w);
                const float lum_hist_lf = max(0.0, temporal_color_lf.shY.w);
                const float max_lf = max(max(lum_hist_lf, lum_curr_lf), 1e-4);
                grad_lf = saturate(max(0.0, abs(lum_hist_lf - lum_curr_lf) - 0.20 * max_lf) / max_lf);
            }
        }

        if(temporal_sample_valid_diff)
        {
            const float antilag_lf_mult = (globalUniform.gradientMultIndirect > 1e-4)
                ? (globalUniform.gradientMultIndirect * (2.0 * Q2_FLT_ANTILAG_LF))
                : Q2_FLT_ANTILAG_LF;
            const float antilag_hf_mult = (globalUniform.gradientMultDiffuse > 1e-4)
                ? (globalUniform.gradientMultDiffuse * (2.0 * Q2_FLT_ANTILAG_HF))
                : Q2_FLT_ANTILAG_HF;
            float antilag_alpha_lf = clamp(lerp(1.0, antilag_lf_mult * grad_lf, Q2_FLT_TEMPORAL_LF), 0, 1);
            const float grad_hf_clean = saturate((grad_hf_spec.x - 0.02) / 0.98);
            float antilag_alpha_hf = clamp(lerp(1.0, antilag_hf_mult * grad_hf_clean, Q2_FLT_TEMPORAL_HF), 0, 1);

            // Adjust the history length, taking the antilag factors into account
            float hist_len_hf = min(temporal_moments_histlen_hf.b * pow(1.0 - antilag_alpha_hf, 10) + 1.0, 256.0);
            float hist_len_lf = min(temporal_moments_histlen_hf.a * pow(1.0 - antilag_alpha_lf, 10) + 1.0, 48.0);

            // Compute the blending weights based on history length, so that the filter
            // converges faster (first frame weight 1.0, second 1/2, third 1/3, ...).
            float alpha_color_lf = max(Q2_FLT_MIN_ALPHA_COLOR_LF, 1.0 / hist_len_lf);
            float alpha_color_hf = max(Q2_FLT_MIN_ALPHA_COLOR_HF, 1.0 / hist_len_hf);
            float alpha_moments_hf = max(Q2_FLT_MIN_ALPHA_MOMENTS_HF, 1.0 / hist_len_hf);

            // Adjust the blending factors, taking the antilag factors into account again
            alpha_color_lf = lerp(alpha_color_lf, 1.0, antilag_alpha_lf);
            alpha_color_hf = lerp(alpha_color_hf, 1.0, antilag_alpha_hf);
            alpha_moments_hf = lerp(alpha_moments_hf, 1.0, antilag_alpha_hf);

            out_color_lf = q2MixSH(temporal_color_lf, color_curr_lf, alpha_color_lf);
            out_color_hf.rgb = lerp(temporal_color_hf.rgb, color_curr_hf.rgb, alpha_color_hf);

            const float var_temp_hf_upd = max(0.0, temporal_moments_histlen_hf.y -
                                              temporal_moments_histlen_hf.x * temporal_moments_histlen_hf.x);
            const float out_m1_hf = lerp(temporal_moments_histlen_hf.x, lum_curr_hf, alpha_moments_hf);
            const float step_var_w_hf = 1.0 - smoothstep(0.05, 0.35, grad_hf_clean);
            const float diff_m1_hf = temporal_moments_histlen_hf.x - lum_curr_hf;
            const float spatial_var3_hf = max(0.0, spatial_moments_hf.y - spatial_moments_hf.x * spatial_moments_hf.x);
            const float out_var_hf = (temporal_moments_histlen_hf.b <= 3.0)
                ? lerp(var_temp_hf_upd, spatial_var3_hf, alpha_moments_hf)
                : (var_temp_hf_upd * (1.0 - alpha_moments_hf)
                   + step_var_w_hf * alpha_moments_hf * (1.0 - alpha_moments_hf) * diff_m1_hf * diff_m1_hf);
            out_moments_histlen_hf.x = out_m1_hf;
            out_moments_histlen_hf.y = out_m1_hf * out_m1_hf + out_var_hf;
            out_moments_histlen_hf.b = hist_len_hf;
            out_moments_histlen_hf.a = hist_len_lf;
            out_hf_var = out_var_hf;
        }
        else
        {
            // No valid history - just use the current color and spatial moments
            out_color_lf = color_curr_lf;
            out_color_hf.rgb = color_curr_hf;
            out_moments_histlen_hf = float4(spatial_moments_hf, 1, 1);
            out_hf_var = max(0.0, spatial_moments_hf.y - spatial_moments_hf.x * spatial_moments_hf.x);
        }

        const float2 curr_moments_spec = float2(lum_curr_spec, lum_curr_spec * lum_curr_spec);
        float2 out_moments_spec;

        if(temporal_sample_valid_spec)
        {
            // Resolution-normalized motion antilag attenuated when virtual-point parallax is trusted
            // and for rough matte surfaces whose direct specular history must survive camera turns.
            const float resScale1080 = 1080.0 / max(globalUniform.renderHeight, 1.0);
            const float roughMotionDamp = lerp(1.0, 0.08, smoothstep(0.25, 0.55, metal_rough.y));
            const float motion_length_spec = motion_length * resScale1080 * (1.0 - 0.95 * spec_virtual_weight) * roughMotionDamp;
            const float grad_spec_clean = saturate((grad_hf_spec.y - 0.03) / 0.97);
            const float antilag_spec_mult = (globalUniform.gradientMultSpecular > 1e-4)
                ? (globalUniform.gradientMultSpecular * 4.0)
                : Q2_FLT_ANTILAG_SPEC;
            float antilag = grad_spec_clean * antilag_spec_mult
                          + motion_length_spec * Q2_FLT_ANTILAG_SPEC_MOTION;
            float antilag_alpha_spec = clamp(lerp(1.0, antilag, Q2_FLT_TEMPORAL_SPEC), 0, 1);
            if (metal_rough.y <= 0.025 && motion_length > 0.25)
            {
                const float prevSpecLum = getLuminance(temporal_color_histlen_spec.rgb);
                const float relJump = abs(lum_curr_spec - prevSpecLum) / max(max(lum_curr_spec, prevSpecLum), 0.1 * Q2_STORAGE_SCALE_SPEC);
                antilag_alpha_spec = max(antilag_alpha_spec, smoothstep(0.35, 0.75, relJump));
            }
            float hist_len_spec = min(temporal_color_histlen_spec.a * pow(1.0 - antilag_alpha_spec, 10) + 1.0, 256.0);
            float alpha_color_spec = max(Q2_FLT_MIN_ALPHA_COLOR_SPEC, 1.0 / hist_len_spec);
            alpha_color_spec = lerp(alpha_color_spec, 1.0, antilag_alpha_spec);
            out_color_histlen_spec.rgb = lerp(temporal_color_histlen_spec.rgb, color_curr_spec.rgb, alpha_color_spec);
            out_color_histlen_spec.a = hist_len_spec;

            float alpha_moments_spec = max(Q2_FLT_MIN_ALPHA_MOMENTS_SPEC, 1.0 / hist_len_spec);
            alpha_moments_spec = lerp(alpha_moments_spec, 1.0, antilag_alpha_spec);
            out_moments_spec = lerp(temporal_moments_spec, curr_moments_spec, alpha_moments_spec);
        }
        else
        {
            out_color_histlen_spec = float4(color_curr_spec, 1);
            out_moments_spec = curr_moments_spec;
        }

        const float2 atrous_moments_spec = (out_color_histlen_spec.a < 8.0)
            ? lerp(spatial_moments_spec, out_moments_spec, saturate((out_color_histlen_spec.a - 1.0) / 7.0))
            : out_moments_spec;

        float2 atrous_moments_hf = out_moments_histlen_hf.xy;
        if (out_moments_histlen_hf.b < 4.0 && abs(depth_curr) <= globalUniform.rayLength)
        {
            float2 sum_mom5 = float2(lum_curr_hf, lum_curr_hf * lum_curr_hf);
            float sum_w5 = 1.0;
            const float sp5_depth_tol = lerp(2.0, 3.5, grazing_factor);
            for (int yy5 = -2; yy5 <= 2; yy5++)
            {
                for (int xx5 = -2; xx5 <= 2; xx5++)
                {
                    if (xx5 == 0 && yy5 == 0)
                        continue;
                    const int2 mp5 = ipos + int2(xx5, yy5);
                    if (mp5.x < 0 || mp5.x >= width || mp5.y < 0 || mp5.y >= height)
                        continue;
                    if (is_checkerboarded_surface && (((mp5.x + mp5.y) & 1) != center_parity))
                        continue;
                    float d5;
                    float3 n5;
                    float l5;
                    get_shared_data(groupThreadID, int2(xx5, yy5), d5, n5, l5);
                    if (abs(d5) > globalUniform.rayLength || (depth_curr * d5) <= 0.0)
                        continue;
                    float lumSpec5;
                    float rough5;
                    bool isGrad5 = false;
                    bool isFp5 = false;
                    get_shared_spec_data(groupThreadID, int2(xx5, yy5), lumSpec5, rough5, isGrad5, isFp5);
                    if (isFp5 != isFirstPersonPrimary)
                        continue;
                    const float dz5 = abs(depth_curr - d5) * gradDepth;
                    const float nd5 = max(0.0, dot(normal_curr, n5));
                    const bool geoOk5 = !validAnySurface ||
                        (dot(geo_normal_curr, get_shared_geo_normal(groupThreadID, int2(xx5, yy5))) > 0.85);
                    if (dz5 < sp5_depth_tol && geoOk5 && nd5 > 0.5)
                    {
                        const float nd2 = nd5 * nd5;
                        const float nd4 = nd2 * nd2;
                        const float w5 = nd4 * nd4;
                        sum_mom5 += float2(l5, l5 * l5) * w5;
                        sum_w5 += w5;
                    }
                }
            }
            const float2 spatial5x5_hf = sum_mom5 / max(sum_w5, 1e-6);
            const float fast_t_hf = saturate((out_moments_histlen_hf.b - 1.0) / 3.0);
            atrous_moments_hf = lerp(spatial5x5_hf, out_moments_histlen_hf.xy, fast_t_hf);
        }

        // Store the outputs for further processing by the a-trous filter
        if (inBounds)
        {
            const float outHistStdHf = sqrt(max(0.0, out_hf_var));
            framebufQ2HistMomentsHF[ipos] = clamp(
                float4(out_moments_histlen_hf.x, outHistStdHf, out_moments_histlen_hf.b, out_moments_histlen_hf.a),
                (float4)0.0, (float4)65000.0);
            framebufQ2HistMomentsSpec[ipos] = float4(clamp(out_moments_spec, (float2)0.0, (float2)65000.0), 0.0, 0.0);
            if (globalUniform.finalGatherParams.x == 0u)
            {
                Q2_STORE_SH(framebufQ2HistColorLF_SH, framebufQ2HistColorLF_COCG, ipos, out_color_lf);
            }
            framebufQ2AtrousPingHF[ipos] = (uint4)q2PackRGBE(out_color_hf);
            framebufQ2AtrousPingSpec[ipos] = (uint4)q2PackRGBE(out_color_histlen_spec.rgb);
            const float hfStd = sqrt(max(1e-8, atrous_moments_hf.y - atrous_moments_hf.x * atrous_moments_hf.x));
            const float specStd = sqrt(max(1e-8, atrous_moments_spec.y - atrous_moments_spec.x * atrous_moments_spec.x));
            framebufQ2AtrousPingMoments[ipos] = clamp(
                float4(atrous_moments_hf.x, hfStd, atrous_moments_spec.x, specStd),
                (float4)0.0, (float4)65000.0);
            framebufQ2FilteredSpec[ipos] = out_color_histlen_spec;
        }
    }

    if (globalUniform.finalGatherParams.x != 0u)
    {
        return;
    }

    GroupMemoryBarrierWithGroupSync();

    // Store the LF channel into the aliased LDS pool for averaging
    ldsStoreLfShY(groupThreadID.y, groupThreadID.x, out_color_lf.shY);
    ldsStoreLfCoCg(groupThreadID.y, groupThreadID.x, out_color_lf.CoCg);

    if(groupThreadID.x % Q2_GRAD_DWN == 1 && groupThreadID.y % Q2_GRAD_DWN == 1)
    {
        s_depth_width[groupThreadID.y / Q2_GRAD_DWN][groupThreadID.x / Q2_GRAD_DWN] = gradDepth;
    }

    GroupMemoryBarrierWithGroupSync();

    // Compute a 1/3-resolution version of the LF channel for this group.
    // Use a bilateral filter that takes the center pixel of each 3x3 square as the anchor.

    uint2 lowres_local_id;
    lowres_local_id.x = groupIndex % LOWRES_SIZE_X;
    lowres_local_id.y = groupIndex / LOWRES_SIZE_X;

    if(lowres_local_id.y >= LOWRES_SIZE_Y)
        return;

    uint2 center_shared_pos = lowres_local_id * Q2_GRAD_DWN + (uint2)1;
    const int2 center_ipos = int2(groupID.xy) * int2(GROUP_SIZE_X, GROUP_SIZE_Y) + int2(center_shared_pos);
    if (center_ipos.x >= width || center_ipos.y >= height)
        return;

    const bool center_is_split = wasSplit(framebufThroughput_Sampled.Load(int3(center_ipos, 0)).a);

    const float3 center_normal = texelFetchNormalGeometry(center_ipos);
    float center_depth = s_depth[center_shared_pos.y + PRELOAD_RADIUS][center_shared_pos.x + PRELOAD_RADIUS];
    float depth_width = s_depth_width[lowres_local_id.y][lowres_local_id.x];

    Q2SH center_lf;
    center_lf.shY = ldsLoadLfShY(center_shared_pos.y, center_shared_pos.x);
    center_lf.CoCg = ldsLoadLfCoCg(center_shared_pos.y, center_shared_pos.x);

    float sum_w = 1;
    Q2SH sum_lf = center_lf;

    const float3 lf_view_dir = safeNormalize(framebufViewDirection_Sampled.Load(int3(center_ipos, 0)).xyz);
    const float lf_grazing = (center_depth > 1e-4 && dot(center_normal, center_normal) > 0.5)
        ? smoothstep(0.45, 0.10, abs(dot(center_normal, lf_view_dir)))
        : 0.0;
    const float lf_depth_tol = lerp(2.0, 3.5, lf_grazing);

    // Average the anchor pixel color with the relevant neighborhood
    if (abs(center_depth) <= globalUniform.rayLength)
    {
        const bool center_is_fp = (s_spec_rough[center_shared_pos.y + PRELOAD_RADIUS][center_shared_pos.x + PRELOAD_RADIUS] >= 3.5);
        const float3 center_pos = framebufSurfacePosition_Sampled.Load(int3(center_ipos, 0)).xyz;
        for(int yy = -1; yy <= 1; yy++)
        {
            for(int xx = -1; xx <= 1; xx++)
            {
                if(yy == 0 && xx == 0)
                    continue;

                const int2 p_ipos = center_ipos + int2(xx, yy);
                if (p_ipos.x < 0 || p_ipos.x >= width || p_ipos.y < 0 || p_ipos.y >= height)
                    continue;
                if (center_is_split && (((xx + yy) & 1) != 0))
                    continue;

                const bool p_is_fp = (s_spec_rough[center_shared_pos.y + PRELOAD_RADIUS + yy][center_shared_pos.x + PRELOAD_RADIUS + xx] >= 3.5);
                if (p_is_fp != center_is_fp)
                    continue;

                float p_depth = s_depth[center_shared_pos.y + PRELOAD_RADIUS + yy][center_shared_pos.x + PRELOAD_RADIUS + xx];
                if (abs(p_depth) > globalUniform.rayLength || (p_depth * center_depth) <= 0.0)
                    continue;

                const float3 p_normal = texelFetchNormalGeometry(p_ipos);
                const float nd = dot(p_normal, center_normal);
                if (nd < 0.80)
                    continue;

                float dist_depth = abs(p_depth - center_depth) * depth_width;
                if(dist_depth < lf_depth_tol)
                {
                    const float3 p_pos = framebufSurfacePosition_Sampled.Load(int3(p_ipos, 0)).xyz;
                    const float plane_dist =
                        abs(dot(p_pos - center_pos, center_normal)) /
                        max(min(abs(center_depth), abs(p_depth)), 0.25);
                    if (plane_dist > 0.04)
                        continue;

                    float w = pow(nd, 8);

                    Q2SH p_lf;
                    p_lf.shY = ldsLoadLfShY(uint(int(center_shared_pos.y) + yy), uint(int(center_shared_pos.x) + xx));
                    p_lf.CoCg = ldsLoadLfCoCg(uint(int(center_shared_pos.y) + yy), uint(int(center_shared_pos.x) + xx));

                    q2AccumulateSH(sum_lf, p_lf, w);
                    sum_w += w;
                }
            }
        }
    }

    float inv_w = 1.0 / sum_w;
    sum_lf.shY  *= inv_w;
    sum_lf.CoCg *= inv_w;

    // Store the LF result for further processing by the a-trous LF filter
    int2 ipos_lowres = int2(groupID.xy) * int2(LOWRES_SIZE_X, LOWRES_SIZE_Y) + int2(lowres_local_id);

    Q2_STORE_SH(framebufQ2AtrousPingLF_SH, framebufQ2AtrousPingLF_COCG, ipos_lowres, sum_lf);
}
