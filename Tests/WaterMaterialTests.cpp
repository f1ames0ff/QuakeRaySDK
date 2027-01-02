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

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include "qray/qray.h"
#include "Generated/ShaderCommonC.h"
#include "SpatialFrame.h"
#include "WaterPacking.h"
#include "WaterSmoothing.h"
#include "../editor/EditorMaterial.h"
#include "../editor/EditorSession.h"
#include "../editor/Scene.h"

namespace
{

QrMaterial g_nextMaterialHandle = 200;

bool Check(bool condition, const char *message)
{
    if (!condition)
    {
        std::fprintf(stderr, "FAILED: %s\n", message);
        return false;
    }
    return true;
}

bool NearlyEqual(float a, float b, float eps = 1e-3f)
{
    return std::fabs(a - b) <= eps;
}

bool IsExact24BitIntFloat(float value)
{
    return std::isfinite(value) && value >= 0.0f && value <= 16777215.0f &&
           std::floor(value) == value;
}

static_assert(sizeof(qray::ShGeometryInstance) == 256,
              "ShGeometryInstance must stay 256 bytes");
static_assert(QR_GEOMETRY_UPLOAD_WATER_PARAMS_BIT == 16384,
              "QR_GEOMETRY_UPLOAD_WATER_PARAMS_BIT must equal 16384");

bool CheckUnpackedOpticsAndColor(const QrWaterMaterialParams &u)
{
    if (!Check(u.mode == QR_WATER_MODE_WATERFALL && u.useCustomColor == QR_TRUE,
               "water mode / customColor mismatch"))
    {
        return false;
    }
    if (!Check(NearlyEqual(u.color.data[0], 0.25f, 1e-4f) &&
                   NearlyEqual(u.color.data[1], 0.55f, 1e-4f) &&
                   NearlyEqual(u.color.data[2], 0.85f, 1e-4f),
               "water custom color mismatch"))
    {
        return false;
    }
    return Check(NearlyEqual(u.transparency, 0.72f, 1e-4f) &&
                     NearlyEqual(u.ior, 1.33f, 0.025f) &&
                     NearlyEqual(u.thickness, 0.35f, 0.015f) &&
                     NearlyEqual(u.reflection, 0.65f, 0.01f),
                 "water optics mismatch");
}

bool CheckUnpackedWavesAndFoam(const QrWaterMaterialParams &u)
{
    if (!Check(NearlyEqual(u.waveSpeed, 1.75f, 0.04f) &&
                   NearlyEqual(u.waveStrength, 1.4f, 0.04f) &&
                   NearlyEqual(u.waveScale, 0.8f, 0.04f) &&
                   NearlyEqual(u.flowStretch, 5.5f, 0.07f),
               "water wave params mismatch"))
    {
        return false;
    }
    if (!Check(NearlyEqual(u.textureBlend, 0.62f, 0.005f) &&
                   NearlyEqual(u.scrollU, -0.35f, 1e-4f) &&
                   NearlyEqual(u.scrollV, -1.25f, 1e-4f),
               "water texture blend / scroll mismatch"))
    {
        return false;
    }
    if (!Check(NearlyEqual(u.foamIntensity, 1.35f, 0.01f) &&
                   NearlyEqual(u.foamWidth, 0.85f, 0.01f) &&
                   NearlyEqual(u.foamScale, 1.6f, 0.04f),
               "water foam scalar mismatch"))
    {
        return false;
    }
    return Check(NearlyEqual(u.foamColor.data[0], 0.85f, 0.04f) &&
                     NearlyEqual(u.foamColor.data[1], 0.92f, 0.04f) &&
                     NearlyEqual(u.foamColor.data[2], 0.98f, 0.04f),
                 "water foam color mismatch");
}

bool TestPackingRoundTripAndEndpoints()
{
    QrWaterMaterialParams p = qray::DefaultWaterMaterialParams();
    p.mode = QR_WATER_MODE_WATERFALL;
    p.useCustomColor = QR_TRUE;
    p.color = { { 0.25f, 0.55f, 0.85f } };
    p.transparency = 0.72f;
    p.ior = 1.33f;
    p.thickness = 0.35f;
    p.reflection = 0.65f;
    p.waveSpeed = 1.75f;
    p.waveStrength = 1.4f;
    p.waveScale = 0.8f;
    p.flowStretch = 5.5f;
    p.textureBlend = 0.62f;
    p.scrollU = -0.35f;
    p.scrollV = -1.25f;
    p.foamIntensity = 1.35f;
    p.foamWidth = 0.85f;
    p.foamScale = 1.6f;
    p.foamColor = { { 0.85f, 0.92f, 0.98f } };

    const qray::PackedWaterGeometryWords packed = qray::PackWaterParams(p);
    if (!Check((packed.packedWord & qray::kWaterPackedValidBit) != 0u,
               "packed water word missing valid bit") ||
        !Check(IsExact24BitIntFloat(packed.color0Alpha) &&
                   IsExact24BitIntFloat(packed.layerColor2[2]) &&
                   IsExact24BitIntFloat(packed.layerColor2[3]),
               "packed float words must hold exact 24-bit integers"))
    {
        return false;
    }

    const QrWaterMaterialParams u = qray::UnpackWaterParams(packed);
    if (!CheckUnpackedOpticsAndColor(u) || !CheckUnpackedWavesAndFoam(u))
    {
        return false;
    }

    QrWaterMaterialParams volumeMin = qray::DefaultWaterMaterialParams();
    volumeMin.mode = QR_WATER_MODE_VOLUME;
    volumeMin.useCustomColor = QR_FALSE;
    volumeMin.ior = 0.0f;
    const qray::PackedWaterGeometryWords packedMin = qray::PackWaterParams(volumeMin);
    const QrWaterMaterialParams unpackedMin = qray::UnpackWaterParams(packedMin);
    return Check(packedMin.layerColor1[0] == -1.0f &&
                     unpackedMin.mode == QR_WATER_MODE_VOLUME &&
                     unpackedMin.useCustomColor == QR_FALSE &&
                     unpackedMin.ior == 0.0f,
                 "water default color / mode=volume / ior=0 mismatch");
}

bool CheckSanitizedOptics(const QrWaterMaterialParams &clean)
{
    if (!Check(clean.mode == QR_WATER_MODE_WATERFALL &&
                   NearlyEqual(clean.color.data[0], 0.0f) &&
                   NearlyEqual(clean.color.data[1], 0.0f) &&
                   NearlyEqual(clean.color.data[2], 1.0f),
               "water color/mode sanitization failed"))
    {
        return false;
    }
    return Check(NearlyEqual(clean.transparency, 1.0f) &&
                     NearlyEqual(clean.ior, qray::kWaterMaxIor, 0.01f) &&
                     NearlyEqual(clean.thickness, 0.0f) &&
                     NearlyEqual(clean.reflection, 0.0f),
                 "water optics sanitization failed");
}

bool CheckSanitizedWavesAndFoam(const QrWaterMaterialParams &clean)
{
    if (!Check(NearlyEqual(clean.waveSpeed, 0.0f) &&
                   NearlyEqual(clean.waveStrength, qray::kWaterMaxWaveStrength, 0.01f) &&
                   NearlyEqual(clean.waveScale, qray::kWaterMinWaveScale, 0.01f) &&
                   NearlyEqual(clean.flowStretch, qray::kWaterMaxFlowStretch, 0.01f),
               "water waves sanitization failed"))
    {
        return false;
    }
    if (!Check(NearlyEqual(clean.textureBlend, 0.0f) &&
                   NearlyEqual(clean.scrollU, -qray::kWaterMaxScroll) &&
                   NearlyEqual(clean.scrollV, 0.0f),
               "water scroll/blend sanitization failed"))
    {
        return false;
    }
    return Check(NearlyEqual(clean.foamIntensity, qray::kWaterMaxFoamIntensity, 0.01f) &&
                     NearlyEqual(clean.foamWidth, qray::kWaterMinFoamWidthMeters, 0.01f) &&
                     NearlyEqual(clean.foamScale, qray::kWaterMinFoamScale, 0.01f) &&
                     NearlyEqual(clean.foamColor.data[0], 0.0f) &&
                     NearlyEqual(clean.foamColor.data[1], 1.0f) &&
                     NearlyEqual(clean.foamColor.data[2], 0.0f),
                 "water foam sanitization failed");
}

bool TestPackingSanitization()
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();

    QrWaterMaterialParams dirty = qray::DefaultWaterMaterialParams();
    const std::underlying_type_t<QrWaterMode> rawInvalidMode = 99;
    std::memcpy(&dirty.mode, &rawInvalidMode, sizeof(dirty.mode));
    dirty.useCustomColor = QR_TRUE;
    dirty.color = { { nan, -1.0f, 3.0f } };
    dirty.transparency = 2.0f;
    dirty.ior = 10.0f;
    dirty.thickness = inf;
    dirty.reflection = -2.0f;
    dirty.waveSpeed = nan;
    dirty.waveStrength = 50.0f;
    dirty.waveScale = -5.0f;
    dirty.flowStretch = 100.0f;
    dirty.textureBlend = nan;
    dirty.scrollU = -99.0f;
    dirty.scrollV = inf;
    dirty.foamIntensity = 12.0f;
    dirty.foamWidth = -1.0f;
    dirty.foamScale = inf;
    dirty.foamColor = { { nan, 2.5f, -0.5f } };

    const qray::PackedWaterGeometryWords packed = qray::PackWaterParams(dirty);
    const QrWaterMaterialParams clean = qray::UnpackWaterParams(packed);
    return CheckSanitizedOptics(clean) && CheckSanitizedWavesAndFoam(clean);
}

bool TestApplyEditorMaterialWater()
{
    EditorMaterialParams waterMat;
    waterMat.type = EditorMaterialType::Water;
    waterMat.waterMode = EditorWaterMode::Waterfall;
    waterMat.hasWaterColor = true;
    waterMat.waterColor[0] = 0.2f;
    waterMat.waterColor[1] = 0.6f;
    waterMat.waterColor[2] = 0.9f;
    waterMat.waterFoamIntensity = 0.8f;
    waterMat.heightTexture = "waterfall_h";
    waterMat.parallaxScale = 0.1f;

    QrGeometryUploadInfo uploadWater = {};
    ApplyEditorMaterial(waterMat, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, uploadWater);
    const bool waterSet =
        uploadWater.passThroughType == QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT &&
        (uploadWater.flags & QR_GEOMETRY_UPLOAD_WATER_PARAMS_BIT) != 0u &&
        uploadWater.waterParams.mode == QR_WATER_MODE_WATERFALL &&
        uploadWater.waterParams.useCustomColor == QR_TRUE &&
        NearlyEqual(uploadWater.waterParams.foamIntensity, 0.0f) &&
        uploadWater.layerColors[2].data[2] == 0.0f;
    if (!Check(waterSet, "ApplyEditorMaterial failed to populate waterParams"))
    {
        return false;
    }

    EditorMaterialParams derivedWater;
    derivedWater.waterWaveStrength = 1.4f;
    derivedWater.waterFoamIntensity = 0.5f;
    QrGeometryUploadInfo uploadDerived = {};
    ApplyEditorMaterial(derivedWater, QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT,
                        uploadDerived);
    if (!Check((uploadDerived.flags & QR_GEOMETRY_UPLOAD_WATER_PARAMS_BIT) != 0u &&
                   NearlyEqual(uploadDerived.waterParams.waveStrength, 1.4f) &&
                   NearlyEqual(uploadDerived.waterParams.foamIntensity, 0.0f),
               "ApplyEditorMaterial failed for derived water pass-through"))
    {
        return false;
    }

    QrGeometryUploadInfo uploadOnlyReflect = {};
    ApplyEditorMaterial(derivedWater, QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_ONLY_REFLECT,
                        uploadOnlyReflect);
    if (!Check((uploadOnlyReflect.flags & QR_GEOMETRY_UPLOAD_WATER_PARAMS_BIT) != 0u,
               "ApplyEditorMaterial failed for WATER_ONLY_REFLECT"))
    {
        return false;
    }

    EditorMaterialParams glassMat;
    glassMat.type = EditorMaterialType::Glass;
    glassMat.waterFoamIntensity = 1.0f;
    QrGeometryUploadInfo uploadGlass = {};
    ApplyEditorMaterial(glassMat, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, uploadGlass);
    return Check((uploadGlass.flags & QR_GEOMETRY_UPLOAD_WATER_PARAMS_BIT) == 0u,
                 "ApplyEditorMaterial leaked water flag onto non-water surface");
}

bool TestWaterTextureDefaultsAndScroll()
{
    EditorTexture tex;
    tex.name = "textures/liquids/waterfall";
    tex.isNonTracedOverlay = true;
    tex.baseStageIndex = 1u;

    EditorOverlayStage lightmapStage;
    lightmapStage.isLightmap = true;
    EditorOverlayStage baseStage;
    baseStage.map = "textures/liquids/waterfall.tga";
    baseStage.tcMods.push_back({ EditorTcModType::Scroll, EditorWaveType::None, { 0.1f, -0.5f } });
    baseStage.tcMods.push_back({ EditorTcModType::Scroll, EditorWaveType::None, { 0.05f, -0.25f } });
    tex.shaderStages.push_back(lightmapStage);
    tex.shaderStages.push_back(baseStage);

    float su = 0.0f;
    float sv = 0.0f;
    ResolveEditorWaterShaderScroll(&tex, su, sv);
    if (!Check(NearlyEqual(su, 0.15f) && NearlyEqual(sv, -0.75f),
               "ResolveEditorWaterShaderScroll failed"))
    {
        return false;
    }

    EditorMaterialParams autoMat;
    autoMat.type = EditorMaterialType::Water;
    QrGeometryUploadInfo autoUpload = {};
    ApplyEditorMaterial(autoMat, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, autoUpload);
    ApplyEditorWaterTextureDefaults(autoMat, &tex, autoUpload);
    if (!Check(NearlyEqual(autoUpload.waterParams.textureBlend, 0.55f) &&
                   NearlyEqual(autoUpload.waterParams.scrollU, 0.15f) &&
                   NearlyEqual(autoUpload.waterParams.scrollV, -0.75f),
               "ApplyEditorWaterTextureDefaults failed on auto overlay water"))
    {
        return false;
    }

    EditorMaterialParams explicitMat = autoMat;
    explicitMat.waterTextureBlend = 0.9f;
    explicitMat.hasWaterScroll = true;
    explicitMat.waterScrollU = 0.0f;
    explicitMat.waterScrollV = 0.0f;
    QrGeometryUploadInfo explicitUpload = {};
    ApplyEditorMaterial(explicitMat, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, explicitUpload);
    ApplyEditorWaterTextureDefaults(explicitMat, &tex, explicitUpload);
    if (!Check(NearlyEqual(explicitUpload.waterParams.textureBlend, 0.9f) &&
                   NearlyEqual(explicitUpload.waterParams.scrollU, 0.0f) &&
                   NearlyEqual(explicitUpload.waterParams.scrollV, 0.0f),
               "ApplyEditorWaterTextureDefaults clobbered explicit overrides"))
    {
        return false;
    }

    EditorTexture regularWater;
    regularWater.isNonTracedOverlay = false;
    QrGeometryUploadInfo regularUpload = {};
    ApplyEditorMaterial(autoMat, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, regularUpload);
    ApplyEditorWaterTextureDefaults(autoMat, &regularWater, regularUpload);
    return Check(NearlyEqual(regularUpload.waterParams.textureBlend, 0.0f),
                 "Regular pool water should auto-default textureBlend to 0");
}

bool TestSpatialFrameWaterConversion()
{
    QrSpatialConvention conv = {};
    conv.size = sizeof(conv);
    conv.version = QR_SPATIAL_CONVENTION_VERSION;
    conv.sceneXAxis = QR_AXIS_POSITIVE_X;
    conv.sceneYAxis = QR_AXIS_NEGATIVE_Z;
    conv.sceneZAxis = QR_AXIS_POSITIVE_Y;
    conv.hostIsRightHanded = QR_TRUE;

    qray::SpatialFrame frame;
    if (!Check(frame.Configure(conv), "SpatialFrame::Configure failed"))
    {
        return false;
    }

    QrGeometryUploadInfo info = {};
    info.flags = QR_GEOMETRY_UPLOAD_WATER_PARAMS_BIT;
    info.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT;
    info.waterParams = qray::DefaultWaterMaterialParams();
    info.waterParams.useCustomColor = QR_TRUE;
    info.waterParams.color = { { 0.3f, 0.6f, 0.9f } };
    info.waterParams.thickness = 0.25f;
    info.waterParams.foamWidth = 0.6f;

    const QrGeometryUploadInfo converted = frame.Geometry(info);
    return Check(NearlyEqual(converted.waterParams.thickness, 0.25f) &&
                     NearlyEqual(converted.waterParams.foamWidth, 0.6f) &&
                     NearlyEqual(converted.waterParams.color.data[0], 0.3f) &&
                     NearlyEqual(converted.waterParams.color.data[1], 0.6f) &&
                     NearlyEqual(converted.waterParams.color.data[2], 0.9f),
                 "SpatialFrame::Geometry corrupted waterParams");
}

bool TestWaterYamlSessionRoundTrip()
{
    EditorMaterialParams authored;
    authored.type = EditorMaterialType::Water;
    authored.waterMode = EditorWaterMode::Waterfall;
    authored.hasWaterColor = true;
    authored.waterColor[0] = 64.0f / 255.0f;
    authored.waterColor[1] = 160.0f / 255.0f;
    authored.waterColor[2] = 240.0f / 255.0f;
    authored.waterTransparency = 0.78f;
    authored.waterIor = 1.38f;
    authored.waterThickness = 0.25f;
    authored.waterReflection = 0.55f;
    authored.waterWaveSpeed = 1.6f;
    authored.waterWaveStrength = 0.85f;
    authored.waterWaveScale = 1.45f;
    authored.waterFlowStretch = 6.2f;
    authored.waterTextureBlend = 0.7f;
    authored.hasWaterScroll = true;
    authored.waterScrollU = -0.15f;
    authored.waterScrollV = -0.95f;
    authored.waterFoamIntensity = 1.25f;
    authored.waterFoamWidth = 0.9f;
    authored.waterFoamScale = 1.8f;
    authored.waterFoamColor[0] = 1.0f;
    authored.waterFoamColor[1] = 1.0f;
    authored.waterFoamColor[2] = 1.0f;
    authored.waterKeepOverlays = true;

    EditorMaterialsDocument doc;
    doc.LoadFromText("");
    const std::string written =
        doc.WriteMerged({ { "textures/liquids/waterfall", authored } });

    const char *expectedKeys[] = {
        "material_water:",
        "water_mode: waterfall",
        "water_color: 40a0f0",
        "water_transparency:",
        "water_ior:",
        "water_thickness:",
        "water_reflection:",
        "water_wave_speed:",
        "water_wave_strength:",
        "water_wave_scale:",
        "water_flow_stretch:",
        "water_texture_blend:",
        "water_scroll_u:",
        "water_scroll_v:",
        "water_keep_overlays: true",
    };
    for (const char *key : expectedKeys)
    {
        if (!Check(written.find(key) != std::string::npos,
                   (std::string("missing YAML key: ") + key).c_str()))
        {
            return false;
        }
    }

    const char *omittedFoamKeys[] = {
        "water_foam_intensity",
        "water_foam_width",
        "water_foam_scale",
        "water_foam_color",
    };
    for (const char *key : omittedFoamKeys)
    {
        if (!Check(written.find(key) == std::string::npos,
                   (std::string("foam key should not be emitted: ") + key).c_str()))
        {
            return false;
        }
    }

    // Legacy foam keys present in existing YAML files must be ignored on load and stripped on save.
    const std::string legacyYaml =
        written +
        "    water_foam_intensity: 1.5\n"
        "    water_foam_width: 0.9\n"
        "    water_foam_scale: 1.8\n"
        "    water_foam_color: ffffff\n";
    EditorMaterialsDocument reloaded;
    reloaded.LoadFromText(legacyYaml);
    EditorMaterialParams parsed;
    EditorMaterialParams expectedParsed = authored;
    expectedParsed.waterFoamIntensity = 0.0f;
    expectedParsed.waterFoamWidth = 0.45f;
    expectedParsed.waterFoamScale = 1.0f;
    expectedParsed.waterFoamColor[0] = 0.92f;
    expectedParsed.waterFoamColor[1] = 0.96f;
    expectedParsed.waterFoamColor[2] = 1.0f;
    if (!Check(reloaded.ReadMaterial("textures/liquids/waterfall", parsed),
               "failed to read back water YAML entry") ||
        !Check(parsed == expectedParsed, "water YAML round-trip mismatch"))
    {
        return false;
    }

    EditorMaterialParams resetDefaults;
    resetDefaults.type = EditorMaterialType::Water;
    const std::string stripped =
        reloaded.WriteMerged({ { "textures/liquids/waterfall", resetDefaults } });
    if (!Check(stripped.find("material_water: true") != std::string::npos,
               "resetting water params dropped material_water"))
    {
        return false;
    }

    const char *strippedKeys[] = {
        "water_mode",         "water_color",        "water_transparency",
        "water_ior",          "water_thickness",    "water_reflection",
        "water_wave_speed",   "water_wave_strength","water_wave_scale",
        "water_flow_stretch", "water_texture_blend","water_scroll_u",
        "water_scroll_v",     "water_foam_intensity","water_foam_width",
        "water_foam_scale",   "water_foam_color",   "water_keep_overlays",
    };
    for (const char *key : strippedKeys)
    {
        if (!Check(stripped.find(key) == std::string::npos,
                   (std::string("resetting water params left stale key: ") + key).c_str()))
        {
            return false;
        }
    }
    return true;
}

void PushQuad(std::vector<QrVertex> &verts,
              std::vector<uint32_t> &indices,
              const float p[4][3],
              const float n[3])
{
    const uint32_t base = static_cast<uint32_t>(verts.size());
    for (int i = 0; i < 4; i++)
    {
        QrVertex v = {};
        v.position[0] = p[i][0];
        v.position[1] = p[i][1];
        v.position[2] = p[i][2];
        v.normal[0] = n[0];
        v.normal[1] = n[1];
        v.normal[2] = n[2];
        verts.push_back(v);
    }
    const uint32_t tri[6] = { 0, 1, 2, 0, 2, 3 };
    for (uint32_t k : tri)
    {
        indices.push_back(base + k);
    }
}

void BuildWaterCylinder(int sides,
                        float radius,
                        float jitterX,
                        std::vector<QrVertex> &verts,
                        std::vector<uint32_t> &indices)
{
    constexpr float kTwoPi = 6.283185307f;
    for (int i = 0; i < sides; i++)
    {
        const float a0 = kTwoPi * float(i) / float(sides);
        const float a1 = kTwoPi * float(i + 1) / float(sides);
        const float x0 = radius * std::cos(a0) + ((i % 2 == 0) ? jitterX : 0.0f);
        const float y0 = radius * std::sin(a0);
        const float x1 = radius * std::cos(a1);
        const float y1 = radius * std::sin(a1);
        const float quad[4][3] = {
            { x0, y0, 0.0f },
            { x1, y1, 0.0f },
            { x1, y1, 2.0f * radius },
            { x0, y0, 2.0f * radius },
        };
        const float zero[3] = { 0.0f, 0.0f, 0.0f };
        PushQuad(verts, indices, quad, zero);
    }
}

bool CheckCylinderRadialNormals(const std::vector<QrVertex> &verts,
                                const std::vector<qray::WaterVec3> &normals,
                                const char *msg)
{
    for (size_t i = 0; i < verts.size(); i++)
    {
        const float px = verts[i].position[0];
        const float py = verts[i].position[1];
        const float len = std::sqrt(px * px + py * py);
        if (!Check(len > 1e-4f, msg))
        {
            return false;
        }
        const float rx = px / len;
        const float ry = py / len;
        const float dot = rx * normals[i].x + ry * normals[i].y;
        if (!Check(dot > 0.995f && std::fabs(normals[i].z) < 0.05f, msg))
        {
            return false;
        }
    }
    return true;
}

bool TestWaterSmoothNormalsCylinder()
{
    std::vector<QrVertex> verts;
    std::vector<uint32_t> indices;
    BuildWaterCylinder(12, 1.0f, 0.0f, verts, indices);

    QrGeometryUploadInfo upload = {};
    upload.flags = QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT;
    upload.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT;
    upload.vertexCount = static_cast<uint32_t>(verts.size());
    upload.pVertices = verts.data();
    upload.indexCount = static_cast<uint32_t>(indices.size());
    upload.pIndices = indices.data();
    upload.transform.matrix[0][0] = 1.0f;
    upload.transform.matrix[1][1] = 1.0f;
    upload.transform.matrix[2][2] = 1.0f;

    if (!Check(qray::ShouldSmoothWaterGeometry(upload), "cylinder water should smooth"))
    {
        return false;
    }

    std::vector<qray::WaterVec3> normals;
    qray::ComputeWaterSmoothNormals(upload, normals);
    return Check(normals.size() == verts.size(), "cylinder normal count mismatch") &&
           CheckCylinderRadialNormals(verts, normals, "cylinder smooth normals failed");
}

bool TestWaterSmoothNormalsNearSeamAndScale()
{
    std::vector<QrVertex> vertsJitter;
    std::vector<uint32_t> idxJitter;
    BuildWaterCylinder(12, 1.0f, 0.004f, vertsJitter, idxJitter);

    QrGeometryUploadInfo uploadJitter = {};
    uploadJitter.flags = QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT;
    uploadJitter.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_ONLY_REFLECT;
    uploadJitter.vertexCount = static_cast<uint32_t>(vertsJitter.size());
    uploadJitter.pVertices = vertsJitter.data();
    uploadJitter.indexCount = static_cast<uint32_t>(idxJitter.size());
    uploadJitter.pIndices = idxJitter.data();
    uploadJitter.transform.matrix[0][0] = 1.0f;
    uploadJitter.transform.matrix[1][1] = 1.0f;
    uploadJitter.transform.matrix[2][2] = 1.0f;

    std::vector<qray::WaterVec3> normalsJitter;
    qray::ComputeWaterSmoothNormals(uploadJitter, normalsJitter);
    if (!CheckCylinderRadialNormals(vertsJitter, normalsJitter, "near-seam jitter failed to weld"))
    {
        return false;
    }

    std::vector<QrVertex> vertsQuake;
    std::vector<uint32_t> idxQuake;
    BuildWaterCylinder(12, 40.0f, 0.16f, vertsQuake, idxQuake);
    QrGeometryUploadInfo uploadQuake = uploadJitter;
    uploadQuake.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_ACID_REFLECT_REFRACT;
    uploadQuake.vertexCount = static_cast<uint32_t>(vertsQuake.size());
    uploadQuake.pVertices = vertsQuake.data();
    uploadQuake.indexCount = static_cast<uint32_t>(idxQuake.size());
    uploadQuake.pIndices = idxQuake.data();
    uploadQuake.transform.matrix[0][0] = 1.0f / 40.0f;
    uploadQuake.transform.matrix[1][1] = 1.0f / 40.0f;
    uploadQuake.transform.matrix[2][2] = 1.0f / 40.0f;

    std::vector<qray::WaterVec3> normalsQuake;
    qray::ComputeWaterSmoothNormals(uploadQuake, normalsQuake);
    return CheckCylinderRadialNormals(vertsQuake, normalsQuake,
                                      "40 u/m scaled cylinder smooth normals failed");
}

bool TestWaterSmoothNormalsCreaseAndDoubleSided()
{
    std::vector<QrVertex> verts;
    std::vector<uint32_t> indices;
    const float qRight[4][3] = {
        { 1, 0, 0 }, { 1, 1, 0 }, { 1, 1, 1 }, { 1, 0, 1 },
    };
    const float qBack[4][3] = {
        { 1, 1, 0 }, { 0, 1, 0 }, { 0, 1, 1 }, { 1, 1, 1 },
    };
    const float qTopFront[4][3] = {
        { 2, 0, 0 }, { 3, 0, 0 }, { 3, 1, 0 }, { 2, 1, 0 },
    };
    const float qTopBack[4][3] = {
        { 2, 0, 0 }, { 2, 1, 0 }, { 3, 1, 0 }, { 3, 0, 0 },
    };
    const float nx[3] = { 1, 0, 0 };
    const float ny[3] = { 0, 1, 0 };
    const float nzPos[3] = { 0, 0, 1 };
    const float nzNeg[3] = { 0, 0, -1 };
    PushQuad(verts, indices, qRight, nx);
    PushQuad(verts, indices, qBack, ny);
    PushQuad(verts, indices, qTopFront, nzPos);
    PushQuad(verts, indices, qTopBack, nzNeg);

    QrGeometryUploadInfo upload = {};
    upload.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT;
    upload.vertexCount = static_cast<uint32_t>(verts.size());
    upload.pVertices = verts.data();
    upload.indexCount = static_cast<uint32_t>(indices.size());
    upload.pIndices = indices.data();
    upload.transform.matrix[0][0] = 1.0f;
    upload.transform.matrix[1][1] = 1.0f;
    upload.transform.matrix[2][2] = 1.0f;

    std::vector<qray::WaterVec3> normals;
    qray::ComputeWaterSmoothNormals(upload, normals);
    const bool creaseOk =
        NearlyEqual(normals[0].x, 1.0f) && NearlyEqual(normals[4].y, 1.0f) &&
        NearlyEqual(normals[8].z, 1.0f) && NearlyEqual(normals[12].z, -1.0f);
    if (!Check(creaseOk, "90-deg crease or double-sided water normals broken"))
    {
        return false;
    }

    upload.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
    if (!Check(!qray::ShouldSmoothWaterGeometry(upload), "exact normals must skip smoothing"))
    {
        return false;
    }
    upload.flags = 0;
    upload.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    return Check(!qray::ShouldSmoothWaterGeometry(upload), "opaque geometry must skip smoothing");
}

bool TestCoplanarWaterFastPathAndAlternation()
{
    std::vector<QrVertex> flat(4);
    flat[0].position[0] = 0.0f; flat[0].position[1] = 0.0f;
    flat[1].position[0] = 2.0f; flat[1].position[1] = 0.0f;
    flat[2].position[0] = 2.0f; flat[2].position[1] = 2.0f;
    flat[3].position[0] = 0.0f; flat[3].position[1] = 2.0f;
    const uint32_t quadIdx[6] = {0u, 1u, 2u, 0u, 2u, 3u};

    QrGeometryUploadInfo flatUpload = {};
    flatUpload.flags = QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT;
    flatUpload.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT;
    flatUpload.vertexCount = 4u;
    flatUpload.pVertices = flat.data();
    flatUpload.indexCount = 6u;
    flatUpload.pIndices = quadIdx;
    flatUpload.transform.matrix[0][0] = 1.0f;
    flatUpload.transform.matrix[1][1] = 1.0f;
    flatUpload.transform.matrix[2][2] = 1.0f;

    std::vector<qray::WaterVec3> nUp;
    qray::ComputeWaterSmoothNormals(flatUpload, nUp);
    for (const qray::WaterVec3 &n : nUp)
    {
        if (!Check(NearlyEqual(n.x, 0.0f) && NearlyEqual(n.y, 0.0f) && NearlyEqual(n.z, 1.0f),
                   "coplanar fast path failed +Z normal"))
        {
            return false;
        }
    }

    flatUpload.flags = QR_GEOMETRY_UPLOAD_GENERATE_INVERTED_NORMALS_BIT;
    qray::ApplyWaterSmoothNormalsToVertices(flatUpload, flat.data());
    for (const QrVertex &v : flat)
    {
        if (!Check(NearlyEqual(v.normal[0], 0.0f) && NearlyEqual(v.normal[1], 0.0f) &&
                       NearlyEqual(v.normal[2], -1.0f),
                   "inverted coplanar fast path failed -Z normal"))
        {
            return false;
        }
    }

    std::vector<QrVertex> cylVerts;
    std::vector<uint32_t> cylIdx;
    BuildWaterCylinder(12, 1.0f, 0.0f, cylVerts, cylIdx);
    QrGeometryUploadInfo cylUpload = {};
    cylUpload.flags = QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT;
    cylUpload.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT;
    cylUpload.vertexCount = static_cast<uint32_t>(cylVerts.size());
    cylUpload.pVertices = cylVerts.data();
    cylUpload.indexCount = static_cast<uint32_t>(cylIdx.size());
    cylUpload.pIndices = cylIdx.data();
    cylUpload.transform.matrix[0][0] = 1.0f;
    cylUpload.transform.matrix[1][1] = 1.0f;
    cylUpload.transform.matrix[2][2] = 1.0f;

    std::vector<qray::WaterVec3> cylNormals;
    qray::ComputeWaterSmoothNormals(cylUpload, cylNormals);
    return CheckCylinderRadialNormals(cylVerts, cylNormals, "alternation after flat mesh corrupted scratch");
}

bool TestConcurrentWaterSmoothing()
{
    std::vector<QrVertex> baseVerts;
    std::vector<uint32_t> indices;
    BuildWaterCylinder(16, 1.0f, 0.002f, baseVerts, indices);

    std::atomic<bool> allOk{true};
    std::vector<std::thread> workers;
    workers.reserve(4);
    for (int t = 0; t < 4; ++t)
    {
        workers.emplace_back([&, t]() {
            for (int iter = 0; iter < 8; ++iter)
            {
                std::vector<QrVertex> verts = baseVerts;
                QrGeometryUploadInfo upload = {};
                upload.flags = QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT;
                upload.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT;
                upload.vertexCount = static_cast<uint32_t>(verts.size());
                upload.pVertices = verts.data();
                upload.indexCount = static_cast<uint32_t>(indices.size());
                upload.pIndices = indices.data();
                upload.transform.matrix[0][0] = 1.0f;
                upload.transform.matrix[1][1] = 1.0f;
                upload.transform.matrix[2][2] = 1.0f;

                qray::ApplyWaterSmoothNormalsToVertices(upload, verts.data());
                std::vector<qray::WaterVec3> out(verts.size());
                for (size_t i = 0; i < verts.size(); ++i)
                {
                    out[i] = {verts[i].normal[0], verts[i].normal[1], verts[i].normal[2]};
                }
                if (((t + iter) & 1) == 0 &&
                    !CheckCylinderRadialNormals(verts, out, "concurrent smoothing mismatch"))
                {
                    allOk.store(false);
                }
            }
        });
    }
    for (auto &worker : workers)
    {
        worker.join();
    }
    return Check(allOk.load(), "concurrent water smoothing failed");
}

bool TestWave32EvenOddParityBijection()
{
    bool seen[8][8] = {};
    for (uint32_t groupIndex = 0u; groupIndex < 64u; ++groupIndex)
    {
        const uint32_t parity = groupIndex >> 5u;
        const uint32_t lane = groupIndex & 31u;
        const uint32_t localY = lane >> 2u;
        const uint32_t localX = ((lane & 3u) << 1u) | ((localY & 1u) ^ parity);
        if (!Check(localX < 8u && localY < 8u, "Wave32 parity coordinate out of 8x8 bounds"))
        {
            return false;
        }
        if (!Check(!seen[localY][localX], "Wave32 parity mapping produced duplicate coordinate"))
        {
            return false;
        }
        seen[localY][localX] = true;
        const uint32_t expectedParity = (groupIndex < 32u) ? 0u : 1u;
        if (!Check(((localX + localY) & 1u) == expectedParity,
                   "Wave32 parity lane does not match wave even/odd assignment"))
        {
            return false;
        }
    }
    return true;
}

} // namespace

extern "C"
{

QrResult QRCONV qrCreateMaterial(QrInstance, const QrMaterialCreateInfo *, QrMaterial *pResult)
{
    if (pResult == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }
    *pResult = g_nextMaterialHandle++;
    return QR_SUCCESS;
}

QrResult QRCONV qrDestroyMaterial(QrInstance, QrMaterial)
{
    return QR_SUCCESS;
}

} // extern "C"

int main()
{
    const bool ok = TestPackingRoundTripAndEndpoints() && TestPackingSanitization() &&
                    TestApplyEditorMaterialWater() && TestWaterTextureDefaultsAndScroll() &&
                    TestSpatialFrameWaterConversion() && TestWaterYamlSessionRoundTrip() &&
                    TestWaterSmoothNormalsCylinder() && TestWaterSmoothNormalsNearSeamAndScale() &&
                    TestWaterSmoothNormalsCreaseAndDoubleSided() &&
                    TestCoplanarWaterFastPathAndAlternation() && TestConcurrentWaterSmoothing() &&
                    TestWave32EvenOddParityBijection();
    return ok ? 0 : 1;
}
