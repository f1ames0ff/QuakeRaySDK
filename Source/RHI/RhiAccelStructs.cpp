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

#include "RhiAccelStructs.h"

#include "DynamicBlasShape.h"
#include "DynamicDirtyAabb.h"
#include "RhiCommandRecorder.h"
#include "RhiFrameContext.h"
#include "RhiPipeline.h"

#include "../ASComponent.h"
#include "../ASManager.h"
#include "../Generated/ShaderCommonC.h"
#include "../GeomInfoManager.h"
#include "../OpacityMicromap.h"
#include "../VertexCollector.h"

#include <nvrhi/vulkan.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace qray;

// The two structures the instance synthesis crosses. The engine's VkAccelerationStructureInstanceKHR
// has a 48-byte row-major transform followed by the 24-bit custom index, the 8-bit mask, the 24-bit
// SBT offset, the 8-bit flags and the 64-bit BLAS reference; rt::InstanceDesc mirrors that field for
// field and flag bit for flag (nvrhi.h:1752-1783). The conversion below is field by field, so that
// the reference can become this module's BLAS handle, but the sizes and the flag bits still have to
// agree for the two records to describe the same instance.
static_assert(sizeof(VkAccelerationStructureInstanceKHR) == 64, "The engine's instance records must stay 64 bytes");
static_assert(sizeof(nvrhi::rt::InstanceDesc) == 64, "rt::InstanceDesc is the 64-byte Vulkan instance");
static_assert(sizeof(VkTransformMatrixKHR) == sizeof(nvrhi::rt::AffineTransform),
              "The engine's VkTransformMatrixKHR and rt::AffineTransform are both 12 row-major floats");
static_assert(static_cast<uint32_t>(nvrhi::rt::InstanceFlags::TriangleCullDisable) ==
                  static_cast<uint32_t>(VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR),
              "InstanceFlags and VkGeometryInstanceFlagsKHR must agree");
static_assert(static_cast<uint32_t>(nvrhi::rt::InstanceFlags::TriangleFrontCounterclockwise) ==
                  static_cast<uint32_t>(VK_GEOMETRY_INSTANCE_TRIANGLE_FRONT_COUNTERCLOCKWISE_BIT_KHR),
              "InstanceFlags and VkGeometryInstanceFlagsKHR must agree");
static_assert(static_cast<uint32_t>(nvrhi::rt::InstanceFlags::ForceOpaque) ==
                  static_cast<uint32_t>(VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR),
              "InstanceFlags and VkGeometryInstanceFlagsKHR must agree");
static_assert(static_cast<uint32_t>(nvrhi::rt::InstanceFlags::ForceNonOpaque) ==
                  static_cast<uint32_t>(VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR),
              "InstanceFlags and VkGeometryInstanceFlagsKHR must agree");

// The element strides the vertex-data set binds with (its StructuredBuffer_SRV items): the sizes the
// RT shaders' std430 types have, so a change to either struct has to change the bindings as well.
static_assert(sizeof(ShVertex) == 52, "ShVertex must stay the 52-byte vertex the vertex-data set binds");
static_assert(sizeof(ShGeometryInstance) == 256,
              "ShGeometryInstance must stay the 256-byte geometry record the vertex-data set binds");

namespace
{

bool IsFirstPersonFilter(VertexCollectorFilterTypeFlags filter)
{
    return (filter & (VertexCollectorFilterTypeFlagBits::PV_FIRST_PERSON |
                      VertexCollectorFilterTypeFlagBits::PV_FIRST_PERSON_VIEWER)) != 0;
}

bool IsChunkEligibleStaticFilter(VertexCollectorFilterTypeFlags filter)
{
    using FT = VertexCollectorFilterTypeFlagBits;
    return (filter & FT::CF_STATIC_NON_MOVABLE) != 0u &&
           (filter & FT::PV_WORLD_2) == 0u &&
           !IsFirstPersonFilter(filter);
}

struct VisibilityProbePush
{
    uint32_t chunkCount = 0u;
    uint32_t frameSeed = 0u;
    float rayLength = 0.0f;
    uint32_t pad = 0u;
};
static_assert(sizeof(VisibilityProbePush) == 16u, "VisibilityProbePush must stay 16 bytes");

constexpr char const *VISIBILITY_PROBE_SHADER_FILE_NAME = "CmVisibilityProbe.comp.spv";
constexpr size_t kMaxStaticOccluderTriangles = 200000u;
constexpr float kInstancedNearKeepDistSq = 64.0f; // 8.0 m squared
constexpr float kFrustumDrawPadMeters = 0.25f;

uint32_t ResolveOrigGeomIndex(const std::vector<uint32_t> &nonLiquidOrigGeomIndices, size_t idx)
{
    return idx < nonLiquidOrigGeomIndices.size() ? nonLiquidOrigGeomIndices[idx] : static_cast<uint32_t>(idx);
}

float PointToAabbDistanceSq(const float p[3], const float bmin[3], const float bmax[3])
{
    float distSq = 0.0f;
    for (int k = 0; k < 3; k++)
    {
        float d = 0.0f;
        if (p[k] < bmin[k])
        {
            d = bmin[k] - p[k];
        }
        else if (p[k] > bmax[k])
        {
            d = p[k] - bmax[k];
        }
        distSq += d * d;
    }
    return distSq;
}

bool AabbsOverlap(const float aMin[3], const float aMax[3], const float bMin[3], const float bMax[3])
{
    return aMin[0] <= bMax[0] && aMax[0] >= bMin[0] &&
           aMin[1] <= bMax[1] && aMax[1] >= bMin[1] &&
           aMin[2] <= bMax[2] && aMax[2] >= bMin[2];
}

bool ComputeLocalBoundsFromVertices(const std::vector<ShVertex> &verts,
                                    float outMin[3],
                                    float outMax[3])
{
    if (verts.empty())
    {
        return false;
    }
    constexpr float kInf = std::numeric_limits<float>::infinity();
    outMin[0] = outMin[1] = outMin[2] = kInf;
    outMax[0] = outMax[1] = outMax[2] = -kInf;
    for (const ShVertex &v : verts)
    {
        if (!std::isfinite(v.posX) || !std::isfinite(v.posY) || !std::isfinite(v.posZ))
        {
            return false;
        }
        outMin[0] = std::min(outMin[0], v.posX);
        outMin[1] = std::min(outMin[1], v.posY);
        outMin[2] = std::min(outMin[2], v.posZ);
        outMax[0] = std::max(outMax[0], v.posX);
        outMax[1] = std::max(outMax[1], v.posY);
        outMax[2] = std::max(outMax[2], v.posZ);
    }
    return outMin[0] <= outMax[0] && outMin[1] <= outMax[1] && outMin[2] <= outMax[2];
}

bool TransformLocalAabbToWorld(const QrTransform &xf,
                               const float localMin[3],
                               const float localMax[3],
                               float outMin[3],
                               float outMax[3])
{
    constexpr float kInf = std::numeric_limits<float>::infinity();
    outMin[0] = outMin[1] = outMin[2] = kInf;
    outMax[0] = outMax[1] = outMax[2] = -kInf;
    for (uint32_t corner = 0u; corner < 8u; corner++)
    {
        const float lx = (corner & 1u) ? localMax[0] : localMin[0];
        const float ly = (corner & 2u) ? localMax[1] : localMin[1];
        const float lz = (corner & 4u) ? localMax[2] : localMin[2];
        const float wx = xf.matrix[0][0] * lx + xf.matrix[0][1] * ly + xf.matrix[0][2] * lz + xf.matrix[0][3];
        const float wy = xf.matrix[1][0] * lx + xf.matrix[1][1] * ly + xf.matrix[1][2] * lz + xf.matrix[1][3];
        const float wz = xf.matrix[2][0] * lx + xf.matrix[2][1] * ly + xf.matrix[2][2] * lz + xf.matrix[2][3];
        if (!std::isfinite(wx) || !std::isfinite(wy) || !std::isfinite(wz))
        {
            return false;
        }
        outMin[0] = std::min(outMin[0], wx);
        outMin[1] = std::min(outMin[1], wy);
        outMin[2] = std::min(outMin[2], wz);
        outMax[0] = std::max(outMax[0], wx);
        outMax[1] = std::max(outMax[1], wy);
        outMax[2] = std::max(outMax[2], wz);
    }
    return true;
}

// The engine builds every static component with PREFER_FAST_TRACE and every dynamic one with
// PREFER_FAST_BUILD: SetupBLAS/UpdateBLAS pass fastTrace = !IsFastBuild(filter) to ASBuilder, and
// IsFastBuild is true for CF_DYNAMIC only (ASManager.cpp:460, :495, :1197-1205). NVRHI re-queries the
// build sizes at build time with these same flags and requires the create-time allocation to cover
// them (vulkan-raytracing.cpp:803-815), so the flag has to be identical here and in createAccelStruct.
constexpr nvrhi::rt::AccelStructBuildFlags STATIC_BLAS_BUILD_FLAGS =
    nvrhi::rt::AccelStructBuildFlags::PreferFastTrace;
const nvrhi::rt::AccelStructBuildFlags STATIC_MOVABLE_BLAS_BUILD_FLAGS =
    nvrhi::rt::AccelStructBuildFlags::PreferFastTrace | nvrhi::rt::AccelStructBuildFlags::AllowUpdate;
const nvrhi::rt::AccelStructBuildFlags DYNAMIC_BLAS_BUILD_FLAGS =
    nvrhi::rt::AccelStructBuildFlags::PreferFastBuild | nvrhi::rt::AccelStructBuildFlags::AllowUpdate;
constexpr nvrhi::rt::AccelStructBuildFlags TOP_LEVEL_BUILD_FLAGS =
    nvrhi::rt::AccelStructBuildFlags::PreferFastTrace;

// The module's TLAS bound: the engine's filter grid holds one static component and one dynamic
// filter per (change frequency, pass through, primary visibility) combination, at most one instance
// each (ASManager.cpp:55-68, VertexCollectorFilterType.cpp:29-33 keeps the grid at
// MAX_TOP_LEVEL_INSTANCE_COUNT). The engine's per-instance uniform arrays index by the same order, so
// never exceeding this keeps the two indexings aligned.
constexpr uint32_t MAX_TLAS_INSTANCES = MAX_TOP_LEVEL_INSTANCE_COUNT;
constexpr uint32_t MAX_TOTAL_TLAS_INSTANCES =
    MAX_TOP_LEVEL_INSTANCE_COUNT + MAX_INSTANCED_GEOMETRIES_COUNT;

// The AABB record matches VkAabbPositionsKHR (min xyz, max xyz = 24 bytes).
static_assert(sizeof(VkAabbPositionsKHR) == 24, "The particle AABB record must stay a VkAabbPositionsKHR");

// The engine's vertex-preprocessing blob, by the file name ShaderManager maps "CVertexPreprocess" to
// (ShaderManager.cpp:66): the RHI pass and the legacy renderer load the same shader.
const char *const VERTEX_PREPROCESS_SHADER_FILE_NAME = "CmVertexPreprocess.comp.spv";

// The specialization constant of that blob and the mode the RHI pass runs it in:
// [[vk::constant_id(0)]] const uint preprocessMode (CmVertexPreprocess.comp.hlsl:54), which the
// engine's own pipelines specialize to each of the three modes (VertexPreprocessing.cpp:124-168).
// VERT_PREPROC_MODE_ONLY_DYNAMIC processes exactly the instances the push mask marks dynamic, which
// is what the per-slot copies of this module need.
constexpr uint32_t VERTEX_PREPROCESS_MODE_SPEC_ID = 0;
constexpr uint32_t VERTEX_PREPROCESS_CHUNK_SPEC_ID = 1;
constexpr uint32_t VERTEX_PREPROCESS_DYNAMIC_CHUNKS = 64;

// The descriptor of a native wrap of an engine buffer that an acceleration-structure build reads.
//
// The descriptor of a native wrap of an engine *staging* buffer that the RHI list only copies from.
//
// The engine fills these buffers with plain host stores (persistently mapped, host coherent,
// VertexCollector.cpp:112-150), so NVRHI has never seen a write and, without a claim, would report an
// unknown prior state on the first use (state-tracking.cpp:290-297). CopySource is the state
// copyBuffer requires of the source (vulkan-buffer.cpp:249); claiming it with keepInitialState keeps
// the copy transition-free on every list, which is correct because the engine never writes the
// buffer from the GPU.
nvrhi::BufferDesc MakeCopySourceBufferDesc(uint64_t byteSize, std::string debugName)
{
    nvrhi::BufferDesc desc;
    desc.byteSize = byteSize;
    desc.initialState = nvrhi::ResourceStates::CopySource;
    desc.keepInitialState = true;
    desc.debugName = std::move(debugName);
    return desc;
}

// The descriptor of a native wrap of an engine device-local buffer that an RT shader reads as a
// structured buffer (the static vertex and index buffers of the vertex-data set, set 3).
//
//  - structStride is what a StructuredBuffer binding requires: the validation device rejects a
//    buffer whose desc has none (validation-device.cpp:1693-1699) and the binding-set creation
//    asserts the same (vulkan-resource-bindings.cpp:535-536). The value is the shader's element
//    stride, not the wrapped buffer's size, and on a native wrap it is bookkeeping only.
//  - NonPixelShaderResource is the state the engine's own barriers leave these buffers in after the
//    level load (CopyFromStaging's barrier declares SHADER_READ | SHADER_WRITE for the vertex data,
//    VertexCollector.cpp:674-675) and the state a ray-tracing-visible binding layout requires of a
//    shader-resource item (state-tracking.cpp:455-464 returns NonPixelShaderResource when the layout
//    has no pixel visibility, which the RT sets use). Claiming it with keepInitialState makes the
//    first bind transition-free and keeps the claim for every later list. The engine's writes are
//    invisible to NVRHI, so without a claim the first use would report an unknown prior state
//    (state-tracking.cpp:290-297).
nvrhi::BufferDesc MakeVertexDataBufferDesc(uint64_t byteSize, uint32_t structStride,
                                           bool isVertexBuffer, bool isIndexBuffer,
                                           std::string debugName)
{
    nvrhi::BufferDesc desc;
    desc.byteSize = byteSize;
    desc.structStride = structStride;

    // The flags serve the raster consumer of the same static buffers: the RHI shadow-map pass binds
    // them as vertex/index buffers and NVRHI's binding checks read the flags (the Vulkan usage bits
    // come from the engine's own creation, VertexCollector.cpp - a native wrap cannot add bits).
    desc.isVertexBuffer = isVertexBuffer;
    desc.isIndexBuffer = isIndexBuffer;

    // The RHI vertex-preprocessing pass binds the static vertex buffer as a UAV (binding 0 of its
    // set 1), so that wrap has to declare the capability too (validation-device.cpp:1709-1715); the
    // engine's own preprocessing binds the same buffer as a storage buffer, which its creation
    // carries (VertexCollector.cpp:73-77). The index wrap stays without the flag - the pass reads it
    // as an SRV.
    desc.canHaveUAVs = isVertexBuffer;
    desc.isAccelStructBuildInput = true;

    desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    desc.keepInitialState = true;
    desc.debugName = std::move(debugName);
    return desc;
}

// The debug name of one of this module's BLAS: the engine's name for the change-frequency /
// pass-through pair ("BLAS static opaque", VertexCollectorFilterType.cpp:177-205) plus the filter
// grid index, which disambiguates the five primary-visibility variants that share it (GetID is the
// 0..44 grid index the engine keys its dynamic build hashes by, ASManager.cpp:637).
std::string MakeBlasDebugName(VertexCollectorFilterTypeFlags filter)
{
    const char *filterName = VertexCollectorFilterTypeFlags_GetNameForBLAS(filter);

    return std::string("RHI ") + (filterName != nullptr ? filterName : "BLAS") +
           " (filter " + std::to_string(VertexCollectorFilterTypeFlags_GetID(filter)) + ")";
}

// One entry of the engine's per-surface geometry list as an NVRHI geometry descriptor.
//
// The engine's descriptors store absolute device addresses into the collector's device-local
// buffers; NVRHI takes a handle plus an offset (getBufferAddress adds the offset to the wrapped
// buffer's own device address, vulkan-raytracing.cpp:40-47), so the offsets below are the same
// subtractions GetGeometryDrawInfos performs (VertexCollector.cpp:832-835, :861-866). For a dynamic
// build the handle is this module's copy buffer instead of the engine's device-local buffer, but the
// offsets stay the same: the copy starts at 0 with the same layout, and the addresses used for the
// subtraction are the engine's device-local ones.
//
// 'transforms' is the collector's CPU-side staging array of one row-major 3x4 matrix per geometry;
// the engine's transformData address selects the matrix, exactly as GetGeometryDrawInfos does
// (VertexCollector.cpp:873-885). NVRHI copies the 12 floats into its own upload buffer at build time
// and gives the build that device address (vulkan-raytracing.cpp:120-146), so the engine's device
// transforms buffer is never referenced by NVRHI.
// The topology identity of one geometry: everything a refit build may not change (the buffers,
// their offsets and counts, the stride, the indexedness, the flags and the transform's presence),
// and deliberately not the transform values, which a refit is meant to pick up.
static void AppendGeometryIdentity(std::vector<uint64_t> &id,
                                   const VkAccelerationStructureGeometryKHR &src,
                                   const VkAccelerationStructureBuildRangeInfoKHR &range,
                                   VkDeviceAddress vertexBufferAddress,
                                   VkDeviceAddress indexBufferAddress,
                                   nvrhi::IBuffer *vertexBuffer,
                                   nvrhi::IBuffer *indexBuffer)
{
    const VkAccelerationStructureGeometryTrianglesDataKHR &triangles = src.geometry.triangles;
    const bool indexed = triangles.indexType == VK_INDEX_TYPE_UINT32;

    id.push_back(reinterpret_cast<uintptr_t>(vertexBuffer));
    id.push_back(reinterpret_cast<uintptr_t>(indexBuffer));
    id.push_back(triangles.vertexData.deviceAddress - vertexBufferAddress);
    id.push_back(triangles.vertexStride);
    id.push_back(triangles.maxVertex);
    id.push_back(indexed ? 1u : 0u);
    id.push_back(indexed ? (triangles.indexData.deviceAddress - indexBufferAddress) : 0u);
    id.push_back(indexed ? triangles.indexType : 0u);
    id.push_back(range.primitiveCount);
    id.push_back(range.primitiveOffset);
    id.push_back(range.firstVertex);
    id.push_back((src.flags & VK_GEOMETRY_OPAQUE_BIT_KHR) != 0 ? 1u : 0u);
    id.push_back(triangles.transformData.deviceAddress);
}

nvrhi::rt::GeometryDesc MakeGeometryDesc(const VkAccelerationStructureGeometryKHR &src,
                                         const VkAccelerationStructureBuildRangeInfoKHR &range,
                                         VkDeviceAddress vertexBufferAddress,
                                         VkDeviceAddress indexBufferAddress,
                                         VkDeviceAddress transformsBufferAddress,
                                         const VkTransformMatrixKHR *transforms,
                                         nvrhi::IBuffer *vertexBuffer,
                                         nvrhi::IBuffer *indexBuffer)
{
    const VkAccelerationStructureGeometryTrianglesDataKHR &srcTriangles = src.geometry.triangles;

    nvrhi::rt::GeometryTriangles triangles;
    triangles.vertexBuffer = vertexBuffer;
    triangles.vertexOffset = srcTriangles.vertexData.deviceAddress - vertexBufferAddress;
    // The engine's vertex format is R32G32B32_SFLOAT with the position as the first member of the
    // 52-byte ShVertex (posX/posY/posZ contiguous float[3] at offset 0).
    triangles.vertexFormat = nvrhi::Format::RGB32_FLOAT;
    triangles.vertexStride = srcTriangles.vertexStride;
    // The engine stores the vertex count in maxVertex (VertexCollector.cpp:286); NVRHI turns its
    // vertexCount into maxVertex = count - 1 (vulkan-raytracing.cpp:118), the highest index the
    // data can reference.
    triangles.vertexCount = (range.primitiveCount == 0u) ? 0u : srcTriangles.maxVertex;

    if (srcTriangles.indexType == VK_INDEX_TYPE_UINT32)
    {
        triangles.indexBuffer = indexBuffer;
        triangles.indexOffset = srcTriangles.indexData.deviceAddress - indexBufferAddress;
        triangles.indexFormat = nvrhi::Format::R32_UINT;
        // NVRHI derives its primitive count as indexCount / 3 (vulkan-raytracing.cpp:177-179) and
        // the engine's range holds its own count (VertexCollector.cpp:226, :311), so this
        // reproduces it exactly.
        triangles.indexCount = range.primitiveCount * 3;
    }
    else
    {
        // Non-indexed geometry: both sides take vertexCount / 3 primitives.
        triangles.indexFormat = nvrhi::Format::UNKNOWN;
    }

    nvrhi::rt::GeometryDesc result;
    result.setTriangles(triangles);

    if (transforms != nullptr && transformsBufferAddress != 0 &&
        srcTriangles.transformData.deviceAddress >= transformsBufferAddress)
    {
        const uint32_t transformIndex =
            uint32_t((srcTriangles.transformData.deviceAddress - transformsBufferAddress) /
                     sizeof(VkTransformMatrixKHR));

        nvrhi::rt::AffineTransform transform;
        memcpy(transform, &transforms[transformIndex], sizeof(transform));
        result.setTransform(transform);
    }

    // The engine marks fully opaque geometry OPAQUE and everything else NO_DUPLICATE_ANY_HIT
    // (VertexCollector.cpp:280-281).
    result.setFlags((src.flags & VK_GEOMETRY_OPAQUE_BIT_KHR) != 0
                        ? nvrhi::rt::GeometryFlags::Opaque
                        : nvrhi::rt::GeometryFlags::NoDuplicateAnyHitInvocation);

    return result;
}

// One record filled by ASManager::GetTLASInstanceForFilter as this module's instance: every field is
// translated, and the reference - which the engine's helper deliberately leaves alone, because a
// bare filter carries no BLAS - becomes this module's handle (the one thing the engine cannot
// supply). Field-by-field, not memcpy, so the reference is setBLAS and the flag bits are the
// explicitly asserted ones.
nvrhi::rt::InstanceDesc MakeInstanceDesc(const VkAccelerationStructureInstanceKHR &src,
                                         nvrhi::rt::IAccelStruct *blas)
{
    nvrhi::rt::InstanceDesc result;

    nvrhi::rt::AffineTransform transform;
    memcpy(transform, &src.transform, sizeof(transform));
    result.setTransform(transform);

    result.setInstanceID(src.instanceCustomIndex);
    result.setInstanceMask(src.mask);
    result.setInstanceContributionToHitGroupIndex(src.instanceShaderBindingTableRecordOffset);
    result.setFlags(static_cast<nvrhi::rt::InstanceFlags>(src.flags));
    result.setBLAS(blas);

    return result;
}

// The create-time headroom of a dynamic filter (see RhiAccelStructs.h, "Dynamic BLAS sizing and
// replacement"): from the real build descriptors and the real shape - where the shape holds five
// numbers per geometry: primitive count, vertex count (the engine's maxVertex), vertex stride,
// uint32-indexedness and transform presence - builds the padded descriptors the handle is created
// from and the padded shape that becomes its reuse envelope. Every real geometry keeps its identity
// fields and gets its primitive and vertex counts padded by 'percent' with small floors; 'percent'
// percent more slots are appended, sized from the list's mean counts and carrying the list's most
// common stride/indexedness/transform triple, so a list that fluctuates within that padding reuses
// the handle and its allocation.
struct IdentityBucket
{
    uint32_t stride = 0;
    uint32_t indexed = 0;
    uint32_t hasTransform = 0;
    size_t   firstIndex = 0;
    size_t   count = 0;
};

struct IdentityKey
{
    uint32_t stride = 0;
    uint32_t indexed = 0;
    uint32_t hasTransform = 0;
    size_t   index = 0;
};

static bool IncrementMatchingIdentityBucket(IdentityBucket *buckets,
                                            size_t bucketCount,
                                            const IdentityKey &key)
{
    for (size_t b = 0; b < bucketCount; b++)
    {
        if (buckets[b].stride == key.stride &&
            buckets[b].indexed == key.indexed &&
            buckets[b].hasTransform == key.hasTransform)
        {
            buckets[b].count++;
            return true;
        }
    }
    return false;
}

static void RecordIdentityBucket(const IdentityKey &key,
                                 IdentityBucket (&buckets)[16],
                                 size_t &bucketCount,
                                 std::vector<IdentityBucket> &overflowBuckets)
{
    if (IncrementMatchingIdentityBucket(buckets, bucketCount, key) ||
        IncrementMatchingIdentityBucket(overflowBuckets.data(), overflowBuckets.size(), key))
    {
        return;
    }

    const IdentityBucket nb{ key.stride, key.indexed, key.hasTransform, key.index, 1 };
    if (bucketCount < 16)
    {
        buckets[bucketCount++] = nb;
    }
    else
    {
        overflowBuckets.push_back(nb);
    }
}

static size_t FindDominantIdentityIndex(const std::vector<uint32_t> &shape, size_t geometryCount)
{
    IdentityBucket buckets[16];
    size_t bucketCount = 0;
    std::vector<IdentityBucket> overflowBuckets;

    for (size_t i = 0; i < geometryCount; i++)
    {
        const IdentityKey key{ shape[i * 5 + 2], shape[i * 5 + 3], shape[i * 5 + 4], i };
        RecordIdentityBucket(key, buckets, bucketCount, overflowBuckets);
    }

    size_t reference = 0;
    size_t referenceMatches = 0;
    for (size_t b = 0; b < bucketCount; b++)
    {
        if (buckets[b].count > referenceMatches)
        {
            referenceMatches = buckets[b].count;
            reference = buckets[b].firstIndex;
        }
    }
    for (const IdentityBucket &ob : overflowBuckets)
    {
        if (ob.count > referenceMatches)
        {
            referenceMatches = ob.count;
            reference = ob.firstIndex;
        }
    }
    return reference;
}

static uint32_t PadDynamicCount(uint32_t value, uint32_t percent, uint32_t minimum)
{
    const uint32_t scaled = value + uint32_t((uint64_t(value) * percent + 99) / 100);
    return scaled > value + minimum ? scaled : value + minimum;
}

static void ComputeHeadroomReserveCounts(const std::vector<uint32_t> &shape,
                                         const std::vector<size_t> &rankOrder,
                                         const std::vector<uint32_t> &peakPrims,
                                         const std::vector<uint32_t> &peakVerts,
                                         size_t geometryCount,
                                         uint32_t &outBasePrims,
                                         uint32_t &outBaseVerts)
{
    if (!peakPrims.empty())
    {
        const size_t quartileIdx = peakPrims.size() / 4;
        outBasePrims = peakPrims[quartileIdx];
        outBaseVerts = quartileIdx < peakVerts.size() ? peakVerts[quartileIdx] : outBasePrims;
        return;
    }

    std::vector<uint32_t> curVerts(geometryCount);
    for (size_t i = 0; i < geometryCount; i++)
    {
        curVerts[i] = shape[i * 5 + 1];
    }
    std::sort(curVerts.begin(), curVerts.end(), [](uint32_t a, uint32_t b) { return a > b; });
    const size_t quartileIdx = geometryCount / 4;
    outBasePrims = shape[rankOrder[quartileIdx] * 5];
    outBaseVerts = curVerts[quartileIdx];
}

static uint32_t SelectPaddedHeadroomCount(size_t rank,
                                          uint32_t currentCount,
                                          const std::vector<uint32_t> &peaks,
                                          uint32_t percent,
                                          uint32_t minPadding,
                                          uint32_t fallbackPadded,
                                          bool useFallbackWhenMissing)
{
    if (rank < peaks.size())
    {
        return PadDynamicCount(std::max(currentCount, peaks[rank]), percent, minPadding);
    }

    return useFallbackWhenMissing ? fallbackPadded : PadDynamicCount(currentCount, percent, minPadding);
}

static void AppendPaddedHeadroomGeometry(const nvrhi::rt::GeometryDesc &sourceGeom,
                                       const uint32_t *shapeTuple,
                                       uint32_t primitiveCount,
                                       uint32_t vertexCount,
                                       std::vector<nvrhi::rt::GeometryDesc> &paddedGeometries,
                                       std::vector<uint32_t> &paddedShape)
{
    nvrhi::rt::GeometryDesc padded = sourceGeom;
    nvrhi::rt::GeometryTriangles &triangles = padded.geometryData.triangles;
    const bool indexed = triangles.indexFormat != nvrhi::Format::UNKNOWN;

    if (indexed)
    {
        triangles.indexCount = primitiveCount * 3;
    }
    triangles.vertexCount = vertexCount;

    paddedGeometries.push_back(padded);
    paddedShape.push_back(indexed ? primitiveCount : vertexCount / 3);
    paddedShape.push_back(vertexCount);
    paddedShape.push_back(shapeTuple[2]);
    paddedShape.push_back(shapeTuple[3]);
    paddedShape.push_back(shapeTuple[4]);
}

static void BuildDynamicHeadroom(const std::vector<nvrhi::rt::GeometryDesc> &geometries,
                                 const std::vector<uint32_t> &shape,
                                 uint32_t percent,
                                 const std::vector<uint32_t> &peakPrims,
                                 const std::vector<uint32_t> &peakVerts,
                                 std::vector<nvrhi::rt::GeometryDesc> &paddedGeometries,
                                 std::vector<uint32_t> &paddedShape)
{
    constexpr uint32_t MIN_PRIMITIVE_PADDING = 64;
    constexpr uint32_t MIN_VERTEX_PADDING = 128;
    constexpr size_t   MIN_EXTRA_SLOTS = 64;

    const size_t geometryCount = shape.size() / 5;

    if (percent == 0 || geometryCount == 0 || geometryCount != geometries.size())
    {
        return;
    }

    const size_t reference = FindDominantIdentityIndex(shape, geometryCount);

    std::vector<size_t> rankOrder(geometryCount);
    for (size_t i = 0; i < geometryCount; i++)
    {
        rankOrder[i] = i;
    }
    std::sort(rankOrder.begin(), rankOrder.end(), [&shape](size_t a, size_t b) {
        return shape[a * 5] > shape[b * 5];
    });

    std::vector<uint32_t> rankToPeakIndex(geometryCount, 0u);
    for (size_t rank = 0; rank < geometryCount; rank++)
    {
        rankToPeakIndex[rankOrder[rank]] = static_cast<uint32_t>(rank);
    }

    const size_t baseCount = std::max(geometryCount, peakPrims.size());
    const size_t extraSlots = std::max(baseCount * percent / 100, MIN_EXTRA_SLOTS);

    uint32_t reserveBasePrims = 0;
    uint32_t reserveBaseVerts = 0;
    ComputeHeadroomReserveCounts(shape, rankOrder, peakPrims, peakVerts, geometryCount,
                                 reserveBasePrims, reserveBaseVerts);

    const uint32_t reservePrimitives = PadDynamicCount(reserveBasePrims, percent, MIN_PRIMITIVE_PADDING);
    const uint32_t reserveVertices = PadDynamicCount(reserveBaseVerts, percent, MIN_VERTEX_PADDING);

    paddedGeometries.reserve(baseCount + extraSlots);
    paddedShape.reserve((baseCount + extraSlots) * 5);

    for (size_t i = 0; i < geometryCount; i++)
    {
        const size_t rank = rankToPeakIndex[i];
        const uint32_t primitiveCount = SelectPaddedHeadroomCount(
            rank, shape[i * 5 + 0], peakPrims, percent, MIN_PRIMITIVE_PADDING, 0u, false);
        const uint32_t vertexCount = SelectPaddedHeadroomCount(
            rank, shape[i * 5 + 1], peakVerts, percent, MIN_VERTEX_PADDING, 0u, false);
        AppendPaddedHeadroomGeometry(geometries[i], &shape[i * 5], primitiveCount, vertexCount,
                                     paddedGeometries, paddedShape);
    }

    for (size_t rank = geometryCount; rank < baseCount + extraSlots; rank++)
    {
        const uint32_t slotPrims = SelectPaddedHeadroomCount(
            rank, 0u, peakPrims, percent, MIN_PRIMITIVE_PADDING, reservePrimitives, true);
        const uint32_t slotVerts = SelectPaddedHeadroomCount(
            rank, 0u, peakVerts, percent, MIN_VERTEX_PADDING, reserveVertices, true);
        AppendPaddedHeadroomGeometry(geometries[reference], &shape[reference * 5], slotPrims, slotVerts,
                                     paddedGeometries, paddedShape);
    }
}

}

namespace qray::rhi
{

RhiAccelStructs::RhiAccelStructs()
{
    gpuFeedbackSlotStaticGeneration.fill(UINT32_MAX);
}

RhiAccelStructs::~RhiAccelStructs()
{
    if (device != nullptr)
    {
        // The structures and the wraps may still be referenced by a recorded, not yet finished
        // submission, and the engine's own fences prove nothing about the NVRHI queue
        // (RhiFrameContext.h). Teardown therefore waits for the device first - exactly as the frame
        // skeleton's destructor does (NvrhiFrameSkeleton.cpp:138-144) - and then drops the handles
        // directly, because the retire queue may be gone by now.
        device->waitForIdle();
    }

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        topLevel[i] = nullptr;
        gpuParticleBlas[i] = nullptr;
        gpuParticleBlasCapacity[i] = 0;
        gpuParticleProxyActive[i] = false;
        lastTlasInstances[i].clear();

        for (DynamicBlas &blas : dynamicBlas[i])
        {
            blas.handle = nullptr;
        }
        dynamicBlas[i].clear();

        dynamicCopies[i].vertex = nullptr;
        dynamicCopies[i].index = nullptr;
        dynamicCopies[i].vertexCapacity = 0;
        dynamicCopies[i].indexCapacity = 0;
        dynamicCopies[i].vertexBytes = 0;
        dynamicCopies[i].indexBytes = 0;

        stagingVertexBuffer[i] = nullptr;
        stagingIndexBuffer[i] = nullptr;

        geometryStagingBuffer[i] = nullptr;
        vertexDataCopies[i].geometryInstances = nullptr;
        vertexDataCopies[i].geometryInstancesCapacity = 0;
        vertexDataCopies[i].matchPrev = nullptr;
        vertexDataCopies[i].matchPrevCapacity = 0;
    }

    for (StaticBlas &blas : staticBlas)
    {
        blas.handle = nullptr;
        for (uint32_t slot = 0; slot < MAX_FRAMES_IN_FLIGHT; slot++)
        {
            blas.movableHandles[slot] = nullptr;
        }
    }
    staticBlas.clear();
    staticOmms.clear();
    for (StaticChunkBlas &cb : staticChunkBlas)
    {
        cb.handle = nullptr;
    }
    staticChunkBlas.clear();
    chunkAabbBuffer = nullptr;
    chunkAabbCount = 0u;
    instancedBlas.clear();
    for (LiquidWaveBlas &lw : liquidWaveBlas)
    {
        for (uint32_t r = 0u; r < 3u; r++)
        {
            lw.handles[r] = nullptr;
        }
    }
    liquidWaveBlas.clear();

    staticVertexDataBuffer = nullptr;
    staticIndexDataBuffer = nullptr;
    previousVertexBuffer = nullptr;
    previousVertexCapacity = 0;
    previousIndexBuffer = nullptr;
    previousIndexCapacity = 0;
    vertexNormalAccumBuffer = nullptr;
    vertexNormalAccumCapacity = 0;
    texCoordStagingBuffer = nullptr;
    texCoordStagingCapacity = 0;
    texCoordUploadScratch.clear();
    texCoordCopyRegions.clear();

    vertexPreprocessAllPipeline = nullptr;
    vertexPreprocessPipeline = nullptr;
    vertexPreprocessAllSpecializedShader = nullptr;
    vertexPreprocessSpecializedShader = nullptr;
    vertexPreprocessShader = nullptr;
    vertexPreprocessPushLayout = nullptr;
    vertexPreprocessVertexDataLayout = nullptr;
    vertexPreprocessUniformLayout = nullptr;
    vertexPreprocessUniformSet = nullptr;
    vertexPreprocessUniformBuffer = nullptr;

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        vertexPreprocessTargets[i].set = nullptr;

        for (nvrhi::IBuffer *&buffer : vertexPreprocessTargets[i].buffers)
        {
            buffer = nullptr;
        }

        visibilityProbeTlasSet[i] = nullptr;
        visibilityProbeTlasKey[i] = nullptr;
        visibilityProbeGeomSet[i] = nullptr;
        visibilityProbeGeomKey[i] = nullptr;
    }

    visibilityProbeChunkSet = nullptr;
    visibilityProbeChunkKey = nullptr;
    visibilityProbeUniformSet = nullptr;
    visibilityProbeUniformKey = nullptr;
    visibilityProbePipeline = nullptr;
    visibilityProbeRayStatsLayout = nullptr;
    visibilityProbePushLayout = nullptr;
    visibilityProbeChunkLayout = nullptr;
    visibilityProbeGeomLayout = nullptr;
    visibilityProbeUniformLayout = nullptr;
    visibilityProbeTlasLayout = nullptr;
    visibilityProbeShader = nullptr;

    device = nullptr;
    frameContext = nullptr;
    asManager = nullptr;
}

bool RhiAccelStructs::Create(nvrhi::IDevice *pDevice,
                             RhiFrameContext *pFrameContext,
                             ASManager *pAsManager,
                             PrintFunction pfnPrint)
{
    if (device != nullptr)
    {
        return true;
    }

    print = std::move(pfnPrint);

    if (pDevice == nullptr || pFrameContext == nullptr || pAsManager == nullptr)
    {
        print("Warning: RHI: the acceleration structures need the RHI device, the frame context and "
              "the engine's AS manager");
        return false;
    }

    const std::shared_ptr<VertexCollector> &staticCollector = pAsManager->GetStaticCollector();
    if (staticCollector == nullptr)
    {
        print("Warning: RHI: the engine's static vertex collector is unavailable, no acceleration "
              "structures are created");
        return false;
    }

    // Unified wraps of the engine's static device-local vertex and index buffers (usable as
    // AS build input, Compute UAV/SRV, Transfer dst, and ShadowMap vertex/index input).
    nvrhi::BufferHandle staticVertexData = pDevice->createHandleForNativeBuffer(
        nvrhi::ObjectTypes::VK_Buffer,
        nvrhi::Object(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(staticCollector->GetVertexBuffer()))),
        MakeVertexDataBufferDesc(staticCollector->GetVertexBufferSize(), sizeof(ShVertex),
                                 true, false,
                                 "RHI static vertices (unified)"));

    nvrhi::BufferHandle staticIndexData = pDevice->createHandleForNativeBuffer(
        nvrhi::ObjectTypes::VK_Buffer,
        nvrhi::Object(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(staticCollector->GetIndexBuffer()))),
        MakeVertexDataBufferDesc(staticCollector->GetIndexBufferSize(), sizeof(uint32_t),
                                 false, true,
                                 "RHI static indices (unified)"));

    if (staticVertexData == nullptr || staticIndexData == nullptr)
    {
        print("Warning: RHI: failed to wrap the engine's static geometry buffers, no acceleration "
              "structures are created");
        return false;
    }

    // The per-slot dynamic staging buffers are the copy sources of the per-frame transfer
    // (MakeCopySourceBufferDesc above holds the state rationale); their sizes equal the device-local
    // sizes (VertexCollector.cpp:121-136), which the wrap needs for its bookkeeping desc. Slot 0
    // owns the device-local buffers, the other slots have their own staging (VertexCollector.cpp:
    // 91-110).
    nvrhi::BufferHandle stagingVertex[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BufferHandle stagingIndex[MAX_FRAMES_IN_FLIGHT];

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        const std::shared_ptr<VertexCollector> &dynamicCollector = pAsManager->GetDynamicCollector(i);
        if (dynamicCollector == nullptr)
        {
            print("Warning: RHI: the engine's dynamic vertex collector is unavailable, no "
                  "acceleration structures are created");
            return false;
        }

        const VkBuffer engineStagingVertex = dynamicCollector->GetStagingVertexBuffer();
        const VkBuffer engineStagingIndex = dynamicCollector->GetStagingIndexBuffer();
        if (engineStagingVertex == VK_NULL_HANDLE || engineStagingIndex == VK_NULL_HANDLE)
        {
            print("Warning: RHI: the engine's dynamic staging buffers are unavailable, no "
                  "acceleration structures are created");
            return false;
        }

        stagingVertex[i] = pDevice->createHandleForNativeBuffer(
            nvrhi::ObjectTypes::VK_Buffer,
            nvrhi::Object(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(engineStagingVertex))),
            MakeCopySourceBufferDesc(dynamicCollector->GetVertexBufferSize(),
                                     "RHI dynamic vertices slot " + std::to_string(i) + " (copy source)"));

        stagingIndex[i] = pDevice->createHandleForNativeBuffer(
            nvrhi::ObjectTypes::VK_Buffer,
            nvrhi::Object(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(engineStagingIndex))),
            MakeCopySourceBufferDesc(dynamicCollector->GetIndexBufferSize(),
                                     "RHI dynamic indices slot " + std::to_string(i) + " (copy source)"));

        if (stagingVertex[i] == nullptr || stagingIndex[i] == nullptr)
        {
            print("Warning: RHI: failed to wrap the engine's dynamic staging buffers, no "
                  "acceleration structures are created");
            return false;
        }
    }

    device = pDevice;
    frameContext = pFrameContext;
    asManager = pAsManager;
#ifdef NVRHI_VULKAN_OMM_PATCHED
    supportsOpacityMicromap = pDevice->queryFeatureSupport(nvrhi::Feature::RayTracingOpacityMicromap);
#else
    supportsOpacityMicromap = false;
#endif

    // The vertex-data set (RT set 3) the traced passes read. The static buffers are wrapped a second
    // time, with the stride the StructuredBuffer bindings need and the state the engine's own level
    // load leaves them in (MakeVertexDataBufferDesc); the AS-input wraps above are deliberately left
    // without a stride, so the two uses never share a NVRHI tracking entry. The geometry manager's
    // per-slot staging buffers become the copy sources of the per-frame geometry-record copies
    // (MakeCopySourceBufferDesc holds the state rationale: the engine writes them with host stores).
    // A missing engine object or a failed wrap does not disable the AS stream - it only makes the
    // vertex-data getters answer with nulls, and the caller then keeps the set unbound.
    nvrhi::BufferHandle geometryStaging[MAX_FRAMES_IN_FLIGHT];

    const std::shared_ptr<GeomInfoManager> &geomInfoMgr = pAsManager->GetGeomInfoManager();
    if (geomInfoMgr == nullptr)
    {
        print("Warning: RHI: the engine's geometry-instance manager is unavailable, the RT "
              "vertex-data set is skipped");
        vertexDataCreationFailed = true;
    }

    // Slot 0 and the other slots share one geometry buffer, but each slot has its own staging buffer
    // (AutoBuffer.cpp:44-55 creates one per frame), and the RHI copies read the slot's own (dynamic
    // records are written to the current slot's staging only, WriteGeomInfo's frameBegin/frameEnd).
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT && !vertexDataCreationFailed; i++)
    {
        const VkBuffer engineStaging = geomInfoMgr->GetStagingBuffer(i);
        if (engineStaging == VK_NULL_HANDLE)
        {
            print("Warning: RHI: the engine's geometry staging buffer is unavailable, the RT "
                  "vertex-data set is skipped");
            vertexDataCreationFailed = true;
            break;
        }

        geometryStaging[i] = pDevice->createHandleForNativeBuffer(
            nvrhi::ObjectTypes::VK_Buffer,
            nvrhi::Object(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(engineStaging))),
            MakeCopySourceBufferDesc(geomInfoMgr->GetBufferSize(),
                                     "RHI geometry records staging slot " + std::to_string(i) + " (copy source)"));

        if (geometryStaging[i] == nullptr)
        {
            print("Warning: RHI: failed to wrap the engine's geometry staging buffer, the RT "
                  "vertex-data set is skipped");
            vertexDataCreationFailed = true;
        }
    }

    // Every RHI-side vertex-data copy is created here, with a minimal size (the match table with its
    // full one), so that GetVertexDataBuffers answers with eight non-null handles from the first
    // frame on and the caller never has to track which of them has been needed before; the first
    // frame that brings more grows them under the doubling policy above. The contents are undefined
    // until the frame that copies or writes them, and no instance references an undefined range.
    if (!vertexDataCreationFailed)
    {
        for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT && !vertexDataCreationFailed; i++)
        {
            const std::shared_ptr<VertexCollector> &dynamicCollector = pAsManager->GetDynamicCollector(i);

            const uint64_t maxDynVertBytes = uint64_t(dynamicCollector->GetVertexBufferSize());
            const uint64_t maxDynIdxBytes = uint64_t(dynamicCollector->GetIndexBufferSize());
            const uint64_t initDynVertBytes = std::min<uint64_t>(4ull << 20, maxDynVertBytes);
            const uint64_t initDynIdxBytes = std::min<uint64_t>(2ull << 20, maxDynIdxBytes);

            vertexDataCreationFailed =
                !EnsureDynamicCopyBuffer(dynamicCopies[i].vertex, dynamicCopies[i].vertexCapacity,
                                         initDynVertBytes, maxDynVertBytes,
                                         sizeof(ShVertex), true, false, i, "vertex") ||
                !EnsureDynamicCopyBuffer(dynamicCopies[i].index, dynamicCopies[i].indexCapacity,
                                         initDynIdxBytes, maxDynIdxBytes,
                                         sizeof(uint32_t), false, true, i, "index") ||
                !EnsureVertexDataCopyBuffer(vertexDataCopies[i].geometryInstances,
                                            vertexDataCopies[i].geometryInstancesCapacity,
                                            uint64_t(geomInfoMgr->GetBufferSize()), uint64_t(geomInfoMgr->GetBufferSize()),
                                            sizeof(ShGeometryInstance), i, "geometry records") ||
                !EnsureVertexDataCopyBuffer(vertexDataCopies[i].matchPrev, vertexDataCopies[i].matchPrevCapacity,
                                            uint64_t(geomInfoMgr->GetMatchPrevSize()),
                                            uint64_t(geomInfoMgr->GetMatchPrevSize()), sizeof(int32_t), i,
                                            "geometry match");
        }

        if (!vertexDataCreationFailed)
        {
            const std::shared_ptr<VertexCollector> &dynamicCollector = pAsManager->GetDynamicCollector(0);

            vertexDataCreationFailed =
                !EnsureVertexDataCopyBuffer(previousVertexBuffer, previousVertexCapacity, sizeof(ShVertex),
                                            uint64_t(dynamicCollector->GetVertexBufferSize()), sizeof(ShVertex), 0,
                                            "previous dynamic vertices") ||
                !EnsureVertexDataCopyBuffer(previousIndexBuffer, previousIndexCapacity, sizeof(uint32_t),
                                            uint64_t(dynamicCollector->GetIndexBufferSize()), sizeof(uint32_t), 0,
                                            "previous dynamic indices");
        }
    }

    staticVertexDataBuffer = std::move(staticVertexData);
    staticIndexDataBuffer = std::move(staticIndexData);

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        stagingVertexBuffer[i] = std::move(stagingVertex[i]);
        stagingIndexBuffer[i] = std::move(stagingIndex[i]);
        geometryStagingBuffer[i] = std::move(geometryStaging[i]);
    }

    {
        std::lock_guard<std::mutex> lock(visibilitySnapshotMutex);
        staticGeneration = pAsManager->GetStaticGeneration();
    }
    staticMovableRevision = pAsManager->GetStaticMovableRevision();
    instancedGeneration = pAsManager->GetInstancedGeneration();

    return true;
}

bool RhiAccelStructs::CreateVertexPreprocessing(const char *pShaderFolderPath)
{
    if (vertexPreprocessPipeline != nullptr)
    {
        return true;
    }

    if (device == nullptr || vertexPreprocessCreationFailed)
    {
        return false;
    }

    const std::string folder = pShaderFolderPath != nullptr ? pShaderFolderPath : "";
    const std::string blobPath = folder + VERTEX_PREPROCESS_SHADER_FILE_NAME;

    // The engine's own blob, so the RHI pass and the legacy pass are the same shader. The load
    // helper stays silent about a missing or unreadable blob (RhiPipeline.h); the warning here is
    // the module's, and it is the only one - RecordVertexPreprocessing then records nothing.
    vertexPreprocessShader = rhi::loadShader(device, blobPath, nvrhi::ShaderType::Compute,
                                             "RHI vertex preprocessing");

    if (vertexPreprocessShader == nullptr)
    {
        vertexPreprocessCreationFailed = true;
        print(("Warning: RHI: cannot load the engine's vertex-preprocessing shader \"" + blobPath +
               "\", the dynamic geometry keeps the uploaded normals").c_str());
        return false;
    }

    // Set 0: the global uniform at raw binding 0, the engine's own set 0 (GlobalUniform.cpp:55-59).
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setConstantBufferOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(BINDING_GLOBAL_UNIFORM));

        vertexPreprocessUniformLayout = device->createBindingLayout(desc);
    }

    // Set 1: the five buffers the compiled blob statically references, at their raw bindings: the
    // two vertex buffers as UAVs (the engine's own preprocessing layout binds them as storage
    // buffers, ASManager.cpp:155-195) and the two index buffers plus the geometry-instance buffer as
    // SRVs. Bindings 5..7 of the engine's layout are not in the blob's interface - the dynamic
    // branch never reads the match table or the previous-frame pair - so the layout is partial, like
    // the traced passes' set 3.
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setShaderResourceOffset(0)
                                   .setUnorderedAccessViewOffset(0));

        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(BINDING_VERTEX_BUFFER_STATIC));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(BINDING_VERTEX_BUFFER_DYNAMIC));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_INDEX_BUFFER_STATIC));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_INDEX_BUFFER_DYNAMIC));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_GEOMETRY_INSTANCES));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(BINDING_VERTEX_NORMAL_ACCUM));

        vertexPreprocessVertexDataLayout = device->createBindingLayout(desc);
    }

    // The engine's push constant: one compute range at offset 0 of sizeof(ShVertPreprocessing)
    // (VertexPreprocessing.cpp:100-118). The descriptor-less layout carries it; the backend takes
    // the pipeline's single VkPushConstantRange from this item and creates an empty descriptor set
    // layout for the position (vulkan-resource-bindings.cpp:90-94, :1110-1140), the same shape the
    // god-rays pass uses for its push-constant layout.
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.addItem(nvrhi::BindingLayoutItem::PushConstants(0, sizeof(ShVertPreprocessing)));

        vertexPreprocessPushLayout = device->createBindingLayout(desc);
    }

    if (vertexPreprocessUniformLayout == nullptr || vertexPreprocessVertexDataLayout == nullptr ||
        vertexPreprocessPushLayout == nullptr)
    {
        vertexPreprocessCreationFailed = true;
        print("Warning: RHI: failed to create a vertex-preprocessing binding layout, the dynamic "
              "geometry keeps the uploaded normals");
        return false;
    }

    // Specialize and build both pipelines over the same blob and layouts: dynamic-only for steady-
    // state frames, and ALL (dynamic + static) for the first traced frame after a static scene
    // upload (matching VertexPreprocessing::Preprocess).
    struct ModeSpec
    {
        uint32_t mode;
        nvrhi::ShaderHandle *specializedShader;
        nvrhi::ComputePipelineHandle *pipeline;
        const char *debugName;
    };

    const ModeSpec specs[2] =
    {
        { VERT_PREPROC_MODE_ONLY_DYNAMIC, std::addressof(vertexPreprocessSpecializedShader),
          std::addressof(vertexPreprocessPipeline), "RhiAccelStructs vertex preprocessing" },
        { VERT_PREPROC_MODE_ONLY_STATIC, std::addressof(vertexPreprocessAllSpecializedShader),
          std::addressof(vertexPreprocessAllPipeline), "RhiAccelStructs vertex preprocessing (static)" },
    };

    for (const ModeSpec &spec : specs)
    {
        const nvrhi::ShaderSpecialization specialization[2] =
        {
            nvrhi::ShaderSpecialization::UInt32(VERTEX_PREPROCESS_MODE_SPEC_ID, spec.mode),
            nvrhi::ShaderSpecialization::UInt32(VERTEX_PREPROCESS_CHUNK_SPEC_ID, VERTEX_PREPROCESS_DYNAMIC_CHUNKS),
        };

        *spec.specializedShader =
            device->createShaderSpecialization(vertexPreprocessShader.Get(), specialization, 2);
        if (*spec.specializedShader == nullptr)
        {
            vertexPreprocessCreationFailed = true;
            print("Warning: RHI: failed to specialize the engine's vertex-preprocessing shader, the "
                  "dynamic geometry keeps the uploaded normals");
            return false;
        }

        // The engine's set order: set 0 uniform, set 1 buffers, then the descriptor-less push-constant
        // layout. The backend places the regular layouts into descriptor sets in list order
        // (vulkan-resource-bindings.cpp:1090-1099), so the two real sets keep their engine numbers.
        nvrhi::ComputePipelineDesc desc;
        desc.setComputeShader(*spec.specializedShader);
        desc.addBindingLayout(vertexPreprocessUniformLayout);
        desc.addBindingLayout(vertexPreprocessVertexDataLayout);
        desc.addBindingLayout(vertexPreprocessPushLayout);

        *spec.pipeline = rhi::createComputePipeline(device, desc, spec.debugName);
        if (*spec.pipeline == nullptr)
        {
            vertexPreprocessCreationFailed = true;
            print("Warning: RHI: failed to create the vertex-preprocessing compute pipeline, the dynamic "
                  "geometry keeps the uploaded normals");
            return false;
        }
    }

    return true;
}

void RhiAccelStructs::RetireStaticSet()
{
    for (StaticBlas &blas : staticBlas)
    {
        if (blas.handle != nullptr)
        {
            frameContext->Retire(std::move(blas.handle));
        }
        for (uint32_t slot = 0; slot < MAX_FRAMES_IN_FLIGHT; slot++)
        {
            if (blas.movableHandles[slot] != nullptr)
            {
                frameContext->Retire(std::move(blas.movableHandles[slot]));
            }
        }
    }

    for (LiquidWaveBlas &lw : liquidWaveBlas)
    {
        for (uint32_t r = 0; r < 3u; r++)
        {
            if (lw.handles[r] != nullptr)
            {
                frameContext->Retire(std::move(lw.handles[r]));
            }
        }
    }

    staticBlas.clear();
    staticOmms.clear();
    for (StaticChunkBlas &cb : staticChunkBlas)
    {
        if (cb.handle != nullptr)
        {
            frameContext->Retire(std::move(cb.handle));
        }
    }
    staticChunkBlas.clear();
    for (nvrhi::rt::OpacityMicromapHandle &omm : staticOmms)
    {
        if (omm != nullptr)
        {
            frameContext->Retire(std::move(omm));
        }
    }
    staticOmms.clear();
    for (ChunkedFilterLayout &layout : chunkOrderByFilter)
    {
        layout = ChunkedFilterLayout{};
    }
    if (chunkAabbBuffer != nullptr)
    {
        frameContext->Retire(std::move(chunkAabbBuffer));
    }
    chunkAabbCount = 0u;
    if (visibilityProbeChunkSet != nullptr)
    {
        frameContext->Retire(std::move(visibilityProbeChunkSet));
    }
    visibilityProbeChunkKey = nullptr;
    {
        std::lock_guard<std::mutex> lock(visibilitySnapshotMutex);
        visibilityChunkGraph.Reset();
        lastVisibilityStaticGeneration = UINT32_MAX;
    }
    gpuFeedbackSlotStaticGeneration.fill(UINT32_MAX);
    prevDirtyDynamicAabbs.clear();
    for (VertexDataCopies &copies : vertexDataCopies)
    {
        copies.uploadedChunkMatchPrevGeneration = UINT32_MAX;
    }
    liquidWaveBlas.clear();
    staticLiquidAabbs.clear();
    staticRefractAabbs.clear();
    hasStaticMovableLiquid = false;
    hasStaticMovableRefract = false;
    activeLiquidWaveRing = 0u;
    prevLiquidWaveRing = 0u;
    hasPrevLiquidWaveRing = false;
}

static bool StaticGeometryMatchesPrev(const VkAccelerationStructureGeometryKHR &srcGeom,
                                      const VkAccelerationStructureBuildRangeInfoKHR &srcRange,
                                      const nvrhi::rt::GeometryDesc &prevDesc,
                                      VkDeviceAddress vertexBufferAddress,
                                      VkDeviceAddress indexBufferAddress,
                                      VkDeviceAddress transformsBufferAddress)
{
    const VkAccelerationStructureGeometryTrianglesDataKHR &srcTri = srcGeom.geometry.triangles;
    const nvrhi::rt::GeometryTriangles &prevTri = prevDesc.geometryData.triangles;
    const bool srcIndexed = srcTri.indexType == VK_INDEX_TYPE_UINT32;
    const nvrhi::rt::GeometryFlags expectedFlag = (srcGeom.flags & VK_GEOMETRY_OPAQUE_BIT_KHR) != 0
        ? nvrhi::rt::GeometryFlags::Opaque
        : nvrhi::rt::GeometryFlags::NoDuplicateAnyHitInvocation;
    const bool expectedTransform = srcTri.transformData.deviceAddress >= transformsBufferAddress;

    return prevDesc.geometryType == nvrhi::rt::GeometryType::Triangles &&
           prevDesc.flags == expectedFlag &&
           prevTri.vertexOffset == (srcTri.vertexData.deviceAddress - vertexBufferAddress) &&
           prevTri.vertexStride == srcTri.vertexStride &&
           prevTri.vertexCount == srcTri.maxVertex &&
           (prevTri.indexFormat != nvrhi::Format::UNKNOWN) == srcIndexed &&
           (!srcIndexed || (prevTri.indexOffset == (srcTri.indexData.deviceAddress - indexBufferAddress) &&
                            prevTri.indexCount == srcRange.primitiveCount * 3)) &&
           prevDesc.useTransform == expectedTransform;
}

RhiAccelStructs::StaticBlas *RhiAccelStructs::FindMutableStaticBlas(uint32_t filter)
{
    for (StaticBlas &blas : staticBlas)
    {
        if (blas.filter == filter)
        {
            return &blas;
        }
    }
    return nullptr;
}

bool RhiAccelStructs::CanRefitStaticMovableInPlace(uint32_t frameIndex,
                                                   const VertexCollector &collector,
                                                   const StaticCollectorMemory &mem) const
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return false;
    }

    for (const std::unique_ptr<BLASComponent> &component : asManager->GetStaticBlasComponents())
    {
        if (component == nullptr)
        {
            continue;
        }

        const VertexCollectorFilterTypeFlags filter = component->GetFilter();
        if ((filter & VertexCollectorFilterTypeFlagBits::CF_DYNAMIC) ||
            !(filter & VertexCollectorFilterTypeFlagBits::CF_STATIC_MOVABLE))
        {
            continue;
        }

        const std::vector<VkAccelerationStructureGeometryKHR> &geoms = collector.GetASGeometries(filter);
        const std::vector<VkAccelerationStructureBuildRangeInfoKHR> &ranges =
            collector.GetASBuildRangeInfos(filter);
        assert(geoms.size() == ranges.size());
        if (geoms.empty() || geoms.size() != ranges.size())
        {
            continue;
        }

        const StaticBlas *existing = FindStaticBlas(filter);
        if (existing == nullptr || existing->movableHandles[frameIndex] == nullptr ||
            !existing->movableBuilt[frameIndex] ||
            existing->movableGeometries[frameIndex].size() != geoms.size() ||
            existing->lastBuildId.empty())
        {
            return false;
        }

        for (size_t i = 0; i < geoms.size(); i++)
        {
            if (!StaticGeometryMatchesPrev(geoms[i], ranges[i], existing->movableGeometries[frameIndex][i],
                                           mem.vertexBufferAddress, mem.indexBufferAddress,
                                           mem.transformsBufferAddress))
            {
                return false;
            }
        }
    }
    return true;
}

uint32_t RhiAccelStructs::RefitStaticMovableInPlace(nvrhi::ICommandList *pCommandList,
                                                    uint32_t frameIndex,
                                                    const VertexCollector &collector,
                                                    const StaticCollectorMemory &mem)
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return 0u;
    }

    uint32_t refitCount = 0u;
    for (const std::unique_ptr<BLASComponent> &component : asManager->GetStaticBlasComponents())
    {
        if (component == nullptr)
        {
            continue;
        }

        const VertexCollectorFilterTypeFlags filter = component->GetFilter();
        if ((filter & VertexCollectorFilterTypeFlagBits::CF_DYNAMIC) ||
            !(filter & VertexCollectorFilterTypeFlagBits::CF_STATIC_MOVABLE))
        {
            continue;
        }

        const std::vector<VkAccelerationStructureGeometryKHR> &geoms = collector.GetASGeometries(filter);
        StaticBlas *existing = FindMutableStaticBlas(filter);
        if (geoms.empty() || existing == nullptr || existing->movableHandles[frameIndex] == nullptr)
        {
            continue;
        }

        for (size_t i = 0; i < geoms.size(); i++)
        {
            const VkAccelerationStructureGeometryTrianglesDataKHR &srcTri = geoms[i].geometry.triangles;
            if (srcTri.transformData.deviceAddress >= mem.transformsBufferAddress)
            {
                const uint32_t transformIndex = uint32_t(
                    (srcTri.transformData.deviceAddress - mem.transformsBufferAddress) /
                    sizeof(VkTransformMatrixKHR));
                nvrhi::rt::AffineTransform transform;
                memcpy(transform, &mem.transforms[transformIndex], sizeof(transform));
                existing->movableGeometries[frameIndex][i].setTransform(transform);
            }
        }

        pCommandList->buildBottomLevelAccelStruct(
            existing->movableHandles[frameIndex].Get(),
            existing->movableGeometries[frameIndex].data(),
            existing->movableGeometries[frameIndex].size(),
            STATIC_MOVABLE_BLAS_BUILD_FLAGS | nvrhi::rt::AccelStructBuildFlags::PerformUpdate);
        refitCount++;
    }
    return refitCount;
}

bool RhiAccelStructs::TryAppendLiquidWaveBlasGeometry(const VertexCollector &collector,
                                                      uint32_t filter,
                                                      uint32_t geomIndex,
                                                      bool allowLiquidWave,
                                                      const nvrhi::rt::GeometryDesc &gdesc,
                                                      LiquidWaveBlas &liqBlas) const
{
    LiquidWaveGeomSlotMeta slotMeta = {};
    if (!allowLiquidWave || !collector.TryGetLiquidWaveGeomSlot(filter, geomIndex, slotMeta))
    {
        return false;
    }

    liqBlas.originalGeomIndices.push_back(geomIndex);
    liqBlas.slotMetas.push_back(slotMeta);
    for (uint32_t r = 0u; r < 3u; r++)
    {
        nvrhi::rt::GeometryDesc rdesc = gdesc;
        rdesc.geometryData.triangles.vertexOffset =
            uint64_t(slotMeta.baseSlot0Vertex + r * slotMeta.ringStrideVertices) * sizeof(ShVertex) +
            offsetof(ShVertex, posX);
        liqBlas.ringGeometries[r].push_back(rdesc);
    }
    return true;
}

void RhiAccelStructs::FinalizeStaticBlasCandidate(bool allowLiquidWave,
                                                  StaticBlas &blas,
                                                  LiquidWaveBlas &liqBlas,
                                                  std::vector<StaticBlas> &candidates,
                                                  std::vector<LiquidWaveBlas> &liquidCandidates) const
{
    if (liqBlas.originalGeomIndices.empty() || !allowLiquidWave)
    {
        blas.nonLiquidOrigGeomIndices.clear();
    }

    if (!blas.geometries.empty())
    {
        candidates.push_back(std::move(blas));
    }
    if (!liqBlas.originalGeomIndices.empty())
    {
        liquidCandidates.push_back(std::move(liqBlas));
    }
}

void RhiAccelStructs::GatherStaticBlasCandidates(const VertexCollector &collector,
                                                 const StaticCollectorMemory &mem,
                                                 bool rebuildMovable,
                                                 std::vector<StaticBlas> &candidates,
                                                 std::vector<LiquidWaveBlas> &liquidCandidates,
                                                 StaticBlasCounts &counts) const
{
    for (const std::unique_ptr<BLASComponent> &component : asManager->GetStaticBlasComponents())
    {
        if (component == nullptr)
        {
            continue;
        }

        const VertexCollectorFilterTypeFlags filter = component->GetFilter();

        if (filter & VertexCollectorFilterTypeFlagBits::CF_DYNAMIC)
        {
            continue;
        }

        const bool isMovable = (filter & VertexCollectorFilterTypeFlagBits::CF_STATIC_MOVABLE) != 0;
        if (rebuildMovable && !isMovable)
        {
            continue;
        }

        const std::vector<VkAccelerationStructureGeometryKHR> &geoms = collector.GetASGeometries(filter);
        const std::vector<VkAccelerationStructureBuildRangeInfoKHR> &ranges =
            collector.GetASBuildRangeInfos(filter);

        assert(geoms.size() == ranges.size());
        if (geoms.empty() || geoms.size() != ranges.size())
        {
            continue;
        }

        StaticBlas blas;
        blas.filter = filter;
        blas.debugName = MakeBlasDebugName(filter);
        blas.geometries.reserve(geoms.size());
        blas.lastBuildId.reserve(geoms.size() * 12);

        LiquidWaveBlas liqBlas;
        liqBlas.filter = filter;
        liqBlas.debugName = blas.debugName;
        const bool allowLiquidWave = !isMovable && !rebuildMovable;

        for (size_t i = 0; i < geoms.size(); i++)
        {
            nvrhi::rt::GeometryDesc gdesc = MakeGeometryDesc(
                geoms[i], ranges[i], mem.vertexBufferAddress,
                mem.indexBufferAddress, mem.transformsBufferAddress,
                mem.transforms, staticVertexDataBuffer.Get(),
                staticIndexDataBuffer.Get());

            counts.geometryCount++;
            counts.vertexCount += geoms[i].geometry.triangles.maxVertex;
            counts.primitiveCount += ranges[i].primitiveCount;

            if (!TryAppendLiquidWaveBlasGeometry(collector, filter, uint32_t(i),
                                                  allowLiquidWave, gdesc, liqBlas))
            {
                blas.geometries.push_back(gdesc);
                blas.nonLiquidOrigGeomIndices.push_back(uint32_t(i));
                AppendGeometryIdentity(blas.lastBuildId, geoms[i], ranges[i],
                                       mem.vertexBufferAddress, mem.indexBufferAddress,
                                       staticVertexDataBuffer.Get(), staticIndexDataBuffer.Get());
            }
        }

        FinalizeStaticBlasCandidate(allowLiquidWave, blas, liqBlas, candidates, liquidCandidates);
    }
}

bool RhiAccelStructs::BuildInitialLiquidWaveBlas(nvrhi::ICommandList *pCommandList, LiquidWaveBlas &candidate)
{
    for (uint32_t r = 0u; r < 3u; r++)
    {
        nvrhi::rt::AccelStructDesc desc;
        desc.bottomLevelGeometries = candidate.ringGeometries[r];
        desc.setBuildFlags(STATIC_MOVABLE_BLAS_BUILD_FLAGS);
        desc.setDebugName(candidate.debugName + " liquid ring " + std::to_string(r));

        nvrhi::rt::AccelStructHandle handle = device->createAccelStruct(desc);
        if (handle == nullptr)
        {
            print(("Warning: RHI: failed to create liquid BLAS \"" + candidate.debugName + "\"").c_str());
            staticCreationFailed.store(true, std::memory_order_release);
            return false;
        }

        pCommandList->buildBottomLevelAccelStruct(handle.Get(), candidate.ringGeometries[r].data(),
                                                  candidate.ringGeometries[r].size(),
                                                  STATIC_MOVABLE_BLAS_BUILD_FLAGS);
        candidate.handles[r] = std::move(handle);
        candidate.ringBuilt[r] = true;
        candidate.refitsSinceFullBuild[r] = 0u;
    }

    liquidWaveBlas.push_back(std::move(candidate));
    return true;
}

uint32_t RhiAccelStructs::AdvanceLiquidWaveRing()
{
    prevLiquidWaveRing = activeLiquidWaveRing;
    activeLiquidWaveRing = (activeLiquidWaveRing + 1u) % 3u;
    hasPrevLiquidWaveRing = true;
    return activeLiquidWaveRing;
}

void RhiAccelStructs::RefitLiquidBlases(nvrhi::ICommandList *pCommandList, uint32_t activeRing)
{
    if (pCommandList == nullptr || staticCreationFailed.load(std::memory_order_acquire) ||
        activeRing >= 3u || liquidWaveBlas.empty())
    {
        return;
    }

    for (LiquidWaveBlas &lw : liquidWaveBlas)
    {
        if (lw.handles[activeRing] == nullptr || lw.ringGeometries[activeRing].empty())
        {
            continue;
        }

        const bool needFullBuild = !lw.ringBuilt[activeRing] || lw.refitsSinceFullBuild[activeRing] >= 60u;
        const nvrhi::rt::AccelStructBuildFlags flags = needFullBuild
            ? STATIC_MOVABLE_BLAS_BUILD_FLAGS
            : (STATIC_MOVABLE_BLAS_BUILD_FLAGS | nvrhi::rt::AccelStructBuildFlags::PerformUpdate);
        pCommandList->buildBottomLevelAccelStruct(lw.handles[activeRing].Get(),
                                                  lw.ringGeometries[activeRing].data(),
                                                  lw.ringGeometries[activeRing].size(), flags);
        if (needFullBuild)
        {
            lw.ringBuilt[activeRing] = true;
            lw.refitsSinceFullBuild[activeRing] = 0u;
        }
        else
        {
            lw.refitsSinceFullBuild[activeRing]++;
        }
    }
}

static void FillInstancedGeometryDesc(nvrhi::IBuffer *vertexBuf,
                                      nvrhi::IBuffer *indexBuf,
                                      const ASManager::PendingInstancedMeshUpload &u,
                                      nvrhi::rt::GeometryDesc &outGeom)
{
    outGeom.geometryType = nvrhi::rt::GeometryType::Triangles;
    outGeom.flags = u.opaque ? nvrhi::rt::GeometryFlags::Opaque
                             : nvrhi::rt::GeometryFlags::NoDuplicateAnyHitInvocation;
    outGeom.useTransform = false;

    nvrhi::rt::GeometryTriangles &tri = outGeom.geometryData.triangles;
    tri.vertexBuffer = vertexBuf;
    tri.vertexOffset = uint64_t(u.baseVertex) * sizeof(ShVertex) + offsetof(ShVertex, posX);
    tri.vertexFormat = nvrhi::Format::RGB32_FLOAT;
    tri.vertexStride = sizeof(ShVertex);
    tri.vertexCount = uint32_t(u.vertices.size());

    const bool useIndices = (u.baseIndex != UINT32_MAX && !u.indices.empty());
    if (useIndices)
    {
        tri.indexBuffer = indexBuf;
        tri.indexOffset = uint64_t(u.baseIndex) * sizeof(uint32_t);
        tri.indexFormat = nvrhi::Format::R32_UINT;
        tri.indexCount = uint32_t(u.indices.size());
    }
    else
    {
        tri.indexBuffer = nullptr;
        tri.indexFormat = nvrhi::Format::UNKNOWN;
        tri.indexCount = 0;
    }
}

void RhiAccelStructs::SyncAndBuildInstancedBlas(nvrhi::ICommandList *pCommandList)
{
    const uint32_t curInstGen = asManager->GetInstancedGeneration();
    if (curInstGen != instancedGeneration)
    {
        for (auto &[key, entry] : instancedBlas)
        {
            if (entry.handle != nullptr)
            {
                frameContext->Retire(std::move(entry.handle));
            }
        }
        instancedBlas.clear();
        instancedGeneration = curInstGen;
    }

    std::vector<ASManager::PendingInstancedMeshUpload> pendingInstanced;
    asManager->ConsumePendingInstancedMeshUploads(pendingInstanced);
    for (const ASManager::PendingInstancedMeshUpload &u : pendingInstanced)
    {
        if (u.generation != curInstGen || u.vertices.empty() ||
            staticVertexDataBuffer == nullptr || staticIndexDataBuffer == nullptr)
        {
            continue;
        }

        pCommandList->writeBuffer(staticVertexDataBuffer.Get(), u.vertices.data(),
                                  u.vertices.size() * sizeof(ShVertex),
                                  uint64_t(u.baseVertex) * sizeof(ShVertex));
        if (u.baseIndex != UINT32_MAX && !u.indices.empty())
        {
            pCommandList->writeBuffer(staticIndexDataBuffer.Get(), u.indices.data(),
                                      u.indices.size() * sizeof(uint32_t),
                                      uint64_t(u.baseIndex) * sizeof(uint32_t));
        }

        nvrhi::rt::GeometryDesc geom;
        FillInstancedGeometryDesc(staticVertexDataBuffer.Get(), staticIndexDataBuffer.Get(), u, geom);

        nvrhi::rt::AccelStructDesc desc;
        desc.bottomLevelGeometries = { geom };
        desc.setBuildFlags(STATIC_BLAS_BUILD_FLAGS);
        desc.setDebugName("RHI Instanced BLAS");

        nvrhi::rt::AccelStructHandle handle = device->createAccelStruct(desc);
        if (handle == nullptr)
        {
            print("Warning: RHI: failed to create instanced BLAS");
            continue;
        }

        pCommandList->buildBottomLevelAccelStruct(handle.Get(), &geom, 1, STATIC_BLAS_BUILD_FLAGS);

        auto existingIt = instancedBlas.find(u.meshKey);
        if (existingIt != instancedBlas.end() && existingIt->second.handle != nullptr)
        {
            frameContext->Retire(std::move(existingIt->second.handle));
        }
        CachedInstancedBlas cached;
        cached.handle = std::move(handle);
        cached.boundsValid = ComputeLocalBoundsFromVertices(u.vertices, cached.localMin, cached.localMax);
        instancedBlas[u.meshKey] = std::move(cached);
    }
}

bool RhiAccelStructs::BuildOrUpdateMovableCandidate(nvrhi::ICommandList *pCommandList,
                                                    uint32_t frameIndex,
                                                    uint32_t movableRevision,
                                                    bool rebuildMovable,
                                                    nvrhi::rt::AccelStructBuildFlags buildFlags,
                                                    StaticBlas &candidate,
                                                    StaticBlas *existing)
{
    if (rebuildMovable && staticMovableRefit && existing != nullptr &&
        existing->movableHandles[frameIndex] != nullptr &&
        existing->movableBuilt[frameIndex] &&
        !existing->lastBuildId.empty() &&
        existing->lastBuildId == candidate.lastBuildId)
    {
        pCommandList->buildBottomLevelAccelStruct(
            existing->movableHandles[frameIndex].Get(),
            candidate.geometries.data(),
            candidate.geometries.size(),
            buildFlags | nvrhi::rt::AccelStructBuildFlags::PerformUpdate);

        existing->movableGeometries[frameIndex] = std::move(candidate.geometries);
        existing->lastBuildId = std::move(candidate.lastBuildId);
        existing->movableBuiltRevision[frameIndex] = movableRevision;
        frameStaticMovableRefits++;
        return true;
    }

    nvrhi::rt::AccelStructDesc desc;
    desc.bottomLevelGeometries = candidate.geometries;
    desc.setBuildFlags(buildFlags);
    desc.setDebugName(candidate.debugName + " slot " + std::to_string(frameIndex));

    nvrhi::rt::AccelStructHandle handle = device->createAccelStruct(desc);
    if (handle == nullptr)
    {
        print(("Warning: RHI: failed to create the BLAS \"" + candidate.debugName +
               "\", the static acceleration structures are skipped").c_str());
        staticCreationFailed.store(true, std::memory_order_release);
        return false;
    }

    pCommandList->buildBottomLevelAccelStruct(handle.Get(), candidate.geometries.data(),
                                              candidate.geometries.size(), buildFlags);
    frameStaticMovableRebuilds++;

    if (existing != nullptr)
    {
        if (existing->movableHandles[frameIndex] != nullptr)
        {
            frameContext->Retire(std::move(existing->movableHandles[frameIndex]));
        }
        existing->movableHandles[frameIndex] = std::move(handle);
        existing->movableGeometries[frameIndex] = std::move(candidate.geometries);
        existing->movableBuilt[frameIndex] = true;
        existing->movableBuiltRevision[frameIndex] = movableRevision;
        existing->lastBuildId = std::move(candidate.lastBuildId);
    }
    else
    {
        candidate.movableHandles[frameIndex] = std::move(handle);
        candidate.movableGeometries[frameIndex] = std::move(candidate.geometries);
        candidate.movableBuilt[frameIndex] = true;
        candidate.movableBuiltRevision[frameIndex] = movableRevision;
        staticBlas.push_back(std::move(candidate));
    }
    return true;
}

bool RhiAccelStructs::BuildOrUpdateStaticWorldCandidate(nvrhi::ICommandList *pCommandList,
                                                        nvrhi::rt::AccelStructBuildFlags buildFlags,
                                                        StaticBlas &candidate,
                                                        StaticBlas *existing)
{
    nvrhi::rt::AccelStructDesc desc;
    desc.bottomLevelGeometries = candidate.geometries;
    desc.setBuildFlags(buildFlags);
    desc.setDebugName(candidate.debugName);

    nvrhi::rt::AccelStructHandle handle = device->createAccelStruct(desc);
    if (handle == nullptr)
    {
        print(("Warning: RHI: failed to create the BLAS \"" + candidate.debugName +
               "\", the static acceleration structures are skipped").c_str());
        staticCreationFailed.store(true, std::memory_order_release);
        return false;
    }

    pCommandList->buildBottomLevelAccelStruct(handle.Get(), candidate.geometries.data(),
                                              candidate.geometries.size(), buildFlags);
    frameStaticWorldRebuilds++;

    candidate.handle = std::move(handle);

    if (existing == nullptr)
    {
        staticBlas.push_back(std::move(candidate));
    }
    else
    {
        frameContext->Retire(std::move(existing->handle));
        existing->handle = std::move(candidate.handle);
        existing->geometries = std::move(candidate.geometries);
        existing->lastBuildId = std::move(candidate.lastBuildId);
    }
    return true;
}

bool RhiAccelStructs::BuildStaticCandidates(nvrhi::ICommandList *pCommandList,
                                            uint32_t frameIndex,
                                            uint32_t movableRevision,
                                            bool rebuildMovable,
                                            std::vector<StaticBlas> &candidates)
{
    for (StaticBlas &candidate : candidates)
    {
        const bool isMovableFilter =
            (candidate.filter & VertexCollectorFilterTypeFlagBits::CF_STATIC_MOVABLE) != 0;
        const nvrhi::rt::AccelStructBuildFlags buildFlags =
            (rebuildMovable || isMovableFilter) ? STATIC_MOVABLE_BLAS_BUILD_FLAGS : STATIC_BLAS_BUILD_FLAGS;
        StaticBlas *existing = rebuildMovable ? FindMutableStaticBlas(candidate.filter) : nullptr;

        const bool ok = isMovableFilter
            ? BuildOrUpdateMovableCandidate(pCommandList, frameIndex, movableRevision, rebuildMovable,
                                            buildFlags, candidate, existing)
            : BuildOrUpdateStaticWorldCandidate(pCommandList, buildFlags, candidate, existing);
        if (!ok)
        {
            return false;
        }
    }
    return true;
}

bool RhiAccelStructs::BuildStaticLiquidWaveBlasList(nvrhi::ICommandList *pCommandList,
                                                    bool rebuildMovable,
                                                    std::vector<LiquidWaveBlas> &liquidCandidates)
{
    if (rebuildMovable)
    {
        return true;
    }
    for (LiquidWaveBlas &lc : liquidCandidates)
    {
        if (!BuildInitialLiquidWaveBlas(pCommandList, lc))
        {
            return false;
        }
    }
    return true;
}

namespace
{
constexpr uint32_t kReflRefrGeomFlagMask =
    GEOM_INST_FLAG_REFLECT | GEOM_INST_FLAG_REFRACT | GEOM_INST_FLAG_PORTAL |
    GEOM_INST_FLAG_MEDIA_TYPE_WATER | GEOM_INST_FLAG_MEDIA_TYPE_GLASS |
    GEOM_INST_FLAG_MEDIA_TYPE_ACID;

constexpr uint32_t kWaterOrAcidGeomFlagMask =
    GEOM_INST_FLAG_MEDIA_TYPE_WATER | GEOM_INST_FLAG_MEDIA_TYPE_ACID;

template <typename FlagsT>
void AccumulateFilterFlags(uint32_t filter, FlagsT &out)
{
    const uint32_t glassBits = uint32_t(VertexCollectorFilterTypeFlagBits::PT_GLASS);
    const uint32_t refractBits = uint32_t(VertexCollectorFilterTypeFlagBits::PT_REFRACT);
    if ((filter & glassBits) == glassBits)
    {
        out.hasGlass = true;
        out.hasReflRefr = true;
    }
    else if ((filter & refractBits) != 0u)
    {
        out.hasReflRefr = true;
    }
    if ((filter & uint32_t(VertexCollectorFilterTypeFlagBits::PV_WORLD_1)) != 0u)
    {
        out.hasWorld1 = true;
    }
}

template <typename FlagsT>
void AccumulateGeomFlags(uint32_t geomFlags, FlagsT &out)
{
    if ((geomFlags & kReflRefrGeomFlagMask) != 0u)
    {
        out.hasReflRefr = true;
    }
    if ((geomFlags & GEOM_INST_FLAG_MEDIA_TYPE_GLASS) != 0u)
    {
        out.hasGlass = true;
    }
    if ((geomFlags & kWaterOrAcidGeomFlagMask) != 0u)
    {
        out.hasWaterOrAcid = true;
    }
    if ((geomFlags & GEOM_INST_FLAG_PORTAL) != 0u)
    {
        out.hasPortal = true;
    }
}

template <typename FlagsT>
void MergeSceneFlags(FlagsT &dst, const FlagsT &src)
{
    dst.hasReflRefr |= src.hasReflRefr;
    dst.hasGlass |= src.hasGlass;
    dst.hasWaterOrAcid |= src.hasWaterOrAcid;
    dst.hasPortal |= src.hasPortal;
    dst.hasWorld1 |= src.hasWorld1;
}

struct StagingRecordView
{
    const ShGeometryInstance *records = nullptr;
    uint32_t capacity = 0u;
};

StagingRecordView MakeStagingRecordView(GeomInfoManager *geomInfoMgr, uint32_t frameIndex)
{
    if (geomInfoMgr == nullptr)
    {
        return {};
    }
    return {
        geomInfoMgr->GetStagingData(frameIndex),
        static_cast<uint32_t>(geomInfoMgr->GetBufferSize() / sizeof(ShGeometryInstance)),
    };
}

bool MatchesStaticFeatureRefresh(VertexCollectorFilterTypeFlags filter,
                                 bool refreshNonMovable,
                                 bool refreshMovable,
                                 bool &isMovable)
{
    if ((filter & VertexCollectorFilterTypeFlagBits::CF_DYNAMIC) != 0)
    {
        return false;
    }
    isMovable = (filter & VertexCollectorFilterTypeFlagBits::CF_STATIC_MOVABLE) != 0;
    return isMovable ? refreshMovable : refreshNonMovable;
}

template <typename FlagsT>
void AccumulateBucketGeomFlags(VertexCollectorFilterTypeFlags filter,
                               uint32_t geomCount,
                               const StagingRecordView &staging,
                               FlagsT &dst)
{
    if (staging.records == nullptr)
    {
        return;
    }
    const uint32_t offset = VertexCollectorFilterTypeFlags_GetOffsetInGlobalArray(filter);
    const uint32_t bucketMax = VertexCollectorFilterTypeFlags_GetAmountInGlobalArray(filter);
    const uint32_t scanCount = std::min(geomCount, bucketMax);
    if (offset <= staging.capacity && scanCount <= staging.capacity - offset)
    {
        for (uint32_t g = 0u; g < scanCount; g++)
        {
            AccumulateGeomFlags(staging.records[offset + g].flags, dst);
        }
    }
}

template <typename FlagsT>
void AccumulateStaticComponentFeatures(const VertexCollector &collector,
                                       VertexCollectorFilterTypeFlags filter,
                                       bool isMovable,
                                       const StagingRecordView &staging,
                                       FlagsT &nonMovableDst,
                                       FlagsT &movableDst)
{
    const uint32_t geomCount = static_cast<uint32_t>(collector.GetASGeometries(filter).size());
    if (geomCount == 0u)
    {
        return;
    }
    FlagsT &dst = isMovable ? movableDst : nonMovableDst;
    AccumulateFilterFlags(filter, dst);
    AccumulateBucketGeomFlags(filter, geomCount, staging, dst);
}
} // namespace

void RhiAccelStructs::RefreshStaticSceneFeatures(uint32_t frameIndex,
                                                 bool refreshNonMovable,
                                                 bool refreshMovable)
{
    if (asManager == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }
    const std::shared_ptr<VertexCollector> &collector = asManager->GetStaticCollector();
    const std::shared_ptr<GeomInfoManager> &geomInfoMgr = asManager->GetGeomInfoManager();
    if (collector == nullptr)
    {
        return;
    }

    const StagingRecordView staging = MakeStagingRecordView(geomInfoMgr.get(), frameIndex);

    if (refreshNonMovable)
    {
        staticNonMovableFeatures = {};
    }
    if (refreshMovable)
    {
        staticMovableFeatures = {};
    }

    for (const std::unique_ptr<BLASComponent> &component : asManager->GetStaticBlasComponents())
    {
        bool isMovable = false;
        if (component == nullptr)
        {
            continue;
        }
        const VertexCollectorFilterTypeFlags filter = component->GetFilter();
        if (!MatchesStaticFeatureRefresh(filter, refreshNonMovable, refreshMovable, isMovable))
        {
            continue;
        }
        AccumulateStaticComponentFeatures(*collector, filter, isMovable, staging,
                                          staticNonMovableFeatures, staticMovableFeatures);
    }

    if (refreshNonMovable && geomInfoMgr != nullptr)
    {
        cachedStaticFeaturesGeneration = staticGeneration;
        cachedStaticFeaturesRevision = geomInfoMgr->GetStaticContentRevision();
    }
}

void RhiAccelStructs::UpdateCombinedSceneFeatures(uint32_t frameIndex)
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }
    SceneFeatureFlags combined = {};
    MergeSceneFlags(combined, staticNonMovableFeatures);
    MergeSceneFlags(combined, staticMovableFeatures);
    MergeSceneFlags(combined, dynamicFeatures[frameIndex]);
    MergeSceneFlags(combined, instancedFeatures[frameIndex]);
    sceneFeatures[frameIndex] = combined;
}

bool RhiAccelStructs::HasReflRefrGeometry(uint32_t frameIndex) const
{
    return frameIndex < MAX_FRAMES_IN_FLIGHT && sceneFeatures[frameIndex].hasReflRefr;
}

bool RhiAccelStructs::HasGlassGeometry(uint32_t frameIndex) const
{
    return frameIndex < MAX_FRAMES_IN_FLIGHT && sceneFeatures[frameIndex].hasGlass;
}

bool RhiAccelStructs::HasWaterOrAcidGeometry(uint32_t frameIndex) const
{
    return frameIndex < MAX_FRAMES_IN_FLIGHT && sceneFeatures[frameIndex].hasWaterOrAcid;
}

bool RhiAccelStructs::HasPortalGeometry(uint32_t frameIndex) const
{
    return frameIndex < MAX_FRAMES_IN_FLIGHT && sceneFeatures[frameIndex].hasPortal;
}

bool RhiAccelStructs::HasWorld1Geometry(uint32_t frameIndex) const
{
    return frameIndex < MAX_FRAMES_IN_FLIGHT && sceneFeatures[frameIndex].hasWorld1;
}

bool RhiAccelStructs::IsSecondaryFarChunkSplitActive(uint32_t frameIndex) const
{
    return frameIndex < MAX_FRAMES_IN_FLIGHT && secondaryFarChunkSplitActive[frameIndex];
}

bool RhiAccelStructs::ShouldDropForceNoOpaqueForOmm(uint32_t filterFlags, bool hasAttachedOmm) noexcept
{
    return hasAttachedOmm && IsGeometryEligibleForOmm(filterFlags, 0u, false);
}

void RhiAccelStructs::ResetStaticBuildStateForGeneration(uint32_t generation)
{
    {
        std::lock_guard<std::mutex> lock(visibilitySnapshotMutex);
        staticGeneration = generation;
    }
    RetireStaticSet();
    staticBuilt = false;
    staticGeometryCount = 0;
    staticVertexCount = 0;
    staticPrimitiveCount = 0;
    staticNonMovableFeatures = {};
    staticMovableFeatures = {};
    cachedStaticFeaturesGeneration = UINT32_MAX;
    cachedStaticFeaturesRevision = UINT64_MAX;
    for (uint32_t slot = 0; slot < MAX_FRAMES_IN_FLIGHT; slot++)
    {
        for (DynamicBlas &dyn : dynamicBlas[slot])
        {
            dyn.peakPrims.clear();
            dyn.peakVerts.clear();
        }
    }
}

bool RhiAccelStructs::AnyStaticMovableNeedsUpdate(uint32_t frameIndex, uint32_t movableRevision) const
{
    for (const StaticBlas &blas : staticBlas)
    {
        if ((blas.filter & VertexCollectorFilterTypeFlagBits::CF_STATIC_MOVABLE) != 0 &&
            (!blas.movableBuilt[frameIndex] || blas.movableBuiltRevision[frameIndex] != movableRevision))
        {
            return true;
        }
    }
    return false;
}

void RhiAccelStructs::MarkStaticMovableRefitRevision(uint32_t frameIndex, uint32_t movableRevision)
{
    for (StaticBlas &blas : staticBlas)
    {
        if ((blas.filter & VertexCollectorFilterTypeFlagBits::CF_STATIC_MOVABLE) != 0)
        {
            blas.movableBuiltRevision[frameIndex] = movableRevision;
        }
    }
}

void RhiAccelStructs::BuildStatic(nvrhi::ICommandList *pCommandList, uint32_t frameIndex)
{
    frameStaticWorldRebuilds = 0;
    frameStaticMovableRebuilds = 0;
    frameStaticMovableRefits = 0;

    if (device == nullptr || pCommandList == nullptr || asManager == nullptr ||
        staticCreationFailed.load(std::memory_order_acquire) || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    SyncAndBuildInstancedBlas(pCommandList);

    const uint32_t generation = asManager->GetStaticGeneration();
    const uint64_t zoneTopoGen = (pZoneGraph != nullptr) ? pZoneGraph->GetTopologyGeneration() : 0u;
    if (generation != staticGeneration || (staticBuilt && zoneTopoGen != builtZoneTopologyGeneration))
    {
        ResetStaticBuildStateForGeneration(generation);
        builtZoneTopologyGeneration = zoneTopoGen;
    }

    const uint32_t movableRevision = asManager->GetStaticMovableRevision();
    if (staticBuilt && !AnyStaticMovableNeedsUpdate(frameIndex, movableRevision))
    {
        return;
    }

    const std::shared_ptr<VertexCollector> &collector = asManager->GetStaticCollector();
    if (collector == nullptr)
    {
        return;
    }

    const VkDeviceAddress vertexBufferAddress = collector->GetVertexBufferAddress();
    const VkDeviceAddress indexBufferAddress = collector->GetIndexBufferAddress();
    const VkDeviceAddress transformsBufferAddress = collector->GetTransformsBufferAddress();
    const VkTransformMatrixKHR *transforms = collector->GetTransformsStaging();

    if (vertexBufferAddress == 0 || indexBufferAddress == 0 || transformsBufferAddress == 0 ||
        transforms == nullptr)
    {
        print("Warning: RHI: the engine's static geometry buffers have no device address, no static "
              "BLAS is built");
        staticCreationFailed.store(true, std::memory_order_release);
        return;
    }

    const StaticCollectorMemory staticMem = {
        vertexBufferAddress, indexBufferAddress, transformsBufferAddress, transforms
    };
    const bool rebuildMovable = staticBuilt;
    if (rebuildMovable && staticMovableRefit && CanRefitStaticMovableInPlace(frameIndex, *collector, staticMem))
    {
        const uint32_t refitCount = RefitStaticMovableInPlace(pCommandList, frameIndex, *collector, staticMem);
        MarkStaticMovableRefitRevision(frameIndex, movableRevision);
        staticMovableRevision = movableRevision;
        frameStaticMovableRefits += refitCount;
        RefreshStaticSceneFeatures(frameIndex, false, true);
        return;
    }

    std::vector<StaticBlas> candidates;
    std::vector<LiquidWaveBlas> liquidCandidates;
    StaticBlasCounts counts;
    GatherStaticBlasCandidates(*collector, staticMem, rebuildMovable, candidates, liquidCandidates, counts);
    const uint32_t geometryCount = counts.geometryCount;
    const uint64_t vertexCount = counts.vertexCount;
    const uint64_t primitiveCount = counts.primitiveCount;

    if (!rebuildMovable && !BuildStaticChunkVisibility(pCommandList, *collector, candidates))
    {
        return;
    }

    if (candidates.empty() && liquidCandidates.empty() && staticChunkBlas.empty())
    {
        staticMovableRevision = movableRevision;
        return;
    }

    if (!BuildStaticCandidates(pCommandList, frameIndex, movableRevision, rebuildMovable, candidates) ||
        !BuildStaticLiquidWaveBlasList(pCommandList, rebuildMovable, liquidCandidates))
    {
        return;
    }

    staticMovableRevision = movableRevision;
    RefreshStaticSceneFeatures(frameIndex, !rebuildMovable, true);

    if (!rebuildMovable)
    {
        CollectStaticRefractAabbs(*collector, staticMem);
        staticGeometryCount = geometryCount;
        staticVertexCount = vertexCount;
        staticPrimitiveCount = primitiveCount;
        staticBuilt = true;
    }
}

bool RhiAccelStructs::IsStaticBuiltAndGenerationCurrent() const
{
    return staticBuilt && asManager != nullptr && asManager->GetStaticGeneration() == staticGeneration;
}

const RhiAccelStructs::StaticBlas *RhiAccelStructs::FindStaticBlas(uint32_t filter) const
{
    for (const StaticBlas &blas : staticBlas)
    {
        if (blas.filter == filter)
        {
            return &blas;
        }
    }

    return nullptr;
}

const RhiAccelStructs::LiquidWaveBlas *RhiAccelStructs::FindLiquidWaveBlas(uint32_t filter) const
{
    for (const LiquidWaveBlas &lw : liquidWaveBlas)
    {
        if (lw.filter == filter)
        {
            return &lw;
        }
    }

    return nullptr;
}

nvrhi::rt::IAccelStruct *RhiAccelStructs::ResolveStaticBlasHandle(const StaticBlas *blas,
                                                                bool isMovable,
                                                                uint32_t frameIndex,
                                                                uint32_t &outGeomCount) const
{
    outGeomCount = 0u;
    if (blas == nullptr)
    {
        return nullptr;
    }
    if (isMovable)
    {
        outGeomCount = static_cast<uint32_t>(blas->movableGeometries[frameIndex].size());
        return blas->movableHandles[frameIndex].Get();
    }
    outGeomCount = static_cast<uint32_t>(blas->geometries.size());
    return blas->handle.Get();
}

void RhiAccelStructs::RecordStaticInstanceSlot(uint32_t instanceIndex, const InstanceGeomInfo &geomMeta)
{
    if (instanceIndex < MAX_TLAS_INSTANCES)
    {
        instanceGeomInfo[instanceIndex] = geomMeta;
    }
}

bool RhiAccelStructs::UploadChunkAabbBuffer(nvrhi::ICommandList *pCommandList)
{
    const uint32_t count = visibilityChunkGraph.GetChunkCount();
    const VisibilityChunkDesc *descs = visibilityChunkGraph.GetChunks();
    if (pCommandList == nullptr || count == 0u || descs == nullptr)
    {
        return false;
    }

    std::vector<ShVisibilityChunkAabb> upload(count);
    for (uint32_t c = 0u; c < count; c++)
    {
        upload[c].aabbMinPad[0] = descs[c].aabbMin[0];
        upload[c].aabbMinPad[1] = descs[c].aabbMin[1];
        upload[c].aabbMinPad[2] = descs[c].aabbMin[2];
        upload[c].aabbMinPad[3] = 0.0f;
        upload[c].aabbMaxPad[0] = descs[c].aabbMax[0];
        upload[c].aabbMaxPad[1] = descs[c].aabbMax[1];
        upload[c].aabbMaxPad[2] = descs[c].aabbMax[2];
        upload[c].aabbMaxPad[3] = 0.0f;
    }

    const uint64_t byteSize = uint64_t(count) * sizeof(ShVisibilityChunkAabb);
    nvrhi::BufferDesc desc;
    desc.byteSize = byteSize;
    desc.structStride = sizeof(ShVisibilityChunkAabb);
    desc.isAccelStructBuildInput = false;
    desc.initialState = nvrhi::ResourceStates::CopyDest;
    desc.keepInitialState = true;
    desc.debugName = "RHI visibility chunk AABBs";

    nvrhi::BufferHandle buf = device->createBuffer(desc);
    if (buf == nullptr)
    {
        print("Warning: RHI: failed to create visibility chunk AABB buffer; falling back to monolithic BLAS");
        return false;
    }

    pCommandList->writeBuffer(buf.Get(), upload.data(), size_t(byteSize), 0);
    if (chunkAabbBuffer != nullptr)
    {
        frameContext->Retire(std::move(chunkAabbBuffer));
    }
    chunkAabbBuffer = std::move(buf);
    chunkAabbCount = count;
    return true;
}

bool RhiAccelStructs::TryBuildChunkedBlasForFilter(nvrhi::ICommandList *pCommandList,
                                                   const StaticBlas &srcBlas,
                                                   const std::vector<uint32_t> &chunkIds,
                                                   uint32_t chunkCount,
                                                   const std::vector<ChunkZoneMeta> *pZoneMetas)
{
    const uint32_t filterId = VertexCollectorFilterTypeFlags_GetID(srcBlas.filter);
    const uint32_t bucketOffset = VertexCollectorFilterTypeFlags_GetOffsetInGlobalArray(srcBlas.filter);
    const size_t geomCount = srcBlas.geometries.size();
    if (filterId >= MAX_TOP_LEVEL_INSTANCE_COUNT || geomCount == 0u || chunkIds.size() != geomCount)
    {
        return false;
    }

    std::vector<std::vector<size_t>> grouped(chunkCount);
    for (size_t i = 0u; i < geomCount; i++)
    {
        const uint32_t cid = chunkIds[i] < chunkCount ? chunkIds[i] : 0u;
        grouped[cid].push_back(i);
    }

    ChunkedFilterLayout layout;
    layout.filter = srcBlas.filter;
    layout.filterId = filterId;
    layout.bucketOffset = bucketOffset;
    layout.nonLiquidCount = static_cast<uint32_t>(geomCount);
    layout.isChunked = true;
    layout.entries.reserve(geomCount);

    uint32_t runningOffset = 0u;
    for (uint32_t cid = 0u; cid < chunkCount; cid++)
    {
        const std::vector<size_t> &bucket = grouped[cid];
        if (bucket.empty())
        {
            continue;
        }
        const uint32_t globalGeomBase = bucketOffset + runningOffset;
        if (globalGeomBase > uint32_t(INSTANCE_CUSTOM_INDEX_STATIC_CHUNK_MASK))
        {
            return false;
        }

        std::vector<nvrhi::rt::GeometryDesc> chunkGeoms;
        chunkGeoms.reserve(bucket.size());
        StaticChunkBlas chunkBlas;
        chunkBlas.filter = srcBlas.filter;
        chunkBlas.chunkId = cid;
        chunkBlas.globalGeomBase = globalGeomBase;
        chunkBlas.geomCount = static_cast<uint32_t>(bucket.size());
        chunkBlas.filterId = filterId;
        chunkBlas.origGeomIndices.reserve(bucket.size());
        if (pZoneMetas != nullptr && cid < pZoneMetas->size())
        {
            chunkBlas.hasZoneAssignment = true;
            chunkBlas.zoneAlwaysActive = (*pZoneMetas)[cid].alwaysActive;
            chunkBlas.zoneIds = (*pZoneMetas)[cid].zoneIds;
        }

        for (size_t localSlot : bucket)
        {
            const uint32_t origIdx = ResolveOrigGeomIndex(srcBlas.nonLiquidOrigGeomIndices, localSlot);
            chunkGeoms.push_back(srcBlas.geometries[localSlot]);
            chunkBlas.origGeomIndices.push_back(origIdx);
            layout.entries.push_back(ChunkOrderEntry{ origIdx, cid });
        }

        nvrhi::rt::AccelStructDesc desc;
        desc.bottomLevelGeometries = chunkGeoms;
        desc.setBuildFlags(STATIC_BLAS_BUILD_FLAGS);
        desc.setDebugName(srcBlas.debugName + " chunk " + std::to_string(cid));
        nvrhi::rt::AccelStructHandle handle = device->createAccelStruct(desc);
        if (handle == nullptr)
        {
            print(("Warning: RHI: failed to create static chunk BLAS \"" + srcBlas.debugName + "\"").c_str());
            staticCreationFailed.store(true, std::memory_order_release);
            return false;
        }

        pCommandList->buildBottomLevelAccelStruct(handle.Get(), chunkGeoms.data(), chunkGeoms.size(),
                                                  STATIC_BLAS_BUILD_FLAGS);
        chunkBlas.handle = std::move(handle);
        staticChunkBlas.push_back(std::move(chunkBlas));
        frameStaticWorldRebuilds++;
        runningOffset += static_cast<uint32_t>(bucket.size());
    }

    chunkOrderByFilter[filterId] = std::move(layout);
    return true;
}

bool RhiAccelStructs::GatherStaticChunkInputs(const VertexCollector &collector,
                                              const std::vector<StaticBlas> &candidates,
                                              std::vector<VisibilityChunkInputGeom> &outInputs,
                                              std::vector<std::array<float, 9>> &outOccluders,
                                              std::vector<std::vector<size_t>> &outSlices) const
{
    outSlices.resize(candidates.size());
    for (size_t cIdx = 0u; cIdx < candidates.size(); cIdx++)
    {
        const auto &cand = candidates[cIdx];
        if (!IsChunkEligibleStaticFilter(cand.filter))
        {
            continue;
        }
        const uint32_t bucketOffset = VertexCollectorFilterTypeFlags_GetOffsetInGlobalArray(cand.filter);
        if (bucketOffset + uint64_t(cand.geometries.size()) > uint64_t(INSTANCE_CUSTOM_INDEX_STATIC_CHUNK_MASK))
        {
            return false;
        }
        const auto &boundsVec = collector.GetGeometryBounds(cand.filter);
        const bool isOpaque = (cand.filter & VertexCollectorFilterTypeFlagBits::PT_OPAQUE) != 0u;
        outSlices[cIdx].reserve(cand.geometries.size());

        for (size_t i = 0u; i < cand.geometries.size(); i++)
        {
            const uint32_t origIdx = ResolveOrigGeomIndex(cand.nonLiquidOrigGeomIndices, i);
            VisibilityChunkInputGeom in = {};
            in.filter = cand.filter;
            in.localIndex = origIdx;
            in.isOpaqueOccluder = isOpaque;
            if (origIdx < boundsVec.size() && boundsVec[origIdx].valid)
            {
                std::copy_n(boundsVec[origIdx].aabbMin, 3, in.aabbMin);
                std::copy_n(boundsVec[origIdx].aabbMax, 3, in.aabbMax);
                in.primaryCluster = boundsVec[origIdx].primaryCluster;
                in.hasCluster = boundsVec[origIdx].hasCluster;
                in.multiCluster = boundsVec[origIdx].multiCluster;
            }
            else
            {
                in.aabbMin[0] = 1.0f;
                in.aabbMax[0] = -1.0f;
            }
            outSlices[cIdx].push_back(outInputs.size());
            outInputs.push_back(in);
            if (isOpaque)
            {
                collector.CollectStaticOpaqueTriangles(cand.filter, origIdx, outOccluders,
                                                       kMaxStaticOccluderTriangles);
            }
        }
    }
    return true;
}

void RhiAccelStructs::AssignHostZoneChunkBuckets(
    const VisibilityZoneGraph &zoneGraph,
    const std::vector<VisibilityChunkInputGeom> &chunkInputs,
    std::vector<ChunkZoneMeta> &outZoneMetas,
    std::vector<uint32_t> &outGeomChunkIds)
{
    const uint32_t zoneCount = zoneGraph.GetZoneCount();
    const uint32_t directZoneCap = std::min<uint32_t>(zoneCount, kMaxVisibilityChunks);
    outZoneMetas.assign(directZoneCap, {});
    outGeomChunkIds.assign(chunkInputs.size(), 0u);
    std::vector<uint32_t> overlap;
    std::map<std::vector<uint32_t>, uint32_t> multiZoneBuckets;
    uint32_t fallbackBucket = UINT32_MAX;

    const auto ensureFallbackBucket = [&]() -> uint32_t {
        if (fallbackBucket == UINT32_MAX)
        {
            if (outZoneMetas.size() < kMaxVisibilityChunks)
            {
                fallbackBucket = static_cast<uint32_t>(outZoneMetas.size());
                outZoneMetas.push_back({ true, {} });
            }
            else
            {
                fallbackBucket = kMaxVisibilityChunks - 1u;
                outZoneMetas[fallbackBucket].alwaysActive = true;
            }
        }
        return fallbackBucket;
    };

    for (size_t i = 0u; i < chunkInputs.size(); ++i)
    {
        const VisibilityChunkInputGeom &in = chunkInputs[i];
        overlap.clear();
        if (in.hasCluster && !in.multiCluster)
        {
            const uint32_t mapped = zoneGraph.MapClusterToZone(in.primaryCluster);
            if (mapped < zoneCount)
            {
                overlap.push_back(mapped);
            }
        }
        if (overlap.empty())
        {
            zoneGraph.CollectOverlappingZones(in.aabbMin, in.aabbMax, overlap);
        }

        if (overlap.empty())
        {
            outGeomChunkIds[i] = ensureFallbackBucket();
        }
        else if (overlap.size() == 1u)
        {
            const uint32_t z = overlap[0];
            const uint32_t cid = (z < directZoneCap) ? z : (z % directZoneCap);
            ChunkZoneMeta &meta = outZoneMetas[cid];
            if (std::find(meta.zoneIds.begin(), meta.zoneIds.end(), z) == meta.zoneIds.end())
            {
                meta.zoneIds.push_back(z);
            }
            outGeomChunkIds[i] = cid;
        }
        else
        {
            std::sort(overlap.begin(), overlap.end());
            overlap.erase(std::unique(overlap.begin(), overlap.end()), overlap.end());
            const auto it = multiZoneBuckets.find(overlap);
            if (it != multiZoneBuckets.end())
            {
                outGeomChunkIds[i] = it->second;
            }
            else if (outZoneMetas.size() < kMaxVisibilityChunks)
            {
                const uint32_t cid = static_cast<uint32_t>(outZoneMetas.size());
                outZoneMetas.push_back({ false, overlap });
                multiZoneBuckets.emplace(overlap, cid);
                outGeomChunkIds[i] = cid;
            }
            else
            {
                outGeomChunkIds[i] = ensureFallbackBucket();
            }
        }
    }
}

bool RhiAccelStructs::BuildHostZoneChunkVisibility(
    nvrhi::ICommandList *pCommandList,
    const std::vector<VisibilityChunkInputGeom> &chunkInputs,
    const std::vector<std::vector<size_t>> &inputSlices,
    std::vector<StaticBlas> &candidates)
{
    if (pZoneGraph == nullptr || !pZoneGraph->HasTopology())
    {
        return true;
    }

    std::vector<ChunkZoneMeta> zoneMetas;
    std::vector<uint32_t> geomChunkIds;
    AssignHostZoneChunkBuckets(*pZoneGraph, chunkInputs, zoneMetas, geomChunkIds);

    const uint32_t chunkCount = static_cast<uint32_t>(zoneMetas.size());
    std::vector<StaticBlas> remaining;
    remaining.reserve(candidates.size());
    for (size_t cIdx = 0u; cIdx < candidates.size(); cIdx++)
    {
        StaticBlas &cand = candidates[cIdx];
        if (!IsChunkEligibleStaticFilter(cand.filter))
        {
            remaining.push_back(std::move(cand));
            continue;
        }
        std::vector<uint32_t> filterChunkIds;
        filterChunkIds.reserve(inputSlices[cIdx].size());
        for (size_t globalSlot : inputSlices[cIdx])
        {
            filterChunkIds.push_back(globalSlot < geomChunkIds.size() ? geomChunkIds[globalSlot] : 0u);
        }
        if (!TryBuildChunkedBlasForFilter(pCommandList, cand, filterChunkIds, chunkCount, &zoneMetas))
        {
            return false;
        }
    }
    candidates = std::move(remaining);
    builtZoneTopologyGeneration = pZoneGraph->GetTopologyGeneration();
    {
        std::lock_guard<std::mutex> lock(visibilitySnapshotMutex);
        visibilityChunkGraph.Reset();
        lastVisibilityStaticGeneration = staticGeneration;
    }
    return true;
}

bool RhiAccelStructs::BuildStaticChunkVisibility(nvrhi::ICommandList *pCommandList,
                                                 const VertexCollector &collector,
                                                 std::vector<StaticBlas> &candidates)
{
    std::vector<VisibilityChunkInputGeom> chunkInputs;
    std::vector<std::array<float, 9>> opaqueOccluderTris;
    std::vector<std::vector<size_t>> inputSlices;
    if (!GatherStaticChunkInputs(collector, candidates, chunkInputs, opaqueOccluderTris, inputSlices) ||
        chunkInputs.empty())
    {
        return true;
    }

    if (pZoneGraph != nullptr && pZoneGraph->HasTopology())
    {
        return BuildHostZoneChunkVisibility(pCommandList, chunkInputs, inputSlices, candidates);
    }
    builtZoneTopologyGeneration = (pZoneGraph != nullptr) ? pZoneGraph->GetTopologyGeneration() : 0u;

    std::vector<uint32_t> geomChunkIds;
    bool cullingActive = false;
    {
        std::lock_guard<std::mutex> lock(visibilitySnapshotMutex);
        visibilityChunkGraph.Build(staticGeneration, chunkInputs, opaqueOccluderTris, geomChunkIds);
        cullingActive = visibilityChunkGraph.IsCullingActive();
    }
    if (!cullingActive)
    {
        return true;
    }
    if (!UploadChunkAabbBuffer(pCommandList))
    {
        std::lock_guard<std::mutex> lock(visibilitySnapshotMutex);
        visibilityChunkGraph.Reset();
        return true;
    }

    const uint32_t chunkCount = visibilityChunkGraph.GetChunkCount();
    std::vector<StaticBlas> remaining;
    remaining.reserve(candidates.size());
    for (size_t cIdx = 0u; cIdx < candidates.size(); cIdx++)
    {
        StaticBlas &cand = candidates[cIdx];
        if (!IsChunkEligibleStaticFilter(cand.filter))
        {
            remaining.push_back(std::move(cand));
            continue;
        }
        std::vector<uint32_t> filterChunkIds;
        filterChunkIds.reserve(inputSlices[cIdx].size());
        for (size_t globalSlot : inputSlices[cIdx])
        {
            filterChunkIds.push_back(globalSlot < geomChunkIds.size() ? geomChunkIds[globalSlot] : 0u);
        }
        if (!TryBuildChunkedBlasForFilter(pCommandList, cand, filterChunkIds, chunkCount))
        {
            return false;
        }
    }
    candidates = std::move(remaining);

    {
        std::lock_guard<std::mutex> lock(visibilitySnapshotMutex);
        if (hasLastVisibilityCamera)
        {
            visibilityChunkGraph.UpdateFrameVisibility(
                lastCameraPos, lastFrustum, nullptr, false, prevDirtyDynamicAabbs, lastVisibilityFrameId);
            lastVisibilityStaticGeneration = staticGeneration;
        }
    }
    return true;
}

void RhiAccelStructs::AppendPartitionedStaticInstances(const VkAccelerationStructureInstanceKHR &record,
                                                       uint32_t filter,
                                                       uint32_t frameIndex,
                                                       const StaticBlas *blas,
                                                       std::vector<nvrhi::rt::InstanceDesc> &instances)
{
    const bool isMovable = (filter & VertexCollectorFilterTypeFlagBits::CF_STATIC_MOVABLE) != 0;
    const LiquidWaveBlas *liquidBlas = isMovable ? nullptr : FindLiquidWaveBlas(filter);

    uint32_t geomCount = 0u;
    nvrhi::rt::IAccelStruct *blasHandle = ResolveStaticBlasHandle(blas, isMovable, frameIndex, geomCount);
    nvrhi::rt::IAccelStruct *liquidHandle =
        (liquidBlas != nullptr && activeLiquidWaveRing < 3u)
            ? liquidBlas->handles[activeLiquidWaveRing].Get()
            : nullptr;
    const uint32_t liquidGeomCount =
        (liquidBlas != nullptr) ? static_cast<uint32_t>(liquidBlas->originalGeomIndices.size()) : 0u;

    const int32_t bucketOffset =
        static_cast<int32_t>(VertexCollectorFilterTypeFlags_GetOffsetInGlobalArray(filter));
    const uint32_t filterId = VertexCollectorFilterTypeFlags_GetID(filter);
    const bool isFirstPerson = IsFirstPersonFilter(filter);
    const bool isGlassFilter =
        (filter & uint32_t(VertexCollectorFilterTypeFlagBits::PT_GLASS)) ==
        uint32_t(VertexCollectorFilterTypeFlagBits::PT_GLASS);

    if (blasHandle != nullptr && geomCount > 0u)
    {
        InstanceGeomInfo geomMeta = {};
        geomMeta.offset = bucketOffset;
        geomMeta.count = static_cast<int32_t>(geomCount);
        geomMeta.filterId = filterId;
        geomMeta.filter = filter;
        geomMeta.movable = isMovable;
        geomMeta.isStatic = true;
        geomMeta.firstPerson = isFirstPerson;
        geomMeta.isPartitionedNonLiquid = (liquidHandle != nullptr && liquidGeomCount > 0u);
        geomMeta.isPartitionedLiquid = false;
        RecordStaticInstanceSlot(static_cast<uint32_t>(instances.size()), geomMeta);
        nvrhi::rt::InstanceDesc instDesc = MakeInstanceDesc(record, blasHandle);
        if (ShouldDropForceNoOpaqueForOmm(filter, blas != nullptr && blas->hasAttachedOmm))
        {
            instDesc.flags = static_cast<nvrhi::rt::InstanceFlags>(
                static_cast<uint32_t>(instDesc.flags) &
                ~static_cast<uint32_t>(nvrhi::rt::InstanceFlags::ForceNonOpaque));
        }
        instances.push_back(instDesc);
        hasGlassInstances |= isGlassFilter;
        const bool isRefractMask = (record.mask & INSTANCE_MASK_REFRACT) != 0u;
        hasRefractInstances |= isRefractMask;
        hasLiquidInstances |= isRefractMask && ((record.mask & INSTANCE_MASK_GLASS) == 0u);
    }

    if (liquidHandle != nullptr && liquidGeomCount > 0u)
    {
        const uint32_t nonLiquidCount =
            (blasHandle == nullptr && filterId < MAX_TOP_LEVEL_INSTANCE_COUNT && chunkOrderByFilter[filterId].isChunked)
                ? chunkOrderByFilter[filterId].nonLiquidCount
                : geomCount;
        InstanceGeomInfo geomMeta = {};
        geomMeta.offset = bucketOffset + static_cast<int32_t>(nonLiquidCount);
        geomMeta.count = static_cast<int32_t>(liquidGeomCount);
        geomMeta.filterId = filterId;
        geomMeta.filter = filter;
        geomMeta.movable = false;
        geomMeta.isStatic = true;
        geomMeta.firstPerson = isFirstPerson;
        geomMeta.isPartitionedNonLiquid = false;
        geomMeta.isPartitionedLiquid = true;
        RecordStaticInstanceSlot(static_cast<uint32_t>(instances.size()), geomMeta);
        VkAccelerationStructureInstanceKHR liquidRecord = record;
        liquidRecord.flags |= VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
        instances.push_back(MakeInstanceDesc(liquidRecord, liquidHandle));
        hasGlassInstances |= isGlassFilter;
        const bool isRefractMask = (liquidRecord.mask & INSTANCE_MASK_REFRACT) != 0u;
        hasRefractInstances |= isRefractMask;
        hasLiquidInstances |= isRefractMask;
    }
}

void RhiAccelStructs::AppendStaticInstances(uint32_t frameIndex,
                                            uint32_t rayCullMaskWorld,
                                            bool allowGeometryWithSkyFlag,
                                            std::vector<nvrhi::rt::InstanceDesc> &instances)
{
    if (asManager == nullptr)
    {
        return;
    }
    const std::shared_ptr<VertexCollector> &collector = asManager->GetStaticCollector();
    if (collector == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    for (const std::unique_ptr<BLASComponent> &component : asManager->GetStaticBlasComponents())
    {
        if (component == nullptr)
        {
            continue;
        }

        const VertexCollectorFilterTypeFlags filter = component->GetFilter();
        if (filter & VertexCollectorFilterTypeFlagBits::CF_DYNAMIC)
        {
            continue;
        }

        const StaticBlas *blas = FindStaticBlas(filter);
        const bool isMovable = (filter & VertexCollectorFilterTypeFlagBits::CF_STATIC_MOVABLE) != 0;
        const LiquidWaveBlas *liquidBlas = isMovable ? nullptr : FindLiquidWaveBlas(filter);
        const uint32_t filterId = VertexCollectorFilterTypeFlags_GetID(filter);
        const bool isChunked = filterId < MAX_TOP_LEVEL_INSTANCE_COUNT && chunkOrderByFilter[filterId].isChunked;
        if (blas == nullptr && liquidBlas == nullptr)
        {
            if (!isChunked && !collector->GetASGeometries(filter).empty())
            {
                WarnUnresolvedFilter(filter);
            }
            continue;
        }

        VkAccelerationStructureInstanceKHR record = {};
        if (!ASManager::GetTLASInstanceForFilter(filter, rayCullMaskWorld, allowGeometryWithSkyFlag, record))
        {
            continue;
        }

        AppendPartitionedStaticInstances(record, filter, frameIndex, blas, instances);
    }
}

bool RhiAccelStructs::EnsureDynamicCopyBuffer(nvrhi::BufferHandle &buffer,
                                              uint64_t &capacity,
                                              uint64_t needed,
                                              uint64_t maxCapacity,
                                              uint32_t structStride,
                                              bool isVertexBuffer,
                                              bool isIndexBuffer,
                                              uint32_t frameIndex,
                                              const char *kind)
{
    if (needed == 0 || (buffer != nullptr && capacity >= needed))
    {
        return true;
    }

    // Doubling bounds the number of replacements over a run; the cap is the collector's staging
    // size, which is also the largest prefix a frame can have (the collector asserts its counters
    // against the same buffer size, VertexCollector.cpp:236-246). The replaced buffer goes through
    // the retire queue: a submission of this slot may still be reading it.
    uint64_t newCapacity = std::max(needed, capacity * 2);
    newCapacity = std::min(newCapacity, maxCapacity);

    // The copy destination: an RHI-created buffer (so it carries TRANSFER_SRC | TRANSFER_DST,
    // vulkan-buffer.cpp:48-49, and the build-input usage the flag adds, :72-73) that copyBuffer
    // writes, the BLAS build reads and the RT shaders read as a structured buffer in the same list.
    // structStride makes the same handle bindable as a StructuredBuffer_SRV of the vertex-data set
    // (validation-device.cpp:1693-1699 and vulkan-resource-bindings.cpp:535-536 both require it);
    // adding it does not change the build, which addresses the buffer by device address. CopyDest is
    // claimed as the initial state, so the copy itself is transition-free and NVRHI emits exactly the
    // barriers the build (CopyDest -> AccelStructBuildInput, vulkan-raytracing.cpp:708-711) and the
    // shader read (-> the list's shader-resource state) need. The next list starts the buffer at
    // CopyDest again; the shared queue, the per-slot buffers and the frame context's wait for the
    // slot's previous submission (RhiFrameContext.h) cover the write-after-read against that
    // submission.
    nvrhi::BufferDesc desc;
    desc.byteSize = newCapacity;
    desc.structStride = structStride;
    desc.isAccelStructBuildInput = true;

    // The raster consumer of the same copies: the RHI shadow-map pass draws the dynamic geometry
    // from them as vertex/index buffers, so the flags (and the usage bits they add on an
    // RHI-created buffer, vulkan-buffer.cpp:51-55) follow the kind of data the call site passes.
    desc.isVertexBuffer = isVertexBuffer;
    desc.isIndexBuffer = isIndexBuffer;

    // The RHI vertex-preprocessing pass writes the dynamic vertex copy as a UAV (binding 1 of its
    // set 1), so that copy has to declare the capability (validation-device.cpp:1709-1715); on an
    // RHI-created buffer the flag adds no usage bit of its own, because structStride already
    // requests VK_BUFFER_USAGE_STORAGE_BUFFER_BIT (vulkan-buffer.cpp:63). The index copy - an SRV in
    // the same set - stays without it.
    desc.canHaveUAVs = isVertexBuffer;

    desc.initialState = nvrhi::ResourceStates::CopyDest;
    desc.keepInitialState = true;
    desc.debugName = std::string("RHI dynamic ") + kind + " slot " + std::to_string(frameIndex) + " (AS input)";

    nvrhi::BufferHandle created = device->createBuffer(desc);
    if (created == nullptr)
    {
        print(("Warning: RHI: failed to create the slot " + std::to_string(frameIndex) + " dynamic " + kind +
               " copy buffer, the dynamic acceleration structures are skipped").c_str());
        return false;
    }

    if (buffer != nullptr)
    {
        frameContext->Retire(std::move(buffer));
    }

    buffer = std::move(created);
    capacity = newCapacity;
    return true;
}

bool RhiAccelStructs::EnsureVertexDataCopyBuffer(nvrhi::BufferHandle &buffer,
                                                 uint64_t &capacity,
                                                 uint64_t needed,
                                                 uint64_t maxCapacity,
                                                 uint32_t structStride,
                                                 uint32_t frameIndex,
                                                 const char *kind)
{
    if (needed == 0 || (buffer != nullptr && capacity >= needed))
    {
        return true;
    }

    if (needed > maxCapacity)
    {
        // The engine's own bound is the maximum a frame can produce; a larger request means the
        // engine's invariant broke, and a clamp here would silently drop records.
        print(("Warning: RHI: the " + std::string(kind) + " copy needs " + std::to_string(needed) +
               " bytes, more than the engine's " + std::to_string(maxCapacity) +
               " byte buffer; the RT vertex-data set is skipped").c_str());
        return false;
    }

    uint64_t newCapacity = std::max(needed, capacity * 2);
    newCapacity = std::min(newCapacity, maxCapacity);

    // A buffer only the RT shaders read: CopyDest claimed as the initial state so the frame's own
    // copy (and the writeBuffer of the match table) is transition-free, and structStride for the
    // StructuredBuffer binding. The replaced buffer is retired - a submission of this slot may still
    // be reading it - and the slot's wait in BeginSlot covers the write-after-read.
    nvrhi::BufferDesc desc;
    desc.byteSize = newCapacity;
    desc.structStride = structStride;
    desc.initialState = nvrhi::ResourceStates::CopyDest;
    desc.keepInitialState = true;
    desc.debugName = std::string("RHI ") + kind + " slot " + std::to_string(frameIndex) + " (vertex data)";

    nvrhi::BufferHandle created = device->createBuffer(desc);
    if (created == nullptr)
    {
        print(("Warning: RHI: failed to create the slot " + std::to_string(frameIndex) + " " + kind +
               " copy buffer, the RT vertex-data set is skipped").c_str());
        return false;
    }

    if (buffer != nullptr)
    {
        frameContext->Retire(std::move(buffer));
    }

    buffer = std::move(created);
    capacity = newCapacity;
    return true;
}

bool RhiAccelStructs::CopyDynamicPrefixBuffers(nvrhi::ICommandList *pCommandList,
                                               uint32_t frameIndex,
                                               const VertexCollector &collector,
                                               DynamicCopies &copies)
{
    const uint64_t vertexBytes = uint64_t(collector.GetCurrentVertexCount()) * sizeof(ShVertex);
    const uint64_t indexBytes = uint64_t(collector.GetCurrentIndexCount()) * sizeof(uint32_t);

    copies.vertexBytes = vertexBytes;
    copies.indexBytes = indexBytes;

    // The used prefix starts at 0 and is contiguous: AddGeometry aligns each geometry up from the
    // running counters starting at 0 (VertexCollector.cpp:221-232) and BeginDynamicGeometry resets
    // the slot's collector before the game fills it (ASManager.cpp:736-737), so one copy per buffer
    // describes the frame exactly.
    if (vertexBytes > 0)
    {
        if (!EnsureDynamicCopyBuffer(copies.vertex, copies.vertexCapacity, vertexBytes,
                                     uint64_t(collector.GetVertexBufferSize()), sizeof(ShVertex),
                                     true, false, frameIndex, "vertex"))
        {
            dynamicCreationFailed = true;
            return false;
        }

        pCommandList->copyBuffer(copies.vertex.Get(), 0, stagingVertexBuffer[frameIndex].Get(), 0, vertexBytes);
        dynamicCopyBytes += vertexBytes;
    }

    if (indexBytes > 0)
    {
        if (!EnsureDynamicCopyBuffer(copies.index, copies.indexCapacity, indexBytes,
                                     uint64_t(collector.GetIndexBufferSize()), sizeof(uint32_t),
                                     false, true, frameIndex, "index"))
        {
            dynamicCreationFailed = true;
            return false;
        }

        pCommandList->copyBuffer(copies.index.Get(), 0, stagingIndexBuffer[frameIndex].Get(), 0, indexBytes);
        dynamicCopyBytes += indexBytes;
    }

    return true;
}

namespace
{
bool HasValidCollectorAddresses(VkDeviceAddress vertexAddr,
                                VkDeviceAddress indexAddr,
                                VkDeviceAddress transformsAddr,
                                const VkTransformMatrixKHR *transforms)
{
    return vertexAddr != 0 && indexAddr != 0 && transformsAddr != 0 && transforms != nullptr;
}

void AccumulateBucketCounts(const std::vector<VkAccelerationStructureGeometryKHR> &geoms,
                            const std::vector<VkAccelerationStructureBuildRangeInfoKHR> &ranges,
                            const std::vector<uint8_t> &keptMask,
                            uint64_t &outVertexCount,
                            uint64_t &outPrimitiveCount)
{
    for (size_t i = 0; i < geoms.size(); i++)
    {
        if (i < keptMask.size() && keptMask[i] == 0u)
        {
            continue;
        }
        outVertexCount += geoms[i].geometry.triangles.maxVertex;
        outPrimitiveCount += ranges[i].primitiveCount;
    }
}

template <typename FlagsT>
void AccumulateDynamicFilterFeatures(const VertexCollector &collector,
                                     VertexCollectorFilterTypeFlags filter,
                                     const std::vector<uint8_t> &keptMask,
                                     const StagingRecordView &staging,
                                     FlagsT &outFeatures)
{
    const uint32_t geomCount = static_cast<uint32_t>(collector.GetASGeometries(filter).size());
    if (geomCount == 0u)
    {
        return;
    }
    AccumulateFilterFlags(filter, outFeatures);
    if (staging.records == nullptr)
    {
        return;
    }
    const uint32_t offset = VertexCollectorFilterTypeFlags_GetOffsetInGlobalArray(filter);
    const uint32_t bucketMax = VertexCollectorFilterTypeFlags_GetAmountInGlobalArray(filter);
    const uint32_t scanCount = std::min(geomCount, bucketMax);
    if (offset > staging.capacity || scanCount > staging.capacity - offset)
    {
        return;
    }
    for (uint32_t g = 0u; g < scanCount; g++)
    {
        if (g < keptMask.size() && keptMask[g] == 0u)
        {
            continue;
        }
        AccumulateGeomFlags(staging.records[offset + g].flags, outFeatures);
    }
}
} // namespace

void RhiAccelStructs::PrepareDynamicSlotBlas(nvrhi::ICommandList *pCommandList, const TopLevelDynamicInputs &inputs)
{
    const uint32_t frameIndex = inputs.frameIndex;
    dynamicFeatures[frameIndex] = {};
    for (DynamicBlas &blas : dynamicBlas[frameIndex])
    {
        blas.active = false;
    }

    if (dynamicCreationFailed || asManager == nullptr)
    {
        return;
    }

    const std::shared_ptr<VertexCollector> &collector = asManager->GetDynamicCollector(frameIndex);
    if (collector == nullptr)
    {
        return;
    }

    DynamicCopies &copies = dynamicCopies[frameIndex];
    copies.vertexBytes = 0;
    copies.indexBytes = 0;

    const VkDeviceAddress vertexBufferAddress = collector->GetVertexBufferAddress();
    const VkDeviceAddress indexBufferAddress = collector->GetIndexBufferAddress();
    const VkDeviceAddress transformsBufferAddress = collector->GetTransformsBufferAddress();
    const VkTransformMatrixKHR *transforms = collector->GetTransformsStaging();

    if (!HasValidCollectorAddresses(vertexBufferAddress, indexBufferAddress,
                                    transformsBufferAddress, transforms))
    {
        dynamicCreationFailed = true;
        print("Warning: RHI: the engine's dynamic geometry buffers have no device address, no "
              "dynamic BLAS is built");
        return;
    }

    if (!CopyDynamicPrefixBuffers(pCommandList, frameIndex, *collector, copies))
    {
        return;
    }

    const DynamicFilterBuildContext ctx{
        *collector, copies, vertexBufferAddress, indexBufferAddress,
        transformsBufferAddress, transforms, inputs.rayCullMaskWorld,
        inputs.allowGeometryWithSkyFlag
    };
    const StagingRecordView staging = MakeStagingRecordView(asManager->GetGeomInfoManager().get(), frameIndex);

    VertexCollectorFilterTypeFlags_IterateOverFlags(
        [&](VertexCollectorFilterTypeFlags filter)
        {
            if (!(filter & VertexCollectorFilterTypeFlagBits::CF_DYNAMIC))
            {
                return;
            }
            BuildOrUpdateDynamicFilterBlas(pCommandList, frameIndex, filter, ctx);
            for (const DynamicBlas &candidate : dynamicBlas[frameIndex])
            {
                if (candidate.filter == filter && candidate.active)
                {
                    AccumulateDynamicFilterFeatures(*collector, filter, candidate.keptMaskScratch,
                                                    staging, dynamicFeatures[frameIndex]);
                    break;
                }
            }
        });
}

void RhiAccelStructs::RecordDynamicShapeFailure(DynamicBlas &blas, const std::vector<uint32_t> &shape)
{
    DynamicFilterCounters &failures = FilterCountersFor(blas.filter);
    failures.positionalFails++;

    const int64_t failDelta = int64_t(shape.size()) - int64_t(blas.shape.size());
    failures.failDeltaSum += failDelta;
    if (failDelta > failures.failDeltaMax)
    {
        failures.failDeltaMax = int32_t(failDelta);
    }
    if (failDelta < failures.failDeltaMin)
    {
        failures.failDeltaMin = int32_t(failDelta);
    }

    if (!sortedShapeReuse && DynamicShapeSortedFitsCached(blas.sortedEnvelopeCounts, shape, blas.sortedShapeScratch))
    {
        failures.sortedPassPositionalFails++;
        return;
    }

    failures.sortedFails++;
    if (shape.size() != blas.shape.size())
    {
        failures.sortedCountFails++;
    }
    else
    {
        failures.sortedShapeFails++;
    }
}

bool RhiAccelStructs::RecreateDynamicBlasHandle(DynamicBlas &blas, const std::vector<uint32_t> &shape)
{
    const std::chrono::steady_clock::time_point createStart = std::chrono::steady_clock::now();
    std::vector<nvrhi::rt::GeometryDesc> headroomGeometries;
    std::vector<uint32_t> headroomShape;

    if (dynamicHeadroomPercent > 0)
    {
        MergeMonotonicPeakCounts(shape, blas.peakPrims, blas.peakVerts,
                                 blas.sortedShapeScratch, blas.peakVertScratch);
        BuildDynamicHeadroom(blas.geometries, shape, dynamicHeadroomPercent,
                             blas.peakPrims, blas.peakVerts,
                             headroomGeometries, headroomShape);
    }

    nvrhi::rt::AccelStructDesc desc;
    desc.bottomLevelGeometries =
        headroomGeometries.empty() ? blas.geometries : headroomGeometries;
    desc.setBuildFlags(DYNAMIC_BLAS_BUILD_FLAGS);
    desc.setDebugName(blas.debugName);

    nvrhi::rt::AccelStructHandle handle = device->createAccelStruct(desc);
    if (handle == nullptr)
    {
        dynamicCreationFailed = true;
        print(("Warning: RHI: failed to create the BLAS \"" + blas.debugName +
               "\", the dynamic acceleration structures are skipped").c_str());
        return false;
    }

    const bool replacingHandle = blas.handle != nullptr;
    if (replacingHandle)
    {
        frameContext->Retire(std::move(blas.handle));
    }

    blas.handle = std::move(handle);
    if (headroomShape.empty())
    {
        blas.shape = shape;
    }
    else
    {
        blas.shape = std::move(headroomShape);
    }
    BuildSortedShapeCounts(blas.shape, blas.sortedEnvelopeCounts);

    dynamicFrameCreateMs +=
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - createStart).count();

    if (replacingHandle)
    {
        dynamicFrameRecreations++;
        FilterCountersFor(blas.filter).recreates++;
    }
    return true;
}

RhiAccelStructs::DynamicBlas *RhiAccelStructs::FindOrCreateDynamicBlas(
    uint32_t frameIndex, uint32_t filter)
{
    const auto filterFlags = static_cast<VertexCollectorFilterTypeFlags>(filter);
    for (DynamicBlas &candidate : dynamicBlas[frameIndex])
    {
        if (candidate.filter == filterFlags)
        {
            return &candidate;
        }
    }

    dynamicBlas[frameIndex].push_back(DynamicBlas{});
    DynamicBlas &createdBlas = dynamicBlas[frameIndex].back();
    createdBlas.filter = filterFlags;
    createdBlas.debugName = MakeBlasDebugName(filterFlags);
    return &createdBlas;
}

uint32_t RhiAccelStructs::PopulateDynamicBlasGeometry(
    DynamicBlas &blas,
    const std::vector<VkAccelerationStructureGeometryKHR> &geoms,
    const std::vector<VkAccelerationStructureBuildRangeInfoKHR> &ranges,
    const DynamicFilterBuildContext &ctx)
{
    std::vector<nvrhi::rt::GeometryDesc> &geometries = blas.geometries;
    geometries.clear();
    geometries.reserve(geoms.size());

    std::vector<uint32_t> &shape = blas.shapeScratch;
    shape.clear();
    shape.reserve(geoms.size() * 5);

    const std::vector<VertexCollector::GeometryBounds> &geomBounds =
        ctx.collector.GetGeometryBounds(static_cast<VertexCollectorFilterTypeFlags>(blas.filter));
    std::vector<uint8_t> &keptMask = blas.keptMaskScratch;
    keptMask.assign(geoms.size(), 1u);

    uint32_t listPrimitives = 0;
    for (size_t i = 0; i < geoms.size(); i++)
    {
        const bool culled =
            (i < geomBounds.size() && geomBounds[i].valid &&
             !ShouldKeepDynamicWorldAabb(blas.filter, geomBounds[i].aabbMin, geomBounds[i].aabbMax));
        VkAccelerationStructureBuildRangeInfoKHR effectiveRange = ranges[i];
        if (culled)
        {
            keptMask[i] = 0u;
            IncrementCulledDynamicGeomCount();
            effectiveRange.primitiveCount = 0u;
        }
        geometries.push_back(MakeGeometryDesc(geoms[i], effectiveRange, ctx.vertexBufferAddress,
                                              ctx.indexBufferAddress, ctx.transformsBufferAddress,
                                              ctx.transforms, ctx.copies.vertex.Get(), ctx.copies.index.Get()));

        const VkAccelerationStructureGeometryTrianglesDataKHR &triangles = geoms[i].geometry.triangles;
        shape.push_back(effectiveRange.primitiveCount);
        shape.push_back(culled ? 0u : triangles.maxVertex);
        shape.push_back(triangles.vertexStride);
        shape.push_back(triangles.indexType == VK_INDEX_TYPE_UINT32 ? 1u : 0u);
        shape.push_back(triangles.transformData.deviceAddress != 0 ? 1u : 0u);
        listPrimitives += effectiveRange.primitiveCount;
    }

    std::vector<uint64_t> &buildId = blas.buildIdScratch;
    buildId.clear();
    if (shapeRefit)
    {
        buildId.reserve(geoms.size() * 12);
        for (size_t i = 0; i < geoms.size(); i++)
        {
            VkAccelerationStructureBuildRangeInfoKHR effectiveRange = ranges[i];
            if (keptMask[i] == 0u)
            {
                effectiveRange.primitiveCount = 0u;
            }
            AppendGeometryIdentity(buildId, geoms[i], effectiveRange, ctx.vertexBufferAddress,
                                   ctx.indexBufferAddress, ctx.copies.vertex.Get(), ctx.copies.index.Get());
        }
    }
    return listPrimitives;
}

bool RhiAccelStructs::EnsureDynamicBlasReady(DynamicBlas &blas,
                                             const std::vector<uint32_t> &shape,
                                             uint32_t listPrimitives,
                                             bool &createdThisFrame)
{
    const bool replacingHandle = blas.handle != nullptr;
    const bool shapeFits =
        replacingHandle && (sortedShapeReuse
                                ? DynamicShapeSortedFitsCached(blas.sortedEnvelopeCounts, shape, blas.sortedShapeScratch)
                                : DynamicShapeFits(blas.shape, shape));

    DynamicFilterCounters &predecessor = FilterCountersFor(blas.filter);
    predecessor.envelopeCount = uint32_t(blas.shape.size() / 5);
    predecessor.envelopePrimitives = 0;
    for (size_t k = 0; k + 4 < blas.shape.size(); k += 5)
    {
        predecessor.envelopePrimitives += blas.shape[k];
    }
    predecessor.listPrimitives = listPrimitives;

    if (replacingHandle && !shapeFits)
    {
        RecordDynamicShapeFailure(blas, shape);
    }

    createdThisFrame = false;
    if (blas.handle == nullptr || !shapeFits)
    {
        createdThisFrame = true;
        if (!RecreateDynamicBlasHandle(blas, shape))
        {
            return false;
        }
    }
    return true;
}

void RhiAccelStructs::RecordDynamicBlasBuiltStats(
    DynamicBlas &blas,
    const std::vector<VkAccelerationStructureGeometryKHR> &geoms,
    const std::vector<VkAccelerationStructureBuildRangeInfoKHR> &ranges)
{
    dynamicFrameBuilds++;
    DynamicFilterCounters &builtCounters = FilterCountersFor(blas.filter);
    builtCounters.builds++;
    builtCounters.geometryCount = uint32_t(blas.geometries.size());
    dynamicBlasCount++;
    dynamicGeometryCount += uint32_t(blas.geometries.size());
    AccumulateBucketCounts(geoms, ranges, blas.keptMaskScratch, dynamicVertexCount, dynamicPrimitiveCount);
}

void RhiAccelStructs::BuildOrUpdateDynamicFilterBlas(nvrhi::ICommandList *pCommandList,
                                                     uint32_t frameIndex,
                                                     uint32_t filterValue,
                                                     const DynamicFilterBuildContext &ctx)
{
    const auto filter = static_cast<VertexCollectorFilterTypeFlags>(filterValue);
    const std::vector<VkAccelerationStructureGeometryKHR> &geoms = ctx.collector.GetASGeometries(filter);
    const std::vector<VkAccelerationStructureBuildRangeInfoKHR> &ranges =
        ctx.collector.GetASBuildRangeInfos(filter);

    assert(geoms.size() == ranges.size());
    if (geoms.empty() || geoms.size() != ranges.size())
    {
        return;
    }

    VkAccelerationStructureInstanceKHR record = {};
    if (!ASManager::GetTLASInstanceForFilter(filter, ctx.rayCullMaskWorld, ctx.allowGeometryWithSkyFlag, record))
    {
        return;
    }

    DynamicBlas *blas = FindOrCreateDynamicBlas(frameIndex, filter);
    const uint32_t listPrimitives = PopulateDynamicBlasGeometry(*blas, geoms, ranges, ctx);
    if (listPrimitives == 0u)
    {
        return;
    }

    dynamicActiveFilterCount++;

    bool createdThisFrame = false;
    if (!EnsureDynamicBlasReady(*blas, blas->shapeScratch, listPrimitives, createdThisFrame))
    {
        return;
    }

    blas->active = true;

    nvrhi::rt::AccelStructBuildFlags buildFlags = DYNAMIC_BLAS_BUILD_FLAGS;
    const bool canUpdate =
        shapeRefit && !createdThisFrame && !blas->lastBuildId.empty() && blas->lastBuildId == blas->buildIdScratch;
    if (canUpdate)
    {
        buildFlags = buildFlags | nvrhi::rt::AccelStructBuildFlags::PerformUpdate;
    }

    pCommandList->buildBottomLevelAccelStruct(blas->handle.Get(), blas->geometries.data(),
                                              blas->geometries.size(), buildFlags);

    if (shapeRefit)
    {
        blas->lastBuildId = blas->buildIdScratch;
    }
    else
    {
        blas->lastBuildId.clear();
    }

    RecordDynamicBlasBuiltStats(*blas, geoms, ranges);
}

void RhiAccelStructs::AppendPreparedDynamicInstances(uint32_t frameIndex,
                                                     uint32_t rayCullMaskWorld,
                                                     bool allowGeometryWithSkyFlag,
                                                     std::vector<nvrhi::rt::InstanceDesc> &instances)
{
    VertexCollectorFilterTypeFlags_IterateOverFlags(
        [&](VertexCollectorFilterTypeFlags filter)
        {
            if (!(filter & VertexCollectorFilterTypeFlagBits::CF_DYNAMIC))
            {
                return;
            }

            const DynamicBlas *blas = nullptr;
            for (const DynamicBlas &candidate : dynamicBlas[frameIndex])
            {
                if (candidate.filter == filter && candidate.active && candidate.handle != nullptr)
                {
                    blas = &candidate;
                    break;
                }
            }
            if (blas == nullptr)
            {
                return;
            }

            VkAccelerationStructureInstanceKHR record = {};
            if (!ASManager::GetTLASInstanceForFilter(filter, rayCullMaskWorld, allowGeometryWithSkyFlag, record))
            {
                return;
            }

            const uint32_t instanceIndex = static_cast<uint32_t>(instances.size());
            if (instanceIndex < MAX_TLAS_INSTANCES)
            {
                InstanceGeomInfo meta = {};
                meta.offset =
                    static_cast<int32_t>(VertexCollectorFilterTypeFlags_GetOffsetInGlobalArray(filter));
                meta.count = static_cast<int32_t>(blas->geometries.size());
                meta.filterId = VertexCollectorFilterTypeFlags_GetID(filter);
                meta.filter = filter;
                meta.movable = false;
                meta.isStatic = false;
                meta.firstPerson = IsFirstPersonFilter(filter);
                instanceGeomInfo[instanceIndex] = meta;

                vertexPreprocessPush[frameIndex]
                    .tlasInstanceIsDynamicBits[instanceIndex / 32] |= 1u << (instanceIndex % 32);
            }

            instances.push_back(MakeInstanceDesc(record, blas->handle.Get()));
            hasGlassInstances |= (filter & uint32_t(VertexCollectorFilterTypeFlagBits::PT_GLASS)) == uint32_t(VertexCollectorFilterTypeFlagBits::PT_GLASS);
            const bool isRefractMask = (record.mask & INSTANCE_MASK_REFRACT) != 0u;
            hasRefractInstances |= isRefractMask;
            hasLiquidInstances |= isRefractMask && ((record.mask & INSTANCE_MASK_GLASS) == 0u);
            hasDynamicRefractInstances |= isRefractMask;
            hasDynamicLiquidInstances |= isRefractMask && ((record.mask & INSTANCE_MASK_GLASS) == 0u);
        });
}

void RhiAccelStructs::AppendDynamicSlot(nvrhi::ICommandList *pCommandList,
                                        uint32_t frameIndex,
                                        uint32_t rayCullMaskWorld,
                                        bool allowGeometryWithSkyFlag,
                                        std::vector<nvrhi::rt::InstanceDesc> &instances)
{
    TopLevelDynamicInputs inputs;
    inputs.frameIndex = frameIndex;
    inputs.rayCullMaskWorld = rayCullMaskWorld;
    inputs.allowGeometryWithSkyFlag = allowGeometryWithSkyFlag;
    PrepareDynamicSlotBlas(pCommandList, inputs);
    AppendPreparedDynamicInstances(frameIndex, rayCullMaskWorld, allowGeometryWithSkyFlag, instances);
}

static uint64_t WriteMatchPrevBucketSlices(nvrhi::ICommandList *pCommandList,
                                             nvrhi::IBuffer *dstBuffer,
                                             const int32_t *matchPrev,
                                             VertexCollectorFilterTypeFlagBits cf,
                                             uint32_t upperCount,
                                             uint64_t &writtenMask)
{
    struct Slice
    {
        uint32_t baseIndex = 0;
        uint32_t count = 0;
    };
    Slice slices[MAX_TOP_LEVEL_INSTANCE_COUNT];
    uint32_t sliceCount = 0;

    for (auto pt : VertexCollectorFilterGroup_PassThrough)
    {
        for (auto pm : VertexCollectorFilterGroup_PrimaryVisibility)
        {
            const VertexCollectorFilterTypeFlags flags = cf | pt | pm;
            const uint32_t baseIndex = VertexCollectorFilterTypeFlags_GetOffsetInGlobalArray(flags);
            const uint32_t count =
                std::min(upperCount, VertexCollectorFilterTypeFlags_GetAmountInGlobalArray(flags));
            if (count == 0)
            {
                continue;
            }

            const uint32_t filterId = VertexCollectorFilterTypeFlags_GetID(flags);
            const uint64_t bit = (filterId < 64u) ? (1ull << filterId) : 0ull;
            const bool hasNonEmpty = std::any_of(matchPrev + baseIndex, matchPrev + baseIndex + count,
                                                 [](int32_t v) { return v != -1; });
            if (!hasNonEmpty && (writtenMask & bit) == 0ull)
            {
                continue;
            }

            if (hasNonEmpty)
            {
                writtenMask |= bit;
            }
            else
            {
                writtenMask &= ~bit;
            }
            slices[sliceCount++] = Slice{ baseIndex, count };
        }
    }

    if (sliceCount == 0)
    {
        return 0;
    }

    std::sort(slices, slices + sliceCount,
              [](const Slice &a, const Slice &b) { return a.baseIndex < b.baseIndex; });

    uint64_t copiedBytes = 0;
    uint32_t curBase = slices[0].baseIndex;
    uint32_t curEnd = curBase + slices[0].count;
    for (uint32_t i = 1; i < sliceCount; i++)
    {
        const uint32_t nextBase = slices[i].baseIndex;
        const uint32_t nextEnd = nextBase + slices[i].count;
        if (nextBase <= curEnd)
        {
            curEnd = std::max(curEnd, nextEnd);
            continue;
        }
        const uint64_t byteOffset = uint64_t(curBase) * sizeof(int32_t);
        const size_t byteSize = size_t(curEnd - curBase) * sizeof(int32_t);
        pCommandList->writeBuffer(dstBuffer, matchPrev + curBase, byteSize, byteOffset);
        copiedBytes += byteSize;
        curBase = nextBase;
        curEnd = nextEnd;
    }

    const uint64_t byteOffset = uint64_t(curBase) * sizeof(int32_t);
    const size_t byteSize = size_t(curEnd - curBase) * sizeof(int32_t);
    pCommandList->writeBuffer(dstBuffer, matchPrev + curBase, byteSize, byteOffset);
    copiedBytes += byteSize;
    return copiedBytes;
}

bool RhiAccelStructs::EnsureTexCoordStagingBuffer(uint64_t neededBytes)
{
    if (texCoordStagingBuffer != nullptr && texCoordStagingCapacity >= neededBytes)
    {
        return true;
    }
    if (device == nullptr || neededBytes == 0)
    {
        return false;
    }

    uint64_t newCapacity = std::max<uint64_t>(neededBytes, 4096ull);
    if (texCoordStagingCapacity > 0 && newCapacity < texCoordStagingCapacity * 2ull)
    {
        newCapacity = texCoordStagingCapacity * 2ull;
    }

    if (texCoordStagingBuffer != nullptr)
    {
        frameContext->Retire(texCoordStagingBuffer);
        texCoordStagingBuffer = nullptr;
        texCoordStagingCapacity = 0;
    }

    nvrhi::BufferDesc desc;
    desc.byteSize = newCapacity;
    desc.initialState = nvrhi::ResourceStates::CopyDest;
    desc.keepInitialState = false;
    desc.debugName = "RHI static texcoord update staging";

    texCoordStagingBuffer = device->createBuffer(desc);
    if (texCoordStagingBuffer == nullptr)
    {
        return false;
    }
    texCoordStagingCapacity = newCapacity;
    return true;
}

namespace
{
struct TexCoordVertexRun
{
    uint32_t first = 0;
    uint32_t end = 0;
};

void PartitionTexCoordUpdateRuns(const std::vector<VertexCollector::TexCoordUpdateRange> &uvRanges,
                                 const ShVertex *stagingVerts,
                                 std::vector<TexCoordVertexRun> &fullRuns,
                                 std::vector<float> &uploadScratch,
                                 std::vector<VkBufferCopy> &copyRegions)
{
    static_assert(offsetof(ShVertex, texCoordV) == offsetof(ShVertex, texCoordU) + sizeof(float) &&
                  offsetof(ShVertex, texCoordLayer1U) == offsetof(ShVertex, texCoordU) + 2 * sizeof(float) &&
                  offsetof(ShVertex, texCoordLayer1V) == offsetof(ShVertex, texCoordU) + 3 * sizeof(float) &&
                  offsetof(ShVertex, texCoordLayer2U) == offsetof(ShVertex, texCoordU) + 4 * sizeof(float) &&
                  offsetof(ShVertex, texCoordLayer2V) == offsetof(ShVertex, texCoordU) + 5 * sizeof(float),
                  "ShVertex texCoord layers must be contiguous");
    constexpr size_t kTexCoordsOffset = offsetof(ShVertex, texCoordU);
    constexpr size_t kTexCoordsFloats = 6;
    constexpr size_t kTexCoordsSize = kTexCoordsFloats * sizeof(float);

    for (const VertexCollector::TexCoordUpdateRange &range : uvRanges)
    {
        if (range.vertexCount == 0)
        {
            continue;
        }

        if (!range.preserveGpuNormals)
        {
            fullRuns.push_back(TexCoordVertexRun{ range.firstVertex, range.firstVertex + range.vertexCount });
            continue;
        }

        // Batch GPU-normal-preserving UV updates into one staging writeBuffer + one vkCmdCopyBuffer.
        for (uint32_t i = 0; i < range.vertexCount; i++)
        {
            const uint32_t vertIdx = range.firstVertex + i;
            const uint64_t srcOffset = uint64_t(uploadScratch.size()) * sizeof(float);
            const float *srcUv = &stagingVerts[vertIdx].texCoordU;
            uploadScratch.insert(uploadScratch.end(), srcUv, srcUv + kTexCoordsFloats);
            copyRegions.push_back(VkBufferCopy{
                .srcOffset = srcOffset,
                .dstOffset = uint64_t(vertIdx) * sizeof(ShVertex) + kTexCoordsOffset,
                .size = kTexCoordsSize,
            });
        }
    }
}

uint64_t FlushFullVertexRuns(nvrhi::ICommandList *pCommandList,
                             nvrhi::IBuffer *dstBuffer,
                             const ShVertex *stagingVerts,
                             std::vector<TexCoordVertexRun> &fullRuns)
{
    std::sort(fullRuns.begin(), fullRuns.end(),
              [](const TexCoordVertexRun &a, const TexCoordVertexRun &b) { return a.first < b.first; });
    uint64_t bytesCopied = 0u;
    uint32_t curFirst = fullRuns[0].first;
    uint32_t curEnd = fullRuns[0].end;
    for (size_t i = 1; i < fullRuns.size(); i++)
    {
        if (fullRuns[i].first <= curEnd)
        {
            curEnd = std::max(curEnd, fullRuns[i].end);
            continue;
        }
        const uint64_t byteOffset = uint64_t(curFirst) * sizeof(ShVertex);
        const size_t byteSize = size_t(curEnd - curFirst) * sizeof(ShVertex);
        pCommandList->writeBuffer(dstBuffer, stagingVerts + curFirst, byteSize, byteOffset);
        bytesCopied += byteSize;
        curFirst = fullRuns[i].first;
        curEnd = fullRuns[i].end;
    }
    const uint64_t byteOffset = uint64_t(curFirst) * sizeof(ShVertex);
    const size_t byteSize = size_t(curEnd - curFirst) * sizeof(ShVertex);
    pCommandList->writeBuffer(dstBuffer, stagingVerts + curFirst, byteSize, byteOffset);
    bytesCopied += byteSize;
    return bytesCopied;
}
} // namespace

void RhiAccelStructs::RecordStaticTexCoordUpdates(nvrhi::ICommandList *pCommandList)
{
    if (staticVertexDataBuffer == nullptr || asManager == nullptr)
    {
        return;
    }

    const std::shared_ptr<VertexCollector> &staticCollector = asManager->GetStaticCollector();
    if (staticCollector == nullptr)
    {
        return;
    }

    std::vector<VertexCollector::TexCoordUpdateRange> uvRanges;
    staticCollector->ConsumePendingTexCoordUpdates(uvRanges);
    const ShVertex *stagingVerts = staticCollector->GetStagingVertexData();
    if (uvRanges.empty() || stagingVerts == nullptr)
    {
        return;
    }

    std::vector<TexCoordVertexRun> fullRuns;
    texCoordUploadScratch.clear();
    texCoordCopyRegions.clear();
    PartitionTexCoordUpdateRuns(uvRanges, stagingVerts, fullRuns, texCoordUploadScratch, texCoordCopyRegions);

    if (!fullRuns.empty())
    {
        vertexDataCopyBytes += FlushFullVertexRuns(pCommandList, staticVertexDataBuffer.Get(),
                                                   stagingVerts, fullRuns);
    }

    if (!texCoordCopyRegions.empty())
    {
        const uint64_t uploadBytes = uint64_t(texCoordUploadScratch.size()) * sizeof(float);
        if (EnsureTexCoordStagingBuffer(uploadBytes))
        {
            pCommandList->writeBuffer(texCoordStagingBuffer.Get(),
                                      texCoordUploadScratch.data(),
                                      size_t(uploadBytes), 0);
            pCommandList->setBufferState(texCoordStagingBuffer.Get(), nvrhi::ResourceStates::CopySource);
            pCommandList->setBufferState(staticVertexDataBuffer.Get(), nvrhi::ResourceStates::CopyDest);
            pCommandList->commitBarriers();

            VkCommandBuffer vkCmd = static_cast<VkCommandBuffer>(
                pCommandList->getNativeObject(nvrhi::ObjectTypes::VK_CommandBuffer).pointer);
            VkBuffer srcBuf = static_cast<VkBuffer>(
                texCoordStagingBuffer->getNativeObject(nvrhi::ObjectTypes::VK_Buffer).pointer);
            VkBuffer dstBuf = static_cast<VkBuffer>(
                staticVertexDataBuffer->getNativeObject(nvrhi::ObjectTypes::VK_Buffer).pointer);
            vkCmdCopyBuffer(vkCmd, srcBuf, dstBuf,
                            static_cast<uint32_t>(texCoordCopyRegions.size()),
                            texCoordCopyRegions.data());
            vertexDataCopyBytes += uploadBytes;
        }
    }
}

void RhiAccelStructs::AppendLiquidPartitionedInstances(const ShGeometryInstance *stagingRecords,
                                                       const InstanceGeomInfo &info,
                                                       uint32_t bucketOffset) const
{
    const LiquidWaveBlas *lw = FindLiquidWaveBlas(info.filter);
    if (lw == nullptr || activeLiquidWaveRing >= 3u)
    {
        return;
    }
    partitionedGeomInstScratch.reserve(lw->originalGeomIndices.size());
    for (size_t i = 0; i < lw->originalGeomIndices.size(); i++)
    {
        const uint32_t origIdx = lw->originalGeomIndices[i];
        const LiquidWaveGeomSlotMeta &slot = lw->slotMetas[i];
        ShGeometryInstance rec = stagingRecords[bucketOffset + origIdx];
        rec.baseVertexIndex = slot.baseSlot0Vertex + activeLiquidWaveRing * slot.ringStrideVertices;
        rec.prevBaseVertexIndex = hasPrevLiquidWaveRing
            ? (slot.baseSlot0Vertex + prevLiquidWaveRing * slot.ringStrideVertices)
            : rec.baseVertexIndex;
        partitionedGeomInstScratch.push_back(rec);
    }
}

void RhiAccelStructs::AppendChunkedPartitionedInstances(const ShGeometryInstance *stagingRecords,
                                                        const InstanceGeomInfo &info,
                                                        uint32_t bucketOffset) const
{
    if (info.filterId >= MAX_TOP_LEVEL_INSTANCE_COUNT)
    {
        return;
    }
    const ChunkedFilterLayout &layout = chunkOrderByFilter[info.filterId];
    if (!layout.isChunked)
    {
        return;
    }
    partitionedGeomInstScratch.reserve(layout.entries.size());
    for (const ChunkOrderEntry &entry : layout.entries)
    {
        ShGeometryInstance rec = stagingRecords[bucketOffset + entry.origGeomIndex];
        rec.clusterOverride = (rec.clusterOverride & 0xFFFFu) | ((entry.chunkId + 1u) << 16u);
        partitionedGeomInstScratch.push_back(rec);
    }
}

void RhiAccelStructs::AppendNonLiquidPartitionedInstances(const ShGeometryInstance *stagingRecords,
                                                          const InstanceGeomInfo &info,
                                                          uint32_t bucketOffset) const
{
    const StaticBlas *sb = FindStaticBlas(info.filter);
    if (sb == nullptr)
    {
        return;
    }
    partitionedGeomInstScratch.reserve(sb->nonLiquidOrigGeomIndices.size());
    for (uint32_t origIdx : sb->nonLiquidOrigGeomIndices)
    {
        partitionedGeomInstScratch.push_back(stagingRecords[bucketOffset + origIdx]);
    }
}

void RhiAccelStructs::WritePartitionedGeometryInstances(nvrhi::ICommandList *pCommandList,
                                                        nvrhi::IBuffer *dstBuffer,
                                                        const ShGeometryInstance *stagingRecords,
                                                        const InstanceGeomInfo &info) const
{
    if (pCommandList == nullptr || dstBuffer == nullptr || stagingRecords == nullptr)
    {
        return;
    }

    const uint32_t bucketOffset = VertexCollectorFilterTypeFlags_GetOffsetInGlobalArray(info.filter);
    partitionedGeomInstScratch.clear();

    if (info.isPartitionedLiquid)
    {
        AppendLiquidPartitionedInstances(stagingRecords, info, bucketOffset);
    }
    else if (info.isChunkedStatic)
    {
        AppendChunkedPartitionedInstances(stagingRecords, info, bucketOffset);
    }
    else
    {
        AppendNonLiquidPartitionedInstances(stagingRecords, info, bucketOffset);
    }

    if (!partitionedGeomInstScratch.empty())
    {
        pCommandList->writeBuffer(dstBuffer, partitionedGeomInstScratch.data(),
                                  partitionedGeomInstScratch.size() * sizeof(ShGeometryInstance),
                                  uint64_t(info.offset) * sizeof(ShGeometryInstance));
    }
}

bool RhiAccelStructs::TryCopyPartitionedInstance(nvrhi::ICommandList *pCommandList,
                                                 VertexDataCopies &copies,
                                                 const ShGeometryInstance *stagingRecords,
                                                 const InstanceGeomInfo &info,
                                                 uint64_t copyBytes)
{
    if (stagingRecords == nullptr ||
        !(info.isPartitionedLiquid || info.isPartitionedNonLiquid || info.isChunkedStatic))
    {
        return false;
    }

    if (info.isPartitionedLiquid)
    {
        WritePartitionedGeometryInstances(pCommandList, copies.geometryInstances.Get(),
                                          stagingRecords, info);
        vertexDataCopyBytes += copyBytes;
        return true;
    }

    const uint64_t staticBit = (info.filterId < 64u) ? (1ull << info.filterId) : 0ull;
    if (staticBit != 0u && (copies.uploadedStaticFilterMask & staticBit) != 0u)
    {
        return true;
    }

    WritePartitionedGeometryInstances(pCommandList, copies.geometryInstances.Get(),
                                      stagingRecords, info);
    copies.uploadedStaticFilterMask |= staticBit;
    vertexDataCopyBytes += copyBytes;
    return true;
}

void RhiAccelStructs::SyncStaticGeomInstanceCache(uint32_t frameIndex,
                                                  const GeomInfoManager &geomInfoMgr,
                                                  VertexDataCopies &copies)
{
    const uint64_t staticContentRev = geomInfoMgr.GetStaticContentRevision();
    if (copies.uploadedStaticGeneration == staticGeneration &&
        copies.uploadedStaticContentRevision == staticContentRev)
    {
        return;
    }
    copies.uploadedStaticFilterMask = 0;
    copies.uploadedStaticGeneration = staticGeneration;
    copies.uploadedStaticContentRevision = staticContentRev;
    if (cachedStaticFeaturesGeneration != staticGeneration ||
        cachedStaticFeaturesRevision != staticContentRev)
    {
        RefreshStaticSceneFeatures(frameIndex, true, true);
        UpdateCombinedSceneFeatures(frameIndex);
    }
}

void RhiAccelStructs::CopySlotGeometryInstance(nvrhi::ICommandList *pCommandList,
                                               uint32_t frameIndex,
                                               const ShGeometryInstance *stagingRecords,
                                               VertexDataCopies &copies,
                                               const InstanceGeomInfo &info)
{
    const uint64_t offset = uint64_t(info.offset) * sizeof(ShGeometryInstance);
    const uint64_t size = uint64_t(info.count) * sizeof(ShGeometryInstance);
    if (size == 0)
    {
        return;
    }

    if (TryCopyPartitionedInstance(pCommandList, copies, stagingRecords, info, size))
    {
        return;
    }

    if (info.movable && stagingRecords != nullptr)
    {
        pCommandList->writeBuffer(copies.geometryInstances.Get(),
                                  stagingRecords + info.offset, size_t(size), offset);
    }
    else
    {
        const uint64_t staticBit =
            (info.isStatic && info.filterId < 64u) ? (1ull << info.filterId) : 0ull;
        if (staticBit != 0u && (copies.uploadedStaticFilterMask & staticBit) != 0u)
        {
            return;
        }

        pCommandList->copyBuffer(copies.geometryInstances.Get(), offset,
                                 geometryStagingBuffer[frameIndex].Get(), offset, size);
        copies.uploadedStaticFilterMask |= staticBit;
    }

    vertexDataCopyBytes += size;
}

void RhiAccelStructs::RecordGeometryInstanceCopies(nvrhi::ICommandList *pCommandList,
                                                   uint32_t frameIndex,
                                                   GeomInfoManager &geomInfoMgr,
                                                   VertexDataCopies &copies,
                                                   uint64_t geometryInstancesNeeded)
{
    const nvrhi::IBuffer *prevGeoPtr = copies.geometryInstances.Get();
    if (!EnsureVertexDataCopyBuffer(copies.geometryInstances, copies.geometryInstancesCapacity,
                                    geometryInstancesNeeded, uint64_t(geomInfoMgr.GetBufferSize()),
                                    sizeof(ShGeometryInstance), frameIndex, "geometry records"))
    {
        vertexDataCreationFailed = true;
        return;
    }

    if (copies.geometryInstances.Get() != prevGeoPtr)
    {
        copies.uploadedStaticFilterMask = 0;
    }

    SyncStaticGeomInstanceCache(frameIndex, geomInfoMgr, copies);

    const ShGeometryInstance *stagingRecords = geomInfoMgr.GetStagingData(frameIndex);
    for (uint32_t i = 0; i < preprocessSlotCount; i++)
    {
        CopySlotGeometryInstance(pCommandList, frameIndex, stagingRecords, copies, instanceGeomInfo[i]);
    }

    const uint32_t instancedCount = geomInfoMgr.GetInstancedCount(frameIndex);
    if (instancedCount > 0)
    {
        const uint64_t instOffset = uint64_t(INSTANCED_GEOM_OFFSET) * sizeof(ShGeometryInstance);
        const uint64_t instSize = uint64_t(instancedCount) * sizeof(ShGeometryInstance);
        pCommandList->copyBuffer(copies.geometryInstances.Get(), instOffset,
                                 geometryStagingBuffer[frameIndex].Get(), instOffset, instSize);
        vertexDataCopyBytes += instSize;
    }

    UpdateDirtyDynamicAabbs(frameIndex, stagingRecords);
}

void RhiAccelStructs::WriteChunkedStaticMatchPrev(nvrhi::ICommandList *pCommandList,
                                                  nvrhi::IBuffer *dstBuffer) const
{
    if (pCommandList == nullptr || dstBuffer == nullptr || staticChunkBlas.empty())
    {
        return;
    }

    const uint64_t maxEntries = dstBuffer->getDesc().byteSize / sizeof(int32_t);
    for (const ChunkedFilterLayout &layout : chunkOrderByFilter)
    {
        if (!layout.isChunked || layout.nonLiquidCount == 0u)
        {
            continue;
        }
        const LiquidWaveBlas *lw = FindLiquidWaveBlas(layout.filter);
        const uint32_t liquidCount = (lw != nullptr) ? static_cast<uint32_t>(lw->originalGeomIndices.size()) : 0u;
        const uint32_t totalCount = layout.nonLiquidCount + liquidCount;
        if (uint64_t(layout.bucketOffset) + uint64_t(totalCount) > maxEntries)
        {
            continue;
        }
        chunkMatchPrevScratch.resize(totalCount);
        for (uint32_t i = 0u; i < totalCount; i++)
        {
            chunkMatchPrevScratch[i] = static_cast<int32_t>(layout.bucketOffset + i);
        }
        pCommandList->writeBuffer(dstBuffer, chunkMatchPrevScratch.data(),
                                  size_t(totalCount) * sizeof(int32_t),
                                  uint64_t(layout.bucketOffset) * sizeof(int32_t));
    }
}

namespace
{
uint64_t ComputeMatchPrevWrittenMask(const int32_t *matchPrev)
{
    uint64_t writtenMask = 0;
    for (auto cf : VertexCollectorFilterGroup_ChangeFrequency)
    {
        for (auto pt : VertexCollectorFilterGroup_PassThrough)
        {
            for (auto pm : VertexCollectorFilterGroup_PrimaryVisibility)
            {
                const VertexCollectorFilterTypeFlags flags = cf | pt | pm;
                const uint32_t baseIndex = VertexCollectorFilterTypeFlags_GetOffsetInGlobalArray(flags);
                const uint32_t amount = VertexCollectorFilterTypeFlags_GetAmountInGlobalArray(flags);
                const uint32_t filterId = VertexCollectorFilterTypeFlags_GetID(flags);
                if (filterId < 64u &&
                    std::any_of(matchPrev + baseIndex, matchPrev + baseIndex + amount,
                                [](int32_t v) { return v != -1; }))
                {
                    writtenMask |= (1ull << filterId);
                }
            }
        }
    }
    return writtenMask;
}
} // namespace

void RhiAccelStructs::InitializeMatchPrevBuffer(nvrhi::ICommandList *pCommandList,
                                                const int32_t *matchPrev,
                                                VkDeviceSize matchPrevSize,
                                                uint64_t staticMatchRev,
                                                VertexDataCopies &copies)
{
    pCommandList->writeBuffer(copies.matchPrev.Get(), matchPrev, size_t(matchPrevSize), 0);
    vertexDataCopyBytes += matchPrevSize;
    copies.matchPrevInitialized = true;
    copies.uploadedMatchPrevStaticRevision = staticMatchRev;
    copies.matchPrevWrittenMask = ComputeMatchPrevWrittenMask(matchPrev);
    WriteChunkedStaticMatchPrev(pCommandList, copies.matchPrev.Get());
    copies.uploadedChunkMatchPrevGeneration = staticChunkBlas.empty() ? UINT32_MAX : staticGeneration;
}

void RhiAccelStructs::UpdateIncrementalMatchPrevSlices(nvrhi::ICommandList *pCommandList,
                                                       const GeomInfoManager &geomInfoMgr,
                                                       const int32_t *matchPrev,
                                                       uint64_t staticMatchRev,
                                                       VertexDataCopies &copies)
{
    uint32_t maxStatic = 0;
    uint32_t maxDynamic = 0;
    geomInfoMgr.GetMatchPrevCopyBounds(maxStatic, maxDynamic);
    const bool uploadStaticMatch = (copies.uploadedMatchPrevStaticRevision != staticMatchRev);

    for (auto cf : VertexCollectorFilterGroup_ChangeFrequency)
    {
        const bool isDynamicCf = (cf & VertexCollectorFilterTypeFlagBits::CF_DYNAMIC) != 0;
        if (!isDynamicCf && !uploadStaticMatch)
        {
            continue;
        }

        const uint32_t upperCount = isDynamicCf ? maxDynamic : maxStatic;
        if (upperCount > 0)
        {
            vertexDataCopyBytes += WriteMatchPrevBucketSlices(
                pCommandList, copies.matchPrev.Get(), matchPrev, cf, upperCount, copies.matchPrevWrittenMask);
        }
    }

    if (uploadStaticMatch)
    {
        copies.uploadedMatchPrevStaticRevision = staticMatchRev;
    }

    if (!staticChunkBlas.empty() &&
        (uploadStaticMatch || copies.uploadedChunkMatchPrevGeneration != staticGeneration))
    {
        WriteChunkedStaticMatchPrev(pCommandList, copies.matchPrev.Get());
        copies.uploadedChunkMatchPrevGeneration = staticGeneration;
    }
}

void RhiAccelStructs::RecordMatchPrevUpdates(nvrhi::ICommandList *pCommandList,
                                             uint32_t frameIndex,
                                             const GeomInfoManager &geomInfoMgr,
                                             VertexDataCopies &copies)
{
    const int32_t *matchPrev = geomInfoMgr.GetMatchPrevData();
    const VkDeviceSize matchPrevSize = geomInfoMgr.GetMatchPrevSize();
    if (matchPrev == nullptr || matchPrevSize <= 0)
    {
        return;
    }

    const nvrhi::IBuffer *prevMatchPtr = copies.matchPrev.Get();
    if (!EnsureVertexDataCopyBuffer(copies.matchPrev, copies.matchPrevCapacity, uint64_t(matchPrevSize),
                                    uint64_t(matchPrevSize), sizeof(int32_t), frameIndex, "geometry match"))
    {
        vertexDataCreationFailed = true;
        return;
    }

    if (copies.matchPrev.Get() != prevMatchPtr)
    {
        copies.matchPrevInitialized = false;
        copies.matchPrevWrittenMask = 0;
        copies.uploadedMatchPrevStaticRevision = UINT64_MAX;
        copies.uploadedChunkMatchPrevGeneration = UINT32_MAX;
    }

    const uint64_t staticMatchRev = geomInfoMgr.GetStaticMatchPrevRevision();
    if (!copies.matchPrevInitialized)
    {
        InitializeMatchPrevBuffer(pCommandList, matchPrev, matchPrevSize, staticMatchRev, copies);
        return;
    }

    UpdateIncrementalMatchPrevSlices(pCommandList, geomInfoMgr, matchPrev, staticMatchRev, copies);

    const uint32_t instMatchBound = geomInfoMgr.GetInstancedMatchPrevBound();
    if (instMatchBound > 0)
    {
        const uint64_t byteOffset = uint64_t(INSTANCED_GEOM_OFFSET) * sizeof(int32_t);
        const uint64_t byteSize = uint64_t(instMatchBound) * sizeof(int32_t);
        pCommandList->writeBuffer(copies.matchPrev.Get(), matchPrev + INSTANCED_GEOM_OFFSET,
                                  size_t(byteSize), byteOffset);
        vertexDataCopyBytes += byteSize;
    }
}

void RhiAccelStructs::RecordVertexDataCopies(nvrhi::ICommandList *pCommandList, uint32_t frameIndex)
{
    if (vertexDataCreationFailed || asManager == nullptr)
    {
        return;
    }

    RecordStaticTexCoordUpdates(pCommandList);

    if (tlasInstanceCount == 0)
    {
        return;
    }

    const std::shared_ptr<GeomInfoManager> &geomInfoMgr = asManager->GetGeomInfoManager();
    if (geomInfoMgr == nullptr || geometryStagingBuffer[frameIndex] == nullptr)
    {
        return;
    }

    VertexDataCopies &copies = vertexDataCopies[frameIndex];

    uint64_t geometryInstancesNeeded = 0;
    for (uint32_t i = 0; i < preprocessSlotCount; i++)
    {
        geometryInstancesNeeded =
            std::max(geometryInstancesNeeded,
                     (uint64_t(instanceGeomInfo[i].offset) + uint64_t(instanceGeomInfo[i].count)) *
                         sizeof(ShGeometryInstance));
    }
    const uint32_t instancedCount = geomInfoMgr->GetInstancedCount(frameIndex);
    if (instancedCount > 0)
    {
        geometryInstancesNeeded =
            std::max(geometryInstancesNeeded,
                     uint64_t(INSTANCED_GEOM_OFFSET + instancedCount) * sizeof(ShGeometryInstance));
    }

    if (geometryInstancesNeeded > 0)
    {
        RecordGeometryInstanceCopies(pCommandList, frameIndex, *geomInfoMgr, copies, geometryInstancesNeeded);
    }

    RecordMatchPrevUpdates(pCommandList, frameIndex, *geomInfoMgr, copies);
}

bool RhiAccelStructs::EnsureVertexPreprocessUniformSet(nvrhi::IBuffer *pUniformBuffer)
{
    if (vertexPreprocessUniformSet != nullptr && vertexPreprocessUniformBuffer == pUniformBuffer)
    {
        return true;
    }

    if (vertexPreprocessUniformSet != nullptr)
    {
        frameContext->Retire(vertexPreprocessUniformSet);
    }
    vertexPreprocessUniformSet = nullptr;

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::ConstantBuffer(BINDING_GLOBAL_UNIFORM, pUniformBuffer));

    vertexPreprocessUniformSet = device->createBindingSet(setDesc, vertexPreprocessUniformLayout);
    if (vertexPreprocessUniformSet == nullptr)
    {
        vertexPreprocessCreationFailed = true;
        print("Warning: RHI: failed to create the vertex-preprocessing uniform set, the dynamic "
              "geometry keeps the uploaded normals");
        return false;
    }

    vertexPreprocessUniformBuffer = pUniformBuffer;
    return true;
}

bool RhiAccelStructs::EnsureVertexNormalAccumBuffer(uint32_t requiredVerts)
{
    const uint64_t neededBytes =
        requiredVerts > 0u ? (uint64_t(requiredVerts) * 3u * sizeof(uint32_t)) : (4u * sizeof(uint32_t));
    if (vertexNormalAccumBuffer != nullptr && vertexNormalAccumCapacity >= neededBytes)
    {
        return true;
    }

    uint64_t newCapacity = neededBytes;
    if (vertexNormalAccumCapacity > 0 && newCapacity < vertexNormalAccumCapacity * 2ull)
    {
        newCapacity = vertexNormalAccumCapacity * 2ull;
    }

    if (vertexNormalAccumBuffer != nullptr)
    {
        frameContext->Retire(vertexNormalAccumBuffer);
        vertexNormalAccumBuffer = nullptr;
        vertexNormalAccumCapacity = 0;
    }

    nvrhi::BufferDesc desc;
    desc.byteSize = newCapacity;
    desc.structStride = sizeof(uint32_t);
    desc.canHaveUAVs = true;
    desc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    desc.keepInitialState = true;
    desc.debugName = "RHI vertex normal accum";

    vertexNormalAccumBuffer = device->createBuffer(desc);
    if (vertexNormalAccumBuffer == nullptr)
    {
        vertexPreprocessCreationFailed = true;
        print("Warning: RHI: failed to create the vertex normal accumulation buffer, the geometry "
              "keeps the uploaded normals");
        return false;
    }

    vertexNormalAccumCapacity = newCapacity;
    return true;
}

bool RhiAccelStructs::EnsureVertexPreprocessTargetSet(
    uint32_t frameIndex,
    nvrhi::IBuffer *const buffers[VERTEX_PREPROCESS_BUFFER_COUNT])
{
    VertexPreprocessTarget &target = vertexPreprocessTargets[frameIndex];
    bool sameBuffers = target.set != nullptr;
    for (uint32_t i = 0; i < VERTEX_PREPROCESS_BUFFER_COUNT; i++)
    {
        sameBuffers = sameBuffers && target.buffers[i] == buffers[i];
    }
    if (sameBuffers)
    {
        return true;
    }

    if (target.set != nullptr)
    {
        frameContext->Retire(target.set);
    }
    target.set = nullptr;

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(
        BINDING_VERTEX_BUFFER_STATIC, buffers[0]));
    setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(
        BINDING_VERTEX_BUFFER_DYNAMIC, buffers[1]));
    setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(
        BINDING_INDEX_BUFFER_STATIC, buffers[2]));
    setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(
        BINDING_INDEX_BUFFER_DYNAMIC, buffers[3]));
    setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(
        BINDING_GEOMETRY_INSTANCES, buffers[4]));
    setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(
        BINDING_VERTEX_NORMAL_ACCUM, buffers[5]));

    target.set = device->createBindingSet(setDesc, vertexPreprocessVertexDataLayout);
    if (target.set == nullptr)
    {
        // Same as the uniform set above: a failed set creation is permanent.
        vertexPreprocessCreationFailed = true;
        print("Warning: RHI: failed to create the vertex-preprocessing binding set, the dynamic "
              "geometry keeps the uploaded normals");
        return false;
    }

    for (uint32_t i = 0; i < VERTEX_PREPROCESS_BUFFER_COUNT; i++)
    {
        target.buffers[i] = buffers[i];
    }
    return true;
}

void RhiAccelStructs::DispatchVertexPreprocessPass(nvrhi::ICommandList *pCommandList,
                                                   nvrhi::IBindingSet *pTargetSet,
                                                   const ShVertPreprocessing &push,
                                                   bool includeStatic,
                                                   bool splitDynamicAndStatic)
{
    if (splitDynamicAndStatic)
    {
        nvrhi::ComputeState dynState;
        dynState.setPipeline(vertexPreprocessPipeline.Get());
        dynState.addBindingSet(vertexPreprocessUniformSet);
        dynState.addBindingSet(pTargetSet);
        pCommandList->setComputeState(dynState);
        pCommandList->setPushConstants(&push, sizeof(push));
        pCommandList->dispatch(push.tlasInstanceCount, VERTEX_PREPROCESS_DYNAMIC_CHUNKS, 1);

        nvrhi::ComputeState staticState;
        staticState.setPipeline(vertexPreprocessAllPipeline.Get());
        staticState.addBindingSet(vertexPreprocessUniformSet);
        staticState.addBindingSet(pTargetSet);
        pCommandList->setComputeState(staticState);
        pCommandList->setPushConstants(&push, sizeof(push));
        pCommandList->dispatch(push.tlasInstanceCount, VERTEX_PREPROCESS_DYNAMIC_CHUNKS, 1);
        return;
    }

    nvrhi::IComputePipeline *pipeline =
        (includeStatic && vertexPreprocessAllPipeline != nullptr)
            ? vertexPreprocessAllPipeline.Get()
            : vertexPreprocessPipeline.Get();

    nvrhi::ComputeState state;
    state.setPipeline(pipeline);
    state.addBindingSet(vertexPreprocessUniformSet);
    state.addBindingSet(pTargetSet);

    pCommandList->setComputeState(state);
    pCommandList->setPushConstants(&push, sizeof(push));
    pCommandList->dispatch(push.tlasInstanceCount, VERTEX_PREPROCESS_DYNAMIC_CHUNKS, 1);
}

namespace
{
bool IsValidVertexPreprocessUniform(nvrhi::IBuffer *pUniformBuffer,
                                    bool &warnedBadUniform,
                                    const RhiAccelStructs::PrintFunction &print)
{
    if (pUniformBuffer->getDesc().isConstantBuffer && !pUniformBuffer->getDesc().isVolatile)
    {
        return true;
    }
    if (!warnedBadUniform)
    {
        warnedBadUniform = true;
        print("Warning: RHI: the vertex preprocessing needs the global uniform as a static "
              "constant-buffer wrap, the dynamic geometry keeps the uploaded normals");
    }
    return false;
}

bool AllVertexPreprocessBuffersPresent(nvrhi::IBuffer *const buffers[], uint32_t count)
{
    for (uint32_t i = 0; i < count; i++)
    {
        if (buffers[i] == nullptr)
        {
            return false;
        }
    }
    return true;
}

uint32_t ComputeCollectorGenNormalsEnd(const std::shared_ptr<VertexCollector> &collector, bool enabled)
{
    return (enabled && collector != nullptr) ? collector->GetMaxIndexedGenNormalsVertexEnd() : 0u;
}
} // namespace

void RhiAccelStructs::RecordVertexPreprocessing(nvrhi::ICommandList *pCommandList,
                                                uint32_t frameIndex,
                                                nvrhi::IBuffer *pUniformBuffer,
                                                bool includeStatic)
{
    if (device == nullptr || pCommandList == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT ||
        vertexPreprocessPipeline == nullptr || vertexPreprocessCreationFailed || vertexDataCreationFailed ||
        asManager == nullptr)
    {
        return;
    }

    // The slot's push: the instance count and the dynamic-instance mask of its last BuildTopLevel.
    // No instance list (a disabled or all-culled frame) or no dynamic instance in it is nothing to
    // do unless includeStatic requested VERT_PREPROC_MODE_ALL on static geometry submission.
    const ShVertPreprocessing &push = vertexPreprocessPush[frameIndex];
    const bool hasDynamicInstance =
        (push.tlasInstanceIsDynamicBits[0] | push.tlasInstanceIsDynamicBits[1]) != 0;

    if (push.tlasInstanceCount == 0 || (!hasDynamicInstance && !includeStatic) || pUniformBuffer == nullptr)
    {
        return;
    }

    // Set 0: the frame's uniform, already written on this list by the caller (NvrhiFrameSkeleton
    // writes its patched CPU copy right before this call), so the per-instance geometry ranges the
    // pass reads describe this frame's instance list. The validation device requires
    // isConstantBuffer of a ConstantBuffer item and refuses a volatile one
    // (validation-device.cpp:1717-1730).
    if (!IsValidVertexPreprocessUniform(pUniformBuffer, warnedBadVertexPreprocessUniform, print))
    {
        return;
    }

    const uint32_t dynVerts =
        ComputeCollectorGenNormalsEnd(asManager->GetDynamicCollector(frameIndex), hasDynamicInstance);
    const uint32_t statVerts =
        ComputeCollectorGenNormalsEnd(asManager->GetStaticCollector(), includeStatic);
    if (!EnsureVertexNormalAccumBuffer(std::max(dynVerts, statVerts)))
    {
        return;
    }

    // The very buffers the TLAS describes and the traced passes read: the two vertex buffers and
    // the smooth-normal accumulator as UAVs, the index buffers and geometry records as SRVs.
    const VertexDataBuffers vertexData = GetVertexDataBuffers(frameIndex);

    nvrhi::IBuffer *const buffers[VERTEX_PREPROCESS_BUFFER_COUNT] =
    {
        vertexData.staticVertices,
        vertexData.dynamicVertices,
        vertexData.staticIndices,
        vertexData.dynamicIndices,
        vertexData.geometryInstances,
        vertexNormalAccumBuffer.Get(),
    };

    if (!AllVertexPreprocessBuffersPresent(buffers, VERTEX_PREPROCESS_BUFFER_COUNT) ||
        !EnsureVertexPreprocessUniformSet(pUniformBuffer) ||
        !EnsureVertexPreprocessTargetSet(frameIndex, buffers))
    {
        return;
    }

    // One mutually-exclusive dispatch per phase when both dynamic and static indexed normal
    // generation are active so dynamic slots never write g_staticVertices or race on
    // vertexNormalAccumBuffer.
    const bool splitDynamicAndStatic =
        includeStatic && hasDynamicInstance && dynVerts > 0u && statVerts > 0u &&
        vertexPreprocessAllPipeline != nullptr;
    DispatchVertexPreprocessPass(pCommandList, vertexPreprocessTargets[frameIndex].set.Get(),
                                 push, includeStatic, splitDynamicAndStatic);
}

void RhiAccelStructs::WarnUnresolvedFilter(uint32_t filter)
{
    if (warnedUnresolvedInstance || print == nullptr)
    {
        return;
    }

    warnedUnresolvedInstance = true;

    print(("Warning: RHI: " + MakeBlasDebugName(filter) +
           " has geometry but no RHI BLAS; its instances are missing from the top-level structure").c_str());
}

bool RhiAccelStructs::BuildParticleProxies(nvrhi::ICommandList *pCommandList,
                                           uint32_t frameIndex,
                                           const ParticleProxy *pProxies,
                                           uint32_t proxyCount)
{
    if (pProxies == nullptr || proxyCount == 0 || proxyCount > MAX_PARTICLE_PROXY_COUNT ||
        frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return false;
    }

    // The two buffers follow the module's vertex-data copy policy: CopyDest as the claimed initial
    // state so the frame's writeBuffer is transition-free, doubles up to the bound the proxy cap
    // gives, and a replaced handle goes through the retire queue. The AABB buffer additionally
    // carries the AS build-input flag the validation device requires.
    const auto ensureBuffer = [&](nvrhi::BufferHandle &buffer, uint64_t &capacity, uint64_t needed,
                                  uint32_t stride, bool buildInput, const char *kind) -> bool {
        if (buffer != nullptr && capacity >= needed)
        {
            return true;
        }

        const uint64_t maxCapacity = uint64_t(MAX_PARTICLE_PROXY_COUNT) * stride;
        uint64_t newCapacity = std::min(std::max(needed, capacity * 2), maxCapacity);

        nvrhi::BufferDesc desc;
        desc.byteSize = newCapacity;
        desc.structStride = stride;
        desc.isAccelStructBuildInput = buildInput;
        desc.initialState = nvrhi::ResourceStates::CopyDest;
        desc.keepInitialState = true;
        desc.debugName = std::string("RHI ") + kind + " slot " + std::to_string(frameIndex);

        nvrhi::BufferHandle created = device->createBuffer(desc);
        if (created == nullptr)
        {
            print(("Warning: RHI: failed to create the slot " + std::to_string(frameIndex) + " " +
                   kind + " buffer, the traced particle proxies are skipped").c_str());
            return false;
        }

        if (buffer != nullptr)
        {
            frameContext->Retire(std::move(buffer));
        }

        buffer = std::move(created);
        capacity = newCapacity;
        return true;
    };

    if (!ensureBuffer(particleProxyBuffer[frameIndex], particleProxyCapacity[frameIndex],
                      uint64_t(proxyCount) * sizeof(ParticleProxy), sizeof(ParticleProxy), false,
                      "particle proxy") ||
        !ensureBuffer(particleAabbBuffer[frameIndex], particleAabbCapacity[frameIndex],
                      uint64_t(proxyCount) * sizeof(ParticleAabb), sizeof(ParticleAabb), true,
                      "particle AABB"))
    {
        return false;
    }

    pCommandList->writeBuffer(particleProxyBuffer[frameIndex].Get(), pProxies,
                              size_t(proxyCount) * sizeof(ParticleProxy), 0);

    particleAabbScratch.resize(proxyCount);
    for (uint32_t i = 0; i < proxyCount; i++)
    {
        const ParticleProxy &proxy = pProxies[i];
        for (int c = 0; c < 3; c++)
        {
            particleAabbScratch[i].min[c] = proxy.center[c] - proxy.radius;
            particleAabbScratch[i].max[c] = proxy.center[c] + proxy.radius;
        }
    }

    pCommandList->writeBuffer(particleAabbBuffer[frameIndex].Get(), particleAabbScratch.data(),
                              particleAabbScratch.size() * sizeof(ParticleAabb), 0);

    // The structure is created once with room for the whole cap and only rebuilt afterwards, so a
    // frame that brings more (or fewer) sprites never pays for a create.
    if (particleBlas[frameIndex] == nullptr)
    {
        nvrhi::rt::GeometryAABBs boxes;
        boxes.setBuffer(particleAabbBuffer[frameIndex].Get()).setOffset(0)
             .setCount(MAX_PARTICLE_PROXY_COUNT).setStride(sizeof(ParticleAabb));

        nvrhi::rt::GeometryDesc geometry;
        geometry.setAABBs(boxes);
        geometry.setFlags(nvrhi::rt::GeometryFlags::None);

        nvrhi::rt::AccelStructDesc desc;
        desc.bottomLevelGeometries = { geometry };
        desc.setBuildFlags(DYNAMIC_BLAS_BUILD_FLAGS);
        desc.setDebugName("RHI particle proxies slot " + std::to_string(frameIndex));

        particleBlas[frameIndex] = device->createAccelStruct(desc);
        if (particleBlas[frameIndex] == nullptr)
        {
            print(("Warning: RHI: failed to create the slot " + std::to_string(frameIndex) +
                   " particle proxy BLAS, the traced particle proxies are skipped").c_str());
            return false;
        }
    }

    nvrhi::rt::GeometryAABBs boxes;
    boxes.setBuffer(particleAabbBuffer[frameIndex].Get()).setOffset(0)
         .setCount(proxyCount).setStride(sizeof(ParticleAabb));

    nvrhi::rt::GeometryDesc geometry;
    geometry.setAABBs(boxes);
    geometry.setFlags(nvrhi::rt::GeometryFlags::None);

    pCommandList->buildBottomLevelAccelStruct(particleBlas[frameIndex].Get(), &geometry, 1,
                                              DYNAMIC_BLAS_BUILD_FLAGS);
    return true;
}

void RhiAccelStructs::SetVolumetricSmokePuffs(const VolumetricSmokePuff *pPuffs, uint32_t count)
{
    pendingSmokePuffs = pPuffs;
    pendingSmokePuffCount = pPuffs != nullptr ? std::min(count, MAX_VOLUMETRIC_SMOKE_PUFFS) : 0u;
}

bool RhiAccelStructs::BuildVolumetricSmokeProxies(nvrhi::ICommandList *pCommandList,
                                                 uint32_t frameIndex,
                                                 const VolumetricSmokePuff *pPuffs,
                                                 uint32_t puffCount)
{
    if (pPuffs == nullptr || puffCount == 0 || puffCount > MAX_VOLUMETRIC_SMOKE_PUFFS ||
        frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return false;
    }

    const uint64_t needed = uint64_t(puffCount) * sizeof(ParticleAabb);
    if (smokeAabbBuffer[frameIndex] == nullptr || smokeAabbCapacity[frameIndex] < needed)
    {
        const uint64_t maxCapacity = uint64_t(MAX_VOLUMETRIC_SMOKE_PUFFS) * sizeof(ParticleAabb);
        const uint64_t newCapacity = std::min(std::max(needed, smokeAabbCapacity[frameIndex] * 2), maxCapacity);

        nvrhi::BufferDesc desc;
        desc.byteSize = newCapacity;
        desc.structStride = sizeof(ParticleAabb);
        desc.isAccelStructBuildInput = true;
        desc.initialState = nvrhi::ResourceStates::CopyDest;
        desc.keepInitialState = true;
        desc.debugName = "RHI volumetric smoke AABB slot " + std::to_string(frameIndex);

        nvrhi::BufferHandle created = device->createBuffer(desc);
        if (created == nullptr)
        {
            print("Warning: RHI: failed to create volumetric smoke AABB buffer");
            return false;
        }
        if (smokeAabbBuffer[frameIndex] != nullptr)
        {
            frameContext->Retire(std::move(smokeAabbBuffer[frameIndex]));
        }
        smokeAabbBuffer[frameIndex] = std::move(created);
        smokeAabbCapacity[frameIndex] = newCapacity;
    }

    smokeAabbScratch.resize(puffCount);
    for (uint32_t i = 0; i < puffCount; i++)
    {
        const VolumetricSmokePuff &puff = pPuffs[i];
        const float r = std::max(puff.centerRadius[3], 0.0f);
        for (int c = 0; c < 3; c++)
        {
            smokeAabbScratch[i].min[c] = puff.centerRadius[c] - r;
            smokeAabbScratch[i].max[c] = puff.centerRadius[c] + r;
        }
    }

    pCommandList->writeBuffer(smokeAabbBuffer[frameIndex].Get(), smokeAabbScratch.data(),
                              smokeAabbScratch.size() * sizeof(ParticleAabb), 0);

    if (smokeBlas[frameIndex] == nullptr)
    {
        nvrhi::rt::GeometryAABBs boxes;
        boxes.setBuffer(smokeAabbBuffer[frameIndex].Get()).setOffset(0)
             .setCount(MAX_VOLUMETRIC_SMOKE_PUFFS).setStride(sizeof(ParticleAabb));

        nvrhi::rt::GeometryDesc geometry;
        geometry.setAABBs(boxes);
        geometry.setFlags(nvrhi::rt::GeometryFlags::None);

        nvrhi::rt::AccelStructDesc desc;
        desc.bottomLevelGeometries = { geometry };
        desc.setBuildFlags(DYNAMIC_BLAS_BUILD_FLAGS);
        desc.setDebugName("RHI volumetric smoke slot " + std::to_string(frameIndex));

        smokeBlas[frameIndex] = device->createAccelStruct(desc);
        if (smokeBlas[frameIndex] == nullptr)
        {
            print("Warning: RHI: failed to create volumetric smoke BLAS");
            return false;
        }
    }

    nvrhi::rt::GeometryAABBs boxes;
    boxes.setBuffer(smokeAabbBuffer[frameIndex].Get()).setOffset(0)
         .setCount(puffCount).setStride(sizeof(ParticleAabb));

    nvrhi::rt::GeometryDesc geometry;
    geometry.setAABBs(boxes);
    geometry.setFlags(nvrhi::rt::GeometryFlags::None);

    pCommandList->buildBottomLevelAccelStruct(smokeBlas[frameIndex].Get(), &geometry, 1,
                                              DYNAMIC_BLAS_BUILD_FLAGS);
    return true;
}

void RhiAccelStructs::AppendBuiltVolumetricSmokeInstance(uint32_t frameIndex,
                                                           std::vector<nvrhi::rt::InstanceDesc> &instances)
{
    if (instances.size() >= MAX_TLAS_INSTANCES || smokeBlas[frameIndex] == nullptr)
    {
        return;
    }

    nvrhi::rt::InstanceDesc instance;
    instance.setBLAS(smokeBlas[frameIndex].Get());
    instance.setInstanceMask(INSTANCE_MASK_PARTICLE);
    instance.setInstanceID(SMOKE_TLAS_INSTANCE_ID);
    instance.setInstanceContributionToHitGroupIndex(0);
    instance.setFlags(nvrhi::rt::InstanceFlags::None);
    instances.push_back(instance);

    instanceGeomInfo[instances.size() - 1] = InstanceGeomInfo{};
    smokeProxyActive[frameIndex] = true;
}

void RhiAccelStructs::TryAppendVolumetricSmokeInstance(
    nvrhi::ICommandList *pCommandList,
    uint32_t frameIndex,
    bool disableRayTracedGeometry,
    std::vector<nvrhi::rt::InstanceDesc> &instances)
{
    smokeProxyActive[frameIndex] = false;
    const VolumetricSmokePuff *const pPuffs = pendingSmokePuffs;
    const uint32_t puffCount = pendingSmokePuffCount;
    pendingSmokePuffs = nullptr;
    pendingSmokePuffCount = 0;

    if (disableRayTracedGeometry || pPuffs == nullptr || puffCount == 0 ||
        instances.size() >= MAX_TLAS_INSTANCES ||
        !BuildVolumetricSmokeProxies(pCommandList, frameIndex, pPuffs, puffCount))
    {
        return;
    }

    AppendBuiltVolumetricSmokeInstance(frameIndex, instances);
}

bool RhiAccelStructs::ShouldKeepInstancedDraw(uint32_t filterFlags,
                                              const QrTransform &transform,
                                              const CachedInstancedBlas &cached) const
{
    if (!cached.boundsValid ||
        IsFirstPersonFilter(filterFlags) ||
        (filterFlags & VertexCollectorFilterTypeFlagBits::PV_WORLD_2) != 0u)
    {
        return true;
    }

    if (pZoneGraph != nullptr && frameZoneState.cullDynamicActive)
    {
        float worldMin[3] = {};
        float worldMax[3] = {};
        if (!TransformLocalAabbToWorld(transform, cached.localMin, cached.localMax, worldMin, worldMax))
        {
            return true;
        }
        return pZoneGraph->IsWorldAabbVisible(
            frameZoneState, worldMin, worldMax, frameZoneState.activeGeomZones, true);
    }

    if (!visibilityChunkGraph.IsCullingActive() ||
        !hasLastVisibilityCamera ||
        lastVisibilityStaticGeneration != staticGeneration)
    {
        return true;
    }

    float worldMin[3] = {};
    float worldMax[3] = {};
    if (!TransformLocalAabbToWorld(transform, cached.localMin, cached.localMax, worldMin, worldMax))
    {
        return true;
    }
    if (PointToAabbDistanceSq(lastCameraPos, worldMin, worldMax) <= kInstancedNearKeepDistSq ||
        lastFrustum.IntersectsAabb(worldMin, worldMax, kFrustumDrawPadMeters))
    {
        return true;
    }

    const VisibilityChunkSnapshot snap = visibilityChunkGraph.GetSnapshot();
    if (snap.chunks == nullptr)
    {
        return true;
    }
    for (uint32_t c = 0u; c < snap.chunkCount; c++)
    {
        if (snap.activeMask.Test(c) &&
            AabbsOverlap(worldMin, worldMax, snap.chunks[c].aabbMin, snap.chunks[c].aabbMax))
        {
            return true;
        }
    }
    return false;
}

void RhiAccelStructs::RegisterChunkedStaticPreprocessSlots()
{
    preprocessSlotCount = filterInstanceCount;
    for (const ChunkedFilterLayout &layout : chunkOrderByFilter)
    {
        if (!layout.isChunked || layout.nonLiquidCount == 0u)
        {
            continue;
        }
        if (preprocessSlotCount >= MAX_TLAS_INSTANCES)
        {
            if (!warnedInstanceOverflow)
            {
                warnedInstanceOverflow = true;
                print("Warning: RHI: preprocess slot count exceeded MAX_TLAS_INSTANCES for chunked static filters");
            }
            break;
        }
        InstanceGeomInfo meta = {};
        meta.offset = static_cast<int32_t>(layout.bucketOffset);
        meta.count = static_cast<int32_t>(layout.nonLiquidCount);
        meta.filterId = layout.filterId;
        meta.filter = layout.filter;
        meta.isStatic = true;
        meta.isChunkedStatic = true;
        instanceGeomInfo[preprocessSlotCount++] = meta;
    }
}

void RhiAccelStructs::AppendStaticChunkInstances(uint32_t frameIndex,
                                                 uint32_t rayCullMaskWorld,
                                                 bool allowGeometryWithSkyFlag,
                                                 bool disableRayTracedGeometry,
                                                 std::vector<nvrhi::rt::InstanceDesc> &instances)
{
    frameCulledStaticChunkCount = 0u;
    if (frameIndex < MAX_FRAMES_IN_FLIGHT)
    {
        secondaryFarChunkSplitActive[frameIndex] = false;
    }
    if (disableRayTracedGeometry || staticChunkBlas.empty())
    {
        return;
    }

    const bool zoneCullStatic =
        pZoneGraph != nullptr && frameZoneState.cullStaticActive && !frameZoneState.failSafeAllActive;

    const bool sceneHasWorld1 =
        staticNonMovableFeatures.hasWorld1 || staticMovableFeatures.hasWorld1 ||
        (frameIndex < MAX_FRAMES_IN_FLIGHT && dynamicFeatures[frameIndex].hasWorld1);
    const VisibilityChunkDesc *chunks = visibilityChunkGraph.GetChunks();
    const uint32_t chunkCount = visibilityChunkGraph.GetChunkCount();
    const bool splitActive =
        !sceneHasWorld1 &&
        visibilityChunkGraph.IsCullingActive() &&
        hasLastVisibilityCamera &&
        lastVisibilityStaticGeneration == staticGeneration &&
        chunks != nullptr && chunkCount > 0u &&
        (rayCullMaskWorld & INSTANCE_MASK_WORLD_0) != 0u;
    if (frameIndex < MAX_FRAMES_IN_FLIGHT)
    {
        secondaryFarChunkSplitActive[frameIndex] = splitActive;
    }
    const float farDist = (performanceTier >= 1u) ? 48.0f : 64.0f;
    const float farDistSq = farDist * farDist;

    VkAccelerationStructureInstanceKHR cachedTemplates[MAX_TOP_LEVEL_INSTANCE_COUNT] = {};
    uint8_t templateState[MAX_TOP_LEVEL_INSTANCE_COUNT] = {}; // 0 = unknown, 1 = keep, 2 = skip

    for (const StaticChunkBlas &chunk : staticChunkBlas)
    {
        if (chunk.handle == nullptr || chunk.filterId >= MAX_TOP_LEVEL_INSTANCE_COUNT)
        {
            continue;
        }
        if (zoneCullStatic && chunk.hasZoneAssignment &&
            !chunk.zoneAlwaysActive && !chunk.zoneIds.empty())
        {
            bool anyActive = false;
            for (uint32_t z : chunk.zoneIds)
            {
                if (frameZoneState.activeGeomZones.Test(z))
                {
                    anyActive = true;
                    break;
                }
            }
            if (!anyActive)
            {
                ++frameCulledStaticChunkCount;
                continue;
            }
        }
        if (instances.size() >= MAX_TOTAL_TLAS_INSTANCES)
        {
            if (!warnedInstanceOverflow)
            {
                warnedInstanceOverflow = true;
                print("Warning: RHI: TLAS chunk instance count exceeded MAX_TOTAL_TLAS_INSTANCES; clamping");
            }
            break;
        }

        if (templateState[chunk.filterId] == 0u)
        {
            const bool ok = ASManager::GetTLASInstanceForFilter(
                chunk.filter, rayCullMaskWorld, allowGeometryWithSkyFlag, cachedTemplates[chunk.filterId]);
            templateState[chunk.filterId] = ok ? 1u : 2u;
        }
        if (templateState[chunk.filterId] != 1u)
        {
            continue;
        }

        const VkAccelerationStructureInstanceKHR &templateInst = cachedTemplates[chunk.filterId];
        nvrhi::rt::InstanceDesc inst;
        std::memcpy(inst.transform, &templateInst.transform, sizeof(inst.transform));
        const uint32_t baseFlags =
            (templateInst.instanceCustomIndex & uint32_t(INSTANCE_CUSTOM_INDEX_FLAGS_MASK)) &
            ~uint32_t(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC);
        inst.instanceID = baseFlags |
                          uint32_t(INSTANCE_CUSTOM_INDEX_FLAG_STATIC_CHUNK) |
                          ((chunk.globalGeomBase & uint32_t(INSTANCE_CUSTOM_INDEX_STATIC_CHUNK_MASK))
                           << uint32_t(INSTANCE_CUSTOM_INDEX_STATIC_CHUNK_SHIFT));
        inst.instanceMask = templateInst.mask;
        if (splitActive &&
            (chunk.filter & uint32_t(VertexCollectorFilterTypeFlagBits::PV_WORLD_0)) != 0u &&
            (chunk.filter & uint32_t(VertexCollectorFilterTypeFlagBits::PT_REFRACT)) == 0u &&
            inst.instanceMask == INSTANCE_MASK_WORLD_0 &&
            chunk.chunkId < chunkCount &&
            PointToAabbDistanceSq(lastCameraPos, chunks[chunk.chunkId].aabbMin, chunks[chunk.chunkId].aabbMax) > farDistSq)
        {
            inst.instanceMask = INSTANCE_MASK_WORLD_1;
        }
        inst.instanceContributionToHitGroupIndex = templateInst.instanceShaderBindingTableRecordOffset;
        inst.flags = static_cast<nvrhi::rt::InstanceFlags>(templateInst.flags);
        if (ShouldDropForceNoOpaqueForOmm(chunk.filter, chunk.hasAttachedOmm))
        {
            inst.flags = static_cast<nvrhi::rt::InstanceFlags>(
                static_cast<uint32_t>(inst.flags) &
                ~static_cast<uint32_t>(nvrhi::rt::InstanceFlags::ForceNonOpaque));
        }
        inst.setBLAS(chunk.handle.Get());
        instances.push_back(inst);
        hasGlassInstances |= (chunk.filter & uint32_t(VertexCollectorFilterTypeFlagBits::PT_GLASS)) ==
                             uint32_t(VertexCollectorFilterTypeFlagBits::PT_GLASS);
    }
}

void RhiAccelStructs::AppendSingleInstancedTlasInstance(const InstancedDrawAppendContext &ctx,
                                                        uint32_t filterFlags,
                                                        uint32_t slotIndex,
                                                        const QrTransform &transform,
                                                        const CachedInstancedBlas &cached,
                                                        std::vector<nvrhi::rt::InstanceDesc> &instances)
{
    if (!ShouldKeepInstancedDraw(filterFlags, transform, cached))
    {
        frameCulledInstancedDrawCount++;
        return;
    }

    VkAccelerationStructureInstanceKHR templateInst = {};
    if (!ASManager::GetTLASInstanceForFilter(filterFlags, ctx.rayCullMaskWorld,
                                             ctx.allowGeometryWithSkyFlag, templateInst))
    {
        return;
    }

    nvrhi::rt::InstanceDesc inst;
    static_assert(sizeof(inst.transform) == sizeof(transform));
    std::memcpy(inst.transform, &transform, sizeof(inst.transform));

    const uint32_t baseFlags =
        (templateInst.instanceCustomIndex & uint32_t(INSTANCE_CUSTOM_INDEX_FLAGS_MASK)) &
        ~uint32_t(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC);
    inst.instanceID = baseFlags |
                      uint32_t(INSTANCE_CUSTOM_INDEX_FLAG_DIRECT_GEOM) |
                      ((slotIndex & uint32_t(INSTANCE_CUSTOM_INDEX_GEOM_MASK))
                       << uint32_t(INSTANCE_CUSTOM_INDEX_GEOM_SHIFT));
    inst.instanceMask = templateInst.mask;
    inst.instanceContributionToHitGroupIndex = templateInst.instanceShaderBindingTableRecordOffset;
    inst.flags = static_cast<nvrhi::rt::InstanceFlags>(templateInst.flags);
    inst.setBLAS(cached.handle.Get());
    instances.push_back(inst);
    frameInstancedInstanceCount++;
    hasGlassInstances |= (filterFlags & uint32_t(VertexCollectorFilterTypeFlagBits::PT_GLASS)) ==
                         uint32_t(VertexCollectorFilterTypeFlagBits::PT_GLASS);
    AccumulateFilterFlags(filterFlags, instancedFeatures[ctx.frameIndex]);
    const uint32_t recordIndex = INSTANCED_GEOM_OFFSET + slotIndex;
    if (ctx.stagingRecords != nullptr && recordIndex < ctx.stagingCapacity)
    {
        AccumulateGeomFlags(ctx.stagingRecords[recordIndex].flags, instancedFeatures[ctx.frameIndex]);
    }
    const bool isRefractMask = (inst.instanceMask & INSTANCE_MASK_REFRACT) != 0u;
    hasRefractInstances |= isRefractMask;
    hasLiquidInstances |= isRefractMask && ((inst.instanceMask & INSTANCE_MASK_GLASS) == 0u);
    hasDynamicRefractInstances |= isRefractMask;
    hasDynamicLiquidInstances |= isRefractMask && ((inst.instanceMask & INSTANCE_MASK_GLASS) == 0u);
}

void RhiAccelStructs::AppendInstancedTlasInstances(uint32_t frameIndex,
                                                   uint32_t rayCullMaskWorld,
                                                   bool allowGeometryWithSkyFlag,
                                                   bool disableRayTracedGeometry,
                                                   std::vector<nvrhi::rt::InstanceDesc> &instances)
{
    instancedFeatures[frameIndex] = {};
    frameCulledInstancedDrawCount = 0u;
    if (disableRayTracedGeometry || asManager == nullptr)
    {
        return;
    }

    const StagingRecordView staging = MakeStagingRecordView(asManager->GetGeomInfoManager().get(), frameIndex);
    const InstancedDrawAppendContext ctx = {
        frameIndex, rayCullMaskWorld, allowGeometryWithSkyFlag, staging.records, staging.capacity
    };

    for (const ASManager::InstancedFrameDraw &draw : asManager->GetInstancedFrameDraws(frameIndex))
    {
        if (instances.size() >= MAX_TOTAL_TLAS_INSTANCES)
        {
            if (!warnedInstanceOverflow)
            {
                warnedInstanceOverflow = true;
                print("Warning: RHI: TLAS instanced draw count exceeded MAX_TOTAL_TLAS_INSTANCES; clamping");
            }
            break;
        }

        const auto blasIt = instancedBlas.find(draw.meshKey);
        if (blasIt == instancedBlas.end() || blasIt->second.handle == nullptr)
        {
            continue;
        }

        AppendSingleInstancedTlasInstance(ctx, draw.filterFlags, draw.slotIndex,
                                           draw.transform, blasIt->second, instances);
    }
}

void RhiAccelStructs::AppendBuiltParticleProxyInstance(uint32_t frameIndex,
                                                         std::vector<nvrhi::rt::InstanceDesc> &instances)
{
    if (instances.size() >= MAX_TLAS_INSTANCES || particleBlas[frameIndex] == nullptr)
    {
        return;
    }

    nvrhi::rt::InstanceDesc instance;
    instance.setBLAS(particleBlas[frameIndex].Get());
    instance.setInstanceMask(INSTANCE_MASK_PARTICLE);
    instance.setInstanceID(0);
    instance.setInstanceContributionToHitGroupIndex(0);
    instance.setFlags(nvrhi::rt::InstanceFlags::None);
    instances.push_back(instance);

    instanceGeomInfo[instances.size() - 1] = InstanceGeomInfo{};
    particleProxyActive[frameIndex] = true;
}

void RhiAccelStructs::TryAppendParticleProxyInstance(nvrhi::ICommandList *pCommandList,
                                                     uint32_t frameIndex,
                                                     bool disableRayTracedGeometry,
                                                     const ParticleProxy *pParticleProxies,
                                                     uint32_t particleProxyCount,
                                                     std::vector<nvrhi::rt::InstanceDesc> &instances)
{
    if (disableRayTracedGeometry || pParticleProxies == nullptr || particleProxyCount == 0 ||
        instances.size() >= MAX_TLAS_INSTANCES ||
        !BuildParticleProxies(pCommandList, frameIndex, pParticleProxies, particleProxyCount))
    {
        return;
    }

    AppendBuiltParticleProxyInstance(frameIndex, instances);
}

void RhiAccelStructs::BuildOrGrowTopLevelAccelStruct(nvrhi::ICommandList *pCommandList,
                                                     uint32_t frameIndex,
                                                     const std::vector<nvrhi::rt::InstanceDesc> &instances,
                                                     uint32_t reserveHeadroom)
{
    if (instances.empty())
    {
        return;
    }

    const uint32_t instanceCount = static_cast<uint32_t>(instances.size());
    const uint32_t requiredCapacity = std::min<uint32_t>(instanceCount + reserveHeadroom, MAX_TOTAL_TLAS_INSTANCES);
    if (topLevel[frameIndex] == nullptr || topLevelCapacity[frameIndex] < requiredCapacity)
    {
        const bool replacingTlas = (topLevel[frameIndex] != nullptr);
        uint32_t capacity = 1024u;
        while (capacity < requiredCapacity && capacity < MAX_TOTAL_TLAS_INSTANCES)
        {
            capacity <<= 1u;
        }
        capacity = std::min(capacity, MAX_TOTAL_TLAS_INSTANCES);

        nvrhi::rt::AccelStructDesc desc;
        desc.setTopLevelMaxInstances(capacity);
        desc.setBuildFlags(TOP_LEVEL_BUILD_FLAGS);
        desc.setDebugName("RHI TLAS slot " + std::to_string(frameIndex));

        nvrhi::rt::AccelStructHandle handle = device->createAccelStruct(desc);
        if (handle == nullptr)
        {
            print("Warning: RHI: failed to create the top-level acceleration structure");
        }
        else
        {
            if (replacingTlas)
            {
                frameContext->Retire(std::move(topLevel[frameIndex]));
                frameTlasRecreations++;
            }

            topLevel[frameIndex] = std::move(handle);
            topLevelCapacity[frameIndex] = capacity;
        }
    }

    if (topLevel[frameIndex] != nullptr)
    {
        // The instances were synthesized on the CPU this frame (their references are this
        // module's BLAS handles), so NVRHI copies the array into its own upload buffer and the
        // TLAS of frame N describes frame N - no engine instance buffer, no one-frame lag, no
        // warm-up.
        pCommandList->buildTopLevelAccelStruct(topLevel[frameIndex].Get(), instances.data(),
                                               instances.size(), TOP_LEVEL_BUILD_FLAGS);
    }
}

void RhiAccelStructs::FinalizeTopLevelBuild(nvrhi::ICommandList *pCommandList,
                                            uint32_t frameIndex,
                                            uint32_t rayCullMaskWorld,
                                            bool allowGeometryWithSkyFlag,
                                            bool disableRayTracedGeometry,
                                            std::vector<nvrhi::rt::InstanceDesc> &instances,
                                            bool summaryDue)
{
    if (instances.size() > MAX_TLAS_INSTANCES)
    {
        if (!warnedInstanceOverflow)
        {
            warnedInstanceOverflow = true;
            print(("Warning: RHI: the instance synthesis produced " + std::to_string(instances.size()) +
                   " instances, more than the " + std::to_string(MAX_TLAS_INSTANCES) +
                   " the engine's filter grid can contribute; the build is clamped").c_str());
        }

        instances.resize(MAX_TLAS_INSTANCES);
    }

    filterInstanceCount = static_cast<uint32_t>(instances.size());
    RegisterChunkedStaticPreprocessSlots();

    const size_t chunkStartIdx = instances.size();
    AppendStaticChunkInstances(frameIndex, rayCullMaskWorld, allowGeometryWithSkyFlag,
                               disableRayTracedGeometry, instances);
    const size_t chunkEndIdx = instances.size();
    AppendInstancedTlasInstances(frameIndex, rayCullMaskWorld, allowGeometryWithSkyFlag,
                                 disableRayTracedGeometry, instances);
    UpdateCombinedSceneFeatures(frameIndex);
    if (frameIndex < MAX_FRAMES_IN_FLIGHT &&
        secondaryFarChunkSplitActive[frameIndex] &&
        instancedFeatures[frameIndex].hasWorld1)
    {
        for (size_t i = chunkStartIdx; i < chunkEndIdx; i++)
        {
            if (instances[i].instanceMask == INSTANCE_MASK_WORLD_1)
            {
                instances[i].instanceMask = INSTANCE_MASK_WORLD_0;
            }
        }
        secondaryFarChunkSplitActive[frameIndex] = false;
    }
    TryAppendPendingGpuParticleInstance(pCommandList, frameIndex, disableRayTracedGeometry, instances);

    tlasInstanceCount = static_cast<uint32_t>(instances.size());

    vertexPreprocessPush[frameIndex].tlasInstanceCount = preprocessSlotCount;

    RecordVertexDataCopies(pCommandList, frameIndex);

    BuildOrGrowTopLevelAccelStruct(pCommandList, frameIndex, instances, 1u);
    lastTlasInstances[frameIndex] = instances;

    if (summaryDue)
    {
        PrintSummary();
    }
}

bool RhiAccelStructs::PrepareDynamicTopLevelStage(nvrhi::ICommandList *pCommandList,
                                                   const TopLevelDynamicInputs &inputs)
{
    if (device == nullptr || pCommandList == nullptr || inputs.frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return false;
    }

    const uint32_t frameIndex = inputs.frameIndex;
    preparedDynamicReady[frameIndex] = false;
    preparedParticleReady[frameIndex] = false;
    preparedSmokeReady[frameIndex] = false;

    dynamicBlasCount = 0;
    dynamicActiveFilterCount = 0;
    dynamicGeometryCount = 0;
    dynamicVertexCount = 0;
    dynamicPrimitiveCount = 0;
    dynamicCopyBytes = 0;

    if (!inputs.disableRayTracedGeometry && !inputs.disableDynCollector && asManager != nullptr)
    {
        PrepareDynamicSlotBlas(pCommandList, inputs);
        preparedDynamicReady[frameIndex] = true;
    }

    if (!inputs.disableRayTracedGeometry && inputs.pParticleProxies != nullptr && inputs.particleProxyCount > 0)
    {
        preparedParticleReady[frameIndex] = BuildParticleProxies(
            pCommandList, frameIndex, inputs.pParticleProxies, inputs.particleProxyCount);
    }

    if (!inputs.disableRayTracedGeometry && inputs.pSmokePuffs != nullptr && inputs.smokePuffCount > 0)
    {
        const uint32_t clampedPuffs = std::min(inputs.smokePuffCount, MAX_VOLUMETRIC_SMOKE_PUFFS);
        preparedSmokeReady[frameIndex] = BuildVolumetricSmokeProxies(
            pCommandList, frameIndex, inputs.pSmokePuffs, clampedPuffs);
    }

    return true;
}

void RhiAccelStructs::ResetDynamicPrepareState(uint32_t frameIndex)
{
    preparedDynamicReady[frameIndex] = false;
    preparedParticleReady[frameIndex] = false;
    preparedSmokeReady[frameIndex] = false;
    dynamicBlasCount = 0;
    dynamicActiveFilterCount = 0;
    dynamicGeometryCount = 0;
    dynamicVertexCount = 0;
    dynamicPrimitiveCount = 0;
    dynamicCopyBytes = 0;
    dynamicFeatures[frameIndex] = {};
    for (DynamicBlas &blas : dynamicBlas[frameIndex])
    {
        blas.active = false;
    }
}

bool RhiAccelStructs::PrepareDynamicCopyStage(nvrhi::ICommandList *pCommandList,
                                              const TopLevelDynamicInputs &inputs,
                                              DynamicCopyStageInfo &outInfo)
{
    outInfo = {};
    if (inputs.disableRayTracedGeometry || inputs.disableDynCollector ||
        dynamicCreationFailed || asManager == nullptr)
    {
        return false;
    }
    const uint32_t frameIndex = inputs.frameIndex;
    const std::shared_ptr<VertexCollector> &collector = asManager->GetDynamicCollector(frameIndex);
    if (collector == nullptr)
    {
        return false;
    }

    DynamicCopies &copies = dynamicCopies[frameIndex];
    copies.vertexBytes = 0;
    copies.indexBytes = 0;

    outInfo.collector = collector.get();
    outInfo.vertexBufferAddress = collector->GetVertexBufferAddress();
    outInfo.indexBufferAddress = collector->GetIndexBufferAddress();
    outInfo.transformsBufferAddress = collector->GetTransformsBufferAddress();
    outInfo.transforms = collector->GetTransformsStaging();

    if (!HasValidCollectorAddresses(outInfo.vertexBufferAddress, outInfo.indexBufferAddress,
                                    outInfo.transformsBufferAddress, outInfo.transforms))
    {
        dynamicCreationFailed = true;
        print("Warning: RHI: the engine's dynamic geometry buffers have no device address, no "
              "dynamic BLAS is built");
        return false;
    }

    return CopyDynamicPrefixBuffers(pCommandList, frameIndex, *collector, copies);
}

uint32_t RhiAccelStructs::GatherDynamicBucketPreps(
    uint32_t frameIndex,
    const DynamicFilterBuildContext &ctx,
    std::array<DynamicBucketPrep, kMaxPreparedDynamicBuckets> &outPreps)
{
    if (dynamicBlas[frameIndex].capacity() < MAX_DYNAMIC_FILTER_COUNTERS)
    {
        dynamicBlas[frameIndex].reserve(MAX_DYNAMIC_FILTER_COUNTERS);
    }

    uint32_t outCount = 0u;
    VertexCollectorFilterTypeFlags_IterateOverFlags(
        [&](VertexCollectorFilterTypeFlags filter)
        {
            if (!(filter & VertexCollectorFilterTypeFlagBits::CF_DYNAMIC) || outCount >= outPreps.size())
            {
                return;
            }
            const auto &geoms = ctx.collector.GetASGeometries(filter);
            const auto &ranges = ctx.collector.GetASBuildRangeInfos(filter);
            assert(geoms.size() == ranges.size());
            if (geoms.empty() || geoms.size() != ranges.size())
            {
                return;
            }
            VkAccelerationStructureInstanceKHR record = {};
            if (!ASManager::GetTLASInstanceForFilter(
                    filter, ctx.rayCullMaskWorld, ctx.allowGeometryWithSkyFlag, record))
            {
                return;
            }

            DynamicBucketPrep &prep = outPreps[outCount++];
            prep.filter = filter;
            prep.blas = FindOrCreateDynamicBlas(frameIndex, filter);
            prep.geoms = &geoms;
            prep.ranges = &ranges;
        });
    return outCount;
}

void RhiAccelStructs::PrepareDynamicBucketCpu(DynamicBucketPrep &prep,
                                              const DynamicParallelPrepContext &prepCtx)
{
    if (prep.blas == nullptr || prep.geoms == nullptr || prep.ranges == nullptr ||
        prepCtx.buildCtx == nullptr)
    {
        return;
    }

    prep.listPrimitives = PopulateDynamicBlasGeometry(
        *prep.blas, *prep.geoms, *prep.ranges, *prepCtx.buildCtx);
    if (prep.listPrimitives == 0u)
    {
        return;
    }

    AccumulateBucketCounts(*prep.geoms, *prep.ranges, prep.blas->keptMaskScratch,
                           prep.vertexCount, prep.primitiveCount);
    const StagingRecordView staging{ prepCtx.stagingRecords, prepCtx.stagingCapacity };
    AccumulateDynamicFilterFeatures(prepCtx.buildCtx->collector,
                                    static_cast<VertexCollectorFilterTypeFlags>(prep.filter),
                                    prep.blas->keptMaskScratch, staging, prep);
}

void RhiAccelStructs::ExecuteDynamicBucketsParallel(RhiCommandRecorder *pRecorder,
                                                    DynamicBucketPrep *preps,
                                                    uint32_t prepCount,
                                                    const DynamicParallelPrepContext &prepCtx)
{
    if (preps == nullptr || prepCount == 0u)
    {
        return;
    }
    if (pRecorder != nullptr && prepCount > 1u)
    {
        pRecorder->ParallelFor(prepCount, 1u, [this, preps, &prepCtx](uint32_t begin, uint32_t end) {
            for (uint32_t i = begin; i < end; ++i)
            {
                PrepareDynamicBucketCpu(preps[i], prepCtx);
            }
        });
        return;
    }
    for (uint32_t i = 0u; i < prepCount; ++i)
    {
        PrepareDynamicBucketCpu(preps[i], prepCtx);
    }
}

nvrhi::rt::AccelStructBuildFlags RhiAccelStructs::SelectDynamicBuildFlagsAndCommitId(
    bool createdThisFrame,
    DynamicBlas &blas) const
{
    nvrhi::rt::AccelStructBuildFlags buildFlags = DYNAMIC_BLAS_BUILD_FLAGS;
    const bool canUpdate =
        shapeRefit && !createdThisFrame && !blas.lastBuildId.empty() &&
        blas.lastBuildId == blas.buildIdScratch;
    if (canUpdate)
    {
        buildFlags = buildFlags | nvrhi::rt::AccelStructBuildFlags::PerformUpdate;
    }
    if (shapeRefit)
    {
        blas.lastBuildId.swap(blas.buildIdScratch);
    }
    else
    {
        blas.lastBuildId.clear();
    }
    return buildFlags;
}

void RhiAccelStructs::AddDynamicBuiltCounters(const DynamicBlas &blas,
                                              uint64_t vertexCount,
                                              uint64_t primitiveCount)
{
    dynamicFrameBuilds++;
    DynamicFilterCounters &builtCounters = FilterCountersFor(blas.filter);
    builtCounters.builds++;
    builtCounters.geometryCount = uint32_t(blas.geometries.size());
    dynamicBlasCount++;
    dynamicGeometryCount += uint32_t(blas.geometries.size());
    dynamicVertexCount += vertexCount;
    dynamicPrimitiveCount += primitiveCount;
}

bool RhiAccelStructs::FinalizePreparedDynamicBucket(const DynamicBucketPrep &prep,
                                                    uint32_t frameIndex,
                                                    PreparedDynamicBatch &outBatch)
{
    if (prep.listPrimitives == 0u || prep.blas == nullptr)
    {
        return true;
    }

    DynamicBlas &blas = *prep.blas;
    dynamicActiveFilterCount++;

    bool createdThisFrame = false;
    if (!EnsureDynamicBlasReady(blas, blas.shapeScratch, prep.listPrimitives, createdThisFrame))
    {
        return false;
    }

    blas.active = true;
    const nvrhi::rt::AccelStructBuildFlags buildFlags =
        SelectDynamicBuildFlagsAndCommitId(createdThisFrame, blas);
    AddDynamicBuiltCounters(blas, prep.vertexCount, prep.primitiveCount);
    const SceneFeatureFlags bucketFlags{
        prep.hasReflRefr, prep.hasGlass, prep.hasWaterOrAcid, prep.hasPortal, prep.hasWorld1
    };
    MergeSceneFlags(dynamicFeatures[frameIndex], bucketFlags);

    if (outBatch.count < outBatch.entries.size())
    {
        outBatch.entries[outBatch.count++] = {
            blas.handle.Get(), blas.geometries.data(), uint32_t(blas.geometries.size()), buildFlags
        };
    }
    return true;
}

bool RhiAccelStructs::PrepareDynamicBlasParallel(nvrhi::ICommandList *pPrefixCommandList,
                                                 const TopLevelDynamicInputs &inputs,
                                                 RhiCommandRecorder *pRecorder,
                                                 PreparedDynamicBatch &outBatch)
{
    static_assert(kMaxPreparedDynamicBuckets >= MAX_DYNAMIC_FILTER_COUNTERS,
                  "PreparedDynamicBatch must hold every CF_DYNAMIC filter bucket");
    outBatch = {};
    if (device == nullptr || pPrefixCommandList == nullptr || inputs.frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return false;
    }

    const uint32_t frameIndex = inputs.frameIndex;
    ResetDynamicPrepareState(frameIndex);

    DynamicCopyStageInfo copyInfo;
    if (!PrepareDynamicCopyStage(pPrefixCommandList, inputs, copyInfo))
    {
        return true;
    }

    const DynamicFilterBuildContext ctx{
        *copyInfo.collector, dynamicCopies[frameIndex], copyInfo.vertexBufferAddress,
        copyInfo.indexBufferAddress, copyInfo.transformsBufferAddress, copyInfo.transforms,
        inputs.rayCullMaskWorld, inputs.allowGeometryWithSkyFlag
    };
    std::array<DynamicBucketPrep, kMaxPreparedDynamicBuckets> preps = {};
    const uint32_t prepCount = GatherDynamicBucketPreps(frameIndex, ctx, preps);

    const StagingRecordView staging =
        MakeStagingRecordView(asManager->GetGeomInfoManager().get(), frameIndex);
    const DynamicParallelPrepContext prepCtx{ &ctx, staging.records, staging.capacity };
    ExecuteDynamicBucketsParallel(pRecorder, preps.data(), prepCount, prepCtx);

    for (uint32_t i = 0u; i < prepCount; ++i)
    {
        if (!FinalizePreparedDynamicBucket(preps[i], frameIndex, outBatch))
        {
            break;
        }
    }
    preparedDynamicReady[frameIndex] = true;
    return true;
}

void RhiAccelStructs::RecordDynamicTopLevelProxies(nvrhi::ICommandList *pCommandList,
                                                   const TopLevelDynamicInputs &inputs)
{
    if (device == nullptr || pCommandList == nullptr || inputs.frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }
    if (inputs.disableRayTracedGeometry)
    {
        return;
    }

    const uint32_t frameIndex = inputs.frameIndex;
    if (inputs.pParticleProxies != nullptr && inputs.particleProxyCount > 0)
    {
        preparedParticleReady[frameIndex] = BuildParticleProxies(
            pCommandList, frameIndex, inputs.pParticleProxies, inputs.particleProxyCount);
    }

    if (inputs.pSmokePuffs != nullptr && inputs.smokePuffCount > 0)
    {
        const uint32_t clampedPuffs = std::min(inputs.smokePuffCount, MAX_VOLUMETRIC_SMOKE_PUFFS);
        preparedSmokeReady[frameIndex] = BuildVolumetricSmokeProxies(
            pCommandList, frameIndex, inputs.pSmokePuffs, clampedPuffs);
    }
}

void RhiAccelStructs::RecordDynamicBlasShard(nvrhi::ICommandList *pCommandList,
                                             const PreparedDynamicBatch &batch,
                                             uint32_t begin,
                                             uint32_t end) const
{
    if (pCommandList == nullptr)
    {
        return;
    }
    const uint32_t clampedEnd = std::min(end, batch.count);
    for (uint32_t i = begin; i < clampedEnd; ++i)
    {
        const PreparedDynamicBatch::Entry &entry = batch.entries[i];
        if (entry.handle == nullptr || entry.geometries == nullptr || entry.geometryCount == 0u)
        {
            continue;
        }
        pCommandList->buildBottomLevelAccelStruct(
            entry.handle, entry.geometries, entry.geometryCount, entry.buildFlags);
    }
}

bool RhiAccelStructs::BuildTopLevelFromPreparedDynamic(nvrhi::ICommandList *pCommandList,
                                                       const TopLevelDynamicInputs &inputs,
                                                       nvrhi::IBuffer *pUniformBuffer)
{
    (void)pUniformBuffer;
    const uint32_t frameIndex = inputs.frameIndex;
    if (device == nullptr || pCommandList == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return false;
    }

    const bool summaryDue = IsSummaryDue();

    vertexDataCopyBytes = 0;
    filterInstanceCount = 0;
    preprocessSlotCount = 0;
    std::fill(std::begin(instanceGeomInfo), std::end(instanceGeomInfo), InstanceGeomInfo{});
    tlasInstanceCount = 0;
    frameCulledInstancedDrawCount = 0;
    frameInstancedMeshCount = 0;
    frameInstancedInstanceCount = 0;
    frameTlasRecreations = 0;
    dirtyDynamicAabbs.clear();
    hasGlassInstances = false;
    hasRefractInstances = false;
    hasLiquidInstances = false;
    hasDynamicRefractInstances = false;
    hasDynamicLiquidInstances = false;
    particleProxyActive[frameIndex] = false;
    smokeProxyActive[frameIndex] = false;
    gpuParticleProxyActive[frameIndex] = false;
    includedGpuParticleAabbCount[frameIndex] = 0u;
    lastTlasInstances[frameIndex].clear();
    pendingSmokePuffs = nullptr;
    pendingSmokePuffCount = 0;

    vertexPreprocessPush[frameIndex] = {};

    std::vector<nvrhi::rt::InstanceDesc> instances;
    size_t reserveCount = MAX_TLAS_INSTANCES;
    if (asManager != nullptr)
    {
        frameInstancedMeshCount = asManager->GetInstancedMeshCount();
        reserveCount += asManager->GetInstancedFrameDraws(frameIndex).size();
    }
    instances.reserve(reserveCount);

    if (!inputs.disableRayTracedGeometry)
    {
        AppendStaticInstances(frameIndex, inputs.rayCullMaskWorld, inputs.allowGeometryWithSkyFlag, instances);
        if (preparedDynamicReady[frameIndex] && !inputs.disableDynCollector)
        {
            AppendPreparedDynamicInstances(
                frameIndex, inputs.rayCullMaskWorld, inputs.allowGeometryWithSkyFlag, instances);
        }
    }
    preparedDynamicReady[frameIndex] = false;

    if (!inputs.disableRayTracedGeometry && preparedParticleReady[frameIndex])
    {
        AppendBuiltParticleProxyInstance(frameIndex, instances);
    }
    preparedParticleReady[frameIndex] = false;

    if (!inputs.disableRayTracedGeometry && preparedSmokeReady[frameIndex])
    {
        AppendBuiltVolumetricSmokeInstance(frameIndex, instances);
    }
    preparedSmokeReady[frameIndex] = false;

    FinalizeTopLevelBuild(pCommandList, frameIndex, inputs.rayCullMaskWorld, inputs.allowGeometryWithSkyFlag,
                          inputs.disableRayTracedGeometry, instances, summaryDue);
    return true;
}

void RhiAccelStructs::BuildTopLevel(nvrhi::ICommandList *pCommandList,
                                    uint32_t frameIndex,
                                    uint32_t rayCullMaskWorld,
                                    bool allowGeometryWithSkyFlag,
                                    bool disableRayTracedGeometry,
                                    const ParticleProxy *pParticleProxies,
                                    uint32_t particleProxyCount)
{
    if (device == nullptr || pCommandList == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    const bool summaryDue = IsSummaryDue();

    dynamicBlasCount = 0;
    dynamicActiveFilterCount = 0;
    dynamicGeometryCount = 0;
    dynamicVertexCount = 0;
    dynamicPrimitiveCount = 0;
    dynamicCopyBytes = 0;
    vertexDataCopyBytes = 0;
    filterInstanceCount = 0;
    preprocessSlotCount = 0;
    std::fill(std::begin(instanceGeomInfo), std::end(instanceGeomInfo), InstanceGeomInfo{});
    tlasInstanceCount = 0;
    frameCulledInstancedDrawCount = 0;
    frameInstancedMeshCount = 0;
    frameInstancedInstanceCount = 0;
    frameTlasRecreations = 0;
    dirtyDynamicAabbs.clear();
    hasGlassInstances = false;
    hasRefractInstances = false;
    hasLiquidInstances = false;
    hasDynamicRefractInstances = false;
    hasDynamicLiquidInstances = false;
    particleProxyActive[frameIndex] = false;
    gpuParticleProxyActive[frameIndex] = false;
    includedGpuParticleAabbCount[frameIndex] = 0u;
    lastTlasInstances[frameIndex].clear();
    preparedDynamicReady[frameIndex] = false;
    preparedParticleReady[frameIndex] = false;
    preparedSmokeReady[frameIndex] = false;

    vertexPreprocessPush[frameIndex] = {};

    std::vector<nvrhi::rt::InstanceDesc> instances;
    size_t reserveCount = MAX_TLAS_INSTANCES;
    if (asManager != nullptr)
    {
        frameInstancedMeshCount = asManager->GetInstancedMeshCount();
        reserveCount += asManager->GetInstancedFrameDraws(frameIndex).size();
    }
    instances.reserve(reserveCount);

    if (!disableRayTracedGeometry)
    {
        AppendStaticInstances(frameIndex, rayCullMaskWorld, allowGeometryWithSkyFlag, instances);
        AppendDynamicSlot(pCommandList, frameIndex, rayCullMaskWorld, allowGeometryWithSkyFlag, instances);
    }

    TryAppendParticleProxyInstance(pCommandList, frameIndex, disableRayTracedGeometry,
                                   pParticleProxies, particleProxyCount, instances);

    TryAppendVolumetricSmokeInstance(pCommandList, frameIndex, disableRayTracedGeometry, instances);

    FinalizeTopLevelBuild(pCommandList, frameIndex, rayCullMaskWorld, allowGeometryWithSkyFlag,
                          disableRayTracedGeometry, instances, summaryDue);
}

nvrhi::rt::IAccelStruct *RhiAccelStructs::GetTopLevel(uint32_t frameIndex) const
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return nullptr;
    }

    return topLevel[frameIndex].Get();
}

nvrhi::IBuffer *RhiAccelStructs::GetParticleProxyBuffer(uint32_t frameIndex) const
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT || !particleProxyActive[frameIndex])
    {
        return nullptr;
    }

    return particleProxyBuffer[frameIndex].Get();
}

bool RhiAccelStructs::EnsureGpuParticleBlas(uint32_t frameIndex, nvrhi::IBuffer *pAabbBuffer, uint32_t aabbCount)
{
    const uint32_t maxBufferAabbs =
        static_cast<uint32_t>(pAabbBuffer->getDesc().byteSize / sizeof(ParticleAabb));
    if (maxBufferAabbs == 0u || aabbCount > maxBufferAabbs)
    {
        return false;
    }

    if (gpuParticleBlas[frameIndex] != nullptr && gpuParticleBlasCapacity[frameIndex] >= aabbCount)
    {
        return true;
    }

    const uint32_t doubled = gpuParticleBlasCapacity[frameIndex] * 2u;
    const uint32_t newCap = std::min(maxBufferAabbs, std::max(aabbCount, doubled));
    nvrhi::rt::GeometryAABBs boxes;
    boxes.setBuffer(pAabbBuffer).setOffset(0).setCount(newCap).setStride(sizeof(ParticleAabb));

    nvrhi::rt::GeometryDesc geom;
    geom.setAABBs(boxes);
    geom.setFlags(nvrhi::rt::GeometryFlags::None);

    nvrhi::rt::AccelStructDesc desc;
    desc.bottomLevelGeometries = { geom };
    desc.setBuildFlags(DYNAMIC_BLAS_BUILD_FLAGS);
    desc.setDebugName("RHI GPU particles slot " + std::to_string(frameIndex));

    nvrhi::rt::AccelStructHandle handle = device->createAccelStruct(desc);
    if (handle == nullptr)
    {
        print("Warning: RHI: failed to create GPU particle BLAS");
        return false;
    }

    if (gpuParticleBlas[frameIndex] != nullptr)
    {
        frameContext->Retire(std::move(gpuParticleBlas[frameIndex]));
    }
    gpuParticleBlas[frameIndex] = std::move(handle);
    gpuParticleBlasCapacity[frameIndex] = newCap;
    return true;
}

void RhiAccelStructs::SetPendingGpuParticleAabbs(nvrhi::IBuffer *pAabbBuffer, uint32_t aabbCount)
{
    pendingGpuParticleAabbBuffer = pAabbBuffer;
    pendingGpuParticleAabbCount = (pAabbBuffer != nullptr) ? aabbCount : 0u;
}

void RhiAccelStructs::TryAppendPendingGpuParticleInstance(
    nvrhi::ICommandList *pCommandList,
    uint32_t frameIndex,
    bool disableRayTracedGeometry,
    std::vector<nvrhi::rt::InstanceDesc> &instances)
{
    nvrhi::IBuffer *const pAabbBuffer = pendingGpuParticleAabbBuffer;
    const uint32_t aabbCount = pendingGpuParticleAabbCount;
    pendingGpuParticleAabbBuffer = nullptr;
    pendingGpuParticleAabbCount = 0u;

    if (disableRayTracedGeometry || pAabbBuffer == nullptr || aabbCount == 0u ||
        instances.empty() || instances.size() >= MAX_TOTAL_TLAS_INSTANCES)
    {
        return;
    }

    if (!EnsureGpuParticleBlas(frameIndex, pAabbBuffer, aabbCount))
    {
        return;
    }

    pCommandList->setBufferState(
        pAabbBuffer, nvrhi::ResourceStates::ShaderResource | nvrhi::ResourceStates::AccelStructBuildInput);
    pCommandList->commitBarriers();

    nvrhi::rt::GeometryAABBs boxes;
    boxes.setBuffer(pAabbBuffer).setOffset(0).setCount(aabbCount).setStride(sizeof(ParticleAabb));

    nvrhi::rt::GeometryDesc geometry;
    geometry.setAABBs(boxes);
    geometry.setFlags(nvrhi::rt::GeometryFlags::None);

    pCommandList->buildBottomLevelAccelStruct(gpuParticleBlas[frameIndex].Get(), &geometry, 1,
                                              DYNAMIC_BLAS_BUILD_FLAGS);

    nvrhi::rt::InstanceDesc instance;
    instance.setBLAS(gpuParticleBlas[frameIndex].Get());
    instance.setInstanceMask(INSTANCE_MASK_PARTICLE);
    instance.setInstanceID(GPU_PARTICLE_TLAS_INSTANCE_ID);
    instance.setInstanceContributionToHitGroupIndex(0);
    instance.setFlags(nvrhi::rt::InstanceFlags::None);
    instances.push_back(instance);

    gpuParticleProxyActive[frameIndex] = true;
    includedGpuParticleAabbCount[frameIndex] = aabbCount;
}

bool RhiAccelStructs::AppendAndRebuildGpuParticleAccelStruct(nvrhi::ICommandList *pCommandList,
                                                             uint32_t frameIndex,
                                                             nvrhi::IBuffer *pAabbBuffer,
                                                             uint32_t aabbCount)
{
    if (frameIndex < MAX_FRAMES_IN_FLIGHT)
    {
        gpuParticleProxyActive[frameIndex] = false;
        includedGpuParticleAabbCount[frameIndex] = 0u;
    }
    if (device == nullptr || pCommandList == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT ||
        pAabbBuffer == nullptr || aabbCount == 0u ||
        lastTlasInstances[frameIndex].empty())
    {
        return false;
    }

    auto &tlasInstances = lastTlasInstances[frameIndex];
    const bool replacingExisting =
        !tlasInstances.empty() && tlasInstances.back().instanceID == GPU_PARTICLE_TLAS_INSTANCE_ID;
    if (!replacingExisting && tlasInstances.size() >= MAX_TOTAL_TLAS_INSTANCES)
    {
        return false;
    }

    if (!EnsureGpuParticleBlas(frameIndex, pAabbBuffer, aabbCount))
    {
        return false;
    }

    pCommandList->setBufferState(
        pAabbBuffer, nvrhi::ResourceStates::ShaderResource | nvrhi::ResourceStates::AccelStructBuildInput);
    pCommandList->commitBarriers();

    nvrhi::rt::GeometryAABBs boxes;
    boxes.setBuffer(pAabbBuffer).setOffset(0).setCount(aabbCount).setStride(sizeof(ParticleAabb));

    nvrhi::rt::GeometryDesc geometry;
    geometry.setAABBs(boxes);
    geometry.setFlags(nvrhi::rt::GeometryFlags::None);

    pCommandList->buildBottomLevelAccelStruct(gpuParticleBlas[frameIndex].Get(), &geometry, 1,
                                              DYNAMIC_BLAS_BUILD_FLAGS);

    nvrhi::rt::InstanceDesc instance;
    instance.setBLAS(gpuParticleBlas[frameIndex].Get());
    instance.setInstanceMask(INSTANCE_MASK_PARTICLE);
    instance.setInstanceID(GPU_PARTICLE_TLAS_INSTANCE_ID);
    instance.setInstanceContributionToHitGroupIndex(0);
    instance.setFlags(nvrhi::rt::InstanceFlags::None);
    if (replacingExisting)
    {
        tlasInstances.back() = instance;
    }
    else
    {
        tlasInstances.push_back(instance);
    }

    BuildOrGrowTopLevelAccelStruct(pCommandList, frameIndex, tlasInstances, 0u);
    if (topLevel[frameIndex] == nullptr)
    {
        return false;
    }

    tlasInstanceCount = static_cast<uint32_t>(tlasInstances.size());
    gpuParticleProxyActive[frameIndex] = true;
    includedGpuParticleAabbCount[frameIndex] = aabbCount;
    return true;
}

bool RhiAccelStructs::IsGpuParticleProxyActive(uint32_t frameIndex) const
{
    return frameIndex < MAX_FRAMES_IN_FLIGHT && gpuParticleProxyActive[frameIndex];
}

uint32_t RhiAccelStructs::GetIncludedGpuParticleAabbCount(uint32_t frameIndex) const
{
    return frameIndex < MAX_FRAMES_IN_FLIGHT ? includedGpuParticleAabbCount[frameIndex] : 0u;
}

RhiAccelStructs::VertexDataBuffers RhiAccelStructs::GetVertexDataBuffers(uint32_t frameIndex) const
{
    VertexDataBuffers result;

    if (frameIndex >= MAX_FRAMES_IN_FLIGHT || vertexDataCreationFailed)
    {
        return result;
    }

    const DynamicCopies &dynamic = dynamicCopies[frameIndex];
    const DynamicCopies &other = dynamicCopies[(frameIndex + 1) % MAX_FRAMES_IN_FLIGHT];
    const VertexDataCopies &copies = vertexDataCopies[frameIndex];

    result.staticVertices = staticVertexDataBuffer.Get();
    result.dynamicVertices = dynamic.vertex.Get();
    result.staticIndices = staticIndexDataBuffer.Get();
    result.dynamicIndices = dynamic.index.Get();
    result.geometryInstances = copies.geometryInstances.Get();
    result.geometryInstancesMatchPrev = copies.matchPrev.Get();
    result.previousDynamicVertices =
        (other.vertex != nullptr && other.vertexBytes > 0) ? other.vertex.Get() : previousVertexBuffer.Get();
    result.previousDynamicIndices =
        (other.index != nullptr && other.indexBytes > 0) ? other.index.Get() : previousIndexBuffer.Get();

    return result;
}

uint32_t RhiAccelStructs::GetInstanceGeometryInfo(int32_t *pInstanceGeomInfoOffset,
                                                  int32_t *pInstanceGeomInfoCount) const
{
    if (pInstanceGeomInfoOffset == nullptr || pInstanceGeomInfoCount == nullptr)
    {
        return 0;
    }

    for (uint32_t i = 0; i < preprocessSlotCount; i++)
    {
        pInstanceGeomInfoOffset[i] = instanceGeomInfo[i].offset;
        pInstanceGeomInfoCount[i] = instanceGeomInfo[i].count;
    }

    return preprocessSlotCount;
}

namespace
{

bool ModelMatricesDiffer(const float a[16], const float b[16])
{
    for (int i = 0; i < 16; i++)
    {
        if (std::fabs(a[i] - b[i]) > 1e-3f)
        {
            return true;
        }
    }
    return false;
}

// Cached system-RAM local-space bounds source for one record's current and previous pose (zero
// reads from write-combined GPU staging buffers).
struct DirtyBoundsSource
{
    const VertexCollector *cur = nullptr;
    const VertexCollector *prev = nullptr;
    const DynamicDirtyLocalBounds *overrideBounds = nullptr;
};

// Samples one record into acc from its system-RAM cached local bounds + centroid. Brush movers
// fall back to their model/prevModel origins if static local bounds are unavailable.
void SampleDirtyRecord(const ShGeometryInstance &rec, const DirtyBoundsSource &src, bool brushMover,
                       DynamicDirtyAccumulator &acc)
{
    const DynamicDirtyLocalBounds *curBounds =
        (src.overrideBounds != nullptr)
            ? src.overrideBounds
            : ((src.cur != nullptr) ? src.cur->FindLocalBounds(rec.baseVertexIndex, rec.vertexCount) : nullptr);
    if (curBounds == nullptr)
    {
        if (brushMover)
        {
            const float curOrigin[3] = { rec.model[12], rec.model[13], rec.model[14] };
            const float prevOrigin[3] = { rec.prevModel[12], rec.prevModel[13], rec.prevModel[14] };
            acc.AddOriginFallback(curOrigin, prevOrigin);
        }
        return;
    }

    const DynamicDirtyLocalBounds *prevBounds = nullptr;
    if (brushMover)
    {
        // GeomInfoManager keeps prevModel == model for a mover that did not move this frame.
        prevBounds = curBounds;
    }
    else if (src.overrideBounds != nullptr)
    {
        if (rec.prevBaseVertexIndex != UINT32_MAX)
        {
            prevBounds = src.overrideBounds;
        }
    }
    else if (src.prev != nullptr && rec.prevBaseVertexIndex != UINT32_MAX)
    {
        prevBounds = src.prev->FindLocalBounds(rec.prevBaseVertexIndex, rec.vertexCount);
    }

    acc.AddLocalBounds(rec.model, *curBounds, prevBounds != nullptr ? rec.prevModel : nullptr, prevBounds);
}

bool MatchesPreviousDynamicAabb(const RhiAccelStructs::DirtyDynamicAabb &cur,
                                const std::vector<RhiAccelStructs::DirtyDynamicAabb> &prevList)
{
    for (const RhiAccelStructs::DirtyDynamicAabb &prev : prevList)
    {
        bool same = true;
        for (int k = 0; k < 3; k++)
        {
            if (std::fabs(cur.min[k] - prev.min[k]) > 0.05f ||
                std::fabs(cur.max[k] - prev.max[k]) > 0.05f)
            {
                same = false;
                break;
            }
        }
        if (same)
        {
            return true;
        }
    }
    return false;
}

constexpr size_t kMaxTrackedFallbackAabbs = 128u;

void EvaluateDirtyDynamicRecord(const ShGeometryInstance &rec, const DirtyBoundsSource &source,
                                DynamicDirtyKind kind,
                                const std::vector<RhiAccelStructs::DirtyDynamicAabb> &prevAabbs,
                                std::vector<RhiAccelStructs::DirtyDynamicAabb> &currentAabbs,
                                std::vector<RhiAccelStructs::DirtyDynamicAabb> &outDirty)
{
    const bool brushMover = (kind == DynamicDirtyKind::BrushMover);
    if (brushMover && !ModelMatricesDiffer(rec.model, rec.prevModel))
    {
        return;
    }

    DynamicDirtyAccumulator acc;
    SampleDirtyRecord(rec, source, brushMover, acc);
    if (!acc.HasSamples())
    {
        return;
    }

    const DynamicDirtyMotion motion = acc.Motion(kind);
    bool unmatchedFallback = false;
    if (!brushMover)
    {
        RhiAccelStructs::DirtyDynamicAabb pose = {};
        acc.PoseBounds(pose.min, pose.max);
        if (currentAabbs.size() < kMaxTrackedFallbackAabbs)
        {
            currentAabbs.push_back(pose);
        }
        if (!motion.hasPrevPose)
        {
            unmatchedFallback = ModelMatricesDiffer(rec.model, rec.prevModel) ||
                                !MatchesPreviousDynamicAabb(pose, prevAabbs);
        }
    }

    const DynamicDirtyDecision decision = ClassifyDynamicDirtyAabb(motion, unmatchedFallback);
    if (!decision.emit)
    {
        return;
    }

    RhiAccelStructs::DirtyDynamicAabb entry = {};
    acc.Encode(decision.mode, entry.min, entry.max);
    outDirty.push_back(entry);
}

} // namespace

void RhiAccelStructs::EvaluateInstancedDirtyAabbs(uint32_t frameIndex,
                                                  const ShGeometryInstance *stagingRecords,
                                                  std::vector<DirtyDynamicAabb> &currentAabbs)
{
    if (asManager == nullptr)
    {
        return;
    }

    for (const ASManager::InstancedFrameDraw &draw : asManager->GetInstancedFrameDraws(frameIndex))
    {
        if (IsFirstPersonFilter(draw.filterFlags) ||
            draw.slotIndex >= MAX_INSTANCED_GEOMETRIES_COUNT)
        {
            continue;
        }

        const ShGeometryInstance &record = stagingRecords[INSTANCED_GEOM_OFFSET + draw.slotIndex];
        if (currentAabbs.size() >= kMaxTrackedFallbackAabbs &&
            record.prevBaseVertexIndex != UINT32_MAX &&
            !ModelMatricesDiffer(record.model, record.prevModel))
        {
            continue;
        }

        DynamicDirtyLocalBounds localBounds = {};
        for (int k = 0; k < 3; k++)
        {
            localBounds.min[k] = draw.localMin[k];
            localBounds.max[k] = draw.localMax[k];
            localBounds.centroid[k] = 0.5f * (draw.localMin[k] + draw.localMax[k]);
        }
        localBounds.valid = true;

        DirtyBoundsSource instSource = {};
        instSource.overrideBounds = &localBounds;

        EvaluateDirtyDynamicRecord(record,
                                   instSource, DynamicDirtyKind::Dynamic,
                                   prevDynamicFrameAabbs, currentAabbs, dirtyDynamicAabbs);
    }
}

void RhiAccelStructs::UpdateDirtyDynamicAabbs(uint32_t frameIndex, const ShGeometryInstance *stagingRecords)
{
    dirtyDynamicAabbs.clear();
    if (stagingRecords == nullptr)
    {
        prevDynamicFrameAabbs.clear();
        return;
    }

    // Dynamic records: the current frame's collector, and the previous frame's one that their
    // prevBaseVertexIndex points into (the same data RecordMatchPrevUpdates copies for the shaders;
    // BeginDynamicGeometry only resets the current frame's collector).
    const uint32_t prevFrameIndex = (frameIndex + MAX_FRAMES_IN_FLIGHT - 1u) % MAX_FRAMES_IN_FLIGHT;
    DirtyBoundsSource dynSource = {};
    DirtyBoundsSource staticSource = {};
    if (asManager != nullptr)
    {
        const std::shared_ptr<VertexCollector> &dynCollector = asManager->GetDynamicCollector(frameIndex);
        const std::shared_ptr<VertexCollector> &prevCollector = asManager->GetDynamicCollector(prevFrameIndex);
        const std::shared_ptr<VertexCollector> &staticCollector = asManager->GetStaticCollector();
        dynSource.cur = dynCollector.get();
        if (prevCollector != nullptr && prevCollector != dynCollector)
        {
            dynSource.prev = prevCollector.get();
        }
        staticSource.cur = staticCollector.get();
    }

    std::vector<DirtyDynamicAabb> currentAabbs;
    currentAabbs.reserve(32);

    for (uint32_t i = 0; i < filterInstanceCount; i++)
    {
        const InstanceGeomInfo &info = instanceGeomInfo[i];
        if ((info.isStatic && !info.movable) || info.firstPerson)
        {
            continue;
        }

        const DynamicDirtyKind kind = info.movable ? DynamicDirtyKind::BrushMover : DynamicDirtyKind::Dynamic;
        const DirtyBoundsSource &source = info.movable ? staticSource : dynSource;
        for (uint32_t g = 0; g < uint32_t(info.count); g++)
        {
            EvaluateDirtyDynamicRecord(stagingRecords[info.offset + g], source, kind,
                                       prevDynamicFrameAabbs, currentAabbs, dirtyDynamicAabbs);
        }
    }

    EvaluateInstancedDirtyAabbs(frameIndex, stagingRecords, currentAabbs);

    // The shared 16-entry buffer (lights first, then these, RhiRtDirectPass::SetDirtyDynamicAabbs)
    // keeps the strongest invalidations: probe-flush / screen-stale entries of real movers must not
    // be crowded out by lower-priority geometry entries.
    KeepStrongestDynamicDirtyAabbs(dirtyDynamicAabbs, kMaxDirtyDynamicAabbs);

    prevDynamicFrameAabbs.swap(currentAabbs);
}

uint32_t RhiAccelStructs::GetDirtyDynamicAabbs(DirtyDynamicAabb *outAabbs, uint32_t maxCount) const
{
    if (outAabbs == nullptr || maxCount == 0u)
    {
        return 0u;
    }

    const uint32_t count = std::min<uint32_t>(static_cast<uint32_t>(dirtyDynamicAabbs.size()), maxCount);
    for (uint32_t i = 0; i < count; i++)
    {
        outAabbs[i] = dirtyDynamicAabbs[i];
    }
    return count;
}

static void AppendWakeMoverFromBounds(const ShGeometryInstance &rec,
                                      const DynamicDirtyLocalBounds *curBounds,
                                      const DynamicDirtyLocalBounds *prevBounds,
                                      bool allowAutoSplash,
                                      std::vector<RhiAccelStructs::DynamicLiquidWakeMover> &outMovers)
{
    if (curBounds == nullptr)
    {
        return;
    }

    RhiAccelStructs::DynamicLiquidWakeMover mover = {};
    if (!DynamicDirtyAccumulator::ComputeWorldAabb(rec.model, *curBounds, mover.min, mover.max))
    {
        return;
    }

    if (prevBounds != nullptr &&
        DynamicDirtyAccumulator::ComputeWorldAabb(rec.prevModel, *prevBounds, mover.prevMin, mover.prevMax))
    {
        mover.hasPrev = true;
    }
    mover.allowAutoSplash = allowAutoSplash;

    outMovers.push_back(mover);
}

void RhiAccelStructs::CollectDynamicCollectorWakeMovers(uint32_t frameIndex,
                                                          const ShGeometryInstance *stagingRecords,
                                                          std::vector<DynamicLiquidWakeMover> &outMovers) const
{
    const uint32_t prevFrameIndex = (frameIndex + MAX_FRAMES_IN_FLIGHT - 1u) % MAX_FRAMES_IN_FLIGHT;
    const std::shared_ptr<VertexCollector> &dynCollector = asManager->GetDynamicCollector(frameIndex);
    const std::shared_ptr<VertexCollector> &prevDynCollector = asManager->GetDynamicCollector(prevFrameIndex);
    if (dynCollector == nullptr)
    {
        return;
    }

    VertexCollectorFilterTypeFlags_IterateOverFlags(
        [&](VertexCollectorFilterTypeFlags filter)
        {
            if ((filter & VertexCollectorFilterTypeFlagBits::CF_DYNAMIC) == 0 ||
                IsFirstPersonFilter(filter))
            {
                return;
            }
            const uint32_t count = static_cast<uint32_t>(dynCollector->GetASGeometries(filter).size());
            if (count == 0u)
            {
                return;
            }
            const uint32_t offset = VertexCollectorFilterTypeFlags_GetOffsetInGlobalArray(filter);
            for (uint32_t g = 0u; g < count; g++)
            {
                const ShGeometryInstance &rec = stagingRecords[offset + g];
                const DynamicDirtyLocalBounds *curB =
                    dynCollector->FindLocalBounds(rec.baseVertexIndex, rec.vertexCount);
                const DynamicDirtyLocalBounds *prevB =
                    (prevDynCollector != nullptr && prevDynCollector != dynCollector &&
                     rec.prevBaseVertexIndex != UINT32_MAX)
                        ? prevDynCollector->FindLocalBounds(rec.prevBaseVertexIndex, rec.vertexCount)
                        : nullptr;
                AppendWakeMoverFromBounds(rec, curB, prevB, true, outMovers);
            }
        });
}

void RhiAccelStructs::CollectStaticMovableWakeMovers(const ShGeometryInstance *stagingRecords,
                                                       std::vector<DynamicLiquidWakeMover> &outMovers) const
{
    const std::shared_ptr<VertexCollector> &staticCollector = asManager->GetStaticCollector();
    if (staticCollector == nullptr)
    {
        return;
    }

    for (const std::unique_ptr<BLASComponent> &component : asManager->GetStaticBlasComponents())
    {
        if (component == nullptr)
        {
            continue;
        }
        const VertexCollectorFilterTypeFlags filter = component->GetFilter();
        if ((filter & VertexCollectorFilterTypeFlagBits::CF_STATIC_MOVABLE) == 0 ||
            IsFirstPersonFilter(filter))
        {
            continue;
        }
        const uint32_t count = static_cast<uint32_t>(staticCollector->GetASGeometries(filter).size());
        const uint32_t offset = VertexCollectorFilterTypeFlags_GetOffsetInGlobalArray(filter);
        for (uint32_t g = 0u; g < count; g++)
        {
            const ShGeometryInstance &rec = stagingRecords[offset + g];
            const DynamicDirtyLocalBounds *curB =
                staticCollector->FindLocalBounds(rec.baseVertexIndex, rec.vertexCount);
            AppendWakeMoverFromBounds(rec, curB, curB, false, outMovers);
        }
    }
}

void RhiAccelStructs::CollectInstancedWakeMovers(uint32_t frameIndex,
                                                   const ShGeometryInstance *stagingRecords,
                                                   std::vector<DynamicLiquidWakeMover> &outMovers) const
{
    for (const ASManager::InstancedFrameDraw &draw : asManager->GetInstancedFrameDraws(frameIndex))
    {
        if (IsFirstPersonFilter(draw.filterFlags) || draw.slotIndex >= MAX_INSTANCED_GEOMETRIES_COUNT)
        {
            continue;
        }
        const ShGeometryInstance &rec = stagingRecords[INSTANCED_GEOM_OFFSET + draw.slotIndex];
        DynamicDirtyLocalBounds localBounds = {};
        for (int k = 0; k < 3; k++)
        {
            localBounds.min[k] = draw.localMin[k];
            localBounds.max[k] = draw.localMax[k];
            localBounds.centroid[k] = 0.5f * (draw.localMin[k] + draw.localMax[k]);
        }
        localBounds.valid = true;
        const DynamicDirtyLocalBounds *prevB =
            (rec.prevBaseVertexIndex != UINT32_MAX) ? &localBounds : nullptr;
        AppendWakeMoverFromBounds(rec, &localBounds, prevB, true, outMovers);
    }
}

void RhiAccelStructs::CollectDynamicLiquidWakeMovers(uint32_t frameIndex,
                                                     std::vector<DynamicLiquidWakeMover> &outMovers) const
{
    outMovers.clear();
    if (asManager == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    const std::shared_ptr<GeomInfoManager> &geomInfoMgr = asManager->GetGeomInfoManager();
    if (geomInfoMgr == nullptr)
    {
        return;
    }

    const ShGeometryInstance *stagingRecords = geomInfoMgr->GetStagingData(frameIndex);
    if (stagingRecords == nullptr)
    {
        return;
    }

    CollectDynamicCollectorWakeMovers(frameIndex, stagingRecords, outMovers);
    CollectStaticMovableWakeMovers(stagingRecords, outMovers);
    CollectInstancedWakeMovers(frameIndex, stagingRecords, outMovers);
}

bool RhiAccelStructs::IsSummaryDue()
{
    if (summaryPrinted || print == nullptr)
    {
        return false;
    }

    // The line is the gate's evidence, so it must not claim a "0 static BLAS" state that a level
    // load is about to change: it waits for the static decision, with a grace period that covers a
    // scene that never brings static geometry.
    if (!staticBuilt && !staticCreationFailed.load(std::memory_order_acquire))
    {
        if (summaryFrameGrace > 0)
        {
            summaryFrameGrace--;
            return false;
        }
    }

    summaryPrinted = true;
    return true;
}

void RhiAccelStructs::PrintSummary()
{
    if (print == nullptr)
    {
        return;
    }

    const uint32_t componentCount = asManager != nullptr
                                        ? static_cast<uint32_t>(asManager->GetStaticBlasComponents().size())
                                        : 0;

    char buffer[512];
    snprintf(buffer, sizeof(buffer) / sizeof(buffer[0]),
             "RHI: acceleration structures: %u/%u static BLAS, %u geometries, %llu triangles, "
             "%llu vertices; %u/%u dynamic BLAS, %u geometries, %llu triangles, %llu vertices; "
             "%llu KiB dynamic copies and %llu KiB vertex-data copies this frame; TLAS instances %u\n",
             static_cast<uint32_t>(staticBlas.size() + staticChunkBlas.size()), componentCount, staticGeometryCount,
             static_cast<unsigned long long>(staticPrimitiveCount),
             static_cast<unsigned long long>(staticVertexCount),
             dynamicBlasCount, dynamicActiveFilterCount, dynamicGeometryCount,
             static_cast<unsigned long long>(dynamicPrimitiveCount),
             static_cast<unsigned long long>(dynamicVertexCount),
             static_cast<unsigned long long>(dynamicCopyBytes / 1024),
             static_cast<unsigned long long>(vertexDataCopyBytes / 1024),
             tlasInstanceCount);
    print(buffer);
}

void RhiAccelStructs::GetDynamicFrameCounters(uint32_t *builds, uint32_t *recreations, float *createMs) const
{
    if (builds != nullptr)
    {
        *builds = dynamicFrameBuilds;
    }
    if (recreations != nullptr)
    {
        *recreations = dynamicFrameRecreations;
    }
    if (createMs != nullptr)
    {
        *createMs = static_cast<float>(dynamicFrameCreateMs);
    }
}

void RhiAccelStructs::ResetDynamicFrameCounters()
{
    dynamicFrameBuilds = 0;
    dynamicFrameRecreations = 0;
    dynamicFrameCreateMs = 0.0;
    dynamicFrameFilterCount = 0;
}

const RhiAccelStructs::DynamicFilterCounters *RhiAccelStructs::GetDynamicFilterCounters(uint32_t *count) const
{
    if (count != nullptr)
    {
        *count = dynamicFrameFilterCount;
    }
    return dynamicFrameFilters;
}

void RhiAccelStructs::SetShapeRefit(bool enable)
{
    shapeRefit = enable;
}

void RhiAccelStructs::SetStaticMovableRefit(bool enable)
{
    staticMovableRefit = enable;
}

void RhiAccelStructs::ResetInstancedMeshes()
{
    for (auto &[key, entry] : instancedBlas)
    {
        if (entry.handle != nullptr && frameContext != nullptr)
        {
            frameContext->Retire(std::move(entry.handle));
        }
    }
    instancedBlas.clear();
    if (asManager != nullptr)
    {
        instancedGeneration = asManager->GetInstancedGeneration();
    }
}

void RhiAccelStructs::GetStaticFrameCounters(uint32_t *worldRebuilds,
                                             uint32_t *movableRebuilds,
                                             uint32_t *movableRefits,
                                             uint32_t *instancedMeshesCount,
                                             uint32_t *instancedInstancesCount,
                                             uint32_t *tlasRecreations) const
{
    if (worldRebuilds != nullptr)
    {
        *worldRebuilds = frameStaticWorldRebuilds;
    }
    if (movableRebuilds != nullptr)
    {
        *movableRebuilds = frameStaticMovableRebuilds;
    }
    if (movableRefits != nullptr)
    {
        *movableRefits = frameStaticMovableRefits;
    }
    if (instancedMeshesCount != nullptr)
    {
        *instancedMeshesCount = frameInstancedMeshCount;
    }
    if (instancedInstancesCount != nullptr)
    {
        *instancedInstancesCount = frameInstancedInstanceCount;
    }
    if (tlasRecreations != nullptr)
    {
        *tlasRecreations = frameTlasRecreations;
    }
}

void RhiAccelStructs::SetSortedShapeReuse(bool enable)
{
    sortedShapeReuse = enable;
}

void RhiAccelStructs::SetDynamicHeadroom(uint32_t percent)
{
    if (percent > 100)
    {
        percent = 100;
    }

    dynamicHeadroomPercent = percent;
}

bool RhiAccelStructs::HasSubsurfaceInstances(uint32_t frameIndex) const
{
    if (asManager == nullptr)
    {
        return false;
    }

    const auto &staticCollector = asManager->GetStaticCollector();
    if (staticCollector != nullptr && staticCollector->HasSubsurfaceGeometries())
    {
        return true;
    }

    if (frameIndex < MAX_FRAMES_IN_FLIGHT)
    {
        const auto &dynCollector = asManager->GetDynamicCollector(frameIndex);
        if (dynCollector != nullptr && dynCollector->HasSubsurfaceGeometries())
        {
            return true;
        }
        if (asManager->HasInstancedSubsurfaceGeometries(frameIndex))
        {
            return true;
        }
    }

    return false;
}

namespace
{
bool AccumulateFrustumCornerMask(const float viewProj[16],
                                 const float aabbMin[3],
                                 const float aabbMax[3],
                                 uint32_t cornerIdx,
                                 bool &anyPositiveW,
                                 uint32_t &outMask)
{
    const float x = (cornerIdx & 1u) ? aabbMax[0] : aabbMin[0];
    const float y = (cornerIdx & 2u) ? aabbMax[1] : aabbMin[1];
    const float z = (cornerIdx & 4u) ? aabbMax[2] : aabbMin[2];

    const float cx = viewProj[0] * x + viewProj[4] * y + viewProj[8] * z + viewProj[12];
    const float cy = viewProj[1] * x + viewProj[5] * y + viewProj[9] * z + viewProj[13];
    const float cz = viewProj[2] * x + viewProj[6] * y + viewProj[10] * z + viewProj[14];
    const float cw = viewProj[3] * x + viewProj[7] * y + viewProj[11] * z + viewProj[15];

    if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(cz) || !std::isfinite(cw))
    {
        return false;
    }

    if (cw > 0.0f)
    {
        anyPositiveW = true;
    }

    uint32_t cornerOut = 0u;
    if (cx < -cw) cornerOut |= 1u;
    if (cx >  cw) cornerOut |= 2u;
    if (cy < -cw) cornerOut |= 4u;
    if (cy >  cw) cornerOut |= 8u;
    if (cz < 0.0f) cornerOut |= 16u;
    if (cz >  cw) cornerOut |= 32u;
    outMask &= cornerOut;
    return true;
}

RhiAccelStructs::WorldAabb ComputeWorldAabbForVerts(const ShVertex *verts,
                                                     uint32_t baseVert,
                                                     uint32_t vCount,
                                                     const VkTransformMatrixKHR *xform)
{
    RhiAccelStructs::WorldAabb aabb;
    aabb.min[0] = aabb.min[1] = aabb.min[2] = std::numeric_limits<float>::max();
    aabb.max[0] = aabb.max[1] = aabb.max[2] = -std::numeric_limits<float>::max();

    for (uint32_t v = 0; v < vCount; v++)
    {
        const ShVertex &vert = verts[baseVert + v];
        const float p[3] = { vert.posX, vert.posY, vert.posZ };
        float wx = p[0];
        float wy = p[1];
        float wz = p[2];
        if (xform != nullptr)
        {
            wx = xform->matrix[0][0] * p[0] + xform->matrix[0][1] * p[1] + xform->matrix[0][2] * p[2] + xform->matrix[0][3];
            wy = xform->matrix[1][0] * p[0] + xform->matrix[1][1] * p[1] + xform->matrix[1][2] * p[2] + xform->matrix[1][3];
            wz = xform->matrix[2][0] * p[0] + xform->matrix[2][1] * p[1] + xform->matrix[2][2] * p[2] + xform->matrix[2][3];
        }
        aabb.min[0] = std::min(aabb.min[0], wx);
        aabb.min[1] = std::min(aabb.min[1], wy);
        aabb.min[2] = std::min(aabb.min[2], wz);
        aabb.max[0] = std::max(aabb.max[0], wx);
        aabb.max[1] = std::max(aabb.max[1], wy);
        aabb.max[2] = std::max(aabb.max[2], wz);
    }

    constexpr float kMargin = 0.25f;
    for (int k = 0; k < 3; k++)
    {
        aabb.min[k] -= kMargin;
        aabb.max[k] += kMargin;
    }
    return aabb;
}

bool AppendComponentRefractAabbs(const VertexCollector &collector,
                                 uint64_t vertexBufferAddress,
                                 uint64_t transformsBufferAddress,
                                 const VkTransformMatrixKHR *transforms,
                                 VertexCollectorFilterTypeFlags filter,
                                 std::vector<RhiAccelStructs::WorldAabb> &outAabbs)
{
    const ShVertex *verts = collector.GetStagingVertexData();
    const auto &geoms = collector.GetASGeometries(filter);
    const auto &ranges = collector.GetASBuildRangeInfos(filter);
    if (verts == nullptr || geoms.size() != ranges.size())
    {
        return false;
    }

    for (size_t i = 0; i < geoms.size(); i++)
    {
        const auto &tri = geoms[i].geometry.triangles;
        const uint32_t vCount = tri.maxVertex;
        if (vCount == 0u || tri.vertexData.deviceAddress < vertexBufferAddress)
        {
            continue;
        }
        const uint32_t baseVert =
            uint32_t((tri.vertexData.deviceAddress - vertexBufferAddress) / sizeof(ShVertex)) +
            ranges[i].firstVertex;

        const VkTransformMatrixKHR *xform = nullptr;
        if (tri.transformData.deviceAddress >= transformsBufferAddress && transforms != nullptr)
        {
            const uint32_t xformIdx = uint32_t(
                (tri.transformData.deviceAddress - transformsBufferAddress) /
                sizeof(VkTransformMatrixKHR));
            xform = &transforms[xformIdx];
        }

        outAabbs.push_back(ComputeWorldAabbForVerts(verts, baseVert, vCount, xform));
    }
    return true;
}
} // namespace

bool RhiAccelStructs::IsWorldAabbInFrustum(const float viewProj[16],
                                           const float aabbMin[3],
                                           const float aabbMax[3])
{
    if (viewProj == nullptr)
    {
        return true;
    }

    uint32_t outMask = 0x3Fu;
    bool anyPositiveW = false;
    for (uint32_t c = 0u; c < 8u; c++)
    {
        if (!AccumulateFrustumCornerMask(viewProj, aabbMin, aabbMax, c, anyPositiveW, outMask))
        {
            return true;
        }
    }

    return anyPositiveW && (outMask == 0u);
}

void RhiAccelStructs::CollectStaticRefractAabbs(const VertexCollector &collector,
                                                const StaticCollectorMemory &mem)
{
    staticLiquidAabbs.clear();
    staticRefractAabbs.clear();
    hasStaticMovableLiquid = false;
    hasStaticMovableRefract = false;

    if (asManager == nullptr)
    {
        return;
    }

    for (const std::unique_ptr<BLASComponent> &component : asManager->GetStaticBlasComponents())
    {
        if (component == nullptr)
        {
            continue;
        }

        const VertexCollectorFilterTypeFlags filter = component->GetFilter();
        if ((filter & VertexCollectorFilterTypeFlagBits::CF_DYNAMIC) != 0 ||
            (filter & VertexCollectorFilterTypeFlagBits::PT_REFRACT) == 0)
        {
            continue;
        }

        const bool isGlass =
            (filter & uint32_t(VertexCollectorFilterTypeFlagBits::PT_GLASS)) ==
            uint32_t(VertexCollectorFilterTypeFlagBits::PT_GLASS);
        const bool isLiquid = !isGlass;

        const bool isMovable = (filter & VertexCollectorFilterTypeFlagBits::CF_STATIC_MOVABLE) != 0;
        std::vector<WorldAabb> componentAabbs;
        if (isMovable ||
            !AppendComponentRefractAabbs(collector, mem.vertexBufferAddress,
                                         mem.transformsBufferAddress, mem.transforms,
                                         filter, componentAabbs))
        {
            hasStaticMovableRefract = true;
            if (isLiquid)
            {
                hasStaticMovableLiquid = true;
            }
            continue;
        }

        staticRefractAabbs.insert(staticRefractAabbs.end(), componentAabbs.begin(), componentAabbs.end());
        if (isLiquid)
        {
            staticLiquidAabbs.insert(staticLiquidAabbs.end(), componentAabbs.begin(), componentAabbs.end());
        }
    }
}

bool RhiAccelStructs::HasVisibleLiquidInFrustum(const float viewProj[16]) const
{
    if (!hasLiquidInstances)
    {
        return false;
    }
    if (hasDynamicLiquidInstances || hasStaticMovableLiquid || viewProj == nullptr)
    {
        return true;
    }
    for (const WorldAabb &aabb : staticLiquidAabbs)
    {
        if (IsWorldAabbInFrustum(viewProj, aabb.min, aabb.max))
        {
            return true;
        }
    }
    return false;
}

bool RhiAccelStructs::HasVisibleRefractInFrustum(const float viewProj[16]) const
{
    if (!hasRefractInstances)
    {
        return false;
    }
    if (hasDynamicRefractInstances || hasStaticMovableRefract || viewProj == nullptr)
    {
        return true;
    }
    for (const WorldAabb &aabb : staticRefractAabbs)
    {
        if (IsWorldAabbInFrustum(viewProj, aabb.min, aabb.max))
        {
            return true;
        }
    }
    return false;
}

RhiAccelStructs::DynamicFilterCounters &RhiAccelStructs::FilterCountersFor(uint32_t filter)
{
    for (uint32_t i = 0; i < dynamicFrameFilterCount; i++)
    {
        if (dynamicFrameFilters[i].filter == filter)
        {
            return dynamicFrameFilters[i];
        }
    }

    if (dynamicFrameFilterCount < MAX_DYNAMIC_FILTER_COUNTERS)
    {
        dynamicFrameFilters[dynamicFrameFilterCount] = DynamicFilterCounters{};
        dynamicFrameFilters[dynamicFrameFilterCount].filter = filter;
        return dynamicFrameFilters[dynamicFrameFilterCount++];
    }

    return dynamicFrameFilterOverflow;
}

namespace
{

bool TryEvaluateMoverAabb(const ShGeometryInstance &rec,
                          const DirtyBoundsSource &source,
                          bool isStaticMovable,
                          DynamicDirtyKind kind,
                          std::array<float, 6> &outAabb)
{
    const bool hasPrevModel = isStaticMovable || (rec.prevBaseVertexIndex != UINT32_MAX);
    if (!hasPrevModel)
    {
        return false;
    }
    if (isStaticMovable && !ModelMatricesDiffer(rec.model, rec.prevModel))
    {
        return false;
    }
    DynamicDirtyAccumulator acc;
    SampleDirtyRecord(rec, source, isStaticMovable, acc);
    if (!acc.HasSamples())
    {
        return false;
    }
    const DynamicDirtyMotion motion = acc.Motion(kind);
    const bool moved =
        motion.hasPrevPose &&
        (motion.maxDisplacement >= kDynamicDirtyMoverMinDisplacement ||
         ClassifyDynamicDirtyAabb(motion, false).emit);
    if (!moved)
    {
        return false;
    }
    RhiAccelStructs::DirtyDynamicAabb pose = {};
    acc.PoseBounds(pose.min, pose.max);
    outAabb = { pose.min[0], pose.min[1], pose.min[2], pose.max[0], pose.max[1], pose.max[2] };
    return true;
}

void CollectMoverAabbsForFilter(const VertexCollector *collector,
                                const VertexCollector *prevCollector,
                                const ShGeometryInstance *stagingRecords,
                                uint32_t stagingCount,
                                VertexCollectorFilterTypeFlags filter,
                                bool isStaticMovable,
                                std::vector<std::array<float, 6>> &outAabbs)
{
    if (collector == nullptr || stagingRecords == nullptr ||
        (filter & (VertexCollectorFilterTypeFlagBits::PV_FIRST_PERSON |
                   VertexCollectorFilterTypeFlagBits::PV_FIRST_PERSON_VIEWER)) != 0)
    {
        return;
    }

    const uint32_t geomCount = static_cast<uint32_t>(collector->GetASGeometries(filter).size());
    const uint32_t base = VertexCollectorFilterTypeFlags_GetOffsetInGlobalArray(filter);
    if (geomCount == 0u || base >= stagingCount)
    {
        return;
    }

    const DirtyBoundsSource source = {
        collector,
        isStaticMovable ? nullptr : prevCollector,
        nullptr
    };
    const DynamicDirtyKind kind =
        isStaticMovable ? DynamicDirtyKind::BrushMover : DynamicDirtyKind::Dynamic;
    const uint32_t limit = std::min(geomCount, stagingCount - base);
    for (uint32_t g = 0u; g < limit; ++g)
    {
        std::array<float, 6> aabb = {};
        if (TryEvaluateMoverAabb(stagingRecords[base + g], source, isStaticMovable, kind, aabb))
        {
            outAabbs.push_back(aabb);
        }
    }
}

} // namespace

void RhiAccelStructs::UpdateFrameChunkVisibility(uint32_t frameIndex,
                                                 const float cameraPos[3],
                                                 const float viewProjColMajor[16],
                                                 const uint32_t gpuVisWords[16],
                                                 bool hasValidGpuFeedback,
                                                 uint32_t frameId)
{
    if (cameraPos == nullptr)
    {
        return;
    }

    const FrustumPlanes frameFrustum = FrustumPlanes::ExtractFrustumPlanes(viewProjColMajor);
    bool cullingActive = false;
    {
        std::lock_guard<std::mutex> lock(visibilitySnapshotMutex);
        lastCameraPos[0] = cameraPos[0];
        lastCameraPos[1] = cameraPos[1];
        lastCameraPos[2] = cameraPos[2];
        lastFrustum = frameFrustum;
        lastVisibilityFrameId = frameId;
        hasLastVisibilityCamera = true;
        cullingActive = visibilityChunkGraph.IsCullingActive();
    }

    if (!cullingActive)
    {
        return;
    }

    std::vector<std::array<float, 6>> frameMoverAabbs;
    if (asManager != nullptr && frameIndex < MAX_FRAMES_IN_FLIGHT)
    {
        const std::shared_ptr<GeomInfoManager> &geomInfoMgr = asManager->GetGeomInfoManager();
        const ShGeometryInstance *stagingRecords =
            (geomInfoMgr != nullptr) ? geomInfoMgr->GetStagingData(frameIndex) : nullptr;
        const uint32_t stagingCount =
            (geomInfoMgr != nullptr)
                ? static_cast<uint32_t>(geomInfoMgr->GetBufferSize() / sizeof(ShGeometryInstance))
                : 0u;
        const uint32_t prevFrameIndex = (frameIndex + MAX_FRAMES_IN_FLIGHT - 1u) % MAX_FRAMES_IN_FLIGHT;
        const std::shared_ptr<VertexCollector> &dynCollector = asManager->GetDynamicCollector(frameIndex);
        const std::shared_ptr<VertexCollector> &prevDynCollector = asManager->GetDynamicCollector(prevFrameIndex);
        const std::shared_ptr<VertexCollector> &staticCollector = asManager->GetStaticCollector();

        for (auto pt : VertexCollectorFilterGroup_PassThrough)
        {
            for (auto pv : VertexCollectorFilterGroup_PrimaryVisibility)
            {
                CollectMoverAabbsForFilter(dynCollector.get(), prevDynCollector.get(), stagingRecords, stagingCount,
                                           VertexCollectorFilterTypeFlagBits::CF_DYNAMIC | pt | pv,
                                           false, frameMoverAabbs);
                CollectMoverAabbsForFilter(staticCollector.get(), nullptr, stagingRecords, stagingCount,
                                           VertexCollectorFilterTypeFlagBits::CF_STATIC_MOVABLE | pt | pv,
                                           true, frameMoverAabbs);
            }
        }
    }

    const bool slotMatchesStatic =
        (frameIndex < MAX_FRAMES_IN_FLIGHT) &&
        (gpuFeedbackSlotStaticGeneration[frameIndex] == staticGeneration);
    {
        std::lock_guard<std::mutex> lock(visibilitySnapshotMutex);
        prevDirtyDynamicAabbs = frameMoverAabbs;
        const bool useGpuFeedback =
            hasValidGpuFeedback && slotMatchesStatic && (lastVisibilityStaticGeneration == staticGeneration);
        visibilityChunkGraph.UpdateFrameVisibility(
            lastCameraPos, lastFrustum, gpuVisWords, useGpuFeedback, frameMoverAabbs, frameId);
        lastVisibilityStaticGeneration = staticGeneration;
    }
}

VisibilityChunkSnapshot RhiAccelStructs::GetVisibilityChunkSnapshot() const
{
    return visibilityChunkGraph.GetSnapshot();
}

uint32_t RhiAccelStructs::GetStaticVisibilityChunkCount() const
{
    return visibilityChunkGraph.GetChunkCount();
}

uint32_t RhiAccelStructs::GetActiveStaticChunkCount() const
{
    return visibilityChunkGraph.IsCullingActive()
               ? visibilityChunkGraph.GetSnapshot().activeMask.PopCount()
               : 0u;
}

uint32_t RhiAccelStructs::GetCulledStaticChunkCount() const
{
    return frameCulledStaticChunkCount;
}

uint32_t RhiAccelStructs::GetCulledInstancedDrawCount() const
{
    return frameCulledInstancedDrawCount;
}

uint32_t RhiAccelStructs::GetCulledDynamicGeomCount() const noexcept
{
    return frameCulledDynamicGeomCount.load(std::memory_order_relaxed);
}

void RhiAccelStructs::ResetCulledDynamicGeomCount() noexcept
{
    frameCulledDynamicGeomCount.store(0u, std::memory_order_relaxed);
}

void RhiAccelStructs::IncrementCulledDynamicGeomCount() noexcept
{
    frameCulledDynamicGeomCount.fetch_add(1u, std::memory_order_relaxed);
}

bool RhiAccelStructs::ShouldKeepDynamicWorldAabb(uint32_t filterFlags,
                                                 const float worldMin[3],
                                                 const float worldMax[3]) const
{
    if (worldMin == nullptr || worldMax == nullptr ||
        IsFirstPersonFilter(filterFlags) ||
        (filterFlags & VertexCollectorFilterTypeFlagBits::PV_WORLD_2) != 0u)
    {
        return true;
    }

    std::lock_guard<std::mutex> lock(visibilitySnapshotMutex);
    if (pZoneGraph != nullptr && frameZoneState.cullDynamicActive)
    {
        return pZoneGraph->IsWorldAabbVisible(
            frameZoneState, worldMin, worldMax, frameZoneState.activeGeomZones, true);
    }
    if (!visibilityChunkGraph.IsCullingActive() ||
        !hasLastVisibilityCamera ||
        lastVisibilityStaticGeneration != staticGeneration)
    {
        return true;
    }
    if (PointToAabbDistanceSq(lastCameraPos, worldMin, worldMax) <= kInstancedNearKeepDistSq ||
        lastFrustum.IntersectsAabb(worldMin, worldMax, kFrustumDrawPadMeters))
    {
        return true;
    }

    const VisibilityChunkSnapshot snap = visibilityChunkGraph.GetSnapshot();
    if (snap.chunks == nullptr)
    {
        return true;
    }
    for (uint32_t c = 0u; c < snap.chunkCount; ++c)
    {
        if (snap.activeMask.Test(c) &&
            AabbsOverlap(worldMin, worldMax, snap.chunks[c].aabbMin, snap.chunks[c].aabbMax))
        {
            return true;
        }
    }
    return false;
}

void RhiAccelStructs::SetVisibilityZoneGraph(const VisibilityZoneGraph *pGraph)
{
    std::lock_guard<std::mutex> lock(visibilitySnapshotMutex);
    pZoneGraph = pGraph;
}

void RhiAccelStructs::SetFrameVisibilityZoneState(const VisibilityZoneFrameState &state)
{
    std::lock_guard<std::mutex> lock(visibilitySnapshotMutex);
    frameZoneState = state;
}

namespace
{
bool IsOpaqueDoorBlockerFilter(uint32_t filter) noexcept
{
    if ((filter & VertexCollectorFilterTypeFlagBits::PT_OPAQUE) == 0u)
    {
        return false;
    }
    if ((filter & VertexCollectorFilterTypeFlagBits::PV_WORLD_2) != 0u)
    {
        return false;
    }
    const bool isFp =
        (filter & VertexCollectorFilterTypeFlagBits::PV_FIRST_PERSON) != 0u ||
        (filter & VertexCollectorFilterTypeFlagBits::PV_FIRST_PERSON_VIEWER) != 0u;
    return !isFp;
}

void AppendCollectorOpaqueBlockerAabbs(const VertexCollector *collector,
                                       bool movableOnly,
                                       std::vector<std::array<float, 6>> &outBlockers)
{
    if (collector == nullptr)
    {
        return;
    }
    VertexCollectorFilterTypeFlags_IterateOverFlags(
        [&](VertexCollectorFilterTypeFlags filter) {
            if (!IsOpaqueDoorBlockerFilter(filter))
            {
                return;
            }
            if (movableOnly && (filter & VertexCollectorFilterTypeFlagBits::CF_STATIC_MOVABLE) == 0u)
            {
                return;
            }
            for (const VertexCollector::GeometryBounds &b : collector->GetGeometryBounds(filter))
            {
                if (b.valid)
                {
                    outBlockers.push_back({
                        b.aabbMin[0], b.aabbMin[1], b.aabbMin[2],
                        b.aabbMax[0], b.aabbMax[1], b.aabbMax[2],
                    });
                }
            }
        });
}
} // namespace

void RhiAccelStructs::CollectOpaqueDoorBlockerAabbs(
    uint32_t frameIndex,
    std::vector<std::array<float, 6>> &outBlockers) const
{
    outBlockers.clear();
    if (asManager == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    AppendCollectorOpaqueBlockerAabbs(asManager->GetDynamicCollector(frameIndex).get(), false, outBlockers);
    AppendCollectorOpaqueBlockerAabbs(asManager->GetStaticCollector().get(), true, outBlockers);

    for (const ASManager::InstancedFrameDraw &draw : asManager->GetInstancedFrameDraws(frameIndex))
    {
        if (!IsOpaqueDoorBlockerFilter(draw.filterFlags))
        {
            continue;
        }
        const auto blasIt = instancedBlas.find(draw.meshKey);
        if (blasIt == instancedBlas.end() || !blasIt->second.boundsValid)
        {
            continue;
        }
        float wMin[3] = {};
        float wMax[3] = {};
        if (TransformLocalAabbToWorld(draw.transform, blasIt->second.localMin, blasIt->second.localMax, wMin, wMax))
        {
            outBlockers.push_back({ wMin[0], wMin[1], wMin[2], wMax[0], wMax[1], wMax[2] });
        }
    }
}

static bool CreateVisibilityProbeLayoutsImpl(nvrhi::IDevice *device,
                                               nvrhi::BindingLayoutHandle &tlasLayout,
                                               nvrhi::BindingLayoutHandle &uniformLayout,
                                               nvrhi::BindingLayoutHandle &geomLayout,
                                               nvrhi::BindingLayoutHandle &chunkLayout,
                                               nvrhi::BindingLayoutHandle &pushLayout)
{
    nvrhi::BindingLayoutDesc tlasDesc;
    tlasDesc.visibility = nvrhi::ShaderType::Compute;
    tlasDesc.addItem(nvrhi::BindingLayoutItem::RayTracingAccelStruct(BINDING_ACCELERATION_STRUCTURE_MAIN));
    tlasLayout = device->createBindingLayout(tlasDesc);

    nvrhi::BindingLayoutDesc uniformDesc;
    uniformDesc.visibility = nvrhi::ShaderType::Compute;
    uniformDesc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setConstantBufferOffset(0));
    uniformDesc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(BINDING_GLOBAL_UNIFORM));
    uniformLayout = device->createBindingLayout(uniformDesc);

    nvrhi::BindingLayoutDesc geomDesc;
    geomDesc.visibility = nvrhi::ShaderType::Compute;
    geomDesc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setShaderResourceOffset(0));
    geomDesc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(BINDING_GEOMETRY_INSTANCES));
    geomLayout = device->createBindingLayout(geomDesc);

    nvrhi::BindingLayoutDesc chunkDesc;
    chunkDesc.visibility = nvrhi::ShaderType::Compute;
    chunkDesc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setShaderResourceOffset(0));
    chunkDesc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0));
    chunkLayout = device->createBindingLayout(chunkDesc);

    nvrhi::BindingLayoutDesc pushDesc;
    pushDesc.visibility = nvrhi::ShaderType::Compute;
    pushDesc.addItem(nvrhi::BindingLayoutItem::PushConstants(0, sizeof(VisibilityProbePush)));
    pushLayout = device->createBindingLayout(pushDesc);

    return tlasLayout != nullptr && uniformLayout != nullptr && geomLayout != nullptr &&
           chunkLayout != nullptr && pushLayout != nullptr;
}

template <typename KeyT>
static bool RefreshProbeBindingSet(nvrhi::IDevice *device,
                                   RhiFrameContext *frameContext,
                                   nvrhi::BindingSetHandle &set,
                                   KeyT *&cachedKey,
                                   KeyT *currentKey,
                                   nvrhi::IBindingLayout *layout,
                                   const nvrhi::BindingSetItem &item)
{
    if (set != nullptr && cachedKey == currentKey)
    {
        return true;
    }
    if (set != nullptr)
    {
        frameContext->Retire(std::move(set));
    }
    nvrhi::BindingSetDesc desc;
    desc.addItem(item);
    set = device->createBindingSet(desc, layout);
    cachedKey = currentKey;
    return set != nullptr;
}

bool RhiAccelStructs::CreateVisibilityProbe(const char *pShaderFolderPath,
                                            nvrhi::IBindingLayout *pRayStatsLayout)
{
    if (visibilityProbePipeline != nullptr)
    {
        return true;
    }
    if (device == nullptr || pRayStatsLayout == nullptr || visibilityProbeCreationFailed)
    {
        return false;
    }

    const std::string folder = pShaderFolderPath != nullptr ? pShaderFolderPath : "";
    const std::string blobPath = folder + VISIBILITY_PROBE_SHADER_FILE_NAME;
    visibilityProbeShader = rhi::loadShader(device, blobPath, nvrhi::ShaderType::Compute,
                                            "RHI visibility probe");
    if (visibilityProbeShader == nullptr)
    {
        visibilityProbeCreationFailed = true;
        if (print != nullptr)
        {
            print(("Warning: RHI: cannot load visibility probe shader \"" + blobPath +
                   "\", chunk visibility uses CPU fallback only").c_str());
        }
        return false;
    }

    if (!CreateVisibilityProbeLayoutsImpl(device, visibilityProbeTlasLayout, visibilityProbeUniformLayout,
                                           visibilityProbeGeomLayout, visibilityProbeChunkLayout,
                                           visibilityProbePushLayout))
    {
        visibilityProbeCreationFailed = true;
        if (print != nullptr)
        {
            print("Warning: RHI: failed to create visibility probe binding layouts");
        }
        return false;
    }

    nvrhi::ComputePipelineDesc pipeDesc;
    pipeDesc.setComputeShader(visibilityProbeShader);
    pipeDesc.addBindingLayout(visibilityProbeTlasLayout);
    pipeDesc.addBindingLayout(visibilityProbeUniformLayout);
    pipeDesc.addBindingLayout(visibilityProbeGeomLayout);
    pipeDesc.addBindingLayout(visibilityProbeChunkLayout);
    pipeDesc.addBindingLayout(pRayStatsLayout);
    pipeDesc.addBindingLayout(visibilityProbePushLayout);

    visibilityProbePipeline = rhi::createComputePipeline(device, pipeDesc, "RhiAccelStructs visibility probe");
    if (visibilityProbePipeline == nullptr)
    {
        visibilityProbeCreationFailed = true;
        if (print != nullptr)
        {
            print("Warning: RHI: failed to create visibility probe compute pipeline");
        }
        return false;
    }

    visibilityProbeRayStatsLayout = pRayStatsLayout;
    return true;
}

bool RhiAccelStructs::EnsureVisibilityProbeBindingSets(uint32_t frameIndex,
                                                       nvrhi::IBuffer *pUniformBuffer,
                                                       nvrhi::IBuffer *pGeomInstances)
{
    nvrhi::rt::IAccelStruct *tlas = topLevel[frameIndex].Get();
    nvrhi::IBuffer *chunkBuf = chunkAabbBuffer.Get();

    return RefreshProbeBindingSet(
               device, frameContext, visibilityProbeTlasSet[frameIndex], visibilityProbeTlasKey[frameIndex],
               tlas, visibilityProbeTlasLayout,
               nvrhi::BindingSetItem::RayTracingAccelStruct(BINDING_ACCELERATION_STRUCTURE_MAIN, tlas)) &&
           RefreshProbeBindingSet(
               device, frameContext, visibilityProbeUniformSet, visibilityProbeUniformKey,
               pUniformBuffer, visibilityProbeUniformLayout,
               nvrhi::BindingSetItem::ConstantBuffer(BINDING_GLOBAL_UNIFORM, pUniformBuffer)) &&
           RefreshProbeBindingSet(
               device, frameContext, visibilityProbeGeomSet[frameIndex], visibilityProbeGeomKey[frameIndex],
               pGeomInstances, visibilityProbeGeomLayout,
               nvrhi::BindingSetItem::StructuredBuffer_SRV(BINDING_GEOMETRY_INSTANCES, pGeomInstances)) &&
           RefreshProbeBindingSet(
               device, frameContext, visibilityProbeChunkSet, visibilityProbeChunkKey,
               chunkBuf, visibilityProbeChunkLayout,
               nvrhi::BindingSetItem::StructuredBuffer_SRV(0, chunkBuf));
}

bool RhiAccelStructs::IsVisibilityProbeReady() const
{
    return device != nullptr && visibilityProbePipeline != nullptr &&
           !visibilityProbeCreationFailed && visibilityChunkGraph.IsCullingActive() &&
           chunkAabbBuffer != nullptr && chunkAabbCount != 0u && !vertexDataCreationFailed;
}

bool RhiAccelStructs::CanRecordVisibilityProbe(nvrhi::ICommandList *pCommandList,
                                               uint32_t frameIndex,
                                               nvrhi::IBuffer *pUniformBuffer,
                                               nvrhi::IBindingSet *pRayStatsSet) const
{
    return IsVisibilityProbeReady() && pCommandList != nullptr &&
           frameIndex < MAX_FRAMES_IN_FLIGHT && topLevel[frameIndex] != nullptr &&
           pUniformBuffer != nullptr && pRayStatsSet != nullptr &&
           pUniformBuffer->getDesc().isConstantBuffer && !pUniformBuffer->getDesc().isVolatile;
}

void RhiAccelStructs::RecordVisibilityProbe(nvrhi::ICommandList *pCommandList,
                                            uint32_t frameIndex,
                                            nvrhi::IBuffer *pUniformBuffer,
                                            nvrhi::IBindingSet *pRayStatsSet)
{
    if (!CanRecordVisibilityProbe(pCommandList, frameIndex, pUniformBuffer, pRayStatsSet))
    {
        return;
    }

    nvrhi::IBuffer *pGeomInstances = vertexDataCopies[frameIndex].geometryInstances.Get();
    if (pGeomInstances == nullptr ||
        !EnsureVisibilityProbeBindingSets(frameIndex, pUniformBuffer, pGeomInstances))
    {
        return;
    }

    const VisibilityProbePush push = {
        chunkAabbCount,
        visibilityProbeSeed++,
        0.0f,
        0u,
    };

    nvrhi::ComputeState state;
    state.setPipeline(visibilityProbePipeline.Get());
    state.addBindingSet(visibilityProbeTlasSet[frameIndex]);
    state.addBindingSet(visibilityProbeUniformSet);
    state.addBindingSet(visibilityProbeGeomSet[frameIndex]);
    state.addBindingSet(visibilityProbeChunkSet);
    state.addBindingSet(pRayStatsSet);

    pCommandList->setComputeState(state);
    pCommandList->setPushConstants(&push, sizeof(push));
    pCommandList->dispatch(8u, 1u, 1u);
    gpuFeedbackSlotStaticGeneration[frameIndex] = staticGeneration;
}

}
