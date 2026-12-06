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
#include "ShaderCommonHLSLFunc.hlsli"
#include "BRDF.hlsli"
#include "Q2Asvgf.hlsli"
#include "Subsurface.hlsli"
#include "IdTech8GiCompose.hlsli"
#include "SsdoMicroOcclusion.hlsli"

[[vk::constant_id(0)]] const uint q2AtrousIteration = 0;

Q2SH q2LoadSH(Texture2D<float4> img_shY, Texture2D<float4> img_CoCg, int2 p)
{
    Q2SH r;
    r.shY = img_shY.Load(int3(p, 0));
    r.CoCg = img_CoCg.Load(int3(p, 0)).xy;
    return r;
}

void
filter_image(
    const int2 ipos,
    RWTexture2D<uint4> img_hf,
    RWTexture2D<uint4> img_spec,
    RWTexture2D<float4> img_moments,
    out float3 filtered_hf,
    out float3 filtered_spec,
    out float4 filtered_moments)
{
    float3 color_center_hf = q2UnpackRGBE(img_hf.Load( ipos ).r);
    float3 color_center_spec = q2UnpackRGBE(img_spec.Load( ipos ).r);
    float4 moments_center = img_moments.Load( ipos );

    if(Q2_ATROUS_ITERATIONS_HF <= q2AtrousIteration && Q2_ATROUS_ITERATIONS_SPEC <= q2AtrousIteration)
    {
        filtered_hf = color_center_hf;
        filtered_spec = color_center_spec;
        filtered_moments = moments_center;
        return;
    }

    float3 normal_center = texelFetchNormal(ipos);
    float depth_center = framebufQ2ViewDepth_Sampled.Load(int3( ipos, 0 )).r;
    if (abs(depth_center) > globalUniform.rayLength)
    {
        filtered_hf = color_center_hf;
        filtered_spec = color_center_spec;
        filtered_moments = moments_center;
        return;
    }
    float fwidth_depth = framebufDepthGrad_Sampled.Load(int3( ipos, 0 )).r;
    float roughness_center = framebufMetallicRoughness_Sampled.Load(int3( ipos, 0 )).y;
    const float4 pos_center_enc = framebufSurfacePosition_Sampled.Load(int3( ipos, 0 ));
    const float3 pos_center = pos_center_enc.xyz;
    const bool is_first_person_center =
        ((asuint(pos_center_enc.w) & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u);

    float lum_mean_hf = 0;
    float sigma_l_hf = 0;

    float hist_len_hf = framebufQ2HistMomentsHF_Sampled.Load(int3( ipos, 0 )).b;
    float hist_len_spec = max(framebufQ2FilteredSpec_Sampled.Load(int3( ipos, 0 )).a, 1.0);
    float spec_hit_dist = framebufViewDirection_Sampled.Load(int3( ipos, 0 )).w;
    const float3 geo_normal_center = texelFetchNormalGeometry(ipos);

    // Boundaries for the checkerboard field, either left or right half of the screen
    const int width = (int)globalUniform.renderWidth;
    const int height = (int)globalUniform.renderHeight;
    int field_left = 0;
    int field_right = width / 2;
    if(ipos.x >= field_right)
    {
        field_left = field_right;
        field_right = width;
    }

    // Pre-filter per-pixel temporal HF and SPEC variance over a bilateral 3x3 checkerboard
    // neighbourhood so isolated noisy pixels cannot lock out filtering on themselves.
    static const float kGauss3x3[3] = { 0.25, 0.5, 0.25 };
    const float center_gw = kGauss3x3[1] * kGauss3x3[1];
    const float center_var_hf = max(1e-8, moments_center.y - moments_center.x * moments_center.x);
    const float center_l_hf = getLuminance(color_center_hf);
    float sum_var_hf = center_var_hf * center_gw;
    float sum_var_w = center_gw;
    float spatial_s1 = center_l_hf * center_gw;
    float spatial_s2 = center_l_hf * center_l_hf * center_gw;
    float spatial_w = center_gw;

    const float center_var_spec = max(1e-8, moments_center.w - moments_center.z * moments_center.z);
    const float center_l_spec = getLuminance(color_center_spec);
    float sum_var_spec = center_var_spec * center_gw;
    float sum_var_spec_w = center_gw;
    float sp_spec_s1 = 0.0;
    float sp_spec_s2 = 0.0;
    float sp_spec_w = 0.0;

    if ((Q2_FLT_ATROUS_LUM_HF != 0 && hist_len_hf > 1) || Q2_FLT_ATROUS_LUM_SPEC != 0.0)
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
                if(any(np < int2(field_left, 0)) || any(np >= int2(field_right, height)))
                    continue;

                const float nDepth = framebufQ2ViewDepth_Sampled.Load(int3(np, 0)).r;
                if (abs(nDepth) > globalUniform.rayLength || (depth_center * nDepth) <= 0.0)
                    continue;
                const bool nFirstPerson =
                    ((asuint(framebufSurfacePosition_Sampled.Load(int3(np, 0)).w) & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u);
                if (nFirstPerson != is_first_person_center)
                    continue;
                const float dist_z_n = abs(depth_center - nDepth) * fwidth_depth * Q2_FLT_ATROUS_DEPTH;
                if(dist_z_n > 2.5)
                    continue;

                const float gw = kGauss3x3[dx + 1] * kGauss3x3[dy + 1] * exp(-dist_z_n);
                const float4 nMom = img_moments.Load(np);
                const float3 nNormal = texelFetchNormal(np);
                const float n_dot = max(0.0, dot(normal_center, nNormal));
                if(n_dot >= 0.85)
                {
                    const float nVar = max(1e-8, nMom.y - nMom.x * nMom.x);
                    sum_var_hf += nVar * gw;
                    sum_var_w += gw;

                    const float nLum = getLuminance(q2UnpackRGBE(img_hf.Load(np).r));
                    spatial_s1 += nLum * gw;
                    spatial_s2 += nLum * nLum * gw;
                    spatial_w += gw;
                }

                const float3 nGeoNormal = texelFetchNormalGeometry(np);
                const float nRough = framebufMetallicRoughness_Sampled.Load(int3(np, 0)).y;
                if(dot(geo_normal_center, nGeoNormal) > 0.85 && abs(nRough - roughness_center) <= 0.20)
                {
                    const float nVarSpec = max(1e-8, nMom.w - nMom.z * nMom.z);
                    sum_var_spec += nVarSpec * gw;
                    sum_var_spec_w += gw;

                    const float nLumSpec = getLuminance(q2UnpackRGBE(img_spec.Load(np).r));
                    sp_spec_s1 += nLumSpec * gw;
                    sp_spec_s2 += nLumSpec * nLumSpec * gw;
                    sp_spec_w += gw;
                }
            }
        }
    }

    if(Q2_FLT_ATROUS_LUM_HF != 0 && hist_len_hf > 1)
    {
        lum_mean_hf = moments_center.x;
        float lum_variance_hf = max(1e-8, sum_var_hf / max(sum_var_w, 1e-6));

        // Short-history spatial variance floor prevents newly disoccluded noisy emissive regions
        // from locking out filtering when temporal moments have not yet converged.
        if(hist_len_hf < 8.0)
        {
            const float sp_mean = spatial_s1 / max(spatial_w, 1e-6);
            const float sp_var = max(0.0, spatial_s2 / max(spatial_w, 1e-6) - sp_mean * sp_mean);
            const float short_hist_weight = lerp(1.0, 0.15, saturate((hist_len_hf - 1.0) / 7.0));
            lum_variance_hf = max(lum_variance_hf, sp_var * short_hist_weight);
        }

        // Adapt luminance edge-stopping by history length and relative variance so noisy
        // emissive penumbras blend smoothly while converged shadow edges stay crisp.
        const float rel_var_hf = lum_variance_hf / max(lum_mean_hf * lum_mean_hf, 1e-4);
        const float var_relax = 1.0 + 3.0 * smoothstep(0.015, 0.25, rel_var_hf);
        const float eff_hist_hf = min(hist_len_hf, Q2_FLT_ATROUS_LUM_HF) / var_relax;
        sigma_l_hf = eff_hist_hf / (2.0 * lum_variance_hf);
    }
    else
    {
        // No history: ignore luminance, perform a depth-normal-guided bilateral blur
        sigma_l_hf = 0;
    }

    const float sp_spec_mean = (sp_spec_w > 1e-6) ? (sp_spec_s1 / sp_spec_w) : center_l_spec;
    const float sp_spec_var = (sp_spec_w > 1e-6)
        ? max(0.0, sp_spec_s2 / sp_spec_w - sp_spec_mean * sp_spec_mean)
        : 0.0;
    const float rough_relax_spec = smoothstep(0.04, 0.35, roughness_center);
    const float lum_mean_spec = (hist_len_spec < 4.0)
        ? lerp(sp_spec_mean, moments_center.z, saturate((hist_len_spec - 1.0) / 3.0))
        : moments_center.z;
    float var_spec = max(1e-8, sum_var_spec / max(sum_var_spec_w, 1e-6));
    if(hist_len_spec < 8.0)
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
    const float active_noise_t = max(noise_t, short_hist_t);
    const float base_lum_tol = (Q2_FLT_ATROUS_LUM_SPEC * 0.25) * sqrt(eff_var_spec) + 0.08;
    const float rough_lum_tol = rough_relax_spec * active_noise_t * (0.15 + 0.45 * max(lum_mean_spec, 0.0));
    const float inv_lum_scale_spec = (Q2_FLT_ATROUS_LUM_SPEC != 0.0)
        ? (1.0 / (base_lum_tol + rough_lum_tol))
        : 0.0;

    // Reduce filter sensitivity to normals independently for HF and SPEC when history is invalidated
    float normal_weight_scale_hf = clamp(hist_len_hf / 8.0, 0.0, 1.0);
    float normal_weight_scale_spec = clamp(hist_len_spec / 8.0, 0.0, 1.0);

    float normal_weight_hf = (Q2_FLT_ATROUS_NORMAL_HF > 0.0)
        ? max(4.0, Q2_FLT_ATROUS_NORMAL_HF * normal_weight_scale_hf)
        : 0.0;
    const float bump_amt = smoothstep(0.002, 0.04, 1.0 - saturate(dot(normal_center, geo_normal_center)));
    float base_n_spec = clamp(roughnessSquaredToSpecPower(roughness_center), 4.0, 64.0) * Q2_FLT_ATROUS_NORMAL_SPEC;
    float normal_weight_spec = lerp(base_n_spec, min(base_n_spec, 28.0), bump_amt * active_noise_t) * normal_weight_scale_spec;

    const int step_size = (int)(1u << q2AtrousIteration);

    float3 sum_color_hf = color_center_hf.rgb;
    float3 sum_color_spec = color_center_spec.rgb;
    float4 sum_moments = moments_center;

    float sum_w_hf = 1.0;
    float sum_w_spec = 1.0;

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
                const float nDepth = framebufQ2ViewDepth_Sampled.Load(int3(np, 0)).r;
                if (abs(nDepth) <= globalUniform.rayLength && (depth_center * nDepth) > 0.0
                    && abs(depth_center - nDepth) / max(abs(depth_center), 1e-3) < 0.05
                    && dot(normal_center, texelFetchNormal(np)) > 0.95)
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
    const float noise_floor_radius = lerp(0.0, 6.0, smoothstep(0.04, 0.18, roughness_center)) * active_noise_t;
    const float hist_taper = lerp(1.0, lerp(0.55, 1.0, active_noise_t), saturate((hist_len_spec - 8.0) / 32.0));
    const float mirror_hist_blend = (globalUniform.giBounceRays.x < 0.75) ? saturate((hist_len_spec - 1.0) / 3.0) : 1.0;
    const float mirror_gate = lerp(1.0, smoothstep(0.02, 0.035, roughness_center), mirror_hist_blend);
    const float eff_spec_radius = max(spec_cone_radius * hist_taper, max(hist_floor_radius, noise_floor_radius)) * mirror_gate;
    const float spec_filter_width_scale = depth_center > 0.0
        ? saturate(eff_spec_radius / float(step_size))
        : clamp(roughness_center * 30.0 - (float)q2AtrousIteration, 0.0, 1.0);
    const float rough_sharpness = lerp(12.0, 26.0, saturate(hist_len_spec / 16.0));

    // Zero-mean centrosymmetric 2x2 Bayer tap rotation for HF on coarser iterations
    // breaks dyadic square grid ringing without adding temporal jitter; SPEC stays exact
    // to preserve specular impulse monotonicity across atrous iterations.
    const int hf_rot_hi = (q2AtrousIteration >= 1u) ? max(1, step_size / 2) : 0;
    const int hf_rot_lo = (q2AtrousIteration >= 2u) ? max(1, step_size / 4) : 0;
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
    for(int yy = -r; yy <= r; yy++)
    {
        for(int xx = -r; xx <= r; xx++)
        {
            if(xx == 0 && yy == 0)
                continue;

            const float kernel_w = Q2_WAVELET_KERNEL[abs(xx)][abs(yy)];
            const int2 p_spec = ipos + int2(xx, yy) * step_size;
            const bool spec_in_bounds = all(p_spec >= int2(field_left, 0))
                && all(p_spec < int2(field_right, height));

            float3 normal_spec = normal_center;
            float3 geo_normal_spec = geo_normal_center;
            float depth_spec = depth_center;
            float4 pos_spec_enc = (float4)0.0;
            bool spec_valid = false;
            bool spec_same_layer = true;
            const bool do_spec = spec_in_bounds && (Q2_ATROUS_ITERATIONS_SPEC > q2AtrousIteration) && (spec_filter_width_scale > 0.0);
            if (do_spec)
            {
                depth_spec = framebufQ2ViewDepth_Sampled.Load(int3(p_spec, 0)).r;
                if (abs(depth_spec) <= globalUniform.rayLength && (depth_center * depth_spec) > 0.0)
                {
                    pos_spec_enc = framebufSurfacePosition_Sampled.Load(int3(p_spec, 0));
                    const bool spec_fp = ((asuint(pos_spec_enc.w) & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u);
                    spec_same_layer = (spec_fp == is_first_person_center);
                    if (spec_same_layer)
                    {
                        spec_valid = true;
                        normal_spec = texelFetchNormal(p_spec);
                        geo_normal_spec = texelFetchNormalGeometry(p_spec);
                        const float roughness = framebufMetallicRoughness_Sampled.Load(int3(p_spec, 0)).y;
                        const float dist_z = abs(depth_center - depth_spec) * fwidth_depth * Q2_FLT_ATROUS_DEPTH;
                        float w_spec = exp(-dist_z / (float)step_size) * kernel_w;

                        const float3 c_spec = q2UnpackRGBE(img_spec.Load(p_spec).r);
                        const float4 c_mom_s = img_moments.Load(p_spec);
                        const float l_spec = getLuminance(c_spec.rgb);
                        const float dist_l_spec = abs(lum_mean_spec - l_spec);
                        if(inv_lum_scale_spec > 0.0)
                        {
                            w_spec *= exp(-dist_l_spec * inv_lum_scale_spec);
                        }
                        w_spec *= exp(-abs(roughness - roughness_center) * rough_sharpness);
                        w_spec *= spec_filter_width_scale;

                        w_spec *= q2SafePow(max(0.0, dot(geo_normal_center, geo_normal_spec)), 16.0);

                        const float NdotN_s = max(0.0, dot(normal_center, normal_spec));
                        if(normal_weight_spec > 0)
                        {
                            w_spec *= q2SafePow(NdotN_s, normal_weight_spec);
                        }

                        sum_color_spec += c_spec.rgb * w_spec;
                        sum_moments.zw += c_mom_s.zw * w_spec;
                        sum_w_spec     += w_spec;
                    }
                }
            }

            if (Q2_ATROUS_ITERATIONS_HF > q2AtrousIteration)
            {
                const int2 p_hf = ipos + int2(xx * step_size + yy * hf_rot, yy * step_size - xx * hf_rot);
                const bool hf_in_bounds = all(p_hf >= int2(field_left, 0))
                    && all(p_hf < int2(field_right, height));
                if (hf_in_bounds)
                {
                    const bool same_tap_as_spec = (hf_rot == 0) && do_spec;
                    const float depth_hf = same_tap_as_spec
                        ? depth_spec
                        : framebufQ2ViewDepth_Sampled.Load(int3(p_hf, 0)).r;
                    if (abs(depth_hf) <= globalUniform.rayLength && (depth_center * depth_hf) > 0.0)
                    {
                        const float4 pos_hf_enc = (same_tap_as_spec && spec_valid)
                            ? pos_spec_enc
                            : framebufSurfacePosition_Sampled.Load(int3(p_hf, 0));
                        const bool hf_fp = ((asuint(pos_hf_enc.w) & uint(INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON)) != 0u);
                        if (hf_fp == is_first_person_center)
                        {
                            const float3 geo_normal_hf = (same_tap_as_spec && spec_valid)
                                ? geo_normal_spec
                                : texelFetchNormalGeometry(p_hf);
                            const float dot_geo_hf = dot(geo_normal_center, geo_normal_hf);
                            if (dot_geo_hf >= 0.25)
                            {
                                const float3 pos_hf = pos_hf_enc.xyz;
                                const float3 delta_pos_hf = pos_hf - pos_center;
                                const float plane_dist_hf =
                                    max(abs(dot(delta_pos_hf, geo_normal_center)), abs(dot(delta_pos_hf, geo_normal_hf))) /
                                    max(min(abs(depth_center), abs(depth_hf)), 1e-3);

                                const float3 normal_hf = (same_tap_as_spec && spec_valid)
                                    ? normal_spec
                                    : texelFetchNormal(p_hf);
                                const float dist_z_hf = abs(depth_center - depth_hf) * fwidth_depth * Q2_FLT_ATROUS_DEPTH;
                                float w_hf = exp(-dist_z_hf / hf_eff_step) * exp(-plane_dist_hf * 50.0) * kernel_w;
                                w_hf *= q2SafePow(dot_geo_hf, 8.0);

                                const float3 c_hf = q2UnpackRGBE(img_hf.Load(p_hf).r);
                                const float4 c_mom_hf = img_moments.Load(p_hf);
                                const float l_hf = getLuminance(c_hf.rgb);
                                const float dist_l_hf = abs(lum_mean_hf - l_hf);
                                w_hf *= exp(-dist_l_hf * dist_l_hf * sigma_l_hf);

                                const float NdotN_hf = max(0.0, dot(normal_center, normal_hf));
                                if(normal_weight_hf > 0)
                                {
                                    w_hf *= q2SafePow(NdotN_hf, normal_weight_hf);
                                }

                                sum_color_hf   += c_hf.rgb * w_hf;
                                sum_moments.xy += c_mom_hf.xy * w_hf;
                                sum_w_hf       += w_hf;
                            }
                        }
                    }
                }
            }
        }
    }

    filtered_hf = sum_color_hf / sum_w_hf;
    filtered_spec = sum_color_spec / sum_w_spec;
    filtered_moments.xy = sum_moments.xy / sum_w_hf;
    filtered_moments.zw = sum_moments.zw / sum_w_spec;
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
    const int half_width = width / 2;
    const int field_left = (ipos.x < half_width) ? 0 : half_width;
    const int field_right = (ipos.x < half_width) ? half_width : width;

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
        // size is not a multiple of Q2_GRAD_DWN, as well as taps across the checkerboard separator.
        if(any(p_hires < int2(field_left, 0))
                || any(p_hires >= int2(field_right, height)))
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
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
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
    case 0: filter_image(ipos, framebufQ2AtrousPingHF, framebufQ2AtrousPingSpec, framebufQ2AtrousPingMoments, filtered_hf, filtered_spec, filtered_moments); break;
    case 1: filter_image(ipos, framebufQ2HistColorHF,  framebufQ2AtrousPongSpec, framebufQ2AtrousPongMoments, filtered_hf, filtered_spec, filtered_moments); break;
    case 2: filter_image(ipos, framebufQ2AtrousPingHF, framebufQ2AtrousPingSpec, framebufQ2AtrousPingMoments, filtered_hf, filtered_spec, filtered_moments); break;
    case 3: filter_image(ipos, framebufQ2AtrousPongHF, framebufQ2AtrousPongSpec, framebufQ2AtrousPongMoments, filtered_hf, filtered_spec, filtered_moments); break;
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

        float3 albedo = framebufAlbedo_Sampled.Load(int3( regPix, 0 )).rgb;
        const float4 throughputSample = framebufThroughput_Sampled.Load(int3( ipos, 0 ));
        float3 throughput = throughputSample.rgb;

        float3 illuminated;
        float3 sssDiffuse = (float3)0.0;

        if(!isSkyPix(ipos))
        {
            const float2 mrFb = framebufMetallicRoughness_Sampled.Load(int3( ipos, 0 )).xy;
            const float3 normal = texelFetchNormal(ipos);

            const float metallic = mrFb.x;
            const float roughness = mrFb.y;

            const float3 diffuse = filtered_hf;
            float3 indirect = useFg
                ? q2LoadGiUpscaledDiffuse(regPix)
                : q2SHToIrradiance(filtered_lf, normal);

            // Blend ultra-rough specular into total irradiance (direct + indirect) near 1.0
            // for metals so rough metals retain direct light, while rough dielectrics fall
            // back to indirect only and attenuate their achromatic F0 coat via ro_s so dark
            // matte walls never pick up a flat +0.04 white veil.
            const float roughBlend = smoothstep(
                FAKE_ROUGH_SPECULAR_THRESHOLD,
                FAKE_ROUGH_SPECULAR_THRESHOLD + FAKE_ROUGH_SPECULAR_LENGTH,
                roughness);
            const float3 roughSpecFallback = lerp(indirect, diffuse + indirect, saturate(metallic));
            float3 directSpecOut = lerp(filtered_spec, diffuse * saturate(metallic), roughBlend);
            float3 indirectSpec = useFg ? g_giUpscaledSpecular.Load(int3(regPix, 0)).rgb : (float3)0.0;
            float3 combinedWave1Spec = useFg ? (float3)0.0 : lerp(filtered_spec, roughSpecFallback, roughBlend);

            if (globalUniform.ssdoParams.x > 0.5 &&
                !wasSplit(throughputSample.a) &&
                getLuminance(texelFetchScreenEmisRT(regPix)) <= 0.05)
            {
                const float4 ssdoVal = g_ssdoBentNormalVis.Load(int3(regPix, 0));
                const float effVis = lerp(1.0, saturate(ssdoVal.w), saturate(globalUniform.ssdoParams.y));
                indirect *= q2MultiBounceAO(effVis, albedo);
                const float3 toViewerDir = safeNormalize(-framebufViewDirection_Sampled.Load(int3(ipos, 0)).xyz);
                const float NdotV = saturate(dot(normal, toViewerDir));
                const float3 R = reflect(-toViewerDir, normal);
                const float specOcc = q2SpecularOcclusion(
                    NdotV, ssdoVal.w, roughness, R, ssdoVal.xyz, globalUniform.ssdoParams.y);
                if (useFg)
                {
                    directSpecOut *= lerp(1.0, specOcc, 0.35);
                    indirectSpec *= specOcc;
                }
                else
                {
                    combinedWave1Spec *= lerp(1.0, specOcc, 0.50);
                }
            }
            const float3 specular = useFg ? (directSpecOut + indirectSpec) : combinedWave1Spec;

            const float3 ro_s = q2GetCompositeSpecularColor(albedo, metallic, roughness);
            float3 ro_d = albedo * (1.0 - metallic);

            // Q2RTX flt_fixed_albedo: replace the diffuse albedo after filtering,
            // keeping the specular reflectivity textured, for a "no textures" mode.
            if (globalUniform.fixedAlbedo.x != 0.0)
            {
                ro_d = (float3)globalUniform.fixedAlbedo.x;
            }

            const bool debugDisableSss = (globalUniform.debugShowFlags &
                (DEBUG_SHOW_FLAG_ONLY_DIRECT_DIFFUSE |
                 DEBUG_SHOW_FLAG_ONLY_SPECULAR |
                 DEBUG_SHOW_FLAG_ONLY_INDIRECT_DIFFUSE)) != 0u;
            const float sssMask = debugDisableSss
                ? 0.0
                : getSubsurfaceMask(framebufQ2Subsurface_Sampled.Load(int3(ipos, 0)));

            const float matAmbient = getMaterialAmbient(albedo);
            const float specAmbient = lerp(1.0, matAmbient, smoothstep(0.02, 0.25, roughness));
            illuminated =
                (diffuse + indirect) * ((1.0 - sssMask) * ro_d) * matAmbient +
                specular * ro_s * specAmbient;
            if (sssMask > 0.0)
            {
                sssDiffuse = max(diffuse + indirect, (float3)0.0);
            }

            if ((globalUniform.debugShowFlags & DEBUG_SHOW_FLAG_ONLY_DIRECT_DIFFUSE) != 0)
            {
                illuminated = diffuse * albedo * matAmbient;
            }
            else if ((globalUniform.debugShowFlags & DEBUG_SHOW_FLAG_ONLY_SPECULAR) != 0)
            {
                illuminated = specular * ro_s * specAmbient;
            }
            else if ((globalUniform.debugShowFlags & DEBUG_SHOW_FLAG_ONLY_INDIRECT_DIFFUSE) != 0)
            {
                illuminated = indirect * matAmbient;
            }

            illuminated *= throughput;
        }
        else
        {
            illuminated = albedo * throughput;
        }

        const float4 q2Transparent = framebufQ2Transparent_Sampled.Load(int3( ipos, 0 ));
        illuminated = q2Transparent.rgb + illuminated * (1.0 - q2Transparent.a);

        // Blend the per-ray accumulated fog (Q2RTX approach: fog is traced in
        // the primary/refl passes and accumulated over each path segment), so
        // it is part of the denoised, temporally consistent signal.
        const float4 fogAccum = framebufQ2FogAccum_Sampled.Load(int3( ipos, 0 ));
        illuminated = fogAccum.rgb + illuminated * (1.0 - fogAccum.a);

        framebufQ2Color[ipos] = float4(max((float3)0.0, illuminated), 0);
        imageStoreQ2SssDiffuse(ipos, sssDiffuse);
    }
}
