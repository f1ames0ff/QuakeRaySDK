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

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "../Common.h"
#include "../Generated/ShaderCommonC.h"
#include "../SubdivisionMesh.h"
#include <nvrhi/nvrhi.h>

namespace qray::rhi
{

class RhiFrameContext;

struct SubdDynamicBatchSubmit
{
    std::shared_ptr<const SubdStencilTable> table;
    std::vector<ShVertex>                   coarseVertices;
    uint32_t                                dstBaseVertex    = 0u;
    uint32_t                                dstBaseIndex     = 0u;
    float                                   phongStrength    = 0.25f;
    bool                                    bakedNormalBasis = false;
};

class RhiSubdPass final
{
public:
    using PrintFunction = std::function<void(const char *)>;

    RhiSubdPass();
    ~RhiSubdPass();

    RhiSubdPass(const RhiSubdPass &) = delete;
    RhiSubdPass(RhiSubdPass &&) noexcept = delete;
    RhiSubdPass &operator=(const RhiSubdPass &) = delete;
    RhiSubdPass &operator=(RhiSubdPass &&) noexcept = delete;

    bool Create(nvrhi::IDevice *pDevice,
                RhiFrameContext *pFrameContext,
                const char *pShaderFolderPath,
                PrintFunction pfnPrint);
    void Release();

    bool IsCreated() const noexcept { return created; }

    void BeginSlot(uint32_t frameIndex);
    void AppendBatch(uint32_t frameIndex, SubdDynamicBatchSubmit &&batch);
    bool HasBatches(uint32_t frameIndex) const noexcept;

    void RecordDynamic(nvrhi::ICommandList *pCommandList,
                       uint32_t frameIndex,
                       nvrhi::IBuffer *pDstVertices,
                       nvrhi::IBuffer *pDstIndices);

private:
    struct StencilGpuSlice
    {
        uint32_t weightOffset  = 0u;
        uint32_t outVertOffset = 0u;
        uint32_t indexOffset   = 0u;
    };

    struct PendingTableUpload
    {
        std::shared_ptr<const SubdStencilTable> table;
        StencilGpuSlice                         slice;
    };

    struct IndexCopyCmd
    {
        uint32_t srcIndexOffset = 0u;
        uint32_t dstIndexOffset = 0u;
        uint32_t indexCount     = 0u;
    };

    struct SlotStaging
    {
        std::vector<ShVertex>        coarseVertices;
        std::vector<ShSubdBatchDesc> batches;
        std::vector<uint32_t>        workgroupBatchMap;
        std::vector<IndexCopyCmd>    indexCopies;
        uint32_t                     totalWorkgroups = 0u;

        nvrhi::BufferHandle          coarseVertexBuffer;
        uint64_t                     coarseVertexCapacity = 0u;
        nvrhi::BufferHandle          batchBuffer;
        uint64_t                     batchCapacity = 0u;
        nvrhi::BufferHandle          workgroupMapBuffer;
        uint64_t                     workgroupMapCapacity = 0u;
        nvrhi::BindingSetHandle      bindingSet;
        nvrhi::IBuffer              *cachedRefs[6] = {};
    };

    StencilGpuSlice EnsureStencilRegisteredLocked(const std::shared_ptr<const SubdStencilTable> &table);
    bool EnsureArenaBuffer(nvrhi::ICommandList *pCommandList,
                           nvrhi::BufferHandle &buffer,
                           uint64_t &capacity,
                           uint64_t requiredBytes,
                           uint64_t usedBytesBefore,
                           uint32_t stride,
                           const char *name);
    bool EnsureSlotBuffer(nvrhi::BufferHandle &buffer,
                          uint64_t &capacity,
                          uint64_t requiredBytes,
                          uint32_t stride,
                          const char *name);
    bool EnsureArenaBuffers(nvrhi::ICommandList *pCommandList,
                            uint64_t wBytes,
                            uint64_t oBytes,
                            uint64_t iBytes);
    void WritePendingTableUpload(nvrhi::ICommandList *pCommandList,
                                 const PendingTableUpload &up);
    void FlushPendingTableUploads(nvrhi::ICommandList *pCommandList);
    bool UploadSlotBuffersAndCopyIndices(nvrhi::ICommandList *pCommandList,
                                         SlotStaging &slot,
                                         nvrhi::IBuffer *pDstIndices);
    bool EnsureSlotBindingSet(SlotStaging &slot, nvrhi::IBuffer *pDstVertices);

    nvrhi::IDevice          *device       = nullptr;
    RhiFrameContext         *frameContext = nullptr;
    PrintFunction            print;
    bool                     created      = false;

    nvrhi::ShaderHandle          shader;
    nvrhi::BindingLayoutHandle   bindingLayout;
    nvrhi::ComputePipelineHandle pipeline;

    mutable std::mutex                             stagingMutex;
    std::unordered_map<uint32_t, StencilGpuSlice>  uploadedTables;
    std::vector<PendingTableUpload>                pendingUploads;
    uint32_t                                       arenaWeightCount  = 0u;
    uint32_t                                       arenaOutVertCount = 0u;
    uint32_t                                       arenaIndexCount   = 0u;

    nvrhi::BufferHandle weightsBuffer;
    uint64_t            weightsCapacity = 0u;
    nvrhi::BufferHandle outVertsBuffer;
    uint64_t            outVertsCapacity = 0u;
    nvrhi::BufferHandle indicesBuffer;
    uint64_t            indicesCapacity = 0u;

    SlotStaging slots[MAX_FRAMES_IN_FLIGHT];
};

} // namespace qray::rhi
