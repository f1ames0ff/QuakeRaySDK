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

#include "VolumetricSmoke.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <unordered_set>

namespace
{
    using qray::VolumetricSmokePuff;

    struct PuffDedupKey
    {
        float x;
        float y;
        float z;
        float radius;
        float age01;
        float seed;

        bool operator==(const PuffDedupKey &other) const
        {
            return x == other.x && y == other.y && z == other.z &&
                   radius == other.radius && age01 == other.age01 && seed == other.seed;
        }
    };

    float NormalizeZero(float v)
    {
        return v == 0.0f ? 0.0f : v;
    }

    struct PuffDedupHash
    {
        size_t operator()(const PuffDedupKey &key) const noexcept
        {
            const uint32_t words[6] =
            {
                std::bit_cast<uint32_t>(NormalizeZero(key.x)),
                std::bit_cast<uint32_t>(NormalizeZero(key.y)),
                std::bit_cast<uint32_t>(NormalizeZero(key.z)),
                std::bit_cast<uint32_t>(NormalizeZero(key.radius)),
                std::bit_cast<uint32_t>(NormalizeZero(key.age01)),
                std::bit_cast<uint32_t>(NormalizeZero(key.seed)),
            };
            uint64_t hash = 14695981039346656037ull;
            for (const uint32_t w : words)
            {
                hash ^= w;
                hash *= 1099511628211ull;
            }
            return static_cast<size_t>(hash);
        }
    };

    uint32_t HashSeed(float seed)
    {
        uint32_t h = std::bit_cast<uint32_t>(NormalizeZero(seed));
        h ^= h >> 16;
        h *= 0x85ebca6bu;
        h ^= h >> 13;
        h *= 0xc2b2ae35u;
        h ^= h >> 16;
        return h;
    }

    float Smoothstep(float edge0, float edge1, float x)
    {
        const float denom = std::max(edge1 - edge0, 1e-6f);
        const float t = std::clamp((x - edge0) / denom, 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    }

    struct CompactionCandidate
    {
        uint32_t inputIdx;
        uint32_t prio;
        VolumetricSmokePuff puff;
    };

    struct AcceptedEntry
    {
        uint32_t inputIdx;
        VolumetricSmokePuff puff;
        float absorbedWeight;
    };

    bool IsValidCompactionPuff(const VolumetricSmokePuff &p)
    {
        const float age01 = p.ageSeedAlphaDens[0];
        const float radius = p.centerRadius[3];
        const float alpha = p.ageSeedAlphaDens[2];
        const float density = p.ageSeedAlphaDens[3];
        if (!std::isfinite(p.centerRadius[0]) || !std::isfinite(p.centerRadius[1]) ||
            !std::isfinite(p.centerRadius[2]) || !std::isfinite(radius) ||
            !std::isfinite(age01) || !std::isfinite(p.ageSeedAlphaDens[1]) ||
            !std::isfinite(alpha) || !std::isfinite(density))
        {
            return false;
        }
        if (age01 >= 0.98f || age01 < 0.0f || radius <= 1e-5f)
        {
            return false;
        }
        const float oneMinusAge = 1.0f - age01;
        return (alpha * density * oneMinusAge * oneMinusAge) > 1e-6f;
    }

    float FindClosestCompatibleAccepted(const VolumetricSmokePuff &p,
                                        const std::vector<AcceptedEntry> &accepted,
                                        int &outBestIdx)
    {
        outBestIdx = -1;
        float minU = 1e9f;
        for (size_t j = 0; j < accepted.size(); j++)
        {
            const VolumetricSmokePuff &a = accepted[j].puff;
            if (p.packedColor != a.packedColor ||
                std::fabs(p.ageSeedAlphaDens[0] - a.ageSeedAlphaDens[0]) >= 0.18f)
            {
                continue;
            }
            const float dx = p.centerRadius[0] - a.centerRadius[0];
            const float dy = p.centerRadius[1] - a.centerRadius[1];
            const float dz = p.centerRadius[2] - a.centerRadius[2];
            const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            const float inhibRad = 0.30f * std::min(p.centerRadius[3], a.centerRadius[3]);
            const float u = dist / std::max(inhibRad, 1e-4f);
            if (u < minU)
            {
                minU = u;
                outBestIdx = static_cast<int>(j);
            }
        }
        return minU;
    }

    float ComputeTailCapFade(size_t acceptedCount, uint32_t maxActivePuffs)
    {
        if (maxActivePuffs > 32u && acceptedCount + 32u > maxActivePuffs)
        {
            return static_cast<float>(maxActivePuffs - acceptedCount) / 32.0f;
        }
        return 1.0f;
    }

    void SelectCompactedEntries(const std::vector<CompactionCandidate> &candidates,
                                uint32_t maxActivePuffs,
                                std::vector<AcceptedEntry> &outAccepted)
    {
        outAccepted.clear();
        outAccepted.reserve(std::min<size_t>(candidates.size(), maxActivePuffs));
        for (const CompactionCandidate &cand : candidates)
        {
            int bestIdx = -1;
            const float minU = FindClosestCompatibleAccepted(cand.puff, outAccepted, bestIdx);
            const float keep = Smoothstep(0.82f, 1.0f, minU);
            if (bestIdx >= 0 && keep < 1.0f)
            {
                const VolumetricSmokePuff &target = outAccepted[bestIdx].puff;
                const float ratio = std::min(
                    (cand.puff.ageSeedAlphaDens[2] * cand.puff.ageSeedAlphaDens[3]) /
                        std::max(target.ageSeedAlphaDens[2] * target.ageSeedAlphaDens[3], 1e-5f),
                    2.0f);
                outAccepted[bestIdx].absorbedWeight += (1.0f - keep) * ratio;
            }

            if (keep <= 1e-3f)
            {
                continue;
            }
            if (outAccepted.size() >= maxActivePuffs)
            {
                break;
            }

            VolumetricSmokePuff kept = cand.puff;
            kept.ageSeedAlphaDens[2] *= keep * ComputeTailCapFade(outAccepted.size(), maxActivePuffs);
            outAccepted.push_back({ cand.inputIdx, kept, 0.0f });
        }
    }

    float ComputeMaxColumnScale(const QrTransform &m)
    {
        float maxScale = 0.0f;
        for (int col = 0; col < 3; col++)
        {
            const float cx = m.matrix[0][col];
            const float cy = m.matrix[1][col];
            const float cz = m.matrix[2][col];
            maxScale = std::max(maxScale, std::sqrt(cx * cx + cy * cy + cz * cz));
        }
        return maxScale;
    }

    void TransformPoint(const QrTransform &m, const float inPos[3], float outPos[3])
    {
        for (int r = 0; r < 3; r++)
        {
            outPos[r] = m.matrix[r][0] * inPos[0] +
                        m.matrix[r][1] * inPos[1] +
                        m.matrix[r][2] * inPos[2] +
                        m.matrix[r][3];
        }
    }

    bool IsFiniteVec(const float *vals, size_t count)
    {
        for (size_t i = 0; i < count; i++)
        {
            if (!std::isfinite(vals[i]))
            {
                return false;
            }
        }
        return true;
    }

    void FillNoiseAndLookParams(const QrRasterizedGeometryUploadInfo &info, VolumetricSmokePuff &outPuff)
    {
        const bool hasNoise =
            info.smokeNoise.data[0] != 0.0f || info.smokeNoise.data[1] != 0.0f ||
            info.smokeNoise.data[2] != 0.0f || info.smokeNoise.data[3] != 0.0f;
        const bool hasLook =
            info.smokeLook.data[0] != 0.0f || info.smokeLook.data[1] != 0.0f ||
            info.smokeLook.data[2] != 0.0f || info.smokeLook.data[3] != 0.0f;
        if (!hasNoise && !hasLook)
        {
            outPuff.noiseParams[0] = 0.45f;
            outPuff.noiseParams[1] = 0.90f;
            outPuff.noiseParams[2] = 1.80f;
            outPuff.noiseParams[3] = 0.80f;
            outPuff.lookParams[0] = 0.35f;
            outPuff.lookParams[1] = 0.30f;
            outPuff.lookParams[2] = 1.50f;
            outPuff.lookParams[3] = 1.15f;
            return;
        }

        outPuff.noiseParams[0] = std::max(info.smokeNoise.data[0], 0.0f);
        outPuff.noiseParams[1] = std::max(info.smokeNoise.data[1], 0.0f);
        outPuff.noiseParams[2] = std::max(info.smokeNoise.data[2], 0.0f);
        outPuff.noiseParams[3] = info.smokeNoise.data[3];

        outPuff.lookParams[0] = std::max(info.smokeLook.data[0], 0.0f);
        outPuff.lookParams[1] = std::max(info.smokeLook.data[1], 0.0f);
        outPuff.lookParams[2] = hasLook ? std::max(info.smokeLook.data[2], 0.05f) : 1.50f;
        outPuff.lookParams[3] = hasLook ? std::max(info.smokeLook.data[3], 0.0f) : 1.15f;
    }

    bool TryBuildPuff(
        const QrVertex &vertex,
        const QrRasterizedGeometryUploadInfo &info,
        float radiusScale,
        uint32_t textureIndex,
        VolumetricSmokePuff &outPuff)
    {
        if (!IsFiniteVec(vertex.position, 3) ||
            !IsFiniteVec(vertex.normal, 3) ||
            !IsFiniteVec(vertex.texCoordLayer1, 2))
        {
            return false;
        }

        const float age01 = std::clamp(vertex.normal[0], 0.0f, 1.0f);
        const float radius = vertex.normal[1] * radiusScale;
        const float seed = vertex.normal[2];
        const float alpha = vertex.texCoordLayer1[0];
        const float density = vertex.texCoordLayer1[1];

        if (!std::isfinite(radius) || radius <= 1e-5f || age01 >= 1.0f ||
            alpha <= 1e-5f || density <= 1e-5f)
        {
            return false;
        }

        float worldPos[3] = {};
        TransformPoint(info.transform, vertex.position, worldPos);
        if (!IsFiniteVec(worldPos, 3))
        {
            return false;
        }

        outPuff.centerRadius[0] = worldPos[0];
        outPuff.centerRadius[1] = worldPos[1];
        outPuff.centerRadius[2] = worldPos[2];
        outPuff.centerRadius[3] = radius;

        outPuff.ageSeedAlphaDens[0] = age01;
        outPuff.ageSeedAlphaDens[1] = seed;
        outPuff.ageSeedAlphaDens[2] = alpha;
        outPuff.ageSeedAlphaDens[3] = density;

        FillNoiseAndLookParams(info, outPuff);

        outPuff.packedColor = vertex.packedColor;
        outPuff.cluster = vertex.cluster;
        outPuff.textureIndex = textureIndex;
        outPuff.flags = 0u;
        return true;
    }

    uint32_t SelectIterationCount(const QrRasterizedGeometryUploadInfo &info)
    {
        if (info.pIndices != nullptr && info.indexCount > 0)
        {
            return info.indexCount;
        }
        return info.vertexCount;
    }

    const QrVertex *ResolveIterationVertex(const QrRasterizedGeometryUploadInfo &info, uint32_t iter)
    {
        if (info.pIndices != nullptr && info.indexCount > 0)
        {
            const uint32_t *indices = static_cast<const uint32_t *>(info.pIndices);
            const uint32_t idx = indices[iter];
            if (idx >= info.vertexCount)
            {
                return nullptr;
            }
            return &info.pVertices[idx];
        }
        return &info.pVertices[iter];
    }
}

namespace qray
{
    void ExtractVolumetricSmokePuffs(
        const QrRasterizedGeometryUploadInfo &info,
        uint32_t textureIndex,
        std::vector<VolumetricSmokePuff> &outPuffs)
    {
        if (info.pVertices == nullptr || info.vertexCount == 0 ||
            outPuffs.size() >= MAX_VOLUMETRIC_SMOKE_PUFFS)
        {
            return;
        }

        if (!IsFiniteVec(info.smokeNoise.data, 4) || !IsFiniteVec(info.smokeLook.data, 4))
        {
            return;
        }

        const float radiusScale = ComputeMaxColumnScale(info.transform);
        if (!std::isfinite(radiusScale) || radiusScale <= 1e-5f)
        {
            return;
        }

        const uint32_t iterCount = SelectIterationCount(info);
        thread_local std::unordered_set<PuffDedupKey, PuffDedupHash> batchSeenKeys;
        batchSeenKeys.clear();
        PuffDedupKey lastKey{};
        bool hasLastKey = false;

        for (uint32_t i = 0; i < iterCount && outPuffs.size() < MAX_VOLUMETRIC_SMOKE_PUFFS; i++)
        {
            const QrVertex *vertex = ResolveIterationVertex(info, i);
            if (vertex == nullptr)
            {
                continue;
            }

            VolumetricSmokePuff puff{};
            if (!TryBuildPuff(*vertex, info, radiusScale, textureIndex, puff))
            {
                continue;
            }

            const PuffDedupKey key{
                puff.centerRadius[0],
                puff.centerRadius[1],
                puff.centerRadius[2],
                puff.centerRadius[3],
                puff.ageSeedAlphaDens[0],
                puff.ageSeedAlphaDens[1],
            };

            if (hasLastKey && key == lastKey)
            {
                continue;
            }

            if (!batchSeenKeys.insert(key).second)
            {
                continue;
            }

            lastKey = key;
            hasLastKey = true;
            outPuffs.push_back(puff);
        }
    }

    void CompactVolumetricSmokePuffs(
        const VolumetricSmokePuff *pInPuffs,
        uint32_t inCount,
        std::vector<VolumetricSmokePuff> &outPuffs,
        uint32_t maxActivePuffs)
    {
        outPuffs.clear();
        if (pInPuffs == nullptr || inCount == 0u || maxActivePuffs == 0u)
        {
            return;
        }

        const uint32_t cappedIn = std::min(inCount, MAX_VOLUMETRIC_SMOKE_PUFFS);
        std::vector<CompactionCandidate> candidates;
        candidates.reserve(cappedIn);
        for (uint32_t i = 0u; i < cappedIn; i++)
        {
            if (IsValidCompactionPuff(pInPuffs[i]))
            {
                candidates.push_back({ i, HashSeed(pInPuffs[i].ageSeedAlphaDens[1]), pInPuffs[i] });
            }
        }

        std::sort(candidates.begin(), candidates.end(),
                  [](const CompactionCandidate &a, const CompactionCandidate &b)
                  {
                      const float ageA = a.puff.ageSeedAlphaDens[0];
                      const float ageB = b.puff.ageSeedAlphaDens[0];
                      if (ageA != ageB)
                      {
                          return ageA < ageB;
                      }
                      return a.prio != b.prio ? (a.prio > b.prio) : (a.inputIdx < b.inputIdx);
                  });

        std::vector<AcceptedEntry> accepted;
        SelectCompactedEntries(candidates, maxActivePuffs, accepted);

        for (AcceptedEntry &entry : accepted)
        {
            entry.puff.ageSeedAlphaDens[3] *= std::min(2.0f, std::sqrt(1.0f + 0.28f * entry.absorbedWeight));
        }

        std::sort(accepted.begin(), accepted.end(),
                  [](const AcceptedEntry &a, const AcceptedEntry &b)
                  {
                      return a.inputIdx < b.inputIdx;
                  });

        outPuffs.reserve(accepted.size());
        for (const AcceptedEntry &entry : accepted)
        {
            outPuffs.push_back(entry.puff);
        }
    }
}
