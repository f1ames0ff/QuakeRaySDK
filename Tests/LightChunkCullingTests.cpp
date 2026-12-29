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

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>

#include "LightGrid.h"
#include "LightManager.h"

namespace
{

int g_failures = 0;

void Check(bool cond, const char *msg)
{
    if (!cond)
    {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

void TestOpenRoomMultiClusterLightGridContinuity()
{
    // Verify a room lamp populates every 2m x 2m x 2m cell continuously within its reach,
    // with zero non-monotonic gaps from chunk/portal connectivity filtering.
    const float viewOrigin[3] = { 0.0f, 0.0f, 1.5f };
    const qray::LightGridSource lamp = {
        42001ull,
        { 3.0f, 0.2f, 1.4f },
        12.0f,
        0.2f,
        25.0f,
    };

    qray::LightGrid grid;
    grid.Build(&lamp, 1u, viewOrigin);
    const QrLightGridStats stats = grid.GetStats();
    Check(stats.enabled != 0u && stats.sources == 1u,
          "LightGrid must enable and retain the room lamp");

    const double cs = double(stats.cellSize[0]);
    const double ox = double(stats.origin[0].data[0]);
    const double oy = double(stats.origin[0].data[1]);
    const double oz = double(stats.origin[0].data[2]);
    const double halfCell = cs * 0.5;
    const double influence = double(lamp.reach + lamp.radius + qray::LightGrid::kInfluenceMargin);
    const double influenceSq = influence * influence;

    uint32_t coveredCells = 0u;
    for (uint32_t z = 0u; z < qray::LightGrid::kDim; ++z)
    {
        for (uint32_t y = 0u; y < qray::LightGrid::kDim; ++y)
        {
            for (uint32_t x = 0u; x < qray::LightGrid::kDim; ++x)
            {
                const double cx = ox + (double(x) + 0.5) * cs;
                const double cy = oy + (double(y) + 0.5) * cs;
                const double cz = oz + (double(z) + 0.5) * cs;
                const double dx = std::max(std::fabs(double(lamp.origin[0]) - cx) - halfCell, 0.0);
                const double dy = std::max(std::fabs(double(lamp.origin[1]) - cy) - halfCell, 0.0);
                const double dz = std::max(std::fabs(double(lamp.origin[2]) - cz) - halfCell, 0.0);
                if (dx * dx + dy * dy + dz * dz >= influenceSq - 1.0e-4)
                {
                    continue;
                }
                const uint32_t cell = (z * qray::LightGrid::kDim + y) * qray::LightGrid::kDim + x;
                uint64_t ids[8] = {};
                uint32_t count = 0u;
                grid.GetCellList(cell, ids, 8u, &count);
                Check(count == 1u && ids[0] == lamp.uid,
                      "every 2m cell within reach must contain the lamp with zero gaps");
                ++coveredCells;
            }
        }
    }
    Check(coveredCells > 100u, "expected lamp reach sphere to cover > 100 cells in cascade 0");
}

void TestPlanarAreaLightAutoReach()
{
    const float color160[3] = { 160.0f, 160.0f, 160.0f };

    // 0.2x0.2m panel: area=0.04, mean=0.5, power=3.2, radius=half-diagonal.
    const float rSmall = std::sqrt(0.04f * 0.5f);
    const float pSmall = qray::ComputePlanarAreaLightPower(color160, 0.04f, 0.5f, rSmall);
    const float reachSmall = qray::EstimatePlanarAreaLightReach(pSmall, rSmall, 20.0f);
    const float reachSmallSdr = qray::EstimatePlanarAreaLightReach(pSmall, rSmall, 20.0f, true);
    Check(reachSmall >= 15.0f && reachSmall <= 17.5f,
          "0.2x0.2m color=160 mean=0.5 whitePoint=20 HDR reach must fall in [15.0, 17.5]m");
    Check(reachSmallSdr > reachSmall && reachSmallSdr <= 64.0f,
          "0.2x0.2m SDR reach must exceed HDR reach and stay <= 64.0m");

    // 0.4x0.4m panel: area=0.16, mean=1.0, power=25.6.
    const float rMed = std::sqrt(0.16f * 0.5f);
    const float pMed = qray::ComputePlanarAreaLightPower(color160, 0.16f, 1.0f, rMed);
    const float reachMed = qray::EstimatePlanarAreaLightReach(pMed, rMed, 20.0f);
    const float reachMedSdr = qray::EstimatePlanarAreaLightReach(pMed, rMed, 20.0f, true);
    Check(reachMed >= 43.0f && reachMed <= 47.5f,
          "0.4x0.4m color=160 mean=1.0 whitePoint=20 HDR reach must fall in [43.0, 47.5]m");
    Check(reachMedSdr == 64.0f,
          "0.4x0.4m SDR reach must clamp at 64.0m");

    // Clamp bounds and non-positive power fallback.
    Check(qray::EstimatePlanarAreaLightReach(1.0e7f, 1.0f, 20.0f) == 64.0f,
          "large/bright HDR planar emitter reach must clamp at 64.0m");
    Check(qray::EstimatePlanarAreaLightReach(1.0e7f, 1.0f, 20.0f, true) == 64.0f,
          "large/bright SDR planar emitter reach must clamp at 64.0m");
    Check(qray::EstimatePlanarAreaLightReach(1.0e-6f, 0.01f, 20.0f) == 8.0f,
          "tiny HDR planar emitter reach must floor at 8.0m");
    Check(qray::EstimatePlanarAreaLightReach(1.0e-6f, 0.01f, 20.0f, true) == 11.0f,
          "tiny SDR planar emitter reach must floor at 11.0m");
    Check(qray::EstimatePlanarAreaLightReach(0.0f, 0.5f, 20.0f) == 4.0f,
          "zero-power planar emitter reach must use max(4.0, 2*radius)");
    Check(qray::EstimatePlanarAreaLightReach(0.0f, 3.0f, 20.0f) == 6.0f,
          "zero-power large-radius planar emitter reach must use 2*radius");

    // Lower white point increases HDR reach monotonically; non-finite falls back to 20.0.
    const float reachWp8 = qray::EstimatePlanarAreaLightReach(pSmall, rSmall, 8.0f);
    const float reachWp20 = qray::EstimatePlanarAreaLightReach(pSmall, rSmall, 20.0f);
    const float reachWpNan = qray::EstimatePlanarAreaLightReach(
        pSmall, rSmall, std::numeric_limits<float>::quiet_NaN());
    Check(reachWp8 > reachWp20, "whitePoint=8.0 must increase planar auto-reach vs whitePoint=20.0");
    Check(reachWpNan == reachWp20, "non-finite whitePoint must fall back to 20.0");
    Check(qray::EstimatePlanarAreaLightReach(pSmall, rSmall, 1.0f) ==
              qray::EstimatePlanarAreaLightReach(pSmall, rSmall, 4.0f),
          "whitePoint below 4.0 must clamp to 4.0");
    Check(qray::EstimatePlanarAreaLightReach(pSmall, rSmall, 100.0f) ==
              qray::EstimatePlanarAreaLightReach(pSmall, rSmall, 40.0f),
          "whitePoint above 40.0 must clamp to 40.0");

    // DTAL group auto-reach encoding must never emit 0.0 when info.reach == 0.0.
    QrDtalGroupUploadInfo autoDtal = {};
    autoDtal.color.data[0] = 160.0f;
    autoDtal.color.data[1] = 160.0f;
    autoDtal.color.data[2] = 160.0f;
    autoDtal.area = 0.04f;
    autoDtal.meanEmiss = 0.5f;
    autoDtal.boundsRadius = rSmall;
    autoDtal.reach = 0.0f;
    const float encodedAuto = qray::ResolveDtalGroupReachForEncoding(autoDtal, 20.0f);
    const float encodedAutoSdr = qray::ResolveDtalGroupReachForEncoding(autoDtal, 20.0f, true);
    Check(encodedAuto > 0.0f && std::fabs(encodedAuto - (reachSmall + rSmall)) < 1.0e-5f,
          "DTAL HDR auto-reach encoding must emit reach + boundsRadius");
    Check(encodedAutoSdr > encodedAuto &&
              std::fabs(encodedAutoSdr - (reachSmallSdr + rSmall)) < 1.0e-5f,
          "DTAL SDR auto-reach encoding must emit SDR reach + boundsRadius");

    // Estimated-power fallback path when color/area produce zero metric power.
    QrDtalGroupUploadInfo estDtal = {};
    estDtal.estimatedPower = 3.2f;
    estDtal.boundsRadius = rSmall;
    estDtal.reach = 0.0f;
    const float encodedEst = qray::ResolveDtalGroupReachForEncoding(estDtal, 20.0f);
    Check(encodedEst > 0.0f && std::fabs(encodedEst - (reachSmall + rSmall)) < 1.0e-5f,
          "DTAL estimatedPower fallback encoding must emit reach + boundsRadius");

    // Explicit positive reach is preserved verbatim.
    QrDtalGroupUploadInfo explicitDtal = autoDtal;
    explicitDtal.reach = 11.25f;
    Check(qray::ResolveDtalGroupReachForEncoding(explicitDtal, 20.0f) == 11.25f,
          "DTAL explicit positive reach must be preserved");
}

} // namespace

int main()
{
    TestOpenRoomMultiClusterLightGridContinuity();
    TestPlanarAreaLightAutoReach();

    if (g_failures != 0)
    {
        std::fprintf(stderr, "LightChunkCullingTests: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("LightChunkCullingTests: ALL PASSED\n");
    return 0;
}
