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

#include "GeomInfoManager.h"

#include <algorithm>
#include <cstring>

#include "Matrix.h"
#include "VertexCollectorFilterType.h"
#include "Generated/ShaderCommonC.h"
#include "CmdLabel.h"

static_assert(sizeof(qray::ShGeometryInstance) % 16 == 0, "Std430 structs must be aligned by 16 bytes");

void qray::GeomInfoManager::InitFrameTables()
{
    const uint32_t maxGeoms = VertexCollectorFilterTypeFlags_GetAllBottomLevelGeomsCount();
    geomType.reserve(maxGeoms);
    simpleToLocalIndex.reserve(maxGeoms);

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        copyRegionLowerBounds[i].resize(MAX_TOP_LEVEL_INSTANCE_COUNT, UINT32_MAX);
        copyRegionUpperBounds[i].resize(MAX_TOP_LEVEL_INSTANCE_COUNT, 0);
        dynamicFrameValues[i] = std::make_unique<GeomFrameInfo[]>(kDynamicFrameInfoCapacity);
        instancedFrameValues[i] = std::make_unique<GeomFrameInfo[]>(kInstancedFrameInfoCapacity);
    }
}

qray::GeomInfoManager::GeomInfoManager(VkDevice _device, std::shared_ptr<MemoryAllocator> &_allocator) :
    device(_device),
    staticGeomCount(0),
    dynamicGeomCount(0)
{
    buffer = std::make_shared<AutoBuffer>(device, _allocator);
    matchPrev = std::make_shared<AutoBuffer>(device, _allocator);

    const uint32_t allBottomLevelGeomsCount = VertexCollectorFilterTypeFlags_GetAllBottomLevelGeomsCount();
    const uint32_t totalGeomsCount = allBottomLevelGeomsCount + MAX_INSTANCED_GEOMETRIES_COUNT;

    buffer->Create(
        totalGeomsCount * sizeof(qray::ShGeometryInstance),
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        "Geometry info buffer",
        MAX_FRAMES_IN_FLIGHT,
        true);

    matchPrev->Create(
        totalGeomsCount * sizeof(int32_t),
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
        "Match previous Geometry infos buffer");

    matchPrevShadow = std::make_unique<int32_t[]>(totalGeomsCount);
    memset(matchPrevShadow.get() + allBottomLevelGeomsCount, 0xFF, MAX_INSTANCED_GEOMETRIES_COUNT * sizeof(int32_t));

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        mappedGeomStaging[i] = static_cast<ShGeometryInstance *>(buffer->GetMapped(i));
    }

    InitFrameTables();
}

qray::GeomInfoManager::GeomInfoManager(HostMemoryTestTag) :
    device(VK_NULL_HANDLE),
    staticGeomCount(0),
    dynamicGeomCount(0)
{
    const uint32_t allBottomLevelGeomsCount = VertexCollectorFilterTypeFlags_GetAllBottomLevelGeomsCount();
    const uint32_t totalGeomsCount = allBottomLevelGeomsCount + MAX_INSTANCED_GEOMETRIES_COUNT;

    matchPrevShadow = std::make_unique<int32_t[]>(totalGeomsCount);
    std::memset(matchPrevShadow.get() + allBottomLevelGeomsCount, 0xFF, MAX_INSTANCED_GEOMETRIES_COUNT * sizeof(int32_t));

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        hostStaging[i] = std::make_unique<ShGeometryInstance[]>(totalGeomsCount);
        mappedGeomStaging[i] = hostStaging[i].get();
    }

    InitFrameTables();
}

qray::GeomInfoManager::~GeomInfoManager()
{
}

bool qray::GeomInfoManager::CopyFromStaging(VkCommandBuffer cmd, uint32_t frameIndex, bool insertBarrier)
{
    CmdLabel label(cmd, "Copying geom infos");

    const auto appendCopyRegion =
        [](VkBufferCopy *pCopyInfos, VkBufferMemoryBarrier *pBarriers, uint32_t &infoCount,
           VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size)
    {
        VkBufferCopy &copy = pCopyInfos[infoCount];
        copy = {};
        copy.srcOffset = offset;
        copy.dstOffset = offset;
        copy.size = size;

        VkBufferMemoryBarrier &barrier = pBarriers[infoCount];
        barrier = {};
        barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        barrier.buffer = buffer;
        barrier.offset = offset;
        barrier.size = size;

        infoCount++;
    };

    {
        VkBufferCopy copyInfos[MAX_TOP_LEVEL_INSTANCE_COUNT];
        VkBufferMemoryBarrier barriers[MAX_TOP_LEVEL_INSTANCE_COUNT];

        uint32_t infoCount = 0;

        for (auto cf : VertexCollectorFilterGroup_ChangeFrequency)
        {
            const uint64_t upperBoundSize = cf & VertexCollectorFilterTypeFlagBits::CF_DYNAMIC ?
                matchPrevCopyInfo.maxDynamicGeomCount * sizeof(int32_t) :
                matchPrevCopyInfo.maxStaticGeomCount * sizeof(int32_t);

            if (upperBoundSize == 0)
            {
                continue;
            }

            for (auto pt : VertexCollectorFilterGroup_PassThrough)
            {
                for (auto pm : VertexCollectorFilterGroup_PrimaryVisibility)
                {
                    const uint64_t offset =
                        VertexCollectorFilterTypeFlags_GetOffsetInGlobalArray(cf | pt | pm) * sizeof(int32_t);

                    const uint64_t size = std::min(
                        upperBoundSize,
                        VertexCollectorFilterTypeFlags_GetAmountInGlobalArray(cf | pt | pm) * sizeof(int32_t));

                    uint8_t *pDst = (uint8_t *)matchPrev->GetMapped(frameIndex);
                    const uint8_t *pSrc = (const uint8_t *)matchPrevShadow.get();

                    memcpy(pDst + offset, pSrc + offset, size);

                    appendCopyRegion(copyInfos, barriers, infoCount, matchPrev->GetDeviceLocal(), offset, size);
                }
            }
        }

        if (infoCount > 0)
        {
            matchPrev->CopyFromStaging(cmd, frameIndex, copyInfos, infoCount);

            if (insertBarrier)
            {
                vkCmdPipelineBarrier(
                    cmd,
                    VK_PIPELINE_STAGE_TRANSFER_BIT,
                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR,
                    0,
                    0, nullptr,
                    infoCount, barriers,
                    0, nullptr);
            }
        }
    }

    {
        std::lock_guard<std::mutex> lock(staticMaterialMutex);

        VkBufferCopy copyInfos[MAX_TOP_LEVEL_INSTANCE_COUNT];
        VkBufferMemoryBarrier barriers[MAX_TOP_LEVEL_INSTANCE_COUNT];

        uint32_t infoCount = 0;

        for (auto cf : VertexCollectorFilterGroup_ChangeFrequency)
        {
            for (auto pt : VertexCollectorFilterGroup_PassThrough)
            {
                for (auto pm : VertexCollectorFilterGroup_PrimaryVisibility)
                {
                    const uint32_t flagsId = VertexCollectorFilterTypeFlags_GetID(cf | pt | pm);

                    const uint32_t lower = copyRegionLowerBounds[frameIndex][flagsId];
                    const uint32_t upper = copyRegionUpperBounds[frameIndex][flagsId];

                    if (lower >= upper)
                    {
                        continue;
                    }

                    const uint64_t offset = sizeof(ShGeometryInstance) *
                        (uint64_t)(VertexCollectorFilterTypeFlags_GetOffsetInGlobalArray(cf | pt | pm) + lower);

                    const uint64_t size = sizeof(ShGeometryInstance) * (upper - lower);

                    appendCopyRegion(copyInfos, barriers, infoCount, buffer->GetDeviceLocal(), offset, size);
                }
            }
        }

        if (infoCount == 0)
        {
            return false;
        }

        buffer->CopyFromStaging(cmd, frameIndex, copyInfos, infoCount);

        if (insertBarrier)
        {
            vkCmdPipelineBarrier(
                cmd,
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR,
                0,
                0, nullptr,
                infoCount, barriers,
                0, nullptr);
        }
    }

    return true;
}

void qray::GeomInfoManager::ResetMatchPrevForGroup(uint32_t frameIndex, VertexCollectorFilterTypeFlags groupFlags)
{
    int32_t *prevIndexToCurIndex = matchPrevShadow.get();

    const uint32_t offsetInArray = VertexCollectorFilterTypeFlags_GetOffsetInGlobalArray(groupFlags);
    int32_t *toReset = prevIndexToCurIndex + offsetInArray;

    const uint32_t maxGeomCount = groupFlags & VertexCollectorFilterTypeFlagBits::CF_DYNAMIC ?
        dynamicGeomCount : staticGeomCount;

    const uint32_t resetCount = std::min(maxGeomCount, VertexCollectorFilterTypeFlags_GetAmountInGlobalArray(groupFlags));

    memset(toReset, 0xFF, resetCount * sizeof(int32_t));
}

void qray::GeomInfoManager::ResetOnlyDynamic(uint32_t frameIndex)
{
    typedef VertexCollectorFilterTypeFlagBits FT;

    if (dynamicGeomCount > 0)
    {
        geomType.resize(staticGeomCount);
        simpleToLocalIndex.resize(staticGeomCount);

        for (auto pt : VertexCollectorFilterGroup_PassThrough)
        {
            for (auto pm : VertexCollectorFilterGroup_PrimaryVisibility)
            {
                ResetMatchPrevForGroup(frameIndex, FT::CF_DYNAMIC | pt | pm);
            }
        }

        dynamicGeomCount = 0;
    }

    std::fill(copyRegionLowerBounds[frameIndex].begin(), copyRegionLowerBounds[frameIndex].end(), UINT32_MAX);
    std::fill(copyRegionUpperBounds[frameIndex].begin(), copyRegionUpperBounds[frameIndex].end(), 0);
}

void qray::GeomInfoManager::ResetWithStatic()
{
    std::lock_guard<std::mutex> lock(staticMaterialMutex);

    movableIDToGeomFrameInfo.clear();

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        for (auto cf : VertexCollectorFilterGroup_ChangeFrequency)
        {
            for (auto pt : VertexCollectorFilterGroup_PassThrough)
            {
                for (auto pm : VertexCollectorFilterGroup_PrimaryVisibility)
                {
                    ResetMatchPrevForGroup(i, cf | pt | pm);
                }
            }
        }
    }

    staticGeomCount = 0;
    dynamicGeomCount = 0;
    staticContentRevision.fetch_add(1u, std::memory_order_release);
    staticMatchPrevRevision++;

    geomType.clear();
    simpleToLocalIndex.clear();

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        dynamicFrameKeys[i].ResetForNextGeneration();
        ResetOnlyDynamic(i);
    }

    ResetInstanced();
}

void qray::GeomInfoManager::ResetInstanced()
{
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        instancedFrameKeys[i].ResetForNextGeneration();
        instancedGeomCount[i] = 0;
    }
    if (maxInstancedMatchPrevCount > 0)
    {
        memset(matchPrevShadow.get() + INSTANCED_GEOM_OFFSET, 0xFF, maxInstancedMatchPrevCount * sizeof(int32_t));
    }
}

uint32_t qray::GeomInfoManager::GetGlobalGeomIndex(uint32_t localGeomIndex, VertexCollectorFilterTypeFlags flags)
{
    return VertexCollectorFilterTypeFlags_GetOffsetInGlobalArray(flags) + localGeomIndex;
}

qray::ShGeometryInstance *qray::GeomInfoManager::GetGeomInfoAddressByGlobalIndex(
    uint32_t frameIndex, uint32_t globalGeomIndex)
{
    assert(frameIndex < MAX_FRAMES_IN_FLIGHT);
    return &mappedGeomStaging[frameIndex][globalGeomIndex];
}

uint32_t qray::GeomInfoManager::ConvertSimpleIndexToGlobal(uint32_t simpleIndex) const
{
    assert(simpleIndex < geomType.size());
    assert(geomType.size() == simpleToLocalIndex.size());

    const VertexCollectorFilterTypeFlags flags = geomType[simpleIndex];
    const uint32_t localGeomIndex = simpleToLocalIndex[simpleIndex];

    return GetGlobalGeomIndex(localGeomIndex, flags);
}

void qray::GeomInfoManager::PrepareForFrame(uint32_t frameIndex)
{
    std::lock_guard<std::mutex> lock(staticMaterialMutex);

    matchPrevCopyInfo.maxDynamicGeomCount = dynamicGeomCount;
    matchPrevCopyInfo.maxStaticGeomCount = staticGeomCount;

    dynamicFrameKeys[frameIndex].ResetForNextGeneration();
    ResetOnlyDynamic(frameIndex);

    instancedFrameKeys[frameIndex].ResetForNextGeneration();
    instancedGeomCount[frameIndex] = 0;
    if (maxInstancedMatchPrevCount > 0)
    {
        memset(matchPrevShadow.get() + INSTANCED_GEOM_OFFSET, 0xFF, maxInstancedMatchPrevCount * sizeof(int32_t));
    }

    for (const auto &entry : movableIDToGeomFrameInfo)
    {
        const GeomFrameInfo &info = entry.second;

        ShGeometryInstance *dst = GetGeomInfoAddressByGlobalIndex(frameIndex, info.prevGlobalGeomIndex);

        memcpy(dst->prevModel, info.model, sizeof(float) * 16);
        MarkMovableHasPrevInfo(*dst);
    }
}

uint32_t qray::GeomInfoManager::WriteGeomInfo(
    uint32_t frameIndex,
    uint64_t geomUniqueID,
    uint32_t localGeomIndex,
    VertexCollectorFilterTypeFlags flags,
    ShGeometryInstance &src)
{
    assert(src.baseVertexIndex % 3 == 0);
    assert(src.baseIndexIndex % 3 == 0);

    if (flags & VertexCollectorFilterTypeFlagBits::CF_DYNAMIC)
    {
        DynamicGeometryReservation reservation = {};
        const bool reserved = TryReserveDynamicGeomInfo(
            frameIndex, geomUniqueID, localGeomIndex, flags, reservation);
        assert(reserved);
        (void)reserved;

        PopulateDynamicGeomInfo(frameIndex, geomUniqueID, reservation, src);
        return reservation.simpleIndex;
    }

    std::lock_guard<std::mutex> lock(staticMaterialMutex);

    const uint32_t simpleIndex = GetCount();

    assert(simpleIndex == geomType.size());
    assert(geomType.size() == simpleToLocalIndex.size());

    geomType.push_back(flags);
    simpleToLocalIndex.push_back(localGeomIndex);

    assert(dynamicGeomCount == 0);
    assert(staticGeomCount == simpleIndex);
    staticGeomCount++;
    staticContentRevision.fetch_add(1u, std::memory_order_release);
    staticMatchPrevRevision++;

    const uint32_t globalGeomIndex = GetGlobalGeomIndex(localGeomIndex, flags);
    const uint32_t flagsId = VertexCollectorFilterTypeFlags_GetID(flags);

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        FillWithPrevFrameData(flags, geomUniqueID, globalGeomIndex, src, i);

        ShGeometryInstance *dst = GetGeomInfoAddressByGlobalIndex(i, globalGeomIndex);
        memcpy(dst, &src, sizeof(ShGeometryInstance));

        MarkGeomInfoIndexToCopy(i, localGeomIndex, flagsId);
    }

    WriteInfoForNextUsage(flags, geomUniqueID, globalGeomIndex, src, frameIndex);

    return simpleIndex;
}

bool qray::GeomInfoManager::CanReserveDynamicGeomInfo(uint32_t frameIndex) const noexcept
{
    return frameIndex < MAX_FRAMES_IN_FLIGHT &&
           GetCount() + 1u <= MAX_BOTTOM_LEVEL_GEOMETRIES_COUNT &&
           dynamicFrameKeys[frameIndex].Size() + 1u < kDynamicFrameInfoCapacity;
}

bool qray::GeomInfoManager::TryReserveDynamicGeomInfo(
    uint32_t frameIndex,
    uint64_t geomUniqueID,
    uint32_t localGeomIndex,
    VertexCollectorFilterTypeFlags flags,
    DynamicGeometryReservation &outReservation)
{
    if (!CanReserveDynamicGeomInfo(frameIndex) ||
        !(flags & VertexCollectorFilterTypeFlagBits::CF_DYNAMIC))
    {
        return false;
    }

    const uint32_t simpleIndex = GetCount();
    assert(simpleIndex == geomType.size());
    assert(geomType.size() == simpleToLocalIndex.size());
    assert(staticGeomCount <= simpleIndex);
    assert(dynamicGeomCount == simpleIndex - staticGeomCount);

    const uint32_t frameInfoSlot = dynamicFrameKeys[frameIndex].Size();
    bool insertedNew = false;
    if (!dynamicFrameKeys[frameIndex].TryInsertOrAssign(geomUniqueID, frameInfoSlot, &insertedNew))
    {
        return false;
    }
    assert(insertedNew);
    (void)insertedNew;

    std::lock_guard<std::mutex> lock(staticMaterialMutex);

    geomType.push_back(flags);
    simpleToLocalIndex.push_back(localGeomIndex);
    dynamicGeomCount++;

    const uint32_t globalGeomIndex = GetGlobalGeomIndex(localGeomIndex, flags);
    const uint32_t flagsId = VertexCollectorFilterTypeFlags_GetID(flags);
    MarkGeomInfoIndexToCopy(frameIndex, localGeomIndex, flagsId);

    outReservation.geomFlags = flags;
    outReservation.simpleIndex = simpleIndex;
    outReservation.localGeomIndex = localGeomIndex;
    outReservation.globalGeomIndex = globalGeomIndex;
    outReservation.frameInfoSlot = frameInfoSlot;
    return true;
}

void qray::GeomInfoManager::PopulateDynamicGeomInfo(
    uint32_t frameIndex,
    uint64_t geomUniqueID,
    const DynamicGeometryReservation &reservation,
    ShGeometryInstance &src)
{
    assert(frameIndex < MAX_FRAMES_IN_FLIGHT);
    assert(src.baseVertexIndex % 3 == 0);
    assert(src.baseIndexIndex % 3 == 0);
    assert(reservation.frameInfoSlot < kDynamicFrameInfoCapacity);

    static_assert(MAX_FRAMES_IN_FLIGHT == 2, "Assuming MAX_FRAMES_IN_FLIGHT==2");
    const uint32_t prevFrame = (frameIndex + 1u) % MAX_FRAMES_IN_FLIGHT;
    uint32_t prevSlot = 0;

    if (dynamicFrameKeys[prevFrame].Find(geomUniqueID, &prevSlot))
    {
        const GeomFrameInfo &prevInfo = dynamicFrameValues[prevFrame][prevSlot];
        if (prevInfo.vertexCount == src.vertexCount &&
            prevInfo.indexCount == src.indexCount)
        {
            src.prevBaseVertexIndex = prevInfo.baseVertexIndex;
            src.prevBaseIndexIndex = prevInfo.baseIndexIndex;
            std::memcpy(src.prevModel, prevInfo.model, sizeof(float) * 16);
            matchPrevShadow[prevInfo.prevGlobalGeomIndex] =
                static_cast<int32_t>(reservation.globalGeomIndex);
        }
        else
        {
            MarkNoPrevInfo(src);
        }
    }
    else
    {
        MarkNoPrevInfo(src);
    }

    ShGeometryInstance *dst = GetGeomInfoAddressByGlobalIndex(frameIndex, reservation.globalGeomIndex);
    std::memcpy(dst, &src, sizeof(ShGeometryInstance));

    GeomFrameInfo &nextInfo = dynamicFrameValues[frameIndex][reservation.frameInfoSlot];
    std::memcpy(nextInfo.model, src.model, sizeof(float) * 16);
    nextInfo.baseVertexIndex = src.baseVertexIndex;
    nextInfo.baseIndexIndex = src.baseIndexIndex;
    nextInfo.vertexCount = src.vertexCount;
    nextInfo.indexCount = src.indexCount;
    nextInfo.prevGlobalGeomIndex = reservation.globalGeomIndex;
}

void qray::GeomInfoManager::MarkGeomInfoIndexToCopy(uint32_t frameIndex, uint32_t localGeomIndex, uint32_t flagsId)
{
    assert(flagsId < MAX_TOP_LEVEL_INSTANCE_COUNT);

    copyRegionLowerBounds[frameIndex][flagsId] = std::min(localGeomIndex, copyRegionLowerBounds[frameIndex][flagsId]);
    copyRegionUpperBounds[frameIndex][flagsId] = std::max(localGeomIndex + 1, copyRegionUpperBounds[frameIndex][flagsId]);
}

void qray::GeomInfoManager::FillWithPrevFrameData(
    VertexCollectorFilterTypeFlags flags, uint64_t geomUniqueID,
    uint32_t currentGlobalGeomIndex, ShGeometryInstance &dst, int32_t frameIndex)
{
    (void)frameIndex;
    int32_t *prevIndexToCurIndex = matchPrevShadow.get();

    assert(!(flags & VertexCollectorFilterTypeFlagBits::CF_DYNAMIC));
    const bool isMovable = flags & VertexCollectorFilterTypeFlagBits::CF_STATIC_MOVABLE;

    prevIndexToCurIndex[currentGlobalGeomIndex] = (int32_t)currentGlobalGeomIndex;

    if (!isMovable)
    {
        MarkNoPrevInfo(dst);
        return;
    }

    const auto prev = movableIDToGeomFrameInfo.find(geomUniqueID);

    if (prev == movableIDToGeomFrameInfo.end())
    {
        MarkNoPrevInfo(dst);
        return;
    }

    if (prev->second.vertexCount != dst.vertexCount ||
        prev->second.indexCount != dst.indexCount)
    {
        MarkNoPrevInfo(dst);
        return;
    }

    dst.prevBaseVertexIndex = prev->second.baseVertexIndex;
    dst.prevBaseIndexIndex = prev->second.baseIndexIndex;
    memcpy(dst.prevModel, prev->second.model, sizeof(float) * 16);
}

void qray::GeomInfoManager::MarkNoPrevInfo(ShGeometryInstance &dst)
{
    dst.prevBaseVertexIndex = UINT32_MAX;
}

void qray::GeomInfoManager::MarkMovableHasPrevInfo(ShGeometryInstance &dst)
{
    dst.prevBaseVertexIndex = dst.baseVertexIndex;
}

void qray::GeomInfoManager::WriteInfoForNextUsage(
    VertexCollectorFilterTypeFlags flags, uint64_t geomUniqueID,
    uint32_t currentGlobalGeomIndex, const ShGeometryInstance &src, int32_t frameIndex)
{
    (void)frameIndex;
    assert(!(flags & VertexCollectorFilterTypeFlagBits::CF_DYNAMIC));

    if (!(flags & VertexCollectorFilterTypeFlagBits::CF_STATIC_MOVABLE))
    {
        return;
    }

    GeomFrameInfo frameInfo = {};
    memcpy(frameInfo.model, src.model, sizeof(float) * 16);
    frameInfo.baseVertexIndex = src.baseVertexIndex;
    frameInfo.baseIndexIndex = src.baseIndexIndex;
    frameInfo.vertexCount = src.vertexCount;
    frameInfo.indexCount = src.indexCount;
    frameInfo.prevGlobalGeomIndex = currentGlobalGeomIndex;

    const auto inserted = movableIDToGeomFrameInfo.insert_or_assign(geomUniqueID, frameInfo);
    assert(inserted.second);
    (void)inserted;
}

void qray::GeomInfoManager::WriteStaticGeomInfoMaterials(
    uint32_t simpleIndex, uint32_t layer, const MaterialTextures &src)
{
    std::lock_guard<std::mutex> lock(staticMaterialMutex);

    assert(simpleIndex < geomType.size());
    assert(!(geomType[simpleIndex] & VertexCollectorFilterTypeFlagBits::CF_DYNAMIC));
    assert(geomType.size() == simpleToLocalIndex.size());

    const uint32_t flagsId = VertexCollectorFilterTypeFlags_GetID(geomType[simpleIndex]);
    const uint32_t globalIndex = ConvertSimpleIndexToGlobal(simpleIndex);

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        ShGeometryInstance *dst = GetGeomInfoAddressByGlobalIndex(i, globalIndex);

        uint32_t *pMatArr = &dst->materials0A;

        memcpy(&pMatArr[layer * TEXTURES_PER_MATERIAL_COUNT], src.indices, TEXTURES_PER_MATERIAL_COUNT * sizeof(uint32_t));

        MarkGeomInfoIndexToCopy(i, simpleToLocalIndex[simpleIndex], flagsId);
    }

    staticContentRevision.fetch_add(1u, std::memory_order_release);
}

void qray::GeomInfoManager::WriteStaticGeomInfoTransform(
    uint32_t simpleIndex, uint64_t geomUniqueID, const QrTransform &src)
{
    std::lock_guard<std::mutex> lock(staticMaterialMutex);

    if (simpleIndex >= geomType.size())
    {
        assert(0);
        return;
    }

    assert(geomType.size() == simpleToLocalIndex.size());

    const auto flags = geomType[simpleIndex];
    const uint32_t flagsId = VertexCollectorFilterTypeFlags_GetID(flags);

    if (!(flags & VertexCollectorFilterTypeFlagBits::CF_STATIC_MOVABLE))
    {
        assert(0);
        return;
    }

    float modelMatrix[16];
    Matrix::ToMat4Transposed(modelMatrix, src);

    auto prev = movableIDToGeomFrameInfo.find(geomUniqueID);

    if (prev == movableIDToGeomFrameInfo.end())
    {
        assert(0);
        return;
    }

    float *prevModelMatrix = prev->second.model;

    const uint32_t localGeomIndex = simpleToLocalIndex[simpleIndex];
    const uint32_t globalIndex = GetGlobalGeomIndex(localGeomIndex, flags);

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        ShGeometryInstance *dst = GetGeomInfoAddressByGlobalIndex(i, globalIndex);

        memcpy(dst->model, modelMatrix, 16 * sizeof(float));
        memcpy(dst->prevModel, prevModelMatrix, 16 * sizeof(float));

        MarkMovableHasPrevInfo(*dst);

        MarkGeomInfoIndexToCopy(i, localGeomIndex, flagsId);
    }

    memcpy(prevModelMatrix, modelMatrix, 16 * sizeof(float));
}

uint32_t qray::GeomInfoManager::GetCount() const
{
    return staticGeomCount + dynamicGeomCount;
}

uint32_t qray::GeomInfoManager::GetStaticCount() const
{
    return staticGeomCount;
}

uint32_t qray::GeomInfoManager::GetDynamicCount() const
{
    return dynamicGeomCount;
}

uint32_t qray::GeomInfoManager::GetInstancedCount(uint32_t frameIndex) const
{
    return frameIndex < MAX_FRAMES_IN_FLIGHT ? instancedGeomCount[frameIndex] : 0;
}

uint32_t qray::GeomInfoManager::GetInstancedMatchPrevBound() const
{
    return maxInstancedMatchPrevCount;
}

bool qray::GeomInfoManager::TryReserveInstancedGeomInfo(
    uint32_t frameIndex,
    uint64_t geomUniqueID,
    uint32_t instancedSlotIndex)
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT || instancedSlotIndex >= MAX_INSTANCED_GEOMETRIES_COUNT)
    {
        return false;
    }

    bool insertedNew = false;
    if (!instancedFrameKeys[frameIndex].TryInsertOrAssign(geomUniqueID, instancedSlotIndex, &insertedNew))
    {
        return false;
    }
    assert(insertedNew);
    (void)insertedNew;

    instancedGeomCount[frameIndex] = std::max(instancedGeomCount[frameIndex], instancedSlotIndex + 1u);
    maxInstancedMatchPrevCount = std::max(maxInstancedMatchPrevCount, instancedSlotIndex + 1u);
    return true;
}

void qray::GeomInfoManager::PopulateInstancedGeomInfo(
    uint32_t frameIndex,
    uint64_t geomUniqueID,
    uint32_t instancedSlotIndex,
    ShGeometryInstance &src)
{
    assert(frameIndex < MAX_FRAMES_IN_FLIGHT);
    assert(instancedSlotIndex < MAX_INSTANCED_GEOMETRIES_COUNT);

    const uint32_t globalGeomIndex = INSTANCED_GEOM_OFFSET + instancedSlotIndex;
    static_assert(MAX_FRAMES_IN_FLIGHT == 2, "Assuming MAX_FRAMES_IN_FLIGHT==2");
    const uint32_t prevFrame = (frameIndex + 1u) % MAX_FRAMES_IN_FLIGHT;
    uint32_t prevSlot = 0;

    if (instancedFrameKeys[prevFrame].Find(geomUniqueID, &prevSlot))
    {
        const GeomFrameInfo &prevInfo = instancedFrameValues[prevFrame][prevSlot];
        if (prevInfo.baseVertexIndex == src.baseVertexIndex &&
            prevInfo.baseIndexIndex == src.baseIndexIndex &&
            prevInfo.vertexCount == src.vertexCount &&
            prevInfo.indexCount == src.indexCount)
        {
            src.prevBaseVertexIndex = prevInfo.baseVertexIndex;
            src.prevBaseIndexIndex = prevInfo.baseIndexIndex;
            std::memcpy(src.prevModel, prevInfo.model, sizeof(float) * 16);
            matchPrevShadow[prevInfo.prevGlobalGeomIndex] = static_cast<int32_t>(globalGeomIndex);
        }
        else
        {
            MarkNoPrevInfo(src);
        }
    }
    else
    {
        MarkNoPrevInfo(src);
    }

    ShGeometryInstance *dst = GetGeomInfoAddressByGlobalIndex(frameIndex, globalGeomIndex);
    std::memcpy(dst, &src, sizeof(ShGeometryInstance));

    GeomFrameInfo &nextInfo = instancedFrameValues[frameIndex][instancedSlotIndex];
    std::memcpy(nextInfo.model, src.model, sizeof(float) * 16);
    nextInfo.baseVertexIndex = src.baseVertexIndex;
    nextInfo.baseIndexIndex = src.baseIndexIndex;
    nextInfo.vertexCount = src.vertexCount;
    nextInfo.indexCount = src.indexCount;
    nextInfo.prevGlobalGeomIndex = globalGeomIndex;
}

void qray::GeomInfoManager::WriteInstancedGeomInfo(
    uint32_t frameIndex,
    uint64_t geomUniqueID,
    uint32_t instancedSlotIndex,
    ShGeometryInstance &src)
{
    const bool reserved = TryReserveInstancedGeomInfo(frameIndex, geomUniqueID, instancedSlotIndex);
    assert(reserved);
    (void)reserved;
    PopulateInstancedGeomInfo(frameIndex, geomUniqueID, instancedSlotIndex, src);
}

VkBuffer qray::GeomInfoManager::GetBuffer() const
{
    return buffer->GetDeviceLocal();
}

VkBuffer qray::GeomInfoManager::GetMatchPrevBuffer() const
{
    return matchPrev->GetDeviceLocal();
}

VkBuffer qray::GeomInfoManager::GetStagingBuffer(uint32_t frameIndex)
{
    return buffer->GetStaging(frameIndex);
}

const qray::ShGeometryInstance *qray::GeomInfoManager::GetStagingData(uint32_t frameIndex)
{
    assert(frameIndex < MAX_FRAMES_IN_FLIGHT);
    return mappedGeomStaging[frameIndex];
}

VkDeviceSize qray::GeomInfoManager::GetBufferSize() const
{
    return buffer->GetSize();
}

VkDeviceSize qray::GeomInfoManager::GetMatchPrevSize() const
{
    return matchPrev->GetSize();
}

const int32_t *qray::GeomInfoManager::GetMatchPrevData() const
{
    return matchPrevShadow.get();
}

void qray::GeomInfoManager::GetMatchPrevCopyBounds(uint32_t &outMaxStatic, uint32_t &outMaxDynamic) const
{
    outMaxStatic = std::max(matchPrevCopyInfo.maxStaticGeomCount, staticGeomCount);
    outMaxDynamic = std::max(matchPrevCopyInfo.maxDynamicGeomCount, dynamicGeomCount);
}

uint32_t qray::GeomInfoManager::GetStaticGeomBaseVertexIndex(uint32_t simpleIndex)
{
    return GetGeomInfoAddressByGlobalIndex(0, ConvertSimpleIndexToGlobal(simpleIndex))->baseVertexIndex;
}

void qray::GeomInfoManager::GetStaticGeomVertexInfo(uint32_t simpleIndex,
                                                     uint32_t *outBaseVertex,
                                                     uint32_t *outVertexCount,
                                                     uint32_t *outFlags)
{
    const ShGeometryInstance *geom = GetGeomInfoAddressByGlobalIndex(0, ConvertSimpleIndexToGlobal(simpleIndex));

    if (outBaseVertex != nullptr)
    {
        *outBaseVertex = geom->baseVertexIndex;
    }

    if (outVertexCount != nullptr)
    {
        *outVertexCount = geom->vertexCount;
    }

    if (outFlags != nullptr)
    {
        *outFlags = geom->flags;
    }
}
