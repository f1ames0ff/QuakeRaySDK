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

#include "EditorSettings.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>

#include "EditorSession.h"
#include "Scene.h"

namespace
{

// Matches RT_SKY_RADIANCE_SCALE in Quake/glquake.h: the scale that turns the
// authored sky brightness into a radiance the renderer can use.
constexpr float kSkyRadianceScale = 0.1f;

float Clamp(float value, float low, float high)
{
    return value < low ? low : (value > high ? high : value);
}

float Luminance(const float color[3])
{
    return 0.2125f * color[0] + 0.7154f * color[1] + 0.0721f * color[2];
}

void ForwardFromPitchYaw(float pitchDeg, float yawDeg, float outDir[3])
{
    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    const float yawRad = yawDeg * kDegToRad;
    const float pitchRad = pitchDeg * kDegToRad;
    const float cp = std::cos(pitchRad);
    outDir[0] = cp * std::cos(yawRad);
    outDir[1] = cp * std::sin(yawRad);
    outDir[2] = -std::sin(pitchRad);
}

struct EditorPlanetSpec
{
    bool enabled = false;
    float pitch = 0.0f;
    float yaw = 0.0f;
    float angularRadius = 0.16f;
    float albedo[3] = { 0.88f, 0.74f, 0.56f };
    QrSkyPlanetSurfaceType surfaceType = QR_SKY_PLANET_SURFACE_GAS_GIANT;
    float atmoColor[3] = { 0.55f, 0.78f, 1.0f };
    float atmoDensity = 1.1f;
    bool rings = false;
    float ringTilt = 24.0f;
    float ringInner = 1.32f;
    float ringOuter = 2.28f;
    float ringColor[3] = { 0.86f, 0.78f, 0.66f };
    float seed = 1.0f;
};

struct EditorCosmicPreset
{
    QrCosmicSkyStyle style;
    float intensity;
    float seed;
    float scale;
    float spaceFactor;
    float primary[3];
    float secondary[3];
    EditorPlanetSpec planets[2];
};

const EditorCosmicPreset *GetCosmicPreset(int32_t presetIndex)
{
    static constexpr EditorCosmicPreset kPresets[5] = {
        { QR_COSMIC_SKY_STYLE_MILKY_WAY, 1.25f, 1.0f, 1.0f, 0.15f,
          { 0.85f, 0.74f, 0.62f }, { 0.38f, 0.52f, 0.85f }, { {}, {} } },
        { QR_COSMIC_SKY_STYLE_NEBULA_RIFT, 1.35f, 2.5f, 1.1f, 0.90f,
          { 0.18f, 0.78f, 0.95f }, { 0.92f, 0.24f, 0.58f },
          { { true, -44.0f, 114.0f, 0.17f, { 0.38f, 0.66f, 0.88f }, QR_SKY_PLANET_SURFACE_GAS_GIANT,
              { 0.35f, 0.78f, 1.0f }, 1.2f, false, 0.0f, 1.32f, 2.28f, { 0.86f, 0.78f, 0.66f }, 3.1f },
            { true, -54.0f, 142.0f, 0.065f, { 0.78f, 0.74f, 0.68f }, QR_SKY_PLANET_SURFACE_ROCKY,
              { 0.65f, 0.75f, 0.90f }, 0.25f, false, 0.0f, 1.32f, 2.28f, { 0.86f, 0.78f, 0.66f }, 7.4f } } },
        { QR_COSMIC_SKY_STYLE_NEBULA_RIFT, 1.30f, 4.2f, 1.0f, 0.95f,
          { 0.20f, 0.72f, 0.96f }, { 0.88f, 0.28f, 0.66f },
          { { true, -44.0f, 116.0f, 0.19f, { 0.92f, 0.76f, 0.54f }, QR_SKY_PLANET_SURFACE_GAS_GIANT,
              { 0.95f, 0.78f, 0.48f }, 1.15f, true, 26.0f, 1.32f, 2.28f, { 0.88f, 0.78f, 0.64f }, 5.5f },
            { true, -35.0f, 144.0f, 0.060f, { 0.52f, 0.44f, 0.40f }, QR_SKY_PLANET_SURFACE_VOLCANIC,
              { 0.95f, 0.35f, 0.10f }, 0.30f, false, 0.0f, 1.32f, 2.28f, { 0.86f, 0.78f, 0.66f }, 9.2f } } },
        { QR_COSMIC_SKY_STYLE_ALIEN_VOID, 1.40f, 6.7f, 1.15f, 1.0f,
          { 0.57f, 0.20f, 0.92f }, { 0.18f, 0.86f, 0.57f },
          { { true, -42.0f, 115.0f, 0.18f, { 0.42f, 0.30f, 0.28f }, QR_SKY_PLANET_SURFACE_VOLCANIC,
              { 1.0f, 0.32f, 0.12f }, 1.10f, false, 0.0f, 1.32f, 2.28f, { 0.86f, 0.78f, 0.66f }, 11.3f },
            { true, -53.0f, 143.0f, 0.072f, { 0.58f, 0.62f, 0.76f }, QR_SKY_PLANET_SURFACE_ROCKY,
              { 0.45f, 0.85f, 0.70f }, 0.45f, true, 32.0f, 1.38f, 2.05f, { 0.48f, 0.82f, 0.72f }, 14.0f } } },
        { QR_COSMIC_SKY_STYLE_DEEP_GALAXIES, 1.35f, 8.4f, 1.0f, 1.0f,
          { 0.95f, 0.76f, 0.52f }, { 0.42f, 0.62f, 0.98f },
          { { true, -44.0f, 120.0f, 0.16f, { 0.56f, 0.68f, 0.82f }, QR_SKY_PLANET_SURFACE_ROCKY,
              { 0.45f, 0.72f, 1.0f }, 1.25f, true, 22.0f, 1.35f, 2.15f, { 0.76f, 0.84f, 0.96f }, 2.1f },
            {} } },
    };
    return (presetIndex >= 1 && presetIndex <= 5) ? &kPresets[presetIndex - 1] : nullptr;
}

void ApplyPlanetSpec(const EditorPlanetSpec &spec, QrSkyPlanet &dst)
{
    if (!spec.enabled)
    {
        dst = {};
        return;
    }

    ForwardFromPitchYaw(spec.pitch, spec.yaw, dst.direction.data);
    const float tiltClamped = Clamp(spec.ringTilt, 0.0f, 85.0f);
    ForwardFromPitchYaw(-90.0f + tiltClamped, spec.yaw + 145.0f, dst.ringNormal.data);
    dst.enabled = 1;
    dst.angularRadius = Clamp(spec.angularRadius, 0.01f, 0.50f);
    std::memcpy(dst.albedoTint.data, spec.albedo, sizeof(dst.albedoTint.data));
    dst.surfaceType = spec.surfaceType;
    std::memcpy(dst.atmosphereColor.data, spec.atmoColor, sizeof(dst.atmosphereColor.data));
    dst.atmosphereDensity = std::max(0.0f, spec.atmoDensity);
    dst.ringsEnabled = spec.rings ? 1 : 0;
    dst.ringInnerRadius = spec.ringInner > 1.0f ? spec.ringInner : 1.32f;
    dst.ringOuterRadius = spec.ringOuter > dst.ringInnerRadius ? spec.ringOuter : 2.28f;
    std::memcpy(dst.ringColor.data, spec.ringColor, sizeof(dst.ringColor.data));
    dst.seed = spec.seed;
}

void ApplyManualPlanetSettings(const EditorRenderSettings &settings, QrSkyPlanet &dst)
{
    if (!settings.planetEnabled)
    {
        return;
    }

    const EditorPlanetSpec manualSpec = {
        true,
        settings.planetPitch,
        settings.planetYaw,
        0.16f * Clamp(settings.planetSize, 0.2f, 3.0f),
        { 0.88f, 0.74f, 0.56f },
        static_cast<QrSkyPlanetSurfaceType>(std::clamp(settings.planetType, 0, 2)),
        { 0.55f, 0.78f, 1.0f },
        1.1f,
        settings.planetRings,
        settings.planetRingTilt,
        1.32f,
        2.25f,
        { 0.86f, 0.78f, 0.66f },
        settings.cosmicSeed,
    };
    ApplyPlanetSpec(manualSpec, dst);
}

void PopulateCosmicAndCirrusParams(const EditorRenderSettings &settings, QrDrawFrameSkyParams &sky)
{
    sky.proceduralCirrusEnabled = settings.cirrusEnabled ? 1 : 0;
    sky.proceduralCirrusCoverage = Clamp(settings.cirrusCoverage, 0.0f, 0.99f);
    sky.proceduralCirrusDensity = Clamp(settings.cirrusDensity, 0.0f, 4.0f);
    sky.proceduralCirrusHeightMeters = std::max(100.0f, settings.cirrusHeight);
    sky.proceduralCirrusWindScale = Clamp(settings.cirrusSpeed, 0.0f, 8.0f);

    if (const EditorCosmicPreset *preset = GetCosmicPreset(settings.cosmicPreset))
    {
        sky.proceduralCosmicStyle = preset->style;
        sky.proceduralCosmicIntensity = preset->intensity;
        sky.proceduralCosmicSeed = preset->seed;
        sky.proceduralCosmicScale = preset->scale;
        std::memcpy(sky.proceduralCosmicPrimaryColor.data, preset->primary, sizeof(preset->primary));
        std::memcpy(sky.proceduralCosmicSecondaryColor.data, preset->secondary, sizeof(preset->secondary));
        sky.proceduralSpaceFactor = preset->spaceFactor;
        ApplyPlanetSpec(preset->planets[0], sky.proceduralPlanets[0]);
        ApplyPlanetSpec(preset->planets[1], sky.proceduralPlanets[1]);
        ApplyManualPlanetSettings(settings, sky.proceduralPlanets[0]);
        return;
    }

    sky.proceduralCosmicStyle = static_cast<QrCosmicSkyStyle>(std::clamp(settings.cosmicStyle, 0, 4));
    sky.proceduralCosmicIntensity = Clamp(settings.cosmicIntensity, 0.0f, 4.0f);
    sky.proceduralCosmicSeed = settings.cosmicSeed;
    sky.proceduralCosmicScale = Clamp(settings.cosmicScale, 0.15f, 4.0f);
    sky.proceduralCosmicPrimaryColor = { { settings.cosmicColor1[0],
                                           settings.cosmicColor1[1],
                                           settings.cosmicColor1[2] } };
    sky.proceduralCosmicSecondaryColor = { { settings.cosmicColor2[0],
                                             settings.cosmicColor2[1],
                                             settings.cosmicColor2[2] } };
    sky.proceduralSpaceFactor = Clamp(settings.spaceFactor, 0.0f, 1.0f);
    ApplyManualPlanetSettings(settings, sky.proceduralPlanets[0]);
}

void PopulateSkyLightShaftParams(const EditorRenderSettings &settings, QrDrawFrameSkyParams &sky)
{
    sky.lightShaftsEnabled = settings.lightShafts ? 1 : 0;
    sky.lightShaftsIntensity = settings.lightShaftsIntensity;
    sky.lightShaftsResolution = uint32_t(std::clamp(settings.lightShaftsResolution, 0, 2));
    sky.lightShaftsDensity = Clamp(settings.lightShaftsDensity, 0.0f, 1.0f);
    sky.lightShaftsAlbedo = Clamp(settings.lightShaftsAlbedo, 0.0f, 1.0f);
    sky.lightShaftsLocalFogScale = Clamp(settings.lightShaftsLocalFogScale, 0.0f, 16.0f);
    sky.lightShaftsEmissive = { { Clamp(settings.lightShaftsEmissive[0], 0.0f, 16.0f),
                                  Clamp(settings.lightShaftsEmissive[1], 0.0f, 16.0f),
                                  Clamp(settings.lightShaftsEmissive[2], 0.0f, 16.0f) } };
    sky.lightShaftsTemporal = settings.lightShaftsTemporal ? 1 : 0;
    sky.lightShaftsSun = settings.lightShaftsSun ? 1 : 0;
    sky.lightShaftsDebug = uint32_t(std::clamp(settings.lightShaftsDebug, 0, 5));
    sky.lightShaftsRayBudget = uint32_t(std::clamp(settings.lightShaftsRayBudget, 0, 1048576));
}

void PopulateVolumetricParams(const EditorRenderSettings &settings, const float sunDirection[3],
                              float sunIntensity, const float *skyFlatColor,
                              QrDrawFrameVolumetricParams &volume)
{
    volume = {};
    volume.enable = (settings.volumeType != 0 || settings.lightShafts) ? 1 : 0;
    volume.useSimpleDepthBased = (settings.volumeType == 1 && !settings.lightShafts) ? 1 : 0;
    volume.volumetricFar = settings.volumeFar;
    volume.scaterring = settings.volumeScatter;
    // The block takes the direction the light travels, which is how gl_vidsdl.c passes
    // RT_AnglesToDir's forward: the game reads -forward as the direction towards the sun, so the
    // shafts of a level look the same here as in the game for the same rt_sky_sun_pitch/yaw.
    volume.sourceDirection = { { -sunDirection[0], -sunDirection[1], -sunDirection[2] } };
    volume.sourceAssymetry = settings.volumeAsymmetry;

    // The scattering source is the sun the directional light draws, so a scene
    // without a sun scatters nothing rather than glowing from nowhere.
    const float lightScale =
        sunIntensity > 0.0f ? settings.volumeLightIntensity * settings.brightness : 0.0f;
    volume.sourceColor = { { settings.sunColor[0] * lightScale, settings.sunColor[1] * lightScale,
                             settings.sunColor[2] * lightScale } };

    // gl_vidsdl.c: VectorScale (skyflatcolor, rt_volume_ambient * rt_brightness,
    // volume_ambient_color). The flat colour is the sky texture's average, not rt_sky_color,
    // because the fog is lit by the picture rather than by the tint the sky is painted with.
    const float *ambientBase = skyFlatColor != nullptr ? skyFlatColor : settings.skyColor;
    const float ambientScale = settings.volumeAmbient * settings.brightness;
    volume.ambientColor = { { ambientBase[0] * ambientScale, ambientBase[1] * ambientScale,
                              ambientBase[2] * ambientScale } };
}

void PopulateSkyParams(const EditorRenderSettings &settings, const float sunDirection[3],
                       const float moonDirection[3], float celestialRotationRad,
                       float sunIntensity, const float viewerPosition[3],
                       QrDrawFrameSkyParams &sky)
{
    const float skyBrightness = kSkyRadianceScale * settings.skyBrightness * settings.brightness;

    sky = {};
    sky.skyType = (settings.skyType == QR_SKY_TYPE_CUBEMAP)
                      ? QR_SKY_TYPE_RASTERIZED_GEOMETRY
                      : static_cast<QrSkyType>(settings.skyType);
    sky.skyColorDefault = { { settings.skyColor[0], settings.skyColor[1], settings.skyColor[2] } };
    sky.sunDiscColor = { { settings.sunColor[0] * settings.sunDiscScale,
                           settings.sunColor[1] * settings.sunDiscScale,
                           settings.sunColor[2] * settings.sunDiscScale } };
    sky.sunDiscSize = settings.sunDiscSize;
    sky.skyAmbientLod = float(settings.skyAmbientLod);
    sky.skyLightMultiplier = settings.skyLightMultiplier;
    sky.skyNee = settings.skyNee ? 1 : 0;
    sky.skyViewerPosition = { { viewerPosition[0], viewerPosition[1], viewerPosition[2] } };
    // gl_vidsdl.c passes rt_sky_godrays straight through, whatever the sky type
    // is; the renderer is what decides a sky has no sun to scatter.
    sky.godRaysEnabled = settings.godRays ? 1 : 0;
    sky.godRaysIntensity = settings.godRaysIntensity;
    sky.godRaysQuality = uint32_t(settings.godRaysQuality);
    sky.godRaysFromSkyTexture = 0;
    sky.skyCloudsQuality = uint32_t(settings.cloudsQuality);
    PopulateSkyLightShaftParams(settings, sky);

    if (settings.skyType == QR_SKY_TYPE_PROCEDURAL)
    {
        // The procedural sky paints its own colour, so the multiplier reaches it
        // once; a classic sky would need the 1/luminance term on top of it.
        sky.skyColorMultiplier = skyBrightness;

        // The cloud block rides in the otherwise unused rotation matrix, in the
        // order QrDrawFrameSkyParams documents.
        float *clouds = &sky.skyCubemapRotationTransform.matrix[0][0];
        clouds[0] = settings.cloudsColor[0];
        clouds[1] = settings.cloudsColor[1];
        clouds[2] = settings.cloudsColor[2];
        clouds[3] = settings.cloudsCoverage;
        clouds[4] = settings.cloudsDensity;
        clouds[5] = settings.cloudsSpeed;
        clouds[6] = settings.clouds ? 1.0f : 0.0f;
        clouds[7] = settings.cloudsHeight;
        clouds[8] = settings.cloudsThickness;

        sky.proceduralCloudsShapeConfigured = 1;
        sky.proceduralCloudsScale = settings.cloudsScale;
        sky.proceduralCloudsDetail = settings.cloudsDetail;
        sky.proceduralCloudsType = settings.cloudsType;
        sky.proceduralCloudsSilverLining = settings.cloudsSilverLining;
        sky.proceduralCloudsSoftness = settings.cloudsSoftness;

        sky.proceduralAtmosphereConfigured = 1;
        sky.proceduralSunEnabled =
            (sunIntensity > 0.0f || settings.timeOfDayEnable || settings.sunDiscScale > 0.0f) ? 1 : 0;
        sky.proceduralSunDirection = { { sunDirection[0], sunDirection[1], sunDirection[2] } };
        sky.proceduralSunTint = { { settings.sunColor[0], settings.sunColor[1], settings.sunColor[2] } };
        sky.proceduralSunStrength = (sunIntensity > 0.0f)
            ? std::max(sunIntensity / kEditorSkySunRadiance, 0.25f)
            : 1.0f;
        sky.proceduralMoonDirection = { { moonDirection[0], moonDirection[1], moonDirection[2] } };
        const float moonGain = std::max(0.0f, settings.moonIntensity);
        sky.proceduralMoonColor = { { settings.moonColor[0] * moonGain,
                                      settings.moonColor[1] * moonGain,
                                      settings.moonColor[2] * moonGain } };
        sky.proceduralMoonSize = Clamp(settings.moonSize, 0.0f, 10.0f);
        sky.proceduralMoonPhase = settings.moonPhase;
        sky.proceduralStarsEnabled = settings.starsEnabled ? 1 : 0;
        sky.proceduralStarDensity = Clamp(settings.starDensity, 0.0f, 4.0f);
        sky.proceduralStarIntensity = Clamp(settings.starIntensity, 0.0f, 5.0f);
        sky.celestialRotationRadians = celestialRotationRad;
        sky.atmosphereDensity = Clamp(settings.atmosphereDensity, 0.0f, 4.0f);
        sky.atmosphereMie = Clamp(settings.atmosphereMie, 0.0f, 4.0f);
        sky.atmosphereOzone = Clamp(settings.atmosphereOzone, 0.0f, 4.0f);
        PopulateCosmicAndCirrusParams(settings, sky);
    }
    else
    {
        // Visible raster sky already carries rt_sky * rt_sky_brightness * rt_brightness; cancel
        // rt_sky_brightness here so rt_sky + rt_sky_light_mult drive emitted light independently.
        const float lumNorm = 1.0f / Clamp(Luminance(settings.skyColor), 0.02f, 1.0f);
        sky.skyColorMultiplier =
            (settings.skyBrightness > 1e-4f) ? ((lumNorm * kSkyRadianceScale) / settings.skyBrightness)
                                             : 0.0f;
    }

    // The procedural sky is the only one whose clouds are composited with an
    // opacity; see QrDrawFrameSkyParams::skyColorSaturation.
    sky.skyColorSaturation = settings.cloudsAlpha;
}

void PopulateColorGradingParams(const EditorRenderSettings &settings,
                                QrPostEffectsColorGradingParams &out)
{
    out = {};
    out.isActive = settings.colorGradingEnabled ? 1 : 0;
    out.temperature = Clamp(settings.gradeTemperature, -1.0f, 1.0f);
    out.tint = Clamp(settings.gradeTint, -1.0f, 1.0f);
    out.contrast = Clamp(settings.gradeContrast, 0.0f, 3.0f);
    out.contrastPivot = Clamp(settings.gradeContrastPivot, 0.01f, 1.0f);
    out.saturation = Clamp(settings.gradeSaturation, 0.0f, 3.0f);
    out.vibrance = Clamp(settings.gradeVibrance, -1.0f, 2.0f);
    out.lift = { { Clamp(settings.gradeLift[0], -1.0f, 1.0f),
                   Clamp(settings.gradeLift[1], -1.0f, 1.0f),
                   Clamp(settings.gradeLift[2], -1.0f, 1.0f) } };
    out.gamma = { { Clamp(settings.gradeGamma[0], 0.1f, 4.0f),
                    Clamp(settings.gradeGamma[1], 0.1f, 4.0f),
                    Clamp(settings.gradeGamma[2], 0.1f, 4.0f) } };
    out.gain = { { Clamp(settings.gradeGain[0], 0.0f, 4.0f),
                   Clamp(settings.gradeGain[1], 0.0f, 4.0f),
                   Clamp(settings.gradeGain[2], 0.0f, 4.0f) } };
}

void PopulateDistortionAndMotionBlurParams(const EditorRenderSettings &settings,
                                           EditorFrameParams &out)
{
    out.distortion = {};
    out.distortion.isActive = settings.distortionEnabled ? 1 : 0;
    out.distortion.heatHazeScale = Clamp(settings.heatHazeScale, 0.0f, 4.0f);
    out.distortion.shockwaveScale = Clamp(settings.shockwaveScale, 0.0f, 4.0f);
    out.distortion.vortexScale = Clamp(settings.vortexScale, 0.0f, 4.0f);
    out.distortion.chromaticScale = Clamp(settings.distortionChromatic, 0.0f, 4.0f);
    out.distortion.maxPixelOffset = Clamp(settings.distortionMaxOffset, 0.0f, 64.0f);
    out.distortion.quality = uint32_t(std::clamp(settings.distortionQuality, 0, 2));

    out.motionBlur = {};
    out.motionBlur.isActive =
        (settings.motionBlurEnabled && settings.motionBlurIntensity > 0.0f) ? 1 : 0;
    out.motionBlur.intensity = Clamp(settings.motionBlurIntensity, 0.0f, 2.0f);
    out.motionBlur.cameraMotionScale = Clamp(settings.motionBlurCameraScale, 0.0f, 1.0f);
    out.motionBlur.maxBlurRadiusPx = Clamp(settings.motionBlurMaxRadius, 1.0f, 64.0f);
    out.motionBlur.sampleCount = uint32_t(std::clamp(settings.motionBlurSamples, 4, 16));
    out.motionBlur.blurFirstPersonWeapon = settings.motionBlurWeapon ? 1 : 0;

    out.waterDrops = {};
    out.waterDrops.isActive = 0;
    out.waterDrops.wetness = 0.0f;
    out.waterDrops.elapsed = 0.0f;
    out.waterDrops.intensity = Clamp(settings.waterDropsIntensity, 0.0f, 2.0f);
    out.waterDrops.density = Clamp(settings.waterDropsDensity, 0.25f, 2.0f);
    out.waterDrops.flowSpeed =
        Clamp(4.5f / std::max(Clamp(settings.waterDropsDuration, 1.0f, 12.0f), 1.0f), 0.35f, 2.5f);
    out.waterDrops.tint = { 1.0f, 1.0f, 1.0f };

    out.underwater = {};
    out.underwater.isActive = settings.underwaterEnabled ? 1 : 0;
    out.underwater.murkIntensity = Clamp(settings.underwaterMurkIntensity, 0.0f, 2.0f);
    out.underwater.murkDensity = Clamp(settings.underwaterMurkDensity, 0.0f, 3.0f);
    out.underwater.blurStrength = Clamp(settings.underwaterBlurStrength, 0.0f, 2.0f);
    out.underwater.particleIntensity = Clamp(settings.underwaterParticleIntensity, 0.0f, 2.0f);
    out.underwater.particleDensity = Clamp(settings.underwaterParticleDensity, 0.0f, 2.0f);
    out.underwater.murkSoftnessConfigured = QR_TRUE;
    out.underwater.murkSoftness = Clamp(settings.underwaterMurkSoftness, 0.0f, 2.0f);
}

void PopulatePostEffectParams(const EditorRenderSettings &settings, EditorFrameParams &out)
{
    // The game hands the SDK bloom pass a strength of zero and lets the post-effect bloom paint
    // the halos, so the pass keeps only its emission multiplier here. Leaving pBloomParams off
    // the frame instead selects the renderer's fallback of intensity 1 with an emission
    // multiplier of 64, which blooms every emissive surface by another order of magnitude.
    out.bloom = {};
    out.bloom.bloomIntensity = 0.0f;
    out.bloom.inputThreshold = 0.0f;
    out.bloom.bloomEmissionMultiplier = settings.bloomEmissionMultiplier;

    out.bloomEffect = {};
    out.bloomEffect.isActive = (settings.bloomEnabled && settings.bloomIntensity > 0.0f) ? 1 : 0;
    out.bloomEffect.intensity = Clamp(settings.bloomIntensity, 0.0f, 1.5f);
    out.bloomEffect.threshold = Clamp(settings.bloomThreshold, 0.0f, 20.0f);
    out.bloomEffect.knee = Clamp(settings.bloomKnee, 0.0f, 1.0f);
    out.bloomEffect.scatter = Clamp(settings.bloomScatter, 0.0f, 1.0f);
    out.bloomEffect.radius = Clamp(settings.bloomRadius, 0.005f, 0.15f);
    out.bloomEffect.quality = uint32_t(std::clamp(settings.bloomQuality, 0, 2));

    out.vignette = {};
    out.vignette.intensity = Clamp(settings.vignetteIntensity, 0.0f, 1.0f);
    out.vignette.start = Clamp(settings.vignetteStart, 0.0f, 0.99f);
    out.vignette.end = Clamp(settings.vignetteEnd, 0.01f, 2.0f);
    out.vignette.roundness = Clamp(settings.vignetteRoundness, 0.0f, 1.0f);

    out.filmGrain = {};
    out.filmGrain.intensity = Clamp(settings.filmGrainIntensity, 0.0f, 1.0f);
    out.filmGrain.size = Clamp(settings.filmGrainSize, 0.25f, 8.0f);

    out.sharpen = {};
    out.sharpen.strength = Clamp(settings.sharpenStrength, 0.0f, 1.0f);
    out.sharpen.isActive = out.sharpen.strength > 0.0f ? 1 : 0;

    out.chromaticAberration = {};
    out.chromaticAberration.intensity = Clamp(settings.chromaticAberration, 0.0f, 4.0f);
    out.chromaticAberration.isActive = out.chromaticAberration.intensity > 0.0f ? 1 : 0;

    PopulateColorGradingParams(settings, out.colorGrading);
    PopulateDistortionAndMotionBlurParams(settings, out);

    out.postEffects = {};
    out.postEffects.pBloom = &out.bloomEffect;
    out.postEffects.pChromaticAberration = &out.chromaticAberration;
    out.postEffects.pVignette = &out.vignette;
    out.postEffects.pFilmGrain = &out.filmGrain;
    out.postEffects.pSharpen = &out.sharpen;
    out.postEffects.pColorGrading = &out.colorGrading;
    out.postEffects.pDistortion = &out.distortion;
    out.postEffects.pMotionBlur = &out.motionBlur;
    out.postEffects.pWaterDrops = &out.waterDrops;
    out.postEffects.pUnderwater = &out.underwater;
    out.postEffects.localExposure = Clamp(settings.localExposure, 0.0f, 1.0f);
}

void PopulateIdTech8GiParams(const EditorRenderSettings &settings, QrDrawFrameIlluminationParams &illum)
{
    const float giLevel = Clamp(settings.giLevel, 0.0f, 2.0f);
    const bool giEnabled = giLevel >= 0.25f;
    const bool giCacheTier = giLevel >= 0.75f;
    const bool giFullTier = giLevel >= 1.5f;

    illum.restirGiEnabled = (giEnabled && settings.restirGi) ? 1u : 0u;
    illum.lightVolumeEnabled = (giEnabled && settings.lightVolume) ? 1u : 0u;
    illum.lightVolumeWeight = Clamp(settings.lightVolumeWeight, 0.0f, 1.0f);
    const int32_t targetLvRays = giFullTier ? std::max(settings.lightVolumeRays, 32) : settings.lightVolumeRays;
    illum.lightVolumeRays = uint32_t(std::clamp(targetLvRays, 16, 64));
    illum.radianceCacheEnabled = (giEnabled && giCacheTier && settings.radianceCache) ? 1u : 0u;
    illum.radianceCacheSplitEnabled = settings.radianceCacheSplit ? 1u : 0u;
    illum.radianceCacheCellSize = std::max(settings.radianceCacheCellSize, 0.01f);
    illum.radianceCacheLodDistance = std::max(settings.radianceCacheLodDistance, 1.0f);
    illum.radianceCacheAge = std::max(settings.radianceCacheAge, 0.0f);
    illum.finalGatherEnabled = (giEnabled && settings.finalGather) ? 1u : 0u;
    illum.finalGatherQuality =
        giFullTier ? uint32_t(std::clamp(settings.finalGatherQuality, 0, 1)) : 1u;
}

void PopulateIdTech8IlluminationParams(const EditorRenderSettings &settings, QrDrawFrameIlluminationParams &illum)
{
    illum.idTech8Configured = QR_TRUE;
    illum.lightGridEnabled = settings.lightGrid ? 1u : 0u;
    PopulateIdTech8GiParams(settings, illum);
    illum.transparencyFroxelEnabled = settings.transparencyFroxel ? 1u : 0u;
    illum.transparencyFroxelQuality = uint32_t(std::clamp(settings.transparencyFroxelQuality, 0, 2));
    illum.transparencyFroxelBlend = Clamp(settings.transparencyFroxelBlend, 0.0f, 1.0f);
    illum.ssdoEnabled = settings.ssdo ? 1u : 0u;
    illum.ssdoStrength = Clamp(settings.ssdoStrength, 0.0f, 2.0f);
    illum.ssdoRadius = Clamp(settings.ssdoRadius, 2.0f, 160.0f);
    illum.asyncComputeEnabled = settings.asyncCompute ? 1u : 0u;
}

void PopulateIlluminationParams(const EditorRenderSettings &settings, EditorFrameParams &out)
{
    // The estimator the game runs. Every derivation here is VulkanDevice.cpp:575's, applied
    // to the authored value instead, so the block is already inside the range that code
    // would clamp it into and the preview matches the game's own numbers.
    out.illumination = {};
    out.illumination.maxBounceShadows = settings.shadowRays;
    out.illumination.enableSecondBounceForIndirect = settings.giLevel >= 1.5f;
    out.illumination.cellWorldSize = std::max(settings.gradientCellMeters, 0.0f) * kEditorUnitsPerMeter;
    out.illumination.directDiffuseSensitivityToChange = Clamp(settings.sensitivityDirect, 0.0f, 1.0f);
    out.illumination.indirectDiffuseSensitivityToChange = Clamp(settings.sensitivityIndirect, 0.0f, 1.0f);
    out.illumination.specularSensitivityToChange = Clamp(settings.sensitivitySpecular, 0.0f, 1.0f);
    out.illumination.polygonalLightSpotlightFactor = 2.0f;
    out.illumination.q2DepthGradMode = settings.q2DepthGrad != 0 ? 1u : 0u;
    out.illumination.reflRefrEarlyOut = settings.reflRefrEarlyOut ? 1u : 0u;
    out.illumination.neeLightSamples = settings.neeSamples >= 1.5f ? 2u : 1u;
    out.illumination.restirEnabled = settings.restir > 0.0f ? 1u : 0u;
    out.illumination.restirAdaptive = settings.restirAdaptive ? 1u : 0u;
    out.illumination.restirCandidates = uint32_t(Clamp(settings.restirCandidates, 1.0f, 64.0f));
    out.illumination.giBounceRays = Clamp(settings.giLevel, 0.0f, 2.0f);
    out.illumination.denoiserEnabled = settings.denoiser > 0.0f;
    out.illumination.fixedAlbedo = settings.noTextures > 0.0f ? 2.0f : 0.0f;
    out.illumination.sunBounceRange = std::max(settings.sunBounceRange, 0.0f);
    out.illumination.sunBounceScale = std::max(settings.sunBounceScale, 0.0f);
    out.illumination.lightUniqueIdIgnoreFirstPersonViewerShadows = nullptr;
    PopulateIdTech8IlluminationParams(settings, out.illumination);

    out.antifirefly = settings.antifirefly > 0.0f ? 1 : 0;
    out.disableEyeAdaptation = settings.autoExposure ? 0 : 1;
}

} // namespace

void BuildEditorFrameParams(const EditorRenderSettings &settings, const float sunDirection[3],
                            const float moonDirection[3], float celestialRotationRad,
                            float sunIntensity, const float viewerPosition[3],
                            const float *skyFlatColor, EditorFrameParams &out)
{
    PopulateSkyParams(settings, sunDirection, moonDirection, celestialRotationRad, sunIntensity,
                      viewerPosition, out.sky);

    out.tonemap = {};
    out.tonemap.minLogLuminance = settings.tonemapMinLog;
    out.tonemap.maxLogLuminance = settings.tonemapMaxLog;
    out.tonemap.luminanceWhitePoint = settings.tonemapWhite;
    out.tonemap.exposureBias = Clamp(settings.exposureBias, -8.0f, 8.0f);
    out.tonemap.tonemapPower = QR_DEFAULT_TONEMAP_POWER;
    out.tonemap.highlightDesaturation = settings.tonemapDesat;
    out.tonemap.chromaPreservation = settings.tonemapChroma;
    out.tonemap.exposureSpeedUp = 1.0f;
    out.tonemap.exposureSpeedDown = 0.5f;
    if (settings.autoExposure)
    {
        out.tonemap.exposureLowPercentile = 25.0f;
        out.tonemap.exposureHighPercentile = 70.0f;
        out.tonemap.minAdaptedLuminance = 0.08f;
        out.tonemap.maxAdaptedLuminance = 0.85f;
    }
    else
    {
        out.tonemap.exposureLowPercentile = QR_DEFAULT_EXPOSURE_LOW_PERCENTILE;
        out.tonemap.exposureHighPercentile = QR_DEFAULT_EXPOSURE_HIGH_PERCENTILE;
        out.tonemap.minAdaptedLuminance = 0.25f;
        out.tonemap.maxAdaptedLuminance = 0.25f;
    }
    out.tonemap.tonemapType = uint32_t(settings.tonemapType);

    PopulateVolumetricParams(settings, sunDirection, sunIntensity, skyFlatColor, out.volume);

    const bool fogActive = settings.fogEnabled && settings.fogDensity > 0.0f;
    out.fog.color = { { settings.fogColor[0], settings.fogColor[1], settings.fogColor[2] } };
    // The game divides the worldspawn density by the 64 the classic renderer
    // scaled it with, so a mid-range 0.05 fades the distance instead of everything.
    out.fog.density = fogActive ? settings.fogDensity / 64.0f : 0.0f;
    out.fog.skyBlend = fogActive ? settings.fogSkyBlend : 0.0f;

    out.reflectRefract = {};
    // The panel authors the water look; the rest of the block is the game's own cvar
    // defaults, so a frame here refracts and traces glass the way a game frame does.
    out.reflectRefract.maxReflectRefractDepth = 2;
    out.reflectRefract.typeOfMediaAroundCamera = QR_MEDIA_TYPE_VACUUM;
    out.reflectRefract.indexOfRefractionGlass = 1.52f;
    out.reflectRefract.indexOfRefractionWater = 1.33f;
    out.reflectRefract.waterWaveNormalStrength = settings.waterNormalStrength;
    out.reflectRefract.waterWaveTextureDerivativesMultiplier = settings.waterNormalSharpness;
    // gl_vidsdl.c divides the metres through QUAKEUNIT_IN_METERS, which is the same
    // factor a scene unit is worth here.
    out.reflectRefract.waterWaveSpeed = settings.waterSpeed * kEditorUnitsPerMeter;
    out.reflectRefract.waterTextureAreaScale = settings.waterScale * kEditorUnitsPerMeter;
    // The colours reach the shader as a per-unit transmittance rather than as a plain
    // colour, so the game raises them to the 1/40 a scene unit is worth before it
    // hands them over; the same exponent keeps a water surface the same shade in both.
    const float colorExponent = 1.0f / kEditorUnitsPerMeter;
    out.reflectRefract.waterColor = { { std::pow(settings.waterColor[0], colorExponent),
                                        std::pow(settings.waterColor[1], colorExponent),
                                        std::pow(settings.waterColor[2], colorExponent) } };
    out.reflectRefract.acidColor = { { std::pow(settings.acidColor[0], colorExponent),
                                       std::pow(settings.acidColor[1], colorExponent),
                                       std::pow(settings.acidColor[2], colorExponent) } };
    // Two values the game states as zero rather than authoring them: nothing sets an
    // acid density, and the turbulent warp is off while its editor runs -- which a
    // standalone editor always is. Traced glass and the portal twirl are on, denoising
    // is not; the panel has no cvar for any of them either.
    out.reflectRefract.acidDensity = 0.0f;
    out.reflectRefract.turbWarpStrength = 0.0f;
    out.reflectRefract.glassShadows = 1;
    out.reflectRefract.glassParticles = 1;
    out.reflectRefract.portalNormalTwirl = 1;
    out.reflectRefract.causticsConfigured = QR_TRUE;
    out.reflectRefract.causticsEnabled = settings.causticsEnabled ? QR_TRUE : QR_FALSE;
    out.reflectRefract.causticsIntensity = settings.causticsIntensity;
    out.reflectRefract.causticsReflectedIntensity = settings.causticsReflectedIntensity;
    out.reflectRefract.causticsScale = settings.causticsScale;
    out.reflectRefract.causticsDispersion = settings.causticsDispersion;
    out.reflectRefract.causticsMaxDistance = settings.causticsMaxDistance * kEditorUnitsPerMeter;

    // The texture block is handed over so a material can author its own emission blend,
    // and it repeats what the renderer falls back to when the block is absent, except for
    // the blend mode: the fallback is 0, the game's rt_emis_blend default is 1, and a
    // material that leaves luma_blend alone has to land on the same composite it does.
    out.textures = {};
    out.textures.dynamicSamplerFilter = QR_SAMPLER_FILTER_LINEAR;
    out.textures.normalMapStrength = settings.normalMapStrength;
    // gl_vidsdl.c multiplies the cvar by rt_emis_light_intensity before handing the boost over.
    out.textures.emissionMapBoost = settings.emissionMapBoost * settings.emissionLightIntensity;
    out.textures.emissionMaxScreenColor = settings.emissionMaxScreenColor;
    out.textures.emissionSharpMask = settings.emissionSharpMask;
    out.textures.talSelfLitOffset = settings.talSelfLitOffset;
    out.textures.squareInputRoughness = 1;
    out.textures.minRoughness = settings.minRoughness;
    out.textures.emissionBlendMode = 1;
    out.textures.emissionBlendStrength = 1.0f;

    for (uint32_t i = 0; i < QR_LIGHT_STYLE_COUNT; i++)
    {
        out.textures.lightStyleScales[i] = 1.0f;
    }

    PopulatePostEffectParams(settings, out);
    PopulateIlluminationParams(settings, out);
}

float EditorFovYRadians(const EditorRenderSettings &settings, float width, float height)
{
    constexpr float kPi = 3.14159265358979323846f;
    constexpr float kDegToRad = kPi / 180.0f;
    constexpr float kRadToDeg = 180.0f / kPi;

    float fovX = settings.fovDegrees;

    if (!(fovX >= 1.0f && fovX <= 179.0f))
    {
        fovX = 90.0f;
    }

    if (!(width > 0.0f) || !(height > 0.0f))
    {
        width = 4.0f;
        height = 3.0f;
    }

    // AdaptFovx: the authored fov is horizontal on a 4:3 screen, so a wider window widens the
    // horizontal field until the vertical one stays put.
    if (settings.fovAdapt)
    {
        const float ratio = height / width;

        if (ratio != 0.75f)
        {
            fovX = 2.0f * (std::atan(0.75f / ratio * std::tan(fovX * 0.5f * kDegToRad)) * kRadToDeg);
        }
    }

    // CalcFovy.
    const float x = width / std::tan(fovX * 0.5f * kDegToRad);
    return 2.0f * std::atan(height / x);
}

void ApplySunDirectionFromRay(const float direction[3], EditorSunState &sun)
{
    constexpr float kRadToDeg = 57.2957795f;
    sun.pitch = std::asin(std::clamp(direction[2], -1.0f, 1.0f)) * kRadToDeg;
    float yaw = std::atan2(direction[1], direction[0]) * kRadToDeg + 180.0f;
    if (yaw < 0.0f)
    {
        yaw += 360.0f;
    }
    if (yaw >= 360.0f)
    {
        yaw -= 360.0f;
    }
    sun.yaw = yaw;
    sun.enabled = true;
}

void ComputeEditorCelestialFrame(const EditorRenderSettings &settings, const EditorSunState &sun,
                                 double elapsedSeconds, float outSunDir[3], float outMoonDir[3],
                                 float &outCelestialRotationRad)
{
    constexpr float kPi = 3.14159265358979323846f;
    constexpr float kDegToRad = kPi / 180.0f;

    if (!settings.timeOfDayEnable)
    {
        const float pitch = sun.pitch * kDegToRad;
        const float yaw = sun.yaw * kDegToRad;
        const float cosPitch = std::cos(pitch);
        outSunDir[0] = -cosPitch * std::cos(yaw);
        outSunDir[1] = -cosPitch * std::sin(yaw);
        outSunDir[2] = std::sin(pitch);

        float mx = -outSunDir[0] + 0.15f;
        float my = -outSunDir[1] - 0.10f;
        float mz = -outSunDir[2];
        const float mLen = std::sqrt(mx * mx + my * my + mz * mz);
        const float invMLen = mLen > 1e-6f ? 1.0f / mLen : 1.0f;
        outMoonDir[0] = mx * invMLen;
        outMoonDir[1] = my * invMLen;
        outMoonDir[2] = mz * invMLen;
        outCelestialRotationRad = 0.0f;
        return;
    }

    double hours = double(settings.timeOfDay) +
                   elapsedSeconds * (double(std::max(0.0f, settings.timeOfDaySpeed)) / 60.0);
    hours = std::fmod(hours, 24.0);
    if (hours < 0.0)
    {
        hours += 24.0;
    }

    const float hourAngle = float((hours - 12.0) * (kPi / 12.0));
    const float lat = Clamp(settings.skyLatitude, -80.0f, 80.0f) * kDegToRad;
    const float az = settings.skyAzimuth * kDegToRad;
    const float cosAz = std::cos(az);
    const float sinAz = std::sin(az);

    const auto arcDir = [&](float hAngle, float latRad, float outVec[3]) {
        const float localEast = -std::sin(hAngle);
        const float localNorth = -std::cos(hAngle) * std::sin(latRad);
        const float localUp = std::cos(hAngle) * std::cos(latRad);
        outVec[0] = localEast * cosAz - localNorth * sinAz;
        outVec[1] = localEast * sinAz + localNorth * cosAz;
        outVec[2] = localUp;
    };

    arcDir(hourAngle, lat, outSunDir);
    const float moonLatDeg = Clamp(settings.skyLatitude + (settings.skyLatitude >= 0.0f ? 15.0f : -15.0f),
                                   -70.0f, 70.0f);
    arcDir(hourAngle + kPi + 0.30f, moonLatDeg * kDegToRad, outMoonDir);
    outCelestialRotationRad = hourAngle;
}

void EvalEditorSunGroundTransmittance(const EditorRenderSettings &settings,
                                      const float sunDirection[3], float outTrans[3])
{
    const float z = sunDirection[2];
    const float horizon = Clamp((z + 0.024f) / 0.039f, 0.0f, 1.0f);
    const float smoothHorizon = horizon * horizon * (3.0f - 2.0f * horizon);
    if (smoothHorizon <= 0.0f)
    {
        outTrans[0] = outTrans[1] = outTrans[2] = 0.0f;
        return;
    }

    const float density = Clamp(settings.atmosphereDensity, 0.0f, 4.0f);
    if (density <= 1e-5f)
    {
        outTrans[0] = outTrans[1] = outTrans[2] = smoothHorizon;
        return;
    }

    const float mie = Clamp(settings.atmosphereMie, 0.0f, 4.0f);
    const float ozone = Clamp(settings.atmosphereOzone, 0.0f, 4.0f);
    const float skyPeak = std::max({ settings.skyColor[0], settings.skyColor[1], settings.skyColor[2], 0.0f });
    const float invPeak = skyPeak > 1e-5f ? 1.0f / skyPeak : 0.0f;
    const float skyNorm[3] = {
        skyPeak > 1e-5f ? settings.skyColor[0] * invPeak : 0.0f,
        skyPeak > 1e-5f ? settings.skyColor[1] * invPeak : 0.663f,
        skyPeak > 1e-5f ? settings.skyColor[2] * invPeak : 1.0f,
    };

    const float earthExt[3] = { 5.8e-6f, 12.2e-6f, 30.0e-6f };
    const float ozoneExt[3] = { 0.65e-6f * ozone * density, 1.88e-6f * ozone * density, 0.085e-6f * ozone * density };
    const float mieExt = 4.7e-6f * mie * density;
    float rayExt[3];
    for (int c = 0; c < 3; c++)
    {
        const float custom = std::max(skyNorm[c], 0.08f) * 26.0e-6f;
        rayExt[c] = (earthExt[c] + (custom - earthExt[c]) * 0.22f) * density;
    }

    constexpr float kPlanetR = 6360000.0f;
    constexpr float kTopR = 6440000.0f;
    const float roZ = kPlanetR + 10.0f;
    const float rdZ = std::max(z, 0.022f);
    const float rdH = std::sqrt(std::max(0.0f, 1.0f - rdZ * rdZ));
    const float b = roZ * rdZ;
    const float cTerm = roZ * roZ - kTopR * kTopR;
    const float rayLen = std::max(0.0f, -b + std::sqrt(std::max(0.0f, b * b - cTerm)));

    float odR = 0.0f, odM = 0.0f, odO = 0.0f;
    const float stepLen = rayLen * 0.25f;
    for (int i = 0; i < 4; i++)
    {
        const float dist = (float(i) + 0.5f) * stepLen;
        const float px = rdH * dist;
        const float pz = roZ + rdZ * dist;
        const float h = std::max(std::sqrt(px * px + pz * pz) - kPlanetR, 0.0f);
        odR += std::exp(-h / 8000.0f) * stepLen;
        odM += std::exp(-h / 1200.0f) * stepLen;
        odO += std::max(0.0f, 1.0f - std::abs(h - 25000.0f) / 15000.0f) * stepLen;
    }

    float directT[3];
    for (int ch = 0; ch < 3; ch++)
    {
        const float tau = rayExt[ch] * odR + mieExt * odM + ozoneExt[ch] * odO;
        directT[ch] = std::exp(-tau);
    }
    const float peakT = std::max({ directT[0], directT[1], directT[2] });
    const float grazingT = std::clamp(std::max(z, 0.0f) / 0.18f, 0.0f, 1.0f);
    const float grazing = 1.0f - grazingT * grazingT * (3.0f - 2.0f * grazingT);
    const float floorVal = peakT * 0.36f;
    for (int ch = 0; ch < 3; ch++)
    {
        const float ms = std::max(directT[ch], floorVal);
        outTrans[ch] = smoothHorizon * (directT[ch] + (ms - directT[ch]) * (grazing * 0.42f));
    }
}

namespace
{

template <typename Value, typename FieldPtr>
bool ApplyNamedValue(const std::string &name, Value value, const std::pair<const char *, FieldPtr> *table,
                     size_t count, EditorRenderSettings &settings)
{
    for (size_t i = 0; i < count; i++)
    {
        if (name == table[i].first)
        {
            settings.*(table[i].second) = value;
            return true;
        }
    }
    return false;
}

template <typename FieldPtr>
bool ApplyNamedFloat(const std::string &name, float value, const std::pair<const char *, FieldPtr> *table,
                     size_t count, EditorRenderSettings &settings)
{
    return ApplyNamedValue(name, value, table, count, settings);
}

bool ApplySkyColorText(const std::string &name, const std::string &text,
                       EditorRenderSettings &settings)
{
    static constexpr std::pair<const char *, float (EditorRenderSettings::*)[3]> kSkyColors[] = {
        { "rt_sky_color", &EditorRenderSettings::skyColor },
        { "rt_sky_clouds_color", &EditorRenderSettings::cloudsColor },
        { "rt_sky_sun_color", &EditorRenderSettings::sunColor },
        { "rt_sky_moon_color", &EditorRenderSettings::moonColor },
        { "rt_sky_cosmic_color1", &EditorRenderSettings::cosmicColor1 },
        { "rt_sky_cosmic_color2", &EditorRenderSettings::cosmicColor2 },
    };
    float (EditorRenderSettings::*targetField)[3] = nullptr;
    for (const auto &entry : kSkyColors)
    {
        if (name == entry.first)
        {
            targetField = entry.second;
            break;
        }
    }
    if (targetField == nullptr)
    {
        return false;
    }

    float color[3] = { 0.0f, 0.0f, 0.0f };
    if (std::sscanf(text.c_str(), "%f %f %f", &color[0], &color[1], &color[2]) != 3)
    {
        return true;
    }

    const float scale =
        (color[0] > 1.0f || color[1] > 1.0f || color[2] > 1.0f) ? (1.0f / 255.0f) : 1.0f;
    float *target = settings.*targetField;
    for (int axis = 0; axis < 3; axis++)
    {
        target[axis] = color[axis] * scale;
    }
    return true;
}

bool ApplySkyFloatSetting(const std::string &name, float value, EditorRenderSettings &settings,
                          EditorSunState &sun)
{
    static constexpr std::pair<const char *, float EditorRenderSettings::*> kSkyFloats[] = {
        { "rt_sky", &EditorRenderSettings::skyScale },
        { "rt_sky_brightness", &EditorRenderSettings::skyBrightness },
        { "rt_sky_light_mult", &EditorRenderSettings::skyLightMultiplier },
        { "rt_sky_clouds_alpha", &EditorRenderSettings::cloudsAlpha },
        { "rt_sky_clouds_coverage", &EditorRenderSettings::cloudsCoverage },
        { "rt_sky_clouds_density", &EditorRenderSettings::cloudsDensity },
        { "rt_sky_clouds_speed", &EditorRenderSettings::cloudsSpeed },
        { "rt_sky_clouds_height", &EditorRenderSettings::cloudsHeight },
        { "rt_sky_clouds_thickness", &EditorRenderSettings::cloudsThickness },
        { "rt_sky_clouds_scale", &EditorRenderSettings::cloudsScale },
        { "rt_sky_clouds_detail", &EditorRenderSettings::cloudsDetail },
        { "rt_sky_clouds_type", &EditorRenderSettings::cloudsType },
        { "rt_sky_clouds_silver_lining", &EditorRenderSettings::cloudsSilverLining },
        { "rt_sky_clouds_softness", &EditorRenderSettings::cloudsSoftness },
        { "rt_sky_sun_size", &EditorRenderSettings::sunDiscSize },
        { "rt_sky_godrays_intensity", &EditorRenderSettings::godRaysIntensity },
        { "rt_sky_godrays_sky_threshold", &EditorRenderSettings::godRaysSkyThreshold },
        { "rt_sky_time", &EditorRenderSettings::timeOfDay },
        { "rt_sky_time_speed", &EditorRenderSettings::timeOfDaySpeed },
        { "rt_sky_latitude", &EditorRenderSettings::skyLatitude },
        { "rt_sky_azimuth", &EditorRenderSettings::skyAzimuth },
        { "rt_sky_atmosphere_density", &EditorRenderSettings::atmosphereDensity },
        { "rt_sky_mie", &EditorRenderSettings::atmosphereMie },
        { "rt_sky_ozone", &EditorRenderSettings::atmosphereOzone },
        { "rt_sky_stars_density", &EditorRenderSettings::starDensity },
        { "rt_sky_stars", &EditorRenderSettings::starIntensity },
        { "rt_sky_moon", &EditorRenderSettings::moonIntensity },
        { "rt_sky_moon_size", &EditorRenderSettings::moonSize },
        { "rt_sky_moon_phase", &EditorRenderSettings::moonPhase },
        { "rt_sky_cirrus_coverage", &EditorRenderSettings::cirrusCoverage },
        { "rt_sky_cirrus_density", &EditorRenderSettings::cirrusDensity },
        { "rt_sky_cirrus_height", &EditorRenderSettings::cirrusHeight },
        { "rt_sky_cirrus_speed", &EditorRenderSettings::cirrusSpeed },
        { "rt_sky_cosmic_intensity", &EditorRenderSettings::cosmicIntensity },
        { "rt_sky_cosmic_seed", &EditorRenderSettings::cosmicSeed },
        { "rt_sky_cosmic_scale", &EditorRenderSettings::cosmicScale },
        { "rt_sky_space_factor", &EditorRenderSettings::spaceFactor },
        { "rt_sky_planet_size", &EditorRenderSettings::planetSize },
        { "rt_sky_planet_pitch", &EditorRenderSettings::planetPitch },
        { "rt_sky_planet_yaw", &EditorRenderSettings::planetYaw },
        { "rt_sky_planet_ring_tilt", &EditorRenderSettings::planetRingTilt },
    };
    if (ApplyNamedFloat(name, value, kSkyFloats, sizeof(kSkyFloats) / sizeof(kSkyFloats[0]),
                        settings))
    {
        return true;
    }
    if (name == "rt_sky_sun")
    {
        sun.radiance = value * kEditorSkySunRadiance;
        return true;
    }
    if (name == "rt_sky_sun_pitch")
    {
        sun.pitch = value;
        return true;
    }
    if (name == "rt_sky_sun_yaw")
    {
        sun.yaw = value;
        return true;
    }
    return false;
}

void ApplySkyScalarSetting(const std::string &name, float value, int32_t integer,
                           EditorRenderSettings &settings, EditorSunState &sun)
{
    if (ApplySkyFloatSetting(name, value, settings, sun))
    {
        return;
    }
    static constexpr std::pair<const char *, bool EditorRenderSettings::*> kSkyBools[] = {
        { "rt_sky_nee", &EditorRenderSettings::skyNee },
        { "rt_sky_clouds", &EditorRenderSettings::clouds },
        { "rt_sky_godrays", &EditorRenderSettings::godRays },
        { "rt_sky_time_enable", &EditorRenderSettings::timeOfDayEnable },
        { "rt_sky_stars_enable", &EditorRenderSettings::starsEnabled },
        { "rt_sky_cirrus", &EditorRenderSettings::cirrusEnabled },
        { "rt_sky_planet", &EditorRenderSettings::planetEnabled },
        { "rt_sky_planet_rings", &EditorRenderSettings::planetRings },
    };
    if (ApplyNamedValue(name, integer != 0, kSkyBools, std::size(kSkyBools), settings))
    {
        return;
    }
    static constexpr std::pair<const char *, int32_t EditorRenderSettings::*> kSkyInts[] = {
        { "rt_sky_ambient_lod", &EditorRenderSettings::skyAmbientLod },
        { "rt_sky_clouds_quality", &EditorRenderSettings::cloudsQuality },
        { "rt_sky_cosmic_preset", &EditorRenderSettings::cosmicPreset },
        { "rt_sky_cosmic_style", &EditorRenderSettings::cosmicStyle },
        { "rt_sky_planet_type", &EditorRenderSettings::planetType },
    };
    if (ApplyNamedValue(name, integer, kSkyInts, std::size(kSkyInts), settings))
    {
        return;
    }
    if (name == "rt_physical_sky")
    {
        if (integer != 0)
        {
            settings.skyType = QR_SKY_TYPE_PROCEDURAL;
        }
        else if (settings.skyType == QR_SKY_TYPE_PROCEDURAL)
        {
            settings.skyType = QR_SKY_TYPE_RASTERIZED_GEOMETRY;
        }
    }
    else if (name == "rt_physical_sun")
    {
        sun.enabled = integer != 0;
    }
}

bool ApplyColorGradingVec3Text(const std::string &name, const std::string &text,
                                 EditorRenderSettings &settings)
{
    if (name != "rt_grade_lift" && name != "rt_grade_gamma" && name != "rt_grade_gain")
    {
        return false;
    }

    float v[3] = { 0.0f, 0.0f, 0.0f };
    if (std::sscanf(text.c_str(), "%f %f %f", &v[0], &v[1], &v[2]) != 3)
    {
        return true;
    }

    if (name == "rt_grade_lift")
    {
        for (int axis = 0; axis < 3; axis++)
        {
            settings.gradeLift[axis] = Clamp(v[axis], -1.0f, 1.0f);
        }
    }
    else if (name == "rt_grade_gamma")
    {
        for (int axis = 0; axis < 3; axis++)
        {
            settings.gradeGamma[axis] = Clamp(v[axis], 0.1f, 4.0f);
        }
    }
    else
    {
        for (int axis = 0; axis < 3; axis++)
        {
            settings.gradeGain[axis] = Clamp(v[axis], 0.0f, 4.0f);
        }
    }
    return true;
}

bool ApplyWaterColorText(const std::string &name, const std::string &text,
                         EditorRenderSettings &settings)
{
    if (name != "rt_water_color" && name != "rt_water_acidcolor")
    {
        return false;
    }

    float color[3] = { 0.0f, 0.0f, 0.0f };
    if (std::sscanf(text.c_str(), "%f %f %f", &color[0], &color[1], &color[2]) != 3)
    {
        return true;
    }

    float *target = name == "rt_water_color" ? settings.waterColor : settings.acidColor;
    for (int axis = 0; axis < 3; axis++)
    {
        target[axis] = Clamp(color[axis] * (1.0f / 255.0f), 0.0f, 1.0f);
    }
    return true;
}

bool ApplyDtalSetting(const std::string &name, float value, int32_t integer,
                      EditorRenderSettings &settings)
{
    static constexpr std::pair<const char *, float EditorRenderSettings::*> kDtalFloats[] = {
        { "rt_dtal_clearance", &EditorRenderSettings::dtalClearance },
        { "rt_dtal_minarea", &EditorRenderSettings::dtalMinArea },
        { "rt_dtal_proxy_minarea", &EditorRenderSettings::dtalProxyMinArea },
        { "rt_dtal_proxy_model_minarea", &EditorRenderSettings::dtalProxyModelMinArea },
        { "rt_dtal_spacing", &EditorRenderSettings::dtalSpacing },
        { "rt_dtal_model_minarea", &EditorRenderSettings::dtalModelMinArea },
    };
    if (ApplyNamedFloat(name, value, kDtalFloats, sizeof(kDtalFloats) / sizeof(kDtalFloats[0]),
                        settings))
    {
        return true;
    }

    static constexpr std::pair<const char *, int32_t EditorRenderSettings::*> kDtalInts[] = {
        { "rt_dtal_maxpolys", &EditorRenderSettings::dtalMaxPolys },
        { "rt_dtal_groups", &EditorRenderSettings::dtalGroups },
        { "rt_dtal_maxgroups", &EditorRenderSettings::dtalMaxGroups },
        { "rt_level_light_maxpolys", &EditorRenderSettings::levelLightMaxPolys },
        { "rt_dtal_debug", &EditorRenderSettings::dtalDebug },
        { "rt_dtal_model_maxpolys", &EditorRenderSettings::dtalModelMaxPolys },
        { "rt_dtal_model_budget", &EditorRenderSettings::dtalModelBudget },
    };
    for (const auto &entry : kDtalInts)
    {
        if (name == entry.first)
        {
            settings.*(entry.second) = integer;
            return true;
        }
    }
    if (name == "rt_dtal_proxy")
    {
        settings.dtalProxy = integer != 0;
        return true;
    }
    return false;
}

bool ApplyGlobalFloatSetting(const std::string &name, float value, EditorRenderSettings &settings)
{
    static constexpr std::pair<const char *, float EditorRenderSettings::*> kGlobalFloats[] = {
        { "rt_truelight", &EditorRenderSettings::truelight },
        { "rt_brightness", &EditorRenderSettings::brightness },
        { "rt_globallight_mult", &EditorRenderSettings::globalLightMult },
        { "rt_sky_sun_disc", &EditorRenderSettings::sunDiscScale },
        { "rt_tonemap_white", &EditorRenderSettings::tonemapWhite },
        { "rt_tonemap_chroma", &EditorRenderSettings::tonemapChroma },
        { "rt_tonemap_desat", &EditorRenderSettings::tonemapDesat },
        { "rt_tonemap_max_log", &EditorRenderSettings::tonemapMaxLog },
        { "rt_tonemap_min_log", &EditorRenderSettings::tonemapMinLog },
        { "rt_exposure_bias", &EditorRenderSettings::exposureBias },
        { "rt_hdr_peak_nits", &EditorRenderSettings::hdrPeakNits },
        { "rt_hdr_paper_white", &EditorRenderSettings::hdrPaperWhiteNits },
        { "rt_volume_scatter", &EditorRenderSettings::volumeScatter },
        { "rt_volume_ambient", &EditorRenderSettings::volumeAmbient },
        { "rt_volume_far", &EditorRenderSettings::volumeFar },
        { "rt_volume_lintensity", &EditorRenderSettings::volumeLightIntensity },
        { "rt_volume_lassymetry", &EditorRenderSettings::volumeAsymmetry },
        { "rt_normalmap_stren", &EditorRenderSettings::normalMapStrength },
        { "rt_emis_mapboost", &EditorRenderSettings::emissionMapBoost },
        { "rt_emis_light_intensity", &EditorRenderSettings::emissionLightIntensity },
        { "rt_emis_maxscrcolor", &EditorRenderSettings::emissionMaxScreenColor },
        { "rt_emis_sharpmask", &EditorRenderSettings::emissionSharpMask },
        { "rt_tal_selflit", &EditorRenderSettings::talSelfLitOffset },
        { "rt_roughmin", &EditorRenderSettings::minRoughness },
        { "rt_denoiser", &EditorRenderSettings::denoiser },
        { "rt_restir", &EditorRenderSettings::restir },
        { "rt_restir_candidates", &EditorRenderSettings::restirCandidates },
        { "rt_light_volume_weight", &EditorRenderSettings::lightVolumeWeight },
        { "rt_radiance_cache_cell", &EditorRenderSettings::radianceCacheCellSize },
        { "rt_radiance_cache_cell_size", &EditorRenderSettings::radianceCacheCellSize },
        { "rt_radiance_cache_lod", &EditorRenderSettings::radianceCacheLodDistance },
        { "rt_radiance_cache_lod_distance", &EditorRenderSettings::radianceCacheLodDistance },
        { "rt_radiance_cache_age", &EditorRenderSettings::radianceCacheAge },
        { "rt_transparency_froxel_blend", &EditorRenderSettings::transparencyFroxelBlend },
        { "rt_ssdo_strength", &EditorRenderSettings::ssdoStrength },
        { "rt_ssdo_radius", &EditorRenderSettings::ssdoRadius },
        { "rt_gi_level", &EditorRenderSettings::giLevel },
        { "rt_nee_samples", &EditorRenderSettings::neeSamples },
        { "rt_sensit_dir", &EditorRenderSettings::sensitivityDirect },
        { "rt_sensit_indir", &EditorRenderSettings::sensitivityIndirect },
        { "rt_sensit_spec", &EditorRenderSettings::sensitivitySpecular },
        { "rt_sky_sun_bounce_range", &EditorRenderSettings::sunBounceRange },
        { "rt_sky_sun_bounce_scale", &EditorRenderSettings::sunBounceScale },
        { "rt_no_textures", &EditorRenderSettings::noTextures },
        { "rt_antifirefly", &EditorRenderSettings::antifirefly },
        { "rt_renderscale", &EditorRenderSettings::renderScale },
        { "rt_bloom_emis_mult", &EditorRenderSettings::bloomEmissionMultiplier },
        { "rt_bloom_intensity", &EditorRenderSettings::bloomIntensity },
        { "rt_bloom_threshold", &EditorRenderSettings::bloomThreshold },
        { "rt_bloom_knee", &EditorRenderSettings::bloomKnee },
        { "rt_bloom_scatter", &EditorRenderSettings::bloomScatter },
        { "rt_bloom_radius", &EditorRenderSettings::bloomRadius },
        { "rt_vignette", &EditorRenderSettings::vignetteIntensity },
        { "rt_vignette_start", &EditorRenderSettings::vignetteStart },
        { "rt_vignette_end", &EditorRenderSettings::vignetteEnd },
        { "rt_vignette_roundness", &EditorRenderSettings::vignetteRoundness },
        { "rt_filmgrain", &EditorRenderSettings::filmGrainIntensity },
        { "rt_filmgrain_size", &EditorRenderSettings::filmGrainSize },
        { "rt_sharpen_strength", &EditorRenderSettings::sharpenStrength },
        { "rt_local_exposure", &EditorRenderSettings::localExposure },
        { "rt_chromatic_aberration", &EditorRenderSettings::chromaticAberration },
        { "rt_distortion_heathaze", &EditorRenderSettings::heatHazeScale },
        { "rt_distortion_shockwave", &EditorRenderSettings::shockwaveScale },
        { "rt_distortion_vortex", &EditorRenderSettings::vortexScale },
        { "rt_distortion_chromatic", &EditorRenderSettings::distortionChromatic },
        { "rt_distortion_max_offset", &EditorRenderSettings::distortionMaxOffset },
        { "rt_motionblur_intensity", &EditorRenderSettings::motionBlurIntensity },
        { "rt_motionblur_camera", &EditorRenderSettings::motionBlurCameraScale },
        { "rt_motionblur_camera_scale", &EditorRenderSettings::motionBlurCameraScale },
        { "rt_motionblur_max_radius", &EditorRenderSettings::motionBlurMaxRadius },
        { "rt_waterdrops_intensity", &EditorRenderSettings::waterDropsIntensity },
        { "rt_waterdrops_duration", &EditorRenderSettings::waterDropsDuration },
        { "rt_waterdrops_density", &EditorRenderSettings::waterDropsDensity },
        { "rt_underwater_murk", &EditorRenderSettings::underwaterMurkIntensity },
        { "rt_underwater_murk_density", &EditorRenderSettings::underwaterMurkDensity },
        { "rt_underwater_murk_softness", &EditorRenderSettings::underwaterMurkSoftness },
        { "rt_underwater_blur", &EditorRenderSettings::underwaterBlurStrength },
        { "rt_underwater_particles", &EditorRenderSettings::underwaterParticleIntensity },
        { "rt_underwater_particles_density", &EditorRenderSettings::underwaterParticleDensity },
        { "rt_grade_temperature", &EditorRenderSettings::gradeTemperature },
        { "rt_grade_tint", &EditorRenderSettings::gradeTint },
        { "rt_grade_contrast", &EditorRenderSettings::gradeContrast },
        { "rt_grade_pivot", &EditorRenderSettings::gradeContrastPivot },
        { "rt_grade_contrast_pivot", &EditorRenderSettings::gradeContrastPivot },
        { "rt_grade_saturation", &EditorRenderSettings::gradeSaturation },
        { "rt_grade_vibrance", &EditorRenderSettings::gradeVibrance },
        { "fov", &EditorRenderSettings::fovDegrees },
        { "rt_water_speed", &EditorRenderSettings::waterSpeed },
        { "rt_water_normstren", &EditorRenderSettings::waterNormalStrength },
        { "rt_water_normsharp", &EditorRenderSettings::waterNormalSharpness },
        { "rt_water_scale", &EditorRenderSettings::waterScale },
        { "rt_caustics_intensity", &EditorRenderSettings::causticsIntensity },
        { "rt_caustics_reflected", &EditorRenderSettings::causticsReflectedIntensity },
        { "rt_caustics_scale", &EditorRenderSettings::causticsScale },
        { "rt_caustics_dispersion", &EditorRenderSettings::causticsDispersion },
        { "rt_caustics_max_distance", &EditorRenderSettings::causticsMaxDistance },
        { "m_yaw", &EditorRenderSettings::mouseYaw },
        { "m_pitch", &EditorRenderSettings::mousePitch },
        { "rt_light_shafts_intensity", &EditorRenderSettings::lightShaftsIntensity },
        { "rt_subd_crease_angle", &EditorRenderSettings::subdCreaseAngle },
        { "rt_subd_phong", &EditorRenderSettings::subdPhong },
        { "rt_subd_lod_near", &EditorRenderSettings::subdLodNear },
        { "rt_subd_lod_far", &EditorRenderSettings::subdLodFar },
    };
    if (ApplyNamedFloat(name, value, kGlobalFloats,
                        sizeof(kGlobalFloats) / sizeof(kGlobalFloats[0]), settings))
    {
        return true;
    }
    if (name == "sensitivity")
    {
        settings.mouseSensitivity = Clamp(value, 0.1f, 50.0f);
        return true;
    }
    return false;
}

bool ApplyClampedIntSetting(const std::string &name, int32_t integer,
                            EditorRenderSettings &settings)
{
    struct IntBinding
    {
        const char *name;
        int32_t EditorRenderSettings::*field;
        int32_t lo;
        int32_t hi;
    };
    static constexpr IntBinding kIntBindings[] = {
        { "rt_bloom_quality", &EditorRenderSettings::bloomQuality, 0, 2 },
        { "rt_distortion_quality", &EditorRenderSettings::distortionQuality, 0, 2 },
        { "rt_motionblur_samples", &EditorRenderSettings::motionBlurSamples, 4, 16 },
        { "rt_tonemap", &EditorRenderSettings::tonemapType, 0, int32_t(QR_TONEMAP_MODE_MAX) },
        { "rt_hdr_mode", &EditorRenderSettings::hdrDisplayMode, int32_t(QR_HDR_DISPLAY_MODE_OFF),
          int32_t(QR_HDR_DISPLAY_MODE_AUTO) },
        { "rt_volume_type", &EditorRenderSettings::volumeType, 0, 2 },
        { "rt_q2_depthgrad", &EditorRenderSettings::q2DepthGrad, -1000, 1000 },
        { "rt_light_shafts_resolution", &EditorRenderSettings::lightShaftsResolution, 0, 2 },
        { "rt_upscale_fsr31", &EditorRenderSettings::upscaleFsr31, 0, 6 },
        { "rt_upscale_fsr4", &EditorRenderSettings::upscaleFsr4, 0, 6 },
        { "rt_framegen", &EditorRenderSettings::frameGenMode, 0, 2 },
        { "rt_upscale_dlss", &EditorRenderSettings::upscaleDlss, 0, 5 },
        { "rt_sharpen", &EditorRenderSettings::sharpenMode, 0, 2 },
        { "rt_subd_scheme", &EditorRenderSettings::subdScheme, 0, 1 },
        { "rt_subd_level", &EditorRenderSettings::subdLevel, 0, 2 },
    };
    for (const IntBinding &b : kIntBindings)
    {
        if (name == b.name)
        {
            settings.*(b.field) = std::clamp(integer, b.lo, b.hi);
            return true;
        }
    }
    return false;
}

bool ApplyGlobalBoolOrIntSetting(const std::string &name, float value, int32_t integer,
                                 EditorRenderSettings &settings)
{
    static constexpr std::pair<const char *, bool EditorRenderSettings::*> kBoolBindings[] = {
        { "rt_pause_world", &EditorRenderSettings::pauseWorld },
        { "rt_level_lights", &EditorRenderSettings::levelLights },
        { "rt_model_lights", &EditorRenderSettings::modelLights },
        { "rt_bloom", &EditorRenderSettings::bloomEnabled },
        { "rt_distortion", &EditorRenderSettings::distortionEnabled },
        { "rt_motionblur", &EditorRenderSettings::motionBlurEnabled },
        { "rt_motionblur_weapon", &EditorRenderSettings::motionBlurWeapon },
        { "rt_waterdrops", &EditorRenderSettings::waterDropsEnabled },
        { "rt_underwater", &EditorRenderSettings::underwaterEnabled },
        { "rt_color_grading", &EditorRenderSettings::colorGradingEnabled },
        { "fov_adapt", &EditorRenderSettings::fovAdapt },
        { "rt_emissive_nee", &EditorRenderSettings::emissiveNee },
        { "rt_light_shafts", &EditorRenderSettings::lightShafts },
        { "rt_light_grid", &EditorRenderSettings::lightGrid },
        { "rt_restir_adaptive", &EditorRenderSettings::restirAdaptive },
        { "rt_restir_gi", &EditorRenderSettings::restirGi },
        { "rt_light_volume", &EditorRenderSettings::lightVolume },
        { "rt_radiance_cache", &EditorRenderSettings::radianceCache },
        { "rt_radiance_cache_split", &EditorRenderSettings::radianceCacheSplit },
        { "rt_transparency_froxel", &EditorRenderSettings::transparencyFroxel },
        { "rt_final_gather", &EditorRenderSettings::finalGather },
        { "rt_ssdo", &EditorRenderSettings::ssdo },
        { "rt_async_compute", &EditorRenderSettings::asyncCompute },
        { "rt_framegen_async", &EditorRenderSettings::frameGenAsync },
        { "rt_auto_exposure", &EditorRenderSettings::autoExposure },
        { "rt_subd", &EditorRenderSettings::subdEnabled },
        { "rt_subd_baked_normals", &EditorRenderSettings::subdBakedNormals },
        { "rt_caustics", &EditorRenderSettings::causticsEnabled },
    };
    for (const auto &entry : kBoolBindings)
    {
        if (name == entry.first)
        {
            settings.*(entry.second) = value != 0.0f;
            return true;
        }
    }
    if (ApplyClampedIntSetting(name, integer, settings))
    {
        return true;
    }
    if (name == "rt_reflrefr_earlyout")
    {
        settings.reflRefrEarlyOut = value > 0.0f;
        return true;
    }
    if (name == "rt_shadowrays")
    {
        settings.shadowRays = uint32_t(std::clamp(integer, 0, 8));
        return true;
    }
    return false;
}

bool ApplyIdTech8IntSetting(const std::string &name, int32_t integer, EditorRenderSettings &settings)
{
    if (name == "rt_light_volume_rays")
    {
        settings.lightVolumeRays = std::clamp(integer, 16, 64);
        return true;
    }
    if (name == "rt_transparency_froxel_quality")
    {
        settings.transparencyFroxelQuality = std::clamp(integer, 0, 2);
        return true;
    }
    if (name == "rt_final_gather_quality")
    {
        settings.finalGatherQuality = std::clamp(integer, 0, 1);
        return true;
    }
    return false;
}

void TrimAsciiEdges(std::string &text)
{
    size_t first = 0;
    while (first < text.size() &&
           (text[first] == ' ' || text[first] == '\t' || text[first] == '\r'))
    {
        first++;
    }
    if (first > 0)
    {
        text.erase(0, first);
    }
    while (!text.empty() &&
           (text.back() == ' ' || text.back() == '\t' || text.back() == '\r'))
    {
        text.pop_back();
    }
}

void StripSetCommandPrefix(std::string &name)
{
    TrimAsciiEdges(name);
    for (const char *prefix : { "seta ", "seta\t", "set ", "set\t" })
    {
        const size_t len = std::strlen(prefix);
        if (name.compare(0, len, prefix) == 0)
        {
            name.erase(0, len);
            TrimAsciiEdges(name);
            return;
        }
    }
}

bool ParseConfigLine(const std::string &line, std::string &name, std::string &value)
{
    const size_t open = line.find('"');
    if (open == std::string::npos || open == 0)
    {
        return false;
    }
    const size_t close = line.find('"', open + 1);
    if (close == std::string::npos)
    {
        return false;
    }
    name = line.substr(0, open);
    value = line.substr(open + 1, close - open - 1);
    StripSetCommandPrefix(name);
    return !name.empty() && name[0] != '/' && name[0] != '#';
}

} // namespace

void ApplyEditorSkyText(const std::string &name, const std::string &text,
                        EditorRenderSettings &settings, EditorSunState &sun)
{
    if (ApplySkyColorText(name, text, settings))
    {
        return;
    }

    float value = 0.0f;
    if (std::sscanf(text.c_str(), "%f", &value) != 1)
    {
        return;
    }
    ApplySkyScalarSetting(name, value, int32_t(value), settings, sun);
}

void ApplyEditorSkyScope(const EditorLevelSky &sky, bool onlySet,
                         EditorRenderSettings &settings, EditorSunState &sun)
{
    for (int32_t i = 0; i < kEditorSkyKeyCount; i++)
    {
        if (sky.values[i].empty() || (onlySet && !sky.set[i]))
        {
            continue;
        }
        ApplyEditorSkyText(kEditorSkyKeyNames[i], sky.values[i], settings, sun);
    }
}

bool ApplyEditorGlobalSettingText(const std::string &name, const std::string &text,
                                  EditorRenderSettings &settings, EditorSunState &sun)
{
    if (EditorSkyKeyIndex(name) >= 0)
    {
        ApplyEditorSkyText(name, text, settings, sun);
        return true;
    }
    if (ApplyWaterColorText(name, text, settings) ||
        ApplyColorGradingVec3Text(name, text, settings))
    {
        return true;
    }

    float value = 0.0f;
    if (std::sscanf(text.c_str(), "%f", &value) != 1)
    {
        return false;
    }
    const int32_t integer = int32_t(value);
    return ApplyGlobalFloatSetting(name, value, settings) ||
           ApplyGlobalBoolOrIntSetting(name, value, integer, settings) ||
           ApplyIdTech8IntSetting(name, integer, settings) ||
           ApplyDtalSetting(name, value, integer, settings);
}

int ApplyEditorConfigText(const std::string &text, EditorRenderSettings &settings,
                          EditorSunState &sun)
{
    std::string name;
    std::string value;
    int applied = 0;
    size_t offset = 0;
    while (offset < text.size())
    {
        size_t end = text.find('\n', offset);
        if (end == std::string::npos)
        {
            end = text.size();
        }
        const std::string line = text.substr(offset, end - offset);
        offset = end + 1;
        if (ParseConfigLine(line, name, value) &&
            ApplyEditorGlobalSettingText(name, value, settings, sun))
        {
            applied++;
        }
    }
    return applied;
}

void EditorSunDirectionToSun(const EditorSunState &sun, float outDir[3])
{
    const float pitch = sun.pitch * 0.01745329252f;
    const float yaw = sun.yaw * 0.01745329252f;
    const float cosPitch = std::cos(pitch);
    outDir[0] = -cosPitch * std::cos(yaw);
    outDir[1] = -cosPitch * std::sin(yaw);
    outDir[2] = std::sin(pitch);
}

float EvaluateEditorLightStyle(int32_t styleIndex, double timeSeconds)
{
    if (styleIndex <= 0 || styleIndex >= kEditorStyleCount)
    {
        return 1.0f;
    }

    static constexpr const char *kStylePatterns[kEditorStyleCount] = {
        "m",
        "mmnmmommommnonmmonqnmmo",
        "abcdefghijklmnopqrstuvwxyzyxwvutsrqponmlkjihgfedcba",
        "mmmmmaaaaammmmmaaaaaabcdefgabcdefg",
        "mamamamamama",
        "jklmnopqrstuvwxyzyxwvutsrqponmlkj",
        "nmonqnmomnmomomno",
        "mmmaaaabcdefgmmmmaaaammmaamm",
        "mmmaaammmaaammmabcdefaaaammmmabcdefmmmaaaa",
        "aaaaaaaazzzzzzzz",
        "mmamammmmammamamaaamammma",
        "abcdefghijklmnopqrrqponmlkjihgfedcba",
    };

    const char *pattern = kStylePatterns[styleIndex];
    const size_t len = std::strlen(pattern);
    if (len == 0)
    {
        return 1.0f;
    }

    const int frame = std::max(0, static_cast<int>(std::floor(std::max(0.0, timeSeconds) * 10.0)));
    const char ch = pattern[static_cast<size_t>(frame) % len];
    return std::max(0.0f, static_cast<float>(ch - 'a') / 12.0f);
}

void ApplyEditorCosmicPresetToCustom(int32_t presetIndex, EditorRenderSettings &settings)
{
    const EditorCosmicPreset *preset = GetCosmicPreset(presetIndex);
    if (preset == nullptr)
    {
        return;
    }

    settings.cosmicPreset = 0;
    settings.cosmicStyle = int32_t(preset->style);
    settings.cosmicIntensity = preset->intensity;
    settings.cosmicSeed = preset->seed;
    settings.cosmicScale = preset->scale;
    settings.spaceFactor = preset->spaceFactor;
    std::memcpy(settings.cosmicColor1, preset->primary, sizeof(preset->primary));
    std::memcpy(settings.cosmicColor2, preset->secondary, sizeof(preset->secondary));

    const EditorPlanetSpec &p0 = preset->planets[0];
    settings.planetEnabled = p0.enabled;
    if (p0.enabled)
    {
        settings.planetType = int32_t(p0.surfaceType);
        settings.planetSize = Clamp(p0.angularRadius / 0.16f, 0.2f, 3.0f);
        settings.planetPitch = p0.pitch;
        settings.planetYaw = p0.yaw;
        settings.planetRings = p0.rings;
        if (p0.rings)
        {
            settings.planetRingTilt = p0.ringTilt;
        }
    }
}

void ResetEditorGlobalLightingSettings(EditorRenderSettings &dst, const EditorRenderSettings &src)
{
    dst.truelight = src.truelight;
    dst.modelLights = src.modelLights;
    dst.levelLights = src.levelLights;
    dst.lightGrid = src.lightGrid;
    dst.restir = src.restir;
    dst.restirAdaptive = src.restirAdaptive;
    dst.brightness = src.brightness;
    dst.globalLightMult = src.globalLightMult;
    dst.emissionMapBoost = src.emissionMapBoost;
    dst.emissionLightIntensity = src.emissionLightIntensity;
    dst.restirCandidates = src.restirCandidates;

    dst.restirGi = src.restirGi;
    dst.lightVolume = src.lightVolume;
    dst.lightVolumeRays = src.lightVolumeRays;
    dst.lightVolumeWeight = src.lightVolumeWeight;
    dst.radianceCache = src.radianceCache;
    dst.radianceCacheSplit = src.radianceCacheSplit;
    dst.radianceCacheCellSize = src.radianceCacheCellSize;
    dst.radianceCacheLodDistance = src.radianceCacheLodDistance;
    dst.radianceCacheAge = src.radianceCacheAge;
    dst.transparencyFroxel = src.transparencyFroxel;
    dst.transparencyFroxelQuality = src.transparencyFroxelQuality;
    dst.transparencyFroxelBlend = src.transparencyFroxelBlend;
    dst.finalGather = src.finalGather;
    dst.finalGatherQuality = src.finalGatherQuality;
    dst.ssdo = src.ssdo;
    dst.ssdoStrength = src.ssdoStrength;
    dst.ssdoRadius = src.ssdoRadius;
    dst.asyncCompute = src.asyncCompute;

    dst.tonemapType = src.tonemapType;
    dst.autoExposure = src.autoExposure;
    dst.exposureBias = src.exposureBias;
    dst.tonemapWhite = src.tonemapWhite;
    dst.tonemapChroma = src.tonemapChroma;
    dst.tonemapDesat = src.tonemapDesat;
    dst.tonemapMaxLog = src.tonemapMaxLog;
    dst.tonemapMinLog = src.tonemapMinLog;

    dst.hdrDisplayMode = src.hdrDisplayMode;
    dst.hdrPeakNits = src.hdrPeakNits;
    dst.hdrPaperWhiteNits = src.hdrPaperWhiteNits;
}

void ResetEditorSkySunSettings(EditorRenderSettings &dst, const EditorRenderSettings &src,
                               EditorSunState &dstSun, const EditorSunState &srcSun)
{
    dst.skyType = src.skyType;
    dst.skyScale = src.skyScale;
    dst.skyBrightness = src.skyBrightness;
    dst.skyLightMultiplier = src.skyLightMultiplier;
    std::copy_n(src.skyColor, 3, dst.skyColor);
    dst.atmosphereDensity = src.atmosphereDensity;
    dst.atmosphereMie = src.atmosphereMie;
    dst.atmosphereOzone = src.atmosphereOzone;
    dst.skyAmbientLod = src.skyAmbientLod;
    dst.skyNee = src.skyNee;

    dstSun = srcSun;
    dst.sunDiscScale = src.sunDiscScale;
    std::copy_n(src.sunColor, 3, dst.sunColor);
    dst.sunDiscSize = src.sunDiscSize;

    dst.timeOfDayEnable = src.timeOfDayEnable;
    dst.timeOfDay = src.timeOfDay;
    dst.timeOfDaySpeed = src.timeOfDaySpeed;
    dst.skyLatitude = src.skyLatitude;
    dst.skyAzimuth = src.skyAzimuth;
    dst.starsEnabled = src.starsEnabled;
    dst.starDensity = src.starDensity;
    dst.starIntensity = src.starIntensity;
    dst.moonIntensity = src.moonIntensity;
    std::copy_n(src.moonColor, 3, dst.moonColor);
    dst.moonSize = src.moonSize;
    dst.moonPhase = src.moonPhase;

    dst.cosmicPreset = src.cosmicPreset;
    dst.cosmicStyle = src.cosmicStyle;
    dst.cosmicIntensity = src.cosmicIntensity;
    dst.cosmicSeed = src.cosmicSeed;
    dst.cosmicScale = src.cosmicScale;
    std::copy_n(src.cosmicColor1, 3, dst.cosmicColor1);
    std::copy_n(src.cosmicColor2, 3, dst.cosmicColor2);
    dst.spaceFactor = src.spaceFactor;

    dst.planetEnabled = src.planetEnabled;
    dst.planetType = src.planetType;
    dst.planetSize = src.planetSize;
    dst.planetPitch = src.planetPitch;
    dst.planetYaw = src.planetYaw;
    dst.planetRings = src.planetRings;
    dst.planetRingTilt = src.planetRingTilt;
}

void ResetEditorCloudsFogSettings(EditorRenderSettings &dst, const EditorRenderSettings &src)
{
    dst.clouds = src.clouds;
    std::copy_n(src.cloudsColor, 3, dst.cloudsColor);
    dst.cloudsAlpha = src.cloudsAlpha;
    dst.cloudsCoverage = src.cloudsCoverage;
    dst.cloudsDensity = src.cloudsDensity;
    dst.cloudsSpeed = src.cloudsSpeed;
    dst.cloudsQuality = src.cloudsQuality;
    dst.cloudsHeight = src.cloudsHeight;
    dst.cloudsThickness = src.cloudsThickness;
    dst.cloudsScale = src.cloudsScale;
    dst.cloudsType = src.cloudsType;
    dst.cloudsDetail = src.cloudsDetail;
    dst.cloudsSoftness = src.cloudsSoftness;
    dst.cloudsSilverLining = src.cloudsSilverLining;

    dst.cirrusEnabled = src.cirrusEnabled;
    dst.cirrusCoverage = src.cirrusCoverage;
    dst.cirrusDensity = src.cirrusDensity;
    dst.cirrusHeight = src.cirrusHeight;
    dst.cirrusSpeed = src.cirrusSpeed;

    dst.godRays = src.godRays;
    dst.godRaysIntensity = src.godRaysIntensity;
    dst.godRaysSkyThreshold = src.godRaysSkyThreshold;
    dst.godRaysQuality = src.godRaysQuality;

    dst.lightShafts = src.lightShafts;
    dst.lightShaftsIntensity = src.lightShaftsIntensity;
    dst.lightShaftsResolution = src.lightShaftsResolution;

    dst.fogEnabled = src.fogEnabled;
    std::copy_n(src.fogColor, 3, dst.fogColor);
    dst.fogDensity = src.fogDensity;
}

void ResetEditorLiquidsSettings(EditorRenderSettings &dst, const EditorRenderSettings &src)
{
    std::copy_n(src.waterColor, 3, dst.waterColor);
    std::copy_n(src.acidColor, 3, dst.acidColor);
    dst.waterSpeed = src.waterSpeed;
    dst.waterNormalStrength = src.waterNormalStrength;
    dst.waterNormalSharpness = src.waterNormalSharpness;
    dst.waterScale = src.waterScale;

    dst.underwaterEnabled = src.underwaterEnabled;
    dst.underwaterMurkIntensity = src.underwaterMurkIntensity;
    dst.underwaterMurkDensity = src.underwaterMurkDensity;
    dst.underwaterMurkSoftness = src.underwaterMurkSoftness;
    dst.underwaterBlurStrength = src.underwaterBlurStrength;
    dst.underwaterParticleIntensity = src.underwaterParticleIntensity;
    dst.underwaterParticleDensity = src.underwaterParticleDensity;

    dst.causticsEnabled = src.causticsEnabled;
    dst.causticsIntensity = src.causticsIntensity;
    dst.causticsReflectedIntensity = src.causticsReflectedIntensity;
    dst.causticsScale = src.causticsScale;
    dst.causticsDispersion = src.causticsDispersion;
    dst.causticsMaxDistance = src.causticsMaxDistance;
}

namespace
{

std::filesystem::path ResolveEditorScreenshotDirectory(const std::string &materialsPath,
                                                     const std::string &gamePath)
{
    if (!materialsPath.empty())
    {
        const std::filesystem::path parent = std::filesystem::path(materialsPath).parent_path();
        if (!parent.empty())
        {
            return parent / "screenshots";
        }
    }
    else if (!gamePath.empty())
    {
        return std::filesystem::path(gamePath) / "screenshots";
    }
    return std::filesystem::path("screenshots");
}

std::string SanitizeEditorScreenshotStem(const std::string &levelName)
{
    std::string stem = levelName.empty() ? std::string("scene")
                                         : std::filesystem::path(levelName).stem().string();
    if (stem.empty())
    {
        return "scene";
    }
    for (char &ch : stem)
    {
        if (std::isalnum(static_cast<unsigned char>(ch)) == 0 && ch != '_' && ch != '-')
        {
            ch = '_';
        }
    }
    return stem;
}

} // namespace

std::string BuildEditorScreenshotOutputPath(const std::string &materialsPath,
                                            const std::string &gamePath,
                                            const std::string &levelName,
                                            const std::string &timestampTag)
{
    const std::filesystem::path dir = ResolveEditorScreenshotDirectory(materialsPath, gamePath);
    const std::string stem = SanitizeEditorScreenshotStem(levelName);
    const std::string baseName =
        "quakeray_" + stem + "_" + (timestampTag.empty() ? std::string("shot") : timestampTag);
    std::error_code ec;
    std::filesystem::path candidate = dir / (baseName + ".png");
    if (!std::filesystem::exists(candidate, ec))
    {
        return candidate.lexically_normal().string();
    }

    for (uint32_t seq = 2u; seq <= 999u; ++seq)
    {
        candidate = dir / (baseName + "_" + std::to_string(seq) + ".png");
        if (!std::filesystem::exists(candidate, ec))
        {
            return candidate.lexically_normal().string();
        }
    }
    return (dir / (baseName + "_1000.png")).lexically_normal().string();
}
