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
#include "Generated/ShaderCommonC.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace
{
    constexpr uint32_t DECAL_MAX_COUNT = 4096;

    void NormalizePlane(float outPlane[4], float a, float b, float c, float d)
    {
        const float lenSq = a * a + b * b + c * c;
        if (!std::isfinite(lenSq) || lenSq <= 1e-16f)
        {
            outPlane[0] = 0.0f;
            outPlane[1] = 0.0f;
            outPlane[2] = 0.0f;
            outPlane[3] = 0.0f;
            return;
        }
        const float invLen = 1.0f / std::sqrt(lenSq);
        outPlane[0] = a * invLen;
        outPlane[1] = b * invLen;
        outPlane[2] = c * invLen;
        outPlane[3] = d * invLen;
    }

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

bool qray::DecalManager::InvertAffineRows(const QrTransform &m,
                                        float outRow0[4],
                                        float outRow1[4],
                                        float outRow2[4])
{
    const float a00 = m.matrix[0][0], a01 = m.matrix[0][1], a02 = m.matrix[0][2];
    const float a10 = m.matrix[1][0], a11 = m.matrix[1][1], a12 = m.matrix[1][2];
    const float a20 = m.matrix[2][0], a21 = m.matrix[2][1], a22 = m.matrix[2][2];

    const float c00 = a11 * a22 - a12 * a21;
    const float c01 = a02 * a21 - a01 * a22;
    const float c02 = a01 * a12 - a02 * a11;
    const float c10 = a12 * a20 - a10 * a22;
    const float c11 = a00 * a22 - a02 * a20;
    const float c12 = a02 * a10 - a00 * a12;
    const float c20 = a10 * a21 - a11 * a20;
    const float c21 = a01 * a20 - a00 * a21;
    const float c22 = a00 * a11 - a01 * a10;
    const float det = a00 * c00 + a01 * c10 + a02 * c20;
    if (!std::isfinite(det) || std::abs(det) < 1e-12f)
    {
        return false;
    }

    const float invDet = 1.0f / det;
    const float inv[3][3] = {
        { c00 * invDet, c01 * invDet, c02 * invDet },
        { c10 * invDet, c11 * invDet, c12 * invDet },
        { c20 * invDet, c21 * invDet, c22 * invDet },
    };

    const float tx = m.matrix[0][3];
    const float ty = m.matrix[1][3];
    const float tz = m.matrix[2][3];
    if (!std::isfinite(tx) || !std::isfinite(ty) || !std::isfinite(tz))
    {
        return false;
    }

    float *rows[3] = { outRow0, outRow1, outRow2 };
    for (int r = 0; r < 3; r++)
    {
        rows[r][0] = inv[r][0];
        rows[r][1] = inv[r][1];
        rows[r][2] = inv[r][2];
        rows[r][3] = -(inv[r][0] * tx + inv[r][1] * ty + inv[r][2] * tz);
    }
    return true;
}

void qray::DecalManager::ComputeDecalWorldAabb(const QrTransform &m,
                                               float outMin[3],
                                               float outMax[3])
{
    for (int r = 0; r < 3; r++)
    {
        const float halfExt =
            0.5f * (std::abs(m.matrix[r][0]) + std::abs(m.matrix[r][1]) + std::abs(m.matrix[r][2])) + 0.005f;
        outMin[r] = m.matrix[r][3] - halfExt;
        outMax[r] = m.matrix[r][3] + halfExt;
    }
}

qray::DecalManager::FrustumPlanes qray::DecalManager::ExtractFrustumPlanes(
    const float viewProjColMajor[16])
{
    FrustumPlanes frustum = {};
    if (viewProjColMajor == nullptr)
    {
        return frustum;
    }
    const float *m = viewProjColMajor;
    // Gribb-Hartmann extraction for column-major projection * view in Vulkan NDC (z in [0, 1]).
    NormalizePlane(frustum.planes[0], m[3] + m[0], m[7] + m[4], m[11] + m[8],  m[15] + m[12]);
    NormalizePlane(frustum.planes[1], m[3] - m[0], m[7] - m[4], m[11] - m[8],  m[15] - m[12]);
    NormalizePlane(frustum.planes[2], m[3] + m[1], m[7] + m[5], m[11] + m[9],  m[15] + m[13]);
    NormalizePlane(frustum.planes[3], m[3] - m[1], m[7] - m[5], m[11] - m[9],  m[15] - m[13]);
    NormalizePlane(frustum.planes[4], m[2],        m[6],        m[10],         m[14]);
    NormalizePlane(frustum.planes[5], m[3] - m[2], m[7] - m[6], m[11] - m[10], m[15] - m[14]);
    return frustum;
}

bool qray::DecalManager::IsAabbInsideFrustum(const FrustumPlanes &frustum,
                                             const float aabbMin[3],
                                             const float aabbMax[3])
{
    for (int i = 0; i < 6; i++)
    {
        const float *p = frustum.planes[i];
        const float px = (p[0] >= 0.0f) ? aabbMax[0] : aabbMin[0];
        const float py = (p[1] >= 0.0f) ? aabbMax[1] : aabbMin[1];
        const float pz = (p[2] >= 0.0f) ? aabbMax[2] : aabbMin[2];
        if (p[0] * px + p[1] * py + p[2] * pz + p[3] < 0.0f)
        {
            return false;
        }
    }
    return true;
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
      lastCulledDecalCount(0)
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

void qray::DecalManager::FinalizeForFrame(uint32_t frameIndex, const float *pViewProjColMajor)
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    const std::vector<PendingDecal> &pending = pendingDecals[frameIndex];
    ShDecalInstance *pFrameInstances = static_cast<ShDecalInstance *>(instanceBuffer->GetMapped(frameIndex));
    if (pViewProjColMajor == nullptr)
    {
        for (size_t i = 0; i < pending.size(); i++)
        {
            pFrameInstances[i] = pending[i].instance;
        }
        decalCount = static_cast<uint32_t>(pending.size());
        lastUploadedDecalCount = decalCount;
        lastCulledDecalCount = 0u;
        return;
    }

    const FrustumPlanes frustum = ExtractFrustumPlanes(pViewProjColMajor);
    uint32_t visibleCount = 0u;
    for (const PendingDecal &entry : pending)
    {
        if (IsAabbInsideFrustum(frustum, entry.aabbMin, entry.aabbMax))
        {
            pFrameInstances[visibleCount++] = entry.instance;
        }
    }
    decalCount = visibleCount;
    lastUploadedDecalCount = visibleCount;
    lastCulledDecalCount = static_cast<uint32_t>(pending.size()) - visibleCount;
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
