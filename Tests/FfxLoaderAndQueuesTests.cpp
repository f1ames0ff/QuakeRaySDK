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
#include "FfxSpirvLegalize.h"
#include "FrameGenerationQueuePlan.h"

#include <ffx_upscale.h>

#include <algorithm>
#include <cassert>
#include <cstdint>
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

void TestLinuxLoaderCandidateOrder()
{
    FfxLibrarySearchInputs inputs;
    inputs.environmentDirectory = "/opt/ffx_env";
    inputs.executableDirectory = "/app/bin";
    inputs.moduleDirectory = "/app/lib";
    inputs.windows = false;

    const auto candidates = FfxApiLoader::BuildCandidates(inputs);
    assert(candidates.size() == 24);

    assert(candidates[0].origin == FfxLibraryOrigin::EnvironmentOverride);
    assert(candidates[0].kind == FfxLibraryKind::SignedLoader);
    assert(candidates[0].isSignedLoader);
    assert(NormalizeTestPath(candidates[0].path) == "/opt/ffx_env/libamd_fidelityfx_loader_vk.so");

    assert(candidates[1].kind == FfxLibraryKind::UpscalerProvider);
    assert(!candidates[1].isSignedLoader);
    assert(NormalizeTestPath(candidates[1].path) == "/opt/ffx_env/libamd_fidelityfx_upscaler_vk.so");

    assert(candidates[2].kind == FfxLibraryKind::UpscalerProvider);
    assert(NormalizeTestPath(candidates[2].path) == "/opt/ffx_env/amd_fidelityfx_upscaler_vk.so");

    assert(candidates[3].kind == FfxLibraryKind::MonolithicProvider);
    assert(NormalizeTestPath(candidates[3].path) == "/opt/ffx_env/libamd_fidelityfx_vk.so");

    assert(candidates[4].origin == FfxLibraryOrigin::ExecutableDirectory);
    assert(NormalizeTestPath(candidates[4].path) == "/app/bin/libamd_fidelityfx_loader_vk.so");
    assert(NormalizeTestPath(candidates[5].path) == "/app/bin/ffx/libamd_fidelityfx_loader_vk.so");
    assert(NormalizeTestPath(candidates[6].path) == "/app/bin/libamd_fidelityfx_upscaler_vk.so");
    assert(NormalizeTestPath(candidates[7].path) == "/app/bin/amd_fidelityfx_upscaler_vk.so");
    assert(NormalizeTestPath(candidates[8].path) == "/app/bin/ffx/libamd_fidelityfx_upscaler_vk.so");
    assert(NormalizeTestPath(candidates[9].path) == "/app/bin/ffx/amd_fidelityfx_upscaler_vk.so");
    assert(candidates[10].kind == FfxLibraryKind::MonolithicProvider);
    assert(NormalizeTestPath(candidates[10].path) == "/app/bin/libamd_fidelityfx_vk.so");
    assert(NormalizeTestPath(candidates[11].path) == "/app/bin/ffx/libamd_fidelityfx_vk.so");

    assert(candidates[12].origin == FfxLibraryOrigin::ModuleDirectory);
    assert(candidates[20].origin == FfxLibraryOrigin::SystemSearch);
    assert(candidates[20].kind == FfxLibraryKind::SignedLoader);
    assert(candidates[21].kind == FfxLibraryKind::UpscalerProvider);
    assert(candidates[21].path == "libamd_fidelityfx_upscaler_vk.so");
    assert(candidates[22].kind == FfxLibraryKind::UpscalerProvider);
    assert(candidates[22].path == "amd_fidelityfx_upscaler_vk.so");
    assert(candidates[23].kind == FfxLibraryKind::MonolithicProvider);
    assert(candidates[23].path == "libamd_fidelityfx_vk.so");

    // Deduplication preserves the higher-priority EnvironmentOverride entry when env == exe.
    FfxLibrarySearchInputs dupInputs;
    dupInputs.environmentDirectory = "/app/bin";
    dupInputs.executableDirectory = "/app/bin";
    dupInputs.windows = false;
    const auto dedup = FfxApiLoader::BuildCandidates(dupInputs);
    int matches = 0;
    for (const auto &c : dedup)
    {
        if (NormalizeTestPath(c.path) == "/app/bin/libamd_fidelityfx_upscaler_vk.so")
        {
            assert(c.origin == FfxLibraryOrigin::EnvironmentOverride);
            ++matches;
        }
    }
    assert(matches == 1);
}

struct FakeFfxLibrarySpec
{
    std::string                     path;
    void                           *handle = nullptr;
    bool                            exportsApi = true;
    std::vector<FfxProviderVersion> upscaleVersions;
};

struct FakeFfxRegistry
{
    std::vector<FakeFfxLibrarySpec> specs;
    std::vector<void *>             closedHandles;

    const FakeFfxLibrarySpec *FindByPath(const std::string &path) const
    {
        const std::string norm = NormalizeTestPath(path);
        for (const auto &spec : specs)
        {
            if (NormalizeTestPath(spec.path) == norm)
            {
                return &spec;
            }
        }
        return nullptr;
    }

    const FakeFfxLibrarySpec *FindByHandle(void *handle) const
    {
        for (const auto &spec : specs)
        {
            if (spec.handle == handle)
            {
                return &spec;
            }
        }
        return nullptr;
    }
};

ffxReturnCode_t HandleFakeQuery(const FakeFfxLibrarySpec *spec, ffxContext *context, ffxQueryDescHeader *header)
{
    if (context != nullptr || header == nullptr || spec == nullptr)
    {
        return FFX_API_RETURN_ERROR_PARAMETER;
    }
    if (header->type != FFX_API_QUERY_DESC_TYPE_GET_VERSIONS)
    {
        return FFX_API_RETURN_ERROR_UNKNOWN_DESCTYPE;
    }
    auto *q = reinterpret_cast<ffxQueryDescGetVersions *>(header);
    if (q->createDescType != FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE)
    {
        *q->outputCount = 0;
        return FFX_API_RETURN_OK;
    }
    const uint64_t total = static_cast<uint64_t>(spec->upscaleVersions.size());
    if (q->versionIds == nullptr && q->versionNames == nullptr)
    {
        *q->outputCount = total;
        return FFX_API_RETURN_OK;
    }
    const uint64_t count = std::min(*q->outputCount, total);
    for (uint64_t i = 0; i < count; ++i)
    {
        if (q->versionIds != nullptr)
        {
            q->versionIds[i] = spec->upscaleVersions[i].id;
        }
        if (q->versionNames != nullptr)
        {
            q->versionNames[i] = spec->upscaleVersions[i].name.c_str();
        }
    }
    *q->outputCount = count;
    return FFX_API_RETURN_OK;
}

template <size_t Slot>
struct FakeSlotApi
{
    static inline const FakeFfxLibrarySpec *s_spec = nullptr;

    static ffxReturnCode_t Create(ffxContext *, ffxCreateContextDescHeader *, const ffxAllocationCallbacks *)
    {
        return FFX_API_RETURN_OK;
    }
    static ffxReturnCode_t Destroy(ffxContext *, const ffxAllocationCallbacks *) { return FFX_API_RETURN_OK; }
    static ffxReturnCode_t Configure(ffxContext *, const ffxConfigureDescHeader *) { return FFX_API_RETURN_OK; }
    static ffxReturnCode_t Dispatch(ffxContext *, const ffxDispatchDescHeader *) { return FFX_API_RETURN_OK; }
    static ffxReturnCode_t Query(ffxContext *context, ffxQueryDescHeader *header)
    {
        return HandleFakeQuery(s_spec, context, header);
    }

    static FfxApiFunctions Table()
    {
        FfxApiFunctions fn;
        fn.createContext = &Create;
        fn.destroyContext = &Destroy;
        fn.configure = &Configure;
        fn.query = &Query;
        fn.dispatch = &Dispatch;
        return fn;
    }
};

void *FakeHandle(uintptr_t id)
{
    return reinterpret_cast<void *>(id);
}

bool FakeFileExists(const std::string &path, void *user)
{
    const auto *reg = static_cast<const FakeFfxRegistry *>(user);
    return reg->FindByPath(path) != nullptr;
}

void *FakeOpenLibrary(const std::string &path, std::string &error, void *user)
{
    const auto *reg = static_cast<const FakeFfxRegistry *>(user);
    const FakeFfxLibrarySpec *spec = reg->FindByPath(path);
    if (spec == nullptr)
    {
        error = "not found";
        return nullptr;
    }
    return spec->handle;
}

bool FakeResolveFunctions(void *handle, FfxApiFunctions &out, void *user)
{
    const auto *reg = static_cast<const FakeFfxRegistry *>(user);
    const FakeFfxLibrarySpec *spec = reg->FindByHandle(handle);
    if (spec == nullptr || !spec->exportsApi)
    {
        return false;
    }
    const uintptr_t slot = reinterpret_cast<uintptr_t>(handle);
    if (slot == 1u)
    {
        FakeSlotApi<1>::s_spec = spec;
        out = FakeSlotApi<1>::Table();
        return true;
    }
    if (slot == 2u)
    {
        FakeSlotApi<2>::s_spec = spec;
        out = FakeSlotApi<2>::Table();
        return true;
    }
    if (slot == 3u)
    {
        FakeSlotApi<3>::s_spec = spec;
        out = FakeSlotApi<3>::Table();
        return true;
    }
    FakeSlotApi<4>::s_spec = spec;
    out = FakeSlotApi<4>::Table();
    return true;
}

void FakeCloseLibrary(void *handle, void *user)
{
    auto *reg = static_cast<FakeFfxRegistry *>(user);
    reg->closedHandles.push_back(handle);
}

FfxLibraryOpenCallbacks MakeFakeCallbacks(FakeFfxRegistry &reg)
{
    FfxLibraryOpenCallbacks cb;
    cb.fileExists = &FakeFileExists;
    cb.openLibrary = &FakeOpenLibrary;
    cb.resolveFunctions = &FakeResolveFunctions;
    cb.closeLibrary = &FakeCloseLibrary;
    cb.user = &reg;
    return cb;
}

void TestLinuxMonolithicOnlyLoader()
{
    FfxLibrarySearchInputs inputs;
    inputs.executableDirectory = "/app/bin";
    inputs.windows = false;

    FakeFfxRegistry reg;
    reg.specs.push_back({ "/app/bin/libamd_fidelityfx_vk.so", FakeHandle(1), true, { { 0x314, "3.1.4" } } });
    const auto cb = MakeFakeCallbacks(reg);
    const FfxApiLoader loader = FfxApiLoader::LoadFromCandidatesForTest(
        FfxApiLoader::BuildCandidates(inputs), true, &cb);

    assert(loader.GetLibraries().size() == 1);
    assert(loader.Get() != nullptr);
    assert(loader.GetSecondary() == nullptr);
    assert(!loader.IsSignedLoader());

    const auto versions = FfxApiLoader::QueryProviderVersions(
        loader.GetLibraries(), FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE, nullptr);
    assert(versions.size() == 1);
    assert(versions[0].api == loader.Get());
    assert(SelectFfxMlProviderOnly(versions) == -1);
    assert(SelectFfxProvider(versions, false) == 0);
}

void TestLinuxSplitMlAndMonolithicProviders()
{
    FfxLibrarySearchInputs inputs;
    inputs.executableDirectory = "/app/bin";
    inputs.windows = false;

    FakeFfxRegistry reg;
    // Deliberately reuse the same provider id (0x1) across both .so files to ensure selection binds
    // both id and owning FfxApiFunctions table.
    reg.specs.push_back({ "/app/bin/ffx/amd_fidelityfx_upscaler_vk.so", FakeHandle(1), true, { { 0x1, "4.1.2" } } });
    reg.specs.push_back({ "/app/bin/libamd_fidelityfx_vk.so", FakeHandle(2), true, { { 0x1, "3.1.4" } } });
    const auto cb = MakeFakeCallbacks(reg);
    const FfxApiLoader loader = FfxApiLoader::LoadFromCandidatesForTest(
        FfxApiLoader::BuildCandidates(inputs), true, &cb);

    assert(loader.GetLibraries().size() == 2);
    assert(loader.Get() != nullptr);
    assert(loader.GetSecondary() != nullptr);
    assert(loader.Get() != loader.GetSecondary());
    assert(!loader.IsSignedLoader());
    assert(NormalizeTestPath(loader.GetLibraryPath()) == "/app/bin/ffx/amd_fidelityfx_upscaler_vk.so");

    const auto versions = FfxApiLoader::QueryProviderVersions(
        loader.GetLibraries(), FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE, nullptr);
    assert(versions.size() == 2);
    const int fsr4Idx = SelectFfxMlProviderOnly(versions);
    const int fsr3Idx = SelectFfxProvider(versions, false);
    assert(fsr4Idx == 0 && versions[fsr4Idx].name == "4.1.2" && versions[fsr4Idx].api == loader.Get());
    assert(fsr3Idx == 1 && versions[fsr3Idx].name == "3.1.4" && versions[fsr3Idx].api == loader.GetSecondary());
}

void TestLinuxMonolithicBeforeSystemUpscalerAndSignedLoader()
{
    // Monolithic in exe dir + upscaler in SystemSearch: primary stays upscaler, secondary stays monolithic.
    {
        FfxLibrarySearchInputs inputs;
        inputs.executableDirectory = "/app/bin";
        inputs.windows = false;

        FakeFfxRegistry reg;
        reg.specs.push_back({ "/app/bin/libamd_fidelityfx_vk.so", FakeHandle(1), true, { { 0x314, "3.1.4" } } });
        reg.specs.push_back({ "amd_fidelityfx_upscaler_vk.so", FakeHandle(2), true, { { 0x412, "4.1.2" } } });
        const auto cb = MakeFakeCallbacks(reg);
        const FfxApiLoader loader = FfxApiLoader::LoadFromCandidatesForTest(
            FfxApiLoader::BuildCandidates(inputs), true, &cb);

        assert(loader.GetLibraries().size() == 2);
        assert(loader.GetLibraries()[0].kind == FfxLibraryKind::UpscalerProvider);
        assert(loader.GetLibraries()[1].kind == FfxLibraryKind::MonolithicProvider);
        assert(loader.GetLibraryPath() == "amd_fidelityfx_upscaler_vk.so");
    }

    // Signed loader + standalone upscaler + monolithic: loader satisfies preferred slot, upscaler is skipped.
    {
        FfxLibrarySearchInputs inputs;
        inputs.executableDirectory = "/app/bin";
        inputs.windows = false;

        FakeFfxRegistry reg;
        reg.specs.push_back({ "/app/bin/libamd_fidelityfx_loader_vk.so",
                              FakeHandle(1), true, { { 0x412, "4.1.2" }, { 0x316, "3.1.6" } } });
        reg.specs.push_back({ "/app/bin/libamd_fidelityfx_upscaler_vk.so", FakeHandle(2), true, { { 0x400, "4.0.0" } } });
        reg.specs.push_back({ "/app/bin/libamd_fidelityfx_vk.so", FakeHandle(3), true, { { 0x314, "3.1.4" } } });
        const auto cb = MakeFakeCallbacks(reg);
        const FfxApiLoader loader = FfxApiLoader::LoadFromCandidatesForTest(
            FfxApiLoader::BuildCandidates(inputs), true, &cb);

        assert(loader.GetLibraries().size() == 2);
        assert(loader.IsSignedLoader());
        assert(loader.GetLibraries()[0].kind == FfxLibraryKind::SignedLoader);
        assert(loader.GetLibraries()[1].kind == FfxLibraryKind::MonolithicProvider);

        const auto versions = FfxApiLoader::QueryProviderVersions(
            loader.GetLibraries(), FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE, nullptr);
        const int fsr4Idx = SelectFfxMlProviderOnly(versions);
        const int fsr3Idx = SelectFfxProvider(versions, false);
        assert(fsr4Idx >= 0 && versions[fsr4Idx].name == "4.1.2" && versions[fsr4Idx].api == loader.Get());
        assert(fsr3Idx >= 0 && versions[fsr3Idx].name == "3.1.6" && versions[fsr3Idx].api == loader.Get());
    }
}

void TestLinuxFallbackEdgeCasesAndWindowsSingleLibrary()
{
    // ML upscaler yields 0 versions on an unsupported GPU -> monolithic FSR 3.1 still works.
    {
        FfxLibrarySearchInputs inputs;
        inputs.executableDirectory = "/app/bin";
        inputs.windows = false;

        FakeFfxRegistry reg;
        reg.specs.push_back({ "/app/bin/libamd_fidelityfx_upscaler_vk.so", FakeHandle(1), true, {} });
        reg.specs.push_back({ "/app/bin/libamd_fidelityfx_vk.so", FakeHandle(2), true, { { 0x314, "3.1.4" } } });
        const auto cb = MakeFakeCallbacks(reg);
        const FfxApiLoader loader = FfxApiLoader::LoadFromCandidatesForTest(
            FfxApiLoader::BuildCandidates(inputs), true, &cb);

        const auto versions = FfxApiLoader::QueryProviderVersions(
            loader.GetLibraries(), FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE, nullptr);
        assert(SelectFfxMlProviderOnly(versions) == -1);
        const int fsr3Idx = SelectFfxProvider(versions, false);
        assert(fsr3Idx == 0 && versions[fsr3Idx].api == loader.GetSecondary());
    }

    // Broken .so and symlinked duplicate handle are both closed cleanly and never double-registered.
    {
        FfxLibrarySearchInputs inputs;
        inputs.executableDirectory = "/app/bin";
        inputs.windows = false;

        FakeFfxRegistry reg;
        reg.specs.push_back({ "/app/bin/libamd_fidelityfx_loader_vk.so", FakeHandle(4), false, {} });
        reg.specs.push_back({ "/app/bin/libamd_fidelityfx_upscaler_vk.so", FakeHandle(1), true, { { 0x412, "4.1.2" } } });
        reg.specs.push_back({ "/app/bin/libamd_fidelityfx_vk.so", FakeHandle(1), true, { { 0x412, "4.1.2" } } });
        const auto cb = MakeFakeCallbacks(reg);
        const FfxApiLoader loader = FfxApiLoader::LoadFromCandidatesForTest(
            FfxApiLoader::BuildCandidates(inputs), true, &cb);

        assert(loader.GetLibraries().size() == 1);
        assert(reg.closedHandles.size() == 2);
        assert(reg.closedHandles[0] == FakeHandle(4));
        assert(reg.closedHandles[1] == FakeHandle(1));
    }

    // Windows keeps single-library behavior and stops at amd_fidelityfx_loader_vk.dll.
    {
        FfxLibrarySearchInputs inputs;
        inputs.executableDirectory = "/app/bin";
        inputs.windows = true;

        FakeFfxRegistry reg;
        reg.specs.push_back({ "/app/bin/amd_fidelityfx_loader_vk.dll", FakeHandle(1), true, { { 0x412, "4.1.2" } } });
        reg.specs.push_back({ "/app/bin/amd_fidelityfx_vk.dll", FakeHandle(2), true, { { 0x314, "3.1.4" } } });
        const auto cb = MakeFakeCallbacks(reg);
        const FfxApiLoader loader = FfxApiLoader::LoadFromCandidatesForTest(
            FfxApiLoader::BuildCandidates(inputs), false, &cb);

        assert(loader.GetLibraries().size() == 1);
        assert(loader.GetSecondary() == nullptr);
        assert(loader.IsSignedLoader());
    }
}

void TestMultiProviderLoadingAndSelection()
{
    TestLinuxMonolithicOnlyLoader();
    TestLinuxSplitMlAndMonolithicProviders();
    TestLinuxMonolithicBeforeSystemUpscalerAndSignedLoader();
    TestLinuxFallbackEdgeCasesAndWindowsSingleLibrary();
}

void TestRadvDeviceProcAddrSelection()
{
    assert(!QueryIsMesaRadv(VK_NULL_HANDLE));
    assert(SelectFfxDeviceProcAddr(VK_NULL_HANDLE) == &vkGetDeviceProcAddr);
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
    assert(SelectFfxProvider(onlyFsr3, false) == 1);
    assert(SelectFfxMlProviderOnly(onlyFsr3) == -1);
    assert(SelectFfxMlProviderOnly(both) == 1);

    const std::vector<FfxProviderVersion> onlyFsr4 = {
        { 0x402, "4.0.2" },
        { 0x412, "4.1.2" },
    };
    assert(SelectFfxMlProviderOnly(onlyFsr4) == 1);
    assert(SelectFfxProvider(onlyFsr4, false) == -1);

    assert(HasFfxMlProvider(both));
    assert(!HasFfxMlProvider(onlyFsr3));
    const std::vector<FfxProviderVersion> zeroIdMl = { { 0, "4.1.2" } };
    assert(!HasFfxMlProvider(zeroIdMl));
    assert(SelectFfxMlProviderOnly(zeroIdMl) == -1);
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

void PushInst(std::vector<uint32_t> &words, uint16_t op, std::initializer_list<uint32_t> operands)
{
    const uint32_t wc = static_cast<uint32_t>(1u + operands.size());
    words.push_back((wc << 16) | op);
    words.insert(words.end(), operands.begin(), operands.end());
}

std::vector<std::vector<uint32_t>> DecodeInstructions(const std::vector<uint32_t> &words)
{
    std::vector<std::vector<uint32_t>> insts;
    size_t i = 5u;
    while (i < words.size())
    {
        const uint32_t wc = words[i] >> 16;
        assert(wc > 0u && i + wc <= words.size());
        insts.emplace_back(words.begin() + i, words.begin() + i + wc);
        i += wc;
    }
    assert(i == words.size());
    return insts;
}

std::vector<uint32_t> BuildPass151StyleSpirv()
{
    std::vector<uint32_t> spv = { 0x07230203u, 0x00010500u, 0u, 15u, 0u };
    // IDs: 1=void, 2=fnTy, 3=half, 4=v4half, 5=imgHalf, 6=ptrImgHalf,
    //      7=varImg, 8=fn, 9=lbl, 10=imgVal, 11=coord, 12=texelHalf,
    //      13=ptrCoord, 14=varCoord
    PushInst(spv, 19u, { 1u });
    PushInst(spv, 33u, { 2u, 1u });
    PushInst(spv, 22u, { 3u, 16u });
    PushInst(spv, 23u, { 4u, 3u, 4u });
    PushInst(spv, 25u, { 5u, 3u, 1u, 0u, 0u, 0u, 2u, 2u });
    PushInst(spv, 32u, { 6u, 0u, 5u });
    PushInst(spv, 59u, { 6u, 7u, 0u });
    PushInst(spv, 54u, { 1u, 8u, 0u, 2u });
    PushInst(spv, 248u, { 9u });
    PushInst(spv, 61u, { 5u, 10u, 7u });
    PushInst(spv, 1u, { 4u, 11u });
    PushInst(spv, 1u, { 4u, 12u });
    PushInst(spv, 99u, { 10u, 11u, 12u });
    PushInst(spv, 253u, {});
    PushInst(spv, 56u, {});
    return spv;
}

std::vector<uint32_t> BuildPass152StyleSpirv()
{
    std::vector<uint32_t> spv = { 0x07230203u, 0x00010500u, 0u, 30u, 0u };
    // Colliding %float (id=2) and %half (id=3) sampled images + sampledImg + ptr
    PushInst(spv, 5u, { 12u, 0x74736574u });
    PushInst(spv, 71u, { 14u, 34u, 0u });
    PushInst(spv, 19u, { 1u });
    PushInst(spv, 33u, { 20u, 1u });
    PushInst(spv, 22u, { 2u, 32u });
    PushInst(spv, 22u, { 3u, 16u });
    PushInst(spv, 23u, { 4u, 2u, 4u });
    PushInst(spv, 23u, { 5u, 3u, 4u });
    PushInst(spv, 25u, { 10u, 2u, 1u, 0u, 0u, 0u, 1u, 0u });
    PushInst(spv, 27u, { 11u, 10u });
    PushInst(spv, 25u, { 12u, 3u, 1u, 0u, 0u, 0u, 1u, 0u });
    PushInst(spv, 27u, { 13u, 12u });
    PushInst(spv, 32u, { 14u, 0u, 13u });
    PushInst(spv, 59u, { 14u, 15u, 0u });
    PushInst(spv, 32u, { 16u, 0u, 11u });
    PushInst(spv, 54u, { 1u, 21u, 0u, 20u });
    PushInst(spv, 248u, { 22u });
    PushInst(spv, 61u, { 13u, 23u, 15u });
    PushInst(spv, 1u, { 4u, 24u });
    PushInst(spv, 1u, { 2u, 25u });
    PushInst(spv, 88u, { 5u, 26u, 23u, 24u, 2u, 25u });
    PushInst(spv, 253u, {});
    PushInst(spv, 56u, {});
    return spv;
}

void TestSpirvHalfImageLegalizerInvalidAndNoOp()
{
    std::vector<uint32_t> out;
    assert(!LegalizeHalfSampledImageSpirv(nullptr, 0u, out));
    const std::vector<uint32_t> shortInput = { 0x07230203u, 0u, 0u };
    assert(!LegalizeHalfSampledImageSpirv(shortInput.data(), shortInput.size(), out));
    const std::vector<uint32_t> badMagic = { 0xDEADBEEFu, 0u, 0u, 5u, 0u };
    assert(!LegalizeHalfSampledImageSpirv(badMagic.data(), badMagic.size(), out));

    std::vector<uint32_t> floatOnly = { 0x07230203u, 0x00010500u, 0u, 4u, 0u };
    PushInst(floatOnly, 22u, { 1u, 32u });
    PushInst(floatOnly, 25u, { 2u, 1u, 1u, 0u, 0u, 0u, 2u, 2u });
    assert(!LegalizeHalfSampledImageSpirv(floatOnly.data(), floatOnly.size(), out));
}

void TestSpirvHalfImageLegalizerStorageWrite()
{
    const std::vector<uint32_t> spv = BuildPass151StyleSpirv();
    std::vector<uint32_t> out;
    assert(LegalizeHalfSampledImageSpirv(spv.data(), spv.size(), out));
    assert(out[3] > spv[3]);

    const auto insts = DecodeInstructions(out);
    uint32_t floatId = 0u;
    uint32_t v4floatId = 0u;
    uint32_t patchedImgSampledTy = 0u;
    uint32_t fconvertDstId = 0u;
    uint32_t imageWriteTexel = 0u;

    for (const auto &inst : insts)
    {
        const uint16_t op = static_cast<uint16_t>(inst[0] & 0xFFFFu);
        if (op == 22u && inst[2] == 32u)
        {
            floatId = inst[1];
        }
        else if (op == 23u && inst[2] == floatId && inst[3] == 4u)
        {
            v4floatId = inst[1];
        }
        else if (op == 25u && inst[1] == 5u)
        {
            patchedImgSampledTy = inst[2];
        }
        else if (op == 115u)
        {
            assert(inst[3] == 12u);
            fconvertDstId = inst[2];
        }
        else if (op == 99u)
        {
            imageWriteTexel = inst[3];
        }
    }
    assert(floatId >= 15u);
    assert(v4floatId >= 15u);
    assert(patchedImgSampledTy == floatId);
    assert(fconvertDstId >= 15u);
    assert(imageWriteTexel == fconvertDstId);
}

bool MatchesOpcodeAndOperands(const std::vector<uint32_t> &inst, uint16_t op, uint32_t w1, uint32_t w2)
{
    return (inst[0] & 0xFFFFu) == op && inst.size() >= 3u && inst[1] == w1 && inst[2] == w2;
}

void AssertRemovedIdsDropped(const std::vector<uint32_t> &inst)
{
    assert(!MatchesOpcodeAndOperands(inst, 5u, 12u, inst.size() >= 3u ? inst[2] : 0u));
    assert(!MatchesOpcodeAndOperands(inst, 71u, 14u, inst.size() >= 3u ? inst[2] : 0u));
    assert(!MatchesOpcodeAndOperands(inst, 25u, 12u, inst.size() >= 3u ? inst[2] : 0u));
    assert(!MatchesOpcodeAndOperands(inst, 27u, 13u, inst.size() >= 3u ? inst[2] : 0u));
    assert(!MatchesOpcodeAndOperands(inst, 32u, 14u, inst.size() >= 3u ? inst[2] : 0u));
}

void TestSpirvHalfImageLegalizerSampleDedup()
{
    const std::vector<uint32_t> spv = BuildPass152StyleSpirv();
    std::vector<uint32_t> out;
    assert(LegalizeHalfSampledImageSpirv(spv.data(), spv.size(), out));
    assert(out[3] == spv[3] + 1u);

    const auto insts = DecodeInstructions(out);
    bool hasVar14WithPtr16 = false;
    bool hasLoadWithSampled11 = false;
    uint32_t sampleIdx = 0u;
    uint32_t sampleDstId = 0u;
    uint32_t fconvertIdx = 0u;
    uint32_t idx = 0u;

    for (const auto &inst : insts)
    {
        AssertRemovedIdsDropped(inst);
        const uint16_t op = static_cast<uint16_t>(inst[0] & 0xFFFFu);
        hasVar14WithPtr16 = hasVar14WithPtr16 || MatchesOpcodeAndOperands(inst, 59u, 16u, 15u);
        hasLoadWithSampled11 = hasLoadWithSampled11 || MatchesOpcodeAndOperands(inst, 61u, 11u, 23u);
        if (op == 88u)
        {
            assert(inst[1] == 4u && inst[2] != 26u);
            sampleIdx = idx;
            sampleDstId = inst[2];
        }
        else if (op == 115u)
        {
            assert(inst[1] == 5u && inst[2] == 26u && inst[3] == sampleDstId);
            fconvertIdx = idx;
        }
        idx++;
    }
    assert(hasVar14WithPtr16 && hasLoadWithSampled11 && fconvertIdx == sampleIdx + 1u);
}

void TestSpirvHalfImageLegalizer()
{
    TestSpirvHalfImageLegalizerInvalidAndNoOp();
    TestSpirvHalfImageLegalizerStorageWrite();
    TestSpirvHalfImageLegalizerSampleDedup();
}

std::vector<uint32_t> BuildInt64ImageSpirv(uint32_t sampledFlag, uint32_t formatOp)
{
    std::vector<uint32_t> spv = { 0x07230203u, 0x00010500u, 0u, 20u, 0u };
    // IDs: 1=void, 2=fnTy, 3=uint(32,0), 4=ulong(64,0), 5=ulong_32, 6=v4ulong,
    //      7=imgUlong, 8=ptrImg, 9=varImg, 10=fn, 11=lbl, 12=imgVal, 13=coord, 14=fetchRes
    PushInst(spv, 19u, { 1u });
    PushInst(spv, 33u, { 2u, 1u });
    PushInst(spv, 21u, { 3u, 32u, 0u });
    PushInst(spv, 21u, { 4u, 64u, 0u });
    PushInst(spv, 43u, { 4u, 5u, 32u, 0u });
    PushInst(spv, 23u, { 6u, 4u, 4u });
    PushInst(spv, 25u, { 7u, 4u, 1u, 0u, 0u, 0u, sampledFlag, formatOp });
    PushInst(spv, 32u, { 8u, 0u, 7u });
    PushInst(spv, 59u, { 8u, 9u, 0u });
    PushInst(spv, 54u, { 1u, 10u, 0u, 2u });
    PushInst(spv, 248u, { 11u });
    PushInst(spv, 61u, { 7u, 12u, 9u });
    PushInst(spv, 1u, { 3u, 13u });
    PushInst(spv, 95u, { 6u, 14u, 12u, 13u });
    PushInst(spv, 253u, {});
    PushInst(spv, 56u, {});
    return spv;
}

struct Int64FetchAudit
{
    uint32_t vec4UintId = 0u;
    uint32_t ulong0Id = 0u;
    uint32_t extractCount = 0u;
    uint32_t uconvertCount = 0u;
    bool hasImgUint = false;
    bool hasFetchV4Uint = false;
    bool hasShiftLeft = false;
    bool hasBitwiseOr = false;
    bool hasConstructOrig = false;
};

void AuditInt64DeclAndFetchOp(const std::vector<uint32_t> &inst, Int64FetchAudit &audit)
{
    const uint16_t op = static_cast<uint16_t>(inst[0] & 0xFFFFu);
    if (op == 43u && inst.size() == 5u && inst[1] == 4u && inst[3] == 0u)
    {
        audit.ulong0Id = inst[2];
    }
    else if (op == 25u && inst[1] == 7u && inst[2] == 3u)
    {
        audit.hasImgUint = true;
    }
    else if (op == 95u && inst[1] == audit.vec4UintId && inst[2] != 14u)
    {
        audit.hasFetchV4Uint = true;
    }
}

void AuditInt64PackOp(const std::vector<uint32_t> &inst, Int64FetchAudit &audit)
{
    const uint16_t op = static_cast<uint16_t>(inst[0] & 0xFFFFu);
    if (op == 81u && inst[1] == 3u)
    {
        audit.extractCount++;
    }
    else if (op == 113u && inst[1] == 4u)
    {
        audit.uconvertCount++;
    }
    else if (op == 196u && inst[4] == 5u)
    {
        audit.hasShiftLeft = true;
    }
    else if (op == 197u && inst[1] == 4u)
    {
        audit.hasBitwiseOr = true;
    }
    else if (op == 80u && inst[1] == 6u && inst[2] == 14u)
    {
        audit.hasConstructOrig = true;
    }
}

void AssertInt64FetchSequence(const std::vector<std::vector<uint32_t>> &insts, uint32_t vec4UintId)
{
    Int64FetchAudit audit;
    audit.vec4UintId = vec4UintId;
    for (const auto &inst : insts)
    {
        AuditInt64DeclAndFetchOp(inst, audit);
        AuditInt64PackOp(inst, audit);
    }
    assert(audit.ulong0Id >= 20u);
    assert(audit.hasImgUint);
    assert(audit.hasFetchV4Uint);
    assert(audit.extractCount == 2u);
    assert(audit.uconvertCount == 2u);
    assert(audit.hasShiftLeft);
    assert(audit.hasBitwiseOr);
    assert(audit.hasConstructOrig);
}

void TestSpirvInt64SampledImageLegalizer()
{
    const std::vector<uint32_t> storageImgSpv = BuildInt64ImageSpirv(2u, 40u);
    std::vector<uint32_t> out;
    assert(!LegalizeInt64SampledImageSpirv(storageImgSpv.data(), storageImgSpv.size(), out));
    assert(!LegalizeFfxSpirvForRadv(storageImgSpv.data(), storageImgSpv.size(), out));

    const std::vector<uint32_t> sampledImgSpv = BuildInt64ImageSpirv(1u, 0u);
    assert(LegalizeInt64SampledImageSpirv(sampledImgSpv.data(), sampledImgSpv.size(), out));
    assert(out[3] > sampledImgSpv[3]);

    const auto insts = DecodeInstructions(out);
    uint32_t vec4UintId = 0u;
    for (const auto &inst : insts)
    {
        if ((inst[0] & 0xFFFFu) == 23u && inst[2] == 3u && inst[3] == 4u)
        {
            vec4UintId = inst[1];
        }
    }
    assert(vec4UintId >= 20u);
    AssertInt64FetchSequence(insts, vec4UintId);

    const std::vector<uint32_t> halfSpv = BuildPass151StyleSpirv();
    assert(LegalizeFfxSpirvForRadv(halfSpv.data(), halfSpv.size(), out));
    assert(LegalizeFfxSpirvForRadv(sampledImgSpv.data(), sampledImgSpv.size(), out));
}

}

int main()
{
    TestLoaderCandidateOrder();
    TestLinuxLoaderCandidateOrder();
    TestMultiProviderLoadingAndSelection();
    TestRadvDeviceProcAddrSelection();
    TestProviderSelection();
    TestQueuePlanning();
    TestSpirvHalfImageLegalizer();
    TestSpirvInt64SampledImageLegalizer();
    std::cout << "qray_ffx_loader_tests: PASS\n";
    return 0;
}
