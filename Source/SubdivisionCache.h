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
#include <memory>
#include <shared_mutex>
#include <unordered_map>

#include "SubdivisionMesh.h"
#include "qray/qray.h"

namespace qray
{

struct SubdCacheKey
{
    uint64_t topologyHash       = 0ull;
    uint8_t  scheme             = 0u;
    uint8_t  level              = 0u;
    uint16_t quantizedCreaseDeg = 0u; // 0 = disabled, else rounded degrees * 10
    uint8_t  hasAuthoredNormals = 1u;
    uint8_t  pad[3]             = {};

    bool operator==(const SubdCacheKey &other) const noexcept = default;
};

struct SubdCacheKeyHash
{
    size_t operator()(const SubdCacheKey &k) const noexcept
    {
        uint64_t h = k.topologyHash;
        const uint64_t meta = uint64_t(k.scheme) |
                              (uint64_t(k.level) << 8u) |
                              (uint64_t(k.quantizedCreaseDeg) << 16u) |
                              (uint64_t(k.hasAuthoredNormals) << 32u);
        h ^= meta + 0x9e3779b97f4a7c15ull + (h << 6u) + (h >> 2u);
        return static_cast<size_t>(h);
    }
};

uint64_t ComputeSubdTopologyHash(const QrGeometryUploadInfo &info);

uint64_t ComputeSubdTopologyHashRaw(const QrVertex *pVertices,
                                    uint32_t vertexCount,
                                    const uint32_t *pIndices,
                                    uint32_t indexCount,
                                    uint64_t hostTopologyKey);

uint32_t ResolveSubdEffectiveCreaseQ10(float uploadCreaseDeg, float defaultCreaseDeg);

struct SubdLodRequest
{
    uint64_t uniqueID          = 0ull;
    uint32_t requestedLevel    = 0u;
    bool     isFirstPerson     = false;
    bool     hasCameraPos      = false;
    float    cameraPos[3]      = {};
    float    worldMin[3]       = {};
    float    worldMax[3]       = {};
    float    lodLevel2Distance = 8.0f;
    float    lodLevel1Distance = 22.0f;
};

class SubdivisionCache
{
public:
    SubdivisionCache() = default;

    std::shared_ptr<const SubdStencilTable> GetOrBuild(const QrGeometryUploadInfo &info,
                                                       const SubdBuildConfig &config,
                                                       uint64_t frameNumber);

    std::shared_ptr<const SubdStencilTable> GetOrBuildRaw(const QrVertex *pVertices,
                                                          uint32_t vertexCount,
                                                          const uint32_t *pIndices,
                                                          uint32_t indexCount,
                                                          uint64_t hostTopologyKey,
                                                          const SubdBuildConfig &config,
                                                          uint64_t frameNumber);

    uint32_t ResolveLodLevel(const SubdLodRequest &req);
    void Prune(uint64_t currentFrameNumber, uint64_t maxIdleFrames = 600ull, size_t maxBytes = 64u * 1024u * 1024u);
    void Clear();

private:
    struct CacheEntry
    {
        std::shared_ptr<SubdStencilTable> table;
        uint64_t                          lastUsedFrame = 0ull;
        size_t                            bytes         = 0u;
    };

    mutable std::shared_mutex                                   mutex;
    std::unordered_map<SubdCacheKey, CacheEntry, SubdCacheKeyHash> entries;
    std::unordered_map<uint64_t, uint8_t>                       lodHistory;
    uint32_t                                                    nextTableId = 1u;
    size_t                                                      totalBytes  = 0u;
};

} // namespace qray
