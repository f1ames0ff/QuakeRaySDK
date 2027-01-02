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

#include "VisibilityZoneGraph.h"

#include <array>
#include <cstdio>
#include <vector>

namespace
{

using qray::VisibilityPortalMetric;
using qray::VisibilityZoneFrameState;
using qray::VisibilityZoneGraph;
using qray::VisibilityZoneLightQuery;
using qray::VisibilityZoneMetric;
using qray::ZoneBitset;

int g_failures = 0;

bool Check(bool cond, const char *what)
{
    if (!cond)
    {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
        return false;
    }
    return true;
}

VisibilityZoneMetric MakeZone(float x0, float y0, float z0,
                              float x1, float y1, float z1,
                              QrVisibilityZoneFlags flags = 0u)
{
    VisibilityZoneMetric z = {};
    z.aabbMin[0] = x0;
    z.aabbMin[1] = y0;
    z.aabbMin[2] = z0;
    z.aabbMax[0] = x1;
    z.aabbMax[1] = y1;
    z.aabbMax[2] = z1;
    z.flags = flags;
    return z;
}

VisibilityPortalMetric MakePortal(uint32_t a, uint32_t b,
                                  float x0, float y0, float z0,
                                  float x1, float y1, float z1,
                                  QrVisibilityPortalFlags flags = 0u,
                                  bool hasBounds = true)
{
    VisibilityPortalMetric p = {};
    p.zoneA = a;
    p.zoneB = b;
    p.aabbMin[0] = x0;
    p.aabbMin[1] = y0;
    p.aabbMin[2] = z0;
    p.aabbMax[0] = x1;
    p.aabbMax[1] = y1;
    p.aabbMax[2] = z1;
    p.flags = flags;
    p.hasBounds = hasBounds;
    return p;
}

VisibilityZoneLightQuery MakeLight(float x, float y, float z, float radius, float reach)
{
    VisibilityZoneLightQuery q = {};
    q.origin[0] = x;
    q.origin[1] = y;
    q.origin[2] = z;
    q.radius = radius;
    q.reach = reach;
    return q;
}

void SetPvsBit(std::vector<uint8_t> &matrix, uint32_t stride, uint32_t a, uint32_t b)
{
    matrix[size_t(a) * stride + (b >> 3u)] |= static_cast<uint8_t>(1u << (b & 7u));
}

void TestPortalChainBfs()
{
    VisibilityZoneGraph graph;
    const std::vector<VisibilityZoneMetric> zones = {
        MakeZone(-4.0f, -2.0f, 0.0f, 0.0f, 2.0f, 3.0f),
        MakeZone(0.0f, -2.0f, 0.0f, 4.0f, 2.0f, 3.0f),
        MakeZone(4.0f, -2.0f, 0.0f, 8.0f, 2.0f, 3.0f),
    };
    const std::vector<VisibilityPortalMetric> portals = {
        MakePortal(0u, 1u, -0.02f, -1.0f, 0.0f, 0.02f, 1.0f, 2.2f, QR_VISIBILITY_PORTAL_CLOSED_BIT),
        MakePortal(1u, 2u, 3.98f, -1.0f, 0.0f, 4.02f, 1.0f, 2.2f, QR_VISIBILITY_PORTAL_CLOSED_BIT),
    };
    Check(graph.UploadTopology(zones, portals, nullptr, 0u, {}, QR_VISIBILITY_TOPOLOGY_CULL_ALL_BITS),
          "PortalChainBfs upload");

    const float camA[3] = { -2.0f, 0.0f, 1.5f };
    VisibilityZoneFrameState st;
    graph.EvaluateFrame(camA, {}, st);
    Check(st.active && !st.failSafeAllActive, "PortalChainBfs active");
    Check(st.openReachableZones.Test(0u) && !st.openReachableZones.Test(1u) && !st.openReachableZones.Test(2u),
          "PortalChainBfs P0 closed isolates B and C");

    ZoneBitset surv;
    ZoneBitset bridge;
    surv.Resize(3u);
    bridge.Resize(3u);
    Check(graph.IsLightVisible(st, MakeLight(-2.0f, 0.0f, 2.0f, 0.2f, 5.0f), surv, bridge),
          "PortalChainBfs light A visible");
    Check(!graph.IsLightVisible(st, MakeLight(2.0f, 0.0f, 2.0f, 0.2f, 5.0f), surv, bridge),
          "PortalChainBfs light B culled");
    Check(!graph.IsLightVisible(st, MakeLight(6.0f, 0.0f, 2.0f, 0.2f, 5.0f), surv, bridge),
          "PortalChainBfs light C culled");

    const uint32_t idx0 = 0u;
    const QrVisibilityPortalFlags openFlag = 0u;
    Check(graph.SetPortalStates(&idx0, &openFlag, 1u), "PortalChainBfs open P0");
    graph.EvaluateFrame(camA, {}, st);
    Check(st.openReachableZones.Test(0u) && st.openReachableZones.Test(1u) && !st.openReachableZones.Test(2u),
          "PortalChainBfs P0 open keeps C sealed behind P1");
}

void TestAutoBlockerSingleAndDoubleDoor()
{
    VisibilityZoneGraph graph;
    const std::vector<VisibilityZoneMetric> zones = {
        MakeZone(-4.0f, -2.0f, 0.0f, 0.0f, 2.0f, 3.0f),
        MakeZone(0.0f, -2.0f, 0.0f, 4.0f, 2.0f, 3.0f),
    };
    const std::vector<VisibilityPortalMetric> portals = {
        MakePortal(0u, 1u, -0.02f, -1.0f, 0.0f, 0.02f, 1.0f, 2.2f,
                   QR_VISIBILITY_PORTAL_AUTO_BLOCKER_BIT),
    };
    Check(graph.UploadTopology(zones, portals, nullptr, 0u, {}, QR_VISIBILITY_TOPOLOGY_CULL_ALL_BITS),
          "AutoBlocker upload");

    const float camA[3] = { -2.0f, 0.0f, 1.5f };
    VisibilityZoneFrameState st;

    // Empty blocker list keeps portal open (glass or open door).
    graph.EvaluateFrame(camA, {}, st);
    Check(st.closedPortals == 0u && st.openReachableZones.Test(1u), "AutoBlocker empty keeps open");

    // Single opaque door seals portal and remains protected as visible geometry.
    const std::vector<std::array<float, 6>> singleDoor = {
        { -0.03f, -1.05f, -0.05f, 0.03f, 1.05f, 2.25f },
    };
    graph.EvaluateFrame(camA, singleDoor, st);
    Check(st.closedPortals == 1u && !st.openReachableZones.Test(1u), "AutoBlocker single door seals");
    const float doorMin[3] = { -0.03f, -1.05f, 0.0f };
    const float doorMax[3] = { 0.03f, 1.05f, 2.2f };
    Check(graph.IsWorldAabbVisible(st, doorMin, doorMax, st.activeGeomZones, true),
          "AutoBlocker closed door itself remains visible");

    // Double sliding door leaves meeting seamlessly seal portal.
    const std::vector<std::array<float, 6>> doubleDoorClosed = {
        { -0.03f, -1.05f, 0.0f, 0.03f, 0.0f, 2.25f },
        { -0.03f, 0.0f, 0.0f, 0.03f, 1.05f, 2.25f },
    };
    graph.EvaluateFrame(camA, doubleDoorClosed, st);
    Check(st.closedPortals == 1u && !st.openReachableZones.Test(1u), "AutoBlocker double door seals");

    // Sliding one leaf open by 0.01 m (1 cm crack) opens portal immediately.
    const std::vector<std::array<float, 6>> doubleDoorCrack = {
        { -0.03f, -1.05f, 0.0f, 0.03f, -0.01f, 2.25f },
        { -0.03f, 0.0f, 0.0f, 0.03f, 1.05f, 2.25f },
    };
    graph.EvaluateFrame(camA, doubleDoorCrack, st);
    Check(st.closedPortals == 0u && st.openReachableZones.Test(1u),
          "AutoBlocker 1cm crack opens portal");
}

void TestOverlappingLShapeAndExplicitZones()
{
    VisibilityZoneGraph graph;
    const std::vector<VisibilityZoneMetric> zones = {
        MakeZone(-4.0f, -2.0f, 0.0f, 2.0f, 2.0f, 3.0f),
        MakeZone(0.0f, -2.0f, 0.0f, 4.0f, 4.0f, 3.0f),
    };
    const std::vector<VisibilityPortalMetric> portals = {
        MakePortal(0u, 1u, -0.02f, -1.0f, 0.0f, 0.02f, 1.0f, 2.2f, QR_VISIBILITY_PORTAL_CLOSED_BIT),
    };
    Check(graph.UploadTopology(zones, portals, nullptr, 0u, {}, QR_VISIBILITY_TOPOLOGY_CULL_ALL_BITS),
          "OverlappingLShape upload");
    Check(graph.SetCameraZone(0u), "SetCameraZone 0");

    const float overlapPt[3] = { 1.0f, 0.0f, 1.5f };
    VisibilityZoneFrameState st;
    graph.EvaluateFrame(overlapPt, {}, st);
    Check(st.openReachableZones.Test(0u) && !st.openReachableZones.Test(1u),
          "Explicit cameraZone selects zone 0 over overlapping zone 1");

    ZoneBitset surv;
    ZoneBitset bridge;
    surv.Resize(2u);
    bridge.Resize(2u);
    VisibilityZoneLightQuery qB = MakeLight(1.0f, 0.0f, 2.0f, 0.2f, 4.0f);
    qB.explicitZoneId = 1u;
    Check(!graph.IsLightVisible(st, qB, surv, bridge), "Explicit light zone 1 culled");

    VisibilityZoneLightQuery qGlobal = MakeLight(3.5f, 3.5f, 2.0f, 0.2f, 4.0f);
    qGlobal.explicitZoneId = QR_VISIBILITY_ZONE_GLOBAL;
    Check(graph.IsLightVisible(st, qGlobal, surv, bridge), "Global light never culled");
}

void TestPvsOnlyLCorridorLightClosure()
{
    VisibilityZoneGraph graph;
    // A(0) -- B(1) -- C(2) L-corridor, D(3) isolated.
    const std::vector<VisibilityZoneMetric> zones = {
        MakeZone(-4.0f, -2.0f, 0.0f, 0.0f, 2.0f, 3.0f),
        MakeZone(0.0f, -2.0f, 0.0f, 4.0f, 2.0f, 3.0f),
        MakeZone(0.0f, 2.0f, 0.0f, 4.0f, 6.0f, 3.0f),
        MakeZone(20.0f, 20.0f, 0.0f, 24.0f, 24.0f, 3.0f),
    };
    const uint32_t stride = 1u;
    std::vector<uint8_t> pvs(4u * stride, 0u);
    SetPvsBit(pvs, stride, 0u, 1u);
    SetPvsBit(pvs, stride, 1u, 2u);
    Check(graph.UploadTopology(zones, {}, pvs.data(), stride, {}, QR_VISIBILITY_TOPOLOGY_CULL_ALL_BITS),
          "PvsOnly upload");

    const float camA[3] = { -2.0f, 0.0f, 1.5f };
    VisibilityZoneFrameState st;
    graph.EvaluateFrame(camA, {}, st);
    Check(st.visibleZones.Test(0u) && st.visibleZones.Test(1u) &&
              !st.visibleZones.Test(2u) && !st.visibleZones.Test(3u),
          "PvsOnly initial visible set {A,B}");

    ZoneBitset surv;
    ZoneBitset bridge;
    surv.Resize(4u);
    bridge.Resize(4u);
    Check(graph.IsLightVisible(st, MakeLight(2.0f, 3.5f, 2.0f, 0.2f, 4.0f), surv, bridge),
          "PvsOnly light in C shining into B survives");
    Check(!graph.IsLightVisible(st, MakeLight(22.0f, 22.0f, 2.0f, 0.2f, 4.0f), surv, bridge),
          "PvsOnly light in isolated D culled");

    graph.FinalizeGeomZones(st, surv, bridge);
    Check(st.activeGeomZones.Test(2u) && !st.activeGeomZones.Test(3u),
          "PvsOnly FinalizeGeomZones keeps C active and D culled");
}

void TestHybridPortalPlusPvs()
{
    VisibilityZoneGraph graph;
    const std::vector<VisibilityZoneMetric> zones = {
        MakeZone(0.0f, -2.0f, 0.0f, 4.0f, 2.0f, 3.0f),
        MakeZone(4.0f, -2.0f, 0.0f, 8.0f, 2.0f, 3.0f),
        MakeZone(8.0f, -2.0f, 0.0f, 12.0f, 2.0f, 3.0f),
    };
    const std::vector<VisibilityPortalMetric> portals = {
        MakePortal(0u, 1u, 3.98f, -1.0f, 0.0f, 4.02f, 1.0f, 2.2f, QR_VISIBILITY_PORTAL_CLOSED_BIT),
        MakePortal(1u, 2u, 7.98f, -1.0f, 0.0f, 8.02f, 1.0f, 2.2f, 0u),
    };
    const uint32_t stride = 1u;
    std::vector<uint8_t> pvs(3u * stride, 0u);
    SetPvsBit(pvs, stride, 0u, 1u);
    // Zone 2 is NOT in zone 0 PVS even when P0 opens.
    Check(graph.UploadTopology(zones, portals, pvs.data(), stride, {}, QR_VISIBILITY_TOPOLOGY_CULL_ALL_BITS),
          "Hybrid upload");

    const float cam0[3] = { 2.0f, 0.0f, 1.5f };
    VisibilityZoneFrameState st;
    graph.EvaluateFrame(cam0, {}, st);
    ZoneBitset surv;
    ZoneBitset bridge;
    surv.Resize(3u);
    bridge.Resize(3u);
    Check(!graph.IsLightVisible(st, MakeLight(6.0f, 0.0f, 2.0f, 0.2f, 5.0f), surv, bridge),
          "Hybrid closed portal culls PVS-visible room 1");

    const uint32_t idx0 = 0u;
    const QrVisibilityPortalFlags openFlag = 0u;
    graph.SetPortalStates(&idx0, &openFlag, 1u);
    graph.EvaluateFrame(cam0, {}, st);
    Check(graph.IsLightVisible(st, MakeLight(6.0f, 0.0f, 2.0f, 0.2f, 4.0f), surv, bridge),
          "Hybrid open portal reveals PVS-visible room 1");
    Check(!graph.IsLightVisible(st, MakeLight(10.0f, 0.0f, 2.0f, 0.2f, 1.0f), surv, bridge),
          "Hybrid PVS culls far room 2 despite open portal");
}

void TestNoclipAlwaysActiveAndNormalNudge()
{
    VisibilityZoneGraph graph;
    const std::vector<VisibilityZoneMetric> zones = {
        MakeZone(-4.0f, -2.0f, 0.0f, 0.0f, 2.0f, 3.0f),
        MakeZone(0.0f, -2.0f, 0.0f, 4.0f, 2.0f, 3.0f),
        MakeZone(10.0f, -2.0f, 0.0f, 14.0f, 2.0f, 3.0f, QR_VISIBILITY_ZONE_ALWAYS_ACTIVE_BIT),
    };
    const std::vector<VisibilityPortalMetric> portals = {
        MakePortal(0u, 1u, -0.02f, -1.0f, 0.0f, 0.02f, 1.0f, 2.2f, QR_VISIBILITY_PORTAL_CLOSED_BIT),
    };
    Check(graph.UploadTopology(zones, portals, nullptr, 0u, {}, QR_VISIBILITY_TOPOLOGY_CULL_ALL_BITS),
          "Special upload");

    // Noclip outside all zones triggers fail-safe.
    const float outside[3] = { 0.0f, 50.0f, 20.0f };
    VisibilityZoneFrameState st;
    graph.EvaluateFrame(outside, {}, st);
    Check(st.failSafeAllActive, "Noclip triggers failSafeAllActive");

    // Inside zone 0: always-active zone 2 stays active; normal-nudged wall lights pick their side.
    const float cam0[3] = { -2.0f, 0.0f, 1.5f };
    graph.EvaluateFrame(cam0, {}, st);
    Check(!st.failSafeAllActive && st.openReachableZones.Test(2u), "ALWAYS_ACTIVE stays active");

    ZoneBitset surv;
    ZoneBitset bridge;
    surv.Resize(3u);
    bridge.Resize(3u);
    VisibilityZoneLightQuery wallIntoB = MakeLight(0.0f, 0.0f, 2.0f, 0.1f, 3.0f);
    wallIntoB.hasEmitNormal = true;
    wallIntoB.emitNormal[0] = 1.0f;
    Check(!graph.IsLightVisible(st, wallIntoB, surv, bridge),
          "Wall light facing closed zone 1 culled");

    VisibilityZoneLightQuery wallIntoA = MakeLight(0.0f, 0.0f, 2.0f, 0.1f, 3.0f);
    wallIntoA.hasEmitNormal = true;
    wallIntoA.emitNormal[0] = -1.0f;
    Check(graph.IsLightVisible(st, wallIntoA, surv, bridge),
          "Wall light facing active zone 0 kept");

    const uint64_t prevGen = graph.GetTopologyGeneration();
    graph.Clear();
    Check(!graph.HasTopology() && graph.GetTopologyGeneration() > prevGen,
          "Clear resets topology and bumps generation");
}

} // namespace

int main()
{
    TestPortalChainBfs();
    TestAutoBlockerSingleAndDoubleDoor();
    TestOverlappingLShapeAndExplicitZones();
    TestPvsOnlyLCorridorLightClosure();
    TestHybridPortalPlusPvs();
    TestNoclipAlwaysActiveAndNormalNudge();
    if (g_failures != 0)
    {
        std::fprintf(stderr, "VisibilityZoneGraphTests FAILED (%d failures)\n", g_failures);
        return 1;
    }
    std::fprintf(stderr, "VisibilityZoneGraphTests PASSED\n");
    return 0;
}
