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
// The CPU twin of Shaders/Restir.hlsli: the weighted-reservoir merge the direct raygen runs for
// temporal and spatial light reuse. The GPU side stores this exact 16-byte record per pixel and
// slot, so the struct layout, the valid-sample predicate and the weight formula have to stay in
// step with the HLSL.
//
// A reservoir summarises M source samples drawn with p(x):
//   weightSum = sum_i target(x_i) / p(x_i)
// and the estimator of the target integral is
//   W * target(x_selected),  W = weightSum / (M * target(x_selected)).

#pragma once

#include <cmath>
#include <cstdint>

namespace qray
{

inline constexpr uint32_t kRestirLightIndexNone = 32767u; // LIGHT_INDEX_NONE
inline constexpr uint32_t kRestirMaxSamples = 128u;
inline constexpr uint32_t kRestirCanonicalConfidence = 4u;
inline constexpr uint32_t kRestirLightIdMask = 0xFFFFu;
inline constexpr uint32_t kRestirSampleSeedShift = 16u;

inline uint32_t RestirLightId(uint32_t packedLightIndex)
{
    return packedLightIndex & kRestirLightIdMask;
}

inline uint32_t RestirSampleSeed16(uint32_t packedLightIndex)
{
    return (packedLightIndex >> kRestirSampleSeedShift) & 0xFFFFu;
}

inline uint32_t RestirPackLightSample(uint32_t lightId, uint32_t seed16)
{
    return (lightId & kRestirLightIdMask) | ((seed16 & 0xFFFFu) << kRestirSampleSeedShift);
}

struct RestirReservoir
{
    uint32_t lightIndex = kRestirLightIndexNone;
    uint32_t sampleCount = 0;
    float    weightSum = 0.0f;
    float    selectedTarget = 0.0f;
};

static_assert(sizeof(RestirReservoir) == 16, "ShRestirReservoir has to keep the 16-byte GPU layout");

inline bool RestirIsFinite(float value)
{
    return std::isfinite(value);
}

inline bool RestirIsNonNegativeFinite(float value)
{
    return RestirIsFinite(value) && value >= 0.0f;
}

inline bool RestirIsUsable(const RestirReservoir &reservoir)
{
    return RestirLightId(reservoir.lightIndex) < kRestirLightIndexNone &&
           reservoir.sampleCount > 0u &&
           reservoir.sampleCount <= kRestirMaxSamples &&
           RestirIsFinite(reservoir.weightSum) &&
           reservoir.weightSum > 0.0f &&
           RestirIsFinite(reservoir.selectedTarget) &&
           reservoir.selectedTarget > 0.0f;
}

// Valid-but-occluded (or zero-target) history reservoir: took M > 0 samples that yielded zero
// radiance. Distinguishes genuine occluded history from an empty (sampleCount == 0) or corrupted
// reservoir so neighbors still account for its sampleCount M during Pairwise MIS.
inline bool RestirIsValidZero(const RestirReservoir &reservoir)
{
    return reservoir.sampleCount > 0u &&
           reservoir.sampleCount <= kRestirMaxSamples &&
           reservoir.weightSum == 0.0f &&
           reservoir.selectedTarget == 0.0f;
}

inline bool RestirHasValidHistory(const RestirReservoir &reservoir)
{
    return RestirIsUsable(reservoir) || RestirIsValidZero(reservoir);
}

inline float RestirWeight(const RestirReservoir &reservoir)
{
    if (!RestirIsUsable(reservoir))
    {
        return 0.0f;
    }

    return reservoir.weightSum / (float(reservoir.sampleCount) * reservoir.selectedTarget);
}

// Adds one source sample. `weight` is target(x) / p(x) and `target` is target(x). The random
// number `u` in [0, 1) picks the new representative with probability weight / weightSum.
inline bool RestirAddSample(RestirReservoir &reservoir,
                            uint32_t lightIndex,
                            float weight,
                            float target,
                            float u)
{
    if (!RestirIsFinite(weight) || weight < 0.0f)
    {
        weight = 0.0f;
    }
    if (!RestirIsFinite(target) || target < 0.0f)
    {
        target = 0.0f;
    }

    reservoir.sampleCount += 1u;
    reservoir.weightSum += weight;

    if (weight > 0.0f && target > 0.0f && u * reservoir.weightSum < weight)
    {
        reservoir.lightIndex = lightIndex;
        reservoir.selectedTarget = target;
        return true;
    }

    return false;
}

// Remaps the previous-frame light index into the current frame's light array via prevToCur.
// Preserves valid-zero (occluded) reservoirs so their sample count M stays accounted for; resets
// the reservoir when a lit light vanished or shifted out of range.
inline bool RestirRemapHistory(RestirReservoir &reservoir,
                               const uint32_t *prevToCur,
                               uint32_t prevCapacity)
{
    if (RestirIsValidZero(reservoir))
    {
        reservoir.lightIndex = kRestirLightIndexNone;
        return true;
    }

    const uint32_t lightId = RestirLightId(reservoir.lightIndex);
    const uint32_t seed16 = RestirSampleSeed16(reservoir.lightIndex);
    if (!RestirIsUsable(reservoir) || prevToCur == nullptr || lightId >= prevCapacity)
    {
        reservoir = RestirReservoir{};
        return false;
    }

    const uint32_t mapped = prevToCur[lightId];
    if (mapped >= kRestirLightIndexNone)
    {
        reservoir = RestirReservoir{};
        return false;
    }

    reservoir.lightIndex = RestirPackLightSample(mapped, seed16);
    return true;
}

inline float RestirPairwiseWeight(float cTotal, float targetAtDest, float denom, float weightSum)
{
    if (!(denom > 0.0f) || !(targetAtDest > 0.0f))
    {
        return 0.0f;
    }

    const float contribution = cTotal * (targetAtDest / denom) * weightSum;
    return (RestirIsFinite(contribution) && contribution > 0.0f) ? contribution : 0.0f;
}

// Merges a reservoir produced at another pixel or in another frame using Wyman 2023 confidence-
// weighted Pairwise MIS.
//   - `targetAtNewPixel`: p_dest(x_source), source's selected light evaluated at the receiving pixel.
//   - `canonicalTargetAtSource`: p_source(x_dest), destination's selected light evaluated at source.
// Valid-but-occluded (weightSum == 0) and zero-target (targetAtNewPixel == 0) neighbors still
// contribute their sampleCount M to the Pairwise MIS balance so shadow boundaries do not inflate.
inline void RestirMerge(RestirReservoir &destination,
                        const RestirReservoir &source,
                        float targetAtNewPixel,
                        float canonicalTargetAtSource,
                        float u)
{
    if (!RestirHasValidHistory(source) ||
        !RestirIsNonNegativeFinite(targetAtNewPixel) ||
        !RestirIsNonNegativeFinite(canonicalTargetAtSource))
    {
        return;
    }

    const float cDest = float(destination.sampleCount);
    const float cSrc = float(source.sampleCount);
    const float cTotal = cDest + cSrc;

    const float wDest = RestirIsUsable(destination)
        ? RestirPairwiseWeight(cTotal, destination.selectedTarget,
                               cDest * destination.selectedTarget + cSrc * canonicalTargetAtSource,
                               destination.weightSum)
        : 0.0f;

    const float wSrc = RestirIsUsable(source)
        ? RestirPairwiseWeight(cTotal, targetAtNewPixel,
                               cSrc * source.selectedTarget + cDest * targetAtNewPixel,
                               source.weightSum)
        : 0.0f;

    destination.sampleCount += source.sampleCount;
    destination.weightSum = wDest + wSrc;

    if (wSrc > 0.0f && (!(wDest > 0.0f) || u * destination.weightSum < wSrc))
    {
        destination.lightIndex = source.lightIndex;
        destination.selectedTarget = targetAtNewPixel;
    }
    else if (!(wDest > 0.0f))
    {
        destination.lightIndex = kRestirLightIndexNone;
        destination.selectedTarget = 0.0f;
    }
}

// Bounds the history length without changing the estimator: scaling weightSum and sampleCount by
// the same factor leaves W = weightSum / (sampleCount * target) untouched.
inline void RestirClampSamples(RestirReservoir &reservoir, uint32_t maxSamples)
{
    if (maxSamples == 0u || reservoir.sampleCount <= maxSamples)
    {
        return;
    }

    const float scale = float(maxSamples) / float(reservoir.sampleCount);
    reservoir.weightSum *= scale;
    reservoir.sampleCount = maxSamples;
}

// Re-expresses a non-empty reservoir at a deterministic confidence weight without changing
// W = weightSum / (sampleCount * target). Mirrors Restir.hlsli::q2RestirSetConfidence.
inline void RestirSetConfidence(RestirReservoir &reservoir, uint32_t confidence)
{
    if (confidence == 0u || reservoir.sampleCount == 0u || reservoir.sampleCount == confidence)
    {
        return;
    }

    const float scale = float(confidence) / float(reservoir.sampleCount);
    reservoir.weightSum *= scale;
    reservoir.sampleCount = confidence;
}

// Combines a local-light canonical reservoir with a deterministic directional sun candidate using
// mixture probability `sunProb` in (0, 1). Mirrors Restir.hlsli::q2RestirMixSunCandidate.
inline void RestirMixSunCandidate(RestirReservoir &reservoir,
                                  uint32_t sunLightIndex,
                                  float sunTarget,
                                  float sunProb,
                                  float u)
{
    const bool hasSun = RestirIsFinite(sunTarget) && sunTarget > 0.0f;
    const bool hasLocal = RestirIsUsable(reservoir);

    if (!hasSun)
    {
        if (reservoir.sampleCount == 0u)
        {
            reservoir.sampleCount = 1u;
        }
        return;
    }

    if (!hasLocal)
    {
        const uint32_t effM = reservoir.sampleCount > 0u ? reservoir.sampleCount : 1u;
        reservoir.lightIndex = sunLightIndex;
        reservoir.sampleCount = effM;
        reservoir.selectedTarget = sunTarget;
        reservoir.weightSum = float(effM) * sunTarget;
        return;
    }

    const float pSun = std::fmin(std::fmax(sunProb, 1e-4f), 1.0f - 1e-4f);
    if (u < pSun)
    {
        reservoir.lightIndex = sunLightIndex;
        reservoir.selectedTarget = sunTarget;
        reservoir.weightSum = (float(reservoir.sampleCount) * sunTarget) / pSun;
    }
    else
    {
        reservoir.weightSum /= (1.0f - pSun);
    }
}

// Bounds a remapped history reservoir's partition integral when a bright dynamic light despawned
// between frame t-1 and frame t using the unoccluded frame-t mean weight (computed before
// canonical visibility testing so occluded canonical draws do not falsely clamp multi-light
// history). Mirrors RestirSampling.hlsli::q2RestirMergeTemporal.
inline void RestirClampHistoryPartitionDropWithMean(RestirReservoir &history,
                                                    const RestirReservoir &canonical,
                                                    float unoccludedMeanW,
                                                    float targetAtCur)
{
    if (!RestirIsUsable(history) || canonical.sampleCount == 0u || !(targetAtCur > 0.0f))
    {
        return;
    }

    const float safeMeanW = (RestirIsFinite(unoccludedMeanW) && unoccludedMeanW > 0.0f) ? unoccludedMeanW : 0.0f;
    const bool sameLight = RestirIsUsable(canonical) &&
                           (RestirLightId(canonical.lightIndex) == RestirLightId(history.lightIndex));
    const float maxMeanW = std::fmax(safeMeanW, targetAtCur) * (sameLight ? 2.5f : 6.0f);
    history.weightSum = std::fmin(history.weightSum, maxMeanW * float(history.sampleCount));
}

// Bounds a remapped history reservoir's partition integral when a bright dynamic light despawned
// between frame t-1 and frame t (legacy overload using canonical.weightSum directly).
inline void RestirClampHistoryPartitionDrop(RestirReservoir &history,
                                            const RestirReservoir &canonical,
                                            float targetAtCur)
{
    if (canonical.sampleCount == 0u)
    {
        return;
    }
    RestirClampHistoryPartitionDropWithMean(
        history, canonical, canonical.weightSum / float(canonical.sampleCount), targetAtCur);
}

}
