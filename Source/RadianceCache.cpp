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

#include "RadianceCache.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace qray
{

namespace
{

bool IsEntryExpired(uint32_t entryFrame, uint32_t frame, uint32_t effectiveMaxAge)
{
    if (entryFrame == 0u)
    {
        return true;
    }
    const uint32_t storedFrame = entryFrame - 1u;
    return frame < storedFrame || frame - storedFrame > effectiveMaxAge;
}

float ComputeLuminance(const float rgb[3])
{
    return 0.2125f * rgb[0] + 0.7154f * rgb[1] + 0.0721f * rgb[2];
}

bool TryClaimSlot(std::vector<uint32_t> &activeFrames, uint32_t slot, uint32_t frameTag)
{
    if (activeFrames[slot] == frameTag)
    {
        return false;
    }
    activeFrames[slot] = frameTag;
    return true;
}

bool ClaimFromFreeMask(std::vector<uint32_t> &activeFrames, uint32_t baseIndex, uint32_t frameTag,
                       uint32_t freeMask, uint32_t &outSlot)
{
    for (uint32_t step = 0u; step < RadianceCache::kProbeSteps; step++)
    {
        if ((freeMask & (1u << step)) == 0u)
        {
            continue;
        }
        const uint32_t slot = (baseIndex + step) & (RadianceCache::kEntryCount - 1u);
        if (TryClaimSlot(activeFrames, slot, frameTag))
        {
            outSlot = slot;
            return true;
        }
    }
    return false;
}

uint32_t FindOldestStep(const std::vector<RadianceCacheEntry> &entries, uint32_t baseIndex, uint32_t triedMask)
{
    uint32_t oldestStep = RadianceCache::kProbeSteps;
    uint32_t oldestFrame = std::numeric_limits<uint32_t>::max();
    for (uint32_t step = 0u; step < RadianceCache::kProbeSteps; step++)
    {
        if ((triedMask & (1u << step)) != 0u)
        {
            continue;
        }
        const uint32_t slot = (baseIndex + step) & (RadianceCache::kEntryCount - 1u);
        if (entries[slot].frame < oldestFrame)
        {
            oldestFrame = entries[slot].frame;
            oldestStep = step;
        }
    }
    return oldestStep;
}

bool ClaimOldestUnclaimed(const std::vector<RadianceCacheEntry> &entries, std::vector<uint32_t> &activeFrames,
                          uint32_t baseIndex, uint32_t frameTag, uint32_t freeMask, uint32_t &outSlot)
{
    uint32_t triedMask = freeMask;
    for (uint32_t attempt = 0u; attempt < RadianceCache::kProbeSteps; attempt++)
    {
        const uint32_t oldestStep = FindOldestStep(entries, baseIndex, triedMask);
        if (oldestStep >= RadianceCache::kProbeSteps)
        {
            return false;
        }
        triedMask |= (1u << oldestStep);
        const uint32_t slot = (baseIndex + oldestStep) & (RadianceCache::kEntryCount - 1u);
        if (TryClaimSlot(activeFrames, slot, frameTag))
        {
            outSlot = slot;
            return true;
        }
    }
    return false;
}

bool SelectAndClaimPutSlot(const std::vector<RadianceCacheEntry> &entries, std::vector<uint32_t> &activeFrames,
                           const RadianceCache::Lookup &lookup, uint32_t frame, uint32_t effectiveMaxAge,
                           uint32_t &outSlot)
{
    const uint32_t frameTag = frame + 1u;
    uint32_t freeMask = 0u;

    for (uint32_t step = 0u; step < RadianceCache::kProbeSteps; step++)
    {
        const uint32_t slot = (lookup.index + step) & (RadianceCache::kEntryCount - 1u);
        const RadianceCacheEntry &candidate = entries[slot];

        if (candidate.frame != 0u && candidate.key == lookup.key && candidate.pad[1] == lookup.key2)
        {
            if (!TryClaimSlot(activeFrames, slot, frameTag))
            {
                return false;
            }
            outSlot = slot;
            return true;
        }

        if (candidate.frame == 0u || IsEntryExpired(candidate.frame, frame, effectiveMaxAge))
        {
            freeMask |= (1u << step);
        }
    }

    if (ClaimFromFreeMask(activeFrames, lookup.index, frameTag, freeMask, outSlot))
    {
        return true;
    }

    return ClaimOldestUnclaimed(entries, activeFrames, lookup.index, frameTag, freeMask, outSlot);
}

void BlendCachedRadiance(const RadianceCacheEntry &previous, const float cleanRad[3],
                         float outValue[3], uint32_t &outSamples)
{
    uint32_t samples = std::min<uint32_t>(previous.pad[0] + 1u, RadianceCache::kMaxSamples);
    float clampedSample[3] = { cleanRad[0], cleanRad[1], cleanRad[2] };
    float blend = 1.0f / float(samples);

    if (previous.pad[0] >= 2u)
    {
        const float prevLum = ComputeLuminance(previous.radiance);
        const float sampleLum = ComputeLuminance(cleanRad);
        const float maxAllowed = std::max(prevLum, 0.5f) * 6.0f;
        if (sampleLum > maxAllowed)
        {
            const float scale = maxAllowed / sampleLum;
            clampedSample[0] *= scale;
            clampedSample[1] *= scale;
            clampedSample[2] *= scale;
        }
        if (prevLum > 0.05f && sampleLum < prevLum * 0.5f)
        {
            samples = std::max(previous.pad[0] / 2u, 2u);
            blend = std::max(1.0f / float(samples), 0.25f);
        }
        else if (sampleLum > std::max(prevLum * 2.5f, prevLum + 0.25f))
        {
            samples = std::max(previous.pad[0] / 2u, 2u);
            blend = 1.0f / float(samples);
        }
    }

    outSamples = samples;
    for (int i = 0; i < 3; i++)
    {
        outValue[i] = previous.radiance[i] + (clampedSample[i] - previous.radiance[i]) * blend;
    }
}

} // namespace

RadianceCache::RadianceCache()
    : entries(kEntryCount)
    , activeFrames(kEntryCount, 0u)
{
}

uint32_t RadianceCache::Hash(uint32_t value)
{
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    value ^= value >> 16;
    return value;
}

uint32_t RadianceCache::Hash2(uint32_t value)
{
    value ^= value >> 16;
    value *= 0x27d4eb2du;
    value ^= value >> 15;
    value *= 0x165667b1u;
    value ^= value >> 16;
    return value;
}

uint32_t RadianceCache::QuantizeNormal(const float normal[3])
{
    const float lenSq = normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2];
    const float len = std::sqrt(lenSq);
    const bool valid = std::isfinite(len) && len > 1e-6f;
    const float nx = valid ? (normal[0] / len) : 0.0f;
    const float ny = valid ? (normal[1] / len) : 0.0f;
    const float nz = valid ? (normal[2] / len) : 1.0f;

    const auto bin = [](float v)
    {
        return uint32_t(std::clamp(std::floor((v * 0.5f + 0.5f) * 7.0f), 0.0f, 6.0f));
    };

    return bin(nx) | (bin(ny) << 3u) | (bin(nz) << 6u);
}

RadianceCache::Lookup RadianceCache::MakeLookup(const float position[3], const float normal[3],
                                                const float cameraPosition[3],
                                                float baseCellSize, float lodDistance,
                                                uint32_t cluster)
{
    const float dx = position[0] - cameraPosition[0];
    const float dy = position[1] - cameraPosition[1];
    const float dz = position[2] - cameraPosition[2];
    const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);

    const float safeDistance = std::max(lodDistance, 0.25f);
    const uint32_t lod = uint32_t(std::exp2(std::floor(std::log2(1.0f + distance / safeDistance))));
    const float cell = std::max(baseCellSize, 0.01f) * float(lod);

    const int32_t x = int32_t(std::floor(position[0] / cell));
    const int32_t y = int32_t(std::floor(position[1] / cell));
    const int32_t z = int32_t(std::floor(position[2] / cell));
    const uint32_t normalCode = QuantizeNormal(normal);

    const uint32_t key = Hash(cluster + Hash(normalCode +
        Hash(lod + Hash(uint32_t(z) + Hash(uint32_t(y) + Hash(uint32_t(x)))))));
    const uint32_t key2 = Hash2((cluster ^ 0x9e3779b9u) + Hash2(uint32_t(x) +
        Hash2(uint32_t(y) + Hash2(uint32_t(z) + Hash2(lod + Hash2(normalCode))))));

    Lookup lookup;
    lookup.index = key & (kEntryCount - 1u);
    lookup.key = key;
    lookup.key2 = key2;
    lookup.lod = lod;
    return lookup;
}

RadianceCache::Lookup RadianceCache::MakeLookup(const float position[3], const float cameraPosition[3],
                                                float baseCellSize, float lodDistance)
{
    static constexpr float kDefaultNormal[3] = { 0.0f, 0.0f, 1.0f };
    return MakeLookup(position, kDefaultNormal, cameraPosition, baseCellSize, lodDistance);
}

void RadianceCache::Clear()
{
    std::fill(entries.begin(), entries.end(), RadianceCacheEntry{});
    std::fill(activeFrames.begin(), activeFrames.end(), 0u);
    stats = Stats{};
}

bool RadianceCache::Get(const Lookup &lookup, uint32_t frame, uint32_t maxAge, float outRadiance[3]) const
{
    stats.lookups++;

    const uint32_t effectiveMaxAge = std::min(maxAge, kMaxAgeFrames);

    for (uint32_t step = 0u; step < kProbeSteps; step++)
    {
        const uint32_t slot = (lookup.index + step) & (kEntryCount - 1u);
        const RadianceCacheEntry &entry = entries[slot];

        if (entry.frame == 0u || entry.key != lookup.key || entry.pad[1] != lookup.key2)
        {
            continue;
        }

        const uint32_t storedFrame = entry.frame - 1u;

        if (frame >= storedFrame && frame - storedFrame <= effectiveMaxAge)
        {
            stats.hits++;
            outRadiance[0] = entry.radiance[0];
            outRadiance[1] = entry.radiance[1];
            outRadiance[2] = entry.radiance[2];
            return true;
        }
    }

    stats.misses++;
    return false;
}

void RadianceCache::Put(const Lookup &lookup, uint32_t frame, const float radiance[3], uint32_t maxAge)
{
    if (!std::isfinite(radiance[0]) || !std::isfinite(radiance[1]) || !std::isfinite(radiance[2]))
    {
        return;
    }

    stats.puts++;

    const float cleanRad[3] = {
        std::clamp(radiance[0], 0.0f, 28.0f),
        std::clamp(radiance[1], 0.0f, 28.0f),
        std::clamp(radiance[2], 0.0f, 28.0f),
    };

    const uint32_t effectiveMaxAge = std::min(maxAge, kMaxAgeFrames);
    uint32_t chosenSlot = lookup.index;
    if (!SelectAndClaimPutSlot(entries, activeFrames, lookup, frame, effectiveMaxAge, chosenSlot))
    {
        return;
    }

    stats.activeCells++;

    RadianceCacheEntry &entry = entries[chosenSlot];
    uint32_t samples = 1u;
    float    value[3] = { cleanRad[0], cleanRad[1], cleanRad[2] };

    if (entry.key == lookup.key && entry.pad[1] == lookup.key2 &&
        entry.frame != 0u && entry.pad[0] > 0u &&
        !IsEntryExpired(entry.frame, frame, effectiveMaxAge))
    {
        BlendCachedRadiance(entry, cleanRad, value, samples);
    }

    entry.radiance[0] = value[0];
    entry.radiance[1] = value[1];
    entry.radiance[2] = value[2];
    entry.radiance[3] = 0.0f;
    entry.key = lookup.key;
    entry.frame = frame + 1u;
    entry.pad[0] = samples;
    entry.pad[1] = lookup.key2;
}

}
