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
// World radiance cache: a 1D spatial+normal hash over quantized hit positions and surface normals
// with distance-based LOD cells and 4-slot linear probing. The volume probe and second-bounce
// paths look up the outgoing shaded radiance of a hit and reuse it across frames; a miss shades
// and inserts. The constants, normal quantization, hash, probing and LOD math match
// Source/RadianceCache.h/.cpp, which the CPU tests cover.

#ifndef RADIANCE_CACHE_HLSLI_
#define RADIANCE_CACHE_HLSLI_

#define Q2_RADIANCE_CACHE_SIZE 262144u
#define Q2_RADIANCE_CACHE_MAX_AGE 600u
#define Q2_RADIANCE_CACHE_MAX_SAMPLES 16u
#define Q2_RADIANCE_CACHE_PROBE_STEPS 4u

struct RadianceCacheEntry
{
    float4 radiance;
    uint   key;
    uint   frame;
    uint2  pad;
};

#if defined(DESC_SET_LIGHT_SOURCES)
[[vk::binding(BINDING_LIGHT_SOURCES_Q2_RADIANCE_CACHE, DESC_SET_LIGHT_SOURCES)]]
globallycoherent RWStructuredBuffer<RadianceCacheEntry> radianceCache;

// One frame tag per hash slot. A slot is "active" in the frame when its first cache insert of the
// frame exchanges the tag; this is the counter the report uses to size the cache-shading dispatch.
// Slots are hash-indexed, so colliding cells share a tag exactly as they share an entry.
[[vk::binding(BINDING_LIGHT_SOURCES_Q2_RADIANCE_CACHE_ACTIVE, DESC_SET_LIGHT_SOURCES)]]
globallycoherent RWStructuredBuffer<uint> radianceCacheActiveTags;
#endif

uint q2RadianceHash(const uint value)
{
    uint x = value;
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

uint q2RadianceHash2(const uint value)
{
    uint x = value;
    x ^= x >> 16;
    x *= 0x27d4eb2du;
    x ^= x >> 15;
    x *= 0x165667b1u;
    x ^= x >> 16;
    return x;
}

uint q2RadianceQuantizeNormal(const float3 normal)
{
    const float lenSq = dot(normal, normal);
    const float3 n = (isfinite(lenSq) && lenSq > 1e-12) ? (normal * rsqrt(lenSq)) : float3(0.0, 0.0, 1.0);
    const uint3 bins = uint3(clamp(floor((n * 0.5 + 0.5) * 7.0), (float3)0.0, (float3)6.0));
    return bins.x | (bins.y << 3u) | (bins.z << 6u);
}

void q2RadianceCacheLookup(
    const float3 position, const float3 normal, const uint cluster,
    out uint index, out uint key, out uint key2)
{
    const float3 delta = position - globalUniform.cameraPosition.xyz;
    const float distance = length(delta);
    const float lodDistance = max(globalUniform.radianceCacheParams.z, 0.25);
    const uint lod = uint(exp2(floor(log2(1.0 + distance / lodDistance))));
    const float cell = max(globalUniform.radianceCacheParams.y, 0.01) * float(lod);
    const int3 cellPosition = int3(floor(position / cell));
    const uint normalCode = q2RadianceQuantizeNormal(normal);

    key = q2RadianceHash(cluster + q2RadianceHash(normalCode + q2RadianceHash(lod + q2RadianceHash(uint(cellPosition.z) +
        q2RadianceHash(uint(cellPosition.y) + q2RadianceHash(uint(cellPosition.x)))))));
    key2 = q2RadianceHash2((cluster ^ 0x9e3779b9u) + q2RadianceHash2(uint(cellPosition.x) +
        q2RadianceHash2(uint(cellPosition.y) + q2RadianceHash2(uint(cellPosition.z) +
            q2RadianceHash2(lod + q2RadianceHash2(normalCode))))));
    index = key & (Q2_RADIANCE_CACHE_SIZE - 1u);
}

bool q2RadianceCacheGet(const float3 position, const float3 normal, const uint cluster, out float3 radiance)
{
    radiance = (float3)0.0;

    if (!(globalUniform.radianceCacheParams.x > 0.0))
    {
        return false;
    }

    uint index;
    uint key;
    uint key2;
    q2RadianceCacheLookup(position, normal, cluster, index, key, key2);

    const uint maxAge = min(uint(globalUniform.radianceCacheParams.w), Q2_RADIANCE_CACHE_MAX_AGE);

    for (uint step = 0u; step < Q2_RADIANCE_CACHE_PROBE_STEPS; step++)
    {
        const uint slot = (index + step) & (Q2_RADIANCE_CACHE_SIZE - 1u);
        const uint frameBefore = radianceCache[slot].frame;
        if (frameBefore == 0u)
        {
            continue;
        }

        const uint storedFrame = frameBefore - 1u;
        if (globalUniform.frameId < storedFrame ||
            globalUniform.frameId - storedFrame > maxAge)
        {
            continue;
        }

        const uint entryKey = radianceCache[slot].key;
        const uint entryKey2 = radianceCache[slot].pad.y;
        if (entryKey != key || entryKey2 != key2)
        {
            continue;
        }

        const float3 entryRad = radianceCache[slot].radiance.xyz;
        const uint frameAfter = radianceCache[slot].frame;
        if (frameAfter != frameBefore || !all(isfinite(entryRad)))
        {
            continue;
        }

        rayStatsAdd(RAY_STATS_CATEGORY_CACHE_HIT, 1);
        radiance = entryRad;
        return true;
    }

    rayStatsAdd(RAY_STATS_CATEGORY_CACHE_MISS, 1);
    return false;
}

void q2RadianceCachePut(const float3 position, const float3 normal, const uint cluster, const float3 radiance)
{
    if (!(globalUniform.radianceCacheParams.x > 0.0) || !all(isfinite(radiance)))
    {
        return;
    }

    const float3 cleanRad = clamp(radiance, (float3)0.0, (float3)28.0);

    uint index;
    uint key;
    uint key2;
    q2RadianceCacheLookup(position, normal, cluster, index, key, key2);

    const uint maxAge = min(uint(globalUniform.radianceCacheParams.w), Q2_RADIANCE_CACHE_MAX_AGE);
    const uint frameTag = globalUniform.frameId + 1u;
    uint chosenSlot = index;
    bool claimed = false;
    uint freeMask = 0u;
    uint slotFrames[Q2_RADIANCE_CACHE_PROBE_STEPS];

    // Pass 1: update existing key in place (returning early on same-frame tag contention to avoid
    // duplicating the key) while recording free/expired slots and ages for collision probing.
    for (uint step = 0u; step < Q2_RADIANCE_CACHE_PROBE_STEPS; step++)
    {
        const uint slot = (index + step) & (Q2_RADIANCE_CACHE_SIZE - 1u);
        const RadianceCacheEntry candidate = radianceCache[slot];
        slotFrames[step] = candidate.frame;

        if (candidate.frame != 0u && candidate.key == key && candidate.pad.y == key2)
        {
            uint previousTag;
            InterlockedExchange(radianceCacheActiveTags[slot], frameTag, previousTag);
            if (previousTag == frameTag)
            {
                return;
            }
            chosenSlot = slot;
            claimed = true;
            break;
        }

        const bool empty = (candidate.frame == 0u);
        const uint storedFrame = candidate.frame - 1u;
        const bool expired = !empty && (globalUniform.frameId < storedFrame ||
                                        globalUniform.frameId - storedFrame > maxAge);
        if (empty || expired)
        {
            freeMask |= (1u << step);
        }
    }

    // Pass 2: retry linear-probing steps 0..3 on empty/expired slots when another key claimed the
    // first free slot this frame.
    if (!claimed)
    {
        for (uint step = 0u; step < Q2_RADIANCE_CACHE_PROBE_STEPS; step++)
        {
            if ((freeMask & (1u << step)) == 0u)
            {
                continue;
            }
            const uint slot = (index + step) & (Q2_RADIANCE_CACHE_SIZE - 1u);
            uint previousTag;
            InterlockedExchange(radianceCacheActiveTags[slot], frameTag, previousTag);
            if (previousTag != frameTag)
            {
                chosenSlot = slot;
                claimed = true;
                break;
            }
        }
    }

    // Pass 3: if all free/expired slots were claimed (or none existed), evict the oldest unclaimed
    // slot across probe steps 0..3.
    if (!claimed)
    {
        uint triedMask = freeMask;
        for (uint attempt = 0u; attempt < Q2_RADIANCE_CACHE_PROBE_STEPS; attempt++)
        {
            uint oldestStep = Q2_RADIANCE_CACHE_PROBE_STEPS;
            uint oldestFrame = 0xFFFFFFFFu;
            for (uint step = 0u; step < Q2_RADIANCE_CACHE_PROBE_STEPS; step++)
            {
                if ((triedMask & (1u << step)) != 0u)
                {
                    continue;
                }
                if (slotFrames[step] < oldestFrame)
                {
                    oldestFrame = slotFrames[step];
                    oldestStep = step;
                }
            }
            if (oldestStep >= Q2_RADIANCE_CACHE_PROBE_STEPS)
            {
                break;
            }
            triedMask |= (1u << oldestStep);
            const uint slot = (index + oldestStep) & (Q2_RADIANCE_CACHE_SIZE - 1u);
            uint previousTag;
            InterlockedExchange(radianceCacheActiveTags[slot], frameTag, previousTag);
            if (previousTag != frameTag)
            {
                chosenSlot = slot;
                claimed = true;
                break;
            }
        }
    }

    if (!claimed)
    {
        return;
    }

    rayStatsAdd(RAY_STATS_CATEGORY_CACHE_ACTIVE, 1);

    // Multi-frame reuse: a revisited cell accumulates its radiance with an exponential moving
    // average capped at 16 samples, instead of overwriting the previous value. pad.x is the count.
    const RadianceCacheEntry previous = radianceCache[chosenSlot];
    uint  samples = 1u;
    float3 value = cleanRad;
    bool sameLiveKey = false;

    if (previous.key == key && previous.pad.y == key2 && previous.frame != 0u && previous.pad.x > 0u)
    {
        const uint storedFrame = previous.frame - 1u;

        if (globalUniform.frameId >= storedFrame &&
            globalUniform.frameId - storedFrame <= maxAge)
        {
            sameLiveKey = true;
            samples = min(previous.pad.x + 1u, Q2_RADIANCE_CACHE_MAX_SAMPLES);
            float3 clampedSample = cleanRad;
            float blend = 1.0 / float(samples);
            if (previous.pad.x >= 2u)
            {
                const float prevLum = getLuminance(previous.radiance.xyz);
                const float sampleLum = getLuminance(cleanRad);
                const float maxAllowed = max(prevLum, 0.5) * 6.0;
                if (sampleLum > maxAllowed)
                {
                    clampedSample *= maxAllowed / sampleLum;
                }
                if (prevLum > 0.05 && sampleLum < prevLum * 0.5)
                {
                    samples = max(previous.pad.x / 2u, 2u);
                    blend = max(1.0 / float(samples), 0.25);
                }
                else if (sampleLum > max(prevLum * 2.5, prevLum + 0.25))
                {
                    samples = max(previous.pad.x / 2u, 2u);
                    blend = 1.0 / float(samples);
                }
            }
            value = lerp(previous.radiance.xyz, clampedSample, blend);
        }
    }

    // Minimize torn-read risk against concurrent readers: when replacing a key, clear frame to 0
    // before mutating key/key2/radiance and publish the new frameTag last after a device barrier.
    if (!sameLiveKey)
    {
        radianceCache[chosenSlot].frame = 0u;
        DeviceMemoryBarrier();
        radianceCache[chosenSlot].radiance = float4(value, 0.0);
        radianceCache[chosenSlot].key = key;
        radianceCache[chosenSlot].pad = uint2(samples, key2);
        DeviceMemoryBarrier();
        radianceCache[chosenSlot].frame = frameTag;
    }
    else
    {
        radianceCache[chosenSlot].radiance = float4(value, 0.0);
        radianceCache[chosenSlot].pad.x = samples;
        DeviceMemoryBarrier();
        radianceCache[chosenSlot].frame = frameTag;
    }
}

#endif
