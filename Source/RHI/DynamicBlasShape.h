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

#include <algorithm>
#include <cstdint>
#include <vector>

namespace qray::rhi
{

inline bool DynamicShapeFits(const std::vector<uint32_t> &envelope, const std::vector<uint32_t> &current)
{
    if (envelope.size() % 5 != 0 || current.size() % 5 != 0 || current.size() > envelope.size())
    {
        return false;
    }

    for (size_t i = 0; i < current.size(); i += 5)
    {
        if (current[i] > envelope[i] || current[i + 1] > envelope[i + 1] ||
            current[i + 2] != envelope[i + 2] || current[i + 3] != envelope[i + 3] ||
            current[i + 4] != envelope[i + 4])
        {
            return false;
        }
    }

    return true;
}

inline void BuildSortedShapeCounts(const std::vector<uint32_t> &shape, std::vector<uint32_t> &outSortedCounts)
{
    const size_t count = shape.size() / 5;
    outSortedCounts.resize(count);
    for (size_t i = 0; i < count; i++)
    {
        outSortedCounts[i] = shape[i * 5];
    }
    std::sort(outSortedCounts.begin(), outSortedCounts.end(), [](uint32_t a, uint32_t b) { return a > b; });
}

inline bool DynamicShapeSortedFitsCached(const std::vector<uint32_t> &sortedEnvelopeCounts,
                                         const std::vector<uint32_t> &current,
                                         std::vector<uint32_t> &currentScratch)
{
    if (current.size() % 5 != 0)
    {
        return false;
    }

    const size_t geometryCount = current.size() / 5;
    if (geometryCount > sortedEnvelopeCounts.size())
    {
        return false;
    }

    if (geometryCount == 0)
    {
        return true;
    }

    currentScratch.resize(geometryCount);
    for (size_t i = 0; i < geometryCount; i++)
    {
        currentScratch[i] = current[i * 5];
    }

    std::sort(currentScratch.begin(), currentScratch.end(), [](uint32_t a, uint32_t b) { return a > b; });

    for (size_t i = 0; i < geometryCount; i++)
    {
        if (currentScratch[i] > sortedEnvelopeCounts[i])
        {
            return false;
        }
    }

    return true;
}

// The rank-wise dominance test behind `rt_dyn_blas_sorted`: the envelope's geometry count and its
// primitive counts sorted in descending order must dominate the current list's, so any reordering
// of the list fits. A BLAS allocation is a function of its geometry count and its per-geometry
// primitive counts (for a non-indexed geometry that count is the vertex count's quotient, which the
// envelope element carries; the stride, the vertex format and the transform presence do not enter
// vkGetAccelerationStructureBuildSizesKHR), and rank-wise dominance of the counts implies
// the current primitive sum is at most the envelope's, so a build this test accepts always fits the
// create-time allocation. The identity fields are not compared: the stride and the vertex format
// are invariants of the filter key (VertexCollector) and of MakeGeometryDesc, and the transform
// presence only selects a matrix address in the build range.
inline bool DynamicShapeSortedFits(const std::vector<uint32_t> &envelope, const std::vector<uint32_t> &current)
{
    if (envelope.size() % 5 != 0 || current.size() % 5 != 0 || current.size() > envelope.size())
    {
        return false;
    }

    const size_t geometryCount = current.size() / 5;

    if (geometryCount == 0)
    {
        return true;
    }

    std::vector<uint32_t> envelopeCounts(envelope.size() / 5);
    std::vector<uint32_t> currentCounts(geometryCount);

    for (size_t i = 0; i < envelopeCounts.size(); i++)
    {
        envelopeCounts[i] = envelope[i * 5];
    }
    for (size_t i = 0; i < geometryCount; i++)
    {
        currentCounts[i] = current[i * 5];
    }

    const auto greater = [](uint32_t a, uint32_t b) { return a > b; };

    std::sort(envelopeCounts.begin(), envelopeCounts.end(), greater);
    std::sort(currentCounts.begin(), currentCounts.end(), greater);

    for (size_t i = 0; i < geometryCount; i++)
    {
        if (currentCounts[i] > envelopeCounts[i])
        {
            return false;
        }
    }

    return true;
}

inline void MergeMonotonicPeakCounts(const std::vector<uint32_t> &currentShape,
                                     std::vector<uint32_t> &peakPrims,
                                     std::vector<uint32_t> &peakVerts,
                                     std::vector<uint32_t> &scratchPrims,
                                     std::vector<uint32_t> &scratchVerts)
{
    const size_t currentCount = currentShape.size() / 5;
    scratchPrims.resize(currentCount);
    scratchVerts.resize(currentCount);
    for (size_t i = 0; i < currentCount; i++)
    {
        scratchPrims[i] = currentShape[i * 5 + 0];
        scratchVerts[i] = currentShape[i * 5 + 1];
    }

    const auto greater = [](uint32_t a, uint32_t b) { return a > b; };
    std::sort(scratchPrims.begin(), scratchPrims.end(), greater);
    std::sort(scratchVerts.begin(), scratchVerts.end(), greater);

    const size_t mergedCount = std::max(peakPrims.size(), currentCount);
    peakPrims.resize(mergedCount, 0u);
    peakVerts.resize(mergedCount, 0u);
    for (size_t i = 0; i < currentCount; i++)
    {
        peakPrims[i] = std::max(peakPrims[i], scratchPrims[i]);
        peakVerts[i] = std::max(peakVerts[i], scratchVerts[i]);
    }
}

}
