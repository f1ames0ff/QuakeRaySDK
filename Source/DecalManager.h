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

#include "AutoBuffer.h"
#include "Common.h"
#include "Framebuffers.h"
#include "Generated/ShaderCommonC.h"
#include "GlobalUniform.h"
#include "ShaderManager.h"
#include "TextureManager.h"

#include <cstdint>
#include <vector>

namespace qray
{

struct alignas(16) ShTracedDecal
{
    float invRow0[4];
    float invRow1[4];
    float invRow2[4];
    float aabbMin[4];
    float aabbMax[4];
};
static_assert(sizeof(ShTracedDecal) == 80, "ShTracedDecal must be 80 bytes");

class DecalManager : public IShaderDependency, public IFramebuffersDependency
{
public:
    static constexpr uint32_t MAX_TRACED_DECALS = 1024u;

    DecalManager(VkDevice device,
                 std::shared_ptr<MemoryAllocator> &allocator,
                 const std::shared_ptr<ShaderManager> &shaderManager,
                 const std::shared_ptr<GlobalUniform> &uniform,
                 std::shared_ptr<Framebuffers> _storageFramebuffers,
                 const std::shared_ptr<TextureManager> &textureManager);
    ~DecalManager() override;

    DecalManager(const DecalManager &other) = delete;
    DecalManager(DecalManager &&other) noexcept = delete;
    DecalManager &operator=(const DecalManager &other) = delete;
    DecalManager &operator=(DecalManager &&other) noexcept = delete;

    struct FrustumPlanes
    {
        float planes[6][4];
    };

    static bool InvertAffineRows(const QrTransform &m,
                                 float outRow0[4],
                                 float outRow1[4],
                                 float outRow2[4]);
    static void ComputeDecalWorldAabb(const QrTransform &m,
                                      float outMin[3],
                                      float outMax[3]);
    static FrustumPlanes ExtractFrustumPlanes(const float viewProjColMajor[16]);
    static bool IsAabbInsideFrustum(const FrustumPlanes &frustum,
                                    const float aabbMin[3],
                                    const float aabbMax[3]);

    void PrepareForFrame(uint32_t frameIndex);
    void Upload(uint32_t frameIndex, const QrDecalUploadInfo &uploadInfo,
                const std::shared_ptr<TextureManager> &textureManager);
    void FinalizeForFrame(uint32_t frameIndex, const float *pViewProjColMajor);

    VkBuffer GetStagingBuffer(uint32_t frameIndex);
    VkBuffer GetDeviceLocalBuffer() const;
    VkDeviceSize GetBufferSize() const;
    VkDeviceSize GetCopySize() const;
    uint32_t GetDecalCount() const;
    uint32_t GetLastUploadedDecalCount() const;
    uint32_t GetLastCulledDecalCount() const;
    const ShTracedDecal *GetTracedDecals(uint32_t frameIndex) const;
    uint32_t GetTracedDecalCount(uint32_t frameIndex) const;

    void ResetUploads();

    void OnShaderReload(const ShaderManager *shaderManager) override;
    void OnFramebuffersSizeChange(const ResolutionState &resolutionState) override;

private:
    struct PendingDecal
    {
        ShDecalInstance instance;
        float aabbMin[3];
        float aabbMax[3];
    };

    std::unique_ptr<AutoBuffer> instanceBuffer;
    std::vector<PendingDecal> pendingDecals[MAX_FRAMES_IN_FLIGHT];
    std::vector<ShTracedDecal> tracedDecals[MAX_FRAMES_IN_FLIGHT];
    uint32_t decalCount;
    uint32_t lastUploadedDecalCount;
    uint32_t lastCulledDecalCount;
};

}
