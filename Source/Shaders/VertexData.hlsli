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


#ifndef VERTEX_DATA_HLSLI_
#define VERTEX_DATA_HLSLI_
#include "VertexTransform.hlsli"

uint packOctNormalSnorm16(float3 n)
{
    const float l1 = abs(n.x) + abs(n.y) + abs(n.z);
    if (!all(isfinite(n)) || !(l1 > 1.0e-12))
    {
        return 0u;
    }
    float2 o = n.xy * (1.0 / l1);
    if (n.z < 0.0)
    {
        const float2 s = float2(o.x >= 0.0 ? 1.0 : -1.0, o.y >= 0.0 ? 1.0 : -1.0);
        o = (1.0 - abs(o.yx)) * s;
    }
    const int2 q = int2(round(clamp(o, -1.0, 1.0) * 32767.0));
    return (uint(q.x) & 0xFFFFu) | ((uint(q.y) & 0xFFFFu) << 16u);
}

float3 unpackOctNormalSnorm16(uint packed)
{
    const int qx = int(packed << 16u) >> 16;
    const int qy = int(packed) >> 16;
    float2 o = max(float2(-1.0, -1.0), float2(qx, qy) * (1.0 / 32767.0));
    float3 n = float3(o.x, o.y, 1.0 - abs(o.x) - abs(o.y));
    if (n.z < 0.0)
    {
        const float2 s = float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
        n.xy = (1.0 - abs(n.yx)) * s;
    }
    const float lenSq = dot(n, n);
    return lenSq > 1.0e-20 ? n * rsqrt(lenSq) : float3(0.0, 0.0, 1.0);
}

#ifdef DESC_SET_GLOBAL_UNIFORM
#ifdef DESC_SET_VERTEX_DATA

#ifdef VERTEX_BUFFER_WRITEABLE
[[vk::binding(BINDING_VERTEX_BUFFER_STATIC, DESC_SET_VERTEX_DATA)]] RWStructuredBuffer<ShVertex> g_staticVertices;
#else
[[vk::binding(BINDING_VERTEX_BUFFER_STATIC, DESC_SET_VERTEX_DATA)]] StructuredBuffer<ShVertex> g_staticVertices;
#endif

#ifdef VERTEX_BUFFER_WRITEABLE
[[vk::binding(BINDING_VERTEX_BUFFER_DYNAMIC, DESC_SET_VERTEX_DATA)]] RWStructuredBuffer<ShVertex> g_dynamicVertices;
#else
[[vk::binding(BINDING_VERTEX_BUFFER_DYNAMIC, DESC_SET_VERTEX_DATA)]] StructuredBuffer<ShVertex> g_dynamicVertices;
#endif

[[vk::binding(BINDING_INDEX_BUFFER_STATIC, DESC_SET_VERTEX_DATA)]] StructuredBuffer<uint> staticIndices;

[[vk::binding(BINDING_INDEX_BUFFER_DYNAMIC, DESC_SET_VERTEX_DATA)]] StructuredBuffer<uint> dynamicIndices;

[[vk::binding(BINDING_GEOMETRY_INSTANCES, DESC_SET_VERTEX_DATA)]] StructuredBuffer<ShGeometryInstance> geometryInstances;

[[vk::binding(BINDING_GEOMETRY_INSTANCES_MATCH_PREV, DESC_SET_VERTEX_DATA)]] StructuredBuffer<int> geomIndexPrevToCur;

#ifdef VERTEX_BUFFER_WRITEABLE
[[vk::binding(BINDING_PREV_POSITIONS_BUFFER_DYNAMIC, DESC_SET_VERTEX_DATA)]] RWStructuredBuffer<ShVertex> g_dynamicVertices_Prev;
#else
[[vk::binding(BINDING_PREV_POSITIONS_BUFFER_DYNAMIC, DESC_SET_VERTEX_DATA)]] StructuredBuffer<ShVertex> g_dynamicVertices_Prev;
#endif

#ifdef VERTEX_BUFFER_WRITEABLE
[[vk::binding(BINDING_PREV_INDEX_BUFFER_DYNAMIC, DESC_SET_VERTEX_DATA)]] RWStructuredBuffer<uint> prevDynamicIndices;
[[vk::binding(BINDING_VERTEX_NORMAL_ACCUM, DESC_SET_VERTEX_DATA)]] RWStructuredBuffer<uint> vertexNormalAccum;
#else
[[vk::binding(BINDING_PREV_INDEX_BUFFER_DYNAMIC, DESC_SET_VERTEX_DATA)]] StructuredBuffer<uint> prevDynamicIndices;
#endif

float3 getStaticVerticesPositions(uint index)
{
    const ShVertex v = g_staticVertices[index];
    return float3(v.posX, v.posY, v.posZ);
}

float3 getStaticVerticesNormals(uint index)
{
    return unpackOctNormalSnorm16(g_staticVertices[index].packedNormal);
}

float3 getDynamicVerticesPositions(uint index)
{
    const ShVertex v = g_dynamicVertices[index];
    return float3(v.posX, v.posY, v.posZ);
}

float3 getDynamicVerticesNormals(uint index)
{
    return unpackOctNormalSnorm16(g_dynamicVertices[index].packedNormal);
}

#ifdef VERTEX_BUFFER_WRITEABLE
void setStaticVerticesNormals(uint index, float3 value)
{
    g_staticVertices[index].packedNormal = packOctNormalSnorm16(value);
}

void setDynamicVerticesNormals(uint index, float3 value)
{
    g_dynamicVertices[index].packedNormal = packOctNormalSnorm16(value);
}

void clearVertexNormalAccum(uint index)
{
    const uint base = index * 3u;
    vertexNormalAccum[base + 0u] = 0u;
    vertexNormalAccum[base + 1u] = 0u;
    vertexNormalAccum[base + 2u] = 0u;
}

void accumVertexNormal(uint index, int3 qNormal)
{
    const uint base = index * 3u;
    InterlockedAdd(vertexNormalAccum[base + 0u], asuint(qNormal.x));
    InterlockedAdd(vertexNormalAccum[base + 1u], asuint(qNormal.y));
    InterlockedAdd(vertexNormalAccum[base + 2u], asuint(qNormal.z));
}

int3 readVertexNormalAccum(uint index)
{
    const uint base = index * 3u;
    return int3(
        asint(vertexNormalAccum[base + 0u]),
        asint(vertexNormalAccum[base + 1u]),
        asint(vertexNormalAccum[base + 2u]));
}

void clearStaticVertexNormalAccum(uint index)
{
    clearVertexNormalAccum(index);
}

void clearDynamicVertexNormalAccum(uint index)
{
    clearVertexNormalAccum(index);
}

void accumStaticVertexNormal(uint index, int3 qNormal)
{
    accumVertexNormal(index, qNormal);
}

void accumDynamicVertexNormal(uint index, int3 qNormal)
{
    accumVertexNormal(index, qNormal);
}

int3 readStaticVertexNormalAccum(uint index)
{
    return readVertexNormalAccum(index);
}

int3 readDynamicVertexNormalAccum(uint index)
{
    return readVertexNormalAccum(index);
}
#endif

uint3 getVertIndicesStatic(uint baseVertexIndex, uint baseIndexIndex, uint primitiveId)
{
    if (baseIndexIndex != UINT32_MAX)
    {
        return uint3(
            baseVertexIndex + staticIndices[baseIndexIndex + primitiveId * 3 + 0],
            baseVertexIndex + staticIndices[baseIndexIndex + primitiveId * 3 + 1],
            baseVertexIndex + staticIndices[baseIndexIndex + primitiveId * 3 + 2]);
    }
    else
    {
        return uint3(
            baseVertexIndex + primitiveId * 3 + 0,
            baseVertexIndex + primitiveId * 3 + 1,
            baseVertexIndex + primitiveId * 3 + 2);
    }
}

uint3 getVertIndicesDynamic(uint baseVertexIndex, uint baseIndexIndex, uint primitiveId)
{
    if (baseIndexIndex != UINT32_MAX)
    {
        return uint3(
            baseVertexIndex + dynamicIndices[baseIndexIndex + primitiveId * 3 + 0],
            baseVertexIndex + dynamicIndices[baseIndexIndex + primitiveId * 3 + 1],
            baseVertexIndex + dynamicIndices[baseIndexIndex + primitiveId * 3 + 2]);
    }
    else
    {
        return uint3(
            baseVertexIndex + primitiveId * 3 + 0,
            baseVertexIndex + primitiveId * 3 + 1,
            baseVertexIndex + primitiveId * 3 + 2);
    }
}

uint3 getPrevVertIndicesDynamic(uint prevBaseVertexIndex, uint prevBaseIndexIndex, uint primitiveId)
{
    if (prevBaseIndexIndex != UINT32_MAX)
    {
        return uint3(
            prevBaseVertexIndex + prevDynamicIndices[prevBaseIndexIndex + primitiveId * 3 + 0],
            prevBaseVertexIndex + prevDynamicIndices[prevBaseIndexIndex + primitiveId * 3 + 1],
            prevBaseVertexIndex + prevDynamicIndices[prevBaseIndexIndex + primitiveId * 3 + 2]);
    }
    else
    {
        return uint3(
            prevBaseVertexIndex + primitiveId * 3 + 0,
            prevBaseVertexIndex + primitiveId * 3 + 1,
            prevBaseVertexIndex + primitiveId * 3 + 2);
    }
}

float3 getPrevDynamicVerticesPositions(uint index)
{
    const ShVertex v = g_dynamicVertices_Prev[index];
    return float3(v.posX, v.posY, v.posZ);
}

float4 getTangent(const float3x3 localPos, const float3 normal, const float2x3 texCoord)
{
    const float3 e1 = transpose(localPos)[1] - transpose(localPos)[0];
    const float3 e2 = transpose(localPos)[2] - transpose(localPos)[0];

    const float3x2 tc = transpose(texCoord);
    const float2 u1 = tc[1] - tc[0];
    const float2 u2 = tc[2] - tc[0];

    const float uvDet = u1.x * u2.y - u2.x * u1.y;
    if (!(abs(uvDet) > 1e-12))
    {
        const float3 fallbackAxis = abs(normal.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
        return float4(safeNormalize(cross(fallbackAxis, normal)), 1.0);
    }

    const float invDet = 1.0 / uvDet;

    const float3 tangent   = safeNormalize((e1 * u2.y - e2 * u1.y) * invDet);
    const float3 bitangent = safeNormalize((e2 * u1.x - e1 * u2.x) * invDet);

    float handedness = float(dot(cross(normal, tangent), bitangent) > 0.0);
    handedness = handedness * 2.0 - 1.0;

    return float4(tangent, handedness);
}

ShTriangle makeTriangle(const ShVertex a, const ShVertex b, const ShVertex c)
{
    ShTriangle tr;

    tr.positions = transpose(float3x3(
        float3(a.posX, a.posY, a.posZ),
        float3(b.posX, b.posY, b.posZ),
        float3(c.posX, c.posY, c.posZ)));

    tr.normals = transpose(float3x3(
        unpackOctNormalSnorm16(a.packedNormal),
        unpackOctNormalSnorm16(b.packedNormal),
        unpackOctNormalSnorm16(c.packedNormal)));

    tr.layerTexCoord[0][0] = float3(a.texCoordU, b.texCoordU, c.texCoordU);
    tr.layerTexCoord[0][1] = float3(a.texCoordV, b.texCoordV, c.texCoordV);

    tr.layerTexCoord[1][0] = float3(a.texCoordLayer1U, b.texCoordLayer1U, c.texCoordLayer1U);
    tr.layerTexCoord[1][1] = float3(a.texCoordLayer1V, b.texCoordLayer1V, c.texCoordLayer1V);

    tr.layerTexCoord[2][0] = float3(a.texCoordLayer2U, b.texCoordLayer2U, c.texCoordLayer2U);
    tr.layerTexCoord[2][1] = float3(a.texCoordLayer2V, b.texCoordLayer2V, c.texCoordLayer2V);

    tr.cluster = a.cluster & 0xFFFFu;
    tr.vertexColors[0] = a.packedColor;
    tr.vertexColors[1] = b.packedColor;
    tr.vertexColors[2] = c.packedColor;
    tr.lightStyleIndices = a.lightStyles;

    tr.tangent = getTangent(tr.positions, safeNormalize(transpose(tr.normals)[0] + transpose(tr.normals)[1] + transpose(tr.normals)[2]), tr.layerTexCoord[0]);

    return tr;
}

int getGeometryIndex(int instanceID, int localGeometryIndex)
{
    return globalUniform.instanceGeomInfoOffset[instanceID / 4][instanceID % 4] + localGeometryIndex;
}

int getGeometryIndex(int instanceID, int instanceCustomIndex, int localGeometryIndex)
{
    if ((instanceCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_STATIC_CHUNK) != 0)
    {
        const int base = (instanceCustomIndex >> INSTANCE_CUSTOM_INDEX_STATIC_CHUNK_SHIFT) & INSTANCE_CUSTOM_INDEX_STATIC_CHUNK_MASK;
        return base + localGeometryIndex;
    }
    if ((instanceCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_DIRECT_GEOM) != 0)
    {
        const int slot = (instanceCustomIndex >> INSTANCE_CUSTOM_INDEX_GEOM_SHIFT) & INSTANCE_CUSTOM_INDEX_GEOM_MASK;
        return INSTANCED_GEOM_OFFSET + slot + localGeometryIndex;
    }
    return getGeometryIndex(instanceID, localGeometryIndex);
}

uint getGeometryInstanceFlagsOnly(int instanceID, int instanceCustomIndex, int localGeometryIndex)
{
    return geometryInstances[getGeometryIndex(instanceID, instanceCustomIndex, localGeometryIndex)].flags;
}

bool hasGeometryLayer1Albedo(int instanceID, int instanceCustomIndex, int localGeometryIndex)
{
    return geometryInstances[getGeometryIndex(instanceID, instanceCustomIndex, localGeometryIndex)].materials1A != MATERIAL_NO_TEXTURE;
}

float2 getTriangleLayer0TexCoord(const ShGeometryInstance inst, int instanceCustomIndex, int primitiveId, float3 baryCoords)
{
    const bool isDynamic = (instanceCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC) == INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC;
    const uint3 vertIndices = isDynamic
        ? getVertIndicesDynamic(inst.baseVertexIndex, inst.baseIndexIndex, primitiveId)
        : getVertIndicesStatic(inst.baseVertexIndex, inst.baseIndexIndex, primitiveId);
    float2 tc0, tc1, tc2;
    if (isDynamic)
    {
        const ShVertex v0 = g_dynamicVertices[vertIndices[0]];
        const ShVertex v1 = g_dynamicVertices[vertIndices[1]];
        const ShVertex v2 = g_dynamicVertices[vertIndices[2]];
        tc0 = float2(v0.texCoordU, v0.texCoordV);
        tc1 = float2(v1.texCoordU, v1.texCoordV);
        tc2 = float2(v2.texCoordU, v2.texCoordV);
    }
    else
    {
        const ShVertex v0 = g_staticVertices[vertIndices[0]];
        const ShVertex v1 = g_staticVertices[vertIndices[1]];
        const ShVertex v2 = g_staticVertices[vertIndices[2]];
        tc0 = float2(v0.texCoordU, v0.texCoordV);
        tc1 = float2(v1.texCoordU, v1.texCoordV);
        tc2 = float2(v2.texCoordU, v2.texCoordV);
    }
    return tc0 * baryCoords.x + tc1 * baryCoords.y + tc2 * baryCoords.z;
}

bool getCurrentGeometryIndexByPrev(int prevInstanceID, int prevLocalGeometryIndex, out int curFrameGlobalGeomIndex)
{
    const int prevFrameGeomIndex = globalUniform.instanceGeomInfoOffsetPrev[prevInstanceID / 4][prevInstanceID % 4] + prevLocalGeometryIndex;

    curFrameGlobalGeomIndex = geomIndexPrevToCur[prevFrameGeomIndex];

    return curFrameGlobalGeomIndex != UINT32_MAX;
}

bool getCurrentGeometryIndexByPrev(int prevInstanceID, int prevInstCustomIndex, int prevLocalGeometryIndex, out int curFrameGlobalGeomIndex)
{
    int prevFrameGeomIndex;
    if ((prevInstCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_STATIC_CHUNK) != 0)
    {
        const int base = (prevInstCustomIndex >> INSTANCE_CUSTOM_INDEX_STATIC_CHUNK_SHIFT) & INSTANCE_CUSTOM_INDEX_STATIC_CHUNK_MASK;
        prevFrameGeomIndex = base + prevLocalGeometryIndex;
    }
    else if ((prevInstCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_DIRECT_GEOM) != 0)
    {
        const int slot = (prevInstCustomIndex >> INSTANCE_CUSTOM_INDEX_GEOM_SHIFT) & INSTANCE_CUSTOM_INDEX_GEOM_MASK;
        prevFrameGeomIndex = INSTANCED_GEOM_OFFSET + slot + prevLocalGeometryIndex;
    }
    else
    {
        prevFrameGeomIndex = globalUniform.instanceGeomInfoOffsetPrev[prevInstanceID / 4][prevInstanceID % 4] + prevLocalGeometryIndex;
    }

    curFrameGlobalGeomIndex = geomIndexPrevToCur[prevFrameGeomIndex];

    return curFrameGlobalGeomIndex != UINT32_MAX;
}



float3 clampGeneratedVertexNormalToFace(const float3 n, const float3 faceN)
{
    if (dot(faceN, faceN) < 0.5)
    {
        return n;
    }
    const float d = dot(n, faceN);
    if (d >= 0.05)
    {
        return n;
    }
    const float3 lifted = n + (0.05 - d) * faceN;
    return (dot(lifted, lifted) > 1e-6) ? normalize(lifted) : faceN;
}

ShTriangle getTriangleEx(int instanceID, int instanceCustomIndex, int localGeometryIndex, int primitiveId, bool needPrevPositions)
{
    ShTriangle tr;

    const int globalGeometryIndex = getGeometryIndex(instanceID, instanceCustomIndex, localGeometryIndex);
    const ShGeometryInstance inst = geometryInstances[globalGeometryIndex];

    const bool isDynamic = (instanceCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC) == INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC;

    if (isDynamic)
    {
        {
            const uint3 vertIndices = getVertIndicesDynamic(inst.baseVertexIndex, inst.baseIndexIndex, primitiveId);

            tr = makeTriangle(
                g_dynamicVertices[vertIndices[0]],
                g_dynamicVertices[vertIndices[1]],
                g_dynamicVertices[vertIndices[2]]);
        }

        const uint clusterOverride = inst.clusterOverride & 0xFFFFu;
        if (clusterOverride != 0u)
        {
            tr.cluster = clusterOverride;
        }

        tr.positions = transpose(float3x3(
            mul(inst.model, float4(transpose(tr.positions)[0], 1.0)).xyz,
            mul(inst.model, float4(transpose(tr.positions)[1], 1.0)).xyz,
            mul(inst.model, float4(transpose(tr.positions)[2], 1.0)).xyz));

        const bool hasPrevInfo = needPrevPositions && (inst.prevBaseVertexIndex != UINT32_MAX);

        if (hasPrevInfo)
        {
            const uint3 prevVertIndices = getPrevVertIndicesDynamic(inst.prevBaseVertexIndex, inst.prevBaseIndexIndex, primitiveId);

            const float4 prevLocalPos[3] =
            {
                float4(getPrevDynamicVerticesPositions(prevVertIndices[0]), 1.0),
                float4(getPrevDynamicVerticesPositions(prevVertIndices[1]), 1.0),
                float4(getPrevDynamicVerticesPositions(prevVertIndices[2]), 1.0)
            };

            tr.prevPositions = transpose(float3x3(
                mul(inst.prevModel, prevLocalPos[0]).xyz,
                mul(inst.prevModel, prevLocalPos[1]).xyz,
                mul(inst.prevModel, prevLocalPos[2]).xyz));
        }
        else
        {
            tr.prevPositions = tr.positions;
        }
    }
    else
    {
        {
            const uint3 vertIndices = getVertIndicesStatic(inst.baseVertexIndex, inst.baseIndexIndex, primitiveId);

            tr = makeTriangle(
                g_staticVertices[vertIndices[0]],
                g_staticVertices[vertIndices[1]],
                g_staticVertices[vertIndices[2]]);
        }

        const uint clusterOverride = inst.clusterOverride & 0xFFFFu;
        if (clusterOverride != 0u)
        {
            tr.cluster = clusterOverride;
        }

        const float4 prevLocalPos[3] =
        {
            float4(transpose(tr.positions)[0], 1.0),
            float4(transpose(tr.positions)[1], 1.0),
            float4(transpose(tr.positions)[2], 1.0)
        };

        tr.positions = transpose(float3x3(
            mul(inst.model, prevLocalPos[0]).xyz,
            mul(inst.model, prevLocalPos[1]).xyz,
            mul(inst.model, prevLocalPos[2]).xyz));

        const bool isMovable = (inst.flags & GEOM_INST_FLAG_IS_MOVABLE) != 0;
        const bool hasPrevInfo = needPrevPositions && (inst.prevBaseVertexIndex != UINT32_MAX);

        if (isMovable && hasPrevInfo)
        {
            tr.prevPositions = transpose(float3x3(
                mul(inst.prevModel, prevLocalPos[0]).xyz,
                mul(inst.prevModel, prevLocalPos[1]).xyz,
                mul(inst.prevModel, prevLocalPos[2]).xyz));
        }
        else if (!isMovable && hasPrevInfo && inst.prevBaseVertexIndex != inst.baseVertexIndex)
        {
            const uint3 prevVertIndices = getVertIndicesStatic(inst.prevBaseVertexIndex, inst.baseIndexIndex, primitiveId);
            const float4 prevWaveLocalPos[3] =
            {
                float4(getStaticVerticesPositions(prevVertIndices[0]), 1.0),
                float4(getStaticVerticesPositions(prevVertIndices[1]), 1.0),
                float4(getStaticVerticesPositions(prevVertIndices[2]), 1.0)
            };
            tr.prevPositions = transpose(float3x3(
                mul(inst.model, prevWaveLocalPos[0]).xyz,
                mul(inst.model, prevWaveLocalPos[1]).xyz,
                mul(inst.model, prevWaveLocalPos[2]).xyz));
        }
        else
        {
            tr.prevPositions = tr.positions;
        }
    }


    tr.materials[0] = uint3(inst.materials0A, inst.materials0B, inst.materials0C);
    tr.materials[1] = uint3(inst.materials1A, inst.materials1B, MATERIAL_NO_TEXTURE);
    tr.materials[2] = uint3(inst.materials2A, inst.materials2B, MATERIAL_NO_TEXTURE);

    tr.materialColors[0] = inst.materialColors[0];
    tr.materialColors[1] = inst.materialColors[1];
    tr.materialColors[2] = inst.materialColors[2];


    const float3x3 model3 = (float3x3)inst.model;
    const float3x3 localNormals = transpose(tr.normals);
    float3 transformedNormal0 = safeNormalize(
        transformNormalInverseTranspose(model3, localNormals[0]));
    float3 transformedNormal1 = safeNormalize(
        transformNormalInverseTranspose(model3, localNormals[1]));
    float3 transformedNormal2 = safeNormalize(
        transformNormalInverseTranspose(model3, localNormals[2]));
    if (((inst.flags & GEOM_INST_FLAG_GENERATE_NORMALS) != 0u) &&
        ((inst.flags & GEOM_INST_FLAG_EXACT_NORMALS) == 0u))
    {
        const float3x3 worldPositions = transpose(tr.positions);
        float3 geomFaceN = safeNormalize(
            cross(worldPositions[1] - worldPositions[0],
                  worldPositions[2] - worldPositions[0]));
        if ((inst.flags & GEOM_INST_FLAG_INVERTED_NORMALS) != 0u)
        {
            geomFaceN *= -1.0;
        }
        transformedNormal0 = clampGeneratedVertexNormalToFace(transformedNormal0, geomFaceN);
        transformedNormal1 = clampGeneratedVertexNormalToFace(transformedNormal1, geomFaceN);
        transformedNormal2 = clampGeneratedVertexNormalToFace(transformedNormal2, geomFaceN);
    }
    tr.normals = transpose(float3x3(transformedNormal0, transformedNormal1, transformedNormal2));

    const float3 transformedTangentNormal =
        safeNormalize(transformedNormal0 + transformedNormal1 + transformedNormal2);
    tr.tangent = transformTangentByModel(model3, transformedTangentNormal, tr.tangent);


    tr.geometryInstanceFlags = inst.flags;

    tr.geomRoughness = inst.defaultRoughness;
    tr.geomMetallicity = inst.defaultMetallicity;

    tr.geomEmission = inst.defaultEmission;

    tr.portalIndex = inst.portalIndex;
    tr.subsurfacePacked = inst.subsurfacePacked;

    return tr;
}

ShTriangle getTriangle(int instanceID, int instanceCustomIndex, int localGeometryIndex, int primitiveId)
{
    return getTriangleEx(instanceID, instanceCustomIndex, localGeometryIndex, primitiveId, true);
}

ShTriangle getTriangleCompact(int instanceID, int instanceCustomIndex, int localGeometryIndex, int primitiveId)
{
    return getTriangleEx(instanceID, instanceCustomIndex, localGeometryIndex, primitiveId, false);
}

float3x3 getOnlyCurPositions(int globalGeometryIndex, int instanceCustomIndex, int primitiveId)
{
    float3x3 positions;

    const ShGeometryInstance inst = geometryInstances[globalGeometryIndex];

    const bool isDynamic = (instanceCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC) == INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC;

    if (isDynamic)
    {
        const uint3 vertIndices = getVertIndicesDynamic(inst.baseVertexIndex, inst.baseIndexIndex, primitiveId);

        positions = transpose(float3x3(
            mul(inst.model, float4(getDynamicVerticesPositions(vertIndices[0]), 1.0)).xyz,
            mul(inst.model, float4(getDynamicVerticesPositions(vertIndices[1]), 1.0)).xyz,
            mul(inst.model, float4(getDynamicVerticesPositions(vertIndices[2]), 1.0)).xyz));
    }
    else
    {
        const uint3 vertIndices = getVertIndicesStatic(inst.baseVertexIndex, inst.baseIndexIndex, primitiveId);

        positions = transpose(float3x3(
            mul(inst.model, float4(getStaticVerticesPositions(vertIndices[0]), 1.0)).xyz,
            mul(inst.model, float4(getStaticVerticesPositions(vertIndices[1]), 1.0)).xyz,
            mul(inst.model, float4(getStaticVerticesPositions(vertIndices[2]), 1.0)).xyz));
    }

    return positions;
}

float3x3 getOnlyPrevPositions(int globalGeometryIndex, int instanceCustomIndex, int primitiveId)
{
    float3x3 prevPositions;

    const ShGeometryInstance inst = geometryInstances[globalGeometryIndex];

    const bool isDynamic = (instanceCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC) == INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC;

    if (isDynamic)
    {
        const bool hasPrevInfo = inst.prevBaseVertexIndex != UINT32_MAX;

        if (hasPrevInfo)
        {
            const uint3 prevVertIndices = getPrevVertIndicesDynamic(inst.prevBaseVertexIndex, inst.prevBaseIndexIndex, primitiveId);

            const float4 prevLocalPos[3] =
            {
                float4(getPrevDynamicVerticesPositions(prevVertIndices[0]), 1.0),
                float4(getPrevDynamicVerticesPositions(prevVertIndices[1]), 1.0),
                float4(getPrevDynamicVerticesPositions(prevVertIndices[2]), 1.0)
            };

            prevPositions = transpose(float3x3(
                mul(inst.prevModel, prevLocalPos[0]).xyz,
                mul(inst.prevModel, prevLocalPos[1]).xyz,
                mul(inst.prevModel, prevLocalPos[2]).xyz));
        }
        else
        {
            const uint3 vertIndices = getVertIndicesDynamic(inst.baseVertexIndex, inst.baseIndexIndex, primitiveId);

            const float4 localPos[3] =
            {
                float4(getDynamicVerticesPositions(vertIndices[0]), 1.0),
                float4(getDynamicVerticesPositions(vertIndices[1]), 1.0),
                float4(getDynamicVerticesPositions(vertIndices[2]), 1.0)
            };

            prevPositions = transpose(float3x3(
                mul(inst.model, localPos[0]).xyz,
                mul(inst.model, localPos[1]).xyz,
                mul(inst.model, localPos[2]).xyz));
        }
    }
    else
    {
        const uint3 vertIndices = getVertIndicesStatic(inst.baseVertexIndex, inst.baseIndexIndex, primitiveId);

        const float4 localPos[3] =
        {
            float4(getStaticVerticesPositions(vertIndices[0]), 1.0),
            float4(getStaticVerticesPositions(vertIndices[1]), 1.0),
            float4(getStaticVerticesPositions(vertIndices[2]), 1.0)
        };

        const bool isMovable = (inst.flags & GEOM_INST_FLAG_IS_MOVABLE) != 0;
        const bool hasPrevInfo = inst.prevBaseVertexIndex != UINT32_MAX;

        if (isMovable && hasPrevInfo)
        {
            prevPositions = transpose(float3x3(
                mul(inst.prevModel, localPos[0]).xyz,
                mul(inst.prevModel, localPos[1]).xyz,
                mul(inst.prevModel, localPos[2]).xyz));
        }
        else
        {
            prevPositions = transpose(float3x3(
                mul(inst.model, localPos[0]).xyz,
                mul(inst.model, localPos[1]).xyz,
                mul(inst.model, localPos[2]).xyz));
        }
    }

    return prevPositions;
}

float2 q2IntersectRayTriangleVis(const float3x3 positions, const float3 orig, const float3 dir)
{
    const float3x3 cols = transpose(positions);
    const float3 v0 = cols[0];
    const float3 edge1 = cols[1] - v0;
    const float3 edge2 = cols[2] - v0;
    const float3 pvec = cross(dir, edge2);
    const float det = dot(edge1, pvec);
    if (!isfinite(det) || abs(det) < 1e-12)
    {
        return float2(1.0 / 3.0, 1.0 / 3.0);
    }
    const float invDet = 1.0 / det;
    const float3 tvec = orig - v0;
    const float3 qvec = cross(tvec, edge1);
    const float u = dot(tvec, pvec) * invDet;
    const float v = dot(dir, qvec) * invDet;
    if (!isfinite(u) || !isfinite(v))
    {
        return float2(1.0 / 3.0, 1.0 / 3.0);
    }
    return float2(u, v);
}

uint4 packVisibilityBuffer(const ShPayload p)
{
    return uint4(p.instIdAndIndex, p.geomAndPrimIndex, 0u, 0u);
}

int unpackInstCustomIndexFromVisibilityBuffer(const uint4 v)
{
    int instanceID, instCustomIndex;
    unpackInstanceIdAndCustomIndex(v.x, instanceID, instCustomIndex);

    return instCustomIndex;
}

void unpackVisibilityBufferRay(
    const uint4 v,
    const float3 rayOrigin,
    const float3 rayDir,
    out int instanceID, out int instCustomIndex,
    out int localGeomIndex, out int primIndex,
    out float2 bary)
{
    unpackInstanceIdAndCustomIndex(v.x, instanceID, instCustomIndex);
    unpackGeometryAndPrimitiveIndex(v.y, localGeomIndex, primIndex);
    if (v.x == UINT32_MAX || v.y == UINT32_MAX)
    {
        bary = float2(1.0 / 3.0, 1.0 / 3.0);
        return;
    }
    const int globalGeomIndex = getGeometryIndex(instanceID, instCustomIndex, localGeomIndex);
    const float3x3 positions = getOnlyCurPositions(globalGeomIndex, instCustomIndex, primIndex);
    bary = q2IntersectRayTriangleVis(positions, rayOrigin, rayDir);
}

float4x4 getModelMatrix(int instanceID, int localGeometryIndex)
{
    int globalGeometryIndex = getGeometryIndex(instanceID, localGeometryIndex);
    return geometryInstances[globalGeometryIndex].model;
}
#endif
#endif

#endif
