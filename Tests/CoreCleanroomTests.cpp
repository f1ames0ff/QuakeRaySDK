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

#include "Common.h"
#include "FrameState.h"
#include "HaltonSequence.h"
#include "RHI/RhiShadowMapPass.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <type_traits>

namespace
{

void Require(bool cond, const std::string &message)
{
    if (!cond)
    {
        throw std::runtime_error(message);
    }
}

template <typename Handle>
Handle MakeSentinelHandle(std::uintptr_t value)
{
    if constexpr (std::is_pointer_v<Handle>)
    {
        return reinterpret_cast<Handle>(value);
    }
    else
    {
        return static_cast<Handle>(value);
    }
}

void TestHaltonSequence()
{
    constexpr std::array<std::array<float, 2>, 6> kExpectedFirstSix = {{
        {0.5f - 0.5f, 1.0f / 3.0f - 0.5f},
        {0.25f - 0.5f, 2.0f / 3.0f - 0.5f},
        {0.75f - 0.5f, 1.0f / 9.0f - 0.5f},
        {0.125f - 0.5f, 4.0f / 9.0f - 0.5f},
        {0.625f - 0.5f, 7.0f / 9.0f - 0.5f},
        {0.375f - 0.5f, 2.0f / 9.0f - 0.5f},
    }};

    for (uint32_t i = 0; i < kExpectedFirstSix.size(); ++i)
    {
        const QrFloat2D sample = qray::HaltonSequence::GetJitter_Halton23(i);
        Require(std::fabs(sample.data[0] - kExpectedFirstSix[i][0]) < 1e-6f,
                "Halton X mismatch at index " + std::to_string(i));
        Require(std::fabs(sample.data[1] - kExpectedFirstSix[i][1]) < 1e-6f,
                "Halton Y mismatch at index " + std::to_string(i));
    }

    std::array<QrFloat2D, 128> period{};
    for (uint32_t i = 0; i < 128u; ++i)
    {
        const QrFloat2D s = qray::HaltonSequence::GetJitter_Halton23(i);
        Require(s.data[0] >= -0.5f && s.data[0] < 0.5f, "Halton X out of [-0.5, 0.5)");
        Require(s.data[1] >= -0.5f && s.data[1] < 0.5f, "Halton Y out of [-0.5, 0.5)");

        const QrFloat2D wrap1 = qray::HaltonSequence::GetJitter_Halton23(i + 128u);
        const QrFloat2D wrap7 = qray::HaltonSequence::GetJitter_Halton23(i + 128u * 7u);
        Require(s.data[0] == wrap1.data[0] && s.data[1] == wrap1.data[1], "Halton period wrap (1x) failed");
        Require(s.data[0] == wrap7.data[0] && s.data[1] == wrap7.data[1], "Halton period wrap (7x) failed");
        period[i] = s;
    }

    for (uint32_t a = 0; a < 128u; ++a)
    {
        for (uint32_t b = a + 1u; b < 128u; ++b)
        {
            const bool distinct = std::fabs(period[a].data[0] - period[b].data[0]) > 1e-6f ||
                                  std::fabs(period[a].data[1] - period[b].data[1]) > 1e-6f;
            Require(distinct, "Duplicate Halton sample within 128-phase period");
        }
    }
}

void TestFrameState()
{
    qray::FrameState state;
    Require(state.GetFrameIndex() == qray::MAX_FRAMES_IN_FLIGHT - 1u,
            "FrameState must initialize on MAX_FRAMES_IN_FLIGHT - 1");
    Require(!state.WasFrameStarted(), "FrameState must start outside a frame");

    for (uint32_t slot = 0; slot < qray::MAX_FRAMES_IN_FLIGHT; ++slot)
    {
        const uint32_t expectedPrev = (slot + qray::MAX_FRAMES_IN_FLIGHT - 1u) % qray::MAX_FRAMES_IN_FLIGHT;
        Require(qray::FrameState::GetPrevFrameIndex(slot) == expectedPrev, "GetPrevFrameIndex mismatch");
        Require(state.GetPreFrameCmdAndRemove(slot) == VK_NULL_HANDLE, "PreFrame cmd should start null");
    }

    for (uint32_t step = 0; step < qray::MAX_FRAMES_IN_FLIGHT * 2u; ++step)
    {
        const uint32_t expectedSlot = step % qray::MAX_FRAMES_IN_FLIGHT;
        const uint32_t nextSlot = state.IncrementFrameIndexAndGet();
        Require(nextSlot == expectedSlot && state.GetFrameIndex() == expectedSlot,
                "IncrementFrameIndexAndGet wrap mismatch");
    }

    const auto sentinelCmd = MakeSentinelHandle<VkCommandBuffer>(0x1010u);
    const auto sentinelSem = MakeSentinelHandle<VkSemaphore>(0x2020u);

    state.OnBeginFrame(sentinelCmd);
    Require(state.WasFrameStarted(), "WasFrameStarted should be true after OnBeginFrame");
    Require(state.GetCmdBuffer() == sentinelCmd, "GetCmdBuffer mismatch");
    Require(state.GetCmdBufferForMaterials(nullptr) == sentinelCmd,
            "GetCmdBufferForMaterials should return active primary cmd");
    Require(state.GetInFrameMaterialCmdAndRemove() == VK_NULL_HANDLE,
            "In-frame material cmd should remain null");

    state.SetSemaphore(sentinelSem, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    VkPipelineStageFlags waitStage = 0;
    Require(state.GetSemaphoreForWaitAndRemove(&waitStage) == sentinelSem, "First semaphore take mismatch");
    Require(waitStage == VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, "Semaphore wait stage mismatch");
    Require(state.GetSemaphoreForWaitAndRemove(&waitStage) == VK_NULL_HANDLE,
            "Second semaphore take must return null");
    Require(state.GetSemaphoreForWaitAndRemove(nullptr) == VK_NULL_HANDLE,
            "Null outWaitStage must be handled safely");

    state.OnEndFrame();
    Require(!state.WasFrameStarted(), "WasFrameStarted should be false after OnEndFrame");
}

void TestCommonDebugHooks()
{
    const float labelColor[4] = {0.25f, 0.5f, 0.75f, 1.0f};
    qray::AddDebugName(VK_NULL_HANDLE, 1u, VK_OBJECT_TYPE_BUFFER, "cleanroom");
    qray::AddDebugName(VK_NULL_HANDLE, 1u, VK_OBJECT_TYPE_BUFFER, nullptr);
    qray::BeginCmdLabel(VK_NULL_HANDLE, "cleanroom-pass", labelColor);
    qray::BeginCmdLabel(VK_NULL_HANDLE, nullptr, nullptr);
    qray::EndCmdLabel(VK_NULL_HANDLE);
}

void VerifyOrthoProjection(const float sunDir[3], const float aabbMin[3], const float aabbMax[3])
{
    qray::RhiShadowMapPass pass;
    qray::RhiShadowMapPass::RenderInputs inputs = {};
    inputs.sunDirection = sunDir;
    inputs.aabbMin = aabbMin;
    inputs.aabbMax = aabbMax;

    float vp[16] = {};
    float depthScale = -1.0f;
    const bool rendered = pass.Render(nullptr, inputs, vp, &depthScale);
    Require(!rendered, "Empty collectors must return false from Render");
    Require(depthScale > 0.0f && std::isfinite(depthScale), "depthScale must be positive and finite");
    Require(pass.GetDepthScale() == depthScale, "Cached depthScale mismatch");

    for (int i = 0; i < 16; ++i)
    {
        Require(std::isfinite(vp[i]), "Matrix contains non-finite value");
        Require(pass.GetViewProjection()[i] == vp[i], "Cached viewProjection mismatch");
    }

    float minZ = 1e9f;
    float maxZ = -1e9f;
    for (int corner = 0; corner < 8; ++corner)
    {
        const float px = (corner & 1) ? aabbMax[0] : aabbMin[0];
        const float py = (corner & 2) ? aabbMax[1] : aabbMin[1];
        const float pz = (corner & 4) ? aabbMax[2] : aabbMin[2];

        const float cx = vp[0] * px + vp[4] * py + vp[8] * pz + vp[12];
        const float cy = vp[1] * px + vp[5] * py + vp[9] * pz + vp[13];
        const float cz = vp[2] * px + vp[6] * py + vp[10] * pz + vp[14];
        const float cw = vp[3] * px + vp[7] * py + vp[11] * pz + vp[15];

        Require(std::fabs(cw - 1.0f) < 1e-5f, "Expected orthographic w == 1");
        Require(cx >= -1.0005f && cx <= 1.0005f, "Projected corner X outside [-1, 1]");
        Require(cy >= -1.0005f && cy <= 1.0005f, "Projected corner Y outside [-1, 1]");
        Require(cz >= -0.0005f && cz <= 1.0005f, "Projected corner Z outside [0, 1]");
        minZ = std::min(minZ, cz);
        maxZ = std::max(maxZ, cz);
    }

    Require(minZ <= 0.001f && maxZ >= 0.999f, "Depth range should tightly cover [0, 1]");
}

void TestShadowMapOrthoMath()
{
    qray::RhiShadowMapPass pass;
    Require(!pass.IsCreated(), "Uncreated pass must report IsCreated() == false");
    Require(pass.GetTexture() == nullptr && pass.GetSampler() == nullptr,
            "Uncreated pass must return null texture/sampler");

    const float aabbMin[3] = {-120.0f, -40.0f, -10.0f};
    const float aabbMax[3] = {80.0f, 160.0f, 90.0f};
    const std::array<std::array<float, 3>, 4> sunDirs = {{
        {-0.3f, 0.5f, -0.8f},
        {0.0f, 0.0f, 1.0f},
        {0.0f, 0.0f, -1.0f},
        {0.0f, 0.0f, -0.5f},
    }};

    for (const auto &dir : sunDirs)
    {
        VerifyOrthoProjection(dir.data(), aabbMin, aabbMax);
    }

    const float pointAabb[3] = {5.0f, -3.0f, 2.0f};
    qray::RhiShadowMapPass::RenderInputs degenerate = {};
    degenerate.sunDirection = sunDirs[0].data();
    degenerate.aabbMin = pointAabb;
    degenerate.aabbMax = pointAabb;

    float vp[16] = {};
    float depthScale = -1.0f;
    Require(!pass.Render(nullptr, degenerate, vp, &depthScale), "Degenerate empty Render should return false");
    Require(depthScale == 0.0f, "Degenerate point AABB should give depthScale == 0");
    for (float v : vp)
    {
        Require(std::isfinite(v), "Degenerate AABB produced non-finite matrix value");
    }
}

} // namespace

int main()
{
    try
    {
        TestHaltonSequence();
        TestFrameState();
        TestCommonDebugHooks();
        TestShadowMapOrthoMath();
        std::puts("CoreCleanroomTests: all checks passed");
        return 0;
    }
    catch (const std::exception &ex)
    {
        std::fprintf(stderr, "CoreCleanroomTests FAILED: %s\n", ex.what());
        return 1;
    }
}
