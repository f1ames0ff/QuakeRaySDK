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
#include <cstring>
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
constexpr uint16_t kOpTypeInt = 21u;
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
constexpr uint16_t kOpConstant = 43u;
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
constexpr uint16_t kOpCompositeConstruct = 80u;
constexpr uint16_t kOpCompositeExtract = 81u;
constexpr uint16_t kOpCopyObject = 83u;
constexpr uint16_t kOpSampledImage = 86u;
constexpr uint16_t kOpImageSampleImplicitLod = 87u;
constexpr uint16_t kOpImageRead = 98u;
constexpr uint16_t kOpImageWrite = 99u;
constexpr uint16_t kOpImage = 100u;
constexpr uint16_t kOpUConvert = 113u;
constexpr uint16_t kOpFConvert = 115u;
constexpr uint16_t kOpSelect = 169u;
constexpr uint16_t kOpShiftLeftLogical = 196u;
constexpr uint16_t kOpBitwiseOr = 197u;
constexpr uint16_t kOpPhi = 245u;
constexpr uint16_t kOpDecorateId = 332u;
constexpr uint16_t kOpDecorateString = 5632u;
constexpr uint16_t kOpMemberDecorateString = 5633u;

struct TypeRemapState
{
    std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> rawVectors;
    std::map<std::vector<uint32_t>, uint32_t>                 imgSignatures;
    std::unordered_map<uint32_t, uint32_t>                      sampledImgByImg;
    std::unordered_map<uint32_t, uint32_t>                      sampledImgToImg;
    std::vector<std::pair<uint32_t, uint32_t>>                  sampledImgDecls;
    std::map<std::pair<uint32_t, uint32_t>, uint32_t>           ptrSignatures;
    std::vector<std::tuple<uint32_t, uint32_t, uint32_t>>       ptrDecls;
    std::unordered_map<uint32_t, uint32_t>                      valueType;
    std::unordered_map<uint32_t, uint32_t>                      remap;
    std::unordered_set<uint32_t>                                removedIds;
};

struct SpirvScan
{
    TypeRemapState types;
    uint32_t       halfScalarId = 0u;
    uint32_t       floatScalarId = 0u;
    bool           insertFloatScalar = false;

    std::map<uint32_t, uint32_t>                            vecFloat;
    std::unordered_map<uint32_t, uint32_t>                  vecHalf;
    std::vector<std::pair<uint32_t, std::vector<uint32_t>>> halfImages;
    std::set<uint32_t>                                      needFloatVecCounts;
    std::unordered_set<uint32_t>                            halfImgIds;
};

struct Int64Scan
{
    TypeRemapState types;
    uint32_t       uint64ScalarId = 0u;
    uint32_t       uint32ScalarId = 0u;
    uint32_t       vec4UlongId = 0u;
    uint32_t       vec4UintId = 0u;
    uint32_t       ulongConst0Id = 0u;
    uint32_t       ulongConst32Id = 0u;

    bool insertUint32 = false;
    bool insertVec4Uint = false;
    bool insertUlong0 = false;
    bool insertUlong32 = false;

    std::vector<std::pair<uint32_t, std::vector<uint32_t>>> targetImages;
    std::unordered_set<uint32_t>                            targetImgIds;
};

struct EmitState
{
    uint32_t              origBound = 0u;
    uint32_t              bound = 0u;
    bool                  emittedFloatTypes = false;
    bool                  emittedUint32 = false;
    bool                  emittedVec4Uint = false;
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

void AppendInst(std::vector<uint32_t> &outWords, uint16_t op, std::initializer_list<uint32_t> operands)
{
    const uint32_t wc = static_cast<uint32_t>(1u + operands.size());
    outWords.push_back((wc << 16) | op);
    outWords.insert(outWords.end(), operands.begin(), operands.end());
}

uint32_t RemapId(const TypeRemapState &types, uint32_t id)
{
    const auto it = types.remap.find(id);
    return it != types.remap.end() ? it->second : id;
}

void RecordCommonTypeOrValue(const uint32_t *inst, uint32_t wc, uint16_t op, TypeRemapState &types)
{
    if (op == kOpTypeVector && wc == 4u)
    {
        types.rawVectors[inst[1]] = { inst[2], inst[3] };
    }
    else if (op == kOpTypeSampledImage && wc == 3u)
    {
        types.sampledImgByImg[inst[2]] = inst[1];
        types.sampledImgToImg[inst[1]] = inst[2];
        types.sampledImgDecls.emplace_back(inst[1], inst[2]);
    }
    else if (op == kOpTypePointer && wc == 4u)
    {
        types.ptrSignatures[{ inst[2], inst[3] }] = inst[1];
        types.ptrDecls.emplace_back(inst[1], inst[2], inst[3]);
    }

    if (wc >= 3u && HasTypedResultAtWord1And2(op))
    {
        types.valueType[inst[2]] = inst[1];
    }
}

bool DeduplicateSampledImages(TypeRemapState &types)
{
    bool changed = false;
    for (const auto &decl : types.sampledImgDecls)
    {
        const uint32_t tid = decl.first;
        if (types.remap.count(tid) != 0u)
        {
            continue;
        }
        const uint32_t mappedImg = RemapId(types, decl.second);
        if (mappedImg == decl.second)
        {
            continue;
        }
        const auto existing = types.sampledImgByImg.find(mappedImg);
        if (existing != types.sampledImgByImg.end() && existing->second != tid)
        {
            types.remap[tid] = existing->second;
            types.removedIds.insert(tid);
            changed = true;
        }
    }
    return changed;
}

bool DeduplicatePointers(TypeRemapState &types)
{
    bool changed = false;
    for (const auto &decl : types.ptrDecls)
    {
        const uint32_t tid = std::get<0>(decl);
        if (types.remap.count(tid) != 0u)
        {
            continue;
        }
        const uint32_t mappedPt = RemapId(types, std::get<2>(decl));
        if (mappedPt == std::get<2>(decl))
        {
            continue;
        }
        const auto existing = types.ptrSignatures.find({ std::get<1>(decl), mappedPt });
        if (existing != types.ptrSignatures.end() && existing->second != tid)
        {
            types.remap[tid] = existing->second;
            types.removedIds.insert(tid);
            changed = true;
        }
    }
    return changed;
}

void DeduplicateTargetImages(TypeRemapState &types,
                             const std::vector<std::pair<uint32_t, std::vector<uint32_t>>> &targets,
                             uint32_t newScalarId)
{
    for (const auto &entry : targets)
    {
        std::vector<uint32_t> targetSig;
        targetSig.reserve(1u + entry.second.size());
        targetSig.push_back(newScalarId);
        targetSig.insert(targetSig.end(), entry.second.begin(), entry.second.end());

        const auto existing = types.imgSignatures.find(targetSig);
        if (existing != types.imgSignatures.end() && existing->second != entry.first)
        {
            types.remap[entry.first] = existing->second;
            types.removedIds.insert(entry.first);
        }
        else
        {
            types.imgSignatures[targetSig] = entry.first;
        }
    }
    while (DeduplicateSampledImages(types) || DeduplicatePointers(types))
    {
    }
}

bool ShouldDropRemovedDecl(const TypeRemapState &types, uint16_t op, const uint32_t *inst, uint32_t wc)
{
    if (wc < 2u || types.removedIds.count(inst[1]) == 0u)
    {
        return false;
    }
    static constexpr std::array<uint16_t, 10> kRemovableDeclOps = {
        kOpName, kOpMemberName, kOpDecorate, kOpMemberDecorate, kOpDecorateId,
        kOpDecorateString, kOpMemberDecorateString, kOpTypeImage, kOpTypeSampledImage, kOpTypePointer
    };
    return ContainsOp(kRemovableDeclOps, op);
}

void RemapAllowedTypeOperands(const TypeRemapState &types, uint16_t op, std::vector<uint32_t> &inst)
{
    const uint32_t wc = static_cast<uint32_t>(inst.size());
    if ((op == kOpTypeArray || op == kOpTypeRuntimeArray) && wc >= 3u)
    {
        inst[2] = RemapId(types, inst[2]);
        return;
    }
    if ((op == kOpTypeStruct || op == kOpTypeFunction) && wc >= 3u)
    {
        for (uint32_t k = 2u; k < wc; ++k)
        {
            inst[k] = RemapId(types, inst[k]);
        }
        return;
    }
    if (op == kOpTypeForwardPointer && wc >= 2u)
    {
        inst[1] = RemapId(types, inst[1]);
        return;
    }
    static constexpr std::array<uint16_t, 14> kWord1TypeOps = {
        kOpUndef, kOpConstantNull, kOpFunction, kOpFunctionParameter, kOpFunctionCall,
        kOpVariable, kOpLoad, kOpAccessChain, kOpInBoundsAccessChain, kOpCopyObject,
        kOpSampledImage, kOpImage, kOpSelect, kOpPhi
    };
    if (wc >= 3u && ContainsOp(kWord1TypeOps, op))
    {
        inst[1] = RemapId(types, inst[1]);
    }
}

void RecordScanFloatType(const uint32_t *inst, SpirvScan &scan)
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

void RecordScanImageType(const uint32_t *inst, uint32_t wc, SpirvScan &scan)
{
    std::vector<uint32_t> sig(inst + 2, inst + wc);
    scan.types.imgSignatures[sig] = inst[1];
    if (scan.halfScalarId != 0u && inst[2] == scan.halfScalarId)
    {
        scan.halfImages.emplace_back(inst[1], std::vector<uint32_t>(inst + 3, inst + wc));
        scan.halfImgIds.insert(inst[1]);
    }
}

void RecordScanInstruction(const uint32_t *inst, uint32_t wc, uint16_t op, SpirvScan &scan)
{
    if (op == kOpTypeFloat && wc == 3u)
    {
        RecordScanFloatType(inst, scan);
    }
    else if (op == kOpTypeImage && wc >= 9u)
    {
        RecordScanImageType(inst, wc, scan);
    }
    RecordCommonTypeOrValue(inst, wc, op, scan.types);
}

void ResolveVectorTypes(SpirvScan &scan)
{
    for (const auto &entry : scan.types.rawVectors)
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

bool ScanHalfImageModule(const uint32_t *words, size_t wordCount, SpirvScan &scan)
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

    DeduplicateTargetImages(scan.types, scan.halfImages, scan.floatScalarId);

    size_t i = kHeaderWords;
    while (i < wordCount)
    {
        const uint32_t wc = words[i] >> 16;
        const uint16_t op = static_cast<uint16_t>(words[i] & 0xFFFFu);
        if (op == kOpImageWrite && wc >= 4u)
        {
            const auto vtIt = scan.types.valueType.find(words[i + 3]);
            if (vtIt != scan.types.valueType.end())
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
        if (scan.vecFloat.try_emplace(count, bound).second)
        {
            ++bound;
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

void EmitSynthesizedFloatTypes(const SpirvScan &scan, EmitState &state)
{
    if (scan.insertFloatScalar)
    {
        AppendInst(state.outWords, kOpTypeFloat, { scan.floatScalarId, 32u });
    }
    for (const auto &entry : scan.vecFloat)
    {
        if (entry.second >= state.origBound)
        {
            AppendInst(state.outWords, kOpTypeVector, { entry.second, scan.floatScalarId, entry.first });
        }
    }
}

bool TryEmitHalfImagePatch(const SpirvScan &scan,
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
        inst[2] = RemapId(scan.types, inst[2]);
        state.outWords.insert(state.outWords.end(), inst.begin(), inst.end());
        return true;
    }
    if (op == kOpTypePointer && wc == 4u)
    {
        inst[3] = RemapId(scan.types, inst[3]);
        state.outWords.insert(state.outWords.end(), inst.begin(), inst.end());
        return true;
    }
    if (op == kOpImageWrite && wc >= 4u)
    {
        const auto vtIt = scan.types.valueType.find(inst[3]);
        const uint32_t floatEq = vtIt != scan.types.valueType.end()
            ? ResolveFloatEquivalentType(scan, vtIt->second)
            : 0u;
        if (floatEq != 0u)
        {
            const uint32_t tmpId = state.bound++;
            AppendInst(state.outWords, kOpFConvert, { floatEq, tmpId, inst[3] });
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
            AppendInst(state.outWords, kOpFConvert, { origTy, origId, tmpId });
            return true;
        }
    }
    return false;
}

void EmitHalfImageInstruction(const uint32_t *words, size_t offset, const SpirvScan &scan, EmitState &state)
{
    const uint32_t wc = words[offset] >> 16;
    const uint16_t op = static_cast<uint16_t>(words[offset] & 0xFFFFu);
    std::vector<uint32_t> inst(words + offset, words + offset + wc);

    if (ShouldDropRemovedDecl(scan.types, op, inst.data(), wc) ||
        TryEmitHalfImagePatch(scan, op, inst, state))
    {
        return;
    }

    RemapAllowedTypeOperands(scan.types, op, inst);
    state.outWords.insert(state.outWords.end(), inst.begin(), inst.end());

    const uint32_t anchorFloatId = scan.insertFloatScalar ? scan.halfScalarId : scan.floatScalarId;
    if (!state.emittedFloatTypes && op == kOpTypeFloat && wc == 3u && inst[1] == anchorFloatId)
    {
        EmitSynthesizedFloatTypes(scan, state);
        state.emittedFloatTypes = true;
    }
}

void RecordUlongConstant(const uint32_t *inst, uint32_t wc, Int64Scan &scan)
{
    if (wc != 5u || scan.uint64ScalarId == 0u || inst[1] != scan.uint64ScalarId || inst[4] != 0u)
    {
        return;
    }
    if (inst[3] == 0u && scan.ulongConst0Id == 0u)
    {
        scan.ulongConst0Id = inst[2];
    }
    else if (inst[3] == 32u && scan.ulongConst32Id == 0u)
    {
        scan.ulongConst32Id = inst[2];
    }
}

void RecordIntScalarOrConstant(const uint32_t *inst, uint32_t wc, uint16_t op, Int64Scan &scan)
{
    if (op == kOpConstant)
    {
        RecordUlongConstant(inst, wc, scan);
        return;
    }
    if (op != kOpTypeInt || wc != 4u || inst[3] != 0u)
    {
        return;
    }
    if (inst[2] == 64u && scan.uint64ScalarId == 0u)
    {
        scan.uint64ScalarId = inst[1];
    }
    else if (inst[2] == 32u && scan.uint32ScalarId == 0u)
    {
        scan.uint32ScalarId = inst[1];
    }
}

void RecordInt64ImageDecl(const uint32_t *inst, uint32_t wc, Int64Scan &scan)
{
    std::vector<uint32_t> sig(inst + 2, inst + wc);
    scan.types.imgSignatures[sig] = inst[1];
    // Sampled == 1 marks sampled images; Sampled == 2 storage images (e.g. R64ui) stay untouched.
    if (scan.uint64ScalarId != 0u && inst[2] == scan.uint64ScalarId && inst[7] == 1u)
    {
        scan.targetImages.emplace_back(inst[1], std::vector<uint32_t>(inst + 3, inst + wc));
        scan.targetImgIds.insert(inst[1]);
    }
}

void ResolveInt64Vectors(Int64Scan &scan)
{
    for (const auto &entry : scan.types.rawVectors)
    {
        if (entry.second.second != 4u)
        {
            continue;
        }
        if (entry.second.first == scan.uint64ScalarId)
        {
            scan.vec4UlongId = entry.first;
        }
        else if (entry.second.first == scan.uint32ScalarId)
        {
            scan.vec4UintId = entry.first;
        }
    }
}

bool UsesRewrittenInt64Image(const Int64Scan &scan, uint32_t imageOrSampledId)
{
    const auto vtIt = scan.types.valueType.find(imageOrSampledId);
    if (vtIt == scan.types.valueType.end())
    {
        return false;
    }
    uint32_t ty = vtIt->second;
    const auto siIt = scan.types.sampledImgToImg.find(ty);
    if (siIt != scan.types.sampledImgToImg.end())
    {
        ty = siIt->second;
    }
    return scan.targetImgIds.count(ty) != 0u;
}

bool ScanInt64ImageModule(const uint32_t *words, size_t wordCount, Int64Scan &scan)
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
        const uint32_t *inst = words + i;
        RecordIntScalarOrConstant(inst, wc, op, scan);
        if (op == kOpTypeImage && wc >= 9u)
        {
            RecordInt64ImageDecl(inst, wc, scan);
        }
        RecordCommonTypeOrValue(inst, wc, op, scan.types);
        i += wc;
    }

    if (scan.targetImages.empty())
    {
        return false;
    }

    ResolveInt64Vectors(scan);
    return true;
}

void PrepareInt64Scan(const uint32_t *words, size_t wordCount, Int64Scan &scan, uint32_t &bound)
{
    if (scan.uint32ScalarId == 0u)
    {
        scan.uint32ScalarId = bound++;
        scan.insertUint32 = true;
    }

    DeduplicateTargetImages(scan.types, scan.targetImages, scan.uint32ScalarId);

    bool needsVec4UlongFetch = false;
    size_t i = kHeaderWords;
    while (i < wordCount && scan.vec4UlongId != 0u)
    {
        const uint32_t wc = words[i] >> 16;
        const uint16_t op = static_cast<uint16_t>(words[i] & 0xFFFFu);
        if (wc >= 4u && IsImageReadOrSampleOp(op) && words[i + 1] == scan.vec4UlongId &&
            UsesRewrittenInt64Image(scan, words[i + 3]))
        {
            needsVec4UlongFetch = true;
            break;
        }
        i += wc;
    }

    if (!needsVec4UlongFetch)
    {
        return;
    }
    if (scan.vec4UintId == 0u)
    {
        scan.vec4UintId = bound++;
        scan.insertVec4Uint = true;
    }
    if (scan.ulongConst0Id == 0u)
    {
        scan.ulongConst0Id = bound++;
        scan.insertUlong0 = true;
    }
    if (scan.ulongConst32Id == 0u)
    {
        scan.ulongConst32Id = bound++;
        scan.insertUlong32 = true;
    }
}

void EmitSynthesizedInt64Decls(const Int64Scan &scan, uint32_t typeId, EmitState &state)
{
    if (!scan.insertUint32 && typeId == scan.uint32ScalarId && !state.emittedVec4Uint)
    {
        if (scan.insertVec4Uint)
        {
            AppendInst(state.outWords, kOpTypeVector, { scan.vec4UintId, scan.uint32ScalarId, 4u });
        }
        state.emittedVec4Uint = true;
        return;
    }

    if (typeId != scan.uint64ScalarId)
    {
        return;
    }
    if (scan.insertUint32 && !state.emittedUint32)
    {
        AppendInst(state.outWords, kOpTypeInt, { scan.uint32ScalarId, 32u, 0u });
        state.emittedUint32 = true;
        if (scan.insertVec4Uint && !state.emittedVec4Uint)
        {
            AppendInst(state.outWords, kOpTypeVector, { scan.vec4UintId, scan.uint32ScalarId, 4u });
            state.emittedVec4Uint = true;
        }
    }
    if (scan.insertUlong0)
    {
        AppendInst(state.outWords, kOpConstant, { scan.uint64ScalarId, scan.ulongConst0Id, 0u, 0u });
    }
    if (scan.insertUlong32)
    {
        AppendInst(state.outWords, kOpConstant, { scan.uint64ScalarId, scan.ulongConst32Id, 32u, 0u });
    }
}

void EmitUlongFetchRewrite(const Int64Scan &scan, std::vector<uint32_t> &inst, EmitState &state)
{
    const uint32_t origId = inst[2];
    const uint32_t tmpV4u = state.bound++;
    const uint32_t lo32 = state.bound++;
    const uint32_t hi32 = state.bound++;
    const uint32_t lo64 = state.bound++;
    const uint32_t hi64 = state.bound++;
    const uint32_t hiSh = state.bound++;
    const uint32_t val64 = state.bound++;

    inst[1] = scan.vec4UintId;
    inst[2] = tmpV4u;
    state.outWords.insert(state.outWords.end(), inst.begin(), inst.end());

    AppendInst(state.outWords, kOpCompositeExtract, { scan.uint32ScalarId, lo32, tmpV4u, 0u });
    AppendInst(state.outWords, kOpCompositeExtract, { scan.uint32ScalarId, hi32, tmpV4u, 1u });
    AppendInst(state.outWords, kOpUConvert, { scan.uint64ScalarId, lo64, lo32 });
    AppendInst(state.outWords, kOpUConvert, { scan.uint64ScalarId, hi64, hi32 });
    AppendInst(state.outWords, kOpShiftLeftLogical, { scan.uint64ScalarId, hiSh, hi64, scan.ulongConst32Id });
    AppendInst(state.outWords, kOpBitwiseOr, { scan.uint64ScalarId, val64, lo64, hiSh });
    AppendInst(state.outWords, kOpCompositeConstruct,
               { scan.vec4UlongId, origId, val64, scan.ulongConst0Id, scan.ulongConst0Id, scan.ulongConst0Id });
}

bool TryEmitInt64ImagePatch(const Int64Scan &scan,
                            uint16_t op,
                            std::vector<uint32_t> &inst,
                            EmitState &state)
{
    const uint32_t wc = static_cast<uint32_t>(inst.size());
    if (op == kOpTypeImage && wc >= 9u && scan.targetImgIds.count(inst[1]) != 0u)
    {
        inst[2] = scan.uint32ScalarId;
        state.outWords.insert(state.outWords.end(), inst.begin(), inst.end());
        return true;
    }
    if (op == kOpTypeSampledImage && wc == 3u)
    {
        inst[2] = RemapId(scan.types, inst[2]);
        state.outWords.insert(state.outWords.end(), inst.begin(), inst.end());
        return true;
    }
    if (op == kOpTypePointer && wc == 4u)
    {
        inst[3] = RemapId(scan.types, inst[3]);
        state.outWords.insert(state.outWords.end(), inst.begin(), inst.end());
        return true;
    }
    if (wc >= 4u && IsImageReadOrSampleOp(op) && scan.vec4UlongId != 0u &&
        inst[1] == scan.vec4UlongId && UsesRewrittenInt64Image(scan, inst[3]))
    {
        EmitUlongFetchRewrite(scan, inst, state);
        return true;
    }
    return false;
}

void EmitInt64Instruction(const uint32_t *words, size_t offset, const Int64Scan &scan, EmitState &state)
{
    const uint32_t wc = words[offset] >> 16;
    const uint16_t op = static_cast<uint16_t>(words[offset] & 0xFFFFu);
    std::vector<uint32_t> inst(words + offset, words + offset + wc);

    if (ShouldDropRemovedDecl(scan.types, op, inst.data(), wc) ||
        TryEmitInt64ImagePatch(scan, op, inst, state))
    {
        return;
    }

    RemapAllowedTypeOperands(scan.types, op, inst);
    state.outWords.insert(state.outWords.end(), inst.begin(), inst.end());

    if (op == kOpTypeInt && wc == 4u)
    {
        EmitSynthesizedInt64Decls(scan, inst[1], state);
    }
}

}

bool LegalizeHalfSampledImageSpirv(const uint32_t *words,
                                   size_t wordCount,
                                   std::vector<uint32_t> &outWords)
{
    SpirvScan scan;
    if (!ScanHalfImageModule(words, wordCount, scan))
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
        EmitHalfImageInstruction(words, i, scan, state);
        i += wc;
    }

    state.outWords[3] = state.bound;
    outWords = std::move(state.outWords);
    return true;
}

bool LegalizeInt64SampledImageSpirv(const uint32_t *words,
                                    size_t wordCount,
                                    std::vector<uint32_t> &outWords)
{
    Int64Scan scan;
    if (!ScanInt64ImageModule(words, wordCount, scan))
    {
        return false;
    }

    EmitState state;
    state.origBound = words[3];
    state.bound = words[3];
    PrepareInt64Scan(words, wordCount, scan, state.bound);

    state.outWords.reserve(wordCount + 32u);
    state.outWords.insert(state.outWords.end(), words, words + kHeaderWords);

    size_t i = kHeaderWords;
    while (i < wordCount)
    {
        const uint32_t wc = words[i] >> 16;
        EmitInt64Instruction(words, i, scan, state);
        i += wc;
    }

    state.outWords[3] = state.bound;
    outWords = std::move(state.outWords);
    return true;
}

bool LegalizeFfxSpirvForRadv(const uint32_t *words,
                             size_t wordCount,
                             std::vector<uint32_t> &outWords)
{
    std::vector<uint32_t> stage1;
    const bool changed1 = LegalizeHalfSampledImageSpirv(words, wordCount, stage1);
    const uint32_t *curWords = changed1 ? stage1.data() : words;
    const size_t curCount = changed1 ? stage1.size() : wordCount;

    std::vector<uint32_t> stage2;
    if (LegalizeInt64SampledImageSpirv(curWords, curCount, stage2))
    {
        outWords = std::move(stage2);
        return true;
    }
    if (changed1)
    {
        outWords = std::move(stage1);
        return true;
    }
    return false;
}

namespace
{

VKAPI_ATTR VkResult VKAPI_CALL FfxRadvCreateShaderModule(VkDevice device,
                                                         const VkShaderModuleCreateInfo *pCreateInfo,
                                                         const VkAllocationCallbacks *pAllocator,
                                                         VkShaderModule *pShaderModule)
{
    std::vector<uint32_t> patched;
    if (pCreateInfo != nullptr && pCreateInfo->pCode != nullptr &&
        (pCreateInfo->codeSize % sizeof(uint32_t)) == 0 &&
        LegalizeFfxSpirvForRadv(pCreateInfo->pCode, pCreateInfo->codeSize / sizeof(uint32_t), patched))
    {
        VkShaderModuleCreateInfo patchedInfo = *pCreateInfo;
        patchedInfo.codeSize = patched.size() * sizeof(uint32_t);
        patchedInfo.pCode = patched.data();
        return vkCreateShaderModule(device, &patchedInfo, pAllocator, pShaderModule);
    }
    return vkCreateShaderModule(device, pCreateInfo, pAllocator, pShaderModule);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL FfxRadvDeviceProcAddr(VkDevice device, const char *pName)
{
    if (pName != nullptr && std::strcmp(pName, "vkCreateShaderModule") == 0)
    {
        return reinterpret_cast<PFN_vkVoidFunction>(&FfxRadvCreateShaderModule);
    }
    return vkGetDeviceProcAddr(device, pName);
}

} // namespace

bool QueryIsMesaRadv(VkPhysicalDevice physDevice)
{
    if (physDevice == VK_NULL_HANDLE)
    {
        return false;
    }

    VkPhysicalDeviceProperties2 props2 = {};
    props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    vkGetPhysicalDeviceProperties2(physDevice, &props2);
    if (props2.properties.apiVersion < VK_API_VERSION_1_2)
    {
        return false;
    }

    VkPhysicalDeviceDriverProperties driverProps = {};
    driverProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
    props2.pNext = &driverProps;
    vkGetPhysicalDeviceProperties2(physDevice, &props2);
    return driverProps.driverID == VK_DRIVER_ID_MESA_RADV;
}

PFN_vkGetDeviceProcAddr SelectFfxDeviceProcAddr(VkPhysicalDevice physDevice)
{
    return QueryIsMesaRadv(physDevice) ? &FfxRadvDeviceProcAddr : &vkGetDeviceProcAddr;
}

}
}
