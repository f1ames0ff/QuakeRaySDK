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

#include "Scene.h"
#include "GeometryBounds.h"
#include "Generated/ShaderCommonC.h"
#include "QrException.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <limits>

using namespace qray;

namespace
{
    void AtomicMinFloat(std::atomic<uint32_t> &target, float value) noexcept
    {
        if (!std::isfinite(value))
        {
            return;
        }
        uint32_t curBits = target.load(std::memory_order_relaxed);
        while (value < std::bit_cast<float>(curBits))
        {
            const uint32_t desiredBits = std::bit_cast<uint32_t>(value);
            if (target.compare_exchange_weak(
                    curBits, desiredBits, std::memory_order_release, std::memory_order_relaxed))
            {
                return;
            }
        }
    }

    void AtomicMaxFloat(std::atomic<uint32_t> &target, float value) noexcept
    {
        if (!std::isfinite(value))
        {
            return;
        }
        uint32_t curBits = target.load(std::memory_order_relaxed);
        while (value > std::bit_cast<float>(curBits))
        {
            const uint32_t desiredBits = std::bit_cast<uint32_t>(value);
            if (target.compare_exchange_weak(
                    curBits, desiredBits, std::memory_order_release, std::memory_order_relaxed))
            {
                return;
            }
        }
    }
}

qray::Scene::Scene(
    VkDevice _device,
    std::shared_ptr<PhysicalDevice> _physDevice,
    std::shared_ptr<MemoryAllocator> &_allocator,
    std::shared_ptr<CommandBufferManager> &_cmdManager,
    std::shared_ptr<TextureManager> &_textureManager)
:
    isRecordingStatic(false),
    submittedStaticInCurrentFrame(false),
    staticAabbInitialized(false)
{
    const float maxF = std::numeric_limits<float>::max();
    staticAabbMin[0] = staticAabbMin[1] = staticAabbMin[2] = maxF;
    staticAabbMax[0] = staticAabbMax[1] = staticAabbMax[2] = -maxF;
    ResetDynamicAabb();

    VertexCollectorFilterTypeFlags_Init();

    lightManager = std::make_shared<LightManager>(_device, _allocator, _textureManager->GetTalCdfBuffer());
    geomInfoMgr = std::make_shared<GeomInfoManager>(_device, _allocator);

    asManager = std::make_shared<ASManager>(_device, _physDevice, _allocator, _cmdManager, _textureManager, geomInfoMgr);
}

qray::Scene::~Scene()
{
}

void qray::Scene::PrepareForFrame(VkCommandBuffer cmd, uint32_t frameIndex)
{
    dynamicUniqueIDToSimpleIndex.ResetForNextGeneration();
    ResetDynamicAabb();

    geomInfoMgr->PrepareForFrame(frameIndex);
    lightManager->PrepareForFrame(cmd, frameIndex);

    asManager->BeginDynamicGeometry(cmd, frameIndex);
}

uint32_t qray::Scene::GetVertexPreprocessingMode() const
{
    return submittedStaticInCurrentFrame
        ? VERT_PREPROC_MODE_ALL
        : VERT_PREPROC_MODE_ONLY_DYNAMIC;
}

void qray::Scene::RecordBoundsScan(uint64_t durationNs, uint32_t vertexCount)
{
    boundsScanSumNs.fetch_add(durationNs, std::memory_order_relaxed);
    boundsScanCalls.fetch_add(1, std::memory_order_relaxed);
    boundsScanVerts.fetch_add(vertexCount, std::memory_order_relaxed);
}

bool qray::Scene::Upload(uint32_t frameIndex, const QrGeometryUploadInfo &uploadInfo)
{
    const std::chrono::steady_clock::time_point boundsStart = std::chrono::steady_clock::now();

    bool  localInit = false;
    float localMin[3] = {};
    float localMax[3] = {};
    AccumulateGeometryBounds(uploadInfo, localInit, localMin, localMax);

    RecordBoundsScan(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - boundsStart).count()),
        uploadInfo.vertexCount);

    return UploadWithBounds(frameIndex, uploadInfo, localInit, localMin, localMax);
}

static void MergeBoundsInto(bool &initialized, float dstMin[3], float dstMax[3],
                            const float localMin[3], const float localMax[3]) noexcept
{
    if (!initialized)
    {
        initialized = true;
        std::copy(localMin, localMin + 3, dstMin);
        std::copy(localMax, localMax + 3, dstMax);
    }
    else
    {
        for (int axis = 0; axis < 3; ++axis)
        {
            dstMin[axis] = std::min(dstMin[axis], localMin[axis]);
            dstMax[axis] = std::max(dstMax[axis], localMax[axis]);
        }
    }
}

void qray::Scene::MergeStaticBounds(const float localMin[3], const float localMax[3]) noexcept
{
    std::lock_guard<std::mutex> lock(aabbMutex);
    MergeBoundsInto(staticAabbInitialized, staticAabbMin, staticAabbMax, localMin, localMax);
}

void qray::Scene::ResetDynamicAabb() noexcept
{
    const uint32_t posInfBits = std::bit_cast<uint32_t>(std::numeric_limits<float>::infinity());
    const uint32_t negInfBits = std::bit_cast<uint32_t>(-std::numeric_limits<float>::infinity());
    dynamicAabbInitialized.store(false, std::memory_order_release);
    for (int axis = 0; axis < 3; ++axis)
    {
        dynamicAabbMin[axis].store(posInfBits, std::memory_order_relaxed);
        dynamicAabbMax[axis].store(negInfBits, std::memory_order_relaxed);
    }
}

bool qray::Scene::TryLoadDynamicAabb(float outMin[3], float outMax[3]) const noexcept
{
    if (!dynamicAabbInitialized.load(std::memory_order_acquire))
    {
        return false;
    }
    for (int axis = 0; axis < 3; ++axis)
    {
        outMin[axis] = std::bit_cast<float>(dynamicAabbMin[axis].load(std::memory_order_acquire));
        outMax[axis] = std::bit_cast<float>(dynamicAabbMax[axis].load(std::memory_order_acquire));
        if (!std::isfinite(outMin[axis]) || !std::isfinite(outMax[axis]) || outMin[axis] > outMax[axis])
        {
            return false;
        }
    }
    return true;
}

void qray::Scene::MergeDynamicBounds(const float localMin[3], const float localMax[3]) noexcept
{
    for (int axis = 0; axis < 3; ++axis)
    {
        if (!std::isfinite(localMin[axis]) || !std::isfinite(localMax[axis]) || localMin[axis] > localMax[axis])
        {
            return;
        }
    }
    for (int axis = 0; axis < 3; ++axis)
    {
        AtomicMinFloat(dynamicAabbMin[axis], localMin[axis]);
        AtomicMaxFloat(dynamicAabbMax[axis], localMax[axis]);
    }
    dynamicAabbInitialized.store(true, std::memory_order_release);
}

void qray::Scene::MergeInstancedBounds(
    const QrTransform &transform, const float localMin[3], const float localMax[3]) noexcept
{
    float worldMin[3] = {
        std::numeric_limits<float>::max(),
        std::numeric_limits<float>::max(),
        std::numeric_limits<float>::max(),
    };
    float worldMax[3] = {
        -std::numeric_limits<float>::max(),
        -std::numeric_limits<float>::max(),
        -std::numeric_limits<float>::max(),
    };
    const auto &m = transform.matrix;
    for (uint32_t corner = 0; corner < 8; corner++)
    {
        const float lx = (corner & 1u) ? localMax[0] : localMin[0];
        const float ly = (corner & 2u) ? localMax[1] : localMin[1];
        const float lz = (corner & 4u) ? localMax[2] : localMin[2];
        const float wx = m[0][0] * lx + m[0][1] * ly + m[0][2] * lz + m[0][3];
        const float wy = m[1][0] * lx + m[1][1] * ly + m[1][2] * lz + m[1][3];
        const float wz = m[2][0] * lx + m[2][1] * ly + m[2][2] * lz + m[2][3];
        worldMin[0] = std::min(worldMin[0], wx);
        worldMin[1] = std::min(worldMin[1], wy);
        worldMin[2] = std::min(worldMin[2], wz);
        worldMax[0] = std::max(worldMax[0], wx);
        worldMax[1] = std::max(worldMax[1], wy);
        worldMax[2] = std::max(worldMax[2], wz);
    }
    MergeDynamicBounds(worldMin, worldMax);
}

bool qray::Scene::TryReserveInstancedUpload(
    uint32_t frameIndex,
    const QrGeometryUploadInfo &uploadInfo,
    bool allowCacheMiss,
    ASManager::InstancedGeometryReservation &outReservation)
{
    if (isRecordingStatic)
    {
        throw QrException(QR_WRONG_FUNCTION_CALL, "Dynamic geometry must not be uploaded between qrStartNewScene and qrSubmitStaticGeometries calls");
    }

    if (dynamicUniqueIDToSimpleIndex.Size() + 1u >= kDynamicUniqueIdTableCapacity)
    {
        return false;
    }

    if (!asManager->TryReserveInstancedGeometry(frameIndex, uploadInfo, allowCacheMiss, outReservation))
    {
        return false;
    }

    MergeInstancedBounds(uploadInfo.transform, outReservation.localMin, outReservation.localMax);

    bool insertedNew = false;
    const bool inserted = dynamicUniqueIDToSimpleIndex.TryInsertOrAssign(
        uploadInfo.uniqueID, UINT32_MAX, &insertedNew);
    (void)insertedNew;
    return inserted;
}

void qray::Scene::PopulateInstancedUpload(
    uint32_t frameIndex,
    const QrGeometryUploadInfo &uploadInfo,
    std::span<const MaterialTextures, 3> materials,
    const ASManager::InstancedGeometryReservation &reservation)
{
    asManager->PopulateInstancedGeometry(frameIndex, uploadInfo, materials, reservation);
}

bool qray::Scene::TryUploadInstancedImpl(uint32_t frameIndex, const QrGeometryUploadInfo &uploadInfo, bool allowCacheMiss)
{
    ASManager::InstancedGeometryReservation reservation = {};
    if (!TryReserveInstancedUpload(frameIndex, uploadInfo, allowCacheMiss, reservation))
    {
        return false;
    }

    const std::array<MaterialTextures, 3> materials =
        asManager->ResolveLayerMaterials(uploadInfo.geomMaterial);
    PopulateInstancedUpload(frameIndex, uploadInfo, materials, reservation);
    return true;
}

bool qray::Scene::TryUploadInstancedCached(uint32_t frameIndex, const QrGeometryUploadInfo &uploadInfo)
{
    return TryUploadInstancedImpl(frameIndex, uploadInfo, false);
}

bool qray::Scene::TryUploadInstanced(uint32_t frameIndex, const QrGeometryUploadInfo &uploadInfo)
{
    return TryUploadInstancedImpl(frameIndex, uploadInfo, true);
}

void qray::Scene::ResetInstancedMeshes()
{
    asManager->ResetInstancedMeshes();
}

bool qray::Scene::TryReserveDynamicUpload(
    uint32_t frameIndex,
    const QrGeometryUploadInfo &uploadInfo,
    const DynamicUploadBounds &bounds,
    DynamicGeometryReservation &outReservation,
    bool isGpuSubd)
{
    if (isRecordingStatic)
    {
        throw QrException(QR_WRONG_FUNCTION_CALL, "Dynamic geometry must not be uploaded between qrStartNewScene and qrSubmitStaticGeometries calls");
    }

    if (dynamicUniqueIDToSimpleIndex.Size() + 1u >= kDynamicUniqueIdTableCapacity)
    {
        return false;
    }

    const rhi::DynamicDirtyLocalBounds *pDirty =
        bounds.localDirtyBounds.valid ? &bounds.localDirtyBounds : nullptr;
    VertexCollector::GeometryBounds worldBounds = {};
    if (bounds.localInit)
    {
        std::memcpy(worldBounds.aabbMin, bounds.localMin, sizeof(worldBounds.aabbMin));
        std::memcpy(worldBounds.aabbMax, bounds.localMax, sizeof(worldBounds.aabbMax));
        worldBounds.valid = true;
    }
    if (!asManager->TryReserveDynamicGeometry(
            frameIndex, uploadInfo, pDirty, outReservation,
            bounds.localInit ? &worldBounds : nullptr, isGpuSubd))
    {
        return false;
    }

    if (bounds.localInit)
    {
        MergeDynamicBounds(bounds.localMin, bounds.localMax);
    }

    bool insertedNew = false;
    const bool inserted = dynamicUniqueIDToSimpleIndex.TryInsertOrAssign(
        uploadInfo.uniqueID, outReservation.simpleIndex, &insertedNew);
    (void)insertedNew;
    return inserted;
}

void qray::Scene::PopulateDynamicUpload(
    uint32_t frameIndex,
    const QrGeometryUploadInfo &uploadInfo,
    std::span<const MaterialTextures, 3> materials,
    const DynamicGeometryReservation &reservation,
    bool waterNormalsPreSmoothed)
{
    asManager->PopulateDynamicGeometry(
        frameIndex, uploadInfo, materials, reservation, waterNormalsPreSmoothed);
}

void qray::Scene::PopulateDynamicUploadGpuSubd(
    uint32_t frameIndex,
    const QrGeometryUploadInfo &uploadInfo,
    std::span<const MaterialTextures, 3> materials,
    const DynamicGeometryReservation &reservation,
    bool bakedNormalBasis)
{
    asManager->PopulateDynamicGeometryGpuSubd(
        frameIndex, uploadInfo, materials, reservation, bakedNormalBasis);
}

bool qray::Scene::TryQueueStaticLiquidUpload(uint32_t frameIndex, const QrGeometryUploadInfo &uploadInfo,
                                             bool localInit, const float localMin[3], const float localMax[3],
                                             bool waterNormalsPreSmoothed)
{
    const QrParticleMediumKind liquidMedium = ClassifyStaticLiquidGeometry(uploadInfo);
    if (liquidMedium == QR_PARTICLE_MEDIUM_AIR)
    {
        return false;
    }

    QueuedStaticLiquidUpload queued;
    queued.sourceUniqueID = uploadInfo.uniqueID;
    queued.info = uploadInfo;
    queued.vertices.assign(uploadInfo.pVertices, uploadInfo.pVertices + uploadInfo.vertexCount);
    if (uploadInfo.indexCount > 0u && uploadInfo.pIndices != nullptr)
    {
        queued.indices.assign(uploadInfo.pIndices, uploadInfo.pIndices + uploadInfo.indexCount);
    }
    queued.hasLocalBounds = localInit;
    if (localInit)
    {
        queued.localMin = { { localMin[0], localMin[1], localMin[2] } };
        queued.localMax = { { localMax[0], localMax[1], localMax[2] } };
    }
    queued.medium = liquidMedium;
    queued.RefreshPointers();

    pendingStaticLiquids.push_back(std::move(queued));
    pendingStaticLiquidFrameIndices.push_back(frameIndex);
    pendingStaticLiquidPreSmoothed.push_back(waterNormalsPreSmoothed ? 1u : 0u);
    pendingStaticLiquidUniqueIDs.insert(uploadInfo.uniqueID);
    return true;
}
bool qray::Scene::UploadWithBounds(uint32_t frameIndex, const QrGeometryUploadInfo &uploadInfo,
                                   bool localInit, const float localMin[3], const float localMax[3],
                                   bool waterNormalsPreSmoothed)
{
    if (uploadInfo.geomType == QR_GEOMETRY_TYPE_DYNAMIC)
    {
        if (isRecordingStatic)
        {
            throw QrException(QR_WRONG_FUNCTION_CALL, "Dynamic geometry must not be uploaded between qrStartNewScene and qrSubmitStaticGeometries calls");
        }

        if (dynamicUniqueIDToSimpleIndex.Size() + 1u >= kDynamicUniqueIdTableCapacity)
        {
            return false;
        }

        if (localInit)
        {
            MergeDynamicBounds(localMin, localMax);
        }

        const uint32_t simpleIndex = asManager->AddDynamicGeometry(frameIndex, uploadInfo, waterNormalsPreSmoothed);

        if (simpleIndex != UINT32_MAX)
        {
            bool insertedNew = false;
            const bool inserted = dynamicUniqueIDToSimpleIndex.TryInsertOrAssign(
                uploadInfo.uniqueID, simpleIndex, &insertedNew);
            (void)insertedNew;
            return inserted;
        }
    }
    else
    {
        if (localInit)
        {
            MergeStaticBounds(localMin, localMax);
        }

        if (!isRecordingStatic)
        {
            throw QrException(QR_WRONG_FUNCTION_CALL, "Submitting static geometry is only allowed between qrStartNewScene and qrSubmitStaticGeometries calls");
        }

        if (TryQueueStaticLiquidUpload(frameIndex, uploadInfo, localInit, localMin, localMax,
                                       waterNormalsPreSmoothed))
        {
            return true;
        }

        const uint32_t simpleIndex = asManager->AddStaticGeometry(frameIndex, uploadInfo, waterNormalsPreSmoothed);

        if (simpleIndex != UINT32_MAX)
        {
            const auto inserted = staticUniqueIDToSimpleIndex.insert_or_assign(uploadInfo.uniqueID, simpleIndex);
            assert(inserted.second);
            (void)inserted;

            if (uploadInfo.geomType == QR_GEOMETRY_TYPE_STATIC_MOVABLE)
            {
                if (simpleIndex >= isMovableSimpleIndex.size())
                {
                    isMovableSimpleIndex.resize(size_t(simpleIndex) + 1u, 0u);
                }
                isMovableSimpleIndex[simpleIndex] = 1u;
            }

            return true;
        }
    }

    return false;
}

bool qray::Scene::HasAABB() const
{
    if (dynamicAabbInitialized.load(std::memory_order_acquire))
    {
        return true;
    }
    std::lock_guard<std::mutex> lock(aabbMutex);
    return staticAabbInitialized;
}

void qray::Scene::GetAABB(float outMin[3], float outMax[3]) const
{
    float dynMin[3] = {};
    float dynMax[3] = {};
    const bool hasDyn = TryLoadDynamicAabb(dynMin, dynMax);

    std::lock_guard<std::mutex> lock(aabbMutex);
    if (staticAabbInitialized && hasDyn)
    {
        for (int axis = 0; axis < 3; ++axis)
        {
            outMin[axis] = std::min(staticAabbMin[axis], dynMin[axis]);
            outMax[axis] = std::max(staticAabbMax[axis], dynMax[axis]);
        }
    }
    else if (staticAabbInitialized)
    {
        std::copy(staticAabbMin, staticAabbMin + 3, outMin);
        std::copy(staticAabbMax, staticAabbMax + 3, outMax);
    }
    else if (hasDyn)
    {
        std::copy(dynMin, dynMin + 3, outMin);
        std::copy(dynMax, dynMax + 3, outMax);
    }
    else
    {
        outMin[0] = outMin[1] = outMin[2] = 0.0f;
        outMax[0] = outMax[1] = outMax[2] = 0.0f;
    }
}

uint64_t qray::Scene::GetBoundsScanSumNs() const
{
    return boundsScanSumNs.load(std::memory_order_relaxed);
}

uint64_t qray::Scene::GetBoundsScanCalls() const
{
    return boundsScanCalls.load(std::memory_order_relaxed);
}

uint64_t qray::Scene::GetBoundsScanVerts() const
{
    return boundsScanVerts.load(std::memory_order_relaxed);
}

void qray::Scene::ResetBoundsScanStats()
{
    boundsScanSumNs.store(0, std::memory_order_relaxed);
    boundsScanCalls.store(0, std::memory_order_relaxed);
    boundsScanVerts.store(0, std::memory_order_relaxed);
}

bool qray::Scene::UpdateTransform(const QrUpdateTransformInfo &updateInfo)
{
    uint32_t simpleIndex;

    if (!TryGetStaticSimpleIndex(updateInfo.movableStaticUniqueID, &simpleIndex))
    {
        throw QrException(QR_CANT_UPDATE_TRANSFORM, "Can't find static geometry with unique ID=" + std::to_string(updateInfo.movableStaticUniqueID));
    }

    if (simpleIndex >= isMovableSimpleIndex.size() || isMovableSimpleIndex[simpleIndex] == 0u)
    {
        throw QrException(QR_CANT_UPDATE_TRANSFORM, "Static geometry with unique ID=" + std::to_string(updateInfo.movableStaticUniqueID) + " isn't movable");
    }

    asManager->UpdateStaticMovableTransform(simpleIndex, updateInfo);

    return true;
}

bool qray::Scene::UpdateTexCoords(const QrUpdateTexCoordsInfo &texCoordsInfo)
{
    uint32_t simpleIndex;

    if (!TryGetStaticSimpleIndex(texCoordsInfo.staticUniqueID, &simpleIndex))
    {
        throw QrException(QR_CANT_UPDATE_TEXCOORDS, "Can't find static geometry with unique ID=" + std::to_string(texCoordsInfo.staticUniqueID));
    }

    asManager->UpdateStaticTexCoords(simpleIndex, texCoordsInfo);
    return true;
}

bool qray::Scene::UpdateMaterial(const QrGeometryMaterialUpdateInfo &updateInfo)
{
    if (isRecordingStatic)
    {
        throw QrException(QR_WRONG_FUNCTION_CALL,
                          "Static geometry materials must not be updated between qrBeginStaticGeometries and qrSubmitStaticGeometries calls");
    }

    bool found = false;
    uint32_t primarySimpleIndex = UINT32_MAX;
    if (TryGetStaticSimpleIndex(updateInfo.staticUniqueID, &primarySimpleIndex))
    {
        found = true;
        if (!asManager->UpdateStaticMaterial(primarySimpleIndex, updateInfo))
        {
            throw QrException(QR_CANT_UPDATE_MATERIAL,
                              "Incompatible material update for static geometry with unique ID=" +
                                  std::to_string(updateInfo.staticUniqueID));
        }
    }

    const auto extraIt = staticUniqueIDToExtraSimpleIndices.find(updateInfo.staticUniqueID);
    if (extraIt != staticUniqueIDToExtraSimpleIndices.end())
    {
        for (uint32_t extraSimpleIndex : extraIt->second)
        {
            found = true;
            if (!asManager->UpdateStaticMaterial(extraSimpleIndex, updateInfo))
            {
                throw QrException(QR_CANT_UPDATE_MATERIAL,
                                  "Incompatible material update for split static geometry with unique ID=" +
                                      std::to_string(updateInfo.staticUniqueID));
            }
        }
    }

    if (!found)
    {
        throw QrException(QR_CANT_UPDATE_MATERIAL,
                          "Can't find static geometry with unique ID=" +
                              std::to_string(updateInfo.staticUniqueID));
    }
    return true;
}

namespace
{

void RecordStaticLiquidSimpleIndex(
    rgl::unordered_map<uint64_t, uint32_t> &primaryMap,
    rgl::unordered_map<uint64_t, std::vector<uint32_t>> &extraMap,
    uint64_t uniqueID,
    uint64_t sourceUniqueID,
    uint32_t simpleIndex)
{
    if (simpleIndex == UINT32_MAX)
    {
        return;
    }
    const auto [it, inserted] = primaryMap.emplace(uniqueID, simpleIndex);
    (void)it;
    if (!inserted)
    {
        const uint64_t ownerId = sourceUniqueID != 0u ? sourceUniqueID : uniqueID;
        extraMap[ownerId].push_back(simpleIndex);
    }
    else if (sourceUniqueID != 0u && sourceUniqueID != uniqueID)
    {
        extraMap[sourceUniqueID].push_back(simpleIndex);
    }
}

} // namespace

void qray::Scene::FlushPendingStaticLiquids(const float sceneUp[3])
{
    if (pendingStaticLiquids.empty())
    {
        asManager->SetLiquidWaveBuildResult(LiquidWaveBuildResult{});
        return;
    }

    const uint32_t fallbackFrameIndex =
        pendingStaticLiquidFrameIndices.empty() ? 0u : pendingStaticLiquidFrameIndices.front();
    bool allPreSmoothed = true;
    for (uint8_t flag : pendingStaticLiquidPreSmoothed)
    {
        allPreSmoothed = allPreSmoothed && (flag != 0u);
    }

    LiquidWaveBuildResult waveResult = BuildSubdividedLiquidStaticMeshes(pendingStaticLiquids, sceneUp);
    size_t batchCursor = 0u;

    for (size_t i = 0; i < waveResult.outputs.size(); i++)
    {
        QueuedStaticLiquidUpload &out = waveResult.outputs[i];
        out.RefreshPointers();
        const bool isWave = (i < waveResult.outputIsWaveSurface.size()) && waveResult.outputIsWaveSurface[i];

        if (isWave && batchCursor < waveResult.batches.size())
        {
            LiquidWaveGeomSlotMeta slotMeta = {};
            const uint32_t simpleIndex =
                asManager->AddStaticLiquidGeometry(fallbackFrameIndex, out.info, slotMeta);
            LiquidWaveBatchMeta &meta = waveResult.batches[batchCursor++];

            if (simpleIndex != UINT32_MAX)
            {
                RecordStaticLiquidSimpleIndex(
                    staticUniqueIDToSimpleIndex, staticUniqueIDToExtraSimpleIndices,
                    out.info.uniqueID, out.sourceUniqueID, simpleIndex);
                meta.baseSlot0Vertex = slotMeta.baseSlot0Vertex;
                meta.ringStrideVertices = slotMeta.ringStrideVertices;
                meta.filter = slotMeta.filter;
                meta.filterGeomIndex = slotMeta.filterGeomIndex;

                const uint32_t endVert = std::min(meta.restVertexOffset + meta.restVertexCount,
                                                  static_cast<uint32_t>(waveResult.restVertices.size()));
                for (uint32_t rv = meta.restVertexOffset; rv < endVert; rv++)
                {
                    waveResult.restVertices[rv].dstBaseSlot0Vertex =
                        slotMeta.baseSlot0Vertex + (rv - meta.restVertexOffset);
                    waveResult.restVertices[rv].ringStrideVertices = slotMeta.ringStrideVertices;
                }
            }
            else
            {
                meta.restVertexCount = 0u;
                const uint32_t fallbackSimple = asManager->AddStaticGeometry(fallbackFrameIndex, out.info, true);
                RecordStaticLiquidSimpleIndex(
                    staticUniqueIDToSimpleIndex, staticUniqueIDToExtraSimpleIndices,
                    out.info.uniqueID, out.sourceUniqueID, fallbackSimple);
            }
        }
        else
        {
            const uint32_t simpleIndex =
                asManager->AddStaticGeometry(fallbackFrameIndex, out.info, allPreSmoothed);
            RecordStaticLiquidSimpleIndex(
                staticUniqueIDToSimpleIndex, staticUniqueIDToExtraSimpleIndices,
                out.info.uniqueID, out.sourceUniqueID, simpleIndex);
        }
    }

    asManager->SetLiquidWaveBuildResult(std::move(waveResult));
    pendingStaticLiquids.clear();
    pendingStaticLiquidFrameIndices.clear();
    pendingStaticLiquidPreSmoothed.clear();
    pendingStaticLiquidUniqueIDs.clear();
}

void qray::Scene::SubmitStatic(const float sceneUp[3])
{
    if (!isRecordingStatic)
    {
        asManager->BeginStaticGeometry();
    }

    FlushPendingStaticLiquids(sceneUp);
    asManager->SubmitStaticGeometry();
    isRecordingStatic = false;

    submittedStaticInCurrentFrame = true;
}

void qray::Scene::StartNewStatic()
{
    if (isRecordingStatic)
    {
        throw QrException(QR_WRONG_FUNCTION_CALL, "qrStartNewScene must be called only once before qrSubmitStaticGeometries");
    }

    isRecordingStatic = true;
    asManager->BeginStaticGeometry();
    lightManager->Reset();

    {
        const float maxF = std::numeric_limits<float>::max();
        std::lock_guard<std::mutex> lock(aabbMutex);
        staticAabbInitialized = false;
        staticAabbMin[0] = staticAabbMin[1] = staticAabbMin[2] = maxF;
        staticAabbMax[0] = staticAabbMax[1] = staticAabbMax[2] = -maxF;
    }
    ResetDynamicAabb();

    staticUniqueIDToSimpleIndex.clear();
    staticUniqueIDToExtraSimpleIndices.clear();
    dynamicUniqueIDToSimpleIndex.ResetForNextGeneration();
    isMovableSimpleIndex.clear();
    pendingStaticLiquids.clear();
    pendingStaticLiquidFrameIndices.clear();
    pendingStaticLiquidPreSmoothed.clear();
    pendingStaticLiquidUniqueIDs.clear();
}

const std::shared_ptr<ASManager> &qray::Scene::GetASManager()
{
    return asManager;
}

const std::shared_ptr<LightManager> &qray::Scene::GetLightManager()
{
    return lightManager;
}

bool qray::Scene::DoesUniqueIDExist(uint64_t uniqueID) const
{
    return
        staticUniqueIDToSimpleIndex.find(uniqueID) != staticUniqueIDToSimpleIndex.end() ||
        pendingStaticLiquidUniqueIDs.find(uniqueID) != pendingStaticLiquidUniqueIDs.end() ||
        dynamicUniqueIDToSimpleIndex.Contains(uniqueID);
}

bool qray::Scene::DoesDynamicUniqueIDExist(uint64_t uniqueID) const
{
    return dynamicUniqueIDToSimpleIndex.Contains(uniqueID);
}

bool qray::Scene::TryGetStaticSimpleIndex(uint64_t uniqueID, uint32_t *result) const
{
    const auto f = staticUniqueIDToSimpleIndex.find(uniqueID);

    if (f != staticUniqueIDToSimpleIndex.end())
    {
        *result = f->second;
        return true;
    }

    return false;
}

void qray::Scene::UploadLight(uint32_t frameIndex, const QrDirectionalLightUploadInfo &lightInfo)
{
    lightManager->AddDirectionalLight(frameIndex, lightInfo);
}

void qray::Scene::UploadLight(uint32_t frameIndex, const QrSphericalLightUploadInfo &lightInfo)
{
    lightManager->AddSphericalLight(frameIndex, lightInfo);
}

void qray::Scene::UploadLight(uint32_t frameIndex, const QrPolygonalLightUploadInfo &lightInfo)
{
    lightManager->AddPolygonalLight(frameIndex, lightInfo);
}

void qray::Scene::UploadLight(uint32_t frameIndex, const QrTexturedAreaLightUploadInfo &lightInfo, uint32_t textureIndex)
{
    lightManager->AddTexturedAreaLight(frameIndex, lightInfo, textureIndex);
}

void qray::Scene::UploadLight(uint32_t frameIndex, const QrSpotLightUploadInfo &lightInfo)
{
    lightManager->AddSpotlight(frameIndex, lightInfo);
}

bool qray::Scene::UploadDtalGroups(uint32_t frameIndex, const QrDtalGroupUploadBatch &batch,
                                   const uint32_t *pTextureIndices)
{
    return lightManager->AddDtalGroups(frameIndex, batch, pTextureIndices);
}

void qray::Scene::BeginDeferredLightUploads(uint32_t slot)
{
    lightManager->BeginDeferredUploads(slot);
}

void qray::Scene::EndDeferredLightUploads()
{
    lightManager->EndDeferredUploads();
}

void qray::Scene::FlushDeferredLightUploads()
{
    lightManager->FlushDeferredUploads();
}
