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

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <qray/qray.h>

#include "EditorMaterial.h"

class EditorAssetSource;
struct EditorScene;
struct EditorLight;

enum class EditorParticlePreset : uint32_t
{
    Custom = 0,
    ExplosionSparks,
    MetalStrikeSparks,
    LightningConcreteHit,
    FireEmbers,
    WindDust,
    QuakeRetroShotgun,
    QuakeRetroBlood,
    ElectricShortCircuit,
    WaterSplash,
    AcidSplash,
    LavaSplash,
    WeatherRain,
    WaterDrip,
    VolumetricSmoke,
    UnderwaterBubbles,
    Count,
};

struct EditorParticleEmitterDef
{
    std::string name = "emitter";
    bool enabled = true;
    EditorParticlePreset preset = EditorParticlePreset::FireEmbers;
    float origin[3] = {};
    float direction[3] = { 0.0f, 0.0f, 1.0f };
    float coneHalfAngleDeg = 35.0f;
    float spawnRate = 45.0f;
    uint32_t burstCount = 32u;
    float originJitterUnits = 4.0f;
    float spawnBoxHalfExtents[3] = { 0.0f, 0.0f, 0.0f };
    float speedMinUnits = 80.0f;
    float speedMaxUnits = 200.0f;
    float sizeStartMinUnits = 2.0f;
    float sizeStartMaxUnits = 4.0f;
    float sizeEndScale = 0.2f;
    float velocityStretch = 0.025f;
    float lifetimeMin = 1.0f;
    float lifetimeMax = 2.2f;
    float gravityScale = 0.25f;
    float drag = 0.6f;
    float restitution = 0.5f;
    float friction = 0.25f;
    float colorStart[4] = { 1.0f, 0.62f, 0.18f, 1.0f };
    float colorEnd[4] = { 1.0f, 0.16f, 0.02f, 0.0f };
    float emission = 8.0f;
    float spinSpeed = 2.5f;
    QrGpuParticleRenderMode renderMode = QR_GPU_PARTICLE_RENDER_SPARK;
    bool collideWorld = true;
    bool restOnFloor = false;
    bool affectedByVectorFields = true;
    bool selfLit = true;
    bool additiveBlend = true;
    bool affectedByMedia = true;
    bool extinguishInLiquid = false;
    bool popOnLiquidExit = false;
    bool floatOnSurface = false;
    bool noFloorRestInLiquid = false;
    bool killOnCollision = false;
    bool killOnLiquidEntry = false;
    bool shatterOnCollision = false;
    bool softDepthFade = false;
    float buoyancy = 0.0f;
    float mediumDragScale = 1.0f;
    float quenchRate = 0.0f;
    float hazardDecayRate = 0.0f;
    float entrySpeedRetention = 0.35f;
    float mediumTurbulenceScale = 0.0f;
    std::string textureName;
    uint32_t cluster = 0u;
    bool lightStyleAuto = false;
    int32_t lightStyleIndex = 0;
    QrParticleLightStyleMode lightStyleMode = QR_PARTICLE_LIGHT_STYLE_NONE;
    float lightStyleThreshold = 0.18f;
    float lightStyleCooldown = 0.08f;
    bool leaveStain = false;
    QrSurfaceStainKind stainKind = QR_SURFACE_STAIN_NONE;
    float stainRadiusUnits = 0.0f;
    float stainOpacity = 0.0f;
    float stainWetness = 0.0f;
    float stainHeat = 0.0f;
    float stainColor[3] = { 0.0f, 0.0f, 0.0f };

    // Global preset reference and map marker/event binding fields.
    std::string presetRef;
    std::string eventName;
    std::string targetEntity;
    std::string targetClass;
    int32_t triggerMode = 0; // 0 = continuous, 1 = on event
    bool replaceGlobal = false;

    bool operator==(const EditorParticleEmitterDef &) const = default;
};

// A globally named effect preset saved in qray.effects.yaml. The editor authors it
// from any emitter, and gameplay events / level markers reference it by name.
struct EditorEffectPresetDef
{
    std::string name = "preset";
    bool enabled = true;
    EditorParticleEmitterDef emitter;

    bool operator==(const EditorEffectPresetDef &) const = default;
};

// Event -> preset binding, used both globally (qray.effects.yaml event_bindings)
// and per level (qray.lights.yaml <level>: effect_bindings).
struct EditorEffectBindingDef
{
    std::string event;          // empty or "*" matches any event
    std::string asset;          // optional asset / decl / material filter
    std::string targetEntity;   // optional entity name filter
    std::string targetClass;    // optional entity/weapon class filter
    std::string preset;
    float scale = 1.0f;
    float offset[3] = { 0.0f, 0.0f, 0.0f };
    bool replaceGlobal = false;

    bool operator==(const EditorEffectBindingDef &) const = default;
};

struct EditorVectorFieldDef
{
    std::string name = "field";
    bool enabled = true;
    QrVectorFieldKind kind = QR_VECTOR_FIELD_KIND_CURL_NOISE;
    std::string fgaPath;
    float center[3] = {};
    float halfExtents[3] = { 160.0f, 160.0f, 160.0f };
    float anglesDeg[3] = {};
    float axis[3] = { 0.0f, 0.0f, 1.0f };
    float intensityUnits = 240.0f;
    float maxSpeedUnits = 320.0f;
    float tightness = 0.12f;
    float edgeFalloff = 0.20f;
    float curlFrequencyPerUnit = 0.025f;
    float curlScrollUnitsPerSec = 40.0f;

    bool operator==(const EditorVectorFieldDef &) const = default;
};

struct EditorFgaGrid
{
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t depth = 0u;
    float boundsMin[3] = {};
    float boundsMax[3] = {};
    std::vector<float> vectorsXYZ;
};

const char *EditorParticlePresetLabel(EditorParticlePreset preset);
const char *EditorParticleRenderModeLabel(QrGpuParticleRenderMode mode);
const char *EditorParticleLightStyleModeLabel(QrParticleLightStyleMode mode);
const char *EditorSurfaceStainKindLabel(QrSurfaceStainKind kind);
const char *EditorVectorFieldKindLabel(QrVectorFieldKind kind);

uint32_t ResolveEditorEmitterLightStyle(const EditorParticleEmitterDef &def,
                                        const EditorScene &scene,
                                        const std::vector<EditorLight> &customLights,
                                        float maxSearchUnits = 256.0f,
                                        float *outDistanceUnits = nullptr);

void ApplyEditorParticlePreset(EditorParticlePreset preset, EditorParticleEmitterDef &ioDef);

QrParticleBurstInfo BuildEditorBurstQuakeUnits(const EditorParticleEmitterDef &def,
                                               QrMaterial material = QR_NO_MATERIAL);

struct EditorLiquidSplashParams
{
    EditorParticleMediumType liquid = EditorParticleMediumType::Water;
    float origin[3] = {};
    float normal[3] = { 0.0f, 0.0f, 1.0f };
    uint32_t cluster = 0u;
    float sizeScale = 1.0f;
    float impactEnergy = 1.0f;
    float emissionScale = 1.0f;
    const float *waterColor = nullptr;
    const float *acidColor = nullptr;
};

void BuildEditorPresetBurstsQuakeUnits(EditorParticlePreset preset, const float origin[3],
                                       const float normal[3], uint32_t cluster, float scale,
                                       std::vector<QrParticleBurstInfo> &outBursts,
                                       float emissionScale = 1.0f);

void BuildEditorLiquidSplashBurstsQuakeUnits(const EditorLiquidSplashParams &params,
                                             std::vector<QrParticleBurstInfo> &outBursts);

QrVectorFieldVolume BuildEditorVectorFieldVolumeQuakeUnits(const EditorVectorFieldDef &def,
                                                           QrVectorField fieldHandle);

void ComputeEditorVectorFieldBoxCorners(const EditorVectorFieldDef &def, float outCorners[8][3]);
void ComputeEditorVectorFieldFlowAxis(const EditorVectorFieldDef &def, float outWorldAxis[3]);
void BuildEditorEulerRotation3x3(const float anglesDeg[3], float outRot[3][3]);
void ExtractEditorEulerAnglesDeg3x3(const float rot[3][3], float outAnglesDeg[3]);
void RotateEditorVectorAroundAxis(const float vec[3], const float unitAxis[3],
                                  float angleDegrees, float outVec[3]);
void RotateEditorEulerAnglesAroundAxis(const float startAnglesDeg[3], const float unitAxis[3],
                                       float angleDegrees, float outAnglesDeg[3]);

bool ParseEditorFgaMemory(std::string_view text, EditorFgaGrid &outGrid, std::string &error);
bool LoadEditorFgaFile(const std::string &path, const EditorAssetSource *assets,
                       EditorFgaGrid &outGrid, std::string &error);

void ReadEditorLevelParticlesYaml(std::string_view yamlText, const std::string &levelKey,
                                  std::vector<EditorParticleEmitterDef> &outEmitters,
                                  std::vector<EditorVectorFieldDef> &outFields);

std::string RenderEditorLevelParticlesYaml(const std::vector<EditorParticleEmitterDef> &emitters,
                                           const std::vector<EditorVectorFieldDef> &fields);

void MergeEditorLevelParticlesYaml(std::string &ioYamlText, const std::string &levelKey,
                                   const std::vector<EditorParticleEmitterDef> &emitters,
                                   const std::vector<EditorVectorFieldDef> &fields);

void ReadEditorLevelEffectBindingsYaml(std::string_view yamlText, const std::string &levelKey,
                                       std::vector<EditorEffectBindingDef> &outBindings);
std::string RenderEditorLevelEffectBindingsYaml(const std::vector<EditorEffectBindingDef> &bindings);
void MergeEditorLevelEffectBindingsYaml(std::string &ioYamlText, const std::string &levelKey,
                                        const std::vector<EditorEffectBindingDef> &bindings);

void ReadEditorGlobalEffectsYaml(std::string_view yamlText,
                                 std::vector<EditorEffectPresetDef> &outPresets,
                                 std::vector<EditorEffectBindingDef> &outBindings);
std::string RenderEditorGlobalEffectsYaml(const std::vector<EditorEffectPresetDef> &presets,
                                          const std::vector<EditorEffectBindingDef> &bindings);
