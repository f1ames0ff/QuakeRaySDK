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

#include "RhiRtComposePass.h"

#include "RhiBloomPass.h"
#include "RhiIdTech8GiPass.h"
#include "RhiWaterCausticsPass.h"
#include "RhiDistortionPass.h"
#include "RhiFrameContext.h"
#include "RhiExposureHistory.h"
#include "RhiPipeline.h"
#include "RhiResources.h"
#include "RhiTextureSource.h"

#include "../DistortionMath.h"
#include "../Framebuffers.h"
#include "../Generated/ShaderCommonC.h"
#include "../Tonemapping.h"
#include "../Utils.h"
#include <qray/effects_policy.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <string>
#include <tuple>

using namespace qray;

namespace
{

// The thirteen engine blobs, by the file names the shader build writes into the folder the host
// passes in (ShaderManager.cpp:41-49) - the same `Cm*` names the legacy Q2Denoiser, Tonemapping and
// ImageComposition pipelines load, and the blobs the reconnaissance measured. The seven chain
// blobs are the ASVGF chain of A4.5: `CmQ2GradientReproject` (the pre-direct step),
// `CmQ2GradientImg` / `CmQ2GradientAtrous` / `CmQ2Temporal` / `CmQ2AtrousLF` / `CmQ2Atrous` (the
// post-indirect chain, Q2Denoiser.cpp:410-597), `CmQ2Adapter` (the ReSTIR -> ASVGF channel adapter,
// both branches) and `CmQ2TAAU` (the upscaler, :625-657). The adapter and the interleave are the
// `flt_enable = 0` half of the denoiser, the histogram and the average are the engine's exposure
// chain (Tonemapping.cpp:171-208), the checkerboard is the resolve
// ImageComposition::ProcessCheckerboard records (ImageComposition.cpp:163-202), and the final
// composition is ImageComposition::ApplyTonemapping (ImageComposition.cpp:113-161).
const char *const GRADIENT_REPROJECT_SHADER_FILE_NAME = "CmQ2GradientReproject.comp.spv";
const char *const ADAPTER_SHADER_FILE_NAME = "CmQ2Adapter.comp.spv";
const char *const GRADIENT_IMG_SHADER_FILE_NAME = "CmQ2GradientImg.comp.spv";
const char *const GRADIENT_ATROUS_SHADER_FILE_NAME = "CmQ2GradientAtrous.comp.spv";
const char *const TEMPORAL_SHADER_FILE_NAME = "CmQ2Temporal.comp.spv";
const char *const ATROUS_LF_SHADER_FILE_NAME = "CmQ2AtrousLF.comp.spv";
const char *const ATROUS_SHADER_FILE_NAME = "CmQ2Atrous.comp.spv";
const char *const INTERLEAVE_SHADER_FILE_NAME = "CmQ2Interleave.comp.spv";
const char *const HISTOGRAM_SHADER_FILE_NAME = "CmLuminanceHistogram.comp.spv";
const char *const AVERAGE_SHADER_FILE_NAME = "CmLuminanceAvg.comp.spv";
const char *const CHECKERBOARD_SHADER_FILE_NAME = "CmCheckerboard.comp.spv";
const char *const CHECKERBOARD_TILES_SHADER_FILE_NAME = "CmCheckerboardTiles.comp.spv";
const char *const PREPARE_HDR_SHADER_FILE_NAME = "CmPrepareHdr.comp.spv";
const char *const PREPARE_HDR_FINAL_SHADER_FILE_NAME = "CmPrepareHdrFinal.comp.spv";
const char *const GLASS_BLUR_SHADER_FILE_NAME = "CmGlassBlur.comp.spv";
const char *const SSS_BLUR_SHADER_FILE_NAME = "CmQ2SssBlur.comp.spv";
const char *const PREPARE_FINAL_SHADER_FILE_NAME = "CmPrepareFinal.comp.spv";
const char *const TAAU_SHADER_FILE_NAME = "CmQ2TAAU.comp.spv";

// The workgroup sizes the legacy dispatches use (all measured with `spirv-dis` over the blobs):
// every pass is `[numthreads(16, 16, 1)]` except `CmQ2Temporal`, which is `[numthreads(15, 15, 1)]`
// (Q2RTX GROUP_SIZE, Q2Denoiser.cpp:403-405), and `CmLuminanceAvg`, which is `[numthreads(128, 1,
// 1)]` and is dispatched once. The dispatch is the legacy `Utils::GetWorkGroupCount(size, group)`
// (`1 + ceil(size / group)`, Utils.cpp:319-328); Q2Denoiser.cpp:400-408, :472, :519, :593, :606-607,
// :652-653, ImageComposition.cpp:198-199, Tonemapping.cpp:176-179.
constexpr uint32_t COMPOSE_GROUP_SIZE = 16;
constexpr uint32_t TEMPORAL_GROUP_SIZE_X = 24;
constexpr uint32_t TEMPORAL_GROUP_SIZE_Y = 12;

// The gradient and LF-a-trous passes dispatch at 1/3 resolution: the legacy divides the render size
// by `COMPUTE_ASVGF_STRATA_SIZE` first and then asks for the full workgroup count
// (Q2Denoiser.cpp:344-345, :407-408, :473, :519).
constexpr uint32_t COMPOSE_STRATA_SIZE = 3;

// The 4-byte `IterationInfo_BT` push constant of `CmQ2GradientAtrous` and `CmQ2AtrousLF`, one
// `uint` at offset 0 (measured: both blobs declare the block as the pipeline's only push range and
// the legacy writes exactly that (Q2Denoiser.cpp:472, :518)).
constexpr uint32_t COMPOSE_ITERATION_PUSH_SIZE = 4;

constexpr uint32_t COMPOSE_OPTICAL_CONTROL_PUSH_SIZE = 64;
constexpr uint32_t PREPARE_HDR_FINAL_PUSH_SIZE = 16;

constexpr uint32_t COMPOSE_BLOOM_RESULT_BINDING = 500;
constexpr uint32_t COMPOSE_OPTICAL_SAMPLER_BINDING = 502;
constexpr uint32_t TAAU_REACTIVE_MASK_BINDING = 503;
constexpr uint32_t CHECKERBOARD_REACTIVE_MASK_BINDING = 504;
static_assert(COMPOSE_BLOOM_RESULT_BINDING >= ShFramebuffers_Count * 3,
              "COMPOSE_BLOOM_RESULT_BINDING must stay above the generated framebuffer bindings");
static_assert(TAAU_REACTIVE_MASK_BINDING >= ShFramebuffers_Count * 3,
              "TAAU_REACTIVE_MASK_BINDING must stay above the generated framebuffer bindings");
static_assert(CHECKERBOARD_REACTIVE_MASK_BINDING >= ShFramebuffers_Count * 3,
              "CHECKERBOARD_REACTIVE_MASK_BINDING must stay above the generated framebuffer bindings");

// The iteration counts: 7 for the gradient filter (LF in all, HF/SPEC in the first 3, normalized in
// the last one, Q2Denoiser.h:88-91) and the engine's 4 for both LF and HF/SPEC a-trous
// (`COMPUTE_SVGF_ATROUS_ITERATION_COUNT`, Generated/ShaderCommonC.h:148).
constexpr uint32_t GRADIENT_ATROUS_ITERATION_COUNT = 7;
static_assert(COMPUTE_SVGF_ATROUS_ITERATION_COUNT == 4,
              "the atrous tables below are written for the engine's four iterations");

// The sets of the thirteen passes were measured 2026-09-26 with `spirv-dis` over the shipped
// blobs; the shader sources are the same files. The engine's raw bindings are the identity for the
// storage images (`ShFramebuffers_Bindings[index] == index`), `124 + index` for the sampled views
// (`ShFramebuffers_Sampled_Bindings`) and `248 + index` for the samplers
// (`ShFramebuffers_Sampler_Bindings`), so the layout offsets below turn a raw binding into its
// NVRHI slot: raw = offset + slot (RhiPipeline.h). The numbers are still derived from the generated
// arrays at run time (GetComposeSlot), so a generator change cannot drift from them.
constexpr uint32_t FRAMEBUFFER_UAV_OFFSET = 0;
constexpr uint32_t FRAMEBUFFER_SRV_OFFSET = ShFramebuffers_Count;
constexpr uint32_t FRAMEBUFFER_SAMPLER_OFFSET = ShFramebuffers_Count * 2;

constexpr uint32_t COMPOSE_BLOOM_RESULT_SLOT = COMPOSE_BLOOM_RESULT_BINDING - FRAMEBUFFER_SRV_OFFSET;
constexpr uint32_t COMPOSE_OPTICAL_SAMPLER_SLOT = COMPOSE_OPTICAL_SAMPLER_BINDING - FRAMEBUFFER_SAMPLER_OFFSET;
constexpr uint32_t TAAU_REACTIVE_MASK_SLOT = TAAU_REACTIVE_MASK_BINDING - FRAMEBUFFER_SRV_OFFSET;
constexpr uint32_t CHECKERBOARD_REACTIVE_MASK_SLOT = CHECKERBOARD_REACTIVE_MASK_BINDING - FRAMEBUFFER_UAV_OFFSET;

// The size class of one union image: the engine's `GetFramebufSize` maps the generated flags onto
// the render size, the `(render + 1) / 2` half (FB_IMAGE_FLAGS_FRAMEBUF_FLAGS_FORCE_SIZE_1_2: the
// god-rays image 63), the `(render + 1) / 3` third (FB_IMAGE_FLAGS_FRAMEBUF_FLAGS_FORCE_SIZE_1_3:
// 101-104 and 111-116) and the upscaled size (FB_IMAGE_FLAGS_FRAMEBUF_FLAGS_UPSCALED_SIZE:
// 29, 119, 120) (Framebuffers.cpp:628-692).
enum class ComposeImageSize : uint8_t
{
    Render,
    Half,
    Third,
    Upscaled,
};

struct ComposeImage
{
    FramebufferImageIndex image;
    ComposeImageSize size;
};

// The union of the engine images the thirteen passes touch, deduplicated: 80 images, each wrapped
// once per slot and shared by the twelve framebuffer sets, so NVRHI's own UAV -> SRV -> UAV
// transitions on one wrap order the pass-to-pass hand-offs (the class comment's list). The first
// 27 entries are the A4.4 compose union; the rest are the chain's, both members of every `_PREV`
// role pair included (1, 4, 6, 8, 20, 24, 78, 80, 82, 84, 86, 92, 94, 96, 98, 100, 116, 120, 122),
// resolved through `Framebuffers::GetImageHandles(image, frameIndex)` which applies the engine's
// per-slot role swap (Framebuffers.cpp:33-53). Three entries are the god-rays hand-off: 63 GOD_RAYS
// (the trace's half-res storage image and the filter's sampled input), 64 GOD_RAYS_FILTERED (the
// filter's render-sized storage image, sampled by the final composition at raw 188) and 89
// Q2_GOD_RAYS_THROUGHPUT_DIST (the trace's sampled input). Only 64 is bound by a set of this module;
// the three are part of the union so the per-list announcement below names their resting state and
// the restore lists return the ones this module moves to it. The god-rays module owns their
// contents and has to leave them in GENERAL (see the class comment).
constexpr uint32_t COMPOSE_IMAGE_COUNT = 97;
constexpr ComposeImage COMPOSE_IMAGES[COMPOSE_IMAGE_COUNT] =
{
    { FB_IMAGE_INDEX_ALBEDO,                ComposeImageSize::Render }, //   0  framebufAlbedo           (adapter/gradient-reproj/atrous/PF)
    { FB_IMAGE_INDEX_ALBEDO_PREV,           ComposeImageSize::Render }, //   1  framebufAlbedo_Prev      (gradient-reproj SRV)
    { FB_IMAGE_INDEX_IS_SKY,                ComposeImageSize::Render }, //   2  framebufIsSky            (adapter/atrous SRV)
    { FB_IMAGE_INDEX_NORMAL,                ComposeImageSize::Render }, //   3  framebufNormal           (reproj/atrous UAV, adapter/temporal/PF SRV)
    { FB_IMAGE_INDEX_NORMAL_PREV,           ComposeImageSize::Render }, //   4  framebufNormal_Prev      (reproj/temporal SRV)
    { FB_IMAGE_INDEX_NORMAL_GEOMETRY,       ComposeImageSize::Render }, //   5  framebufNormalGeometry   (reproj/temporal/atrousLF/atrous SRV)
    { FB_IMAGE_INDEX_NORMAL_GEOMETRY_PREV,  ComposeImageSize::Render }, //   6  framebufNormalGeometry_Prev
    { FB_IMAGE_INDEX_METALLIC_ROUGHNESS,    ComposeImageSize::Render }, //   7  framebufMetallicRoughness (reproj UAV, adapter/temporal/atrous SRV)
    { FB_IMAGE_INDEX_METALLIC_ROUGHNESS_PREV, ComposeImageSize::Render }, // 8 framebufMetallicRoughness_Prev
    { FB_IMAGE_INDEX_DEPTH_GRAD,            ComposeImageSize::Render }, //  11  framebufDepthGrad        (temporal/atrousLF/atrous SRV)
    { FB_IMAGE_INDEX_MOTION,                ComposeImageSize::Render }, //  13  framebufMotion           (reproj/gradientImg/temporal/final SRV)
    { FB_IMAGE_INDEX_UNFILTERED_DIRECT,     ComposeImageSize::Render }, //  14  framebufUnfilteredDirect  (adapter/final SRV)
    { FB_IMAGE_INDEX_UNFILTERED_SPECULAR,   ComposeImageSize::Render }, //  15  framebufUnfilteredSpecular (adapter/final SRV)
    { FB_IMAGE_INDEX_UNFILTERED_INDIRECT_S_H_R, ComposeImageSize::Render }, // 16 framebufUnfilteredIndirectSH_R (adapter SRV; final UAV; written by the indirect pass)
    { FB_IMAGE_INDEX_UNFILTERED_INDIRECT_S_H_G, ComposeImageSize::Render }, // 17 framebufUnfilteredIndirectSH_G
    { FB_IMAGE_INDEX_UNFILTERED_INDIRECT_S_H_B, ComposeImageSize::Render }, // 18 framebufUnfilteredIndirectSH_B
    { FB_IMAGE_INDEX_SURFACE_POSITION,      ComposeImageSize::Render }, //  19  framebufSurfacePosition  (reproj UAV)
    { FB_IMAGE_INDEX_SURFACE_POSITION_PREV, ComposeImageSize::Render }, //  20  framebufSurfacePosition_Prev (reproj SRV)
    { FB_IMAGE_INDEX_VIEW_DIRECTION,        ComposeImageSize::Render }, //  23  framebufViewDirection    (reproj UAV)
    { FB_IMAGE_INDEX_VIEW_DIRECTION_PREV,   ComposeImageSize::Render }, //  24  framebufViewDirection_Prev (reproj SRV)
    { FB_IMAGE_INDEX_PRIMARY_TO_REFL_REFR,  ComposeImageSize::Render }, //  25  framebufPrimaryToReflRefr (final SRV)
    { FB_IMAGE_INDEX_THROUGHPUT,            ComposeImageSize::Render }, //  26  framebufThroughput       (reproj/adapter/temporal/atrous/interleave/checkerboard/final SRV)
    { FB_IMAGE_INDEX_PRE_FINAL,             ComposeImageSize::Render }, //  27  framebufPreFinal         (interleave UAV, histogram/checkerboard SRV)
    { FB_IMAGE_INDEX_FINAL,                 ComposeImageSize::Render }, //  28  framebufFinal            (checkerboard/final/TAAU UAV/SRV)
    { FB_IMAGE_INDEX_UPSCALED_PING,         ComposeImageSize::Upscaled }, // 29 framebufUpscaledPing    (TAAU UAV, present source)
    { FB_IMAGE_INDEX_MOTION_DLSS,           ComposeImageSize::Render }, //  31  framebufMotionDlss       (TAAU SRV; written by the primary)
    { FB_IMAGE_INDEX_ACID_FOG_R_T,          ComposeImageSize::Render }, //  59  framebufAcidFogRT        (checkerboard SRV)
    { FB_IMAGE_INDEX_ACID_FOG,              ComposeImageSize::Render }, //  60  framebufAcidFog          (checkerboard UAV, final SRV)
    { FB_IMAGE_INDEX_SCREEN_EMIS_R_T,       ComposeImageSize::Render }, //  61  framebufScreenEmisRT     (checkerboard SRV)
    { FB_IMAGE_INDEX_SCREEN_EMISSION,       ComposeImageSize::Render }, //  62  framebufScreenEmission   (checkerboard UAV, final SRV)
    { FB_IMAGE_INDEX_GOD_RAYS,              ComposeImageSize::Half },   //  63  framebufGodRays          (god-rays trace UAV, filter SRV)
    { FB_IMAGE_INDEX_GOD_RAYS_FILTERED,     ComposeImageSize::Render }, //  64  framebufGodRaysFiltered  (god-rays filter UAV, final SRV at raw 188)
    { FB_IMAGE_INDEX_BLOOM_INPUT,           ComposeImageSize::Render }, //  65  framebufBloomInput       (final UAV; bloom is off)
    { FB_IMAGE_INDEX_Q2_COLOR_L_F_S_H,      ComposeImageSize::Render }, //  73  framebufQ2ColorLF_SH     (adapter UAV, gradientImg/temporal SRV)
    { FB_IMAGE_INDEX_Q2_COLOR_L_F_C_O_C_G,  ComposeImageSize::Render }, //  75  framebufQ2ColorLF_COCG   (adapter UAV, temporal SRV)
    { FB_IMAGE_INDEX_Q2_COLOR_H_F,          ComposeImageSize::Render }, //  77  framebufQ2ColorHF        (adapter UAV, gradientImg/temporal SRV)
    { FB_IMAGE_INDEX_Q2_COLOR_H_F_PREV,     ComposeImageSize::Render }, //  78  framebufQ2ColorHF_Prev   (reproj SRV)
    { FB_IMAGE_INDEX_Q2_COLOR_SPEC,         ComposeImageSize::Render }, //  79  framebufQ2ColorSpec      (adapter UAV, gradientImg/temporal SRV)
    { FB_IMAGE_INDEX_Q2_COLOR_SPEC_PREV,    ComposeImageSize::Render }, //  80  framebufQ2ColorSpec_Prev (reproj SRV)
    { FB_IMAGE_INDEX_Q2_VIEW_DEPTH,         ComposeImageSize::Render }, //  81  framebufQ2ViewDepth      (reproj/temporal/atrousLF/atrous SRV)
    { FB_IMAGE_INDEX_Q2_VIEW_DEPTH_PREV,    ComposeImageSize::Render }, //  82  framebufQ2ViewDepth_Prev (reproj/temporal SRV)
    { FB_IMAGE_INDEX_Q2_BASE_COLOR,         ComposeImageSize::Render }, //  83  framebufQ2BaseColor      (reproj UAV)
    { FB_IMAGE_INDEX_Q2_BASE_COLOR_PREV,    ComposeImageSize::Render }, //  84  framebufQ2BaseColor_Prev (reproj SRV)
    { FB_IMAGE_INDEX_Q2_METALLIC,           ComposeImageSize::Render }, //  85  framebufQ2Metallic       (reproj UAV)
    { FB_IMAGE_INDEX_Q2_METALLIC_PREV,      ComposeImageSize::Render }, //  86  framebufQ2Metallic_Prev  (reproj SRV)
    { FB_IMAGE_INDEX_Q2_TRANSPARENT,        ComposeImageSize::Render }, //  88  framebufQ2Transparent    (adapter/atrous SRV)
    { FB_IMAGE_INDEX_Q2_GOD_RAYS_THROUGHPUT_DIST, ComposeImageSize::Render }, // 89 framebufQ2GodRaysThroughputDist (primary/Q2-reflrefr UAV, god-rays trace SRV)
    { FB_IMAGE_INDEX_Q2_FOG_ACCUM,          ComposeImageSize::Render }, //  90  framebufQ2FogAccum       (adapter/atrous SRV)
    { FB_IMAGE_INDEX_Q2_HIST_COLOR_L_F_S_H, ComposeImageSize::Render }, //  91  framebufQ2HistColorLF_SH (temporal UAV, atrous SRV)
    { FB_IMAGE_INDEX_Q2_HIST_COLOR_L_F_S_H_PREV, ComposeImageSize::Render }, // 92 framebufQ2HistColorLF_SH_Prev (gradientImg/temporal SRV)
    { FB_IMAGE_INDEX_Q2_HIST_COLOR_L_F_C_O_C_G, ComposeImageSize::Render }, // 93 framebufQ2HistColorLF_COCG (temporal UAV, atrous SRV)
    { FB_IMAGE_INDEX_Q2_HIST_COLOR_L_F_C_O_C_G_PREV, ComposeImageSize::Render }, // 94 framebufQ2HistColorLF_COCG_Prev (temporal SRV)
    { FB_IMAGE_INDEX_Q2_HIST_COLOR_H_F,     ComposeImageSize::Render }, //  95  framebufQ2HistColorHF    (atrous UAV)
    { FB_IMAGE_INDEX_Q2_HIST_COLOR_H_F_PREV, ComposeImageSize::Render }, //  96 framebufQ2HistColorHF_Prev (temporal SRV)
    { FB_IMAGE_INDEX_Q2_HIST_MOMENTS_H_F,   ComposeImageSize::Render }, //  97  framebufQ2HistMomentsHF  (temporal UAV, atrous SRV)
    { FB_IMAGE_INDEX_Q2_HIST_MOMENTS_H_F_PREV, ComposeImageSize::Render }, // 98 framebufQ2HistMomentsHF_Prev (temporal SRV)
    { FB_IMAGE_INDEX_Q2_FILTERED_SPEC,      ComposeImageSize::Render }, //  99  framebufQ2FilteredSpec   (temporal UAV)
    { FB_IMAGE_INDEX_Q2_FILTERED_SPEC_PREV, ComposeImageSize::Render }, // 100  framebufQ2FilteredSpec_Prev (temporal SRV)
    { FB_IMAGE_INDEX_Q2_ATROUS_PING_L_F_S_H, ComposeImageSize::Third }, // 101  framebufQ2AtrousPingLF_SH (temporal/atrousLF UAV, atrous SRV)
    { FB_IMAGE_INDEX_Q2_ATROUS_PONG_L_F_S_H, ComposeImageSize::Third }, // 102  framebufQ2AtrousPongLF_SH (atrousLF UAV)
    { FB_IMAGE_INDEX_Q2_ATROUS_PING_L_F_C_O_C_G, ComposeImageSize::Third }, // 103 framebufQ2AtrousPingLF_COCG
    { FB_IMAGE_INDEX_Q2_ATROUS_PONG_L_F_C_O_C_G, ComposeImageSize::Third }, // 104 framebufQ2AtrousPongLF_COCG
    { FB_IMAGE_INDEX_Q2_ATROUS_PING_H_F,    ComposeImageSize::Render }, // 105  framebufQ2AtrousPingHF   (temporal/atrous UAV)
    { FB_IMAGE_INDEX_Q2_ATROUS_PONG_H_F,    ComposeImageSize::Render }, // 106  framebufQ2AtrousPongHF
    { FB_IMAGE_INDEX_Q2_ATROUS_PING_SPEC,   ComposeImageSize::Render }, // 107  framebufQ2AtrousPingSpec
    { FB_IMAGE_INDEX_Q2_ATROUS_PONG_SPEC,   ComposeImageSize::Render }, // 108  framebufQ2AtrousPongSpec
    { FB_IMAGE_INDEX_Q2_ATROUS_PING_MOMENTS, ComposeImageSize::Render }, // 109 framebufQ2AtrousPingMoments
    { FB_IMAGE_INDEX_Q2_ATROUS_PONG_MOMENTS, ComposeImageSize::Render }, // 110 framebufQ2AtrousPongMoments
    { FB_IMAGE_INDEX_Q2_GRAD_L_F_PING,      ComposeImageSize::Third }, // 111  framebufQ2GradLFPing      (gradientImg/gradientAtrous UAV)
    { FB_IMAGE_INDEX_Q2_GRAD_L_F_PONG,      ComposeImageSize::Third }, // 112  framebufQ2GradLFPong      (gradientAtrous UAV, temporal SRV)
    { FB_IMAGE_INDEX_Q2_GRAD_H_F_SPEC_PING, ComposeImageSize::Third }, // 113  framebufQ2GradHFSpecPing  (reproj/gradientImg/gradientAtrous UAV)
    { FB_IMAGE_INDEX_Q2_GRAD_H_F_SPEC_PONG, ComposeImageSize::Third }, // 114  framebufQ2GradHFSpecPong  (gradientAtrous UAV, temporal SRV)
    { FB_IMAGE_INDEX_Q2_GRAD_SMPL_POS,      ComposeImageSize::Third }, // 115  framebufQ2GradSmplPos     (reproj UAV, gradientImg SRV, raygen read)
    { FB_IMAGE_INDEX_Q2_GRAD_SMPL_POS_PREV, ComposeImageSize::Third }, // 116  framebufQ2GradSmplPos_Prev (reproj SRV)
    { FB_IMAGE_INDEX_Q2_COLOR,              ComposeImageSize::Render }, // 117  framebufQ2Color           (adapter/atrous UAV, interleave SRV)
    { FB_IMAGE_INDEX_Q2_TAA_HISTORY,        ComposeImageSize::Upscaled }, // 119 framebufQ2TaaHistory    (TAAU UAV)
    { FB_IMAGE_INDEX_Q2_TAA_HISTORY_PREV,   ComposeImageSize::Upscaled }, // 120 framebufQ2TaaHistory_Prev (TAAU SRV + sampler)
    { FB_IMAGE_INDEX_Q2_RNG_SEED,           ComposeImageSize::Render }, // 121  framebufQ2RngSeed        (reproj UAV, raygen read)
    { FB_IMAGE_INDEX_Q2_RNG_SEED_PREV,      ComposeImageSize::Render }, // 122  framebufQ2RngSeed_Prev   (reproj SRV)
    { FB_IMAGE_INDEX_Q2_CLUSTER,            ComposeImageSize::Render },
    { FB_IMAGE_INDEX_Q2_CLUSTER_PREV,       ComposeImageSize::Render },
    { FB_IMAGE_INDEX_Q2_GLASS_FILTER,       ComposeImageSize::Render },
    { FB_IMAGE_INDEX_Q2_GLASS_REFLECTION,   ComposeImageSize::Render },
    { FB_IMAGE_INDEX_DEPTH_NDC,            ComposeImageSize::Render },
    { FB_IMAGE_INDEX_Q2_GLASS_FILTER_PREV, ComposeImageSize::Render },
    { FB_IMAGE_INDEX_Q2_GLASS_REFLECTION_PREV, ComposeImageSize::Render },
    { FB_IMAGE_INDEX_Q2_GLASS_HISTORY,     ComposeImageSize::Render },
    { FB_IMAGE_INDEX_Q2_GLASS_HISTORY_PREV, ComposeImageSize::Render },
{ FB_IMAGE_INDEX_Q2_PARTICLE_LAYER, ComposeImageSize::Render }, // 130  framebufQ2ParticleLayer (checkerboard SRV, refl/refr UAV)
    { FB_IMAGE_INDEX_Q2_HIST_MOMENTS_SPEC,       ComposeImageSize::Render }, //  37  framebufQ2HistMomentsSpec (temporal UAV)
    { FB_IMAGE_INDEX_Q2_HIST_MOMENTS_SPEC_PREV,  ComposeImageSize::Render }, //  38  framebufQ2HistMomentsSpec_Prev (temporal SRV)
    { FB_IMAGE_INDEX_UNFILTERED_INDIRECT_SPECULAR, ComposeImageSize::Render }, // 40 framebufUnfilteredIndirectSpecular (adapter/final SRV)
    { FB_IMAGE_INDEX_Q2_GRAD_SAVED_SURF_POS,     ComposeImageSize::Third },  //  39  framebufQ2GradSavedSurfPos (reproj UAV, gradImg SRV)
    { FB_IMAGE_INDEX_Q2_GRAD_SAVED_VIEW_DIR,     ComposeImageSize::Third },  //  41  framebufQ2GradSavedViewDir (reproj UAV, gradImg SRV)
    { FB_IMAGE_INDEX_Q2_SUBSURFACE,              ComposeImageSize::Render }, // 132  framebufQ2Subsurface (adapter/atrous/sssBlur SRV)
    { FB_IMAGE_INDEX_Q2_SSS_DIFFUSE,             ComposeImageSize::Render }, // 133  framebufQ2SssDiffuse (adapter/atrous UAV, sssBlur SRV)
    { FB_IMAGE_INDEX_Q2_SSS_TEMP,                ComposeImageSize::Render }, // 134  framebufQ2SssTemp (sssBlur UAV)
};

static_assert(COMPOSE_IMAGE_COUNT == 97,
              "the per-slot image arrays of RhiRtComposePass.h are sized 97 (COMPOSE_IMAGES)");

// One item of a pass's set 0: the engine image, the binding kind and whether the item is a sampler
// (only the TAAU history carries one). 'isUAV' selects both the layout item and the set item type;
// 'image' also carries the raw binding, through the generated array of the matching kind.
struct ComposeBinding
{
    FramebufferImageIndex image;
    bool isUAV;
    bool isSampler;
};

// CmQ2GradientReproject: 10 storage images and 15 sampled images (measured: exactly these 25
// bindings, all in set 0). The order is the reconnaissance's table order - the UAVs first, then the
// SRVs. The reproject reads the `_PREV` roles and writes the current ones for the checkerboard half
// the primary did not trace.
constexpr uint32_t GRADIENT_REPROJECT_BINDING_COUNT = 29;
constexpr ComposeBinding GRADIENT_REPROJECT_BINDINGS[GRADIENT_REPROJECT_BINDING_COUNT] =
{
    { FB_IMAGE_INDEX_NORMAL,               true, false }, //   3  framebufNormal
    { FB_IMAGE_INDEX_METALLIC_ROUGHNESS,   true, false }, //   7  framebufMetallicRoughness
    { FB_IMAGE_INDEX_SURFACE_POSITION,     true, false }, //  19  framebufSurfacePosition
    { FB_IMAGE_INDEX_VIEW_DIRECTION,       true, false }, //  23  framebufViewDirection
    { FB_IMAGE_INDEX_Q2_GRAD_SAVED_SURF_POS, true, false }, //  39  framebufQ2GradSavedSurfPos
    { FB_IMAGE_INDEX_Q2_GRAD_SAVED_VIEW_DIR, true, false }, //  41  framebufQ2GradSavedViewDir
    { FB_IMAGE_INDEX_Q2_BASE_COLOR,        true, false }, //  83  framebufQ2BaseColor
    { FB_IMAGE_INDEX_Q2_METALLIC,          true, false }, //  85  framebufQ2Metallic
    { FB_IMAGE_INDEX_Q2_GRAD_H_F_SPEC_PING, true, false }, // 113  framebufQ2GradHFSpecPing
    { FB_IMAGE_INDEX_Q2_GRAD_SMPL_POS,     true, false }, // 115  framebufQ2GradSmplPos
    { FB_IMAGE_INDEX_Q2_RNG_SEED,          true, false }, // 121  framebufQ2RngSeed
    { FB_IMAGE_INDEX_Q2_CLUSTER,           true, false },
    { FB_IMAGE_INDEX_ALBEDO,               false, false }, // 124  framebufAlbedo_Sampled
    { FB_IMAGE_INDEX_ALBEDO_PREV,          false, false }, // 125  framebufAlbedo_Prev_Sampled
    { FB_IMAGE_INDEX_NORMAL_PREV,          false, false }, // 128  framebufNormal_Prev_Sampled
    { FB_IMAGE_INDEX_NORMAL_GEOMETRY,      false, false }, // 129  framebufNormalGeometry_Sampled
    { FB_IMAGE_INDEX_NORMAL_GEOMETRY_PREV, false, false }, // 130  framebufNormalGeometry_Prev_Sampled
    { FB_IMAGE_INDEX_METALLIC_ROUGHNESS_PREV, false, false }, // 132 framebufMetallicRoughness_Prev_Sampled
    { FB_IMAGE_INDEX_MOTION,               false, false }, // 137  framebufMotion_Sampled
    { FB_IMAGE_INDEX_SURFACE_POSITION_PREV, false, false }, // 144 framebufSurfacePosition_Prev_Sampled
    { FB_IMAGE_INDEX_VIEW_DIRECTION_PREV,  false, false }, // 148  framebufViewDirection_Prev_Sampled
    { FB_IMAGE_INDEX_THROUGHPUT,           false, false }, // 150  framebufThroughput_Sampled
    { FB_IMAGE_INDEX_Q2_COLOR_H_F_PREV,    false, false }, // 202  framebufQ2ColorHF_Prev_Sampled
    { FB_IMAGE_INDEX_Q2_COLOR_SPEC_PREV,   false, false }, // 204  framebufQ2ColorSpec_Prev_Sampled
    { FB_IMAGE_INDEX_Q2_VIEW_DEPTH,        false, false }, // 205  framebufQ2ViewDepth_Sampled
    { FB_IMAGE_INDEX_Q2_VIEW_DEPTH_PREV,   false, false }, // 206  framebufQ2ViewDepth_Prev_Sampled
    { FB_IMAGE_INDEX_Q2_GRAD_SMPL_POS_PREV, false, false }, // 240 framebufQ2GradSmplPos_Prev_Sampled
    { FB_IMAGE_INDEX_Q2_RNG_SEED_PREV,     false, false }, // 246  framebufQ2RngSeed_Prev_Sampled
    { FB_IMAGE_INDEX_Q2_CLUSTER_PREV,      false, false },
};

// CmQ2Adapter: 8 storage images and 18 sampled images.
constexpr uint32_t ADAPTER_BINDING_COUNT = 26;
constexpr ComposeBinding ADAPTER_BINDINGS[ADAPTER_BINDING_COUNT] =
{
    { FB_IMAGE_INDEX_FINAL,                true, false }, //  28  framebufFinal (dry direct compose)
    { FB_IMAGE_INDEX_SCREEN_EMISSION,      true, false }, //  62  framebufScreenEmission (dry direct compose)
    { FB_IMAGE_INDEX_Q2_COLOR_L_F_S_H,     true, false }, //  73  framebufQ2ColorLF_SH
    { FB_IMAGE_INDEX_Q2_COLOR_L_F_C_O_C_G, true, false }, //  75  framebufQ2ColorLF_COCG
    { FB_IMAGE_INDEX_Q2_COLOR_H_F,         true, false }, //  77  framebufQ2ColorHF
    { FB_IMAGE_INDEX_Q2_COLOR_SPEC,        true, false }, //  79  framebufQ2ColorSpec
    { FB_IMAGE_INDEX_Q2_COLOR,             true, false }, // 117  framebufQ2Color
    { FB_IMAGE_INDEX_Q2_SSS_DIFFUSE,       true, false }, // 133  framebufQ2SssDiffuse
    { FB_IMAGE_INDEX_ALBEDO,               false, false }, // 124  framebufAlbedo_Sampled
    { FB_IMAGE_INDEX_IS_SKY,               false, false }, // 126  framebufIsSky_Sampled
    { FB_IMAGE_INDEX_NORMAL,               false, false }, // 127  framebufNormal_Sampled
    { FB_IMAGE_INDEX_METALLIC_ROUGHNESS,   false, false }, // 131  framebufMetallicRoughness_Sampled
    { FB_IMAGE_INDEX_UNFILTERED_DIRECT,    false, false }, // 138  framebufUnfilteredDirect_Sampled
    { FB_IMAGE_INDEX_UNFILTERED_SPECULAR,  false, false }, // 139  framebufUnfilteredSpecular_Sampled
    { FB_IMAGE_INDEX_UNFILTERED_INDIRECT_S_H_R, false, false }, // 140  framebufUnfilteredIndirectSH_R_Sampled
    { FB_IMAGE_INDEX_UNFILTERED_INDIRECT_S_H_G, false, false }, // 141  framebufUnfilteredIndirectSH_G_Sampled
    { FB_IMAGE_INDEX_UNFILTERED_INDIRECT_S_H_B, false, false }, // 142  framebufUnfilteredIndirectSH_B_Sampled
    { FB_IMAGE_INDEX_THROUGHPUT,           false, false }, // 150  framebufThroughput_Sampled
    { FB_IMAGE_INDEX_UNFILTERED_INDIRECT_SPECULAR, false, false }, // 172 framebufUnfilteredIndirectSpecular_Sampled
    { FB_IMAGE_INDEX_Q2_VIEW_DEPTH,        false, false }, // 205  framebufQ2ViewDepth_Sampled
    { FB_IMAGE_INDEX_Q2_TRANSPARENT,       false, false }, // 212  framebufQ2Transparent_Sampled
    { FB_IMAGE_INDEX_Q2_FOG_ACCUM,         false, false }, // 214  framebufQ2FogAccum_Sampled
    { FB_IMAGE_INDEX_Q2_GRAD_SMPL_POS,     false, false }, // 239  framebufQ2GradSmplPos_Sampled
    { FB_IMAGE_INDEX_Q2_SUBSURFACE,        false, false }, // 267  framebufQ2Subsurface_Sampled
    { FB_IMAGE_INDEX_SCREEN_EMIS_R_T,      false, false }, // 185  framebufScreenEmisRT_Sampled
    { FB_IMAGE_INDEX_VIEW_DIRECTION,       false, false }, // 147  framebufViewDirection_Sampled
};

// CmQ2GradientImg: 4 storage images and 8 sampled images. The A4.5 pair fix reads
// `framebufQ2GradHFSpecPing` through its storage image, so its sampled view (raw 237) is
// dead-stripped; restoring the gradient sample's current-frame normal & MR adds UAV writes for
// `framebufNormal` and `framebufMetallicRoughness` plus SRV reads for `framebufQ2BaseColor` and
// `framebufQ2Metallic` (12 items total).
constexpr uint32_t GRADIENT_IMG_BINDING_COUNT = 19;
constexpr ComposeBinding GRADIENT_IMG_BINDINGS[GRADIENT_IMG_BINDING_COUNT] =
{
    { FB_IMAGE_INDEX_NORMAL,                true, false }, //   3  framebufNormal
    { FB_IMAGE_INDEX_METALLIC_ROUGHNESS,    true, false }, //   7  framebufMetallicRoughness
    { FB_IMAGE_INDEX_SURFACE_POSITION,      true, false }, //  19  framebufSurfacePosition
    { FB_IMAGE_INDEX_VIEW_DIRECTION,        true, false }, //  23  framebufViewDirection
    { FB_IMAGE_INDEX_Q2_GRAD_L_F_PING,      true, false }, // 111  framebufQ2GradLFPing
    { FB_IMAGE_INDEX_Q2_GRAD_H_F_SPEC_PING, true, false }, // 113  framebufQ2GradHFSpecPing
    { FB_IMAGE_INDEX_MOTION,                false, false }, // 137  framebufMotion_Sampled
    { FB_IMAGE_INDEX_THROUGHPUT,            false, false }, // 150  framebufThroughput_Sampled
    { FB_IMAGE_INDEX_Q2_GRAD_SAVED_SURF_POS, false, false }, // 171  framebufQ2GradSavedSurfPos_Sampled
    { FB_IMAGE_INDEX_Q2_GRAD_SAVED_VIEW_DIR, false, false }, // 173  framebufQ2GradSavedViewDir_Sampled
    { FB_IMAGE_INDEX_Q2_COLOR_L_F_S_H,      false, false }, // 197  framebufQ2ColorLF_SH_Sampled
    { FB_IMAGE_INDEX_Q2_COLOR_H_F,          false, false }, // 201  framebufQ2ColorHF_Sampled
    { FB_IMAGE_INDEX_Q2_COLOR_SPEC,         false, false }, // 203  framebufQ2ColorSpec_Sampled
    { FB_IMAGE_INDEX_Q2_VIEW_DEPTH,         false, false }, // 205  framebufQ2ViewDepth_Sampled
    { FB_IMAGE_INDEX_Q2_VIEW_DEPTH_PREV,    false, false }, // 206  framebufQ2ViewDepth_Prev_Sampled
    { FB_IMAGE_INDEX_Q2_BASE_COLOR,         false, false }, // 207  framebufQ2BaseColor_Sampled
    { FB_IMAGE_INDEX_Q2_METALLIC,           false, false }, // 209  framebufQ2Metallic_Sampled
    { FB_IMAGE_INDEX_Q2_HIST_COLOR_L_F_S_H_PREV, false, false }, // 216 framebufQ2HistColorLF_SH_Prev_Sampled
    { FB_IMAGE_INDEX_Q2_GRAD_SMPL_POS,      false, false }, // 239  framebufQ2GradSmplPos_Sampled
};

// CmQ2GradientAtrous: 4 storage images and no sampled image; the A4.5 pair fix reads all four
// through their storage images, so the measured item count is 4 instead of the pre-fix 8. The
// iteration travels by the 4-byte push constant.
constexpr uint32_t GRADIENT_ATROUS_BINDING_COUNT = 4;
constexpr ComposeBinding GRADIENT_ATROUS_BINDINGS[GRADIENT_ATROUS_BINDING_COUNT] =
{
    { FB_IMAGE_INDEX_Q2_GRAD_L_F_PING,      true, false }, // 111  framebufQ2GradLFPing
    { FB_IMAGE_INDEX_Q2_GRAD_L_F_PONG,      true, false }, // 112  framebufQ2GradLFPong
    { FB_IMAGE_INDEX_Q2_GRAD_H_F_SPEC_PING, true, false }, // 113  framebufQ2GradHFSpecPing
    { FB_IMAGE_INDEX_Q2_GRAD_H_F_SPEC_PONG, true, false }, // 114  framebufQ2GradHFSpecPong
};

// CmQ2Temporal: 10 storage images and 27 sampled images; `[numthreads(15, 15, 1)]`. It reads the
// `_PREV` histories and writes the current ones plus the a-trous inputs.
constexpr uint32_t TEMPORAL_BINDING_COUNT = 39;
constexpr ComposeBinding TEMPORAL_BINDINGS[TEMPORAL_BINDING_COUNT] =
{
    { FB_IMAGE_INDEX_Q2_HIST_MOMENTS_SPEC,       true, false }, //  37  framebufQ2HistMomentsSpec
    { FB_IMAGE_INDEX_Q2_HIST_COLOR_L_F_S_H,      true, false }, //  91  framebufQ2HistColorLF_SH
    { FB_IMAGE_INDEX_Q2_HIST_COLOR_L_F_C_O_C_G,  true, false }, //  93  framebufQ2HistColorLF_COCG
    { FB_IMAGE_INDEX_Q2_HIST_MOMENTS_H_F,        true, false }, //  97  framebufQ2HistMomentsHF
    { FB_IMAGE_INDEX_Q2_FILTERED_SPEC,           true, false }, //  99  framebufQ2FilteredSpec
    { FB_IMAGE_INDEX_Q2_ATROUS_PING_L_F_S_H,     true, false }, // 101  framebufQ2AtrousPingLF_SH
    { FB_IMAGE_INDEX_Q2_ATROUS_PING_L_F_C_O_C_G, true, false }, // 103  framebufQ2AtrousPingLF_COCG
    { FB_IMAGE_INDEX_Q2_ATROUS_PING_H_F,         true, false }, // 105  framebufQ2AtrousPingHF
    { FB_IMAGE_INDEX_Q2_ATROUS_PING_SPEC,        true, false }, // 107  framebufQ2AtrousPingSpec
    { FB_IMAGE_INDEX_Q2_ATROUS_PING_MOMENTS,     true, false }, // 109  framebufQ2AtrousPingMoments
    { FB_IMAGE_INDEX_NORMAL,                     false, false }, // 127  framebufNormal_Sampled
    { FB_IMAGE_INDEX_NORMAL_PREV,                false, false }, // 128  framebufNormal_Prev_Sampled
    { FB_IMAGE_INDEX_NORMAL_GEOMETRY,            false, false }, // 129  framebufNormalGeometry_Sampled
    { FB_IMAGE_INDEX_NORMAL_GEOMETRY_PREV,       false, false }, // 130  framebufNormalGeometry_Prev_Sampled
    { FB_IMAGE_INDEX_METALLIC_ROUGHNESS,         false, false }, // 131  framebufMetallicRoughness_Sampled
    { FB_IMAGE_INDEX_METALLIC_ROUGHNESS_PREV,    false, false }, // 132  framebufMetallicRoughness_Prev_Sampled
    { FB_IMAGE_INDEX_DEPTH_GRAD,                 false, false }, // 135  framebufDepthGrad_Sampled
    { FB_IMAGE_INDEX_MOTION,                     false, false }, // 137  framebufMotion_Sampled
    { FB_IMAGE_INDEX_UNFILTERED_DIRECT,          false, false }, // 138  framebufUnfilteredDirect_Sampled
    { FB_IMAGE_INDEX_UNFILTERED_SPECULAR,        false, false }, // 139  framebufUnfilteredSpecular_Sampled
    { FB_IMAGE_INDEX_SURFACE_POSITION,           false, false }, // 143  framebufSurfacePosition_Sampled
    { FB_IMAGE_INDEX_SURFACE_POSITION_PREV,      false, false }, // 144  framebufSurfacePosition_Prev_Sampled
    { FB_IMAGE_INDEX_VIEW_DIRECTION,             false, false }, // 147  framebufViewDirection_Sampled
    { FB_IMAGE_INDEX_THROUGHPUT,                 false, false }, // 150  framebufThroughput_Sampled
    { FB_IMAGE_INDEX_Q2_HIST_MOMENTS_SPEC_PREV,  false, false }, // 170  framebufQ2HistMomentsSpec_Prev_Sampled
    { FB_IMAGE_INDEX_Q2_COLOR_L_F_S_H,           false, false }, // 197  framebufQ2ColorLF_SH_Sampled
    { FB_IMAGE_INDEX_Q2_COLOR_L_F_C_O_C_G,       false, false }, // 199  framebufQ2ColorLF_COCG_Sampled
    { FB_IMAGE_INDEX_Q2_COLOR_H_F,               false, false }, // 201  framebufQ2ColorHF_Sampled
    { FB_IMAGE_INDEX_Q2_COLOR_SPEC,              false, false }, // 203  framebufQ2ColorSpec_Sampled
    { FB_IMAGE_INDEX_Q2_VIEW_DEPTH,              false, false }, // 205  framebufQ2ViewDepth_Sampled
    { FB_IMAGE_INDEX_Q2_VIEW_DEPTH_PREV,         false, false }, // 206  framebufQ2ViewDepth_Prev_Sampled
    { FB_IMAGE_INDEX_Q2_HIST_COLOR_L_F_S_H_PREV, false, false }, // 216  framebufQ2HistColorLF_SH_Prev_Sampled
    { FB_IMAGE_INDEX_Q2_HIST_COLOR_L_F_C_O_C_G_PREV, false, false }, // 218 framebufQ2HistColorLF_COCG_Prev_Sampled
    { FB_IMAGE_INDEX_Q2_HIST_COLOR_H_F_PREV,     false, false }, // 220  framebufQ2HistColorHF_Prev_Sampled
    { FB_IMAGE_INDEX_Q2_HIST_MOMENTS_H_F_PREV,   false, false }, // 222  framebufQ2HistMomentsHF_Prev_Sampled
    { FB_IMAGE_INDEX_Q2_FILTERED_SPEC_PREV,      false, false }, // 224  framebufQ2FilteredSpec_Prev_Sampled
    { FB_IMAGE_INDEX_Q2_GRAD_L_F_PONG,           false, false }, // 236  framebufQ2GradLFPong_Sampled
    { FB_IMAGE_INDEX_Q2_GRAD_H_F_SPEC_PONG,      false, false }, // 238  framebufQ2GradHFSpecPong_Sampled
    { FB_IMAGE_INDEX_Q2_GRAD_SMPL_POS,           false, false }, // 239  framebufQ2GradSmplPos_Sampled
};

// CmQ2AtrousLF: 4 storage images and 4 sampled images; the A4.5 pair fix reads the ping/pong LF
// pair through its storage images, so the measured item count is 8 instead of the pre-fix 12. The
// same 4-byte push constant carries the iteration, dispatched at 1/3 resolution.
constexpr uint32_t ATROUS_LF_BINDING_COUNT = 8;
constexpr ComposeBinding ATROUS_LF_BINDINGS[ATROUS_LF_BINDING_COUNT] =
{
    { FB_IMAGE_INDEX_Q2_ATROUS_PING_L_F_S_H,     true, false }, // 101  framebufQ2AtrousPingLF_SH
    { FB_IMAGE_INDEX_Q2_ATROUS_PONG_L_F_S_H,     true, false }, // 102  framebufQ2AtrousPongLF_SH
    { FB_IMAGE_INDEX_Q2_ATROUS_PING_L_F_C_O_C_G, true, false }, // 103  framebufQ2AtrousPingLF_COCG
    { FB_IMAGE_INDEX_Q2_ATROUS_PONG_L_F_C_O_C_G, true, false }, // 104  framebufQ2AtrousPongLF_COCG
    { FB_IMAGE_INDEX_NORMAL_GEOMETRY,            false, false }, // 129  framebufNormalGeometry_Sampled
    { FB_IMAGE_INDEX_DEPTH_GRAD,                 false, false }, // 135  framebufDepthGrad_Sampled
    { FB_IMAGE_INDEX_SURFACE_POSITION,           false, false }, // 143  framebufSurfacePosition_Sampled
    { FB_IMAGE_INDEX_Q2_VIEW_DEPTH,              false, false }, // 205  framebufQ2ViewDepth_Sampled
};

// CmQ2Atrous: 8 storage images and 15 sampled images; the A4.5 pair fix reads the HF/SPEC/moments
// fields through their storage images, so the measured item count is 23 instead of the pre-fix 30.
// The iteration is the shader's specialization constant, so the module dispatches four
// specialized pipelines.
constexpr uint32_t ATROUS_BINDING_COUNT = 31;
constexpr ComposeBinding ATROUS_BINDINGS[ATROUS_BINDING_COUNT] =
{
    { FB_IMAGE_INDEX_FINAL,                      true, false }, //  28  framebufFinal (dry direct compose)
    { FB_IMAGE_INDEX_SCREEN_EMISSION,            true, false }, //  62  framebufScreenEmission (dry direct compose)
    { FB_IMAGE_INDEX_Q2_HIST_COLOR_H_F,          true, false }, //  95  framebufQ2HistColorHF
    { FB_IMAGE_INDEX_Q2_ATROUS_PING_H_F,         true, false }, // 105  framebufQ2AtrousPingHF
    { FB_IMAGE_INDEX_Q2_ATROUS_PONG_H_F,         true, false }, // 106  framebufQ2AtrousPongHF
    { FB_IMAGE_INDEX_Q2_ATROUS_PING_SPEC,        true, false }, // 107  framebufQ2AtrousPingSpec
    { FB_IMAGE_INDEX_Q2_ATROUS_PONG_SPEC,        true, false }, // 108  framebufQ2AtrousPongSpec
    { FB_IMAGE_INDEX_Q2_ATROUS_PING_MOMENTS,     true, false }, // 109  framebufQ2AtrousPingMoments
    { FB_IMAGE_INDEX_Q2_ATROUS_PONG_MOMENTS,     true, false }, // 110  framebufQ2AtrousPongMoments
    { FB_IMAGE_INDEX_Q2_COLOR,                   true, false }, // 117  framebufQ2Color (iteration 3 composite)
    { FB_IMAGE_INDEX_Q2_SSS_DIFFUSE,             true, false }, // 133  framebufQ2SssDiffuse (iteration 3 composite)
    { FB_IMAGE_INDEX_ALBEDO,                     false, false }, // 124  framebufAlbedo_Sampled
    { FB_IMAGE_INDEX_IS_SKY,                     false, false }, // 126  framebufIsSky_Sampled
    { FB_IMAGE_INDEX_NORMAL,                     false, false }, // 127  framebufNormal_Sampled
    { FB_IMAGE_INDEX_NORMAL_GEOMETRY,            false, false }, // 129  framebufNormalGeometry_Sampled
    { FB_IMAGE_INDEX_METALLIC_ROUGHNESS,         false, false }, // 131  framebufMetallicRoughness_Sampled
    { FB_IMAGE_INDEX_DEPTH_GRAD,                 false, false }, // 135  framebufDepthGrad_Sampled
    { FB_IMAGE_INDEX_SURFACE_POSITION,           false, false }, // 143  framebufSurfacePosition_Sampled
    { FB_IMAGE_INDEX_VIEW_DIRECTION,             false, false }, // 147  framebufViewDirection_Sampled
    { FB_IMAGE_INDEX_THROUGHPUT,                 false, false }, // 150  framebufThroughput_Sampled
    { FB_IMAGE_INDEX_Q2_VIEW_DEPTH,              false, false }, // 205  framebufQ2ViewDepth_Sampled
    { FB_IMAGE_INDEX_Q2_TRANSPARENT,             false, false }, // 212  framebufQ2Transparent_Sampled
    { FB_IMAGE_INDEX_Q2_FOG_ACCUM,               false, false }, // 214  framebufQ2FogAccum_Sampled
    { FB_IMAGE_INDEX_Q2_HIST_COLOR_L_F_S_H,      false, false }, // 215  framebufQ2HistColorLF_SH_Sampled
    { FB_IMAGE_INDEX_Q2_HIST_COLOR_L_F_C_O_C_G,  false, false }, // 217  framebufQ2HistColorLF_COCG_Sampled
    { FB_IMAGE_INDEX_Q2_HIST_MOMENTS_H_F,        false, false }, // 221  framebufQ2HistMomentsHF_Sampled
    { FB_IMAGE_INDEX_Q2_FILTERED_SPEC,           false, false }, // 223  framebufQ2FilteredSpec_Sampled
    { FB_IMAGE_INDEX_Q2_ATROUS_PING_L_F_S_H,     false, false }, // 225  framebufQ2AtrousPingLF_SH_Sampled
    { FB_IMAGE_INDEX_Q2_ATROUS_PING_L_F_C_O_C_G, false, false }, // 227  framebufQ2AtrousPingLF_COCG_Sampled
    { FB_IMAGE_INDEX_Q2_SUBSURFACE,              false, false }, // 267  framebufQ2Subsurface_Sampled
    { FB_IMAGE_INDEX_SCREEN_EMIS_R_T,            false, false }, // 185  framebufScreenEmisRT_Sampled
};

// CmQ2Interleave: 1 storage image and 2 sampled images.
constexpr uint32_t INTERLEAVE_BINDING_COUNT = 8;
constexpr ComposeBinding INTERLEAVE_BINDINGS[INTERLEAVE_BINDING_COUNT] =
{
    { FB_IMAGE_INDEX_PRE_FINAL, true, false }, //  27  framebufPreFinal
    { FB_IMAGE_INDEX_THROUGHPUT, false, false }, // 150  framebufThroughput_Sampled
    { FB_IMAGE_INDEX_Q2_COLOR,  false, false }, // 241  framebufQ2Color_Sampled
    { FB_IMAGE_INDEX_Q2_GLASS_FILTER, false, false },
    { FB_IMAGE_INDEX_Q2_GLASS_REFLECTION, true, false },
    { FB_IMAGE_INDEX_PRIMARY_TO_REFL_REFR, false, false },
    { FB_IMAGE_INDEX_SCREEN_EMIS_R_T, false, false },
    { FB_IMAGE_INDEX_GOD_RAYS_FILTERED, false, false },
};

// CmLuminanceHistogram: 1 sampled image and no storage image - the exposure histogram only reads
// the interleave's PRE_FINAL (the 128-bin `groupshared` histogram is private to the workgroup).
constexpr uint32_t HISTOGRAM_BINDING_COUNT = 1;
constexpr ComposeBinding HISTOGRAM_BINDINGS[HISTOGRAM_BINDING_COUNT] =
{
    { FB_IMAGE_INDEX_PRE_FINAL, false, false }, // 151  framebufPreFinal_Sampled
};

// CmCheckerboard: 5 storage images (including checkerboardReactiveMask) and 10 sampled images.
constexpr uint32_t CHECKERBOARD_BINDING_COUNT = 14;
constexpr ComposeBinding CHECKERBOARD_BINDINGS[CHECKERBOARD_BINDING_COUNT] =
{
    { FB_IMAGE_INDEX_FINAL,            true, false }, //  28  framebufFinal
    { FB_IMAGE_INDEX_ACID_FOG,         true, false }, //  60  framebufAcidFog
    { FB_IMAGE_INDEX_SCREEN_EMISSION,  true, false }, //  62  framebufScreenEmission
    { FB_IMAGE_INDEX_THROUGHPUT,       false, false }, // 150  framebufThroughput_Sampled
    { FB_IMAGE_INDEX_PRE_FINAL,        false, false }, // 151  framebufPreFinal_Sampled
    { FB_IMAGE_INDEX_ACID_FOG_R_T,     false, false }, // 183  framebufAcidFogRT_Sampled
    { FB_IMAGE_INDEX_SCREEN_EMIS_R_T,  false, false }, // 185  framebufScreenEmisRT_Sampled
    { FB_IMAGE_INDEX_Q2_GLASS_FILTER, false, false },
    { FB_IMAGE_INDEX_Q2_PARTICLE_LAYER, false, false },
    { FB_IMAGE_INDEX_DEPTH_NDC, true, false },
    { FB_IMAGE_INDEX_MOTION,           false, false }, // 137  framebufMotion_Sampled
    { FB_IMAGE_INDEX_MOTION_DLSS,      true, false },  //  31  framebufMotionDlss
    { FB_IMAGE_INDEX_Q2_COLOR,         false, false }, // 204  framebufQ2Color_Sampled
    { FB_IMAGE_INDEX_SURFACE_POSITION, false, false }, // 143  framebufSurfacePosition_Sampled
};

constexpr uint32_t PREPARE_HDR_BINDING_COUNT = 9;
constexpr ComposeBinding PREPARE_HDR_BINDINGS[PREPARE_HDR_BINDING_COUNT] =
{
    { FB_IMAGE_INDEX_FINAL,                 true, false },
    { FB_IMAGE_INDEX_BLOOM_INPUT,           true, false },
    { FB_IMAGE_INDEX_PRIMARY_TO_REFL_REFR,  false, false },
    { FB_IMAGE_INDEX_THROUGHPUT,            false, false },
    { FB_IMAGE_INDEX_SCREEN_EMISSION,       false, false },
    { FB_IMAGE_INDEX_GOD_RAYS_FILTERED,     false, false },
    { FB_IMAGE_INDEX_Q2_GLASS_FILTER,       false, false },
    { FB_IMAGE_INDEX_Q2_COLOR,              false, false },
    { FB_IMAGE_INDEX_SCREEN_EMIS_R_T,       false, false },
};

constexpr uint32_t PREPARE_HDR_FINAL_BINDING_COUNT = 11;
constexpr ComposeBinding PREPARE_HDR_FINAL_BINDINGS[PREPARE_HDR_FINAL_BINDING_COUNT] =
{
    { FB_IMAGE_INDEX_FINAL,                 true,  false },
    { FB_IMAGE_INDEX_PRIMARY_TO_REFL_REFR,  false, false },
    { FB_IMAGE_INDEX_THROUGHPUT,            false, false },
    { FB_IMAGE_INDEX_SCREEN_EMISSION,       false, false },
    { FB_IMAGE_INDEX_GOD_RAYS_FILTERED,     false, false },
    { FB_IMAGE_INDEX_Q2_COLOR,              false, false },
    { FB_IMAGE_INDEX_SCREEN_EMIS_R_T,       false, false },
    { FB_IMAGE_INDEX_ACID_FOG,              false, false },
    { FB_IMAGE_INDEX_ACID_FOG_R_T,          false, false },
    { FB_IMAGE_INDEX_DEPTH_WORLD,           false, false },
    { FB_IMAGE_INDEX_SURFACE_POSITION,      false, false },
};

constexpr uint32_t GLASS_BLUR_BINDING_COUNT = 10;
constexpr ComposeBinding GLASS_BLUR_BINDINGS[GLASS_BLUR_BINDING_COUNT] =
{
    { FB_IMAGE_INDEX_BLOOM_INPUT,     true, false },
    { FB_IMAGE_INDEX_PRE_FINAL,       true, false },
    { FB_IMAGE_INDEX_Q2_GLASS_FILTER, false, false },
    { FB_IMAGE_INDEX_Q2_GLASS_REFLECTION, false, false },
    { FB_IMAGE_INDEX_Q2_GLASS_FILTER_PREV, false, false },
    { FB_IMAGE_INDEX_Q2_GLASS_REFLECTION_PREV, false, false },
    { FB_IMAGE_INDEX_Q2_GLASS_HISTORY, true, false },
    { FB_IMAGE_INDEX_Q2_GLASS_HISTORY_PREV, false, false },
    { FB_IMAGE_INDEX_Q2_VIEW_DEPTH, false, false },
    { FB_IMAGE_INDEX_NORMAL_GEOMETRY, false, false },
};

constexpr uint32_t SSS_BLUR_BINDING_COUNT = 10;
constexpr ComposeBinding SSS_BLUR_BINDINGS[SSS_BLUR_BINDING_COUNT] =
{
    { FB_IMAGE_INDEX_PRE_FINAL,          true,  false },
    { FB_IMAGE_INDEX_Q2_SSS_TEMP,        true,  false },
    { FB_IMAGE_INDEX_Q2_SSS_DIFFUSE,     false, false },
    { FB_IMAGE_INDEX_Q2_SUBSURFACE,      false, false },
    { FB_IMAGE_INDEX_Q2_VIEW_DEPTH,      false, false },
    { FB_IMAGE_INDEX_ALBEDO,             false, false },
    { FB_IMAGE_INDEX_METALLIC_ROUGHNESS, false, false },
    { FB_IMAGE_INDEX_THROUGHPUT,         false, false },
    { FB_IMAGE_INDEX_Q2_TRANSPARENT,     false, false },
    { FB_IMAGE_INDEX_Q2_FOG_ACCUM,       false, false },
};

constexpr uint32_t PREPARE_FINAL_BINDING_COUNT = 23;
constexpr ComposeBinding PREPARE_FINAL_BINDINGS[PREPARE_FINAL_BINDING_COUNT] =
{
    { FB_IMAGE_INDEX_ALBEDO,               false, false }, // 124  framebufAlbedo_Sampled
    { FB_IMAGE_INDEX_NORMAL,               false, false }, // 127  framebufNormal_Sampled
    { FB_IMAGE_INDEX_DEPTH_WORLD,          false, false }, // 133  framebufDepthWorld_Sampled
    { FB_IMAGE_INDEX_SURFACE_POSITION,     false, false },
    { FB_IMAGE_INDEX_MOTION,               false, false }, // 137  framebufMotion_Sampled
    { FB_IMAGE_INDEX_UNFILTERED_DIRECT,    false, false }, // 138  framebufUnfilteredDirect_Sampled
    { FB_IMAGE_INDEX_UNFILTERED_SPECULAR,  false, false }, // 139  framebufUnfilteredSpecular_Sampled
    { FB_IMAGE_INDEX_PRIMARY_TO_REFL_REFR, false, false }, // 149  framebufPrimaryToReflRefr_Sampled
    { FB_IMAGE_INDEX_THROUGHPUT,           false, false }, // 150  framebufThroughput_Sampled
    { FB_IMAGE_INDEX_UNFILTERED_INDIRECT_SPECULAR, false, false }, // 172 framebufUnfilteredIndirectSpecular_Sampled
    { FB_IMAGE_INDEX_ACID_FOG,             false, false }, // 184  framebufAcidFog_Sampled
    { FB_IMAGE_INDEX_SCREEN_EMISSION,      false, false }, // 186  framebufScreenEmission_Sampled
    { FB_IMAGE_INDEX_GOD_RAYS_FILTERED,    false, false }, // 188  framebufGodRaysFiltered_Sampled
    { FB_IMAGE_INDEX_Q2_VIEW_DEPTH,        false, false }, // 205  framebufQ2ViewDepth_Sampled
    { FB_IMAGE_INDEX_Q2_GOD_RAYS_THROUGHPUT_DIST, false, false }, // 213 framebufQ2GodRaysThroughputDist_Sampled
    { FB_IMAGE_INDEX_UNFILTERED_INDIRECT_S_H_R, true, false }, //  16  framebufUnfilteredIndirectSH_R
    { FB_IMAGE_INDEX_UNFILTERED_INDIRECT_S_H_G, true, false }, //  17  framebufUnfilteredIndirectSH_G
    { FB_IMAGE_INDEX_UNFILTERED_INDIRECT_S_H_B, true, false }, //  18  framebufUnfilteredIndirectSH_B
    { FB_IMAGE_INDEX_FINAL,                true, false }, //  28  framebufFinal
    { FB_IMAGE_INDEX_BLOOM_INPUT,          false, false }, //  65  framebufBloomInput
    { FB_IMAGE_INDEX_Q2_FILTERED_SPEC,     false, false }, // 231  framebufQ2FilteredSpec_Sampled
    { FB_IMAGE_INDEX_Q2_GRAD_H_F_SPEC_PONG, false, false }, // 246  framebufQ2GradHFSpecPong_Sampled
    { FB_IMAGE_INDEX_Q2_GRAD_SMPL_POS,     false, false }, // 247  framebufQ2GradSmplPos_Sampled
};

// CmQ2TAAU: 2 storage images, 3 sampled images and the game's sampler for the history (image 120,
// raw 368). The dispatch runs over the upscaled size.
constexpr uint32_t TAAU_BINDING_COUNT = 6;
constexpr ComposeBinding TAAU_BINDINGS[TAAU_BINDING_COUNT] =
{
    { FB_IMAGE_INDEX_UPSCALED_PING,       true, false }, //  29  framebufUpscaledPing
    { FB_IMAGE_INDEX_Q2_TAA_HISTORY,      true, false }, // 119  framebufQ2TaaHistory
    { FB_IMAGE_INDEX_FINAL,               false, false }, // 152  framebufFinal_Sampled
    { FB_IMAGE_INDEX_MOTION_DLSS,         false, false }, // 155  framebufMotionDlss_Sampled
    { FB_IMAGE_INDEX_Q2_TAA_HISTORY_PREV, false, false }, // 244  framebufQ2TaaHistory_Prev_Sampled
    { FB_IMAGE_INDEX_Q2_TAA_HISTORY_PREV, false, true  }, // 368  framebufQ2TaaHistory_Prev_Sampler
};

// The engine raw binding of one entry: the storage-image array for the UAVs, the sampled array for
// the SRVs, the sampler array for the one sampler - the numbers the blobs' OpDecorate bindings
// carry.
uint32_t GetComposeRawBinding(const ComposeBinding &binding)
{
    if (binding.isSampler)
    {
        return ShFramebuffers_Sampler_Bindings[binding.image];
    }

    return binding.isUAV ? ShFramebuffers_Bindings[binding.image]
                         : ShFramebuffers_Sampled_Bindings[binding.image];
}

// The NVRHI slot of one entry under the module's set-0 offsets.
uint32_t GetComposeSlot(const ComposeBinding &binding)
{
    if (binding.isSampler)
    {
        return GetComposeRawBinding(binding) - FRAMEBUFFER_SAMPLER_OFFSET;
    }

    return binding.isUAV ? GetComposeRawBinding(binding) - FRAMEBUFFER_UAV_OFFSET
                         : GetComposeRawBinding(binding) - FRAMEBUFFER_SRV_OFFSET;
}

constexpr uint32_t COMPOSE_IMAGE_NONE = COMPOSE_IMAGE_COUNT;

// The union-table position of an engine image, or COMPOSE_IMAGE_NONE when the image is not part of
// the union (which the tables' static assertions rule out for every binding).
constexpr uint32_t FindComposeImage(FramebufferImageIndex image)
{
    if (image == FB_IMAGE_INDEX_DEPTH_WORLD)
    {
        image = FB_IMAGE_INDEX_Q2_VIEW_DEPTH;
    }
    for (uint32_t i = 0; i < COMPOSE_IMAGE_COUNT; i++)
    {
        if (COMPOSE_IMAGES[i].image == image)
        {
            return i;
        }
    }

    return COMPOSE_IMAGE_NONE;
}

// The extent the engine gives one union image at the passed resolution
// (`Framebuffers::GetFramebufSize`, Framebuffers.cpp:628-692); every wrap has to match it, because
// the shaders access the images at these sizes.
VkExtent2D GetComposeImageExtent(const Framebuffers &framebuffers,
                                 const ComposeImage &entry,
                                 uint32_t width, uint32_t height,
                                 uint32_t upscaledWidth, uint32_t upscaledHeight)
{
    if (framebuffers.IsLazyStubImage(entry.image))
    {
        return { 1u, 1u };
    }
    switch (entry.size)
    {
        case ComposeImageSize::Half:
            return {std::max(1u, (width + 1) / 2), std::max(1u, (height + 1) / 2)};

        case ComposeImageSize::Third:
            return {std::max(1u, (width + COMPOSE_STRATA_SIZE - 1u) / COMPOSE_STRATA_SIZE),
                    std::max(1u, (height + COMPOSE_STRATA_SIZE - 1u) / COMPOSE_STRATA_SIZE)};

        case ComposeImageSize::Upscaled:
            return {upscaledWidth, upscaledHeight};

        case ComposeImageSize::Render:
        default:
            return {width, height};
    }
}

// The twelve pass tables have to agree with the union table item by item: every engine-bound entry
// has to resolve to an image the module wraps. The static assertion below runs at compile time, so
// a hand-edited table cannot produce a half-filled binding set at run time.
constexpr bool ComposeTablesAreConsistent()
{
    const ComposeBinding *const tables[] =
    {
        GRADIENT_REPROJECT_BINDINGS,
        ADAPTER_BINDINGS,
        GRADIENT_IMG_BINDINGS,
        GRADIENT_ATROUS_BINDINGS,
        TEMPORAL_BINDINGS,
        ATROUS_LF_BINDINGS,
        ATROUS_BINDINGS,
        INTERLEAVE_BINDINGS,
        HISTOGRAM_BINDINGS,
        CHECKERBOARD_BINDINGS,
        PREPARE_HDR_BINDINGS,
        PREPARE_HDR_FINAL_BINDINGS,
        GLASS_BLUR_BINDINGS,
        SSS_BLUR_BINDINGS,
        PREPARE_FINAL_BINDINGS,
        TAAU_BINDINGS,
    };
    const uint32_t counts[] =
    {
        GRADIENT_REPROJECT_BINDING_COUNT,
        ADAPTER_BINDING_COUNT,
        GRADIENT_IMG_BINDING_COUNT,
        GRADIENT_ATROUS_BINDING_COUNT,
        TEMPORAL_BINDING_COUNT,
        ATROUS_LF_BINDING_COUNT,
        ATROUS_BINDING_COUNT,
        INTERLEAVE_BINDING_COUNT,
        HISTOGRAM_BINDING_COUNT,
        CHECKERBOARD_BINDING_COUNT,
        PREPARE_HDR_BINDING_COUNT,
        PREPARE_HDR_FINAL_BINDING_COUNT,
        GLASS_BLUR_BINDING_COUNT,
        SSS_BLUR_BINDING_COUNT,
        PREPARE_FINAL_BINDING_COUNT,
        TAAU_BINDING_COUNT,
    };

    static_assert(std::size(tables) == std::size(counts));
    for (uint32_t table = 0; table < std::size(tables); table++)
    {
        for (uint32_t i = 0; i < counts[table]; i++)
        {
            if (FindComposeImage(tables[table][i].image) == COMPOSE_IMAGE_NONE)
            {
                return false;
            }
        }
    }

    return true;
}

constexpr bool AreComposeImagesDistinct()
{
    for (uint32_t i = 0; i < COMPOSE_IMAGE_COUNT; i++)
    {
        for (uint32_t j = i + 1; j < COMPOSE_IMAGE_COUNT; j++)
        {
            if (COMPOSE_IMAGES[i].image == COMPOSE_IMAGES[j].image)
            {
                return false;
            }
        }
    }

    return true;
}

// The images whose last use on the list was a sampled read, per path, plus the god-rays hand-off.
// The pass that reads an image last decides its state: NVRHI moves every sampled image of a bound
// set to VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL (vulkan-resource-bindings.cpp:398-435) and
// applies the requirements of every binding item, used by the shader or not
// (vulkan-state-tracking.cpp:29-63). The engine leaves every framebuffer image in
// VK_IMAGE_LAYOUT_GENERAL (= UnorderedAccess) and the next frame's passes write or sample through
// their own wraps, so each entry point has to move its own sampled reads back to UnorderedAccess
// (the class comment's state discipline). An image bound only as a storage image ends in GENERAL
// already and is not listed.
//
// The unfiltered path is A4.4's 18-image list plus the three god-rays images below. The filtered
// path adds the images the ASVGF chain reads last: the `_PREV` histories and the reproject's
// sampled inputs, the temporal and a-trous SRVs, and the adapter's four channel UAVs (73/75/77/79),
// which the temporal pass reads as sampled images after the adapter wrote them as storage images.
// Both lists also carry the images the glass-blur pass samples when it runs (the glass filter, its
// prev/reflection roles and the glass history prev); the unfiltered one additionally carries the
// view-depth and normal-geometry images that pass samples, which the filtered chain already lists.
// The god-rays images are in both lists: 64 is sampled by the final composition in either path, so
// it is the image this module really moves to read-only and has to move back; 63/89 are bound by no
// compose set, and their requirement is a same-state UnorderedAccess barrier that names the
// god-rays module's hand-off (the class comment's contract), not a transition.
constexpr uint32_t COMPOSE_RESTORE_COUNT = 41;
constexpr FramebufferImageIndex COMPOSE_RESTORE_IMAGES[COMPOSE_RESTORE_COUNT] =
{
    FB_IMAGE_INDEX_SURFACE_POSITION,
    FB_IMAGE_INDEX_ALBEDO,
    FB_IMAGE_INDEX_IS_SKY,
    FB_IMAGE_INDEX_NORMAL,
    FB_IMAGE_INDEX_METALLIC_ROUGHNESS,
    FB_IMAGE_INDEX_DEPTH_WORLD,
    FB_IMAGE_INDEX_MOTION,
    FB_IMAGE_INDEX_UNFILTERED_DIRECT,
    FB_IMAGE_INDEX_UNFILTERED_SPECULAR,
    FB_IMAGE_INDEX_UNFILTERED_INDIRECT_S_H_R,
    FB_IMAGE_INDEX_UNFILTERED_INDIRECT_S_H_G,
    FB_IMAGE_INDEX_UNFILTERED_INDIRECT_S_H_B,
    FB_IMAGE_INDEX_UNFILTERED_INDIRECT_SPECULAR,
    FB_IMAGE_INDEX_PRIMARY_TO_REFL_REFR,
    FB_IMAGE_INDEX_THROUGHPUT,
    FB_IMAGE_INDEX_PRE_FINAL,
    FB_IMAGE_INDEX_ACID_FOG_R_T,
    FB_IMAGE_INDEX_ACID_FOG,
    FB_IMAGE_INDEX_SCREEN_EMIS_R_T,
    FB_IMAGE_INDEX_SCREEN_EMISSION,
    FB_IMAGE_INDEX_GOD_RAYS,
    FB_IMAGE_INDEX_GOD_RAYS_FILTERED,
    FB_IMAGE_INDEX_BLOOM_INPUT,
    FB_IMAGE_INDEX_Q2_TRANSPARENT,
    FB_IMAGE_INDEX_Q2_GOD_RAYS_THROUGHPUT_DIST,
    FB_IMAGE_INDEX_Q2_FOG_ACCUM,
    FB_IMAGE_INDEX_Q2_COLOR,
    FB_IMAGE_INDEX_Q2_GLASS_FILTER,
    FB_IMAGE_INDEX_Q2_GLASS_REFLECTION,
    FB_IMAGE_INDEX_Q2_GLASS_FILTER_PREV,
    FB_IMAGE_INDEX_Q2_GLASS_REFLECTION_PREV,
    FB_IMAGE_INDEX_Q2_GLASS_HISTORY_PREV,
    FB_IMAGE_INDEX_Q2_VIEW_DEPTH,
    FB_IMAGE_INDEX_NORMAL_GEOMETRY,
    FB_IMAGE_INDEX_Q2_PARTICLE_LAYER,
    FB_IMAGE_INDEX_Q2_GRAD_SMPL_POS,
    FB_IMAGE_INDEX_Q2_FILTERED_SPEC,
    FB_IMAGE_INDEX_Q2_GRAD_H_F_SPEC_PONG,
    FB_IMAGE_INDEX_Q2_SUBSURFACE,
    FB_IMAGE_INDEX_Q2_SSS_DIFFUSE,
    FB_IMAGE_INDEX_VIEW_DIRECTION,
};

constexpr uint32_t CHAIN_RESTORE_COUNT = 73;
constexpr FramebufferImageIndex CHAIN_RESTORE_IMAGES[CHAIN_RESTORE_COUNT] =
{
    FB_IMAGE_INDEX_SURFACE_POSITION,
    FB_IMAGE_INDEX_ALBEDO,
    FB_IMAGE_INDEX_ALBEDO_PREV,
    FB_IMAGE_INDEX_IS_SKY,
    FB_IMAGE_INDEX_NORMAL,
    FB_IMAGE_INDEX_NORMAL_PREV,
    FB_IMAGE_INDEX_NORMAL_GEOMETRY,
    FB_IMAGE_INDEX_NORMAL_GEOMETRY_PREV,
    FB_IMAGE_INDEX_METALLIC_ROUGHNESS,
    FB_IMAGE_INDEX_METALLIC_ROUGHNESS_PREV,
    FB_IMAGE_INDEX_DEPTH_WORLD,
    FB_IMAGE_INDEX_DEPTH_GRAD,
    FB_IMAGE_INDEX_MOTION,
    FB_IMAGE_INDEX_UNFILTERED_DIRECT,
    FB_IMAGE_INDEX_UNFILTERED_SPECULAR,
    FB_IMAGE_INDEX_UNFILTERED_INDIRECT_S_H_R,
    FB_IMAGE_INDEX_UNFILTERED_INDIRECT_S_H_G,
    FB_IMAGE_INDEX_UNFILTERED_INDIRECT_S_H_B,
    FB_IMAGE_INDEX_UNFILTERED_INDIRECT_SPECULAR,
    FB_IMAGE_INDEX_SURFACE_POSITION_PREV,
    FB_IMAGE_INDEX_VIEW_DIRECTION,
    FB_IMAGE_INDEX_VIEW_DIRECTION_PREV,
    FB_IMAGE_INDEX_PRIMARY_TO_REFL_REFR,
    FB_IMAGE_INDEX_THROUGHPUT,
    FB_IMAGE_INDEX_PRE_FINAL,
    FB_IMAGE_INDEX_ACID_FOG_R_T,
    FB_IMAGE_INDEX_ACID_FOG,
    FB_IMAGE_INDEX_SCREEN_EMIS_R_T,
    FB_IMAGE_INDEX_SCREEN_EMISSION,
    FB_IMAGE_INDEX_GOD_RAYS,
    FB_IMAGE_INDEX_GOD_RAYS_FILTERED,
    FB_IMAGE_INDEX_BLOOM_INPUT,
    FB_IMAGE_INDEX_Q2_COLOR_L_F_S_H,
    FB_IMAGE_INDEX_Q2_COLOR_L_F_C_O_C_G,
    FB_IMAGE_INDEX_Q2_COLOR_H_F,
    FB_IMAGE_INDEX_Q2_COLOR_H_F_PREV,
    FB_IMAGE_INDEX_Q2_COLOR_SPEC,
    FB_IMAGE_INDEX_Q2_COLOR_SPEC_PREV,
    FB_IMAGE_INDEX_Q2_VIEW_DEPTH,
    FB_IMAGE_INDEX_Q2_VIEW_DEPTH_PREV,
    FB_IMAGE_INDEX_Q2_BASE_COLOR,
    FB_IMAGE_INDEX_Q2_METALLIC,
    FB_IMAGE_INDEX_Q2_TRANSPARENT,
    FB_IMAGE_INDEX_Q2_GOD_RAYS_THROUGHPUT_DIST,
    FB_IMAGE_INDEX_Q2_FOG_ACCUM,
    FB_IMAGE_INDEX_Q2_HIST_COLOR_L_F_S_H,
    FB_IMAGE_INDEX_Q2_HIST_COLOR_L_F_S_H_PREV,
    FB_IMAGE_INDEX_Q2_HIST_COLOR_L_F_C_O_C_G,
    FB_IMAGE_INDEX_Q2_HIST_COLOR_L_F_C_O_C_G_PREV,
    FB_IMAGE_INDEX_Q2_HIST_COLOR_H_F_PREV,
    FB_IMAGE_INDEX_Q2_HIST_MOMENTS_H_F,
    FB_IMAGE_INDEX_Q2_HIST_MOMENTS_H_F_PREV,
    FB_IMAGE_INDEX_Q2_HIST_MOMENTS_SPEC_PREV,
    FB_IMAGE_INDEX_Q2_FILTERED_SPEC,
    FB_IMAGE_INDEX_Q2_FILTERED_SPEC_PREV,
    FB_IMAGE_INDEX_Q2_ATROUS_PING_L_F_S_H,
    FB_IMAGE_INDEX_Q2_ATROUS_PING_L_F_C_O_C_G,
    FB_IMAGE_INDEX_Q2_GRAD_L_F_PONG,
    FB_IMAGE_INDEX_Q2_GRAD_H_F_SPEC_PONG,
    FB_IMAGE_INDEX_Q2_GRAD_SMPL_POS,
    FB_IMAGE_INDEX_Q2_GRAD_SMPL_POS_PREV,
    FB_IMAGE_INDEX_Q2_COLOR,
    FB_IMAGE_INDEX_Q2_RNG_SEED_PREV,
    FB_IMAGE_INDEX_Q2_GLASS_FILTER,
    FB_IMAGE_INDEX_Q2_GLASS_REFLECTION,
    FB_IMAGE_INDEX_Q2_GLASS_FILTER_PREV,
    FB_IMAGE_INDEX_Q2_GLASS_REFLECTION_PREV,
    FB_IMAGE_INDEX_Q2_GLASS_HISTORY_PREV,
    FB_IMAGE_INDEX_Q2_PARTICLE_LAYER,
    FB_IMAGE_INDEX_Q2_GRAD_SAVED_SURF_POS,
    FB_IMAGE_INDEX_Q2_GRAD_SAVED_VIEW_DIR,
    FB_IMAGE_INDEX_Q2_SUBSURFACE,
    FB_IMAGE_INDEX_Q2_SSS_DIFFUSE,
};

// The reproject's sampled reads and the TAAU's: each call is self-contained, so it restores what it
// read even when a later call of the frame is skipped.
constexpr uint32_t GRADIENT_REPROJECT_RESTORE_COUNT = 17;
constexpr FramebufferImageIndex GRADIENT_REPROJECT_RESTORE_IMAGES[GRADIENT_REPROJECT_RESTORE_COUNT] =
{
    FB_IMAGE_INDEX_ALBEDO,
    FB_IMAGE_INDEX_ALBEDO_PREV,
    FB_IMAGE_INDEX_NORMAL_PREV,
    FB_IMAGE_INDEX_NORMAL_GEOMETRY,
    FB_IMAGE_INDEX_NORMAL_GEOMETRY_PREV,
    FB_IMAGE_INDEX_METALLIC_ROUGHNESS_PREV,
    FB_IMAGE_INDEX_MOTION,
    FB_IMAGE_INDEX_SURFACE_POSITION_PREV,
    FB_IMAGE_INDEX_VIEW_DIRECTION_PREV,
    FB_IMAGE_INDEX_THROUGHPUT,
    FB_IMAGE_INDEX_Q2_COLOR_H_F_PREV,
    FB_IMAGE_INDEX_Q2_COLOR_SPEC_PREV,
    FB_IMAGE_INDEX_Q2_VIEW_DEPTH,
    FB_IMAGE_INDEX_Q2_VIEW_DEPTH_PREV,
    FB_IMAGE_INDEX_Q2_GRAD_SMPL_POS_PREV,
    FB_IMAGE_INDEX_Q2_RNG_SEED_PREV,
    FB_IMAGE_INDEX_Q2_CLUSTER_PREV,
};

constexpr uint32_t TAAU_RESTORE_COUNT = 3;
constexpr FramebufferImageIndex TAAU_RESTORE_IMAGES[TAAU_RESTORE_COUNT] =
{
    FB_IMAGE_INDEX_FINAL,
    FB_IMAGE_INDEX_MOTION_DLSS,
    FB_IMAGE_INDEX_Q2_TAA_HISTORY_PREV,
};

// The images the raster-overlay callback's own announces claim as UnorderedAccess on its first use
// (RhiRasterOverlayPass::PrepareTarget): the compose half owns them up to the callback, and moves
// each back to GENERAL here so the announces tell the truth. FINAL, SCREEN_EMISSION and DEPTH_NDC
// rest in GENERAL after the checkerboard; the interleave reads 25 as a sampled image, so it is the
// one that really needs the transition, and the smoke and particle reads of the earlier chain
// passes are covered the same way. The glass mask is not here: the callback announces it as a
// ShaderResource and only samples it, so the compose leaves it in the read-only state the
// checkerboard left it in.
constexpr uint32_t RASTER_OVERLAY_HANDOFF_COUNT = 9;
constexpr FramebufferImageIndex RASTER_OVERLAY_HANDOFF_IMAGES[RASTER_OVERLAY_HANDOFF_COUNT] =
{
    FB_IMAGE_INDEX_FINAL,
    FB_IMAGE_INDEX_SCREEN_EMISSION,
    FB_IMAGE_INDEX_DEPTH_NDC,
    FB_IMAGE_INDEX_PRIMARY_TO_REFL_REFR,
    FB_IMAGE_INDEX_DEPTH_WORLD,
    FB_IMAGE_INDEX_Q2_ATROUS_PING_L_F_S_H,
    FB_IMAGE_INDEX_Q2_ATROUS_PING_L_F_C_O_C_G,
    FB_IMAGE_INDEX_Q2_ATROUS_PONG_H_F,
    FB_IMAGE_INDEX_PRE_FINAL,
};

// The images each iteration of an iterative pass writes, in the order the barrier requirement is
// queued after the dispatch. The last iteration is not listed: the next pass's set is a different
// object, so NVRHI re-applies its requirements by itself. The parity is the shader's: the gradient
// atrous and the LF atrous write the opposite ping of the field they read (even iterations write
// Pong); the HF atrous writes HistColorHF + PongSpec + PongMoments first, PingHF/Spec/Moments
// second, PongHF/Spec/Moments third and Q2_COLOR last (CmQ2GradientAtrous.comp.hlsl:144-162,
// CmQ2AtrousLF.comp.hlsl:295-313, CmQ2Atrous.comp.hlsl:305-330).
constexpr uint32_t GRADIENT_ATROUS_WRITE_COUNT = 2;
constexpr FramebufferImageIndex GRADIENT_ATROUS_WRITES[2][GRADIENT_ATROUS_WRITE_COUNT] =
{
    { FB_IMAGE_INDEX_Q2_GRAD_L_F_PONG, FB_IMAGE_INDEX_Q2_GRAD_H_F_SPEC_PONG },
    { FB_IMAGE_INDEX_Q2_GRAD_L_F_PING, FB_IMAGE_INDEX_Q2_GRAD_H_F_SPEC_PING },
};

constexpr uint32_t ATROUS_LF_WRITE_COUNT = 2;
constexpr FramebufferImageIndex ATROUS_LF_WRITES[2][ATROUS_LF_WRITE_COUNT] =
{
    { FB_IMAGE_INDEX_Q2_ATROUS_PONG_L_F_S_H, FB_IMAGE_INDEX_Q2_ATROUS_PONG_L_F_C_O_C_G },
    { FB_IMAGE_INDEX_Q2_ATROUS_PING_L_F_S_H, FB_IMAGE_INDEX_Q2_ATROUS_PING_L_F_C_O_C_G },
};

constexpr uint32_t ATROUS_WRITE_COUNT = 3;
constexpr FramebufferImageIndex ATROUS_WRITES[COMPUTE_SVGF_ATROUS_ITERATION_COUNT - 1][ATROUS_WRITE_COUNT] =
{
    { FB_IMAGE_INDEX_Q2_HIST_COLOR_H_F,   FB_IMAGE_INDEX_Q2_ATROUS_PONG_SPEC, FB_IMAGE_INDEX_Q2_ATROUS_PONG_MOMENTS },
    { FB_IMAGE_INDEX_Q2_ATROUS_PING_H_F,  FB_IMAGE_INDEX_Q2_ATROUS_PING_SPEC, FB_IMAGE_INDEX_Q2_ATROUS_PING_MOMENTS },
    { FB_IMAGE_INDEX_Q2_ATROUS_PONG_H_F,  FB_IMAGE_INDEX_Q2_ATROUS_PONG_SPEC, FB_IMAGE_INDEX_Q2_ATROUS_PONG_MOMENTS },
};

constexpr bool AreRestoreImagesWrapped()
{
    for (uint32_t i = 0; i < GRADIENT_REPROJECT_RESTORE_COUNT; i++)
    {
        if (FindComposeImage(GRADIENT_REPROJECT_RESTORE_IMAGES[i]) == COMPOSE_IMAGE_NONE)
        {
            return false;
        }
    }

    for (uint32_t i = 0; i < TAAU_RESTORE_COUNT; i++)
    {
        if (FindComposeImage(TAAU_RESTORE_IMAGES[i]) == COMPOSE_IMAGE_NONE)
        {
            return false;
        }
    }

    for (uint32_t i = 0; i < COMPOSE_RESTORE_COUNT; i++)
    {
        if (FindComposeImage(COMPOSE_RESTORE_IMAGES[i]) == COMPOSE_IMAGE_NONE)
        {
            return false;
        }
    }

    for (uint32_t i = 0; i < CHAIN_RESTORE_COUNT; i++)
    {
        if (FindComposeImage(CHAIN_RESTORE_IMAGES[i]) == COMPOSE_IMAGE_NONE)
        {
            return false;
        }
    }

    for (uint32_t i = 0; i < RASTER_OVERLAY_HANDOFF_COUNT; i++)
    {
        if (FindComposeImage(RASTER_OVERLAY_HANDOFF_IMAGES[i]) == COMPOSE_IMAGE_NONE)
        {
            return false;
        }
    }

    return true;
}

static_assert(ComposeTablesAreConsistent(),
              "every compose binding has to resolve to a union image");
static_assert(AreComposeImagesDistinct(), "the compose image union must not repeat an image");
static_assert(AreRestoreImagesWrapped(), "every restored image has to be in the compose image union");

constexpr bool ContainsImage(const FramebufferImageIndex *list, uint32_t count, FramebufferImageIndex img)
{
    for (uint32_t i = 0; i < count; i++)
    {
        if (list[i] == img)
        {
            return true;
        }
    }
    return false;
}

constexpr void ApplyPassStates(const ComposeBinding *bindings, uint32_t count,
                               int8_t (&state)[COMPOSE_IMAGE_COUNT])
{
    for (uint32_t i = 0; i < count; i++)
    {
        if (bindings[i].isSampler)
        {
            continue;
        }
        const uint32_t slot = FindComposeImage(bindings[i].image);
        state[slot] = bindings[i].isUAV ? 1 : 2;
    }
}

constexpr void ApplyOverlayHandoffStates(int8_t (&state)[COMPOSE_IMAGE_COUNT])
{
    for (uint32_t i = 0; i < RASTER_OVERLAY_HANDOFF_COUNT; i++)
    {
        const uint32_t slot = FindComposeImage(RASTER_OVERLAY_HANDOFF_IMAGES[i]);
        state[slot] = 1;
    }
}

constexpr bool AllReadOnlyStatesRestored(const int8_t (&state)[COMPOSE_IMAGE_COUNT],
                                         const FramebufferImageIndex *restore,
                                         uint32_t restoreCount)
{
    for (uint32_t i = 0; i < COMPOSE_IMAGE_COUNT; i++)
    {
        if (state[i] == 2 && !ContainsImage(restore, restoreCount, COMPOSE_IMAGES[i].image))
        {
            return false;
        }
    }
    return true;
}

constexpr bool SequenceRestoredBy(bool filtered, bool sssBlur, bool glassBlur,
                                  bool fuseAdapter, bool fusePrepareHdr,
                                  const FramebufferImageIndex *restore, uint32_t restoreCount)
{
    int8_t state[COMPOSE_IMAGE_COUNT] = {};
    if (!fuseAdapter)
    {
        ApplyPassStates(ADAPTER_BINDINGS, ADAPTER_BINDING_COUNT, state);
    }
    if (filtered)
    {
        ApplyPassStates(GRADIENT_IMG_BINDINGS, GRADIENT_IMG_BINDING_COUNT, state);
        ApplyPassStates(GRADIENT_ATROUS_BINDINGS, GRADIENT_ATROUS_BINDING_COUNT, state);
        ApplyPassStates(TEMPORAL_BINDINGS, TEMPORAL_BINDING_COUNT, state);
        ApplyPassStates(ATROUS_LF_BINDINGS, ATROUS_LF_BINDING_COUNT, state);
        ApplyPassStates(ATROUS_BINDINGS, ATROUS_BINDING_COUNT, state);
    }
    ApplyPassStates(INTERLEAVE_BINDINGS, INTERLEAVE_BINDING_COUNT, state);
    if (sssBlur)
    {
        ApplyPassStates(SSS_BLUR_BINDINGS, SSS_BLUR_BINDING_COUNT, state);
    }
    ApplyPassStates(HISTOGRAM_BINDINGS, HISTOGRAM_BINDING_COUNT, state);
    ApplyPassStates(CHECKERBOARD_BINDINGS, CHECKERBOARD_BINDING_COUNT, state);
    ApplyOverlayHandoffStates(state);
    if (fusePrepareHdr)
    {
        ApplyPassStates(PREPARE_HDR_FINAL_BINDINGS, PREPARE_HDR_FINAL_BINDING_COUNT, state);
    }
    else
    {
        ApplyPassStates(PREPARE_HDR_BINDINGS, PREPARE_HDR_BINDING_COUNT, state);
        if (glassBlur)
        {
            ApplyPassStates(GLASS_BLUR_BINDINGS, GLASS_BLUR_BINDING_COUNT, state);
        }
        ApplyPassStates(PREPARE_FINAL_BINDINGS, PREPARE_FINAL_BINDING_COUNT, state);
    }
    return AllReadOnlyStatesRestored(state, restore, restoreCount);
}

constexpr bool BindingReadOnlyCoveredBy(const ComposeBinding *bindings, uint32_t bindingCount,
                                        const FramebufferImageIndex *restore, uint32_t restoreCount)
{
    int8_t state[COMPOSE_IMAGE_COUNT] = {};
    ApplyPassStates(bindings, bindingCount, state);
    return AllReadOnlyStatesRestored(state, restore, restoreCount);
}

constexpr bool CoreComposeRestoreListsCovered()
{
    return SequenceRestoredBy(false, false, false, false, false, COMPOSE_RESTORE_IMAGES, COMPOSE_RESTORE_COUNT) &&
           SequenceRestoredBy(false, false, false, false, true,  COMPOSE_RESTORE_IMAGES, COMPOSE_RESTORE_COUNT) &&
           SequenceRestoredBy(false, false, true,  false, false, COMPOSE_RESTORE_IMAGES, COMPOSE_RESTORE_COUNT) &&
           SequenceRestoredBy(false, true,  false, false, false, COMPOSE_RESTORE_IMAGES, COMPOSE_RESTORE_COUNT) &&
           SequenceRestoredBy(false, true,  false, false, true,  COMPOSE_RESTORE_IMAGES, COMPOSE_RESTORE_COUNT) &&
           SequenceRestoredBy(false, true,  true,  false, false, COMPOSE_RESTORE_IMAGES, COMPOSE_RESTORE_COUNT) &&
           BindingReadOnlyCoveredBy(GRADIENT_REPROJECT_BINDINGS, GRADIENT_REPROJECT_BINDING_COUNT,
                                    GRADIENT_REPROJECT_RESTORE_IMAGES, GRADIENT_REPROJECT_RESTORE_COUNT) &&
           BindingReadOnlyCoveredBy(TAAU_BINDINGS, TAAU_BINDING_COUNT,
                                    TAAU_RESTORE_IMAGES, TAAU_RESTORE_COUNT);
}

constexpr bool ChainRestoreListsCovered()
{
    return SequenceRestoredBy(true,  false, false, false, false, CHAIN_RESTORE_IMAGES, CHAIN_RESTORE_COUNT) &&
           SequenceRestoredBy(true,  false, false, true,  true,  CHAIN_RESTORE_IMAGES, CHAIN_RESTORE_COUNT) &&
           SequenceRestoredBy(true,  false, true,  false, false, CHAIN_RESTORE_IMAGES, CHAIN_RESTORE_COUNT) &&
           SequenceRestoredBy(true,  false, true,  true,  false, CHAIN_RESTORE_IMAGES, CHAIN_RESTORE_COUNT) &&
           SequenceRestoredBy(true,  true,  false, false, false, CHAIN_RESTORE_IMAGES, CHAIN_RESTORE_COUNT) &&
           SequenceRestoredBy(true,  true,  false, true,  true,  CHAIN_RESTORE_IMAGES, CHAIN_RESTORE_COUNT) &&
           SequenceRestoredBy(true,  true,  true,  false, false, CHAIN_RESTORE_IMAGES, CHAIN_RESTORE_COUNT) &&
           SequenceRestoredBy(true,  true,  true,  true,  false, CHAIN_RESTORE_IMAGES, CHAIN_RESTORE_COUNT);
}

constexpr bool RestoreListsCoverSampledReads()
{
    return CoreComposeRestoreListsCovered() && ChainRestoreListsCovered();
}

static_assert(RestoreListsCoverSampledReads(),
              "every pass sequence must restore all images whose last binding is a sampled read");

// The union positions of the two images the present can sample (GetFinalTexture,
// GetUpscaledTexture).
constexpr uint32_t FINAL_IMAGE_SLOT = FindComposeImage(FB_IMAGE_INDEX_FINAL);
static_assert(FINAL_IMAGE_SLOT != COMPOSE_IMAGE_NONE, "FINAL has to be part of the compose image union");

constexpr uint32_t UPSCALED_IMAGE_SLOT = FindComposeImage(FB_IMAGE_INDEX_UPSCALED_PING);
static_assert(UPSCALED_IMAGE_SLOT != COMPOSE_IMAGE_NONE,
              "UPSCALED_PING has to be part of the compose image union");

constexpr uint32_t BLOOM_INPUT_IMAGE_SLOT = FindComposeImage(FB_IMAGE_INDEX_BLOOM_INPUT);

static_assert(BLOOM_INPUT_IMAGE_SLOT != COMPOSE_IMAGE_NONE,
              "BLOOM_INPUT has to be part of the compose image union");

// The exact set-0 layout of one pass: Compute visibility (the RT passes' AllRayTracing layouts have
// no Compute bit and the pinned backend would skip them for a compute pipeline,
// validation-device.cpp:1002-1003), one item per declared raw binding, the block's offsets.
nvrhi::BindingLayoutHandle CreateFramebufferLayout(nvrhi::IDevice *device,
                                                   const ComposeBinding *pBindings,
                                                   uint32_t count)
{
    nvrhi::BindingLayoutDesc desc;
    desc.visibility = nvrhi::ShaderType::Compute;
    desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                               .setShaderResourceOffset(FRAMEBUFFER_SRV_OFFSET)
                               .setUnorderedAccessViewOffset(FRAMEBUFFER_UAV_OFFSET)
                               .setSamplerOffset(FRAMEBUFFER_SAMPLER_OFFSET));

    for (uint32_t i = 0; i < count; i++)
    {
        if (pBindings[i].isSampler)
        {
            desc.addItem(nvrhi::BindingLayoutItem::Sampler(GetComposeSlot(pBindings[i])));
        }
        else
        {
            desc.addItem(pBindings[i].isUAV
                             ? nvrhi::BindingLayoutItem::Texture_UAV(GetComposeSlot(pBindings[i]))
                             : nvrhi::BindingLayoutItem::Texture_SRV(GetComposeSlot(pBindings[i])));
        }
    }

    return device->createBindingLayout(desc);
}

nvrhi::BindingLayoutHandle CreateCheckerboardLayout(nvrhi::IDevice *device)
{
    if (device == nullptr)
    {
        return nullptr;
    }

    nvrhi::BindingLayoutDesc desc;
    desc.visibility = nvrhi::ShaderType::Compute;
    desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                               .setShaderResourceOffset(FRAMEBUFFER_SRV_OFFSET)
                               .setUnorderedAccessViewOffset(FRAMEBUFFER_UAV_OFFSET)
                               .setSamplerOffset(FRAMEBUFFER_SAMPLER_OFFSET));

    for (uint32_t i = 0; i < CHECKERBOARD_BINDING_COUNT; i++)
    {
        desc.addItem(CHECKERBOARD_BINDINGS[i].isUAV
                         ? nvrhi::BindingLayoutItem::Texture_UAV(GetComposeSlot(CHECKERBOARD_BINDINGS[i]))
                         : nvrhi::BindingLayoutItem::Texture_SRV(GetComposeSlot(CHECKERBOARD_BINDINGS[i])));
    }

    desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(CHECKERBOARD_REACTIVE_MASK_SLOT));
    return device->createBindingLayout(desc);
}

nvrhi::BindingLayoutHandle CreatePrepareFinalLayout(nvrhi::IDevice *device)
{
    if (device == nullptr)
    {
        return nullptr;
    }

    nvrhi::BindingLayoutDesc desc;
    desc.visibility = nvrhi::ShaderType::Compute;
    desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                               .setShaderResourceOffset(FRAMEBUFFER_SRV_OFFSET)
                               .setUnorderedAccessViewOffset(FRAMEBUFFER_UAV_OFFSET)
                               .setSamplerOffset(FRAMEBUFFER_SAMPLER_OFFSET));

    for (uint32_t i = 0; i < PREPARE_FINAL_BINDING_COUNT; i++)
    {
        if (PREPARE_FINAL_BINDINGS[i].isSampler)
        {
            desc.addItem(nvrhi::BindingLayoutItem::Sampler(GetComposeSlot(PREPARE_FINAL_BINDINGS[i])));
        }
        else
        {
            desc.addItem(PREPARE_FINAL_BINDINGS[i].isUAV
                             ? nvrhi::BindingLayoutItem::Texture_UAV(GetComposeSlot(PREPARE_FINAL_BINDINGS[i]))
                             : nvrhi::BindingLayoutItem::Texture_SRV(GetComposeSlot(PREPARE_FINAL_BINDINGS[i])));
        }
    }

    desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(COMPOSE_BLOOM_RESULT_SLOT));
    desc.addItem(nvrhi::BindingLayoutItem::Sampler(COMPOSE_OPTICAL_SAMPLER_SLOT));

    return device->createBindingLayout(desc);
}

nvrhi::BindingLayoutHandle CreateTaauLayout(nvrhi::IDevice *device)
{
    if (device == nullptr)
    {
        return nullptr;
    }

    nvrhi::BindingLayoutDesc desc;
    desc.visibility = nvrhi::ShaderType::Compute;
    desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                               .setShaderResourceOffset(FRAMEBUFFER_SRV_OFFSET)
                               .setUnorderedAccessViewOffset(FRAMEBUFFER_UAV_OFFSET)
                               .setSamplerOffset(FRAMEBUFFER_SAMPLER_OFFSET));

    for (uint32_t i = 0; i < TAAU_BINDING_COUNT; i++)
    {
        if (TAAU_BINDINGS[i].isSampler)
        {
            desc.addItem(nvrhi::BindingLayoutItem::Sampler(GetComposeSlot(TAAU_BINDINGS[i])));
        }
        else
        {
            desc.addItem(TAAU_BINDINGS[i].isUAV
                             ? nvrhi::BindingLayoutItem::Texture_UAV(GetComposeSlot(TAAU_BINDINGS[i]))
                             : nvrhi::BindingLayoutItem::Texture_SRV(GetComposeSlot(TAAU_BINDINGS[i])));
        }
    }

    desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(TAAU_REACTIVE_MASK_SLOT));
    return device->createBindingLayout(desc);
}

// One compute pipeline over the pass's layouts, in descriptor-set order: the list order is the
// descriptor-set number the backend binds positionally (vulkan-resource-bindings.cpp:940-1019), so
// a pass's framebuffer set is first, the shared uniform set second, and the tonemapping, empty and
// volumetric sets follow where the pass declares them. The two push-constant pipelines add the
// module's push-constant layout last; no set is bound for it, which the pinned backend allows
// because the layout declares no descriptors (bindBindingSets walks the state's sets only,
// vulkan-resource-bindings.cpp:942-1019).
nvrhi::ComputePipelineHandle CreateComposePipeline(nvrhi::IDevice *device,
                                                   nvrhi::IShader *pShader,
                                                   std::initializer_list<nvrhi::IBindingLayout *> layouts)
{
    if (device == nullptr || pShader == nullptr || layouts.size() == 0)
    {
        return nullptr;
    }

    nvrhi::ComputePipelineDesc desc;
    desc.setComputeShader(pShader);

    for (nvrhi::IBindingLayout *pLayout : layouts)
    {
        if (pLayout == nullptr)
        {
            return nullptr;
        }

        desc.addBindingLayout(pLayout);
    }

    return rhi::createComputePipeline(device, desc, "RhiRtComposePass");
}

// The set over one exact layout. Every engine-bound entry takes the slot's wrap of that image; the
// sampler entry takes the module's TAAU history sampler. Returns null when an entry cannot be
// filled, which the module's static assertions make unreachable for the shipped tables.
nvrhi::BindingSetHandle CreateFramebufferSet(nvrhi::IDevice *device,
                                             const ComposeBinding *pBindings,
                                             uint32_t count,
                                             const nvrhi::TextureHandle *pEngineTextures,
                                             nvrhi::ISampler *pSampler,
                                             nvrhi::IBindingLayout *pLayout)
{
    if (device == nullptr || pLayout == nullptr)
    {
        return nullptr;
    }

    nvrhi::BindingSetDesc setDesc;

    for (uint32_t i = 0; i < count; i++)
    {
        if (pBindings[i].isSampler)
        {
            if (pSampler == nullptr)
            {
                return nullptr;
            }

            setDesc.addItem(nvrhi::BindingSetItem::Sampler(GetComposeSlot(pBindings[i]), pSampler));
            continue;
        }

        const uint32_t imageSlot = FindComposeImage(pBindings[i].image);
        nvrhi::ITexture *texture =
            imageSlot != COMPOSE_IMAGE_NONE ? pEngineTextures[imageSlot].Get() : nullptr;

        if (texture == nullptr)
        {
            return nullptr;
        }

        setDesc.addItem(pBindings[i].isUAV
                            ? nvrhi::BindingSetItem::Texture_UAV(GetComposeSlot(pBindings[i]), texture)
                            : nvrhi::BindingSetItem::Texture_SRV(GetComposeSlot(pBindings[i]), texture));
    }

    return device->createBindingSet(setDesc, pLayout);
}

nvrhi::BindingSetHandle CreateCheckerboardSet(nvrhi::IDevice *device,
                                              const nvrhi::TextureHandle *pEngineTextures,
                                              nvrhi::ITexture *pSplitReactiveTexture,
                                              nvrhi::IBindingLayout *pLayout)
{
    if (device == nullptr || pLayout == nullptr || pSplitReactiveTexture == nullptr)
    {
        return nullptr;
    }

    nvrhi::BindingSetDesc setDesc;

    for (uint32_t i = 0; i < CHECKERBOARD_BINDING_COUNT; i++)
    {
        const uint32_t imageSlot = FindComposeImage(CHECKERBOARD_BINDINGS[i].image);
        nvrhi::ITexture *texture =
            imageSlot != COMPOSE_IMAGE_NONE ? pEngineTextures[imageSlot].Get() : nullptr;

        if (texture == nullptr)
        {
            return nullptr;
        }

        setDesc.addItem(CHECKERBOARD_BINDINGS[i].isUAV
                            ? nvrhi::BindingSetItem::Texture_UAV(GetComposeSlot(CHECKERBOARD_BINDINGS[i]), texture)
                            : nvrhi::BindingSetItem::Texture_SRV(GetComposeSlot(CHECKERBOARD_BINDINGS[i]), texture));
    }

    setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(CHECKERBOARD_REACTIVE_MASK_SLOT, pSplitReactiveTexture));
    return device->createBindingSet(setDesc, pLayout);
}

nvrhi::BindingSetHandle CreatePrepareFinalSet(nvrhi::IDevice *device,
                                             const nvrhi::TextureHandle *pEngineTextures,
                                             nvrhi::ITexture *pBloomTexture,
                                             nvrhi::ISampler *pSampler,
                                             nvrhi::IBindingLayout *pLayout)
{
    if (device == nullptr || pLayout == nullptr || pBloomTexture == nullptr || pSampler == nullptr)
    {
        return nullptr;
    }

    nvrhi::BindingSetDesc setDesc;

    for (uint32_t i = 0; i < PREPARE_FINAL_BINDING_COUNT; i++)
    {
        if (PREPARE_FINAL_BINDINGS[i].isSampler)
        {
            setDesc.addItem(nvrhi::BindingSetItem::Sampler(GetComposeSlot(PREPARE_FINAL_BINDINGS[i]), pSampler));
            continue;
        }

        const uint32_t imageSlot = FindComposeImage(PREPARE_FINAL_BINDINGS[i].image);
        nvrhi::ITexture *texture =
            imageSlot != COMPOSE_IMAGE_NONE ? pEngineTextures[imageSlot].Get() : nullptr;

        if (texture == nullptr)
        {
            return nullptr;
        }

        setDesc.addItem(PREPARE_FINAL_BINDINGS[i].isUAV
                            ? nvrhi::BindingSetItem::Texture_UAV(GetComposeSlot(PREPARE_FINAL_BINDINGS[i]), texture)
                            : nvrhi::BindingSetItem::Texture_SRV(GetComposeSlot(PREPARE_FINAL_BINDINGS[i]), texture));
    }

    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(COMPOSE_BLOOM_RESULT_SLOT, pBloomTexture));
    setDesc.addItem(nvrhi::BindingSetItem::Sampler(COMPOSE_OPTICAL_SAMPLER_SLOT, pSampler));

    return device->createBindingSet(setDesc, pLayout);
}

nvrhi::BindingSetHandle CreateTaauSet(nvrhi::IDevice *device,
                                      const nvrhi::TextureHandle *pEngineTextures,
                                      nvrhi::ISampler *pTaauSampler,
                                      nvrhi::ITexture *pReactiveTexture,
                                      nvrhi::IBindingLayout *pLayout)
{
    if (device == nullptr || pLayout == nullptr || pTaauSampler == nullptr || pReactiveTexture == nullptr)
    {
        return nullptr;
    }

    nvrhi::BindingSetDesc setDesc;

    for (uint32_t i = 0; i < TAAU_BINDING_COUNT; i++)
    {
        if (TAAU_BINDINGS[i].isSampler)
        {
            setDesc.addItem(nvrhi::BindingSetItem::Sampler(GetComposeSlot(TAAU_BINDINGS[i]), pTaauSampler));
            continue;
        }

        const uint32_t imageSlot = FindComposeImage(TAAU_BINDINGS[i].image);
        nvrhi::ITexture *texture =
            imageSlot != COMPOSE_IMAGE_NONE ? pEngineTextures[imageSlot].Get() : nullptr;

        if (texture == nullptr)
        {
            return nullptr;
        }

        setDesc.addItem(TAAU_BINDINGS[i].isUAV
                            ? nvrhi::BindingSetItem::Texture_UAV(GetComposeSlot(TAAU_BINDINGS[i]), texture)
                            : nvrhi::BindingSetItem::Texture_SRV(GetComposeSlot(TAAU_BINDINGS[i]), texture));
    }

    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(TAAU_REACTIVE_MASK_SLOT, pReactiveTexture));
    return device->createBindingSet(setDesc, pLayout);
}

RhiBloomPass::Settings BuildBloomSettings(const QrPostEffectsBloomParams &params)
{
    RhiBloomPass::Settings settings;
    settings.intensity = params.intensity;
    settings.threshold = params.threshold;
    settings.knee = params.knee;
    settings.scatter = params.scatter;
    settings.radius = params.radius;
    settings.quality = params.quality;
    return settings;
}

float SanitizePositiveOrZero(float value)
{
    return (std::isfinite(value) && value > 0.0f) ? value : 0.0f;
}

float SanitizeClamped(float value, float minVal, float maxVal)
{
    if (!std::isfinite(value))
    {
        return minVal;
    }
    return std::clamp(value, minVal, maxVal);
}

float ComputeOpticalCaProgress(bool isCurrentlyActive,
                               uint32_t &transitionType,
                               float beginTime,
                               float duration,
                               float safeTime)
{
    const float elapsed = safeTime - beginTime;
    if (isCurrentlyActive)
    {
        return duration > 0.0f
            ? std::clamp(std::max(elapsed, 0.001f) / duration, 0.0f, 1.0f)
            : 1.0f;
    }

    if (transitionType == 1 && duration > 0.0f && elapsed >= 0.0f && elapsed < duration)
    {
        return 1.0f - std::clamp(std::max(elapsed, 0.001f) / duration, 0.0f, 1.0f);
    }

    transitionType = 0;
    return 0.0f;
}

struct OpticalControlPush
{
    float data[16] = {};
};
static_assert(sizeof(OpticalControlPush) == COMPOSE_OPTICAL_CONTROL_PUSH_SIZE);

OpticalControlPush BuildOpticalControlPush(const RhiRtComposePass::RenderInputs &inputs,
                                           float bloomStrength,
                                           bool hasBloom,
                                           float opticalCaStrength)
{
    OpticalControlPush push;
    push.data[0] = bloomStrength;
    push.data[1] = 0.0f;
    push.data[2] = hasBloom ? 1.0f : 0.0f;

    if (inputs.postEffectParams.pBloom != nullptr)
    {
        push.data[3] = SanitizePositiveOrZero(inputs.postEffectParams.pBloom->threshold);
    }

    if (const auto *feedback = inputs.postEffectParams.pGameplayFeedback)
    {
        push.data[4] = feedback->damage;
        push.data[5] = feedback->liquid;
        push.data[6] = feedback->aberration;
        push.data[8] = feedback->suit;
    }

    push.data[7] = SanitizeClamped(inputs.postEffectParams.localExposure, 0.0f, 1.0f);

    if (const auto *dof = inputs.postEffectParams.pNearDof)
    {
        push.data[9] = SanitizeClamped(dof->strength, 0.0f, 1.0f);
        push.data[10] = SanitizePositiveOrZero(dof->focusDistance);
        push.data[11] = SanitizeClamped(dof->maxRadius, 0.0f, 1024.0f);
    }

    push.data[12] = opticalCaStrength;
    push.data[13] = std::max(1.0f, SanitizeClamped(inputs.hdrDisplayPeakRatio, 1.0f, 128.0f));
    push.data[14] = 0.0f;
    push.data[15] = 0.0f;
    return push;
}

void LogMessage(const RhiRtComposePass::PrintFunction &print, const std::string &message)
{
    if (print != nullptr)
    {
        print(message.c_str());
    }
}

}

RhiRtComposePass::RhiRtComposePass() = default;

void RhiRtComposePass::SetBloomPass(RhiBloomPass *pBloom)
{
    bloomPass = pBloom;
}

void RhiRtComposePass::SetIdTech8GiPass(RhiIdTech8GiPass *pIdTech8Gi)
{
    idTech8GiPass = pIdTech8Gi;
}

void RhiRtComposePass::SetWaterCausticsPass(RhiWaterCausticsPass *pWaterCaustics)
{
    waterCausticsPass = pWaterCaustics;
}

void RhiRtComposePass::SetDistortionPass(RhiDistortionPass *pDistortion)
{
    distortionPass = pDistortion;
}

void RhiRtComposePass::ResetTargetHandles(Target &target)
{
    target.gradientReprojectSet = nullptr;
    target.adapterSet = nullptr;
    target.gradientImgSet = nullptr;
    target.gradientAtrousSet = nullptr;
    target.temporalSet = nullptr;
    target.atrousLfSet = nullptr;
    target.atrousSet = nullptr;
    target.interleaveSet = nullptr;
    target.histogramSet = nullptr;
    target.histogramFusedSet = nullptr;
    target.checkerboardSet = nullptr;
    target.checkerboardTilesSet = nullptr;
    target.checkerboardTilesBuffer = nullptr;
    target.prepareHdrSet = nullptr;
    target.prepareHdrFinalSet = nullptr;
    target.glassBlurSet = nullptr;
    target.sssBlurSet = nullptr;
    target.prepareFinalSet = nullptr;
    target.taauSet = nullptr;
    target.prepareFinalBloomTexture = nullptr;
    target.taauReactiveTexture = nullptr;
    target.splitReactiveTexture = nullptr;
    target.reactiveMaskCleared = false;

    for (nvrhi::TextureHandle &texture : target.engineTextures)
    {
        texture = nullptr;
    }

    target.uniformSet = nullptr;
    target.uniformBuffer = nullptr;
    std::memset(target.imageHandles, 0, sizeof(target.imageHandles));
    target.width = 0;
    target.height = 0;
    target.upscaledWidth = 0;
    target.upscaledHeight = 0;
}

RhiRtComposePass::~RhiRtComposePass()
{
    if (device != nullptr)
    {
        // The wraps reference engine images and buffers and the stand-ins are NVRHI resources; the
        // host destroys the pass while it can still idle the device (VulkanDevice does that before
        // the skeleton as well), so nothing has to go through a retire queue here.
        device->waitForIdle();
    }

    for (Target &target : targets)
    {
        ResetTargetHandles(target);
    }

    // The tonemapping wraps and their sets reference an engine buffer that outlives the pass; the
    // handles themselves are the module's.
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        tonemappingUavSets[i] = nullptr;
        tonemappingSrvSets[i] = nullptr;
        tonemappingBuffers[i] = nullptr;
    }
    ReleaseIndirectResources();

    volumetricSet = nullptr;
    emptySet = nullptr;
    volumetricDummySampler = nullptr;
    volumetricDummyTexture = nullptr;
    taauHistorySampler = nullptr;

    opticalDummySampler = nullptr;
    opticalDummyTexture = nullptr;
    giDiffuseDummyTexture = nullptr;
    opticalDummyCleared = false;
    giDiffuseDummyCleared = false;
    fallbackGiComposeSet = nullptr;
    fallbackGiComposeLayout = nullptr;
    fallbackWaterCausticsSet = nullptr;
    fallbackWaterCausticsLayout = nullptr;
    reactiveDummyTexture = nullptr;

    for (nvrhi::ComputePipelineHandle &pipeline : atrousPipelines)
    {
        pipeline = nullptr;
    }

    taauPipeline = nullptr;
    prepareHdrPipeline = nullptr;
    prepareHdrFinalPipeline = nullptr;
    glassBlurPipeline = nullptr;
    sssBlurPipeline = nullptr;
    prepareFinalPipeline = nullptr;
    checkerboardPipeline = nullptr;
    checkerboardTilesPipeline = nullptr;
    averagePipeline = nullptr;
    histogramPipeline = nullptr;
    interleavePipeline = nullptr;
    atrousLfPipeline = nullptr;
    temporalPipeline = nullptr;
    gradientAtrousPipeline = nullptr;
    gradientImgPipeline = nullptr;
    adapterPipeline = nullptr;
    gradientReprojectPipeline = nullptr;

    volumetricLayout = nullptr;
    emptyLayout = nullptr;
    tonemappingSrvLayout = nullptr;
    tonemappingUavLayout = nullptr;
    pushConstantLayout = nullptr;
    prepareFinalControlLayout = nullptr;
    uniformLayout = nullptr;
    taauFramebufferLayout = nullptr;
    prepareFinalFramebufferLayout = nullptr;
    prepareHdrFramebufferLayout = nullptr;
    prepareHdrFinalFramebufferLayout = nullptr;
    prepareHdrFinalRadianceLayout = nullptr;
    prepareHdrFinalControlLayout = nullptr;
    glassBlurFramebufferLayout = nullptr;
    sssBlurFramebufferLayout = nullptr;
    checkerboardFramebufferLayout = nullptr;
    checkerboardTilesInputLayout = nullptr;
    histogramFramebufferLayout = nullptr;
    interleaveFramebufferLayout = nullptr;
    atrousFramebufferLayout = nullptr;
    atrousLfFramebufferLayout = nullptr;
    temporalFramebufferLayout = nullptr;
    gradientAtrousFramebufferLayout = nullptr;
    gradientImgFramebufferLayout = nullptr;
    adapterFramebufferLayout = nullptr;
    gradientReprojectFramebufferLayout = nullptr;

    for (nvrhi::ShaderHandle &shader : atrousIterationShaders)
    {
        shader = nullptr;
    }

    taauShader = nullptr;
    prepareHdrShader = nullptr;
    prepareHdrFinalShader = nullptr;
    glassBlurShader = nullptr;
    sssBlurShader = nullptr;
    prepareFinalShader = nullptr;
    checkerboardShader = nullptr;
    checkerboardTilesShader = nullptr;
    averageShader = nullptr;
    histogramShader = nullptr;
    interleaveShader = nullptr;
    atrousShader = nullptr;
    atrousLfShader = nullptr;
    temporalShader = nullptr;
    gradientAtrousShader = nullptr;
    gradientImgShader = nullptr;
    adapterShader = nullptr;
    gradientReprojectShader = nullptr;
}

bool RhiRtComposePass::CreateComposeBindingLayouts()
{
    gradientReprojectFramebufferLayout =
        CreateFramebufferLayout(device, GRADIENT_REPROJECT_BINDINGS, GRADIENT_REPROJECT_BINDING_COUNT);
    adapterFramebufferLayout =
        CreateFramebufferLayout(device, ADAPTER_BINDINGS, ADAPTER_BINDING_COUNT);
    gradientImgFramebufferLayout =
        CreateFramebufferLayout(device, GRADIENT_IMG_BINDINGS, GRADIENT_IMG_BINDING_COUNT);
    gradientAtrousFramebufferLayout =
        CreateFramebufferLayout(device, GRADIENT_ATROUS_BINDINGS, GRADIENT_ATROUS_BINDING_COUNT);
    temporalFramebufferLayout =
        CreateFramebufferLayout(device, TEMPORAL_BINDINGS, TEMPORAL_BINDING_COUNT);
    atrousLfFramebufferLayout =
        CreateFramebufferLayout(device, ATROUS_LF_BINDINGS, ATROUS_LF_BINDING_COUNT);
    atrousFramebufferLayout =
        CreateFramebufferLayout(device, ATROUS_BINDINGS, ATROUS_BINDING_COUNT);
    interleaveFramebufferLayout =
        CreateFramebufferLayout(device, INTERLEAVE_BINDINGS, INTERLEAVE_BINDING_COUNT);
    histogramFramebufferLayout =
        CreateFramebufferLayout(device, HISTOGRAM_BINDINGS, HISTOGRAM_BINDING_COUNT);
    checkerboardFramebufferLayout = CreateCheckerboardLayout(device);
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setShaderResourceOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0));
        checkerboardTilesInputLayout = device->createBindingLayout(desc);
    }
    prepareHdrFramebufferLayout =
        CreateFramebufferLayout(device, PREPARE_HDR_BINDINGS, PREPARE_HDR_BINDING_COUNT);
    prepareHdrFinalFramebufferLayout =
        CreateFramebufferLayout(device, PREPARE_HDR_FINAL_BINDINGS, PREPARE_HDR_FINAL_BINDING_COUNT);
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setUnorderedAccessViewOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(0));
        prepareHdrFinalRadianceLayout = device->createBindingLayout(desc);
    }
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.addItem(nvrhi::BindingLayoutItem::PushConstants(0, PREPARE_HDR_FINAL_PUSH_SIZE));
        prepareHdrFinalControlLayout = device->createBindingLayout(desc);
    }
    glassBlurFramebufferLayout =
        CreateFramebufferLayout(device, GLASS_BLUR_BINDINGS, GLASS_BLUR_BINDING_COUNT);
    prepareFinalFramebufferLayout = CreatePrepareFinalLayout(device);
    taauFramebufferLayout = CreateTaauLayout(device);

    // Set 1 for all thirteen passes: the engine's global uniform at raw binding 0
    // (ShaderCommonHLSL.hlsli:104 spells it with BINDING_GLOBAL_UNIFORM and DESC_SET_GLOBAL_UNIFORM).
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setConstantBufferOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(BINDING_GLOBAL_UNIFORM));

        uniformLayout = device->createBindingLayout(desc);
    }

    // The two push-constant pipelines' last layout, and its only job is the 4-byte iteration index:
    // the pinned backend skips the item when it builds the Vulkan descriptor set layout and takes
    // the pipeline's single VkPushConstantRange from it (vulkan-resource-bindings.cpp:90-94,
    // :1110-1140), so the layout creates an empty descriptor set layout and no set is bound for it.
    // RhiSkyPass uses the same shape for its raster push constants (RhiSkyPass.cpp:408-421, :1516).
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.addItem(nvrhi::BindingLayoutItem::PushConstants(0, COMPOSE_ITERATION_PUSH_SIZE));

        pushConstantLayout = device->createBindingLayout(desc);
    }

    if (!CreateFallbackGiComposeLayout())
    {
        return false;
    }

    if (!CreateFallbackWaterCausticsLayout())
    {
        return false;
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.addItem(nvrhi::BindingLayoutItem::PushConstants(0, COMPOSE_OPTICAL_CONTROL_PUSH_SIZE));

        prepareFinalControlLayout = device->createBindingLayout(desc);
    }

    // Set 2 of the histogram and the average: the engine's tonemapping buffer as
    // `RWStructuredBuffer<ShTonemapping>` at raw binding 0 (measured: `OpDecorate %tonemapping
    // DescriptorSet 2 / Binding 0`, `type_RWStructuredBuffer_ShTonemapping`, no NonWritable).
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setUnorderedAccessViewOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(BINDING_LUM_HISTOGRAM));

        tonemappingUavLayout = device->createBindingLayout(desc);
    }

    // Set 2 of the final composition: the same buffer as a read-only
    // `StructuredBuffer<ShTonemapping>` (measured: `OpDecorate %tonemapping DescriptorSet 2 /
    // Binding 0`, `type_StructuredBuffer_ShTonemapping`, NonWritable on the member).
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setShaderResourceOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_LUM_HISTOGRAM));

        tonemappingSrvLayout = device->createBindingLayout(desc);
    }

    // The holes: the average declares no set 0 at all and the final composition's set 3 is the
    // LPM block the shipped blob does not reference (measured: no `DescriptorSet 3` decoration).
    // A real, zero-item layout keeps the positions of the uniform and tonemapping sets, and the
    // empty set below fills each position because the automatic-barrier pass dereferences every
    // entry (vulkan-state-tracking.cpp:105). Visibility still has to be set: the validation device
    // rejects a layout with visibility = None (validation-device.cpp:1340-1344).
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;

        emptyLayout = device->createBindingLayout(desc);
    }

    // The two push-constant pipelines' last layout, and its only job is the 4-byte iteration index:
    // the pinned backend skips the item when it builds the Vulkan descriptor set layout and takes
    // the pipeline's single VkPushConstantRange from it (vulkan-resource-bindings.cpp:90-94,
    // :1110-1140), so the layout creates an empty descriptor set layout and no set is bound for it.
    // RhiSkyPass uses the same shape for its raster push constants (RhiSkyPass.cpp:408-421, :1516).
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.addItem(nvrhi::BindingLayoutItem::PushConstants(0, COMPOSE_ITERATION_PUSH_SIZE));

        pushConstantLayout = device->createBindingLayout(desc);
    }

    return CreateFallbackGiComposeLayout() && CreatePrepareHdrIndirectLayout();
}

bool RhiRtComposePass::AllComposeLayoutsCreated() const
{
    const nvrhi::IBindingLayout *const layouts[] = {
        gradientReprojectFramebufferLayout.Get(),
        adapterFramebufferLayout.Get(),
        gradientImgFramebufferLayout.Get(),
        gradientAtrousFramebufferLayout.Get(),
        temporalFramebufferLayout.Get(),
        atrousLfFramebufferLayout.Get(),
        atrousFramebufferLayout.Get(),
        interleaveFramebufferLayout.Get(),
        histogramFramebufferLayout.Get(),
        checkerboardFramebufferLayout.Get(),
        checkerboardTilesInputLayout.Get(),
        prepareHdrFramebufferLayout.Get(),
        prepareHdrFinalFramebufferLayout.Get(),
        prepareHdrFinalRadianceLayout.Get(),
        prepareHdrFinalControlLayout.Get(),
        glassBlurFramebufferLayout.Get(),
        prepareFinalFramebufferLayout.Get(),
        taauFramebufferLayout.Get(),
        uniformLayout.Get(),
        pushConstantLayout.Get(),
        prepareFinalControlLayout.Get(),
        tonemappingUavLayout.Get(),
        tonemappingSrvLayout.Get(),
        emptyLayout.Get(),
        volumetricLayout.Get(),
    };
    for (const nvrhi::IBindingLayout *layout : layouts)
    {
        if (layout == nullptr)
        {
            return false;
        }
    }
    return true;
}

bool RhiRtComposePass::Create(nvrhi::IDevice *pDevice,
                              rhi::RhiFrameContext *pFrameContext,
                              const Tonemapping *pTonemapping,
                              const char *pShaderFolderPath,
                              PrintFunction pfnPrint)
{
    if (created)
    {
        return true;
    }

    device = pDevice;
    print = std::move(pfnPrint);
    shaderFolderPath = pShaderFolderPath != nullptr ? pShaderFolderPath : "";
    frameContext = pFrameContext;

    if (device == nullptr)
    {
        LogMessage(print, "Warning: RHI: the compose pass needs an RHI device");
        return false;
    }

    if (frameContext == nullptr || !frameContext->IsCreated())
    {
        LogMessage(print, "Warning: RHI: the compose pass needs the frame context of the RHI layer");
        return false;
    }

    // The engine tonemapping object is what the exposure chain writes and the final composition
    // reads; without it the module has no ShTonemapping buffer to bind and the chain would produce
    // the NaN the class comment warns about, so a missing object makes the pass unusable.
    if (pTonemapping == nullptr)
    {
        LogMessage(print, "Warning: RHI: the compose pass needs the engine tonemapping object");
        return false;
    }

    // The widest pipeline declares three binding layouts (the two push-constant iterations), so the
    // pinned NVRHI's binding-layout cap does not matter here and the module has no
    // `c_MaxBindingLayouts` guard: the RT passes' twelve-layout pipelines are the only users of
    // the raised cap (third_party/nvrhi-max-binding-layouts.patch).

    if (!LoadShader(ADAPTER_SHADER_FILE_NAME, nvrhi::ShaderType::Compute, adapterShader) ||
        !LoadShader(TEMPORAL_SHADER_FILE_NAME, nvrhi::ShaderType::Compute, temporalShader) ||
        !LoadShader(ATROUS_SHADER_FILE_NAME, nvrhi::ShaderType::Compute, atrousShader) ||
        !LoadShader(HISTOGRAM_SHADER_FILE_NAME, nvrhi::ShaderType::Compute, histogramShader) ||
        !LoadShader(AVERAGE_SHADER_FILE_NAME, nvrhi::ShaderType::Compute, averageShader) ||
        !LoadShader(CHECKERBOARD_SHADER_FILE_NAME, nvrhi::ShaderType::Compute, checkerboardShader) ||
        !LoadShader(PREPARE_HDR_SHADER_FILE_NAME, nvrhi::ShaderType::Compute, prepareHdrShader) ||
        !LoadShader(PREPARE_FINAL_SHADER_FILE_NAME, nvrhi::ShaderType::Compute, prepareFinalShader))
    {
        return false;
    }

    // The twelve exact set-0 layouts: 27, 17, 8, 4, 30, 7, 23, 3, 1, 7, 16 and 6 items, Compute
    // visibility, SRV offset 124, UAV offset 0 and sampler offset 248. A union layout or a shared
    // set would fail the exact-set rule (validation-device.cpp:1855-1871), and the primary pass's
    // AllRayTracing uniform layout would leave the compute stage undeclared, so each pass owns its
    // own layout handle here.
    if (!CreateComposeBindingLayouts())
    {
        return false;
    }

    // Set 4: the sampled volumetric volume at raw binding 1 and its sampler at raw binding 2
    // (measured: `OpDecorate %g_volumetric_Sampled DescriptorSet 4 / Binding 1`, `Texture3D<float4>`
    // rgba16f, and `%g_volumetric_Sampler` at raw 2). The sampler offset of 0 keeps the slot as the
    // raw binding. The read is dead at runtime (see the volumetric dummy below), so the module binds
    // a 1x1x1 dummy instead of the engine's 160x88x64 image.
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setShaderResourceOffset(0)
                                   .setSamplerOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(BINDING_VOLUMETRIC_SAMPLED));
        desc.addItem(nvrhi::BindingLayoutItem::Sampler(BINDING_VOLUMETRIC_SAMPLER));

        volumetricLayout = device->createBindingLayout(desc);
    }

    if (!AllComposeLayoutsCreated())
    {
        LogMessage(print, "Warning: RHI: failed to create a compose pass binding layout");
        return false;
    }

    // The module's bilinear-filter sampler for the TAAU history: `CmQ2TAAU.comp.hlsl` uses
    // the 9-tap bilinear-optimized Catmull-Rom filter (`Sample[1] = tc + w2 / Weight[1]`),
    // which relies on linear filtering between adjacent texels. Clamp on all axes matches
    // edge behavior (Framebuffers.cpp:198-217).
    {
        nvrhi::SamplerDesc samplerDesc;
        samplerDesc.setMinFilter(true);
        samplerDesc.setMagFilter(true);
        samplerDesc.setMipFilter(true);
        samplerDesc.setAllAddressModes(nvrhi::SamplerAddressMode::Clamp);

        taauHistorySampler = rhi::createSampler(device, samplerDesc, "RhiRtComposePass TAAU history sampler");

        if (taauHistorySampler == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the compose pass TAAU history sampler");
            return false;
        }
    }

    // The HF atrous is the only pass whose iteration is a specialization constant (`SpecId 0`,
    // measured). Four derived shaders over the one base module, one per iteration (the legacy
    // rewrites the same VkSpecializationInfo per pipeline, Q2Denoiser.cpp:214-239); the derived
    // handles keep a reference to the base, which owns the module (vulkan-shader.cpp:63-79), so the
    // module keeps all five alive.
    if (!CreateAtrousSpecializations())
    {
        return false;
    }

    nvrhi::IBindingLayout *const activeGiComposeLayout = GetActiveGiComposeLayout();
    nvrhi::IBindingLayout *const activeWaterCausticsLayout = GetActiveWaterCausticsLayout();

    adapterPipeline = CreateComposePipeline(device, adapterShader,
                                            { adapterFramebufferLayout, uniformLayout,
                                              activeGiComposeLayout, activeWaterCausticsLayout,
                                              pushConstantLayout });
    temporalPipeline = CreateComposePipeline(device, temporalShader,
                                             { temporalFramebufferLayout, uniformLayout, pushConstantLayout });

    for (uint32_t i = 0; i < COMPUTE_SVGF_ATROUS_ITERATION_COUNT; i++)
    {
        atrousPipelines[i] = CreateComposePipeline(device, atrousIterationShaders[i],
                                                   { atrousFramebufferLayout, uniformLayout,
                                                     activeGiComposeLayout, activeWaterCausticsLayout,
                                                     pushConstantLayout });
    }

    histogramPipeline = CreateComposePipeline(device, histogramShader,
                                              { histogramFramebufferLayout, uniformLayout,
                                                tonemappingUavLayout });
    averagePipeline = CreateComposePipeline(device, averageShader,
                                            { emptyLayout, uniformLayout, tonemappingUavLayout });
    checkerboardPipeline = CreateComposePipeline(device, checkerboardShader,
                                                 { checkerboardFramebufferLayout, uniformLayout,
                                                   pushConstantLayout });
    prepareHdrPipeline = CreateComposePipeline(device, prepareHdrShader,
                                               { prepareHdrFramebufferLayout, uniformLayout,
                                                 prepareHdrIndirectLayout, pushConstantLayout });
    prepareFinalPipeline = CreateComposePipeline(device, prepareFinalShader,
                                                 { prepareFinalFramebufferLayout, uniformLayout,
                                                   tonemappingSrvLayout, emptyLayout,
                                                   volumetricLayout, prepareFinalControlLayout });

    if (adapterPipeline == nullptr || temporalPipeline == nullptr ||
        histogramPipeline == nullptr || averagePipeline == nullptr ||
        checkerboardPipeline == nullptr || prepareHdrPipeline == nullptr ||
        prepareFinalPipeline == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create a compose pass compute pipeline");
        return false;
    }

    for (uint32_t i = 0; i < COMPUTE_SVGF_ATROUS_ITERATION_COUNT; i++)
    {
        if (atrousPipelines[i] == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create a compose pass HF atrous pipeline");
            return false;
        }
    }

    if (!WrapTonemappingBuffers(pTonemapping))
    {
        return false;
    }

    // The one real empty set the average's position 0 and the final composition's position 3 bind.
    // One set bound at two positions is legal Vulkan; the layouts are the same object.
    emptySet = device->createBindingSet(nvrhi::BindingSetDesc(), emptyLayout);
    if (emptySet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the compose pass empty binding set");
        return false;
    }

    if (!CreateDummyResources())
    {
        return false;
    }

    created = CreateSssBlurResources();
    return created;
}

bool RhiRtComposePass::CreateDummyResources()
{
    {
        nvrhi::TextureDesc desc;
        desc.dimension = nvrhi::TextureDimension::Texture3D;
        desc.width = 1;
        desc.height = 1;
        desc.depth = 1;
        desc.mipLevels = 1;
        desc.arraySize = 1;
        desc.format = nvrhi::Format::RGBA16_FLOAT;
        desc.isShaderResource = true;
        desc.isUAV = true;
        desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
        desc.keepInitialState = true;
        desc.debugName = "RhiRtComposePass volumetric dummy (1x1x1)";

        volumetricDummyTexture = rhi::createTexture(device, desc, desc.debugName);
        volumetricDummySampler =
            rhi::createEngineTextureSampler(device, "RhiRtComposePass volumetric dummy sampler");

        if (volumetricDummyTexture == nullptr || volumetricDummySampler == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the compose pass volumetric dummy");
            return false;
        }

        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(BINDING_VOLUMETRIC_SAMPLED,
                                                           volumetricDummyTexture));
        setDesc.addItem(nvrhi::BindingSetItem::Sampler(BINDING_VOLUMETRIC_SAMPLER,
                                                       volumetricDummySampler));

        volumetricSet = device->createBindingSet(setDesc, volumetricLayout);
        if (volumetricSet == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the compose pass volumetric binding set");
            return false;
        }
    }

    {
        nvrhi::TextureDesc desc;
        desc.dimension = nvrhi::TextureDimension::Texture2D;
        desc.width = 1;
        desc.height = 1;
        desc.depth = 1;
        desc.mipLevels = 1;
        desc.arraySize = 1;
        desc.format = nvrhi::Format::RGBA16_FLOAT;
        desc.isShaderResource = true;
        desc.isUAV = true;
        desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
        desc.keepInitialState = true;
        desc.debugName = "RhiRtComposePass optical dummy (1x1)";

        opticalDummyTexture = rhi::createTexture(device, desc, desc.debugName);

        nvrhi::SamplerDesc samplerDesc;
        samplerDesc.setMinFilter(true);
        samplerDesc.setMagFilter(true);
        samplerDesc.setMipFilter(false);
        samplerDesc.setAllAddressModes(nvrhi::SamplerAddressMode::Clamp);

        opticalDummySampler = rhi::createSampler(device, samplerDesc,
                                                 "RhiRtComposePass optical result sampler");

        if (opticalDummyTexture == nullptr || opticalDummySampler == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the compose pass optical dummy");
            return false;
        }

        nvrhi::TextureDesc giDiffDesc = desc;
        giDiffDesc.format = nvrhi::Format::R32_UINT;
        giDiffDesc.debugName = "RhiRtComposePass GI diffuse dummy (1x1)";
        giDiffuseDummyTexture = rhi::createTexture(device, giDiffDesc, giDiffDesc.debugName);
        if (giDiffuseDummyTexture == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the compose pass GI diffuse dummy");
            return false;
        }
        giDiffuseDummyCleared = false;

        if (!CreateFallbackGiComposeSet())
        {
            return false;
        }

        if (!CreateFallbackWaterCausticsSet())
        {
            return false;
        }
    }

    {
        nvrhi::TextureDesc desc;
        desc.dimension = nvrhi::TextureDimension::Texture2D;
        desc.width = 1;
        desc.height = 1;
        desc.depth = 1;
        desc.mipLevels = 1;
        desc.arraySize = 1;
        desc.format = nvrhi::Format::R8_UNORM;
        desc.isShaderResource = true;
        desc.isUAV = true;
        desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
        desc.keepInitialState = true;
        desc.debugName = "RhiRtComposePass reactive dummy (1x1)";

        reactiveDummyTexture = rhi::createTexture(device, desc, desc.debugName);

        if (reactiveDummyTexture == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the compose pass reactive dummy");
            return false;
        }
    }

    return true;
}

bool RhiRtComposePass::CreateFallbackGiComposeLayout()
{
    nvrhi::BindingLayoutDesc desc;
    desc.visibility = nvrhi::ShaderType::Compute;
    desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setShaderResourceOffset(0));
    for (uint32_t b = 0; b < 3; b++)
    {
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(b));
    }
    fallbackGiComposeLayout = device->createBindingLayout(desc);
    if (fallbackGiComposeLayout == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the compose fallback GI binding layout");
        return false;
    }
    return true;
}

bool RhiRtComposePass::CreateFallbackGiComposeSet()
{
    nvrhi::BindingSetDesc giFallbackDesc;
    giFallbackDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, giDiffuseDummyTexture));
    giFallbackDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(1, opticalDummyTexture));
    giFallbackDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(2, opticalDummyTexture));
    fallbackGiComposeSet = device->createBindingSet(giFallbackDesc, fallbackGiComposeLayout);
    if (fallbackGiComposeSet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the compose fallback GI binding set");
        return false;
    }
    return true;
}

bool RhiRtComposePass::CreateFallbackWaterCausticsLayout()
{
    nvrhi::BindingLayoutDesc desc;
    desc.visibility = nvrhi::ShaderType::Compute;
    desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setShaderResourceOffset(0));
    desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(0));
    fallbackWaterCausticsLayout = device->createBindingLayout(desc);
    if (fallbackWaterCausticsLayout == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the compose fallback water caustics binding layout");
        return false;
    }
    return true;
}

bool RhiRtComposePass::CreateFallbackWaterCausticsSet()
{
    nvrhi::BindingSetDesc desc;
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, opticalDummyTexture));
    fallbackWaterCausticsSet = device->createBindingSet(desc, fallbackWaterCausticsLayout);
    if (fallbackWaterCausticsSet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the compose fallback water caustics binding set");
        return false;
    }
    return true;
}

bool RhiRtComposePass::WrapTonemappingBuffers(const Tonemapping *pTonemapping)
{
    // The engine's per-slot `ShTonemapping` buffers as module-owned native wraps, and the two sets
    // over each. What the wrap has to declare, measured in the pinned NVRHI:
    //  - `structStride != 0` for either structured kind (validation-device.cpp:1693-1699), which the
    //    backend also asserts when the set is created (vulkan-resource-bindings.cpp:535-536);
    //  - `canHaveUAVs` for the StructuredBuffer_UAV of the exposure pair
    //    (validation-device.cpp:1709-1713);
    //  - `initialState = UnorderedAccess` with `keepInitialState = true`: the exposure pair writes
    //    the buffer on every list and the final composition reads it later in the same list, so the
    //    slot starts in the state the first UAV binding requires. A buffer has no image layout, so
    //    the choice only decides the direction of the memory-dependency barriers; the raster mode's
    //    separate SRV wrap (NvrhiFrameSkeleton::PrepareWorld) is never alive at the same time.
    // The engine buffer is created once in the Tonemapping constructor and `OnShaderReload` only
    // rebuilds its pipelines, so the wraps and the sets never have to follow a handle change.
    const uint32_t elementSize = pTonemapping->GetElementSize();

    if (elementSize == 0)
    {
        LogMessage(print, "Warning: RHI: the engine tonemapping buffer has no element size");
        return false;
    }

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        const uint64_t bufferHandle =
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(pTonemapping->GetBuffer(i)));

        if (bufferHandle == 0)
        {
            LogMessage(print, "Warning: RHI: the engine tonemapping buffer is null");
            return false;
        }

        nvrhi::BufferDesc desc;
        desc.byteSize = elementSize;
        desc.structStride = elementSize;
        desc.canHaveUAVs = true;
        desc.initialState = nvrhi::ResourceStates::UnorderedAccess;
        desc.keepInitialState = true;
        desc.debugName = "RhiRtComposePass tonemapping wrap " + std::to_string(i);

        tonemappingBuffers[i] = device->createHandleForNativeBuffer(
            nvrhi::ObjectTypes::VK_Buffer, nvrhi::Object(bufferHandle), desc);

        if (tonemappingBuffers[i] == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to wrap the engine tonemapping buffer");
            return false;
        }

        nvrhi::BindingSetDesc uavSetDesc;
        uavSetDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(
            BINDING_LUM_HISTOGRAM, tonemappingBuffers[i]));
        tonemappingUavSets[i] = device->createBindingSet(uavSetDesc, tonemappingUavLayout);

        nvrhi::BindingSetDesc srvSetDesc;
        srvSetDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(
            BINDING_LUM_HISTOGRAM, tonemappingBuffers[i]));
        tonemappingSrvSets[i] = device->createBindingSet(srvSetDesc, tonemappingSrvLayout);

        if (tonemappingUavSets[i] == nullptr || tonemappingSrvSets[i] == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create a compose pass tonemapping binding set");
            return false;
        }
    }

    return true;
}

nvrhi::IBindingLayout *RhiRtComposePass::GetActiveGiComposeLayout() const
{
    if (idTech8GiPass != nullptr && idTech8GiPass->GetComposeBindingLayout() != nullptr)
    {
        return idTech8GiPass->GetComposeBindingLayout();
    }
    return fallbackGiComposeLayout.Get();
}

nvrhi::IBindingSet *RhiRtComposePass::GetGiComposeSetForFrame(uint32_t frameIndex) const
{
    if (idTech8GiPass != nullptr && idTech8GiPass->IsCreated())
    {
        nvrhi::BindingSetHandle set = idTech8GiPass->GetComposeBindingSet(frameIndex);
        if (set != nullptr)
        {
            return set.Get();
        }
    }
    return fallbackGiComposeSet.Get();
}

nvrhi::IBindingLayout *RhiRtComposePass::GetActiveWaterCausticsLayout() const
{
    if (waterCausticsPass != nullptr && waterCausticsPass->GetComposeBindingLayout() != nullptr)
    {
        return waterCausticsPass->GetComposeBindingLayout().Get();
    }
    return fallbackWaterCausticsLayout.Get();
}

nvrhi::IBindingSet *RhiRtComposePass::GetWaterCausticsSetForFrame(uint32_t frameIndex) const
{
    if (waterCausticsPass != nullptr && waterCausticsPass->IsCreated())
    {
        nvrhi::BindingSetHandle set = waterCausticsPass->GetComposeBindingSet(frameIndex);
        if (set != nullptr)
        {
            return set.Get();
        }
    }
    return fallbackWaterCausticsSet.Get();
}

void RhiRtComposePass::RecordExposurePasses(const RenderInputs &inputs,
                                            const Target &target,
                                            uint32_t groupsX,
                                            uint32_t groupsY,
                                            bool fuseInterleave)
{
    if (inputs.skipExposureHistogram)
    {
        previousExposureSlot = MAX_FRAMES_IN_FLIGHT;
        return;
    }

    nvrhi::ICommandList *const pCommandList = inputs.pCommandList;
    const uint32_t frameIndex = inputs.frameIndex;
    if (previousExposureSlot < MAX_FRAMES_IN_FLIGHT && previousExposureSlot != frameIndex)
    {
        rhi::transferExposureHistory(pCommandList, tonemappingBuffers[previousExposureSlot],
                                     tonemappingBuffers[frameIndex]);
    }
    else if (previousExposureSlot >= MAX_FRAMES_IN_FLIGHT)
    {
        const uint32_t reset = 1;
        pCommandList->writeBuffer(tonemappingBuffers[frameIndex], &reset, sizeof(reset), offsetof(ShTonemapping, resetCurve));
    }

    const bool halfResHist = (inputs.width >= 512u && inputs.height >= 512u);
    const uint32_t histGroupsX = halfResHist
        ? Utils::GetWorkGroupCount((inputs.width + 1u) / 2u, COMPOSE_GROUP_SIZE)
        : groupsX;
    const uint32_t histGroupsY = halfResHist
        ? Utils::GetWorkGroupCount((inputs.height + 1u) / 2u, COMPOSE_GROUP_SIZE)
        : groupsY;

    nvrhi::IBindingSet *const activeHistogramSet =
        fuseInterleave ? target.histogramFusedSet.Get() : target.histogramSet.Get();
    RecordDispatch(pCommandList, histogramPipeline,
                   { activeHistogramSet, target.uniformSet, tonemappingUavSets[frameIndex] },
                   histGroupsX, histGroupsY, 1);
    RecordDispatch(pCommandList, averagePipeline,
                   { emptySet, target.uniformSet, tonemappingUavSets[frameIndex] },
                   1, 1, 1);

    previousExposureSlot = frameIndex;
}

bool RhiRtComposePass::CreateSplitReactiveTexture(Target &target,
                                                  uint32_t frameIndex,
                                                  uint32_t width,
                                                  uint32_t height)
{
    nvrhi::TextureDesc reactiveDesc;
    reactiveDesc.dimension = nvrhi::TextureDimension::Texture2D;
    reactiveDesc.width = width;
    reactiveDesc.height = height;
    reactiveDesc.depth = 1;
    reactiveDesc.mipLevels = 1;
    reactiveDesc.arraySize = 1;
    reactiveDesc.format = nvrhi::Format::R8_UNORM;
    reactiveDesc.isShaderResource = true;
    reactiveDesc.isUAV = true;
    reactiveDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    reactiveDesc.keepInitialState = true;
    reactiveDesc.debugName = "RhiRtComposePass splitReactive frame " + std::to_string(frameIndex);

    target.splitReactiveTexture = rhi::createTexture(device, reactiveDesc, reactiveDesc.debugName);
    if (target.splitReactiveTexture == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the compose pass split reactive mask");
        return false;
    }
    return true;
}

bool RhiRtComposePass::RebuildTargetImages(Target &target,
                                           uint32_t frameIndex,
                                           const ComposeTargetFrameData &data)
{
    ReleaseFramebufferTarget(target);

    for (uint32_t i = 0; i < COMPOSE_IMAGE_COUNT; i++)
    {
        const std::string debugName = std::string("RhiRtComposePass ") +
                                      ShFramebuffers_DebugNames[COMPOSE_IMAGES[i].image] +
                                      " frame " + std::to_string(frameIndex);

        target.engineTextures[i] = rhi::wrapEngineStorageImage(
            device, data.imageHandles[i], data.imageViews[i], data.imageFormats[i],
            data.imageExtents[i].width, data.imageExtents[i].height, debugName);

        if (target.engineTextures[i] == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to wrap a compose pass framebuffer image");
            ReleaseFramebufferTarget(target);
            return false;
        }
    }

    if (!CreateSplitReactiveTexture(target, frameIndex, data.width, data.height))
    {
        ReleaseFramebufferTarget(target);
        return false;
    }

    std::memcpy(target.imageHandles, data.imageHandles, sizeof(target.imageHandles));
    target.width = data.width;
    target.height = data.height;
    target.upscaledWidth = data.upscaledWidth;
    target.upscaledHeight = data.upscaledHeight;
    return true;
}

RhiRtComposePass::Target *RhiRtComposePass::PrepareFrame(nvrhi::ICommandList *pCommandList,
                                                         uint32_t frameIndex,
                                                         const Framebuffers *pFramebuffers,
                                                         uint32_t width,
                                                         uint32_t height,
                                                         uint32_t upscaledWidth,
                                                         uint32_t upscaledHeight,
                                                         nvrhi::IBuffer *pUniformBuffer)
{
    if (!created || pCommandList == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return nullptr;
    }

    if (width == 0 || height == 0 || upscaledWidth == 0 || upscaledHeight == 0)
    {
        return nullptr;
    }

    if (pFramebuffers == nullptr)
    {
        if (!warnedMissingFramebuffers)
        {
            warnedMissingFramebuffers = true;
            LogMessage(print, "Warning: RHI: the compose pass got no engine framebuffers, the compose is skipped");
        }
        return nullptr;
    }

    if (pUniformBuffer == nullptr)
    {
        if (!warnedMissingUniform)
        {
            warnedMissingUniform = true;
            LogMessage(print, "Warning: RHI: the compose pass got no global uniform, the compose is skipped");
        }
        return nullptr;
    }

    Target &target = targets[frameIndex];

    // The 80 images of this slot. `GetImageHandles` resolves the engine's ping-pong and history-role
    // swap (Framebuffers.cpp:33-53), so the handle of a `_Prev`-paired variable is the slot's
    // current image, which is the one the engine's own per-slot descriptor set binds to the
    // variable's fixed raw binding - the shader never sees the swap. The 4-tuple overload supplies
    // each image's extent, which every image here has to answer with the extent its size class
    // predicts (the generated flags and `Framebuffers::GetFramebufSize`); a different extent is a
    // wrongly sized wrap and the frame is skipped instead of sampling outside the image.
    const ResolutionState resolutionState = { width, height, upscaledWidth, upscaledHeight };

    uint64_t imageHandles[COMPOSE_IMAGE_COUNT] = {};
    uint64_t imageViews[COMPOSE_IMAGE_COUNT] = {};
    VkFormat imageFormats[COMPOSE_IMAGE_COUNT] = {};
    VkExtent2D imageExtents[COMPOSE_IMAGE_COUNT] = {};

    for (uint32_t i = 0; i < COMPOSE_IMAGE_COUNT; i++)
    {
        const auto [image, view, format, extent] =
            pFramebuffers->GetImageHandles(COMPOSE_IMAGES[i].image, frameIndex, resolutionState);

        imageHandles[i] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(image));
        imageViews[i] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(view));
        imageFormats[i] = format;
        imageExtents[i] = extent;

        if (imageHandles[i] == 0)
        {
            if (!warnedMissingFramebuffers)
            {
                warnedMissingFramebuffers = true;
                LogMessage(print, "Warning: RHI: the compose pass got no framebuffer image, the compose is skipped");
            }
            return nullptr;
        }

        const VkExtent2D expectedExtent =
            GetComposeImageExtent(*pFramebuffers, COMPOSE_IMAGES[i], width, height, upscaledWidth, upscaledHeight);

        if (imageExtents[i].width != expectedExtent.width || imageExtents[i].height != expectedExtent.height)
        {
            if (!warnedUnexpectedSize)
            {
                warnedUnexpectedSize = true;
                LogMessage(print, std::string("Warning: RHI: the compose pass got \"") +
                                      ShFramebuffers_DebugNames[COMPOSE_IMAGES[i].image] +
                                      "\", which is not sized as the compose table expects; the compose is skipped");
            }
            return nullptr;
        }
    }

    bool framebuffersChanged = target.width != width || target.height != height ||
                               target.upscaledWidth != upscaledWidth ||
                               target.upscaledHeight != upscaledHeight ||
                               target.splitReactiveTexture == nullptr;

    for (uint32_t i = 0; i < COMPOSE_IMAGE_COUNT; i++)
    {
        framebuffersChanged = framebuffersChanged || target.imageHandles[i] != imageHandles[i];
    }

    const ComposeTargetFrameData targetData = {
        imageHandles, imageViews, imageFormats, imageExtents,
        width, height, upscaledWidth, upscaledHeight
    };
    if (framebuffersChanged && !RebuildTargetImages(target, frameIndex, targetData))
    {
        return nullptr;
    }

    if (!PrepareFramebufferSets(target) || !PrepareUniformSet(target, pUniformBuffer))
    {
        return nullptr;
    }

    return &target;
}

void RhiRtComposePass::AnnounceFrameImages(nvrhi::ICommandList *pCommandList, const Target &target) const
{
    // The image state contract, spelled out on the class: the engine leaves every framebuffer image
    // in VK_IMAGE_LAYOUT_GENERAL - NVRHI's UnorderedAccess - and this native wrap keeps no state
    // between command lists (RhiTextureSource.h), so every list announces that state for all 80
    // images before the first use. The primary, direct, indirect and god-rays passes wrote or read
    // some of them on this very list through their own wraps; the physical layout they left them in
    // is exactly this GENERAL state - the god-rays module restores its sampled reads like every
    // other pass does (the class comment's hand-off contract) - so the announcement is the truth
    // and the SRV/UAV bindings' automatic transitions start from it.
    for (uint32_t i = 0; i < COMPOSE_IMAGE_COUNT; i++)
    {
        pCommandList->beginTrackingTextureState(
            target.engineTextures[i], nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
    }
}

void RhiRtComposePass::RequireImageUnorderedAccess(nvrhi::ICommandList *pCommandList,
                                                   const Target &target,
                                                   FramebufferImageIndex image) const
{
    const uint32_t imageSlot = FindComposeImage(image);

    if (imageSlot != COMPOSE_IMAGE_NONE)
    {
        pCommandList->setTextureState(target.engineTextures[imageSlot], nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::UnorderedAccess);
    }
}

void RhiRtComposePass::EnsureReactiveDummyCleared(nvrhi::ICommandList *pCommandList)
{
    if (!reactiveDummyCleared && reactiveDummyTexture != nullptr)
    {
        pCommandList->clearTextureFloat(reactiveDummyTexture, nvrhi::AllSubresources,
                                        nvrhi::Color(0.f, 0.f, 0.f, 0.f));
        pCommandList->setTextureState(reactiveDummyTexture, nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::NonPixelShaderResource);
        reactiveDummyCleared = true;
    }
}

void RhiRtComposePass::EnsureDummyTexturesCleared(nvrhi::ICommandList *pCommandList)
{
    if (!volumetricDummyCleared)
    {
        pCommandList->clearTextureFloat(volumetricDummyTexture, nvrhi::AllSubresources,
                                        nvrhi::Color(0.f, 0.f, 0.f, 0.f));
        pCommandList->setTextureState(volumetricDummyTexture, nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::NonPixelShaderResource);
        volumetricDummyCleared = true;
    }

    if (!opticalDummyCleared)
    {
        pCommandList->clearTextureFloat(opticalDummyTexture, nvrhi::AllSubresources,
                                        nvrhi::Color(0.f, 0.f, 0.f, 0.f));
        pCommandList->setTextureState(opticalDummyTexture, nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::NonPixelShaderResource);
        opticalDummyCleared = true;
    }

    if (!giDiffuseDummyCleared && giDiffuseDummyTexture != nullptr)
    {
        pCommandList->clearTextureUInt(giDiffuseDummyTexture, nvrhi::AllSubresources, 0u);
        pCommandList->setTextureState(giDiffuseDummyTexture, nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::NonPixelShaderResource);
        giDiffuseDummyCleared = true;
    }

    EnsureReactiveDummyCleared(pCommandList);

    if (!screenRadianceFallbackCleared && screenRadianceFallbackTex != nullptr)
    {
        pCommandList->clearTextureFloat(screenRadianceFallbackTex, nvrhi::AllSubresources,
                                        nvrhi::Color(0.f, 0.f, 0.f, 0.f));
        pCommandList->setTextureState(screenRadianceFallbackTex, nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::UnorderedAccess);
        screenRadianceFallbackCleared = true;
    }
}

namespace
{
RhiDistortionPass::RenderInputs BuildDistortionInputs(const RhiRtComposePass::RenderInputs &inputs,
                                                      nvrhi::ITexture *pHdrSource,
                                                      nvrhi::ITexture *pBaseReactiveMask)
{
    RhiDistortionPass::RenderInputs dInputs;
    dInputs.pCommandList = inputs.pCommandList;
    dInputs.frameIndex = inputs.frameIndex;
    dInputs.pFramebuffers = inputs.pFramebuffers;
    dInputs.pHdrSource = pHdrSource;
    dInputs.pOccluderDepth = inputs.pOccluderDepth;
    dInputs.pBaseReactiveMask = pBaseReactiveMask;
    dInputs.width = inputs.width;
    dInputs.height = inputs.height;
    dInputs.pUniformBuffer = inputs.pUniformBuffer;
    dInputs.pInvView = inputs.pInvView;
    dInputs.pProjection = inputs.pProjection;
    dInputs.pWorldUp = inputs.pWorldUp;
    dInputs.cameraNear = inputs.cameraNear;
    dInputs.cameraFar = inputs.cameraFar;
    dInputs.currentTime = inputs.currentTime;
    dInputs.pPrimitives = inputs.pDistortionPrimitives;
    dInputs.primitiveCount = inputs.distortionPrimitiveCount;

    if (const auto *pDistortion = inputs.postEffectParams.pDistortion)
    {
        dInputs.settings.isActive = pDistortion->isActive != 0;
        dInputs.settings.heatHazeScale = pDistortion->heatHazeScale;
        dInputs.settings.shockwaveScale = pDistortion->shockwaveScale;
        dInputs.settings.vortexScale = pDistortion->vortexScale;
        dInputs.settings.chromaticScale = pDistortion->chromaticScale;
        dInputs.settings.maxPixelOffset = pDistortion->maxPixelOffset;
        dInputs.settings.quality = pDistortion->quality;
    }

    if (const auto *pWaves = inputs.postEffectParams.pWaves)
    {
        dInputs.waves.present = true;
        dInputs.waves.isActive = pWaves->isActive != 0;
        dInputs.waves.durationIn = pWaves->transitionDurationIn;
        dInputs.waves.durationOut = pWaves->transitionDurationOut;
        dInputs.waves.amplitude = pWaves->amplitude;
        dInputs.waves.speed = pWaves->speed;
        dInputs.waves.xMultiplier = pWaves->xMultiplier;
    }

    return dInputs;
}

bool NeedsBloomInputNeighbors(const RhiRtComposePass::RenderInputs &inputs, float opticalCaStrength)
{
    if (std::isfinite(inputs.postEffectParams.localExposure) && inputs.postEffectParams.localExposure > 0.0f)
    {
        return true;
    }
    if (const auto *dof = inputs.postEffectParams.pNearDof)
    {
        if (std::isfinite(dof->strength) && dof->strength > 0.0f)
        {
            return true;
        }
    }
    if (opticalCaStrength > 0.0f)
    {
        return true;
    }
    if (const auto *fb = inputs.postEffectParams.pGameplayFeedback)
    {
        return fb->damage > 0.0f || fb->liquid > 0.0f || fb->suit > 0.0f;
    }
    return false;
}
} // namespace

void RhiRtComposePass::RunDistortionPass(const RenderInputs &inputs, Target &target)
{
    if (distortionPass == nullptr || !distortionPass->IsCreated())
    {
        return;
    }

    const RhiDistortionPass::RenderInputs dInputs = BuildDistortionInputs(
        inputs, target.engineTextures[BLOOM_INPUT_IMAGE_SLOT].Get(), target.splitReactiveTexture.Get());
    if (!distortionPass->WillRender(dInputs))
    {
        distortionPass->MarkInactive(inputs.frameIndex, dInputs.waves, inputs.currentTime);
        return;
    }

    RequireImageUnorderedAccess(inputs.pCommandList, target, FB_IMAGE_INDEX_BLOOM_INPUT);
    RequireImageUnorderedAccess(inputs.pCommandList, target, FB_IMAGE_INDEX_DEPTH_WORLD);
    RequireImageUnorderedAccess(inputs.pCommandList, target, FB_IMAGE_INDEX_SURFACE_POSITION);
    if (target.splitReactiveTexture != nullptr)
    {
        inputs.pCommandList->setTextureState(
            target.splitReactiveTexture, nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
    }
    inputs.pCommandList->commitBarriers();
    distortionPass->Render(dInputs);
    // Active distortion can mutate splitReactiveTexture; re-clear on the next dry frame.
    target.reactiveMaskCleared = false;
}

float RhiRtComposePass::EvaluateOpticalCa(const QrPostEffectChromaticAberration *pChromaticAberration,
                                          float currentTime)
{
    const float safeTime = std::isfinite(currentTime) ? currentTime : 0.0f;
    if (pChromaticAberration == nullptr)
    {
        opticalCaTransition = {};
        return 0.0f;
    }

    const bool wasActivePrev = opticalCaTransition.isCurrentlyActive;
    opticalCaTransition.isCurrentlyActive = (pChromaticAberration->isActive != 0);

    const float rawIntensity = SanitizePositiveOrZero(pChromaticAberration->intensity);
    if (opticalCaTransition.isCurrentlyActive)
    {
        opticalCaTransition.lastIntensity = rawIntensity;
    }

    if (!wasActivePrev && opticalCaTransition.isCurrentlyActive)
    {
        opticalCaTransition.transitionType = 0;
        opticalCaTransition.transitionBeginTime = safeTime;
        opticalCaTransition.transitionDuration =
            SanitizePositiveOrZero(pChromaticAberration->transitionDurationIn);
    }
    else if (wasActivePrev && !opticalCaTransition.isCurrentlyActive)
    {
        opticalCaTransition.transitionType = 1;
        opticalCaTransition.transitionBeginTime = safeTime;
        opticalCaTransition.transitionDuration =
            SanitizePositiveOrZero(pChromaticAberration->transitionDurationOut);
    }

    if (safeTime < opticalCaTransition.transitionBeginTime)
    {
        if (!opticalCaTransition.isCurrentlyActive)
        {
            opticalCaTransition = {};
            return 0.0f;
        }
        opticalCaTransition.transitionBeginTime = safeTime;
    }

    const float progress = ComputeOpticalCaProgress(opticalCaTransition.isCurrentlyActive,
                                                    opticalCaTransition.transitionType,
                                                    opticalCaTransition.transitionBeginTime,
                                                    opticalCaTransition.transitionDuration,
                                                    safeTime);
    const float effectiveIntensity =
        (opticalCaTransition.isCurrentlyActive || rawIntensity > 0.0f)
            ? rawIntensity
            : opticalCaTransition.lastIntensity;
    return progress * effectiveIntensity;
}

bool RhiRtComposePass::WillBloomRun(const RenderInputs &inputs) const
{
    const auto *pBloom = inputs.postEffectParams.pBloom;
    return bloomPass != nullptr && bloomPass->IsCreated() && pBloom != nullptr &&
           pBloom->isActive && std::isfinite(pBloom->intensity) && (pBloom->intensity > 0.0f);
}

nvrhi::ITexture *RhiRtComposePass::DispatchBloomPass(const RenderInputs &inputs,
                                                     nvrhi::ITexture *pHdrSource,
                                                     float &outBloomStrength)
{
    outBloomStrength = 0.0f;
    if (!WillBloomRun(inputs))
    {
        return nullptr;
    }
    const auto *pBloom = inputs.postEffectParams.pBloom;

    bloomPass->Render(inputs.pCommandList, inputs.frameIndex, pHdrSource,
                      inputs.width, inputs.height, BuildBloomSettings(*pBloom));

    nvrhi::ITexture *const pResult = bloomPass->GetResultTexture(inputs.frameIndex);
    if (pResult != nullptr)
    {
        outBloomStrength = pBloom->intensity;
    }
    return pResult;
}

bool RhiRtComposePass::PrepareTargetsForFrame(const PrepareTargetsInputs &inputs)
{
    if (!created || inputs.pCommandList == nullptr)
    {
        return false;
    }

    Target *pTarget = PrepareFrame(inputs.pCommandList, inputs.frameIndex, inputs.pFramebuffers, inputs.width,
                                   inputs.height, inputs.upscaledWidth, inputs.upscaledHeight, inputs.pUniformBuffer);
    if (pTarget == nullptr)
    {
        return false;
    }

    EnsureDummyTexturesCleared(inputs.pCommandList);
    return true;
}
void RhiRtComposePass::RunOpticalAndPrepareFinal(const RenderInputs &inputs,
                                                 Target &target,
                                                 uint32_t groupsX,
                                                 uint32_t groupsY,
                                                 float opticalCaStrength)
{
    nvrhi::ITexture *const pHdrSource = target.engineTextures[BLOOM_INPUT_IMAGE_SLOT].Get();

    float bloomStrength = 0.0f;
    nvrhi::ITexture *const pBloomResult = DispatchBloomPass(inputs, pHdrSource, bloomStrength);

    nvrhi::ITexture *const pBloomTexture =
        pBloomResult != nullptr ? pBloomResult : opticalDummyTexture.Get();

    const OpticalControlPush push =
        BuildOpticalControlPush(inputs, bloomStrength, pBloomResult != nullptr, opticalCaStrength);

    if (PreparePrepareFinalSet(target, pBloomTexture))
    {
        RecordDispatch(inputs.pCommandList, prepareFinalPipeline,
                       { target.prepareFinalSet, target.uniformSet,
                         tonemappingSrvSets[inputs.frameIndex], emptySet, volumetricSet },
                       groupsX, groupsY, 1,
                       reinterpret_cast<const uint32_t *>(push.data),
                       COMPOSE_OPTICAL_CONTROL_PUSH_SIZE);
    }

    if (pBloomResult != nullptr)
    {
        inputs.pCommandList->setTextureState(pBloomResult, nvrhi::AllSubresources,
                                             nvrhi::ResourceStates::UnorderedAccess);
    }
}

void RhiRtComposePass::RecordComposePostFilterPasses(const RenderInputs &inputs,
                                                     Target &target,
                                                     uint32_t groupsX,
                                                     uint32_t groupsY,
                                                     const ComposeResolveMode &mode)
{
    nvrhi::ICommandList *const pCommandList = inputs.pCommandList;
    if (!mode.fuseInterleave)
    {
        if (EnsureInterleavePipeline())
        {
            RecordDispatch(pCommandList, interleavePipeline, { target.interleaveSet, target.uniformSet },
                           groupsX, groupsY, 1);
        }

        if (inputs.sssBlurEnabled)
        {
            RecordSssBlur(pCommandList, target, groupsX, groupsY);
        }
    }

    RecordExposurePasses(inputs, target, groupsX, groupsY, mode.fuseInterleave);

    if (mode.dryDirectFinal)
    {
        if (!target.reactiveMaskCleared && target.splitReactiveTexture != nullptr)
        {
            pCommandList->setTextureState(
                target.splitReactiveTexture, nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
            pCommandList->clearTextureFloat(
                target.splitReactiveTexture, nvrhi::AllSubresources, nvrhi::Color(0.f, 0.f, 0.f, 0.f));
            pCommandList->setTextureState(
                target.splitReactiveTexture, nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
            target.reactiveMaskCleared = true;
        }
    }
    else if (mode.tileCheckerboard)
    {
        if ((!target.reactiveMaskCleared || mode.hasReflRefr) && target.splitReactiveTexture != nullptr)
        {
            pCommandList->setTextureState(
                target.splitReactiveTexture, nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
            pCommandList->clearTextureFloat(
                target.splitReactiveTexture, nvrhi::AllSubresources, nvrhi::Color(0.f, 0.f, 0.f, 0.f));
            pCommandList->setTextureState(
                target.splitReactiveTexture, nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
            target.reactiveMaskCleared = !mode.hasReflRefr;
        }
        if (mode.hasReflRefr && PrepareCheckerboardTilesSet(target, inputs.pReflRefrActiveTiles))
        {
            RequireImageUnorderedAccess(pCommandList, target, FB_IMAGE_INDEX_FINAL);
            RequireImageUnorderedAccess(pCommandList, target, FB_IMAGE_INDEX_SCREEN_EMISSION);
            const uint32_t basePush = mode.fuseInterleave ? 1u : 0u;
            RecordDispatchIndirect(pCommandList, checkerboardTilesPipeline,
                                   { target.checkerboardSet, target.uniformSet, target.checkerboardTilesSet },
                                   inputs.pReflRefrIndirectArgs, 0u,
                                   &basePush, sizeof(basePush));
            const uint32_t complexPush = basePush | 2u;
            RecordDispatchIndirect(pCommandList, checkerboardTilesPipeline,
                                   { target.checkerboardSet, target.uniformSet, target.checkerboardTilesSet },
                                   inputs.pReflRefrIndirectArgs, 4u * sizeof(uint32_t),
                                   &complexPush, sizeof(complexPush));
        }
    }
    else
    {
        target.reactiveMaskCleared = false;
        const uint32_t checkerboardPush = mode.fuseInterleave ? 1u : 0u;
        RecordDispatch(pCommandList, checkerboardPipeline, { target.checkerboardSet, target.uniformSet },
                       groupsX, groupsY, 1, &checkerboardPush);
    }
}

void RhiRtComposePass::RecordComposeRasterOverlay(const RenderInputs &inputs, const Target &target) const
{
    if (!inputs.pfnRasterOverlay)
    {
        return;
    }

    nvrhi::ICommandList *const pCommandList = inputs.pCommandList;
    inputs.timerSink.Begin(pCommandList, rhi::IDTECH8_TIMER_COMPOSE_OVERLAY);
    for (uint32_t i = 0; i < RASTER_OVERLAY_HANDOFF_COUNT; i++)
    {
        RequireImageUnorderedAccess(pCommandList, target, RASTER_OVERLAY_HANDOFF_IMAGES[i]);
    }
    const uint32_t glassFilterSlot = FindComposeImage(FB_IMAGE_INDEX_Q2_GLASS_FILTER);
    if (glassFilterSlot != COMPOSE_IMAGE_NONE)
    {
        pCommandList->setTextureState(target.engineTextures[glassFilterSlot], nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::ShaderResource);
    }
    pCommandList->commitBarriers();

    inputs.pfnRasterOverlay(pCommandList);
    inputs.timerSink.End(pCommandList, rhi::IDTECH8_TIMER_COMPOSE_OVERLAY);
}

void RhiRtComposePass::RestoreComposeFrameImages(nvrhi::ICommandList *pCommandList,
                                                 const Target &target,
                                                 bool filterEnabled) const
{
    if (filterEnabled)
    {
        for (uint32_t i = 0; i < CHAIN_RESTORE_COUNT; i++)
        {
            RequireImageUnorderedAccess(pCommandList, target, CHAIN_RESTORE_IMAGES[i]);
        }
    }
    else
    {
        for (uint32_t i = 0; i < COMPOSE_RESTORE_COUNT; i++)
        {
            RequireImageUnorderedAccess(pCommandList, target, COMPOSE_RESTORE_IMAGES[i]);
        }
    }
    pCommandList->commitBarriers();
}

bool RhiRtComposePass::CanFusePrepareHdrFinal(const RenderInputs &inputs,
                                              bool runGlassBlur,
                                              bool distortionWillRun,
                                              float opticalCaStrength)
{
    return !runGlassBlur && !distortionWillRun && !WillBloomRun(inputs) &&
           !NeedsBloomInputNeighbors(inputs, opticalCaStrength) &&
           inputs.coreQ2Rtx && !inputs.debugShowActive &&
           EnsurePrepareHdrFinalPipeline();
}

namespace
{
bool IsDryDirectFinal(bool fuseInterleave, bool hasReflRefr, bool hasFogVolumes, bool glassBlurEnabled)
{
    return fuseInterleave && !hasReflRefr && !hasFogVolumes && !glassBlurEnabled;
}

bool HasCheckerboardTileBuffers(const RhiRtComposePass::RenderInputs &inputs)
{
    return inputs.pReflRefrActiveTiles != nullptr && inputs.pReflRefrIndirectArgs != nullptr;
}

bool ShouldFuseAdapterIntoTemporal(bool filterEnabled, bool finalGatherActive, bool varianceAntilagActive)
{
    return filterEnabled && finalGatherActive && varianceAntilagActive;
}
} // namespace

RhiRtComposePass::ComposeDispatchPlan RhiRtComposePass::BuildComposeDispatchPlan(
    const RenderInputs &inputs,
    bool distortionWillRun,
    float opticalCaStrength)
{
    ComposeDispatchPlan plan;
    plan.fuseInterleave = !inputs.sssBlurEnabled && !inputs.glassBlurEnabled;
    plan.hasReflRefr = !inputs.pFramebuffers->IsLazyStubImage(FB_IMAGE_INDEX_Q2_TRANSPARENT);
    const bool hasFogVolumes = !inputs.pFramebuffers->IsLazyStubImage(FB_IMAGE_INDEX_ACID_FOG);
    plan.dryDirectFinal =
        IsDryDirectFinal(plan.fuseInterleave, plan.hasReflRefr, hasFogVolumes, inputs.glassBlurEnabled);
    plan.runGlassBlur = inputs.glassBlurEnabled && EnsureGlassBlurPipeline();
    plan.distortionWillRun = distortionWillRun;
    plan.fusePrepareHdr =
        CanFusePrepareHdrFinal(inputs, plan.runGlassBlur, plan.distortionWillRun, opticalCaStrength);
    plan.canTileCheckerboard =
        !plan.dryDirectFinal && plan.fuseInterleave &&
        (plan.fusePrepareHdr || !hasFogVolumes) &&
        HasCheckerboardTileBuffers(inputs) &&
        EnsureCheckerboardTilesPipeline();
    plan.writeDirectFinal = plan.dryDirectFinal || plan.canTileCheckerboard;
    plan.fuseAdapterIntoTemporal =
        ShouldFuseAdapterIntoTemporal(inputs.filterEnabled, finalGatherActive, varianceAntilagActive);
    return plan;
}

void RhiRtComposePass::Render(const RenderInputs &inputs)
{
    Target *pTarget = PrepareFrame(inputs.pCommandList, inputs.frameIndex, inputs.pFramebuffers,
                                   inputs.width, inputs.height,
                                   inputs.upscaledWidth, inputs.upscaledHeight,
                                   inputs.pUniformBuffer);
    if (pTarget == nullptr)
    {
        return;
    }

    Target &target = *pTarget;
    nvrhi::ICommandList *const pCommandList = inputs.pCommandList;

    AnnounceFrameImages(pCommandList, target);
    EnsureDummyTexturesCleared(pCommandList);

    const uint32_t groupsX = Utils::GetWorkGroupCount(inputs.width, COMPOSE_GROUP_SIZE);
    const uint32_t groupsY = Utils::GetWorkGroupCount(inputs.height, COMPOSE_GROUP_SIZE);
    const uint32_t temporalGroupsX = Utils::GetWorkGroupCount(inputs.width, TEMPORAL_GROUP_SIZE_X);
    const uint32_t temporalGroupsY = Utils::GetWorkGroupCount(inputs.height, TEMPORAL_GROUP_SIZE_Y);
    const uint32_t gradWidth = (inputs.width + COMPOSE_STRATA_SIZE - 1u) / COMPOSE_STRATA_SIZE;
    const uint32_t gradHeight = (inputs.height + COMPOSE_STRATA_SIZE - 1u) / COMPOSE_STRATA_SIZE;
    const uint32_t gradientGroupsX = Utils::GetWorkGroupCount(gradWidth, COMPOSE_GROUP_SIZE);
    const uint32_t gradientGroupsY = Utils::GetWorkGroupCount(gradHeight, COMPOSE_GROUP_SIZE);

    const ComposeDispatchDims dims = {
        groupsX, groupsY, temporalGroupsX, temporalGroupsY, gradientGroupsX, gradientGroupsY
    };

    // The adapter always runs; it dispatches by the switch itself (CmQ2Adapter.comp.hlsl:193-213),
    // so it either composites the raw ReSTIR signal into Q2_COLOR or anti-fireflies it into the
    // ASVGF channel images the chain below filters (Q2Denoiser.cpp:410-426).
    nvrhi::IBindingSet *const giComposeSet = GetGiComposeSetForFrame(inputs.frameIndex);
    nvrhi::IBindingSet *const waterCausticsSet = GetWaterCausticsSetForFrame(inputs.frameIndex);

    const float opticalCaStrength =
        EvaluateOpticalCa(inputs.postEffectParams.pChromaticAberration, inputs.currentTime);
    const RhiDistortionPass::RenderInputs dInputs = BuildDistortionInputs(
        inputs, target.engineTextures[BLOOM_INPUT_IMAGE_SLOT].Get(), target.splitReactiveTexture.Get());
    const bool distortionWillRun = distortionPass != nullptr && distortionPass->WillRender(dInputs);
    const ComposeDispatchPlan plan = BuildComposeDispatchPlan(inputs, distortionWillRun, opticalCaStrength);
    const ComposeResolveMode resolveMode = {
        plan.fuseInterleave, plan.dryDirectFinal, plan.canTileCheckerboard, plan.hasReflRefr
    };

    inputs.timerSink.Begin(pCommandList, rhi::IDTECH8_TIMER_COMPOSE_TEMPORAL);
    if (!plan.fuseAdapterIntoTemporal)
    {
        const uint32_t adapterPush = (!inputs.filterEnabled && plan.writeDirectFinal) ? 1u : 0u;
        RecordDispatch(pCommandList, adapterPipeline,
                       { target.adapterSet, target.uniformSet, giComposeSet, waterCausticsSet },
                       groupsX, groupsY, 1, &adapterPush);
    }

    if (inputs.filterEnabled)
    {
        const AsvgfDispatchOptions asvgfOptions = { plan.writeDirectFinal, plan.fuseAdapterIntoTemporal };
        RecordAsvgfDenoiser(pCommandList, target, dims, giComposeSet, waterCausticsSet,
                            inputs.timerSink, asvgfOptions);
    }
    else
    {
        inputs.timerSink.End(pCommandList, rhi::IDTECH8_TIMER_COMPOSE_TEMPORAL);
        inputs.timerSink.Begin(pCommandList, rhi::IDTECH8_TIMER_COMPOSE_ATROUS);
    }

    RecordComposePostFilterPasses(inputs, target, groupsX, groupsY, resolveMode);
    inputs.timerSink.End(pCommandList, rhi::IDTECH8_TIMER_COMPOSE_ATROUS);

    RecordComposeRasterOverlay(inputs, target);

    inputs.timerSink.Begin(pCommandList, rhi::IDTECH8_TIMER_COMPOSE_OPTICAL);
    if (plan.fusePrepareHdr)
    {
        if (distortionPass != nullptr)
        {
            distortionPass->MarkInactive(inputs.frameIndex, dInputs.waves, inputs.currentTime);
        }
        RecordPrepareHdrFinalPass(inputs, target, groupsX, groupsY, plan.canTileCheckerboard);
    }
    else
    {
        RecordPrepareHdrPass(inputs, target, groupsX, groupsY);
        RunDistortionPass(inputs, target);
        RunOpticalAndPrepareFinal(inputs, target, groupsX, groupsY, opticalCaStrength);
    }
    inputs.timerSink.End(pCommandList, rhi::IDTECH8_TIMER_COMPOSE_OPTICAL);

    RestoreComposeFrameImages(pCommandList, target, inputs.filterEnabled);
}

void RhiRtComposePass::Render(nvrhi::ICommandList *pCommandList,
                              uint32_t frameIndex,
                              const Framebuffers *pFramebuffers,
                              uint32_t width,
                              uint32_t height,
                              uint32_t upscaledWidth,
                              uint32_t upscaledHeight,
                              bool filterEnabled,
                              bool glassBlurEnabled,

                              nvrhi::IBuffer *pUniformBuffer,
                              const QrDrawFramePostEffectsParams &postEffectParams,
                              const std::function<void(nvrhi::ICommandList *)> &pfnRasterOverlay)
{
    RenderInputs inputs;
    inputs.pCommandList = pCommandList;
    inputs.frameIndex = frameIndex;
    inputs.pFramebuffers = pFramebuffers;
    inputs.width = width;
    inputs.height = height;
    inputs.upscaledWidth = upscaledWidth;
    inputs.upscaledHeight = upscaledHeight;
    inputs.filterEnabled = filterEnabled;
    inputs.glassBlurEnabled = glassBlurEnabled;
    inputs.pUniformBuffer = pUniformBuffer;
    inputs.postEffectParams = postEffectParams;
    inputs.pfnRasterOverlay = pfnRasterOverlay;
    Render(inputs);
}

bool RhiRtComposePass::CreateAtrousSpecializations()
{
    for (uint32_t i = 0; i < COMPUTE_SVGF_ATROUS_ITERATION_COUNT; i++)
    {
        const nvrhi::ShaderSpecialization specialization =
            nvrhi::ShaderSpecialization::UInt32(0, i);
        atrousIterationShaders[i] =
            device->createShaderSpecialization(atrousShader.Get(), &specialization, 1);
        if (atrousIterationShaders[i] == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to specialize the compose pass HF atrous shader");
            return false;
        }
    }
    return true;
}

void RhiRtComposePass::RecordGradientDenoisePasses(nvrhi::ICommandList *pCommandList,
                                                   Target &target,
                                                   const ComposeDispatchDims &dims)
{
    if (varianceAntilagActive || !EnsureGradientImgPipeline() || !EnsureGradientAtrousPipeline())
    {
        return;
    }

    RecordDispatch(pCommandList, gradientImgPipeline,
                   { target.gradientImgSet, target.uniformSet },
                   dims.gradientGroupsX, dims.gradientGroupsY, 1);

    const uint32_t gradIters = finalGatherActive ? 3u : GRADIENT_ATROUS_ITERATION_COUNT;
    for (uint32_t i = 0; i < gradIters; i++)
    {
        RecordDispatch(pCommandList, gradientAtrousPipeline,
                       { target.gradientAtrousSet, target.uniformSet },
                       dims.gradientGroupsX, dims.gradientGroupsY, 1, &i);

        if (i + 1 < gradIters)
        {
            const FramebufferImageIndex *const writes = GRADIENT_ATROUS_WRITES[i % 2];
            for (uint32_t j = 0; j < GRADIENT_ATROUS_WRITE_COUNT; j++)
            {
                RequireImageUnorderedAccess(pCommandList, target, writes[j]);
            }
        }
    }
}

void RhiRtComposePass::RecordAtrousHfPasses(nvrhi::ICommandList *pCommandList,
                                            Target &target,
                                            const ComposeDispatchDims &dims,
                                            nvrhi::IBindingSet *pGiComposeSet,
                                            nvrhi::IBindingSet *pWaterCausticsSet,
                                            bool writeDirectFinal)
{
    for (uint32_t i = 0; i < COMPUTE_SVGF_ATROUS_ITERATION_COUNT; i++)
    {
        const uint32_t atrousPush =
            (writeDirectFinal && i == COMPUTE_SVGF_ATROUS_ITERATION_COUNT - 1u) ? 1u : 0u;
        RecordDispatch(pCommandList, atrousPipelines[i],
                       { target.atrousSet, target.uniformSet, pGiComposeSet, pWaterCausticsSet },
                       dims.groupsX, dims.groupsY, 1, &atrousPush);

        if (i < COMPUTE_SVGF_ATROUS_ITERATION_COUNT - 1)
        {
            const FramebufferImageIndex *const writes = ATROUS_WRITES[i];
            for (uint32_t j = 0; j < ATROUS_WRITE_COUNT; j++)
            {
                RequireImageUnorderedAccess(pCommandList, target, writes[j]);
            }
        }
    }
}

void RhiRtComposePass::RecordAsvgfDenoiser(nvrhi::ICommandList *pCommandList,
                                           Target &target,
                                           const ComposeDispatchDims &dims,
                                           nvrhi::IBindingSet *pGiComposeSet,
                                           nvrhi::IBindingSet *pWaterCausticsSet,
                                           const rhi::SubpassTimerSink &timerSink,
                                           const AsvgfDispatchOptions &options)
{
    RecordGradientDenoisePasses(pCommandList, target, dims);

    const uint32_t temporalPush = options.fuseAdapterIntoTemporal ? 1u : 0u;
    RecordDispatch(pCommandList, temporalPipeline, { target.temporalSet, target.uniformSet },
                   dims.temporalGroupsX, dims.temporalGroupsY, 1, &temporalPush);
    timerSink.End(pCommandList, rhi::IDTECH8_TIMER_COMPOSE_TEMPORAL);
    timerSink.Begin(pCommandList, rhi::IDTECH8_TIMER_COMPOSE_ATROUS);

    if (!finalGatherActive && EnsureAtrousLfPipeline())
    {
        for (uint32_t i = 0; i < COMPUTE_SVGF_ATROUS_ITERATION_COUNT; i++)
        {
            RecordDispatch(pCommandList, atrousLfPipeline,
                           { target.atrousLfSet, target.uniformSet },
                           dims.gradientGroupsX, dims.gradientGroupsY, 1, &i);

            if (i + 1 < COMPUTE_SVGF_ATROUS_ITERATION_COUNT)
            {
                const FramebufferImageIndex *const writes = ATROUS_LF_WRITES[i % 2];
                for (uint32_t j = 0; j < ATROUS_LF_WRITE_COUNT; j++)
                {
                    RequireImageUnorderedAccess(pCommandList, target, writes[j]);
                }
            }
        }
    }

    RecordAtrousHfPasses(pCommandList, target, dims, pGiComposeSet, pWaterCausticsSet, options.writeDirectFinal);
}

void RhiRtComposePass::RenderGradientReproject(nvrhi::ICommandList *pCommandList,
                                               uint32_t frameIndex,
                                               const Framebuffers *pFramebuffers,
                                               uint32_t width,
                                               uint32_t height,
                                               uint32_t upscaledWidth,
                                               uint32_t upscaledHeight,
                                               nvrhi::IBuffer *pUniformBuffer)
{
    Target *pTarget = PrepareFrame(pCommandList, frameIndex, pFramebuffers,
                                   width, height, upscaledWidth, upscaledHeight, pUniformBuffer);
    if (pTarget == nullptr || !EnsureGradientReprojectPipeline())
    {
        return;
    }

    Target &target = *pTarget;

    AnnounceFrameImages(pCommandList, target);

    // The gradient reprojection dispatches over the ceil(1/3) strata grid; the shader
    // bounds itself with `(renderWidth + Q2_GRAD_DWN - 1) / Q2_GRAD_DWN`.
    const uint32_t gradWidth = (width + COMPOSE_STRATA_SIZE - 1u) / COMPOSE_STRATA_SIZE;
    const uint32_t gradHeight = (height + COMPOSE_STRATA_SIZE - 1u) / COMPOSE_STRATA_SIZE;
    const uint32_t groupsX = Utils::GetWorkGroupCount(gradWidth, COMPOSE_GROUP_SIZE);
    const uint32_t groupsY = Utils::GetWorkGroupCount(gradHeight, COMPOSE_GROUP_SIZE);

    RecordDispatch(pCommandList, gradientReprojectPipeline,
                   { target.gradientReprojectSet, target.uniformSet }, groupsX, groupsY, 1);

    // The reproject reads 17 images as sampled views and writes 10 as storage images; the sampled
    // ones end in the read-only layout, so they go back to UnorderedAccess before the direct pass's
    // own announcements (which claim GENERAL) and the next frame's uses. The writes already rest in
    // GENERAL.
    for (uint32_t i = 0; i < GRADIENT_REPROJECT_RESTORE_COUNT; i++)
    {
        RequireImageUnorderedAccess(pCommandList, target, GRADIENT_REPROJECT_RESTORE_IMAGES[i]);
    }
}

void RhiRtComposePass::RenderTaaU(const TaauRenderInputs &inputs)
{
    Target *pTarget = PrepareFrame(inputs.pCommandList, inputs.frameIndex, inputs.pFramebuffers,
                                   inputs.width, inputs.height,
                                   inputs.upscaledWidth, inputs.upscaledHeight,
                                   inputs.pUniformBuffer);
    if (pTarget == nullptr || !EnsureTaauPipeline())
    {
        return;
    }

    Target &target = *pTarget;

    AnnounceFrameImages(inputs.pCommandList, target);
    EnsureReactiveDummyCleared(inputs.pCommandList);

    nvrhi::ITexture *const pReactiveTexture =
        inputs.pReactiveMask != nullptr ? inputs.pReactiveMask : reactiveDummyTexture.Get();
    if (!PrepareTaauSet(target, pReactiveTexture))
    {
        return;
    }

    if (inputs.pReactiveMask != nullptr && !inputs.pReactiveMask->getDesc().keepInitialState)
    {
        inputs.pCommandList->beginTrackingTextureState(inputs.pReactiveMask, nvrhi::AllSubresources,
                                                       nvrhi::ResourceStates::UnorderedAccess);
    }

    // The dispatch runs over the upscaled size; the shader maps the output pixel to the render
    // resolution with the ratio of the two uniform sizes (CmQ2TAAU.comp.hlsl:134-150,
    // Q2Denoiser.cpp:652-653).
    const uint32_t groupsX = Utils::GetWorkGroupCount(inputs.upscaledWidth, COMPOSE_GROUP_SIZE);
    const uint32_t groupsY = Utils::GetWorkGroupCount(inputs.upscaledHeight, COMPOSE_GROUP_SIZE);

    RecordDispatch(inputs.pCommandList, taauPipeline, { target.taauSet, target.uniformSet },
                   groupsX, groupsY, 1);

    // The TAAU reads FINAL, MOTION_DLSS and the previous history as sampled images; restore them to
    // UnorderedAccess so the next frame's checkerboard/primary writes and this frame's present find
    // the engine's GENERAL layout.
    for (uint32_t i = 0; i < TAAU_RESTORE_COUNT; i++)
    {
        RequireImageUnorderedAccess(inputs.pCommandList, target, TAAU_RESTORE_IMAGES[i]);
    }

    if (inputs.pReactiveMask != nullptr)
    {
        inputs.pCommandList->setTextureState(inputs.pReactiveMask, nvrhi::AllSubresources,
                                             nvrhi::ResourceStates::UnorderedAccess);
    }

    inputs.pCommandList->commitBarriers();
}

void RhiRtComposePass::RenderTaaU(nvrhi::ICommandList *pCommandList,
                                  uint32_t frameIndex,
                                  const Framebuffers *pFramebuffers,
                                  uint32_t width,
                                  uint32_t height,
                                  uint32_t upscaledWidth,
                                  uint32_t upscaledHeight,
                                  nvrhi::IBuffer *pUniformBuffer)
{
    TaauRenderInputs inputs;
    inputs.pCommandList = pCommandList;
    inputs.frameIndex = frameIndex;
    inputs.pFramebuffers = pFramebuffers;
    inputs.width = width;
    inputs.height = height;
    inputs.upscaledWidth = upscaledWidth;
    inputs.upscaledHeight = upscaledHeight;
    inputs.pUniformBuffer = pUniformBuffer;
    RenderTaaU(inputs);
}

nvrhi::ITexture *RhiRtComposePass::GetFinalTexture(uint32_t frameIndex) const
{
    if (!created || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return nullptr;
    }

    return targets[frameIndex].engineTextures[FINAL_IMAGE_SLOT].Get();
}

nvrhi::ITexture *RhiRtComposePass::GetUpscaledTexture(uint32_t frameIndex) const
{
    if (!created || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return nullptr;
    }

    return targets[frameIndex].engineTextures[UPSCALED_IMAGE_SLOT].Get();
}

nvrhi::ITexture *RhiRtComposePass::GetSplitReactiveMaskTexture(uint32_t frameIndex) const
{
    if (!created || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return nullptr;
    }

    return targets[frameIndex].splitReactiveTexture.Get();
}

namespace
{
void RetireAndClearSet(rhi::RhiFrameContext *pFrameContext, nvrhi::BindingSetHandle &set)
{
    if (pFrameContext != nullptr && set != nullptr)
    {
        pFrameContext->Retire(set);
    }
    set = nullptr;
}
} // namespace

void RhiRtComposePass::ReleaseTargets()
{
    previousExposureSlot = MAX_FRAMES_IN_FLIGHT;
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        RetireAndClearSet(frameContext, prepareHdrIndirectSets[i]);
        prepareHdrScreenRadianceKeys[i] = nullptr;
    }
    for (Target &target : targets)
    {
        ReleaseTarget(target);
    }
}

void RhiRtComposePass::ReleaseFramebufferSets(Target &target)
{
    // Anything a recorded list may still reference has to go through the frame context's retire
    // queue: the sets reference the wraps of engine images the GPU may still be reading. The queue
    // takes its reference now, so the handles below can be cleared immediately.
    RetireAndClearSet(frameContext, target.gradientReprojectSet);
    RetireAndClearSet(frameContext, target.adapterSet);
    RetireAndClearSet(frameContext, target.gradientImgSet);
    RetireAndClearSet(frameContext, target.gradientAtrousSet);
    RetireAndClearSet(frameContext, target.temporalSet);
    RetireAndClearSet(frameContext, target.atrousLfSet);
    RetireAndClearSet(frameContext, target.atrousSet);
    RetireAndClearSet(frameContext, target.interleaveSet);
    RetireAndClearSet(frameContext, target.histogramSet);
    RetireAndClearSet(frameContext, target.histogramFusedSet);
    RetireAndClearSet(frameContext, target.checkerboardSet);
    RetireAndClearSet(frameContext, target.checkerboardTilesSet);
    RetireAndClearSet(frameContext, target.prepareHdrSet);
    RetireAndClearSet(frameContext, target.prepareHdrFinalSet);
    RetireAndClearSet(frameContext, target.prepareFinalSet);
    RetireAndClearSet(frameContext, target.taauSet);
    RetireAndClearSet(frameContext, target.glassBlurSet);
    RetireAndClearSet(frameContext, target.sssBlurSet);

    target.checkerboardTilesBuffer = nullptr;
    target.prepareFinalBloomTexture = nullptr;
    target.taauReactiveTexture = nullptr;
}

void RhiRtComposePass::ReleaseFramebufferTarget(Target &target)
{
    ReleaseFramebufferSets(target);

    if (frameContext != nullptr)
    {
        for (nvrhi::TextureHandle &texture : target.engineTextures)
        {
            if (texture != nullptr)
            {
                frameContext->Retire(texture);
            }
        }
        if (target.splitReactiveTexture != nullptr)
        {
            frameContext->Retire(target.splitReactiveTexture);
        }
    }

    for (nvrhi::TextureHandle &texture : target.engineTextures)
    {
        texture = nullptr;
    }
    target.splitReactiveTexture = nullptr;
    target.reactiveMaskCleared = false;

    std::memset(target.imageHandles, 0, sizeof(target.imageHandles));
    target.width = 0;
    target.height = 0;
    target.upscaledWidth = 0;
    target.upscaledHeight = 0;
}

void RhiRtComposePass::ReleaseTarget(Target &target)
{
    ReleaseFramebufferTarget(target);

    if (frameContext != nullptr && target.uniformSet != nullptr)
    {
        frameContext->Retire(target.uniformSet);
    }

    target.uniformSet = nullptr;
    target.uniformBuffer = nullptr;
}

namespace
{
struct ComposeFramebufferSetEntry
{
    nvrhi::BindingSetHandle *pOutSet = nullptr;
    const ComposeBinding *bindings = nullptr;
    uint32_t bindingCount = 0;
    nvrhi::IBindingLayout *layout = nullptr;
    const char *label = nullptr;
};

void ReportComposeSetFailure(bool &warnedBadTable,
                             const RhiRtComposePass::PrintFunction &print,
                             const char *label)
{
    if (!warnedBadTable)
    {
        warnedBadTable = true;
        const std::string msg = std::string("Warning: RHI: failed to create the compose pass ") +
                                label + " binding set";
        LogMessage(print, msg.c_str());
    }
}

bool EnsureComposeFramebufferSet(nvrhi::IDevice *device,
                                 const nvrhi::TextureHandle *engineTextures,
                                 const ComposeFramebufferSetEntry &entry,
                                 bool &warnedBadTable,
                                 const RhiRtComposePass::PrintFunction &print)
{
    if (*entry.pOutSet != nullptr)
    {
        return true;
    }
    *entry.pOutSet = CreateFramebufferSet(device, entry.bindings, entry.bindingCount,
                                          engineTextures, nullptr, entry.layout);
    if (*entry.pOutSet == nullptr)
    {
        ReportComposeSetFailure(warnedBadTable, print, entry.label);
        return false;
    }
    return true;
}
} // namespace

bool RhiRtComposePass::PrepareFramebufferSets(Target &target)
{
    const ComposeFramebufferSetEntry entries[] = {
        { std::addressof(target.gradientReprojectSet), GRADIENT_REPROJECT_BINDINGS, GRADIENT_REPROJECT_BINDING_COUNT,
          gradientReprojectFramebufferLayout.Get(), "gradient reproject" },
        { std::addressof(target.adapterSet), ADAPTER_BINDINGS, ADAPTER_BINDING_COUNT,
          adapterFramebufferLayout.Get(), "adapter" },
        { std::addressof(target.gradientImgSet), GRADIENT_IMG_BINDINGS, GRADIENT_IMG_BINDING_COUNT,
          gradientImgFramebufferLayout.Get(), "gradient image" },
        { std::addressof(target.gradientAtrousSet), GRADIENT_ATROUS_BINDINGS, GRADIENT_ATROUS_BINDING_COUNT,
          gradientAtrousFramebufferLayout.Get(), "gradient atrous" },
        { std::addressof(target.temporalSet), TEMPORAL_BINDINGS, TEMPORAL_BINDING_COUNT,
          temporalFramebufferLayout.Get(), "temporal" },
        { std::addressof(target.atrousLfSet), ATROUS_LF_BINDINGS, ATROUS_LF_BINDING_COUNT,
          atrousLfFramebufferLayout.Get(), "LF atrous" },
        { std::addressof(target.atrousSet), ATROUS_BINDINGS, ATROUS_BINDING_COUNT,
          atrousFramebufferLayout.Get(), "HF atrous" },
        { std::addressof(target.interleaveSet), INTERLEAVE_BINDINGS, INTERLEAVE_BINDING_COUNT,
          interleaveFramebufferLayout.Get(), "interleave" },
        { std::addressof(target.histogramSet), HISTOGRAM_BINDINGS, HISTOGRAM_BINDING_COUNT,
          histogramFramebufferLayout.Get(), "histogram" },
        { std::addressof(target.prepareHdrSet), PREPARE_HDR_BINDINGS, PREPARE_HDR_BINDING_COUNT,
          prepareHdrFramebufferLayout.Get(), "prepare-HDR" },
        { std::addressof(target.prepareHdrFinalSet), PREPARE_HDR_FINAL_BINDINGS, PREPARE_HDR_FINAL_BINDING_COUNT,
          prepareHdrFinalFramebufferLayout.Get(), "prepare-HDR-final" },
    };

    for (const ComposeFramebufferSetEntry &entry : entries)
    {
        if (!EnsureComposeFramebufferSet(device, target.engineTextures, entry, warnedBadTable, print))
        {
            return false;
        }
    }

    if (target.histogramFusedSet == nullptr)
    {
        const uint32_t q2ColorSlot = FindComposeImage(FB_IMAGE_INDEX_Q2_COLOR);
        nvrhi::ITexture *const q2ColorTex =
            q2ColorSlot != COMPOSE_IMAGE_NONE ? target.engineTextures[q2ColorSlot].Get() : nullptr;
        if (q2ColorTex != nullptr)
        {
            nvrhi::BindingSetDesc fusedDesc;
            fusedDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(
                GetComposeSlot(HISTOGRAM_BINDINGS[0]), q2ColorTex));
            target.histogramFusedSet = device->createBindingSet(fusedDesc, histogramFramebufferLayout);
        }

        if (target.histogramFusedSet == nullptr)
        {
            ReportComposeSetFailure(warnedBadTable, print, "fused histogram");
            return false;
        }
    }

    if (target.checkerboardSet == nullptr)
    {
        target.checkerboardSet = CreateCheckerboardSet(
            device, target.engineTextures, target.splitReactiveTexture.Get(), checkerboardFramebufferLayout);

        if (target.checkerboardSet == nullptr)
        {
            ReportComposeSetFailure(warnedBadTable, print, "checkerboard");
            return false;
        }
    }

    if (!PrepareBlurSets(target))
    {
        return false;
    }

    return true;
}

bool RhiRtComposePass::PreparePrepareFinalSet(Target &target,
                                              nvrhi::ITexture *pBloomTexture)
{
    if (target.prepareFinalSet != nullptr &&
        target.prepareFinalBloomTexture == pBloomTexture)
    {
        return true;
    }

    if (target.prepareFinalSet != nullptr && frameContext != nullptr)
    {
        frameContext->Retire(target.prepareFinalSet);
    }

    target.prepareFinalSet = CreatePrepareFinalSet(device, target.engineTextures,
                                                   pBloomTexture,
                                                   opticalDummySampler.Get(),
                                                   prepareFinalFramebufferLayout);
    target.prepareFinalBloomTexture = pBloomTexture;

    if (target.prepareFinalSet == nullptr)
    {
        if (!warnedBadTable)
        {
            warnedBadTable = true;
            LogMessage(print, "Warning: RHI: failed to create the compose pass prepare-final binding set");
        }
        return false;
    }

    return true;
}

bool RhiRtComposePass::PrepareTaauSet(Target &target, nvrhi::ITexture *pReactiveTexture)
{
    if (target.taauSet != nullptr && target.taauReactiveTexture == pReactiveTexture)
    {
        return true;
    }

    if (target.taauSet != nullptr && frameContext != nullptr)
    {
        frameContext->Retire(target.taauSet);
    }

    target.taauSet = CreateTaauSet(device, target.engineTextures, taauHistorySampler.Get(),
                                   pReactiveTexture, taauFramebufferLayout);
    target.taauReactiveTexture = pReactiveTexture;

    if (target.taauSet == nullptr)
    {
        if (!warnedBadTable)
        {
            warnedBadTable = true;
            LogMessage(print, "Warning: RHI: failed to create the compose pass TAAU binding set");
        }
        return false;
    }

    return true;
}

bool RhiRtComposePass::PrepareUniformSet(Target &target, nvrhi::IBuffer *pUniformBuffer)
{
    if (target.uniformSet != nullptr && target.uniformBuffer == pUniformBuffer)
    {
        return true;
    }

    // The shader declares set 1 as ConstantBuffer<ShGlobalUniform>; the validation device refuses
    // such a binding on a buffer whose desc lacks isConstantBuffer (validation-device.cpp:1717-1723)
    // and on a volatile one (:1725-1730, which would also become a dynamic-offset binding the
    // static layout item cannot take).
    if (!pUniformBuffer->getDesc().isConstantBuffer || pUniformBuffer->getDesc().isVolatile)
    {
        if (!warnedBadUniform)
        {
            warnedBadUniform = true;
            LogMessage(print, "Warning: RHI: the compose pass needs the global uniform as a static constant-buffer wrap");
        }
        return false;
    }

    if (target.uniformSet != nullptr)
    {
        frameContext->Retire(target.uniformSet);
    }
    target.uniformSet = nullptr;

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::ConstantBuffer(BINDING_GLOBAL_UNIFORM, pUniformBuffer));

    target.uniformSet = device->createBindingSet(setDesc, uniformLayout);

    if (target.uniformSet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the compose pass uniform binding set");
        return false;
    }

    target.uniformBuffer = pUniformBuffer;
    return true;
}

bool RhiRtComposePass::CreateSssBlurResources()
{
    sssBlurFramebufferLayout =
        CreateFramebufferLayout(device, SSS_BLUR_BINDINGS, SSS_BLUR_BINDING_COUNT);
    if (sssBlurFramebufferLayout == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the SSS blur binding layout");
        return false;
    }

    return CreatePrepareHdrIndirectResources();
}

bool RhiRtComposePass::CreatePrepareHdrIndirectLayout()
{
    nvrhi::BindingLayoutDesc desc;
    desc.visibility = nvrhi::ShaderType::Compute;
    desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setUnorderedAccessViewOffset(0));
    desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(0));
    desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(1));

    prepareHdrIndirectLayout = device->createBindingLayout(desc);
    if (prepareHdrIndirectLayout == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the prepare-HDR indirect binding layout");
        return false;
    }

    return true;
}

bool RhiRtComposePass::CreatePrepareHdrIndirectResources()
{
    nvrhi::TextureDesc fallbackDesc;
    fallbackDesc.dimension = nvrhi::TextureDimension::Texture2D;
    fallbackDesc.width = 1;
    fallbackDesc.height = 1;
    fallbackDesc.depth = 1;
    fallbackDesc.mipLevels = 1;
    fallbackDesc.arraySize = 1;
    fallbackDesc.format = nvrhi::Format::RGBA16_FLOAT;
    fallbackDesc.isShaderResource = false;
    fallbackDesc.isUAV = true;
    fallbackDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    fallbackDesc.keepInitialState = true;
    fallbackDesc.debugName = "RhiRtComposePass screen radiance fallback (1x1)";

    screenRadianceFallbackTex = rhi::createTexture(device, fallbackDesc, fallbackDesc.debugName);
    screenRadianceFallbackCleared = false;
    if (screenRadianceFallbackTex == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the screen radiance fallback texture");
        return false;
    }

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        nvrhi::BufferDesc bufDesc;
        bufDesc.byteSize = 16u;
        bufDesc.structStride = 4u;
        bufDesc.canHaveUAVs = true;
        bufDesc.isDrawIndirectArgs = true;
        bufDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
        bufDesc.keepInitialState = true;
        bufDesc.debugName = "RhiRtComposePass glass blur indirect args " + std::to_string(i);

        glassBlurIndirectBuffers[i] = rhi::createBuffer(device, bufDesc, bufDesc.debugName);
        if (glassBlurIndirectBuffers[i] == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create the glass blur indirect args buffer");
            return false;
        }

        prepareHdrIndirectSets[i] = nullptr;
        prepareHdrScreenRadianceKeys[i] = nullptr;
    }

    return true;
}

bool RhiRtComposePass::PreparePrepareHdrIndirectSet(uint32_t frameIndex,
                                                    nvrhi::ITexture *pScreenRadianceMip0)
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT || pScreenRadianceMip0 == nullptr ||
        glassBlurIndirectBuffers[frameIndex] == nullptr || prepareHdrIndirectLayout == nullptr)
    {
        return false;
    }

    if (prepareHdrIndirectSets[frameIndex] != nullptr &&
        prepareHdrScreenRadianceKeys[frameIndex] == pScreenRadianceMip0)
    {
        return true;
    }

    RetireAndClearSet(frameContext, prepareHdrIndirectSets[frameIndex]);
    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(0, glassBlurIndirectBuffers[frameIndex]));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
        1, pScreenRadianceMip0, nvrhi::Format::RGBA16_FLOAT,
        nvrhi::TextureSubresourceSet(nvrhi::MipLevel(0u), nvrhi::MipLevel(1u), 0u, 1u)));
    prepareHdrIndirectSets[frameIndex] = device->createBindingSet(setDesc, prepareHdrIndirectLayout);
    prepareHdrScreenRadianceKeys[frameIndex] =
        prepareHdrIndirectSets[frameIndex] != nullptr ? pScreenRadianceMip0 : nullptr;
    if (prepareHdrIndirectSets[frameIndex] == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the prepare-HDR indirect binding set");
        return false;
    }

    return true;
}

void RhiRtComposePass::RecordPrepareHdrPass(const RenderInputs &inputs,
                                            Target &target,
                                            uint32_t groupsX,
                                            uint32_t groupsY)
{
    nvrhi::ICommandList *const pCommandList = inputs.pCommandList;
    const bool runGlassBlur = inputs.glassBlurEnabled && EnsureGlassBlurPipeline();
    if (runGlassBlur)
    {
        const uint32_t zeroIndirectArgs[4] = { 0u, groupsY, 1u, 0u };
        pCommandList->writeBuffer(glassBlurIndirectBuffers[inputs.frameIndex],
                                  zeroIndirectArgs, sizeof(zeroIndirectArgs), 0u);
    }

    nvrhi::ITexture *pScreenRadianceTarget = nullptr;
    if (finalGatherActive && idTech8GiPass != nullptr && idTech8GiPass->IsCreated())
    {
        pScreenRadianceTarget =
            idTech8GiPass->PrepareScreenRadianceMip0Target(inputs.width, inputs.height);
    }
    const bool captureScreenRadiance = (pScreenRadianceTarget != nullptr);
    nvrhi::ITexture *const pPrepareHdrRadianceTex =
        captureScreenRadiance ? pScreenRadianceTarget : screenRadianceFallbackTex.Get();

    bool capturedScreenRadiance = false;
    if (PreparePrepareHdrIndirectSet(inputs.frameIndex, pPrepareHdrRadianceTex))
    {
        if (captureScreenRadiance)
        {
            pCommandList->setTextureState(
                pScreenRadianceTarget,
                nvrhi::TextureSubresourceSet(nvrhi::MipLevel(0u), nvrhi::MipLevel(1u), 0u, 1u),
                nvrhi::ResourceStates::UnorderedAccess);
            pCommandList->commitBarriers();
        }
        const uint32_t capturePush = captureScreenRadiance ? 1u : 0u;
        RecordDispatch(pCommandList, prepareHdrPipeline,
                       { target.prepareHdrSet, target.uniformSet,
                         prepareHdrIndirectSets[inputs.frameIndex] },
                       groupsX, groupsY, 1, &capturePush, sizeof(capturePush));
        capturedScreenRadiance = captureScreenRadiance;
    }

    if (capturedScreenRadiance)
    {
        idTech8GiPass->FinalizeScreenRadianceMip0Capture(pCommandList, inputs.width, inputs.height);
    }

    if (!runGlassBlur)
    {
        return;
    }

    const uint32_t preFinalSlot = FindComposeImage(FB_IMAGE_INDEX_PRE_FINAL);
    for (uint32_t axis = 0; axis < 2; axis++)
    {
        pCommandList->setTextureState(target.engineTextures[BLOOM_INPUT_IMAGE_SLOT], nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::UnorderedAccess);
        pCommandList->setTextureState(target.engineTextures[preFinalSlot], nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::UnorderedAccess);
        pCommandList->commitBarriers();
        RecordDispatchIndirect(pCommandList, glassBlurPipeline, { target.glassBlurSet, target.uniformSet },
                               glassBlurIndirectBuffers[inputs.frameIndex], 0u, &axis, sizeof(axis));
    }
}

void RhiRtComposePass::ReleaseIndirectResources()
{
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        prepareHdrIndirectSets[i] = nullptr;
        prepareHdrScreenRadianceKeys[i] = nullptr;
        prepareHdrFinalRadianceSets[i] = nullptr;
        prepareHdrFinalRadianceKeys[i] = nullptr;
        glassBlurIndirectBuffers[i] = nullptr;
    }
    screenRadianceFallbackTex = nullptr;
    screenRadianceFallbackCleared = false;
    prepareHdrIndirectLayout = nullptr;
}

bool RhiRtComposePass::EnsureLazyPipeline(uint32_t bitIndex,
                                          const char *pShaderFile,
                                          nvrhi::ShaderHandle &shader,
                                          nvrhi::ComputePipelineHandle &pipeline,
                                          std::initializer_list<nvrhi::IBindingLayout *> layouts)
{
    if (pipeline != nullptr)
    {
        return true;
    }
    if (!created || device == nullptr || (lazyPipelineFailedMask & (1u << bitIndex)) != 0u)
    {
        return false;
    }
    if (shader == nullptr && !LoadShader(pShaderFile, nvrhi::ShaderType::Compute, shader))
    {
        lazyPipelineFailedMask |= (1u << bitIndex);
        return false;
    }
    pipeline = CreateComposePipeline(device, shader, layouts);
    if (pipeline == nullptr)
    {
        lazyPipelineFailedMask |= (1u << bitIndex);
        LogMessage(print, std::string("Warning: RHI: failed to create lazy compose pipeline ") + pShaderFile);
        return false;
    }
    return true;
}

bool RhiRtComposePass::EnsureGradientReprojectPipeline()
{
    return EnsureLazyPipeline(0u, GRADIENT_REPROJECT_SHADER_FILE_NAME, gradientReprojectShader,
                              gradientReprojectPipeline, { gradientReprojectFramebufferLayout, uniformLayout });
}

bool RhiRtComposePass::EnsureGradientImgPipeline()
{
    return EnsureLazyPipeline(1u, GRADIENT_IMG_SHADER_FILE_NAME, gradientImgShader,
                              gradientImgPipeline, { gradientImgFramebufferLayout, uniformLayout });
}

bool RhiRtComposePass::EnsureGradientAtrousPipeline()
{
    return EnsureLazyPipeline(2u, GRADIENT_ATROUS_SHADER_FILE_NAME, gradientAtrousShader,
                              gradientAtrousPipeline,
                              { gradientAtrousFramebufferLayout, uniformLayout, pushConstantLayout });
}

bool RhiRtComposePass::EnsureAtrousLfPipeline()
{
    return EnsureLazyPipeline(3u, ATROUS_LF_SHADER_FILE_NAME, atrousLfShader,
                              atrousLfPipeline, { atrousLfFramebufferLayout, uniformLayout, pushConstantLayout });
}

bool RhiRtComposePass::EnsureGlassBlurPipeline()
{
    return EnsureLazyPipeline(4u, GLASS_BLUR_SHADER_FILE_NAME, glassBlurShader,
                              glassBlurPipeline, { glassBlurFramebufferLayout, uniformLayout, pushConstantLayout });
}

bool RhiRtComposePass::EnsureSssBlurPipeline()
{
    return EnsureLazyPipeline(5u, SSS_BLUR_SHADER_FILE_NAME, sssBlurShader,
                              sssBlurPipeline, { sssBlurFramebufferLayout, uniformLayout, pushConstantLayout });
}

bool RhiRtComposePass::EnsureInterleavePipeline()
{
    return EnsureLazyPipeline(6u, INTERLEAVE_SHADER_FILE_NAME, interleaveShader,
                              interleavePipeline, { interleaveFramebufferLayout, uniformLayout });
}

bool RhiRtComposePass::EnsureTaauPipeline()
{
    return EnsureLazyPipeline(7u, TAAU_SHADER_FILE_NAME, taauShader,
                              taauPipeline, { taauFramebufferLayout, uniformLayout });
}

bool RhiRtComposePass::EnsureCheckerboardTilesPipeline()
{
    return EnsureLazyPipeline(8u, CHECKERBOARD_TILES_SHADER_FILE_NAME, checkerboardTilesShader,
                              checkerboardTilesPipeline,
                              { checkerboardFramebufferLayout, uniformLayout,
                                checkerboardTilesInputLayout, pushConstantLayout });
}

bool RhiRtComposePass::EnsurePrepareHdrFinalPipeline()
{
    return EnsureLazyPipeline(9u, PREPARE_HDR_FINAL_SHADER_FILE_NAME, prepareHdrFinalShader,
                              prepareHdrFinalPipeline,
                              { prepareHdrFinalFramebufferLayout, uniformLayout,
                                tonemappingSrvLayout, prepareHdrFinalRadianceLayout,
                                volumetricLayout, prepareHdrFinalControlLayout });
}

bool RhiRtComposePass::PrepareCheckerboardTilesSet(Target &target, nvrhi::IBuffer *pActiveTiles)
{
    if (pActiveTiles == nullptr || checkerboardTilesInputLayout == nullptr)
    {
        return false;
    }
    if (target.checkerboardTilesSet != nullptr && target.checkerboardTilesBuffer == pActiveTiles)
    {
        return true;
    }
    RetireAndClearSet(frameContext, target.checkerboardTilesSet);
    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, pActiveTiles));
    target.checkerboardTilesSet = device->createBindingSet(setDesc, checkerboardTilesInputLayout);
    target.checkerboardTilesBuffer = target.checkerboardTilesSet != nullptr ? pActiveTiles : nullptr;
    if (target.checkerboardTilesSet == nullptr)
    {
        ReportComposeSetFailure(warnedBadTable, print, "checkerboard tiles");
        return false;
    }
    return true;
}

bool RhiRtComposePass::PreparePrepareHdrFinalRadianceSet(uint32_t frameIndex,
                                                         nvrhi::ITexture *pScreenRadianceMip0)
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT || pScreenRadianceMip0 == nullptr ||
        prepareHdrFinalRadianceLayout == nullptr)
    {
        return false;
    }
    if (prepareHdrFinalRadianceSets[frameIndex] != nullptr &&
        prepareHdrFinalRadianceKeys[frameIndex] == pScreenRadianceMip0)
    {
        return true;
    }
    RetireAndClearSet(frameContext, prepareHdrFinalRadianceSets[frameIndex]);
    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(
        0, pScreenRadianceMip0, nvrhi::Format::RGBA16_FLOAT,
        nvrhi::TextureSubresourceSet(nvrhi::MipLevel(0u), nvrhi::MipLevel(1u), 0u, 1u)));
    prepareHdrFinalRadianceSets[frameIndex] = device->createBindingSet(setDesc, prepareHdrFinalRadianceLayout);
    prepareHdrFinalRadianceKeys[frameIndex] =
        prepareHdrFinalRadianceSets[frameIndex] != nullptr ? pScreenRadianceMip0 : nullptr;
    if (prepareHdrFinalRadianceSets[frameIndex] == nullptr)
    {
        ReportComposeSetFailure(warnedBadTable, print, "prepare-HDR-final radiance");
        return false;
    }
    return true;
}

void RhiRtComposePass::RecordPrepareHdrFinalPass(const RenderInputs &inputs,
                                                 Target &target,
                                                 uint32_t groupsX,
                                                 uint32_t groupsY,
                                                 bool directAcidFogRt)
{
    nvrhi::ICommandList *const pCommandList = inputs.pCommandList;
    nvrhi::ITexture *pScreenRadianceTarget = nullptr;
    if (finalGatherActive && idTech8GiPass != nullptr && idTech8GiPass->IsCreated())
    {
        pScreenRadianceTarget =
            idTech8GiPass->PrepareScreenRadianceMip0Target(inputs.width, inputs.height);
    }
    const bool captureScreenRadiance = (pScreenRadianceTarget != nullptr);
    nvrhi::ITexture *const pRadianceTex =
        captureScreenRadiance ? pScreenRadianceTarget : screenRadianceFallbackTex.Get();

    if (!PreparePrepareHdrFinalRadianceSet(inputs.frameIndex, pRadianceTex))
    {
        return;
    }
    if (captureScreenRadiance)
    {
        pCommandList->setTextureState(
            pScreenRadianceTarget,
            nvrhi::TextureSubresourceSet(nvrhi::MipLevel(0u), nvrhi::MipLevel(1u), 0u, 1u),
            nvrhi::ResourceStates::UnorderedAccess);
        pCommandList->commitBarriers();
    }

    struct PrepareHdrFinalPush
    {
        float displayPeak = 1.0f;
        uint32_t flags = 0u;
        uint32_t pad0 = 0u;
        uint32_t pad1 = 0u;
    };
    static_assert(sizeof(PrepareHdrFinalPush) == PREPARE_HDR_FINAL_PUSH_SIZE);

    PrepareHdrFinalPush pushData;
    pushData.displayPeak = std::max(1.0f, SanitizeClamped(inputs.hdrDisplayPeakRatio, 1.0f, 128.0f));
    pushData.flags = (captureScreenRadiance ? 1u : 0u) | (directAcidFogRt ? 2u : 0u);

    RecordDispatch(pCommandList, prepareHdrFinalPipeline,
                   { target.prepareHdrFinalSet, target.uniformSet,
                     tonemappingSrvSets[inputs.frameIndex],
                     prepareHdrFinalRadianceSets[inputs.frameIndex], volumetricSet },
                   groupsX, groupsY, 1,
                   reinterpret_cast<const uint32_t *>(&pushData), sizeof(pushData));

    if (captureScreenRadiance)
    {
        idTech8GiPass->FinalizeScreenRadianceMip0Capture(pCommandList, inputs.width, inputs.height);
    }
}

bool RhiRtComposePass::PrepareBlurSets(Target &target)
{
    if (target.glassBlurSet == nullptr)
    {
        target.glassBlurSet = CreateFramebufferSet(device, GLASS_BLUR_BINDINGS, GLASS_BLUR_BINDING_COUNT,
                                                   target.engineTextures, nullptr, glassBlurFramebufferLayout);
        if (target.glassBlurSet == nullptr)
        {
            if (!warnedBadTable)
            {
                warnedBadTable = true;
                LogMessage(print, "Warning: RHI: failed to create the glass blur binding set");
            }
            return false;
        }
    }

    return PrepareSssBlurSet(target);
}

bool RhiRtComposePass::PrepareSssBlurSet(Target &target)
{
    if (target.sssBlurSet != nullptr)
    {
        return true;
    }

    target.sssBlurSet = CreateFramebufferSet(device, SSS_BLUR_BINDINGS, SSS_BLUR_BINDING_COUNT,
                                             target.engineTextures, nullptr, sssBlurFramebufferLayout);
    if (target.sssBlurSet == nullptr)
    {
        if (!warnedBadTable)
        {
            warnedBadTable = true;
            LogMessage(print, "Warning: RHI: failed to create the SSS blur binding set");
        }
        return false;
    }

    return true;
}

void RhiRtComposePass::RecordSssBlur(nvrhi::ICommandList *pCommandList,
                                     const Target &target,
                                     uint32_t groupsX,
                                     uint32_t groupsY)
{
    if (!EnsureSssBlurPipeline())
    {
        return;
    }

    constexpr uint32_t sssTempSlot = FindComposeImage(FB_IMAGE_INDEX_Q2_SSS_TEMP);
    constexpr uint32_t preFinalSlot = FindComposeImage(FB_IMAGE_INDEX_PRE_FINAL);

    for (uint32_t axis = 0; axis < 2; axis++)
    {
        pCommandList->setTextureState(target.engineTextures[sssTempSlot], nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::UnorderedAccess);
        pCommandList->setTextureState(target.engineTextures[preFinalSlot], nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::UnorderedAccess);
        pCommandList->commitBarriers();
        RecordDispatch(pCommandList, sssBlurPipeline, { target.sssBlurSet, target.uniformSet },
                       groupsX, groupsY, 1, &axis, sizeof(axis));
    }
}

void RhiRtComposePass::RecordDispatch(nvrhi::ICommandList *pCommandList,
                                      nvrhi::IComputePipeline *pPipeline,
                                      std::initializer_list<nvrhi::IBindingSet *> sets,
                                      uint32_t groupsX,
                                      uint32_t groupsY,
                                      uint32_t groupsZ,
                                      const uint32_t *pPushConstant,
                                      uint32_t pushConstantSize)
{
    nvrhi::ComputeState state;
    state.setPipeline(pPipeline);

    for (nvrhi::IBindingSet *pSet : sets)
    {
        state.addBindingSet(pSet);
    }

    pCommandList->setComputeState(state);

    // The iteration index of the two push-constant filters. The write needs the pipeline's layout,
    // which `setComputeState` just installed; the state cached by the backend keeps it until the
    // next state set (vulkan-compute.cpp:142-145), so the dispatch below sees the same layout.
    if (pPushConstant != nullptr)
    {
        pCommandList->setPushConstants(pPushConstant, pushConstantSize);
    }

    pCommandList->dispatch(groupsX, groupsY, groupsZ);
}

void RhiRtComposePass::RecordDispatchIndirect(nvrhi::ICommandList *pCommandList,
                                              nvrhi::IComputePipeline *pPipeline,
                                              std::initializer_list<nvrhi::IBindingSet *> sets,
                                              nvrhi::IBuffer *pIndirectBuffer,
                                              uint64_t offsetBytes,
                                              const uint32_t *pPushConstant,
                                              uint32_t pushConstantSize)
{
    nvrhi::ComputeState state;
    state.setPipeline(pPipeline);
    state.setIndirectParams(pIndirectBuffer);

    for (nvrhi::IBindingSet *pSet : sets)
    {
        state.addBindingSet(pSet);
    }

    pCommandList->setComputeState(state);

    if (pPushConstant != nullptr)
    {
        pCommandList->setPushConstants(pPushConstant, pushConstantSize);
    }

    pCommandList->dispatchIndirect(static_cast<uint32_t>(offsetBytes));
}

bool RhiRtComposePass::LoadShader(const char *pFileName, nvrhi::ShaderType type, nvrhi::ShaderHandle &result)
{
    const std::string path = shaderFolderPath + pFileName;

    // The helper stays silent about a missing or unreadable blob, so that this class keeps its own
    // warning and its 'created == false' path (RhiPipeline.h).
    result = rhi::loadShader(device, path, type, pFileName);
    if (result == nullptr)
    {
        LogMessage(print, "Warning: RHI: cannot load the compose pass shader \"" + path + "\"");
        return false;
    }

    return true;
}
