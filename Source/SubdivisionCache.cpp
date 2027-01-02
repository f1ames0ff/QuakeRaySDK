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

#include "SubdivisionCache.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>

namespace qray
{

namespace
{

constexpr uint64_t kFnvOffset = 14695981039346656037ull;
constexpr uint64_t kFnvPrime  = 1099511628211ull;

inline void HashMixU64(uint64_t &h, uint64_t val)
{
    h ^= val;
    h *= kFnvPrime;
}

inline void HashMixBytes(uint64_t &h, const void *ptr, size_t byteLen)
{
    const auto *bytes = static_cast<const uint8_t *>(ptr);
    size_t i = 0u;
    while (i + 8u <= byteLen)
    {
        uint64_t word = 0ull;
        std::memcpy(&word, bytes + i, 8u);
        HashMixU64(h, word);
        i += 8u;
    }
    if (i < byteLen)
    {
        uint64_t tail = 0ull;
        std::memcpy(&tail, bytes + i, byteLen - i);
        HashMixU64(h, tail);
    }
}

uint16_t QuantizeCreaseDeg(float deg)
{
    if (!(deg > 0.0f) || deg >= 180.0f || !std::isfinite(deg))
    {
        return 0u;
    }
    return static_cast<uint16_t>(std::lround(std::clamp(deg, 0.5f, 179.9f) * 10.0f));
}

float ClosestAabbDistance(const float p[3], const float lo[3], const float hi[3])
{
    float d2 = 0.0f;
    for (int i = 0; i < 3; ++i)
    {
        const float clamped = std::clamp(p[i], lo[i], hi[i]);
        const float d = p[i] - clamped;
        d2 += d * d;
    }
    return std::sqrt(d2);
}

} // namespace

uint32_t ResolveSubdEffectiveCreaseQ10(float uploadCreaseDeg, float defaultCreaseDeg)
{
    if (uploadCreaseDeg < 0.0f)
    {
        return 0u;
    }
    const float deg = (uploadCreaseDeg > 0.0f) ? uploadCreaseDeg : defaultCreaseDeg;
    return QuantizeCreaseDeg(deg);
}

uint64_t ComputeSubdTopologyHashRaw(const QrVertex *pVertices,
                                    uint32_t vertexCount,
                                    const uint32_t *pIndices,
                                    uint32_t indexCount,
                                    uint64_t hostTopologyKey)
{
    uint64_t h = kFnvOffset;
    HashMixU64(h, vertexCount);
    HashMixU64(h, indexCount);
    if (hostTopologyKey != 0ull)
    {
        HashMixU64(h, hostTopologyKey);
        return h;
    }
    if (pIndices != nullptr && indexCount > 0u)
    {
        HashMixBytes(h, pIndices, size_t(indexCount) * sizeof(uint32_t));
    }
    if (pVertices != nullptr && vertexCount > 0u)
    {
        // Hash all vertex UV seam topology bits deterministically to distinguish split-UV layouts
        // sharing the same index count while remaining animation-invariant.
        for (uint32_t i = 0u; i < vertexCount; ++i)
        {
            uint64_t uvBits = 0ull;
            std::memcpy(&uvBits, pVertices[i].texCoord, sizeof(uvBits));
            HashMixU64(h, uvBits);
        }
    }
    return h;
}

uint64_t ComputeSubdTopologyHash(const QrGeometryUploadInfo &info)
{
    return ComputeSubdTopologyHashRaw(
        info.pVertices, info.vertexCount, info.pIndices, info.indexCount, info.subdTopologyKey);
}

std::shared_ptr<const SubdStencilTable> SubdivisionCache::GetOrBuild(const QrGeometryUploadInfo &info,
                                                                     const SubdBuildConfig &config,
                                                                     uint64_t frameNumber)
{
    return GetOrBuildRaw(
        info.pVertices, info.vertexCount, info.pIndices, info.indexCount,
        info.subdTopologyKey, config, frameNumber);
}

std::shared_ptr<const SubdStencilTable> SubdivisionCache::GetOrBuildRaw(const QrVertex *pVertices,
                                                                        uint32_t vertexCount,
                                                                        const uint32_t *pIndices,
                                                                        uint32_t indexCount,
                                                                        uint64_t hostTopologyKey,
                                                                        const SubdBuildConfig &config,
                                                                        uint64_t frameNumber)
{
    SubdCacheKey key;
    key.topologyHash = ComputeSubdTopologyHashRaw(pVertices, vertexCount, pIndices, indexCount, hostTopologyKey);
    key.scheme = static_cast<uint8_t>(config.scheme);
    key.level = static_cast<uint8_t>(std::min(config.level, 2u));
    key.quantizedCreaseDeg = QuantizeCreaseDeg(config.creaseAngleDeg);
    key.hasAuthoredNormals = config.hasAuthoredNormals ? 1u : 0u;

    {
        std::shared_lock<std::shared_mutex> readLock(mutex);
        const auto it = entries.find(key);
        if (it != entries.end())
        {
            return it->second.table;
        }
    }

    auto built = std::make_shared<SubdStencilTable>(
        BuildSubdivisionStencilTable(pVertices, vertexCount, pIndices, indexCount, config));
    const size_t bytes = built->MemoryBytes();

    std::unique_lock<std::shared_mutex> writeLock(mutex);
    const auto it = entries.find(key);
    if (it != entries.end())
    {
        it->second.lastUsedFrame = frameNumber;
        return it->second.table;
    }
    built->tableId = built->isPassThrough ? 0u : nextTableId++;
    entries.emplace(key, CacheEntry{ built, frameNumber, bytes });
    totalBytes += bytes;
    return built;
}

namespace
{
uint32_t SelectLodWithHysteresis(uint32_t maxLvl, uint8_t prevLvl, float dist, float d2, float d1) noexcept
{
    const float hyst2 = (prevLvl >= 2u) ? (d2 * 1.06f) : (d2 * 0.94f);
    const float hyst1 = (prevLvl >= 1u) ? (d1 * 1.06f) : (d1 * 0.94f);
    if (maxLvl >= 2u && dist <= hyst2)
    {
        return 2u;
    }
    if (maxLvl >= 1u && dist <= hyst1)
    {
        return 1u;
    }
    return 0u;
}
} // namespace

uint32_t SubdivisionCache::ResolveLodLevel(const SubdLodRequest &req)
{
    const uint32_t maxLvl = std::min(req.requestedLevel, 2u);
    if (maxLvl == 0u || req.isFirstPerson || !req.hasCameraPos ||
        (req.lodLevel2Distance <= 0.0f && req.lodLevel1Distance <= 0.0f))
    {
        return maxLvl;
    }

    const float dist = ClosestAabbDistance(req.cameraPos, req.worldMin, req.worldMax);
    const float d2 = (req.lodLevel2Distance > 0.0f) ? req.lodLevel2Distance : std::numeric_limits<float>::max();
    const float d1 = (req.lodLevel1Distance > 0.0f) ? req.lodLevel1Distance : std::numeric_limits<float>::max();

    uint8_t prevLvl = static_cast<uint8_t>(maxLvl);
    {
        std::shared_lock<std::shared_mutex> readLock(mutex);
        const auto it = lodHistory.find(req.uniqueID);
        if (it != lodHistory.end())
        {
            prevLvl = it->second;
        }
    }

    const uint32_t chosen = SelectLodWithHysteresis(maxLvl, prevLvl, dist, d2, d1);
    if (chosen != prevLvl)
    {
        std::unique_lock<std::shared_mutex> writeLock(mutex);
        lodHistory[req.uniqueID] = static_cast<uint8_t>(chosen);
    }
    return chosen;
}

void SubdivisionCache::Prune(uint64_t currentFrameNumber, uint64_t maxIdleFrames, size_t maxBytes)
{
    std::unique_lock<std::shared_mutex> writeLock(mutex);
    if (totalBytes <= maxBytes)
    {
        return;
    }
    for (auto it = entries.begin(); it != entries.end();)
    {
        if (currentFrameNumber > it->second.lastUsedFrame + maxIdleFrames)
        {
            totalBytes -= std::min(totalBytes, it->second.bytes);
            it = entries.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

void SubdivisionCache::Clear()
{
    std::unique_lock<std::shared_mutex> writeLock(mutex);
    entries.clear();
    lodHistory.clear();
    totalBytes = 0u;
}

} // namespace qray
