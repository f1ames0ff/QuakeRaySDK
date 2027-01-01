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

#include "ShaderCommonHLSL.hlsli"
#include "Utils.hlsli"

#define COMPUTE_SUBDIVIDE_GROUP_SIZE_X 64u
#define SUBD_BATCH_FLAG_BAKED_NORMALS  1u

struct ShSubdWeightEntry
{
    uint  baseVertex;
    float weight;
};

struct ShSubdOutputVertexDesc
{
    uint posWeightOffset;
    uint posCountNormCountPhong;
    uint normWeightOffset;
    uint packedBary;
    uint corner0;
    uint corner1;
    uint corner2;
    uint pad0;
};

struct ShSubdBatchDesc
{
    uint  srcBaseVertex;
    uint  dstBaseVertex;
    uint  stencilVertOffset;
    uint  outVertexCount;
    uint  firstWorkgroup;
    uint  flags;
    float phongStrength;
    float pad0;
};

struct ShSubdPushConstants
{
    uint totalWorkgroups;
    uint pad0;
    uint pad1;
    uint pad2;
};

[[vk::binding(0, 0)]] StructuredBuffer<ShVertex>               g_coarseVertices;
[[vk::binding(1, 0)]] StructuredBuffer<ShSubdWeightEntry>      g_stencilWeights;
[[vk::binding(2, 0)]] StructuredBuffer<ShSubdOutputVertexDesc> g_stencilOutVerts;
[[vk::binding(3, 0)]] StructuredBuffer<ShSubdBatchDesc>        g_batches;
[[vk::binding(4, 0)]] StructuredBuffer<uint>                   g_workgroupBatchMap;
[[vk::binding(5, 0)]] RWStructuredBuffer<ShVertex>             g_dstDynamicVertices;

[[vk::push_constant]] ConstantBuffer<ShSubdPushConstants> push;

uint packOctNormalSnorm16(float3 n)
{
    const float l1 = abs(n.x) + abs(n.y) + abs(n.z);
    if (!(l1 > 1e-12) || !isfinite(l1))
    {
        n = float3(0.0, 0.0, 1.0);
    }
    else
    {
        n /= l1;
    }
    if (n.z < 0.0)
    {
        const float ox = (1.0 - abs(n.y)) * ((n.x >= 0.0) ? 1.0 : -1.0);
        const float oy = (1.0 - abs(n.x)) * ((n.y >= 0.0) ? 1.0 : -1.0);
        n.x = ox;
        n.y = oy;
    }
    const int qx = int(round(clamp(n.x, -1.0, 1.0) * 32767.0));
    const int qy = int(round(clamp(n.y, -1.0, 1.0) * 32767.0));
    return (uint(qx) & 0xFFFFu) | ((uint(qy) & 0xFFFFu) << 16u);
}

uint lerpPackedColor(uint c0, uint c1, uint c2, float b0, float b1, float b2)
{
    uint outC = 0u;
    [unroll]
    for (uint shift = 0u; shift < 32u; shift += 8u)
    {
        const float ch = float((c0 >> shift) & 0xFFu) * b0 +
                         float((c1 >> shift) & 0xFFu) * b1 +
                         float((c2 >> shift) & 0xFFu) * b2;
        const uint q = uint(round(clamp(ch, 0.0, 255.0)));
        outC |= (q & 0xFFu) << shift;
    }
    return outC;
}

[numthreads(COMPUTE_SUBDIVIDE_GROUP_SIZE_X, 1, 1)]
void main(uint3 groupID : SV_GroupID, uint3 groupThreadID : SV_GroupThreadID)
{
    if (groupID.x >= push.totalWorkgroups)
    {
        return;
    }
    const uint batchIdx = g_workgroupBatchMap[groupID.x];
    const ShSubdBatchDesc batch = g_batches[batchIdx];
    const uint localVert = (groupID.x - batch.firstWorkgroup) * COMPUTE_SUBDIVIDE_GROUP_SIZE_X + groupThreadID.x;
    if (localVert >= batch.outVertexCount)
    {
        return;
    }

    const ShSubdOutputVertexDesc desc = g_stencilOutVerts[batch.stencilVertOffset + localVert];
    const uint posOffset = desc.posWeightOffset;
    const uint posCount = desc.posCountNormCountPhong & 0xFFFFu;
    const uint normCount = (desc.posCountNormCountPhong >> 16u) & 0xFFu;
    const float phongMask = float((desc.posCountNormCountPhong >> 24u) & 0xFFu) / 255.0;

    float3 pCC = (float3)0.0;
    float3 nAcc = (float3)0.0;
    [loop]
    for (uint k = 0u; k < posCount; k++)
    {
        const ShSubdWeightEntry w = g_stencilWeights[posOffset + k];
        const ShVertex src = g_coarseVertices[batch.srcBaseVertex + w.baseVertex];
        pCC += src.position.xyz * w.weight;
        if (normCount == 0u)
        {
            nAcc += src.normal.xyz * w.weight;
        }
    }
    if (normCount > 0u)
    {
        [loop]
        for (uint k = 0u; k < normCount; k++)
        {
            const ShSubdWeightEntry w = g_stencilWeights[desc.normWeightOffset + k];
            const ShVertex src = g_coarseVertices[batch.srcBaseVertex + w.baseVertex];
            nAcc += src.normal.xyz * w.weight;
        }
    }
    const float3 nSubd = safeNormalize(nAcc);

    float3 pOut = pCC;
    const float effPhong = clamp(batch.phongStrength, 0.0, 1.0) * phongMask;
    if (effPhong > 1e-4)
    {
        const uint phongOffset = (normCount > 0u) ? desc.normWeightOffset : posOffset;
        const uint phongCount = (normCount > 0u) ? normCount : posCount;
        float proj = 0.0;
        float maxDistSq = 0.0;
        [loop]
        for (uint k = 0u; k < phongCount; k++)
        {
            const ShSubdWeightEntry w = g_stencilWeights[phongOffset + k];
            const ShVertex src = g_coarseVertices[batch.srcBaseVertex + w.baseVertex];
            const float3 d = src.position.xyz - pCC;
            proj += w.weight * dot(d, src.normal.xyz);
            maxDistSq = max(maxDistSq, dot(d, d));
        }
        const float maxOff = 0.35 * sqrt(maxDistSq);
        proj = clamp(proj, -maxOff, maxOff);
        pOut = pCC + nSubd * (effPhong * proj);
    }

    const float b1 = float(desc.packedBary & 0xFFFFu) / 65535.0;
    const float b2 = float((desc.packedBary >> 16u) & 0xFFFFu) / 65535.0;
    const float b0 = max(0.0, 1.0 - b1 - b2);
    const ShVertex c0 = g_coarseVertices[batch.srcBaseVertex + desc.corner0];
    const ShVertex c1 = g_coarseVertices[batch.srcBaseVertex + desc.corner1];
    const ShVertex c2 = g_coarseVertices[batch.srcBaseVertex + desc.corner2];

    ShVertex outV;
    outV.position = float4(pOut, 0.0);
    outV.normal = float4(nSubd, 0.0);
    outV.texCoord = c0.texCoord * b0 + c1.texCoord * b1 + c2.texCoord * b2;
    outV.texCoordLayer1 = c0.texCoordLayer1 * b0 + c1.texCoordLayer1 * b1 + c2.texCoordLayer1 * b2;
    outV.texCoordLayer2 = c0.texCoordLayer2 * b0 + c1.texCoordLayer2 * b1 + c2.texCoordLayer2 * b2;
    outV.packedColor = lerpPackedColor(c0.packedColor, c1.packedColor, c2.packedColor, b0, b1, b2);

    const bool c1Dom = (b1 >= b0 && b1 >= b2);
    const bool c2Dom = (!c1Dom && b2 >= b0);
    outV.cluster = c1Dom ? c1.cluster : (c2Dom ? c2.cluster : c0.cluster);
    outV.lightStyles = c1Dom ? c1.lightStyles : (c2Dom ? c2.lightStyles : c0.lightStyles);

    if ((batch.flags & SUBD_BATCH_FLAG_BAKED_NORMALS) != 0u)
    {
        const float3 baseN = safeNormalize(c0.normal.xyz * b0 + c1.normal.xyz * b1 + c2.normal.xyz * b2);
        outV.__pad0 = packOctNormalSnorm16(baseN);
    }
    else
    {
        outV.__pad0 = 0u;
    }
    outV.__pad1 = 0u;
    outV.__pad2 = 0u;

    g_dstDynamicVertices[batch.dstBaseVertex + localVert] = outV;
}
