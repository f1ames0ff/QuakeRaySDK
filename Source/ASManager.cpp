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

#include "ASManager.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

#include "Utils.h"
#include "Generated/ShaderCommonC.h"
#include "CmdLabel.h"
#include "Matrix.h"
#include "SubdivisionDefs.h"
#include "WaterSmoothing.h"

using namespace qray;

ASManager::ASManager(
    VkDevice _device,
    std::shared_ptr<PhysicalDevice> physDevice,
    std::shared_ptr<MemoryAllocator> _allocator,
    std::shared_ptr<CommandBufferManager> _cmdManager,
    std::shared_ptr<TextureManager> _textureManager,
    std::shared_ptr<GeomInfoManager> _geomInfoManager)
:
    device(_device),
    allocator(std::move(_allocator)),
    staticCopyFence(VK_NULL_HANDLE),
    cmdManager(std::move(_cmdManager)),
    textureMgr(std::move(_textureManager)),
    geomInfoMgr(std::move(_geomInfoManager)),
    instancedVertexFloor(MAX_STATIC_VERTEX_COUNT),
    instancedIndexFloor(MAX_INDEXED_PRIMITIVE_COUNT * 3),
    descPool(VK_NULL_HANDLE),
    buffersDescSetLayout(VK_NULL_HANDLE),
    asDescSetLayout(VK_NULL_HANDLE)
{
    typedef VertexCollectorFilterTypeFlags FL;
    typedef VertexCollectorFilterTypeFlagBits FT;

    VertexCollectorFilterTypeFlags_IterateOverFlags([this] (FL filter)
    {
        if (filter & FT::CF_DYNAMIC)
        {
            for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
            {
                allDynamicBlas[i].emplace_back(std::make_unique<BLASComponent>(device, filter));
            }
        }
        else
        {
            allStaticBlas.emplace_back(std::make_unique<BLASComponent>(device, filter));
        }
    });

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        tlas[i] = std::make_unique<TLASComponent>(device, "TLAS main");
        instancedFrameDraws[i].reserve(MAX_INSTANCED_GEOMETRIES_COUNT);
    }

    const uint32_t scratchOffsetAlignment = physDevice->GetASProperties().minAccelerationStructureScratchOffsetAlignment;
    scratchBuffer = std::make_shared<ScratchBuffer>(allocator, scratchOffsetAlignment);
    asBuilder = std::make_shared<ASBuilder>(device, scratchBuffer);

    collectorStatic = std::make_shared<VertexCollector>(
        device, allocator, geomInfoMgr,
        MAX_STATIC_VERTEX_COUNT * sizeof(ShVertex),
        FT::CF_STATIC_NON_MOVABLE | FT::CF_STATIC_MOVABLE |
        FT::MASK_PASS_THROUGH_GROUP |
        FT::MASK_PRIMARY_VISIBILITY_GROUP);

    textureMgr->Subscribe(collectorStatic);

    collectorDynamic[0] = std::make_shared<VertexCollector>(
        device, allocator, geomInfoMgr,
        MAX_DYNAMIC_VERTEX_COUNT * sizeof(ShVertex),
        FT::CF_DYNAMIC |
        FT::MASK_PASS_THROUGH_GROUP |
        FT::MASK_PRIMARY_VISIBILITY_GROUP);

    for (uint32_t i = 1; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        collectorDynamic[i] = std::make_shared<VertexCollector>(collectorDynamic[0], allocator);
    }

    instanceBuffer = std::make_unique<AutoBuffer>(device, allocator);

    const VkDeviceSize instanceBufferSize = MAX_TOP_LEVEL_INSTANCE_COUNT * sizeof(VkAccelerationStructureInstanceKHR);
    instanceBuffer->Create(
        instanceBufferSize,
        VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR,
        "TLAS instance buffer");

    static_assert(std::size(TLASPrepareResult{}.instances) == MAX_TOP_LEVEL_INSTANCE_COUNT);

    VkFenceCreateInfo fenceInfo = {};
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fenceInfo.flags = 0;

    VkResult r = vkCreateFence(device, &fenceInfo, nullptr, &staticCopyFence);
    VK_CHECKERROR(r);

    SET_DEBUG_NAME(device, staticCopyFence, VK_OBJECT_TYPE_FENCE, "Static BLAS fence");
}

void ASManager::CreateDescriptors()
{
    VkResult r = VK_SUCCESS;

    std::array<VkDescriptorPoolSize, 2> poolSizes{};

    {
        const VkDescriptorSetLayoutBinding bindings[] =
        {
            { BINDING_VERTEX_BUFFER_STATIC,          VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_ALL, nullptr },
            { BINDING_VERTEX_BUFFER_DYNAMIC,         VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_ALL, nullptr },
            { BINDING_INDEX_BUFFER_STATIC,           VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_ALL, nullptr },
            { BINDING_INDEX_BUFFER_DYNAMIC,          VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_ALL, nullptr },
            { BINDING_GEOMETRY_INSTANCES,            VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_ALL, nullptr },
            { BINDING_GEOMETRY_INSTANCES_MATCH_PREV, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_ALL, nullptr },
            { BINDING_PREV_POSITIONS_BUFFER_DYNAMIC, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_ALL, nullptr },
            { BINDING_PREV_INDEX_BUFFER_DYNAMIC,     VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_ALL, nullptr },
            { BINDING_VERTEX_NORMAL_ACCUM,           VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
        };

        VkDescriptorSetLayoutCreateInfo layoutInfo = {};
        layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        layoutInfo.bindingCount = (uint32_t)std::size(bindings);
        layoutInfo.pBindings = bindings;

        r = vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &buffersDescSetLayout);
        VK_CHECKERROR(r);

        poolSizes[0].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        poolSizes[0].descriptorCount = MAX_FRAMES_IN_FLIGHT * (uint32_t)std::size(bindings);
    }

    {
        VkDescriptorSetLayoutBinding binding = {};
        binding.binding = BINDING_ACCELERATION_STRUCTURE_MAIN;
        binding.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
        binding.descriptorCount = 1;
        binding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT |
                             VK_SHADER_STAGE_FRAGMENT_BIT;

        VkDescriptorSetLayoutCreateInfo layoutInfo = {};
        layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        layoutInfo.bindingCount = 1;
        layoutInfo.pBindings = &binding;

        r = vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &asDescSetLayout);
        VK_CHECKERROR(r);

        poolSizes[1].type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
        poolSizes[1].descriptorCount = MAX_FRAMES_IN_FLIGHT;
    }

    VkDescriptorPoolCreateInfo poolInfo = {};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.poolSizeCount = (uint32_t)poolSizes.size();
    poolInfo.pPoolSizes = poolSizes.data();
    poolInfo.maxSets = MAX_FRAMES_IN_FLIGHT * 2;

    r = vkCreateDescriptorPool(device, &poolInfo, nullptr, &descPool);
    VK_CHECKERROR(r);

    SET_DEBUG_NAME(device, descPool, VK_OBJECT_TYPE_DESCRIPTOR_POOL, "AS manager Desc pool");
    SET_DEBUG_NAME(device, buffersDescSetLayout, VK_OBJECT_TYPE_DESCRIPTOR_SET_LAYOUT, "Vertex data Desc set layout");
    SET_DEBUG_NAME(device, asDescSetLayout, VK_OBJECT_TYPE_DESCRIPTOR_SET_LAYOUT, "TLAS Desc set layout");

    VkDescriptorSetAllocateInfo descSetInfo = {};
    descSetInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    descSetInfo.descriptorPool = descPool;
    descSetInfo.descriptorSetCount = 1;

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        descSetInfo.pSetLayouts = &buffersDescSetLayout;
        r = vkAllocateDescriptorSets(device, &descSetInfo, &buffersDescSets[i]);
        VK_CHECKERROR(r);

        descSetInfo.pSetLayouts = &asDescSetLayout;
        r = vkAllocateDescriptorSets(device, &descSetInfo, &asDescSets[i]);
        VK_CHECKERROR(r);

        SET_DEBUG_NAME(device, buffersDescSets[i], VK_OBJECT_TYPE_DESCRIPTOR_SET, "Vertex data Desc set");
        SET_DEBUG_NAME(device, asDescSets[i], VK_OBJECT_TYPE_DESCRIPTOR_SET, "TLAS Desc set");
    }
}

void ASManager::UpdateBufferDescriptors(uint32_t frameIndex)
{
    const VkBuffer buffers[] =
    {
        collectorStatic->GetVertexBuffer(),
        collectorDynamic[frameIndex]->GetVertexBuffer(),
        collectorStatic->GetIndexBuffer(),
        collectorDynamic[frameIndex]->GetIndexBuffer(),
        geomInfoMgr->GetBuffer(),
        geomInfoMgr->GetMatchPrevBuffer(),
        previousDynamicPositions.IsInitted() ? previousDynamicPositions.GetBuffer() : VK_NULL_HANDLE,
        previousDynamicIndices.IsInitted() ? previousDynamicIndices.GetBuffer() : VK_NULL_HANDLE,
        VK_NULL_HANDLE,
    };

    const uint32_t bindings[] =
    {
        BINDING_VERTEX_BUFFER_STATIC,
        BINDING_VERTEX_BUFFER_DYNAMIC,
        BINDING_INDEX_BUFFER_STATIC,
        BINDING_INDEX_BUFFER_DYNAMIC,
        BINDING_GEOMETRY_INSTANCES,
        BINDING_GEOMETRY_INSTANCES_MATCH_PREV,
        BINDING_PREV_POSITIONS_BUFFER_DYNAMIC,
        BINDING_PREV_INDEX_BUFFER_DYNAMIC,
        BINDING_VERTEX_NORMAL_ACCUM,
    };

    constexpr uint32_t bindingCount = 9;
    static_assert(std::size(buffers) == bindingCount);
    static_assert(std::size(bindings) == bindingCount);

    std::array<VkDescriptorBufferInfo, bindingCount> bufferInfos{};
    std::array<VkWriteDescriptorSet, bindingCount> writes{};
    uint32_t writeCount = 0;

    for (uint32_t i = 0; i < bindingCount; i++)
    {
        if (buffers[i] == VK_NULL_HANDLE)
        {
            continue;
        }

        bufferInfos[writeCount].buffer = buffers[i];
        bufferInfos[writeCount].offset = 0;
        bufferInfos[writeCount].range = VK_WHOLE_SIZE;

        writes[writeCount] = {};
        writes[writeCount].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[writeCount].dstSet = buffersDescSets[frameIndex];
        writes[writeCount].dstBinding = bindings[i];
        writes[writeCount].dstArrayElement = 0;
        writes[writeCount].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[writeCount].descriptorCount = 1;
        writes[writeCount].pBufferInfo = &bufferInfos[writeCount];
        writeCount++;
    }

    if (writeCount > 0)
    {
        vkUpdateDescriptorSets(device, writeCount, writes.data(), 0, nullptr);
    }
}

void ASManager::UpdateASDescriptors(uint32_t frameIndex)
{
    const VkAccelerationStructureKHR asHandle = tlas[frameIndex]->GetAS();
    assert(asHandle != VK_NULL_HANDLE);

    if (asDescHandles[frameIndex] == asHandle)
    {
        return;
    }

    asDescHandles[frameIndex] = asHandle;

    VkWriteDescriptorSetAccelerationStructureKHR asInfo = {};
    asInfo.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
    asInfo.accelerationStructureCount = 1;
    asInfo.pAccelerationStructures = &asHandle;

    VkWriteDescriptorSet wrt = {};
    wrt.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    wrt.pNext = &asInfo;
    wrt.dstSet = asDescSets[frameIndex];
    wrt.dstBinding = BINDING_ACCELERATION_STRUCTURE_MAIN;
    wrt.dstArrayElement = 0;
    wrt.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    wrt.descriptorCount = 1;

    vkUpdateDescriptorSets(device, 1, &wrt, 0, nullptr);
}

ASManager::~ASManager()
{
    for (auto &as : allStaticBlas)
    {
        as->Destroy();
    }

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        for (auto &as : allDynamicBlas[i])
        {
            as->Destroy();
        }

        tlas[i]->Destroy();
    }

    if (descPool != VK_NULL_HANDLE)
    {
        vkDestroyDescriptorPool(device, descPool, nullptr);
    }
    if (buffersDescSetLayout != VK_NULL_HANDLE)
    {
        vkDestroyDescriptorSetLayout(device, buffersDescSetLayout, nullptr);
    }
    if (asDescSetLayout != VK_NULL_HANDLE)
    {
        vkDestroyDescriptorSetLayout(device, asDescSetLayout, nullptr);
    }
    vkDestroyFence(device, staticCopyFence, nullptr);
}

std::array<MaterialTextures, 3> ASManager::ResolveLayerMaterials(const QrLayeredMaterial &geomMaterial) const
{
    return textureMgr->GetLayeredMaterialTextures(geomMaterial);
}

uint32_t ASManager::AddStaticGeometry(uint32_t frameIndex, const QrGeometryUploadInfo &info,
                                      bool waterNormalsPreSmoothed)
{
    if (info.geomType == QR_GEOMETRY_TYPE_STATIC || info.geomType == QR_GEOMETRY_TYPE_STATIC_MOVABLE)
    {
        const std::array<MaterialTextures, 3> materials = ResolveLayerMaterials(info.geomMaterial);
        return collectorStatic->AddGeometry(frameIndex, info, materials, waterNormalsPreSmoothed);
    }

    assert(0);
    return UINT32_MAX;
}

uint32_t ASManager::AddStaticLiquidGeometry(uint32_t frameIndex, const QrGeometryUploadInfo &info,
                                            LiquidWaveGeomSlotMeta &outSlotMeta)
{
    if (info.geomType == QR_GEOMETRY_TYPE_STATIC)
    {
        const std::array<MaterialTextures, 3> materials = ResolveLayerMaterials(info.geomMaterial);
        return collectorStatic->AddStaticLiquidGeometry(frameIndex, info, materials, outSlotMeta);
    }

    assert(0);
    return UINT32_MAX;
}

void ASManager::SetLiquidWaveBuildResult(LiquidWaveBuildResult &&result)
{
    collectorStatic->SetLiquidWaveBuildResult(std::move(result));
}

const LiquidWaveBuildResult &ASManager::GetLiquidWaveBuildResult() const
{
    return collectorStatic->GetLiquidWaveBuildResult();
}

uint32_t ASManager::AddDynamicGeometry(uint32_t frameIndex, const QrGeometryUploadInfo &info,
                                       bool waterNormalsPreSmoothed)
{
    if (info.geomType == QR_GEOMETRY_TYPE_DYNAMIC)
    {
        const std::array<MaterialTextures, 3> materials = ResolveLayerMaterials(info.geomMaterial);
        return collectorDynamic[frameIndex]->AddGeometry(frameIndex, info, materials, waterNormalsPreSmoothed);
    }

    assert(0);
    return UINT32_MAX;
}

bool ASManager::TryReserveDynamicGeometry(
    uint32_t frameIndex,
    const QrGeometryUploadInfo &info,
    const rhi::DynamicDirtyLocalBounds *precomputedBounds,
    DynamicGeometryReservation &outReservation,
    const VertexCollector::GeometryBounds *precomputedWorldBounds,
    bool isGpuSubd)
{
    if (frameIndex < MAX_FRAMES_IN_FLIGHT && info.geomType == QR_GEOMETRY_TYPE_DYNAMIC)
    {
        return collectorDynamic[frameIndex]->TryReserveDynamicGeometry(
            frameIndex, info, precomputedBounds, outReservation, precomputedWorldBounds, isGpuSubd);
    }

    assert(0);
    return false;
}

void ASManager::PopulateDynamicGeometry(
    uint32_t frameIndex,
    const QrGeometryUploadInfo &info,
    std::span<const MaterialTextures, 3> materials,
    const DynamicGeometryReservation &reservation,
    bool waterNormalsPreSmoothed)
{
    assert(frameIndex < MAX_FRAMES_IN_FLIGHT);
    collectorDynamic[frameIndex]->PopulateDynamicGeometry(
        frameIndex, info, materials, reservation, waterNormalsPreSmoothed);
}

void ASManager::PopulateDynamicGeometryGpuSubd(
    uint32_t frameIndex,
    const QrGeometryUploadInfo &info,
    std::span<const MaterialTextures, 3> materials,
    const DynamicGeometryReservation &reservation,
    bool bakedNormalBasis)
{
    assert(frameIndex < MAX_FRAMES_IN_FLIGHT);
    collectorDynamic[frameIndex]->PopulateDynamicGeometryGpuSubd(
        frameIndex, info, materials, reservation, bakedNormalBasis);
}

void ASManager::ResetStaticGeometry()
{
    collectorStatic->Reset();
    geomInfoMgr->ResetWithStatic();
    ResetInstancedMeshes();
}

void ASManager::BeginStaticGeometry()
{
    // Wait for any in-flight GPU work to finish before resetting static staging/vertex/geom buffers
    // so previous frames' async copyBuffer/TLAS commands cannot read overwritten static staging data.
    vkDeviceWaitIdle(device);

    collectorStatic->Reset();
    geomInfoMgr->ResetWithStatic();
    ResetInstancedMeshes();

    collectorStatic->BeginCollecting(true);
}

void ASManager::SubmitStaticGeometry()
{
    collectorStatic->EndCollecting();

    vkDeviceWaitIdle(device);

    typedef VertexCollectorFilterTypeFlagBits FT;

    const auto staticFlags = FT::CF_STATIC_NON_MOVABLE | FT::CF_STATIC_MOVABLE;

    for (auto &staticBlas : allStaticBlas)
    {
        assert(!(staticBlas->GetFilter() & FT::CF_DYNAMIC));

        if (staticBlas->GetFilter() & staticFlags)
        {
            staticBlas->Destroy();
            staticBlas->SetGeometryCount(0);
        }
    }

    assert(asBuilder->IsEmpty());

    if (collectorStatic->AreGeometriesEmpty(staticFlags))
    {
        staticGeneration++;
        return;
    }

    // NVRHI builds all static BLASes and owns the GPU geometry/matchPrev copies;
    // only upload the static device-local vertex/index buffers wrapped by NVRHI.
    VkCommandBuffer cmd = cmdManager->StartMaintenanceCmd();

    collectorStatic->CopyFromStaging(cmd);

    cmdManager->SubmitMaintenance(cmd, staticCopyFence);
    Utils::WaitAndResetFence(device, staticCopyFence);

    staticGeneration++;
}

void ASManager::BeginDynamicGeometry(VkCommandBuffer cmd, uint32_t frameIndex)
{
    (void)cmd;
    scratchBuffer->Reset();

    collectorDynamic[frameIndex]->Reset();
    collectorDynamic[frameIndex]->BeginCollecting(false);
    instancedFrameDraws[frameIndex].clear();
    instancedFrameHasSubsurface[frameIndex].store(false, std::memory_order_relaxed);
    instancedFeatureMask[frameIndex].store(0u, std::memory_order_relaxed);
}

void ASManager::UpdateStaticMovableTransform(uint32_t simpleIndex, const QrUpdateTransformInfo &updateInfo)
{
    collectorStatic->UpdateTransform(simpleIndex, updateInfo);
    staticMovableRevision.fetch_add(1, std::memory_order_relaxed);
}

uint32_t ASManager::GetStaticMovableRevision() const
{
    return staticMovableRevision.load(std::memory_order_relaxed);
}

void ASManager::UpdateStaticTexCoords(uint32_t simpleIndex, const QrUpdateTexCoordsInfo &texCoordsInfo)
{
    collectorStatic->UpdateTexCoords(simpleIndex, texCoordsInfo, true);
}

bool ASManager::UpdateStaticMaterial(uint32_t simpleIndex, const QrGeometryMaterialUpdateInfo &updateInfo)
{
    std::array<MaterialTextures, 3> resolved = {};
    if ((updateInfo.updateMask & QR_GEOMETRY_MATERIAL_UPDATE_MATERIALS_BIT) != 0u)
    {
        resolved = ResolveLayerMaterials(updateInfo.geomMaterial);
    }
    return collectorStatic->UpdateStaticMaterial(simpleIndex, updateInfo, resolved);
}

bool ASManager::GetTLASInstanceForFilter(VertexCollectorFilterTypeFlags filter, uint32_t rayCullMaskWorld, bool allowGeometryWithSkyFlag, VkAccelerationStructureInstanceKHR &instance)
{
    typedef VertexCollectorFilterTypeFlagBits FT;

    instance.transform =
    {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f
    };

    instance.instanceCustomIndex = 0;

    if (filter & FT::CF_DYNAMIC)
    {
        instance.instanceCustomIndex = INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC;
    }

    if (filter & FT::PV_FIRST_PERSON)
    {
        instance.mask = INSTANCE_MASK_FIRST_PERSON;
        instance.instanceCustomIndex |= INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON;
    }
    else if (filter & FT::PV_FIRST_PERSON_VIEWER)
    {
        instance.mask = INSTANCE_MASK_FIRST_PERSON_VIEWER;
        instance.instanceCustomIndex |= INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON_VIEWER;
    }
    else
    {
        if (filter & FT::PV_WORLD_0)
        {
            instance.mask = INSTANCE_MASK_WORLD_0;

            if (!(rayCullMaskWorld & INSTANCE_MASK_WORLD_0))
            {
                instance = {};
                return false;
            }
        }
        else if (filter & FT::PV_WORLD_1)
        {
            instance.mask = INSTANCE_MASK_WORLD_1;

            if (!(rayCullMaskWorld & INSTANCE_MASK_WORLD_1))
            {
                instance = {};
                return false;
            }
        }
        else if (filter & FT::PV_WORLD_2)
        {
            instance.mask = INSTANCE_MASK_WORLD_2;

            if (!(rayCullMaskWorld & INSTANCE_MASK_WORLD_2))
            {
                instance = {};
                return false;
            }

        #if RAYCULLMASK_SKY_IS_WORLD2
            if (allowGeometryWithSkyFlag)
            {
                instance.instanceCustomIndex |= INSTANCE_CUSTOM_INDEX_FLAG_SKY;
            }
        #else
            #error Handle sky, if there is no WORLD_2
        #endif
        }
        else
        {
            assert(0);
        }
    }

    if (filter & FT::PT_REFRACT)
    {
        const bool isWorld = !(filter & FT::PV_FIRST_PERSON) && !(filter & FT::PV_FIRST_PERSON_VIEWER);

        if (isWorld)
        {
            instance.mask = INSTANCE_MASK_REFRACT;

            if ((filter & (uint32_t)FT::PT_GLASS) == (uint32_t)FT::PT_GLASS)
            {
                // glass joins shadow rays through its own bit: only glass, not
                // water or acid, is tested by them
                instance.mask |= INSTANCE_MASK_GLASS;
            }
        }
    }

    if (filter & FT::PT_ALPHA_TESTED)
    {
        instance.instanceShaderBindingTableRecordOffset = 0u;
        instance.flags =
            VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR |
            VK_GEOMETRY_INSTANCE_TRIANGLE_FRONT_COUNTERCLOCKWISE_BIT_KHR;
    }
    else
    {
        assert((filter & FT::PT_OPAQUE) || (filter & FT::PT_REFRACT));

        instance.instanceShaderBindingTableRecordOffset = 0u;
        instance.flags =
            VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR |
            VK_GEOMETRY_INSTANCE_TRIANGLE_FRONT_COUNTERCLOCKWISE_BIT_KHR;
    }

    return true;
}

bool ASManager::SetupTLASInstanceFromBLAS(const BLASComponent &blas, uint32_t rayCullMaskWorld, bool allowGeometryWithSkyFlag, VkAccelerationStructureInstanceKHR &instance)
{
    if (blas.GetAS() == VK_NULL_HANDLE || blas.IsEmpty())
    {
        return false;
    }

    if (!GetTLASInstanceForFilter(blas.GetFilter(), rayCullMaskWorld, allowGeometryWithSkyFlag, instance))
    {
        return false;
    }

    instance.accelerationStructureReference = blas.GetASAddress();

    return true;
}

namespace
{
    void WriteInstanceGeomInfo(int32_t *instanceGeomInfoOffset, int32_t *instanceGeomCount, uint32_t index, const BLASComponent &blas)
    {
        assert(index < MAX_TOP_LEVEL_INSTANCE_COUNT);

        const int32_t arrayOffset = VertexCollectorFilterTypeFlags_GetOffsetInGlobalArray(blas.GetFilter());
        const int32_t geomCount = blas.GetGeomCount();

        assert(geomCount > 0 && geomCount < MAX_BOTTOM_LEVEL_GEOMETRIES_COUNT);

        instanceGeomInfoOffset[index] = arrayOffset;
        instanceGeomCount[index] = geomCount;
    }
}

std::pair<ASManager::TLASPrepareResult, ShVertPreprocessing> ASManager::PrepareForBuildingTLAS(
    uint32_t frameIndex,
    ShGlobalUniform &uniformData,
    uint32_t uniformData_rayCullMaskWorld,
    bool allowGeometryWithSkyFlag,
    bool disableRTGeometry) const
{
    typedef VertexCollectorFilterTypeFlagBits FT;

    static_assert(std::size(TLASPrepareResult{}.instances) == MAX_TOP_LEVEL_INSTANCE_COUNT, "Change TLASPrepareResult sizes");

    TLASPrepareResult result = {};
    ShVertPreprocessing push = {};

    if (disableRTGeometry)
    {
        return std::make_pair(result, push);
    }

    int32_t *instanceGeomInfoOffset = uniformData.instanceGeomInfoOffset;
    int32_t *instanceGeomCount = uniformData.instanceGeomCount;

    const std::vector<std::unique_ptr<BLASComponent>> *blasArrays[] =
    {
        &allStaticBlas,
        &allDynamicBlas[frameIndex],
    };

    for (const auto *blasArray : blasArrays)
    {
        for (const auto &blas : *blasArray)
        {
            const bool isDynamic = blas->GetFilter() & FT::CF_DYNAMIC;

            const bool isAdded = SetupTLASInstanceFromBLAS(
                *blas, uniformData_rayCullMaskWorld, allowGeometryWithSkyFlag, result.instances[result.instanceCount]);

            if (!isAdded)
            {
                continue;
            }

            if (isDynamic)
            {
                push.tlasInstanceIsDynamicBits[result.instanceCount / 32] |= 1u << (result.instanceCount % 32);
            }

            WriteInstanceGeomInfo(instanceGeomInfoOffset, instanceGeomCount, result.instanceCount, *blas);
            result.instanceCount++;
        }
    }

    push.tlasInstanceCount = result.instanceCount;

    return std::make_pair(result, push);
}

void ASManager::BuildTLAS(VkCommandBuffer cmd, uint32_t frameIndex, const TLASPrepareResult &r)
{
    CmdLabel label(cmd, "Building TLAS");

    if (r.instanceCount > 0)
    {
        auto *mapped = (VkAccelerationStructureInstanceKHR *)instanceBuffer->GetMapped(frameIndex);

        memcpy(mapped, r.instances, r.instanceCount * sizeof(VkAccelerationStructureInstanceKHR));

        instanceBuffer->CopyFromStaging(cmd, frameIndex);
    }

    TLASComponent *pCurrentTLAS = tlas[frameIndex].get();

    VkAccelerationStructureGeometryKHR instGeom = {};
    instGeom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    instGeom.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    instGeom.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;

    auto &instData = instGeom.geometry.instances;
    instData.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    instData.arrayOfPointers = VK_FALSE;
    instData.data.deviceAddress = r.instanceCount > 0 ? instanceBuffer->GetDeviceAddress() : 0;

    if (!tlasBuildSizesValid[frameIndex] || tlasBuildSizesInstanceCount[frameIndex] != r.instanceCount)
    {
        tlasBuildSizes[frameIndex] = asBuilder->GetTopBuildSizes(&instGeom, r.instanceCount, true);
        tlasBuildSizesInstanceCount[frameIndex] = r.instanceCount;
        tlasBuildSizesValid[frameIndex] = true;
    }

    const VkAccelerationStructureBuildSizesInfoKHR &buildSizes = tlasBuildSizes[frameIndex];

    pCurrentTLAS->RecreateIfNotValid(buildSizes, allocator);

    VkAccelerationStructureBuildRangeInfoKHR range = {};
    range.primitiveCount = r.instanceCount;

    assert(asBuilder->IsEmpty());
    assert(pCurrentTLAS->GetAS() != VK_NULL_HANDLE);

    asBuilder->AddTLAS(pCurrentTLAS->GetAS(), &instGeom, &range, buildSizes, true, false);

    asBuilder->BuildTopLevel(cmd);

    Utils::ASBuildMemoryBarrier(cmd);

    UpdateASDescriptors(frameIndex);
}

void ASManager::CopyDynamicDataToPrevBuffers(VkCommandBuffer cmd, uint32_t frameIndex)
{
    const VkBuffer dynVert = collectorDynamic[frameIndex]->GetVertexBuffer();
    const VkBuffer dynIdx = collectorDynamic[frameIndex]->GetIndexBuffer();
    const uint32_t vertCount = collectorDynamic[frameIndex]->GetCurrentVertexCount();
    const uint32_t indexCount = collectorDynamic[frameIndex]->GetCurrentIndexCount();

    if (vertCount > 0 && dynVert != VK_NULL_HANDLE && previousDynamicPositions.IsInitted())
    {
        VkBufferCopy vertRegion = {};
        vertRegion.srcOffset = 0;
        vertRegion.dstOffset = 0;
        vertRegion.size = vertCount * sizeof(ShVertex);

        vkCmdCopyBuffer(
            cmd,
            dynVert,
            previousDynamicPositions.GetBuffer(),
            1, &vertRegion);
    }

    if (indexCount > 0 && dynIdx != VK_NULL_HANDLE && previousDynamicIndices.IsInitted())
    {
        VkBufferCopy indexRegion = {};
        indexRegion.srcOffset = 0;
        indexRegion.dstOffset = 0;
        indexRegion.size = indexCount * sizeof(uint32_t);

        vkCmdCopyBuffer(
            cmd,
            dynIdx,
            previousDynamicIndices.GetBuffer(),
            1, &indexRegion);
    }
}

VkDescriptorSet ASManager::GetBuffersDescSet(uint32_t frameIndex) const
{
    return buffersDescSets[frameIndex];
}

VkDescriptorSet ASManager::GetTLASDescSet(uint32_t frameIndex) const
{
    if (tlas[frameIndex]->GetAS() == VK_NULL_HANDLE)
    {
        return VK_NULL_HANDLE;
    }

    return asDescSets[frameIndex];
}

VkDescriptorSetLayout ASManager::GetBuffersDescSetLayout() const
{
    return buffersDescSetLayout;
}

VkDescriptorSetLayout ASManager::GetTLASDescSetLayout() const
{
    return asDescSetLayout;
}

const std::shared_ptr<VertexCollector> &ASManager::GetStaticCollector() const
{
    return collectorStatic;
}

const std::shared_ptr<VertexCollector> &ASManager::GetDynamicCollector(uint32_t frameIndex) const
{
    return collectorDynamic[frameIndex];
}

const std::shared_ptr<GeomInfoManager> &ASManager::GetGeomInfoManager() const
{
    return geomInfoMgr;
}

const std::vector<std::unique_ptr<BLASComponent>> &ASManager::GetStaticBlasComponents() const
{
    return allStaticBlas;
}

VkBuffer ASManager::GetInstanceBuffer() const
{
    return instanceBuffer->GetDeviceLocal();
}

VkDeviceSize ASManager::GetInstanceBufferSize() const
{
    return instanceBuffer->GetSize();
}

uint32_t ASManager::GetStaticGeneration() const
{
    return staticGeneration;
}

namespace
{
    uint32_t AlignInstancedUpBy3(uint32_t x)
    {
        return ((x + 2u) / 3u) * 3u;
    }

    void ComputeFlatInstancedNormals(const QrGeometryUploadInfo &info,
                                     bool useIndices,
                                     ASManager::PendingInstancedMeshUpload &upload)
    {
        const float normalSign =
            (info.flags & QR_GEOMETRY_UPLOAD_GENERATE_INVERTED_NORMALS_BIT) != 0 ? -1.0f : 1.0f;
        const uint32_t triCount = useIndices ? (info.indexCount / 3u) : (info.vertexCount / 3u);

        for (uint32_t tri = 0; tri < triCount; tri++)
        {
            const uint32_t i0 = useIndices ? upload.indices[tri * 3u + 0u] : (tri * 3u + 0u);
            const uint32_t i1 = useIndices ? upload.indices[tri * 3u + 1u] : (tri * 3u + 1u);
            const uint32_t i2 = useIndices ? upload.indices[tri * 3u + 2u] : (tri * 3u + 2u);
            if (i0 >= upload.vertices.size() || i1 >= upload.vertices.size() || i2 >= upload.vertices.size())
            {
                continue;
            }

            const ShVertex &v0 = upload.vertices[i0];
            const ShVertex &v1 = upload.vertices[i1];
            const ShVertex &v2 = upload.vertices[i2];
            const float e1[3] = { v1.posX - v0.posX, v1.posY - v0.posY, v1.posZ - v0.posZ };
            const float e2[3] = { v2.posX - v0.posX, v2.posY - v0.posY, v2.posZ - v0.posZ };
            const float raw[3] = {
                e1[1] * e2[2] - e1[2] * e2[1],
                e1[2] * e2[0] - e1[0] * e2[2],
                e1[0] * e2[1] - e1[1] * e2[0],
            };
            const float maxComp = std::max({ std::fabs(raw[0]), std::fabs(raw[1]), std::fabs(raw[2]) });
            float n[3] = { 0.0f, 0.0f, 1.0f };
            if (std::isfinite(raw[0]) && std::isfinite(raw[1]) && std::isfinite(raw[2]) && maxComp > 1.0e-20f)
            {
                const float s[3] = { raw[0] / maxComp, raw[1] / maxComp, raw[2] / maxComp };
                const float invLen = 1.0f / std::sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
                n[0] = s[0] * invLen;
                n[1] = s[1] * invLen;
                n[2] = s[2] * invLen;
            }
            n[0] *= normalSign;
            n[1] *= normalSign;
            n[2] *= normalSign;

            const uint32_t packedN = PackOctNormalSnorm16(n[0], n[1], n[2]);
            for (uint32_t vi : { i0, i1, i2 })
            {
                upload.vertices[vi].packedNormal = packedN;
            }
        }
    }
}

void ASManager::ResetInstancedMeshes()
{
    instancedMeshes.clear();
    pendingInstancedUploads.clear();
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        instancedFrameDraws[i].clear();
        instancedFrameHasSubsurface[i].store(false, std::memory_order_relaxed);
        instancedFeatureMask[i].store(0u, std::memory_order_relaxed);
    }
    instancedVertexFloor = MAX_STATIC_VERTEX_COUNT;
    instancedIndexFloor = MAX_INDEXED_PRIMITIVE_COUNT * 3;
    uint32_t nextGen = instancedGeneration.load(std::memory_order_relaxed) + 1;
    if (nextGen == 0)
    {
        nextGen = 1;
    }
    instancedGeneration.store(nextGen, std::memory_order_release);
    geomInfoMgr->ResetInstanced();
}

bool ASManager::CacheNewInstancedMesh(const QrGeometryUploadInfo &info, const InstancedMeshRecord **outRecord)
{
    const bool useIndices = info.indexCount != 0 && info.pIndices != nullptr;
    const uint32_t alignVerts = AlignInstancedUpBy3(info.vertexCount);
    const uint32_t alignInds = useIndices ? AlignInstancedUpBy3(info.indexCount) : 0u;

    if (alignVerts > instancedVertexFloor ||
        instancedVertexFloor - alignVerts < collectorStatic->GetCurrentVertexCount())
    {
        return false;
    }
    if (useIndices &&
        (alignInds > instancedIndexFloor ||
         instancedIndexFloor - alignInds < collectorStatic->GetCurrentIndexCount()))
    {
        return false;
    }

    instancedVertexFloor -= alignVerts;
    instancedIndexFloor -= alignInds;

    const VertexCollectorFilterTypeFlags geomFlags = VertexCollectorFilterTypeFlags_GetForGeometry(info);
    const uint32_t generation = instancedGeneration.load(std::memory_order_relaxed);

    PendingInstancedMeshUpload upload;
    upload.meshKey = info.instancedMeshKey;
    upload.baseVertex = instancedVertexFloor;
    upload.baseIndex = useIndices ? instancedIndexFloor : UINT32_MAX;
    upload.opaque = (geomFlags & VertexCollectorFilterTypeFlagBits::PT_OPAQUE) != 0;
    upload.generation = generation;
    upload.vertices.resize(info.vertexCount);
    for (uint32_t i = 0; i < info.vertexCount; i++)
    {
        upload.vertices[i] = PackQrVertexToShVertex(info.pVertices[i]);
    }
    if (useIndices)
    {
        upload.indices.assign(info.pIndices, info.pIndices + info.indexCount);
    }

    if ((info.flags & (QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT |
                       QR_GEOMETRY_UPLOAD_GENERATE_INVERTED_NORMALS_BIT)) != 0)
    {
        ComputeFlatInstancedNormals(info, useIndices, upload);
    }

    InstancedMeshRecord record;
    record.meshKey = info.instancedMeshKey;
    record.baseVertex = upload.baseVertex;
    record.vertexCount = info.vertexCount;
    record.baseIndex = upload.baseIndex;
    record.indexCount = useIndices ? info.indexCount : UINT32_MAX;
    record.opaque = upload.opaque;
    record.hasSubdBakedNormals = (info.flags & QR_GEOMETRY_UPLOAD_SUBD_BAKED_NORMALS_BIT) != 0u;
    record.generation = generation;
    record.localMin[0] = upload.vertices[0].posX;
    record.localMin[1] = upload.vertices[0].posY;
    record.localMin[2] = upload.vertices[0].posZ;
    record.localMax[0] = record.localMin[0];
    record.localMax[1] = record.localMin[1];
    record.localMax[2] = record.localMin[2];
    for (const ShVertex &v : upload.vertices)
    {
        record.localMin[0] = std::min(record.localMin[0], v.posX);
        record.localMin[1] = std::min(record.localMin[1], v.posY);
        record.localMin[2] = std::min(record.localMin[2], v.posZ);
        record.localMax[0] = std::max(record.localMax[0], v.posX);
        record.localMax[1] = std::max(record.localMax[1], v.posY);
        record.localMax[2] = std::max(record.localMax[2], v.posZ);
    }

    auto inserted = instancedMeshes.emplace(info.instancedMeshKey, record).first;
    pendingInstancedUploads.push_back(std::move(upload));
    *outRecord = &inserted->second;
    return true;
}

bool ASManager::TryReserveInstancedGeometry(uint32_t frameIndex, const QrGeometryUploadInfo &info,
                                            bool allowCacheMiss,
                                            InstancedGeometryReservation &outReservation)
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT ||
        info.instancedMeshKey == 0 ||
        info.geomType != QR_GEOMETRY_TYPE_DYNAMIC ||
        (info.flags & QR_GEOMETRY_UPLOAD_TEXCOORD_TRANSFORM_BIT) != 0 ||
        ShouldSmoothWaterGeometry(info) ||
        info.vertexCount == 0 ||
        instancedFrameDraws[frameIndex].size() >= MAX_INSTANCED_GEOMETRIES_COUNT)
    {
        return false;
    }

    const InstancedMeshRecord *pRecord = nullptr;
    auto it = instancedMeshes.find(info.instancedMeshKey);
    if (it != instancedMeshes.end())
    {
        pRecord = &it->second;
    }
    else if (!allowCacheMiss || !CacheNewInstancedMesh(info, &pRecord))
    {
        return false;
    }

    const InstancedMeshRecord &record = *pRecord;
    const VertexCollectorFilterTypeFlags geomFlags = VertexCollectorFilterTypeFlags_GetForGeometry(info);
    const uint32_t slotIndex = static_cast<uint32_t>(instancedFrameDraws[frameIndex].size());

    if (!geomInfoMgr->TryReserveInstancedGeomInfo(frameIndex, info.uniqueID, slotIndex))
    {
        return false;
    }

    InstancedFrameDraw draw;
    draw.meshKey = record.meshKey;
    draw.slotIndex = slotIndex;
    draw.filterFlags = geomFlags;
    draw.transform = info.transform;
    draw.baseVertex = record.baseVertex;
    draw.baseIndex = record.baseIndex;
    draw.vertexCount = record.vertexCount;
    draw.indexCount = (record.baseIndex != UINT32_MAX) ? record.indexCount : 0u;
    std::memcpy(draw.localMin, record.localMin, sizeof(draw.localMin));
    std::memcpy(draw.localMax, record.localMax, sizeof(draw.localMax));
    instancedFrameDraws[frameIndex].push_back(draw);

    outReservation = {};
    outReservation.instancedSlotIndex = slotIndex;
    outReservation.geomFlags = geomFlags;
    outReservation.baseVertex = record.baseVertex;
    outReservation.baseIndex = record.baseIndex;
    outReservation.vertexCount = record.vertexCount;
    outReservation.indexCount = record.indexCount;
    outReservation.hasSubdBakedNormals = record.hasSubdBakedNormals;
    std::memcpy(outReservation.localMin, record.localMin, sizeof(record.localMin));
    std::memcpy(outReservation.localMax, record.localMax, sizeof(record.localMax));
    return true;
}

void ASManager::PopulateInstancedGeometry(uint32_t frameIndex, const QrGeometryUploadInfo &info,
                                          std::span<const MaterialTextures, 3> materials,
                                          const InstancedGeometryReservation &reservation)
{
    ShGeometryInstance geomInfo = VertexCollector::BuildGeometryInstance(
        info,
        reservation.geomFlags,
        materials,
        reservation.baseVertex,
        reservation.baseIndex,
        reservation.vertexCount,
        reservation.indexCount);
    geomInfo.flags &= ~(GEOM_INST_FLAG_GENERATE_NORMALS | GEOM_INST_FLAG_INVERTED_NORMALS);
    geomInfo.flags |= GEOM_INST_FLAG_IS_MOVABLE;
    if (reservation.hasSubdBakedNormals)
    {
        geomInfo.portalIndex |= PORTAL_FLAG_SUBD_BAKED_NORMALS;
    }
    else
    {
        geomInfo.portalIndex &= ~uint32_t(PORTAL_FLAG_SUBD_BAKED_NORMALS);
    }

    if ((geomInfo.flags & GEOM_INST_FLAG_SUBSURFACE) != 0u)
    {
        instancedFrameHasSubsurface[frameIndex].store(true, std::memory_order_relaxed);
    }
    const uint32_t featureBits = VertexCollector::ComputeGeometryFeatureMask(
        reservation.geomFlags, geomInfo.flags);
    if ((instancedFeatureMask[frameIndex].load(std::memory_order_relaxed) & featureBits) != featureBits)
    {
        instancedFeatureMask[frameIndex].fetch_or(featureBits, std::memory_order_relaxed);
    }

    geomInfoMgr->PopulateInstancedGeomInfo(
        frameIndex, info.uniqueID, reservation.instancedSlotIndex, geomInfo);
}

bool ASManager::HasInstancedSubsurfaceGeometries(uint32_t frameIndex) const
{
    return frameIndex < MAX_FRAMES_IN_FLIGHT &&
           instancedFrameHasSubsurface[frameIndex].load(std::memory_order_relaxed);
}

uint32_t ASManager::GetSceneFeatureFlags(uint32_t frameIndex) const
{
    uint32_t mask = (collectorStatic != nullptr) ? collectorStatic->GetUploadedFeatureMask() : 0u;
    if (frameIndex < MAX_FRAMES_IN_FLIGHT)
    {
        if (collectorDynamic[frameIndex] != nullptr)
        {
            mask |= collectorDynamic[frameIndex]->GetUploadedFeatureMask();
        }
        mask |= instancedFeatureMask[frameIndex].load(std::memory_order_relaxed);
    }
    return mask;
}

bool ASManager::TryAddInstancedGeometry(uint32_t frameIndex, const QrGeometryUploadInfo &info,
                                        bool allowCacheMiss,
                                        float outLocalMin[3], float outLocalMax[3])
{
    InstancedGeometryReservation reservation = {};
    if (!TryReserveInstancedGeometry(frameIndex, info, allowCacheMiss, reservation))
    {
        return false;
    }

    std::memcpy(outLocalMin, reservation.localMin, sizeof(reservation.localMin));
    std::memcpy(outLocalMax, reservation.localMax, sizeof(reservation.localMax));

    const std::array<MaterialTextures, 3> materials = ResolveLayerMaterials(info.geomMaterial);
    PopulateInstancedGeometry(frameIndex, info, materials, reservation);
    return true;
}

void ASManager::ConsumePendingInstancedMeshUploads(std::vector<PendingInstancedMeshUpload> &outUploads)
{
    outUploads.clear();
    outUploads.swap(pendingInstancedUploads);
}

const std::vector<ASManager::InstancedFrameDraw> &ASManager::GetInstancedFrameDraws(uint32_t frameIndex) const
{
    static const std::vector<InstancedFrameDraw> emptyDraws;
    return frameIndex < MAX_FRAMES_IN_FLIGHT ? instancedFrameDraws[frameIndex] : emptyDraws;
}

void ASManager::AppendInstancedShadowDrawInfos(
    uint32_t frameIndex,
    std::vector<VertexCollector::GeometryDrawInfo> &out) const
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT || collectorStatic == nullptr)
    {
        return;
    }

    const VkBuffer vertBuf = collectorStatic->GetVertexBuffer();
    const VkBuffer idxBuf = collectorStatic->GetIndexBuffer();
    if (vertBuf == VK_NULL_HANDLE || idxBuf == VK_NULL_HANDLE)
    {
        return;
    }

    for (const InstancedFrameDraw &draw : instancedFrameDraws[frameIndex])
    {
        if (!VertexCollector::ShouldCastSunShadow(draw.filterFlags))
        {
            continue;
        }

        VertexCollector::GeometryDrawInfo info = {};
        info.vertexBuffer = vertBuf;
        info.indexBuffer = idxBuf;
        info.baseVertex = draw.baseVertex;
        info.firstIndex = (draw.baseIndex != UINT32_MAX) ? draw.baseIndex : 0u;
        info.indexCount = (draw.baseIndex != UINT32_MAX) ? draw.indexCount : 0u;
        info.vertexCount = draw.vertexCount;
        Matrix::ToMat4Transposed(info.model, draw.transform);
        out.push_back(info);
    }
}

uint32_t ASManager::GetInstancedMeshCount() const
{
    return static_cast<uint32_t>(instancedMeshes.size());
}

uint32_t ASManager::GetInstancedGeneration() const
{
    return instancedGeneration.load(std::memory_order_acquire);
}
