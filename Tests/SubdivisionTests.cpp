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

#include "SubdivisionCache.h"
#include "SubdivisionDefs.h"
#include "SubdivisionMesh.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "Generated/ShaderCommonC.h"

namespace
{

constexpr float kPi = 3.14159265358979323846f;

bool Check(bool cond, const char *msg)
{
    if (!cond)
    {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        return false;
    }
    return true;
}

float Dist3(const float a[3], const float b[3])
{
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    const float dz = a[2] - b[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

float Len3(const float a[3])
{
    return std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
}

QrVertex MakeVert(float x, float y, float z, float nx, float ny, float nz, float u, float v)
{
    QrVertex out = {};
    out.position[0] = x;
    out.position[1] = y;
    out.position[2] = z;
    out.normal[0] = nx;
    out.normal[1] = ny;
    out.normal[2] = nz;
    out.texCoord[0] = u;
    out.texCoord[1] = v;
    out.packedColor = 0xFFFFFFFFu;
    out.cluster = 7u;
    return out;
}

struct TestMesh
{
    std::vector<QrVertex> verts;
    std::vector<uint32_t> indices;
};

// Closed octahedron with a split meridian UV seam (u = 0 on one side, u = 1 on the other).
TestMesh MakeUvSeamOctahedron()
{
    TestMesh m;
    auto pushDir = [&](float x, float y, float z, float u, float v) -> uint32_t {
        const float len = std::sqrt(x * x + y * y + z * z);
        const float nx = x / len;
        const float ny = y / len;
        const float nz = z / len;
        m.verts.push_back(MakeVert(nx, ny, nz, nx, ny, nz, u, v));
        return uint32_t(m.verts.size() - 1u);
    };

    const uint32_t vNorth = pushDir(0.0f, 0.0f, 1.0f, 0.5f, 0.0f);
    const uint32_t vSouth = pushDir(0.0f, 0.0f, -1.0f, 0.5f, 1.0f);
    // Ring: +X (seam u=0 and u=1), +Y, -X, -Y
    const uint32_t vXp0 = pushDir(1.0f, 0.0f, 0.0f, 0.0f, 0.5f);
    const uint32_t vYp = pushDir(0.0f, 1.0f, 0.0f, 0.25f, 0.5f);
    const uint32_t vXn = pushDir(-1.0f, 0.0f, 0.0f, 0.5f, 0.5f);
    const uint32_t vYn = pushDir(0.0f, -1.0f, 0.0f, 0.75f, 0.5f);
    const uint32_t vXp1 = pushDir(1.0f, 0.0f, 0.0f, 1.0f, 0.5f);

    const uint32_t ring[5] = { vXp0, vYp, vXn, vYn, vXp1 };
    for (int i = 0; i < 4; ++i)
    {
        m.indices.push_back(ring[i]);
        m.indices.push_back(ring[i + 1]);
        m.indices.push_back(vNorth);
        m.indices.push_back(ring[i + 1]);
        m.indices.push_back(ring[i]);
        m.indices.push_back(vSouth);
    }
    return m;
}

struct QuantKey
{
    int64_t x, y, z;
    bool operator==(const QuantKey &o) const noexcept = default;
};

struct QuantKeyHash
{
    size_t operator()(const QuantKey &k) const noexcept
    {
        uint64_t h = uint64_t(k.x) * 0x9e3779b97f4a7c15ull;
        h ^= uint64_t(k.y) * 0xbf58476d1ce4e5b9ull;
        h ^= uint64_t(k.z) * 0x94d049bb133111ebull;
        return size_t(h ^ (h >> 30u));
    }
};

bool VerifyClosedWatertight(const std::vector<QrVertex> &verts, const std::vector<uint32_t> &indices)
{
    std::unordered_map<QuantKey, uint32_t, QuantKeyHash> posId;
    std::vector<uint32_t> pid(verts.size(), 0u);
    for (size_t i = 0u; i < verts.size(); ++i)
    {
        const QuantKey k{
            int64_t(std::llround(double(verts[i].position[0]) * 100000.0)),
            int64_t(std::llround(double(verts[i].position[1]) * 100000.0)),
            int64_t(std::llround(double(verts[i].position[2]) * 100000.0)),
        };
        auto [it, ins] = posId.emplace(k, uint32_t(posId.size()));
        (void)ins;
        pid[i] = it->second;
    }

    std::unordered_map<uint64_t, int32_t> dirEdges;
    for (size_t t = 0u; t + 2u < indices.size(); t += 3u)
    {
        const uint32_t tri[3] = { pid[indices[t]], pid[indices[t + 1u]], pid[indices[t + 2u]] };
        for (int e = 0; e < 3; ++e)
        {
            const uint32_t a = tri[e];
            const uint32_t b = tri[(e + 1) % 3];
            dirEdges[(uint64_t(a) << 32u) | uint64_t(b)]++;
        }
    }
    for (const auto &[key, count] : dirEdges)
    {
        const uint32_t a = uint32_t(key >> 32u);
        const uint32_t b = uint32_t(key & 0xFFFFFFFFu);
        const auto rev = dirEdges.find((uint64_t(b) << 32u) | uint64_t(a));
        if (count != 1 || rev == dirEdges.end() || rev->second != 1)
        {
            std::fprintf(stderr, "FAIL: non-watertight edge (%u -> %u) count=%d\n", a, b, count);
            return false;
        }
    }
    return true;
}

bool TestUvSeamWatertightAndShEval()
{
    const TestMesh oct = MakeUvSeamOctahedron();
    const QrSubdivisionScheme schemes[2] = {
        QR_SUBDIVISION_SCHEME_LOOP,
        QR_SUBDIVISION_SCHEME_CATMULL_CLARK,
    };

    for (QrSubdivisionScheme scheme : schemes)
    {
        for (uint32_t level = 1u; level <= 2u; ++level)
        {
            qray::SubdBuildConfig cfg;
            cfg.scheme = scheme;
            cfg.level = level;
            cfg.creaseAngleDeg = 45.0f;
            cfg.hasAuthoredNormals = true;

            const qray::SubdStencilTable table = qray::BuildSubdivisionStencilTable(
                oct.verts.data(), uint32_t(oct.verts.size()),
                oct.indices.data(), uint32_t(oct.indices.size()), cfg);
            if (!Check(!table.isPassThrough, "Octahedron should not be pass-through"))
            {
                return false;
            }
            if (!Check(table.subdIndexCount > oct.indices.size(), "Subdivided index count should grow"))
            {
                return false;
            }

            qray::SubdEvalOptions evalOpts;
            evalOpts.phongStrength = 0.35f;
            evalOpts.bakedNormalBasis = true;

            std::vector<QrVertex> outQr;
            std::vector<uint32_t> packedBase;
            qray::EvaluateSubdivisionCpu(
                oct.verts.data(), uint32_t(oct.verts.size()), table, evalOpts, outQr, &packedBase);

            if (!Check(VerifyClosedWatertight(outQr, table.indices),
                       "UV-seam octahedron must remain strictly watertight"))
            {
                return false;
            }

            bool foundLowU = false;
            bool foundHighU = false;
            float meanRadius = 0.0f;
            for (size_t i = 0u; i < outQr.size(); ++i)
            {
                meanRadius += Len3(outQr[i].position);
                if (outQr[i].texCoord[0] < 0.1f)
                {
                    foundLowU = true;
                }
                if (outQr[i].texCoord[0] > 0.9f)
                {
                    foundHighU = true;
                }
            }
            meanRadius /= float(outQr.size());
            if (!Check(foundLowU && foundHighU, "UV seam interpolation must keep u=0 and u=1 distinct"))
            {
                return false;
            }
            if (!Check(meanRadius > 0.55f && meanRadius < 1.15f, "Smooth radius out of expected range"))
            {
                std::fprintf(stderr, "  scheme=%u level=%u meanRadius=%.4f\n",
                             unsigned(scheme), level, meanRadius);
                return false;
            }

            // ShVertex CPU eval must match QrVertex eval and pack valid octahedral base normals.
            std::vector<qray::ShVertex> coarseSh(oct.verts.size());
            for (size_t i = 0u; i < oct.verts.size(); ++i)
            {
                const QrVertex &src = oct.verts[i];
                qray::ShVertex dst = {};
                dst.posX = src.position[0];
                dst.posY = src.position[1];
                dst.posZ = src.position[2];
                dst.packedNormal = qray::PackSubdOctNormalU32(src.normal);
                dst.texCoordU = src.texCoord[0];
                dst.texCoordV = src.texCoord[1];
                dst.texCoordLayer1U = src.texCoordLayer1[0];
                dst.texCoordLayer1V = src.texCoordLayer1[1];
                dst.texCoordLayer2U = src.texCoordLayer2[0];
                dst.texCoordLayer2V = src.texCoordLayer2[1];
                dst.packedColor = src.packedColor;
                dst.cluster = src.cluster;
                dst.lightStyles = src.lightStyles;
                coarseSh[i] = dst;
            }
            std::vector<qray::ShVertex> outSh;
            qray::EvaluateSubdivisionShVertexCpu(
                coarseSh.data(), uint32_t(coarseSh.size()), table, evalOpts, outSh);
            if (!Check(outSh.size() == outQr.size(), "ShVertex output size mismatch"))
            {
                return false;
            }
            for (size_t i = 0u; i < outSh.size(); ++i)
            {
                const float shPos[3] = { outSh[i].posX, outSh[i].posY, outSh[i].posZ };
                if (!Check(Dist3(shPos, outQr[i].position) < 5e-4f,
                           "ShVertex position must match QrVertex position"))
                {
                    return false;
                }
                float unpacked[3] = {};
                qray::UnpackSubdOctNormalU16(static_cast<uint16_t>(outSh[i].cluster >> 16u), unpacked);
                if (!Check(std::fabs(Len3(unpacked) - 1.0f) < 1e-2f,
                           "Unpacked octahedral base normal must be unit length"))
                {
                    return false;
                }
                if (!Check((outSh[i].cluster & 0xFFFFu) == 7u, "Dominant cluster must propagate"))
                {
                    return false;
                }
            }

            std::printf("UV-seam octahedron scheme=%u level=%u: verts %zu->%zu tris %zu->%zu meanR=%.3f\n",
                        unsigned(scheme), level, oct.verts.size(), outQr.size(),
                        oct.indices.size() / 3u, table.indices.size() / 3u, meanRadius);
        }
    }
    return true;
}

TestMesh MakeCylinderBand(float z0, float z1, int segs, bool withInternalCrease)
{
    TestMesh m;
    for (int i = 0; i <= segs; ++i)
    {
        const float a = (float(i) / float(segs)) * 2.0f * kPi;
        const float cx = std::cos(a);
        const float sy = std::sin(a);
        float nx0 = cx;
        float ny0 = sy;
        float nx1 = cx;
        float ny1 = sy;
        if (withInternalCrease && (i == 0 || i == segs))
        {
            nx0 = (i == 0) ? 1.0f : 0.0f;
            ny0 = (i == 0) ? 0.0f : 1.0f;
        }
        m.verts.push_back(MakeVert(cx, sy, z0, nx0, ny0, 0.0f, float(i) / float(segs), 0.0f));
        m.verts.push_back(MakeVert(cx, sy, z1, nx1, ny1, 0.0f, float(i) / float(segs), 1.0f));
    }
    for (int i = 0; i < segs; ++i)
    {
        const uint32_t a = uint32_t(i * 2);
        const uint32_t b = a + 1u;
        const uint32_t c = a + 2u;
        const uint32_t d = a + 3u;
        m.indices.insert(m.indices.end(), { a, c, d, a, d, b });
    }
    return m;
}

bool TestMultiMaterialOpenBoundary()
{
    const TestMesh bandA = MakeCylinderBand(0.0f, 1.0f, 8, false);
    TestMesh bandB = MakeCylinderBand(-1.0f, 0.0f, 8, false);
    // Add an internal hard split edge on bandB that intersects the shared ring at z = 0.
    const uint32_t extraBase = uint32_t(bandB.verts.size());
    bandB.verts.push_back(MakeVert(1.0f, 0.0f, 0.0f, 0.0f, -1.0f, 0.0f, 0.0f, 1.0f));
    bandB.verts.push_back(MakeVert(1.0f, 0.0f, -1.0f, 0.0f, -1.0f, 0.0f, 0.0f, 0.0f));
    bandB.indices[0] = extraBase + 1u;
    bandB.indices[1] = 2u;
    bandB.indices[2] = 3u;
    bandB.indices[3] = extraBase + 1u;
    bandB.indices[4] = 3u;
    bandB.indices[5] = extraBase;

    const QrSubdivisionScheme schemes[2] = {
        QR_SUBDIVISION_SCHEME_LOOP,
        QR_SUBDIVISION_SCHEME_CATMULL_CLARK,
    };

    for (QrSubdivisionScheme scheme : schemes)
    {
        qray::SubdBuildConfig cfg;
        cfg.scheme = scheme;
        cfg.level = 2u;
        cfg.creaseAngleDeg = 45.0f;
        cfg.hasAuthoredNormals = true;

        const qray::SubdStencilTable tA = qray::BuildSubdivisionStencilTable(
            bandA.verts.data(), uint32_t(bandA.verts.size()),
            bandA.indices.data(), uint32_t(bandA.indices.size()), cfg);
        const qray::SubdStencilTable tB = qray::BuildSubdivisionStencilTable(
            bandB.verts.data(), uint32_t(bandB.verts.size()),
            bandB.indices.data(), uint32_t(bandB.indices.size()), cfg);

        std::vector<QrVertex> outA;
        std::vector<QrVertex> outB;
        qray::SubdEvalOptions evalOpts{ 0.5f, false };
        qray::EvaluateSubdivisionCpu(bandA.verts.data(), uint32_t(bandA.verts.size()), tA, evalOpts, outA);
        qray::EvaluateSubdivisionCpu(bandB.verts.data(), uint32_t(bandB.verts.size()), tB, evalOpts, outB);

        size_t seamVertsA = 0u;
        for (const QrVertex &va : outA)
        {
            if (std::fabs(va.position[2]) > 1e-4f)
            {
                continue;
            }
            seamVertsA++;
            float best = 1e9f;
            for (const QrVertex &vb : outB)
            {
                if (std::fabs(vb.position[2]) > 1e-4f)
                {
                    continue;
                }
                best = std::min(best, Dist3(va.position, vb.position));
            }
            if (!Check(best < 1e-5f, "Open boundary seam between two submeshes must be crack-free"))
            {
                return false;
            }
        }
        if (!Check(seamVertsA >= 16u, "Expected subdivided ring boundary vertices"))
        {
            return false;
        }
    }
    return true;
}

TestMesh MakeSplitNormalBox()
{
    TestMesh m;
    auto addFace = [&](std::array<std::array<float, 3>, 4> p, std::array<float, 3> n) {
        const uint32_t base = uint32_t(m.verts.size());
        m.verts.push_back(MakeVert(p[0][0], p[0][1], p[0][2], n[0], n[1], n[2], 0.0f, 0.0f));
        m.verts.push_back(MakeVert(p[1][0], p[1][1], p[1][2], n[0], n[1], n[2], 1.0f, 0.0f));
        m.verts.push_back(MakeVert(p[2][0], p[2][1], p[2][2], n[0], n[1], n[2], 1.0f, 1.0f));
        m.verts.push_back(MakeVert(p[3][0], p[3][1], p[3][2], n[0], n[1], n[2], 0.0f, 1.0f));
        m.indices.insert(m.indices.end(), { base, base + 1u, base + 2u, base, base + 2u, base + 3u });
    };
    addFace({ { { -1, -1, 1 }, { 1, -1, 1 }, { 1, 1, 1 }, { -1, 1, 1 } } }, { 0, 0, 1 });
    addFace({ { { -1, 1, -1 }, { 1, 1, -1 }, { 1, -1, -1 }, { -1, -1, -1 } } }, { 0, 0, -1 });
    addFace({ { { 1, -1, -1 }, { 1, 1, -1 }, { 1, 1, 1 }, { 1, -1, 1 } } }, { 1, 0, 0 });
    addFace({ { { -1, 1, -1 }, { -1, -1, -1 }, { -1, -1, 1 }, { -1, 1, 1 } } }, { -1, 0, 0 });
    addFace({ { { 1, 1, -1 }, { -1, 1, -1 }, { -1, 1, 1 }, { 1, 1, 1 } } }, { 0, 1, 0 });
    addFace({ { { -1, -1, -1 }, { 1, -1, -1 }, { 1, -1, 1 }, { -1, -1, 1 } } }, { 0, -1, 0 });
    return m;
}

TestMesh MakeCappedCylinder(int segs)
{
    TestMesh m;
    // Barrel with smooth radial normals.
    for (int i = 0; i <= segs; ++i)
    {
        const float a = (float(i) / float(segs)) * 2.0f * kPi;
        const float cx = std::cos(a);
        const float sy = std::sin(a);
        m.verts.push_back(MakeVert(cx, sy, 0.0f, cx, sy, 0.0f, float(i) / float(segs), 0.0f));
        m.verts.push_back(MakeVert(cx, sy, 2.0f, cx, sy, 0.0f, float(i) / float(segs), 1.0f));
    }
    for (int i = 0; i < segs; ++i)
    {
        const uint32_t a = uint32_t(i * 2);
        m.indices.insert(m.indices.end(), { a, a + 2u, a + 3u, a, a + 3u, a + 1u });
    }
    // Flat top cap (z = 2) with split vertical normals (90 deg crease to barrel).
    const uint32_t topCenter = uint32_t(m.verts.size());
    m.verts.push_back(MakeVert(0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 1.0f, 0.5f, 0.5f));
    const uint32_t topRingBase = uint32_t(m.verts.size());
    for (int i = 0; i <= segs; ++i)
    {
        const float a = (float(i) / float(segs)) * 2.0f * kPi;
        m.verts.push_back(MakeVert(std::cos(a), std::sin(a), 2.0f, 0.0f, 0.0f, 1.0f,
                                   0.5f + 0.5f * std::cos(a), 0.5f + 0.5f * std::sin(a)));
    }
    for (int i = 0; i < segs; ++i)
    {
        m.indices.insert(m.indices.end(),
                         { topCenter, topRingBase + uint32_t(i), topRingBase + uint32_t(i + 1) });
    }
    return m;
}

bool TestHardEdgesAndFlatPassThrough()
{
    const TestMesh box = MakeSplitNormalBox();
    qray::SubdBuildConfig boxCfg{ QR_SUBDIVISION_SCHEME_LOOP, 2u, 45.0f, true };
    const qray::SubdStencilTable boxTable = qray::BuildSubdivisionStencilTable(
        box.verts.data(), uint32_t(box.verts.size()),
        box.indices.data(), uint32_t(box.indices.size()), boxCfg);
    if (!Check(boxTable.isPassThrough, "Flat split-normal box must be pass-through"))
    {
        return false;
    }

    TestMesh zeroBox = box;
    for (QrVertex &v : zeroBox.verts)
    {
        v.normal[0] = v.normal[1] = v.normal[2] = 0.0f;
    }
    std::vector<QrVertex> zeroBoxCoarse;
    qray::GenerateCoarseSectorNormals(
        zeroBox.verts.data(), uint32_t(zeroBox.verts.size()),
        zeroBox.indices.data(), uint32_t(zeroBox.indices.size()), false, zeroBoxCoarse);
    qray::SubdBuildConfig zeroBoxCfg{ QR_SUBDIVISION_SCHEME_LOOP, 2u, 45.0f, false };
    const qray::SubdStencilTable zeroBoxTable = qray::BuildSubdivisionStencilTable(
        zeroBoxCoarse.data(), uint32_t(zeroBoxCoarse.size()),
        zeroBox.indices.data(), uint32_t(zeroBox.indices.size()), zeroBoxCfg);
    if (!Check(zeroBoxTable.isPassThrough, "Flat zero-normal box with dihedral creases must be pass-through"))
    {
        return false;
    }

    const TestMesh cyl = MakeCappedCylinder(10);
    qray::SubdBuildConfig cylCfg{ QR_SUBDIVISION_SCHEME_LOOP, 2u, 45.0f, true };
    const qray::SubdStencilTable cylTable = qray::BuildSubdivisionStencilTable(
        cyl.verts.data(), uint32_t(cyl.verts.size()),
        cyl.indices.data(), uint32_t(cyl.indices.size()), cylCfg);
    if (!Check(!cylTable.isPassThrough, "Capped cylinder should subdivide"))
    {
        return false;
    }
    std::vector<QrVertex> cylOut;
    qray::EvaluateSubdivisionCpu(cyl.verts.data(), uint32_t(cyl.verts.size()), cylTable,
                                 { 0.25f, false }, cylOut);
    for (const QrVertex &v : cylOut)
    {
        if (!Check(v.position[2] <= 2.001f, "90-degree cylinder cap rim must not balloon above z=2"))
        {
            std::fprintf(stderr, "  culprit pos=(%.4f, %.4f, %.4f) n=(%.4f, %.4f, %.4f)\n",
                         v.position[0], v.position[1], v.position[2],
                         v.normal[0], v.normal[1], v.normal[2]);
            return false;
        }
    }
    return true;
}

bool TestPoseInvariantJointTwoSidedAndCache()
{
    // Bent 2-segment quad strip with shared smooth vertices bent at 100 degrees (> 45 deg).
    TestMesh joint;
    const float cos100 = std::cos(100.0f * kPi / 180.0f);
    const float sin100 = std::sin(100.0f * kPi / 180.0f);
    joint.verts.push_back(MakeVert(0.0f, -1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f));
    joint.verts.push_back(MakeVert(0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f));
    joint.verts.push_back(MakeVert(1.0f, -1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.5f, 0.0f));
    joint.verts.push_back(MakeVert(1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.5f, 1.0f));
    joint.verts.push_back(MakeVert(1.0f + cos100, -1.0f, sin100, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f));
    joint.verts.push_back(MakeVert(1.0f + cos100, 1.0f, sin100, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f));
    joint.indices = { 0, 2, 3, 0, 3, 1, 2, 4, 5, 2, 5, 3 };

    qray::SubdBuildConfig authCfg{ QR_SUBDIVISION_SCHEME_LOOP, 1u, 45.0f, true };
    const qray::SubdStencilTable authTable = qray::BuildSubdivisionStencilTable(
        joint.verts.data(), uint32_t(joint.verts.size()),
        joint.indices.data(), uint32_t(joint.indices.size()), authCfg);
    if (!Check(!authTable.isPassThrough, "Bent joint should subdivide"))
    {
        return false;
    }
    std::vector<QrVertex> jointOut;
    qray::EvaluateSubdivisionCpu(joint.verts.data(), uint32_t(joint.verts.size()), authTable,
                                 { 0.0f, false }, jointOut);
    // With a smooth shared vertex rule, the middle ridge vertex at x=1,z=0 pulls inward (z > 0.05).
    bool pulledInward = false;
    for (const QrVertex &v : jointOut)
    {
        if (std::fabs(v.position[1]) < 0.1f && v.position[2] > 0.05f && v.position[0] > 0.5f &&
            v.position[0] < 1.1f)
        {
            pulledInward = true;
            break;
        }
    }
    if (!Check(pulledInward, "Pose-invariant smooth joint edge must NOT crease at 100 degrees"))
    {
        return false;
    }

    // Double-sided (twoSided) curved patch: front and reversed back shells separate cleanly.
    TestMesh twoSided = joint;
    const size_t baseTris = joint.indices.size();
    for (size_t t = 0u; t < baseTris; t += 3u)
    {
        twoSided.indices.push_back(joint.indices[t]);
        twoSided.indices.push_back(joint.indices[t + 2u]);
        twoSided.indices.push_back(joint.indices[t + 1u]);
    }
    const qray::SubdStencilTable tsTable = qray::BuildSubdivisionStencilTable(
        twoSided.verts.data(), uint32_t(twoSided.verts.size()),
        twoSided.indices.data(), uint32_t(twoSided.indices.size()), authCfg);
    if (!Check(!tsTable.isPassThrough && tsTable.subdIndexCount == authTable.subdIndexCount * 2u,
               "twoSided shells must subdivide independently with exact 2x triangle count"))
    {
        return false;
    }

    // Cache reuse + LOD hysteresis deadband check.
    qray::SubdivisionCache cache;
    const auto t1 = cache.GetOrBuildRaw(
        joint.verts.data(), uint32_t(joint.verts.size()),
        joint.indices.data(), uint32_t(joint.indices.size()), 12345ull, authCfg, 1u);
    const auto t2 = cache.GetOrBuildRaw(
        joint.verts.data(), uint32_t(joint.verts.size()),
        joint.indices.data(), uint32_t(joint.indices.size()), 12345ull, authCfg, 2u);
    if (!Check(t1 != nullptr && t1.get() == t2.get(), "SubdivisionCache must reuse stencil table"))
    {
        return false;
    }

    qray::SubdLodRequest lod = {};
    lod.uniqueID = 42ull;
    lod.requestedLevel = 2u;
    lod.hasCameraPos = true;
    lod.worldMin[0] = -0.5f;
    lod.worldMax[0] = 0.5f;
    lod.lodLevel2Distance = 8.0f;
    lod.lodLevel1Distance = 22.0f;

    lod.cameraPos[0] = 5.0f;
    if (!Check(cache.ResolveLodLevel(lod) == 2u, "Near distance must resolve LOD 2"))
    {
        return false;
    }
    lod.cameraPos[0] = 8.8f; // within 1.10x hysteresis deadband of 8m (8.5m - 0.5m = 8.0m..8.3m)
    if (!Check(cache.ResolveLodLevel(lod) == 2u, "Hysteresis deadband must hold LOD 2"))
    {
        return false;
    }
    lod.cameraPos[0] = 12.0f;
    if (!Check(cache.ResolveLodLevel(lod) == 1u, "Mid distance must drop to LOD 1"))
    {
        return false;
    }
    lod.cameraPos[0] = 30.0f;
    if (!Check(cache.ResolveLodLevel(lod) == 0u, "Far distance must drop to LOD 0"))
    {
        return false;
    }
    return true;
}

bool CheckEvalInBounds(const TestMesh &mesh,
                       const qray::SubdStencilTable &table,
                       const std::vector<QrVertex> &out,
                       float phongStrength,
                       const char *label)
{
    for (const qray::ShSubdWeightEntry &w : table.weights)
    {
        if (!Check(w.baseVertex < table.coarseVertexCount, label))
        {
            return false;
        }
    }
    float lo[3] = { mesh.verts[0].position[0], mesh.verts[0].position[1], mesh.verts[0].position[2] };
    float hi[3] = { lo[0], lo[1], lo[2] };
    for (const QrVertex &v : mesh.verts)
    {
        for (int a = 0; a < 3; ++a)
        {
            lo[a] = std::min(lo[a], v.position[a]);
            hi[a] = std::max(hi[a], v.position[a]);
        }
    }
    const float pad = 0.35f * phongStrength * table.maxEdgeLength + 1e-3f;
    for (const QrVertex &v : out)
    {
        for (int a = 0; a < 3; ++a)
        {
            if (!Check(std::isfinite(v.position[a]) && std::isfinite(v.normal[a]) &&
                           v.position[a] >= lo[a] - pad && v.position[a] <= hi[a] + pad,
                       label))
            {
                return false;
            }
        }
    }
    return true;
}

TestMesh MakeOpenCylinderIsland(float centerX, int segs, int rings)
{
    TestMesh m;
    for (int r = 0; r <= rings; ++r)
    {
        const float z = -0.5f + float(r) / float(rings);
        for (int s = 0; s <= segs; ++s)
        {
            const float a = (float(s) / float(segs)) * 2.0f * kPi;
            const float ca = std::cos(a);
            const float sa = std::sin(a);
            m.verts.push_back(MakeVert(centerX + 0.5f * ca, 0.5f * sa, z,
                                       ca, sa, 0.0f,
                                       float(s) / float(segs), float(r) / float(rings)));
        }
    }
    const uint32_t stride = uint32_t(segs + 1);
    for (int r = 0; r < rings; ++r)
    {
        for (int s = 0; s < segs; ++s)
        {
            const uint32_t i0 = uint32_t(r) * stride + uint32_t(s);
            const uint32_t i1 = i0 + 1u;
            const uint32_t i2 = i0 + stride;
            const uint32_t i3 = i2 + 1u;
            m.indices.insert(m.indices.end(), { i0, i1, i3, i0, i3, i2 });
        }
    }
    return m;
}

void AppendMesh(TestMesh &dst, const TestMesh &src)
{
    const uint32_t base = uint32_t(dst.verts.size());
    dst.verts.insert(dst.verts.end(), src.verts.begin(), src.verts.end());
    for (uint32_t idx : src.indices)
    {
        dst.indices.push_back(base + idx);
    }
}

bool TestDegenerateNonManifoldMultiIslandAndHash()
{
    // Mesh with a degenerate triangle (two distinct verts at identical coords) and a non-manifold edge (3 tris).
    TestMesh bad;
    bad.verts.push_back(MakeVert(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f));
    bad.verts.push_back(MakeVert(1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f));
    bad.verts.push_back(MakeVert(0.0f, 1.0f, 0.2f, 0.0f, 0.2f, 0.98f, 0.0f, 1.0f));
    bad.verts.push_back(MakeVert(0.0f, -1.0f, 0.2f, 0.0f, -0.2f, 0.98f, 0.5f, 0.0f));
    bad.verts.push_back(MakeVert(0.5f, 0.2f, 1.0f, 0.0f, 0.0f, 1.0f, 0.5f, 1.0f));
    bad.verts.push_back(MakeVert(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.25f, 0.25f)); // duplicate coord
    bad.indices = { 0, 1, 2, 1, 0, 3, 0, 1, 4, 0, 5, 2 };

    const float phong = 0.35f;
    for (QrSubdivisionScheme scheme : { QR_SUBDIVISION_SCHEME_LOOP, QR_SUBDIVISION_SCHEME_CATMULL_CLARK })
    {
        for (uint32_t level : { 1u, 2u })
        {
            const qray::SubdBuildConfig cfg{ scheme, level, 45.0f, true };
            const qray::SubdStencilTable tbl = qray::BuildSubdivisionStencilTable(
                bad.verts.data(), uint32_t(bad.verts.size()),
                bad.indices.data(), uint32_t(bad.indices.size()), cfg);
            if (!Check(!tbl.isPassThrough, "Degenerate/non-manifold mesh must still subdivide"))
            {
                return false;
            }
            std::vector<QrVertex> out;
            qray::EvaluateSubdivisionCpu(bad.verts.data(), uint32_t(bad.verts.size()), tbl,
                                         { phong, false }, out);
            if (!CheckEvalInBounds(bad, tbl, out, phong,
                                   "Degenerate/non-manifold output must be finite and within padded AABB"))
            {
                return false;
            }
        }
    }

    // Two disconnected open-boundary cylinders (left [-2.5,-1.5], right [1.5,2.5]).
    TestMesh twoIslands;
    AppendMesh(twoIslands, MakeOpenCylinderIsland(-2.0f, 8, 2));
    AppendMesh(twoIslands, MakeOpenCylinderIsland(2.0f, 8, 2));
    for (QrSubdivisionScheme scheme : { QR_SUBDIVISION_SCHEME_LOOP, QR_SUBDIVISION_SCHEME_CATMULL_CLARK })
    {
        const qray::SubdBuildConfig cfg{ scheme, 2u, 45.0f, true };
        const qray::SubdStencilTable tbl = qray::BuildSubdivisionStencilTable(
            twoIslands.verts.data(), uint32_t(twoIslands.verts.size()),
            twoIslands.indices.data(), uint32_t(twoIslands.indices.size()), cfg);
        if (!Check(!tbl.isPassThrough, "Two-island cylinder mesh must subdivide"))
        {
            return false;
        }
        std::vector<QrVertex> out;
        qray::EvaluateSubdivisionCpu(twoIslands.verts.data(), uint32_t(twoIslands.verts.size()), tbl,
                                     { phong, false }, out);
        const float pad = 0.35f * phong * tbl.maxEdgeLength + 1e-3f;
        for (const QrVertex &v : out)
        {
            const bool inLeft = (v.position[0] >= -2.5f - pad && v.position[0] <= -1.5f + pad);
            const bool inRight = (v.position[0] >= 1.5f - pad && v.position[0] <= 2.5f + pad);
            if (!Check(std::isfinite(v.position[0]) && (inLeft || inRight),
                       "Disconnected island vertex must never jump across islands"))
            {
                return false;
            }
        }
    }

    // Topology hash must detect UV changes at arbitrary non-strided indices (e.g. index 17 of 200).
    std::vector<QrVertex> uvA(200u);
    std::vector<uint32_t> idx(198u);
    for (uint32_t i = 0u; i < 200u; ++i)
    {
        uvA[i].texCoord[0] = float(i) * 0.01f;
        uvA[i].texCoord[1] = float(i) * 0.02f;
    }
    for (uint32_t i = 0u; i < 198u; ++i)
    {
        idx[i] = i;
    }
    std::vector<QrVertex> uvB = uvA;
    uvB[17].texCoord[0] += 0.5f;
    const uint64_t hA = qray::ComputeSubdTopologyHashRaw(uvA.data(), 200u, idx.data(), 198u, 0ull);
    const uint64_t hB = qray::ComputeSubdTopologyHashRaw(uvB.data(), 200u, idx.data(), 198u, 0ull);
    return Check(hA != hB, "Topology hash must distinguish UV difference at index 17 of 200");
}

bool TestSpatialSeamWeldingAcrossGridBoundary()
{
    // 10-unit-scale curved open cylinder where seam duplicate vertices have 2e-5f / 3e-6f offsets
    // that straddle rigid 1e-5 quantization boundaries.
    constexpr int kSegs = 10;
    constexpr int kRings = 3;
    TestMesh cyl;
    for (int r = 0; r <= kRings; ++r)
    {
        const float z = -5.0f + 10.0f * (float(r) / float(kRings));
        for (int s = 0; s <= kSegs; ++s)
        {
            const float a = (float(s) / float(kSegs)) * 2.0f * kPi;
            const float ca = std::cos(a);
            const float sa = std::sin(a);
            const float seamJitter = (s == kSegs) ? ((r % 2 == 0) ? 2e-5f : 3e-6f) : 0.0f;
            const float baseShift = (s == 0 && r % 2 == 1) ? -2e-6f : 0.0f;
            cyl.verts.push_back(MakeVert(5.0f * ca + seamJitter + baseShift, 5.0f * sa, z,
                                         ca, sa, 0.0f,
                                         float(s) / float(kSegs), float(r) / float(kRings)));
        }
    }
    const uint32_t stride = uint32_t(kSegs + 1);
    for (int r = 0; r < kRings; ++r)
    {
        for (int s = 0; s < kSegs; ++s)
        {
            const uint32_t i0 = uint32_t(r) * stride + uint32_t(s);
            const uint32_t i1 = i0 + 1u;
            const uint32_t i2 = i0 + stride;
            const uint32_t i3 = i2 + 1u;
            cyl.indices.insert(cyl.indices.end(), { i0, i1, i3, i0, i3, i2 });
        }
    }

    for (QrSubdivisionScheme scheme : { QR_SUBDIVISION_SCHEME_LOOP, QR_SUBDIVISION_SCHEME_CATMULL_CLARK })
    {
        const qray::SubdBuildConfig cfg{ scheme, 2u, 45.0f, true };
        const qray::SubdStencilTable tbl = qray::BuildSubdivisionStencilTable(
            cyl.verts.data(), uint32_t(cyl.verts.size()),
            cyl.indices.data(), uint32_t(cyl.indices.size()), cfg);
        if (!Check(!tbl.isPassThrough, "Seam-jittered 10u cylinder must subdivide"))
        {
            return false;
        }
        std::vector<QrVertex> out;
        qray::EvaluateSubdivisionCpu(cyl.verts.data(), uint32_t(cyl.verts.size()), tbl,
                                     { 0.25f, false }, out);
        // Verify all non-rim edges (including the jittered UV seam) are strictly watertight.
        std::unordered_map<QuantKey, uint32_t, QuantKeyHash> posId;
        std::vector<uint32_t> pid(out.size(), 0u);
        for (size_t i = 0u; i < out.size(); ++i)
        {
            const QuantKey k{
                int64_t(std::llround(double(out[i].position[0]) * 10000.0)),
                int64_t(std::llround(double(out[i].position[1]) * 10000.0)),
                int64_t(std::llround(double(out[i].position[2]) * 10000.0)),
            };
            auto [it, ins] = posId.emplace(k, uint32_t(posId.size()));
            (void)ins;
            pid[i] = it->second;
        }
        std::unordered_map<uint64_t, int32_t> dirEdges;
        for (size_t t = 0u; t + 2u < tbl.indices.size(); t += 3u)
        {
            const uint32_t tri[3] = { pid[tbl.indices[t]], pid[tbl.indices[t + 1u]], pid[tbl.indices[t + 2u]] };
            for (int e = 0; e < 3; ++e)
            {
                dirEdges[(uint64_t(tri[e]) << 32u) | uint64_t(tri[(e + 1) % 3])]++;
            }
        }
        std::vector<float> pidZ(posId.size(), 0.0f);
        for (size_t i = 0u; i < out.size(); ++i)
        {
            pidZ[pid[i]] = out[i].position[2];
        }
        for (const auto &[key, count] : dirEdges)
        {
            const uint32_t a = uint32_t(key >> 32u);
            const uint32_t b = uint32_t(key & 0xFFFFFFFFu);
            const bool onRim = (std::fabs(pidZ[a]) > 4.99f && std::fabs(pidZ[b]) > 4.99f);
            if (onRim)
            {
                continue;
            }
            const auto rev = dirEdges.find((uint64_t(b) << 32u) | uint64_t(a));
            if (!Check(count == 1 && rev != dirEdges.end() && rev->second == 1,
                       "Non-rim seam edge straddling quantization grid must stay watertight"))
            {
                std::fprintf(stderr, "  scheme=%d edge (%u -> %u) count=%d z=(%.3f, %.3f)\n",
                             int(scheme), a, b, count, pidZ[a], pidZ[b]);
                return false;
            }
        }
    }

    // Flat 2-triangle quad (e.g. wall mirror) must remain pass-through.
    TestMesh flatQuad;
    flatQuad.verts.push_back(MakeVert(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f));
    flatQuad.verts.push_back(MakeVert(4.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f));
    flatQuad.verts.push_back(MakeVert(4.0f, 4.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f));
    flatQuad.verts.push_back(MakeVert(0.0f, 4.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f));
    flatQuad.indices = { 0, 1, 2, 0, 2, 3 };
    const qray::SubdStencilTable flatTbl = qray::BuildSubdivisionStencilTable(
        flatQuad.verts.data(), uint32_t(flatQuad.verts.size()),
        flatQuad.indices.data(), uint32_t(flatQuad.indices.size()),
        { QR_SUBDIVISION_SCHEME_LOOP, 2u, 45.0f, true });
    return Check(flatTbl.isPassThrough, "Flat mirror quad must remain pass-through");
}

} // namespace

int main()
{
    if (!TestUvSeamWatertightAndShEval() ||
        !TestMultiMaterialOpenBoundary() ||
        !TestHardEdgesAndFlatPassThrough() ||
        !TestPoseInvariantJointTwoSidedAndCache() ||
        !TestDegenerateNonManifoldMultiIslandAndHash() ||
        !TestSpatialSeamWeldingAcrossGridBoundary())
    {
        return 1;
    }
    std::printf("All SubdivisionTests passed.\n");
    return 0;
}
