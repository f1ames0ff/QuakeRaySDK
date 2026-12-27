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

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

#include "LightManager.h"
#include "VisibilityChunkGraph.h"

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

void AppendQuad(std::vector<std::array<float, 9>> &tris,
                const std::array<float, 3> &a,
                const std::array<float, 3> &b,
                const std::array<float, 3> &c,
                const std::array<float, 3> &d)
{
    tris.push_back({ a[0], a[1], a[2], b[0], b[1], b[2], c[0], c[1], c[2] });
    tris.push_back({ a[0], a[1], a[2], c[0], c[1], c[2], d[0], d[1], d[2] });
}

void AppendRoomGeoms(std::vector<qray::VisibilityChunkInputGeom> &geoms,
                     uint32_t cluster,
                     float xMin,
                     float xMax)
{
    for (uint32_t i = 0u; i < 2u; ++i)
    {
        qray::VisibilityChunkInputGeom g = {};
        g.localIndex = static_cast<uint32_t>(geoms.size());
        g.aabbMin[0] = xMin;
        g.aabbMin[1] = 0.0f;
        g.aabbMin[2] = 0.0f;
        g.aabbMax[0] = xMax;
        g.aabbMax[1] = 4.0f;
        g.aabbMax[2] = 4.0f;
        g.primaryCluster = cluster;
        g.isOpaqueOccluder = true;
        geoms.push_back(g);
    }
}

struct ThreeRoomScene
{
    qray::VisibilityChunkGraph graph;
    uint32_t chunkA = 0u;
    uint32_t chunkB = 0u;
    uint32_t chunkC = 0u;
};

ThreeRoomScene BuildThreeRoomScene()
{
    // Room B [-10, -6] | solid wall at x=-5 | Room A [0, 4] | door frame at x=7 | Room C [9.5, 13.5]
    std::vector<qray::VisibilityChunkInputGeom> geoms;
    AppendRoomGeoms(geoms, 1u, 0.0f, 4.0f);
    AppendRoomGeoms(geoms, 2u, -10.0f, -6.0f);
    AppendRoomGeoms(geoms, 3u, 9.5f, 13.5f);

    std::vector<std::array<float, 9>> occluders;
    // Solid static wall separating Room A and Room B.
    AppendQuad(occluders, { -5.0f, -20.0f, -20.0f }, { -5.0f, 20.0f, -20.0f },
               { -5.0f, 20.0f, 20.0f }, { -5.0f, -20.0f, 20.0f });

    // Static wall frame between Room A and Room C with an open center gap for a dynamic door.
    AppendQuad(occluders, { 7.0f, -20.0f, -20.0f }, { 7.0f, 1.2f, -20.0f },
               { 7.0f, 1.2f, 20.0f }, { 7.0f, -20.0f, 20.0f });
    AppendQuad(occluders, { 7.0f, 2.8f, -20.0f }, { 7.0f, 20.0f, -20.0f },
               { 7.0f, 20.0f, 20.0f }, { 7.0f, 2.8f, 20.0f });
    AppendQuad(occluders, { 7.0f, 1.2f, -20.0f }, { 7.0f, 2.8f, -20.0f },
               { 7.0f, 2.8f, 1.2f }, { 7.0f, 1.2f, 1.2f });
    AppendQuad(occluders, { 7.0f, 1.2f, 2.8f }, { 7.0f, 2.8f, 2.8f },
               { 7.0f, 2.8f, 20.0f }, { 7.0f, 1.2f, 20.0f });

    ThreeRoomScene scene;
    std::vector<uint32_t> chunkIds;
    scene.graph.Build(1u, geoms, occluders, chunkIds);
    scene.chunkA = chunkIds[0];
    scene.chunkB = chunkIds[2];
    scene.chunkC = chunkIds[4];
    return scene;
}

qray::FrustumPlanes MakeNegativeXFrustum()
{
    // Valid frustum whose visible half-space is strictly behind x = 0 (far away from Room C at x >= 9.5).
    qray::FrustumPlanes f = {};
    f.valid = true;
    for (int p = 0; p < 6; ++p)
    {
        f.planes[p][0] = -1.0f;
        f.planes[p][3] = 0.0f;
    }
    return f;
}

void TestWallIsolationAndDoorGap()
{
    ThreeRoomScene scene = BuildThreeRoomScene();
    qray::VisibilityChunkSnapshot snap = scene.graph.GetSnapshot();
    Check(snap.cullingActive, "chunk graph culling must be active");
    Check(snap.chunkCount == 3u, "3-room scene must produce exactly 3 chunks");
    Check(scene.chunkA != scene.chunkB && scene.chunkA != scene.chunkC && scene.chunkB != scene.chunkC,
          "all three rooms must map to distinct chunk IDs");
    Check(snap.connectivity != nullptr, "connectivity array must be populated");
    if (snap.connectivity == nullptr)
    {
        return;
    }

    Check(!snap.connectivity[scene.chunkA].Test(scene.chunkB), "solid wall must disconnect Room A and Room B");
    Check(!snap.connectivity[scene.chunkB].Test(scene.chunkA), "solid wall must disconnect Room B and Room A");
    Check(snap.connectivity[scene.chunkA].Test(scene.chunkC), "dynamic door gap must leave A and C connected");
    Check(snap.connectivity[scene.chunkC].Test(scene.chunkA), "dynamic door gap must leave C and A connected");

    // Room B light whose sphere reaches into Room A spatially, but static wall blocks connectivity.
    const float roomBLight[3] = { -6.5f, 2.0f, 2.0f };
    const qray::VisibilityMask512 maskB = qray::ComputeLightChunkReachMask(snap, roomBLight, 8.0f, false);
    Check(maskB.Test(scene.chunkB), "Room B light must include its own chunk");
    Check(!maskB.Test(scene.chunkA), "Room B light must not leak into Room A through solid wall");

    snap.activeMask = {};
    snap.activeMask.Set(scene.chunkA);
    Check(!maskB.Intersects(snap.activeMask), "Room B light must be culled when only Room A is active");

    // Room C light confined inside Room C: culled while C is inactive, unculled immediately when C wakes.
    const float roomCLight[3] = { 13.0f, 2.0f, 2.0f };
    const qray::VisibilityMask512 maskC = qray::ComputeLightChunkReachMask(snap, roomCLight, 3.0f, false);
    Check(maskC.Test(scene.chunkC), "Room C light must include its own chunk");
    Check(!maskC.Test(scene.chunkA), "short-reach Room C light must stay within Room C");
    Check(!maskC.Intersects(snap.activeMask), "Room C light must be culled while Room C is inactive");

    snap.activeMask.Set(scene.chunkC);
    Check(maskC.Intersects(snap.activeMask), "Room C light must become visible immediately when C is active");

    // Room C doorway light reaching across the dynamic door gap must include Room A via static connectivity.
    const float roomCDoorLight[3] = { 10.0f, 2.0f, 2.0f };
    const qray::VisibilityMask512 maskCDoor = qray::ComputeLightChunkReachMask(snap, roomCDoorLight, 7.0f, false);
    Check(maskCDoor.Test(scene.chunkC), "doorway light must include Room C");
    Check(maskCDoor.Test(scene.chunkA), "doorway light across dynamic door gap must include connected Room A");
}

void TestHysteresisAndDoorWake()
{
    ThreeRoomScene scene = BuildThreeRoomScene();
    const float camA[3] = { 2.0f, 2.0f, 2.0f };
    const qray::FrustumPlanes negX = MakeNegativeXFrustum();
    const uint32_t zeroGpu[qray::kVisibilityChunkMaskWords] = {};
    const std::vector<std::array<float, 6>> noMovers;

    for (uint32_t frame = 1u; frame <= qray::kVisibilityHysteresisFrames + 2u; ++frame)
    {
        scene.graph.UpdateFrameVisibility(camA, negX, zeroGpu, false, noMovers, frame);
    }

    const float roomCLight[3] = { 13.0f, 2.0f, 2.0f };
    qray::VisibilityChunkSnapshot snap = scene.graph.GetSnapshot();
    const qray::VisibilityMask512 maskC = qray::ComputeLightChunkReachMask(snap, roomCLight, 3.0f, false);
    Check(!snap.activeMask.Test(scene.chunkC), "Room C must decay inactive after hysteresis frames");
    Check(!maskC.Intersects(snap.activeMask), "Room C light must be culled after Room C decays inactive");

    const std::vector<std::array<float, 6>> doorMover = { { 6.8f, 1.2f, 1.2f, 7.2f, 2.8f, 2.8f } };
    scene.graph.UpdateFrameVisibility(camA, negX, zeroGpu, false, doorMover, qray::kVisibilityHysteresisFrames + 3u);
    snap = scene.graph.GetSnapshot();
    Check(snap.activeMask.Test(scene.chunkC), "moving dynamic door must wake Room C");
    Check(maskC.Intersects(snap.activeMask), "Room C light must wake immediately when door wakes Room C");
}

void TestGlobalAndFallbackMasks()
{
    ThreeRoomScene scene = BuildThreeRoomScene();
    const qray::VisibilityChunkSnapshot snap = scene.graph.GetSnapshot();
    const float pos[3] = { 13.0f, 2.0f, 2.0f };

    const qray::VisibilityMask512 globalFlag = qray::ComputeLightChunkReachMask(snap, pos, 1.0f, true);
    Check(globalFlag.PopCount() == qray::kMaxVisibilityChunks, "directional/global light must return all-1 mask");

    const qray::VisibilityMask512 reach200 = qray::ComputeLightChunkReachMask(snap, pos, 200.0f, false);
    Check(reach200.PopCount() == qray::kMaxVisibilityChunks, "reach == 200m light must return all-1 mask");

    const qray::VisibilityMask512 reachInf = qray::ComputeLightChunkReachMask(
        snap, pos, std::numeric_limits<float>::infinity(), false);
    Check(reachInf.PopCount() == qray::kMaxVisibilityChunks, "non-finite reach light must return all-1 mask");

    const float nanPos[3] = { std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f };
    const qray::VisibilityMask512 badPos = qray::ComputeLightChunkReachMask(snap, nanPos, 4.0f, false);
    Check(badPos.PopCount() == qray::kMaxVisibilityChunks, "non-finite origin light must return all-1 mask");

    qray::VisibilityChunkSnapshot inactiveSnap = snap;
    inactiveSnap.cullingActive = false;
    const qray::VisibilityMask512 inactiveMask = qray::ComputeLightChunkReachMask(inactiveSnap, pos, 2.0f, false);
    Check(inactiveMask.PopCount() == qray::kMaxVisibilityChunks, "inactive snapshot must return all-1 mask");

    // Gap light outside all chunks expanded by 0.5m falls back to pure sphereMask.
    const float gapLight[3] = { 6.75f, 2.0f, 2.0f };
    const qray::VisibilityMask512 gapMask = qray::ComputeLightChunkReachMask(snap, gapLight, 2.5f, false);
    Check(gapMask.Test(scene.chunkA) && gapMask.Test(scene.chunkC), "gap light must include chunks within sphere");
    Check(!gapMask.Test(scene.chunkB), "gap light must exclude far chunk B");

    // Light just outside Room C within 0.5m AABB expansion gets Room C as home chunk.
    const float nearCLight[3] = { 9.1f, 2.0f, 2.0f };
    const qray::VisibilityMask512 nearCMask = qray::ComputeLightChunkReachMask(snap, nearCLight, 0.2f, false);
    Check(nearCMask.Test(scene.chunkC), "light within 0.5m pad of Room C must keep Room C in home mask");

    // Light completely outside all static chunks (e.g., dynamic-only room or exterior) must never be culled.
    const float outsideLight[3] = { 60.0f, 2.0f, 2.0f };
    const qray::VisibilityMask512 outsideMask = qray::ComputeLightChunkReachMask(snap, outsideLight, 10.0f, false);
    Check(outsideMask.PopCount() == qray::kMaxVisibilityChunks,
          "light completely outside all static chunks must return all-1 mask");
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
    Check(reachSmall < qray::kGlobalLightReachMeters,
          "0.2x0.2m planar area light reach must enable chunk culling");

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
    TestWallIsolationAndDoorGap();
    TestHysteresisAndDoorWake();
    TestGlobalAndFallbackMasks();
    TestPlanarAreaLightAutoReach();

    if (g_failures != 0)
    {
        std::fprintf(stderr, "LightChunkCullingTests: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("LightChunkCullingTests: ALL PASSED\n");
    return 0;
}
