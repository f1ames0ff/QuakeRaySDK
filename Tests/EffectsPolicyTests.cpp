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

#include <qray/effects_policy.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

namespace
{

int g_failures = 0;

void ExpectTrue(bool cond, const char *msg)
{
    if (!cond)
    {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

void ExpectNear(float actual, float expected, float eps, const char *msg)
{
    if (!std::isfinite(actual) || std::fabs(actual - expected) > eps)
    {
        std::fprintf(stderr, "FAIL: %s (got %.6f, expected %.6f)\n", msg, actual, expected);
        ++g_failures;
    }
}

void ExpectStrEq(const char *actual, const char *expected, const char *msg)
{
    if (actual == nullptr || expected == nullptr || std::strcmp(actual, expected) != 0)
    {
        std::fprintf(stderr, "FAIL: %s (got '%s', expected '%s')\n",
                     msg,
                     actual != nullptr ? actual : "<null>",
                     expected != nullptr ? expected : "<null>");
        ++g_failures;
    }
}

void TestDefaultEffectsSettings()
{
    const QrEffectsDefaults d = qrGetDefaultEffectsSettings();
    ExpectTrue(d.bloom == 1, "default bloom enabled");
    ExpectNear(d.bloomIntensity, 0.4f, 1e-5f, "default bloom intensity");
    ExpectTrue(d.bloomQuality == 2, "default bloom quality");
    ExpectNear(d.dofNear, 1.0f, 1e-5f, "default dof near");
    ExpectTrue(d.tonemapType == int(QR_TONEMAP_MODE_Q2RTX), "default tonemap is Q2RTX (Filmic Reinhard)");
    ExpectTrue(d.tonemapType == int(QR_DEFAULT_TONEMAP_MODE), "default tonemap matches QR_DEFAULT_TONEMAP_MODE");
    ExpectNear(QR_DEFAULT_TONEMAP, 1.0f, 1e-5f, "default tonemap float macro is 1.0");
    ExpectStrEq(QR_DEFAULT_TONEMAP_STR, "1", "default tonemap string macro is 1");

    ExpectTrue(qrResolveTonemapMode(nullptr) == uint32_t(QR_TONEMAP_MODE_Q2RTX),
               "null tonemap params resolve to Q2RTX");
    QrDrawFrameTonemappingParams explicitTm{};
    explicitTm.tonemapType = uint32_t(QR_TONEMAP_MODE_SDR);
    ExpectTrue(qrResolveTonemapMode(&explicitTm) == uint32_t(QR_TONEMAP_MODE_SDR),
               "explicit SDR tonemap param resolves to SDR");
    explicitTm.tonemapType = uint32_t(QR_TONEMAP_MODE_OFF);
    ExpectTrue(qrResolveTonemapMode(&explicitTm) == uint32_t(QR_TONEMAP_MODE_OFF),
               "explicit Off tonemap param resolves to Off");
    explicitTm.tonemapType = 99u;
    ExpectTrue(qrResolveTonemapMode(&explicitTm) == uint32_t(QR_TONEMAP_MODE_MAX),
               "out-of-range tonemap param clamps to QR_TONEMAP_MODE_MAX");
    ExpectNear(d.tonemapPower, 1.0f, 1e-5f, "default tonemap power");
    ExpectNear(d.tonemapWhitePoint, 20.0f, 1e-5f, "default tonemap white point");
    ExpectNear(d.tonemapChroma, 0.8f, 1e-5f, "default tonemap chroma");
    ExpectNear(d.tonemapDesaturation, 0.0f, 1e-5f, "default tonemap desaturation");
    ExpectTrue(d.hdrDisplayMode == int(QR_HDR_DISPLAY_MODE_OFF), "default HDR display Off");
    ExpectNear(d.hdrPeakBrightnessNits, 1000.0f, 1e-3f, "default HDR peak nits");
    ExpectNear(d.hdrPaperWhiteNits, 200.0f, 1e-3f, "default HDR paper white");
    ExpectNear(d.exposureBias, 0.0f, 1e-5f, "default exposure bias");
    ExpectNear(d.exposureLowPercentile, 25.0f, 1e-4f, "default exposure low percentile");
    ExpectNear(d.exposureHighPercentile, 72.0f, 1e-4f, "default exposure high percentile");
    ExpectNear(d.exposureMinLuminance, 0.0035f, 1e-6f, "default exposure min luminance");
    ExpectNear(d.exposureMaxLuminance, 16.0f, 1e-4f, "default exposure max luminance");
    ExpectNear(d.filmGrain, 0.5f, 1e-5f, "default film grain is 50%");
    ExpectNear(d.localExposure, 0.30f, 1e-5f, "default local exposure is 30%");
    ExpectNear(d.waterDropsIntensity, 2.0f, 1e-5f, "default water drops intensity");
    ExpectTrue(d.underwater == 1, "default underwater atmosphere enabled");
    ExpectNear(d.underwaterMurkIntensity, 1.0f, 1e-5f, "default underwater murk intensity");
    ExpectNear(d.underwaterMurkDensity, 1.0f, 1e-5f, "default underwater murk density");
    ExpectNear(d.underwaterBlurStrength, 1.0f, 1e-5f, "default underwater blur strength");
    ExpectNear(d.underwaterParticleIntensity, 1.0f, 1e-5f, "default underwater particle intensity");
    ExpectNear(d.underwaterParticleDensity, 1.0f, 1e-5f, "default underwater particle density");
}

void TestTonemapMenuCatalogAndStepping()
{
    ExpectTrue(qrGetTonemapMenuCount() == 6, "tonemap menu has 6 modes");

    const QrTonemapMenuEntry *table = qrGetTonemapMenuTable();
    ExpectTrue(table != nullptr, "tonemap menu table non-null");
    ExpectTrue(table[0].value == int(QR_TONEMAP_MODE_Q2RTX), "Q2RTX is first entry");
    ExpectStrEq(table[0].label, "Q2RTX (HDR)", "Q2RTX label");
    ExpectTrue(table[1].value == int(QR_TONEMAP_MODE_REINHARD), "Reinhard is second entry");
    ExpectStrEq(table[1].label, "Reinhard (HDR)", "Reinhard label");
    ExpectTrue(table[4].value == int(QR_TONEMAP_MODE_SDR), "SDR is fifth entry");
    ExpectStrEq(table[4].label, "SDR", "SDR label");
    ExpectTrue(table[5].value == int(QR_TONEMAP_MODE_OFF), "Off is last entry");
    ExpectStrEq(table[5].label, "Off (HDR)", "Off label");

    bool seen[QR_TONEMAP_MODE_COUNT] = {};
    for (int i = 0; i < qrGetTonemapMenuCount(); ++i)
    {
        const int mode = qrGetTonemapMenuValueAt(i);
        ExpectTrue(mode >= 0 && mode <= int(QR_TONEMAP_MODE_MAX), "menu value in range");
        ExpectTrue(!seen[mode], "each tonemap mode appears at most once");
        seen[mode] = true;
        ExpectTrue(qrGetTonemapMenuIndexFromValue(mode) == i, "menu index round-trips");
    }

    ExpectTrue(qrGetTonemapMenuIndexFromValue(-1) == 0, "unknown negative maps to Q2RTX");
    ExpectTrue(qrGetTonemapMenuIndexFromValue(99) == 0, "unknown large maps to Q2RTX");
    ExpectStrEq(qrGetTonemapMenuLabel(99), "Q2RTX (HDR)", "unknown label falls back to Q2RTX");

    ExpectTrue(qrStepTonemapMenuValue(int(QR_TONEMAP_MODE_Q2RTX), 1) == int(QR_TONEMAP_MODE_REINHARD),
               "step forward from Q2RTX");
    ExpectTrue(qrStepTonemapMenuValue(int(QR_TONEMAP_MODE_Q2RTX), -1) == int(QR_TONEMAP_MODE_OFF),
               "step backward wraps from Q2RTX to Off");
    ExpectTrue(qrStepTonemapMenuValue(int(QR_TONEMAP_MODE_OFF), 1) == int(QR_TONEMAP_MODE_Q2RTX),
               "step forward wraps from Off to Q2RTX");
    ExpectTrue(qrStepTonemapMenuValue(int(QR_TONEMAP_MODE_ACES), 0) == int(QR_TONEMAP_MODE_ACES),
               "zero step keeps mode");

    const char *const *engineLabels = qrGetTonemapEngineLabels();
    ExpectStrEq(engineLabels[QR_TONEMAP_MODE_OFF], "Linear (Off)", "engine Off label");
    ExpectStrEq(engineLabels[QR_TONEMAP_MODE_Q2RTX], "Filmic Reinhard", "engine Q2RTX label");
    ExpectStrEq(engineLabels[QR_TONEMAP_MODE_SDR], "Classic SDR", "engine SDR label");
}

void TestHdrDisplayMenuHelpers()
{
    ExpectStrEq(qrGetHdrDisplayMenuLabel(0, int(QR_HDR_DISPLAY_MODE_OFF)), "Not Available", "unsupported off label");
    ExpectStrEq(qrGetHdrDisplayMenuLabel(0, int(QR_HDR_DISPLAY_MODE_AUTO)), "Not Available", "unsupported auto label");
    ExpectStrEq(qrGetHdrDisplayMenuLabel(1, int(QR_HDR_DISPLAY_MODE_OFF)), "HDR Off", "supported off label");
    ExpectStrEq(qrGetHdrDisplayMenuLabel(1, int(QR_HDR_DISPLAY_MODE_AUTO)), "HDR On", "supported auto label");
    ExpectStrEq(qrGetHdrDisplayMenuLabel(1, int(QR_HDR_DISPLAY_MODE_HDR10_PQ)), "HDR On", "supported PQ label");

    ExpectTrue(qrToggleHdrDisplayMenuMode(0, int(QR_HDR_DISPLAY_MODE_OFF)) == int(QR_HDR_DISPLAY_MODE_OFF),
               "unsupported toggle preserves Off");
    ExpectTrue(qrToggleHdrDisplayMenuMode(0, int(QR_HDR_DISPLAY_MODE_AUTO)) == int(QR_HDR_DISPLAY_MODE_AUTO),
               "unsupported toggle preserves Auto");
    ExpectTrue(qrToggleHdrDisplayMenuMode(1, int(QR_HDR_DISPLAY_MODE_OFF)) == int(QR_HDR_DISPLAY_MODE_AUTO),
               "supported toggle enables Auto");
    ExpectTrue(qrToggleHdrDisplayMenuMode(1, int(QR_HDR_DISPLAY_MODE_AUTO)) == int(QR_HDR_DISPLAY_MODE_OFF),
               "supported toggle from Auto disables HDR");
    ExpectTrue(qrToggleHdrDisplayMenuMode(1, int(QR_HDR_DISPLAY_MODE_SCRGB)) == int(QR_HDR_DISPLAY_MODE_OFF),
               "supported toggle from scRGB disables HDR");
}

void TestSliderAndLegacyExposureHelpers()
{
    const float nanVal = std::numeric_limits<float>::quiet_NaN();
    const float infVal = std::numeric_limits<float>::infinity();

    ExpectNear(qrGetEffectsSliderPercent(0.4f, 0.4f, 1), 100.0f, 1e-4f, "full bloom slider 100%");
    ExpectNear(qrGetEffectsSliderPercent(0.5f, 1.0f, 1), 50.0f, 1e-4f, "half grain slider 50%");
    ExpectNear(qrGetEffectsSliderPercent(1.5f, 1.0f, 1), 100.0f, 1e-4f, "over-max clamps to 100%");
    ExpectNear(qrGetEffectsSliderPercent(0.5f, 1.0f, 0), 0.0f, 1e-4f, "disabled yields 0%");
    ExpectNear(qrGetEffectsSliderPercent(-0.2f, 1.0f, 1), 0.0f, 1e-4f, "negative yields 0%");
    ExpectNear(qrGetEffectsSliderPercent(0.5f, 0.0f, 1), 0.0f, 1e-4f, "zero max yields 0%");
    ExpectNear(qrGetEffectsSliderPercent(nanVal, 1.0f, 1), 0.0f, 1e-4f, "NaN value yields 0%");
    ExpectNear(qrGetEffectsSliderPercent(infVal, 1.0f, 1), 0.0f, 1e-4f, "Inf value yields 0%");

    ExpectTrue(qrIsLegacyExposureMeteringTuple(70.0f, 90.0f, 0.02f, 1.0f) == 1,
               "legacy exposure tuple detected");
    ExpectTrue(qrIsLegacyExposureMeteringTuple(25.0f, 85.0f, 0.0035f, 16.0f) == 0,
               "calibrated exposure tuple is not legacy");
    ExpectTrue(qrIsLegacyExposureMeteringTuple(65.0f, 90.0f, 0.02f, 1.0f) == 0,
               "custom exposure tuple preserved");
}

} // namespace

int main()
{
    TestDefaultEffectsSettings();
    TestTonemapMenuCatalogAndStepping();
    TestHdrDisplayMenuHelpers();
    TestSliderAndLegacyExposureHelpers();
    return g_failures == 0 ? 0 : 1;
}
