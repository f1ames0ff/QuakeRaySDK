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
// GPU counterpart of Source/RestirGiReservoir.h: the 48-byte indirect reservoir, the target/pdf
// estimator, the merge identity and the 64-sample history cap. The buffer is indexed by the
// regular render pixel and two history slots; the pass writes the current slot and reads the
// previous one.

#ifndef RESTIR_GI_HLSLI_
#define RESTIR_GI_HLSLI_

#define Q2_GI_RESERVOIR_SLOTS 2u
#define Q2_GI_MAX_SAMPLES 64u

struct ShRestirGiReservoir
{
    float4 direction;
    float4 radiance;
    float  weightSum;
    float  selectedTarget;
    uint   sampleCount;
    uint   pad;
};

[[vk::binding(0, DESC_SET_GI_RESERVOIRS)]]
RWStructuredBuffer<ShRestirGiReservoir> giReservoirs;

#define Q2_GI_MAX_AGE_FRAMES 64u

// The selected sample carries its receiver normal and frame in `pad`: 8+8-bit octahedral normal
// in the low 16 bits, the frame in the high 16. The history merge rejects a sample whose receiver
// normal differs or whose age exceeds Q2_GI_MAX_AGE_FRAMES, which removes the wrong-surface reuse
// the geometric visibility trace alone did not catch.
float2 q2GiOctWrap(const float2 v)
{
    return (1.0 - abs(v.yx)) * float2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
}

float2 q2GiOctEncode(const float3 n)
{
    float3 v = n / max(abs(n.x) + abs(n.y) + abs(n.z), 1e-6);
    return v.z >= 0.0 ? v.xy : q2GiOctWrap(v.xy);
}

float3 q2GiOctDecode(const float2 e)
{
    float3 n = float3(e.x, e.y, 1.0 - abs(e.x) - abs(e.y));

    if (n.z < 0.0)
    {
        n.xy = (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    }

    return normalize(n);
}

uint q2GiPackNormalFrame(const float3 normal, const uint frame)
{
    const float2 e = q2GiOctEncode(normal);
    const uint qx = uint(clamp(e.x * 0.5 + 0.5, 0.0, 1.0) * 255.0 + 0.5);
    const uint qy = uint(clamp(e.y * 0.5 + 0.5, 0.0, 1.0) * 255.0 + 0.5);
    return ((frame & 0xFFFFu) << 16) | (qy << 8) | qx;
}

float3 q2GiUnpackNormal(const uint packed)
{
    const float2 e = float2(float(packed & 0xFFu), float((packed >> 8) & 0xFFu)) / 255.0 * 2.0 - 1.0;
    return q2GiOctDecode(e);
}

uint q2GiUnpackFrame(const uint packed)
{
    return (packed >> 16) & 0xFFFFu;
}

// Refresh the reservoir age while keeping the selected sample's normal. The high 16 bits of
// `pad` are the reservoir's last update, not the sample's origin frame: a long-lived selected
// sample must not age out and reset the temporal accumulation.
// Store the receiver pixel's normal and the current frame. The reservoir belongs to the pixel it
// is written at, so both the main history and the spatial taps validate against the receiver
// normal, not the selected sample's origin normal.
void q2GiUpdateReceiver(inout ShRestirGiReservoir reservoir, const float3 receiverNormal,
                        const uint frame)
{
    reservoir.pad = q2GiPackNormalFrame(receiverNormal, frame);
}

void q2GiTouch(inout ShRestirGiReservoir reservoir, const uint frame)
{
    reservoir.pad = (reservoir.pad & 0xFFFFu) | ((frame & 0xFFFFu) << 16);
}

bool q2GiHistoryValidTol(const ShRestirGiReservoir reservoir, const float3 currentNormal, const float minNormalDot)
{
    const uint age = (globalUniform.frameId - q2GiUnpackFrame(reservoir.pad)) & 0xFFFFu;

    if (age > Q2_GI_MAX_AGE_FRAMES)
    {
        return false;
    }

    const float3 historyNormal = q2GiUnpackNormal(reservoir.pad);
    const float3 normal = normalize(currentNormal);
    return dot(historyNormal, normal) >= minNormalDot;
}

bool q2GiHistoryValid(const ShRestirGiReservoir reservoir, const float3 currentNormal)
{
    return q2GiHistoryValidTol(reservoir, currentNormal, 0.9);
}

bool q2GiHasSamples(const ShRestirGiReservoir reservoir)
{
    return reservoir.sampleCount > 0u && reservoir.sampleCount <= Q2_GI_MAX_SAMPLES;
}

bool q2GiUsable(const ShRestirGiReservoir reservoir)
{
    if (!q2GiHasSamples(reservoir))
    {
        return false;
    }

    if (!isfinite(reservoir.weightSum) || !(reservoir.weightSum > 0.0) ||
        !isfinite(reservoir.selectedTarget) || !(reservoir.selectedTarget > 0.0))
    {
        return false;
    }

    for (int i = 0; i < 3; i++)
    {
        if (!isfinite(reservoir.direction[i]) || !isfinite(reservoir.radiance[i]))
        {
            return false;
        }
    }

    if (!isfinite(reservoir.direction.w) || reservoir.direction.w < 0.0)
    {
        return false;
    }

    const float3 direction = reservoir.direction.xyz;
    return dot(direction, direction) > 0.0;
}

float q2GiWeight(const ShRestirGiReservoir reservoir)
{
    if (!q2GiUsable(reservoir))
    {
        return 0.0;
    }

    return reservoir.weightSum / (float(reservoir.sampleCount) * reservoir.selectedTarget);
}

float q2GiTarget(const float3 radiance, const float3 receiverNormal, const float3 sampleDirection)
{
    if (!all(isfinite(radiance)))
    {
        return 0.0;
    }

    const float luminance = getLuminance(radiance);
    const float cosTheta = dot(receiverNormal, sampleDirection);

    if (!isfinite(luminance) || !isfinite(cosTheta) || !(luminance > 0.0) || !(cosTheta > 0.0))
    {
        return 0.0;
    }

    return luminance * cosTheta;
}

void q2GiAddSampleWithNormal(inout ShRestirGiReservoir reservoir,
                             const float3 direction, const float distance, const float3 radiance,
                             const float3 sampleNormal, const bool hasSampleNormal,
                             const float weight, const float target, const float u);

void q2GiAddSample(inout ShRestirGiReservoir reservoir,
                   const float3 direction, const float distance, const float3 radiance,
                   const float weight, const float target, const float u)
{
    q2GiAddSampleWithNormal(reservoir, direction, distance, radiance, float3(0.0, 0.0, 0.0), false,
                            weight, target, u);
}

float q2GiPackSampleNormal(const float3 normal)
{
    const float lenSq = dot(normal, normal);
    if (!isfinite(lenSq) || !(lenSq > 1e-12))
    {
        return 0.0;
    }

    const float2 e = q2GiOctEncode(normal * rsqrt(lenSq));
    const uint qx = uint(clamp(e.x * 0.5 + 0.5, 0.0, 1.0) * 255.0 + 0.5);
    const uint qy = uint(clamp(e.y * 0.5 + 0.5, 0.0, 1.0) * 255.0 + 0.5);
    return float(0x10000u | (qy << 8u) | qx);
}

bool q2GiUnpackSampleNormal(const float packedFloat, out float3 outNormal)
{
    outNormal = float3(0.0, 0.0, 1.0);
    if (!isfinite(packedFloat) || packedFloat < 65536.0 || packedFloat > 131071.5)
    {
        return false;
    }

    const uint packed = uint(packedFloat + 0.5);
    if ((packed & 0x10000u) == 0u)
    {
        return false;
    }

    const float2 e = float2(float(packed & 0xFFu), float((packed >> 8u) & 0xFFu)) / 255.0 * 2.0 - 1.0;
    outNormal = q2GiOctDecode(e);
    return true;
}

void q2GiAddSampleWithNormal(inout ShRestirGiReservoir reservoir,
                             const float3 direction, const float distance, const float3 radiance,
                             const float3 sampleNormal, const bool hasSampleNormal,
                             const float weight, const float target, const float u)
{
    float safeWeight = weight;
    float safeTarget = target;

    if (!isfinite(safeWeight) || safeWeight < 0.0)
    {
        safeWeight = 0.0;
    }
    if (!isfinite(safeTarget) || safeTarget < 0.0)
    {
        safeTarget = 0.0;
    }

    reservoir.sampleCount += 1u;
    reservoir.weightSum += safeWeight;

    if (safeWeight > 0.0 && safeTarget > 0.0 && u * reservoir.weightSum < safeWeight)
    {
        reservoir.direction = float4(direction, distance);
        reservoir.radiance = float4(radiance, hasSampleNormal ? q2GiPackSampleNormal(sampleNormal) : 0.0);
        reservoir.selectedTarget = safeTarget;
    }
}

void q2GiClampSamples(inout ShRestirGiReservoir reservoir, const uint maxSamples)
{
    if (maxSamples == 0u || reservoir.sampleCount <= maxSamples)
    {
        return;
    }

    const float scale = float(maxSamples) / float(reservoir.sampleCount);
    reservoir.sampleCount = maxSamples;
    reservoir.weightSum *= scale;
}

float q2GiShiftJacobian(const float3 dstPos, const float3 srcPos, const ShRestirGiReservoir src,
                        out float3 outDirToSample, out float outDistToSample)
{
    outDirToSample = src.direction.xyz;
    outDistToSample = src.direction.w;

    if (!(src.direction.w > 1e-4) || !q2GiUsable(src))
    {
        return 0.0;
    }

    float3 sampleNormal;
    if (src.direction.w >= globalUniform.rayLength * 0.5 ||
        !q2GiUnpackSampleNormal(src.radiance.w, sampleNormal))
    {
        return 1.0;
    }

    const float3 samplePos = srcPos + src.direction.xyz * src.direction.w;
    const float3 delta = samplePos - dstPos;
    const float distSq = dot(delta, delta);
    if (!isfinite(distSq) || !(distSq > 1e-6))
    {
        return 0.0;
    }

    const float distToSample = sqrt(distSq);
    const float3 dirToSample = delta / distToSample;
    const float cosSrc = dot(sampleNormal, -src.direction.xyz);
    const float cosDst = dot(sampleNormal, -dirToSample);

    if (!(cosSrc > 1e-4) || !(cosDst > 1e-4))
    {
        return 0.0;
    }

    const float jacobian = (cosDst / cosSrc) * ((src.direction.w * src.direction.w) / distSq);
    // Symmetric acceptance bounds [0.25, 4.0] preserve exact reciprocity
    // (J_{i->q} in [0.25, 4.0] iff J_{q->i} = 1 / J_{i->q} in [0.25, 4.0]) with zero clamp bias.
    if (!isfinite(jacobian) || jacobian < 0.25 || jacobian > 4.0)
    {
        return 0.0;
    }

    outDirToSample = dirToSample;
    outDistToSample = distToSample;
    return jacobian;
}

void q2GiMerge(inout ShRestirGiReservoir destination,
               const ShRestirGiReservoir source,
               const float targetAtNewPixel, const float u)
{
    if (!q2GiUsable(source) || !isfinite(targetAtNewPixel) || !(targetAtNewPixel > 0.0))
    {
        return;
    }

    const float weight = targetAtNewPixel * source.weightSum / source.selectedTarget;

    if (!isfinite(weight) || weight < 0.0)
    {
        return;
    }

    destination.sampleCount += source.sampleCount;
    destination.weightSum += weight;

    if (weight > 0.0 && u * destination.weightSum < weight)
    {
        destination.direction = source.direction;
        destination.radiance = source.radiance;
        destination.selectedTarget = targetAtNewPixel;
    }
}

struct ShRestirGiPairwiseInput
{
    ShRestirGiReservoir source;
    float3 shiftedDir;
    float  shiftedDist;
    float  targetAtNewPixel;
    float  jacobian;
    float  canonicalTargetAtSource;
    float  canonicalJacobianToSource;
    uint   maxSourceSamples;
};

struct ShRestirGiPairwiseContext
{
    ShRestirGiReservoir reservoir;
    float               canonicalMisWeight;
    float               canonicalTarget;
    uint                canonicalSamples;
    uint                totalNeighborSamples;
};

ShRestirGiPairwiseContext q2GiPairwiseBegin(const ShRestirGiReservoir canonical,
                                            const uint totalNeighborSamples)
{
    ShRestirGiPairwiseContext ctx;
    ctx.reservoir = (ShRestirGiReservoir)0;
    ctx.canonicalMisWeight = (totalNeighborSamples == 0u) ? 1.0 : 0.0;
    ctx.canonicalTarget = q2GiUsable(canonical) ? canonical.selectedTarget : 0.0;
    ctx.canonicalSamples = q2GiHasSamples(canonical) ? canonical.sampleCount : 0u;
    ctx.totalNeighborSamples = totalNeighborSamples;
    return ctx;
}

// GRIS defensive pairwise MIS merge for a surface-matched neighbor reservoir.
// Partition of unity holds for every sample y in the destination domain:
//   m_i(y) = (M_i * p_i(x_i)) / (M_other * p_i(x_i) + M_c * p_q(y) * J_{i->q})
//   m_c(y) = sum_i (M_i / M_other) * (M_c * p_q(y)) / (M_c * p_q(y) + M_other * p_i(T_{q->i}(y)) * J_{q->i})
// Occluded/zero-weight neighbors with sampleCount > 0 still account for their M_i and canonical MIS share.
bool q2GiMergeShifted(inout ShRestirGiPairwiseContext ctx,
                      const ShRestirGiPairwiseInput input,
                      const float u)
{
    if (!q2GiHasSamples(input.source) || input.maxSourceSamples == 0u || ctx.totalNeighborSamples == 0u)
    {
        return false;
    }

    const uint mi = min(input.source.sampleCount, input.maxSourceSamples);
    const float m_i = float(mi);
    const float m_other = float(ctx.totalNeighborSamples);
    const float m_c = float(ctx.canonicalSamples);

    const float canonicalAtSrc =
        (isfinite(input.canonicalTargetAtSource) && input.canonicalTargetAtSource > 0.0 &&
         isfinite(input.canonicalJacobianToSource) && input.canonicalJacobianToSource > 0.0)
        ? (input.canonicalTargetAtSource * input.canonicalJacobianToSource)
        : 0.0;
    const float canonDenom = m_c * ctx.canonicalTarget + m_other * canonicalAtSrc;
    const float canonPair = (ctx.canonicalTarget > 0.0 && isfinite(canonDenom) && canonDenom > 0.0)
        ? ((m_c * ctx.canonicalTarget) / canonDenom)
        : 1.0;
    ctx.canonicalMisWeight += (m_i / m_other) * canonPair;
    ctx.reservoir.sampleCount += mi;

    if (!q2GiUsable(input.source) ||
        !isfinite(input.targetAtNewPixel) || !(input.targetAtNewPixel > 0.0) ||
        !isfinite(input.jacobian) || !(input.jacobian > 0.0))
    {
        return false;
    }

    const float pDstShifted = input.targetAtNewPixel * input.jacobian;
    const float pSrc = input.source.selectedTarget;
    const float pairDenom = m_other * pSrc + m_c * pDstShifted;
    if (!isfinite(pairDenom) || !(pairDenom > 0.0))
    {
        return false;
    }

    const float misWeight = (m_i * pSrc) / pairDenom;
    const float weight = misWeight * pDstShifted * q2GiWeight(input.source);
    if (!isfinite(weight) || !(weight > 0.0))
    {
        return false;
    }

    const float prevWeightSum = ctx.reservoir.weightSum;
    ctx.reservoir.weightSum += weight;
    if (prevWeightSum <= 0.0 || u * ctx.reservoir.weightSum < weight)
    {
        ctx.reservoir.direction = float4(input.shiftedDir, input.shiftedDist);
        ctx.reservoir.radiance = input.source.radiance;
        ctx.reservoir.selectedTarget = input.targetAtNewPixel;
        return true;
    }

    return false;
}

bool q2GiPairwiseFinalize(inout ShRestirGiPairwiseContext ctx,
                          const ShRestirGiReservoir canonical,
                          const float u)
{
    bool selectedCanonical = false;

    if (q2GiHasSamples(canonical))
    {
        ctx.reservoir.sampleCount += canonical.sampleCount;

        if (q2GiUsable(canonical) && isfinite(ctx.canonicalMisWeight) && ctx.canonicalMisWeight > 0.0)
        {
            const float weight = ctx.canonicalMisWeight * canonical.selectedTarget * q2GiWeight(canonical);
            if (isfinite(weight) && weight > 0.0)
            {
                const float prevWeightSum = ctx.reservoir.weightSum;
                ctx.reservoir.weightSum += weight;
                if (prevWeightSum <= 0.0 || u * ctx.reservoir.weightSum < weight)
                {
                    ctx.reservoir.direction = canonical.direction;
                    ctx.reservoir.radiance = canonical.radiance;
                    ctx.reservoir.selectedTarget = canonical.selectedTarget;
                    selectedCanonical = true;
                }
            }
        }
    }

    // Store normalized GRIS weightSum scaled by sampleCount so q2GiWeight(r) = weightSum / (M * target)
    // and q2GiClampSamples(r, cap) preserve the exact unbiased contribution weight W.
    if (ctx.reservoir.sampleCount > 0u)
    {
        ctx.reservoir.weightSum *= float(ctx.reservoir.sampleCount);
    }

    return selectedCanonical;
}

void q2GiClampHistory(inout ShRestirGiReservoir reservoir)
{
    q2GiClampSamples(reservoir, Q2_GI_MAX_SAMPLES);
}

bool q2GiSurfaceMatches(const Surface previous, const Surface current, const bool isSplitSurface)
{
    const bool isDynamic =
        ((current.instCustomIndex & uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC)) != 0u) &&
        ((previous.instCustomIndex & uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC)) != 0u);
    const float3 delta = previous.position - current.position;
    const float distanceToCamera = length(current.position - globalUniform.cameraPosition.xyz);
    const float tolerance = isSplitSurface
        ? (0.35 + 0.05 * distanceToCamera)
        : (isDynamic ? (0.08 + 0.005 * distanceToCamera) : (0.05 + 0.002 * distanceToCamera));

    if (!isfinite(tolerance) || dot(delta, delta) > tolerance * tolerance)
    {
        return false;
    }

    const float previousLengthSq = dot(previous.normalGeom, previous.normalGeom);
    const float currentLengthSq = dot(current.normalGeom, current.normalGeom);

    if (!(previousLengthSq > 1e-8) || !(currentLengthSq > 1e-8))
    {
        return false;
    }

    const float minDot = (isSplitSurface || isDynamic) ? 0.75 : 0.9;
    return dot(previous.normalGeom * rsqrt(previousLengthSq),
               current.normalGeom * rsqrt(currentLengthSq)) > minDot;
}

bool q2GiIsHalfRes()
{
    return globalUniform.giBounceRays.x >= 0.25 && globalUniform.giBounceRays.x < 0.75;
}

uint q2GiReservoirRows()
{
    const uint height = uint(globalUniform.renderHeight);
    return q2GiIsHalfRes() ? ((height + 1u) / 2u) : height;
}

uint q2GiPixelIndex(const int2 regularPix)
{
    const uint width = uint(globalUniform.renderWidth);
    const uint rows = q2GiReservoirRows();
    const uint x = min(uint(max(regularPix.x, 0)), width - 1u);
    uint y = min(uint(max(regularPix.y, 0)), uint(globalUniform.renderHeight) - 1u);

    if (q2GiIsHalfRes())
    {
        y >>= 1;
    }

    return min(y, rows - 1u) * width + x;
}

uint q2GiSlotBase(const uint slot)
{
    return slot * uint(globalUniform.renderWidth) * q2GiReservoirRows();
}

#endif
