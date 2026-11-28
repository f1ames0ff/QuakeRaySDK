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

#if defined(VERTEX_PREPROCESS_PARTIAL_DYNAMIC)

    #define GET_POSITIONS getDynamicVerticesPositions
    #define GET_NORMALS getDynamicVerticesNormals
    #define SET_NORMALS setDynamicVerticesNormals
    #define CLEAR_NORMAL_ACCUM clearDynamicVertexNormalAccum
    #define ACCUM_NORMALS accumDynamicVertexNormal
    #define READ_NORMAL_ACCUM readDynamicVertexNormalAccum
    #define INDICES dynamicIndices

#elif defined(VERTEX_PREPROCESS_PARTIAL_STATIC_ALL) || defined(VERTEX_PREPROCESS_PARTIAL_STATIC_MOVABLE)

    #define GET_POSITIONS getStaticVerticesPositions
    #define GET_NORMALS getStaticVerticesNormals
    #define SET_NORMALS setStaticVerticesNormals
    #define CLEAR_NORMAL_ACCUM clearStaticVertexNormalAccum
    #define ACCUM_NORMALS accumStaticVertexNormal
    #define READ_NORMAL_ACCUM readStaticVertexNormalAccum
    #define INDICES staticIndices

#else
    #error
#endif




const int geomIndexOffset = globalUniform.instanceGeomInfoOffset[tlasInstanceIndex / 4][tlasInstanceIndex % 4];
const int geomCount = globalUniform.instanceGeomCount[tlasInstanceIndex / 4][tlasInstanceIndex % 4];

const uint chunkCount = max(1u, dynamicChunkCount);
const uint chunkFirst = (uint(geomCount) * groupID.y) / chunkCount;
const uint chunkLast = (uint(geomCount) * (groupID.y + 1u)) / chunkCount;

for (uint localGeomIndex = chunkFirst; localGeomIndex < chunkLast; localGeomIndex++)
{
    const ShGeometryInstance inst = geometryInstances[geomIndexOffset + localGeomIndex];

#if defined(VERTEX_PREPROCESS_PARTIAL_STATIC_MOVABLE)
    const bool isMovable = (inst.flags & GEOM_INST_FLAG_IS_MOVABLE) != 0;

    if (!isMovable)
    {
        continue;
    }
#endif

    const bool useIndices = inst.baseIndexIndex != UINT32_MAX;
    const bool genNormals = (inst.flags & GEOM_INST_FLAG_GENERATE_NORMALS) != 0;
    if (!genNormals)
    {
        continue;
    }

    const float normalSign = float((inst.flags & GEOM_INST_FLAG_INVERTED_NORMALS) == 0) * 2.0 - 1.0;
    const uint triCount = useIndices ? (inst.indexCount / 3) : (inst.vertexCount / 3);

    if (useIndices)
    {
        for (uint v = groupThreadID.x; v < inst.vertexCount; v += COMPUTE_VERT_PREPROC_GROUP_SIZE_X)
        {
            CLEAR_NORMAL_ACCUM(inst.baseVertexIndex + v);
        }
        DeviceMemoryBarrierWithGroupSync();

        // Accumulate corner-angle-weighted face normals atomically across shared vertices so
        // adjacent triangles in different wavefronts produce a smooth, deterministic result.
        for (uint tri = groupThreadID.x; tri < triCount; tri += COMPUTE_VERT_PREPROC_GROUP_SIZE_X)
        {
            const uint3 vertexIndices = uint3(
                inst.baseVertexIndex + INDICES[inst.baseIndexIndex + tri * 3 + 0],
                inst.baseVertexIndex + INDICES[inst.baseIndexIndex + tri * 3 + 1],
                inst.baseVertexIndex + INDICES[inst.baseIndexIndex + tri * 3 + 2]);

            const float3 p0 = GET_POSITIONS(vertexIndices[0]);
            const float3 p1 = GET_POSITIONS(vertexIndices[1]);
            const float3 p2 = GET_POSITIONS(vertexIndices[2]);

            const float3 e01 = p1 - p0;
            const float3 e02 = p2 - p0;
            const float3 rawNormal = cross(e01, e02);
            const float maxComp = max(abs(rawNormal.x), max(abs(rawNormal.y), abs(rawNormal.z)));
            if (!all(isfinite(rawNormal)) || !(maxComp > 1.0e-20))
            {
                continue;
            }

            const float3 u01 = safeNormalize(e01);
            const float3 u02 = safeNormalize(e02);
            const float sin0 = length(cross(u01, u02));
            if (!(sin0 > 1.0e-4))
            {
                continue;
            }

            const float3 scaledRaw = rawNormal / maxComp;
            const float3 localNormal = normalSign * (scaledRaw * rsqrt(dot(scaledRaw, scaledRaw)));
            const float3 u12 = safeNormalize(p2 - p1);

            const float a0 = atan2(sin0, clamp(dot(u01, u02), -1.0, 1.0));
            const float a1 = atan2(length(cross(-u01, u12)), clamp(dot(-u01, u12), -1.0, 1.0));
            const float a2 = max(0.0, M_PI - a0 - a1);

            const float quantScale = 16384.0;
            ACCUM_NORMALS(vertexIndices[0], int3(round(localNormal * (a0 * quantScale))));
            ACCUM_NORMALS(vertexIndices[1], int3(round(localNormal * (a1 * quantScale))));
            ACCUM_NORMALS(vertexIndices[2], int3(round(localNormal * (a2 * quantScale))));
        }
        DeviceMemoryBarrierWithGroupSync();

        for (uint v = groupThreadID.x; v < inst.vertexCount; v += COMPUTE_VERT_PREPROC_GROUP_SIZE_X)
        {
            const uint dstIdx = inst.baseVertexIndex + v;
            const float3 accF = float3(READ_NORMAL_ACCUM(dstIdx));
            const float maxAcc = max(abs(accF.x), max(abs(accF.y), abs(accF.z)));
            const float3 unitAcc = (maxAcc > 0.5)
                ? ((accF / maxAcc) * rsqrt(dot(accF / maxAcc, accF / maxAcc)))
                : float3(0.0, 0.0, 1.0);
            SET_NORMALS(dstIdx, unitAcc);
        }
        DeviceMemoryBarrierWithGroupSync();
    }
    else
    {
        for (uint tri = groupThreadID.x; tri < triCount; tri += COMPUTE_VERT_PREPROC_GROUP_SIZE_X)
        {
            const uint3 vertexIndices = uint3(
                inst.baseVertexIndex + tri * 3 + 0,
                inst.baseVertexIndex + tri * 3 + 1,
                inst.baseVertexIndex + tri * 3 + 2);

            const float3 localPos[3] =
            {
                GET_POSITIONS(vertexIndices[0]),
                GET_POSITIONS(vertexIndices[1]),
                GET_POSITIONS(vertexIndices[2])
            };

            const float3 rawNormal = cross(localPos[1] - localPos[0], localPos[2] - localPos[0]);
            const float maxComp = max(abs(rawNormal.x), max(abs(rawNormal.y), abs(rawNormal.z)));
            const float3 unitNormal = (all(isfinite(rawNormal)) && maxComp > 1.0e-20)
                ? ((rawNormal / maxComp) * rsqrt(dot(rawNormal / maxComp, rawNormal / maxComp)))
                : float3(0.0, 0.0, 1.0);
            const float3 localNormal = normalSign * unitNormal;

            SET_NORMALS(vertexIndices[0], localNormal);
            SET_NORMALS(vertexIndices[1], localNormal);
            SET_NORMALS(vertexIndices[2], localNormal);
        }
    }
}


#undef GET_POSITIONS
#undef GET_NORMALS
#undef SET_NORMALS
#undef CLEAR_NORMAL_ACCUM
#undef ACCUM_NORMALS
#undef READ_NORMAL_ACCUM
#undef INDICES

#undef VERTEX_PREPROCESS_PARTIAL_STATIC_ALL
#undef VERTEX_PREPROCESS_PARTIAL_STATIC_MOVABLE
#undef VERTEX_PREPROCESS_PARTIAL_DYNAMIC
