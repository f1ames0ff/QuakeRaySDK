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

#include <algorithm>
#include <array>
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

void TestPreReuseCanonicalOcclusionUnbiasedPairwiseMis()
{
    // Pixel q sees light 1 (visible, target = 2.0) while light 0 (bright, target = 20.0) is
    // occluded at q. Neighbor n sees the same visibility (light 0 occluded, light 1 visible).
    // With canonical visibility tested BEFORE reuse, drawing light 0 produces a valid-zero
    // canonical reservoir (sampleCount = M, weightSum = 0), and Pairwise MIS must remain
    // unbiased (expected visible integral == 2.0) and never let occluded light 0 beat visible 1.
    const float p[2] = { 20.0f, 2.0f };
    const float vis[2] = { 0.0f, 1.0f };
    const float pdf = 0.5f;

    float expectedVisible = 0.0f;
    for (uint32_t d = 0u; d < 2u; d++)
    {
        for (uint32_t n = 0u; n < 2u; n++)
        {
            qray::RestirReservoir canonical;
            qray::RestirAddSample(canonical, d, p[d] / pdf, p[d], 0.0f);
            if (vis[d] == 0.0f)
            {
                canonical.lightIndex = qray::kRestirLightIndexNone;
                canonical.weightSum = 0.0f;
                canonical.selectedTarget = 0.0f;
            }

            qray::RestirReservoir neighbor;
            qray::RestirAddSample(neighbor, n, p[n] / pdf, p[n], 0.0f);
            if (vis[n] == 0.0f)
            {
                neighbor.lightIndex = qray::kRestirLightIndexNone;
                neighbor.weightSum = 0.0f;
                neighbor.selectedTarget = 0.0f;
            }

            const float targetAtCur = qray::RestirIsUsable(neighbor) ? p[neighbor.lightIndex] : 0.0f;
            const float canonAtNbr = qray::RestirIsUsable(canonical) ? p[canonical.lightIndex] : 0.0f;
            qray::RestirMerge(canonical, neighbor, targetAtCur, canonAtNbr, 0.5f);

            if (vis[d] == 0.0f && vis[n] > 0.0f)
            {
                CHECK(qray::RestirIsUsable(canonical) && canonical.lightIndex == 1u,
                      "occluded canonical must yield to visible neighbor under pre-reuse visibility");
            }
            const float estimate = qray::RestirIsUsable(canonical)
                ? (qray::RestirWeight(canonical) * p[canonical.lightIndex])
                : 0.0f;
            expectedVisible += 0.25f * estimate;
        }
    }

    CHECK(NearlyEqual(expectedVisible, p[1], 1e-4f),
          "pre-reuse canonical visibility + Pairwise MIS must recover exact visible integral (got %.5f)",
          expectedVisible);
}

float EvalSunMixPairwiseMisExpectation(const float localDest[2], const float localNbr[2],
                                       float sunDest, float sunNbr, float alpha)
{
    const float localPdf = 0.5f;
    const float nbrAlpha = 0.5f;
    float misExpectation = 0.0f;
    for (uint32_t dLoc = 0u; dLoc < 2u; dLoc++)
    {
        for (int dBranch = 0; dBranch < 2; dBranch++)
        {
            const float pD = 0.5f * (dBranch == 0 ? alpha : (1.0f - alpha));
            qray::RestirReservoir destBase;
            qray::RestirAddSample(destBase, dLoc + 1u, localDest[dLoc] / localPdf, localDest[dLoc], 0.0f);
            qray::RestirMixSunCandidate(destBase, 0u, sunDest, alpha, dBranch == 0 ? 0.0f : 0.9999f);

            for (uint32_t nLoc = 0u; nLoc < 2u; nLoc++)
            {
                for (int nBranch = 0; nBranch < 2; nBranch++)
                {
                    const float pN = 0.5f * (nBranch == 0 ? nbrAlpha : (1.0f - nbrAlpha));
                    qray::RestirReservoir nbr;
                    qray::RestirAddSample(nbr, nLoc + 1u, localNbr[nLoc] / localPdf, localNbr[nLoc], 0.0f);
                    qray::RestirMixSunCandidate(nbr, 0u, sunNbr, nbrAlpha, nBranch == 0 ? 0.0f : 0.9999f);

                    qray::RestirReservoir merged = destBase;
                    const float targetAtDest = (nbr.lightIndex == 0u)
                                                   ? sunDest
                                                   : (nbr.lightIndex <= 2u ? localDest[nbr.lightIndex - 1u] : 0.0f);
                    const float canonAtNbr = (merged.lightIndex == 0u)
                                                 ? sunNbr
                                                 : (merged.lightIndex <= 2u ? localNbr[merged.lightIndex - 1u] : 0.0f);
                    qray::RestirMerge(merged, nbr, targetAtDest, canonAtNbr, 0.0f);
                    misExpectation += pD * pN * (merged.weightSum / float(merged.sampleCount));
                }
            }
        }
    }
    return misExpectation;
}

void TestSunCandidateDefensiveMixUnbiased()
{
    // Local light 1 (target = 2.0, pdf = 0.5) + local light 2 (target = 4.0, pdf = 0.5) +
    // deterministic directional sun 0 (target = 18.0). Exact integral = 24.0.
    // Mixing sun with ANY probability alpha in (0, 1) must keep both single-pixel expectation
    // and Pairwise MIS across mismatched domains strictly unbiased.
    const float localDest[2] = { 2.0f, 4.0f };
    const float localNbr[2] = { 5.0f, 1.0f };
    const float sunDest = 18.0f;
    const float sunNbr = 6.0f;
    const float localPdf = 0.5f;
    const float exactDest = sunDest + localDest[0] + localDest[1];

    const float alphas[5] = { 0.10f, 0.12f, 0.50f, 0.85f, 0.90f };
    for (float alpha : alphas)
    {
        float singlePixelExpectation = 0.0f;
        for (uint32_t j = 0u; j < 2u; j++)
        {
            qray::RestirReservoir rSun;
            qray::RestirAddSample(rSun, j + 1u, localDest[j] / localPdf, localDest[j], 0.0f);
            qray::RestirMixSunCandidate(rSun, 0u, sunDest, alpha, 0.0f);
            CHECK(rSun.lightIndex == 0u && NearlyEqual(qray::RestirWeight(rSun), 1.0f / alpha),
                  "sun branch must select sun with W = 1 / alpha");

            qray::RestirReservoir rLoc;
            qray::RestirAddSample(rLoc, j + 1u, localDest[j] / localPdf, localDest[j], 0.0f);
            qray::RestirMixSunCandidate(rLoc, 0u, sunDest, alpha, 0.9999f);
            CHECK(rLoc.lightIndex == j + 1u &&
                      NearlyEqual(qray::RestirWeight(rLoc), 1.0f / (localPdf * (1.0f - alpha))),
                  "local branch must scale W by 1 / (1 - alpha)");

            singlePixelExpectation += 0.5f * (alpha * qray::RestirWeight(rSun) * sunDest +
                                              (1.0f - alpha) * qray::RestirWeight(rLoc) * localDest[j]);
        }
        CHECK(NearlyEqual(singlePixelExpectation, exactDest, 1e-4f),
              "sun defensive mix must be unbiased for alpha=%.2f (got %.5f vs %.5f)",
              alpha, singlePixelExpectation, exactDest);

        const float misExpectation = EvalSunMixPairwiseMisExpectation(localDest, localNbr, sunDest, sunNbr, alpha);
        CHECK(NearlyEqual(misExpectation, exactDest, 1e-3f),
              "sun defensive mix + Pairwise MIS must be unbiased for alpha=%.2f (got %.5f vs %.5f)",
              alpha, misExpectation, exactDest);
    }

    // Sun-only scene (0 local lights): must yield W == 1.0 deterministically.
    qray::RestirReservoir sunOnly;
    qray::RestirMixSunCandidate(sunOnly, 0u, 12.0f, 1.0f, 0.5f);
    CHECK(sunOnly.lightIndex == 0u && sunOnly.sampleCount == 1u && NearlyEqual(qray::RestirWeight(sunOnly), 1.0f),
          "sun-only reservoir must have deterministic W == 1.0");
}

void TestUnoccludedMeanPartitionDropClamp()
{
    // 1. Multi-light room (20 equal lights of target = 1.0, total integral = 20.0):
    //    canonical drew an OCCLUDED light (weightSum = 0 after pre-reuse visibility),
    //    but unoccludedMeanW == 20.0. History holding visible light (W = 20.0) must NOT be crushed.
    qray::RestirReservoir multiHistory = MakeReservoir(4u, 16u, 16.0f * 20.0f, 1.0f);
    const qray::RestirReservoir occludedCanon = MakeReservoir(qray::kRestirLightIndexNone, 8u, 0.0f, 0.0f);
    qray::RestirClampHistoryPartitionDropWithMean(multiHistory, occludedCanon, 20.0f, 1.0f);
    CHECK(NearlyEqual(qray::RestirWeight(multiHistory), 20.0f),
          "occluded canonical in multi-light room must not crush visible history using unoccludedMeanW");

    // 2. Muzzle flash despawned (unoccludedMeanW dropped to dim fill 0.24) while canonical also
    //    happened to be occluded: history carrying old flash weight (W = 168) MUST still be clamped.
    qray::RestirReservoir flashHistory = MakeReservoir(1u, 16u, 16.0f * 0.24f * 168.0f, 0.24f);
    qray::RestirClampHistoryPartitionDropWithMean(flashHistory, occludedCanon, 0.24f, 0.24f);
    CHECK(qray::RestirWeight(flashHistory) <= 6.01f,
          "despawned muzzle flash must still be clamped when canonical is occluded (got W=%.2f)",
          qray::RestirWeight(flashHistory));
}

float EvalMaskedAreaRisCpu(uint16_t seed16, float activeFraction, float activeRadiance)
{
    uint32_t state = uint32_t(seed16) * 747796405u + 2891336453u;
    auto nextFloat = [&state]() -> float {
        state = state * 1664525u + 1013904223u;
        return float(state >> 8) * (1.0f / 16777216.0f);
    };

    float wSum = 0.0f;
    float chosenW = 0.0f;
    for (int k = 0; k < 4; k++)
    {
        const float w = (nextFloat() < activeFraction) ? activeRadiance : 0.0f;
        wSum += w;
        if (w > 0.0f && nextFloat() * wSum < w)
        {
            chosenW = w;
        }
    }
    return (wSum > 0.0f && chosenW > 0.0f) ? (chosenW * (wSum * 0.25f) / chosenW) : 0.0f;
}

void TestPackedSampleSeedAndMaskedAreaUnbiased()
{
    static_assert(sizeof(qray::RestirReservoir) == 16u, "RestirReservoir must stay 16 bytes");

    const uint32_t packed = qray::RestirPackLightSample(317u, 0xBEEFu);
    CHECK(qray::RestirLightId(packed) == 317u && qray::RestirSampleSeed16(packed) == 0xBEEFu,
          "RestirPackLightSample must round-trip light ID and 16-bit sample seed");

    const qray::RestirReservoir seeded = MakeReservoir(packed, 1u, 2.5f, 1.0f);
    CHECK(qray::RestirIsUsable(seeded), "packed sampleSeed16 must keep usable reservoir valid");

    qray::RestirReservoir remapped = seeded;
    uint32_t remapTable[400] = {};
    remapTable[317u] = 12u;
    CHECK(qray::RestirRemapHistory(remapped, remapTable, 400u) &&
              qray::RestirLightId(remapped.lightIndex) == 12u &&
              qray::RestirSampleSeed16(remapped.lightIndex) == 0xBEEFu,
          "RestirRemapHistory must preserve packed sampleSeed16 across light ID remap");

    qray::RestirReservoir clamped = MakeReservoir(qray::RestirPackLightSample(1u, 0xCAFEu), 16u,
                                                  16.0f * 0.24f * 168.0f, 0.24f);
    const qray::RestirReservoir emptyCanon = MakeReservoir(qray::kRestirLightIndexNone, 1u, 0.0f, 0.0f);
    qray::RestirClampHistoryPartitionDropWithMean(clamped, emptyCanon, 0.24f, 0.24f);
    CHECK(qray::RestirSampleSeed16(clamped.lightIndex) == 0xCAFEu &&
              qray::RestirWeight(clamped) <= 6.01f,
          "partition drop clamp must clamp weight while keeping sampleSeed16 intact");

    // Monte Carlo unbiasedness for masked area light (alpha=0.20, rad=5.0 -> true mean=1.0)
    // across 3 merged pixel reservoirs carrying their surviving seed16 vs re-rolling at dest.
    constexpr float kAlpha = 0.20f;
    constexpr float kRad = 5.0f;
    constexpr int   kTrials = 20000;
    uint32_t rng = 0x13572468u;
    auto nextFloat = [&rng]() -> float {
        rng = rng * 1664525u + 1013904223u;
        return float(rng >> 8) * (1.0f / 16777216.0f);
    };
    auto nextSeed16 = [&rng]() -> uint16_t {
        rng = rng * 747796405u + 2891336453u;
        return static_cast<uint16_t>((rng >> 16) | 1u);
    };

    double seededSum = 0.0;
    double unseededSum = 0.0;
    for (int t = 0; t < kTrials; t++)
    {
        qray::RestirReservoir dst;
        const uint16_t dstSeed = nextSeed16();
        for (int n = 0; n < 3; n++)
        {
            const uint16_t s16 = (n == 0) ? dstSeed : nextSeed16();
            qray::RestirReservoir src;
            src.sampleCount = 1u;
            if (EvalMaskedAreaRisCpu(s16, kAlpha, kRad) > 0.0f)
            {
                src.lightIndex = qray::RestirPackLightSample(1u, s16);
                src.weightSum = 1.0f;
                src.selectedTarget = 1.0f;
            }
            if (n == 0)
            {
                dst = src;
            }
            else
            {
                qray::RestirMerge(dst, src, 1.0f, 1.0f, nextFloat());
            }
        }
        if (qray::RestirIsUsable(dst))
        {
            const float w = qray::RestirWeight(dst);
            seededSum += double(w) * double(EvalMaskedAreaRisCpu(
                                         uint16_t(qray::RestirSampleSeed16(dst.lightIndex)), kAlpha, kRad));
            unseededSum += double(w) * double(EvalMaskedAreaRisCpu(dstSeed, kAlpha, kRad));
        }
    }

    const double seededMean = seededSum / double(kTrials);
    const double unseededMean = unseededSum / double(kTrials);
    CHECK(std::fabs(seededMean - 1.0) < 0.025 && unseededMean < 0.76,
          "packed sampleSeed16 masked area RIS must stay unbiased (seeded=%.4f vs unseeded=%.4f)",
          seededMean, unseededMean);
}

struct CornerRisStats
{
    double mean = 0.0;
    double variance = 0.0;
    double misMean = 0.0;
};

struct CornerLightSpec
{
    uint32_t lightId = 0u;
    float    unoccTarget = 0.0f;
    float    propPdf = 0.0f;
    float    trueVis = 1.0f;
};

CornerLightSpec SampleCornerProposal(float u)
{
    // 2 visible room lights (pdf=0.10, target=1.0), 4 bright occluded traps (pdf=0.015,
    // target=30.0, vis=0), and 24 dim lights (pdf=0.74/24, target=0.04, vis=1.0). Exact=2.96.
    if (u < 0.20f)
    {
        const uint32_t idx = (u < 0.10f) ? 1u : 2u;
        return { idx, 1.0f, 0.10f, 1.0f };
    }
    if (u < 0.26f)
    {
        const uint32_t idx = 3u + std::min(uint32_t((u - 0.20f) / 0.015f), 3u);
        return { idx, 30.0f, 0.015f, 0.0f };
    }
    const float rem = (u - 0.26f) / 0.74f;
    const uint32_t idx = 7u + std::min(uint32_t(rem * 24.0f), 23u);
    return { idx, 0.04f, 0.74f / 24.0f, 1.0f };
}

float EvalCornerLightTrueTarget(uint32_t lightId)
{
    if (lightId >= 1u && lightId <= 2u)
    {
        return 1.0f;
    }
    if (lightId >= 7u && lightId <= 30u)
    {
        return 0.04f;
    }
    return 0.0f;
}

float EvalCornerLightUnoccTarget(uint32_t lightId)
{
    if (lightId >= 1u && lightId <= 2u)
    {
        return 1.0f;
    }
    if (lightId >= 3u && lightId <= 6u)
    {
        return 30.0f;
    }
    if (lightId >= 7u && lightId <= 30u)
    {
        return 0.04f;
    }
    return 0.0f;
}

template <typename RngFn>
qray::RestirReservoir BuildCanonicalCornerReservoir(uint32_t candidates,
                                                  uint32_t numStrata,
                                                  bool useVisCulling,
                                                  RngFn &&nextFloat)
{
    bool occKnown[32] = {};
    qray::RestirReservoir finalRes;
    for (uint32_t k = 0u; k < numStrata; k++)
    {
        const uint32_t start = (candidates * k) / numStrata;
        const uint32_t end = (candidates * (k + 1u)) / numStrata;
        qray::RestirReservoir sRes;
        float chosenUnocc = 0.0f;
        for (uint32_t j = start; j < end; j++)
        {
            const CornerLightSpec prop = SampleCornerProposal(nextFloat());
            float visEst = 1.0f;
            if (useVisCulling && prop.lightId >= 3u && prop.lightId <= 6u)
            {
                visEst = occKnown[prop.lightId] ? 0.008f : 0.04f;
            }
            const float visTarget = prop.unoccTarget * visEst;
            const float visWeight = visTarget / prop.propPdf;
            if (qray::RestirAddSample(sRes, prop.lightId, visWeight, visTarget, nextFloat()))
            {
                chosenUnocc = prop.unoccTarget;
            }
        }
        if (qray::RestirIsUsable(sRes) && chosenUnocc > 0.0f)
        {
            const float unbiasedW = qray::RestirWeight(sRes);
            sRes.selectedTarget = chosenUnocc;
            sRes.weightSum = unbiasedW * float(sRes.sampleCount) * chosenUnocc;
            if (sRes.lightIndex >= 3u && sRes.lightIndex <= 6u)
            {
                occKnown[sRes.lightIndex] = true;
                sRes.lightIndex = qray::kRestirLightIndexNone;
                sRes.weightSum = 0.0f;
                sRes.selectedTarget = 0.0f;
            }
        }
        const bool hadPrevWeight = finalRes.weightSum > 0.0f;
        finalRes.sampleCount += sRes.sampleCount;
        finalRes.weightSum += sRes.weightSum;
        if (sRes.weightSum > 0.0f &&
            (!hadPrevWeight || nextFloat() * finalRes.weightSum < sRes.weightSum))
        {
            finalRes.lightIndex = sRes.lightIndex;
            finalRes.selectedTarget = sRes.selectedTarget;
        }
    }
    return finalRes;
}

CornerRisStats RunCornerRisExperiment(uint32_t candidates,
                                      uint32_t numStrata,
                                      bool useVisCulling,
                                      int trials)
{
    uint32_t rng = 0x51A9F301u ^ (candidates * 977u + (useVisCulling ? 131u : 0u));
    auto nextFloat = [&rng]() -> float {
        rng = rng * 1664525u + 1013904223u;
        return float(rng >> 8) * (1.0f / 16777216.0f);
    };

    double sum = 0.0;
    double sumSq = 0.0;
    double misSum = 0.0;
    for (int t = 0; t < trials; t++)
    {
        qray::RestirReservoir cur = BuildCanonicalCornerReservoir(candidates, numStrata, useVisCulling, nextFloat);
        const double val = qray::RestirIsUsable(cur)
            ? double(qray::RestirWeight(cur)) * double(EvalCornerLightTrueTarget(cur.lightIndex))
            : 0.0;
        sum += val;
        sumSq += val * val;

        qray::RestirReservoir nbr = BuildCanonicalCornerReservoir(candidates, numStrata, useVisCulling, nextFloat);
        const float srcAtDst = qray::RestirIsUsable(nbr) ? EvalCornerLightUnoccTarget(nbr.lightIndex) : 0.0f;
        const float dstAtSrc = qray::RestirIsUsable(cur) ? EvalCornerLightUnoccTarget(cur.lightIndex) : 0.0f;
        qray::RestirMerge(cur, nbr, srcAtDst, dstAtSrc, nextFloat());
        const double misVal = qray::RestirIsUsable(cur)
            ? double(qray::RestirWeight(cur)) * double(EvalCornerLightTrueTarget(cur.lightIndex))
            : 0.0;
        misSum += misVal;
    }

    const double mean = sum / double(trials);
    return {
        mean,
        std::max(0.0, (sumSq / double(trials)) - mean * mean),
        misSum / double(trials),
    };
}

void TestOccludedCandidateCullingUnbiasedAndMonotonicVariance()
{
    constexpr int kTrials = 30000;
    constexpr double kExactIntegral = 2.96;

    const CornerRisStats blind4 = RunCornerRisExperiment(4u, 1u, false, kTrials);
    const CornerRisStats blind64 = RunCornerRisExperiment(64u, 1u, false, kTrials);
    CHECK(blind64.variance > blind4.variance * 1.5,
          "blind unoccluded RIS baseline worsens variance from 4 (var=%.1f) to 64 (var=%.1f)",
          blind4.variance, blind64.variance);

    const CornerRisStats culled4 = RunCornerRisExperiment(4u, 1u, true, kTrials);
    const CornerRisStats culled16 = RunCornerRisExperiment(16u, 2u, true, kTrials);
    const CornerRisStats culled64 = RunCornerRisExperiment(64u, 4u, true, kTrials);

    CHECK(std::fabs(culled4.mean - kExactIntegral) < 0.08 &&
              std::fabs(culled16.mean - kExactIntegral) < 0.05 &&
              std::fabs(culled64.mean - kExactIntegral) < 0.03,
          "visibility-culled RIS + re-expression stays unbiased (m4=%.3f, m16=%.3f, m64=%.3f vs %.2f)",
          culled4.mean, culled16.mean, culled64.mean, kExactIntegral);
    CHECK(std::fabs(culled64.misMean - kExactIntegral) < 0.04,
          "re-expressed Pairwise MIS after culling stays strictly unbiased (mis=%.3f vs %.2f)",
          culled64.misMean, kExactIntegral);
    CHECK(culled16.variance < culled4.variance * 0.65 &&
              culled64.variance < culled4.variance * 0.25,
          "variance decreases monotonically with M=4->16->64 (v4=%.2f -> v16=%.2f -> v64=%.2f)",
          culled4.variance, culled16.variance, culled64.variance);
}

struct SimConfidenceStats
{
    double mean = 0.0;
    double variance = 0.0;
};

float SimLightTarget(uint32_t lightId)
{
    return (lightId < 2u) ? 2.0f : 1.0f;
}

template <typename RngFn>
uint32_t SampleSimProposalLight(RngFn &&nextFloat)
{
    const float u = nextFloat();
    if (u < 0.45f)
    {
        return 0u;
    }
    if (u < 0.90f)
    {
        return 1u;
    }
    return (u < 0.95f) ? 2u : 3u;
}

float SimLightProposalPdf(uint32_t lightId)
{
    return (lightId < 2u) ? 0.45f : 0.05f;
}

template <typename RngFn>
bool EvalSimVisibility(uint32_t packedLight, RngFn && /*nextFloat*/)
{
    const uint32_t lightId = qray::RestirLightId(packedLight);
    const uint32_t seed16 = qray::RestirSampleSeed16(packedLight);
    return (lightId >= 2u) || (seed16 >= 8u);
}

template <typename RngFn>
qray::RestirReservoir BuildDecoupledCanonicalSim(uint32_t candidates,
                                                 bool decoupleConfidence,
                                                 RngFn &&nextFloat,
                                                 bool &outCanonOccluded)
{
    const uint32_t canonSeed16 = std::min(uint32_t(nextFloat() * 16.0f), 15u);
    qray::RestirReservoir res;
    for (uint32_t i = 0u; i < candidates; i++)
    {
        const uint32_t li = SampleSimProposalLight(nextFloat);
        const float target = SimLightTarget(li);
        const float weight = target / SimLightProposalPdf(li);
        qray::RestirAddSample(res, qray::RestirPackLightSample(li, canonSeed16),
                              weight, target, nextFloat());
    }
    if (decoupleConfidence)
    {
        qray::RestirSetConfidence(res, qray::kRestirCanonicalConfidence);
    }

    outCanonOccluded = false;
    if (qray::RestirIsUsable(res) && !EvalSimVisibility(res.lightIndex, nextFloat))
    {
        outCanonOccluded = true;
        res.lightIndex = qray::kRestirLightIndexNone;
        res.weightSum = 0.0f;
        res.selectedTarget = 0.0f;
    }
    return res;
}

template <typename RngFn>
void MergeSimNeighbor(qray::RestirReservoir &dst,
                      qray::RestirReservoir src,
                      uint32_t maxConfidence,
                      RngFn &&nextFloat)
{
    if (!qray::RestirHasValidHistory(src))
    {
        return;
    }

    qray::RestirClampSamples(src, maxConfidence);
    const float tgt = qray::RestirIsUsable(src)
        ? SimLightTarget(qray::RestirLightId(src.lightIndex))
        : 0.0f;
    const float cAt = qray::RestirIsUsable(dst)
        ? SimLightTarget(qray::RestirLightId(dst.lightIndex))
        : 0.0f;
    qray::RestirMerge(dst, src, tgt, cAt, nextFloat());
}

template <typename RngFn>
double ShadeAndRecordSimPixel(qray::RestirReservoir &chosen,
                              uint32_t canonLight,
                              bool canonOccluded,
                              RngFn &&nextFloat)
{
    if (!qray::RestirIsUsable(chosen))
    {
        return 0.0;
    }

    const bool isCanon = (chosen.lightIndex == canonLight) && !canonOccluded;
    if (isCanon || EvalSimVisibility(chosen.lightIndex, nextFloat))
    {
        return double(qray::RestirWeight(chosen)) *
               double(SimLightTarget(qray::RestirLightId(chosen.lightIndex)));
    }

    chosen.lightIndex = qray::kRestirLightIndexNone;
    chosen.weightSum = 0.0f;
    chosen.selectedTarget = 0.0f;
    return 0.0;
}

template <typename RngFn>
double StepSimFrame(std::array<qray::RestirReservoir, 3> &history,
                    uint32_t candidates,
                    bool decoupleConfidence,
                    RngFn &&nextFloat)
{
    std::array<qray::RestirReservoir, 3> inter = {};
    std::array<uint32_t, 3> canonLights = {};
    std::array<bool, 3> canonOcc = {};
    for (size_t p = 0u; p < 3u; p++)
    {
        inter[p] = BuildDecoupledCanonicalSim(candidates, decoupleConfidence, nextFloat, canonOcc[p]);
        canonLights[p] = qray::RestirIsUsable(inter[p]) ? inter[p].lightIndex : qray::kRestirLightIndexNone;
        const uint32_t histCap = qray::RestirIsValidZero(history[p]) ? 4u : 16u;
        MergeSimNeighbor(inter[p], history[p], histCap, nextFloat);
    }

    double pixel0Shaded = 0.0;
    for (size_t p = 0u; p < 3u; p++)
    {
        qray::RestirReservoir chosen = inter[p];
        MergeSimNeighbor(chosen, inter[(p + 1u) % 3u], 4u, nextFloat);
        MergeSimNeighbor(chosen, inter[(p + 2u) % 3u], 4u, nextFloat);
        qray::RestirClampSamples(chosen, 20u);

        const double shaded = ShadeAndRecordSimPixel(chosen, canonLights[p], canonOcc[p], nextFloat);
        history[p] = chosen;
        if (p == 0u)
        {
            pixel0Shaded = shaded;
        }
    }
    return pixel0Shaded;
}

SimConfidenceStats RunTemporalSpatialConfidenceSim(uint32_t candidates,
                                                 bool decoupleConfidence,
                                                 int trials)
{
    constexpr int kFrames = 24;
    uint32_t rng = 0x2F6E2B1u ^ (candidates * 4099u + (decoupleConfidence ? 17u : 0u));
    auto nextFloat = [&rng]() -> float {
        rng = rng * 1664525u + 1013904223u;
        return float(rng >> 8) * (1.0f / 16777216.0f);
    };

    double sum = 0.0;
    double sumSq = 0.0;
    uint64_t sampleCountTotal = 0u;
    for (int t = 0; t < trials; t++)
    {
        std::array<qray::RestirReservoir, 3> history = {};
        for (int f = 0; f < kFrames; f++)
        {
            const double shaded = StepSimFrame(history, candidates, decoupleConfidence, nextFloat);
            if (f >= kFrames / 2)
            {
                sum += shaded;
                sumSq += shaded * shaded;
                sampleCountTotal++;
            }
        }
    }

    const double mean = sum / double(sampleCountTotal);
    return { mean, std::max(0.0, (sumSq / double(sampleCountTotal)) - mean * mean) };
}

void TestCanonicalConfidenceHelperInvariants()
{
    qray::RestirReservoir emptyRes;
    qray::RestirSetConfidence(emptyRes, qray::kRestirCanonicalConfidence);
    CHECK(emptyRes.sampleCount == 0u && emptyRes.weightSum == 0.0f,
          "RestirSetConfidence must remain a no-op on empty reservoirs");

    const uint32_t sampleCounts[4] = { 1u, 4u, 8u, 64u };
    for (uint32_t sc : sampleCounts)
    {
        qray::RestirReservoir r = MakeReservoir(2u, sc, float(sc) * 7.5f, 3.0f);
        const float origW = qray::RestirWeight(r);
        qray::RestirSetConfidence(r, 0u);
        CHECK(r.sampleCount == sc, "RestirSetConfidence must ignore zero confidence");
        qray::RestirSetConfidence(r, qray::kRestirCanonicalConfidence);
        CHECK(r.sampleCount == qray::kRestirCanonicalConfidence &&
                  NearlyEqual(qray::RestirWeight(r), origW),
              "RestirSetConfidence(%u->4) must preserve W=%.4f", sc, origW);
    }

    qray::RestirReservoir zero64 = MakeReservoir(qray::kRestirLightIndexNone, 64u, 0.0f, 0.0f);
    qray::RestirSetConfidence(zero64, qray::kRestirCanonicalConfidence);
    CHECK(qray::RestirIsValidZero(zero64) && zero64.sampleCount == qray::kRestirCanonicalConfidence,
          "RestirSetConfidence must preserve valid-zero occluded state at canonical confidence");
}

void TestCanonicalConfidenceDecouplingUnbiasedAndMonotonicAcrossM()
{
    TestCanonicalConfidenceHelperInvariants();

    constexpr int kTrials = 2500;
    constexpr double kExactVisible = 4.0;
    const SimConfidenceStats raw4 = RunTemporalSpatialConfidenceSim(4u, false, kTrials);
    const SimConfidenceStats raw64 = RunTemporalSpatialConfidenceSim(64u, false, kTrials);
    CHECK(raw64.variance > raw4.variance * 1.8,
          "uncapped confidence worsens steady-state variance from M=4 (%.3f) to M=64 (%.3f)",
          raw4.variance, raw64.variance);

    const SimConfidenceStats dec1 = RunTemporalSpatialConfidenceSim(1u, true, kTrials);
    const SimConfidenceStats dec4 = RunTemporalSpatialConfidenceSim(4u, true, kTrials);
    const SimConfidenceStats dec8 = RunTemporalSpatialConfidenceSim(8u, true, kTrials);
    const SimConfidenceStats dec64 = RunTemporalSpatialConfidenceSim(64u, true, kTrials);

    const bool allUnbiased =
        std::fabs(dec1.mean - kExactVisible) < 0.08 &&
        std::fabs(dec4.mean - kExactVisible) < 0.06 &&
        std::fabs(dec8.mean - kExactVisible) < 0.06 &&
        std::fabs(dec64.mean - kExactVisible) < 0.06;
    CHECK(allUnbiased,
          "canonical confidence decoupling must keep temporal+spatial ReSTIR unbiased across M=1..64 "
          "(means: %.3f, %.3f, %.3f, %.3f vs %.2f)",
          dec1.mean, dec4.mean, dec8.mean, dec64.mean, kExactVisible);
    const bool monotonicVar =
        dec4.variance < dec1.variance &&
        dec8.variance <= dec4.variance * 1.05 &&
        dec64.variance <= dec8.variance * 1.05 &&
        dec64.variance < raw64.variance * 0.45;
    CHECK(monotonicVar,
          "canonical confidence decoupling cuts M=64 variance monotonically (v1=%.3f, v4=%.3f, "
          "v8=%.3f, v64=%.3f vs raw64=%.3f)",
          dec1.variance, dec4.variance, dec8.variance, dec64.variance, raw64.variance);
}

void TestCanonTintPackAndIntermediateRoundTrip()
{
    struct TintCase
    {
        float r;
        float g;
        float b;
        float expR;
        float expG;
        float expB;
        float tolRB;
        float tolG;
    };
    const float nanVal = std::numeric_limits<float>::quiet_NaN();
    const TintCase cases[] = {
        { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1e-6f, 1e-6f },
        { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1e-6f, 1e-6f },
        { 0.25f, 0.75f, 0.50f, 0.25f, 0.75f, 0.50f, 1.0f / 31.0f + 1e-5f, 1.0f / 63.0f + 1e-5f },
        { -0.4f, 1.8f, nanVal, 0.0f, 1.0f, 0.0f, 1e-6f, 1e-6f },
    };

    for (const TintCase &tc : cases)
    {
        const uint16_t packed = qray::PackRestirCanonTint16(tc.r, tc.g, tc.b);
        float outR = -1.0f;
        float outG = -1.0f;
        float outB = -1.0f;
        qray::UnpackRestirCanonTint16(packed, outR, outG, outB);
        CHECK(std::fabs(outR - tc.expR) <= tc.tolRB, "R5 unpack out of range (%.4f vs %.4f)",
              outR, tc.expR);
        CHECK(std::fabs(outG - tc.expG) <= tc.tolG, "G6 unpack out of range (%.4f vs %.4f)",
              outG, tc.expG);
        CHECK(std::fabs(outB - tc.expB) <= tc.tolRB, "B5 unpack out of range (%.4f vs %.4f)",
              outB, tc.expB);
    }

    const uint32_t testLights[] = { 0u, 17u, 4095u, qray::kRestirLightIndexNone };
    for (const uint32_t lightIdx : testLights)
    {
        const qray::RestirReservoir src = MakeReservoir(lightIdx, 19u, 12.5f, 0.8f);

        uint32_t outFlags = 0u;
        uint32_t outCanon = 0u;
        float outR = 0.0f;
        float outG = 0.0f;
        float outB = 0.0f;
        const qray::RestirReservoir packedTinted = qray::RestirPackIntermediate(
            src, qray::kRestirFlagCanonTinted, 17u, 0.35f, 0.72f, 0.90f);
        const qray::RestirReservoir unpackedTinted = qray::RestirUnpackIntermediate(
            packedTinted, outFlags, outCanon, outR, outG, outB);
        CHECK(unpackedTinted.lightIndex == lightIdx && unpackedTinted.sampleCount == 19u,
              "tinted intermediate must preserve lightIndex %u and M", lightIdx);
        CHECK((outFlags & qray::kRestirFlagCanonTinted) != 0u && outCanon == 17u,
              "tinted intermediate must preserve canonical flag and light");
        CHECK(std::fabs(outR - 0.35f) <= 1.0f / 31.0f + 1e-5f &&
                  std::fabs(outG - 0.72f) <= 1.0f / 63.0f + 1e-5f &&
                  std::fabs(outB - 0.90f) <= 1.0f / 31.0f + 1e-5f,
              "tinted intermediate R5G6B5 error exceeded quantization step");
        if (lightIdx < qray::kRestirLightIndexNone)
        {
            CHECK(qray::RestirIsUsable(unpackedTinted),
                  "unpacked usable reservoir must remain usable for spatial reuse");
        }

        const qray::RestirReservoir seededSrc =
            MakeReservoir(qray::RestirPackLightSample(lightIdx, 0xBEEFu), 19u, 12.5f, 0.8f);
        const qray::RestirReservoir packedUntinted =
            qray::RestirPackIntermediate(seededSrc, 0u, lightIdx, 0.35f, 0.72f, 0.90f);
        const qray::RestirReservoir unpackedUntinted = qray::RestirUnpackIntermediate(
            packedUntinted, outFlags, outCanon, outR, outG, outB);
        CHECK(qray::RestirLightId(unpackedUntinted.lightIndex) == lightIdx &&
                  qray::RestirSampleSeed16(unpackedUntinted.lightIndex) == 0xBEEFu &&
                  outFlags == 0u && outCanon == lightIdx && NearlyEqual(outR, 0.0f) &&
                  NearlyEqual(outG, 0.0f) && NearlyEqual(outB, 0.0f),
              "untinted intermediate must preserve lightId, seed16, and clear tint");
    }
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
    TestPreReuseCanonicalOcclusionUnbiasedPairwiseMis();
    TestSunCandidateDefensiveMixUnbiased();
    TestUnoccludedMeanPartitionDropClamp();
    TestPackedSampleSeedAndMaskedAreaUnbiased();
    TestOccludedCandidateCullingUnbiasedAndMonotonicVariance();
    TestCanonicalConfidenceDecouplingUnbiasedAndMonotonicAcrossM();
    TestCanonTintPackAndIntermediateRoundTrip();

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
