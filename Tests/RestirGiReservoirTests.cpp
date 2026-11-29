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

#include "RestirGiReservoir.h"

#include <cmath>
#include <cstdint>
#include <cstdio>

namespace
{

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition, ...)                          \
    do                                                 \
    {                                                  \
        g_checks++;                                    \
        if (!(condition))                              \
        {                                              \
            g_failures++;                              \
            std::printf("FAIL: ");                     \
            std::printf(__VA_ARGS__);                  \
            std::printf("\n");                         \
        }                                              \
    } while (0)

void TestLayout()
{
    CHECK(sizeof(qray::RestirGiReservoir) == 48u, "the reservoir stays at 48 bytes");
    CHECK(qray::kRestirGiMaxSamples == 64u, "history caps at 64 source samples");
}

void TestEmpty()
{
    qray::RestirGiReservoir reservoir;
    CHECK(!qray::RestirGiIsUsable(reservoir), "an empty reservoir is not usable");
    CHECK(qray::RestirGiWeight(reservoir) == 0.0f, "an empty reservoir has zero weight");
}

void TestSingleSample()
{
    qray::RestirGiReservoir reservoir;
    const float direction[3] = { 0.0f, 1.0f, 0.0f };
    const float radiance[3] = { 2.0f, 3.0f, 4.0f };

    qray::RestirGiAddSample(reservoir, direction, 128.0f, radiance, 0.5f, 0.5f, 0.25f);

    CHECK(qray::RestirGiIsUsable(reservoir), "a valid sample makes the reservoir usable");
    CHECK(reservoir.sampleCount == 1u, "one source sample");
    CHECK(reservoir.direction[0] == 0.0f && reservoir.direction[1] == 1.0f &&
              reservoir.direction[2] == 0.0f && reservoir.direction[3] == 128.0f,
          "the selected direction and distance round-trip");
    CHECK(reservoir.radiance[0] == 2.0f && reservoir.radiance[1] == 3.0f &&
              reservoir.radiance[2] == 4.0f,
          "the selected radiance round-trips");
    CHECK(qray::RestirGiWeight(reservoir) == 1.0f, "W = sum / (M * target) = 1");
}

void TestRepresentativePick()
{
    qray::RestirGiReservoir reservoir;
    const float left[3] = { -1.0f, 0.0f, 0.0f };
    const float right[3] = { 1.0f, 0.0f, 0.0f };
    const float radiance[3] = { 1.0f, 1.0f, 1.0f };

    qray::RestirGiAddSample(reservoir, left, 10.0f, radiance, 1.0f, 1.0f, 0.5f);
    qray::RestirGiAddSample(reservoir, right, 20.0f, radiance, 1.0f, 1.0f, 0.9f);

    CHECK(reservoir.sampleCount == 2u, "two source samples");
    CHECK(reservoir.weightSum == 2.0f, "the weights accumulate");
    CHECK(reservoir.direction[0] == -1.0f, "u = 0.9 keeps the first representative");
    CHECK(qray::RestirGiWeight(reservoir) == 1.0f, "W is 2 / (2 * 1)");

    qray::RestirGiReservoir second;
    qray::RestirGiAddSample(second, left, 10.0f, radiance, 1.0f, 1.0f, 0.5f);
    qray::RestirGiAddSample(second, right, 20.0f, radiance, 1.0f, 1.0f, 0.1f);

    CHECK(second.direction[0] == 1.0f, "u = 0.1 switches to the second representative");
}

void TestNormalAgeValidation()
{
    const float up[3] = { 0.0f, 0.0f, 1.0f };
    const float down[3] = { 0.0f, 0.0f, -1.0f };
    const float tilted[3] = { 0.0f, 0.3f, 0.9539392f };

    const uint32_t packed = qray::RestirGiPackNormalFrame(up, 100u);
    CHECK(qray::RestirGiUnpackFrame(packed) == 100u, "the frame round-trips");

    float decoded[3];
    qray::RestirGiUnpackNormal(packed, decoded);
    CHECK(decoded[2] > 0.99f, "the octahedral normal round-trips");

    qray::RestirGiReservoir reservoir;
    reservoir.pad = packed;
    CHECK(qray::RestirGiHistoryValid(reservoir, up, 100u), "same normal and frame is valid");
    CHECK(qray::RestirGiHistoryValid(reservoir, tilted, 110u), "a 17 degree tilt is valid");
    CHECK(!qray::RestirGiHistoryValid(reservoir, down, 100u), "an opposite normal is rejected");
    CHECK(!qray::RestirGiHistoryValid(reservoir, up, 100u + qray::kRestirGiMaxAgeFrames + 1u),
          "an old frame is rejected");

    const float side[3] = { 1.0f, 0.0f, 0.0f };
    const uint32_t sidePacked = qray::RestirGiPackNormalFrame(side, 100u);
    reservoir.pad = sidePacked;
    qray::RestirGiUnpackNormal(sidePacked, decoded);
    CHECK(decoded[0] > 0.99f, "a side normal round-trips");
}

void TestAgeTouch()
{
    const float up[3] = { 0.0f, 0.0f, 1.0f };
    qray::RestirGiReservoir reservoir;
    reservoir.pad = qray::RestirGiPackNormalFrame(up, 5u);

    qray::RestirGiTouch(reservoir, 100u);
    CHECK(qray::RestirGiUnpackFrame(reservoir.pad) == 100u, "touch refreshes the frame");

    float decoded[3];
    qray::RestirGiUnpackNormal(reservoir.pad, decoded);
    CHECK(decoded[2] > 0.99f, "touch keeps the packed normal");

    CHECK(qray::RestirGiHistoryValid(reservoir, up, 110u), "a touched reservoir stays valid");
    CHECK(!qray::RestirGiHistoryValid(reservoir, up, 100u + qray::kRestirGiMaxAgeFrames + 1u),
          "the refreshed age still expires");
}

void TestReceiverNormal()
{
    const float up[3] = { 0.0f, 0.0f, 1.0f };
    const float tilted[3] = { 0.0f, 0.6f, 0.8f };
    qray::RestirGiReservoir reservoir;

    qray::RestirGiUpdateReceiver(reservoir, up, 5u);
    CHECK(qray::RestirGiHistoryValid(reservoir, up, 6u), "the receiver normal validates at the next frame");

    qray::RestirGiUpdateReceiver(reservoir, tilted, 100u);

    float decoded[3];
    qray::RestirGiUnpackNormal(reservoir.pad, decoded);
    CHECK(decoded[1] > 0.55f, "the update replaces the receiver normal");
    CHECK(qray::RestirGiUnpackFrame(reservoir.pad) == 100u, "the update refreshes the frame");
    CHECK(qray::RestirGiHistoryValid(reservoir, tilted, 110u), "the new normal validates");
    CHECK(!qray::RestirGiHistoryValid(reservoir, up, 110u), "the old normal is rejected");
}

void TestMerge()
{
    qray::RestirGiReservoir source;
    const float direction[3] = { 0.0f, 0.0f, 1.0f };
    const float radiance[3] = { 0.25f, 0.5f, 0.75f };

    qray::RestirGiAddSample(source, direction, 64.0f, radiance, 1.0f, 1.0f, 0.5f);
    qray::RestirGiAddSample(source, direction, 64.0f, radiance, 1.0f, 1.0f, 0.9f);
    qray::RestirGiClampHistory(source);

    qray::RestirGiReservoir destination;
    qray::RestirGiMerge(destination, source, 2.0f, 0.25f);

    CHECK(destination.sampleCount == 2u, "the merge adds the whole source count");
    CHECK(destination.weightSum == 4.0f, "the merge weight is target(y) * sum / target(x)");
    CHECK(destination.selectedTarget == 2.0f, "the merged representative uses the new target");
    CHECK(destination.direction[2] == 1.0f, "the merged direction is the selected source");
    CHECK(qray::RestirGiWeight(destination) == 1.0f, "W = 4 / (2 * 2)");
}

void TestRejectsBadSources()
{
    qray::RestirGiReservoir destination;
    qray::RestirGiReservoir empty;
    qray::RestirGiMerge(destination, empty, 1.0f, 0.5f);

    CHECK(destination.sampleCount == 0u, "an empty source adds nothing");

    qray::RestirGiReservoir source;
    const float direction[3] = { 1.0f, 0.0f, 0.0f };
    const float radiance[3] = { 1.0f, 1.0f, 1.0f };
    qray::RestirGiAddSample(source, direction, 1.0f, radiance, 1.0f, 1.0f, 0.5f);

    qray::RestirGiMerge(destination, source, 0.0f, 0.5f);
    CHECK(destination.sampleCount == 0u, "a zero target at the new pixel adds nothing");

    qray::RestirGiMerge(destination, source, NAN, 0.5f);
    CHECK(destination.sampleCount == 0u, "a non-finite target adds nothing");
}

void TestClampHistory()
{
    qray::RestirGiReservoir reservoir;
    const float direction[3] = { 0.0f, 1.0f, 0.0f };
    const float radiance[3] = { 1.0f, 1.0f, 1.0f };

    qray::RestirGiAddSample(reservoir, direction, 1.0f, radiance, 1.0f, 1.0f, 0.5f);
    reservoir.sampleCount = 100u;
    reservoir.weightSum = 100.0f;

    const float before = reservoir.weightSum / (float(reservoir.sampleCount) * reservoir.selectedTarget);
    qray::RestirGiClampHistory(reservoir);

    CHECK(reservoir.sampleCount == qray::kRestirGiMaxSamples, "the count is capped");
    CHECK(std::fabs(reservoir.weightSum - 64.0f) < 1e-6f, "the weight sum scales with the cap");
    CHECK(std::fabs(qray::RestirGiWeight(reservoir) - before) < 1e-6f, "W is unchanged by the cap");
}

void TestNonFiniteSample()
{
    qray::RestirGiReservoir reservoir;
    const float direction[3] = { 0.0f, 1.0f, 0.0f };
    const float radiance[3] = { 1.0f, 1.0f, 1.0f };

    qray::RestirGiAddSample(reservoir, direction, 1.0f, radiance, INFINITY, 1.0f, 0.5f);
    CHECK(reservoir.sampleCount == 1u, "the sample count still advances");
    CHECK(reservoir.weightSum == 0.0f, "a non-finite weight is clamped to zero");

    qray::RestirGiAddSample(reservoir, direction, 1.0f, radiance, 0.0f, 0.0f, 0.5f);
    CHECK(reservoir.weightSum == 0.0f, "a zero target adds no weight");
}

void TestTargetFunction()
{
    const float normal[3] = { 0.0f, 0.0f, 1.0f };
    const float frontDir[3] = { 0.0f, 0.6f, 0.8f };
    const float orthogonalDir[3] = { 1.0f, 0.0f, 0.0f };
    const float backDir[3] = { 0.0f, 0.0f, -1.0f };
    const float radiance[3] = { 1.0f, 2.0f, 3.0f };

    const float expectedLum = 0.2125f * 1.0f + 0.7154f * 2.0f + 0.0721f * 3.0f;
    const float target = qray::RestirGiTarget(radiance, normal, frontDir);
    CHECK(std::fabs(target - expectedLum * 0.8f) < 1e-6f,
          "target must equal luminance times positive cosine term");

    CHECK(qray::RestirGiTarget(radiance, normal, orthogonalDir) == 0.0f,
          "orthogonal direction must have zero target");
    CHECK(qray::RestirGiTarget(radiance, normal, backDir) == 0.0f,
          "back-facing direction must have zero target");

    const float zeroRad[3] = { 0.0f, 0.0f, 0.0f };
    const float negRad[3] = { -1.0f, 0.0f, 0.0f };
    const float nanRad[3] = { NAN, 1.0f, 1.0f };
    CHECK(qray::RestirGiTarget(zeroRad, normal, frontDir) == 0.0f, "zero radiance gives zero target");
    CHECK(qray::RestirGiTarget(negRad, normal, frontDir) == 0.0f, "negative radiance gives zero target");
    CHECK(qray::RestirGiTarget(nanRad, normal, frontDir) == 0.0f, "non-finite radiance gives zero target");
}

void TestSingleSampleWeightMatchesOneOverPdf()
{
    const float normal[3] = { 0.0f, 0.0f, 1.0f };
    const float dir[3] = { 0.0f, 0.6f, 0.8f };
    const float radiance[3] = { 2.0f, 3.0f, 4.0f };
    const float oneOverPdf = 3.5f;

    const float target = qray::RestirGiTarget(radiance, normal, dir);
    qray::RestirGiReservoir reservoir;
    reservoir.radiance[3] = 99.0f;
    qray::RestirGiAddSample(reservoir, dir, 12.0f, radiance, target * oneOverPdf, target, 0.0f);

    CHECK(reservoir.radiance[3] == 0.0f, "radiance[3] must stay zeroed padding");
    CHECK(std::fabs(qray::RestirGiWeight(reservoir) - oneOverPdf) < 1e-5f,
          "single-sample W must reproduce oneOverSourcePdf without storing 1/pdf in radiance[3]");
}

void TestTemporalSpatialMergeEstimatorW()
{
    const float normalA[3] = { 0.0f, 0.0f, 1.0f };
    const float dirA[3] = { 0.0f, 0.0f, 1.0f };
    const float radA[3] = { 4.0f, 4.0f, 4.0f };
    const float oneOverPdfA = 2.0f;
    const float targetA = qray::RestirGiTarget(radA, normalA, dirA);

    qray::RestirGiReservoir history;
    qray::RestirGiAddSample(history, dirA, 5.0f, radA, targetA * oneOverPdfA, targetA, 0.0f);

    const float normalB[3] = { 0.0f, 0.6f, 0.8f };
    const float dirB[3] = { 0.0f, 0.6f, 0.8f };
    const float radB[3] = { 2.0f, 2.0f, 2.0f };
    const float oneOverPdfB = 5.0f;
    const float targetB = qray::RestirGiTarget(radB, normalB, dirB);

    qray::RestirGiReservoir current;
    qray::RestirGiAddSample(current, dirB, 7.0f, radB, targetB * oneOverPdfB, targetB, 0.0f);

    const float historyTargetAtB = qray::RestirGiTarget(history.radiance, normalB, history.direction);
    qray::RestirGiMerge(current, history, historyTargetAtB, 0.0f);

    const float expectedW = 0.5f * (oneOverPdfA + (targetB / historyTargetAtB) * oneOverPdfB);
    CHECK(current.sampleCount == 2u, "merge must accumulate both sample counts");
    CHECK(current.direction[2] == 1.0f && current.radiance[3] == 0.0f,
          "u = 0 picks history sample and preserves zero padding");
    CHECK(std::fabs(qray::RestirGiWeight(current) - expectedW) < 1e-5f,
          "combined W must reflect source PDFs across differing receiver normals without radiance[3]");

    qray::RestirGiReservoir sameCurr;
    const float sameTarget = qray::RestirGiTarget(radA, normalA, dirA);
    qray::RestirGiAddSample(sameCurr, dirA, 5.0f, radA, sameTarget * oneOverPdfB, sameTarget, 0.0f);
    qray::RestirGiMerge(sameCurr, history, sameTarget, 0.0f);
    CHECK(std::fabs(qray::RestirGiWeight(sameCurr) - 0.5f * (oneOverPdfA + oneOverPdfB)) < 1e-5f,
          "equal-target merge must average the two 1/pdf estimators");
}

void TestPackUnpackSampleNormal()
{
    const float diag[3] = { 0.36f, -0.48f, 0.8f };
    const float packed = qray::RestirGiPackSampleNormal(diag);
    CHECK(packed >= 65536.0f && packed <= 131071.5f, "packed sample normal uses the 0x10000 valid tag");

    float unpacked[3] = {};
    CHECK(qray::RestirGiUnpackSampleNormal(packed, unpacked), "packed sample normal unpacks cleanly");
    const float dotVal = diag[0] * unpacked[0] + diag[1] * unpacked[1] + diag[2] * unpacked[2];
    CHECK(dotVal > 0.995f, "unpacked sample normal matches original direction");

    const float zeroNormal[3] = { 0.0f, 0.0f, 0.0f };
    const float nanNormal[3] = { NAN, 0.0f, 1.0f };
    CHECK(qray::RestirGiPackSampleNormal(zeroNormal) == 0.0f, "zero normal packs as absent");
    CHECK(qray::RestirGiPackSampleNormal(nanNormal) == 0.0f, "NaN normal packs as absent");
    CHECK(!qray::RestirGiUnpackSampleNormal(0.0f, unpacked), "zero float unpacks as absent");
    CHECK(!qray::RestirGiUnpackSampleNormal(NAN, unpacked), "NaN float unpacks as absent");

    qray::RestirGiSampleInput sample;
    sample.direction[0] = 0.0f;
    sample.direction[1] = 0.0f;
    sample.direction[2] = 1.0f;
    sample.distance = 4.0f;
    sample.radiance[0] = 1.0f;
    sample.radiance[1] = 2.0f;
    sample.radiance[2] = 3.0f;
    sample.sampleNormal[0] = 0.0f;
    sample.sampleNormal[1] = 0.0f;
    sample.sampleNormal[2] = -1.0f;
    sample.hasSampleNormal = true;
    sample.weight = 2.0f;
    sample.target = 1.0f;

    qray::RestirGiReservoir src;
    qray::RestirGiAddSampleWithNormal(src, sample, 0.0f);
    CHECK(qray::RestirGiUnpackSampleNormal(src.radiance[3], unpacked) && unpacked[2] < -0.99f,
          "AddSampleWithNormal stores the packed hit-surface normal in radiance[3]");

    qray::RestirGiReservoir dst;
    qray::RestirGiMerge(dst, src, 1.5f, 0.0f);
    CHECK(dst.radiance[3] == src.radiance[3], "RestirGiMerge preserves radiance[3] packed normal");
}

void TestShiftJacobian()
{
    const float srcPos[3] = { 0.0f, 0.0f, 0.0f };
    const float dstPos[3] = { 1.0f, 0.0f, 0.0f };
    const float hitNormal[3] = { 0.0f, 0.0f, -1.0f };

    qray::RestirGiSampleInput sample;
    sample.direction[0] = 0.0f;
    sample.direction[1] = 0.0f;
    sample.direction[2] = 1.0f;
    sample.distance = 2.0f;
    sample.radiance[0] = 2.0f;
    sample.radiance[1] = 2.0f;
    sample.radiance[2] = 2.0f;
    sample.sampleNormal[0] = hitNormal[0];
    sample.sampleNormal[1] = hitNormal[1];
    sample.sampleNormal[2] = hitNormal[2];
    sample.hasSampleNormal = true;
    sample.weight = 2.0f;
    sample.target = 2.0f;

    qray::RestirGiReservoir src;
    qray::RestirGiAddSampleWithNormal(src, sample, 0.0f);

    const qray::RestirGiShiftResult fwd = qray::RestirGiShiftJacobian(dstPos, srcPos, src, 1000.0f);
    const float expectedDist = std::sqrt(5.0f);
    const float expectedCosDst = 2.0f / expectedDist;
    const float expectedJ = expectedCosDst * (4.0f / 5.0f);
    CHECK(std::fabs(fwd.distance - expectedDist) < 1e-4f, "shifted distance matches hit point geometry");
    CHECK(std::fabs(fwd.jacobian - expectedJ) < 1e-3f, "forward shift Jacobian matches exact solid-angle ratio");

    qray::RestirGiSampleInput dstSample = sample;
    dstSample.direction[0] = fwd.direction[0];
    dstSample.direction[1] = fwd.direction[1];
    dstSample.direction[2] = fwd.direction[2];
    dstSample.distance = fwd.distance;
    qray::RestirGiReservoir dst;
    qray::RestirGiAddSampleWithNormal(dst, dstSample, 0.0f);

    const qray::RestirGiShiftResult inv = qray::RestirGiShiftJacobian(srcPos, dstPos, dst, 1000.0f);
    CHECK(std::fabs(fwd.jacobian * inv.jacobian - 1.0f) < 1e-2f,
          "shift Jacobian is reciprocal without clamping distortion in [0.25, 4.0]");

    qray::RestirGiReservoir skySrc = src;
    skySrc.direction[3] = 900.0f;
    const qray::RestirGiShiftResult skyShift = qray::RestirGiShiftJacobian(dstPos, srcPos, skySrc, 1000.0f);
    CHECK(skyShift.jacobian == 1.0f, "sky samples use unit directional shift Jacobian");

    const float farDst[3] = { 10.0f, 0.0f, 0.0f };
    const qray::RestirGiShiftResult outOfRange = qray::RestirGiShiftJacobian(farDst, srcPos, src, 1000.0f);
    CHECK(outOfRange.jacobian == 0.0f, "extreme Jacobian outside [0.25, 4.0] is rejected");
}

void TestPairwiseMisEqualDomains()
{
    const float dir[3] = { 0.0f, 0.0f, 1.0f };
    const float rad[3] = { 2.0f, 2.0f, 2.0f };
    const float target = 2.0f;

    qray::RestirGiReservoir canonical;
    qray::RestirGiAddSample(canonical, dir, 5.0f, rad, target * 3.0f, target, 0.0f);

    qray::RestirGiReservoir temporal;
    qray::RestirGiAddSample(temporal, dir, 5.0f, rad, target * 1.5f, target, 0.0f);
    temporal.sampleCount = 12u;
    temporal.weightSum = 12.0f * target * 1.5f;

    qray::RestirGiReservoir spatial0;
    qray::RestirGiAddSample(spatial0, dir, 5.0f, rad, target * 4.0f, target, 0.0f);
    spatial0.sampleCount = 3u;
    spatial0.weightSum = 3.0f * target * 4.0f;

    qray::RestirGiReservoir spatial1;
    qray::RestirGiAddSample(spatial1, dir, 5.0f, rad, target * 2.0f, target, 0.0f);
    spatial1.sampleCount = 3u;
    spatial1.weightSum = 3.0f * target * 2.0f;

    const auto makeInput = [&](const qray::RestirGiReservoir &src, uint32_t maxM)
    {
        qray::RestirGiPairwiseInput inp;
        inp.source = src;
        inp.shiftedDir[0] = dir[0];
        inp.shiftedDir[1] = dir[1];
        inp.shiftedDir[2] = dir[2];
        inp.shiftedDist = 5.0f;
        inp.targetAtNewPixel = target;
        inp.jacobian = 1.0f;
        inp.canonicalTargetAtSource = target;
        inp.canonicalJacobianToSource = 1.0f;
        inp.maxSourceSamples = maxM;
        return inp;
    };

    qray::RestirGiPairwiseContext ctx = qray::RestirGiPairwiseBegin(canonical, 18u);
    CHECK(qray::RestirGiMergeShifted(ctx, makeInput(temporal, 12u), 0.0f), "first neighbor wins initial draw");
    qray::RestirGiMergeShifted(ctx, makeInput(spatial0, 3u), 0.99f);
    qray::RestirGiMergeShifted(ctx, makeInput(spatial1, 3u), 0.99f);
    CHECK(!qray::RestirGiPairwiseFinalize(ctx, canonical, 0.99f), "high u retains selected neighbor");

    const float expectedW = (12.0f * 1.5f + 3.0f * 4.0f + 3.0f * 2.0f + 1.0f * 3.0f) / 19.0f;
    CHECK(ctx.reservoir.sampleCount == 19u, "combined sample count sums canonical + clamped neighbors");
    CHECK(std::fabs(qray::RestirGiWeight(ctx.reservoir) - expectedW) < 1e-5f,
          "equal-domain pairwise MIS reproduces exact sample-weighted average W");

    qray::RestirGiClampSamples(ctx.reservoir, 16u);
    CHECK(ctx.reservoir.sampleCount == 16u && std::fabs(qray::RestirGiWeight(ctx.reservoir) - expectedW) < 1e-5f,
          "post-pairwise clamp preserves exact unbiased W");
}

void TestPairwiseMisCornerAndOccluded()
{
    const float dir[3] = { 0.0f, 0.0f, 1.0f };
    const float rad[3] = { 3.0f, 3.0f, 3.0f };
    const float target = 3.0f;

    qray::RestirGiReservoir canonical;
    qray::RestirGiAddSample(canonical, dir, 4.0f, rad, target * 2.5f, target, 0.0f);

    qray::RestirGiReservoir disjointNeighbor;
    qray::RestirGiAddSample(disjointNeighbor, dir, 4.0f, rad, target * 2.5f, target, 0.0f);
    disjointNeighbor.sampleCount = 12u;
    disjointNeighbor.weightSum = 12.0f * target * 2.5f;

    qray::RestirGiPairwiseInput cornerInput;
    cornerInput.source = disjointNeighbor;
    cornerInput.shiftedDir[2] = 1.0f;
    cornerInput.shiftedDist = 4.0f;
    cornerInput.targetAtNewPixel = 0.0f;
    cornerInput.jacobian = 0.0f;
    cornerInput.canonicalTargetAtSource = 0.0f;
    cornerInput.canonicalJacobianToSource = 0.0f;
    cornerInput.maxSourceSamples = 12u;

    qray::RestirGiPairwiseContext cornerCtx = qray::RestirGiPairwiseBegin(canonical, 12u);
    CHECK(!qray::RestirGiMergeShifted(cornerCtx, cornerInput, 0.0f), "disjoint neighbor cannot be selected");
    CHECK(qray::RestirGiPairwiseFinalize(cornerCtx, canonical, 0.5f), "canonical wins when neighbor domain is disjoint");
    CHECK(std::fabs(cornerCtx.canonicalMisWeight - 1.0f) < 1e-6f,
          "defensive pairwise MIS gives canonical weight 1.0 at domain corners");
    CHECK(std::fabs(qray::RestirGiWeight(cornerCtx.reservoir) - 2.5f) < 1e-5f,
          "corner discontinuity suffers zero darkening bias");

    qray::RestirGiReservoir occludedNeighbor;
    occludedNeighbor.sampleCount = 4u;
    occludedNeighbor.weightSum = 0.0f;
    occludedNeighbor.selectedTarget = 0.0f;

    qray::RestirGiPairwiseInput occludedInput;
    occludedInput.source = occludedNeighbor;
    occludedInput.canonicalTargetAtSource = target;
    occludedInput.canonicalJacobianToSource = 1.0f;
    occludedInput.maxSourceSamples = 4u;

    qray::RestirGiPairwiseContext occCtx = qray::RestirGiPairwiseBegin(canonical, 4u);
    CHECK(!qray::RestirGiMergeShifted(occCtx, occludedInput, 0.0f), "occluded neighbor adds zero weight");
    CHECK(qray::RestirGiPairwiseFinalize(occCtx, canonical, 0.5f), "canonical survives alongside occluded neighbor");
    CHECK(occCtx.reservoir.sampleCount == 5u, "occluded neighbor sampleCount is preserved in M");
    CHECK(std::fabs(occCtx.canonicalMisWeight - 0.2f) < 1e-6f,
          "occluded neighbor reduces canonical MIS weight to M_c / (M_c + M_occ) = 1/5");
    CHECK(std::fabs(qray::RestirGiWeight(occCtx.reservoir) - 0.5f) < 1e-5f,
          "occluded neighbor attenuates canonical W unbiasedly without leaking");
}

void TestPairwiseMisPartitionOfUnity()
{
    // Verify m_c(y) + sum_i m_i(y) == 1.0 identically for differing targets and reciprocal Jacobians.
    const float pDst = 3.2f;
    const float pSrc1 = 1.7f;
    const float j1 = 1.6f;
    const float pSrc2 = 4.5f;
    const float j2 = 0.5f;

    const float dir[3] = { 0.0f, 0.0f, 1.0f };
    const float rad[3] = { 1.0f, 1.0f, 1.0f };

    qray::RestirGiReservoir canonical;
    qray::RestirGiAddSample(canonical, dir, 3.0f, rad, pDst, pDst, 0.0f);

    qray::RestirGiReservoir n1;
    qray::RestirGiAddSample(n1, dir, 3.0f, rad, pSrc1, pSrc1, 0.0f);
    n1.sampleCount = 6u;
    n1.weightSum = 6.0f * pSrc1;

    qray::RestirGiReservoir n2;
    qray::RestirGiAddSample(n2, dir, 3.0f, rad, pSrc2, pSrc2, 0.0f);
    n2.sampleCount = 3u;
    n2.weightSum = 3.0f * pSrc2;

    qray::RestirGiPairwiseInput inp1;
    inp1.source = n1;
    inp1.shiftedDir[2] = 1.0f;
    inp1.shiftedDist = 3.0f;
    inp1.targetAtNewPixel = pDst;
    inp1.jacobian = j1;
    inp1.canonicalTargetAtSource = pSrc1;
    inp1.canonicalJacobianToSource = 1.0f / j1;
    inp1.maxSourceSamples = 6u;

    qray::RestirGiPairwiseInput inp2;
    inp2.source = n2;
    inp2.shiftedDir[2] = 1.0f;
    inp2.shiftedDist = 3.0f;
    inp2.targetAtNewPixel = pDst;
    inp2.jacobian = j2;
    inp2.canonicalTargetAtSource = pSrc2;
    inp2.canonicalJacobianToSource = 1.0f / j2;
    inp2.maxSourceSamples = 3u;

    qray::RestirGiPairwiseContext ctx = qray::RestirGiPairwiseBegin(canonical, 9u);
    qray::RestirGiMergeShifted(ctx, inp1, 0.0f);
    const float w1 = ctx.reservoir.weightSum;
    qray::RestirGiMergeShifted(ctx, inp2, 0.99f);
    const float w2 = ctx.reservoir.weightSum - w1;
    qray::RestirGiPairwiseFinalize(ctx, canonical, 0.99f);

    const float m1 = w1 / (pDst * j1);
    const float m2 = w2 / (pDst * j2);
    const float mc = ctx.canonicalMisWeight;
    CHECK(std::fabs((mc + m1 + m2) - 1.0f) < 1e-5f,
          "GRIS pairwise MIS weights must satisfy exact partition of unity m_c + m_1 + m_2 == 1");
}

} // namespace

int main()
{
    TestLayout();
    TestEmpty();
    TestSingleSample();
    TestRepresentativePick();
    TestMerge();
    TestNormalAgeValidation();
    TestAgeTouch();
    TestReceiverNormal();
    TestRejectsBadSources();
    TestClampHistory();
    TestNonFiniteSample();
    TestTargetFunction();
    TestSingleSampleWeightMatchesOneOverPdf();
    TestTemporalSpatialMergeEstimatorW();
    TestPackUnpackSampleNormal();
    TestShiftJacobian();
    TestPairwiseMisEqualDomains();
    TestPairwiseMisCornerAndOccluded();
    TestPairwiseMisPartitionOfUnity();

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
