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

#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

#include "Buffer.h"
#include "Common.h"
#include "Containers.h"
#include "FlatUidTable.h"
#include "Generated/ShaderCommonC.h"
#include "Material.h"
#include "MemoryAllocator.h"
#include "VertexCollectorFilterType.h"

namespace qray
{

struct HostMemoryTestTag
{};

struct StaticGeomMaterialPatch
{
    uint32_t materialIndices[3][3] = {};
    float    materialColors[3][4] = {};
    uint32_t materialFlags = 0u;
    float    defaultRoughness = 0.0f;
    float    defaultMetallicity = 0.0f;
    float    defaultEmission = 0.0f;
    uint32_t subsurfacePacked = 0u;
    bool     updateMaterials = false;
    bool     updateColors = false;
    bool     updatePbrScalars = false;
    bool     updateFlags = false;
    bool     updateSubsurfaceOrWater = false;
};

struct DynamicGeometryReservation
{
    VertexCollectorFilterTypeFlags geomFlags = 0;
    uint32_t simpleIndex = UINT32_MAX;
    uint32_t localGeomIndex = 0;
    uint32_t globalGeomIndex = 0;
    uint32_t frameInfoSlot = 0;
    uint32_t baseVertexIndex = 0;
    uint32_t baseIndexIndex = UINT32_MAX;
    uint32_t transformIndex = 0;
    uint32_t vertexCount = 0;
    uint32_t indexCount = UINT32_MAX;
    bool     useIndices = false;
};

class GeomInfoManager
{
public:
    explicit GeomInfoManager(
        VkDevice device,
        std::shared_ptr<MemoryAllocator> &allocator);
    explicit GeomInfoManager(HostMemoryTestTag);
    ~GeomInfoManager();

    GeomInfoManager(const GeomInfoManager &other) = delete;
    GeomInfoManager(GeomInfoManager &&other) noexcept = delete;
    GeomInfoManager & operator=(const GeomInfoManager &other) = delete;
    GeomInfoManager & operator=(GeomInfoManager &&other) noexcept = delete;


    void PrepareForFrame(uint32_t frameIndex);
    void ResetWithStatic();
    void ResetInstanced();


    uint32_t WriteGeomInfo(
        uint32_t frameIndex,
        uint64_t geomUniqueID,
        uint32_t localGeomIndex,
        VertexCollectorFilterTypeFlags flags,
        ShGeometryInstance &src);

    void WriteInstancedGeomInfo(
        uint32_t frameIndex,
        uint64_t geomUniqueID,
        uint32_t instancedSlotIndex,
        ShGeometryInstance &src);

    bool CanReserveDynamicGeomInfo(uint32_t frameIndex) const noexcept;
    bool TryReserveDynamicGeomInfo(
        uint32_t frameIndex,
        uint64_t geomUniqueID,
        uint32_t localGeomIndex,
        VertexCollectorFilterTypeFlags flags,
        DynamicGeometryReservation &outReservation);
    void PopulateDynamicGeomInfo(
        uint32_t frameIndex,
        uint64_t geomUniqueID,
        const DynamicGeometryReservation &reservation,
        ShGeometryInstance &src);

    bool TryReserveInstancedGeomInfo(
        uint32_t frameIndex,
        uint64_t geomUniqueID,
        uint32_t instancedSlotIndex);
    void PopulateInstancedGeomInfo(
        uint32_t frameIndex,
        uint64_t geomUniqueID,
        uint32_t instancedSlotIndex,
        ShGeometryInstance &src);


    void WriteStaticGeomInfoMaterials(uint32_t simpleIndex, uint32_t layer, const MaterialTextures &src);
    void WriteStaticGeomInfoTransform(uint32_t simpleIndex, uint64_t geomUniqueID, const QrTransform &src);
    void UpdateStaticGeomMaterial(uint32_t simpleIndex, const StaticGeomMaterialPatch &patch);
    void FlushStaticStagingForFrame(uint32_t frameIndex);


    bool CopyFromStaging(VkCommandBuffer cmd, uint32_t frameIndex, bool insertBarrier = true);


    uint32_t GetCount() const;
    uint32_t GetStaticCount() const;
    uint32_t GetDynamicCount() const;
    uint32_t GetInstancedCount(uint32_t frameIndex) const;
    uint32_t GetInstancedMatchPrevBound() const;
    VkBuffer GetBuffer() const;
    VkBuffer GetMatchPrevBuffer() const;
    uint32_t GetStaticGeomBaseVertexIndex(uint32_t simpleIndex);
    void GetStaticGeomVertexInfo(uint32_t simpleIndex,
                                 uint32_t *outBaseVertex,
                                 uint32_t *outVertexCount,
                                 uint32_t *outFlags);

    VkBuffer GetStagingBuffer(uint32_t frameIndex);
    const ShGeometryInstance *GetStagingData(uint32_t frameIndex);
    VkDeviceSize GetBufferSize() const;
    VkDeviceSize GetMatchPrevSize() const;
    const int32_t *GetMatchPrevData() const;

    uint64_t GetStaticContentRevision() const { return staticContentRevision.load(std::memory_order_acquire); }
    uint64_t GetStaticMatchPrevRevision() const { return staticMatchPrevRevision; }
    void GetMatchPrevCopyBounds(uint32_t &outMaxStatic, uint32_t &outMaxDynamic) const;

private:
    struct GeomFrameInfo
    {
        float model[16];
        uint32_t baseVertexIndex;
        uint32_t baseIndexIndex;
        uint32_t vertexCount;
        uint32_t indexCount;
        uint32_t prevGlobalGeomIndex;
        uint32_t simpleIndex = UINT32_MAX;
    };

    struct MatchPrevCopyInfo
    {
        uint32_t maxStaticGeomCount = 0;
        uint32_t maxDynamicGeomCount = 0;
    };

private:
    static constexpr uint32_t kDynamicFrameInfoCapacity = 8192;
    static constexpr uint32_t kInstancedFrameInfoCapacity = 16384;

    void InitFrameTables();
    void ResetMatchPrevForGroup(uint32_t frameIndex, VertexCollectorFilterTypeFlags groupFlags);

    void ResetOnlyDynamic(uint32_t frameIndex);

    static uint32_t GetGlobalGeomIndex(uint32_t localGeomIndex, VertexCollectorFilterTypeFlags flags);
    ShGeometryInstance *GetGeomInfoAddressByGlobalIndex(uint32_t frameIndex, uint32_t globalGeomIndex);

    uint32_t ConvertSimpleIndexToGlobal(uint32_t simpleIndex) const;

    void MarkGeomInfoIndexToCopy(uint32_t frameIndex, uint32_t localGeomIndex, uint32_t flagsOffset);
    void MarkStaticShadowDirtyLocked(uint32_t simpleIndex);
    void FlushStaticStagingForFrameLocked(uint32_t frameIndex);

    void FillWithPrevFrameData(
        VertexCollectorFilterTypeFlags flags, uint64_t geomUniqueID,
        uint32_t currentGlobalGeomIndex, ShGeometryInstance &dst, int32_t frameIndex = 0);

    void MarkNoPrevInfo(ShGeometryInstance &dst);
    void MarkMovableHasPrevInfo(ShGeometryInstance &dst);
    void WriteInfoForNextUsage(
        VertexCollectorFilterTypeFlags flags, uint64_t geomUniqueID,
        uint32_t currentGlobalGeomIndex, uint32_t simpleIndex, const ShGeometryInstance &src);

private:
    VkDevice device;

    uint32_t staticGeomCount;
    uint32_t dynamicGeomCount;

    Buffer geomStaging[MAX_FRAMES_IN_FLIGHT];
    VkDeviceSize geomBufferByteSize = 0;
    VkDeviceSize matchPrevByteSize = 0;
    std::unique_ptr<int32_t[]> matchPrevShadow;
    mutable std::mutex staticMaterialMutex;
    MatchPrevCopyInfo matchPrevCopyInfo;
    std::atomic<uint64_t> staticContentRevision{ 0 };
    uint64_t staticMatchPrevRevision = 0;

    std::vector<uint32_t> copyRegionLowerBounds[MAX_FRAMES_IN_FLIGHT];
    std::vector<uint32_t> copyRegionUpperBounds[MAX_FRAMES_IN_FLIGHT];
    std::vector<ShGeometryInstance> staticGeomShadow;
    std::vector<uint32_t> staticDirtyIndices[MAX_FRAMES_IN_FLIGHT];
    std::vector<uint8_t> staticDirtyMarked[MAX_FRAMES_IN_FLIGHT];

    std::vector<VertexCollectorFilterTypeFlags> geomType;

    std::vector<uint32_t> simpleToLocalIndex;

    ShGeometryInstance *mappedGeomStaging[MAX_FRAMES_IN_FLIGHT] = {};
    std::unique_ptr<ShGeometryInstance[]> hostStaging[MAX_FRAMES_IN_FLIGHT];

    FlatUidTable<kDynamicFrameInfoCapacity> dynamicFrameKeys[MAX_FRAMES_IN_FLIGHT];
    std::unique_ptr<GeomFrameInfo[]> dynamicFrameValues[MAX_FRAMES_IN_FLIGHT];
    rgl::unordered_map<uint64_t, GeomFrameInfo> movableIDToGeomFrameInfo;
    FlatUidTable<kInstancedFrameInfoCapacity> instancedFrameKeys[MAX_FRAMES_IN_FLIGHT];
    std::unique_ptr<GeomFrameInfo[]> instancedFrameValues[MAX_FRAMES_IN_FLIGHT];
    uint32_t instancedGeomCount[MAX_FRAMES_IN_FLIGHT] = {};
    uint32_t maxInstancedMatchPrevCount = 0;
};

}
