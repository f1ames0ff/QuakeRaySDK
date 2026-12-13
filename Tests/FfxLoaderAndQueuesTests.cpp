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
    TestProviderSelection();
    TestQueuePlanning();
    TestSpirvHalfImageLegalizer();
    TestSpirvInt64SampledImageLegalizer();
    std::cout << "qray_ffx_loader_tests: PASS\n";
    return 0;
}
