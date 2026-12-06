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

#include "LightVolume.h"
#include "RadianceCache.h"

#include <cmath>
#include <limits>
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

void FillCascadeMeta(qray::LightVolume &volume, uint32_t cascade, float sh0, float validity = 1.0f)
{
    int32_t baseCell[3] = {};
    volume.GetCascadeBaseCell(cascade, baseCell);
    for (int32_t dz = 0; dz < int32_t(qray::LightVolume::kDim); dz++)
    {
        for (int32_t dy = 0; dy < int32_t(qray::LightVolume::kDim); dy++)
        {
            for (int32_t dx = 0; dx < int32_t(qray::LightVolume::kDim); dx++)
            {
                const int32_t cell[3] = { baseCell[0] + dx, baseCell[1] + dy, baseCell[2] + dz };
                const uint32_t idx = volume.GetCascadeToroidalProbeIndex(cascade, cell);
                qray::LightVolumeProbe &probe = volume.Probe(idx);
                probe.sh[0][0] = sh0;
                qray::LightVolume::SetProbeMeta(
                    probe, validity, 0.0f, 0.0f, qray::LightVolume::PackCellTag(cascade, cell));
            }
        }
    }
}

void FillLocalMeta(qray::LightVolume &volume, uint32_t localVolume, float sh0, float validity = 1.0f)
{
    for (uint32_t z = 0; z < qray::LightVolume::kLocalDim; z++)
    {
        for (uint32_t y = 0; y < qray::LightVolume::kLocalDim; y++)
        {
            for (uint32_t x = 0; x < qray::LightVolume::kLocalDim; x++)
            {
                const int32_t cell[3] = { int32_t(x), int32_t(y), int32_t(z) };
                const uint32_t idx = volume.GetLocalProbeIndex(localVolume, x, y, z);
                qray::LightVolumeProbe &probe = volume.Probe(idx);
                probe.sh[0][0] = sh0;
                qray::LightVolume::SetProbeMeta(
                    probe,
                    validity,
                    0.0f,
                    0.0f,
                    qray::LightVolume::PackCellTag(qray::LightVolume::kCascades + localVolume, cell));
            }
        }
    }
}

void TestDefaults()
{
    qray::LightVolume volume;
    const qray::LightVolume::Stats &stats = volume.GetStats();

    CHECK(sizeof(qray::LightVolumeProbe) == 64u, "the probe record must be 64 bytes (SH4 + meta)");
    CHECK(qray::LightVolume::kMaxLocalVolumes == 100u, "must support up to 100 local light volumes");
    CHECK(qray::LightVolume::kProbeCount == 124576u, "the probe count must be 6 * 16^3 + 100 * 10^3");
    CHECK(stats.cascades == 6u, "six cascades");
    CHECK(stats.probesPerCascade == 4096u, "16^3 probes per cascade");
    CHECK(stats.localVolumes == qray::LightVolume::kMaxLocalVolumes, "the local slots are reported");
    CHECK(stats.activeLocalVolumes == 0u, "a reset volume has no active local volume");
    CHECK(stats.baseBounds == qray::LightVolume::kBaseBounds, "the base bounds match the metric constant");
    CHECK(NearlyEqual(qray::LightVolume::kBaseBounds, 16.0f), "cascade 0 base bounds must be 16 m");
    CHECK(qray::LightVolume::kMaxActiveLocalSlots == 32u, "GPU streams 32 active local light volume slots");
    CHECK(qray::LightVolume::kGpuProbeCount == 56576u, "GPU probe storage covers 6*16^3 + 32*10^3 = 56,576 probes");
    {
        const float a[3] = { 0.0f, 0.0f, 0.0f };
        const float edge[3] = { 128.0f, 0.0f, 0.0f };
        const float farPos[3] = { 100.0f, 100.0f, 0.0f };
        const float nanPos[3] = { std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f };
        CHECK(qray::LightVolume::IsTeleport(nullptr, a), "the first frame clears the light volume");
        CHECK(!qray::LightVolume::IsTeleport(a, edge), "exact 128 m frame step is not a teleport");
        CHECK(qray::LightVolume::IsTeleport(a, farPos), "a 141 m frame step is a teleport");
        CHECK(qray::LightVolume::IsTeleport(a, nanPos), "non-finite camera triggers a clear");
        CHECK(!qray::LightVolume::IsTeleport(a, nullptr), "no camera, no clear");
    }
}

void TestCameraSnap()
{
    qray::LightVolume volume;
    const float origin[3] = { 17.3f, -17.3f, 0.2f };
    float stored[3] = {};

    volume.SetCameraOrigin(origin);
    volume.GetCameraOrigin(stored);

    CHECK(NearlyEqual(stored[0], 17.3f), "raw camera x must be preserved");
    CHECK(NearlyEqual(stored[1], -17.3f), "raw camera y must be preserved");
    CHECK(NearlyEqual(stored[2], 0.2f), "raw camera z must be preserved");

    qray::LightVolume::Cascade c0;
    volume.GetCascade(0, c0);
    CHECK(NearlyEqual(c0.origin[0], 17.0f), "cascade 0 origin x must snap to 1 m cell grid");
    CHECK(NearlyEqual(c0.origin[1], -17.0f), "cascade 0 origin y must snap to 1 m cell grid");
    CHECK(NearlyEqual(c0.origin[2], 0.0f), "cascade 0 origin z must snap to 1 m cell grid");

    qray::LightVolume::Cascade c1;
    volume.GetCascade(1, c1);
    CHECK(NearlyEqual(c1.origin[0], 18.0f), "cascade 1 origin x must snap to 2 m cell grid");
    CHECK(NearlyEqual(c1.origin[1], -18.0f), "cascade 1 origin y must snap to 2 m cell grid");
}

void TestCascadeSelection()
{
    qray::LightVolume volume;
    const float origin[3] = { 0.0f, 0.0f, 0.0f };
    volume.SetCameraOrigin(origin);

    const float originPoint[3] = { 0.0f, 0.0f, 0.0f };
    const float insideZero[3] = { 7.0f, 0.0f, 0.0f };
    const float edgeZero[3] = { 8.0f, 0.0f, 0.0f };
    const float cascadeOne[3] = { 9.5f, 0.0f, 0.0f };
    const float cascadeTwo[3] = { 17.5f, 0.0f, 0.0f };
    const float cascadeThree[3] = { 36.2f, 0.0f, 0.0f };
    const float outside[3] = { 300.0f, 0.0f, 0.0f };

    CHECK(volume.FindCascade(originPoint) == 0, "the origin must be in cascade 0");
    CHECK(volume.FindCascade(insideZero) == 0, "7 m must be in cascade 0");
    CHECK(volume.FindCascade(edgeZero) == 0, "the cascade boundary is inclusive");
    CHECK(volume.FindCascade(cascadeOne) == 1, "9.5 m must be in cascade 1");
    CHECK(volume.FindCascade(cascadeTwo) == 2, "17.5 m must be in cascade 2");
    CHECK(volume.FindCascade(cascadeThree) == 3, "36.2 m must be in cascade 3");
    CHECK(volume.FindCascade(outside) == -1, "a point outside all cascades must be rejected");
}

void TestProbePositions()
{
    qray::LightVolume volume;
    const float origin[3] = { 0.0f, 0.0f, 0.0f };
    volume.SetCameraOrigin(origin);

    const int32_t firstCell[3] = { -8, -8, -8 };
    const uint32_t firstProbe = volume.GetCascadeToroidalProbeIndex(0, firstCell);
    float position[3];
    float cellSize = 0.0f;

    CHECK(volume.GetProbePosition(firstProbe, position, cellSize), "the first toroidal probe must resolve");
    CHECK(NearlyEqual(cellSize, 1.0f), "cascade 0 must have 1.0 m cells");
    CHECK(NearlyEqual(position[0], -7.5f), "the first probe must sit half a cell inside -8 m");
    CHECK(NearlyEqual(position[1], -7.5f), "the first probe must sit half a cell inside -8 m");
    CHECK(NearlyEqual(position[2], -7.5f), "the first probe must sit half a cell inside -8 m");

    const int32_t lastCell[3] = { 7, 7, 7 };
    const uint32_t last = volume.GetCascadeToroidalProbeIndex(0, lastCell);
    CHECK(volume.GetProbePosition(last, position, cellSize), "the last cascade probe must resolve");
    CHECK(NearlyEqual(position[0], 7.5f), "the last probe must sit half a cell inside +8 m");

    const int32_t zeroCell[3] = { 0, 0, 0 };
    const uint32_t zeroIdxBefore = volume.GetCascadeToroidalProbeIndex(0, zeroCell);
    CHECK(volume.GetProbePosition(zeroIdxBefore, position, cellSize), "world cell (0,0,0) must resolve");
    CHECK(NearlyEqual(position[0], 0.5f), "cell (0,0,0) must be at +0.5 m");

    const float shifted[3] = { 2.0f, 0.0f, 0.0f };
    volume.SetCameraOrigin(shifted);
    const uint32_t zeroIdxAfter = volume.GetCascadeToroidalProbeIndex(0, zeroCell);
    CHECK(zeroIdxAfter == zeroIdxBefore, "toroidal indexing must keep stationary cell (0,0,0) at the same slot");
    CHECK(volume.GetProbePosition(zeroIdxAfter, position, cellSize), "shifted toroidal slot must still resolve to +0.5 m");
    CHECK(NearlyEqual(position[0], 0.5f), "stationary probe position must stay at +0.5 m after camera shift");

    const uint32_t farProbe = volume.GetCascadeProbeIndex(5, 0, 0, 0);
    CHECK(volume.GetProbePosition(farProbe, position, cellSize), "the last cascade probe must resolve");
    CHECK(NearlyEqual(cellSize, 32.0f), "cascade 5 must have 32.0 m cells");
}

void TestTrilinearWeights()
{
    qray::LightVolume volume;
    const float origin[3] = { 0.0f, 0.0f, 0.0f };
    volume.SetCameraOrigin(origin);

    const int32_t cellZero[3] = { 0, 0, 0 };
    const float probeCenter[3] = { 0.5f, 0.5f, 0.5f };
    uint32_t cascade = 0;
    uint32_t base = 0;
    float weights[2][2][2] = {};

    CHECK(volume.GetCascadeLookup(probeCenter, cascade, base, weights), "a probe centre must resolve");
    CHECK(cascade == 0u, "the centre must stay in cascade 0");
    CHECK(base == volume.GetCascadeToroidalProbeIndex(0, cellZero), "the base corner must be world cell (0,0,0)");
    CHECK(NearlyEqual(weights[0][0][0], 1.0f), "a probe centre must give all weight to its corner");
    CHECK(NearlyEqual(weights[1][1][1], 0.0f), "the far corner must have no weight");

    const float between[3] = { 1.0f, 0.5f, 0.5f };
    CHECK(volume.GetCascadeLookup(between, cascade, base, weights), "a point between probes must resolve");

    float sum = 0.0f;
    for (const auto &plane : weights)
    {
        for (const auto &row : plane)
        {
            for (float weight : row)
            {
                sum += weight;
            }
        }
    }

    CHECK(NearlyEqual(sum, 1.0f), "the trilinear weights must sum to one");
    CHECK(NearlyEqual(weights[0][0][0], 0.5f), "the point halfway along x must split the two x corners");
    CHECK(NearlyEqual(weights[0][0][1], 0.5f), "the point halfway along x must split the two x corners");

    const float outside[3] = { 254.0f, 0.0f, 0.0f };
    CHECK(!volume.GetCascadeLookup(outside, cascade, base, weights) || cascade > 0u,
          "a far point must not resolve as cascade 0");
}

void TestLocalVolume()
{
    qray::LightVolume volume;
    const float origin[3] = { 0.0f, 0.0f, 0.0f };
    const float localOrigin[3] = { 2.5f, 0.0f, 0.0f };
    volume.SetCameraOrigin(origin);
    volume.SetLocalVolume(2, localOrigin, 2.5f, true);

    CHECK(volume.GetStats().activeLocalVolumes == 1u, "one local volume must be active");

    const float inside[3] = { 2.5f, 0.0f, 0.0f };
    const float outside[3] = { 10.0f, 0.0f, 0.0f };

    CHECK(volume.FindLocalVolume(inside) == 2, "the point inside must find local volume 2");
    CHECK(volume.FindLocalVolume(outside) == -1, "the point outside must not find a local volume");

    uint32_t localIndex = 0;
    uint32_t base = 0;
    float weights[2][2][2] = {};

    CHECK(volume.GetLocalLookup(inside, localIndex, base, weights), "the local lookup must resolve");
    CHECK(localIndex == 2u, "the local lookup must name volume 2");
    CHECK(base == volume.GetLocalProbeIndex(2, 4, 4, 4),
          "the local base corner must be the cell containing the centre");
}

void TestLocalProbeIndex()
{
    qray::LightVolume volume;
    const uint32_t first = volume.GetLocalProbeIndex(0, 0, 0, 0);
    const uint32_t last = volume.GetLocalProbeIndex(7, 9, 9, 9);

    CHECK(first == qray::LightVolume::kCascadeProbeCount, "local probes start after the cascades");
    CHECK(last < qray::LightVolume::kProbeCount, "the last local probe must be inside the storage");
    CHECK(volume.GetLocalProbeIndex(1, 0, 0, 0) == first + qray::LightVolume::kProbesPerLocalVolume,
          "local volumes must be contiguous");
}

void TestLocalPreference()
{
    qray::LightVolume volume;
    const float origin[3] = { 0.0f, 0.0f, 0.0f };
    const float localOrigin[3] = { 2.5f, 0.0f, 0.0f };
    volume.SetCameraOrigin(origin);
    volume.SetLocalVolume(0, localOrigin, 2.5f, true);

    for (uint32_t cascade = 0; cascade < qray::LightVolume::kCascades; cascade++)
    {
        FillCascadeMeta(volume, cascade, 2.0f);
    }
    FillLocalMeta(volume, 0, 1.0f);

    const float normal[3] = { 0.0f, 0.0f, 1.0f };
    const float localPoint[3] = { 2.5f, 0.0f, 0.0f };
    const float cascadePoint[3] = { 10.0f, 0.0f, 0.0f };
    float localColor[3];
    float cascadeColor[3];

    CHECK(volume.SampleIrradiance(localPoint, normal, localColor), "the local point must sample");
    CHECK(volume.SampleIrradiance(cascadePoint, normal, cascadeColor), "the cascade point must sample");
    CHECK(NearlyEqual(localColor[0], 0.886227f), "the local volume must win inside its bounds");
    CHECK(NearlyEqual(cascadeColor[0], 1.772454f), "the cascade must be used outside the local volume");
}

void TestProbeCornerMapping()
{
    qray::LightVolume volume;
    const float origin[3] = { 0.0f, 0.0f, 0.0f };
    volume.SetCameraOrigin(origin);
    FillCascadeMeta(volume, 0, 0.0f);

    const int32_t c000[3] = { 0, 0, 0 };
    const int32_t c100[3] = { 1, 0, 0 };
    const int32_t c010[3] = { 0, 1, 0 };
    const int32_t c001[3] = { 0, 0, 1 };
    volume.Probe(volume.GetCascadeToroidalProbeIndex(0, c000)).sh[0][0] = 1.0f;
    volume.Probe(volume.GetCascadeToroidalProbeIndex(0, c100)).sh[0][0] = 2.0f;
    volume.Probe(volume.GetCascadeToroidalProbeIndex(0, c010)).sh[0][0] = 3.0f;
    volume.Probe(volume.GetCascadeToroidalProbeIndex(0, c001)).sh[0][0] = 4.0f;

    const float unoriented[3] = { 0.0f, 0.0f, 0.0f };
    const float centre[3] = { 0.5f, 0.5f, 0.5f };
    const float betweenX[3] = { 1.0f, 0.5f, 0.5f };
    float colour[3];

    CHECK(volume.SampleIrradiance(centre, unoriented, colour), "the centre sample must resolve");
    CHECK(NearlyEqual(colour[0], 0.886227f), "the centre must read cell (0,0,0)");

    CHECK(volume.SampleIrradiance(betweenX, unoriented, colour), "the halfway sample must resolve");
    CHECK(NearlyEqual(colour[0], 0.5f * 0.886227f + 0.5f * 1.772454f),
          "the halfway x sample must blend cells (0,0,0) and (1,0,0)");

    const float betweenY[3] = { 0.5f, 1.0f, 0.5f };
    const float betweenZ[3] = { 0.5f, 0.5f, 1.0f };

    CHECK(volume.SampleIrradiance(betweenY, unoriented, colour), "the y sample must resolve");
    CHECK(NearlyEqual(colour[0], 0.5f * 0.886227f + 0.5f * 2.658681f),
          "the halfway y sample must blend cells (0,0,0) and (0,1,0)");

    CHECK(volume.SampleIrradiance(betweenZ, unoriented, colour), "the z sample must resolve");
    CHECK(NearlyEqual(colour[0], 0.5f * 0.886227f + 0.5f * 3.544908f),
          "the halfway z sample must blend cells (0,0,0) and (0,0,1)");
}

void TestTagMismatchAndCascadeFallback()
{
    qray::LightVolume volume;
    const float origin[3] = { 0.0f, 0.0f, 0.0f };
    volume.SetCameraOrigin(origin);
    FillCascadeMeta(volume, 1, 2.0f);

    const float samplePos[3] = { 0.5f, 0.5f, 0.5f };
    const float unoriented[3] = { 0.0f, 0.0f, 0.0f };
    float rgb[3] = {};

    const int32_t staleCell[3] = { 99, 99, 99 };
    const int32_t zeroCell[3] = { 0, 0, 0 };
    const uint32_t slot = volume.GetCascadeToroidalProbeIndex(0, zeroCell);
    volume.Probe(slot).sh[0][0] = 100.0f;
    qray::LightVolume::SetProbeMeta(
        volume.Probe(slot), 1.0f, 0.0f, 0.0f, qray::LightVolume::PackCellTag(0, staleCell));

    CHECK(volume.SampleIrradiance(samplePos, unoriented, rgb),
          "stale tag in cascade 0 must fall back to cascade 1");
    CHECK(NearlyEqual(rgb[0], 1.772454f), "fallback must return cascade 1 irradiance without cascade 0 leak");

    FillCascadeMeta(volume, 0, 5.0f);
    CHECK(volume.SampleIrradiance(samplePos, unoriented, rgb), "fresh cascade 0 tags must resolve");
    CHECK(NearlyEqual(rgb[0], 5.0f * 0.886227f), "fresh cascade 0 probes must take precedence");
}

void TestInvalidProbeExclusion()
{
    qray::LightVolume volume;
    const float origin[3] = { 0.0f, 0.0f, 0.0f };
    volume.SetCameraOrigin(origin);
    FillCascadeMeta(volume, 0, 1.0f, 1.0f);

    const int32_t invalidCell[3] = { 1, 0, 0 };
    const uint32_t invalidIdx = volume.GetCascadeToroidalProbeIndex(0, invalidCell);
    qray::LightVolumeProbe &invalidProbe = volume.Probe(invalidIdx);
    invalidProbe.sh[0][0] = 500.0f;
    qray::LightVolume::SetProbeMeta(
        invalidProbe, 0.0f, 0.0f, 0.0f, qray::LightVolume::PackCellTag(0, invalidCell));

    const float samplePos[3] = { 1.0f, 0.5f, 0.5f };
    const float unoriented[3] = { 0.0f, 0.0f, 0.0f };
    float rgb[3] = {};
    CHECK(volume.SampleIrradiance(samplePos, unoriented, rgb), "remaining valid corners must resolve");
    CHECK(NearlyEqual(rgb[0], 0.886227f), "invalid validity==0 probe must not leak");
}

void TestNormalSideRejection()
{
    qray::LightVolume volume;
    const float origin[3] = { 0.0f, 0.0f, 0.0f };
    volume.SetCameraOrigin(origin);

    const int32_t behindCell[3] = { 0, 0, 0 };
    const int32_t frontCell[3] = { 1, 0, 0 };
    const uint32_t behindIdx = volume.GetCascadeToroidalProbeIndex(0, behindCell);
    const uint32_t frontIdx = volume.GetCascadeToroidalProbeIndex(0, frontCell);
    volume.Probe(behindIdx).sh[0][0] = 200.0f;
    qray::LightVolume::SetProbeMeta(
        volume.Probe(behindIdx), 1.0f, 0.0f, 0.0f, qray::LightVolume::PackCellTag(0, behindCell));
    volume.Probe(frontIdx).sh[0][0] = 1.0f;
    qray::LightVolume::SetProbeMeta(
        volume.Probe(frontIdx), 1.0f, 0.0f, 0.0f, qray::LightVolume::PackCellTag(0, frontCell));

    const float pos[3] = { 0.9f, 0.5f, 0.5f };
    const float normal[3] = { 1.0f, 0.0f, 0.0f };
    float rgb[3] = {};
    CHECK(volume.SampleIrradiance(pos, normal, rgb), "front probe must satisfy oriented query");
    CHECK(NearlyEqual(rgb[0], 0.886227f), "probe behind wall normal must receive zero weight");
}

void TestChebyshevOcclusion()
{
    qray::LightVolume volume;
    const float origin[3] = { 0.0f, 0.0f, 0.0f };
    volume.SetCameraOrigin(origin);

    const int32_t occludedCell[3] = { 0, 0, 0 };
    const int32_t clearCell[3] = { 1, 0, 0 };
    const uint32_t occludedIdx = volume.GetCascadeToroidalProbeIndex(0, occludedCell);
    const uint32_t clearIdx = volume.GetCascadeToroidalProbeIndex(0, clearCell);

    // Distance to occluded probe at (0.5, 0.5, 0.5) from (1.0, 0.5, 0.5) is 0.5 m.
    // Set meanDist = 0.05 m (wall very close to probe) -> strong Chebyshev occlusion.
    volume.Probe(occludedIdx).sh[0][0] = 100.0f;
    qray::LightVolume::SetProbeMeta(
        volume.Probe(occludedIdx), 1.0f, 0.05f, 0.0025f, qray::LightVolume::PackCellTag(0, occludedCell));

    volume.Probe(clearIdx).sh[0][0] = 1.0f;
    qray::LightVolume::SetProbeMeta(
        volume.Probe(clearIdx), 1.0f, 4.0f, 16.0f, qray::LightVolume::PackCellTag(0, clearCell));

    const float pos[3] = { 1.0f, 0.5f, 0.5f };
    const float unoriented[3] = { 0.0f, 0.0f, 0.0f };
    float rgb[3] = {};
    CHECK(volume.SampleIrradiance(pos, unoriented, rgb), "unoccluded corner must resolve");
    CHECK(rgb[0] < 1.2f * 0.886227f, "Chebyshev test must strongly attenuate occluded bright probe");
}

void TestShConstantEnvironment()
{
    const float directions[6][3] =
    {
        {  1.0f,  0.0f,  0.0f },
        { -1.0f,  0.0f,  0.0f },
        {  0.0f,  1.0f,  0.0f },
        {  0.0f, -1.0f,  0.0f },
        {  0.0f,  0.0f,  1.0f },
        {  0.0f,  0.0f, -1.0f },
    };
    const float radiance[3] = { 1.0f, 2.0f, 3.0f };

    float sh[4][3] = {};
    for (const float *direction : directions)
    {
        qray::LightVolume::AccumulateRadiance(direction, radiance, sh);
    }

    qray::LightVolume::NormalizeSh(sh, 6);

    const float normal[3] = { 0.0f, 0.0f, 1.0f };
    float irradiance[3];
    qray::LightVolume::EvaluateIrradiance(sh, normal, irradiance);

    CHECK(NearlyEqual(irradiance[0], 3.14159265f * 1.0f), "constant red radiance must give pi * red");
    CHECK(NearlyEqual(irradiance[1], 3.14159265f * 2.0f), "constant green radiance must give pi * green");
    CHECK(NearlyEqual(irradiance[2], 3.14159265f * 3.0f), "constant blue radiance must give pi * blue");

    const float otherNormal[3] = { -1.0f, 0.0f, 0.0f };
    qray::LightVolume::EvaluateIrradiance(sh, otherNormal, irradiance);
    CHECK(NearlyEqual(irradiance[0], 3.14159265f * 1.0f), "a constant environment must be direction independent");
}

void TestShDirectionalLobe()
{
    float sh[4][3] = {};
    const float direction[3] = { 0.0f, 0.0f, 1.0f };
    const float radiance[3] = { 1.0f, 1.0f, 1.0f };

    qray::LightVolume::AccumulateRadiance(direction, radiance, sh);
    qray::LightVolume::NormalizeSh(sh, 1);

    const float up[3] = { 0.0f, 0.0f, 1.0f };
    const float down[3] = { 0.0f, 0.0f, -1.0f };
    float upIrradiance[3];
    float downIrradiance[3];

    qray::LightVolume::EvaluateIrradiance(sh, up, upIrradiance);
    qray::LightVolume::EvaluateIrradiance(sh, down, downIrradiance);

    CHECK(upIrradiance[0] > downIrradiance[0], "the lobe must favour its own direction");
    CHECK(upIrradiance[0] > 0.0f, "the lobe must be positive along its direction");
    CHECK(NearlyEqual(downIrradiance[0], 0.0f) && downIrradiance[0] >= 0.0f,
          "negative opposite-hemisphere SH ringing must be clamped to zero");
}

void TestShZeroSamples()
{
    float sh[4][3];
    for (auto &band : sh)
    {
        for (float &channel : band)
        {
            channel = 5.0f;
        }
    }

    qray::LightVolume::NormalizeSh(sh, 0);
    for (const auto &band : sh)
    {
        for (float channel : band)
        {
            CHECK(channel == 0.0f, "zero samples must clear the coefficients");
        }
    }
}

void TestUpdateSchedule()
{
    qray::LightVolume volume;
    uint32_t cascade = 0;
    int32_t local = 0;

    volume.GetUpdateSchedule(0, cascade, local);
    CHECK(cascade == 0u && local == -1, "frame 0 must update cascade 0 and no local volume");

    volume.GetUpdateSchedule(7, cascade, local);
    CHECK(cascade == 1u && local == -1, "the cascade must wrap modulo six");

    const float localTwo[3] = { 100.0f, 0.0f, 0.0f };
    const float localFive[3] = { 500.0f, 0.0f, 0.0f };
    volume.SetLocalVolume(2, localTwo, 100.0f, true);
    volume.SetLocalVolume(5, localFive, 100.0f, true);

    volume.GetUpdateSchedule(0, cascade, local);
    CHECK(cascade == 0u && local == 2, "frame 0 must pick the first active local volume");

    volume.GetUpdateSchedule(1, cascade, local);
    CHECK(cascade == 1u && local == 5, "frame 1 must pick the second active local volume");

    volume.GetUpdateSchedule(2, cascade, local);
    CHECK(cascade == 2u && local == 2, "the local schedule must wrap independently");

    volume.GetUpdateSchedule(7, cascade, local);
    CHECK(cascade == 1u && local == 5, "frame 7 must wrap both schedules");
}

void TestCascadeFallbackCap()
{
    qray::LightVolume volume;
    const float origin[3] = { 0.0f, 0.0f, 0.0f };
    volume.SetCameraOrigin(origin);
    // Leave cascades 0 and 1 empty/stale while populating cascade 2 (4 m cells).
    FillCascadeMeta(volume, 2, 3.0f);

    const float samplePos[3] = { 0.5f, 0.5f, 0.5f };
    const float unoriented[3] = { 0.0f, 0.0f, 0.0f };
    float rgb[3] = {};
    CHECK(!volume.SampleIrradiance(samplePos, unoriented, rgb),
          "cascade lookup must stop after cascade first+1 instead of leaking coarse cascades");
}

void TestTinyWeightSumRejection()
{
    qray::LightVolume volume;
    const float origin[3] = { 0.0f, 0.0f, 0.0f };
    volume.SetCameraOrigin(origin);

    const int32_t cornerCell[3] = { 0, 0, 0 };
    const uint32_t cornerIdx = volume.GetCascadeToroidalProbeIndex(0, cornerCell);
    volume.Probe(cornerIdx).sh[0][0] = 50.0f;
    qray::LightVolume::SetProbeMeta(
        volume.Probe(cornerIdx), 1.0f, 0.0f, 0.0f, qray::LightVolume::PackCellTag(0, cornerCell));

    // Only corner (0,0,0) has a valid tag; its trilinear weight is 0.02^3, below 0.05.
    const float samplePos[3] = { 1.48f, 1.48f, 1.48f };
    const float unoriented[3] = { 0.0f, 0.0f, 0.0f };
    float rgb[3] = {};
    CHECK(!volume.SampleIrradiance(samplePos, unoriented, rgb),
          "weight sums at or below 0.05 must be rejected instead of amplified");
}

void TestProbeAccess()
{
    qray::LightVolume volume;
    const uint32_t last = qray::LightVolume::kProbeCount - 1;

    volume.Probe(last).sh[3][2] = 7.0f;
    CHECK(NearlyEqual(volume.Probe(last).sh[3][2], 7.0f), "the last probe must be writable");

    float position[3];
    float cellSize = 0.0f;
    CHECK(!volume.GetProbePosition(qray::LightVolume::kProbeCount, position, cellSize),
          "a probe past the storage must be rejected");
}

void TestLocalBoundaryEpsilonAndNonNegativeSample()
{
    qray::LightVolume volume;
    const float origin[3] = { 0.0f, 0.0f, 0.0f };
    const float localOrigin[3] = { 2.0f, 0.0f, 0.0f };
    volume.SetCameraOrigin(origin);
    volume.SetLocalVolume(0, localOrigin, 4.0f, true);

    const float insideEps[3] = { 4.00005f, 0.0f, 0.0f };
    const float outsideEps[3] = { 4.0002f, 0.0f, 0.0f };
    CHECK(volume.FindLocalVolume(insideEps) == 0,
          "local volume boundary must include points within +1e-4 epsilon");
    CHECK(volume.FindLocalVolume(outsideEps) == -1,
          "local volume boundary must reject points beyond +1e-4 epsilon");

    float sh[4][3] = {};
    const float direction[3] = { 0.0f, 0.0f, 1.0f };
    const float radiance[3] = { 2.0f, 2.0f, 2.0f };
    qray::LightVolume::AccumulateRadiance(direction, radiance, sh);
    qray::LightVolume::NormalizeSh(sh, 1u);

    for (uint32_t z = 0; z < qray::LightVolume::kLocalDim; z++)
    {
        for (uint32_t y = 0; y < qray::LightVolume::kLocalDim; y++)
        {
            for (uint32_t x = 0; x < qray::LightVolume::kLocalDim; x++)
            {
                const int32_t cell[3] = { int32_t(x), int32_t(y), int32_t(z) };
                qray::LightVolumeProbe &probe = volume.Probe(volume.GetLocalProbeIndex(0, x, y, z));
                for (uint32_t b = 0; b < 4; b++)
                {
                    for (uint32_t c = 0; c < 3; c++)
                    {
                        probe.sh[b][c] = sh[b][c];
                    }
                }
                qray::LightVolume::SetProbeMeta(
                    probe, 1.0f, 0.0f, 0.0f,
                    qray::LightVolume::PackCellTag(qray::LightVolume::kCascades, cell));
            }
        }
    }

    const float down[3] = { 0.0f, 0.0f, -1.0f };
    float rgb[3] = { -1.0f, -1.0f, -1.0f };
    CHECK(volume.SampleIrradiance(localOrigin, down, rgb), "local sample must resolve");
    CHECK(rgb[0] >= 0.0f && rgb[1] >= 0.0f && rgb[2] >= 0.0f,
          "sampled irradiance must never be negative");
}

void TestOctahedralEncodingAndBorders()
{
    const float dirs[6][3] = {
        { 1.0f, 0.0f, 0.0f },
        { -1.0f, 0.0f, 0.0f },
        { 0.0f, 1.0f, 0.0f },
        { 0.0f, 0.0f, 1.0f },
        { 0.0f, 0.0f, -1.0f },
        { 0.35f, -0.60f, 0.719f },
    };

    for (const float *dir : dirs)
    {
        const float len = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
        const float unit[3] = { dir[0] / len, dir[1] / len, dir[2] / len };
        float uv[2] = {};
        float decoded[3] = {};
        qray::LightVolume::EncodeOctahedral(unit, uv);
        qray::LightVolume::DecodeOctahedral(uv, decoded);
        const float err = std::fabs(unit[0] - decoded[0]) + std::fabs(unit[1] - decoded[1]) +
                          std::fabs(unit[2] - decoded[2]);
        CHECK(err < 1e-4f, "octahedral encode/decode round-trip must preserve unit direction");
    }

    uint32_t tx = 0u;
    uint32_t ty = 0u;
    qray::LightVolume::GetProbeAtlasTileOrigin(258u, tx, ty);
    CHECK(tx == 20u && ty == 10u, "atlas tile origin maps probeIndex into 256-column 10x10 tiles");

    struct BorderExpectation
    {
        uint32_t lx;
        uint32_t ly;
        uint32_t ix;
        uint32_t iy;
    };
    const BorderExpectation expected[] = {
        { 0u, 0u, 8u, 8u },
        { 9u, 0u, 1u, 8u },
        { 0u, 9u, 8u, 1u },
        { 9u, 9u, 1u, 1u },
        { 0u, 2u, 1u, 7u },
        { 9u, 2u, 8u, 7u },
        { 3u, 0u, 6u, 1u },
        { 3u, 9u, 6u, 8u },
        { 4u, 5u, 4u, 5u },
    };
    for (const BorderExpectation &e : expected)
    {
        uint32_t ix = 0u;
        uint32_t iy = 0u;
        qray::LightVolume::MapOctaBorderTexel(e.lx, e.ly, ix, iy);
        CHECK(ix == e.ix && iy == e.iy, "10x10 octahedral border mapping matches mirrored wrap");
    }
}

void TestOctahedralRgb9E5Sampling()
{
    uint32_t tile[qray::LightVolume::kOctaTileStride * qray::LightVolume::kOctaTileStride] = {};
    for (uint32_t y = 0u; y < qray::LightVolume::kOctaTileStride; y++)
    {
        for (uint32_t x = 0u; x < qray::LightVolume::kOctaTileStride; x++)
        {
            const float color[3] = { 1.5f, 0.75f, 0.25f };
            tile[y * qray::LightVolume::kOctaTileStride + x] = qray::RadianceCache::EncodeRgb9E5(color);
        }
    }

    const float dir[3] = { 0.0f, 0.0f, 1.0f };
    float out[3] = {};
    qray::LightVolume::SampleOctahedralTileRgb9E5(tile, dir, out);
    CHECK(std::fabs(out[0] - 1.5f) < 0.01f && std::fabs(out[1] - 0.75f) < 0.01f &&
              std::fabs(out[2] - 0.25f) < 0.01f,
          "uniform RGB9E5 octahedral tile must reconstruct irradiance accurately");
}

void FillLocalUniformSh0(qray::LightVolume &volume, uint32_t localIdx, float sh0)
{
    for (uint32_t z = 0u; z < qray::LightVolume::kLocalDim; z++)
    {
        for (uint32_t y = 0u; y < qray::LightVolume::kLocalDim; y++)
        {
            for (uint32_t x = 0u; x < qray::LightVolume::kLocalDim; x++)
            {
                const int32_t coord[3] = { int32_t(x), int32_t(y), int32_t(z) };
                const uint32_t tag = qray::LightVolume::PackCellTag(
                    qray::LightVolume::kCascades + localIdx, coord);
                qray::LightVolumeProbe &p = volume.Probe(volume.GetLocalProbeIndex(localIdx, x, y, z));
                p = {};
                p.sh[0][0] = sh0;
                p.sh[0][1] = sh0 * 0.5f;
                p.sh[0][2] = sh0 * 0.25f;
                qray::LightVolume::SetProbeMeta(p, 1.0f, 40.0f, 1600.0f, tag);
            }
        }
    }
}

void TestNonUniformLocalVolumeBox()
{
    qray::LightVolume volume;
    const float origin[3] = { 10.0f, -5.0f, 2.0f };
    const float halfExtents[3] = { 24.0f, 6.0f, 4.0f };
    volume.SetLocalVolumeBox(0u, origin, halfExtents, true);
    FillLocalUniformSh0(volume, 0u, 2.0f);

    const float insideCorridor[3] = { 30.0f, -1.0f, 3.7f };
    const float outsideNarrowY[3] = { 30.0f, 3.0f, 3.7f };
    CHECK(volume.FindLocalVolume(insideCorridor) == 0,
          "elongated X corridor point inside halfExtents must match local volume 0");
    CHECK(volume.FindLocalVolume(outsideNarrowY) == -1,
          "point outside narrow Y halfExtent must be rejected even when within X halfExtent");

    float cornerMin[3] = {};
    float cornerMax[3] = {};
    float cellSize = 0.0f;
    CHECK(volume.GetProbePosition(volume.GetLocalProbeIndex(0u, 0u, 0u, 0u), cornerMin, cellSize),
          "local volume min corner probe must resolve");
    CHECK(volume.GetProbePosition(volume.GetLocalProbeIndex(0u, 9u, 9u, 9u), cornerMax, cellSize),
          "local volume max corner probe must resolve");
    CHECK(NearlyEqual(cornerMin[0], origin[0] - 0.9f * halfExtents[0]) &&
              NearlyEqual(cornerMax[0], origin[0] + 0.9f * halfExtents[0]) &&
              NearlyEqual(cornerMax[1], origin[1] + 0.9f * halfExtents[1]) &&
              NearlyEqual(cornerMax[2], origin[2] + 0.9f * halfExtents[2]),
          "non-uniform local volume cell-centered corners must span origin +- 0.9*halfExtents");

    const float normal[3] = { 0.0f, 0.0f, 1.0f };
    float rgb[3] = {};
    CHECK(volume.SampleIrradiance(insideCorridor, normal, rgb) && rgb[0] > rgb[1] && rgb[1] > rgb[2],
          "non-uniform local volume trilinear SH lookup must sample inside elongated axis");
}

void TestAutoGenerateRoomClustersAndBoundsFallback()
{
    QrFloat3D clusterMins[6] = {};
    QrFloat3D clusterMaxs[6] = {};
    uint8_t flags[6] = {};
    // 0: reserved solid cluster; 1 & 2: touching room halves; 3: liquid; 4: solid; 5: separate room.
    clusterMins[1] = { { 0.0f, 0.0f, 0.0f } };
    clusterMaxs[1] = { { 320.0f, 320.0f, 240.0f } };
    clusterMins[2] = { { 320.0f, 0.0f, 0.0f } };
    clusterMaxs[2] = { { 640.0f, 320.0f, 240.0f } };
    clusterMins[3] = { { 0.0f, 0.0f, -240.0f } };
    clusterMaxs[3] = { { 640.0f, 320.0f, 0.0f } };
    flags[3] = QR_WORLD_CLUSTER_LIQUID_BIT;
    clusterMins[4] = { { -500.0f, -500.0f, -500.0f } };
    clusterMaxs[4] = { { -100.0f, -100.0f, -100.0f } };
    flags[4] = QR_WORLD_CLUSTER_SOLID_BIT;
    clusterMins[5] = { { 1200.0f, 0.0f, 0.0f } };
    clusterMaxs[5] = { { 1680.0f, 400.0f, 280.0f } };

    QrLocalLightVolumeGenInfo info = {};
    info.numClusters = 6u;
    info.pClusterMins = clusterMins;
    info.pClusterMaxs = clusterMaxs;
    info.pClusterFlags = flags;
    info.unitsPerMeter = 40.0f;
    info.maxVolumes = 2u;

    QrLightVolumeLocal generated[4] = {};
    uint32_t count = 0u;
    CHECK(qrGenerateLocalLightVolumes(&info, generated, &count) == QR_SUCCESS,
          "qrGenerateLocalLightVolumes must succeed on valid cluster table");
    CHECK(count == 2u, "touching room clusters must merge while solid/liquid clusters are excluded");
    CHECK(generated[0].origin.data[2] > 0.0f && generated[1].origin.data[2] > 0.0f,
          "generated volumes must exclude Z<0 liquid and solid clusters");

    QrLocalLightVolumeGenInfo unvised = {};
    unvised.numClusters = 0u;
    unvised.hasSceneBounds = QR_TRUE;
    unvised.sceneBoundsMin = { { -800.0f, -400.0f, 0.0f } };
    unvised.sceneBoundsMax = { { 800.0f, 400.0f, 320.0f } };
    unvised.unitsPerMeter = 40.0f;
    unvised.maxVolumes = 8u;
    QrLightVolumeLocal fallbackVols[8] = {};
    uint32_t fallbackCount = 0u;
    CHECK(qrGenerateLocalLightVolumes(&unvised, fallbackVols, &fallbackCount) == QR_SUCCESS &&
              fallbackCount > 0u && fallbackCount <= 8u,
          "un-vised/OBJ sceneBounds fallback must generate non-empty AABB local volumes");
}

void TestActiveLocalSlotStreaming32()
{
    qray::LightVolume volume;
    for (uint32_t i = 0u; i < 60u; i++)
    {
        const float origin[3] = { float(i) * 10.0f, 0.0f, 0.0f };
        const float halfExt[3] = { 4.5f, 4.5f, 3.0f };
        volume.SetLocalVolumeBox(i, origin, halfExt, true);
    }

    int32_t prevSlots[qray::LightVolume::kMaxActiveLocalSlots];
    int32_t nextSlots[qray::LightVolume::kMaxActiveLocalSlots];
    for (uint32_t s = 0u; s < qray::LightVolume::kMaxActiveLocalSlots; s++)
    {
        prevSlots[s] = -1;
    }

    const float viewA[3] = { 200.0f, 0.0f, 0.0f };
    const uint32_t countA = volume.SelectActiveLocalSlots(
        viewA, qray::LightVolume::kMaxActiveLocalSlots, prevSlots, prevSlots);
    CHECK(countA == qray::LightVolume::kMaxActiveLocalSlots,
          "60 authored local volumes must cap active GPU slots at 32");

    const float viewB[3] = { 212.0f, 0.0f, 0.0f };
    const uint32_t countB = volume.SelectActiveLocalSlots(
        viewB, qray::LightVolume::kMaxActiveLocalSlots, prevSlots, nextSlots);
    CHECK(countB == qray::LightVolume::kMaxActiveLocalSlots,
          "camera advance along corridor must keep 32 active slots");

    uint32_t retainedInPlace = 0u;
    for (uint32_t s = 0u; s < qray::LightVolume::kMaxActiveLocalSlots; s++)
    {
        if (prevSlots[s] >= 0 && prevSlots[s] == nextSlots[s])
        {
            retainedInPlace++;
        }
    }
    CHECK(retainedInPlace >= 28u,
          "sticky slot assignment must keep overlapping active volumes in their existing GPU slots");
}

} // namespace

int main()
{
    TestDefaults();
    TestCameraSnap();
    TestCascadeSelection();
    TestProbePositions();
    TestTrilinearWeights();
    TestLocalVolume();
    TestLocalProbeIndex();
    TestLocalPreference();
    TestProbeCornerMapping();
    TestTagMismatchAndCascadeFallback();
    TestInvalidProbeExclusion();
    TestNormalSideRejection();
    TestChebyshevOcclusion();
    TestShConstantEnvironment();
    TestShDirectionalLobe();
    TestShZeroSamples();
    TestUpdateSchedule();
    TestCascadeFallbackCap();
    TestTinyWeightSumRejection();
    TestProbeAccess();
    TestLocalBoundaryEpsilonAndNonNegativeSample();
    TestOctahedralEncodingAndBorders();
    TestOctahedralRgb9E5Sampling();
    TestNonUniformLocalVolumeBox();
    TestAutoGenerateRoomClustersAndBoundsFallback();
    TestActiveLocalSlotStreaming32();

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
