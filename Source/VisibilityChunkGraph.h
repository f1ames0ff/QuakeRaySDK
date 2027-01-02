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

#include <array>
#include <bit>
#include <cstdint>
#include <vector>

namespace qray
{

constexpr uint32_t kMaxVisibilityChunks = 512u;
constexpr uint32_t kVisibilityChunkMaskWords = 16u;
constexpr uint32_t kVisibilityChunkMaskQwords = 8u;
constexpr uint32_t kVisibilityHysteresisFrames = 24u;
constexpr uint32_t kMinGeometriesForChunking = 4u;
constexpr float kMinWorldExtentForChunking = 4.0f;

struct VisibilityMask512
{
    uint64_t words[kVisibilityChunkMaskQwords] = {};

    void Set(uint32_t bit) noexcept
    {
        if (bit < kMaxVisibilityChunks)
        {
            words[bit >> 6u] |= (uint64_t(1u) << (bit & 63u));
        }
    }

    void Clear(uint32_t bit) noexcept
    {
        if (bit < kMaxVisibilityChunks)
        {
            words[bit >> 6u] &= ~(uint64_t(1u) << (bit & 63u));
        }
    }

    bool Test(uint32_t bit) const noexcept
    {
        if (bit >= kMaxVisibilityChunks)
        {
            return false;
        }
        return (words[bit >> 6u] & (uint64_t(1u) << (bit & 63u))) != 0u;
    }

    void OrWith(const VisibilityMask512 &other) noexcept
    {
        for (uint32_t i = 0u; i < kVisibilityChunkMaskQwords; ++i)
        {
            words[i] |= other.words[i];
        }
    }

    void AndWith(const VisibilityMask512 &other) noexcept
    {
        for (uint32_t i = 0u; i < kVisibilityChunkMaskQwords; ++i)
        {
            words[i] &= other.words[i];
        }
    }

    bool Intersects(const VisibilityMask512 &other) const noexcept
    {
        for (uint32_t i = 0u; i < kVisibilityChunkMaskQwords; ++i)
        {
            if ((words[i] & other.words[i]) != 0u)
            {
                return true;
            }
        }
        return false;
    }

    bool Any() const noexcept
    {
        for (uint32_t i = 0u; i < kVisibilityChunkMaskQwords; ++i)
        {
            if (words[i] != 0u)
            {
                return true;
            }
        }
        return false;
    }

    uint32_t PopCount() const noexcept
    {
        uint32_t count = 0u;
        for (uint32_t i = 0u; i < kVisibilityChunkMaskQwords; ++i)
        {
            count += static_cast<uint32_t>(std::popcount(words[i]));
        }
        return count;
    }

    void FromUint32Words(const uint32_t w[kVisibilityChunkMaskWords]) noexcept
    {
        for (uint32_t i = 0u; i < kVisibilityChunkMaskQwords; ++i)
        {
            words[i] = uint64_t(w[i * 2u]) | (uint64_t(w[i * 2u + 1u]) << 32u);
        }
    }

    void ToUint32Words(uint32_t out[kVisibilityChunkMaskWords]) const noexcept
    {
        for (uint32_t i = 0u; i < kVisibilityChunkMaskQwords; ++i)
        {
            out[i * 2u] = static_cast<uint32_t>(words[i] & 0xFFFFFFFFull);
            out[i * 2u + 1u] = static_cast<uint32_t>(words[i] >> 32u);
        }
    }
};

struct FrustumPlanes
{
    float planes[6][4] = {};
    bool valid = false;

    static FrustumPlanes ExtractFrustumPlanes(const float viewProjColMajor[16]) noexcept;
    bool IntersectsAabb(const float minB[3], const float maxB[3], float pad = 0.0f) const noexcept;
    bool IntersectsSphere(const float center[3], float radius) const noexcept;
};

struct VisibilityChunkInputGeom
{
    uint32_t filter = 0u;
    uint32_t localIndex = 0u;
    float aabbMin[3] = {};
    float aabbMax[3] = {};
    uint32_t primaryCluster = 0u;
    bool hasCluster = false;
    bool multiCluster = false;
    bool isOpaqueOccluder = false;
};

struct VisibilityChunkDesc
{
    float aabbMin[3] = {};
    float aabbMax[3] = {};
    float centroid[3] = {};
    uint32_t geomCount = 0u;
};

struct VisibilityChunkSnapshot
{
    uint32_t staticGeneration = 0u;
    uint32_t chunkCount = 0u;
    bool cullingActive = false;
    const VisibilityChunkDesc *chunks = nullptr;
    VisibilityMask512 activeMask;
    const VisibilityMask512 *connectivity = nullptr;
};

struct HybridCullingDiagnostics
{
    uint32_t staticChunkCount = 0u;
    uint32_t activeStaticChunkCount = 0u;
    uint32_t culledStaticChunkCount = 0u;
    uint32_t culledInstancedDrawCount = 0u;
    uint32_t culledGridLightCount = 0u;
    uint32_t uploadedDecalCount = 0u;
    uint32_t culledDecalCount = 0u;
    uint32_t uploadedSmokePuffCount = 0u;
    uint32_t lastGpuChunkVisMaskWord0 = 0u;
    uint32_t activeChunkMaskWords[kVisibilityChunkMaskWords] = {};
};

bool GetHybridCullingDiagnostics(void *qrInstance, HybridCullingDiagnostics &outDiagnostics);

class VisibilityChunkGraph
{
public:
    void Reset();

    bool IsCullingActive() const noexcept { return cullingActive; }
    uint32_t GetChunkCount() const noexcept { return static_cast<uint32_t>(chunks.size()); }
    uint32_t GetStaticGeneration() const noexcept { return staticGeneration; }
    const VisibilityChunkDesc *GetChunks() const noexcept { return chunks.empty() ? nullptr : chunks.data(); }

    void Build(uint32_t staticGen,
               const std::vector<VisibilityChunkInputGeom> &geoms,
               const std::vector<std::array<float, 9>> &opaqueOccluderTris,
               std::vector<uint32_t> &outChunkIdPerGeom);

    void UpdateFrameVisibility(const float cameraPos[3],
                               const FrustumPlanes &frustum,
                               const uint32_t gpuVisWords[kVisibilityChunkMaskWords],
                               bool hasValidGpuFeedback,
                               const std::vector<std::array<float, 6>> &dirtyMoverAabbs,
                               uint32_t frameId);

    VisibilityChunkSnapshot GetSnapshot() const noexcept;
    VisibilityMask512 ComputeLightChunkMask(const float origin[3], float reach) const noexcept;

private:
    uint32_t FindCameraChunk(const float cameraPos[3]) const noexcept;
    void WakeChunkAndNeighbors(uint32_t chunkId, std::vector<uint8_t> &refreshed) noexcept;
    void RefreshNearbyChunks(uint32_t camChunk,
                             const float cameraPos[3],
                             std::vector<uint8_t> &refreshed) noexcept;
    void RefreshDirtyMoverChunks(const std::vector<std::array<float, 6>> &dirtyMoverAabbs,
                                 std::vector<uint8_t> &refreshed) noexcept;
    void FinalizeActiveMask(const std::vector<uint8_t> &refreshed) noexcept;

    uint32_t staticGeneration = 0u;
    bool cullingActive = false;
    bool initialized = false;
    uint32_t prevCamChunk = 0u;
    float prevCameraPos[3] = {};
    uint32_t lastFrameId = 0u;

    std::vector<VisibilityChunkDesc> chunks;
    std::vector<VisibilityMask512> connectivity;
    std::vector<uint32_t> holdFrames;
    VisibilityMask512 activeMask;
};

} // namespace qray
