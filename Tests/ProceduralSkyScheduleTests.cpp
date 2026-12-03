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

#include "RHI/RhiProceduralSkyPass.h"

#include <cstdio>

namespace
{

using qray::RhiProceduralSkyPass;

RhiProceduralSkyPass::Params MakeDaytimeCloudyParams(float cloudTime, float anchorX)
{
    RhiProceduralSkyPass::Params p = {};
    for (uint32_t f = 0; f < 6; ++f)
    {
        p.faceBasis[f * 3 + 0][0] = 1.0f;
        p.faceBasis[f * 3 + 1][1] = 1.0f;
        p.faceBasis[f * 3 + 2][2] = 1.0f;
    }
    p.sunDirection[0] = 0.3f;
    p.sunDirection[1] = 0.4f;
    p.sunDirection[2] = 0.8f;
    p.sunDirection[3] = 1.0f;
    p.skyTint[0] = 0.2f;
    p.skyTint[1] = 0.5f;
    p.skyTint[2] = 1.0f;
    p.skyTint[3] = 1.0f; // AAA mode
    p.skyParams[0] = 1.0f;
    p.skyParams[1] = 1.0f; // cloud opacity
    p.skyParams[2] = 30.0f;
    p.skyParams[3] = 0.025f;
    p.cloudColor[0] = 1.0f;
    p.cloudColor[1] = 1.0f;
    p.cloudColor[2] = 1.0f;
    p.cloudColor[3] = cloudTime;
    p.cloudParams[0] = 0.35f;
    p.cloudParams[1] = 0.8f;
    p.cloudParams[2] = 0.3f; // wind speed
    p.cloudParams[3] = 1.0f; // clouds enabled
    p.atmosphereParams[0] = 1.0f;
    p.atmosphereParams[1] = 1.0f;
    p.atmosphereParams[2] = 1.0f;
    p.starParams[0] = 1.0f;
    p.starParams[1] = 1.0f;
    p.starParams[2] = 1.0f;
    p.starParams[3] = cloudTime;
    p.cloudLayer[0] = 3500.0f;
    p.cloudLayer[1] = 2250.0f;
    p.cloudAnchor[0] = anchorX;
    p.cloudAnchor[3] = 0.5f;
    return p;
}

bool Check(bool cond, const char *msg)
{
    if (!cond)
    {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        return false;
    }
    return true;
}

bool TestColdAndSlicedCloudUpdates()
{
    const auto raw0 = MakeDaytimeCloudyParams(10.0f, 0.0f);
    const auto s0 = RhiProceduralSkyPass::SanitizeParams(raw0, true);
    const RhiProceduralSkyPass::Params zero = {};

    const auto cold = RhiProceduralSkyPass::PlanUpdate(
        s0, zero, zero, false, false, { true, 0u, 6u });
    if (!Check(cold.bakeAtmosphere && cold.updateSky && cold.faceOffset == 0u && cold.faceCount == 6u,
               "cold start must bake atmosphere and update all 6 sky faces"))
    {
        return false;
    }

    // Next frame: cloud clock and player anchor advance, but RhiCloudsPass skipped rendering.
    const auto s1 = RhiProceduralSkyPass::SanitizeParams(MakeDaytimeCloudyParams(10.016f, 4.5f), true);
    const auto idle = RhiProceduralSkyPass::PlanUpdate(
        s1, s0, s0, true, true, { false, 0u, 0u });
    if (!Check(!idle.bakeAtmosphere && !idle.updateSky,
               "cloud clock/anchor drift without a cloud cubemap update must skip sky pass"))
    {
        return false;
    }

    // Next frame: RhiCloudsPass updated faces [2, 4) only.
    const auto s2 = RhiProceduralSkyPass::SanitizeParams(MakeDaytimeCloudyParams(10.033f, 9.0f), true);
    const auto sliced = RhiProceduralSkyPass::PlanUpdate(
        s2, s0, s0, true, true, { true, 2u, 2u });
    return Check(!sliced.bakeAtmosphere && sliced.updateSky &&
                     sliced.faceOffset == 2u && sliced.faceCount == 2u,
                 "cloud slice [2..4) must update only faces 2..3 without baking atmosphere");
}

bool TestAtmosphereAndNightStarInvalidation()
{
    const auto s0 = RhiProceduralSkyPass::SanitizeParams(MakeDaytimeCloudyParams(1.0f, 0.0f), true);

    // Sun pitch change must rebake atmosphere and rebuild all 6 faces even on a partial cloud slice.
    auto movedSun = MakeDaytimeCloudyParams(1.016f, 0.0f);
    movedSun.sunDirection[2] = 0.25f;
    const auto sSun = RhiProceduralSkyPass::SanitizeParams(movedSun, true);
    const auto sunPlan = RhiProceduralSkyPass::PlanUpdate(
        sSun, s0, s0, true, true, { true, 4u, 1u });
    if (!Check(sunPlan.bakeAtmosphere && sunPlan.updateSky &&
                   sunPlan.faceOffset == 0u && sunPlan.faceCount == 6u,
               "sun move must rebake atmosphere and all 6 sky faces"))
    {
        return false;
    }

    // Night star twinkle: sun below horizon, star clock advances while atmosphere stays static.
    auto night0Raw = MakeDaytimeCloudyParams(5.0f, 0.0f);
    night0Raw.sunDirection[2] = -0.4f;
    const auto night0 = RhiProceduralSkyPass::SanitizeParams(night0Raw, true);

    auto night1Raw = night0Raw;
    night1Raw.starParams[3] = 5.05f;
    const auto night1 = RhiProceduralSkyPass::SanitizeParams(night1Raw, true);
    const auto nightPlan = RhiProceduralSkyPass::PlanUpdate(
        night1, night0, night0, true, true, { false, 0u, 0u });
    if (!Check(!nightPlan.bakeAtmosphere && nightPlan.updateSky && nightPlan.faceCount == 6u,
               "night star twinkle must reuse cached atmosphere while updating 6 sky faces"))
    {
        return false;
    }

    // Disabling clouds must rebuild all 6 faces once to clear cached clouds without rebaking atmosphere.
    auto cloudsOffRaw = MakeDaytimeCloudyParams(1.5f, 0.0f);
    cloudsOffRaw.cloudParams[3] = 0.0f;
    const auto cloudsOff = RhiProceduralSkyPass::SanitizeParams(cloudsOffRaw, true);
    const auto clearPlan = RhiProceduralSkyPass::PlanUpdate(
        cloudsOff, s0, s0, true, true, { false, 0u, 0u });
    return Check(!clearPlan.bakeAtmosphere && clearPlan.updateSky && clearPlan.faceCount == 6u,
                 "disabling clouds must rebuild all 6 sky faces without rebaking atmosphere");
}

} // namespace

int main()
{
    if (!TestColdAndSlicedCloudUpdates() || !TestAtmosphereAndNightStarInvalidation())
    {
        return 1;
    }
    std::printf("ProceduralSkyScheduleTests: ALL PASSED\n");
    return 0;
}
