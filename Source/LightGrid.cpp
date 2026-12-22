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
#include <bit>
#include <chrono>
#include <cmath>

namespace qray
{

namespace
{

struct SourceBox
{
    int    lo[3] = {};
    int    hi[3] = {};
    float  influence2 = 0.0f;
    double scale = 0.0;
    double power = 0.0;
    bool   inside = false;
};

uint32_t Percentile(const std::vector<uint32_t> &sorted, int percent)
{
    if (sorted.empty())
    {
        return 0;
    }

    size_t index = size_t(double(sorted.size() - 1) * double(percent) / 100.0);
    if (index >= sorted.size())
    {
        index = sorted.size() - 1;
    }

    return sorted[index];
}

float TailDraw01(uint32_t cellIndex, uint32_t sourceIndex)
{
    uint32_t v = cellIndex * 0x9e3779b9u + sourceIndex + 1u;
    v ^= v >> 16;
    v *= 0x7feb352du;
    v ^= v >> 15;
    v *= 0x846ca68bu;
    v ^= v >> 16;
    return float(v >> 8) * (1.0f / 16777216.0f);
}

void ComputeSnapOrigin(const float viewOrigin[3], float outSnap[3])
{
    for (int axis = 0; axis < 3; axis++)
    {
        const double value = std::isfinite(viewOrigin[axis]) ? double(viewOrigin[axis]) : 0.0;
        outSnap[axis] = float(std::floor(value / double(LightGrid::kSnap) + 0.5) * double(LightGrid::kSnap));
    }
}

void ComputeCascadeOrigin(const float snapOrigin[3], uint32_t cascade, float outOrigin[3], float &outCellSize)
{
    outCellSize = LightGrid::kBaseCell * float(1u << cascade);
    const float bounds = outCellSize * float(LightGrid::kDim);
    for (int axis = 0; axis < 3; axis++)
    {
        outOrigin[axis] = snapOrigin[axis] - bounds * 0.5f;
    }
}

SourceBox ComputeSourceBox(const LightGridSource &source, const float origin[3], float cellSize)
{
    SourceBox box;
    const float reach = std::isfinite(source.reach) && source.reach > 0.0f ? source.reach : 0.0f;
    const float radius = std::isfinite(source.radius) && source.radius > 0.0f ? source.radius : 0.0f;
    const float influence = reach + radius + LightGrid::kInfluenceMargin;
    const double halfCell = double(cellSize) * 0.5;
    const double cellScale = halfCell * halfCell * 0.5;

    box.influence2 = influence * influence;
    box.scale = std::max(cellScale, std::max(LightGrid::kMinDistanceScaleSq, double(radius) * double(radius)));
    box.power = (std::isfinite(source.power) && source.power > 0.0f) ? double(source.power) : 1.0;
    box.inside = true;

    for (int axis = 0; axis < 3; axis++)
    {
        float loWorld = 0.0f;
        float hiWorld = 0.0f;
        const float value = std::isfinite(source.origin[axis]) ? source.origin[axis] : 0.0f;
        loWorld = value - influence;
        hiWorld = value + influence;
        if (source.obb.active)
        {
            const float worldHalf = std::fabs(source.obb.axisX[axis]) * source.obb.halfExtents[0] +
                                    std::fabs(source.obb.axisY[axis]) * source.obb.halfExtents[1] +
                                    std::fabs(source.obb.axisZ[axis]) * source.obb.halfExtents[2];
            loWorld = std::max(loWorld, source.obb.center[axis] - worldHalf);
            hiWorld = std::min(hiWorld, source.obb.center[axis] + worldHalf);
        }
        const int low = int(std::floor(double(loWorld - origin[axis]) / double(cellSize)));
        const int high = int(std::floor(double(hiWorld - origin[axis]) / double(cellSize)));
        box.lo[axis] = std::max(0, low);
        box.hi[axis] = std::min(int(LightGrid::kDim) - 1, high);
        if (box.lo[axis] > box.hi[axis])
        {
            box.inside = false;
        }
    }

    return box;
}

double CellDistSquared(const LightGridSource &source, const float origin[3], float cellSize, const int coord[3])
{
    double dist2 = 0.0;
    for (int axis = 0; axis < 3; axis++)
    {
        const double center = double(origin[axis]) + (double(coord[axis]) + 0.5) * double(cellSize);
        const double s = std::isfinite(source.origin[axis]) ? double(source.origin[axis]) : 0.0;
        const double delta = std::max(0.0, std::fabs(s - center) - double(cellSize) * 0.5);
        dist2 += delta * delta;
    }
    return dist2;
}

template <typename Visitor>
void VisitSourceCells(const LightGridSource &source, const float origin[3], float cellSize,
                      uint32_t cellBase, Visitor &&visitor)
{
    const SourceBox box = ComputeSourceBox(source, origin, cellSize);
    if (!box.inside)
    {
        return;
    }

    const float halfCell = cellSize * 0.5f;
    const float cellHalfVec[3] = { halfCell, halfCell, halfCell };
    for (int z = box.lo[2]; z <= box.hi[2]; z++)
    {
        for (int y = box.lo[1]; y <= box.hi[1]; y++)
        {
            for (int x = box.lo[0]; x <= box.hi[0]; x++)
            {
                const int coord[3] = { x, y, z };
                const double dist2 = CellDistSquared(source, origin, cellSize, coord);
                if (dist2 <= double(box.influence2))
                {
                    if (source.obb.active)
                    {
                        const float cellCenter[3] = {
                            origin[0] + (float(x) + 0.5f) * cellSize,
                            origin[1] + (float(y) + 0.5f) * cellSize,
                            origin[2] + (float(z) + 0.5f) * cellSize,
                        };
                        if (!LightGrid::IntersectsObbAabb(source.obb, cellCenter, cellHalfVec))
                        {
                            continue;
                        }
                    }
                    const uint32_t local = uint32_t((z * int(LightGrid::kDim) + y) * int(LightGrid::kDim) + x);
                    const float mass = float(box.power / (dist2 + box.scale));
                    visitor(cellBase + local, mass);
                }
            }
        }
    }
}

void BuildCellFastAndTail(uint32_t cellIndex, LightGrid::Candidate *cellCandidates, uint32_t candidateCount,
                          std::vector<uint32_t> &ids, LightGridCellTail &outTail)
{
    std::sort(cellCandidates, cellCandidates + candidateCount,
              [](const LightGrid::Candidate &a, const LightGrid::Candidate &b)
    {
        if (a.mass != b.mass)
        {
            return a.mass > b.mass;
        }
        return a.source < b.source;
    });

    const uint32_t keep = std::min<uint32_t>(candidateCount, LightGrid::kMaxFastPerCell);
    double fastMass = 0.0;
    for (uint32_t i = 0; i < keep; i++)
    {
        ids.push_back(cellCandidates[i].source & QR_LIGHT_GRID_ID_INDEX_MASK);
        fastMass += cellCandidates[i].mass > 0.0f ? double(cellCandidates[i].mass) : 1e-6;
    }

    if (candidateCount <= LightGrid::kMaxFastPerCell)
    {
        return;
    }

    double tailMassSum = 0.0;
    for (uint32_t i = keep; i < candidateCount; i++)
    {
        const double weight = cellCandidates[i].mass > 0.0f ? double(cellCandidates[i].mass) : 1e-6;
        tailMassSum += weight;
        const float u = TailDraw01(cellIndex, cellCandidates[i].source);
        if (!outTail.valid || double(u) * tailMassSum < weight)
        {
            outTail.source = cellCandidates[i].source;
            outTail.selectedMass = float(weight);
            outTail.valid = true;
        }
    }

    outTail.weightSum = float(tailMassSum);
    const float rawBeta = float(tailMassSum / std::max(fastMass + tailMassSum, 1e-12));
    outTail.beta = std::clamp(rawBeta, LightGrid::kMinTailBeta, LightGrid::kMaxTailBeta);
}

} // namespace

bool LightGrid::IntersectsObbAabb(const LightGridObb &obb, const float boxCenter[3], const float boxHalf[3])
{
    if (!obb.active)
    {
        return true;
    }

    constexpr float kSatEps = 1.0e-4f;
    const float d[3] = {
        boxCenter[0] - obb.center[0],
        boxCenter[1] - obb.center[1],
        boxCenter[2] - obb.center[2],
    };
    const float *const axes[3] = { obb.axisX, obb.axisY, obb.axisZ };
    float absU[3][3] = {};
    for (int j = 0; j < 3; j++)
    {
        for (int i = 0; i < 3; i++)
        {
            absU[j][i] = std::fabs(axes[j][i]) + kSatEps;
        }
    }

    for (int i = 0; i < 3; i++)
    {
        const float rB = absU[0][i] * obb.halfExtents[0] +
                         absU[1][i] * obb.halfExtents[1] +
                         absU[2][i] * obb.halfExtents[2];
        if (std::fabs(d[i]) > boxHalf[i] + rB)
        {
            return false;
        }
    }

    for (int j = 0; j < 3; j++)
    {
        const float projD = d[0] * axes[j][0] + d[1] * axes[j][1] + d[2] * axes[j][2];
        const float rA = boxHalf[0] * absU[j][0] + boxHalf[1] * absU[j][1] + boxHalf[2] * absU[j][2];
        if (std::fabs(projD) > rA + obb.halfExtents[j])
        {
            return false;
        }
    }

    for (int i = 0; i < 3; i++)
    {
        const int i1 = (i + 1) % 3;
        const int i2 = (i + 2) % 3;
        for (int j = 0; j < 3; j++)
        {
            const int j1 = (j + 1) % 3;
            const int j2 = (j + 2) % 3;
            const float lhs = std::fabs(d[i2] * axes[j][i1] - d[i1] * axes[j][i2]);
            const float rA = boxHalf[i1] * absU[j][i2] + boxHalf[i2] * absU[j][i1];
            const float rB = obb.halfExtents[j1] * absU[j2][i] + obb.halfExtents[j2] * absU[j1][i];
            if (lhs > rA + rB)
            {
                return false;
            }
        }
    }

    return true;
}

void LightGrid::Reset()
{
    valid = false;
    stats = {};
    sourceUids.clear();
    offsets.clear();
    ids.clear();
    tails.clear();
}

void LightGrid::Build(const LightGridSource *sources, uint32_t sourceCount, const float viewOrigin[3])
{
    const auto start = std::chrono::steady_clock::now();

    Reset();
    stats.cells = kCells;
    stats.cascades = kCascades;
    stats.sources = sourceCount;

    if (sources == nullptr || sourceCount == 0 || viewOrigin == nullptr)
    {
        return;
    }

    sourceUids.resize(sourceCount);
    for (uint32_t i = 0; i < sourceCount; i++)
    {
        sourceUids[i] = sources[i].uid;
    }

    float snapOrigin[3] = {};
    ComputeSnapOrigin(viewOrigin, snapOrigin);

    std::vector<uint32_t> cellCounts(kCells, 0);
    for (uint32_t cascade = 0; cascade < kCascades; cascade++)
    {
        float origin[3] = {};
        float cell = 0.0f;
        ComputeCascadeOrigin(snapOrigin, cascade, origin, cell);
        stats.cellSize[cascade] = cell;
        for (int axis = 0; axis < 3; axis++)
        {
            stats.origin[cascade].data[axis] = origin[axis];
        }

        const uint32_t cellBase = cascade * kCellsPerCascade;
        for (uint32_t s = 0; s < sourceCount; s++)
        {
            VisitSourceCells(sources[s], origin, cell, cellBase,
                             [&](uint32_t cellIndex, float) { cellCounts[cellIndex]++; });
        }
    }

    std::vector<uint32_t> cellStart(kCells + 1, 0);
    for (uint32_t i = 0; i < kCells; i++)
    {
        cellStart[i + 1] = cellStart[i] + cellCounts[i];
    }

    std::vector<Candidate> candidates(cellStart[kCells]);
    std::vector<uint32_t> cursor = cellStart;
    for (uint32_t cascade = 0; cascade < kCascades; cascade++)
    {
        float origin[3] = {};
        float cell = 0.0f;
        ComputeCascadeOrigin(snapOrigin, cascade, origin, cell);
        const uint32_t cellBase = cascade * kCellsPerCascade;
        for (uint32_t s = 0; s < sourceCount; s++)
        {
            VisitSourceCells(sources[s], origin, cell, cellBase,
                             [&](uint32_t cellIndex, float mass)
            {
                candidates[cursor[cellIndex]++] = { s, mass };
            });
        }
    }

    offsets.assign(kCells + 1, 0);
    ids.clear();
    tails.assign(kCells, LightGridCellTail{});

    uint32_t tailCells = 0;
    std::vector<uint32_t> occupiedCounts;
    occupiedCounts.reserve(kCells);

    for (uint32_t cellIndex = 0; cellIndex < kCells; cellIndex++)
    {
        const uint32_t count = cellCounts[cellIndex];
        offsets[cellIndex] = uint32_t(ids.size());
        if (count == 0)
        {
            continue;
        }

        occupiedCounts.push_back(count);
        BuildCellFastAndTail(cellIndex, candidates.data() + cellStart[cellIndex], count, ids, tails[cellIndex]);
        if (tails[cellIndex].valid)
        {
            tailCells++;
        }
    }

    offsets[kCells] = uint32_t(ids.size());
    stats.occupiedCells = uint32_t(occupiedCounts.size());
    stats.fastEntries = uint32_t(ids.size());
    stats.tailEntries = tailCells;
    stats.tailDropped = 0;
    stats.cellsWithTail = tailCells;

    if (!occupiedCounts.empty())
    {
        std::sort(occupiedCounts.begin(), occupiedCounts.end());
        stats.candidateMax = occupiedCounts.back();
        stats.candidateMedian = Percentile(occupiedCounts, 50);
        stats.candidateP95 = Percentile(occupiedCounts, 95);
    }

    valid = true;
    stats.enabled = 1;
    const auto end = std::chrono::steady_clock::now();
    stats.buildMs = float(std::chrono::duration<double, std::milli>(end - start).count());
}

void LightGrid::GetCellList(uint32_t cell, uint64_t *pUniqueIds, uint32_t maxCount, uint32_t *pCount) const
{
    if (pCount != nullptr)
    {
        *pCount = 0;
    }

    if (!valid || cell >= kCells || cell + 1 >= offsets.size())
    {
        return;
    }

    const uint32_t begin = offsets[cell];
    const uint32_t end = std::min<uint32_t>(offsets[cell + 1], uint32_t(ids.size()));
    uint32_t       written = 0;

    for (uint32_t i = begin; i < end && written < maxCount; i++)
    {
        const uint32_t id = ids[i];
        const uint32_t type = (id >> QR_LIGHT_GRID_ID_TYPE_SHIFT) & QR_LIGHT_GRID_ID_TYPE_MASK;
        const uint32_t index = id & QR_LIGHT_GRID_ID_INDEX_MASK;

        if (type != QR_LIGHT_GRID_ID_TYPE_LIGHT || index >= sourceUids.size())
        {
            continue;
        }

        if (pUniqueIds != nullptr)
        {
            pUniqueIds[written] = sourceUids[index];
        }
        written++;
    }

    if (pCount != nullptr)
    {
        *pCount = written;
    }
}

void LightGrid::GetCellIds(uint32_t cell, uint32_t *pIds, uint32_t maxCount, uint32_t *pCount) const
{
    if (pCount != nullptr)
    {
        *pCount = 0;
    }

    if (!valid || cell >= kCells || cell + 1 >= offsets.size())
    {
        return;
    }

    const uint32_t begin = offsets[cell];
    const uint32_t end = std::min<uint32_t>(offsets[cell + 1], uint32_t(ids.size()));
    const uint32_t count = std::min<uint32_t>(end > begin ? end - begin : 0, maxCount);

    if (pIds != nullptr)
    {
        for (uint32_t i = 0; i < count; i++)
        {
            pIds[i] = ids[begin + i];
        }
    }

    if (pCount != nullptr)
    {
        *pCount = count;
    }
}

void LightGrid::GetCellTail(uint32_t cell, QrLightGridTailEntry *pEntries, float *pBeta,
                            uint32_t maxCount, uint32_t *pCount) const
{
    if (pCount != nullptr)
    {
        *pCount = 0;
    }

    if (pBeta != nullptr)
    {
        *pBeta = 0.0f;
    }

    if (!valid || cell >= kCells || cell >= tails.size() || !tails[cell].valid)
    {
        return;
    }

    const LightGridCellTail &tail = tails[cell];
    if (pBeta != nullptr)
    {
        *pBeta = tail.beta;
    }

    const uint32_t count = std::min<uint32_t>(1u, maxCount);
    if (pCount != nullptr)
    {
        *pCount = count;
    }

    if (count == 0 || pEntries == nullptr || tail.source >= sourceUids.size())
    {
        return;
    }

    pEntries[0].uniqueId = sourceUids[tail.source];
    pEntries[0].prob = tail.weightSum > 0.0f ? (tail.selectedMass / tail.weightSum) : 1.0f;
    pEntries[0].marginal = tail.weightSum;
    pEntries[0].alias = 0u;
}

uint32_t ComputeLightGridFrameSeed(uint64_t contentHash, uint32_t /*frameId*/)
{
    // Deterministic on grid content only: per-frame tail-reservoir decorrelation is evaluated at
    // read time in Q2LightGrid.hlsli (q2ReadLightGridTailPool hashing cell + globalUniform.frameId),
    // so a static scene keeps a constant header seed and skips GPU CmBuildLightGrid dispatches.
    uint32_t seed = static_cast<uint32_t>(contentHash ^ (contentHash >> 32u));
    seed ^= seed >> 16u;
    seed *= 0x7feb352du;
    seed ^= seed >> 15u;
    seed *= 0x846ca68bu;
    seed ^= seed >> 16u;
    return seed;
}

uint32_t QuantizePowerForGridHash(float power)
{
    if (!(power > 0.0f) || !std::isfinite(power))
    {
        return 0u;
    }
    return std::max<uint32_t>(1u, std::bit_cast<uint32_t>(power) >> 21u);
}

bool LightGridNeedsSourcesCopy(bool deviceHashValid, uint64_t deviceHash, uint64_t contentHash)
{
    return !deviceHashValid || deviceHash != contentHash;
}

bool LightGridNeedsHeaderCopy(bool sourcesCopyNeeded, bool deviceSeedValid, uint32_t deviceSeed, uint32_t gridSeed)
{
    return sourcesCopyNeeded || !deviceSeedValid || deviceSeed != gridSeed;
}

}
