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

#include "EditorMaterial.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>

#include "Scene.h"

namespace
{

// One of the scene's images, addressed the way a bake reads it: the source pixel that maps onto
// a pixel of the baked set. The source is not necessarily the size of the albedo, so a sampling
// step repeats it, matching the repeat address mode the material sampler uses.
struct SourceImage
{
    const uint8_t *rgba = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;

    bool Valid() const
    {
        return rgba != nullptr && width > 0 && height > 0;
    }

    const uint8_t *At(uint32_t x, uint32_t y, uint32_t widthTo, uint32_t heightTo) const
    {
        const uint32_t sourceX = uint32_t(uint64_t(x) * width / widthTo) % width;
        const uint32_t sourceY = uint32_t(uint64_t(y) * height / heightTo) % height;
        return rgba + (size_t(sourceY) * width + sourceX) * 4;
    }
};

uint32_t WrapSourceCoord(int32_t coord, uint32_t limit)
{
    const int32_t m = coord % int32_t(limit);
    return uint32_t(m < 0 ? (m + int32_t(limit)) : m);
}

void SampleSourceBilinear(const SourceImage &img, uint32_t x, uint32_t y, uint32_t widthTo,
                          uint32_t heightTo, uint8_t outRgba[4])
{
    if (img.width == widthTo && img.height == heightTo)
    {
        std::copy_n(img.rgba + (size_t(y) * img.width + x) * 4u, 4, outRgba);
        return;
    }

    const float u = ((float(x) + 0.5f) / float(widthTo)) * float(img.width) - 0.5f;
    const float v = ((float(y) + 0.5f) / float(heightTo)) * float(img.height) - 0.5f;
    const int32_t x0 = int32_t(std::floor(u));
    const int32_t y0 = int32_t(std::floor(v));
    const float fx = u - float(x0);
    const float fy = v - float(y0);
    const uint32_t wx0 = WrapSourceCoord(x0, img.width);
    const uint32_t wx1 = WrapSourceCoord(x0 + 1, img.width);
    const uint32_t wy0 = WrapSourceCoord(y0, img.height);
    const uint32_t wy1 = WrapSourceCoord(y0 + 1, img.height);
    const uint8_t *p00 = img.rgba + (size_t(wy0) * img.width + wx0) * 4u;
    const uint8_t *p10 = img.rgba + (size_t(wy0) * img.width + wx1) * 4u;
    const uint8_t *p01 = img.rgba + (size_t(wy1) * img.width + wx0) * 4u;
    const uint8_t *p11 = img.rgba + (size_t(wy1) * img.width + wx1) * 4u;
    for (int c = 0; c < 4; c++)
    {
        const float top = float(p00[c]) + (float(p10[c]) - float(p00[c])) * fx;
        const float bot = float(p01[c]) + (float(p11[c]) - float(p01[c])) * fx;
        outRgba[c] = uint8_t(std::clamp(std::lround(top + (bot - top) * fy), 0l, 255l));
    }
}

float Lanczos2Weight(float x)
{
    const float ax = std::fabs(x);
    if (ax < 1.0e-5f)
    {
        return 1.0f;
    }
    if (ax >= 2.0f)
    {
        return 0.0f;
    }
    constexpr float kPi = 3.14159265358979323846f;
    const float px = kPi * ax;
    return (std::sin(px) / px) * (std::sin(0.5f * px) / (0.5f * px));
}

void SampleSourceLanczos2(const SourceImage &img, uint32_t x, uint32_t y, uint32_t widthTo,
                          uint32_t heightTo, uint8_t outRgba[4])
{
    if (img.width == widthTo && img.height == heightTo)
    {
        std::copy_n(img.rgba + (size_t(y) * img.width + x) * 4u, 4, outRgba);
        return;
    }

    const float u = ((float(x) + 0.5f) / float(widthTo)) * float(img.width) - 0.5f;
    const float v = ((float(y) + 0.5f) / float(heightTo)) * float(img.height) - 0.5f;
    const int32_t cx = int32_t(std::floor(u));
    const int32_t cy = int32_t(std::floor(v));
    const float fx = u - float(cx);
    const float fy = v - float(cy);

    float wx[4];
    float wy[4];
    for (int i = 0; i < 4; i++)
    {
        const float d = float(i - 1);
        wx[i] = Lanczos2Weight(fx - d);
        wy[i] = Lanczos2Weight(fy - d);
    }

    float accum[4] = {};
    float wSum = 0.0f;
    for (int iy = 0; iy < 4; iy++)
    {
        const uint32_t sy = WrapSourceCoord(cy + iy - 1, img.height);
        const size_t row = size_t(sy) * img.width;
        for (int ix = 0; ix < 4; ix++)
        {
            const float w = std::max(0.0f, wx[ix] * wy[iy]);
            const uint32_t sx = WrapSourceCoord(cx + ix - 1, img.width);
            const uint8_t *px = img.rgba + (row + sx) * 4u;
            for (int c = 0; c < 4; c++)
            {
                accum[c] += float(px[c]) * w;
            }
            wSum += w;
        }
    }
    const float inv = (wSum > 1.0e-6f) ? (1.0f / wSum) : 1.0f;
    for (int c = 0; c < 4; c++)
    {
        outRgba[c] = uint8_t(std::clamp(std::lround(accum[c] * inv), 0l, 255l));
    }
}

SourceImage SourceOf(const EditorScene &scene, int32_t index)
{
    if (index < 0 || size_t(index) >= scene.textures.size())
    {
        return SourceImage{};
    }

    const EditorTexture &texture = scene.textures[size_t(index)];

    if (size_t(texture.width) * size_t(texture.height) * 4 != texture.rgba.size())
    {
        return SourceImage{};
    }

    return SourceImage{ texture.rgba.data(), texture.width, texture.height };
}

const uint8_t kWhite[4] = { 255, 255, 255, 255 };
const uint8_t kFlatNormal[4] = { 128, 128, 255, 255 };

const EditorTexture *TextureAt(const EditorScene &scene, int32_t index)
{
    if (index < 0 || size_t(index) >= scene.textures.size())
    {
        return nullptr;
    }

    return &scene.textures[size_t(index)];
}

bool HasFullbright(const EditorTexture *texture)
{
    return texture != nullptr && !texture->fullbright.empty();
}

bool HasEmbeddedPbrMasks(const EditorTexture *texture)
{
    return texture != nullptr && texture->defaultGlossTexture.empty() &&
           (!texture->roughnessMask.empty() || !texture->metallicMask.empty());
}

bool HasEnabledEmbeddedPbrMasks(const EditorTexture *texture, uint32_t disabledStagesMask)
{
    if (!HasEmbeddedPbrMasks(texture) || texture->width == 0 || texture->height == 0)
    {
        return false;
    }
    if (texture->isMetallicEnv)
    {
        bool foundEnvStage = false;
        bool anyEnvEnabled = false;
        for (size_t i = 0; i < texture->shaderStages.size(); i++)
        {
            if (!texture->shaderStages[i].isEnvironment)
            {
                continue;
            }
            foundEnvStage = true;
            if (i >= 32u || ((disabledStagesMask >> uint32_t(i)) & 1u) == 0u)
            {
                anyEnvEnabled = true;
                break;
            }
        }
        if (foundEnvStage && !anyEnvEnabled)
        {
            return false;
        }
    }
    return true;
}

bool HasActiveFullbright(const EditorTexture *texture)
{
    return texture != nullptr && !texture->fullbright.empty() &&
           texture->defaultEmissiveTexture.empty();
}

bool HasScalarFullbrightOverrides(const EditorMaterialParams &params)
{
    const bool glossOverrideActive =
        params.glossEnabled && (params.roughnessOverride >= 0.0f || params.metalnessFactor > 0.0f);
    return !params.enabled || glossOverrideActive || params.emissiveFactor != 1.0f ||
           params.mirror || params.baseFactor != 1.0f;
}

bool NeedsFullbrightBake(const EditorTexture *texture, const EditorMaterialParams &params)
{
    const bool hasFullbright = HasFullbright(texture);
    const bool hasPbrMasks = HasEmbeddedPbrMasks(texture);
    if (!hasFullbright && !hasPbrMasks)
    {
        return false;
    }

    if (hasPbrMasks && !HasEnabledEmbeddedPbrMasks(texture, params.disabledStagesMask))
    {
        return true;
    }

    if (hasFullbright && !params.emissiveEnabled)
    {
        return true;
    }

    if (hasPbrMasks && IsEditorUniformFullTextureEmissive(params, texture))
    {
        return true;
    }

    if (texture != nullptr && !texture->defaultEmissiveTexture.empty() &&
        params.emissiveTexture.empty())
    {
        return true;
    }

    return HasScalarFullbrightOverrides(params);
}

// The falloff of a colour block's threshold mask, gl_texmgr.c RT_COLOR_EMISSIVE_FALLOFF.
constexpr float kColorEmissiveFalloff = 2.0f;

constexpr int kMaxFeatherRadius = kEditorMaskFeatherMax;
constexpr float kGlossColorFeatherCap = 16.0f;
constexpr float kFeatherSigmaPerPixel = 0.6f;
constexpr float kFeatherMinSigma = 0.15f;
constexpr float kFeatherMaxPeakGain = 1.5f;

std::array<float, kMaxFeatherRadius + 1> BuildFeatherKernel(int radius, float sigma)
{
    std::array<float, kMaxFeatherRadius + 1> weights{};
    const float invTwoSigma2 = 0.5f / (sigma * sigma);
    weights[0] = 1.0f;
    float weightSum = 1.0f;

    for (int d = 1; d <= radius; d++)
    {
        const float dist = float(d);
        const float w = std::exp(-dist * dist * invTwoSigma2);
        weights[size_t(d)] = w;
        weightSum += 2.0f * w;
    }

    for (int d = 0; d <= radius; d++)
    {
        weights[size_t(d)] /= weightSum;
    }

    return weights;
}

void FeatherMaskHorizontal(const std::vector<float> &src, uint32_t width, uint32_t height,
                           int radius, const std::array<float, kMaxFeatherRadius + 1> &kernel,
                           std::vector<float> &dst)
{
    const int w = int(width);
    const int h = int(height);
    const size_t pad = size_t(radius);
    const float centerWeight = kernel[0];
    std::vector<float> padded(size_t(w) + pad * 2u, 0.0f);

    for (int y = 0; y < h; y++)
    {
        const float *srcRow = src.data() + size_t(y) * size_t(width);
        float *dstRow = dst.data() + size_t(y) * size_t(width);
        std::fill_n(padded.data(), pad, srcRow[0]);
        std::copy_n(srcRow, size_t(w), padded.data() + pad);
        std::fill_n(padded.data() + pad + size_t(w), pad, srcRow[w - 1]);

        const float *center = padded.data() + pad;
        for (int x = 0; x < w; x++)
        {
            dstRow[x] = center[x] * centerWeight;
        }
        for (int d = 1; d <= radius; d++)
        {
            const float wd = kernel[size_t(d)];
            const float *left = center - d;
            const float *right = center + d;
            for (int x = 0; x < w; x++)
            {
                dstRow[x] += (left[x] + right[x]) * wd;
            }
        }
    }
}

void FeatherMaskVertical(const std::vector<float> &src, uint32_t width, uint32_t height, int radius,
                         const std::array<float, kMaxFeatherRadius + 1> &kernel,
                         std::vector<float> &dst)
{
    const int w = int(width);
    const int h = int(height);
    const size_t rowStride = size_t(width);
    const float centerWeight = kernel[0];

    for (int y = 0; y < h; y++)
    {
        const float *srcRow = src.data() + size_t(y) * rowStride;
        float *dstRow = dst.data() + size_t(y) * rowStride;
        for (int x = 0; x < w; x++)
        {
            dstRow[x] = srcRow[x] * centerWeight;
        }
        for (int d = 1; d <= radius; d++)
        {
            const float wd = kernel[size_t(d)];
            const float *top = src.data() + size_t(std::max(0, y - d)) * rowStride;
            const float *bot = src.data() + size_t(std::min(h - 1, y + d)) * rowStride;
            for (int x = 0; x < w; x++)
            {
                dstRow[x] += (top[x] + bot[x]) * wd;
            }
        }
    }
}

float PeakMaskValue(const std::vector<float> &mask)
{
    float peak = 0.0f;
    for (float value : mask)
    {
        peak = std::max(peak, value);
    }
    return peak;
}

// Softens a scalar mask with a separable Gaussian clamped to the exact requested pixel radius,
// avoiding outward box dilation bleed on thin features while preserving peak highlights.
void FeatherMask(std::vector<float> &mask, uint32_t width, uint32_t height, float feather,
                 float maxScale)
{
    if (!std::isfinite(feather) || feather <= 1e-4f || width == 0 || height == 0 ||
        mask.size() != size_t(width) * size_t(height))
    {
        return;
    }

    const float peakBefore = PeakMaskValue(mask);
    if (peakBefore <= 1e-6f)
    {
        return;
    }

    const float clampedFeather = std::clamp(feather, 0.0f, float(kMaxFeatherRadius));
    const int radius = std::clamp(int(std::ceil(clampedFeather)), 1, kMaxFeatherRadius);
    const float sigma = std::max(kFeatherMinSigma, kFeatherSigmaPerPixel * clampedFeather);
    const std::array<float, kMaxFeatherRadius + 1> kernel = BuildFeatherKernel(radius, sigma);

    std::vector<float> tmp(mask.size(), 0.0f);
    FeatherMaskHorizontal(mask, width, height, radius, kernel, tmp);
    FeatherMaskVertical(tmp, width, height, radius, kernel, mask);

    const float peakAfter = PeakMaskValue(mask);
    if (peakAfter > 1e-5f && peakAfter < peakBefore)
    {
        const float gain = std::min(kFeatherMaxPeakGain, peakBefore / peakAfter);
        const float ceiling = std::max(0.0f, maxScale);
        for (float &value : mask)
        {
            value = std::clamp(value * gain, 0.0f, ceiling);
        }
    }
}

// Whether a uv point falls inside a block's polygon, by the even-odd rule the synthesis uses.
bool InsidePolygon(const std::vector<float> &polyUv, float u, float v)
{
    const size_t count = polyUv.size() / 2;
    bool inside = false;

    for (size_t p = 0, q = count - 1; p < count; q = p++)
    {
        const float pu = polyUv[p * 2 + 0];
        const float pv = polyUv[p * 2 + 1];
        const float qu = polyUv[q * 2 + 0];
        const float qv = polyUv[q * 2 + 1];

        if (((pv > v) != (qv > v)) && (u < (qu - pu) * (v - pv) / (qv - pv) + pu))
        {
            inside = !inside;
        }
    }

    return inside;
}

float SampleBrushMaskBilinear(const EditorMaskEvalSpec &spec, uint32_t x, uint32_t y,
                              uint32_t width, uint32_t height)
{
    const uint8_t *brush = spec.brushMask->data();
    const float sx = std::clamp(
        ((float(x) + 0.5f) / float(width)) * float(spec.brushWidth) - 0.5f, 0.0f,
        float(spec.brushWidth - 1));
    const float sy = std::clamp(
        ((float(y) + 0.5f) / float(height)) * float(spec.brushHeight) - 0.5f, 0.0f,
        float(spec.brushHeight - 1));
    const int x0 = int(std::floor(sx));
    const int y0 = int(std::floor(sy));
    const int x1 = std::min(x0 + 1, int(spec.brushWidth) - 1);
    const int y1 = std::min(y0 + 1, int(spec.brushHeight) - 1);
    const float fx = sx - float(x0);
    const float fy = sy - float(y0);

    const auto at = [&](int bx, int by) {
        return float(brush[size_t(by) * spec.brushWidth + size_t(bx)]) / 255.0f;
    };
    const float top = at(x0, y0) + (at(x1, y0) - at(x0, y0)) * fx;
    const float bot = at(x0, y1) + (at(x1, y1) - at(x0, y1)) * fx;
    return top + (bot - top) * fy;
}

void EvaluateBrushMask(const EditorMaskEvalSpec &spec, uint32_t width, uint32_t height,
                       std::vector<float> &outMask)
{
    if (spec.brushWidth == width && spec.brushHeight == height)
    {
        const uint8_t *brush = spec.brushMask->data();
        const size_t pixels = size_t(width) * size_t(height);
        for (size_t i = 0; i < pixels; i++)
        {
            outMask[i] = (float(brush[i]) / 255.0f) * spec.scale;
        }
        return;
    }

    for (uint32_t y = 0; y < height; y++)
    {
        for (uint32_t x = 0; x < width; x++)
        {
            outMask[size_t(y) * width + x] =
                SampleBrushMaskBilinear(spec, x, y, width, height) * spec.scale;
        }
    }
}

void EvaluatePolygonMask(const std::vector<float> &polyUv, float scale, uint32_t width,
                         uint32_t height, std::vector<float> &outMask)
{
    for (uint32_t y = 0; y < height; y++)
    {
        const float v = (float(y) + 0.5f) / float(height);
        for (uint32_t x = 0; x < width; x++)
        {
            const float u = (float(x) + 0.5f) / float(width);
            if (InsidePolygon(polyUv, u, v))
            {
                outMask[size_t(y) * width + x] = scale;
            }
        }
    }
}

float EvaluateColorMaskValue(const EditorMaskEvalSpec &spec, float d2)
{
    if (spec.isGloss)
    {
        const float feather = std::isfinite(spec.feather)
                                  ? std::clamp(spec.feather, 0.0f, kGlossColorFeatherCap)
                                  : 0.0f;
        const float dnorm = std::sqrt(d2 / 3.0f) / std::max(spec.threshold, 1e-4f);
        const float innerEnd = std::max(0.15f, 0.72f - 0.03f * feather);
        const float outerEnd = 1.0f + 0.06f * feather;
        if (dnorm <= innerEnd)
        {
            return spec.scale;
        }
        if (dnorm < outerEnd)
        {
            const float t = (dnorm - innerEnd) / std::max(1e-4f, outerEnd - innerEnd);
            const float w = 1.0f - t * t * (3.0f - 2.0f * t);
            return w * spec.scale;
        }
        return 0.0f;
    }

    const float threshold = std::max(0.0f, spec.threshold);
    if (d2 <= 3.0f * threshold * threshold)
    {
        const float dnorm = threshold > 0.0f ? std::sqrt(d2 / 3.0f) / threshold : 0.0f;
        const float tail = std::exp(-kColorEmissiveFalloff);
        const float value = (std::exp(-kColorEmissiveFalloff * dnorm) - tail) / (1.0f - tail);
        return value * spec.scale;
    }
    return 0.0f;
}

void EvaluateColorMask(const EditorMaskEvalSpec &spec, const uint8_t *rgba, uint32_t width,
                       uint32_t height, std::vector<float> &outMask, std::vector<float> *outDist)
{
    const size_t pixels = size_t(width) * size_t(height);
    for (size_t index = 0; index < pixels; index++)
    {
        const uint8_t *src = rgba + index * 4;
        const float dr = float(src[0]) / 255.0f - spec.color[0];
        const float dg = float(src[1]) / 255.0f - spec.color[1];
        const float db = float(src[2]) / 255.0f - spec.color[2];
        const float d2 = dr * dr + dg * dg + db * db;
        if (outDist != nullptr)
        {
            (*outDist)[index] = d2;
        }
        outMask[index] = EvaluateColorMaskValue(spec, d2);
    }
}

uint64_t HashBrushBytes(const std::vector<uint8_t> &bytes)
{
    uint64_t hash = 14695981039346656037ull;
    for (uint8_t b : bytes)
    {
        hash ^= uint64_t(b);
        hash *= 1099511628211ull;
    }
    return hash;
}

template <typename Block>
void AppendSerializedBlockGeometry(const Block &block, std::string &text)
{
    char buffer[64];

    if (IsBrushBlock(block))
    {
        std::snprintf(buffer, sizeof(buffer), "brush %ux%u #%016llx", block.brushWidth,
                      block.brushHeight,
                      static_cast<unsigned long long>(HashBrushBytes(block.brushMask)));
        text += buffer;
        return;
    }

    if (IsPolygonBlock(block))
    {
        const size_t points = block.polyUv.size() / 2;
        text += "poly";
        for (size_t p = 0; p < points * 2; p++)
        {
            std::snprintf(buffer, sizeof(buffer), ",%.6g", double(block.polyUv[p]));
            text += buffer;
        }
        return;
    }

    std::snprintf(buffer, sizeof(buffer), "color %02x%02x%02x",
                  int(std::lround(std::clamp(block.color[0], 0.0f, 1.0f) * 255.0f)) & 0xff,
                  int(std::lround(std::clamp(block.color[1], 0.0f, 1.0f) * 255.0f)) & 0xff,
                  int(std::lround(std::clamp(block.color[2], 0.0f, 1.0f) * 255.0f)) & 0xff);
    text += buffer;
}

// Builds the emission and blend masks of a material's colour blocks: each block selects what it
// covers, feathers its own mask, and every pixel goes to the block whose colour is nearest among
// those that match. `emission` receives the scaled mask and `blend` the byte that travels in the
// alpha of the packed set.
void BuildColorEmissive(const EditorMaterialParams &params, const SourceImage &albedo,
                        std::vector<float> &emission, std::vector<uint8_t> &blend)
{
    const size_t pixels = size_t(albedo.width) * size_t(albedo.height);
    const uint8_t materialBlendCode =
        params.lumaBlend < 0 ? 0 : uint8_t(std::min<int32_t>(params.lumaBlend, 5) + 1);

    std::vector<float> distance(pixels, 0.0f);
    emission.assign(pixels, 0.0f);
    blend.assign(pixels, materialBlendCode);

    for (const EditorEmissiveBlock &block : params.emissiveBlocks)
    {
        const uint8_t blockCode =
            block.blend < 0 ? 0 : uint8_t(std::min<int32_t>(block.blend, 5) + 1);

        std::vector<float> mask;
        std::vector<float> dist;
        const EditorMaskEvalSpec spec{ block.color,      block.threshold,  block.feather,
                                       block.factor,     &block.polyUv,    &block.brushMask,
                                       block.brushWidth, block.brushHeight, false };
        ComputeEditorMask(spec, albedo.rgba, albedo.width, albedo.height, mask, &dist);

        for (size_t index = 0; index < pixels; index++)
        {
            if (!(mask[index] > 0.0f))
            {
                continue;
            }

            if (emission[index] > 0.0f &&
                (dist[index] > distance[index] ||
                 (dist[index] == distance[index] && !(mask[index] > emission[index]))))
            {
                continue;
            }

            emission[index] = mask[index];
            blend[index] = blockCode;
            distance[index] = dist[index];
        }
    }
}

struct ColorGlossBuffers
{
    std::vector<float> weight;
    std::vector<float> roughness;
    std::vector<float> metalness;
};

void BuildColorGloss(const EditorMaterialParams &params, const SourceImage &albedo,
                     ColorGlossBuffers &out)
{
    const size_t pixels = size_t(albedo.width) * size_t(albedo.height);
    std::vector<float> weightSum(pixels, 0.0f);
    std::vector<float> roughnessAcc(pixels, 0.0f);
    std::vector<float> metalnessAcc(pixels, 0.0f);
    std::vector<float> maxWeight(pixels, 0.0f);

    for (const EditorGlossBlock &block : params.glossBlocks)
    {
        std::vector<float> mask;
        const EditorMaskEvalSpec spec{ block.color,      block.threshold,  block.feather,
                                       1.0f,             &block.polyUv,    &block.brushMask,
                                       block.brushWidth, block.brushHeight, true };
        ComputeEditorMask(spec, albedo.rgba, albedo.width, albedo.height, mask, nullptr);

        const float blkRough = std::clamp(block.roughness, 0.0f, 1.0f);
        const float blkMetal = std::clamp(block.metalness, 0.0f, 1.0f);

        for (size_t index = 0; index < pixels; index++)
        {
            const float w = std::clamp(mask[index], 0.0f, 1.0f);
            if (!(w > 0.0f))
            {
                continue;
            }

            weightSum[index] += w;
            roughnessAcc[index] += w * blkRough;
            metalnessAcc[index] += w * blkMetal;
            maxWeight[index] = std::max(maxWeight[index], w);
        }
    }

    out.weight.assign(pixels, 0.0f);
    out.roughness.assign(pixels, 0.0f);
    out.metalness.assign(pixels, 0.0f);

    for (size_t index = 0; index < pixels; index++)
    {
        if (weightSum[index] > 1e-6f)
        {
            out.weight[index] = std::clamp(maxWeight[index], 0.0f, 1.0f);
            out.roughness[index] = roughnessAcc[index] / weightSum[index];
            out.metalness[index] = metalnessAcc[index] / weightSum[index];
        }
    }
}

// The blocks as one comparable string, so two materials that differ anywhere in their colour
// blocks are different bakes.
std::string EmissiveMaskOf(const std::vector<EditorEmissiveBlock> &blocks)
{
    std::string text;
    char buffer[160];

    for (const EditorEmissiveBlock &block : blocks)
    {
        AppendSerializedBlockGeometry(block, text);
        std::snprintf(buffer, sizeof(buffer), " t%.6g f%.6g x%.6g b%d;", double(block.threshold),
                      double(block.feather), double(block.factor), block.blend);
        text += buffer;
    }

    return text;
}

std::string GlossMaskOf(const std::vector<EditorGlossBlock> &blocks)
{
    std::string text;
    char buffer[160];

    for (const EditorGlossBlock &block : blocks)
    {
        AppendSerializedBlockGeometry(block, text);
        std::snprintf(buffer, sizeof(buffer), " t%.6g f%.6g r%.6g m%.6g;",
                      double(block.threshold), double(block.feather), double(block.roughness),
                      double(block.metalness));
        text += buffer;
    }

    return text;
}

template <typename Block>
void EvaluateFactorBlocksMask(const std::vector<Block> &blocks, const SourceImage &albedo,
                              std::vector<float> &combined)
{
    if (!albedo.Valid())
    {
        return;
    }

    const size_t pixels = size_t(albedo.width) * size_t(albedo.height);
    std::vector<float> mask;

    for (const Block &block : blocks)
    {
        const EditorMaskEvalSpec spec{ block.color,      block.threshold,  block.feather,
                                       block.factor,     &block.polyUv,    &block.brushMask,
                                       block.brushWidth, block.brushHeight, false };
        ComputeEditorMask(spec, albedo.rgba, albedo.width, albedo.height, mask, nullptr);

        for (size_t index = 0; index < pixels; index++)
        {
            combined[index] = std::max(combined[index], mask[index]);
        }
    }
}

template <typename Block>
std::string SerializeFactorBlocks(const std::vector<Block> &blocks)
{
    std::string text;
    char buffer[160];

    for (const Block &block : blocks)
    {
        AppendSerializedBlockGeometry(block, text);
        std::snprintf(buffer, sizeof(buffer), " t%.6g f%.6g x%.6g;", double(block.threshold),
                      double(block.feather), double(block.factor));
        text += buffer;
    }

    return text;
}

struct FactorMaskInputs
{
    uint32_t width = 0;
    uint32_t height = 0;
    const uint8_t *albedoRgba = nullptr;
    const uint8_t *texRgba = nullptr;
    uint32_t texWidth = 0;
    uint32_t texHeight = 0;
    float scale = 1.0f;
};

template <typename Block>
std::vector<uint8_t> BuildFactorMaskBytes(const std::vector<Block> &blocks,
                                          const FactorMaskInputs &inputs)
{
    const size_t pixels = size_t(inputs.width) * size_t(inputs.height);
    if (inputs.width == 0 || inputs.height == 0 || pixels == 0)
    {
        return {};
    }

    const float clampedScale =
        std::isfinite(inputs.scale) ? std::clamp(inputs.scale, 0.0f, 1.0f) : 0.0f;
    const SourceImage texImage{ inputs.texRgba, inputs.texWidth, inputs.texHeight };
    const SourceImage albedoImage{ inputs.albedoRgba, inputs.width, inputs.height };
    if (blocks.empty() && !texImage.Valid())
    {
        return std::vector<uint8_t>(
            pixels, uint8_t(std::clamp(clampedScale * 255.0f + 0.5f, 0.0f, 255.0f)));
    }

    std::vector<float> combined(pixels, 0.0f);
    if (texImage.Valid())
    {
        for (uint32_t y = 0; y < inputs.height; y++)
        {
            for (uint32_t x = 0; x < inputs.width; x++)
            {
                const uint8_t *tex = texImage.At(x, y, inputs.width, inputs.height);
                const float lum =
                    (0.2126f * tex[0] + 0.7152f * tex[1] + 0.0722f * tex[2]) / 255.0f;
                combined[size_t(y) * inputs.width + x] = lum;
            }
        }
    }

    if (!blocks.empty())
    {
        EvaluateFactorBlocksMask(blocks, albedoImage, combined);
    }

    std::vector<uint8_t> out(pixels);
    for (size_t i = 0; i < pixels; i++)
    {
        out[i] = uint8_t(std::clamp(combined[i] * clampedScale * 255.0f + 0.5f, 0.0f, 255.0f));
    }

    return out;
}

struct BakeEmissionInputs
{
    const SourceImage &emissive;
    const EditorTexture *albedoTexture = nullptr;
    const std::vector<float> &colorEmission;
    const std::vector<uint8_t> &colorBlend;
    const std::vector<SourceImage> *upperCoverImages = nullptr;
    const std::vector<bool> *upperCoverInvertedAlpha = nullptr;
    uint32_t targetWidth = 0;
    uint32_t targetHeight = 0;
    uint32_t maskWidth = 0;
    uint32_t maskHeight = 0;
    float emissiveFactor = 1.0f;
    uint8_t blendCode = 0;
    bool uniformEmissive = false;
    bool uniformScaleByFactor = false;
    bool fullbrightUnscaled = false;
};

float ApplyUpperCoverTransmittance(const BakeEmissionInputs &inputs, uint32_t x, uint32_t y,
                                   float emission)
{
    if (!(emission > 0.0f) || inputs.upperCoverImages == nullptr ||
        inputs.upperCoverInvertedAlpha == nullptr)
    {
        return emission;
    }

    const size_t count =
        std::min(inputs.upperCoverImages->size(), inputs.upperCoverInvertedAlpha->size());
    for (size_t i = 0; i < count && emission > 0.0f; i++)
    {
        uint8_t covPx[4] = {};
        SampleSourceBilinear((*inputs.upperCoverImages)[i], x, y, inputs.targetWidth,
                             inputs.targetHeight, covPx);
        const float a = float(covPx[3]) / 255.0f;
        const float t = (*inputs.upperCoverInvertedAlpha)[i] ? a : (1.0f - a);
        emission *= std::clamp(t, 0.0f, 1.0f);
    }
    return emission;
}

float ComputeUniformBakeEmissionValue(const BakeEmissionInputs &inputs)
{
    if (!(inputs.emissiveFactor > 0.0f))
    {
        return 0.0f;
    }
    return inputs.uniformScaleByFactor ? std::min(1.0f, inputs.emissiveFactor) : 1.0f;
}

float SampleAlbedosFullbrightEmission(const BakeEmissionInputs &inputs, uint32_t x, uint32_t y)
{
    const EditorTexture *tex = inputs.albedoTexture;
    if (tex == nullptr || !tex->defaultEmissiveTexture.empty() || tex->fullbright.empty() ||
        tex->width == 0 || tex->height == 0)
    {
        return 0.0f;
    }
    const uint32_t fx = uint32_t(uint64_t(x) * tex->width / inputs.targetWidth) % tex->width;
    const uint32_t fy = uint32_t(uint64_t(y) * tex->height / inputs.targetHeight) % tex->height;
    const float fbScale =
        inputs.fullbrightUnscaled ? (inputs.emissiveFactor > 0.0f ? 1.0f : 0.0f)
                                  : inputs.emissiveFactor;
    return (tex->fullbright[size_t(fy) * tex->width + fx] / 255.0f) * fbScale;
}

// Samples per-pixel emission and blend mode, merging any Quake fullbright mask over explicit
// luma textures or synthesized colour blocks as in gl_texmgr.c.
float SampleBakeEmission(const BakeEmissionInputs &inputs, uint32_t x, uint32_t y,
                         uint8_t &outBlend, uint8_t outEmissRgb[3], bool &outHasEmissRgb)
{
    float emission = 0.0f;
    outBlend = inputs.blendCode;
    outHasEmissRgb = false;

    if (inputs.emissive.Valid())
    {
        uint8_t mask[4] = {};
        SampleSourceLanczos2(inputs.emissive, x, y, inputs.targetWidth, inputs.targetHeight, mask);
        outEmissRgb[0] = mask[0];
        outEmissRgb[1] = mask[1];
        outEmissRgb[2] = mask[2];
        outHasEmissRgb = true;
        const float luminance =
            (0.2126f * mask[0] + 0.7152f * mask[1] + 0.0722f * mask[2]) / 255.0f;
        return ApplyUpperCoverTransmittance(inputs, x, y, luminance * inputs.emissiveFactor);
    }
    if (inputs.uniformEmissive)
    {
        return ApplyUpperCoverTransmittance(inputs, x, y, ComputeUniformBakeEmissionValue(inputs));
    }
    if (!inputs.colorEmission.empty() && inputs.maskWidth > 0 && inputs.maskHeight > 0)
    {
        const uint32_t mx = uint32_t(uint64_t(x) * inputs.maskWidth / inputs.targetWidth) %
                            inputs.maskWidth;
        const uint32_t my = uint32_t(uint64_t(y) * inputs.maskHeight / inputs.targetHeight) %
                            inputs.maskHeight;
        const size_t pixel = size_t(my) * inputs.maskWidth + mx;
        emission = inputs.colorEmission[pixel];
        outBlend = inputs.colorBlend[pixel];
    }
    const float fullbright = SampleAlbedosFullbrightEmission(inputs, x, y);
    if (fullbright > emission)
    {
        emission = fullbright;
        outBlend = inputs.blendCode;
    }

    return ApplyUpperCoverTransmittance(inputs, x, y, emission);
}

// Computes bounding texel coordinates where emission exceeds kEditorGlowThreshold.
struct GlowBounds
{
    int minX = 0;
    int minY = 0;
    int maxX = -1;
    int maxY = -1;
};

void AccumulateGlow(float emission, uint32_t x, uint32_t y, GlowBounds &bounds)
{
    if (!(emission > kEditorGlowThreshold))
    {
        return;
    }

    const int px = int(x);
    const int py = int(y);
    bounds.minX = std::min(bounds.minX, px);
    bounds.maxX = std::max(bounds.maxX, px);
    bounds.minY = std::min(bounds.minY, py);
    bounds.maxY = std::max(bounds.maxY, py);
}

bool IsChromeCapableMaterial(const EditorMaterialParams &material,
                             QrGeometryPassThroughType passThrough, bool mirror)
{
    if (mirror)
    {
        return true;
    }

    if (passThrough != QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE || !material.glossEnabled)
    {
        return false;
    }

    const bool hasMirrorRoughness =
        material.roughnessOverride >= 0.0f && material.roughnessOverride < 0.02f;
    const bool hasColorGloss = material.hasColorGloss && !material.glossBlocks.empty();
    const bool hasMetallicGlossMap =
        !material.glossTexture.empty() && material.metalnessFactor > 0.0f;
    return hasMirrorRoughness || hasColorGloss || hasMetallicGlossMap;
}

bool IsWaterFamilyPassThrough(QrGeometryPassThroughType passThrough)
{
    return passThrough == QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT ||
           passThrough == QR_GEOMETRY_PASS_THROUGH_TYPE_ACID_REFLECT_REFRACT;
}

bool HasIdentityTexCoordTransform(const EditorMaterialParams &material)
{
    return material.textureScaleU == 1.0f && material.textureScaleV == 1.0f &&
           material.textureOffsetU == 0.0f && material.textureOffsetV == 0.0f;
}

QrGeometryPassThroughType ResolveMaterialBasePassThrough(const EditorMaterialParams &material,
                                                         QrGeometryPassThroughType derivedPassThrough)
{
    switch (material.type)
    {
    case EditorMaterialType::Glass:
        return QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT;
    case EditorMaterialType::Water:
        return QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT;
    case EditorMaterialType::None:
        if (material.alphaMatteMode != EditorAlphaMatteMode::None &&
            derivedPassThrough == QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE)
        {
            return QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED;
        }
        return derivedPassThrough;
    }
    return derivedPassThrough;
}

void ApplyMaterialPassThroughAndRoughness(const EditorMaterialParams &material,
                                          QrGeometryPassThroughType derivedPassThrough,
                                          QrGeometryUploadInfo &upload)
{
    QrGeometryPassThroughType passThrough = ResolveMaterialBasePassThrough(material, derivedPassThrough);

    const bool glass = material.type == EditorMaterialType::Glass;
    const bool water = material.type == EditorMaterialType::Water;

    // The game's is_mirror: glass and water outrank a mirror, and only a surface neither of
    // them claimed keeps the mirror pass-through. A water or acid surface arrives here as a
    // derived pass-through, not as the material type, so both spellings have to be checked.
    const bool waterFamily = IsWaterFamilyPassThrough(passThrough);
    const bool mirror = material.mirror && !glass && !water && !waterFamily;

    const bool chromeCapable =
        !glass && !water && !waterFamily && IsChromeCapableMaterial(material, passThrough, mirror);

    if (chromeCapable)
    {
        passThrough = QR_GEOMETRY_PASS_THROUGH_TYPE_MIRROR;
        upload.flags |= QR_GEOMETRY_UPLOAD_REFL_REFR_ALBEDO_MULTIPLY_BIT;
    }

    upload.passThroughType = passThrough;

    // Mirror forces roughness to 0; glass keeps its own override, as the game's tooltip says.
    const bool glossActive = material.glossEnabled;
    const float roughness = (glossActive && material.roughnessOverride >= 0.0f)
                                ? material.roughnessOverride
                                : kEditorDefaultRoughness;

    upload.defaultRoughness = mirror ? 0.0f : roughness;
    upload.defaultMetallicity = glossActive ? material.metalnessFactor : 0.0f;
}

float DistanceToSegmentTexel(float px, float py, float x0, float y0, float x1, float y1)
{
    const float dx = x1 - x0;
    const float dy = y1 - y0;
    const float lenSq = dx * dx + dy * dy;
    const float t =
        lenSq > 1e-8f ? std::clamp(((px - x0) * dx + (py - y0) * dy) / lenSq, 0.0f, 1.0f) : 0.0f;
    return std::hypot(px - (x0 + dx * t), py - (y0 + dy * t));
}

float ComputeBrushFalloff(float dist, float radiusTexels, float hardness)
{
    const float rNorm = dist / std::max(radiusTexels, 0.5f);
    if (rNorm <= hardness)
    {
        return 1.0f;
    }
    const float t = std::clamp((rNorm - hardness) / std::max(1e-4f, 1.0f - hardness), 0.0f, 1.0f);
    return 1.0f - t * t * (3.0f - 2.0f * t);
}

struct BrushSegmentBox
{
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
    int minX = 0;
    int maxX = -1;
    int minY = 0;
    int maxY = -1;
    float hardness = 0.5f;
    float opacity = 1.0f;
};

int ClampCoordToInt(double value, int lo, int hi)
{
    if (value <= double(lo))
    {
        return lo;
    }
    if (value >= double(hi))
    {
        return hi;
    }
    return int(value);
}

BrushSegmentBox BuildBrushSegmentBox(const EditorBrushStrokeSpec &stroke, uint32_t width,
                                     uint32_t height)
{
    BrushSegmentBox box;
    box.x0 = stroke.u0 * float(width);
    box.y0 = stroke.v0 * float(height);
    box.x1 = stroke.u1 * float(width);
    box.y1 = stroke.v1 * float(height);
    const double r = double(stroke.radiusTexels);
    box.minX = ClampCoordToInt(std::floor(double(std::min(box.x0, box.x1)) - r), 0, int(width));
    box.maxX = ClampCoordToInt(std::ceil(double(std::max(box.x0, box.x1)) + r), -1, int(width) - 1);
    box.minY = ClampCoordToInt(std::floor(double(std::min(box.y0, box.y1)) - r), 0, int(height));
    box.maxY = ClampCoordToInt(std::ceil(double(std::max(box.y0, box.y1)) + r), -1, int(height) - 1);
    box.hardness = std::clamp(stroke.hardness, 0.0f, 1.0f);
    box.opacity = std::clamp(stroke.opacity, 0.0f, 1.0f);
    return box;
}

bool IsValidBrushStroke(const EditorBrushStrokeSpec &stroke)
{
    return std::isfinite(stroke.u0) && std::isfinite(stroke.v0) && std::isfinite(stroke.u1) &&
           std::isfinite(stroke.v1) && std::isfinite(stroke.radiusTexels) &&
           std::isfinite(stroke.hardness) && std::isfinite(stroke.opacity) &&
           stroke.radiusTexels > 0.0f && stroke.opacity > 0.0f;
}

uint8_t BlendBrushTexel(uint8_t baseByte, float dab, bool erase)
{
    const float baseVal = float(baseByte) / 255.0f;
    const float target = erase ? baseVal * (1.0f - dab) : baseVal + (1.0f - baseVal) * dab;
    return uint8_t(std::clamp(std::lround(target * 255.0f), 0l, 255l));
}

bool HasValidBrushSpec(const EditorMaskEvalSpec &spec)
{
    return spec.brushMask != nullptr && spec.brushWidth > 0 && spec.brushHeight > 0 &&
           spec.brushMask->size() == size_t(spec.brushWidth) * size_t(spec.brushHeight);
}

bool HasValidPolySpec(const EditorMaskEvalSpec &spec)
{
    return spec.polyUv != nullptr && spec.polyUv->size() / 2 >= 3;
}

bool StampBrushSegmentRow(const BrushSegmentBox &box, const EditorBrushStrokeSpec &stroke,
                          uint32_t width, int y, const std::vector<uint8_t> &baseMask,
                          std::vector<float> &strokeAccum, std::vector<uint8_t> &outMask)
{
    bool changed = false;
    for (int x = box.minX; x <= box.maxX; x++)
    {
        const float d = DistanceToSegmentTexel(float(x) + 0.5f, float(y) + 0.5f, box.x0, box.y0,
                                               box.x1, box.y1);
        if (!(d < stroke.radiusTexels))
        {
            continue;
        }
        const float dab = std::clamp(
            box.opacity * ComputeBrushFalloff(d, stroke.radiusTexels, box.hardness), 0.0f, 1.0f);
        const size_t idx = size_t(y) * width + size_t(x);
        if (dab <= strokeAccum[idx])
        {
            continue;
        }
        strokeAccum[idx] = dab;
        const uint8_t nextVal = BlendBrushTexel(baseMask[idx], dab, stroke.erase);
        if (outMask[idx] != nextVal)
        {
            outMask[idx] = nextVal;
            changed = true;
        }
    }
    return changed;
}

} // namespace

void ComputeEditorMask(const EditorMaskEvalSpec &spec, const uint8_t *rgba, uint32_t width,
                       uint32_t height, std::vector<float> &outMask, std::vector<float> *outDist)
{
    if (width == 0 || height == 0)
    {
        outMask.clear();
        if (outDist != nullptr)
        {
            outDist->clear();
        }
        return;
    }

    const size_t pixels = size_t(width) * size_t(height);
    outMask.assign(pixels, 0.0f);
    if (outDist != nullptr)
    {
        outDist->assign(pixels, 0.0f);
    }

    if (HasValidBrushSpec(spec))
    {
        EvaluateBrushMask(spec, width, height, outMask);
    }
    else if (HasValidPolySpec(spec))
    {
        EvaluatePolygonMask(*spec.polyUv, spec.scale, width, height, outMask);
    }
    else if (rgba != nullptr && spec.color != nullptr)
    {
        EvaluateColorMask(spec, rgba, width, height, outMask, outDist);
    }

    FeatherMask(outMask, width, height, spec.feather, spec.scale);
}

bool ApplyEditorBrushSegment(const EditorBrushStrokeSpec &stroke, uint32_t width, uint32_t height,
                             const std::vector<uint8_t> &baseMask,
                             std::vector<float> &strokeAccum, std::vector<uint8_t> &outMask)
{
    const size_t pixels = size_t(width) * size_t(height);
    if (width == 0 || height == 0 || !IsValidBrushStroke(stroke) || baseMask.size() != pixels)
    {
        return false;
    }

    if (strokeAccum.size() != pixels)
    {
        strokeAccum.assign(pixels, 0.0f);
    }
    if (outMask.size() != pixels)
    {
        outMask = baseMask;
    }

    const BrushSegmentBox box = BuildBrushSegmentBox(stroke, width, height);
    bool changed = false;

    for (int y = box.minY; y <= box.maxY; y++)
    {
        changed |= StampBrushSegmentRow(box, stroke, width, y, baseMask, strokeAccum, outMask);
    }

    return changed;
}

void FinalizeEditorGlowExtents(int minX, int minY, int maxX, int maxY, uint32_t width,
                               uint32_t height, EditorMaterialEmission &out)
{
    out.hasGlow = false;
    out.glowUvMin[0] = 0.0f;
    out.glowUvMin[1] = 0.0f;
    out.glowUvMax[0] = 1.0f;
    out.glowUvMax[1] = 1.0f;
    out.glowMean = out.mean;

    if (maxX < minX || maxY < minY || width == 0 || height == 0)
    {
        return;
    }

    const float totalPixels = float(width) * float(height);
    const float glowArea = float(maxX - minX + 1) * float(maxY - minY + 1);
    const float glowFrac = glowArea / totalPixels;

    out.glowUvMin[0] = float(minX) / float(width);
    out.glowUvMin[1] = float(minY) / float(height);
    out.glowUvMax[0] = float(maxX + 1) / float(width);
    out.glowUvMax[1] = float(maxY + 1) / float(height);

    // Matches RT_EMIS_GLOW_FULL (0.999f) and RT_EmissiveLightParamsForTex in vkquake-rt.
    if (glowFrac < 0.999f && glowFrac > 1e-6f)
    {
        out.hasGlow = true;
        out.glowMean = out.mean / glowFrac;
    }
}

namespace
{

bool ResolveGlowUniformityBox(const EditorMaterialEmission &em, uint32_t width, uint32_t height,
                              int &x0, int &y0, int &x1, int &y1)
{
    x0 = 0;
    y0 = 0;
    x1 = int(width) - 1;
    y1 = int(height) - 1;
    if (!em.hasGlow)
    {
        return em.mean > 1e-6f;
    }
    x0 = std::clamp(int(std::lround(em.glowUvMin[0] * float(width))), 0, int(width) - 1);
    y0 = std::clamp(int(std::lround(em.glowUvMin[1] * float(height))), 0, int(height) - 1);
    x1 = std::clamp(int(std::lround(em.glowUvMax[0] * float(width))) - 1, 0, int(width) - 1);
    y1 = std::clamp(int(std::lround(em.glowUvMax[1] * float(height))) - 1, 0, int(height) - 1);
    return x1 >= x0 && y1 >= y0;
}

} // namespace

void FinalizeEditorGlowUniformity(const uint8_t *rmeRgba, uint32_t width, uint32_t height,
                                  EditorMaterialEmission &out)
{
    if (out.uniform)
    {
        out.glowUniform = true;
        return;
    }
    out.glowUniform = false;
    if (!out.valid || rmeRgba == nullptr || width == 0u || height == 0u)
    {
        return;
    }

    int x0 = 0;
    int y0 = 0;
    int x1 = 0;
    int y1 = 0;
    if (!ResolveGlowUniformityBox(out, width, height, x0, y0, x1, y1))
    {
        return;
    }

    size_t activeInBox = 0;
    size_t boxCount = 0;
    double sum = 0.0;
    double sumSq = 0.0;
    for (int y = y0; y <= y1; y++)
    {
        const size_t rowBase = size_t(y) * size_t(width);
        for (int x = x0; x <= x1; x++)
        {
            const float e = float(rmeRgba[(rowBase + size_t(x)) * 4u + 2u]) / 255.0f;
            activeInBox += (e > kEditorGlowThreshold) ? 1u : 0u;
            sum += double(e);
            sumSq += double(e) * double(e);
            boxCount++;
        }
    }

    const double boxMean = boxCount > 0u ? (sum / double(boxCount)) : 0.0;
    const double variance = boxCount > 0u ? (sumSq / double(boxCount) - boxMean * boxMean) : 0.0;
    out.glowUniform =
        boxCount > 0u && boxMean > 1e-4 && float(activeInBox) >= 0.90f * float(boxCount) &&
        std::sqrt(std::max(variance, 0.0)) <= 0.15 * boxMean;
}

bool HasEditorSubsurface(const EditorMaterialParams &material)
{
    const bool blockedType = material.type == EditorMaterialType::Glass ||
                             material.type == EditorMaterialType::Water ||
                             material.mirror;
    return material.sssEnabled && !blockedType &&
           std::isfinite(material.sssStrength) && material.sssStrength > 0.0f &&
           std::isfinite(material.sssRadius) && material.sssRadius > 0.0f;
}

bool HasEditorUniformFullTextureEmissive(const EditorMaterialParams &material)
{
    return material.enabled && material.emissiveEnabled && material.emissiveTexture.empty() &&
           material.emissiveBlocks.empty();
}

bool IsEditorUniformFullTextureEmissive(const EditorMaterialParams &material,
                                        const EditorTexture *albedoTex)
{
    return HasEditorUniformFullTextureEmissive(material) && !HasActiveFullbright(albedoTex);
}

bool ComputeEditorTextureMeanAlbedoRgb(const EditorTexture *texture, float baseFactor,
                                       float outRgb[3])
{
    if (texture == nullptr || texture->width == 0u || texture->height == 0u)
    {
        return false;
    }
    const size_t pixels = size_t(texture->width) * size_t(texture->height);
    if (texture->rgba.size() < pixels * 4u)
    {
        return false;
    }

    const float safeBase = std::isfinite(baseFactor) ? std::max(baseFactor, 0.0f) : 1.0f;
    double sumR = 0.0;
    double sumG = 0.0;
    double sumB = 0.0;
    size_t count = 0u;
    double allR = 0.0;
    double allG = 0.0;
    double allB = 0.0;

    for (size_t i = 0; i < pixels; i++)
    {
        const uint8_t *px = texture->rgba.data() + i * 4u;
        const float r = std::clamp(float(px[0]) * safeBase, 0.0f, 255.0f);
        const float g = std::clamp(float(px[1]) * safeBase, 0.0f, 255.0f);
        const float b = std::clamp(float(px[2]) * safeBase, 0.0f, 255.0f);
        allR += double(r);
        allG += double(g);
        allB += double(b);
        if (px[3] > 0u)
        {
            sumR += double(r);
            sumG += double(g);
            sumB += double(b);
            count++;
        }
    }

    const double denom = double(count > 0u ? count : pixels) * 255.0;
    outRgb[0] = float((count > 0u ? sumR : allR) / denom);
    outRgb[1] = float((count > 0u ? sumG : allG) / denom);
    outRgb[2] = float((count > 0u ? sumB : allB) / denom);
    return true;
}

bool EditorMaterialPromotesOverlayToTraced(const EditorMaterialParams &material)
{
    return material.mirror || material.type == EditorMaterialType::Glass ||
           material.type == EditorMaterialType::Water;
}

namespace
{

uint8_t ClampMatteByte(float v)
{
    return uint8_t(std::clamp(std::lround(v * 255.0f), 0l, 255l));
}

void ApplyBlackAlphaMattePixel(uint8_t ioRgba[4], float t0, float t1)
{
    const float r = float(ioRgba[0]) / 255.0f;
    const float g = float(ioRgba[1]) / 255.0f;
    const float b = float(ioRgba[2]) / 255.0f;
    const float m = std::max({ r, g, b });
    if (m <= t0)
    {
        ioRgba[0] = 0u;
        ioRgba[1] = 0u;
        ioRgba[2] = 0u;
        ioRgba[3] = 0u;
        return;
    }
    if (m >= t1)
    {
        return;
    }

    const float u = std::clamp((m - t0) / std::max(t1 - t0, 1.0e-4f), 0.0f, 1.0f);
    const float alphaKey = u * u * (3.0f - 2.0f * u);
    const float gain = t1 / std::max(m, 1.0e-4f);
    ioRgba[0] = ClampMatteByte(std::min(r * gain, 1.0f));
    ioRgba[1] = ClampMatteByte(std::min(g * gain, 1.0f));
    ioRgba[2] = ClampMatteByte(std::min(b * gain, 1.0f));
    ioRgba[3] = ClampMatteByte((float(ioRgba[3]) / 255.0f) * alphaKey);
}

void ApplyWhiteAlphaMattePixel(uint8_t ioRgba[4], float t0, float t1)
{
    const float r = float(ioRgba[0]) / 255.0f;
    const float g = float(ioRgba[1]) / 255.0f;
    const float b = float(ioRgba[2]) / 255.0f;
    const float d = 1.0f - std::min({ r, g, b });
    if (d <= t0)
    {
        ioRgba[0] = 255u;
        ioRgba[1] = 255u;
        ioRgba[2] = 255u;
        ioRgba[3] = 0u;
        return;
    }
    if (d >= t1)
    {
        return;
    }

    const float u = std::clamp((d - t0) / std::max(t1 - t0, 1.0e-4f), 0.0f, 1.0f);
    const float alphaKey = u * u * (3.0f - 2.0f * u);
    const float gain = t1 / std::max(d, 1.0e-4f);
    ioRgba[0] = ClampMatteByte(1.0f - std::min((1.0f - r) * gain, 1.0f));
    ioRgba[1] = ClampMatteByte(1.0f - std::min((1.0f - g) * gain, 1.0f));
    ioRgba[2] = ClampMatteByte(1.0f - std::min((1.0f - b) * gain, 1.0f));
    ioRgba[3] = ClampMatteByte((float(ioRgba[3]) / 255.0f) * alphaKey);
}

bool AccumulateOpaqueNeighborRgb(const std::vector<uint8_t> &src, uint32_t width, uint32_t height,
                                 uint32_t x, uint32_t y, uint8_t outRgb[3])
{
    uint32_t sumR = 0;
    uint32_t sumG = 0;
    uint32_t sumB = 0;
    uint32_t count = 0;
    const int32_t x0 = (x > 0u) ? -1 : 0;
    const int32_t x1 = (x + 1u < width) ? 1 : 0;
    const int32_t y0 = (y > 0u) ? -1 : 0;
    const int32_t y1 = (y + 1u < height) ? 1 : 0;

    for (int32_t dy = y0; dy <= y1; dy++)
    {
        for (int32_t dx = x0; dx <= x1; dx++)
        {
            if (dx == 0 && dy == 0)
            {
                continue;
            }
            const size_t nIdx = (size_t(int32_t(y) + dy) * width + size_t(int32_t(x) + dx)) * 4u;
            if (src[nIdx + 3u] == 0u)
            {
                continue;
            }
            sumR += src[nIdx + 0u];
            sumG += src[nIdx + 1u];
            sumB += src[nIdx + 2u];
            count++;
        }
    }

    if (count == 0u)
    {
        return false;
    }
    outRgb[0] = uint8_t(sumR / count);
    outRgb[1] = uint8_t(sumG / count);
    outRgb[2] = uint8_t(sumB / count);
    return true;
}

void BleedCutoutPass(std::vector<uint8_t> &ioRgba, uint32_t width, uint32_t height)
{
    const std::vector<uint8_t> src = ioRgba;
    for (uint32_t y = 0u; y < height; y++)
    {
        for (uint32_t x = 0u; x < width; x++)
        {
            const size_t idx = (size_t(y) * width + x) * 4u;
            if (src[idx + 3u] != 0u)
            {
                continue;
            }
            uint8_t rgb[3] = {};
            if (AccumulateOpaqueNeighborRgb(src, width, height, x, y, rgb))
            {
                ioRgba[idx + 0u] = rgb[0];
                ioRgba[idx + 1u] = rgb[1];
                ioRgba[idx + 2u] = rgb[2];
            }
        }
    }
}

} // namespace

const char *EditorAlphaMatteModeKey(EditorAlphaMatteMode mode)
{
    switch (mode)
    {
    case EditorAlphaMatteMode::Black:
        return "black";
    case EditorAlphaMatteMode::White:
        return "white";
    case EditorAlphaMatteMode::None:
    default:
        return "none";
    }
}

bool ParseEditorAlphaMatteMode(std::string_view text, EditorAlphaMatteMode &outMode)
{
    std::string low;
    low.reserve(text.size());
    for (unsigned char ch : text)
    {
        if (!std::isspace(ch))
        {
            low.push_back(char(std::tolower(ch)));
        }
    }
    if (low == "none" || low == "off")
    {
        outMode = EditorAlphaMatteMode::None;
        return true;
    }
    if (low == "black" || low == "unmatte_black" || low == "black_matte")
    {
        outMode = EditorAlphaMatteMode::Black;
        return true;
    }
    if (low == "white" || low == "unmatte_white" || low == "white_matte")
    {
        outMode = EditorAlphaMatteMode::White;
        return true;
    }
    return false;
}

void ApplyEditorAlphaMattePixel(uint8_t ioRgba[4], EditorAlphaMatteMode mode,
                                float threshold, float softness)
{
    if (mode == EditorAlphaMatteMode::None || ioRgba == nullptr)
    {
        return;
    }
    const float t0 = std::clamp(std::isfinite(threshold) ? threshold : 0.04f, 0.0f, 0.95f);
    const float span = std::max(std::clamp(std::isfinite(softness) ? softness : 0.30f, 0.0f, 1.0f),
                                0.005f);
    const float t1 = std::min(1.0f, t0 + span);
    if (mode == EditorAlphaMatteMode::Black)
    {
        ApplyBlackAlphaMattePixel(ioRgba, t0, t1);
    }
    else if (mode == EditorAlphaMatteMode::White)
    {
        ApplyWhiteAlphaMattePixel(ioRgba, t0, t1);
    }
}

void ApplyEditorAlphaMatteRgba(std::vector<uint8_t> &ioRgba, EditorAlphaMatteMode mode,
                               float threshold, float softness)
{
    if (mode == EditorAlphaMatteMode::None)
    {
        return;
    }
    for (size_t i = 0; i + 3u < ioRgba.size(); i += 4u)
    {
        ApplyEditorAlphaMattePixel(&ioRgba[i], mode, threshold, softness);
    }
}

void BleedEditorTransparentCutoutRgb(std::vector<uint8_t> &ioRgba, uint32_t width, uint32_t height)
{
    if (width == 0u || height == 0u || ioRgba.size() != size_t(width) * size_t(height) * 4u)
    {
        return;
    }
    BleedCutoutPass(ioRgba, width, height);
    BleedCutoutPass(ioRgba, width, height);
}

void ApplyEditorSubsurface(const EditorMaterialParams &material, QrGeometryUploadInfo &upload)
{
    const bool allowedPassThrough =
        upload.passThroughType == QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE ||
        upload.passThroughType == QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED;

    if (!HasEditorSubsurface(material) || !allowedPassThrough)
    {
        upload.flags &= ~QR_GEOMETRY_UPLOAD_SUBSURFACE_BIT;
        upload.subsurfaceColor = { 0.0f, 0.0f, 0.0f };
        upload.subsurfaceRadius = 0.0f;
        upload.subsurfaceStrength = 0.0f;
        return;
    }

    auto sanitizeUnit = [](float v) {
        return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f;
    };

    upload.flags |= QR_GEOMETRY_UPLOAD_SUBSURFACE_BIT;
    upload.subsurfaceColor = {
        sanitizeUnit(material.sssColor[0]),
        sanitizeUnit(material.sssColor[1]),
        sanitizeUnit(material.sssColor[2]),
    };
    upload.subsurfaceRadius = sanitizeUnit(material.sssRadius);
    upload.subsurfaceStrength = sanitizeUnit(material.sssStrength);
}

std::vector<uint8_t> BuildEditorSssMask(const EditorMaterialParams &params,
                                        uint32_t width,
                                        uint32_t height,
                                        const uint8_t *albedoRgba,
                                        const uint8_t *textureSssRgba,
                                        uint32_t textureSssWidth,
                                        uint32_t textureSssHeight)
{
    const FactorMaskInputs inputs{
        width, height, albedoRgba, textureSssRgba, textureSssWidth, textureSssHeight, 1.0f,
    };
    return BuildFactorMaskBytes(params.sssBlocks, inputs);
}

void ApplyEditorWater(const EditorMaterialParams &material, QrGeometryUploadInfo &upload)
{
    const bool isWater =
        upload.passThroughType == QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT ||
        upload.passThroughType == QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_ONLY_REFLECT;
    if (!isWater)
    {
        upload.flags &= ~QR_GEOMETRY_UPLOAD_WATER_PARAMS_BIT;
        upload.waterParams = {};
        return;
    }

    auto clampRange = [](float v, float lo, float hi, float fallback) {
        return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback;
    };

    upload.flags |= QR_GEOMETRY_UPLOAD_WATER_PARAMS_BIT;
    QrWaterMaterialParams &wp = upload.waterParams;
    wp.mode = static_cast<QrWaterMode>(
        std::clamp(int32_t(material.waterMode), 0, 2));
    wp.useCustomColor = material.hasWaterColor ? QR_TRUE : QR_FALSE;
    wp.color = { {
        clampRange(material.waterColor[0], 0.0f, 1.0f, 0.0f),
        clampRange(material.waterColor[1], 0.0f, 1.0f, 0.0f),
        clampRange(material.waterColor[2], 0.0f, 1.0f, 0.0f),
    } };
    wp.transparency = clampRange(material.waterTransparency, 0.0f, 1.0f, 1.0f);
    wp.ior = (std::isfinite(material.waterIor) && material.waterIor > 0.0f)
                 ? std::clamp(material.waterIor, 1.0f, 2.5f)
                 : 0.0f;
    wp.thickness = clampRange(material.waterThickness, 0.0f, 4.0f, 0.15f);
    wp.reflection = clampRange(material.waterReflection, 0.0f, 2.0f, 1.0f);
    wp.waveSpeed = clampRange(material.waterWaveSpeed, 0.0f, 4.0f, 1.0f);
    wp.waveStrength = clampRange(material.waterWaveStrength, 0.0f, 4.0f, 1.0f);
    wp.waveScale = clampRange(material.waterWaveScale, 0.1f, 4.0f, 1.0f);
    wp.flowStretch = clampRange(material.waterFlowStretch, 1.0f, 8.0f, 3.0f);
    wp.textureBlend =
        (std::isfinite(material.waterTextureBlend) && material.waterTextureBlend >= 0.0f)
            ? std::clamp(material.waterTextureBlend, 0.0f, 1.0f)
            : 0.0f;
    wp.scrollU = clampRange(material.waterScrollU, -8.0f, 8.0f, 0.0f);
    wp.scrollV = clampRange(material.waterScrollV, -8.0f, 8.0f, 0.0f);
    wp.foamIntensity = clampRange(material.waterFoamIntensity, 0.0f, 2.0f, 0.0f);
    wp.foamWidth = clampRange(material.waterFoamWidth, 0.05f, 2.0f, 0.45f);
    wp.foamScale = clampRange(material.waterFoamScale, 0.25f, 4.0f, 1.0f);
    wp.foamColor = { {
        clampRange(material.waterFoamColor[0], 0.0f, 1.0f, 0.92f),
        clampRange(material.waterFoamColor[1], 0.0f, 1.0f, 0.96f),
        clampRange(material.waterFoamColor[2], 0.0f, 1.0f, 1.0f),
    } };
}

void ResolveEditorWaterShaderScroll(const EditorTexture *texture, float &outScrollU,
                                    float &outScrollV)
{
    outScrollU = 0.0f;
    outScrollV = 0.0f;
    if (texture == nullptr || texture->shaderStages.empty())
    {
        return;
    }

    size_t stageIdx = texture->baseStageIndex;
    if (stageIdx >= texture->shaderStages.size())
    {
        stageIdx = 0u;
        while (stageIdx < texture->shaderStages.size() &&
               texture->shaderStages[stageIdx].isLightmap)
        {
            stageIdx++;
        }
    }
    if (stageIdx >= texture->shaderStages.size())
    {
        return;
    }

    for (const EditorTcMod &mod : texture->shaderStages[stageIdx].tcMods)
    {
        if (mod.type == EditorTcModType::Scroll)
        {
            outScrollU += mod.params[0];
            outScrollV += mod.params[1];
        }
    }
}

void ApplyEditorWaterTextureDefaults(const EditorMaterialParams &material,
                                     const EditorTexture *texture, QrGeometryUploadInfo &upload)
{
    if ((upload.flags & QR_GEOMETRY_UPLOAD_WATER_PARAMS_BIT) == 0u || texture == nullptr)
    {
        return;
    }

    if (material.waterTextureBlend < 0.0f && texture->isNonTracedOverlay)
    {
        upload.waterParams.textureBlend = 0.55f;
    }

    if (!material.hasWaterScroll)
    {
        float scrollU = 0.0f;
        float scrollV = 0.0f;
        ResolveEditorWaterShaderScroll(texture, scrollU, scrollV);
        upload.waterParams.scrollU = std::clamp(scrollU, -8.0f, 8.0f);
        upload.waterParams.scrollV = std::clamp(scrollV, -8.0f, 8.0f);
    }
}

float ComputeHdrEmissiveGain(const EditorMaterialParams &material)
{
    if (!material.enabled || !material.emissiveEnabled)
    {
        return 0.0f;
    }

    if (material.hasColorEmissive && !material.emissiveBlocks.empty() &&
        material.emissiveTexture.empty())
    {
        float peakBlockFactor = 0.0f;
        for (const EditorEmissiveBlock &block : material.emissiveBlocks)
        {
            if (std::isfinite(block.factor))
            {
                peakBlockFactor = std::max(peakBlockFactor, block.factor);
            }
        }
        return peakBlockFactor > 0.0f ? std::max(peakBlockFactor, 1.0f) : 0.0f;
    }

    if (!std::isfinite(material.emissiveFactor) || !(material.emissiveFactor > 0.0f))
    {
        return 0.0f;
    }
    return std::max(material.emissiveFactor, 1.0f);
}

float ScaleLumaScreenEmission(float lightBrightness, float gain)
{
    constexpr float kUnitLampScreenEmissionScale = 0.85f;
    constexpr float kAboveUnitLampSlope = 0.34f;
    const float safeBrightness =
        std::isfinite(lightBrightness) ? std::max(lightBrightness, 0.0f) : 0.0f;
    if (!(safeBrightness > 0.0f))
    {
        return 1e-6f;
    }
    const float lampCurve =
        (safeBrightness <= 1.0f)
            ? (kUnitLampScreenEmissionScale * std::pow(safeBrightness, 0.45f))
            : (kUnitLampScreenEmissionScale + kAboveUnitLampSlope * (safeBrightness - 1.0f));
    const float scale = lampCurve * gain;
    return std::clamp(scale > 0.0f ? scale : 1e-6f, 1e-6f, 1000.0f);
}

float ComputeEditorMaterialEmissionScale(const EditorMaterialParams &material)
{
    if (!material.enabled || !material.emissiveEnabled)
    {
        return 0.0f;
    }

    if (HasEditorUniformFullTextureEmissive(material))
    {
        const float factor =
            std::isfinite(material.emissiveFactor) ? std::max(material.emissiveFactor, 0.0f) : 0.0f;
        if (!(factor > 0.0f))
        {
            return 0.0f;
        }
        return material.luma ? ScaleLumaScreenEmission(material.lightBrightness, factor)
                             : std::clamp(factor, 0.0f, 1000.0f);
    }

    const float hdrEmissiveGain = ComputeHdrEmissiveGain(material);
    if (!(hdrEmissiveGain > 0.0f))
    {
        return 0.0f;
    }

    if (material.luma)
    {
        return ScaleLumaScreenEmission(material.lightBrightness, hdrEmissiveGain);
    }

    return hdrEmissiveGain > 1.0f ? std::clamp(hdrEmissiveGain, 1.0f, 1000.0f) : 0.0f;
}

namespace
{

void ApplyEditorSubdivisionParams(const EditorMaterialParams &material, QrGeometryUploadInfo &upload)
{
    if (material.subdMode == EditorSubdMode::Off)
    {
        upload.flags |= QR_GEOMETRY_UPLOAD_NO_SUBDIVIDE_BIT;
    }
    else if (material.subdMode == EditorSubdMode::Loop)
    {
        upload.flags |=
            QR_GEOMETRY_UPLOAD_SUBDIVIDE_BIT | QR_GEOMETRY_UPLOAD_SUBD_SCHEME_LOOP_BIT;
    }
    else if (material.subdMode == EditorSubdMode::CatmullClark)
    {
        upload.flags |= QR_GEOMETRY_UPLOAD_SUBDIVIDE_BIT |
                        QR_GEOMETRY_UPLOAD_SUBD_SCHEME_CATMULL_CLARK_BIT;
    }
    if (material.subdLevel == 1)
    {
        upload.flags |= QR_GEOMETRY_UPLOAD_SUBD_LEVEL_1_BIT;
    }
    else if (material.subdLevel == 2)
    {
        upload.flags |= QR_GEOMETRY_UPLOAD_SUBD_LEVEL_2_BIT;
    }
    if (material.subdCreaseAngle != 0.0f)
    {
        upload.subdCreaseAngleDeg = material.subdCreaseAngle;
    }
    if (material.subdPhong >= 0.0f)
    {
        upload.flags |= QR_GEOMETRY_UPLOAD_SUBD_CUSTOM_PHONG_BIT;
        upload.subdPhongStrength = std::clamp(material.subdPhong, 0.0f, 1.0f);
    }
    if (material.subdBakedNormals > 0)
    {
        upload.flags |= QR_GEOMETRY_UPLOAD_SUBD_BAKED_NORMALS_BIT;
    }
    else if (material.subdBakedNormals == 0)
    {
        upload.flags &= ~uint32_t(QR_GEOMETRY_UPLOAD_SUBD_BAKED_NORMALS_BIT);
    }
}

} // namespace

void ApplyEditorMaterial(const EditorMaterialParams &material,
                         QrGeometryPassThroughType derivedPassThrough,
                         QrGeometryUploadInfo &upload)
{
    ApplyMaterialPassThroughAndRoughness(material, derivedPassThrough, upload);

    // Scale packed RME emission into HDR using light_brightness / emissive_factor when active,
    // while keeping 0.0 for default <= 1.0 non-light materials so legacy RME materials behave 1:1.
    upload.defaultEmission = ComputeEditorMaterialEmissionScale(material);

    const float base = material.baseFactor;
    upload.layerColors[0] = { base, base, base, 1.0f };

    if (material.type == EditorMaterialType::Glass)
    {
        upload.layerColors[1] = { material.glassColor[0], material.glassColor[1],
                                  material.glassColor[2], 0.0f };
        upload.layerColors[2] = { material.glassIor, material.glassThickness, 0.0f, 0.0f };
    }
    else if (!IsWaterFamilyPassThrough(upload.passThroughType) &&
             !HasEditorSubsurface(material) && !material.heightTexture.empty() &&
             material.parallaxScale > 0.0f)
    {
        upload.layerColors[2].data[2] = std::clamp(material.parallaxScale, 0.0f, 0.25f);
        upload.layerColors[2].data[3] =
            (material.parallaxMode == EditorParallaxMode::Bevel) ? 1.0f : 0.0f;
    }

    upload.texCoordScale[0] = material.textureScaleU;
    upload.texCoordScale[1] = material.textureScaleV;
    upload.texCoordOffset[0] = material.textureOffsetU;
    upload.texCoordOffset[1] = material.textureOffsetV;

    if (!HasIdentityTexCoordTransform(material))
    {
        upload.flags |= QR_GEOMETRY_UPLOAD_TEXCOORD_TRANSFORM_BIT;
    }

    if (material.exactNormals)
    {
        upload.flags |= QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
    }

    ApplyEditorSubdivisionParams(material, upload);
    ApplyEditorSubsurface(material, upload);
    ApplyEditorWater(material, upload);
}

namespace
{

void CollectSurfaceMaterialNames(const EditorScene &scene, const EditorSurface &surface,
                                 std::vector<std::string> &names)
{
    bool addedFrame = false;

    for (int32_t frame : surface.animationFrames)
    {
        if (frame >= 0 && size_t(frame) < scene.textures.size())
        {
            const std::string &texName = scene.textures[size_t(frame)].name;

            if (!texName.empty() && texName[0] == '+')
            {
                names.push_back(texName);
                addedFrame = true;
            }
        }
    }

    if (!addedFrame && !surface.textureName.empty())
    {
        names.push_back(surface.textureName);
    }
}

int32_t PrimarySurfaceTextureIndex(const EditorSurface &surface)
{
    if (surface.texture >= 0)
    {
        return surface.texture;
    }

    return surface.animationFrames.empty() ? -1 : surface.animationFrames.front();
}

} // namespace

void EditorMaterialTable::Rebuild(const EditorScene &scene)
{
    m_entries.clear();
    m_indexByName.clear();

    std::vector<std::string> names;

    for (const EditorSurface &surface : scene.surfaces)
    {
        CollectSurfaceMaterialNames(scene, surface, names);
    }

    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());

    m_entries.reserve(names.size());

    for (const std::string &name : names)
    {
        m_indexByName[name] = m_entries.size();
        m_entries.push_back(Entry{ name, EditorMaterialParams{} });
    }

    for (const EditorSurface &surface : scene.surfaces)
    {
        if (surface.textureName.empty() ||
            m_indexByName.find(surface.textureName) != m_indexByName.end())
        {
            continue;
        }

        const int32_t primary = PrimarySurfaceTextureIndex(surface);

        if (primary >= 0 && size_t(primary) < scene.textures.size())
        {
            const auto found = m_indexByName.find(scene.textures[size_t(primary)].name);

            if (found != m_indexByName.end())
            {
                m_indexByName[surface.textureName] = found->second;
            }
        }
    }
}

int32_t EditorMaterialTable::IndexOf(const std::string &name) const
{
    const auto it = m_indexByName.find(name);
    return it == m_indexByName.end() ? -1 : int32_t(it->second);
}

int32_t EditorMaterialTable::Ensure(const std::string &name)
{
    const auto it = m_indexByName.find(name);

    if (it != m_indexByName.end())
    {
        return int32_t(it->second);
    }

    m_indexByName[name] = m_entries.size();
    m_entries.push_back(Entry{ name, EditorMaterialParams{} });
    return int32_t(m_entries.size() - 1);
}

const EditorMaterialParams &EditorMaterialTable::For(const EditorSurface &surface) const
{
    const auto it = m_indexByName.find(surface.textureName);

    if (it == m_indexByName.end())
    {
        return m_defaults;
    }

    return m_entries[it->second].params;
}

const std::string &EditorMaterialTable::EffectiveNameFor(const EditorSurface &surface) const
{
    const auto it = m_indexByName.find(surface.textureName);

    if (it == m_indexByName.end())
    {
        return surface.textureName;
    }

    return m_entries[it->second].name;
}

void EditorMaterialTable::BindSurfaceAlias(const std::string &surfaceName, int32_t entryIndex)
{
    if (!surfaceName.empty() && entryIndex >= 0 && size_t(entryIndex) < m_entries.size())
    {
        m_indexByName[surfaceName] = size_t(entryIndex);
    }
}

namespace
{

int32_t ActiveEmissiveIndex(const EditorMaterialParams &params,
                            const std::function<int32_t(const std::string &)> &resolveTexture)
{
    return (params.enabled && params.emissiveEnabled) ? resolveTexture(params.emissiveTexture) : -1;
}

bool ShouldMaskEmission(const EditorMaterialParams &params, int32_t emissive)
{
    return params.enabled && params.emissiveEnabled && params.hasColorEmissive &&
           !params.emissiveBlocks.empty() && emissive < 0;
}

float BakeEmissionFactor(const EditorMaterialParams &params)
{
    return (params.enabled && params.emissiveEnabled) ? params.emissiveFactor : 0.0f;
}

bool ShouldBlendEmission(const EditorMaterialParams &params)
{
    return params.enabled && params.emissiveEnabled && params.lumaBlend >= 0;
}

float SampleBakedEmissionIfEnabled(bool enabled, const BakeEmissionInputs &inputs, uint32_t x,
                                   uint32_t y, uint8_t &pixelBlend, uint8_t outEmissRgb[3],
                                   bool &outHasEmissRgb)
{
    if (!enabled)
    {
        pixelBlend = 0;
        outHasEmissRgb = false;
        return 0.0f;
    }

    return SampleBakeEmission(inputs, x, y, pixelBlend, outEmissRgb, outHasEmissRgb);
}

bool IsBakeEmissionValid(bool enabled, bool hasEmissiveSource, double meanBase)
{
    return enabled && meanBase > 1.0e-6 && hasEmissiveSource;
}

bool ShouldMaskGloss(const EditorMaterialParams &params, int32_t gloss)
{
    return params.glossEnabled && params.hasColorGloss && !params.glossBlocks.empty() && gloss < 0;
}

void BuildColorGlossIfNeeded(bool masksGloss, const EditorMaterialParams &params,
                             const SourceImage &albedo, ColorGlossBuffers &out)
{
    if (masksGloss)
    {
        BuildColorGloss(params, albedo, out);
    }
}

struct BakeNeedFlags
{
    int32_t gloss = -1;
    bool wantsNormal = false;
    int32_t heightTex = -1;
    int32_t emissive = -1;
    bool passesLight = false;
    bool blendsEmission = false;
    bool metalFromNormalAlpha = false;
    bool masksEmission = false;
    bool masksGloss = false;
    bool paintsOverlay = false;
    bool fullbright = false;
    bool needsSss = false;
    bool neutralMirrorAlbedo = false;
    bool uniformEmissiveForRaster = false;
    bool wantsEmissiveTint = false;
    bool wantsAlphaMatte = false;
};

bool ShouldBakeSss(const EditorMaterialParams &params, int32_t normal, int32_t sssTex, bool glass)
{
    if (glass || !HasEditorSubsurface(params))
    {
        return false;
    }

    return sssTex >= 0 || !params.sssBlocks.empty() || normal >= 0;
}

bool NeedsMaterialSlotBake(const BakeNeedFlags &f)
{
    return f.gloss >= 0 || f.wantsNormal || f.heightTex >= 0 || f.emissive >= 0 ||
           f.passesLight || f.metalFromNormalAlpha || f.paintsOverlay || f.needsSss;
}

bool NeedsMaterialFeatureBake(const BakeNeedFlags &f)
{
    return f.blendsEmission || f.masksEmission || f.masksGloss || f.fullbright ||
           f.neutralMirrorAlbedo || f.uniformEmissiveForRaster || f.wantsEmissiveTint ||
           f.wantsAlphaMatte;
}

bool NeedsMaterialBake(const BakeNeedFlags &f)
{
    return NeedsMaterialSlotBake(f) || NeedsMaterialFeatureBake(f);
}

SourceImage SelectBakeFallbackImage(const SourceImage &albedo, const SourceImage &gloss,
                                    const SourceImage &normal, const SourceImage &emissive,
                                    const SourceImage &overlay, const SourceImage &sssTex)
{
    if (albedo.Valid())
    {
        return albedo;
    }
    if (gloss.Valid())
    {
        return gloss;
    }
    if (normal.Valid())
    {
        return normal;
    }
    if (emissive.Valid())
    {
        return emissive;
    }
    if (overlay.Valid())
    {
        return overlay;
    }
    return sssTex;
}

std::vector<uint8_t> BuildEditorSssMaskIfNeeded(bool sssEnabled, const EditorMaterialParams &params,
                                                const SourceImage &albedoImage,
                                                const SourceImage &sssTexImage)
{
    if (!sssEnabled)
    {
        return {};
    }

    return BuildEditorSssMask(params, albedoImage.width, albedoImage.height, albedoImage.rgba,
                              sssTexImage.rgba, sssTexImage.width, sssTexImage.height);
}

struct BakeNormalAlphaInputs
{
    const SourceImage &heightImage;
    const std::vector<uint8_t> &sssMaskBytes;
    uint32_t targetWidth = 0;
    uint32_t targetHeight = 0;
    bool glass = false;
    float glassAlpha = 1.0f;
};

uint8_t ResolveBakedNormalAlpha(const BakeNormalAlphaInputs &inputs, uint32_t x, uint32_t y,
                                size_t pixelIndex)
{
    if (pixelIndex < inputs.sssMaskBytes.size())
    {
        return inputs.sssMaskBytes[pixelIndex];
    }

    if (inputs.glass)
    {
        return uint8_t(std::min(255.0f, std::max(0.0f, inputs.glassAlpha * 255.0f)));
    }

    if (inputs.heightImage.Valid())
    {
        uint8_t px[4] = {};
        SampleSourceBilinear(inputs.heightImage, x, y, inputs.targetWidth, inputs.targetHeight, px);
        const float lum = 0.299f * float(px[0]) + 0.587f * float(px[1]) + 0.114f * float(px[2]);
        return uint8_t(std::clamp(std::lround(lum), 0l, 255l));
    }

    return 255u;
}

struct BakeRoughnessInputs
{
    const SourceImage &gloss;
    const SourceImage &normal;
    const ColorGlossBuffers &colorGloss;
    const EditorTexture *pbrMaskTex = nullptr;
    uint32_t targetWidth = 0;
    uint32_t targetHeight = 0;
    uint32_t maskWidth = 0;
    uint32_t maskHeight = 0;
    bool metalFromNormalAlpha = false;
    bool mirror = false;
    bool hasRoughnessOverride = false;
    float defaultRoughness = 1.0f;
    float defaultMetallic = 0.0f;
};

void ApplyEmbeddedPbrMaskSample(const BakeRoughnessInputs &inputs, uint32_t x, uint32_t y,
                                float &roughness, float &metallic)
{
    const EditorTexture *tex = inputs.pbrMaskTex;
    if (tex == nullptr || tex->width == 0 || tex->height == 0 || inputs.gloss.Valid() ||
        !inputs.colorGloss.weight.empty())
    {
        return;
    }
    const uint32_t mx = uint32_t(uint64_t(x) * tex->width / inputs.targetWidth) % tex->width;
    const uint32_t my = uint32_t(uint64_t(y) * tex->height / inputs.targetHeight) % tex->height;
    const size_t mpix = size_t(tex->width) * size_t(tex->height);
    const size_t midx = size_t(my) * tex->width + mx;
    if (!inputs.mirror && tex->roughnessMask.size() == mpix)
    {
        roughness = float(tex->roughnessMask[midx]) / 255.0f;
    }
    if (!inputs.metalFromNormalAlpha && tex->metallicMask.size() == mpix)
    {
        metallic = float(tex->metallicMask[midx]) / 255.0f;
    }
}

float ComputeGlossMapRoughness(const BakeRoughnessInputs &inputs, float glossVal)
{
    if (inputs.mirror)
    {
        return 0.0f;
    }
    if (!inputs.hasRoughnessOverride)
    {
        return 1.0f - glossVal;
    }
    const float rMap = 1.0f - glossVal;
    const float rTarget = std::clamp(inputs.defaultRoughness, 0.0f, 1.0f);
    return (rTarget <= 0.5f) ? (rMap * (rTarget * 2.0f))
                             : (rMap + (1.0f - rMap) * ((rTarget - 0.5f) * 2.0f));
}

float ComputeGlossMapMetalnessMask(float glossVal)
{
    const float t = std::clamp((glossVal - 0.12f) / (0.65f - 0.12f), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

void SampleBakeRoughnessMetallic(const BakeRoughnessInputs &inputs, uint32_t x, uint32_t y,
                                 float &roughness, float &metallic)
{
    roughness = inputs.defaultRoughness;
    metallic = inputs.defaultMetallic;
    ApplyEmbeddedPbrMaskSample(inputs, x, y, roughness, metallic);

    if (inputs.metalFromNormalAlpha)
    {
        uint8_t normalPixel[4] = {};
        SampleSourceBilinear(inputs.normal, x, y, inputs.targetWidth, inputs.targetHeight,
                             normalPixel);
        metallic = (normalPixel[3] / 255.0f) * inputs.defaultMetallic;
    }

    if (inputs.gloss.Valid())
    {
        uint8_t glossPixel[4] = {};
        SampleSourceBilinear(inputs.gloss, x, y, inputs.targetWidth, inputs.targetHeight,
                             glossPixel);
        const float glossVal =
            float(std::max({ glossPixel[0], glossPixel[1], glossPixel[2] })) / 255.0f;
        roughness = ComputeGlossMapRoughness(inputs, glossVal);
        if (!inputs.metalFromNormalAlpha)
        {
            metallic *= ComputeGlossMapMetalnessMask(glossVal);
        }
        return;
    }

    if (inputs.colorGloss.weight.empty() || inputs.maskWidth == 0 || inputs.maskHeight == 0)
    {
        return;
    }

    // Procedural gloss blocks own the roughness/metalness of selected texels, while unselected
    // texels fall back to the matte baseline (mirror still forces roughness to 0).
    roughness = inputs.mirror ? 0.0f : kEditorDefaultRoughness;
    if (!inputs.metalFromNormalAlpha)
    {
        metallic = 0.0f;
    }

    const uint32_t mx =
        uint32_t(uint64_t(x) * inputs.maskWidth / inputs.targetWidth) % inputs.maskWidth;
    const uint32_t my =
        uint32_t(uint64_t(y) * inputs.maskHeight / inputs.targetHeight) % inputs.maskHeight;
    const size_t pixel = size_t(my) * inputs.maskWidth + mx;
    const float w = inputs.colorGloss.weight[pixel];

    if (!(w > 0.0f))
    {
        return;
    }

    if (!inputs.mirror)
    {
        roughness += (inputs.colorGloss.roughness[pixel] - roughness) * w;
    }

    if (!inputs.metalFromNormalAlpha)
    {
        metallic += (inputs.colorGloss.metalness[pixel] - metallic) * w;
    }
}

void SampleBakeNormal(const SourceImage &normalImage, uint32_t targetWidth, uint32_t targetHeight,
                      float bumpScale, uint32_t x, uint32_t y, uint8_t *outNormal)
{
    if (!normalImage.Valid())
    {
        outNormal[0] = kFlatNormal[0];
        outNormal[1] = kFlatNormal[1];
        outNormal[2] = kFlatNormal[2];
        return;
    }

    uint8_t normalPixel[4] = {};
    SampleSourceBilinear(normalImage, x, y, targetWidth, targetHeight, normalPixel);
    const float nx0 = (float(normalPixel[0]) - 128.0f) / 127.0f;
    const float ny0 = (float(normalPixel[1]) - 128.0f) / 127.0f;
    const float nz0 = std::max(0.15f, (float(normalPixel[2]) - 128.0f) / 127.0f);
    constexpr float kBumpSlopeGain = 1.5f;
    const float sx = (nx0 / nz0) * bumpScale * kBumpSlopeGain;
    const float sy = (ny0 / nz0) * bumpScale * kBumpSlopeGain;
    const float invLen = 1.0f / std::sqrt(sx * sx + sy * sy + 1.0f);
    outNormal[0] = uint8_t(std::clamp(std::lround((sx * invLen) * 127.0f + 128.0f), 0l, 255l));
    outNormal[1] = uint8_t(std::clamp(std::lround((sy * invLen) * 127.0f + 128.0f), 0l, 255l));
    outNormal[2] = uint8_t(std::clamp(std::lround(invLen * 127.0f + 128.0f), 0l, 255l));
}

} // namespace

void EditorMaterialBakes::Destroy(QrInstance instance)
{
    if (instance != nullptr)
    {
        for (Entry &entry : m_entries)
        {
            if (entry.material != QR_NO_MATERIAL)
            {
                qrDestroyMaterial(instance, entry.material);
            }
        }
    }

    m_entries.clear();
}

void EditorMaterialBakes::MarkUsed(QrMaterial material)
{
    if (material == QR_NO_MATERIAL)
    {
        return;
    }
    for (Entry &entry : m_entries)
    {
        if (entry.material == material)
        {
            entry.used = true;
            return;
        }
    }
}

void EditorMaterialBakes::EndPass(QrInstance instance)
{
    for (size_t i = m_entries.size(); i-- > 0;)
    {
        if (m_entries[i].used)
        {
            continue;
        }

        if (m_entries[i].material != QR_NO_MATERIAL && instance != nullptr)
        {
            qrDestroyMaterial(instance, m_entries[i].material);
        }

        m_entries.erase(m_entries.begin() + ptrdiff_t(i));
    }
}

void EditorMaterialBakes::EndPassDeferred(std::vector<QrMaterial> &outDeferredDestroy)
{
    for (size_t i = m_entries.size(); i-- > 0;)
    {
        if (m_entries[i].used)
        {
            continue;
        }

        if (m_entries[i].material != QR_NO_MATERIAL)
        {
            outDeferredDestroy.push_back(m_entries[i].material);
        }

        m_entries.erase(m_entries.begin() + ptrdiff_t(i));
    }
}

bool EditorMaterialBakes::InvalidateTexture(QrInstance instance, int32_t textureIndex)
{
    if (textureIndex < 0)
    {
        return false;
    }

    bool invalidated = false;
    for (size_t i = m_entries.size(); i-- > 0;)
    {
        const Key &k = m_entries[i].key;
        if (k.albedo != textureIndex && k.gloss != textureIndex && k.normal != textureIndex &&
            k.heightTex != textureIndex && k.emissive != textureIndex &&
            k.overlay != textureIndex && k.sssTex != textureIndex)
        {
            continue;
        }

        if (m_entries[i].material != QR_NO_MATERIAL && instance != nullptr)
        {
            qrDestroyMaterial(instance, m_entries[i].material);
        }

        m_entries.erase(m_entries.begin() + ptrdiff_t(i));
        invalidated = true;
    }
    return invalidated;
}

bool EditorMaterialBakes::InvalidateTextureDeferred(int32_t textureIndex,
                                                    std::vector<QrMaterial> &outDeferredDestroy)
{
    if (textureIndex < 0)
    {
        return false;
    }

    bool invalidated = false;
    for (size_t i = m_entries.size(); i-- > 0;)
    {
        const Key &k = m_entries[i].key;
        if (k.albedo != textureIndex && k.gloss != textureIndex && k.normal != textureIndex &&
            k.heightTex != textureIndex && k.emissive != textureIndex &&
            k.overlay != textureIndex && k.sssTex != textureIndex)
        {
            continue;
        }

        if (m_entries[i].material != QR_NO_MATERIAL)
        {
            outDeferredDestroy.push_back(m_entries[i].material);
        }

        m_entries.erase(m_entries.begin() + ptrdiff_t(i));
        invalidated = true;
    }
    return invalidated;
}

bool EditorMaterialBakes::ReferencesTexture(int32_t textureIndex) const
{
    if (textureIndex < 0)
    {
        return false;
    }
    for (const Entry &entry : m_entries)
    {
        const Key &k = entry.key;
        if (k.albedo == textureIndex || k.gloss == textureIndex || k.normal == textureIndex ||
            k.heightTex == textureIndex || k.emissive == textureIndex ||
            k.overlay == textureIndex || k.sssTex == textureIndex)
        {
            return true;
        }
    }
    return false;
}

namespace
{

struct BakeEmissionAccum
{
    double r = 0.0;
    double g = 0.0;
    double b = 0.0;
    double mean = 0.0;
    double meanBase = 0.0;
    GlowBounds glow;
};

struct BakeAlbedoTarget
{
    const SourceImage &albedoImage;
    const SourceImage &overlayImage;
    float baseFactor = 1.0f;
    bool compositeOverlay = false;
    bool neutralMirrorAlbedo = false;
    uint32_t targetWidth = 0;
    uint32_t targetHeight = 0;
    EditorAlphaMatteMode alphaMatteMode = EditorAlphaMatteMode::None;
    float alphaMatteThreshold = kEditorDefaultAlphaMatteThreshold;
    float alphaMatteSoftness = kEditorDefaultAlphaMatteSoftness;
};

void StampBakeAlbedoAndOverlay(const BakeAlbedoTarget &target, uint32_t x, uint32_t y,
                               uint8_t *outRgba)
{
    if (target.neutralMirrorAlbedo)
    {
        outRgba[0] = 255u;
        outRgba[1] = 255u;
        outRgba[2] = 255u;
        outRgba[3] = 255u;
    }
    else
    {
        uint8_t base[4] = {};
        SampleSourceBilinear(target.albedoImage, x, y, target.targetWidth, target.targetHeight,
                             base);
        ApplyEditorAlphaMattePixel(base, target.alphaMatteMode, target.alphaMatteThreshold,
                                   target.alphaMatteSoftness);

        // gl_texmgr.c multiplies the albedo by base_factor and keeps the alpha only where the
        // texture is meant to carry one; a scene image's alpha is already what the map's
        // cutouts use, so it is passed through.
        outRgba[0] = uint8_t(std::min(255.0f, std::max(0.0f, base[0] * target.baseFactor)));
        outRgba[1] = uint8_t(std::min(255.0f, std::max(0.0f, base[1] * target.baseFactor)));
        outRgba[2] = uint8_t(std::min(255.0f, std::max(0.0f, base[2] * target.baseFactor)));
        outRgba[3] = base[3];
    }

    // The game stamps the overlay on afterwards, weighted by its own alpha and rounded
    // to nearest: r = (r * (255 - a) + overlay * 255 + 127) / 255.
    if (target.compositeOverlay)
    {
        uint8_t stamp[4] = {};
        SampleSourceBilinear(target.overlayImage, x, y, target.targetWidth, target.targetHeight,
                             stamp);
        const int alpha = stamp[3];
        const int inverse = 255 - alpha;

        for (int channel = 0; channel < 3; channel++)
        {
            const int value = (int(outRgba[channel]) * inverse + int(stamp[channel]) * 255 + 127) / 255;
            outRgba[channel] = uint8_t(std::min(255, value));
        }
    }
}

EditorMaterialEmission BuildBakeEmissionSummary(bool valid, bool uniformEmissive, size_t pixels,
                                                uint32_t width, uint32_t height,
                                                const BakeEmissionAccum &accum)
{
    EditorMaterialEmission emissionInfo;
    emissionInfo.valid = valid;
    emissionInfo.uniform = valid && uniformEmissive;
    emissionInfo.mean = float(accum.mean / double(pixels));
    emissionInfo.meanBase = float(accum.meanBase / double(pixels));

    // A mask that emits nowhere keeps the white colour: dividing by its own zero mean would
    // otherwise turn a light the material still declares into one with no colour at all.
    if (emissionInfo.meanBase > 1e-6f)
    {
        const double scale = 1.0 / (double(pixels) * 255.0 * double(emissionInfo.meanBase));

        emissionInfo.color[0] = float(accum.r * scale);
        emissionInfo.color[1] = float(accum.g * scale);
        emissionInfo.color[2] = float(accum.b * scale);
    }

    if (emissionInfo.uniform)
    {
        emissionInfo.hasGlow = false;
        emissionInfo.glowMean = emissionInfo.mean;
        emissionInfo.glowUniform = true;
    }
    else
    {
        FinalizeEditorGlowExtents(accum.glow.minX, accum.glow.minY, accum.glow.maxX,
                                  accum.glow.maxY, width, height, emissionInfo);
    }
    return emissionInfo;
}

struct BakeResolvedContext
{
    int32_t albedo = -1;
    int32_t gloss = -1;
    int32_t normal = -1;
    int32_t heightTex = -1;
    int32_t emissive = -1;
    int32_t overlay = -1;
    int32_t sssTex = -1;
    int32_t emissiveStageIndex = -1;
    bool glass = false;
    bool passesLight = false;
    bool compositeOverlay = false;
    bool masksEmission = false;
    bool masksGloss = false;
    bool activeFullbright = false;
    bool uniformEmissive = false;
    bool uniformScaleByFactor = false;
    bool fullbrightUnscaled = false;
    bool emissiveIsAnimatedUnderlay = false;
    bool sssEnabled = false;
    bool needsSss = false;
    bool mirror = false;
    bool neutralMirrorAlbedo = false;
    bool hasRoughnessOverride = false;
    float transparency = 1.0f;
    float roughness = 0.0f;
    float metallic = 0.0f;
    float emission = 0.0f;
    float underlayOpenFraction = 1.0f;
    int32_t pbrMaskTexIndex = -1;
    const EditorTexture *albedoTex = nullptr;
    const EditorTexture *pbrMaskTex = nullptr;
    SourceImage overlayImage;
    SourceImage glossImage;
    SourceImage normalImage;
    SourceImage heightImage;
    SourceImage emissiveImage;
    SourceImage sssImage;
    SourceImage albedoImage;
    std::vector<SourceImage> upperCoverImages;
    std::vector<bool> upperCoverInvertedAlpha;
    std::string emissiveMask;
    std::string glossMask;
    std::string sssMask;
    uint32_t targetWidth = 0;
    uint32_t targetHeight = 0;
};

int32_t FindMatchingCompositeStageIndex(const EditorTexture *albedoTex,
                                        const std::string &emissiveTexture)
{
    if (albedoTex == nullptr || albedoTex->shaderStages.empty() || emissiveTexture.empty())
    {
        return -1;
    }
    const std::string targetStem =
        StripEditorImageExtension(NormalizeEditorAssetPath(emissiveTexture));
    if (targetStem.empty())
    {
        return -1;
    }
    for (size_t i = 0; i < albedoTex->shaderStages.size(); i++)
    {
        const EditorOverlayStage &st = albedoTex->shaderStages[i];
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

float MeanOpenTransmittance(const SourceImage &img, bool invertedAlpha)
{
    const size_t total = size_t(img.width) * size_t(img.height);
    if (total == 0 || img.rgba == nullptr)
    {
        return 1.0f;
    }
    double sum = 0.0;
    for (size_t i = 0; i < total; i++)
    {
        const float a = float(img.rgba[i * 4u + 3u]) / 255.0f;
        sum += double(invertedAlpha ? a : (1.0f - a));
    }
    return std::clamp(float(sum / double(total)), 0.05f, 1.0f);
}

bool IsUpperCoverStageCandidate(const EditorOverlayStage &st, uint32_t disabledStagesMask,
                                  size_t stageIdx)
{
    if (stageIdx < 32u && ((disabledStagesMask >> stageIdx) & 1u) != 0u)
    {
        return false;
    }
    if (st.isLightmap || st.isWhite || st.isEnvironment)
    {
        return false;
    }
    return st.blendDst == QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA ||
           st.blendDst == QR_BLEND_FACTOR_SRC_ALPHA || st.alphaTested;
}

bool IsStageAnimatedCutoutUnderlay(const EditorTexture &tex, int32_t stageIdx)
{
    if (stageIdx < 0 || size_t(stageIdx) >= tex.baseStageIndex || !tex.isCutoutUnderlay)
    {
        return false;
    }
    const EditorOverlayStage &st = tex.shaderStages[size_t(stageIdx)];
    return !st.tcMods.empty() || st.animationMaps.size() > 1u || st.animated;
}

void ResolveUpperCompositeOcclusion(
    const EditorMaterialParams &params, const EditorScene &scene,
    const std::function<int32_t(const std::string &)> &resolveTexture, BakeResolvedContext &out)
{
    out.emissiveStageIndex = FindMatchingCompositeStageIndex(out.albedoTex, params.emissiveTexture);
    if (out.emissiveStageIndex < 0 || out.albedoTex == nullptr)
    {
        return;
    }
    out.emissiveIsAnimatedUnderlay =
        IsStageAnimatedCutoutUnderlay(*out.albedoTex, out.emissiveStageIndex);

    const size_t stageCount = out.albedoTex->shaderStages.size();
    const size_t baseStageIdx = out.albedoTex->baseStageIndex;
    for (size_t i = size_t(out.emissiveStageIndex) + 1u; i < stageCount; i++)
    {
        const EditorOverlayStage st = out.albedoTex->shaderStages[i];
        if (!IsUpperCoverStageCandidate(st, params.disabledStagesMask, i))
        {
            continue;
        }
        const int32_t coverTexIdx =
            (i == baseStageIdx) ? -1 : resolveTexture(StripEditorImageExtension(st.map));
        out.albedoTex = TextureAt(scene, out.albedo);
        const SourceImage coverImg =
            (i == baseStageIdx) ? out.albedoImage : SourceOf(scene, coverTexIdx);
        if (!coverImg.Valid())
        {
            continue;
        }
        const bool invertedAlpha = st.blendDst == QR_BLEND_FACTOR_SRC_ALPHA;
        if (out.emissiveIsAnimatedUnderlay)
        {
            out.underlayOpenFraction *= MeanOpenTransmittance(coverImg, invertedAlpha);
        }
        else
        {
            out.upperCoverImages.push_back(coverImg);
            out.upperCoverInvertedAlpha.push_back(invertedAlpha);
        }
    }
}

void ComputeBakeTargetDimensions(const BakeResolvedContext &ctx, uint32_t &outW, uint32_t &outH)
{
    uint32_t w = ctx.albedoImage.width;
    uint32_t h = ctx.albedoImage.height;
    for (const SourceImage *img : { &ctx.normalImage, &ctx.heightImage, &ctx.glossImage,
                                    &ctx.emissiveImage, &ctx.overlayImage, &ctx.sssImage })
    {
        if (img->Valid())
        {
            w = std::max(w, img->width);
            h = std::max(h, img->height);
        }
    }
    if ((ctx.emissiveImage.Valid() || ctx.activeFullbright) && w > 0 && h > 0)
    {
        const uint32_t minDim = std::min(w, h);
        if (minDim < 256u)
        {
            const double upScale = 256.0 / double(minDim);
            w = uint32_t(std::lround(double(w) * upScale));
            h = uint32_t(std::lround(double(h) * upScale));
        }
    }
    constexpr uint32_t kMaxBakeDim = 2048u;
    const uint32_t maxDim = std::max(w, h);
    if (maxDim > kMaxBakeDim)
    {
        const double scale = double(kMaxBakeDim) / double(maxDim);
        w = std::max<uint32_t>(1u, uint32_t(std::lround(double(w) * scale)));
        h = std::max<uint32_t>(1u, uint32_t(std::lround(double(h) * scale)));
    }
    outW = w;
    outH = h;
}

void PopulateBakeScalarsAndMasks(const EditorMaterialParams &params, bool paintsOverlay,
                                 BakeResolvedContext &out)
{
    out.compositeOverlay = paintsOverlay && out.overlayImage.rgba != out.albedoImage.rgba;
    if (!out.compositeOverlay)
    {
        out.overlay = -1;
    }
    out.sssEnabled = HasEditorSubsurface(params) && !out.glass;
    out.transparency = out.glass ? params.transparency : 1.0f;
    out.mirror = params.mirror && !out.glass && params.type != EditorMaterialType::Water;
    out.hasRoughnessOverride = params.glossEnabled && params.roughnessOverride >= 0.0f;
    out.roughness = out.mirror ? 0.0f
                  : out.hasRoughnessOverride ? params.roughnessOverride
                                             : kEditorDefaultRoughness;
    out.metallic = params.glossEnabled ? params.metalnessFactor : 0.0f;
    out.emission = BakeEmissionFactor(params);
    if (out.masksEmission)
    {
        out.emissiveMask = EmissiveMaskOf(params.emissiveBlocks);
    }
    if (out.masksGloss)
    {
        out.glossMask = GlossMaskOf(params.glossBlocks);
    }
    if (out.sssEnabled)
    {
        out.sssMask = SerializeFactorBlocks(params.sssBlocks);
    }
}

bool IsEnvironmentBaseTexture(const EditorTexture *tex)
{
    return tex != nullptr && tex->baseStageIndex < tex->shaderStages.size() &&
           tex->shaderStages[tex->baseStageIndex].isEnvironment;
}

int32_t ResolveVisibleEmissiveIndex(const EditorMaterialParams &params,
                                    const EditorTexture *albedoTex,
                                    int32_t emissive)
{
    if (emissive < 0 || albedoTex == nullptr)
    {
        return emissive;
    }

    const int32_t emStage = FindMatchingCompositeStageIndex(albedoTex, params.emissiveTexture);
    if (emStage >= 0 && emStage < 32 &&
        ((params.disabledStagesMask >> uint32_t(emStage)) & 1u) != 0u)
    {
        return -1;
    }
    return emissive;
}

bool FinalizeBakeContextGeometry(const EditorMaterialParams &params,
                                  const EditorScene &scene,
                                  const std::function<int32_t(const std::string &)> &resolveTexture,
                                  bool paintsOverlay, BakeResolvedContext &out)
{
    if (!out.albedoImage.Valid())
    {
        if (!out.neutralMirrorAlbedo)
        {
            return false;
        }
        PopulateBakeScalarsAndMasks(params, paintsOverlay, out);
        out.targetWidth = 1u;
        out.targetHeight = 1u;
        return true;
    }

    PopulateBakeScalarsAndMasks(params, paintsOverlay, out);
    ResolveUpperCompositeOcclusion(params, scene, resolveTexture, out);
    ComputeBakeTargetDimensions(out, out.targetWidth, out.targetHeight);
    return true;
}

void ResolveBakePbrMaskSource(const EditorMaterialParams &params, const EditorScene &scene,
                              int32_t origIdx, bool mirrorActive, BakeResolvedContext &out)
{
    if (params.glossEnabled || mirrorActive)
    {
        return;
    }
    const EditorTexture *origTex = TextureAt(scene, origIdx);
    const bool useAlbedoPbr = HasEmbeddedPbrMasks(out.albedoTex);
    const EditorTexture *pbrCandidate = useAlbedoPbr ? out.albedoTex : origTex;
    if (HasEnabledEmbeddedPbrMasks(pbrCandidate, params.disabledStagesMask))
    {
        out.pbrMaskTexIndex = useAlbedoPbr ? out.albedo : origIdx;
    }
}

void LoadResolvedBakeSourceImages(const EditorScene &scene, BakeResolvedContext &out)
{
    out.glossImage = SourceOf(scene, out.gloss);
    out.normalImage = SourceOf(scene, out.normal);
    out.heightImage = SourceOf(scene, out.heightTex);
    out.emissiveImage = SourceOf(scene, out.emissive);
    out.sssImage = SourceOf(scene, out.sssTex);
    out.albedoImage = SelectBakeFallbackImage(SourceOf(scene, out.albedo), out.glossImage,
                                              out.normalImage, out.emissiveImage, out.overlayImage,
                                              out.sssImage);
    if (!out.albedoImage.Valid() && out.heightImage.Valid())
    {
        out.albedoImage = out.heightImage;
    }
}

void PopulateBakeFeatureFlags(
    const EditorMaterialParams &params,
    const std::function<int32_t(const std::string &)> &resolveTexture,
    BakeResolvedContext &out)
{
    out.masksEmission = ShouldMaskEmission(params, out.emissive);
    out.masksGloss = ShouldMaskGloss(params, out.gloss);
    out.activeFullbright = params.emissiveEnabled && HasActiveFullbright(out.albedoTex);
    out.uniformEmissive = IsEditorUniformFullTextureEmissive(params, out.albedoTex);
    out.uniformScaleByFactor = out.uniformEmissive && params.forceRasterize;
    out.fullbrightUnscaled = !params.forceRasterize && HasEditorUniformFullTextureEmissive(params);
    out.needsSss = ShouldBakeSss(params, out.normal, out.sssTex, out.glass);
    out.heightTex = (!out.glass && !out.needsSss) ? resolveTexture(params.heightTexture) : -1;
}

BakeNeedFlags BuildNeedFlagsForContext(const EditorMaterialParams &params,
                                       const BakeResolvedContext &out, bool paintsOverlay)
{
    const bool uniformEmissiveForRaster =
        out.uniformEmissive && params.forceRasterize && params.emissiveFactor > 0.0f;
    const bool wantsEmissiveTint =
        params.enabled && params.emissiveEnabled && params.hasEmissiveTint &&
        (out.emissive >= 0 || out.masksEmission || out.activeFullbright ||
         (out.uniformEmissive && params.emissiveFactor > 0.0f));
    return BakeNeedFlags{ out.gloss,
                          out.normal >= 0,
                          out.heightTex,
                          out.emissive,
                          out.passesLight,
                          ShouldBlendEmission(params),
                          params.glossEnabled && params.metalnessFromNormalAlpha,
                          out.masksEmission,
                          out.masksGloss,
                          paintsOverlay,
                          NeedsFullbrightBake(out.albedoTex, params),
                          out.needsSss,
                          out.neutralMirrorAlbedo,
                          uniformEmissiveForRaster,
                          wantsEmissiveTint,
                          params.alphaMatteMode != EditorAlphaMatteMode::None };
}

bool ResolveBakeContext(const std::string &name, const EditorMaterialParams &params,
                        const EditorScene &scene,
                        const std::function<int32_t(const std::string &)> &resolveTexture,
                        bool forceEnvBase, BakeResolvedContext &out)
{
    out.glass = params.type == EditorMaterialType::Glass;
    const int32_t baseIdx = resolveTexture(params.baseTexture);
    const int32_t origIdx = resolveTexture(name);
    out.albedo = baseIdx >= 0 ? baseIdx : origIdx;
    out.gloss = params.glossEnabled ? resolveTexture(params.glossTexture) : -1;
    out.normal = resolveTexture(params.normalTexture);
    out.overlay = resolveTexture(params.overlayTexture);
    out.sssTex = HasEditorSubsurface(params) ? resolveTexture(params.textureSss) : -1;
    out.passesLight = out.glass && params.transparency != 1.0f;
    out.albedoTex = TextureAt(scene, out.albedo);
    out.emissive = ResolveVisibleEmissiveIndex(params, out.albedoTex,
                                               ActiveEmissiveIndex(params, resolveTexture));

    const bool mirrorActive = params.mirror && !out.glass && params.type != EditorMaterialType::Water;
    out.neutralMirrorAlbedo = mirrorActive && params.baseTexture.empty() &&
                              (forceEnvBase || IsEnvironmentBaseTexture(out.albedoTex));
    ResolveBakePbrMaskSource(params, scene, origIdx, mirrorActive, out);
    out.overlayImage = SourceOf(scene, out.overlay);
    const bool paintsOverlay = out.overlayImage.Valid() && !out.glass;
    PopulateBakeFeatureFlags(params, resolveTexture, out);

    if (!NeedsMaterialBake(BuildNeedFlagsForContext(params, out, paintsOverlay)))
    {
        return false;
    }

    LoadResolvedBakeSourceImages(scene, out);
    if (!FinalizeBakeContextGeometry(params, scene, resolveTexture, paintsOverlay, out))
    {
        return false;
    }
    out.pbrMaskTex = TextureAt(scene, out.pbrMaskTexIndex);
    return true;
}

struct BakeRasterOutputs
{
    std::vector<uint8_t> *albedoData = nullptr;
    std::vector<uint8_t> *rmeData = nullptr;
    std::vector<uint8_t> *normalData = nullptr;
    BakeEmissionAccum *emissAccum = nullptr;
    bool *hasColorEmission = nullptr;
    bool *bakeNormalSlot = nullptr;
};

size_t ComputeSssMaskPixelIndex(const std::vector<uint8_t> &sssMaskBytes,
                                const BakeResolvedContext &ctx, uint32_t x, uint32_t y)
{
    if (sssMaskBytes.empty() || !ctx.albedoImage.Valid())
    {
        return size_t(-1);
    }
    const uint32_t mx =
        uint32_t(uint64_t(x) * ctx.albedoImage.width / ctx.targetWidth) % ctx.albedoImage.width;
    const uint32_t my =
        uint32_t(uint64_t(y) * ctx.albedoImage.height / ctx.targetHeight) % ctx.albedoImage.height;
    return size_t(my) * ctx.albedoImage.width + mx;
}

void AccumulatePixelEmissionStats(const uint8_t *emissRgb, bool hasEmissRgb, float emission,
                                  const uint8_t *albedoPx, uint32_t x, uint32_t y,
                                  BakeEmissionAccum &emissAccum)
{
    if (emission > 0.0f)
    {
        const uint8_t *colorSrc =
            (hasEmissRgb && (int(emissRgb[0]) + int(emissRgb[1]) + int(emissRgb[2])) > 0)
                ? emissRgb
                : albedoPx;
        emissAccum.r += colorSrc[0] * emission;
        emissAccum.g += colorSrc[1] * emission;
        emissAccum.b += colorSrc[2] * emission;
    }
    emissAccum.mean += std::min(1.0f, emission);
    emissAccum.meanBase += emission;
    AccumulateGlow(emission, x, y, emissAccum.glow);
}

void ApplyBakedEmissiveTintIfEnabled(const EditorMaterialParams &params,
                                     const BakeResolvedContext &ctx, float emission,
                                     uint8_t *albedoPixel, uint8_t emissRgb[3], bool &hasEmissRgb)
{
    if (!params.hasEmissiveTint || emission <= 0.0f)
    {
        return;
    }
    const bool useUnit = ctx.uniformEmissive || (ctx.activeFullbright && ctx.fullbrightUnscaled);
    const float denom =
        useUnit ? (ctx.uniformScaleByFactor ? std::min(1.0f, ctx.emission) : 1.0f) : ctx.emission;
    const float maskW = (denom > 1.0e-6f) ? std::clamp(emission / denom, 0.0f, 1.0f)
                                          : std::clamp(emission, 0.0f, 1.0f);
    ApplyEditorEmissiveTintToPixel(params.emissiveTint, maskW, emissRgb, hasEmissRgb, albedoPixel,
                                   emissRgb);
}

void RasterizeMaterialBakePixels(const EditorMaterialParams &params, const BakeResolvedContext &ctx,
                                 const BakeRasterOutputs &out)
{
    std::vector<uint8_t> &albedoData = *out.albedoData;
    std::vector<uint8_t> &rmeData = *out.rmeData;
    std::vector<uint8_t> &normalData = *out.normalData;
    BakeEmissionAccum &emissAccum = *out.emissAccum;
    const size_t pixels = size_t(ctx.targetWidth) * size_t(ctx.targetHeight);
    albedoData.resize(pixels * 4);
    rmeData.resize(pixels * 4);
    normalData.resize(pixels * 4);

    const uint8_t blendCode = params.lumaBlend < 0 ? 0 : uint8_t(params.lumaBlend + 1);
    const bool metalFromNormalAlpha =
        params.glossEnabled && params.metalnessFromNormalAlpha && ctx.normalImage.Valid();
    const bool emitEnabled = params.enabled && params.emissiveEnabled;

    std::vector<float> colorEmission;
    std::vector<uint8_t> colorBlend;
    if (ctx.masksEmission)
    {
        BuildColorEmissive(params, ctx.albedoImage, colorEmission, colorBlend);
    }
    *out.hasColorEmission = !colorEmission.empty();

    ColorGlossBuffers colorGloss;
    BuildColorGlossIfNeeded(ctx.masksGloss, params, ctx.albedoImage, colorGloss);
    const std::vector<uint8_t> sssMaskBytes =
        BuildEditorSssMaskIfNeeded(ctx.sssEnabled, params, ctx.albedoImage, ctx.sssImage);
    *out.bakeNormalSlot =
        ctx.normalImage.Valid() || ctx.heightImage.Valid() || ctx.passesLight || !sssMaskBytes.empty();
    const BakeRoughnessInputs roughnessInputs{
        ctx.glossImage,           ctx.normalImage,        colorGloss,
        ctx.pbrMaskTex,           ctx.targetWidth,        ctx.targetHeight,
        ctx.albedoImage.width,    ctx.albedoImage.height, metalFromNormalAlpha,
        ctx.mirror,               ctx.hasRoughnessOverride, ctx.roughness,
        ctx.metallic,
    };
    const BakeEmissionInputs emissionInputs{
        ctx.emissiveImage,          ctx.albedoTex,
        colorEmission,              colorBlend,
        &ctx.upperCoverImages,      &ctx.upperCoverInvertedAlpha,
        ctx.targetWidth,            ctx.targetHeight,
        ctx.albedoImage.width,      ctx.albedoImage.height,
        ctx.emission,               blendCode,
        ctx.uniformEmissive,
        ctx.uniformScaleByFactor,
        ctx.fullbrightUnscaled,
    };

    const BakeAlbedoTarget albedoTarget{
        ctx.albedoImage,         ctx.overlayImage, params.baseFactor,
        ctx.compositeOverlay,    ctx.neutralMirrorAlbedo,
        ctx.targetWidth,         ctx.targetHeight,
        params.alphaMatteMode,   params.alphaMatteThreshold,
        params.alphaMatteSoftness,
    };
    const BakeNormalAlphaInputs normalAlphaInputs{
        ctx.heightImage, sssMaskBytes, ctx.targetWidth, ctx.targetHeight, ctx.glass,
        params.transparency,
    };

    for (uint32_t y = 0; y < ctx.targetHeight; y++)
    {
        for (uint32_t x = 0; x < ctx.targetWidth; x++)
        {
            const size_t offset = (size_t(y) * ctx.targetWidth + x) * 4;
            StampBakeAlbedoAndOverlay(albedoTarget, x, y, albedoData.data() + offset);
            const size_t maskPixelIndex = ComputeSssMaskPixelIndex(sssMaskBytes, ctx, x, y);

            float roughness = ctx.roughness;
            float metallic = ctx.metallic;
            SampleBakeRoughnessMetallic(roughnessInputs, x, y, roughness, metallic);

            uint8_t pixelBlend = blendCode;
            uint8_t emissRgb[3] = {};
            bool hasEmissRgb = false;
            const float emission = SampleBakedEmissionIfEnabled(
                emitEnabled, emissionInputs, x, y, pixelBlend, emissRgb, hasEmissRgb);
            if (emitEnabled)
            {
                ApplyBakedEmissiveTintIfEnabled(params, ctx, emission, albedoData.data() + offset,
                                                 emissRgb, hasEmissRgb);
            }
            AccumulatePixelEmissionStats(emissRgb, hasEmissRgb, emission, albedoData.data() + offset,
                                         x, y, emissAccum);

            rmeData[offset + 0] = uint8_t(std::min(255.0f, std::max(0.0f, roughness * 255.0f)));
            rmeData[offset + 1] = uint8_t(std::min(255.0f, std::max(0.0f, metallic * 255.0f)));
            rmeData[offset + 2] = uint8_t(std::min(255.0f, std::max(0.0f, emission * 255.0f)));
            rmeData[offset + 3] = pixelBlend;

            SampleBakeNormal(ctx.normalImage, ctx.targetWidth, ctx.targetHeight, params.bumpScale,
                             x, y, normalData.data() + offset);
            normalData[offset + 3] =
                ResolveBakedNormalAlpha(normalAlphaInputs, x, y, maskPixelIndex);
        }
    }
    if (params.alphaMatteMode != EditorAlphaMatteMode::None)
    {
        BleedEditorTransparentCutoutRgb(albedoData, ctx.targetWidth, ctx.targetHeight);
    }
    emissAccum.mean *= double(ctx.underlayOpenFraction);
}

float ResolveBakeKeyEmission(const BakeResolvedContext &ctx)
{
    if (ctx.uniformEmissive)
    {
        return ctx.uniformScaleByFactor ? std::clamp(ctx.emission, 0.0f, 1.0f)
                                        : (ctx.emission > 0.0f ? 1.0f : 0.0f);
    }
    if (ctx.activeFullbright && ctx.fullbrightUnscaled)
    {
        return ctx.emission > 0.0f ? 1.0f : 0.0f;
    }
    return ctx.emission;
}

bool HasBakeEmissiveSource(const BakeResolvedContext &ctx, bool hasColorEmission)
{
    return ctx.emissiveImage.Valid() || hasColorEmission || ctx.activeFullbright ||
           (ctx.uniformEmissive && ctx.emission > 0.0f);
}

} // namespace

namespace
{

struct PreparedBakeUpload
{
    std::vector<uint8_t> albedoData;
    std::vector<uint8_t> rmeData;
    std::vector<uint8_t> normalData;
    bool bakeNormalSlot = false;
    uint32_t width = 0;
    uint32_t height = 0;
    EditorMaterialEmission emissionInfo;

    QrMaterialCreateInfo MakeCreateInfo() const
    {
        QrMaterialCreateInfo info = {};
        info.size = { width, height };
        info.textures.pDataAlbedoAlpha = albedoData.data();
        info.textures.pDataRoughnessMetallicEmission = rmeData.data();
        info.textures.pDataNormal = bakeNormalSlot ? normalData.data() : nullptr;
        info.filter = QR_SAMPLER_FILTER_LINEAR;
        info.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
        info.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;
        return info;
    }
};

struct BakeKeyIds
{
    uint32_t width = 0;
    uint32_t height = 0;
    int32_t albedo = -1;
    int32_t gloss = -1;
    int32_t normal = -1;
    int32_t heightTex = -1;
    int32_t emissive = -1;
    int32_t overlay = -1;
    int32_t sssTex = -1;
};

BakeKeyIds ExtractBakeKeyIds(const BakeResolvedContext &ctx)
{
    return BakeKeyIds{
        ctx.targetWidth,
        ctx.targetHeight,
        ctx.albedo,
        ctx.gloss,
        ctx.normal,
        ctx.heightTex,
        ctx.emissive,
        ctx.overlay,
        ctx.sssEnabled ? ctx.sssTex : -1,
    };
}

PreparedBakeUpload RasterizePreparedBake(const EditorMaterialParams &params,
                                         const BakeResolvedContext &ctx)
{
    PreparedBakeUpload out;
    out.width = ctx.targetWidth;
    out.height = ctx.targetHeight;
    BakeEmissionAccum emissAccum{
        0.0, 0.0, 0.0, 0.0, 0.0, { int(ctx.targetWidth), int(ctx.targetHeight), -1, -1 }
    };
    bool hasColorEmission = false;
    const BakeRasterOutputs bakeOutputs{
        &out.albedoData, &out.rmeData, &out.normalData, &emissAccum, &hasColorEmission,
        &out.bakeNormalSlot,
    };
    RasterizeMaterialBakePixels(params, ctx, bakeOutputs);

    const size_t pixels = size_t(ctx.targetWidth) * size_t(ctx.targetHeight);
    const bool emissionValid = IsBakeEmissionValid(
        params.enabled && params.emissiveEnabled, HasBakeEmissiveSource(ctx, hasColorEmission),
        emissAccum.meanBase);
    out.emissionInfo = BuildBakeEmissionSummary(
        emissionValid, ctx.uniformEmissive, pixels, ctx.targetWidth, ctx.targetHeight, emissAccum);
    FinalizeEditorGlowUniformity(out.rmeData.data(), ctx.targetWidth, ctx.targetHeight,
                                 out.emissionInfo);
    return out;
}

void RetireBakeMaterial(QrInstance instance, QrMaterial material,
                        std::vector<QrMaterial> *deferredDestroy)
{
    if (material == QR_NO_MATERIAL)
    {
        return;
    }
    if (deferredDestroy != nullptr)
    {
        deferredDestroy->push_back(material);
    }
    else if (instance != nullptr)
    {
        qrDestroyMaterial(instance, material);
    }
}

} // namespace

bool EditorMaterialBakes::KeyReferencesTexture(const Key &k, int32_t textureIndex)
{
    return k.albedo == textureIndex || k.gloss == textureIndex || k.normal == textureIndex ||
           k.heightTex == textureIndex || k.emissive == textureIndex ||
           k.overlay == textureIndex || k.sssTex == textureIndex;
}

void EditorMaterialBakes::ApplyParamsToBakeKey(const EditorMaterialParams &params, Key &nextKey)
{
    nextKey.disabledStagesMask = params.disabledStagesMask;
    nextKey.bumpScale = params.bumpScale;
    if (params.alphaMatteMode != EditorAlphaMatteMode::None)
    {
        nextKey.alphaMatteMode = params.alphaMatteMode;
        nextKey.alphaMatteThreshold = params.alphaMatteThreshold;
        nextKey.alphaMatteSoftness = params.alphaMatteSoftness;
    }
    nextKey.baseFactor = params.baseFactor;
    nextKey.lumaBlend = params.lumaBlend;
    nextKey.metalnessFromNormalAlpha =
        params.glossEnabled && params.metalnessFromNormalAlpha;
    nextKey.enabled = params.enabled;
    nextKey.emissiveEnabled = params.emissiveEnabled;
    nextKey.hasEmissiveTint =
        params.hasEmissiveTint && params.enabled && params.emissiveEnabled;
    if (nextKey.hasEmissiveTint)
    {
        std::copy_n(params.emissiveTint, 3, nextKey.emissiveTint);
    }
}

bool EditorMaterialBakes::RebakeForTexture(
    QrInstance instance, int32_t textureIndex, const EditorScene &scene,
    const std::function<int32_t(const std::string &)> &resolveTexture,
    std::vector<QrMaterial> *deferredDestroy)
{
    if (textureIndex < 0)
    {
        return false;
    }

    bool touched = false;
    for (size_t i = m_entries.size(); i-- > 0;)
    {
        Entry &entry = m_entries[i];
        if (!KeyReferencesTexture(entry.key, textureIndex))
        {
            continue;
        }

        touched = true;
        BakeResolvedContext ctx;
        if (instance == nullptr ||
            !ResolveBakeContext(entry.materialName, entry.params, scene, resolveTexture,
                                entry.forceEnvBase, ctx))
        {
            RetireBakeMaterial(instance, entry.material, deferredDestroy);
            m_entries.erase(m_entries.begin() + ptrdiff_t(i));
            continue;
        }

        const PreparedBakeUpload baked = RasterizePreparedBake(entry.params, ctx);
        const QrMaterialCreateInfo info = baked.MakeCreateInfo();
        if (qrReplaceMaterialContents(instance, entry.material, &info) != QR_SUCCESS)
        {
            RetireBakeMaterial(instance, entry.material, deferredDestroy);
            m_entries.erase(m_entries.begin() + ptrdiff_t(i));
            continue;
        }

        const BakeKeyIds ids = ExtractBakeKeyIds(ctx);
        Key nextKey;
        nextKey.width = ids.width;
        nextKey.height = ids.height;
        nextKey.albedo = ids.albedo;
        nextKey.gloss = ids.gloss;
        nextKey.normal = ids.normal;
        nextKey.heightTex = ids.heightTex;
        nextKey.emissive = ids.emissive;
        nextKey.overlay = ids.overlay;
        nextKey.sssTex = ids.sssTex;
        nextKey.emissiveStageIndex = ctx.emissiveStageIndex;
        nextKey.transparency = ctx.transparency;
        nextKey.uniformEmissive = ctx.uniformEmissive;
        ApplyParamsToBakeKey(entry.params, nextKey);
        nextKey.sssEnabled = ctx.sssEnabled;
        nextKey.emissiveMask = ctx.emissiveMask;
        nextKey.glossMask = ctx.glossMask;
        nextKey.sssMask = ctx.sssMask;
        nextKey.hasRoughnessOverride = ctx.hasRoughnessOverride;
        nextKey.useEmbeddedPbrMasks = ctx.pbrMaskTex != nullptr;
        nextKey.hasParallaxHeight = ctx.heightImage.Valid();
        nextKey.mirror = ctx.mirror;
        nextKey.neutralMirrorAlbedo = ctx.neutralMirrorAlbedo;
        nextKey.roughness = ctx.roughness;
        nextKey.metallic = ctx.metallic;
        nextKey.emission = ResolveBakeKeyEmission(ctx);

        entry.key = std::move(nextKey);
        entry.emission = baked.emissionInfo;
    }
    return touched;
}

QrMaterial EditorMaterialBakes::Get(QrInstance instance, const std::string &name,
                                    const EditorMaterialParams &params, const EditorScene &scene,
                                    const std::vector<QrMaterial> &pool,
                                    const std::function<int32_t(const std::string &)> &resolveTexture,
                                    bool forceEnvBase)
{
    (void)pool;
    return GetOrReplace(instance, name, params, scene, resolveTexture, QR_NO_MATERIAL,
                        forceEnvBase);
}

QrMaterial EditorMaterialBakes::GetOrReplace(
    QrInstance instance, const std::string &name, const EditorMaterialParams &params,
    const EditorScene &scene,
    const std::function<int32_t(const std::string &)> &resolveTexture, QrMaterial reusableHandle,
    bool forceEnvBase)
{
    BakeResolvedContext ctx;
    if (!ResolveBakeContext(name, params, scene, resolveTexture, forceEnvBase, ctx))
    {
        return QR_NO_MATERIAL;
    }

    const BakeKeyIds ids = ExtractBakeKeyIds(ctx);
    Key key;
    key.width = ids.width;
    key.height = ids.height;
    key.albedo = ids.albedo;
    key.gloss = ids.gloss;
    key.normal = ids.normal;
    key.heightTex = ids.heightTex;
    key.emissive = ids.emissive;
    key.overlay = ids.overlay;
    key.sssTex = ids.sssTex;
    key.emissiveStageIndex = ctx.emissiveStageIndex;
    key.disabledStagesMask = params.disabledStagesMask;
    key.bumpScale = params.bumpScale;
    key.transparency = ctx.transparency;
    if (params.alphaMatteMode != EditorAlphaMatteMode::None)
    {
        key.alphaMatteMode = params.alphaMatteMode;
        key.alphaMatteThreshold = params.alphaMatteThreshold;
        key.alphaMatteSoftness = params.alphaMatteSoftness;
    }
    key.baseFactor = params.baseFactor;
    key.lumaBlend = params.lumaBlend;
    key.metalnessFromNormalAlpha = params.glossEnabled && params.metalnessFromNormalAlpha;
    key.enabled = params.enabled;
    key.emissiveEnabled = params.emissiveEnabled;
    key.uniformEmissive = ctx.uniformEmissive;
    key.hasEmissiveTint = params.hasEmissiveTint && params.enabled && params.emissiveEnabled;
    if (key.hasEmissiveTint)
    {
        std::copy_n(params.emissiveTint, 3, key.emissiveTint);
    }
    key.sssEnabled = ctx.sssEnabled;
    key.emissiveMask = ctx.emissiveMask;
    key.glossMask = ctx.glossMask;
    key.sssMask = ctx.sssMask;
    key.hasRoughnessOverride = ctx.hasRoughnessOverride;
    key.useEmbeddedPbrMasks = ctx.pbrMaskTex != nullptr;
    key.hasParallaxHeight = ctx.heightImage.Valid();
    key.mirror = ctx.mirror;
    key.neutralMirrorAlbedo = ctx.neutralMirrorAlbedo;
    key.roughness = ctx.roughness;
    key.metallic = ctx.metallic;
    key.emission = ResolveBakeKeyEmission(ctx);

    for (Entry &entry : m_entries)
    {
        if (entry.key == key)
        {
            entry.used = true;
            return entry.material;
        }
    }

    if (instance == nullptr)
    {
        return QR_NO_MATERIAL;
    }

    const PreparedBakeUpload baked = RasterizePreparedBake(params, ctx);
    const QrMaterialCreateInfo info = baked.MakeCreateInfo();

    if (reusableHandle != QR_NO_MATERIAL)
    {
        for (Entry &entry : m_entries)
        {
            if (entry.material == reusableHandle)
            {
                if (qrReplaceMaterialContents(instance, reusableHandle, &info) == QR_SUCCESS)
                {
                    entry.key = std::move(key);
                    entry.emission = baked.emissionInfo;
                    entry.materialName = name;
                    entry.params = params;
                    entry.forceEnvBase = forceEnvBase;
                    entry.used = true;
                    return reusableHandle;
                }
                break;
            }
        }
    }

    QrMaterial material = QR_NO_MATERIAL;
    if (qrCreateMaterial(instance, &info, &material) != QR_SUCCESS)
    {
        return QR_NO_MATERIAL;
    }

    m_entries.push_back(Entry{
        std::move(key), material, baked.emissionInfo, name, params, forceEnvBase, true,
    });
    return material;
}

bool EditorMaterialBakes::Contains(QrMaterial material) const
{
    if (material == QR_NO_MATERIAL)
    {
        return false;
    }
    for (const Entry &entry : m_entries)
    {
        if (entry.material == material)
        {
            return true;
        }
    }
    return false;
}

EditorMaterialEmission EditorMaterialBakes::EmissionOf(QrMaterial material) const
{
    if (material != QR_NO_MATERIAL)
    {
        for (const Entry &entry : m_entries)
        {
            if (entry.material == material)
            {
                return entry.emission;
            }
        }
    }

    return EditorMaterialEmission{};
}

namespace
{

void ApplyGroupEmissiveOverrides(const EditorSurfaceGroup &group, EditorMaterialParams &out)
{
    if (group.hasEmissiveEnabled)
    {
        out.emissiveEnabled = group.emissiveEnabled;
        if (!group.emissiveEnabled && !group.hasLuma)
        {
            out.luma = false;
        }
    }
    if (group.hasEmissiveFactor)
    {
        out.emissiveFactor = std::max(0.0f, group.emissiveFactor);
    }
}

void ApplyGroupLightSpotAndShaftOverrides(const EditorSurfaceGroup &group, EditorMaterialParams &out)
{
    if (group.hasLightFocus)
    {
        out.lightFocus = std::clamp(group.lightFocus, -1.0f, 90.0f);
    }
    if (group.hasLightFocusSoft)
    {
        out.lightFocusSoft = std::clamp(group.lightFocusSoft, -1.0f, 90.0f);
    }
    if (group.hasLightProjector)
    {
        out.lightProjector = group.lightProjector;
    }
    if (group.hasLightShafts)
    {
        out.lightShafts = group.lightShafts;
    }
    if (group.hasLightShaftsPower)
    {
        out.lightShaftsPower = std::max(0.0f, group.lightShaftsPower);
    }
    if (group.hasLightShaftsDistance)
    {
        out.lightShaftsDistance = std::max(0.0f, group.lightShaftsDistance);
    }
    if (group.hasLightShaftsFalloff)
    {
        out.lightShaftsFalloff = std::max(0.01f, group.lightShaftsFalloff);
    }
}

void ApplyGroupLightOverrides(const EditorSurfaceGroup &group, EditorMaterialParams &out)
{
    if (group.hasLuma)
    {
        out.luma = group.luma && group.allowDtal;
    }
    if (group.hasLightBrightness)
    {
        out.lightBrightness = std::max(0.0f, group.lightBrightness);
    }
    if (group.hasLightMinArea)
    {
        out.lightMinArea = std::max(0.0f, group.lightMinArea);
    }
    ApplyGroupLightSpotAndShaftOverrides(group, out);
}

void ApplyGroupColorAndPbrOverrides(const EditorSurfaceGroup &group, EditorMaterialParams &out)
{
    if (group.hasLightColor)
    {
        out.hasLightColor = true;
        std::copy_n(group.lightColor, 3, out.lightColor);
    }
    if (group.hasEmissiveColor)
    {
        out.hasEmissiveTint = true;
        std::copy_n(group.emissiveColor, 3, out.emissiveTint);
        if (!group.hasLightColor)
        {
            out.hasLightColor = true;
            std::copy_n(group.emissiveColor, 3, out.lightColor);
        }
    }
    else if (group.hasLightColor)
    {
        out.hasEmissiveTint = true;
        std::copy_n(group.lightColor, 3, out.emissiveTint);
    }

    if (group.hasBaseTint)
    {
        out.hasBaseTint = true;
        std::copy_n(group.baseTint, 3, out.baseTint);
    }
    if (group.hasBaseFactor)
    {
        out.baseFactor = std::clamp(group.baseFactor, 0.0f, 4.0f);
    }
    if (group.hasGlossEnabled)
    {
        out.glossEnabled = group.glossEnabled;
    }
    if (group.hasRoughnessOverride)
    {
        out.roughnessOverride = std::clamp(group.roughnessOverride, -1.0f, 1.0f);
    }
    if (group.hasMetalnessFactor)
    {
        out.metalnessFactor = std::clamp(group.metalnessFactor, 0.0f, 1.0f);
    }
}

} // namespace

EditorMaterialParams ApplyEditorSurfaceGroupMaterialOverrides(
    const EditorMaterialParams &base, const EditorSurfaceGroup &group)
{
    EditorMaterialParams out = base;
    if (!group.enabled)
    {
        out.enabled = false;
    }
    if (!group.allowDtal)
    {
        out.luma = false;
    }
    ApplyGroupEmissiveOverrides(group, out);
    ApplyGroupLightOverrides(group, out);
    ApplyGroupColorAndPbrOverrides(group, out);
    return out;
}

void ApplyEditorEmissiveTintToPixel(const float tint[3], float maskWeight,
                                    const uint8_t *emissRgb, bool hasEmissRgb,
                                    uint8_t ioAlbedoRgb[3], uint8_t ioEmissRgb[3])
{
    const float w = std::clamp(maskWeight, 0.0f, 1.0f);
    if (w <= 0.0f || ioAlbedoRgb == nullptr || tint == nullptr)
    {
        return;
    }
    const uint8_t maxAlbedo = std::max({ ioAlbedoRgb[0], ioAlbedoRgb[1], ioAlbedoRgb[2] });
    const float albedoLevel = float(maxAlbedo) / 255.0f;
    const float emissLevel =
        (hasEmissRgb && emissRgb != nullptr)
            ? (float(std::max({ emissRgb[0], emissRgb[1], emissRgb[2] })) / 255.0f)
            : 0.0f;
    const float srcLevel = std::max(albedoLevel, emissLevel);
    for (int c = 0; c < 3; c++)
    {
        const float target =
            std::clamp(srcLevel * std::clamp(tint[c], 0.0f, 4.0f) * 255.0f, 0.0f, 255.0f);
        ioAlbedoRgb[c] = uint8_t(
            std::clamp(std::lround(float(ioAlbedoRgb[c]) * (1.0f - w) + target * w), 0l, 255l));
        if (hasEmissRgb && ioEmissRgb != nullptr)
        {
            ioEmissRgb[c] = uint8_t(std::clamp(std::lround(target), 0l, 255l));
        }
    }
}

namespace
{

size_t WrapIndex(int32_t coord, uint32_t limit)
{
    const int32_t s = int32_t(limit);
    const int32_t m = coord % s;
    return size_t(m < 0 ? (m + s) : m);
}

void WrappedBlurHorizontal(const std::vector<float> &src, uint32_t width, uint32_t height,
                           int32_t radius, std::vector<float> &dst)
{
    const float invWindow = 1.0f / float(radius * 2 + 1);
    for (uint32_t y = 0; y < height; y++)
    {
        const size_t row = size_t(y) * width;
        float sum = 0.0f;
        for (int32_t dx = -radius; dx <= radius; dx++)
        {
            sum += src[row + WrapIndex(dx, width)];
        }
        for (uint32_t x = 0; x < width; x++)
        {
            dst[row + x] = sum * invWindow;
            sum += src[row + WrapIndex(int32_t(x) + radius + 1, width)];
            sum -= src[row + WrapIndex(int32_t(x) - radius, width)];
        }
    }
}

void WrappedBlurVertical(const std::vector<float> &src, uint32_t width, uint32_t height,
                         int32_t radius, std::vector<float> &dst)
{
    const float invWindow = 1.0f / float(radius * 2 + 1);
    for (uint32_t x = 0; x < width; x++)
    {
        float sum = 0.0f;
        for (int32_t dy = -radius; dy <= radius; dy++)
        {
            sum += src[WrapIndex(dy, height) * width + x];
        }
        for (uint32_t y = 0; y < height; y++)
        {
            dst[size_t(y) * width + x] = sum * invWindow;
            sum += src[WrapIndex(int32_t(y) + radius + 1, height) * width + x];
            sum -= src[WrapIndex(int32_t(y) - radius, height) * width + x];
        }
    }
}

void WrappedBoxBlur(const std::vector<float> &src, uint32_t width, uint32_t height, int32_t radius,
                    std::vector<float> &out)
{
    if (radius <= 0 || width == 0 || height == 0)
    {
        out = src;
        return;
    }
    std::vector<float> tmp(src.size(), 0.0f);
    out.resize(src.size(), 0.0f);
    WrappedBlurHorizontal(src, width, height, radius, tmp);
    WrappedBlurVertical(tmp, width, height, radius, out);
}

struct AiDiffuseFields
{
    uint32_t width = 0;
    uint32_t height = 0;
    float medianLuma = 0.5f;
    std::vector<float> luma;
    std::vector<float> sat;
};

void ExtractDiffuseFields(const uint8_t *rgba, uint32_t width, uint32_t height,
                          AiDiffuseFields &out)
{
    const size_t pixels = size_t(width) * size_t(height);
    out.width = width;
    out.height = height;
    out.luma.resize(pixels);
    out.sat.resize(pixels);
    uint32_t hist[256] = {};

    for (size_t i = 0; i < pixels; i++)
    {
        const float r = float(rgba[i * 4u + 0u]) / 255.0f;
        const float g = float(rgba[i * 4u + 1u]) / 255.0f;
        const float b = float(rgba[i * 4u + 2u]) / 255.0f;
        const float y = 0.299f * r + 0.587f * g + 0.114f * b;
        const float cMax = std::max({ r, g, b });
        const float cMin = std::min({ r, g, b });
        out.luma[i] = y;
        out.sat[i] = cMax > 1e-4f ? ((cMax - cMin) / cMax) : 0.0f;
        const size_t bin =
            std::min<size_t>(255u, size_t(std::clamp(y * 255.0f + 0.5f, 0.0f, 255.0f)));
        hist[bin]++;
    }

    const size_t target = pixels / 2u;
    size_t accum = 0;
    out.medianLuma = 0.5f;
    for (size_t b = 0; b < 256u; b++)
    {
        accum += hist[b];
        if (accum >= target)
        {
            out.medianLuma = float(b) / 255.0f;
            break;
        }
    }
}

void BuildMultiScaleHeightField(const AiDiffuseFields &fields, std::vector<float> &outHeight)
{
    std::vector<float> blur1;
    std::vector<float> blur3;
    WrappedBoxBlur(fields.luma, fields.width, fields.height, 1, blur1);
    WrappedBoxBlur(fields.luma, fields.width, fields.height, 3, blur3);

    outHeight.resize(fields.luma.size());
    for (size_t i = 0; i < fields.luma.size(); i++)
    {
        outHeight[i] =
            0.45f * fields.luma[i] + 0.30f * blur1[i] + 0.25f * blur3[i] + 0.08f * fields.sat[i];
    }
}

uint8_t FloatToByte(float value)
{
    return uint8_t(std::clamp(std::lround(value * 255.0f), 0L, 255L));
}

void ComputeAiNormals(const std::vector<float> &heightField, uint32_t width, uint32_t height,
                      std::vector<uint8_t> &outRgba)
{
    const auto sampleH = [&](int32_t x, int32_t y) -> float {
        return heightField[WrapIndex(y, height) * width + WrapIndex(x, width)];
    };

    outRgba.resize(size_t(width) * size_t(height) * 4u);
    constexpr float kNormalStrength = 6.0f;

    for (uint32_t y = 0; y < height; y++)
    {
        const int32_t iy = int32_t(y);
        for (uint32_t x = 0; x < width; x++)
        {
            const int32_t ix = int32_t(x);
            const float hTL = sampleH(ix - 1, iy - 1);
            const float hT = sampleH(ix, iy - 1);
            const float hTR = sampleH(ix + 1, iy - 1);
            const float hL = sampleH(ix - 1, iy);
            const float hR = sampleH(ix + 1, iy);
            const float hBL = sampleH(ix - 1, iy + 1);
            const float hB = sampleH(ix, iy + 1);
            const float hBR = sampleH(ix + 1, iy + 1);

            const float dHdx =
                (3.0f * (hTR - hTL) + 10.0f * (hR - hL) + 3.0f * (hBR - hBL)) / 32.0f;
            const float dHdy =
                (3.0f * (hBL - hTL) + 10.0f * (hB - hT) + 3.0f * (hBR - hTR)) / 32.0f;

            // OpenGL tangent-space convention: -X left, +Y up in image orientation.
            float nx = -dHdx * kNormalStrength;
            float ny = dHdy * kNormalStrength;
            float nz = 1.0f;
            const float invLen = 1.0f / std::sqrt(nx * nx + ny * ny + nz * nz);
            nx *= invLen;
            ny *= invLen;
            nz *= invLen;

            const size_t dst = (size_t(y) * width + x) * 4u;
            outRgba[dst + 0u] = FloatToByte(nx * 0.5f + 0.5f);
            outRgba[dst + 1u] = FloatToByte(ny * 0.5f + 0.5f);
            outRgba[dst + 2u] = FloatToByte(nz * 0.5f + 0.5f);
            outRgba[dst + 3u] = 255u;
        }
    }
}

void ComputeAiGloss(const AiDiffuseFields &fields, const std::vector<float> &heightField,
                    std::vector<uint8_t> &outRgba)
{
    std::vector<float> smoothH;
    WrappedBoxBlur(heightField, fields.width, fields.height, 2, smoothH);

    outRgba.resize(fields.luma.size() * 4u);
    for (size_t i = 0; i < fields.luma.size(); i++)
    {
        const float curvature = heightField[i] - smoothH[i];
        const float metallicCue = fields.luma[i] * (1.0f - 0.55f * fields.sat[i]);
        const float gloss =
            std::clamp(0.18f + 0.52f * metallicCue + 1.65f * curvature, 0.05f, 0.92f);
        const uint8_t gByte = FloatToByte(gloss);
        outRgba[i * 4u + 0u] = gByte;
        outRgba[i * 4u + 1u] = gByte;
        outRgba[i * 4u + 2u] = gByte;
        outRgba[i * 4u + 3u] = 255u;
    }
}

float SmoothStepRange(float edge0, float edge1, float value)
{
    const float t = std::clamp((value - edge0) / std::max(1e-4f, edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

void ComputeAiEmissive(const uint8_t *diffuseRgba, const AiDiffuseFields &fields,
                       const uint8_t *fullbrightMask, std::vector<uint8_t> &outRgba)
{
    const size_t pixels = fields.luma.size();
    std::vector<float> core(pixels, 0.0f);

    if (fullbrightMask != nullptr)
    {
        for (size_t i = 0; i < pixels; i++)
        {
            core[i] = float(fullbrightMask[i]) / 255.0f;
        }
    }
    else
    {
        const float lumaGate = std::min(0.82f, std::max(0.45f, fields.medianLuma + 0.20f));
        for (size_t i = 0; i < pixels; i++)
        {
            const float lumaExcess = std::max(0.0f, fields.luma[i] - lumaGate);
            const float chromaGlow = fields.sat[i] * std::max(0.0f, fields.luma[i] - 0.28f);
            const float energy = lumaExcess * 2.5f + chromaGlow * 1.35f;
            core[i] = SmoothStepRange(0.12f, 0.55f, energy);
        }
        std::vector<float> halo;
        WrappedBoxBlur(core, fields.width, fields.height, 1, halo);
        for (size_t i = 0; i < pixels; i++)
        {
            core[i] = std::max(core[i], halo[i] * 0.65f);
        }
    }

    outRgba.resize(pixels * 4u);
    for (size_t i = 0; i < pixels; i++)
    {
        const float m = std::clamp(core[i], 0.0f, 1.0f);
        outRgba[i * 4u + 0u] = uint8_t(std::clamp(std::lround(float(diffuseRgba[i * 4u + 0u]) * m), 0L, 255L));
        outRgba[i * 4u + 1u] = uint8_t(std::clamp(std::lround(float(diffuseRgba[i * 4u + 1u]) * m), 0L, 255L));
        outRgba[i * 4u + 2u] = uint8_t(std::clamp(std::lround(float(diffuseRgba[i * 4u + 2u]) * m), 0L, 255L));
        outRgba[i * 4u + 3u] = 255u;
    }
}

} // namespace

bool GenerateEditorAiTextureFromDiffuse(const uint8_t *diffuseRgba, uint32_t width, uint32_t height,
                                        const uint8_t *fullbrightMask, EditorAiMapKind kind,
                                        std::vector<uint8_t> &outRgba)
{
    if (diffuseRgba == nullptr || width == 0 || height == 0)
    {
        return false;
    }

    if (kind == EditorAiMapKind::Delight || kind == EditorAiMapKind::Upscale)
    {
        const size_t bytes = size_t(width) * size_t(height) * 4u;
        outRgba.assign(diffuseRgba, diffuseRgba + bytes);
        return true;
    }

    AiDiffuseFields fields;
    ExtractDiffuseFields(diffuseRgba, width, height, fields);

    if (kind == EditorAiMapKind::Emissive)
    {
        ComputeAiEmissive(diffuseRgba, fields, fullbrightMask, outRgba);
        return true;
    }

    std::vector<float> heightField;
    BuildMultiScaleHeightField(fields, heightField);

    if (kind == EditorAiMapKind::Normals)
    {
        ComputeAiNormals(heightField, width, height, outRgba);
        return true;
    }

    ComputeAiGloss(fields, heightField, outRgba);
    return true;
}

std::vector<uint8_t> EncodeEditorTgaRgba(const uint8_t *rgba, uint32_t width, uint32_t height)
{
    if (rgba == nullptr || width == 0 || height == 0 || width > 65535u || height > 65535u)
    {
        return {};
    }

    const size_t pixels = size_t(width) * size_t(height);
    std::vector<uint8_t> out(18u + pixels * 4u, 0u);
    out[2] = 2u; // Uncompressed true-color image
    out[12] = uint8_t(width & 0xFFu);
    out[13] = uint8_t((width >> 8u) & 0xFFu);
    out[14] = uint8_t(height & 0xFFu);
    out[15] = uint8_t((height >> 8u) & 0xFFu);
    out[16] = 32u;
    out[17] = 0x28u; // Top-left origin + 8-bit alpha channel

    for (size_t i = 0; i < pixels; i++)
    {
        out[18u + i * 4u + 0u] = rgba[i * 4u + 2u];
        out[18u + i * 4u + 1u] = rgba[i * 4u + 1u];
        out[18u + i * 4u + 2u] = rgba[i * 4u + 0u];
        out[18u + i * 4u + 3u] = rgba[i * 4u + 3u];
    }

    return out;
}
