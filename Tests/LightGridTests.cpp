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

#include "LightGrid.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace qray
{

uint32_t ComputeLightGridFrameSeed(uint64_t contentHash, uint32_t frameId);
bool LightGridNeedsSourcesCopy(bool deviceHashValid, uint64_t deviceHash, uint64_t contentHash);
bool LightGridNeedsHeaderCopy(bool sourcesCopyNeeded, bool deviceSeedValid, uint32_t deviceSeed, uint32_t gridSeed);

} // namespace qray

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

qray::LightGridSource MakeSource(uint64_t uid, float x, float y, float z, float reach = 2.5f)
{
    qray::LightGridSource source{};
    source.uid = uid;
    source.origin[0] = x;
    source.origin[1] = y;
    source.origin[2] = z;
    source.reach = reach;
    source.radius = 0.0f;
    source.power = 1.0f;
    return source;
}

uint32_t CenterCell(uint32_t cascade)
{
    const uint32_t local = (8u * 16u + 8u) * 16u + 8u;
    return cascade * qray::LightGrid::kCellsPerCascade + local;
}

std::vector<uint64_t> ReadList(const qray::LightGrid &grid, uint32_t cell)
{
    std::vector<uint64_t> uids(qray::LightGrid::kMaxFastPerCell);
    uint32_t              count = 0;

    grid.GetCellList(cell, uids.data(), uint32_t(uids.size()), &count);
    uids.resize(count);
    return uids;
}

void TestEmptyBuild()
{
    qray::LightGrid grid;
    const float    camera[3] = { 0.0f, 0.0f, 0.0f };

    grid.Build(nullptr, 0, camera);

    const QrLightGridStats &stats = grid.GetStats();

    CHECK(!grid.IsValid(), "an empty source set must not produce a grid");
    CHECK(stats.enabled == 0, "an empty grid must report disabled");
    CHECK(stats.cells == qray::LightGrid::kCells, "the empty grid must still describe its cell count");
}

void TestCenteredLight()
{
    qray::LightGrid grid;
    const float    camera[3] = { 0.0f, 0.0f, 0.0f };
    const qray::LightGridSource source = MakeSource(7, 0.0f, 0.0f, 0.0f, 2.5f);

    grid.Build(&source, 1, camera);

    CHECK(grid.IsValid(), "one source must build a valid grid");

    const QrLightGridStats &stats = grid.GetStats();

    CHECK(stats.enabled == 1, "the built grid must report enabled");
    CHECK(stats.sources == 1, "the grid must report its source count");
    CHECK(stats.occupiedCells > 0, "a light with reach must occupy cells");
    CHECK(std::fabs(stats.cellSize[0] - 2.0f) < 1e-5f, "cascade 0 must use 2.0 m cells");
    CHECK(std::fabs(stats.origin[0].data[0] + 16.0f) < 1e-5f &&
              std::fabs(stats.origin[0].data[1] + 16.0f) < 1e-5f &&
              std::fabs(stats.origin[0].data[2] + 16.0f) < 1e-5f,
          "cascade 0 origin at zero must be (-16, -16, -16) m");

    const uint32_t cell = CenterCell(0);
    const std::vector<uint64_t> list = ReadList(grid, cell);

    CHECK(std::find(list.begin(), list.end(), uint64_t(7)) != list.end(),
          "the light must be in the cascade-0 cell that contains its origin");

    const std::vector<uint64_t> coarse = ReadList(grid, CenterCell(1));

    CHECK(std::find(coarse.begin(), coarse.end(), uint64_t(7)) != coarse.end(),
          "the light must be in the cascade-1 cell that contains its origin");

    const float snappedCamera[3] = { 17.5f, -17.5f, 15.9f };
    grid.Build(&source, 1, snappedCamera);
    const QrLightGridStats &snappedStats = grid.GetStats();
    CHECK(std::fabs(snappedStats.origin[0].data[0] - 0.0f) < 1e-5f,
          "viewOrigin.x 17.5 m rounds to 16 m (origin 0 m)");
    CHECK(std::fabs(snappedStats.origin[0].data[1] + 32.0f) < 1e-5f,
          "viewOrigin.y -17.5 m rounds to -16 m (origin -32 m)");
    CHECK(std::fabs(snappedStats.origin[0].data[2] - 0.0f) < 1e-5f,
          "viewOrigin.z 15.9 m rounds to 16 m (origin 0 m)");
}

void TestRoundToNearestSnapMargin()
{
    qray::LightGrid grid;
    const qray::LightGridSource source = MakeSource(1, 0.0f, 0.0f, 0.0f, 2.5f);
    const float testCoords[6] = { -17.5f, -8.1f, -7.9f, 7.9f, 8.1f, 15.9f };

    for (float coord : testCoords)
    {
        const float camera[3] = { coord, coord, coord };
        grid.Build(&source, 1, camera);
        const QrLightGridStats &stats = grid.GetStats();
        const float minBound = stats.origin[0].data[0];
        const float maxBound = minBound + stats.cellSize[0] * float(qray::LightGrid::kDim);
        const float forwardMargin = maxBound - coord;
        const float backwardMargin = coord - minBound;

        CHECK(forwardMargin >= 8.0f - 1e-4f && backwardMargin >= 8.0f - 1e-4f,
              "round-to-nearest snap must preserve >= 8 m Cascade-0 margin on both sides (coord=%.2f)", coord);
    }
}

void TestZeroPowerParityWithGpu()
{
    qray::LightGrid grid;
    const float     camera[3] = { 0.0f, 0.0f, 0.0f };

    qray::LightGridSource nearZeroPower = MakeSource(101, 1.0f, 1.0f, 1.0f, 8.0f);
    nearZeroPower.power = 0.0f;

    qray::LightGridSource farNegPower = MakeSource(202, 5.0f, 1.0f, 1.0f, 8.0f);
    farNegPower.power = -3.0f;

    const qray::LightGridSource sources[2] = { farNegPower, nearZeroPower };
    grid.Build(sources, 2u, camera);

    const std::vector<uint64_t> list = ReadList(grid, CenterCell(0));
    CHECK(list.size() == 2u && list[0] == 101u && list[1] == 202u,
          "non-positive power lights must fall back to weight 1.0 like GPU so closer light ranks first");
}

void TestFastTailCapacity()
{
    qray::LightGrid grid;
    const float    camera[3] = { 0.0f, 0.0f, 0.0f };
    std::vector<qray::LightGridSource> sources;

    for (uint32_t i = 0; i < 300; i++)
    {
        sources.push_back(MakeSource(uint64_t(i) + 1, 0.0f, 0.0f, 0.0f, 2.5f));
    }

    grid.Build(sources.data(), uint32_t(sources.size()), camera);

    CHECK(grid.IsValid(), "the capacity test must build a valid grid");
    CHECK(qray::LightGrid::kMaxFastPerCell == 128u, "fast list capacity per cell must be 128");

    const uint32_t cell = CenterCell(0);
    const std::vector<uint64_t> list = ReadList(grid, cell);

    CHECK(list.size() == qray::LightGrid::kMaxFastPerCell, "the cell list must hold 128 fast entries");
    CHECK(grid.GetStats().fastEntries > 0, "the grid must report its stored id count");
    CHECK(grid.GetStats().tailDropped == 0, "overflow candidates must enter the tail reservoir without drops");
    CHECK(grid.GetStats().cellsWithTail > 0 && grid.GetStats().tailEntries == grid.GetStats().cellsWithTail,
          "overflowed cells must report streaming tail reservoirs");

    QrLightGridTailEntry tailEntry = {};
    float                beta = 0.0f;
    uint32_t             tailCount = 0;
    grid.GetCellTail(cell, &tailEntry, &beta, 1u, &tailCount);

    CHECK(tailCount == 1u, "an overflowed cell must report one streaming tail sample");
    CHECK(tailEntry.uniqueId > 128u && tailEntry.uniqueId <= 300u,
          "the tail reservoir must pick among overflow candidates");
    CHECK(tailEntry.prob > 0.0f && tailEntry.prob <= 1.0f, "the tail probability must stay in (0, 1]");
    CHECK(tailEntry.marginal > 0.0f, "the tail weight sum must be positive");
    CHECK(beta >= qray::LightGrid::kMinTailBeta && beta <= qray::LightGrid::kMaxTailBeta,
          "tail beta must stay clamped in [0.05, 0.50]");
}

void TestNoOverlapWhenOutOfCascade()
{
    qray::LightGrid grid;
    const float    camera[3] = { 0.0f, 0.0f, 0.0f };
    const qray::LightGridSource source = MakeSource(99, 10000.0f, 10000.0f, 10000.0f, 1.0f);

    grid.Build(&source, 1, camera);

    CHECK(grid.IsValid(), "a source outside the cascades must still build a grid");
    CHECK(grid.GetStats().occupiedCells == 0, "a source outside the cascades must occupy no cell");
}

void TestDeterminism()
{
    qray::LightGrid grid;
    const float    camera[3] = { 0.0f, 0.0f, 0.0f };
    std::vector<qray::LightGridSource> sources;

    for (uint32_t i = 0; i < 200; i++)
    {
        sources.push_back(MakeSource(uint64_t(i) + 1, float(i % 16) * 0.1f - 0.8f,
                                     float(i % 8) * 0.1f - 0.4f, 0.0f, 5.0f));
    }

    grid.Build(sources.data(), uint32_t(sources.size()), camera);

    const uint32_t cell = CenterCell(0);
    const std::vector<uint64_t> first = ReadList(grid, cell);
    QrLightGridTailEntry firstTail = {};
    uint32_t firstTailCount = 0;
    grid.GetCellTail(cell, &firstTail, nullptr, 1u, &firstTailCount);

    grid.Build(sources.data(), uint32_t(sources.size()), camera);

    const std::vector<uint64_t> second = ReadList(grid, cell);
    QrLightGridTailEntry secondTail = {};
    uint32_t secondTailCount = 0;
    grid.GetCellTail(cell, &secondTail, nullptr, 1u, &secondTailCount);

    CHECK(first == second, "two builds from the same inputs must produce the same fast list");
    CHECK(firstTailCount == secondTailCount && firstTail.uniqueId == secondTail.uniqueId,
          "two builds from the same inputs must produce the same tail reservoir");
}

void TestInCellWeakLightDoesNotDominateBrightRoomLight()
{
    qray::LightGrid grid;
    const float     camera[3] = { 0.0f, 0.0f, 0.0f };

    qray::LightGridSource weakInCell{};
    weakInCell.uid = 10;
    weakInCell.origin[0] = 1.0f;
    weakInCell.origin[1] = 1.0f;
    weakInCell.origin[2] = 1.0f;
    weakInCell.reach = 4.0f;
    weakInCell.radius = 0.025f;
    weakInCell.power = 0.002f;

    qray::LightGridSource brightRoomLight{};
    brightRoomLight.uid = 20;
    brightRoomLight.origin[0] = 1.0f;
    brightRoomLight.origin[1] = 1.0f;
    brightRoomLight.origin[2] = 4.5f;
    brightRoomLight.reach = 20.0f;
    brightRoomLight.radius = 0.25f;
    brightRoomLight.power = 15.0f;

    const qray::LightGridSource sources[2] = { weakInCell, brightRoomLight };
    grid.Build(sources, 2u, camera);

    const std::vector<uint64_t> list = ReadList(grid, CenterCell(0));
    CHECK(list.size() == 2u, "both weak in-cell and bright room light must appear in center cell");
    CHECK(list.size() >= 2u && list[0] == 20u && list[1] == 10u,
          "bright room light must rank ahead of weak tiny in-cell light");
}

void TestMultiFrameAbaSyncAndSeedRotation()
{
    const uint64_t kHashA = 0x1111222233334444ull;
    const uint64_t kHashB = 0x5555666677778888ull;
    const uint64_t kHashDisabled = 0x9999aaaabbbbccccull;

    bool     deviceHashValid = false;
    uint64_t deviceHash = 0;
    bool     deviceSeedValid = false;
    uint32_t deviceSeed = 0;

    auto stepFrame = [&](bool enabled, uint64_t contentHash, uint32_t frameId,
                         bool &outSourcesCopy, bool &outHeaderCopy)
    {
        const uint32_t seed = enabled ? qray::ComputeLightGridFrameSeed(contentHash, frameId) : 0u;
        outSourcesCopy = qray::LightGridNeedsSourcesCopy(deviceHashValid, deviceHash, contentHash);
        outHeaderCopy = qray::LightGridNeedsHeaderCopy(outSourcesCopy, deviceSeedValid, deviceSeed, seed);
        if (outSourcesCopy)
        {
            deviceHash = contentHash;
            deviceHashValid = true;
        }
        if (outHeaderCopy)
        {
            deviceSeed = seed;
            deviceSeedValid = true;
        }
    };

    bool srcCopy = false;
    bool hdrCopy = false;

    // Frame 0 (slot 0): state A -> initial upload copies both sources and header.
    stepFrame(true, kHashA, 0u, srcCopy, hdrCopy);
    CHECK(srcCopy && hdrCopy, "initial enabled frame must copy both grid sources and header");

    // Frame 1 (slot 1): state B -> replaces device buffer with B.
    stepFrame(true, kHashB, 1u, srcCopy, hdrCopy);
    CHECK(srcCopy && hdrCopy, "state change A->B must copy both grid sources and header");

    // Frame 2 (slot 0): returns to state A (A->B->A desync regression).
    // Even though staging slot 0 held A earlier, device memory holds B so sources MUST be copied.
    stepFrame(true, kHashA, 2u, srcCopy, hdrCopy);
    CHECK(srcCopy && hdrCopy, "A->B->A transition must re-copy sources and header over stale device state B");

    // Frame 3 (slot 1): static enabled state A with advancing frameId -> header rotates seed only.
    const uint32_t seed2 = qray::ComputeLightGridFrameSeed(kHashA, 2u);
    const uint32_t seed3 = qray::ComputeLightGridFrameSeed(kHashA, 3u);
    const uint32_t seed4 = qray::ComputeLightGridFrameSeed(kHashA, 4u);
    CHECK(seed2 != seed3 && seed3 != seed4 && seed2 != seed4,
          "consecutive frameIds must produce distinct streaming-tail seeds");

    stepFrame(true, kHashA, 3u, srcCopy, hdrCopy);
    CHECK(!srcCopy && hdrCopy,
          "unchanged enabled sources with new frameId must rotate 256B header without re-copying sources");

    // Enabled -> Disabled -> Enabled sequence must copy both on re-enable.
    stepFrame(false, kHashDisabled, 4u, srcCopy, hdrCopy);
    CHECK(srcCopy && hdrCopy, "disabling grid must upload disabled header and update device hash");

    stepFrame(false, kHashDisabled, 5u, srcCopy, hdrCopy);
    CHECK(!srcCopy && !hdrCopy, "steady disabled grid must perform zero copies");

    stepFrame(true, kHashA, 6u, srcCopy, hdrCopy);
    CHECK(srcCopy && hdrCopy, "re-enabling grid after disabled state must re-copy both sources and header");
}

uint32_t Cascade0Cell(uint32_t cx, uint32_t cy, uint32_t cz)
{
    return (cz * 16u + cy) * 16u + cx;
}

void TestObbOrientedSatCulling()
{
    // 45-degree diagonal strip centered at (6, 6, 1) with reach 14 m, length 16 m (halfZ = 8 m)
    // and narrow 0.8 m cross-section. Cell (13, 8, 8) -> center (11, 1, 1) lies inside BOTH the
    // 14 m bounding sphere around (6, 6, 1) AND the world-space AABB of the strip, so only true
    // oriented 15-axis SAT OBB culling rejects it while keeping on-axis cell (11, 11, 8) -> (7, 7, 1).
    const float invSqrt2 = 0.70710678f;
    qray::LightGridSource strip = MakeSource(42u, 6.0f, 6.0f, 1.0f, 14.0f);
    strip.power = 12.0f;
    strip.obb.active = true;
    strip.obb.center[0] = 6.0f;
    strip.obb.center[1] = 6.0f;
    strip.obb.center[2] = 1.0f;
    strip.obb.axisX[0] = invSqrt2;
    strip.obb.axisX[1] = -invSqrt2;
    strip.obb.axisX[2] = 0.0f;
    strip.obb.axisY[0] = 0.0f;
    strip.obb.axisY[1] = 0.0f;
    strip.obb.axisY[2] = 1.0f;
    strip.obb.axisZ[0] = invSqrt2;
    strip.obb.axisZ[1] = invSqrt2;
    strip.obb.axisZ[2] = 0.0f;
    strip.obb.halfExtents[0] = 0.8f;
    strip.obb.halfExtents[1] = 0.8f;
    strip.obb.halfExtents[2] = 8.0f;

    const float onAxisCenter[3] = { 7.0f, 7.0f, 1.0f };
    const float offAxisCenter[3] = { 11.0f, 1.0f, 1.0f };
    const float cellHalf[3] = { 1.8f, 1.8f, 1.8f };
    CHECK(qray::LightGrid::IntersectsObbAabb(strip.obb, onAxisCenter, cellHalf),
          "SAT OBB must accept cell along oriented strip axis");
    CHECK(!qray::LightGrid::IntersectsObbAabb(strip.obb, offAxisCenter, cellHalf),
          "SAT OBB must reject off-axis cell that lies inside strip world AABB and reach sphere");

    qray::LightGrid grid;
    const float camera[3] = { 0.0f, 0.0f, 0.0f };
    grid.Build(&strip, 1u, camera);

    const std::vector<uint64_t> onAxisList = ReadList(grid, Cascade0Cell(11u, 11u, 8u));
    const std::vector<uint64_t> offAxisList = ReadList(grid, Cascade0Cell(13u, 8u, 8u));
    CHECK(std::find(onAxisList.begin(), onAxisList.end(), uint64_t(42u)) != onAxisList.end(),
          "LightGrid::Build must populate on-axis cell covered by oriented OBB");
    CHECK(std::find(offAxisList.begin(), offAxisList.end(), uint64_t(42u)) == offAxisList.end(),
          "LightGrid::Build must cull off-axis cell via 15-axis SAT OBB");
}

} // namespace

int main()
{
    TestEmptyBuild();
    TestCenteredLight();
    TestRoundToNearestSnapMargin();
    TestZeroPowerParityWithGpu();
    TestFastTailCapacity();
    TestNoOverlapWhenOutOfCascade();
    TestDeterminism();
    TestInCellWeakLightDoesNotDominateBrightRoomLight();
    TestMultiFrameAbaSyncAndSeedRotation();
    TestObbOrientedSatCulling();

    std::printf("%i checks, %i failures\n", g_checks, g_failures);

    return g_failures == 0 ? 0 : 1;
}
