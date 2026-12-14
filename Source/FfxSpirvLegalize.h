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

#pragma once

#include <vulkan/vulkan.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace qray
{
namespace FidelityFX
{

// Returns true when physDevice is driven by Mesa RADV (requires SPIR-V shader legalization).
bool QueryIsMesaRadv(VkPhysicalDevice physDevice);

// Returns a vkGetDeviceProcAddr wrapper that legalizes incoming FidelityFX SPIR-V modules on
// Mesa RADV, or raw vkGetDeviceProcAddr on other drivers.
PFN_vkGetDeviceProcAddr SelectFfxDeviceProcAddr(VkPhysicalDevice physDevice);

// Legalizes SPIR-V shaders that declare OpTypeImage with a 16-bit half sampled type
// (violating VUID-StandaloneSpirv-OpTypeImage-04656). Returns true and writes patched words
// into `outWords` only when at least one half-sampled OpTypeImage was rewritten.
bool LegalizeHalfSampledImageSpirv(const uint32_t *words,
                                   size_t wordCount,
                                   std::vector<uint32_t> &outWords);

// Legalizes SPIR-V shaders that declare a sampled (Sampled=1) OpTypeImage with a 64-bit
// unsigned integer sampled type (e.g. R32G32_UINT bound as Texture2D<uint64_t>), which
// Mesa RADV's spirv_to_nir rejects, by fetching v4uint and packing uvec2 into uint64.
bool LegalizeInt64SampledImageSpirv(const uint32_t *words,
                                    size_t wordCount,
                                    std::vector<uint32_t> &outWords);

// Runs all RADV compatibility SPIR-V legalizations needed by AMD FidelityFX providers.
bool LegalizeFfxSpirvForRadv(const uint32_t *words,
                             size_t wordCount,
                             std::vector<uint32_t> &outWords);

}
}
