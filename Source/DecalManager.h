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

#include <cmath>
#include <cstdint>
#include <vector>

namespace qray
{

struct VisibilityZoneEvalContext;

namespace decal_math_detail
{

inline void NormalizePlane(float outPlane[4], float a, float b, float c, float d)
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

} // namespace decal_math_detail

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
                                 float outRow2[4])
    {
        const float a00 = m.matrix[0][0];
        const float a01 = m.matrix[0][1];
        const float a02 = m.matrix[0][2];
        const float a10 = m.matrix[1][0];
        const float a11 = m.matrix[1][1];
        const float a12 = m.matrix[1][2];
        const float a20 = m.matrix[2][0];
        const float a21 = m.matrix[2][1];
        const float a22 = m.matrix[2][2];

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

    static void ComputeDecalWorldAabb(const QrTransform &m,
                                      float outMin[3],
                                      float outMax[3])
    {
        for (int r = 0; r < 3; r++)
        {
            const float halfExt =
                0.5f * (std::abs(m.matrix[r][0]) + std::abs(m.matrix[r][1]) +
                        std::abs(m.matrix[r][2])) + 0.005f;
            outMin[r] = m.matrix[r][3] - halfExt;
            outMax[r] = m.matrix[r][3] + halfExt;
        }
    }

    static FrustumPlanes ExtractFrustumPlanes(const float viewProjColMajor[16])
    {
        FrustumPlanes frustum = {};
        if (viewProjColMajor == nullptr)
        {
            return frustum;
        }
        const float *m = viewProjColMajor;
        // Gribb-Hartmann extraction for column-major projection * view in Vulkan NDC (z in [0, 1]).
        decal_math_detail::NormalizePlane(frustum.planes[0], m[3] + m[0], m[7] + m[4], m[11] + m[8],  m[15] + m[12]);
        decal_math_detail::NormalizePlane(frustum.planes[1], m[3] - m[0], m[7] - m[4], m[11] - m[8],  m[15] - m[12]);
        decal_math_detail::NormalizePlane(frustum.planes[2], m[3] + m[1], m[7] + m[5], m[11] + m[9],  m[15] + m[13]);
        decal_math_detail::NormalizePlane(frustum.planes[3], m[3] - m[1], m[7] - m[5], m[11] - m[9],  m[15] - m[13]);
        decal_math_detail::NormalizePlane(frustum.planes[4], m[2],        m[6],        m[10],         m[14]);
        decal_math_detail::NormalizePlane(frustum.planes[5], m[3] - m[2], m[7] - m[6], m[11] - m[10], m[15] - m[14]);
        return frustum;
    }

    static bool IsAabbInsideFrustum(const FrustumPlanes &frustum,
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

    void PrepareForFrame(uint32_t frameIndex);
    void Upload(uint32_t frameIndex, const QrDecalUploadInfo &uploadInfo,
                const std::shared_ptr<TextureManager> &textureManager);
    void FinalizeForFrame(uint32_t frameIndex,
                          const float *pViewProjColMajor,
                          const VisibilityZoneEvalContext *pZoneCtx = nullptr);

    VkBuffer GetStagingBuffer(uint32_t frameIndex);
    VkBuffer GetDeviceLocalBuffer() const;
    VkDeviceSize GetBufferSize() const;
    VkDeviceSize GetCopySize() const;
    uint32_t GetDecalCount() const;
    uint32_t GetLastUploadedDecalCount() const;
    uint32_t GetLastCulledDecalCount() const;
    uint32_t GetLastZoneCulledDecalCount() const;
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
    uint32_t lastZoneCulledDecalCount;
};

}
