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

// CPU tests for the dynamic-geometry dirty AABB encoding (Source/RHI/DynamicDirtyAabb.h) against
// CPU replicas of the LightVolumeGpu.hlsli predicates and CmLightVolumeIntegrate /
// CmGiUpscaleTemporal consumers that read q2LightVolumeDirtyAabbs.

#include "DirtyLightPolicy.h"
#include "FlatUidTable.h"
#include "MemoryTypeSelection.h"
#include "RHI/DynamicDirtyAabb.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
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

using qray::rhi::DynamicDirtyAccumulator;
using qray::rhi::DynamicDirtyDecision;
using qray::rhi::DynamicDirtyKind;
using qray::rhi::DynamicDirtyMotion;

struct Entry
{
    float min[4];
    float max[4];
};

// --- CPU replicas of LightVolumeGpu.hlsli ---------------------------------------------------------

bool InBox(const Entry &e, const float p[3], float margin)
{
    for (int k = 0; k < 3; k++)
    {
        if (!(p[k] >= e.min[k] - margin && p[k] <= e.max[k] + margin))
        {
            return false;
        }
    }
    return true;
}

bool IsPointDirty(const Entry &e, const float p[3], float margin) { return InBox(e, p, margin); }

bool IsScreenHistoryStale(const Entry &e, const float p[3], float margin)
{
    return (e.min[3] > 1.5f) && InBox(e, p, margin);
}

bool IsProbeHistoryStale(const Entry &e, const float p[3], float margin)
{
    return (e.min[3] > 0.5f) && InBox(e, p, margin);
}

bool IsLightDirty(const Entry &e, const float p[3], float margin)
{
    return std::bit_cast<uint32_t>(e.max[3]) != 0u && InBox(e, p, margin);
}

bool HasScreenStale(const std::vector<Entry> &entries)
{
    for (const Entry &e : entries)
    {
        if (e.min[3] > 1.5f)
        {
            return true;
        }
    }
    return false;
}

// Probe blend alpha of CmLightVolumeIntegrate.comp.hlsl for one dirty AABB entry.
float ProbeBaseAlpha(const Entry &e, const float p[3], float cellSize)
{
    const float margin = cellSize * 1.5f;
    if (IsProbeHistoryStale(e, p, margin))
    {
        return 1.0f;
    }
    if (IsLightDirty(e, p, margin))
    {
        return 0.35f;
    }
    return IsPointDirty(e, p, margin) ? 0.16f : 0.08f;
}

// --- Synthetic models -----------------------------------------------------------------------------

// A 0.8 x 0.8 x 1.8 m "monster" body sampled on its 8 torso corners plus 8 limb vertices.
std::vector<std::array<float, 3>> MonsterPose(float ox, float oy, float limbPhase, float reachScale = 0.08f)
{
    std::vector<std::array<float, 3>> verts;
    verts.reserve(16);
    for (int i = 0; i < 8; i++)
    {
        verts.push_back({ ox + ((i & 1) ? 0.4f : -0.4f), oy + ((i & 2) ? 0.4f : -0.4f), (i & 4) ? 1.8f : 0.0f });
    }
    // Limbs swing in opposite pairs: per-vertex motion up to 2 * reachScale, zero mean.
    for (int i = 0; i < 8; i++)
    {
        const float sign = (i & 1) ? 1.0f : -1.0f;
        verts.push_back({ ox + 0.2f * float(i % 3) - 0.2f + sign * reachScale * limbPhase, oy, 1.0f });
    }
    return verts;
}

// A door slab 2 m wide, 0.2 m thick, 3 m tall with its hinge at x = 0, rotated by angle (radians).
std::vector<std::array<float, 3>> DoorPose(float angle, float slideZ)
{
    std::vector<std::array<float, 3>> verts;
    const float c = std::cos(angle);
    const float s = std::sin(angle);
    for (int i = 0; i < 8; i++)
    {
        const float lx = (i & 1) ? 2.0f : 0.0f;
        const float ly = (i & 2) ? 0.1f : -0.1f;
        const float lz = (i & 4) ? 3.0f : 0.0f;
        verts.push_back({ c * lx - s * ly, s * lx + c * ly, lz + slideZ });
    }
    return verts;
}

DynamicDirtyAccumulator Accumulate(const std::vector<std::array<float, 3>> &cur,
                                   const std::vector<std::array<float, 3>> *prev)
{
    DynamicDirtyAccumulator acc;
    for (size_t i = 0; i < cur.size(); i++)
    {
        acc.AddSample(cur[i].data(), prev != nullptr ? (*prev)[i].data() : nullptr);
    }
    return acc;
}

DynamicDirtyDecision Decide(const std::vector<std::array<float, 3>> &cur,
                            const std::vector<std::array<float, 3>> *prev,
                            DynamicDirtyKind kind, bool unmatchedFallback = false)
{
    return qray::rhi::ClassifyDynamicDirtyAabb(Accumulate(cur, prev).Motion(kind), unmatchedFallback);
}

Entry EncodeEntry(const DynamicDirtyAccumulator &acc, DynamicDirtyKind kind)
{
    Entry e = {};
    acc.Encode(qray::rhi::ClassifyDynamicDirtyAabbMode(acc.Motion(kind)), e.min, e.max);
    return e;
}

// --- Test suites ----------------------------------------------------------------------------------

void TestShaderModeContract()
{
    // The three modes sit cleanly on the shader thresholds, matching LightManager EncodeDirtyAabbMode.
    const Entry geom = { { 0, 0, 0, qray::rhi::kDynamicDirtyModeGeometry }, { 1, 1, 1, 0.0f } };
    const Entry flush = { { 0, 0, 0, qray::rhi::kDynamicDirtyModeProbeFlush }, { 1, 1, 1, 0.0f } };
    const Entry stale = { { 0, 0, 0, qray::rhi::kDynamicDirtyModeScreenStale }, { 1, 1, 1, 0.0f } };
    const float p[3] = { 0.5f, 0.5f, 0.5f };

    CHECK(IsPointDirty(geom, p, 0) && !IsProbeHistoryStale(geom, p, 0) && !IsScreenHistoryStale(geom, p, 0),
          "mode 0 = geometry dirty only");
    CHECK(IsProbeHistoryStale(flush, p, 0) && !IsScreenHistoryStale(flush, p, 0), "mode 1 = probe flush only");
    CHECK(IsProbeHistoryStale(stale, p, 0) && IsScreenHistoryStale(stale, p, 0), "mode 2 = screen stale + flush");
    CHECK(qray::rhi::kDynamicDirtyModeGeometry == 0.0f && qray::rhi::kDynamicDirtyModeProbeFlush == 1.0f &&
              qray::rhi::kDynamicDirtyModeScreenStale == 2.0f,
          "mode values match LightManager EncodeDirtyAabbMode (0/1/2)");
}

void TestEncodingLayout()
{
    const auto prev = MonsterPose(0.0f, 0.0f, 0.0f);
    const auto cur = MonsterPose(2.0f, 0.0f, 0.0f);
    const DynamicDirtyAccumulator acc = Accumulate(cur, &prev);
    const Entry e = EncodeEntry(acc, DynamicDirtyKind::Dynamic);
    CHECK(std::bit_cast<uint32_t>(e.max[3]) == 0u, "max.w bit pattern 0 (geometry, not a light tag)");

    const float inside[3] = { 1.0f, 0.0f, 1.0f };
    CHECK(!IsLightDirty(e, inside, 1.0f), "dynamic entries never trigger q2LightVolumeIsLightDirty");

    // Swept bounds: both vacated and newly occupied space are covered, plus the pad.
    const float pad = qray::rhi::kDynamicDirtyAabbPad;
    CHECK(std::fabs(e.min[0] - (-0.4f - pad)) < 1e-5f && std::fabs(e.max[0] - (2.4f + pad)) < 1e-5f,
          "swept x bounds [%.3f, %.3f]", double(e.min[0]), double(e.max[0]));
    CHECK(std::fabs(e.min[2] - (0.0f - pad)) < 1e-5f && std::fabs(e.max[2] - (1.8f + pad)) < 1e-5f,
          "swept z bounds [%.3f, %.3f]", double(e.min[2]), double(e.max[2]));

    float poseMin[3] = {};
    float poseMax[3] = {};
    acc.PoseBounds(poseMin, poseMax);
    CHECK(std::fabs(poseMin[0] - (1.6f - pad)) < 1e-5f && std::fabs(poseMax[0] - (2.4f + pad)) < 1e-5f,
          "pose bounds track only the current pose");
}

void TestFirstPersonIgnoredCompletely()
{
    // Viewmodel recoil, camera sprint, or teleport: never emits a dirty AABB.
    const auto prev = MonsterPose(0.0f, 0.0f, 0.0f);
    const auto cur = MonsterPose(3.0f, 0.0f, 1.0f);
    const DynamicDirtyDecision d1 = Decide(cur, &prev, DynamicDirtyKind::FirstPerson, true);
    const DynamicDirtyDecision d2 = Decide(cur, nullptr, DynamicDirtyKind::FirstPerson, true);
    CHECK(!d1.emit && d1.mode == 0.0f, "first-person weapon with prev pose is ignored");
    CHECK(!d2.emit && d2.mode == 0.0f, "first-person weapon without prev pose is ignored");
}

void TestIdleMonstersNeverOverInvalidate()
{
    // Idle animation: limbs swing +-0.16 m in opposite pairs, body stays put.
    const auto idlePrev = MonsterPose(5.0f, 3.0f, -1.0f, 0.08f);
    const auto idleCur = MonsterPose(5.0f, 3.0f, 1.0f, 0.08f);
    const DynamicDirtyMotion idle = Accumulate(idleCur, &idlePrev).Motion(DynamicDirtyKind::Dynamic);
    CHECK(idle.hasPrevPose && idle.maxDisplacement > 0.1f && idle.bulkTranslation < 0.01f,
          "idle pose: max %.3f bulk %.3f", double(idle.maxDisplacement), double(idle.bulkTranslation));

    const DynamicDirtyDecision dIdle = qray::rhi::ClassifyDynamicDirtyAabb(idle, true);
    CHECK(!dIdle.emit, "idle-animating monster emits nothing (no probe flush, no WRC eviction, no floor surfDirty)");

    // Large in-place deformation (e.g. boss lunge / unfolding arms expanding AABB by 0.40 m
    // symmetrically around the torso so bulkTranslation stays ~0): mode 0 only.
    auto lungeCur = idlePrev;
    lungeCur[8][0] = 5.0f + 0.80f;
    lungeCur[9][0] = 5.0f - 0.80f;
    const DynamicDirtyDecision dLunge = Decide(lungeCur, &idlePrev, DynamicDirtyKind::Dynamic);
    CHECK(dLunge.emit && dLunge.mode == 0.0f, "in-place large AABB deformation -> mode 0 only");

    // Slow high-FPS walk (0.02..0.04 m/frame, e.g. Scenario 12e 0.04 m/frame): mode 0 only.
    const auto slowPrev = MonsterPose(0.0f, 0.0f, -1.0f);
    const auto slowCur = MonsterPose(0.04f, 0.0f, 1.0f);
    const DynamicDirtyDecision dSlow = Decide(slowCur, &slowPrev, DynamicDirtyKind::Dynamic);
    CHECK(dSlow.emit && dSlow.mode == 0.0f, "slow 0.04 m/frame step -> mode 0 (gentle alpha 0.16)");
    const Entry eSlow = EncodeEntry(Accumulate(slowCur, &slowPrev), DynamicDirtyKind::Dynamic);
    const float probe[3] = { 0.5f, 0.5f, 0.5f };
    CHECK(ProbeBaseAlpha(eSlow, probe, 1.0f) == 0.16f && !IsLightDirty(eSlow, probe, 1.0f),
          "slow walk: probe alpha 0.16, never light-dirty");
    CHECK(!HasScreenStale({ eSlow }), "slow walk never locks cascade 0");
}

void TestMovingAndTeleportingDynamicModels()
{
    // Real monster locomotion (3-10 m/s at 60 fps = 0.05-0.17 m/frame; 8 m/s at 30 fps = 0.27 m/frame).
    const float walkSteps[] = { 0.06f, 0.133f, 0.27f, 0.60f, 0.95f };
    for (float step : walkSteps)
    {
        const auto prev = MonsterPose(0.0f, 0.0f, -1.0f);
        const auto cur = MonsterPose(step, 0.0f, 1.0f);
        const DynamicDirtyDecision d = Decide(cur, &prev, DynamicDirtyKind::Dynamic);
        CHECK(d.emit && d.mode == 1.0f, "real move %.3f m/frame -> probe flush (mode 1)", double(step));
    }

    const auto prev = MonsterPose(0.0f, 0.0f, 0.0f);
    const auto runCur = MonsterPose(0.15f, 0.0f, 1.0f);
    const Entry eRun = EncodeEntry(Accumulate(runCur, &prev), DynamicDirtyKind::Dynamic);
    const float nearProbe[3] = { 0.5f, 0.0f, 1.0f };
    CHECK(ProbeBaseAlpha(eRun, nearProbe, 1.0f) == 1.0f, "running monster flushes overlapping probe");
    CHECK(!HasScreenStale({ eRun }), "running monster does not lock cascade 0");

    // Teleport / respawn (>= 1.0 m cascade-0 cell): mode 2 (screen-stale + probe flush).
    const auto teleport = MonsterPose(0.0f, 4.0f, 0.0f);
    const DynamicDirtyDecision dTp = Decide(teleport, &prev, DynamicDirtyKind::Dynamic);
    CHECK(dTp.emit && dTp.mode == 2.0f, "full-cell jump -> screen stale (mode 2)");

    const Entry eTp = EncodeEntry(Accumulate(teleport, &prev), DynamicDirtyKind::Dynamic);
    const float vacated[3] = { 0.0f, 0.0f, 1.0f };
    const float arrived[3] = { 0.0f, 4.0f, 1.0f };
    CHECK(IsScreenHistoryStale(eTp, vacated, 0.25f) && IsScreenHistoryStale(eTp, arrived, 0.25f),
          "teleport invalidates both vacated and arrived screen history");
    CHECK(ProbeBaseAlpha(eTp, vacated, 1.0f) == 1.0f && ProbeBaseAlpha(eTp, arrived, 1.0f) == 1.0f,
          "teleport flushes probes at both vacated and arrived locations");

    // Newly spawned / vertex-count-changed dynamic (!hasPrevPose): never flushes probes or screen.
    const DynamicDirtyDecision dNewUnmatched = Decide(teleport, nullptr, DynamicDirtyKind::Dynamic, true);
    const DynamicDirtyDecision dNewMatched = Decide(teleport, nullptr, DynamicDirtyKind::Dynamic, false);
    CHECK(dNewUnmatched.emit && dNewUnmatched.mode == 0.0f, "new unmatched dynamic -> mode 0 only");
    CHECK(!dNewMatched.emit, "new matched dynamic -> not emitted");
}

void TestTinyProjectilesIgnored()
{
    auto makeBox = [](float cx, float cy, float cz, float hx, float hy, float hz) {
        std::vector<std::array<float, 3>> v;
        v.reserve(8);
        for (int i = 0; i < 8; i++)
        {
            v.push_back({ cx + ((i & 1) ? hx : -hx),
                          cy + ((i & 2) ? hy : -hy),
                          cz + ((i & 4) ? hz : -hz) });
        }
        return v;
    };

    const auto nailPrev = makeBox(0.0f, 0.0f, 1.0f, 0.04f, 0.15f, 0.04f);
    const auto nailMid = makeBox(0.0f, 0.50f, 1.0f, 0.04f, 0.15f, 0.04f);
    const auto nailFast = makeBox(0.0f, 1.50f, 1.0f, 0.04f, 0.15f, 0.04f);
    CHECK(!Decide(nailMid, &nailPrev, DynamicDirtyKind::Dynamic, true).emit,
          "nail-sized dynamic mesh moving 0.50 m/frame emits no dirty AABB");
    CHECK(!Decide(nailFast, &nailPrev, DynamicDirtyKind::Dynamic, true).emit,
          "nail-sized dynamic mesh jumping 1.50 m/frame emits no dirty AABB");
    CHECK(!Decide(nailPrev, nullptr, DynamicDirtyKind::Dynamic, true).emit,
          "newly spawned nail-sized dynamic mesh emits no dirty AABB");

    const auto rocketPrev = makeBox(0.0f, 0.0f, 1.0f, 0.075f, 0.25f, 0.075f);
    const auto rocketFast = makeBox(0.0f, 1.20f, 1.0f, 0.075f, 0.25f, 0.075f);
    CHECK(!Decide(rocketFast, &rocketPrev, DynamicDirtyKind::Dynamic, true).emit,
          "rocket-sized dynamic mesh jumping 1.20 m/frame emits no dirty AABB");

    // Flat dynamic panel (1.0 x 0.0 x 1.0 m) has face area 1.0 m^2 and still emits mode 1 / mode 2.
    const auto panelPrev = makeBox(0.0f, 0.0f, 1.0f, 0.50f, 0.0f, 0.50f);
    const auto panelMove = makeBox(0.0f, 0.20f, 1.0f, 0.50f, 0.0f, 0.50f);
    const auto panelJump = makeBox(0.0f, 1.50f, 1.0f, 0.50f, 0.0f, 0.50f);
    const DynamicDirtyDecision dPanelMove = Decide(panelMove, &panelPrev, DynamicDirtyKind::Dynamic);
    const DynamicDirtyDecision dPanelJump = Decide(panelJump, &panelPrev, DynamicDirtyKind::Dynamic);
    CHECK(dPanelMove.emit && dPanelMove.mode == 1.0f, "flat 1x1 m dynamic panel move -> mode 1");
    CHECK(dPanelJump.emit && dPanelJump.mode == 2.0f, "flat 1x1 m dynamic panel jump -> mode 2");
}

void TestBrushMovers()
{
    // Sliding door at 2.5 m/s (60 fps = 0.042 m/frame): probe flush, no cascade-0 starvation.
    const auto slidePrev = DoorPose(0.0f, 0.0f);
    const auto slideCur = DoorPose(0.0f, 2.5f / 60.0f);
    const DynamicDirtyDecision dSlide = Decide(slideCur, &slidePrev, DynamicDirtyKind::BrushMover);
    CHECK(dSlide.emit && dSlide.mode == 1.0f, "sliding door -> probe flush (mode 1)");

    // Hinged door rotating 0.03 rad (~1.7 deg): far edge moves 6 cm -> probe flush.
    const auto hingePrev = DoorPose(0.0f, 0.0f);
    const auto hingeCur = DoorPose(0.03f, 0.0f);
    const DynamicDirtyMotion hinge = Accumulate(hingeCur, &hingePrev).Motion(DynamicDirtyKind::BrushMover);
    CHECK(hinge.maxDisplacement > 0.05f, "hinge far edge moved %.3f", double(hinge.maxDisplacement));
    const DynamicDirtyDecision dHinge = qray::rhi::ClassifyDynamicDirtyAabb(hinge, false);
    CHECK(dHinge.emit && dHinge.mode == 1.0f, "rotating door -> probe flush (mode 1)");

    // Stationary mover and sub-centimetre jitter are ignored.
    CHECK(!Decide(slidePrev, &slidePrev, DynamicDirtyKind::BrushMover).emit, "stationary mover -> ignored");
    const auto jitter = DoorPose(0.0f, 0.005f);
    CHECK(!Decide(jitter, &slidePrev, DynamicDirtyKind::BrushMover).emit, "sub-centimetre jitter -> ignored");

    // Platform snapping 1.5 m in one frame: mode 2 (screen-stale + probe flush).
    const auto snap = DoorPose(0.0f, 1.5f);
    const DynamicDirtyDecision dSnap = Decide(snap, &slidePrev, DynamicDirtyKind::BrushMover);
    CHECK(dSnap.emit && dSnap.mode == 2.0f, "platform snap >= 1 m -> screen stale (mode 2)");

    // Probe right behind the sliding door gets flushed; far probe keeps history; cascade 0 not locked.
    const Entry eDoor = EncodeEntry(Accumulate(slideCur, &slidePrev), DynamicDirtyKind::BrushMover);
    const float behind[3] = { 1.0f, 0.8f, 1.5f };
    const float farPos[3] = { 10.0f, 10.0f, 1.5f };
    CHECK(ProbeBaseAlpha(eDoor, behind, 1.0f) == 1.0f, "probe behind sliding door flushed");
    CHECK(ProbeBaseAlpha(eDoor, farPos, 1.0f) == 0.08f, "far probe keeps history");
    CHECK(!HasScreenStale({ eDoor }), "sliding door does not starve cascades 1..5");

    // Defensive origin fallback when staging vertices are unavailable.
    DynamicDirtyAccumulator fb;
    const float p0[3] = { 0.0f, 0.0f, 0.0f };
    const float p1[3] = { 0.0f, 0.0f, 0.25f };
    fb.AddOriginFallback(p1, p0);
    const DynamicDirtyDecision dFb = qray::rhi::ClassifyDynamicDirtyAabb(fb.Motion(DynamicDirtyKind::BrushMover), false);
    CHECK(fb.HasSamples() && dFb.emit && dFb.mode == 1.0f, "brush mover origin fallback -> mode 1");
}

void TestRobustnessAndPriority()
{
    DynamicDirtyAccumulator acc;
    const float nanP[3] = { std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f };
    const float ok[3] = { 1.0f, 2.0f, 3.0f };
    acc.AddSample(nanP, nullptr);
    CHECK(!acc.HasSamples(), "non-finite current sample ignored");
    acc.AddSample(ok, nanP);
    CHECK(!acc.HasSamples(), "non-finite previous sample ignored");
    acc.AddSample(ok, ok);
    CHECK(acc.HasSamples() && acc.Motion(DynamicDirtyKind::Dynamic).hasPrevPose, "finite sample accepted");

    DynamicDirtyMotion bad = {};
    bad.hasPrevPose = true;
    bad.bulkTranslation = std::numeric_limits<float>::infinity();
    const DynamicDirtyDecision dBad = qray::rhi::ClassifyDynamicDirtyAabb(bad, true);
    CHECK(!dBad.emit && dBad.mode == 0.0f, "non-finite motion -> ignored");

    // Mixed samples (some without previous position) do not claim a previous pose.
    DynamicDirtyAccumulator mixed;
    mixed.AddSample(ok, ok);
    mixed.AddSample(ok, nullptr);
    CHECK(!mixed.Motion(DynamicDirtyKind::Dynamic).hasPrevPose, "partial previous pose -> no motion");

    CHECK(qray::rhi::DynamicDirtySampleStep(0u) == 1u && qray::rhi::DynamicDirtySampleStep(24u) == 1u &&
              qray::rhi::DynamicDirtySampleStep(256u) == 1u && qray::rhi::DynamicDirtySampleStep(257u) == 2u &&
              qray::rhi::DynamicDirtySampleStep(10000u) == 40u,
          "sample stride keeps <= %u samples", qray::rhi::kDynamicDirtySampleBudget);

    // Priority cap: strongest modes survive 16-entry cap in stable submission order.
    std::vector<Entry> entries;
    entries.reserve(22);
    for (int i = 0; i < 20; i++)
    {
        entries.push_back({ { float(i), 0, 0, 0.0f }, { 0, 0, 0, 0.0f } });
    }
    entries.push_back({ { 100.0f, 0, 0, 1.0f }, { 0, 0, 0, 0.0f } });
    entries.push_back({ { 200.0f, 0, 0, 2.0f }, { 0, 0, 0, 0.0f } });
    qray::rhi::KeepStrongestDynamicDirtyAabbs(entries, 16u);
    CHECK(entries.size() == 16u, "capped to 16");
    CHECK(entries[0].min[0] == 200.0f && entries[1].min[0] == 100.0f, "screen-stale, then probe-flush first");
    CHECK(entries[2].min[0] == 0.0f && entries[15].min[0] == 13.0f, "geometry entries keep submission order");
}

struct TestPosVertex
{
    float position[3];
};

qray::rhi::DynamicDirtyLocalBounds BoundsFromPose(const std::vector<std::array<float, 3>> &pose)
{
    std::vector<TestPosVertex> verts;
    verts.reserve(pose.size());
    for (const auto &p : pose)
    {
        verts.push_back({ { p[0], p[1], p[2] } });
    }
    return qray::rhi::ComputeDynamicDirtyLocalBounds(verts.data(), static_cast<uint32_t>(verts.size()));
}

void TestCachedLocalBoundsParity()
{
    const float identity[16] = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1,
    };

    // Idle monster limb swing cancels centroid translation identically to per-vertex sampling.
    const auto idlePrev = BoundsFromPose(MonsterPose(5.0f, 3.0f, -1.0f));
    const auto idleCur = BoundsFromPose(MonsterPose(5.0f, 3.0f, 1.0f));
    DynamicDirtyAccumulator idleAcc;
    idleAcc.AddLocalBounds(identity, idleCur, identity, &idlePrev);
    const auto idleDec = ClassifyDynamicDirtyAabb(idleAcc.Motion(DynamicDirtyKind::Dynamic), false);
    CHECK(!idleDec.emit, "cached local bounds skip idle monster animation");

    // Walking monster (+0.12 m) triggers probe-flush mode 1.
    const auto walkCur = BoundsFromPose(MonsterPose(5.12f, 3.0f, 1.0f));
    DynamicDirtyAccumulator walkAcc;
    walkAcc.AddLocalBounds(identity, walkCur, identity, &idlePrev);
    const auto walkDec = ClassifyDynamicDirtyAabb(walkAcc.Motion(DynamicDirtyKind::Dynamic), false);
    CHECK(walkDec.emit && walkDec.mode == qray::rhi::kDynamicDirtyModeProbeFlush,
          "cached local bounds classify walking monster as probe-flush");

    // Rotating hinged door (0 -> 0.10 rad on a 2 m slab) moves tip ~0.20 m -> probe-flush mode 1.
    const auto doorLocal = BoundsFromPose(DoorPose(0.0f, 0.0f));
    const float c = std::cos(0.10f);
    const float s = std::sin(0.10f);
    const float rotModel[16] = {
        c,  s, 0, 0,
        -s, c, 0, 0,
        0,  0, 1, 0,
        0,  0, 0, 1,
    };
    DynamicDirtyAccumulator doorAcc;
    doorAcc.AddLocalBounds(rotModel, doorLocal, identity, &doorLocal);
    const auto doorDec = ClassifyDynamicDirtyAabb(doorAcc.Motion(DynamicDirtyKind::BrushMover), false);
    CHECK(doorDec.emit && doorDec.mode == qray::rhi::kDynamicDirtyModeProbeFlush,
          "cached local bounds classify hinged door rotation as probe-flush");

    // Teleporting model (>= 1.0 m jump) triggers screen-stale mode 2.
    const auto jumpCur = BoundsFromPose(MonsterPose(6.5f, 3.0f, 0.0f));
    DynamicDirtyAccumulator jumpAcc;
    jumpAcc.AddLocalBounds(identity, jumpCur, identity, &idlePrev);
    const auto jumpDec = ClassifyDynamicDirtyAabb(jumpAcc.Motion(DynamicDirtyKind::Dynamic), false);
    CHECK(jumpDec.emit && jumpDec.mode == qray::rhi::kDynamicDirtyModeScreenStale,
          "cached local bounds classify >=1 m jump as screen-stale");
}

void TestMemoryTypeSelection()
{
    constexpr uint32_t kDeviceLocal = 0x00000001u;
    constexpr uint32_t kHostVisible = 0x00000002u;
    constexpr uint32_t kHostCoherent = 0x00000004u;
    constexpr uint32_t kHostCached = 0x00000008u;

    // RADV layout:
    //   0: DEVICE_LOCAL
    //   2: HOST_VISIBLE | HOST_COHERENT (write-combined GTT)
    //   3: DEVICE_LOCAL | HOST_VISIBLE | HOST_COHERENT (ReBAR)
    //   5: HOST_VISIBLE | HOST_COHERENT | HOST_CACHED (cached system RAM)
    const uint32_t radvTypes[6] = {
        kDeviceLocal,
        kDeviceLocal,
        kHostVisible | kHostCoherent,
        kDeviceLocal | kHostVisible | kHostCoherent,
        kDeviceLocal | kHostVisible | kHostCoherent,
        kHostVisible | kHostCoherent | kHostCached,
    };

    uint32_t idx = 99u;
    qray::MemoryTypeSelectionQuery wcQuery = {
        radvTypes, 6u, 0x3Fu, kHostVisible | kHostCoherent, 0u, kDeviceLocal
    };
    CHECK(qray::SelectMemoryTypeIndex(wcQuery, idx) && idx == 2u,
          "RADV default streaming query keeps write-combined index 2");

    qray::MemoryTypeSelectionQuery cachedQuery = {
        radvTypes, 6u, 0x3Fu, kHostVisible | kHostCoherent, kHostCached, kDeviceLocal
    };
    CHECK(qray::SelectMemoryTypeIndex(cachedQuery, idx) && idx == 5u,
          "RADV host-cached staging query picks cached index 5 over WC and ReBAR");

    qray::MemoryTypeSelectionQuery devQuery = {
        radvTypes, 6u, 0x3Fu, kDeviceLocal, 0u, kHostVisible
    };
    CHECK(qray::SelectMemoryTypeIndex(devQuery, idx) && idx == 0u,
          "RADV device-local query picks index 0 avoiding host-visible");

    // Driver without HOST_CACHED gracefully falls back to WC index 2.
    const uint32_t noCachedTypes[4] = {
        kDeviceLocal,
        kDeviceLocal,
        kHostVisible | kHostCoherent,
        kDeviceLocal | kHostVisible | kHostCoherent,
    };
    qray::MemoryTypeSelectionQuery fallbackQuery = {
        noCachedTypes, 4u, 0x0Fu, kHostVisible | kHostCoherent, kHostCached, kDeviceLocal
    };
    CHECK(qray::SelectMemoryTypeIndex(fallbackQuery, idx) && idx == 2u,
          "fallback without HOST_CACHED selects WC index 2");

    // Driver where only a DEVICE_LOCAL heap has HOST_CACHED still prefers HOST_CACHED over WC.
    const uint32_t cachedDevTypes[4] = {
        kDeviceLocal,
        kHostVisible | kHostCoherent,
        kDeviceLocal | kHostVisible | kHostCoherent | kHostCached,
        kDeviceLocal,
    };
    qray::MemoryTypeSelectionQuery devCachedQuery = {
        cachedDevTypes, 4u, 0x0Fu, kHostVisible | kHostCoherent, kHostCached, kDeviceLocal
    };
    CHECK(qray::SelectMemoryTypeIndex(devCachedQuery, idx) && idx == 2u,
          "prefers HOST_CACHED even when paired with DEVICE_LOCAL over uncached WC");

    // Unsatisfiable requirements return false.
    qray::MemoryTypeSelectionQuery missingQuery = {
        noCachedTypes, 4u, 0x0Fu, kHostVisible | kHostCoherent | kHostCached, 0u, kDeviceLocal
    };
    CHECK(!qray::SelectMemoryTypeIndex(missingQuery, idx),
          "unsatisfiable required flags returns false");
}

float EvalRoundedDirtyWeight(const float bmin[3], const float bmax[3], const float pos[3],
                             float innerPad, float feather)
{
    float distSq = 0.0f;
    for (int k = 0; k < 3; k++)
    {
        const float q = std::max(std::max((bmin[k] - innerPad) - pos[k], pos[k] - (bmax[k] + innerPad)), 0.0f);
        distSq += q * q;
    }
    const float dist = std::sqrt(distSq);
    if (feather <= 1e-4f)
    {
        return dist <= 0.0f ? 1.0f : 0.0f;
    }
    const float t = std::clamp(dist / feather, 0.0f, 1.0f);
    return 1.0f - (t * t * (3.0f - 2.0f * t));
}

void TestDirtyLightPolicyTiers()
{
    using qray::ClassifyDirtyLightChange;
    using qray::ComputeDirtyLightHalfExtent;
    using qray::DirtyLightDecision;

    // 1. Negligible blinking or moving indicators (e.g. +0basebtn) are suppressed completely.
    const DirtyLightDecision tinyBlink05 = ClassifyDirtyLightChange(0.05f, 0.05f, false);
    const DirtyLightDecision tinyBlink15 = ClassifyDirtyLightChange(0.15f, 0.15f, false);
    const DirtyLightDecision tinyMove = ClassifyDirtyLightChange(0.15f, 0.0f, true);
    CHECK(!tinyBlink05.emit && !tinyBlink15.emit && !tinyMove.emit,
          "blinking or moving tiny indicators (power <= 0.15) emit zero dirty AABBs");

    // 2. Moderate local lights avoid probe flush and global cascade-0 lock.
    const DirtyLightDecision modLight = ClassifyDirtyLightChange(0.35f, 0.35f, false);
    const float modExtent = ComputeDirtyLightHalfExtent(10.0f, 0.35f);
    CHECK(modLight.emit && modLight.screenStaleFrames == 0u && modLight.probeStaleFrames == 0u &&
              modExtent >= 0.75f && modExtent <= 1.50f,
          "moderate local light (power=0.35) avoids probe flush & cascade-0 lock (r=%.2f)", double(modExtent));

    // 3. Medium-bright local lights flush nearby probes across the moderate TTL without blocking cascade 0.
    const DirtyLightDecision medLight = ClassifyDirtyLightChange(0.75f, 0.75f, false);
    CHECK(medLight.emit && medLight.screenStaleFrames == 0u &&
              medLight.probeStaleFrames == qray::kDirtyLightTtlModerateFrames &&
              medLight.ttlFrames == qray::kDirtyLightTtlModerateFrames,
          "medium-bright local light (power=0.75) flushes probes over moderate TTL without cascade-0 lock");

    // 5. Tiny deltas on bright steady lights and non-finite inputs emit nothing.
    const DirtyLightDecision tinyDelta = ClassifyDirtyLightChange(5.0f, 0.10f, false);
    const DirtyLightDecision nanInput = ClassifyDirtyLightChange(std::numeric_limits<float>::quiet_NaN(), 1.0f, false);
    CHECK(!tinyDelta.emit && !nanInput.emit, "tiny deltas and NaN inputs are ignored");
}

void TestDirtyLightPolicyFlashesAndWeight()
{
    using qray::ClassifyDirtyLightChange;
    using qray::ComputeDirtyLightHalfExtent;
    using qray::DirtyLightDecision;

    // 4. Projectile lights stay off screen-stale; muzzle flashes / ramp tails / explosions keep mode 2.
    const DirtyLightDecision nailMove = ClassifyDirtyLightChange(3.5f, 0.0f, true);
    const DirtyLightDecision nailOff = ClassifyDirtyLightChange(3.5f, 3.5f, false);
    const DirtyLightDecision proj55Off = ClassifyDirtyLightChange(5.5f, 5.5f, false);
    const DirtyLightDecision flash65Off = ClassifyDirtyLightChange(6.5f, 6.5f, false);
    const DirtyLightDecision boltMove = ClassifyDirtyLightChange(10.0f, 0.0f, true);
    const DirtyLightDecision boltOff = ClassifyDirtyLightChange(10.0f, 10.0f, false);
    const DirtyLightDecision rampTailToggle = ClassifyDirtyLightChange(28.0f, 1.68f, false);
    const DirtyLightDecision flashToggle = ClassifyDirtyLightChange(28.0f, 28.0f, false);
    const DirtyLightDecision flashMove = ClassifyDirtyLightChange(28.0f, 0.0f, true);
    const float flashExtent = ComputeDirtyLightHalfExtent(30.0f, 28.0f);
    CHECK(nailMove.emit && nailMove.screenStaleFrames == 0u && nailMove.probeStaleFrames == 0u &&
              nailMove.ttlFrames == qray::kDirtyLightTtlMinorFrames,
          "nail projectile move (power=3.5) keeps multi-bounce GI and screen cache active");
    CHECK(nailOff.emit && nailOff.screenStaleFrames == 0u &&
              nailOff.probeStaleFrames == qray::kDirtyLightTtlModerateFrames &&
              nailOff.ttlFrames == qray::kDirtyLightTtlModerateFrames,
          "nail projectile extinguish (power=3.5) avoids screen-stale multi-bounce drop");
    CHECK(proj55Off.emit && proj55Off.screenStaleFrames == 0u &&
              proj55Off.probeStaleFrames == qray::kDirtyLightTtlModerateFrames,
          "projectile extinguish (power=5.5) stays on mode 1 without multi-bounce drop");
    CHECK(flash65Off.emit && flash65Off.screenStaleFrames == 2u &&
              flash65Off.probeStaleFrames == qray::kDirtyLightTtlMajorFrames,
          "bright extinguish (power=6.5) promotes to mode 2");
    CHECK(boltMove.emit && boltMove.screenStaleFrames == 0u && boltMove.probeStaleFrames == 0u &&
              boltMove.ttlFrames == qray::kDirtyLightTtlMinorFrames,
          "moderate projectile move (power=10.0) avoids screen-stale multi-bounce drop");
    CHECK(boltOff.emit && boltOff.screenStaleFrames == 2u &&
              boltOff.probeStaleFrames == qray::kDirtyLightTtlMajorFrames &&
              boltOff.ttlFrames == qray::kDirtyLightTtlMajorFrames,
          "bright light extinguish (power=10.0) keeps mode-2 invalidation");
    CHECK(rampTailToggle.emit && rampTailToggle.screenStaleFrames == 2u &&
              rampTailToggle.probeStaleFrames == qray::kDirtyLightTtlMajorFrames &&
              rampTailToggle.ttlFrames == qray::kDirtyLightTtlMajorFrames,
          "muzzle-flash ramp tail (lifetimePeak=28.0, delta=1.68) keeps mode-2 invalidation");
    CHECK(flashToggle.emit && flashToggle.screenStaleFrames == 2u &&
              flashToggle.probeStaleFrames == qray::kDirtyLightTtlMajorFrames &&
              flashToggle.ttlFrames == qray::kDirtyLightTtlMajorFrames && flashExtent >= 9.0f,
          "bright flash toggle keeps mode-2 invalidation and full extent (r=%.2f)", double(flashExtent));
    CHECK(flashMove.emit && flashMove.screenStaleFrames == 1u && flashMove.probeStaleFrames == 0u &&
              flashMove.ttlFrames == qray::kDirtyLightTtlMinorFrames,
          "bright light move keeps mode-2 short screen-stale recovery");

    // 4b. Bright muzzle-flash onset stays on gentle mode 0 while extinction expands up to 16 m.
    const DirtyLightDecision flash10Onset = ClassifyDirtyLightChange(10.0f, 10.0f, false, false);
    const DirtyLightDecision flash28Onset = ClassifyDirtyLightChange(28.0f, 28.0f, false, false);
    const float flash10OnsetExtent = ComputeDirtyLightHalfExtent(64.0f, 10.0f, false);
    const float flash10ExtinctExtent = ComputeDirtyLightHalfExtent(64.0f, 10.0f, true);
    CHECK(flash10Onset.emit && flash10Onset.screenStaleFrames == 0u && flash10Onset.probeStaleFrames == 0u &&
              flash10Onset.ttlFrames == qray::kDirtyLightTtlMinorFrames &&
              flash28Onset.emit && flash28Onset.screenStaleFrames == 0u && flash28Onset.probeStaleFrames == 0u &&
              flash28Onset.ttlFrames == qray::kDirtyLightTtlMinorFrames,
          "bright muzzle-flash onset uses mode-0 geometry freshness without flushing probes");
    CHECK(flash10ExtinctExtent > 8.5f && flash10ExtinctExtent <= 16.0f &&
              flash10ExtinctExtent > flash10OnsetExtent,
          "bright flash extinction expands half-extent (onset=%.2f extinct=%.2f)",
          double(flash10OnsetExtent), double(flash10ExtinctExtent));

    // 5b. screenStale decays in 2 frames while probeStale covers all 6 cascade rotations over the 8-frame TTL.
    uint32_t ttl = flashToggle.ttlFrames;
    uint32_t screenStale = flashToggle.screenStaleFrames;
    uint32_t probeStale = flashToggle.probeStaleFrames;
    uint32_t screenStaleActiveFrames = 0u;
    uint32_t probeStaleActiveFrames = 0u;
    for (uint32_t step = 0u; step < 8u && ttl > 0u; step++)
    {
        if (screenStale > 0u)
        {
            screenStaleActiveFrames++;
        }
        if (probeStale > 0u)
        {
            probeStaleActiveFrames++;
        }
        ttl--;
        if (screenStale > 0u)
        {
            screenStale--;
        }
        if (probeStale > 0u)
        {
            probeStale--;
        }
    }
    CHECK(screenStaleActiveFrames == 2u && probeStaleActiveFrames == qray::kDirtyLightTtlMajorFrames &&
              probeStale == 0u && screenStale == 0u && ttl == 0u,
          "screenStale lasts 2 frames and probeStale covers 8-frame TTL (screen=%u probe=%u)",
          screenStaleActiveFrames, probeStaleActiveFrames);

    // 6. Smooth rounded-box dirty weight transitions continuously from 1 inside core+pad to 0 outside feather.
    const float bmin[3] = { -1.0f, -1.0f, -1.0f };
    const float bmax[3] = { 1.0f, 1.0f, 1.0f };
    const float pCore[3] = { 1.10f, 0.0f, 0.0f };
    const float pMid[3] = { 1.40f, 0.0f, 0.0f };
    const float pOut[3] = { 1.70f, 0.0f, 0.0f };
    const float wCore = EvalRoundedDirtyWeight(bmin, bmax, pCore, 0.15f, 0.50f);
    const float wMid = EvalRoundedDirtyWeight(bmin, bmax, pMid, 0.15f, 0.50f);
    const float wOut = EvalRoundedDirtyWeight(bmin, bmax, pOut, 0.15f, 0.50f);
    CHECK(std::fabs(wCore - 1.0f) < 1e-5f && wMid > 0.0f && wMid < 1.0f && wOut == 0.0f,
          "rounded-box dirtyWeight smoothly feathers (core=%.2f mid=%.2f out=%.2f)",
          double(wCore), double(wMid), double(wOut));
}

void TestDirtyLightExtinctionAndRocketFlux()
{
    using qray::ClassifyDirtyLightChange;
    using qray::ComputeDirtyLightHalfExtent;
    using qray::DirtyLightDecision;

    // Weak flying nail (power = 0.10): silent during spawn and flight, localized mode-0 flush on extinction.
    const DirtyLightDecision nailOnset = ClassifyDirtyLightChange(0.10f, 0.10f, false, false, false);
    const DirtyLightDecision nailMove = ClassifyDirtyLightChange(0.10f, 0.0f, true, false, false);
    const DirtyLightDecision nailExt = ClassifyDirtyLightChange(0.10f, 0.10f, false, true, true);
    const float nailExtent = ComputeDirtyLightHalfExtent(10.0f, 0.10f, true);
    CHECK(!nailOnset.emit, "weak nail onset emits no dirty AABB");
    CHECK(!nailMove.emit, "weak nail movement emits no dirty AABB");
    CHECK(nailExt.emit && nailExt.screenStaleFrames == 0u &&
              nailExt.probeStaleFrames == 0u && nailExt.ttlFrames == 4u,
          "weak nail extinction emits localized mode-0 dirty AABB");
    CHECK(nailExtent < 1.0f,
          "weak nail extinction half-extent stays compact (r=%.2f)", double(nailExtent));

    // Rocket explosion dlight (power = 10.0, reach = 64.0): onset stays mode-0, extinction gets full mode-2 flush.
    const DirtyLightDecision rocketOnset = ClassifyDirtyLightChange(10.0f, 10.0f, false, false, false);
    const DirtyLightDecision rocketExt = ClassifyDirtyLightChange(10.0f, 10.0f, false, true, true);
    const float rocketExtent = ComputeDirtyLightHalfExtent(64.0f, 10.0f, true);
    CHECK(rocketOnset.emit && rocketOnset.screenStaleFrames == 0u && rocketOnset.probeStaleFrames == 0u,
          "rocket dlight onset stays mode-0 without screen-stale flush");
    CHECK(rocketExt.emit && rocketExt.screenStaleFrames == 2u &&
              rocketExt.probeStaleFrames == 8u && rocketExt.ttlFrames == 8u,
          "rocket dlight extinction emits full mode-2 screen-stale flush");
    CHECK(rocketExtent >= 8.5f,
          "rocket dlight extinction keeps full half-extent (r=%.2f)", double(rocketExtent));
}

void TestDirtyLightPolicy()
{
    TestDirtyLightPolicyTiers();
    TestDirtyLightPolicyFlashesAndWeight();
    TestDirtyLightExtinctionAndRocketFlux();
}

void VerifyFlatUidTableLookups(const qray::FlatUidTable<4096u> &table, uint32_t gen, uint32_t count)
{
    bool allFound = true;
    bool allMissesClean = true;
    for (uint32_t i = 0u; i < count; ++i)
    {
        const uint64_t key = (uint64_t(gen) << 36u) | (uint64_t(i + 1u) * 0x9E3779B97F4A7C15ull);
        uint32_t value = 0u;
        if (!table.Find(key, &value) || value != i * 2u + 1u)
        {
            allFound = false;
        }
        const uint64_t missKey = (uint64_t(gen + 10u) << 36u) | uint64_t(i);
        if (table.Contains(missKey))
        {
            allMissesClean = false;
        }
    }
    CHECK(allFound, "high-fill lookup returns all exact values");
    CHECK(allMissesClean, "high-fill miss lookups report absent");
}

void RunFlatUidTableGeneration(qray::FlatUidTable<4096u> &table, uint32_t gen, uint32_t maxEntries)
{
    for (uint32_t i = 0u; i < maxEntries; ++i)
    {
        const uint64_t key = (uint64_t(gen) << 36u) | (uint64_t(i + 1u) * 0x9E3779B97F4A7C15ull);
        bool insertedNew = false;
        CHECK(table.TryInsertOrAssign(key, i * 2u + 1u, &insertedNew) && insertedNew,
              "high-fill insert gen=%u i=%u", gen, i);
    }
    CHECK(table.Size() == maxEntries, "full table reports Capacity - 1 entries");

    VerifyFlatUidTableLookups(table, gen, maxEntries);

    const uint64_t firstKey = (uint64_t(gen) << 36u) | 0x9E3779B97F4A7C15ull;
    bool updatedNew = true;
    CHECK(table.TryInsertOrAssign(firstKey, 12345u, &updatedNew) && !updatedNew,
          "overwrite on full table succeeds without growing");
    uint32_t updated = 0u;
    CHECK(table.Find(firstKey, &updated) && updated == 12345u, "overwrite updates stored value");

    bool overflowNew = true;
    CHECK(!table.TryInsertOrAssign(0xF00DBABE0000ull + gen, 1u, &overflowNew) && !overflowNew,
          "insert beyond Capacity - 1 is rejected cleanly");

    table.ResetForNextGeneration();
    CHECK(table.Size() == 0u && !table.Contains(firstKey), "generation reset clears table");
}

void TestFlatUidTableHighFill()
{
    constexpr uint32_t kCap = 4096u;
    constexpr uint32_t kMax = kCap - 1u;
    static_assert(qray::FlatUidTable<kCap>::BucketCount() == kCap * 2u,
                  "FlatUidTable must double its internal bucket array");
    static_assert(qray::FlatUidTable<kCap>::MaxEntries() == kMax,
                  "FlatUidTable max live entries must remain Capacity - 1");

    qray::FlatUidTable<kCap> table;
    for (uint32_t gen = 1u; gen <= 3u; ++gen)
    {
        RunFlatUidTableGeneration(table, gen, kMax);
    }

    table.ForceGenerationForTest(UINT32_MAX);
    bool inserted = false;
    CHECK(table.TryInsertOrAssign(0xABCDEF123456ull, 99u, &inserted) && inserted,
          "insert succeeds at UINT32_MAX generation");
    table.ResetForNextGeneration();
    CHECK(table.Generation() == 1u && table.Size() == 0u && !table.Contains(0xABCDEF123456ull),
          "UINT32_MAX rollover resets buckets safely");

    qray::FlatUidTable<8192u> gridUidTable;
    for (uint32_t i = 0u; i < 4096u; ++i)
    {
        bool ok = gridUidTable.TryInsertOrAssign(0x4000000000000000ull + uint64_t(i), i, nullptr);
        CHECK(ok, "grid table holds full 4096 light sources");
    }
    CHECK(gridUidTable.Size() == 4096u, "grid table tracks all 4096 light UIDs");
}

struct SyntheticDirtyLight
{
    uint64_t uid;
    float    origin[3];
    float    reach;
    float    power;
};

void BuildSyntheticDirtyLightFrame(std::vector<SyntheticDirtyLight> &out, uint32_t frame)
{
    out.clear();
    for (uint32_t i = 0u; i < 64u; ++i)
    {
        out.push_back({ 1000ull + i, { float(i), 0.0f, 1.0f }, 8.0f, 2.0f });
    }
    if (frame >= 4u && frame <= 8u)
    {
        out.push_back({ 9001ull, { 5.0f, float(frame - 4u) * 0.5f, 1.0f }, 12.0f, 6.0f });
    }
}

uint32_t CountAddedOrMovedDirtyLightEvents(const std::vector<SyntheticDirtyLight> &prevLights,
                                           const std::vector<SyntheticDirtyLight> &curLights,
                                           const qray::FlatUidTable<8192u> &uidTable,
                                           std::vector<uint8_t> &matched)
{
    uint32_t emittedEvents = 0u;
    for (const SyntheticDirtyLight &cur : curLights)
    {
        uint32_t prevIdx = 0u;
        if (!uidTable.Find(cur.uid, &prevIdx))
        {
            if (qray::ClassifyDirtyLightChange(cur.power, cur.power, false, false).emit)
            {
                emittedEvents++;
            }
            continue;
        }
        matched[prevIdx] = 1u;
        const SyntheticDirtyLight &prev = prevLights[prevIdx];
        const float dx = cur.origin[0] - prev.origin[0];
        const float dy = cur.origin[1] - prev.origin[1];
        const float dz = cur.origin[2] - prev.origin[2];
        if (dx * dx + dy * dy + dz * dz > 0.15f * 0.15f &&
            qray::ClassifyDirtyLightChange(std::max(cur.power, prev.power), 0.0f, true).emit)
        {
            emittedEvents++;
        }
    }
    return emittedEvents;
}

uint32_t CountRemovedDirtyLightEvents(const std::vector<SyntheticDirtyLight> &prevLights,
                                      const std::vector<uint8_t> &matched)
{
    uint32_t emittedEvents = 0u;
    for (uint32_t i = 0u; i < uint32_t(prevLights.size()); ++i)
    {
        if (matched[i] == 0u &&
            qray::ClassifyDirtyLightChange(prevLights[i].power, prevLights[i].power, false, true).emit)
        {
            emittedEvents++;
        }
    }
    return emittedEvents;
}

void TestSteadyStateDirtyAabbConsistency()
{
    std::vector<SyntheticDirtyLight> prevLights;
    std::vector<SyntheticDirtyLight> curLights;
    qray::FlatUidTable<8192u> uidTable;
    std::vector<uint8_t> matched;

    BuildSyntheticDirtyLightFrame(curLights, 0u);
    for (uint32_t frame = 1u; frame <= 12u; ++frame)
    {
        std::swap(prevLights, curLights);
        BuildSyntheticDirtyLightFrame(curLights, frame);

        uidTable.ResetForNextGeneration();
        matched.assign(prevLights.size(), 0u);
        for (uint32_t i = 0u; i < uint32_t(prevLights.size()); ++i)
        {
            uidTable.TryInsertOrAssign(prevLights[i].uid, i, nullptr);
        }

        const uint32_t emittedEvents =
            CountAddedOrMovedDirtyLightEvents(prevLights, curLights, uidTable, matched) +
            CountRemovedDirtyLightEvents(prevLights, matched);

        const bool expectEvent = (frame >= 4u && frame <= 9u);
        CHECK(expectEvent ? (emittedEvents == 1u) : (emittedEvents == 0u),
              "frame=%u expected %s dirty light event, got %u",
              frame, expectEvent ? "1" : "0", emittedEvents);
    }

    // Idle monster across 8 consecutive frames emits zero dirty AABBs.
    const auto idleA = MonsterPose(2.0f, 3.0f, -1.0f);
    const auto idleB = MonsterPose(2.0f, 3.0f, 1.0f);
    for (int f = 0; f < 8; ++f)
    {
        const auto &prev = (f & 1) ? idleB : idleA;
        const auto &cur = (f & 1) ? idleA : idleB;
        CHECK(!Decide(cur, &prev, DynamicDirtyKind::Dynamic).emit,
              "steady-state idle frame %d emits no dirty AABB", f);
    }
}

} // namespace

int main()
{
    TestShaderModeContract();
    TestEncodingLayout();
    TestFirstPersonIgnoredCompletely();
    TestIdleMonstersNeverOverInvalidate();
    TestMovingAndTeleportingDynamicModels();
    TestTinyProjectilesIgnored();
    TestBrushMovers();
    TestRobustnessAndPriority();
    TestCachedLocalBoundsParity();
    TestMemoryTypeSelection();
    TestDirtyLightPolicy();
    TestFlatUidTableHighFill();
    TestSteadyStateDirtyAabbConsistency();

    std::printf("qray_dynamic_dirty_aabb_tests: %d/%d checks passed\n", g_checks - g_failures, g_checks);
    return g_failures == 0 ? 0 : 1;
}
