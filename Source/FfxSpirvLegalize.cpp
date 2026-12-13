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

#include "FfxSpirvLegalize.h"

#include <algorithm>
#include <array>
#include <map>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace qray
{
namespace FidelityFX
{

namespace
{

constexpr uint32_t kSpirvMagic = 0x07230203u;
constexpr size_t   kHeaderWords = 5u;

constexpr uint16_t kOpUndef = 1u;
constexpr uint16_t kOpName = 5u;
constexpr uint16_t kOpMemberName = 6u;
constexpr uint16_t kOpTypeVoid = 19u;
constexpr uint16_t kOpTypeFloat = 22u;
constexpr uint16_t kOpTypeVector = 23u;
constexpr uint16_t kOpTypeImage = 25u;
constexpr uint16_t kOpTypeSampledImage = 27u;
constexpr uint16_t kOpTypeArray = 28u;
constexpr uint16_t kOpTypeRuntimeArray = 29u;
constexpr uint16_t kOpTypeStruct = 30u;
constexpr uint16_t kOpTypePointer = 32u;
constexpr uint16_t kOpTypeFunction = 33u;
constexpr uint16_t kOpTypeForwardPointer = 39u;
constexpr uint16_t kOpConstantNull = 46u;
constexpr uint16_t kOpFunction = 54u;
constexpr uint16_t kOpFunctionParameter = 55u;
constexpr uint16_t kOpFunctionCall = 57u;
constexpr uint16_t kOpVariable = 59u;
constexpr uint16_t kOpLoad = 61u;
constexpr uint16_t kOpAccessChain = 65u;
constexpr uint16_t kOpInBoundsAccessChain = 66u;
constexpr uint16_t kOpDecorate = 71u;
constexpr uint16_t kOpMemberDecorate = 72u;
constexpr uint16_t kOpCopyObject = 83u;
constexpr uint16_t kOpSampledImage = 86u;
constexpr uint16_t kOpImageSampleImplicitLod = 87u;
constexpr uint16_t kOpImageRead = 98u;
constexpr uint16_t kOpImageWrite = 99u;
constexpr uint16_t kOpImage = 100u;
constexpr uint16_t kOpFConvert = 115u;
constexpr uint16_t kOpSelect = 169u;
constexpr uint16_t kOpPhi = 245u;
constexpr uint16_t kOpDecorateId = 332u;
constexpr uint16_t kOpDecorateString = 5632u;
constexpr uint16_t kOpMemberDecorateString = 5633u;

struct SpirvScan
{
    uint32_t halfScalarId = 0u;
    uint32_t floatScalarId = 0u;
    bool     insertFloatScalar = false;

    std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> rawVectors;
    std::map<uint32_t, uint32_t> vecFloat;
    std::unordered_map<uint32_t, uint32_t> vecHalf;

    std::map<std::vector<uint32_t>, uint32_t> imgSignatures;
    std::vector<std::pair<uint32_t, std::vector<uint32_t>>> halfImages;
    std::unordered_map<uint32_t, uint32_t> sampledImgByImg;
    std::vector<std::pair<uint32_t, uint32_t>> sampledImgDecls;
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> ptrSignatures;
    std::vector<std::tuple<uint32_t, uint32_t, uint32_t>> ptrDecls;

    std::unordered_map<uint32_t, uint32_t> valueType;
    std::set<uint32_t> needFloatVecCounts;

    std::unordered_map<uint32_t, uint32_t> remap;
    std::unordered_set<uint32_t> removedIds;
    std::unordered_set<uint32_t> halfImgIds;
};

struct EmitState
{
    uint32_t              origBound = 0u;
    uint32_t              bound = 0u;
    bool                  emittedFloatTypes = false;
    std::vector<uint32_t> outWords;
};

template <size_t N>
bool ContainsOp(const std::array<uint16_t, N> &ops, uint16_t op)
{
    return std::find(ops.begin(), ops.end(), op) != ops.end();
}

bool IsImageReadOrSampleOp(uint16_t op)
{
    return op >= kOpImageSampleImplicitLod && op <= kOpImageRead;
}

bool HasTypedResultAtWord1And2(uint16_t op)
{
    if (op >= kOpTypeVoid && op <= kOpTypeForwardPointer)
    {
        return false;
    }
    static constexpr std::array<uint16_t, 33> kNonTypedOps = {
        3u, 4u, kOpName, kOpMemberName, 7u, 8u, 10u, 11u, 14u, 15u, 16u, 17u,
        56u, 62u, kOpDecorate, kOpMemberDecorate, 73u, 74u, 75u, kOpImageWrite,
        246u, 247u, 248u, 249u, 250u, 251u, 252u, 253u, 254u, 255u,
        kOpDecorateId, kOpDecorateString, kOpMemberDecorateString
    };
    return !ContainsOp(kNonTypedOps, op);
}

void RecordScanInstruction(const uint32_t *inst, uint32_t wc, uint16_t op, SpirvScan &scan)
{
    if (op == kOpTypeFloat && wc == 3u)
    {
        if (inst[2] == 16u && scan.halfScalarId == 0u)
        {
            scan.halfScalarId = inst[1];
        }
        else if (inst[2] == 32u && scan.floatScalarId == 0u)
        {
            scan.floatScalarId = inst[1];
        }
    }
    else if (op == kOpTypeVector && wc == 4u)
    {
        scan.rawVectors[inst[1]] = { inst[2], inst[3] };
    }
    else if (op == kOpTypeImage && wc >= 9u)
    {
        std::vector<uint32_t> sig(inst + 2, inst + wc);
        scan.imgSignatures[sig] = inst[1];
        if (scan.halfScalarId != 0u && inst[2] == scan.halfScalarId)
        {
            scan.halfImages.emplace_back(inst[1], std::vector<uint32_t>(inst + 3, inst + wc));
            scan.halfImgIds.insert(inst[1]);
        }
    }
    else if (op == kOpTypeSampledImage && wc == 3u)
    {
        scan.sampledImgByImg[inst[2]] = inst[1];
        scan.sampledImgDecls.emplace_back(inst[1], inst[2]);
    }
    else if (op == kOpTypePointer && wc == 4u)
    {
        scan.ptrSignatures[{ inst[2], inst[3] }] = inst[1];
        scan.ptrDecls.emplace_back(inst[1], inst[2], inst[3]);
    }

    if (wc >= 3u && HasTypedResultAtWord1And2(op))
    {
        scan.valueType[inst[2]] = inst[1];
    }
}

void ResolveVectorTypes(SpirvScan &scan)
{
    for (const auto &entry : scan.rawVectors)
    {
        const uint32_t comp = entry.second.first;
        if (comp == scan.floatScalarId)
        {
            scan.vecFloat[entry.second.second] = entry.first;
        }
        else if (comp == scan.halfScalarId)
        {
            scan.vecHalf[entry.first] = entry.second.second;
        }
    }
}

bool ScanSpirvModule(const uint32_t *words, size_t wordCount, SpirvScan &scan)
{
    if (words == nullptr || wordCount < kHeaderWords || words[0] != kSpirvMagic)
    {
        return false;
    }

    size_t i = kHeaderWords;
    while (i < wordCount)
    {
        const uint32_t wc = words[i] >> 16;
        const uint16_t op = static_cast<uint16_t>(words[i] & 0xFFFFu);
        if (wc == 0u || i + wc > wordCount)
        {
            return false;
        }
        RecordScanInstruction(words + i, wc, op, scan);
        i += wc;
    }

    if (scan.halfImages.empty())
    {
        return false;
    }

    ResolveVectorTypes(scan);
    return true;
}

uint32_t RemapId(const SpirvScan &scan, uint32_t id)
{
    const auto it = scan.remap.find(id);
    return it != scan.remap.end() ? it->second : id;
}

bool DeduplicateSampledImages(SpirvScan &scan)
{
    bool changed = false;
    for (const auto &decl : scan.sampledImgDecls)
    {
        const uint32_t tid = decl.first;
        if (scan.remap.count(tid) != 0u)
        {
            continue;
        }
        const uint32_t mappedImg = RemapId(scan, decl.second);
        if (mappedImg == decl.second)
        {
            continue;
        }
        const auto existing = scan.sampledImgByImg.find(mappedImg);
        if (existing != scan.sampledImgByImg.end() && existing->second != tid)
        {
            scan.remap[tid] = existing->second;
            scan.removedIds.insert(tid);
            changed = true;
        }
    }
    return changed;
}

bool DeduplicatePointers(SpirvScan &scan)
{
    bool changed = false;
    for (const auto &decl : scan.ptrDecls)
    {
        const uint32_t tid = std::get<0>(decl);
        if (scan.remap.count(tid) != 0u)
        {
            continue;
        }
        const uint32_t mappedPt = RemapId(scan, std::get<2>(decl));
        if (mappedPt == std::get<2>(decl))
        {
            continue;
        }
        const auto existing = scan.ptrSignatures.find({ std::get<1>(decl), mappedPt });
        if (existing != scan.ptrSignatures.end() && existing->second != tid)
        {
            scan.remap[tid] = existing->second;
            scan.removedIds.insert(tid);
            changed = true;
        }
    }
    return changed;
}

void RecordNeededFloatVectorCount(const SpirvScan &scan, uint32_t typeId, std::set<uint32_t> &outCounts)
{
    const auto vhIt = scan.vecHalf.find(typeId);
    if (vhIt != scan.vecHalf.end())
    {
        outCounts.insert(vhIt->second);
    }
}

void PrepareRemapAndFloatVectors(const uint32_t *words, size_t wordCount, SpirvScan &scan, uint32_t &bound)
{
    if (scan.floatScalarId == 0u)
    {
        scan.floatScalarId = bound++;
        scan.insertFloatScalar = true;
    }

    for (const auto &entry : scan.halfImages)
    {
        std::vector<uint32_t> targetSig;
        targetSig.reserve(1u + entry.second.size());
        targetSig.push_back(scan.floatScalarId);
        targetSig.insert(targetSig.end(), entry.second.begin(), entry.second.end());

        const auto existing = scan.imgSignatures.find(targetSig);
        if (existing != scan.imgSignatures.end())
        {
            scan.remap[entry.first] = existing->second;
            scan.removedIds.insert(entry.first);
        }
    }

    while (DeduplicateSampledImages(scan) || DeduplicatePointers(scan))
    {
    }

    size_t i = kHeaderWords;
    while (i < wordCount)
    {
        const uint32_t wc = words[i] >> 16;
        const uint16_t op = static_cast<uint16_t>(words[i] & 0xFFFFu);
        if (op == kOpImageWrite && wc >= 4u)
        {
            const auto vtIt = scan.valueType.find(words[i + 3]);
            if (vtIt != scan.valueType.end())
            {
                RecordNeededFloatVectorCount(scan, vtIt->second, scan.needFloatVecCounts);
            }
        }
        else if (IsImageReadOrSampleOp(op) && wc >= 4u)
        {
            RecordNeededFloatVectorCount(scan, words[i + 1], scan.needFloatVecCounts);
        }
        i += wc;
    }

    for (const uint32_t count : scan.needFloatVecCounts)
    {
        if (scan.vecFloat.count(count) == 0u)
        {
            scan.vecFloat[count] = bound++;
        }
    }
}

uint32_t ResolveFloatEquivalentType(const SpirvScan &scan, uint32_t halfOrVecHalfId)
{
    if (halfOrVecHalfId == scan.halfScalarId)
    {
        return scan.floatScalarId;
    }
    const auto vhIt = scan.vecHalf.find(halfOrVecHalfId);
    if (vhIt == scan.vecHalf.end())
    {
        return 0u;
    }
    const auto vfIt = scan.vecFloat.find(vhIt->second);
    return vfIt != scan.vecFloat.end() ? vfIt->second : 0u;
}

bool ShouldDropRemovedDecl(const SpirvScan &scan, uint16_t op, const uint32_t *inst, uint32_t wc)
{
    if (wc < 2u || scan.removedIds.count(inst[1]) == 0u)
    {
        return false;
    }
    static constexpr std::array<uint16_t, 10> kRemovableDeclOps = {
        kOpName, kOpMemberName, kOpDecorate, kOpMemberDecorate, kOpDecorateId,
        kOpDecorateString, kOpMemberDecorateString, kOpTypeImage, kOpTypeSampledImage, kOpTypePointer
    };
    return ContainsOp(kRemovableDeclOps, op);
}

void RemapAllowedTypeOperands(const SpirvScan &scan, uint16_t op, std::vector<uint32_t> &inst)
{
    const uint32_t wc = static_cast<uint32_t>(inst.size());
    if ((op == kOpTypeArray || op == kOpTypeRuntimeArray) && wc >= 3u)
    {
        inst[2] = RemapId(scan, inst[2]);
        return;
    }
    if ((op == kOpTypeStruct || op == kOpTypeFunction) && wc >= 3u)
    {
        for (uint32_t k = 2u; k < wc; ++k)
        {
            inst[k] = RemapId(scan, inst[k]);
        }
        return;
    }
    if (op == kOpTypeForwardPointer && wc >= 2u)
    {
        inst[1] = RemapId(scan, inst[1]);
        return;
    }
    static constexpr std::array<uint16_t, 14> kWord1TypeOps = {
        kOpUndef, kOpConstantNull, kOpFunction, kOpFunctionParameter, kOpFunctionCall,
        kOpVariable, kOpLoad, kOpAccessChain, kOpInBoundsAccessChain, kOpCopyObject,
        kOpSampledImage, kOpImage, kOpSelect, kOpPhi
    };
    if (wc >= 3u && ContainsOp(kWord1TypeOps, op))
    {
        inst[1] = RemapId(scan, inst[1]);
    }
}

void EmitSynthesizedFloatTypes(const SpirvScan &scan, EmitState &state)
{
    if (scan.insertFloatScalar)
    {
        state.outWords.push_back((3u << 16) | kOpTypeFloat);
        state.outWords.push_back(scan.floatScalarId);
        state.outWords.push_back(32u);
    }
    for (const auto &entry : scan.vecFloat)
    {
        if (entry.second >= state.origBound)
        {
            state.outWords.push_back((4u << 16) | kOpTypeVector);
            state.outWords.push_back(entry.second);
            state.outWords.push_back(scan.floatScalarId);
            state.outWords.push_back(entry.first);
        }
    }
}

void AppendFConvert(std::vector<uint32_t> &outWords, uint32_t dstType, uint32_t dstId, uint32_t srcId)
{
    outWords.push_back((4u << 16) | kOpFConvert);
    outWords.push_back(dstType);
    outWords.push_back(dstId);
    outWords.push_back(srcId);
}

bool TryEmitPatchedTypeOrImageOp(const SpirvScan &scan,
                                 uint16_t op,
                                 std::vector<uint32_t> &inst,
                                 EmitState &state)
{
    const uint32_t wc = static_cast<uint32_t>(inst.size());
    if (op == kOpTypeImage && wc >= 9u && scan.halfImgIds.count(inst[1]) != 0u)
    {
        inst[2] = scan.floatScalarId;
        state.outWords.insert(state.outWords.end(), inst.begin(), inst.end());
        return true;
    }
    if (op == kOpTypeSampledImage && wc == 3u)
    {
        inst[2] = RemapId(scan, inst[2]);
        state.outWords.insert(state.outWords.end(), inst.begin(), inst.end());
        return true;
    }
    if (op == kOpTypePointer && wc == 4u)
    {
        inst[3] = RemapId(scan, inst[3]);
        state.outWords.insert(state.outWords.end(), inst.begin(), inst.end());
        return true;
    }
    if (op == kOpImageWrite && wc >= 4u)
    {
        const auto vtIt = scan.valueType.find(inst[3]);
        const uint32_t floatEq = vtIt != scan.valueType.end() ? ResolveFloatEquivalentType(scan, vtIt->second) : 0u;
        if (floatEq != 0u)
        {
            const uint32_t tmpId = state.bound++;
            AppendFConvert(state.outWords, floatEq, tmpId, inst[3]);
            inst[3] = tmpId;
        }
        state.outWords.insert(state.outWords.end(), inst.begin(), inst.end());
        return true;
    }
    if (IsImageReadOrSampleOp(op) && wc >= 4u)
    {
        const uint32_t floatEq = ResolveFloatEquivalentType(scan, inst[1]);
        if (floatEq != 0u)
        {
            const uint32_t origTy = inst[1];
            const uint32_t origId = inst[2];
            const uint32_t tmpId = state.bound++;
            inst[1] = floatEq;
            inst[2] = tmpId;
            state.outWords.insert(state.outWords.end(), inst.begin(), inst.end());
            AppendFConvert(state.outWords, origTy, origId, tmpId);
            return true;
        }
    }
    return false;
}

void EmitInstruction(const uint32_t *words, size_t offset, const SpirvScan &scan, EmitState &state)
{
    const uint32_t wc = words[offset] >> 16;
    const uint16_t op = static_cast<uint16_t>(words[offset] & 0xFFFFu);
    std::vector<uint32_t> inst(words + offset, words + offset + wc);

    if (ShouldDropRemovedDecl(scan, op, inst.data(), wc) ||
        TryEmitPatchedTypeOrImageOp(scan, op, inst, state))
    {
        return;
    }

    RemapAllowedTypeOperands(scan, op, inst);
    state.outWords.insert(state.outWords.end(), inst.begin(), inst.end());

    const uint32_t anchorFloatId = scan.insertFloatScalar ? scan.halfScalarId : scan.floatScalarId;
    if (!state.emittedFloatTypes && op == kOpTypeFloat && wc == 3u && inst[1] == anchorFloatId)
    {
        EmitSynthesizedFloatTypes(scan, state);
        state.emittedFloatTypes = true;
    }
}

}

bool LegalizeHalfSampledImageSpirv(const uint32_t *words,
                                   size_t wordCount,
                                   std::vector<uint32_t> &outWords)
{
    SpirvScan scan;
    if (!ScanSpirvModule(words, wordCount, scan))
    {
        return false;
    }

    EmitState state;
    state.origBound = words[3];
    state.bound = words[3];
    PrepareRemapAndFloatVectors(words, wordCount, scan, state.bound);

    state.outWords.reserve(wordCount + 32u);
    state.outWords.insert(state.outWords.end(), words, words + kHeaderWords);

    size_t i = kHeaderWords;
    while (i < wordCount)
    {
        const uint32_t wc = words[i] >> 16;
        EmitInstruction(words, i, scan, state);
        i += wc;
    }

    state.outWords[3] = state.bound;
    outWords = std::move(state.outWords);
    return true;
}

}
}
