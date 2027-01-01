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

#include <array>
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
    bool TryReserveDynamicGeometry(
        uint32_t frameIndex,
        const QrGeometryUploadInfo &info,
        const rhi::DynamicDirtyLocalBounds *precomputedBounds,
        DynamicGeometryReservation &outReservation);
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
    std::vector<GeometryDrawInfo> GetGeometryDrawInfos() const;
    void GetDrawInfosByFilterMask(VertexCollectorFilterTypeFlags filterMask,
                                  std::vector<GeometryDrawInfo> &outResult) const;
    uint64_t GetNonMovableGeneration() const { return nonMovableGeneration; }


    const std::vector<uint32_t> &GetPrimitiveCounts(VertexCollectorFilterTypeFlags filter) const;

    const std::vector<VkAccelerationStructureGeometryKHR> &GetASGeometries(VertexCollectorFilterTypeFlags filter) const;

    const std::vector<VkAccelerationStructureBuildRangeInfoKHR> &GetASBuildRangeInfos(VertexCollectorFilterTypeFlags filter) const;


    bool AreGeometriesEmpty(VertexCollectorFilterTypeFlags flags) const;
    bool AreGeometriesEmpty(VertexCollectorFilterTypeFlagBits type) const;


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
    void RecordLocalBounds(VertexCollectorFilterTypeFlags geomFlags, const QrGeometryUploadInfo &info, uint32_t vertIndex);

    bool CopyVertexDataFromStaging(VkCommandBuffer cmd);
    bool CopyIndexDataFromStaging(VkCommandBuffer cmd);
    bool CopyTransformsFromStaging(VkCommandBuffer cmd);

    void AddMaterialDependency(uint32_t simpleIndex, uint32_t layer, uint32_t materialIndex);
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
    struct MaterialRef
    {
        uint32_t simpleIndex;
        uint32_t layer;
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
    LiquidWaveBuildResult liquidWaveBuildResult;
    rgl::unordered_map<uint64_t, LiquidWaveGeomSlotMeta> liquidWaveGeomSlots;
    rgl::unordered_map<uint32_t, uint32_t> liquidWaveBaseToStride;
    uint64_t nonMovableGeneration = 0;
    bool hasSubdDynamicEntries = false;
    std::vector<NonSubdividedCopySpan> nonSubdVertexSpans;
    std::vector<NonSubdividedCopySpan> nonSubdIndexSpans;
};

}
