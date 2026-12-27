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

#include "DecalManager.h"
#include "EditorOverlayPipeline.h"
#include "Generated/ShaderCommonC.h"
#include "Matrix.h"
#include "VolumetricSmoke.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

namespace
{

int g_failures = 0;

bool Check(bool cond, const char *msg)
{
    if (!cond)
    {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        g_failures++;
        return false;
    }
    return true;
}

bool Near(float a, float b, float eps = 1e-4f)
{
    return std::fabs(a - b) <= eps;
}

struct ViewProjParams
{
    float yaw;
    float pitch;
    float aspect;
    float fovYRad;
    float zNear;
    float zFar;
};

void BuildViewProj(const float camPos[3], const ViewProjParams &params, float outVp[16])
{
    float view[16] = {};
    float proj[16] = {};
    qray::Matrix::GetViewMatrix(view, camPos, params.pitch, params.yaw, 0.0f);
    qray::Matrix::MakeProjectionMatrix(proj, params.aspect, params.fovYRad, params.zNear, params.zFar);
    // Matrix::Multiply operates in row-major order, so view * proj yields column-major proj * view.
    qray::Matrix::Multiply(outVp, view, proj);
}

QrTransform MakeTranslationTransform(float x, float y, float z, float scale = 1.0f)
{
    QrTransform t = {};
    t.matrix[0][0] = scale;
    t.matrix[1][1] = scale;
    t.matrix[2][2] = scale;
    t.matrix[0][3] = x;
    t.matrix[1][3] = y;
    t.matrix[2][3] = z;
    return t;
}

bool CheckAffineProductIdentity(const QrTransform &m,
                                const float row0[4],
                                const float row1[4],
                                const float row2[4],
                                const char *label)
{
    const float *inv[3] = { row0, row1, row2 };
    bool ok = true;
    for (int r = 0; r < 3; r++)
    {
        for (int c = 0; c < 4; c++)
        {
            float sum = inv[r][0] * m.matrix[0][c] +
                        inv[r][1] * m.matrix[1][c] +
                        inv[r][2] * m.matrix[2][c];
            if (c == 3)
            {
                sum += inv[r][3];
            }
            const float expected = (r == c) ? 1.0f : 0.0f;
            ok = Near(sum, expected, 1e-4f) && ok;
        }
    }
    return Check(ok, label);
}

void TestShaderStructLayouts()
{
    static_assert(sizeof(qray::ShDecalInstance) == 128, "ShDecalInstance must be 128 bytes");
    static_assert(offsetof(qray::ShDecalInstance, transform) == 0);
    static_assert(offsetof(qray::ShDecalInstance, invRow0) == 64);
    static_assert(offsetof(qray::ShDecalInstance, invRow1) == 80);
    static_assert(offsetof(qray::ShDecalInstance, invRow2) == 96);
    static_assert(offsetof(qray::ShDecalInstance, textureAlbedoAlpha) == 112);
    static_assert(offsetof(qray::ShDecalInstance, textureRougnessMetallic) == 116);
    static_assert(offsetof(qray::ShDecalInstance, textureNormals) == 120);
    static_assert(offsetof(qray::ShDecalInstance, __pad0) == 124);
    static_assert(sizeof(qray::ShVisibilityChunkAabb) == 32, "ShVisibilityChunkAabb must be 32 bytes");
    const uint32_t actualFlag = INSTANCE_CUSTOM_INDEX_FLAG_STATIC_CHUNK;
    const uint32_t actualShift = INSTANCE_CUSTOM_INDEX_STATIC_CHUNK_SHIFT;
    const uint32_t actualMask = INSTANCE_CUSTOM_INDEX_STATIC_CHUNK_MASK;
    const uint32_t actualWords = CHUNK_VIS_MASK_WORDS;
    const uint32_t actualMaxChunks = VISIBILITY_CHUNK_MAX_COUNT;
    Check(actualFlag == 0x00800000u, "static chunk flag bit");
    Check(actualShift == 6u, "static chunk shift");
    Check(actualMask == 0x1FFFFu, "static chunk mask");
    Check(actualWords == 16u && actualMaxChunks == 512u, "chunk visibility capacity");
}

void TestDecalInvertAffineRows()
{
    float r0[4] = {}, r1[4] = {}, r2[4] = {};

    const QrTransform id = MakeTranslationTransform(0.0f, 0.0f, 0.0f, 1.0f);
    Check(qray::DecalManager::InvertAffineRows(id, r0, r1, r2), "identity invertible");
    CheckAffineProductIdentity(id, r0, r1, r2, "identity M * M^-1 == I");

    const float yaw = 0.65f;
    const float pitch = -0.35f;
    const float cy = std::cos(yaw), sy = std::sin(yaw);
    const float cp = std::cos(pitch), sp = std::sin(pitch);
    QrTransform affine = {};
    affine.matrix[0][0] = cy * 2.5f;
    affine.matrix[0][1] = (sy * sp) * 0.75f;
    affine.matrix[0][2] = (sy * cp) * 1.4f;
    affine.matrix[0][3] = -12.5f;
    affine.matrix[1][0] = 0.0f;
    affine.matrix[1][1] = cp * 0.75f;
    affine.matrix[1][2] = -sp * 1.4f;
    affine.matrix[1][3] = 4.25f;
    affine.matrix[2][0] = -sy * 2.5f;
    affine.matrix[2][1] = (cy * sp) * 0.75f;
    affine.matrix[2][2] = (cy * cp) * 1.4f;
    affine.matrix[2][3] = 19.75f;
    Check(qray::DecalManager::InvertAffineRows(affine, r0, r1, r2), "rotated/scaled affine invertible");
    CheckAffineProductIdentity(affine, r0, r1, r2, "rotated/scaled affine M * M^-1 == I");

    QrTransform reflected = affine;
    reflected.matrix[0][0] *= -1.0f;
    reflected.matrix[1][0] *= -1.0f;
    reflected.matrix[2][0] *= -1.0f;
    Check(qray::DecalManager::InvertAffineRows(reflected, r0, r1, r2), "reflected affine invertible");
    CheckAffineProductIdentity(reflected, r0, r1, r2, "reflected affine M * M^-1 == I");

    QrTransform singular = MakeTranslationTransform(1.0f, 2.0f, 3.0f, 1.0f);
    singular.matrix[2][2] = 0.0f;
    Check(!qray::DecalManager::InvertAffineRows(singular, r0, r1, r2), "zero-scale axis rejected");

    QrTransform nanTx = id;
    nanTx.matrix[0][3] = std::numeric_limits<float>::quiet_NaN();
    Check(!qray::DecalManager::InvertAffineRows(nanTx, r0, r1, r2), "NaN translation rejected");
}

void TestDecalFrustumCulling()
{
    const float camPos[3] = { 0.0f, 0.0f, 0.0f };
    float vp[16] = {};
    BuildViewProj(camPos, { 0.0f, 0.0f, 16.0f / 9.0f, 1.0471976f, 0.1f, 50.0f }, vp);
    const qray::DecalManager::FrustumPlanes frustum = qray::DecalManager::ExtractFrustumPlanes(vp);

    auto testAt = [&](float x, float y, float z, float scale) -> bool {
        float bmin[3] = {};
        float bmax[3] = {};
        qray::DecalManager::ComputeDecalWorldAabb(MakeTranslationTransform(x, y, z, scale), bmin, bmax);
        return qray::DecalManager::IsAabbInsideFrustum(frustum, bmin, bmax);
    };

    Check(testAt(0.0f, 0.0f, -5.0f, 1.0f), "in-frustum decal kept");
    Check(!testAt(0.0f, 0.0f, 5.0f, 1.0f), "behind-camera decal culled");
    Check(!testAt(-20.0f, 0.0f, -5.0f, 1.0f), "outside-left decal culled");
    Check(!testAt(20.0f, 0.0f, -5.0f, 1.0f), "outside-right decal culled");
    Check(!testAt(0.0f, 0.0f, -120.0f, 1.0f), "beyond-far decal culled");
    Check(testAt(0.0f, 0.0f, 0.0f, 2.0f), "origin-overlapping decal kept");
}

qray::VolumetricSmokePuff MakeSmokePuff(float x, float y, float z, float radius, float seed)
{
    qray::VolumetricSmokePuff p = {};
    p.centerRadius[0] = x;
    p.centerRadius[1] = y;
    p.centerRadius[2] = z;
    p.centerRadius[3] = radius;
    p.ageSeedAlphaDens[0] = 0.25f;
    p.ageSeedAlphaDens[1] = seed;
    p.ageSeedAlphaDens[2] = 0.8f;
    p.ageSeedAlphaDens[3] = 0.9f;
    p.packedColor = 0xFFFFFFFFu;
    return p;
}

void TestVolumetricSmokeCulling()
{
    const float camPos[3] = { 0.0f, 0.0f, 0.0f };
    float vp[16] = {};
    BuildViewProj(camPos, { 0.0f, 0.0f, 16.0f / 9.0f, 1.0471976f, 0.1f, 100.0f }, vp);
    const qray::VolumetricSmokeCullParams cull =
        qray::ExtractSmokeCullParams(vp, camPos, 20.0f);

    const std::vector<qray::VolumetricSmokePuff> input = {
        MakeSmokePuff(0.0f, 0.0f, -6.0f, 1.0f, 1.0f),    // kept: in frustum & near
        MakeSmokePuff(0.0f, 0.0f, 8.0f, 1.0f, 2.0f),     // culled: behind camera
        MakeSmokePuff(30.0f, 0.0f, -6.0f, 1.0f, 3.0f),   // culled: outside right
        MakeSmokePuff(0.0f, 0.0f, -35.0f, 1.0f, 4.0f),   // culled: beyond maxDistance
        MakeSmokePuff(0.0f, 0.0f, -20.5f, 1.0f, 5.0f),   // kept: sphere overlaps maxDistance
    };

    std::vector<qray::VolumetricSmokePuff> out;
    qray::CompactVolumetricSmokePuffs(input.data(), uint32_t(input.size()), out, 16u, nullptr);
    Check(out.size() == 5u, "nullptr smoke cull keeps all valid puffs");

    qray::CompactVolumetricSmokePuffs(input.data(), uint32_t(input.size()), out, 16u, &cull);
    Check(out.size() == 2u, "smoke cull keeps 2 visible in-range puffs");
    if (out.size() == 2u)
    {
        Check(Near(out[0].ageSeedAlphaDens[1], 1.0f) && Near(out[1].ageSeedAlphaDens[1], 5.0f),
              "smoke cull preserves expected puff seeds");
    }
}

void TestOverlayCullingAndCache()
{
    EditorCameraBasis cam = {};
    cam.forward[1] = 1.0f;
    cam.right[0] = 1.0f;
    cam.up[2] = 1.0f;
    cam.tanHalfFovX = 1.0f;
    cam.tanHalfFovY = 0.75f;

    const float frontMin[3] = { -1.0f, 5.0f, -1.0f };
    const float frontMax[3] = { 1.0f, 7.0f, 1.0f };
    Check(IsOverlayAabbVisibleToCamera(frontMin, frontMax, cam), "on-screen overlay AABB kept");

    const float behindMin[3] = { -1.0f, -7.0f, -1.0f };
    const float behindMax[3] = { 1.0f, -5.0f, 1.0f };
    Check(!IsOverlayAabbVisibleToCamera(behindMin, behindMax, cam), "behind-camera overlay AABB culled");

    const float sideMin[3] = { 80.0f, 5.0f, -1.0f };
    const float sideMax[3] = { 82.0f, 7.0f, 1.0f };
    Check(!IsOverlayAabbVisibleToCamera(sideMin, sideMax, cam), "outside-cone overlay AABB culled");

    const float originPt[3] = { 0.0f, 0.0f, 0.0f };
    Check(IsOverlayAabbVisibleToCamera(originPt, originPt, cam), "origin-touching overlay AABB kept");

    const EditorCameraBasis zeroCam = {};
    Check(IsOverlayAabbVisibleToCamera(behindMin, behindMax, zeroCam), "zero camera keeps overlay AABB");

    std::vector<EditorOverlaySurface> surfaces(1);
    QrVertex v0 = {};
    v0.position[0] = -2.0f;
    v0.position[1] = 4.0f;
    v0.position[2] = -1.0f;
    QrVertex v1 = {};
    v1.position[0] = 3.0f;
    v1.position[1] = 9.0f;
    v1.position[2] = 2.0f;
    surfaces[0].vertices = { v0, v1 };

    EditorOverlayCache cache;
    float bmin[3] = {};
    float bmax[3] = {};
    Check(cache.GetOverlayBounds(surfaces, 0u, bmin, bmax), "overlay bounds computed");
    Check(Near(bmin[0], -2.0f) && Near(bmin[1], 4.0f) && Near(bmin[2], -1.0f) &&
              Near(bmax[0], 3.0f) && Near(bmax[1], 9.0f) && Near(bmax[2], 2.0f),
          "overlay bounds values exact");

    surfaces[0].vertices[0].position[1] = -20.0f;
    surfaces[0].vertices[1].position[1] = -10.0f;
    cache.InvalidateOverlayGeometryCaches();
    Check(cache.GetOverlayBounds(surfaces, 0u, bmin, bmax) &&
              Near(bmin[1], -20.0f) && Near(bmax[1], -10.0f),
          "overlay bounds refreshed after invalidation");
    Check(!IsOverlayAabbVisibleToCamera(bmin, bmax, cam), "cached behind-camera overlay culled");
}

} // namespace

int main()
{
    TestShaderStructLayouts();
    TestDecalInvertAffineRows();
    TestDecalFrustumCulling();
    TestVolumetricSmokeCulling();
    TestOverlayCullingAndCache();

    if (g_failures != 0)
    {
        std::fprintf(stderr, "FxCullingTests failed with %d error(s)\n", g_failures);
        return 1;
    }
    std::printf("FxCullingTests PASSED\n");
    return 0;
}
