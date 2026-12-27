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

#include "Matrix.h"
#include "VisibilityChunkGraph.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace
{

constexpr float kPi = 3.14159265358979323846f;

bool Check(bool condition, const char *message)
{
    if (!condition)
    {
        std::fprintf(stderr, "FAIL: %s\n", message);
    }
    return condition;
}

void AppendQuadTris(std::vector<std::array<float, 9>> &tris,
                    const float p0[3], const float p1[3],
                    const float p2[3], const float p3[3])
{
    tris.push_back({ p0[0], p0[1], p0[2], p1[0], p1[1], p1[2], p2[0], p2[1], p2[2] });
    tris.push_back({ p0[0], p0[1], p0[2], p2[0], p2[1], p2[2], p3[0], p3[1], p3[2] });
}

void AppendWallX(std::vector<std::array<float, 9>> &tris,
                 float x, float y0, float y1, float z0, float z1)
{
    const float p0[3] = { x, y0, z0 };
    const float p1[3] = { x, y1, z0 };
    const float p2[3] = { x, y1, z1 };
    const float p3[3] = { x, y0, z1 };
    AppendQuadTris(tris, p0, p1, p2, p3);
}

void AppendWallY(std::vector<std::array<float, 9>> &tris,
                 float y, float x0, float x1, float z0, float z1)
{
    const float p0[3] = { x0, y, z0 };
    const float p1[3] = { x1, y, z0 };
    const float p2[3] = { x1, y, z1 };
    const float p3[3] = { x0, y, z1 };
    AppendQuadTris(tris, p0, p1, p2, p3);
}

struct Box3
{
    float minB[3];
    float maxB[3];
};

qray::VisibilityChunkInputGeom MakeGeom(uint32_t idx, const Box3 &box, uint32_t cluster = 0u)
{
    qray::VisibilityChunkInputGeom g = {};
    g.filter = 1u;
    g.localIndex = idx;
    g.aabbMin[0] = box.minB[0];
    g.aabbMin[1] = box.minB[1];
    g.aabbMin[2] = box.minB[2];
    g.aabbMax[0] = box.maxB[0];
    g.aabbMax[1] = box.maxB[1];
    g.aabbMax[2] = box.maxB[2];
    g.primaryCluster = cluster;
    g.isOpaqueOccluder = true;
    return g;
}

bool CheckMaskSetBits(const qray::VisibilityMask512 &a)
{
    if (!Check(a.Any() && a.PopCount() == 5u, "mask Any/PopCount failed"))
    {
        return false;
    }
    if (!Check(a.Test(0u) && a.Test(63u) && a.Test(64u), "mask low Test failed"))
    {
        return false;
    }
    return Check(a.Test(300u) && a.Test(511u) && !a.Test(512u) && !a.Test(999u),
                 "mask high/oob Test failed");
}

bool CheckMaskRoundTripAndCombine(const qray::VisibilityMask512 &a, const qray::VisibilityMask512 &b)
{
    uint32_t words[qray::kVisibilityChunkMaskWords] = {};
    a.ToUint32Words(words);
    qray::VisibilityMask512 roundTrip;
    roundTrip.FromUint32Words(words);
    bool bitsOk = (roundTrip.PopCount() == 5u);
    for (uint32_t bit : { 0u, 63u, 64u, 300u, 511u })
    {
        bitsOk = bitsOk && roundTrip.Test(bit);
    }
    if (!Check(bitsOk, "mask uint32[16] round-trip failed"))
    {
        return false;
    }
    roundTrip.AndWith(b);
    if (!Check(roundTrip.PopCount() == 1u && roundTrip.Test(64u), "mask AndWith failed"))
    {
        return false;
    }
    roundTrip.OrWith(b);
    roundTrip.Clear(64u);
    return Check(roundTrip.PopCount() == 1u && roundTrip.Test(128u) && !roundTrip.Test(64u),
                 "mask OrWith/Clear failed");
}

bool TestMask512Operations()
{
    qray::VisibilityMask512 a;
    qray::VisibilityMask512 b;
    if (!Check(!a.Any() && a.PopCount() == 0u, "fresh mask must be empty"))
    {
        return false;
    }

    a.Set(0u);
    a.Set(63u);
    a.Set(64u);
    a.Set(300u);
    a.Set(511u);
    a.Set(512u);
    a.Set(999u);
    if (!CheckMaskSetBits(a))
    {
        return false;
    }

    b.Set(64u);
    b.Set(128u);
    if (!Check(a.Intersects(b), "mask Intersects missed shared bit 64"))
    {
        return false;
    }
    return CheckMaskRoundTripAndCombine(a, b);
}

qray::FrustumPlanes BuildCameraFrustum(const float pos[3], float pitch, float yaw,
                                       float aspect, float fovYRad, float zNear, float zFar)
{
    float view[16] = {};
    float proj[16] = {};
    float vp[16] = {};
    qray::Matrix::GetViewMatrix(view, pos, pitch, yaw, 0.0f);
    qray::Matrix::MakeProjectionMatrix(proj, aspect, fovYRad, zNear, zFar);
    // Matrix::Multiply is row-major; multiplying (view, proj) produces column-major (proj * view).
    qray::Matrix::Multiply(vp, view, proj);
    return qray::FrustumPlanes::ExtractFrustumPlanes(vp);
}

bool CheckFrustumAabbs(const qray::FrustumPlanes &frustum)
{
    const float insideMin[3] = { -1.0f, -1.0f, -11.0f };
    const float insideMax[3] = { 1.0f, 1.0f, -9.0f };
    const float behindMin[3] = { -1.0f, -1.0f, 1.0f };
    const float behindMax[3] = { 1.0f, 1.0f, 3.0f };
    const float farOutMin[3] = { -1.0f, -1.0f, -60.0f };
    const float farOutMax[3] = { 1.0f, 1.0f, -52.0f };
    const float leftOutMin[3] = { -30.0f, -1.0f, -11.0f };
    const float leftOutMax[3] = { -25.0f, 1.0f, -9.0f };
    const float rightOutMin[3] = { 25.0f, -1.0f, -11.0f };
    const float rightOutMax[3] = { 30.0f, 1.0f, -9.0f };
    const float bottomOutMin[3] = { -1.0f, -20.0f, -11.0f };
    const float bottomOutMax[3] = { 1.0f, -15.0f, -9.0f };
    const float topOutMin[3] = { -1.0f, 15.0f, -11.0f };
    const float topOutMax[3] = { 1.0f, 20.0f, -9.0f };
    const float straddleFarMin[3] = { -1.0f, -1.0f, -55.0f };
    const float straddleFarMax[3] = { 1.0f, 1.0f, -45.0f };

    return Check(frustum.IntersectsAabb(insideMin, insideMax), "inside AABB culled") &&
           Check(!frustum.IntersectsAabb(behindMin, behindMax), "near/behind AABB not culled") &&
           Check(!frustum.IntersectsAabb(farOutMin, farOutMax), "far AABB not culled") &&
           Check(!frustum.IntersectsAabb(leftOutMin, leftOutMax), "left AABB not culled") &&
           Check(!frustum.IntersectsAabb(rightOutMin, rightOutMax), "right AABB not culled") &&
           Check(!frustum.IntersectsAabb(bottomOutMin, bottomOutMax), "bottom AABB not culled") &&
           Check(!frustum.IntersectsAabb(topOutMin, topOutMax), "top AABB not culled") &&
           Check(frustum.IntersectsAabb(straddleFarMin, straddleFarMax), "straddling far AABB culled");
}

bool CheckFrustumSpheres(const qray::FrustumPlanes &frustum)
{
    const float insideCenter[3] = { 0.0f, 0.0f, -10.0f };
    const float straddleLeftCenter[3] = { -18.5f, 0.0f, -10.0f };
    const float farSphere[3] = { 0.0f, 0.0f, -52.0f };
    const float nearSphere[3] = { 0.0f, 0.0f, 0.2f };
    return Check(frustum.IntersectsSphere(insideCenter, 1.0f), "inside sphere culled") &&
           Check(!frustum.IntersectsSphere(farSphere, 1.0f), "far sphere not culled") &&
           Check(!frustum.IntersectsSphere(nearSphere, 0.5f), "near sphere not culled") &&
           Check(frustum.IntersectsSphere(straddleLeftCenter, 2.0f), "straddling sphere culled");
}

bool CheckFrustumRotationAndInvalid()
{
    // Verify rotated camera looking down +X (yaw = -pi/2 in Matrix::GetViewMatrix).
    const float rotPos[3] = { 0.0f, 0.0f, 0.0f };
    const qray::FrustumPlanes rotFrustum =
        BuildCameraFrustum(rotPos, 0.0f, -kPi * 0.5f, 1.0f, kPi * 0.5f, 0.5f, 40.0f);
    const float plusX[3] = { 10.0f, 0.0f, 0.0f };
    const float minusX[3] = { -10.0f, 0.0f, 0.0f };
    const bool rotOk =
        Check(rotFrustum.valid &&
                  rotFrustum.IntersectsSphere(plusX, 1.0f) &&
                  !rotFrustum.IntersectsSphere(minusX, 1.0f),
              "rotated Vulkan frustum orientation failed");

    const float behindMin[3] = { -1.0f, -1.0f, 1.0f };
    const float behindMax[3] = { 1.0f, 1.0f, 3.0f };
    const float farSphere[3] = { 0.0f, 0.0f, -52.0f };
    const float zeroMat[16] = {};
    const qray::FrustumPlanes invalid = qray::FrustumPlanes::ExtractFrustumPlanes(zeroMat);
    const bool invalidOk =
        Check(!invalid.valid &&
                  invalid.IntersectsAabb(behindMin, behindMax) &&
                  invalid.IntersectsSphere(farSphere, 1.0f),
              "invalid frustum must be conservative");
    return rotOk && invalidOk;
}

bool TestFrustumPlanesVulkan()
{
    const float origin[3] = { 0.0f, 0.0f, 0.0f };
    const qray::FrustumPlanes frustum =
        BuildCameraFrustum(origin, 0.0f, 0.0f, 16.0f / 9.0f, kPi * 0.5f, 0.5f, 50.0f);
    if (!Check(frustum.valid, "valid Vulkan frustum rejected"))
    {
        return false;
    }
    return CheckFrustumAabbs(frustum) && CheckFrustumSpheres(frustum) && CheckFrustumRotationAndInvalid();
}

bool TestThresholds()
{
    qray::VisibilityChunkGraph graph;
    std::vector<uint32_t> chunkIds;

    std::vector<qray::VisibilityChunkInputGeom> tooFew = {
        MakeGeom(0u, { { 0.0f, 0.0f, 0.0f }, { 10.0f, 4.0f, 4.0f } }),
        MakeGeom(1u, { { 10.0f, 0.0f, 0.0f }, { 20.0f, 4.0f, 4.0f } }),
        MakeGeom(2u, { { 20.0f, 0.0f, 0.0f }, { 30.0f, 4.0f, 4.0f } }),
    };
    graph.Build(1u, tooFew, {}, chunkIds);
    if (!Check(!graph.IsCullingActive() && graph.GetChunkCount() == 0u && chunkIds.size() == 3u,
               "graph must stay inactive with < 4 geoms"))
    {
        return false;
    }

    std::vector<qray::VisibilityChunkInputGeom> tooSmall = {
        MakeGeom(0u, { { 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f } }),
        MakeGeom(1u, { { 1.0f, 0.0f, 0.0f }, { 2.0f, 1.0f, 1.0f } }),
        MakeGeom(2u, { { 2.0f, 0.0f, 0.0f }, { 3.0f, 1.0f, 1.0f } }),
        MakeGeom(3u, { { 2.5f, 0.0f, 0.0f }, { 3.5f, 1.0f, 1.0f } }),
    };
    graph.Build(2u, tooSmall, {}, chunkIds);
    return Check(!graph.IsCullingActive() && graph.GetChunkCount() == 0u,
                 "graph must stay inactive when world extent < 4 m");
}

struct FourRoomSetup
{
    std::vector<qray::VisibilityChunkInputGeom> geoms;
    std::vector<std::array<float, 9>> occluders;
};

FourRoomSetup BuildFourRooms(bool clustered, bool zeroThicknessWallC)
{
    FourRoomSetup s;
    const uint32_t cA = clustered ? 1u : 0u;
    const uint32_t cB = clustered ? 2u : 0u;
    const uint32_t cC = clustered ? 3u : 0u;
    const uint32_t cD = clustered ? 4u : 0u;
    const float cMinY = zeroThicknessWallC ? 6.0f : 6.2f;
    const float cMaxY = zeroThicknessWallC ? 12.0f : 12.2f;
    const float wallCY = zeroThicknessWallC ? 6.0f : 6.1f;

    // Room A: [0,6]x[0,6]x[0,4]
    s.geoms.push_back(MakeGeom(0u, { { 0.0f, 0.0f, 0.0f }, { 6.0f, 6.0f, 4.0f } }, cA));
    // Room B behind doorway gap at x = 6.1 (room sits at [12,18] to test > 4 m hysteresis).
    s.geoms.push_back(MakeGeom(1u, { { 12.0f, 0.0f, 0.0f }, { 18.0f, 6.0f, 4.0f } }, cB));
    // Room C behind solid static wall along Y.
    s.geoms.push_back(MakeGeom(2u, { { 0.0f, cMinY, 0.0f }, { 6.0f, cMaxY, 4.0f } }, cC));
    // Room D down open corridor along -X.
    s.geoms.push_back(MakeGeom(3u, { { -12.0f, 0.0f, 0.0f }, { -6.0f, 6.0f, 4.0f } }, cD));

    // Doorway wall between A and B at x = 6.1: gap y in [2.0, 4.0], z in [0.0, 2.5].
    AppendWallX(s.occluders, 6.1f, -1.0f, 2.0f, -0.5f, 4.5f);
    AppendWallX(s.occluders, 6.1f, 4.0f, 7.0f, -0.5f, 4.5f);
    AppendWallX(s.occluders, 6.1f, 2.0f, 4.0f, 2.5f, 4.5f);
    // Solid static wall between A and C (no gaps; extends to cover B's side too so no diagonal leak).
    AppendWallY(s.occluders, wallCY, -13.0f, 19.0f, -1.0f, 5.0f);
    return s;
}

bool AreFourChunksDistinct(const std::vector<uint32_t> &chunkIds)
{
    const uint32_t a = chunkIds[0];
    const uint32_t b = chunkIds[1];
    const uint32_t c = chunkIds[2];
    const uint32_t d = chunkIds[3];
    return a != b && a != c && a != d && b != c && b != d && c != d;
}

bool CheckFourRoomEdges(const qray::VisibilityChunkSnapshot &snap, const std::vector<uint32_t> &chunkIds)
{
    const uint32_t a = chunkIds[0];
    const uint32_t b = chunkIds[1];
    const uint32_t c = chunkIds[2];
    const uint32_t d = chunkIds[3];
    return Check(snap.connectivity[a].Test(a), "chunk A must connect to itself") &&
           Check(snap.connectivity[a].Test(b) && snap.connectivity[b].Test(a),
                 "A and B (door gap) must be mutually connected") &&
           Check(snap.connectivity[a].Test(d) && snap.connectivity[d].Test(a),
                 "A and D (open corridor) must be mutually connected") &&
           Check(!snap.connectivity[a].Test(c) && !snap.connectivity[c].Test(a),
                 "A and C (solid static wall) must NOT be connected");
}

bool CheckFourRoomConnectivity(bool clustered, bool zeroThicknessWallC)
{
    const FourRoomSetup setup = BuildFourRooms(clustered, zeroThicknessWallC);
    qray::VisibilityChunkGraph graph;
    std::vector<uint32_t> chunkIds;
    graph.Build(10u, setup.geoms, setup.occluders, chunkIds);

    if (!Check(graph.IsCullingActive() && graph.GetChunkCount() == 4u && chunkIds.size() == 4u,
               "expected 4 active chunks for 4-room map"))
    {
        return false;
    }

    const qray::VisibilityChunkSnapshot snap = graph.GetSnapshot();
    return Check(AreFourChunksDistinct(chunkIds), "4 rooms did not map to 4 distinct chunks") &&
           CheckFourRoomEdges(snap, chunkIds);
}

bool CheckInitialWakeAndHold(qray::VisibilityChunkGraph &graph, const float camPos[3],
                             const qray::FrustumPlanes &frustum, const std::vector<uint32_t> &chunkIds)
{
    const uint32_t a = chunkIds[0], b = chunkIds[1], c = chunkIds[2], d = chunkIds[3];
    const uint32_t emptyWords[qray::kVisibilityChunkMaskWords] = {};
    const std::vector<std::array<float, 6>> noMovers;

    // Frame 0: camera enters A -> wakes A, B, D; C remains culled.
    graph.UpdateFrameVisibility(camPos, frustum, emptyWords, false, noMovers, 0u);
    qray::VisibilityChunkSnapshot snap = graph.GetSnapshot();
    if (!Check(snap.activeMask.Test(a) && snap.activeMask.Test(b) &&
                   snap.activeMask.Test(d) && !snap.activeMask.Test(c),
               "initial camera entry wake mask mismatch"))
    {
        return false;
    }

    // Frames 1..23: B stays held by 24-frame hysteresis.
    for (uint32_t f = 1u; f < qray::kVisibilityHysteresisFrames; ++f)
    {
        graph.UpdateFrameVisibility(camPos, frustum, emptyWords, false, noMovers, f);
    }
    snap = graph.GetSnapshot();
    return Check(snap.activeMask.Test(b) && snap.activeMask.Test(a) && snap.activeMask.Test(d),
                 "chunk B decayed before 24 frames");
}

bool CheckExpiryAndGpuRefresh(qray::VisibilityChunkGraph &graph, const float camPos[3],
                              const qray::FrustumPlanes &frustum, const std::vector<uint32_t> &chunkIds)
{
    const uint32_t a = chunkIds[0], b = chunkIds[1], c = chunkIds[2], d = chunkIds[3];
    const uint32_t emptyWords[qray::kVisibilityChunkMaskWords] = {};
    const std::vector<std::array<float, 6>> noMovers;

    // Frame 24: B cleanly expires to 0.
    graph.UpdateFrameVisibility(camPos, frustum, emptyWords, false, noMovers, 24u);
    const qray::VisibilityChunkSnapshot snap = graph.GetSnapshot();
    if (!Check(!snap.activeMask.Test(b) && snap.activeMask.Test(a) &&
                   snap.activeMask.Test(d) && !snap.activeMask.Test(c),
               "chunk B did not cull cleanly on frame 24"))
    {
        return false;
    }

    // Frame 25: GPU feedback bitmask refreshes B back to 24 frames.
    qray::VisibilityMask512 gpuMask;
    gpuMask.Set(b);
    uint32_t gpuWords[qray::kVisibilityChunkMaskWords] = {};
    gpuMask.ToUint32Words(gpuWords);
    graph.UpdateFrameVisibility(camPos, frustum, gpuWords, true, noMovers, 25u);
    if (!Check(graph.GetSnapshot().activeMask.Test(b), "GPU feedback failed to refresh B"))
    {
        return false;
    }

    // Expire B again over 24 frames without GPU feedback.
    for (uint32_t f = 26u; f <= 49u; ++f)
    {
        graph.UpdateFrameVisibility(camPos, frustum, emptyWords, false, noMovers, f);
    }
    return Check(!graph.GetSnapshot().activeMask.Test(b), "chunk B failed to expire after GPU refresh");
}

bool CheckDirtyMoverAndClosedDoor(qray::VisibilityChunkGraph &graph, const float camPos[3],
                                  const qray::FrustumPlanes &frustum, const std::vector<uint32_t> &chunkIds)
{
    const uint32_t a = chunkIds[0], b = chunkIds[1], c = chunkIds[2];
    const uint32_t emptyWords[qray::kVisibilityChunkMaskWords] = {};
    const std::vector<std::array<float, 6>> noMovers;

    // Frame 50: sliding door AABB near B wakes B immediately while C stays culled.
    const std::vector<std::array<float, 6>> doorMovers = {
        { 11.8f, 2.0f, 0.0f, 12.2f, 4.0f, 2.5f },
    };
    graph.UpdateFrameVisibility(camPos, frustum, emptyWords, false, doorMovers, 50u);
    const qray::VisibilityChunkSnapshot snap = graph.GetSnapshot();
    if (!Check(snap.activeMask.Test(b) && !snap.activeMask.Test(c),
               "dirty mover did not wake B cleanly without waking C"))
    {
        return false;
    }

    // Closed dynamic door in front of camera with live GPU feedback reporting B unseen:
    // B must decay cleanly after 24 frames even though B is connected & inside frustum.
    const qray::FrustumPlanes towardB =
        BuildCameraFrustum(camPos, 0.0f, -kPi * 0.5f, 16.0f / 9.0f, kPi * 0.5f, 0.5f, 30.0f);
    for (uint32_t f = 51u; f <= 74u; ++f)
    {
        graph.UpdateFrameVisibility(camPos, towardB, emptyWords, true, noMovers, f);
    }
    return Check(!graph.GetSnapshot().activeMask.Test(b) && graph.GetSnapshot().activeMask.Test(a),
                 "connected room B behind closed door must decay when GPU feedback omits it");
}

bool CheckLightChunkMasks(const qray::VisibilityChunkGraph &graph, const std::vector<uint32_t> &chunkIds)
{
    const uint32_t a = chunkIds[0], b = chunkIds[1], c = chunkIds[2], d = chunkIds[3];
    // Light chunk mask blocks through solid wall into C, but unbounded reach ignores wall blocking.
    const float lightOrigin[3] = { 3.0f, 3.0f, 2.0f };
    const qray::VisibilityMask512 boundedLight = graph.ComputeLightChunkMask(lightOrigin, 15.0f);
    const qray::VisibilityMask512 unboundedLight = graph.ComputeLightChunkMask(lightOrigin, 250.0f);
    const float outsideOrigin[3] = { 3.0f, 3.0f, 20.0f };
    const qray::VisibilityMask512 outsideLight = graph.ComputeLightChunkMask(outsideOrigin, 25.0f);

    return Check(boundedLight.Test(a) && boundedLight.Test(b) && boundedLight.Test(d) &&
                     !boundedLight.Test(c),
                 "bounded light mask leaked through solid static wall into C") &&
           Check(unboundedLight.Test(c), "unbounded light reach >= 200 m should keep C") &&
           Check(outsideLight.Test(c), "light outside all chunks should use sphere mask");
}

bool TestHysteresisGpuAndDirtyMover()
{
    const FourRoomSetup setup = BuildFourRooms(true, false);
    qray::VisibilityChunkGraph graph;
    std::vector<uint32_t> chunkIds;
    graph.Build(42u, setup.geoms, setup.occluders, chunkIds);

    // Camera sits inside Room A at y = 1.5 (> 4.0 m from Room C's solid wall at y = 6.2)
    // looking toward -X (Room D), so Room B (+X) is behind the camera.
    const float camPos[3] = { 2.0f, 1.5f, 2.0f };
    const qray::FrustumPlanes frustum =
        BuildCameraFrustum(camPos, 0.0f, kPi * 0.5f, 16.0f / 9.0f, kPi * 0.5f, 0.5f, 30.0f);
    return CheckInitialWakeAndHold(graph, camPos, frustum, chunkIds) &&
           CheckExpiryAndGpuRefresh(graph, camPos, frustum, chunkIds) &&
           CheckDirtyMoverAndClosedDoor(graph, camPos, frustum, chunkIds) &&
           CheckLightChunkMasks(graph, chunkIds);
}

bool TestLargeChunkCap()
{
    std::vector<qray::VisibilityChunkInputGeom> clustered;
    std::vector<qray::VisibilityChunkInputGeom> clusterless;
    clustered.reserve(700u);
    clusterless.reserve(700u);
    for (uint32_t i = 0u; i < 700u; ++i)
    {
        const float x = float(i) * 2.0f;
        clustered.push_back(MakeGeom(i, { { x, 0.0f, 0.0f }, { x + 1.5f, 4.0f, 4.0f } }, i + 1u));
        clusterless.push_back(MakeGeom(i, { { x, 0.0f, 0.0f }, { x + 1.5f, 4.0f, 4.0f } }, 0u));
    }
    qray::VisibilityChunkGraph graph;
    std::vector<uint32_t> chunkIds;

    graph.Build(100u, clustered, {}, chunkIds);
    const bool clusteredOk = Check(graph.IsCullingActive() &&
                                       graph.GetChunkCount() > 0u &&
                                       graph.GetChunkCount() <= qray::kMaxVisibilityChunks,
                                   "clustered build exceeded 512-chunk cap");

    graph.Build(101u, clusterless, {}, chunkIds);
    const bool clusterlessOk = Check(graph.IsCullingActive() &&
                                         graph.GetChunkCount() > 0u &&
                                         graph.GetChunkCount() <= qray::kMaxVisibilityChunks,
                                     "clusterless build exceeded 512-chunk cap");
    return clusteredOk && clusterlessOk;
}

bool TestMapWideBatchFallback()
{
    std::vector<qray::VisibilityChunkInputGeom> geoms;
    geoms.reserve(12u);
    for (uint32_t i = 0u; i < 12u; ++i)
    {
        const float pad = float(i % 4u) * 2.0f;
        geoms.push_back(MakeGeom(i, { { pad, 0.0f, 0.0f }, { 40.0f - pad, 16.0f, 8.0f } }, 0u));
    }
    qray::VisibilityChunkGraph graph;
    std::vector<uint32_t> chunkIds;
    graph.Build(200u, geoms, {}, chunkIds);
    return Check(!graph.IsCullingActive(),
                 "map-wide overlapping texture batches must fall back to monolithic BLAS") &&
           Check(graph.GetChunkCount() == 0u,
                 "monolithic fallback must report 0 chunks");
}

} // namespace

int main()
{
    const bool ok = TestMask512Operations() &&
                    TestFrustumPlanesVulkan() &&
                    TestThresholds() &&
                    CheckFourRoomConnectivity(false, false) &&
                    CheckFourRoomConnectivity(true, false) &&
                    CheckFourRoomConnectivity(false, true) &&
                    TestHysteresisGpuAndDirtyMover() &&
                    TestLargeChunkCap() &&
                    TestMapWideBatchFallback();
    if (!ok)
    {
        return 1;
    }
    std::printf("VisibilityChunkGraphTests PASS\n");
    return 0;
}
