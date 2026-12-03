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

#include "RestirReservoir.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>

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

bool NearlyEqual(float a, float b, float epsilon = 1e-5f)
{
    return std::fabs(a - b) <= epsilon * (1.0f + std::fabs(a) + std::fabs(b));
}

qray::RestirReservoir MakeReservoir(uint32_t lightIndex, uint32_t sampleCount,
                                    float weightSum, float selectedTarget)
{
    qray::RestirReservoir reservoir;
    reservoir.lightIndex = lightIndex;
    reservoir.sampleCount = sampleCount;
    reservoir.weightSum = weightSum;
    reservoir.selectedTarget = selectedTarget;
    return reservoir;
}

void TestEmptyReservoir()
{
    const qray::RestirReservoir reservoir;

    CHECK(!qray::RestirIsUsable(reservoir), "a zero reservoir must not be usable");
    CHECK(qray::RestirWeight(reservoir) == 0.0f, "a zero reservoir must report a zero weight");
}

void TestSingleSampleMatchesRis()
{
    qray::RestirReservoir reservoir;
    qray::RestirAddSample(reservoir, 3u, 5.0f * 10.0f, 5.0f, 0.0f);

    CHECK(reservoir.lightIndex == 3u, "the only sample must be selected");
    CHECK(reservoir.sampleCount == 1u, "one added sample must count once");
    CHECK(NearlyEqual(qray::RestirWeight(reservoir), 10.0f), "one uniform candidate over ten lights must weight ten");
}

void TestMultiCandidateMatchesRis()
{
    qray::RestirReservoir reservoir;
    qray::RestirAddSample(reservoir, 1u, 5.0f * 10.0f, 5.0f, 0.0f);
    qray::RestirAddSample(reservoir, 2u, 0.0f, 0.0f, 0.0f);
    qray::RestirAddSample(reservoir, 3u, 2.0f * 10.0f, 2.0f, 0.99f);

    const float expected = 10.0f * ((5.0f + 0.0f + 2.0f) / 3.0f) / 5.0f;

    CHECK(reservoir.lightIndex == 1u, "a draw above the last sample's share must keep the first sample");
    CHECK(reservoir.sampleCount == 3u, "all three candidates must count even when their target is zero");
    CHECK(NearlyEqual(qray::RestirWeight(reservoir), expected), "the reservoir weight must match the RIS pdf");
}

void TestReservoirDrawReplacesRepresentative()
{
    qray::RestirReservoir reservoir;
    qray::RestirAddSample(reservoir, 1u, 50.0f, 5.0f, 0.0f);
    qray::RestirAddSample(reservoir, 2u, 0.0f, 0.0f, 0.0f);

    CHECK(reservoir.lightIndex == 1u, "a zero-weight candidate must never be selected");

    qray::RestirAddSample(reservoir, 3u, 20.0f, 2.0f, 0.1f);

    CHECK(reservoir.lightIndex == 3u, "a draw inside the new sample's share must select it");
    CHECK(NearlyEqual(reservoir.selectedTarget, 2.0f), "the selected target must follow the new sample");
}

void TestTemporalMerge()
{
    const qray::RestirReservoir history = MakeReservoir(7u, 3u, 70.0f, 5.0f);
    qray::RestirReservoir       current = MakeReservoir(1u, 3u, 70.0f, 5.0f);

    qray::RestirMerge(current, history, 6.0f, 5.0f, 0.0f);

    const float expectedWDest = 6.0f * (5.0f / (3.0f * 5.0f + 3.0f * 5.0f)) * 70.0f;
    const float expectedWSrc = 6.0f * (6.0f / (3.0f * 5.0f + 3.0f * 6.0f)) * 70.0f;
    const float expectedSum = expectedWDest + expectedWSrc;

    CHECK(current.lightIndex == 7u, "a zero draw must take the merged history sample");
    CHECK(current.sampleCount == 6u, "the merged history must add its source-sample count");
    CHECK(NearlyEqual(current.weightSum, expectedSum),
          "the merged weight sum must use Wyman 2023 Pairwise MIS");
    CHECK(NearlyEqual(current.selectedTarget, 6.0f), "the selected target must be evaluated at the new pixel");
    CHECK(NearlyEqual(qray::RestirWeight(current), expectedSum / (6.0f * 6.0f)),
          "the merged weight must use the combined sample count");
}

void TestTemporalMergeKeepsCurrentOnHighDraw()
{
    const qray::RestirReservoir history = MakeReservoir(7u, 3u, 30.0f, 5.0f);
    qray::RestirReservoir       current = MakeReservoir(1u, 2u, 100.0f, 4.0f);

    qray::RestirMerge(current, history, 5.0f, 4.0f, 0.99f);

    CHECK(current.lightIndex == 1u, "a high draw must keep the current representative");
    CHECK(current.sampleCount == 5u, "a rejected representative still contributes its samples");
    CHECK(NearlyEqual(current.weightSum, 130.0f),
          "matching targets must preserve exact balance-heuristic weight sum");
    CHECK(NearlyEqual(current.selectedTarget, 4.0f), "a rejected representative must not change the target");
}

void TestMergeRejectsUnusableSources()
{
    qray::RestirReservoir current = MakeReservoir(1u, 2u, 100.0f, 4.0f);
    const qray::RestirReservoir zeroCount = MakeReservoir(7u, 0u, 30.0f, 5.0f);
    const qray::RestirReservoir zeroTarget = MakeReservoir(7u, 2u, 30.0f, 0.0f);
    const qray::RestirReservoir nanWeight = MakeReservoir(7u, 2u, std::numeric_limits<float>::quiet_NaN(), 5.0f);
    const qray::RestirReservoir tooMany = MakeReservoir(7u, qray::kRestirMaxSamples + 1u, 30.0f, 5.0f);

    qray::RestirMerge(current, zeroCount, 5.0f, 4.0f, 0.0f);
    qray::RestirMerge(current, zeroTarget, 5.0f, 4.0f, 0.0f);
    qray::RestirMerge(current, nanWeight, 5.0f, 4.0f, 0.0f);
    qray::RestirMerge(current, tooMany, 5.0f, 4.0f, 0.0f);
    qray::RestirMerge(current, MakeReservoir(7u, 2u, 30.0f, 5.0f), std::numeric_limits<float>::quiet_NaN(), 4.0f, 0.0f);
    qray::RestirMerge(current, MakeReservoir(7u, 2u, 30.0f, 5.0f), 5.0f, std::numeric_limits<float>::quiet_NaN(), 0.0f);

    CHECK(current.sampleCount == 2u, "invalid merges must not add samples");
    CHECK(NearlyEqual(current.weightSum, 100.0f), "invalid merges must not add weight");
    CHECK(current.lightIndex == 1u, "invalid merges must not replace the representative");
}

void TestClampPreservesWeight()
{
    qray::RestirReservoir reservoir = MakeReservoir(2u, 64u, 100.0f, 2.0f);
    const float          before = qray::RestirWeight(reservoir);

    qray::RestirClampSamples(reservoir, 32u);

    CHECK(reservoir.sampleCount == 32u, "the clamp must bound the sample count");
    CHECK(NearlyEqual(reservoir.weightSum, 50.0f), "the clamp must scale the weight sum with the count");
    CHECK(NearlyEqual(qray::RestirWeight(reservoir), before), "the clamp must not change the estimator");
    CHECK(NearlyEqual(reservoir.selectedTarget, 2.0f), "the clamp must keep the selected target");
}

void TestClampIgnoresShortHistory()
{
    qray::RestirReservoir reservoir = MakeReservoir(2u, 8u, 10.0f, 2.0f);
    qray::RestirClampSamples(reservoir, 32u);

    CHECK(reservoir.sampleCount == 8u, "a history below the cap must stay untouched");
    CHECK(NearlyEqual(reservoir.weightSum, 10.0f), "a history below the cap keeps its weight sum");
}

void TestRepeatedMergeAccumulates()
{
    qray::RestirReservoir current = MakeReservoir(1u, 1u, 10.0f, 1.0f);
    const qray::RestirReservoir same = MakeReservoir(1u, 1u, 10.0f, 1.0f);

    for (int i = 0; i < 7; i++)
    {
        qray::RestirMerge(current, same, 1.0f, 1.0f, 0.99f);
    }

    CHECK(current.sampleCount == 8u, "each merge must add one source sample");
    CHECK(NearlyEqual(current.weightSum, 80.0f), "each merge must add the target ratio");
    CHECK(NearlyEqual(qray::RestirWeight(current), 10.0f), "identical merges must keep the estimator");
}

void TestLuminanceScaleTargetPreservesInversePdf()
{
    const float sourcePdf = 0.04f;
    const float expectedWeight = 1.0f / sourcePdf;
    const float mass = 2.5f;
    const float luminance = 18.0f;
    const float target = mass * luminance;

    qray::RestirReservoir scaled;
    qray::RestirAddSample(scaled, 4u, target / sourcePdf, target, 0.0f);

    CHECK(NearlyEqual(qray::RestirWeight(scaled), expectedWeight),
          "any positive luminance scale on target must preserve W == 1 / pdf for a single candidate");

    qray::RestirReservoir mismatched;
    qray::RestirAddSample(mismatched, 4u, (target * luminance) / sourcePdf, target, 0.0f);
    CHECK(NearlyEqual(qray::RestirWeight(mismatched), expectedWeight * luminance),
          "duplicating luminance only in weight inflates W by luminance");
}

void TestConsistentTargetMergePreservesEstimator()
{
    const float mass = 0.5f;
    const float luminance = 12.0f;
    const float scale = 3.0f;
    const float unifiedTarget = mass * luminance * scale;
    const float historyPdf = 0.2f;
    const float currentPdf = 0.5f;

    qray::RestirReservoir history;
    qray::RestirAddSample(history, 5u, unifiedTarget / historyPdf, unifiedTarget, 0.0f);

    qray::RestirReservoir current;
    qray::RestirAddSample(current, 5u, unifiedTarget / currentPdf, unifiedTarget, 0.0f);

    qray::RestirMerge(current, history, unifiedTarget, unifiedTarget, 0.0f);

    const float expectedCombinedWeight = 0.5f * ((1.0f / historyPdf) + (1.0f / currentPdf));
    CHECK(current.sampleCount == 2u, "consistent merge must combine source sample counts");
    CHECK(NearlyEqual(qray::RestirWeight(current), expectedCombinedWeight),
          "consistent target evaluation across history and current must preserve the mean 1/pdf weight");
}

void TestOccludedAndZeroTargetNeighborsAccountForM()
{
    const qray::RestirReservoir occluded = MakeReservoir(qray::kRestirLightIndexNone, 4u, 0.0f, 0.0f);
    CHECK(!qray::RestirIsUsable(occluded), "an occluded reservoir must not be usable as a lit sample");
    CHECK(qray::RestirIsValidZero(occluded) && qray::RestirHasValidHistory(occluded),
          "a valid-zero occluded reservoir must be recognized as valid history");

    // Same-domain occluded neighbor halves canonical W when M matches (no shadow-edge inflation).
    qray::RestirReservoir lit = MakeReservoir(2u, 4u, 80.0f, 10.0f); // W = 2.0
    qray::RestirMerge(lit, occluded, 0.0f, 10.0f, 0.5f);
    CHECK(lit.sampleCount == 8u, "occluded neighbor must add its M to sampleCount");
    CHECK(NearlyEqual(qray::RestirWeight(lit), 1.0f),
          "same-domain occluded neighbor must dilute canonical W by M_c / (M_c + M_s)");

    // Occluded neighbor that cannot see canonical's light (canonicalTargetAtSource == 0) preserves W.
    qray::RestirReservoir protectedCanonical = MakeReservoir(2u, 4u, 80.0f, 10.0f); // W = 2.0
    qray::RestirMerge(protectedCanonical, occluded, 0.0f, 0.0f, 0.5f);
    CHECK(protectedCanonical.sampleCount == 8u, "disjoint-domain neighbor still adds M");
    CHECK(NearlyEqual(qray::RestirWeight(protectedCanonical), 2.0f),
          "Pairwise MIS must preserve canonical W when neighbor cannot sample canonical's light");

    // Zero-target lit neighbor (targetAtNewPixel == 0) still contributes its M.
    const qray::RestirReservoir backfacing = MakeReservoir(9u, 4u, 40.0f, 5.0f);
    qray::RestirReservoir receiver = MakeReservoir(2u, 4u, 80.0f, 10.0f); // W = 2.0
    qray::RestirMerge(receiver, backfacing, 0.0f, 10.0f, 0.0f);
    CHECK(receiver.sampleCount == 8u, "zero-target neighbor must add its M to sampleCount");
    CHECK(receiver.lightIndex == 2u, "zero-target neighbor must never replace the representative");
    CHECK(NearlyEqual(qray::RestirWeight(receiver), 1.0f),
          "zero-target neighbor covering canonical's light must account for M in W");
}

void TestPairwiseMisUnbiasedAcrossMismatchedDomains()
{
    // Two lights with mismatched targets between destination q and neighbor n.
    // Analytical expectation E[W_out * p_q(y_out)] must equal p_q(0) + p_q(1) = 5.0.
    const float pDest[2] = { 4.0f, 1.0f };
    const float pNbr[2] = { 1.0f, 9.0f };
    const float pdf = 0.5f;

    float expectedIntegral = 0.0f;
    for (uint32_t d = 0u; d < 2u; d++)
    {
        for (uint32_t n = 0u; n < 2u; n++)
        {
            qray::RestirReservoir dest;
            qray::RestirAddSample(dest, d, pDest[d] / pdf, pDest[d], 0.0f);
            qray::RestirReservoir nbr;
            qray::RestirAddSample(nbr, n, pNbr[n] / pdf, pNbr[n], 0.0f);

            // Evaluate exact expectation over the merge draw u: W_out * p_q(y_out) == weightSum / M.
            qray::RestirMerge(dest, nbr, pDest[n], pNbr[d], 0.0f);
            const float estimate = dest.weightSum / float(dest.sampleCount);
            expectedIntegral += 0.25f * estimate;
        }
    }

    CHECK(NearlyEqual(expectedIntegral, pDest[0] + pDest[1], 1e-4f),
          "Wyman 2023 Pairwise MIS must be exactly unbiased across mismatched target domains (got %.5f)",
          expectedIntegral);
}

void TestDenseCellHighWeightAnd64Candidates()
{
    // 256 equal lights: unbiased W == 256.0 (exceeds legacy 64.0 clamp).
    qray::RestirReservoir dense;
    const float pdf = 1.0f / 256.0f;
    const float target = 3.0f;
    for (uint32_t j = 0u; j < 64u; j++)
    {
        qray::RestirAddSample(dense, j + 1u, target / pdf, target, 0.0f);
    }

    CHECK(dense.sampleCount == 64u, "64 initial candidates must be tracked without truncation");
    CHECK(NearlyEqual(qray::RestirWeight(dense), 256.0f),
          "dense cell with 256 equal lights must preserve W == 256.0");

    // 64 initial + 16 temporal + 4 spatial + 4 spatial = 88 <= kRestirMaxSamples.
    const qray::RestirReservoir temporal = MakeReservoir(1u, 16u, 16.0f * target * 256.0f, target);
    const qray::RestirReservoir spatial = MakeReservoir(2u, 4u, 4.0f * target * 256.0f, target);
    qray::RestirMerge(dense, temporal, target, target, 0.99f);
    qray::RestirMerge(dense, spatial, target, target, 0.99f);
    qray::RestirMerge(dense, spatial, target, target, 0.99f);

    CHECK(dense.sampleCount == 88u && qray::RestirIsUsable(dense),
          "64 candidates + temporal(16) + 2*spatial(4) must stay usable below kRestirMaxSamples");
    CHECK(NearlyEqual(qray::RestirWeight(dense), 256.0f),
          "dense merges must preserve unbiased W == 256.0");
}

void TestHistoryPrevToCurRemap()
{
    const uint32_t prevToCur[4] = { 2u, qray::kRestirLightIndexNone, 5u, 1u };

    qray::RestirReservoir moved = MakeReservoir(2u, 4u, 20.0f, 2.5f);
    CHECK(qray::RestirRemapHistory(moved, prevToCur, 4u), "a surviving moved light must remap cleanly");
    CHECK(moved.lightIndex == 5u && moved.sampleCount == 4u, "remapping preserves weights and updates lightIndex");

    qray::RestirReservoir removed = MakeReservoir(1u, 4u, 20.0f, 2.5f);
    CHECK(!qray::RestirRemapHistory(removed, prevToCur, 4u), "a deleted dynamic light must drop history");
    CHECK(!qray::RestirIsUsable(removed) && removed.sampleCount == 0u, "a dropped history reservoir resets cleanly");

    qray::RestirReservoir occluded = MakeReservoir(1u, 12u, 0.0f, 0.0f);
    CHECK(qray::RestirRemapHistory(occluded, prevToCur, 4u), "a valid-zero occluded history must survive remap");
    CHECK(qray::RestirIsValidZero(occluded) && occluded.sampleCount == 12u,
          "remapping an occluded history must preserve sampleCount M");
}

void TestDespawnedDlightPartitionDropClamp()
{
    // Frame t-1 had a despawning explosion (target=40) + dim fill light (target=0.24),
    // giving history(fill) W = 168 (weightSum = 8 * 40.32 = 322.56). On frame t the explosion
    // despawned so canonical(fill) has W = 1.0 (weightSum = 8 * 0.24 = 1.92).
    qray::RestirReservoir history = MakeReservoir(0u, 8u, 322.56f, 0.24f);
    qray::RestirReservoir canonical = MakeReservoir(0u, 8u, 1.92f, 0.24f);

    qray::RestirClampHistoryPartitionDrop(history, canonical, 0.24f);
    qray::RestirMerge(canonical, history, 0.24f, 0.24f, 0.0f);
    CHECK(qray::RestirWeight(canonical) <= 2.0f,
          "despawned dlight partition drop must clamp surviving dim-light W without 100x flash");

    // Steady-state narrow spotlight missed by canonical (canonical.weightSum == 0) keeps W <= 6.0.
    qray::RestirReservoir spotHistory = MakeReservoir(3u, 8u, 8.0f * 25.0f * 4.0f, 25.0f);
    const qray::RestirReservoir missedCanonical = MakeReservoir(qray::kRestirLightIndexNone, 8u, 0.0f, 0.0f);
    qray::RestirClampHistoryPartitionDrop(spotHistory, missedCanonical, 25.0f);
    CHECK(NearlyEqual(qray::RestirWeight(spotHistory), 4.0f),
          "narrow spotlight missed by canonical must preserve W == 4.0");
}

} // namespace

int main()
{
    TestEmptyReservoir();
    TestSingleSampleMatchesRis();
    TestMultiCandidateMatchesRis();
    TestReservoirDrawReplacesRepresentative();
    TestTemporalMerge();
    TestTemporalMergeKeepsCurrentOnHighDraw();
    TestMergeRejectsUnusableSources();
    TestClampPreservesWeight();
    TestClampIgnoresShortHistory();
    TestRepeatedMergeAccumulates();
    TestLuminanceScaleTargetPreservesInversePdf();
    TestConsistentTargetMergePreservesEstimator();
    TestOccludedAndZeroTargetNeighborsAccountForM();
    TestPairwiseMisUnbiasedAcrossMismatchedDomains();
    TestDenseCellHighWeightAnd64Candidates();
    TestHistoryPrevToCurRemap();
    TestDespawnedDlightPartitionDropClamp();

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
