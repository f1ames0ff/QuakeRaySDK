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

#include "HaltonSequence.h"

#include <array>

namespace
{

constexpr uint32_t kJitterPeriod = 128u;

constexpr float RadicalInverse(uint32_t oneBasedIndex, uint32_t base) noexcept
{
    uint32_t reversed = 0u;
    uint32_t denominator = 1u;

    for (uint32_t value = oneBasedIndex; value > 0u; value /= base)
    {
        reversed = reversed * base + (value % base);
        denominator *= base;
    }

    return static_cast<float>(reversed) / static_cast<float>(denominator);
}

consteval std::array<QrFloat2D, kJitterPeriod> BuildHalton23Table() noexcept
{
    std::array<QrFloat2D, kJitterPeriod> table{};
    for (uint32_t i = 0u; i < kJitterPeriod; ++i)
    {
        const uint32_t sampleIndex = i + 1u;
        table[i] = QrFloat2D{{
            RadicalInverse(sampleIndex, 2u) - 0.5f,
            RadicalInverse(sampleIndex, 3u) - 0.5f,
        }};
    }
    return table;
}

constexpr std::array<QrFloat2D, kJitterPeriod> kHalton23Jitter = BuildHalton23Table();

} // namespace

QrFloat2D qray::HaltonSequence::GetJitter_Halton23(uint32_t frameId)
{
    return kHalton23Jitter[frameId % kJitterPeriod];
}
