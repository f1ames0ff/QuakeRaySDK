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
#include <array>
#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

#include "Buffer.h"
#include "Common.h"
#include "Generated/ShaderCommonC.h"
#include "GeomInfoManager.h"
#include "IMaterialDependency.h"
#include "LiquidWaveMesh.h"
#include "Material.h"
#include "RHI/DynamicDirtyAabb.h"
#include "VertexCollectorFilter.h"
#include "qray/qray.h"

namespace qray
{

struct ShGeometryInstance;
struct ShVertex;

inline uint32_t PackOctNormalSnorm16(float x, float y, float z) noexcept
{
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
    {
        return 0u;
    }
    const float l1 = std::fabs(x) + std::fabs(y) + std::fabs(z);
    if (!(l1 > 1.0e-12f))
    {
        return 0u;
    }
    const float invL1 = 1.0f / l1;
    float ox = x * invL1;
    float oy = y * invL1;
    if (z < 0.0f)
    {
        const float oldX = ox;
        ox = (1.0f - std::fabs(oy)) * (oldX >= 0.0f ? 1.0f : -1.0f);
        oy = (1.0f - std::fabs(oldX)) * (oy >= 0.0f ? 1.0f : -1.0f);
    }
    const int32_t qx = static_cast<int32_t>(std::lround(std::clamp(ox, -1.0f, 1.0f) * 32767.0f));
    const int32_t qy = static_cast<int32_t>(std::lround(std::clamp(oy, -1.0f, 1.0f) * 32767.0f));
    return static_cast<uint32_t>(static_cast<uint16_t>(static_cast<int16_t>(qx))) |
           (static_cast<uint32_t>(static_cast<uint16_t>(static_cast<int16_t>(qy))) << 16u);
}

inline void UnpackOctNormalSnorm16(uint32_t packed, float out[3]) noexcept
{
    const int16_t qx = static_cast<int16_t>(packed & 0xFFFFu);
    const int16_t qy = static_cast<int16_t>((packed >> 16u) & 0xFFFFu);
    const float ox = std::max(-1.0f, static_cast<float>(qx) / 32767.0f);
    const float oy = std::max(-1.0f, static_cast<float>(qy) / 32767.0f);
    float z = 1.0f - std::fabs(ox) - std::fabs(oy);
    float x = ox;
    float y = oy;
    if (z < 0.0f)
    {
        const float oldX = x;
        x = (1.0f - std::fabs(y)) * (oldX >= 0.0f ? 1.0f : -1.0f);
        y = (1.0f - std::fabs(oldX)) * (y >= 0.0f ? 1.0f : -1.0f);
    }
    const float lenSq = x * x + y * y + z * z;
    if (lenSq > 1.0e-20f)
    {
        const float invLen = 1.0f / std::sqrt(lenSq);
        out[0] = x * invLen;
        out[1] = y * invLen;
        out[2] = z * invLen;
    }
    else
    {
        out[0] = 0.0f;
        out[1] = 0.0f;
        out[2] = 1.0f;
    }
}

inline ShVertex PackQrVertexToShVertex(const QrVertex &src) noexcept
{
    ShVertex dst;
    dst.posX = src.position[0];
    dst.posY = src.position[1];
    dst.posZ = src.position[2];
    dst.packedNormal = PackOctNormalSnorm16(src.normal[0], src.normal[1], src.normal[2]);
    dst.texCoordU = src.texCoord[0];
    dst.texCoordV = src.texCoord[1];
    dst.texCoordLayer1U = src.texCoordLayer1[0];
    dst.texCoordLayer1V = src.texCoordLayer1[1];
    dst.texCoordLayer2U = src.texCoordLayer2[0];
    dst.texCoordLayer2V = src.texCoordLayer2[1];
    dst.packedColor = src.packedColor;
    dst.cluster = src.cluster;
    dst.lightStyles = src.lightStyles;
    return dst;
}

inline void ApplyShVertexTexCoordTransform(ShVertex &dst,
                                           const float scale[2],
                                           const float offset[2]) noexcept
{
    dst.texCoordU = dst.texCoordU * scale[0] + offset[0];
    dst.texCoordV = dst.texCoordV * scale[1] + offset[1];
}

class VertexCollector : public IMaterialDependency
{
public:
    explicit VertexCollector(
        VkDevice device,
        const std::shared_ptr<MemoryAllocator> &allocator,
        std::shared_ptr<GeomInfoManager> geomInfoManager,
        VkDeviceSize bufferSize,
        VertexCollectorFilterTypeFlags filters);

    explicit VertexCollector(
        const std::shared_ptr<const VertexCollector> &src,
        const std::shared_ptr<MemoryAllocator> &allocator);

    explicit VertexCollector(
        HostMemoryTestTag,
        VertexCollectorFilterTypeFlags filters,
        std::shared_ptr<GeomInfoManager> geomInfoManager,
        uint32_t maxVertexCount = 262144,
        uint32_t maxIndexCount = 262144);

    ~VertexCollector() override;

    VertexCollector(const VertexCollector& other) = delete;
    VertexCollector(VertexCollector&& other) noexcept = delete;
    VertexCollector& operator=(const VertexCollector& other) = delete;
    VertexCollector& operator=(VertexCollector&& other) noexcept = delete;


    void BeginCollecting(bool isStatic);
    static ShGeometryInstance BuildGeometryInstance(
        const QrGeometryUploadInfo &info,
        VertexCollectorFilterTypeFlags geomFlags,
        std::span<const MaterialTextures, 3> materials,
        uint32_t baseVertexIndex,
        uint32_t baseIndexIndex,
        uint32_t vertexCount,
        uint32_t indexCount);
    uint32_t AddGeometry(uint32_t frameIndex, const QrGeometryUploadInfo &info,
                         std::span<const MaterialTextures, 3> materials,
                         bool waterNormalsPreSmoothed = false);
    static bool ShouldTrackLocalBounds(VertexCollectorFilterTypeFlags geomFlags) noexcept;
    struct GeometryBounds;
    bool TryReserveDynamicGeometry(
        uint32_t frameIndex,
        const QrGeometryUploadInfo &info,
        const rhi::DynamicDirtyLocalBounds *precomputedBounds,
        DynamicGeometryReservation &outReservation,
        const GeometryBounds *precomputedWorldBounds = nullptr,
        bool isGpuSubd = false);
    void PopulateDynamicGeometry(
        uint32_t frameIndex,
        const QrGeometryUploadInfo &info,
        std::span<const MaterialTextures, 3> materials,
        const DynamicGeometryReservation &reservation,
        bool waterNormalsPreSmoothed = false);
    void PopulateDynamicGeometryGpuSubd(
        uint32_t frameIndex,
        const QrGeometryUploadInfo &info,
        std::span<const MaterialTextures, 3> materials,
        const DynamicGeometryReservation &reservation,
        bool bakedNormalBasis);

    struct NonSubdividedCopySpan
    {
        uint32_t offset = 0u;
        uint32_t count  = 0u;
    };
    bool HasSubdDynamicEntries() const noexcept { return hasSubdDynamicEntries; }
    const std::vector<NonSubdividedCopySpan> &GetNonSubdVertexSpans() const noexcept { return nonSubdVertexSpans; }
    const std::vector<NonSubdividedCopySpan> &GetNonSubdIndexSpans() const noexcept { return nonSubdIndexSpans; }
    uint32_t AddStaticLiquidGeometry(uint32_t frameIndex, const QrGeometryUploadInfo &info,
                                     std::span<const MaterialTextures, 3> materials,
                                     LiquidWaveGeomSlotMeta &outSlotMeta);
    void SetLiquidWaveBuildResult(LiquidWaveBuildResult &&result);
    const LiquidWaveBuildResult &GetLiquidWaveBuildResult() const { return liquidWaveBuildResult; }
    bool TryGetLiquidWaveGeomSlot(VertexCollectorFilterTypeFlags filter,
                                  uint32_t filterGeomIndex,
                                  LiquidWaveGeomSlotMeta &outMeta) const;
    void EndCollecting();


    virtual void Reset();
    bool CopyFromStaging(VkCommandBuffer cmd);


    void UpdateTransform(uint32_t simpleIndex, const QrUpdateTransformInfo &updateInfo);
    void UpdateTexCoords(uint32_t simpleIndex, const QrUpdateTexCoordsInfo &texCoordsInfo, bool isStatic);
    bool UpdateStaticMaterial(uint32_t simpleIndex,
                              const QrGeometryMaterialUpdateInfo &updateInfo,
                              std::span<const MaterialTextures, 3> resolvedMaterials);


    void OnMaterialChange(uint32_t materialIndex, const MaterialTextures &newInfo) override;


    VkBuffer GetVertexBuffer() const;
    VkBuffer GetIndexBuffer() const;
    uint32_t GetCurrentVertexCount() const;
    uint32_t GetCurrentIndexCount() const;

    VkDeviceAddress GetVertexBufferAddress() const;
    VkDeviceAddress GetIndexBufferAddress() const;
    VkDeviceAddress GetTransformsBufferAddress() const;
    VkDeviceSize GetVertexBufferSize() const;
    VkDeviceSize GetIndexBufferSize() const;
    const VkTransformMatrixKHR *GetTransformsStaging() const;
    VkBuffer GetStagingVertexBuffer() const;
    VkBuffer GetStagingIndexBuffer() const;

    struct TexCoordUpdateRange
    {
        uint32_t firstVertex = 0;
        uint32_t vertexCount = 0;
        bool     preserveGpuNormals = false;
    };

    const ShVertex *GetStagingVertexData() const;
    const rhi::DynamicDirtyLocalBounds *FindLocalBounds(uint32_t baseVertexIndex, uint32_t vertexCount) const;
    void ConsumePendingTexCoordUpdates(std::vector<TexCoordUpdateRange> &outRanges);

    struct GeometryDrawInfo
    {
        VkBuffer vertexBuffer;
        VkBuffer indexBuffer;
        uint32_t baseVertex;
        uint32_t firstIndex;
        uint32_t indexCount;
        uint32_t vertexCount;
        float model[16];
    };
    static constexpr bool ShouldCastSunShadow(VertexCollectorFilterTypeFlags filter) noexcept
    {
        constexpr VertexCollectorFilterTypeFlags kShadowSkipMask =
            static_cast<VertexCollectorFilterTypeFlags>(VertexCollectorFilterTypeFlagBits::PV_WORLD_2) |
            static_cast<VertexCollectorFilterTypeFlags>(VertexCollectorFilterTypeFlagBits::PT_REFRACT) |
            static_cast<VertexCollectorFilterTypeFlags>(VertexCollectorFilterTypeFlagBits::PV_FIRST_PERSON);
        return (filter & kShadowSkipMask) == 0;
    }

    std::vector<GeometryDrawInfo> GetGeometryDrawInfos() const;
    void GetDrawInfosByFilterMask(VertexCollectorFilterTypeFlags filterMask,
                                  std::vector<GeometryDrawInfo> &outResult) const;
    uint64_t GetNonMovableGeneration() const { return nonMovableGeneration; }


    struct GeometryBounds
    {
        float aabbMin[3] = {};
        float aabbMax[3] = {};
        uint32_t primaryCluster = 0u;
        bool hasCluster = false;
        bool multiCluster = false;
        bool valid = false;
    };

    const std::vector<uint32_t> &GetPrimitiveCounts(VertexCollectorFilterTypeFlags filter) const;

    const std::vector<VkAccelerationStructureGeometryKHR> &GetASGeometries(VertexCollectorFilterTypeFlags filter) const;

    const std::vector<VkAccelerationStructureBuildRangeInfoKHR> &GetASBuildRangeInfos(VertexCollectorFilterTypeFlags filter) const;

    const std::vector<GeometryBounds> &GetGeometryBounds(VertexCollectorFilterTypeFlags filter) const;
    void CollectStaticOpaqueTriangles(VertexCollectorFilterTypeFlags filter,
                                      uint32_t localGeomIndex,
                                      std::vector<std::array<float, 9>> &outTris,
                                      size_t maxTris) const;


    bool AreGeometriesEmpty(VertexCollectorFilterTypeFlags flags) const;
    bool AreGeometriesEmpty(VertexCollectorFilterTypeFlagBits type) const;
    bool HasSubsurfaceGeometries() const
    {
        return hasSubsurfaceGeometries.load(std::memory_order_relaxed);
    }
    static uint32_t ComputeGeometryFeatureMask(VertexCollectorFilterTypeFlags filter,
                                               uint32_t geomInstFlags) noexcept;
    uint32_t GetUploadedFeatureMask() const
    {
        return uploadedFeatureMask.load(std::memory_order_relaxed);
    }
    uint32_t GetMaxIndexedGenNormalsVertexEnd() const
    {
        return maxIndexedGenNormalsVertexEnd.load(std::memory_order_relaxed);
    }


    void InsertVertexPreprocessBeginBarrier(VkCommandBuffer cmd);
    void InsertVertexPreprocessFinishBarrier(VkCommandBuffer cmd);

private:
    void InitStagingBuffers(const std::shared_ptr<MemoryAllocator> &allocator);

    uint32_t FinalizeStaticGeometryUpload(uint32_t frameIndex,
                                          const QrGeometryUploadInfo &info,
                                          std::span<const MaterialTextures, 3> materials,
                                          bool waterNormalsPreSmoothed,
                                          uint32_t ringCount,
                                          LiquidWaveGeomSlotMeta *outSlotMeta);
    void RegisterLiquidWaveGeomSlot(VertexCollectorFilterTypeFlags geomFlags,
                                    uint32_t localIndex,
                                    uint32_t vertIndex,
                                    uint32_t ringStride,
                                    LiquidWaveGeomSlotMeta *outSlotMeta);
    uint32_t GetLiquidWaveRingStride(uint32_t globalVertIndex, uint32_t &outRingCount) const;
    void UpdateTexCoordRing(uint32_t dstVertIndex,
                            const QrUpdateTexCoordsInfo &texCoordsInfo,
                            uint32_t geomFlags);

    void CopyDataToStaging(const QrGeometryUploadInfo &info, uint32_t vertIndex, bool waterNormalsPreSmoothed = false);
    void TrackIndexedGenNormalsRange(const ShGeometryInstance &geomInfo) noexcept;
    void RecordFeatureMask(VertexCollectorFilterTypeFlags geomFlags, uint32_t geomInstFlags) noexcept;
    void RecordLocalBounds(VertexCollectorFilterTypeFlags geomFlags, const QrGeometryUploadInfo &info, uint32_t vertIndex);
    void RecordStaticGeometryBounds(VertexCollectorFilterTypeFlags geomFlags,
                                    uint32_t localIndex,
                                    const QrGeometryUploadInfo &info);

    bool CopyVertexDataFromStaging(VkCommandBuffer cmd);
    bool CopyIndexDataFromStaging(VkCommandBuffer cmd);
    bool CopyTransformsFromStaging(VkCommandBuffer cmd);

    void AddMaterialDependency(uint32_t simpleIndex, uint32_t layer, uint32_t materialIndex);
    void RemoveMaterialDependency(uint32_t simpleIndex, uint32_t layer, uint32_t materialIndex);
    void RecordStaticGeomMaterialState(uint32_t simpleIndex,
                                       VertexCollectorFilterTypeFlags geomFlags,
                                       const QrGeometryUploadInfo &info,
                                       bool layer0HasEmissive);
    void TrackStaticMaterialDependencies(uint32_t simpleIndex,
                                         const QrGeometryUploadInfo &info,
                                         std::span<const MaterialTextures, 3> materials,
                                         uint32_t transformIndex);

    void InitFilters(VertexCollectorFilterTypeFlags flags);

    void AddFilter(VertexCollectorFilterTypeFlags filterGroup);
    VertexCollectorFilter *GetFilterByFlags(VertexCollectorFilterTypeFlags type) const noexcept;
    struct PreparedReservationSlice
    {
        DynamicGeometryReservation reservation = {};
        uint32_t nextVertexCount = 0;
        uint32_t nextIndexCount = 0;
        uint32_t primitiveCount = 0;
        uint32_t ringStride = 0;
    };
    bool TryPrepareGeometrySlice(
        const VertexCollectorFilter *filter,
        VertexCollectorFilterTypeFlags geomFlags,
        const QrGeometryUploadInfo &info,
        PreparedReservationSlice &outSlice,
        uint32_t ringCount = 1u) const noexcept;
    void CommitPreparedGeometrySlice(const PreparedReservationSlice &slice) noexcept;
    void BuildAsGeometryDescriptor(
        VertexCollectorFilterTypeFlags geomFlags,
        const QrGeometryUploadInfo &info,
        const DynamicGeometryReservation &reservation,
        VkAccelerationStructureGeometryKHR &outGeom,
        VkAccelerationStructureBuildRangeInfoKHR &outRange) const noexcept;
    uint32_t PushGeometry(VertexCollectorFilterTypeFlags type, const VkAccelerationStructureGeometryKHR &geom);
    void PushPrimitiveCount(VertexCollectorFilterTypeFlags type, uint32_t primCount);
    void PushRangeInfo(VertexCollectorFilterTypeFlags type, const VkAccelerationStructureBuildRangeInfoKHR &rangeInfo);

    uint32_t GetGeometryCount(VertexCollectorFilterTypeFlags type);
    uint32_t GetAllGeometryCount() const;

private:
    struct StaticGeomMaterialState;
    void ApplyStaticMaterialUpdateFields(uint32_t simpleIndex,
                                         const QrGeometryMaterialUpdateInfo &updateInfo,
                                         std::span<const MaterialTextures, 3> resolvedMaterials,
                                         StaticGeomMaterialPatch &patch);
    static void RebuildStaticMaterialDerivedPatch(const StaticGeomMaterialState &state,
                                                  StaticGeomMaterialPatch &patch);

    struct MaterialRef
    {
        uint32_t simpleIndex;
        uint32_t layer;
    };

    struct StaticGeomMaterialState
    {
        QrLayeredMaterial boundMaterials = {};
        QrGeometryPassThroughType passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
        QrGeometryUploadFlags uploadFlags = 0u;
        QrFloat4D layerColors[MATERIALS_MAX_LAYER_COUNT] = {};
        QrGeometryMaterialBlendType layerBlendingTypes[MATERIALS_MAX_LAYER_COUNT] = {};
        float defaultRoughness = 0.0f;
        float defaultMetallicity = 0.0f;
        float defaultEmission = 0.0f;
        QrFloat3D subsurfaceColor = {};
        float subsurfaceRadius = 0.0f;
        float subsurfaceStrength = 0.0f;
        QrWaterMaterialParams waterParams = {};
        VertexCollectorFilterTypeFlags geomFlags = 0u;
        bool layer0HasEmissive = false;
    };

private:
    VkDevice device;
    VertexCollectorFilterTypeFlags filtersFlags;

    Buffer stagingVertBuffer;
    std::shared_ptr<Buffer> vertBuffer;

    Buffer stagingIndexBuffer;
    std::shared_ptr<Buffer> indexBuffer;

    Buffer stagingTransformsBuffer;
    std::shared_ptr<Buffer> transformsBuffer;

    std::shared_ptr<GeomInfoManager> geomInfoMgr;

    uint32_t curVertexCount;
    uint32_t curIndexCount;
    uint32_t curPrimitiveCount;
    uint32_t curTransformCount;

    ShVertex *mappedVertexData;
    uint32_t *mappedIndexData;
    VkTransformMatrixKHR *mappedTransformData;

    VkDeviceSize vertexBufferByteSize = 0;
    VkDeviceSize indexBufferByteSize = 0;
    VkDeviceAddress vertexBufferBaseAddress = 0;
    VkDeviceAddress indexBufferBaseAddress = 0;
    VkDeviceAddress transformsBufferBaseAddress = 0;

    std::unique_ptr<ShVertex[]> hostVertices;
    std::unique_ptr<uint32_t[]> hostIndices;
    std::unique_ptr<VkTransformMatrixKHR[]> hostTransforms;

    mutable std::mutex materialDependencyMutex;
    rgl::unordered_map<uint32_t, std::vector<MaterialRef>> materialDependencies;
    std::vector<StaticGeomMaterialState> staticGeomStates;
    rgl::unordered_map<VertexCollectorFilterTypeFlags, std::shared_ptr<VertexCollectorFilter>> filters;
    std::array<VertexCollectorFilter *, MAX_TOP_LEVEL_INSTANCE_COUNT> filtersById{};

    struct LocalBoundsEntry
    {
        uint32_t baseVertexIndex = 0u;
        uint32_t vertexCount = 0u;
        rhi::DynamicDirtyLocalBounds bounds = {};
    };

    rgl::unordered_map<uint32_t, uint32_t> simpleIndexToTransformIndex;
    std::vector<TexCoordUpdateRange> pendingTexCoordUpdates;
    std::vector<LocalBoundsEntry> localBounds;
    std::array<std::vector<GeometryBounds>, MAX_TOP_LEVEL_INSTANCE_COUNT> staticGeomBoundsByFilterId{};
    LiquidWaveBuildResult liquidWaveBuildResult;
    rgl::unordered_map<uint64_t, LiquidWaveGeomSlotMeta> liquidWaveGeomSlots;
    rgl::unordered_map<uint32_t, uint32_t> liquidWaveBaseToStride;
    uint64_t nonMovableGeneration = 0;
    bool hasSubdDynamicEntries = false;
    std::vector<NonSubdividedCopySpan> nonSubdVertexSpans;
    std::vector<NonSubdividedCopySpan> nonSubdIndexSpans;
    std::atomic<bool> hasSubsurfaceGeometries{ false };
    std::atomic<uint32_t> uploadedFeatureMask{ 0u };
    std::atomic<uint32_t> maxIndexedGenNormalsVertexEnd{ 0u };
};

}
