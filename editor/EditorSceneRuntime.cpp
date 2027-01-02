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

#include "EditorSceneRuntime.h"

#include "EditorLightSelection.h"
#include "EditorParallel.h"
#include "EditorSpatial.h"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <tuple>
#include <unordered_map>

namespace
{

constexpr float kRuntimePi = 3.14159265358979323846f;

std::string LowerAsciiRuntime(std::string_view text)
{
    std::string out(text);
    for (char &ch : out)
    {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

void EmitLog(const EditorRuntimeLogFn &log, const std::string &msg)
{
    if (log)
    {
        log(msg.c_str());
    }
}

QrMediaType ResolveEditorViewerMedia(const std::vector<EditorResolvedMediumVolume> &volumes,
                                     const float viewerPos[3])
{
    if (viewerPos == nullptr)
    {
        return QR_MEDIA_TYPE_VACUUM;
    }

    for (const EditorResolvedMediumVolume &vol : volumes)
    {
        if (vol.kind != EditorParticleMediumType::Water &&
            vol.kind != EditorParticleMediumType::Slime)
        {
            continue;
        }
        const bool inside =
            viewerPos[0] >= vol.boundsMinUnits[0] && viewerPos[0] <= vol.boundsMaxUnits[0] &&
            viewerPos[1] >= vol.boundsMinUnits[1] && viewerPos[1] <= vol.boundsMaxUnits[1] &&
            viewerPos[2] >= vol.boundsMinUnits[2] && viewerPos[2] <= vol.boundsMaxUnits[2];
        if (inside)
        {
            return vol.kind == EditorParticleMediumType::Slime ? QR_MEDIA_TYPE_ACID
                                                               : QR_MEDIA_TYPE_WATER;
        }
    }
    return QR_MEDIA_TYPE_VACUUM;
}

void ClearSurfaceEmissionIfSuppressedOrUnmasked(bool suppressBaseSurfaceEmission,
                                                bool hasValidMaterialEmission,
                                                bool uniformFullTextureEmissive,
                                                QrGeometryUploadInfo &upload)
{
    if (suppressBaseSurfaceEmission ||
        (!hasValidMaterialEmission && !uniformFullTextureEmissive))
    {
        upload.defaultEmission = 0.0f;
    }
}

void BuildFullbrightRmeAndEmission(const EditorTexture &texture, std::vector<uint8_t> &outRme,
                                   EditorMaterialEmission &outEmission)
{
    const size_t pixels = size_t(texture.width) * size_t(texture.height);
    const uint8_t defaultRough = uint8_t(kEditorDefaultRoughness * 255.0f);
    outRme.resize(pixels * 4u);

    double emissR = 0.0;
    double emissG = 0.0;
    double emissB = 0.0;
    double emissMean = 0.0;
    int minX = int(texture.width);
    int minY = int(texture.height);
    int maxX = -1;
    int maxY = -1;

    for (uint32_t y = 0; y < texture.height; y++)
    {
        for (uint32_t x = 0; x < texture.width; x++)
        {
            const size_t p = size_t(y) * size_t(texture.width) + size_t(x);
            const uint8_t fb = texture.fullbright[p];
            const size_t offset = p * 4u;
            outRme[offset + 0] = defaultRough;
            outRme[offset + 1] = 0u;
            outRme[offset + 2] = fb;
            outRme[offset + 3] = 0u;

            if (fb > 0u)
            {
                const float e = float(fb) / 255.0f;
                emissR += texture.rgba[offset + 0] * e;
                emissG += texture.rgba[offset + 1] * e;
                emissB += texture.rgba[offset + 2] * e;
                emissMean += e;
                if (e > kEditorGlowThreshold)
                {
                    minX = std::min(minX, int(x));
                    maxX = std::max(maxX, int(x));
                    minY = std::min(minY, int(y));
                    maxY = std::max(maxY, int(y));
                }
            }
        }
    }

    outEmission = {};
    outEmission.valid = true;
    outEmission.mean = float(emissMean / double(pixels));
    outEmission.meanBase = outEmission.mean;
    if (outEmission.meanBase > 1e-6f)
    {
        const double scale = 1.0 / (double(pixels) * 255.0 * double(outEmission.meanBase));
        outEmission.color[0] = float(emissR * scale);
        outEmission.color[1] = float(emissG * scale);
        outEmission.color[2] = float(emissB * scale);
    }
    FinalizeEditorGlowExtents(minX, minY, maxX, maxY, texture.width, texture.height, outEmission);
    FinalizeEditorGlowUniformity(outRme.data(), texture.width, texture.height, outEmission);
}

int32_t FindTextureIndexByKey(const std::unordered_map<std::string, int32_t> &indexByName,
                              const std::string &key)
{
    static constexpr const char kPrefix[] = "textures/";
    const std::string base = key.rfind(kPrefix, 0) == 0 ? key.substr(sizeof(kPrefix) - 1) : key;

    std::string candidates[4] = { key, base, std::string(), std::string() };
    if (!base.empty() && (base[0] == '*' || base[0] == '#'))
    {
        candidates[2] = base;
        candidates[2][0] = base[0] == '*' ? '#' : '*';
    }
    if (base.size() >= 2 && base[0] == '+' && (base[1] < '0' || base[1] > '9'))
    {
        candidates[3] = "+0" + base.substr(1);
    }

    for (const std::string &candidate : candidates)
    {
        if (candidate.empty())
        {
            continue;
        }
        const auto found = indexByName.find(candidate);
        if (found != indexByName.end())
        {
            return found->second;
        }
    }
    return -1;
}

bool LoadRuntimeImagePixels(const EditorAssetSource &assets, const std::string &key,
                            uint32_t &outWidth, uint32_t &outHeight, std::vector<uint8_t> &outRgba)
{
    if (const EditorFormatAdapter *adapter = GetEditorFormatAdapter();
        adapter != nullptr && adapter->loadExternalImageRgba != nullptr)
    {
        std::string resolved;
        if (adapter->loadExternalImageRgba(&assets, key, outRgba, outWidth, outHeight, resolved))
        {
            return true;
        }
    }
    return LoadEditorExternalImageRgba(assets, key, outWidth, outHeight, outRgba);
}

void BuildDocumentNameIndex(const EditorMaterialsDocument *doc,
                            std::unordered_map<std::string, std::string> &exact,
                            std::unordered_map<std::string, std::string> &stem)
{
    exact.clear();
    stem.clear();
    if (doc == nullptr)
    {
        return;
    }
    for (const std::string &name : doc->MaterialNames())
    {
        const std::string norm = NormalizeEditorAssetPath(name);
        const std::string stripped = StripEditorImageExtension(norm);
        exact.emplace(norm, name);
        stem.emplace(stripped, name);
    }
}

bool ReadDocumentMaterialNormalized(
    const EditorMaterialsDocument *doc,
    const std::unordered_map<std::string, std::string> &exactIndex,
    const std::unordered_map<std::string, std::string> &stemIndex, const std::string &queryName,
    EditorMaterialParams &ioParams)
{
    if (doc == nullptr)
    {
        return false;
    }
    if (doc->ReadMaterial(queryName, ioParams))
    {
        return true;
    }
    const std::string norm = NormalizeEditorAssetPath(queryName);
    if (const auto it = exactIndex.find(norm); it != exactIndex.end())
    {
        return doc->ReadMaterial(it->second, ioParams);
    }
    const std::string stripped = StripEditorImageExtension(norm);
    if (const auto it = stemIndex.find(stripped); it != stemIndex.end())
    {
        return doc->ReadMaterial(it->second, ioParams);
    }
    return false;
}

std::vector<EditorLight> CollectLeadingBspLights(const std::vector<EditorLight> &lights)
{
    std::vector<EditorLight> bsp;
    for (const EditorLight &l : lights)
    {
        if (l.emitterUniqueID != 0)
        {
            break;
        }
        bsp.push_back(l);
    }
    return bsp;
}

EditorLight EditorLightFromLevelEntry(const EditorScene &scene, const EditorLevelLight &entry,
                                      const std::string &defaultClassName)
{
    EditorLight light;
    for (int axis = 0; axis < 3; axis++)
    {
        light.position[axis] = entry.origin[axis];
        light.offset[axis] = entry.offset[axis];
        light.direction[axis] = entry.direction[axis];
    }
    light.hasOffset = entry.hasOffset;
    light.radius = entry.radius * kEditorUnitsPerMeter;
    light.spot = entry.spot;
    light.angleInner = entry.angleInner;
    light.angleOuter = entry.angleOuter;
    light.lightShafts = entry.lightShafts;
    light.lightShaftsPower = entry.lightShaftsPower;
    light.lightShaftsDistance = entry.lightShaftsDistance;
    light.lightShaftsFalloff = entry.lightShaftsFalloff;
    light.heatHaze = entry.heatHaze;
    light.heatHazeStrength = entry.heatHazeStrength;
    light.heatHazeRadius = entry.heatHazeRadius;
    light.heatHazeHeight = entry.heatHazeHeight;
    light.style = entry.style;
    light.forceRasterize = entry.forceRasterize;
    light.enabled = entry.enabled;
    light.className = entry.className.empty() ? defaultClassName : entry.className;
    light.entityName = entry.entityName;
    light.dynamicEntity = entry.dynamicEntity;
    light.hasColor = true;
    ResolveLightClusterFromEffectivePos(scene, light);

    const float tint[3] = { entry.color[0], entry.color[1], entry.color[2] };
    SetEditorLightTint(light, tint);
    SetEditorLightPower(light, entry.intensity);
    ClampEditorLightCone(light);
    return light;
}

struct CutoutBackingMeshSpan
{
    const QrVertex *verts = nullptr;
    uint32_t vertCount = 0;
    const uint32_t *indices = nullptr;
    uint32_t indexCount = 0;
};

void UploadCutoutBackingGeometry(QrInstance instance, QrMaterial backingMaterial,
                                 uint64_t backingUniqueId, bool hasAuthoredNormals,
                                 const CutoutBackingMeshSpan &span)
{
    if (backingMaterial == QR_NO_MATERIAL || span.verts == nullptr || span.vertCount == 0u ||
        span.indices == nullptr || span.indexCount == 0u)
    {
        return;
    }

    std::vector<QrVertex> backingVertices(span.verts, span.verts + span.vertCount);
    std::vector<uint32_t> backingIndices(span.indices, span.indices + span.indexCount);
    OffsetEditorVerticesAlongSmoothNormals(backingVertices, backingIndices, -1.6f);
    std::vector<QrVertex> backingMeterVertices;

    QrGeometryUploadInfo backingUpload = {};
    backingUpload.uniqueID = backingUniqueId;
    backingUpload.flags =
        (hasAuthoredNormals ? 0u : uint32_t(QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT)) |
        uint32_t(QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT);
    backingUpload.geomType = QR_GEOMETRY_TYPE_STATIC;
    backingUpload.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    backingUpload.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    backingUpload.vertexCount = uint32_t(backingVertices.size());
    backingUpload.pVertices = backingVertices.data();
    backingUpload.indexCount = uint32_t(backingIndices.size());
    backingUpload.pIndices = backingIndices.data();
    backingUpload.layerColors[0] = { 1.0f, 1.0f, 1.0f, 1.0f };
    backingUpload.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    backingUpload.texCoordScale[0] = 1.0f;
    backingUpload.texCoordScale[1] = 1.0f;
    backingUpload.defaultRoughness = 0.9f;
    backingUpload.geomMaterial.layerMaterials[0] = backingMaterial;
    backingUpload.transform.matrix[0][0] = 1.0f;
    backingUpload.transform.matrix[1][1] = 1.0f;
    backingUpload.transform.matrix[2][2] = 1.0f;
    EditorMetersGeometry(backingUpload, backingMeterVertices);
    qrUploadGeometry(instance, &backingUpload);
}

bool IsSurfaceBaseStageDisabled(const EditorScene &scene, const EditorSurface &surface,
                                const EditorMaterialParams &params)
{
    const EditorTexture *tex = FindEditorSurfaceTexture(scene, surface);
    if (tex == nullptr || tex->baseStageIndex >= tex->shaderStages.size() ||
        tex->baseStageIndex >= 32u)
    {
        return false;
    }
    return ((params.disabledStagesMask >> tex->baseStageIndex) & 1u) != 0u;
}

bool HasEnabledSurfaceUnderlayStage(const EditorScene &scene, const EditorSurface &surface,
                                    const EditorMaterialParams &params)
{
    const EditorTexture *tex = FindEditorSurfaceTexture(scene, surface);
    if (tex == nullptr || tex->baseStageIndex == 0u ||
        tex->baseStageIndex > tex->shaderStages.size())
    {
        return false;
    }
    for (size_t i = 0; i < tex->baseStageIndex; i++)
    {
        if (!tex->shaderStages[i].isLightmap &&
            (i >= 32u || ((params.disabledStagesMask >> i) & 1u) == 0u))
        {
            return true;
        }
    }
    return false;
}

bool ShouldUploadStaticSurface(const EditorScene &scene, const EditorSurface &surface,
                               const EditorMaterialParams &params)
{
    if (surface.vertices.empty() || surface.indices.empty() || !params.enabled)
    {
        return false;
    }
    if (surface.isOverlayOnly && !EditorMaterialPromotesOverlayToTraced(params))
    {
        return false;
    }
    return !IsSurfaceBaseStageDisabled(scene, surface, params);
}

void LogSurfaceClusterSummary(const EditorScene &scene, uint32_t numClusters,
                              const EditorRuntimeLogFn &log)
{
    if (!log)
    {
        return;
    }
    size_t unclustered = 0;
    size_t distinct = 0;
    uint32_t highest = 0;
    std::vector<uint8_t> seen(numClusters, 0);
    for (const QrVertex &vertex : scene.vertices)
    {
        if (vertex.cluster == 0u)
        {
            unclustered++;
            continue;
        }
        if (vertex.cluster < numClusters && seen[vertex.cluster] == 0u)
        {
            seen[vertex.cluster] = 1u;
            distinct++;
        }
        highest = std::max(highest, vertex.cluster);
    }
    EmitLog(log, "surface clusters: " + std::to_string(scene.vertices.size() - unclustered) + "/" +
                     std::to_string(scene.vertices.size()) + " vertices clustered, " +
                     std::to_string(distinct) + " distinct, max " + std::to_string(highest));
}

bool LoadSkyboxFaceImage(const EditorAssetSource &assets, const std::string &baseKey,
                         const char *suffix, uint32_t &outWidth, uint32_t &outHeight,
                         std::vector<uint8_t> &outRgba)
{
    if (LoadEditorExternalImageRgba(assets, baseKey + suffix, outWidth, outHeight, outRgba))
    {
        return true;
    }
    if (!baseKey.empty() && baseKey.back() != '_')
    {
        return LoadEditorExternalImageRgba(assets, baseKey + "_" + suffix, outWidth, outHeight,
                                           outRgba);
    }
    return false;
}

bool LoadSkyboxFaceWithFallback(const EditorAssetSource &assets, const std::string &baseKey,
                                const std::string &altKey, const char *suffix, uint32_t &outWidth,
                                uint32_t &outHeight, std::vector<uint8_t> &outRgba)
{
    if (LoadSkyboxFaceImage(assets, baseKey, suffix, outWidth, outHeight, outRgba))
    {
        return outWidth > 0 && outHeight > 0 &&
               outRgba.size() >= size_t(outWidth) * size_t(outHeight) * 4u;
    }
    if (baseKey != altKey &&
        LoadSkyboxFaceImage(assets, altKey, suffix, outWidth, outHeight, outRgba))
    {
        return outWidth > 0 && outHeight > 0 &&
               outRgba.size() >= size_t(outWidth) * size_t(outHeight) * 4u;
    }
    return false;
}

struct SkyboxFacePixels
{
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> rgba;
};

bool ResolveSkyboxFaceRgba(const EditorAssetSource &assets, const EditorScene &scene,
                           const std::string &baseKey, const std::string &q1Key, int faceIdx,
                           SkyboxFacePixels &outFace)
{
    static constexpr const char *kSkyboxSuffixes[6] = { "rt", "bk", "lf", "ft", "up", "dn" };
    if (!scene.skyboxName.empty() &&
        LoadSkyboxFaceWithFallback(assets, baseKey, q1Key, kSkyboxSuffixes[faceIdx], outFace.width,
                                   outFace.height, outFace.rgba))
    {
        return true;
    }
    if (scene.generatedSkyboxSize == 0u)
    {
        return false;
    }
    const size_t expectedBytes =
        size_t(scene.generatedSkyboxSize) * size_t(scene.generatedSkyboxSize) * 4u;
    if (scene.generatedSkyboxFaces[size_t(faceIdx)].size() < expectedBytes)
    {
        return false;
    }
    outFace.width = scene.generatedSkyboxSize;
    outFace.height = scene.generatedSkyboxSize;
    outFace.rgba = scene.generatedSkyboxFaces[size_t(faceIdx)];
    return true;
}

void AccumulateSkyboxRgb(const std::vector<uint8_t> &rgba, uint32_t width, uint32_t height,
                         double rgbSum[3], uint64_t &pixelCount)
{
    const size_t pixels = size_t(width) * size_t(height);
    for (size_t p = 0; p < pixels; p++)
    {
        rgbSum[0] += rgba[p * 4 + 0];
        rgbSum[1] += rgba[p * 4 + 1];
        rgbSum[2] += rgba[p * 4 + 2];
    }
    pixelCount += pixels;
}

struct ScrollingSkyContext
{
    const float *origin = nullptr;
    float halfExtent = 0.0f;
};

void ComputeSkyBoxOffset(float s, float t, int axis, float halfExtent, float outOffset[3])
{
    static constexpr int kStToVec[6][3] = {
        { 3, -1, 2 },  { -3, 1, 2 },  { 1, 3, 2 },
        { -1, -3, 2 }, { -2, -1, 3 }, { 2, -1, -3 },
    };
    const float b[3] = { s * halfExtent, t * halfExtent, halfExtent };
    for (int j = 0; j < 3; j++)
    {
        const int k = kStToVec[axis][j];
        const int axisIdx = std::clamp((k < 0 ? -k : k) - 1, 0, 2);
        outOffset[j] = k < 0 ? -b[axisIdx] : b[axisIdx];
    }
}

void ComputeSkyBoxVertex(float s, float t, int axis, const ScrollingSkyContext &ctx,
                         float outPos[3])
{
    float offset[3] = {};
    ComputeSkyBoxOffset(s, t, axis, ctx.halfExtent, offset);
    for (int j = 0; j < 3; j++)
    {
        outPos[j] = offset[j] + ctx.origin[j];
    }
}

void MakeStaticScrollingSkyVertex(const float offsetQuake[3], QrVertex &outVertex)
{
    const float dir[3] = {
        offsetQuake[0],
        offsetQuake[1],
        offsetQuake[2] * 3.0f,
    };
    const float len = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
    const float scale = len > 1e-6f ? (6.0f * 63.0f) / len : 0.0f;

    outVertex = {};
    outVertex.position[0] = EditorMetersLength(offsetQuake[0]);
    outVertex.position[1] = EditorMetersLength(offsetQuake[1]);
    outVertex.position[2] = EditorMetersLength(offsetQuake[2]);
    outVertex.texCoord[0] = dir[0] * scale * (1.0f / 128.0f);
    outVertex.texCoord[1] = dir[1] * scale * (1.0f / 128.0f);
    outVertex.packedColor = 0xFFFFFFFFu;
}

void RebuildScrollingSkyMesh(float halfExtent, std::vector<QrVertex> &outVerts)
{
    static constexpr uint32_t kQuadTri[6] = { 0, 1, 2, 0, 2, 3 };
    outVerts.clear();
    outVerts.reserve(1152);
    for (int axis = 0; axis < 6; axis++)
    {
        const int di = 4;
        const int dj = axis < 4 ? di * 2 : di;
        for (int i = 0; i < di; i++)
        {
            const float s0 = -1.0f + 2.0f * float(i) / float(di);
            const float s1 = -1.0f + 2.0f * float(i + 1) / float(di);
            for (int j = 0; j < dj; j++)
            {
                const float t0 = -1.0f + 2.0f * float(j) / float(dj);
                const float t1 = -1.0f + 2.0f * float(j + 1) / float(dj);
                float corners[4][3];
                ComputeSkyBoxOffset(s0, t0, axis, halfExtent, corners[0]);
                ComputeSkyBoxOffset(s0, t1, axis, halfExtent, corners[1]);
                ComputeSkyBoxOffset(s1, t1, axis, halfExtent, corners[2]);
                ComputeSkyBoxOffset(s1, t0, axis, halfExtent, corners[3]);
                for (uint32_t corner : kQuadTri)
                {
                    QrVertex v = {};
                    MakeStaticScrollingSkyVertex(corners[corner], v);
                    outVerts.push_back(v);
                }
            }
        }
    }
}

void UploadSkyboxGeometry(QrInstance instance, const ScrollingSkyContext &ctx,
                          const QrMaterial materials[6], const uint32_t widths[6],
                          const uint32_t heights[6], const QrFloat4D &skyColor)
{
    static constexpr int kSkyTexOrder[6] = { 0, 2, 1, 3, 4, 5 };
    static constexpr float kCornerST[4][2] = {
        { -1.0f, -1.0f }, { -1.0f, 1.0f }, { 1.0f, 1.0f }, { 1.0f, -1.0f },
    };
    static constexpr uint32_t kQuadTri[6] = { 0, 1, 2, 0, 2, 3 };

    QrRasterizedGeometryUploadInfo upload = {};
    upload.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SKY;
    upload.transform.matrix[0][0] = 1.0f;
    upload.transform.matrix[1][1] = 1.0f;
    upload.transform.matrix[2][2] = 1.0f;
    upload.color = skyColor;

    for (int axis = 0; axis < 6; axis++)
    {
        const int face = kSkyTexOrder[axis];
        if (materials[face] == QR_NO_MATERIAL || widths[face] == 0u || heights[face] == 0u)
        {
            continue;
        }
        const float w = float(widths[face]);
        const float h = float(heights[face]);
        QrVertex corners[4] = {};
        for (int c = 0; c < 4; c++)
        {
            const float s = kCornerST[c][0];
            const float t = kCornerST[c][1];
            float posQuake[3] = {};
            ComputeSkyBoxVertex(s, t, axis, ctx, posQuake);
            float u = (s + 1.0f) * 0.5f;
            float v = (t + 1.0f) * 0.5f;
            u = u * (w - 1.0f) / w + 0.5f / w;
            v = 1.0f - (v * (h - 1.0f) / h + 0.5f / h);

            corners[c].position[0] = EditorMetersLength(posQuake[0]);
            corners[c].position[1] = EditorMetersLength(posQuake[1]);
            corners[c].position[2] = EditorMetersLength(posQuake[2]);
            corners[c].texCoord[0] = u;
            corners[c].texCoord[1] = v;
            corners[c].packedColor = 0xFFFFFFFFu;
        }
        QrVertex faceVerts[6] = {};
        for (int i = 0; i < 6; i++)
        {
            faceVerts[i] = corners[kQuadTri[i]];
        }
        upload.vertexCount = 6;
        upload.pVertices = faceVerts;
        upload.material = materials[face];
        qrUploadRasterizedGeometry(instance, &upload, nullptr, nullptr);
    }
}

float ComputeEditorRenderScale(float renderScalePercent)
{
    if (!(renderScalePercent > 0.0f))
    {
        return 1.0f;
    }
    return std::clamp(renderScalePercent / 100.0f, 0.2f, 1.0f);
}

QrRenderSharpenTechnique SharpenTechniqueForSetting(int32_t sharpenMode)
{
    switch (sharpenMode)
    {
    case 2:
        return QR_RENDER_SHARPEN_TECHNIQUE_AMD_CAS;
    case 1:
        return QR_RENDER_SHARPEN_TECHNIQUE_NAIVE;
    default:
        return QR_RENDER_SHARPEN_TECHNIQUE_NONE;
    }
}

float ResolveEditorSunIntensity(const EditorRenderSettings &settings, const EditorSunState &sun)
{
    if (sun.enabled)
    {
        return sun.radiance;
    }

    const bool timeSunActive = settings.skyType == QR_SKY_TYPE_PROCEDURAL && settings.timeOfDayEnable;
    return timeSunActive ? kEditorSkySunRadiance : 0.0f;
}

bool BuildCelestialDirectionalLight(const EditorRenderSettings &settings, const EditorSunState &sun,
                                    double celestialClockSeconds, QrDirectionalLightUploadInfo &outInfo)
{
    const bool timeSunActive = settings.skyType == QR_SKY_TYPE_PROCEDURAL && settings.timeOfDayEnable;
    if (!sun.enabled && !timeSunActive)
    {
        return false;
    }

    float toSun[3] = {};
    float toMoon[3] = {};
    float celestialRotRad = 0.0f;
    ComputeEditorCelestialFrame(settings, sun, celestialClockSeconds, toSun, toMoon, celestialRotRad);

    const float radiance =
        (sun.radiance > 0.0f ? sun.radiance : kEditorSkySunRadiance) * settings.brightness;
    outInfo = {};
    outInfo.uniqueID = 2;
    outInfo.angularDiameterDegrees = sun.angularDiameter;

    if (!settings.timeOfDayEnable)
    {
        outInfo.color = { radiance * settings.sunColor[0], radiance * settings.sunColor[1],
                          radiance * settings.sunColor[2] };
        outInfo.direction = { -toSun[0], -toSun[1], -toSun[2] };
        return true;
    }

    float trans[3] = {};
    EvalEditorSunGroundTransmittance(settings, toSun, trans);
    if (trans[0] + trans[1] + trans[2] > 1e-4f)
    {
        outInfo.color = { radiance * settings.sunColor[0] * trans[0],
                          radiance * settings.sunColor[1] * trans[1],
                          radiance * settings.sunColor[2] * trans[2] };
        outInfo.direction = { -toSun[0], -toSun[1], -toSun[2] };
        return true;
    }

    if (toMoon[2] > 0.0f && settings.moonIntensity > 0.0f)
    {
        const float phaseScale =
            settings.moonPhase >= 0.0f
                ? (0.18f + 0.82f * std::clamp(settings.moonPhase, 0.0f, 1.0f))
                : 0.7f;
        const float moonScale = radiance * 0.006f * std::max(0.0f, settings.moonIntensity) *
                                phaseScale * std::min(1.0f, toMoon[2] * 5.0f);
        outInfo.color = { moonScale * settings.moonColor[0],
                          moonScale * settings.moonColor[1],
                          moonScale * settings.moonColor[2] };
        outInfo.direction = { -toMoon[0], -toMoon[1], -toMoon[2] };
        return true;
    }
    return false;
}

enum class ForceRasterSplitKind
{
    AllTraced,
    AllRasterized,
    Mixed,
    AllSkipped,
};

struct ForceRasterSplitResult
{
    ForceRasterSplitKind kind = ForceRasterSplitKind::AllTraced;
    std::vector<QrVertex> tracedVerts;
    std::vector<uint32_t> tracedIndices;
    std::vector<QrVertex> rasterVerts;
    std::vector<uint32_t> rasterIndices;
};

bool FaceIsForceRasterized(const EditorSurfaceFace &face, bool materialForceRasterize,
                           const std::vector<uint32_t> &rasterizedAliasIds)
{
    return face.aliasInstanceId != 0u &&
           (materialForceRasterize || std::binary_search(rasterizedAliasIds.begin(),
                                                         rasterizedAliasIds.end(),
                                                         face.aliasInstanceId));
}

bool HasExplicitFaceIndexRanges(const EditorSurface &surface)
{
    for (const EditorSurfaceFace &face : surface.faces)
    {
        if (face.positions.size() >= 3u &&
            (face.indexCount == 0u ||
             uint64_t(face.firstIndex) + uint64_t(face.indexCount) > surface.indices.size()))
        {
            return false;
        }
    }
    return !surface.faces.empty();
}

bool HasSequentialFaceIndexCounts(const EditorSurface &surface)
{
    uint64_t total = 0u;
    for (const EditorSurfaceFace &face : surface.faces)
    {
        if (face.positions.size() >= 3u)
        {
            total += uint64_t(face.positions.size() - 2u) * 3u;
        }
    }
    return total > 0u && total == uint64_t(surface.indices.size());
}

void CompactSurfaceSubset(const EditorSurface &surface, const std::vector<uint32_t> &srcIndices,
                          std::vector<QrVertex> &outVerts, std::vector<uint32_t> &outIndices)
{
    outVerts.clear();
    outIndices.clear();
    if (srcIndices.empty() || surface.vertices.empty())
    {
        return;
    }

    std::vector<uint32_t> remap(surface.vertices.size(), UINT32_MAX);
    outIndices.reserve(srcIndices.size());
    for (const uint32_t idx : srcIndices)
    {
        if (idx >= surface.vertices.size())
        {
            continue;
        }
        if (remap[idx] == UINT32_MAX)
        {
            remap[idx] = uint32_t(outVerts.size());
            outVerts.push_back(surface.vertices[idx]);
        }
        outIndices.push_back(remap[idx]);
    }
}

void AppendFaceTriangleFan(const EditorSurfaceFace &face, std::vector<QrVertex> &outVerts,
                           std::vector<uint32_t> &outIndices)
{
    if (face.positions.size() < 3u)
    {
        return;
    }
    const uint32_t base = uint32_t(outVerts.size());
    const size_t count = face.positions.size();
    for (size_t i = 0; i < count; i++)
    {
        QrVertex v = {};
        std::copy_n(face.positions[i].data, 3, v.position);
        std::copy_n(face.normal, 3, v.normal);
        if (i < face.texCoords.size())
        {
            v.texCoord[0] = face.texCoords[i].data[0];
            v.texCoord[1] = face.texCoords[i].data[1];
        }
        v.packedColor = 0xFFFFFFFFu;
        v.cluster = face.cluster;
        outVerts.push_back(v);
    }
    for (size_t c = 1; c + 1 < count; c++)
    {
        outIndices.push_back(base);
        outIndices.push_back(base + uint32_t(c));
        outIndices.push_back(base + uint32_t(c + 1));
    }
}

bool FaceIsRenderEnabledAt(const std::vector<uint8_t> *faceEnabledMask, size_t faceIndex)
{
    return faceEnabledMask == nullptr || faceEnabledMask->empty() ||
           faceIndex >= faceEnabledMask->size() || (*faceEnabledMask)[faceIndex] != 0u;
}

void CollectMixedIndexedSubsets(const EditorSurface &surface, bool explicitRanges,
                                bool materialForceRasterize,
                                const std::vector<uint32_t> &rasterizedAliasIds,
                                const std::vector<uint8_t> *faceEnabledMask,
                                ForceRasterSplitResult &out)
{
    std::vector<uint32_t> rawTraced;
    std::vector<uint32_t> rawRaster;
    uint32_t cursor = 0u;
    for (size_t f = 0; f < surface.faces.size(); f++)
    {
        const EditorSurfaceFace &face = surface.faces[f];
        const uint32_t count =
            explicitRanges
                ? face.indexCount
                : (face.positions.size() >= 3u ? uint32_t(face.positions.size() - 2u) * 3u : 0u);
        const uint32_t first = explicitRanges ? face.firstIndex : cursor;
        cursor += count;
        if (!FaceIsRenderEnabledAt(faceEnabledMask, f))
        {
            continue;
        }
        std::vector<uint32_t> &dst =
            FaceIsForceRasterized(face, materialForceRasterize, rasterizedAliasIds) ? rawRaster
                                                                                     : rawTraced;
        dst.insert(dst.end(), surface.indices.begin() + first,
                   surface.indices.begin() + first + count);
    }
    CompactSurfaceSubset(surface, rawTraced, out.tracedVerts, out.tracedIndices);
    CompactSurfaceSubset(surface, rawRaster, out.rasterVerts, out.rasterIndices);
}

struct SplitScanSummary
{
    bool anyEnabled = false;
    bool anyTraced = false;
    bool anyRasterized = false;
};

SplitScanSummary ScanSurfaceSplitFlags(const EditorSurface &surface, bool materialForceRasterize,
                                         const std::vector<uint32_t> &rasterizedAliasIds,
                                         const std::vector<uint8_t> *faceEnabledMask)
{
    SplitScanSummary sum;
    for (size_t f = 0; f < surface.faces.size(); f++)
    {
        if (!FaceIsRenderEnabledAt(faceEnabledMask, f))
        {
            continue;
        }
        sum.anyEnabled = true;
        if (FaceIsForceRasterized(surface.faces[f], materialForceRasterize, rasterizedAliasIds))
        {
            sum.anyRasterized = true;
        }
        else
        {
            sum.anyTraced = true;
        }
    }
    return sum;
}

bool ShouldSkipForceRasterSplit(const EditorSurface &surface, bool materialForceRasterize,
                                const std::vector<uint32_t> &rasterizedAliasIds,
                                const std::vector<uint8_t> *faceEnabledMask)
{
    const bool hasMask = faceEnabledMask != nullptr && !faceEnabledMask->empty();
    return surface.faces.empty() ||
           (!materialForceRasterize && rasterizedAliasIds.empty() && !hasMask);
}

void AppendUnindexedSurfaceFacesSplit(const EditorSurface &surface, bool materialForceRasterize,
                                      const std::vector<uint32_t> &rasterizedAliasIds,
                                      const std::vector<uint8_t> *faceEnabledMask,
                                      ForceRasterSplitResult &out)
{
    for (size_t f = 0; f < surface.faces.size(); f++)
    {
        if (!FaceIsRenderEnabledAt(faceEnabledMask, f))
        {
            continue;
        }
        const EditorSurfaceFace &face = surface.faces[f];
        if (FaceIsForceRasterized(face, materialForceRasterize, rasterizedAliasIds))
        {
            AppendFaceTriangleFan(face, out.rasterVerts, out.rasterIndices);
        }
        else
        {
            AppendFaceTriangleFan(face, out.tracedVerts, out.tracedIndices);
        }
    }
}

ForceRasterSplitResult SplitSurfaceForceRasterized(
    const EditorSurface &surface, bool materialForceRasterize,
    const std::vector<uint32_t> &rasterizedAliasIds,
    const std::vector<uint8_t> *faceEnabledMask)
{
    ForceRasterSplitResult out;
    if (ShouldSkipForceRasterSplit(surface, materialForceRasterize, rasterizedAliasIds,
                                   faceEnabledMask))
    {
        return out;
    }

    const bool hasMask = faceEnabledMask != nullptr && !faceEnabledMask->empty();
    const SplitScanSummary sum =
        ScanSurfaceSplitFlags(surface, materialForceRasterize, rasterizedAliasIds, faceEnabledMask);
    if (!sum.anyEnabled)
    {
        out.kind = ForceRasterSplitKind::AllSkipped;
        return out;
    }
    if (!sum.anyRasterized && !hasMask)
    {
        return out;
    }
    if (!sum.anyTraced && !hasMask)
    {
        out.kind = ForceRasterSplitKind::AllRasterized;
        return out;
    }

    out.kind = ForceRasterSplitKind::Mixed;
    const bool explicitRanges = HasExplicitFaceIndexRanges(surface);
    if (explicitRanges || HasSequentialFaceIndexCounts(surface))
    {
        CollectMixedIndexedSubsets(surface, explicitRanges, materialForceRasterize,
                                   rasterizedAliasIds, faceEnabledMask, out);
        return out;
    }

    AppendUnindexedSurfaceFacesSplit(surface, materialForceRasterize, rasterizedAliasIds,
                                     faceEnabledMask, out);
    return out;
}

void ApplyEditorFrameGeneration(QrInstance instance, const EditorRenderSettings &settings)
{
    QrFrameGenerationInfo fgInfo = {};
    fgInfo.mode = (settings.frameGenMode >= 0 && settings.frameGenMode <= 2)
        ? static_cast<QrFrameGenerationMode>(settings.frameGenMode)
        : QR_FRAME_GENERATION_MODE_OFF;
    if (fgInfo.mode != QR_FRAME_GENERATION_MODE_OFF &&
        !qrIsFrameGenerationAvailable(instance, fgInfo.mode))
    {
        fgInfo.mode = QR_FRAME_GENERATION_MODE_OFF;
    }
    fgInfo.allowAsyncCompute = settings.frameGenAsync ? QR_TRUE : QR_FALSE;
    qrSetFrameGeneration(instance, &fgInfo);
}

void SyncEditorSubdivisionParams(QrInstance instance, const EditorRenderSettings &settings)
{
    if (instance == nullptr)
    {
        return;
    }
    QrSubdivisionParams subd = {};
    subd.enabled = settings.subdEnabled ? QR_TRUE : QR_FALSE;
    subd.scheme = (settings.subdScheme == 1)
                      ? QR_SUBDIVISION_SCHEME_CATMULL_CLARK
                      : QR_SUBDIVISION_SCHEME_LOOP;
    subd.maxLevel = uint32_t(std::clamp(settings.subdLevel, 0, 2));
    subd.creaseAngleDeg = std::clamp(settings.subdCreaseAngle, 0.0f, 180.0f);
    subd.phongStrength = std::clamp(settings.subdPhong, 0.0f, 1.0f);
    subd.bakedNormalBasis = settings.subdBakedNormals ? QR_TRUE : QR_FALSE;
    subd.lodLevel2Distance = std::max(0.0f, settings.subdLodNear);
    subd.lodLevel1Distance = std::max(subd.lodLevel2Distance, settings.subdLodFar);
    qrSetSubdivisionParams(instance, &subd);
}

} // namespace

void ApplyEditorResolutionParams(QrInstance instance, const EditorRenderSettings &settings,
                                 uint32_t clientWidth, uint32_t clientHeight,
                                 QrDrawFrameRenderResolutionParams &out)
{
    const float scale = ComputeEditorRenderScale(settings.renderScale);
    const uint32_t rw = std::max<uint32_t>(1u, uint32_t(float(clientWidth) * scale));
    const uint32_t rh = std::max<uint32_t>(1u, uint32_t(float(clientHeight) * scale));
    out.customRenderSize = { rw, rh };
    out.pPixelizedRenderSize = nullptr;
    out.sharpenTechnique = SharpenTechniqueForSetting(settings.sharpenMode);
    out.upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_LINEAR;
    out.resolutionMode = QR_RENDER_RESOLUTION_MODE_CUSTOM;

    if (instance == nullptr)
    {
        return;
    }

    if (settings.upscaleDlss >= 1 && settings.upscaleDlss <= 5 &&
        qrIsRenderUpscaleTechniqueAvailable(instance, QR_RENDER_UPSCALE_TECHNIQUE_NVIDIA_DLSS))
    {
        static constexpr QrRenderResolutionMode kDlssModes[5] = {
            QR_RENDER_RESOLUTION_MODE_QUALITY,
            QR_RENDER_RESOLUTION_MODE_BALANCED,
            QR_RENDER_RESOLUTION_MODE_PERFORMANCE,
            QR_RENDER_RESOLUTION_MODE_ULTRA_PERFORMANCE,
            QR_RENDER_RESOLUTION_MODE_CUSTOM,
        };
        out.upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_NVIDIA_DLSS;
        out.resolutionMode = kDlssModes[settings.upscaleDlss - 1];
    }

    static constexpr QrRenderResolutionMode kFsrResModes[6] = {
        QR_RENDER_RESOLUTION_MODE_NATIVE_AA,
        QR_RENDER_RESOLUTION_MODE_QUALITY,
        QR_RENDER_RESOLUTION_MODE_BALANCED,
        QR_RENDER_RESOLUTION_MODE_PERFORMANCE,
        QR_RENDER_RESOLUTION_MODE_ULTRA_PERFORMANCE,
        QR_RENDER_RESOLUTION_MODE_CUSTOM,
    };
    if (settings.upscaleFsr31 >= 1 && settings.upscaleFsr31 <= 6 &&
        qrIsRenderUpscaleTechniqueAvailable(instance, QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR3))
    {
        out.upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR3;
        out.resolutionMode = kFsrResModes[settings.upscaleFsr31 - 1];
    }
    if (settings.upscaleFsr4 >= 1 && settings.upscaleFsr4 <= 6 &&
        qrIsRenderUpscaleTechniqueAvailable(instance, QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR4))
    {
        out.upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR4;
        out.resolutionMode = kFsrResModes[settings.upscaleFsr4 - 1];
    }

    ApplyEditorFrameGeneration(instance, settings);
}

void EditorSceneRuntime::ClearDynamicMaterialCache()
{
    m_dynamicMaterialCache.clear();
    m_dynamicMaterialRawCache[0].clear();
    m_dynamicMaterialRawCache[1].clear();
}

bool EditorSceneRuntime::LoadBspSceneMemory(const std::vector<uint8_t> &bytes,
                                            const std::string &sourceName,
                                            const uint8_t *palette768,
                                            const EditorSceneLoadOptions &options,
                                            std::string &error)
{
    ClearDynamicMaterialCache();
    InvalidatePreparedEmissiveCache();
    m_baseSceneCountsCaptured = false;
    overlayCache.InvalidateSceneTextureIndex();
    overlayCache.InvalidateOverlayGeometryCaches();
    overlayCache.ClearStaticEmissiveOverlays();
    InvalidateHeatHazeCache();
    decorations.clear();
    hasSavedDecorations = false;
    decorationModelCache.clear();
    liveDynamicDecorationIndex = -1;
    ClearOverlayRuntimeState();
    ClearSurfaceRuntimeState();
    if (!LoadEditorSceneBspMemory(bytes, sourceName, palette768, scene, error, options))
    {
        return false;
    }
    SplitEditorSceneOverlayInstances(scene);
    BuildEditorSceneSurfaceIslands(scene);
    CaptureBaseSceneCounts();
    levelEffects = GenerateLavaHeatEffectsFromScene(scene);
    hasSavedEffects = false;
    localLightVolumes = GenerateEditorLocalLightVolumes(scene);
    hasSavedLocalVolumes = false;
    mediumVolumesDirty = true;
    return true;
}

bool EditorSceneRuntime::ExtractBspLightsMemory(const std::vector<uint8_t> &bytes,
                                                const std::string &sourceName,
                                                const EditorSceneLoadOptions &options,
                                                std::string &error)
{
    std::vector<EditorLight> extracted;
    if (!ExtractEditorSceneBspLightsMemory(bytes, sourceName, scene, extracted, error, options))
    {
        return false;
    }

    scene.bspLights = std::move(extracted);
    scene.bspLightsExtracted = true;
    scene.bspLightsMultiplayer = options.multiplayer;
    return true;
}

void EditorSceneRuntime::ApplySceneRenderDefaults()
{
    if (scene.usesExternalLightingModel && scene.hasSun)
    {
        sun.enabled = true;
        sun.pitch = std::clamp(scene.sunElevation, -89.0f, 89.0f);
        float yaw = std::fmod(scene.sunDegrees + 180.0f, 360.0f);
        if (yaw < 0.0f)
        {
            yaw += 360.0f;
        }
        sun.yaw = yaw;
        sun.radiance = kEditorSkySunRadiance * std::clamp(scene.sunIntensity / 80.0f, 0.25f, 8.0f);
        std::copy_n(scene.sunColor, 3, settings.sunColor);
    }

    if (!scene.usesExternalLightingModel)
    {
        return;
    }

    if (!scene.skyboxName.empty() || scene.generatedSkyboxSize > 0u)
    {
        settings.skyType = QR_SKY_TYPE_CUBEMAP;
    }
    settings.volumeType = 0;
    settings.lightShafts = false;
    settings.godRays = false;
}

EditorMaterialParams EditorSceneRuntime::DefaultMaterialParamsFor(
    const std::string &name, const EditorAssetSource *assets) const
{
    EditorMaterialParams params;
    EditorTexture adapterDefaults;
    const EditorTexture *tex = FindEditorSceneTextureByName(scene, name);
    if (tex == nullptr && assets != nullptr)
    {
        if (const EditorFormatAdapter *adapter = GetEditorFormatAdapter();
            adapter != nullptr && adapter->populateMaterialDefaults != nullptr &&
            adapter->populateMaterialDefaults(assets, name, adapterDefaults))
        {
            tex = &adapterDefaults;
        }
    }
    if (tex == nullptr)
    {
        return params;
    }

    if (tex->isMirrorShader)
    {
        params.mirror = true;
    }
    if (!tex->defaultNormalTexture.empty())
    {
        params.normalTexture = tex->defaultNormalTexture;
        params.bumpScale = 1.0f;
    }
    if (!tex->defaultHeightTexture.empty())
    {
        params.heightTexture = tex->defaultHeightTexture;
    }
    if (!tex->defaultGlossTexture.empty())
    {
        params.glossTexture = tex->defaultGlossTexture;
        params.glossEnabled = true;
    }
    if (!tex->defaultEmissiveTexture.empty())
    {
        params.emissiveTexture = tex->defaultEmissiveTexture;
        params.emissiveEnabled = true;
    }
    if (scene.usesExternalLightingModel && (tex->isEmissiveShader || !tex->fullbright.empty()))
    {
        params.emissiveEnabled = true;
    }
    return params;
}

void EditorSceneRuntime::ApplyMaterialsDocuments(const EditorMaterialsDocument &activeDoc,
                                                 const EditorMaterialsDocument *baseDoc,
                                                 size_t *outLoaded, size_t *outInherited,
                                                 const EditorAssetSource *assets)
{
    ClearDynamicMaterialCache();
    BuildDocumentNameIndex(&activeDoc, m_activeDocIndex.exact, m_activeDocIndex.stem);
    BuildDocumentNameIndex(baseDoc, m_baseDocIndex.exact, m_baseDocIndex.stem);
    InvalidatePreparedEmissiveCache();

    size_t loaded = 0;
    size_t inherited = 0;
    for (size_t i = 0; i < materials.Count(); i++)
    {
        const std::string &name = materials.NameAt(i);
        EditorMaterialParams params = DefaultMaterialParamsFor(name, assets);
        if (activeDoc.ReadMaterial(name, params))
        {
            loaded++;
        }
        else if (baseDoc != nullptr && baseDoc->ReadMaterial(name, params))
        {
            inherited++;
        }
        materials.At(i) = params;
    }

    if (outLoaded != nullptr)
    {
        *outLoaded = loaded;
    }
    if (outInherited != nullptr)
    {
        *outInherited = inherited;
    }
    mediumVolumesDirty = true;
    RebuildHeatHazeCache();
}

int EditorSceneRuntime::ApplyConfigText(const std::string &text)
{
    const int applied = ApplyEditorConfigText(text, settings, sun);
    if (applied > 0 && settings.skyBrightness <= 0.001f)
    {
        settings.skyBrightness = 1.0f;
    }
    return applied;
}

namespace
{
void InheritBspLightEntityMetadata(const std::vector<EditorLight> &bspLights, EditorLight &light)
{
    if (bspLights.empty())
    {
        return;
    }
    if (!light.entityName.empty())
    {
        const std::string target = LowerAsciiRuntime(light.entityName);
        for (const EditorLight &bsp : bspLights)
        {
            if (!bsp.entityName.empty() && LowerAsciiRuntime(bsp.entityName) == target)
            {
                light.dynamicEntity = light.dynamicEntity || bsp.dynamicEntity;
                return;
            }
        }
        return;
    }
    const std::string cls = LowerAsciiRuntime(light.className);
    float bestDist2 = 1.0f;
    const EditorLight *best = nullptr;
    for (const EditorLight &bsp : bspLights)
    {
        if (bsp.entityName.empty())
        {
            continue;
        }
        if (!cls.empty() && !bsp.className.empty() && LowerAsciiRuntime(bsp.className) != cls)
        {
            continue;
        }
        const float dx = light.position[0] - bsp.position[0];
        const float dy = light.position[1] - bsp.position[1];
        const float dz = light.position[2] - bsp.position[2];
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 <= bestDist2)
        {
            bestDist2 = d2;
            best = &bsp;
        }
    }
    if (best != nullptr)
    {
        light.entityName = best->entityName;
        light.dynamicEntity = light.dynamicEntity || best->dynamicEntity;
    }
}
} // namespace

EditorLevelApplyResult EditorSceneRuntime::ApplyLevelDocument(const EditorLevelDocument &levelDoc,
                                                              const std::string &levelKey)
{
    EditorLevelApplyResult result;
    result.read = levelDoc.ReadLevel(levelKey);
    result.hasSky = result.read.hasSky;
    result.hasFog = result.read.hasFog;
    result.hasLights = result.read.hasLights;

    if (result.read.hasSky)
    {
        ApplyEditorSkyScope(result.read.sky, true, settings, sun);
    }

    emitterLightOverrides = levelDoc.ReadEmitterLights();

    if (result.read.hasFog)
    {
        std::copy_n(result.read.fog.color, 3, settings.fogColor);
        settings.fogDensity = std::max(0.0f, result.read.fog.density);
        settings.fogEnabled = result.read.fog.enabled && settings.fogDensity > 0.0f;
    }

    if (result.read.hasLights)
    {
        const bool hasStandard = HasSavedStandardLightsBlock(result.read.lights);
        result.replacedStandardLights = hasStandard;
        if (hasStandard)
        {
            scene.lights.clear();
        }
        customLights.clear();

        for (const EditorLevelLight &entry : result.read.lights)
        {
            if (hasStandard && IsSavedStandardLightEntry(entry))
            {
                EditorLight light = EditorLightFromLevelEntry(scene, entry, "light");
                InheritBspLightEntityMetadata(scene.bspLights, light);
                scene.lights.push_back(std::move(light));
            }
            else
            {
                customLights.push_back(EditorLightFromLevelEntry(scene, entry, "custom"));
            }
        }
    }

    ReadEditorLevelParticlesYaml(levelDoc.Text(), levelKey, particleEmitters, vectorFields);
    ReadEditorLevelEffectBindingsYaml(levelDoc.Text(), levelKey, levelEffectBindings);
    for (EditorParticleEmitterDef &em : particleEmitters)
    {
        em.cluster = ResolveEditorLightCluster(scene, em.origin);
        if (em.cluster == QR_CLUSTER_NONE)
        {
            em.cluster = 0u;
        }
    }
    particlesDirty = true;

    if (result.read.hasEffects)
    {
        levelEffects = result.read.effects;
        hasSavedEffects = true;
        result.hasEffects = true;
    }
    else
    {
        levelEffects = GenerateLavaHeatEffectsFromScene(scene);
        hasSavedEffects = false;
    }
    result.generatedMarkerEffects = AppendSpriteMarkerEmitters(scene, levelEffects);
    syncedLevelEffects.clear();
    levelEffectsRuntime.Reset();
    particlesDirty = true;

    std::vector<EditorLocalLightVolume> parsedLocalVolumes;
    bool hasLocalBlock = false;
    ReadEditorLocalLightVolumesYaml(levelDoc.Text(), levelKey, parsedLocalVolumes, hasLocalBlock);
    if (hasLocalBlock)
    {
        localLightVolumes = std::move(parsedLocalVolumes);
        hasSavedLocalVolumes = true;
        result.hasLocalVolumes = true;
    }
    else
    {
        localLightVolumes = GenerateEditorLocalLightVolumes(scene);
        hasSavedLocalVolumes = false;
    }

    if (scene.surfaceIslands.empty() && !scene.surfaces.empty())
    {
        BuildEditorSceneSurfaceIslands(scene);
    }
    ReadEditorLevelOverlaysYaml(levelDoc.Text(), levelKey, overlayState, hasSavedOverlays);
    result.hasOverlays = hasSavedOverlays;
    RebuildAuthoredDecalCache();
    ReadEditorLevelSurfacesYaml(levelDoc.Text(), levelKey, surfaceState, hasSavedSurfaces);
    result.hasSurfaces = hasSavedSurfaces;
    RebuildSurfaceMask();
    InvalidatePreparedEmissiveCache();

    return result;
}

void EditorSceneRuntime::ReapplyGeneratedLights()
{
    const std::vector<EditorLight> currentBspLights = CollectLeadingBspLights(scene.lights);
    scene.lights = currentBspLights;
    for (const EditorGeneratedLightBase &base : generatedLightBases)
    {
        const EditorEmitterLightOverride *ov =
            FindEditorEmitterOverride(emitterLightOverrides, base.name, base.uniqueID);
        scene.lights.push_back(ResolveEditorSingleGeneratedLight(base, ov, settings, scene));
    }
}

namespace
{

void PackEmbeddedRmaMasks(const EditorTexture &texture, size_t pixels, std::vector<uint8_t> &rme)
{
    for (size_t p = 0; p < pixels; p++)
    {
        if (texture.roughnessMask.size() == pixels)
        {
            rme[p * 4u + 0u] = texture.roughnessMask[p];
        }
        if (texture.metallicMask.size() == pixels)
        {
            rme[p * 4u + 1u] = texture.metallicMask[p];
        }
    }
}

void BuildPoolMaterialRme(const EditorTexture &texture, size_t pixels,
                          EditorMaterialEmission &outEmission, std::vector<uint8_t> &rme,
                          const void *&outRmePtr)
{
    const bool packEmbeddedMasks = texture.defaultGlossTexture.empty();
    if (texture.fullbright.size() == pixels)
    {
        BuildFullbrightRmeAndEmission(texture, rme, outEmission);
        if (packEmbeddedMasks)
        {
            PackEmbeddedRmaMasks(texture, pixels, rme);
        }
        outRmePtr = rme.data();
        return;
    }
    if (!packEmbeddedMasks ||
        (texture.roughnessMask.size() != pixels && texture.metallicMask.size() != pixels))
    {
        return;
    }
    const uint8_t defaultRough = uint8_t(kEditorDefaultRoughness * 255.0f);
    rme.resize(pixels * 4u, 0u);
    for (size_t p = 0; p < pixels; p++)
    {
        rme[p * 4u + 0u] = defaultRough;
    }
    PackEmbeddedRmaMasks(texture, pixels, rme);
    outRmePtr = rme.data();
}

} // namespace

bool EditorSceneRuntime::BuildPoolMaterialCreateInfo(const EditorTexture &texture,
                                                     std::vector<uint8_t> &outRme,
                                                     EditorMaterialEmission &outEmission,
                                                     QrMaterialCreateInfo &outInfo)
{
    outRme.clear();
    outEmission = {};
    outInfo = {};
    const size_t pixels = size_t(texture.width) * size_t(texture.height);
    if (texture.width == 0u || texture.height == 0u || texture.rgba.size() != pixels * 4u)
    {
        return false;
    }

    outInfo.size = { texture.width, texture.height };
    outInfo.textures.pDataAlbedoAlpha = texture.rgba.data();
    outInfo.filter = QR_SAMPLER_FILTER_LINEAR;
    outInfo.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
    outInfo.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;
    BuildPoolMaterialRme(texture, pixels, outEmission, outRme,
                         outInfo.textures.pDataRoughnessMetallicEmission);
    return true;
}

bool EditorSceneRuntime::CreatePoolMaterial(QrInstance instance, const EditorTexture &texture,
                                            QrMaterial &outMaterial,
                                            EditorMaterialEmission &outEmission)
{
    outMaterial = QR_NO_MATERIAL;
    outEmission = {};
    if (instance == nullptr)
    {
        return false;
    }

    std::vector<uint8_t> rme;
    QrMaterialCreateInfo info = {};
    if (!BuildPoolMaterialCreateInfo(texture, rme, outEmission, info))
    {
        return false;
    }
    return qrCreateMaterial(instance, &info, &outMaterial) == QR_SUCCESS;
}

QrGeometryPassThroughType EditorSceneRuntime::PassThroughTypeForSurface(EditorSurfaceKind kind)
{
    switch (kind)
    {
    case EditorSurfaceKind::Water:
        return QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT;
    case EditorSurfaceKind::Slime:
        return QR_GEOMETRY_PASS_THROUGH_TYPE_ACID_REFLECT_REFRACT;
    case EditorSurfaceKind::Fence:
        return QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED;
    default:
        return QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    }
}

uint32_t EditorSceneRuntime::PopulatePoolMaterials(QrInstance instance)
{
    textureMaterials.assign(scene.textures.size(), QR_NO_MATERIAL);
    textureEmissions.assign(scene.textures.size(), EditorMaterialEmission{});

    uint32_t created = 0;
    for (size_t i = 0; i < scene.textures.size(); i++)
    {
        if (scene.textures[i].gpuPoolDeferred)
        {
            continue;
        }
        if (CreatePoolMaterial(instance, scene.textures[i], textureMaterials[i],
                               textureEmissions[i]))
        {
            created++;
        }
    }
    return created;
}

bool EditorSceneRuntime::CreateTextureMaterials(QrInstance instance,
                                                const EditorAssetSource &assets,
                                                const EditorRuntimeLogFn &log)
{
    if (instance == nullptr)
    {
        return false;
    }

    materialBakes.Destroy(instance);
    dynamicMaterialBakes.Destroy(instance);
    ClearDynamicMaterialCache();
    InvalidatePreparedEmissiveCache();
    overlayCache.InvalidateSceneTextureIndex();
    overlayCache.ClearStaticEmissiveOverlays();
    DestroyPoolMaterials(instance);

    for (size_t i = 0; i < scene.textures.size(); i++)
    {
        const std::string key = NormalizeEditorAssetPath(scene.textures[i].name);
        if (!key.empty())
        {
            textureIndexByName.emplace(key, int32_t(i));
        }
    }
    for (const EditorSurface &surface : scene.surfaces)
    {
        if (surface.texture >= 0 && !surface.textureName.empty())
        {
            textureIndexByName.emplace(NormalizeEditorAssetPath(surface.textureName),
                                       surface.texture);
        }
    }

    const uint32_t created = PopulatePoolMaterials(instance);
    CreateScrollingSkyMaterials(instance, assets, log);
    EmitLog(log, "texture materials: " + std::to_string(created) + "/" +
                     std::to_string(scene.textures.size()));
    return true;
}

bool EditorSceneRuntime::RecreatePoolAndSkyMaterials(QrInstance instance,
                                                     const EditorAssetSource &assets,
                                                     const EditorRuntimeLogFn &log)
{
    if (instance == nullptr)
    {
        return false;
    }

    materialBakes.Destroy(instance);
    dynamicMaterialBakes.Destroy(instance);
    ClearDynamicMaterialCache();
    InvalidatePreparedEmissiveCache();
    DestroyOverlayMaterials(instance);
    DestroySkyMaterials(instance);
    for (QrMaterial &material : textureMaterials)
    {
        if (material != QR_NO_MATERIAL)
        {
            qrDestroyMaterial(instance, material);
            material = QR_NO_MATERIAL;
        }
    }

    const uint32_t created = PopulatePoolMaterials(instance);
    CreateScrollingSkyMaterials(instance, assets, log);
    EmitLog(log, "texture materials restored: " + std::to_string(created) + "/" +
                     std::to_string(scene.textures.size()));
    return true;
}

int32_t EditorSceneRuntime::TextureIndexByName(const std::string &name) const
{
    const std::string key = NormalizeEditorAssetPath(name);
    if (key.empty() || key == "none")
    {
        return -1;
    }
    return FindTextureIndexByKey(textureIndexByName, key);
}

namespace
{

void MaterializeDeferredPoolSlot(QrInstance instance, size_t index, EditorScene &scene,
                                 std::vector<QrMaterial> &textureMaterials,
                                 std::vector<EditorMaterialEmission> &textureEmissions)
{
    if (instance == nullptr || index >= scene.textures.size() ||
        index >= textureMaterials.size() || textureMaterials[index] != QR_NO_MATERIAL)
    {
        return;
    }
    EditorTexture &texture = scene.textures[index];
    QrMaterial material = QR_NO_MATERIAL;
    EditorMaterialEmission emission;
    if (EditorSceneRuntime::CreatePoolMaterial(instance, texture, material, emission))
    {
        textureMaterials[index] = material;
        if (index < textureEmissions.size())
        {
            textureEmissions[index] = emission;
        }
        texture.gpuPoolDeferred = false;
    }
}

void RegisterExternalTextureAliases(const std::string &key, int32_t newIndex,
                                    std::unordered_map<std::string, int32_t> &indexByName)
{
    indexByName.emplace(key, newIndex);
    static constexpr const char kPrefix[] = "textures/";
    if (key.rfind(kPrefix, 0) == 0)
    {
        indexByName.emplace(key.substr(sizeof(kPrefix) - 1), newIndex);
    }
    const std::string stem = StripEditorImageExtension(key);
    if (!stem.empty())
    {
        indexByName.emplace(stem, newIndex);
    }
}

} // namespace

int32_t EditorSceneRuntime::ResolveOrLoadTexture(QrInstance instance,
                                                 const EditorAssetSource &assets,
                                                 const std::string &name,
                                                 bool createGpuPoolMaterial)
{
    const std::string key = NormalizeEditorAssetPath(name);
    if (key.empty() || key == "none")
    {
        return -1;
    }
    if (const int32_t existing = TextureIndexByName(key); existing >= 0)
    {
        if (createGpuPoolMaterial)
        {
            MaterializeDeferredPoolSlot(instance, size_t(existing), scene, textureMaterials,
                                        textureEmissions);
        }
        return existing;
    }
    if (missingExternalTextures.count(key) != 0u)
    {
        return -1;
    }

    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> rgba;
    if (!LoadRuntimeImagePixels(assets, key, width, height, rgba))
    {
        missingExternalTextures.insert(key);
        return -1;
    }

    const int32_t newIndex = int32_t(scene.textures.size());
    EditorTexture texture;
    texture.name = key;
    texture.width = width;
    texture.height = height;
    texture.rgba = std::move(rgba);
    texture.isExternal = true;
    texture.gpuPoolDeferred = !createGpuPoolMaterial;
    scene.textures.push_back(std::move(texture));
    overlayCache.InvalidateSceneTextureIndex();

    QrMaterial material = QR_NO_MATERIAL;
    EditorMaterialEmission emission;
    if (instance != nullptr && createGpuPoolMaterial)
    {
        CreatePoolMaterial(instance, scene.textures.back(), material, emission);
    }
    textureMaterials.push_back(material);
    textureEmissions.push_back(emission);
    RegisterExternalTextureAliases(key, newIndex, textureIndexByName);
    return newIndex;
}

QrMaterial EditorSceneRuntime::SurfaceMaterial(const EditorSurface &surface,
                                               QrMaterial fallbackMaterial) const
{
    if (surface.texture >= 0 && size_t(surface.texture) < textureMaterials.size())
    {
        const QrMaterial material = textureMaterials[size_t(surface.texture)];
        if (material != QR_NO_MATERIAL)
        {
            return material;
        }
    }
    return fallbackMaterial;
}

EditorMaterialEmission EditorSceneRuntime::MaterialEmissionOf(QrMaterial material) const
{
    const EditorMaterialEmission baked = materialBakes.EmissionOf(material);
    if (baked.valid)
    {
        return baked;
    }
    const EditorMaterialEmission dynBaked = dynamicMaterialBakes.EmissionOf(material);
    if (dynBaked.valid)
    {
        return dynBaked;
    }
    const size_t count = std::min(textureMaterials.size(), textureEmissions.size());
    for (size_t i = 0; i < count; i++)
    {
        if (textureMaterials[i] == material)
        {
            return textureEmissions[i];
        }
    }
    return EditorMaterialEmission{};
}

QrMaterial EditorSceneRuntime::SurfaceMaterialWithOverride(QrInstance instance,
                                                           const EditorAssetSource &assets,
                                                           const EditorSurface &surface,
                                                           const EditorMaterialParams &params,
                                                           QrMaterial fallbackMaterial)
{
    const std::string &effectiveName = materials.EffectiveNameFor(surface);
    const auto resolve = [&](const std::string &name) {
        return ResolveOrLoadTexture(instance, assets, name, false);
    };

    const QrMaterial baked =
        materialBakes.Get(instance, effectiveName, params, scene, textureMaterials, resolve);
    if (baked != QR_NO_MATERIAL)
    {
        return baked;
    }

    int32_t index = ResolveOrLoadTexture(instance, assets, params.baseTexture);
    if (index < 0 && !effectiveName.empty() && effectiveName != surface.textureName)
    {
        index = TextureIndexByName(effectiveName);
        if (index >= 0 && size_t(index) < scene.textures.size() &&
            scene.textures[size_t(index)].gpuPoolDeferred)
        {
            ResolveOrLoadTexture(instance, assets, effectiveName, true);
        }
    }
    if (index >= 0 && size_t(index) < textureMaterials.size() &&
        textureMaterials[size_t(index)] != QR_NO_MATERIAL)
    {
        return textureMaterials[size_t(index)];
    }
    if (surface.texture >= 0 && size_t(surface.texture) < scene.textures.size() &&
        scene.textures[size_t(surface.texture)].gpuPoolDeferred)
    {
        ResolveOrLoadTexture(instance, assets, scene.textures[size_t(surface.texture)].name, true);
    }
    return SurfaceMaterial(surface, fallbackMaterial);
}

void EditorSceneRuntime::ResolveUnbakedDynamicMaterial(QrInstance instance,
                                                       const EditorAssetSource &assets,
                                                       const std::string &shaderName,
                                                       EditorDynamicMaterialResult &result)
{
    int32_t albedoIdx = -1;
    if (!result.params.baseTexture.empty())
    {
        albedoIdx = ResolveOrLoadTexture(instance, assets, result.params.baseTexture);
        if (albedoIdx >= 0 && size_t(albedoIdx) < textureMaterials.size())
        {
            result.surfaceMaterial = textureMaterials[size_t(albedoIdx)];
            result.lightMaterial = result.surfaceMaterial;
            result.emission = textureEmissions[size_t(albedoIdx)];
        }
    }
    else
    {
        albedoIdx = ResolveOrLoadTexture(instance, assets, shaderName, true);
    }

    const EditorTexture *albedoTex =
        (albedoIdx >= 0 && size_t(albedoIdx) < scene.textures.size())
            ? &scene.textures[size_t(albedoIdx)]
            : nullptr;
    if (!IsEditorUniformFullTextureEmissive(result.params, albedoTex))
    {
        return;
    }

    result.emission.valid = true;
    result.emission.uniform = true;
    result.emission.mean = 1.0f;
    result.emission.meanBase = 1.0f;
    result.emission.hasGlow = false;
    if (!ComputeEditorTextureMeanAlbedoRgb(albedoTex, result.params.baseFactor,
                                           result.emission.color))
    {
        result.emission.color[0] = 1.0f;
        result.emission.color[1] = 1.0f;
        result.emission.color[2] = 1.0f;
    }
}

const EditorDynamicMaterialResult *EditorSceneRuntime::ResolveDynamicMaterialRef(
    QrInstance instance, const EditorAssetSource &assets, const std::string &shaderName,
    const EditorMaterialsDocument *activeDoc, const EditorMaterialsDocument *baseDoc,
    bool forceEnvBase)
{
    auto &rawCache = m_dynamicMaterialRawCache[forceEnvBase ? 1 : 0];
    if (const auto rawIt = rawCache.find(std::string_view(shaderName)); rawIt != rawCache.end())
    {
        return rawIt->second;
    }

    const std::string norm = NormalizeEditorAssetPath(shaderName);
    const std::string cacheKey = forceEnvBase ? (norm + "|env") : norm;
    if (const auto cached = m_dynamicMaterialCache.find(cacheKey);
        cached != m_dynamicMaterialCache.end())
    {
        const EditorDynamicMaterialResult *ptr = &cached->second;
        rawCache.emplace(shaderName, ptr);
        return ptr;
    }

    EditorDynamicMaterialResult result;
    const int32_t tableIdx = materials.IndexOf(shaderName);
    if (tableIdx >= 0)
    {
        result.params = materials.At(size_t(tableIdx));
        result.hasAuthoredOverride = true;
    }
    else
    {
        result.params = DefaultMaterialParamsFor(shaderName, &assets);
        if (ReadDocumentMaterialNormalized(activeDoc, m_activeDocIndex.exact,
                                           m_activeDocIndex.stem, shaderName, result.params) ||
            ReadDocumentMaterialNormalized(baseDoc, m_baseDocIndex.exact, m_baseDocIndex.stem,
                                           shaderName, result.params))
        {
            result.hasAuthoredOverride = true;
        }
    }

    const bool explicitDtal = EditorSurfaceUsesDtalLighting(settings.truelight, result.params) &&
                              result.params.lightBrightness > 0.0f;
    result.emitRayOnly = !(settings.truelight > 0.0f && settings.modelLights && explicitDtal);

    const auto resolve = [&](const std::string &texName) {
        return ResolveOrLoadTexture(instance, assets, texName, false);
    };
    const QrMaterial baked = dynamicMaterialBakes.Get(instance, shaderName, result.params, scene,
                                                      textureMaterials, resolve, forceEnvBase);
    if (baked != QR_NO_MATERIAL)
    {
        result.surfaceMaterial = baked;
        result.lightMaterial = baked;
        result.emission = dynamicMaterialBakes.EmissionOf(baked);
    }
    else
    {
        ResolveUnbakedDynamicMaterial(instance, assets, shaderName, result);
    }

    const auto [inserted, didInsert] = m_dynamicMaterialCache.emplace(cacheKey, std::move(result));
    (void)didInsert;
    const EditorDynamicMaterialResult *ptr = &inserted->second;
    rawCache.emplace(shaderName, ptr);
    return ptr;
}

EditorDynamicMaterialResult EditorSceneRuntime::ResolveDynamicMaterial(
    QrInstance instance, const EditorAssetSource &assets, const std::string &shaderName,
    const EditorMaterialsDocument *activeDoc, const EditorMaterialsDocument *baseDoc,
    bool forceEnvBase)
{
    return *ResolveDynamicMaterialRef(instance, assets, shaderName, activeDoc, baseDoc,
                                      forceEnvBase);
}

EditorSceneRuntime::ForceRasterizedBatch EditorSceneRuntime::MakeForceRasterizedBatch(
    const EditorSurface &surface, const EditorMaterialParams &params, QrMaterial material,
    std::vector<QrVertex> &&verts, std::vector<uint32_t> &&indices)
{
    ForceRasterizedBatch batch;
    batch.meterVertices = std::move(verts);
    for (QrVertex &v : batch.meterVertices)
    {
        v.position[0] = EditorMetersLength(v.position[0]);
        v.position[1] = EditorMetersLength(v.position[1]);
        v.position[2] = EditorMetersLength(v.position[2]);
    }
    batch.indices = std::move(indices);
    batch.material = material;
    const float base = std::max(0.0f, params.baseFactor);
    const float tintR = params.hasBaseTint ? std::clamp(params.baseTint[0], 0.0f, 4.0f) : 1.0f;
    const float tintG = params.hasBaseTint ? std::clamp(params.baseTint[1], 0.0f, 4.0f) : 1.0f;
    const float tintB = params.hasBaseTint ? std::clamp(params.baseTint[2], 0.0f, 4.0f) : 1.0f;
    batch.color = { base * tintR, base * tintG, base * tintB, 1.0f };
    batch.texCoordScale = { params.textureScaleU, params.textureScaleV };
    batch.texCoordOffset = { params.textureOffsetU, params.textureOffsetV };
    if (params.alphaMatteMode != EditorAlphaMatteMode::None)
    {
        batch.pipelineState =
            QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST | QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE;
        batch.blendFuncSrc = QR_BLEND_FACTOR_SRC_ALPHA;
        batch.blendFuncDst = QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    }
    else
    {
        batch.pipelineState =
            QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST | QR_RASTERIZED_GEOMETRY_STATE_DEPTH_WRITE;
        if (surface.kind == EditorSurfaceKind::Fence)
        {
            batch.pipelineState |= QR_RASTERIZED_GEOMETRY_STATE_ALPHA_TEST;
        }
    }
    if (params.textureScaleU != 1.0f || params.textureScaleV != 1.0f ||
        params.textureOffsetU != 0.0f || params.textureOffsetV != 0.0f)
    {
        batch.pipelineState |= QR_RASTERIZED_GEOMETRY_STATE_TEXCOORD_TRANSFORM;
    }
    if (params.subdMode == EditorSubdMode::Loop ||
        params.subdMode == EditorSubdMode::CatmullClark)
    {
        batch.pipelineState |= QR_RASTERIZED_GEOMETRY_STATE_SUBDIVIDE;
    }
    return batch;
}

namespace
{

void AppendForceRasterizedAliasIdsFromMaterials(const std::vector<EditorAliasInstance> &aliasInstances,
                                                const EditorMaterialTable &materials,
                                                std::vector<uint32_t> &ids)
{
    for (const EditorAliasInstance &inst : aliasInstances)
    {
        if (inst.aliasInstanceId == 0u)
        {
            continue;
        }
        int32_t matIdx = materials.IndexOf(inst.textureName);
        if (matIdx < 0 && !inst.modelName.empty())
        {
            matIdx = materials.IndexOf(inst.modelName);
        }
        if (matIdx >= 0 && materials.At(size_t(matIdx)).forceRasterize)
        {
            ids.push_back(inst.aliasInstanceId);
        }
    }
}

void AppendForceRasterizedAliasIdsFromLights(const std::vector<EditorLight> &lights,
                                             const std::vector<EditorAliasInstance> &aliasInstances,
                                             std::vector<uint32_t> &ids)
{
    for (const EditorLight &light : lights)
    {
        if (!light.forceRasterize)
        {
            continue;
        }
        for (const EditorAliasInstance &inst : aliasInstances)
        {
            if (inst.aliasInstanceId == 0u)
            {
                continue;
            }
            const bool matched = light.emitterUniqueID != 0u
                                     ? (inst.uniqueID == light.emitterUniqueID)
                                     : EditorMapLightMatchesAliasInstance(light, inst);
            if (matched)
            {
                ids.push_back(inst.aliasInstanceId);
            }
        }
    }
}

} // namespace

std::vector<uint32_t> EditorSceneRuntime::CollectForceRasterizedAliasInstances() const
{
    std::vector<uint32_t> ids;
    if (scene.aliasInstances.empty())
    {
        return ids;
    }

    AppendForceRasterizedAliasIdsFromMaterials(scene.aliasInstances, materials, ids);
    AppendForceRasterizedAliasIdsFromLights(scene.lights, scene.aliasInstances, ids);
    AppendForceRasterizedAliasIdsFromLights(customLights, scene.aliasInstances, ids);

    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
}

bool EditorSceneRuntime::HasForceRasterizedSurfaces() const
{
    return !m_forceRasterizedBatches.empty();
}

bool EditorSceneRuntime::HasForceRasterizedSetChanged() const
{
    return CollectForceRasterizedAliasInstances() != m_uploadedForceRasterizedAliasIds;
}

void EditorSceneRuntime::UploadForceRasterizedSurfaces(QrInstance instance) const
{
    if (instance == nullptr)
    {
        return;
    }
    for (const ForceRasterizedBatch &batch : m_forceRasterizedBatches)
    {
        if (batch.meterVertices.empty() || batch.indices.empty() ||
            batch.material == QR_NO_MATERIAL)
        {
            continue;
        }
        QrRasterizedGeometryUploadInfo upload = {};
        upload.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT;
        upload.vertexCount = uint32_t(batch.meterVertices.size());
        upload.pVertices = batch.meterVertices.data();
        upload.indexCount = uint32_t(batch.indices.size());
        upload.pIndices = batch.indices.data();
        upload.transform.matrix[0][0] = 1.0f;
        upload.transform.matrix[1][1] = 1.0f;
        upload.transform.matrix[2][2] = 1.0f;
        upload.color = batch.color;
        upload.texCoordScale[0] = batch.texCoordScale.data[0];
        upload.texCoordScale[1] = batch.texCoordScale.data[1];
        upload.texCoordOffset[0] = batch.texCoordOffset.data[0];
        upload.texCoordOffset[1] = batch.texCoordOffset.data[1];
        upload.material = batch.material;
        upload.pipelineState = batch.pipelineState;
        upload.blendFuncSrc = batch.blendFuncSrc;
        upload.blendFuncDst = batch.blendFuncDst;
        qrUploadRasterizedGeometry(instance, &upload, nullptr, nullptr);
    }
}

namespace
{
struct SurfaceOverrideLookup
{
    std::unordered_map<std::string, const EditorSurfaceOverride *> island;
    std::unordered_map<std::string, const EditorSurfaceOverride *> face;
};

SurfaceOverrideLookup BuildSurfaceOverrideLookup(const EditorSurfaceLevelState &state)
{
    SurfaceOverrideLookup lookup;
    for (const EditorSurfaceOverride &ov : state.overrides)
    {
        if (ov.key.empty())
        {
            continue;
        }
        if (ov.granularity == EditorSurfaceTargetGranularity::Face)
        {
            lookup.face[ov.key] = &ov;
        }
        else
        {
            lookup.island[ov.key] = &ov;
        }
    }
    return lookup;
}

void ApplySurfaceOverrideFlags(const EditorSurfaceLevelState &state,
                               const EditorSurfaceOverride *ov, bool &renderEnabled,
                               EditorSurfaceGenerateMode &mode, float &dlightRadius,
                               int32_t &groupIndex)
{
    if (ov == nullptr)
    {
        return;
    }
    if (!ov->group.empty())
    {
        const int32_t grpIdx = FindEditorSurfaceGroupIndex(state, ov->group);
        if (grpIdx >= 0)
        {
            const EditorSurfaceGroup &grp = state.groups[size_t(grpIdx)];
            renderEnabled = grp.enabled;
            mode = grp.GenerateMode();
            dlightRadius = std::max(0.0f, grp.dlightRadius);
            groupIndex = grpIdx;
        }
    }
    if (ov->hasEnabled)
    {
        renderEnabled = ov->enabled;
    }
    if (ov->generateDlight)
    {
        mode = EditorSurfaceGenerateMode::Dlight;
    }
    else if (ov->hasAllowDtal)
    {
        mode = ov->allowDtal ? EditorSurfaceGenerateMode::Dtal : EditorSurfaceGenerateMode::None;
    }
    if (ov->hasDlightRadius)
    {
        dlightRadius = std::max(0.0f, ov->dlightRadius);
    }
}

struct SurfaceFaceOverrideResult
{
    bool renderEnabled = true;
    EditorSurfaceGenerateMode mode = EditorSurfaceGenerateMode::Dtal;
    bool dtalEnabled = true;
    bool dlightEnabled = false;
    float dlightRadius = kEditorDefaultSurfaceDlightRadiusUnits;
    int32_t matGroupIndex = -1;
};

void ResolveSurfaceFaceOverrideState(const EditorScene &scene,
                                     const EditorSurfaceLevelState &state,
                                     const SurfaceOverrideLookup &lookup, size_t surfaceIndex,
                                     size_t faceIndex, SurfaceFaceOverrideResult &out)
{
    out.renderEnabled = true;
    out.mode = EditorSurfaceGenerateMode::Dtal;
    out.dlightRadius = kEditorDefaultSurfaceDlightRadiusUnits;
    int32_t resolvedGrp = -1;
    const int32_t islandIdx =
        (surfaceIndex < scene.surfaceFaceToIsland.size() &&
         faceIndex < scene.surfaceFaceToIsland[surfaceIndex].size())
            ? scene.surfaceFaceToIsland[surfaceIndex][faceIndex]
            : -1;
    if (islandIdx >= 0 && size_t(islandIdx) < scene.surfaceIslands.size())
    {
        const auto it = lookup.island.find(scene.surfaceIslands[size_t(islandIdx)].islandKey);
        ApplySurfaceOverrideFlags(state, it != lookup.island.end() ? it->second : nullptr,
                                  out.renderEnabled, out.mode, out.dlightRadius, resolvedGrp);
    }
    if (!lookup.face.empty())
    {
        const auto fit = lookup.face.find(BuildEditorSurfaceFaceKey(scene, surfaceIndex, faceIndex));
        ApplySurfaceOverrideFlags(state, fit != lookup.face.end() ? fit->second : nullptr,
                                  out.renderEnabled, out.mode, out.dlightRadius, resolvedGrp);
    }
    out.dtalEnabled = out.renderEnabled && (out.mode == EditorSurfaceGenerateMode::Dtal);
    out.dlightEnabled = out.renderEnabled && (out.mode == EditorSurfaceGenerateMode::Dlight);
    out.matGroupIndex =
        (resolvedGrp >= 0 && size_t(resolvedGrp) < state.groups.size() &&
         state.groups[size_t(resolvedGrp)].HasMaterialOverrides())
            ? resolvedGrp
            : -1;
}

struct SurfaceMaskScanResult
{
    std::vector<uint8_t> renderVec;
    std::vector<uint8_t> dtalVec;
    std::vector<uint8_t> dlightVec;
    std::vector<float> dlightRadiusVec;
    std::vector<int32_t> groupVec;
    bool anyRenderDisabled = false;
    bool anyDtalDisabled = false;
    bool anyDlightEnabled = false;
    bool anyDlightRadiusCustom = false;
    bool anyMatGroup = false;
};

void ScanSurfaceMaskFaces(const EditorScene &scene, const EditorSurfaceLevelState &state,
                          const SurfaceOverrideLookup &lookup, size_t surfIdx,
                          SurfaceMaskScanResult &out)
{
    const size_t faceCount = scene.surfaces[surfIdx].faces.size();
    out.renderVec.assign(faceCount, 1u);
    out.dtalVec.assign(faceCount, 1u);
    out.dlightVec.assign(faceCount, 0u);
    out.dlightRadiusVec.assign(faceCount, kEditorDefaultSurfaceDlightRadiusUnits);
    out.groupVec.assign(faceCount, -1);
    for (size_t f = 0; f < faceCount; f++)
    {
        SurfaceFaceOverrideResult faceOut;
        ResolveSurfaceFaceOverrideState(scene, state, lookup, surfIdx, f, faceOut);
        out.renderVec[f] = faceOut.renderEnabled ? 1u : 0u;
        out.dtalVec[f] = faceOut.dtalEnabled ? 1u : 0u;
        out.dlightVec[f] = faceOut.dlightEnabled ? 1u : 0u;
        out.dlightRadiusVec[f] = faceOut.dlightRadius;
        out.groupVec[f] = faceOut.matGroupIndex;
        out.anyRenderDisabled = out.anyRenderDisabled || !faceOut.renderEnabled;
        out.anyDtalDisabled = out.anyDtalDisabled || !faceOut.dtalEnabled;
        out.anyDlightEnabled = out.anyDlightEnabled || faceOut.dlightEnabled;
        out.anyDlightRadiusCustom =
            out.anyDlightRadiusCustom ||
            (faceOut.dlightRadius != kEditorDefaultSurfaceDlightRadiusUnits);
        out.anyMatGroup = out.anyMatGroup || (faceOut.matGroupIndex >= 0);
    }
}
} // namespace

void EditorSceneRuntime::ClearSurfaceRuntimeState()
{
    surfaceState = {};
    hasSavedSurfaces = false;
    m_faceRenderMask.clear();
    m_faceDtalMask.clear();
    m_faceDlightMask.clear();
    m_faceDlightRadius.clear();
    m_faceGroupIndex.clear();
}

void EditorSceneRuntime::RebuildSurfaceMask()
{
    if (scene.surfaceIslands.empty() && !scene.surfaces.empty())
    {
        BuildEditorSceneSurfaceIslands(scene);
    }

    m_faceRenderMask.assign(scene.surfaces.size(), {});
    m_faceDtalMask.assign(scene.surfaces.size(), {});
    m_faceDlightMask.assign(scene.surfaces.size(), {});
    m_faceDlightRadius.assign(scene.surfaces.size(), {});
    m_faceGroupIndex.assign(scene.surfaces.size(), {});
    if (surfaceState.overrides.empty())
    {
        return;
    }

    const SurfaceOverrideLookup lookup = BuildSurfaceOverrideLookup(surfaceState);
    if (lookup.island.empty() && lookup.face.empty())
    {
        return;
    }

    for (size_t s = 0; s < scene.surfaces.size(); s++)
    {
        if (scene.surfaces[s].faces.empty())
        {
            continue;
        }
        SurfaceMaskScanResult scan;
        ScanSurfaceMaskFaces(scene, surfaceState, lookup, s, scan);
        if (scan.anyRenderDisabled)
        {
            m_faceRenderMask[s] = std::move(scan.renderVec);
        }
        if (scan.anyDtalDisabled)
        {
            m_faceDtalMask[s] = std::move(scan.dtalVec);
        }
        if (scan.anyDlightEnabled)
        {
            m_faceDlightMask[s] = std::move(scan.dlightVec);
        }
        if (scan.anyDlightRadiusCustom)
        {
            m_faceDlightRadius[s] = std::move(scan.dlightRadiusVec);
        }
        if (scan.anyMatGroup)
        {
            m_faceGroupIndex[s] = std::move(scan.groupVec);
        }
    }
}

bool EditorSceneRuntime::IsFaceRenderEnabled(size_t surfaceIndex, size_t faceIndex) const
{
    if (surfaceIndex >= m_faceRenderMask.size() || m_faceRenderMask[surfaceIndex].empty() ||
        faceIndex >= m_faceRenderMask[surfaceIndex].size())
    {
        return true;
    }
    return m_faceRenderMask[surfaceIndex][faceIndex] != 0u;
}

bool EditorSceneRuntime::IsFaceDtalEnabled(size_t surfaceIndex, size_t faceIndex) const
{
    if (surfaceIndex >= m_faceDtalMask.size() || m_faceDtalMask[surfaceIndex].empty() ||
        faceIndex >= m_faceDtalMask[surfaceIndex].size())
    {
        return true;
    }
    return m_faceDtalMask[surfaceIndex][faceIndex] != 0u;
}

bool EditorSceneRuntime::IsFaceDlightEnabled(size_t surfaceIndex, size_t faceIndex) const
{
    if (surfaceIndex >= m_faceDlightMask.size() || m_faceDlightMask[surfaceIndex].empty() ||
        faceIndex >= m_faceDlightMask[surfaceIndex].size())
    {
        return false;
    }
    return m_faceDlightMask[surfaceIndex][faceIndex] != 0u;
}

float EditorSceneRuntime::FaceDlightMergeRadius(size_t surfaceIndex, size_t faceIndex) const
{
    if (surfaceIndex >= m_faceDlightRadius.size() || m_faceDlightRadius[surfaceIndex].empty() ||
        faceIndex >= m_faceDlightRadius[surfaceIndex].size())
    {
        return kEditorDefaultSurfaceDlightRadiusUnits;
    }
    return m_faceDlightRadius[surfaceIndex][faceIndex];
}

EditorSurfaceGenerateMode EditorSceneRuntime::FaceGenerateMode(size_t surfaceIndex,
                                                               size_t faceIndex) const
{
    if (IsFaceDlightEnabled(surfaceIndex, faceIndex))
    {
        return EditorSurfaceGenerateMode::Dlight;
    }
    if (IsFaceDtalEnabled(surfaceIndex, faceIndex))
    {
        return EditorSurfaceGenerateMode::Dtal;
    }
    return EditorSurfaceGenerateMode::None;
}

bool EditorSceneRuntime::IsIslandRenderEnabled(size_t islandIndex) const
{
    if (islandIndex >= scene.surfaceIslands.size())
    {
        return true;
    }
    const EditorSurfaceIsland &island = scene.surfaceIslands[islandIndex];
    if (island.faceIndices.empty())
    {
        return true;
    }
    for (const uint32_t faceIdx : island.faceIndices)
    {
        if (IsFaceRenderEnabled(island.surfaceIndex, faceIdx))
        {
            return true;
        }
    }
    return false;
}

bool EditorSceneRuntime::IsIslandDtalEnabled(size_t islandIndex) const
{
    if (islandIndex >= scene.surfaceIslands.size())
    {
        return true;
    }
    const EditorSurfaceIsland &island = scene.surfaceIslands[islandIndex];
    if (island.faceIndices.empty())
    {
        return true;
    }
    for (const uint32_t faceIdx : island.faceIndices)
    {
        if (IsFaceDtalEnabled(island.surfaceIndex, faceIdx))
        {
            return true;
        }
    }
    return false;
}

bool EditorSceneRuntime::IsIslandDlightEnabled(size_t islandIndex) const
{
    if (islandIndex >= scene.surfaceIslands.size())
    {
        return false;
    }
    const EditorSurfaceIsland &island = scene.surfaceIslands[islandIndex];
    for (const uint32_t faceIdx : island.faceIndices)
    {
        if (IsFaceDlightEnabled(island.surfaceIndex, faceIdx))
        {
            return true;
        }
    }
    return false;
}

EditorSurfaceGenerateMode EditorSceneRuntime::IslandGenerateMode(size_t islandIndex) const
{
    if (IsIslandDlightEnabled(islandIndex))
    {
        return EditorSurfaceGenerateMode::Dlight;
    }
    if (IsIslandDtalEnabled(islandIndex))
    {
        return EditorSurfaceGenerateMode::Dtal;
    }
    return EditorSurfaceGenerateMode::None;
}

bool EditorSceneRuntime::SurfaceHasAnyDisabledFace(size_t surfaceIndex) const
{
    return surfaceIndex < m_faceRenderMask.size() && !m_faceRenderMask[surfaceIndex].empty();
}

int32_t EditorSceneRuntime::FaceMaterialGroupIndex(size_t surfaceIndex, size_t faceIndex) const
{
    if (surfaceIndex >= m_faceGroupIndex.size() || m_faceGroupIndex[surfaceIndex].empty() ||
        faceIndex >= m_faceGroupIndex[surfaceIndex].size())
    {
        return -1;
    }
    return m_faceGroupIndex[surfaceIndex][faceIndex];
}

bool EditorSceneRuntime::SurfaceHasMaterialGroups(size_t surfaceIndex) const
{
    return surfaceIndex < m_faceGroupIndex.size() && !m_faceGroupIndex[surfaceIndex].empty();
}

EditorSceneRuntime::TracedUploadSlice EditorSceneRuntime::PartitionSurfaceForUpload(
    size_t surfaceIndex, const EditorSurface &surface, const EditorMaterialParams &params,
    QrMaterial material, std::vector<QrVertex> &tracedVertsScratch,
    std::vector<uint32_t> &tracedIndicesScratch, const std::vector<uint8_t> *overrideFaceMask)
{
    TracedUploadSlice slice;
    const std::vector<uint8_t> *faceMask =
        overrideFaceMask != nullptr
            ? overrideFaceMask
            : ((surfaceIndex < m_faceRenderMask.size() && !m_faceRenderMask[surfaceIndex].empty())
                   ? &m_faceRenderMask[surfaceIndex]
                   : nullptr);
    ForceRasterSplitResult split = SplitSurfaceForceRasterized(
        surface, params.forceRasterize, m_uploadedForceRasterizedAliasIds, faceMask);
    if (split.kind == ForceRasterSplitKind::AllSkipped)
    {
        return slice;
    }
    if (split.kind == ForceRasterSplitKind::AllRasterized)
    {
        if (!surface.vertices.empty() && !surface.indices.empty())
        {
            m_forceRasterizedBatches.push_back(MakeForceRasterizedBatch(
                surface, params, material, std::vector<QrVertex>(surface.vertices),
                std::vector<uint32_t>(surface.indices)));
        }
        return slice;
    }

    if (split.kind == ForceRasterSplitKind::Mixed)
    {
        if (!split.rasterVerts.empty() && !split.rasterIndices.empty())
        {
            m_forceRasterizedBatches.push_back(MakeForceRasterizedBatch(
                surface, params, material, std::move(split.rasterVerts),
                std::move(split.rasterIndices)));
        }
        if (split.tracedVerts.empty() || split.tracedIndices.empty())
        {
            return slice;
        }
        tracedVertsScratch = std::move(split.tracedVerts);
        tracedIndicesScratch = std::move(split.tracedIndices);
        slice.verts = tracedVertsScratch.data();
        slice.vertCount = uint32_t(tracedVertsScratch.size());
        slice.indices = tracedIndicesScratch.data();
        slice.indexCount = uint32_t(tracedIndicesScratch.size());
        slice.hasTraced = true;
        return slice;
    }

    slice.verts = surface.vertices.data();
    slice.vertCount = uint32_t(surface.vertices.size());
    slice.indices = surface.indices.data();
    slice.indexCount = uint32_t(surface.indices.size());
    slice.hasTraced = true;
    return slice;
}

struct EditorSceneRuntime::SurfaceSlotUploadContext
{
    QrInstance instance = nullptr;
    const EditorAssetSource &assets;
    size_t surfaceIndex = 0;
    const EditorSurface &surface;
    QrMaterial fallbackMaterial = QR_NO_MATERIAL;
    std::vector<QrVertex> &meterVertices;
    const EditorRuntimeLogFn &log;
    float splitCellUnits = 0.0f;
    uint32_t *splitExtraBudget = nullptr;
};

namespace
{

constexpr uint32_t kStaticChunkUploadBudget = 3200u;
constexpr uint32_t kStaticSplitMinTriangles = 24u;
constexpr float kStaticSplitMinUnits = 10.0f * kEditorUnitsPerMeter;
constexpr uint64_t kStaticChunkUniqueIdPrefix = 0x11ull;
constexpr uint64_t kStaticChunkBackingUniqueIdPrefix = 0x12ull;

struct StaticSplitCandidate
{
    size_t surfaceIndex = 0u;
    uint32_t slotMultiplier = 1u;
};

struct SpatialCellMesh
{
    std::vector<QrVertex> verts;
    std::vector<uint32_t> indices;
};

uint64_t PackSpatialCellKey(const QrVertex &a, const QrVertex &b, const QrVertex &c,
                            float invCellUnits)
{
    constexpr int64_t kCoordBias = 1048576;
    constexpr int64_t kCoordMax = 1048575;
    auto quantize = [&](int axis) -> uint64_t {
        const float centroid =
            (a.position[axis] + b.position[axis] + c.position[axis]) * (1.0f / 3.0f);
        const int64_t q = std::clamp(int64_t(std::floor(centroid * invCellUnits)),
                                     -kCoordMax, kCoordMax);
        return uint64_t(q + kCoordBias) & 0x1FFFFFull;
    };
    return (quantize(0) << 42) | (quantize(1) << 21) | quantize(2);
}

float ComputeMeshAabbExtent(const QrVertex *verts, uint32_t vertCount, const uint32_t *indices,
                            uint32_t indexCount)
{
    if (verts == nullptr || indices == nullptr || vertCount == 0u || indexCount < 3u)
    {
        return 0.0f;
    }
    float minB[3] = { 1e30f, 1e30f, 1e30f };
    float maxB[3] = { -1e30f, -1e30f, -1e30f };
    bool any = false;
    for (uint32_t i = 0u; i < indexCount; i++)
    {
        const uint32_t idx = indices[i];
        if (idx >= vertCount)
        {
            continue;
        }
        const float *p = verts[idx].position;
        if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2]))
        {
            continue;
        }
        for (int k = 0; k < 3; k++)
        {
            minB[k] = std::min(minB[k], p[k]);
            maxB[k] = std::max(maxB[k], p[k]);
        }
        any = true;
    }
    if (!any)
    {
        return 0.0f;
    }
    return std::max({ maxB[0] - minB[0], maxB[1] - minB[1], maxB[2] - minB[2] });
}

uint32_t CountSurfaceSpatialCells(const EditorSurface &surface, float cellUnits)
{
    const uint32_t triCount = uint32_t(surface.indices.size() / 3u);
    const uint32_t vertCount = uint32_t(surface.vertices.size());
    const float invCell = 1.0f / cellUnits;
    std::vector<uint64_t> keys;
    keys.reserve(triCount);
    for (uint32_t t = 0u; t < triCount; t++)
    {
        const uint32_t i0 = surface.indices[t * 3u + 0u];
        const uint32_t i1 = surface.indices[t * 3u + 1u];
        const uint32_t i2 = surface.indices[t * 3u + 2u];
        if (i0 < vertCount && i1 < vertCount && i2 < vertCount)
        {
            keys.push_back(PackSpatialCellKey(surface.vertices[i0], surface.vertices[i1],
                                              surface.vertices[i2], invCell));
        }
    }
    if (keys.empty())
    {
        return 0u;
    }
    std::sort(keys.begin(), keys.end());
    uint32_t uniqueCount = 1u;
    for (size_t i = 1u; i < keys.size(); i++)
    {
        if (keys[i] != keys[i - 1u])
        {
            uniqueCount++;
        }
    }
    return uniqueCount;
}

float ChooseStaticSplitCellUnits(const std::vector<EditorSurface> &surfaces,
                                 const std::vector<StaticSplitCandidate> &candidates,
                                 uint32_t extraBudget)
{
    static constexpr float kCellSizes[] = {
        400.0f, 565.6854f, 800.0f, 1131.3708f, 1600.0f, 2262.7417f,
        3200.0f, 4525.4834f, 6400.0f, 9050.9668f, 12800.0f,
    };
    if (candidates.empty() || extraBudget == 0u)
    {
        return 0.0f;
    }
    for (float cellUnits : kCellSizes)
    {
        uint64_t estimatedExtra = 0u;
        for (const StaticSplitCandidate &cand : candidates)
        {
            const uint32_t cells = CountSurfaceSpatialCells(surfaces[cand.surfaceIndex], cellUnits);
            if (cells > 1u)
            {
                estimatedExtra += uint64_t(cells - 1u) * uint64_t(cand.slotMultiplier);
            }
            if (estimatedExtra > extraBudget)
            {
                break;
            }
        }
        if (estimatedExtra <= extraBudget)
        {
            return cellUnits;
        }
    }
    return 0.0f;
}

void CompactTriangleBucket(const QrVertex *verts, const uint32_t *indices,
                           const std::vector<uint32_t> &triList,
                           std::vector<uint32_t> &remap,
                           std::vector<uint32_t> &touched,
                           SpatialCellMesh &outCell)
{
    outCell.verts.clear();
    outCell.indices.reserve(triList.size() * 3u);
    touched.clear();
    for (uint32_t t : triList)
    {
        for (uint32_t k = 0u; k < 3u; k++)
        {
            const uint32_t srcIdx = indices[t * 3u + k];
            uint32_t dstIdx = remap[srcIdx];
            if (dstIdx == UINT32_MAX)
            {
                dstIdx = uint32_t(outCell.verts.size());
                remap[srcIdx] = dstIdx;
                touched.push_back(srcIdx);
                outCell.verts.push_back(verts[srcIdx]);
            }
            outCell.indices.push_back(dstIdx);
        }
    }
    for (uint32_t srcIdx : touched)
    {
        remap[srcIdx] = UINT32_MAX;
    }
}

bool BuildSpatialSplitCells(const QrVertex *verts, uint32_t vertCount, const uint32_t *indices,
                            uint32_t indexCount, float cellUnits,
                            std::vector<SpatialCellMesh> &outCells)
{
    outCells.clear();
    if (verts == nullptr || indices == nullptr || vertCount == 0u ||
        indexCount < kStaticSplitMinTriangles * 3u || cellUnits < kStaticSplitMinUnits)
    {
        return false;
    }
    if (!(ComputeMeshAabbExtent(verts, vertCount, indices, indexCount) > kStaticSplitMinUnits))
    {
        return false;
    }

    const uint32_t triCount = indexCount / 3u;
    const float invCell = 1.0f / cellUnits;
    std::unordered_map<uint64_t, std::vector<uint32_t>> buckets;
    for (uint32_t t = 0u; t < triCount; t++)
    {
        const uint32_t i0 = indices[t * 3u + 0u];
        const uint32_t i1 = indices[t * 3u + 1u];
        const uint32_t i2 = indices[t * 3u + 2u];
        if (i0 < vertCount && i1 < vertCount && i2 < vertCount)
        {
            buckets[PackSpatialCellKey(verts[i0], verts[i1], verts[i2], invCell)].push_back(t);
        }
    }
    if (buckets.size() <= 1u)
    {
        return false;
    }

    std::vector<uint64_t> sortedKeys;
    sortedKeys.reserve(buckets.size());
    for (const auto &entry : buckets)
    {
        sortedKeys.push_back(entry.first);
    }
    std::sort(sortedKeys.begin(), sortedKeys.end());

    std::vector<uint32_t> remap(vertCount, UINT32_MAX);
    std::vector<uint32_t> touched;
    outCells.resize(sortedKeys.size());
    for (size_t i = 0u; i < sortedKeys.size(); i++)
    {
        CompactTriangleBucket(verts, indices, buckets[sortedKeys[i]], remap, touched, outCells[i]);
    }
    return true;
}

struct StaticSurfaceGroupMasks
{
    const std::vector<std::vector<uint8_t>> &faceRenderMask;
    const std::vector<std::vector<int32_t>> &faceGroupIndex;
    const EditorSurfaceLevelState &surfaceState;
};

bool IsFaceEnabledInMask(const StaticSurfaceGroupMasks &masks, size_t surfIdx, size_t faceIdx)
{
    if (surfIdx >= masks.faceRenderMask.size() || masks.faceRenderMask[surfIdx].empty() ||
        faceIdx >= masks.faceRenderMask[surfIdx].size())
    {
        return true;
    }
    return masks.faceRenderMask[surfIdx][faceIdx] != 0u;
}

int32_t FaceGroupInMask(const StaticSurfaceGroupMasks &masks, size_t surfIdx, size_t faceIdx)
{
    if (surfIdx >= masks.faceGroupIndex.size() || masks.faceGroupIndex[surfIdx].empty() ||
        faceIdx >= masks.faceGroupIndex[surfIdx].size())
    {
        return -1;
    }
    return masks.faceGroupIndex[surfIdx][faceIdx];
}

void CollectSortedActiveSlots(const EditorSurface &surf, const StaticSurfaceGroupMasks &masks,
                              size_t surfIdx, std::vector<int32_t> &outSlots)
{
    outSlots.clear();
    for (size_t f = 0; f < surf.faces.size(); f++)
    {
        if (!IsFaceEnabledInMask(masks, surfIdx, f))
        {
            continue;
        }
        const int32_t slot = FaceGroupInMask(masks, surfIdx, f);
        if (std::find(outSlots.begin(), outSlots.end(), slot) == outSlots.end())
        {
            outSlots.push_back(slot);
        }
    }
    std::sort(outSlots.begin(), outSlots.end());
}

EditorMaterialParams ResolveSlotParams(const EditorMaterialParams &globalParams,
                                       const EditorSurfaceLevelState &surfaceState, int32_t slot)
{
    return (slot < 0 || size_t(slot) >= surfaceState.groups.size())
               ? globalParams
               : ApplyEditorSurfaceGroupMaterialOverrides(globalParams,
                                                          surfaceState.groups[size_t(slot)]);
}

uint32_t ComputeSurfaceSlotMultiplier(const EditorScene &scene, const EditorSurface &surf,
                                      const EditorMaterialParams &params)
{
    const bool isSky = surf.kind == EditorSurfaceKind::Sky;
    const bool hasBacking =
        surf.isCutoutUnderlay && !isSky && HasEnabledSurfaceUnderlayStage(scene, surf, params);
    return hasBacking ? 2u : 1u;
}

uint32_t CountStaticBaseUploadsAndCandidates(const EditorScene &scene,
                                             const EditorMaterialTable &materials,
                                             const StaticSurfaceGroupMasks &masks,
                                             const std::vector<uint8_t> &skipProxy,
                                             std::vector<StaticSplitCandidate> &outCandidates)
{
    uint32_t baseUploads = 0u;
    std::vector<int32_t> slots;
    for (size_t i = 0; i < scene.surfaces.size(); i++)
    {
        if (skipProxy[i] != 0u)
        {
            continue;
        }
        const EditorSurface &surf = scene.surfaces[i];
        const bool hasGroups = i < masks.faceGroupIndex.size() && !masks.faceGroupIndex[i].empty();
        const EditorMaterialParams &globalParams = materials.For(surf);
        uint32_t surfUploads = 0u;
        uint32_t slotMultiplier = 1u;
        if (!hasGroups)
        {
            if (ShouldUploadStaticSurface(scene, surf, globalParams))
            {
                slotMultiplier = ComputeSurfaceSlotMultiplier(scene, surf, globalParams);
                surfUploads = slotMultiplier;
            }
        }
        else
        {
            CollectSortedActiveSlots(surf, masks, i, slots);
            for (const int32_t slot : slots)
            {
                const EditorMaterialParams sp = ResolveSlotParams(globalParams, masks.surfaceState, slot);
                if (ShouldUploadStaticSurface(scene, surf, sp))
                {
                    const uint32_t mult = ComputeSurfaceSlotMultiplier(scene, surf, sp);
                    slotMultiplier = std::max(slotMultiplier, mult);
                    surfUploads += mult;
                }
            }
        }
        baseUploads += surfUploads;
        if (surfUploads > 0u && surf.kind != EditorSurfaceKind::Sky &&
            surf.indices.size() >= kStaticSplitMinTriangles * 3u &&
            ComputeMeshAabbExtent(surf.vertices.data(), uint32_t(surf.vertices.size()),
                                  surf.indices.data(), uint32_t(surf.indices.size())) >
                kStaticSplitMinUnits)
        {
            outCandidates.push_back({ i, slotMultiplier });
        }
    }
    return baseUploads;
}

EditorMaterialParams BuildEffectiveSurfaceSlotParams(const EditorMaterialParams &slotParams,
                                                     bool suppressBaseSurfaceEmission)
{
    EditorMaterialParams effective = slotParams;
    if (suppressBaseSurfaceEmission)
    {
        effective.emissiveEnabled = false;
        effective.emissiveFactor = 0.0f;
        effective.emissiveTexture.clear();
    }
    return effective;
}

uint64_t MakeSurfaceUploadUniqueId(uint64_t taggedPrefix, uint64_t legacyBase, size_t surfaceIndex,
                                    int32_t slot)
{
    if (slot < 0)
    {
        return legacyBase + uint64_t(surfaceIndex) + 1u;
    }
    const uint64_t slotBits = uint64_t(slot + 1) & 0xFFFFull;
    return (taggedPrefix << 48) | (uint64_t(surfaceIndex) << 16) | slotBits;
}

uint64_t MakeSurfaceChunkUploadUniqueId(uint64_t chunkPrefix, size_t surfaceIndex, int32_t slot,
                                        uint32_t cellOrdinal)
{
    const uint64_t surfBits = uint64_t(surfaceIndex) & 0x3FFFFull;
    const uint64_t slotBits = uint64_t(slot >= 0 ? (slot + 1) : 0) & 0xFFFull;
    const uint64_t cellBits = uint64_t(cellOrdinal) & 0xFFFFull;
    return (chunkPrefix << 48) | (surfBits << 28) | (slotBits << 16) | cellBits;
}

struct SurfaceUploadTintArgs
{
    const EditorSurface &surface;
    const EditorMaterialParams &effectiveParams;
    const EditorTexture *surfaceTex = nullptr;
    const EditorSurfaceEmissionUploadMode &emissionMode;
    QrGeometryPassThroughType passThrough = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    bool materialEmitValid = false;
};

void ApplySurfaceUploadParamsAndTint(const SurfaceUploadTintArgs &args, QrGeometryUploadInfo &upload)
{
    ApplyEditorMaterial(args.effectiveParams, args.passThrough, upload);
    if (args.effectiveParams.hasBaseTint)
    {
        for (int c = 0; c < 3; c++)
        {
            upload.layerColors[0].data[c] *= std::clamp(args.effectiveParams.baseTint[c], 0.0f, 4.0f);
        }
    }
    if (args.surface.kind == EditorSurfaceKind::Lava ||
        args.surface.kind == EditorSurfaceKind::Teleport)
    {
        upload.flags |= QR_GEOMETRY_UPLOAD_TURB_WARP_BIT;
    }
    ApplyEditorWaterTextureDefaults(args.effectiveParams, args.surfaceTex, upload);
    ClearSurfaceEmissionIfSuppressedOrUnmasked(
        args.emissionMode.suppressBaseSurfaceEmission, args.materialEmitValid,
        HasEditorUniformFullTextureEmissive(args.effectiveParams), upload);
    if (args.emissionMode.emitRayOnly)
    {
        upload.flags |= QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT;
    }
    upload.transform.matrix[0][0] = 1.0f;
    upload.transform.matrix[1][1] = 1.0f;
    upload.transform.matrix[2][2] = 1.0f;
}

struct SurfaceMeshUploadTarget
{
    QrInstance instance = nullptr;
    EditorOverlayCache &overlayCache;
    const EditorSurface &surface;
    const SurfaceUploadTintArgs &tintArgs;
    QrMaterial material = QR_NO_MATERIAL;
    bool isSkySurface = false;
    bool hasCutoutBacking = false;
    std::vector<QrVertex> &meterVertices;
    const EditorRuntimeLogFn &log;
};

struct SurfaceMeshUploadSpan
{
    uint64_t mainUid = 0;
    uint64_t backingUid = 0;
    const QrVertex *verts = nullptr;
    uint32_t vertCount = 0;
    const uint32_t *indices = nullptr;
    uint32_t indexCount = 0;
};

struct SurfaceSplitChunkArgs
{
    size_t surfaceIndex = 0;
    int32_t slot = -1;
    float splitCellUnits = 0.0f;
    uint32_t *splitExtraBudget = nullptr;
    const SurfaceMeshUploadSpan &sliceSpan;
    std::vector<uint64_t> *outUploadedUids = nullptr;
};

bool UploadSingleSurfaceMesh(const SurfaceMeshUploadTarget &target,
                             const SurfaceMeshUploadSpan &span)
{
    QrGeometryUploadInfo upload = {};
    upload.uniqueID = span.mainUid;
    upload.flags = target.surface.hasAuthoredNormals
                       ? 0u
                       : uint32_t(QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT);
    upload.geomType = QR_GEOMETRY_TYPE_STATIC;
    upload.visibilityType =
        target.isSkySurface ? QR_GEOMETRY_VISIBILITY_TYPE_SKY : QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    upload.vertexCount = span.vertCount;
    upload.pVertices = span.verts;
    upload.indexCount = span.indexCount;
    upload.pIndices = span.indices;
    upload.layerColors[0] = { 1.0f, 1.0f, 1.0f, 1.0f };
    upload.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    upload.geomMaterial.layerMaterials[0] = target.material;
    ApplySurfaceUploadParamsAndTint(target.tintArgs, upload);
    EditorMetersGeometry(upload, target.meterVertices);

    const QrResult uploadResult = qrUploadGeometry(target.instance, &upload);
    if (uploadResult != QR_SUCCESS)
    {
        EmitLog(target.log, "geometry upload for '" + target.surface.textureName + "': " +
                                std::string(qrGetResultDescription(uploadResult)));
        return false;
    }
    if (target.hasCutoutBacking)
    {
        const CutoutBackingMeshSpan backingSpan{ span.verts, span.vertCount, span.indices,
                                                 span.indexCount };
        UploadCutoutBackingGeometry(target.instance,
                                    target.overlayCache.GetCutoutBackingMaterial(target.instance),
                                    span.backingUid, target.surface.hasAuthoredNormals,
                                    backingSpan);
    }
    return true;
}

bool TryUploadSurfaceSplitChunks(const SurfaceMeshUploadTarget &target,
                                 const SurfaceSplitChunkArgs &args, bool &outResult)
{
    std::vector<SpatialCellMesh> splitCells;
    if (target.isSkySurface || args.splitCellUnits < kStaticSplitMinUnits ||
        args.splitExtraBudget == nullptr || *args.splitExtraBudget == 0u ||
        !BuildSpatialSplitCells(args.sliceSpan.verts, args.sliceSpan.vertCount,
                                args.sliceSpan.indices, args.sliceSpan.indexCount,
                                args.splitCellUnits, splitCells))
    {
        return false;
    }
    const uint32_t slotMultiplier = target.hasCutoutBacking ? 2u : 1u;
    const uint64_t extraCost = uint64_t(splitCells.size() - 1u) * uint64_t(slotMultiplier);
    if (extraCost > *args.splitExtraBudget)
    {
        return false;
    }
    *args.splitExtraBudget -= uint32_t(extraCost);
    for (size_t c = 0u; c < splitCells.size(); c++)
    {
        const uint64_t mainUid = MakeSurfaceChunkUploadUniqueId(
            kStaticChunkUniqueIdPrefix, args.surfaceIndex, args.slot, uint32_t(c));
        const uint64_t backingUid = MakeSurfaceChunkUploadUniqueId(
            kStaticChunkBackingUniqueIdPrefix, args.surfaceIndex, args.slot, uint32_t(c));
        const SurfaceMeshUploadSpan span{
            mainUid,
            backingUid,
            splitCells[c].verts.data(),
            uint32_t(splitCells[c].verts.size()),
            splitCells[c].indices.data(),
            uint32_t(splitCells[c].indices.size()),
        };
        if (!UploadSingleSurfaceMesh(target, span))
        {
            outResult = false;
            return true;
        }
        if (args.outUploadedUids != nullptr)
        {
            args.outUploadedUids->push_back(mainUid);
        }
    }
    outResult = true;
    return true;
}

} // namespace

void EditorSceneRuntime::BuildSurfaceGeometryProps(
    const EditorSurface &surface, const EditorMaterialParams &effectiveParams,
    const EditorSurfaceEmissionUploadMode &emissionMode, QrMaterial material,
    QrGeometryUploadInfo &ioUpload) const
{
    ioUpload.layerColors[0] = { 1.0f, 1.0f, 1.0f, 1.0f };
    ioUpload.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    ioUpload.geomMaterial.layerMaterials[0] = material;
    const EditorTexture *surfaceTex =
        (surface.texture >= 0 && size_t(surface.texture) < scene.textures.size())
            ? &scene.textures[size_t(surface.texture)]
            : nullptr;
    const SurfaceUploadTintArgs tintArgs{
        surface, effectiveParams, surfaceTex, emissionMode,
        PassThroughTypeForSurface(surface.kind), MaterialEmissionOf(material).valid,
    };
    ApplySurfaceUploadParamsAndTint(tintArgs, ioUpload);
}

struct EditorSceneRuntime::SurfaceUploadStateRecord
{
    EditorMaterialParams rawParams;
    EditorMaterialParams effectiveParams;
    QrMaterial material = QR_NO_MATERIAL;
    EditorSurfaceEmissionUploadMode emissionMode;
    bool isSkySurface = false;
    bool hasCutoutBacking = false;
    bool wasSplit = false;
    std::vector<uint64_t> uploadedUids;
};

void EditorSceneRuntime::RecordSkippedSurfaceState(size_t surfaceIndex, int32_t slot,
                                                   const SurfaceUploadStateRecord &rec)
{
    if (slot >= 0 || surfaceIndex >= m_uploadedSurfaces.size())
    {
        return;
    }
    UploadedSurfaceState &state = m_uploadedSurfaces[surfaceIndex];
    state.uploaded = false;
    state.rawParams = rec.rawParams;
    state.effectiveParams = rec.effectiveParams;
    state.boundMaterial = rec.material;
    state.emitRayOnly = rec.emissionMode.emitRayOnly;
    state.suppressBaseEmission = rec.emissionMode.suppressBaseSurfaceEmission;
    state.hasActiveBake = materialBakes.Contains(rec.material);
}

void EditorSceneRuntime::RecordUploadedSurfaceState(size_t surfaceIndex, int32_t slot,
                                                    const EditorSurface &surface,
                                                    SurfaceUploadStateRecord rec)
{
    if (slot >= 0 || surfaceIndex >= m_uploadedSurfaces.size())
    {
        return;
    }
    QrGeometryUploadInfo probe = {};
    ApplyEditorMaterial(rec.effectiveParams, PassThroughTypeForSurface(surface.kind), probe);
    UploadedSurfaceState &state = m_uploadedSurfaces[surfaceIndex];
    state.uploaded = true;
    state.hasCutoutBacking = rec.hasCutoutBacking;
    state.isChunkSplit = rec.wasSplit;
    state.isLiquidWaveSubdivided =
        !rec.isSkySurface &&
        (probe.passThroughType == QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_ONLY_REFLECT ||
         probe.passThroughType == QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT ||
         probe.passThroughType == QR_GEOMETRY_PASS_THROUGH_TYPE_ACID_REFLECT_REFRACT);
    state.passThrough = probe.passThroughType;
    state.boundMaterial = rec.material;
    state.rawParams = std::move(rec.rawParams);
    state.effectiveParams = std::move(rec.effectiveParams);
    state.emitRayOnly = rec.emissionMode.emitRayOnly;
    state.suppressBaseEmission = rec.emissionMode.suppressBaseSurfaceEmission;
    state.hasActiveBake = materialBakes.Contains(rec.material);
    state.uploadedUniqueIds = std::move(rec.uploadedUids);
}

bool EditorSceneRuntime::UploadSurfaceGeometrySlot(SurfaceSlotUploadContext &ctx, int32_t slot,
                                                   const EditorMaterialParams &slotParams,
                                                   const std::vector<uint8_t> *slotFaceMask)
{
    if (!ShouldUploadStaticSurface(scene, ctx.surface, slotParams))
    {
        return true;
    }

    const EditorSurfaceEmissionUploadMode emissionMode = ResolveEditorSurfaceEmissionUploadMode(
        scene, ctx.surface, slotParams, settings.truelight > 0.0f, settings.emissiveNee);
    const EditorMaterialParams effectiveParams =
        BuildEffectiveSurfaceSlotParams(slotParams, emissionMode.suppressBaseSurfaceEmission);
    const QrMaterial material = SurfaceMaterialWithOverride(
        ctx.instance, ctx.assets, ctx.surface, effectiveParams, ctx.fallbackMaterial);

    std::vector<QrVertex> tracedVertsScratch;
    std::vector<uint32_t> tracedIndicesScratch;
    const TracedUploadSlice slice = PartitionSurfaceForUpload(
        ctx.surfaceIndex, ctx.surface, slotParams, material, tracedVertsScratch,
        tracedIndicesScratch, slotFaceMask);
    if (!slice.hasTraced)
    {
        SurfaceUploadStateRecord skipped{ slotParams, effectiveParams, material, emissionMode };
        RecordSkippedSurfaceState(ctx.surfaceIndex, slot, skipped);
        return true;
    }

    const bool isSkySurface = ctx.surface.kind == EditorSurfaceKind::Sky;
    const bool hasCutoutBacking = ctx.surface.isCutoutUnderlay && !isSkySurface &&
                                  HasEnabledSurfaceUnderlayStage(scene, ctx.surface, slotParams);
    const EditorTexture *surfaceTex =
        (ctx.surface.texture >= 0 && size_t(ctx.surface.texture) < scene.textures.size())
            ? &scene.textures[size_t(ctx.surface.texture)]
            : nullptr;
    const SurfaceUploadTintArgs tintArgs{
        ctx.surface, effectiveParams, surfaceTex, emissionMode,
        PassThroughTypeForSurface(ctx.surface.kind), MaterialEmissionOf(material).valid,
    };
    const SurfaceMeshUploadTarget target{
        ctx.instance, overlayCache, ctx.surface, tintArgs, material, isSkySurface,
        hasCutoutBacking, ctx.meterVertices, ctx.log,
    };

    const SurfaceMeshUploadSpan sliceSpan{
        MakeSurfaceUploadUniqueId(1ull, 0ull, ctx.surfaceIndex, slot),
        MakeSurfaceUploadUniqueId(2ull, 0x100000000ull, ctx.surfaceIndex, slot),
        slice.verts,
        slice.vertCount,
        slice.indices,
        slice.indexCount,
    };
    std::vector<uint64_t> uploadedUids;
    const SurfaceSplitChunkArgs splitArgs{
        ctx.surfaceIndex, slot, ctx.splitCellUnits, ctx.splitExtraBudget, sliceSpan,
        slot < 0 ? &uploadedUids : nullptr,
    };
    bool splitResult = false;
    const bool wasSplit = TryUploadSurfaceSplitChunks(target, splitArgs, splitResult);
    const bool ok = wasSplit ? splitResult : UploadSingleSurfaceMesh(target, sliceSpan);
    if (!ok)
    {
        return false;
    }
    if (slot < 0 && !wasSplit)
    {
        uploadedUids.push_back(sliceSpan.mainUid);
    }
    SurfaceUploadStateRecord rec{
        slotParams, effectiveParams, material, emissionMode,
        isSkySurface, hasCutoutBacking, wasSplit, std::move(uploadedUids),
    };
    RecordUploadedSurfaceState(ctx.surfaceIndex, slot, ctx.surface, std::move(rec));
    return true;
}

bool EditorSceneRuntime::UploadSurfaceGeometry(QrInstance instance, const EditorAssetSource &assets,
                                               size_t surfaceIndex, QrMaterial fallbackMaterial,
                                               std::vector<QrVertex> &meterVertices,
                                               const EditorRuntimeLogFn &log)
{
    const EditorSurface &surface = scene.surfaces[surfaceIndex];
    const EditorMaterialParams &globalParams = materials.For(surface);
    SurfaceSlotUploadContext ctx{
        instance, assets, surfaceIndex, surface, fallbackMaterial, meterVertices, log,
    };
    if (!SurfaceHasMaterialGroups(surfaceIndex))
    {
        return UploadSurfaceGeometrySlot(ctx, -1, globalParams, nullptr);
    }

    std::vector<int32_t> slots;
    for (size_t f = 0; f < surface.faces.size(); f++)
    {
        if (!IsFaceRenderEnabled(surfaceIndex, f))
        {
            continue;
        }
        const int32_t slot = FaceMaterialGroupIndex(surfaceIndex, f);
        if (std::find(slots.begin(), slots.end(), slot) == slots.end())
        {
            slots.push_back(slot);
        }
    }
    std::sort(slots.begin(), slots.end());
    std::vector<uint8_t> slotMask(surface.faces.size(), 0u);
    for (const int32_t slot : slots)
    {
        const EditorMaterialParams slotParams =
            (slot < 0 || size_t(slot) >= surfaceState.groups.size())
                ? globalParams
                : ApplyEditorSurfaceGroupMaterialOverrides(globalParams,
                                                           surfaceState.groups[size_t(slot)]);
        for (size_t f = 0; f < surface.faces.size(); f++)
        {
            slotMask[f] = (IsFaceRenderEnabled(surfaceIndex, f) &&
                           FaceMaterialGroupIndex(surfaceIndex, f) == slot)
                              ? 1u
                              : 0u;
        }
        if (!UploadSurfaceGeometrySlot(ctx, slot, slotParams, &slotMask))
        {
            return false;
        }
    }
    return true;
}

void EditorSceneRuntime::BuildEmissiveLights(QrInstance instance, const EditorAssetSource &assets,
                                             QrMaterial fallbackMaterial,
                                             const EditorRuntimeLogFn &log)
{
    const EditorDtalMaterialLookup lookup{
        [&](const EditorSurface &surf, const EditorMaterialParams &params) {
            return SurfaceMaterialWithOverride(instance, assets, surf, params, fallbackMaterial);
        },
        [&](QrMaterial mat) { return MaterialEmissionOf(mat); },
        [&](size_t surfaceIndex, size_t faceIndex) {
            return IsFaceDtalEnabled(surfaceIndex, faceIndex);
        },
        [&](size_t surfaceIndex, size_t faceIndex) {
            return FaceMaterialGroupIndex(surfaceIndex, faceIndex);
        },
        [&](const EditorMaterialParams &base, int32_t grpIdx) {
            return (grpIdx >= 0 && size_t(grpIdx) < surfaceState.groups.size())
                       ? ApplyEditorSurfaceGroupMaterialOverrides(
                             base, surfaceState.groups[size_t(grpIdx)])
                       : base;
        },
        [&](size_t surfaceIndex, size_t faceIndex) {
            return IsFaceDlightEnabled(surfaceIndex, faceIndex);
        },
        [&](size_t surfaceIndex, size_t faceIndex) {
            return FaceDlightMergeRadius(surfaceIndex, faceIndex);
        },
    };

    EditorDtalBuildResult built;
    BuildEditorSceneEmissiveLights(scene, materials, settings, lookup, built);
    emissiveLights = std::move(built.emissiveLights);
    generatedLightBases = std::move(built.generatedLightBases);
    InvalidatePreparedEmissiveCache();

    if (settings.truelight > 0.0f)
    {
        EmitLog(log, "area lights: " + std::to_string(emissiveLights.size()) + " from " +
                         std::to_string(scene.surfaces.size()) + " surfaces, " +
                         std::to_string(built.counts.fitted) + " fitted, " +
                         std::to_string(built.counts.glowClipped) + " glow-clipped and " +
                         std::to_string(built.counts.squared) + " squared");
    }

    ReapplyGeneratedLights();
    EmitLog(log, "generated lights: " + std::to_string(scene.lights.size()) + " (" +
                     std::to_string(generatedLightBases.size()) + " emitters)");
}

struct EditorSceneRuntime::StaticSceneUploadArgs
{
    QrInstance instance = nullptr;
    const EditorAssetSource &assets;
    QrMaterial fallbackMaterial = QR_NO_MATERIAL;
    std::vector<QrVertex> &meterVertices;
    const EditorRuntimeLogFn &log;
};

namespace
{

void FillSurfaceSlotFaceMask(const StaticSurfaceGroupMasks &groupMasks, size_t surfIndex,
                             int32_t slot, size_t faceCount, std::vector<uint8_t> &slotMask)
{
    slotMask.resize(faceCount);
    for (size_t f = 0; f < faceCount; f++)
    {
        slotMask[f] =
            (IsFaceEnabledInMask(groupMasks, surfIndex, f) &&
             FaceGroupInMask(groupMasks, surfIndex, f) == slot)
                ? 1u
                : 0u;
    }
}

float ChooseStaticSplitBudget(const EditorScene &scene, const EditorMaterialTable &materials,
                              const StaticSurfaceGroupMasks &groupMasks,
                              const std::vector<uint8_t> &skipProxy, uint32_t &outExtraBudget)
{
    std::vector<StaticSplitCandidate> splitCandidates;
    const uint32_t baseStaticUploads =
        CountStaticBaseUploadsAndCandidates(scene, materials, groupMasks, skipProxy,
                                            splitCandidates);
    outExtraBudget = kStaticChunkUploadBudget > baseStaticUploads
                         ? (kStaticChunkUploadBudget - baseStaticUploads)
                         : 0u;
    return ChooseStaticSplitCellUnits(scene.surfaces, splitCandidates, outExtraBudget);
}

bool UploadFallbackStaticMesh(QrInstance instance, const EditorScene &scene,
                              QrMaterial fallbackMaterial, std::vector<QrVertex> &meterVertices,
                              const EditorRuntimeLogFn &log)
{
    QrGeometryUploadInfo upload = {};
    upload.uniqueID = 1;
    upload.flags = QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT;
    upload.geomType = QR_GEOMETRY_TYPE_STATIC;
    upload.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    upload.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    upload.vertexCount = uint32_t(scene.vertices.size());
    upload.pVertices = scene.vertices.data();
    upload.indexCount = uint32_t(scene.indices.size());
    upload.pIndices = scene.indices.data();
    upload.layerColors[0] = { 1.0f, 1.0f, 1.0f, 1.0f };
    upload.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    upload.geomMaterial.layerMaterials[0] = fallbackMaterial;
    ApplyEditorMaterial(EditorMaterialParams{}, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, upload);
    upload.transform.matrix[0][0] = 1.0f;
    upload.transform.matrix[1][1] = 1.0f;
    upload.transform.matrix[2][2] = 1.0f;
    EditorMetersGeometry(upload, meterVertices);
    if (const QrResult res = qrUploadGeometry(instance, &upload); res != QR_SUCCESS)
    {
        EmitLog(log, "geometry upload: " + std::string(qrGetResultDescription(res)));
        return false;
    }
    return true;
}

} // namespace

bool EditorSceneRuntime::UploadStaticSurfaces(const StaticSceneUploadArgs &args,
                                              uint32_t &outUploadedSurfaces)
{
    const StaticSurfaceGroupMasks groupMasks{ m_faceRenderMask, m_faceGroupIndex, surfaceState };
    std::vector<uint8_t> skipProxy(scene.surfaces.size(), 0u);
    for (size_t i = 0; i < scene.surfaces.size(); i++)
    {
        skipProxy[i] = ShouldSkipMergedOverlayProxySurface(scene.surfaces[i]) ? 1u : 0u;
    }
    uint32_t splitExtraBudget = 0u;
    const float splitCellUnits =
        ChooseStaticSplitBudget(scene, materials, groupMasks, skipProxy, splitExtraBudget);

    outUploadedSurfaces = 0;
    std::vector<int32_t> slots;
    std::vector<uint8_t> slotMask;
    for (size_t i = 0; i < scene.surfaces.size(); i++)
    {
        const EditorSurface &surface = scene.surfaces[i];
        const bool hasGroups = SurfaceHasMaterialGroups(i);
        const EditorMaterialParams &globalParams = materials.For(surface);
        if (i < m_uploadedSurfaces.size())
        {
            m_uploadedSurfaces[i].skipProxy = (skipProxy[i] != 0u);
            m_uploadedSurfaces[i].hasMaterialGroups = hasGroups;
        }
        if (skipProxy[i] != 0u ||
            (!hasGroups && !ShouldUploadStaticSurface(scene, surface, globalParams)))
        {
            continue;
        }
        SurfaceSlotUploadContext ctx{
            args.instance, args.assets, i, surface, args.fallbackMaterial, args.meterVertices,
            args.log, splitCellUnits, &splitExtraBudget,
        };
        if (!hasGroups)
        {
            if (!UploadSurfaceGeometrySlot(ctx, -1, globalParams, nullptr))
            {
                return false;
            }
            outUploadedSurfaces++;
            continue;
        }
        CollectSortedActiveSlots(surface, groupMasks, i, slots);
        for (const int32_t slot : slots)
        {
            const EditorMaterialParams slotParams = ResolveSlotParams(globalParams, surfaceState, slot);
            FillSurfaceSlotFaceMask(groupMasks, i, slot, surface.faces.size(), slotMask);
            if (!UploadSurfaceGeometrySlot(ctx, slot, slotParams, &slotMask))
            {
                return false;
            }
        }
        outUploadedSurfaces++;
    }
    return true;
}

bool EditorSceneRuntime::UploadStaticGeometry(QrInstance instance, const EditorAssetSource &assets,
                                              QrMaterial fallbackMaterial,
                                              const EditorRuntimeLogFn &log)
{
    if (instance == nullptr)
    {
        return false;
    }

    const QrResult beginResult = qrBeginStaticGeometries(instance);
    if (beginResult != QR_SUCCESS)
    {
        EmitLog(log, "begin static scene: " + std::string(qrGetResultDescription(beginResult)));
        return false;
    }

    SyncEditorSubdivisionParams(instance, settings);
    materialBakes.BeginPass();
    m_forceRasterizedBatches.clear();
    overlayCache.InvalidateOverlayGeometryCaches();
    overlayCache.ClearStaticEmissiveOverlays();
    RebuildHeatHazeCache();
    RebuildSurfaceMask();
    m_uploadedSurfaces.assign(scene.surfaces.size(), UploadedSurfaceState{});
    BuildEmissiveLights(instance, assets, fallbackMaterial, log);
    m_uploadedForceRasterizedAliasIds = CollectForceRasterizedAliasInstances();

    uint32_t uploadedSurfaces = 0;
    std::vector<QrVertex> meterVertices;
    const StaticSceneUploadArgs uploadArgs{
        instance, assets, fallbackMaterial, meterVertices, log,
    };
    if (!UploadStaticSurfaces(uploadArgs, uploadedSurfaces))
    {
        return false;
    }

    UploadPromotedOverlayGeometries(instance, assets, fallbackMaterial, meterVertices);

    if (scene.surfaces.empty() && !scene.vertices.empty() && !scene.indices.empty() &&
        !UploadFallbackStaticMesh(instance, scene, fallbackMaterial, meterVertices, log))
    {
        return false;
    }

    EmitLog(log, "geometry upload: " + std::to_string(uploadedSurfaces) + " surfaces");

    if (!scene.overlaySurfaces.empty())
    {
        const EditorOverlaySceneUploadOptions overlayOpts{
            &scene,      &materials, &assets,
            nullptr,     settings.truelight > 0.0f, settings.emissiveNee,
            0.0f,        nullptr,    &overlayState,
            &authoredDecalMeshes, BaseOverlaySurfaceCount(),
        };
        UploadEditorStaticEmissiveOverlays(instance, overlayOpts, overlayCache);
    }

    const QrResult submitResult = qrSubmitStaticGeometries(instance);
    if (submitResult == QR_SUCCESS)
    {
        materialBakes.EndPass(instance);
        m_staticGeometryUploaded = true;
        m_dirtyTextureIndices.clear();
        m_uploadedTruelight = settings.truelight;
        m_uploadedEmissiveNee = settings.emissiveNee;
        UploadMediumVolumes(instance, nullptr, log);
    }
    else
    {
        overlayCache.ClearStaticEmissiveOverlays();
    }

    EmitLog(log, "material bakes: " + std::to_string(materialBakes.Count()));
    EmitLog(log, "submit static scene: " + std::string(qrGetResultDescription(submitResult)));
    return submitResult == QR_SUCCESS;
}

namespace
{

uint32_t BlasBucketOf(QrGeometryPassThroughType passThrough)
{
    switch (passThrough)
    {
    case QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED:
        return 1u;
    case QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT:
        return 2u;
    case QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT:
    case QR_GEOMETRY_PASS_THROUGH_TYPE_ACID_REFLECT_REFRACT:
        return 3u;
    default:
        return 0u;
    }
}

bool IsLiquidWaveSubdividedSurface(const EditorSurface &surface,
                                   QrGeometryPassThroughType passThrough)
{
    if (surface.kind == EditorSurfaceKind::Sky)
    {
        return false;
    }
    return passThrough == QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_ONLY_REFLECT ||
           passThrough == QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT ||
           passThrough == QR_GEOMETRY_PASS_THROUGH_TYPE_ACID_REFLECT_REFRACT;
}

bool HasTextureFullbright(const EditorTexture *tex)
{
    return tex != nullptr && tex->width > 0u && tex->height > 0u &&
           tex->fullbright.size() == size_t(tex->width) * size_t(tex->height);
}

bool HasSurfaceUvTransformChanged(const EditorMaterialParams &a, const EditorMaterialParams &b)
{
    return a.textureScaleU != b.textureScaleU || a.textureScaleV != b.textureScaleV ||
           a.textureOffsetU != b.textureOffsetU || a.textureOffsetV != b.textureOffsetV;
}

bool IsDtalSurfaceActive(const EditorMaterialParams &p)
{
    return p.luma || p.emissiveEnabled || !p.emissiveTexture.empty() || p.hasColorEmissive;
}

auto MakeDtalCoreTuple(const EditorMaterialParams &p)
{
    return std::tie(p.enabled, p.luma, p.emissiveEnabled, p.emissiveFactor, p.emissiveTexture,
                    p.hasColorEmissive, p.emissiveBlocks, p.hasEmissiveTint, p.emissiveTint[0],
                    p.emissiveTint[1], p.emissiveTint[2], p.lumaBlend, p.lumaThreshold,
                    p.lumaFeather, p.lightStyles, p.hasLightColor, p.lightColor[0],
                    p.lightColor[1], p.lightColor[2], p.lightBrightness, p.lightMinArea,
                    p.lightFocus, p.lightFocusSoft, p.lightProjector, p.lightShafts,
                    p.lightShaftsPower, p.lightShaftsDistance, p.lightShaftsFalloff, p.heatHaze,
                    p.heatHazeStrength, p.heatHazeRadius, p.heatHazeHeight);
}

bool HasDtalFieldsChanged(const EditorMaterialParams &a, const EditorMaterialParams &b,
                          bool dirtyTexture)
{
    if (MakeDtalCoreTuple(a) != MakeDtalCoreTuple(b))
    {
        return true;
    }
    if (!IsDtalSurfaceActive(a) && !IsDtalSurfaceActive(b))
    {
        return false;
    }
    return dirtyTexture ||
           std::tie(a.baseTexture, a.overlayTexture, a.disabledStagesMask, a.baseFactor,
                    a.hasBaseTint, a.baseTint[0], a.baseTint[1], a.baseTint[2]) !=
               std::tie(b.baseTexture, b.overlayTexture, b.disabledStagesMask, b.baseFactor,
                        b.hasBaseTint, b.baseTint[0], b.baseTint[1], b.baseTint[2]);
}

bool HasMediumVolumeFieldsChanged(const EditorMaterialParams &a, const EditorMaterialParams &b)
{
    return std::tie(a.particleMedium, a.particleMediumDensity, a.particleMediumViscosity,
                    a.particleMediumGravityScale, a.particleMediumFlow[0], a.particleMediumFlow[1],
                    a.particleMediumFlow[2], a.particleMediumTurbulenceStrength,
                    a.particleMediumTurbulenceFrequency, a.particleMediumQuench,
                    a.particleMediumHazard, a.particleMediumDepth, a.particleMediumPassThrough) !=
           std::tie(b.particleMedium, b.particleMediumDensity, b.particleMediumViscosity,
                    b.particleMediumGravityScale, b.particleMediumFlow[0], b.particleMediumFlow[1],
                    b.particleMediumFlow[2], b.particleMediumTurbulenceStrength,
                    b.particleMediumTurbulenceFrequency, b.particleMediumQuench,
                    b.particleMediumHazard, b.particleMediumDepth, b.particleMediumPassThrough);
}

auto MakeBakeStructuralTuple(const EditorMaterialParams &p)
{
    return std::tie(p.baseTexture, p.normalTexture, p.heightTexture, p.emissiveTexture,
                    p.glossTexture, p.overlayTexture, p.textureSss, p.bumpScale, p.transparency,
                    p.alphaMatteMode, p.alphaMatteThreshold, p.alphaMatteSoftness,
                    p.lumaBlend, p.metalnessFromNormalAlpha, p.glossEnabled, p.hasColorGloss,
                    p.glossBlocks, p.glossThreshold, p.glossFeather, p.emissiveEnabled,
                    p.hasColorEmissive, p.emissiveBlocks, p.hasEmissiveTint, p.emissiveTint[0],
                    p.emissiveTint[1], p.emissiveTint[2], p.lumaThreshold, p.lumaFeather,
                    p.sssEnabled, p.sssBlocks, p.sssThreshold, p.sssFeather,
                    p.disabledStagesMask, p.mirror);
}

bool HasBakeKeyFieldsChanged(const EditorMaterialParams &a, const EditorMaterialParams &b,
                             bool prevHasActiveBake, bool hasFullbright)
{
    if (MakeBakeStructuralTuple(a) != MakeBakeStructuralTuple(b) ||
        HasEditorSubsurface(a) != HasEditorSubsurface(b))
    {
        return true;
    }
    if (!prevHasActiveBake && !hasFullbright)
    {
        return false;
    }
    return std::tie(a.baseFactor, a.roughnessOverride, a.metalnessFactor, a.emissiveFactor) !=
           std::tie(b.baseFactor, b.roughnessOverride, b.metalnessFactor, b.emissiveFactor);
}

QrGeometryMaterialUpdateInfo BuildMaterialUpdateInfoFromUpload(uint64_t uniqueID,
                                                               const QrGeometryUploadInfo &upload)
{
    QrGeometryMaterialUpdateInfo info = {};
    info.staticUniqueID = uniqueID;
    info.updateMask = QR_GEOMETRY_MATERIAL_UPDATE_ALL_BITS;
    info.flags = upload.flags;
    info.passThroughType = upload.passThroughType;
    for (int l = 0; l < 3; l++)
    {
        info.layerColors[l] = upload.layerColors[l];
        info.layerBlendingTypes[l] = upload.layerBlendingTypes[l];
    }
    info.defaultRoughness = upload.defaultRoughness;
    info.defaultMetallicity = upload.defaultMetallicity;
    info.defaultEmission = upload.defaultEmission;
    info.geomMaterial = upload.geomMaterial;
    info.subsurfaceColor = upload.subsurfaceColor;
    info.subsurfaceRadius = upload.subsurfaceRadius;
    info.subsurfaceStrength = upload.subsurfaceStrength;
    info.waterParams = upload.waterParams;
    return info;
}

EditorMaterialParams MakeEffectiveSurfaceParams(const EditorMaterialParams &params,
                                                const EditorSurfaceEmissionUploadMode &mode)
{
    return BuildEffectiveSurfaceSlotParams(params, mode.suppressBaseSurfaceEmission);
}

struct SurfaceChangeProbe
{
    bool nextUploaded = false;
    bool prevUploaded = false;
    bool nextCutoutBacking = false;
    bool prevCutoutBacking = false;
    bool nextLiquid = false;
    bool prevLiquid = false;
    bool dirtyTex = false;
    QrGeometryPassThroughType nextPassThrough = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    QrGeometryPassThroughType prevPassThrough = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
};

bool HasSubdivisionParamsChanged(const EditorMaterialParams &prevParams,
                                 const EditorMaterialParams &params)
{
    return params.subdMode != prevParams.subdMode ||
           params.subdLevel != prevParams.subdLevel ||
           params.subdCreaseAngle != prevParams.subdCreaseAngle ||
           params.subdPhong != prevParams.subdPhong ||
           params.subdBakedNormals != prevParams.subdBakedNormals;
}

bool IsSurfaceTier2Change(const SurfaceChangeProbe &probe, const EditorMaterialParams &prevParams,
                          const EditorMaterialParams &params)
{
    if (probe.nextUploaded != probe.prevUploaded ||
        probe.nextCutoutBacking != probe.prevCutoutBacking ||
        BlasBucketOf(probe.nextPassThrough) != BlasBucketOf(probe.prevPassThrough) ||
        probe.nextLiquid != probe.prevLiquid ||
        HasSubdivisionParamsChanged(prevParams, params))
    {
        return true;
    }
    if ((params.forceRasterize || prevParams.forceRasterize) &&
        (params != prevParams || probe.dirtyTex))
    {
        return true;
    }
    if ((probe.prevLiquid || probe.nextLiquid) && params.exactNormals != prevParams.exactNormals)
    {
        return true;
    }
    return probe.nextLiquid && HasSurfaceUvTransformChanged(prevParams, params);
}

bool AnyDirtyTextureReferencedByBakes(const EditorMaterialBakes &bakes,
                                      const std::unordered_set<int32_t> &dirtyIndices)
{
    for (int32_t texIdx : dirtyIndices)
    {
        if (bakes.ReferencesTexture(texIdx))
        {
            return true;
        }
    }
    return false;
}

} // namespace

void EditorSceneRuntime::MarkTextureContentReplaced(int32_t textureIndex)
{
    if (textureIndex >= 0)
    {
        m_dirtyTextureIndices.insert(textureIndex);
    }
}

bool EditorSceneRuntime::SurfaceUsesDirtyTexture(const EditorSurface &surface,
                                                 const EditorMaterialParams &params) const
{
    if (m_dirtyTextureIndices.empty())
    {
        return false;
    }
    auto isDirty = [&](int32_t idx) {
        return idx >= 0 && m_dirtyTextureIndices.find(idx) != m_dirtyTextureIndices.end();
    };
    if (isDirty(surface.texture))
    {
        return true;
    }
    const std::string *const names[] = {
        &params.baseTexture, &params.normalTexture, &params.heightTexture,
        &params.emissiveTexture, &params.glossTexture, &params.overlayTexture,
        &params.textureSss,
    };
    for (const std::string *name : names)
    {
        if (!name->empty() && isDirty(TextureIndexByName(*name)))
        {
            return true;
        }
    }
    return false;
}

struct EditorSceneRuntime::SurfacePlanDeltaInput
{
    const EditorMaterialParams &params;
    const EditorMaterialParams &nextEffective;
    const EditorSurfaceEmissionUploadMode &nextMode;
    bool dirtyTex = false;
    bool nextUploaded = false;
    bool surfaceChanged = false;
};

bool EditorSceneRuntime::ShouldEscalateSplitSurfaceUv(size_t surfaceIndex,
                                                      const EditorSurface &surface,
                                                      const EditorMaterialParams &params,
                                                      const UploadedSurfaceState &prev) const
{
    if (prev.isChunkSplit)
    {
        return true;
    }
    const std::vector<uint8_t> *faceMask =
        (surfaceIndex < m_faceRenderMask.size() && !m_faceRenderMask[surfaceIndex].empty())
            ? &m_faceRenderMask[surfaceIndex]
            : nullptr;
    return SplitSurfaceForceRasterized(surface, params.forceRasterize,
                                       m_uploadedForceRasterizedAliasIds, faceMask)
               .kind != ForceRasterSplitKind::AllTraced;
}

void EditorSceneRuntime::RecordSurfacePlanDelta(size_t surfaceIndex, const EditorSurface &surface,
                                                const SurfacePlanDeltaInput &delta,
                                                EditorMaterialUpdatePlan &plan) const
{
    const UploadedSurfaceState &prev = m_uploadedSurfaces[surfaceIndex];
    plan.needsDtalRebuild |= HasDtalFieldsChanged(prev.rawParams, delta.params, delta.dirtyTex);
    plan.needsMediumVolumes |= HasMediumVolumeFieldsChanged(prev.rawParams, delta.params);

    if (delta.surfaceChanged && delta.nextUploaded)
    {
        plan.dirtySurfaces.push_back(surfaceIndex);
        const EditorTexture *surfTex =
            (surface.texture >= 0 && size_t(surface.texture) < scene.textures.size())
                ? &scene.textures[size_t(surface.texture)]
                : nullptr;
        plan.needsCpuBake |= HasBakeKeyFieldsChanged(
            prev.rawParams, delta.params, prev.hasActiveBake, HasTextureFullbright(surfTex));
    }
}

bool EditorSceneRuntime::HasSurfaceMaterialChanged(
    const UploadedSurfaceState &prev,
    const EditorMaterialParams &params,
    const EditorMaterialParams &nextEffective,
    const EditorSurfaceEmissionUploadMode &nextMode,
    bool dirtyTex)
{
    return dirtyTex || params != prev.rawParams || nextEffective != prev.effectiveParams ||
           nextMode.emitRayOnly != prev.emitRayOnly ||
           nextMode.suppressBaseSurfaceEmission != prev.suppressBaseEmission;
}

bool EditorSceneRuntime::ClassifySingleSurfaceMaterialChange(size_t surfaceIndex,
                                                             EditorMaterialUpdatePlan &plan) const
{
    const EditorSurface &surface = scene.surfaces[surfaceIndex];
    const EditorMaterialParams &params = materials.For(surface);
    const UploadedSurfaceState &prev = m_uploadedSurfaces[surfaceIndex];
    const bool nextSkipProxy = ShouldSkipMergedOverlayProxySurface(surface);
    const bool nextHasGroups = SurfaceHasMaterialGroups(surfaceIndex);
    if (nextSkipProxy != prev.skipProxy || nextHasGroups != prev.hasMaterialGroups)
    {
        plan.tier = EditorMaterialUpdateTier::FullStaticUpload;
        return false;
    }
    if (nextSkipProxy)
    {
        return true;
    }

    QrGeometryUploadInfo ptProbe = {};
    ApplyEditorMaterial(params, PassThroughTypeForSurface(surface.kind), ptProbe);
    const SurfaceChangeProbe sp{
        ShouldUploadStaticSurface(scene, surface, params),
        prev.uploaded,
        surface.isCutoutUnderlay && surface.kind != EditorSurfaceKind::Sky &&
            HasEnabledSurfaceUnderlayStage(scene, surface, params),
        prev.hasCutoutBacking,
        IsLiquidWaveSubdividedSurface(surface, ptProbe.passThroughType),
        prev.isLiquidWaveSubdivided,
        SurfaceUsesDirtyTexture(surface, params),
        ptProbe.passThroughType,
        prev.passThrough,
    };
    const bool uvChanged = sp.nextUploaded && HasSurfaceUvTransformChanged(prev.rawParams, params);
    const bool splitUvChanged =
        uvChanged && ShouldEscalateSplitSurfaceUv(surfaceIndex, surface, params, prev);
    if (IsSurfaceTier2Change(sp, prev.rawParams, params) || splitUvChanged)
    {
        plan.tier = EditorMaterialUpdateTier::FullStaticUpload;
        return false;
    }

    const EditorSurfaceEmissionUploadMode nextMode = ResolveEditorSurfaceEmissionUploadMode(
        scene, surface, params, settings.truelight > 0.0f, settings.emissiveNee);
    const EditorMaterialParams nextEffective = MakeEffectiveSurfaceParams(params, nextMode);
    const bool surfaceChanged =
        HasSurfaceMaterialChanged(prev, params, nextEffective, nextMode, sp.dirtyTex);
    if (nextHasGroups && surfaceChanged)
    {
        plan.tier = EditorMaterialUpdateTier::FullStaticUpload;
        return false;
    }

    const SurfacePlanDeltaInput delta{
        params, nextEffective, nextMode, sp.dirtyTex, sp.nextUploaded, surfaceChanged,
    };
    RecordSurfacePlanDelta(surfaceIndex, surface, delta, plan);
    if (uvChanged)
    {
        plan.dirtyTexCoordSurfaces.push_back(surfaceIndex);
        plan.needsTexCoordUpdate = true;
    }
    return true;
}

EditorMaterialUpdatePlan EditorSceneRuntime::ClassifyMaterialChanges(bool decorationsChanged) const
{
    EditorMaterialUpdatePlan plan;
    if (!m_staticGeometryUploaded || decorationsChanged ||
        m_uploadedSurfaces.size() != scene.surfaces.size() || HasForceRasterizedSetChanged())
    {
        plan.tier = EditorMaterialUpdateTier::FullStaticUpload;
        return plan;
    }

    plan.needsDtalRebuild =
        settings.truelight != m_uploadedTruelight || settings.emissiveNee != m_uploadedEmissiveNee;
    plan.needsCpuBake = AnyDirtyTextureReferencedByBakes(materialBakes, m_dirtyTextureIndices);

    for (size_t i = 0; i < scene.surfaces.size(); i++)
    {
        if (!ClassifySingleSurfaceMaterialChange(i, plan))
        {
            return plan;
        }
    }

    if (plan.needsDtalRebuild || plan.needsMediumVolumes)
    {
        plan.tier = EditorMaterialUpdateTier::GpuWithSecondary;
    }
    else if (!plan.dirtySurfaces.empty() || plan.needsTexCoordUpdate ||
             !m_dirtyTextureIndices.empty())
    {
        plan.tier = EditorMaterialUpdateTier::GpuOnlyFast;
    }
    return plan;
}

bool EditorSceneRuntime::ApplyDirtyTextureRebakes(QrInstance instance,
                                                  const EditorAssetSource &assets,
                                                  std::vector<QrMaterial> &outDeferredDestroy)
{
    if (m_dirtyTextureIndices.empty())
    {
        return true;
    }
    const auto resolve = [&](const std::string &name) {
        return ResolveOrLoadTexture(instance, assets, name);
    };
    for (int32_t texIdx : m_dirtyTextureIndices)
    {
        materialBakes.RebakeForTexture(instance, texIdx, scene, resolve, &outDeferredDestroy);
        dynamicMaterialBakes.InvalidateTextureDeferred(texIdx, outDeferredDestroy);
        if (texIdx >= 0 && size_t(texIdx) < scene.textures.size())
        {
            overlayCache.InvalidateTexture(
                NormalizeEditorAssetPath(scene.textures[size_t(texIdx)].name), outDeferredDestroy);
        }
    }
    overlayCache.InvalidateSceneTextureIndex();
    ClearDynamicMaterialCache();
    return true;
}

struct EditorSceneRuntime::IncrementalUpdateBatchContext
{
    QrInstance instance = nullptr;
    const EditorAssetSource &assets;
    QrMaterial fallbackMaterial = QR_NO_MATERIAL;
    std::unordered_map<QrMaterial, uint32_t> totalRefs;
    std::unordered_map<QrMaterial, uint32_t> dirtyRefs;
    std::unordered_set<QrMaterial> claimedReusable;
    std::vector<QrGeometryMaterialUpdateInfo> &outUpdates;
    std::vector<UploadedSurfaceState> &outNextStates;
};

void EditorSceneRuntime::CountActiveBakeMaterialRefs(
    const std::vector<size_t> &dirtySurfaces,
    std::unordered_map<QrMaterial, uint32_t> &totalRefs,
    std::unordered_map<QrMaterial, uint32_t> &dirtyRefs) const
{
    for (const UploadedSurfaceState &state : m_uploadedSurfaces)
    {
        if (state.uploaded && state.hasActiveBake && state.boundMaterial != QR_NO_MATERIAL)
        {
            totalRefs[state.boundMaterial]++;
        }
    }
    for (size_t surfIdx : dirtySurfaces)
    {
        const UploadedSurfaceState &state = m_uploadedSurfaces[surfIdx];
        if (state.uploaded && state.hasActiveBake && state.boundMaterial != QR_NO_MATERIAL)
        {
            dirtyRefs[state.boundMaterial]++;
        }
    }
}

QrMaterial EditorSceneRuntime::ResolveSurfacePoolFallback(
    QrInstance instance, const EditorAssetSource &assets, const EditorSurface &surface,
    const EditorMaterialParams &effectiveParams, const std::string &effectiveName,
    QrMaterial fallbackMaterial)
{
    int32_t index = ResolveOrLoadTexture(instance, assets, effectiveParams.baseTexture);
    if (index < 0 && !effectiveName.empty() && effectiveName != surface.textureName)
    {
        index = TextureIndexByName(effectiveName);
    }
    return (index >= 0 && size_t(index) < textureMaterials.size() &&
            textureMaterials[size_t(index)] != QR_NO_MATERIAL)
               ? textureMaterials[size_t(index)]
               : SurfaceMaterial(surface, fallbackMaterial);
}

void EditorSceneRuntime::BuildSingleIncrementalSurfaceUpdate(IncrementalUpdateBatchContext &ctx,
                                                             size_t surfIdx)
{
    const EditorSurface &surface = scene.surfaces[surfIdx];
    const EditorMaterialParams &params = materials.For(surface);
    const UploadedSurfaceState &prev = m_uploadedSurfaces[surfIdx];
    const EditorSurfaceEmissionUploadMode emissionMode = ResolveEditorSurfaceEmissionUploadMode(
        scene, surface, params, settings.truelight > 0.0f, settings.emissiveNee);
    const EditorMaterialParams effectiveParams = MakeEffectiveSurfaceParams(params, emissionMode);

    const bool canReuse = prev.hasActiveBake && prev.boundMaterial != QR_NO_MATERIAL &&
                          ctx.dirtyRefs[prev.boundMaterial] == ctx.totalRefs[prev.boundMaterial] &&
                          ctx.claimedReusable.find(prev.boundMaterial) == ctx.claimedReusable.end();
    const QrMaterial reusable = canReuse ? prev.boundMaterial : QR_NO_MATERIAL;
    const std::string &effectiveName = materials.EffectiveNameFor(surface);
    const auto resolve = [&](const std::string &name) {
        return ResolveOrLoadTexture(ctx.instance, ctx.assets, name);
    };
    QrMaterial material = materialBakes.GetOrReplace(
        ctx.instance, effectiveName, effectiveParams, scene, resolve, reusable, false);
    const bool isBake = material != QR_NO_MATERIAL;
    if (isBake && material == reusable)
    {
        ctx.claimedReusable.insert(reusable);
    }
    if (!isBake)
    {
        material = ResolveSurfacePoolFallback(ctx.instance, ctx.assets, surface, effectiveParams,
                                              effectiveName, ctx.fallbackMaterial);
    }

    QrGeometryUploadInfo upload = {};
    upload.flags = surface.hasAuthoredNormals
                       ? 0u
                       : uint32_t(QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT);
    BuildSurfaceGeometryProps(surface, effectiveParams, emissionMode, material, upload);
    if (!prev.uploadedUniqueIds.empty())
    {
        for (uint64_t uid : prev.uploadedUniqueIds)
        {
            ctx.outUpdates.push_back(BuildMaterialUpdateInfoFromUpload(uid, upload));
        }
    }
    else
    {
        ctx.outUpdates.push_back(BuildMaterialUpdateInfoFromUpload(uint64_t(surfIdx) + 1u, upload));
    }

    UploadedSurfaceState &next = ctx.outNextStates[surfIdx];
    next.passThrough = upload.passThroughType;
    next.boundMaterial = material;
    next.rawParams = params;
    next.effectiveParams = effectiveParams;
    next.emitRayOnly = emissionMode.emitRayOnly;
    next.suppressBaseEmission = emissionMode.suppressBaseSurfaceEmission;
    next.hasActiveBake = isBake;
}

bool EditorSceneRuntime::BuildIncrementalSurfaceUpdates(
    QrInstance instance, const EditorAssetSource &assets, const EditorMaterialUpdatePlan &plan,
    QrMaterial fallbackMaterial, std::vector<QrGeometryMaterialUpdateInfo> &outUpdates,
    std::vector<UploadedSurfaceState> &outNextStates)
{
    outUpdates.clear();
    outNextStates = m_uploadedSurfaces;
    if (plan.dirtySurfaces.empty())
    {
        return true;
    }

    IncrementalUpdateBatchContext ctx{
        instance, assets, fallbackMaterial, {}, {}, {}, outUpdates, outNextStates,
    };
    CountActiveBakeMaterialRefs(plan.dirtySurfaces, ctx.totalRefs, ctx.dirtyRefs);

    outUpdates.reserve(plan.dirtySurfaces.size());
    for (size_t surfIdx : plan.dirtySurfaces)
    {
        BuildSingleIncrementalSurfaceUpdate(ctx, surfIdx);
    }
    return true;
}

bool EditorSceneRuntime::ApplyDirtyTexCoordUpdates(QrInstance instance,
                                                    const EditorMaterialUpdatePlan &plan)
{
    if (!plan.needsTexCoordUpdate)
    {
        return true;
    }

    std::vector<float> uvs;
    for (size_t surfIdx : plan.dirtyTexCoordSurfaces)
    {
        const EditorSurface &surface = scene.surfaces[surfIdx];
        const EditorMaterialParams &params = materials.For(surface);
        uvs.resize(surface.vertices.size() * 2u);
        for (size_t v = 0; v < surface.vertices.size(); v++)
        {
            uvs[v * 2u + 0u] =
                surface.vertices[v].texCoord[0] * params.textureScaleU + params.textureOffsetU;
            uvs[v * 2u + 1u] =
                surface.vertices[v].texCoord[1] * params.textureScaleV + params.textureOffsetV;
        }
        QrUpdateTexCoordsInfo info = {};
        info.staticUniqueID = uint64_t(surfIdx) + 1u;
        info.vertexOffset = 0u;
        info.vertexCount = uint32_t(surface.vertices.size());
        info.pTexCoordLayerData[0] = uvs.data();
        if (qrUpdateGeometryTexCoords(instance, &info) != QR_SUCCESS)
        {
            return false;
        }
    }
    return true;
}

void EditorSceneRuntime::SweepUnusedMaterialBakesDeferred(
    std::vector<QrMaterial> &outDeferredDestroy)
{
    materialBakes.BeginPass();
    for (const UploadedSurfaceState &state : m_uploadedSurfaces)
    {
        if (state.uploaded && state.boundMaterial != QR_NO_MATERIAL)
        {
            materialBakes.MarkUsed(state.boundMaterial);
        }
    }
    for (const EditorEmissiveLight &light : emissiveLights)
    {
        if (light.info.material != QR_NO_MATERIAL)
        {
            materialBakes.MarkUsed(light.info.material);
        }
    }
    for (const ForceRasterizedBatch &batch : m_forceRasterizedBatches)
    {
        if (batch.material != QR_NO_MATERIAL)
        {
            materialBakes.MarkUsed(batch.material);
        }
    }
    materialBakes.EndPassDeferred(outDeferredDestroy);
}

bool EditorSceneRuntime::ApplyIncrementalMaterialUpdates(
    QrInstance instance, const EditorAssetSource &assets, QrMaterial fallbackMaterial,
    std::vector<QrMaterial> &outDeferredDestroy, EditorIncrementalUpdateResult &outResult,
    const EditorRuntimeLogFn &log)
{
    outResult = {};
    if (instance == nullptr)
    {
        return false;
    }

    const EditorMaterialUpdatePlan plan = ClassifyMaterialChanges(false);
    if (plan.tier == EditorMaterialUpdateTier::None)
    {
        return true;
    }
    if (plan.tier == EditorMaterialUpdateTier::FullStaticUpload)
    {
        outResult.didFullStaticUpload = true;
        outResult.didDtalRebuild = true;
        return UploadStaticGeometry(instance, assets, fallbackMaterial, log);
    }

    ApplyDirtyTextureRebakes(instance, assets, outDeferredDestroy);

    std::vector<QrGeometryMaterialUpdateInfo> updates;
    std::vector<UploadedSurfaceState> nextStates;
    BuildIncrementalSurfaceUpdates(instance, assets, plan, fallbackMaterial, updates, nextStates);

    const bool geomOk =
        updates.empty() ||
        qrUpdateGeometryMaterials(instance, uint32_t(updates.size()), updates.data()) == QR_SUCCESS;
    const bool uvOk = geomOk && ApplyDirtyTexCoordUpdates(instance, plan);
    if (!uvOk)
    {
        outResult.didFullStaticUpload = true;
        outResult.didDtalRebuild = true;
        return UploadStaticGeometry(instance, assets, fallbackMaterial, log);
    }

    m_uploadedSurfaces = std::move(nextStates);
    for (size_t surfIdx : plan.dirtyTexCoordSurfaces)
    {
        m_uploadedSurfaces[surfIdx].rawParams = materials.For(scene.surfaces[surfIdx]);
    }
    m_dirtyTextureIndices.clear();
    m_uploadedTruelight = settings.truelight;
    m_uploadedEmissiveNee = settings.emissiveNee;

    if (plan.needsDtalRebuild)
    {
        RebuildHeatHazeCache();
        BuildEmissiveLights(instance, assets, fallbackMaterial, log);
        outResult.didDtalRebuild = true;
    }
    if (plan.needsMediumVolumes)
    {
        mediumVolumesDirty = true;
        UploadMediumVolumes(instance, nullptr, log);
    }
    SweepUnusedMaterialBakesDeferred(outDeferredDestroy);
    return true;
}

bool EditorSceneRuntime::UploadWorldClusters(QrInstance instance, const EditorRuntimeLogFn &log)
{
    if (instance == nullptr)
    {
        return false;
    }

    const EditorWorldClusters &clusters = scene.worldClusters;
    QrClusterSkyVisibilityUploadInfo upload = {};
    const uint32_t numClusters = uint32_t(clusters.mins.size());
    if (clusters.numLeafs != 0u && numClusters > 0u && !clusters.skyVis.empty())
    {
        upload.numClusters = numClusters;
        upload.pClusterSkyVisibility = clusters.skyVis.data();
    }

    const QrResult result = qrUploadClusterSkyVisibility(instance, &upload);
    if (result != QR_SUCCESS)
    {
        EmitLog(log, "cluster sky visibility: " + std::string(qrGetResultDescription(result)));
        return false;
    }

    if (upload.numClusters > 0u)
    {
        size_t resolved = 0;
        for (const EditorLight &light : scene.lights)
        {
            if (light.cluster != QR_CLUSTER_NONE)
            {
                resolved++;
            }
        }
        EmitLog(log, "world clusters: " + std::to_string(numClusters) +
                         " clusters, lights resolved " + std::to_string(resolved) + "/" +
                         std::to_string(scene.lights.size()));
        LogSurfaceClusterSummary(scene, numClusters, log);
    }
    return true;
}

void EditorSceneRuntime::CreateSkyboxMaterials(QrInstance instance,
                                               const EditorAssetSource &assets,
                                               const EditorRuntimeLogFn &log)
{
    if (instance == nullptr)
    {
        return;
    }

    const std::string rawKey = NormalizeEditorAssetPath(scene.skyboxName);
    const std::string q1Key = NormalizeEditorAssetPath("gfx/env/" + scene.skyboxName);
    const std::string &baseKey =
        (scene.usesExternalLightingModel || rawKey.rfind("env/", 0) == 0) ? rawKey : q1Key;

    double rgbSum[3] = { 0.0, 0.0, 0.0 };
    uint64_t pixelCount = 0;
    int loadedFaces = 0;
    for (int i = 0; i < 6; i++)
    {
        SkyboxFacePixels face;
        if (!ResolveSkyboxFaceRgba(assets, scene, baseKey, q1Key, i, face))
        {
            continue;
        }
        QrMaterialCreateInfo info = {};
        info.size = { face.width, face.height };
        info.filter = QR_SAMPLER_FILTER_LINEAR;
        info.addressModeU = QR_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        info.addressModeV = QR_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        info.textures.pDataAlbedoAlpha = face.rgba.data();
        if (qrCreateMaterial(instance, &info, &skyboxMaterials[i]) == QR_SUCCESS)
        {
            skyboxWidths[i] = face.width;
            skyboxHeights[i] = face.height;
            loadedFaces++;
            AccumulateSkyboxRgb(face.rgba, face.width, face.height, rgbSum, pixelCount);
        }
    }

    hasSkybox = loadedFaces > 0;
    if (!scene.skyboxName.empty() || hasSkybox)
    {
        const std::string label =
            scene.skyboxName.empty() ? std::string("generated cloud sky") : scene.skyboxName;
        EmitLog(log, "skybox '" + label + "': " + std::to_string(loadedFaces) + "/6 faces loaded");
    }

    if (hasSkybox && !scene.hasSkyFlatColor && pixelCount > 0u)
    {
        const double scale = 1.0 / (double(pixelCount) * 255.0);
        scene.skyFlatColor[0] = float(rgbSum[0] * scale);
        scene.skyFlatColor[1] = float(rgbSum[1] * scale);
        scene.skyFlatColor[2] = float(rgbSum[2] * scale);
        scene.hasSkyFlatColor = true;
    }
}

void EditorSceneRuntime::CreateScrollingSkyMaterials(QrInstance instance,
                                                     const EditorAssetSource &assets,
                                                     const EditorRuntimeLogFn &log)
{
    DestroySkyMaterials(instance);
    CreateSkyboxMaterials(instance, assets, log);

    if (instance == nullptr || !scene.hasScrollingSky || scene.skyLayerWidth == 0u ||
        scene.skyLayerHeight == 0u)
    {
        return;
    }
    const size_t expectedBytes = size_t(scene.skyLayerWidth) * size_t(scene.skyLayerHeight) * 4u;
    if (scene.skySolidRgba.size() != expectedBytes || scene.skyAlphaRgba.size() != expectedBytes)
    {
        return;
    }

    QrMaterialCreateInfo info = {};
    info.size = { scene.skyLayerWidth, scene.skyLayerHeight };
    info.filter = QR_SAMPLER_FILTER_LINEAR;
    info.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
    info.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;
    info.textures.pDataAlbedoAlpha = scene.skySolidRgba.data();
    qrCreateMaterial(instance, &info, &skySolidMaterial);
    info.textures.pDataAlbedoAlpha = scene.skyAlphaRgba.data();
    qrCreateMaterial(instance, &info, &skyAlphaMaterial);
}

void EditorSceneRuntime::UploadSky(QrInstance instance, const float cameraOrigin[3],
                                   double timeSeconds, float skyDistance) const
{
    if (instance == nullptr || cameraOrigin == nullptr ||
        (settings.skyType != QR_SKY_TYPE_RASTERIZED_GEOMETRY &&
         settings.skyType != QR_SKY_TYPE_CUBEMAP))
    {
        return;
    }

    const float halfExtent = std::max(skyDistance * 0.5f, 512.0f) / std::sqrt(3.0f);
    const ScrollingSkyContext ctx{
        cameraOrigin,
        halfExtent,
    };
    const float visibleSkyScale =
        std::max(0.0f, settings.skyScale * settings.skyBrightness * settings.brightness);
    const QrFloat4D skyColor = { visibleSkyScale, visibleSkyScale, visibleSkyScale, 1.0f };
    const bool hasScrolling = scene.hasScrollingSky && skySolidMaterial != QR_NO_MATERIAL &&
                              skyAlphaMaterial != QR_NO_MATERIAL;

    if (settings.skyType == QR_SKY_TYPE_CUBEMAP)
    {
        if (hasSkybox)
        {
            UploadSkyboxGeometry(instance, ctx, skyboxMaterials, skyboxWidths, skyboxHeights,
                                 skyColor);
            return;
        }
        if (!hasScrolling)
        {
            return;
        }
    }
    else if (!hasScrolling)
    {
        if (hasSkybox)
        {
            UploadSkyboxGeometry(instance, ctx, skyboxMaterials, skyboxWidths, skyboxHeights,
                                 skyColor);
        }
        return;
    }

    if (m_cachedScrollingSkyHalfExtent != halfExtent || m_cachedScrollingSkyVerts.empty())
    {
        RebuildScrollingSkyMesh(halfExtent, m_cachedScrollingSkyVerts);
        m_cachedScrollingSkyHalfExtent = halfExtent;
    }

    const float solidScroll = float(std::fmod(timeSeconds * 8.0, 128.0)) * (1.0f / 128.0f);
    const float alphaScroll = float(std::fmod(timeSeconds * 16.0, 128.0)) * (1.0f / 128.0f);

    QrRasterizedGeometryUploadInfo upload = {};
    upload.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SKY;
    upload.transform.matrix[0][0] = 1.0f;
    upload.transform.matrix[1][1] = 1.0f;
    upload.transform.matrix[2][2] = 1.0f;
    upload.transform.matrix[0][3] = EditorMetersLength(cameraOrigin[0]);
    upload.transform.matrix[1][3] = EditorMetersLength(cameraOrigin[1]);
    upload.transform.matrix[2][3] = EditorMetersLength(cameraOrigin[2]);
    upload.color = skyColor;
    upload.vertexCount = uint32_t(m_cachedScrollingSkyVerts.size());
    upload.pVertices = m_cachedScrollingSkyVerts.data();
    upload.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_TEXCOORD_TRANSFORM;
    upload.texCoordScale[0] = 1.0f;
    upload.texCoordScale[1] = 1.0f;
    upload.texCoordOffset[0] = solidScroll;
    upload.texCoordOffset[1] = solidScroll;
    upload.material = skySolidMaterial;
    qrUploadRasterizedGeometry(instance, &upload, nullptr, nullptr);

    upload.material = skyAlphaMaterial;
    upload.texCoordOffset[0] = alphaScroll;
    upload.texCoordOffset[1] = alphaScroll;
    upload.pipelineState =
        QR_RASTERIZED_GEOMETRY_STATE_TEXCOORD_TRANSFORM | QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE;
    upload.blendFuncSrc = QR_BLEND_FACTOR_SRC_ALPHA;
    upload.blendFuncDst = QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    qrUploadRasterizedGeometry(instance, &upload, nullptr, nullptr);
}

void EditorSceneRuntime::UploadWorldOverlays(
    QrInstance instance, const EditorAssetSource &assets, const EditorCameraBasis &cam,
    float timeSeconds, const std::vector<const std::vector<EditorTexture> *> *extraTextureLists)
{
    if (!scene.overlaySurfaces.empty() || !overlayState.authoredDecals.empty())
    {
        if (authoredDecalMeshes.size() != overlayState.authoredDecals.size())
        {
            RebuildAuthoredDecalCache();
        }
        const EditorOverlaySceneUploadOptions options{
            &scene,      &materials,  &assets,
            &cam,        settings.truelight > 0.0f, settings.emissiveNee,
            timeSeconds, extraTextureLists, &overlayState,
            &authoredDecalMeshes, BaseOverlaySurfaceCount(),
        };
        UploadEditorOverlaySurfaces(instance, options, overlayCache);
    }
    if (!m_forceRasterizedBatches.empty())
    {
        UploadForceRasterizedSurfaces(instance);
    }
}

void EditorSceneRuntime::AdvanceCelestialClock(float deltaSeconds)
{
    if (settings.skyType == QR_SKY_TYPE_PROCEDURAL && settings.timeOfDayEnable &&
        settings.timeOfDaySpeed > 0.0f)
    {
        celestialClockSeconds += double(deltaSeconds);
    }
}

void EditorSceneRuntime::UploadSun(QrInstance instance, const EditorRuntimeLogFn &log) const
{
    if (instance == nullptr)
    {
        return;
    }

    QrDirectionalLightUploadInfo info = {};
    if (!BuildCelestialDirectionalLight(settings, sun, celestialClockSeconds, info))
    {
        return;
    }

    const QrResult result = qrUploadDirectionalLight(instance, &info);
    if (result != QR_SUCCESS)
    {
        EmitLog(log, "sun: " + std::string(qrGetResultDescription(result)));
    }
}

QrResult EditorSceneRuntime::UploadSingleLight(QrInstance instance, const EditorLight &light,
                                               uint64_t uniqueID, float styleScale)
{
    const float px = light.position[0] + (light.hasOffset ? light.offset[0] : 0.0f);
    const float py = light.position[1] + (light.hasOffset ? light.offset[1] : 0.0f);
    const float pz = light.position[2] + (light.hasOffset ? light.offset[2] : 0.0f);
    const bool isSpot = light.spot && (light.direction[0] * light.direction[0] +
                                       light.direction[1] * light.direction[1] +
                                       light.direction[2] * light.direction[2]) > 0.0f;

    if (isSpot)
    {
        QrSpotLightUploadInfo info = {};
        info.uniqueID = uniqueID;
        info.color = { light.color[0] * styleScale, light.color[1] * styleScale,
                       light.color[2] * styleScale };
        info.position = { px, py, pz };
        info.direction = { light.direction[0], light.direction[1], light.direction[2] };
        info.radius = light.radius;
        info.angleInner = light.angleInner * (kRuntimePi / 180.0f);
        info.angleOuter = light.angleOuter * (kRuntimePi / 180.0f);
        info.lightShafts = light.lightShafts ? 1 : 0;
        info.lightShaftsPower = std::max(0.0f, light.lightShaftsPower);
        info.lightShaftsDistance = std::max(0.0f, light.lightShaftsDistance);
        info.lightShaftsFalloff = std::max(0.01f, light.lightShaftsFalloff);
        EditorMetersSpotLight(info);
        return qrUploadSpotLight(instance, &info);
    }

    QrSphericalLightUploadInfo info = {};
    info.uniqueID = uniqueID;
    info.color = { light.color[0] * styleScale, light.color[1] * styleScale,
                   light.color[2] * styleScale };
    info.position = { px, py, pz };
    info.radius = light.radius;
    info.lightShafts = light.lightShafts ? 1 : 0;
    info.lightShaftsPower = std::max(0.0f, light.lightShaftsPower);
    info.lightShaftsDistance = std::max(0.0f, light.lightShaftsDistance);
    info.lightShaftsFalloff = std::max(0.01f, light.lightShaftsFalloff);
    EditorMetersSphericalLight(info);
    return qrUploadSphericalLight(instance, &info);
}

namespace
{

struct LightListUploadCtx
{
    QrInstance instance = nullptr;
    double timeSeconds = 0.0;
    bool animateLightStyles = false;
    float globalScale = 1.0f;
    bool skipDynamic = false;
    EditorRuntimeLogFn log;
};

template <typename IdFn>
QrResult UploadEditorLightList(const LightListUploadCtx &ctx,
                               const std::vector<EditorLight> &lights, IdFn makeId)
{
    QrResult lastResult = QR_SUCCESS;
    for (size_t index = 0; index < lights.size(); index++)
    {
        const EditorLight &light = lights[index];
        if (!light.enabled || (ctx.skipDynamic && light.dynamicEntity))
        {
            continue;
        }
        const float style = (ctx.animateLightStyles && light.hasStyle && light.style > 0)
                                ? EvaluateEditorLightStyle(light.style, ctx.timeSeconds)
                                : 1.0f;
        lastResult = EditorSceneRuntime::UploadSingleLight(
            ctx.instance, light, makeId(index), style * ctx.globalScale);
        if (lastResult != QR_SUCCESS)
        {
            EmitLog(ctx.log, "lights: " + std::string(qrGetResultDescription(lastResult)));
            return lastResult;
        }
    }
    return lastResult;
}

} // namespace

QrResult EditorSceneRuntime::UploadLights(QrInstance instance, double timeSeconds,
                                          bool animateLightStyles,
                                          const EditorRuntimeLogFn &log,
                                          bool skipDynamicEntityLights) const
{
    if (instance == nullptr)
    {
        return QR_SUCCESS;
    }

    LightListUploadCtx ctx{ instance, timeSeconds, animateLightStyles,
                            ComputeEditorGlobalLightScale(settings), skipDynamicEntityLights, log };
    const QrResult sceneResult = UploadEditorLightList(ctx, scene.lights, &EditorLightUniqueID);
    if (sceneResult != QR_SUCCESS)
    {
        return sceneResult;
    }
    ctx.skipDynamic = false;
    const QrResult customResult =
        UploadEditorLightList(ctx, customLights, &EditorCustomLightUniqueID);
    if (customResult != QR_SUCCESS)
    {
        return customResult;
    }

    const QrResult fxLightResult = entityEffectsRuntime.SubmitLights(instance);
    if (fxLightResult != QR_SUCCESS)
    {
        EmitLog(log, "entity fx lights: " + std::string(qrGetResultDescription(fxLightResult)));
        return fxLightResult;
    }
    return QR_SUCCESS;
}

namespace
{

struct EmissiveAreaUploadSources
{
    const EditorScene &scene;
    const EditorMaterialTable &materials;
    const std::vector<EditorEmissiveLight> &emissiveLights;
    const EditorPreparedEmissiveBatch &prepared;
    const std::vector<EditorEmissiveLight> *extraDynamicLights = nullptr;
    float timeSeconds = 0.0f;
};

QrResult UploadPreparedDtalGroups(QrInstance instance, const EditorPreparedEmissiveBatch &prepared,
                                  const EditorRuntimeLogFn &log)
{
    if (prepared.groups.empty())
    {
        return QR_SUCCESS;
    }
    const QrDtalGroupUploadBatch batch{
        uint32_t(prepared.groups.size()),
        prepared.groups.data(),
        uint32_t(prepared.members.size()),
        prepared.members.data(),
    };
    const QrResult result = qrUploadDtalGroups(instance, &batch);
    if (result != QR_SUCCESS)
    {
        EmitLog(log, "dtal groups: " + std::string(qrGetResultDescription(result)));
    }
    return result;
}

QrResult UploadEmissiveAreaLights(QrInstance instance, const EmissiveAreaUploadSources &src,
                                  std::vector<QrTexturedAreaLightUploadInfo> &scratch)
{
    const size_t extraCount =
        src.extraDynamicLights != nullptr ? src.extraDynamicLights->size() : 0u;
    if (src.prepared.animatedIndices.empty() && extraCount == 0u)
    {
        return src.prepared.singletons.empty()
                   ? QR_SUCCESS
                   : qrUploadTexturedAreaLights(instance, src.prepared.singletons.data(),
                                                uint32_t(src.prepared.singletons.size()));
    }

    scratch.clear();
    scratch.reserve(src.prepared.singletons.size() + src.prepared.animatedIndices.size() +
                    extraCount);
    scratch.insert(scratch.end(), src.prepared.singletons.begin(), src.prepared.singletons.end());
    for (size_t idx : src.prepared.animatedIndices)
    {
        const EditorEmissiveLight &entry = src.emissiveLights[idx];
        QrTexturedAreaLightUploadInfo info = entry.info;
        ApplyEditorSurfaceAnimatedTcModsToAreaLight(src.scene, src.materials, entry.surfaceIndex,
                                                    src.timeSeconds, info);
        EditorMetersAreaLight(info);
        scratch.push_back(info);
    }
    if (src.extraDynamicLights != nullptr)
    {
        for (const EditorEmissiveLight &dyn : *src.extraDynamicLights)
        {
            QrTexturedAreaLightUploadInfo info = dyn.info;
            EditorMetersAreaLight(info);
            scratch.push_back(info);
        }
    }
    return scratch.empty()
               ? QR_SUCCESS
               : qrUploadTexturedAreaLights(instance, scratch.data(), uint32_t(scratch.size()));
}

} // namespace

QrResult EditorSceneRuntime::UploadEmissiveLights(
    QrInstance instance, float timeSeconds,
    const std::vector<EditorEmissiveLight> *extraDynamicLights,
    const EditorRuntimeLogFn &log) const
{
    const size_t extraCount = extraDynamicLights != nullptr ? extraDynamicLights->size() : 0u;
    if (instance == nullptr || (emissiveLights.empty() && extraCount == 0u))
    {
        return QR_SUCCESS;
    }

    const int32_t maxGroups = std::max<int32_t>(0, settings.dtalMaxGroups);
    if (!m_preparedEmissiveCacheValid || m_preparedEmissiveCache.maxGroups != maxGroups)
    {
        BuildPreparedEditorEmissiveBatch(scene, materials, emissiveLights, maxGroups,
                                         m_preparedEmissiveCache);
        m_preparedEmissiveCacheValid = true;
    }

    const QrResult groupResult =
        UploadPreparedDtalGroups(instance, m_preparedEmissiveCache, log);
    if (groupResult != QR_SUCCESS)
    {
        return groupResult;
    }

    const EmissiveAreaUploadSources areaSources{
        scene, materials, emissiveLights, m_preparedEmissiveCache, extraDynamicLights, timeSeconds,
    };
    const QrResult result =
        UploadEmissiveAreaLights(instance, areaSources, m_emissiveUploadScratch);
    if (result != QR_SUCCESS)
    {
        EmitLog(log, "area lights: " + std::string(qrGetResultDescription(result)));
    }
    return result;
}

namespace
{

struct HeatHazeBoundsCluster
{
    float minPos[3] = {};
    float maxPos[3] = {};
    uint32_t aliasInstanceId = 0;
};

void ExpandBoundsPoint(const float p[3], float minPos[3], float maxPos[3], bool &hasBounds)
{
    for (int axis = 0; axis < 3; axis++)
    {
        if (!hasBounds)
        {
            minPos[axis] = p[axis];
            maxPos[axis] = p[axis];
        }
        else
        {
            minPos[axis] = std::min(minPos[axis], p[axis]);
            maxPos[axis] = std::max(maxPos[axis], p[axis]);
        }
    }
    hasBounds = true;
}

bool BoundsOverlapWithGap(const HeatHazeBoundsCluster &a, const float minB[3],
                          const float maxB[3], float gap)
{
    return a.maxPos[0] + gap >= minB[0] && a.minPos[0] - gap <= maxB[0] &&
           a.maxPos[1] + gap >= minB[1] && a.minPos[1] - gap <= maxB[1] &&
           a.maxPos[2] + gap >= minB[2] && a.minPos[2] - gap <= maxB[2];
}

void MergeBoundsCluster(HeatHazeBoundsCluster &dst, const float minB[3], const float maxB[3])
{
    for (int axis = 0; axis < 3; axis++)
    {
        dst.minPos[axis] = std::min(dst.minPos[axis], minB[axis]);
        dst.maxPos[axis] = std::max(dst.maxPos[axis], maxB[axis]);
    }
}

void CollectSurfaceHeatHazeClusters(const EditorSurface &surface,
                                    std::vector<HeatHazeBoundsCluster> &clusters)
{
    constexpr float kClusterGapUnits = 48.0f;
    if (surface.faces.empty())
    {
        HeatHazeBoundsCluster box;
        bool hasBounds = false;
        for (const QrVertex &v : surface.vertices)
        {
            ExpandBoundsPoint(v.position, box.minPos, box.maxPos, hasBounds);
        }
        if (hasBounds)
        {
            clusters.push_back(box);
        }
        return;
    }

    for (const EditorSurfaceFace &face : surface.faces)
    {
        float fMin[3] = {};
        float fMax[3] = {};
        bool hasBounds = false;
        for (const QrFloat3D &p : face.positions)
        {
            ExpandBoundsPoint(p.data, fMin, fMax, hasBounds);
        }
        if (!hasBounds)
        {
            continue;
        }
        bool merged = false;
        for (HeatHazeBoundsCluster &cluster : clusters)
        {
            const bool sameAlias = face.aliasInstanceId != 0 &&
                                   cluster.aliasInstanceId == face.aliasInstanceId;
            const bool nearbyWorld = face.aliasInstanceId == 0 && cluster.aliasInstanceId == 0 &&
                                     BoundsOverlapWithGap(cluster, fMin, fMax, kClusterGapUnits);
            if (sameAlias || nearbyWorld)
            {
                MergeBoundsCluster(cluster, fMin, fMax);
                merged = true;
                break;
            }
        }
        if (!merged)
        {
            HeatHazeBoundsCluster next;
            std::copy_n(fMin, 3, next.minPos);
            std::copy_n(fMax, 3, next.maxPos);
            next.aliasInstanceId = face.aliasInstanceId;
            clusters.push_back(next);
        }
    }
}

QrDistortionPrimitive MakeHeatHazePrimitiveFromLight(const EditorLight &light, uint32_t seedIndex)
{
    QrDistortionPrimitive prim = {};
    prim.type = QR_DISTORTION_TYPE_HEAT_HAZE;
    prim.position = {
        light.position[0] + (light.hasOffset ? light.offset[0] : 0.0f),
        light.position[1] + (light.hasOffset ? light.offset[1] : 0.0f),
        light.position[2] + (light.hasOffset ? light.offset[2] : 0.0f),
    };
    EditorMetersPoint(prim.position);
    prim.axis = { 0.0f, 0.0f, 0.0f };
    prim.radius = std::max(0.05f, light.heatHazeRadius);
    prim.height = std::max(0.05f, light.heatHazeHeight);
    prim.strength = std::max(0.0f, light.heatHazeStrength);
    prim.frequency = 1.0f;
    prim.speed = 1.0f;
    prim.dispersion = 0.25f;
    prim.rimHighlight = 0.0f;
    prim.fade = 1.0f;
    prim.seed = float(seedIndex) * 0.73f;
    return prim;
}

QrDistortionPrimitive MakeHeatHazePrimitiveFromBounds(const HeatHazeBoundsCluster &box,
                                                      const EditorMaterialParams &params,
                                                      uint32_t seedIndex)
{
    QrDistortionPrimitive prim = {};
    prim.type = QR_DISTORTION_TYPE_HEAT_HAZE;
    prim.position = {
        0.5f * (box.minPos[0] + box.maxPos[0]),
        0.5f * (box.minPos[1] + box.maxPos[1]),
        0.5f * (box.minPos[2] + box.maxPos[2]),
    };
    EditorMetersPoint(prim.position);
    prim.axis = { 0.0f, 0.0f, 0.0f };
    const float dx = box.maxPos[0] - box.minPos[0];
    const float dy = box.maxPos[1] - box.minPos[1];
    const float autoRadius = std::clamp(EditorMetersLength(0.5f * std::hypot(dx, dy)), 0.30f, 8.0f);
    prim.radius = params.heatHazeRadius > 0.0f ? std::max(0.05f, params.heatHazeRadius) : autoRadius;
    prim.height = std::max(0.05f, params.heatHazeHeight);
    prim.strength = std::max(0.0f, params.heatHazeStrength);
    prim.frequency = 1.0f;
    prim.speed = 1.0f;
    prim.dispersion = 0.25f;
    prim.rimHighlight = 0.0f;
    prim.fade = 1.0f;
    prim.seed = float(seedIndex) * 0.61f;
    return prim;
}

void AppendLightHeatHazePrimitives(const std::vector<EditorLight> &lights, uint32_t &seedCounter,
                                   std::vector<QrDistortionPrimitive> &out)
{
    for (const EditorLight &light : lights)
    {
        if (light.enabled && light.heatHaze && light.heatHazeStrength > 0.0f)
        {
            out.push_back(MakeHeatHazePrimitiveFromLight(light, seedCounter++));
        }
    }
}

void HashMixU64(uint64_t &hash, uint64_t value)
{
    hash ^= value;
    hash *= 1099511628211ull;
}

uint64_t ComputeHeatHazeMaterialsHash(const EditorMaterialTable &materials)
{
    uint64_t hash = 14695981039346656037ull;
    const size_t count = materials.Count();
    HashMixU64(hash, uint64_t(count));
    for (size_t i = 0; i < count; i++)
    {
        const EditorMaterialParams &params = materials.At(i);
        const uint64_t flags = (params.enabled ? 1ull : 0ull) | (params.heatHaze ? 2ull : 0ull);
        HashMixU64(hash, flags);
        if (params.enabled && params.heatHaze && params.heatHazeStrength > 0.0f)
        {
            HashMixU64(hash, uint64_t(i));
            HashMixU64(hash, uint64_t(std::bit_cast<uint32_t>(params.heatHazeStrength)));
            HashMixU64(hash, uint64_t(std::bit_cast<uint32_t>(params.heatHazeRadius)));
            HashMixU64(hash, uint64_t(std::bit_cast<uint32_t>(params.heatHazeHeight)));
        }
    }
    return hash;
}

} // namespace

void EditorSceneRuntime::InvalidateHeatHazeCache() const
{
    m_cachedHeatHazePrimitives.clear();
    m_heatHazeCachedSurfacesData = nullptr;
    m_heatHazeCachedSurfacesSize = 0;
    m_heatHazeMaterialsHash = 0;
    m_heatHazeCacheValid = false;
}

void EditorSceneRuntime::RebuildHeatHazeCache() const
{
    m_cachedHeatHazePrimitives.clear();
    m_heatHazeCachedSurfacesData = scene.surfaces.data();
    m_heatHazeCachedSurfacesSize = scene.surfaces.size();
    m_heatHazeMaterialsHash = ComputeHeatHazeMaterialsHash(materials);
    m_heatHazeCacheValid = true;

    bool anyMaterialHeatHaze = false;
    for (size_t i = 0; i < materials.Count(); i++)
    {
        const EditorMaterialParams &params = materials.At(i);
        if (params.enabled && params.heatHaze && params.heatHazeStrength > 0.0f)
        {
            anyMaterialHeatHaze = true;
            break;
        }
    }
    if (!anyMaterialHeatHaze)
    {
        return;
    }

    std::vector<HeatHazeBoundsCluster> clusters;
    for (const EditorSurface &surface : scene.surfaces)
    {
        if (surface.kind == EditorSurfaceKind::Sky)
        {
            continue;
        }
        const EditorMaterialParams &params = materials.For(surface);
        if (!params.enabled || !params.heatHaze || !(params.heatHazeStrength > 0.0f))
        {
            continue;
        }
        clusters.clear();
        CollectSurfaceHeatHazeClusters(surface, clusters);
        for (const HeatHazeBoundsCluster &box : clusters)
        {
            m_cachedHeatHazePrimitives.push_back(MakeHeatHazePrimitiveFromBounds(box, params, 0u));
        }
    }
}

QrResult EditorSceneRuntime::UploadDistortions(
    QrInstance instance, const std::vector<QrDistortionPrimitive> *extraPrimitives) const
{
    if (instance == nullptr)
    {
        return QR_SUCCESS;
    }

    const uint64_t matHash = ComputeHeatHazeMaterialsHash(materials);
    if (!m_heatHazeCacheValid || m_heatHazeCachedSurfacesData != scene.surfaces.data() ||
        m_heatHazeCachedSurfacesSize != scene.surfaces.size() || m_heatHazeMaterialsHash != matHash)
    {
        RebuildHeatHazeCache();
    }

    m_distortionScratch.clear();
    uint32_t seedCounter = 1u;
    AppendLightHeatHazePrimitives(scene.lights, seedCounter, m_distortionScratch);
    AppendLightHeatHazePrimitives(customLights, seedCounter, m_distortionScratch);

    for (const EditorLevelEffect &effect : levelEffects)
    {
        if (qray::fx::LevelEffectHasDistortion(effect))
        {
            m_distortionScratch.push_back(MakeDistortionPrimitiveFromEffect(effect, seedCounter++));
        }
    }

    for (QrDistortionPrimitive prim : m_cachedHeatHazePrimitives)
    {
        prim.seed = float(seedCounter++) * 0.61f;
        m_distortionScratch.push_back(prim);
    }

    if (extraPrimitives != nullptr && !extraPrimitives->empty())
    {
        m_distortionScratch.insert(m_distortionScratch.end(), extraPrimitives->begin(),
                                   extraPrimitives->end());
    }
    entityEffectsRuntime.CollectDistortions(m_distortionScratch);
    if (m_distortionScratch.empty())
    {
        return QR_SUCCESS;
    }
    return qrUploadDistortions(instance, uint32_t(m_distortionScratch.size()),
                               m_distortionScratch.data());
}

void EditorSceneRuntime::PopulateDrawFrame(QrInstance instance, const float viewerPos[3],
                                           uint32_t clientWidth, uint32_t clientHeight,
                                           EditorFrameParams &outFrameParams,
                                           QrDrawFrameInfo &ioDraw) const
{
    if (instance != nullptr)
    {
        const QrHdrDisplayInfo hdrInfo = {
            static_cast<QrHdrDisplayMode>(std::clamp(settings.hdrDisplayMode, 0, 3)),
            settings.hdrPeakNits,
            settings.hdrPaperWhiteNits
        };
        qrSetHdrDisplay(instance, &hdrInfo);
        SyncEditorSubdivisionParams(instance, settings);
    }

    float toSun[3] = {};
    float toMoon[3] = {};
    float celestialRotRad = 0.0f;
    ComputeEditorCelestialFrame(settings, sun, celestialClockSeconds, toSun, toMoon,
                                celestialRotRad);
    const float activeSunIntensity = ResolveEditorSunIntensity(settings, sun);
    BuildEditorFrameParams(settings, toSun, toMoon, celestialRotRad, activeSunIntensity, viewerPos,
                           scene.hasSkyFlatColor ? scene.skyFlatColor : nullptr, outFrameParams);
    outFrameParams.reflectRefract.typeOfMediaAroundCamera =
        ResolveEditorViewerMedia(resolvedMediumVolumes, viewerPos);
    uint32_t lvCount = 0u;
    for (const EditorLocalLightVolume &lv : localLightVolumes)
    {
        if (!lv.enabled || lvCount >= QR_LIGHT_VOLUME_MAX_LOCAL)
        {
            continue;
        }
        QrLightVolumeLocal &dst = outFrameParams.illumination.lightVolumeLocal[lvCount++];
        std::copy_n(lv.origin, 3, dst.origin.data);
        std::copy_n(lv.halfExtents, 3, dst.halfExtents.data);
        dst.bounds = 2.0f * std::max({ lv.halfExtents[0], lv.halfExtents[1], lv.halfExtents[2] });
    }
    outFrameParams.illumination.lightVolumeLocalCount = lvCount;
    for (int32_t i = 1; i < kEditorStyleCount; i++)
    {
        outFrameParams.textures.lightStyleScales[i] = EvaluateEditorLightStyle(i, ioDraw.currentTime);
    }
    ApplyEditorResolutionParams(instance, settings, clientWidth, clientHeight,
                                outFrameParams.resolution);

    outFrameParams.postEffects.pBloom = &outFrameParams.bloomEffect;
    outFrameParams.postEffects.pChromaticAberration = &outFrameParams.chromaticAberration;
    outFrameParams.postEffects.pVignette = &outFrameParams.vignette;
    outFrameParams.postEffects.pFilmGrain = &outFrameParams.filmGrain;
    outFrameParams.postEffects.pSharpen = &outFrameParams.sharpen;
    outFrameParams.postEffects.pColorGrading = &outFrameParams.colorGrading;
    outFrameParams.postEffects.pDistortion = &outFrameParams.distortion;
    outFrameParams.postEffects.pMotionBlur = &outFrameParams.motionBlur;
    outFrameParams.postEffects.pWaterDrops = &outFrameParams.waterDrops;
    outFrameParams.postEffects.pUnderwater = &outFrameParams.underwater;

    ioDraw.pSkyParams = &outFrameParams.sky;
    ioDraw.pTonemappingParams = &outFrameParams.tonemap;
    ioDraw.pVolumetricParams = &outFrameParams.volume;
    ioDraw.pLevelFogParams = &outFrameParams.fog;
    ioDraw.pReflectRefractParams = &outFrameParams.reflectRefract;
    ioDraw.pTexturesParams = &outFrameParams.textures;
    ioDraw.pBloomParams = &outFrameParams.bloom;
    ioDraw.pIlluminationParams = &outFrameParams.illumination;
    ioDraw.forceAntiFirefly = outFrameParams.antifirefly;
    if (outFrameParams.disableEyeAdaptation != 0)
    {
        ioDraw.disableEyeAdaptation = 1;
    }
    ioDraw.pRenderResolutionParams = &outFrameParams.resolution;
    ioDraw.postEffectParams = outFrameParams.postEffects;
}

void EditorSceneRuntime::DestroyPoolMaterials(QrInstance instance)
{
    if (instance != nullptr)
    {
        for (QrMaterial &material : textureMaterials)
        {
            if (material != QR_NO_MATERIAL)
            {
                qrDestroyMaterial(instance, material);
                material = QR_NO_MATERIAL;
            }
        }
    }
    textureMaterials.clear();
    textureEmissions.clear();
    textureIndexByName.clear();
    missingExternalTextures.clear();
    m_registeredLevelEntityModels.clear();
    ClearDynamicMaterialCache();
    while (!scene.textures.empty() && scene.textures.back().isExternal)
    {
        scene.textures.pop_back();
    }
    overlayCache.InvalidateSceneTextureIndex();
}

void EditorSceneRuntime::DestroySkyMaterials(QrInstance instance)
{
    hasSkybox = false;
    for (int i = 0; i < 6; i++)
    {
        if (instance != nullptr && skyboxMaterials[i] != QR_NO_MATERIAL)
        {
            qrDestroyMaterial(instance, skyboxMaterials[i]);
        }
        skyboxMaterials[i] = QR_NO_MATERIAL;
        skyboxWidths[i] = 0u;
        skyboxHeights[i] = 0u;
    }
    if (instance != nullptr)
    {
        if (skySolidMaterial != QR_NO_MATERIAL)
        {
            qrDestroyMaterial(instance, skySolidMaterial);
        }
        if (skyAlphaMaterial != QR_NO_MATERIAL)
        {
            qrDestroyMaterial(instance, skyAlphaMaterial);
        }
    }
    skySolidMaterial = QR_NO_MATERIAL;
    skyAlphaMaterial = QR_NO_MATERIAL;
}

void EditorSceneRuntime::DestroyOverlayMaterials(QrInstance instance)
{
    overlayCache.Destroy(instance);
}

namespace
{

QrVectorField ResolveSceneVectorFieldHandle(
    QrInstance instance,
    const EditorAssetSource &assets,
    const EditorVectorFieldDef &vf,
    std::unordered_map<std::string, QrVectorField> &cache,
    const EditorRuntimeLogFn &log)
{
    if (vf.fgaPath.empty())
    {
        return QR_EMPTY_VECTOR_FIELD;
    }

    const auto cachedIt = cache.find(vf.fgaPath);
    if (cachedIt != cache.end())
    {
        return cachedIt->second;
    }

    EditorFgaGrid grid;
    std::string error;
    if (!LoadEditorFgaFile(vf.fgaPath, &assets, grid, error))
    {
        EmitLog(log, "particles: " + error);
        return QR_EMPTY_VECTOR_FIELD;
    }

    EditorMetersFgaVectors(grid.vectorsXYZ);
    const QrVectorFieldCreateInfo ci = {
        grid.width,
        grid.height,
        grid.depth,
        grid.vectorsXYZ.data(),
    };
    QrVectorField handle = QR_EMPTY_VECTOR_FIELD;
    if (qrCreateVectorField(instance, &ci, &handle) != QR_SUCCESS ||
        handle == QR_EMPTY_VECTOR_FIELD)
    {
        EmitLog(log, "particles: failed to upload FGA vector field: " + vf.fgaPath);
        return QR_EMPTY_VECTOR_FIELD;
    }

    cache[vf.fgaPath] = handle;
    return handle;
}

void UploadSceneVectorFieldVolumes(QrInstance instance,
                                   const EditorAssetSource &assets,
                                   const std::vector<EditorVectorFieldDef> &vectorFields,
                                   std::unordered_map<std::string, QrVectorField> &cache,
                                   const std::vector<QrVectorFieldVolume> *extraMeterVolumes,
                                   const EditorRuntimeLogFn &log)
{
    std::vector<QrVectorFieldVolume> gpuVolumes;
    const size_t extraCount = extraMeterVolumes ? extraMeterVolumes->size() : 0;
    gpuVolumes.reserve(
        std::min<size_t>(vectorFields.size() + extraCount, QR_MAX_VECTOR_FIELD_VOLUMES));
    for (const EditorVectorFieldDef &vf : vectorFields)
    {
        if (!vf.enabled || gpuVolumes.size() >= QR_MAX_VECTOR_FIELD_VOLUMES)
        {
            continue;
        }

        QrVectorField handle = QR_EMPTY_VECTOR_FIELD;
        if (vf.kind == QR_VECTOR_FIELD_KIND_LUT_3D)
        {
            handle = ResolveSceneVectorFieldHandle(instance, assets, vf, cache, log);
            if (handle == QR_EMPTY_VECTOR_FIELD)
            {
                continue;
            }
        }

        QrVectorFieldVolume vol = BuildEditorVectorFieldVolumeQuakeUnits(vf, handle);
        EditorMetersVectorFieldVolume(vol);
        gpuVolumes.push_back(vol);
    }
    if (extraMeterVolumes)
    {
        for (const QrVectorFieldVolume &vol : *extraMeterVolumes)
        {
            if (gpuVolumes.size() >= QR_MAX_VECTOR_FIELD_VOLUMES)
            {
                break;
            }
            gpuVolumes.push_back(vol);
        }
    }
    qrSetVectorFieldVolumes(instance, static_cast<uint32_t>(gpuVolumes.size()),
                            gpuVolumes.empty() ? nullptr : gpuVolumes.data());
}

struct MediumLeafInfo
{
    int32_t leaf = -1;
    int32_t tag = 0;
    float minU[3] = {};
    float maxU[3] = {};
};

struct MediumSurfaceSample
{
    float centroid[3] = {};
    float normal[3] = {};
    float minU[3] = {};
    float maxU[3] = {};
};

struct TaggedMediumBox
{
    std::string materialName;
    const EditorMaterialParams *params = nullptr;
    bool surfaceIsOpaque = true;
    float minU[3] = {};
    float maxU[3] = {};
};

struct MediumLeafCache
{
    bool hasIdentity = false;
    std::vector<MediumLeafInfo> leaves;
    std::vector<int32_t> leafToIdx;
    std::vector<bool> claimed;
};

bool EqualsIgnoreCaseRuntime(std::string_view a, std::string_view b)
{
    if (a.size() != b.size())
    {
        return false;
    }
    for (size_t i = 0; i < a.size(); i++)
    {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i])))
        {
            return false;
        }
    }
    return true;
}

bool HasIdentityLiquidLeafBounds(const EditorScene &scene)
{
    const EditorWorldClusters &wc = scene.worldClusters;
    return !scene.nodes.empty() && wc.numLeafs > 1u &&
           wc.leafCluster.size() == size_t(wc.numLeafs) &&
           wc.mins.size() == size_t(wc.numLeafs) + 1u &&
           wc.maxs.size() == wc.mins.size() &&
           wc.flags.size() == wc.mins.size();
}

bool IsValidIdentityLiquidLeaf(const EditorScene &scene, int32_t leaf, MediumLeafInfo &outInfo)
{
    const EditorWorldClusters &wc = scene.worldClusters;
    if (leaf <= 0 || uint32_t(leaf) >= wc.numLeafs ||
        wc.leafCluster[size_t(leaf)] != uint32_t(leaf) ||
        (wc.flags[size_t(leaf)] & QR_WORLD_CLUSTER_LIQUID_BIT) == 0u)
    {
        return false;
    }
    const QrFloat3D &mn = wc.mins[size_t(leaf)];
    const QrFloat3D &mx = wc.maxs[size_t(leaf)];
    for (int axis = 0; axis < 3; axis++)
    {
        if (mx.data[axis] - mn.data[axis] < 1.0f)
        {
            return false;
        }
        outInfo.minU[axis] = mn.data[axis];
        outInfo.maxU[axis] = mx.data[axis];
    }
    outInfo.leaf = leaf;
    outInfo.tag = size_t(leaf) < wc.contents.size() ? wc.contents[size_t(leaf)] : 0;
    return true;
}

MediumLeafCache CollectAllLiquidLeaves(const EditorScene &scene)
{
    MediumLeafCache cache;
    cache.hasIdentity = HasIdentityLiquidLeafBounds(scene);
    if (!cache.hasIdentity)
    {
        return cache;
    }

    const uint32_t numLeafs = scene.worldClusters.numLeafs;
    cache.leafToIdx.assign(numLeafs, -1);
    for (uint32_t leaf = 1u; leaf < numLeafs; leaf++)
    {
        MediumLeafInfo info;
        if (IsValidIdentityLiquidLeaf(scene, int32_t(leaf), info))
        {
            cache.leafToIdx[leaf] = int32_t(cache.leaves.size());
            cache.leaves.push_back(info);
        }
    }
    cache.claimed.assign(cache.leaves.size(), false);
    return cache;
}

bool TryProbeLeafAlongDir(const EditorScene &scene, const float centroid[3], const float dir[3],
                          const std::vector<int32_t> &leafToIdx, int32_t &outIdx)
{
    static constexpr float kOffsets[3] = { 2.0f, 8.0f, 20.0f };
    if (dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2] < 1e-6f)
    {
        return false;
    }
    for (float ofs : kOffsets)
    {
        const float pt[3] = {
            centroid[0] + dir[0] * ofs,
            centroid[1] + dir[1] * ofs,
            centroid[2] + dir[2] * ofs,
        };
        const int32_t leaf = FindEditorSceneLeafAtPoint(scene, pt);
        if (leaf > 0 && size_t(leaf) < leafToIdx.size() && leafToIdx[size_t(leaf)] >= 0)
        {
            outIdx = leafToIdx[size_t(leaf)];
            return true;
        }
    }
    return false;
}

int32_t ProbeFaceLiquidLeaf(const EditorScene &scene, const MediumSurfaceSample &sample,
                            const MediumLeafCache &cache)
{
    if (!cache.hasIdentity)
    {
        return -1;
    }
    const float dirs[3][3] = {
        { -sample.normal[0], -sample.normal[1], -sample.normal[2] },
        { 0.0f, 0.0f, -1.0f },
        { sample.normal[0], sample.normal[1], sample.normal[2] },
    };
    int32_t idx = -1;
    for (const auto &dir : dirs)
    {
        if (TryProbeLeafAlongDir(scene, sample.centroid, dir, cache.leafToIdx, idx))
        {
            return idx;
        }
    }
    return -1;
}

bool BoxesShareFaceOrOverlap(const float aMin[3], const float aMax[3],
                             const float bMin[3], const float bMax[3])
{
    int32_t overlapAxes = 0;
    for (int axis = 0; axis < 3; axis++)
    {
        const float lo = std::max(aMin[axis], bMin[axis]);
        const float hi = std::min(aMax[axis], bMax[axis]);
        if (hi + 2.0f < lo)
        {
            return false;
        }
        if (hi - lo >= 1.0f)
        {
            overlapAxes++;
        }
    }
    return overlapAxes >= 2;
}

void FloodFillLiquidLeaves(const std::vector<int32_t> &seedIndices, MediumLeafCache &cache,
                           const std::string &materialName, const EditorMaterialParams &params,
                           bool surfaceIsOpaque, std::vector<TaggedMediumBox> &outBoxes)
{
    std::vector<int32_t> queue;
    for (int32_t seed : seedIndices)
    {
        if (seed >= 0 && size_t(seed) < cache.claimed.size() && !cache.claimed[size_t(seed)])
        {
            cache.claimed[size_t(seed)] = true;
            queue.push_back(seed);
        }
    }

    for (size_t q = 0; q < queue.size(); q++)
    {
        const MediumLeafInfo &cur = cache.leaves[size_t(queue[q])];
        TaggedMediumBox box;
        box.materialName = materialName;
        box.params = &params;
        box.surfaceIsOpaque = surfaceIsOpaque;
        std::copy_n(cur.minU, 3, box.minU);
        std::copy_n(cur.maxU, 3, box.maxU);
        outBoxes.push_back(std::move(box));

        for (size_t next = 0; next < cache.leaves.size(); next++)
        {
            if (cache.claimed[next] || cache.leaves[next].tag != cur.tag)
            {
                continue;
            }
            if (BoxesShareFaceOrOverlap(cur.minU, cur.maxU, cache.leaves[next].minU,
                                        cache.leaves[next].maxU))
            {
                cache.claimed[next] = true;
                queue.push_back(int32_t(next));
            }
        }
    }
}

void ComputePolygonSample(const float *const *pts, size_t count, const float hintNormal[3],
                          MediumSurfaceSample &outSample)
{
    for (int axis = 0; axis < 3; axis++)
    {
        outSample.minU[axis] = pts[0][axis];
        outSample.maxU[axis] = pts[0][axis];
        outSample.centroid[axis] = 0.0f;
    }
    for (size_t i = 0; i < count; i++)
    {
        for (int axis = 0; axis < 3; axis++)
        {
            outSample.minU[axis] = std::min(outSample.minU[axis], pts[i][axis]);
            outSample.maxU[axis] = std::max(outSample.maxU[axis], pts[i][axis]);
            outSample.centroid[axis] += pts[i][axis];
        }
    }
    const float invCount = 1.0f / float(count);
    for (int axis = 0; axis < 3; axis++)
    {
        outSample.centroid[axis] *= invCount;
        outSample.normal[axis] = hintNormal[axis];
    }
    const float nLenSq = outSample.normal[0] * outSample.normal[0] +
                         outSample.normal[1] * outSample.normal[1] +
                         outSample.normal[2] * outSample.normal[2];
    if (nLenSq < 1e-6f && count >= 3u)
    {
        const float e1[3] = { pts[1][0] - pts[0][0], pts[1][1] - pts[0][1], pts[1][2] - pts[0][2] };
        const float e2[3] = { pts[2][0] - pts[0][0], pts[2][1] - pts[0][1], pts[2][2] - pts[0][2] };
        outSample.normal[0] = e1[1] * e2[2] - e1[2] * e2[1];
        outSample.normal[1] = e1[2] * e2[0] - e1[0] * e2[2];
        outSample.normal[2] = e1[0] * e2[1] - e1[1] * e2[0];
        const float len = std::sqrt(outSample.normal[0] * outSample.normal[0] +
                                    outSample.normal[1] * outSample.normal[1] +
                                    outSample.normal[2] * outSample.normal[2]);
        if (len > 1e-5f)
        {
            outSample.normal[0] /= len;
            outSample.normal[1] /= len;
            outSample.normal[2] /= len;
        }
    }
}

void ExtractSurfaceFaceSamples(const EditorSurface &surface,
                               std::vector<MediumSurfaceSample> &outSamples)
{
    outSamples.clear();
    if (!surface.faces.empty())
    {
        std::vector<const float *> ptrs;
        for (const EditorSurfaceFace &face : surface.faces)
        {
            if (face.positions.size() < 3u)
            {
                continue;
            }
            ptrs.resize(face.positions.size());
            for (size_t i = 0; i < face.positions.size(); i++)
            {
                ptrs[i] = face.positions[i].data;
            }
            MediumSurfaceSample sample;
            ComputePolygonSample(ptrs.data(), ptrs.size(), face.normal, sample);
            outSamples.push_back(sample);
        }
        return;
    }

    const float zeroHint[3] = {};
    for (size_t i = 0; i + 2u < surface.indices.size(); i += 3u)
    {
        const uint32_t i0 = surface.indices[i];
        const uint32_t i1 = surface.indices[i + 1u];
        const uint32_t i2 = surface.indices[i + 2u];
        if (i0 >= surface.vertices.size() || i1 >= surface.vertices.size() ||
            i2 >= surface.vertices.size())
        {
            continue;
        }
        const float *triPtrs[3] = {
            surface.vertices[i0].position,
            surface.vertices[i1].position,
            surface.vertices[i2].position,
        };
        MediumSurfaceSample sample;
        ComputePolygonSample(triPtrs, 3u, zeroHint, sample);
        outSamples.push_back(sample);
    }
}

bool TryMergeCoplanarPair(const TaggedMediumBox &a, const TaggedMediumBox &b, TaggedMediumBox &out)
{
    if (!EqualsIgnoreCaseRuntime(a.materialName, b.materialName) ||
        a.surfaceIsOpaque != b.surfaceIsOpaque)
    {
        return false;
    }
    for (int mergeAxis = 0; mergeAxis < 3; mergeAxis++)
    {
        bool otherMatch = true;
        for (int axis = 0; axis < 3; axis++)
        {
            if (axis == mergeAxis)
            {
                continue;
            }
            if (std::fabs(a.minU[axis] - b.minU[axis]) > 1.0f ||
                std::fabs(a.maxU[axis] - b.maxU[axis]) > 1.0f)
            {
                otherMatch = false;
                break;
            }
        }
        if (!otherMatch)
        {
            continue;
        }
        const float gapLo = std::max(a.minU[mergeAxis], b.minU[mergeAxis]);
        const float gapHi = std::min(a.maxU[mergeAxis], b.maxU[mergeAxis]);
        if (gapLo <= gapHi + 1.0f)
        {
            out = a;
            for (int axis = 0; axis < 3; axis++)
            {
                out.minU[axis] = std::min(a.minU[axis], b.minU[axis]);
                out.maxU[axis] = std::max(a.maxU[axis], b.maxU[axis]);
            }
            return true;
        }
    }
    return false;
}

void MergeCoplanarBoxes(std::vector<TaggedMediumBox> &boxes)
{
    bool changed = true;
    while (changed)
    {
        changed = false;
        for (size_t i = 0; i < boxes.size(); i++)
        {
            for (size_t j = i + 1u; j < boxes.size();)
            {
                TaggedMediumBox merged;
                if (TryMergeCoplanarPair(boxes[i], boxes[j], merged))
                {
                    boxes[i] = std::move(merged);
                    boxes.erase(boxes.begin() + ptrdiff_t(j));
                    changed = true;
                }
                else
                {
                    j++;
                }
            }
        }
    }
}

bool HitDownwardTriangleZ(float px, float py, float maxZ,
                          const float v0[3], const float v1[3], const float v2[3],
                          float &outHitZ)
{
    const float d0 = (v1[0] - v0[0]) * (py - v0[1]) - (v1[1] - v0[1]) * (px - v0[0]);
    const float d1 = (v2[0] - v1[0]) * (py - v1[1]) - (v2[1] - v1[1]) * (px - v1[0]);
    const float d2 = (v0[0] - v2[0]) * (py - v2[1]) - (v0[1] - v2[1]) * (px - v2[0]);
    const float area = (v1[0] - v0[0]) * (v2[1] - v0[1]) - (v1[1] - v0[1]) * (v2[0] - v0[0]);
    if (std::fabs(area) <= 1e-6f)
    {
        return false;
    }
    const bool allPos = (d0 >= -1e-4f && d1 >= -1e-4f && d2 >= -1e-4f);
    const bool allNeg = (d0 <= 1e-4f && d1 <= 1e-4f && d2 <= 1e-4f);
    if (!allPos && !allNeg)
    {
        return false;
    }
    const float invArea = 1.0f / area;
    const float z = (d1 * v0[2] + d2 * v1[2] + d0 * v2[2]) * invArea;
    if (z >= maxZ)
    {
        return false;
    }
    outHitZ = z;
    return true;
}

bool RaycastSurfaceFloorZ(const EditorSurface &surface, float px, float py, float maxZ,
                          float &ioBestZ, bool &ioHasHit)
{
    bool updated = false;
    for (size_t i = 0; i + 2u < surface.indices.size(); i += 3u)
    {
        const uint32_t i0 = surface.indices[i];
        const uint32_t i1 = surface.indices[i + 1u];
        const uint32_t i2 = surface.indices[i + 2u];
        if (i0 >= surface.vertices.size() || i1 >= surface.vertices.size() ||
            i2 >= surface.vertices.size())
        {
            continue;
        }
        float z = 0.0f;
        if (HitDownwardTriangleZ(px, py, maxZ, surface.vertices[i0].position,
                                 surface.vertices[i1].position, surface.vertices[i2].position, z))
        {
            if (!ioHasHit || z > ioBestZ)
            {
                ioBestZ = z;
                ioHasHit = true;
                updated = true;
            }
        }
    }
    return updated;
}

struct FloorTriEntry
{
    uint32_t surfaceIndex = 0u;
    uint32_t indexOffset = 0u;
    float minX = 0.0f;
    float minY = 0.0f;
    float minZ = 0.0f;
    float maxX = 0.0f;
    float maxY = 0.0f;
    float maxZ = 0.0f;
    float centerX = 0.0f;
    float centerY = 0.0f;
};

struct FloorBvhNode
{
    float minX = 0.0f;
    float minY = 0.0f;
    float minZ = 0.0f;
    float maxX = 0.0f;
    float maxY = 0.0f;
    float maxZ = 0.0f;
    uint32_t first = 0u;
    uint32_t count = 0u;
    uint32_t left = 0u;
    uint32_t right = 0u;
};

void ComputeFloorTriRangeBounds(const std::vector<FloorTriEntry> &tris, uint32_t begin, uint32_t end,
                                FloorBvhNode &node)
{
    node.minX = node.minY = node.minZ = 1e30f;
    node.maxX = node.maxY = node.maxZ = -1e30f;
    for (uint32_t i = begin; i < end; i++)
    {
        const FloorTriEntry &e = tris[i];
        node.minX = std::min(node.minX, e.minX);
        node.minY = std::min(node.minY, e.minY);
        node.minZ = std::min(node.minZ, e.minZ);
        node.maxX = std::max(node.maxX, e.maxX);
        node.maxY = std::max(node.maxY, e.maxY);
        node.maxZ = std::max(node.maxZ, e.maxZ);
    }
}

uint32_t BuildFloorBvhRecursive(std::vector<FloorTriEntry> &tris,
                                std::vector<FloorBvhNode> &nodes, uint32_t begin, uint32_t end)
{
    const uint32_t nodeIdx = uint32_t(nodes.size());
    nodes.emplace_back();
    ComputeFloorTriRangeBounds(tris, begin, end, nodes[nodeIdx]);
    const uint32_t count = end - begin;
    if (count <= 8u)
    {
        nodes[nodeIdx].first = begin;
        nodes[nodeIdx].count = count;
        return nodeIdx;
    }

    const bool splitX = (nodes[nodeIdx].maxX - nodes[nodeIdx].minX) >=
                        (nodes[nodeIdx].maxY - nodes[nodeIdx].minY);
    const uint32_t mid = begin + count / 2u;
    std::nth_element(
        tris.begin() + ptrdiff_t(begin), tris.begin() + ptrdiff_t(mid),
        tris.begin() + ptrdiff_t(end),
        [splitX](const FloorTriEntry &a, const FloorTriEntry &b) {
            return splitX ? (a.centerX < b.centerX) : (a.centerY < b.centerY);
        });
    const uint32_t left = BuildFloorBvhRecursive(tris, nodes, begin, mid);
    const uint32_t right = BuildFloorBvhRecursive(tris, nodes, mid, end);
    nodes[nodeIdx].left = left;
    nodes[nodeIdx].right = right;
    return nodeIdx;
}

float ComputeFloorTriXyPad(const float v0[3], const float v1[3], const float v2[3])
{
    const float e0 = std::hypot(v1[0] - v0[0], v1[1] - v0[1]);
    const float e1 = std::hypot(v2[0] - v1[0], v2[1] - v1[1]);
    const float e2 = std::hypot(v0[0] - v2[0], v0[1] - v2[1]);
    const float minEdge = std::min({ e0, e1, e2 });
    return std::min(2.0f, std::max(0.01f, 1.5e-4f / std::max(minEdge, 1e-4f)));
}

void AppendSurfaceFloorTris(const EditorSurface &surface, uint32_t surfaceIndex,
                            std::vector<FloorTriEntry> &outTris)
{
    const size_t vertCount = surface.vertices.size();
    for (size_t i = 0; i + 2u < surface.indices.size(); i += 3u)
    {
        const uint32_t i0 = surface.indices[i];
        const uint32_t i1 = surface.indices[i + 1u];
        const uint32_t i2 = surface.indices[i + 2u];
        if (i0 >= vertCount || i1 >= vertCount || i2 >= vertCount)
        {
            continue;
        }
        const float *v0 = surface.vertices[i0].position;
        const float *v1 = surface.vertices[i1].position;
        const float *v2 = surface.vertices[i2].position;
        const float area = (v1[0] - v0[0]) * (v2[1] - v0[1]) - (v1[1] - v0[1]) * (v2[0] - v0[0]);
        if (std::fabs(area) <= 1e-6f)
        {
            continue;
        }
        const float pad = ComputeFloorTriXyPad(v0, v1, v2);
        FloorTriEntry e;
        e.surfaceIndex = surfaceIndex;
        e.indexOffset = uint32_t(i);
        e.minX = std::min({ v0[0], v1[0], v2[0] }) - pad;
        e.minY = std::min({ v0[1], v1[1], v2[1] }) - pad;
        e.minZ = std::min({ v0[2], v1[2], v2[2] });
        e.maxX = std::max({ v0[0], v1[0], v2[0] }) + pad;
        e.maxY = std::max({ v0[1], v1[1], v2[1] }) + pad;
        e.maxZ = std::max({ v0[2], v1[2], v2[2] });
        e.centerX = (v0[0] + v1[0] + v2[0]) * (1.0f / 3.0f);
        e.centerY = (v0[1] + v1[1] + v2[1]) * (1.0f / 3.0f);
        outTris.push_back(e);
    }
}

struct SurfaceFloorBvh
{
    bool built = false;
    std::vector<const std::string *> surfaceEffNames;
    std::vector<FloorTriEntry> tris;
    std::vector<FloorBvhNode> nodes;

    void EnsureBuilt(const EditorScene &scene, const EditorMaterialTable &materials)
    {
        if (built)
        {
            return;
        }
        built = true;
        surfaceEffNames.assign(scene.surfaces.size(), nullptr);
        for (size_t s = 0; s < scene.surfaces.size(); s++)
        {
            const EditorSurface &other = scene.surfaces[s];
            if (other.kind == EditorSurfaceKind::Sky || other.kind == EditorSurfaceKind::Teleport)
            {
                continue;
            }
            const EditorMaterialParams &otherMat = materials.For(other);
            if (!otherMat.enabled || otherMat.particleMedium != EditorParticleMediumType::None)
            {
                continue;
            }
            surfaceEffNames[s] = &materials.EffectiveNameFor(other);
            AppendSurfaceFloorTris(other, uint32_t(s), tris);
        }
        if (!tris.empty())
        {
            nodes.reserve(tris.size() / 2u + 8u);
            BuildFloorBvhRecursive(tris, nodes, 0u, uint32_t(tris.size()));
        }
    }
};

struct MediumFallbackCtx
{
    const EditorScene &scene;
    const EditorMaterialTable &materials;
    size_t surfaceIndex = 0;
    const std::string &matName;
    const EditorMaterialParams &params;
    bool surfaceIsOpaque = true;
    SurfaceFloorBvh *floorBvh = nullptr;
};

struct MediumVerticalProbe
{
    float px = 0.0f;
    float py = 0.0f;
    float maxZ = 0.0f;
};

bool FloorBvhNodeCouldHit(const FloorBvhNode &n, const MediumVerticalProbe &probe, bool hasHit,
                          float bestZ)
{
    if (probe.px < n.minX || probe.px > n.maxX || probe.py < n.minY || probe.py > n.maxY)
    {
        return false;
    }
    if (n.minZ >= probe.maxZ)
    {
        return false;
    }
    return !hasHit || n.maxZ > bestZ;
}

bool RaycastFloorBruteForce(const MediumFallbackCtx &ctx, const MediumVerticalProbe &probe,
                            float &outFloorZ)
{
    bool hasHit = false;
    float bestZ = 0.0f;
    for (size_t s = 0; s < ctx.scene.surfaces.size(); s++)
    {
        if (s == ctx.surfaceIndex)
        {
            continue;
        }
        const EditorSurface &other = ctx.scene.surfaces[s];
        if (other.kind == EditorSurfaceKind::Sky || other.kind == EditorSurfaceKind::Teleport)
        {
            continue;
        }
        const EditorMaterialParams &otherMat = ctx.materials.For(other);
        if (!otherMat.enabled || otherMat.particleMedium != EditorParticleMediumType::None ||
            EqualsIgnoreCaseRuntime(ctx.materials.EffectiveNameFor(other), ctx.matName))
        {
            continue;
        }
        RaycastSurfaceFloorZ(other, probe.px, probe.py, probe.maxZ, bestZ, hasHit);
    }
    outFloorZ = bestZ;
    return hasHit;
}

bool FloorTriEntryCouldHit(const FloorTriEntry &e, const MediumFallbackCtx &ctx,
                           const MediumVerticalProbe &probe, bool hasHit, float bestZ)
{
    if (e.surfaceIndex == ctx.surfaceIndex || probe.px < e.minX || probe.px > e.maxX ||
        probe.py < e.minY || probe.py > e.maxY || e.minZ >= probe.maxZ)
    {
        return false;
    }
    return !hasHit || e.maxZ > bestZ;
}

void RaycastFloorBvhLeaf(const FloorBvhNode &n, const MediumFallbackCtx &ctx,
                         const MediumVerticalProbe &probe, bool &ioHasHit, float &ioBestZ)
{
    for (uint32_t k = 0u; k < n.count; k++)
    {
        const FloorTriEntry &e = ctx.floorBvh->tris[n.first + k];
        if (!FloorTriEntryCouldHit(e, ctx, probe, ioHasHit, ioBestZ))
        {
            continue;
        }
        const std::string *effName = ctx.floorBvh->surfaceEffNames[e.surfaceIndex];
        if (effName != nullptr && EqualsIgnoreCaseRuntime(*effName, ctx.matName))
        {
            continue;
        }
        const EditorSurface &surf = ctx.scene.surfaces[e.surfaceIndex];
        float z = 0.0f;
        if (HitDownwardTriangleZ(probe.px, probe.py, probe.maxZ,
                                 surf.vertices[surf.indices[e.indexOffset]].position,
                                 surf.vertices[surf.indices[e.indexOffset + 1u]].position,
                                 surf.vertices[surf.indices[e.indexOffset + 2u]].position, z) &&
            (!ioHasHit || z > ioBestZ))
        {
            ioBestZ = z;
            ioHasHit = true;
        }
    }
}

void PushFloorBvhChildren(const std::vector<FloorBvhNode> &nodes, const FloorBvhNode &n,
                          const MediumVerticalProbe &probe, bool hasHit, float bestZ,
                          uint32_t stack[64], uint32_t &ioSp)
{
    const bool pushLeft = FloorBvhNodeCouldHit(nodes[n.left], probe, hasHit, bestZ);
    const bool pushRight = FloorBvhNodeCouldHit(nodes[n.right], probe, hasHit, bestZ);
    if (pushLeft && pushRight && ioSp + 2u <= 64u)
    {
        const bool leftHigher = nodes[n.left].maxZ >= nodes[n.right].maxZ;
        stack[ioSp++] = leftHigher ? n.right : n.left;
        stack[ioSp++] = leftHigher ? n.left : n.right;
        return;
    }
    if (pushLeft && ioSp < 64u)
    {
        stack[ioSp++] = n.left;
    }
    else if (pushRight && ioSp < 64u)
    {
        stack[ioSp++] = n.right;
    }
}

bool RaycastSceneFloorDown(const MediumFallbackCtx &ctx, const MediumVerticalProbe &probe,
                           float &outFloorZ)
{
    if (ctx.floorBvh == nullptr)
    {
        return RaycastFloorBruteForce(ctx, probe, outFloorZ);
    }

    ctx.floorBvh->EnsureBuilt(ctx.scene, ctx.materials);
    if (ctx.floorBvh->nodes.empty())
    {
        outFloorZ = 0.0f;
        return false;
    }

    bool hasHit = false;
    float bestZ = 0.0f;
    uint32_t stack[64] = {};
    uint32_t sp = 0u;
    stack[sp++] = 0u;
    while (sp > 0u)
    {
        const FloorBvhNode &n = ctx.floorBvh->nodes[stack[--sp]];
        if (!FloorBvhNodeCouldHit(n, probe, hasHit, bestZ))
        {
            continue;
        }
        if (n.count > 0u)
        {
            RaycastFloorBvhLeaf(n, ctx, probe, hasHit, bestZ);
            continue;
        }
        PushFloorBvhChildren(ctx.floorBvh->nodes, n, probe, hasHit, bestZ, stack, sp);
    }
    outFloorZ = bestZ;
    return hasHit;
}

float ComputePatchBottomZ(const MediumFallbackCtx &ctx, const MediumSurfaceSample &patch)
{
    const float topZ = patch.maxU[2];
    if (ctx.params.particleMediumDepth > 0.0f)
    {
        return topZ - ctx.params.particleMediumDepth * kEditorUnitsPerMeter;
    }

    const float cx = 0.5f * (patch.minU[0] + patch.maxU[0]);
    const float cy = 0.5f * (patch.minU[1] + patch.maxU[1]);
    const float qx = 0.25f * (patch.maxU[0] - patch.minU[0]);
    const float qy = 0.25f * (patch.maxU[1] - patch.minU[1]);
    const float probes[5][2] = {
        { cx, cy }, { cx - qx, cy - qy }, { cx + qx, cy - qy },
        { cx - qx, cy + qy }, { cx + qx, cy + qy },
    };

    bool hasFloor = false;
    float lowestFloorZ = topZ;
    for (const auto &pt : probes)
    {
        float floorZ = 0.0f;
        const MediumVerticalProbe vp{ pt[0], pt[1], topZ - 2.0f };
        if (RaycastSceneFloorDown(ctx, vp, floorZ))
        {
            lowestFloorZ = hasFloor ? std::min(lowestFloorZ, floorZ) : floorZ;
            hasFloor = true;
        }
    }

    const float rawDepth = hasFloor ? (topZ - lowestFloorZ) : 160.0f;
    const float clampedDepth = std::clamp(rawDepth, 20.0f, 640.0f);
    return topZ - clampedDepth;
}

bool PatchesCanMerge(const MediumSurfaceSample &a, const MediumSurfaceSample &b)
{
    constexpr float kHorizontalGap = 12.0f;
    constexpr float kVerticalBand = 16.0f;
    if (std::fabs(a.maxU[2] - b.maxU[2]) > kVerticalBand)
    {
        return false;
    }
    return a.maxU[0] + kHorizontalGap >= b.minU[0] && a.minU[0] - kHorizontalGap <= b.maxU[0] &&
           a.maxU[1] + kHorizontalGap >= b.minU[1] && a.minU[1] - kHorizontalGap <= b.maxU[1];
}

void BuildFallbackSurfaceBoxes(const MediumFallbackCtx &ctx,
                               const std::vector<MediumSurfaceSample> &samples,
                               std::vector<TaggedMediumBox> &outBoxes)
{
    std::vector<MediumSurfaceSample> patches;
    bool hasHorizontal = false;
    for (const MediumSurfaceSample &s : samples)
    {
        if (std::fabs(s.normal[2]) >= 0.25f)
        {
            hasHorizontal = true;
            patches.push_back(s);
        }
    }
    if (!hasHorizontal)
    {
        patches = samples;
    }

    bool merged = true;
    while (merged)
    {
        merged = false;
        for (size_t i = 0; i < patches.size(); i++)
        {
            for (size_t j = i + 1u; j < patches.size();)
            {
                if (PatchesCanMerge(patches[i], patches[j]))
                {
                    for (int axis = 0; axis < 3; axis++)
                    {
                        patches[i].minU[axis] = std::min(patches[i].minU[axis], patches[j].minU[axis]);
                        patches[i].maxU[axis] = std::max(patches[i].maxU[axis], patches[j].maxU[axis]);
                    }
                    patches.erase(patches.begin() + ptrdiff_t(j));
                    merged = true;
                }
                else
                {
                    j++;
                }
            }
        }
    }

    for (const MediumSurfaceSample &patch : patches)
    {
        if (patch.maxU[0] - patch.minU[0] < 1.0f || patch.maxU[1] - patch.minU[1] < 1.0f)
        {
            continue;
        }
        TaggedMediumBox box;
        box.materialName = ctx.matName;
        box.params = &ctx.params;
        box.surfaceIsOpaque = ctx.surfaceIsOpaque;
        box.minU[0] = patch.minU[0];
        box.minU[1] = patch.minU[1];
        box.maxU[0] = patch.maxU[0];
        box.maxU[1] = patch.maxU[1];
        box.maxU[2] = patch.maxU[2];
        box.minU[2] = ComputePatchBottomZ(ctx, patch);
        outBoxes.push_back(std::move(box));
    }
}

float MediumBoxVolumeUnits(const float minU[3], const float maxU[3])
{
    return std::max(0.0f, maxU[0] - minU[0]) * std::max(0.0f, maxU[1] - minU[1]) *
           std::max(0.0f, maxU[2] - minU[2]);
}

bool TryMergeCheapestSameMaterialPair(std::vector<TaggedMediumBox> &boxes)
{
    size_t bestI = 0u;
    size_t bestJ = 0u;
    float bestWaste = 1e30f;
    bool found = false;

    for (size_t i = 0; i < boxes.size(); i++)
    {
        for (size_t j = i + 1u; j < boxes.size(); j++)
        {
            if (!EqualsIgnoreCaseRuntime(boxes[i].materialName, boxes[j].materialName) ||
                boxes[i].surfaceIsOpaque != boxes[j].surfaceIsOpaque)
            {
                continue;
            }
            float uMin[3] = {};
            float uMax[3] = {};
            for (int axis = 0; axis < 3; axis++)
            {
                uMin[axis] = std::min(boxes[i].minU[axis], boxes[j].minU[axis]);
                uMax[axis] = std::max(boxes[i].maxU[axis], boxes[j].maxU[axis]);
            }
            const float waste = MediumBoxVolumeUnits(uMin, uMax) -
                                MediumBoxVolumeUnits(boxes[i].minU, boxes[i].maxU) -
                                MediumBoxVolumeUnits(boxes[j].minU, boxes[j].maxU);
            if (!found || waste < bestWaste)
            {
                found = true;
                bestWaste = waste;
                bestI = i;
                bestJ = j;
            }
        }
    }
    if (!found)
    {
        return false;
    }
    for (int axis = 0; axis < 3; axis++)
    {
        boxes[bestI].minU[axis] = std::min(boxes[bestI].minU[axis], boxes[bestJ].minU[axis]);
        boxes[bestI].maxU[axis] = std::max(boxes[bestI].maxU[axis], boxes[bestJ].maxU[axis]);
    }
    boxes.erase(boxes.begin() + ptrdiff_t(bestJ));
    return true;
}

void CapMediumBoxesToLimit(std::vector<TaggedMediumBox> &boxes, size_t maxCount)
{
    while (boxes.size() > maxCount && TryMergeCheapestSameMaterialPair(boxes))
    {
    }
    while (boxes.size() > maxCount)
    {
        size_t smallest = 0u;
        float minVol = MediumBoxVolumeUnits(boxes[0].minU, boxes[0].maxU);
        for (size_t i = 1u; i < boxes.size(); i++)
        {
            const float v = MediumBoxVolumeUnits(boxes[i].minU, boxes[i].maxU);
            if (v < minVol)
            {
                minVol = v;
                smallest = i;
            }
        }
        boxes.erase(boxes.begin() + ptrdiff_t(smallest));
    }
}

QrParticleMediumKind ToQrMediumKind(EditorParticleMediumType kind)
{
    switch (kind)
    {
    case EditorParticleMediumType::Water:
        return QR_PARTICLE_MEDIUM_WATER;
    case EditorParticleMediumType::Slime:
        return QR_PARTICLE_MEDIUM_SLIME;
    case EditorParticleMediumType::Lava:
        return QR_PARTICLE_MEDIUM_LAVA;
    case EditorParticleMediumType::Custom:
    case EditorParticleMediumType::None:
    default:
        return QR_PARTICLE_MEDIUM_CUSTOM;
    }
}

EditorResolvedMediumVolume MakeResolvedMediumVolume(const TaggedMediumBox &box)
{
    const EditorMaterialParams &params = *box.params;
    EditorResolvedMediumVolume out;
    out.materialName = box.materialName;
    out.kind = params.particleMedium;
    std::copy_n(box.minU, 3, out.boundsMinUnits);
    std::copy_n(box.maxU, 3, out.boundsMaxUnits);

    if (params.particleMediumDepth > 0.0f)
    {
        out.boundsMinUnits[2] = out.boundsMaxUnits[2] - params.particleMediumDepth * kEditorUnitsPerMeter;
    }
    if (out.boundsMaxUnits[2] - out.boundsMinUnits[2] < 8.0f)
    {
        out.boundsMinUnits[2] = out.boundsMaxUnits[2] - 8.0f;
    }

    QrMediumVolume &vol = out.gpuVolume;
    for (int axis = 0; axis < 3; axis++)
    {
        const float halfMeters = EditorMetersLength(0.5f * (out.boundsMaxUnits[axis] - out.boundsMinUnits[axis]));
        const float centerMeters = EditorMetersLength(0.5f * (out.boundsMaxUnits[axis] + out.boundsMinUnits[axis]));
        vol.worldFromLocal.matrix[axis][axis] = std::max(halfMeters, 0.05f);
        vol.worldFromLocal.matrix[axis][3] = centerMeters;
    }

    vol.kind = ToQrMediumKind(params.particleMedium);
    vol.density = params.particleMediumDensity;
    vol.viscosity = params.particleMediumViscosity;
    vol.gravityMultiplier = params.particleMediumGravityScale;
    vol.flowVelocity = { { params.particleMediumFlow[0], params.particleMediumFlow[1],
                           params.particleMediumFlow[2] } };
    vol.turbulenceStrength = params.particleMediumTurbulenceStrength;
    vol.turbulenceFrequency = params.particleMediumTurbulenceFrequency;
    vol.quenchStrength = params.particleMediumQuench;
    vol.hazardStrength = params.particleMediumHazard;
    vol.priority = params.particleMedium == EditorParticleMediumType::Lava ? 20
                 : (params.particleMedium == EditorParticleMediumType::Slime ? 10 : 0);

    if (params.particleMediumPassThrough == 1)
    {
        vol.flags |= QR_MEDIUM_VOLUME_PASS_THROUGH_SURFACE_BIT;
    }
    else if (params.particleMediumPassThrough == 0)
    {
        vol.flags |= QR_MEDIUM_VOLUME_SOLID_SURFACE_BIT;
    }
    else if (box.surfaceIsOpaque)
    {
        vol.flags |= QR_MEDIUM_VOLUME_PASS_THROUGH_SURFACE_BIT;
    }
    return out;
}

} // namespace

void BuildSceneMaterialMediumVolumes(const EditorScene &scene,
                                     const EditorMaterialTable &materials,
                                     std::vector<EditorResolvedMediumVolume> &outVolumes)
{
    outVolumes.clear();
    MediumLeafCache leafCache = CollectAllLiquidLeaves(scene);
    std::vector<TaggedMediumBox> boxes;
    std::vector<MediumSurfaceSample> allSamples;
    std::vector<MediumSurfaceSample> unmatchedSamples;
    SurfaceFloorBvh floorBvh;

    for (size_t s = 0; s < scene.surfaces.size(); s++)
    {
        const EditorSurface &surf = scene.surfaces[s];
        const EditorMaterialParams &params = materials.For(surf);
        if (!params.enabled || params.particleMedium == EditorParticleMediumType::None)
        {
            continue;
        }

        ExtractSurfaceFaceSamples(surf, allSamples);
        if (allSamples.empty())
        {
            continue;
        }

        const bool surfaceIsOpaque = params.type != EditorMaterialType::Water &&
                                     surf.kind != EditorSurfaceKind::Water &&
                                     surf.kind != EditorSurfaceKind::Slime;
        const std::string &matName = materials.EffectiveNameFor(surf);

        std::vector<int32_t> seedLeaves;
        unmatchedSamples.clear();
        for (const MediumSurfaceSample &sample : allSamples)
        {
            const int32_t leafIdx = ProbeFaceLiquidLeaf(scene, sample, leafCache);
            if (leafIdx >= 0)
            {
                seedLeaves.push_back(leafIdx);
            }
            else
            {
                unmatchedSamples.push_back(sample);
            }
        }

        if (!seedLeaves.empty())
        {
            FloodFillLiquidLeaves(seedLeaves, leafCache, matName, params, surfaceIsOpaque, boxes);
        }
        if (!unmatchedSamples.empty())
        {
            const MediumFallbackCtx fbCtx{
                scene, materials, s, matName, params, surfaceIsOpaque, &floorBvh,
            };
            BuildFallbackSurfaceBoxes(fbCtx, unmatchedSamples, boxes);
        }
    }

    MergeCoplanarBoxes(boxes);
    CapMediumBoxesToLimit(boxes, QR_MAX_MEDIUM_VOLUMES);
    outVolumes.reserve(boxes.size());
    for (const TaggedMediumBox &box : boxes)
    {
        outVolumes.push_back(MakeResolvedMediumVolume(box));
    }
}

void EditorSceneRuntime::UploadMediumVolumes(QrInstance instance,
                                             const std::vector<QrMediumVolume> *extraMeterVolumes,
                                             const EditorRuntimeLogFn &log)
{
    BuildSceneMaterialMediumVolumes(scene, materials, resolvedMediumVolumes);
    mediumVolumesDirty = false;
    if (instance == nullptr)
    {
        return;
    }

    std::vector<QrMediumVolume> upload;
    upload.reserve(resolvedMediumVolumes.size() +
                   (extraMeterVolumes != nullptr ? extraMeterVolumes->size() : 0u));
    for (const EditorResolvedMediumVolume &resolved : resolvedMediumVolumes)
    {
        if (upload.size() >= QR_MAX_MEDIUM_VOLUMES)
        {
            break;
        }
        upload.push_back(resolved.gpuVolume);
    }
    if (extraMeterVolumes != nullptr)
    {
        for (const QrMediumVolume &extra : *extraMeterVolumes)
        {
            if (upload.size() >= QR_MAX_MEDIUM_VOLUMES)
            {
                break;
            }
            upload.push_back(extra);
        }
    }

    const QrResult res = qrSetMediumVolumes(instance, static_cast<uint32_t>(upload.size()),
                                            upload.empty() ? nullptr : upload.data());
    if (res != QR_SUCCESS)
    {
        EmitLog(log, "medium volumes upload: " + std::string(qrGetResultDescription(res)));
    }
}

namespace
{

uint32_t ResolveEmitterClusterId(const EditorScene &scene, const EditorParticleEmitterDef &def)
{
    uint32_t cluster =
        def.cluster != 0u ? def.cluster : ResolveEditorLightCluster(scene, def.origin);
    return cluster == QR_CLUSTER_NONE ? 0u : cluster;
}

bool ShouldEmitParticleEntry(const EditorParticleEmitterDef &def)
{
    const bool flickerBurstActive =
        def.lightStyleMode == QR_PARTICLE_LIGHT_STYLE_FLICKER_BURST && def.burstCount > 0u;
    return def.enabled && (def.spawnRate > 0.0f || flickerBurstActive);
}

void ApplyAcidSettingsTint(const EditorRenderSettings &settings, QrParticleBurstInfo &burst)
{
    auto linearizeSrgb = [](float c) { return std::pow(std::clamp(c, 0.0f, 1.0f), 2.2f); };
    const float linR = linearizeSrgb(settings.acidColor[0]);
    const float linG = linearizeSrgb(settings.acidColor[1]);
    const float linB = linearizeSrgb(settings.acidColor[2]);
    burst.colorStart.data[0] = linR;
    burst.colorStart.data[1] = linG;
    burst.colorStart.data[2] = linB;
    burst.colorEnd.data[0] = linR * 0.65f;
    burst.colorEnd.data[1] = linG * 0.65f;
    burst.colorEnd.data[2] = linB * 0.65f;
    burst.stain.color.data[0] = linR * 0.14f;
    burst.stain.color.data[1] = linG * 0.28f;
    burst.stain.color.data[2] = linB * 0.18f;
}

bool TryBuildGpuEmitterInfo(EditorSceneRuntime &rt,
                            QrInstance instance,
                            const EditorAssetSource &assets,
                            size_t index,
                            QrParticleEmitterInfo &outInfo)
{
    const EditorParticleEmitterDef &def = rt.particleEmitters[index];
    if (!ShouldEmitParticleEntry(def))
    {
        return false;
    }

    QrMaterial mat = QR_NO_MATERIAL;
    if (!def.textureName.empty())
    {
        const int32_t texIdx = rt.ResolveOrLoadTexture(instance, assets, def.textureName);
        if (texIdx >= 0 && size_t(texIdx) < rt.textureMaterials.size())
        {
            mat = rt.textureMaterials[size_t(texIdx)];
        }
    }

    outInfo = {};
    outInfo.uniqueID = uint64_t(index + 1u);
    outInfo.spawnRate = def.spawnRate;
    outInfo.burst = BuildEditorBurstQuakeUnits(def, mat);
    outInfo.burst.cluster = ResolveEmitterClusterId(rt.scene, def);
    if (def.preset == EditorParticlePreset::AcidSplash)
    {
        ApplyAcidSettingsTint(rt.settings, outInfo.burst);
    }
    outInfo.lightStyleIndex = ResolveEditorEmitterLightStyle(def, rt.scene, rt.customLights);
    outInfo.lightStyleMode = def.lightStyleMode;
    outInfo.lightStyleThreshold = std::max(0.0f, def.lightStyleThreshold);
    outInfo.lightStyleCooldown = std::max(0.0f, def.lightStyleCooldown);
    EditorMetersParticleEmitter(outInfo);
    return true;
}

bool EditorPointInSolidMeters(const float posMeters[3], void *user)
{
    const auto *rt = static_cast<const EditorSceneRuntime *>(user);
    if (!rt || !posMeters || rt->scene.nodes.empty())
    {
        return false;
    }
    const float pt[3] = {
        posMeters[0] * kEditorUnitsPerMeter,
        posMeters[1] * kEditorUnitsPerMeter,
        posMeters[2] * kEditorUnitsPerMeter,
    };
    const int32_t leaf = FindEditorSceneLeafAtPoint(rt->scene, pt);
    if (leaf < 0 || size_t(leaf) >= rt->scene.worldClusters.contents.size())
    {
        return false;
    }
    return rt->scene.worldClusters.contents[size_t(leaf)] == -2; // CONTENTS_SOLID
}

uint32_t EditorClusterAtMeters(const float posMeters[3], void *user)
{
    const auto *rt = static_cast<const EditorSceneRuntime *>(user);
    if (!rt || !posMeters)
    {
        return 0u;
    }
    const float pt[3] = {
        posMeters[0] * kEditorUnitsPerMeter,
        posMeters[1] * kEditorUnitsPerMeter,
        posMeters[2] * kEditorUnitsPerMeter,
    };
    const uint32_t cluster = ResolveEditorLightCluster(rt->scene, pt);
    return cluster == QR_CLUSTER_NONE ? 0u : cluster;
}

} // namespace

void EditorSceneRuntime::SyncLevelEffectsRuntime()
{
    if (!levelEffectsCallbacksBound)
    {
        qray::fx::HostCallbacks cb;
        cb.pointInSolid = EditorPointInSolidMeters;
        cb.clusterAt = EditorClusterAtMeters;
        cb.user = this;
        levelEffectsRuntime.SetHostCallbacks(cb);
        levelEffectsRuntime.SetIgnoreSourceSync(true);
        levelEffectsCallbacksBound = true;
    }
    if (levelEffects == syncedLevelEffects)
    {
        return;
    }
    std::vector<qray::fx::CustomEmitter> emitters;
    std::vector<qray::fx::SuppressionZone> zones;
    qray::fx::BuildRuntimeTablesFromLevelEffects(levelEffects, emitters, zones,
                                                 EditorClusterAtMeters, this);
    levelEffectsRuntime.SetCustomEmitters(std::move(emitters));
    levelEffectsRuntime.SetTables({}, {}, std::move(zones));
    syncedLevelEffects = levelEffects;
    particlesDirty = true;
}

void EditorSceneRuntime::StepAndUploadLevelEffects(QrInstance instance, const float cameraUnits[3],
                                                   float deltaSeconds)
{
    SyncLevelEffectsRuntime();
    const float dt = std::clamp(deltaSeconds, 0.0f, 0.1f);
    levelEffectsSimTime += double(dt);
    const float camMeters[3] = {
        cameraUnits ? cameraUnits[0] / kEditorUnitsPerMeter : 0.0f,
        cameraUnits ? cameraUnits[1] / kEditorUnitsPerMeter : 0.0f,
        cameraUnits ? cameraUnits[2] / kEditorUnitsPerMeter : 0.0f,
    };
    levelEffectsRuntime.Step(levelEffectsSimTime, dt, false, camMeters, nullptr, 0);
    if (instance != nullptr)
    {
        levelEffectsRuntime.SubmitSmoke(instance);
    }
}

void EditorSceneRuntime::SyncEntityEffectsCallbacks()
{
    if (entityEffectsCallbacksBound)
    {
        return;
    }
    qray::fx::EntityEffectHostCallbacks cb;
    cb.pointInSolid = EditorPointInSolidMeters;
    cb.clusterAt = EditorClusterAtMeters;
    cb.user = this;
    entityEffectsRuntime.SetHostCallbacks(cb);
    entityEffectsCallbacksBound = true;
}

void EditorSceneRuntime::ConfigureEntityEffectsWatchPaths(const std::string &activePath,
                                                          const std::string &basePath)
{
    SyncEntityEffectsCallbacks();
    std::vector<std::string> paths;
    if (!basePath.empty())
    {
        paths.push_back(basePath);
    }
    if (!activePath.empty() && activePath != basePath)
    {
        paths.push_back(activePath);
    }
    const bool hasPaths = !paths.empty();
    entityEffectsRuntime.SetWatchPaths(std::move(paths));
    if (hasPaths)
    {
        entityEffectsRuntime.ReloadNow(nullptr);
    }
    else
    {
        entityEffectsRuntime.SetDocument({});
    }
}

bool EditorSceneRuntime::PollEntityEffectsHotReload(double nowSeconds, float intervalSeconds,
                                                    std::string *outSummary)
{
    SyncEntityEffectsCallbacks();
    return entityEffectsRuntime.PollHotReload(nowSeconds, intervalSeconds, outSummary);
}

bool EditorSceneRuntime::ReloadEntityEffectsNow(std::string *outSummary)
{
    SyncEntityEffectsCallbacks();
    return entityEffectsRuntime.ReloadNow(outSummary);
}

void EditorSceneRuntime::StepEntityEffects(QrInstance instance, const float cameraUnits[3],
                                           float deltaSeconds,
                                           const qray::fx::EntityObservation *entities,
                                           size_t entityCount)
{
    SyncEntityEffectsCallbacks();
    const float dt = std::clamp(deltaSeconds, 0.0f, 0.1f);
    entityEffectsSimTime += double(dt);
    const float camMeters[3] = {
        cameraUnits ? cameraUnits[0] / kEditorUnitsPerMeter : 0.0f,
        cameraUnits ? cameraUnits[1] / kEditorUnitsPerMeter : 0.0f,
        cameraUnits ? cameraUnits[2] / kEditorUnitsPerMeter : 0.0f,
    };
    entityEffectsRuntime.Step(entityEffectsSimTime, dt, false, camMeters, entities, entityCount);
    if (instance != nullptr)
    {
        entityEffectsRuntime.SubmitSmoke(instance);
        entityEffectsRuntime.SubmitBursts(instance);
    }
}

bool EditorSceneRuntime::HasActiveEntityEffectsForUpload() const
{
    return entityEffectsRuntime.HasActiveBindings() || entityEffectsRuntime.ActiveEmitters() > 0u ||
           !extraPreviewEmitters.empty() || !extraPreviewVectorFields.empty();
}

void EditorSceneRuntime::AppendEntityEffectEmitters(
    std::vector<QrParticleEmitterInfo> &gpuEmitters,
    std::vector<QrVectorFieldVolume> &fxVolumes) const
{
    std::vector<QrParticleEmitterInfo> fxEmitters;
    levelEffectsRuntime.CollectGpu(fxEmitters, fxVolumes);
    for (const QrParticleEmitterInfo &e : fxEmitters)
    {
        if (gpuEmitters.size() >= qray::fx::kMaxGpuEmitters)
        {
            break;
        }
        gpuEmitters.push_back(e);
    }
    entityEffectsRuntime.CollectGpuEmitters(gpuEmitters, fxVolumes, qray::fx::kMaxGpuEmitters);
    for (const QrParticleEmitterInfo &e : extraPreviewEmitters)
    {
        if (gpuEmitters.size() >= qray::fx::kMaxGpuEmitters)
        {
            break;
        }
        gpuEmitters.push_back(e);
    }
    for (const QrVectorFieldVolume &vf : extraPreviewVectorFields)
    {
        if (fxVolumes.size() >= QR_MAX_VECTOR_FIELD_VOLUMES)
        {
            break;
        }
        fxVolumes.push_back(vf);
    }
}

void EditorSceneRuntime::UploadParticleSystems(QrInstance instance, const EditorAssetSource &assets,
                                               bool force, const EditorRuntimeLogFn &log)
{
    if (instance == nullptr)
    {
        return;
    }

    SyncLevelEffectsRuntime();

    if (force || mediumVolumesDirty)
    {
        UploadMediumVolumes(instance, nullptr, log);
    }

    if (!force && !particlesDirty && !HasActiveEntityEffectsForUpload())
    {
        return;
    }

    std::vector<QrParticleEmitterInfo> gpuEmitters;
    gpuEmitters.reserve(particleEmitters.size());
    for (size_t i = 0; i < particleEmitters.size(); i++)
    {
        QrParticleEmitterInfo info;
        if (TryBuildGpuEmitterInfo(*this, instance, assets, i, info))
        {
            gpuEmitters.push_back(info);
        }
    }

    std::vector<QrVectorFieldVolume> fxVolumes;
    AppendEntityEffectEmitters(gpuEmitters, fxVolumes);

    qrUploadParticleEmitters(instance, static_cast<uint32_t>(gpuEmitters.size()),
                             gpuEmitters.empty() ? nullptr : gpuEmitters.data());

    UploadSceneVectorFieldVolumes(instance, assets, vectorFields, vectorFieldCache, &fxVolumes,
                                  log);
    particlesDirty = false;
}

void EditorSceneRuntime::SpawnPresetBurst(QrInstance instance, EditorParticlePreset preset,
                                            const float originUnits[3], const float normal[3],
                                            float scale, float emissionScale,
                                            float impactEnergy) const
{
    if (instance == nullptr || originUnits == nullptr || normal == nullptr)
    {
        return;
    }

    const float nudged[3] = {
        originUnits[0] + normal[0] * 1.5f,
        originUnits[1] + normal[1] * 1.5f,
        originUnits[2] + normal[2] * 1.5f,
    };
    uint32_t cluster = ResolveEditorLightCluster(scene, nudged);
    if (cluster == QR_CLUSTER_NONE)
    {
        cluster = 0u;
    }

    if (preset == EditorParticlePreset::WaterSplash ||
        preset == EditorParticlePreset::AcidSplash ||
        preset == EditorParticlePreset::LavaSplash)
    {
        QrLiquidSplashInfo splash = {};
        if (preset == EditorParticlePreset::LavaSplash)
        {
            splash.medium = QR_PARTICLE_MEDIUM_LAVA;
        }
        else if (preset == EditorParticlePreset::AcidSplash)
        {
            splash.medium = QR_PARTICLE_MEDIUM_SLIME;
            splash.useCustomColor = QR_TRUE;
            for (int i = 0; i < 3; i++)
            {
                const float c = std::clamp(settings.acidColor[i], 0.01f, 1.0f);
                splash.customColor.data[i] = c * c;
            }
        }
        else
        {
            splash.medium = QR_PARTICLE_MEDIUM_WATER;
            splash.useCustomColor = QR_TRUE;
            for (int i = 0; i < 3; i++)
            {
                const float c = std::clamp(settings.waterColor[i], 0.01f, 1.0f);
                splash.customColor.data[i] = c * c;
            }
        }
        for (int i = 0; i < 3; i++)
        {
            splash.origin.data[i] = EditorMetersLength(originUnits[i]);
            splash.normal.data[i] = normal[i];
        }
        splash.cluster = cluster;
        splash.sizeScale = scale;
        splash.impactEnergy = impactEnergy;
        splash.emissionScale = emissionScale;
        qrSpawnLiquidSplash(instance, &splash);
        return;
    }

    std::vector<QrParticleBurstInfo> bursts;
    BuildEditorPresetBurstsQuakeUnits(preset, originUnits, normal, cluster, scale, bursts,
                                      emissionScale);
    for (QrParticleBurstInfo &b : bursts)
    {
        EditorMetersParticleBurst(b);
        qrSpawnParticleBurst(instance, &b);
    }

    if (preset == EditorParticlePreset::ExplosionSparks)
    {
        QrSurfaceStainInfo scorch = {};
        std::copy_n(originUnits, 3, scorch.position.data);
        std::copy_n(normal, 3, scorch.normal.data);
        scorch.kind = QR_SURFACE_STAIN_SCORCH;
        scorch.radius = 18.0f * std::clamp(scale, 0.25f, 4.0f);
        scorch.opacity = 0.72f;
        scorch.wetness = 0.0f;
        scorch.heat = 0.35f;
        scorch.color = { { 0.02f, 0.018f, 0.018f } };
        EditorMetersSurfaceStain(scorch);
        qrStampSurfaceStain(instance, &scorch);
    }
}

void EditorSceneRuntime::SpawnLiquidSplash(QrInstance instance, EditorParticleMediumType liquid,
                                             const float originUnits[3], const float normal[3],
                                             float sizeScale, float impactEnergy) const
{
    EditorParticlePreset preset = EditorParticlePreset::WaterSplash;
    if (liquid == EditorParticleMediumType::Slime)
    {
        preset = EditorParticlePreset::AcidSplash;
    }
    else if (liquid == EditorParticleMediumType::Lava)
    {
        preset = EditorParticlePreset::LavaSplash;
    }
    SpawnPresetBurst(instance, preset, originUnits, normal, sizeScale, 1.0f, impactEnergy);
}

void EditorSceneRuntime::DestroyVectorFields(QrInstance instance)
{
    if (instance != nullptr)
    {
        qrUploadParticleEmitters(instance, 0u, nullptr);
        qrSetVectorFieldVolumes(instance, 0u, nullptr);
        qrSetMediumVolumes(instance, 0u, nullptr);
        qrResetGpuParticles(instance);
        qrClearSurfaceStains(instance);
        for (const auto &kv : vectorFieldCache)
        {
            if (kv.second != QR_EMPTY_VECTOR_FIELD)
            {
                qrDestroyVectorField(instance, kv.second);
            }
        }
    }
    vectorFieldCache.clear();
}

void EditorSceneRuntime::InvalidatePreparedEmissiveCache()
{
    m_preparedEmissiveCacheValid = false;
}

void EditorSceneRuntime::ClearPreparedEmissiveCache()
{
    m_preparedEmissiveCacheValid = false;
    m_preparedEmissiveCache = EditorPreparedEmissiveBatch{};
    m_emissiveUploadScratch.clear();
}

void EditorSceneRuntime::ClearTransientGpuCaches()
{
    emissiveLights.clear();
    ClearPreparedEmissiveCache();
    ClearDynamicMaterialCache();
    m_uploadedForceRasterizedAliasIds.clear();
    m_forceRasterizedBatches.clear();
    m_uploadedSurfaces.clear();
    m_dirtyTextureIndices.clear();
    m_staticGeometryUploaded = false;
    m_uploadedTruelight = 0.0f;
    m_uploadedEmissiveNee = false;
    m_dynDecorationSlots.clear();
    m_registeredLevelEntityModels.clear();
    InvalidateHeatHazeCache();
    m_distortionScratch.clear();
    particlesDirty = true;
    mediumVolumesDirty = true;
}

void EditorSceneRuntime::ResetDerivedGpuHandles()
{
    vectorFieldCache.clear();
    materialBakes = EditorMaterialBakes{};
    dynamicMaterialBakes = EditorMaterialBakes{};
    overlayCache.ResetHandlesOnly();
    skySolidMaterial = QR_NO_MATERIAL;
    skyAlphaMaterial = QR_NO_MATERIAL;
    hasSkybox = false;
    for (int i = 0; i < 6; i++)
    {
        skyboxMaterials[i] = QR_NO_MATERIAL;
        skyboxWidths[i] = 0u;
        skyboxHeights[i] = 0u;
    }
    ClearTransientGpuCaches();
}

void EditorSceneRuntime::ReleaseGpuResources(QrInstance instance)
{
    DestroyVectorFields(instance);
    if (instance != nullptr)
    {
        if (qrBeginStaticGeometries(instance) == QR_SUCCESS)
        {
            qrSubmitStaticGeometries(instance);
        }
        QrClusterSkyVisibilityUploadInfo emptySkyVis = {};
        qrUploadClusterSkyVisibility(instance, &emptySkyVis);
        materialBakes.Destroy(instance);
        dynamicMaterialBakes.Destroy(instance);
        for (QrMaterial &material : textureMaterials)
        {
            if (material != QR_NO_MATERIAL)
            {
                qrDestroyMaterial(instance, material);
                material = QR_NO_MATERIAL;
            }
        }
        DestroySkyMaterials(instance);
        DestroyOverlayMaterials(instance);
        ClearTransientGpuCaches();
    }
    else
    {
        ResetDerivedGpuHandles();
        std::fill(textureMaterials.begin(), textureMaterials.end(), QR_NO_MATERIAL);
    }
}

void EditorSceneRuntime::DestroyGpuResources(QrInstance instance)
{
    DestroyVectorFields(instance);
    if (instance != nullptr)
    {
        if (qrBeginStaticGeometries(instance) == QR_SUCCESS)
        {
            qrSubmitStaticGeometries(instance);
        }
        QrClusterSkyVisibilityUploadInfo emptySkyVis = {};
        qrUploadClusterSkyVisibility(instance, &emptySkyVis);
        materialBakes.Destroy(instance);
        dynamicMaterialBakes.Destroy(instance);
        DestroyPoolMaterials(instance);
        DestroySkyMaterials(instance);
        DestroyOverlayMaterials(instance);
    }
    else
    {
        ResetGpuHandlesOnly();
    }

    ClearTransientGpuCaches();
    generatedLightBases.clear();
    emitterLightOverrides.clear();
    customLights.clear();
    levelEffects.clear();
    syncedLevelEffects.clear();
    hasSavedEffects = false;
    levelEffectsSimTime = 0.0;
    levelEffectsRuntime.SetCustomEmitters({});
    levelEffectsRuntime.SetTables({}, {}, {});
    levelEffectsRuntime.Reset();
    entityEffectsRuntime.Reset();
    entityEffectsSimTime = 0.0;
    particleEmitters.clear();
    vectorFields.clear();
    resolvedMediumVolumes.clear();
    m_activeDocIndex = {};
    m_baseDocIndex = {};
    decorations.clear();
    hasSavedDecorations = false;
    decorationModelCache.clear();
    liveDynamicDecorationIndex = -1;
    m_baseSurfaceCount = 0;
    m_baseOverlaySurfaceCount = 0;
    m_baseAliasInstanceCount = 0;
    m_baseMaxAliasInstanceId = 0;
    m_baseSceneCountsCaptured = false;
    ClearOverlayRuntimeState();
    ClearSurfaceRuntimeState();
    scene = EditorScene{};
    materials = EditorMaterialTable{};
}

void EditorSceneRuntime::ResetGpuHandlesOnly()
{
    ResetDerivedGpuHandles();
    textureMaterials.clear();
    textureEmissions.clear();
    textureIndexByName.clear();
    missingExternalTextures.clear();
}

namespace
{

uint32_t ResolveDecorationVertexCluster(const EditorScene &scene, const float origin[3])
{
    const uint32_t c = ResolveEditorLightCluster(scene, origin);
    return (c == QR_CLUSTER_NONE) ? 0u : c;
}

std::string ResolveDecorationSectionMatName(const EditorPreviewModel &model,
                                            const EditorPreviewModelSection &sec,
                                            int32_t skinIndex)
{
    if (model.skinPresets.empty())
    {
        return sec.materialName;
    }
    const size_t clampedSkin =
        std::clamp<size_t>(size_t(std::max(0, skinIndex)), 0, model.skinPresets.size() - 1);
    const auto &map = model.skinPresets[clampedSkin].surfaceMaterials;
    const auto it = map.find(LowerAsciiRuntime(sec.surfaceName));
    return (it != map.end() && !it->second.empty()) ? it->second : sec.materialName;
}

void ComputeAlignedTriangleNormal(const float p0[3], const float p1[3], const float p2[3],
                                  const float n0[3], const float n1[3], const float n2[3],
                                  float outNormal[3])
{
    const float e1[3] = { p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2] };
    const float e2[3] = { p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2] };
    outNormal[0] = e1[1] * e2[2] - e1[2] * e2[1];
    outNormal[1] = e1[2] * e2[0] - e1[0] * e2[2];
    outNormal[2] = e1[0] * e2[1] - e1[1] * e2[0];
    const float len = std::sqrt(outNormal[0] * outNormal[0] + outNormal[1] * outNormal[1] +
                                outNormal[2] * outNormal[2]);
    if (len > 1.0e-6f)
    {
        outNormal[0] /= len;
        outNormal[1] /= len;
        outNormal[2] /= len;
    }
    const float sumN[3] = { n0[0] + n1[0] + n2[0], n0[1] + n1[1] + n2[1], n0[2] + n1[2] + n2[2] };
    if (outNormal[0] * sumN[0] + outNormal[1] * sumN[1] + outNormal[2] * sumN[2] < 0.0f)
    {
        outNormal[0] = -outNormal[0];
        outNormal[1] = -outNormal[1];
        outNormal[2] = -outNormal[2];
    }
}

void TransformDecorationVertices(const EditorModelDecoration &dec, const float center[3],
                                 const std::vector<QrVertex> &srcVerts, uint32_t cluster,
                                 std::vector<QrVertex> &outVerts)
{
    float rot[3][3] = {};
    BuildEditorDecorationRotation3x3(dec.angles, rot);
    const float scale = ClampEditorDecorationScale(dec.scale);
    outVerts.resize(srcVerts.size());

    for (size_t i = 0; i < srcVerts.size(); i++)
    {
        QrVertex dst = srcVerts[i];
        const float lx = (dst.position[0] + center[0]) * scale;
        const float ly = (dst.position[1] + center[1]) * scale;
        const float lz = (dst.position[2] + center[2]) * scale;
        for (int row = 0; row < 3; row++)
        {
            dst.position[row] =
                dec.origin[row] + rot[row][0] * lx + rot[row][1] * ly + rot[row][2] * lz;
        }
        TransformEditorDecorationNormal(rot, srcVerts[i].normal, dst.normal);
        dst.cluster = cluster;
        outVerts[i] = dst;
    }
}

void AppendTwoSidedBackfaces(std::vector<QrVertex> &verts, std::vector<uint32_t> &indices)
{
    const uint32_t base = uint32_t(verts.size());
    const size_t origVerts = verts.size();
    const size_t origIndices = indices.size();
    verts.reserve(origVerts * 2u);
    indices.reserve(origIndices * 2u);

    for (size_t i = 0; i < origVerts; i++)
    {
        QrVertex back = verts[i];
        back.normal[0] = -back.normal[0];
        back.normal[1] = -back.normal[1];
        back.normal[2] = -back.normal[2];
        verts.push_back(back);
    }
    for (size_t i = 0; i + 2u < origIndices; i += 3u)
    {
        indices.push_back(base + indices[i + 0u]);
        indices.push_back(base + indices[i + 2u]);
        indices.push_back(base + indices[i + 1u]);
    }
}

void AppendTransformedTrianglesToSurface(const std::vector<QrVertex> &verts,
                                         const std::vector<uint32_t> &indices,
                                         uint32_t aliasInstanceId, uint32_t cluster,
                                         EditorSurface &surface)
{
    const uint32_t baseVertex = uint32_t(surface.vertices.size());
    surface.vertices.insert(surface.vertices.end(), verts.begin(), verts.end());

    for (size_t i = 0; i + 2u < indices.size(); i += 3u)
    {
        const uint32_t i0 = indices[i + 0u];
        const uint32_t i1 = indices[i + 1u];
        const uint32_t i2 = indices[i + 2u];
        if (i0 >= verts.size() || i1 >= verts.size() || i2 >= verts.size())
        {
            continue;
        }

        const QrVertex &v0 = verts[i0];
        const QrVertex &v1 = verts[i1];
        const QrVertex &v2 = verts[i2];

        EditorSurfaceFace face;
        ComputeAlignedTriangleNormal(v0.position, v1.position, v2.position, v0.normal, v1.normal,
                                     v2.normal, face.normal);
        face.cluster = cluster;
        face.aliasInstanceId = aliasInstanceId;
        face.firstIndex = uint32_t(surface.indices.size());
        face.indexCount = 3u;
        face.positions = {
            { v0.position[0], v0.position[1], v0.position[2] },
            { v1.position[0], v1.position[1], v1.position[2] },
            { v2.position[0], v2.position[1], v2.position[2] },
        };
        face.texCoords = {
            { v0.texCoord[0], v0.texCoord[1] },
            { v1.texCoord[0], v1.texCoord[1] },
            { v2.texCoord[0], v2.texCoord[1] },
        };
        surface.faces.push_back(std::move(face));

        surface.indices.push_back(baseVertex + i0);
        surface.indices.push_back(baseVertex + i1);
        surface.indices.push_back(baseVertex + i2);
    }
}

struct DecorationSurfaceBatchKey
{
    std::string materialLower;
    EditorSurfaceKind kind = EditorSurfaceKind::Opaque;
    bool cutoutUnderlay = false;
    bool hasAuthoredNormals = true;
};

EditorSurface &FindOrCreateDecorationSurface(
    const std::string &materialName, int32_t textureIndex, EditorSurfaceKind kind,
    bool cutoutUnderlay, bool hasAuthoredNormals, std::vector<EditorSurface> &surfaces,
    std::unordered_map<std::string, size_t> &surfaceMap)
{
    const std::string matLower = LowerAsciiRuntime(materialName);
    const std::string batchKey = matLower + "|" + std::to_string(int(kind)) + "|" +
                                 (cutoutUnderlay ? "1" : "0") + "|" +
                                 (hasAuthoredNormals ? "1" : "0");
    const auto it = surfaceMap.find(batchKey);
    if (it != surfaceMap.end())
    {
        return surfaces[it->second];
    }

    const size_t idx = surfaces.size();
    surfaceMap.emplace(batchKey, idx);
    surfaces.emplace_back();
    EditorSurface &surf = surfaces.back();
    surf.textureName = materialName;
    surf.texture = textureIndex;
    surf.kind = kind;
    surf.isCutoutUnderlay = cutoutUnderlay;
    surf.hasAuthoredNormals = hasAuthoredNormals;
    return surf;
}

bool DecorationSectionHasEnabledUnderlay(const EditorPreviewModelSection &sec,
                                         uint32_t disabledStagesMask)
{
    if (!sec.cutoutFrameUnderlay || sec.baseStageIndex == 0u ||
        sec.baseStageIndex > sec.stages.size())
    {
        return false;
    }
    for (size_t i = 0u; i < sec.baseStageIndex; i++)
    {
        if (!sec.stages[i].isLightmap &&
            (i >= 32u || ((disabledStagesMask >> i) & 1u) == 0u))
        {
            return true;
        }
    }
    return false;
}

bool HasMultiSectionPoseData(const EditorPreviewModel &model, const EditorDecorationPoseRef &pose)
{
    return model.hasMultiSections && pose.sections != nullptr && !pose.sections->empty();
}

bool HasSingleSkinPoseData(const EditorPreviewModel &model, const EditorDecorationPoseRef &pose)
{
    return !model.skins.empty() && pose.vertices != nullptr && pose.indices != nullptr &&
           !pose.vertices->empty() && !pose.indices->empty();
}

void AppendStaticDecorationOverlay(const EditorPreviewModelSection &sec, const std::string &matName,
                                   const std::vector<QrVertex> &worldVerts,
                                   const std::vector<uint32_t> &worldIndices,
                                   std::vector<EditorOverlaySurface> &outOverlays)
{
    EditorOverlaySurface overlay;
    overlay.shaderName = matName;
    overlay.tracedBase = sec.tracedBase;
    overlay.cutoutUnderlay = sec.cutoutFrameUnderlay;
    overlay.metallicEnvBase = sec.metallicEnvBase;
    overlay.twoSided = sec.twoSided;
    overlay.autoSprite = sec.autoSprite;
    overlay.autoSprite2 = sec.autoSprite2;
    overlay.deformWave = sec.deformWave;
    overlay.deformSpread = sec.deformSpread;
    overlay.deformBase = sec.deformBase;
    overlay.deformAmplitude = sec.deformAmplitude;
    overlay.deformPhase = sec.deformPhase;
    overlay.deformFrequency = sec.deformFrequency;
    overlay.surfaceLight = sec.surfaceLight;
    overlay.baseStageIndex = sec.baseStageIndex;
    overlay.firstOverlayStage =
        (sec.tracedBase && sec.baseStageIndex < sec.stages.size()) ? (sec.baseStageIndex + 1u) : 0u;
    overlay.endOverlayStage = sec.stages.size();
    overlay.stages = sec.stages;
    overlay.vertices = worldVerts;
    overlay.indices = worldIndices;
    overlay.category = sec.overlayCategory;
    overlay.hasExplicitCategory = sec.hasOverlayCategory;
    outOverlays.push_back(std::move(overlay));
}

bool IsBaseStageDisabled(const EditorPreviewModelSection &sec, uint32_t disabledStagesMask)
{
    return sec.baseStageIndex < sec.stages.size() && sec.baseStageIndex < 32u &&
           ((disabledStagesMask >> sec.baseStageIndex) & 1u) != 0u;
}

void SetIdentityMatrix3x4(QrTransform &matrix)
{
    matrix.matrix[0][0] = 1.0f;
    matrix.matrix[1][1] = 1.0f;
    matrix.matrix[2][2] = 1.0f;
}

} // namespace

struct EditorSceneRuntime::StaticDecorationBatchContext
{
    QrInstance instance = nullptr;
    const EditorAssetSource *assets = nullptr;
    const uint8_t *palette768 = nullptr;
    const EditorMaterialsDocument *activeMaterialsDoc = nullptr;
    const EditorMaterialsDocument *baseMaterialsDoc = nullptr;
    EditorRuntimeLogFn log;
    std::unordered_map<std::string, size_t> surfaceBatchMap;
    std::vector<QrVertex> worldVerts;
    std::vector<uint32_t> worldIndices;
    uint32_t currentAliasId = 0;
    uint32_t currentCluster = 0;
    float currentCenter[3] = {};
};

struct EditorSceneRuntime::DynamicDecorationFrameContext
{
    QrInstance instance = nullptr;
    const EditorAssetSource *assets = nullptr;
    const EditorCameraBasis *cam = nullptr;
    float timeSeconds = 0.0f;
    QrMaterial fallbackMaterial = QR_NO_MATERIAL;
    EditorRuntimeLogFn log;
    const uint8_t *palette768 = nullptr;
    std::vector<QrVertex> worldVerts;
    std::vector<uint32_t> worldIndices;
    std::vector<QrVertex> meterVertices;
    size_t decorationIndex = 0;
    uint32_t cluster = 0;
    uint32_t aliasInstanceId = 0;
};

struct EditorSceneRuntime::DynamicDecorationSectionReq
{
    uint64_t uniqueId = 0;
    uint32_t aliasInstanceId = 0;
    std::string matName;
    EditorMaterialParams params;
    EditorSurfaceKind kind = EditorSurfaceKind::Opaque;
    bool hasAuthoredNormals = true;
    bool forceEnvBase = false;
    const std::vector<QrVertex> *vertices = nullptr;
    const std::vector<uint32_t> *indices = nullptr;
};

void EditorSceneRuntime::CaptureBaseSceneCounts()
{
    m_baseSurfaceCount = scene.surfaces.size();
    m_baseOverlaySurfaceCount = scene.overlaySurfaces.size();
    m_baseAliasInstanceCount = scene.aliasInstances.size();
    uint32_t maxId = 0u;
    for (const EditorAliasInstance &inst : scene.aliasInstances)
    {
        maxId = std::max(maxId, inst.aliasInstanceId);
    }
    m_baseMaxAliasInstanceId = maxId;
    m_baseSceneCountsCaptured = true;
}

const EditorPreviewModel *EditorSceneRuntime::GetOrLoadDecorationModel(
    const std::string &modelPath, const EditorAssetSource &assets, const uint8_t *palette768,
    std::string *outError)
{
    const std::string norm = LowerAsciiRuntime(NormalizeEditorAssetPath(modelPath));
    if (norm.empty())
    {
        if (outError != nullptr)
        {
            *outError = "empty model path";
        }
        return nullptr;
    }

    if (const auto it = decorationModelCache.find(norm); it != decorationModelCache.end())
    {
        if (it->second.frames.empty())
        {
            if (outError != nullptr)
            {
                *outError = "failed to load model " + modelPath;
            }
            return nullptr;
        }
        return &it->second;
    }

    EditorPreviewModel loaded;
    std::string err;
    if (!LoadEditorPreviewModel(modelPath, assets, palette768, loaded, err) ||
        loaded.frames.empty())
    {
        if (outError != nullptr)
        {
            *outError = err.empty() ? ("failed to load model " + modelPath) : err;
        }
        decorationModelCache.emplace(norm, EditorPreviewModel{});
        return nullptr;
    }

    const auto inserted = decorationModelCache.emplace(norm, std::move(loaded));
    return &inserted.first->second;
}

EditorDecorationsDocument::ReadResult EditorSceneRuntime::ApplyDecorationsDocument(
    const EditorDecorationsDocument &doc, const std::string &levelKey,
    const EditorAssetSource &assets, const EditorDecorationBuildContext &ctx)
{
    const EditorDecorationsDocument::ReadResult read = doc.ReadLevel(levelKey);
    if (read.hasModels)
    {
        decorations = read.models;
        hasSavedDecorations = true;
    }
    else
    {
        decorations.clear();
        hasSavedDecorations = false;
    }

    RebuildDecorationSceneGeometry(ctx.instance, assets, ctx.palette768, ctx.activeMaterialsDoc,
                                   ctx.baseMaterialsDoc, ctx.log);
    return read;
}

int32_t EditorSceneRuntime::EnsureDecorationTexture(QrInstance instance, const EditorTexture &tex)
{
    const std::string key = NormalizeEditorAssetPath(tex.name);
    if (key.empty() || tex.width == 0u || tex.height == 0u || tex.rgba.empty())
    {
        return -1;
    }

    int32_t existing = FindTextureIndexByKey(textureIndexByName, key);
    if (existing < 0)
    {
        existing = FindDecorationSectionTextureIndex(key);
    }
    if (existing >= 0 && size_t(existing) < scene.textures.size())
    {
        scene.textures[size_t(existing)].isExternal = false;
        return existing;
    }

    const int32_t newIdx = int32_t(scene.textures.size());
    EditorTexture copy = tex;
    copy.isExternal = false;
    scene.textures.push_back(std::move(copy));
    overlayCache.InvalidateSceneTextureIndex();

    if (instance != nullptr && textureMaterials.size() == scene.textures.size() - 1u)
    {
        QrMaterial gpuMat = QR_NO_MATERIAL;
        EditorMaterialEmission emission;
        CreatePoolMaterial(instance, scene.textures.back(), gpuMat, emission);
        textureMaterials.push_back(gpuMat);
        textureEmissions.push_back(emission);
        textureIndexByName.emplace(key, newIdx);
    }
    return newIdx;
}

void EditorSceneRuntime::EnsureDecorationMaterial(
    const std::string &matName, const EditorMaterialsDocument *activeMaterialsDoc,
    const EditorMaterialsDocument *baseMaterialsDoc, const EditorAssetSource *assets)
{
    if (matName.empty() || materials.IndexOf(matName) >= 0)
    {
        return;
    }

    const int32_t idx = materials.Ensure(matName);
    EditorMaterialParams params = DefaultMaterialParamsFor(matName, assets);
    const bool foundActive =
        ReadDocumentMaterialNormalized(activeMaterialsDoc, m_activeDocIndex.exact,
                                       m_activeDocIndex.stem, matName, params) ||
        (activeMaterialsDoc != nullptr && activeMaterialsDoc->ReadMaterial(matName, params));
    if (!foundActive && baseMaterialsDoc != nullptr &&
        !ReadDocumentMaterialNormalized(baseMaterialsDoc, m_baseDocIndex.exact,
                                        m_baseDocIndex.stem, matName, params))
    {
        baseMaterialsDoc->ReadMaterial(matName, params);
    }
    materials.At(size_t(idx)) = params;
}

void EditorSceneRuntime::RegisterDecorationModelAssets(const EditorPreviewModel &model,
                                                       const StaticDecorationBatchContext &ctx)
{
    for (const EditorTexture &skin : model.skins)
    {
        EnsureDecorationTexture(ctx.instance, skin);
        EnsureDecorationMaterial(skin.name, ctx.activeMaterialsDoc, ctx.baseMaterialsDoc,
                                 ctx.assets);
    }
    for (const EditorTexture &tex : model.surfaceTextures)
    {
        EnsureDecorationTexture(ctx.instance, tex);
        EnsureDecorationMaterial(tex.name, ctx.activeMaterialsDoc, ctx.baseMaterialsDoc,
                                 ctx.assets);
    }
    for (const EditorPreviewModelSkinPreset &preset : model.skinPresets)
    {
        for (const auto &kv : preset.surfaceMaterials)
        {
            if (!kv.second.empty())
            {
                EnsureDecorationMaterial(kv.second, ctx.activeMaterialsDoc, ctx.baseMaterialsDoc,
                                         ctx.assets);
            }
        }
    }
}

void EditorSceneRuntime::PopulateDecorationAliasTexture(const EditorModelDecoration &dec,
                                                        const EditorPreviewModel &model,
                                                        const EditorDecorationPoseRef &staticPose,
                                                        const StaticDecorationBatchContext &ctx,
                                                        EditorAliasInstance &alias)
{
    if (HasMultiSectionPoseData(model, staticPose))
    {
        for (const EditorPreviewModelSection &sec : *staticPose.sections)
        {
            const std::string secMat = ResolveDecorationSectionMatName(model, sec, dec.skin);
            if (secMat.empty())
            {
                continue;
            }
            EnsureDecorationMaterial(secMat, ctx.activeMaterialsDoc, ctx.baseMaterialsDoc,
                                     ctx.assets);
            if (alias.textureName.empty() &&
                model.hiddenMaterials.count(LowerAsciiRuntime(secMat)) == 0u)
            {
                alias.textureName = secMat;
            }
        }
        return;
    }

    if (!model.skins.empty())
    {
        const size_t skinIdx =
            std::clamp<size_t>(size_t(std::max(0, dec.skin)), 0, model.skins.size() - 1);
        alias.textureName = model.skins[skinIdx].name;
    }
}

bool EditorSceneRuntime::ResolveEnabledDecorationMaterial(const EditorPreviewModel &model,
                                                          const std::string &matName,
                                                          EditorMaterialParams &outParams) const
{
    if (!matName.empty() && model.hiddenMaterials.count(LowerAsciiRuntime(matName)) != 0u)
    {
        return false;
    }
    const int32_t matIdx = materials.IndexOf(matName);
    outParams = (matIdx >= 0 && size_t(matIdx) < materials.Count()) ? materials.At(size_t(matIdx))
                                                                   : EditorMaterialParams{};
    return outParams.enabled;
}

int32_t EditorSceneRuntime::FindDecorationSectionTextureIndex(const std::string &matName) const
{
    const int32_t direct = TextureIndexByName(matName);
    if (direct >= 0)
    {
        return direct;
    }
    const std::string key = NormalizeEditorAssetPath(matName);
    for (size_t t = 0; t < scene.textures.size(); t++)
    {
        if (NormalizeEditorAssetPath(scene.textures[t].name) == key && scene.textures[t].width > 0u)
        {
            return int32_t(t);
        }
    }
    return -1;
}

void EditorSceneRuntime::AppendStaticMultiSectionEntry(const EditorModelDecoration &dec,
                                                       const EditorPreviewModel &model,
                                                       const EditorPreviewModelSection &sec,
                                                       StaticDecorationBatchContext &ctx)
{
    if (sec.vertices.empty() || sec.indices.empty())
    {
        return;
    }
    const std::string matName = ResolveDecorationSectionMatName(model, sec, dec.skin);
    EditorMaterialParams params;
    if (!ResolveEnabledDecorationMaterial(model, matName, params))
    {
        return;
    }

    TransformDecorationVertices(dec, ctx.currentCenter, sec.vertices, ctx.currentCluster,
                                ctx.worldVerts);
    ctx.worldIndices = sec.indices;

    if (sec.usesOverlay && !sec.stages.empty())
    {
        AppendStaticDecorationOverlay(sec, matName, ctx.worldVerts, ctx.worldIndices,
                                      scene.overlaySurfaces);
    }

    const bool promoted = sec.isNonTracedOverlay && EditorMaterialPromotesOverlayToTraced(params);
    if (sec.isNonTracedOverlay && !promoted)
    {
        return;
    }

    if (sec.twoSided)
    {
        AppendTwoSidedBackfaces(ctx.worldVerts, ctx.worldIndices);
    }

    const int32_t secTexIdx = FindDecorationSectionTextureIndex(matName);
    const EditorSurfaceKind kind =
        sec.alphaTested ? EditorSurfaceKind::Fence : EditorSurfaceKind::Opaque;
    EditorSurface &surf =
        FindOrCreateDecorationSurface(matName, secTexIdx, kind, sec.cutoutFrameUnderlay,
                                      sec.hasAuthoredNormals, scene.surfaces, ctx.surfaceBatchMap);
    AppendTransformedTrianglesToSurface(ctx.worldVerts, ctx.worldIndices, ctx.currentAliasId,
                                        ctx.currentCluster, surf);
}

void EditorSceneRuntime::AppendStaticSingleSkinDecoration(const EditorModelDecoration &dec,
                                                          const EditorPreviewModel &model,
                                                          const EditorDecorationPoseRef &staticPose,
                                                          StaticDecorationBatchContext &ctx)
{
    const size_t skinIdx =
        std::clamp<size_t>(size_t(std::max(0, dec.skin)), 0, model.skins.size() - 1);
    const EditorTexture &skinTex = model.skins[skinIdx];
    const int32_t texIdx = EnsureDecorationTexture(ctx.instance, skinTex);
    const EditorSurfaceKind kind =
        model.holey ? EditorSurfaceKind::Fence : EditorSurfaceKind::Opaque;

    TransformDecorationVertices(dec, staticPose.center, *staticPose.vertices, ctx.currentCluster,
                                ctx.worldVerts);
    EditorSurface &surf = FindOrCreateDecorationSurface(
        skinTex.name, texIdx, kind, false, true, scene.surfaces, ctx.surfaceBatchMap);
    AppendTransformedTrianglesToSurface(ctx.worldVerts, *staticPose.indices, ctx.currentAliasId,
                                        ctx.currentCluster, surf);
}

void EditorSceneRuntime::AppendStaticDecorationInstance(const EditorModelDecoration &dec,
                                                        size_t index,
                                                        StaticDecorationBatchContext &ctx)
{
    if (!dec.enabled || dec.model.empty())
    {
        return;
    }

    std::string loadError;
    const EditorPreviewModel *model =
        GetOrLoadDecorationModel(dec.model, *ctx.assets, ctx.palette768, &loadError);
    const uint32_t aliasInstanceId = m_baseMaxAliasInstanceId + 1u + uint32_t(index);

    EditorAliasInstance alias;
    alias.isDecoration = true;
    alias.decorationIndex = int32_t(index);
    alias.className = "decoration";
    alias.modelName = LowerAsciiRuntime(NormalizeEditorAssetPath(dec.model));
    std::copy_n(dec.origin, 3, alias.origin);
    alias.uniqueID = (uint64_t(3) << 60) | uint64_t(index + 1u);
    alias.aliasInstanceId = aliasInstanceId;

    if (model == nullptr)
    {
        EmitLog(ctx.log, "decoration model skipped (" + loadError + ")");
        scene.aliasInstances.push_back(std::move(alias));
        return;
    }

    RegisterDecorationModelAssets(*model, ctx);
    const EditorDecorationPoseRef staticPose =
        ResolveEditorDecorationPose(dec, *model, 0.0, uint32_t(index + 1u), true);
    PopulateDecorationAliasTexture(dec, *model, staticPose, ctx, alias);
    alias.hasBounds = ComputeEditorDecorationBounds(dec, *model, alias.boundsMin, alias.boundsMax,
                                                    alias.modelSizeMeters);
    scene.aliasInstances.push_back(std::move(alias));

    const bool isDynamic = (int32_t(index) == liveDynamicDecorationIndex) ||
                           (dec.animate && EditorDecorationModelCanAnimate(*model, dec.frame));
    if (isDynamic || !staticPose.valid)
    {
        return;
    }

    ctx.currentAliasId = aliasInstanceId;
    ctx.currentCluster = ResolveDecorationVertexCluster(scene, dec.origin);
    std::copy_n(staticPose.center, 3, ctx.currentCenter);

    if (HasMultiSectionPoseData(*model, staticPose))
    {
        for (const EditorPreviewModelSection &sec : *staticPose.sections)
        {
            AppendStaticMultiSectionEntry(dec, *model, sec, ctx);
        }
    }
    else if (HasSingleSkinPoseData(*model, staticPose))
    {
        AppendStaticSingleSkinDecoration(dec, *model, staticPose, ctx);
    }
}

void EditorSceneRuntime::RebuildDecorationSceneGeometry(
    QrInstance instance, const EditorAssetSource &assets, const uint8_t *palette768,
    const EditorMaterialsDocument *activeMaterialsDoc,
    const EditorMaterialsDocument *baseMaterialsDoc, const EditorRuntimeLogFn &log)
{
    if (!m_baseSceneCountsCaptured)
    {
        CaptureBaseSceneCounts();
    }

    scene.surfaces.resize(std::min(m_baseSurfaceCount, scene.surfaces.size()));
    scene.overlaySurfaces.resize(std::min(m_baseOverlaySurfaceCount, scene.overlaySurfaces.size()));
    scene.aliasInstances.resize(std::min(m_baseAliasInstanceCount, scene.aliasInstances.size()));
    overlayCache.InvalidateOverlayGeometryCaches();
    InvalidateHeatHazeCache();

    StaticDecorationBatchContext ctx;
    ctx.instance = instance;
    ctx.assets = &assets;
    ctx.palette768 = palette768;
    ctx.activeMaterialsDoc = activeMaterialsDoc;
    ctx.baseMaterialsDoc = baseMaterialsDoc;
    ctx.log = log;

    for (size_t i = 0; i < decorations.size(); i++)
    {
        AppendStaticDecorationInstance(decorations[i], i, ctx);
    }
}

QrMaterial EditorSceneRuntime::ResolveDynamicDecorationMaterial(
    QrInstance instance, const EditorAssetSource &assets, const std::string &matName,
    const EditorMaterialParams &params, QrMaterial fallbackMaterial, bool forceEnvBase)
{
    if (instance == nullptr)
    {
        return fallbackMaterial;
    }

    const auto resolve = [&](const std::string &texName) {
        return ResolveOrLoadTexture(instance, assets, texName, false);
    };
    const QrMaterial baked = dynamicMaterialBakes.Get(instance, matName, params, scene,
                                                      textureMaterials, resolve, forceEnvBase);
    if (baked != QR_NO_MATERIAL)
    {
        return baked;
    }

    int32_t index = ResolveOrLoadTexture(instance, assets, params.baseTexture);
    if (index < 0 && !matName.empty())
    {
        index = ResolveOrLoadTexture(instance, assets, matName, true);
    }
    if (index >= 0 && size_t(index) < textureMaterials.size() &&
        textureMaterials[size_t(index)] != QR_NO_MATERIAL)
    {
        return textureMaterials[size_t(index)];
    }
    return fallbackMaterial;
}

void EditorSceneRuntime::UploadDynamicDecorationSectionGeometry(
    const DynamicDecorationFrameContext &frame, const DynamicDecorationSectionReq &req,
    std::vector<QrVertex> &meterVertices)
{
    if (req.vertices == nullptr || req.indices == nullptr)
    {
        return;
    }

    EditorSurface metaSurface;
    metaSurface.textureName = req.matName;
    metaSurface.texture = TextureIndexByName(req.matName);
    metaSurface.kind = req.kind;
    metaSurface.hasAuthoredNormals = req.hasAuthoredNormals;

    const EditorSurfaceEmissionUploadMode emissionMode = ResolveEditorSurfaceEmissionUploadMode(
        scene, metaSurface, req.params, settings.truelight > 0.0f, settings.emissiveNee);
    EditorMaterialParams effectiveParams = req.params;
    if (emissionMode.suppressBaseSurfaceEmission)
    {
        effectiveParams.emissiveEnabled = false;
        effectiveParams.emissiveFactor = 0.0f;
        effectiveParams.emissiveTexture.clear();
    }

    const QrMaterial material = ResolveDynamicDecorationMaterial(
        frame.instance, *frame.assets, req.matName, effectiveParams, frame.fallbackMaterial,
        req.forceEnvBase);

    const bool forceRaster =
        req.params.forceRasterize ||
        std::binary_search(m_uploadedForceRasterizedAliasIds.begin(),
                           m_uploadedForceRasterizedAliasIds.end(), req.aliasInstanceId);
    if (forceRaster)
    {
        const ForceRasterizedBatch batch =
            MakeForceRasterizedBatch(metaSurface, req.params, material,
                                     std::vector<QrVertex>(*req.vertices),
                                     std::vector<uint32_t>(*req.indices));
        if (batch.meterVertices.empty() || batch.indices.empty() || batch.material == QR_NO_MATERIAL)
        {
            return;
        }
        QrRasterizedGeometryUploadInfo rUpload = {};
        rUpload.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT;
        rUpload.vertexCount = uint32_t(batch.meterVertices.size());
        rUpload.pVertices = batch.meterVertices.data();
        rUpload.indexCount = uint32_t(batch.indices.size());
        rUpload.pIndices = batch.indices.data();
        SetIdentityMatrix3x4(rUpload.transform);
        rUpload.color = batch.color;
        rUpload.texCoordScale[0] = batch.texCoordScale.data[0];
        rUpload.texCoordScale[1] = batch.texCoordScale.data[1];
        rUpload.texCoordOffset[0] = batch.texCoordOffset.data[0];
        rUpload.texCoordOffset[1] = batch.texCoordOffset.data[1];
        rUpload.material = batch.material;
        rUpload.pipelineState = batch.pipelineState;
        rUpload.blendFuncSrc = batch.blendFuncSrc;
        rUpload.blendFuncDst = batch.blendFuncDst;
        qrUploadRasterizedGeometry(frame.instance, &rUpload, nullptr, nullptr);
        return;
    }

    QrGeometryUploadInfo upload = {};
    upload.uniqueID = req.uniqueId;
    upload.flags = req.hasAuthoredNormals ? 0u : uint32_t(QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT);
    upload.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
    upload.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    upload.vertexCount = uint32_t(req.vertices->size());
    upload.pVertices = req.vertices->data();
    upload.indexCount = uint32_t(req.indices->size());
    upload.pIndices = req.indices->data();
    upload.layerColors[0] = { 1.0f, 1.0f, 1.0f, 1.0f };
    upload.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    upload.geomMaterial.layerMaterials[0] = material;
    ApplyEditorMaterial(effectiveParams, PassThroughTypeForSurface(req.kind), upload);
    if (!emissionMode.suppressBaseSurfaceEmission)
    {
        upload.flags |= QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT;
    }
    SetIdentityMatrix3x4(upload.transform);
    (void)meterVertices;
    EditorMetersGeometryTransformOnly(upload);
    const QrResult res = qrUploadGeometry(frame.instance, &upload);
    if (res != QR_SUCCESS)
    {
        EmitLog(frame.log, "dynamic decoration upload for '" + req.matName + "': " +
                               std::string(qrGetResultDescription(res)));
    }
}

void EditorSceneRuntime::SubmitDynamicDecorationCutoutBacking(
    QrInstance instance, uint64_t backingUid, bool hasAuthoredNormals,
    const std::vector<QrVertex> &backingVerts, const std::vector<uint32_t> &tracedIndices)
{
    const QrMaterial backingMat = overlayCache.GetCutoutBackingMaterial(instance);
    if (backingMat == QR_NO_MATERIAL || backingVerts.empty() || tracedIndices.empty())
    {
        return;
    }

    QrGeometryUploadInfo backingUpload = {};
    backingUpload.uniqueID = backingUid;
    backingUpload.flags =
        (hasAuthoredNormals ? 0u : uint32_t(QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT)) |
        uint32_t(QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT);
    backingUpload.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
    backingUpload.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    backingUpload.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    backingUpload.vertexCount = uint32_t(backingVerts.size());
    backingUpload.pVertices = backingVerts.data();
    backingUpload.indexCount = uint32_t(tracedIndices.size());
    backingUpload.pIndices = tracedIndices.data();
    backingUpload.layerColors[0] = { 1.0f, 1.0f, 1.0f, 1.0f };
    backingUpload.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    backingUpload.texCoordScale[0] = 1.0f;
    backingUpload.texCoordScale[1] = 1.0f;
    backingUpload.defaultRoughness = 0.9f;
    backingUpload.geomMaterial.layerMaterials[0] = backingMat;
    SetIdentityMatrix3x4(backingUpload.transform);
    EditorMetersGeometryTransformOnly(backingUpload);
    qrUploadGeometry(instance, &backingUpload);
}

void EditorSceneRuntime::UploadDynamicDecorationCutoutBacking(
    QrInstance instance, uint64_t backingUid, bool hasAuthoredNormals,
    const std::vector<QrVertex> &tracedVerts, const std::vector<uint32_t> &tracedIndices,
    std::vector<QrVertex> &meterVertices)
{
    (void)meterVertices;
    if (overlayCache.GetCutoutBackingMaterial(instance) == QR_NO_MATERIAL)
    {
        return;
    }

    std::vector<QrVertex> backingVerts = tracedVerts;
    OffsetEditorVerticesAlongSmoothNormals(backingVerts, tracedIndices, -1.6f);
    SubmitDynamicDecorationCutoutBacking(instance, backingUid, hasAuthoredNormals, backingVerts,
                                         tracedIndices);
}

void EditorSceneRuntime::UploadDynamicMultiSectionTracedAndBacking(
    DynamicDecorationFrameContext &frame, const EditorPreviewModelSection &sec,
    const std::string &matName, const EditorMaterialParams &params, size_t sectionIndex,
    bool promoteToTraced)
{
    if ((sec.isNonTracedOverlay && !promoteToTraced) ||
        IsBaseStageDisabled(sec, params.disabledStagesMask))
    {
        return;
    }

    std::vector<QrVertex> tracedVerts = frame.worldVerts;
    std::vector<uint32_t> tracedIndices = frame.worldIndices;
    if (sec.twoSided)
    {
        AppendTwoSidedBackfaces(tracedVerts, tracedIndices);
    }

    DynamicDecorationSectionReq req;
    req.uniqueId = 0x60000000ull + (uint64_t(frame.decorationIndex) << 8) +
                   uint64_t(sectionIndex & 0xFFu);
    req.aliasInstanceId = frame.aliasInstanceId;
    req.matName = matName;
    req.params = params;
    req.kind = sec.alphaTested ? EditorSurfaceKind::Fence : EditorSurfaceKind::Opaque;
    req.hasAuthoredNormals = sec.hasAuthoredNormals;
    req.forceEnvBase =
        sec.baseStageIndex < sec.stages.size() && sec.stages[sec.baseStageIndex].isEnvironment;
    req.vertices = &tracedVerts;
    req.indices = &tracedIndices;
    UploadDynamicDecorationSectionGeometry(frame, req, frame.meterVertices);

    if (DecorationSectionHasEnabledUnderlay(sec, params.disabledStagesMask))
    {
        const uint64_t backingUid = 0x61000000ull + (uint64_t(frame.decorationIndex) << 8) +
                                    uint64_t(sectionIndex & 0xFFu);
        UploadDynamicDecorationCutoutBacking(frame.instance, backingUid, sec.hasAuthoredNormals,
                                             tracedVerts, tracedIndices, frame.meterVertices);
    }
}

namespace
{

constexpr size_t kParallelDecorationMinCount = 4u;

void PopulateDynamicOverlayUploadInput(const EditorPreviewModelSection &sec,
                                       const EditorMaterialParams &params, bool promoteToTraced,
                                       EditorOverlayUploadInput &ovInput)
{
    ovInput.cutoutUnderlay = sec.cutoutFrameUnderlay;
    ovInput.tracedBase = sec.tracedBase;
    ovInput.metallicEnvBase = sec.metallicEnvBase;
    ovInput.suppressEnvironmentStages = EditorMaterialSuppressesEnvironmentStages(params);
    ovInput.promotedOverlayToTraced =
        promoteToTraced &&
        !(params.type == EditorMaterialType::Water && params.waterKeepOverlays);
    ovInput.twoSided = sec.twoSided;
    ovInput.surfaceLight = sec.surfaceLight;
    ovInput.colorScale = params.baseFactor;
    ovInput.alphaScale = (params.type == EditorMaterialType::Glass) ? params.transparency : 1.0f;
    ovInput.emissiveScale =
        params.emissiveEnabled ? std::max(0.0f, params.emissiveFactor) : 1.0f;
    ovInput.disabledStagesMask = params.disabledStagesMask;
    ovInput.emissiveTextureOverride =
        params.emissiveEnabled ? params.emissiveTexture : std::string();
    ovInput.baseTextureOverride = params.baseTexture;
    ovInput.alphaMatteMode = params.alphaMatteMode;
    ovInput.alphaMatteThreshold = params.alphaMatteThreshold;
    ovInput.alphaMatteSoftness = params.alphaMatteSoftness;
    ovInput.texCoordScale[0] = params.textureScaleU;
    ovInput.texCoordScale[1] = params.textureScaleV;
    ovInput.texCoordOffset[0] = params.textureOffsetU;
    ovInput.texCoordOffset[1] = params.textureOffsetV;
    ovInput.baseStageIndex = sec.baseStageIndex;
    ovInput.firstStage =
        (sec.tracedBase && sec.baseStageIndex < sec.stages.size()) ? (sec.baseStageIndex + 1u) : 0u;
    ovInput.endStage = sec.stages.size();
    ovInput.stages = &sec.stages;
}

} // namespace

void EditorSceneRuntime::UploadDynamicMultiSectionOverlay(
    const DynamicDecorationFrameContext &frame, const EditorPreviewModel &model,
    const EditorPreviewModelSection &sec, const EditorMaterialParams &params, bool promoteToTraced)
{
    if (!sec.usesOverlay || sec.stages.empty())
    {
        return;
    }

    const std::function<QrMaterial(const EditorOverlayMaterialRequest &)> resolveOverlayMat =
        [&](const EditorOverlayMaterialRequest &baseReq) {
            const std::vector<const std::vector<EditorTexture> *> extraLists = {
                &model.surfaceTextures,
                &model.skins,
            };
            EditorOverlayMaterialRequest request = baseReq;
            request.extraTextureLists = &extraLists;
            return overlayCache.GetOverlayStageMaterial(frame.instance, *frame.assets, scene,
                                                        request);
        };

    std::vector<QrVertex> overlayVerts = frame.worldVerts;
    std::vector<uint32_t> overlayIndices = frame.worldIndices;
    DeformEditorAutoSpriteVertices(overlayVerts, overlayIndices, sec.autoSprite, sec.autoSprite2,
                                   *frame.cam);

    EditorOverlayUploadInput ovInput;
    PopulateDynamicOverlayUploadInput(sec, params, promoteToTraced, ovInput);
    ovInput.vertices = &overlayVerts;
    ovInput.indices = &overlayIndices;
    UploadEditorOverlayStageSet(frame.instance, ovInput, *frame.cam, frame.timeSeconds,
                                resolveOverlayMat, &overlayCache.Scratch());
}

void EditorSceneRuntime::UploadDynamicMultiSectionEntry(
    DynamicDecorationFrameContext &frame, const EditorPreviewModel &model,
    const EditorModelDecoration &dec, const EditorPreviewModelSection &sec, size_t sectionIndex,
    const float poseCenter[3])
{
    if (sec.vertices.empty() || sec.indices.empty())
    {
        return;
    }
    const std::string matName = ResolveDecorationSectionMatName(model, sec, dec.skin);
    EditorMaterialParams params;
    if (!ResolveEnabledDecorationMaterial(model, matName, params))
    {
        return;
    }

    TransformDecorationVertices(dec, poseCenter, sec.vertices, frame.cluster, frame.worldVerts);
    frame.worldIndices = sec.indices;

    const EditorWaveDeformParams deform{
        sec.deformWave, sec.deformSpread, sec.deformBase,
        sec.deformAmplitude, sec.deformPhase, sec.deformFrequency,
    };
    DeformEditorWaveVertices(frame.worldVerts, deform, frame.timeSeconds);

    const bool promoteToTraced =
        sec.isNonTracedOverlay && EditorMaterialPromotesOverlayToTraced(params);
    UploadDynamicMultiSectionTracedAndBacking(frame, sec, matName, params, sectionIndex,
                                              promoteToTraced);
    UploadDynamicMultiSectionOverlay(frame, model, sec, params, promoteToTraced);
}

void EditorSceneRuntime::UploadDynamicSingleSkinDecoration(DynamicDecorationFrameContext &frame,
                                                           const EditorModelDecoration &dec,
                                                           const EditorPreviewModel &model,
                                                           const EditorDecorationPoseRef &pose)
{
    const size_t skinIdx =
        std::clamp<size_t>(size_t(std::max(0, dec.skin)), 0, model.skins.size() - 1);
    const std::string &matName = model.skins[skinIdx].name;
    EditorMaterialParams params;
    if (!ResolveEnabledDecorationMaterial(model, matName, params))
    {
        return;
    }

    TransformDecorationVertices(dec, pose.center, *pose.vertices, frame.cluster, frame.worldVerts);
    DynamicDecorationSectionReq req;
    req.uniqueId = 0x60000000ull + (uint64_t(frame.decorationIndex) << 8);
    req.aliasInstanceId = frame.aliasInstanceId;
    req.matName = matName;
    req.params = params;
    req.kind = model.holey ? EditorSurfaceKind::Fence : EditorSurfaceKind::Opaque;
    req.hasAuthoredNormals = true;
    req.forceEnvBase = false;
    req.vertices = &frame.worldVerts;
    req.indices = pose.indices;
    UploadDynamicDecorationSectionGeometry(frame, req, frame.meterVertices);
}

void EditorSceneRuntime::UploadDynamicDecorationInstance(DynamicDecorationFrameContext &frame,
                                                         const EditorModelDecoration &dec,
                                                         size_t index)
{
    if (!dec.enabled || dec.model.empty())
    {
        return;
    }

    const EditorPreviewModel *model =
        GetOrLoadDecorationModel(dec.model, *frame.assets, frame.palette768, nullptr);
    if (model == nullptr)
    {
        return;
    }

    const bool liveDrag = (int32_t(index) == liveDynamicDecorationIndex);
    const bool isAnimated = dec.animate && EditorDecorationModelCanAnimate(*model, dec.frame);
    if (!liveDrag && !isAnimated)
    {
        return;
    }

    const EditorDecorationPoseRef pose = ResolveEditorDecorationPose(
        dec, *model, double(frame.timeSeconds), uint32_t(index + 1u), !isAnimated);
    if (!pose.valid)
    {
        return;
    }

    frame.decorationIndex = index;
    frame.cluster = ResolveDecorationVertexCluster(scene, dec.origin);
    frame.aliasInstanceId = m_baseMaxAliasInstanceId + 1u + uint32_t(index);

    if (HasMultiSectionPoseData(*model, pose))
    {
        for (size_t s = 0; s < pose.sections->size(); s++)
        {
            UploadDynamicMultiSectionEntry(frame, *model, dec, (*pose.sections)[s], s, pose.center);
        }
    }
    else if (HasSingleSkinPoseData(*model, pose))
    {
        UploadDynamicSingleSkinDecoration(frame, dec, *model, pose);
    }
}

size_t EditorSceneRuntime::CollectActiveDynamicDecorations(float timeSeconds,
                                                           const EditorAssetSource &assets,
                                                           const uint8_t *palette768)
{
    size_t activeCount = 0u;
    for (size_t i = 0u; i < decorations.size(); i++)
    {
        const EditorModelDecoration &dec = decorations[i];
        if (!dec.enabled || dec.model.empty())
        {
            continue;
        }
        const EditorPreviewModel *model =
            GetOrLoadDecorationModel(dec.model, assets, palette768, nullptr);
        if (model == nullptr)
        {
            continue;
        }
        const bool liveDrag = (int32_t(i) == liveDynamicDecorationIndex);
        const bool isAnimated = dec.animate && EditorDecorationModelCanAnimate(*model, dec.frame);
        if (!liveDrag && !isAnimated)
        {
            continue;
        }
        const EditorDecorationPoseRef pose = ResolveEditorDecorationPose(
            dec, *model, double(timeSeconds), uint32_t(i + 1u), !isAnimated);
        if (!pose.valid)
        {
            continue;
        }
        if (activeCount >= m_dynDecorationSlots.size())
        {
            m_dynDecorationSlots.emplace_back();
        }
        DynamicDecorationPreparedSlot &slot = m_dynDecorationSlots[activeCount++];
        slot.decorationIndex = i;
        slot.dec = &dec;
        slot.model = model;
        slot.pose = pose;
        slot.cluster = ResolveDecorationVertexCluster(scene, dec.origin);
        slot.aliasInstanceId = m_baseMaxAliasInstanceId + 1u + uint32_t(i);
        slot.isMultiSection = HasMultiSectionPoseData(*model, pose);
        slot.singleActive = false;
        slot.sectionCount = 0u;
    }
    return activeCount;
}

void EditorSceneRuntime::PopulateDynamicMultiSectionMetadata(
    DynamicDecorationPreparedSlot &slot) const
{
    const auto &sections = *slot.pose.sections;
    if (slot.sections.capacity() < sections.size())
    {
        slot.sections.reserve(sections.size());
    }
    for (size_t s = 0u; s < sections.size(); ++s)
    {
        const EditorPreviewModelSection &sec = sections[s];
        if (sec.vertices.empty() || sec.indices.empty())
        {
            continue;
        }
        const std::string matName = ResolveDecorationSectionMatName(*slot.model, sec, slot.dec->skin);
        EditorMaterialParams params;
        if (!ResolveEnabledDecorationMaterial(*slot.model, matName, params))
        {
            continue;
        }
        if (slot.sectionCount >= slot.sections.size())
        {
            slot.sections.emplace_back();
        }
        DynamicDecorationPreparedSection &prep = slot.sections[slot.sectionCount++];
        prep.sectionIndex = s;
        prep.cluster = slot.cluster;
        prep.section = &sec;
        prep.matName = matName;
        prep.params = params;
        prep.promoteToTraced =
            sec.isNonTracedOverlay && EditorMaterialPromotesOverlayToTraced(params);
        prep.uploadTraced = !(sec.isNonTracedOverlay && !prep.promoteToTraced) &&
                            !IsBaseStageDisabled(sec, params.disabledStagesMask);
        prep.uploadBacking =
            prep.uploadTraced && DecorationSectionHasEnabledUnderlay(sec, params.disabledStagesMask);
        prep.uploadOverlay = sec.usesOverlay && !sec.stages.empty();
        prep.deformOverlayAutoSprite = prep.uploadOverlay && (sec.autoSprite || sec.autoSprite2);
    }
}

void EditorSceneRuntime::PrepareDynamicDecorationSlotMetadata(
    DynamicDecorationPreparedSlot &slot) const
{
    slot.sectionCount = 0u;
    slot.singleActive = false;
    if (slot.dec == nullptr || slot.model == nullptr)
    {
        return;
    }
    if (slot.isMultiSection)
    {
        PopulateDynamicMultiSectionMetadata(slot);
        return;
    }
    if (!HasSingleSkinPoseData(*slot.model, slot.pose))
    {
        return;
    }
    const size_t skinIdx =
        std::clamp<size_t>(size_t(std::max(0, slot.dec->skin)), 0, slot.model->skins.size() - 1);
    slot.singleMatName = slot.model->skins[skinIdx].name;
    slot.singleActive =
        ResolveEnabledDecorationMaterial(*slot.model, slot.singleMatName, slot.singleParams);
}

void EditorSceneRuntime::UploadDynamicDecorationFromSlot(
    DynamicDecorationFrameContext &frame, const DynamicDecorationPreparedSlot &slot)
{
    if (slot.dec == nullptr || slot.model == nullptr)
    {
        return;
    }
    frame.decorationIndex = slot.decorationIndex;
    frame.cluster = slot.cluster;
    frame.aliasInstanceId = slot.aliasInstanceId;
    if (slot.isMultiSection)
    {
        for (size_t s = 0u; s < slot.pose.sections->size(); ++s)
        {
            UploadDynamicMultiSectionEntry(frame, *slot.model, *slot.dec, (*slot.pose.sections)[s],
                                           s, slot.pose.center);
        }
    }
    else if (HasSingleSkinPoseData(*slot.model, slot.pose))
    {
        UploadDynamicSingleSkinDecoration(frame, *slot.dec, *slot.model, slot.pose);
    }
}

void EditorSceneRuntime::SubmitPreparedDynamicOverlay(
    const DynamicDecorationFrameContext &frame, const EditorPreviewModel &model,
    const DynamicDecorationPreparedSection &prep)
{
    if (prep.section == nullptr)
    {
        return;
    }
    const EditorPreviewModelSection &sec = *prep.section;
    const std::function<QrMaterial(const EditorOverlayMaterialRequest &)> resolveOverlayMat =
        [&](const EditorOverlayMaterialRequest &baseReq) {
            const std::vector<const std::vector<EditorTexture> *> extraLists = {
                &model.surfaceTextures,
                &model.skins,
            };
            EditorOverlayMaterialRequest request = baseReq;
            request.extraTextureLists = &extraLists;
            return overlayCache.GetOverlayStageMaterial(frame.instance, *frame.assets, scene,
                                                        request);
        };
    EditorOverlayUploadInput ovInput;
    PopulateDynamicOverlayUploadInput(sec, prep.params, prep.promoteToTraced, ovInput);
    ovInput.vertices = prep.deformOverlayAutoSprite ? &prep.overlayVerts : &prep.worldVerts;
    ovInput.indices = prep.deformOverlayAutoSprite ? &prep.overlayIndices : &prep.worldIndices;
    UploadEditorOverlayStageSet(frame.instance, ovInput, *frame.cam, frame.timeSeconds,
                                resolveOverlayMat, &overlayCache.Scratch());
}

void EditorSceneRuntime::SubmitPreparedDynamicMultiSection(
    DynamicDecorationFrameContext &frame, const DynamicDecorationPreparedSlot &slot,
    const DynamicDecorationPreparedSection &prep)
{
    if (prep.section == nullptr || slot.model == nullptr)
    {
        return;
    }
    const EditorPreviewModelSection &sec = *prep.section;
    if (prep.uploadTraced)
    {
        const std::vector<QrVertex> &tracedVerts = sec.twoSided ? prep.tracedVerts : prep.worldVerts;
        const std::vector<uint32_t> &tracedIndices =
            sec.twoSided ? prep.tracedIndices : prep.worldIndices;
        DynamicDecorationSectionReq req;
        req.uniqueId = 0x60000000ull + (uint64_t(slot.decorationIndex) << 8) +
                       uint64_t(prep.sectionIndex & 0xFFu);
        req.aliasInstanceId = slot.aliasInstanceId;
        req.matName = prep.matName;
        req.params = prep.params;
        req.kind = sec.alphaTested ? EditorSurfaceKind::Fence : EditorSurfaceKind::Opaque;
        req.hasAuthoredNormals = sec.hasAuthoredNormals;
        req.forceEnvBase =
            sec.baseStageIndex < sec.stages.size() && sec.stages[sec.baseStageIndex].isEnvironment;
        req.vertices = &tracedVerts;
        req.indices = &tracedIndices;
        UploadDynamicDecorationSectionGeometry(frame, req, frame.meterVertices);
        if (prep.uploadBacking)
        {
            const uint64_t backingUid = 0x61000000ull + (uint64_t(slot.decorationIndex) << 8) +
                                        uint64_t(prep.sectionIndex & 0xFFu);
            SubmitDynamicDecorationCutoutBacking(frame.instance, backingUid, sec.hasAuthoredNormals,
                                                 prep.backingVerts, tracedIndices);
        }
    }
    if (prep.uploadOverlay)
    {
        SubmitPreparedDynamicOverlay(frame, *slot.model, prep);
    }
}

void EditorSceneRuntime::SubmitPreparedDynamicDecoration(
    DynamicDecorationFrameContext &frame, const DynamicDecorationPreparedSlot &slot)
{
    if (slot.model == nullptr)
    {
        return;
    }
    frame.decorationIndex = slot.decorationIndex;
    frame.cluster = slot.cluster;
    frame.aliasInstanceId = slot.aliasInstanceId;
    if (slot.isMultiSection)
    {
        for (size_t s = 0u; s < slot.sectionCount; ++s)
        {
            SubmitPreparedDynamicMultiSection(frame, slot, slot.sections[s]);
        }
        return;
    }
    if (!slot.singleActive || slot.pose.indices == nullptr)
    {
        return;
    }
    DynamicDecorationSectionReq req;
    req.uniqueId = 0x60000000ull + (uint64_t(slot.decorationIndex) << 8);
    req.aliasInstanceId = slot.aliasInstanceId;
    req.matName = slot.singleMatName;
    req.params = slot.singleParams;
    req.kind = slot.model->holey ? EditorSurfaceKind::Fence : EditorSurfaceKind::Opaque;
    req.hasAuthoredNormals = true;
    req.forceEnvBase = false;
    req.vertices = &slot.singleVerts;
    req.indices = slot.pose.indices;
    UploadDynamicDecorationSectionGeometry(frame, req, frame.meterVertices);
}

void EditorSceneRuntime::PrepareDynamicDecorationSectionCpu(
    float timeSeconds, const EditorCameraBasis &cam, const EditorModelDecoration &dec,
    const float poseCenter[3], DynamicDecorationPreparedSection &prep)
{
    if (prep.section == nullptr)
    {
        return;
    }
    const EditorPreviewModelSection &sec = *prep.section;
    TransformDecorationVertices(dec, poseCenter, sec.vertices, prep.cluster, prep.worldVerts);
    prep.worldIndices = sec.indices;
    const EditorWaveDeformParams deform{
        sec.deformWave,      sec.deformSpread, sec.deformBase,
        sec.deformAmplitude, sec.deformPhase,  sec.deformFrequency,
    };
    DeformEditorWaveVertices(prep.worldVerts, deform, timeSeconds);
    if (prep.uploadTraced && sec.twoSided)
    {
        prep.tracedVerts = prep.worldVerts;
        prep.tracedIndices = prep.worldIndices;
        AppendTwoSidedBackfaces(prep.tracedVerts, prep.tracedIndices);
    }
    if (prep.uploadBacking)
    {
        const std::vector<QrVertex> &srcVerts = sec.twoSided ? prep.tracedVerts : prep.worldVerts;
        const std::vector<uint32_t> &srcIndices =
            sec.twoSided ? prep.tracedIndices : prep.worldIndices;
        prep.backingVerts = srcVerts;
        OffsetEditorVerticesAlongSmoothNormals(prep.backingVerts, srcIndices, -1.6f);
    }
    if (prep.deformOverlayAutoSprite)
    {
        prep.overlayVerts = prep.worldVerts;
        prep.overlayIndices = prep.worldIndices;
        DeformEditorAutoSpriteVertices(prep.overlayVerts, prep.overlayIndices, sec.autoSprite,
                                       sec.autoSprite2, cam);
    }
}

void EditorSceneRuntime::PrepareDynamicDecorationSlotCpu(
    float timeSeconds, const EditorCameraBasis &cam, DynamicDecorationPreparedSlot &slot)
{
    if (slot.dec == nullptr)
    {
        return;
    }
    if (!slot.isMultiSection)
    {
        if (slot.singleActive && slot.pose.vertices != nullptr)
        {
            TransformDecorationVertices(*slot.dec, slot.pose.center, *slot.pose.vertices,
                                        slot.cluster, slot.singleVerts);
        }
        return;
    }
    for (size_t s = 0u; s < slot.sectionCount; ++s)
    {
        PrepareDynamicDecorationSectionCpu(timeSeconds, cam, *slot.dec, slot.pose.center,
                                           slot.sections[s]);
    }
}

void EditorSceneRuntime::UploadDynamicDecorations(QrInstance instance,
                                                    const EditorAssetSource &assets,
                                                    const EditorCameraBasis &cam,
                                                    float timeSeconds, QrMaterial fallbackMaterial,
                                                    const EditorRuntimeLogFn &log,
                                                    const uint8_t *palette768)
{
    if (instance == nullptr || decorations.empty())
    {
        return;
    }

    DynamicDecorationFrameContext frame;
    frame.instance = instance;
    frame.assets = &assets;
    frame.cam = &cam;
    frame.timeSeconds = timeSeconds;
    frame.fallbackMaterial = fallbackMaterial;
    frame.log = log;
    frame.palette768 = palette768;

    const size_t activeCount = CollectActiveDynamicDecorations(timeSeconds, assets, palette768);
    if (activeCount < kParallelDecorationMinCount || !EditorIsParallelEnabled())
    {
        for (size_t i = 0u; i < activeCount; ++i)
        {
            UploadDynamicDecorationFromSlot(frame, m_dynDecorationSlots[i]);
        }
        return;
    }
    for (size_t i = 0u; i < activeCount; ++i)
    {
        PrepareDynamicDecorationSlotMetadata(m_dynDecorationSlots[i]);
    }
    EditorParallelFor(uint32_t(activeCount), 1u, [&](uint32_t begin, uint32_t end) {
        for (uint32_t i = begin; i < end; ++i)
        {
            PrepareDynamicDecorationSlotCpu(timeSeconds, cam, m_dynDecorationSlots[i]);
        }
    });
    for (size_t i = 0u; i < activeCount; ++i)
    {
        SubmitPreparedDynamicDecoration(frame, m_dynDecorationSlots[i]);
    }
}


namespace
{

bool HasNonZeroOverlayNormals(const std::vector<QrVertex> &verts)
{
    for (const QrVertex &v : verts)
    {
        const float n2 = v.normal[0] * v.normal[0] + v.normal[1] * v.normal[1] +
                         v.normal[2] * v.normal[2];
        if (n2 > 1.0e-6f)
        {
            return true;
        }
    }
    return false;
}

void AppendPromotedTwoSidedBackfaces(std::vector<QrVertex> &verts, std::vector<uint32_t> &indices)
{
    if (verts.empty() || indices.size() < 3u)
    {
        return;
    }
    const uint32_t base = uint32_t(verts.size());
    const size_t srcVertCount = verts.size();
    const size_t srcIdxCount = indices.size();
    verts.reserve(srcVertCount * 2u);
    for (size_t i = 0; i < srcVertCount; i++)
    {
        QrVertex back = verts[i];
        back.normal[0] = -back.normal[0];
        back.normal[1] = -back.normal[1];
        back.normal[2] = -back.normal[2];
        verts.push_back(back);
    }
    indices.reserve(srcIdxCount * 2u);
    for (size_t i = 0; i + 2u < srcIdxCount; i += 3u)
    {
        indices.push_back(base + indices[i + 0u]);
        indices.push_back(base + indices[i + 2u]);
        indices.push_back(base + indices[i + 1u]);
    }
}

bool OverlayTextureHasCutoutAlpha(const EditorScene &scene, int32_t texIdx)
{
    if (texIdx < 0 || size_t(texIdx) >= scene.textures.size())
    {
        return false;
    }
    const EditorTexture &tex = scene.textures[size_t(texIdx)];
    for (size_t i = 3u; i < tex.rgba.size(); i += 4u)
    {
        if (tex.rgba[i] < 250u)
        {
            return true;
        }
    }
    return false;
}

std::string FindOverlayBaseImageName(const EditorOverlaySurface &surf)
{
    if (surf.baseStageIndex < surf.stages.size() && !surf.stages[surf.baseStageIndex].map.empty())
    {
        return surf.stages[surf.baseStageIndex].map;
    }
    if (surf.firstOverlayStage < surf.stages.size() &&
        !surf.stages[surf.firstOverlayStage].map.empty())
    {
        return surf.stages[surf.firstOverlayStage].map;
    }
    for (const EditorOverlayStage &stage : surf.stages)
    {
        if (!stage.map.empty() && !stage.isLightmap)
        {
            return stage.map;
        }
    }
    return {};
}

bool OverlayStageUsesCutoutOrBlend(const EditorOverlaySurface &surf)
{
    size_t idx = surf.baseStageIndex;
    if (idx >= surf.stages.size())
    {
        idx = surf.firstOverlayStage;
    }
    if (idx >= surf.stages.size())
    {
        return false;
    }
    const EditorOverlayStage &stage = surf.stages[idx];
    return stage.alphaTested || stage.blended;
}

bool HasOverlayShaderOverrideRequiringSplit(const EditorScene &scene,
                                            const EditorOverlayLevelState &overlayState,
                                            size_t mapCount,
                                            const std::vector<int32_t> &overrideMap,
                                            const std::string &wantLowerShader)
{
    for (size_t i = 0; i < mapCount; i++)
    {
        const EditorOverlaySurface &ovSurf = scene.overlaySurfaces[i];
        if (LowerAsciiRuntime(NormalizeEditorAssetPath(ovSurf.shaderName)) != wantLowerShader)
        {
            continue;
        }
        const int32_t matchedOv = (i < overrideMap.size()) ? overrideMap[i] : -1;
        const EditorResolvedOverlayState resolved =
            ResolveEditorOverlayInstanceState(scene, overlayState, i, matchedOv);
        if (!resolved.effectiveVisible || resolved.promoteToTraced ||
            std::fabs(resolved.normalOffset) > 1.0e-4f || resolved.hasEffectiveColor ||
            !resolved.effectiveAllowEmissive ||
            std::fabs(resolved.effectiveEmissiveScale - 1.0f) > 1.0e-4f)
        {
            return true;
        }
    }
    return false;
}

} // namespace

size_t EditorSceneRuntime::BaseOverlaySurfaceCount() const
{
    return m_baseSceneCountsCaptured ? std::min(m_baseOverlaySurfaceCount, scene.overlaySurfaces.size())
                                     : scene.overlaySurfaces.size();
}

void EditorSceneRuntime::RebuildAuthoredDecalCache()
{
    authoredDecalMeshes.resize(overlayState.authoredDecals.size());
    for (size_t i = 0; i < overlayState.authoredDecals.size(); i++)
    {
        BuildEditorAuthoredDecalMesh(scene, overlayState.authoredDecals[i], authoredDecalMeshes[i]);
    }
}

void EditorSceneRuntime::ClearOverlayRuntimeState()
{
    overlayState = {};
    hasSavedOverlays = false;
    authoredDecalMeshes.clear();
}

bool EditorSceneRuntime::ShouldSkipMergedOverlayProxySurface(const EditorSurface &surface) const
{
    if (!surface.isOverlayOnly || overlayState.IsEmpty())
    {
        return false;
    }
    const std::string wantShader = LowerAsciiRuntime(NormalizeEditorAssetPath(surface.textureName));
    const size_t mapCount = BaseOverlaySurfaceCount();
    const std::vector<int32_t> overrideMap =
        MatchEditorOverlayOverrides(scene, overlayState.overrides, mapCount);
    return HasOverlayShaderOverrideRequiringSplit(scene, overlayState, mapCount, overrideMap,
                                                  wantShader);
}

namespace
{

int32_t ResolveFirstCandidateTexture(const std::function<int32_t(const std::string &)> &resolve,
                                     const std::string &baseTexture, const std::string &matName,
                                     const std::string &fallbackImage, std::string &outResolvedName)
{
    const std::string *candidates[3] = { &baseTexture, &matName, &fallbackImage };
    for (const std::string *candidate : candidates)
    {
        if (candidate->empty())
        {
            continue;
        }
        const int32_t idx = resolve(*candidate);
        if (idx >= 0)
        {
            outResolvedName = *candidate;
            return idx;
        }
    }
    outResolvedName.clear();
    return -1;
}

} // namespace

QrMaterial EditorSceneRuntime::ResolvePromotedTracedMaterial(
    QrInstance instance, const EditorAssetSource &assets, const std::string &matName,
    const std::string &fallbackImage, const EditorMaterialParams &params, int32_t &outTexIdx)
{
    const auto resolve = [&](const std::string &texName) {
        return ResolveOrLoadTexture(instance, assets, texName, false);
    };

    std::string resolvedName;
    outTexIdx = ResolveFirstCandidateTexture(resolve, params.baseTexture, matName, fallbackImage,
                                             resolvedName);

    QrMaterial mat =
        materialBakes.Get(instance, matName, params, scene, textureMaterials, resolve);
    if (mat == QR_NO_MATERIAL && !fallbackImage.empty() && fallbackImage != matName)
    {
        mat = materialBakes.Get(instance, fallbackImage, params, scene, textureMaterials, resolve);
    }
    if (mat != QR_NO_MATERIAL || outTexIdx < 0)
    {
        return mat;
    }
    if (!resolvedName.empty())
    {
        ResolveOrLoadTexture(instance, assets, resolvedName, true);
    }
    return size_t(outTexIdx) < textureMaterials.size() ? textureMaterials[size_t(outTexIdx)]
                                                       : QR_NO_MATERIAL;
}

namespace
{

EditorMaterialParams BuildPromotedOverlayEffectiveParams(const EditorMaterialParams &params,
                                                         const EditorResolvedOverlayState &resolved)
{
    EditorMaterialParams effective = params;
    if (!resolved.effectiveAllowEmissive)
    {
        effective.emissiveFactor = 0.0f;
        effective.emissiveTexture.clear();
    }
    else
    {
        effective.emissiveFactor *= std::max(0.0f, resolved.effectiveEmissiveScale);
    }
    if (effective.alphaMatteMode == EditorAlphaMatteMode::None)
    {
        if (resolved.blendMode == EditorOverlayBlendMode::UnmatteBlack)
        {
            effective.alphaMatteMode = EditorAlphaMatteMode::Black;
        }
        else if (resolved.blendMode == EditorOverlayBlendMode::UnmatteWhite)
        {
            effective.alphaMatteMode = EditorAlphaMatteMode::White;
        }
    }
    return effective;
}

bool ShouldUsePromotedMapOverlayCutout(const EditorScene &scene, const EditorOverlaySurface &surf,
                                       const EditorResolvedOverlayState &resolved,
                                       const EditorMaterialParams &effectiveParams, int32_t texIdx)
{
    if (effectiveParams.alphaMatteMode != EditorAlphaMatteMode::None ||
        resolved.blendMode == EditorOverlayBlendMode::Alpha ||
        resolved.blendMode == EditorOverlayBlendMode::Cutout ||
        resolved.blendMode == EditorOverlayBlendMode::UnmatteBlack ||
        resolved.blendMode == EditorOverlayBlendMode::UnmatteWhite)
    {
        return true;
    }
    if (resolved.blendMode == EditorOverlayBlendMode::Inherit &&
        OverlayStageUsesCutoutOrBlend(surf))
    {
        return true;
    }
    return OverlayTextureHasCutoutAlpha(scene, texIdx);
}

bool IsPromotedAuthoredDecalUploadable(const EditorAuthoredDecal &decal,
                                       const EditorAuthoredDecalMesh &mesh,
                                       const EditorResolvedOverlayState &resolved)
{
    return resolved.effectiveVisible && decal.promoteToTraced && decal.opacity > 1.0e-4f &&
           !decal.texture.empty() && mesh.valid && !mesh.vertices.empty() &&
           !mesh.indices.empty();
}

struct PromotedOverlaySubmitDesc
{
    uint64_t uniqueId = 0;
    const std::vector<QrVertex> &verts;
    const std::vector<uint32_t> &indices;
    QrMaterial material = QR_NO_MATERIAL;
    const EditorMaterialParams &effectiveParams;
    bool useCutout = false;
    const float *effectiveColor = nullptr;
};

void SubmitPromotedOverlayGeometry(QrInstance instance, const PromotedOverlaySubmitDesc &desc,
                                   std::vector<QrVertex> &meterVertices)
{
    const QrGeometryPassThroughType passThrough =
        desc.useCutout ? QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED
                       : QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    QrGeometryUploadInfo upload = {};
    upload.uniqueID = desc.uniqueId;
    upload.flags = HasNonZeroOverlayNormals(desc.verts)
                       ? 0u
                       : uint32_t(QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT);
    upload.geomType = QR_GEOMETRY_TYPE_STATIC;
    upload.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    upload.vertexCount = uint32_t(desc.verts.size());
    upload.pVertices = desc.verts.data();
    upload.indexCount = uint32_t(desc.indices.size());
    upload.pIndices = desc.indices.data();
    upload.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    upload.geomMaterial.layerMaterials[0] = desc.material;
    ApplyEditorMaterial(desc.effectiveParams, passThrough, upload);
    upload.layerColors[0].data[0] *= std::max(0.0f, desc.effectiveColor[0]);
    upload.layerColors[0].data[1] *= std::max(0.0f, desc.effectiveColor[1]);
    upload.layerColors[0].data[2] *= std::max(0.0f, desc.effectiveColor[2]);
    SetIdentityMatrix3x4(upload.transform);
    EditorMetersGeometry(upload, meterVertices);
    qrUploadGeometry(instance, &upload);
}

} // namespace

void EditorSceneRuntime::UploadPromotedSingleMapOverlay(QrInstance instance,
                                                        const EditorAssetSource &assets,
                                                        QrMaterial fallbackMaterial,
                                                        size_t overlayIndex,
                                                        const EditorResolvedOverlayState &resolved,
                                                        std::vector<QrVertex> &meterVertices)
{
    const EditorOverlaySurface &surf = scene.overlaySurfaces[overlayIndex];
    if (surf.vertices.empty() || surf.indices.empty())
    {
        return;
    }

    const int32_t matIdx = materials.IndexOf(surf.shaderName);
    const EditorMaterialParams params =
        (matIdx >= 0) ? materials.At(size_t(matIdx))
                      : DefaultMaterialParamsFor(surf.shaderName, &assets);
    if (!params.enabled)
    {
        return;
    }

    const EditorMaterialParams effectiveParams =
        BuildPromotedOverlayEffectiveParams(params, resolved);
    const std::string fallbackImage = FindOverlayBaseImageName(surf);
    int32_t texIdx = -1;
    QrMaterial mat = ResolvePromotedTracedMaterial(instance, assets, surf.shaderName, fallbackImage,
                                                   effectiveParams, texIdx);
    if (mat == QR_NO_MATERIAL)
    {
        mat = fallbackMaterial;
    }

    std::vector<QrVertex> verts = surf.vertices;
    std::vector<uint32_t> indices = surf.indices;
    if (std::fabs(resolved.normalOffset) > 1.0e-4f)
    {
        OffsetEditorVerticesAlongSmoothNormals(verts, indices, resolved.normalOffset);
    }
    const EditorTexture *tex = FindEditorSceneTextureByName(scene, surf.shaderName);
    if (surf.twoSided || (tex != nullptr && tex->twoSided))
    {
        AppendPromotedTwoSidedBackfaces(verts, indices);
    }

    const bool useCutout =
        ShouldUsePromotedMapOverlayCutout(scene, surf, resolved, effectiveParams, texIdx);
    const PromotedOverlaySubmitDesc desc{
        0x200000000ull + uint64_t(overlayIndex) + 1u, verts, indices, mat, effectiveParams,
        useCutout, resolved.effectiveColor,
    };
    SubmitPromotedOverlayGeometry(instance, desc, meterVertices);
}

void EditorSceneRuntime::UploadPromotedSingleAuthoredDecal(QrInstance instance,
                                                           const EditorAssetSource &assets,
                                                           QrMaterial fallbackMaterial,
                                                           size_t decalIndex,
                                                           std::vector<QrVertex> &meterVertices)
{
    if (decalIndex >= overlayState.authoredDecals.size() ||
        decalIndex >= authoredDecalMeshes.size())
    {
        return;
    }
    const EditorAuthoredDecal &decal = overlayState.authoredDecals[decalIndex];
    const EditorAuthoredDecalMesh &mesh = authoredDecalMeshes[decalIndex];
    const EditorResolvedOverlayState resolved =
        ResolveEditorAuthoredDecalState(overlayState, decalIndex);
    if (!IsPromotedAuthoredDecalUploadable(decal, mesh, resolved))
    {
        return;
    }

    const int32_t matIdx = materials.IndexOf(decal.texture);
    const EditorMaterialParams params =
        (matIdx >= 0) ? materials.At(size_t(matIdx))
                      : DefaultMaterialParamsFor(decal.texture, &assets);
    if (!params.enabled)
    {
        return;
    }

    const EditorMaterialParams effectiveParams =
        BuildPromotedOverlayEffectiveParams(params, resolved);
    int32_t texIdx = -1;
    QrMaterial mat = ResolvePromotedTracedMaterial(instance, assets, decal.texture, decal.texture,
                                                   effectiveParams, texIdx);
    if (mat == QR_NO_MATERIAL)
    {
        mat = fallbackMaterial;
    }

    const bool useCutout = effectiveParams.alphaMatteMode != EditorAlphaMatteMode::None ||
                           decal.blendMode == EditorOverlayBlendMode::Alpha ||
                           decal.blendMode == EditorOverlayBlendMode::Cutout ||
                           decal.blendMode == EditorOverlayBlendMode::UnmatteBlack ||
                           decal.blendMode == EditorOverlayBlendMode::UnmatteWhite ||
                           OverlayTextureHasCutoutAlpha(scene, texIdx);
    const PromotedOverlaySubmitDesc desc{
        0x280000000ull + uint64_t(decalIndex) + 1u, mesh.vertices, mesh.indices, mat,
        effectiveParams, useCutout, resolved.effectiveColor,
    };
    SubmitPromotedOverlayGeometry(instance, desc, meterVertices);
}

void EditorSceneRuntime::UploadPromotedOverlayGeometries(QrInstance instance,
                                                         const EditorAssetSource &assets,
                                                         QrMaterial fallbackMaterial,
                                                         std::vector<QrVertex> &meterVertices)
{
    const size_t mapCount = BaseOverlaySurfaceCount();
    if (mapCount > 0u)
    {
        const std::vector<int32_t> overrideMap =
            MatchEditorOverlayOverrides(scene, overlayState.overrides, mapCount);
        for (size_t i = 0; i < mapCount; i++)
        {
            const EditorOverlaySurface &surf = scene.overlaySurfaces[i];
            if (surf.tracedBase)
            {
                continue;
            }
            const int32_t matchedOv = (i < overrideMap.size()) ? overrideMap[i] : -1;
            const EditorResolvedOverlayState resolved =
                ResolveEditorOverlayInstanceState(scene, overlayState, i, matchedOv);
            if (!resolved.effectiveVisible || resolved.opacity <= 1.0e-4f)
            {
                continue;
            }
            bool shouldUpload = resolved.promoteToTraced;
            if (!shouldUpload && !overlayState.IsEmpty())
            {
                const int32_t matIdx = materials.IndexOf(surf.shaderName);
                const EditorMaterialParams matParams = (matIdx >= 0)
                                                           ? materials.At(size_t(matIdx))
                                                           : DefaultMaterialParamsFor(
                                                                 surf.shaderName, &assets);
                const bool matPromotes = EditorMaterialPromotesOverlayToTraced(matParams);
                if (matPromotes)
                {
                    const std::string wantShader =
                        LowerAsciiRuntime(NormalizeEditorAssetPath(surf.shaderName));
                    shouldUpload = HasOverlayShaderOverrideRequiringSplit(
                        scene, overlayState, mapCount, overrideMap, wantShader);
                }
            }
            if (shouldUpload)
            {
                UploadPromotedSingleMapOverlay(instance, assets, fallbackMaterial, i, resolved,
                                               meterVertices);
            }
        }
    }

    if (authoredDecalMeshes.size() != overlayState.authoredDecals.size())
    {
        RebuildAuthoredDecalCache();
    }
    for (size_t i = 0; i < overlayState.authoredDecals.size(); i++)
    {
        UploadPromotedSingleAuthoredDecal(instance, assets, fallbackMaterial, i, meterVertices);
    }
}

namespace
{

constexpr EditorEntityCategory kLevelEntityPriorityOrder[] = {
    EditorEntityCategory::LightFixture,
    EditorEntityCategory::Environment,
    EditorEntityCategory::MoveableProp,
    EditorEntityCategory::ItemWeapon,
    EditorEntityCategory::CharacterMonster,
};

uint64_t HashLevelEntityModelKey(const std::string &path)
{
    uint64_t h = 14695981039346656037ull;
    for (unsigned char c : path)
    {
        h ^= uint64_t(std::tolower(c));
        h *= 1099511628211ull;
    }
    return h | (1ull << 62u);
}

std::string NormalizeSkinToken(std::string_view raw)
{
    std::string s = LowerAsciiRuntime(NormalizeEditorAssetPath(raw));
    if (s.rfind("skins/", 0u) == 0u)
    {
        s.erase(0u, 6u);
    }
    if (s.size() > 5u && s.compare(s.size() - 5u, 5u, ".skin") == 0)
    {
        s.resize(s.size() - 5u);
    }
    return s;
}

int32_t ResolveLevelEntitySkinIndex(const EditorPreviewModel &model, std::string_view skinName)
{
    if (skinName.empty() || model.skinPresets.empty())
    {
        return 0;
    }
    const std::string wantExact = LowerAsciiRuntime(NormalizeEditorAssetPath(skinName));
    const std::string wantNorm = NormalizeSkinToken(skinName);
    for (size_t i = 0u; i < model.skinPresets.size(); ++i)
    {
        const std::string presetLower =
            LowerAsciiRuntime(NormalizeEditorAssetPath(model.skinPresets[i].name));
        if (presetLower == wantExact || NormalizeSkinToken(presetLower) == wantNorm)
        {
            return int32_t(i);
        }
    }
    return 0;
}

struct LevelEntityResolvedPose
{
    size_t frameIndex = 0u;
    size_t groupPoseIndex = 0u;
    bool usingGroupPose = false;
    const std::vector<QrVertex> *vertices = nullptr;
    const std::vector<uint32_t> *indices = nullptr;
    const std::vector<EditorPreviewModelSection> *sections = nullptr;
    const std::vector<EditorPreviewModelJointPose> *baseJoints = nullptr;
    const std::vector<EditorPreviewModelJointPose> *animJoints = nullptr;
};

LevelEntityResolvedPose SelectLevelEntityModelPose(const EditorPreviewModel &model,
                                                   std::string_view animName, float timeSeconds,
                                                   bool animate)
{
    LevelEntityResolvedPose out;
    if (model.frames.empty())
    {
        return out;
    }
    if (!animName.empty())
    {
        const std::string want = LowerAsciiRuntime(animName);
        for (size_t i = 0u; i < model.frames.size(); ++i)
        {
            if (LowerAsciiRuntime(model.frames[i].name) == want)
            {
                out.frameIndex = i;
                break;
            }
        }
    }
    const EditorPreviewModelFrame &frame = model.frames[out.frameIndex];
    out.baseJoints = !model.frames[0].joints.empty() ? &model.frames[0].joints : &frame.joints;
    if (animate && !frame.groupPoses.empty())
    {
        double total = 0.0;
        for (const EditorPreviewModelGroupPose &gp : frame.groupPoses)
        {
            total += std::max(0.01, double(gp.intervalSeconds));
        }
        double t = total > 0.0 ? std::fmod(std::max(0.0, double(timeSeconds)), total) : 0.0;
        size_t chosen = 0u;
        for (size_t i = 0u; i < frame.groupPoses.size(); ++i)
        {
            const double step = std::max(0.01, double(frame.groupPoses[i].intervalSeconds));
            if (t < step)
            {
                chosen = i;
                break;
            }
            t -= step;
        }
        const EditorPreviewModelGroupPose &gp = frame.groupPoses[chosen];
        out.usingGroupPose = true;
        out.groupPoseIndex = chosen;
        out.vertices = &gp.vertices;
        out.indices = &gp.indices;
        out.sections = &gp.sections;
        out.animJoints = !gp.joints.empty() ? &gp.joints : &frame.joints;
        return out;
    }
    if (!frame.groupPoses.empty())
    {
        const EditorPreviewModelGroupPose &gp = frame.groupPoses[0];
        out.usingGroupPose = true;
        out.groupPoseIndex = 0u;
        out.vertices = &gp.vertices;
        out.indices = &gp.indices;
        out.sections = &gp.sections;
        out.animJoints = !gp.joints.empty() ? &gp.joints : &frame.joints;
        return out;
    }
    out.vertices = &frame.vertices;
    out.indices = &frame.indices;
    out.sections = &frame.sections;
    out.animJoints = &frame.joints;
    return out;
}

void Mat3Mul(const float a[3][3], const float b[3][3], float out[3][3])
{
    for (int r = 0; r < 3; ++r)
    {
        for (int c = 0; c < 3; ++c)
        {
            out[r][c] = a[r][0] * b[0][c] + a[r][1] * b[1][c] + a[r][2] * b[2][c];
        }
    }
}

void Mat3TransposeMul(const float a[3][3], const float b[3][3], float out[3][3])
{
    for (int r = 0; r < 3; ++r)
    {
        for (int c = 0; c < 3; ++c)
        {
            out[r][c] = a[0][r] * b[0][c] + a[1][r] * b[1][c] + a[2][r] * b[2][c];
        }
    }
}

void Mat3MulTranspose(const float a[3][3], const float b[3][3], float out[3][3])
{
    for (int r = 0; r < 3; ++r)
    {
        for (int c = 0; c < 3; ++c)
        {
            out[r][c] = a[r][0] * b[c][0] + a[r][1] * b[c][1] + a[r][2] * b[c][2];
        }
    }
}

void Mat3MulVec(const float m[3][3], const float v[3], float out[3])
{
    for (int r = 0; r < 3; ++r)
    {
        out[r] = m[r][0] * v[0] + m[r][1] * v[1] + m[r][2] * v[2];
    }
}

void Mat3TransposeMulVec(const float m[3][3], const float v[3], float out[3])
{
    for (int r = 0; r < 3; ++r)
    {
        out[r] = m[0][r] * v[0] + m[1][r] * v[1] + m[2][r] * v[2];
    }
}

const EditorPreviewModelJointPose *FindJointPoseByName(
    const std::vector<EditorPreviewModelJointPose> &joints, std::string_view jointName)
{
    const std::string want = LowerAsciiRuntime(jointName);
    for (const EditorPreviewModelJointPose &jp : joints)
    {
        if (LowerAsciiRuntime(jp.name) == want)
        {
            return &jp;
        }
    }
    return nullptr;
}

void TransformRawPartVerticesToWorld(const float rotation[3][3], float scale,
                                     const float origin[3], const std::vector<QrVertex> &src,
                                     std::vector<QrVertex> &dst)
{
    dst = src;
    for (QrVertex &v : dst)
    {
        const float lx = v.position[0];
        const float ly = v.position[1];
        const float lz = v.position[2];
        for (int row = 0; row < 3; ++row)
        {
            v.position[row] = origin[row] +
                              scale * (rotation[row][0] * lx + rotation[row][1] * ly +
                                       rotation[row][2] * lz);
        }
        const float nx = v.normal[0];
        const float ny = v.normal[1];
        const float nz = v.normal[2];
        float wn[3] = {};
        for (int row = 0; row < 3; ++row)
        {
            wn[row] = rotation[row][0] * nx + rotation[row][1] * ny + rotation[row][2] * nz;
        }
        const float nlen = std::sqrt(wn[0] * wn[0] + wn[1] * wn[1] + wn[2] * wn[2]);
        if (nlen > 1.0e-6f)
        {
            v.normal[0] = wn[0] / nlen;
            v.normal[1] = wn[1] / nlen;
            v.normal[2] = wn[2] / nlen;
        }
    }
}

void BuildPartTransform3x4(const float rotation[3][3], float scale, const float origin[3],
                           QrTransform &out)
{
    for (int r = 0; r < 3; ++r)
    {
        for (int c = 0; c < 3; ++c)
        {
            out.matrix[r][c] = rotation[r][c] * scale;
        }
        out.matrix[r][3] = origin[r];
    }
}

bool RayIntersectTriangleMT(const float orig[3], const float dir[3], const float v0[3],
                            const float v1[3], const float v2[3], float &outT)
{
    const float e1[3] = { v1[0] - v0[0], v1[1] - v0[1], v1[2] - v0[2] };
    const float e2[3] = { v2[0] - v0[0], v2[1] - v0[1], v2[2] - v0[2] };
    const float p[3] = {
        dir[1] * e2[2] - dir[2] * e2[1],
        dir[2] * e2[0] - dir[0] * e2[2],
        dir[0] * e2[1] - dir[1] * e2[0],
    };
    const float det = e1[0] * p[0] + e1[1] * p[1] + e1[2] * p[2];
    if (std::fabs(det) < 1.0e-7f)
    {
        return false;
    }
    const float invDet = 1.0f / det;
    const float tvec[3] = { orig[0] - v0[0], orig[1] - v0[1], orig[2] - v0[2] };
    const float u = (tvec[0] * p[0] + tvec[1] * p[1] + tvec[2] * p[2]) * invDet;
    if (u < 0.0f || u > 1.0f)
    {
        return false;
    }
    const float q[3] = {
        tvec[1] * e1[2] - tvec[2] * e1[1],
        tvec[2] * e1[0] - tvec[0] * e1[2],
        tvec[0] * e1[1] - tvec[1] * e1[0],
    };
    const float v = (dir[0] * q[0] + dir[1] * q[1] + dir[2] * q[2]) * invDet;
    if (v < 0.0f || u + v > 1.0f)
    {
        return false;
    }
    const float t = (e2[0] * q[0] + e2[1] * q[1] + e2[2] * q[2]) * invDet;
    if (t <= 1.0e-4f)
    {
        return false;
    }
    outT = t;
    return true;
}

bool TestTransformedMeshRayHit(const std::vector<QrVertex> &verts,
                               const std::vector<uint32_t> &indices, const float orig[3],
                               const float dir[3], float &ioBestDist)
{
    bool any = false;
    const size_t triCount = indices.size() / 3u;
    for (size_t t = 0u; t < triCount; ++t)
    {
        const uint32_t i0 = indices[t * 3u + 0u];
        const uint32_t i1 = indices[t * 3u + 1u];
        const uint32_t i2 = indices[t * 3u + 2u];
        if (i0 >= verts.size() || i1 >= verts.size() || i2 >= verts.size())
        {
            continue;
        }
        float dist = 0.0f;
        if (RayIntersectTriangleMT(orig, dir, verts[i0].position, verts[i1].position,
                                   verts[i2].position, dist) &&
            dist < ioBestDist)
        {
            ioBestDist = dist;
            any = true;
        }
    }
    return any;
}

} // namespace

bool ComputeEditorJointDeltaTransform(
    const std::vector<EditorPreviewModelJointPose> &baseJoints,
    const std::vector<EditorPreviewModelJointPose> &animJoints,
    std::string_view jointName,
    const float rootOrigin[3], const float rootRotation[3][3],
    float ioOrigin[3], float ioRotation[3][3])
{
    if (jointName.empty() || baseJoints.empty() || animJoints.empty())
    {
        return false;
    }
    const EditorPreviewModelJointPose *j0 = FindJointPoseByName(baseJoints, jointName);
    const EditorPreviewModelJointPose *j1 = FindJointPoseByName(animJoints, jointName);
    if (j0 == nullptr || j1 == nullptr)
    {
        return false;
    }

    float rDelta[3][3] = {};
    Mat3MulTranspose(j1->rotation, j0->rotation, rDelta);

    const float worldOffset[3] = {
        ioOrigin[0] - rootOrigin[0],
        ioOrigin[1] - rootOrigin[1],
        ioOrigin[2] - rootOrigin[2],
    };
    float rPos[3] = {};
    Mat3TransposeMulVec(rootRotation, worldOffset, rPos);
    float rRot[3][3] = {};
    Mat3TransposeMul(rootRotation, ioRotation, rRot);

    const float fromJ0[3] = {
        rPos[0] - j0->origin[0],
        rPos[1] - j0->origin[1],
        rPos[2] - j0->origin[2],
    };
    float rotated[3] = {};
    Mat3MulVec(rDelta, fromJ0, rotated);
    const float rPosAnim[3] = {
        j1->origin[0] + rotated[0],
        j1->origin[1] + rotated[1],
        j1->origin[2] + rotated[2],
    };
    float rRotAnim[3][3] = {};
    Mat3Mul(rDelta, rRot, rRotAnim);

    float worldAnimOffset[3] = {};
    Mat3MulVec(rootRotation, rPosAnim, worldAnimOffset);
    ioOrigin[0] = rootOrigin[0] + worldAnimOffset[0];
    ioOrigin[1] = rootOrigin[1] + worldAnimOffset[1];
    ioOrigin[2] = rootOrigin[2] + worldAnimOffset[2];
    Mat3Mul(rootRotation, rRotAnim, ioRotation);
    return true;
}

struct EditorSceneRuntime::LevelEntityPartTransform
{
    float origin[3] = {};
    float rotation[3][3] = {};
    float scale = 1.0f;
    bool flipWinding = false;
    bool hasAuthoredNormals = false;
    int32_t skinIndex = 0;
    const EditorPreviewModel *model = nullptr;
    LevelEntityResolvedPose pose;
    uint64_t modelHash = 0u;
};

struct EditorSceneRuntime::LevelEntityUploadState
{
    DynamicDecorationFrameContext frame;
    StaticDecorationBatchContext regCtx;
    const EditorLevelEntityPreviewOptions *options = nullptr;
    uint32_t uploadedGeoms = 0u;
    int32_t dtalBudget = 0;
    uint64_t nextDtalId = 0x76000000ull;
    std::vector<QrVertex> worldVerts;
    std::vector<uint32_t> worldIndices;
    std::vector<QrVertex> overlayVerts;
    std::vector<uint32_t> overlayIndices;
    const std::vector<EditorPreviewModelJointPose> *rootBaseJoints = nullptr;
    const std::vector<EditorPreviewModelJointPose> *rootAnimJoints = nullptr;
    const EditorPreviewModelSection *activeSec = nullptr;
    std::string activeMatName;
    EditorMaterialParams activeParams;
    size_t activeSecIdx = 0u;
};

struct EditorSceneRuntime::LevelEntityPickState
{
    const float *origin = nullptr;
    const float *direction = nullptr;
    const EditorAssetSource *assets = nullptr;
    float timeSeconds = 0.0f;
    bool animate = false;
    const uint8_t *palette768 = nullptr;
    const std::vector<EditorPreviewModelJointPose> *rootBaseJoints = nullptr;
    const std::vector<EditorPreviewModelJointPose> *rootAnimJoints = nullptr;
    EditorLevelEntityPickHit best;
    float bestDist = 1.0e30f;
    std::vector<QrVertex> worldVerts;
};

namespace
{

void SwapTriangleWinding(std::vector<uint32_t> &indices)
{
    for (size_t t = 0u; t + 2u < indices.size(); t += 3u)
    {
        std::swap(indices[t + 1u], indices[t + 2u]);
    }
}

float ComputeMat3Determinant(const float m[3][3])
{
    return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
           m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
           m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
}

bool ShouldProcessLevelEntity(const EditorLevelEntity &ent, uint32_t categoryMask)
{
    if (!ent.isDynamic || ent.bakedIntoWorld || ent.parts.empty())
    {
        return false;
    }
    return (categoryMask & (1u << uint32_t(ent.category))) != 0u;
}

void ApplyPartJointAndWinding(const EditorLevelEntity &ent, size_t partIdx,
                              const std::vector<EditorPreviewModelJointPose> *rootBase,
                              const std::vector<EditorPreviewModelJointPose> *rootAnim,
                              float outOrigin[3], float outRot[3][3], bool &outFlipWinding)
{
    const EditorLevelEntityPart &part = ent.parts[partIdx];
    std::copy_n(part.origin, 3, outOrigin);
    std::memcpy(outRot, part.rotation, sizeof(part.rotation));
    if (partIdx > 0u && !part.bindJoint.empty() && rootBase != nullptr && rootAnim != nullptr)
    {
        ComputeEditorJointDeltaTransform(*rootBase, *rootAnim, part.bindJoint, ent.origin,
                                         ent.rotation, outOrigin, outRot);
    }
    outFlipWinding = (ComputeMat3Determinant(outRot) < 0.0f) ^ (part.scale < 0.0f);
}

bool ShouldUploadLevelEntityTracedSection(const EditorPreviewModelSection &sec,
                                          const EditorMaterialParams &params, bool promoteToTraced)
{
    if (sec.isNonTracedOverlay && !promoteToTraced)
    {
        return false;
    }
    return !IsBaseStageDisabled(sec, params.disabledStagesMask);
}

void RecordLevelEntityPickHit(const EditorLevelEntity &ent, size_t partIdx, int32_t entIdx,
                              int32_t secIdx, float dist, const std::string &matName,
                              EditorLevelEntityPickHit &best)
{
    const EditorLevelEntityPart &part = ent.parts[partIdx];
    best.hit = true;
    best.entityIndex = entIdx;
    best.partIndex = int32_t(partIdx);
    best.sectionIndex = secIdx;
    best.distance = dist;
    best.materialName = matName;
    best.linkedLightEntityName = !part.linkedLightEntityName.empty()
                                     ? part.linkedLightEntityName
                                     : ent.linkedLightEntityName;
}

} // namespace

void EditorSceneRuntime::ResolveLevelEntityRootJoints(
    const RootJointLookup &lookup,
    const std::vector<EditorPreviewModelJointPose> *&outBase,
    const std::vector<EditorPreviewModelJointPose> *&outAnim)
{
    outBase = nullptr;
    outAnim = nullptr;
    const EditorLevelEntity &ent = *lookup.ent;
    if (ent.parts.empty() || ent.parts[0].modelPath.empty())
    {
        return;
    }
    const EditorPreviewModel *rootModel =
        GetOrLoadDecorationModel(ent.parts[0].modelPath, *lookup.assets, lookup.palette768, nullptr);
    if (rootModel == nullptr)
    {
        return;
    }
    const LevelEntityResolvedPose rootPose =
        SelectLevelEntityModelPose(*rootModel, ent.parts[0].animName, lookup.timeSeconds,
                                   lookup.animate);
    outBase = rootPose.baseJoints;
    outAnim = rootPose.animJoints;
}

void EditorSceneRuntime::UploadLevelEntitySectionOverlay(LevelEntityUploadState &state,
                                                         const EditorPreviewModel &model,
                                                         bool promoteToTraced)
{
    const EditorPreviewModelSection &sec = *state.activeSec;
    const std::function<QrMaterial(const EditorOverlayMaterialRequest &)> resolveOverlayMat =
        [&](const EditorOverlayMaterialRequest &base) {
            const std::vector<const std::vector<EditorTexture> *> extraLists = {
                &model.surfaceTextures,
                &model.skins,
            };
            EditorOverlayMaterialRequest request = base;
            request.extraTextureLists = &extraLists;
            return overlayCache.GetOverlayStageMaterial(state.frame.instance, *state.frame.assets,
                                                        scene, request);
        };
    EditorOverlayUploadInput ovInput;
    PopulateDynamicOverlayUploadInput(sec, state.activeParams, promoteToTraced, ovInput);
    if (sec.autoSprite || sec.autoSprite2)
    {
        state.overlayVerts = state.worldVerts;
        state.overlayIndices = state.worldIndices;
        DeformEditorAutoSpriteVertices(state.overlayVerts, state.overlayIndices, sec.autoSprite,
                                       sec.autoSprite2, *state.frame.cam);
        ovInput.vertices = &state.overlayVerts;
        ovInput.indices = &state.overlayIndices;
    }
    else
    {
        ovInput.vertices = &state.worldVerts;
        ovInput.indices = &state.worldIndices;
    }
    UploadEditorOverlayStageSet(state.frame.instance, ovInput, *state.frame.cam,
                                state.frame.timeSeconds, resolveOverlayMat,
                                &overlayCache.Scratch());
}

void EditorSceneRuntime::TryBuildLevelEntitySectionDtal(LevelEntityUploadState &state,
                                                        const LevelEntityPartTransform &xf,
                                                        bool forceEnvBase, EditorSurfaceKind kind,
                                                        bool hasAuthoredNormals)
{
    if (state.options->outDynamicDtalLights == nullptr || state.dtalBudget <= 0)
    {
        return;
    }
    const EditorMaterialParams &params = state.activeParams;
    if (!params.emissiveEnabled || params.emissiveFactor <= 0.0f || settings.truelight <= 0.0f ||
        !settings.emissiveNee)
    {
        return;
    }
    EditorSurface metaSurface;
    metaSurface.textureName = state.activeMatName;
    metaSurface.texture = TextureIndexByName(state.activeMatName);
    metaSurface.kind = kind;
    metaSurface.hasAuthoredNormals = hasAuthoredNormals;
    const EditorSurfaceEmissionUploadMode emMode =
        ResolveEditorSurfaceEmissionUploadMode(scene, metaSurface, params, true, true);
    if (emMode.suppressBaseSurfaceEmission)
    {
        return;
    }
    const QrMaterial dynMat = ResolveDynamicDecorationMaterial(
        state.frame.instance, *state.frame.assets, state.activeMatName, params,
        state.frame.fallbackMaterial, forceEnvBase);
    QrTransform localToWorld = {};
    BuildPartTransform3x4(xf.rotation, xf.scale, xf.origin, localToWorld);
    EditorDynamicMeshDtalRequest dtalReq;
    dtalReq.settings = &settings;
    dtalReq.params = &params;
    dtalReq.lightMaterial = dynMat;
    dtalReq.emission = MaterialEmissionOf(dynMat);
    dtalReq.vertices = &state.activeSec->vertices;
    dtalReq.indices = &state.activeSec->indices;
    dtalReq.cluster = state.frame.cluster;
    dtalReq.budgetRemaining = &state.dtalBudget;
    dtalReq.nextUniqueId = &state.nextDtalId;
    dtalReq.modelKey = xf.modelHash ^ (uint64_t(state.activeSecIdx) << 32u);
    dtalReq.skin = uint32_t(std::max(0, xf.skinIndex));
    dtalReq.frame = uint32_t(xf.pose.frameIndex * 256u + xf.pose.groupPoseIndex);
    dtalReq.modelTransform = &localToWorld;
    BuildEditorDynamicMeshAreaLights(dtalReq, *state.options->outDynamicDtalLights);
}

void EditorSceneRuntime::UploadLevelEntityTracedSection(LevelEntityUploadState &state,
                                                        size_t entIdx, size_t partIdx,
                                                        const LevelEntityPartTransform &xf)
{
    const EditorPreviewModelSection &sec = *state.activeSec;
    if (sec.twoSided)
    {
        AppendTwoSidedBackfaces(state.worldVerts, state.worldIndices);
    }
    const uint64_t partBits =
        (uint64_t(entIdx & 0xFFu) << 16u) + (uint64_t(partIdx & 0xFFu) << 8u) +
        uint64_t(state.activeSecIdx & 0xFFu);
    DynamicDecorationSectionReq req;
    req.uniqueId = 0x74000000ull + partBits;
    req.matName = state.activeMatName;
    req.params = state.activeParams;
    req.kind = sec.alphaTested ? EditorSurfaceKind::Fence : EditorSurfaceKind::Opaque;
    req.hasAuthoredNormals = xf.hasAuthoredNormals && sec.hasAuthoredNormals;
    req.forceEnvBase = sec.baseStageIndex < sec.stages.size() &&
                       sec.stages[sec.baseStageIndex].isEnvironment;
    req.vertices = &state.worldVerts;
    req.indices = &state.worldIndices;
    UploadDynamicDecorationSectionGeometry(state.frame, req, state.frame.meterVertices);
    ++state.uploadedGeoms;

    if (DecorationSectionHasEnabledUnderlay(sec, state.activeParams.disabledStagesMask))
    {
        UploadDynamicDecorationCutoutBacking(state.frame.instance, 0x75000000ull + partBits,
                                             req.hasAuthoredNormals, state.worldVerts,
                                             state.worldIndices, state.frame.meterVertices);
    }
    TryBuildLevelEntitySectionDtal(state, xf, req.forceEnvBase, req.kind, req.hasAuthoredNormals);
}

void EditorSceneRuntime::UploadLevelEntitySection(LevelEntityUploadState &state, size_t entIdx,
                                                  size_t partIdx, size_t secIdx,
                                                  const LevelEntityPartTransform &xf)
{
    const EditorPreviewModelSection &sec = (*xf.pose.sections)[secIdx];
    if (sec.vertices.empty() || sec.indices.empty())
    {
        return;
    }
    state.activeSec = &sec;
    state.activeSecIdx = secIdx;
    state.activeMatName = ResolveDecorationSectionMatName(*xf.model, sec, xf.skinIndex);
    if (!ResolveEnabledDecorationMaterial(*xf.model, state.activeMatName, state.activeParams))
    {
        return;
    }
    TransformRawPartVerticesToWorld(xf.rotation, xf.scale, xf.origin, sec.vertices,
                                    state.worldVerts);
    for (QrVertex &v : state.worldVerts)
    {
        v.cluster = state.frame.cluster;
    }
    state.worldIndices = sec.indices;
    if (xf.flipWinding)
    {
        SwapTriangleWinding(state.worldIndices);
    }
    const EditorWaveDeformParams deform{
        sec.deformWave,      sec.deformSpread, sec.deformBase,
        sec.deformAmplitude, sec.deformPhase,  sec.deformFrequency,
    };
    DeformEditorWaveVertices(state.worldVerts, deform, state.frame.timeSeconds);

    const bool promoteToTraced =
        sec.isNonTracedOverlay && EditorMaterialPromotesOverlayToTraced(state.activeParams);
    if (ShouldUploadLevelEntityTracedSection(sec, state.activeParams, promoteToTraced))
    {
        UploadLevelEntityTracedSection(state, entIdx, partIdx, xf);
    }

    if (sec.usesOverlay && !sec.stages.empty())
    {
        UploadLevelEntitySectionOverlay(state, *xf.model, promoteToTraced);
    }
}

void EditorSceneRuntime::UploadLevelEntitySimplePart(LevelEntityUploadState &state, size_t entIdx,
                                                     size_t partIdx,
                                                     const LevelEntityPartTransform &xf)
{
    if (xf.pose.vertices == nullptr || xf.pose.indices == nullptr || xf.pose.vertices->empty() ||
        xf.pose.indices->empty() || xf.model->skins.empty())
    {
        return;
    }
    const size_t clampedSkin =
        std::clamp<size_t>(size_t(std::max(0, xf.skinIndex)), 0u, xf.model->skins.size() - 1u);
    const std::string &matName = xf.model->skins[clampedSkin].name;
    EditorMaterialParams params;
    if (!ResolveEnabledDecorationMaterial(*xf.model, matName, params))
    {
        return;
    }
    TransformRawPartVerticesToWorld(xf.rotation, xf.scale, xf.origin, *xf.pose.vertices,
                                    state.worldVerts);
    for (QrVertex &v : state.worldVerts)
    {
        v.cluster = state.frame.cluster;
    }
    state.worldIndices = *xf.pose.indices;
    if (xf.flipWinding)
    {
        SwapTriangleWinding(state.worldIndices);
    }
    DynamicDecorationSectionReq req;
    req.uniqueId =
        0x74000000ull + (uint64_t(entIdx & 0xFFu) << 16u) + (uint64_t(partIdx & 0xFFu) << 8u);
    req.matName = matName;
    req.params = params;
    req.kind = xf.model->holey ? EditorSurfaceKind::Fence : EditorSurfaceKind::Opaque;
    req.hasAuthoredNormals = xf.hasAuthoredNormals;
    req.vertices = &state.worldVerts;
    req.indices = &state.worldIndices;
    UploadDynamicDecorationSectionGeometry(state.frame, req, state.frame.meterVertices);
    ++state.uploadedGeoms;
}

void EditorSceneRuntime::UploadLevelEntityPart(LevelEntityUploadState &state, size_t entIdx,
                                               size_t partIdx)
{
    const EditorLevelEntity &ent = scene.levelEntities[entIdx];
    const EditorLevelEntityPart &part = ent.parts[partIdx];
    if (part.hidden || part.modelPath.empty())
    {
        return;
    }
    const EditorPreviewModel *model = GetOrLoadDecorationModel(
        part.modelPath, *state.frame.assets, state.options->palette768, nullptr);
    if (model == nullptr || model->frames.empty())
    {
        return;
    }
    const std::string modelKeyLower = LowerAsciiRuntime(NormalizeEditorAssetPath(part.modelPath));
    if (m_registeredLevelEntityModels.insert(modelKeyLower).second)
    {
        RegisterDecorationModelAssets(*model, state.regCtx);
    }

    LevelEntityPartTransform xf;
    xf.model = model;
    xf.modelHash = HashLevelEntityModelKey(modelKeyLower);
    xf.scale = part.scale;
    xf.hasAuthoredNormals = part.hasAuthoredNormals;
    xf.skinIndex = ResolveLevelEntitySkinIndex(*model, part.skinName);
    xf.pose = SelectLevelEntityModelPose(*model, part.animName, state.frame.timeSeconds,
                                         state.options->animate);
    ApplyPartJointAndWinding(ent, partIdx, state.rootBaseJoints, state.rootAnimJoints, xf.origin,
                             xf.rotation, xf.flipWinding);
    state.frame.cluster = ResolveDecorationVertexCluster(scene, xf.origin);
    state.frame.aliasInstanceId = 0u;

    if (!model->hasMultiSections || xf.pose.sections == nullptr || xf.pose.sections->empty())
    {
        UploadLevelEntitySimplePart(state, entIdx, partIdx, xf);
        return;
    }
    for (size_t secIdx = 0u; secIdx < xf.pose.sections->size(); ++secIdx)
    {
        if (state.uploadedGeoms >= state.options->maxGeometries)
        {
            return;
        }
        UploadLevelEntitySection(state, entIdx, partIdx, secIdx, xf);
    }
}

uint32_t EditorSceneRuntime::UploadPreviewLevelEntities(
    QrInstance instance, const EditorAssetSource &assets, const EditorCameraBasis &cam,
    float timeSeconds, QrMaterial fallbackMaterial,
    const EditorLevelEntityPreviewOptions &options)
{
    if (options.outDynamicDtalLights != nullptr)
    {
        options.outDynamicDtalLights->clear();
    }
    if (instance == nullptr || scene.levelEntities.empty() || options.maxGeometries == 0u)
    {
        return 0u;
    }

    LevelEntityUploadState state;
    state.options = &options;
    state.frame = { instance, &assets, &cam, timeSeconds, fallbackMaterial, options.log,
                    options.palette768 };
    state.regCtx = { instance, &assets, options.palette768, options.activeMaterialsDoc,
                     options.baseMaterialsDoc, options.log };
    state.dtalBudget = std::max<int32_t>(0, options.maxDtalLights);

    for (EditorEntityCategory cat : kLevelEntityPriorityOrder)
    {
        if ((options.categoryMask & (1u << uint32_t(cat))) == 0u)
        {
            continue;
        }
        for (size_t entIdx = 0u; entIdx < scene.levelEntities.size(); ++entIdx)
        {
            const EditorLevelEntity &ent = scene.levelEntities[entIdx];
            if (ent.category != cat || !ShouldProcessLevelEntity(ent, options.categoryMask))
            {
                continue;
            }
            ResolveLevelEntityRootJoints(
                { &ent, &assets, timeSeconds, options.animate, options.palette768 },
                state.rootBaseJoints, state.rootAnimJoints);
            for (size_t partIdx = 0u; partIdx < ent.parts.size(); ++partIdx)
            {
                if (state.uploadedGeoms >= options.maxGeometries)
                {
                    return state.uploadedGeoms;
                }
                UploadLevelEntityPart(state, entIdx, partIdx);
            }
        }
    }
    return state.uploadedGeoms;
}

void EditorSceneRuntime::PickLevelEntitySections(LevelEntityPickState &state, size_t entIdx,
                                                 size_t partIdx,
                                                 const LevelEntityPartTransform &xf)
{
    const EditorLevelEntity &ent = scene.levelEntities[entIdx];
    const auto &sections = *xf.pose.sections;
    for (size_t secIdx = 0u; secIdx < sections.size(); ++secIdx)
    {
        const EditorPreviewModelSection &sec = sections[secIdx];
        if (sec.vertices.empty() || sec.indices.empty())
        {
            continue;
        }
        TransformRawPartVerticesToWorld(xf.rotation, xf.scale, xf.origin, sec.vertices,
                                        state.worldVerts);
        if (TestTransformedMeshRayHit(state.worldVerts, sec.indices, state.origin, state.direction,
                                      state.bestDist))
        {
            RecordLevelEntityPickHit(ent, partIdx, int32_t(entIdx), int32_t(secIdx), state.bestDist,
                                     ResolveDecorationSectionMatName(*xf.model, sec, xf.skinIndex),
                                     state.best);
        }
    }
}

void EditorSceneRuntime::PickLevelEntitySimpleMesh(LevelEntityPickState &state, size_t entIdx,
                                                   size_t partIdx,
                                                   const LevelEntityPartTransform &xf)
{
    if (xf.pose.vertices == nullptr || xf.pose.indices == nullptr || xf.pose.vertices->empty() ||
        xf.pose.indices->empty() || xf.model->skins.empty())
    {
        return;
    }
    TransformRawPartVerticesToWorld(xf.rotation, xf.scale, xf.origin, *xf.pose.vertices,
                                    state.worldVerts);
    if (TestTransformedMeshRayHit(state.worldVerts, *xf.pose.indices, state.origin, state.direction,
                                  state.bestDist))
    {
        const size_t clampedSkin =
            std::clamp<size_t>(size_t(std::max(0, xf.skinIndex)), 0u, xf.model->skins.size() - 1u);
        RecordLevelEntityPickHit(scene.levelEntities[entIdx], partIdx, int32_t(entIdx), 0,
                                 state.bestDist, xf.model->skins[clampedSkin].name, state.best);
    }
}

void EditorSceneRuntime::PickLevelEntityPart(LevelEntityPickState &state, size_t entIdx,
                                             size_t partIdx)
{
    const EditorLevelEntity &ent = scene.levelEntities[entIdx];
    const EditorLevelEntityPart &part = ent.parts[partIdx];
    if (part.hidden || part.modelPath.empty())
    {
        return;
    }
    const EditorPreviewModel *model =
        GetOrLoadDecorationModel(part.modelPath, *state.assets, state.palette768, nullptr);
    if (model == nullptr || model->frames.empty())
    {
        return;
    }
    LevelEntityPartTransform xf;
    xf.model = model;
    xf.scale = part.scale;
    xf.skinIndex = ResolveLevelEntitySkinIndex(*model, part.skinName);
    xf.pose = SelectLevelEntityModelPose(*model, part.animName, state.timeSeconds, state.animate);
    ApplyPartJointAndWinding(ent, partIdx, state.rootBaseJoints, state.rootAnimJoints, xf.origin,
                             xf.rotation, xf.flipWinding);

    if (model->hasMultiSections && xf.pose.sections != nullptr && !xf.pose.sections->empty())
    {
        PickLevelEntitySections(state, entIdx, partIdx, xf);
        return;
    }
    PickLevelEntitySimpleMesh(state, entIdx, partIdx, xf);
}

EditorLevelEntityPickHit EditorSceneRuntime::PickPreviewLevelEntity(
    const float origin[3], const float direction[3], const EditorAssetSource &assets,
    uint32_t categoryMask, float timeSeconds, bool animate, const uint8_t *palette768)
{
    LevelEntityPickState state;
    state.origin = origin;
    state.direction = direction;
    state.assets = &assets;
    state.timeSeconds = timeSeconds;
    state.animate = animate;
    state.palette768 = palette768;

    for (size_t entIdx = 0u; entIdx < scene.levelEntities.size(); ++entIdx)
    {
        const EditorLevelEntity &ent = scene.levelEntities[entIdx];
        if (!ShouldProcessLevelEntity(ent, categoryMask))
        {
            continue;
        }
        ResolveLevelEntityRootJoints(
            { &ent, &assets, timeSeconds, animate, palette768 },
            state.rootBaseJoints, state.rootAnimJoints);
        for (size_t partIdx = 0u; partIdx < ent.parts.size(); ++partIdx)
        {
            PickLevelEntityPart(state, entIdx, partIdx);
        }
    }
    return state.best;
}
