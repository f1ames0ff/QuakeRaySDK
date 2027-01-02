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
// Pure CPU helpers for optional VK_EXT_opacity_micromap (OMM) eligibility,
// subdivision selection, 4-state micro-triangle packing, special-index folding,
// and usage-count aggregation.

#pragma once

#include <cstdint>
#include <vector>

namespace qray
{

enum class Omm4State : uint8_t
{
    Transparent        = 0u,
    Opaque             = 1u,
    UnknownTransparent = 2u,
    UnknownOpaque      = 3u,
};

constexpr int32_t kOmmSpecialIndexFullyTransparent        = -1;
constexpr int32_t kOmmSpecialIndexFullyOpaque             = -2;
constexpr int32_t kOmmSpecialIndexFullyUnknownTransparent = -3;
constexpr int32_t kOmmSpecialIndexFullyUnknownOpaque      = -4;

constexpr uint32_t kOmmMaxSubdivisionLevel = 5u;

struct OmmUsageCount
{
    uint32_t count = 0u;
    uint32_t subdivisionLevel = 0u;
    uint32_t format = 2u; // OC1_4_State
};

struct OmmPackedTriangle
{
    int32_t index = kOmmSpecialIndexFullyUnknownOpaque;
    uint32_t subdivisionLevel = 0u;
    std::vector<uint32_t> words;
};

struct OmmPackResult
{
    std::vector<uint32_t> dataWords;
    std::vector<int32_t> triangleIndices;
    std::vector<uint32_t> triangleDataOffsetsBytes;
    std::vector<OmmUsageCount> usageCounts;
};

bool IsGeometryEligibleForOmm(uint32_t filterFlags, uint32_t geomInstFlags, bool isAnimated) noexcept;

uint32_t SelectOmmSubdivisionLevel(float uvSpanTexels, uint32_t maxSupportedLevel) noexcept;

uint32_t GetOmmMicroTriangleCount(uint32_t subdivisionLevel) noexcept;

Omm4State ClassifyOmmMicroTriangle4State(float minAlphaTestValue, float maxAlphaTestValue) noexcept;

OmmPackedTriangle PackOmm4StateTriangle(const Omm4State *pStates,
                                        uint32_t stateCount,
                                        uint32_t subdivisionLevel);

OmmPackResult PackOmm4StateMicromap(const std::vector<std::vector<Omm4State>> &triangleStates,
                                     const std::vector<uint32_t> &subdivisionLevels);

std::vector<OmmUsageCount> BuildOmmUsageCounts(const std::vector<int32_t> &triangleIndices,
                                               const std::vector<uint32_t> &subdivisionLevels,
                                               uint32_t format = 2u);

} // namespace qray
