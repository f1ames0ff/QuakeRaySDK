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

#include "EditorOverlayPipeline.h"

#include "EditorLightSelection.h"
#include "EditorParallel.h"
#include "EditorSpatial.h"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <numeric>
#include <unordered_set>

namespace
{

constexpr float kOverlayPi = 3.14159265358979323846f;
// Disjoint from 0x200000000ull (promoted map overlays) and 0x280000000ull (promoted decals).
constexpr uint64_t kStaticEmissiveOverlayUniqueIdBase = 0x300000000ull;
constexpr size_t kMaxStaticEmissiveStageIndex = 256u;
constexpr size_t kMaxStaticEmissiveBatchesPerPass = 192u;

void LowercaseAsciiInto(std::string_view text, std::string &out)
{
    out.resize(text.size());
    for (size_t i = 0; i < text.size(); i++)
    {
        out[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(text[i])));
    }
}

void NormalizeAssetPathInto(std::string_view raw, std::string &out)
{
    out.clear();
    out.reserve(raw.size());
    for (char ch : raw)
    {
        const char normalized = (ch == '\\') ? '/' : ch;
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(normalized))));
    }
    size_t start = 0;
    while (start < out.size() && out[start] == '/')
    {
        start++;
    }
    while (out.size() - start >= 2u && out[start] == '.' && out[start + 1u] == '/')
    {
        start += 2u;
    }
    if (start > 0u)
    {
        out.erase(0u, start);
    }
}

uint64_t MakeStaticOverlayStageKey(size_t overlaySurfaceIndex, size_t stageIndex)
{
    return (uint64_t(overlaySurfaceIndex) << 8u) | uint64_t(stageIndex & 0xFFu);
}

std::string LowercaseAscii(std::string_view text)
{
    std::string out;
    LowercaseAsciiInto(text, out);
    return out;
}

bool TryReadDecodedImage(const EditorAssetSource &assets, const std::string &candidate,
                         uint32_t &outWidth, uint32_t &outHeight, std::vector<uint8_t> &outRgba)
{
    std::vector<uint8_t> encoded;
    return assets.ReadFile(candidate, encoded) &&
           DecodeEditorImageRgba(encoded, outWidth, outHeight, outRgba);
}

bool HasImageFileExtension(const std::string &path)
{
    const size_t slash = path.find_last_of('/');
    const size_t dot = path.find_last_of('.');
    return dot != std::string::npos && (slash == std::string::npos || dot > slash);
}

void AppendExternalPathBases(const std::string &key, std::vector<std::string> &out)
{
    out.push_back(key);
    if (key.rfind("textures/", 0) != 0)
    {
        out.push_back("textures/" + key);
    }

    const size_t baseCount = out.size();
    for (size_t i = 0; i < baseCount; i++)
    {
        std::string alt = out[i];
        const size_t star = alt.find('*');
        if (star != std::string::npos)
        {
            alt[star] = '#';
            out.push_back(std::move(alt));
        }
    }
}

void CleanAdditiveBlackBackground(std::vector<uint8_t> &pixels)
{
    for (size_t i = 0; i + 3u < pixels.size(); i += 4u)
    {
        const uint8_t peak = std::max({ pixels[i + 0], pixels[i + 1], pixels[i + 2] });
        if (peak <= 6u)
        {
            pixels[i + 0] = 0;
            pixels[i + 1] = 0;
            pixels[i + 2] = 0;
            pixels[i + 3] = 0;
        }
        else if (peak < 18u)
        {
            const float scale = float(peak - 6u) / 12.0f;
            for (int c = 0; c < 3; c++)
            {
                pixels[i + c] =
                    uint8_t(std::clamp(float(pixels[i + c]) * scale, 0.0f, 255.0f));
            }
            pixels[i + 3] = uint8_t(std::clamp(float(pixels[i + 3]) * scale, 0.0f, 255.0f));
        }
    }
}

void ConvertPixelsToInverseDarkenMask(std::vector<uint8_t> &pixels)
{
    for (size_t i = 0; i + 3u < pixels.size(); i += 4u)
    {
        const float alpha = float(pixels[i + 3u]) / 255.0f;
        for (int c = 0; c < 3; c++)
        {
            const float inv = (1.0f - float(pixels[i + c]) / 255.0f) * alpha;
            pixels[i + c] = uint8_t(std::clamp(std::lround(inv * 255.0f), 0l, 255l));
        }
        pixels[i + 3u] = 255u;
    }
}

bool TryResolveTextureFromList(const std::vector<EditorTexture> &textures,
                               const std::string &requestedPath, std::vector<uint8_t> &outRgba,
                               uint32_t &outWidth, uint32_t &outHeight)
{
    const std::string needle = NormalizeEditorAssetPath(requestedPath);
    const std::string needleStem = StripEditorImageExtension(needle);
    if (needle.empty())
    {
        return false;
    }

    for (const EditorTexture &tex : textures)
    {
        if (tex.width == 0 || tex.height == 0 ||
            tex.rgba.size() != size_t(tex.width) * size_t(tex.height) * 4u)
        {
            continue;
        }
        const std::string cand = NormalizeEditorAssetPath(tex.name);
        if (cand == needle || StripEditorImageExtension(cand) == needleStem ||
            ("textures/" + cand) == needle ||
            ("textures/" + StripEditorImageExtension(cand)) == needleStem)
        {
            outWidth = tex.width;
            outHeight = tex.height;
            outRgba = tex.rgba;
            return true;
        }
    }
    return false;
}

bool LoadOverlayMaterialPixels(
    const EditorAssetSource &assets, const EditorScene &scene,
    const std::vector<const std::vector<EditorTexture> *> *extraTextureLists,
    const std::string &imageName, std::vector<uint8_t> &outRgba, uint32_t &outWidth,
    uint32_t &outHeight)
{
    bool loaded = false;
    if (const EditorFormatAdapter *adapter = GetEditorFormatAdapter();
        adapter != nullptr && adapter->loadExternalImageRgba != nullptr)
    {
        std::string resolved;
        loaded = adapter->loadExternalImageRgba(&assets, imageName, outRgba, outWidth, outHeight,
                                                resolved);
    }
    else
    {
        loaded = LoadEditorExternalImageRgba(assets, imageName, outWidth, outHeight, outRgba);
    }

    if (!loaded)
    {
        loaded = TryResolveTextureFromList(scene.textures, imageName, outRgba, outWidth, outHeight);
    }
    if (!loaded && extraTextureLists != nullptr)
    {
        for (const std::vector<EditorTexture> *list : *extraTextureLists)
        {
            if (list != nullptr &&
                TryResolveTextureFromList(*list, imageName, outRgba, outWidth, outHeight))
            {
                loaded = true;
                break;
            }
        }
    }
    return loaded && outWidth > 0 && outHeight > 0 &&
           outRgba.size() == size_t(outWidth) * size_t(outHeight) * 4u;
}

void BuildOverlayScreenEmissionRme(const std::vector<uint8_t> &rgba, size_t pxCount,
                                   bool maskByAlpha, std::vector<uint8_t> &rme)
{
    rme.resize(pxCount * 4u, 0u);
    for (size_t p = 0; p < pxCount; p++)
    {
        uint8_t peak = std::max({ rgba[p * 4u + 0u], rgba[p * 4u + 1u], rgba[p * 4u + 2u] });
        if (maskByAlpha)
        {
            const float a = float(rgba[p * 4u + 3u]) / 255.0f;
            peak = uint8_t(std::clamp(std::lround(float(peak) * a), 0l, 255l));
        }
        rme[p * 4u + 0u] = 255u;
        rme[p * 4u + 1u] = 0u;
        rme[p * 4u + 2u] = peak;
        rme[p * 4u + 3u] = 0u;
    }
}

void ComputeEnvironmentTexCoord(const EditorCameraBasis &cam, const float pos[3],
                                const float normal[3], float out[2])
{
    float view[3] = {
        pos[0] - cam.origin[0],
        pos[1] - cam.origin[1],
        pos[2] - cam.origin[2],
    };
    const float len = std::sqrt(view[0] * view[0] + view[1] * view[1] + view[2] * view[2]);
    if (len <= 1.0e-4f)
    {
        out[0] = 0.5f;
        out[1] = 0.5f;
        return;
    }
    view[0] /= len;
    view[1] /= len;
    view[2] /= len;

    const float facing = view[0] * normal[0] + view[1] * normal[1] + view[2] * normal[2];
    const float refl[3] = {
        view[0] - 2.0f * facing * normal[0],
        view[1] - 2.0f * facing * normal[1],
        view[2] - 2.0f * facing * normal[2],
    };

    const float eyeX =
        -(refl[0] * cam.right[0] + refl[1] * cam.right[1] + refl[2] * cam.right[2]);
    const float eyeY = refl[0] * cam.up[0] + refl[1] * cam.up[1] + refl[2] * cam.up[2];
    const float eyeZ =
        -(refl[0] * cam.forward[0] + refl[1] * cam.forward[1] + refl[2] * cam.forward[2]);

    const float denom =
        2.0f * std::sqrt(eyeX * eyeX + eyeY * eyeY + (eyeZ + 1.0f) * (eyeZ + 1.0f));
    if (denom <= 1.0e-4f)
    {
        out[0] = 0.5f;
        out[1] = 0.5f;
        return;
    }
    out[0] = 0.5f + eyeX / denom;
    out[1] = 0.5f - eyeY / denom;
}

void DeformAutoSpriteQuad(QrVertex quad[4], const EditorCameraBasis &cam)
{
    float mid[3] = {};
    float uvMin[2] = { quad[0].texCoord[0], quad[0].texCoord[1] };
    float uvMax[2] = { quad[0].texCoord[0], quad[0].texCoord[1] };
    for (int i = 0; i < 4; i++)
    {
        for (int c = 0; c < 3; c++)
        {
            mid[c] += quad[i].position[c];
        }
        uvMin[0] = std::min(uvMin[0], quad[i].texCoord[0]);
        uvMax[0] = std::max(uvMax[0], quad[i].texCoord[0]);
        uvMin[1] = std::min(uvMin[1], quad[i].texCoord[1]);
        uvMax[1] = std::max(uvMax[1], quad[i].texCoord[1]);
    }
    mid[0] *= 0.25f;
    mid[1] *= 0.25f;
    mid[2] *= 0.25f;

    float distSum = 0.0f;
    for (int i = 0; i < 4; i++)
    {
        const float dx = quad[i].position[0] - mid[0];
        const float dy = quad[i].position[1] - mid[1];
        const float dz = quad[i].position[2] - mid[2];
        distSum += std::sqrt(dx * dx + dy * dy + dz * dz);
    }
    const float radius = (distSum * 0.25f) * 0.70710678f;
    const float left[3] = { -cam.right[0] * radius, -cam.right[1] * radius,
                            -cam.right[2] * radius };
    const float up[3] = { cam.up[0] * radius, cam.up[1] * radius, cam.up[2] * radius };
    const float uvs[4][2] = {
        { uvMin[0], uvMin[1] }, { uvMax[0], uvMin[1] },
        { uvMax[0], uvMax[1] }, { uvMin[0], uvMax[1] },
    };
    static constexpr float kSigns[4][2] = {
        { 1.0f, 1.0f }, { -1.0f, 1.0f }, { -1.0f, -1.0f }, { 1.0f, -1.0f },
    };
    for (int i = 0; i < 4; i++)
    {
        for (int c = 0; c < 3; c++)
        {
            quad[i].position[c] = mid[c] + kSigns[i][0] * left[c] + kSigns[i][1] * up[c];
            quad[i].normal[c] = -cam.forward[c];
        }
        quad[i].texCoord[0] = uvs[i][0];
        quad[i].texCoord[1] = uvs[i][1];
    }
}

void ComputeQuadMinorAxis(const float mid[2][3], const EditorCameraBasis &cam, float outMinor[3])
{
    const float major[3] = {
        mid[1][0] - mid[0][0],
        mid[1][1] - mid[0][1],
        mid[1][2] - mid[0][2],
    };
    outMinor[0] = major[1] * cam.forward[2] - major[2] * cam.forward[1];
    outMinor[1] = major[2] * cam.forward[0] - major[0] * cam.forward[2];
    outMinor[2] = major[0] * cam.forward[1] - major[1] * cam.forward[0];
    const float minorLen = std::sqrt(outMinor[0] * outMinor[0] + outMinor[1] * outMinor[1] +
                                     outMinor[2] * outMinor[2]);
    if (minorLen > 1.0e-5f)
    {
        outMinor[0] /= minorLen;
        outMinor[1] /= minorLen;
        outMinor[2] /= minorLen;
        return;
    }
    outMinor[0] = cam.right[0];
    outMinor[1] = cam.right[1];
    outMinor[2] = cam.right[2];
}

int FindBestShortEdgePair(const QrVertex quad[4], float outEdgeLenSq[6])
{
    static constexpr uint32_t kEdgeVerts[6][2] = {
        { 0, 1 }, { 0, 2 }, { 0, 3 }, { 1, 2 }, { 1, 3 }, { 2, 3 },
    };
    for (int e = 0; e < 6; e++)
    {
        const QrVertex &a = quad[kEdgeVerts[e][0]];
        const QrVertex &b = quad[kEdgeVerts[e][1]];
        const float dx = a.position[0] - b.position[0];
        const float dy = a.position[1] - b.position[1];
        const float dz = a.position[2] - b.position[2];
        outEdgeLenSq[e] = dx * dx + dy * dy + dz * dz;
    }
    int bestPair = 0;
    float bestSum = outEdgeLenSq[0] + outEdgeLenSq[5];
    for (int p = 1; p < 3; p++)
    {
        const float sum = outEdgeLenSq[p] + outEdgeLenSq[5 - p];
        if (sum < bestSum)
        {
            bestSum = sum;
            bestPair = p;
        }
    }
    return bestPair;
}

void DeformAutoSprite2Quad(QrVertex quad[4], const uint32_t quadIdx[6], uint32_t baseVertex,
                           const EditorCameraBasis &cam)
{
    static constexpr uint32_t kEdgeVerts[6][2] = {
        { 0, 1 }, { 0, 2 }, { 0, 3 }, { 1, 2 }, { 1, 3 }, { 2, 3 },
    };
    float edgeLenSq[6] = {};
    const int bestPair = FindBestShortEdgePair(quad, edgeLenSq);
    const int shortEdges[2] = { bestPair, 5 - bestPair };
    float mid[2][3] = {};
    for (int j = 0; j < 2; j++)
    {
        const QrVertex &a = quad[kEdgeVerts[shortEdges[j]][0]];
        const QrVertex &b = quad[kEdgeVerts[shortEdges[j]][1]];
        for (int c = 0; c < 3; c++)
        {
            mid[j][c] = 0.5f * (a.position[c] + b.position[c]);
        }
    }

    float minor[3] = {};
    ComputeQuadMinorAxis(mid, cam, minor);
    for (int j = 0; j < 2; j++)
    {
        const uint32_t aLocal = kEdgeVerts[shortEdges[j]][0];
        const uint32_t bLocal = kEdgeVerts[shortEdges[j]][1];
        const float halfLen = 0.5f * std::sqrt(edgeLenSq[shortEdges[j]]);
        bool foundOrder = false;
        for (int k = 0; k < 5 && !foundOrder; k++)
        {
            foundOrder = (quadIdx[k] == baseVertex + aLocal && quadIdx[k + 1] == baseVertex + bLocal);
        }
        const float dirSign = foundOrder ? -1.0f : 1.0f;
        for (int c = 0; c < 3; c++)
        {
            quad[aLocal].position[c] = mid[j][c] + dirSign * halfLen * minor[c];
            quad[bLocal].position[c] = mid[j][c] - dirSign * halfLen * minor[c];
        }
    }
    for (int i = 0; i < 4; i++)
    {
        quad[i].normal[0] = -cam.forward[0];
        quad[i].normal[1] = -cam.forward[1];
        quad[i].normal[2] = -cam.forward[2];
    }
}

void DeformQuadInPlace(QrVertex quad[4], const uint32_t quadIdx[6], uint32_t baseVertex,
                       bool autoSprite2, const EditorCameraBasis &cam)
{
    if (!autoSprite2)
    {
        DeformAutoSpriteQuad(quad, cam);
        return;
    }
    DeformAutoSprite2Quad(quad, quadIdx, baseVertex, cam);
}

void SetSequentialQuadIndices(uint32_t *dst, uint32_t base)
{
    dst[0] = base + 0u;
    dst[1] = base + 1u;
    dst[2] = base + 2u;
    dst[3] = base + 0u;
    dst[4] = base + 2u;
    dst[5] = base + 3u;
}

bool AreSequentialQuads(const std::vector<QrVertex> &verts, const std::vector<uint32_t> &indices)
{
    if (verts.size() % 4u != 0u || indices.size() != (verts.size() / 4u) * 6u)
    {
        return false;
    }
    for (size_t q = 0; q < verts.size() / 4u; q++)
    {
        const uint32_t base = uint32_t(q * 4u);
        for (size_t k = 0; k < 6u; k++)
        {
            const uint32_t idx = indices[q * 6u + k];
            if (idx < base || idx >= base + 4u)
            {
                return false;
            }
        }
    }
    return true;
}

struct ExpandedMeshBuffers
{
    std::vector<QrVertex> verts;
    std::vector<uint32_t> indices;
};

bool CollectUniqueQuadVertices(const std::vector<uint32_t> &indices, size_t offset,
                               size_t vertCount, uint32_t unique[6], size_t &uniqueCount)
{
    uniqueCount = 0;
    for (size_t j = 0; j < 6u; j++)
    {
        const uint32_t idx = indices[offset + j];
        if (idx >= vertCount)
        {
            return false;
        }
        bool seen = false;
        for (size_t u = 0; u < uniqueCount && !seen; u++)
        {
            seen = (unique[u] == idx);
        }
        if (!seen)
        {
            unique[uniqueCount++] = idx;
        }
    }
    return true;
}

void AppendExpandedQuadGroup(const std::vector<QrVertex> &verts,
                             const std::vector<uint32_t> &indices, size_t offset,
                             bool autoSprite2, const EditorCameraBasis &cam,
                             ExpandedMeshBuffers &dst)
{
    uint32_t unique[6] = {};
    size_t uniqueCount = 0;
    if (!CollectUniqueQuadVertices(indices, offset, verts.size(), unique, uniqueCount))
    {
        return;
    }

    const uint32_t base = uint32_t(dst.verts.size());
    if (uniqueCount != 4u)
    {
        for (size_t j = 0; j < 6u; j++)
        {
            dst.verts.push_back(verts[indices[offset + j]]);
            dst.indices.push_back(base + uint32_t(j));
        }
        return;
    }

    QrVertex quad[4];
    uint32_t quadIdx[6] = {};
    for (int u = 0; u < 4; u++)
    {
        quad[u] = verts[unique[u]];
    }
    for (int j = 0; j < 6; j++)
    {
        const uint32_t srcIdx = indices[offset + j];
        for (uint32_t u = 0; u < 4u; u++)
        {
            if (unique[u] == srcIdx)
            {
                quadIdx[j] = base + u;
                break;
            }
        }
    }
    DeformQuadInPlace(quad, quadIdx, base, autoSprite2, cam);
    dst.verts.insert(dst.verts.end(), std::begin(quad), std::end(quad));
    if (!autoSprite2)
    {
        const size_t idxStart = dst.indices.size();
        dst.indices.resize(idxStart + 6u);
        SetSequentialQuadIndices(&dst.indices[idxStart], base);
    }
    else
    {
        dst.indices.insert(dst.indices.end(), std::begin(quadIdx), std::end(quadIdx));
    }
}

void ApplyOverlaySingleTcMod(const EditorTcMod &mod, float timeSeconds, std::vector<QrVertex> &out)
{
    switch (mod.type)
    {
    case EditorTcModType::Scale:
        for (QrVertex &v : out)
        {
            v.texCoord[0] *= mod.params[0];
            v.texCoord[1] *= mod.params[1];
        }
        break;
    case EditorTcModType::Scroll:
    {
        const float du = mod.params[0] * timeSeconds;
        const float dv = mod.params[1] * timeSeconds;
        for (QrVertex &v : out)
        {
            v.texCoord[0] += du;
            v.texCoord[1] += dv;
        }
        break;
    }
    case EditorTcModType::Rotate:
    {
        const float rad = -mod.params[0] * timeSeconds * (kOverlayPi / 180.0f);
        const float c = std::cos(rad);
        const float s = std::sin(rad);
        for (QrVertex &v : out)
        {
            const float du = v.texCoord[0] - 0.5f;
            const float dv = v.texCoord[1] - 0.5f;
            v.texCoord[0] = du * c - dv * s + 0.5f;
            v.texCoord[1] = du * s + dv * c + 0.5f;
        }
        break;
    }
    case EditorTcModType::Stretch:
    {
        const float w = EvaluateEditorWave(mod.wave, mod.params[0], mod.params[1], mod.params[2],
                                           mod.params[3], timeSeconds);
        const float inv = 1.0f / std::max(0.001f, w);
        for (QrVertex &v : out)
        {
            v.texCoord[0] = (v.texCoord[0] - 0.5f) * inv + 0.5f;
            v.texCoord[1] = (v.texCoord[1] - 0.5f) * inv + 0.5f;
        }
        break;
    }
    case EditorTcModType::Turb:
    {
        const float amp = mod.params[1];
        const float now = mod.params[2] + timeSeconds * mod.params[3];
        for (QrVertex &v : out)
        {
            v.texCoord[0] +=
                std::sin(((v.position[0] + v.position[2]) * 0.001f * mod.params[3] + now) * 2.0f *
                         kOverlayPi) *
                amp;
            v.texCoord[1] +=
                std::sin((v.position[1] * 0.001f * mod.params[3] + now) * 2.0f * kOverlayPi) * amp;
        }
        break;
    }
    }
}

void ApplyOverlayTcMods(const EditorOverlayStage &stage, float timeSeconds,
                        const std::vector<QrVertex> &source, std::vector<QrVertex> &out)
{
    out = source;
    for (const EditorTcMod &mod : stage.tcMods)
    {
        ApplyOverlaySingleTcMod(mod, timeSeconds, out);
    }
}

const std::string &ActiveOverlayStageTexture(const EditorOverlayStage &stage, float timeSeconds)
{
    if (stage.animationMaps.empty() || stage.animationFps <= 0.0f)
    {
        return stage.map;
    }
    const size_t frame =
        size_t(std::floor(std::max(timeSeconds, 0.0f) * stage.animationFps)) %
        stage.animationMaps.size();
    return stage.animationMaps[frame];
}

void StripImageExtensionNormalizedInPlace(std::string &normalized)
{
    static constexpr std::array<std::string_view, 6> kExts = {
        ".tga", ".jpg", ".jpeg", ".png", ".pcx", ".bmp"
    };
    for (const std::string_view ext : kExts)
    {
        if (normalized.size() > ext.size() &&
            normalized.compare(normalized.size() - ext.size(), ext.size(), ext) == 0)
        {
            normalized.resize(normalized.size() - ext.size());
            return;
        }
    }
}

bool IsSimpleAlphaBlendOverlay(const EditorOverlayStage &stage, float surfaceLight)
{
    if (stage.animated || stage.isEnvironment || stage.rgbWave != EditorWaveType::None ||
        stage.alphaWave != EditorWaveType::None || surfaceLight > 0.0f)
    {
        return false;
    }
    const bool normalAlpha = stage.blendSrc == QR_BLEND_FACTOR_SRC_ALPHA &&
                             stage.blendDst == QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    const bool invAlpha = stage.blendSrc == QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA &&
                          stage.blendDst == QR_BLEND_FACTOR_SRC_ALPHA;
    return normalAlpha || invAlpha;
}

bool HasEffectiveTracedBase(const EditorOverlayUploadInput &input)
{
    return input.tracedBase || input.promotedOverlayToTraced;
}

bool ShouldSkipTracedOverlayStage(const EditorOverlayUploadInput &input,
                                   const std::string &baseMap, size_t stageIndex,
                                   const EditorOverlayStage &stage, bool isAdditive,
                                   std::string &scratchA, std::string &scratchB)
{
    if (input.explicitEmissiveStage >= 0 && int32_t(stageIndex) == input.explicitEmissiveStage)
    {
        return false;
    }
    if (input.metallicEnvBase)
    {
        return !isAdditive || stageIndex <= input.baseStageIndex;
    }
    if (!HasEffectiveTracedBase(input))
    {
        return false;
    }
    if (stage.blendSrc == QR_BLEND_FACTOR_DST_COLOR && stage.blendDst == QR_BLEND_FACTOR_ZERO)
    {
        NormalizeAssetPathInto(stage.map, scratchA);
        NormalizeAssetPathInto(baseMap, scratchB);
        if (scratchA == scratchB || scratchA == "textures/sfx/shadow")
        {
            return true;
        }
    }
    return IsSimpleAlphaBlendOverlay(stage, input.surfaceLight);
}

struct OverlayStageBlendState
{
    QrBlendFactor source = QR_BLEND_FACTOR_ONE;
    QrBlendFactor destination = QR_BLEND_FACTOR_ZERO;
    uint32_t pipelineState = QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST;
    bool isAdditive = false;
    bool effectiveBlended = false;
    bool cleanAdditiveBlack = false;
    bool invertForDarken = false;
    bool useDarkenStrength = false;
    EditorAlphaMatteMode alphaMatteMode = EditorAlphaMatteMode::None;
    float alphaMatteThreshold = kEditorDefaultAlphaMatteThreshold;
    float alphaMatteSoftness = kEditorDefaultAlphaMatteSoftness;
};

bool IsMultiplyBlendFactor(QrBlendFactor src, QrBlendFactor dst)
{
    return (src == QR_BLEND_FACTOR_DST_COLOR && dst == QR_BLEND_FACTOR_ZERO) ||
           (src == QR_BLEND_FACTOR_ZERO && dst == QR_BLEND_FACTOR_SRC_COLOR);
}

bool IsInverseDarkenBlendFactor(QrBlendFactor src, QrBlendFactor dst)
{
    return src == QR_BLEND_FACTOR_ZERO && dst == QR_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
}

bool IsAdditiveBlendFactor(const EditorOverlayStage &stage, const OverlayStageBlendState &out)
{
    if (stage.additive)
    {
        return true;
    }
    if (out.source == QR_BLEND_FACTOR_ONE && out.destination == QR_BLEND_FACTOR_ONE)
    {
        return true;
    }
    return out.source == QR_BLEND_FACTOR_SRC_ALPHA && out.destination == QR_BLEND_FACTOR_ONE;
}

void ApplyInheritAlphaScaleDarken(float alphaScale, OverlayStageBlendState &out)
{
    if (alphaScale >= 0.999f)
    {
        return;
    }
    if (IsMultiplyBlendFactor(out.source, out.destination))
    {
        out.source = QR_BLEND_FACTOR_ZERO;
        out.destination = QR_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        out.pipelineState =
            QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST | QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE;
        out.effectiveBlended = true;
        out.invertForDarken = true;
        out.useDarkenStrength = true;
    }
    else if (IsInverseDarkenBlendFactor(out.source, out.destination))
    {
        out.useDarkenStrength = true;
    }
}

void ResolveStageBlendFromInherit(const EditorOverlayUploadInput &input,
                                  const EditorOverlayStage &stage, OverlayStageBlendState &out)
{
    out.source = stage.blendSrc;
    out.destination = stage.blendDst;
    out.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST;
    out.effectiveBlended = stage.blended;
    if (stage.blended)
    {
        out.pipelineState |= QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE;
    }
    else
    {
        if (!input.cutoutUnderlay)
        {
            out.pipelineState |= QR_RASTERIZED_GEOMETRY_STATE_DEPTH_WRITE;
        }
        out.source = QR_BLEND_FACTOR_ONE;
        out.destination = QR_BLEND_FACTOR_ZERO;
    }
    if (stage.alphaTested)
    {
        out.pipelineState |= QR_RASTERIZED_GEOMETRY_STATE_ALPHA_TEST;
    }

    ApplyInheritAlphaScaleDarken(input.alphaScale, out);
    out.isAdditive = IsAdditiveBlendFactor(stage, out);
    out.cleanAdditiveBlack = out.isAdditive && !stage.isEnvironment;
}

void ApplyMatteBlendToStageState(EditorAlphaMatteMode mode, float threshold, float softness,
                                 bool keepAdditive, OverlayStageBlendState &out)
{
    out.alphaMatteMode = mode;
    out.alphaMatteThreshold = threshold;
    out.alphaMatteSoftness = softness;
    out.pipelineState =
        QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST | QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE;
    out.effectiveBlended = true;
    out.invertForDarken = false;
    out.useDarkenStrength = false;
    out.source = QR_BLEND_FACTOR_SRC_ALPHA;
    out.destination = keepAdditive ? QR_BLEND_FACTOR_ONE : QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
}

void ResolveExplicitMatteStageBlend(const EditorOverlayUploadInput &input,
                                    EditorAlphaMatteMode mode, OverlayStageBlendState &out)
{
    const bool useInputTunables = (input.alphaMatteMode == mode);
    const float thresh =
        useInputTunables ? input.alphaMatteThreshold : kEditorDefaultAlphaMatteThreshold;
    const float soft =
        useInputTunables ? input.alphaMatteSoftness : kEditorDefaultAlphaMatteSoftness;
    ApplyMatteBlendToStageState(mode, thresh, soft, false, out);
}

OverlayStageBlendState ResolveOverlayStageBlendAndState(const EditorOverlayUploadInput &input,
                                                        const EditorOverlayStage &stage)
{
    OverlayStageBlendState out;
    switch (input.blendModeOverride)
    {
    case EditorOverlayBlendMode::Alpha:
        out.source = QR_BLEND_FACTOR_SRC_ALPHA;
        out.destination = QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        out.pipelineState =
            QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST | QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE;
        out.effectiveBlended = true;
        return out;
    case EditorOverlayBlendMode::Darken:
        out.source = QR_BLEND_FACTOR_ZERO;
        out.destination = QR_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        out.pipelineState =
            QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST | QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE;
        out.effectiveBlended = true;
        out.invertForDarken =
            !(stage.darkenDecal || (stage.blendSrc == QR_BLEND_FACTOR_ZERO &&
                                    stage.blendDst == QR_BLEND_FACTOR_ONE_MINUS_SRC_COLOR));
        out.useDarkenStrength = true;
        return out;
    case EditorOverlayBlendMode::Additive:
        out.source = QR_BLEND_FACTOR_SRC_ALPHA;
        out.destination = QR_BLEND_FACTOR_ONE;
        out.pipelineState =
            QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST | QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE;
        out.effectiveBlended = true;
        out.isAdditive = true;
        out.cleanAdditiveBlack = !stage.isEnvironment;
        return out;
    case EditorOverlayBlendMode::Cutout:
        out.source = QR_BLEND_FACTOR_ONE;
        out.destination = QR_BLEND_FACTOR_ZERO;
        out.pipelineState =
            QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST | QR_RASTERIZED_GEOMETRY_STATE_ALPHA_TEST;
        if (!input.cutoutUnderlay)
        {
            out.pipelineState |= QR_RASTERIZED_GEOMETRY_STATE_DEPTH_WRITE;
        }
        return out;
    case EditorOverlayBlendMode::UnmatteBlack:
        ResolveExplicitMatteStageBlend(input, EditorAlphaMatteMode::Black, out);
        return out;
    case EditorOverlayBlendMode::UnmatteWhite:
        ResolveExplicitMatteStageBlend(input, EditorAlphaMatteMode::White, out);
        return out;
    case EditorOverlayBlendMode::Screen:
        out.source = QR_BLEND_FACTOR_ONE;
        out.destination = QR_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        out.pipelineState =
            QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST | QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE;
        out.effectiveBlended = true;
        out.cleanAdditiveBlack = !stage.isEnvironment;
        return out;
    case EditorOverlayBlendMode::Inherit:
    default:
        ResolveStageBlendFromInherit(input, stage, out);
        if (input.alphaMatteMode != EditorAlphaMatteMode::None && !stage.isEnvironment &&
            !stage.isLightmap)
        {
            ApplyMatteBlendToStageState(input.alphaMatteMode, input.alphaMatteThreshold,
                                        input.alphaMatteSoftness, out.isAdditive, out);
        }
        return out;
    }
}

void PrepareOverlayStageVertices(const EditorOverlayUploadInput &input,
                               const EditorOverlayStage &stage, const EditorCameraBasis &cam,
                               float timeSeconds, std::vector<QrVertex> &stageVertices,
                               std::vector<QrVertex> &modVertices)
{
    stageVertices = *input.vertices;
    if (std::fabs(input.normalOffsetUnits) > 1.0e-4f && input.indices != nullptr)
    {
        OffsetEditorVerticesAlongSmoothNormals(stageVertices, *input.indices,
                                               input.normalOffsetUnits);
    }
    if (stage.isEnvironment)
    {
        for (QrVertex &v : stageVertices)
        {
            ComputeEnvironmentTexCoord(cam, v.position, v.normal, v.texCoord);
        }
    }
    if (!stage.tcMods.empty())
    {
        ApplyOverlayTcMods(stage, timeSeconds, stageVertices, modVertices);
        stageVertices.swap(modVertices);
    }

    const bool keepRgb =
        !input.cutoutUnderlay &&
        (stage.rgbGen == EditorColorGen::Vertex || stage.rgbGen == EditorColorGen::Entity);
    const bool keepAlpha =
        stage.alphaGen == EditorAlphaGen::Vertex || stage.alphaGen == EditorAlphaGen::Entity;
    for (QrVertex &v : stageVertices)
    {
        const uint32_t c = v.packedColor;
        const uint32_t rgb = keepRgb ? (c & 0x00FFFFFFu) : 0x00FFFFFFu;
        const uint32_t a = keepAlpha ? (c & 0xFF000000u) : 0xFF000000u;
        v.packedColor = rgb | a;
        v.position[0] = EditorMetersLength(v.position[0]);
        v.position[1] = EditorMetersLength(v.position[1]);
        v.position[2] = EditorMetersLength(v.position[2]);
    }
}

using OverlayResolveReqFn = std::function<QrMaterial(const EditorOverlayMaterialRequest &)>;

struct OverlayStageUploadState
{
    QrInstance instance = nullptr;
    const EditorOverlayUploadInput *input = nullptr;
    const EditorCameraBasis *cam = nullptr;
    float timeSeconds = 0.0f;
    const std::string *baseMap = nullptr;
    const OverlayResolveReqFn *resolveMat = nullptr;
    EditorOverlayScratch *scratch = nullptr;
    const EditorOverlayCache *staticOverlayCache = nullptr;
};

bool ShouldAddScreenEmissionToOverlayStage(const EditorOverlayUploadInput &input, size_t stageIndex,
                                           const EditorOverlayStage &stage,
                                           const OverlayStageBlendState &blend)
{
    if (!input.allowEmissive)
    {
        return false;
    }
    const bool waveNotDim = stage.rgbWave == EditorWaveType::None ||
                            (stage.rgbWaveBase + std::fabs(stage.rgbWaveAmplitude)) > 0.35f;
    if (input.explicitEmissiveStage >= 0)
    {
        return int32_t(stageIndex) == input.explicitEmissiveStage && waveNotDim;
    }
    const bool isSelfLitOpaque =
        !blend.effectiveBlended && (input.surfaceLight > 0.0f || input.cutoutUnderlay);
    return ((blend.isAdditive && !stage.isEnvironment) || isSelfLitOpaque) && waveNotDim;
}

bool IsOverlayStageEmissive(const EditorOverlayUploadInput &input, size_t stageIndex,
                            const EditorOverlayStage &stage, const OverlayStageBlendState &blend)
{
    if (input.explicitEmissiveStage >= 0)
    {
        return int32_t(stageIndex) == input.explicitEmissiveStage;
    }
    return (blend.isAdditive && !stage.isEnvironment) || input.cutoutUnderlay ||
           (!blend.effectiveBlended && input.surfaceLight > 0.0f);
}

float ComputeOverlayStageRgbScale(const EditorOverlayUploadInput &input, size_t stageIndex,
                                  const EditorOverlayStage &stage,
                                  const OverlayStageBlendState &blend, float timeSeconds)
{
    const float rgbWave = EvaluateEditorWave(stage.rgbWave, stage.rgbWaveBase,
                                             stage.rgbWaveAmplitude, stage.rgbWavePhase,
                                             stage.rgbWaveFrequency, timeSeconds);
    const float gain =
        (blend.isAdditive || (!blend.effectiveBlended && input.surfaceLight > 0.0f)) ? 1.5f : 1.0f;
    if (IsOverlayStageEmissive(input, stageIndex, stage, blend))
    {
        const float baseFactor =
            (HasEffectiveTracedBase(input) && !input.cutoutUnderlay) ? 1.0f : input.colorScale;
        return rgbWave * gain * baseFactor * input.emissiveScale;
    }
    return rgbWave * gain * input.colorScale;
}

const std::string &ResolveOverlayStageTextureName(const EditorOverlayUploadInput &input,
                                                  size_t stageIndex,
                                                  const EditorOverlayStage &stage,
                                                  const OverlayStageBlendState &blend,
                                                  const std::string &activeTexture,
                                                  std::string &scratchA, std::string &scratchB)
{
    const bool isBaseOverride =
        stageIndex == input.baseStageIndex && !input.baseTextureOverride.empty() &&
        !stage.isLightmap && !stage.isWhite && !stage.isEnvironment;
    if (input.explicitEmissiveStage < 0 && !stage.animated &&
        !input.emissiveTextureOverride.empty() &&
        IsOverlayStageEmissive(input, stageIndex, stage, blend))
    {
        NormalizeAssetPathInto(activeTexture, scratchA);
        StripImageExtensionNormalizedInPlace(scratchA);
        NormalizeAssetPathInto(input.defaultEmissiveTexture, scratchB);
        StripImageExtensionNormalizedInPlace(scratchB);
        if (!scratchB.empty() && scratchA == scratchB)
        {
            return input.emissiveTextureOverride;
        }
    }
    return isBaseOverride ? input.baseTextureOverride : activeTexture;
}

bool HasNonIdentityOverlayTexTransform(const EditorOverlayUploadInput &input)
{
    return input.texCoordScale[0] != 1.0f || input.texCoordScale[1] != 1.0f ||
           input.texCoordOffset[0] != 0.0f || input.texCoordOffset[1] != 0.0f;
}

void ApplyOverlayDynamicTexCoordTransform(const EditorOverlayUploadInput &input,
                                          const EditorOverlayStage &stage,
                                          QrGeometryUploadInfo &info)
{
    if (!stage.isEnvironment)
    {
        info.texCoordScale[0] = input.texCoordScale[0];
        info.texCoordScale[1] = input.texCoordScale[1];
        info.texCoordOffset[0] = input.texCoordOffset[0];
        info.texCoordOffset[1] = input.texCoordOffset[1];
        if (HasNonIdentityOverlayTexTransform(input))
        {
            info.flags |= QR_GEOMETRY_UPLOAD_TEXCOORD_TRANSFORM_BIT;
        }
        return;
    }
    info.texCoordScale[0] = 1.0f;
    info.texCoordScale[1] = 1.0f;
}

void ApplyOverlayRasterTexCoordTransform(const EditorOverlayUploadInput &input,
                                         const EditorOverlayStage &stage,
                                         QrRasterizedGeometryUploadInfo &info)
{
    if (!stage.isEnvironment)
    {
        info.texCoordScale[0] = input.texCoordScale[0];
        info.texCoordScale[1] = input.texCoordScale[1];
        info.texCoordOffset[0] = input.texCoordOffset[0];
        info.texCoordOffset[1] = input.texCoordOffset[1];
        if (HasNonIdentityOverlayTexTransform(input))
        {
            info.pipelineState |= QR_RASTERIZED_GEOMETRY_STATE_TEXCOORD_TRANSFORM;
        }
        return;
    }
    info.texCoordScale[0] = 1.0f;
    info.texCoordScale[1] = 1.0f;
}

bool ShouldUploadDynamicEmissiveStage(const EditorOverlayUploadInput &input, bool addScreenEmission,
                                      float rgbScale)
{
    if (!input.allowEmissive ||
        input.overlaySurfaceIndex == (std::numeric_limits<size_t>::max)() || input.isDtalLight ||
        !addScreenEmission || input.emissiveScale <= 1.0e-4f || rgbScale <= 1.0e-4f)
    {
        return false;
    }
    return !HasEffectiveTracedBase(input) || input.cutoutUnderlay || input.hasAnimatedEmissiveStage;
}

void AppendBackfacingOverlayTriangles(const std::vector<QrVertex> &srcVertices,
                                      const std::vector<uint32_t> &srcIndices, float offsetMeters,
                                      std::vector<QrVertex> &rayVerts,
                                      std::vector<uint32_t> &rayIndices)
{
    const uint32_t baseIdx = uint32_t(rayVerts.size());
    for (const QrVertex &src : srcVertices)
    {
        QrVertex v = src;
        v.position[0] -= v.normal[0] * offsetMeters;
        v.position[1] -= v.normal[1] * offsetMeters;
        v.position[2] -= v.normal[2] * offsetMeters;
        v.normal[0] = -v.normal[0];
        v.normal[1] = -v.normal[1];
        v.normal[2] = -v.normal[2];
        rayVerts.push_back(v);
    }
    const size_t idxCount = srcIndices.size();
    rayIndices.reserve(idxCount * 2u);
    for (size_t i = 0; i + 2u < idxCount; i += 3u)
    {
        rayIndices.push_back(baseIdx + srcIndices[i + 0u]);
        rayIndices.push_back(baseIdx + srcIndices[i + 2u]);
        rayIndices.push_back(baseIdx + srcIndices[i + 1u]);
    }
}

void BuildEmissiveOverlayStageGeometry(const std::vector<QrVertex> &stageVertices,
                                       const std::vector<uint32_t> &indices, size_t stageIndex,
                                       bool duplicateBackfaces, std::vector<QrVertex> &rayVerts,
                                       std::vector<uint32_t> &rayIndices)
{
    const float stageOffsetMeters = float(stageIndex) * 0.00125f;
    rayVerts.clear();
    rayVerts.reserve(duplicateBackfaces ? stageVertices.size() * 2u : stageVertices.size());
    for (const QrVertex &src : stageVertices)
    {
        QrVertex v = src;
        v.position[0] += v.normal[0] * stageOffsetMeters;
        v.position[1] += v.normal[1] * stageOffsetMeters;
        v.position[2] += v.normal[2] * stageOffsetMeters;
        rayVerts.push_back(v);
    }

    rayIndices = indices;
    if (duplicateBackfaces)
    {
        AppendBackfacingOverlayTriangles(stageVertices, indices, stageOffsetMeters, rayVerts,
                                         rayIndices);
    }
}

QrGeometryPassThroughType OverlayEmissivePassThrough(const EditorOverlayStage &stage,
                                                     const OverlayStageBlendState &blend)
{
    const bool useCutoutMask = blend.isAdditive || stage.alphaTested || stage.blended ||
                               blend.alphaMatteMode != EditorAlphaMatteMode::None;
    return useCutoutMask ? QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED
                         : QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
}

EditorStaticEmissiveOverlayEntry MakeStaticEmissiveEntry(
    const EditorOverlayUploadInput &input, const EditorOverlayStage &stage, QrMaterial material,
    QrGeometryPassThroughType passThroughType, float emissionScale)
{
    EditorStaticEmissiveOverlayEntry entry;
    entry.material = material;
    entry.passThroughType = passThroughType;
    entry.emissionScale = emissionScale;
    entry.tintColor[0] = std::max(0.0f, input.tintColor[0]);
    entry.tintColor[1] = std::max(0.0f, input.tintColor[1]);
    entry.tintColor[2] = std::max(0.0f, input.tintColor[2]);
    if (!stage.isEnvironment)
    {
        entry.texCoordScale[0] = input.texCoordScale[0];
        entry.texCoordScale[1] = input.texCoordScale[1];
        entry.texCoordOffset[0] = input.texCoordOffset[0];
        entry.texCoordOffset[1] = input.texCoordOffset[1];
    }
    return entry;
}

void UploadDynamicEmissiveOverlayStage(const OverlayStageUploadState &ctx, size_t stageIndex,
                                       const EditorOverlayStage &stage, QrMaterial material,
                                       const OverlayStageBlendState &blend,
                                       bool addScreenEmission, float rgbScale)
{
    const EditorOverlayUploadInput &input = *ctx.input;
    if (!ShouldUploadDynamicEmissiveStage(input, addScreenEmission, rgbScale))
    {
        return;
    }

    const float tr = std::max(0.0f, input.tintColor[0]);
    const float tg = std::max(0.0f, input.tintColor[1]);
    const float tb = std::max(0.0f, input.tintColor[2]);
    const float maxTint = std::max({ tr, tg, tb });
    if (maxTint <= 1.0e-4f)
    {
        return;
    }

    const float emissionScale = std::max(0.0f, rgbScale);
    const QrGeometryPassThroughType passThroughType = OverlayEmissivePassThrough(stage, blend);
    const EditorStaticEmissiveOverlayEntry staticEntry =
        MakeStaticEmissiveEntry(input, stage, material, passThroughType, emissionScale);
    if (ctx.staticOverlayCache != nullptr &&
        ctx.staticOverlayCache->IsStaticEmissiveOverlayUploaded(
            input.overlaySurfaceIndex, stageIndex, staticEntry))
    {
        return;
    }

    const bool duplicateBackfaces = input.twoSided || !HasEffectiveTracedBase(input);
    BuildEmissiveOverlayStageGeometry(ctx.scratch->stageVertices, *input.indices, stageIndex,
                                      duplicateBackfaces, ctx.scratch->rayVerts,
                                      ctx.scratch->rayIndices);

    QrGeometryUploadInfo info = {};
    info.uniqueID =
        0x50000000ull + (uint64_t(input.overlaySurfaceIndex) << 8u) + uint64_t(stageIndex & 0xFFu);
    info.flags = QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT | QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT;
    info.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
    info.passThroughType = passThroughType;
    info.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON_VIEWER;
    info.vertexCount = uint32_t(ctx.scratch->rayVerts.size());
    info.pVertices = ctx.scratch->rayVerts.data();
    info.indexCount = uint32_t(ctx.scratch->rayIndices.size());
    info.pIndices = ctx.scratch->rayIndices.data();
    info.layerColors[0] = { emissionScale * tr, emissionScale * tg, emissionScale * tb, 1.0f };
    info.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    ApplyOverlayDynamicTexCoordTransform(input, stage, info);
    info.defaultRoughness = kEditorDefaultRoughness;
    info.defaultEmission = std::clamp(emissionScale * maxTint, 0.0f, 1.0f);
    info.geomMaterial.layerMaterials[0] = material;
    info.transform.matrix[0][0] = 1.0f;
    info.transform.matrix[1][1] = 1.0f;
    info.transform.matrix[2][2] = 1.0f;
    qrUploadGeometry(ctx.instance, &info);
}

bool ShouldSkipOverlayStagePreCheck(const EditorOverlayUploadInput &input, size_t stageIndex)
{
    if (input.skipAllRasterStages ||
        (stageIndex < 32u && ((input.disabledStagesMask >> stageIndex) & 1u) != 0u))
    {
        return true;
    }
    const EditorOverlayStage &stage = (*input.stages)[stageIndex];
    if (input.suppressEnvironmentStages && stage.isEnvironment)
    {
        return true;
    }
    return input.promotedOverlayToTraced && stageIndex == input.baseStageIndex;
}

void AssignOverlayStageInfoColor(const EditorOverlayUploadInput &input,
                                 const OverlayStageBlendState &blend, float rgbScale,
                                 float effectiveAlpha, QrRasterizedGeometryUploadInfo &info)
{
    if (blend.useDarkenStrength)
    {
        info.color = {
            effectiveAlpha * std::max(0.0f, input.tintColor[0]),
            effectiveAlpha * std::max(0.0f, input.tintColor[1]),
            effectiveAlpha * std::max(0.0f, input.tintColor[2]),
            1.0f,
        };
        return;
    }
    info.color = {
        rgbScale * std::max(0.0f, input.tintColor[0]),
        rgbScale * std::max(0.0f, input.tintColor[1]),
        rgbScale * std::max(0.0f, input.tintColor[2]),
        effectiveAlpha,
    };
}

void UploadSingleOverlayStage(const OverlayStageUploadState &ctx, size_t stageIndex)
{
    const EditorOverlayUploadInput &input = *ctx.input;
    if (ShouldSkipOverlayStagePreCheck(input, stageIndex))
    {
        return;
    }

    const EditorOverlayStage &stage = (*input.stages)[stageIndex];
    const std::string &activeTexture = ActiveOverlayStageTexture(stage, ctx.timeSeconds);
    if (activeTexture.empty() || stage.isLightmap)
    {
        return;
    }

    const OverlayStageBlendState blend = ResolveOverlayStageBlendAndState(input, stage);
    if (!input.cutoutUnderlay && input.blendModeOverride == EditorOverlayBlendMode::Inherit &&
        ShouldSkipTracedOverlayStage(input, *ctx.baseMap, stageIndex, stage, blend.isAdditive,
                                     ctx.scratch->pathScratchA, ctx.scratch->pathScratchB))
    {
        return;
    }

    float rgbScale =
        ComputeOverlayStageRgbScale(input, stageIndex, stage, blend, ctx.timeSeconds);
    if (rgbScale <= 1.0e-4f)
    {
        return;
    }

    const std::string &textureName =
        ResolveOverlayStageTextureName(input, stageIndex, stage, blend, activeTexture,
                                       ctx.scratch->pathScratchA, ctx.scratch->pathScratchB);
    const bool addScreenEmission =
        ShouldAddScreenEmissionToOverlayStage(input, stageIndex, stage, blend);
    EditorOverlayMaterialRequest matReq;
    matReq.imageName = textureName;
    matReq.clampMap = stage.clampMap;
    matReq.cleanAdditiveBlack = blend.cleanAdditiveBlack;
    matReq.addScreenEmission = addScreenEmission;
    matReq.invertForDarken = blend.invertForDarken;
    matReq.alphaMatteMode = blend.alphaMatteMode;
    matReq.alphaMatteThreshold = blend.alphaMatteThreshold;
    matReq.alphaMatteSoftness = blend.alphaMatteSoftness;
    const QrMaterial material = (*ctx.resolveMat)(matReq);
    if (material == QR_NO_MATERIAL)
    {
        return;
    }

    PrepareOverlayStageVertices(input, stage, *ctx.cam, ctx.timeSeconds, ctx.scratch->stageVertices,
                                ctx.scratch->modVertices);

    const float alphaWave = EvaluateEditorWave(stage.alphaWave, stage.alphaWaveBase,
                                               stage.alphaWaveAmplitude, stage.alphaWavePhase,
                                               stage.alphaWaveFrequency, ctx.timeSeconds);
    const float effectiveAlpha = std::clamp(alphaWave * input.alphaScale, 0.0f, 1.0f);
    if (blend.source == QR_BLEND_FACTOR_ONE &&
        (blend.destination == QR_BLEND_FACTOR_ONE ||
         blend.destination == QR_BLEND_FACTOR_ONE_MINUS_SRC_COLOR))
    {
        rgbScale *= effectiveAlpha;
    }

    QrRasterizedGeometryUploadInfo info = {};
    info.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT;
    info.vertexCount = uint32_t(ctx.scratch->stageVertices.size());
    info.pVertices = ctx.scratch->stageVertices.data();
    info.indexCount = uint32_t(input.indices->size());
    info.pIndices = input.indices->data();
    info.transform.matrix[0][0] = 1.0f;
    info.transform.matrix[1][1] = 1.0f;
    info.transform.matrix[2][2] = 1.0f;
    AssignOverlayStageInfoColor(input, blend, rgbScale, effectiveAlpha, info);
    info.material = material;
    info.pipelineState = blend.pipelineState;
    ApplyOverlayRasterTexCoordTransform(input, stage, info);
    info.blendFuncSrc = blend.source;
    info.blendFuncDst = blend.destination;
    qrUploadRasterizedGeometry(ctx.instance, &info, nullptr, nullptr);
    const bool useScaledDynamic =
        blend.source == QR_BLEND_FACTOR_SRC_ALPHA && blend.destination == QR_BLEND_FACTOR_ONE;
    const float dynamicScale = useScaledDynamic ? (rgbScale * effectiveAlpha) : rgbScale;
    UploadDynamicEmissiveOverlayStage(ctx, stageIndex, stage, material, blend,
                                      addScreenEmission, dynamicScale);
}

bool DefaultOverlayUsesAutoEmissive(const EditorTexture *tex, bool hasAnimatedEmissiveStage)
{
    return tex != nullptr && !tex->isNonTracedOverlay &&
           (tex->isEmissiveShader || !tex->defaultEmissiveTexture.empty() ||
            !tex->fullbright.empty() || hasAnimatedEmissiveStage);
}

struct OverlayMaterialScale
{
    float colorScale = 1.0f;
    float alphaScale = 1.0f;
    float emissiveScale = 1.0f;
    int32_t explicitEmissiveStage = -1;
    uint32_t disabledStagesMask = 0;
    bool isDtalLight = false;
    bool hasAnimatedEmissiveStage = false;
    bool twoSided = false;
    bool suppressEnvironmentStages = false;
    bool promotedOverlayToTraced = false;
    bool baseStageDisabled = false;
    std::string_view defaultEmissiveTexture;
    std::string_view emissiveOverride;
    std::string_view baseOverride;
    float texCoordScale[2] = { 1.0f, 1.0f };
    float texCoordOffset[2] = { 0.0f, 0.0f };
    EditorAlphaMatteMode alphaMatteMode = EditorAlphaMatteMode::None;
    float alphaMatteThreshold = kEditorDefaultAlphaMatteThreshold;
    float alphaMatteSoftness = kEditorDefaultAlphaMatteSoftness;
};

int32_t ResolveExplicitOverlayEmissiveStage(const EditorTexture *tex,
                                          const std::string &emissiveTexture)
{
    if (tex == nullptr || emissiveTexture.empty())
    {
        return -1;
    }
    const int32_t stageIdx = FindEditorMatchingStageIndexInTexture(tex, emissiveTexture);
    return (stageIdx >= 0 && size_t(stageIdx) != tex->baseStageIndex) ? stageIdx : -1;
}

bool ComputeOverlayDtalEnabled(bool truelight, bool emissiveNee, const EditorTexture *tex,
                               const EditorMaterialParams &matParams)
{
    if (!truelight)
    {
        return false;
    }
    if (EditorSurfaceUsesDtalLighting(1.0f, matParams))
    {
        return true;
    }
    return emissiveNee && EditorTextureHasAutoEmissiveSource(tex, matParams);
}

void ResolveOverlayEmissive(const EditorMaterialParams &matParams, const EditorTexture *tex,
                            OverlayMaterialScale &out)
{
    if (!matParams.emissiveTexture.empty())
    {
        out.explicitEmissiveStage =
            ResolveExplicitOverlayEmissiveStage(tex, matParams.emissiveTexture);
        out.emissiveScale = matParams.emissiveFactor;
        out.emissiveOverride = matParams.emissiveTexture;
        return;
    }

    const bool hasDefaultEmissive = !out.defaultEmissiveTexture.empty();
    out.emissiveScale =
        (hasDefaultEmissive && !matParams.hasColorEmissive) ? 0.0f : matParams.emissiveFactor;
}

void ApplyOverlayTextureMetadata(const EditorTexture *tex, uint32_t disabledStagesMask,
                                 OverlayMaterialScale &out)
{
    if (tex == nullptr)
    {
        return;
    }
    out.baseStageDisabled = tex->baseStageIndex < tex->shaderStages.size() &&
                            tex->baseStageIndex < 32u &&
                            ((disabledStagesMask >> tex->baseStageIndex) & 1u) != 0u;
    out.hasAnimatedEmissiveStage =
        EditorTextureHasAnimatedEmissiveStage(*tex, disabledStagesMask);
}

bool ResolveOverlayMaterialScale(const EditorMaterialTable &materials, const EditorScene &scene,
                                 EditorOverlayCache &cache, bool truelight, bool emissiveNee,
                                 const std::string &shaderName, OverlayMaterialScale &out)
{
    out = {};
    const EditorTexture *tex = cache.FindSceneTexture(scene, shaderName);
    if (tex != nullptr)
    {
        out.defaultEmissiveTexture = tex->defaultEmissiveTexture;
        out.twoSided = tex->twoSided;
        out.hasAnimatedEmissiveStage = EditorTextureHasAnimatedEmissiveStage(*tex, 0u);
    }

    const int32_t matIdx = materials.IndexOf(shaderName);
    if (matIdx < 0)
    {
        out.isDtalLight = truelight && emissiveNee &&
                          DefaultOverlayUsesAutoEmissive(tex, out.hasAnimatedEmissiveStage);
        return true;
    }

    const EditorMaterialParams &matParams = materials.At(size_t(matIdx));
    if (!matParams.enabled)
    {
        return false;
    }

    out.colorScale = matParams.baseFactor;
    out.alphaScale = (matParams.type == EditorMaterialType::Glass) ? matParams.transparency : 1.0f;
    out.disabledStagesMask = matParams.disabledStagesMask;
    out.baseOverride = matParams.baseTexture;
    out.texCoordScale[0] = matParams.textureScaleU;
    out.texCoordScale[1] = matParams.textureScaleV;
    out.texCoordOffset[0] = matParams.textureOffsetU;
    out.texCoordOffset[1] = matParams.textureOffsetV;
    out.alphaMatteMode = matParams.alphaMatteMode;
    out.alphaMatteThreshold = matParams.alphaMatteThreshold;
    out.alphaMatteSoftness = matParams.alphaMatteSoftness;
    out.suppressEnvironmentStages = EditorMaterialSuppressesEnvironmentStages(matParams);
    const bool keepWaterOverlays =
        matParams.type == EditorMaterialType::Water && matParams.waterKeepOverlays;
    out.promotedOverlayToTraced = (tex != nullptr && tex->isNonTracedOverlay) &&
                                  EditorMaterialPromotesOverlayToTraced(matParams) &&
                                  !keepWaterOverlays;
    out.isDtalLight = ComputeOverlayDtalEnabled(truelight, emissiveNee, tex, matParams);
    ApplyOverlayTextureMetadata(tex, matParams.disabledStagesMask, out);
    ResolveOverlayEmissive(matParams, tex, out);
    return true;
}

bool CompareOverlayOrderItems(const EditorOverlayOrderItem &a, const EditorOverlayOrderItem &b)
{
    if (a.group != b.group)
    {
        return a.group < b.group;
    }
    if (a.group == 2)
    {
        return a.distSq > b.distSq;
    }
    return a.index < b.index;
}

bool IsOverlaySurfaceVisibleForOrder(const EditorScene &scene, EditorOverlayCache &cache,
                                     const EditorCameraBasis &cam, size_t index,
                                     const OverlayMaterialScale &scale)
{
    const EditorOverlaySurface &surf = scene.overlaySurfaces[index];
    if (surf.autoSprite || surf.autoSprite2 || scale.hasAnimatedEmissiveStage ||
        scale.promotedOverlayToTraced)
    {
        return true;
    }
    float aabbMin[3] = {};
    float aabbMax[3] = {};
    if (!cache.GetOverlayBounds(scene.overlaySurfaces, index, aabbMin, aabbMax))
    {
        return true;
    }
    const float wavePad = (surf.deformWave != EditorWaveType::None)
                              ? (std::fabs(surf.deformBase) + std::fabs(surf.deformAmplitude))
                              : 0.0f;
    return IsOverlayAabbVisibleToCamera(aabbMin, aabbMax, cam, wavePad);
}

EditorOverlayOrderItem MakeOverlayOrderItem(const EditorScene &scene, EditorOverlayCache &cache,
                                            const EditorCameraBasis &cam, size_t index,
                                            const OverlayMaterialScale &scale)
{
    const EditorOverlaySurface &surf = scene.overlaySurfaces[index];
    const bool effectiveTraced = surf.tracedBase || scale.promotedOverlayToTraced;
    const int group = surf.cutoutUnderlay ? 0 : (effectiveTraced ? 1 : 2);
    const float distSq =
        (group == 2) ? cache.GetOverlayCentroidDistSq(scene.overlaySurfaces, index, cam) : 0.0f;
    return { group, distSq, index };
}

void BuildOverlayOrder(const EditorOverlaySceneUploadOptions &options, EditorOverlayCache &cache,
                       std::vector<OverlayMaterialScale> &outScales,
                       std::vector<EditorOverlayOrderItem> &order)
{
    const EditorScene &scene = *options.scene;
    const EditorCameraBasis &cam = *options.camera;
    const size_t surfaceCount = scene.overlaySurfaces.size();
    outScales.assign(surfaceCount, {});
    order.clear();
    if (order.capacity() < surfaceCount)
    {
        order.reserve(surfaceCount);
    }
    for (size_t i = 0; i < surfaceCount; i++)
    {
        const EditorOverlaySurface &surf = scene.overlaySurfaces[i];
        if (surf.vertices.empty() || surf.indices.empty() || surf.stages.empty())
        {
            continue;
        }
        if (!ResolveOverlayMaterialScale(*options.materials, scene, cache, options.truelightEnabled,
                                         options.emissiveNee, surf.shaderName, outScales[i]))
        {
            continue;
        }
        if (!IsOverlaySurfaceVisibleForOrder(scene, cache, cam, i, outScales[i]))
        {
            continue;
        }
        order.push_back(MakeOverlayOrderItem(scene, cache, cam, i, outScales[i]));
    }

    std::stable_sort(order.begin(), order.end(), CompareOverlayOrderItems);
}

void PopulateOverlayUploadInput(const EditorOverlaySurface &surf, const EditorCameraBasis &cam,
                                float timeSeconds, std::vector<QrVertex> &deformedVerts,
                                std::vector<uint32_t> &deformedIndices,
                                EditorOverlayUploadInput &input)
{
    const bool needsDeform =
        surf.deformWave != EditorWaveType::None || surf.autoSprite || surf.autoSprite2;
    const std::vector<QrVertex> *vertsPtr = &surf.vertices;
    const std::vector<uint32_t> *indicesPtr = &surf.indices;
    if (needsDeform)
    {
        deformedVerts = surf.vertices;
        deformedIndices = surf.indices;
        const EditorWaveDeformParams deform{
            surf.deformWave,      surf.deformSpread, surf.deformBase,
            surf.deformAmplitude, surf.deformPhase,  surf.deformFrequency,
        };
        DeformEditorWaveVertices(deformedVerts, deform, timeSeconds);
        DeformEditorAutoSpriteVertices(deformedVerts, deformedIndices, surf.autoSprite,
                                       surf.autoSprite2, cam);
        vertsPtr = &deformedVerts;
        indicesPtr = &deformedIndices;
    }

    input.cutoutUnderlay = surf.cutoutUnderlay;
    input.tracedBase = surf.tracedBase;
    input.metallicEnvBase = surf.metallicEnvBase;
    input.surfaceLight = surf.surfaceLight;
    input.baseStageIndex = surf.baseStageIndex;
    input.firstStage = surf.firstOverlayStage;
    input.endStage = surf.endOverlayStage;
    input.stages = &surf.stages;
    input.vertices = vertsPtr;
    input.indices = indicesPtr;
}

void AppendOverlayMatteCacheSuffix(const EditorOverlayMaterialRequest &request, std::string &out)
{
    if (request.alphaMatteMode == EditorAlphaMatteMode::None)
    {
        out.append("|m0");
        return;
    }
    const int tQ = int(std::lround(std::clamp(request.alphaMatteThreshold, 0.0f, 0.95f) * 200.0f));
    const int sQ = int(std::lround(std::clamp(request.alphaMatteSoftness, 0.0f, 1.0f) * 100.0f));
    const char modeTag = (request.alphaMatteMode == EditorAlphaMatteMode::Black) ? 'b' : 'w';
    char suffix[48];
    const int n = std::snprintf(suffix, sizeof(suffix), "|m%c_%d_%d", modeTag, tQ, sQ);
    if (n > 0)
    {
        out.append(suffix, std::min<size_t>(size_t(n), sizeof(suffix) - 1u));
    }
}

} // namespace

void EditorOverlayCache::Destroy(QrInstance instance)
{
    if (instance != nullptr)
    {
        if (m_cutoutBackingMaterial != QR_NO_MATERIAL)
        {
            qrDestroyMaterial(instance, m_cutoutBackingMaterial);
        }
        if (m_softParticleFallbackMaterial != QR_NO_MATERIAL)
        {
            qrDestroyMaterial(instance, m_softParticleFallbackMaterial);
        }
        for (auto &kv : m_overlayMaterials)
        {
            if (kv.second != QR_NO_MATERIAL)
            {
                qrDestroyMaterial(instance, kv.second);
            }
        }
    }
    ResetHandlesOnly();
}

void EditorOverlayCache::ResetHandlesOnly()
{
    m_cutoutBackingMaterial = QR_NO_MATERIAL;
    m_softParticleFallbackMaterial = QR_NO_MATERIAL;
    m_overlayMaterials.clear();
    m_staticEmissiveOverlays.clear();
    InvalidateSceneTextureIndex();
    InvalidateOverlayGeometryCaches();
}

void EditorOverlayCache::InvalidateSceneTextureIndex()
{
    m_sceneTextureIndexByLowerName.clear();
    m_cachedTexturesOwner = nullptr;
    m_cachedTexturesData = nullptr;
    m_cachedTexturesSize = 0;
    m_sceneTextureIndexValid = false;
}

void EditorOverlayCache::InvalidateOverlayGeometryCaches()
{
    m_overlayCentroids.clear();
    m_cachedOverlaysOwner = nullptr;
    m_cachedOverlaysData = nullptr;
    m_cachedOverlaysSize = 0;
    m_overlayCentroidsValid = false;
    m_parallelSlots.clear();
}

void EditorOverlayCache::ClearStaticEmissiveOverlays()
{
    m_staticEmissiveOverlays.clear();
}

void EditorOverlayCache::RegisterStaticEmissiveOverlay(size_t overlaySurfaceIndex,
                                                       size_t stageIndex,
                                                       const EditorStaticEmissiveOverlayEntry &entry)
{
    if (stageIndex >= kMaxStaticEmissiveStageIndex)
    {
        return;
    }
    m_staticEmissiveOverlays[MakeStaticOverlayStageKey(overlaySurfaceIndex, stageIndex)] = entry;
}

bool EditorOverlayCache::IsStaticEmissiveOverlayUploaded(
    size_t overlaySurfaceIndex, size_t stageIndex,
    const EditorStaticEmissiveOverlayEntry &entry) const
{
    if (stageIndex >= kMaxStaticEmissiveStageIndex || m_staticEmissiveOverlays.empty())
    {
        return false;
    }
    const auto it =
        m_staticEmissiveOverlays.find(MakeStaticOverlayStageKey(overlaySurfaceIndex, stageIndex));
    if (it == m_staticEmissiveOverlays.end())
    {
        return false;
    }
    const EditorStaticEmissiveOverlayEntry &rec = it->second;
    auto nearEq = [](float a, float b) { return std::fabs(a - b) <= 1.0e-5f; };
    return rec.material == entry.material && rec.passThroughType == entry.passThroughType &&
           nearEq(rec.emissionScale, entry.emissionScale) &&
           nearEq(rec.tintColor[0], entry.tintColor[0]) &&
           nearEq(rec.tintColor[1], entry.tintColor[1]) &&
           nearEq(rec.tintColor[2], entry.tintColor[2]) &&
           nearEq(rec.texCoordScale[0], entry.texCoordScale[0]) &&
           nearEq(rec.texCoordScale[1], entry.texCoordScale[1]) &&
           nearEq(rec.texCoordOffset[0], entry.texCoordOffset[0]) &&
           nearEq(rec.texCoordOffset[1], entry.texCoordOffset[1]);
}

const EditorTexture *EditorOverlayCache::FindSceneTexture(const EditorScene &scene,
                                                          std::string_view shaderName)
{
    const auto &textures = scene.textures;
    if (!m_sceneTextureIndexValid || m_cachedTexturesOwner != &textures ||
        m_cachedTexturesData != textures.data() || m_cachedTexturesSize != textures.size())
    {
        m_sceneTextureIndexByLowerName.clear();
        m_sceneTextureIndexByLowerName.reserve(textures.size());
        for (size_t i = 0; i < textures.size(); i++)
        {
            LowercaseAsciiInto(textures[i].name, m_scratch.lookupKey);
            m_sceneTextureIndexByLowerName.emplace(m_scratch.lookupKey, int32_t(i));
        }
        m_cachedTexturesOwner = &textures;
        m_cachedTexturesData = textures.data();
        m_cachedTexturesSize = textures.size();
        m_sceneTextureIndexValid = true;
    }

    LowercaseAsciiInto(shaderName, m_scratch.lookupKey);
    const auto it = m_sceneTextureIndexByLowerName.find(m_scratch.lookupKey);
    if (it == m_sceneTextureIndexByLowerName.end() || it->second < 0 ||
        size_t(it->second) >= textures.size())
    {
        return nullptr;
    }
    return &textures[size_t(it->second)];
}

void EditorOverlayCache::EnsureOverlayGeomCache(const std::vector<EditorOverlaySurface> &surfaces)
{
    if (!m_overlayCentroidsValid || m_cachedOverlaysOwner != &surfaces ||
        m_cachedOverlaysData != surfaces.data() || m_cachedOverlaysSize != surfaces.size())
    {
        m_overlayCentroids.assign(surfaces.size(), CachedCentroid{});
        m_cachedOverlaysOwner = &surfaces;
        m_cachedOverlaysData = surfaces.data();
        m_cachedOverlaysSize = surfaces.size();
        m_overlayCentroidsValid = true;
    }
}

EditorOverlayCache::CachedCentroid &EditorOverlayCache::GetOrBuildOverlayGeom(
    const std::vector<EditorOverlaySurface> &surfaces, size_t index)
{
    EnsureOverlayGeomCache(surfaces);
    CachedCentroid &cached = m_overlayCentroids[index];
    if (cached.valid)
    {
        return cached;
    }

    const std::vector<QrVertex> &vertices = surfaces[index].vertices;
    if (vertices.empty())
    {
        cached.valid = true;
        cached.boundsValid = false;
        return cached;
    }

    double cx = 0.0;
    double cy = 0.0;
    double cz = 0.0;
    float bMin[3] = { vertices[0].position[0], vertices[0].position[1], vertices[0].position[2] };
    float bMax[3] = { bMin[0], bMin[1], bMin[2] };
    bool allFinite = true;
    for (const QrVertex &v : vertices)
    {
        cx += v.position[0];
        cy += v.position[1];
        cz += v.position[2];
        for (int axis = 0; axis < 3; axis++)
        {
            const float coord = v.position[axis];
            if (!std::isfinite(coord))
            {
                allFinite = false;
                continue;
            }
            bMin[axis] = std::min(bMin[axis], coord);
            bMax[axis] = std::max(bMax[axis], coord);
        }
    }
    const float inv = 1.0f / float(vertices.size());
    cached.pos[0] = float(cx) * inv;
    cached.pos[1] = float(cy) * inv;
    cached.pos[2] = float(cz) * inv;
    std::copy_n(bMin, 3, cached.min);
    std::copy_n(bMax, 3, cached.max);
    cached.boundsValid = allFinite;
    cached.valid = true;
    return cached;
}

float EditorOverlayCache::GetOverlayCentroidDistSq(
    const std::vector<EditorOverlaySurface> &surfaces, size_t index, const EditorCameraBasis &cam)
{
    if (index >= surfaces.size())
    {
        return 0.0f;
    }
    const CachedCentroid &cached = GetOrBuildOverlayGeom(surfaces, index);
    const float dx = cached.pos[0] - cam.origin[0];
    const float dy = cached.pos[1] - cam.origin[1];
    const float dz = cached.pos[2] - cam.origin[2];
    return dx * dx + dy * dy + dz * dz;
}

bool EditorOverlayCache::GetOverlayBounds(
    const std::vector<EditorOverlaySurface> &surfaces, size_t index,
    float outMin[3], float outMax[3])
{
    if (index >= surfaces.size() || outMin == nullptr || outMax == nullptr)
    {
        return false;
    }
    const CachedCentroid &cached = GetOrBuildOverlayGeom(surfaces, index);
    if (!cached.boundsValid)
    {
        return false;
    }
    std::copy_n(cached.min, 3, outMin);
    std::copy_n(cached.max, 3, outMax);
    return true;
}

bool EditorOverlayCache::InvalidateImage(QrInstance instance, const std::string &imageName)
{
    const std::string targetNorm = NormalizeEditorAssetPath(imageName);
    const std::string targetStem = StripEditorImageExtension(targetNorm);
    if (targetStem.empty())
    {
        return false;
    }

    const auto matchesTarget = [&](const std::string &cacheKey) {
        const size_t sep = cacheKey.find('|');
        const std::string keyPath = sep == std::string::npos ? cacheKey : cacheKey.substr(0, sep);
        const std::string keyStem = StripEditorImageExtension(keyPath);
        if (keyStem.empty())
        {
            return false;
        }
        return keyStem == targetStem || ("textures/" + keyStem) == targetStem ||
               keyStem == ("textures/" + targetStem);
    };

    bool invalidated = false;
    std::unordered_set<QrMaterial> destroyedMaterials;
    for (auto it = m_overlayMaterials.begin(); it != m_overlayMaterials.end();)
    {
        if (!matchesTarget(it->first))
        {
            ++it;
            continue;
        }
        if (it->second != QR_NO_MATERIAL)
        {
            destroyedMaterials.insert(it->second);
            if (instance != nullptr)
            {
                qrDestroyMaterial(instance, it->second);
            }
        }
        it = m_overlayMaterials.erase(it);
        invalidated = true;
    }
    if (!destroyedMaterials.empty())
    {
        for (auto it = m_staticEmissiveOverlays.begin(); it != m_staticEmissiveOverlays.end();)
        {
            if (destroyedMaterials.count(it->second.material) != 0u)
            {
                it = m_staticEmissiveOverlays.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }
    return invalidated;
}

QrMaterial EditorOverlayCache::GetCutoutBackingMaterial(QrInstance instance)
{
    if (instance == nullptr)
    {
        return QR_NO_MATERIAL;
    }
    if (m_cutoutBackingMaterial != QR_NO_MATERIAL)
    {
        return m_cutoutBackingMaterial;
    }

    static constexpr uint32_t kSize = 4u;
    std::vector<uint8_t> albedo(size_t(kSize) * size_t(kSize) * 4u);
    std::vector<uint8_t> rme(size_t(kSize) * size_t(kSize) * 4u);
    for (size_t i = 0; i < size_t(kSize) * size_t(kSize); i++)
    {
        albedo[i * 4u + 0u] = 8u;
        albedo[i * 4u + 1u] = 8u;
        albedo[i * 4u + 2u] = 8u;
        albedo[i * 4u + 3u] = 255u;
        rme[i * 4u + 0u] = 230u;
        rme[i * 4u + 1u] = 0u;
        rme[i * 4u + 2u] = 0u;
        rme[i * 4u + 3u] = 0u;
    }

    QrMaterialCreateInfo info = {};
    info.size = { kSize, kSize };
    info.filter = QR_SAMPLER_FILTER_LINEAR;
    info.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
    info.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;
    info.textures.pDataAlbedoAlpha = albedo.data();
    info.textures.pDataRoughnessMetallicEmission = rme.data();
    qrCreateMaterial(instance, &info, &m_cutoutBackingMaterial);
    return m_cutoutBackingMaterial;
}

QrMaterial EditorOverlayCache::GetSoftParticleFallbackMaterial(QrInstance instance)
{
    if (instance == nullptr)
    {
        return QR_NO_MATERIAL;
    }
    if (m_softParticleFallbackMaterial != QR_NO_MATERIAL)
    {
        return m_softParticleFallbackMaterial;
    }

    static constexpr uint32_t kSize = 64u;
    const size_t pxCount = size_t(kSize) * size_t(kSize);
    std::vector<uint8_t> albedo(pxCount * 4u);
    std::vector<uint8_t> rme(pxCount * 4u, 0u);
    for (uint32_t y = 0u; y < kSize; ++y)
    {
        const float v = ((float(y) + 0.5f) / float(kSize)) * 2.0f - 1.0f;
        for (uint32_t x = 0u; x < kSize; ++x)
        {
            const float u = ((float(x) + 0.5f) / float(kSize)) * 2.0f - 1.0f;
            const float r2 = std::min(1.0f, u * u + v * v);
            const float falloff = 1.0f - r2;
            const float a = falloff * falloff;
            const uint8_t alpha8 = uint8_t(std::clamp(std::lround(a * 255.0f), 0l, 255l));
            const size_t off = (size_t(y) * size_t(kSize) + size_t(x)) * 4u;
            albedo[off + 0u] = 255u;
            albedo[off + 1u] = 255u;
            albedo[off + 2u] = 255u;
            albedo[off + 3u] = alpha8;
            rme[off + 0u] = 255u;
            rme[off + 2u] = alpha8;
        }
    }

    QrMaterialCreateInfo info = {};
    info.size = { kSize, kSize };
    info.filter = QR_SAMPLER_FILTER_LINEAR;
    info.addressModeU = QR_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.addressModeV = QR_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.textures.pDataAlbedoAlpha = albedo.data();
    info.textures.pDataRoughnessMetallicEmission = rme.data();
    qrCreateMaterial(instance, &info, &m_softParticleFallbackMaterial);
    return m_softParticleFallbackMaterial;
}

QrMaterial EditorOverlayCache::GetOverlayStageMaterial(
    QrInstance instance, const EditorAssetSource &assets, const EditorScene &scene,
    const EditorOverlayMaterialRequest &request)
{
    if (instance == nullptr || request.imageName.empty())
    {
        return QR_NO_MATERIAL;
    }

    NormalizeAssetPathInto(request.imageName, m_scratch.materialKey);
    m_scratch.materialKey.append(request.clampMap ? "|c" : "|r");
    m_scratch.materialKey.append(request.cleanAdditiveBlack ? "|a" : "|n");
    m_scratch.materialKey.append(request.addScreenEmission ? "|e" : "|0");
    m_scratch.materialKey.append(request.invertForDarken ? "|d" : "|1");
    AppendOverlayMatteCacheSuffix(request, m_scratch.materialKey);
    const auto cached = m_overlayMaterials.find(m_scratch.materialKey);
    if (cached != m_overlayMaterials.end())
    {
        return cached->second;
    }

    std::vector<uint8_t> rgba;
    uint32_t width = 0;
    uint32_t height = 0;
    QrMaterial mat = QR_NO_MATERIAL;
    std::vector<uint8_t> rme;
    if (LoadOverlayMaterialPixels(assets, scene, request.extraTextureLists, request.imageName, rgba,
                                  width, height))
    {
        if (request.alphaMatteMode != EditorAlphaMatteMode::None)
        {
            ApplyEditorAlphaMatteRgba(rgba, request.alphaMatteMode, request.alphaMatteThreshold,
                                      request.alphaMatteSoftness);
            BleedEditorTransparentCutoutRgb(rgba, width, height);
        }
        if (request.cleanAdditiveBlack)
        {
            CleanAdditiveBlackBackground(rgba);
        }
        if (request.invertForDarken)
        {
            ConvertPixelsToInverseDarkenMask(rgba);
        }
        QrMaterialCreateInfo info = {};
        info.size = { width, height };
        info.filter = QR_SAMPLER_FILTER_LINEAR;
        info.addressModeU = request.clampMap ? QR_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE
                                             : QR_SAMPLER_ADDRESS_MODE_REPEAT;
        info.addressModeV = request.clampMap ? QR_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE
                                             : QR_SAMPLER_ADDRESS_MODE_REPEAT;
        info.textures.pDataAlbedoAlpha = rgba.data();
        if (request.addScreenEmission)
        {
            const bool maskByAlpha = request.alphaMatteMode != EditorAlphaMatteMode::None;
            BuildOverlayScreenEmissionRme(rgba, size_t(width) * size_t(height), maskByAlpha, rme);
            info.textures.pDataRoughnessMetallicEmission = rme.data();
        }
        qrCreateMaterial(instance, &info, &mat);
    }

    m_overlayMaterials.emplace(m_scratch.materialKey, mat);
    return mat;
}

bool LoadEditorExternalImageRgba(const EditorAssetSource &assets, const std::string &key,
                                 uint32_t &outWidth, uint32_t &outHeight,
                                 std::vector<uint8_t> &outRgba)
{
    static constexpr const char *kExtensions[] = { ".png", ".tga", ".jpg", ".jpeg" };

    std::vector<std::string> bases;
    AppendExternalPathBases(key, bases);

    for (const std::string &base : bases)
    {
        if (TryReadDecodedImage(assets, base, outWidth, outHeight, outRgba))
        {
            return true;
        }

        std::string stem = base;
        if (HasImageFileExtension(base))
        {
            const size_t dot = base.rfind('.');
            stem = dot != std::string::npos ? base.substr(0, dot) : base;
        }

        for (const char *ext : kExtensions)
        {
            if (TryReadDecodedImage(assets, stem + ext, outWidth, outHeight, outRgba))
            {
                return true;
            }
        }
    }

    return false;
}

bool IsEditorShaderStageAdditive(const EditorOverlayStage &stage)
{
    return stage.additive ||
           (stage.blendSrc == QR_BLEND_FACTOR_ONE && stage.blendDst == QR_BLEND_FACTOR_ONE) ||
           (stage.blendSrc == QR_BLEND_FACTOR_SRC_ALPHA && stage.blendDst == QR_BLEND_FACTOR_ONE);
}

bool IsEditorTextureStageAnimated(const EditorOverlayStage &stage)
{
    return stage.animated || stage.animationMaps.size() > 1u ||
           stage.rgbWave != EditorWaveType::None || stage.alphaWave != EditorWaveType::None ||
           !stage.tcMods.empty();
}

bool EditorTextureHasAnimatedEmissiveStage(const EditorTexture &tex, uint32_t disabledStagesMask)
{
    if (tex.isCutoutUnderlay)
    {
        return !tex.shaderStages.empty();
    }
    const bool deformed =
        tex.deformWave != EditorWaveType::None || tex.autoSprite || tex.autoSprite2;
    for (size_t i = 0; i < tex.shaderStages.size() && i < 32u; ++i)
    {
        if (i == tex.baseStageIndex || ((disabledStagesMask >> i) & 1u) != 0u)
        {
            continue;
        }
        const EditorOverlayStage &stage = tex.shaderStages[i];
        if (stage.isLightmap || stage.isWhite || stage.isEnvironment)
        {
            continue;
        }
        if (IsEditorShaderStageAdditive(stage) &&
            (deformed || IsEditorTextureStageAnimated(stage)))
        {
            return true;
        }
    }
    return false;
}

const EditorTexture *FindEditorSceneTextureByName(const EditorScene &scene,
                                                 const std::string &shaderName)
{
    const std::string needle = LowercaseAscii(shaderName);
    for (const EditorTexture &tex : scene.textures)
    {
        if (LowercaseAscii(tex.name) == needle)
        {
            return &tex;
        }
    }
    return nullptr;
}

const EditorTexture *FindEditorSurfaceTexture(const EditorScene &scene,
                                              const EditorSurface &surface)
{
    if (surface.texture >= 0 && size_t(surface.texture) < scene.textures.size())
    {
        return &scene.textures[size_t(surface.texture)];
    }
    return FindEditorSceneTextureByName(scene, surface.textureName);
}

bool HasDirectEmissiveOverride(const EditorMaterialParams &params)
{
    return !params.emissiveTexture.empty() ||
           (params.hasColorEmissive && !params.emissiveBlocks.empty()) ||
           HasEditorUniformFullTextureEmissive(params);
}

bool EditorTextureHasAutoEmissiveSource(const EditorTexture *tex, const EditorMaterialParams &params)
{
    if (!params.enabled || !params.emissiveEnabled || params.luma ||
        params.emissiveFactor <= 1.0e-4f)
    {
        return false;
    }
    if (tex != nullptr && tex->isNonTracedOverlay)
    {
        return false;
    }
    if (HasDirectEmissiveOverride(params))
    {
        return true;
    }
    if (tex == nullptr || (!tex->defaultEmissiveTexture.empty() && params.emissiveTexture.empty()))
    {
        return false;
    }
    return tex->isEmissiveShader || !tex->fullbright.empty() ||
           EditorTextureHasAnimatedEmissiveStage(*tex, params.disabledStagesMask);
}

bool EditorSurfaceHasAutoEmissiveSource(const EditorScene &scene, const EditorSurface &surface,
                                        const EditorMaterialParams &params)
{
    if (surface.isOverlayOnly || surface.faces.empty() || surface.kind == EditorSurfaceKind::Sky)
    {
        return false;
    }
    return EditorTextureHasAutoEmissiveSource(FindEditorSurfaceTexture(scene, surface), params);
}

int32_t FindEditorMatchingStageIndexInTexture(const EditorTexture *tex, const std::string &texRef)
{
    if (tex == nullptr || tex->shaderStages.empty() || texRef.empty())
    {
        return -1;
    }
    const std::string targetStem = StripEditorImageExtension(NormalizeEditorAssetPath(texRef));
    if (targetStem.empty())
    {
        return -1;
    }
    for (size_t i = 0; i < tex->shaderStages.size(); i++)
    {
        const EditorOverlayStage &st = tex->shaderStages[i];
        if (!st.map.empty() &&
            StripEditorImageExtension(NormalizeEditorAssetPath(st.map)) == targetStem)
        {
            return int32_t(i);
        }
        for (const std::string &animMap : st.animationMaps)
        {
            if (!animMap.empty() &&
                StripEditorImageExtension(NormalizeEditorAssetPath(animMap)) == targetStem)
            {
                return int32_t(i);
            }
        }
    }
    return -1;
}

bool EditorSurfaceEmissiveBelongsToOverlayStage(const EditorScene &scene,
                                                const EditorSurface &surface,
                                                const EditorMaterialParams &params)
{
    const EditorTexture *tex = FindEditorSurfaceTexture(scene, surface);
    if (!params.emissiveEnabled || tex == nullptr || tex->shaderStages.empty())
    {
        return false;
    }
    if (!params.emissiveTexture.empty())
    {
        const int32_t stageIdx = FindEditorMatchingStageIndexInTexture(tex, params.emissiveTexture);
        if (stageIdx < 0)
        {
            return false;
        }
        return size_t(stageIdx) != tex->baseStageIndex &&
               (surface.isCutoutUnderlay || size_t(stageIdx) > tex->baseStageIndex);
    }
    return EditorTextureHasAnimatedEmissiveStage(*tex, params.disabledStagesMask);
}

float ComputeEditorSurfaceEmissiveNormalOffset(const EditorScene &scene,
                                               const EditorSurface &surface,
                                               const EditorMaterialParams &params)
{
    if (!surface.isCutoutUnderlay)
    {
        return 0.0f;
    }
    const EditorTexture *tex = FindEditorSurfaceTexture(scene, surface);
    if (tex == nullptr)
    {
        return 0.0f;
    }
    if (params.emissiveTexture.empty())
    {
        return -0.8f;
    }
    const int32_t stageIdx = FindEditorMatchingStageIndexInTexture(tex, params.emissiveTexture);
    return (stageIdx >= 0 && size_t(stageIdx) < tex->baseStageIndex) ? -0.8f : 0.0f;
}

bool EditorSurfaceUsesDtalLighting(float truelight, const EditorMaterialParams &params)
{
    return params.enabled && truelight > 0.0f && params.luma;
}

bool EditorMaterialSuppressesEnvironmentStages(const EditorMaterialParams &params)
{
    if (params.type == EditorMaterialType::Glass)
    {
        return true;
    }
    if (params.type == EditorMaterialType::Water)
    {
        return !params.waterKeepOverlays;
    }
    return params.mirror && params.type == EditorMaterialType::None;
}

EditorSurfaceEmissionUploadMode ResolveEditorSurfaceEmissionUploadMode(
    const EditorScene &scene, const EditorSurface &surface, const EditorMaterialParams &params,
    bool truelightEnabled, bool emissiveNee)
{
    const bool usesDtalLight =
        EditorSurfaceUsesDtalLighting(truelightEnabled ? 1.0f : 0.0f, params);
    const bool usesAutoEmissiveNee =
        truelightEnabled && emissiveNee && EditorSurfaceHasAutoEmissiveSource(scene, surface, params);
    const bool belongsToOverlay =
        !params.hasColorEmissive && EditorSurfaceEmissiveBelongsToOverlayStage(scene, surface, params);
    EditorSurfaceEmissionUploadMode mode;
    mode.suppressBaseSurfaceEmission = belongsToOverlay;
    mode.emitRayOnly = !usesDtalLight && !usesAutoEmissiveNee && !belongsToOverlay;
    return mode;
}

void DeformEditorWaveVertices(std::vector<QrVertex> &verts, const EditorWaveDeformParams &deform,
                              float timeSeconds)
{
    if (deform.wave == EditorWaveType::None)
    {
        return;
    }
    for (QrVertex &v : verts)
    {
        const float phaseOffset =
            deform.frequency != 0.0f
                ? (v.position[0] + v.position[1] + v.position[2]) * deform.spread
                : 0.0f;
        const float disp = EvaluateEditorWaveSigned(deform.wave, deform.base, deform.amplitude,
                                                    deform.phase + phaseOffset, deform.frequency,
                                                    timeSeconds);
        v.position[0] += v.normal[0] * disp;
        v.position[1] += v.normal[1] * disp;
        v.position[2] += v.normal[2] * disp;
    }
}

void DeformEditorAutoSpriteVertices(std::vector<QrVertex> &verts, std::vector<uint32_t> &indices,
                                    bool autoSprite, bool autoSprite2, const EditorCameraBasis &cam)
{
    if ((!autoSprite && !autoSprite2) || verts.size() < 4u || indices.size() < 6u)
    {
        return;
    }

    if (AreSequentialQuads(verts, indices))
    {
        for (size_t q = 0; q < verts.size() / 4u; q++)
        {
            const uint32_t base = uint32_t(q * 4u);
            DeformQuadInPlace(&verts[base], &indices[q * 6u], base, autoSprite2, cam);
            if (!autoSprite2)
            {
                SetSequentialQuadIndices(&indices[q * 6u], base);
            }
        }
        return;
    }

    if (indices.size() % 6u != 0u)
    {
        return;
    }

    ExpandedMeshBuffers expanded;
    expanded.verts.reserve((indices.size() / 6u) * 4u);
    expanded.indices.reserve(indices.size());
    for (size_t k = 0; k + 5u < indices.size(); k += 6u)
    {
        AppendExpandedQuadGroup(verts, indices, k, autoSprite2, cam, expanded);
    }
    if (!expanded.verts.empty() && !expanded.indices.empty())
    {
        verts.swap(expanded.verts);
        indices.swap(expanded.indices);
    }
}

namespace
{

void UploadOverlayStageSetInternal(QrInstance instance, const EditorOverlayUploadInput &input,
                                   const EditorCameraBasis &cam, float timeSeconds,
                                   const OverlayResolveReqFn &resolveMat,
                                   EditorOverlayScratch &scratch,
                                   const EditorOverlayCache *staticOverlayCache)
{
    if (instance == nullptr || input.stages == nullptr || input.vertices == nullptr ||
        input.indices == nullptr || input.vertices->empty() || input.indices->empty() ||
        input.skipAllRasterStages)
    {
        return;
    }

    const size_t firstStage = input.firstStage;
    const size_t endStage = std::min(input.endStage, input.stages->size());
    if (firstStage >= endStage)
    {
        return;
    }

    static const std::string kEmpty;
    const std::string &baseMap =
        input.baseStageIndex < input.stages->size() ? (*input.stages)[input.baseStageIndex].map
                                                    : kEmpty;
    const OverlayStageUploadState uploadCtx{
        instance, &input, &cam, timeSeconds, &baseMap, &resolveMat, &scratch, staticOverlayCache,
    };

    for (size_t stageIndex = firstStage; stageIndex < endStage; stageIndex++)
    {
        UploadSingleOverlayStage(uploadCtx, stageIndex);
    }
}

void UploadSingleAuthoredDecal(QrInstance instance, const EditorOverlaySceneUploadOptions &options,
                               const OverlayResolveReqFn &resolveMat,
                               EditorOverlayScratch &scratch, size_t decalIdx)
{
    const EditorAuthoredDecal &decal = options.overlayState->authoredDecals[decalIdx];
    const EditorAuthoredDecalMesh &mesh = (*options.authoredMeshes)[decalIdx];
    float colorScale = 1.0f;
    EditorAlphaMatteMode matAlphaMode = EditorAlphaMatteMode::None;
    float matAlphaThreshold = kEditorDefaultAlphaMatteThreshold;
    float matAlphaSoftness = kEditorDefaultAlphaMatteSoftness;
    if (options.materials != nullptr)
    {
        const int32_t matIdx = options.materials->IndexOf(decal.texture);
        if (matIdx >= 0)
        {
            const EditorMaterialParams &mp = options.materials->At(size_t(matIdx));
            if (!mp.enabled)
            {
                return;
            }
            colorScale = mp.baseFactor;
            matAlphaMode = mp.alphaMatteMode;
            matAlphaThreshold = mp.alphaMatteThreshold;
            matAlphaSoftness = mp.alphaMatteSoftness;
        }
    }

    EditorOverlayStage stage;
    stage.map = decal.texture;
    stage.clampMap = true;
    stage.blended = (decal.blendMode != EditorOverlayBlendMode::Cutout);
    stage.alphaTested = (decal.blendMode == EditorOverlayBlendMode::Cutout);
    stage.additive = (decal.blendMode == EditorOverlayBlendMode::Additive);
    const std::vector<EditorOverlayStage> stages = { stage };

    const EditorResolvedOverlayState resolved =
        ResolveEditorAuthoredDecalState(*options.overlayState, decalIdx);
    EditorOverlayUploadInput input;
    input.twoSided = decal.twoSided;
    input.colorScale = colorScale;
    input.alphaScale = std::clamp(decal.opacity, 0.0f, 1.0f);
    input.emissiveScale = resolved.effectiveEmissiveScale;
    std::copy_n(resolved.effectiveColor, 3, input.tintColor);
    input.allowEmissive = resolved.effectiveAllowEmissive;
    input.firstStage = 0u;
    input.endStage = 1u;
    input.stages = &stages;
    input.vertices = &mesh.vertices;
    input.indices = &mesh.indices;
    input.blendModeOverride = decal.blendMode;
    input.alphaMatteMode = matAlphaMode;
    input.alphaMatteThreshold = matAlphaThreshold;
    input.alphaMatteSoftness = matAlphaSoftness;
    UploadOverlayStageSetInternal(instance, input, *options.camera, options.timeSeconds, resolveMat,
                                  scratch, nullptr);
}

bool IsAuthoredDecalRasterUploadable(const EditorOverlayLevelState &state, size_t index,
                                     const EditorAuthoredDecal &decal,
                                     const EditorAuthoredDecalMesh &mesh)
{
    const EditorResolvedOverlayState resolved = ResolveEditorAuthoredDecalState(state, index);
    return resolved.effectiveVisible && !decal.promoteToTraced && decal.opacity > 1.0e-4f &&
           !decal.texture.empty() && mesh.valid && !mesh.vertices.empty() &&
           !mesh.indices.empty();
}

bool CompareAuthoredDrawOrder(const EditorOverlayOrderItem &a, const EditorOverlayOrderItem &b)
{
    if (a.group != b.group)
    {
        return a.group < b.group;
    }
    return (a.group == 1) ? (a.distSq > b.distSq) : (a.index < b.index);
}

void UploadAuthoredDecalOverlays(QrInstance instance,
                                 const EditorOverlaySceneUploadOptions &options,
                                 const OverlayResolveReqFn &resolveMat,
                                 EditorOverlayScratch &scratch)
{
    if (options.overlayState == nullptr || options.authoredMeshes == nullptr)
    {
        return;
    }
    const auto &decals = options.overlayState->authoredDecals;
    const auto &meshes = *options.authoredMeshes;
    const size_t count = std::min(decals.size(), meshes.size());
    if (count == 0u)
    {
        return;
    }

    const EditorCameraBasis &cam = *options.camera;
    scratch.order.clear();
    if (scratch.order.capacity() < count)
    {
        scratch.order.reserve(count);
    }
    for (size_t i = 0; i < count; i++)
    {
        if (!IsAuthoredDecalRasterUploadable(*options.overlayState, i, decals[i], meshes[i]))
        {
            continue;
        }
        const EditorAuthoredDecal &decal = decals[i];
        const int group = (decal.blendMode == EditorOverlayBlendMode::Cutout) ? 0 : 1;
        const float dx = decal.origin[0] - cam.origin[0];
        const float dy = decal.origin[1] - cam.origin[1];
        const float dz = decal.origin[2] - cam.origin[2];
        scratch.order.push_back({ group, dx * dx + dy * dy + dz * dz, i });
    }

    std::stable_sort(scratch.order.begin(), scratch.order.end(), CompareAuthoredDrawOrder);

    for (const EditorOverlayOrderItem &item : scratch.order)
    {
        UploadSingleAuthoredDecal(instance, options, resolveMat, scratch, item.index);
    }
}

struct MapOverlayUploadCtx
{
    QrInstance instance = nullptr;
    const EditorOverlaySceneUploadOptions *options = nullptr;
    const OverlayResolveReqFn *resolveMat = nullptr;
    const std::vector<int32_t> *overrideMap = nullptr;
    size_t mapCount = 0;
    const std::vector<OverlayMaterialScale> *scales = nullptr;
    EditorOverlayScratch *scratch = nullptr;
    const EditorOverlayCache *staticOverlayCache = nullptr;
    EditorOverlayUploadInput *input = nullptr;
};

const OverlayMaterialScale *FindMapOverlayScale(const MapOverlayUploadCtx &ctx, size_t surfaceIndex)
{
    if (ctx.scales == nullptr || surfaceIndex >= ctx.scales->size())
    {
        return nullptr;
    }
    return &(*ctx.scales)[surfaceIndex];
}

void ApplyOverlayScaleAndResolvedState(const OverlayMaterialScale &scale,
                                       const EditorResolvedOverlayState &resolved,
                                       const EditorOverlaySurface &surf,
                                       size_t surfaceIndex,
                                       EditorOverlayUploadInput &input)
{
    input.colorScale = scale.colorScale;
    input.alphaScale = scale.alphaScale * resolved.opacity;
    input.emissiveScale = scale.emissiveScale * resolved.effectiveEmissiveScale;
    std::copy_n(resolved.effectiveColor, 3, input.tintColor);
    input.allowEmissive = resolved.effectiveAllowEmissive;
    input.explicitEmissiveStage = scale.explicitEmissiveStage;
    input.disabledStagesMask = scale.disabledStagesMask;
    input.suppressEnvironmentStages = scale.suppressEnvironmentStages;
    input.promotedOverlayToTraced =
        scale.promotedOverlayToTraced || (resolved.promoteToTraced && !surf.tracedBase);
    if (resolved.promoteToTraced && !surf.tracedBase && input.baseStageIndex >= surf.stages.size())
    {
        input.baseStageIndex = input.firstStage;
    }
    if (scale.baseStageDisabled && input.cutoutUnderlay)
    {
        input.cutoutUnderlay = false;
    }
    input.isDtalLight = scale.isDtalLight;
    input.hasAnimatedEmissiveStage = scale.hasAnimatedEmissiveStage;
    input.twoSided = scale.twoSided;
    input.overlaySurfaceIndex = surfaceIndex;
    input.defaultEmissiveTexture.assign(scale.defaultEmissiveTexture);
    input.emissiveTextureOverride.assign(scale.emissiveOverride);
    input.baseTextureOverride.assign(scale.baseOverride);
    input.texCoordScale[0] = scale.texCoordScale[0];
    input.texCoordScale[1] = scale.texCoordScale[1];
    input.texCoordOffset[0] = scale.texCoordOffset[0];
    input.texCoordOffset[1] = scale.texCoordOffset[1];
    input.blendModeOverride = resolved.blendMode;
    input.alphaMatteMode = scale.alphaMatteMode;
    input.alphaMatteThreshold = scale.alphaMatteThreshold;
    input.alphaMatteSoftness = scale.alphaMatteSoftness;
    input.normalOffsetUnits = resolved.normalOffset;
    input.skipAllRasterStages = false;
}

void UploadSingleMapOverlaySurface(const MapOverlayUploadCtx &ctx, size_t surfaceIndex)
{
    const OverlayMaterialScale *scale = FindMapOverlayScale(ctx, surfaceIndex);
    if (scale == nullptr)
    {
        return;
    }

    const EditorOverlaySceneUploadOptions &options = *ctx.options;
    const EditorScene &scene = *options.scene;
    const EditorCameraBasis &cam = *options.camera;
    const EditorOverlaySurface &surf = scene.overlaySurfaces[surfaceIndex];

    EditorResolvedOverlayState resolved;
    if (surf.hasInstanceColor)
    {
        std::copy_n(surf.instanceColor, 3, resolved.effectiveColor);
        resolved.hasEffectiveColor = true;
    }
    if (options.overlayState != nullptr && surfaceIndex < ctx.mapCount)
    {
        const int32_t matchedOv =
            (surfaceIndex < ctx.overrideMap->size()) ? (*ctx.overrideMap)[surfaceIndex] : -1;
        resolved = ResolveEditorOverlayInstanceState(scene, *options.overlayState, surfaceIndex,
                                                     matchedOv);
        if (!resolved.effectiveVisible || resolved.opacity <= 1.0e-4f)
        {
            return;
        }
    }

    EditorOverlayUploadInput &input = *ctx.input;
    PopulateOverlayUploadInput(surf, cam, options.timeSeconds, ctx.scratch->deformedVerts,
                               ctx.scratch->deformedIndices, input);
    ApplyOverlayScaleAndResolvedState(*scale, resolved, surf, surfaceIndex, input);
    UploadOverlayStageSetInternal(ctx.instance, input, cam, options.timeSeconds, *ctx.resolveMat,
                                  *ctx.scratch, ctx.staticOverlayCache);
}

constexpr size_t kParallelOverlayMinCount = 8u;

void PopulateOverlayUploadMetadata(const EditorOverlaySurface &surf,
                                   EditorOverlayUploadInput &input)
{
    input.cutoutUnderlay = surf.cutoutUnderlay;
    input.tracedBase = surf.tracedBase;
    input.metallicEnvBase = surf.metallicEnvBase;
    input.surfaceLight = surf.surfaceLight;
    input.baseStageIndex = surf.baseStageIndex;
    input.firstStage = surf.firstOverlayStage;
    input.endStage = surf.endOverlayStage;
    input.stages = &surf.stages;
    input.vertices = nullptr;
    input.indices = nullptr;
}

bool ResolveMapOverlaySlotState(const MapOverlayUploadCtx &ctx, size_t surfaceIndex,
                                EditorResolvedOverlayState &outResolved)
{
    const EditorOverlaySceneUploadOptions &options = *ctx.options;
    const EditorScene &scene = *options.scene;
    const EditorOverlaySurface &surf = scene.overlaySurfaces[surfaceIndex];
    outResolved = {};
    if (surf.hasInstanceColor)
    {
        std::copy_n(surf.instanceColor, 3, outResolved.effectiveColor);
        outResolved.hasEffectiveColor = true;
    }
    if (options.overlayState != nullptr && surfaceIndex < ctx.mapCount)
    {
        const int32_t matchedOv =
            (surfaceIndex < ctx.overrideMap->size()) ? (*ctx.overrideMap)[surfaceIndex] : -1;
        outResolved = ResolveEditorOverlayInstanceState(scene, *options.overlayState, surfaceIndex,
                                                        matchedOv);
        return outResolved.effectiveVisible && outResolved.opacity > 1.0e-4f;
    }
    return true;
}

void ApplyOverlayBlendAlphaToRgbScale(const OverlayStageBlendState &blend, float effectiveAlpha,
                                      float &ioRgbScale)
{
    if (blend.source == QR_BLEND_FACTOR_ONE &&
        (blend.destination == QR_BLEND_FACTOR_ONE ||
         blend.destination == QR_BLEND_FACTOR_ONE_MINUS_SRC_COLOR))
    {
        ioRgbScale *= effectiveAlpha;
    }
}

void PopulateParallelStageEmissive(const EditorOverlayCache *staticOverlayCache,
                                   const EditorOverlayUploadInput &input,
                                   const EditorOverlayStage &stage,
                                   const OverlayStageBlendState &blend,
                                   EditorOverlayParallelStage &outStage)
{
    outStage.uploadDynamicEmissive = false;
    const bool addScreenEmission =
        ShouldAddScreenEmissionToOverlayStage(input, outStage.stageIndex, stage, blend);
    const bool useScaledDynamic =
        blend.source == QR_BLEND_FACTOR_SRC_ALPHA && blend.destination == QR_BLEND_FACTOR_ONE;
    const float dynamicScale =
        useScaledDynamic ? (outStage.rgbScale * outStage.effectiveAlpha) : outStage.rgbScale;
    if (!ShouldUploadDynamicEmissiveStage(input, addScreenEmission, dynamicScale))
    {
        return;
    }
    const float tr = std::max(0.0f, input.tintColor[0]);
    const float tg = std::max(0.0f, input.tintColor[1]);
    const float tb = std::max(0.0f, input.tintColor[2]);
    if (std::max({ tr, tg, tb }) <= 1.0e-4f)
    {
        return;
    }
    const float emissionScale = std::max(0.0f, dynamicScale);
    const QrGeometryPassThroughType passThroughType = OverlayEmissivePassThrough(stage, blend);
    const EditorStaticEmissiveOverlayEntry staticEntry =
        MakeStaticEmissiveEntry(input, stage, outStage.material, passThroughType, emissionScale);
    if (staticOverlayCache != nullptr &&
        staticOverlayCache->IsStaticEmissiveOverlayUploaded(input.overlaySurfaceIndex,
                                                            outStage.stageIndex, staticEntry))
    {
        return;
    }
    outStage.uploadDynamicEmissive = true;
    outStage.duplicateBackfaces = input.twoSided || !HasEffectiveTracedBase(input);
    outStage.emissivePassThrough = passThroughType;
    outStage.emissiveEmissionScale = emissionScale;
    outStage.emissiveTint[0] = tr;
    outStage.emissiveTint[1] = tg;
    outStage.emissiveTint[2] = tb;
}

bool ShouldSkipParallelOverlayStage(const MapOverlayUploadCtx &ctx,
                                    const EditorOverlayUploadInput &input,
                                    const std::string &baseMap, size_t stageIndex,
                                    OverlayStageBlendState &outBlend)
{
    if (ShouldSkipOverlayStagePreCheck(input, stageIndex))
    {
        return true;
    }
    const EditorOverlayStage &stage = (*input.stages)[stageIndex];
    const std::string &activeTexture = ActiveOverlayStageTexture(stage, ctx.options->timeSeconds);
    if (activeTexture.empty() || stage.isLightmap)
    {
        return true;
    }
    outBlend = ResolveOverlayStageBlendAndState(input, stage);
    return !input.cutoutUnderlay && input.blendModeOverride == EditorOverlayBlendMode::Inherit &&
           ShouldSkipTracedOverlayStage(input, baseMap, stageIndex, stage, outBlend.isAdditive,
                                        ctx.scratch->pathScratchA, ctx.scratch->pathScratchB);
}

bool TryPrepareOverlayParallelStage(const MapOverlayUploadCtx &ctx, const std::string &baseMap,
                                    size_t stageIndex, EditorOverlayParallelSlot &slot,
                                    EditorOverlayParallelStage &outStage)
{
    const EditorOverlayUploadInput &input = slot.input;
    OverlayStageBlendState blend;
    if (ShouldSkipParallelOverlayStage(ctx, input, baseMap, stageIndex, blend))
    {
        return false;
    }
    const float timeSeconds = ctx.options->timeSeconds;
    const EditorOverlayStage &stage = (*input.stages)[stageIndex];
    float rgbScale = ComputeOverlayStageRgbScale(input, stageIndex, stage, blend, timeSeconds);
    if (rgbScale <= 1.0e-4f)
    {
        return false;
    }
    const std::string &activeTexture = ActiveOverlayStageTexture(stage, timeSeconds);
    const std::string &textureName =
        ResolveOverlayStageTextureName(input, stageIndex, stage, blend, activeTexture,
                                       ctx.scratch->pathScratchA, ctx.scratch->pathScratchB);
    EditorOverlayMaterialRequest matReq;
    matReq.imageName = textureName;
    matReq.clampMap = stage.clampMap;
    matReq.cleanAdditiveBlack = blend.cleanAdditiveBlack;
    matReq.addScreenEmission =
        ShouldAddScreenEmissionToOverlayStage(input, stageIndex, stage, blend);
    matReq.invertForDarken = blend.invertForDarken;
    matReq.alphaMatteMode = blend.alphaMatteMode;
    matReq.alphaMatteThreshold = blend.alphaMatteThreshold;
    matReq.alphaMatteSoftness = blend.alphaMatteSoftness;
    const QrMaterial material = (*ctx.resolveMat)(matReq);
    if (material == QR_NO_MATERIAL)
    {
        return false;
    }
    const float alphaWave = EvaluateEditorWave(stage.alphaWave, stage.alphaWaveBase,
                                               stage.alphaWaveAmplitude, stage.alphaWavePhase,
                                               stage.alphaWaveFrequency, timeSeconds);
    const float effectiveAlpha = std::clamp(alphaWave * input.alphaScale, 0.0f, 1.0f);
    ApplyOverlayBlendAlphaToRgbScale(blend, effectiveAlpha, rgbScale);
    outStage.stageIndex = stageIndex;
    outStage.material = material;
    outStage.blendSrc = blend.source;
    outStage.blendDst = blend.destination;
    outStage.pipelineState = blend.pipelineState;
    outStage.useDarkenStrength = blend.useDarkenStrength;
    outStage.rgbScale = rgbScale;
    outStage.effectiveAlpha = effectiveAlpha;
    PopulateParallelStageEmissive(ctx.staticOverlayCache, input, stage, blend, outStage);
    return true;
}

bool CanPrepareOverlaySurface(const EditorOverlaySurface &surf)
{
    return !surf.vertices.empty() && !surf.indices.empty() && !surf.stages.empty();
}

void PrepareOverlayParallelSlot(const MapOverlayUploadCtx &ctx, size_t surfaceIndex,
                                EditorOverlayParallelSlot &slot)
{
    slot.active = false;
    slot.stageCount = 0u;
    slot.surface = nullptr;
    const OverlayMaterialScale *scale = FindMapOverlayScale(ctx, surfaceIndex);
    EditorResolvedOverlayState resolved;
    if (scale == nullptr || !ResolveMapOverlaySlotState(ctx, surfaceIndex, resolved))
    {
        return;
    }
    const EditorOverlaySurface &surf = ctx.options->scene->overlaySurfaces[surfaceIndex];
    if (!CanPrepareOverlaySurface(surf))
    {
        return;
    }
    slot.surface = &surf;
    PopulateOverlayUploadMetadata(surf, slot.input);
    ApplyOverlayScaleAndResolvedState(*scale, resolved, surf, surfaceIndex, slot.input);
    const size_t firstStage = slot.input.firstStage;
    const size_t endStage = std::min(slot.input.endStage, slot.input.stages->size());
    if (slot.input.skipAllRasterStages || firstStage >= endStage)
    {
        return;
    }
    if (slot.stages.capacity() < endStage - firstStage)
    {
        slot.stages.reserve(endStage - firstStage);
    }
    static const std::string kEmpty;
    const std::string &baseMap = slot.input.baseStageIndex < slot.input.stages->size()
                                     ? (*slot.input.stages)[slot.input.baseStageIndex].map
                                     : kEmpty;
    for (size_t stageIndex = firstStage; stageIndex < endStage; ++stageIndex)
    {
        if (slot.stageCount >= slot.stages.size())
        {
            slot.stages.emplace_back();
        }
        if (TryPrepareOverlayParallelStage(ctx, baseMap, stageIndex, slot,
                                           slot.stages[slot.stageCount]))
        {
            slot.stageCount++;
        }
    }
    slot.active = (slot.stageCount > 0u);
}

void DeformOverlayUploadGeometry(const EditorOverlaySurface &surf, const EditorCameraBasis &cam,
                                 float timeSeconds, EditorOverlayParallelSlot &slot)
{
    const bool needsDeform =
        surf.deformWave != EditorWaveType::None || surf.autoSprite || surf.autoSprite2;
    if (!needsDeform)
    {
        slot.input.vertices = &surf.vertices;
        slot.input.indices = &surf.indices;
        return;
    }
    slot.deformedVerts = surf.vertices;
    slot.deformedIndices = surf.indices;
    const EditorWaveDeformParams deform{
        surf.deformWave,      surf.deformSpread, surf.deformBase,
        surf.deformAmplitude, surf.deformPhase,  surf.deformFrequency,
    };
    DeformEditorWaveVertices(slot.deformedVerts, deform, timeSeconds);
    DeformEditorAutoSpriteVertices(slot.deformedVerts, slot.deformedIndices, surf.autoSprite,
                                   surf.autoSprite2, cam);
    slot.input.vertices = &slot.deformedVerts;
    slot.input.indices = &slot.deformedIndices;
}

void ExecuteOverlayParallelSlot(const EditorCameraBasis &cam, float timeSeconds,
                                EditorOverlayParallelSlot &slot)
{
    if (!slot.active || slot.surface == nullptr || slot.input.stages == nullptr)
    {
        return;
    }
    DeformOverlayUploadGeometry(*slot.surface, cam, timeSeconds, slot);
    if (slot.input.vertices == nullptr || slot.input.vertices->empty() ||
        slot.input.indices == nullptr || slot.input.indices->empty())
    {
        slot.active = false;
        return;
    }
    for (size_t i = 0u; i < slot.stageCount; ++i)
    {
        EditorOverlayParallelStage &st = slot.stages[i];
        const EditorOverlayStage &stage = (*slot.input.stages)[st.stageIndex];
        PrepareOverlayStageVertices(slot.input, stage, cam, timeSeconds, st.stageVertices,
                                    slot.modVertices);
        if (st.uploadDynamicEmissive)
        {
            BuildEmissiveOverlayStageGeometry(st.stageVertices, *slot.input.indices, st.stageIndex,
                                              st.duplicateBackfaces, st.rayVertices, st.rayIndices);
        }
    }
}

void FlushOverlayParallelStage(QrInstance instance, const EditorOverlayUploadInput &input,
                               const EditorOverlayParallelStage &st)
{
    if (input.stages == nullptr || input.indices == nullptr || input.indices->empty() ||
        st.stageVertices.empty() || st.stageIndex >= input.stages->size())
    {
        return;
    }
    const EditorOverlayStage &stage = (*input.stages)[st.stageIndex];
    OverlayStageBlendState blend;
    blend.useDarkenStrength = st.useDarkenStrength;
    QrRasterizedGeometryUploadInfo info = {};
    info.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT;
    info.vertexCount = uint32_t(st.stageVertices.size());
    info.pVertices = st.stageVertices.data();
    info.indexCount = uint32_t(input.indices->size());
    info.pIndices = input.indices->data();
    info.transform.matrix[0][0] = 1.0f;
    info.transform.matrix[1][1] = 1.0f;
    info.transform.matrix[2][2] = 1.0f;
    AssignOverlayStageInfoColor(input, blend, st.rgbScale, st.effectiveAlpha, info);
    info.material = st.material;
    info.pipelineState = st.pipelineState;
    ApplyOverlayRasterTexCoordTransform(input, stage, info);
    info.blendFuncSrc = st.blendSrc;
    info.blendFuncDst = st.blendDst;
    qrUploadRasterizedGeometry(instance, &info, nullptr, nullptr);
    if (!st.uploadDynamicEmissive || st.rayVertices.empty() || st.rayIndices.empty())
    {
        return;
    }
    const float tr = st.emissiveTint[0];
    const float tg = st.emissiveTint[1];
    const float tb = st.emissiveTint[2];
    const float maxTint = std::max({ tr, tg, tb });
    QrGeometryUploadInfo dynInfo = {};
    dynInfo.uniqueID = 0x50000000ull + (uint64_t(input.overlaySurfaceIndex) << 8u) +
                       uint64_t(st.stageIndex & 0xFFu);
    dynInfo.flags = QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT |
                    QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT;
    dynInfo.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
    dynInfo.passThroughType = st.emissivePassThrough;
    dynInfo.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON_VIEWER;
    dynInfo.vertexCount = uint32_t(st.rayVertices.size());
    dynInfo.pVertices = st.rayVertices.data();
    dynInfo.indexCount = uint32_t(st.rayIndices.size());
    dynInfo.pIndices = st.rayIndices.data();
    dynInfo.layerColors[0] = { st.emissiveEmissionScale * tr, st.emissiveEmissionScale * tg,
                               st.emissiveEmissionScale * tb, 1.0f };
    dynInfo.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    ApplyOverlayDynamicTexCoordTransform(input, stage, dynInfo);
    dynInfo.defaultRoughness = kEditorDefaultRoughness;
    dynInfo.defaultEmission = std::clamp(st.emissiveEmissionScale * maxTint, 0.0f, 1.0f);
    dynInfo.geomMaterial.layerMaterials[0] = st.material;
    dynInfo.transform.matrix[0][0] = 1.0f;
    dynInfo.transform.matrix[1][1] = 1.0f;
    dynInfo.transform.matrix[2][2] = 1.0f;
    qrUploadGeometry(instance, &dynInfo);
}

void UploadMapOverlaysParallel(const MapOverlayUploadCtx &ctx,
                               std::vector<EditorOverlayParallelSlot> &slots)
{
    const size_t orderCount = ctx.scratch->order.size();
    if (slots.size() < orderCount)
    {
        slots.resize(orderCount);
    }
    for (size_t i = 0u; i < orderCount; ++i)
    {
        PrepareOverlayParallelSlot(ctx, ctx.scratch->order[i].index, slots[i]);
    }
    const EditorCameraBasis &cam = *ctx.options->camera;
    const float timeSeconds = ctx.options->timeSeconds;
    EditorParallelFor(uint32_t(orderCount), 1u, [&](uint32_t begin, uint32_t end) {
        for (uint32_t i = begin; i < end; ++i)
        {
            ExecuteOverlayParallelSlot(cam, timeSeconds, slots[i]);
        }
    });
    for (size_t i = 0u; i < orderCount; ++i)
    {
        const EditorOverlayParallelSlot &slot = slots[i];
        if (!slot.active)
        {
            continue;
        }
        for (size_t s = 0u; s < slot.stageCount; ++s)
        {
            FlushOverlayParallelStage(ctx.instance, slot.input, slot.stages[s]);
        }
    }
}

struct StaticEmissiveBatchKey
{
    QrMaterial material = QR_NO_MATERIAL;
    QrGeometryPassThroughType passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    uint32_t layerColorBits[3] = {};
    uint32_t defaultEmissionBits = 0u;
    bool hasTexCoordTransform = false;
    uint32_t texCoordScaleBits[2] = {};
    uint32_t texCoordOffsetBits[2] = {};

    bool operator==(const StaticEmissiveBatchKey &other) const = default;
};

struct PendingStaticEmissiveMember
{
    size_t overlaySurfaceIndex = 0u;
    size_t stageIndex = 0u;
    EditorStaticEmissiveOverlayEntry entry;
};

struct StaticEmissiveBatch
{
    StaticEmissiveBatchKey key;
    float layerColor[3] = {};
    float defaultEmission = 0.0f;
    float texCoordScale[2] = { 1.0f, 1.0f };
    float texCoordOffset[2] = {};
    std::vector<QrVertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<PendingStaticEmissiveMember> members;
};

int FindOrCreateStaticEmissiveBatch(std::vector<StaticEmissiveBatch> &batches,
                                    size_t passCounts[2], const StaticEmissiveBatchKey &key,
                                    const EditorStaticEmissiveOverlayEntry &entry)
{
    for (size_t i = 0; i < batches.size(); i++)
    {
        if (batches[i].key == key)
        {
            return int(i);
        }
    }
    const size_t passIdx = (key.passThroughType == QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE) ? 0u : 1u;
    if (passCounts[passIdx] >= kMaxStaticEmissiveBatchesPerPass)
    {
        return -1;
    }
    passCounts[passIdx]++;
    StaticEmissiveBatch batch;
    batch.key = key;
    batch.layerColor[0] = entry.emissionScale * entry.tintColor[0];
    batch.layerColor[1] = entry.emissionScale * entry.tintColor[1];
    batch.layerColor[2] = entry.emissionScale * entry.tintColor[2];
    const float maxTint = std::max({ entry.tintColor[0], entry.tintColor[1], entry.tintColor[2] });
    batch.defaultEmission = std::clamp(entry.emissionScale * maxTint, 0.0f, 1.0f);
    batch.texCoordScale[0] = entry.texCoordScale[0];
    batch.texCoordScale[1] = entry.texCoordScale[1];
    batch.texCoordOffset[0] = entry.texCoordOffset[0];
    batch.texCoordOffset[1] = entry.texCoordOffset[1];
    batches.push_back(std::move(batch));
    return int(batches.size() - 1u);
}

void AppendGeometryToStaticBatch(StaticEmissiveBatch &batch,
                                 const std::vector<QrVertex> &rayVerts,
                                 const std::vector<uint32_t> &rayIndices)
{
    const uint32_t baseVertex = uint32_t(batch.vertices.size());
    batch.vertices.insert(batch.vertices.end(), rayVerts.begin(), rayVerts.end());
    batch.indices.reserve(batch.indices.size() + rayIndices.size());
    for (uint32_t idx : rayIndices)
    {
        batch.indices.push_back(baseVertex + idx);
    }
}

StaticEmissiveBatchKey BuildStaticEmissiveBatchKey(const EditorOverlayUploadInput &input,
                                                   const EditorOverlayStage &stage,
                                                   const EditorStaticEmissiveOverlayEntry &entry)
{
    const float maxTint = std::max({ entry.tintColor[0], entry.tintColor[1], entry.tintColor[2] });
    const float defaultEmission = std::clamp(entry.emissionScale * maxTint, 0.0f, 1.0f);
    StaticEmissiveBatchKey key;
    key.material = entry.material;
    key.passThroughType = entry.passThroughType;
    key.layerColorBits[0] = std::bit_cast<uint32_t>(entry.emissionScale * entry.tintColor[0]);
    key.layerColorBits[1] = std::bit_cast<uint32_t>(entry.emissionScale * entry.tintColor[1]);
    key.layerColorBits[2] = std::bit_cast<uint32_t>(entry.emissionScale * entry.tintColor[2]);
    key.defaultEmissionBits = std::bit_cast<uint32_t>(defaultEmission);
    key.hasTexCoordTransform = !stage.isEnvironment && HasNonIdentityOverlayTexTransform(input);
    key.texCoordScaleBits[0] = std::bit_cast<uint32_t>(entry.texCoordScale[0]);
    key.texCoordScaleBits[1] = std::bit_cast<uint32_t>(entry.texCoordScale[1]);
    key.texCoordOffsetBits[0] = std::bit_cast<uint32_t>(entry.texCoordOffset[0]);
    key.texCoordOffsetBits[1] = std::bit_cast<uint32_t>(entry.texCoordOffset[1]);
    return key;
}

float ComputeStaticEmissiveScale(const EditorOverlayUploadInput &input, size_t stageIndex,
                                 const EditorOverlayStage &stage,
                                 const OverlayStageBlendState &blend)
{
    float rgbScale = ComputeOverlayStageRgbScale(input, stageIndex, stage, blend, 0.0f);
    if (rgbScale <= 1.0e-4f)
    {
        return 0.0f;
    }
    const float effectiveAlpha = std::clamp(input.alphaScale, 0.0f, 1.0f);
    if (blend.source == QR_BLEND_FACTOR_ONE &&
        (blend.destination == QR_BLEND_FACTOR_ONE ||
         blend.destination == QR_BLEND_FACTOR_ONE_MINUS_SRC_COLOR))
    {
        rgbScale *= effectiveAlpha;
    }
    const bool useScaledDynamic =
        blend.source == QR_BLEND_FACTOR_SRC_ALPHA && blend.destination == QR_BLEND_FACTOR_ONE;
    return useScaledDynamic ? (rgbScale * effectiveAlpha) : rgbScale;
}

struct StaticEmissiveBatchCollector
{
    std::vector<StaticEmissiveBatch> batches;
    size_t passCounts[2] = {};
};

struct StaticEmissiveScaleResult
{
    float dynamicScale = 0.0f;
    bool addScreenEmission = false;
};

bool IsStaticEmissiveStageEligible(const EditorOverlayUploadInput &input, size_t stageIndex,
                                   const EditorOverlayStage *&outStage,
                                   const std::string *&outActiveTexture)
{
    if (stageIndex >= kMaxStaticEmissiveStageIndex ||
        ShouldSkipOverlayStagePreCheck(input, stageIndex))
    {
        return false;
    }
    const EditorOverlayStage &stage = (*input.stages)[stageIndex];
    if (stage.isEnvironment || stage.dynamic || IsEditorTextureStageAnimated(stage))
    {
        return false;
    }
    const std::string &activeTexture = ActiveOverlayStageTexture(stage, 0.0f);
    if (activeTexture.empty() || stage.isLightmap)
    {
        return false;
    }
    outStage = &stage;
    outActiveTexture = &activeTexture;
    return true;
}

bool TryResolveStaticEmissiveScale(const EditorOverlayUploadInput &input, size_t stageIndex,
                                   const EditorOverlayStage &stage,
                                   const OverlayStageBlendState &blend,
                                   StaticEmissiveScaleResult &out)
{
    out.dynamicScale = ComputeStaticEmissiveScale(input, stageIndex, stage, blend);
    out.addScreenEmission = ShouldAddScreenEmissionToOverlayStage(input, stageIndex, stage, blend);
    if (out.dynamicScale <= 1.0e-4f ||
        !ShouldUploadDynamicEmissiveStage(input, out.addScreenEmission, out.dynamicScale))
    {
        return false;
    }
    const float maxTint = std::max({ std::max(0.0f, input.tintColor[0]),
                                     std::max(0.0f, input.tintColor[1]),
                                     std::max(0.0f, input.tintColor[2]) });
    return maxTint > 1.0e-4f;
}

void CollectStaticEmissiveStage(QrInstance instance, const EditorOverlaySceneUploadOptions &options,
                                EditorOverlayCache &cache, const EditorOverlayUploadInput &input,
                                const std::string &baseMap, size_t stageIndex,
                                StaticEmissiveBatchCollector &collector)
{
    const EditorOverlayStage *stagePtr = nullptr;
    const std::string *activeTexturePtr = nullptr;
    if (!IsStaticEmissiveStageEligible(input, stageIndex, stagePtr, activeTexturePtr))
    {
        return;
    }
    const EditorOverlayStage &stage = *stagePtr;
    const std::string &activeTexture = *activeTexturePtr;

    EditorOverlayScratch &scratch = cache.Scratch();
    const OverlayStageBlendState blend = ResolveOverlayStageBlendAndState(input, stage);
    if (!input.cutoutUnderlay && input.blendModeOverride == EditorOverlayBlendMode::Inherit &&
        ShouldSkipTracedOverlayStage(input, baseMap, stageIndex, stage, blend.isAdditive,
                                     scratch.pathScratchA, scratch.pathScratchB))
    {
        return;
    }

    StaticEmissiveScaleResult scale;
    if (!TryResolveStaticEmissiveScale(input, stageIndex, stage, blend, scale))
    {
        return;
    }

    const std::string &textureName =
        ResolveOverlayStageTextureName(input, stageIndex, stage, blend, activeTexture,
                                       scratch.pathScratchA, scratch.pathScratchB);
    EditorOverlayMaterialRequest matReq;
    matReq.imageName = textureName;
    matReq.clampMap = stage.clampMap;
    matReq.cleanAdditiveBlack = blend.cleanAdditiveBlack;
    matReq.addScreenEmission = scale.addScreenEmission;
    matReq.extraTextureLists = options.extraTextureLists;
    matReq.invertForDarken = blend.invertForDarken;
    matReq.alphaMatteMode = blend.alphaMatteMode;
    matReq.alphaMatteThreshold = blend.alphaMatteThreshold;
    matReq.alphaMatteSoftness = blend.alphaMatteSoftness;
    const QrMaterial material =
        cache.GetOverlayStageMaterial(instance, *options.assets, *options.scene, matReq);
    if (material == QR_NO_MATERIAL)
    {
        return;
    }

    const QrGeometryPassThroughType passThroughType = OverlayEmissivePassThrough(stage, blend);
    const EditorStaticEmissiveOverlayEntry entry = MakeStaticEmissiveEntry(
        input, stage, material, passThroughType, std::max(0.0f, scale.dynamicScale));
    const StaticEmissiveBatchKey key = BuildStaticEmissiveBatchKey(input, stage, entry);
    const int batchIdx =
        FindOrCreateStaticEmissiveBatch(collector.batches, collector.passCounts, key, entry);
    if (batchIdx < 0)
    {
        return;
    }

    const EditorCameraBasis zeroCam = {};
    PrepareOverlayStageVertices(input, stage, zeroCam, 0.0f, scratch.stageVertices,
                                scratch.modVertices);
    const bool duplicateBackfaces = input.twoSided || !HasEffectiveTracedBase(input);
    BuildEmissiveOverlayStageGeometry(scratch.stageVertices, *input.indices, stageIndex,
                                      duplicateBackfaces, scratch.rayVerts, scratch.rayIndices);

    StaticEmissiveBatch &batch = collector.batches[size_t(batchIdx)];
    if (batch.vertices.size() + scratch.rayVerts.size() >
        size_t((std::numeric_limits<uint32_t>::max)()))
    {
        return;
    }
    AppendGeometryToStaticBatch(batch, scratch.rayVerts, scratch.rayIndices);
    batch.members.push_back({ input.overlaySurfaceIndex, stageIndex, entry });
}

void UploadStaticEmissiveBatches(QrInstance instance,
                                 const std::vector<StaticEmissiveBatch> &batches,
                                 EditorOverlayCache &cache)
{
    for (size_t batchIdx = 0; batchIdx < batches.size(); batchIdx++)
    {
        const StaticEmissiveBatch &batch = batches[batchIdx];
        if (batch.vertices.empty() || batch.indices.empty())
        {
            continue;
        }
        QrGeometryUploadInfo info = {};
        info.uniqueID = kStaticEmissiveOverlayUniqueIdBase + uint64_t(batchIdx) + 1u;
        info.flags = QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT |
                     QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT |
                     (batch.key.hasTexCoordTransform ? QR_GEOMETRY_UPLOAD_TEXCOORD_TRANSFORM_BIT
                                                      : 0u);
        info.geomType = QR_GEOMETRY_TYPE_STATIC;
        info.passThroughType = batch.key.passThroughType;
        info.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON_VIEWER;
        info.vertexCount = uint32_t(batch.vertices.size());
        info.pVertices = batch.vertices.data();
        info.indexCount = uint32_t(batch.indices.size());
        info.pIndices = batch.indices.data();
        info.layerColors[0] = { batch.layerColor[0], batch.layerColor[1], batch.layerColor[2],
                                1.0f };
        info.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        info.texCoordScale[0] = batch.texCoordScale[0];
        info.texCoordScale[1] = batch.texCoordScale[1];
        info.texCoordOffset[0] = batch.texCoordOffset[0];
        info.texCoordOffset[1] = batch.texCoordOffset[1];
        info.defaultRoughness = kEditorDefaultRoughness;
        info.defaultEmission = batch.defaultEmission;
        info.geomMaterial.layerMaterials[0] = batch.key.material;
        info.transform.matrix[0][0] = 1.0f;
        info.transform.matrix[1][1] = 1.0f;
        info.transform.matrix[2][2] = 1.0f;
        if (qrUploadGeometry(instance, &info) != QR_SUCCESS)
        {
            continue;
        }
        for (const PendingStaticEmissiveMember &member : batch.members)
        {
            cache.RegisterStaticEmissiveOverlay(member.overlaySurfaceIndex, member.stageIndex,
                                                member.entry);
        }
    }
}

} // namespace

void UploadEditorOverlayStageSet(
    QrInstance instance, const EditorOverlayUploadInput &input, const EditorCameraBasis &cam,
    float timeSeconds,
    const std::function<QrMaterial(const std::string &, bool, bool, bool)> &resolveMat)
{
    const OverlayResolveReqFn wrapped = [&](const EditorOverlayMaterialRequest &req) {
        return resolveMat(req.imageName, req.clampMap, req.cleanAdditiveBlack,
                          req.addScreenEmission);
    };
    EditorOverlayScratch localScratch;
    UploadOverlayStageSetInternal(instance, input, cam, timeSeconds, wrapped, localScratch,
                                  nullptr);
}

void UploadEditorOverlayStageSet(
    QrInstance instance, const EditorOverlayUploadInput &input, const EditorCameraBasis &cam,
    float timeSeconds,
    const std::function<QrMaterial(const EditorOverlayMaterialRequest &)> &resolveRequest)
{
    EditorOverlayScratch localScratch;
    UploadOverlayStageSetInternal(instance, input, cam, timeSeconds, resolveRequest, localScratch,
                                  nullptr);
}

void UploadEditorOverlayStageSet(
    QrInstance instance, const EditorOverlayUploadInput &input, const EditorCameraBasis &cam,
    float timeSeconds,
    const std::function<QrMaterial(const EditorOverlayMaterialRequest &)> &resolveRequest,
    EditorOverlayScratch *scratch)
{
    if (scratch != nullptr)
    {
        UploadOverlayStageSetInternal(instance, input, cam, timeSeconds, resolveRequest, *scratch,
                                      nullptr);
        return;
    }
    EditorOverlayScratch localScratch;
    UploadOverlayStageSetInternal(instance, input, cam, timeSeconds, resolveRequest, localScratch,
                                  nullptr);
}

namespace
{

bool NormalizeOverlayBasisAxis(const float src[3], float dst[3])
{
    const float lenSq = src[0] * src[0] + src[1] * src[1] + src[2] * src[2];
    if (!std::isfinite(lenSq) || lenSq <= 1.0e-8f)
    {
        return false;
    }
    const float invLen = 1.0f / std::sqrt(lenSq);
    dst[0] = src[0] * invLen;
    dst[1] = src[1] * invLen;
    dst[2] = src[2] * invLen;
    return true;
}

bool TestOriginRelativeAabbPlane(const float pMin[3], const float pMax[3],
                                 const float normal[3], float pad)
{
    const float nLen = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] +
                                 normal[2] * normal[2]);
    if (!(nLen > 1.0e-6f))
    {
        return true;
    }
    const float px = (normal[0] >= 0.0f) ? pMax[0] : pMin[0];
    const float py = (normal[1] >= 0.0f) ? pMax[1] : pMin[1];
    const float pz = (normal[2] >= 0.0f) ? pMax[2] : pMin[2];
    return (normal[0] * px + normal[1] * py + normal[2] * pz) >= -pad * nLen;
}

bool IsFiniteOverlayBounds(const float aabbMin[3], const float aabbMax[3], const float origin[3])
{
    for (int axis = 0; axis < 3; axis++)
    {
        if (!std::isfinite(aabbMin[axis]) || !std::isfinite(aabbMax[axis]) ||
            !std::isfinite(origin[axis]) || aabbMin[axis] > aabbMax[axis])
        {
            return false;
        }
    }
    return true;
}

float ConservativeOverlayTanHalf(float tanHalfFov)
{
    // Wide >= 130 deg full cone (tan(65 deg) ~= 2.144507) with 1.25x FOV padding.
    constexpr float kMinConservativeTanHalf = 2.144507f;
    if (!std::isfinite(tanHalfFov) || tanHalfFov <= 0.0f)
    {
        return kMinConservativeTanHalf;
    }
    return std::max(tanHalfFov * 1.25f, kMinConservativeTanHalf);
}

} // namespace

bool IsOverlayAabbVisibleToCamera(const float aabbMin[3], const float aabbMax[3],
                                  const EditorCameraBasis &cam, float padding)
{
    if (aabbMin == nullptr || aabbMax == nullptr || !IsFiniteOverlayBounds(aabbMin, aabbMax, cam.origin))
    {
        return true;
    }
    float f[3] = {};
    if (!NormalizeOverlayBasisAxis(cam.forward, f))
    {
        return true;
    }

    const float pad = std::max(0.0f, std::isfinite(padding) ? padding : 0.0f) + 0.05f;
    const float pMin[3] = { aabbMin[0] - cam.origin[0], aabbMin[1] - cam.origin[1],
                            aabbMin[2] - cam.origin[2] };
    const float pMax[3] = { aabbMax[0] - cam.origin[0], aabbMax[1] - cam.origin[1],
                            aabbMax[2] - cam.origin[2] };
    if (!TestOriginRelativeAabbPlane(pMin, pMax, f, pad))
    {
        return false;
    }

    float r[3] = {};
    float u[3] = {};
    if (!NormalizeOverlayBasisAxis(cam.right, r) || !NormalizeOverlayBasisAxis(cam.up, u))
    {
        return true;
    }

    const float tx = ConservativeOverlayTanHalf(cam.tanHalfFovX);
    const float ty = ConservativeOverlayTanHalf(cam.tanHalfFovY);
    const float leftN[3]   = { f[0] * tx + r[0], f[1] * tx + r[1], f[2] * tx + r[2] };
    const float rightN[3]  = { f[0] * tx - r[0], f[1] * tx - r[1], f[2] * tx - r[2] };
    const float bottomN[3] = { f[0] * ty + u[0], f[1] * ty + u[1], f[2] * ty + u[2] };
    const float topN[3]    = { f[0] * ty - u[0], f[1] * ty - u[1], f[2] * ty - u[2] };
    return TestOriginRelativeAabbPlane(pMin, pMax, leftN, pad) &&
           TestOriginRelativeAabbPlane(pMin, pMax, rightN, pad) &&
           TestOriginRelativeAabbPlane(pMin, pMax, bottomN, pad) &&
           TestOriginRelativeAabbPlane(pMin, pMax, topN, pad);
}

namespace
{

bool CanUploadStaticEmissiveOverlays(QrInstance instance,
                                     const EditorOverlaySceneUploadOptions &options)
{
    return instance != nullptr && options.scene != nullptr && options.materials != nullptr &&
           options.assets != nullptr && !options.scene->overlaySurfaces.empty();
}

std::vector<int32_t> MatchOverlayOverridesIfPresent(const EditorOverlaySceneUploadOptions &options,
                                                    const EditorScene &scene, size_t mapCount)
{
    if (options.overlayState == nullptr || options.overlayState->overrides.empty())
    {
        return {};
    }
    return MatchEditorOverlayOverrides(scene, options.overlayState->overrides, mapCount);
}

bool IsStaticEmissiveOverlayCandidate(const EditorOverlaySurface &surf)
{
    return !surf.vertices.empty() && !surf.indices.empty() && !surf.stages.empty() &&
           surf.deformWave == EditorWaveType::None && !surf.autoSprite && !surf.autoSprite2;
}

bool ResolveStaticEmissiveOverlayState(const EditorOverlaySceneUploadOptions &options,
                                       const std::vector<int32_t> &overrideMap, size_t mapCount,
                                       size_t surfIndex, EditorResolvedOverlayState &resolved)
{
    const EditorScene &scene = *options.scene;
    const EditorOverlaySurface &surf = scene.overlaySurfaces[surfIndex];
    resolved = {};
    if (surf.hasInstanceColor)
    {
        std::copy_n(surf.instanceColor, 3, resolved.effectiveColor);
        resolved.hasEffectiveColor = true;
    }
    if (options.overlayState != nullptr && surfIndex < mapCount)
    {
        const int32_t matchedOv =
            (surfIndex < overrideMap.size()) ? overrideMap[surfIndex] : -1;
        resolved = ResolveEditorOverlayInstanceState(scene, *options.overlayState, surfIndex,
                                                     matchedOv);
        if (!resolved.effectiveVisible || resolved.opacity <= 1.0e-4f)
        {
            return false;
        }
    }
    return true;
}

bool HasValidStaticEmissiveInput(const EditorOverlayUploadInput &input)
{
    return !input.skipAllRasterStages && input.vertices != nullptr && input.indices != nullptr &&
           !input.vertices->empty() && !input.indices->empty();
}

} // namespace

void UploadEditorStaticEmissiveOverlays(QrInstance instance,
                                        const EditorOverlaySceneUploadOptions &options,
                                        EditorOverlayCache &cache)
{
    cache.ClearStaticEmissiveOverlays();
    if (!CanUploadStaticEmissiveOverlays(instance, options))
    {
        return;
    }

    const EditorScene &scene = *options.scene;
    const size_t mapCount = std::min(options.mapOverlayCount, scene.overlaySurfaces.size());
    const std::vector<int32_t> overrideMap =
        MatchOverlayOverridesIfPresent(options, scene, mapCount);

    const EditorCameraBasis zeroCam = {};
    static const std::string kEmpty;
    EditorOverlayScratch &scratch = cache.Scratch();
    EditorOverlayUploadInput input;
    OverlayMaterialScale scale;
    StaticEmissiveBatchCollector collector;

    for (size_t surfIndex = 0; surfIndex < scene.overlaySurfaces.size(); surfIndex++)
    {
        const EditorOverlaySurface &surf = scene.overlaySurfaces[surfIndex];
        if (!IsStaticEmissiveOverlayCandidate(surf) ||
            !ResolveOverlayMaterialScale(*options.materials, scene, cache, options.truelightEnabled,
                                         options.emissiveNee, surf.shaderName, scale))
        {
            continue;
        }

        EditorResolvedOverlayState resolved;
        if (!ResolveStaticEmissiveOverlayState(options, overrideMap, mapCount, surfIndex, resolved))
        {
            continue;
        }

        PopulateOverlayUploadInput(surf, zeroCam, 0.0f, scratch.deformedVerts,
                                   scratch.deformedIndices, input);
        ApplyOverlayScaleAndResolvedState(scale, resolved, surf, surfIndex, input);
        if (!HasValidStaticEmissiveInput(input))
        {
            continue;
        }

        const size_t firstStage = input.firstStage;
        const size_t endStage = std::min(input.endStage, input.stages->size());
        const std::string &baseMap =
            input.baseStageIndex < input.stages->size() ? (*input.stages)[input.baseStageIndex].map
                                                        : kEmpty;
        for (size_t stageIndex = firstStage; stageIndex < endStage; stageIndex++)
        {
            CollectStaticEmissiveStage(instance, options, cache, input, baseMap, stageIndex,
                                       collector);
        }
    }

    UploadStaticEmissiveBatches(instance, collector.batches, cache);
}

void UploadEditorOverlaySurfaces(QrInstance instance,
                                 const EditorOverlaySceneUploadOptions &options,
                                 EditorOverlayCache &cache)
{
    if (instance == nullptr || options.scene == nullptr || options.materials == nullptr ||
        options.assets == nullptr || options.camera == nullptr)
    {
        return;
    }

    const EditorScene &scene = *options.scene;
    const bool hasAuthored = options.overlayState != nullptr &&
                             !options.overlayState->authoredDecals.empty() &&
                             options.authoredMeshes != nullptr;
    if (scene.overlaySurfaces.empty() && !hasAuthored)
    {
        return;
    }

    const OverlayResolveReqFn resolveOverlayMat = [&](const EditorOverlayMaterialRequest &baseReq) {
        EditorOverlayMaterialRequest req = baseReq;
        req.extraTextureLists = options.extraTextureLists;
        return cache.GetOverlayStageMaterial(instance, *options.assets, scene, req);
    };

    const size_t mapCount = std::min(options.mapOverlayCount, scene.overlaySurfaces.size());
    std::vector<int32_t> overrideMap;
    if (options.overlayState != nullptr && !options.overlayState->overrides.empty())
    {
        overrideMap = MatchEditorOverlayOverrides(scene, options.overlayState->overrides, mapCount);
    }

    EditorOverlayScratch &scratch = cache.Scratch();
    std::vector<OverlayMaterialScale> scales;
    BuildOverlayOrder(options, cache, scales, scratch.order);
    EditorOverlayUploadInput input;
    const MapOverlayUploadCtx uploadCtx{
        instance, &options, &resolveOverlayMat, &overrideMap, mapCount, &scales,
        &scratch, &cache,   &input,
    };
    if (scratch.order.size() >= kParallelOverlayMinCount && EditorIsParallelEnabled())
    {
        UploadMapOverlaysParallel(uploadCtx, cache.ParallelSlots());
    }
    else
    {
        for (const EditorOverlayOrderItem &item : scratch.order)
        {
            UploadSingleMapOverlaySurface(uploadCtx, item.index);
        }
    }

    UploadAuthoredDecalOverlays(instance, options, resolveOverlayMat, scratch);
}


namespace
{

constexpr float kOverlaySplitPi = 3.14159265358979323846f;
constexpr size_t kMaxSplitOverlayComponents = 512u;

std::string TrimOverlayAscii(std::string_view sv)
{
    size_t start = 0;
    while (start < sv.size() && (sv[start] == ' ' || sv[start] == '\t' || sv[start] == '\r'))
    {
        start++;
    }
    size_t end = sv.size();
    while (end > start && (sv[end - 1] == ' ' || sv[end - 1] == '\t' || sv[end - 1] == '\r'))
    {
        end--;
    }
    return std::string(sv.substr(start, end - start));
}

bool NormalizeVec3Safe(float v[3], const float fallback[3])
{
    const float lenSq = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
    if (!(lenSq > 1.0e-10f))
    {
        v[0] = fallback[0];
        v[1] = fallback[1];
        v[2] = fallback[2];
        return false;
    }
    const float inv = 1.0f / std::sqrt(lenSq);
    v[0] *= inv;
    v[1] *= inv;
    v[2] *= inv;
    return true;
}

float DotVec3(const float a[3], const float b[3])
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

void CrossVec3(const float a[3], const float b[3], float out[3])
{
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

struct SpatialGridKey
{
    int32_t x = 0;
    int32_t y = 0;
    int32_t z = 0;
    bool operator==(const SpatialGridKey &o) const = default;
};

struct SpatialGridKeyHash
{
    size_t operator()(const SpatialGridKey &k) const noexcept
    {
        size_t h = size_t(uint32_t(k.x)) * 73856093u;
        h ^= size_t(uint32_t(k.y)) * 19349663u;
        h ^= size_t(uint32_t(k.z)) * 83492791u;
        return h;
    }
};

SpatialGridKey MakeSpatialGridKey(const float p[3], float cellSize)
{
    return SpatialGridKey{
        int32_t(std::floor(p[0] / cellSize)),
        int32_t(std::floor(p[1] / cellSize)),
        int32_t(std::floor(p[2] / cellSize)),
    };
}

class OverlayTriUnionFind
{
public:
    explicit OverlayTriUnionFind(size_t count) : m_parent(count)
    {
        std::iota(m_parent.begin(), m_parent.end(), 0u);
    }

    size_t Find(size_t x)
    {
        while (m_parent[x] != x)
        {
            m_parent[x] = m_parent[m_parent[x]];
            x = m_parent[x];
        }
        return x;
    }

    void Unite(size_t a, size_t b)
    {
        const size_t ra = Find(a);
        const size_t rb = Find(b);
        if (ra != rb)
        {
            m_parent[rb] = ra;
        }
    }

private:
    std::vector<size_t> m_parent;
};

bool IsValidSplitTriangle(const EditorOverlaySurface &src, size_t triIdx, uint32_t outIdx[3])
{
    const size_t base = triIdx * 3u;
    if (base + 2u >= src.indices.size())
    {
        return false;
    }
    for (int k = 0; k < 3; k++)
    {
        outIdx[k] = src.indices[base + size_t(k)];
        if (outIdx[k] >= src.vertices.size())
        {
            return false;
        }
    }
    return true;
}

void UnionSharedVertexTriangles(const EditorOverlaySurface &src, size_t triCount,
                                OverlayTriUnionFind &uf)
{
    std::vector<int32_t> vertOwner(src.vertices.size(), -1);
    for (size_t t = 0; t < triCount; t++)
    {
        uint32_t tri[3] = {};
        if (!IsValidSplitTriangle(src, t, tri))
        {
            continue;
        }
        for (uint32_t idx : tri)
        {
            if (vertOwner[idx] < 0)
            {
                vertOwner[idx] = int32_t(t);
            }
            else
            {
                uf.Unite(t, size_t(vertOwner[idx]));
            }
        }
    }
}

struct SpatialGridVertEntry
{
    uint32_t vertIdx = 0;
    size_t triIdx = 0;
};

using SpatialVertexGrid =
    std::unordered_map<SpatialGridKey, std::vector<SpatialGridVertEntry>, SpatialGridKeyHash>;

void WeldVertexAgainstNeighbors(const EditorOverlaySurface &src, const SpatialVertexGrid &grid,
                                uint32_t vertIdx, size_t triIdx, const SpatialGridKey &base,
                                OverlayTriUnionFind &uf)
{
    constexpr float kWeldDistSq = 0.25f * 0.25f;
    const float *p = src.vertices[vertIdx].position;
    for (int32_t dz = -1; dz <= 1; dz++)
    {
        for (int32_t dy = -1; dy <= 1; dy++)
        {
            for (int32_t dx = -1; dx <= 1; dx++)
            {
                const auto it = grid.find(SpatialGridKey{ base.x + dx, base.y + dy, base.z + dz });
                if (it == grid.end())
                {
                    continue;
                }
                for (const SpatialGridVertEntry &entry : it->second)
                {
                    if ((src.vertices[vertIdx].packedColor & 0x00FFFFFFu) !=
                        (src.vertices[entry.vertIdx].packedColor & 0x00FFFFFFu))
                    {
                        continue;
                    }
                    const float *q = src.vertices[entry.vertIdx].position;
                    const float ddx = p[0] - q[0];
                    const float ddy = p[1] - q[1];
                    const float ddz = p[2] - q[2];
                    if (ddx * ddx + ddy * ddy + ddz * ddz <= kWeldDistSq)
                    {
                        uf.Unite(triIdx, entry.triIdx);
                    }
                }
            }
        }
    }
}

void UnionSpatialWeldedTriangles(const EditorOverlaySurface &src, size_t triCount,
                                 OverlayTriUnionFind &uf)
{
    constexpr float kCellSize = 0.5f;
    SpatialVertexGrid grid;
    grid.reserve(src.vertices.size());

    for (size_t t = 0; t < triCount; t++)
    {
        uint32_t tri[3] = {};
        if (!IsValidSplitTriangle(src, t, tri))
        {
            continue;
        }
        for (uint32_t vi : tri)
        {
            const SpatialGridKey base = MakeSpatialGridKey(src.vertices[vi].position, kCellSize);
            WeldVertexAgainstNeighbors(src, grid, vi, t, base, uf);
            auto &bucket = grid[base];
            if (bucket.size() < 8u)
            {
                bucket.push_back({ vi, t });
            }
        }
    }
}

struct SplitComponentAabb
{
    size_t repTri = 0;
    float bmin[3] = {};
    float bmax[3] = {};
    float center[3] = {};
    bool valid = false;
};

bool PointInExpandedAabb(const float p[3], const float bmin[3], const float bmax[3], float pad)
{
    return p[0] >= bmin[0] - pad && p[0] <= bmax[0] + pad &&
           p[1] >= bmin[1] - pad && p[1] <= bmax[1] + pad &&
           p[2] >= bmin[2] - pad && p[2] <= bmax[2] + pad;
}

bool AabbsOverlapWithPad(const SplitComponentAabb &a, const SplitComponentAabb &b, float pad)
{
    return a.bmax[0] + pad >= b.bmin[0] && a.bmin[0] - pad <= b.bmax[0] &&
           a.bmax[1] + pad >= b.bmin[1] && a.bmin[1] - pad <= b.bmax[1] &&
           a.bmax[2] + pad >= b.bmin[2] && a.bmin[2] - pad <= b.bmax[2];
}

std::vector<SplitComponentAabb> CollectSplitComponentAabbs(const EditorOverlaySurface &src,
                                                           size_t triCount,
                                                           OverlayTriUnionFind &uf)
{
    std::unordered_map<size_t, size_t> rootToComp;
    std::vector<SplitComponentAabb> comps;
    for (size_t t = 0; t < triCount; t++)
    {
        uint32_t tri[3] = {};
        if (!IsValidSplitTriangle(src, t, tri))
        {
            continue;
        }
        const size_t root = uf.Find(t);
        auto [it, inserted] = rootToComp.emplace(root, comps.size());
        if (inserted)
        {
            comps.emplace_back();
            comps.back().repTri = root;
        }
        SplitComponentAabb &comp = comps[it->second];
        for (uint32_t vi : tri)
        {
            const float *p = src.vertices[vi].position;
            for (int axis = 0; axis < 3; axis++)
            {
                comp.bmin[axis] = comp.valid ? std::min(comp.bmin[axis], p[axis]) : p[axis];
                comp.bmax[axis] = comp.valid ? std::max(comp.bmax[axis], p[axis]) : p[axis];
            }
            comp.valid = true;
        }
    }
    for (SplitComponentAabb &comp : comps)
    {
        for (int axis = 0; axis < 3; axis++)
        {
            comp.center[axis] = 0.5f * (comp.bmin[axis] + comp.bmax[axis]);
        }
    }
    return comps;
}

void AddComponentToCells(
    const SplitComponentAabb &comp, size_t compIdx, float cellSize,
    std::unordered_map<SpatialGridKey, std::vector<size_t>, SpatialGridKeyHash> &cells)
{
    if (!comp.valid)
    {
        return;
    }
    const SpatialGridKey mn = MakeSpatialGridKey(comp.bmin, cellSize);
    const SpatialGridKey mx = MakeSpatialGridKey(comp.bmax, cellSize);
    const int32_t span = (mx.x - mn.x + 1) * (mx.y - mn.y + 1) * (mx.z - mn.z + 1);
    if (span > 64)
    {
        return;
    }
    for (int32_t z = mn.z; z <= mx.z; z++)
    {
        for (int32_t y = mn.y; y <= mx.y; y++)
        {
            for (int32_t x = mn.x; x <= mx.x; x++)
            {
                cells[SpatialGridKey{ x, y, z }].push_back(compIdx);
            }
        }
    }
}

void UniteCrossingCellBucket(const std::vector<SplitComponentAabb> &comps,
                             const std::vector<size_t> &bucket, OverlayTriUnionFind &uf)
{
    for (size_t a = 0; a < bucket.size(); a++)
    {
        const SplitComponentAabb &ca = comps[bucket[a]];
        for (size_t b = a + 1u; b < bucket.size(); b++)
        {
            const SplitComponentAabb &cb = comps[bucket[b]];
            if (!AabbsOverlapWithPad(ca, cb, 0.1f))
            {
                continue;
            }
            if (PointInExpandedAabb(ca.center, cb.bmin, cb.bmax, 0.25f) ||
                PointInExpandedAabb(cb.center, ca.bmin, ca.bmax, 0.25f))
            {
                uf.Unite(ca.repTri, cb.repTri);
            }
        }
    }
}

void UnionCrossedQuadComponents(const EditorOverlaySurface &src, size_t triCount,
                                OverlayTriUnionFind &uf)
{
    const std::vector<SplitComponentAabb> comps = CollectSplitComponentAabbs(src, triCount, uf);
    if (comps.size() < 2u)
    {
        return;
    }

    constexpr float kGridCell = 32.0f;
    std::unordered_map<SpatialGridKey, std::vector<size_t>, SpatialGridKeyHash> cells;
    for (size_t i = 0; i < comps.size(); i++)
    {
        AddComponentToCells(comps[i], i, kGridCell, cells);
    }
    for (const auto &kv : cells)
    {
        UniteCrossingCellBucket(comps, kv.second, uf);
    }
}

void CapComponentCountWithSpatialGrid(const EditorOverlaySurface &src, size_t triCount,
                                      OverlayTriUnionFind &uf)
{
    const std::vector<SplitComponentAabb> comps = CollectSplitComponentAabbs(src, triCount, uf);
    if (comps.size() <= kMaxSplitOverlayComponents)
    {
        return;
    }

    constexpr float kBucketSize = 128.0f;
    std::unordered_map<SpatialGridKey, size_t, SpatialGridKeyHash> cellOwner;
    for (const SplitComponentAabb &comp : comps)
    {
        const SpatialGridKey key = MakeSpatialGridKey(comp.center, kBucketSize);
        auto [it, inserted] = cellOwner.emplace(key, comp.repTri);
        if (!inserted)
        {
            uf.Unite(it->second, comp.repTri);
        }
    }
}

EditorOverlaySurface BuildSplitSurfaceComponent(const EditorOverlaySurface &src,
                                                EditorOverlayCategory resolvedCat,
                                                const std::vector<size_t> &triList)
{
    EditorOverlaySurface dst;
    dst.shaderName = src.shaderName;
    dst.tracedBase = src.tracedBase;
    dst.cutoutUnderlay = src.cutoutUnderlay;
    dst.metallicEnvBase = src.metallicEnvBase;
    dst.twoSided = src.twoSided;
    dst.autoSprite = src.autoSprite;
    dst.autoSprite2 = src.autoSprite2;
    dst.deformWave = src.deformWave;
    dst.deformSpread = src.deformSpread;
    dst.deformBase = src.deformBase;
    dst.deformAmplitude = src.deformAmplitude;
    dst.deformPhase = src.deformPhase;
    dst.deformFrequency = src.deformFrequency;
    dst.surfaceLight = src.surfaceLight;
    dst.baseStageIndex = src.baseStageIndex;
    dst.firstOverlayStage = src.firstOverlayStage;
    dst.endOverlayStage = src.endOverlayStage;
    dst.stages = src.stages;
    dst.category = resolvedCat;
    dst.hasExplicitCategory = src.hasExplicitCategory;
    dst.instanceTag = src.instanceTag;
    dst.hasInstanceColor = src.hasInstanceColor;
    std::copy_n(src.instanceColor, 3, dst.instanceColor);

    std::unordered_map<uint32_t, uint32_t> remap;
    remap.reserve(triList.size() * 3u);
    dst.indices.reserve(triList.size() * 3u);
    for (size_t t : triList)
    {
        for (size_t k = 0; k < 3u; k++)
        {
            const uint32_t oldIdx = src.indices[t * 3u + k];
            auto [it, inserted] = remap.emplace(oldIdx, uint32_t(dst.vertices.size()));
            if (inserted)
            {
                dst.vertices.push_back(src.vertices[oldIdx]);
            }
            dst.indices.push_back(it->second);
        }
    }
    ComputeEditorOverlaySurfaceBounds(dst);
    return dst;
}

void AssignUniqueOverlayInstanceKeys(std::vector<EditorOverlaySurface> &surfaces)
{
    std::unordered_map<std::string, uint32_t> keyCounts;
    keyCounts.reserve(surfaces.size());
    for (EditorOverlaySurface &surf : surfaces)
    {
        const std::string normShader = LowercaseAscii(NormalizeEditorAssetPath(surf.shaderName));
        std::string baseKey;
        if (!surf.instanceTag.empty())
        {
            baseKey = normShader + "#" + surf.instanceTag;
        }
        else
        {
            char coordBuf[96] = {};
            std::snprintf(coordBuf, sizeof(coordBuf), "%lld,%lld,%lld",
                          static_cast<long long>(std::llround(surf.center[0])),
                          static_cast<long long>(std::llround(surf.center[1])),
                          static_cast<long long>(std::llround(surf.center[2])));
            baseKey = normShader + "@" + coordBuf;
        }
        if (surf.hasInstanceColor)
        {
            const uint32_t r =
                uint32_t(std::clamp(std::lround(surf.instanceColor[0] * 255.0f), 0l, 255l));
            const uint32_t g =
                uint32_t(std::clamp(std::lround(surf.instanceColor[1] * 255.0f), 0l, 255l));
            const uint32_t b =
                uint32_t(std::clamp(std::lround(surf.instanceColor[2] * 255.0f), 0l, 255l));
            char colBuf[16] = {};
            std::snprintf(colBuf, sizeof(colBuf), "@c%02x%02x%02x", r, g, b);
            baseKey += colBuf;
        }
        const uint32_t count = ++keyCounts[baseKey];
        surf.instanceKey =
            (count == 1u) ? baseKey : (baseKey + "#" + std::to_string(count));
    }
}

void SplitSingleOverlaySurface(const EditorScene &scene, const EditorOverlaySurface &src,
                               std::vector<EditorOverlaySurface> &outSplit)
{
    const EditorOverlayCategory resolvedCat = ResolveEditorOverlaySurfaceCategory(scene, src);
    const size_t triCount = src.indices.size() / 3u;
    if (src.vertices.empty() || triCount == 0u)
    {
        EditorOverlaySurface copy = src;
        copy.category = resolvedCat;
        ComputeEditorOverlaySurfaceBounds(copy);
        outSplit.push_back(std::move(copy));
        return;
    }

    OverlayTriUnionFind uf(triCount);
    UnionSharedVertexTriangles(src, triCount, uf);
    UnionSpatialWeldedTriangles(src, triCount, uf);
    UnionCrossedQuadComponents(src, triCount, uf);
    CapComponentCountWithSpatialGrid(src, triCount, uf);

    std::unordered_map<size_t, size_t> rootToGroup;
    std::vector<std::vector<size_t>> groups;
    for (size_t t = 0; t < triCount; t++)
    {
        uint32_t tri[3] = {};
        if (!IsValidSplitTriangle(src, t, tri))
        {
            continue;
        }
        const size_t root = uf.Find(t);
        auto [it, inserted] = rootToGroup.emplace(root, groups.size());
        if (inserted)
        {
            groups.emplace_back();
        }
        groups[it->second].push_back(t);
    }

    std::vector<EditorOverlaySurface> comps;
    comps.reserve(groups.size());
    for (const std::vector<size_t> &triList : groups)
    {
        comps.push_back(BuildSplitSurfaceComponent(src, resolvedCat, triList));
    }

    std::sort(comps.begin(), comps.end(),
              [](const EditorOverlaySurface &a, const EditorOverlaySurface &b) {
                  const long long ax = std::llround(a.center[0]);
                  const long long bx = std::llround(b.center[0]);
                  if (ax != bx)
                  {
                      return ax < bx;
                  }
                  const long long ay = std::llround(a.center[1]);
                  const long long by = std::llround(b.center[1]);
                  if (ay != by)
                  {
                      return ay < by;
                  }
                  const long long az = std::llround(a.center[2]);
                  const long long bz = std::llround(b.center[2]);
                  if (az != bz)
                  {
                      return az < bz;
                  }
                  if (a.vertices.size() != b.vertices.size())
                  {
                      return a.vertices.size() < b.vertices.size();
                  }
                  return a.indices.size() < b.indices.size();
              });

    for (EditorOverlaySurface &comp : comps)
    {
        outSplit.push_back(std::move(comp));
    }
}

bool RayIntersectsPaddedAabb(const float origin[3], const float dir[3], const float bmin[3],
                             const float bmax[3], float pad)
{
    float tMin = 0.0f;
    float tMax = 1.0e30f;
    for (int axis = 0; axis < 3; axis++)
    {
        const float lo = bmin[axis] - pad;
        const float hi = bmax[axis] + pad;
        if (std::fabs(dir[axis]) < 1.0e-8f)
        {
            if (origin[axis] < lo || origin[axis] > hi)
            {
                return false;
            }
            continue;
        }
        const float inv = 1.0f / dir[axis];
        float t1 = (lo - origin[axis]) * inv;
        float t2 = (hi - origin[axis]) * inv;
        if (t1 > t2)
        {
            std::swap(t1, t2);
        }
        tMin = std::max(tMin, t1);
        tMax = std::min(tMax, t2);
        if (tMin > tMax)
        {
            return false;
        }
    }
    return tMax >= 0.0f;
}

bool RayIntersectsOverlayTri(const float origin[3], const float dir[3], const float a[3],
                             const float b[3], const float c[3], float &outDist, float outNormal[3])
{
    const float e1[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
    const float e2[3] = { c[0] - a[0], c[1] - a[1], c[2] - a[2] };
    float pvec[3] = {};
    CrossVec3(dir, e2, pvec);
    const float det = DotVec3(e1, pvec);
    if (std::fabs(det) < 1.0e-9f)
    {
        return false;
    }
    const float inv = 1.0f / det;
    const float tvec[3] = { origin[0] - a[0], origin[1] - a[1], origin[2] - a[2] };
    const float u = DotVec3(tvec, pvec) * inv;
    if (u < 0.0f || u > 1.0f)
    {
        return false;
    }
    float qvec[3] = {};
    CrossVec3(tvec, e1, qvec);
    const float v = DotVec3(dir, qvec) * inv;
    if (v < 0.0f || u + v > 1.0f)
    {
        return false;
    }
    const float dist = DotVec3(e2, qvec) * inv;
    if (dist <= 0.0f)
    {
        return false;
    }
    outDist = dist;
    CrossVec3(e1, e2, outNormal);
    static constexpr float kUp[3] = { 0.0f, 0.0f, 1.0f };
    NormalizeVec3Safe(outNormal, kUp);
    return true;
}

bool RayIntersectsSphere(const float origin[3], const float dir[3], const float center[3],
                         float radius, float &outDist)
{
    const float oc[3] = { origin[0] - center[0], origin[1] - center[1], origin[2] - center[2] };
    const float b = DotVec3(oc, dir);
    const float c = DotVec3(oc, oc) - radius * radius;
    const float disc = b * b - c;
    if (disc < 0.0f)
    {
        return false;
    }
    const float sqrtD = std::sqrt(disc);
    float t = -b - sqrtD;
    if (t <= 0.0f)
    {
        t = -b + sqrtD;
    }
    if (t <= 0.0f)
    {
        return false;
    }
    outDist = t;
    return true;
}

bool PickOverlayMesh(const std::vector<QrVertex> &verts, const std::vector<uint32_t> &indices,
                     const float origin[3], const float dir[3], float &outDist, float outNormal[3])
{
    bool hit = false;
    float best = 0.0f;
    float bestN[3] = { 0.0f, 0.0f, 1.0f };
    for (size_t i = 0; i + 2u < indices.size(); i += 3u)
    {
        const uint32_t ia = indices[i + 0u];
        const uint32_t ib = indices[i + 1u];
        const uint32_t ic = indices[i + 2u];
        if (ia >= verts.size() || ib >= verts.size() || ic >= verts.size())
        {
            continue;
        }
        float d = 0.0f;
        float n[3] = {};
        if (RayIntersectsOverlayTri(origin, dir, verts[ia].position, verts[ib].position,
                                    verts[ic].position, d, n) &&
            (!hit || d < best))
        {
            hit = true;
            best = d;
            std::copy_n(n, 3, bestN);
        }
    }
    if (hit)
    {
        outDist = best;
        std::copy_n(bestN, 3, outNormal);
    }
    return hit;
}

struct ClipHalfSpace
{
    float axis[3] = {};
    float origin[3] = {};
    float sign = 1.0f;
    float limit = 1.0f;
};

float EvalHalfSpace(const ClipHalfSpace &plane, const float p[3])
{
    const float d[3] = { p[0] - plane.origin[0], p[1] - plane.origin[1], p[2] - plane.origin[2] };
    return plane.limit + plane.sign * DotVec3(d, plane.axis);
}

void ClipPolyAgainstPlane(const ClipHalfSpace &plane, std::vector<std::array<float, 3>> &poly)
{
    if (poly.empty())
    {
        return;
    }
    std::vector<std::array<float, 3>> out;
    out.reserve(poly.size() + 2u);
    std::array<float, 3> prev = poly.back();
    float prevDist = EvalHalfSpace(plane, prev.data());

    for (const std::array<float, 3> &cur : poly)
    {
        const float curDist = EvalHalfSpace(plane, cur.data());
        const bool prevIn = prevDist >= -1.0e-5f;
        const bool curIn = curDist >= -1.0e-5f;
        if (prevIn != curIn)
        {
            const float denom = prevDist - curDist;
            const float t = (std::fabs(denom) > 1.0e-7f) ? (prevDist / denom) : 0.0f;
            std::array<float, 3> inter{};
            for (int c = 0; c < 3; c++)
            {
                inter[c] = prev[c] + std::clamp(t, 0.0f, 1.0f) * (cur[c] - prev[c]);
            }
            out.push_back(inter);
        }
        if (curIn)
        {
            out.push_back(cur);
        }
        prev = cur;
        prevDist = curDist;
    }
    poly.swap(out);
}

struct DecalBasisVectors
{
    float u[3] = {};
    float v[3] = {};
    float n[3] = {};
    float halfW = 24.0f;
    float halfH = 24.0f;
    float depth = 16.0f;
};

void ClipWorldTriangleIntoDecal(const EditorScene &scene, const EditorAuthoredDecal &decal,
                                const DecalBasisVectors &basis, const QrVertex &va,
                                const QrVertex &vb, const QrVertex &vc,
                                EditorAuthoredDecalMesh &outMesh)
{
    const float e1[3] = {
        vb.position[0] - va.position[0],
        vb.position[1] - va.position[1],
        vb.position[2] - va.position[2],
    };
    const float e2[3] = {
        vc.position[0] - va.position[0],
        vc.position[1] - va.position[1],
        vc.position[2] - va.position[2],
    };
    float triN[3] = {};
    CrossVec3(e1, e2, triN);
    if (!NormalizeVec3Safe(triN, basis.n) || DotVec3(triN, basis.n) <= 0.25f)
    {
        return;
    }

    std::vector<std::array<float, 3>> poly = {
        { va.position[0], va.position[1], va.position[2] },
        { vb.position[0], vb.position[1], vb.position[2] },
        { vc.position[0], vc.position[1], vc.position[2] },
    };

    const ClipHalfSpace planes[6] = {
        { { basis.u[0], basis.u[1], basis.u[2] },
          { decal.origin[0], decal.origin[1], decal.origin[2] }, -1.0f, basis.halfW },
        { { basis.u[0], basis.u[1], basis.u[2] },
          { decal.origin[0], decal.origin[1], decal.origin[2] }, 1.0f, basis.halfW },
        { { basis.v[0], basis.v[1], basis.v[2] },
          { decal.origin[0], decal.origin[1], decal.origin[2] }, -1.0f, basis.halfH },
        { { basis.v[0], basis.v[1], basis.v[2] },
          { decal.origin[0], decal.origin[1], decal.origin[2] }, 1.0f, basis.halfH },
        { { basis.n[0], basis.n[1], basis.n[2] },
          { decal.origin[0], decal.origin[1], decal.origin[2] }, -1.0f, basis.depth },
        { { basis.n[0], basis.n[1], basis.n[2] },
          { decal.origin[0], decal.origin[1], decal.origin[2] }, 1.0f, basis.depth },
    };

    for (const ClipHalfSpace &pl : planes)
    {
        ClipPolyAgainstPlane(pl, poly);
        if (poly.size() < 3u)
        {
            return;
        }
    }

    const uint32_t baseIdx = uint32_t(outMesh.vertices.size());
    const float invW = 1.0f / std::max(basis.halfW * 2.0f, 1.0e-3f);
    const float invH = 1.0f / std::max(basis.halfH * 2.0f, 1.0e-3f);
    uint32_t cluster = (va.cluster != 0u) ? va.cluster : ((vb.cluster != 0u) ? vb.cluster : vc.cluster);
    if (cluster == 0u)
    {
        cluster = ResolveEditorLightCluster(scene, decal.origin);
        if (cluster == QR_CLUSTER_NONE)
        {
            cluster = 0u;
        }
    }

    for (const std::array<float, 3> &pt : poly)
    {
        const float rel[3] = {
            pt[0] - decal.origin[0],
            pt[1] - decal.origin[1],
            pt[2] - decal.origin[2],
        };
        QrVertex v = {};
        v.position[0] = pt[0] + triN[0] * decal.normalOffset;
        v.position[1] = pt[1] + triN[1] * decal.normalOffset;
        v.position[2] = pt[2] + triN[2] * decal.normalOffset;
        v.normal[0] = triN[0];
        v.normal[1] = triN[1];
        v.normal[2] = triN[2];
        v.texCoord[0] = 0.5f + DotVec3(rel, basis.u) * invW;
        v.texCoord[1] = 0.5f - DotVec3(rel, basis.v) * invH;
        v.packedColor = 0xFFFFFFFFu;
        v.cluster = cluster;
        outMesh.vertices.push_back(v);
    }

    for (size_t k = 1u; k + 1u < poly.size(); k++)
    {
        outMesh.indices.push_back(baseIdx);
        outMesh.indices.push_back(baseIdx + uint32_t(k));
        outMesh.indices.push_back(baseIdx + uint32_t(k + 1u));
    }
}

void AppendFallbackDecalQuad(const EditorScene &scene, const EditorAuthoredDecal &decal,
                             const DecalBasisVectors &basis, EditorAuthoredDecalMesh &outMesh)
{
    uint32_t cluster = ResolveEditorLightCluster(scene, decal.origin);
    if (cluster == QR_CLUSTER_NONE)
    {
        cluster = 0u;
    }

    const float corners[4][2] = {
        { -basis.halfW, basis.halfH },
        { basis.halfW, basis.halfH },
        { basis.halfW, -basis.halfH },
        { -basis.halfW, -basis.halfH },
    };
    static constexpr float kUvs[4][2] = {
        { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f },
    };
    static constexpr uint32_t kQuadIndices[6] = { 0u, 3u, 2u, 0u, 2u, 1u };

    const uint32_t base = uint32_t(outMesh.vertices.size());
    for (int i = 0; i < 4; i++)
    {
        QrVertex v = {};
        for (int axis = 0; axis < 3; axis++)
        {
            v.position[axis] = decal.origin[axis] + basis.n[axis] * decal.normalOffset +
                               basis.u[axis] * corners[i][0] + basis.v[axis] * corners[i][1];
            v.normal[axis] = basis.n[axis];
        }
        v.texCoord[0] = kUvs[i][0];
        v.texCoord[1] = kUvs[i][1];
        v.packedColor = 0xFFFFFFFFu;
        v.cluster = cluster;
        outMesh.vertices.push_back(v);
    }
    for (uint32_t idx : kQuadIndices)
    {
        outMesh.indices.push_back(base + idx);
    }
}

void FinalizeDecalMeshBounds(EditorAuthoredDecalMesh &mesh, bool twoSided)
{
    if (twoSided && !mesh.vertices.empty() && !mesh.indices.empty())
    {
        const uint32_t base = uint32_t(mesh.vertices.size());
        const size_t srcVertCount = mesh.vertices.size();
        const size_t srcIdxCount = mesh.indices.size();
        mesh.vertices.reserve(srcVertCount * 2u);
        for (size_t i = 0; i < srcVertCount; i++)
        {
            QrVertex back = mesh.vertices[i];
            back.normal[0] = -back.normal[0];
            back.normal[1] = -back.normal[1];
            back.normal[2] = -back.normal[2];
            mesh.vertices.push_back(back);
        }
        mesh.indices.reserve(srcIdxCount * 2u);
        for (size_t i = 0; i + 2u < srcIdxCount; i += 3u)
        {
            mesh.indices.push_back(base + mesh.indices[i + 0u]);
            mesh.indices.push_back(base + mesh.indices[i + 2u]);
            mesh.indices.push_back(base + mesh.indices[i + 1u]);
        }
    }

    mesh.valid = !mesh.vertices.empty() && !mesh.indices.empty();
    if (!mesh.valid)
    {
        return;
    }
    for (int axis = 0; axis < 3; axis++)
    {
        mesh.boundsMin[axis] = mesh.vertices[0].position[axis];
        mesh.boundsMax[axis] = mesh.vertices[0].position[axis];
    }
    for (const QrVertex &v : mesh.vertices)
    {
        for (int axis = 0; axis < 3; axis++)
        {
            mesh.boundsMin[axis] = std::min(mesh.boundsMin[axis], v.position[axis]);
            mesh.boundsMax[axis] = std::max(mesh.boundsMax[axis], v.position[axis]);
        }
    }
}

bool IsProjectedOverlayScreenPtInside(const LightProjectionCamera &cam, const MarqueeRect &rect,
                                      float sx, float sy)
{
    return IsProjectedPointVisible(cam, sx, sy) && sx >= rect.minX && sx <= rect.maxX &&
           sy >= rect.minY && sy <= rect.maxY;
}

bool OverlayProjectedRectOverlapsMarquee(const LightProjectionCamera &cam, const MarqueeRect &rect,
                                         const float projBounds[4])
{
    const float visMaxX = (cam.visibleMaxX >= 0.0f) ? cam.visibleMaxX : cam.viewportWidth;
    const float visMaxY = (cam.visibleMaxY >= 0.0f) ? cam.visibleMaxY : cam.viewportHeight;
    const float clampMinX = std::max(rect.minX, cam.visibleMinX);
    const float clampMinY = std::max(rect.minY, cam.visibleMinY);
    const float clampMaxX = std::min(rect.maxX, visMaxX);
    const float clampMaxY = std::min(rect.maxY, visMaxY);
    return clampMinX <= clampMaxX && clampMinY <= clampMaxY &&
           projBounds[2] >= clampMinX && projBounds[0] <= clampMaxX &&
           projBounds[3] >= clampMinY && projBounds[1] <= clampMaxY;
}

bool IsOverlayAabbVisibleInMarquee(const LightProjectionCamera &cam, const MarqueeRect &rect,
                                   const float bmin[3], const float bmax[3])
{
    const float corners[8][3] = {
        { bmin[0], bmin[1], bmin[2] }, { bmax[0], bmin[1], bmin[2] },
        { bmax[0], bmax[1], bmin[2] }, { bmin[0], bmax[1], bmin[2] },
        { bmin[0], bmin[1], bmax[2] }, { bmax[0], bmin[1], bmax[2] },
        { bmax[0], bmax[1], bmax[2] }, { bmin[0], bmax[1], bmax[2] },
    };
    const float center[3] = {
        0.5f * (bmin[0] + bmax[0]),
        0.5f * (bmin[1] + bmax[1]),
        0.5f * (bmin[2] + bmax[2]),
    };

    float sx = 0.0f;
    float sy = 0.0f;
    if (ProjectLightWorldPoint(cam, center, sx, sy) &&
        IsProjectedOverlayScreenPtInside(cam, rect, sx, sy))
    {
        return true;
    }

    bool anyProjected = false;
    float projBounds[4] = { 1.0e30f, 1.0e30f, -1.0e30f, -1.0e30f };
    for (int i = 0; i < 8; i++)
    {
        if (!ProjectLightWorldPoint(cam, corners[i], sx, sy))
        {
            continue;
        }
        anyProjected = true;
        projBounds[0] = std::min(projBounds[0], sx);
        projBounds[1] = std::min(projBounds[1], sy);
        projBounds[2] = std::max(projBounds[2], sx);
        projBounds[3] = std::max(projBounds[3], sy);
        if (IsProjectedOverlayScreenPtInside(cam, rect, sx, sy))
        {
            return true;
        }
    }
    if (!anyProjected)
    {
        return false;
    }
    return OverlayProjectedRectOverlapsMarquee(cam, rect, projBounds);
}

std::vector<int32_t> MergeSortedUniqueIndices(const std::vector<int32_t> *existing,
                                              std::vector<int32_t> &added)
{
    if (existing != nullptr)
    {
        added.insert(added.end(), existing->begin(), existing->end());
    }
    std::sort(added.begin(), added.end());
    added.erase(std::unique(added.begin(), added.end()), added.end());
    return added;
}

std::string QuoteOverlayYamlString(std::string_view text)
{
    std::string out = "\"";
    out.reserve(text.size() + 4u);
    for (char ch : text)
    {
        if (ch == '\\' || ch == '"')
        {
            out += '\\';
        }
        out += ch;
    }
    out += '"';
    return out;
}

std::string StripYamlInlineComment(std::string_view val)
{
    std::string trimmed = TrimOverlayAscii(val);
    if (trimmed.empty())
    {
        return trimmed;
    }
    if (trimmed.front() == '"' || trimmed.front() == '\'')
    {
        const char quote = trimmed.front();
        std::string out;
        for (size_t i = 1u; i < trimmed.size(); i++)
        {
            if (quote == '"' && trimmed[i] == '\\' && i + 1u < trimmed.size())
            {
                out += trimmed[++i];
                continue;
            }
            if (trimmed[i] == quote)
            {
                return out;
            }
            out += trimmed[i];
        }
        return out;
    }
    for (size_t i = 0; i < trimmed.size(); i++)
    {
        if (trimmed[i] == '#' && (i == 0u || trimmed[i - 1u] == ' ' || trimmed[i - 1u] == '\t'))
        {
            return TrimOverlayAscii(std::string_view(trimmed).substr(0, i));
        }
    }
    return trimmed;
}

std::string FormatOverlayFloat(float v)
{
    char buf[32] = {};
    std::snprintf(buf, sizeof(buf), "%.6g", double(v));
    return buf;
}

std::string FormatOverlayVec3(const float v[3])
{
    return "[" + FormatOverlayFloat(v[0]) + ", " + FormatOverlayFloat(v[1]) + ", " +
           FormatOverlayFloat(v[2]) + "]";
}

bool ParseOverlayVec3(std::string_view raw, float out[3])
{
    std::string s = StripYamlInlineComment(raw);
    for (char &c : s)
    {
        if (c == '[' || c == ']' || c == ',')
        {
            c = ' ';
        }
    }
    float parsed[3] = {};
    const char *p = s.c_str();
    for (int i = 0; i < 3; i++)
    {
        char *end = nullptr;
        parsed[i] = std::strtof(p, &end);
        if (end == p || !std::isfinite(parsed[i]))
        {
            return false;
        }
        p = end;
    }
    std::copy_n(parsed, 3, out);
    return true;
}

float ParseOverlayFloat(std::string_view raw, float fallback)
{
    const std::string s = StripYamlInlineComment(raw);
    if (s.empty())
    {
        return fallback;
    }
    char *end = nullptr;
    const float v = std::strtof(s.c_str(), &end);
    return (end != s.c_str() && std::isfinite(v)) ? v : fallback;
}

bool ParseOverlayBool(std::string_view raw, bool fallback)
{
    const std::string low = LowercaseAscii(StripYamlInlineComment(raw));
    if (low == "true" || low == "1" || low == "yes")
    {
        return true;
    }
    if (low == "false" || low == "0" || low == "no")
    {
        return false;
    }
    return fallback;
}

std::vector<std::string_view> SplitOverlayLinesKeepEnd(std::string_view text)
{
    std::vector<std::string_view> lines;
    size_t pos = 0;
    while (pos < text.size())
    {
        const size_t nl = text.find('\n', pos);
        if (nl == std::string_view::npos)
        {
            lines.push_back(text.substr(pos));
            break;
        }
        lines.push_back(text.substr(pos, nl - pos + 1u));
        pos = nl + 1u;
    }
    return lines;
}

std::string_view StripOverlayLineEnd(std::string_view line)
{
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
    {
        line.remove_suffix(1u);
    }
    return line;
}

size_t LeadingOverlaySpaces(std::string_view raw)
{
    size_t n = 0;
    while (n < raw.size() && (raw[n] == ' ' || raw[n] == '\t'))
    {
        n++;
    }
    return n;
}

bool IsMeaningfulOverlayLine(std::string_view raw)
{
    const std::string t = TrimOverlayAscii(raw);
    return !t.empty() && t.front() != '#';
}

bool FindOverlayLevelRange(const std::vector<std::string_view> &lines, const std::string &levelKey,
                           size_t &outHead, size_t &outEnd)
{
    const std::string want = LowercaseAscii(levelKey);
    for (size_t i = 0; i < lines.size(); i++)
    {
        const std::string_view raw = StripOverlayLineEnd(lines[i]);
        if (!IsMeaningfulOverlayLine(raw) || LeadingOverlaySpaces(raw) != 0u)
        {
            continue;
        }
        const std::string t = TrimOverlayAscii(raw);
        const size_t colon = t.find(':');
        if (colon == std::string::npos ||
            LowercaseAscii(TrimOverlayAscii(std::string_view(t).substr(0, colon))) != want)
        {
            continue;
        }
        outHead = i + 1u;
        outEnd = lines.size();
        for (size_t j = outHead; j < lines.size(); j++)
        {
            const std::string_view nextRaw = StripOverlayLineEnd(lines[j]);
            if (IsMeaningfulOverlayLine(nextRaw) && LeadingOverlaySpaces(nextRaw) == 0u)
            {
                outEnd = j;
                break;
            }
        }
        return true;
    }
    return false;
}

void ParseHiddenCategoriesInline(std::string_view val, EditorOverlayLevelState &outState)
{
    std::string s = StripYamlInlineComment(val);
    for (char &c : s)
    {
        if (c == '[' || c == ']' || c == ',')
        {
            c = ' ';
        }
    }
    size_t pos = 0;
    while (pos < s.size())
    {
        while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t'))
        {
            pos++;
        }
        size_t end = pos;
        while (end < s.size() && s[end] != ' ' && s[end] != '\t')
        {
            end++;
        }
        if (end > pos)
        {
            EditorOverlayCategory cat = EditorOverlayCategory::Decal;
            if (ParseEditorOverlayCategory(std::string_view(s).substr(pos, end - pos), cat))
            {
                outState.hiddenCategories[size_t(cat)] = true;
            }
        }
        pos = end;
    }
}

void ApplyOverlayGroupField(std::string_view key, std::string_view val, EditorOverlayGroup &grp)
{
    if (key == "name")
    {
        grp.name = StripYamlInlineComment(val);
    }
    else if (key == "enabled")
    {
        grp.enabled = ParseOverlayBool(val, grp.enabled);
    }
    else if (key == "emissive")
    {
        grp.allowEmissive = ParseOverlayBool(val, grp.allowEmissive);
    }
    else if (key == "color")
    {
        grp.hasColor = ParseOverlayVec3(val, grp.color);
    }
    else if (key == "emissive_scale")
    {
        grp.emissiveScale = std::clamp(ParseOverlayFloat(val, grp.emissiveScale), 0.0f, 32.0f);
    }
}

void ApplyOverlayOverrideVisualField(std::string_view key, std::string_view val,
                                     EditorOverlayInstanceOverride &ov)
{
    if (key == "visibility")
    {
        ParseEditorOverlayVisibility(StripYamlInlineComment(val), ov.visibility);
    }
    else if (key == "category")
    {
        EditorOverlayCategory cat = EditorOverlayCategory::Decal;
        if (ParseEditorOverlayCategory(StripYamlInlineComment(val), cat))
        {
            ov.hasCategoryOverride = true;
            ov.categoryOverride = cat;
        }
    }
    else if (key == "opacity")
    {
        ov.opacity = std::clamp(ParseOverlayFloat(val, ov.opacity), 0.0f, 1.0f);
    }
    else if (key == "blend")
    {
        ParseEditorOverlayBlendMode(StripYamlInlineComment(val), ov.blendMode);
    }
    else if (key == "normal_offset")
    {
        ov.normalOffset = std::clamp(ParseOverlayFloat(val, ov.normalOffset), -16.0f, 16.0f);
    }
    else if (key == "traced_pbr")
    {
        ov.promoteToTraced = ParseOverlayBool(val, ov.promoteToTraced);
    }
}

void ApplyOverlayOverrideField(std::string_view key, std::string_view val,
                               EditorOverlayInstanceOverride &ov)
{
    if (key == "key")
    {
        ov.key = StripYamlInlineComment(val);
    }
    else if (key == "shader")
    {
        ov.shaderName = StripYamlInlineComment(val);
    }
    else if (key == "origin")
    {
        ov.hasOrigin = ParseOverlayVec3(val, ov.origin);
    }
    else if (key == "group")
    {
        ov.group = StripYamlInlineComment(val);
    }
    else if (key == "enabled")
    {
        ov.enabled = ParseOverlayBool(val, ov.enabled);
    }
    else if (key == "emissive")
    {
        ov.allowEmissive = ParseOverlayBool(val, ov.allowEmissive);
    }
    else if (key == "color")
    {
        ov.hasColor = ParseOverlayVec3(val, ov.color);
    }
    else if (key == "emissive_scale")
    {
        ov.emissiveScale = std::clamp(ParseOverlayFloat(val, ov.emissiveScale), 0.0f, 32.0f);
    }
    else
    {
        ApplyOverlayOverrideVisualField(key, val, ov);
    }
}

void ApplyAuthoredDecalGeometryField(std::string_view key, std::string_view val,
                                     EditorAuthoredDecal &dec)
{
    if (key == "origin")
    {
        ParseOverlayVec3(val, dec.origin);
    }
    else if (key == "normal")
    {
        ParseOverlayVec3(val, dec.normal);
    }
    else if (key == "tangent")
    {
        ParseOverlayVec3(val, dec.tangent);
    }
    else if (key == "width")
    {
        dec.width = std::clamp(ParseOverlayFloat(val, dec.width), 1.0f, 4096.0f);
    }
    else if (key == "height")
    {
        dec.height = std::clamp(ParseOverlayFloat(val, dec.height), 1.0f, 4096.0f);
    }
    else if (key == "depth")
    {
        dec.depth = std::clamp(ParseOverlayFloat(val, dec.depth), 0.5f, 512.0f);
    }
    else if (key == "rotation")
    {
        dec.rotationDeg = ParseOverlayFloat(val, dec.rotationDeg);
    }
    else if (key == "normal_offset")
    {
        dec.normalOffset = std::clamp(ParseOverlayFloat(val, dec.normalOffset), -16.0f, 16.0f);
    }
}

void ApplyAuthoredDecalStyleField(std::string_view key, std::string_view val,
                                  EditorAuthoredDecal &dec)
{
    if (key == "name")
    {
        dec.name = StripYamlInlineComment(val);
    }
    else if (key == "texture")
    {
        dec.texture = StripYamlInlineComment(val);
    }
    else if (key == "category")
    {
        ParseEditorOverlayCategory(StripYamlInlineComment(val), dec.category);
    }
    else if (key == "opacity")
    {
        dec.opacity = std::clamp(ParseOverlayFloat(val, dec.opacity), 0.0f, 1.0f);
    }
    else if (key == "blend")
    {
        ParseEditorOverlayBlendMode(StripYamlInlineComment(val), dec.blendMode);
    }
    else if (key == "traced_pbr")
    {
        dec.promoteToTraced = ParseOverlayBool(val, dec.promoteToTraced);
    }
    else if (key == "clip_to_surface")
    {
        dec.clipToSurface = ParseOverlayBool(val, dec.clipToSurface);
    }
    else if (key == "two_sided")
    {
        dec.twoSided = ParseOverlayBool(val, dec.twoSided);
    }
    else if (key == "enabled")
    {
        dec.enabled = ParseOverlayBool(val, dec.enabled);
    }
    else if (key == "group")
    {
        dec.group = StripYamlInlineComment(val);
    }
    else if (key == "emissive")
    {
        dec.allowEmissive = ParseOverlayBool(val, dec.allowEmissive);
    }
    else if (key == "color")
    {
        dec.hasColor = ParseOverlayVec3(val, dec.color);
    }
    else if (key == "emissive_scale")
    {
        dec.emissiveScale = std::clamp(ParseOverlayFloat(val, dec.emissiveScale), 0.0f, 32.0f);
    }
}

void ApplyAuthoredDecalField(std::string_view key, std::string_view val, EditorAuthoredDecal &dec)
{
    ApplyAuthoredDecalGeometryField(key, val, dec);
    ApplyAuthoredDecalStyleField(key, val, dec);
}

enum class OverlayParseSection : uint8_t
{
    None = 0,
    HiddenCategories,
    Groups,
    Overrides,
    Authored,
};

bool TrySwitchOverlayParseSection(const std::string &trimmed, OverlayParseSection &section,
                                  EditorOverlayLevelState &outState)
{
    const size_t colon = trimmed.find(':');
    if (colon == std::string::npos)
    {
        return false;
    }
    const std::string key =
        LowercaseAscii(TrimOverlayAscii(std::string_view(trimmed).substr(0, colon)));
    const std::string_view val = std::string_view(trimmed).substr(colon + 1u);
    if (key == "hidden_categories")
    {
        section = OverlayParseSection::HiddenCategories;
        ParseHiddenCategoriesInline(val, outState);
    }
    else if (key == "groups")
    {
        section = OverlayParseSection::Groups;
    }
    else if (key == "overrides")
    {
        section = OverlayParseSection::Overrides;
    }
    else if (key == "authored")
    {
        section = OverlayParseSection::Authored;
    }
    else
    {
        section = OverlayParseSection::None;
    }
    return true;
}

void ParseOverlaySectionItemLine(const std::string &trimmed, OverlayParseSection section,
                                 EditorOverlayLevelState &outState)
{
    if (section == OverlayParseSection::HiddenCategories && trimmed.rfind("- ", 0u) == 0u)
    {
        EditorOverlayCategory cat = EditorOverlayCategory::Decal;
        if (ParseEditorOverlayCategory(StripYamlInlineComment(std::string_view(trimmed).substr(2u)),
                                       cat))
        {
            outState.hiddenCategories[size_t(cat)] = true;
        }
        return;
    }

    std::string body = trimmed;
    if (body.rfind("- ", 0u) == 0u)
    {
        if (section == OverlayParseSection::Groups)
        {
            outState.groups.emplace_back();
        }
        else if (section == OverlayParseSection::Overrides)
        {
            outState.overrides.emplace_back();
        }
        else if (section == OverlayParseSection::Authored)
        {
            outState.authoredDecals.emplace_back();
        }
        body = TrimOverlayAscii(std::string_view(body).substr(2u));
    }

    const size_t colon = body.find(':');
    if (colon == std::string::npos)
    {
        return;
    }
    const std::string key = LowercaseAscii(TrimOverlayAscii(std::string_view(body).substr(0, colon)));
    const std::string_view val = std::string_view(body).substr(colon + 1u);
    if (section == OverlayParseSection::Groups && !outState.groups.empty())
    {
        ApplyOverlayGroupField(key, val, outState.groups.back());
    }
    else if (section == OverlayParseSection::Overrides && !outState.overrides.empty())
    {
        ApplyOverlayOverrideField(key, val, outState.overrides.back());
    }
    else if (section == OverlayParseSection::Authored && !outState.authoredDecals.empty())
    {
        ApplyAuthoredDecalField(key, val, outState.authoredDecals.back());
    }
}

void ParseOverlaySubBlockLine(std::string_view raw, OverlayParseSection &section,
                              EditorOverlayLevelState &outState)
{
    const size_t indent = LeadingOverlaySpaces(raw);
    const std::string trimmed = TrimOverlayAscii(raw);
    if (indent <= 4u && trimmed.rfind("- ", 0u) != 0u)
    {
        TrySwitchOverlayParseSection(trimmed, section, outState);
        return;
    }
    ParseOverlaySectionItemLine(trimmed, section, outState);
}

void AppendOverlayTextWithNewline(std::string &dst, std::string_view suffix)
{
    if (suffix.empty())
    {
        return;
    }
    if (!dst.empty() && dst.back() != '\n')
    {
        dst += '\n';
    }
    dst.append(suffix);
}

bool TryExtractOverlaySubSectionKey(std::string_view lineKeepEnd, std::string &outKey)
{
    const std::string_view raw = StripOverlayLineEnd(lineKeepEnd);
    if (!IsMeaningfulOverlayLine(raw) || LeadingOverlaySpaces(raw) > 2u)
    {
        return false;
    }
    const std::string t = TrimOverlayAscii(raw);
    const size_t colon = t.find(':');
    outKey = (colon == std::string::npos)
                 ? std::string()
                 : LowercaseAscii(TrimOverlayAscii(std::string_view(t).substr(0, colon)));
    return true;
}

bool MergeOverlayLinesInRange(const std::vector<std::string_view> &lines, size_t head, size_t end,
                              std::string_view rendered, std::string &outMerged)
{
    bool skipping = false;
    bool hadBlock = false;
    bool inserted = false;
    std::string subKey;
    for (size_t i = 0; i < lines.size(); i++)
    {
        if (i == end && !inserted)
        {
            AppendOverlayTextWithNewline(outMerged, rendered);
            inserted = !rendered.empty();
        }
        const bool inRange = (i >= head && i < end);
        if (inRange && TryExtractOverlaySubSectionKey(lines[i], subKey))
        {
            skipping = (subKey == "overlays");
            hadBlock = hadBlock || skipping;
            if (skipping && !inserted && !rendered.empty())
            {
                outMerged.append(rendered);
                inserted = true;
            }
            if (skipping)
            {
                continue;
            }
        }
        if (!(inRange && skipping))
        {
            outMerged.append(lines[i]);
        }
    }
    if (!inserted)
    {
        AppendOverlayTextWithNewline(outMerged, rendered);
    }
    return hadBlock;
}

} // namespace

const char *EditorOverlayCategoryKey(EditorOverlayCategory category)
{
    switch (category)
    {
    case EditorOverlayCategory::Signage:
        return "signage";
    case EditorOverlayCategory::FakeShadow:
        return "fake_shadow";
    case EditorOverlayCategory::FakeFlare:
        return "fake_flare";
    case EditorOverlayCategory::SpriteFx:
        return "sprite_fx";
    case EditorOverlayCategory::Decal:
    default:
        return "decal";
    }
}

const char *EditorOverlayCategoryLabel(EditorOverlayCategory category)
{
    switch (category)
    {
    case EditorOverlayCategory::Signage:
        return "Signage / Text";
    case EditorOverlayCategory::FakeShadow:
        return "Fake Shadow";
    case EditorOverlayCategory::FakeFlare:
        return "Fake Flare / Glow";
    case EditorOverlayCategory::SpriteFx:
        return "Sprite / FX";
    case EditorOverlayCategory::Decal:
    default:
        return "Decal";
    }
}

bool ParseEditorOverlayCategory(std::string_view text, EditorOverlayCategory &outCategory)
{
    const std::string low = LowercaseAscii(TrimOverlayAscii(text));
    if (low == "decal")
    {
        outCategory = EditorOverlayCategory::Decal;
        return true;
    }
    if (low == "signage" || low == "sign" || low == "label")
    {
        outCategory = EditorOverlayCategory::Signage;
        return true;
    }
    if (low == "fake_shadow" || low == "shadow")
    {
        outCategory = EditorOverlayCategory::FakeShadow;
        return true;
    }
    if (low == "fake_flare" || low == "flare")
    {
        outCategory = EditorOverlayCategory::FakeFlare;
        return true;
    }
    if (low == "sprite_fx" || low == "sprite" || low == "fx")
    {
        outCategory = EditorOverlayCategory::SpriteFx;
        return true;
    }
    return false;
}

const char *EditorOverlayBlendModeKey(EditorOverlayBlendMode mode)
{
    switch (mode)
    {
    case EditorOverlayBlendMode::Alpha:
        return "alpha";
    case EditorOverlayBlendMode::Darken:
        return "darken";
    case EditorOverlayBlendMode::Additive:
        return "additive";
    case EditorOverlayBlendMode::Cutout:
        return "cutout";
    case EditorOverlayBlendMode::UnmatteBlack:
        return "unmatte_black";
    case EditorOverlayBlendMode::UnmatteWhite:
        return "unmatte_white";
    case EditorOverlayBlendMode::Screen:
        return "screen";
    case EditorOverlayBlendMode::Inherit:
    default:
        return "inherit";
    }
}

const char *EditorOverlayBlendModeLabel(EditorOverlayBlendMode mode)
{
    switch (mode)
    {
    case EditorOverlayBlendMode::Alpha:
        return "Alpha";
    case EditorOverlayBlendMode::Darken:
        return "Darken";
    case EditorOverlayBlendMode::Additive:
        return "Additive";
    case EditorOverlayBlendMode::Cutout:
        return "Cutout";
    case EditorOverlayBlendMode::UnmatteBlack:
        return "Black Matte (Alpha)";
    case EditorOverlayBlendMode::UnmatteWhite:
        return "White Matte (Alpha)";
    case EditorOverlayBlendMode::Screen:
        return "Screen";
    case EditorOverlayBlendMode::Inherit:
    default:
        return "Default";
    }
}

bool ParseEditorOverlayBlendMode(std::string_view text, EditorOverlayBlendMode &outMode)
{
    struct Alias
    {
        const char *name;
        EditorOverlayBlendMode mode;
    };
    static constexpr Alias kAliases[] = {
        {"inherit", EditorOverlayBlendMode::Inherit},
        {"default", EditorOverlayBlendMode::Inherit},
        {"alpha", EditorOverlayBlendMode::Alpha},
        {"darken", EditorOverlayBlendMode::Darken},
        {"multiply", EditorOverlayBlendMode::Darken},
        {"additive", EditorOverlayBlendMode::Additive},
        {"add", EditorOverlayBlendMode::Additive},
        {"cutout", EditorOverlayBlendMode::Cutout},
        {"alphatest", EditorOverlayBlendMode::Cutout},
        {"unmatte_black", EditorOverlayBlendMode::UnmatteBlack},
        {"black_matte", EditorOverlayBlendMode::UnmatteBlack},
        {"unmatte_white", EditorOverlayBlendMode::UnmatteWhite},
        {"white_matte", EditorOverlayBlendMode::UnmatteWhite},
        {"screen", EditorOverlayBlendMode::Screen},
    };
    const std::string low = LowercaseAscii(TrimOverlayAscii(text));
    for (const Alias &alias : kAliases)
    {
        if (low == alias.name)
        {
            outMode = alias.mode;
            return true;
        }
    }
    return false;
}

const char *EditorOverlayVisibilityKey(EditorOverlayVisibility visibility)
{
    switch (visibility)
    {
    case EditorOverlayVisibility::Visible:
        return "visible";
    case EditorOverlayVisibility::Hidden:
        return "hidden";
    case EditorOverlayVisibility::Deleted:
        return "deleted";
    case EditorOverlayVisibility::Inherit:
    default:
        return "inherit";
    }
}

bool ParseEditorOverlayVisibility(std::string_view text, EditorOverlayVisibility &outVisibility)
{
    const std::string low = LowercaseAscii(TrimOverlayAscii(text));
    if (low == "inherit")
    {
        outVisibility = EditorOverlayVisibility::Inherit;
        return true;
    }
    if (low == "visible")
    {
        outVisibility = EditorOverlayVisibility::Visible;
        return true;
    }
    if (low == "hidden")
    {
        outVisibility = EditorOverlayVisibility::Hidden;
        return true;
    }
    if (low == "deleted")
    {
        outVisibility = EditorOverlayVisibility::Deleted;
        return true;
    }
    return false;
}

bool EditorOverlayInstanceOverride::IsIdentity() const
{
    return group.empty() && enabled && allowEmissive && !hasColor &&
           std::fabs(emissiveScale - 1.0f) < 1.0e-4f &&
           visibility == EditorOverlayVisibility::Inherit && !hasCategoryOverride &&
           std::fabs(opacity - 1.0f) < 1.0e-4f && blendMode == EditorOverlayBlendMode::Inherit &&
           std::fabs(normalOffset) < 1.0e-4f && !promoteToTraced;
}

bool EditorOverlayLevelState::IsEmpty() const
{
    for (bool hidden : hiddenCategories)
    {
        if (hidden)
        {
            return false;
        }
    }
    return groups.empty() && overrides.empty() && authoredDecals.empty();
}

EditorOverlayCategory ResolveEditorOverlaySurfaceCategory(const EditorScene &scene,
                                                          const EditorOverlaySurface &surface)
{
    if (surface.hasExplicitCategory || surface.category != EditorOverlayCategory::Decal)
    {
        return surface.category;
    }
    const EditorTexture *tex = FindEditorSceneTextureByName(scene, surface.shaderName);
    if (tex != nullptr &&
        (tex->hasOverlayCategory || tex->overlayCategory != EditorOverlayCategory::Decal))
    {
        return tex->overlayCategory;
    }
    return EditorOverlayCategory::Decal;
}

void ComputeEditorOverlaySurfaceBounds(EditorOverlaySurface &surface)
{
    surface.hasBounds = !surface.vertices.empty();
    if (!surface.hasBounds)
    {
        std::fill_n(surface.boundsMin, 3, 0.0f);
        std::fill_n(surface.boundsMax, 3, 0.0f);
        std::fill_n(surface.center, 3, 0.0f);
        surface.averageNormal[0] = 0.0f;
        surface.averageNormal[1] = 0.0f;
        surface.averageNormal[2] = 1.0f;
        return;
    }

    for (int axis = 0; axis < 3; axis++)
    {
        surface.boundsMin[axis] = surface.vertices[0].position[axis];
        surface.boundsMax[axis] = surface.vertices[0].position[axis];
    }
    for (const QrVertex &v : surface.vertices)
    {
        for (int axis = 0; axis < 3; axis++)
        {
            surface.boundsMin[axis] = std::min(surface.boundsMin[axis], v.position[axis]);
            surface.boundsMax[axis] = std::max(surface.boundsMax[axis], v.position[axis]);
        }
    }
    for (int axis = 0; axis < 3; axis++)
    {
        surface.center[axis] = 0.5f * (surface.boundsMin[axis] + surface.boundsMax[axis]);
    }

    float nAccum[3] = {};
    for (size_t i = 0; i + 2u < surface.indices.size(); i += 3u)
    {
        const uint32_t ia = surface.indices[i + 0u];
        const uint32_t ib = surface.indices[i + 1u];
        const uint32_t ic = surface.indices[i + 2u];
        if (ia >= surface.vertices.size() || ib >= surface.vertices.size() ||
            ic >= surface.vertices.size())
        {
            continue;
        }
        const float *pa = surface.vertices[ia].position;
        const float *pb = surface.vertices[ib].position;
        const float *pc = surface.vertices[ic].position;
        const float e1[3] = { pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2] };
        const float e2[3] = { pc[0] - pa[0], pc[1] - pa[1], pc[2] - pa[2] };
        float fn[3] = {};
        CrossVec3(e1, e2, fn);
        nAccum[0] += fn[0];
        nAccum[1] += fn[1];
        nAccum[2] += fn[2];
    }
    static constexpr float kUp[3] = { 0.0f, 0.0f, 1.0f };
    if (!NormalizeVec3Safe(nAccum, kUp))
    {
        for (const QrVertex &v : surface.vertices)
        {
            nAccum[0] += v.normal[0];
            nAccum[1] += v.normal[1];
            nAccum[2] += v.normal[2];
        }
        NormalizeVec3Safe(nAccum, kUp);
    }
    std::copy_n(nAccum, 3, surface.averageNormal);
}

void SplitEditorSceneOverlayInstances(EditorScene &scene)
{
    if (scene.overlaySurfaces.empty())
    {
        return;
    }

    std::vector<EditorOverlaySurface> split;
    split.reserve(scene.overlaySurfaces.size());
    for (const EditorOverlaySurface &src : scene.overlaySurfaces)
    {
        SplitSingleOverlaySurface(scene, src, split);
    }
    AssignUniqueOverlayInstanceKeys(split);
    scene.overlaySurfaces = std::move(split);
}

void MatchOverlayOverridesExactKeys(const EditorScene &scene, size_t count,
                                    const std::vector<EditorOverlayInstanceOverride> &overrides,
                                    std::vector<int32_t> &surfaceToOverride,
                                    std::vector<bool> &overrideUsed)
{
    std::unordered_map<std::string, size_t> keyToSurface;
    keyToSurface.reserve(count);
    for (size_t s = 0; s < count; s++)
    {
        if (!scene.overlaySurfaces[s].instanceKey.empty())
        {
            keyToSurface.emplace(scene.overlaySurfaces[s].instanceKey, s);
        }
    }

    for (size_t o = 0; o < overrides.size(); o++)
    {
        if (overrides[o].key.empty())
        {
            continue;
        }
        const auto found = keyToSurface.find(overrides[o].key);
        if (found != keyToSurface.end() && surfaceToOverride[found->second] < 0)
        {
            surfaceToOverride[found->second] = int32_t(o);
            overrideUsed[o] = true;
        }
    }
}

int32_t FindOverlaySurfaceFallbackByOrigin(const EditorScene &scene, size_t count,
                                           const EditorOverlayInstanceOverride &ov,
                                           const std::vector<int32_t> &surfaceToOverride)
{
    constexpr float kMaxFallbackDistSq = 8.0f * 8.0f;
    const std::string wantShader = LowercaseAscii(NormalizeEditorAssetPath(ov.shaderName));
    int32_t bestSurface = -1;
    float bestDistSq = kMaxFallbackDistSq;
    for (size_t s = 0; s < count; s++)
    {
        if (surfaceToOverride[s] >= 0)
        {
            continue;
        }
        const EditorOverlaySurface &surf = scene.overlaySurfaces[s];
        if (LowercaseAscii(NormalizeEditorAssetPath(surf.shaderName)) != wantShader)
        {
            continue;
        }
        const float dx = surf.center[0] - ov.origin[0];
        const float dy = surf.center[1] - ov.origin[1];
        const float dz = surf.center[2] - ov.origin[2];
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 <= bestDistSq)
        {
            bestDistSq = d2;
            bestSurface = int32_t(s);
        }
    }
    return bestSurface;
}

std::vector<int32_t> MatchEditorOverlayOverrides(
    const EditorScene &scene, const std::vector<EditorOverlayInstanceOverride> &overrides,
    size_t maxOverlayCount)
{
    const size_t count = std::min(maxOverlayCount, scene.overlaySurfaces.size());
    std::vector<int32_t> surfaceToOverride(count, -1);
    if (count == 0u || overrides.empty())
    {
        return surfaceToOverride;
    }

    std::vector<bool> overrideUsed(overrides.size(), false);
    MatchOverlayOverridesExactKeys(scene, count, overrides, surfaceToOverride, overrideUsed);

    for (size_t o = 0; o < overrides.size(); o++)
    {
        if (overrideUsed[o] || !overrides[o].hasOrigin || overrides[o].shaderName.empty())
        {
            continue;
        }
        const int32_t bestSurface =
            FindOverlaySurfaceFallbackByOrigin(scene, count, overrides[o], surfaceToOverride);
        if (bestSurface >= 0)
        {
            surfaceToOverride[size_t(bestSurface)] = int32_t(o);
            overrideUsed[o] = true;
        }
    }

    return surfaceToOverride;
}

int32_t FindEditorOverlayGroupIndex(const EditorOverlayLevelState &state, std::string_view name)
{
    const std::string want = LowercaseAscii(TrimOverlayAscii(name));
    if (want.empty())
    {
        return -1;
    }
    for (size_t i = 0; i < state.groups.size(); i++)
    {
        if (LowercaseAscii(TrimOverlayAscii(state.groups[i].name)) == want)
        {
            return int32_t(i);
        }
    }
    return -1;
}

namespace
{

void ApplyMatchedOverlayGroupAndOverride(const EditorOverlayLevelState &state, int32_t ovIdx,
                                         EditorResolvedOverlayState &out, bool &groupEnabled)
{
    if (ovIdx < 0 || size_t(ovIdx) >= state.overrides.size())
    {
        return;
    }
    const EditorOverlayInstanceOverride &ov = state.overrides[size_t(ovIdx)];
    out.groupName = ov.group;
    bool groupAllowEmissive = true;
    float groupEmissiveScale = 1.0f;
    const int32_t grpIdx = FindEditorOverlayGroupIndex(state, ov.group);
    if (grpIdx >= 0)
    {
        const EditorOverlayGroup &grp = state.groups[size_t(grpIdx)];
        groupEnabled = grp.enabled;
        groupAllowEmissive = grp.allowEmissive;
        groupEmissiveScale = grp.emissiveScale;
        if (grp.hasColor)
        {
            std::copy_n(grp.color, 3, out.effectiveColor);
            out.hasEffectiveColor = true;
        }
    }
    if (ov.hasColor)
    {
        std::copy_n(ov.color, 3, out.effectiveColor);
        out.hasEffectiveColor = true;
    }
    if (ov.hasCategoryOverride)
    {
        out.category = ov.categoryOverride;
    }
    out.visibility = ov.visibility;
    out.enabled = ov.enabled;
    out.effectiveAllowEmissive = ov.allowEmissive && groupAllowEmissive;
    out.effectiveEmissiveScale =
        std::max(0.0f, ov.emissiveScale) * std::max(0.0f, groupEmissiveScale);
    out.opacity = std::clamp(ov.opacity, 0.0f, 1.0f);
    out.blendMode = ov.blendMode;
    out.normalOffset = ov.normalOffset;
    out.promoteToTraced = ov.promoteToTraced;
}

bool ResolveOverlayInstanceBaseVisibility(const EditorOverlayLevelState &state,
                                          const EditorResolvedOverlayState &out)
{
    switch (out.visibility)
    {
    case EditorOverlayVisibility::Visible:
        return true;
    case EditorOverlayVisibility::Hidden:
    case EditorOverlayVisibility::Deleted:
        return false;
    case EditorOverlayVisibility::Inherit:
    default:
        return !state.hiddenCategories[size_t(out.category)];
    }
}

} // namespace

EditorResolvedOverlayState ResolveEditorOverlayInstanceState(
    const EditorScene &scene, const EditorOverlayLevelState &state, size_t instanceIndex,
    int32_t matchedOverrideIndex)
{
    EditorResolvedOverlayState out;
    if (instanceIndex >= scene.overlaySurfaces.size())
    {
        return out;
    }

    const EditorOverlaySurface &surf = scene.overlaySurfaces[instanceIndex];
    out.category = ResolveEditorOverlaySurfaceCategory(scene, surf);
    if (surf.hasInstanceColor)
    {
        std::copy_n(surf.instanceColor, 3, out.effectiveColor);
        out.hasEffectiveColor = true;
    }

    int32_t ovIdx = matchedOverrideIndex;
    if (ovIdx == -2)
    {
        const std::vector<int32_t> map =
            MatchEditorOverlayOverrides(scene, state.overrides, scene.overlaySurfaces.size());
        ovIdx = instanceIndex < map.size() ? map[instanceIndex] : -1;
    }
    out.overrideIndex = ovIdx;

    bool groupEnabled = true;
    ApplyMatchedOverlayGroupAndOverride(state, ovIdx, out, groupEnabled);
    const bool baseVisible = ResolveOverlayInstanceBaseVisibility(state, out);
    out.effectiveVisible = baseVisible && out.enabled && groupEnabled;
    return out;
}

EditorResolvedOverlayState ResolveEditorAuthoredDecalState(const EditorOverlayLevelState &state,
                                                           size_t decalIndex)
{
    EditorResolvedOverlayState out;
    if (decalIndex >= state.authoredDecals.size())
    {
        return out;
    }
    const EditorAuthoredDecal &dec = state.authoredDecals[decalIndex];
    out.category = dec.category;
    out.groupName = dec.group;
    out.enabled = dec.enabled;
    out.opacity = std::clamp(dec.opacity, 0.0f, 1.0f);
    out.blendMode = dec.blendMode;
    out.normalOffset = dec.normalOffset;
    out.promoteToTraced = dec.promoteToTraced;

    bool groupEnabled = true;
    bool groupAllowEmissive = true;
    float groupEmissiveScale = 1.0f;
    const int32_t grpIdx = FindEditorOverlayGroupIndex(state, dec.group);
    if (grpIdx >= 0)
    {
        const EditorOverlayGroup &grp = state.groups[size_t(grpIdx)];
        groupEnabled = grp.enabled;
        groupAllowEmissive = grp.allowEmissive;
        groupEmissiveScale = grp.emissiveScale;
        if (grp.hasColor)
        {
            std::copy_n(grp.color, 3, out.effectiveColor);
            out.hasEffectiveColor = true;
        }
    }
    if (dec.hasColor)
    {
        std::copy_n(dec.color, 3, out.effectiveColor);
        out.hasEffectiveColor = true;
    }
    out.effectiveVisible = dec.enabled && groupEnabled;
    out.effectiveAllowEmissive = dec.allowEmissive && groupAllowEmissive;
    out.effectiveEmissiveScale =
        std::max(0.0f, dec.emissiveScale) * std::max(0.0f, groupEmissiveScale);
    return out;
}

EditorOverlayInstanceOverride &GetOrCreateEditorOverlayOverride(const EditorScene &scene,
                                                                EditorOverlayLevelState &state,
                                                                size_t instanceIndex)
{
    const std::vector<int32_t> map =
        MatchEditorOverlayOverrides(scene, state.overrides, scene.overlaySurfaces.size());
    if (instanceIndex < map.size() && map[instanceIndex] >= 0 &&
        size_t(map[instanceIndex]) < state.overrides.size())
    {
        return state.overrides[size_t(map[instanceIndex])];
    }

    state.overrides.emplace_back();
    EditorOverlayInstanceOverride &ov = state.overrides.back();
    if (instanceIndex < scene.overlaySurfaces.size())
    {
        const EditorOverlaySurface &surf = scene.overlaySurfaces[instanceIndex];
        ov.key = surf.instanceKey;
        ov.shaderName = surf.shaderName;
        std::copy_n(surf.center, 3, ov.origin);
        ov.hasOrigin = true;
    }
    return ov;
}

void PruneIdentityOverlayOverrides(EditorOverlayLevelState &state)
{
    state.overrides.erase(
        std::remove_if(state.overrides.begin(), state.overrides.end(),
                       [](const EditorOverlayInstanceOverride &ov) { return ov.IsIdentity(); }),
        state.overrides.end());
}

void ComputeDefaultDecalTangent(const float normal[3], const float cameraRight[3],
                                float outTangent[3])
{
    float n[3] = { normal[0], normal[1], normal[2] };
    static constexpr float kUp[3] = { 0.0f, 0.0f, 1.0f };
    NormalizeVec3Safe(n, kUp);

    if (std::fabs(n[2]) < 0.9f)
    {
        CrossVec3(kUp, n, outTangent);
        static constexpr float kX[3] = { 1.0f, 0.0f, 0.0f };
        NormalizeVec3Safe(outTangent, kX);
        return;
    }

    float hint[3] = { 1.0f, 0.0f, 0.0f };
    if (cameraRight != nullptr)
    {
        std::copy_n(cameraRight, 3, hint);
    }
    const float proj = DotVec3(hint, n);
    outTangent[0] = hint[0] - proj * n[0];
    outTangent[1] = hint[1] - proj * n[1];
    outTangent[2] = hint[2] - proj * n[2];
    static constexpr float kFallback[3] = { 0.0f, 1.0f, 0.0f };
    if (!NormalizeVec3Safe(outTangent, kFallback))
    {
        CrossVec3(kFallback, n, outTangent);
        static constexpr float kX[3] = { 1.0f, 0.0f, 0.0f };
        NormalizeVec3Safe(outTangent, kX);
    }
}

void BuildEditorAuthoredDecalBasis(const float normal[3], const float tangentHint[3],
                                   float rotationDeg, float outU[3], float outV[3], float outN[3])
{
    static constexpr float kUp[3] = { 0.0f, 0.0f, 1.0f };
    std::copy_n(normal, 3, outN);
    NormalizeVec3Safe(outN, kUp);

    float u0[3] = {};
    if (tangentHint != nullptr)
    {
        const float proj = DotVec3(tangentHint, outN);
        u0[0] = tangentHint[0] - proj * outN[0];
        u0[1] = tangentHint[1] - proj * outN[1];
        u0[2] = tangentHint[2] - proj * outN[2];
    }
    if (DotVec3(u0, u0) <= 1.0e-6f)
    {
        ComputeDefaultDecalTangent(outN, nullptr, u0);
    }
    else
    {
        static constexpr float kX[3] = { 1.0f, 0.0f, 0.0f };
        NormalizeVec3Safe(u0, kX);
    }

    float v0[3] = {};
    CrossVec3(outN, u0, v0);
    static constexpr float kY[3] = { 0.0f, 1.0f, 0.0f };
    NormalizeVec3Safe(v0, kY);

    const float rad = rotationDeg * (kOverlaySplitPi / 180.0f);
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    for (int axis = 0; axis < 3; axis++)
    {
        outU[axis] = c * u0[axis] + s * v0[axis];
        outV[axis] = -s * u0[axis] + c * v0[axis];
    }
}

namespace
{

void ClipSurfaceIntoDecal(const EditorScene &scene, const EditorAuthoredDecal &decal,
                          const DecalBasisVectors &basis, const EditorSurface &surf,
                          const float prismMin[3], const float prismMax[3],
                          EditorAuthoredDecalMesh &outMesh)
{
    if (surf.isOverlayOnly ||
        (surf.kind != EditorSurfaceKind::Opaque && surf.kind != EditorSurfaceKind::Fence))
    {
        return;
    }
    for (size_t i = 0; i + 2u < surf.indices.size(); i += 3u)
    {
        const uint32_t ia = surf.indices[i + 0u];
        const uint32_t ib = surf.indices[i + 1u];
        const uint32_t ic = surf.indices[i + 2u];
        if (ia >= surf.vertices.size() || ib >= surf.vertices.size() || ic >= surf.vertices.size())
        {
            continue;
        }
        const QrVertex &va = surf.vertices[ia];
        const QrVertex &vb = surf.vertices[ib];
        const QrVertex &vc = surf.vertices[ic];
        bool outside = false;
        for (int axis = 0; axis < 3 && !outside; axis++)
        {
            const float triMin =
                std::min({ va.position[axis], vb.position[axis], vc.position[axis] });
            const float triMax =
                std::max({ va.position[axis], vb.position[axis], vc.position[axis] });
            outside = triMax < prismMin[axis] || triMin > prismMax[axis];
        }
        if (!outside)
        {
            ClipWorldTriangleIntoDecal(scene, decal, basis, va, vb, vc, outMesh);
        }
    }
}

void ClipWorldSurfacesIntoDecal(const EditorScene &scene, const EditorAuthoredDecal &decal,
                                const DecalBasisVectors &basis, EditorAuthoredDecalMesh &outMesh)
{
    if (!decal.clipToSurface || scene.surfaces.empty())
    {
        return;
    }
    float prismMin[3] = {};
    float prismMax[3] = {};
    for (int axis = 0; axis < 3; axis++)
    {
        const float ext = std::fabs(basis.u[axis]) * basis.halfW +
                          std::fabs(basis.v[axis]) * basis.halfH +
                          std::fabs(basis.n[axis]) * basis.depth + 1.0f;
        prismMin[axis] = decal.origin[axis] - ext;
        prismMax[axis] = decal.origin[axis] + ext;
    }
    for (const EditorSurface &surf : scene.surfaces)
    {
        ClipSurfaceIntoDecal(scene, decal, basis, surf, prismMin, prismMax, outMesh);
    }
}

void PickMapOverlayInstances(const EditorScene &scene, const EditorOverlayLevelState &state,
                             const float origin[3], const float direction[3],
                             const EditorOverlayPickOptions &options, EditorOverlayPickResult &best)
{
    const size_t mapCount = std::min(options.mapOverlayCount, scene.overlaySurfaces.size());
    const std::vector<int32_t> overrideMap =
        MatchEditorOverlayOverrides(scene, state.overrides, mapCount);
    for (size_t i = 0; i < mapCount; i++)
    {
        const EditorOverlaySurface &surf = scene.overlaySurfaces[i];
        const int32_t matchedOv = (i < overrideMap.size()) ? overrideMap[i] : -1;
        const EditorResolvedOverlayState resolved =
            ResolveEditorOverlayInstanceState(scene, state, i, matchedOv);
        if (!options.includeHidden && !resolved.effectiveVisible)
        {
            continue;
        }
        if (surf.hasBounds && !RayIntersectsPaddedAabb(origin, direction, surf.boundsMin,
                                                      surf.boundsMax, 1.5f))
        {
            continue;
        }
        float dist = 0.0f;
        float normal[3] = { 0.0f, 0.0f, 1.0f };
        bool hit = PickOverlayMesh(surf.vertices, surf.indices, origin, direction, dist, normal);
        if (!hit && (surf.autoSprite || surf.autoSprite2) && surf.hasBounds)
        {
            const float radius = std::clamp(
                0.5f * std::max({ surf.boundsMax[0] - surf.boundsMin[0],
                                  surf.boundsMax[1] - surf.boundsMin[1],
                                  surf.boundsMax[2] - surf.boundsMin[2] }),
                4.0f, 24.0f);
            hit = RayIntersectsSphere(origin, direction, surf.center, radius, dist);
            std::copy_n(surf.averageNormal, 3, normal);
        }
        if (hit && (!best.hit || dist < best.distance))
        {
            best.hit = true;
            best.isAuthored = false;
            best.index = int32_t(i);
            best.distance = dist;
            std::copy_n(normal, 3, best.normal);
        }
    }
}

void PickAuthoredDecalInstances(const EditorScene &scene, const EditorOverlayLevelState &state,
                                const std::vector<EditorAuthoredDecalMesh> &authoredMeshes,
                                const float origin[3], const float direction[3],
                                const EditorOverlayPickOptions &options,
                                EditorOverlayPickResult &best)
{
    for (size_t i = 0; i < state.authoredDecals.size(); i++)
    {
        const EditorAuthoredDecal &decal = state.authoredDecals[i];
        const EditorResolvedOverlayState resolved = ResolveEditorAuthoredDecalState(state, i);
        if (!options.includeHidden && !resolved.effectiveVisible)
        {
            continue;
        }
        EditorAuthoredDecalMesh localMesh;
        const EditorAuthoredDecalMesh *meshPtr =
            (i < authoredMeshes.size() && authoredMeshes[i].valid) ? &authoredMeshes[i] : nullptr;
        if (meshPtr == nullptr)
        {
            BuildEditorAuthoredDecalMesh(scene, decal, localMesh);
            meshPtr = &localMesh;
        }
        if (!meshPtr->valid || !RayIntersectsPaddedAabb(origin, direction, meshPtr->boundsMin,
                                                         meshPtr->boundsMax, 1.5f))
        {
            continue;
        }
        float dist = 0.0f;
        float normal[3] = { 0.0f, 0.0f, 1.0f };
        if (PickOverlayMesh(meshPtr->vertices, meshPtr->indices, origin, direction, dist,
                            normal) &&
            (!best.hit || dist < best.distance))
        {
            best.hit = true;
            best.isAuthored = true;
            best.index = int32_t(i);
            best.distance = dist;
            std::copy_n(normal, 3, best.normal);
        }
    }
}

void CollectMarqueeMapOverlays(const LightProjectionCamera &cam, const MarqueeRect &rect,
                              const EditorScene &scene, const EditorOverlayLevelState &state,
                              const EditorOverlayMarqueeQuery &query,
                              std::vector<int32_t> &outIndices)
{
    const size_t mapCount = std::min(query.mapOverlayCount, scene.overlaySurfaces.size());
    const std::vector<int32_t> overrideMap =
        MatchEditorOverlayOverrides(scene, state.overrides, mapCount);
    for (size_t i = 0; i < mapCount; i++)
    {
        const EditorOverlaySurface &surf = scene.overlaySurfaces[i];
        if (!surf.hasBounds)
        {
            continue;
        }
        const int32_t matchedOv = (i < overrideMap.size()) ? overrideMap[i] : -1;
        const EditorResolvedOverlayState resolved =
            ResolveEditorOverlayInstanceState(scene, state, i, matchedOv);
        if (!query.includeHidden && !resolved.effectiveVisible)
        {
            continue;
        }
        if (query.categoryFilter >= 0 && int32_t(resolved.category) != query.categoryFilter)
        {
            continue;
        }
        if (IsOverlayAabbVisibleInMarquee(cam, rect, surf.boundsMin, surf.boundsMax))
        {
            outIndices.push_back(int32_t(i));
        }
    }
}

void CollectMarqueeAuthoredDecals(const LightProjectionCamera &cam, const MarqueeRect &rect,
                                  const EditorScene &scene, const EditorOverlayLevelState &state,
                                  const std::vector<EditorAuthoredDecalMesh> &authoredMeshes,
                                  const EditorOverlayMarqueeQuery &query,
                                  std::vector<int32_t> &outIndices)
{
    for (size_t i = 0; i < state.authoredDecals.size(); i++)
    {
        const EditorAuthoredDecal &decal = state.authoredDecals[i];
        const EditorResolvedOverlayState resolved = ResolveEditorAuthoredDecalState(state, i);
        if (!query.includeHidden && !resolved.effectiveVisible)
        {
            continue;
        }
        if (query.categoryFilter >= 0 && int32_t(decal.category) != query.categoryFilter)
        {
            continue;
        }
        EditorAuthoredDecalMesh localMesh;
        const EditorAuthoredDecalMesh *meshPtr =
            (i < authoredMeshes.size() && authoredMeshes[i].valid) ? &authoredMeshes[i] : nullptr;
        if (meshPtr == nullptr)
        {
            BuildEditorAuthoredDecalMesh(scene, decal, localMesh);
            meshPtr = &localMesh;
        }
        if (meshPtr->valid &&
            IsOverlayAabbVisibleInMarquee(cam, rect, meshPtr->boundsMin, meshPtr->boundsMax))
        {
            outIndices.push_back(int32_t(i));
        }
    }
}

void RenderHiddenCategoriesYaml(const EditorOverlayLevelState &state, std::string &out)
{
    std::string hiddenList;
    for (size_t c = 0; c < size_t(EditorOverlayCategory::Count); c++)
    {
        if (state.hiddenCategories[c])
        {
            if (!hiddenList.empty())
            {
                hiddenList += ", ";
            }
            hiddenList += EditorOverlayCategoryKey(static_cast<EditorOverlayCategory>(c));
        }
    }
    if (!hiddenList.empty())
    {
        out += "    hidden_categories: [" + hiddenList + "]\n";
    }
}

void RenderOverlayGroupsYaml(const EditorOverlayLevelState &state, std::string &out)
{
    if (state.groups.empty())
    {
        return;
    }
    out += "    groups:\n";
    for (const EditorOverlayGroup &grp : state.groups)
    {
        if (grp.name.empty())
        {
            continue;
        }
        out += "      - name: " + QuoteOverlayYamlString(grp.name) + "\n";
        if (!grp.enabled)
        {
            out += "        enabled: false\n";
        }
        if (!grp.allowEmissive)
        {
            out += "        emissive: false\n";
        }
        if (grp.hasColor)
        {
            out += "        color: " + FormatOverlayVec3(grp.color) + "\n";
        }
        if (std::fabs(grp.emissiveScale - 1.0f) >= 1.0e-4f)
        {
            out += "        emissive_scale: " + FormatOverlayFloat(grp.emissiveScale) + "\n";
        }
    }
}

void AppendOverlayOverrideIdentityYaml(const EditorOverlayInstanceOverride &ov, std::string &out)
{
    out += "      - key: " + QuoteOverlayYamlString(ov.key) + "\n";
    if (!ov.shaderName.empty())
    {
        out += "        shader: " + QuoteOverlayYamlString(ov.shaderName) + "\n";
    }
    if (ov.hasOrigin)
    {
        out += "        origin: " + FormatOverlayVec3(ov.origin) + "\n";
    }
    if (!ov.group.empty())
    {
        out += "        group: " + QuoteOverlayYamlString(ov.group) + "\n";
    }
    if (!ov.enabled)
    {
        out += "        enabled: false\n";
    }
    if (!ov.allowEmissive)
    {
        out += "        emissive: false\n";
    }
    if (ov.hasColor)
    {
        out += "        color: " + FormatOverlayVec3(ov.color) + "\n";
    }
}

void AppendOverlayOverrideAppearanceYaml(const EditorOverlayInstanceOverride &ov, std::string &out)
{
    if (std::fabs(ov.emissiveScale - 1.0f) >= 1.0e-4f)
    {
        out += "        emissive_scale: " + FormatOverlayFloat(ov.emissiveScale) + "\n";
    }
    if (ov.visibility != EditorOverlayVisibility::Inherit)
    {
        out += "        visibility: " +
               std::string(EditorOverlayVisibilityKey(ov.visibility)) + "\n";
    }
    if (ov.hasCategoryOverride)
    {
        out += "        category: " +
               std::string(EditorOverlayCategoryKey(ov.categoryOverride)) + "\n";
    }
    if (std::fabs(ov.opacity - 1.0f) >= 1.0e-4f)
    {
        out += "        opacity: " + FormatOverlayFloat(ov.opacity) + "\n";
    }
    if (ov.blendMode != EditorOverlayBlendMode::Inherit)
    {
        out += "        blend: " + std::string(EditorOverlayBlendModeKey(ov.blendMode)) + "\n";
    }
    if (std::fabs(ov.normalOffset) >= 1.0e-4f)
    {
        out += "        normal_offset: " + FormatOverlayFloat(ov.normalOffset) + "\n";
    }
    if (ov.promoteToTraced)
    {
        out += "        traced_pbr: true\n";
    }
}

void RenderOverlayOverridesYaml(const EditorOverlayLevelState &state, std::string &out)
{
    const bool anyOverride = std::any_of(state.overrides.begin(), state.overrides.end(),
                                         [](const EditorOverlayInstanceOverride &ov) {
                                             return !ov.IsIdentity();
                                         });
    if (!anyOverride)
    {
        return;
    }
    out += "    overrides:\n";
    for (const EditorOverlayInstanceOverride &ov : state.overrides)
    {
        if (ov.IsIdentity())
        {
            continue;
        }
        AppendOverlayOverrideIdentityYaml(ov, out);
        AppendOverlayOverrideAppearanceYaml(ov, out);
    }
}

void RenderAuthoredDecalsYaml(const EditorOverlayLevelState &state, std::string &out)
{
    if (state.authoredDecals.empty())
    {
        return;
    }
    out += "    authored:\n";
    for (const EditorAuthoredDecal &dec : state.authoredDecals)
    {
        out += "      - name: " + QuoteOverlayYamlString(dec.name) + "\n";
        out += "        texture: " + QuoteOverlayYamlString(dec.texture) + "\n";
        if (!dec.group.empty())
        {
            out += "        group: " + QuoteOverlayYamlString(dec.group) + "\n";
        }
        out += "        category: " + std::string(EditorOverlayCategoryKey(dec.category)) + "\n";
        out += "        origin: " + FormatOverlayVec3(dec.origin) + "\n";
        out += "        normal: " + FormatOverlayVec3(dec.normal) + "\n";
        out += "        tangent: " + FormatOverlayVec3(dec.tangent) + "\n";
        out += "        width: " + FormatOverlayFloat(dec.width) + "\n";
        out += "        height: " + FormatOverlayFloat(dec.height) + "\n";
        out += "        depth: " + FormatOverlayFloat(dec.depth) + "\n";
        if (std::fabs(dec.rotationDeg) >= 1.0e-4f)
        {
            out += "        rotation: " + FormatOverlayFloat(dec.rotationDeg) + "\n";
        }
        if (std::fabs(dec.opacity - 1.0f) >= 1.0e-4f)
        {
            out += "        opacity: " + FormatOverlayFloat(dec.opacity) + "\n";
        }
        out += "        blend: " + std::string(EditorOverlayBlendModeKey(dec.blendMode)) + "\n";
        if (std::fabs(dec.normalOffset - 0.35f) >= 1.0e-4f)
        {
            out += "        normal_offset: " + FormatOverlayFloat(dec.normalOffset) + "\n";
        }
        if (dec.promoteToTraced)
        {
            out += "        traced_pbr: true\n";
        }
        if (!dec.clipToSurface)
        {
            out += "        clip_to_surface: false\n";
        }
        if (dec.twoSided)
        {
            out += "        two_sided: true\n";
        }
        if (!dec.enabled)
        {
            out += "        enabled: false\n";
        }
        if (!dec.allowEmissive)
        {
            out += "        emissive: false\n";
        }
        if (dec.hasColor)
        {
            out += "        color: " + FormatOverlayVec3(dec.color) + "\n";
        }
        if (std::fabs(dec.emissiveScale - 1.0f) >= 1.0e-4f)
        {
            out += "        emissive_scale: " + FormatOverlayFloat(dec.emissiveScale) + "\n";
        }
    }
}

} // namespace

void BuildEditorAuthoredDecalMesh(const EditorScene &scene, const EditorAuthoredDecal &decal,
                                  EditorAuthoredDecalMesh &outMesh)
{
    outMesh = {};
    DecalBasisVectors basis;
    BuildEditorAuthoredDecalBasis(decal.normal, decal.tangent, decal.rotationDeg, basis.u, basis.v,
                                  basis.n);
    basis.halfW = std::max(0.5f, decal.width * 0.5f);
    basis.halfH = std::max(0.5f, decal.height * 0.5f);
    basis.depth = std::max(0.5f, decal.depth);

    ClipWorldSurfacesIntoDecal(scene, decal, basis, outMesh);

    if (outMesh.vertices.empty() || outMesh.indices.empty())
    {
        outMesh.vertices.clear();
        outMesh.indices.clear();
        AppendFallbackDecalQuad(scene, decal, basis, outMesh);
    }

    FinalizeDecalMeshBounds(outMesh, decal.twoSided);
}

EditorOverlayPickResult PickEditorOverlayInstance(
    const EditorScene &scene, const EditorOverlayLevelState &state,
    const std::vector<EditorAuthoredDecalMesh> &authoredMeshes, const float origin[3],
    const float direction[3], const EditorOverlayPickOptions &options)
{
    EditorOverlayPickResult best;
    PickMapOverlayInstances(scene, state, origin, direction, options, best);
    PickAuthoredDecalInstances(scene, state, authoredMeshes, origin, direction, options, best);
    if (best.hit)
    {
        for (int axis = 0; axis < 3; axis++)
        {
            best.point[axis] = origin[axis] + direction[axis] * best.distance;
        }
    }
    return best;
}

EditorOverlayMarqueeResult SelectVisibleOverlaysInMarquee(
    const LightProjectionCamera &cam, const EditorScene &scene,
    const EditorOverlayLevelState &state,
    const std::vector<EditorAuthoredDecalMesh> &authoredMeshes,
    const EditorOverlayMarqueeQuery &query)
{
    EditorOverlayMarqueeResult result;
    const MarqueeRect rect =
        NormalizeMarqueeRect(query.startX, query.startY, query.endX, query.endY);
    CollectMarqueeMapOverlays(cam, rect, scene, state, query, result.mapIndices);
    CollectMarqueeAuthoredDecals(cam, rect, scene, state, authoredMeshes, query,
                                 result.authoredIndices);
    if (query.additive)
    {
        result.mapIndices = MergeSortedUniqueIndices(query.existingMap, result.mapIndices);
        result.authoredIndices =
            MergeSortedUniqueIndices(query.existingAuthored, result.authoredIndices);
    }
    return result;
}

void ReadEditorLevelOverlaysYaml(std::string_view yamlText, const std::string &levelKey,
                                 EditorOverlayLevelState &outState, bool &outHasBlock)
{
    outState = {};
    outHasBlock = false;
    const std::vector<std::string_view> lines = SplitOverlayLinesKeepEnd(yamlText);
    size_t head = 0;
    size_t end = 0;
    if (!FindOverlayLevelRange(lines, levelKey, head, end))
    {
        return;
    }

    bool active = false;
    OverlayParseSection section = OverlayParseSection::None;
    for (size_t i = head; i < end; i++)
    {
        const std::string_view raw = StripOverlayLineEnd(lines[i]);
        if (!IsMeaningfulOverlayLine(raw))
        {
            continue;
        }
        if (LeadingOverlaySpaces(raw) <= 2u)
        {
            const std::string trimmed = TrimOverlayAscii(raw);
            const size_t colon = trimmed.find(':');
            const std::string key =
                (colon == std::string::npos)
                    ? std::string()
                    : LowercaseAscii(TrimOverlayAscii(std::string_view(trimmed).substr(0, colon)));
            active = (key == "overlays");
            section = OverlayParseSection::None;
            if (active)
            {
                outHasBlock = true;
                const std::string inlineVal =
                    TrimOverlayAscii(std::string_view(trimmed).substr(colon + 1u));
                if (inlineVal == "{}" || inlineVal == "[]")
                {
                    active = false;
                }
            }
            continue;
        }
        if (active)
        {
            ParseOverlaySubBlockLine(raw, section, outState);
        }
    }
}

std::string RenderEditorLevelOverlaysYaml(const EditorOverlayLevelState &state)
{
    if (state.IsEmpty())
    {
        return {};
    }

    std::string out = "  overlays:\n";
    RenderHiddenCategoriesYaml(state, out);
    RenderOverlayGroupsYaml(state, out);
    RenderOverlayOverridesYaml(state, out);
    RenderAuthoredDecalsYaml(state, out);
    return out;
}

void MergeEditorLevelOverlaysYaml(std::string &ioYamlText, const std::string &levelKey,
                                  const EditorOverlayLevelState &state)
{
    const std::string rendered = RenderEditorLevelOverlaysYaml(state);
    const std::vector<std::string_view> lines = SplitOverlayLinesKeepEnd(ioYamlText);
    size_t head = 0;
    size_t end = 0;
    if (!FindOverlayLevelRange(lines, levelKey, head, end))
    {
        if (!rendered.empty())
        {
            AppendOverlayTextWithNewline(ioYamlText, levelKey + ":\n" + rendered);
        }
        return;
    }

    std::string merged;
    merged.reserve(ioYamlText.size() + rendered.size() + 32u);
    const bool hadBlock = MergeOverlayLinesInRange(lines, head, end, rendered, merged);
    if (hadBlock || !rendered.empty())
    {
        ioYamlText = std::move(merged);
    }
}
