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
// Access profiles of the shared light-source set (DESC_SET_LIGHT_SOURCES, "set 6").
//
// The set carries eleven bindings that some pass writes: the light statistics (6), the ReSTIR
// reservoirs (17), the light-volume probes (18), the world radiance cache (19), the transparency
// froxels (20), the light-volume hit records (21), the radiance-cache active tags (22), the WRC
// active cells / indirect arguments (24, 25) and the two octahedral light-volume atlases (27, 28).
// Binding all of them as UAVs into every consumer (the pre-fix behaviour) made every reader a
// potential writer for NVRHI's hazard tracking - a UAV barrier between every two consumer passes -
// and exposed the atlases as storage images where id Tech 8 binds read-only views.
//
// RhiRtDirectPass now builds one binding layout + per-frame set per profile below; a binding is a
// UAV (Texture_UAV / StructuredBuffer_UAV) only in the profiles whose mask has it, otherwise an SRV
// (sampled image / read-only storage buffer). Each consumer pass binds the profile named in
// `LightSetConsumer`. The shader side mirrors the masks with the QR_*_WRITEABLE opt-ins in
// LightVolumeGpu.hlsli, RadianceCache.hlsli and TRANSPARENCY_FROXELS_WRITEABLE in
// TransparencyFroxels.hlsli; Tests/LightSetAccessTests.cpp checks every consumer shader's
// reflection against this table.

#pragma once

#include <cstdint>

#include "../Generated/ShaderCommonC.h"

namespace qray::rhi
{

enum class LightSetAccess : uint32_t
{
    // Every writable binding as an SRV / sampled image: reflect/refract, indirect specular,
    // GI upscale, volumetric smoke, raster smoke/particles, GPU particles / fluid resolve.
    ReadOnly = 0,
    // RtRaygenDirect (+ initial candidate pass): q2AccumulateLightStats (6) and ReSTIR reservoirs (17).
    DirectRestir,
    // RtQ2Indirect: q2AccumulateLightStats (6) and q2RadianceCachePut (19 + 22).
    IndirectWrc,
    // CmFinalGather: q2RadianceCacheGetOrClaimSlot exchanges radianceCacheActiveTags (22) only.
    FinalGatherClaim,
    // CmWrcWarmupShade: q2RadianceCacheCommitClaimed writes radianceCache (19) only.
    WrcWarmup,
    // CmLightShaftVolume: writes transparencyFroxels (20) only.
    FroxelFill,
    // Light-volume trace / prepare-indirect / shade / integrate (compute-only, async-compute
    // eligible): writes the 8 light-volume & WRC resources (18, 19, 21, 22, 24, 25, 27, 28).
    // Layout omits ShaderType::Pixel so NVRHI transitions SRVs to NonPixelShaderResource on
    // CommandQueue::Compute (no FRAGMENT_SHADER stage bits).
    LightVolumeWriter,
    Count
};

constexpr uint32_t LIGHT_SET_ACCESS_COUNT = static_cast<uint32_t>(LightSetAccess::Count);

constexpr uint32_t LightSetBindingBit(uint32_t binding)
{
    return binding < 32u ? (1u << binding) : 0u;
}

// The eleven bindings any profile may expose as UAV, in binding order.
constexpr uint32_t LIGHT_SET_WRITABLE_BINDINGS[] =
{
    BINDING_LIGHT_SOURCES_Q2_LIGHT_STATS,
    BINDING_LIGHT_SOURCES_Q2_RESTIR_RESERVOIRS,
    BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_PROBES,
    BINDING_LIGHT_SOURCES_Q2_RADIANCE_CACHE,
    BINDING_LIGHT_SOURCES_Q2_TRANSPARENCY_FROXELS,
    BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_HITS,
    BINDING_LIGHT_SOURCES_Q2_RADIANCE_CACHE_ACTIVE,
    BINDING_LIGHT_SOURCES_Q2_WRC_ACTIVE_CELLS,
    BINDING_LIGHT_SOURCES_Q2_WRC_INDIRECT_ARGS,
    BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_COLOR,
    BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_VIS,
};

constexpr uint32_t LIGHT_SET_WRITABLE_BINDING_COUNT =
    static_cast<uint32_t>(sizeof(LIGHT_SET_WRITABLE_BINDINGS) / sizeof(LIGHT_SET_WRITABLE_BINDINGS[0]));

// The two atlas bindings are textures: UAV means a storage image (RWTexture2D), SRV a sampled
// image (Texture2D). Everything else in the writable list is a structured buffer, which NVRHI's
// Vulkan backend maps to VK_DESCRIPTOR_TYPE_STORAGE_BUFFER in both forms.
constexpr bool LightSetBindingIsTexture(uint32_t binding)
{
    return binding == BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_COLOR ||
           binding == BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_VIS;
}

constexpr bool LightSetIsAsyncComputeProfile(LightSetAccess access)
{
    return access == LightSetAccess::LightVolumeWriter;
}

constexpr uint32_t LightSetWriteMask(LightSetAccess access)
{
    switch (access)
    {
        case LightSetAccess::ReadOnly:
            return 0u;
        case LightSetAccess::DirectRestir:
            return LightSetBindingBit(BINDING_LIGHT_SOURCES_Q2_LIGHT_STATS) |
                   LightSetBindingBit(BINDING_LIGHT_SOURCES_Q2_RESTIR_RESERVOIRS);
        case LightSetAccess::IndirectWrc:
            return LightSetBindingBit(BINDING_LIGHT_SOURCES_Q2_LIGHT_STATS) |
                   LightSetBindingBit(BINDING_LIGHT_SOURCES_Q2_RADIANCE_CACHE) |
                   LightSetBindingBit(BINDING_LIGHT_SOURCES_Q2_RADIANCE_CACHE_ACTIVE);
        case LightSetAccess::FinalGatherClaim:
            return LightSetBindingBit(BINDING_LIGHT_SOURCES_Q2_RADIANCE_CACHE_ACTIVE);
        case LightSetAccess::WrcWarmup:
            return LightSetBindingBit(BINDING_LIGHT_SOURCES_Q2_RADIANCE_CACHE);
        case LightSetAccess::FroxelFill:
            return LightSetBindingBit(BINDING_LIGHT_SOURCES_Q2_TRANSPARENCY_FROXELS);
        case LightSetAccess::LightVolumeWriter:
            return LightSetBindingBit(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_PROBES) |
                   LightSetBindingBit(BINDING_LIGHT_SOURCES_Q2_RADIANCE_CACHE) |
                   LightSetBindingBit(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_HITS) |
                   LightSetBindingBit(BINDING_LIGHT_SOURCES_Q2_RADIANCE_CACHE_ACTIVE) |
                   LightSetBindingBit(BINDING_LIGHT_SOURCES_Q2_WRC_ACTIVE_CELLS) |
                   LightSetBindingBit(BINDING_LIGHT_SOURCES_Q2_WRC_INDIRECT_ARGS) |
                   LightSetBindingBit(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_COLOR) |
                   LightSetBindingBit(BINDING_LIGHT_SOURCES_Q2_LIGHT_VOLUME_OCTA_VIS);
        case LightSetAccess::Count:
            break;
    }
    return 0u;
}

constexpr bool LightSetBindingIsUav(LightSetAccess access, uint32_t binding)
{
    return (LightSetWriteMask(access) & LightSetBindingBit(binding)) != 0u;
}

constexpr uint32_t LightSetUavCount(LightSetAccess access)
{
    uint32_t count = 0u;
    for (uint32_t binding : LIGHT_SET_WRITABLE_BINDINGS)
    {
        count += LightSetBindingIsUav(access, binding) ? 1u : 0u;
    }
    return count;
}

// The profile each consumer pass binds. The pass code passes exactly these constants to
// RhiRtDirectPass::GetLightLayout / GetLightSet, and the regression test checks each consumer
// shader's reflected set against the same constants.
namespace LightSetConsumer
{
constexpr LightSetAccess DirectTrace = LightSetAccess::DirectRestir;
constexpr LightSetAccess LightVolume = LightSetAccess::LightVolumeWriter;
constexpr LightSetAccess IndirectTrace = LightSetAccess::IndirectWrc;
constexpr LightSetAccess FinalGather = LightSetAccess::FinalGatherClaim;
constexpr LightSetAccess WrcWarmupShade = LightSetAccess::WrcWarmup;
constexpr LightSetAccess GiUpscale = LightSetAccess::ReadOnly;
constexpr LightSetAccess IndirectSpecular = LightSetAccess::ReadOnly;
constexpr LightSetAccess ReflRefr = LightSetAccess::ReadOnly;
constexpr LightSetAccess LightShaftVolume = LightSetAccess::FroxelFill;
constexpr LightSetAccess RasterOverlay = LightSetAccess::ReadOnly;
constexpr LightSetAccess VolumetricSmoke = LightSetAccess::ReadOnly;
constexpr LightSetAccess GpuParticles = LightSetAccess::ReadOnly;
} // namespace LightSetConsumer

static_assert(LIGHT_SET_WRITABLE_BINDING_COUNT == 11u, "set 6 exposes eleven writable bindings");
static_assert(LightSetUavCount(LightSetAccess::ReadOnly) == 0u, "read-only light set must not expose UAVs");
static_assert(LightSetUavCount(LightSetAccess::DirectRestir) == 2u, "direct ReSTIR writes stats + reservoirs only");
static_assert(LightSetUavCount(LightSetAccess::IndirectWrc) == 3u, "indirect RT writes stats + WRC + active tags only");
static_assert(LightSetUavCount(LightSetAccess::FinalGatherClaim) == 1u, "final gather writes WRC active tags only");
static_assert(LightSetUavCount(LightSetAccess::WrcWarmup) == 1u, "WRC warmup writes radiance cache only");
static_assert(LightSetUavCount(LightSetAccess::FroxelFill) == 1u, "light-shaft volume writes froxels only");
static_assert(LightSetUavCount(LightSetAccess::LightVolumeWriter) == 8u, "light-volume writer keeps its 8 UAVs only");

} // namespace qray::rhi
