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
          "viewOrigin.x 17.5 m snaps to 16 m (origin 0 m)");
    CHECK(std::fabs(snappedStats.origin[0].data[1] + 48.0f) < 1e-5f,
          "viewOrigin.y -17.5 m floors to -32 m (origin -48 m)");
    CHECK(std::fabs(snappedStats.origin[0].data[2] + 16.0f) < 1e-5f,
          "viewOrigin.z 15.9 m floors to 0 m (origin -16 m)");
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

} // namespace

int main()
{
    TestEmptyBuild();
    TestCenteredLight();
    TestFastTailCapacity();
    TestNoOverlapWhenOutOfCascade();
    TestDeterminism();
    TestInCellWeakLightDoesNotDominateBrightRoomLight();

    std::printf("%i checks, %i failures\n", g_checks, g_failures);

    return g_failures == 0 ? 0 : 1;
}
