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

#include "TransparencyFroxelVolume.h"

#include <cmath>
#include <cstdint>
#include <cstdio>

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

bool NearlyEqual(float a, float b, float epsilon = 1e-4f)
{
    return std::fabs(a - b) <= epsilon * (1.0f + std::fabs(a) + std::fabs(b));
}

void TestLayout()
{
    CHECK(qray::TransparencyFroxelVolume::kDimX == 96u, "medium X is 96");
    CHECK(qray::TransparencyFroxelVolume::kDimY == 54u, "medium Y is 54");
    CHECK(qray::TransparencyFroxelVolume::kDimZ == 48u, "medium Z is 48");
    CHECK(qray::TransparencyFroxelVolume::kLowProbeCount == 73728u, "64 * 36 * 32 probes");
    CHECK(qray::TransparencyFroxelVolume::kProbeCount == 248832u, "96 * 54 * 48 probes");
    CHECK(qray::TransparencyFroxelVolume::kHighProbeCount == 589824u, "128 * 72 * 64 probes");
    CHECK(sizeof(qray::TransparencyFroxelProbe) == 48u, "the probe keeps the 48-byte SH4 layout");
}

void TestTierDimensions()
{
    const uint32_t expected[3][3] = {
        { 64u, 36u, 32u },
        { 96u, 54u, 48u },
        { 128u, 72u, 64u },
    };

    for (uint32_t tier = 0; tier < 3u; tier++)
    {
        uint32_t dims[3] = {};
        qray::TransparencyFroxelVolume::GetTierDimensions(tier, dims);
        const bool match = dims[0] == expected[tier][0] && dims[1] == expected[tier][1] &&
                           dims[2] == expected[tier][2];
        CHECK(match, "tier %u resolves 16:9 frustum dimensions", tier);
        CHECK(dims[0] * 9u == dims[1] * 16u, "tier %u X and Y keep 16:9 aspect", tier);
        CHECK(dims[2] * 2u == dims[0], "tier %u depth slice resolution is half X", tier);
    }
}

void TestBounds()
{
    qray::TransparencyFroxelVolume volume;
    const float origin[3] = { -100.0f, -200.0f, -300.0f };
    const float size[3] = { 1024.0f, 1024.0f, 512.0f };
    float outOrigin[3] = {};
    float outSize[3] = {};

    volume.SetBounds(origin, size);
    CHECK(volume.GetBounds(outOrigin, outSize), "the bounds are readable");
    CHECK(NearlyEqual(outOrigin[0], -100.0f) && NearlyEqual(outOrigin[1], -200.0f) &&
              NearlyEqual(outOrigin[2], -300.0f),
          "the origin round-trips");
    CHECK(NearlyEqual(outSize[0], 1024.0f) && NearlyEqual(outSize[1], 1024.0f) &&
              NearlyEqual(outSize[2], 512.0f),
          "the size round-trips");
}

void TestOutside()
{
    qray::TransparencyFroxelVolume volume;
    const float origin[3] = { 0.0f, 0.0f, 0.0f };
    const float size[3] = { 64.0f, 64.0f, 32.0f };
    volume.SetBounds(origin, size);

    const float outside[3] = { -100.0f, 0.0f, 0.0f };
    const float normal[3] = { 0.0f, 0.0f, 1.0f };
    float rgb[3] = {};

    CHECK(!volume.SampleIrradiance(outside, normal, rgb), "a point outside the box is rejected");
    CHECK(volume.SampleIrradiance(origin, normal, rgb), "the box corner is inside");
}

void TestProbeConstants()
{
    qray::TransparencyFroxelVolume volume;
    const float origin[3] = { 0.0f, 0.0f, 0.0f };
    const float size[3] = { 640.0f, 640.0f, 320.0f };
    volume.SetBounds(origin, size);

    for (uint32_t z = 0; z < qray::TransparencyFroxelVolume::kDimZ; z++)
    {
        for (uint32_t y = 0; y < qray::TransparencyFroxelVolume::kDimY; y++)
        {
            for (uint32_t x = 0; x < qray::TransparencyFroxelVolume::kDimX; x++)
            {
                qray::TransparencyFroxelProbe &probe = volume.Probe(x, y, z);
                probe.sh[0][0] = 3.5449077f;
                probe.sh[0][1] = 3.5449077f;
                probe.sh[0][2] = 3.5449077f;
            }
        }
    }

    const float position[3] = { 320.0f, 320.0f, 160.0f };
    const float normal[3] = { 0.0f, 0.0f, 1.0f };
    float rgb[3] = {};

    CHECK(volume.SampleIrradiance(position, normal, rgb), "the centre sample is inside");
    CHECK(NearlyEqual(rgb[0], 3.1415927f) && NearlyEqual(rgb[1], 3.1415927f) &&
              NearlyEqual(rgb[2], 3.1415927f),
          "a constant environment evaluates to pi * radiance");
}

void TestTrilinearBlend()
{
    qray::TransparencyFroxelVolume volume;
    const float origin[3] = { 0.0f, 0.0f, 0.0f };
    const float size[3] = { 640.0f, 640.0f, 320.0f };
    volume.SetBounds(origin, size);

    for (uint32_t z = 0; z < qray::TransparencyFroxelVolume::kDimZ; z++)
    {
        for (uint32_t y = 0; y < qray::TransparencyFroxelVolume::kDimY; y++)
        {
            for (uint32_t x = 0; x < qray::TransparencyFroxelVolume::kDimX; x++)
            {
                qray::TransparencyFroxelProbe &probe = volume.Probe(x, y, z);
                probe.sh[0][0] = x == 0 ? 1.0f : (x == 1 ? 0.0f : 1.0f);
            }
        }
    }

    const float cellX = size[0] / float(qray::TransparencyFroxelVolume::kDimX);
    const float position[3] = { origin[0] + cellX, 320.0f, 160.0f };
    const float normal[3] = { 0.0f, 0.0f, 1.0f };
    float rgb[3] = {};

    CHECK(volume.SampleIrradiance(position, normal, rgb), "the blend sample is inside");
    CHECK(NearlyEqual(rgb[0], 0.886227f * 0.5f),
          "halfway between the first two froxels blends L0 by half");
}

void TestTierSnapping()
{
    const float boxSize[3] = { 32.0f, 32.0f, 32.0f };

    for (uint32_t tier = 0; tier < 3u; tier++)
    {
        uint32_t dims[3] = {};
        qray::TransparencyFroxelVolume::GetTierDimensions(tier, dims);
        const float cellX = boxSize[0] / float(dims[0]);
        const float cellY = boxSize[1] / float(dims[1]);
        const float cellZ = boxSize[2] / float(dims[2]);
        const float camA[3] = { 3.0f * cellX + 0.10f * cellX, -2.0f * cellY - 0.15f * cellY,
                                1.0f * cellZ + 0.20f * cellZ };
        const float camB[3] = { 3.0f * cellX - 0.10f * cellX, -2.0f * cellY + 0.15f * cellY,
                                1.0f * cellZ - 0.20f * cellZ };
        const float camCross[3] = { 4.0f * cellX + 0.10f * cellX, -2.0f * cellY,
                                    2.0f * cellZ + 0.10f * cellZ };
        float originA[3] = {};
        float originB[3] = {};
        float originCross[3] = {};

        qray::TransparencyFroxelVolume::ComputeSnappedOrigin(camA, boxSize, dims, originA);
        qray::TransparencyFroxelVolume::ComputeSnappedOrigin(camB, boxSize, dims, originB);
        qray::TransparencyFroxelVolume::ComputeSnappedOrigin(camCross, boxSize, dims, originCross);

        const bool stable = NearlyEqual(originA[0], originB[0]) &&
                            NearlyEqual(originA[1], originB[1]) &&
                            NearlyEqual(originA[2], originB[2]);
        const bool stepped = NearlyEqual(originCross[0] - originA[0], cellX) &&
                             NearlyEqual(originCross[2] - originA[2], cellZ);
        CHECK(stable, "tier %u sub-cell camera motion keeps snapped box origin stable", tier);
        CHECK(stepped, "tier %u crossing one cell advances snapped origin by one cell", tier);
    }
}

void FillCenterCornerProbes(qray::TransparencyFroxelVolume &volume, uint32_t cx, uint32_t cy, uint32_t cz)
{
    for (uint32_t corner = 0; corner < 8u; corner++)
    {
        const uint32_t dx = corner & 1u;
        const uint32_t dy = (corner >> 1u) & 1u;
        const uint32_t dz = (corner >> 2u) & 1u;
        qray::TransparencyFroxelProbe &probe = volume.Probe(cx - 1u + dx, cy - 1u + dy, cz - 1u + dz);
        probe.sh[0][0] = 3.5449077f;
        probe.sh[0][1] = 3.5449077f;
        probe.sh[0][2] = 3.5449077f;
    }
}

void TestAllTiersSampling()
{
    const float boxSize[3] = { 32.0f, 32.0f, 32.0f };
    const float cam[3] = { 1.25f, -3.5f, 0.75f };

    for (uint32_t tier = 0; tier < 3u; tier++)
    {
        uint32_t dims[3] = {};
        qray::TransparencyFroxelVolume::GetTierDimensions(tier, dims);
        float origin[3] = {};
        qray::TransparencyFroxelVolume::ComputeSnappedOrigin(cam, boxSize, dims, origin);

        qray::TransparencyFroxelVolume volume(dims[0], dims[1], dims[2]);
        CHECK(volume.GetProbeCount() == dims[0] * dims[1] * dims[2], "tier %u probe count matches", tier);
        volume.SetBounds(origin, boxSize);

        const uint32_t cx = dims[0] / 2u;
        const uint32_t cy = dims[1] / 2u;
        const uint32_t cz = dims[2] / 2u;
        FillCenterCornerProbes(volume, cx, cy, cz);

        const float centerPos[3] = {
            origin[0] + float(cx) * (boxSize[0] / float(dims[0])),
            origin[1] + float(cy) * (boxSize[1] / float(dims[1])),
            origin[2] + float(cz) * (boxSize[2] / float(dims[2])),
        };
        const float normal[3] = { 0.0f, 0.0f, 1.0f };
        float rgb[3] = {};
        CHECK(volume.SampleIrradiance(centerPos, normal, rgb), "tier %u center sample succeeds", tier);
        CHECK(NearlyEqual(rgb[0], 3.1415927f), "tier %u center irradiance matches pi", tier);
    }
}

void TestInvalidSentinelAndIsotropic()
{
    qray::TransparencyFroxelVolume volume(32u, 32u, 16u);
    const float origin[3] = { 0.0f, 0.0f, 0.0f };
    const float size[3] = { 32.0f, 32.0f, 32.0f };
    volume.SetBounds(origin, size);

    for (uint32_t z = 0; z < 16u; z++)
    {
        for (uint32_t y = 0; y < 32u; y++)
        {
            for (uint32_t x = 0; x < 32u; x++)
            {
                volume.Probe(x, y, z).sh[0][0] = -1.0f;
            }
        }
    }

    const float pos[3] = { 1.0f, 1.0f, 2.0f };
    const float up[3] = { 0.0f, 0.0f, 1.0f };
    float rgb[3] = { 9.0f, 9.0f, 9.0f };
    CHECK(!volume.SampleIrradiance(pos, up, rgb),
          "all-invalid sentinel corners return false so fallback ambient is preserved");

    // Mark x == 0 corners valid (air) while x == 1 corners remain -1.0 (wall).
    for (uint32_t dz = 0; dz < 2u; dz++)
    {
        for (uint32_t dy = 0; dy < 2u; dy++)
        {
            qray::TransparencyFroxelProbe &air = volume.Probe(0u, dy, dz);
            air.sh[0][0] = 3.5449077f;
            air.sh[0][1] = 3.5449077f;
            air.sh[0][2] = 3.5449077f;
            air.sh[3][0] = 1.0f;
        }
    }

    const float zeroNormal[3] = { 0.0f, 0.0f, 0.0f };
    CHECK(volume.SampleIrradiance(pos, zeroNormal, rgb),
          "partial valid corners succeed without blending invalid wall probes");
    CHECK(NearlyEqual(rgb[0], 3.1415927f) && NearlyEqual(rgb[1], 3.1415927f),
          "wall-adjacent lookup renormalizes valid corners and zero normal evaluates isotropic L0");
}

void TestFrustumSliceRoundTrip()
{
    constexpr float nearD = 0.08f;
    constexpr float farD = 64.0f;

    float prevDist = 0.0f;
    float prevDelta = 0.0f;
    for (uint32_t i = 0; i <= 16u; i++)
    {
        const float slice = float(i) / 16.0f;
        const float dist = qray::TransparencyFroxelVolume::FrustumSliceToDistance(slice, nearD, farD);
        const float back = qray::TransparencyFroxelVolume::FrustumDistanceToSlice(dist, nearD, farD);
        CHECK(NearlyEqual(back, slice, 1e-3f), "frustum exponential slice round-trip matches at step %u", i);
        if (i > 0u)
        {
            const float delta = dist - prevDist;
            CHECK(delta > prevDelta, "exponential frustum slice spacing grows monotonically");
            prevDelta = delta;
        }
        prevDist = dist;
    }

    CHECK(qray::TransparencyFroxelVolume::FrustumDistanceToSlice(nearD * 0.5f, nearD, farD) < 0.0f,
          "distance nearer than near plane is rejected");
    CHECK(qray::TransparencyFroxelVolume::FrustumDistanceToSlice(farD * 1.5f, nearD, farD) > 1.0f,
          "distance beyond far plane is rejected");
}

void TestShHelpers()
{
    float sh[4][3] = {};
    const float direction[3] = { 0.0f, 0.0f, 1.0f };
    const float radiance[3] = { 1.0f, 0.5f, 0.25f };

    qray::TransparencyFroxelVolume::AccumulateRadiance(direction, radiance, sh);
    qray::TransparencyFroxelVolume::NormalizeSh(sh, 1);

    const float up[3] = { 0.0f, 0.0f, 1.0f };
    const float down[3] = { 0.0f, 0.0f, -1.0f };
    float upRgb[3] = {};
    float downRgb[3] = {};

    qray::TransparencyFroxelVolume::EvaluateIrradiance(sh, up, upRgb);
    qray::TransparencyFroxelVolume::EvaluateIrradiance(sh, down, downRgb);

    CHECK(upRgb[0] > downRgb[0], "the directional lobe is brighter along its direction");
    CHECK(downRgb[0] >= 0.0f, "the convolution stays non-negative");
}

} // namespace

int main()
{
    TestLayout();
    TestTierDimensions();
    TestBounds();
    TestOutside();
    TestProbeConstants();
    TestTrilinearBlend();
    TestTierSnapping();
    TestAllTiersSampling();
    TestInvalidSentinelAndIsotropic();
    TestFrustumSliceRoundTrip();
    TestShHelpers();

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
