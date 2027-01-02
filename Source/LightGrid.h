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
// CPU reference for the id Tech 8 cascaded world-space light grid:
//   * 8 nested cascades x 16^3 cells, snapped on a 16 m quantum around the camera;
//   * up to 128 ranked light IDs per cell;
//   * overflow candidates beyond the top-128 enter a per-cell weighted streaming
//     tail reservoir so dense maps never fall back to global uniform sampling.

#pragma once

#include <cstdint>
#include <vector>

#include "qray/qray.h"

namespace qray
{

struct LightGridObb
{
    bool  active = false;
    float center[3] = {};
    float axisX[3] = { 1.0f, 0.0f, 0.0f };
    float axisY[3] = { 0.0f, 1.0f, 0.0f };
    float axisZ[3] = { 0.0f, 0.0f, 1.0f };
    float halfExtents[3] = {};
};

struct LightGridSource
{
    uint64_t     uid;
    float        origin[3];
    float        reach;
    float        radius;
    float        power;
    LightGridObb obb = {};
    float        emitNormal[3] = {};
    bool         hasEmitNormal = false;
};

struct LightGridCellTail
{
    uint32_t source = 0;
    float    selectedMass = 0.0f;
    float    weightSum = 0.0f;
    float    beta = 0.0f;
    bool     valid = false;
};

class LightGrid
{
public:
    static constexpr uint32_t kCascades = 8;
    static constexpr uint32_t kDim = 16;
    static constexpr uint32_t kCellsPerCascade = kDim * kDim * kDim;
    static constexpr uint32_t kCells = kCascades * kCellsPerCascade;
    static constexpr uint32_t kMaxFastPerCell = 128;
    static constexpr uint32_t kMaxTailPerCell = 1;
    static constexpr float    kBaseCell = 2.0f;
    static constexpr float    kSnap = kBaseCell * 8.0f;
    static constexpr float    kInfluenceMargin = 0.8f;
    static constexpr double   kMinDistanceScaleSq = 6.25e-4;
    static constexpr float    kMinTailBeta = 0.05f;
    static constexpr float    kMaxTailBeta = 0.50f;

    void Reset();

    void Build(const LightGridSource *sources, uint32_t sourceCount, const float viewOrigin[3]);

    static bool IntersectsObbAabb(const LightGridObb &obb, const float boxCenter[3], const float boxHalf[3]);

    bool IsValid() const { return valid; }
    const QrLightGridStats &GetStats() const { return stats; }
    const std::vector<uint32_t> &GetOffsets() const { return offsets; }
    const std::vector<uint32_t> &GetIds() const { return ids; }
    const std::vector<uint64_t> &GetSourceUids() const { return sourceUids; }
    const std::vector<LightGridCellTail> &GetTails() const { return tails; }

    void GetCellList(uint32_t cell, uint64_t *pUniqueIds, uint32_t maxCount, uint32_t *pCount) const;
    void GetCellIds(uint32_t cell, uint32_t *pIds, uint32_t maxCount, uint32_t *pCount) const;
    void GetCellTail(uint32_t cell, QrLightGridTailEntry *pEntries, float *pBeta,
                     uint32_t maxCount, uint32_t *pCount) const;

    struct Candidate
    {
        uint32_t source;
        float    mass;
    };

private:
    bool valid = false;
    QrLightGridStats stats{};
    std::vector<uint64_t> sourceUids;
    std::vector<uint32_t> offsets;
    std::vector<uint32_t> ids;
    std::vector<LightGridCellTail> tails;
};

}
