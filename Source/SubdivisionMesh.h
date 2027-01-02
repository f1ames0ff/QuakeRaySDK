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

#include <cstdint>
#include <vector>

#include "SubdivisionDefs.h"
#include "qray/qray.h"

namespace qray
{

struct ShVertex;

struct SubdBuildConfig
{
    QrSubdivisionScheme scheme            = QR_SUBDIVISION_SCHEME_LOOP;
    uint32_t            level             = 1u;
    float               creaseAngleDeg    = 45.0f; // <= 0 disables dihedral auto-creases
    bool                hasAuthoredNormals = true;
};

struct SubdStencilTable
{
    uint32_t                             tableId          = 0u;
    bool                                 isPassThrough    = true;
    uint32_t                             coarseVertexCount = 0u;
    uint32_t                             subdVertexCount  = 0u;
    uint32_t                             subdIndexCount   = 0u;
    float                                maxEdgeLength    = 0.0f;
    std::vector<ShSubdWeightEntry>       weights;
    std::vector<ShSubdOutputVertexDesc>  outVerts;
    std::vector<uint32_t>                indices;
    // Per coarse vertex smooth sector info used by GenerateCoarseSectorNormals when
    // input uploads carry QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT.
    std::vector<uint32_t>                coarseSectorRep;

    size_t MemoryBytes() const noexcept
    {
        return weights.size() * sizeof(ShSubdWeightEntry) +
               outVerts.size() * sizeof(ShSubdOutputVertexDesc) +
               indices.size() * sizeof(uint32_t) +
               coarseSectorRep.size() * sizeof(uint32_t);
    }
};

struct SubdEvalOptions
{
    float phongStrength    = 0.25f;
    bool  bakedNormalBasis = false;
};

SubdStencilTable BuildSubdivisionStencilTable(const QrVertex *pVertices,
                                              uint32_t vertexCount,
                                              const uint32_t *pIndices,
                                              uint32_t indexCount,
                                              const SubdBuildConfig &config);

void GenerateCoarseSectorNormals(const QrVertex *pSrcVertices,
                                 uint32_t vertexCount,
                                 const uint32_t *pIndices,
                                 uint32_t indexCount,
                                 bool invertNormals,
                                 std::vector<QrVertex> &ioVertices);

void EvaluateSubdivisionCpu(const QrVertex *pCoarseVertices,
                            uint32_t coarseVertexCount,
                            const SubdStencilTable &table,
                            const SubdEvalOptions &options,
                            std::vector<QrVertex> &outVertices,
                            std::vector<uint32_t> *outPackedBaseNormals = nullptr);

void EvaluateSubdivisionShVertexCpu(const ShVertex *pCoarseVertices,
                                    uint32_t coarseVertexCount,
                                    const SubdStencilTable &table,
                                    const SubdEvalOptions &options,
                                    std::vector<ShVertex> &outVertices);

} // namespace qray
