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
#define Q2_WRC_MAX_ACTIVE_CELLS 65536u
#define Q2_WRC_MAX_WARMUP_CELLS 8192u

struct RadianceCacheEntry
{
    uint packedRadiance;
    uint key;
    uint key2AndSamples;
    uint frame;
};

struct ShWrcActiveCell
{
    uint cacheSlot;
    uint hitIndex;
};

struct ShWrcWarmupCell
{
    uint cacheSlot;
    uint word0;
    uint word1;
    uint packedBary;
    float3 rayOrigin;
    uint packedDir;
};

uint q2PackWrcWarmupBary(const float2 bary)
{
    const float2 clean = clamp(bary, (float2)0.0, (float2)1.0);
    return f32tof16(clean.x) | (f32tof16(clean.y) << 16u);
}

float2 q2UnpackWrcWarmupBary(const uint packed)
{
    return float2(f16tof32(packed & 0xFFFFu), f16tof32(packed >> 16u));
}

#if defined(DESC_SET_LIGHT_SOURCES)
[[vk::binding(BINDING_LIGHT_SOURCES_Q2_RADIANCE_CACHE, DESC_SET_LIGHT_SOURCES)]]
#if defined(QR_RADIANCE_CACHE_WRITEABLE)
globallycoherent RWStructuredBuffer<RadianceCacheEntry> radianceCache;
#else
StructuredBuffer<RadianceCacheEntry> radianceCache;
#endif

// One frame tag per hash slot. A slot is "active" in the frame when its first cache insert of the
// frame exchanges the tag; this compacts unique dirty cells for DispatchIndirect shading.
[[vk::binding(BINDING_LIGHT_SOURCES_Q2_RADIANCE_CACHE_ACTIVE, DESC_SET_LIGHT_SOURCES)]]
#if defined(QR_RADIANCE_CACHE_ACTIVE_WRITEABLE)
globallycoherent RWStructuredBuffer<uint> radianceCacheActiveTags;
#else
StructuredBuffer<uint> radianceCacheActiveTags;
#endif

[[vk::binding(BINDING_LIGHT_SOURCES_Q2_WRC_ACTIVE_CELLS, DESC_SET_LIGHT_SOURCES)]]
#if defined(QR_WRC_ACTIVE_CELLS_WRITEABLE)
RWStructuredBuffer<ShWrcActiveCell> q2WrcActiveCells;
#else
StructuredBuffer<ShWrcActiveCell> q2WrcActiveCells;
#endif

[[vk::binding(BINDING_LIGHT_SOURCES_Q2_WRC_INDIRECT_ARGS, DESC_SET_LIGHT_SOURCES)]]
#if defined(QR_WRC_INDIRECT_ARGS_WRITEABLE)
RWStructuredBuffer<uint> q2WrcIndirectArgs;
#else
StructuredBuffer<uint> q2WrcIndirectArgs;
#endif
#endif

void q2WrcRayStatsHit()
{
#ifdef DESC_SET_RAY_STATS
    if ((globalUniform.debugShowFlags & DEBUG_SHOW_FLAG_RAY_STATS) != 0)
    {
        const uint laneCount = WaveActiveCountBits(true);
        if (WaveIsFirstLane())
        {
            rayStatsAdd(RAY_STATS_CATEGORY_CACHE_HIT, laneCount);
        }
    }
#endif
}

void q2WrcRayStatsMiss()
{
#ifdef DESC_SET_RAY_STATS
    if ((globalUniform.debugShowFlags & DEBUG_SHOW_FLAG_RAY_STATS) != 0)
    {
        const uint laneCount = WaveActiveCountBits(true);
        if (WaveIsFirstLane())
        {
            rayStatsAdd(RAY_STATS_CATEGORY_CACHE_MISS, laneCount);
        }
    }
#endif
}

void q2WrcRayStatsActive()
{
#ifdef DESC_SET_RAY_STATS
    if ((globalUniform.debugShowFlags & DEBUG_SHOW_FLAG_RAY_STATS) != 0)
    {
        const uint laneCount = WaveActiveCountBits(true);
        if (WaveIsFirstLane())
        {
            rayStatsAdd(RAY_STATS_CATEGORY_CACHE_ACTIVE, laneCount);
        }
    }
#endif
}

uint q2RadiancePackKey2AndSamples(const uint key2, const uint samples)
{
    return ((min(samples, 255u) & 0xFFu) << 24u) | (key2 & 0x00FFFFFFu);
}

uint q2RadianceUnpackKey2(const uint key2AndSamples)
{
    return key2AndSamples & 0x00FFFFFFu;
}

uint q2RadianceUnpackSamples(const uint key2AndSamples)
{
    return (key2AndSamples >> 24u) & 0xFFu;
}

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

bool q2RadianceCacheGetMinFrame(
    const float3 position, const float3 normal, const uint cluster,
    const uint minValidFrame, out float3 radiance)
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
    const uint expectedKey2 = q2RadianceUnpackKey2(key2);

    for (uint step = 0u; step < Q2_RADIANCE_CACHE_PROBE_STEPS; step++)
    {
        const uint slot = (index + step) & (Q2_RADIANCE_CACHE_SIZE - 1u);
        const uint frameBefore = radianceCache[slot].frame;
        if (frameBefore == 0u)
        {
            continue;
        }

        const uint storedFrame = frameBefore - 1u;
        if (storedFrame < minValidFrame ||
            globalUniform.frameId < storedFrame ||
            globalUniform.frameId - storedFrame > maxAge)
        {
            continue;
        }

#if defined(QR_RADIANCE_CACHE_WRITEABLE)
        // Seqlock read side, pairing with the two DeviceMemoryBarrier()s of the writer
        // (frame = 0 -> payload -> frame = tag): the barrier after the first tag load keeps the
        // payload loads from being hoisted above it, the one before the second tag load keeps them
        // from sinking below it. Only slots that passed the cheap tag test pay for them.
        DeviceMemoryBarrier();
#endif
        const uint entryKey = radianceCache[slot].key;
        const uint entryKey2Samples = radianceCache[slot].key2AndSamples;
        if (entryKey != key || q2RadianceUnpackKey2(entryKey2Samples) != expectedKey2)
        {
            continue;
        }

        const float3 entryRad = decodeE5B9G9R9(radianceCache[slot].packedRadiance);
#if defined(QR_RADIANCE_CACHE_WRITEABLE)
        DeviceMemoryBarrier();
        const uint frameAfter = radianceCache[slot].frame;
        if (frameAfter != frameBefore || !all(isfinite(entryRad)))
#else
        if (!all(isfinite(entryRad)))
#endif
        {
            continue;
        }

        q2WrcRayStatsHit();
        radiance = entryRad;
        return true;
    }

    q2WrcRayStatsMiss();
    return false;
}

bool q2RadianceCacheGet(const float3 position, const float3 normal, const uint cluster, out float3 radiance)
{
    return q2RadianceCacheGetMinFrame(position, normal, cluster, 0u, radiance);
}

#define Q2_WRC_LOOKUP_DUP_CLAIMED 0u
#define Q2_WRC_LOOKUP_HIT 1u
#define Q2_WRC_LOOKUP_CLAIMED_NEW 2u

#if defined(QR_RADIANCE_CACHE_ACTIVE_WRITEABLE)
uint q2RadianceCacheGetOrClaimSlotMinSamples(
    const float3 position, const float3 normal, const uint cluster,
    const bool allowRead, const uint minValidFrame, const uint minSamplesToRead,
    out uint outSlot, out uint outKey, out uint outKey2, out float3 outRadiance,
    out bool outHasRadiance)
{
    outSlot = 0xFFFFFFFFu;
    outKey = 0u;
    outKey2 = 0u;
    outRadiance = (float3)0.0;
    outHasRadiance = false;

    if (!(globalUniform.radianceCacheParams.x > 0.0))
    {
        return Q2_WRC_LOOKUP_DUP_CLAIMED;
    }

    uint index;
    q2RadianceCacheLookup(position, normal, cluster, index, outKey, outKey2);

    const uint maxAge = min(uint(globalUniform.radianceCacheParams.w), Q2_RADIANCE_CACHE_MAX_AGE);
    const uint expectedKey2 = q2RadianceUnpackKey2(outKey2);
    const uint frameTag = globalUniform.frameId + 1u;
    uint freeMask = 0u;
    uint staleSameKeySlot = 0xFFFFFFFFu;
    uint slotFrames[Q2_RADIANCE_CACHE_PROBE_STEPS];

    for (uint step = 0u; step < Q2_RADIANCE_CACHE_PROBE_STEPS; step++)
    {
        const uint slot = (index + step) & (Q2_RADIANCE_CACHE_SIZE - 1u);
        const RadianceCacheEntry candidate = radianceCache[slot];
        slotFrames[step] = candidate.frame;

        const bool empty = (candidate.frame == 0u);
        const uint storedFrame = candidate.frame - 1u;
        const bool sameKey = !empty && candidate.key == outKey &&
                             q2RadianceUnpackKey2(candidate.key2AndSamples) == expectedKey2;
        const bool live = !empty && (globalUniform.frameId >= storedFrame) &&
                          (globalUniform.frameId - storedFrame <= maxAge);

        if (live && sameKey)
        {
            const uint entrySamples = q2RadianceUnpackSamples(candidate.key2AndSamples);
            const float3 rad = decodeE5B9G9R9(candidate.packedRadiance);
            const bool radValid = all(isfinite(rad)) && (storedFrame >= minValidFrame);
            if (radValid)
            {
                outRadiance = rad;
                outHasRadiance = true;
            }
            if (radValid && (storedFrame == globalUniform.frameId || (allowRead && entrySamples >= minSamplesToRead)))
            {
                outSlot = slot;
                q2WrcRayStatsHit();
                return Q2_WRC_LOOKUP_HIT;
            }
            uint previousTag = 0u;
            InterlockedExchange(radianceCacheActiveTags[slot], frameTag, previousTag);
            outSlot = slot;
            if (radValid && allowRead)
            {
                q2WrcRayStatsHit();
            }
            else
            {
                q2WrcRayStatsMiss();
            }
            return (previousTag != frameTag) ? Q2_WRC_LOOKUP_CLAIMED_NEW : Q2_WRC_LOOKUP_DUP_CLAIMED;
        }

        if (sameKey && !empty && maxAge > 0u &&
            globalUniform.frameId >= storedFrame &&
            (globalUniform.frameId - storedFrame) <= maxAge * 4u &&
            storedFrame >= minValidFrame)
        {
            const float3 staleRad = decodeE5B9G9R9(candidate.packedRadiance);
            if (all(isfinite(staleRad)))
            {
                staleSameKeySlot = slot;
                if (allowRead)
                {
                    outRadiance = staleRad;
                    outHasRadiance = true;
                }
            }
        }

        if (empty || !live)
        {
            freeMask |= (1u << step);
        }
    }

    if (outHasRadiance)
    {
        q2WrcRayStatsHit();
    }
    else
    {
        q2WrcRayStatsMiss();
    }

    if (staleSameKeySlot < Q2_RADIANCE_CACHE_SIZE)
    {
        uint previousTag = 0u;
        InterlockedExchange(radianceCacheActiveTags[staleSameKeySlot], frameTag, previousTag);
        outSlot = staleSameKeySlot;
        return (previousTag != frameTag) ? Q2_WRC_LOOKUP_CLAIMED_NEW : Q2_WRC_LOOKUP_DUP_CLAIMED;
    }

    for (uint step = 0u; step < Q2_RADIANCE_CACHE_PROBE_STEPS; step++)
    {
        if ((freeMask & (1u << step)) == 0u)
        {
            continue;
        }
        const uint slot = (index + step) & (Q2_RADIANCE_CACHE_SIZE - 1u);
        uint previousTag = 0u;
        InterlockedExchange(radianceCacheActiveTags[slot], frameTag, previousTag);
        if (previousTag != frameTag)
        {
            outSlot = slot;
            return Q2_WRC_LOOKUP_CLAIMED_NEW;
        }
    }

    uint triedMask = freeMask;
    for (uint attempt = 0u; attempt < Q2_RADIANCE_CACHE_PROBE_STEPS; attempt++)
    {
        uint oldestFrame = 0xFFFFFFFFu;
        uint oldestStep = Q2_RADIANCE_CACHE_PROBE_STEPS;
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
        uint previousTag = 0u;
        InterlockedExchange(radianceCacheActiveTags[slot], frameTag, previousTag);
        if (previousTag != frameTag)
        {
            outSlot = slot;
            return Q2_WRC_LOOKUP_CLAIMED_NEW;
        }
    }

    return Q2_WRC_LOOKUP_DUP_CLAIMED;
}

uint q2RadianceCacheGetOrClaimSlot(
    const float3 position, const float3 normal, const uint cluster,
    const bool allowRead, const uint minValidFrame,
    out uint outSlot, out uint outKey, out uint outKey2, out float3 outRadiance)
{
    bool unusedHasRadiance = false;
    return q2RadianceCacheGetOrClaimSlotMinSamples(
        position, normal, cluster, allowRead, minValidFrame, 1u,
        outSlot, outKey, outKey2, outRadiance, unusedHasRadiance);
}

bool q2RadianceCacheTryClaimSlot(const uint slot)
{
    if (!(globalUniform.radianceCacheParams.x > 0.0) || slot >= Q2_RADIANCE_CACHE_SIZE)
    {
        return false;
    }

    const uint frameTag = globalUniform.frameId + 1u;
    uint previousTag = 0u;
    InterlockedExchange(radianceCacheActiveTags[slot], frameTag, previousTag);
    return previousTag != frameTag;
}
#endif

#if defined(QR_RADIANCE_CACHE_WRITEABLE)
void q2RadianceCacheCommitClaimedEx(const uint chosenSlot, const uint key, const uint key2,
                                    const float3 radiance, const bool allowFastReset)
{
    if (!(globalUniform.radianceCacheParams.x > 0.0) || !all(isfinite(radiance)) ||
        chosenSlot >= Q2_RADIANCE_CACHE_SIZE)
    {
        return;
    }

    q2WrcRayStatsActive();

    const float3 cleanRad = clamp(radiance, (float3)0.0, (float3)28.0);
    const uint maxAge = min(uint(globalUniform.radianceCacheParams.w), Q2_RADIANCE_CACHE_MAX_AGE);
    const uint frameTag = globalUniform.frameId + 1u;
    const uint expectedKey2 = q2RadianceUnpackKey2(key2);

    const RadianceCacheEntry previous = radianceCache[chosenSlot];
    const uint prevSamples = q2RadianceUnpackSamples(previous.key2AndSamples);
    uint samples = 1u;
    float3 value = cleanRad;
    bool sameLiveKey = false;

    if (previous.key == key && q2RadianceUnpackKey2(previous.key2AndSamples) == expectedKey2 &&
        previous.frame != 0u && prevSamples > 0u)
    {
        const uint storedFrame = previous.frame - 1u;
        const bool frameOrdered = (globalUniform.frameId >= storedFrame);
        const uint age = frameOrdered ? (globalUniform.frameId - storedFrame) : (maxAge * 4u + 1u);
        const bool inMaxAge = frameOrdered && (age <= maxAge);
        const bool softRefresh = (!allowFastReset) && (maxAge > 0u) && frameOrdered && (age <= maxAge * 4u);
        if (inMaxAge || softRefresh)
        {
            const float3 prevRad = decodeE5B9G9R9(previous.packedRadiance);
            if (all(isfinite(prevRad)))
            {
                const float prevLum = getLuminance(prevRad);
                const float sampleLum = getLuminance(cleanRad);
                const bool staleLightingJump = (!inMaxAge) &&
                    (sampleLum > max(prevLum, 0.15) * 2.5 || (prevLum > 0.03 && sampleLum < prevLum * 0.25));
                if (!staleLightingJump)
                {
                    sameLiveKey = true;
                    const uint baseSamples = inMaxAge ? prevSamples : min(max(prevSamples, 2u), 4u);
                    samples = min(baseSamples + 1u, Q2_RADIANCE_CACHE_MAX_SAMPLES);
                    float3 clampedSample = cleanRad;
                    float blend = 1.0 / float(samples);
                    if (prevSamples >= 2u && !allowFastReset)
                    {
                        const float maxAllowed = max(prevLum, 0.5) * 6.0;
                        if (sampleLum > maxAllowed)
                        {
                            clampedSample *= maxAllowed / sampleLum;
                        }
                    }
                    if (allowFastReset)
                    {
                        if (prevLum > 0.004 && sampleLum < prevLum * 0.25)
                        {
                            samples = 1u;
                            blend = 1.0;
                        }
                        else if (prevSamples >= 2u && prevLum > 0.015 && sampleLum < prevLum * 0.5)
                        {
                            samples = max(prevSamples / 2u, 2u);
                            blend = max(1.0 / float(samples), 0.25);
                        }
                        else if (sampleLum > max(prevLum * 3.0, prevLum + 0.25))
                        {
                            if (prevSamples >= 2u)
                            {
                                const float fastMaxAllowed = max(prevLum, 1.5) * 8.0;
                                if (sampleLum > fastMaxAllowed)
                                {
                                    clampedSample *= fastMaxAllowed / sampleLum;
                                }
                            }
                            samples = 2u;
                            blend = 0.75;
                        }
                        else if (sampleLum > max(prevLum * 2.5, prevLum + 0.25))
                        {
                            samples = max(prevSamples / 2u, 2u);
                            blend = 1.0 / float(samples);
                        }
                    }
                    value = lerp(prevRad, clampedSample, blend);
                }
            }
        }
    }

    const uint packedRad = encodeE5B9G9R9(value);
    const uint packedMeta = q2RadiancePackKey2AndSamples(key2, samples);

    if (!sameLiveKey)
    {
        radianceCache[chosenSlot].frame = 0u;
        DeviceMemoryBarrier();
        radianceCache[chosenSlot].packedRadiance = packedRad;
        radianceCache[chosenSlot].key = key;
        radianceCache[chosenSlot].key2AndSamples = packedMeta;
        DeviceMemoryBarrier();
        radianceCache[chosenSlot].frame = frameTag;
    }
    else
    {
        radianceCache[chosenSlot].packedRadiance = packedRad;
        radianceCache[chosenSlot].key2AndSamples = packedMeta;
        DeviceMemoryBarrier();
        radianceCache[chosenSlot].frame = frameTag;
    }
}

void q2RadianceCacheCommitClaimed(const uint chosenSlot, const uint key, const uint key2, const float3 radiance)
{
    q2RadianceCacheCommitClaimedEx(chosenSlot, key, key2, radiance, false);
}

#if defined(QR_RADIANCE_CACHE_ACTIVE_WRITEABLE)
void q2RadianceCachePut(const float3 position, const float3 normal, const uint cluster, const float3 radiance)
{
    if (!(globalUniform.radianceCacheParams.x > 0.0) || !all(isfinite(radiance)))
    {
        return;
    }

    uint index;
    uint key;
    uint key2;
    q2RadianceCacheLookup(position, normal, cluster, index, key, key2);

    const uint maxAge = min(uint(globalUniform.radianceCacheParams.w), Q2_RADIANCE_CACHE_MAX_AGE);
    const uint expectedKey2 = q2RadianceUnpackKey2(key2);
    const uint frameTag = globalUniform.frameId + 1u;
    uint chosenSlot = index;
    bool claimed = false;
    uint freeMask = 0u;
    uint slotFrames[Q2_RADIANCE_CACHE_PROBE_STEPS];

    for (uint step = 0u; step < Q2_RADIANCE_CACHE_PROBE_STEPS; step++)
    {
        const uint slot = (index + step) & (Q2_RADIANCE_CACHE_SIZE - 1u);
        const RadianceCacheEntry candidate = radianceCache[slot];
        slotFrames[step] = candidate.frame;

        if (candidate.frame != 0u && candidate.key == key &&
            q2RadianceUnpackKey2(candidate.key2AndSamples) == expectedKey2)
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

    q2RadianceCacheCommitClaimedEx(chosenSlot, key, key2, radiance, q2LightVolumeIsPointDirty(position, 0.25));
}
#endif
#endif

#endif
