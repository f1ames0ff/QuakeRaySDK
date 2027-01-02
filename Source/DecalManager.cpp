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

#include "DecalManager.h"

#include "Matrix.h"
#include "VisibilityZoneGraph.h"
#include "Generated/ShaderCommonC.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace
{
    constexpr uint32_t DECAL_MAX_COUNT = 4096;

    uint32_t PackDecalMeta(const QrDecalUploadInfo &uploadInfo)
    {
        const float    opacity        = (uploadInfo.opacity > 0.0f) ? std::clamp(uploadInfo.opacity, 0.0f, 1.0f) : 1.0f;
        const float    heat           = std::clamp(uploadInfo.emissiveHeat, 0.0f, 1.0f);
        const uint32_t packedOpacity  = static_cast<uint32_t>(std::clamp(std::lround(opacity * 65535.0f), 1L, 65535L));
        const uint32_t packedHeat     = static_cast<uint32_t>(std::clamp(std::lround(heat * 32767.0f), 0L, 32767L));
        const uint32_t dynamicOnlyBit =
            (uploadInfo.flags & QR_DECAL_UPLOAD_DYNAMIC_ONLY_BIT) ? (1u << 31u) : 0u;
        return packedOpacity | (packedHeat << 16u) | dynamicOnlyBit;
    }
}

qray::DecalManager::DecalManager(
    VkDevice _device,
    std::shared_ptr<MemoryAllocator> &_allocator,
    const std::shared_ptr<ShaderManager> &_shaderManager,
    const std::shared_ptr<GlobalUniform> &_uniform,
    std::shared_ptr<Framebuffers> _storageFramebuffers,
    const std::shared_ptr<TextureManager> &_textureManager)
    : decalCount(0),
      lastUploadedDecalCount(0),
      lastCulledDecalCount(0),
      lastZoneCulledDecalCount(0)
{
    instanceBuffer = std::make_unique<AutoBuffer>(_allocator);
    instanceBuffer->Create(
        DECAL_MAX_COUNT * sizeof(ShDecalInstance),
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        "Decal instance buffer");
}

qray::DecalManager::~DecalManager() = default;

void qray::DecalManager::PrepareForFrame(uint32_t frameIndex)
{
    decalCount = 0;
    lastUploadedDecalCount = 0;
    lastCulledDecalCount = 0;
    lastZoneCulledDecalCount = 0;
    if (frameIndex < MAX_FRAMES_IN_FLIGHT)
    {
        pendingDecals[frameIndex].clear();
        tracedDecals[frameIndex].clear();
    }
}

void qray::DecalManager::Upload(uint32_t frameIndex, const QrDecalUploadInfo &uploadInfo,
                                const std::shared_ptr<TextureManager> &textureManager)
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT || decalCount >= DECAL_MAX_COUNT)
    {
        return;
    }

    ShDecalInstance decalInstance = {};
    if (!InvertAffineRows(uploadInfo.transform,
                          decalInstance.invRow0,
                          decalInstance.invRow1,
                          decalInstance.invRow2))
    {
        return;
    }

    const MaterialTextures materialTextures = textureManager->GetMaterialTextures(uploadInfo.material);
    decalInstance.textureAlbedoAlpha      = materialTextures.indices[MATERIAL_ALBEDO_ALPHA_INDEX];
    decalInstance.textureRougnessMetallic = materialTextures.indices[MATERIAL_ROUGHNESS_METALLIC_EMISSION_INDEX];
    decalInstance.textureNormals          = materialTextures.indices[MATERIAL_NORMAL_INDEX];
    decalInstance.__pad0                  = PackDecalMeta(uploadInfo);
    Matrix::ToMat4Transposed(decalInstance.transform, uploadInfo.transform);

    PendingDecal pending = {};
    pending.instance = decalInstance;
    ComputeDecalWorldAabb(uploadInfo.transform, pending.aabbMin, pending.aabbMax);
    pendingDecals[frameIndex].push_back(pending);

    ShDecalInstance *pFrameInstances = static_cast<ShDecalInstance *>(instanceBuffer->GetMapped(frameIndex));
    pFrameInstances[decalCount] = decalInstance;
    decalCount++;
    lastUploadedDecalCount = decalCount;
    lastCulledDecalCount = 0;

    if (tracedDecals[frameIndex].size() < MAX_TRACED_DECALS &&
        decalInstance.textureAlbedoAlpha != EMPTY_TEXTURE_INDEX)
    {
        ShTracedDecal traced = {};
        std::memcpy(traced.invRow0, decalInstance.invRow0, sizeof(traced.invRow0));
        std::memcpy(traced.invRow1, decalInstance.invRow1, sizeof(traced.invRow1));
        std::memcpy(traced.invRow2, decalInstance.invRow2, sizeof(traced.invRow2));
        std::memcpy(traced.aabbMin, pending.aabbMin, sizeof(pending.aabbMin));
        std::memcpy(traced.aabbMax, pending.aabbMax, sizeof(pending.aabbMax));
        traced.aabbMin[3] = std::bit_cast<float>(decalInstance.textureAlbedoAlpha);
        traced.aabbMax[3] = std::bit_cast<float>(decalInstance.__pad0);
        tracedDecals[frameIndex].push_back(traced);
    }
}

void qray::DecalManager::FinalizeForFrame(uint32_t frameIndex,
                                          const float *pViewProjColMajor,
                                          const VisibilityZoneEvalContext *pZoneCtx)
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    const bool zoneCull =
        pZoneCtx != nullptr && pZoneCtx->pGraph != nullptr && pZoneCtx->pState != nullptr &&
        pZoneCtx->pState->cullEffectsActive && !pZoneCtx->pState->failSafeAllActive;
    const bool hasFrustum = (pViewProjColMajor != nullptr);
    const FrustumPlanes frustum = hasFrustum ? ExtractFrustumPlanes(pViewProjColMajor) : FrustumPlanes{};

    const std::vector<PendingDecal> &pending = pendingDecals[frameIndex];
    ShDecalInstance *pFrameInstances = static_cast<ShDecalInstance *>(instanceBuffer->GetMapped(frameIndex));
    uint32_t visibleCount = 0u;
    uint32_t zoneCulledCount = 0u;
    for (const PendingDecal &entry : pending)
    {
        if (zoneCull && !pZoneCtx->pGraph->IsWorldAabbVisible(
                            *pZoneCtx->pState, entry.aabbMin, entry.aabbMax,
                            pZoneCtx->pState->visibleZones, false))
        {
            ++zoneCulledCount;
            continue;
        }
        if (hasFrustum && !IsAabbInsideFrustum(frustum, entry.aabbMin, entry.aabbMax))
        {
            continue;
        }
        pFrameInstances[visibleCount++] = entry.instance;
    }

    if (zoneCull)
    {
        std::vector<ShTracedDecal> &traced = tracedDecals[frameIndex];
        size_t kept = 0u;
        for (size_t i = 0u; i < traced.size(); ++i)
        {
            if (pZoneCtx->pGraph->IsWorldAabbVisible(
                    *pZoneCtx->pState, traced[i].aabbMin, traced[i].aabbMax,
                    pZoneCtx->pState->visibleZones, false))
            {
                if (kept != i)
                {
                    traced[kept] = traced[i];
                }
                ++kept;
            }
        }
        traced.resize(kept);
    }

    decalCount = visibleCount;
    lastUploadedDecalCount = visibleCount;
    lastCulledDecalCount = static_cast<uint32_t>(pending.size()) - visibleCount;
    lastZoneCulledDecalCount = zoneCulledCount;
}

VkBuffer qray::DecalManager::GetStagingBuffer(uint32_t frameIndex)
{
    return instanceBuffer->GetStaging(frameIndex);
}

VkBuffer qray::DecalManager::GetDeviceLocalBuffer() const
{
    return instanceBuffer->GetDeviceLocal();
}

VkDeviceSize qray::DecalManager::GetBufferSize() const
{
    return instanceBuffer->GetSize();
}

VkDeviceSize qray::DecalManager::GetCopySize() const
{
    return static_cast<VkDeviceSize>(decalCount) * sizeof(ShDecalInstance);
}

uint32_t qray::DecalManager::GetDecalCount() const
{
    return decalCount;
}

uint32_t qray::DecalManager::GetLastUploadedDecalCount() const
{
    return lastUploadedDecalCount;
}

uint32_t qray::DecalManager::GetLastCulledDecalCount() const
{
    return lastCulledDecalCount;
}

uint32_t qray::DecalManager::GetLastZoneCulledDecalCount() const
{
    return lastZoneCulledDecalCount;
}

const qray::ShTracedDecal *qray::DecalManager::GetTracedDecals(uint32_t frameIndex) const
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT || tracedDecals[frameIndex].empty())
    {
        return nullptr;
    }
    return tracedDecals[frameIndex].data();
}

uint32_t qray::DecalManager::GetTracedDecalCount(uint32_t frameIndex) const
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return 0u;
    }
    return static_cast<uint32_t>(tracedDecals[frameIndex].size());
}

void qray::DecalManager::ResetUploads()
{
    decalCount = 0;
    lastUploadedDecalCount = 0;
    lastCulledDecalCount = 0;
    lastZoneCulledDecalCount = 0;
    for (std::vector<PendingDecal> &slotPending : pendingDecals)
    {
        slotPending.clear();
    }
    for (std::vector<ShTracedDecal> &slotDecals : tracedDecals)
    {
        slotDecals.clear();
    }
}

void qray::DecalManager::OnShaderReload(const ShaderManager *shaderManager)
{
}

void qray::DecalManager::OnFramebuffersSizeChange(const ResolutionState &resolutionState)
{
}
