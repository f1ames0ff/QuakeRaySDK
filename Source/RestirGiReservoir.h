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
// CPU twin of the indirect ReSTIR reservoir (ReSTIR GI). A reservoir summarises bounce samples
// with p(x) and stores the selected sample's direction, distance and outgoing radiance.

#pragma once

#include <cmath>
#include <cstdint>

namespace qray
{

inline constexpr uint32_t kRestirGiMaxSamples = 64u;
inline constexpr uint32_t kRestirGiSlots = 2u;
inline constexpr uint32_t kRestirGiMaxAgeFrames = 64u;

struct RestirGiReservoir
{
    float direction[4] = {};
    float radiance[4] = {};
    float weightSum = 0.0f;
    float selectedTarget = 0.0f;
    uint32_t sampleCount = 0u;
    uint32_t pad = 0u;
};

static_assert(sizeof(RestirGiReservoir) == 48, "RestirGiReservoir has to keep the 48-byte GPU layout");

inline bool RestirGiFinite(float value)
{
    return std::isfinite(value);
}

inline float RestirGiDot3(const float a[3], const float b[3])
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

inline uint32_t RestirGiQuantizeOct(float value)
{
    float q = value * 0.5f + 0.5f;
    q = q < 0.0f ? 0.0f : (q > 1.0f ? 1.0f : q);
    return static_cast<uint32_t>(std::lround(q * 255.0f));
}

inline void RestirGiOctEncode(const float n[3], float out[2])
{
    const float sum = std::abs(n[0]) + std::abs(n[1]) + std::abs(n[2]);
    const float inv = 1.0f / (sum > 1e-6f ? sum : 1e-6f);
    float x = n[0] * inv;
    float y = n[1] * inv;
    const float z = n[2] * inv;

    if (z < 0.0f)
    {
        const float wx = (1.0f - std::abs(y)) * (x >= 0.0f ? 1.0f : -1.0f);
        const float wy = (1.0f - std::abs(x)) * (y >= 0.0f ? 1.0f : -1.0f);
        x = wx;
        y = wy;
    }

    out[0] = x;
    out[1] = y;
}

inline void RestirGiOctDecode(const float e[2], float out[3])
{
    float x = e[0];
    float y = e[1];
    float z = 1.0f - std::abs(x) - std::abs(y);

    if (z < 0.0f)
    {
        const float wx = (1.0f - std::abs(y)) * (x >= 0.0f ? 1.0f : -1.0f);
        const float wy = (1.0f - std::abs(x)) * (y >= 0.0f ? 1.0f : -1.0f);
        x = wx;
        y = wy;
    }

    const float length = std::sqrt(x * x + y * y + z * z);
    const float inv = length > 1e-6f ? 1.0f / length : 0.0f;
    out[0] = x * inv;
    out[1] = y * inv;
    out[2] = z * inv;
}

inline uint32_t RestirGiPackNormalFrame(const float normal[3], uint32_t frame)
{
    float e[2];
    RestirGiOctEncode(normal, e);

    const uint32_t qx = RestirGiQuantizeOct(e[0]);
    const uint32_t qy = RestirGiQuantizeOct(e[1]);
    return ((frame & 0xFFFFu) << 16) | (qy << 8) | qx;
}

inline float RestirGiPackSampleNormal(const float normal[3])
{
    const float lenSq = RestirGiDot3(normal, normal);
    if (!RestirGiFinite(lenSq) || !(lenSq > 1e-12f))
    {
        return 0.0f;
    }

    const float invLen = 1.0f / std::sqrt(lenSq);
    const float unitNormal[3] = { normal[0] * invLen, normal[1] * invLen, normal[2] * invLen };
    float e[2];
    RestirGiOctEncode(unitNormal, e);

    const uint32_t qx = RestirGiQuantizeOct(e[0]);
    const uint32_t qy = RestirGiQuantizeOct(e[1]);
    return float(0x10000u | (qy << 8u) | qx);
}

inline bool RestirGiUnpackSampleNormal(float packedFloat, float outNormal[3])
{
    outNormal[0] = 0.0f;
    outNormal[1] = 0.0f;
    outNormal[2] = 1.0f;
    if (!RestirGiFinite(packedFloat) || packedFloat < 65536.0f || packedFloat > 131071.5f)
    {
        return false;
    }

    const uint32_t packed = static_cast<uint32_t>(std::lround(packedFloat));
    if ((packed & 0x10000u) == 0u)
    {
        return false;
    }

    const float e[2] = {
        float(packed & 0xFFu) / 255.0f * 2.0f - 1.0f,
        float((packed >> 8u) & 0xFFu) / 255.0f * 2.0f - 1.0f
    };
    RestirGiOctDecode(e, outNormal);
    return true;
}

inline void RestirGiUnpackNormal(uint32_t packed, float out[3])
{
    const float e[2] = {
        float(packed & 0xFFu) / 255.0f * 2.0f - 1.0f,
        float((packed >> 8) & 0xFFu) / 255.0f * 2.0f - 1.0f
    };
    RestirGiOctDecode(e, out);
}

inline uint32_t RestirGiUnpackFrame(uint32_t packed)
{
    return (packed >> 16) & 0xFFFFu;
}

inline void RestirGiUpdateReceiver(RestirGiReservoir &reservoir, const float receiverNormal[3],
                                   uint32_t frame)
{
    reservoir.pad = RestirGiPackNormalFrame(receiverNormal, frame);
}

inline void RestirGiTouch(RestirGiReservoir &reservoir, uint32_t frame)
{
    reservoir.pad = (reservoir.pad & 0xFFFFu) | ((frame & 0xFFFFu) << 16);
}

inline bool RestirGiHistoryValidTol(const RestirGiReservoir &reservoir, const float currentNormal[3],
                                    uint32_t frame, float minNormalDot)
{
    const uint32_t age = (frame - RestirGiUnpackFrame(reservoir.pad)) & 0xFFFFu;

    if (age > kRestirGiMaxAgeFrames)
    {
        return false;
    }

    float historyNormal[3];
    RestirGiUnpackNormal(reservoir.pad, historyNormal);

    const float length = std::sqrt(RestirGiDot3(currentNormal, currentNormal));
    if (length <= 1e-6f)
    {
        return false;
    }

    return RestirGiDot3(historyNormal, currentNormal) / length >= minNormalDot;
}

inline bool RestirGiHistoryValid(const RestirGiReservoir &reservoir, const float currentNormal[3],
                                 uint32_t frame)
{
    return RestirGiHistoryValidTol(reservoir, currentNormal, frame, 0.9f);
}

inline float RestirGiTarget(const float radiance[3],
                            const float receiverNormal[3],
                            const float sampleDirection[3])
{
    if (!RestirGiFinite(radiance[0]) || !RestirGiFinite(radiance[1]) || !RestirGiFinite(radiance[2]))
    {
        return 0.0f;
    }

    const float luminance = 0.2125f * radiance[0] + 0.7154f * radiance[1] + 0.0721f * radiance[2];
    const float cosTheta = receiverNormal[0] * sampleDirection[0] +
                           receiverNormal[1] * sampleDirection[1] +
                           receiverNormal[2] * sampleDirection[2];

    return (RestirGiFinite(luminance) && luminance > 0.0f &&
            RestirGiFinite(cosTheta) && cosTheta > 0.0f)
        ? (luminance * cosTheta)
        : 0.0f;
}

inline bool RestirGiVectorsValid(const RestirGiReservoir &reservoir)
{
    for (int i = 0; i < 3; i++)
    {
        if (!RestirGiFinite(reservoir.direction[i]) || !RestirGiFinite(reservoir.radiance[i]))
        {
            return false;
        }
    }

    if (!RestirGiFinite(reservoir.direction[3]) || reservoir.direction[3] < 0.0f)
    {
        return false;
    }

    const float lengthSquared = reservoir.direction[0] * reservoir.direction[0] +
                                reservoir.direction[1] * reservoir.direction[1] +
                                reservoir.direction[2] * reservoir.direction[2];
    return lengthSquared > 0.0f;
}

inline bool RestirGiHasSamples(const RestirGiReservoir &reservoir)
{
    return reservoir.sampleCount > 0u && reservoir.sampleCount <= kRestirGiMaxSamples;
}

inline bool RestirGiIsUsable(const RestirGiReservoir &reservoir)
{
    if (!RestirGiHasSamples(reservoir))
    {
        return false;
    }

    if (!RestirGiFinite(reservoir.weightSum) || !(reservoir.weightSum > 0.0f) ||
        !RestirGiFinite(reservoir.selectedTarget) || !(reservoir.selectedTarget > 0.0f))
    {
        return false;
    }

    return RestirGiVectorsValid(reservoir);
}

inline float RestirGiWeight(const RestirGiReservoir &reservoir)
{
    if (!RestirGiIsUsable(reservoir))
    {
        return 0.0f;
    }

    return reservoir.weightSum / (float(reservoir.sampleCount) * reservoir.selectedTarget);
}

struct RestirGiSampleInput
{
    float direction[3] = {};
    float distance = 0.0f;
    float radiance[3] = {};
    float sampleNormal[3] = {};
    bool hasSampleNormal = false;
    float weight = 0.0f;
    float target = 0.0f;
};

inline void RestirGiAddSampleWithNormal(RestirGiReservoir &reservoir,
                                        const RestirGiSampleInput &sample,
                                        float u)
{
    const float safeWeight = (RestirGiFinite(sample.weight) && sample.weight >= 0.0f) ? sample.weight : 0.0f;
    const float safeTarget = (RestirGiFinite(sample.target) && sample.target >= 0.0f) ? sample.target : 0.0f;

    reservoir.sampleCount += 1u;
    reservoir.weightSum += safeWeight;

    if (safeWeight > 0.0f && safeTarget > 0.0f && u * reservoir.weightSum < safeWeight)
    {
        reservoir.direction[0] = sample.direction[0];
        reservoir.direction[1] = sample.direction[1];
        reservoir.direction[2] = sample.direction[2];
        reservoir.direction[3] = sample.distance;
        reservoir.radiance[0] = sample.radiance[0];
        reservoir.radiance[1] = sample.radiance[1];
        reservoir.radiance[2] = sample.radiance[2];
        reservoir.radiance[3] = sample.hasSampleNormal ? RestirGiPackSampleNormal(sample.sampleNormal) : 0.0f;
        reservoir.selectedTarget = safeTarget;
    }
}

inline void RestirGiAddSample(RestirGiReservoir &reservoir,
                              const float direction[3],
                              float distance,
                              const float radiance[3],
                              float weight,
                              float target,
                              float u)
{
    RestirGiSampleInput sample;
    sample.direction[0] = direction[0];
    sample.direction[1] = direction[1];
    sample.direction[2] = direction[2];
    sample.distance = distance;
    sample.radiance[0] = radiance[0];
    sample.radiance[1] = radiance[1];
    sample.radiance[2] = radiance[2];
    sample.hasSampleNormal = false;
    sample.weight = weight;
    sample.target = target;
    RestirGiAddSampleWithNormal(reservoir, sample, u);
}

inline void RestirGiClampSamples(RestirGiReservoir &reservoir, uint32_t maxSamples)
{
    if (maxSamples == 0u || reservoir.sampleCount <= maxSamples)
    {
        return;
    }

    const float scale = float(maxSamples) / float(reservoir.sampleCount);
    reservoir.sampleCount = maxSamples;
    reservoir.weightSum *= scale;
}

struct RestirGiShiftResult
{
    float direction[3] = {};
    float distance = 0.0f;
    float jacobian = 0.0f;
};

inline bool RestirGiJacobianInRange(float jacobian)
{
    return RestirGiFinite(jacobian) && jacobian >= 0.25f && jacobian <= 4.0f;
}

inline RestirGiShiftResult RestirGiShiftJacobian(const float dstPos[3],
                                                 const float srcPos[3],
                                                 const RestirGiReservoir &src,
                                                 float rayLength)
{
    RestirGiShiftResult result;
    result.direction[0] = src.direction[0];
    result.direction[1] = src.direction[1];
    result.direction[2] = src.direction[2];
    result.distance = src.direction[3];

    if (!(src.direction[3] > 1e-4f) || !RestirGiIsUsable(src))
    {
        return result;
    }

    float sampleNormal[3];
    if (src.direction[3] >= rayLength * 0.5f ||
        !RestirGiUnpackSampleNormal(src.radiance[3], sampleNormal))
    {
        result.jacobian = 1.0f;
        return result;
    }

    const float delta[3] = {
        srcPos[0] + src.direction[0] * src.direction[3] - dstPos[0],
        srcPos[1] + src.direction[1] * src.direction[3] - dstPos[1],
        srcPos[2] + src.direction[2] * src.direction[3] - dstPos[2]
    };
    const float distSq = RestirGiDot3(delta, delta);
    if (!RestirGiFinite(distSq) || !(distSq > 1e-6f))
    {
        return result;
    }

    const float distToSample = std::sqrt(distSq);
    const float dirToSample[3] = { delta[0] / distToSample, delta[1] / distToSample, delta[2] / distToSample };
    const float cosSrc = -RestirGiDot3(sampleNormal, src.direction);
    const float cosDst = -RestirGiDot3(sampleNormal, dirToSample);
    if (!(cosSrc > 1e-4f) || !(cosDst > 1e-4f))
    {
        return result;
    }

    const float jacobian = (cosDst / cosSrc) * ((src.direction[3] * src.direction[3]) / distSq);
    if (!RestirGiJacobianInRange(jacobian))
    {
        return result;
    }

    result.direction[0] = dirToSample[0];
    result.direction[1] = dirToSample[1];
    result.direction[2] = dirToSample[2];
    result.distance = distToSample;
    result.jacobian = jacobian;
    return result;
}

inline void RestirGiMerge(RestirGiReservoir &destination,
                          const RestirGiReservoir &source,
                          float targetAtNewPixel,
                          float u)
{
    if (!RestirGiIsUsable(source) || !RestirGiFinite(targetAtNewPixel) || !(targetAtNewPixel > 0.0f))
    {
        return;
    }

    const float weight = targetAtNewPixel * source.weightSum / source.selectedTarget;

    if (!RestirGiFinite(weight) || weight < 0.0f)
    {
        return;
    }

    destination.sampleCount += source.sampleCount;
    destination.weightSum += weight;

    if (weight > 0.0f && u * destination.weightSum < weight)
    {
        destination.direction[0] = source.direction[0];
        destination.direction[1] = source.direction[1];
        destination.direction[2] = source.direction[2];
        destination.direction[3] = source.direction[3];
        destination.radiance[0] = source.radiance[0];
        destination.radiance[1] = source.radiance[1];
        destination.radiance[2] = source.radiance[2];
        destination.radiance[3] = source.radiance[3];
        destination.selectedTarget = targetAtNewPixel;
    }
}

struct RestirGiPairwiseInput
{
    RestirGiReservoir source;
    float shiftedDir[3] = {};
    float shiftedDist = 0.0f;
    float targetAtNewPixel = 0.0f;
    float jacobian = 0.0f;
    float canonicalTargetAtSource = 0.0f;
    float canonicalJacobianToSource = 0.0f;
    uint32_t maxSourceSamples = 0u;
};

struct RestirGiPairwiseContext
{
    RestirGiReservoir reservoir;
    float canonicalMisWeight = 0.0f;
    float canonicalTarget = 0.0f;
    uint32_t canonicalSamples = 0u;
    uint32_t totalNeighborSamples = 0u;
};

inline RestirGiPairwiseContext RestirGiPairwiseBegin(const RestirGiReservoir &canonical,
                                                     uint32_t totalNeighborSamples)
{
    RestirGiPairwiseContext ctx;
    ctx.canonicalMisWeight = (totalNeighborSamples == 0u) ? 1.0f : 0.0f;
    ctx.canonicalTarget = RestirGiIsUsable(canonical) ? canonical.selectedTarget : 0.0f;
    ctx.canonicalSamples = RestirGiHasSamples(canonical) ? canonical.sampleCount : 0u;
    ctx.totalNeighborSamples = totalNeighborSamples;
    return ctx;
}

inline void RestirGiAccumulateCanonicalMis(RestirGiPairwiseContext &ctx,
                                           const RestirGiPairwiseInput &input,
                                           uint32_t clampedSamples)
{
    const float mI = float(clampedSamples);
    const float mOther = float(ctx.totalNeighborSamples);
    const float mC = float(ctx.canonicalSamples);
    const bool hasCanonicalShift =
        RestirGiFinite(input.canonicalTargetAtSource) && input.canonicalTargetAtSource > 0.0f &&
        RestirGiFinite(input.canonicalJacobianToSource) && input.canonicalJacobianToSource > 0.0f;
    const float canonicalAtSrc = hasCanonicalShift
        ? (input.canonicalTargetAtSource * input.canonicalJacobianToSource)
        : 0.0f;
    const float canonDenom = mC * ctx.canonicalTarget + mOther * canonicalAtSrc;
    const float canonPair = (ctx.canonicalTarget > 0.0f && RestirGiFinite(canonDenom) && canonDenom > 0.0f)
        ? ((mC * ctx.canonicalTarget) / canonDenom)
        : 1.0f;
    ctx.canonicalMisWeight += (mI / mOther) * canonPair;
}

inline bool RestirGiShiftInputValid(const RestirGiPairwiseInput &input)
{
    return RestirGiIsUsable(input.source) &&
           RestirGiFinite(input.targetAtNewPixel) && input.targetAtNewPixel > 0.0f &&
           RestirGiFinite(input.jacobian) && input.jacobian > 0.0f;
}

inline void RestirGiAssignSelected(RestirGiReservoir &dst,
                                   const float direction[3],
                                   float distance,
                                   const float radiance[4],
                                   float target)
{
    dst.direction[0] = direction[0];
    dst.direction[1] = direction[1];
    dst.direction[2] = direction[2];
    dst.direction[3] = distance;
    dst.radiance[0] = radiance[0];
    dst.radiance[1] = radiance[1];
    dst.radiance[2] = radiance[2];
    dst.radiance[3] = radiance[3];
    dst.selectedTarget = target;
}

inline bool RestirGiMergeShifted(RestirGiPairwiseContext &ctx,
                                 const RestirGiPairwiseInput &input,
                                 float u)
{
    if (!RestirGiHasSamples(input.source) || input.maxSourceSamples == 0u || ctx.totalNeighborSamples == 0u)
    {
        return false;
    }

    const uint32_t mi = input.source.sampleCount < input.maxSourceSamples
        ? input.source.sampleCount
        : input.maxSourceSamples;
    RestirGiAccumulateCanonicalMis(ctx, input, mi);
    ctx.reservoir.sampleCount += mi;

    if (!RestirGiShiftInputValid(input))
    {
        return false;
    }

    const float pDstShifted = input.targetAtNewPixel * input.jacobian;
    const float pSrc = input.source.selectedTarget;
    const float pairDenom = float(ctx.totalNeighborSamples) * pSrc + float(ctx.canonicalSamples) * pDstShifted;
    const float weight = (RestirGiFinite(pairDenom) && pairDenom > 0.0f)
        ? (((float(mi) * pSrc) / pairDenom) * pDstShifted * RestirGiWeight(input.source))
        : 0.0f;
    if (!RestirGiFinite(weight) || !(weight > 0.0f))
    {
        return false;
    }

    const float prevWeightSum = ctx.reservoir.weightSum;
    ctx.reservoir.weightSum += weight;
    if (prevWeightSum <= 0.0f || u * ctx.reservoir.weightSum < weight)
    {
        RestirGiAssignSelected(ctx.reservoir, input.shiftedDir, input.shiftedDist,
                               input.source.radiance, input.targetAtNewPixel);
        return true;
    }

    return false;
}

inline bool RestirGiPairwiseFinalize(RestirGiPairwiseContext &ctx,
                                     const RestirGiReservoir &canonical,
                                     float u)
{
    bool selectedCanonical = false;

    if (RestirGiHasSamples(canonical))
    {
        ctx.reservoir.sampleCount += canonical.sampleCount;

        if (RestirGiIsUsable(canonical) && RestirGiFinite(ctx.canonicalMisWeight) && ctx.canonicalMisWeight > 0.0f)
        {
            const float weight = ctx.canonicalMisWeight * canonical.selectedTarget * RestirGiWeight(canonical);
            if (RestirGiFinite(weight) && weight > 0.0f)
            {
                const float prevWeightSum = ctx.reservoir.weightSum;
                ctx.reservoir.weightSum += weight;
                if (prevWeightSum <= 0.0f || u * ctx.reservoir.weightSum < weight)
                {
                    RestirGiAssignSelected(ctx.reservoir, canonical.direction, canonical.direction[3],
                                           canonical.radiance, canonical.selectedTarget);
                    selectedCanonical = true;
                }
            }
        }
    }

    if (ctx.reservoir.sampleCount > 0u)
    {
        ctx.reservoir.weightSum *= float(ctx.reservoir.sampleCount);
    }

    return selectedCanonical;
}

inline void RestirGiClampHistory(RestirGiReservoir &reservoir)
{
    RestirGiClampSamples(reservoir, kRestirGiMaxSamples);
}

}
