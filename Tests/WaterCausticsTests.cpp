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

#include "RHI/RhiAccelStructs.h"
#include "RHI/RhiWaterCausticsPass.h"
#include "RHI/RhiWaterMurkPass.h"
#include "Generated/ShaderCommonC.h"
#include "Matrix.h"

#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

namespace
{

int g_failures = 0;

void Check(bool cond, const char *msg)
{
    if (!cond)
    {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        g_failures++;
    }
}

bool Near(float a, float b, float eps = 1e-4f)
{
    return std::fabs(a - b) <= eps;
}

void TestAbiSizes()
{
    static_assert(sizeof(qray::ShWaterCausticsPool) == 32u, "ShWaterCausticsPool must be 32 bytes");
    static_assert(sizeof(qray::WaterCausticsParams) == 96u, "WaterCausticsParams must be 96 bytes");
    Check(sizeof(qray::ShWaterCausticsPool) == 32u, "pool struct size is 32 B");
    Check(sizeof(qray::WaterCausticsParams) == 96u, "params struct size is 96 B");
}

void TestHalfGridParityDimensions()
{
    const qray::WaterCausticsHalfGrid empty = qray::ComputeWaterCausticsHalfGrid(0u, 720u);
    Check(empty.halfWidth == 0u && empty.halfHeight == 0u, "zero width yields empty half grid");

    const qray::WaterCausticsHalfGrid hd = qray::ComputeWaterCausticsHalfGrid(1280u, 720u);
    Check(hd.sep == 640u && hd.halfSep == 320u && hd.halfWidth == 640u && hd.halfHeight == 360u,
          "1280x720 splits into 2x320x360 parity-isolated half-res fields");

    const qray::WaterCausticsHalfGrid fsr = qray::ComputeWaterCausticsHalfGrid(2256u, 1185u);
    Check(fsr.sep == 1128u && fsr.halfSep == 564u && fsr.halfWidth == 1128u && fsr.halfHeight == 593u,
          "2256x1185 odd height rounds up halfHeight without overflowing");

    const qray::WaterCausticsHalfGrid odd = qray::ComputeWaterCausticsHalfGrid(1281u, 721u);
    Check(odd.halfWidth == odd.halfSep * 2u, "halfWidth is always 2 * halfSep");
    Check(odd.halfSep * 2u >= odd.sep && odd.halfSep * 2u >= (odd.fullWidth - odd.sep),
          "both parity halves fit within halfSep");
    Check(odd.halfHeight * 2u >= odd.fullHeight, "halfHeight covers fullHeight");
}

void TestResolveDefaultsAndOverrides()
{
    const float up[3] = { 0.0f, 3.0f, 4.0f };
    const qray::WaterCausticsSettings def = qray::ResolveWaterCausticsSettings(nullptr, 2.5f, up, 1.0f);
    Check(def.enabled, "nullptr params enables caustics by default");
    Check(def.IsActive(), "default settings report active");
    Check(Near(def.intensity, 1.0f), "default intensity is 1.0");
    Check(Near(def.reflectedIntensity, 1.0f), "default reflectedIntensity is 1.0");
    Check(Near(def.scale, 1.0f), "default scale is 1.0");
    Check(Near(def.dispersion, 1.0f), "default dispersion is 1.0");
    Check(Near(def.maxDistance, 12.0f), "default maxDistance is 12.0 m");
    Check(Near(def.timeSec, 2.5f), "time preserved");
    Check(Near(def.sceneUp[0], 0.0f) && Near(def.sceneUp[1], 0.6f) && Near(def.sceneUp[2], 0.8f),
          "sceneUp is normalized");

    QrDrawFrameReflectRefractParams rr = {};
    rr.causticsConfigured = QR_FALSE;
    rr.causticsEnabled = QR_FALSE;
    rr.causticsIntensity = 0.0f;
    const qray::WaterCausticsSettings unconf = qray::ResolveWaterCausticsSettings(&rr, 1.0f, nullptr, 1.0f);
    Check(unconf.enabled && Near(unconf.intensity, 1.0f),
          "causticsConfigured == 0 keeps SDK defaults");

    rr.causticsConfigured = QR_TRUE;
    rr.causticsEnabled = QR_FALSE;
    rr.causticsIntensity = 25.0f;
    rr.causticsReflectedIntensity = -2.0f;
    rr.causticsScale = 0.01f;
    rr.causticsDispersion = 9.0f;
    rr.causticsMaxDistance = 999.0f;
    const float zeroUp[3] = { 0.0f, 0.0f, 0.0f };
    const qray::WaterCausticsSettings off = qray::ResolveWaterCausticsSettings(
        &rr, std::numeric_limits<float>::quiet_NaN(), zeroUp, -1.0f);
    Check(!off.enabled && !off.IsActive(), "explicit disable marks inactive");
    Check(Near(off.intensity, 10.0f), "intensity clamped to 10.0");
    Check(Near(off.reflectedIntensity, 0.0f), "reflectedIntensity clamped >= 0.0");
    Check(Near(off.scale, 0.1f), "scale clamped >= 0.1");
    Check(Near(off.dispersion, 2.0f), "dispersion clamped <= 2.0");
    Check(Near(off.maxDistance, 256.0f), "maxDistance clamped <= 256.0");
    Check(Near(off.timeSec, 0.0f), "NaN time sanitized to 0.0");
    Check(Near(off.unitScale, 1.0f), "negative unitScale falls back to 1.0");
    Check(Near(off.sceneUp[2], 1.0f), "zero sceneUp falls back to +Z");
}

qray::LiquidPoolSurface MakePool(QrParticleMediumKind med, float minX, float minY, float maxX, float maxY, float z)
{
    qray::LiquidPoolSurface p;
    p.medium = med;
    p.minXY[0] = minX;
    p.minXY[1] = minY;
    p.maxXY[0] = maxX;
    p.maxXY[1] = maxY;
    p.planeHeight = z;
    return p;
}

void TestCoplanarPoolMerging()
{
    qray::LiquidWaveBuildResult build;
    // Three BSP-split water brushes forming an L-shaped canal around a bridge pillar at z = -1.0 m.
    build.pools.push_back(MakePool(QR_PARTICLE_MEDIUM_WATER, 0.0f, 0.0f, 4.0f, 4.0f, -1.00f));
    build.pools.push_back(MakePool(QR_PARTICLE_MEDIUM_WATER, 4.3f, 0.0f, 8.3f, 4.0f, -1.02f));
    build.pools.push_back(MakePool(QR_PARTICLE_MEDIUM_WATER, 0.0f, 4.6f, 8.3f, 8.6f, -0.99f));
    // Distant separate water room at the same Z (> 4.5 m gap) must stay distinct.
    build.pools.push_back(MakePool(QR_PARTICLE_MEDIUM_WATER, 30.0f, 0.0f, 34.0f, 4.0f, -1.00f));
    // Adjacent acid vat at the same Z must NOT merge into water.
    build.pools.push_back(MakePool(QR_PARTICLE_MEDIUM_SLIME, 8.5f, 0.0f, 11.5f, 3.0f, -1.00f));
    // Upper water basin at z = +2.5 m must NOT merge with z = -1.0 m.
    build.pools.push_back(MakePool(QR_PARTICLE_MEDIUM_WATER, 0.0f, 0.0f, 3.0f, 3.0f, 2.50f));

    const std::vector<qray::ShWaterCausticsPool> pools = qray::BuildWaterCausticsPools(&build);
    Check(pools.size() == 4u, "coplanar nearby water brushes merge while separate rooms/media/heights stay distinct");

    if (!pools.empty())
    {
        const qray::ShWaterCausticsPool &canal = pools[0];
        const float expectedArea = 16.0f + 16.0f + 8.3f * 4.0f;
        Check(Near(canal.minMaxXY[0], 0.0f) && Near(canal.minMaxXY[1], 0.0f) &&
                  Near(canal.minMaxXY[2], 8.3f) && Near(canal.minMaxXY[3], 8.6f),
              "merged canal union AABB spans all three split brushes");
        Check(Near(canal.planeAndMeta[2], expectedArea, 1e-3f),
              "merged canal sums constituent liquid surface areas");
    }
}

void TestBuildWaterCausticsPools()
{
    Check(qray::BuildWaterCausticsPools(nullptr).empty(), "null wave build yields 0 pools");

    qray::LiquidWaveBuildResult build;
    build.pools.push_back(MakePool(QR_PARTICLE_MEDIUM_AIR, 0.0f, 0.0f, 4.0f, 4.0f, 0.0f));
    build.pools.push_back(MakePool(QR_PARTICLE_MEDIUM_LAVA, 0.0f, 0.0f, 4.0f, 4.0f, 0.0f));
    build.pools.push_back(MakePool(QR_PARTICLE_MEDIUM_WATER, 2.0f, 2.0f, 2.0f, 5.0f, 0.0f));
    build.pools.push_back(MakePool(QR_PARTICLE_MEDIUM_WATER, 0.0f, 0.0f,
                                   std::numeric_limits<float>::quiet_NaN(), 2.0f, 0.0f));

    for (uint32_t i = 0u; i < 70u; i++)
    {
        const float side = 1.0f + float(i) * 0.1f;
        const QrParticleMediumKind med = (i % 5u == 0u)
            ? QR_PARTICLE_MEDIUM_SLIME
            : QR_PARTICLE_MEDIUM_WATER;
        // Distinct heights so non-coplanar pools test the 64-pool cap cleanly.
        build.pools.push_back(MakePool(med, -side, -side, side, side, -0.5f - float(i) * 0.25f));
    }

    const std::vector<qray::ShWaterCausticsPool> pools = qray::BuildWaterCausticsPools(&build);
    Check(pools.size() == qray::WATER_CAUSTICS_MAX_POOLS, "capped to 64 largest pools");

    bool sawWater = false;
    bool sawAcid = false;
    for (size_t i = 0u; i < pools.size(); i++)
    {
        const float area = pools[i].planeAndMeta[2];
        const uint32_t med = static_cast<uint32_t>(std::lround(pools[i].planeAndMeta[1]));
        Check(Near(area, (pools[i].minMaxXY[2] - pools[i].minMaxXY[0]) *
                             (pools[i].minMaxXY[3] - pools[i].minMaxXY[1]), 1e-3f),
              "unmerged pool area matches bounds");
        if (i > 0u)
        {
            Check(pools[i - 1u].planeAndMeta[2] >= area, "pools sorted descending by area");
        }
        if (med == qray::WATER_CAUSTICS_MEDIUM_WATER)
        {
            sawWater = true;
        }
        else if (med == qray::WATER_CAUSTICS_MEDIUM_ACID)
        {
            sawAcid = true;
        }
        else
        {
            Check(false, "unexpected medium tag");
        }
    }
    Check(sawWater && sawAcid, "both water and acid pools preserved");
    Check(pools.front().minMaxXY[2] > 7.5f, "largest pools retained when capping");
}

void TestWorldAabbFrustumCull()
{
    float view[16] = {};
    float proj[16] = {};
    float viewProj[16] = {};
    const float camPos[3] = { 0.0f, 0.0f, 0.0f };
    qray::Matrix::GetViewMatrix(view, camPos, 0.0f, 0.0f, 0.0f);
    qray::Matrix::MakeProjectionMatrix(proj, 16.0f / 9.0f, 1.5707963f, 0.1f, 100.0f);
    qray::Matrix::Multiply(viewProj, view, proj);

    // With GetViewMatrix(0,0,0) + MakeProjectionMatrix (matrix[2*4+3] = -1), camera looks along -Z.
    const float inMin[3] = { -1.0f, -1.0f, -10.0f };
    const float inMax[3] = { 1.0f, 1.0f, -5.0f };
    Check(qray::rhi::RhiAccelStructs::IsWorldAabbInFrustum(viewProj, inMin, inMax),
          "AABB in front of camera must be in frustum");

    const float behindMin[3] = { -1.0f, -1.0f, 5.0f };
    const float behindMax[3] = { 1.0f, 1.0f, 15.0f };
    Check(!qray::rhi::RhiAccelStructs::IsWorldAabbInFrustum(viewProj, behindMin, behindMax),
          "AABB behind camera must be culled");

    const float sideMin[3] = { 40.0f, -1.0f, -10.0f };
    const float sideMax[3] = { 50.0f, 1.0f, -5.0f };
    Check(!qray::rhi::RhiAccelStructs::IsWorldAabbInFrustum(viewProj, sideMin, sideMax),
          "AABB far off-side must be culled");
}

void TestWaterMurkRayStatsFlag()
{
    qray::ShGlobalUniform u = {};
    u.reflectRefractMaxDepth = 2u;
    u.cameraMediaType = MEDIA_TYPE_VACUUM;
    u.transparencyFroxelBlendParams[1] = 1.0f;
    u.transparencyFroxelBlendParams[2] = 1.0f;
    u.debugShowFlags = 0u;
    Check(qray::RhiWaterMurkPass::IsActiveForUniform(&u),
          "above-water murk must be active when debugShowFlags == 0");

    u.debugShowFlags = static_cast<uint32_t>(DEBUG_SHOW_FLAG_RAY_STATS);
    Check(qray::RhiWaterMurkPass::IsActiveForUniform(&u),
          "above-water murk must stay active when only DEBUG_SHOW_FLAG_RAY_STATS is set");

    u.debugShowFlags = static_cast<uint32_t>(DEBUG_SHOW_FLAG_RAY_STATS | DEBUG_SHOW_FLAG_LUMA);
    Check(!qray::RhiWaterMurkPass::IsActiveForUniform(&u),
          "above-water murk must still disable for non-ray-stats debug views");
}

} // namespace

int main()
{
    TestAbiSizes();
    TestHalfGridParityDimensions();
    TestResolveDefaultsAndOverrides();
    TestCoplanarPoolMerging();
    TestBuildWaterCausticsPools();
    TestWorldAabbFrustumCull();
    TestWaterMurkRayStatsFlag();

    if (g_failures > 0)
    {
        std::fprintf(stderr, "%d water caustics CPU test(s) failed\n", g_failures);
        return 1;
    }

    std::printf("PASS: WaterCausticsTests passed\n");
    return 0;
}
