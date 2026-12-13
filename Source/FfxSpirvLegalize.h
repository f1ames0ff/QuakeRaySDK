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

#include <cstddef>
#include <cstdint>
#include <vector>

namespace qray
{
namespace FidelityFX
{

// Legalizes SPIR-V shaders that declare OpTypeImage with a 16-bit half sampled type
// (violating VUID-StandaloneSpirv-OpTypeImage-04656). Returns true and writes patched words
// into `outWords` only when at least one half-sampled OpTypeImage was rewritten.
bool LegalizeHalfSampledImageSpirv(const uint32_t *words,
                                   size_t wordCount,
                                   std::vector<uint32_t> &outWords);

}
}
