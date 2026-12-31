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

#include <cstdio>
#include <cstdlib>
#include <vector>

namespace
{
using namespace qray;

void Check(bool cond, const char *msg)
{
    if (!cond)
    {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::exit(1);
    }
}

void TestEligibility()
{
    const uint32_t opaque = static_cast<uint32_t>(VertexCollectorFilterTypeFlagBits::PT_OPAQUE);
    const uint32_t alphaTested = static_cast<uint32_t>(VertexCollectorFilterTypeFlagBits::PT_ALPHA_TESTED);
    const uint32_t glass = static_cast<uint32_t>(VertexCollectorFilterTypeFlagBits::PT_GLASS);

    Check(!IsGeometryEligibleForOmm(opaque, 0u, false), "opaque geometry excluded");
    Check(IsGeometryEligibleForOmm(alphaTested, 0u, false), "static cutout eligible");
    Check(!IsGeometryEligibleForOmm(alphaTested, 0u, true), "animated cutout excluded");
    Check(!IsGeometryEligibleForOmm(alphaTested | glass, 0u, false), "glass cutout excluded");
    Check(!IsGeometryEligibleForOmm(alphaTested, GEOM_INST_FLAG_MEDIA_TYPE_GLASS, false), "glass flag excluded");
    Check(!IsGeometryEligibleForOmm(alphaTested, GEOM_INST_FLAG_ALPHA_TRANSMISSION, false),
          "alpha transmission excluded");
}

void TestSubdivisionSelection()
{
    Check(SelectOmmSubdivisionLevel(0.5f, 5u) == 0u, "sub-texel selects level 0");
    Check(SelectOmmSubdivisionLevel(1.0f, 5u) == 0u, "1 texel selects level 0");
    Check(SelectOmmSubdivisionLevel(2.0f, 5u) == 1u, "2 texels selects level 1");
    Check(SelectOmmSubdivisionLevel(4.0f, 5u) == 2u, "4 texels selects level 2");
    Check(SelectOmmSubdivisionLevel(100.0f, 3u) == 3u, "capped at maxSupportedLevel");
    Check(SelectOmmSubdivisionLevel(1000.0f, 9u) == kOmmMaxSubdivisionLevel, "capped at OMM max level 5");
    Check(GetOmmMicroTriangleCount(0u) == 1u, "level 0 has 1 micro-triangle");
    Check(GetOmmMicroTriangleCount(2u) == 16u, "level 2 has 16 micro-triangles");
    Check(GetOmmMicroTriangleCount(5u) == 1024u, "level 5 has 1024 micro-triangles");
}

void TestClassifyAndPack()
{
    Check(ClassifyOmmMicroTriangle4State(0.0f, 0.49f) == Omm4State::Transparent, "classify transparent");
    Check(ClassifyOmmMicroTriangle4State(0.5f, 1.0f) == Omm4State::Opaque, "classify opaque");
    Check(ClassifyOmmMicroTriangle4State(0.0f, 0.6f) == Omm4State::UnknownTransparent, "classify unknown transparent");
    Check(ClassifyOmmMicroTriangle4State(0.4f, 1.0f) == Omm4State::UnknownOpaque, "classify unknown opaque");

    const std::vector<std::vector<Omm4State>> tris = {
        { Omm4State::Transparent, Omm4State::Transparent, Omm4State::Transparent, Omm4State::Transparent },
        { Omm4State::Opaque, Omm4State::Opaque, Omm4State::Opaque, Omm4State::Opaque },
        { Omm4State::UnknownTransparent, Omm4State::UnknownTransparent, Omm4State::UnknownTransparent, Omm4State::UnknownTransparent },
        { Omm4State::UnknownOpaque, Omm4State::UnknownOpaque, Omm4State::UnknownOpaque, Omm4State::UnknownOpaque },
        { Omm4State::Transparent, Omm4State::Opaque, Omm4State::UnknownTransparent, Omm4State::UnknownOpaque },
    };
    const std::vector<uint32_t> levels = { 1u, 1u, 1u, 1u, 1u };

    const OmmPackResult packed = PackOmm4StateMicromap(tris, levels);
    Check(packed.triangleIndices.size() == 5u, "5 triangle indices emitted");
    Check(packed.triangleIndices[0] == kOmmSpecialIndexFullyTransparent, "special index -1");
    Check(packed.triangleIndices[1] == kOmmSpecialIndexFullyOpaque, "special index -2");
    Check(packed.triangleIndices[2] == kOmmSpecialIndexFullyUnknownTransparent, "special index -3");
    Check(packed.triangleIndices[3] == kOmmSpecialIndexFullyUnknownOpaque, "special index -4");
    Check(packed.triangleIndices[4] == 0, "mixed triangle assigned index 0");
    Check(packed.dataWords.size() == 1u, "4x2-bit states fit in 1 word");
    const uint32_t expectedWord =
        (uint32_t(Omm4State::Transparent) << 0u) |
        (uint32_t(Omm4State::Opaque) << 2u) |
        (uint32_t(Omm4State::UnknownTransparent) << 4u) |
        (uint32_t(Omm4State::UnknownOpaque) << 6u);
    Check(packed.dataWords[0] == expectedWord, "2-bit OC1_4_State packing exact");
    Check(packed.usageCounts.size() == 1u && packed.usageCounts[0].count == 1u &&
              packed.usageCounts[0].subdivisionLevel == 1u && packed.usageCounts[0].format == 2u,
          "usage count aggregates only non-special triangles");
}
} // namespace

int main()
{
    TestEligibility();
    TestSubdivisionSelection();
    TestClassifyAndPack();
    std::printf("OpacityMicromapTests PASSED\n");
    return 0;
}
