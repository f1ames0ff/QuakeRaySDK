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

#pragma once

#include <algorithm>
#include <cstdint>
#include <string>

#include <qray/effects_policy.h>
#include <qray/qray.h>

struct EditorLevelSky;

// The Global tab of the game editor, as a record. Every field mirrors one of the
// `QRE_G_*` rows in Quake/qr_editor.c and defaults to the cvar value the game ships
// with, so an editor frame on a fresh scene looks like a game frame.
//
// The derived values -- the sky multiplier, the cloud block, the sun colour -- are
// computed in BuildFrameParams the same way Quake/gl_vidsdl.c computes them, because
// a host that recomputes them differently gets a different sky for the same sliders.
struct EditorRenderSettings
{
    // Global
    float brightness = 1.0f;

    // Lighting model. rt_truelight 0 is the legacy path, where the map's own light entities are
    // the light sources; 1 and 2 light the world from the emissive materials of its surfaces and
    // RT_UploadAllElights returns at once, so an entity light is not a light source at all. The
    // level area lights of that path are gated by rt_level_lights and the model ones by
    // rt_model_lights, as they are in RT_AddAliasEmissiveLights.
    float truelight = 1.0f;
    bool levelLights = false;
    bool modelLights = true;

    // Sky
    int32_t skyType = QR_SKY_TYPE_PROCEDURAL;
    float skyScale = 1.0f;
    float skyBrightness = 1.0f;
    float skyColor[3] = { 0.0f, 0.663f, 1.0f };
    int32_t skyAmbientLod = 4;
    float skyLightMultiplier = 1.0f;
    bool skyNee = true;

    // Clouds -- only drawn by QR_SKY_TYPE_PROCEDURAL.
    bool clouds = true;
    float cloudsColor[3] = { 1.0f, 1.0f, 1.0f };
    float cloudsAlpha = 1.0f;
    float cloudsCoverage = 0.45f;
    float cloudsDensity = 0.8f;
    float cloudsSpeed = 0.3f;
    int32_t cloudsQuality = 2;
    float cloudsHeight = 140000.0f;
    float cloudsThickness = 90000.0f;
    float cloudsScale = 1.0f;
    float cloudsDetail = 0.45f;
    float cloudsType = 0.55f;
    float cloudsSilverLining = 1.0f;
    float cloudsSoftness = 0.45f;

    // Sun. The disc and the shafts are the same sun as the directional light the
    // editor uploads; `sunDiscScale` only sizes how bright the disc is painted.
    // The light itself -- whether it is drawn, its strength and its angles -- is
    // EditorSunState, because the level's `sky:` block owns two of those keys.
    float sunDiscScale = 4.0f;
    float sunColor[3] = { 1.0f, 0.933f, 0.749f };
    float sunDiscSize = 1.0f;

    // Procedural sky: time of day, atmosphere, moon and night starfield.
    bool timeOfDayEnable = false;           // rt_sky_time_enable
    float timeOfDay = 14.0f;                // rt_sky_time (0..24 h)
    float timeOfDaySpeed = 0.0f;            // rt_sky_time_speed (hours per real minute)
    float skyLatitude = 35.0f;              // rt_sky_latitude (-80..80 deg)
    float skyAzimuth = 0.0f;                // rt_sky_azimuth (-180..180 deg)
    float atmosphereDensity = 1.0f;         // rt_sky_atmosphere_density (0..4)
    float atmosphereMie = 1.0f;             // rt_sky_mie (0..4)
    float atmosphereOzone = 1.0f;           // rt_sky_ozone (0..4)
    bool starsEnabled = true;               // rt_sky_stars_enable
    float starDensity = 1.0f;               // rt_sky_stars_density (0..4)
    float starIntensity = 1.0f;             // rt_sky_stars (0..5)
    float moonIntensity = 1.0f;             // rt_sky_moon (0..4)
    float moonColor[3] = { 190.0f / 255.0f, 210.0f / 255.0f, 1.0f }; // rt_sky_moon_color
    float moonSize = 1.0f;                  // rt_sky_moon_size (0..10)
    float moonPhase = 0.85f;                // rt_sky_moon_phase (0..1, <0 auto)

    // Phase 2: high-altitude cirrus, cosmic backdrop & analytic 4K planets.
    bool cirrusEnabled = false;             // rt_sky_cirrus
    float cirrusCoverage = 0.45f;           // rt_sky_cirrus_coverage (0..0.99)
    float cirrusDensity = 0.55f;            // rt_sky_cirrus_density (0..4)
    float cirrusHeight = 280000.0f;         // rt_sky_cirrus_height (world units)
    float cirrusSpeed = 0.6f;               // rt_sky_cirrus_speed (0..8)

    int32_t cosmicPreset = 0;               // rt_sky_cosmic_preset (0=Custom, 1..5)
    int32_t cosmicStyle = 0;                // rt_sky_cosmic_style (0..4)
    float cosmicIntensity = 1.0f;           // rt_sky_cosmic_intensity (0..4)
    float cosmicSeed = 1.0f;                // rt_sky_cosmic_seed (0..100)
    float cosmicScale = 1.0f;               // rt_sky_cosmic_scale (0.15..4)
    float cosmicColor1[3] = { 46.0f / 255.0f, 199.0f / 255.0f, 242.0f / 255.0f }; // rt_sky_cosmic_color1
    float cosmicColor2[3] = { 235.0f / 255.0f, 61.0f / 255.0f, 148.0f / 255.0f }; // rt_sky_cosmic_color2
    float spaceFactor = 0.0f;               // rt_sky_space_factor (0..1)

    bool planetEnabled = false;             // rt_sky_planet
    int32_t planetType = 1;                 // rt_sky_planet_type (0..2)
    float planetSize = 1.0f;                // rt_sky_planet_size (0.2..3)
    float planetPitch = -44.0f;             // rt_sky_planet_pitch (-89..89 deg)
    float planetYaw = 116.0f;               // rt_sky_planet_yaw (0..360 deg)
    bool planetRings = true;                // rt_sky_planet_rings
    float planetRingTilt = 24.0f;           // rt_sky_planet_ring_tilt (0..85 deg)

    // God rays
    bool godRays = true;
    float godRaysIntensity = 1.0f;
    int32_t godRaysQuality = 2;
    // How bright a sky area must be for the rays to come from it instead of the
    // centre of everything above the threshold. The search walks the classic sky
    // texture, which a standalone editor has none of, so the value is authored
    // and saved for the game rather than changing this preview.
    float godRaysSkyThreshold = 0.75f;

    // Volumetric fog. The ambient is not the sky tint: gl_vidsdl.c scales skyflatcolor,
    // the sky texture's own average, so `volumeAmbient` alone would make the fog the
    // colour of rt_sky_color -- pure blue for a Quake sky, and a world lit through that
    // fog loses every red channel it has.
    int32_t volumeType = 2;
    float volumeScatter = 0.3f;
    float volumeAmbient = 2.0f;
    float volumeFar = 1000.0f;
    float volumeLightIntensity = 250.0f;
    float volumeAsymmetry = 0.0f;

    // Tonemap
    float tonemapWhite = QR_DEFAULT_TONEMAP_WHITE_POINT;
    float tonemapChroma = QR_DEFAULT_TONEMAP_CHROMA;
    float tonemapDesat = QR_DEFAULT_TONEMAP_DESAT;
    float tonemapMaxLog = 0.0f;
    float tonemapMinLog = -8.0f;
    int32_t tonemapType = int32_t(QR_DEFAULT_TONEMAP_MODE);
    bool autoExposure = true;               // rt_auto_exposure
    float exposureBias = QR_DEFAULT_EXPOSURE_BIAS; // rt_exposure_bias
    int32_t hdrDisplayMode = int32_t(QR_HDR_DISPLAY_MODE_OFF); // rt_hdr_mode (0=Off, 1=HDR10 PQ, 2=scRGB, 3=Auto)
    float hdrPeakNits = QR_DEFAULT_HDR_PEAK_NITS;              // rt_hdr_peak_nits
    float hdrPaperWhiteNits = QR_DEFAULT_HDR_PAPER_WHITE;      // rt_hdr_paper_white
    bool hdrDisplaySupported = false;       // transient runtime status
    bool hdrDisplayActive = false;          // transient runtime status
    int32_t hdrDisplayActiveMode = 0;       // transient runtime status

    // Water / Acid: how every `water` and `acid` surface of the scene looks. The game's
    // editor keeps these in the System tab rather than on a surface, because they are
    // one look for the whole level. The speeds and the scale are stated in metres, as
    // their cvars are, and BuildEditorFrameParams turns them into the scene units the
    // frame block carries.
    float waterSpeed = 0.4f;
    float waterNormalStrength = 1.0f;
    float waterNormalSharpness = 5.0f;
    float waterScale = 1.0f;
    float waterColor[3] = { 171.0f / 255.0f, 193.0f / 255.0f, 210.0f / 255.0f };
    float acidColor[3] = { 122.0f / 255.0f, 143.0f / 255.0f, 21.0f / 255.0f };
    bool causticsEnabled = true;
    float causticsIntensity = 1.0f;
    float causticsReflectedIntensity = 1.0f;
    float causticsScale = 1.0f;
    float causticsDispersion = 1.0f;
    float causticsMaxDistance = 12.0f;

    // Materials. gl_vidsdl.c fills QrDrawFrameTexturesParams from these cvars, and the panel
    // authors none of them, so the value is read from the game config and only falls back to
    // the cvar's own default. `emissionMapBoost` is the one that changes a level's brightness
    // most: the game multiplies rt_emis_mapboost by rt_emis_light_intensity and shades every
    // emissive texel with it.
    float normalMapStrength = 1.0f;      // rt_normalmap_stren
    float emissionMapBoost = 30.0f;      // rt_emis_mapboost
    float emissionLightIntensity = 1.0f; // rt_emis_light_intensity
    float emissionMaxScreenColor = 4.0f; // rt_emis_maxscrcolor
    float emissionSharpMask = 1.0f;      // rt_emis_sharpmask
    float talSelfLitOffset = 6.0f;       // rt_tal_selflit
    float minRoughness = 0.02f;          // rt_roughmin

    // Bloom. gl_vidsdl.c feeds two independent bloom stages: the emission multiplier the SDK
    // bloom pass reads, and the screen-space post-effect bloom. rt_bloom_emis_mult is the first
    // one; rt_bloom_intensity and its companions are the second. The SDK pass is handed a
    // strength of zero because the game does the same -- its halos come from the post effect --
    // and a host that leaves QrDrawFrameInfo::pBloomParams null instead gets the SDK's default
    // strength of one with an emission multiplier of 64, which blooms the whole frame.
    bool bloomEnabled = QR_DEFAULT_BLOOM != 0.0f;              // rt_bloom
    float bloomEmissionMultiplier = 50.0f;                     // rt_bloom_emis_mult
    float bloomIntensity = QR_DEFAULT_BLOOM_INTENSITY;         // rt_bloom_intensity, post effect
    float bloomThreshold = 1.15f;                              // rt_bloom_threshold
    float bloomKnee = 0.70f;                                   // rt_bloom_knee
    float bloomScatter = 0.84f;                                // rt_bloom_scatter
    float bloomRadius = 0.085f;                                // rt_bloom_radius
    int32_t bloomQuality = int32_t(QR_DEFAULT_BLOOM_QUALITY);  // rt_bloom_quality

    // Screen post effects. gl_vidsdl.c builds these from rt_vignette, rt_filmgrain,
    // rt_sharpen_strength, rt_local_exposure, distortion, motion blur, color
    // grading and chromatic aberration on every frame.
    float vignetteIntensity = QR_DEFAULT_VIGNETTE;             // rt_vignette
    float vignetteStart = 0.45f;                               // rt_vignette_start
    float vignetteEnd = 1.0f;                                  // rt_vignette_end
    float vignetteRoundness = 0.35f;                           // rt_vignette_roundness
    float filmGrainIntensity = QR_DEFAULT_FILMGRAIN;           // rt_filmgrain
    float filmGrainSize = 1.0f;                                // rt_filmgrain_size
    float sharpenStrength = QR_DEFAULT_SHARPEN_STRENGTH;       // rt_sharpen_strength
    float localExposure = QR_DEFAULT_LOCAL_EXPOSURE;           // rt_local_exposure
    float chromaticAberration = QR_DEFAULT_CHROMATIC_ABERRATION; // rt_chromatic_aberration

    // Screen Distortion (heat haze / shockwaves / vortex)
    bool distortionEnabled = QR_DEFAULT_DISTORTION != 0.0f;        // rt_distortion
    float heatHazeScale = 1.0f;             // rt_distortion_heathaze
    float shockwaveScale = 1.0f;            // rt_distortion_shockwave
    float vortexScale = 1.0f;               // rt_distortion_vortex
    float distortionChromatic = 1.0f;       // rt_distortion_chromatic
    float distortionMaxOffset = 48.0f;      // rt_distortion_max_offset
    int32_t distortionQuality = 1;          // rt_distortion_quality

    // Per-Object Motion Blur
    bool motionBlurEnabled = QR_DEFAULT_MOTIONBLUR != 0.0f;        // rt_motionblur
    float motionBlurIntensity = QR_DEFAULT_MOTIONBLUR_INTENSITY;   // rt_motionblur_intensity
    float motionBlurCameraScale = 0.0f;     // rt_motionblur_camera_scale
    float motionBlurMaxRadius = 24.0f;      // rt_motionblur_max_radius
    int32_t motionBlurSamples = 8;          // rt_motionblur_samples
    bool motionBlurWeapon = false;          // rt_motionblur_weapon

    // Screen Water Droplets (post-submersion emergence)
    bool waterDropsEnabled = QR_DEFAULT_WATERDROPS != 0.0f;        // rt_waterdrops
    float waterDropsIntensity = QR_DEFAULT_WATERDROPS_INTENSITY;   // rt_waterdrops_intensity
    float waterDropsDuration = 4.5f;        // rt_waterdrops_duration
    float waterDropsDensity = 1.0f;         // rt_waterdrops_density

    // Underwater Atmosphere (murk, suspended particles, depth blur)
    bool underwaterEnabled = QR_DEFAULT_UNDERWATER != 0.0f;                        // rt_underwater
    float underwaterMurkIntensity = QR_DEFAULT_UNDERWATER_MURK_INTENSITY;        // rt_underwater_murk
    float underwaterMurkDensity = QR_DEFAULT_UNDERWATER_MURK_DENSITY;            // rt_underwater_murk_density
    float underwaterMurkSoftness = QR_DEFAULT_UNDERWATER_MURK_SOFTNESS;          // rt_underwater_murk_softness
    float underwaterBlurStrength = QR_DEFAULT_UNDERWATER_BLUR_STRENGTH;          // rt_underwater_blur
    float underwaterParticleIntensity = QR_DEFAULT_UNDERWATER_PARTICLE_INTENSITY; // rt_underwater_particles
    float underwaterParticleDensity = QR_DEFAULT_UNDERWATER_PARTICLE_DENSITY;    // rt_underwater_particles_density

    // Filmic Color Grading
    bool colorGradingEnabled = false;           // rt_color_grading
    float gradeTemperature = 0.0f;              // rt_grade_temperature
    float gradeTint = 0.0f;                     // rt_grade_tint
    float gradeContrast = 1.0f;                 // rt_grade_contrast
    float gradeContrastPivot = 0.18f;           // rt_grade_contrast_pivot
    float gradeSaturation = 1.0f;               // rt_grade_saturation
    float gradeVibrance = 0.0f;                 // rt_grade_vibrance
    float gradeLift[3] = { 0.0f, 0.0f, 0.0f };  // rt_grade_lift
    float gradeGamma[3] = { 1.0f, 1.0f, 1.0f }; // rt_grade_gamma
    float gradeGain[3] = { 1.0f, 1.0f, 1.0f };  // rt_grade_gain

    // The field of view. The game adapts its 4:3 `fov` to the window and derives the
    // vertical field from that, so fov 90 with fov_adapt 1 is a 73.7 degree vertical
    // field whatever the aspect -- the renderer's own 60 degree default frames a level
    // through a lens the game never uses.
    float fovDegrees = 90.0f;          // fov
    bool fovAdapt = true;              // fov_adapt

    // Illumination. gl_vidsdl.c hands the SDK a QrDrawFrameIlluminationParams block every
    // frame, and a host that leaves the pointer null does not get these cvars ignored but
    // replaced: VulkanDevice.cpp:575 fills a fixed fallback instead, whose gradient cell is
    // one scene unit where the game asks for two metres -- eighty of them -- and whose
    // sensitivity gradients are the renderer's own rather than the level's. The defaults
    // below are the values the game ships in id1/config.cfg, so a preview of a level with
    // no config file is still the estimator the game would run on it.
    float denoiser = 1.0f;              // rt_denoiser
    float restir = 1.0f;                // rt_restir
    bool restirAdaptive = true;         // rt_restir_adaptive
    float restirCandidates = 8.0f;      // rt_restir_candidates
    bool lightGrid = true;              // rt_light_grid
    bool restirGi = false;              // rt_restir_gi
    bool lightVolume = true;            // rt_light_volume
    float lightVolumeWeight = 0.25f;    // rt_light_volume_weight
    int32_t lightVolumeRays = 16;       // rt_light_volume_rays
    bool radianceCache = true;          // rt_radiance_cache
    bool radianceCacheSplit = true;     // rt_radiance_cache_split
    float radianceCacheCellSize = 10.0f;    // rt_radiance_cache_cell_size (Quake units)
    float radianceCacheLodDistance = 1024.0f; // rt_radiance_cache_lod_distance (Quake units)
    float radianceCacheAge = 30.0f;     // rt_radiance_cache_age
    bool transparencyFroxel = true;     // rt_transparency_froxel
    int32_t transparencyFroxelQuality = 1; // rt_transparency_froxel_quality (0..2)
    float transparencyFroxelBlend = 1.0f; // rt_transparency_froxel_blend
    bool finalGather = true;            // rt_final_gather
    int32_t finalGatherQuality = 0;     // rt_final_gather_quality (0=1/2, 1=1/4)
    bool ssdo = true;                   // rt_ssdo
    float ssdoStrength = 1.0f;          // rt_ssdo_strength
    float ssdoRadius = 18.0f;           // rt_ssdo_radius (Quake units, 40 u = 1 m)
    bool asyncCompute = true;           // rt_async_compute
    float giLevel = 2.0f;               // rt_gi_level
    float neeSamples = 2.0f;            // rt_nee_samples
    bool emissiveNee = false;           // rt_emissive_nee
    uint32_t shadowRays = 2;            // rt_shadowrays
    float sensitivityDirect = 0.4f;     // rt_sensit_dir
    float sensitivityIndirect = 0.06f;  // rt_sensit_indir
    float sensitivitySpecular = 0.03f;  // rt_sensit_spec
    // gl_vidsdl.c states METRIC_TO_QUAKEUNIT(2.0f); the editor's scene unit is the Quake
    // unit -- kEditorUnitsPerMeter is 40 and QUAKEUNIT_IN_METERS is 0.025 -- so the same
    // two metres are eighty scene units here.
    float gradientCellMeters = 2.0f;
    float sunBounceRange = 2000.0f;     // rt_sky_sun_bounce_range
    float sunBounceScale = 1.0f;        // rt_sky_sun_bounce_scale
    float noTextures = 0.0f;            // rt_no_textures: 1 shades every surface with a flat albedo
    float antifirefly = 1.0f;           // rt_antifirefly, which the game passes outside the block
    int32_t q2DepthGrad = 1;            // rt_q2_depthgrad
    bool reflRefrEarlyOut = true;       // rt_reflrefr_earlyout
    float renderScale = 100.0f;         // rt_renderscale (<= 0 means 100%)
    int32_t upscaleFsr31 = 0;           // rt_upscale_fsr31 (0=off, 1..6=quality)
    int32_t upscaleFsr4 = 0;            // rt_upscale_fsr4 (0=off, 1..6=quality ML 4.x)
    int32_t frameGenMode = 0;           // rt_framegen (0=off, 1=FSR4, 2=FSR3)
    bool frameGenAsync = false;         // rt_framegen_async
    int32_t upscaleDlss = 0;            // rt_upscale_dlss
    int32_t sharpenMode = int32_t(QR_DEFAULT_SHARPEN); // rt_sharpen

    // Camera / mouse-look matching Quake's sensitivity, m_yaw and m_pitch.
    float mouseSensitivity = 3.0f;
    float mouseYaw = 0.022f;
    float mousePitch = 0.022f;

    // Level fog: a density of 0 draws none, which is what a map without a `fog`
    // key gets. The colour starts white because that is the engine's own default
    // for a level whose file carries no `color:` key, so the preview of such a
    // level is the fog the game shows rather than a black one.
    bool fogEnabled = false;
    float fogColor[3] = { 1.0f, 1.0f, 1.0f };
    float fogDensity = 0.0f;
    float fogSkyBlend = 0.0f;

    // Global light multiplier and volumetric light shafts.
    float globalLightMult = 10.0f;         // rt_globallight_mult
    bool lightShafts = true;               // rt_light_shafts
    float lightShaftsIntensity = 1.0f;     // rt_light_shafts_intensity
    int32_t lightShaftsResolution = 1;     // rt_light_shafts_resolution
    float lightShaftsDensity = 0.002f;     // rt_light_shafts_density (1/Quake unit; converted to 1/m in EditorSpatial.cpp)
    float lightShaftsAlbedo = 1.0f;        // rt_light_shafts_albedo
    float lightShaftsLocalFogScale = 1.0f; // rt_light_shafts_local_fog
    float lightShaftsEmissive[3] = { 0.0f, 0.0f, 0.0f }; // rt_light_shafts_emissive_r/g/b
    bool lightShaftsTemporal = true;       // rt_light_shafts_temporal
    bool lightShaftsSun = false;           // rt_light_shafts_sun
    int32_t lightShaftsDebug = 0;          // rt_light_shafts_debug
    int32_t lightShaftsRayBudget = 1048576; // rt_light_shafts_rays

    // System / DTAL (Direct Triangular Area Lights) cvars matching qr_editor.c.
    bool pauseWorld = false;
    bool dtalProxy = false;                // rt_dtal_proxy
    float dtalClearance = 1.0f;            // rt_dtal_clearance
    int32_t dtalMaxPolys = 64;             // rt_dtal_maxpolys
    float dtalMinArea = 0.0f;              // rt_dtal_minarea
    float dtalProxyMinArea = 0.0f;         // rt_dtal_proxy_minarea
    float dtalProxyModelMinArea = 0.0f;    // rt_dtal_proxy_model_minarea
    int32_t dtalGroups = 0;                // rt_dtal_groups
    float dtalSpacing = 128.0f;            // rt_dtal_spacing
    int32_t dtalMaxGroups = 2048;          // rt_dtal_maxgroups
    int32_t levelLightMaxPolys = 2;        // rt_level_light_maxpolys
    int32_t dtalDebug = 0;                 // rt_dtal_debug
    float dtalModelMinArea = 0.0f;         // rt_dtal_model_minarea
    int32_t dtalModelMaxPolys = 8;         // rt_dtal_model_maxpolys
    int32_t dtalModelBudget = 512;         // rt_dtal_model_budget

    // Stencil-based GPU surface subdivision (explicit upload flags only).
    bool subdEnabled = true;               // rt_subd
    int32_t subdScheme = 0;                // rt_subd_scheme (0=Loop, 1=Catmull-Clark)
    int32_t subdLevel = 2;                 // rt_subd_level (0..2)
    float subdCreaseAngle = 45.0f;         // rt_subd_crease_angle (0..180 deg)
    float subdPhong = 0.25f;               // rt_subd_phong (0..1)
    bool subdBakedNormals = false;         // rt_subd_baked_normals
    float subdLodNear = 8.0f;              // rt_subd_lod_near (meters)
    float subdLodFar = 22.0f;              // rt_subd_lod_far (meters)

    bool operator==(const EditorRenderSettings &) const = default;
};

// Unified global multiplier applied equally to all local light sources (map entity lights,
// custom lights, emitter overrides, and DTAL area lights). Equals 1.0 at defaults
// (rt_globallight_mult = 10, rt_brightness = 1).
inline float ComputeEditorGlobalLightScale(const EditorRenderSettings &settings)
{
    return std::max(0.0f, settings.globalLightMult) * 0.1f *
           std::max(0.0f, settings.brightness);
}

// The sun the editor draws: the directional light, the disc and the shafts are one
// sun, and the level's `sky:` block owns two of its keys, so the state lives
// beside the settings rather than inside them.
struct EditorSunState
{
    // rt_physical_sun: the game uploads no sun light while the cvar is off, and
    // without it there is nothing for the shafts to scatter.
    bool enabled = false;
    // The directional light's radiance before its colour: rt_sky_sun times the
    // fixup the game applies, so the default cvar value of 1 is
    // kEditorSkySunRadiance.
    float radiance = 16.0f;
    // rt_sky_sun_pitch and rt_sky_sun_yaw, which state the direction towards the
    // sun the way Quake's AngleVectors does: the game reads -forward as that
    // direction, so a pitch of 140 is a sun 40 degrees above the horizon and a
    // pitch of 40 would be the same sun behind the viewer. The values are kept in
    // the game's own words rather than as elevation and azimuth so a block the
    // panel captured reads back unchanged.
    float pitch = 140.0f;
    float yaw = 120.0f;
    // Not a cvar: RT_UploadSunLight uploads every sun with this angular size, so
    // the editor's own light has to be the same disc to shade the same way. The
    // size the sky shader paints is rt_sky_sun_size, which is EditorRenderSettings'
    // sunDiscSize because the block owns it.
    float angularDiameter = 0.05f;

    bool operator==(const EditorSunState &) const = default;
};

// The radiance one unit of `rt_sky_sun` is worth, matching RT_FIXUP_LIGHT_INTENSITY
// followed by RT_SUN_LIGHT_INTENSITY_SCALE: rt_globallight_mult (10) times the
// Quake-to-meter area fix (1600) times 0.001.
inline constexpr float kEditorSkySunRadiance = 16.0f;

// The parameter blocks a frame built from EditorRenderSettings carries. Kept
// together so the pointers handed to QrDrawFrameInfo stay valid for the whole call.
struct EditorFrameParams
{
    QrDrawFrameSkyParams sky = {};
    QrDrawFrameTonemappingParams tonemap = {};
    QrDrawFrameVolumetricParams volume = {};
    QrDrawFrameLevelFogParams fog = {};
    QrDrawFrameReflectRefractParams reflectRefract = {};
    QrDrawFrameTexturesParams textures = {};
    QrDrawFrameIlluminationParams illumination = {};
    // The resolution block is the one the host owns rather than the scene: its custom size
    // is the window's, which only the caller knows, so Frame() fills it each frame.
    QrDrawFrameRenderResolutionParams resolution = {};
    // QrDrawFrameInfo::forceAntiFirefly sits outside the illumination block, so it is carried
    // beside it rather than inside the record the SDK reads.
    QrBool32 antifirefly = 0;
    QrBool32 disableEyeAdaptation = 0;
    QrDrawFrameBloomParams bloom = {};
    QrPostEffectsBloomParams bloomEffect = {};
    QrPostEffectChromaticAberration chromaticAberration = {};
    QrPostEffectsVignetteParams vignette = {};
    QrPostEffectsFilmGrainParams filmGrain = {};
    QrPostEffectsSharpenParams sharpen = {};
    QrPostEffectsColorGradingParams colorGrading = {};
    QrPostEffectsDistortionParams distortion = {};
    QrPostEffectsMotionBlurParams motionBlur = {};
    QrPostEffectsWaterDropsParams waterDrops = {};
    QrPostEffectsUnderwaterParams underwater = {};
    // Points at the blocks above, so they stay inside this record: the pointers are
    // re-established by the caller right before the draw, because a copy of this struct
    // would otherwise leave them pointing at the copy's source.
    QrDrawFramePostEffectsParams postEffects = {};
};

// Fills `out` from `settings`, deriving the values the SDK expects rather than
// passing the sliders straight through.
//
// `sunDirection` points towards the sun in scene units and drives the shafts, and
// `sunIntensity` is the directional light that sun already uploads; the volumetric
// scattering is that same sun, so the two stay in step when it moves or goes dark.
//
// `skyFlatColor` is the level's skyflatcolor (EditorScene::skyFlatColor), the average of
// the sky texture's opaque pixels: the game scales that by rt_volume_ambient to get the
// fog's ambient, and a scene without a sky texture -- or a null pointer -- falls back to
// the authored sky colour, which is the only colour such a scene has to stand for its sky.
void BuildEditorFrameParams(const EditorRenderSettings &settings, const float sunDirection[3],
                            const float moonDirection[3], float celestialRotationRad,
                            float sunIntensity, const float viewerPosition[3],
                            const float *skyFlatColor, EditorFrameParams &out);

// Computes celestial sun/moon unit directions (pointing toward the bodies) and diurnal rotation
// from time-of-day settings or manual pitch/yaw.
void ComputeEditorCelestialFrame(const EditorRenderSettings &settings, const EditorSunState &sun,
                                 double elapsedSeconds, float outSunDir[3], float outMoonDir[3],
                                 float &outCelestialRotationRad);

// Evaluates ground-level atmospheric transmittance for directional world sun lighting.
void EvalEditorSunGroundTransmittance(const EditorRenderSettings &settings,
                                      const float sunDirection[3], float outTrans[3]);

// The vertical field of view the game draws `settings` at in a window of this size, ported
// from AdaptFovx and CalcFovy (Quake/gl_screen.c). The game states a 4:3 horizontal `fov`,
// widens it to the window while fov_adapt is on and derives the vertical field from the
// result, so fov 90 is a 73.7 degree vertical field whatever the aspect -- not the 60 the
// renderer's own constant names. A window with no size yet falls back to 4:3.
float EditorFovYRadians(const EditorRenderSettings &settings, float width, float height);

// Computes sun pitch/yaw matching RT_UpdateSunEditor from a unit view/ray direction towards the sun.
void ApplySunDirectionFromRay(const float direction[3], EditorSunState &sun);

// Parses and applies one `sky:` key or global `config.cfg` cvar text to `settings`/`sun`.
void ApplyEditorSkyText(const std::string &name, const std::string &text,
                        EditorRenderSettings &settings, EditorSunState &sun);
void ApplyEditorSkyScope(const EditorLevelSky &sky, bool onlySet,
                         EditorRenderSettings &settings, EditorSunState &sun);
bool ApplyEditorGlobalSettingText(const std::string &name, const std::string &text,
                                  EditorRenderSettings &settings, EditorSunState &sun);
int ApplyEditorConfigText(const std::string &text, EditorRenderSettings &settings,
                          EditorSunState &sun);

// Unit direction vector pointing towards the authored sun from `sun.pitch`/`sun.yaw`.
void EditorSunDirectionToSun(const EditorSunState &sun, float outDir[3]);

// Evaluates Quake's 12 standard light style strings (0..11) at `timeSeconds` (10 Hz).
float EvaluateEditorLightStyle(int32_t styleIndex, double timeSeconds);

// Copies one built-in cosmic preset (`1..5`) into Custom settings fields and resets `cosmicPreset` to 0.
void ApplyEditorCosmicPresetToCustom(int32_t presetIndex, EditorRenderSettings &settings);

// Scoped resets for the split Light Editor tabs: each copies only the fields authored on its tab.
void ResetEditorGlobalLightingSettings(EditorRenderSettings &dst, const EditorRenderSettings &src);
void ResetEditorSkySunSettings(EditorRenderSettings &dst, const EditorRenderSettings &src,
                               EditorSunState &dstSun, const EditorSunState &srcSun);
void ResetEditorCloudsFogSettings(EditorRenderSettings &dst, const EditorRenderSettings &src);
void ResetEditorLiquidsSettings(EditorRenderSettings &dst, const EditorRenderSettings &src);

// Builds a non-colliding screenshot output PNG path under `<mod-or-session-dir>/screenshots/`.
std::string BuildEditorScreenshotOutputPath(const std::string &materialsPath,
                                            const std::string &gamePath,
                                            const std::string &levelName,
                                            const std::string &timestampTag);
