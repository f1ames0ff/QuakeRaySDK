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

#include <qray/qray.h>

#include "LiquidWaveMesh.h"
#include "SpatialFrame.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <set>
#include <tuple>
#include <vector>

namespace
{

bool Check(bool cond, const char *msg)
{
    if (!cond)
    {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        return false;
    }
    return true;
}

bool Near(float a, float b, float eps = 1e-4f)
{
    return std::fabs(a - b) <= eps;
}

QrTransform MakeIdentityTransform()
{
    QrTransform t = {};
    t.matrix[0][0] = 1.0f;
    t.matrix[1][1] = 1.0f;
    t.matrix[2][2] = 1.0f;
    return t;
}

QrVertex MakeVert(float x, float y, float z, float nx = 0.0f, float ny = 0.0f, float nz = 1.0f)
{
    QrVertex v = {};
    v.position[0] = x;
    v.position[1] = y;
    v.position[2] = z;
    v.normal[0] = nx;
    v.normal[1] = ny;
    v.normal[2] = nz;
    v.packedColor = 0xFFFFFFFFu;
    v.cluster = 1u;
    return v;
}

struct QuadSpec
{
    float p[4][3];
    float n[3] = { 0.0f, 0.0f, 1.0f };
};

qray::QueuedStaticLiquidUpload MakeQuadUpload(uint64_t uid,
                                            QrParticleMediumKind medium,
                                            const QuadSpec &spec)
{
    qray::QueuedStaticLiquidUpload u;
    u.info.uniqueID = uid;
    u.info.geomType = QR_GEOMETRY_TYPE_STATIC;
    u.info.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    u.info.flags = QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT;
    u.info.transform = MakeIdentityTransform();
    if (medium == QR_PARTICLE_MEDIUM_WATER)
    {
        u.info.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT;
    }
    else if (medium == QR_PARTICLE_MEDIUM_SLIME)
    {
        u.info.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_ACID_REFLECT_REFRACT;
    }
    else if (medium == QR_PARTICLE_MEDIUM_LAVA)
    {
        u.info.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
        u.info.flags |= QR_GEOMETRY_UPLOAD_TURB_WARP_BIT;
    }

    u.vertices = {
        MakeVert(spec.p[0][0], spec.p[0][1], spec.p[0][2], spec.n[0], spec.n[1], spec.n[2]),
        MakeVert(spec.p[1][0], spec.p[1][1], spec.p[1][2], spec.n[0], spec.n[1], spec.n[2]),
        MakeVert(spec.p[2][0], spec.p[2][1], spec.p[2][2], spec.n[0], spec.n[1], spec.n[2]),
        MakeVert(spec.p[3][0], spec.p[3][1], spec.p[3][2], spec.n[0], spec.n[1], spec.n[2]),
    };
    u.indices = { 0u, 1u, 2u, 0u, 2u, 3u };
    u.medium = medium;
    u.RefreshPointers();
    return u;
}

using EdgePoint = std::tuple<int64_t, int64_t, int64_t>;

std::set<EdgePoint> CollectPointsOnYPlane(const std::vector<QrVertex> &verts, float yTarget)
{
    std::set<EdgePoint> pts;
    for (const QrVertex &v : verts)
    {
        if (std::fabs(v.position[1] - yTarget) <= 0.005f)
        {
            pts.emplace(std::llround(v.position[0] * 500.0),
                        std::llround(v.position[1] * 500.0),
                        std::llround(v.position[2] * 500.0));
        }
    }
    return pts;
}

bool TestClassifyStaticLiquidGeometry()
{
    const QrVertex tri[3] = {
        MakeVert(0.0f, 0.0f, 0.0f),
        MakeVert(1.0f, 0.0f, 0.0f),
        MakeVert(0.0f, 1.0f, 0.0f),
    };
    QrGeometryUploadInfo base = {};
    base.geomType = QR_GEOMETRY_TYPE_STATIC;
    base.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    base.pVertices = tri;
    base.vertexCount = 3u;

    base.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT;
    if (!Check(qray::ClassifyStaticLiquidGeometry(base) == QR_PARTICLE_MEDIUM_WATER, "water refl/refr"))
    {
        return false;
    }

    base.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_ONLY_REFLECT;
    if (!Check(qray::ClassifyStaticLiquidGeometry(base) == QR_PARTICLE_MEDIUM_WATER, "water only reflect"))
    {
        return false;
    }

    base.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_ACID_REFLECT_REFRACT;
    if (!Check(qray::ClassifyStaticLiquidGeometry(base) == QR_PARTICLE_MEDIUM_SLIME, "slime refl/refr"))
    {
        return false;
    }

    base.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    if (!Check(qray::ClassifyStaticLiquidGeometry(base) == QR_PARTICLE_MEDIUM_AIR, "plain opaque != liquid"))
    {
        return false;
    }

    base.flags = QR_GEOMETRY_UPLOAD_TURB_WARP_BIT;
    if (!Check(qray::ClassifyStaticLiquidGeometry(base) == QR_PARTICLE_MEDIUM_LAVA, "turb warp lava"))
    {
        return false;
    }

    base.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT;
    if (!Check(qray::ClassifyStaticLiquidGeometry(base) == QR_PARTICLE_MEDIUM_AIR, "glass rejected"))
    {
        return false;
    }

    base.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_PORTAL;
    if (!Check(qray::ClassifyStaticLiquidGeometry(base) == QR_PARTICLE_MEDIUM_AIR, "portal rejected"))
    {
        return false;
    }

    base.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT;
    base.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON;
    if (!Check(qray::ClassifyStaticLiquidGeometry(base) == QR_PARTICLE_MEDIUM_AIR, "first person rejected"))
    {
        return false;
    }

    base.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_SKY;
    if (!Check(qray::ClassifyStaticLiquidGeometry(base) == QR_PARTICLE_MEDIUM_AIR, "sky rejected"))
    {
        return false;
    }

    base.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    base.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
    return Check(qray::ClassifyStaticLiquidGeometry(base) == QR_PARTICLE_MEDIUM_AIR, "dynamic rejected");
}

qray::LiquidWaveBuildResult BuildPoolWithAttachedWaterfall()
{
    const float sceneUp[3] = { 0.0f, 0.0f, 1.0f };

    // Batch A: horizontal water [0, 3] x [0, 2] at z = 0.
    const auto batchA = MakeQuadUpload(
        10ull, QR_PARTICLE_MEDIUM_WATER,
        { { { 0.0f, 0.0f, 0.0f }, { 3.0f, 0.0f, 0.0f }, { 3.0f, 2.0f, 0.0f }, { 0.0f, 2.0f, 0.0f } } });

    // Batch B: horizontal water [0, 3] x [2, 4] + attached vertical waterfall down to z = -2 along y = 4.
    auto batchB = MakeQuadUpload(
        20ull, QR_PARTICLE_MEDIUM_WATER,
        { { { 0.0f, 2.0f, 0.0f }, { 3.0f, 2.0f, 0.0f }, { 3.0f, 4.0f, 0.0f }, { 0.0f, 4.0f, 0.0f } } });
    batchB.vertices.push_back(MakeVert(3.0f, 4.0f, -2.0f, 0.0f, 1.0f, 0.0f));
    batchB.vertices.push_back(MakeVert(0.0f, 4.0f, -2.0f, 0.0f, 1.0f, 0.0f));
    batchB.indices.push_back(3u);
    batchB.indices.push_back(2u);
    batchB.indices.push_back(4u);
    batchB.indices.push_back(3u);
    batchB.indices.push_back(4u);
    batchB.indices.push_back(5u);
    batchB.RefreshPointers();

    return qray::BuildSubdividedLiquidStaticMeshes({ batchA, batchB }, sceneUp);
}

std::set<EdgePoint> CollectWaterfallLipPoints(const std::vector<QrVertex> &verts)
{
    std::set<EdgePoint> s;
    for (const QrVertex &v : verts)
    {
        if (std::fabs(v.position[1] - 4.0f) <= 0.005f && std::fabs(v.position[2]) <= 0.005f)
        {
            s.emplace(std::llround(v.position[0] * 500.0),
                      std::llround(v.position[1] * 500.0),
                      std::llround(v.position[2] * 500.0));
        }
    }
    return s;
}

bool TestSubdivisionConformalSeamAndWaterfall()
{
    const qray::LiquidWaveBuildResult res = BuildPoolWithAttachedWaterfall();

    if (!Check(res.outputs.size() == 3u, "expected 2 horiz batches + 1 steep split") ||
        !Check(res.outputIsWaveSurface.size() == 3u &&
               res.outputIsWaveSurface[0] &&
               res.outputIsWaveSurface[1] &&
               !res.outputIsWaveSurface[2], "wave flags mismatch"))
    {
        return false;
    }

    if (!Check((res.outputs[0].info.flags &
                (QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT |
                 QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT |
                 QR_GEOMETRY_UPLOAD_GENERATE_INVERTED_NORMALS_BIT)) == 0u,
               "smooth wave normals flags mismatch"))
    {
        return false;
    }

    const auto seamA = CollectPointsOnYPlane(res.outputs[0].vertices, 2.0f);
    const auto seamB = CollectPointsOnYPlane(res.outputs[1].vertices, 2.0f);
    if (!Check(seamA.size() > 2u && seamA == seamB, "T-junction mismatch on shared batch seam y = 2"))
    {
        return false;
    }

    const auto lipHoriz = CollectPointsOnYPlane(res.outputs[1].vertices, 4.0f);
    const auto lipSteep = CollectWaterfallLipPoints(res.outputs[2].vertices);
    return Check(lipHoriz.size() > 2u && lipHoriz == lipSteep,
                 "T-junction mismatch on waterfall lip y = 4");
}

bool TestShorePinningWeights()
{
    const qray::LiquidWaveBuildResult res = BuildPoolWithAttachedWaterfall();
    bool sawPinnedBoundary = false;
    bool sawInteriorFull = false;
    for (const qray::ShLiquidWaveRestVertex &rv : res.restVertices)
    {
        const float px = rv.worldRestPosAndShore[0];
        const float py = rv.worldRestPosAndShore[1];
        const float w = rv.worldRestPosAndShore[3];
        const bool onWallOrLip = (px <= 0.01f || px >= 2.99f || py <= 0.01f || py >= 3.99f);
        if (onWallOrLip && Near(w, 0.0f, 0.05f))
        {
            sawPinnedBoundary = true;
        }
        if (px >= 1.0f && px <= 2.0f && py >= 1.5f && py <= 2.5f && Near(w, 1.0f, 1e-4f))
        {
            sawInteriorFull = true;
        }
    }
    return Check(sawPinnedBoundary && sawInteriorFull, "shore pinning / interior fade mismatch");
}

bool TestCoplanarUndersideDedupAndCeiling()
{
    const float sceneUp[3] = { 0.0f, 0.0f, 1.0f };

    // Coplanar double-sided sheet (with rotated bottom quad diagonal) must deduplicate the underside,
    // while an unpaired downward-facing ceiling sheet at another height must be preserved.
    qray::QueuedStaticLiquidUpload doubleSided = MakeQuadUpload(
        30ull, QR_PARTICLE_MEDIUM_WATER,
        { { { 0.0f, 0.0f, 0.0f }, { 2.0f, 0.0f, 0.0f }, { 2.0f, 2.0f, 0.0f }, { 0.0f, 2.0f, 0.0f } } });
    doubleSided.vertices.push_back(MakeVert(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, -1.0f));
    doubleSided.vertices.push_back(MakeVert(2.0f, 0.0f, 0.0f, 0.0f, 0.0f, -1.0f));
    doubleSided.vertices.push_back(MakeVert(2.0f, 2.0f, 0.0f, 0.0f, 0.0f, -1.0f));
    doubleSided.vertices.push_back(MakeVert(0.0f, 2.0f, 0.0f, 0.0f, 0.0f, -1.0f));
    doubleSided.indices.push_back(5u);
    doubleSided.indices.push_back(7u);
    doubleSided.indices.push_back(6u);
    doubleSided.indices.push_back(4u);
    doubleSided.indices.push_back(7u);
    doubleSided.indices.push_back(5u);
    doubleSided.RefreshPointers();

    qray::QueuedStaticLiquidUpload ceilingOnly = MakeQuadUpload(
        31ull, QR_PARTICLE_MEDIUM_WATER,
        { { { 0.0f, 0.0f, 2.0f }, { 2.0f, 0.0f, 2.0f }, { 0.0f, 2.0f, 2.0f }, { 2.0f, 2.0f, 2.0f } },
          { 0.0f, 0.0f, -1.0f } });
    ceilingOnly.indices = { 0u, 2u, 1u, 1u, 2u, 3u };
    ceilingOnly.RefreshPointers();

    const qray::LiquidWaveBuildResult dsRes =
        qray::BuildSubdividedLiquidStaticMeshes({ doubleSided, ceilingOnly }, sceneUp);
    bool sawTopNormal = false;
    bool sawCoplanarBottomNormal = false;
    bool sawCeilingNormal = false;
    bool sawDsBoundaryPinned = false;
    for (const qray::ShLiquidWaveRestVertex &rv : dsRes.restVertices)
    {
        if (rv.worldRestPosAndShore[2] >= 1.0f)
        {
            sawCeilingNormal |= (rv.worldRestNormalAndMaxAmp[2] < -0.9f);
            continue;
        }
        sawTopNormal |= (rv.worldRestNormalAndMaxAmp[2] > 0.9f);
        sawCoplanarBottomNormal |= (rv.worldRestNormalAndMaxAmp[2] < -0.9f);
        const bool onEdgeX = (rv.worldRestPosAndShore[0] <= 0.01f || rv.worldRestPosAndShore[0] >= 1.99f);
        sawDsBoundaryPinned |= (onEdgeX && Near(rv.worldRestPosAndShore[3], 0.0f, 0.05f));
    }
    return Check(sawTopNormal && !sawCoplanarBottomNormal && sawCeilingNormal && sawDsBoundaryPinned,
                 "coplanar underside dedup and unpaired ceiling preservation must remain valid");
}

bool TestAdaptiveVertexCapOnHugeLavaPool()
{
    const float sceneUp[3] = { 0.0f, 0.0f, 1.0f };
    const auto hugePool = MakeQuadUpload(
        40ull, QR_PARTICLE_MEDIUM_LAVA,
        { { { -40.0f, -40.0f, 0.0f }, { 40.0f, -40.0f, 0.0f }, { 40.0f, 40.0f, 0.0f }, { -40.0f, 40.0f, 0.0f } } });
    const qray::LiquidWaveBuildResult hugeRes =
        qray::BuildSubdividedLiquidStaticMeshes({ hugePool }, sceneUp);
    return Check(!hugeRes.restVertices.empty() && hugeRes.restVertices.size() < 64000u,
                 "adaptive vertex cap exceeded");
}

bool TestSpatialFrameLiquidWaveImpulse()
{
    qray::SpatialFrame frame;
    const QrSpatialConvention conv = {
        sizeof(QrSpatialConvention),
        QR_SPATIAL_CONVENTION_VERSION,
        QR_AXIS_POSITIVE_Y,
        QR_AXIS_NEGATIVE_X,
        QR_AXIS_POSITIVE_Z,
        QR_TRUE,
        0,
        {},
    };
    if (!Check(frame.Configure(conv), "SpatialFrame::Configure"))
    {
        return false;
    }

    QrLiquidWaveImpulseInfo imp = {};
    imp.position = { { 4.0f, 8.0f, 2.0f } };
    imp.velocity = { { 1.0f, -3.0f, -5.0f } };
    imp.radius = 0.75f;
    imp.strength = 1.25f;
    imp.medium = QR_PARTICLE_MEDIUM_LAVA;
    imp.flags = QR_LIQUID_WAVE_IMPULSE_RING_BIT | QR_LIQUID_WAVE_IMPULSE_WAKE_BIT;

    const QrLiquidWaveImpulseInfo mapped = frame.LiquidWaveImpulse(imp);
    return Check(Near(mapped.position.data[0], 8.0f), "pos.x") &&
           Check(Near(mapped.position.data[1], -4.0f), "pos.y") &&
           Check(Near(mapped.position.data[2], 2.0f), "pos.z") &&
           Check(Near(mapped.velocity.data[0], -3.0f), "vel.x") &&
           Check(Near(mapped.velocity.data[1], -1.0f), "vel.y") &&
           Check(Near(mapped.velocity.data[2], -5.0f), "vel.z") &&
           Check(Near(mapped.radius, 0.75f), "radius") &&
           Check(Near(mapped.strength, 1.25f), "strength") &&
           Check(mapped.medium == QR_PARTICLE_MEDIUM_LAVA, "medium") &&
           Check(mapped.flags == imp.flags, "flags");
}

bool TestAutomaticLiquidWakeImpulses()
{
    const float up[3] = { 0.0f, 0.0f, 1.0f };
    qray::LiquidPoolSurface pool = {};
    pool.minXY[0] = -5.0f;
    pool.maxXY[0] = 5.0f;
    pool.minXY[1] = -5.0f;
    pool.maxXY[1] = 5.0f;
    pool.planeHeight = 0.0f;
    pool.medium = QR_PARTICLE_MEDIUM_WATER;
    const std::vector<qray::LiquidPoolSurface> pools = { pool };

    qray::LiquidWakeCameraState camState = {};
    std::vector<QrLiquidWaveImpulseInfo> out;

    // Seed camera just above surface.
    const float cam0[3] = { 0.0f, 0.0f, 1.40f };
    qray::GenerateAutomaticLiquidWakeImpulses(pools, up, cam0, true, {}, 0.016f, camState, out, 64u);
    if (!Check(out.empty(), "initial camera seed should emit 0 impulses"))
    {
        return false;
    }

    // Plunge + horizontal motion into pool -> ring + wake.
    out.clear();
    const float cam1[3] = { 0.10f, 0.0f, 0.80f };
    qray::GenerateAutomaticLiquidWakeImpulses(pools, up, cam1, true, {}, 0.016f, camState, out, 64u);
    if (!Check(out.size() == 2u &&
               out[0].flags == QR_LIQUID_WAVE_IMPULSE_RING_BIT &&
               out[1].flags == QR_LIQUID_WAVE_IMPULSE_WAKE_BIT,
               "camera plunge must emit ring + wake"))
    {
        return false;
    }

    // Stationary camera -> 0 impulses.
    out.clear();
    qray::GenerateAutomaticLiquidWakeImpulses(pools, up, cam1, true, {}, 0.016f, camState, out, 64u);
    if (!Check(out.empty(), "stationary camera must not emit wake"))
    {
        return false;
    }

    // First mover without hasPrev must NOT block second swimming mover (continue fix).
    qray::LiquidWakeMoverBounds fresh = {};
    fresh.min[0] = -0.3f; fresh.min[1] = -0.3f; fresh.min[2] = -0.2f;
    fresh.max[0] = 0.3f;  fresh.max[1] = 0.3f;  fresh.max[2] = 0.4f;
    fresh.hasPrev = false;

    qray::LiquidWakeMoverBounds highMismatch = {};
    highMismatch.min[0] = -0.3f; highMismatch.min[1] = -0.3f; highMismatch.min[2] = 4.0f;
    highMismatch.max[0] = 0.3f;  highMismatch.max[1] = 0.3f;  highMismatch.max[2] = 5.0f;
    highMismatch.prevMin[0] = -0.4f; highMismatch.prevMin[1] = -0.3f; highMismatch.prevMin[2] = 4.0f;
    highMismatch.prevMax[0] = 0.2f;  highMismatch.prevMax[1] = 0.3f;  highMismatch.prevMax[2] = 5.0f;
    highMismatch.hasPrev = true;

    qray::LiquidWakeMoverBounds swimmer = {};
    swimmer.prevMin[0] = 0.8f; swimmer.prevMin[1] = -0.3f; swimmer.prevMin[2] = -0.3f;
    swimmer.prevMax[0] = 1.4f; swimmer.prevMax[1] = 0.3f;  swimmer.prevMax[2] = 0.5f;
    swimmer.min[0] = 0.9f;     swimmer.min[1] = -0.3f;     swimmer.min[2] = -0.3f;
    swimmer.max[0] = 1.5f;     swimmer.max[1] = 0.3f;      swimmer.max[2] = 0.5f;
    swimmer.hasPrev = true;

    out.clear();
    qray::GenerateAutomaticLiquidWakeImpulses(
        pools, up, nullptr, false, { fresh, highMismatch, swimmer }, 0.016f, camState, out, 64u);
    return Check(out.size() == 1u &&
                 out[0].flags == QR_LIQUID_WAVE_IMPULSE_WAKE_BIT &&
                 out[0].medium == QR_PARTICLE_MEDIUM_WATER,
                 "mover without hasPrev must not block subsequent swimming mover");
}

bool ExpectZeroImpulsesWalk(const std::vector<qray::LiquidPoolSurface> &pools,
                            const float posA[3],
                            const float posB[3],
                            const char *msg)
{
    const float up[3] = { 0.0f, 0.0f, 1.0f };
    qray::LiquidWakeCameraState camState = {};
    std::vector<QrLiquidWaveImpulseInfo> out;
    qray::GenerateAutomaticLiquidWakeImpulses(pools, up, posA, true, {}, 0.016f, camState, out, 64u);
    out.clear();
    qray::GenerateAutomaticLiquidWakeImpulses(pools, up, posB, true, {}, 0.016f, camState, out, 64u);
    return Check(out.empty(), msg);
}

bool TestNoPhantomWakeOnDryLedges()
{
    const float up[3] = { 0.0f, 0.0f, 1.0f };

    // Build an L-shaped pool via BuildSubdividedLiquidStaticMeshes so tris2D are populated:
    // Arm 1: [0, 4] x [0, 2], Arm 2: [0, 2] x [2, 4] at z = 0.
    // Dry cutout inside AABB [0, 4] x [0, 4] is [2.2, 3.8] x [2.2, 3.8].
    qray::QueuedStaticLiquidUpload lPool = MakeQuadUpload(
        90ull, QR_PARTICLE_MEDIUM_WATER,
        { { { 0.0f, 0.0f, 0.0f }, { 4.0f, 0.0f, 0.0f }, { 4.0f, 2.0f, 0.0f }, { 0.0f, 2.0f, 0.0f } } });
    lPool.vertices.push_back(MakeVert(0.0f, 4.0f, 0.0f));
    lPool.vertices.push_back(MakeVert(2.0f, 4.0f, 0.0f));
    lPool.vertices.push_back(MakeVert(2.0f, 2.0f, 0.0f));
    lPool.indices.push_back(3u);
    lPool.indices.push_back(6u);
    lPool.indices.push_back(5u);
    lPool.indices.push_back(3u);
    lPool.indices.push_back(5u);
    lPool.indices.push_back(4u);
    lPool.RefreshPointers();

    const qray::LiquidWaveBuildResult lRes = qray::BuildSubdividedLiquidStaticMeshes({ lPool }, up);
    if (!Check(lRes.pools.size() == 1u && !lRes.pools[0].tris2D.empty(), "L-shaped pool must populate tris2D"))
    {
        return false;
    }

    const float ledgeA[3] = { 1.0f, 1.0f, 1.20f };
    const float ledgeB[3] = { 1.25f, 1.0f, 1.20f };
    const float outA[3] = { -0.10f, 1.0f, 0.80f };
    const float outB[3] = { -0.10f, 1.25f, 0.80f };
    const float dryA[3] = { 3.0f, 3.0f, 0.80f };
    const float dryB[3] = { 3.25f, 3.0f, 0.80f };
    if (!ExpectZeroImpulsesWalk(lRes.pools, ledgeA, ledgeB, "walking on dry ledge above water must emit 0 impulses") ||
        !ExpectZeroImpulsesWalk(lRes.pools, outA, outB, "walking just outside pool edge must emit 0 impulses") ||
        !ExpectZeroImpulsesWalk(lRes.pools, dryA, dryB, "walking inside dry cutout of L-pool must emit 0 impulses"))
    {
        return false;
    }

    // Wet arm of L-pool -> emits wake, then exit upward onto dry ledge and strafe -> 0 impulses.
    std::vector<QrLiquidWaveImpulseInfo> out;
    qray::LiquidWakeCameraState camState = {};
    const float wetA[3] = { 1.0f, 3.0f, 0.80f };
    const float wetB[3] = { 1.25f, 3.0f, 0.80f };
    qray::GenerateAutomaticLiquidWakeImpulses(lRes.pools, up, wetA, true, {}, 0.016f, camState, out, 64u);
    out.clear();
    qray::GenerateAutomaticLiquidWakeImpulses(lRes.pools, up, wetB, true, {}, 0.016f, camState, out, 64u);
    if (!Check(out.size() == 1u && out[0].flags == QR_LIQUID_WAVE_IMPULSE_WAKE_BIT,
               "wading inside L-pool wet arm must emit wake"))
    {
        return false;
    }

    out.clear();
    const float exitPos[3] = { 1.25f, 3.0f, 1.35f };
    qray::GenerateAutomaticLiquidWakeImpulses(lRes.pools, up, exitPos, true, {}, 0.016f, camState, out, 64u);
    if (!Check(out.empty(), "exiting upward onto dry ledge must emit 0 impulses"))
    {
        return false;
    }
    out.clear();
    const float exitStrafe[3] = { 1.50f, 3.0f, 1.35f };
    qray::GenerateAutomaticLiquidWakeImpulses(lRes.pools, up, exitStrafe, true, {}, 0.016f, camState, out, 64u);
    return Check(out.empty(), "strafing after exiting onto dry ledge must emit 0 impulses");
}

bool TestLavaPoolDynamicsAndImpulses()
{
    const float up[3] = { 0.0f, 0.0f, 1.0f };
    const auto lavaPool = MakeQuadUpload(
        91ull, QR_PARTICLE_MEDIUM_LAVA,
        { { { 0.0f, 0.0f, 0.0f }, { 4.0f, 0.0f, 0.0f }, { 4.0f, 4.0f, 0.0f }, { 0.0f, 4.0f, 0.0f } } });
    const qray::LiquidWaveBuildResult lavaRes = qray::BuildSubdividedLiquidStaticMeshes({ lavaPool }, up);
    if (!Check(lavaRes.pools.size() == 1u &&
               Near(lavaRes.pools[0].waveSpeed, 2.15f) &&
               Near(lavaRes.pools[0].damping, 0.72f) &&
               Near(lavaRes.pools[0].maxAmplitude, 0.28f),
               "lava pool wave physics must be synced"))
    {
        return false;
    }

    qray::LiquidWakeCameraState camState = {};
    std::vector<QrLiquidWaveImpulseInfo> out;
    const float lavaCam0[3] = { 2.0f, 2.0f, 1.30f };
    const float lavaCam1[3] = { 2.12f, 2.0f, 0.70f };
    qray::GenerateAutomaticLiquidWakeImpulses(lavaRes.pools, up, lavaCam0, true, {}, 0.016f, camState, out, 64u);
    out.clear();
    qray::GenerateAutomaticLiquidWakeImpulses(lavaRes.pools, up, lavaCam1, true, {}, 0.016f, camState, out, 64u);
    return Check(out.size() == 2u &&
                 out[0].flags == QR_LIQUID_WAVE_IMPULSE_RING_BIT &&
                 out[0].radius >= 0.52f &&
                 out[0].strength >= 0.95f &&
                 out[1].flags == QR_LIQUID_WAVE_IMPULSE_WAKE_BIT,
                 "lava plunge + wade must emit strong ring + wake");
}

} // namespace

int main()
{
    if (!TestClassifyStaticLiquidGeometry() ||
        !TestSubdivisionConformalSeamAndWaterfall() ||
        !TestShorePinningWeights() ||
        !TestCoplanarUndersideDedupAndCeiling() ||
        !TestAdaptiveVertexCapOnHugeLavaPool() ||
        !TestSpatialFrameLiquidWaveImpulse() ||
        !TestAutomaticLiquidWakeImpulses() ||
        !TestNoPhantomWakeOnDryLedges() ||
        !TestLavaPoolDynamicsAndImpulses())
    {
        return 1;
    }

    std::printf("LiquidWaveTests PASSED\n");
    return 0;
}
