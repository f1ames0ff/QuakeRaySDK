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
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

namespace
{

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition, ...)                          \
    do                                                 \
    {                                                  \
        g_checks++;                                    \
        if (!(condition))                              \
        {                                              \
            g_failures++;                              \
            std::printf("FAIL: ");                     \
            std::printf(__VA_ARGS__);                  \
            std::printf("\n");                         \
        }                                              \
    } while (0)

std::vector<qray::RadianceCache::Lookup> FindCollidingBucketKeys(uint32_t needed, uint32_t &outBucket)
{
    const float camera[3] = { 0.0f, 0.0f, 0.0f };
    const float normal[3] = { 0.0f, 0.0f, 1.0f };
    std::vector<uint8_t> bucketCounts(qray::RadianceCache::kEntryCount, 0u);
    uint32_t limit = 0u;
    bool foundBucket = false;

    for (uint32_t i = 0u; i < 1000000u; i++)
    {
        const float pos[3] = { float(i) * 0.25f + 0.1f, 0.1f, 0.1f };
        const qray::RadianceCache::Lookup cand =
            qray::RadianceCache::MakeLookup(pos, normal, camera, 0.25f, 1e9f);
        if (bucketCounts[cand.index] < 255u)
        {
            bucketCounts[cand.index]++;
        }
        if (bucketCounts[cand.index] >= needed)
        {
            outBucket = cand.index;
            limit = i + 1u;
            foundBucket = true;
            break;
        }
    }

    std::vector<qray::RadianceCache::Lookup> keys;
    if (!foundBucket)
    {
        return keys;
    }

    for (uint32_t i = 0u; i < limit && keys.size() < needed; i++)
    {
        const float pos[3] = { float(i) * 0.25f + 0.1f, 0.1f, 0.1f };
        const qray::RadianceCache::Lookup cand =
            qray::RadianceCache::MakeLookup(pos, normal, camera, 0.25f, 1e9f);
        if (cand.index != outBucket)
        {
            continue;
        }
        bool unique = true;
        for (const auto &existing : keys)
        {
            if (existing.key == cand.key)
            {
                unique = false;
                break;
            }
        }
        if (unique)
        {
            keys.push_back(cand);
        }
    }

    return keys;
}

void TestEntryLayout()
{
    CHECK(sizeof(qray::RadianceCacheEntry) == 16u, "the cache entry stays at 16 bytes");
    CHECK(qray::RadianceCache::kEntryCount == 262144u, "the cache has 2^18 entries");
    CHECK(qray::RadianceCache::kMaxSamples == 16u, "max sample window is capped at 16 for rapid decay");
    CHECK((qray::RadianceCache::kEntryCount & (qray::RadianceCache::kEntryCount - 1u)) == 0u,
          "the entry count is a power of two");

    const float hdr[3] = { 1.5f, 0.25f, 12.75f };
    const uint32_t packed = qray::RadianceCache::EncodeRgb9E5(hdr);
    float unpacked[3] = {};
    qray::RadianceCache::DecodeRgb9E5(packed, unpacked);
    CHECK(std::fabs(unpacked[0] - hdr[0]) < 0.05f &&
          std::fabs(unpacked[1] - hdr[1]) < 0.05f &&
          std::fabs(unpacked[2] - hdr[2]) < 0.05f,
          "RGB9E5 round-trip preserves HDR range");

    const uint32_t packedMeta = qray::RadianceCache::PackKey2AndSamples(0x12345678u, 7u);
    CHECK(qray::RadianceCache::UnpackKey2(packedMeta) == 0x00345678u, "24-bit key2 unpacks cleanly");
    CHECK(qray::RadianceCache::UnpackSamples(packedMeta) == 7u, "8-bit sample count unpacks cleanly");
}

void TestHash()
{
    CHECK(qray::RadianceCache::Hash(0u) == 0u, "hash(0) stays zero");
    CHECK(qray::RadianceCache::Hash(1u) != qray::RadianceCache::Hash(2u), "different inputs differ");
    CHECK(qray::RadianceCache::Hash(1u) == qray::RadianceCache::Hash(1u), "the hash is deterministic");
    CHECK(qray::RadianceCache::Hash(0xdeadbeefu) != qray::RadianceCache::Hash(0xdeadbeeeu),
          "one-bit input changes spread");
}

void TestLookupStability()
{
    const float camera[3] = { 0.0f, 0.0f, 0.0f };
    const float position[3] = { 128.0f, -64.0f, 32.0f };

    const qray::RadianceCache::Lookup a =
        qray::RadianceCache::MakeLookup(position, camera, 16.0f, 1024.0f);
    const qray::RadianceCache::Lookup b =
        qray::RadianceCache::MakeLookup(position, camera, 16.0f, 1024.0f);

    CHECK(a.key == b.key, "the same position and camera produce the same key");
    CHECK(a.index == (a.key & (qray::RadianceCache::kEntryCount - 1u)), "the index masks the key");
    CHECK(a.lod == 1u, "the near field uses the base LOD");

    const float other[3] = { 144.0f, -64.0f, 32.0f };
    const qray::RadianceCache::Lookup c =
        qray::RadianceCache::MakeLookup(other, camera, 16.0f, 1024.0f);
    CHECK(c.key != a.key, "a point in the next cell produces a different key");
}

void TestLodGrowth()
{
    const float camera[3] = { 0.0f, 0.0f, 0.0f };
    const float nearPos[3] = { 0.0f, 0.0f, 0.0f };
    const float one[3] = { 1024.0f, 0.0f, 0.0f };
    const float three[3] = { 3072.0f, 0.0f, 0.0f };

    CHECK(qray::RadianceCache::MakeLookup(nearPos, camera, 16.0f, 1024.0f).lod == 1u,
          "distance zero is LOD 1");
    CHECK(qray::RadianceCache::MakeLookup(one, camera, 16.0f, 1024.0f).lod == 2u,
          "one LOD distance doubles the cell once");
    CHECK(qray::RadianceCache::MakeLookup(three, camera, 16.0f, 1024.0f).lod == 4u,
          "three LOD distances quadruple the cell");
}

void TestPutGetAge()
{
    qray::RadianceCache cache;
    const float camera[3] = { 0.0f, 0.0f, 0.0f };
    const float position[3] = { 100.0f, 200.0f, 300.0f };
    const qray::RadianceCache::Lookup lookup =
        qray::RadianceCache::MakeLookup(position, camera, 16.0f, 1024.0f);
    const float radiance[3] = { 0.5f, 0.25f, 0.125f };
    float out[3] = {};

    CHECK(!cache.Get(lookup, 0u, 5u, out), "an unwritten entry is a miss");

    cache.Put(lookup, 0u, radiance);
    CHECK(cache.Get(lookup, 0u, 5u, out), "the same frame hits");
    CHECK(out[0] == radiance[0] && out[1] == radiance[1] && out[2] == radiance[2],
          "the cached RGB round-trips");

    CHECK(cache.Get(lookup, 5u, 5u, out), "the last allowed age still hits");
    CHECK(!cache.Get(lookup, 6u, 5u, out), "the entry expires after maxAge frames");

    cache.Clear();
    CHECK(!cache.Get(lookup, 0u, 5u, out), "clear drops every entry");
}

void TestKeyMismatch()
{
    qray::RadianceCache cache;
    const float camera[3] = { 0.0f, 0.0f, 0.0f };
    const float a[3] = { 64.0f, 0.0f, 0.0f };
    const float b[3] = { 144.0f, 0.0f, 0.0f };
    const qray::RadianceCache::Lookup la = qray::RadianceCache::MakeLookup(a, camera, 16.0f, 1024.0f);
    const qray::RadianceCache::Lookup lb = qray::RadianceCache::MakeLookup(b, camera, 16.0f, 1024.0f);
    const float radiance[3] = { 1.0f, 0.0f, 0.0f };
    float out[3] = {};

    cache.Put(la, 3u, radiance);
    CHECK(!cache.Get(lb, 3u, 30u, out), "a colliding or distinct slot is a miss");
}

void TestCounters()
{
    qray::RadianceCache cache;
    const float camera[3] = { 0.0f, 0.0f, 0.0f };
    const float position[3] = { 12.0f, 34.0f, 56.0f };
    const qray::RadianceCache::Lookup lookup =
        qray::RadianceCache::MakeLookup(position, camera, 16.0f, 1024.0f);
    const float radiance[3] = { 0.5f, 0.5f, 0.5f };
    float out[3] = {};

    CHECK(cache.Get(lookup, 7u, 5u, out) == false, "the first lookup misses");
    CHECK(cache.GetStats().lookups == 1u && cache.GetStats().misses == 1u,
          "a miss increments lookups and misses");
    CHECK(cache.GetStats().hits == 0u, "a miss does not increment hits");

    cache.Put(lookup, 7u, radiance);
    CHECK(cache.GetStats().puts == 1u && cache.GetStats().activeCells == 1u,
          "the first insert activates one cell");

    cache.Put(lookup, 7u, radiance);
    CHECK(cache.GetStats().activeCells == 1u, "a second insert in the same frame reuses the tag");

    cache.Put(lookup, 8u, radiance);
    CHECK(cache.GetStats().activeCells == 2u, "the next frame activates the cell again");

    CHECK(cache.Get(lookup, 8u, 5u, out), "the inserted entry hits");
    CHECK(cache.GetStats().hits == 1u, "a hit increments hits");

    CHECK(!cache.Get(lookup, 20u, 5u, out), "the expired entry misses");
    CHECK(cache.GetStats().misses == 2u, "the expiry increments misses");

    cache.Clear();
    CHECK(cache.GetStats().lookups == 0u && cache.GetStats().activeCells == 0u,
          "clear resets the counters");
}

void TestOverwrite()
{
    qray::RadianceCache cache;
    const float camera[3] = { 0.0f, 0.0f, 0.0f };
    const float position[3] = { 10.0f, 20.0f, 30.0f };
    const qray::RadianceCache::Lookup lookup =
        qray::RadianceCache::MakeLookup(position, camera, 16.0f, 1024.0f);
    const float first[3] = { 1.0f, 2.0f, 3.0f };
    const float second[3] = { 4.0f, 5.0f, 6.0f };
    float out[3] = {};

    cache.Put(lookup, 10u, first);
    cache.Put(lookup, 11u, second);

    CHECK(cache.Get(lookup, 11u, 30u, out), "the revisited cell hits");
    CHECK(std::fabs(out[0] - 2.5f) < 0.02f &&
          std::fabs(out[1] - 3.5f) < 0.02f &&
          std::fabs(out[2] - 4.5f) < 0.02f,
          "two samples average the cell radiance");
    CHECK(qray::RadianceCache::UnpackSamples(cache.Entry(lookup.index).key2AndSamples) == 2u,
          "the sample count accumulates");

    const float third[3] = { 7.0f, 8.0f, 9.0f };
    cache.Put(lookup, 12u, third);
    CHECK(cache.Get(lookup, 12u, 30u, out), "the third sample hits");
    CHECK(std::fabs(out[0] - 4.0f) < 0.05f &&
          std::fabs(out[1] - 5.0f) < 0.05f &&
          std::fabs(out[2] - 6.0f) < 0.05f,
          "three samples use the running average");
    CHECK(qray::RadianceCache::UnpackSamples(cache.Entry(lookup.index).key2AndSamples) == 3u,
          "the sample count reaches three");
}

void TestMetricCellScale()
{
    const float camera[3] = { 0.0f, 0.0f, 0.0f };
    const float p0[3] = { 0.05f, 0.10f, 0.15f };
    const float pSame[3] = { 0.24f, 0.24f, 0.24f };
    const float pNext[3] = { 0.26f, 0.10f, 0.15f };
    const float pLod2[3] = { 25.6f, 0.0f, 0.0f };

    const qray::RadianceCache::Lookup l0 =
        qray::RadianceCache::MakeLookup(p0, camera, 0.25f, 25.6f);
    const qray::RadianceCache::Lookup lSame =
        qray::RadianceCache::MakeLookup(pSame, camera, 0.25f, 25.6f);
    const qray::RadianceCache::Lookup lNext =
        qray::RadianceCache::MakeLookup(pNext, camera, 0.25f, 25.6f);
    const qray::RadianceCache::Lookup lLod2 =
        qray::RadianceCache::MakeLookup(pLod2, camera, 0.25f, 25.6f);

    CHECK(l0.lod == 1u && l0.key == lSame.key, "0.25 m cells group points within 25 cm");
    CHECK(l0.key != lNext.key, "crossing 0.25 m changes the cell key");
    CHECK(lLod2.lod == 2u, "metric 25.6 m LOD threshold doubles the cell size");
}

void TestNormalSeparation()
{
    qray::RadianceCache cache;
    const float camera[3] = { 0.0f, 0.0f, 0.0f };
    const float pos[3] = { 1.0f, 2.0f, 3.0f };
    const float posZ[3] = { 0.0f, 0.0f, 1.0f };
    const float negZ[3] = { 0.0f, 0.0f, -1.0f };
    const float posX[3] = { 1.0f, 0.0f, 0.0f };
    const float unnormalizedZ[3] = { 0.0f, 0.0f, 4.0f };
    const float zeroNormal[3] = { 0.0f, 0.0f, 0.0f };

    const qray::RadianceCache::Lookup lPosZ =
        qray::RadianceCache::MakeLookup(pos, posZ, camera, 0.25f, 25.6f);
    const qray::RadianceCache::Lookup lNegZ =
        qray::RadianceCache::MakeLookup(pos, negZ, camera, 0.25f, 25.6f);
    const qray::RadianceCache::Lookup lPosX =
        qray::RadianceCache::MakeLookup(pos, posX, camera, 0.25f, 25.6f);
    const qray::RadianceCache::Lookup lUnnorm =
        qray::RadianceCache::MakeLookup(pos, unnormalizedZ, camera, 0.25f, 25.6f);
    const qray::RadianceCache::Lookup lZero =
        qray::RadianceCache::MakeLookup(pos, zeroNormal, camera, 0.25f, 25.6f);

    CHECK(lPosZ.key != lNegZ.key, "opposite normals must produce distinct keys");
    CHECK(lPosZ.key != lPosX.key && lNegZ.key != lPosX.key,
          "orthogonal normals must produce distinct keys");
    CHECK(lPosZ.key == lUnnorm.key, "unnormalized normal must match unit normal");
    CHECK(lPosZ.key == lZero.key, "degenerate zero normal must fall back to +Z");

    const float warm[3] = { 2.0f, 1.0f, 0.5f };
    const float cool[3] = { 0.1f, 0.4f, 1.5f };
    const float green[3] = { 0.2f, 1.2f, 0.3f };
    cache.Put(lPosZ, 5u, warm);
    cache.Put(lNegZ, 5u, cool);
    cache.Put(lPosX, 5u, green);

    float out[3] = {};
    CHECK(cache.Get(lPosZ, 5u, 10u, out) && std::fabs(out[0] - warm[0]) < 0.01f, "+Z wall keeps its own radiance");
    CHECK(cache.Get(lNegZ, 5u, 10u, out) && std::fabs(out[2] - cool[2]) < 0.01f, "-Z wall keeps its own radiance");
    CHECK(cache.Get(lPosX, 5u, 10u, out) && std::fabs(out[1] - green[1]) < 0.01f, "+X wall keeps its own radiance");
}

void TestLinearProbing()
{
    uint32_t targetBucket = 0u;
    const std::vector<qray::RadianceCache::Lookup> bucketKeys = FindCollidingBucketKeys(5u, targetBucket);
    CHECK(bucketKeys.size() == 5u, "must find 5 colliding keys in the same bucket");
    if (bucketKeys.size() < 5u)
    {
        return;
    }

    qray::RadianceCache cache;
    const float colors[5][3] = {
        { 1.0f, 0.0f, 0.0f },
        { 2.0f, 0.0f, 0.0f },
        { 3.0f, 0.0f, 0.0f },
        { 4.0f, 0.0f, 0.0f },
        { 5.0f, 0.0f, 0.0f },
    };

    for (uint32_t i = 0u; i < 4u; i++)
    {
        cache.Put(bucketKeys[i], 10u + i, colors[i], 30u);
    }

    float out[3] = {};
    for (uint32_t i = 0u; i < 4u; i++)
    {
        CHECK(cache.Get(bucketKeys[i], 15u, 30u, out) && out[0] == colors[i][0],
              "all four colliding keys in probe window must coexist and hit");
    }

    const float k2Second[3] = { 7.0f, 0.0f, 0.0f };
    cache.Put(bucketKeys[2], 16u, k2Second, 30u);
    CHECK(cache.Get(bucketKeys[2], 16u, 30u, out) && std::fabs(out[0] - 5.0f) < 0.05f,
          "revisiting a non-zero probe step must average in place");
    CHECK(qray::RadianceCache::UnpackSamples(
              cache.Entry((targetBucket + 2u) & (qray::RadianceCache::kEntryCount - 1u)).key2AndSamples) == 2u,
          "non-zero probe step update must increment sample count");
    CHECK(cache.Get(bucketKeys[0], 16u, 30u, out) && cache.Get(bucketKeys[1], 16u, 30u, out) &&
              cache.Get(bucketKeys[3], 16u, 30u, out),
          "updating a probed key must preserve sibling keys");

    qray::RadianceCache expiryCache;
    expiryCache.Put(bucketKeys[0], 6u, colors[0], 30u);
    expiryCache.Put(bucketKeys[1], 7u, colors[1], 30u);
    expiryCache.Put(bucketKeys[0], 9u, colors[0], 30u);
    expiryCache.Put(bucketKeys[2], 10u, colors[2], 30u);
    expiryCache.Put(bucketKeys[3], 11u, colors[3], 30u);
    expiryCache.Put(bucketKeys[4], 12u, colors[4], 3u);
    CHECK(expiryCache.Get(bucketKeys[4], 12u, 3u, out) && std::fabs(out[0] - colors[4][0]) < 0.05f,
          "new key must hit after reclaiming expired slot");
    CHECK(qray::RadianceCache::UnpackSamples(
              expiryCache.Entry((targetBucket + 1u) & (qray::RadianceCache::kEntryCount - 1u)).key2AndSamples) == 1u,
          "reclaimed expired slot must reset sample count to 1");
    CHECK(!expiryCache.Get(bucketKeys[1], 12u, 3u, out), "reclaimed expired key must miss");
    CHECK(expiryCache.Get(bucketKeys[0], 12u, 3u, out) &&
              expiryCache.Get(bucketKeys[2], 12u, 3u, out) &&
              expiryCache.Get(bucketKeys[3], 12u, 3u, out),
          "reclaiming an expired slot must keep live sibling slots intact");

    qray::RadianceCache evictCache;
    evictCache.Put(bucketKeys[0], 1u, colors[0], 100u);
    evictCache.Put(bucketKeys[1], 2u, colors[1], 100u);
    evictCache.Put(bucketKeys[2], 3u, colors[2], 100u);
    evictCache.Put(bucketKeys[3], 4u, colors[3], 100u);
    evictCache.Put(bucketKeys[4], 5u, colors[4], 100u);
    CHECK(!evictCache.Get(bucketKeys[0], 5u, 100u, out), "5th live key must evict oldest live slot");
    CHECK(evictCache.Get(bucketKeys[1], 5u, 100u, out) &&
              evictCache.Get(bucketKeys[2], 5u, 100u, out) &&
              evictCache.Get(bucketKeys[3], 5u, 100u, out) &&
              evictCache.Get(bucketKeys[4], 5u, 100u, out),
          "newer 3 keys plus 5th key must all remain live after eviction");
}

void TestFastDarkeningConvergence()
{
    qray::RadianceCache cache;
    const float camera[3] = { 0.0f, 0.0f, 0.0f };
    const float pos[3] = { 2.0f, 2.0f, 2.0f };
    const qray::RadianceCache::Lookup lookup =
        qray::RadianceCache::MakeLookup(pos, camera, 0.25f, 25.6f);

    const float bright[3] = { 4.0f, 4.0f, 4.0f };
    const float dark[3] = { 0.0f, 0.0f, 0.0f };

    for (uint32_t i = 0u; i < qray::RadianceCache::kMaxSamples; i++)
    {
        cache.Put(lookup, i, bright);
    }

    float out[3] = {};
    CHECK(cache.Get(lookup, 20u, 30u, out) && std::fabs(out[0] - 4.0f) < 1e-4f,
          "steady bright cell converges to bright");

    cache.Put(lookup, 21u, dark);
    CHECK(cache.Get(lookup, 21u, 30u, out) && out[0] <= 3.01f,
          "single darkening update must blend by at least 0.25 instead of 1/16");

    for (uint32_t f = 22u; f < 26u; f++)
    {
        cache.Put(lookup, f, dark);
    }
    CHECK(cache.Get(lookup, 26u, 30u, out) && out[0] < 1.0f,
          "five darkening updates must decay below 25 percent of peak luminance");
}

void TestClusterSeparation()
{
    qray::RadianceCache cache;
    const float camera[3] = { 0.0f, 0.0f, 0.0f };
    const float pos[3] = { 1.0f, 2.0f, 3.0f };
    const float normal[3] = { 0.0f, 0.0f, 1.0f };

    const qray::RadianceCache::Lookup c1 =
        qray::RadianceCache::MakeLookup(pos, normal, camera, 0.25f, 25.6f, 1u);
    const qray::RadianceCache::Lookup c2 =
        qray::RadianceCache::MakeLookup(pos, normal, camera, 0.25f, 25.6f, 2u);

    CHECK(c1.key != c2.key && c1.key2 != c2.key2, "distinct clusters must produce distinct 64-bit keys");

    const float rad1[3] = { 3.0f, 1.0f, 0.5f };
    cache.Put(c1, 5u, rad1);

    float out[3] = {};
    CHECK(cache.Get(c1, 5u, 10u, out) && out[0] == rad1[0], "cluster 1 hits its own entry");
    CHECK(!cache.Get(c2, 5u, 10u, out), "cluster 2 misses cluster 1 entry at identical position");
}

void TestSecondaryKeyValidation()
{
    qray::RadianceCache cache;
    const float camera[3] = { 0.0f, 0.0f, 0.0f };
    const float pos[3] = { 4.0f, 5.0f, 6.0f };
    const float normal[3] = { 0.0f, 1.0f, 0.0f };

    const qray::RadianceCache::Lookup lookup =
        qray::RadianceCache::MakeLookup(pos, normal, camera, 0.25f, 25.6f, 7u);
    const float rad[3] = { 1.5f, 2.5f, 3.5f };
    cache.Put(lookup, 3u, rad);
    CHECK(qray::RadianceCache::UnpackKey2(cache.Entry(lookup.index).key2AndSamples) ==
          (lookup.key2 & 0x00FFFFFFu),
          "put must record 24-bit secondary key checksum");

    qray::RadianceCache::Lookup forged = lookup;
    forged.key2 ^= 1u;
    float out[3] = {};
    CHECK(!cache.Get(forged, 3u, 10u, out), "mismatched secondary checksum must reject collision");
}

void TestSameFrameSemanticsAndCollisionRetry()
{
    qray::RadianceCache cache;
    const float camera[3] = { 0.0f, 0.0f, 0.0f };
    const float pos[3] = { 3.0f, 4.0f, 5.0f };
    const qray::RadianceCache::Lookup lookup =
        qray::RadianceCache::MakeLookup(pos, camera, 0.25f, 25.6f);

    const float first[3] = { 2.0f, 2.0f, 2.0f };
    const float second[3] = { 10.0f, 10.0f, 10.0f };
    cache.Put(lookup, 5u, first);
    cache.Put(lookup, 5u, second);

    float out[3] = {};
    CHECK(cache.Get(lookup, 5u, 10u, out) && std::fabs(out[0] - 2.0f) < 1e-4f,
          "duplicate same-frame put must return early without re-blending");
    CHECK(qray::RadianceCache::UnpackSamples(cache.Entry(lookup.index).key2AndSamples) == 1u,
          "duplicate same-frame put must not increment sample count");

    uint32_t targetBucket = 0u;
    const std::vector<qray::RadianceCache::Lookup> keys = FindCollidingBucketKeys(5u, targetBucket);
    CHECK(keys.size() == 5u, "must find 5 colliding keys for same-frame probe retry test");
    if (keys.size() < 5u)
    {
        return;
    }

    qray::RadianceCache sameFrameCache;
    for (uint32_t i = 0u; i < 5u; i++)
    {
        const float color[3] = { float(i + 1u), 0.0f, 0.0f };
        sameFrameCache.Put(keys[i], 9u, color, 30u);
    }

    for (uint32_t i = 0u; i < 4u; i++)
    {
        CHECK(sameFrameCache.Get(keys[i], 9u, 30u, out) && std::fabs(out[0] - float(i + 1u)) < 1e-4f,
              "same-frame colliding inserts must retry probe steps 0..3 instead of dropping");
    }
    CHECK(!sameFrameCache.Get(keys[4], 9u, 30u, out),
          "5th colliding insert in the same frame must not clobber already-claimed active slots");
}

void TestClampAndNonFiniteRejection()
{
    qray::RadianceCache cache;
    const float camera[3] = { 0.0f, 0.0f, 0.0f };
    const float pos[3] = { 1.0f, 1.0f, 1.0f };
    const qray::RadianceCache::Lookup lookup =
        qray::RadianceCache::MakeLookup(pos, camera, 0.25f, 25.6f);

    const float nanRad[3] = { std::numeric_limits<float>::quiet_NaN(), 1.0f, 1.0f };
    const float infRad[3] = { 1.0f, std::numeric_limits<float>::infinity(), 1.0f };
    cache.Put(lookup, 1u, nanRad);
    cache.Put(lookup, 1u, infRad);
    float out[3] = {};
    CHECK(!cache.Get(lookup, 1u, 10u, out), "non-finite radiance must be rejected");

    const float extreme[3] = { -5.0f, 100.0f, 14.0f };
    cache.Put(lookup, 2u, extreme);
    CHECK(cache.Get(lookup, 2u, 10u, out), "finite extreme radiance must insert");
    CHECK(out[0] == 0.0f && out[1] == 28.0f && out[2] == 14.0f,
          "inserted radiance must clamp to [0, 28] matching GPU shader");
}

void TestFireflyClampAndFastBrightening()
{
    qray::RadianceCache fireflyCache;
    const float camera[3] = { 0.0f, 0.0f, 0.0f };
    const float pos[3] = { 2.0f, 3.0f, 4.0f };
    const qray::RadianceCache::Lookup lookup =
        qray::RadianceCache::MakeLookup(pos, camera, 0.25f, 25.6f);

    const float steady[3] = { 1.0f, 1.0f, 1.0f };
    for (uint32_t f = 0u; f < qray::RadianceCache::kMaxSamples; f++)
    {
        fireflyCache.Put(lookup, f, steady);
    }

    const float spike[3] = { 28.0f, 28.0f, 28.0f };
    fireflyCache.Put(lookup, 20u, spike);
    float out[3] = {};
    CHECK(fireflyCache.Get(lookup, 20u, 30u, out) && out[0] < 2.0f,
          "single-frame firefly spike must be clamped and damped");

    qray::RadianceCache brightCache;
    const float dark[3] = { 0.0f, 0.0f, 0.0f };
    const float lit[3] = { 4.0f, 4.0f, 4.0f };
    for (uint32_t f = 0u; f < qray::RadianceCache::kMaxSamples; f++)
    {
        brightCache.Put(lookup, f, dark);
    }
    for (uint32_t f = 20u; f < 25u; f++)
    {
        brightCache.Put(lookup, f, lit);
    }
    CHECK(brightCache.Get(lookup, 25u, 30u, out) && out[0] > 3.0f,
          "dark converged cell brightening suddenly must adapt rapidly instead of locking at 1/16");
}

void EncodeRgbShSample(const float rad[3], const float dir[3],
                       float outR[4], float outG[4], float outB[4])
{
    constexpr float kNorm = 12.0f / 7.0f;
    constexpr float kC0 = 0.28209479f;
    constexpr float kC1 = 0.48860251f;
    const float basis[4] = {
        kC0 * kNorm,
        kC1 * dir[1] * kNorm,
        kC1 * dir[2] * kNorm,
        kC1 * dir[0] * kNorm,
    };
    for (int i = 0; i < 4; i++)
    {
        outR[i] = rad[0] * basis[i];
        outG[i] = rad[1] * basis[i];
        outB[i] = rad[2] * basis[i];
    }
}

void EvalRgbShSample(const float shR[4], const float shG[4], const float shB[4],
                     const float evalN[3], float outRgb[3])
{
    const float evalVec[4] = {
        0.88622693f,
        1.0233267f * evalN[1],
        1.0233267f * evalN[2],
        1.0233267f * evalN[0],
    };
    const float *channels[3] = { shR, shG, shB };
    for (int c = 0; c < 3; c++)
    {
        float dotVal = 0.0f;
        for (int k = 0; k < 4; k++)
        {
            dotVal += channels[c][k] * evalVec[k];
        }
        outRgb[c] = std::max(dotVal, 0.0f);
    }
}

void TestRgb2BandShConservationAndColorSeparation()
{
    // Verify analytical / quadrature 1:1 energy conservation under cosine-weighted integration.
    float avgR[4] = {}, avgG[4] = {}, avgB[4] = {};
    constexpr uint32_t kSamples = 1024u;
    const float white[3] = { 2.0f, 1.5f, 0.75f };
    for (uint32_t i = 0; i < kSamples; i++)
    {
        const float u1 = (float(i) + 0.5f) / float(kSamples);
        const float u2 = std::fmod(float(i) * 0.61803398875f, 1.0f);
        const float cosTheta = std::sqrt(std::max(1.0f - u1, 0.0f));
        const float sinTheta = std::sqrt(std::max(u1, 0.0f));
        const float phi = 2.0f * 3.1415926535f * u2;
        const float dir[3] = { sinTheta * std::cos(phi), sinTheta * std::sin(phi), cosTheta };
        float r[4], g[4], b[4];
        EncodeRgbShSample(white, dir, r, g, b);
        for (int k = 0; k < 4; k++)
        {
            avgR[k] += r[k] / float(kSamples);
            avgG[k] += g[k] / float(kSamples);
            avgB[k] += b[k] / float(kSamples);
        }
    }

    const float normalUp[3] = { 0.0f, 0.0f, 1.0f };
    float evalWhite[3] = {};
    EvalRgbShSample(avgR, avgG, avgB, normalUp, evalWhite);
    CHECK(std::fabs(evalWhite[0] - white[0]) < 0.02f &&
          std::fabs(evalWhite[1] - white[1]) < 0.02f &&
          std::fabs(evalWhite[2] - white[2]) < 0.02f,
          "2-band RGB SH must conserve uniform energy 1:1 with 12/7 factor");

    // Verify independent R vs B directional lobes under opposing colored walls.
    const float redRad[3] = { 4.0f, 0.2f, 0.2f };
    const float blueRad[3] = { 0.2f, 0.2f, 4.0f };
    const float dirPosX[3] = { 0.8660254f, 0.0f, 0.5f };
    const float dirNegX[3] = { -0.8660254f, 0.0f, 0.5f };
    float r1[4], g1[4], b1[4], r2[4], g2[4], b2[4];
    EncodeRgbShSample(redRad, dirPosX, r1, g1, b1);
    EncodeRgbShSample(blueRad, dirNegX, r2, g2, b2);
    float mixR[4], mixG[4], mixB[4];
    for (int k = 0; k < 4; k++)
    {
        mixR[k] = 0.5f * (r1[k] + r2[k]);
        mixG[k] = 0.5f * (g1[k] + g2[k]);
        mixB[k] = 0.5f * (b1[k] + b2[k]);
    }

    const float tiltPosX[3] = { 0.8f, 0.0f, 0.6f };
    const float tiltNegX[3] = { -0.8f, 0.0f, 0.6f };
    float outPosX[3] = {}, outNegX[3] = {};
    EvalRgbShSample(mixR, mixG, mixB, tiltPosX, outPosX);
    EvalRgbShSample(mixR, mixG, mixB, tiltNegX, outNegX);
    CHECK(outPosX[0] > outPosX[2] * 2.5f && outNegX[2] > outNegX[0] * 2.5f,
          "2-band RGB SH must preserve independent red/blue directional lobes");
}

void TestSaturatedRedSlitMonteCarloStability()
{
    qray::RadianceCache cache;
    const float camera[3] = { 0.0f, 0.0f, 0.0f };
    const float pos[3] = { -3.1f, 6.5f, 1.5f };
    const float normal[3] = { 1.0f, 0.0f, 0.0f };
    const qray::RadianceCache::Lookup lookup =
        qray::RadianceCache::MakeLookup(pos, normal, camera, 0.25f, 25.6f);

    const float ambient[3] = { 0.05f, 0.05f, 0.05f };
    const float redSlitSpike[3] = { 20.0f, 0.0f, 0.0f };
    for (uint32_t f = 0u; f < qray::RadianceCache::kMaxSamples; f++)
    {
        cache.Put(lookup, f, ambient, 30u);
    }

    float maxRed = 0.0f;
    float minRed = 100.0f;
    for (uint32_t f = 16u; f < 80u; f++)
    {
        const bool slitHit = ((f % 16u) == 0u);
        cache.Put(lookup, f, slitHit ? redSlitSpike : ambient, 30u);
        float out[3] = {};
        CHECK(cache.Get(lookup, f, 30u, out), "saturated red slit Monte Carlo cell stays live");
        maxRed = std::max(maxRed, out[0]);
        minRed = std::min(minRed, out[0]);
    }
    CHECK(maxRed < 1.05f && minRed > 0.04f,
          "rare saturated red slit NEE draw must be clamped cleanly without ring/pop oscillation");
}

} // namespace

int main()
{
    TestEntryLayout();
    TestHash();
    TestLookupStability();
    TestLodGrowth();
    TestPutGetAge();
    TestCounters();
    TestKeyMismatch();
    TestOverwrite();
    TestMetricCellScale();
    TestNormalSeparation();
    TestLinearProbing();
    TestFastDarkeningConvergence();
    TestClusterSeparation();
    TestSecondaryKeyValidation();
    TestSameFrameSemanticsAndCollisionRetry();
    TestClampAndNonFiniteRejection();
    TestFireflyClampAndFastBrightening();
    TestRgb2BandShConservationAndColorSeparation();
    TestSaturatedRedSlitMonteCarloStability();

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
