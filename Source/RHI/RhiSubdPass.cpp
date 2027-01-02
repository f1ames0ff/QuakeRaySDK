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

#include "RhiSubdPass.h"

#include <algorithm>
#include <string>

#include "RhiFrameContext.h"
#include "RhiPipeline.h"
#include "RhiResources.h"

namespace qray::rhi
{

namespace
{

constexpr const char *SUBDIVIDE_SHADER_FILE_NAME = "CmSubdivide.comp.spv";

void LogSubd(const RhiSubdPass::PrintFunction &fn, const char *msg)
{
    if (fn)
    {
        fn(msg);
    }
}

uint64_t NextPow2Bytes(uint64_t needed, uint64_t current, uint64_t minBytes)
{
    uint64_t cap = std::max(current, minBytes);
    while (cap < needed)
    {
        cap *= 2u;
    }
    return cap;
}

} // namespace

RhiSubdPass::RhiSubdPass() = default;

RhiSubdPass::~RhiSubdPass()
{
    Release();
}

bool RhiSubdPass::Create(nvrhi::IDevice *pDevice,
                         RhiFrameContext *pFrameContext,
                         const char *pShaderFolderPath,
                         PrintFunction pfnPrint)
{
    Release();
    device = pDevice;
    frameContext = pFrameContext;
    print = std::move(pfnPrint);
    if (device == nullptr || frameContext == nullptr || pShaderFolderPath == nullptr)
    {
        return false;
    }

    const std::string shaderPath = std::string(pShaderFolderPath) + SUBDIVIDE_SHADER_FILE_NAME;
    shader = loadShader(device, shaderPath, nvrhi::ShaderType::Compute, "RhiSubdPass compute");
    if (shader == nullptr)
    {
        LogSubd(print, "Warning: RHI: failed to load CmSubdivide.comp.spv; GPU subdivision disabled");
        Release();
        return false;
    }

    const auto zeroOffsets = nvrhi::VulkanBindingOffsets()
        .setConstantBufferOffset(0)
        .setShaderResourceOffset(0)
        .setSamplerOffset(0)
        .setUnorderedAccessViewOffset(0);

    nvrhi::BindingLayoutDesc layoutDesc;
    layoutDesc.visibility = nvrhi::ShaderType::Compute;
    layoutDesc.setBindingOffsets(zeroOffsets);
    layoutDesc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0));
    layoutDesc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1));
    layoutDesc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(2));
    layoutDesc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(3));
    layoutDesc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(4));
    layoutDesc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(5));
    bindingLayout = device->createBindingLayout(layoutDesc);

    nvrhi::BindingLayoutDesc pushDesc;
    pushDesc.visibility = nvrhi::ShaderType::Compute;
    pushDesc.addItem(nvrhi::BindingLayoutItem::PushConstants(0, sizeof(ShSubdPushConstants)));
    nvrhi::BindingLayoutHandle pushLayout = device->createBindingLayout(pushDesc);

    if (bindingLayout == nullptr || pushLayout == nullptr)
    {
        LogSubd(print, "Warning: RHI: failed to create subdivision binding layouts");
        Release();
        return false;
    }

    nvrhi::ComputePipelineDesc pipeDesc;
    pipeDesc.CS = shader;
    pipeDesc.bindingLayouts = { bindingLayout, pushLayout };
    pipeline = device->createComputePipeline(pipeDesc);
    if (pipeline == nullptr)
    {
        LogSubd(print, "Warning: RHI: failed to create subdivision compute pipeline");
        Release();
        return false;
    }

    created = true;
    return true;
}

void RhiSubdPass::Release()
{
    pipeline = nullptr;
    bindingLayout = nullptr;
    shader = nullptr;
    weightsBuffer = nullptr;
    weightsCapacity = 0u;
    outVertsBuffer = nullptr;
    outVertsCapacity = 0u;
    indicesBuffer = nullptr;
    indicesCapacity = 0u;
    for (SlotStaging &s : slots)
    {
        s.coarseVertices.clear();
        s.batches.clear();
        s.workgroupBatchMap.clear();
        s.indexCopies.clear();
        s.totalWorkgroups = 0u;
        s.coarseVertexBuffer = nullptr;
        s.coarseVertexCapacity = 0u;
        s.batchBuffer = nullptr;
        s.batchCapacity = 0u;
        s.workgroupMapBuffer = nullptr;
        s.workgroupMapCapacity = 0u;
        s.bindingSet = nullptr;
        for (nvrhi::IBuffer *&ref : s.cachedRefs)
        {
            ref = nullptr;
        }
    }
    uploadedTables.clear();
    pendingUploads.clear();
    arenaWeightCount = 0u;
    arenaOutVertCount = 0u;
    arenaIndexCount = 0u;
    created = false;
    device = nullptr;
    frameContext = nullptr;
}

void RhiSubdPass::BeginSlot(uint32_t frameIndex)
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }
    std::lock_guard<std::mutex> lock(stagingMutex);
    SlotStaging &slot = slots[frameIndex];
    slot.coarseVertices.clear();
    slot.batches.clear();
    slot.workgroupBatchMap.clear();
    slot.indexCopies.clear();
    slot.totalWorkgroups = 0u;
}

RhiSubdPass::StencilGpuSlice RhiSubdPass::EnsureStencilRegisteredLocked(
    const std::shared_ptr<const SubdStencilTable> &table)
{
    const auto it = uploadedTables.find(table->tableId);
    if (it != uploadedTables.end())
    {
        return it->second;
    }
    StencilGpuSlice slice;
    slice.weightOffset = arenaWeightCount;
    slice.outVertOffset = arenaOutVertCount;
    slice.indexOffset = arenaIndexCount;
    arenaWeightCount += static_cast<uint32_t>(table->weights.size());
    arenaOutVertCount += static_cast<uint32_t>(table->outVerts.size());
    arenaIndexCount += static_cast<uint32_t>(table->indices.size());
    uploadedTables.emplace(table->tableId, slice);
    pendingUploads.push_back({ table, slice });
    return slice;
}

void RhiSubdPass::AppendBatch(uint32_t frameIndex, SubdDynamicBatchSubmit &&batch)
{
    if (!created || frameIndex >= MAX_FRAMES_IN_FLIGHT ||
        batch.table == nullptr || batch.table->isPassThrough ||
        batch.table->subdVertexCount == 0u || batch.coarseVertices.empty() ||
        batch.coarseVertices.size() < batch.table->coarseVertexCount)
    {
        return;
    }

    std::lock_guard<std::mutex> lock(stagingMutex);
    const StencilGpuSlice slice = EnsureStencilRegisteredLocked(batch.table);
    SlotStaging &slot = slots[frameIndex];

    const uint32_t srcBaseVertex = static_cast<uint32_t>(slot.coarseVertices.size());
    slot.coarseVertices.insert(slot.coarseVertices.end(),
                               batch.coarseVertices.begin(),
                               batch.coarseVertices.end());

    const uint32_t outVertCount = batch.table->subdVertexCount;
    const uint32_t groupCount =
        (outVertCount + COMPUTE_SUBDIVIDE_GROUP_SIZE_X - 1u) / COMPUTE_SUBDIVIDE_GROUP_SIZE_X;
    const uint32_t batchIdx = static_cast<uint32_t>(slot.batches.size());

    ShSubdBatchDesc desc = {};
    desc.srcBaseVertex = srcBaseVertex;
    desc.dstBaseVertex = batch.dstBaseVertex;
    desc.stencilVertOffset = slice.outVertOffset;
    desc.outVertexCount = outVertCount;
    desc.firstWorkgroup = slot.totalWorkgroups;
    desc.flags = batch.bakedNormalBasis ? SUBD_BATCH_FLAG_BAKED_NORMALS : 0u;
    desc.phongStrength = std::clamp(batch.phongStrength, 0.0f, 1.0f);
    desc.stencilWeightOffset = slice.weightOffset;
    slot.batches.push_back(desc);

    slot.workgroupBatchMap.resize(size_t(slot.totalWorkgroups) + groupCount, batchIdx);
    slot.totalWorkgroups += groupCount;

    if (batch.table->subdIndexCount > 0u)
    {
        slot.indexCopies.push_back({ slice.indexOffset, batch.dstBaseIndex, batch.table->subdIndexCount });
    }
}

bool RhiSubdPass::HasBatches(uint32_t frameIndex) const noexcept
{
    if (!created || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return false;
    }
    std::lock_guard<std::mutex> lock(stagingMutex);
    return !slots[frameIndex].batches.empty();
}

bool RhiSubdPass::EnsureArenaBuffer(nvrhi::ICommandList *pCommandList,
                                    nvrhi::BufferHandle &buffer,
                                    uint64_t &capacity,
                                    uint64_t requiredBytes,
                                    uint64_t usedBytesBefore,
                                    uint32_t stride,
                                    const char *name)
{
    if (buffer != nullptr && capacity >= requiredBytes)
    {
        return true;
    }
    const uint64_t newCap = NextPow2Bytes(requiredBytes, capacity, 65536u);
    nvrhi::BufferDesc desc;
    desc.byteSize = newCap;
    desc.structStride = stride;
    desc.canHaveUAVs = false;
    desc.initialState = nvrhi::ResourceStates::CopyDest;
    desc.keepInitialState = true;
    desc.debugName = name;
    nvrhi::BufferHandle createdBuf = device->createBuffer(desc);
    if (createdBuf == nullptr)
    {
        LogSubd(print, "Warning: RHI: failed to allocate subdivision stencil arena buffer");
        return false;
    }
    if (buffer != nullptr)
    {
        if (usedBytesBefore > 0u)
        {
            pCommandList->copyBuffer(createdBuf.Get(), 0u, buffer.Get(), 0u, usedBytesBefore);
        }
        frameContext->Retire(std::move(buffer));
    }
    buffer = std::move(createdBuf);
    capacity = newCap;
    return true;
}

bool RhiSubdPass::EnsureSlotBuffer(nvrhi::BufferHandle &buffer,
                                   uint64_t &capacity,
                                   uint64_t requiredBytes,
                                   uint32_t stride,
                                   const char *name)
{
    if (buffer != nullptr && capacity >= requiredBytes)
    {
        return true;
    }
    const uint64_t newCap = NextPow2Bytes(requiredBytes, capacity, 4096u);
    nvrhi::BufferDesc desc;
    desc.byteSize = newCap;
    desc.structStride = stride;
    desc.initialState = nvrhi::ResourceStates::CopyDest;
    desc.keepInitialState = true;
    desc.debugName = name;
    nvrhi::BufferHandle createdBuf = device->createBuffer(desc);
    if (createdBuf == nullptr)
    {
        return false;
    }
    if (buffer != nullptr)
    {
        frameContext->Retire(std::move(buffer));
    }
    buffer = std::move(createdBuf);
    capacity = newCap;
    return true;
}

bool RhiSubdPass::EnsureArenaBuffers(nvrhi::ICommandList *pCommandList,
                                     uint64_t wBytes,
                                     uint64_t oBytes,
                                     uint64_t iBytes)
{
    uint64_t oldUsedW = wBytes;
    uint64_t oldUsedO = oBytes;
    uint64_t oldUsedI = iBytes;
    for (const PendingTableUpload &up : pendingUploads)
    {
        oldUsedW = std::min(oldUsedW, uint64_t(up.slice.weightOffset) * sizeof(ShSubdWeightEntry));
        oldUsedO = std::min(oldUsedO, uint64_t(up.slice.outVertOffset) * sizeof(ShSubdOutputVertexDesc));
        oldUsedI = std::min(oldUsedI, uint64_t(up.slice.indexOffset) * sizeof(uint32_t));
    }

    return EnsureArenaBuffer(pCommandList, weightsBuffer, weightsCapacity, wBytes, oldUsedW,
                             sizeof(ShSubdWeightEntry), "RHI SubD weights") &&
           EnsureArenaBuffer(pCommandList, outVertsBuffer, outVertsCapacity, oBytes, oldUsedO,
                             sizeof(ShSubdOutputVertexDesc), "RHI SubD outVerts") &&
           EnsureArenaBuffer(pCommandList, indicesBuffer, indicesCapacity,
                             std::max<uint64_t>(iBytes, 16u), oldUsedI,
                             sizeof(uint32_t), "RHI SubD indices");
}

void RhiSubdPass::WritePendingTableUpload(nvrhi::ICommandList *pCommandList,
                                          const PendingTableUpload &up)
{
    if (up.table == nullptr || up.table->isPassThrough)
    {
        return;
    }
    if (!up.table->weights.empty())
    {
        pCommandList->writeBuffer(weightsBuffer.Get(),
                                  up.table->weights.data(),
                                  up.table->weights.size() * sizeof(ShSubdWeightEntry),
                                  uint64_t(up.slice.weightOffset) * sizeof(ShSubdWeightEntry));
    }
    if (!up.table->outVerts.empty())
    {
        pCommandList->writeBuffer(outVertsBuffer.Get(),
                                  up.table->outVerts.data(),
                                  up.table->outVerts.size() * sizeof(ShSubdOutputVertexDesc),
                                  uint64_t(up.slice.outVertOffset) * sizeof(ShSubdOutputVertexDesc));
    }
    if (!up.table->indices.empty())
    {
        pCommandList->writeBuffer(indicesBuffer.Get(),
                                  up.table->indices.data(),
                                  up.table->indices.size() * sizeof(uint32_t),
                                  uint64_t(up.slice.indexOffset) * sizeof(uint32_t));
    }
}

void RhiSubdPass::FlushPendingTableUploads(nvrhi::ICommandList *pCommandList)
{
    if (pendingUploads.empty() && weightsBuffer != nullptr && outVertsBuffer != nullptr &&
        indicesBuffer != nullptr)
    {
        return;
    }
    const uint64_t wBytes = uint64_t(arenaWeightCount) * sizeof(ShSubdWeightEntry);
    const uint64_t oBytes = uint64_t(arenaOutVertCount) * sizeof(ShSubdOutputVertexDesc);
    const uint64_t iBytes = uint64_t(arenaIndexCount) * sizeof(uint32_t);
    if (wBytes == 0u || oBytes == 0u)
    {
        return;
    }
    if (!EnsureArenaBuffers(pCommandList, wBytes, oBytes, iBytes))
    {
        return;
    }
    for (const PendingTableUpload &up : pendingUploads)
    {
        WritePendingTableUpload(pCommandList, up);
    }
    pendingUploads.clear();
}

bool RhiSubdPass::UploadSlotBuffersAndCopyIndices(nvrhi::ICommandList *pCommandList,
                                                  SlotStaging &slot,
                                                  nvrhi::IBuffer *pDstIndices)
{
    const uint64_t coarseBytes = slot.coarseVertices.size() * sizeof(ShVertex);
    const uint64_t batchBytes = slot.batches.size() * sizeof(ShSubdBatchDesc);
    const uint64_t mapBytes = slot.workgroupBatchMap.size() * sizeof(uint32_t);
    if (!EnsureSlotBuffer(slot.coarseVertexBuffer, slot.coarseVertexCapacity, coarseBytes, sizeof(ShVertex), "RHI SubD coarse") ||
        !EnsureSlotBuffer(slot.batchBuffer, slot.batchCapacity, batchBytes, sizeof(ShSubdBatchDesc), "RHI SubD batches") ||
        !EnsureSlotBuffer(slot.workgroupMapBuffer, slot.workgroupMapCapacity, mapBytes, sizeof(uint32_t), "RHI SubD wgMap"))
    {
        return false;
    }

    pCommandList->writeBuffer(slot.coarseVertexBuffer.Get(), slot.coarseVertices.data(), size_t(coarseBytes), 0);
    pCommandList->writeBuffer(slot.batchBuffer.Get(), slot.batches.data(), size_t(batchBytes), 0);
    pCommandList->writeBuffer(slot.workgroupMapBuffer.Get(), slot.workgroupBatchMap.data(), size_t(mapBytes), 0);

    for (const IndexCopyCmd &cp : slot.indexCopies)
    {
        pCommandList->copyBuffer(pDstIndices,
                                 uint64_t(cp.dstIndexOffset) * sizeof(uint32_t),
                                 indicesBuffer.Get(),
                                 uint64_t(cp.srcIndexOffset) * sizeof(uint32_t),
                                 uint64_t(cp.indexCount) * sizeof(uint32_t));
    }
    return true;
}

bool RhiSubdPass::EnsureSlotBindingSet(SlotStaging &slot, nvrhi::IBuffer *pDstVertices)
{
    nvrhi::IBuffer *refs[6] = {
        slot.coarseVertexBuffer.Get(),
        weightsBuffer.Get(),
        outVertsBuffer.Get(),
        slot.batchBuffer.Get(),
        slot.workgroupMapBuffer.Get(),
        pDstVertices,
    };
    bool same = (slot.bindingSet != nullptr);
    for (int i = 0; i < 6; ++i)
    {
        same = same && (slot.cachedRefs[i] == refs[i]);
    }
    if (same)
    {
        return true;
    }
    if (slot.bindingSet != nullptr)
    {
        frameContext->Retire(std::move(slot.bindingSet));
    }
    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, refs[0]));
    setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1, refs[1]));
    setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(2, refs[2]));
    setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(3, refs[3]));
    setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(4, refs[4]));
    setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(5, refs[5]));
    slot.bindingSet = device->createBindingSet(setDesc, bindingLayout);
    if (slot.bindingSet == nullptr)
    {
        return false;
    }
    for (int i = 0; i < 6; ++i)
    {
        slot.cachedRefs[i] = refs[i];
    }
    return true;
}

void RhiSubdPass::RecordDynamic(nvrhi::ICommandList *pCommandList,
                                uint32_t frameIndex,
                                nvrhi::IBuffer *pDstVertices,
                                nvrhi::IBuffer *pDstIndices)
{
    if (!created || pCommandList == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT ||
        pDstVertices == nullptr || pDstIndices == nullptr)
    {
        return;
    }

    std::lock_guard<std::mutex> lock(stagingMutex);
    SlotStaging &slot = slots[frameIndex];
    if (slot.batches.empty() || slot.totalWorkgroups == 0u)
    {
        return;
    }

    FlushPendingTableUploads(pCommandList);
    if (weightsBuffer == nullptr || outVertsBuffer == nullptr || indicesBuffer == nullptr)
    {
        return;
    }
    if (!UploadSlotBuffersAndCopyIndices(pCommandList, slot, pDstIndices) ||
        !EnsureSlotBindingSet(slot, pDstVertices))
    {
        return;
    }

    ShSubdPushConstants push = {};
    push.totalWorkgroups = slot.totalWorkgroups;

    nvrhi::ComputeState state;
    state.setPipeline(pipeline);
    state.addBindingSet(slot.bindingSet);
    pCommandList->setComputeState(state);
    pCommandList->setPushConstants(&push, sizeof(push));
    pCommandList->dispatch(slot.totalWorkgroups, 1u, 1u);
}

} // namespace qray::rhi
