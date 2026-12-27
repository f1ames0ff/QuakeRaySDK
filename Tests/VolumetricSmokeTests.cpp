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

#include "VolumetricSmoke.h"
#include "UnderwaterLiquidClouds.h"
#include "RHI/RhiLightShaftVolumePass.h"
#include "RHI/RhiRtGodRaysPass.h"
#include "LightShaftMath.h"

#include <algorithm>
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

bool NearlyEqual(float a, float b, float eps = 1e-4f)
{
    return std::fabs(a - b) <= eps * (1.0f + std::fabs(a) + std::fabs(b));
}

QrTransform IdentityTransform()
{
    QrTransform t{};
    t.matrix[0][0] = 1.0f;
    t.matrix[1][1] = 1.0f;
    t.matrix[2][2] = 1.0f;
    return t;
}

struct SmokeVertexSpec
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float age01 = 0.0f;
    float radius = 0.0f;
    float seed = 0.0f;
    float alpha = 0.0f;
    float density = 0.0f;
    float cornerX = 0.0f;
    float cornerY = 0.0f;
    uint32_t packedColor = 0u;
    uint32_t cluster = 0u;
};

QrVertex MakeSmokeVertex(const SmokeVertexSpec &s)
{
    QrVertex v{};
    v.position[0] = s.x;
    v.position[1] = s.y;
    v.position[2] = s.z;
    v.normal[0] = s.age01;
    v.normal[1] = s.radius;
    v.normal[2] = s.seed;
    v.texCoord[0] = s.cornerX;
    v.texCoord[1] = s.cornerY;
    v.texCoordLayer1[0] = s.alpha;
    v.texCoordLayer1[1] = s.density;
    v.packedColor = s.packedColor;
    v.cluster = s.cluster;
    return v;
}

void AppendQuadVertices(std::vector<QrVertex> &verts, SmokeVertexSpec spec)
{
    spec.cornerX = -1.0f; spec.cornerY = -1.0f; verts.push_back(MakeSmokeVertex(spec));
    spec.cornerX = 1.0f;  spec.cornerY = -1.0f; verts.push_back(MakeSmokeVertex(spec));
    spec.cornerX = 1.0f;  spec.cornerY = 1.0f;  verts.push_back(MakeSmokeVertex(spec));
    spec.cornerX = -1.0f; spec.cornerY = 1.0f;  verts.push_back(MakeSmokeVertex(spec));
}

void TestStructLayouts()
{
    CHECK(qray::MAX_ACTIVE_VOLUMETRIC_SMOKE_PUFFS == 1024u, "MAX_ACTIVE_VOLUMETRIC_SMOKE_PUFFS must be 1024");
    CHECK(sizeof(qray::VolumetricSmokePuff) == 80, "VolumetricSmokePuff must be 80 bytes");
    CHECK(sizeof(qray::VolumetricSmokeLit) == 128, "VolumetricSmokeLit must be 128 bytes");
    CHECK(sizeof(qray::VolumetricSmokeParams) == 80, "VolumetricSmokeParams must be 80 bytes");
    CHECK(sizeof(qray::RhiLightShaftVolumePass::Params) == 9424, "RhiLightShaftVolumePass::Params must be 9424 bytes");
    CHECK(sizeof(qray::RhiRtGodRaysPass::Params) == 9424, "RhiRtGodRaysPass::Params must be 9424 bytes");
}

void TestIndexedQuadExtraction()
{
    std::vector<QrVertex> verts;
    AppendQuadVertices(verts, { 1.0f, 2.0f, -5.0f, 0.25f, 1.5f, 7.25f, 0.8f, 1.2f, 0.f, 0.f, 0xFF336699u, 12u });
    const uint32_t indices[6] = { 0, 1, 2, 0, 2, 3 };

    QrRasterizedGeometryUploadInfo info{};
    info.pVertices = verts.data();
    info.vertexCount = static_cast<uint32_t>(verts.size());
    info.pIndices = indices;
    info.indexCount = 6;
    info.transform = IdentityTransform();
    info.smokeNoise = { { 0.4f, 0.8f, 1.6f, 0.9f } };
    info.smokeLook = { { 0.35f, 0.25f, 1.4f, 1.3f } };

    std::vector<qray::VolumetricSmokePuff> puffs;
    qray::ExtractVolumetricSmokePuffs(info, 99u, puffs);

    CHECK(puffs.size() == 1, "Indexed 4-vertex quad must produce exactly 1 puff");
    if (puffs.size() == 1)
    {
        CHECK(NearlyEqual(puffs[0].centerRadius[0], 1.0f), "center x");
        CHECK(NearlyEqual(puffs[0].centerRadius[1], 2.0f), "center y");
        CHECK(NearlyEqual(puffs[0].centerRadius[2], -5.0f), "center z");
        CHECK(NearlyEqual(puffs[0].centerRadius[3], 1.5f), "radius");
        CHECK(NearlyEqual(puffs[0].ageSeedAlphaDens[0], 0.25f), "age01");
        CHECK(NearlyEqual(puffs[0].ageSeedAlphaDens[1], 7.25f), "seed");
        CHECK(NearlyEqual(puffs[0].ageSeedAlphaDens[2], 0.8f), "alpha");
        CHECK(NearlyEqual(puffs[0].ageSeedAlphaDens[3], 1.2f), "density");
        CHECK(puffs[0].packedColor == 0xFF336699u, "packedColor");
        CHECK(puffs[0].cluster == 12u, "cluster");
        CHECK(puffs[0].textureIndex == 99u, "textureIndex");
    }
}

void TestNonIndexedAndTransformScaling()
{
    const SmokeVertexSpec base{ 1.0f, 0.0f, 2.0f, 0.1f, 0.5f, 3.0f, 0.7f, 1.0f, 0.f, 0.f, 0x00112233u, 5u };
    std::vector<QrVertex> corners;
    AppendQuadVertices(corners, base);
    const std::vector<QrVertex> verts = { corners[0], corners[1], corners[2], corners[0], corners[2], corners[3] };

    QrTransform xform = IdentityTransform();
    xform.matrix[0][0] = 2.0f;
    xform.matrix[1][1] = 3.0f;
    xform.matrix[2][2] = 1.0f;
    xform.matrix[0][3] = 10.0f;
    xform.matrix[1][3] = -4.0f;
    xform.matrix[2][3] = 1.0f;

    QrRasterizedGeometryUploadInfo info{};
    info.pVertices = verts.data();
    info.vertexCount = static_cast<uint32_t>(verts.size());
    info.transform = xform;

    std::vector<qray::VolumetricSmokePuff> puffs;
    qray::ExtractVolumetricSmokePuffs(info, 4u, puffs);

    CHECK(puffs.size() == 1, "RGB-only packedColor with 0x00 alpha and 6-vert quad must extract 1 puff");
    if (puffs.size() == 1)
    {
        CHECK(NearlyEqual(puffs[0].centerRadius[0], 12.0f), "transformed center x");
        CHECK(NearlyEqual(puffs[0].centerRadius[1], -4.0f), "transformed center y");
        CHECK(NearlyEqual(puffs[0].centerRadius[2], 3.0f), "transformed center z");
        CHECK(NearlyEqual(puffs[0].centerRadius[3], 1.5f), "radius scaled by max column scale 3.0");
        CHECK(puffs[0].lookParams[3] > 0.0f, "zero smokeLook defaults cleanly");
    }
}

void TestFilteringNegativeZeroAndCap()
{
    const float negZero = -0.0f;
    const float nanVal = std::numeric_limits<float>::quiet_NaN();

    std::vector<QrVertex> verts = {
        MakeSmokeVertex({ +0.0f, 0.0f, -3.0f, 0.2f, 1.0f, 1.0f, 0.5f, 1.0f, -1.0f, -1.0f, 0xFFFFFFFFu, 1u }),
        MakeSmokeVertex({ negZero, 0.0f, -3.0f, 0.2f, 1.0f, 1.0f, 0.5f, 1.0f, 1.0f, 1.0f, 0xFFFFFFFFu, 1u }),
        MakeSmokeVertex({ 1.0f, 0.0f, -3.0f, 1.0f, 1.0f, 2.0f, 0.5f, 1.0f, 0.0f, 0.0f, 0xFFFFFFFFu, 1u }),
        MakeSmokeVertex({ 2.0f, 0.0f, -3.0f, 0.2f, 0.0f, 3.0f, 0.5f, 1.0f, 0.0f, 0.0f, 0xFFFFFFFFu, 1u }),
        MakeSmokeVertex({ nanVal, 0.0f, -3.0f, 0.2f, 1.0f, 4.0f, 0.5f, 1.0f, 0.0f, 0.0f, 0xFFFFFFFFu, 1u }),
        MakeSmokeVertex({ 3.0f, 0.0f, -3.0f, 0.2f, 1.0f, 5.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0xFFFFFFFFu, 1u }),
    };

    QrRasterizedGeometryUploadInfo info{};
    info.pVertices = verts.data();
    info.vertexCount = static_cast<uint32_t>(verts.size());
    info.transform = IdentityTransform();

    std::vector<qray::VolumetricSmokePuff> puffs;
    qray::ExtractVolumetricSmokePuffs(info, 0u, puffs);
    CHECK(puffs.size() == 1, "Filtering drops expired/zero/NaN puffs and deduplicates -0.0f");

    std::vector<QrVertex> manyVerts;
    manyVerts.reserve(qray::MAX_VOLUMETRIC_SMOKE_PUFFS + 64u);
    for (uint32_t i = 0; i < qray::MAX_VOLUMETRIC_SMOKE_PUFFS + 64u; i++)
    {
        manyVerts.push_back(MakeSmokeVertex({
            static_cast<float>(i), 0.0f, -5.0f, 0.2f, 1.0f, static_cast<float>(i), 0.5f, 1.0f,
            0.0f, 0.0f, 0xFFFFFFFFu, 1u }));
    }

    puffs.clear();
    info.pVertices = manyVerts.data();
    info.vertexCount = static_cast<uint32_t>(manyVerts.size());
    qray::ExtractVolumetricSmokePuffs(info, 0u, puffs);
    CHECK(puffs.size() == qray::MAX_VOLUMETRIC_SMOKE_PUFFS, "Extraction caps at MAX_VOLUMETRIC_SMOKE_PUFFS");
}

void TestCompactVolumetricSmokePuffs()
{
    std::vector<qray::VolumetricSmokePuff> trail;
    trail.reserve(241u);
    for (uint32_t i = 0u; i < 240u; i++)
    {
        qray::VolumetricSmokePuff p{};
        p.centerRadius[0] = 1.0f + 0.03f * float(i);
        p.centerRadius[1] = 0.0f;
        p.centerRadius[2] = -5.0f;
        p.centerRadius[3] = 0.40f;
        p.ageSeedAlphaDens[0] = 0.2f;
        p.ageSeedAlphaDens[1] = 0.1f + 0.37f * float(i);
        p.ageSeedAlphaDens[2] = 0.9f;
        p.ageSeedAlphaDens[3] = 1.5f;
        p.packedColor = 0xFF808080u;
        trail.push_back(p);
    }

    std::vector<qray::VolumetricSmokePuff> compacted;
    qray::CompactVolumetricSmokePuffs(trail.data(), static_cast<uint32_t>(trail.size()), compacted);
    CHECK(compacted.size() >= 45u && compacted.size() <= 112u,
          "Tight rocket trail preserves close spacing (~0.30*r) for smooth froxel splatting");

    float maxDens = 0.0f;
    for (const auto &p : compacted)
    {
        maxDens = std::max(maxDens, p.ageSeedAlphaDens[3]);
    }
    CHECK(maxDens > 1.5f && maxDens <= 3.2f,
          "Compaction applies bounded density compensation");

    qray::VolumetricSmokePuff distant = trail.front();
    distant.centerRadius[0] = 25.0f;
    distant.ageSeedAlphaDens[1] = 999.0f;
    trail.push_back(distant);

    std::vector<qray::VolumetricSmokePuff> compactedPlusDistant;
    qray::CompactVolumetricSmokePuffs(trail.data(), static_cast<uint32_t>(trail.size()), compactedPlusDistant);
    CHECK(compactedPlusDistant.size() == compacted.size() + 1u,
          "Adding distant puff preserves existing compacted puffs");

    bool nearIdentical = compactedPlusDistant.size() == compacted.size() + 1u;
    if (nearIdentical)
    {
        for (size_t i = 0; i < compacted.size(); i++)
        {
            if (!NearlyEqual(compactedPlusDistant[i].centerRadius[0], compacted[i].centerRadius[0]) ||
                !NearlyEqual(compactedPlusDistant[i].ageSeedAlphaDens[1], compacted[i].ageSeedAlphaDens[1]))
            {
                nearIdentical = false;
                break;
            }
        }
    }
    CHECK(nearIdentical, "Existing compacted positions and seeds remain temporally stable");
}

void TestVolumetricSmokeCameraFar()
{
    CHECK(qray::kVolumetricSmokeMinVolumeFarMeters >= 50.0f,
          "Volumetric smoke minimum volume far floor is at least 50m");
    CHECK(qray::ResolveVolumetricCameraFar(false, 2.5f, 0.01f, 500.0f, false, true) >= 50.0f,
          "Volumetric smoke extends volumetricCameraFar to >= 50m even with small explicit far and no light shafts");
    CHECK(NearlyEqual(qray::ResolveVolumetricCameraFar(false, 16.0f, 0.01f, 500.0f, true, true), 50.0f),
          "Volumetric smoke overrides 16m floor up to 50m floor");
    CHECK(NearlyEqual(qray::ResolveVolumetricCameraFar(false, 80.0f, 0.01f, 500.0f, false, true), 80.0f),
          "Explicit >50m volumetricFar is preserved");
    CHECK(NearlyEqual(qray::ResolveVolumetricCameraFar(false, 0.0f, 0.01f, 500.0f, false, false), 2.5f),
          "Without volumetric smoke or shafts, legacy fallback stays at 2.5m");
}

void TestExplicitZeroSmokeParams()
{
    const QrVertex vert = MakeSmokeVertex({ 0.0f, 0.0f, -5.0f, 0.25f, 1.0f, 2.0f, 0.8f, 1.5f, 0.0f, 0.0f, 0xFFFFFFFFu, 1u });

    QrRasterizedGeometryUploadInfo infoZeroLook{};
    infoZeroLook.pVertices = &vert;
    infoZeroLook.vertexCount = 1;
    infoZeroLook.transform = IdentityTransform();
    infoZeroLook.smokeNoise = { { 0.0f, 0.0f, 0.0f, 0.0f } };
    infoZeroLook.smokeLook = { { 0.0f, 0.0f, 2.0f, 0.0f } };

    std::vector<qray::VolumetricSmokePuff> puffs;
    qray::ExtractVolumetricSmokePuffs(infoZeroLook, 0u, puffs);
    CHECK(puffs.size() == 1, "Explicit host lookParams extracts 1 puff");
    if (puffs.size() == 1)
    {
        CHECK(NearlyEqual(puffs[0].noiseParams[0], 0.0f), "explicit zero shape preserved");
        CHECK(NearlyEqual(puffs[0].noiseParams[1], 0.0f), "explicit zero medium preserved");
        CHECK(NearlyEqual(puffs[0].noiseParams[2], 0.0f), "explicit zero detail preserved");
        CHECK(NearlyEqual(puffs[0].noiseParams[3], 0.0f), "explicit zero wind preserved");
        CHECK(NearlyEqual(puffs[0].lookParams[0], 0.0f), "explicit zero displace preserved");
        CHECK(NearlyEqual(puffs[0].lookParams[1], 0.0f), "explicit zero breakup preserved");
        CHECK(NearlyEqual(puffs[0].lookParams[2], 2.0f), "explicit edgePower preserved");
        CHECK(NearlyEqual(puffs[0].lookParams[3], 0.0f), "explicit zero edgeGain preserved");
    }

    puffs.clear();
    QrRasterizedGeometryUploadInfo infoZeroNoiseCh{};
    infoZeroNoiseCh.pVertices = &vert;
    infoZeroNoiseCh.vertexCount = 1;
    infoZeroNoiseCh.transform = IdentityTransform();
    infoZeroNoiseCh.smokeNoise = { { 0.0f, 4.0f, 0.0f, 0.2f } };
    infoZeroNoiseCh.smokeLook = { { 1.0f, 0.25f, 2.0f, 1.0f } };
    qray::ExtractVolumetricSmokePuffs(infoZeroNoiseCh, 0u, puffs);
    CHECK(puffs.size() == 1, "Mixed noise channels extract 1 puff");
    if (puffs.size() == 1)
    {
        CHECK(NearlyEqual(puffs[0].noiseParams[0], 0.0f), "shape stays 0 while medium is 4");
        CHECK(NearlyEqual(puffs[0].noiseParams[1], 4.0f), "medium stays 4");
        CHECK(NearlyEqual(puffs[0].noiseParams[2], 0.0f), "detail stays 0 while medium is 4");
    }
}

QrMediumVolume MakeWaterBox(float cx, float cy, float cz, float hx, float hy, float hz)
{
    QrMediumVolume vol{};
    vol.kind = QR_PARTICLE_MEDIUM_WATER;
    vol.worldFromLocal.matrix[0][0] = hx;
    vol.worldFromLocal.matrix[1][1] = hy;
    vol.worldFromLocal.matrix[2][2] = hz;
    vol.worldFromLocal.matrix[0][3] = cx;
    vol.worldFromLocal.matrix[1][3] = cy;
    vol.worldFromLocal.matrix[2][3] = cz;
    return vol;
}

void VerifyLiquidCloudPuffBoundsAndTint(
    const qray::VolumetricSmokePuff &p,
    float &prevAcidR,
    bool &acidExpanded)
{
    const float cx = p.centerRadius[0];
    const float cy = p.centerRadius[1];
    const float cz = p.centerRadius[2];
    const float r = p.centerRadius[3];
    CHECK((p.flags & qray::SMOKE_PUFF_FLAG_LIQUID_CLOUD) != 0u,
          "Liquid cloud puff must carry SMOKE_PUFF_FLAG_LIQUID_CLOUD");
    // Strict top surface and wall/floor clearance margins.
    CHECK(cy + r <= 3.0f - qray::UnderwaterLiquidClouds::kTopSurfaceMarginMeters + 1e-4f,
          "Underwater cloud sphere must keep top surface margin");
    CHECK(cy - r >= 0.0f + qray::UnderwaterLiquidClouds::kWallMarginMeters - 1e-4f,
          "Underwater cloud sphere must keep floor margin");
    CHECK(cx - r >= -2.0f + qray::UnderwaterLiquidClouds::kWallMarginMeters - 1e-4f &&
              cx + r <= 2.0f - qray::UnderwaterLiquidClouds::kWallMarginMeters + 1e-4f,
          "Underwater cloud sphere must keep X wall margins");
    CHECK(cz - r >= -2.0f + qray::UnderwaterLiquidClouds::kWallMarginMeters - 1e-4f &&
              cz + r <= 2.0f - qray::UnderwaterLiquidClouds::kWallMarginMeters + 1e-4f,
          "Underwater cloud sphere must keep Z wall margins");

    const uint32_t cr = p.packedColor & 0xFFu;
    const uint32_t cg = (p.packedColor >> 8u) & 0xFFu;
    const uint32_t cb = (p.packedColor >> 16u) & 0xFFu;
    if (cg > cr * 2u)
    {
        if (prevAcidR > 0.0f && r > prevAcidR + 0.01f)
        {
            acidExpanded = true;
        }
        prevAcidR = std::max(prevAcidR, r);
        CHECK(cg >= 28u && cg <= 44u && cg > cr * 2u && cg > cb * 8u,
              "Acid cloud tint must stay dark translucent vivid green");
    }
    else
    {
        CHECK(cr >= 10u && cr <= 20u && cg == 0u && cb == 0u,
              "Blood cloud tint must stay pure deep dark crimson");
    }
}

void VerifyBspSubdividedAndLShapedLiquidPools(qray::UnderwaterLiquidClouds &mgr, const float up[3])
{
    std::vector<qray::VolumetricSmokePuff> puffs;
    // BSP-subdivided pool: thin 0.16m wall-adjacent and top-adjacent leaf boxes joined to 1.6m main leaf.
    const std::vector<QrMediumVolume> bspSubdividedPool = {
        MakeWaterBox(-1.92f, 1.42f, 0.0f, 0.08f, 1.42f, 2.0f), // thin 0.16m X slice next to wall x = -2.0
        MakeWaterBox(-1.02f, 1.42f, 0.0f, 0.82f, 1.42f, 2.0f), // main 1.64m X pool x in [-1.84, -0.20]
        MakeWaterBox(-1.02f, 2.92f, 0.0f, 0.98f, 0.08f, 2.0f), // thin 0.16m top slice y in [2.84, 3.00]
    };
    qray::LiquidCloudEvent thinWallBlood;
    thinWallBlood.kind = qray::LiquidCloudKind::Blood;
    thinWallBlood.position[0] = -1.91f;
    thinWallBlood.position[1] = 1.40f;
    thinWallBlood.position[2] = 0.0f;
    mgr.AddEvent(thinWallBlood, bspSubdividedPool, up);

    qray::LiquidCloudEvent thinTopAcid;
    thinTopAcid.kind = qray::LiquidCloudKind::Acid;
    thinTopAcid.position[0] = -1.00f;
    thinTopAcid.position[1] = 2.91f;
    thinTopAcid.position[2] = 0.5f;
    mgr.AddEvent(thinTopAcid, bspSubdividedPool, up);

    CHECK(mgr.GetActiveCount() == 2u,
          "Spawns inside thin 0.16m BSP water slices adjacent to main pool must nudge across seam");
    for (int step = 0; step < 12; step++)
    {
        mgr.Step(0.10f, bspSubdividedPool, up, puffs);
        for (const auto &p : puffs)
        {
            const float cx = p.centerRadius[0];
            const float cy = p.centerRadius[1];
            const float cz = p.centerRadius[2];
            const float r = p.centerRadius[3];
            CHECK(cy + r <= 3.0f - qray::UnderwaterLiquidClouds::kTopSurfaceMarginMeters + 1e-3f &&
                      cy - r >= 0.0f + qray::UnderwaterLiquidClouds::kWallMarginMeters - 1e-3f &&
                      cx - r >= -2.0f + qray::UnderwaterLiquidClouds::kWallMarginMeters - 1e-3f &&
                      cx + r <= -0.04f - qray::UnderwaterLiquidClouds::kWallMarginMeters + 1e-3f &&
                      cz - r >= -2.0f + qray::UnderwaterLiquidClouds::kWallMarginMeters - 1e-3f &&
                      cz + r <= 2.0f - qray::UnderwaterLiquidClouds::kWallMarginMeters + 1e-3f,
                  "Nudged BSP-slice cloud must respect outer water union margins");
        }
    }
    mgr.Clear();

    // L-shaped water union (solid/air pillar occupies x > 0 && z > 0):
    // verifies diagonal corner clearance prevents clouds from protruding across reflex corners.
    const std::vector<QrMediumVolume> lShapedPool = {
        MakeWaterBox(0.0f, 1.5f, -1.0f, 2.0f, 1.5f, 1.0f), // x in [-2, 2], z in [-2, 0]
        MakeWaterBox(-1.0f, 1.5f, 1.0f, 1.0f, 1.5f, 1.0f), // x in [-2, 0], z in [0, 2]
    };
    qray::LiquidCloudEvent cornerBlood;
    cornerBlood.kind = qray::LiquidCloudKind::Blood;
    cornerBlood.position[0] = -0.35f;
    cornerBlood.position[1] = 1.5f;
    cornerBlood.position[2] = -0.35f;
    mgr.AddEvent(cornerBlood, lShapedPool, up);
    CHECK(mgr.GetActiveCount() == 1u, "L-shaped pool interior arm must allow cloud spawn");
    for (int step = 0; step < 15; step++)
    {
        mgr.Step(0.10f, lShapedPool, up, puffs);
        for (const auto &p : puffs)
        {
            const float cx = p.centerRadius[0];
            const float cz = p.centerRadius[2];
            const float r = p.centerRadius[3];
            const float diagX = cx + r * 0.57735f;
            const float diagZ = cz + r * 0.57735f;
            CHECK(!(diagX > 0.0f && diagZ > 0.0f),
                  "L-shaped water cloud diagonal bound must never protrude into solid reflex corner");
        }
    }
}

void TestUnderwaterLiquidCloudsContainmentAndLifecycle()
{
    const float up[3] = { 0.0f, 1.0f, 0.0f };
    // Water pool: x in [-2, 2], y in [0, 3], z in [-2, 2].
    const std::vector<QrMediumVolume> waterPool = { MakeWaterBox(0.0f, 1.5f, 0.0f, 2.0f, 1.5f, 2.0f) };

    qray::UnderwaterLiquidClouds mgr;
    qray::LiquidCloudEvent nearSurface;
    nearSurface.kind = qray::LiquidCloudKind::Blood;
    nearSurface.position[0] = 1.98f;
    nearSurface.position[1] = 2.98f; // right under top water surface!
    nearSurface.position[2] = -1.97f;
    nearSurface.size = 0.04f;
    mgr.AddEvent(nearSurface, waterPool, up);

    qray::LiquidCloudEvent acidWall;
    acidWall.kind = qray::LiquidCloudKind::Acid;
    acidWall.position[0] = 0.0f;
    acidWall.position[1] = 1.5f;
    acidWall.position[2] = 0.0f;
    acidWall.size = 0.03f;
    mgr.AddEvent(acidWall, waterPool, up);

    // Same-position blood + acid must remain 2 distinct clouds (never merge blood with acid).
    CHECK(mgr.GetActiveCount() == 2u, "Distinct Blood and Acid clouds must not merge");

    // Adding another nearby Blood event merges with existing Blood cloud.
    qray::LiquidCloudEvent bloodNear = nearSurface;
    bloodNear.position[1] = 2.85f;
    mgr.AddEvent(bloodNear, waterPool, up);
    CHECK(mgr.GetActiveCount() == 2u, "Nearby Blood event coalesces into existing Blood cloud");

    std::vector<qray::VolumetricSmokePuff> puffs;
    float prevAcidR = 0.0f;
    bool acidExpanded = false;
    for (int step = 0; step < 60; step++)
    {
        mgr.Step(0.10f, waterPool, up, puffs);
        for (const auto &p : puffs)
        {
            VerifyLiquidCloudPuffBoundsAndTint(p, prevAcidR, acidExpanded);
        }
    }
    CHECK(acidExpanded, "Underwater cloud radius must expand over time");
    CHECK(puffs.empty() && mgr.GetActiveCount() == 0u,
          "Underwater clouds must expire cleanly after ~6 seconds");

    // Shallow puddle (< 42cm deep total required for margin+radius) must reject cloud spawn so mist never pokes into air.
    const std::vector<QrMediumVolume> shallow = { MakeWaterBox(0.0f, 0.05f, 0.0f, 2.0f, 0.05f, 2.0f) };
    qray::LiquidCloudEvent puddleDrop;
    puddleDrop.kind = qray::LiquidCloudKind::Blood;
    puddleDrop.position[1] = 0.05f;
    mgr.AddEvent(puddleDrop, shallow, up);
    CHECK(!mgr.HasActiveClouds() && mgr.GetActiveCount() == 0u,
          "Shallow puddle < 0.16m must reject underwater cloud spawn");

    const std::vector<QrMediumVolume> shallow25cm = { MakeWaterBox(0.0f, 0.125f, 0.0f, 2.0f, 0.125f, 2.0f) };
    puddleDrop.position[1] = 0.125f;
    mgr.AddEvent(puddleDrop, shallow25cm, up);
    CHECK(!mgr.HasActiveClouds() && mgr.GetActiveCount() == 0u,
          "Shallow puddle 0.25m deep must reject underwater cloud spawn");

    // Adjacent water boxes must allow growth across internal shared boundary while keeping outer margins.
    const std::vector<QrMediumVolume> splitPool = {
        MakeWaterBox(-1.0f, 1.5f, 0.0f, 1.0f, 1.5f, 2.0f),
        MakeWaterBox( 1.0f, 1.5f, 0.0f, 1.0f, 1.5f, 2.0f),
    };
    qray::LiquidCloudEvent seamDrop;
    seamDrop.kind = qray::LiquidCloudKind::Acid;
    seamDrop.position[0] = -0.02f;
    seamDrop.position[1] = 1.5f;
    seamDrop.position[2] = 0.0f;
    mgr.AddEvent(seamDrop, splitPool, up);
    CHECK(mgr.HasActiveClouds(), "HasActiveClouds must report true when clouds are active");
    for (int step = 0; step < 10; step++)
    {
        mgr.Step(0.10f, splitPool, up, puffs);
    }
    CHECK(puffs.size() == 1u && puffs[0].centerRadius[3] > 0.20f,
          "Adjacent water volumes must allow expansion across shared interior seam");
    mgr.Clear();

    VerifyBspSubdividedAndLShapedLiquidPools(mgr, up);
}

uint32_t NextSmokeTestRng(uint32_t &state)
{
    state ^= state << 13u;
    state ^= state >> 17u;
    state ^= state << 5u;
    return state;
}

float SmokeTestRand01(uint32_t &state)
{
    return float(NextSmokeTestRng(state) & 0x00FFFFFFu) / float(0x01000000u);
}

struct RefSmokeCand
{
    uint32_t inputIdx;
    uint32_t prio;
    qray::VolumetricSmokePuff puff;
};

struct RefSmokeAcc
{
    uint32_t inputIdx;
    qray::VolumetricSmokePuff puff;
    float absorbedWeight;
};

struct RefSmokeNeighbor
{
    int idx;
    float minU;
};

uint32_t HashRefSmokeSeed(float seed)
{
    const float n = seed == 0.0f ? 0.0f : seed;
    uint32_t h = std::bit_cast<uint32_t>(n);
    h ^= h >> 16;
    h *= 0x85ebca6bu;
    h ^= h >> 13;
    h *= 0xc2b2ae35u;
    h ^= h >> 16;
    return h;
}

float SmoothRefSmokeStep(float e0, float e1, float x)
{
    const float t = std::clamp((x - e0) / std::max(e1 - e0, 1e-6f), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

bool IsRefSmokePuffValid(const qray::VolumetricSmokePuff &p)
{
    for (int i = 0; i < 4; i++)
    {
        if (!std::isfinite(p.centerRadius[i]) || !std::isfinite(p.ageSeedAlphaDens[i]))
        {
            return false;
        }
    }
    const float age = p.ageSeedAlphaDens[0];
    const float r = p.centerRadius[3];
    if (age >= 0.98f || age < 0.0f || r <= 1e-5f)
    {
        return false;
    }
    const float oma = 1.0f - age;
    return (p.ageSeedAlphaDens[2] * p.ageSeedAlphaDens[3] * oma * oma) > 1e-6f;
}

std::vector<RefSmokeCand> CollectSortedRefSmokeCands(const qray::VolumetricSmokePuff *pInPuffs, uint32_t inCount)
{
    const uint32_t capped = std::min(inCount, qray::MAX_VOLUMETRIC_SMOKE_PUFFS);
    std::vector<RefSmokeCand> cands;
    cands.reserve(capped);
    for (uint32_t i = 0u; i < capped; i++)
    {
        const auto &p = pInPuffs[i];
        if (IsRefSmokePuffValid(p))
        {
            cands.push_back({ i, HashRefSmokeSeed(p.ageSeedAlphaDens[1]), p });
        }
    }
    std::sort(cands.begin(), cands.end(), [](const RefSmokeCand &a, const RefSmokeCand &b)
    {
        if (a.puff.ageSeedAlphaDens[0] != b.puff.ageSeedAlphaDens[0])
        {
            return a.puff.ageSeedAlphaDens[0] < b.puff.ageSeedAlphaDens[0];
        }
        return a.prio != b.prio ? (a.prio > b.prio) : (a.inputIdx < b.inputIdx);
    });
    return cands;
}

RefSmokeNeighbor FindClosestRefSmokeNeighbor(const RefSmokeCand &cand, const std::vector<RefSmokeAcc> &acc)
{
    RefSmokeNeighbor best{ -1, 1e9f };
    for (size_t j = 0; j < acc.size(); j++)
    {
        const auto &a = acc[j].puff;
        if (cand.puff.packedColor != a.packedColor ||
            std::fabs(cand.puff.ageSeedAlphaDens[0] - a.ageSeedAlphaDens[0]) >= 0.18f)
        {
            continue;
        }
        const float dx = cand.puff.centerRadius[0] - a.centerRadius[0];
        const float dy = cand.puff.centerRadius[1] - a.centerRadius[1];
        const float dz = cand.puff.centerRadius[2] - a.centerRadius[2];
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        const float inhib = 0.30f * std::min(cand.puff.centerRadius[3], a.centerRadius[3]);
        const float u = dist / std::max(inhib, 1e-4f);
        if (u < best.minU)
        {
            best.minU = u;
            best.idx = static_cast<int>(j);
        }
    }
    return best;
}

std::vector<RefSmokeAcc> SuppressAndAccumulateRefSmoke(const std::vector<RefSmokeCand> &cands,
                                                       uint32_t maxActivePuffs)
{
    std::vector<RefSmokeAcc> acc;
    acc.reserve(std::min<size_t>(cands.size(), maxActivePuffs));
    for (const RefSmokeCand &cand : cands)
    {
        const RefSmokeNeighbor best = FindClosestRefSmokeNeighbor(cand, acc);
        const float keep = SmoothRefSmokeStep(0.82f, 1.0f, best.minU);
        if (best.idx >= 0 && keep < 1.0f)
        {
            const auto &t = acc[best.idx].puff;
            const float ratio = std::min(
                (cand.puff.ageSeedAlphaDens[2] * cand.puff.ageSeedAlphaDens[3]) /
                    std::max(t.ageSeedAlphaDens[2] * t.ageSeedAlphaDens[3], 1e-5f),
                2.0f);
            acc[best.idx].absorbedWeight += (1.0f - keep) * ratio;
        }
        if (keep <= 1e-3f)
        {
            continue;
        }
        if (acc.size() >= maxActivePuffs)
        {
            break;
        }
        auto kept = cand.puff;
        const float fade = (maxActivePuffs > 32u && acc.size() + 32u > maxActivePuffs)
                               ? float(maxActivePuffs - acc.size()) / 32.0f
                               : 1.0f;
        kept.ageSeedAlphaDens[2] *= keep * fade;
        acc.push_back({ cand.inputIdx, kept, 0.0f });
    }
    for (RefSmokeAcc &e : acc)
    {
        e.puff.ageSeedAlphaDens[3] *= std::min(2.0f, std::sqrt(1.0f + 0.28f * e.absorbedWeight));
    }
    return acc;
}

void ReferenceCompactVolumetricSmokePuffs(
    const qray::VolumetricSmokePuff *pInPuffs,
    uint32_t inCount,
    std::vector<qray::VolumetricSmokePuff> &outPuffs,
    uint32_t maxActivePuffs = qray::MAX_ACTIVE_VOLUMETRIC_SMOKE_PUFFS)
{
    outPuffs.clear();
    if (pInPuffs == nullptr || inCount == 0u || maxActivePuffs == 0u)
    {
        return;
    }

    const std::vector<RefSmokeCand> cands = CollectSortedRefSmokeCands(pInPuffs, inCount);
    std::vector<RefSmokeAcc> acc = SuppressAndAccumulateRefSmoke(cands, maxActivePuffs);
    std::sort(acc.begin(), acc.end(), [](const RefSmokeAcc &a, const RefSmokeAcc &b)
    {
        return a.inputIdx < b.inputIdx;
    });
    outPuffs.reserve(acc.size());
    for (const RefSmokeAcc &e : acc)
    {
        outPuffs.push_back(e.puff);
    }
}

void VerifyCompactionParity(const char *label, const std::vector<qray::VolumetricSmokePuff> &input)
{
    std::vector<qray::VolumetricSmokePuff> expected;
    std::vector<qray::VolumetricSmokePuff> actual;
    ReferenceCompactVolumetricSmokePuffs(input.data(), static_cast<uint32_t>(input.size()), expected);
    qray::CompactVolumetricSmokePuffs(input.data(), static_cast<uint32_t>(input.size()), actual);

    CHECK(actual.size() == expected.size(), "%s: compacted size mismatch (%zu vs %zu)",
          label, actual.size(), expected.size());
    const size_t n = std::min(actual.size(), expected.size());
    bool allMatch = (actual.size() == expected.size());
    for (size_t i = 0; i < n; i++)
    {
        const auto &a = actual[i];
        const auto &e = expected[i];
        const bool same =
            a.centerRadius[0] == e.centerRadius[0] &&
            a.centerRadius[1] == e.centerRadius[1] &&
            a.centerRadius[2] == e.centerRadius[2] &&
            a.centerRadius[3] == e.centerRadius[3] &&
            a.ageSeedAlphaDens[0] == e.ageSeedAlphaDens[0] &&
            a.ageSeedAlphaDens[1] == e.ageSeedAlphaDens[1] &&
            NearlyEqual(a.ageSeedAlphaDens[2], e.ageSeedAlphaDens[2], 1e-6f) &&
            NearlyEqual(a.ageSeedAlphaDens[3], e.ageSeedAlphaDens[3], 1e-6f) &&
            a.packedColor == e.packedColor;
        if (!same)
        {
            allMatch = false;
            break;
        }
    }
    CHECK(allMatch, "%s: spatial-hash compaction must match brute-force reference exactly", label);
}

void TestCompactSpatialHashParity()
{
    const uint32_t palette[3] = { 0xFF808080u, 0xFF406080u, 0xFFFFFFFFu };
    uint32_t rng = 0x13579BDFu;

    // Case 1: Random 2,048-puff scene across a 12m volume with varied radii & colors.
    std::vector<qray::VolumetricSmokePuff> randomPuffs(qray::MAX_VOLUMETRIC_SMOKE_PUFFS);
    for (uint32_t i = 0u; i < qray::MAX_VOLUMETRIC_SMOKE_PUFFS; i++)
    {
        auto &p = randomPuffs[i];
        p.centerRadius[0] = (SmokeTestRand01(rng) - 0.5f) * 12.0f;
        p.centerRadius[1] = (SmokeTestRand01(rng) - 0.5f) * 12.0f;
        p.centerRadius[2] = (SmokeTestRand01(rng) - 0.5f) * 12.0f;
        p.centerRadius[3] = 0.25f + SmokeTestRand01(rng) * 1.40f;
        p.ageSeedAlphaDens[0] = SmokeTestRand01(rng) * 0.90f;
        p.ageSeedAlphaDens[1] = SmokeTestRand01(rng) * 1000.0f;
        p.ageSeedAlphaDens[2] = 0.2f + SmokeTestRand01(rng) * 0.8f;
        p.ageSeedAlphaDens[3] = 0.4f + SmokeTestRand01(rng) * 2.0f;
        p.packedColor = palette[NextSmokeTestRng(rng) % 3u];
    }
    VerifyCompactionParity("random-2048", randomPuffs);

    // Case 2: Dense 2,048-puff cluster forcing heavy inhibition & absorbedWeight accumulation.
    std::vector<qray::VolumetricSmokePuff> densePuffs(qray::MAX_VOLUMETRIC_SMOKE_PUFFS);
    for (uint32_t i = 0u; i < qray::MAX_VOLUMETRIC_SMOKE_PUFFS; i++)
    {
        auto &p = densePuffs[i];
        p.centerRadius[0] = (SmokeTestRand01(rng) - 0.5f) * 1.2f;
        p.centerRadius[1] = (SmokeTestRand01(rng) - 0.5f) * 1.2f;
        p.centerRadius[2] = (SmokeTestRand01(rng) - 0.5f) * 1.2f;
        p.centerRadius[3] = 0.35f + SmokeTestRand01(rng) * 0.55f;
        p.ageSeedAlphaDens[0] = 0.20f + SmokeTestRand01(rng) * 0.25f;
        p.ageSeedAlphaDens[1] = float(i) * 0.73f;
        p.ageSeedAlphaDens[2] = 0.5f + SmokeTestRand01(rng) * 0.5f;
        p.ageSeedAlphaDens[3] = 0.8f + SmokeTestRand01(rng) * 1.5f;
        p.packedColor = palette[i % 2u];
    }
    VerifyCompactionParity("dense-2048", densePuffs);

    // Case 3: Small puffs mixed with large-radius outliers (overflow + huge-query-small paths).
    std::vector<qray::VolumetricSmokePuff> outlierPuffs = densePuffs;
    for (uint32_t i = 0u; i < 64u; i++)
    {
        auto &p = outlierPuffs[i * 31u];
        p.centerRadius[3] = 12.0f + SmokeTestRand01(rng) * 35.0f;
        p.centerRadius[0] = (SmokeTestRand01(rng) - 0.5f) * 2.0f;
        p.centerRadius[1] = (SmokeTestRand01(rng) - 0.5f) * 2.0f;
        p.centerRadius[2] = (SmokeTestRand01(rng) - 0.5f) * 2.0f;
        p.ageSeedAlphaDens[0] = 0.15f + SmokeTestRand01(rng) * 0.35f;
    }
    // Extreme coordinate outlier routing safely to overflow list.
    outlierPuffs[1u].centerRadius[0] = 1.0e8f;
    outlierPuffs[2u].centerRadius[0] = 1.0e8f + 0.05f;
    VerifyCompactionParity("large-radius-outliers", outlierPuffs);

    // Case 4: Exact tie-breaking on identical positions, ages, radii, and colors.
    std::vector<qray::VolumetricSmokePuff> tiedPuffs(128u);
    for (uint32_t i = 0u; i < 128u; i++)
    {
        auto &p = tiedPuffs[i];
        p.centerRadius[0] = (i & 1u) ? 0.08f : 0.0f;
        p.centerRadius[1] = 0.0f;
        p.centerRadius[2] = 0.0f;
        p.centerRadius[3] = 0.50f;
        p.ageSeedAlphaDens[0] = 0.25f;
        p.ageSeedAlphaDens[1] = float(i % 4u);
        p.ageSeedAlphaDens[2] = 0.8f;
        p.ageSeedAlphaDens[3] = 1.0f;
        p.packedColor = 0xFF808080u;
    }
    VerifyCompactionParity("exact-ties", tiedPuffs);
}

}

int main()
{
    TestStructLayouts();
    TestIndexedQuadExtraction();
    TestNonIndexedAndTransformScaling();
    TestFilteringNegativeZeroAndCap();
    TestCompactVolumetricSmokePuffs();
    TestCompactSpatialHashParity();
    TestVolumetricSmokeCameraFar();
    TestExplicitZeroSmokeParams();
    TestUnderwaterLiquidCloudsContainmentAndLifecycle();

    std::printf("VolumetricSmokeTests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
