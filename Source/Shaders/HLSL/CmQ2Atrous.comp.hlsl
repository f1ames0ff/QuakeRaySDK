// Copyright (C) 2018 Christoph Schied
// Copyright (C) 2019, NVIDIA CORPORATION. All rights reserved.
// Copyright (c) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>
//
// This file is a port of shader/asvgf_atrous.comp from Quake 2 RTX (https://github.com/NVIDIA/Q2RTX),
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
// Ported from Q2RTX (GPL v2) shader/asvgf_atrous.comp. The final iteration
// composites the channels using the qray lighting model (matches the qray
// ReSTIR outputs that feed the ASVGF).
//

// HLSL counterpart of CmQ2Atrous.comp.
//
// A-trous wavelet filter for the HF (direct diffuse) and SPEC (specular)
// channels, with variance-guided luminance filtering. The last invocation
// also composites all channels into the final Q2Color image.
//
// Spellings that had to change:
//   * gl_GlobalInvocationID -> SV_DispatchThreadID. The entry point reads it once and passes the
//     value to filter_image, which in the golden reads the same builtin for itself: HLSL has no
//     builtin that a helper function can read, so ipos becomes the first parameter of
//     filter_image. The value is the one the golden computed in both places, and main computes it
//     the same way.
//   * the golden's local_size_x/y = 16 become the [numthreads(16, 16, 1)] attribute of the entry
//     point
//   * layout(constant_id = 0) const uint q2AtrousIteration -> [[vk::constant_id(0)]] const uint
//   * texture2D / utexture2D parameters and locals -> Texture2D<float4> / Texture2D<uint4>,
//     with texelFetch(t, p, 0) -> t.Load(int3(p, 0)) and imageStore(img, p, v) -> img[p] = v;
//     the three inputs of filter_image are RWTexture2D storage images instead, because this
//     pass also writes the images they read (A4.5). The GLSL half selects the same globals
//     with two flags, because glslang rejects an image format qualifier on a function
//     parameter
//   * mix -> lerp and fract -> frac
//   * vec2(p), vec2(0.5) and the vec3(0.0) of the two max() calls -> (float2)p, (float2)0.5 and
//     (float3)0.0, because HLSL has no one-argument vector constructor; the vec4(sh, 0, 0) and
//     vec4(x, 0) constructors of the golden keep their shape with the renamed type
//   * the vector comparisons keep their sense and only change spelling:
//     all(greaterThanEqual(a, b)) -> all(a >= b), any(lessThan(a, b)) -> any(a < b), and the
//     float(...) of the bool vector reduction becomes a (float) cast
//   * int(x) / uint(x) / float(x) -> (int)x / (uint)x / (float)x; that includes the truncating
//     int2(globalUniform.renderWidth, renderHeight) of the tap bounds, kept as a constructor
//     because both arguments are converted component-wise on either side
//   * the two local tap arrays keep their initializers and their dynamic indexing; the golden's
//     nested braces of the ivec2 array are written as int2 constructors, the same list
//
// What did not change: the early out of filter_image when both channel counts are exhausted, the
// moments-based luminance variance with its 1e-8 clamp, the two normal-weight clamps (8, 1024),
// the per-pixel checkerboard field boundaries of the 3x3 pattern, the wavelet kernel indexed by
// the absolute tap offset, the depth, luminance and normal weights with their exp and pow, the
// skipped out-of-range taps of interpolate_lf and its 4-tap depth/normal weighting, the storage
// scales of the last iteration and the whole compositing chain, including the roughness
// smoothstep, the fixed-albedo branch, the three debug-show flags and the two operand orders of
// `illuminated`.

#define DESC_SET_FRAMEBUFFERS 0
#define DESC_SET_GLOBAL_UNIFORM 1
#define DESC_SET_IDTECH8_GI 2
#define DESC_SET_WATER_CAUSTICS 3
#include "ShaderCommonHLSLFunc.hlsli"
#include "BRDF.hlsli"
#include "Q2Asvgf.hlsli"
#include "Subsurface.hlsli"
#include "IdTech8GiCompose.hlsli"
#include "SsdoMicroOcclusion.hlsli"

[[vk::binding(0, DESC_SET_WATER_CAUSTICS)]] Texture2D<float4> g_waterCaustics;

struct AtrousPush_BT
{
    uint writeDirectFinal;
};
[[vk::push_constant]] ConstantBuffer<AtrousPush_BT> push;

[[vk::constant_id(0)]] const uint q2AtrousIteration = 0;

#define ATROUS_GROUP_SIZE 16
#define ATROUS_TILE_SIZE (ATROUS_GROUP_SIZE + 2)

// 18x18 cooperative tile for iteration 0 (radius 1 variance prefilter + step_size 1 atrous).
// s_atMoments stores FP16-packed (mean_hf, std_hf, mean_spec, std_spec).
groupshared float  s_atDepth[ATROUS_TILE_SIZE][ATROUS_TILE_SIZE];
groupshared uint   s_atHf[ATROUS_TILE_SIZE][ATROUS_TILE_SIZE];
groupshared uint   s_atSpec[ATROUS_TILE_SIZE][ATROUS_TILE_SIZE];
groupshared uint2  s_atMoments[ATROUS_TILE_SIZE][ATROUS_TILE_SIZE];
groupshared uint2  s_atNormGeo[ATROUS_TILE_SIZE][ATROUS_TILE_SIZE];
groupshared float  s_atRoughFp[ATROUS_TILE_SIZE][ATROUS_TILE_SIZE];
groupshared float3 s_atPos[ATROUS_TILE_SIZE][ATROUS_TILE_SIZE];

uint2 q2PackHalf4(const float4 v)
{
    const float4 c = clamp(v, (float4)0.0, (float4)65000.0);
    return uint2(
        f32tof16(c.x) | (f32tof16(c.y) << 16u),
        f32tof16(c.z) | (f32tof16(c.w) << 16u));
}

float4 q2UnpackHalf4(const uint2 p)
{
    return float4(
        f16tof32(p.x & 0xFFFFu),
        f16tof32(p.x >> 16u),
        f16tof32(p.y & 0xFFFFu),
        f16tof32(p.y >> 16u));
}

void preloadAtrousTile(const uint3 groupID, const uint linearIdx)
{
    const int2 groupBase = int2(groupID.xy) * ATROUS_GROUP_SIZE - int2(1, 1);
    const int width = (int)globalUniform.renderWidth;
    const int height = (int)globalUniform.renderHeight;
    const int2 maxCoord = int2(width - 1, height - 1);

    for (uint i = linearIdx; i < ATROUS_TILE_SIZE * ATROUS_TILE_SIZE; i += ATROUS_GROUP_SIZE * ATROUS_GROUP_SIZE)
    {
        const int xx = (int)(i % ATROUS_TILE_SIZE);
        const int yy = (int)(i / ATROUS_TILE_SIZE);
        const int2 loadPix = clamp(groupBase + int2(xx, yy), int2(0, 0), maxCoord);

        const float depth = framebufQ2ViewDepth_Sampled.Load(int3(loadPix, 0)).r;
        const uint encHf = framebufQ2AtrousPingHF.Load(loadPix).r;
        const uint encSpec = framebufQ2AtrousPingSpec.Load(loadPix).r;
        const float4 mom = framebufQ2AtrousPingMoments.Load(loadPix);
        const uint2 encNormGeo = uint2(texelFetchEncNormal(loadPix), texelFetchEncNormalGeometry(loadPix));
        const float2 mr = saturate(framebufMetallicRoughness_Sampled.Load(int3(loadPix, 0)).xy);
        const bool isMatteZeroSpec = (mr.x <= 0.002 && mr.y >= 0.795);
        const float4 posEnc = framebufSurfacePosition_Sampled.Load(int3(loadPix, 0));

        const bool isFp = ((asuint(posEnc.w) & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u);
        s_atDepth[yy][xx] = depth;
        s_atHf[yy][xx] = encHf;
        s_atSpec[yy][xx] = encSpec;
        s_atMoments[yy][xx] = q2PackHalf4(mom);
        s_atNormGeo[yy][xx] = encNormGeo;
        s_atRoughFp[yy][xx] = mr.y + (isFp ? 4.0 : 0.0) + (isMatteZeroSpec ? 8.0 : 0.0);
        s_atPos[yy][xx] = posEnc.xyz;
    }
}

float q2Pow8(float x)
{
    x *= x;
    x *= x;
    return x * x;
}

float q2Pow16(float x)
{
    x *= x;
    x *= x;
    x *= x;
    return x * x;
}

void unpackRoughFp(const float enc, out float roughness, out bool isFp, out bool isMatteZeroSpec)
{
    isMatteZeroSpec = (enc >= 6.0);
    const float rem = isMatteZeroSpec ? (enc - 8.0) : enc;
    isFp = (rem >= 2.0);
    roughness = isFp ? (rem - 4.0) : rem;
}

Q2SH q2LoadSH(Texture2D<float4> img_shY, Texture2D<float4> img_CoCg, int2 p)
{
    Q2SH r;
    r.shY = img_shY.Load(int3(p, 0));
    r.CoCg = img_CoCg.Load(int3(p, 0)).xy;
    return r;
}


float q2ComputeSymmetricHfLumExp(
    const float centerMean,
    const float tapLum,
    const float tapMean,
    const float centerVar,
    const float tapVar,
    const float effHistBase,
    const float shortHistFloorFrac)
{
    if (effHistBase <= 0.0)
    {
        return 0.0;
    }
    const float pairMean = max(max(centerMean, tapMean), tapLum);
    const float pairVar = max(max(centerVar, tapVar), shortHistFloorFrac * pairMean * pairMean);
    const float relVar = pairVar / max(pairMean * pairMean, 1e-4);
    const float varRelax = 1.0 + 3.0 * smoothstep(0.015, 0.25, relVar);
    const float sigmaPair = (effHistBase / varRelax) / (2.0 * pairVar);
    const float distLum = abs(centerMean - tapLum);
    return distLum * distLum * sigmaPair;
}

void
filter_image(
    const int2 ipos,
    const uint3 groupThreadID,
    RWTexture2D<uint4> img_hf,
    RWTexture2D<uint4> img_spec,
    RWTexture2D<float4> img_moments,
    out float3 filtered_hf,
    out float3 filtered_spec,
    out float4 filtered_moments)
{
    const int2 centerLds = int2(groupThreadID.xy) + int2(1, 1);

    float3 color_center_hf;
    float3 color_center_spec = (float3)0.0;
    float4 moments_center;
    float3 normal_center;
    float depth_center;
    float roughness_center;
    bool is_first_person_center;
    bool is_matte_zero_spec = false;
    float3 pos_center;
    float3 geo_normal_center;
    const bool useFgGlobal = (globalUniform.finalGatherParams.x != 0u);

    if (q2AtrousIteration == 0u)
    {
        depth_center = s_atDepth[centerLds.y][centerLds.x];
        if (abs(depth_center) > globalUniform.rayLength)
        {
            filtered_hf = q2UnpackRGBE(s_atHf[centerLds.y][centerLds.x]);
            filtered_spec = q2UnpackRGBE(s_atSpec[centerLds.y][centerLds.x]);
            filtered_moments = q2UnpackHalf4(s_atMoments[centerLds.y][centerLds.x]);
            return;
        }
        color_center_hf = q2UnpackRGBE(s_atHf[centerLds.y][centerLds.x]);
        moments_center = q2UnpackHalf4(s_atMoments[centerLds.y][centerLds.x]);
        unpackRoughFp(s_atRoughFp[centerLds.y][centerLds.x], roughness_center, is_first_person_center, is_matte_zero_spec);
        color_center_spec = (useFgGlobal && is_matte_zero_spec)
            ? (float3)0.0
            : q2UnpackRGBE(s_atSpec[centerLds.y][centerLds.x]);
        pos_center = s_atPos[centerLds.y][centerLds.x];
        const uint2 ng = s_atNormGeo[centerLds.y][centerLds.x];
        normal_center = decodeNormal(ng.x);
        geo_normal_center = decodeNormal(ng.y);
    }
    else
    {
        depth_center = framebufQ2ViewDepth_Sampled.Load(int3( ipos, 0 )).r;
        if (abs(depth_center) > globalUniform.rayLength)
        {
            filtered_hf = q2UnpackRGBE(img_hf.Load( ipos ).r);
            filtered_spec = q2UnpackRGBE(img_spec.Load( ipos ).r);
            filtered_moments = img_moments.Load( ipos );
            return;
        }
        color_center_hf = q2UnpackRGBE(img_hf.Load( ipos ).r);
        const float2 mr_center = framebufMetallicRoughness_Sampled.Load(int3( ipos, 0 )).xy;
        roughness_center = mr_center.y;
        is_matte_zero_spec = (mr_center.x <= 0.002 && mr_center.y >= 0.795);
        color_center_spec = (useFgGlobal && is_matte_zero_spec)
            ? (float3)0.0
            : q2UnpackRGBE(img_spec.Load( ipos ).r);
        moments_center = img_moments.Load( ipos );
        normal_center = texelFetchNormal(ipos);
        const float4 pos_center_enc = framebufSurfacePosition_Sampled.Load(int3( ipos, 0 ));
        pos_center = pos_center_enc.xyz;
        is_first_person_center =
            ((asuint(pos_center_enc.w) & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u);
        geo_normal_center = texelFetchNormalGeometry(ipos);
    }

    if(Q2_ATROUS_ITERATIONS_HF <= q2AtrousIteration && Q2_ATROUS_ITERATIONS_SPEC <= q2AtrousIteration)
    {
        filtered_hf = color_center_hf;
        filtered_spec = color_center_spec;
        filtered_moments = moments_center;
        return;
    }

    const bool specDiscarded = useFgGlobal && is_matte_zero_spec;
    const bool specActive = (Q2_ATROUS_ITERATIONS_SPEC > q2AtrousIteration) && !specDiscarded;

    float fwidth_depth = framebufDepthGrad_Sampled.Load(int3( ipos, 0 )).r;

    float lum_mean_hf = moments_center.x;
    float eff_hist_hf_base = 0.0;
    float short_hist_var_floor_hf = 0.0;

    float hist_len_hf = framebufQ2HistMomentsHF_Sampled.Load(int3( ipos, 0 )).b;
    float hist_len_spec = specActive ? max(framebufQ2FilteredSpec_Sampled.Load(int3( ipos, 0 )).a, 1.0) : 1.0;
    const float4 view_dir_center_enc = specActive ? framebufViewDirection_Sampled.Load(int3( ipos, 0 )) : (float4)0.0;
    float spec_hit_dist = view_dir_center_enc.w;

    const int width = (int)globalUniform.renderWidth;
    const int height = (int)globalUniform.renderHeight;
    const bool hasReflRefrFeature = (globalUniform.sceneFeatureParams.x & SCENE_FEATURE_HAS_REFL_REFR) != 0u;
    const bool is_split_center = hasReflRefrFeature && wasSplit(framebufThroughput_Sampled.Load(int3( ipos, 0 )).a);
    const int center_parity = (ipos.x + ipos.y) & 1;

    // Pre-filter per-pixel temporal HF and SPEC variance over a bilateral 3x3 checkerboard
    // neighbourhood on iteration 0 (iterations 1..3 reuse already-filtered ping/pong moments).
    static const float kGauss3x3[3] = { 0.25, 0.5, 0.25 };
    const float center_gw = kGauss3x3[1] * kGauss3x3[1];
    const float center_var_hf = max(1e-8, moments_center.y * moments_center.y);
    const float center_l_hf = getLuminance(color_center_hf);
    float sum_var_hf = center_var_hf * center_gw;
    float sum_var_w = center_gw;
    float spatial_s1 = center_l_hf * center_gw;
    float spatial_s2 = center_l_hf * center_l_hf * center_gw;
    float spatial_w = center_gw;

    const float center_var_spec = specActive ? max(1e-8, moments_center.w * moments_center.w) : 1e-8;
    const float center_l_spec = specActive ? getLuminance(color_center_spec) : 0.0;
    float sum_var_spec = center_var_spec * center_gw;
    float sum_var_spec_w = center_gw;
    float sp_spec_s1 = 0.0;
    float sp_spec_s2 = 0.0;
    float sp_spec_w = 0.0;

    if (q2AtrousIteration == 0u && ((Q2_FLT_ATROUS_LUM_HF != 0 && hist_len_hf > 1) || (specActive && Q2_FLT_ATROUS_LUM_SPEC != 0.0)))
    {
        [unroll]
        for(int dy = -1; dy <= 1; dy++)
        {
            [unroll]
            for(int dx = -1; dx <= 1; dx++)
            {
                if(dx == 0 && dy == 0)
                    continue;
                const int2 np = ipos + int2(dx, dy);
                if(any(np < int2(0, 0)) || any(np >= int2(width, height)))
                    continue;
                if (is_split_center && (((np.x + np.y) & 1) != center_parity))
                    continue;

                const int2 nLds = centerLds + int2(dx, dy);
                const float nDepth = s_atDepth[nLds.y][nLds.x];
                if (abs(nDepth) > globalUniform.rayLength || (depth_center * nDepth) <= 0.0)
                    continue;
                float nRough;
                bool nFirstPerson;
                bool nMatteZeroSpec;
                unpackRoughFp(s_atRoughFp[nLds.y][nLds.x], nRough, nFirstPerson, nMatteZeroSpec);
                if (nFirstPerson != is_first_person_center)
                    continue;
                const float dist_z_n = abs(depth_center - nDepth) * fwidth_depth * Q2_FLT_ATROUS_DEPTH;
                if(dist_z_n > 2.5)
                    continue;

                const float gw = kGauss3x3[dx + 1] * kGauss3x3[dy + 1] * exp(-dist_z_n);
                const float4 nMom = q2UnpackHalf4(s_atMoments[nLds.y][nLds.x]);
                const uint2 nNg = s_atNormGeo[nLds.y][nLds.x];
                const float3 nNormal = decodeNormal(nNg.x);
                const float n_dot = max(0.0, dot(normal_center, nNormal));
                if(n_dot >= 0.85)
                {
                    const float nVar = max(1e-8, nMom.y * nMom.y);
                    sum_var_hf += nVar * gw;
                    sum_var_w += gw;

                    const float nLum = getLuminance(q2UnpackRGBE(s_atHf[nLds.y][nLds.x]));
                    spatial_s1 += nLum * gw;
                    spatial_s2 += nLum * nLum * gw;
                    spatial_w += gw;
                }

                if (specActive)
                {
                    const float3 nGeoNormal = decodeNormal(nNg.y);
                    if(dot(geo_normal_center, nGeoNormal) > 0.85 && abs(nRough - roughness_center) <= 0.20)
                    {
                        const float nVarSpec = max(1e-8, nMom.w * nMom.w);
                        sum_var_spec += nVarSpec * gw;
                        sum_var_spec_w += gw;

                        const float nLumSpec = getLuminance(q2UnpackRGBE(s_atSpec[nLds.y][nLds.x]));
                        sp_spec_s1 += nLumSpec * gw;
                        sp_spec_s2 += nLumSpec * nLumSpec * gw;
                        sp_spec_w += gw;
                    }
                }
            }
        }
    }

    float lum_variance_hf = max(1e-8, sum_var_hf / max(sum_var_w, 1e-6));
    if(Q2_FLT_ATROUS_LUM_HF != 0 && hist_len_hf > 1.0)
    {
        if(q2AtrousIteration == 0u && hist_len_hf < 8.0)
        {
            const float sp_mean = spatial_s1 / max(spatial_w, 1e-6);
            const float sp_var = max(0.0, spatial_s2 / max(spatial_w, 1e-6) - sp_mean * sp_mean);
            const float short_hist_weight = lerp(1.0, 0.15, saturate((hist_len_hf - 1.0) / 7.0));
            lum_variance_hf = max(lum_variance_hf, sp_var * short_hist_weight);
        }
        const float hist_ramp_hf = smoothstep(1.0, 6.0, hist_len_hf);
        eff_hist_hf_base = min(hist_len_hf, Q2_FLT_ATROUS_LUM_HF) * hist_ramp_hf;
        short_hist_var_floor_hf = (1.0 - hist_ramp_hf) * 0.5;
    }

    float inv_lum_scale_spec = 0.0;
    float lum_mean_spec = 0.0;
    float active_noise_t = 0.0;
    float steady_rough_t = 0.0;
    if (specActive)
    {
        const float sp_spec_mean = (sp_spec_w > 1e-6) ? (sp_spec_s1 / sp_spec_w) : center_l_spec;
        const float sp_spec_var = (sp_spec_w > 1e-6)
            ? max(0.0, sp_spec_s2 / sp_spec_w - sp_spec_mean * sp_spec_mean)
            : 0.0;
        const float rough_relax_spec = smoothstep(0.04, 0.35, roughness_center);
        lum_mean_spec = (q2AtrousIteration == 0u && hist_len_spec < 4.0)
            ? lerp(sp_spec_mean, moments_center.z, saturate((hist_len_spec - 1.0) / 3.0))
            : moments_center.z;
        float var_spec = max(1e-8, sum_var_spec / max(sum_var_spec_w, 1e-6));
        if(q2AtrousIteration == 0u && hist_len_spec < 8.0)
        {
            const float short_hist_spec_w = lerp(1.0, 0.15, saturate((hist_len_spec - 1.0) / 7.0));
            var_spec = max(var_spec, sp_spec_var * short_hist_spec_w);
        }
        const float hist_var_scale = (hist_len_spec < 4.0)
            ? lerp(3.5, 1.0, saturate((hist_len_spec - 1.0) / 3.0))
            : (1.0 / clamp(hist_len_spec * 0.25, 1.0, 12.0));
        const float eff_var_spec = var_spec * hist_var_scale;
        const float eff_rel_var_spec = eff_var_spec / max(lum_mean_spec * lum_mean_spec, 1e-4);
        const float noise_t = smoothstep(0.03, 0.30, eff_rel_var_spec);
        const float short_hist_t = saturate((6.0 - hist_len_spec) / 5.0);
        active_noise_t = max(noise_t, short_hist_t);
        steady_rough_t = max(active_noise_t, 0.50 * smoothstep(0.22, 0.52, roughness_center) * saturate((24.0 - hist_len_spec) / 16.0));
        const float base_lum_tol = (Q2_FLT_ATROUS_LUM_SPEC * 0.25) * sqrt(eff_var_spec) + 0.08;
        const float rough_lum_tol = rough_relax_spec * steady_rough_t * (0.15 + 0.45 * max(lum_mean_spec, 0.0));
        inv_lum_scale_spec = (Q2_FLT_ATROUS_LUM_SPEC != 0.0)
            ? (1.0 / (base_lum_tol + rough_lum_tol))
            : 0.0;
    }

    // Reduce filter sensitivity to normals independently for HF and SPEC when history is invalidated
    float normal_weight_scale_hf = clamp(hist_len_hf / 8.0, 0.0, 1.0);
    float normal_weight_hf = (Q2_FLT_ATROUS_NORMAL_HF > 0.0)
        ? max(4.0, Q2_FLT_ATROUS_NORMAL_HF * normal_weight_scale_hf)
        : 0.0;

    float normal_weight_spec = 0.0;
    float spec_filter_width_scale = 0.0;
    float rough_sharpness = 12.0;

    const int step_size = (int)(1u << q2AtrousIteration);

    float3 sum_color_hf = color_center_hf.rgb;
    float3 sum_color_spec = color_center_spec.rgb;
    float sum_m1_hf = moments_center.x;
    float sum_var_accum_hf = moments_center.y * moments_center.y;
    float sum_m1_spec = moments_center.z;
    float sum_var_accum_spec = moments_center.w * moments_center.w;

    float sum_w_hf = 1.0;
    float sum_w_spec = 1.0;

    float spec_aniso_k = 0.0;
    float2 spec_aniso_axis = float2(0.0, 1.0);
    if (specActive)
    {
        const float3 to_view = safeNormalize(-view_dir_center_enc.xyz);
        const float ndotv_spec = saturate(abs(dot(normal_center, to_view)));
        if (depth_center > 0.0 && ndotv_spec < 0.5 && dot(normal_center, normal_center) > 0.5)
        {
            const float spec_grazing = smoothstep(0.5, 0.12, ndotv_spec);
            const float aniso_ratio = lerp(1.0, 3.0, spec_grazing);
            spec_aniso_k = (aniso_ratio * aniso_ratio - 1.0) * 0.35;
            const float3 refl_dir = reflect(-to_view, normal_center);
            const float3 hit_v = mul(globalUniform.view, float4(pos_center, 1.0)).xyz;
            const float3 refl_v = mul(globalUniform.view, float4(refl_dir, 0.0)).xyz;
            const float2 proj_scale = float2(getColumn(globalUniform.projection, 0).x,
                                             getColumn(globalUniform.projection, 1).y);
            const float inv_hz = (abs(hit_v.z) > 1e-4) ? (1.0 / hit_v.z) : 0.0;
            const float2 axis_raw = (refl_v.xy - hit_v.xy * (refl_v.z * inv_hz)) * proj_scale;
            const float axis_len_sq = dot(axis_raw, axis_raw);
            if (axis_len_sq > 1e-8)
            {
                spec_aniso_axis = axis_raw * rsqrt(axis_len_sq);
            }
            else
            {
                spec_aniso_k = 0.0;
            }
        }

        float normal_weight_scale_spec = clamp(hist_len_spec / 8.0, 0.0, 1.0);
        const float bump_amt = smoothstep(0.002, 0.04, 1.0 - saturate(dot(normal_center, geo_normal_center)));
        float base_n_spec = clamp(roughnessSquaredToSpecPower(square(roughness_center)), 4.0, 64.0) * Q2_FLT_ATROUS_NORMAL_SPEC;
        normal_weight_spec = lerp(base_n_spec, min(base_n_spec, 28.0), bump_amt * active_noise_t) * normal_weight_scale_spec;

        if (spec_hit_dist < 0.0 && depth_center > 1e-4 && !isSkyPix(ipos) && dot(normal_center, normal_center) > 0.5)
        {
            float minValidDist = Q2_MAX_VIEW_DIR_HIT_DIST + 1.0;
            [unroll]
            for (int dy = -1; dy <= 1; dy += 2)
            {
                const int ny = ipos.y + dy;
                if (ny >= 0 && ny < height)
                {
                    const int2 np = int2(ipos.x, ny);
                    const float nDepth = (q2AtrousIteration == 0u)
                        ? s_atDepth[centerLds.y + dy][centerLds.x]
                        : framebufQ2ViewDepth_Sampled.Load(int3(np, 0)).r;
                    const float3 nNorm = (q2AtrousIteration == 0u)
                        ? decodeNormal(s_atNormGeo[centerLds.y + dy][centerLds.x].x)
                        : texelFetchNormal(np);
                    if (abs(nDepth) <= globalUniform.rayLength && (depth_center * nDepth) > 0.0
                        && abs(depth_center - nDepth) / max(abs(depth_center), 1e-3) < 0.05
                        && dot(normal_center, nNorm) > 0.95)
                    {
                        const float nDist = framebufViewDirection_Sampled.Load(int3(np, 0)).w;
                        if (nDist >= 0.0)
                        {
                            minValidDist = min(minValidDist, min(nDist, Q2_MAX_VIEW_DIR_HIT_DIST));
                        }
                    }
                }
            }
            if (minValidDist <= Q2_MAX_VIEW_DIR_HIT_DIST)
            {
                spec_hit_dist = minValidDist;
            }
        }

        // GGX cone-footprint + NRD variance-driven filter radius scaling: smoothly taper spatial blur
        // down on converged highlights and mirrors (< 0.03), while keeping glossy/rough reach under noise.
        const float spec_alpha = square(roughness_center);
        const float spec_lobe_noisy = max(spec_alpha, roughness_center * 0.36 * smoothstep(0.035, 0.14, roughness_center));
        const float spec_lobe = lerp(spec_alpha, spec_lobe_noisy, active_noise_t);
        const float spec_eff_dist = (spec_hit_dist > 0.0)
            ? min(spec_hit_dist, Q2_MAX_VIEW_DIR_HIT_DIST)
            : abs(depth_center);
        const float spec_cone_radius = spec_lobe
            * (spec_eff_dist / max(abs(depth_center) + spec_eff_dist, 1e-3))
            * globalUniform.renderHeight * 0.5;
        const float hist_floor_radius = lerp(6.0, 0.0, saturate((hist_len_spec - 1.0) / 7.0));
        const float noise_floor_radius = lerp(0.0, 6.0, smoothstep(0.04, 0.18, roughness_center)) * steady_rough_t;
        const float hist_taper = lerp(1.0, lerp(0.55, 1.0, steady_rough_t), saturate((hist_len_spec - 8.0) / 32.0));
        const float mirror_hist_blend = (globalUniform.giBounceRays.x < 0.75) ? saturate((hist_len_spec - 1.0) / 3.0) : 1.0;
        const float mirror_gate = lerp(1.0, smoothstep(0.02, 0.035, roughness_center), mirror_hist_blend);
        const float eff_spec_radius = max(spec_cone_radius * hist_taper, max(hist_floor_radius, noise_floor_radius)) * mirror_gate;
        spec_filter_width_scale = depth_center > 0.0
            ? saturate(eff_spec_radius / float(step_size))
            : clamp(roughness_center * 30.0 - (float)q2AtrousIteration, 0.0, 1.0);
        if (q2AtrousIteration >= 1u && center_l_spec <= 1e-5 &&
            moments_center.z <= 1e-5 && moments_center.w <= 1e-4)
        {
            spec_filter_width_scale = 0.0;
        }
        rough_sharpness = lerp(12.0, 26.0, saturate(hist_len_spec / 16.0));
    }

    // Zero-mean centrosymmetric 2x2 Bayer tap rotation for HF on coarser iterations
    // breaks dyadic square grid ringing without adding temporal jitter; SPEC stays exact
    // to preserve specular impulse monotonicity across atrous iterations.
    const int hf_rot_hi = (!is_split_center && q2AtrousIteration >= 1u) ? max(1, step_size / 2) : 0;
    const int hf_rot_lo = (!is_split_center && q2AtrousIteration >= 2u) ? max(1, step_size / 4) : 0;
    const uint hf_tile_hash = (((uint(ipos.x) & 1u) | ((uint(ipos.y) & 1u) << 1u)) + q2AtrousIteration) & 3u;
    int hf_rot = 0;
    if (hf_rot_hi > 0)
    {
        if (hf_tile_hash == 0u)      hf_rot =  hf_rot_hi;
        else if (hf_tile_hash == 1u) hf_rot = -hf_rot_hi;
        else if (hf_tile_hash == 2u) hf_rot =  hf_rot_lo;
        else                         hf_rot = -hf_rot_lo;
    }
    const float hf_eff_step = sqrt((float)(step_size * step_size + hf_rot * hf_rot));

    // Compute the weighted average of color and moments from a sparse 3x3 pattern around the target pixel
    const int r = 1;
    [unroll]
    for(int yy = -r; yy <= r; yy++)
    {
        [unroll]
        for(int xx = -r; xx <= r; xx++)
        {
            if(xx == 0 && yy == 0)
                continue;

            const float kernel_w = Q2_WAVELET_KERNEL[abs(xx)][abs(yy)];
            float spec_aniso_w = 1.0;
            if (spec_aniso_k > 0.0)
            {
                const float2 tap_dir = normalize(float2((float)xx, (float)yy));
                const float perp = abs(tap_dir.x * spec_aniso_axis.y - tap_dir.y * spec_aniso_axis.x);
                spec_aniso_w = exp(-(perp * perp) * spec_aniso_k);
            }
            if (q2AtrousIteration == 0u)
            {
                if (is_split_center && (((xx + yy) & 1) != 0))
                    continue;
                const int2 p = ipos + int2(xx, yy);
                if (any(p < int2(0, 0)) || any(p >= int2(width, height)))
                    continue;

                const int2 pLds = centerLds + int2(xx, yy);
                const float depth_tap = s_atDepth[pLds.y][pLds.x];
                if (abs(depth_tap) > globalUniform.rayLength || (depth_center * depth_tap) <= 0.0)
                    continue;

                float roughness_tap;
                bool tap_fp;
                bool tap_matte_zero_spec;
                unpackRoughFp(s_atRoughFp[pLds.y][pLds.x], roughness_tap, tap_fp, tap_matte_zero_spec);
                if (tap_fp != is_first_person_center)
                    continue;

                const uint2 tapNg = s_atNormGeo[pLds.y][pLds.x];
                const float3 normal_tap = decodeNormal(tapNg.x);
                const float3 geo_normal_tap = decodeNormal(tapNg.y);
                const float4 tapMom = q2UnpackHalf4(s_atMoments[pLds.y][pLds.x]);
                const float dist_z = abs(depth_center - depth_tap) * fwidth_depth * Q2_FLT_ATROUS_DEPTH;

                if (specActive && (spec_filter_width_scale > 0.0))
                {
                    float w_spec_geom = kernel_w * spec_aniso_w * spec_filter_width_scale
                        * q2Pow16(max(0.0, dot(geo_normal_center, geo_normal_tap)));

                    const float NdotN_s = max(0.0, dot(normal_center, normal_tap));
                    if(normal_weight_spec > 0)
                    {
                        w_spec_geom *= q2SafePow(NdotN_s, normal_weight_spec);
                    }

                    const float3 c_spec = q2UnpackRGBE(s_atSpec[pLds.y][pLds.x]);
                    const float l_spec = getLuminance(c_spec.rgb);
                    const float dist_l_spec = abs(lum_mean_spec - l_spec);
                    const float specLumExp = (inv_lum_scale_spec > 0.0) ? (dist_l_spec * inv_lum_scale_spec) : 0.0;
                    const float specExpArg = dist_z + specLumExp + abs(roughness_tap - roughness_center) * rough_sharpness;
                    const float w_spec = w_spec_geom * exp(-specExpArg);

                    const float d_mom_s = tapMom.z - moments_center.z;
                    sum_color_spec     += c_spec.rgb * w_spec;
                    sum_m1_spec        += tapMom.z * w_spec;
                    sum_var_accum_spec += (tapMom.w * tapMom.w + d_mom_s * d_mom_s) * w_spec;
                    sum_w_spec         += w_spec;
                }

                if (Q2_ATROUS_ITERATIONS_HF > q2AtrousIteration)
                {
                    const float dot_geo_hf = dot(geo_normal_center, geo_normal_tap);
                    if (dot_geo_hf >= 0.25)
                    {
                        const float3 pos_hf = s_atPos[pLds.y][pLds.x];
                        const float3 delta_pos_hf = pos_hf - pos_center;
                        const float plane_dist_hf =
                            max(abs(dot(delta_pos_hf, geo_normal_center)), abs(dot(delta_pos_hf, geo_normal_tap))) /
                            max(min(abs(depth_center), abs(depth_tap)), 1e-3);
                        const float geomExpArg = dist_z + plane_dist_hf * 50.0;
                        if (geomExpArg <= 9.0)
                        {
                            float w_hf_geom = kernel_w * q2Pow8(dot_geo_hf);
                            const float NdotN_hf = max(0.0, dot(normal_center, normal_tap));
                            if(normal_weight_hf > 0)
                            {
                                w_hf_geom *= q2SafePow(NdotN_hf, normal_weight_hf);
                            }

                            const float3 c_hf = q2UnpackRGBE(s_atHf[pLds.y][pLds.x]);
                            const float l_hf = getLuminance(c_hf.rgb);
                            const float tap_var_hf = max(1e-8, tapMom.y * tapMom.y);
                            const float hfLumExp = q2ComputeSymmetricHfLumExp(
                                lum_mean_hf, l_hf, tapMom.x, lum_variance_hf, tap_var_hf,
                                eff_hist_hf_base, short_hist_var_floor_hf);
                            const float w_hf = w_hf_geom * exp(-(geomExpArg + hfLumExp));

                            const float d_mom_hf = tapMom.x - moments_center.x;
                            sum_color_hf     += c_hf.rgb * w_hf;
                            sum_m1_hf        += tapMom.x * w_hf;
                            sum_var_accum_hf += (tapMom.y * tapMom.y + d_mom_hf * d_mom_hf) * w_hf;
                            sum_w_hf         += w_hf;
                        }
                    }
                }
                continue;
            }

            const bool hfTapEnabled = (q2AtrousIteration == 1u)
                ? (xx == 0 || yy == 0)
                : ((q2AtrousIteration == 2u) ? (xx != 0 && yy != 0) : true);
            const float hf_kernel_w = (q2AtrousIteration == 2u) ? 0.5 : kernel_w;

            const bool do_hf = (Q2_ATROUS_ITERATIONS_HF > q2AtrousIteration) && hfTapEnabled;
            const int2 p_hf = ipos + int2(xx * step_size + yy * hf_rot, yy * step_size - xx * hf_rot);
            const bool hf_in_bounds = do_hf
                && all(p_hf >= int2(0, 0))
                && all(p_hf < int2(width, height));

            const int2 p_spec = ipos + int2(xx * step_size, yy * step_size);
            const bool spec_in_bounds = all(p_spec >= int2(0, 0)) && all(p_spec < int2(width, height));

            float3 normal_spec = normal_center;
            float3 geo_normal_spec = geo_normal_center;
            float depth_spec = depth_center;
            float4 pos_spec_enc = (float4)0.0;
            bool spec_gbuffer_loaded = false;
            const bool do_spec = spec_in_bounds && specActive && (spec_filter_width_scale > 0.0);
            if (do_spec)
            {
                depth_spec = framebufQ2ViewDepth_Sampled.Load(int3(p_spec, 0)).r;
                if ((abs(depth_spec) <= globalUniform.rayLength) && ((depth_center * depth_spec) > 0.0))
                {
                    geo_normal_spec = texelFetchNormalGeometry(p_spec);
                    const float dot_geo_spec = max(0.0, dot(geo_normal_center, geo_normal_spec));
                    if (dot_geo_spec >= 0.25)
                    {
                        pos_spec_enc = framebufSurfacePosition_Sampled.Load(int3(p_spec, 0));
                        const bool spec_fp = ((asuint(pos_spec_enc.w) & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u);
                        if (spec_fp == is_first_person_center)
                        {
                            const float dist_z = abs(depth_center - depth_spec) * fwidth_depth * Q2_FLT_ATROUS_DEPTH;
                            const float3 delta_pos_spec = pos_spec_enc.xyz - pos_center;
                            const float plane_dist_spec =
                                max(abs(dot(delta_pos_spec, geo_normal_center)), abs(dot(delta_pos_spec, geo_normal_spec))) /
                                max(min(abs(depth_center), abs(depth_spec)), 1e-3);
                            const float geomExpSpec = dist_z + plane_dist_spec * 35.0;
                            if (geomExpSpec <= 9.0)
                            {
                                normal_spec = texelFetchNormal(p_spec);
                                const float roughness = framebufMetallicRoughness_Sampled.Load(int3(p_spec, 0)).y;
                                spec_gbuffer_loaded = true;

                                float w_spec_geom = kernel_w * spec_aniso_w * spec_filter_width_scale
                                    * q2Pow16(dot_geo_spec);
                                const float NdotN_s = max(0.0, dot(normal_center, normal_spec));
                                if (normal_weight_spec > 0)
                                {
                                    w_spec_geom *= q2SafePow(NdotN_s, normal_weight_spec);
                                }

                                if (w_spec_geom > 1e-5)
                                {
                                    const float3 c_spec = q2UnpackRGBE(img_spec.Load(p_spec).r);
                                    const float4 c_mom_s = (q2AtrousIteration != 3u) ? img_moments.Load(p_spec) : (float4)0.0;
                                    const float l_spec = getLuminance(c_spec.rgb);
                                    const float dist_l_spec = abs(lum_mean_spec - l_spec);
                                    const float specLumExp = (inv_lum_scale_spec > 0.0) ? (dist_l_spec * inv_lum_scale_spec) : 0.0;
                                    const float w_spec = w_spec_geom * exp(-(geomExpSpec + specLumExp + abs(roughness - roughness_center) * rough_sharpness));

                                    sum_color_spec += c_spec.rgb * w_spec;
                                    if (q2AtrousIteration != 3u)
                                    {
                                        const float d_mom_s = c_mom_s.z - moments_center.z;
                                        sum_m1_spec        += c_mom_s.z * w_spec;
                                        sum_var_accum_spec += (c_mom_s.w * c_mom_s.w + d_mom_s * d_mom_s) * w_spec;
                                    }
                                    sum_w_spec += w_spec;
                                }
                            }
                        }
                    }
                }
            }

            if (hf_in_bounds)
            {
                const bool reuseSpec = (hf_rot == 0) && do_spec && spec_gbuffer_loaded;
                const float depth_hf = reuseSpec
                    ? depth_spec
                    : framebufQ2ViewDepth_Sampled.Load(int3(p_hf, 0)).r;
                if (reuseSpec || ((abs(depth_hf) <= globalUniform.rayLength) && ((depth_center * depth_hf) > 0.0)))
                {
                    const float3 geo_normal_hf = reuseSpec
                        ? geo_normal_spec
                        : texelFetchNormalGeometry(p_hf);
                    const float dot_geo_hf = dot(geo_normal_center, geo_normal_hf);
                    if (dot_geo_hf >= 0.25)
                    {
                        const float4 pos_hf_enc = reuseSpec
                            ? pos_spec_enc
                            : framebufSurfacePosition_Sampled.Load(int3(p_hf, 0));
                        const bool hf_fp = ((asuint(pos_hf_enc.w) & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u);
                        if (reuseSpec || (hf_fp == is_first_person_center))
                        {
                            const float dist_z_hf = abs(depth_center - depth_hf) * fwidth_depth * Q2_FLT_ATROUS_DEPTH;
                            const float depthExpArg = dist_z_hf / hf_eff_step;
                            const float3 delta_pos_hf = pos_hf_enc.xyz - pos_center;
                            const float plane_dist_hf =
                                max(abs(dot(delta_pos_hf, geo_normal_center)), abs(dot(delta_pos_hf, geo_normal_hf))) /
                                max(min(abs(depth_center), abs(depth_hf)), 1e-3);
                            const float geomExpArg = depthExpArg + plane_dist_hf * 50.0;
                            if (geomExpArg <= 9.0)
                            {
                                const float3 normal_hf = reuseSpec
                                    ? normal_spec
                                    : texelFetchNormal(p_hf);
                                const float NdotN_hf = max(0.0, dot(normal_center, normal_hf));
                                float w_geom = exp(-geomExpArg) * hf_kernel_w * q2Pow8(max(dot_geo_hf, 0.0));
                                if (normal_weight_hf > 0)
                                {
                                    w_geom *= q2SafePow(NdotN_hf, normal_weight_hf);
                                }

                                if (w_geom > 1e-5)
                                {
                                    const float3 c_hf = q2UnpackRGBE(img_hf.Load(p_hf).r);
                                    const float4 c_mom_hf = (q2AtrousIteration != 3u || eff_hist_hf_base > 0.0)
                                        ? img_moments.Load(p_hf)
                                        : (float4)0.0;
                                    const float l_hf = getLuminance(c_hf.rgb);
                                    const float tap_var_hf = max(1e-8, c_mom_hf.y * c_mom_hf.y);
                                    const float hfLumExp = q2ComputeSymmetricHfLumExp(
                                        lum_mean_hf, l_hf, c_mom_hf.x, lum_variance_hf, tap_var_hf,
                                        eff_hist_hf_base, short_hist_var_floor_hf);
                                    const float w_hf = w_geom * exp(-hfLumExp);

                                    sum_color_hf += c_hf.rgb * w_hf;
                                    if (q2AtrousIteration != 3u)
                                    {
                                        const float d_mom_hf = c_mom_hf.x - moments_center.x;
                                        sum_m1_hf        += c_mom_hf.x * w_hf;
                                        sum_var_accum_hf += (c_mom_hf.y * c_mom_hf.y + d_mom_hf * d_mom_hf) * w_hf;
                                    }
                                    sum_w_hf += w_hf;
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    filtered_hf = sum_color_hf / sum_w_hf;
    filtered_spec = sum_color_spec / sum_w_spec;
    if (q2AtrousIteration != 3u)
    {
        const float out_mean_hf = sum_m1_hf / sum_w_hf;
        const float shift_hf = out_mean_hf - moments_center.x;
        const float out_var_hf = max(1e-8, sum_var_accum_hf / sum_w_hf - shift_hf * shift_hf);

        const float out_mean_spec = sum_m1_spec / sum_w_spec;
        const float shift_spec = out_mean_spec - moments_center.z;
        const float out_var_spec = max(1e-8, sum_var_accum_spec / sum_w_spec - shift_spec * shift_spec);

        filtered_moments = clamp(
            float4(out_mean_hf, sqrt(out_var_hf), out_mean_spec, sqrt(out_var_spec)),
            (float4)0.0, (float4)65000.0);
    }
    else
    {
        filtered_moments = moments_center;
    }
}

// Bilinear/bilateral interpolation of the LF channel data (denoised at 1/3 resolution)
Q2SH interpolate_lf(Texture2D<float4> img_lf_shY, Texture2D<float4> img_lf_CoCg, int2 ipos)
{
    float depth_center = framebufQ2ViewDepth_Sampled.Load(int3( ipos, 0 )).r;
    if(abs(depth_center) > globalUniform.rayLength)
        return q2InitSH();

    const float4 pos_center_enc = framebufSurfacePosition_Sampled.Load(int3( ipos, 0 ));
    float3 pos_center = pos_center_enc.xyz;
    const bool is_first_person_center =
        ((asuint(pos_center_enc.w) & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u);
    float3 geo_normal_center = texelFetchNormalGeometry(ipos);

    float2 pos_lowres = ((float2)ipos + (float2)0.5) / Q2_GRAD_DWN - (float2)0.5;
    float2 pos_ld = floor(pos_lowres);
    float2 subpix = frac(pos_lowres - pos_ld);

    Q2SH sum_lf = q2InitSH();
    float sum_w = 0;

    const int width = (int)globalUniform.renderWidth;
    const int height = (int)globalUniform.renderHeight;

    // 4 bilinear taps
    const int2 off[4] = { int2( 0, 0 ), int2( 1, 0 ), int2( 0, 1 ), int2( 1, 1 ) };
    float w[4] = {
        (1.0 - subpix.x) * (1.0 - subpix.y),
        (subpix.x      ) * (1.0 - subpix.y),
        (1.0 - subpix.x) * (subpix.y      ),
        (subpix.x      ) * (subpix.y      )
    };
    for(int i = 0; i < 4; i++)
    {
        int2 p_lowres = (int2)pos_ld + off[i];
        int2 p_hires = p_lowres * Q2_GRAD_DWN + (int2)1;

        // Out-of-range taps are skipped rather than fetched with a zero weight: an
        // out-of-range texelFetch is undefined, and a NaN would survive the weights.
        // It also rejects the low-res texels that main() never writes when the render
        // size is not a multiple of Q2_GRAD_DWN.
        if(any(p_hires < int2(0, 0))
                || any(p_hires >= int2(width, height)))
            continue;

        float p_depth = framebufQ2ViewDepth_Sampled.Load(int3( p_hires, 0 )).r;
        if(abs(p_depth) > globalUniform.rayLength || (p_depth * depth_center) <= 0.0)
            continue;

        float3 p_geo_normal = texelFetchNormalGeometry(p_hires);
        const float4 p_pos_enc = framebufSurfacePosition_Sampled.Load(int3( p_hires, 0 ));
        if (((asuint(p_pos_enc.w) & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u) != is_first_person_center)
            continue;
        float3 p_pos = p_pos_enc.xyz;

        float p_w = w[i];

        float3 delta_pos = p_pos - pos_center;
        float plane_dist = max(abs(dot(delta_pos, geo_normal_center)), abs(dot(delta_pos, p_geo_normal)))
                         / max(min(abs(depth_center), abs(p_depth)), 1e-3);
        p_w *= exp(-plane_dist * 50.0);
        p_w *= pow(max(0.0, dot(geo_normal_center, p_geo_normal)), 8);

        if(p_w > 0)
        {
            Q2SH p_lf = q2LoadSH(img_lf_shY, img_lf_CoCg, p_lowres);
            q2AccumulateSH(sum_lf, p_lf, p_w);
            sum_w += p_w;
        }
    }

    if(sum_w > 0)
    {
        float inv_w = 1 / sum_w;
        sum_lf.shY *= inv_w;
        sum_lf.CoCg *= inv_w;
    }
    else
    {
        // Nothing relevant among the 4 taps - use the full-res temporally filtered LF
        sum_lf = q2LoadSH(framebufQ2HistColorLF_SH_Sampled, framebufQ2HistColorLF_COCG_Sampled, ipos);
    }

    return sum_lf;
}

[numthreads(16, 16, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID, uint3 groupThreadID : SV_GroupThreadID,
          uint groupIndex : SV_GroupIndex, uint3 groupID : SV_GroupID)
{
    if (q2AtrousIteration == 0u)
    {
        preloadAtrousTile(groupID, groupIndex);
        GroupMemoryBarrierWithGroupSync();
    }

    int2 ipos = int2(dispatchThreadID.xy);
    if(any(ipos >= int2(globalUniform.renderWidth, globalUniform.renderHeight)))
        return;

    float3 filtered_hf;
    float3 filtered_spec;
    float4 filtered_moments;

    // Read the HF/SPEC/moments inputs through their storage images, not the sampled views:
    // this pass also writes them (each iteration reads the field the previous one wrote),
    // and binding both views of one image in one set makes the SRV and the UAV disagree
    // about the image layout (A4.5). The packed RGBE words travel unchanged: the sampled
    // view was a typed r32ui view too, so q2UnpackRGBE decodes the same bits.
    switch(q2AtrousIteration)
    {
    case 0: filter_image(ipos, groupThreadID, framebufQ2AtrousPingHF, framebufQ2AtrousPingSpec, framebufQ2AtrousPingMoments, filtered_hf, filtered_spec, filtered_moments); break;
    case 1: filter_image(ipos, groupThreadID, framebufQ2HistColorHF,  framebufQ2AtrousPongSpec, framebufQ2AtrousPongMoments, filtered_hf, filtered_spec, filtered_moments); break;
    case 2: filter_image(ipos, groupThreadID, framebufQ2AtrousPingHF, framebufQ2AtrousPingSpec, framebufQ2AtrousPingMoments, filtered_hf, filtered_spec, filtered_moments); break;
    case 3: filter_image(ipos, groupThreadID, framebufQ2AtrousPongHF, framebufQ2AtrousPongSpec, framebufQ2AtrousPongMoments, filtered_hf, filtered_spec, filtered_moments); break;
    }

    if (q2AtrousIteration != 3)
    {
        switch(q2AtrousIteration)
        {
        case 0:
            framebufQ2HistColorHF[ipos] = (uint4)q2PackRGBE(filtered_hf);
            framebufQ2AtrousPongSpec[ipos] = (uint4)q2PackRGBE(filtered_spec);
            framebufQ2AtrousPongMoments[ipos] = filtered_moments;
            break;
        case 1:
            framebufQ2AtrousPingHF[ipos] = (uint4)q2PackRGBE(filtered_hf);
            framebufQ2AtrousPingSpec[ipos] = (uint4)q2PackRGBE(filtered_spec);
            framebufQ2AtrousPingMoments[ipos] = filtered_moments;
            break;
        case 2:
            framebufQ2AtrousPongHF[ipos] = (uint4)q2PackRGBE(filtered_hf);
            framebufQ2AtrousPongSpec[ipos] = (uint4)q2PackRGBE(filtered_spec);
            framebufQ2AtrousPongMoments[ipos] = filtered_moments;
            break;
        }
    }

    // Perform compositing on the last iteration
    if(q2AtrousIteration == 3)
    {
        const bool useFg = (globalUniform.finalGatherParams.x != 0u);
        const int2 regPix = getRegularPixFromCheckerboardPix(ipos);
        Q2SH filtered_lf = q2InitSH();
        if (!useFg)
        {
            filtered_lf = interpolate_lf(framebufQ2AtrousPingLF_SH_Sampled, framebufQ2AtrousPingLF_COCG_Sampled, ipos);
            filtered_lf.shY /= Q2_STORAGE_SCALE_LF;
            filtered_lf.CoCg /= Q2_STORAGE_SCALE_LF;
        }

        filtered_hf /= Q2_STORAGE_SCALE_HF;
        filtered_spec /= Q2_STORAGE_SCALE_SPEC;

        const float4 albedoEnc = framebufAlbedo_Sampled.Load(int3( regPix, 0 ));
        float3 albedo = albedoEnc.rgb;
        const float pomCavityAo = saturate(1.0 - albedoEnc.a);
        const float4 throughputSample = framebufThroughput_Sampled.Load(int3( ipos, 0 ));
        float3 throughput = throughputSample.rgb;

        float3 illuminated;
        float3 sssDiffuse = (float3)0.0;

        const bool hasReflRefr = (globalUniform.sceneFeatureParams.x & SCENE_FEATURE_HAS_REFL_REFR) != 0u;
        const bool isSkyCenter = isSkyPix(ipos);
        float3 screenEmisRt = (float3)0.0;
        if (!isSkyCenter || push.writeDirectFinal != 0u)
        {
            screenEmisRt = texelFetchScreenEmisRT(regPix);
        }
        if(!isSkyCenter)
        {
            const float2 mrFb = framebufMetallicRoughness_Sampled.Load(int3( ipos, 0 )).xy;
            const float3 normal = texelFetchNormal(ipos);

            const float metallic = mrFb.x;
            const float roughness = mrFb.y;

            const bool hasWaterOrAcid = (globalUniform.sceneFeatureParams.x & SCENE_FEATURE_HAS_WATER_OR_ACID) != 0u;
            const float4 rawCaustics = hasWaterOrAcid ? g_waterCaustics.Load(int3(ipos, 0)) : (float4)0.0;
            const float3 causticsAdd = all(isfinite(rawCaustics.rgb)) ? max(rawCaustics.rgb, (float3)0.0) : (float3)0.0;
            const float causticsMod = isfinite(rawCaustics.a) ? clamp(rawCaustics.a, -0.45, 2.0) : 0.0;
            const float3 diffuse = max(filtered_hf * (1.0 + causticsMod) + causticsAdd, (float3)0.0);
            float3 indirect = useFg
                ? q2LoadGiUpscaledDiffuse(regPix)
                : q2SHToIrradiance(filtered_lf, normal);

            const float3 toViewerDir = safeNormalize(-framebufViewDirection_Sampled.Load(int3(ipos, 0)).xyz);
            const float3 geoNormal = texelFetchNormalGeometry(ipos);
            const float NdotV = (dot(geoNormal, geoNormal) > 0.25)
                ? q2MacroBoundedNdotV(normal, geoNormal, toViewerDir, roughness)
                : saturate(dot(normal, toViewerDir));
            const float3 ro_s = q2GetCompositeSpecularColor(albedo, metallic, roughness);
            const float3 ro_d = albedo * (1.0 - metallic) * saturate((float3)1.0 - q2EvalEnvBrdf(ro_s, roughness, NdotV));

            // Keep direct GGX specular intact for all roughnesses in Wave 3; in Wave 1 legacy GI,
            // scale dielectric rough fallback by EnvBRDFDemod so dark matte stone does not bleach white.
            const float roughBlend = smoothstep(
                FAKE_ROUGH_SPECULAR_THRESHOLD,
                FAKE_ROUGH_SPECULAR_THRESHOLD + FAKE_ROUGH_SPECULAR_LENGTH,
                roughness);
            const float3 roughSpecFallback = lerp(
                indirect * q2EvalEnvBrdfDemod(ro_s, roughness, NdotV),
                diffuse + indirect,
                saturate(metallic));
            float3 directSpecOut = filtered_spec;
            const bool skipMatteDielectricSpec = (metallic <= 0.002 && roughness >= 0.795);
            float3 indirectSpec = (useFg && !skipMatteDielectricSpec) ? g_giUpscaledSpecular.Load(int3(regPix, 0)).rgb : (float3)0.0;
            float3 combinedWave1Spec = useFg ? (float3)0.0 : lerp(filtered_spec, roughSpecFallback, roughBlend);

            float3 sdrAmbientAo = (float3)1.0;
            float indirSpecOcc = 1.0;
            float directSpecOcc = 1.0;
            float wave1SpecOcc = 1.0;
            const bool allowSpecOcc = !wasSplit(throughputSample.a) &&
                getLuminance(screenEmisRt) <= 0.05;
            if (allowSpecOcc && pomCavityAo < 0.995)
            {
                const float pomSpecOcc = saturate(
                    pow(max(NdotV, 0.0) + pomCavityAo, exp2(-16.0 * roughness - 1.0)) - 1.0 + pomCavityAo);
                indirSpecOcc = min(indirSpecOcc, pomSpecOcc);
                directSpecOcc = min(directSpecOcc, lerp(1.0, pomSpecOcc, 0.65));
                wave1SpecOcc = min(wave1SpecOcc, lerp(1.0, pomSpecOcc, 0.65));
            }
            if (globalUniform.ssdoParams.x > 0.5 && allowSpecOcc)
            {
                const float4 ssdoVal = g_ssdoBentNormalVis.Load(int3(regPix, 0));
                const float effVis = lerp(1.0, saturate(ssdoVal.w), saturate(globalUniform.ssdoParams.y));
                sdrAmbientAo = q2MultiBounceAO(effVis, albedo);
                indirect *= sdrAmbientAo;
                const float3 R = reflect(-toViewerDir, normal);
                const float specOcc = q2SpecularOcclusion(
                    NdotV, ssdoVal.w, roughness, R, ssdoVal.xyz, globalUniform.ssdoParams.y);
                indirSpecOcc = min(indirSpecOcc, specOcc);
                directSpecOcc = min(directSpecOcc, lerp(1.0, specOcc, 0.35));
                wave1SpecOcc = min(wave1SpecOcc, lerp(1.0, specOcc, 0.50));
            }
            if (useFg)
            {
                directSpecOut *= directSpecOcc;
                indirectSpec *= indirSpecOcc;
            }
            else
            {
                combinedWave1Spec *= wave1SpecOcc;
            }
            const float3 specular = useFg ? (directSpecOut + indirectSpec) : combinedWave1Spec;

            const bool onlyDirectDiffuse = (globalUniform.debugShowFlags & DEBUG_SHOW_FLAG_ONLY_DIRECT_DIFFUSE) != 0;
            const bool onlySpecular = (globalUniform.debugShowFlags & DEBUG_SHOW_FLAG_ONLY_SPECULAR) != 0;
            const bool onlyIndirectDiffuse = (globalUniform.debugShowFlags & DEBUG_SHOW_FLAG_ONLY_INDIRECT_DIFFUSE) != 0;
            const bool debugDisableSss = onlyDirectDiffuse || onlySpecular || onlyIndirectDiffuse;
            const bool hasSubsurface = (globalUniform.sceneFeatureParams.x & SCENE_FEATURE_HAS_SUBSURFACE) != 0u;
            const float sssMask = (debugDisableSss || !hasSubsurface)
                ? 0.0
                : getSubsurfaceMask(framebufQ2Subsurface_Sampled.Load(int3(ipos, 0)));

            illuminated = q2ComposeIlluminatedSurface(
                albedo, diffuse, indirect, specular, ro_d, ro_s, metallic, roughness, sssMask,
                globalUniform.fixedAlbedo.x,
                globalUniform.sdrLightingParams.x > 0.0,
                globalUniform.sdrLightingParams.z,
                globalUniform.sdrLightingParams.w,
                sdrAmbientAo,
                onlyDirectDiffuse, onlySpecular, onlyIndirectDiffuse,
                sssDiffuse);

            illuminated *= throughput;
        }
        else
        {
            illuminated = hasReflRefr ? (albedo * throughput) : albedo;
        }

        if (hasReflRefr)
        {
            const float4 q2Transparent = framebufQ2Transparent_Sampled.Load(int3( ipos, 0 ));
            illuminated = q2Transparent.rgb + illuminated * (1.0 - q2Transparent.a);
        }

        // Blend the per-ray accumulated fog (Q2RTX approach: fog is traced in
        // the primary/refl passes and accumulated over each path segment), so
        // it is part of the denoised, temporally consistent signal.
        const bool hasFogVolumes =
            (globalUniform.sceneFeatureParams.x & (SCENE_FEATURE_HAS_FOG_VOLUMES | SCENE_FEATURE_HAS_WATER_OR_ACID)) != 0u;
        if (hasFogVolumes)
        {
            const float4 fogAccum = framebufQ2FogAccum_Sampled.Load(int3( ipos, 0 ));
            illuminated = fogAccum.rgb + illuminated * (1.0 - fogAccum.a);
        }

        const float3 outColor = max((float3)0.0, illuminated);
        framebufQ2Color[ipos] = float4(outColor, 0);
        if (push.writeDirectFinal != 0u)
        {
            framebufFinal[ipos] = float4(outColor, 0.0);
            framebufScreenEmission[ipos] = float4(screenEmisRt, 0.0);
        }
        if ((globalUniform.sceneFeatureParams.x & SCENE_FEATURE_HAS_SUBSURFACE) != 0u)
        {
            imageStoreQ2SssDiffuse(ipos, sssDiffuse);
        }
    }
}
