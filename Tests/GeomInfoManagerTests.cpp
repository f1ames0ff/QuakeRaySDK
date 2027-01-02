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

#include "GeomInfoManager.h"
#include "VertexCollectorFilterType.h"

#include <cstdio>
#include <cstring>

namespace
{

bool Check(bool condition, const char *message)
{
    if (!condition)
    {
        std::fprintf(stderr, "FAIL: %s\n", message);
        return false;
    }
    return true;
}

bool TestMaterialWritesPreserveNeighboursAndSyncSlots()
{
    using namespace qray;
    using FT = VertexCollectorFilterTypeFlagBits;

    VertexCollectorFilterTypeFlags_Init();
    GeomInfoManager mgr{ HostMemoryTestTag{} };

    const VertexCollectorFilterTypeFlags flags =
        FT::CF_STATIC_NON_MOVABLE | FT::PT_OPAQUE | FT::PV_WORLD_0;
    const uint32_t localIndex = 0u;
    const uint32_t globalOffset = VertexCollectorFilterTypeFlags_GetOffsetInGlobalArray(flags);

    ShGeometryInstance src = {};
    src.baseVertexIndex = 0u;
    src.baseIndexIndex = 0u;
    src.vertexCount = 6u;
    src.indexCount = 6u;
    src.flags = GEOM_INST_FLAG_GENERATE_NORMALS | GEOM_INST_FLAG_INVERTED_NORMALS;
    src.portalIndex = 0x12345678u;
    src.clusterOverride = 0x9ABCDEF0u;
    const uint32_t simpleIdx = mgr.WriteGeomInfo(0u, 100ull, localIndex, flags, src);

    const MaterialTextures layer0 = { 11u, 12u, 13u };
    const MaterialTextures layer1 = { 21u, 22u, 23u };
    const MaterialTextures layer2 = { 31u, 32u, 33u };
    mgr.WriteStaticGeomInfoMaterials(simpleIdx, 0u, layer0);
    mgr.WriteStaticGeomInfoMaterials(simpleIdx, 1u, layer1);
    mgr.WriteStaticGeomInfoMaterials(simpleIdx, 2u, layer2);

    mgr.FlushStaticStagingForFrame(0u);
    mgr.FlushStaticStagingForFrame(1u);

    for (uint32_t slot = 0u; slot < MAX_FRAMES_IN_FLIGHT; slot++)
    {
        const ShGeometryInstance &g = mgr.GetStagingData(slot)[globalOffset + localIndex];
        if (!Check(g.materials0A == 11u && g.materials0B == 12u && g.materials0C == 13u,
                   "layer 0 materials written to slot"))
        {
            return false;
        }
        if (!Check(g.materials1A == 21u && g.materials1B == 22u,
                   "layer 1 materials written to slot"))
        {
            return false;
        }
        if (!Check(g.materials2A == 31u && g.materials2B == 32u,
                   "layer 2 materials written to slot"))
        {
            return false;
        }
        if (!Check(g.portalIndex == 0x12345678u,
                   "layer 1 write must preserve portalIndex"))
        {
            return false;
        }
        if (!Check(g.clusterOverride == 0x9ABCDEF0u,
                   "layer 2 write must preserve clusterOverride"))
        {
            return false;
        }
    }

    StaticGeomMaterialPatch patch = {};
    patch.updateFlags = true;
    patch.materialFlags = GEOM_INST_FLAG_REFLECT | GEOM_INST_FLAG_EXACT_NORMALS;
    patch.updatePbrScalars = true;
    patch.defaultRoughness = 0.25f;
    patch.defaultMetallicity = 0.75f;
    patch.defaultEmission = 3.5f;
    mgr.UpdateStaticGeomMaterial(simpleIdx, patch);

    mgr.FlushStaticStagingForFrame(0u);
    const ShGeometryInstance &g0 = mgr.GetStagingData(0u)[globalOffset + localIndex];
    const ShGeometryInstance &g1Before = mgr.GetStagingData(1u)[globalOffset + localIndex];
    if (!Check(g1Before.defaultRoughness == 0.0f,
               "unflushed frame slot 1 must not be mutated early"))
    {
        return false;
    }

    mgr.FlushStaticStagingForFrame(1u);
    const ShGeometryInstance &g1 = mgr.GetStagingData(1u)[globalOffset + localIndex];
    const uint32_t expectedFlags =
        GEOM_INST_FLAG_GENERATE_NORMALS | GEOM_INST_FLAG_INVERTED_NORMALS |
        GEOM_INST_FLAG_REFLECT | GEOM_INST_FLAG_EXACT_NORMALS;
    return Check(g0.flags == expectedFlags && g1.flags == expectedFlags,
                 "UpdateStaticGeomMaterial must preserve structural flags") &&
           Check(g0.defaultRoughness == 0.25f && g1.defaultRoughness == 0.25f &&
                     g0.defaultMetallicity == 0.75f && g1.defaultMetallicity == 0.75f &&
                     g0.defaultEmission == 3.5f && g1.defaultEmission == 3.5f,
                 "UpdateStaticGeomMaterial must sync PBR scalars to both slots");
}

bool TestMovablePrevModelPreservedAcrossMaterialUpdate()
{
    using namespace qray;
    using FT = VertexCollectorFilterTypeFlagBits;

    VertexCollectorFilterTypeFlags_Init();
    GeomInfoManager mgr{ HostMemoryTestTag{} };

    const VertexCollectorFilterTypeFlags flags =
        FT::CF_STATIC_MOVABLE | FT::PT_OPAQUE | FT::PV_WORLD_0;
    const uint32_t globalOffset = VertexCollectorFilterTypeFlags_GetOffsetInGlobalArray(flags);

    ShGeometryInstance src = {};
    src.baseVertexIndex = 0u;
    src.baseIndexIndex = 0u;
    src.vertexCount = 3u;
    src.indexCount = 3u;
    src.flags = GEOM_INST_FLAG_IS_MOVABLE;
    src.model[0] = 1.0f;
    src.model[5] = 1.0f;
    src.model[10] = 1.0f;
    src.model[15] = 1.0f;
    src.model[12] = 2.0f;

    const uint32_t simpleIdx = mgr.WriteGeomInfo(0u, 777ull, 0u, flags, src);

    QrTransform moved = {};
    moved.matrix[0][0] = 1.0f;
    moved.matrix[1][1] = 1.0f;
    moved.matrix[2][2] = 1.0f;
    moved.matrix[0][3] = 9.0f;
    mgr.WriteStaticGeomInfoTransform(simpleIdx, 777ull, moved);
    mgr.FlushStaticStagingForFrame(0u);
    mgr.FlushStaticStagingForFrame(1u);

    // PrepareForFrame advances movable prevModel to the latest transform (9.0 on X).
    mgr.PrepareForFrame(0u);

    StaticGeomMaterialPatch patch = {};
    patch.updatePbrScalars = true;
    patch.defaultRoughness = 0.4f;
    mgr.UpdateStaticGeomMaterial(simpleIdx, patch);
    mgr.FlushStaticStagingForFrame(0u);

    const ShGeometryInstance &g = mgr.GetStagingData(0u)[globalOffset];
    return Check(g.prevBaseVertexIndex == 0u,
                 "movable prevBaseVertexIndex must remain valid after material update") &&
           Check(g.prevModel[12] == 9.0f,
                 "movable prevModel must not revert after material update") &&
           Check(g.defaultRoughness == 0.4f,
                 "movable roughness patch must apply");
}

} // namespace

int main()
{
    if (!TestMaterialWritesPreserveNeighboursAndSyncSlots() ||
        !TestMovablePrevModelPreservedAcrossMaterialUpdate())
    {
        return 1;
    }
    std::printf("qray_geom_info_tests PASSED\n");
    return 0;
}
