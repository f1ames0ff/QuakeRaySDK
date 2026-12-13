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

#include "FfxApiLoader.h"
#include "FfxProviderSelection.h"
#include "FrameGenerationQueuePlan.h"

#include <algorithm>
#include <cassert>
#include <iostream>
#include <string>
#include <vector>

using namespace qray;
using namespace qray::FidelityFX;

namespace
{

std::string NormalizeTestPath(std::string path)
{
    std::replace(path.begin(), path.end(), '\\', '/');
    return path;
}

void TestLoaderCandidateOrder()
{
    FfxLibrarySearchInputs inputs;
    inputs.environmentDirectory = "/opt/ffx_env";
    inputs.executableDirectory = "/app/bin";
    inputs.moduleDirectory = "/app/lib";
    inputs.windows = true;

    const auto candidates = FfxApiLoader::BuildCandidates(inputs);
    assert(candidates.size() >= 8);
    assert(candidates[0].origin == FfxLibraryOrigin::EnvironmentOverride);
    assert(candidates[0].isSignedLoader);
    assert(candidates[0].path.find("amd_fidelityfx_loader_vk.dll") != std::string::npos);

    assert(candidates[1].origin == FfxLibraryOrigin::EnvironmentOverride);
    assert(!candidates[1].isSignedLoader);
    assert(candidates[1].path.find("amd_fidelityfx_vk.dll") != std::string::npos);

    assert(candidates[2].origin == FfxLibraryOrigin::ExecutableDirectory);
    assert(candidates[2].isSignedLoader);
    assert(candidates[3].origin == FfxLibraryOrigin::ExecutableDirectory);
    assert(candidates[3].isSignedLoader);
    assert(NormalizeTestPath(candidates[3].path) == "/app/bin/ffx/amd_fidelityfx_loader_vk.dll");
    assert(candidates[4].origin == FfxLibraryOrigin::ExecutableDirectory);
    assert(!candidates[4].isSignedLoader);
    assert(NormalizeTestPath(candidates[4].path) == "/app/bin/amd_fidelityfx_vk.dll");
    assert(candidates.back().origin == FfxLibraryOrigin::SystemSearch);
}

void TestProviderSelection()
{
    const std::vector<FfxProviderVersion> both = {
        { 0x316, "3.1.6" },
        { 0x412, "4.1.2" },
        { 0x402, "4.0.2" },
    };

    const int mlIdx = SelectFfxProvider(both, true);
    assert(mlIdx == 1);
    assert(GetFfxProviderFamily(both[mlIdx].name) == FfxProviderFamily::MachineLearning);

    const int fsr3Idx = SelectFfxProvider(both, false);
    assert(fsr3Idx == 0);
    assert(GetFfxProviderFamily(both[fsr3Idx].name) == FfxProviderFamily::Analytical);

    const std::vector<FfxProviderVersion> onlyFsr3 = {
        { 0x314, "3.1.4" },
        { 0x316, "3.1.6" },
    };
    assert(SelectFfxProvider(onlyFsr3, true) == 1);
    assert(SelectFfxAnalyticalFallback(onlyFsr3) == 1);

    assert(HasFfxMlProvider(both));
    assert(!HasFfxMlProvider(onlyFsr3));
    const std::vector<FfxProviderVersion> zeroIdMl = { { 0, "4.1.2" } };
    assert(!HasFfxMlProvider(zeroIdMl));
}

void TestQueuePlanning()
{
    // AMD RDNA profile: 1 graphics+present queue, 4 compute+present queues.
    {
        const std::vector<QueueFamilyCaps> rdna = {
            { VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT, 1, true },
            { VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT, 4, true },
        };
        const std::vector<QueueSlot> reserved = { { 0, 0 }, { 1, 0 } };
        const FrameGenerationQueuePlan plan = PlanFrameGenerationQueues(rdna, reserved);
        assert(plan.IsValid());
        assert(!plan.composeOnPresentQueue);
        assert(!(plan.present == plan.asyncCompute));
        assert(!(plan.present == plan.imageAcquire));
        assert(!(plan.asyncCompute == plan.imageAcquire));
    }

    // Single-queue GPU: FG cannot be offered, must return invalid plan cleanly.
    {
        const std::vector<QueueFamilyCaps> single = {
            { VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT, 1, true },
        };
        const std::vector<QueueSlot> reserved = { { 0, 0 } };
        const FrameGenerationQueuePlan plan = PlanFrameGenerationQueues(single, reserved);
        assert(!plan.IsValid());
    }
}

}

int main()
{
    TestLoaderCandidateOrder();
    TestProviderSelection();
    TestQueuePlanning();
    std::cout << "qray_ffx_loader_tests: PASS\n";
    return 0;
}
