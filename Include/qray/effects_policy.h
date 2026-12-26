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

#ifndef QR_EFFECTS_POLICY_H_
#define QR_EFFECTS_POLICY_H_

#include <math.h>

#include "qray.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Canonical default values and normalized slider ranges shared across SDK and hosts. */
#define QR_DEFAULT_BLOOM 1.0f
#define QR_DEFAULT_BLOOM_STR "1"
#define QR_DEFAULT_BLOOM_INTENSITY 0.4f
#define QR_DEFAULT_BLOOM_INTENSITY_STR "0.4"
#define QR_SLIDER_MAX_BLOOM_INTENSITY 0.4f
#define QR_DEFAULT_BLOOM_QUALITY 2.0f
#define QR_DEFAULT_BLOOM_QUALITY_STR "2"

#define QR_DEFAULT_DOF_NEAR 1.0f
#define QR_DEFAULT_DOF_NEAR_STR "1.0"
#define QR_SLIDER_MAX_DOF_NEAR 1.0f

#define QR_TONEMAP_MENU_COUNT ((int)QR_TONEMAP_MODE_COUNT)

#define QR_DEFAULT_TONEMAP_MODE QR_TONEMAP_MODE_Q2RTX
#define QR_DEFAULT_TONEMAP 1.0f
#define QR_DEFAULT_TONEMAP_STR "1"
#define QR_DEFAULT_TONEMAP_POWER 1.0f
#define QR_DEFAULT_TONEMAP_POWER_STR "1.0"
#define QR_SLIDER_MAX_TONEMAP_POWER 1.0f
#define QR_DEFAULT_TONEMAP_WHITE_POINT 20.0f
#define QR_DEFAULT_TONEMAP_WHITE_POINT_STR "20"
#define QR_DEFAULT_TONEMAP_CHROMA 0.8f
#define QR_DEFAULT_TONEMAP_CHROMA_STR "0.8"
#define QR_DEFAULT_TONEMAP_DESAT 0.0f
#define QR_DEFAULT_TONEMAP_DESAT_STR "0.0"

#define QR_DEFAULT_HDR_MODE 0.0f
#define QR_DEFAULT_HDR_MODE_STR "0"
#define QR_DEFAULT_HDR_PEAK_NITS 1000.0f
#define QR_DEFAULT_HDR_PEAK_NITS_STR "1000"
#define QR_DEFAULT_HDR_PAPER_WHITE 200.0f
#define QR_DEFAULT_HDR_PAPER_WHITE_STR "200"

#define QR_DEFAULT_EXPOSURE_BIAS 0.0f
#define QR_DEFAULT_EXPOSURE_BIAS_STR "0"
#define QR_DEFAULT_EXPOSURE_LOW_PERCENTILE 25.0f
#define QR_DEFAULT_EXPOSURE_LOW_PERCENTILE_STR "25"
#define QR_DEFAULT_EXPOSURE_HIGH_PERCENTILE 72.0f
#define QR_DEFAULT_EXPOSURE_HIGH_PERCENTILE_STR "72"
#define QR_DEFAULT_EXPOSURE_MIN_LUMINANCE 0.0035f
#define QR_DEFAULT_EXPOSURE_MIN_LUMINANCE_STR "0.0035"
#define QR_DEFAULT_EXPOSURE_MAX_LUMINANCE 16.0f
#define QR_DEFAULT_EXPOSURE_MAX_LUMINANCE_STR "16.0"

#define QR_DEFAULT_EF_DAMAGE 1.0f
#define QR_DEFAULT_EF_DAMAGE_STR "1"
#define QR_DEFAULT_EF_DAMAGE_STRENGTH 1.0f
#define QR_DEFAULT_EF_DAMAGE_STRENGTH_STR "1.0"
#define QR_SLIDER_MAX_EF_DAMAGE_STRENGTH 1.0f

#define QR_DEFAULT_EF_LIQUID 1.0f
#define QR_DEFAULT_EF_LIQUID_STR "1"
#define QR_DEFAULT_EF_LIQUID_STRENGTH 1.0f
#define QR_DEFAULT_EF_LIQUID_STRENGTH_STR "1.0"
#define QR_SLIDER_MAX_EF_LIQUID_STRENGTH 1.0f

#define QR_DEFAULT_SHARPEN 2.0f
#define QR_DEFAULT_SHARPEN_STR "2"
#define QR_DEFAULT_SHARPEN_STRENGTH 1.0f
#define QR_DEFAULT_SHARPEN_STRENGTH_STR "1.0"
#define QR_SLIDER_MAX_SHARPEN_STRENGTH 1.0f

#define QR_DEFAULT_VIGNETTE 1.0f
#define QR_DEFAULT_VIGNETTE_STR "1.0"
#define QR_SLIDER_MAX_VIGNETTE 1.0f

#define QR_DEFAULT_FILMGRAIN 0.5f
#define QR_DEFAULT_FILMGRAIN_STR "0.5"
#define QR_SLIDER_MAX_FILMGRAIN 1.0f

#define QR_DEFAULT_LOCAL_EXPOSURE 0.30f
#define QR_DEFAULT_LOCAL_EXPOSURE_STR "0.30"
#define QR_SLIDER_MAX_LOCAL_EXPOSURE 1.0f

#define QR_DEFAULT_DISTORTION 1.0f
#define QR_DEFAULT_DISTORTION_STR "1"

#define QR_DEFAULT_MOTIONBLUR 1.0f
#define QR_DEFAULT_MOTIONBLUR_STR "1"
#define QR_DEFAULT_MOTIONBLUR_INTENSITY 1.0f
#define QR_DEFAULT_MOTIONBLUR_INTENSITY_STR "1.0"
#define QR_SLIDER_MAX_MOTIONBLUR_INTENSITY 1.0f

#define QR_DEFAULT_CHROMATIC_ABERRATION 1.0f
#define QR_DEFAULT_CHROMATIC_ABERRATION_STR "1.0"
#define QR_SLIDER_MAX_CHROMATIC_ABERRATION 1.0f

#define QR_DEFAULT_WATERDROPS 1.0f
#define QR_DEFAULT_WATERDROPS_STR "1"
#define QR_DEFAULT_WATERDROPS_INTENSITY 2.0f
#define QR_DEFAULT_WATERDROPS_INTENSITY_STR "2.0"
#define QR_SLIDER_MAX_WATERDROPS_INTENSITY 2.0f

#define QR_DEFAULT_UNDERWATER 1.0f
#define QR_DEFAULT_UNDERWATER_STR "1"
#define QR_DEFAULT_UNDERWATER_MURK_INTENSITY 1.0f
#define QR_DEFAULT_UNDERWATER_MURK_INTENSITY_STR "1.0"
#define QR_SLIDER_MAX_UNDERWATER_MURK_INTENSITY 2.0f
#define QR_DEFAULT_UNDERWATER_MURK_DENSITY 1.0f
#define QR_DEFAULT_UNDERWATER_MURK_DENSITY_STR "1.0"
#define QR_SLIDER_MAX_UNDERWATER_MURK_DENSITY 3.0f
#define QR_DEFAULT_UNDERWATER_MURK_SOFTNESS 1.0f
#define QR_DEFAULT_UNDERWATER_MURK_SOFTNESS_STR "1.0"
#define QR_SLIDER_MAX_UNDERWATER_MURK_SOFTNESS 2.0f
#define QR_DEFAULT_UNDERWATER_BLUR_STRENGTH 1.0f
#define QR_DEFAULT_UNDERWATER_BLUR_STRENGTH_STR "1.0"
#define QR_SLIDER_MAX_UNDERWATER_BLUR_STRENGTH 2.0f
#define QR_DEFAULT_UNDERWATER_PARTICLE_INTENSITY 1.0f
#define QR_DEFAULT_UNDERWATER_PARTICLE_INTENSITY_STR "1.0"
#define QR_SLIDER_MAX_UNDERWATER_PARTICLE_INTENSITY 2.0f
#define QR_DEFAULT_UNDERWATER_PARTICLE_DENSITY 1.0f
#define QR_DEFAULT_UNDERWATER_PARTICLE_DENSITY_STR "1.0"
#define QR_SLIDER_MAX_UNDERWATER_PARTICLE_DENSITY 2.0f

typedef struct QrTonemapMenuEntry
{
    int         value;
    const char *label;
} QrTonemapMenuEntry;

typedef struct QrEffectsDefaults
{
    int   bloom;
    float bloomIntensity;
    int   bloomQuality;
    float dofNear;
    int   tonemapType;
    float tonemapPower;
    float tonemapWhitePoint;
    float tonemapChroma;
    float tonemapDesaturation;
    int   hdrDisplayMode;
    float hdrPeakBrightnessNits;
    float hdrPaperWhiteNits;
    float exposureBias;
    float exposureLowPercentile;
    float exposureHighPercentile;
    float exposureMinLuminance;
    float exposureMaxLuminance;
    int   damageEffect;
    float damageEffectStrength;
    int   liquidEffect;
    float liquidEffectStrength;
    int   sharpen;
    float sharpenStrength;
    float vignette;
    float filmGrain;
    float localExposure;
    int   distortion;
    int   motionBlur;
    float motionBlurIntensity;
    float chromaticAberration;
    int   waterDrops;
    float waterDropsIntensity;
    int   underwater;
    float underwaterMurkIntensity;
    float underwaterMurkDensity;
    float underwaterMurkSoftness;
    float underwaterBlurStrength;
    float underwaterParticleIntensity;
    float underwaterParticleDensity;
} QrEffectsDefaults;

/* Returns the full SDK default post-effects, tonemapping, and HDR display configuration. */
static inline QrEffectsDefaults qrGetDefaultEffectsSettings(void)
{
    QrEffectsDefaults d;
    d.bloom = (int)QR_DEFAULT_BLOOM;
    d.bloomIntensity = QR_DEFAULT_BLOOM_INTENSITY;
    d.bloomQuality = (int)QR_DEFAULT_BLOOM_QUALITY;
    d.dofNear = QR_DEFAULT_DOF_NEAR;
    d.tonemapType = (int)QR_DEFAULT_TONEMAP_MODE;
    d.tonemapPower = QR_DEFAULT_TONEMAP_POWER;
    d.tonemapWhitePoint = QR_DEFAULT_TONEMAP_WHITE_POINT;
    d.tonemapChroma = QR_DEFAULT_TONEMAP_CHROMA;
    d.tonemapDesaturation = QR_DEFAULT_TONEMAP_DESAT;
    d.hdrDisplayMode = (int)QR_HDR_DISPLAY_MODE_OFF;
    d.hdrPeakBrightnessNits = QR_DEFAULT_HDR_PEAK_NITS;
    d.hdrPaperWhiteNits = QR_DEFAULT_HDR_PAPER_WHITE;
    d.exposureBias = QR_DEFAULT_EXPOSURE_BIAS;
    d.exposureLowPercentile = QR_DEFAULT_EXPOSURE_LOW_PERCENTILE;
    d.exposureHighPercentile = QR_DEFAULT_EXPOSURE_HIGH_PERCENTILE;
    d.exposureMinLuminance = QR_DEFAULT_EXPOSURE_MIN_LUMINANCE;
    d.exposureMaxLuminance = QR_DEFAULT_EXPOSURE_MAX_LUMINANCE;
    d.damageEffect = (int)QR_DEFAULT_EF_DAMAGE;
    d.damageEffectStrength = QR_DEFAULT_EF_DAMAGE_STRENGTH;
    d.liquidEffect = (int)QR_DEFAULT_EF_LIQUID;
    d.liquidEffectStrength = QR_DEFAULT_EF_LIQUID_STRENGTH;
    d.sharpen = (int)QR_DEFAULT_SHARPEN;
    d.sharpenStrength = QR_DEFAULT_SHARPEN_STRENGTH;
    d.vignette = QR_DEFAULT_VIGNETTE;
    d.filmGrain = QR_DEFAULT_FILMGRAIN;
    d.localExposure = QR_DEFAULT_LOCAL_EXPOSURE;
    d.distortion = (int)QR_DEFAULT_DISTORTION;
    d.motionBlur = (int)QR_DEFAULT_MOTIONBLUR;
    d.motionBlurIntensity = QR_DEFAULT_MOTIONBLUR_INTENSITY;
    d.chromaticAberration = QR_DEFAULT_CHROMATIC_ABERRATION;
    d.waterDrops = (int)QR_DEFAULT_WATERDROPS;
    d.waterDropsIntensity = QR_DEFAULT_WATERDROPS_INTENSITY;
    d.underwater = (int)QR_DEFAULT_UNDERWATER;
    d.underwaterMurkIntensity = QR_DEFAULT_UNDERWATER_MURK_INTENSITY;
    d.underwaterMurkDensity = QR_DEFAULT_UNDERWATER_MURK_DENSITY;
    d.underwaterMurkSoftness = QR_DEFAULT_UNDERWATER_MURK_SOFTNESS;
    d.underwaterBlurStrength = QR_DEFAULT_UNDERWATER_BLUR_STRENGTH;
    d.underwaterParticleIntensity = QR_DEFAULT_UNDERWATER_PARTICLE_INTENSITY;
    d.underwaterParticleDensity = QR_DEFAULT_UNDERWATER_PARTICLE_DENSITY;
    return d;
}

/* Normalizes a strength setting into [0, 1] relative to maximum (0 when disabled). */
static inline float qrGetEffectsSliderFraction(float value, float maximum, int enabled)
{
    if (!enabled || !isfinite(maximum) || !(maximum > 0.0f) || !isfinite(value) || !(value > 0.0f))
    {
        return 0.0f;
    }
    const float fraction = value / maximum;
    if (!isfinite(fraction) || !(fraction > 0.0f))
    {
        return 0.0f;
    }
    return (fraction >= 1.0f) ? 1.0f : fraction;
}

/* Returns the UI slider percentage [0, 100] corresponding to value / maximum when enabled. */
static inline float qrGetEffectsSliderPercent(float value, float maximum, int enabled)
{
    return qrGetEffectsSliderFraction(value, maximum, enabled) * 100.0f;
}

/* Identifies the uncalibrated legacy auto-exposure tuple stored in older host configs. */
static inline int qrIsLegacyExposureMeteringTuple(float lowPct, float highPct, float minLum, float maxLum)
{
    return (fabsf(lowPct - 70.0f) < 1e-4f &&
            fabsf(highPct - 90.0f) < 1e-4f &&
            fabsf(minLum - 0.02f) < 1e-5f &&
            fabsf(maxLum - 1.0f) < 1e-4f)
               ? 1
               : 0;
}

/* Resolves a draw frame's tonemap mode, falling back to the SDK default when params are null. */
static inline uint32_t qrResolveTonemapMode(const QrDrawFrameTonemappingParams *pParams)
{
    if (!pParams)
    {
        return (uint32_t)QR_DEFAULT_TONEMAP_MODE;
    }
    return (pParams->tonemapType <= QR_TONEMAP_MODE_MAX)
               ? pParams->tonemapType
               : (uint32_t)QR_TONEMAP_MODE_MAX;
}

/* Ordered Effects menu entries: Q2RTX first (default), followed by remaining modes and Off. */
static inline const QrTonemapMenuEntry *qrGetTonemapMenuTable(void)
{
    static const QrTonemapMenuEntry table[QR_TONEMAP_MENU_COUNT] = {
        { (int)QR_TONEMAP_MODE_Q2RTX,    "Q2RTX (HDR)" },
        { (int)QR_TONEMAP_MODE_REINHARD, "Reinhard (HDR)" },
        { (int)QR_TONEMAP_MODE_ACES,     "ACES (HDR)" },
        { (int)QR_TONEMAP_MODE_AGX,      "AgX (HDR)" },
        { (int)QR_TONEMAP_MODE_SDR,      "SDR" },
        { (int)QR_TONEMAP_MODE_OFF,      "Off (HDR)" },
    };
    return table;
}

/* Returns the number of entries in the ordered Effects tonemap menu table. */
static inline int qrGetTonemapMenuCount(void)
{
    return QR_TONEMAP_MENU_COUNT;
}

/* Maps an engine tonemap mode value to its Effects menu index, defaulting unknown values to Q2RTX. */
static inline int qrGetTonemapMenuIndexFromValue(int tonemapValue)
{
    const QrTonemapMenuEntry *table = qrGetTonemapMenuTable();
    for (int i = 0; i < QR_TONEMAP_MENU_COUNT; i++)
    {
        if (table[i].value == tonemapValue)
        {
            return i;
        }
    }
    return 0;
}

/* Returns the engine tonemap mode value for a cyclic Effects menu index. */
static inline int qrGetTonemapMenuValueAt(int menuIndex)
{
    const QrTonemapMenuEntry *table = qrGetTonemapMenuTable();
    const int wrapped = ((menuIndex % QR_TONEMAP_MENU_COUNT) + QR_TONEMAP_MENU_COUNT) % QR_TONEMAP_MENU_COUNT;
    return table[wrapped].value;
}

/* Returns the Effects menu display label for a tonemap mode value. */
static inline const char *qrGetTonemapMenuLabel(int tonemapValue)
{
    const QrTonemapMenuEntry *table = qrGetTonemapMenuTable();
    return table[qrGetTonemapMenuIndexFromValue(tonemapValue)].label;
}

/* Steps forward or backward through the ordered Effects tonemap menu list. */
static inline int qrStepTonemapMenuValue(int currentTonemapValue, int dir)
{
    const int idx = qrGetTonemapMenuIndexFromValue(currentTonemapValue);
    const int step = (dir < 0) ? -1 : ((dir > 0) ? 1 : 0);
    return qrGetTonemapMenuValueAt(idx + step);
}

/* Returns the enum-ordered technical labels indexed directly by QrTonemapMode (0..5). */
static inline const char *const *qrGetTonemapEngineLabels(void)
{
    static const char *const labels[QR_TONEMAP_MENU_COUNT] = {
        "Linear (Off)",
        "Filmic Reinhard",
        "Reinhard RGB",
        "ACES Filmic",
        "AgX",
        "Classic SDR",
    };
    return labels;
}

/* Returns the user-facing Display HDR menu label given support and requested mode. */
static inline const char *qrGetHdrDisplayMenuLabel(int hdrSupported, int hdrMode)
{
    if (!hdrSupported)
    {
        return "Not Available";
    }
    return (hdrMode != (int)QR_HDR_DISPLAY_MODE_OFF) ? "HDR On" : "HDR Off";
}

/* Toggles Display HDR mode between Off and Auto when supported, preserving the mode otherwise. */
static inline int qrToggleHdrDisplayMenuMode(int hdrSupported, int currentHdrMode)
{
    if (!hdrSupported)
    {
        return currentHdrMode;
    }
    return (currentHdrMode != (int)QR_HDR_DISPLAY_MODE_OFF)
               ? (int)QR_HDR_DISPLAY_MODE_OFF
               : (int)QR_HDR_DISPLAY_MODE_AUTO;
}

#ifdef __cplusplus
}
#endif

#endif
