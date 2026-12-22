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

#include <qray/qray.h>

#include "EditorParticles.h"
#include "EditorSpatial.h"
#include "RHI/RhiGpuParticlePass.h"
#include "RHI/RhiSurfaceStainPass.h"
#include "Scene.h"
#include "SpatialFrame.h"
#include "UnderwaterBubbles.h"

#include <bit>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{

void Check(bool cond, const char *msg)
{
    if (!cond)
    {
        throw std::runtime_error(msg);
    }
}

bool Near(float a, float b, float eps = 1e-4f)
{
    return std::abs(a - b) <= eps;
}

float HalfToFloat(uint16_t bits)
{
    const uint32_t exp = (bits >> 10u) & 31u;
    float value = 0.0f;
    if (exp == 0u)
    {
        value = std::ldexp(float(bits & 1023u), -24);
    }
    else if (exp == 31u)
    {
        value = std::bit_cast<float>(uint32_t(0x7F800000u | ((bits & 1023u) << 13u)));
    }
    else
    {
        value = std::ldexp(1.0f + float(bits & 1023u) / 1024.0f, int(exp) - 15);
    }
    return (bits & 0x8000u) != 0u ? -value : value;
}

void TestFgaParserAndDirectoryGuard()
{
    const char *kValidFga =
        "2,2,2,\n"
        "-100,-100,-100,\n"
        "100,100,100,\n"
        "10,20,30, 10,20,30, 10,20,30, 10,20,30,\n"
        "10,20,30, 10,20,30, 10,20,30, 10,20,30,\n";

    EditorFgaGrid grid;
    std::string error;
    Check(ParseEditorFgaMemory(kValidFga, grid, error), error.c_str());
    Check(grid.width == 2u && grid.height == 2u && grid.depth == 2u, "FGA dims mismatch");
    Check(grid.vectorsXYZ.size() == 24u, "FGA payload size mismatch");
    Check(Near(grid.vectorsXYZ[0], 10.0f) && Near(grid.vectorsXYZ[1], 20.0f) && Near(grid.vectorsXYZ[2], 30.0f),
          "FGA first vector mismatch");

    EditorFgaGrid bad;
    Check(!ParseEditorFgaMemory("0,2,2,-1,-1,-1,1,1,1", bad, error), "Expected failure for zero dim");
    Check(!ParseEditorFgaMemory("2,2,2,-1,-1,-1,1,1,1,1,2,3", bad, error), "Expected failure for short payload");
    Check(!ParseEditorFgaMemory("2,2,2,-1,-1,-1,1,1,NaN,0,0,0", bad, error), "Expected failure for NaN");

    const std::string dirPath = std::filesystem::temp_directory_path().string();
    Check(!LoadEditorFgaFile(dirPath, nullptr, bad, error), "Directory path must be cleanly rejected");

    const std::filesystem::path tmpFile =
        std::filesystem::temp_directory_path() / "quakeraysdk_test_field.fga";
    {
        std::ofstream out(tmpFile, std::ios::binary);
        out << kValidFga;
    }
    Check(LoadEditorFgaFile(tmpFile.string(), nullptr, grid, error), error.c_str());
    std::error_code ec;
    std::filesystem::remove(tmpFile, ec);
}

void TestBrickResampleAndSpatialFrame()
{
    std::vector<float> vecs(2u * 2u * 2u * 3u, 0.0f);
    for (size_t i = 0; i < 8u; i++)
    {
        vecs[i * 3u + 0u] = 4.0f;
        vecs[i * 3u + 1u] = 0.0f;
        vecs[i * 3u + 2u] = 0.0f;
    }

    const QrVectorFieldCreateInfo src = { 2u, 2u, 2u, vecs.data() };
    qray::SpatialFrame frame;
    QrSpatialConvention conv = {
        sizeof(QrSpatialConvention),
        QR_SPATIAL_CONVENTION_VERSION,
        QR_AXIS_POSITIVE_Y,
        QR_AXIS_NEGATIVE_X,
        QR_AXIS_POSITIVE_Z,
        QR_TRUE,
        0,
        {},
    };
    Check(frame.Configure(conv), "SpatialFrame::Configure failed");

    std::vector<uint16_t> brick;
    qray::RhiGpuParticlePass::ResampleVectorFieldToBrick(src, frame, brick);
    Check(brick.size() == 32u * 32u * 32u * 4u, "Brick half-float buffer size mismatch");

    // Check interior voxel and clamped 1-voxel border preserve rotated vector (4,0,0) -> (0,-4,0).
    for (const uint32_t sampleIdx : { 0u, 16u * 32u * 32u + 16u * 32u + 16u, 32u * 32u * 32u - 1u })
    {
        const float vx = HalfToFloat(brick[sampleIdx * 4u + 0u]);
        const float vy = HalfToFloat(brick[sampleIdx * 4u + 1u]);
        const float vz = HalfToFloat(brick[sampleIdx * 4u + 2u]);
        Check(Near(vx, 0.0f, 1e-2f) && Near(vy, -4.0f, 1e-2f) && Near(vz, 0.0f, 1e-2f),
              "Brick resampled vector rotation/clamping mismatch");
    }

    QrParticleBurstInfo burst = {};
    burst.origin = { { 1.0f, 2.0f, 3.0f } };
    burst.direction = { { 1.0f, 0.0f, 0.0f } };
    burst.renderMode = QR_GPU_PARTICLE_RENDER_NAIL_3D;
    burst.flags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_SAMPLE_SURFACE_COLOR_BIT |
                  QR_GPU_PARTICLE_FLAG_CLASSIC_DISTANCE_SCALE_BIT;
    burst.spawnBoxHalfExtents = { { 0.5f, 1.5f, 2.5f } };
    const QrParticleBurstInfo convBurst = frame.ParticleBurst(burst);
    Check(Near(convBurst.origin.data[0], 2.0f) &&
              Near(convBurst.origin.data[1], -1.0f) &&
              Near(convBurst.origin.data[2], 3.0f),
          "SpatialFrame::ParticleBurst origin mapping mismatch");
    Check(Near(convBurst.direction.data[0], 0.0f) &&
              Near(convBurst.direction.data[1], -1.0f) &&
              Near(convBurst.direction.data[2], 0.0f),
          "SpatialFrame::ParticleBurst direction mapping mismatch");
    Check(convBurst.renderMode == QR_GPU_PARTICLE_RENDER_NAIL_3D &&
              convBurst.flags ==
                  (QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_SAMPLE_SURFACE_COLOR_BIT |
                   QR_GPU_PARTICLE_FLAG_CLASSIC_DISTANCE_SCALE_BIT),
          "SpatialFrame::ParticleBurst mode/flags preservation mismatch");
    Check(Near(convBurst.spawnBoxHalfExtents.data[0], 1.5f) &&
              Near(convBurst.spawnBoxHalfExtents.data[1], 0.5f) &&
              Near(convBurst.spawnBoxHalfExtents.data[2], 2.5f),
          "SpatialFrame::ParticleBurst spawnBoxHalfExtents axis mapping mismatch");
}

void TestEditorSpatialScaling()
{
    QrParticleEmitterInfo em = {};
    em.spawnRate = 25.0f;
    em.burst.origin = { { 80.0f, -40.0f, 120.0f } };
    em.burst.originJitterRadius = 20.0f;
    em.burst.speedMin = 40.0f;
    em.burst.speedMax = 200.0f;
    em.burst.sizeStartMin = 4.0f;
    em.burst.sizeStartMax = 8.0f;
    em.burst.spawnBoxHalfExtents = { { 40.0f, 80.0f, 120.0f } };
    EditorMetersParticleEmitter(em);

    Check(Near(em.burst.origin.data[0], 2.0f) &&
              Near(em.burst.origin.data[1], -1.0f) &&
              Near(em.burst.origin.data[2], 3.0f),
          "EditorMetersParticleEmitter origin scale mismatch");
    Check(Near(em.burst.originJitterRadius, 0.5f) &&
              Near(em.burst.spawnBoxHalfExtents.data[0], 1.0f) &&
              Near(em.burst.spawnBoxHalfExtents.data[1], 2.0f) &&
              Near(em.burst.spawnBoxHalfExtents.data[2], 3.0f) &&
              Near(em.burst.speedMin, 1.0f) &&
              Near(em.burst.speedMax, 5.0f) &&
              Near(em.burst.sizeStartMin, 0.1f) &&
              Near(em.burst.sizeStartMax, 0.2f),
          "EditorMetersParticleEmitter speed/size/box scale mismatch");

    EditorVectorFieldDef vfDef;
    vfDef.kind = QR_VECTOR_FIELD_KIND_CURL_NOISE;
    vfDef.center[0] = 40.0f;
    vfDef.halfExtents[0] = 80.0f;
    vfDef.intensityUnits = 160.0f;
    vfDef.maxSpeedUnits = 320.0f;
    vfDef.curlFrequencyPerUnit = 0.025f;
    vfDef.curlScrollUnitsPerSec = 40.0f;
    QrVectorFieldVolume vol = BuildEditorVectorFieldVolumeQuakeUnits(vfDef, QR_EMPTY_VECTOR_FIELD);
    EditorMetersVectorFieldVolume(vol);

    Check(Near(vol.worldFromLocal.matrix[0][0], 2.0f) &&
              Near(vol.worldFromLocal.matrix[0][3], 1.0f) &&
              Near(vol.intensity, 4.0f) &&
              Near(vol.maxSpeed, 8.0f) &&
              Near(vol.curlFrequency, 1.0f) &&
              Near(vol.curlScrollSpeed, 1.0f),
          "EditorMetersVectorFieldVolume scale mismatch");
}

void TestPresetsAndYamlRoundTrip()
{
    const float origin[3] = { 10.0f, 20.0f, 30.0f };
    const float normal[3] = { 0.0f, 0.0f, 1.0f };
    std::vector<QrParticleBurstInfo> bursts;

    BuildEditorPresetBurstsQuakeUnits(EditorParticlePreset::LightningConcreteHit, origin, normal, 7u, 1.0f, bursts);
    Check(bursts.size() == 3u, "LightningConcreteHit must emit 3 layers (debris, arcs, dust)");
    Check(bursts[0].renderMode == QR_GPU_PARTICLE_RENDER_DEBRIS_3D &&
              bursts[1].renderMode == QR_GPU_PARTICLE_RENDER_SPARK &&
              bursts[2].renderMode == QR_GPU_PARTICLE_RENDER_BILLBOARD,
          "LightningConcreteHit layer render modes mismatch");

    BuildEditorPresetBurstsQuakeUnits(EditorParticlePreset::QuakeRetroShotgun, origin, normal, 3u, 1.0f, bursts);
    Check(bursts.size() == 1u &&
              bursts[0].renderMode == QR_GPU_PARTICLE_RENDER_RETRO_SQUARE &&
              (bursts[0].flags & QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT) != 0u &&
              (bursts[0].flags & QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT) != 0u,
          "QuakeRetroShotgun preset flags/mode mismatch");

    BuildEditorPresetBurstsQuakeUnits(EditorParticlePreset::QuakeRetroBlood, origin, normal, 4u, 1.0f, bursts);
    Check(bursts.size() == 1u && bursts[0].renderMode == QR_GPU_PARTICLE_RENDER_RETRO_SQUARE,
          "QuakeRetroBlood mode mismatch");

    const std::string baseYaml =
        "q1dm4:\n"
        "  sky:\n"
        "    sun_elevation: 45\n"
        "  fog:\n"
        "    density: 0.002\n"
        "  lights:\n"
        "    - origin: [0, 0, 128]\n"
        "start:\n"
        "  fog:\n"
        "    density: 0\n";

    std::string merged = baseYaml;
    EditorParticleEmitterDef em;
    ApplyEditorParticlePreset(EditorParticlePreset::FireEmbers, em);
    em.name = "torch_sparks";
    em.origin[0] = 64.0f;
    em.origin[1] = -32.0f;
    em.origin[2] = 96.0f;

    EditorVectorFieldDef vf;
    vf.name = "wind_lut";
    vf.kind = QR_VECTOR_FIELD_KIND_LUT_3D;
    vf.fgaPath = "vfx/wind.fga";
    vf.center[2] = 128.0f;

    MergeEditorLevelParticlesYaml(merged, "q1dm4", { em }, { vf });
    Check(merged.find("sun_elevation: 45") != std::string::npos &&
              merged.find("start:\n  fog:\n    density: 0") != std::string::npos,
          "MergeEditorLevelParticlesYaml altered unrelated YAML blocks");

    std::vector<EditorParticleEmitterDef> readEmitters;
    std::vector<EditorVectorFieldDef> readFields;
    ReadEditorLevelParticlesYaml(merged, "q1dm4", readEmitters, readFields);
    Check(readEmitters.size() == 1u && readFields.size() == 1u, "YAML particle/field reload count mismatch");
    Check(readEmitters[0].name == "torch_sparks" &&
              Near(readEmitters[0].origin[0], 64.0f) &&
              Near(readEmitters[0].spawnRate, em.spawnRate),
          "YAML emitter round-trip field mismatch");
    Check(readFields[0].name == "wind_lut" &&
              readFields[0].kind == QR_VECTOR_FIELD_KIND_LUT_3D &&
              readFields[0].fgaPath == "vfx/wind.fga",
          "YAML vector field round-trip mismatch");

    MergeEditorLevelParticlesYaml(merged, "q1dm4", {}, {});
    Check(merged == baseYaml, "Clearing particles/fields did not restore exact original YAML");

    EditorParticleEmitterDef liquidEm;
    ApplyEditorParticlePreset(EditorParticlePreset::QuakeRetroBlood, liquidEm);
    liquidEm.name = "blood_puddle";
    liquidEm.renderMode = QR_GPU_PARTICLE_RENDER_LIQUID;
    Check(std::string(EditorParticleRenderModeLabel(QR_GPU_PARTICLE_RENDER_LIQUID)) == "liquid",
          "Liquid render mode label mismatch");
    std::string liquidYaml = baseYaml;
    MergeEditorLevelParticlesYaml(liquidYaml, "q1dm4", { liquidEm }, {});
    Check(liquidYaml.find("render_mode: liquid") != std::string::npos,
          "YAML missing render_mode: liquid");
    std::vector<EditorParticleEmitterDef> liquidOut;
    std::vector<EditorVectorFieldDef> liquidVf;
    ReadEditorLevelParticlesYaml(liquidYaml, "q1dm4", liquidOut, liquidVf);
    Check(liquidOut.size() == 1u && liquidOut[0].renderMode == QR_GPU_PARTICLE_RENDER_LIQUID,
          "YAML liquid render_mode round-trip mismatch");

    EditorParticleEmitterDef nailEm;
    ApplyEditorParticlePreset(EditorParticlePreset::QuakeRetroShotgun, nailEm);
    nailEm.name = "ricochet_nails";
    nailEm.renderMode = QR_GPU_PARTICLE_RENDER_NAIL_3D;
    Check(std::string(EditorParticleRenderModeLabel(QR_GPU_PARTICLE_RENDER_NAIL_3D)) == "nail_3d",
          "Nail 3D render mode label mismatch");
    std::string nailYaml = baseYaml;
    MergeEditorLevelParticlesYaml(nailYaml, "q1dm4", { nailEm }, {});
    Check(nailYaml.find("render_mode: nail_3d") != std::string::npos,
          "YAML missing render_mode: nail_3d");
    std::vector<EditorParticleEmitterDef> nailOut;
    std::vector<EditorVectorFieldDef> nailVf;
    ReadEditorLevelParticlesYaml(nailYaml, "q1dm4", nailOut, nailVf);
    Check(nailOut.size() == 1u && nailOut[0].renderMode == QR_GPU_PARTICLE_RENDER_NAIL_3D,
          "YAML nail_3d render_mode round-trip mismatch");
}

void TestPublicApiValidation()
{
    const QrParticleBurstInfo burst = {};
    const QrLiquidSplashInfo splash = {};
    const QrVectorFieldCreateInfo vf = {};
    QrVectorField outField = QR_EMPTY_VECTOR_FIELD;

    Check(qrSpawnParticleBurst(nullptr, &burst) == QR_WRONG_INSTANCE, "Expected QR_WRONG_INSTANCE");
    Check(qrUploadParticleEmitters(nullptr, 0u, nullptr) == QR_WRONG_INSTANCE, "Expected QR_WRONG_INSTANCE");
    Check(qrResetGpuParticles(nullptr) == QR_WRONG_INSTANCE, "Expected QR_WRONG_INSTANCE");
    Check(qrCreateVectorField(nullptr, &vf, &outField) == QR_WRONG_INSTANCE, "Expected QR_WRONG_INSTANCE");
    Check(qrDestroyVectorField(nullptr, 1u) == QR_WRONG_INSTANCE, "Expected QR_WRONG_INSTANCE");
    Check(qrSetVectorFieldVolumes(nullptr, 0u, nullptr) == QR_WRONG_INSTANCE, "Expected QR_WRONG_INSTANCE");
    Check(qrSetMediumVolumes(nullptr, 0u, nullptr) == QR_WRONG_INSTANCE, "Expected QR_WRONG_INSTANCE");
    Check(qrSpawnLiquidSplash(nullptr, &splash) == QR_WRONG_INSTANCE, "Expected QR_WRONG_INSTANCE");

    const QrDrawFrameTexturesParams defaultTex = {};
    Check(defaultTex.surfaceStainWetReflections == QR_FALSE,
          "QrDrawFrameTexturesParams zero-init must disable wet mirror reflections by default");
}

void TestMediumVolumeSpatialMapping()
{
    qray::SpatialFrame frame;
    const QrSpatialConvention conv = {
        sizeof(QrSpatialConvention),
        QR_SPATIAL_CONVENTION_VERSION,
        QR_AXIS_POSITIVE_Y,
        QR_AXIS_NEGATIVE_X,
        QR_AXIS_POSITIVE_Z,
        QR_TRUE,
        0,
        {},
    };
    Check(frame.Configure(conv), "SpatialFrame::Configure failed for medium test");

    QrMediumVolume vol = {};
    vol.worldFromLocal.matrix[0][0] = 2.0f;
    vol.worldFromLocal.matrix[1][1] = 3.0f;
    vol.worldFromLocal.matrix[2][2] = 4.0f;
    vol.worldFromLocal.matrix[0][3] = 1.0f;
    vol.worldFromLocal.matrix[1][3] = 2.0f;
    vol.worldFromLocal.matrix[2][3] = 3.0f;
    vol.kind = QR_PARTICLE_MEDIUM_WATER;
    vol.flowVelocity = { { 4.0f, 0.0f, 0.0f } };
    vol.turbulenceStrength = 2.5f;
    vol.turbulenceFrequency = 0.5f;

    const QrMediumVolume mapped = frame.MediumVolume(vol);
    Check(Near(mapped.worldFromLocal.matrix[0][3], 2.0f), "Medium origin X mismatch");
    Check(Near(mapped.worldFromLocal.matrix[1][3], -1.0f), "Medium origin Y mismatch");
    Check(Near(mapped.worldFromLocal.matrix[2][3], 3.0f), "Medium origin Z mismatch");
    Check(Near(mapped.flowVelocity.data[0], 0.0f), "Medium flow X mismatch");
    Check(Near(mapped.flowVelocity.data[1], -4.0f), "Medium flow Y mismatch");
    Check(Near(mapped.flowVelocity.data[2], 0.0f), "Medium flow Z mismatch");
    Check(Near(mapped.turbulenceStrength, 2.5f), "Medium turbulence strength mismatch");
    Check(Near(mapped.turbulenceFrequency, 0.5f), "Medium turbulence frequency mismatch");

    QrMediumVolume sentinel = {};
    sentinel.turbulenceStrength = -1.0f;
    sentinel.turbulenceFrequency = 0.0f;
    const QrMediumVolume mappedSentinel = frame.MediumVolume(sentinel);
    Check(Near(mappedSentinel.turbulenceStrength, -1.0f), "SpatialFrame must preserve negative sentinel");
    Check(Near(mappedSentinel.turbulenceFrequency, 0.0f), "SpatialFrame must preserve zero sentinel");
}

void TestMediumVolumeEditorMeters()
{
    QrMediumVolume qVol = {};
    qVol.worldFromLocal.matrix[0][0] = 80.0f;
    qVol.worldFromLocal.matrix[0][3] = 40.0f;
    qVol.worldFromLocal.matrix[1][3] = -80.0f;
    qVol.worldFromLocal.matrix[2][3] = 120.0f;
    qVol.flowVelocity = { { 40.0f, -80.0f, 120.0f } };
    qVol.turbulenceStrength = 20.0f;
    qVol.turbulenceFrequency = 0.025f;
    EditorMetersMediumVolume(qVol);
    Check(Near(qVol.worldFromLocal.matrix[0][0], 2.0f), "EditorMetersMediumVolume scale X mismatch");
    Check(Near(qVol.worldFromLocal.matrix[0][3], 1.0f), "EditorMetersMediumVolume pos X mismatch");
    Check(Near(qVol.worldFromLocal.matrix[1][3], -2.0f), "EditorMetersMediumVolume pos Y mismatch");
    Check(Near(qVol.worldFromLocal.matrix[2][3], 3.0f), "EditorMetersMediumVolume pos Z mismatch");
    Check(Near(qVol.flowVelocity.data[0], 1.0f), "EditorMetersMediumVolume flow X mismatch");
    Check(Near(qVol.flowVelocity.data[1], -2.0f), "EditorMetersMediumVolume flow Y mismatch");
    Check(Near(qVol.flowVelocity.data[2], 3.0f), "EditorMetersMediumVolume flow Z mismatch");
    Check(Near(qVol.turbulenceStrength, 0.5f), "EditorMetersMediumVolume turbStrength mismatch");
    Check(Near(qVol.turbulenceFrequency, 1.0f), "EditorMetersMediumVolume turbFreq mismatch");

    QrMediumVolume qSentinel = {};
    qSentinel.turbulenceStrength = -1.0f;
    qSentinel.turbulenceFrequency = 0.0f;
    EditorMetersMediumVolume(qSentinel);
    Check(Near(qSentinel.turbulenceStrength, -1.0f), "EditorMeters must preserve negative sentinel");
    Check(Near(qSentinel.turbulenceFrequency, 0.0f), "EditorMeters must preserve zero sentinel");
}

void TestMediumVolumeSpatialAndEditorScaling()
{
    TestMediumVolumeSpatialMapping();
    TestMediumVolumeEditorMeters();
}

void TestMediumPresetBursts()
{
    const float origin[3] = { 0.0f, 0.0f, 16.0f };
    const float normal[3] = { 0.0f, 0.0f, 1.0f };
    std::vector<QrParticleBurstInfo> blood;
    BuildEditorPresetBurstsQuakeUnits(EditorParticlePreset::QuakeRetroBlood, origin, normal, 1u, 1.0f, blood);
    Check(blood.size() == 1u, "QuakeRetroBlood expected 1 burst");
    Check((blood[0].flags & QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT) != 0u,
          "QuakeRetroBlood must enable AFFECTED_BY_MEDIA");
    Check((blood[0].flags & QR_GPU_PARTICLE_FLAG_FLOAT_ON_SURFACE_BIT) != 0u,
          "QuakeRetroBlood must enable FLOAT_ON_SURFACE");
    Check((blood[0].flags & QR_GPU_PARTICLE_FLAG_NO_FLOOR_REST_IN_LIQUID_BIT) != 0u,
          "QuakeRetroBlood must enable NO_FLOOR_REST_IN_LIQUID");
    Check(blood[0].mediumResponse.buoyancy > blood[0].gravityScale,
          "QuakeRetroBlood buoyancy must exceed gravityScale so blood floats on water");
    Check(blood[0].mediumResponse.hazardDecayRate > 1.0f, "QuakeRetroBlood hazardDecayRate mismatch");

    std::vector<QrParticleBurstInfo> fire;
    BuildEditorPresetBurstsQuakeUnits(EditorParticlePreset::FireEmbers, origin, normal, 1u, 1.0f, fire);
    Check(fire.size() == 1u, "FireEmbers expected 1 burst");
    Check((fire[0].flags & QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT) != 0u,
          "FireEmbers must enable AFFECTED_BY_MEDIA");
    Check((fire[0].flags & QR_GPU_PARTICLE_FLAG_EXTINGUISH_IN_LIQUID_BIT) != 0u,
          "FireEmbers must enable EXTINGUISH_IN_LIQUID");
    Check(fire[0].mediumResponse.quenchRate >= 10.0f, "FireEmbers quenchRate mismatch");
    Check(Near(fire[0].mediumResponse.hazardDecayRate, 0.0f), "FireEmbers hazardDecayRate mismatch");
}

void TestMediumEmitterYamlRoundTrip()
{
    EditorParticleEmitterDef em;
    ApplyEditorParticlePreset(EditorParticlePreset::QuakeRetroBlood, em);
    em.name = "custom_bubble";
    em.popOnLiquidExit = true;
    em.floatOnSurface = true;
    em.buoyancy = 1.45f;
    em.mediumDragScale = 2.25f;
    em.quenchRate = 7.5f;
    em.hazardDecayRate = 3.25f;
    em.entrySpeedRetention = 0.65f;
    em.mediumTurbulenceScale = 1.75f;

    std::string yaml = "e1m2:\n  fog:\n    density: 0\n";
    MergeEditorLevelParticlesYaml(yaml, "e1m2", { em }, {});
    std::vector<EditorParticleEmitterDef> parsedEm;
    std::vector<EditorVectorFieldDef> parsedVf;
    ReadEditorLevelParticlesYaml(yaml, "e1m2", parsedEm, parsedVf);
    Check(parsedEm.size() == 1u, "YAML medium round-trip expected 1 emitter");
    Check(parsedEm[0].affectedByMedia, "YAML affectedByMedia mismatch");
    Check(parsedEm[0].popOnLiquidExit, "YAML popOnLiquidExit mismatch");
    Check(parsedEm[0].floatOnSurface, "YAML floatOnSurface mismatch");
    Check(parsedEm[0].noFloorRestInLiquid, "YAML noFloorRestInLiquid mismatch");
    Check(Near(parsedEm[0].buoyancy, 1.45f, 1e-3f), "YAML buoyancy mismatch");
    Check(Near(parsedEm[0].mediumDragScale, 2.25f, 1e-3f), "YAML mediumDragScale mismatch");
    Check(Near(parsedEm[0].quenchRate, 7.5f, 1e-3f), "YAML quenchRate mismatch");
    Check(Near(parsedEm[0].hazardDecayRate, 3.25f, 1e-3f), "YAML hazardDecayRate mismatch");
    Check(Near(parsedEm[0].entrySpeedRetention, 0.65f, 1e-3f), "YAML entrySpeedRetention mismatch");
    Check(Near(parsedEm[0].mediumTurbulenceScale, 1.75f, 1e-3f), "YAML mediumTurbulenceScale mismatch");
}

void TestMediumPresetsAndYamlRoundTrip()
{
    TestMediumPresetBursts();
    TestMediumEmitterYamlRoundTrip();
}

void TestRotationMathAndVectorFieldAxis()
{
    const float eulerIn[3] = { 25.0f, -40.0f, 115.0f };
    float rotA[3][3] = {};
    BuildEditorEulerRotation3x3(eulerIn, rotA);
    float eulerOut[3] = {};
    ExtractEditorEulerAnglesDeg3x3(rotA, eulerOut);
    float rotB[3][3] = {};
    BuildEditorEulerRotation3x3(eulerOut, rotB);
    for (int r = 0; r < 3; r++)
    {
        for (int c = 0; c < 3; c++)
        {
            Check(Near(rotA[r][c], rotB[r][c], 1e-3f), "Euler 3x3 extraction round-trip mismatch");
        }
    }

    const float vecIn[3] = { 1.0f, 0.0f, 0.0f };
    const float zAxis[3] = { 0.0f, 0.0f, 1.0f };
    float vecRot[3] = {};
    RotateEditorVectorAroundAxis(vecIn, zAxis, 90.0f, vecRot);
    Check(Near(vecRot[0], 0.0f, 1e-4f) && Near(vecRot[1], 1.0f, 1e-4f) && Near(vecRot[2], 0.0f, 1e-4f),
          "RotateEditorVectorAroundAxis +90 deg Z mismatch");

    float rotatedAngles[3] = {};
    const float zeroAngles[3] = { 0.0f, 0.0f, 0.0f };
    const float xAxis[3] = { 1.0f, 0.0f, 0.0f };
    RotateEditorEulerAnglesAroundAxis(zeroAngles, xAxis, 90.0f, rotatedAngles);
    EditorVectorFieldDef vf;
    std::copy_n(rotatedAngles, 3, vf.anglesDeg);
    vf.axis[0] = 0.0f;
    vf.axis[1] = 0.0f;
    vf.axis[2] = 1.0f;
    const QrVectorFieldVolume vol = BuildEditorVectorFieldVolumeQuakeUnits(vf, QR_EMPTY_VECTOR_FIELD);
    Check(Near(vol.axis.data[0], 0.0f, 1e-4f) &&
              Near(vol.axis.data[1], -1.0f, 1e-4f) &&
              Near(vol.axis.data[2], 0.0f, 1e-4f),
          "BuildEditorVectorFieldVolumeQuakeUnits rotated flow axis mismatch");
}

void TestExplosionHdrPresetAndEmissionScale()
{
    const float origin[3] = { 10.0f, 20.0f, 30.0f };
    const float normal[3] = { 0.0f, 0.0f, 1.0f };
    std::vector<QrParticleBurstInfo> bursts;
    BuildEditorPresetBurstsQuakeUnits(EditorParticlePreset::ExplosionSparks, origin, normal, 2u,
                                      1.0f, bursts);
    Check(bursts.size() == 3u, "ExplosionSparks must emit 3 HDR additive layers");
    Check(bursts[0].renderMode == QR_GPU_PARTICLE_RENDER_SPARK &&
              bursts[1].renderMode == QR_GPU_PARTICLE_RENDER_BILLBOARD &&
              bursts[2].renderMode == QR_GPU_PARTICLE_RENDER_SPARK,
          "ExplosionSparks layer render modes mismatch");
    for (const QrParticleBurstInfo &b : bursts)
    {
        Check(b.emission >= 20.0f, "ExplosionSparks layer emission must reach HDR bloom range");
        Check((b.flags & QR_GPU_PARTICLE_FLAG_ADDITIVE_BLEND_BIT) != 0u,
              "ExplosionSparks layer must use additive blend");
    }

    std::vector<QrParticleBurstInfo> scaledBursts;
    BuildEditorPresetBurstsQuakeUnits(EditorParticlePreset::ExplosionSparks, origin, normal, 2u,
                                      1.0f, scaledBursts, 2.5f);
    Check(scaledBursts.size() == bursts.size(), "Scaled ExplosionSparks layer count mismatch");
    for (size_t i = 0; i < bursts.size(); i++)
    {
        Check(Near(scaledBursts[i].emission, bursts[i].emission * 2.5f, 1e-3f),
              "ExplosionSparks emissionScale multiplier mismatch");
    }

    std::vector<QrParticleBurstInfo> retroBursts;
    BuildEditorPresetBurstsQuakeUnits(EditorParticlePreset::QuakeRetroShotgun, origin, normal, 3u,
                                      1.0f, retroBursts, 2.5f);
    Check(retroBursts.size() == 1u && Near(retroBursts[0].emission, 0.0f, 1e-5f),
          "Unlit QuakeRetroShotgun emission must stay 0 under emissionScale");
}

void TestStepEmitterFlickerAndModulateModes()
{
    using Pass = qray::RhiGpuParticlePass;
    std::vector<Pass::SpawnSubmission> spawns;
    float scales[4] = { 1.0f, 1.0f, 0.0f, 1.0f };
    const Pass::LightStyleTableView view{ scales, 4u };

    // 1. NONE ignores lightStyleScales and emits continuous spawnRate.
    QrParticleEmitterInfo noneEm = {};
    noneEm.spawnRate = 20.0f;
    noneEm.burst.emission = 10.0f;
    noneEm.lightStyleIndex = 1u;
    noneEm.lightStyleMode = QR_PARTICLE_LIGHT_STYLE_NONE;
    Pass::EmitterRuntimeState st;
    Pass::StepEmitterSpawns(noneEm, 0u, 0.25f, view, st, spawns);
    Check(spawns.size() == 1u && spawns[0].burst.count == 5u && Near(spawns[0].burst.emission, 10.0f),
          "NONE lightStyleMode should emit baseline continuous particles");

    // 2. FLICKER_BURST: no frame-0 trigger, fires on >= threshold jump, obeys cooldown.
    spawns.clear();
    QrParticleEmitterInfo flicker = {};
    flicker.burst.count = 18u;
    flicker.burst.emission = 40.0f;
    flicker.lightStyleIndex = 1u;
    flicker.lightStyleMode = QR_PARTICLE_LIGHT_STYLE_FLICKER_BURST;
    flicker.lightStyleThreshold = 0.2f;
    flicker.lightStyleCooldown = 0.1f;
    Pass::EmitterRuntimeState fst;
    scales[1] = 1.0f;
    Pass::StepEmitterSpawns(flicker, 3u, 0.02f, view, fst, spawns);
    Check(spawns.empty(), "First frame must record baseline without false short-circuit burst");

    scales[1] = 0.1f; // delta = 0.9 >= 0.2 -> trigger!
    Pass::StepEmitterSpawns(flicker, 3u, 0.02f, view, fst, spawns);
    Check(spawns.size() == 1u && spawns[0].burst.count == 18u && spawns[0].burst.emission > 40.0f &&
              spawns[0].textureIndex == 3u,
          "FLICKER_BURST failed to fire boosted spark burst on brightness jump");

    spawns.clear();
    scales[1] = 1.0f; // delta = 0.9 within cooldown (< 0.1s) -> suppressed!
    Pass::StepEmitterSpawns(flicker, 3u, 0.03f, view, fst, spawns);
    Check(spawns.empty(), "FLICKER_BURST cooldown failed to suppress immediate retrigger");

    scales[1] = 0.1f; // dt = 0.12s expires cooldown and triggers again.
    Pass::StepEmitterSpawns(flicker, 3u, 0.12f, view, fst, spawns);
    Check(spawns.size() == 1u && spawns[0].burst.count == 18u,
          "FLICKER_BURST should trigger again once cooldown expires");

    // 3. MODULATE, ON_LOW, and ON_HIGH modes.
    spawns.clear();
    QrParticleEmitterInfo mod = noneEm;
    mod.lightStyleMode = QR_PARTICLE_LIGHT_STYLE_MODULATE;
    Pass::EmitterRuntimeState mst;
    scales[1] = 0.0f;
    Pass::StepEmitterSpawns(mod, 0u, 0.25f, view, mst, spawns);
    Check(spawns.empty(), "MODULATE should emit 0 particles when light style is 0");
    scales[1] = 0.5f;
    Pass::StepEmitterSpawns(mod, 0u, 0.5f, view, mst, spawns);
    Check(spawns.size() == 1u && spawns[0].burst.count == 5u && Near(spawns[0].burst.emission, 5.0f),
          "MODULATE should scale spawnRate and emission linearly");

    spawns.clear();
    QrParticleEmitterInfo onLow = noneEm;
    onLow.lightStyleMode = QR_PARTICLE_LIGHT_STYLE_ON_LOW;
    onLow.lightStyleThreshold = 0.4f;
    Pass::EmitterRuntimeState lst;
    scales[1] = 0.8f;
    Pass::StepEmitterSpawns(onLow, 0u, 0.25f, view, lst, spawns);
    Check(spawns.empty(), "ON_LOW should stay silent above threshold");
    scales[1] = 0.2f;
    Pass::StepEmitterSpawns(onLow, 0u, 0.25f, view, lst, spawns);
    Check(spawns.size() == 1u && spawns[0].burst.count == 5u, "ON_LOW should emit below threshold");

    spawns.clear();
    QrParticleEmitterInfo onHigh = noneEm;
    onHigh.lightStyleMode = QR_PARTICLE_LIGHT_STYLE_ON_HIGH;
    onHigh.lightStyleThreshold = 0.6f;
    Pass::EmitterRuntimeState hst;
    Pass::StepEmitterSpawns(onHigh, 0u, 0.25f, view, hst, spawns);
    Check(spawns.empty(), "ON_HIGH should stay silent below threshold");
    scales[1] = 0.9f;
    Pass::StepEmitterSpawns(onHigh, 0u, 0.25f, view, hst, spawns);
    Check(spawns.size() == 1u && spawns[0].burst.count == 5u, "ON_HIGH should emit above threshold");
}

void TestAutoNearestLightStyleAndYamlRoundTrip()
{
    EditorScene scene;
    EditorLight steadyMap;
    steadyMap.position[0] = 5.0f;
    steadyMap.style = 0; // steady, ignored
    scene.lights.push_back(steadyMap);

    EditorLight bspFlicker;
    bspFlicker.position[0] = 64.0f;
    bspFlicker.style = 10;
    scene.bspLights.push_back(bspFlicker);

    EditorLight customClose;
    customClose.position[0] = 24.0f;
    customClose.style = 4;
    std::vector<EditorLight> customLights{ customClose };

    EditorParticleEmitterDef em;
    ApplyEditorParticlePreset(EditorParticlePreset::ElectricShortCircuit, em);
    Check(em.lightStyleMode == QR_PARTICLE_LIGHT_STYLE_FLICKER_BURST && em.lightStyleAuto &&
              Near(em.spawnRate, 0.0f),
          "ElectricShortCircuit preset defaults mismatch");

    float dist = 0.0f;
    Check(ResolveEditorEmitterLightStyle(em, scene, customLights, 256.0f, &dist) == 4u &&
              Near(dist, 24.0f, 1e-3f),
          "Auto-link should pick closest enabled animated light across custom/scene/bsp lists");
    Check(ResolveEditorEmitterLightStyle(em, scene, customLights, 10.0f, &dist) ==
              QR_PARTICLE_NO_LIGHT_STYLE,
          "Auto-link should return QR_PARTICLE_NO_LIGHT_STYLE outside search radius");

    em.lightStyleAuto = false;
    em.lightStyleIndex = 0;
    Check(ResolveEditorEmitterLightStyle(em, scene, customLights) == 0u,
          "Manual lightStyleIndex 0 should pass style 0 cleanly");
    em.lightStyleIndex = 22;
    Check(ResolveEditorEmitterLightStyle(em, scene, customLights) == 22u,
          "Manual lightStyleIndex should pass custom style index cleanly");

    std::vector<QrParticleBurstInfo> scBursts;
    const float o[3] = { 0.0f, 0.0f, 0.0f }, n[3] = { 0.0f, 0.0f, 1.0f };
    BuildEditorPresetBurstsQuakeUnits(EditorParticlePreset::ElectricShortCircuit, o, n, 1u, 1.0f,
                                      scBursts);
    Check(scBursts.size() == 2u && scBursts[0].renderMode == QR_GPU_PARTICLE_RENDER_SPARK &&
              scBursts[1].renderMode == QR_GPU_PARTICLE_RENDER_BILLBOARD,
          "ElectricShortCircuit preset burst should emit sparks + arc flash billboard");

    std::string yaml = "e1m1:\n  fog:\n    density: 0\n";
    em.name = "short_circuit_lamp";
    em.lightStyleAuto = true;
    em.lightStyleIndex = 10;
    em.lightStyleThreshold = 0.25f;
    em.lightStyleCooldown = 0.12f;
    MergeEditorLevelParticlesYaml(yaml, "e1m1", { em }, {});
    Check(yaml.find("light_style_mode: flicker_burst") != std::string::npos,
          "YAML missing light_style_mode");

    std::vector<EditorParticleEmitterDef> parsedEmitters;
    std::vector<EditorVectorFieldDef> parsedFields;
    ReadEditorLevelParticlesYaml(yaml, "e1m1", parsedEmitters, parsedFields);
    Check(parsedEmitters.size() == 1u &&
              parsedEmitters[0].lightStyleMode == QR_PARTICLE_LIGHT_STYLE_FLICKER_BURST &&
              parsedEmitters[0].lightStyleAuto &&
              parsedEmitters[0].lightStyleIndex == 10 &&
              Near(parsedEmitters[0].lightStyleThreshold, 0.25f, 1e-3f) &&
              Near(parsedEmitters[0].lightStyleCooldown, 0.12f, 1e-3f),
          "YAML light style fields round-trip mismatch");

    EditorParticleEmitterDef plainEm;
    plainEm.name = "plain";
    plainEm.lightStyleMode = QR_PARTICLE_LIGHT_STYLE_NONE;
    std::string plainYaml = "e1m1:\n  fog:\n    density: 0\n";
    MergeEditorLevelParticlesYaml(plainYaml, "e1m1", { plainEm }, {});
    Check(plainYaml.find("light_style") == std::string::npos,
          "NONE mode must not emit light_style keys into YAML");
    Check(plainYaml.find("leave_stain") == std::string::npos,
          "leaveStain=false must not emit leave_stain keys into YAML");
}

void TestSurfaceStainsSpatialAndMeters()
{
    static_assert(sizeof(qray::RhiGpuParticlePass::ShGpuParticle) == 160, "ShGpuParticle must be 160 B");
    static_assert(sizeof(qray::RhiGpuParticlePass::ShParticleBurstCmd) == 192, "ShParticleBurstCmd must be 192 B");
    static_assert(sizeof(qray::RhiSurfaceStainPass::ShStainHashEntry) == 16, "ShStainHashEntry must be 16 B");
    static_assert(sizeof(qray::RhiSurfaceStainPass::ShSurfaceStainEvent) == 80, "ShSurfaceStainEvent must be 80 B");
    static_assert(sizeof(qray::RhiSurfaceStainPass::ShExpandedTileStamp) == 64, "ShExpandedTileStamp must be 64 B");
    static_assert(sizeof(qray::RhiSurfaceStainPass::ShStainTileMeta) == 32, "ShStainTileMeta must be 32 B");
    static_assert(sizeof(qray::RhiSurfaceStainPass::UpdateParams) == 32, "UpdateParams must be 32 B");

    qray::SpatialFrame frame;
    const QrSpatialConvention conv = {
        sizeof(QrSpatialConvention),
        QR_SPATIAL_CONVENTION_VERSION,
        QR_AXIS_POSITIVE_Y,
        QR_AXIS_NEGATIVE_X,
        QR_AXIS_POSITIVE_Z,
        QR_TRUE,
        0,
        {},
    };
    Check(frame.Configure(conv), "SpatialFrame::Configure for stain test failed");

    QrSurfaceStainInfo stain = {};
    stain.position = { { 1.0f, 2.0f, 3.0f } };
    stain.normal = { { 1.0f, 0.0f, 0.0f } };
    stain.velocity = { { 4.0f, 0.0f, 0.0f } };
    stain.radius = 0.25f;
    stain.kind = QR_SURFACE_STAIN_BLOOD;
    const QrSurfaceStainInfo convStain = frame.SurfaceStain(stain);
    Check(Near(convStain.position.data[0], 2.0f) &&
              Near(convStain.position.data[1], -1.0f) &&
              Near(convStain.position.data[2], 3.0f),
          "SpatialFrame::SurfaceStain position mapping mismatch");
    Check(Near(convStain.normal.data[0], 0.0f) &&
              Near(convStain.normal.data[1], -1.0f) &&
              Near(convStain.normal.data[2], 0.0f),
          "SpatialFrame::SurfaceStain normal mapping mismatch");
    Check(Near(convStain.velocity.data[0], 0.0f) &&
              Near(convStain.velocity.data[1], -4.0f) &&
              Near(convStain.velocity.data[2], 0.0f),
          "SpatialFrame::SurfaceStain velocity mapping mismatch");
    Check(Near(convStain.radius, 0.25f), "SpatialFrame::SurfaceStain radius preserved mismatch");

    QrParticleBurstInfo burst = {};
    burst.flags = QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT;
    burst.stain.radius = 0.22f;
    const QrParticleBurstInfo convBurst = frame.ParticleBurst(burst);
    Check(Near(convBurst.stain.radius, 0.22f) &&
              (convBurst.flags & QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT) != 0u,
          "SpatialFrame::ParticleBurst stain fields mismatch");

    QrSurfaceStainInfo quStain = {};
    quStain.position = { { 80.0f, -40.0f, 120.0f } };
    quStain.normal = { { 0.0f, 0.0f, 1.0f } };
    quStain.velocity = { { 40.0f, 0.0f, 0.0f } };
    quStain.radius = 10.0f;
    EditorMetersSurfaceStain(quStain);
    Check(Near(quStain.position.data[0], 2.0f) &&
              Near(quStain.position.data[1], -1.0f) &&
              Near(quStain.position.data[2], 3.0f) &&
              Near(quStain.velocity.data[0], 1.0f) &&
              Near(quStain.radius, 0.25f) &&
              Near(quStain.normal.data[2], 1.0f),
          "EditorMetersSurfaceStain conversion mismatch");

    QrParticleBurstInfo quBurst = {};
    quBurst.stain.radius = 8.0f;
    EditorMetersParticleBurst(quBurst);
    Check(Near(quBurst.stain.radius, 0.20f), "EditorMetersParticleBurst stain.radius scale mismatch");
}

void TestSurfaceStainPresetsAndYaml()
{

    struct ExpectedPreset
    {
        EditorParticlePreset preset;
        QrSurfaceStainKind kind;
        bool expectPigment;
        bool expectWet;
        bool expectHeat;
    };
    const ExpectedPreset expectedPresets[] = {
        { EditorParticlePreset::QuakeRetroBlood, QR_SURFACE_STAIN_BLOOD, true, true, false },
        { EditorParticlePreset::AcidSplash,      QR_SURFACE_STAIN_ACID,  true, true, false },
        { EditorParticlePreset::WaterSplash,     QR_SURFACE_STAIN_WATER, false, true, false },
        { EditorParticlePreset::WaterDrip,       QR_SURFACE_STAIN_WATER, false, true, false },
        { EditorParticlePreset::WeatherRain,     QR_SURFACE_STAIN_WATER, false, true, false },
        { EditorParticlePreset::LavaSplash,      QR_SURFACE_STAIN_LAVA,  true, false, true },
    };
    for (const ExpectedPreset &ep : expectedPresets)
    {
        EditorParticleEmitterDef em;
        ApplyEditorParticlePreset(ep.preset, em);
        Check(em.leaveStain && em.stainKind == ep.kind, "Stain preset leaveStain/kind mismatch");
        Check((ep.expectPigment ? em.stainOpacity > 0.1f : Near(em.stainOpacity, 0.0f)),
              "Stain preset opacity expectation mismatch");
        Check((ep.expectWet ? em.stainWetness > 0.2f : em.stainWetness <= 0.2f),
              "Stain preset wetness expectation mismatch");
        Check((ep.expectHeat ? em.stainHeat > 0.5f : Near(em.stainHeat, 0.0f)),
              "Stain preset heat expectation mismatch");

        const QrParticleBurstInfo pb = BuildEditorBurstQuakeUnits(em);
        Check((pb.flags & QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT) != 0u &&
                  pb.stain.kind == ep.kind,
              "BuildEditorBurstQuakeUnits stain flags/kind mismatch");
    }

    EditorParticleEmitterDef acidEm;
    ApplyEditorParticlePreset(EditorParticlePreset::AcidSplash, acidEm);
    acidEm.name = "acid_leak";
    std::string stainYaml = "e1m2:\n  fog:\n    density: 0\n";
    MergeEditorLevelParticlesYaml(stainYaml, "e1m2", { acidEm }, {});
    Check(stainYaml.find("leave_stain: 1") != std::string::npos &&
              stainYaml.find("stain_kind: acid") != std::string::npos,
          "YAML missing stain keys for leaveStain emitter");

    std::vector<EditorParticleEmitterDef> parsedEm;
    std::vector<EditorVectorFieldDef> parsedVf;
    ReadEditorLevelParticlesYaml(stainYaml, "e1m2", parsedEm, parsedVf);
    Check(parsedEm.size() == 1u &&
              parsedEm[0].leaveStain &&
              parsedEm[0].stainKind == QR_SURFACE_STAIN_ACID &&
              Near(parsedEm[0].stainRadiusUnits, acidEm.stainRadiusUnits, 1e-3f) &&
              Near(parsedEm[0].stainOpacity, acidEm.stainOpacity, 1e-3f) &&
              Near(parsedEm[0].stainWetness, acidEm.stainWetness, 1e-3f) &&
              Near(parsedEm[0].stainColor[1], acidEm.stainColor[1], 1e-3f),
          "YAML stain fields round-trip mismatch");

    QrSurfaceStainInfo nullTestStain = {};
    QrSurfaceStainStats nullStats = {};
    Check(qrStampSurfaceStain(nullptr, &nullTestStain) == QR_WRONG_INSTANCE, "Expected QR_WRONG_INSTANCE");
    Check(qrClearSurfaceStains(nullptr) == QR_WRONG_INSTANCE, "Expected QR_WRONG_INSTANCE");
    Check(qrGetSurfaceStainStats(nullptr, &nullStats) == QR_WRONG_INSTANCE, "Expected QR_WRONG_INSTANCE");
}

void TestSurfaceStainsBrushAtlas()
{
    std::vector<uint8_t> atlas;
    qray::RhiSurfaceStainPass::GenerateBrushAtlas(atlas);
    constexpr uint32_t kRes = qray::RhiSurfaceStainPass::BRUSH_ATLAS_RES;
    Check(atlas.size() == size_t(kRes) * kRes * 4u, "Brush atlas buffer size mismatch");
    uint8_t maxCh[4] = {};
    for (uint32_t y = 0u; y < kRes; y++)
    {
        for (uint32_t x = 0u; x < kRes; x++)
        {
            const size_t idx = (size_t(y) * kRes + x) * 4u;
            const bool border = (x < 2u || x >= kRes - 2u || y < 2u || y >= kRes - 2u);
            for (int c = 0; c < 4; c++)
            {
                if (border)
                {
                    Check(atlas[idx + size_t(c)] == 0u, "Brush atlas outer border must be 0");
                }
                else
                {
                    maxCh[c] = std::max(maxCh[c], atlas[idx + size_t(c)]);
                }
            }
        }
    }
    for (int c = 0; c < 4; c++)
    {
        Check(maxCh[c] > 200u, "Brush atlas interior channel peak must exceed 200");
    }
}

void TestSurfaceStainsCpuContracts()
{
    TestSurfaceStainsSpatialAndMeters();
    TestSurfaceStainPresetsAndYaml();
    TestSurfaceStainsBrushAtlas();
}

void CheckSplashLayerLayout(EditorParticleMediumType liquid,
                            const std::vector<std::vector<QrParticleBurstInfo>> &groups)
{
    const size_t expectedLayers = (liquid == EditorParticleMediumType::Water) ? 2u : 3u;
    for (const auto &group : groups)
    {
        Check(group.size() == expectedLayers, "Liquid splash layer count mismatch");
    }
    if (liquid == EditorParticleMediumType::Water)
    {
        const auto &med = groups[1];
        Check(med[0].renderMode == QR_GPU_PARTICLE_RENDER_LIQUID &&
                  med[1].origin.data[2] < 0.0f,
              "Water splash must omit billboard smoke/mist layer and emit drops + bubbles only");
    }
}

void CheckSplashScalingAndCones(const std::vector<std::vector<QrParticleBurstInfo>> &groups)
{
    constexpr float kMaxConeRad = 45.01f * (3.14159265358979323846f / 180.0f);
    const QrParticleBurstInfo &s0 = groups[0][0];
    const QrParticleBurstInfo &m0 = groups[1][0];
    const QrParticleBurstInfo &l0 = groups[2][0];
    const QrParticleBurstInfo &g0 = groups[3][0];
    Check(s0.count < m0.count && m0.count < l0.count && l0.count < g0.count && l0.count >= m0.count * 2u,
          "Splash droplet count must scale strongly and monotonically with object size");
    Check(s0.speedMax < m0.speedMax && m0.speedMax < l0.speedMax, "Splash speed must scale monotonically");
    Check(s0.sizeStartMax <= m0.sizeStartMax &&
              Near(m0.sizeStartMax, l0.sizeStartMax, 1e-4f) &&
              Near(m0.sizeStartMax, g0.sizeStartMax, 1e-4f) &&
              g0.sizeStartMax <= 3.5f,
          "Splash droplet size must remain naturally bounded and not balloon on large objects");
    Check(s0.originJitterRadius < m0.originJitterRadius && m0.originJitterRadius < l0.originJitterRadius,
          "Splash ring radius must scale monotonically");

    for (const auto &layers : groups)
    {
        for (const QrParticleBurstInfo &layer : layers)
        {
            Check(layer.coneHalfAngleRadians <= kMaxConeRad,
                  "Splash cone half-angle must stay within 45 degrees");
        }
    }
}

void CheckSplashEmissionAndColor(const std::vector<QrParticleBurstInfo> &largeBursts,
                                 bool expectZeroEmission)
{
    if (expectZeroEmission)
    {
        for (const QrParticleBurstInfo &layer : largeBursts)
        {
            Check(Near(layer.emission, 0.0f) &&
                      (layer.flags & QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT) == 0u &&
                      (layer.flags & QR_GPU_PARTICLE_FLAG_ADDITIVE_BLEND_BIT) == 0u,
                  "Water/Acid splash layers must stay strictly non-emissive");
        }
        return;
    }
    Check(largeBursts[0].emission >= 5.0f && largeBursts[1].renderMode == QR_GPU_PARTICLE_RENDER_SPARK,
          "Lava splash must carry incandescent emission + spark layer");
}

void CheckSplashMonotonicity(EditorParticleMediumType liquid, bool expectZeroEmission)
{
    EditorLiquidSplashParams smallP;
    smallP.liquid = liquid;
    smallP.sizeScale = 0.25f;
    smallP.impactEnergy = 0.85f;
    EditorLiquidSplashParams medP = smallP;
    medP.sizeScale = 1.0f;
    medP.impactEnergy = 1.0f;
    EditorLiquidSplashParams largeP = smallP;
    largeP.sizeScale = 2.8f;
    largeP.impactEnergy = 1.6f;
    EditorLiquidSplashParams giantP = smallP;
    giantP.sizeScale = 6.0f;
    giantP.impactEnergy = 2.0f;

    std::vector<std::vector<QrParticleBurstInfo>> groups(4u);
    BuildEditorLiquidSplashBurstsQuakeUnits(smallP, groups[0]);
    BuildEditorLiquidSplashBurstsQuakeUnits(medP, groups[1]);
    BuildEditorLiquidSplashBurstsQuakeUnits(largeP, groups[2]);
    BuildEditorLiquidSplashBurstsQuakeUnits(giantP, groups[3]);

    CheckSplashLayerLayout(liquid, groups);
    CheckSplashScalingAndCones(groups);
    CheckSplashEmissionAndColor(groups[2], expectZeroEmission);
}

void VerifyRainDripAndSmokePresets()
{
    EditorParticleEmitterDef rain;
    ApplyEditorParticlePreset(EditorParticlePreset::WeatherRain, rain);
    Check(Near(rain.sizeStartMinUnits, rain.sizeStartMaxUnits) && Near(rain.sizeEndScale, 1.0f) &&
              rain.shatterOnCollision && rain.spawnBoxHalfExtents[0] > 0.0f && rain.direction[2] < -0.5f,
          "WeatherRain preset must have uniform drop size, box spawn, and shatterOnCollision");

    EditorParticleEmitterDef drip;
    ApplyEditorParticlePreset(EditorParticlePreset::WaterDrip, drip);
    Check(Near(drip.sizeStartMinUnits, drip.sizeStartMaxUnits) && drip.shatterOnCollision &&
              drip.direction[2] < -0.5f,
          "WaterDrip preset must have uniform drop size and shatterOnCollision");

    EditorParticleEmitterDef smoke;
    ApplyEditorParticlePreset(EditorParticlePreset::VolumetricSmoke, smoke);
    Check(smoke.softDepthFade && smoke.spawnBoxHalfExtents[2] > 0.0f && Near(smoke.emission, 0.0f),
          "VolumetricSmoke preset must enable softDepthFade and box spawn");
}

void VerifyModParticleYamlRoundTrip()
{
    EditorParticleEmitterDef rain;
    ApplyEditorParticlePreset(EditorParticlePreset::WeatherRain, rain);
    rain.name = "ad_courtyard_rain";
    rain.killOnCollision = true;
    rain.killOnLiquidEntry = true;

    EditorParticleEmitterDef smoke;
    ApplyEditorParticlePreset(EditorParticlePreset::VolumetricSmoke, smoke);

    std::string yaml = "ad_map:\n  fog:\n    density: 0\n";
    MergeEditorLevelParticlesYaml(yaml, "ad_map", { rain, smoke }, {});
    Check(yaml.find("spawn_box_half_extents") != std::string::npos &&
              yaml.find("shatter_on_collision: 1") != std::string::npos &&
              yaml.find("soft_depth_fade: 1") != std::string::npos,
          "YAML missing new box/shatter/soft_depth_fade keys");

    std::vector<EditorParticleEmitterDef> loaded;
    std::vector<EditorVectorFieldDef> loadedVf;
    ReadEditorLevelParticlesYaml(yaml, "ad_map", loaded, loadedVf);
    Check(loaded.size() == 2u &&
              Near(loaded[0].spawnBoxHalfExtents[0], 128.0f) &&
              loaded[0].shatterOnCollision && loaded[0].killOnCollision &&
              loaded[0].killOnLiquidEntry && loaded[1].softDepthFade,
          "YAML round-trip mismatch for box/shatter/soft_depth_fade fields");
}

void TestLiquidSplashesRainShatterAndModPresets()
{
    CheckSplashMonotonicity(EditorParticleMediumType::Water, true);
    CheckSplashMonotonicity(EditorParticleMediumType::Slime, true);
    CheckSplashMonotonicity(EditorParticleMediumType::Lava, false);

    // Acid splash uses main acidColor aesthetic (yellow-green olive, stronger G than B, 0 emission).
    const float customAcid[3] = { 122.0f / 255.0f, 143.0f / 255.0f, 21.0f / 255.0f };
    EditorLiquidSplashParams acidP;
    acidP.liquid = EditorParticleMediumType::Slime;
    acidP.acidColor = customAcid;
    acidP.emissionScale = 4.0f;
    std::vector<QrParticleBurstInfo> acidBursts;
    BuildEditorLiquidSplashBurstsQuakeUnits(acidP, acidBursts);
    Check(acidBursts[0].colorStart.data[1] > acidBursts[0].colorStart.data[0] &&
              acidBursts[0].colorStart.data[0] > acidBursts[0].colorStart.data[2] &&
              Near(acidBursts[0].emission, 0.0f),
          "Acid splash color must match main acid olive ratio with 0 emission even if emissionScale > 1");

    VerifyRainDripAndSmokePresets();
    VerifyModParticleYamlRoundTrip();
}

void TestLiquidSplashValidationAndDefaults(const QrFloat3D &worldUpY)
{
    QrParticleBurstInfo bursts[4] = {};
    Check(qrBuildLiquidSplashBursts(nullptr, nullptr, 4u, bursts) == 0u,
          "qrBuildLiquidSplashBursts must reject null splash info");

    QrLiquidSplashInfo invalid = {};
    invalid.medium = QR_PARTICLE_MEDIUM_AIR;
    Check(qrBuildLiquidSplashBursts(&invalid, nullptr, 4u, bursts) == 0u,
          "qrBuildLiquidSplashBursts must reject AIR medium");
    invalid.medium = QR_PARTICLE_MEDIUM_CUSTOM;
    Check(qrBuildLiquidSplashBursts(&invalid, nullptr, 4u, bursts) == 0u,
          "qrBuildLiquidSplashBursts must reject CUSTOM medium");
    const uint32_t outOfRangeMedium = 99u;
    std::memcpy(&invalid.medium, &outOfRangeMedium, sizeof(outOfRangeMedium));
    Check(qrBuildLiquidSplashBursts(&invalid, nullptr, 4u, bursts) == 0u,
          "qrBuildLiquidSplashBursts must reject out-of-range medium");

    QrLiquidSplashInfo water = {};
    water.medium = QR_PARTICLE_MEDIUM_WATER;
    water.origin = { { 1.0f, 2.0f, 3.0f } };
    Check(qrBuildLiquidSplashBursts(&water, &worldUpY, 0u, nullptr) == 2u,
          "qrBuildLiquidSplashBursts water count query must return 2 bursts (drops + bubbles)");

    const uint32_t waterCount = qrBuildLiquidSplashBursts(&water, &worldUpY, 4u, bursts);
    Check(waterCount == 2u, "Water splash must build 2 bursts (no smoke/mist)");
    Check(Near(bursts[0].direction.data[0], 0.0f) &&
              Near(bursts[0].direction.data[1], 1.0f) &&
              Near(bursts[0].direction.data[2], 0.0f),
          "Zero splash normal must fall back to pWorldUp");
    Check(bursts[0].renderMode == QR_GPU_PARTICLE_RENDER_LIQUID &&
              bursts[0].stain.kind == QR_SURFACE_STAIN_WATER &&
              (bursts[0].flags & QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT) != 0u &&
              Near(bursts[0].emission, 0.0f),
          "Water splash primary burst properties mismatch");
    Check(Near(bursts[0].origin.data[1], 2.0f + 1.5f * 0.025f, 1e-3f) &&
              bursts[1].origin.data[1] < 2.0f,
          "Water drops must spawn slightly above surface and bubbles below surface");
}

void TestLiquidSplashVelocityTiltAndConeBudget(const QrFloat3D &worldUpY)
{
    QrParticleBurstInfo bursts[4] = {};
    QrLiquidSplashInfo tilted = {};
    tilted.medium = QR_PARTICLE_MEDIUM_WATER;
    tilted.origin = { { 1.0f, 2.0f, 3.0f } };
    tilted.normal = worldUpY;
    tilted.velocity = { { 8.0f, -2.0f, 0.0f } };
    tilted.useCustomColor = QR_TRUE;
    tilted.customColor = { { 0.25f, 0.50f, 0.75f } };
    Check(qrBuildLiquidSplashBursts(&tilted, &worldUpY, 4u, bursts) == 2u,
          "Tilted water splash must emit 2 bursts");
    Check(bursts[0].direction.data[0] > 0.10f && bursts[0].direction.data[1] > 0.95f &&
              Near(bursts[1].direction.data[0], 0.0f) && Near(bursts[1].direction.data[1], 1.0f),
          "Velocity tilt must gently bias water drops without tilting bubbles");
    Check(Near(bursts[0].colorStart.data[0], 0.25f) &&
              Near(bursts[0].colorStart.data[1], 0.50f) &&
              Near(bursts[0].colorStart.data[2], 0.75f),
          "useCustomColor must override water splash linear RGB tint");

    const float maxTotalAngleRad = 45.05f * (3.14159265358979323846f / 180.0f);
    for (QrParticleMediumKind med : { QR_PARTICLE_MEDIUM_WATER, QR_PARTICLE_MEDIUM_SLIME, QR_PARTICLE_MEDIUM_LAVA })
    {
        QrLiquidSplashInfo highVel = {};
        highVel.medium = med;
        highVel.origin = tilted.origin;
        highVel.velocity = { { 20.0f, -2.0f, 0.0f } };
        QrParticleBurstInfo hvBursts[4] = {};
        const uint32_t expectedCnt = (med == QR_PARTICLE_MEDIUM_WATER) ? 2u : 3u;
        const uint32_t cnt = qrBuildLiquidSplashBursts(&highVel, &worldUpY, 4u, hvBursts);
        Check(cnt == expectedCnt, "High-velocity splash burst count mismatch");
        for (uint32_t i = 0u; i < cnt; i++)
        {
            const float dotN = std::clamp(
                hvBursts[i].direction.data[0] * worldUpY.data[0] +
                    hvBursts[i].direction.data[1] * worldUpY.data[1] +
                    hvBursts[i].direction.data[2] * worldUpY.data[2],
                -1.0f, 1.0f);
            const float tiltAngle = std::acos(dotN);
            Check(tiltAngle + hvBursts[i].coneHalfAngleRadians <= maxTotalAngleRad,
                  "Tilted splash outer cone boundary exceeded 45 degrees from surface normal");
        }
    }
}

void TestLiquidSplashFlagsAndMedia(const QrFloat3D &worldUpY)
{
    QrParticleBurstInfo bursts[4] = {};
    QrLiquidSplashInfo noStainWater = {};
    noStainWater.medium = QR_PARTICLE_MEDIUM_WATER;
    noStainWater.origin = { { 1.0f, 2.0f, 3.0f } };
    noStainWater.flags = QR_LIQUID_SPLASH_DISABLE_MIST_BIT |
                         QR_LIQUID_SPLASH_DISABLE_BUBBLES_BIT |
                         QR_LIQUID_SPLASH_DISABLE_STAIN_BIT |
                         QR_LIQUID_SPLASH_SCREEN_DROPS_BIT;
    Check(qrBuildLiquidSplashBursts(&noStainWater, &worldUpY, 4u, bursts) == 1u,
          "DISABLE_MIST | DISABLE_BUBBLES must emit only 1 water burst");
    Check((bursts[0].flags & QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT) == 0u &&
              (bursts[0].flags & QR_GPU_PARTICLE_FLAG_SCREEN_ACID_BIT) == 0u &&
              bursts[0].stain.kind == QR_SURFACE_STAIN_WATER,
          "DISABLE_STAIN must clear LEAVE_STAIN while keeping water stain kind for fluid optics");

    QrLiquidSplashInfo slime = {};
    slime.medium = QR_PARTICLE_MEDIUM_SLIME;
    slime.flags = QR_LIQUID_SPLASH_DISABLE_STAIN_BIT | QR_LIQUID_SPLASH_SCREEN_DROPS_BIT;
    Check(qrBuildLiquidSplashBursts(&slime, &worldUpY, 4u, bursts) == 3u,
          "Slime splash must emit 3 bursts");
    Check((bursts[0].flags & QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT) == 0u &&
              (bursts[0].flags & QR_GPU_PARTICLE_FLAG_SCREEN_ACID_BIT) != 0u &&
              bursts[0].stain.kind == QR_SURFACE_STAIN_ACID,
          "Slime SCREEN_DROPS + DISABLE_STAIN flags mismatch");

    QrLiquidSplashInfo lava = {};
    lava.medium = QR_PARTICLE_MEDIUM_LAVA;
    lava.flags = QR_LIQUID_SPLASH_DISABLE_MIST_BIT;
    Check(qrBuildLiquidSplashBursts(&lava, &worldUpY, 4u, bursts) == 2u,
          "Lava splash with DISABLE_MIST must emit clots + cinders");
    Check(bursts[0].emission >= 5.0f && bursts[1].renderMode == QR_GPU_PARTICLE_RENDER_SPARK &&
              bursts[1].emission >= 25.0f,
          "Lava splash default emissionScale <= 0 must resolve to full 1.0 emission");
}

void TestQrSpawnLiquidSplashApiAndBuilder()
{
    const QrFloat3D worldUpY = { { 0.0f, 1.0f, 0.0f } };
    TestLiquidSplashValidationAndDefaults(worldUpY);
    TestLiquidSplashVelocityTiltAndConeBudget(worldUpY);
    TestLiquidSplashFlagsAndMedia(worldUpY);
}

void TestUnderwaterBubblesPresetAndModeYaml()
{
    Check(std::string_view(EditorParticleRenderModeLabel(QR_GPU_PARTICLE_RENDER_BUBBLE)) == "bubble",
          "QR_GPU_PARTICLE_RENDER_BUBBLE label must be 'bubble'");

    EditorParticleEmitterDef bub;
    bub.name = "air_bubbles";
    ApplyEditorParticlePreset(EditorParticlePreset::UnderwaterBubbles, bub);
    Check(bub.renderMode == QR_GPU_PARTICLE_RENDER_BUBBLE &&
              bub.popOnLiquidExit && bub.affectedByMedia && bub.buoyancy > 0.0f,
          "UnderwaterBubbles preset must enable bubble render mode, buoyancy, and popOnLiquidExit");

    const QrParticleBurstInfo burst = BuildEditorBurstQuakeUnits(bub);
    Check(burst.renderMode == QR_GPU_PARTICLE_RENDER_BUBBLE &&
              (burst.flags & QR_GPU_PARTICLE_FLAG_POP_ON_LIQUID_EXIT_BIT) != 0u,
          "UnderwaterBubbles burst builder must preserve bubble render mode and pop flag");

    std::string yaml;
    MergeEditorLevelParticlesYaml(yaml, "q1dm4", { bub }, {});
    std::vector<EditorParticleEmitterDef> em;
    std::vector<EditorVectorFieldDef> vf;
    ReadEditorLevelParticlesYaml(yaml, "q1dm4", em, vf);
    Check(em.size() == 1u && em[0].preset == EditorParticlePreset::UnderwaterBubbles &&
              em[0].renderMode == QR_GPU_PARTICLE_RENDER_BUBBLE && em[0].popOnLiquidExit,
          "UnderwaterBubbles YAML round-trip must preserve preset, renderMode, and popOnLiquidExit");

    QrParticleBurstInfo splashBursts[4] = {};
    QrLiquidSplashInfo water = {};
    water.medium = QR_PARTICLE_MEDIUM_WATER;
    const QrFloat3D up = { { 0.0f, 0.0f, 1.0f } };
    Check(qrBuildLiquidSplashBursts(&water, &up, 4u, splashBursts) == 2u &&
              splashBursts[1].renderMode == QR_GPU_PARTICLE_RENDER_BUBBLE,
          "Water splash bubbles burst must use QR_GPU_PARTICLE_RENDER_BUBBLE");
}

void TestLiquidSplashVolumeDominantScaling()
{
    const QrFloat3D up = { { 0.0f, 0.0f, 1.0f } };
    auto makeWater = [&](float sizeScale, float energy)
    {
        QrLiquidSplashInfo s = {};
        s.medium = QR_PARTICLE_MEDIUM_WATER;
        s.normal = up;
        s.sizeScale = sizeScale;
        s.impactEnergy = energy;
        QrParticleBurstInfo out[4] = {};
        const uint32_t n = qrBuildLiquidSplashBursts(&s, &up, 4u, out);
        Check(n == 2u, "Expected water drops + bubbles bursts");
        return std::pair<QrParticleBurstInfo, QrParticleBurstInfo>{ out[0], out[1] };
    };

    const auto bullet = makeWater(0.36f, 1.0f);
    const auto human = makeWater(1.60f, 1.0f);
    const auto monster = makeWater(2.50f, 1.0f);
    Check(bullet.first.count <= 6u && bullet.second.count <= 3u,
          "Small fast projectile must emit minimal water splash drops/bubbles");
    Check(human.first.count >= bullet.first.count * 10u &&
              human.first.speedMax > bullet.first.speedMax &&
              human.first.originJitterRadius > bullet.first.originJitterRadius &&
              human.first.lifetimeMax > bullet.first.lifetimeMax,
          "Humanoid splash must heavily exceed small bullet splash at equal impact speed");
    Check(monster.first.count > human.first.count && monster.first.count >= 150u,
          "Large monster splash must scale above humanoid splash");

    const auto slowHuman = makeWater(1.60f, 0.50f);
    const auto fastHuman = makeWater(1.60f, 2.00f);
    Check(fastHuman.first.count > slowHuman.first.count &&
              fastHuman.first.speedMax > slowHuman.first.speedMax,
          "Impact speed must remain a monotonic secondary modifier");
    const float volRatio = float(human.first.count) / float(std::max(bullet.first.count, 1u));
    const float speedRatio = float(fastHuman.first.count) / float(std::max(slowHuman.first.count, 1u));
    Check(volRatio > speedRatio * 10.0f,
          "Object volume must strongly dominate splash count over impact speed");

    QrAutoLiquidSplashEvent evBuf[4] = {};
    Check(qrConsumeAutoLiquidSplashes(nullptr, 4u, evBuf) == 0u,
          "qrConsumeAutoLiquidSplashes must safely return 0 on null instance");
}

std::vector<QrMediumVolume> BuildBubbleEmitterTestMedia()
{
    QrMediumVolume water = {};
    water.kind = QR_PARTICLE_MEDIUM_WATER;
    water.priority = 1;
    water.worldFromLocal.matrix[0][0] = 4.0f;
    water.worldFromLocal.matrix[1][1] = 4.0f;
    water.worldFromLocal.matrix[2][2] = 4.0f;

    QrMediumVolume slime = {};
    slime.kind = QR_PARTICLE_MEDIUM_SLIME;
    slime.priority = 1;
    slime.worldFromLocal.matrix[0][0] = 2.0f;
    slime.worldFromLocal.matrix[1][1] = 2.0f;
    slime.worldFromLocal.matrix[2][2] = 2.0f;
    slime.worldFromLocal.matrix[0][3] = 10.0f;

    QrMediumVolume lava = {};
    lava.kind = QR_PARTICLE_MEDIUM_LAVA;
    lava.priority = 1;
    lava.worldFromLocal.matrix[0][0] = 2.0f;
    lava.worldFromLocal.matrix[1][1] = 2.0f;
    lava.worldFromLocal.matrix[2][2] = 2.0f;
    lava.worldFromLocal.matrix[0][3] = -10.0f;

    QrMediumVolume airPocket = {};
    airPocket.kind = QR_PARTICLE_MEDIUM_AIR;
    airPocket.priority = 5;
    airPocket.worldFromLocal.matrix[0][0] = 1.0f;
    airPocket.worldFromLocal.matrix[1][1] = 1.0f;
    airPocket.worldFromLocal.matrix[2][2] = 1.0f;
    airPocket.worldFromLocal.matrix[0][3] = 2.0f;

    return { water, slime, lava, airPocket };
}

void VerifySubmergedMoverBubbles(qray::UnderwaterBubbleEmitter &emitter, qray::UnderwaterBubbleFrameContext &fctx)
{
    qray::LiquidWakeMoverBounds sinkingCorpse = {};
    sinkingCorpse.allowAutoSplash = true;
    sinkingCorpse.hasPrev = true;
    sinkingCorpse.prevMin[0] = -0.3f; sinkingCorpse.prevMin[1] = -0.3f; sinkingCorpse.prevMin[2] = 0.2f;
    sinkingCorpse.prevMax[0] =  0.3f; sinkingCorpse.prevMax[1] =  0.3f; sinkingCorpse.prevMax[2] = 1.0f;
    sinkingCorpse.min[0]     = -0.3f; sinkingCorpse.min[1]     = -0.3f; sinkingCorpse.min[2] = 0.14f;
    sinkingCorpse.max[0]     =  0.3f; sinkingCorpse.max[1]     =  0.3f; sinkingCorpse.max[2] = 0.94f;

    qray::LiquidWakeMoverBounds idleCorpse = sinkingCorpse;
    idleCorpse.min[0] = 1.0f; idleCorpse.max[0] = 1.6f;
    idleCorpse.prevMin[0] = 1.0f; idleCorpse.prevMax[0] = 1.6f;
    idleCorpse.min[2] = idleCorpse.prevMin[2] = -2.0f;
    idleCorpse.max[2] = idleCorpse.prevMax[2] = -1.2f;

    qray::LiquidWakeMoverBounds doorMover = sinkingCorpse;
    doorMover.allowAutoSplash = false;

    qray::LiquidWakeMoverBounds airMover = sinkingCorpse;
    airMover.prevMin[2] = 8.2f; airMover.prevMax[2] = 9.0f;
    airMover.min[2] = 8.0f; airMover.max[2] = 8.8f;

    std::vector<qray::LiquidWakeMoverBounds> movers = { idleCorpse, doorMover, airMover };
    std::vector<QrParticleBurstInfo> bursts;
    emitter.Clear();
    fctx.dt = 0.05f;
    fctx.simTime = 0.05f;
    emitter.EmitFromSubmergedMovers(fctx, movers, bursts);
    Check(bursts.empty(), "Stationary, air, and door movers must not emit corpse bubbles");

    movers.push_back(sinkingCorpse);
    emitter.EmitFromSubmergedMovers(fctx, movers, bursts);
    Check(bursts.size() == 1u && bursts[0].count >= 1u &&
              bursts[0].renderMode == QR_GPU_PARTICLE_RENDER_BUBBLE,
          "Sinking submerged corpse (Z-up) must emit rising air bubbles");

    // Verify Y-up coordinate convention too
    emitter.Clear();
    fctx.worldUp[0] = 0.0f; fctx.worldUp[1] = 1.0f; fctx.worldUp[2] = 0.0f;
    qray::LiquidWakeMoverBounds yUpMover = {};
    yUpMover.allowAutoSplash = true;
    yUpMover.hasPrev = true;
    yUpMover.prevMin[0] = -0.3f; yUpMover.prevMin[1] = 0.2f;  yUpMover.prevMin[2] = -0.3f;
    yUpMover.prevMax[0] =  0.3f; yUpMover.prevMax[1] = 1.0f;  yUpMover.prevMax[2] =  0.3f;
    yUpMover.min[0]     = -0.3f; yUpMover.min[1]     = 0.14f; yUpMover.min[2]     = -0.3f;
    yUpMover.max[0]     =  0.3f; yUpMover.max[1]     = 0.94f; yUpMover.max[2]     =  0.3f;
    bursts.clear();
    emitter.EmitFromSubmergedMovers(fctx, { yUpMover }, bursts);
    Check(bursts.size() == 1u && Near(bursts[0].direction.data[1], 1.0f, 0.35f),
          "Sinking submerged corpse (Y-up) must emit bubbles aligned with worldUp");
}

void TestUnderwaterSmokeAndMoverBubbleEmitter()
{
    const std::vector<QrMediumVolume> media = BuildBubbleEmitterTestMedia();
    const float ptWater[3] = { 0.0f, 0.0f, 0.0f };
    const float ptSlime[3] = { 10.0f, 0.0f, 0.0f };
    const float ptLava[3] = { -10.0f, 0.0f, 0.0f };
    const float ptPocket[3] = { 2.0f, 0.0f, 0.0f };
    const float ptAir[3] = { 0.0f, 0.0f, 8.0f };
    Check(qray::FindWaterOrSlimeMediumAt(media, ptWater) == QR_PARTICLE_MEDIUM_WATER, "Point inside water");
    Check(qray::FindWaterOrSlimeMediumAt(media, ptSlime) == QR_PARTICLE_MEDIUM_SLIME, "Point inside slime");
    Check(qray::FindWaterOrSlimeMediumAt(media, ptLava) == QR_PARTICLE_MEDIUM_AIR, "Lava excluded from bubble media");
    Check(qray::FindWaterOrSlimeMediumAt(media, ptPocket) == QR_PARTICLE_MEDIUM_AIR, "High-priority air pocket wins");
    Check(qray::FindWaterOrSlimeMediumAt(media, ptAir) == QR_PARTICLE_MEDIUM_AIR, "Outside volume is air");

    auto makeSmokeVert = [](float x, float y, float z, float age01, float radius, float seed)
    {
        QrVertex v{};
        v.position[0] = x;
        v.position[1] = y;
        v.position[2] = z;
        v.normal[0] = age01;
        v.normal[1] = radius;
        v.normal[2] = seed;
        v.texCoordLayer1[0] = 0.8f;
        v.texCoordLayer1[1] = 1.0f;
        return v;
    };

    const std::vector<QrVertex> mixedVerts = {
        makeSmokeVert(0.0f, 0.0f, 1.0f, 0.1f, 0.25f, 12.0f),
        makeSmokeVert(0.0f, 0.0f, 1.0f, 0.1f, 0.25f, 12.0f),
        makeSmokeVert(0.0f, 0.0f, 1.0f, 0.1f, 0.25f, 12.0f),
        makeSmokeVert(0.0f, 0.0f, 1.0f, 0.1f, 0.25f, 12.0f),
        makeSmokeVert(0.0f, 0.0f, 8.0f, 0.2f, 0.30f, 99.0f),
        makeSmokeVert(0.0f, 0.0f, 8.0f, 0.2f, 0.30f, 99.0f),
        makeSmokeVert(0.0f, 0.0f, 8.0f, 0.2f, 0.30f, 99.0f),
    };
    const std::vector<uint32_t> mixedIdx = { 0u, 1u, 2u, 0u, 2u, 3u, 4u, 5u, 6u };
    QrRasterizedGeometryUploadInfo smokeInfo = {};
    smokeInfo.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT;
    smokeInfo.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_SMOKE | QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE;
    smokeInfo.transform.matrix[0][0] = 1.0f;
    smokeInfo.transform.matrix[1][1] = 1.0f;
    smokeInfo.transform.matrix[2][2] = 1.0f;
    smokeInfo.pVertices = mixedVerts.data();
    smokeInfo.vertexCount = static_cast<uint32_t>(mixedVerts.size());
    smokeInfo.pIndices = mixedIdx.data();
    smokeInfo.indexCount = static_cast<uint32_t>(mixedIdx.size());

    std::vector<QrVertex> filteredVerts;
    std::vector<uint32_t> filteredIdx;
    std::vector<qray::UnderwaterSmokeEvent> smokeEvents;
    Check(qray::FilterUnderwaterSmokeUpload(smokeInfo, media, filteredVerts, filteredIdx, smokeEvents),
          "Mixed batch must strip underwater smoke");
    Check(filteredVerts.size() == 3u && filteredIdx.empty() && filteredVerts[0].position[2] == 8.0f,
          "Only air smoke triangle should survive filtering");
    Check(smokeEvents.size() == 1u && smokeEvents[0].medium == QR_PARTICLE_MEDIUM_WATER,
          "2 triangles of one underwater puff quad must deduplicate into 1 smoke event");

    const std::vector<QrVertex> airVerts = {
        makeSmokeVert(0.0f, 0.0f, 8.0f, 0.2f, 0.30f, 77.0f),
        makeSmokeVert(0.0f, 0.0f, 8.0f, 0.2f, 0.30f, 77.0f),
        makeSmokeVert(0.0f, 0.0f, 8.0f, 0.2f, 0.30f, 77.0f),
    };
    smokeInfo.pVertices = airVerts.data();
    smokeInfo.vertexCount = 3u;
    smokeInfo.pIndices = nullptr;
    smokeInfo.indexCount = 0u;
    filteredVerts.clear();
    smokeEvents.clear();
    Check(!qray::FilterUnderwaterSmokeUpload(smokeInfo, media, filteredVerts, filteredIdx, smokeEvents),
          "All-air smoke batch must return false without rewriting");

    const std::vector<QrVertex> allWaterVerts = {
        makeSmokeVert(0.0f, 0.0f, 0.0f, 0.05f, 0.30f, 55.0f),
        makeSmokeVert(0.0f, 0.0f, 0.0f, 0.05f, 0.30f, 55.0f),
        makeSmokeVert(0.0f, 0.0f, 0.0f, 0.05f, 0.30f, 55.0f),
    };
    smokeInfo.pVertices = allWaterVerts.data();
    smokeInfo.vertexCount = 3u;
    Check(qray::FilterUnderwaterSmokeUpload(smokeInfo, media, filteredVerts, filteredIdx, smokeEvents) &&
              filteredVerts.empty() && smokeEvents.size() == 1u,
          "All-underwater smoke batch must strip cleanly to zero surviving vertices");

    qray::UnderwaterBubbleEmitter emitter;
    qray::UnderwaterBubbleFrameContext fctx = {};
    fctx.dt = 0.016f;
    fctx.simTime = 0.016f;
    fctx.worldUp[0] = 0.0f;
    fctx.worldUp[1] = 0.0f;
    fctx.worldUp[2] = 1.0f;
    fctx.pMediumVolumes = media.data();
    fctx.mediumVolumeCount = static_cast<uint32_t>(media.size());

    std::vector<QrParticleBurstInfo> bursts;
    emitter.EmitFromSmokeEvents(fctx, smokeEvents, bursts);
    Check(bursts.size() == 1u && bursts[0].count >= 3u &&
              bursts[0].renderMode == QR_GPU_PARTICLE_RENDER_BUBBLE &&
              (bursts[0].flags & QR_GPU_PARTICLE_FLAG_POP_ON_LIQUID_EXIT_BIT) != 0u &&
              (bursts[0].flags & QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT) != 0u,
          "Fresh underwater smoke must immediately emit bubble burst");

    bursts.clear();
    fctx.simTime += 0.016f;
    emitter.EmitFromSmokeEvents(fctx, smokeEvents, bursts);
    Check(bursts.empty(), "Immediate repeated frame for tracked puff must respect cooldown");

    fctx.dt = 0.08f;
    fctx.simTime += 0.08f;
    emitter.EmitFromSmokeEvents(fctx, smokeEvents, bursts);
    fctx.simTime += 0.08f;
    emitter.EmitFromSmokeEvents(fctx, smokeEvents, bursts);
    Check(bursts.size() == 1u && bursts[0].count <= 2u,
          "Cooldown expiration for lingering puff must emit gentle trailing bubbles");

    VerifySubmergedMoverBubbles(emitter, fctx);
}

} // namespace

int main()
{
    try
    {
        TestFgaParserAndDirectoryGuard();
        TestBrickResampleAndSpatialFrame();
        TestEditorSpatialScaling();
        TestPresetsAndYamlRoundTrip();
        TestPublicApiValidation();
        TestRotationMathAndVectorFieldAxis();
        TestExplosionHdrPresetAndEmissionScale();
        TestStepEmitterFlickerAndModulateModes();
        TestAutoNearestLightStyleAndYamlRoundTrip();
        TestSurfaceStainsCpuContracts();
        TestMediumVolumeSpatialAndEditorScaling();
        TestMediumPresetsAndYamlRoundTrip();
        TestLiquidSplashesRainShatterAndModPresets();
        TestQrSpawnLiquidSplashApiAndBuilder();
        TestUnderwaterBubblesPresetAndModeYaml();
        TestLiquidSplashVolumeDominantScaling();
        TestUnderwaterSmokeAndMoverBubbleEmitter();
        std::cout << "qray_gpu_particles_tests: all checks passed\n";
        return 0;
    }
    catch (const std::exception &ex)
    {
        std::cerr << "qray_gpu_particles_tests failed: " << ex.what() << '\n';
        return 1;
    }
}
