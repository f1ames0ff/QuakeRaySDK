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

#include "EditorEntityFxMath.h"
#include "EditorSpatial.h"
#include "Scene.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

inline constexpr uint64_t kNativeEffectPreviewLightBaseUniqueId = 0x6700000000000000ull;
inline constexpr uint64_t kNativeEffectPreviewMeshBaseUniqueId = 0x72000000ull;

struct NativeEffectPreviewModifiers
{
    bool hideOriginal = false;
    bool keepOriginalLight = false;
    float colorScale = 1.0f;
    float emissiveScale = 1.0f;
    float lightColorTint[3] = { 1.0f, 1.0f, 1.0f };
    float lightIntensityScale = 1.0f;
    float lightRadiusScale = 1.0f;
    bool vertexColorGamma = true;
};

struct NativeEffectBlendPipeline
{
    uint32_t pipelineState = QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST;
    QrBlendFactor blendSrc = QR_BLEND_FACTOR_ONE;
    QrBlendFactor blendDst = QR_BLEND_FACTOR_ZERO;
    bool addScreenEmission = false;
    bool isTranslucent = false;
    bool premultiplyAlphaIntoRgb = false;
};

struct NativeEffectRasterBatch
{
    std::string materialName;
    bool cleanAdditiveBlack = true;
    bool addScreenEmission = false;
    uint32_t pipelineState = QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST;
    QrBlendFactor blendSrc = QR_BLEND_FACTOR_ONE;
    QrBlendFactor blendDst = QR_BLEND_FACTOR_ZERO;
    float color[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    std::vector<QrVertex> vertices;
    std::vector<uint32_t> indices;
};

struct NativeEffectRaytracedMeshUpload
{
    std::string materialName;
    bool cleanAdditiveBlack = true;
    bool addScreenEmission = false;
    QrGeometryPassThroughType passThrough = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    float color[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    float emissive = 0.0f;
    std::vector<QrVertex> vertices;
    std::vector<uint32_t> indices;
};

inline NativeEffectPreviewModifiers ComputeNativeEffectPreviewModifiers(
    const qray::fx::EffectBinding *binding, bool applyHideInPreview)
{
    NativeEffectPreviewModifiers out;
    if (binding == nullptr || !binding->enabled)
    {
        return out;
    }
    if (applyHideInPreview && binding->hideOriginal)
    {
        out.hideOriginal = true;
        out.keepOriginalLight = binding->keepOriginalLight;
    }
    out.colorScale = std::clamp(binding->originalColorScale, 0.0f, 5.0f);
    out.emissiveScale = std::clamp(binding->originalEmissiveScale, 0.0f, 10.0f);
    for (int i = 0; i < 3; ++i)
    {
        out.lightColorTint[i] = std::clamp(binding->originalLightColorTint[i], 0.0f, 4.0f);
    }
    out.lightIntensityScale = std::clamp(binding->originalLightIntensityScale, 0.0f, 10.0f);
    out.lightRadiusScale = std::clamp(binding->originalLightRadiusScale, 0.05f, 5.0f);
    return out;
}

inline bool ShouldSuppressEntityFxPreviewModel(bool hasWantedModel,
                                               const EditorNativeEffectFrame &nativeFrame,
                                               bool showNativePreview,
                                               const qray::fx::EffectBinding *binding,
                                               bool applyHideInPreview)
{
    if (!hasWantedModel)
    {
        return true;
    }
    if (showNativePreview && nativeFrame.hasEffect && nativeFrame.hidePreviewModel)
    {
        return true;
    }
    if (applyHideInPreview && binding != nullptr && binding->enabled && binding->hideOriginal)
    {
        return true;
    }
    return false;
}

inline void ExpandNativeEffectRadius(const float p[3], float extra, float &maxDist)
{
    const float d = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]) + std::max(0.0f, extra);
    if (std::isfinite(d) && d > maxDist)
    {
        maxDist = d;
    }
}

inline float EstimateNativeEffectReferenceRadiusUnits(const EditorNativeEffectFrame &frame)
{
    if (frame.referenceRadiusUnits > 1e-3f && std::isfinite(frame.referenceRadiusUnits))
    {
        return std::clamp(frame.referenceRadiusUnits, 4.0f, 256.0f);
    }
    float maxDist = 0.0f;
    for (const EditorNativeEffectSprite &s : frame.sprites)
    {
        if (s.worldSpace)
        {
            continue;
        }
        const float halfDiag = 0.5f * std::sqrt(s.width * s.width + s.height * s.height);
        ExpandNativeEffectRadius(s.origin, halfDiag, maxDist);
        if (s.orientation == EditorNativeEffectOrientation::Beam)
        {
            ExpandNativeEffectRadius(s.endOrigin, 0.5f * std::fabs(s.width), maxDist);
        }
    }
    for (const EditorNativeEffectMesh &m : frame.meshes)
    {
        if (m.worldSpace)
        {
            continue;
        }
        for (const QrVertex &v : m.vertices)
        {
            ExpandNativeEffectRadius(v.position, 0.0f, maxDist);
        }
    }
    if (maxDist <= 1e-3f)
    {
        return 16.0f;
    }
    return std::clamp(maxDist, 4.0f, 128.0f);
}

inline NativeEffectBlendPipeline ResolveNativeEffectBlendPipeline(EditorNativeEffectBlend blend,
                                                                  bool depthTest, bool depthWrite,
                                                                  float emissive)
{
    NativeEffectBlendPipeline p;
    uint32_t state = 0u;
    if (depthTest)
    {
        state |= QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST;
    }
    if (depthWrite)
    {
        state |= QR_RASTERIZED_GEOMETRY_STATE_DEPTH_WRITE;
    }
    switch (blend)
    {
    case EditorNativeEffectBlend::Additive:
        state |= QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE;
        p.blendSrc = QR_BLEND_FACTOR_SRC_ALPHA;
        p.blendDst = QR_BLEND_FACTOR_ONE;
        p.addScreenEmission = emissive > 1e-4f;
        p.isTranslucent = true;
        break;
    case EditorNativeEffectBlend::AdditiveOne:
        state |= QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE;
        p.blendSrc = QR_BLEND_FACTOR_ONE;
        p.blendDst = QR_BLEND_FACTOR_ONE;
        p.addScreenEmission = emissive > 1e-4f;
        p.isTranslucent = true;
        p.premultiplyAlphaIntoRgb = true;
        break;
    case EditorNativeEffectBlend::Alpha:
        state |= QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE;
        p.blendSrc = QR_BLEND_FACTOR_SRC_ALPHA;
        p.blendDst = QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        p.isTranslucent = true;
        break;
    case EditorNativeEffectBlend::PremultipliedAlpha:
        state |= QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE;
        p.blendSrc = QR_BLEND_FACTOR_ONE;
        p.blendDst = QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        p.isTranslucent = true;
        p.premultiplyAlphaIntoRgb = true;
        break;
    case EditorNativeEffectBlend::Modulate:
        state |= QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE;
        p.blendSrc = QR_BLEND_FACTOR_DST_COLOR;
        p.blendDst = QR_BLEND_FACTOR_ZERO;
        p.isTranslucent = true;
        break;
    case EditorNativeEffectBlend::AlphaTested:
        state |= QR_RASTERIZED_GEOMETRY_STATE_ALPHA_TEST;
        break;
    case EditorNativeEffectBlend::Opaque:
    default:
        break;
    }
    p.pipelineState = state;
    return p;
}

inline void TransformNativeEffectPointToWorldUnits(const EntityFxPreviewFrame &previewFrame,
                                                   const float point[3], bool worldSpace,
                                                   float outWorldUnits[3])
{
    if (worldSpace)
    {
        std::copy_n(point, 3, outWorldUnits);
        return;
    }
    const float s = std::max(previewFrame.visualScale, 1e-4f);
    for (int row = 0; row < 3; ++row)
    {
        outWorldUnits[row] = previewFrame.entityOriginUnits[row] +
                             s * (previewFrame.rotation[row][0] * point[0] +
                                  previewFrame.rotation[row][1] * point[1] +
                                  previewFrame.rotation[row][2] * point[2]);
    }
}

inline void TransformNativeEffectDirToWorld(const EntityFxPreviewFrame &previewFrame,
                                            const float dir[3], bool worldSpace,
                                            const float fallback[3], float outWorld[3])
{
    float raw[3] = { dir[0], dir[1], dir[2] };
    if (!worldSpace)
    {
        for (int row = 0; row < 3; ++row)
        {
            raw[row] = previewFrame.rotation[row][0] * dir[0] +
                       previewFrame.rotation[row][1] * dir[1] +
                       previewFrame.rotation[row][2] * dir[2];
        }
    }
    NormalizeEntityFxVec3(raw, fallback, outWorld);
}

inline uint32_t PackNativeEffectVertexColor(const float rgbNorm[3], float alpha,
                                            bool vertexColorGamma)
{
    const auto encode = [vertexColorGamma](float linear) -> uint32_t {
        const float clamped = std::clamp(linear, 0.0f, 1.0f);
        const float s = vertexColorGamma ? std::pow(clamped, 1.0f / 2.2f) : clamped;
        return uint32_t(std::clamp(std::lround(s * 255.0f), 0l, 255l));
    };
    const uint32_t r = encode(rgbNorm[0]);
    const uint32_t g = encode(rgbNorm[1]);
    const uint32_t b = encode(rgbNorm[2]);
    const uint32_t a = uint32_t(std::clamp(std::lround(alpha * 255.0f), 0l, 255l));
    return r | (g << 8u) | (b << 16u) | (a << 24u);
}

inline void CrossNativeEffectVec3(const float a[3], const float b[3], float out[3])
{
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

inline void BuildRotatedCameraAxes(const EditorCameraBasis &cam, float rotationDeg,
                                   float outRight[3], float outUp[3])
{
    const float rad = rotationDeg * (3.14159265f / 180.0f);
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    for (int a = 0; a < 3; ++a)
    {
        outRight[a] = cam.right[a] * c + cam.up[a] * s;
        outUp[a] = -cam.right[a] * s + cam.up[a] * c;
    }
}

inline void ComputeSpriteBasis(const EditorNativeEffectSprite &sprite,
                               const EntityFxPreviewFrame &previewFrame,
                               const EditorCameraBasis &cam, float outRight[3], float outUp[3])
{
    if (sprite.orientation == EditorNativeEffectOrientation::CameraBillboard)
    {
        BuildRotatedCameraAxes(cam, sprite.rotationDeg, outRight, outUp);
        return;
    }
    if (sprite.orientation == EditorNativeEffectOrientation::CustomQuad)
    {
        TransformNativeEffectDirToWorld(previewFrame, sprite.axisRight, sprite.worldSpace,
                                        cam.right, outRight);
        TransformNativeEffectDirToWorld(previewFrame, sprite.axisUp, sprite.worldSpace,
                                        cam.up, outUp);
        return;
    }
    const float zero[3] = {};
    TransformNativeEffectDirToWorld(previewFrame, sprite.axisUp, sprite.worldSpace, zero, outUp);
    const float upLenSq = outUp[0] * outUp[0] + outUp[1] * outUp[1] + outUp[2] * outUp[2];
    if (upLenSq < 1e-6f)
    {
        BuildRotatedCameraAxes(cam, sprite.rotationDeg, outRight, outUp);
        return;
    }
    float side[3] = {};
    CrossNativeEffectVec3(outUp, cam.forward, side);
    const float sideLenSq = side[0] * side[0] + side[1] * side[1] + side[2] * side[2];
    if (sideLenSq < 1e-6f)
    {
        BuildRotatedCameraAxes(cam, sprite.rotationDeg, outRight, outUp);
        return;
    }
    const float invSide = 1.0f / std::sqrt(sideLenSq);
    for (int a = 0; a < 3; ++a)
    {
        outRight[a] = side[a] * invSide;
    }
}

inline float BuildNativeEffectSpriteQuad(const EditorNativeEffectSprite &sprite,
                                         const EntityFxPreviewFrame &previewFrame,
                                         const EditorCameraBasis &cam,
                                         QrVertex outVerts[4])
{
    const float scale = sprite.worldSpace ? 1.0f : std::max(previewFrame.visualScale, 1e-4f);
    float centerUnits[3] = {};
    TransformNativeEffectPointToWorldUnits(previewFrame, sprite.origin, sprite.worldSpace,
                                           centerUnits);
    float p0[3] = {};
    float p1[3] = {};
    float p2[3] = {};
    float p3[3] = {};
    const float halfW = 0.5f * std::max(0.0f, sprite.width) * scale;
    const float halfH = 0.5f * std::max(0.0f, sprite.height) * scale;
    float normal[3] = { -cam.forward[0], -cam.forward[1], -cam.forward[2] };

    if (sprite.orientation == EditorNativeEffectOrientation::Beam)
    {
        float endUnits[3] = {};
        TransformNativeEffectPointToWorldUnits(previewFrame, sprite.endOrigin, sprite.worldSpace,
                                               endUnits);
        const float dir[3] = {
            endUnits[0] - centerUnits[0],
            endUnits[1] - centerUnits[1],
            endUnits[2] - centerUnits[2],
        };
        float side[3] = {};
        CrossNativeEffectVec3(dir, cam.forward, side);
        NormalizeEntityFxVec3(side, cam.right, side);
        for (int a = 0; a < 3; ++a)
        {
            p0[a] = centerUnits[a] - side[a] * halfW;
            p1[a] = centerUnits[a] + side[a] * halfW;
            p2[a] = endUnits[a] + side[a] * halfW;
            p3[a] = endUnits[a] - side[a] * halfW;
            centerUnits[a] = 0.5f * (centerUnits[a] + endUnits[a]);
        }
    }
    else
    {
        float right[3] = {};
        float up[3] = {};
        ComputeSpriteBasis(sprite, previewFrame, cam, right, up);
        CrossNativeEffectVec3(right, up, normal);
        const float fallbackN[3] = { -cam.forward[0], -cam.forward[1], -cam.forward[2] };
        NormalizeEntityFxVec3(normal, fallbackN, normal);
        for (int a = 0; a < 3; ++a)
        {
            p0[a] = centerUnits[a] - right[a] * halfW - up[a] * halfH;
            p1[a] = centerUnits[a] + right[a] * halfW - up[a] * halfH;
            p2[a] = centerUnits[a] + right[a] * halfW + up[a] * halfH;
            p3[a] = centerUnits[a] - right[a] * halfW + up[a] * halfH;
        }
    }

    const float *corners[4] = { p0, p1, p2, p3 };
    const float uvs[4][2] = {
        { sprite.uvMin[0], sprite.uvMax[1] },
        { sprite.uvMax[0], sprite.uvMax[1] },
        { sprite.uvMax[0], sprite.uvMin[1] },
        { sprite.uvMin[0], sprite.uvMin[1] },
    };
    for (int i = 0; i < 4; ++i)
    {
        outVerts[i] = QrVertex{};
        for (int a = 0; a < 3; ++a)
        {
            outVerts[i].position[a] = EditorMetersLength(corners[i][a]);
            outVerts[i].normal[a] = normal[a];
        }
        outVerts[i].texCoord[0] = uvs[i][0];
        outVerts[i].texCoord[1] = uvs[i][1];
        outVerts[i].packedColor = 0xFFFFFFFFu;
    }
    return (centerUnits[0] - cam.origin[0]) * cam.forward[0] +
           (centerUnits[1] - cam.origin[1]) * cam.forward[1] +
           (centerUnits[2] - cam.origin[2]) * cam.forward[2];
}

struct NativeEffectSpriteRunEntry
{
    std::string materialName;
    bool cleanAdditiveBlack = true;
    NativeEffectBlendPipeline pipe;
    float depth = 0.0f;
    float linearRgb[3] = { 1.0f, 1.0f, 1.0f };
    float alpha = 1.0f;
    QrVertex verts[4] = {};
};

inline bool CanMergeNativeEffectSpriteRun(const NativeEffectSpriteRunEntry &a,
                                          const NativeEffectSpriteRunEntry &b)
{
    return a.materialName == b.materialName &&
           a.cleanAdditiveBlack == b.cleanAdditiveBlack &&
           a.pipe.addScreenEmission == b.pipe.addScreenEmission &&
           a.pipe.pipelineState == b.pipe.pipelineState &&
           a.pipe.blendSrc == b.pipe.blendSrc &&
           a.pipe.blendDst == b.pipe.blendDst;
}

inline void FlushNativeEffectSpriteRun(const std::vector<NativeEffectSpriteRunEntry> &run,
                                       bool vertexColorGamma,
                                       std::vector<NativeEffectRasterBatch> &outBatches)
{
    if (run.empty())
    {
        return;
    }
    float peakRgb = 1.0f;
    for (const NativeEffectSpriteRunEntry &e : run)
    {
        peakRgb = std::max({ peakRgb, e.linearRgb[0], e.linearRgb[1], e.linearRgb[2] });
    }
    const float invPeak = 1.0f / peakRgb;
    NativeEffectRasterBatch batch;
    batch.materialName = run[0].materialName;
    batch.cleanAdditiveBlack = run[0].cleanAdditiveBlack;
    batch.addScreenEmission = run[0].pipe.addScreenEmission;
    batch.pipelineState = run[0].pipe.pipelineState;
    batch.blendSrc = run[0].pipe.blendSrc;
    batch.blendDst = run[0].pipe.blendDst;
    batch.color[0] = peakRgb;
    batch.color[1] = peakRgb;
    batch.color[2] = peakRgb;
    batch.color[3] = 1.0f;
    batch.vertices.reserve(run.size() * 4u);
    batch.indices.reserve(run.size() * 6u);
    for (size_t i = 0; i < run.size(); ++i)
    {
        const float normRgb[3] = {
            run[i].linearRgb[0] * invPeak,
            run[i].linearRgb[1] * invPeak,
            run[i].linearRgb[2] * invPeak,
        };
        const uint32_t packed = PackNativeEffectVertexColor(normRgb, run[i].alpha, vertexColorGamma);
        const uint32_t base = uint32_t(batch.vertices.size());
        for (int k = 0; k < 4; ++k)
        {
            QrVertex v = run[i].verts[k];
            v.packedColor = packed;
            batch.vertices.push_back(v);
        }
        batch.indices.push_back(base + 0u);
        batch.indices.push_back(base + 1u);
        batch.indices.push_back(base + 2u);
        batch.indices.push_back(base + 0u);
        batch.indices.push_back(base + 2u);
        batch.indices.push_back(base + 3u);
    }
    outBatches.push_back(std::move(batch));
}

inline void AppendNativeEffectSpriteEntries(const std::vector<NativeEffectSpriteRunEntry> &entries,
                                            bool vertexColorGamma,
                                            std::vector<NativeEffectRasterBatch> &outBatches)
{
    std::vector<NativeEffectSpriteRunEntry> run;
    for (const NativeEffectSpriteRunEntry &e : entries)
    {
        if (!run.empty() && !CanMergeNativeEffectSpriteRun(run.back(), e))
        {
            FlushNativeEffectSpriteRun(run, vertexColorGamma, outBatches);
            run.clear();
        }
        run.push_back(e);
    }
    FlushNativeEffectSpriteRun(run, vertexColorGamma, outBatches);
}

inline void ComputeNativeEffectFinalColor(const float srcColor[4], float emissive,
                                          const NativeEffectBlendPipeline &pipe,
                                          const NativeEffectPreviewModifiers &mods,
                                          float outRgb[3], float &outAlpha)
{
    const bool isEmissiveBlend =
        pipe.blendDst == QR_BLEND_FACTOR_ONE;
    const float effectiveEmissive =
        isEmissiveBlend ? (std::max(0.0f, emissive) * mods.emissiveScale) : 1.0f;
    outAlpha = std::clamp(srcColor[3], 0.0f, 1.0f);
    const float alphaScale = pipe.premultiplyAlphaIntoRgb ? outAlpha : 1.0f;
    for (int i = 0; i < 3; ++i)
    {
        outRgb[i] = std::max(0.0f, srcColor[i]) * mods.colorScale * effectiveEmissive * alphaScale;
    }
}

inline void TransformNativeEffectMeshVertices(const EditorNativeEffectMesh &mesh,
                                              const EntityFxPreviewFrame &previewFrame,
                                              std::vector<QrVertex> &outVerts)
{
    outVerts.resize(mesh.vertices.size());
    const float fallbackNormal[3] = { 0.0f, 0.0f, 1.0f };
    for (size_t i = 0; i < mesh.vertices.size(); ++i)
    {
        QrVertex v = mesh.vertices[i];
        float worldUnits[3] = {};
        TransformNativeEffectPointToWorldUnits(previewFrame, v.position, mesh.worldSpace,
                                               worldUnits);
        v.position[0] = EditorMetersLength(worldUnits[0]);
        v.position[1] = EditorMetersLength(worldUnits[1]);
        v.position[2] = EditorMetersLength(worldUnits[2]);
        const float nLenSq =
            v.normal[0] * v.normal[0] + v.normal[1] * v.normal[1] + v.normal[2] * v.normal[2];
        if (nLenSq > 1e-8f)
        {
            TransformNativeEffectDirToWorld(previewFrame, v.normal, mesh.worldSpace, fallbackNormal,
                                            v.normal);
        }
        outVerts[i] = v;
    }
}

inline void BuildNativeEffectRasterBatches(const EditorNativeEffectFrame &frame,
                                           const EntityFxPreviewFrame &previewFrame,
                                           const EditorCameraBasis &cam,
                                           const NativeEffectPreviewModifiers &mods,
                                           std::vector<NativeEffectRasterBatch> &outBatches)
{
    outBatches.clear();
    std::vector<NativeEffectSpriteRunEntry> opaqueSprites;
    std::vector<NativeEffectSpriteRunEntry> translucentSprites;
    for (const EditorNativeEffectSprite &sprite : frame.sprites)
    {
        if (mods.hideOriginal && sprite.affectedByHideOriginal)
        {
            continue;
        }
        if (sprite.width <= 1e-4f || sprite.height <= 1e-4f || sprite.color[3] <= 1e-4f)
        {
            continue;
        }
        NativeEffectSpriteRunEntry entry;
        entry.materialName = sprite.materialName;
        entry.cleanAdditiveBlack = sprite.cleanAdditiveBlack;
        entry.pipe = ResolveNativeEffectBlendPipeline(sprite.blend, sprite.depthTest,
                                                       sprite.depthWrite, sprite.emissive);
        ComputeNativeEffectFinalColor(sprite.color, sprite.emissive, entry.pipe, mods,
                                      entry.linearRgb, entry.alpha);
        entry.depth = BuildNativeEffectSpriteQuad(sprite, previewFrame, cam, entry.verts);
        if (entry.pipe.isTranslucent)
        {
            translucentSprites.push_back(std::move(entry));
        }
        else
        {
            opaqueSprites.push_back(std::move(entry));
        }
    }
    std::stable_sort(translucentSprites.begin(), translucentSprites.end(),
                     [](const NativeEffectSpriteRunEntry &a, const NativeEffectSpriteRunEntry &b) {
                         return a.depth > b.depth;
                     });
    std::vector<NativeEffectRasterBatch> opaqueMeshes;
    std::vector<NativeEffectRasterBatch> translucentMeshes;
    for (const EditorNativeEffectMesh &mesh : frame.meshes)
    {
        if (mesh.raytraced || mesh.vertices.empty() || mesh.indices.size() < 3u)
        {
            continue;
        }
        if (mods.hideOriginal && mesh.affectedByHideOriginal)
        {
            continue;
        }
        const NativeEffectBlendPipeline pipe = ResolveNativeEffectBlendPipeline(
            mesh.blend, mesh.depthTest, mesh.depthWrite, mesh.emissive);
        float rgb[3] = {};
        float alpha = 1.0f;
        ComputeNativeEffectFinalColor(mesh.color, mesh.emissive, pipe, mods, rgb, alpha);
        NativeEffectRasterBatch batch;
        batch.materialName = mesh.materialName;
        batch.cleanAdditiveBlack = mesh.cleanAdditiveBlack;
        batch.addScreenEmission = pipe.addScreenEmission;
        batch.pipelineState = pipe.pipelineState;
        batch.blendSrc = pipe.blendSrc;
        batch.blendDst = pipe.blendDst;
        batch.color[0] = rgb[0];
        batch.color[1] = rgb[1];
        batch.color[2] = rgb[2];
        batch.color[3] = alpha;
        TransformNativeEffectMeshVertices(mesh, previewFrame, batch.vertices);
        batch.indices = mesh.indices;
        if (pipe.isTranslucent)
        {
            translucentMeshes.push_back(std::move(batch));
        }
        else
        {
            opaqueMeshes.push_back(std::move(batch));
        }
    }
    AppendNativeEffectSpriteEntries(opaqueSprites, mods.vertexColorGamma, outBatches);
    for (NativeEffectRasterBatch &m : opaqueMeshes)
    {
        outBatches.push_back(std::move(m));
    }
    AppendNativeEffectSpriteEntries(translucentSprites, mods.vertexColorGamma, outBatches);
    for (NativeEffectRasterBatch &m : translucentMeshes)
    {
        outBatches.push_back(std::move(m));
    }
}

inline void BuildNativeEffectRaytracedMeshes(const EditorNativeEffectFrame &frame,
                                             const EntityFxPreviewFrame &previewFrame,
                                             const NativeEffectPreviewModifiers &mods,
                                             std::vector<NativeEffectRaytracedMeshUpload> &outMeshes)
{
    outMeshes.clear();
    for (const EditorNativeEffectMesh &mesh : frame.meshes)
    {
        if (!mesh.raytraced || mesh.vertices.empty() || mesh.indices.size() < 3u)
        {
            continue;
        }
        if (mods.hideOriginal && mesh.affectedByHideOriginal)
        {
            continue;
        }
        NativeEffectRaytracedMeshUpload out;
        out.materialName = mesh.materialName;
        out.cleanAdditiveBlack = mesh.cleanAdditiveBlack;
        out.emissive = std::max(0.0f, mesh.emissive) * mods.emissiveScale;
        out.addScreenEmission = out.emissive > 1e-4f;
        out.passThrough = (mesh.blend == EditorNativeEffectBlend::AlphaTested)
                              ? QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED
                              : QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
        for (int i = 0; i < 3; ++i)
        {
            out.color[i] = std::max(0.0f, mesh.color[i]) * mods.colorScale;
        }
        out.color[3] = std::clamp(mesh.color[3], 0.0f, 1.0f);
        TransformNativeEffectMeshVertices(mesh, previewFrame, out.vertices);
        out.indices = mesh.indices;
        if (mesh.twoSided)
        {
            const uint32_t baseVert = uint32_t(out.vertices.size());
            const size_t origVertCount = out.vertices.size();
            const size_t origIdxCount = out.indices.size();
            out.vertices.reserve(origVertCount * 2u);
            for (size_t i = 0; i < origVertCount; ++i)
            {
                QrVertex back = out.vertices[i];
                back.normal[0] = -back.normal[0];
                back.normal[1] = -back.normal[1];
                back.normal[2] = -back.normal[2];
                out.vertices.push_back(back);
            }
            out.indices.reserve(origIdxCount * 2u);
            for (size_t i = 0; i + 2u < origIdxCount; i += 3u)
            {
                out.indices.push_back(baseVert + out.indices[i + 0u]);
                out.indices.push_back(baseVert + out.indices[i + 2u]);
                out.indices.push_back(baseVert + out.indices[i + 1u]);
            }
        }
        outMeshes.push_back(std::move(out));
    }
}

inline void BuildNativeEffectPreviewLights(const EditorNativeEffectFrame &frame,
                                           const EntityFxPreviewFrame &previewFrame,
                                           const NativeEffectPreviewModifiers &mods,
                                           uint32_t defaultCluster,
                                           std::vector<EditorLight> &outLights)
{
    outLights.clear();
    const bool suppressOriginalLights = mods.hideOriginal && !mods.keepOriginalLight;
    for (const EditorNativeEffectLight &src : frame.lights)
    {
        if (suppressOriginalLights && src.affectedByKeepOriginalLight)
        {
            continue;
        }
        const float scale = src.worldSpace ? 1.0f : std::max(previewFrame.visualScale, 1e-4f);
        EditorLight light;
        TransformNativeEffectPointToWorldUnits(previewFrame, src.origin, src.worldSpace,
                                               light.position);
        const float tint[3] = {
            std::max(0.0f, src.color[0]) * mods.lightColorTint[0],
            std::max(0.0f, src.color[1]) * mods.lightColorTint[1],
            std::max(0.0f, src.color[2]) * mods.lightColorTint[2],
        };
        const float intensity =
            std::max(0.0f, src.intensity) * scale * scale * mods.lightIntensityScale;
        light.radius = std::max(0.05f, src.radius * scale * mods.lightRadiusScale);
        light.cluster = defaultCluster;
        if (src.isSpot)
        {
            light.spot = true;
            const float fallbackDir[3] = { 1.0f, 0.0f, 0.0f };
            TransformNativeEffectDirToWorld(previewFrame, src.direction, src.worldSpace,
                                            fallbackDir, light.direction);
            light.angleInner = src.coneInnerDeg;
            light.angleOuter = src.coneOuterDeg;
            ClampEditorLightCone(light);
        }
        SetEditorLightTint(light, tint);
        SetEditorLightIntensity(light, intensity);
        outLights.push_back(std::move(light));
    }
}

inline void BuildNativeEffectPreviewDistortions(const EditorNativeEffectFrame &frame,
                                                const EntityFxPreviewFrame &previewFrame,
                                                const NativeEffectPreviewModifiers &mods,
                                                std::vector<QrDistortionPrimitive> &outDistortions)
{
    outDistortions.clear();
    for (const EditorNativeEffectDistortion &d : frame.distortions)
    {
        if (mods.hideOriginal && d.affectedByHideOriginal)
        {
            continue;
        }
        const float scale = d.worldSpace ? 1.0f : std::max(previewFrame.visualScale, 1e-4f);
        float originUnits[3] = {};
        TransformNativeEffectPointToWorldUnits(previewFrame, d.origin, d.worldSpace, originUnits);
        QrDistortionPrimitive p = {};
        p.type = d.type;
        p.position = { { EditorMetersLength(originUnits[0]),
                         EditorMetersLength(originUnits[1]),
                         EditorMetersLength(originUnits[2]) } };
        p.strength = std::max(0.0f, d.strength);
        p.frequency = std::max(0.05f, d.frequency / scale);
        p.speed = std::max(0.0f, d.speed * scale);
        p.dispersion = std::max(0.0f, d.dispersion);
        p.rimHighlight = std::max(0.0f, d.rimHighlight);
        p.fade = std::clamp(d.fade, 0.0f, 1.0f);
        p.seed = d.seed;
        if (d.type == QR_DISTORTION_TYPE_HEAT_BOX)
        {
            p.axis = { { std::max(0.005f, EditorMetersLength(d.boxSize[0] * 0.5f * scale)),
                         std::max(0.005f, EditorMetersLength(d.boxSize[1] * 0.5f * scale)),
                         std::max(0.005f, EditorMetersLength(d.boxSize[2] * 0.5f * scale)) } };
            p.radius = 0.0f;
            p.height = std::max(0.005f, EditorMetersLength(d.boxSize[2] * scale));
        }
        else
        {
            float dirWorld[3] = {};
            const float fallbackDir[3] = { 0.0f, 0.0f, 1.0f };
            TransformNativeEffectDirToWorld(previewFrame, d.direction, d.worldSpace,
                                            fallbackDir, dirWorld);
            p.axis = { { dirWorld[0], dirWorld[1], dirWorld[2] } };
            p.radius = std::max(0.005f, EditorMetersLength(d.radius * scale));
            p.height = std::max(0.005f, EditorMetersLength(d.height * scale));
        }
        outDistortions.push_back(p);
    }
}
