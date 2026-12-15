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
// The weighted-reservoir record and merge of Source/RestirReservoir.h. The direct pass stores
// one record per packed pixel in each of two fixed slots (RestirSampling.hlsli): slot 0 holds the
// final, shaded reservoir that the next frame reuses temporally, slot 1 the current frame's
// initial+temporal reservoir that the spatial pass reuses.
//
// The math is the CPU twin's: weightSum = sum target(x_i) / p(x_i), W = weightSum /
// (sampleCount * target(selected)), and a reused reservoir contributes its selected light with
// weight target(y) * weightSum / target(x_selected), carrying its source-sample count.

#ifndef RESTIR_HLSLI_
#define RESTIR_HLSLI_

#define Q2_RESTIR_MAX_SAMPLES 128u
#define Q2_RESTIR_CANONICAL_CONFIDENCE 4u
#define Q2_RESTIR_LIGHT_ID_MASK 0xFFFFu
#define Q2_RESTIR_SAMPLE_SEED_SHIFT 16u

uint q2RestirLightId(const uint packedLightIndex)
{
    return packedLightIndex & Q2_RESTIR_LIGHT_ID_MASK;
}

uint q2RestirSampleSeed16(const uint packedLightIndex)
{
    return (packedLightIndex >> Q2_RESTIR_SAMPLE_SEED_SHIFT) & 0xFFFFu;
}

uint q2RestirPackLightSample(const uint lightId, const uint seed16)
{
    return (lightId & Q2_RESTIR_LIGHT_ID_MASK) | ((seed16 & 0xFFFFu) << Q2_RESTIR_SAMPLE_SEED_SHIFT);
}

uint q2RestirDeriveSeed16(uint v)
{
    v ^= v >> 16u;
    v *= 0x7feb352du;
    v ^= v >> 15u;
    v *= 0x846ca68bu;
    v ^= v >> 16u;
    return v & 0xFFFFu;
}

uint q2RestirExpandSeed16(const uint seed16)
{
    uint v = (seed16 & 0xFFFFu) | 0x9e370000u;
    v ^= v >> 16u;
    v *= 0x7feb352du;
    v ^= v >> 15u;
    v *= 0x846ca68bu;
    v ^= v >> 16u;
    return v;
}

struct ShRestirReservoir
{
    uint  lightIndex;
    uint  sampleCount;
    float weightSum;
    float selectedTarget;
};

#if defined(DESC_SET_LIGHT_SOURCES)
[[vk::binding(BINDING_LIGHT_SOURCES_Q2_RESTIR_RESERVOIRS, DESC_SET_LIGHT_SOURCES)]]
RWStructuredBuffer<ShRestirReservoir> restirReservoirs;
#endif

bool q2RestirIsFinite(const float value)
{
    return isfinite(value);
}

bool q2RestirIsNonNegativeFinite(const float value)
{
    return q2RestirIsFinite(value) && value >= 0.0;
}

bool q2RestirIsUsable(const ShRestirReservoir reservoir)
{
    return q2RestirLightId(reservoir.lightIndex) < uint(LIGHT_INDEX_NONE) &&
           reservoir.sampleCount > 0u &&
           reservoir.sampleCount <= Q2_RESTIR_MAX_SAMPLES &&
           q2RestirIsFinite(reservoir.weightSum) &&
           reservoir.weightSum > 0.0 &&
           q2RestirIsFinite(reservoir.selectedTarget) &&
           reservoir.selectedTarget > 0.0;
}

bool q2RestirIsValidZero(const ShRestirReservoir reservoir)
{
    return reservoir.sampleCount > 0u &&
           reservoir.sampleCount <= Q2_RESTIR_MAX_SAMPLES &&
           reservoir.weightSum == 0.0 &&
           reservoir.selectedTarget == 0.0;
}

bool q2RestirHasValidHistory(const ShRestirReservoir reservoir)
{
    return q2RestirIsUsable(reservoir) || q2RestirIsValidZero(reservoir);
}

float q2RestirWeight(const ShRestirReservoir reservoir)
{
    if (!q2RestirIsUsable(reservoir))
    {
        return 0.0;
    }

    return reservoir.weightSum / (float(reservoir.sampleCount) * reservoir.selectedTarget);
}

bool q2RestirAddSample(inout ShRestirReservoir reservoir, const uint lightIndex,
                       float weight, float target, const float u)
{
    if (!q2RestirIsFinite(weight) || weight < 0.0)
    {
        weight = 0.0;
    }
    if (!q2RestirIsFinite(target) || target < 0.0)
    {
        target = 0.0;
    }

    reservoir.sampleCount += 1u;
    reservoir.weightSum += weight;

    if (weight > 0.0 && target > 0.0 && u * reservoir.weightSum < weight)
    {
        reservoir.lightIndex = lightIndex;
        reservoir.selectedTarget = target;
        return true;
    }

    return false;
}

// Combines a local-light canonical reservoir with a deterministic directional sun candidate using
// mixture probability `sunProb` in (0, 1). For any `sunProb` in (0, 1) independent of this
// frame's RNG, E[W * f(Y)] = f(sun) + sum_i f(local_i), so the canonical reservoir stays strictly
// unbiased while allowing defensive / history-guided sun allocation without starving local lights
// in sun-shadowed regions.
void q2RestirMixSunCandidate(inout ShRestirReservoir reservoir, const uint sunLightIndex,
                             const float sunTarget, const float sunProb, const float u)
{
    const bool hasSun = q2RestirIsFinite(sunTarget) && sunTarget > 0.0;
    const bool hasLocal = q2RestirIsUsable(reservoir);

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
        const uint effM = max(reservoir.sampleCount, 1u);
        reservoir.lightIndex = sunLightIndex;
        reservoir.sampleCount = effM;
        reservoir.selectedTarget = sunTarget;
        reservoir.weightSum = float(effM) * sunTarget;
        return;
    }

    const float pSun = clamp(sunProb, 1e-4, 1.0 - 1e-4);
    if (u < pSun)
    {
        reservoir.lightIndex = sunLightIndex;
        reservoir.selectedTarget = sunTarget;
        reservoir.weightSum = (float(reservoir.sampleCount) * sunTarget) / pSun;
    }
    else
    {
        reservoir.weightSum /= (1.0 - pSun);
    }
}

float q2RestirPairwiseWeight(const float cTotal, const float targetAtDest,
                             const float denom, const float weightSum)
{
    if (!(denom > 0.0) || !(targetAtDest > 0.0))
    {
        return 0.0;
    }

    const float contribution = cTotal * (targetAtDest / denom) * weightSum;
    return (q2RestirIsFinite(contribution) && contribution > 0.0) ? contribution : 0.0;
}

// Wyman 2023 confidence-weighted Pairwise MIS merge. Mirrors qray::RestirMerge.
void q2RestirMerge(inout ShRestirReservoir destination, const ShRestirReservoir source,
                   const float targetAtNewPixel, const float canonicalTargetAtSource, const float u)
{
    if (!q2RestirHasValidHistory(source) ||
        !q2RestirIsNonNegativeFinite(targetAtNewPixel) ||
        !q2RestirIsNonNegativeFinite(canonicalTargetAtSource))
    {
        return;
    }

    const float cDest = float(destination.sampleCount);
    const float cSrc = float(source.sampleCount);
    const float cTotal = cDest + cSrc;

    const float wDest = q2RestirIsUsable(destination)
        ? q2RestirPairwiseWeight(cTotal, destination.selectedTarget,
                                 cDest * destination.selectedTarget + cSrc * canonicalTargetAtSource,
                                 destination.weightSum)
        : 0.0;

    const float wSrc = q2RestirIsUsable(source)
        ? q2RestirPairwiseWeight(cTotal, targetAtNewPixel,
                                 cSrc * source.selectedTarget + cDest * targetAtNewPixel,
                                 source.weightSum)
        : 0.0;

    destination.sampleCount += source.sampleCount;
    destination.weightSum = wDest + wSrc;

    if (wSrc > 0.0 && (!(wDest > 0.0) || u * destination.weightSum < wSrc))
    {
        destination.lightIndex = source.lightIndex;
        destination.selectedTarget = targetAtNewPixel;
    }
    else if (!(wDest > 0.0))
    {
        destination.lightIndex = uint(LIGHT_INDEX_NONE);
        destination.selectedTarget = 0.0;
    }
}

void q2RestirClampSamples(inout ShRestirReservoir reservoir, const uint maxSamples)
{
    if (maxSamples == 0u || reservoir.sampleCount <= maxSamples)
    {
        return;
    }

    const float scale = float(maxSamples) / float(reservoir.sampleCount);
    reservoir.weightSum *= scale;
    reservoir.sampleCount = maxSamples;
}

// Re-expresses a non-empty reservoir at a deterministic confidence weight while keeping its
// unbiased estimator W = weightSum / (sampleCount * selectedTarget) strictly invariant. Used
// after initial M-candidate RIS (and before pre-reuse visibility) so temporal and spatial
// Pairwise MIS balance reflects the single visibility-tested canonical sample rather than M.
void q2RestirSetConfidence(inout ShRestirReservoir reservoir, const uint confidence)
{
    if (confidence == 0u || reservoir.sampleCount == 0u || reservoir.sampleCount == confidence)
    {
        return;
    }

    const float scale = float(confidence) / float(reservoir.sampleCount);
    reservoir.weightSum *= scale;
    reservoir.sampleCount = confidence;
}

#endif
