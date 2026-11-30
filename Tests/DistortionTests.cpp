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

#include "DistortionMath.h"

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <limits>
#include <vector>

namespace
{

using qray::DistortionCamera;
using qray::DistortionCullInputs;
using qray::DistortionPrimitive;
using qray::DistortionPrimitiveType;
using qray::ExtractDistortionCameraFromUniform;
using qray::GpuDistortionPrimitive;
using qray::kMaxDistortionPrimitives;

static_assert(sizeof(GpuDistortionPrimitive) == 64, "GpuDistortionPrimitive must be 64 bytes");
static_assert(alignof(GpuDistortionPrimitive) >= 4, "GpuDistortionPrimitive must be 4-byte aligned");
static_assert(offsetof(GpuDistortionPrimitive, posRadius) == 0, "posRadius offset mismatch");
static_assert(offsetof(GpuDistortionPrimitive, axisHeight) == 16, "axisHeight offset mismatch");
static_assert(offsetof(GpuDistortionPrimitive, params0) == 32, "params0 offset mismatch");
static_assert(offsetof(GpuDistortionPrimitive, params1) == 48, "params1 offset mismatch");
static_assert(kMaxDistortionPrimitives == QR_MAX_DISTORTION_PRIMITIVES,
              "kMaxDistortionPrimitives must match QR_MAX_DISTORTION_PRIMITIVES");
static_assert(static_cast<uint32_t>(DistortionPrimitiveType::HeatHaze) == QR_DISTORTION_TYPE_HEAT_HAZE,
              "HeatHaze enum mismatch");
static_assert(static_cast<uint32_t>(DistortionPrimitiveType::Shockwave) == QR_DISTORTION_TYPE_SHOCKWAVE,
              "Shockwave enum mismatch");
static_assert(static_cast<uint32_t>(DistortionPrimitiveType::Vortex) == QR_DISTORTION_TYPE_VORTEX,
              "Vortex enum mismatch");
static_assert(static_cast<uint32_t>(DistortionPrimitiveType::HeatBox) == QR_DISTORTION_TYPE_HEAT_BOX,
              "HeatBox enum mismatch");

bool Check(bool condition, const char *message)
{
    if (!condition)
    {
        std::fprintf(stderr, "DistortionTests failure: %s\n", message);
    }
    return condition;
}

bool NearlyEqual(float a, float b, float eps = 1e-4f)
{
    return std::fabs(a - b) <= eps;
}

bool CheckFloat4(const float actual[4], float e0, float e1, float e2, float e3, const char *label)
{
    const float expected[4] = { e0, e1, e2, e3 };
    for (int i = 0; i < 4; ++i)
    {
        if (!NearlyEqual(actual[i], expected[i]))
        {
            std::fprintf(stderr, "DistortionTests failure: %s[%d]\n", label, i);
            return false;
        }
    }
    return true;
}

DistortionPrimitive MakeValidPrimitive(DistortionPrimitiveType type, float zPos, float radius, float seed)
{
    DistortionPrimitive prim;
    prim.type = type;
    prim.position[0] = 0.0f;
    prim.position[1] = 0.0f;
    prim.position[2] = zPos;
    prim.radius = radius;
    prim.height = 1.0f;
    prim.strength = 1.0f;
    prim.frequency = 1.5f;
    prim.speed = 2.0f;
    prim.dispersion = 0.4f;
    prim.rimHighlight = 0.3f;
    prim.fade = 1.0f;
    prim.seed = seed;
    return prim;
}

bool TestNullAndEmptyInputs()
{
    GpuDistortionPrimitive out[kMaxDistortionPrimitives] = {};
    DistortionCullInputs inputs;
    if (!Check(qray::CullAndPackDistortions(inputs, out) == 0, "null/empty inputs should return 0"))
    {
        return false;
    }

    const DistortionPrimitive valid = MakeValidPrimitive(DistortionPrimitiveType::Shockwave, -5.0f, 1.0f, 1.0f);
    inputs.primitives = &valid;
    inputs.primitiveCount = 1;
    if (!Check(qray::CullAndPackDistortions(inputs, nullptr) == 0, "null outPacked should return 0"))
    {
        return false;
    }

    inputs.maxOutput = 0;
    return Check(qray::CullAndPackDistortions(inputs, out) == 0, "maxOutput == 0 should return 0");
}

void AppendInvalidFilterCases(std::vector<DistortionPrimitive> &src, const DistortionPrimitive &tmpl)
{
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float pinf = std::numeric_limits<float>::infinity();

    DistortionPrimitive badPos = tmpl;
    badPos.position[1] = qnan;
    src.push_back(badPos);

    DistortionPrimitive badPosInf = tmpl;
    badPosInf.position[2] = pinf;
    src.push_back(badPosInf);

    DistortionPrimitive zeroRadius = tmpl;
    zeroRadius.radius = 0.0f;
    src.push_back(zeroRadius);

    DistortionPrimitive negRadius = tmpl;
    negRadius.radius = -1.0f;
    src.push_back(negRadius);

    DistortionPrimitive zeroStrength = tmpl;
    zeroStrength.strength = 0.0f;
    src.push_back(zeroStrength);

    DistortionPrimitive nanStrength = tmpl;
    nanStrength.strength = qnan;
    src.push_back(nanStrength);

    DistortionPrimitive zeroFade = tmpl;
    zeroFade.fade = 0.0f;
    src.push_back(zeroFade);

    DistortionPrimitive negFade = tmpl;
    negFade.fade = -0.25f;
    src.push_back(negFade);
}

bool VerifySanitizedOutputs(const GpuDistortionPrimitive *out)
{
    return CheckFloat4(out[0].axisHeight, 0.0f, 0.6f, 0.8f, 0.0f, "p0 axisHeight") &&
           CheckFloat4(out[0].params0, 1.0f, 0.0f, 0.0f, 0.0f, "p0 params0") &&
           CheckFloat4(out[0].params1, 0.0f, 0.0f, 1.0f, 0.0f, "p0 params1") &&
           CheckFloat4(out[1].axisHeight, 0.0f, 0.0f, 0.0f, 1.0f, "p1 axisHeight") &&
           CheckFloat4(out[1].params0, 2.0f, 1.5f, 2.0f, 0.6f, "p1 params0") &&
           CheckFloat4(out[2].axisHeight, 0.0f, 0.0f, 0.0f, 1.0f, "p2 axisHeight");
}

bool TestFilteringAndSanitization()
{
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float pinf = std::numeric_limits<float>::infinity();
    const float ninf = -std::numeric_limits<float>::infinity();

    std::vector<DistortionPrimitive> src;

    // 0: Valid HeatHaze with unnormalized axis and non-finite/negative optional fields.
    DistortionPrimitive p0 = MakeValidPrimitive(DistortionPrimitiveType::HeatHaze, -5.0f, 1.0f, qnan);
    p0.axis[0] = 0.0f;
    p0.axis[1] = 3.0f;
    p0.axis[2] = 4.0f;
    p0.height = -2.0f;
    p0.strength = 2.0f;
    p0.frequency = qnan;
    p0.speed = ninf;
    p0.dispersion = -0.5f;
    p0.rimHighlight = pinf;
    p0.fade = 2.5f;
    src.push_back(p0);

    // 1: Valid Vortex with zero axis -> signals worldUpVector fallback in shader (xyz == 0).
    DistortionPrimitive p1 = MakeValidPrimitive(DistortionPrimitiveType::Vortex, -8.0f, 1.5f, 7.0f);
    src.push_back(p1);

    // 2: Sub-threshold / NaN axis -> also signals zero-axis fallback.
    DistortionPrimitive p2 = MakeValidPrimitive(DistortionPrimitiveType::HeatHaze, -10.0f, 1.0f, 11.0f);
    p2.axis[0] = qnan;
    p2.axis[1] = 0.0001f;
    p2.axis[2] = 0.0f;
    src.push_back(p2);

    AppendInvalidFilterCases(src, p1);

    DistortionCullInputs inputs;
    inputs.primitives = src.data();
    inputs.primitiveCount = static_cast<uint32_t>(src.size());
    inputs.scales.heatHazeScale = 0.5f;
    inputs.scales.vortexScale = 2.0f;
    inputs.scales.chromaticScale = 1.5f;

    GpuDistortionPrimitive out[kMaxDistortionPrimitives] = {};
    const uint32_t count = qray::CullAndPackDistortions(inputs, out);
    if (!Check(count == 3, "expected exactly 3 valid sanitized primitives") || !VerifySanitizedOutputs(out))
    {
        return false;
    }

    // Setting heatHazeScale == 0 drops HeatHaze while retaining Vortex.
    inputs.scales.heatHazeScale = 0.0f;
    const uint32_t vortexOnlyCount = qray::CullAndPackDistortions(inputs, out);
    return Check(vortexOnlyCount == 1 && NearlyEqual(out[0].params1[3], 7.0f),
                 "zero heatHazeScale should filter out HeatHaze primitives");
}

bool TestFrustumAndNearFarCulling()
{
    DistortionCamera cam;
    cam.nearPlane = 1.0f;
    cam.farPlane = 50.0f;
    cam.tanHalfFovX = 1.0f;
    cam.tanHalfFovY = 0.75f;

    std::vector<DistortionPrimitive> src;

    // 1. Completely behind camera (+Z): culled.
    DistortionPrimitive behindCam = MakeValidPrimitive(DistortionPrimitiveType::Vortex, 5.0f, 1.0f, 101.0f);
    behindCam.height = 0.0f;
    src.push_back(behindCam);

    // 2. Just inside near plane (forwardDist = 0.5, radius = 0.2 -> 0.7 < 1.0): culled.
    DistortionPrimitive nearCulled = MakeValidPrimitive(DistortionPrimitiveType::Vortex, -0.5f, 0.2f, 102.0f);
    nearCulled.height = 0.0f;
    src.push_back(nearCulled);

    // 3. Slightly behind camera center, but large sphere overlaps [near, far] -> kept.
    src.push_back(MakeValidPrimitive(DistortionPrimitiveType::Shockwave, 0.5f, 2.0f, 103.0f));

    // 4. Beyond far plane (forwardDist = 55, radius = 1 -> 54 > 50): culled.
    DistortionPrimitive farCulled = MakeValidPrimitive(DistortionPrimitiveType::Vortex, -55.0f, 1.0f, 104.0f);
    farCulled.height = 0.0f;
    src.push_back(farCulled);

    // 5. Straddling far plane (forwardDist = 50.5, radius = 1 -> 49.5 <= 50): kept.
    DistortionPrimitive farKept = MakeValidPrimitive(DistortionPrimitiveType::Vortex, -50.5f, 1.0f, 105.0f);
    farKept.height = 0.0f;
    src.push_back(farKept);

    // 6. Outside right frustum (x = 20, forwardDist = 10, rightDist = 20 > 10*1 + 1*sqrt(2)): culled.
    DistortionPrimitive offRight = MakeValidPrimitive(DistortionPrimitiveType::Vortex, -10.0f, 1.0f, 106.0f);
    offRight.position[0] = 20.0f;
    offRight.height = 0.0f;
    src.push_back(offRight);

    // 7. HeatHaze base below bottom frustum, but tall plume (+Y axis) rises into view -> kept.
    DistortionPrimitive tallPlume = MakeValidPrimitive(DistortionPrimitiveType::HeatHaze, -10.0f, 1.0f, 107.0f);
    tallPlume.position[1] = -12.0f;
    tallPlume.height = 10.0f;
    tallPlume.axis[1] = 1.0f;
    src.push_back(tallPlume);

    DistortionCullInputs inputs;
    inputs.primitives = src.data();
    inputs.primitiveCount = static_cast<uint32_t>(src.size());
    inputs.camera = cam;
    inputs.enableFrustumCulling = true;

    GpuDistortionPrimitive out[kMaxDistortionPrimitives] = {};
    const uint32_t keptCount = qray::CullAndPackDistortions(inputs, out);
    if (!Check(keptCount == 3, "frustum/near/far culling kept unexpected primitive count"))
    {
        return false;
    }

    const bool got103 = NearlyEqual(out[0].params1[3], 103.0f);
    const bool got107 = NearlyEqual(out[1].params1[3], 107.0f);
    const bool got105 = NearlyEqual(out[2].params1[3], 105.0f);
    if (!Check(got103 && got107 && got105, "unexpected kept seeds or ordering from frustum culling"))
    {
        return false;
    }

    // Disabling frustum culling should retain all 7 valid primitives.
    inputs.enableFrustumCulling = false;
    const uint32_t unculledCount = qray::CullAndPackDistortions(inputs, out);
    return Check(unculledCount == 7, "enableFrustumCulling = false should keep all 7 primitives");
}

bool TestDistancePrioritizationAndCap()
{
    constexpr uint32_t kInputCount = 100u;
    std::vector<DistortionPrimitive> src;
    src.reserve(kInputCount);

    // Push in reverse/scrambled distance order so sorting + nth_element selection are stressed.
    for (uint32_t i = 0; i < kInputCount; ++i)
    {
        const uint32_t distIndex = (i * 37u) % kInputCount;
        const float zPos = -5.0f - static_cast<float>(distIndex) * 2.0f;
        src.push_back(MakeValidPrimitive(DistortionPrimitiveType::Vortex, zPos, 0.5f, static_cast<float>(distIndex)));
    }

    // Also add two primitives whose bounding spheres enclose the camera (surfaceDist == 0)
    // to verify centerDistSq tie-breaking: smaller center distance (z=-2, r=3) precedes (z=-4, r=5).
    src.push_back(MakeValidPrimitive(DistortionPrimitiveType::Shockwave, -4.0f, 5.0f, 2001.0f));
    src.push_back(MakeValidPrimitive(DistortionPrimitiveType::Shockwave, -2.0f, 3.0f, 2000.0f));

    DistortionCullInputs inputs;
    inputs.primitives = src.data();
    inputs.primitiveCount = static_cast<uint32_t>(src.size());
    inputs.camera.farPlane = 1000.0f;

    GpuDistortionPrimitive out[kMaxDistortionPrimitives] = {};
    const uint32_t count = qray::CullAndPackDistortions(inputs, out);
    if (!Check(count == kMaxDistortionPrimitives, "count should be capped at kMaxDistortionPrimitives (64)"))
    {
        return false;
    }

    if (!Check(NearlyEqual(out[0].params1[3], 2000.0f) && NearlyEqual(out[1].params1[3], 2001.0f),
               "enclosing spheres should prioritize by centerDistSq tie-breaker"))
    {
        return false;
    }

    for (uint32_t i = 2; i < count; ++i)
    {
        const float expectedSeed = static_cast<float>(i - 2u);
        if (!Check(NearlyEqual(out[i].params1[3], expectedSeed),
                   "remaining slots must hold closest primitives in ascending distance order"))
        {
            return false;
        }
    }

    return true;
}

bool TestCameraExtractionFromUniform()
{
    // Column-major identity invView at camera position (3, 4, 5), looking along -Z.
    const float invView[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        3.0f, 4.0f, 5.0f, 1.0f,
    };

    // Column-major perspective matrix: proj[0] = 2.0 -> tanHalfFovX = 0.5, proj[5] = -1.0 -> tanHalfFovY = 1.0,
    // near = 0.25, far = 250 -> p10 = -far/(far-near) = -1.001001, p14 = -near*far/(far-near) = -0.25025025.
    const float projection[16] = {
        2.0f, 0.0f, 0.0f, 0.0f,
        0.0f, -1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, -250.0f / 249.75f, -1.0f,
        0.0f, 0.0f, (-0.25f * 250.0f) / 249.75f, 0.0f,
    };

    DistortionCamera cam;
    if (!Check(!ExtractDistortionCameraFromUniform(nullptr, projection, 0.0f, 0.0f, cam),
               "null invView should fail") ||
        !Check(ExtractDistortionCameraFromUniform(invView, projection, 0.0f, 0.0f, cam),
               "valid uniform matrices should extract camera"))
    {
        return false;
    }

    if (!Check(NearlyEqual(cam.position[0], 3.0f) &&
                   NearlyEqual(cam.position[1], 4.0f) &&
                   NearlyEqual(cam.position[2], 5.0f) &&
                   NearlyEqual(cam.forward[2], -1.0f) &&
                   NearlyEqual(cam.tanHalfFovX, 0.5f) &&
                   NearlyEqual(cam.tanHalfFovY, 1.0f) &&
                   NearlyEqual(cam.nearPlane, 0.25f, 1e-3f) &&
                   NearlyEqual(cam.farPlane, 250.0f, 0.1f),
               "extracted camera parameters mismatch"))
    {
        return false;
    }

    const float badProj[16] = {};
    return Check(!ExtractDistortionCameraFromUniform(invView, badProj, 0.0f, 0.0f, cam),
                 "degenerate zero projection should fail");
}

bool TestHeatBoxPackingAndCulling()
{
    DistortionPrimitive box = MakeValidPrimitive(DistortionPrimitiveType::HeatBox, -8.0f, 0.0f, 4.0f);
    box.axis[0] = 2.0f;
    box.axis[1] = 3.0f;
    box.axis[2] = 1.5f;
    box.height = 3.0f;

    DistortionPrimitive zeroExtent = box;
    zeroExtent.axis[1] = 0.0f;
    const DistortionPrimitive src[2] = { box, zeroExtent };

    DistortionCullInputs inputs;
    inputs.primitives = src;
    inputs.primitiveCount = 2;
    inputs.scales.heatHazeScale = 0.5f;

    GpuDistortionPrimitive out[kMaxDistortionPrimitives] = {};
    if (!Check(qray::CullAndPackDistortions(inputs, out) == 1,
               "valid HeatBox with radius=0 should pack while zero-extent is rejected") ||
        !CheckFloat4(out[0].posRadius, 0.0f, 0.0f, -8.0f, 0.0f, "box posRadius") ||
        !CheckFloat4(out[0].axisHeight, 2.0f, 3.0f, 1.5f, 3.0f, "box axisHeight") ||
        !Check(NearlyEqual(out[0].params0[0], 0.5f) && NearlyEqual(out[0].params1[0], 3.0f),
               "HeatBox params mismatch"))
    {
        return false;
    }

    DistortionCamera cam;
    cam.nearPlane = 1.0f;
    cam.farPlane = 50.0f;
    inputs.camera = cam;
    DistortionPrimitive farBox = box;
    farBox.position[2] = -60.0f;
    inputs.primitives = &farBox;
    inputs.primitiveCount = 1;
    if (!Check(qray::CullAndPackDistortions(inputs, out) == 0, "far HeatBox should be culled"))
    {
        return false;
    }

    inputs.enableFrustumCulling = false;
    inputs.primitives = &box;
    inputs.scales.heatHazeScale = 0.0f;
    return Check(qray::CullAndPackDistortions(inputs, out) == 0,
                 "zero heatHazeScale should filter out HeatBox");
}

} // namespace

int main()
{
    if (!TestNullAndEmptyInputs() ||
        !TestFilteringAndSanitization() ||
        !TestFrustumAndNearFarCulling() ||
        !TestDistancePrioritizationAndCap() ||
        !TestCameraExtractionFromUniform() ||
        !TestHeatBoxPackingAndCulling())
    {
        return 1;
    }

    std::puts("distortion tests passed");
    return 0;
}
