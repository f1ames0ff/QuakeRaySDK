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

#include "ASManager.h"
#include "FlatUidTable.h"
#include "LightManager.h"
#include "LiquidWaveMesh.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <unordered_set>
#include <vector>

namespace qray
{

class Scene
{
public:
    struct DynamicUploadBounds
    {
        bool                         localInit = false;
        float                        localMin[3] = {};
        float                        localMax[3] = {};
        rhi::DynamicDirtyLocalBounds localDirtyBounds = {};
    };

    explicit Scene(
        VkDevice device,
        std::shared_ptr<PhysicalDevice> physDevice,
        std::shared_ptr<MemoryAllocator> &allocator,
        std::shared_ptr<CommandBufferManager> &cmdManager,
        std::shared_ptr<TextureManager> &textureManager);

    ~Scene();

    Scene(const Scene& other) = delete;
    Scene(Scene&& other) noexcept = delete;
    Scene& operator=(const Scene& other) = delete;
    Scene& operator=(Scene&& other) noexcept = delete;

    void PrepareForFrame(VkCommandBuffer cmd, uint32_t frameIndex);

    uint32_t GetVertexPreprocessingMode() const;
    void ConsumeStaticSubmittedFlag() { submittedStaticInCurrentFrame = false; }

    bool Upload(uint32_t frameIndex, const QrGeometryUploadInfo &uploadInfo);
    bool UploadWithBounds(uint32_t frameIndex, const QrGeometryUploadInfo &uploadInfo,
                          bool localAabbInitialized, const float localMin[3], const float localMax[3],
                          bool waterNormalsPreSmoothed = false);
    bool TryReserveDynamicUpload(uint32_t frameIndex, const QrGeometryUploadInfo &uploadInfo,
                                 const DynamicUploadBounds &bounds,
                                 DynamicGeometryReservation &outReservation,
                                 bool isGpuSubd = false);
    void PopulateDynamicUpload(uint32_t frameIndex, const QrGeometryUploadInfo &uploadInfo,
                               std::span<const MaterialTextures, 3> materials,
                               const DynamicGeometryReservation &reservation,
                               bool waterNormalsPreSmoothed = false);
    void PopulateDynamicUploadGpuSubd(uint32_t frameIndex, const QrGeometryUploadInfo &uploadInfo,
                                      std::span<const MaterialTextures, 3> materials,
                                      const DynamicGeometryReservation &reservation,
                                      bool bakedNormalBasis);
    bool TryUploadInstancedCached(uint32_t frameIndex, const QrGeometryUploadInfo &uploadInfo);
    bool TryUploadInstanced(uint32_t frameIndex, const QrGeometryUploadInfo &uploadInfo);
    bool TryReserveInstancedUpload(uint32_t frameIndex, const QrGeometryUploadInfo &uploadInfo,
                                   bool allowCacheMiss,
                                   ASManager::InstancedGeometryReservation &outReservation);
    void PopulateInstancedUpload(uint32_t frameIndex, const QrGeometryUploadInfo &uploadInfo,
                                 std::span<const MaterialTextures, 3> materials,
                                 const ASManager::InstancedGeometryReservation &reservation);
    void ResetInstancedMeshes();

    void RecordBoundsScan(uint64_t durationNs, uint32_t vertexCount);
    bool UpdateTransform(const QrUpdateTransformInfo &updateInfo);
    bool UpdateTexCoords(const QrUpdateTexCoordsInfo &texCoordsInfo);
    bool UpdateMaterial(const QrGeometryMaterialUpdateInfo &updateInfo);

    void UploadLight(uint32_t frameIndex, const QrSphericalLightUploadInfo &lightInfo);
    void UploadLight(uint32_t frameIndex, const QrPolygonalLightUploadInfo &lightInfo);
    void UploadLight(uint32_t frameIndex, const QrTexturedAreaLightUploadInfo &lightInfo, uint32_t textureIndex);
    void UploadLight(uint32_t frameIndex, const QrDirectionalLightUploadInfo &lightInfo);
    void UploadLight(uint32_t frameIndex, const QrSpotLightUploadInfo &lightInfo);
void BeginDeferredLightUploads(uint32_t slot);
void EndDeferredLightUploads();
void FlushDeferredLightUploads();
    bool UploadDtalGroups(uint32_t frameIndex, const QrDtalGroupUploadBatch &batch, const uint32_t *pTextureIndices);

    void SubmitStatic(const float sceneUp[3]);
    void StartNewStatic();

    const std::shared_ptr<ASManager> &GetASManager();
    const std::shared_ptr<LightManager> &GetLightManager();

    bool HasAABB() const;
    void GetAABB(float outMin[3], float outMax[3]) const;

    bool DoesUniqueIDExist(uint64_t uniqueID) const;
    bool DoesDynamicUniqueIDExist(uint64_t uniqueID) const;

    uint64_t GetBoundsScanSumNs() const;
    uint64_t GetBoundsScanCalls() const;
    uint64_t GetBoundsScanVerts() const;
    void ResetBoundsScanStats();

private:
    static constexpr uint32_t kDynamicUniqueIdTableCapacity = 32768;

    void MergeStaticBounds(const float localMin[3], const float localMax[3]) noexcept;
    void MergeDynamicBounds(const float localMin[3], const float localMax[3]) noexcept;
    void MergeInstancedBounds(const QrTransform &transform, const float localMin[3], const float localMax[3]) noexcept;
    void ResetDynamicAabb() noexcept;
    bool TryLoadDynamicAabb(float outMin[3], float outMax[3]) const noexcept;
    bool TryUploadInstancedImpl(uint32_t frameIndex, const QrGeometryUploadInfo &uploadInfo, bool allowCacheMiss);
    bool TryGetStaticSimpleIndex(uint64_t uniqueID, uint32_t *result) const;
    bool TryQueueStaticLiquidUpload(uint32_t frameIndex, const QrGeometryUploadInfo &uploadInfo,
                                    bool localInit, const float localMin[3], const float localMax[3],
                                    bool waterNormalsPreSmoothed);
    void FlushPendingStaticLiquids(const float sceneUp[3]);

private:
    std::shared_ptr<ASManager> asManager;
    std::shared_ptr<LightManager> lightManager;
    std::shared_ptr<GeomInfoManager> geomInfoMgr;

    FlatUidTable<kDynamicUniqueIdTableCapacity> dynamicUniqueIDToSimpleIndex;
    rgl::unordered_map<uint64_t, uint32_t> staticUniqueIDToSimpleIndex;
    rgl::unordered_map<uint64_t, std::vector<uint32_t>> staticUniqueIDToExtraSimpleIndices;
    std::vector<QueuedStaticLiquidUpload> pendingStaticLiquids;
    std::vector<uint32_t> pendingStaticLiquidFrameIndices;
    std::vector<uint8_t> pendingStaticLiquidPreSmoothed;
    std::unordered_set<uint64_t> pendingStaticLiquidUniqueIDs;

    std::atomic<uint64_t> boundsScanSumNs{0};
    std::atomic<uint64_t> boundsScanCalls{0};
    std::atomic<uint64_t> boundsScanVerts{0};

    std::vector<uint8_t> isMovableSimpleIndex;

    bool isRecordingStatic;
    bool submittedStaticInCurrentFrame;

    mutable std::mutex aabbMutex;
    float staticAabbMin[3];
    float staticAabbMax[3];
    bool  staticAabbInitialized;
    std::array<std::atomic<uint32_t>, 3> dynamicAabbMin{};
    std::array<std::atomic<uint32_t>, 3> dynamicAabbMax{};
    std::atomic<bool> dynamicAabbInitialized{false};
};

}
