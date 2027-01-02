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

#include "OpacityMicromap.h"

#include "Generated/ShaderCommonC.h"
#include "VertexCollectorFilter.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace qray
{

namespace
{
int32_t StateToSpecialIndex(Omm4State state) noexcept
{
    switch (state)
    {
    case Omm4State::Transparent:        return kOmmSpecialIndexFullyTransparent;
    case Omm4State::Opaque:             return kOmmSpecialIndexFullyOpaque;
    case Omm4State::UnknownTransparent: return kOmmSpecialIndexFullyUnknownTransparent;
    case Omm4State::UnknownOpaque:      return kOmmSpecialIndexFullyUnknownOpaque;
    }
    return kOmmSpecialIndexFullyUnknownOpaque;
}
} // namespace

bool IsGeometryEligibleForOmm(uint32_t filterFlags, uint32_t geomInstFlags, bool isAnimated) noexcept
{
    if (isAnimated)
    {
        return false;
    }
    const uint32_t alphaTestedBit = static_cast<uint32_t>(VertexCollectorFilterTypeFlagBits::PT_ALPHA_TESTED);
    if ((filterFlags & alphaTestedBit) == 0u)
    {
        return false;
    }
    const uint32_t glassBits = static_cast<uint32_t>(VertexCollectorFilterTypeFlagBits::PT_GLASS);
    if ((filterFlags & glassBits) == glassBits)
    {
        return false;
    }
    const uint32_t excludedGeomFlags =
        static_cast<uint32_t>(GEOM_INST_FLAG_MEDIA_TYPE_GLASS) |
        static_cast<uint32_t>(GEOM_INST_FLAG_ALPHA_TRANSMISSION);
    return (geomInstFlags & excludedGeomFlags) == 0u;
}

uint32_t SelectOmmSubdivisionLevel(float uvSpanTexels, uint32_t maxSupportedLevel) noexcept
{
    const uint32_t cap = std::min(maxSupportedLevel, kOmmMaxSubdivisionLevel);
    if (cap == 0u || !std::isfinite(uvSpanTexels) || uvSpanTexels <= 1.0f)
    {
        return 0u;
    }
    const float rawLevel = std::ceil(std::log2(uvSpanTexels));
    if (rawLevel <= 0.0f)
    {
        return 0u;
    }
    return std::min(static_cast<uint32_t>(rawLevel), cap);
}

uint32_t GetOmmMicroTriangleCount(uint32_t subdivisionLevel) noexcept
{
    const uint32_t clamped = std::min(subdivisionLevel, kOmmMaxSubdivisionLevel);
    return 1u << (clamped * 2u);
}

Omm4State ClassifyOmmMicroTriangle4State(float minAlphaTestValue, float maxAlphaTestValue) noexcept
{
    if (!std::isfinite(minAlphaTestValue) || !std::isfinite(maxAlphaTestValue))
    {
        return Omm4State::UnknownOpaque;
    }
    if (maxAlphaTestValue < 0.5f)
    {
        return Omm4State::Transparent;
    }
    if (minAlphaTestValue >= 0.5f)
    {
        return Omm4State::Opaque;
    }
    const float mid = 0.5f * (minAlphaTestValue + maxAlphaTestValue);
    return (mid < 0.5f) ? Omm4State::UnknownTransparent : Omm4State::UnknownOpaque;
}

OmmPackedTriangle PackOmm4StateTriangle(const Omm4State *pStates,
                                        uint32_t stateCount,
                                        uint32_t subdivisionLevel)
{
    OmmPackedTriangle out;
    out.subdivisionLevel = std::min(subdivisionLevel, kOmmMaxSubdivisionLevel);
    const uint32_t expectedCount = GetOmmMicroTriangleCount(out.subdivisionLevel);
    if (pStates == nullptr || stateCount < expectedCount)
    {
        out.index = kOmmSpecialIndexFullyUnknownOpaque;
        return out;
    }

    const Omm4State first = pStates[0];
    bool uniform = true;
    for (uint32_t i = 1u; i < expectedCount; i++)
    {
        if (pStates[i] != first)
        {
            uniform = false;
            break;
        }
    }
    if (uniform)
    {
        out.index = StateToSpecialIndex(first);
        return out;
    }

    const uint32_t wordCount = (expectedCount + 15u) / 16u;
    out.words.assign(wordCount, 0u);
    for (uint32_t i = 0u; i < expectedCount; i++)
    {
        const uint32_t wordIdx = i >> 4u;
        const uint32_t bitShift = (i & 15u) << 1u;
        out.words[wordIdx] |= (static_cast<uint32_t>(pStates[i]) & 3u) << bitShift;
    }
    out.index = 0;
    return out;
}

OmmPackResult PackOmm4StateMicromap(const std::vector<std::vector<Omm4State>> &triangleStates,
                                     const std::vector<uint32_t> &subdivisionLevels)
{
    OmmPackResult out;
    const size_t triCount = triangleStates.size();
    out.triangleIndices.reserve(triCount);
    out.triangleDataOffsetsBytes.reserve(triCount);

    int32_t nextArrayIndex = 0;
    for (size_t i = 0u; i < triCount; i++)
    {
        const uint32_t level = (i < subdivisionLevels.size()) ? subdivisionLevels[i] : 0u;
        const OmmPackedTriangle packed = PackOmm4StateTriangle(
            triangleStates[i].data(),
            static_cast<uint32_t>(triangleStates[i].size()),
            level);
        if (packed.index < 0)
        {
            out.triangleIndices.push_back(packed.index);
            out.triangleDataOffsetsBytes.push_back(0u);
            continue;
        }
        out.triangleIndices.push_back(nextArrayIndex++);
        out.triangleDataOffsetsBytes.push_back(static_cast<uint32_t>(out.dataWords.size() * sizeof(uint32_t)));
        out.dataWords.insert(out.dataWords.end(), packed.words.begin(), packed.words.end());
    }

    out.usageCounts = BuildOmmUsageCounts(out.triangleIndices, subdivisionLevels, 2u);
    return out;
}

std::vector<OmmUsageCount> BuildOmmUsageCounts(const std::vector<int32_t> &triangleIndices,
                                               const std::vector<uint32_t> &subdivisionLevels,
                                               uint32_t format)
{
    std::array<uint32_t, kOmmMaxSubdivisionLevel + 1u> counts{};
    for (size_t i = 0u; i < triangleIndices.size(); i++)
    {
        if (triangleIndices[i] < 0)
        {
            continue;
        }
        const uint32_t rawLevel = (i < subdivisionLevels.size()) ? subdivisionLevels[i] : 0u;
        const uint32_t level = std::min(rawLevel, kOmmMaxSubdivisionLevel);
        counts[level]++;
    }

    std::vector<OmmUsageCount> out;
    for (uint32_t level = 0u; level <= kOmmMaxSubdivisionLevel; level++)
    {
        if (counts[level] > 0u)
        {
            out.push_back(OmmUsageCount{ counts[level], level, format });
        }
    }
    return out;
}

} // namespace qray
