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
#include <atomic>

#include "ASBuilder.h"
#include "AutoBuffer.h"
#include "CommandBufferManager.h"
#include "GlobalUniform.h"
#include "ScratchBuffer.h"
#include "TextureManager.h"
#include "VertexCollector.h"
#include "ASComponent.h"

namespace qray
{

struct ShVertPreprocessing;

class ASManager
{
public:
    struct TLASPrepareResult
    {
        /* must match MAX_TOP_LEVEL_INSTANCE_COUNT (the asserts in ASManager.cpp pin it) */
        VkAccelerationStructureInstanceKHR instances[61];
        uint32_t instanceCount;
    };

    struct InstancedMeshRecord
    {
        uint64_t meshKey = 0;
        uint32_t baseVertex = 0;
        uint32_t vertexCount = 0;
        uint32_t baseIndex = UINT32_MAX;
        uint32_t indexCount = 0;
        bool     opaque = true;
        bool     hasSubdBakedNormals = false;
        float    localMin[3] = {};
        float    localMax[3] = {};
        uint32_t generation = 0;
    };

    struct PendingInstancedMeshUpload
    {
        uint64_t              meshKey = 0;
        uint32_t              baseVertex = 0;
        uint32_t              baseIndex = UINT32_MAX;
        bool                  opaque = true;
        std::vector<ShVertex> vertices;
        std::vector<uint32_t> indices;
        uint32_t              generation = 0;
    };

    struct InstancedFrameDraw
    {
        uint64_t                       meshKey = 0;
        uint32_t                       slotIndex = 0;
        VertexCollectorFilterTypeFlags filterFlags = 0;
        QrTransform                    transform = {};
        uint32_t                       baseVertex = 0;
        uint32_t                       baseIndex = UINT32_MAX;
        uint32_t                       vertexCount = 0;
        uint32_t                       indexCount = 0;
        float                          localMin[3] = {};
        float                          localMax[3] = {};
    };

    struct InstancedGeometryReservation
    {
        uint32_t                       instancedSlotIndex = UINT32_MAX;
        VertexCollectorFilterTypeFlags geomFlags = 0;
        uint32_t                       baseVertex = 0;
        uint32_t                       baseIndex = UINT32_MAX;
        uint32_t                       vertexCount = 0;
        uint32_t                       indexCount = UINT32_MAX;
        bool                           hasSubdBakedNormals = false;
        float                          localMin[3] = {};
        float                          localMax[3] = {};
    };

public:
    ASManager(VkDevice device,
              std::shared_ptr<PhysicalDevice> physDevice,
              std::shared_ptr<MemoryAllocator> allocator,
              std::shared_ptr<CommandBufferManager> cmdManager,
              std::shared_ptr<TextureManager> textureManager,
              std::shared_ptr<GeomInfoManager> geomInfoManager);
    ~ASManager();

    ASManager(const ASManager& other) = delete;
    ASManager(ASManager&& other) noexcept = delete;
    ASManager& operator=(const ASManager& other) = delete;
    ASManager& operator=(ASManager&& other) noexcept = delete;


    void BeginStaticGeometry();
    uint32_t AddStaticGeometry(uint32_t frameIndex, const QrGeometryUploadInfo &info,
                               bool waterNormalsPreSmoothed = false);
    uint32_t AddStaticLiquidGeometry(uint32_t frameIndex, const QrGeometryUploadInfo &info,
                                     LiquidWaveGeomSlotMeta &outSlotMeta);
    void SetLiquidWaveBuildResult(LiquidWaveBuildResult &&result);
    const LiquidWaveBuildResult &GetLiquidWaveBuildResult() const;
    void SubmitStaticGeometry();
    void ResetStaticGeometry();

    void BeginDynamicGeometry(VkCommandBuffer cmd, uint32_t frameIndex);
    std::array<MaterialTextures, 3> ResolveLayerMaterials(const QrLayeredMaterial &geomMaterial) const;
    uint32_t AddDynamicGeometry(uint32_t frameIndex, const QrGeometryUploadInfo &info,
                                bool waterNormalsPreSmoothed = false);
    bool TryReserveDynamicGeometry(
        uint32_t frameIndex,
        const QrGeometryUploadInfo &info,
        const rhi::DynamicDirtyLocalBounds *precomputedBounds,
        DynamicGeometryReservation &outReservation,
        const VertexCollector::GeometryBounds *precomputedWorldBounds = nullptr,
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
    bool TryAddInstancedGeometry(uint32_t frameIndex, const QrGeometryUploadInfo &info,
                                 bool allowCacheMiss,
                                 float outLocalMin[3], float outLocalMax[3]);
    bool TryReserveInstancedGeometry(
        uint32_t frameIndex,
        const QrGeometryUploadInfo &info,
        bool allowCacheMiss,
        InstancedGeometryReservation &outReservation);
    void PopulateInstancedGeometry(
        uint32_t frameIndex,
        const QrGeometryUploadInfo &info,
        std::span<const MaterialTextures, 3> materials,
        const InstancedGeometryReservation &reservation);
    void ResetInstancedMeshes();
    void ConsumePendingInstancedMeshUploads(std::vector<PendingInstancedMeshUpload> &outUploads);
    const std::vector<InstancedFrameDraw> &GetInstancedFrameDraws(uint32_t frameIndex) const;
    void AppendInstancedShadowDrawInfos(uint32_t frameIndex,
                                        std::vector<VertexCollector::GeometryDrawInfo> &out) const;
    uint32_t GetInstancedMeshCount() const;
    uint32_t GetInstancedGeneration() const;


    void UpdateStaticMovableTransform(uint32_t simpleIndex, const QrUpdateTransformInfo &updateInfo);

    void UpdateStaticTexCoords(uint32_t simpleIndex, const QrUpdateTexCoordsInfo &texCoordsInfo);

    bool UpdateStaticMaterial(uint32_t simpleIndex, const QrGeometryMaterialUpdateInfo &updateInfo);


    std::pair<TLASPrepareResult, ShVertPreprocessing> PrepareForBuildingTLAS(
        uint32_t frameIndex,
        ShGlobalUniform &uniformData,
        uint32_t uniformData_rayCullMaskWorld,
        bool allowGeometryWithSkyFlag,
        bool disableRTGeometry) const;
    void BuildTLAS(
        VkCommandBuffer cmd, uint32_t frameIndex,
        const TLASPrepareResult &info);


    void CopyDynamicDataToPrevBuffers(VkCommandBuffer cmd, uint32_t frameIndex);


    VkDescriptorSet GetBuffersDescSet(uint32_t frameIndex) const;
    VkDescriptorSet GetTLASDescSet(uint32_t frameIndex) const;

    VkDescriptorSetLayout GetBuffersDescSetLayout() const;
    VkDescriptorSetLayout GetTLASDescSetLayout() const;

    const std::shared_ptr<VertexCollector> &GetStaticCollector() const;
    const std::shared_ptr<VertexCollector> &GetDynamicCollector(uint32_t frameIndex) const;

    const std::shared_ptr<GeomInfoManager> &GetGeomInfoManager() const;

    const std::vector<std::unique_ptr<BLASComponent>> &GetStaticBlasComponents() const;
    VkBuffer GetInstanceBuffer() const;
    VkDeviceSize GetInstanceBufferSize() const;

    static bool GetTLASInstanceForFilter(VertexCollectorFilterTypeFlags filter,
                                         uint32_t rayCullMaskWorld,
                                         bool allowGeometryWithSkyFlag,
                                         VkAccelerationStructureInstanceKHR &instance);

    uint32_t GetStaticGeneration() const;
    uint32_t GetStaticMovableRevision() const;
    bool HasInstancedSubsurfaceGeometries(uint32_t frameIndex) const;
    uint32_t GetSceneFeatureFlags(uint32_t frameIndex) const;

private:
    void CreateDescriptors();
    void UpdateBufferDescriptors(uint32_t frameIndex);
    void UpdateASDescriptors(uint32_t frameIndex);

    static bool SetupTLASInstanceFromBLAS(
        const BLASComponent &as,
        uint32_t rayCullMaskWorld,
        bool allowGeometryWithSkyFlag,
        VkAccelerationStructureInstanceKHR &instance);

    bool CacheNewInstancedMesh(const QrGeometryUploadInfo &info, const InstancedMeshRecord **outRecord);

private:
    VkDevice device;
    std::shared_ptr<MemoryAllocator> allocator;

    VkFence staticCopyFence;

    std::shared_ptr<VertexCollector> collectorStatic;
    std::shared_ptr<VertexCollector> collectorDynamic[MAX_FRAMES_IN_FLIGHT];
    Buffer previousDynamicPositions;
    Buffer previousDynamicIndices;

    std::shared_ptr<ScratchBuffer> scratchBuffer;
    std::shared_ptr<ASBuilder> asBuilder;

    std::shared_ptr<CommandBufferManager> cmdManager;
    std::shared_ptr<TextureManager> textureMgr;
    std::shared_ptr<GeomInfoManager> geomInfoMgr;

    std::vector<std::unique_ptr<BLASComponent>> allStaticBlas;
    std::vector<std::unique_ptr<BLASComponent>> allDynamicBlas[MAX_FRAMES_IN_FLIGHT];

    uint32_t staticGeneration = 0;
    std::atomic<uint32_t> staticMovableRevision{0};

    uint32_t instancedVertexFloor = 0;
    uint32_t instancedIndexFloor = 0;
    std::atomic<uint32_t> instancedGeneration{1};
    rgl::unordered_map<uint64_t, InstancedMeshRecord> instancedMeshes;
    std::vector<PendingInstancedMeshUpload> pendingInstancedUploads;
    std::vector<InstancedFrameDraw> instancedFrameDraws[MAX_FRAMES_IN_FLIGHT];
    std::atomic<bool> instancedFrameHasSubsurface[MAX_FRAMES_IN_FLIGHT] = {};
    std::atomic<uint32_t> instancedFeatureMask[MAX_FRAMES_IN_FLIGHT] = {};

    VkAccelerationStructureBuildSizesInfoKHR tlasBuildSizes[MAX_FRAMES_IN_FLIGHT] = {};
    uint32_t tlasBuildSizesInstanceCount[MAX_FRAMES_IN_FLIGHT] = {};
    bool tlasBuildSizesValid[MAX_FRAMES_IN_FLIGHT] = {};

    std::unique_ptr<AutoBuffer> instanceBuffer;
    std::unique_ptr<TLASComponent> tlas[MAX_FRAMES_IN_FLIGHT];

    VkDescriptorPool descPool;

    VkDescriptorSetLayout buffersDescSetLayout;
    VkDescriptorSet buffersDescSets[MAX_FRAMES_IN_FLIGHT];

    VkDescriptorSetLayout asDescSetLayout;
    VkDescriptorSet asDescSets[MAX_FRAMES_IN_FLIGHT];
    VkAccelerationStructureKHR asDescHandles[MAX_FRAMES_IN_FLIGHT] = {};
};

}
